#version 450

// A moving light's shadow map: the distance from the light to what the face shows.
layout(location = 0) in float v_distance;
// A patch's place on its disk and how much of it its members cover (light_map_vertex_src).
layout(location = 1) in vec3 v_patch;
layout(location = 2) flat in uint v_patch_id;
layout(location = 0) out vec4 out_distance;

// 0 to 1 from a map pixel and a patch, the same every frame.
float velk_light_map_hash(uvec2 p, uint id)
{
    uint h = (p.x * 0x8da6b343u) ^ (p.y * 0xd8163841u) ^ (id * 0xcb1ab31fu);
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return float(h) / 4294967296.0;
}

void main()
{
    // A patch: its disk, and of it a pixel as often as its members cover, so that the map's taps
    // let through about what a shadow ray would.
    if (v_patch.z >= 0.0) {
        if (dot(v_patch.xy, v_patch.xy) > 1.0) discard;
        if (velk_light_map_hash(uvec2(gl_FragCoord.xy), v_patch_id) >= v_patch.z) discard;
    }
    out_distance = vec4(v_distance, 0.0, 0.0, 0.0);
}
