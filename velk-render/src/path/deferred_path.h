#ifndef VELK_UI_DEFERRED_PATH_H
#define VELK_UI_DEFERRED_PATH_H

#include <velk/vector.h>

#include <unordered_map>

#include "path/deferred_gbuffer.h"
#include "path/deferred_switches.h"
#include "path/direct_light.h"
#include "path/light_change_list.h"
#include <velk-render/frame/instance_cull.h>
#include <velk-render/frame/light_pool_layout.h>
#include <velk-render/interface/intf_batch.h>
#include <velk-render/interface/intf_camera.h>
#include <velk-render/frustum.h>
#include <velk-render/plugin.h>
#include <velk-render/ext/render_path.h>
#include <velk-render/interface/intf_render_path.h>
#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/interface/intf_render_state.h>
#include <velk-render/interface/intf_render_target.h>
#include <velk-render/interface/intf_render_texture_group.h>
#include <velk-render/render_path/frame_context.h>
#include <velk-render/interface/intf_view_entry.h>

namespace velk {

/// What the lit transparent driver (transparent_lit_head_src) pushes after the draw's word, the
/// first kTransparentLitPushBytes, then which of it a transparent pass was recorded with.
struct TransparentLitPushC
{
    uint32_t cells_header;
    uint32_t light_count;
    uint32_t lights_base;
    uint32_t env_texture_id;
    float env_params[2];
    uint32_t ltc_matrix_id;
    uint32_t ltc_magnitude_id;
    /// With VELK_DIRECT_RAY_COUNTS=1, the first word of the direct rays' counts in the debug
    /// arena, whose frame slots' words 12 and 13 take the transparent rays and lit fragments;
    /// 0xFFFFFFFF for none.
    uint32_t ray_counts;
    /// The probes' cells' first word in the light arena, the indirect light; 0xFFFFFFFF for none.
    uint32_t probe_cells;
    uint32_t area;  ///< Not pushed: with the area lights' code.
    uint32_t lit;   ///< Not pushed: lit at all.
};
inline constexpr uint32_t kTransparentLitPushBytes = 10 * sizeof(uint32_t);

/**
 * @brief Deferred shading path: visibility buffer + material resolve +
 *        compute lighting + blit.
 *
 * Per view:
 *
 *   1. A raster pass writes which triangle each pixel shows, and depth.
 *   2. A compute pass evaluates each pixel's material from that, filling
 *      the G-buffer's albedo / normal / position / material / emissive.
 *   3. A compute pass shades the G-buffer into the output texture, which
 *      is blitted to the view surface.
 *
 * On a device that cannot read gl_PrimitiveID, the view is drawn by a
 * forward path instead.
 */
class DeferredPath : public ext::RenderPath<DeferredPath, IRenderStateObserver>
{
public:
    VELK_CLASS_UID(ClassId::Path::Deferred, "DeferredPath");

    ~DeferredPath() override;

    Needs needs() const override
    {
        Needs n;
        n.batches = true;
        n.lights = true;
        return n;
    }

    void reserve(IViewEntry& view, const RenderView& render_view, FrameContext& ctx) override;

    void build_passes(IViewEntry& view,
                      const RenderView& render_view,
                      IRenderTarget::Ptr color_target,
                      FrameContext& ctx,
                      IRenderGraph& graph) override;

    void on_view_removed(IViewEntry& view, FrameContext& ctx) override;
    void shutdown(FrameContext& ctx) override;

    // IRenderStateObserver — view's batch set or camera changed;
    // invalidate the cached gbuffer pass for that view.
    void on_render_state_changed(IRenderState* source,
                                 RenderStateChange flags) override;

    /// Exposes per-view "gbuffer" (the IRenderTextureGroup),
    /// "gbuffer.worldpos" (a RenderTexture aliasing the worldpos
    /// attachment), and "output" outputs for debug
    /// overlays / readback. See `IRenderPath::find_named_output`.
    IGpuResource::Ptr find_named_output(string_view name,
                                        IViewEntry* view) const override;

public:
    struct ViewState
    {
        IRenderTextureGroup::Ptr gbuffer;
        // Recorded after gbuffer creation; consumed by the passes for sizing.
        uvec2 gbuffer_size{};

        /// The lit image, HDR. Recreated on size change.
        IRenderTarget::Ptr deferred_output;
        IGpuTexture* deferred_output_tex = nullptr;
        uvec2 deferred_output_size{};

        /// RenderTexture alias for the gbuffer worldpos attachment.
        /// Does not own the GPU texture (the group does); exposed via
        /// find_named_output("gbuffer.worldpos") for debug readback.
        IRenderTarget::Ptr worldpos_alias;

        /// Which triangle each pixel shows, and the depth of what is drawn.
        IRenderTextureGroup::Ptr visibility;
        uvec2 visibility_size{0, 0};
        IRenderPass::Ptr cached_visibility_pass;
        bool visibility_dirty = true;
        IRenderPass::Ptr cached_visibility_second_pass;
        bool visibility_second_dirty = true;
        /// The culling arena's and the mesh-word arena's buffers, and their sizes, that the
        /// recorded draws by cluster name; another has them made again.
        IGpuBuffer* draw_buffers[2] = {};
        size_t draw_buffer_sizes[2] = {};
        /// What the view's culling left for draws, which the visibility pass was recorded with.
        CutDrawWords cut_draw_words;
        /// What changed for the light, listed each frame: the probes wake their cells by it, the
        /// direct light reads it, the reflections take its flags.
        LightChangeList light_changes;
        /// The frame everything last changed, from which all the probes' cells take new rays
        /// again (kProbeCellWoken).
        uint32_t probe_cells_woken = 0;
        /// The probes that cast rays this frame (kProbeListHeaderWords, then kProbeListEntryWords
        /// a probe).
        ArenaRegion light_probe_list;
        /// The probes' cells (kProbeCellSlots of kProbeCellWords), kept in world space.
        ArenaRegion probe_cells;
        /// The probes' and reflections' counts for the log (VELK_PROBE_COUNTS), in the light
        /// arena; and while VELK_LIGHT_READ names pixels, their probe reads (VELK_LIGHT_DEBUG_BLOCK).
        ArenaRegion probe_counts;
        ArenaRegion probe_reads;
        /// When the light's counts were last logged (log_light).
        uint64_t light_log_frame = 0;
        /// Whether reflections are traced (ICamera::traced_reflections).
        bool traced_reflections = true;
        /// The screen probes' two stores (kLightProbeWords a probe), which swap each frame, the
        /// store of their light from this frame's rays, and how many probes each holds. See
        /// light_probes_main_src.
        ArenaRegion light_probes[2];
        ArenaRegion light_probe_rays;
        uint32_t light_probe_count = 0;
        uint32_t light_probe_parity = 0;
        /// The probes' gather, then their filter (light_probes_filter_src).
        IRenderPass::Ptr light_probes_pass;
        /// Reflections: this frame's sample of each 2 by 2 block, and the resolved result, two that swap
        /// each frame (light_probes_main_src with VELK_REFLECT, reflect_resolve_src). The
        /// result the lighting reads is reflect_result[reflect_parity]; `reflect_fresh` while the
        /// last one is not a result yet.
        IRenderTarget::Ptr reflect_samples;
        IRenderTarget::Ptr reflect_result[2];
        uvec2 reflect_size{};
        uint32_t reflect_parity = 0;
        bool reflect_fresh = true;
        /// Frames the camera stood still and nothing was listed as changed, with the camera
        /// they were counted against: the glossy reflections blend over more frames while it
        /// stands, and once kReflectStillFrames are held neither the trace nor the resolve runs.
        uint32_t reflect_still = 0;
        mat4 reflect_view{};
        vec3 reflect_cam{};
        /// The reflections' trace, then their resolve.
        IRenderPass::Ptr reflect_pass;
        /// Short-range GTAO + bent normals (gtao.glsl -> gtao_blur.glsl): RGBA8 (.xyz bent normal, .w ao).
        IRenderTarget::Ptr gtao_raw;
        IRenderTarget::Ptr gtao_out;
        uvec2 gtao_size{};
        IRenderPass::Ptr gtao_pass;
        IRenderPass::Ptr visibility_debug_pass;
        IRenderPass::Ptr chooser_frustum_pass;
        IRenderPass::Ptr partition_bounds_pass;
        /// The light header in the light arena, one word: where the light grid is, which moves
        /// as the grid grows. See CELLS_HEADER.
        ArenaRegion light_header;
        /// The lights by where they reach, rebuilt each frame. See VELK_LIGHT_GRID_GLSL.
        ArenaRegion light_grid;
        IRenderPass::Ptr visibility_resolve_pass;
        /// Clusters whose triangles are too small on screen for the hardware, drawn in
        /// compute: their list, with room for one a pixel (kTinyHeaderWords), in the culling
        /// arena.
        ArenaRegion tiny_list;
        uint32_t tiny_capacity = 0;
        /// With 64-bit buffer atomics, compute raster's 64-bit word a pixel, cleared after each
        /// frame (instance_tiny_draw_one_pass_src), in the pixels arena
        /// (IRenderBackend::kGlobalPixels). Not there for the two dispatches.
        ArenaRegion tiny_wide;
        /// A word a pixel for the depth compute drew, followed by every pixel's record as the
        /// resolve leaves it (velk_pixel_ids, velk_pixel_weights), in the pixels arena.
        ArenaRegion pixel_words;
        uvec2 pixel_words_size{0, 0};
        IRenderPass::Ptr tiny_pass;
        uint64_t tiny_log_frame = 0;  ///< When the count drawn in compute was last printed.
        /// The depth of what is drawn at decreasing sizes, in the depth pyramid arena
        /// (IRenderBackend::kGlobalDepthPyramid).
        ArenaRegion depth_pyramid;
        uvec2 depth_pyramid_size{0, 0};
        uint32_t depth_pyramid_levels = 0;
        /// Which of its two chains of the nearest depth the frame writes, and the frame that last
        /// wrote one (~0 for none since it was made), so that last frame's is known to be whole.
        uint32_t depth_nearest_parity = 0;
        uint64_t depth_nearest_frame = ~0ull;
        IRenderPass::Ptr depth_pyramid_pass;
        IRenderPass::Ptr depth_pyramid_compute_pass;  ///< Built again with compute raster's pixels.
        InstanceCullPass instance_cull;

        /// Lighting (compute + blit) pass, recorded again every frame: the direct light's
        /// history, the probes' store and the reflections it reads swap each frame.
        IRenderPass::Ptr cached_lighting_pass;
        bool lighting_dirty = true;

        /// Cached transparent (blended) forward pass: draws BLEND-mode batches
        /// over the lit composite, depth-testing the retained gbuffer depth
        /// without writing it. Rebuilt on the same triggers as the gbuffer pass
        /// (batch / material / camera change, resize), plus when the composite
        /// target it draws into is recreated.
        IRenderPass::Ptr cached_transparent_pass;
        bool transparent_dirty = true;
        TransparentLitPushC transparent_lit_recorded{};
        /// The transparent pipelines' tag for the walk and the frame's intersects they were built
        /// with, 0 without.
        uint64_t transparent_traced_tag = 0;

        /// The direct light: its rays, its filter and the history the lighting reads.
        DirectLight direct;
        /// Render test measurements in the debug arena, while VELK_TEST_DIAGNOSTICS is set.
        ArenaRegion test_words;
        IRenderTarget::Ptr test_view;
        uvec2 test_view_size{};
        IRenderTarget::Ptr test_history[2];
        uvec2 test_history_size{};
        IRenderPass::Ptr test_diagnostics_pass;
        IGpuTexture* last_transparent_target = nullptr;
    };

private:
    /// The debug switches, read from the environment once, when the path is made.
    static DeferredSwitches read_switches();
    const DeferredSwitches switches_ = read_switches();

    std::unordered_map<IViewEntry*, ViewState> view_states_;
    /// Draws the views on a device that cannot read gl_PrimitiveID.
    IRenderPath::Ptr forward_fallback_;

    /// LTC lookup for analytic area-light specular (Heitz et al. 2016). The
    /// fit depends only on roughness and view angle, never on the scene, so
    /// one pair of tables is created on first use and shared by every view.
    /// Generated offline by `design-notes/spike_ltc/ltc_fit.cpp` into
    /// `ltc_table.h`; nothing is fitted at runtime.
    ///   ltc_matrix: the transform, as (m00, m02, m11, m20) with m22 == 1.
    ///   ltc_magnitude: (lobe energy, Fresnel weight) for the split-sum term.
    IRenderTarget::Ptr ltc_matrix_;
    IRenderTarget::Ptr ltc_magnitude_;
    bool ltc_upload_failed_ = false;
    /// VELK_DIRECT_FAST=path (debug, design-notes/direct_fast_trial.md): the table of the direct
    /// rays' sample places, read once from the file into the light arena, shared by every view;
    /// whether the read was tried, so that a failure falls back to R2 without retrying.
    ArenaRegion direct_fast_table_;
    bool direct_fast_tried_ = false;
    bool ensure_direct_fast_table(FrameContext& ctx);

    /// Creates and uploads the LTC tables once. Returns false if they are
    /// unavailable, in which case area lights fall back to diffuse only.
    bool ensure_ltc_tables(FrameContext& ctx, IRenderGraph& graph);

    /// Resolves the deferred-lighting compute pipeline for the active
    /// snippet set, compiling on a (weak) cache miss. Returns a strong Ptr
    /// the caller must keep alive (the lighting pass holds it). With `reads` (VELK_LIGHT_READ),
    /// the lighting that also writes the probes its read pixels take.
    IGpuPipeline::Ptr ensure_pipeline(FrameContext& ctx, bool with_area_lights, bool reads);

    /// Allocates the direct light's words, the light changes, the screen probes' words and their
    /// counts in the light arena, the pixel words in the pixels arena, compute raster's list in
    /// the culling arena and the render tests' in the debug arena, for a frame of @p size. From
    /// reserve.
    void ensure_arena_words(ViewState& vs, FrameContext& ctx, uvec2 size);
    /// Builds the grid of lights by where they reach and writes it to the light arena,
    /// growing its region as needed. From reserve. See VELK_LIGHT_GRID_GLSL.
    void build_light_grid(ViewState& vs, const RenderView& render_view, FrameContext& ctx);
    /// The depth pyramid's region in the depth pyramid arena, for a frame of @p size. From reserve.
    void ensure_depth_pyramid(ViewState& vs, FrameContext& ctx, uvec2 size);
    /// The probes' and reflections' counts' word (ViewState::probe_counts) for the passes,
    /// kLightNone for none.
    static uint32_t probe_counts_word(const ViewState& vs);

    IRenderTextureGroup* ensure_gbuffer(ViewState& vs, int width, int height,
                                        FrameContext& ctx, IRenderGraph& graph);

    /// Makes deferred_output the size of the G-buffer, which the lighting pass and the debug
    /// views write.
    void ensure_deferred_output(ViewState& vs, int w, int h, IRenderGraph& graph);
    /// Lights the G-buffer into deferred_output, the direct light from the direct rays' filter,
    /// and blits it to @p color_target.
    void emit_lighting_pass(IViewEntry& view, ViewState& vs,
                            const RenderView& render_view,
                            IRenderTarget::Ptr color_target,
                            FrameContext& ctx,
                            int w, int h,
                            IRenderGraph& graph);


    /// Draws what GPU culling kept. @p second_phase draws what its second test added, over the first.
    void emit_visibility_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph,
                              bool second_phase);
    void emit_visibility_resolve_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    void emit_tiny_cluster_pass(ViewState& vs, FrameContext& ctx, IRenderGraph& graph, float tiny_pixels);
    /// Where the pixels' ids start in the pixels arena: see ViewState::pixel_words.
    static uint32_t pixel_ids_word(const ViewState& vs);
    /// Builds the depth pyramid from the hardware's depth, or with @p with_compute from that and
    /// what compute raster drew, before the resolve clears it.
    void emit_depth_pyramid_pass(ViewState& vs, FrameContext& ctx, IRenderGraph& graph, bool with_compute);
    /// Gathers the screen probes' bounce light (light_probes_main_src), before the lighting.
    void emit_light_probes_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Traces and resolves reflections of smooth surfaces (light_probes_main_src with
    /// VELK_REFLECT, reflect_resolve_src), after the probes and before the lighting.
    void emit_reflection_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Short-range horizon-based GTAO + bent normals and 3x3 bilateral blur, before the lighting.
    void emit_gtao_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// The direct light (DirectLight), with what it reads of the path's, before the lighting.
    void emit_direct_rays_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Replaces the final image with the visibility buffer as flat colours.
    void emit_visibility_debug_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                    FrameContext& ctx, uint32_t mode, IRenderGraph& graph);
    /// Draws the bounds of partitioned visuals' partitions over the final image, coloured by
    /// whether they chose again this frame (DebugView::Partition), or with @p tree_level set
    /// the boxes of that level of the trees rays walk over them (DebugView::RayTree), or with
    /// @p top too of the tree over the partitions (DebugView::RayTop).
    void emit_partition_bounds_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                    FrameContext& ctx, IRenderGraph& graph, uint32_t tree_level = kCullNoSlot,
                                    bool top = false);
    /// Draws the edges of the chooser's view over the final image (ICamera::choose_as).
    void emit_chooser_frustum_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                   FrameContext& ctx, IRenderGraph& graph);
    /// Logs how a frame differs from the last, for render tests. See test_diagnostics_compute_src.
    void emit_test_diagnostics_pass(ViewState& vs, const RenderView& render_view, IRenderTarget::Ptr color_target,
                                    FrameContext& ctx, IRenderGraph& graph);

    /// Forward pass for BLEND-mode batches, drawn over the lit composite in
    /// @p color_target with the gbuffer depth bound read-only. No-op when the
    /// view has no transparent batches.
    void emit_transparent_pass(IViewEntry& view, ViewState& vs,
                               const RenderView& render_view,
                               IRenderTarget::Ptr color_target,
                               FrameContext& ctx,
                               IRenderGraph& graph);
};

} // namespace velk

#endif // VELK_UI_DEFERRED_PATH_H
