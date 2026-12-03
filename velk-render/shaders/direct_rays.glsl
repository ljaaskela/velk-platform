#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_ARENA_DEBUG_GLSL
#velk_include VELK_DIRECT_LIGHT_GLSL
// VELK_DIRECT_RAYS=1 (debug): one shadow ray per 4x4 pixel block. A thread a block: one pixel of
// it picked by a hash of the block and the frame (velk_direct_receiver), and one of that pixel's
// lights (velk_light_slots_at), picked by the hash with a chance in proportion to what it brings
// the pixel (velk_direct_weight); a ray from the pixel to the light's centre through the scene,
// as the soft shadows' rays cast it. Writes the block's words (VELK_DIRECT_LIGHT_GLSL) from
// pc.spare0, and counts what it did: pc.spare1 is the frame's counts' first word in the debug
// arena, the frame, then the words below.

#define VELK_DIRECT_BLOCKS 1u     // blocks inside the image
#define VELK_DIRECT_RECEIVERS 2u  // of those, with a lit surface at the picked pixel that a light reaches
#define VELK_DIRECT_RAYS 3u       // rays cast through the scene
#define VELK_DIRECT_BLOCKED 4u    // receivers whose light was kept from them
#define VELK_DIRECT_STEPS 5u      // the rays' walk steps
#define VELK_DIRECT_TOP 6u        // top tree nodes visited
#define VELK_DIRECT_PARTITION 7u  // partition tree nodes visited
#define VELK_DIRECT_MESH 8u       // mesh tree nodes visited
#define VELK_DIRECT_COUNTS 8u

shared uint s_direct_counts[VELK_DIRECT_COUNTS];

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
    float total = 0.0;
    uint through = 0u;
    if (inside && pc.light_count != 0u) {
        uint h = velk_direct_block_hash(block, blocks.x);
        ivec2 coord = velk_direct_receiver(block, h, width, height);
        vec3 n3 = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], coord, 0).xyz;
        vec4 mat = texelFetch(velk_textures[nonuniformEXT(pc.material_tex_id)], coord, 0);
        uint lighting_mode = uint(mat.b * 255.0 + 0.5);
        // Sky, or a surface that takes no light, casts nothing.
        if (dot(n3, n3) >= 1e-6 && lighting_mode != 0u) {
            vec3 p = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], coord, 0).xyz;
            bool stand_in = velk_stand_in_unpack(mat.a) >= 0.0;
            bool two_sided = texelFetch(velk_textures[nonuniformEXT(pc.emissive_tex_id)], coord, 0).a > 0.0;
            // A stand-in for small pieces faces every way (velk_points_blocked).
            vec3 nrm = stand_in ? vec3(0.0) : normalize(n3);
            uint slots[VELK_LIGHT_SLOTS];
            velk_light_slots_at(p, 0.0, slots);
            float weights[VELK_LIGHT_SLOTS];
            for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                weights[k] = 0.0;
                if (slots[k] == VELK_LIGHT_NONE) continue;
                weights[k] = velk_direct_weight(velk_light_at(pc.lights_base + slots[k]), p, nrm, two_sided);
                total += weights[k];
            }
            if (total > 0.0) {
                receiver = 1u;
                float pick = float(h >> 8u) * (1.0 / 16777216.0) * total;
                uint picked = VELK_LIGHT_NONE;
                for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                    if (weights[k] <= 0.0) continue;
                    picked = slots[k];
                    if (pick < weights[k]) break;
                    pick -= weights[k];
                }
                blocked = velk_points_blocked(velk_light_at(pc.lights_base + picked), p, nrm, velk_point_lift(p), two_sided) > 0.0 ? 1u : 0u;
                through = 1u - blocked;
            }
        }
    }
    if (inside) {
        uint word = pc.spare0 + (block.y * blocks.x + block.x) * VELK_DIRECT_BLOCK_WORDS;
        velk_light.data[word] = floatBitsToUint(total);
        velk_light.data[word + 1u] = through;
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
