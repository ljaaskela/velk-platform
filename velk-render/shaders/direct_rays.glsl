#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_ARENA_DEBUG_GLSL
// VELK_DIRECT_RAYS=1 (debug): what one shadow ray per 4x4 pixel block costs. A thread a block: one
// pixel of it and one light, both picked by a hash of the block and the frame, and a ray from the
// pixel to the light's centre through the scene, as the soft shadows' rays cast it. Its result is
// only counted. pc.spare1 is the frame's counts' first word in the debug arena: the frame, then
// the words below.

#define VELK_DIRECT_BLOCKS 1u     // blocks inside the image
#define VELK_DIRECT_RECEIVERS 2u  // of those, with a lit surface at the picked pixel
#define VELK_DIRECT_RAYS 3u       // rays cast through the scene
#define VELK_DIRECT_BLOCKED 4u    // receivers whose light was kept from them
#define VELK_DIRECT_STEPS 5u      // the rays' walk steps
#define VELK_DIRECT_TOP 6u        // top tree nodes visited
#define VELK_DIRECT_PARTITION 7u  // partition tree nodes visited
#define VELK_DIRECT_MESH 8u       // mesh tree nodes visited
#define VELK_DIRECT_COUNTS 8u

shared uint s_direct_counts[VELK_DIRECT_COUNTS];

uint velk_direct_hash(uint x)
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

void velk_direct_add(uint word, uint value)
{
    if (value != 0u) atomicAdd(s_direct_counts[word - 1u], value);
}

void main()
{
    uint lane = gl_LocalInvocationIndex;
    if (lane < VELK_DIRECT_COUNTS) s_direct_counts[lane] = 0u;
    barrier();

    uint width = pc.width;
    uint height = pc.height;
    uvec2 blocks = (uvec2(width, height) + 3u) / 4u;
    uvec2 block = gl_GlobalInvocationID.xy;
    // No lane returns: every one reaches the barrier below.
    bool inside = block.x < blocks.x && block.y < blocks.y;
    uint receiver = 0u;
    uint blocked = 0u;
    if (inside && pc.light_count != 0u) {
        uint h = velk_direct_hash((block.y * blocks.x + block.x) ^ velk_direct_hash(VELK_GLOBALS.present_counter));
        uvec2 coord = min(block * 4u + uvec2(h & 3u, (h >> 2u) & 3u), uvec2(width - 1u, height - 1u));
        vec2 uv = (vec2(coord) + 0.5) / vec2(float(width), float(height));
        vec3 n3 = velk_texture(pc.normal_tex_id, uv).xyz;
        vec4 mat = velk_texture(pc.material_tex_id, uv);
        uint lighting_mode = uint(mat.b * 255.0 + 0.5);
        // Sky, or a surface that takes no light, casts nothing.
        if (dot(n3, n3) >= 1e-6 && lighting_mode != 0u) {
            receiver = 1u;
            vec3 p = velk_texture(pc.worldpos_tex_id, uv).xyz;
            bool stand_in = velk_stand_in_unpack(mat.a) >= 0.0;
            bool two_sided = velk_texture(pc.emissive_tex_id, uv).a > 0.0;
            // A stand-in for small pieces faces every way (velk_points_blocked).
            vec3 nrm = stand_in ? vec3(0.0) : normalize(n3);
            uint light = (h >> 4u) % pc.light_count;
            blocked = velk_points_blocked(velk_light_at(pc.lights_base + light), p, nrm, velk_point_lift(p), two_sided) > 0.0 ? 1u : 0u;
        }
    }
    velk_direct_add(VELK_DIRECT_BLOCKS, inside ? 1u : 0u);
    velk_direct_add(VELK_DIRECT_RECEIVERS, receiver);
    velk_direct_add(VELK_DIRECT_RAYS, g_rays);
    velk_direct_add(VELK_DIRECT_BLOCKED, blocked);
    velk_direct_add(VELK_DIRECT_STEPS, velk_ray_steps);
    velk_direct_add(VELK_DIRECT_TOP, velk_ray_top_nodes);
    velk_direct_add(VELK_DIRECT_PARTITION, velk_ray_partition_nodes);
    velk_direct_add(VELK_DIRECT_MESH, velk_ray_mesh_nodes);
    barrier();
    if (lane < VELK_DIRECT_COUNTS && s_direct_counts[lane] != 0u) {
        atomicAdd(velk_debug.data[pc.spare1 + 1u + lane], s_direct_counts[lane]);
    }
}
