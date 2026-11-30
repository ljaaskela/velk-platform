#ifndef VELK_ARENA_DEPTH_PYRAMID
#define VELK_ARENA_DEPTH_PYRAMID
// The depth pyramid arena (IRenderBackend::kGlobalDepthPyramid): each view's depth pyramid, its
// header and levels (kDepthPyramidHeaderWords in instance_cull_layout.h).
layout(set = 1, binding = 17, std430) buffer VelkPyramidWords { uint data[]; } velk_pyramid;
#endif
