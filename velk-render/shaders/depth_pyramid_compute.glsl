#version 450
#include "velk.glsl"

layout(local_size_x = 8, local_size_y = 8) in;

#velk_include VELK_ARENA_DEPTH_PYRAMID_GLSL
#velk_include VELK_ARENA_PIXELS_GLSL

layout(push_constant) uniform PC {
    uint depth_id;       // the depth texture, when source_word is 0xFFFFFFFF
    uint source_word;    // the level read, in the depth pyramid arena
    uint source_width;
    uint source_height;
    uint target_word;    // the level written, in the depth pyramid arena
    uint width;
    uint height;
    uint compute_word;   // compute raster's depth plane in the pixels arena, a word a pixel, or 0xFFFFFFFF for none
    uint farthest_word;  // the pyramid's kDepthPyramidFarthest, in the depth pyramid arena
    uint farthest_step;  // 0 the first level, which finds it; 1 the second, which keeps it; 2 neither
    uint nearest_shift;  // how far past a level's words the frame's nearest depth's are (kDepthPyramidNearestNow)
} pc;

// The nearest depth of the source texel at `at`: the depth itself at the first level, else the
// previous level's nearest.
float read_nearest(ivec2 at, float depth)
{
    if (pc.source_word == 0xFFFFFFFFu) return depth;
    return uintBitsToFloat(velk_pyramid.data[pc.source_word + pc.nearest_shift + uint(at.y) * pc.source_width + uint(at.x)]);
}

float read_source(ivec2 at)
{
    if (pc.source_word == 0xFFFFFFFFu) {
        float depth = texelFetch(velk_textures[nonuniformEXT(pc.depth_id)], at, 0).r;
        if (pc.compute_word != 0xFFFFFFFFu) {
            // Its lowest bits break ties, not part of the depth.
            uint drawn = velk_pixels.data[pc.compute_word + uint(at.y) * pc.source_width + uint(at.x)];
            depth = max(depth, uintBitsToFloat(drawn & ~0xFFu));
        }
        return depth;
    }
    return uintBitsToFloat(velk_pyramid.data[pc.source_word + uint(at.y) * pc.source_width + uint(at.x)]);
}

// The farthest and the nearest depth of a pixel that is not sky (depth 0), as the first level's
// pass finds them, a group's at once.
shared uint s_farthest;
shared uint s_nearest;

void main()
{
    uvec2 id = gl_GlobalInvocationID.xy;
    bool inside = id.x < pc.width && id.y < pc.height;
    if (gl_LocalInvocationIndex == 0u) {
        s_farthest = 0xFFFFFFFFu;
        s_nearest = 0u;
    }
    barrier();

    if (inside) {
        // An odd source's last column or row belongs to the last texel, so that none is left out.
        ivec2 last = ivec2(1 + ((pc.source_width & 1u) != 0u && id.x == pc.width - 1u ? 1 : 0),
                           1 + ((pc.source_height & 1u) != 0u && id.y == pc.height - 1u ? 1 : 0));
        ivec2 limit = ivec2(pc.source_width, pc.source_height) - 1;
        float farthest = 1e30;
        float solid = 1e30;
        float nearest = 0.0;
        float nearest_kept = 0.0;
        for (int y = 0; y <= last.y; ++y) {
            for (int x = 0; x <= last.x; ++x) {
                ivec2 at = min(ivec2(id) * 2 + ivec2(x, y), limit);
                float depth = read_source(at);
                farthest = min(farthest, depth);
                if (depth > 0.0) solid = min(solid, depth);
                nearest = max(nearest, depth);
                nearest_kept = max(nearest_kept, read_nearest(at, depth));
            }
        }
        velk_pyramid.data[pc.target_word + id.y * pc.width + id.x] = floatBitsToUint(farthest);
        velk_pyramid.data[pc.target_word + pc.nearest_shift + id.y * pc.width + id.x] = floatBitsToUint(nearest_kept);
        if (pc.farthest_step == 0u && solid < 1e30) {
            atomicMin(s_farthest, floatBitsToUint(solid));
            atomicMax(s_nearest, floatBitsToUint(nearest));
        }
    }
    barrier();
    // The first level's pass: the group's farthest and nearest into the frame's. The second's:
    // those kept for the CPU to read (kDepthPyramidFarthestKept, kDepthPyramidNearestKept), and
    // the frame's emptied for the next.
    if (gl_LocalInvocationIndex == 0u && pc.farthest_step == 0u && s_farthest != 0xFFFFFFFFu) {
        atomicMin(velk_pyramid.data[pc.farthest_word], s_farthest);
        atomicMax(velk_pyramid.data[pc.farthest_word + 2u], s_nearest);
    }
    if (gl_GlobalInvocationID.x == 0u && gl_GlobalInvocationID.y == 0u && pc.farthest_step == 1u) {
        velk_pyramid.data[pc.farthest_word + 1u] = velk_pyramid.data[pc.farthest_word];
        velk_pyramid.data[pc.farthest_word] = 0xFFFFFFFFu;
        velk_pyramid.data[pc.farthest_word + 3u] = velk_pyramid.data[pc.farthest_word + 2u];
        velk_pyramid.data[pc.farthest_word + 2u] = 0u;
    }
}
