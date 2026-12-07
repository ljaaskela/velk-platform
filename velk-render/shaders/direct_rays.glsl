#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_SURFACE_LIGHTS_GLSL
#if defined(VELK_DIRECT_RAY_COUNTS) || defined(VELK_DIRECT_GRADIENT) || defined(VELK_DIRECT_REUSE)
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
// pc.blocks_word: the sum of those lights' diffuse light and highlight there, as far as each gets
// through, the picked one's over its chance, and the half width of the penumbra the blocked ones
// cast there (velk_direct_penumbra), and whether what a light it traced brings can have changed
// since it last traced (VELK_DIRECT_MOVING), by this frame's change list at word pc.changes_now of
// the light arena and last frame's at pc.changes_last (velk_direct_moved). pc.specular_tex_id is
// the specular attachment, as the lighting reads it. With VELK_DIRECT_RAY_COUNTS, counts what it
// did: pc.counts_word is the frame's counts' first word in the debug arena, the frame, then the
// words below. With VELK_DIRECT_GRADIENT (debug, design-notes/direct_gradient_trial.md), each
// block first replays its record (VELK_DIRECT_RECORD_WORDS) of the sample it traced last time
// toward its strongest light and writes this time's; pc.trial_word is the frame's gradient counts'
// first word in the debug arena (VELK_GRADIENT_*), pc.trial_rect the corners x | y << 16 of the
// rectangle of pixels counted (VELK_LIGHT_NONE for all).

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
// After the filter's counts, from word VELK_DIRECT_SPLIT of the slot: the rays through the scene
// that were blocked, their walk steps and their nodes visited (top, partition and mesh), then the
// same for those that got through.

shared uint s_direct_counts[VELK_DIRECT_COUNTS];
shared uint s_direct_split[VELK_DIRECT_SPLIT_COUNTS];

void velk_direct_add(uint word, uint value)
{
    if (value != 0u) atomicAdd(s_direct_counts[word - 1u], value);
}
#endif

// The place on light `light` (its pool index) that block `block`, of index `place`, aims its `n`th
// shadow ray at (velk_light_sample_way's xi): velk_light_xi; with VELK_DIRECT_FAST (debug,
// design-notes/direct_fast_trial.md) a filter-adapted sample from the table at word pc.fast_table
// of the light arena: its width, height and depth, then a word a sample, R | G << 8, slice after
// slice, row by row; the table shifted by the R2 sequence for each light, so that two lights at a
// block do not share a sample, and by a hash of the pass through its slices, the same for every
// block, so that a block does not repeat its samples each time the slices come round.
vec2 velk_direct_xi(uvec2 block, uint place, uint light, uint n)
{
#ifdef VELK_DIRECT_FAST
    uint base = pc.fast_table;
    uvec3 size = uvec3(velk_light.data[base], velk_light.data[base + 1u], velk_light.data[base + 2u]);
    uint period = n / size.z;
    period ^= period >> 16u; period *= 0x7feb352du;
    period ^= period >> 15u; period *= 0x846ca68bu;
    period ^= period >> 16u;
    uvec2 shift = uvec2(fract(vec2(0.7548776662, 0.5698402910) * float(light)) * vec2(size.xy))
                + uvec2(period, period >> 16u) % size.xy;
    uvec2 at = (block + shift) % size.xy;
    uint s = velk_light.data[base + 3u + ((n % size.z) * size.y + at.y) * size.x + at.x];
    return (vec2(float(s & 0xFFu), float((s >> 8u) & 0xFFu)) + 0.5) / 256.0;
#else
    return velk_light_xi(place, light, n);
#endif
}

// What the change list at word `list` of the light arena (VELK_CHANGE_LIST; VELK_LIGHT_NONE for
// one not known) names that can change what light `light_index` brings a receiver at `o`
// (relative to the camera), whose emitter seen from `o` is a cone of half angle `spread` around
// `centre`, `far` away: VELK_DIRECT_LIST_*. A box counts when its bounding sphere meets the cone,
// out to the light (a directional light's to 1e7); with VELK_DIRECT_GRADIENT also when the box
// meets the ray along `way`.
#define VELK_DIRECT_LIST_SEGMENT 1u
#define VELK_DIRECT_LIST_CONE 2u
#define VELK_DIRECT_LIST_LIGHT 4u
#define VELK_DIRECT_LIST_ALL 8u
#define VELK_DIRECT_LIST_UNKNOWN 32u
uint velk_direct_list(uint list, vec3 o, vec3 way, uint light_index, vec3 centre, float far, float spread)
{
    if (list == VELK_LIGHT_NONE) return VELK_DIRECT_LIST_UNKNOWN;
    // Everything changed, or lights the list had no room for: either moves every block.
    if ((velk_light.data[list + VELK_CHANGE_LIST_FLAGS] & (VELK_CHANGE_LIST_FLAG_ALL | VELK_CHANGE_LIST_FLAG_DIRECT_ALL)) != 0u) {
        return VELK_DIRECT_LIST_ALL;
    }
    vec3 cam = VELK_GLOBALS.cam_pos.xyz;
    uint flags = 0u;
    uint count = min(velk_light.data[list + VELK_CHANGE_LIST_COUNT], VELK_LIGHT_CHANGES);
    far = min(far, 1e7);
    float tan_half = tan(spread);
    float cos_half = cos(spread);
#ifdef VELK_DIRECT_GRADIENT
    for (uint k = 0u; k < count; ++k) {
#else
    // Any flag makes the block moving (VELK_DIRECT_LIST_MOVES): the walk stops at the first.
    for (uint k = 0u; k < count && flags == 0u; ++k) {
#endif
        uint w = list + VELK_CHANGE_LIST_CHANGES + k * VELK_CHANGE_WORDS;
        uint light = velk_light.data[w + VELK_CHANGE_LIGHT];
        if (light != VELK_LIGHT_NONE) {
            if (light == light_index) flags |= VELK_DIRECT_LIST_LIGHT;
            continue;
        }
        vec3 lo = vec3(uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MIN]), uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MIN + 1u]),
                       uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MIN + 2u])) - cam;
        vec3 hi = vec3(uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MAX]), uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MAX + 1u]),
                       uintBitsToFloat(velk_light.data[w + VELK_CHANGE_MAX + 2u])) - cam;
#ifdef VELK_DIRECT_GRADIENT
        vec3 inv = 1.0 / way;
        vec3 t0 = (lo - o) * inv;
        vec3 t1 = (hi - o) * inv;
        vec3 tn = min(t0, t1);
        vec3 tf = max(t0, t1);
        float enter = max(max(tn.x, tn.y), max(tn.z, 0.0));
        float leave = min(min(tf.x, tf.y), min(tf.z, far));
        if (enter <= leave) flags |= VELK_DIRECT_LIST_SEGMENT;
#endif
        vec3 c = (lo + hi) * 0.5;
        float r = length(hi - lo) * 0.5;
        vec3 v = c - o;
        float t = dot(v, centre);
        if (t >= -r && t <= far + r) {
            float d = length(v - centre * t);
            if (d <= max(t, 0.0) * tan_half + r / max(cos_half, 1e-3)) flags |= VELK_DIRECT_LIST_CONE;
        }
    }
    return flags;
}

// The half angle of light `light`'s emitter seen from `dist` away (velk_light_sample_way's shapes):
// a directional light's angular radius, a disc's, an area light's square's bounding disc.
float velk_direct_spread(Light light, float dist)
{
    float size = light.params.w;
    if (size <= 0.0) return 0.0;
    if (light.flags.x == 0u) return min(size, 0.5);
    float radius = light.flags.x == 3u ? size * 1.4143 : size;
    return atan(radius, max(dist, 1e-6));
}

// Whether what light `light` (pool index `light_index`) brings a receiver at `o` (relative to the
// camera) can have changed since its block last traced, two frames ago: by this frame's change
// list (pc.changes_now) or last frame's (pc.changes_last). With `way` a ray's direction, for
// VELK_DIRECT_GRADIENT's counts (VELK_DIRECT_LIST_*).
uint velk_direct_moved(Light light, uint light_index, vec3 o, vec3 way)
{
    float far;
    vec3 centre = velk_light_centre_way(light, o, far);
    float spread = velk_direct_spread(light, far);
    uint flags = velk_direct_list(pc.changes_now, o, way, light_index, centre, far, spread);
#ifndef VELK_DIRECT_GRADIENT
    // Without the gradient's counts any flag makes the block moving: last frame's list is not read.
    if (flags != 0u) return flags;
#endif
    return flags | velk_direct_list(pc.changes_last, o, way, light_index, centre, far, spread);
}

// The flags of velk_direct_moved that make a block moving.
#define VELK_DIRECT_LIST_MOVES (VELK_DIRECT_LIST_CONE | VELK_DIRECT_LIST_LIGHT | VELK_DIRECT_LIST_ALL | VELK_DIRECT_LIST_UNKNOWN)

// World-space cell + 6-face normal + light index hash into pc.vis_table (VELK_DIRECT_VIS_BUCKETS).
// Tracks running visibility (low 16 bits lit, high 16 bits total) to guide 1-ray RIS away from
// occluded lights (e.g. a sun blocked by a roof) while remaining unbiased (min prior = 0.04).
uint velk_direct_vis_face(vec3 n)
{
    vec3 a = abs(n);
    if (a.x >= a.y && a.x >= a.z) return n.x >= 0.0 ? 0u : 1u;
    if (a.y >= a.z) return n.y >= 0.0 ? 2u : 3u;
    return n.z >= 0.0 ? 4u : 5u;
}

uint velk_direct_vis_slot(vec3 world_pos, vec3 n, uint light_index)
{
    ivec3 cell = ivec3(floor(world_pos));
    uint face = velk_direct_vis_face(n);
    uint h = (uint(cell.x) * 0x8da6b343u) ^ (uint(cell.y) * 0xd8163841u) ^ (uint(cell.z) * 0xcb1ab31fu)
           ^ (face * 0x9e3779b9u) ^ (light_index * 0x7feb352du);
    h ^= h >> 16u; h *= 0x7feb352du;
    h ^= h >> 15u; h *= 0x846ca68bu;
    h ^= h >> 16u;
    return h & (VELK_DIRECT_VIS_BUCKETS - 1u);
}

#velk_include VELK_DIRECT_TRIALS_GLSL

void main()
{
#ifdef VELK_DIRECT_RAY_COUNTS
    uint lane = gl_LocalInvocationIndex;
    if (lane < VELK_DIRECT_COUNTS) s_direct_counts[lane] = 0u;
    if (lane < VELK_DIRECT_SPLIT_COUNTS) s_direct_split[lane] = 0u;
    barrier();
#endif
#ifdef VELK_DIRECT_GRADIENT
    velk_gradient_begin();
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
    // Whether what a light it traces brings can have changed since it last traced (VELK_DIRECT_MOVING).
    bool moving = false;
    // The penumbra's half width over the blocked lights, each weighed by what it brings unshadowed.
    float penumbra_sum = 0.0;
    float penumbra_weight = 0.0;
#ifdef VELK_DIRECT_GRADIENT
    DirectReplay previous;
    velk_gradient_replay(inside, block, blocks, width, height, previous);
    DirectRecord current = DirectRecord(false, vec3(0.0), vec3(0.0, 0.0, 1.0), 0u, 0u, 0.0);
#endif
    if (inside && pc.light_count != 0u) {
        uint h = velk_direct_block_hash(block, blocks.x);
        ivec2 coord = velk_direct_receiver(block, h, width, height);
        vec3 n3 = velk_gbuffer_normal(pc.normal_tex_id, coord);
        vec4 mat = texelFetch(velk_textures[nonuniformEXT(pc.material_tex_id)], coord, 0);
        uint lighting_mode = uint(mat.b * 255.0 + 0.5);
        // Sky, or a surface that takes no light, casts nothing.
        if (dot(n3, n3) >= 1e-6 && lighting_mode != 0u) {
            vec3 p = velk_gbuffer_pos(pc.worldpos_tex_id, coord, width, height);
            vec4 albedo = texelFetch(velk_textures[nonuniformEXT(pc.albedo_tex_id)], coord, 0);
            vec4 specular = texelFetch(velk_textures[nonuniformEXT(pc.specular_tex_id)], coord, 0);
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
            velk_light_slots_at(p, slots);
            float weights[VELK_LIGHT_SLOTS];
            float total = 0.0;
            vec3 unshadowed_diff = vec3(0.0);
            vec3 unshadowed_spec = vec3(0.0);
            for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                weights[k] = 0.0;
                if (slots[k] == VELK_LIGHT_NONE) continue;
                vec3 d = vec3(0.0), s = vec3(0.0), area_d = vec3(0.0), area_s = vec3(0.0);
                velk_surface_light(slots[k], 1.0, p, N, V, F0, F90, roughness, stand_in, transmission, d, s, area_d, area_s);
                unshadowed_diff += d + area_d;
                unshadowed_spec += s + area_s;
                weights[k] = dot(d + s + area_d + area_s, vec3(0.2126, 0.7152, 0.0722));
                total += weights[k];
            }
            if (total > 0.0) {
                receiver = 1u;
                float lift = velk_point_lift(p);
                // This block's sample count: it traces every other frame (velk_direct_block_active).
                uint sample_index = VELK_GLOBALS.present_counter >> 1u;
                uint place = block.y * blocks.x + block.x;
#ifndef VELK_DIRECT_MULTI_RAY
                // 1-ray RIS guided by world-space cell-light visibility feedback: picks 1 light per
                // active block (spatially & temporally decorrelated so direct_filter averages
                // overlapping lights without blotches), then traces exactly 1 shadow ray.
                vec3 world_p = p + VELK_GLOBALS.cam_pos.xyz;
                float sample_weights[VELK_LIGHT_SLOTS];
                float sample_total = 0.0;
                for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
                    float w = weights[k];
                    if (w > 0.0 && pc.vis_table != VELK_LIGHT_NONE) {
                        uint v = velk_light.data[pc.vis_table + velk_direct_vis_slot(world_p, N, slots[k])];
                        uint lit = v & 0xFFFFu;
                        uint tot = v >> 16u;
                        float prior = (tot >= 4u) ? clamp((float(lit) + 0.5) / (float(tot) + 1.0), 0.04, 1.0) : 1.0;
                        w *= prior;
                    }
                    sample_weights[k] = w;
                    sample_total += w;
                }
                float init_chance;
                uint init_slot = velk_direct_pick(sample_weights, sample_total, h, init_chance);
                uint r_light = slots[init_slot];
                float r_phat = weights[init_slot];
                float r_W = (init_chance > 0.0) ? min(1.0 / init_chance, 1e6) : 0.0;
                Light light = velk_light_at(pc.lights_base + r_light);
                float to_light;
                vec3 way = velk_light_sample_way(light, p, velk_direct_xi(block, place, r_light, sample_index), to_light);
                moving = (velk_direct_moved(light, r_light, p, way) & VELK_DIRECT_LIST_MOVES) != 0u;
#ifdef VELK_DIRECT_RAY_COUNTS
                uint split_rays = g_rays;
                uint split_steps = velk_ray_steps;
                uint split_nodes = velk_ray_top_nodes + velk_ray_partition_nodes + velk_ray_mesh_nodes;
#endif
#ifdef VELK_DIRECT_GRADIENT
                bool motion_before = velk_ray_met_motion;
                velk_ray_met_motion = false;
#endif
                bool hit = velk_points_blocked(p, nrm, lift, two_sided, way, to_light) > 0.0;
#ifdef VELK_DIRECT_GRADIENT
                bool met_motion = velk_ray_met_motion;
                velk_ray_met_motion = motion_before || met_motion;
#endif
#ifdef VELK_DIRECT_RAY_COUNTS
                if (g_rays != split_rays) {
                    uint at = hit ? 0u : 3u;
                    atomicAdd(s_direct_split[at], 1u);
                    atomicAdd(s_direct_split[at + 1u], velk_ray_steps - split_steps);
                    atomicAdd(s_direct_split[at + 2u],
                              velk_ray_top_nodes + velk_ray_partition_nodes + velk_ray_mesh_nodes - split_nodes);
                }
#endif
                by_ray = hit;
#ifdef VELK_DIRECT_GRADIENT
                velk_gradient_capture(block, place, sample_index, r_light, light, p, N, lift, stand_in, two_sided, hit, met_motion, current);
#endif
                float penumbra = hit ? velk_direct_penumbra(light.params.w, light.flags.x == 0u, p, velk_ray_blocker_t, to_light)
                                     : 0.0;
                if (!hit) {
                    vec3 facing = dot(nrm, nrm) > 0.0 && two_sided && dot(nrm, way) < 0.0 ? -nrm : nrm;
                    hit = velk_direct_contact(p, facing, way, to_light * 0.999, lift, kContactPixels);
                    by_contact = hit;
                }
                if (hit) {
                    penumbra_sum = r_phat * penumbra;
                    penumbra_weight = r_phat;
                    blocked = 1u;
                } else if (r_W > 0.0) {
                    vec3 d = vec3(0.0), s = vec3(0.0), area_d = vec3(0.0), area_s = vec3(0.0);
                    velk_surface_light(r_light, 1.0, p, N, V, F0, F90, roughness, stand_in, transmission, d, s, area_d, area_s);
                    diffuse_out = (d + area_d) * r_W;
                    specular_out = (s + area_s) * r_W;
                }
                if (pc.vis_table != VELK_LIGHT_NONE) {
                    uint vs = pc.vis_table + velk_direct_vis_slot(world_p, N, r_light);
                    uint cur = velk_light.data[vs];
                    if ((cur >> 16u) < 16u || (h & 3u) == 0u) {
                        uint prev = atomicAdd(velk_light.data[vs], hit ? 0x10000u : 0x10001u);
                        uint prev_tot = prev >> 16u;
                        if (prev_tot >= (moving ? 64u : 256u)) {
                            uint prev_lit = prev & 0xFFFFu;
                            velk_light.data[vs] = (prev_lit >> 1u) | ((prev_tot >> 1u) << 16u);
                        }
                    }
                }
#else
                // Legacy path (VELK_NO_DIRECT_RIS=1): trace up to kDirectTraced + 1 lights.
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
                for (uint c = 0u; c < count; ++c) {
                    uint i = slots[chosen[c]];
                    Light light = velk_light_at(pc.lights_base + i);
                    // A place on the light, a new one each time the block traces, for its penumbra;
                    // the ray and the march on screen both toward it.
                    float to_light;
                    vec3 way = velk_light_sample_way(light, p, velk_direct_xi(block, place, i, sample_index), to_light);
                    moving = moving || (velk_direct_moved(light, i, p, way) & VELK_DIRECT_LIST_MOVES) != 0u;
#ifdef VELK_DIRECT_RAY_COUNTS
                    uint split_rays = g_rays;
                    uint split_steps = velk_ray_steps;
                    uint split_nodes = velk_ray_top_nodes + velk_ray_partition_nodes + velk_ray_mesh_nodes;
#endif
#ifdef VELK_DIRECT_GRADIENT
                    bool motion_before = velk_ray_met_motion;
                    velk_ray_met_motion = false;
#endif
                    bool hit = velk_points_blocked(p, nrm, lift, two_sided, way, to_light) > 0.0;
#ifdef VELK_DIRECT_GRADIENT
                    bool met_motion = velk_ray_met_motion;
                    velk_ray_met_motion = motion_before || met_motion;
#endif
#ifdef VELK_DIRECT_RAY_COUNTS
                    // A ray through the scene, not a surface facing away: by whether it was blocked.
                    if (g_rays != split_rays) {
                        uint at = hit ? 0u : 3u;
                        atomicAdd(s_direct_split[at], 1u);
                        atomicAdd(s_direct_split[at + 1u], velk_ray_steps - split_steps);
                        atomicAdd(s_direct_split[at + 2u],
                                  velk_ray_top_nodes + velk_ray_partition_nodes + velk_ray_mesh_nodes - split_nodes);
                    }
#endif
                    by_ray = by_ray || hit;
#ifdef VELK_DIRECT_GRADIENT
                    if (c == 0u) {
                        velk_gradient_capture(block, place, sample_index, i, light, p, N, lift, stand_in, two_sided, hit, met_motion, current);
                    }
#endif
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
#endif
            }
            // Demodulate by unshadowed radiance so direct_filter smooths shadow visibility
            // rather than blurring per-pixel normal-map NdotL and GGX highlights.
            vec3 diff_ratio = vec3(0.0);
            if (any(greaterThan(unshadowed_diff, vec3(1e-6)))) {
                diff_ratio = mix(vec3(0.0), clamp(diffuse_out / max(unshadowed_diff, vec3(1e-6)), vec3(0.0), vec3(16.0)),
                                 greaterThan(unshadowed_diff, vec3(1e-6)));
            }
            vec3 spec_ratio = diff_ratio;
            if (dot(unshadowed_spec, vec3(0.2126, 0.7152, 0.0722)) > 1e-4) {
                spec_ratio = mix(diff_ratio, clamp(specular_out / max(unshadowed_spec, vec3(1e-6)), vec3(0.0), vec3(16.0)),
                                 greaterThan(unshadowed_spec, vec3(1e-6)));
            }
            diffuse_out = diff_ratio;
            specular_out = spec_ratio;

            // A lit surface is a sample: what its lights bring it, nothing when all were blocked or
            // no light reaches it. Only sky and unlit surfaces are not.
            // Its rays met instances a motion function moves (the replay's are not kept).
            moving = moving || velk_ray_met_motion;
            flags = velk_direct_block_flags(true, roughness, dot(F0, vec3(0.2126, 0.7152, 0.0722)))
                  | (by_ray ? VELK_DIRECT_BY_RAY : 0u) | (by_contact ? VELK_DIRECT_BY_CONTACT : 0u)
                  | (moving ? VELK_DIRECT_MOVING : 0u);
        }
    }
    if (inside) {
        uint word = pc.blocks_word + (block.y * blocks.x + block.x) * VELK_DIRECT_BLOCK_WORDS;
        velk_light.data[word] = velk_pack_rgb9e5(diffuse_out);
        velk_light.data[word + 1u] = velk_pack_rgb9e5(specular_out);
        velk_light.data[word + 2u] = flags;
        velk_light.data[word + 3u] = floatBitsToUint(penumbra_weight > 0.0 ? penumbra_sum / penumbra_weight : -1.0);
    }
#ifdef VELK_DIRECT_REUSE
    velk_reuse_trial(inside, block, blocks, width, height);
#endif
#ifdef VELK_DIRECT_GRADIENT
    velk_gradient_finish(inside, block, blocks, moving, previous, current);
#endif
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
        atomicAdd(velk_debug.data[pc.counts_word + 1u + lane], s_direct_counts[lane]);
    }
    if (lane < VELK_DIRECT_SPLIT_COUNTS && s_direct_split[lane] != 0u) {
        atomicAdd(velk_debug.data[pc.counts_word + VELK_DIRECT_SPLIT + lane], s_direct_split[lane]);
    }
#endif
}
