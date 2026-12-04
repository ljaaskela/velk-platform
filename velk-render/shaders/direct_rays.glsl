#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_SURFACE_LIGHTS_GLSL
#ifdef VELK_DIRECT_RAY_COUNTS
#velk_include VELK_ARENA_DEBUG_GLSL
#endif
#velk_include VELK_DIRECT_LIGHT_GLSL
// Shadow rays per block of VELK_DIRECT_BLOCK_PIXELS square, the blocks that trace this frame
// (velk_direct_block_active). A thread a block: one pixel of it picked by a hash of the
// block and the frame (velk_direct_receiver), and of that pixel's lights (velk_light_slots_at),
// weighed by what each brings it unshadowed (velk_surface_light, the luminance of all its terms),
// those bringing at least kDirectShare of the most, up to kDirectTraced, and one of the rest
// picked by the hash in proportion to what it brings among them: at most kDirectTraced + 1
// lights. For each a ray from the pixel through the scene to a place on the light, a new one each
// time the block traces (velk_light_sample_way: the centre of a light of no size), and a march on
// screen toward it (velk_direct_contact). Writes the block's words (VELK_DIRECT_LIGHT_GLSL) from
// pc.spare0: the sum of those lights' diffuse light and highlight there, as far as each gets
// through, the picked one's over its chance, and the half width of the penumbra the blocked ones
// cast there (velk_direct_penumbra). pc.spare6 is the
// specular attachment, as the lighting reads it. With VELK_DIRECT_RAY_COUNTS, counts what it did:
// pc.spare1 is the frame's counts' first word in the debug arena, the frame, then the words below.

// The contact march's reach on screen, in pixels.
const float kContactPixels = 24.0;
// A light bringing at least this share of what the most a light brings is traced, up to
// kDirectTraced of them; the rest share one picked ray.
const float kDirectShare = 0.25;
const uint kDirectTraced = 3u;

#ifdef VELK_DIRECT_RAY_COUNTS
#define VELK_DIRECT_BLOCKS 1u     // blocks inside the image
#define VELK_DIRECT_RECEIVERS 2u  // of those, with a lit surface at the picked pixel that a light reaches
#define VELK_DIRECT_RAYS 3u       // rays cast through the scene
#define VELK_DIRECT_BLOCKED 4u    // lights kept from their receivers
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
#endif

void main()
{
#ifdef VELK_DIRECT_RAY_COUNTS
    uint lane = gl_LocalInvocationIndex;
    if (lane < VELK_DIRECT_COUNTS) s_direct_counts[lane] = 0u;
    barrier();
#endif

    uint width = pc.width;
    uint height = pc.height;
    uvec2 blocks = (uvec2(width, height) + VELK_DIRECT_BLOCK_PIXELS - 1u) / VELK_DIRECT_BLOCK_PIXELS;
    // A thread a block that traces this frame: half a row's blocks.
    uvec2 block = uvec2(velk_direct_active_column(gl_GlobalInvocationID.x, gl_GlobalInvocationID.y), gl_GlobalInvocationID.y);
    // No lane returns: every one reaches the barrier below.
    bool inside = block.x < blocks.x && block.y < blocks.y;
    uint receiver = 0u;
    uint blocked = 0u;
    bool by_ray = false;
    bool by_contact = false;
    vec3 diffuse_out = vec3(0.0);
    vec3 specular_out = vec3(0.0);
    uint flags = 0u;
    // The penumbra's half width over the blocked lights, each weighed by what it brings unshadowed.
    float penumbra_sum = 0.0;
    float penumbra_weight = 0.0;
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
                // The lights it traces: those bringing at least kDirectShare of the most any
                // brings, the most first and equal ones in slot order, up to kDirectTraced, each at
                // chance 1; then one of the rest, picked in proportion to what it brings among them.
                float most = 0.0;
                for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) most = max(most, weights[k]);
                uint chosen[kDirectTraced + 1u];
                float chances[kDirectTraced + 1u];
                uint count = 0u;
                for (uint n = 0u; n < kDirectTraced; ++n) {
                    uint best = VELK_LIGHT_NONE;
                    for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                        if (weights[k] < kDirectShare * most || weights[k] <= 0.0) continue;
                        if (best == VELK_LIGHT_NONE || weights[k] > weights[best]) best = k;
                    }
                    if (best == VELK_LIGHT_NONE) break;
                    chosen[count] = best;
                    chances[count] = 1.0;
                    ++count;
                    // Taken: out of the rest.
                    weights[best] = -weights[best];
                }
                float rest = 0.0;
                for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) rest += max(weights[k], 0.0);
                if (rest > 0.0) {
                    float rest_weights[VELK_LIGHT_SLOTS];
                    for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) rest_weights[k] = max(weights[k], 0.0);
                    float chance;
                    chosen[count] = velk_direct_pick(rest_weights, rest, h, chance);
                    chances[count] = chance;
                    ++count;
                }
                float lift = velk_point_lift(p);
                // This block's sample count: it traces every other frame (velk_direct_block_active).
                uint sample_index = VELK_GLOBALS.present_counter >> 1u;
                uint place = block.y * blocks.x + block.x;
                for (uint c = 0u; c < count; ++c) {
                    uint i = slots[chosen[c]];
                    Light light = velk_light_at(pc.lights_base + i);
                    // A place on the light, a new one each time the block traces, for its penumbra;
                    // the ray and the march on screen both toward it.
                    float to_light;
                    vec3 way = velk_light_sample_way(light, p, velk_light_xi(place, i, sample_index), to_light);
                    bool hit = velk_points_blocked(p, nrm, lift, two_sided, way, to_light) > 0.0;
                    by_ray = by_ray || hit;
                    // The ray's blocker gives the penumbra; one the march finds is within its reach
                    // on screen of the receiver, a sharp shadow.
                    float penumbra = hit ? velk_direct_penumbra(light.params.w, light.flags.x == 0u, p, velk_ray_blocker_t, to_light)
                                         : 0.0;
                    if (!hit) {
                        // On screen right in front of it, toward the same place.
                        vec3 facing = dot(nrm, nrm) > 0.0 && two_sided && dot(nrm, way) < 0.0 ? -nrm : nrm;
                        hit = velk_direct_contact(p, facing, way, to_light * 0.999, lift, kContactPixels);
                        by_contact = by_contact || hit;
                    }
                    if (hit) {
                        // Its weight, negated once it was taken (above).
                        float brings = abs(weights[chosen[c]]);
                        penumbra_sum += brings * penumbra;
                        penumbra_weight += brings;
                        ++blocked;
                        continue;
                    }
                    vec3 d = vec3(0.0), s = vec3(0.0), area_d = vec3(0.0), area_s = vec3(0.0);
                    velk_surface_light(i, 1.0, p, N, V, F0, F90, roughness, stand_in, transmission, d, s, area_d, area_s);
                    diffuse_out += (d + area_d) / chances[c];
                    specular_out += (s + area_s) / chances[c];
                }
            }
            // A lit surface is a sample: what its lights bring it, nothing when all were blocked or
            // no light reaches it. Only sky and unlit surfaces are not.
            flags = velk_direct_block_flags(true, roughness, dot(F0, vec3(0.2126, 0.7152, 0.0722)))
                  | (by_ray ? VELK_DIRECT_BY_RAY : 0u) | (by_contact ? VELK_DIRECT_BY_CONTACT : 0u);
        }
    }
    if (inside) {
        uint word = pc.spare0 + (block.y * blocks.x + block.x) * VELK_DIRECT_BLOCK_WORDS;
        velk_light.data[word] = velk_pack_rgb9e5(diffuse_out);
        velk_light.data[word + 1u] = velk_pack_rgb9e5(specular_out);
        velk_light.data[word + 2u] = flags;
        velk_light.data[word + 3u] = floatBitsToUint(penumbra_weight > 0.0 ? penumbra_sum / penumbra_weight : -1.0);
    }
#ifdef VELK_DIRECT_RAY_COUNTS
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
#endif
}
