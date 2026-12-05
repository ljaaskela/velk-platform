#include "path/direct_light.h"
#include "path/deferred_gbuffer.h"
#include "path/deferred_shared.h"
#include "path/light_change_list.h"

#include <velk-render/api/cached_view_pass.h>

#include <velk/api/velk.h>
#include <velk/string.h>

#include <velk-render/frame/compute_shaders.h>
#include <velk-render/frame/light_pool_layout.h>
#include <velk-render/gpu_data.h>
#include <velk-render/interface/intf_light.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace velk {

namespace {

// VELK_DIRECT_RAY_COUNTS=1 (debug): the direct light's passes count what they did, and the
// lighting and the transparent pass the stand-ins and rays, logged as they complete. The counts:
// kDirectRaySlots slots of kDirectRaySlotWords words, the frame then kDirectRayCounts counts,
// frame F's in slot F % kDirectRaySlots. The shaders count only with VELK_DIRECT_RAY_COUNTS
// defined.
constexpr uint32_t kDirectRaySlots = 8;
constexpr uint32_t kDirectRaySlotWords = 48;
constexpr uint32_t kDirectRayCounts = 8;
// In a frame's slot, what became of the lit pixels' histories in the filter, VELK_FILTER_COUNTS
// words (direct_filter.glsl).
constexpr uint32_t kDirectRayFilter = 16;
constexpr uint32_t kDirectRayFilterCounts = 16;
static_assert(kDirectRayFilter + kDirectRayFilterCounts <= kDirectRaySlotWords, "the filter's counts fit the slot");
// In a frame's slot, the direct rays through the scene by whether they were blocked: rays, steps
// and nodes each (direct_rays.glsl's VELK_DIRECT_SPLIT).
constexpr uint32_t kDirectRaySplit = 32;
static_assert(kDirectRaySplit >= kDirectRayFilter + kDirectRayFilterCounts && kDirectRaySplit + 6 <= kDirectRaySlotWords,
              "the split counts fit the slot");
// Past the split, the filter's lit pixels with a sample and the moving ones of them
// (direct_filter.glsl's VELK_FILTER_SAMPLED and VELK_FILTER_MOVING, from kDirectRayFilter).
static_assert(kDirectRayFilter + 23 >= kDirectRaySplit + 6 && kDirectRayFilter + 25 <= kDirectRaySlotWords,
              "the filter's moving counts fit the slot past the split");
// In a frame's slot, the transparent fragments' rays and lit fragments, of one pixel in 16
// (transparent_lit_main.glsl).
constexpr uint32_t kDirectRayTransparentRays = 12;
// In a frame's slot, the lighting's pixels the probes are not sure of and those a probe cell stood
// in for, of one pixel in 16 (deferred_lighting_main.glsl).
constexpr uint32_t kDirectRayStandIns = 14;
// The first word of frame `frame`'s slot of the counts made at `counts_offset`, in bytes.
uint32_t direct_ray_slot_word(uint64_t counts_offset, uint64_t frame)
{
    return static_cast<uint32_t>(counts_offset / sizeof(uint32_t) + (frame % kDirectRaySlots) * kDirectRaySlotWords);
}
// Its words in the light arena (VELK_DIRECT_LIGHT_GLSL): a block's, then a pixel's in a history.
// A block's side in pixels (direct_light.glsl's VELK_DIRECT_BLOCK_PIXELS, the same).
constexpr uint32_t kDirectBlockPixels = 2;
constexpr uint32_t kDirectBlockWords = 4;
constexpr uint32_t kDirectPixelWords = 4;
// VELK_DIRECT_GRADIENT=1 (debug, design-notes/direct_gradient_trial.md): each traced block replays
// the sample it traced last time toward its strongest light, from a record a block after the
// histories (direct_light.glsl), and the log counts what the replays found, per frame, within
// VELK_DIRECT_GRADIENT_RECT=x0,y0,x1,y1 if given.
constexpr uint32_t kDirectRecordWords = 7;
// A frame's slot: the counts (direct_rays.glsl's VELK_GRADIENT_* and VELK_D1_*), then the
// still-view diagnostic's details.
constexpr uint32_t kDirectGradientWords = 1024;
constexpr uint32_t kDirectD1Logged = 65;
constexpr uint32_t kDirectD1Detail = 96;
constexpr uint32_t kDirectD1DetailWords = 24;
constexpr uint32_t kDirectD1Details = 32;
static_assert(kDirectD1Detail + kDirectD1Details * kDirectD1DetailWords <= kDirectGradientWords, "the details fit the slot");
// VELK_DIRECT_REUSE=1 (debug, design-notes/direct_occlusion_reuse_trial.md, T4b): the rays pass
// judges estimates of what receivers see of the sun against a reference (direct_rays.glsl's
// VELK_REUSE_*), within VELK_DIRECT_REUSE_RECT=x0,y0,x1,y1 if given; the log sums them over the
// frames from VELK_DIRECT_REUSE_FROM (60 if not given), every 50 frames. Not with
// VELK_DIRECT_GRADIENT, whose words it shares.
constexpr uint32_t kDirectReuseWords = 2560;
constexpr uint32_t kDirectReuseEstimators = 6;
constexpr uint32_t kDirectReuseBins = 129;
// Logs the summed counts `t` of `frames` frames (direct_rays.glsl's VELK_REUSE_* words).
void log_direct_reuse(const int64_t* t, uint64_t frames)
{
    const double scale = 1024.0;
    const double receivers = double(t[1] > 0 ? t[1] : 1);
    VELK_LOG(I,
             "direct reuse: frames %llu, receivers %lld, excluded %lld, own below surface %lld, early-out only blocked %lld, "
             "nearest only blocked %lld, N=1 differs %lld, own density 0 %lld, all blocked N=2 %lld N=4 %lld; group sizes "
             "N=2 %lld/%lld/%lld, N=4 %lld/%lld/%lld/%lld/%lld; steps a receiver: early-out %.1f, nearest %.1f, 3 more early-out "
             "%.1f; lit %lld umbra %lld penumbra %lld",
             static_cast<unsigned long long>(frames), static_cast<long long>(t[1]), static_cast<long long>(t[2]),
             static_cast<long long>(t[3]), static_cast<long long>(t[4]), static_cast<long long>(t[5]),
             static_cast<long long>(t[6]), static_cast<long long>(t[7]), static_cast<long long>(t[8]),
             static_cast<long long>(t[9]), static_cast<long long>(t[10]), static_cast<long long>(t[11]),
             static_cast<long long>(t[12]), static_cast<long long>(t[13]), static_cast<long long>(t[14]),
             static_cast<long long>(t[15]), static_cast<long long>(t[16]), static_cast<long long>(t[17]),
             double(t[18]) / receivers, double(t[19]) / receivers, double(t[20]) / receivers, static_cast<long long>(t[22]),
             static_cast<long long>(t[23]), static_cast<long long>(t[24]));
    static const char* const kNames[kDirectReuseEstimators] = {"early-out 1", "early-out 2", "early-out 3",
                                                               "early-out 4", "reuse N=2",   "reuse N=4"};
    static const char* const kClasses[3] = {"lit", "umbra", "penumbra"};
    for (uint32_t e = 0; e < kDirectReuseEstimators; ++e) {
        for (uint32_t c = 0; c < 3; ++c) {
            const int64_t n = t[22 + c];
            if (n <= 0) continue;
            const int64_t* s = t + 32 + (e * 3 + c) * 3;
            const int64_t* h = t + 128 + (e * 3 + c) * kDirectReuseBins;
            // The error's size below which a share of the receivers is: the upper edge of its bin.
            auto percentile = [&](double share) {
                const double want = share * double(n);
                int64_t seen = 0;
                for (uint32_t b = 0; b < kDirectReuseBins; ++b) {
                    seen += h[b];
                    if (double(seen) >= want) return double(b + 1) / 128.0;
                }
                return 2.0;
            };
            const double bias = double(s[0]) / scale / double(n);
            const double mse = double(s[1]) / scale / double(n);
            VELK_LOG(I, "direct reuse %s %s: %lld, bias %+.4f, rmse %.4f, |error| p50 %.3f p90 %.3f p99 %.3f p99.9 %.3f, below 0 %.3f%%",
                     kNames[e], kClasses[c], static_cast<long long>(n), bias, std::sqrt(mse > 0.0 ? mse : 0.0), percentile(0.5),
                     percentile(0.9), percentile(0.99), percentile(0.999), 100.0 * double(s[2]) / double(n));
        }
    }
    static const char* const kPairNames[3] = {"early-out 1", "reuse N=2", "reuse N=4"};
    for (uint32_t a = 0; a < 3; ++a) {
        const int64_t* in = t + 96 + (a * 2) * 4;
        const int64_t* out = t + 96 + (a * 2 + 1) * 4;
        auto correlation = [&](const int64_t* p) {
            const double d = std::sqrt(double(p[1]) * double(p[2]));
            return d > 0.0 ? double(p[0]) / d : 0.0;
        };
        VELK_LOG(I, "direct reuse %s: error correlation of horizontal neighbours in one group %.4f (%lld pairs), across two %.4f (%lld)",
                 kPairNames[a], correlation(in), static_cast<long long>(in[3]), correlation(out), static_cast<long long>(out[3]));
    }
}
// VELK_DIRECT_TRACE=x,y[;x,y] (debug): what the direct light's filter read and found at up to
// two pixels, logged each frame (direct_filter.glsl, VELK_TRACE_WORDS words a pixel, a frame slot
// each as the counts have). The pixels as x | y << 16, 0xFFFFFFFF for none.
constexpr uint32_t kDirectTraceWords = 195;
constexpr uint32_t kDirectTracePixels = 2;

// An RGB9E5 colour, as velk_rgb9e5 reads it.
void unpack_rgb9e5(uint32_t w, float (&c)[3])
{
    const float scale = std::ldexp(1.f, static_cast<int>(w >> 27) - 24);
    c[0] = static_cast<float>(w & 511u) * scale;
    c[1] = static_cast<float>((w >> 9) & 511u) * scale;
    c[2] = static_cast<float>((w >> 18) & 511u) * scale;
}

// VELK_DIRECT_TRACE (debug): the traced pixels' records of frame `frame`, in slot `slot` of the
// records from `records` in the debug arena, a line each (direct_filter.glsl's word layout).
void log_direct_trace(const IGpuArena& debug, uint64_t records, uint32_t slot, uint64_t frame)
{
    uint32_t r[kDirectTracePixels][kDirectTraceWords] = {};
    debug.read_at(records + uint64_t(slot) * sizeof(r), r, sizeof(r));
    for (uint32_t k = 0; k < kDirectTracePixels; ++k) {
        const uint32_t* w = r[k];
        if (w[0] != 1u) continue;
        const auto f = [w](uint32_t i) {
            float v;
            std::memcpy(&v, &w[i], sizeof(v));
            return v;
        };
        static const char* const kHistory[4] = {"none", "-", "rejected", "accepted"};
        // Whether the history was held within its samples' range: too few samples, held and inside
        // it, held and moved into it.
        static const char* const kClamp[4] = {"off", "in", "?", "moved"};
        // Where the penumbra's half width came from (direct_filter.glsl).
        static const char* const kPenumbraFrom[4] = {"nowhere", "near", "ring", "?"};
        // What the gradient trial's replay found (direct_light.glsl's VELK_DIRECT_REPLAY_*).
        static const char* const kReplay[4] = {"missing", "changed receiver", "stable", "changed"};
        char line[4096];
        int n = std::snprintf(line, sizeof(line),
                              "direct trace %u: frame %llu p (%.2f %.2f %.2f) n (%.2f %.2f %.2f) dist %.2f rough %.2f f0 %.3f | "
                              "history %s at (%.1f %.1f) then_dist %.2f want %.2f n.n %.3f age %u est %u D (%.3f %.3f %.3f) S (%.3f %.3f %.3f) | "
                              "reach %u diffuse %.0f specular %.0f fallback %u mean D (%.3f %.3f %.3f) S (%.3f %.3f %.3f) | "
                              "clamp D %s S %s moving %u footprint %u | out D (%.3f %.3f %.3f) S (%.3f %.3f %.3f) age %u est %u | "
                              "penumbra %.2f px (found %.2f from %s, own block %.2f, parity %u) wide taps %u (near %u, off %u, "
                              "unsampled %u, other surface %u, taken %u, distinct %u) | gradient own %s%s, tile changed %u, "
                              "pick %s",
                              k, static_cast<unsigned long long>(frame), f(1), f(2), f(3), f(4), f(5), f(6), f(7), f(8), f(9),
                              kHistory[w[10] & 3u], f(11), f(12), f(13), f(41), f(14), w[15], w[16], f(17), f(18), f(19), f(20),
                              f(21), f(22), w[23], f(24), f(25), w[26], f(27), f(28), f(29), f(30), f(31), f(32),
                              kClamp[w[167] & 3u], kClamp[(w[167] >> 2) & 3u], (w[167] >> 4) & 1u, (w[167] >> 5) & 1u, f(33), f(34),
                              f(35), f(36), f(37), f(38), w[39] & 0xFFu, (w[39] >> 8) & 1u, f(168), f(170), kPenumbraFrom[w[172] & 3u], f(171), (w[172] >> 4) & 1u,
                              w[169], w[173] & 63u, (w[173] >> 6) & 63u, (w[173] >> 12) & 63u, (w[173] >> 18) & 63u,
                              (w[173] >> 24) & 63u, w[174], (w[175] & 8u) ? kReplay[w[175] & 3u] : "idle",
                              (w[175] & 4u) ? " (pick)" : "", (w[175] >> 4) & 1u, (w[175] & 128u) ? kReplay[(w[175] >> 5) & 3u] : "none");
        // The history's taps (direct_filter.glsl VELK_TRACE_TAPS): texel, bilinear weight, D, and
        // p passed or x not, with the tap's age; then the passing weight and whether a young tap
        // set the age.
        n += std::snprintf(line + n, sizeof(line) - n, " | taps");
        for (uint32_t t = 0; t < 4 && n > 0 && n < static_cast<int>(sizeof(line)) - 160; ++t) {
            const uint32_t* e = w + 176 + t * 4;
            if ((e[3] & 2u) == 0u) continue;
            float d[3];
            unpack_rgb9e5(e[2], d);
            float tw;
            std::memcpy(&tw, &e[1], sizeof(tw));
            n += std::snprintf(line + n, sizeof(line) - n, " [(%u,%u) w %.3f D %.3f %s age %u]", e[0] & 0xFFFFu, e[0] >> 16, tw, d[0],
                               (e[3] & 1u) ? "p" : "x", e[3] >> 8);
        }
        if (n > 0 && n < static_cast<int>(sizeof(line)) - 80) {
            n += std::snprintf(line + n, sizeof(line) - n, " taken %.3f young %u", f(192), (w[193] >> 1) & 1u);
            // With VELK_DIRECT_GRADIENT: the light the own block last traced, and whether this frame.
            if ((w[194] >> 17) & 1u) {
                n += std::snprintf(line + n, sizeof(line) - n, " | own light %u now %u", w[194] & 0xFFFFu, (w[194] >> 16) & 1u);
            }
            n += std::snprintf(line + n, sizeof(line) - n, " | blocks");
        }
        const uint32_t blocks = std::min<uint32_t>(w[40], 25u);
        for (uint32_t b = 0; b < blocks && n > 0 && n < static_cast<int>(sizeof(line)) - 160; ++b) {
            const uint32_t* e = w + 42 + b * 5;
            float d[3], s[3];
            unpack_rgb9e5(e[2], d);
            unpack_rgb9e5(e[3], s);
            float dot;
            std::memcpy(&dot, &e[4], sizeof(dot));
            // Offset, then s sampled, a alike, h alike for highlights, i stand-in, then what blocked
            // it: r the ray through the scene, c the march on screen.
            n += std::snprintf(line + n, sizeof(line) - n, " [%d,%d %s%s%s%s%s q(%u,%u) n.n %.2f D %.3f %.3f %.3f S %.3f %.3f %.3f]",
                               static_cast<int>(e[0] & 15u) - 2, static_cast<int>((e[0] >> 4) & 15u) - 2,
                               (e[0] >> 8) & 1u ? "s" : "-", (e[0] >> 9) & 1u ? "a" : "-", (e[0] >> 10) & 1u ? "h" : "-",
                               (e[0] >> 11) & 1u ? "i" : "-",
                               (e[0] >> 12) & 1u ? "r" : (e[0] >> 13) & 1u ? "c" : "-", e[1] & 0xFFFFu, e[1] >> 16, dot, d[0], d[1],
                               d[2], s[0], s[1], s[2]);
        }
        VELK_LOG(I, "%s", line);
    }
}

} // namespace

uint32_t DirectLight::ray_counts_word(uint64_t frame) const
{
    return ray_counts_.valid() ? direct_ray_slot_word(ray_counts_.offset(), frame) : kLightNone;
}

void DirectLight::ensure_words(FrameContext& ctx, uvec2 size, const DeferredSwitches& switches)
{
    if (switches.direct_ray_counts && !ray_counts_.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            ray_counts_ = debug->alloc(uint64_t(kDirectRaySlots) * kDirectRaySlotWords * sizeof(uint32_t));
            if (ray_counts_.valid()) {
                const uint32_t zero[kDirectRaySlots * kDirectRaySlotWords] = {};
                debug->write_at(ray_counts_.offset(), zero, sizeof(zero));
            }
        }
    }
    if (switches.direct_gradient && !gradient_counts_.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            gradient_counts_ = debug->alloc(uint64_t(kDirectRaySlots) * kDirectGradientWords * sizeof(uint32_t));
            if (gradient_counts_.valid()) {
                vector<uint32_t> zero(kDirectRaySlots * kDirectGradientWords, 0u);
                debug->write_at(gradient_counts_.offset(), zero.data(), zero.size() * sizeof(uint32_t));
            }
        }
    }
    if (switches.direct_reuse && !reuse_counts_.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            reuse_counts_ = debug->alloc(uint64_t(kDirectRaySlots) * kDirectReuseWords * sizeof(uint32_t));
            if (reuse_counts_.valid()) {
                vector<uint32_t> zero(kDirectReuseWords, 0u);
                for (uint32_t slot = 0; slot < kDirectRaySlots; ++slot) {
                    debug->write_at(reuse_counts_.offset() + uint64_t(slot) * kDirectReuseWords * sizeof(uint32_t),
                                    zero.data(), kDirectReuseWords * sizeof(uint32_t));
                }
                reuse_totals_.resize(kDirectReuseWords, 0);
            }
        }
    }
    if (switches.direct_trace && !trace_words_.valid()) {
        if (auto debug = ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))) {
            trace_words_ = debug->alloc(uint64_t(kDirectRaySlots) * kDirectTracePixels * kDirectTraceWords * sizeof(uint32_t));
            if (trace_words_.valid()) {
                const uint32_t zero[kDirectTracePixels * kDirectTraceWords] = {};
                for (uint32_t slot = 0; slot < kDirectRaySlots; ++slot) {
                    debug->write_at(trace_words_.offset() + uint64_t(slot) * sizeof(zero), zero, sizeof(zero));
                }
            }
        }
    }
    // The blocks' words and two histories (VELK_DIRECT_LIGHT_GLSL), made again for a new size,
    // with no history.
    if (!words_.valid() || size_ != size) {
        if (auto arena = light_arena(ctx)) {
            const uint64_t blocks = uint64_t((size.x + kDirectBlockPixels - 1u) / kDirectBlockPixels)
                                  * ((size.y + kDirectBlockPixels - 1u) / kDirectBlockPixels);
            const uint64_t pixels = uint64_t(size.x) * size.y;
            // With VELK_DIRECT_GRADIENT, the records after the histories, cleared: none is valid.
            const uint64_t records = switches.direct_gradient ? blocks * kDirectRecordWords : 0u;
            words_ = arena->alloc((blocks * kDirectBlockWords + 2u * pixels * kDirectPixelWords + records) * sizeof(uint32_t));
            size_ = size;
            frames_ = 0;
            if (records != 0u && words_.valid()) {
                static constexpr uint32_t kZeroWords = 4096;
                const uint32_t zero[kZeroWords] = {};
                const uint64_t first = words_.offset()
                                     + (blocks * kDirectBlockWords + 2u * pixels * kDirectPixelWords) * sizeof(uint32_t);
                for (uint64_t done = 0; done < records; done += kZeroWords) {
                    const uint64_t words = std::min<uint64_t>(kZeroWords, records - done);
                    arena->write_at(first + done * sizeof(uint32_t), zero, words * sizeof(uint32_t));
                }
            }
        }
    }
}

bool DirectLight::ready(const Inputs& in) const
{
    return in.gbuffer && in.gbuffer_size.x != 0 && in.gbuffer_size.y != 0 && in.light_header && in.light_header->valid()
           && in.changes && words_.valid() && size_ == in.gbuffer_size;
}

void DirectLight::emit(const Inputs& in, const RenderView& render_view, FrameContext& ctx, IRenderGraph& graph,
                       const DeferredSwitches& switches)
{
    history_word_ = kLightNone;
    if (!ready(in)) return;
    // The counts and the trace, debug aids, in the debug arena.
    const bool counts = ray_counts_.valid();
    const uint32_t (&trace_pixels)[kDirectTracePixels] = switches.direct_trace_pixels;
    const bool tracing = switches.direct_trace && trace_words_.valid();
    // The records are made with the words only while the switch is on (ensure_words).
    const bool gradient = gradient_counts_.valid() && switches.direct_gradient;
    // The trial uses the gradient's push constants: not with it.
    const bool reuse = reuse_counts_.valid() && !gradient;
    auto debug = counts || tracing || gradient || reuse
                   ? ctx.resources->shared_arena(IRenderBackend::kGlobalDebug, "debug", sizeof(uint32_t))
                   : IGpuArena::Ptr{};
    if ((counts || tracing || gradient || reuse) && !debug) return;
    constexpr uint64_t kDirectRaysTag = 0x4449'5245'4354'5202ULL;
    constexpr uint64_t kDirectFilterTag = 0x4449'5245'4354'4601ULL;
    const bool has_area_light = in.has_area_light;
    const bool has_sized_light = in.has_sized_light;
    constexpr uint64_t kGradientTag = 0x0047'5241'4400'0000ULL;
    constexpr uint64_t kFastTag = 0x0000'0046'4153'5400ULL;
    // Without the table the rays keep R2.
    const bool fast = in.fast_table != kLightNone;
    string rays_defines;
    if (counts) rays_defines.append(string_view("#define VELK_DIRECT_RAY_COUNTS\n"));
    if (gradient) rays_defines.append(string_view("#define VELK_DIRECT_GRADIENT\n"));
    // VELK_D1_CAMERA_PLACE=1 (debug, with the gradient, a still camera only): records keep their
    // place relative to the camera.
    const bool camera_place = gradient && switches.d1_camera_place;
    if (camera_place) rays_defines.append(string_view("#define VELK_D1_CAMERA_PLACE\n"));
    if (fast) rays_defines.append(string_view("#define VELK_DIRECT_FAST\n"));
    const bool closest = switches.direct_closest;
    if (closest) rays_defines.append(string_view("#define VELK_DIRECT_CLOSEST\n"));
    if (reuse) rays_defines.append(string_view("#define VELK_DIRECT_REUSE\n"));
    const uint64_t rays_tag = kDirectRaysTag ^ (counts ? 0x434e'5400'0000'0000ULL : 0ULL) ^ (gradient ? kGradientTag : 0ULL)
                            ^ (fast ? kFastTag : 0ULL) ^ (closest ? 0x0000'0000'434c'4f53ULL : 0ULL)
                            ^ (reuse ? 0x0000'5255'0000'0000ULL : 0ULL) ^ (camera_place ? 0x4350'0000'0000'0000ULL : 0ULL);
    // Each pass on its own push constants (DirectRaysPushC, DirectFilterPushC).
    const string_view rays_pc("#define VELK_DIRECT_RAYS_PC\n");
    const string_view filter_pc("#define VELK_DIRECT_FILTER_PC\n");
    auto pipeline = rays_defines.empty()
                      ? compose_deferred_compute_pipeline(ctx, direct_rays_main_src, kDirectRaysTag, has_area_light, 5u, {}, rays_pc)
                      : compose_deferred_compute_pipeline(ctx, string_view(rays_defines), rays_tag, has_area_light, 5u,
                                                          direct_rays_main_src, rays_pc);
    string filter_defines;
    if (tracing) filter_defines.append(string_view("#define VELK_DIRECT_TRACE\n"));
    if (counts) filter_defines.append(string_view("#define VELK_DIRECT_RAY_COUNTS\n"));
    if (has_sized_light) filter_defines.append(string_view("#define VELK_DIRECT_SIZED\n"));
    if (gradient) filter_defines.append(string_view("#define VELK_DIRECT_GRADIENT\n"));
    // VELK_DIRECT_ALL_MOVING=1 (debug): the filter takes every pixel as moving, its history as
    // before the static history (design-notes/direct_static_history.md).
    const bool all_moving = switches.direct_all_moving;
    if (all_moving) filter_defines.append(string_view("#define VELK_DIRECT_ALL_MOVING\n"));
    const uint64_t filter_tag = kDirectFilterTag ^ (tracing ? 0x5452'4143'4500'0000ULL : 0ULL)
                              ^ (counts ? 0x0000'0000'0043'4e54ULL : 0ULL) ^ (has_sized_light ? 0x0000'5349'5a00'0000ULL : 0ULL)
                              ^ (gradient ? kGradientTag : 0ULL) ^ (all_moving ? 0x414d'0000'0000'0000ULL : 0ULL);
    // The filter reads no light grid.
    auto filter_pipeline = filter_defines.empty()
                             ? compose_deferred_compute_pipeline(ctx, direct_filter_main_src, kDirectFilterTag, false, 0u, {}, filter_pc)
                             : compose_deferred_compute_pipeline(ctx, string_view(filter_defines), filter_tag, false, 0u,
                                                                 direct_filter_main_src, filter_pc);
    if (!pipeline || !filter_pipeline) return;

    const uint32_t width = in.gbuffer_size.x;
    const uint32_t height = in.gbuffer_size.y;
    const uint32_t blocks_x = (width + kDirectBlockPixels - 1u) / kDirectBlockPixels;
    const uint32_t blocks_y = (height + kDirectBlockPixels - 1u) / kDirectBlockPixels;
    // This frame's slot of the counts and the trace. The frame it held is logged once that frame's
    // GPU work has finished; then the slot is this frame's, emptied before the frame is submitted.
    const uint32_t slot = static_cast<uint32_t>(ctx.present_counter % kDirectRaySlots);
    const uint64_t slot_at =
        counts ? ray_counts_.offset() + uint64_t(slot) * kDirectRaySlotWords * sizeof(uint32_t) : 0u;
    if (debug) {
        if (ray_frame_[slot] != ~0ull) {
            ctx.backend->wait_for_frame_completion(ray_marker_[slot]);
            if (counts) {
                uint32_t w[kDirectRaySlotWords] = {};
                debug->read_at(slot_at, w, sizeof(w));
                VELK_LOG(I,
                         "direct rays: frame %llu (stamp %u), extent %ux%u, blocks %u dispatched %u, receivers %u, rays %u, "
                         "blocked %u, steps %u, nodes top %u partition %u mesh %u; transparent rays %u, lit fragments %u; "
                         "pixels the probes are not sure of %u, a cell stood in %u (one pixel in 16 counted, times 16)",
                         static_cast<unsigned long long>(ray_frame_[slot]), w[0], w[1 + kDirectRayCounts],
                         w[2 + kDirectRayCounts], w[1], w[3 + kDirectRayCounts], w[2], w[3], w[4], w[5], w[6], w[7], w[8],
                         w[kDirectRayTransparentRays] * 16u, w[kDirectRayTransparentRays + 1] * 16u,
                         w[kDirectRayStandIns] * 16u, w[kDirectRayStandIns + 1] * 16u);
                const uint32_t* f = w + kDirectRayFilter;
                VELK_LOG(I,
                         "direct filter: frame %llu, lit pixels %u: no last frame %u, off screen then %u, no estimate there %u, "
                         "another distance %u, another facing %u, history kept %u (of them no sample alike %u, samples "
                         "alike %u; aged 1: %u, 2: %u, 3-4: %u, 5-7: %u, 8 and more: %u; moved into the samples' range %u); "
                         "no history and no sample %u; with a sample %u, of them moving %u",
                         static_cast<unsigned long long>(ray_frame_[slot]), f[0], f[1], f[2], f[3], f[4], f[5], f[6],
                         f[7], f[14], f[9], f[10], f[11], f[12], f[13], f[15], f[8], f[23], f[24]);
                const uint32_t* s = w + kDirectRaySplit;
                VELK_LOG(I,
                         "direct rays split: frame %llu, blocked rays %u steps %u nodes %u; open rays %u steps %u nodes %u",
                         static_cast<unsigned long long>(ray_frame_[slot]), s[0], s[1], s[2], s[3], s[4], s[5]);
            }
            if (tracing) log_direct_trace(*debug, trace_words_.offset(), slot, ray_frame_[slot]);
            if (gradient) {
                vector<uint32_t> words(kDirectGradientWords, 0u);
                debug->read_at(gradient_counts_.offset() + uint64_t(slot) * kDirectGradientWords * sizeof(uint32_t),
                               words.data(), kDirectGradientWords * sizeof(uint32_t));
                const uint32_t* w = words.data();
                VELK_LOG(I,
                         "direct gradient: frame %llu (stamp %u), records %u: missing %u, changed receiver %u, stable %u, "
                         "changed %u; recorded %u; replay rays %u blocked %u | tiles %u, changed %u; pick changed %u, "
                         "missed %u, no pair %u (of them changed %u)",
                         static_cast<unsigned long long>(ray_frame_[slot]), w[0], w[1], w[2], w[3], w[4], w[5], w[14],
                         w[12], w[13], w[6], w[7], w[8], w[9], w[10], w[11]);
                VELK_LOG(I,
                         "direct gradient flips: frame %llu, other light %u; same light: agree stable %u, agree changed %u, "
                         "flip stable %u, flip changed %u; arrivals %u, no flip %u; tiles changed %u, a flip shows %u",
                         static_cast<unsigned long long>(ray_frame_[slot]), w[16], w[17], w[18], w[19], w[20], w[21],
                         w[22], w[23], w[24]);
                // The still-view diagnostic (direct_rays.glsl's VELK_D1_*).
                const uint32_t logged = w[kDirectD1Logged];
                VELK_LOG(I,
                         "direct d1: frame %llu, rebuilt now unlike original %u, met motion %u; matched replays like original "
                         "and rebuilt %u, unlike rebuilt only %u, unlike original only %u, unlike both %u; unlike rebuilt: "
                         "segment %u cone %u light %u all %u motion %u, any with segment %u, any with cone %u, lists unknown "
                         "%u, rebuilt open %u, block moving %u; like rebuilt: segment %u cone %u light %u all %u motion %u, "
                         "any with segment %u, any with cone %u, lists unknown %u, block moving %u; logged %u, details of %u",
                         static_cast<unsigned long long>(ray_frame_[slot]), w[32], w[33], w[34], w[35], w[36], w[37],
                         w[40], w[41], w[42], w[43], w[44], w[45], w[46], w[47], w[48], w[49], w[50], w[51], w[52], w[53],
                         w[54], w[55], w[56], w[57], w[59], logged, std::min(logged, kDirectD1Details));
                for (uint32_t d = 0; d < std::min(logged, kDirectD1Details); ++d) {
                    const uint32_t* e = w + kDirectD1Detail + d * kDirectD1DetailWords;
                    float f[13];
                    std::memcpy(f, e, sizeof(f));
                    const uint32_t bits = e[1];
                    const uint32_t flags = bits >> 24;
                    VELK_LOG(I,
                             "direct d1 detail: frame %llu (written %u, stamp %u), block %u,%u, light %u, original %u rebuilt %u "
                             "replay %u, own %u (same light %u), motion replay %u original %u, flags segment %u cone %u light "
                             "%u all %u motion %u unknown %u, place %.4f,%.4f,%.4f lift %.5f normal 0x%08x, way %.6f,%.6f,%.6f, "
                             "blocker %.4f, to light %.4g, walk patches %u quads %u clusters %u meshes %u dropped %u steps %u",
                             static_cast<unsigned long long>(ray_frame_[slot]), e[19], e[2], e[0] & 0xFFFFu, e[0] >> 16,
                             bits & 0xFFFFu, (bits >> 16) & 1u, (bits >> 17) & 1u, (bits >> 18) & 1u, (bits >> 19) & 1u,
                             (bits >> 20) & 1u, (bits >> 21) & 1u, (bits >> 22) & 1u, flags & 1u, (flags >> 1) & 1u,
                             (flags >> 2) & 1u, (flags >> 3) & 1u, (flags >> 4) & 1u, (flags >> 5) & 1u, f[3], f[4], f[5], f[6],
                             e[7], f[8], f[9], f[10], f[11], f[12], e[13], e[14], e[15], e[16], e[17], e[18]);
                }
            }
            if (reuse && ray_frame_[slot] >= switches.direct_reuse_from) {
                vector<uint32_t> w(kDirectReuseWords, 0u);
                debug->read_at(reuse_counts_.offset() + uint64_t(slot) * kDirectReuseWords * sizeof(uint32_t), w.data(),
                               kDirectReuseWords * sizeof(uint32_t));
                // The sums of errors and their products are signed.
                for (uint32_t k = 1; k < kDirectReuseWords; ++k) {
                    const bool is_signed = (k >= 32 && k < 128 && (k < 96 ? (k - 32) % 3 != 2 : (k - 96) % 4 != 3));
                    reuse_totals_[k] += is_signed ? int64_t(static_cast<int32_t>(w[k])) : int64_t(w[k]);
                }
                if (++reuse_frames_ % 50u == 0u) log_direct_reuse(reuse_totals_.data(), reuse_frames_);
            }
        }
        if (reuse) {
            vector<uint32_t> fresh(kDirectReuseWords, 0u);
            fresh[0] = static_cast<uint32_t>(ctx.present_counter);
            debug->write_at(reuse_counts_.offset() + uint64_t(slot) * kDirectReuseWords * sizeof(uint32_t), fresh.data(),
                            kDirectReuseWords * sizeof(uint32_t));
        }
        if (gradient) {
            vector<uint32_t> fresh(kDirectGradientWords, 0u);
            fresh[0] = static_cast<uint32_t>(ctx.present_counter);
            debug->write_at(gradient_counts_.offset() + uint64_t(slot) * kDirectGradientWords * sizeof(uint32_t),
                            fresh.data(), kDirectGradientWords * sizeof(uint32_t));
        }
        if (tracing) {
            const uint32_t zero[kDirectTracePixels * kDirectTraceWords] = {};
            debug->write_at(trace_words_.offset() + uint64_t(slot) * sizeof(zero), zero, sizeof(zero));
        }
        if (counts) {
            // The frame, its counts at zero, and its extent and blocks dispatched after them.
            uint32_t fresh[kDirectRaySlotWords] = {};
            fresh[0] = static_cast<uint32_t>(ctx.present_counter);
            fresh[1 + kDirectRayCounts] = width;
            fresh[2 + kDirectRayCounts] = height;
            fresh[3 + kDirectRayCounts] = (blocks_x + 1u) / 2u * blocks_y;
            debug->write_at(slot_at, fresh, sizeof(fresh));
        }
        ray_frame_[slot] = ctx.present_counter;
        ray_marker_[slot] = ctx.defer_marker;
    }

    DirectRaysPushC pc{};
    pc.globals_base = render_view.view_globals_base;
    pc.counts_word = counts ? static_cast<uint32_t>(slot_at / sizeof(uint32_t)) : kLightNone;
    pc.normal_tex_id = in.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Normal));
    pc.worldpos_tex_id = in.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::WorldPos));
    pc.material_tex_id = in.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::MaterialParams));
    pc.emissive_tex_id = in.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Emissive));
    pc.albedo_tex_id = in.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Albedo));
    // The reflectance, as the lighting reads it.
    pc.specular_tex_id = in.gbuffer->attachment(static_cast<uint32_t>(GBufferAttachment::Specular));
    pc.ltc_matrix_id = has_area_light ? in.ltc_matrix_id : 0u;
    pc.ltc_magnitude_id = has_area_light ? in.ltc_magnitude_id : 0u;
    pc.width = width;
    pc.height = height;
    pc.light_count = static_cast<uint32_t>(render_view.lights.size());
    pc.lights_base = render_view.lights_base;
    pc.cells_header = static_cast<uint32_t>(in.light_header->offset() / sizeof(uint32_t));
    // The blocks' words, then the two histories: this frame's written, the last frame's read
    // once a frame has written it.
    const uint32_t blocks_word = static_cast<uint32_t>(words_.offset() / sizeof(uint32_t));
    const uint32_t history_words = width * height * kDirectPixelWords;
    const uint32_t first_history = blocks_word + blocks_x * blocks_y * kDirectBlockWords;
    parity_ ^= 1u;
    const uint32_t history_word = first_history + parity_ * history_words;
    const uint32_t last_word = frames_ != 0 ? first_history + (parity_ ^ 1u) * history_words : kLightNone;
    ++frames_;
    history_word_ = history_word;
    pc.blocks_word = blocks_word;
    // The change lists (LightChangeList) of this frame and the last, kLightNone for one the view
    // did not make: every block then counts as moving.
    const uint64_t now = ctx.present_counter;
    pc.changes_now = in.changes->word(now);
    pc.changes_last = now != 0 ? in.changes->word(now - 1u) : kLightNone;
    static_assert(kChangeListCount == 0 && kChangeListFlags == 1 && kLightChangeHeaderWords == 4 && kLightChangeWords == 8
                      && kLightChanges == 128,
                  "direct_rays.glsl's velk_direct_list reads the change list so");
    // Zero without the table, as the shader reads it only with VELK_DIRECT_FAST.
    if (fast) pc.fast_table = in.fast_table;
    if (gradient) {
        pc.trial_word = static_cast<uint32_t>(gradient_counts_.offset() / sizeof(uint32_t)) + slot * kDirectGradientWords;
        pc.trial_rect[0] = switches.direct_gradient_rect[0];
        pc.trial_rect[1] = switches.direct_gradient_rect[1];
    }
    if (reuse) {
        pc.trial_word = static_cast<uint32_t>(reuse_counts_.offset() / sizeof(uint32_t)) + slot * kDirectReuseWords;
        pc.trial_rect[0] = switches.direct_reuse_rect[0];
        pc.trial_rect[1] = switches.direct_reuse_rect[1];
    }

    bool dirty = true;
    emit_cached_view_pass(rays_pass_, dirty,
                          view_pass_name(in.chosen_by_other, "deferred.direct_rays", "other:deferred.direct_rays"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: direct rays");
        DispatchCall dc{};
        dc.pipeline = pipeline.get();
        // Half a row's blocks trace a frame (direct_light.glsl's velk_direct_block_active).
        dc.groups_x = ((blocks_x + 1u) / 2u + 7u) / 8u;
        dc.groups_y = (blocks_y + 7u) / 8u;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(pc);
        std::memcpy(dc.root_constants, &pc, sizeof(pc));
        cmd->record_dispatch(dc);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(in.gbuffer));
        rec.held.push_back(pipeline);
        // What the culling, the resolve and the passes before it wrote.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
    });

    // The filter, a thread a pixel (direct_filter.glsl).
    DirectFilterPushC fpc{};
    fpc.globals_base = pc.globals_base;
    fpc.width = width;
    fpc.height = height;
    fpc.lights_base = pc.lights_base;
    fpc.albedo_tex_id = pc.albedo_tex_id;
    fpc.normal_tex_id = pc.normal_tex_id;
    fpc.worldpos_tex_id = pc.worldpos_tex_id;
    fpc.material_tex_id = pc.material_tex_id;
    fpc.specular_tex_id = pc.specular_tex_id;
    fpc.blocks_word = blocks_word;
    fpc.history_out = history_word;
    fpc.history_last = last_word;
    fpc.counts_word = counts ? static_cast<uint32_t>(slot_at / sizeof(uint32_t)) + kDirectRayFilter : kLightNone;
    // Without the trace: no pixel is traced, and the word is never read.
    fpc.trace_word = kLightNone;
    fpc.trace_pixels[0] = kLightNone;
    fpc.trace_pixels[1] = kLightNone;
    if (tracing) {
        fpc.trace_word = static_cast<uint32_t>(
            (trace_words_.offset() + uint64_t(slot) * kDirectTracePixels * kDirectTraceWords * sizeof(uint32_t)) / sizeof(uint32_t));
        fpc.trace_pixels[0] = trace_pixels[0];
        fpc.trace_pixels[1] = trace_pixels[1];
    }
    bool filter_dirty = true;
    emit_cached_view_pass(filter_pass_, filter_dirty,
                          view_pass_name(in.chosen_by_other, "deferred.direct_filter", "other:deferred.direct_filter"),
                          graph, [&](CachedPassRecording& rec) {
        auto cmd = ctx.backend->create_command_buffer();
        if (!cmd) return;
        cmd->begin_recording();
        cmd->push_label("DeferredPath: direct filter");
        DispatchCall dc{};
        dc.pipeline = filter_pipeline.get();
        dc.groups_x = (width + 7u) / 8u;
        dc.groups_y = (height + 7u) / 8u;
        dc.groups_z = 1;
        dc.root_constants_size = sizeof(fpc);
        std::memcpy(dc.root_constants, &fpc, sizeof(fpc));
        cmd->record_dispatch(dc);
        cmd->pop_label();
        cmd->end_recording();
        rec.cmd = std::move(cmd);
        rec.reads.push_back(interface_pointer_cast<IGpuResource>(in.gbuffer));
        rec.held.push_back(filter_pipeline);
        // The blocks' words the rays just wrote.
        rec.declare(GpuWork::Compute, {{GpuWork::Compute | GpuWork::Graphics | GpuWork::Transfer, GpuWork::Compute}});
    });
}

} // namespace velk
