#version 450
#extension GL_EXT_shader_explicit_arithmetic_types_int64 : require
#define VELK_PIXELS_WRITE
#define VELK_PIXELS_WIDE
#include "velk.glsl"

layout(local_size_x = 8, local_size_y = 8) in;

layout(push_constant) uniform PC {
    uint list_word;    // the tiny list, in the culling arena
    uint planes_word;  // the depth plane, then the pixels' records, in the pixels arena
    uint width;
    uint height;
    uint wide_word;    // the 64-bit words, a pixel each, in the pixels arena
} pc;

void main()
{
    uvec2 coord = gl_GlobalInvocationID.xy;
    if (coord.x >= pc.width || coord.y >= pc.height) return;
    uint pixel = coord.y * pc.width + coord.x;
    uint64_t packed = velk_pixels_wide.data[pc.wide_word / 2u + pixel];
    if (packed == 0ul) return;
    velk_pixels_wide.data[pc.wide_word / 2u + pixel] = 0ul;
    uint low = uint(packed & 0xFFFFFFFFul);
    uint index = low >> 8u;
    uint t = low & 0xFFu;
    if (index >= velk_culling.data[pc.list_word + VELK_TINY_LIST_DRAWN]) return;
    uint record = pc.list_word + VELK_TINY_LIST_RECORDS + index * VELK_TINY_END;
    velk_pixels.data[pc.planes_word + pixel] = uint(packed >> 32);
    uint ids = pc.planes_word + pc.width * pc.height + pixel * VELK_PIXEL_RECORD_WORDS;
    velk_pixels.data[ids] = (velk_culling.data[record + VELK_TINY_DRAW] + 1u) | VELK_IDS_TINY | (t << VELK_IDS_TRIANGLE_SHIFT);
    velk_pixels.data[ids + 1u] = record;
}
