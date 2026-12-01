#version 450
#define VELK_LIGHT_WRITE
#include "velk.glsl"
#include "velk-ui.glsl"

layout(early_fragment_tests) in;

VELK_VARYINGS_IN

layout(push_constant, std430) uniform VelkPC {
    uint draw_base;
    uint pool_word;
    float light_pixels;
    uint lights;
} pc;

uvec2 g_ids;       // the fragment's, as the visibility buffer would hold them
vec3 g_weights;    // where it is in its triangle
float g_longest;   // its triangle's longest edge, in world units
#velk_include VELK_FRAGMENT_TRIANGLE_GLSL
vec3 velk_claim_weights() { return g_weights; }

float velk_claim_tri_size()
{
    return g_longest;
}

float velk_claim_px_per_world(GlobalData g)
{
    mat4 vp = g.view_projection;
    return length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5 / max(length(v_rel_pos), 1e-4);
}

float velk_claim_tri_px(GlobalData g)
{
    return velk_claim_tri_size() * velk_claim_px_per_world(g);
}

mat4 velk_claim_world(VelkDrawData d, uvec2 ids)
{
    ElementInstance inst = velk_draw_instance(d, velk_ids_slot(d, ids));
    return velk_sized_world(inst.world_matrix, inst.offset.xyz, inst.size.xyz);
}
// A fragment is never claimed again in its own pass: the light claim's dispatch after the search
// claims those it lists (light_claim_src).
bool g_light_replay = false;
bool g_replay_listed = false;
void velk_light_replay_later();
#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_LIST_GLSL
#velk_include VELK_LIGHT_CLAIM_GLSL

// Lists the fragment to be claimed again after the search, once, with what its claim read of
// itself: its ids, weights, triangle's longest edge and distance. Past the list's room it claims
// again on the next frame.
void velk_light_replay_later()
{
    if (g_replay_listed) return;
    g_replay_listed = true;
    uint index = atomicAdd(velk_light.data[pc.pool_word + VELK_POOL_REPLAY_BLENDED], 1u);
    if (index >= VELK_LIGHT_REPLAY_BLENDED_CAPACITY) return;
    uint at = velk_light.data[pc.pool_word + VELK_POOL_REPLAY_BLENDED_WORD] + index * VELK_LIGHT_REPLAY_BLENDED_WORDS;
    velk_light.data[at] = g_ids.x;
    velk_light.data[at + 1u] = g_ids.y;
    velk_light.data[at + 2u] = floatBitsToUint(g_weights.x);
    velk_light.data[at + 3u] = floatBitsToUint(g_weights.y);
    velk_light.data[at + 4u] = floatBitsToUint(g_weights.z);
    velk_light.data[at + 5u] = floatBitsToUint(g_longest);
    velk_light.data[at + 6u] = floatBitsToUint(length(v_rel_pos));
}
void main()
{
    // A helper invocation's atomics give nothing back to go by.
    if (gl_HelperInvocation) return;
    VelkDrawData d = velk_draw_data.data[pc.draw_base];
    // Its triangle as visibility takes it (VELK_VISIBILITY_PRIMITIVE).
#if defined(VELK_LIST_TRIANGLE)
    uint triangle = v_triangle / 3u;
#elif defined(VELK_STRIP_TRIANGLE)
    uint triangle = v_triangle;
#else
    uint triangle = uint(gl_PrimitiveID);
#endif
    g_ids = uvec2(pc.draw_base + 1u, (v_instance << d.triangle_bits) | triangle);
    uint record = velk_ids_record(d, g_ids);
    if (record == VELK_NO_RECORD) return;
    velk_fragment_triangle(d, g_ids, v_rel_pos, g_weights, g_longest);
    velk_light_claim(d, g_ids, record);
}
