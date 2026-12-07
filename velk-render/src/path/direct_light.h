#ifndef VELK_RENDER_PATH_DIRECT_LIGHT_H
#define VELK_RENDER_PATH_DIRECT_LIGHT_H

#include <velk/vector.h>

#include "path/deferred_switches.h"
#include <velk-render/frame/direct_light_layout.h>
#include <velk-render/frame/render_view.h>
#include <velk-render/interface/intf_gpu_arena.h>
#include <velk-render/interface/intf_render_graph.h>
#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/interface/intf_render_texture_group.h>
#include <velk-render/render_path/frame_context.h>

#include <velk-render/gpu_data.h>

#include <cstddef>
#include <cstdint>

namespace velk {

class LightChangeList;

/// CPU mirror of the direct rays' push constants (direct_push_constants.glsl, VELK_DIRECT_RAYS_PC).
/// Words that index an arena say which; kLightNone is none.
VELK_GPU_STRUCT DirectRaysPushC {
    uint32_t globals_base;
    uint32_t width;
    uint32_t height;
    uint32_t light_count;
    uint32_t lights_base;
    uint32_t cells_header;      ///< Light arena: the light header.
    float env_params[2];        ///< Intensity, rotation in radians.
    uint32_t env_texture_id;
    uint32_t albedo_tex_id;
    uint32_t normal_tex_id;
    uint32_t worldpos_tex_id;
    uint32_t material_tex_id;
    uint32_t emissive_tex_id;
    uint32_t specular_tex_id;
    uint32_t ltc_matrix_id;     ///< 0 without area lights.
    uint32_t ltc_magnitude_id;
    uint32_t blocks_word;       ///< Light arena: the blocks' words.
    uint32_t changes_now;       ///< Light arena: this frame's change list.
    uint32_t changes_last;      ///< Light arena: last frame's change list.
    uint32_t fast_table;        ///< Light arena: VELK_DIRECT_FAST's table.
    uint32_t counts_word;       ///< Debug arena: this frame's slot of the ray counts.
    uint32_t trial_word;        ///< Debug arena: this frame's slot of the gradient's or reuse trial's counts.
    uint32_t trial_rect[2];     ///< The trial's rectangle: its two corners, x | y << 16.
    uint32_t vis_table;         ///< Light arena: world-space cell-light visibility hash table (kDirectVisBuckets words).
};
static_assert(offsetof(DirectRaysPushC, globals_base) == 0 && offsetof(DirectRaysPushC, width) == 4
                  && offsetof(DirectRaysPushC, height) == 8 && offsetof(DirectRaysPushC, light_count) == 12
                  && offsetof(DirectRaysPushC, lights_base) == 16 && offsetof(DirectRaysPushC, cells_header) == 20
                  && offsetof(DirectRaysPushC, env_params) == 24 && offsetof(DirectRaysPushC, env_texture_id) == 32
                  && offsetof(DirectRaysPushC, albedo_tex_id) == 36 && offsetof(DirectRaysPushC, normal_tex_id) == 40
                  && offsetof(DirectRaysPushC, worldpos_tex_id) == 44 && offsetof(DirectRaysPushC, material_tex_id) == 48
                  && offsetof(DirectRaysPushC, emissive_tex_id) == 52 && offsetof(DirectRaysPushC, specular_tex_id) == 56
                  && offsetof(DirectRaysPushC, ltc_matrix_id) == 60 && offsetof(DirectRaysPushC, ltc_magnitude_id) == 64
                  && offsetof(DirectRaysPushC, blocks_word) == 68 && offsetof(DirectRaysPushC, changes_now) == 72
                  && offsetof(DirectRaysPushC, changes_last) == 76 && offsetof(DirectRaysPushC, fast_table) == 80
                  && offsetof(DirectRaysPushC, counts_word) == 84 && offsetof(DirectRaysPushC, trial_word) == 88
                  && offsetof(DirectRaysPushC, trial_rect) == 92 && offsetof(DirectRaysPushC, vis_table) == 100,
              "DirectRaysPushC does not match direct_push_constants.glsl");
// The scalar block puts the vec2 at its offset as it is; kept on an 8 byte boundary all the same.
static_assert(offsetof(DirectRaysPushC, env_params) % 8 == 0, "DirectRaysPushC env_params misaligned");
static_assert(sizeof(DirectRaysPushC) == 112 && sizeof(DirectRaysPushC) <= 128, "DirectRaysPushC size");

/// CPU mirror of the direct filter's push constants (direct_push_constants.glsl,
/// VELK_DIRECT_FILTER_PC). Words that index an arena say which; kLightNone is none.
VELK_GPU_STRUCT DirectFilterPushC {
    uint32_t globals_base;
    uint32_t width;
    uint32_t height;
    uint32_t lights_base;
    float env_params[2];        ///< Intensity, rotation in radians.
    uint32_t env_texture_id;
    uint32_t albedo_tex_id;
    uint32_t normal_tex_id;
    uint32_t worldpos_tex_id;
    uint32_t material_tex_id;
    uint32_t specular_tex_id;
    uint32_t blocks_word;       ///< Light arena: the blocks' words.
    uint32_t history_out;       ///< Light arena: the history this frame writes.
    uint32_t history_last;      ///< Light arena: last frame's history.
    uint32_t counts_word;       ///< Debug arena: the filter's part of this frame's ray counts slot.
    uint32_t trace_word;        ///< Debug arena: VELK_DIRECT_TRACE's records.
    uint32_t trace_pixels[kDirectTracePixels];   ///< VELK_DIRECT_TRACE's pixels, x | y << 16.
};
static_assert(offsetof(DirectFilterPushC, globals_base) == 0 && offsetof(DirectFilterPushC, width) == 4
                  && offsetof(DirectFilterPushC, height) == 8 && offsetof(DirectFilterPushC, lights_base) == 12
                  && offsetof(DirectFilterPushC, env_params) == 16 && offsetof(DirectFilterPushC, env_texture_id) == 24
                  && offsetof(DirectFilterPushC, albedo_tex_id) == 28 && offsetof(DirectFilterPushC, normal_tex_id) == 32
                  && offsetof(DirectFilterPushC, worldpos_tex_id) == 36 && offsetof(DirectFilterPushC, material_tex_id) == 40
                  && offsetof(DirectFilterPushC, specular_tex_id) == 44 && offsetof(DirectFilterPushC, blocks_word) == 48
                  && offsetof(DirectFilterPushC, history_out) == 52 && offsetof(DirectFilterPushC, history_last) == 56
                  && offsetof(DirectFilterPushC, counts_word) == 60 && offsetof(DirectFilterPushC, trace_word) == 64
                  && offsetof(DirectFilterPushC, trace_pixels) == 68,
              "DirectFilterPushC does not match direct_push_constants.glsl");
static_assert(offsetof(DirectFilterPushC, env_params) % 8 == 0, "DirectFilterPushC env_params misaligned");
static_assert(sizeof(DirectFilterPushC) == 80 && sizeof(DirectFilterPushC) <= 128, "DirectFilterPushC size");

/**
 * The direct light of a view: one shadow ray per 2 by 2 pixel block (direct_rays_main_src), then
 * each pixel's light from those (direct_filter_main_src), before the lighting. Owns the blocks'
 * words and two histories in the light arena, its two passes, and while its debug switches are
 * on, their counts and records in the debug arena.
 */
class DirectLight
{
public:
    /// Makes the blocks' words and two histories (VELK_DIRECT_LIGHT_GLSL) for a G-buffer of
    /// @p size, again for a new size with no history, and the debug words @p switches ask for.
    /// Before any pass is recorded.
    void ensure_words(FrameContext& ctx, uvec2 size, const DeferredSwitches& switches);

    /// What the passes read that the deferred path owns.
    struct Inputs
    {
        IRenderTextureGroup::Ptr gbuffer;
        uvec2 gbuffer_size{};
        /// The light header (CELLS_HEADER) in the light arena.
        const ArenaRegion* light_header = nullptr;
        /// This frame's and last frame's change lists.
        const LightChangeList* changes = nullptr;
        /// Whether the view is chosen as another camera, for the passes' names.
        bool chosen_by_other = false;
        /// Whether the view has an area light, which the rays evaluate in closed form as the
        /// lighting does, and a light with a size, whose penumbras the filter reaches across.
        bool has_area_light = false;
        bool has_sized_light = false;
        /// VELK_DIRECT_FAST's table of sample places in the light arena, kLightNone without.
        uint32_t fast_table = 0xFFFFFFFFu;
        /// The LTC tables for area lights, 0 without.
        uint32_t ltc_matrix_id = 0;
        uint32_t ltc_magnitude_id = 0;
    };
    /// Whether the passes have what they need: the G-buffer, the light header, the change list,
    /// and the words made for the G-buffer's size.
    bool ready(const Inputs& in) const;
    /// Records the rays and the filter. Without what they need (ready), records nothing and gives
    /// no history this frame (history_word).
    void emit(const Inputs& in, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph,
              const DeferredSwitches& switches);

    /// The first word of the history the lighting reads this frame, kLightNone for none.
    uint32_t history_word() const { return history_word_; }
    /// With VELK_DIRECT_RAY_COUNTS, the first word of frame @p frame's slot of the counts in the
    /// debug arena, which the lighting and the transparent pass add to; kLightNone without.
    uint32_t ray_counts_word(uint64_t frame) const;

private:
    /// The blocks' words, then the two histories, then with VELK_DIRECT_GRADIENT the records, for
    /// a G-buffer of `size_`; the history this frame writes, and how many frames have written one
    /// since they were made (the last frame's is read from the second).
    ArenaRegion words_;
    /// World-space cell-light visibility feedback table (kDirectVisBuckets uint32s in the light arena).
    ArenaRegion vis_table_;
    uvec2 size_{};
    uint32_t parity_ = 0;
    uint32_t frames_ = 0;
    uint32_t history_word_ = 0xFFFFFFFFu;
    IRenderPass::Ptr rays_pass_;
    IRenderPass::Ptr filter_pass_;
    /// VELK_DIRECT_RAY_COUNTS=1 (debug): eight slots of counts, a frame's each, and the frame each
    /// slot holds (~0 for none) with that frame's completion marker.
    ArenaRegion ray_counts_;
    uint64_t ray_frame_[kDirectRaySlots] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull};
    uint64_t ray_marker_[kDirectRaySlots] = {};
    /// VELK_DIRECT_TRACE (debug): the filter's records of the traced pixels, a frame slot each as
    /// the counts have.
    ArenaRegion trace_words_;
    /// VELK_DIRECT_GRADIENT=1 (debug): the replay's counts, a frame slot each as the counts have;
    /// the records are after the histories in `words_`.
    ArenaRegion gradient_counts_;
    /// VELK_DIRECT_REUSE=1 (debug): the trial's counts, a frame slot each as the counts have, and
    /// their sums over the frames counted so far.
    ArenaRegion reuse_counts_;
    vector<int64_t> reuse_totals_;
    uint64_t reuse_frames_ = 0;
};

} // namespace velk

#endif // VELK_RENDER_PATH_DIRECT_LIGHT_H
