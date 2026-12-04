#ifndef VELK_RENDER_PATH_LIGHT_LOGS_H
#define VELK_RENDER_PATH_LIGHT_LOGS_H

#include <velk/api/velk.h>

#include <velk-render/frame/instance_cull_pass.h>
#include <velk-render/frame/light_pool_layout.h>
#include <velk-render/interface/intf_gpu_arena.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace velk {

/**
 * Logs what the light of the view whose culling is @p state did. Every frame, while VELK_LIGHT_READ
 * names pixels, the probes each read (@p reads, VELK_LIGHT_DEBUG_BLOCK). Every 30 frames, or every
 * VELK_LIGHT_LOG_EVERY (1 for each frame), counted from @p log_frame: the choosing's longest walk,
 * what the light and culling arenas hold, the ray lists, the walk stack, the reflections and the
 * screen probes from @p counts (VELK_PROBE_COUNTS, whose summed words it clears), and the ray top
 * tree. Reads the culling arena through IGpuResourceManager::shared_view.
 */
inline void log_light(const InstanceCullPass& state, const ArenaRegion& counts, const ArenaRegion& reads, uint64_t& log_frame,
                      FrameContext& ctx)
{
    if (!ctx.resources) return;
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t));
    const IGpuArena* culling_arena = ctx.resources->shared_view(IRenderBackend::kGlobalCulling);
    if (!arena || !culling_arena) return;

    // VELK_LIGHT_READ's pixels, every frame: the probes each reads (VELK_PROBE_READ_WORDS), the
    // 3 by 3 as index:weight:luminance, then the one under it as the decide and the trace left it,
    // and its rays.
    if (reads.valid()) {
        uint32_t pixels[kLightReadPixels] = {};
        arena->read_at(reads.offset() + uint64_t(kLightDebugReadPixels) * sizeof(uint32_t), pixels, sizeof(pixels));
        for (uint32_t k = 0; k < kLightReadPixels; ++k) {
            const uint32_t packed = pixels[k];
            if (packed == kLightNone) continue;
            uint32_t p[kLightProbeReadWords] = {};
            arena->read_at(reads.offset() + (uint64_t(kLightDebugProbeReads) + uint64_t(k) * kLightProbeReadWords) * sizeof(uint32_t),
                           p, sizeof(p));
            const auto pf = [&](uint32_t at) {
                float v = 0.f;
                std::memcpy(&v, p + at, sizeof(v));
                return v;
            };
            char probes[640];
            int used = 0;
            for (uint32_t q = 0; q < 9u && used < int(sizeof(probes)); ++q) {
                used += std::snprintf(probes + used, sizeof(probes) - size_t(used), " %d:%.3g:%.3f",
                                      p[1 + q] == kLightNone ? -1 : static_cast<int>(p[1 + q]), pf(10 + q), pf(19 + q));
            }
            VELK_LOG(I, "light read %u,%u probes frame %u:%s", packed & 0xFFFFu, packed >> 16u, p[0], probes);
            // The same probes before the filter: luminance:how(0 rays, 1 cell read, 2 cell added,
            // 3 no surface):samples.
            used = 0;
            for (uint32_t q = 0; q < 9u && used < int(sizeof(probes)); ++q) {
                used += std::snprintf(probes + used, sizeof(probes) - size_t(used), " %.3f:%u:%u", pf(110 + q), p[119 + q] & 255u,
                                      p[119 + q] >> 8u);
            }
            VELK_LOG(I, "light read %u,%u probes raw:%s", packed & 0xFFFFu, packed >> 16u, probes);
            VELK_LOG(I, "light read %u,%u probe decide frame %u mode %u samples %u woken %u from %u cell %u; trace frame %u "
                        "probe %u add %u from %u cell %u, before %.3f %.3f %.3f after %.3f %.3f %.3f, emission ceiling %.3f",
                     packed & 0xFFFFu, packed >> 16u, p[32], p[33], p[34], p[35], p[36], p[37], p[38], p[48], p[39], p[40], p[41],
                     pf(42), pf(43), pf(44), pf(45), pf(46), pf(47), pf(49));
            for (uint32_t ray = 0; ray < 4u; ++ray) {
                const uint32_t b = 50u + ray * 15u;
                VELK_LOG(I, "light read %u,%u probe ray %u: flags %x t %.3f emission %.3f %.3f %.3f direct %.3f %.3f %.3f "
                            "indirect %.3f %.3f %.3f top light %d %.3f at %.3f",
                         packed & 0xFFFFu, packed >> 16u, ray, p[b], pf(b + 1), pf(b + 2), pf(b + 3), pf(b + 4), pf(b + 5), pf(b + 6),
                         pf(b + 7), pf(b + 8), pf(b + 9), pf(b + 10), p[b + 11] == kLightNone ? -1 : static_cast<int>(p[b + 11]),
                         pf(b + 12), pf(b + 13));
            }
        }
    }

    uint64_t log_every = 30u;
    if (const char* every = std::getenv("VELK_LIGHT_LOG_EVERY")) {
        const long n = std::strtol(every, nullptr, 10);
        if (n > 0) log_every = static_cast<uint64_t>(n);
    }
    if (state.cuts.empty() || ctx.present_counter < log_frame + log_every) return;
    log_frame = ctx.present_counter;

    uint32_t longest = 0;
    uint32_t most = 0;
    for (const auto& c : state.cuts) {
        uint32_t words[2] = {};
        culling_arena->read_at(c.region.offset() + uint64_t(kCutLastLongestWalk) * sizeof(uint32_t), words, sizeof(words));
        longest = std::max(longest, words[0]);
        most = std::max(most, words[1]);
    }
    VELK_LOG(I, "choosing: last frame the longest walk of one thread visited %u hierarchy nodes, the most "
                "records one walk chose %u",
             longest, most);

    // What the light and culling arenas hold: in use of their buffers, and this view's part.
    uint64_t cut_bytes = 0;
    for (const auto& c : state.cuts) cut_bytes += c.region.size();
    const uint64_t view_other = state.together.size() + state.item_descriptor_region.size() + state.retest.size()
                              + state.quads.size() + state.ray_top.size() + state.rename_words.size();
    VELK_LOG(I, "light arena: %.1f of %.1f MB in use", double(arena->capacity() - arena->free_bytes()) / 1e6,
             double(arena->capacity()) / 1e6);
    VELK_LOG(I, "culling arena: %.1f of %.1f MB in use; this view's cut stores %.1f MB, other %.1f MB",
             double(culling_arena->capacity() - culling_arena->free_bytes()) / 1e6, double(culling_arena->capacity()) / 1e6,
             double(cut_bytes) / 1e6, double(view_other) / 1e6);

    // The ray lists: records rays trace against all records, from the partitions' states.
    uint32_t traced_records = 0;
    uint32_t all_records = 0;
    uint32_t most_traced = 0;
    uint32_t unsorted = 0;
    uint32_t balanced = 0;
    uint32_t tried_most = 0;
    uint32_t limit_least = 0xFFFFFFFFu;
    for (const auto& c : state.cuts) {
        uint32_t header[kCutHeaderWords] = {};
        culling_arena->read_at(c.region.offset(), header, sizeof(header));
        vector<uint32_t> states(size_t(c.partitions) * kCutPartitionWords);
        culling_arena->read_at(uint64_t(header[kCutStatesWord]) * sizeof(uint32_t), states.data(), states.size() * sizeof(uint32_t));
        for (uint32_t p = 0; p < c.partitions; ++p) {
            const uint32_t ray_count = states[size_t(p) * kCutPartitionWords + kPartRayCount];
            traced_records += ray_count;
            all_records += states[size_t(p) * kCutPartitionWords + kPartCount];
            most_traced = std::max(most_traced, ray_count);
            unsorted += ray_count > kRaySortMax ? 1u : 0u;
            const uint32_t tried = states[size_t(p) * kCutPartitionWords + kPartBalanced];
            if (ray_count > 4u && tried != 0u) {
                ++balanced;
                tried_most = std::max(tried_most, tried);
                // As velk_lbvh_build_bounded: a balanced tree's height and 16 more.
                const uint32_t leaves = (ray_count + 3u) / 4u;
                uint32_t bits = 0;
                while (leaves > 1u && (1u << bits) < leaves) ++bits;
                limit_least = std::min(limit_least, bits + 16u);
            }
        }
    }
    VELK_LOG(I, "ray lists: %u of %u records; at most %u in a partition, %u partitions past %u sorted in their pages, "
                "%u trees balanced for being too deep sorted (sorted heights up to %u, limits from %u)",
             traced_records, all_records, most_traced, unsorted, kRaySortMax, balanced, tried_most,
             balanced != 0u ? limit_least : 0u);

    // The probes' and reflections' counts, as they are now; the summed ones cleared after.
    if (counts.valid()) {
        uint32_t h[kProbeCountWords] = {};
        arena->read_at(counts.offset(), h, sizeof(h));
        // All but the probe reads' word are cleared.
        const uint32_t zeros[kProbeCountDebug] = {};
        arena->update_at(counts.offset(), zeros, sizeof(zeros));
        VELK_LOG(I, "walk stack: deepest %u in the probes; %u entries dropped for a full stack", h[kProbeCountDeepestProbes],
                 h[kProbeCountWalkDropped]);
        {
            const uint32_t* r = h + kProbeCountReflect;
            VELK_LOG(I, "reflections: %u blocks, %u cast a ray, %u of them answered by the screen; by roughness %u under 0.05, "
                        "%u 0.05 to 0.15, %u 0.15 to 0.3; from %u nearer than 5, %u 5 to 20, %u further",
                     r[0], r[1], h[kProbeCountReflectScreen], r[2], r[3], r[1] - r[2] - r[3], r[1] - r[4] - r[5], r[4], r[5]);
        }
        VELK_LOG(I, "probes: %u read their cell without rays, %u added rays to it, %u cast rays alone; %u settled cells woken",
                 h[kProbeCountProbesRead], h[kProbeCountProbesRead + 1u], h[kProbeCountProbesRead + 2u],
                 h[kProbeCountProbesRead + 3u]);
        {
            // Counted only with VELK_PROBE_PRIOR_COUNTS=1 (light_probes_main.glsl).
            const uint32_t* q = h + kProbeCountProbePrior;
            if (q[0] != 0u || q[5] != 0u) {
                VELK_LOG(I, "probes into a new cell: %u, %u found the last frame's probe at their place, %u of them not taken "
                            "for a change since; %u had a cell the next width up, %.1f samples on average; %u adders showed "
                            "the last frame's probe, counted as %.1f frames on average, %u as 8 or more",
                         q[0], q[1], q[2], q[3], q[3] > 0u ? double(q[4]) / double(q[3]) : 0.0, q[5],
                         q[5] > 0u ? double(q[6]) / double(q[5]) : 0.0, q[7]);
            }
        }
        for (uint32_t c = 0; c < 2u; ++c) {
            const uint32_t* w = h + (c == 0u ? kProbeCountWalkProbes : kProbeCountWalkReflect);
            const double walked = std::max(double(w[0]), 1.0);
            VELK_LOG(I, "%s: %u rays; a ray walks %.0f top tree nodes, enters %.1f partitions, walks %.0f of their tree nodes "
                        "and %.0f mesh tree nodes, tests %.0f triangles",
                     c == 0u ? "probe rays" : "reflection rays", w[0], double(w[1]) * 16.0 / walked, double(w[2]) / walked,
                     double(w[3]) * 16.0 / walked, double(w[4]) * 16.0 / walked, double(w[5]) * 16.0 / walked);
        }
    }

    // The top tree's partitions: how many have records for rays, and how much their boxes
    // overlap, as the sum of their volumes over the volume of the box around them all.
    if (state.ray_top.valid()) {
        vector<uint32_t> top(size_t(state.ray_top.size() / sizeof(uint32_t)));
        culling_arena->read_at(state.ray_top.offset(), top.data(), top.size() * sizeof(uint32_t));
        const uint32_t cut_count = top[0];
        const uint32_t leaves = top[1];
        const uint32_t node_count = top[2];
        const size_t nodes_at = kRayTopHeaderWords + size_t(cut_count) * kRayTopCutWords + size_t(leaves) * kRayTopLeafWords;
        double volume = 0.0;
        double lo[3] = {1e30, 1e30, 1e30};
        double hi[3] = {-1e30, -1e30, -1e30};
        uint32_t boxes = 0;
        for (uint32_t n = 0; n < node_count && nodes_at + (size_t(n) + 1u) * kCutNodeWords <= top.size(); ++n) {
            const uint32_t* node = top.data() + nodes_at + size_t(n) * kCutNodeWords;
            for (uint32_t k = 0; k < 2; ++k) {
                if ((node[12u + k] & kCutLeaf) == 0 || node[12u + k] == 0xFFFFFFFFu) continue;
                float b[6];
                std::memcpy(b, node + k * 6u, sizeof(b));
                if (b[0] > b[3] || b[1] > b[4] || b[2] > b[5]) continue;
                volume += double(b[3] - b[0]) * double(b[4] - b[1]) * double(b[5] - b[2]);
                for (int a = 0; a < 3; ++a) {
                    lo[a] = std::min(lo[a], double(b[a]));
                    hi[a] = std::max(hi[a], double(b[3 + a]));
                }
                ++boxes;
            }
        }
        const double around = boxes != 0 ? (hi[0] - lo[0]) * (hi[1] - lo[1]) * (hi[2] - lo[2]) : 0.0;
        VELK_LOG(I, "ray top tree: %u partitions with records for rays of %u, their boxes' volumes %.1f times the "
                    "box around them all (%.0f by %.0f by %.0f)",
                 boxes, leaves, around > 0.0 ? volume / around : 0.0, hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]);
    }
}

} // namespace velk

#endif // VELK_RENDER_PATH_LIGHT_LOGS_H
