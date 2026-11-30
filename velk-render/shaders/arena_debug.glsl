#ifndef VELK_ARENA_DEBUG
#define VELK_ARENA_DEBUG
// The debug arena (IRenderBackend::kGlobalDebug): the culling trace, the GPU check and the test words.
layout(set = 1, binding = 20, std430) buffer VelkDebugWords { uint data[]; } velk_debug;
#endif
