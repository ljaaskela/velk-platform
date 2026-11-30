#ifndef VELK_ARENA_PIXELS
#define VELK_ARENA_PIXELS
// The pixels arena (IRenderBackend::kGlobalPixels) as raw words, velk_pixels: each view's compute
// raster depth plane and pixel records (velk_pixel_ids, velk_pixel_weights). Read only, unless the
// shader defines, before its first include of this (velk.glsl includes it), VELK_PIXELS_WRITE.
// VELK_PIXELS_WIDE also declares it as 64-bit words, velk_pixels_wide, for the compute raster's
// one pass; the shader enables 64-bit integers first.
#ifdef VELK_PIXELS_WRITE
layout(set = 1, binding = 18, std430) buffer VelkPixels { uint data[]; } velk_pixels;
#else
layout(set = 1, binding = 18, std430) readonly buffer VelkPixels { uint data[]; } velk_pixels;
#endif
#ifdef VELK_PIXELS_WIDE
layout(set = 1, binding = 18, std430) buffer VelkPixelsWide { uint64_t data[]; } velk_pixels_wide;
#endif
#endif
