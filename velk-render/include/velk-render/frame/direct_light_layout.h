#ifndef VELK_RENDER_FRAME_DIRECT_LIGHT_LAYOUT_H
#define VELK_RENDER_FRAME_DIRECT_LIGHT_LAYOUT_H

#include <cstdint>

namespace velk {

// Sizes in words in the light arena, and block side in pixels.
#define VELK_DIRECT_SIZE_LAYOUT(X) \
    X(BlockPixels, BLOCK_PIXELS, 2) \
    X(BlockWords, BLOCK_WORDS, 4) \
    X(PixelWords, PIXEL_WORDS, 4) \
    X(RecordWords, RECORD_WORDS, 7) \
    X(VisBuckets, VIS_BUCKETS, 16384)

// Debug arena offsets from the frame stamp, except FilterSampled and FilterMoving,
// which are relative to RayFilter. The split counters occupy the gap between filter counters.
#define VELK_DIRECT_COUNTER_LAYOUT(X) \
    X(RaySlots, RAY_SLOTS, 8) \
    X(RaySlotWords, RAY_SLOT_WORDS, 48) \
    X(RayCounts, COUNTS, 8) \
    X(RayTransparentRays, TRANSPARENT_RAYS, 12) \
    X(RayTransparentFragments, TRANSPARENT_FRAGMENTS, 13) \
    X(RayStandIns, STAND_INS, 14) \
    X(RayStandInCells, STAND_IN_CELLS, 15) \
    X(RayFilter, FILTER, 16) \
    X(RayFilterCounts, FILTER_BASE_COUNTS, 16) \
    X(RaySplit, SPLIT, 32) \
    X(RaySplitCounts, SPLIT_COUNTS, 6) \
    X(FilterSampled, FILTER_SAMPLED, 23) \
    X(FilterMoving, FILTER_MOVING, 24) \
    X(FilterCounts, FILTER_COUNTS, 25)

// Gradient and reuse trial records in the debug arena.
#define VELK_DIRECT_TRIAL_LAYOUT(X) \
    X(GradientWords, GRADIENT_WORDS, 1024) \
    X(D1Logged, D1_LOGGED, 65) \
    X(D1Detail, D1_DETAIL, 96) \
    X(D1DetailWords, D1_DETAIL_WORDS, 24) \
    X(D1Details, D1_DETAILS, 32) \
    X(ReuseWords, REUSE_WORDS, 2560) \
    X(ReuseEstimators, REUSE_ESTIMATORS, 6) \
    X(ReuseBins, REUSE_BINS, 129)

// Per-pixel trace records in the debug arena.
#define VELK_DIRECT_TRACE_LAYOUT(X) \
    X(TraceWords, TRACE_WORDS, 195) \
    X(TracePixels, TRACE_PIXELS, 2)

#define VELK_DIRECT_CPP_WORD(cpp, glsl, word) inline constexpr uint32_t kDirect##cpp = word;
#define VELK_DIRECT_GLSL_WORD(cpp, glsl, word) "#define VELK_DIRECT_" #glsl " " #word "u\n"

VELK_DIRECT_SIZE_LAYOUT(VELK_DIRECT_CPP_WORD)
VELK_DIRECT_COUNTER_LAYOUT(VELK_DIRECT_CPP_WORD)
VELK_DIRECT_TRIAL_LAYOUT(VELK_DIRECT_CPP_WORD)
VELK_DIRECT_TRACE_LAYOUT(VELK_DIRECT_CPP_WORD)

#define VELK_DIRECT_LAYOUT_GLSL \
    VELK_DIRECT_SIZE_LAYOUT(VELK_DIRECT_GLSL_WORD) \
    VELK_DIRECT_COUNTER_LAYOUT(VELK_DIRECT_GLSL_WORD) \
    VELK_DIRECT_TRIAL_LAYOUT(VELK_DIRECT_GLSL_WORD) \
    VELK_DIRECT_TRACE_LAYOUT(VELK_DIRECT_GLSL_WORD)

static_assert(kDirectRayFilter + kDirectRayFilterCounts <= kDirectRaySplit);
static_assert(kDirectRaySplit + kDirectRaySplitCounts <= kDirectRayFilter + kDirectFilterSampled);
static_assert(kDirectRayFilter + kDirectFilterCounts <= kDirectRaySlotWords);
static_assert(kDirectD1Detail + kDirectD1Details * kDirectD1DetailWords <= kDirectGradientWords);

} // namespace velk

#endif // VELK_RENDER_FRAME_DIRECT_LIGHT_LAYOUT_H
