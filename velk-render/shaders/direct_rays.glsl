#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_SURFACE_LIGHTS_GLSL
#velk_include VELK_ARENA_DEBUG_GLSL
#velk_include VELK_DIRECT_LIGHT_GLSL
// VELK_DIRECT_RAYS=1 (debug): one shadow ray per 4x4 pixel block. A thread a block: one pixel of
// it picked by a hash of the block and the frame (velk_direct_receiver), and one of that pixel's
// lights (velk_light_slots_at), picked by the hash with a chance in proportion to what it brings
// the pixel unshadowed (velk_surface_light, the luminance of all its terms); a ray from the pixel
// to the light's centre through the scene, as the soft shadows' rays cast it, and a march on
// screen toward it (velk_direct_contact). Writes the block's words (VELK_DIRECT_LIGHT_GLSL) from
// pc.spare0: the picked light's diffuse light and highlight there, as far as it gets through,
// over its chance. pc.spare6 is the specular attachment, as the lighting reads it. Counts what it
// did: pc.spare1 is the frame's counts' first word in the debug arena, the frame, then the words
// below.

#define VELK_DIRECT_BLOCKS 1u     // blocks inside the image
#define VELK_DIRECT_RECEIVERS 2u  // of those, with a lit surface at the picked pixel that a light reaches
#define VELK_DIRECT_RAYS 3u       // rays cast through the scene
#define VELK_DIRECT_BLOCKED 4u    // receivers whose light was kept from them
#define VELK_DIRECT_STEPS 5u      // the rays' walk steps
#define VELK_DIRECT_TOP 6u        // top tree nodes visited
#define VELK_DIRECT_PARTITION 7u  // partition tree nodes visited
#define VELK_DIRECT_MESH 8u       // mesh tree nodes visited
#define VELK_DIRECT_COUNTS 8u

// The contact march's reach on screen, in pixels.
const float kContactPixels = 24.0;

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
    bool by_ray = false;
    vec3 diffuse_out = vec3(0.0);
    vec3 specular_out = vec3(0.0);
    uint flags = 0u;
    if (inside && pc.light_count != 0u) {
        uint h = velk_direct_block_hash(block, blocks.x);
        ivec2 coord = velk_direct_receiver(block, h, width, height);
        vec3 n3 = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], coord, 0).xyz;
        vec4 mat = texelFetch(velk_textures[nonuniformEXT(pc.material_tex_id)], coord, 0);
        uint lighting_mode = uint(mat.b * 255.0 + 0.5);
        // Sky, or a surface that takes no light, casts nothing.
        if (dot(n3, n3) >= 1e-6 && lighting_mode != 0u) {
            vec3 p = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], coord, 0).xyz;
            vec4 albedo = texelFetch(velk_textures[nonuniformEXT(pc.albedo_tex_id)], coord, 0);
            vec4 specular = texelFetch(velk_textures[nonuniformEXT(pc.spare6)], coord, 0);
            float transmission = texelFetch(velk_textures[nonuniformEXT(pc.emissive_tex_id)], coord, 0).a;
            // The surface as the lighting takes it.
            vec3 N = normalize(n3);
            vec3 V = normalize(-p);
            float metallic = clamp(mat.r, 0.0, 1.0);
            float roughness = clamp(mat.g, 0.04, 1.0);
            float stand_in = velk_stand_in_unpack(mat.a);
            if (stand_in >= 0.0) roughness = mix(1.0, roughness, stand_in);
            vec3 F0 = mix(specular.rgb * specular.rgb, albedo.rgb, metallic);
            float F90 = mix(specular.a, 1.0, metallic);
            bool two_sided = transmission > 0.0;
            // A stand-in for small pieces faces every way (velk_points_blocked).
            vec3 nrm = stand_in >= 0.0 ? vec3(0.0) : N;

            uint slots[VELK_LIGHT_SLOTS];
            velk_light_slots_at(p, 0.0, slots);
            float weights[VELK_LIGHT_SLOTS];
            float total = 0.0;
            for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                weights[k] = 0.0;
                if (slots[k] == VELK_LIGHT_NONE) continue;
                vec3 d = vec3(0.0), s = vec3(0.0), area_d = vec3(0.0), area_s = vec3(0.0);
                velk_surface_light(slots[k], 1.0, p, N, V, F0, F90, roughness, stand_in, transmission, d, s, area_d, area_s);
                weights[k] = dot(d + s + area_d + area_s, vec3(0.2126, 0.7152, 0.0722));
                total += weights[k];
            }
            if (total > 0.0) {
                receiver = 1u;
                float pick = float(h >> 8u) * (1.0 / 16777216.0) * total;
                uint picked = 0u;
                for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                    if (weights[k] <= 0.0) continue;
                    picked = k;
                    if (pick < weights[k]) break;
                    pick -= weights[k];
                }
                uint i = slots[picked];
                Light light = velk_light_at(pc.lights_base + i);
                float lift = velk_point_lift(p);
                bool hit = velk_points_blocked(light, p, nrm, lift, two_sided) > 0.0;
                by_ray = hit;
                if (!hit) {
                    // On screen right in front of it, toward the same light.
                    float to_light;
                    vec3 way = velk_direct_way(light, p, to_light);
                    vec3 facing = dot(nrm, nrm) > 0.0 && two_sided && dot(nrm, way) < 0.0 ? -nrm : nrm;
                    hit = velk_direct_contact(p, facing, way, to_light * 0.999, lift, kContactPixels);
                }
                blocked = hit ? 1u : 0u;
                if (!hit) {
                    vec3 d = vec3(0.0), s = vec3(0.0), area_d = vec3(0.0), area_s = vec3(0.0);
                    velk_surface_light(i, 1.0, p, N, V, F0, F90, roughness, stand_in, transmission, d, s, area_d, area_s);
                    float chance = weights[picked] / total;
                    diffuse_out = (d + area_d) / chance;
                    specular_out = (s + area_s) / chance;
                }
            }
            // A lit surface is a sample: what its light brings it, nothing when it was blocked or
            // no light reaches it. Only sky and unlit surfaces are not.
            flags = velk_direct_block_flags(true, roughness, dot(F0, vec3(0.2126, 0.7152, 0.0722)))
                  | (blocked != 0u ? (by_ray ? VELK_DIRECT_BY_RAY : VELK_DIRECT_BY_CONTACT) : 0u);
        }
    }
    if (inside) {
        uint word = pc.spare0 + (block.y * blocks.x + block.x) * VELK_DIRECT_BLOCK_WORDS;
        velk_light.data[word] = velk_pack_rgb9e5(diffuse_out);
        velk_light.data[word + 1u] = velk_pack_rgb9e5(specular_out);
        velk_light.data[word + 2u] = flags;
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
