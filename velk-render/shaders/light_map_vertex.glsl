#version 450
#include "velk.glsl"

// One face of a moving light's shadow map: each record of its caster list (light_cull_main_src),
// an instance of the draw, its triangles fetched from the mesh words and placed in the world, or a
// quad's two from its node.
layout(push_constant) uniform PC {
    vec4 light;     // where the light is, in the world; a directional light's cascade box's middle, and w its half width
    vec4 axis;      // a spot or directional light's way; a directional light's w its box's half depth
    uint casters;   // the word of its caster list
    uint face;      // the face drawn: 0 to 5 of a cube, VELK_LIGHT_MAP_SPOT or VELK_LIGHT_MAP_SUN
    float scale;    // a spot's: 1 over the tangent of its cone
    uint pad;
} pc;

struct CasterInstance {
    mat4 world_matrix;
    vec4 offset;
    vec4 size;
    vec4 color;
    uvec4 params;
};
VELK_INSTANCES(CasterInstance)
#velk_include VELK_LIGHT_MAP_FACE_GLSL

// light_map_layout.h, as the shader reads it.
#define LIGHT_CASTERS_HEADER_WORDS 16u
#define LIGHT_CASTER_CAPACITY 16384u
#define LIGHT_CASTER_COMMAND_WORDS 4u
#define LIGHT_CASTER_RECORD_WORDS 2u
#define LIGHT_MAP_FACES 6u

layout(location = 0) out float v_distance;

vec3 velk_light_map_vec3(uint at)
{
    return vec3(uintBitsToFloat(velk_culling.data[at]), uintBitsToFloat(velk_culling.data[at + 1u]),
                uintBitsToFloat(velk_culling.data[at + 2u]));
}

void main()
{
    // The face's command names the record by its place (its first instance).
    uint record = pc.casters + LIGHT_CASTERS_HEADER_WORDS + LIGHT_MAP_FACES * LIGHT_CASTER_CAPACITY * LIGHT_CASTER_COMMAND_WORDS
                + uint(gl_InstanceIndex) * LIGHT_CASTER_RECORD_WORDS;
    uint what = velk_culling.data[record];
    uint cluster = velk_culling.data[record + 1u];
    uint corner = uint(gl_VertexIndex);
    vec3 world;
    if (cluster == 0xFFFFFFFFu) {
        // A quad: its corners from its node, the triangles 0, 1, 2 and 1, 3, 2 of corners 0 (-u -v),
        // 1 (+u -v), 2 (-u +v) and 3 (+u +v).
        const uint corners[6] = uint[](0u, 1u, 2u, 1u, 3u, 2u);
        uint c = corners[min(corner, 5u)];
        vec3 u = velk_light_map_vec3(what + VELK_QUAD_NODE_U);
        vec3 v = velk_light_map_vec3(what + VELK_QUAD_NODE_V);
        world = velk_light_map_vec3(what + VELK_QUAD_NODE_CENTER) + ((c & 1u) != 0u ? u : -u) + ((c & 2u) != 0u ? v : -v);
    } else {
        // A cluster: its indices count from its first vertex.
        uint index = velk_mesh_words.data[velk_culling.data[cluster + VELK_LOD_CLUSTER_INDEX] + corner];
        uint vertex = velk_culling.data[cluster + VELK_LOD_CLUSTER_VERTEX] + index * VELK_VERTEX3D_WORDS;
        vec3 local = vec3(uintBitsToFloat(velk_mesh_words.data[vertex]), uintBitsToFloat(velk_mesh_words.data[vertex + 1u]),
                          uintBitsToFloat(velk_mesh_words.data[vertex + 2u]));
        CasterInstance inst = velk_instances.data[what];
        world = (inst.world_matrix * vec4(inst.offset.xyz + local * inst.size.xyz, 1.0)).xyz;
    }
    vec3 rel = world - pc.light.xyz;
    if (pc.face == VELK_LIGHT_MAP_SUN) {
        // A directional light's: how far along its light from the side of its box nearest it.
        v_distance = dot(rel, pc.axis.xyz) + pc.axis.w;
        gl_Position = velk_light_map_sun_clip(rel, pc.axis.xyz, pc.light.w, pc.axis.w);
        return;
    }
    v_distance = length(rel);
    gl_Position = velk_light_map_clip(rel, pc.face, pc.axis.xyz, pc.scale);
}
