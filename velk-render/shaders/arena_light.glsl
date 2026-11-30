#ifndef VELK_ARENA_LIGHT
#define VELK_ARENA_LIGHT
// The light arena (IRenderBackend::kGlobalLight) as raw words, velk_light: each view's light pool,
// light grid and header, shadow map table and casters, change list, screen probes with their rays,
// list and cells, soft shadows, and the light of its kept cut's records and of the quad trees'
// nodes (light_pool_layout.h). Read only, unless the shader defines, before its first include of
// this, VELK_LIGHT_WRITE to write it, or VELK_LIGHT_COHERENT to read what other invocations of the
// same dispatch write.
#if defined(VELK_LIGHT_COHERENT)
layout(set = 1, binding = 19, std430) coherent buffer VelkLight { uint data[]; } velk_light;
#elif defined(VELK_LIGHT_WRITE)
layout(set = 1, binding = 19, std430) buffer VelkLight { uint data[]; } velk_light;
#else
layout(set = 1, binding = 19, std430) readonly buffer VelkLight { uint data[]; } velk_light;
#endif
#endif
