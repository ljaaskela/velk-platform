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
// The replays logged, all of them, of which the first VELK_DIRECT_D1_DETAILS have their details.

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


// Per-invocation values carried from replaying the previous sample to recording this frame.
struct DirectReplay {
    uint result;
    uint rays;
    uint blocked;
    uint word;
    // The record's light and result, and what its own replay found the time before.
    uint old_light;
    bool old_blocked;
    uint old_replay;
    // D1: the record's rebuilt result and motion, the replay's motion, and what the lists flag.
    bool rebuilt;
    bool old_motion;
    bool motion;
    uint flags;
    vec3 place;
    vec3 way;
    float to_light;
    float blocker;
    float lift;
    uint normal;
    uint stamp;
    uint walk[6];
};

struct DirectRecord {
    bool valid;
    vec3 place;
    vec3 normal;
    uint bits;
    uint light;
    float lift;
};

// All lanes participate, including lanes outside the view.
void velk_gradient_begin()
{
    uint gradient_lane = gl_LocalInvocationIndex;
    if (gradient_lane < VELK_GRADIENT_COUNTS) s_gradient_counts[gradient_lane] = 0u;
    if (gradient_lane < 8u) {
        s_tile_active[gradient_lane] = 0u;
        s_tile_changed[gradient_lane] = 0u;
        s_tile_flip[gradient_lane] = 0u;
    }
    barrier();
}

void velk_gradient_replay(bool inside, uvec2 block, uvec2 blocks, uint width, uint height, out DirectReplay previous)
{
    previous.result = VELK_DIRECT_REPLAY_MISSING;
    previous.rays = 0u;
    previous.blocked = 0u;
    previous.word = 0u;
    previous.old_light = VELK_LIGHT_NONE;
    previous.old_blocked = false;
    previous.old_replay = VELK_DIRECT_REPLAY_MISSING;
    previous.rebuilt = false;
    previous.old_motion = false;
    previous.motion = false;
    previous.flags = 0u;
    previous.place = vec3(0.0);
    previous.way = vec3(0.0);
    previous.to_light = 0.0;
    previous.blocker = 0.0;
    previous.lift = 0.0;
    previous.normal = 0u;
    previous.stamp = 0u;
    previous.walk = uint[6](0u, 0u, 0u, 0u, 0u, 0u);
    if (inside) {
        previous.word = velk_direct_records(pc.blocks_word, blocks, width, height) + (block.y * blocks.x + block.x) * VELK_DIRECT_RECORD_WORDS;
        uint bits = velk_light.data[previous.word + 3u];
        uint light_index = velk_light.data[previous.word + 4u] & 0xFFFFu;
        previous.old_light = light_index;
        previous.old_blocked = (bits & VELK_DIRECT_RECORD_BLOCKED) != 0u;
        previous.old_replay = (velk_light.data[previous.word + 4u] >> 16u) & 3u;
        uint stamp = velk_light.data[previous.word + 5u];
        if (stamp == VELK_GLOBALS.present_counter - 2u && (bits & VELK_DIRECT_RECORD_VALID) != 0u && light_index < pc.light_count) {
            GlobalData g = VELK_GLOBALS;
            vec3 rp = vec3(uintBitsToFloat(velk_light.data[previous.word]), uintBitsToFloat(velk_light.data[previous.word + 1u]),
                           uintBitsToFloat(velk_light.data[previous.word + 2u]));
#ifndef VELK_D1_CAMERA_PLACE
            rp -= g.cam_pos.xyz;
#endif
            vec3 rn = velk_direct_normal(bits);
            previous.result = VELK_DIRECT_REPLAY_RECEIVER;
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
                                                       uintBitsToFloat(velk_light.data[previous.word + 6u]),
                                                       (bits & VELK_DIRECT_RECORD_TWO_SIDED) != 0u, way, to_light) > 0.0;
                        previous.rays = g_rays - rays_before;
                        previous.motion = velk_ray_met_motion;
                        previous.blocker = velk_ray_blocker_t;
                        previous.walk[0] = velk_ray_hit_patches - patches_before;
                        previous.walk[1] = velk_ray_hit_quads - quads_before;
                        previous.walk[2] = velk_ray_hit_clusters - clusters_before;
                        previous.walk[3] = velk_ray_hit_meshes - meshes_before;
                        previous.walk[4] = velk_ray_dropped - dropped_before;
                        previous.walk[5] = velk_ray_steps - steps_before;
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
                        previous.rebuilt = (bits & VELK_DIRECT_RECORD_REBUILT) != 0u;
                        previous.old_motion = (bits & VELK_DIRECT_RECORD_MOTION) != 0u;
                        previous.place = rp;
                        previous.way = way;
                        previous.to_light = to_light;
                        previous.lift = uintBitsToFloat(velk_light.data[previous.word + 6u]);
                        previous.normal = bits;
                        previous.stamp = stamp;
                        // What this frame's list and last frame's flag for it.
                        vec3 o = rp + ((bits & VELK_DIRECT_RECORD_STAND_IN) != 0u ? way : rn) * previous.lift;
                        previous.flags = velk_direct_moved(light, light_index, o, way);
                        previous.blocked = hit ? 1u : 0u;
                        previous.result = hit == ((bits & VELK_DIRECT_RECORD_BLOCKED) != 0u) ? VELK_DIRECT_REPLAY_STABLE
                                                                                      : VELK_DIRECT_REPLAY_CHANGED;
                    }
                }
            }
        }
    }
}

// Capture the strongest light's production ray, then rebuild it with the record's precision.
void velk_gradient_capture(uvec2 block, uint place, uint sample_index, uint i, Light light, vec3 p, vec3 N,
                           float lift, float stand_in, bool two_sided, bool hit, bool met_motion, out DirectRecord current)
{
    current.valid = true;
#ifdef VELK_D1_CAMERA_PLACE
    // VELK_D1_CAMERA_PLACE=1 (debug, D1's check, a still camera only): the place
    // as the camera sees it, no world space round trip.
    current.place = p;
#else
    current.place = p + VELK_GLOBALS.cam_pos.xyz;
#endif
    current.normal = N;
    current.bits = (hit ? VELK_DIRECT_RECORD_BLOCKED : 0u) | (stand_in >= 0.0 ? VELK_DIRECT_RECORD_STAND_IN : 0u)
                | (two_sided ? VELK_DIRECT_RECORD_TWO_SIDED : 0u) | (met_motion ? VELK_DIRECT_RECORD_MOTION : 0u);
    current.light = i;
    current.lift = lift;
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
    vec3 rebuilt_p = current.place;
#else
    vec3 rebuilt_p = current.place - VELK_GLOBALS.cam_pos.xyz;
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
    current.bits |= rebuilt ? VELK_DIRECT_RECORD_REBUILT : 0u;
    velk_gradient_add(VELK_D1_REBUILT_DIFFERS, rebuilt != hit && velk_gradient_counted(block * VELK_DIRECT_BLOCK_PIXELS) ? 1u : 0u);
    velk_gradient_add(VELK_D1_MOTION, met_motion && velk_gradient_counted(block * VELK_DIRECT_BLOCK_PIXELS) ? 1u : 0u);
}

// Select one replay per tile, store the new records and flush this workgroup's counters.
void velk_gradient_finish(bool inside, uvec2 block, uvec2 blocks, bool moving, DirectReplay previous, DirectRecord current)
{
    // The block's tile within the workgroup's 16 by 8 blocks, and its rank among the tile's 8
    // active blocks: 2 a row of 4, 4 rows.
    uint tile_local = ((block.y % 8u) / VELK_DIRECT_TILE_BLOCKS) * 4u + (block.x % 16u) / VELK_DIRECT_TILE_BLOCKS;
    uint rank = (block.y % VELK_DIRECT_TILE_BLOCKS) * 2u + (block.x % VELK_DIRECT_TILE_BLOCKS) / 2u;
    if (inside) atomicOr(s_tile_active[tile_local], 1u << rank);
    if (inside && previous.result == VELK_DIRECT_REPLAY_CHANGED) atomicOr(s_tile_changed[tile_local], 1u);
    // The flip table: matched replays of the light this block's strongest is again.
    bool matched = previous.result == VELK_DIRECT_REPLAY_STABLE || previous.result == VELK_DIRECT_REPLAY_CHANGED;
    bool same_light = matched && current.valid && current.light == previous.old_light;
    bool flip = same_light && ((current.bits & VELK_DIRECT_RECORD_BLOCKED) != 0u) != previous.old_blocked;
    bool change = same_light && previous.result == VELK_DIRECT_REPLAY_CHANGED;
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

        velk_light.data[previous.word] = floatBitsToUint(current.place.x);
        velk_light.data[previous.word + 1u] = floatBitsToUint(current.place.y);
        velk_light.data[previous.word + 2u] = floatBitsToUint(current.place.z);
        velk_light.data[previous.word + 3u] = (velk_direct_surface(current.normal, 0u, false) & 0xFFFFFFu) | current.bits
                                     | (current.valid ? VELK_DIRECT_RECORD_VALID : 0u);
        velk_light.data[previous.word + 4u] = current.light | (previous.result << 16u) | (picked ? VELK_DIRECT_RECORD_PICKED : 0u);
        velk_light.data[previous.word + 5u] = VELK_GLOBALS.present_counter;
        velk_light.data[previous.word + 6u] = floatBitsToUint(current.lift);

        if (velk_gradient_counted(block * VELK_DIRECT_BLOCK_PIXELS)) {
            velk_gradient_add(VELK_GRADIENT_READ, 1u);
            velk_gradient_add(VELK_GRADIENT_KIND + previous.result, 1u);
            velk_gradient_add(VELK_GRADIENT_RAYS, previous.rays);
            velk_gradient_add(VELK_GRADIENT_BLOCKED, previous.blocked);
            velk_gradient_add(VELK_GRADIENT_RECORDED, current.valid ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_OTHER_LIGHT, matched && !same_light ? 1u : 0u);
            if (same_light) {
                velk_gradient_add(flip ? (change ? VELK_GRADIENT_FLIP_CHANGED : VELK_GRADIENT_FLIP_STABLE)
                                       : (change ? VELK_GRADIENT_AGREE_CHANGED : VELK_GRADIENT_AGREE_STABLE), 1u);
            }
            bool arrival = change && previous.old_replay != VELK_DIRECT_REPLAY_CHANGED;
            velk_gradient_add(VELK_GRADIENT_ARRIVALS, arrival ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_ARRIVALS_UNFLIPPED, arrival && !flip ? 1u : 0u);
            if (matched) {
                bool now_blocked = previous.blocked != 0u;
                bool unlike_old = now_blocked != previous.old_blocked;
                bool unlike_rebuilt = now_blocked != previous.rebuilt;
                velk_gradient_add(VELK_D1_PAIRS + (unlike_old ? 2u : 0u) + (unlike_rebuilt ? 1u : 0u), 1u);
                bool motion = previous.motion || previous.old_motion;
                uint flags = previous.flags | (motion ? VELK_D1_FLAG_MOTION : 0u);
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
                if (unlike_rebuilt) velk_gradient_add(base + 8u, !previous.rebuilt ? 1u : 0u);
                velk_gradient_add(base + 9u, moving ? 1u : 0u);
                // Details of each replay unlike the original or the rebuilt ray, the first
                // VELK_DIRECT_D1_DETAILS of the frame; all of them counted.
                if (unlike_old || unlike_rebuilt) {
                    uint nth = atomicAdd(velk_debug.data[pc.trial_word + VELK_DIRECT_D1_LOGGED], 1u);
                    if (nth < VELK_DIRECT_D1_DETAILS) {
                        uint at = pc.trial_word + VELK_DIRECT_D1_DETAIL + nth * VELK_DIRECT_D1_DETAIL_WORDS;
                        bool own_same = current.valid && current.light == previous.old_light;
                        bool own_blocked = (current.bits & VELK_DIRECT_RECORD_BLOCKED) != 0u;
                        velk_debug.data[at] = block.x | (block.y << 16u);
                        velk_debug.data[at + 1u] = (previous.old_light & 0xFFFFu) | (previous.old_blocked ? 0x10000u : 0u) | (previous.rebuilt ? 0x20000u : 0u)
                                                 | (now_blocked ? 0x40000u : 0u) | (own_blocked ? 0x80000u : 0u)
                                                 | (own_same ? 0x100000u : 0u) | (previous.motion ? 0x200000u : 0u)
                                                 | (previous.old_motion ? 0x400000u : 0u) | (flags << 24u);
                        velk_debug.data[at + 2u] = previous.stamp;
                        vec3 world = previous.place + VELK_GLOBALS.cam_pos.xyz;
                        velk_debug.data[at + 3u] = floatBitsToUint(world.x);
                        velk_debug.data[at + 4u] = floatBitsToUint(world.y);
                        velk_debug.data[at + 5u] = floatBitsToUint(world.z);
                        velk_debug.data[at + 6u] = floatBitsToUint(previous.lift);
                        velk_debug.data[at + 7u] = previous.normal;
                        velk_debug.data[at + 8u] = floatBitsToUint(previous.way.x);
                        velk_debug.data[at + 9u] = floatBitsToUint(previous.way.y);
                        velk_debug.data[at + 10u] = floatBitsToUint(previous.way.z);
                        velk_debug.data[at + 11u] = floatBitsToUint(previous.blocker);
                        velk_debug.data[at + 12u] = floatBitsToUint(previous.to_light);
                        for (uint k = 0u; k < 6u; ++k) velk_debug.data[at + 13u + k] = previous.walk[k];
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
            velk_gradient_add(VELK_GRADIENT_PICK_CHANGED, previous.result == VELK_DIRECT_REPLAY_CHANGED ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_PICK_MISSED, changed && previous.result == VELK_DIRECT_REPLAY_STABLE ? 1u : 0u);
            bool none = previous.result == VELK_DIRECT_REPLAY_MISSING || previous.result == VELK_DIRECT_REPLAY_RECEIVER;
            velk_gradient_add(VELK_GRADIENT_PICK_NONE, none ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_PICK_NONE_CHANGED, none && changed ? 1u : 0u);
            uint flips = s_tile_flip[tile_local];
            velk_gradient_add(VELK_GRADIENT_FLIP_TILES, (flips & 1u) != 0u ? 1u : 0u);
            velk_gradient_add(VELK_GRADIENT_FLIP_TILES_CAUGHT, (flips & 2u) != 0u ? 1u : 0u);
        }
    }
    barrier();
    uint gradient_lane = gl_LocalInvocationIndex;
    if (gradient_lane < VELK_GRADIENT_COUNTS && gradient_lane != 0u && s_gradient_counts[gradient_lane] != 0u) {
        atomicAdd(velk_debug.data[pc.trial_word + gradient_lane], s_gradient_counts[gradient_lane]);
    }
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
#define VELK_REUSE_SCALE 1024.0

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
        float estimates[VELK_DIRECT_REUSE_ESTIMATORS];
        estimates[0] = early[0];
        estimates[1] = (early[0] + early[1]) / 2.0;
        estimates[2] = (early[0] + early[1] + early[2]) / 3.0;
        estimates[3] = (early[0] + early[1] + early[2] + early[3]) / 4.0;
        estimates[4] = pair;
        estimates[5] = quad;
        for (uint e = 0u; e < VELK_DIRECT_REUSE_ESTIMATORS; ++e) {
            float err = estimates[e] - truth;
            uint at = VELK_REUSE_SUMS + (e * 3u + cls) * 3u;
            velk_reuse_add_signed(at, err);
            velk_reuse_add_signed(at + 1u, err * err);
            velk_reuse_add(at + 2u, estimates[e] < 0.0 ? 1u : 0u);
            uint bin = min(uint(abs(err) * 128.0), 128u);
            velk_reuse_add(VELK_REUSE_HISTOGRAM + (e * 3u + cls) * VELK_DIRECT_REUSE_BINS + bin, 1u);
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
