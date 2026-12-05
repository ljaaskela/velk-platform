#include "path/light_change_list.h"
#include "path/deferred_shared.h"

#include <velk/api/velk.h>

#include <velk-render/frame/compute_shaders.h>
#include <velk-render/frame/light_pool_layout.h>
#include <velk-render/interface/intf_light.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace velk {

void LightChangeList::allocate(IGpuArena& light)
{
    for (auto& list : lists_) {
        if (!list.valid()) list = light.alloc(uint64_t(kLightChangeHeaderWords + kLightChanges * kLightChangeWords) * sizeof(uint32_t));
    }
}

uint32_t LightChangeList::word(uint64_t frame) const
{
    const uint32_t k = static_cast<uint32_t>(frame & 1u);
    return lists_[k].valid() && made_[k] == frame ? static_cast<uint32_t>(lists_[k].offset() / sizeof(uint32_t)) : kLightNone;
}

void LightChangeList::build(const RenderView& render_view, FrameContext& ctx, const vector<aabb>& ray_data_arrived,
                            const ArenaRegion& light_header, const DeferredSwitches& switches)
{
    // What moved comes a frame at a time (render_view.bvh.changed): frames this view made no list
    // for went by unseen, so after any, everything is taken as changed.
    const bool missed = frame_ != kNoLightChangesFrame && frame_ + 1u < ctx.present_counter;
    all_ = false;
    probes_ = false;
    lit_ = false;
    ArenaRegion& list = lists_[ctx.present_counter & 1u];
    if (!list.valid() || !light_header.valid()) return;
    // The change list is in the light arena.
    auto arena = light_arena(ctx);
    if (!arena) return;
    // From here this frame's list is made, changes or none.
    frame_ = ctx.present_counter;

    vector<uint32_t> words(kLightChangeHeaderWords, 0u);
    uint32_t count = 0;
    bool all = render_view.bvh.changed_all || missed;
    const auto add = [&](const float lo[3], const float hi[3], uint32_t light, uint32_t wakes) {
        uint32_t change[kLightChangeWords] = {};
        std::memcpy(change + kChangeMin, lo, sizeof(float) * 3);
        change[kChangeLight] = light;
        std::memcpy(change + kChangeMax, hi, sizeof(float) * 3);
        change[kChangeWakes] = wakes;
        words.insert(words.end(), change, change + kLightChangeWords);
        ++count;
    };
    // What moved, came or went, as boxes; under a pixel on screen it changes no light that shows.
    vector<WorldBox> boxes;
    if (!all) {
        const mat4& vp = render_view.view_projection;
        const float row = std::sqrt(vp(1, 0) * vp(1, 0) + vp(1, 1) * vp(1, 1) + vp(1, 2) * vp(1, 2));
        const float pixel = row > 0.f && render_view.height > 0 ? 2.f / (row * static_cast<float>(render_view.height)) : 0.f;
        const float cam[3] = {render_view.cam_pos.x, render_view.cam_pos.y, render_view.cam_pos.z};
        for (const auto& box : render_view.bvh.changed) {
            float extent = 0.f;
            float distance = 0.f;
            for (int k = 0; k < 3; ++k) {
                extent = std::max(extent, box.max[k] - box.min[k]);
                const float out = std::max(std::max(box.min[k] - cam[k], cam[k] - box.max[k]), 0.f);
                distance += out * out;
            }
            if (extent < pixel * std::sqrt(distance)) continue;
            boxes.push_back(box);
        }
        // Meshes whose ray data came this frame, after their place was listed without it: rays
        // through them found nothing before.
        for (const aabb& b : ray_data_arrived) {
            WorldBox box;
            box.min[0] = b.position.x;
            box.min[1] = b.position.y;
            box.min[2] = b.position.z;
            box.max[0] = b.position.x + b.extent.width;
            box.max[1] = b.position.y + b.extent.height;
            box.max[2] = b.position.z + b.extent.depth;
            boxes.push_back(box);
            if (switches.mesh_trace) {
                VELK_LOG(I, "mesh trace: frame %llu a mesh's ray data came, its box listed as a light change",
                         static_cast<unsigned long long>(ctx.present_counter));
            }
        }
    }
    // Lights, each compared whole with how it was last frame: any change lists it, for the direct
    // light. Whether it also wakes the probes' cells is wakes_of's, which measures from where it
    // last woke them. The record is world space and value-initialised by its producer, so a
    // still light compares equal whatever the camera does.
    const auto& lights = render_view.lights;
    auto& before = lights_;
    bool all_lights = lights.size() != before.size();
    const auto brightness = [](const GpuLight& l) {
        return (0.2126f * l.color_intensity[0] + 0.7152f * l.color_intensity[1] + 0.0722f * l.color_intensity[2])
             * l.color_intensity[3];
    };
    auto& wake_at = wake_at_;
    auto& wake_brightness = wake_brightness_;
    const bool woken = wake_brightness.size() == lights.size();
    const uint32_t directional_type = static_cast<uint32_t>(LightType::Directional);
    vector<uint32_t> changed_lights;
    vector<uint32_t> changed_kind;
    // Directional lights changed only in colour or brightness, by less than wakes the probes.
    vector<uint32_t> direct_lights;
    // VELK_LIGHT_CHANGE_LOG=1 (debug): each light that changed since last frame, a line a frame:
    // how far it moved, its brightness then and now, whether its kind changed, and what became of
    // it; and the reflections' still count (emit_light_reflect_pass).
    const bool log_changes = switches.light_change_log;
    for (size_t i = 0; !all_lights && i < lights.size(); ++i) {
        const GpuLight& a = before[i];
        const GpuLight& b = lights[i];
        if (std::memcmp(&a, &b, sizeof(GpuLight)) == 0) continue;
        const bool same_kind = a.flags[0] == b.flags[0] && std::memcmp(a.direction, b.direction, sizeof(a.direction)) == 0
                            && std::memcmp(a.params, b.params, sizeof(a.params)) == 0;
        const float was = brightness(a);
        const float now = brightness(b);
        const char* fate = "listed";
        // Dark before and after, it changes no light wherever it goes (a light switched off
        // still swaying): not listed, so neither shadows nor the probes' history start over.
        if (was <= 0.f && now <= 0.f) {
            fate = "dark";
        } else if (a.flags[0] == directional_type || b.flags[0] == directional_type) {
            // A directional light reaches every cell: a change of facing or of kind, or of
            // brightness past what wakes the probes, changes everything. Less is the direct
            // light's alone: its entry never wakes a cell (velk_cell_changed takes params.x as
            // a radius).
            const float woke = woken ? wake_brightness[i] : was;
            if (!same_kind || !woken || std::abs(now - woke) > std::max(woke, now) / 16.f) {
                all_lights = true;
                fate = "everything";
            } else {
                direct_lights.push_back(static_cast<uint32_t>(i));
            }
        } else {
            changed_lights.push_back(static_cast<uint32_t>(i));
            if (!same_kind) changed_kind.push_back(static_cast<uint32_t>(i));
        }
        if (log_changes) {
            float moved = 0.f;
            for (int k = 0; k < 3; ++k) moved += (a.position[k] - b.position[k]) * (a.position[k] - b.position[k]);
            VELK_LOG(I, "light change: frame %llu light %u type %u moved %.4f brightness %.4g to %.4g same kind %u %s",
                     static_cast<unsigned long long>(ctx.present_counter), static_cast<unsigned>(i), b.flags[0], std::sqrt(moved),
                     was, now, same_kind ? 1u : 0u, fate);
        }
    }
    before.resize(lights.size());
    if (!lights.empty()) std::memcpy(before.data(), lights.data(), lights.size() * sizeof(GpuLight));
    // VELK_LIGHT_CHANGES_ROOM=N (debug): the list holds at most N changes, to make it overflow.
    const uint32_t room = switches.light_changes_room;
    if (all_lights) all = true;
    // The probes' cells each light wakes (kProbeCellLevels): those a width it moved by since it
    // last woke them, or all of them when its brightness changed by a sixteenth or it changed kind.
    const auto wake_all_at = [&](size_t i) {
        for (uint32_t k = 0; k < kProbeCellLevels; ++k) std::memcpy(&wake_at[(i * kProbeCellLevels + k) * 3], lights[i].position, sizeof(float) * 3);
        wake_brightness[i] = brightness(lights[i]);
    };
    if (!woken) {
        wake_at.resize(lights.size() * kProbeCellLevels * 3);
        wake_brightness.resize(lights.size());
        for (size_t i = 0; i < lights.size(); ++i) wake_all_at(i);
    }
    const auto wakes_of = [&](size_t i) -> uint32_t {
        const GpuLight& b = lights[i];
        const float was = wake_brightness[i];
        const float now = brightness(b);
        bool kind = false;
        for (uint32_t c : changed_kind) kind = kind || c == i;
        if (kind || std::abs(now - was) > std::max(was, now) / 16.f) {
            wake_all_at(i);
            return ~0u;
        }
        uint32_t wakes = 0;
        for (uint32_t k = 0; k < kProbeCellLevels; ++k) {
            float* at = &wake_at[(i * kProbeCellLevels + k) * 3];
            float moved = 0.f;
            for (int c = 0; c < 3; ++c) moved += (at[c] - b.position[c]) * (at[c] - b.position[c]);
            const float width = std::ldexp(1.f, static_cast<int>(k) - 3);
            if (moved < width * width) continue;
            wakes |= 1u << k;
            std::memcpy(at, b.position, sizeof(float) * 3);
        }
        return wakes;
    };
    // The lights that wake cells, those that wake none (the direct light's alone), and of the
    // list, the entries the probes read.
    vector<uint32_t> wake_lights;
    vector<uint32_t> wake_masks;
    if (!all) {
        for (uint32_t i : changed_lights) {
            const uint32_t wakes = wakes_of(i);
            if (wakes != 0) {
                wake_lights.push_back(i);
                wake_masks.push_back(wakes);
            } else {
                direct_lights.push_back(i);
            }
        }
    }
    // Room: the lights that wake cells first, then the boxes, those past the room in one box
    // around them all (only what that box could shadow changes, not everything); then the
    // direct light's lights in what is left. Everything only when what wakes cells leaves no
    // room; the direct light's that do not fit move every block (kChangeListFlagDirectAll).
    if (!all && (wake_lights.size() > room || (wake_lights.size() == room && !boxes.empty()))) all = true;
    bool direct_all = false;
    uint32_t probe_entries = 0;
    if (!all) {
        for (size_t k = 0; k < wake_lights.size(); ++k) {
            const GpuLight& light = lights[wake_lights[k]];
            add(light.position, light.position, wake_lights[k], wake_masks[k]);
        }
        const uint32_t box_room = room - count;
        for (size_t b = 0; b < boxes.size(); ++b) {
            if (b < box_room) {
                add(boxes[b].min, boxes[b].max, kLightNone, ~0u);
                continue;
            }
            uint32_t* last = words.data() + kLightChangeHeaderWords + (count - 1u) * kLightChangeWords;
            for (int k = 0; k < 3; ++k) {
                float lo;
                float hi;
                std::memcpy(&lo, last + kChangeMin + k, sizeof(float));
                std::memcpy(&hi, last + kChangeMax + k, sizeof(float));
                lo = std::min(lo, boxes[b].min[k]);
                hi = std::max(hi, boxes[b].max[k]);
                std::memcpy(last + kChangeMin + k, &lo, sizeof(float));
                std::memcpy(last + kChangeMax + k, &hi, sizeof(float));
            }
            last[kChangeWakes] = ~0u;
        }
        probe_entries = count;
        for (uint32_t i : direct_lights) {
            if (count >= room) {
                direct_all = true;
                break;
            }
            const GpuLight& light = lights[i];
            add(light.position, light.position, i, 0u);
        }
    }
    // Everything changed: every light woke every cell as it is now.
    if (all && woken) {
        for (size_t i = 0; i < lights.size(); ++i) wake_all_at(i);
    }
    // Now and then, how often light changed.
    if (all || count != 0) {
        ++log_frames_;
        log_count_ += all ? 0u : count;
        log_all_ += all ? 1u : 0u;
    }
    // With VELK_LIGHT_LOG_EVERY: the changes over those frames.
    if (switches.light_log_every != 0u && ctx.present_counter >= log_frame_ + switches.light_log_every) {
        if (log_frames_ != 0) {
            VELK_LOG(I, "light changes: in %u of the last %u frames, %u boxes and lights, %u times everything",
                     log_frames_, static_cast<unsigned>(ctx.present_counter - log_frame_), log_count_, log_all_);
        }
        log_frame_ = ctx.present_counter;
        log_frames_ = log_count_ = log_all_ = 0;
    }
    // For the probes' cells: everything changed wakes them all, else the list names what wakes
    // those near it, when it holds anything that wakes. For the reflections: whether any light
    // changed.
    all_ = all;
    probes_ = !all && probe_entries != 0;
    lit_ = all_lights || !changed_lights.empty() || !direct_lights.empty();
    // Written every frame, nothing changed too: the direct light reads this frame's and last
    // frame's.
    words[kChangeListCount] = all ? 0u : count;
    words[kChangeListFlags] = (all ? kChangeListFlagAll : 0u) | (!all && direct_all ? kChangeListFlagDirectAll : 0u);
    if (log_changes && (all || count != 0 || direct_all)) {
        VELK_LOG(I, "light list: frame %llu entries %u for the probes %u boxes %u flags %u",
                 static_cast<unsigned long long>(ctx.present_counter), all ? 0u : count, all ? 0u : probe_entries,
                 static_cast<unsigned>(boxes.size()), words[kChangeListFlags]);
    }
    if (all) words.resize(kLightChangeHeaderWords);
    arena->update_at(list.offset(), words.data(), words.size() * sizeof(uint32_t));
    made_[ctx.present_counter & 1u] = ctx.present_counter;
}

} // namespace velk
