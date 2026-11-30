#ifndef VELK_ARENA_CULLING
#define VELK_ARENA_CULLING
// The culling arena (IRenderBackend::kGlobalCulling) as raw words, velk_culling. Read only, unless
// the shader defines, before its first include of this (velk.glsl includes it), VELK_CULLING_WRITE
// to write it, or VELK_CULLING_COHERENT to read what other invocations of the same dispatch
// write. VELK_CULLING_ROWS also declares it as vec4 rows, read only, velk_culling_rows.
#if defined(VELK_CULLING_COHERENT)
layout(set = 1, binding = 16, std430) coherent buffer VelkCulling { uint data[]; } velk_culling;
#elif defined(VELK_CULLING_WRITE)
layout(set = 1, binding = 16, std430) buffer VelkCulling { uint data[]; } velk_culling;
#else
layout(set = 1, binding = 16, std430) readonly buffer VelkCulling { uint data[]; } velk_culling;
#endif
#ifdef VELK_CULLING_ROWS
layout(set = 1, binding = 16, std430) readonly buffer VelkCullingRows { vec4 data[]; } velk_culling_rows;
#endif
#endif
