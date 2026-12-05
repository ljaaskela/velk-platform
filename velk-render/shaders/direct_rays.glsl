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
#define VELK_DIRECT_COUNTS 8u
// After the filter's counts, from word VELK_DIRECT_SPLIT of the slot: the rays through the scene
// that were blocked, their walk steps and their nodes visited (top, partition and mesh), then the
// same for those that got through.
#define VELK_DIRECT_SPLIT 32u
#define VELK_DIRECT_SPLIT_COUNTS 6u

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
    uint count = min(velk_light.data[list + VELK_CHANGE_LIST_COUNT], 128u);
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

#ifdef VELK_DIRECT_GRADIENT
// The gradient counts, words of a frame's slot (word 0 the frame, which the CPU writes).
#define VELK_GRADIENT_READ 1u            // records read: blocks inside the rectangle
#define VELK_GRADIENT_KIND 2u            // then one each by what the replay found (VELK_DIRECT_REPLAY_*)
#define VELK_GRADIENT_TILES 6u           // tiles inside the rectangle
#define VELK_GRADIENT_TILES_CHANGED 7u   // of those, with any block's replay changed
#define VELK_GRADIENT_PICK_CHANGED 8u    // whose pick's replay changed
#define VELK_GRADIENT_PICK_MISSED 9u     // changed, but the pick's replay matched and was stable
#define VELK_GRADIENT_PICK_NONE 10u      // whose pick had no pair or a changed receiver
#define VELK_GRADIENT_PICK_NONE_CHANGED 11u // of those, changed
#define VELK_GRADIENT_RAYS 12u           // replay rays
#define VELK_GRADIENT_BLOCKED 13u        // of those, blocked
#define VELK_GRADIENT_RECORDED 14u       // valid records written
// Whether replaying only where the new sample's result differs from the record's (a flip) would
// find the changes: of the matched replays, those whose strongest light is now another or none;
// then for the same light, by (new != old, replay != old): agree and stable, agree and changed
// (a change no flip shows), flip and stable, flip and changed.
#define VELK_GRADIENT_OTHER_LIGHT 16u
#define VELK_GRADIENT_AGREE_STABLE 17u
#define VELK_GRADIENT_AGREE_CHANGED 18u
#define VELK_GRADIENT_FLIP_STABLE 19u
#define VELK_GRADIENT_FLIP_CHANGED 20u
// Changes whose block's replay before was not changed (first arrivals), and of them, those no
// flip shows.
#define VELK_GRADIENT_ARRIVALS 21u
#define VELK_GRADIENT_ARRIVALS_UNFLIPPED 22u
// Tiles with a same-light change, and of them, those where a flip shows one.
#define VELK_GRADIENT_FLIP_TILES 23u
#define VELK_GRADIENT_FLIP_TILES_CAUGHT 24u
// The words counted in shared memory first, D1's included.
#define VELK_GRADIENT_COUNTS 64u
// The still-view diagnostic (D1, design-notes/direct_gradient_trial.md), after the counts:
// records whose ray traced again right away gave another result, and whose ray met motion.
#define VELK_D1_REBUILT_DIFFERS 32u
#define VELK_D1_MOTION 33u
// Matched replays by (replay unlike the original, replay unlike the rebuilt ray): 34 + 2a + b.
#define VELK_D1_PAIRS 34u
// Matched replays unlike the rebuilt ray (a change in the scene), then those like it: by what of
// the two frames' change lists flags their ray (VELK_D1_FLAG_*), each a count, then flagged by
// any with the ray, by any with the cone, the lists not known, and for the changed, open before.
#define VELK_D1_CHANGED 40u
#define VELK_D1_STABLE 50u
// And at +9, those whose block is moving (VELK_DIRECT_MOVING).
#define VELK_D1_FLAG_SEGMENT VELK_DIRECT_LIST_SEGMENT
#define VELK_D1_FLAG_CONE VELK_DIRECT_LIST_CONE
#define VELK_D1_FLAG_LIGHT VELK_DIRECT_LIST_LIGHT
#define VELK_D1_FLAG_ALL VELK_DIRECT_LIST_ALL
#define VELK_D1_FLAG_MOTION 16u
#define VELK_D1_FLAG_UNKNOWN VELK_DIRECT_LIST_UNKNOWN
// The replays logged, all of them, of which the first VELK_D1_DETAILS have their details.
#define VELK_D1_LOGGED 65u
#define VELK_D1_DETAIL 96u
#define VELK_D1_DETAIL_WORDS 24u
#define VELK_D1_DETAILS 32u

shared uint s_gradient_counts[VELK_GRADIENT_COUNTS];
// A workgroup's 16 by 8 blocks are its 4 by 2 tiles: the active blocks in each, and whether any
// one's replay changed.
shared uint s_tile_active[8];
shared uint s_tile_changed[8];
// Bit 0: a same-light change in the tile; bit 1: one a flip shows.
shared uint s_tile_flip[8];

void velk_gradient_add(uint word, uint value)
{
    if (value != 0u) atomicAdd(s_gradient_counts[word], value);
}

// Whether pixel `at` is inside the counted rectangle.
bool velk_gradient_counted(uvec2 at)
{
    if (pc.trial_rect[0] == VELK_LIGHT_NONE) return true;
    uvec2 lo = uvec2(pc.trial_rect[0] & 0xFFFFu, pc.trial_rect[0] >> 16u);
    uvec2 hi = uvec2(pc.trial_rect[1] & 0xFFFFu, pc.trial_rect[1] >> 16u);
    return all(greaterThanEqual(at, lo)) && all(lessThan(at, hi));
}

#endif

#ifdef VELK_DIRECT_REUSE
// VELK_DIRECT_REUSE=1 (debug, design-notes/direct_occlusion_reuse_trial.md, T4b): at each traced
// block's receiver inside the rectangle pc.trial_rect (as the gradient's), toward the
// first directional light with a size, estimates of how much of it the receiver sees, against a
// reference of 256 rays, counted into the frame's slot at word pc.trial_word of the debug arena
// (VELK_REUSE_*). The image is not changed and the walk's counts are restored.
//   Early-out at 1 to 4 samples: the binary mean of the receiver's own R2 sample and up to 3 more.
//   Occlusion-point reuse (Jin et al. 2026, Eq. 24, biased): the nearest blockers of the own
//   samples of the receivers in its group, horizontal pairs (N=2) or 2 by 2 (N=4) of the
//   workgroup's active blocks, weighed by the density each receiver proposes them with.
#define VELK_REUSE_RECEIVERS 1u       // receivers evaluated
#define VELK_REUSE_EXCLUDED 2u        // lit surfaces in the rectangle left out: stand-ins, two sided
#define VELK_REUSE_FACING 3u          // own samples below the receiver's surface: no ray, blocked
#define VELK_REUSE_EARLY_ONLY 4u      // own samples the early-out walk blocks and the nearest hit does not
#define VELK_REUSE_CLOSEST_ONLY 5u    // and the other way round
#define VELK_REUSE_ONE_DIFFERS 6u     // N=1 reuse unlike the nearest hit's bit
#define VELK_REUSE_OWN_ZERO 7u        // own blockers the receiver's own density gives no weight
#define VELK_REUSE_GUARD 8u           // all of the group blocked: N=2, N=4
#define VELK_REUSE_SIZES 10u          // receivers by valid members of their group: N=2 0..2, then N=4 0..4
#define VELK_REUSE_STEPS 18u          // walk steps: own early-out, own nearest hit, the 3 more early-out
#define VELK_REUSE_CLASSES 22u        // receivers by the reference: lit, umbra, penumbra
// Per estimator (early-out 1 to 4, reuse N=2, N=4) and class: the error's sum, its square's sum
// (both times VELK_REUSE_SCALE, signed in two's complement) and the estimates below 0.
#define VELK_REUSE_SUMS 32u
// Per estimator (early-out 1, reuse N=2, N=4) the errors of horizontally neighbouring receivers,
// in one group then across two: the products' sum, each one's square's sum, the pairs.
#define VELK_REUSE_PAIRS 96u
// Per estimator and class, the error's size in 128 steps of 1/128 and one for 1 or more.
#define VELK_REUSE_HISTOGRAM 128u
#define VELK_REUSE_BINS 129u
#define VELK_REUSE_SCALE 1024.0
#define VELK_REUSE_ESTIMATORS 6u

shared vec3 s_reuse_origin[64];
shared vec3 s_reuse_facing[64];
shared vec3 s_reuse_blocker[64];
shared vec3 s_reuse_blocker_normal[64];
// 0 no sample, 1 open, 2 blocked with a blocker, 3 blocked by the receiver's own surface.
shared uint s_reuse_state[64];
shared float s_reuse_error[64 * 3];
shared uint s_reuse_judged[64];

void velk_reuse_add(uint word, uint value)
{
    if (value != 0u) atomicAdd(velk_debug.data[pc.trial_word + word], value);
}

void velk_reuse_add_signed(uint word, float value)
{
    velk_reuse_add(word, uint(int(round(value * VELK_REUSE_SCALE))));
}

bool velk_reuse_counted(uvec2 at)
{
    if (pc.trial_rect[0] == VELK_LIGHT_NONE) return true;
    uvec2 lo = uvec2(pc.trial_rect[0] & 0xFFFFu, pc.trial_rect[0] >> 16u);
    uvec2 hi = uvec2(pc.trial_rect[1] & 0xFFFFu, pc.trial_rect[1] >> 16u);
    return all(greaterThanEqual(at, lo)) && all(lessThan(at, hi));
}

// The density, in solid angle times the blocker's area, with which a receiver at `origin` (its
// surface facing `facing`) proposes the blocker point `z` (its normal `nz`, facing its own
// receiver): the sun's disc of directions sampled evenly by area at unit distance along `centre`,
// radius `radius`, so cos^3 of the angle to the centre divides; times the blocker's solid angle
// Jacobian. 0 outside the disc, below the receiver's surface or behind the blocker.
float velk_reuse_density(vec3 origin, vec3 facing, vec3 z, vec3 nz, vec3 centre, float radius)
{
    vec3 to = z - origin;
    float d2 = dot(to, to);
    if (d2 <= 1e-12) return 0.0;
    vec3 w = to * inversesqrt(d2);
    float c = dot(w, centre);
    if (c <= 0.0 || dot(w, facing) <= 0.0) return 0.0;
    vec3 q = w / c - centre;
    if (dot(q, q) > radius * radius) return 0.0;
    float cos_z = max(dot(nz, -w), 0.0);
    return cos_z / (3.14159265 * radius * radius * c * c * c * d2);
}

// What one receiver sees of the sun by its group's blockers (Eq. 24 without the first hit test),
// over the group's lanes `lanes` (count `n`), its own lane first; `guarded` when every valid
// sample was blocked, which gives 0.
float velk_reuse_estimate(uint lanes[4], uint n, vec3 centre, float radius, out uint valid, out bool guarded)
{
    uint own = lanes[0];
    valid = 0u;
    bool any_open = false;
    float shadow = 0.0;
    for (uint j = 0u; j < n; ++j) {
        uint lj = lanes[j];
        uint sj = s_reuse_state[lj];
        if (sj == 0u) continue;
        ++valid;
        if (sj == 1u) any_open = true;
        if (sj != 2u) continue;
        vec3 z = s_reuse_blocker[lj];
        vec3 nz = s_reuse_blocker_normal[lj];
        float sum = 0.0;
        for (uint k = 0u; k < n; ++k) {
            uint lk = lanes[k];
            if (s_reuse_state[lk] == 0u) continue;
            sum += velk_reuse_density(s_reuse_origin[lk], s_reuse_facing[lk], z, nz, centre, radius);
        }
        if (sum > 0.0) shadow += velk_reuse_density(s_reuse_origin[own], s_reuse_facing[own], z, nz, centre, radius) / sum;
    }
    guarded = !any_open;
    if (s_reuse_state[own] == 3u || guarded) return 0.0;
    return 1.0 - shadow;
}

// Whether the sun is seen from `origin` (surface facing `facing`) along `way`, by the visibility
// walk; adds its steps.
bool velk_reuse_open(vec3 origin, vec3 facing, vec3 way, inout uint steps)
{
    if (dot(facing, way) <= 0.0) return false;
    Ray ray;
    ray.origin = origin;
    ray.dir = way;
    uint before = velk_ray_steps;
    bool open = trace_visibility(ray, 1e30) > 0.5;
    steps += velk_ray_steps - before;
    return open;
}

// Every lane calls it: it has barriers.
void velk_reuse_trial(bool inside, uvec2 block, uvec2 blocks, uint width, uint height)
{
    uint saved_rays = g_rays;
    uint saved_steps = velk_ray_steps;
    uint saved_top = velk_ray_top_nodes;
    uint saved_partition = velk_ray_partition_nodes;
    uint saved_mesh = velk_ray_mesh_nodes;
    uint li = gl_LocalInvocationID.y * 8u + gl_LocalInvocationID.x;

    uint sun = VELK_LIGHT_NONE;
    for (uint i = 0u; i < pc.light_count && sun == VELK_LIGHT_NONE; ++i) {
        Light l = velk_light_at(pc.lights_base + i);
        if (l.flags.x == 0u && l.params.w > 0.0) sun = i;
    }
    uint state = 0u;
    vec3 origin = vec3(0.0);
    vec3 facing = vec3(0.0);
    vec3 z = vec3(0.0);
    vec3 nz = vec3(0.0);
    vec3 centre = vec3(0.0, 1.0, 0.0);
    float radius = 0.0;
    float early[4];
    for (uint m = 0u; m < 4u; ++m) early[m] = 0.0;
    float truth = 0.0;
    bool judged = false;
    bool closest_blocked = false;
    if (sun != VELK_LIGHT_NONE) {
        Light light = velk_light_at(pc.lights_base + sun);
        float far;
        centre = velk_light_centre_way(light, vec3(0.0), far);
        radius = tan(min(light.params.w, 0.5));
    }
    if (inside && sun != VELK_LIGHT_NONE) {
        Light light = velk_light_at(pc.lights_base + sun);
        uint h = velk_direct_block_hash(block, blocks.x);
        ivec2 coord = velk_direct_receiver(block, h, width, height);
        vec3 n3 = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], coord, 0).xyz;
        vec4 mat = texelFetch(velk_textures[nonuniformEXT(pc.material_tex_id)], coord, 0);
        uint lighting_mode = uint(mat.b * 255.0 + 0.5);
        if (velk_reuse_counted(uvec2(coord)) && dot(n3, n3) >= 1e-6 && lighting_mode != 0u) {
            float transmission = texelFetch(velk_textures[nonuniformEXT(pc.emissive_tex_id)], coord, 0).a;
            if (velk_stand_in_unpack(mat.a) >= 0.0 || transmission > 0.0) {
                velk_reuse_add(VELK_REUSE_EXCLUDED, 1u);
            } else {
                judged = true;
                vec3 p = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], coord, 0).xyz;
                facing = normalize(n3);
                origin = p + facing * velk_point_lift(p);
                uint place = block.y * blocks.x + block.x;
                uint n = VELK_GLOBALS.present_counter >> 1u;
                float far;
                uint steps_early = 0u;
                uint steps_closest = 0u;
                uint steps_more = 0u;
                // The own sample, the one the shipped pass traces toward the sun without FAST.
                vec3 way = velk_light_sample_way(light, p, velk_light_xi(place, sun, n), far);
                if (dot(facing, way) <= 0.0) {
                    state = 3u;
                    velk_reuse_add(VELK_REUSE_FACING, 1u);
                } else {
                    bool open = velk_reuse_open(origin, facing, way, steps_early);
                    early[0] = open ? 1.0 : 0.0;
                    Ray ray;
                    ray.origin = origin;
                    ray.dir = way;
                    RayHit hit;
                    uint before = velk_ray_steps;
                    closest_blocked = trace_closest_hit(ray, 1e30, hit);
                    steps_closest = velk_ray_steps - before;
                    velk_reuse_add(VELK_REUSE_EARLY_ONLY, !open && !closest_blocked ? 1u : 0u);
                    velk_reuse_add(VELK_REUSE_CLOSEST_ONLY, open && closest_blocked ? 1u : 0u);
                    state = 1u;
                    if (closest_blocked) {
                        state = 2u;
                        z = origin + way * hit.t;
                        nz = normalize(hit.plane);
                        if (dot(nz, origin - z) < 0.0) nz = -nz;
                    }
                }
                // Up to 3 more samples, R2 shifted by other hashes.
                for (uint m = 1u; m < 4u; ++m) {
                    vec3 more = velk_light_sample_way(light, p, velk_light_xi(place ^ (0x9e3779b9u * m), sun, n), far);
                    early[m] = velk_reuse_open(origin, facing, more, steps_more) ? 1.0 : 0.0;
                }
                // The reference: 256 rays, a 16 by 16 grid of the disc, each jittered by its own hash.
                uint seed = velk_direct_hash(place ^ velk_direct_hash(VELK_GLOBALS.present_counter ^ 0x52454652u));
                uint seen = 0u;
                uint ignored = 0u;
                for (uint k = 0u; k < 256u; ++k) {
                    uint a = velk_direct_hash(seed + 2u * k);
                    uint b = velk_direct_hash(a ^ 0x6a09e667u);
                    vec2 jitter = vec2(float(a >> 8u), float(b >> 8u)) * (1.0 / 16777216.0);
                    vec2 xi = (vec2(float(k % 16u), float(k / 16u)) + jitter) / 16.0;
                    vec3 rway = velk_light_sample_way(light, p, xi, far);
                    if (velk_reuse_open(origin, facing, rway, ignored)) ++seen;
                }
                truth = float(seen) / 256.0;
                velk_reuse_add(VELK_REUSE_RECEIVERS, 1u);
                velk_reuse_add(VELK_REUSE_STEPS, steps_early);
                velk_reuse_add(VELK_REUSE_STEPS + 1u, steps_closest);
                velk_reuse_add(VELK_REUSE_STEPS + 2u, steps_more);
            }
        }
    }
    s_reuse_state[li] = state;
    s_reuse_origin[li] = origin;
    s_reuse_facing[li] = facing;
    s_reuse_blocker[li] = z;
    s_reuse_blocker_normal[li] = nz;
    barrier();

    float err_early1 = 0.0;
    float err_pair = 0.0;
    float err_quad = 0.0;
    if (judged) {
        uint lanes[4];
        lanes[0] = li;
        lanes[1] = li ^ 1u;
        lanes[2] = li ^ 8u;
        lanes[3] = li ^ 9u;
        uint valid;
        bool guarded;
        // N=1 gives the nearest hit's bit back.
        float one = velk_reuse_estimate(lanes, 1u, centre, radius, valid, guarded);
        float bit = state == 1u ? 1.0 : 0.0;
        velk_reuse_add(VELK_REUSE_ONE_DIFFERS, abs(one - bit) > 1e-4 ? 1u : 0u);
        if (state == 2u) {
            velk_reuse_add(VELK_REUSE_OWN_ZERO, velk_reuse_density(origin, facing, z, nz, centre, radius) <= 0.0 ? 1u : 0u);
        }
        float pair = velk_reuse_estimate(lanes, 2u, centre, radius, valid, guarded);
        velk_reuse_add(VELK_REUSE_SIZES + valid, 1u);
        velk_reuse_add(VELK_REUSE_GUARD, guarded ? 1u : 0u);
        float quad = velk_reuse_estimate(lanes, 4u, centre, radius, valid, guarded);
        velk_reuse_add(VELK_REUSE_SIZES + 3u + valid, 1u);
        velk_reuse_add(VELK_REUSE_GUARD + 1u, guarded ? 1u : 0u);

        uint cls = truth > 0.95 ? 0u : (truth < 0.05 ? 1u : 2u);
        velk_reuse_add(VELK_REUSE_CLASSES + cls, 1u);
        float estimates[VELK_REUSE_ESTIMATORS];
        estimates[0] = early[0];
        estimates[1] = (early[0] + early[1]) / 2.0;
        estimates[2] = (early[0] + early[1] + early[2]) / 3.0;
        estimates[3] = (early[0] + early[1] + early[2] + early[3]) / 4.0;
        estimates[4] = pair;
        estimates[5] = quad;
        for (uint e = 0u; e < VELK_REUSE_ESTIMATORS; ++e) {
            float err = estimates[e] - truth;
            uint at = VELK_REUSE_SUMS + (e * 3u + cls) * 3u;
            velk_reuse_add_signed(at, err);
            velk_reuse_add_signed(at + 1u, err * err);
            velk_reuse_add(at + 2u, estimates[e] < 0.0 ? 1u : 0u);
            uint bin = min(uint(abs(err) * 128.0), 128u);
            velk_reuse_add(VELK_REUSE_HISTOGRAM + (e * 3u + cls) * VELK_REUSE_BINS + bin, 1u);
        }
        err_early1 = estimates[0] - truth;
        err_pair = pair - truth;
        err_quad = quad - truth;
    }
    s_reuse_error[li * 3u] = err_early1;
    s_reuse_error[li * 3u + 1u] = err_pair;
    s_reuse_error[li * 3u + 2u] = err_quad;
    s_reuse_judged[li] = judged ? 1u : 0u;
    barrier();
    // A receiver and the one to its right: one group where its lane is even, two where odd.
    uint lx = gl_LocalInvocationID.x;
    if (judged && lx < 7u && s_reuse_judged[li + 1u] != 0u) {
        uint across = lx & 1u;
        for (uint a = 0u; a < 3u; ++a) {
            float ea = s_reuse_error[li * 3u + a];
            float eb = s_reuse_error[(li + 1u) * 3u + a];
            uint at = VELK_REUSE_PAIRS + (a * 2u + across) * 4u;
            velk_reuse_add_signed(at, ea * eb);
            velk_reuse_add_signed(at + 1u, ea * ea);
            velk_reuse_add_signed(at + 2u, eb * eb);
            velk_reuse_add(at + 3u, 1u);
        }
    }

    g_rays = saved_rays;
    velk_ray_steps = saved_steps;
    velk_ray_top_nodes = saved_top;
    velk_ray_partition_nodes = saved_partition;
    velk_ray_mesh_nodes = saved_mesh;
}
#endif

void main()
{
#ifdef VELK_DIRECT_RAY_COUNTS
    uint lane = gl_LocalInvocationIndex;
    if (lane < VELK_DIRECT_COUNTS) s_direct_counts[lane] = 0u;
    if (lane < VELK_DIRECT_SPLIT_COUNTS) s_direct_split[lane] = 0u;
    barrier();
#endif
#ifdef VELK_DIRECT_GRADIENT
    uint gradient_lane = gl_LocalInvocationIndex;
    if (gradient_lane < VELK_GRADIENT_COUNTS) s_gradient_counts[gradient_lane] = 0u;
    if (gradient_lane < 8u) {
        s_tile_active[gradient_lane] = 0u;
        s_tile_changed[gradient_lane] = 0u;
        s_tile_flip[gradient_lane] = 0u;
    }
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
    // Whether what a light it traces brings can have changed since it last traced (VELK_DIRECT_MOVING).
    bool moving = false;
    // The penumbra's half width over the blocked lights, each weighed by what it brings unshadowed.
    float penumbra_sum = 0.0;
    float penumbra_weight = 0.0;
#ifdef VELK_DIRECT_GRADIENT
    // Replay the block's record of the last time it traced: the same ray from the same place
    // toward the same place on the same light. The walk's counts and blocker are its own.
    uint replay = VELK_DIRECT_REPLAY_MISSING;
    uint replay_rays = 0u;
    uint replay_blocked = 0u;
    uint record = 0u;
    // The record's light and result, and what its own replay found the time before.
    uint old_light = VELK_LIGHT_NONE;
    bool old_blocked = false;
    uint old_replay = VELK_DIRECT_REPLAY_MISSING;
    // D1: the record's rebuilt result and motion, the replay's motion, and what the lists flag.
    bool d1_rebuilt = false;
    bool d1_old_motion = false;
    bool d1_motion = false;
    uint d1_flags = 0u;
    vec3 d1_place = vec3(0.0);
    vec3 d1_way = vec3(0.0);
    float d1_to = 0.0;
    float d1_blocker = 0.0;
    float d1_lift = 0.0;
    uint d1_normal = 0u;
    uint d1_stamp = 0u;
    uint d1_walk[6] = uint[6](0u, 0u, 0u, 0u, 0u, 0u);
    if (inside) {
        record = velk_direct_records(pc.blocks_word, blocks, width, height) + (block.y * blocks.x + block.x) * VELK_DIRECT_RECORD_WORDS;
        uint bits = velk_light.data[record + 3u];
        uint light_index = velk_light.data[record + 4u] & 0xFFFFu;
        old_light = light_index;
        old_blocked = (bits & VELK_DIRECT_RECORD_BLOCKED) != 0u;
        old_replay = (velk_light.data[record + 4u] >> 16u) & 3u;
        uint stamp = velk_light.data[record + 5u];
        if (stamp == VELK_GLOBALS.present_counter - 2u && (bits & VELK_DIRECT_RECORD_VALID) != 0u && light_index < pc.light_count) {
            GlobalData g = VELK_GLOBALS;
            vec3 rp = vec3(uintBitsToFloat(velk_light.data[record]), uintBitsToFloat(velk_light.data[record + 1u]),
                           uintBitsToFloat(velk_light.data[record + 2u]));
#ifndef VELK_D1_CAMERA_PLACE
            rp -= g.cam_pos.xyz;
#endif
            vec3 rn = velk_direct_normal(bits);
            replay = VELK_DIRECT_REPLAY_RECEIVER;
            // The same surface there now, by the filter's history test.
            vec4 clip = g.view_projection * vec4(rp, 1.0);
            if (clip.w > 1e-5) {
                vec2 at = (clip.xy / clip.w * 0.5 + 0.5) * vec2(float(width), float(height));
                if (all(greaterThanEqual(at, vec2(0.0))) && at.x < float(width) && at.y < float(height)) {
                    ivec2 q = ivec2(at);
                    vec3 nq = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], q, 0).xyz;
                    float dq = length(texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], q, 0).xyz);
                    float dr = length(rp);
                    if (dot(nq, nq) >= 1e-6 && abs(dq - dr) < 0.05 * dr && dot(normalize(nq), rn) > 0.9) {
                        Light light = velk_light_at(pc.lights_base + light_index);
                        float to_light;
                        vec3 way = velk_light_sample_way(light, rp, velk_direct_xi(block, block.y * blocks.x + block.x, light_index, stamp >> 1u),
                                                         to_light);
                        uint rays_before = g_rays;
                        uint steps_before = velk_ray_steps;
                        uint top_before = velk_ray_top_nodes;
                        uint partition_before = velk_ray_partition_nodes;
                        uint mesh_before = velk_ray_mesh_nodes;
                        uint patches_before = velk_ray_hit_patches;
                        uint quads_before = velk_ray_hit_quads;
                        uint clusters_before = velk_ray_hit_clusters;
                        uint meshes_before = velk_ray_hit_meshes;
                        uint dropped_before = velk_ray_dropped;
                        bool motion_before = velk_ray_met_motion;
                        velk_ray_met_motion = false;
                        bool hit = velk_points_blocked(rp, (bits & VELK_DIRECT_RECORD_STAND_IN) != 0u ? vec3(0.0) : rn,
                                                       uintBitsToFloat(velk_light.data[record + 6u]),
                                                       (bits & VELK_DIRECT_RECORD_TWO_SIDED) != 0u, way, to_light) > 0.0;
                        replay_rays = g_rays - rays_before;
                        d1_motion = velk_ray_met_motion;
                        d1_blocker = velk_ray_blocker_t;
                        d1_walk[0] = velk_ray_hit_patches - patches_before;
                        d1_walk[1] = velk_ray_hit_quads - quads_before;
                        d1_walk[2] = velk_ray_hit_clusters - clusters_before;
                        d1_walk[3] = velk_ray_hit_meshes - meshes_before;
                        d1_walk[4] = velk_ray_dropped - dropped_before;
                        d1_walk[5] = velk_ray_steps - steps_before;
                        g_rays = rays_before;
                        velk_ray_steps = steps_before;
                        velk_ray_top_nodes = top_before;
                        velk_ray_partition_nodes = partition_before;
                        velk_ray_mesh_nodes = mesh_before;
                        velk_ray_hit_patches = patches_before;
                        velk_ray_hit_quads = quads_before;
                        velk_ray_hit_clusters = clusters_before;
                        velk_ray_hit_meshes = meshes_before;
                        velk_ray_dropped = dropped_before;
                        velk_ray_met_motion = motion_before;
                        velk_ray_blocker_t = 0.0;
                        d1_rebuilt = (bits & VELK_DIRECT_RECORD_REBUILT) != 0u;
                        d1_old_motion = (bits & VELK_DIRECT_RECORD_MOTION) != 0u;
                        d1_place = rp;
                        d1_way = way;
                        d1_to = to_light;
                        d1_lift = uintBitsToFloat(velk_light.data[record + 6u]);
                        d1_normal = bits;
                        d1_stamp = stamp;
                        // What this frame's list and last frame's flag for it.
                        vec3 o = rp + ((bits & VELK_DIRECT_RECORD_STAND_IN) != 0u ? way : rn) * d1_lift;
                        d1_flags = velk_direct_moved(light, light_index, o, way);
                        replay_blocked = hit ? 1u : 0u;
                        replay = hit == ((bits & VELK_DIRECT_RECORD_BLOCKED) != 0u) ? VELK_DIRECT_REPLAY_STABLE
                                                                                      : VELK_DIRECT_REPLAY_CHANGED;
                    }
                }
            }
        }
    }
    // This time's record: the strongest light's ray through the scene, before the march on screen.
    bool record_valid = false;
    vec3 record_p = vec3(0.0);
    vec3 record_n = vec3(0.0, 0.0, 1.0);
    uint record_bits = 0u;
    uint record_light = 0u;
    float record_lift = 0.0;
#endif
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
                        record_valid = true;
#ifdef VELK_D1_CAMERA_PLACE
                        // VELK_D1_CAMERA_PLACE=1 (debug, D1's check, a still camera only): the place
                        // as the camera sees it, no world space round trip.
                        record_p = p;
#else
                        record_p = p + VELK_GLOBALS.cam_pos.xyz;
#endif
                        record_n = N;
                        record_bits = (hit ? VELK_DIRECT_RECORD_BLOCKED : 0u) | (stand_in >= 0.0 ? VELK_DIRECT_RECORD_STAND_IN : 0u)
                                    | (two_sided ? VELK_DIRECT_RECORD_TWO_SIDED : 0u) | (met_motion ? VELK_DIRECT_RECORD_MOTION : 0u);
                        record_light = i;
                        record_lift = lift;
                        // The same ray traced again now, rebuilt from the record as the replay
                        // will: its place through world space, its normal as stored. The walk's
                        // counts, blocker and motion are the ray's above, kept.
                        uint saved_rays = g_rays;
                        uint saved_steps = velk_ray_steps;
                        uint saved_top = velk_ray_top_nodes;
                        uint saved_partition = velk_ray_partition_nodes;
                        uint saved_mesh = velk_ray_mesh_nodes;
                        uint saved_patches = velk_ray_hit_patches;
                        uint saved_quads = velk_ray_hit_quads;
                        uint saved_clusters = velk_ray_hit_clusters;
                        uint saved_meshes = velk_ray_hit_meshes;
                        uint saved_dropped = velk_ray_dropped;
                        float saved_blocker = velk_ray_blocker_t;
                        bool saved_motion = velk_ray_met_motion;
#ifdef VELK_D1_CAMERA_PLACE
                        vec3 rebuilt_p = record_p;
#else
                        vec3 rebuilt_p = record_p - VELK_GLOBALS.cam_pos.xyz;
#endif
                        vec3 rebuilt_n = velk_direct_normal(velk_direct_surface(N, 0u, false) & 0xFFFFFFu);
                        float rebuilt_to;
                        vec3 rebuilt_way = velk_light_sample_way(light, rebuilt_p, velk_direct_xi(block, place, i, sample_index), rebuilt_to);
                        bool rebuilt = velk_points_blocked(rebuilt_p, stand_in >= 0.0 ? vec3(0.0) : rebuilt_n, lift, two_sided,
                                                           rebuilt_way, rebuilt_to) > 0.0;
                        g_rays = saved_rays;
                        velk_ray_steps = saved_steps;
                        velk_ray_top_nodes = saved_top;
                        velk_ray_partition_nodes = saved_partition;
                        velk_ray_mesh_nodes = saved_mesh;
                        velk_ray_hit_patches = saved_patches;
                        velk_ray_hit_quads = saved_quads;
                        velk_ray_hit_clusters = saved_clusters;
                        velk_ray_hit_meshes = saved_meshes;
                        velk_ray_dropped = saved_dropped;
                        velk_ray_blocker_t = saved_blocker;
                        velk_ray_met_motion = saved_motion;
                        record_bits |= rebuilt ? VELK_DIRECT_RECORD_REBUILT : 0u;
                        velk_gradient_add(VELK_D1_REBUILT_DIFFERS, rebuilt != hit && velk_gradient_counted(block * VELK_DIRECT_BLOCK_PIXELS) ? 1u : 0u);
                        velk_gradient_add(VELK_D1_MOTION, met_motion && velk_gradient_counted(block * VELK_DIRECT_BLOCK_PIXELS) ? 1u : 0u);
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
            }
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
    // The block's tile within the workgroup's 16 by 8 blocks, and its rank among the tile's 8
    // active blocks: 2 a row of 4, 4 rows.
    uint tile_local = ((block.y % 8u) / VELK_DIRECT_TILE_BLOCKS) * 4u + (block.x % 16u) / VELK_DIRECT_TILE_BLOCKS;
    uint rank = (block.y % VELK_DIRECT_TILE_BLOCKS) * 2u + (block.x % VELK_DIRECT_TILE_BLOCKS) / 2u;
    if (inside) atomicOr(s_tile_active[tile_local], 1u << rank);
    if (inside && replay == VELK_DIRECT_REPLAY_CHANGED) atomicOr(s_tile_changed[tile_local], 1u);
    // The flip table: matched replays of the light this block's strongest is again.
    bool matched = replay == VELK_DIRECT_REPLAY_STABLE || replay == VELK_DIRECT_REPLAY_CHANGED;
    bool same_light = matched && record_valid && record_light == old_light;
    bool flip = same_light && ((record_bits & VELK_DIRECT_RECORD_BLOCKED) != 0u) != old_blocked;
    bool change = same_light && replay == VELK_DIRECT_REPLAY_CHANGED;
    if (change) atomicOr(s_tile_flip[tile_local], flip ? 3u : 1u);
    barrier();
    bool picked = false;
    if (inside) {
        // The tile's pick: one of its active blocks inside the image, by a hash of the tile and the frame.
        uint tracing = s_tile_active[tile_local];
        uint tile = (block.y / VELK_DIRECT_TILE_BLOCKS) * ((blocks.x + VELK_DIRECT_TILE_BLOCKS - 1u) / VELK_DIRECT_TILE_BLOCKS)
                  + block.x / VELK_DIRECT_TILE_BLOCKS;
        uint nth = velk_direct_hash(tile ^ velk_direct_hash(VELK_GLOBALS.present_counter ^ 0x5049434bu)) % uint(bitCount(tracing));
        for (uint k = 0u; k < nth; ++k) tracing &= tracing - 1u;
        picked = findLSB(tracing) == int(rank);

        velk_light.data[record] = floatBitsToUint(record_p.x);
        velk_light.data[record + 1u] = floatBitsToUint(record_p.y);
        velk_light.data[record + 2u] = floatBitsToUint(record_p.z);
        velk_light.data[record + 3u] = (velk_direct_surface(record_n, 0u, false) & 0xFFFFFFu) | record_bits
                                     | (record_valid ? VELK_DIRECT_RECORD_VALID : 0u);
        velk_light.data[record + 4u] = record_light | (replay << 16u) | (picked ? VELK_DIRECT_RECORD_PICKED : 0u);
        velk_light.data[record + 5u] = VELK_GLOBALS.present_counter;
        velk_light.data[record + 6u] = floatBitsToUint(record_lift);

        if (velk_gradient_counted(block * VELK_DIRECT_BLOCK_PIXELS)) {
            velk_gradient_add(VELK_GRADIENT_READ, 1u);
            velk_gradient_add(VELK_GRADIENT_KIND + replay, 1u);
            velk_gradient_add(VELK_GRADIENT_RAYS, replay_rays);
            velk_gradient_add(VELK_GRADIENT_BLOCKED, replay_blocked);
            velk_gradient_add(VELK_GRADIENT_RECORDED, record_valid ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_OTHER_LIGHT, matched && !same_light ? 1u : 0u);
            if (same_light) {
                velk_gradient_add(flip ? (change ? VELK_GRADIENT_FLIP_CHANGED : VELK_GRADIENT_FLIP_STABLE)
                                       : (change ? VELK_GRADIENT_AGREE_CHANGED : VELK_GRADIENT_AGREE_STABLE), 1u);
            }
            bool arrival = change && old_replay != VELK_DIRECT_REPLAY_CHANGED;
            velk_gradient_add(VELK_GRADIENT_ARRIVALS, arrival ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_ARRIVALS_UNFLIPPED, arrival && !flip ? 1u : 0u);
            if (matched) {
                bool now_blocked = replay_blocked != 0u;
                bool unlike_old = now_blocked != old_blocked;
                bool unlike_rebuilt = now_blocked != d1_rebuilt;
                velk_gradient_add(VELK_D1_PAIRS + (unlike_old ? 2u : 0u) + (unlike_rebuilt ? 1u : 0u), 1u);
                bool motion = d1_motion || d1_old_motion;
                uint flags = d1_flags | (motion ? VELK_D1_FLAG_MOTION : 0u);
                uint base = unlike_rebuilt ? VELK_D1_CHANGED : VELK_D1_STABLE;
                velk_gradient_add(base, (flags & VELK_D1_FLAG_SEGMENT) != 0u ? 1u : 0u);
                velk_gradient_add(base + 1u, (flags & VELK_D1_FLAG_CONE) != 0u ? 1u : 0u);
                velk_gradient_add(base + 2u, (flags & VELK_D1_FLAG_LIGHT) != 0u ? 1u : 0u);
                velk_gradient_add(base + 3u, (flags & VELK_D1_FLAG_ALL) != 0u ? 1u : 0u);
                velk_gradient_add(base + 4u, motion ? 1u : 0u);
                uint others = VELK_D1_FLAG_LIGHT | VELK_D1_FLAG_ALL | VELK_D1_FLAG_MOTION;
                velk_gradient_add(base + 5u, (flags & (others | VELK_D1_FLAG_SEGMENT)) != 0u ? 1u : 0u);
                velk_gradient_add(base + 6u, (flags & (others | VELK_D1_FLAG_CONE)) != 0u ? 1u : 0u);
                velk_gradient_add(base + 7u, (flags & VELK_D1_FLAG_UNKNOWN) != 0u ? 1u : 0u);
                if (unlike_rebuilt) velk_gradient_add(base + 8u, !d1_rebuilt ? 1u : 0u);
                velk_gradient_add(base + 9u, moving ? 1u : 0u);
                // Details of each replay unlike the original or the rebuilt ray, the first
                // VELK_D1_DETAILS of the frame; all of them counted.
                if (unlike_old || unlike_rebuilt) {
                    uint nth = atomicAdd(velk_debug.data[pc.trial_word + VELK_D1_LOGGED], 1u);
                    if (nth < VELK_D1_DETAILS) {
                        uint at = pc.trial_word + VELK_D1_DETAIL + nth * VELK_D1_DETAIL_WORDS;
                        bool own_same = record_valid && record_light == old_light;
                        bool own_blocked = (record_bits & VELK_DIRECT_RECORD_BLOCKED) != 0u;
                        velk_debug.data[at] = block.x | (block.y << 16u);
                        velk_debug.data[at + 1u] = (old_light & 0xFFFFu) | (old_blocked ? 0x10000u : 0u) | (d1_rebuilt ? 0x20000u : 0u)
                                                 | (now_blocked ? 0x40000u : 0u) | (own_blocked ? 0x80000u : 0u)
                                                 | (own_same ? 0x100000u : 0u) | (d1_motion ? 0x200000u : 0u)
                                                 | (d1_old_motion ? 0x400000u : 0u) | (flags << 24u);
                        velk_debug.data[at + 2u] = d1_stamp;
                        vec3 world = d1_place + VELK_GLOBALS.cam_pos.xyz;
                        velk_debug.data[at + 3u] = floatBitsToUint(world.x);
                        velk_debug.data[at + 4u] = floatBitsToUint(world.y);
                        velk_debug.data[at + 5u] = floatBitsToUint(world.z);
                        velk_debug.data[at + 6u] = floatBitsToUint(d1_lift);
                        velk_debug.data[at + 7u] = d1_normal;
                        velk_debug.data[at + 8u] = floatBitsToUint(d1_way.x);
                        velk_debug.data[at + 9u] = floatBitsToUint(d1_way.y);
                        velk_debug.data[at + 10u] = floatBitsToUint(d1_way.z);
                        velk_debug.data[at + 11u] = floatBitsToUint(d1_blocker);
                        velk_debug.data[at + 12u] = floatBitsToUint(d1_to);
                        for (uint k = 0u; k < 6u; ++k) velk_debug.data[at + 13u + k] = d1_walk[k];
                        velk_debug.data[at + 19u] = VELK_GLOBALS.present_counter;
                    }
                }
            }
        }
        // The pick counts its tile, by the tile's middle pixel.
        uvec2 middle = (block / VELK_DIRECT_TILE_BLOCKS * VELK_DIRECT_TILE_BLOCKS + VELK_DIRECT_TILE_BLOCKS / 2u) * VELK_DIRECT_BLOCK_PIXELS;
        if (picked && velk_gradient_counted(middle)) {
            bool changed = s_tile_changed[tile_local] != 0u;
            velk_gradient_add(VELK_GRADIENT_TILES, 1u);
            velk_gradient_add(VELK_GRADIENT_TILES_CHANGED, changed ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_PICK_CHANGED, replay == VELK_DIRECT_REPLAY_CHANGED ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_PICK_MISSED, changed && replay == VELK_DIRECT_REPLAY_STABLE ? 1u : 0u);
            bool none = replay == VELK_DIRECT_REPLAY_MISSING || replay == VELK_DIRECT_REPLAY_RECEIVER;
            velk_gradient_add(VELK_GRADIENT_PICK_NONE, none ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_PICK_NONE_CHANGED, none && changed ? 1u : 0u);
            uint flips = s_tile_flip[tile_local];
            velk_gradient_add(VELK_GRADIENT_FLIP_TILES, (flips & 1u) != 0u ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_FLIP_TILES_CAUGHT, (flips & 2u) != 0u ? 1u : 0u);
        }
    }
    barrier();
    if (gradient_lane < VELK_GRADIENT_COUNTS && gradient_lane != 0u && s_gradient_counts[gradient_lane] != 0u) {
        atomicAdd(velk_debug.data[pc.trial_word + gradient_lane], s_gradient_counts[gradient_lane]);
    }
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
