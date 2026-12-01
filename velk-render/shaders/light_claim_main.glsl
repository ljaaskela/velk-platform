#version 450
#extension GL_KHR_shader_subgroup_ballot : require
#define VELK_LIGHT_WRITE
// The claim's marks of pages read are taken once a subgroup for each page (velk_light_mark_read).
#define VELK_CLAIM_SUBGROUP 1
#include "velk.glsl"

layout(local_size_x = 8, local_size_y = 8) in;

struct LightInstance {
    mat4 world_matrix;
    vec4 offset;
    vec4 size;
    vec4 color;
    uvec4 params;
};

layout(set = 1, binding = 3, scalar) readonly buffer LightInstances { LightInstance data[]; } light_instances;

layout(push_constant) uniform PC {
    uint ids_word;
    uint width;
    uint height;
    uint pool_word;
    float light_pixels;
    uint lights;  // the scene's lights, at most VELK_LIGHT_SLOTS
    uint position_id;  // the G-buffer's positions, with each triangle's longest edge
    uint mode;    // 0 the screen's pixels; after the search, 1 the dispatch of 2, which claims again
} pc;

uvec2 g_coord;  // the thread's pixel
// Claiming again after the search (mode 2): what is listed then, and nothing put on the search or
// split lists. A blended fragment claimed again reads its own place, as its pass left it.
bool g_light_replay = false;
bool g_replay_blended = false;
vec3 g_replay_weights;
float g_replay_longest;
float g_replay_distance;
bool g_replay_listed = false;

// As the resolve left them for the lighting: where the pixel is in its triangle, and from the
// G-buffer's positions, its distance and its triangle's longest edge.
vec3 velk_claim_weights()
{
    return g_replay_blended ? g_replay_weights : velk_pixel_weights(pc.ids_word, pc.width, ivec2(g_coord));
}

// Its triangle's longest edge in world units, and the pixels a world unit is where it is.
float velk_claim_tri_size()
{
    if (g_replay_blended) return g_replay_longest;
    return texelFetch(velk_textures[nonuniformEXT(pc.position_id)], ivec2(g_coord), 0).w;
}

float velk_claim_px_per_world(GlobalData g)
{
    float distance = g_replay_blended ? g_replay_distance
                                      : length(texelFetch(velk_textures[nonuniformEXT(pc.position_id)], ivec2(g_coord), 0).xyz);
    mat4 vp = g.view_projection;
    return length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5 / max(distance, 1e-4);
}

float velk_claim_tri_px(GlobalData g)
{
    return velk_claim_tri_size() * velk_claim_px_per_world(g);
}

mat4 velk_claim_world(VelkDrawData d, uvec2 ids)
{
    LightInstance li = light_instances.data[d.instances_base + velk_ids_slot(d, ids)];
    return velk_sized_world(li.world_matrix, li.offset.xyz, li.size.xyz);
}

void velk_light_replay_later();
#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_LIST_GLSL
#velk_include VELK_LIGHT_CLAIM_GLSL

// Lists the pixel to be claimed again after the search, once: its record or a piece it reads is
// laid out or made there. Past the list's room the claim again covers the screen.
void velk_light_replay_later()
{
    if (g_light_replay || g_replay_listed) return;
    g_replay_listed = true;
    uint at = atomicAdd(velk_light.data[pc.pool_word + VELK_POOL_REPLAY], 1u);
    if (at >= VELK_LIGHT_REPLAY_CAPACITY) return;
    velk_light.data[velk_light.data[pc.pool_word + VELK_POOL_REPLAY_WORD] + at] = (g_coord.y << 16u) | g_coord.x;
}

// Claims the pixel at `coord` as the screen's pixels are claimed.
void velk_claim_pixel(uvec2 coord)
{
    g_coord = coord;
    uvec2 ids = velk_pixel_ids(pc.ids_word, pc.width, ivec2(coord));
    if (ids.x == 0u) return;
    VelkDrawData d = velk_draw_data.data[velk_ids_draw(ids)];
    uint record = velk_ids_record(d, ids);
    if (record == VELK_NO_RECORD) return;
    velk_light_claim(d, ids, record);
}

// The claim again's threads a row of groups: its dispatch's width in groups.
#define VELK_REPLAY_ROW 1024u

void main()
{
    uint pool = pc.pool_word;
    if (pc.mode == 1u) {
        // The dispatch that claims again: the pixels listed, or the screen when they were past the
        // list's room, then the blended fragments listed, as far as their room.
        if (gl_GlobalInvocationID.x != 0u || gl_GlobalInvocationID.y != 0u) return;
        uint listed = velk_light.data[pool + VELK_POOL_REPLAY];
        bool full = listed > VELK_LIGHT_REPLAY_CAPACITY;
        uint pixels = full ? pc.width * pc.height : listed;
        uint asked = velk_light.data[pool + VELK_POOL_REPLAY_BLENDED];
        uint fragments = min(asked, VELK_LIGHT_REPLAY_BLENDED_CAPACITY);
        uint groups = (pixels + fragments + 63u) / 64u;
        velk_light.data[pool + VELK_POOL_REPLAY_ARGS] = min(groups, VELK_REPLAY_ROW);
        velk_light.data[pool + VELK_POOL_REPLAY_ARGS + 1u] = (groups + VELK_REPLAY_ROW - 1u) / VELK_REPLAY_ROW;
        velk_light.data[pool + VELK_POOL_REPLAY_ARGS + 2u] = 1u;
        velk_light.data[pool + VELK_POOL_SUM_REPLAY] += pixels;
        velk_light.data[pool + VELK_POOL_SUM_REPLAY + 1u] += fragments;
        velk_light.data[pool + VELK_POOL_SUM_REPLAY + 2u] += full ? 1u : 0u;
        velk_light.data[pool + VELK_POOL_SUM_REPLAY + 3u] += asked - fragments;
        return;
    }
    if (pc.mode == 2u) {
        g_light_replay = true;
        uint index = (gl_WorkGroupID.y * VELK_REPLAY_ROW + gl_WorkGroupID.x) * 64u + gl_LocalInvocationIndex;
        uint listed = velk_light.data[pool + VELK_POOL_REPLAY];
        bool full = listed > VELK_LIGHT_REPLAY_CAPACITY;
        uint pixels = full ? pc.width * pc.height : listed;
        if (index < pixels) {
            uvec2 coord;
            if (full) {
                coord = uvec2(index % pc.width, index / pc.width);
            } else {
                uint packed = velk_light.data[velk_light.data[pool + VELK_POOL_REPLAY_WORD] + index];
                coord = uvec2(packed & 0xFFFFu, packed >> 16u);
            }
            if (coord.x < pc.width && coord.y < pc.height) velk_claim_pixel(coord);
            return;
        }
        uint fragment = index - pixels;
        if (fragment >= min(velk_light.data[pool + VELK_POOL_REPLAY_BLENDED], VELK_LIGHT_REPLAY_BLENDED_CAPACITY)) return;
        uint at = velk_light.data[pool + VELK_POOL_REPLAY_BLENDED_WORD] + fragment * VELK_LIGHT_REPLAY_BLENDED_WORDS;
        uvec2 ids = uvec2(velk_light.data[at], velk_light.data[at + 1u]);
        g_replay_blended = true;
        g_replay_weights = vec3(uintBitsToFloat(velk_light.data[at + 2u]), uintBitsToFloat(velk_light.data[at + 3u]),
                                uintBitsToFloat(velk_light.data[at + 4u]));
        g_replay_longest = uintBitsToFloat(velk_light.data[at + 5u]);
        g_replay_distance = uintBitsToFloat(velk_light.data[at + 6u]);
        VelkDrawData d = velk_draw_data.data[velk_ids_draw(ids)];
        uint record = velk_ids_record(d, ids);
        if (record == VELK_NO_RECORD) return;
        velk_light_claim(d, ids, record);
        return;
    }
    uvec2 coord = gl_GlobalInvocationID.xy;
    // The scene's lights, for what the next frame's mark lists (light_mark_src).
    if (coord.x == 0u && coord.y == 0u) velk_light.data[pool + VELK_POOL_LIGHTS] = pc.lights;
    if (coord.x >= pc.width || coord.y >= pc.height) return;
    velk_claim_pixel(coord);
}
