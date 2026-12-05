#ifndef VELK_RENDER_PATH_LIGHT_LOGS_H
#define VELK_RENDER_PATH_LIGHT_LOGS_H

#include <velk/api/velk.h>

#include <velk-render/frame/light_pool_layout.h>
#include <velk-render/render_path/frame_context.h>
#include <velk-render/interface/intf_gpu_arena.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace velk {

/**
 * Logs, while VELK_LIGHT_READ names pixels, what the probes each read (@p reads,
 * VELK_LIGHT_DEBUG_BLOCK): the 3 by 3 as index:weight:luminance, then the one under it as the
 * decide and the trace left it, and its rays. For each frame.
 */
inline void log_light_reads(const ArenaRegion& reads, FrameContext& ctx)
{
    if (!reads.valid() || !ctx.resources) return;
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t));
    if (!arena) return;
    {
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
}

/**
 * Logs what the light arena holds in use, and the walk stack, the reflections and the screen
 * probes from @p counts (VELK_PROBE_COUNTS, whose summed words it clears), when it is valid. For
 * a debug switch only: reads the counts back on the CPU.
 */
inline void log_light(const ArenaRegion& counts, FrameContext& ctx)
{
    if (!ctx.resources) return;
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t));
    if (!arena) return;
    VELK_LOG(I, "light arena: %.1f of %.1f MB in use", double(arena->capacity() - arena->free_bytes()) / 1e6,
             double(arena->capacity()) / 1e6);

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
}

} // namespace velk

#endif // VELK_RENDER_PATH_LIGHT_LOGS_H
