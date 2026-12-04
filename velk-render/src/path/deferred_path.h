#ifndef VELK_UI_DEFERRED_PATH_H
#define VELK_UI_DEFERRED_PATH_H

#include <velk/vector.h>

#include <unordered_map>

#include "path/deferred_gbuffer.h"
#include <velk-render/frame/instance_cull.h>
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
    uint32_t pool_word;
    float light_pixels;
    uint32_t cells_header;
    uint32_t light_count;
    uint32_t lights_base;
    uint32_t env_texture_id;
    float env_params[2];
    uint32_t ltc_matrix_id;
    uint32_t ltc_magnitude_id;
    /// VELK_DIRECT_RAYS=1: the first word of the direct rays' counts in the debug arena, whose
    /// frame slots' words 12 and 13 take the transparent rays and lit fragments; 0xFFFFFFFF for none.
    uint32_t ray_counts;
    /// VELK_DIRECT_RAYS=1: the probes' cells' first word in the light arena, the indirect light's
    /// stand-in; 0xFFFFFFFF for none.
    uint32_t probe_cells;
    uint32_t area;  ///< Not pushed: with the area lights' code.
    uint32_t lit;   ///< Not pushed: lit at all.
};
inline constexpr uint32_t kTransparentLitPushBytes = 12 * sizeof(uint32_t);

/// ViewState::light_changes_frame of a view that has made no change list yet.
inline constexpr uint64_t kNoLightChangesFrame = ~0ull;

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
    /// Whether a light moves, for its shadow map. A light that moves gets a map at once
    /// (Moving); once it has stood still for kLightStillFrames it hands its shadows back to the
    /// light points (HandingBack), and after kLightHandBackFrames more it is Still again.
    struct LightMotion
    {
        enum class State : uint8_t { Still, Moving, HandingBack };
        State state = State::Still;
        uint32_t still_frames = 0;
    };

    struct ViewState
    {
        IRenderTextureGroup::Ptr gbuffer;
        // Recorded after gbuffer creation; consumed by the passes for sizing.
        uvec2 gbuffer_size{};

        /// The lit image, HDR. Recreated on size change.
        IRenderTarget::Ptr deferred_output;
        IGpuTexture* deferred_output_tex = nullptr;
        uvec2 deferred_output_size{};
        /// The light on the surface, for far instances in front of it: indirect light in
        /// rgb, and in alpha the share of direct light that gets through. Same size.
        uvec2 output_size{};
        /// What the lighting pass blits to; a new one re-records it.
        IGpuTexture* last_output_dst = nullptr;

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
        IRenderPass::Ptr light_claim_pass;
        /// The search: lays out the records the claim put on its list and makes the pieces it
        /// asked for (light_search_src).
        IRenderPass::Ptr light_search_pass;
        /// The claim over blended surfaces' fragments (light_claim_blended_src), before the
        /// search: rebuilt with the transparent pass, or when the depth it tests against or what
        /// it pushes changes.
        IRenderPass::Ptr light_claim_blended_pass;
        uint32_t light_claim_blended_recorded[3] = {};
        IGpuTexture* last_claim_blended_depth = nullptr;
        /// The light trace: its dispatches' sizes, then the one values, then the points.
        IRenderPass::Ptr light_trace_pass;
        /// What changed this frame for the light (kLightChangeWords a change), and the lights as
        /// each was when last listed as changed. See light_changes_main_src.
        ArenaRegion light_changes;
        vector<GpuLight> light_changes_lights;
        /// Whether a light was listed as changed this frame; whether everything changed this
        /// frame, or the change list names what did; and the frame everything last changed, from
        /// which all the probes' cells take new rays again (kProbeCellWoken).
        bool lights_moved = false;
        bool light_changes_all = false;
        /// The frame the change list was last made for, kNoLightChangesFrame for none: a view
        /// that made none for frames between missed what moved in them, so its next list says
        /// everything changed.
        uint64_t light_changes_frame = kNoLightChangesFrame;
        /// Whether a moving directional light with a map was listed: its bounce changes everywhere.
        bool light_changes_sun = false;
        /// What a directional light's cascades hold this frame, from and to along the view, and the
        /// far clip (deferred_light_maps.cpp's sun_reach).
        float sun_near = 1.f;
        float sun_reach = 1000.f;
        float sun_far = 1000.f;
        bool light_changes_listed = false;
        uint32_t probe_cells_woken = 0;
        /// For each light, where it was when it last woke the probes' cells of each width
        /// (kProbeCellLevels of three floats), and its brightness when it last woke them all.
        vector<float> probe_wake_at;
        vector<float> probe_wake_brightness;
        /// The probes that cast rays this frame (kProbeListHeaderWords, then kProbeListEntryWords
        /// a probe).
        ArenaRegion light_probe_list;
        /// The probes' cells (kProbeCellSlots of kProbeCellWords), kept in world space.
        ArenaRegion probe_cells;
        IRenderPass::Ptr light_changes_pass;
        /// Each light as it was last frame, and whether it moves (LightMotion), for its shadow map.
        vector<GpuLight> light_motion_lights;
        vector<LightMotion> light_motion;
        /// The lights with a shadow map this frame (kLightMapTable), their caster lists
        /// (kLightCastersWords each, kLightMapLights of them), and how many it lists.
        ArenaRegion light_map_table;
        ArenaRegion light_casters;
        uint32_t light_map_count = 0;
        /// Which light each of them is, in the frame's lights.
        vector<uint32_t> light_map_lights;
        /// The lights that stopped moving this frame, whose points the light changes make due.
        vector<uint32_t> light_handing_back;
        /// For the log: pixels whose points were still pending as a light gave back its map.
        uint64_t light_map_pending = 0;
        IRenderPass::Ptr light_cull_pass;
        /// Whether the light cull ran this frame: without it no list is known, and no light reads
        /// a map.
        bool light_cull_ran = false;
        /// The maps' atlas (kLightMapTilePixels tiles, kLightMapAtlasColumns a row): the distance
        /// from each light to its nearest caster, and the depth its faces are drawn with.
        IRenderTextureGroup::Ptr light_atlas;
        IRenderPass::Ptr light_maps_pass;
        /// Whether the lighting pass was recorded with the shaders that read the maps.
        bool lighting_maps = false;
        /// Whether reflections are traced (ICamera::traced_reflections).
        bool traced_reflections = true;
        /// For the log: lights that started moving, stopped, and came back to the light points
        /// since it last printed, and the frame it last printed.
        uint32_t light_motion_started = 0;
        uint32_t light_motion_stopped = 0;
        uint32_t light_motion_static = 0;
        uint64_t light_motion_log_frame = 0;
        /// For the log: frames with changes since it last printed, their changes, the times
        /// everything changed, and the frame it last printed.
        uint32_t light_change_frames = 0;
        uint32_t light_change_count = 0;
        uint32_t light_change_all = 0;
        uint64_t light_change_log_frame = 0;
        uint32_t light_claim_recorded[8] = {};  ///< What the light claim pass was recorded with.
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
        uint32_t lighting_shadow_word = 0;  ///< The soft shadows' word the lighting pass was recorded with.
        /// The soft shadows from the points of light (emit_shadow_soft_passes): their words in the
        /// light arena (VELK_SHADOW_SOFT_GLSL), for a G-buffer of `shadow_soft_size`, and
        /// `shadow_soft_word` their first word while the lighting takes them this frame, else
        /// kLightNone.
        ArenaRegion shadow_soft;
        uvec2 shadow_soft_size{};
        uint32_t shadow_soft_word = 0xFFFFFFFFu;
        /// The soft shadows' lights and tiles, then their softening.
        IRenderPass::Ptr shadow_pass;
        IRenderPass::Ptr direct_rays_pass;
        IRenderPass::Ptr visibility_debug_pass;
        IRenderPass::Ptr chooser_frustum_pass;
        IRenderPass::Ptr partition_bounds_pass;
        /// The light header in the light arena, whose word 18 is where the light grid is.
        /// See CELLS_HEADER.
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

        /// The light of the kept cut's records (light_claim_src), in the light arena; each frame
        /// its pages no record names are freed (emit_light_records_pass).
        LightPool light_pool;
        /// The light of the kept cut's records by place (VELK_RECORD_LIGHT), made again with the
        /// cut: its entries, and the cut it was made for.
        ArenaRegion record_light;
        uint32_t record_light_entries = 0;
        uint32_t record_light_cut = 0xFFFFFFFFu;
        /// The light of the quad trees' nodes (VELK_NODE_LIGHT): its entries, and the partition
        /// table entries it has a seen generation for.
        ArenaRegion node_light;
        uint32_t node_light_entries = 0;
        uint32_t node_light_partitions = 0;
        /// Whether the pool and both tables are there: the light's passes run only then.
        bool light_ready = false;
        /// The light's pass after the culling's (emit_light_records_pass), and what it was
        /// recorded with.
        IRenderPass::Ptr light_records_pass;
        uint32_t light_records_recorded[10] = {};
        IGpuBuffer* light_records_buffer = nullptr;
        size_t light_records_buffer_size = 0;
        /// While VELK_QUAD_REBUILD is set: the snapshots of the node light the light pass takes
        /// after its reset, in the debug arena (log_node_snapshots), and for each slot of their
        /// ring the tag of the frame that names it, 0 for none, and that frame's completion marker.
        static constexpr uint32_t kNodeSnapshotSlots = 8;
        ArenaRegion node_snapshot;
        uint32_t node_snapshot_tags[kNodeSnapshotSlots] = {};
        uint64_t node_snapshot_markers[kNodeSnapshotSlots] = {};

        /// Cached lighting (compute + blit) pass. Rebuilt only when `lighting_dirty` is set
        /// by `on_render_state_changed` (camera / batch / lights change), by gbuffer /
        /// output_size recreation, or by a new blit target.
        IRenderPass::Ptr cached_lighting_pass;
        bool lighting_dirty = true;
        /// Which lighting-shader variant this view last used. The analytic
        /// area-light path is compiled in only when the view has an area
        /// light, so a change here swaps the pipeline.
        bool had_area_light = false;

        /// Cached transparent (blended) forward pass: draws BLEND-mode batches
        /// over the lit composite, depth-testing the retained gbuffer depth
        /// without writing it. Rebuilt on the same triggers as the gbuffer pass
        /// (batch / material / camera change, resize), plus when the composite
        /// target it draws into is recreated.
        IRenderPass::Ptr cached_transparent_pass;
        bool transparent_dirty = true;
        TransparentLitPushC transparent_lit_recorded{};
        /// VELK_DIRECT_RAYS=1: the transparent pipelines' tag for the walk and the frame's
        /// intersects they were built with, 0 without.
        uint64_t transparent_traced_tag = 0;

        /// With VELK_SHADOW_KEY_COUNTS, how the softening decided its taps, in the debug arena
        /// (velk_shadow_key_alike), the frame they were last logged and what they were then.
        ArenaRegion shadow_key_counts;
        uint64_t shadow_key_logged = 0;
        uint32_t shadow_key_last[4] = {};
        /// VELK_DIRECT_RAYS=1 (debug): eight slots of counts, a frame's each, and the frame each
        /// slot holds (~0 for none) with that frame's completion marker.
        ArenaRegion direct_ray_counts;
        uint64_t direct_ray_frame[8] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull};
        uint64_t direct_ray_marker[8] = {};
        /// VELK_DIRECT_RAYS=1 (debug): the blocks' words and two histories in the light arena
        /// (VELK_DIRECT_LIGHT_GLSL), for a G-buffer of `direct_size`; the history this frame
        /// writes, and how many frames have written one since they were made (the last frame's
        /// is read from the second).
        ArenaRegion direct_words;
        uvec2 direct_size{};
        uint32_t direct_parity = 0;
        uint32_t direct_frames = 0;
        /// The first word of the history the lighting reads this frame, kLightNone for none.
        uint32_t direct_history_word = 0xFFFFFFFFu;
        IRenderPass::Ptr direct_filter_pass;
        /// VELK_DIRECT_TRACE (debug): the filter's records of the traced pixels, a frame slot each
        /// as the counts have.
        ArenaRegion direct_trace_words;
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

    /// Creates and uploads the LTC tables once. Returns false if they are
    /// unavailable, in which case area lights fall back to diffuse only.
    bool ensure_ltc_tables(FrameContext& ctx, IRenderGraph& graph);

    /// Resolves the deferred-lighting compute pipeline for the active
    /// snippet set, compiling on a (weak) cache miss. Returns a strong Ptr
    /// the caller must keep alive (the lighting pass holds it). With `reads` (VELK_LIGHT_READ),
    /// the lighting that also counts the pixels' lights still waiting for their points' rays.
    IGpuPipeline::Ptr ensure_pipeline(FrameContext& ctx, bool with_area_lights, bool reads, bool maps);

    /// Allocates the light changes and the screen probes' words in the light arena, the pixel
    /// words in the pixels arena, compute raster's list in the culling arena and the render
    /// tests' in the debug arena, for a frame of @p size. From reserve.
    void ensure_arena_words(ViewState& vs, FrameContext& ctx, uvec2 size);
    /// Makes the soft shadows' words (ViewState::shadow_soft) for a view of @p size with a light
    /// that has a size, in reserve: growing the light arena while passes are emitted would leave
    /// those recorded before naming the old buffer.
    void ensure_shadow_soft(ViewState& vs, const RenderView& render_view, FrameContext& ctx, uvec2 size);
    /// Builds the grid of lights by where they reach and writes it to the light arena,
    /// growing its region as needed. From reserve. See VELK_LIGHT_GRID_GLSL.
    void build_light_grid(ViewState& vs, const RenderView& render_view, FrameContext& ctx);
    /// The depth pyramid's region in the depth pyramid arena, for a frame of @p size. From reserve.
    void ensure_depth_pyramid(ViewState& vs, FrameContext& ctx, uvec2 size);
    /// The light pool and the light of the kept cut's records and of the quad trees' nodes, in
    /// the light arena: made, grown or made again as the cut and the scene's trees ask. From
    /// reserve, after the culling's.
    void reserve_light(ViewState& vs, const RenderView& render_view, FrameContext& ctx);
    /// Tells the view's shaders where its records and their light, and its nodes' light, are
    /// (FrameGlobals::record_pool, record_light, node_light), in its globals and its chooser's.
    void publish_light(ViewState& vs, const RenderView& render_view, FrameContext& ctx);
    /// The light's pass after the culling's: the nodes' light of quad trees built or numbered
    /// again started over (light_node_reset_src), each place the cut wrote given its light from
    /// the record it was (light_carry_src), then the pages the records name marked
    /// (light_mark_src), the pieces kept (light_pieces_src) and the rest freed (light_sweep_src).
    void emit_light_records_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph,
                                 uint32_t cull_globals);
    /// While VELK_QUAD_REBUILD is set: names this frame's snapshot of the view's node light
    /// (light_node_snapshot_src) and logs those of earlier frames the GPU has finished.
    void log_node_snapshots(ViewState& vs, IViewEntry& entry, FrameContext& ctx);
    /// The view's light pool's word for the passes, kLightNone while the light is not ready.
    static uint32_t light_pool_word(const ViewState& vs);

    IRenderTextureGroup* ensure_gbuffer(ViewState& vs, int width, int height,
                                        FrameContext& ctx, IRenderGraph& graph);

    /// Makes deferred_output the size of the G-buffer, which the lighting pass and the debug
    /// views write.
    void ensure_deferred_output(ViewState& vs, int w, int h, IRenderGraph& graph);
    /// Lights the G-buffer into deferred_output, shadows from the points of light, and blits
    /// it to @p color_target.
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
    /// Gives each kept cut record a pixel shows its light in the view's light pool, the first
    /// time one does (light_claim_src).
    void emit_light_claim_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Lists what changed this frame and makes the light it could alter due again
    /// (light_changes_main_src), before the claim. Nothing when nothing changed.
    void emit_light_changes_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Follows which lights move (LightMotion) and lists those with a shadow map this frame
    /// (kLightMapTable), before any pass is recorded.
    void update_light_motion(ViewState& vs, const RenderView& render_view, FrameContext& ctx);
    /// Lists the casters of each light with a shadow map (light_cull_main_src), after culling
    /// built the rays' lists; and now and then logs what they hold.
    void emit_light_cull_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Draws each listed light's shadow map faces into its tiles of the atlas from its caster
    /// list (light_map_vertex_src), after the light cull.
    void emit_light_maps_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Gathers the screen probes' bounce light (light_probes_main_src), before the lighting.
    void emit_light_probes_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// Traces and resolves reflections of smooth surfaces (light_probes_main_src with
    /// VELK_REFLECT, reflect_resolve_src), after the probes and before the lighting.
    void emit_reflection_pass(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
    /// The soft shadows from the points of light, before the lighting: the lights with a size each
    /// pixel gets (shadow_pack_main_src), the tiles near an edge of one (shadow_tiles_main_src)
    /// and those softened over their penumbrae (shadow_soften_main_src), with no rays. Nothing
    /// without such a light.
    void emit_shadow_soft_passes(ViewState& vs, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph);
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
