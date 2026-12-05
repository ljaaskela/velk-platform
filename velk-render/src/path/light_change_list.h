#ifndef VELK_RENDER_PATH_LIGHT_CHANGE_LIST_H
#define VELK_RENDER_PATH_LIGHT_CHANGE_LIST_H

#include <velk/api/math_types.h>
#include <velk/vector.h>

#include "path/deferred_switches.h"
#include <velk-render/frame/render_view.h>
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_gpu_arena.h>
#include <velk-render/render_path/frame_context.h>

#include <cstdint>

namespace velk {

/// The frame of a view that has made no change list yet.
inline constexpr uint64_t kNoLightChangesFrame = ~0ull;

/**
 * What changed for the light in a view, listed each frame in the light arena (kLightChangeWords a
 * change), two lists: frame f's in [f & 1]. The probes wake their cells by this frame's; the direct
 * light reads it and last frame's; the reflections take the flags.
 */
class LightChangeList
{
public:
    /// Makes the two lists in the light arena, once. A list that cannot be made stays missing:
    /// word() gives kLightNone for it.
    void allocate(IGpuArena& light);

    /// Lists what changed this frame: the boxes of what moved, came or went, @p ray_data_arrived
    /// (meshes whose ray data came after their place was listed without it), and the lights,
    /// each compared whole with how it was last frame. Sets the flags. With no list or no
    /// @p light_header it makes none, and the flags are clear. Records no pass.
    void build(const RenderView& render_view, FrameContext& ctx, const vector<aabb>& ray_data_arrived,
               const ArenaRegion& light_header, const DeferredSwitches& switches);

    /// The first word of the list made for @p frame, kLightNone when none was made for it.
    uint32_t word(uint64_t frame) const;
    /// Whether everything changed this frame.
    bool all() const { return all_; }
    /// Whether this frame's list names something that wakes the probes' cells (a light with
    /// wakes, or a box).
    bool wakes_probes() const { return probes_; }
    /// Whether any light changed at all this frame.
    bool lit() const { return lit_; }

private:
    ArenaRegion lists_[2];
    /// The frame each list was made for.
    uint64_t made_[2] = {kNoLightChangesFrame, kNoLightChangesFrame};
    /// The lights as they were last frame, each compared whole with this frame's.
    vector<GpuLight> lights_;
    bool all_ = false;
    /// The frame the change list was last made for, kNoLightChangesFrame for none: a view that
    /// made none for frames between missed what moved in them, so its next list says everything
    /// changed.
    uint64_t frame_ = kNoLightChangesFrame;
    bool probes_ = false;
    bool lit_ = false;
    /// For each light, where it was when it last woke the probes' cells of each width
    /// (kProbeCellLevels of three floats), and its brightness when it last woke them all.
    vector<float> wake_at_;
    vector<float> wake_brightness_;
    /// For the log: frames with changes since it last printed, their changes, the times
    /// everything changed, and the frame it last printed.
    uint32_t log_frames_ = 0;
    uint32_t log_count_ = 0;
    uint32_t log_all_ = 0;
    uint64_t log_frame_ = 0;
};

} // namespace velk

#endif // VELK_RENDER_PATH_LIGHT_CHANGE_LIST_H
