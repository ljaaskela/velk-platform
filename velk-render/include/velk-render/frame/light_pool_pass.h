#ifndef VELK_RENDER_FRAME_LIGHT_POOL_PASS_H
#define VELK_RENDER_FRAME_LIGHT_POOL_PASS_H

#include <velk-render/frame/instance_cull_pass.h>
#include <velk-render/frame/light_pool.h>

namespace velk {

/**
 * The light pool of the view whose culling is @p culling, in the light arena: made with a segment
 * on its first use, grown when records asked for pages that were not there, its budget in rays
 * kept to its trace's time target, and its counts logged now and then, with the culling's that go
 * with them, which it reads through IGpuResourceManager::shared_view. Called in reserve, after
 * reserve_instance_cull; nothing until the view has a kept cut.
 */
inline void reserve_light_pool(LightPool& pool, const InstanceCullPass& culling, FrameContext& ctx)
{
    const InstanceCullPass& state = culling;
    if (state.cuts.empty() || !ctx.resources || !ctx.backend) {
        return;
    }
    auto arena = ctx.resources->shared_arena(IRenderBackend::kGlobalLight, "light", sizeof(uint32_t));
    const IGpuArena* culling_arena = ctx.resources->shared_view(IRenderBackend::kGlobalCulling);
    if (!arena || !culling_arena) {
        return;
    }
    // The light pool, with a segment to start, and more when records asked for pages that were
    // not there. Its pages are swept every frame, so a new segment's are free on the next.
    if (ensure_light_pool(pool, *arena, ctx.backend->device_memory_bytes(), ctx.backend->compute_fill_threads())) {
        // Its budget in rays, by what the view's trace took: the GPU time of its pass, which traces
        // the one values and the points.
        const char* trace_pass = state.chosen_by_other ? "other:deferred.light_trace" : "deferred.light_trace";
        float trace_ms = 0.f;
        for (const auto& t : ctx.backend->last_gpu_timings()) {
            if (!t.parent && std::strcmp(t.label, trace_pass) == 0) trace_ms += t.ms;
        }
        adjust_light_rays(pool, *arena, trace_ms, pool.target_ms);
        if (pool.segments.empty()) {
            // A development aid: VELK_LIGHT_POOL_START starts the pool with that many segments.
            uint32_t start = 1u;
            if (const char* text = std::getenv("VELK_LIGHT_POOL_START")) {
                const long n = std::strtol(text, nullptr, 10);
                if (n > 1) start = static_cast<uint32_t>(n);
            }
            grow_light_pool(pool, *arena, start);
            VELK_LOG(I, "light pool: the trace fills the device at %u threads", pool.fill);
        } else if (ctx.present_counter >= pool.check_frame + 4u) {
            pool.check_frame = ctx.present_counter;
            // The most any frame since the last look asked for and did not get.
            const uint64_t wanted_at = pool.header.offset() + uint64_t(kLightPoolMostPagesWanted) * sizeof(uint32_t);
            uint32_t wanted = 0;
            arena->read_at(wanted_at, &wanted, sizeof(wanted));
            if (wanted != 0) {
                const uint32_t none = 0;
                arena->update_at(wanted_at, &none, sizeof(none));
            }
            uint32_t free_pages = 0;
            arena->read_at(pool.header.offset() + uint64_t(kLightPoolFreePages) * sizeof(uint32_t), &free_pages, sizeof(free_pages));
            // Short for long without a frame asking for more: under a sixteenth free for
            // kLightPoolAheadFrames, which the sweep had at its shortest keep (velk_pieces_keep_frames)
            // to free what is out of view, so that what holds the pool is what is read. A quarter
            // more, then, before a burst finds it full; at most once every kLightPoolAheadEvery
            // frames.
            const bool low = free_pages * 16u < pool.pages();
            if (!low) {
                pool.low_since = 0;
            } else if (pool.low_since == 0) {
                pool.low_since = ctx.present_counter;
            } else if (wanted == 0 && ctx.present_counter >= pool.low_since + kLightPoolAheadFrames
                       && ctx.present_counter >= pool.ahead_frame + kLightPoolAheadEvery && pool.segments.size() < pool.max_segments) {
                pool.ahead_frame = ctx.present_counter;
                pool.low_since = 0;
                const uint32_t added = grow_light_pool(pool, *arena, (pool.pages() / 4u + kLightSegmentPages - 1u) / kLightSegmentPages);
                VELK_LOG(I, "light pool +%u to %u pg ahead: %u free for %u frames", added, pool.pages(), free_pages,
                         kLightPoolAheadFrames);
            }
            // Short only when frames still asked for pages that were not there a check after the
            // first that did: a frame asking makes the sweep give back what pieces out of view hold
            // (velk_pieces_keep_frames), which may be room enough.
            // Frames still in flight when it last grew asked before its new pages were on the
            // stack: the check after a growth does not count.
            const bool settling = ctx.present_counter < pool.grew_frame + 8u;
            if (!settling) {
                pool.short_checks = wanted != 0 ? pool.short_checks + 1u : 0u;
            }
            if (!settling && pool.short_checks >= 2u && pool.segments.size() < pool.max_segments) {
                pool.grew_frame = ctx.present_counter;
                // What was asked for, and a segment more. Still short at the next check, at least
                // half the pool again: a frame asks for at most its split list's worth
                // (VELK_LIGHT_SPLIT_CAPACITY), far less than a new view wants, so that the pool
                // reaches it in a few steps.
                uint32_t asked = wanted + kLightSegmentPages;
                if (pool.short_checks > 2u) {
                    asked = std::max(asked, pool.pages() / 2u);
                }
                const uint32_t added = grow_light_pool(pool, *arena, (asked + kLightSegmentPages - 1u) / kLightSegmentPages);
                VELK_LOG(I, "light pool +%u to %u pg: %u pages asked for were not there, %u checks in a row, %u free at the "
                            "last sweep",
                         added, pool.pages(), wanted, pool.short_checks, free_pages);
            }
        }
        // VELK_LIGHT_RECEIVERS' counts, every frame: one frame's, as the sweep's begin copied them
        // with the frame they are of, by receiver size (under 8 px, 8 to 32, 32 or more, not known).
        if (pool.header.valid() && pool.receivers && pool.debug.valid()) {
            uint32_t c[kLightReceiverWords] = {};
            arena->read_at(pool.debug.offset() + uint64_t(kLightDebugLastReceivers) * sizeof(uint32_t), c, sizeof(c));
            uint32_t last[3] = {};
            arena->read_at(pool.debug.offset() + uint64_t(kLightDebugLastRaysCast) * sizeof(uint32_t), last, sizeof(last));
            const uint32_t* px = c + kLightReceiverPixels;
            const uint32_t* rays = c + kLightReceiverRays;
            const uint32_t* steps = c + kLightReceiverSteps;
            const uint32_t* entries = c + kLightReceiverEntries;
            // The same frame's trace list, as the sweep's begin copied it (LAST_TRACES).
            uint32_t listed = 0;
            arena->read_at(pool.header.offset() + uint64_t(kLightPoolLastTraces) * sizeof(uint32_t), &listed, sizeof(listed));
            VELK_LOG(I, "light receivers frame %u (now %llu): pixels none %u/%u/%u/%u, coarse %u/%u/%u/%u, coarser piece "
                        "%u/%u/%u/%u, wanted %u/%u/%u/%u; rays pieces %u/%u/%u, vertices %u/%u/%u, ones %u/%u/%u, own %u/%u/%u, "
                        "unknown %u (of %u cast); steps pieces %u/%u/%u, vertices %u/%u/%u, ones %u/%u/%u, own %u/%u/%u, unknown %u; "
                        "entries skipped %u, cluster %u, mesh %u, node %u, coarse %u, seeded %u, with own %u, nothing %u, "
                        "seeded with own %u, no ray %u (of %u listed)",
                     last[2], static_cast<unsigned long long>(ctx.present_counter), px[0], px[1], px[2], px[3], px[4], px[5], px[6],
                     px[7], px[8], px[9], px[10], px[11], px[12], px[13], px[14], px[15], rays[0], rays[1], rays[2], rays[4],
                     rays[5], rays[6], rays[8], rays[9], rays[10], rays[12], rays[13], rays[14],
                     rays[3] + rays[7] + rays[11] + rays[15], last[0], steps[0], steps[1], steps[2], steps[4], steps[5], steps[6],
                     steps[8], steps[9], steps[10], steps[12], steps[13], steps[14], steps[3] + steps[7] + steps[11] + steps[15],
                     entries[0], entries[1], entries[2], entries[3], entries[4], entries[5], entries[6], entries[7], entries[8],
                     entries[9], listed);
        }
        // VELK_LIGHT_READ's pixels, every frame: the lighting's terms at each, before tonemapping,
        // with the frame that wrote them (a pixel nothing lit keeps an older frame's).
        if (pool.header.valid() && pool.reads && pool.debug.valid()) {
            uint32_t r[kLightReadPixels * (1u + kLightReadWords)] = {};
            arena->read_at(pool.debug.offset() + uint64_t(kLightDebugReadPixels) * sizeof(uint32_t), r, sizeof(r));
            // The pool's work around them: the last frame's asks for pieces, and since the log
            // last read them, pieces made and asks not made.
            uint32_t counts[4] = {};
            arena->read_at(pool.header.offset() + uint64_t(kLightPoolLastSplits) * sizeof(uint32_t), &counts[0], sizeof(uint32_t));
            arena->read_at(pool.header.offset() + uint64_t(kLightPoolSumPiecesMade) * sizeof(uint32_t), &counts[1], sizeof(uint32_t));
            arena->read_at(pool.header.offset() + uint64_t(kLightPoolSumSplitsRefused) * sizeof(uint32_t), &counts[2], sizeof(uint32_t));
            arena->read_at(pool.header.offset() + uint64_t(kLightPoolLastUntracedPoints) * sizeof(uint32_t), &counts[3], sizeof(uint32_t));
            VELK_LOG(I, "light read pool (now %llu): last frame %u asks for pieces, %u untraced points listed; summed %u pieces made, "
                        "%u asks not made",
                     static_cast<unsigned long long>(ctx.present_counter), counts[0], counts[3], counts[1], counts[2]);
            // One frame's counts (the debug block's LAST_RAYS_CAST on), with the frame they are of
            // (READ_STAMP as the sweep copied it), the view by its state as `light submit` names it.
            uint32_t last[3] = {};
            arena->read_at(pool.debug.offset() + uint64_t(kLightDebugLastRaysCast) * sizeof(uint32_t), last, sizeof(last));
            VELK_LOG(I, "light frame %p,%u (now %llu): rays %u of the points; pending %u", static_cast<const void*>(&state),
                     last[2], static_cast<unsigned long long>(ctx.present_counter), last[0], last[1]);
            for (uint32_t k = 0; k < kLightReadPixels; ++k) {
                const uint32_t packed = r[k];
                if (packed == kLightNone) continue;
                float t[kLightReadWords];
                std::memcpy(t, r + kLightReadPixels + k * kLightReadWords, sizeof(t));
                uint32_t flags = 0;
                std::memcpy(&flags, t + 22, sizeof(flags));
                VELK_LOG(I, "light read %u,%u frame %u (now %llu): albedo %.3f %.3f %.3f, direct %.3f %.3f %.3f, indirect "
                            "%.3f %.3f %.3f, env %.3f %.3f %.3f, specular %.3f %.3f %.3f, area %.3f %.3f %.3f, colour %.3f %.3f "
                            "%.3f, metallic %.2f, points %s, probed %s, match %.2f",
                         packed & 0xFFFFu, packed >> 16u, flags >> 8u, static_cast<unsigned long long>(ctx.present_counter),
                         t[0], t[1], t[2], t[3], t[4], t[5], t[6], t[7], t[8], t[9], t[10], t[11], t[12], t[13], t[14], t[15],
                         t[16], t[17], t[18], t[19], t[20], t[21], (flags & 1u) ? "traced" : "not traced",
                         (flags & 2u) ? "yes" : "no", t[23]);
                {
                    const uint32_t* f = r + kLightReadPixels + k * kLightReadWords + 70u;
                    float through = 0.f;
                    float n_dot_l = 0.f;
                    float lit[3] = {};
                    float normal[3] = {};
                    std::memcpy(&through, f + 1, sizeof(through));
                    std::memcpy(&n_dot_l, f + 2, sizeof(n_dot_l));
                    std::memcpy(lit, f + 4, sizeof(lit));
                    std::memcpy(normal, f + 7, sizeof(normal));
                    VELK_LOG(I, "light read %u,%u first light %d: through %.3f, N.L %.3f; ids %08x; highlights %.3f %.3f %.3f; "
                                "normal %.3f %.3f %.3f",
                             packed & 0xFFFFu, packed >> 16u, f[0] == kLightNone ? -1 : static_cast<int>(f[0]), through, n_dot_l, f[3],
                             lit[0], lit[1], lit[2], normal[0], normal[1], normal[2]);
                }
                // What it reads of its triangle's pieces (velk_light_explain): the first light's
                // shade (0 lit to 15 blocked, - for none), traces and first slot's blocker code
                // (b: 1 at 1/128 or nearer, doubling each step, 13 at 32 or more, 15 nothing in the
                // way, 0 not traced) of each point, weights in 255ths.
                const uint32_t* e = r + kLightReadPixels + k * kLightReadWords + 24u;
                const auto shade = [](uint32_t word) { return word == kLightNone ? -1 : static_cast<int>(word & 15u); };
                const auto level = [&](uint32_t at, char* text, size_t size) {
                    std::snprintf(text, size, "%d/%u b%u %d/%u b%u %d/%u b%u w %u %u %u", shade(e[at]), e[at + 3] & 255u,
                                  (e[at + 3] >> 8u) & 15u, shade(e[at + 1]), e[at + 4] & 255u, (e[at + 4] >> 8u) & 15u,
                                  shade(e[at + 2]), e[at + 5] & 255u, (e[at + 5] >> 8u) & 15u, e[at + 6] & 255u,
                                  (e[at + 6] >> 8u) & 255u, (e[at + 6] >> 16u) & 255u);
                };
                char vertices[128];
                char read_level[128];
                level(7u, vertices, sizeof(vertices));
                level(14u, read_level, sizeof(read_level));
                // Listed and changed frames as their distance back from the pool's frame, - for none.
                const auto back = [&](uint32_t frame) {
                    return frame == kLightNone ? -1 : static_cast<int>(int64_t(e[27]) - int64_t(frame & 0x0FFFFFFFu));
                };
                VELK_LOG(I, "light read %u,%u frame %u: record %08x triangle %u of %u, coarse %08x, root %08x, reads %08x depth %u "
                            "(deepest %d) cell %u tri %u px; vertices %s listed -%d -%d -%d changed -%d; level %s listed -%d -%d -%d "
                            "changed -%d",
                         packed & 0xFFFFu, packed >> 16u, flags >> 8u, e[0], e[1], e[2], e[3], e[4], e[5], e[6] & 255u,
                         e[45] == kLightNone ? -1 : static_cast<int>(e[45]), (e[6] >> 8u) & 255u, e[6] >> 16u, vertices, back(e[21]),
                         back(e[22]), back(e[23]), back(e[28]), read_level, back(e[24]), back(e[25]), back(e[26]), back(e[29]));
                float place[15];
                std::memcpy(place, e + 30, sizeof(place));
                VELK_LOG(I, "light read %u,%u frame %u places: corners %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f, at %.3f "
                            "%.3f %.3f, light %.4f %.4f %.4f",
                         packed & 0xFFFFu, packed >> 16u, flags >> 8u, place[0], place[1], place[2], place[3], place[4], place[5],
                         place[6], place[7], place[8], place[9], place[10], place[11], place[12], place[13], place[14]);
                {
                    // Its record, the record's entry, its cluster's width on screen as the claim
                    // measures it, and the search list's records this frame (VELK_LIGHT_READ_RECORD).
                    const uint32_t* w = r + kLightReadPixels + k * kLightReadWords + 80u;
                    float across = 0.f;
                    std::memcpy(&across, w + 2, sizeof(across));
                    VELK_LOG(I, "light read %u,%u frame %u record %08x entry %08x across %.1f px; searched %u of %u", packed & 0xFFFFu,
                             packed >> 16u, flags >> 8u, w[0], w[1], across, w[3], kLightSearchCapacity);
                }
                // Its probes (VELK_PROBE_READ_WORDS): the 3 by 3 it reads, index:weight:luminance;
                // then the one under it, as the decide and the trace left it, and its rays.
                uint32_t p[kLightProbeReadWords] = {};
                arena->read_at(pool.debug.offset() + (uint64_t(kLightDebugProbeReads) + uint64_t(k) * kLightProbeReadWords) * sizeof(uint32_t),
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
                    used += std::snprintf(probes + used, sizeof(probes) - size_t(used), " %.3f:%u:%u", pf(110 + q),
                                          p[119 + q] & 255u, p[119 + q] >> 8u);
                }
                VELK_LOG(I, "light read %u,%u probes raw:%s", packed & 0xFFFFu, packed >> 16u, probes);
                VELK_LOG(I, "light read %u,%u probe decide frame %u mode %u samples %u woken %u from %u cell %u; trace frame %u "
                            "probe %u add %u from %u cell %u, before %.3f %.3f %.3f after %.3f %.3f %.3f, emission ceiling %.3f",
                         packed & 0xFFFFu, packed >> 16u, p[32], p[33], p[34], p[35], p[36], p[37], p[38], p[48], p[39], p[40], p[41],
                         pf(42), pf(43), pf(44), pf(45), pf(46), pf(47), pf(49));
                for (uint32_t ray = 0; ray < 4u; ++ray) {
                    const uint32_t b = 50u + ray * 15u;
                    VELK_LOG(I, "light read %u,%u probe ray %u: flags %x t %.3f emission %.3f %.3f %.3f direct %.3f %.3f %.3f "
                                "indirect %.3f %.3f %.3f top light %d %.3f at %.3f map %u",
                             packed & 0xFFFFu, packed >> 16u, ray, p[b], pf(b + 1), pf(b + 2), pf(b + 3), pf(b + 4), pf(b + 5),
                             pf(b + 6), pf(b + 7), pf(b + 8), pf(b + 9), pf(b + 10),
                             p[b + 11] == kLightNone ? -1 : static_cast<int>(p[b + 11]), pf(b + 12), pf(b + 13), p[b + 14]);
                }
            }
        }
        // What it holds, now and then, from the last frame's complete counts: every 30 frames, or
        // every VELK_LIGHT_LOG_EVERY (1 for each frame).
        uint64_t log_every = 30u;
        if (const char* every = std::getenv("VELK_LIGHT_LOG_EVERY")) {
            const long n = std::strtol(every, nullptr, 10);
            if (n > 0) log_every = static_cast<uint64_t>(n);
        }
        if (pool.header.valid() && ctx.present_counter >= pool.log_frame + log_every) {
            pool.log_frame = ctx.present_counter;
            // The pool's header as it is now, by its words' names; the summed ones cleared after.
            uint32_t h[kLightPoolHeaderWords] = {};
            arena->read_at(pool.header.offset(), h, sizeof(h));
            const auto clear = [&](uint32_t word, uint32_t count) {
                const uint32_t zeros[16] = {};
                arena->update_at(pool.header.offset() + uint64_t(word) * sizeof(uint32_t), zeros, count * sizeof(uint32_t));
            };
            uint32_t written = 0;
            uint32_t took = 0;
            for (const auto& c : state.cuts) {
                uint32_t words[2] = {};
                culling_arena->read_at(c.region.offset() + uint64_t(kCutLastRewritten) * sizeof(uint32_t), words, sizeof(words));
                written += words[0];
                took += words[1];
            }
            clear(kLightPoolSumChanged, 1u);
            VELK_LOG(I, "light: %u pages, %u of them free; records %u paged, %u one value; last frame %u searched, %u one values "
                        "traced, points listed: %u untraced coarse, %u due coarse, %u fine; "
                        "%u records changed since the last log, %u records "
                        "chosen again of which %u kept their light, %u lit pixels untraced; budget %u rays",
                     h[kLightPoolPages], h[kLightPoolFreePages], h[kLightPoolLastRecordsPaged], h[kLightPoolLastRecordsOneValue],
                     h[kLightPoolLastSearched], h[kLightPoolLastTraces],
                     h[kLightPoolLastUntracedPoints], h[kLightPoolLastCoarsePoints], h[kLightPoolLastFinePoints],
                     h[kLightPoolSumChanged], written, took, h[kLightPoolLastUntracedPixels], h[kLightPoolRayBudget]);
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
            // The light trace's worst frame since the last log: its rays, and their walks' steps.
            clear(kLightPoolWorstRays, kLightPoolWorstFirstRays + 1u - kLightPoolWorstRays);
            const uint32_t worst_rays = h[kLightPoolWorstRays];
            const uint32_t worst_steps = h[kLightPoolWorstSteps];
            clear(kLightPoolLongestWalk, 1u);
            VELK_LOG(I, "light trace: worst frame %u rays (%u for first traces), %u walk steps, %.0f steps a ray; longest walk "
                        "of one thread %u steps; GPU %.2f ms the last frame, %.2f ms at most",
                     worst_rays, h[kLightPoolWorstFirstRays], worst_steps,
                     worst_rays != 0 ? double(worst_steps) / double(worst_rays) : 0.0, h[kLightPoolLongestWalk],
                     double(pool.trace_ms), double(pool.most_trace_ms));
            pool.most_trace_ms = 0.f;
            // Since the last log: what a ray's walk tests, and which own points were traced.
            clear(kLightPoolSumTriangles, kLightPoolSumLaterTraces + 1u - kLightPoolSumTriangles);
            const double rays = h[kLightPoolSumRays] != 0 ? double(h[kLightPoolSumRays]) : 1.0;
            const double steps = double(h[kLightPoolSumSteps]) * 16.0;
            const double tris = double(h[kLightPoolSumTriangles]) * 16.0;
            const double tested = double(h[kLightPoolSumRecords]);
            clear(kLightPoolSumRecordsHit, 7u);
            VELK_LOG(I, "light trace: a ray tests %.0f triangles, %.0f records (%.1f through their box: %.1f patches, %.1f quads, "
                        "%.1f without an instance, %.1f clusters, %.1f whole meshes, %.1f meshes without a tree), %.0f nodes; "
                        "points traced %u first, %u later",
                     tris / rays, tested / rays, double(h[kLightPoolSumRecordsHit]) / rays, double(h[kLightPoolSumHitBy]) / rays,
                     double(h[kLightPoolSumHitBy + 1u]) / rays, double(h[kLightPoolSumHitBy + 2u]) / rays,
                     double(h[kLightPoolSumHitBy + 3u]) / rays, double(h[kLightPoolSumHitBy + 4u]) / rays,
                     double(h[kLightPoolSumHitBy + 5u]) / rays, std::max(steps - tris - tested, 0.0) / rays,
                     h[kLightPoolSumFirstTraces], h[kLightPoolSumLaterTraces]);
            clear(kLightPoolSumMeshWide, 8u);
            VELK_LOG(I, "light trace: whole meshes a ray walks by box size %.1f under 1 unit, %.1f under 4, %.1f under 16, %.1f "
                        "more; by triangles %.1f under 64, %.1f under 512, %.1f under 4096, %.1f more",
                     double(h[kLightPoolSumMeshWide]) / rays, double(h[kLightPoolSumMeshWide + 1u]) / rays,
                     double(h[kLightPoolSumMeshWide + 2u]) / rays, double(h[kLightPoolSumMeshWide + 3u]) / rays,
                     double(h[kLightPoolSumMeshTris]) / rays, double(h[kLightPoolSumMeshTris + 1u]) / rays,
                     double(h[kLightPoolSumMeshTris + 2u]) / rays, double(h[kLightPoolSumMeshTris + 3u]) / rays);
            // Since the last log: where traces come from, a change or the view.
            clear(kLightPoolSumRetraces, kLightPoolSumSplitsRefused + 1u - kLightPoolSumRetraces);
            clear(kLightPoolSumLaidInherited, 1u);
            VELK_LOG(I, "light causes: %u points traced again from none after a change; points laid out for records without light %u, "
                        "for records grown from one value %u, from a coarser record's %u",
                     h[kLightPoolSumRetraces], h[kLightPoolSumLaidNew], h[kLightPoolSumLaidFromOne], h[kLightPoolSumLaidInherited]);
            // Since the last log: records whose lights were chosen, and of them those that left out
            // a light at least a tenth, or a quarter, as strong as the strongest they took.
            // Since the last log, in every 16th frame: points listed by what listed them.
            clear(kLightPoolSumListedBy, 4u);
            VELK_LOG(I, "light listed (every 16th frame): %u points by records without pieces, by triangles in pieces %u under 8 "
                        "px on screen, %u under 64, %u larger",
                     h[kLightPoolSumListedBy], h[kLightPoolSumListedBy + 1u], h[kLightPoolSumListedBy + 2u],
                     h[kLightPoolSumListedBy + 3u]);
            clear(kLightPoolSumSlotChoices, 3u);
            VELK_LOG(I, "light slots: %u records chose their lights, %u left out one a tenth as strong as their strongest, %u "
                        "one a quarter as strong",
                     h[kLightPoolSumSlotChoices], h[kLightPoolSumLeftOutTenth], h[kLightPoolSumLeftOutQuarter]);
            // Pieces: those kept at the last frame's mark and the deepest of them, and since the
            // last log those made, freed and asked for but not made; and why pieces were let go
            // of (unread, or their parent's light), the rest of those freed going with their record.
            VELK_LOG(I, "light pieces: %u kept, the deepest at %u; last frame %u asks; since the last log %u made, %u freed "
                        "(%u unread, %u with their parent's light), %u asks not made",
                     h[kLightPoolLastMarkPieces], h[kLightPoolLastMarkDeepest], h[kLightPoolLastSplits], h[kLightPoolSumPiecesMade],
                     h[kLightPoolSumPiecesFreed], h[kLightPoolSumPiecesUnread], h[kLightPoolSumPiecesMerged],
                     h[kLightPoolSumSplitsRefused]);
            clear(kLightPoolSumPiecesUnread, 2u);
            // Claimed again after the search since the last log: the pixels and blended fragments
            // whose record or piece it laid out or made, the frames whose pixels were past the
            // list's room (the screen claimed again), and fragments past theirs (claimed a frame on).
            VELK_LOG(I, "light claimed again: %u pixels, %u blended fragments; %u frames covered the screen, %u fragments "
                        "past their room",
                     h[kLightPoolSumReplay], h[kLightPoolSumReplay + 1u], h[kLightPoolSumReplay + 2u], h[kLightPoolSumReplay + 3u]);
            clear(kLightPoolSumReplay, 4u);
            // What the light and culling arenas hold: in use of their buffers, and this view's part.
            uint64_t cut_bytes = 0;
            for (const auto& c : state.cuts) cut_bytes += c.region.size();
            uint64_t pool_bytes = pool.header.size();
            for (const auto& s : pool.segments) pool_bytes += s.size();
            const uint64_t view_other = state.together.size() + state.item_descriptor_region.size() + state.retest.size()
                                      + state.quads.size() + state.ray_top.size() + state.rename_words.size();
            VELK_LOG(I, "light arena: %.1f of %.1f MB in use; this view's light pool %.1f MB",
                     double(arena->capacity() - arena->free_bytes()) / 1e6, double(arena->capacity()) / 1e6, double(pool_bytes) / 1e6);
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
            // The deepest the walk's stack got since the last log, in the trace and the probes.
            clear(kLightPoolDeepestTrace, 2u);
            clear(kLightPoolWalkDropped, 1u);
            VELK_LOG(I, "walk stack: deepest %u in the light trace, %u in the probes; %u entries dropped for a full stack",
                     h[kLightPoolDeepestTrace], h[kLightPoolDeepestProbes], h[kLightPoolWalkDropped]);
            // What the reflection trace did since the last log.
            clear(kLightPoolSumReflect, 6u);
            clear(kLightPoolSumReflectScreen, 1u);
            {
                const uint32_t* r = h + kLightPoolSumReflect;
                VELK_LOG(I, "reflections: %u blocks, %u cast a ray, %u of them answered by the screen; by roughness %u under 0.05, "
                            "%u 0.05 to 0.15, %u 0.15 to 0.3; from %u nearer than 5, %u 5 to 20, %u further",
                         r[0], r[1], h[kLightPoolSumReflectScreen], r[2], r[3], r[1] - r[2] - r[3], r[1] - r[4] - r[5], r[4], r[5]);
            }
            // What the screen probes did with their cells since the last log.
            clear(kLightPoolSumProbesRead, 4u);
            VELK_LOG(I, "probes: %u read their cell without rays, %u added rays to it, %u cast rays alone; %u settled cells woken",
                     h[kLightPoolSumProbesRead], h[kLightPoolSumProbesRead + 1u], h[kLightPoolSumProbesRead + 2u],
                     h[kLightPoolSumProbesRead + 3u]);
            clear(kLightPoolSumProbePrior, 8u);
            {
                // Counted only with VELK_PROBE_PRIOR_COUNTS=1 (light_probes_main.glsl).
                const uint32_t* q = h + kLightPoolSumProbePrior;
                if (q[0] != 0u || q[5] != 0u) {
                    VELK_LOG(I, "probes into a new cell: %u, %u found the last frame's probe at their place, %u of them not taken "
                                "for a change since; %u had a cell the next width up, %.1f samples on average; %u adders showed "
                                "the last frame's probe, counted as %.1f frames on average, %u as 8 or more",
                             q[0], q[1], q[2], q[3], q[3] > 0u ? double(q[4]) / double(q[3]) : 0.0, q[5],
                             q[5] > 0u ? double(q[6]) / double(q[5]) : 0.0, q[7]);
                }
            }
            // Where a ray's walk spends its steps, since the last log (the same rays as above).
            clear(kLightPoolSumTopNodes, kLightPoolSumPartitions + 1u - kLightPoolSumTopNodes);
            VELK_LOG(I, "light trace: a ray walks %.0f top tree nodes, enters %.1f partitions, walks %.0f of their tree nodes "
                        "and %.0f mesh tree nodes",
                     double(h[kLightPoolSumTopNodes]) * 16.0 / rays, double(h[kLightPoolSumPartitions]) / rays,
                     double(h[kLightPoolSumPartitionNodes]) * 16.0 / rays, double(h[kLightPoolSumMeshNodes]) * 16.0 / rays);
            // Likewise the screen probes' rays and the reflection trace's, since the last log.
            for (uint32_t c = 0; c < 2u; ++c) {
                const uint32_t word = c == 0u ? kLightPoolSumWalkProbes : kLightPoolSumWalkReflect;
                const uint32_t* w = h + word;
                const double walked = std::max(double(w[0]), 1.0);
                VELK_LOG(I, "%s: %u rays; a ray walks %.0f top tree nodes, enters %.1f partitions, walks %.0f of their tree nodes "
                            "and %.0f mesh tree nodes, tests %.0f triangles",
                         c == 0u ? "probe rays" : "reflection rays", w[0], double(w[1]) * 16.0 / walked, double(w[2]) / walked,
                         double(w[3]) * 16.0 / walked, double(w[4]) * 16.0 / walked, double(w[5]) * 16.0 / walked);
                clear(word, 6u);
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
    }
}

} // namespace velk

#endif // VELK_RENDER_FRAME_LIGHT_POOL_PASS_H
