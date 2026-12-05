#ifndef VELK_RENDER_PATH_DIRECT_LIGHT_H
#define VELK_RENDER_PATH_DIRECT_LIGHT_H

#include <velk/vector.h>

#include "path/deferred_switches.h"
#include <velk-render/frame/render_view.h>
#include <velk-render/interface/intf_gpu_arena.h>
#include <velk-render/interface/intf_render_graph.h>
#include <velk-render/interface/intf_render_pass.h>
#include <velk-render/interface/intf_render_texture_group.h>
#include <velk-render/render_path/frame_context.h>

#include <cstdint>

namespace velk {

class LightChangeList;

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
    uvec2 size_{};
    uint32_t parity_ = 0;
    uint32_t frames_ = 0;
    uint32_t history_word_ = 0xFFFFFFFFu;
    IRenderPass::Ptr rays_pass_;
    IRenderPass::Ptr filter_pass_;
    /// VELK_DIRECT_RAY_COUNTS=1 (debug): eight slots of counts, a frame's each, and the frame each
    /// slot holds (~0 for none) with that frame's completion marker.
    ArenaRegion ray_counts_;
    uint64_t ray_frame_[8] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull};
    uint64_t ray_marker_[8] = {};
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
