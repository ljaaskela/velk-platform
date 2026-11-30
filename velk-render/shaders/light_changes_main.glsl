#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_LIGHT_MAP_FACE_GLSL
#velk_include VELK_LIGHT_MAP_READ_GLSL
#define VELK_CHANGES_MAX 128u
// kLightChangeSmall.
#define VELK_CHANGE_SMALL 0x40000000u

// Three floats at word `at` of the light arena (the change list), and of the culling arena.
vec3 velk_change_vec3(uint at)
{
    return vec3(uintBitsToFloat(velk_light.data[at]), uintBitsToFloat(velk_light.data[at + 1u]),
                uintBitsToFloat(velk_light.data[at + 2u]));
}

vec3 velk_change_culling_vec3(uint at)
{
    return vec3(uintBitsToFloat(velk_culling.data[at]), uintBitsToFloat(velk_culling.data[at + 1u]),
                uintBitsToFloat(velk_culling.data[at + 2u]));
}

// Whether the way from a sphere at `center` of `radius` to `light` passes through the box from
// `lo` to `hi`, all relative to the camera: a ray toward a light without a place, else the
// segment to it.
bool velk_change_in_way(vec3 center, float radius, Light light, vec3 lo, vec3 hi)
{
    lo -= vec3(radius);
    hi += vec3(radius);
    vec3 dir;
    float t_max;
    if (light.flags.x == 0u) {
        dir = -light.direction.xyz;
        t_max = 1e30;
    } else {
        vec3 to = light.position.xyz - center;
        t_max = length(to);
        dir = to / max(t_max, 1e-6);
    }
    vec3 inv = 1.0 / (abs(dir) + vec3(1e-12)) * sign(dir + vec3(1e-30));
    vec3 t0 = (lo - center) * inv;
    vec3 t1 = (hi - center) * inv;
    vec3 near = min(t0, t1);
    vec3 far = max(t0, t1);
    float enter = max(max(near.x, near.y), near.z);
    float leave = min(min(far.x, far.y), far.z);
    return leave >= max(enter, 0.0) && enter <= t_max;
}

// A change's light (VELK_CHANGE_LIGHT) without its VELK_CHANGE_SMALL, VELK_LIGHT_NONE for a box.
uint velk_change_light(uint word)
{
    return word == VELK_LIGHT_NONE ? word : word & ~VELK_CHANGE_SMALL;
}

// The slots of `slots` whose light a change this frame could alter at a sphere at `center`
// (relative to the camera) of `radius`, a bit each: a change of that light, or a box in the way
// to it. `hard` those of them a change other than a small move of their light alters
// (VELK_CHANGE_SMALL): where those are all of a record's lights, its light is traced again from
// none. A moving light whose shadow map stands in for its points alters nothing: its points wait
// until it stops.
uint velk_change_slots(uint changes, vec3 center, float radius, uint slots[VELK_LIGHT_SLOTS], out uint hard)
{
    vec3 cam = VELK_GLOBALS.cam_pos.xyz;
    uint lit = 0u;
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        if (slots[s] != VELK_LIGHT_NONE) lit |= 1u << s;
    }
    uint altered = 0u;
    hard = 0u;
    uint count = min(velk_light.data[changes + VELK_CHANGE_LIST_COUNT], VELK_CHANGES_MAX);
    for (uint k = 0u; k < count && hard != lit; ++k) {
        uint w = changes + VELK_CHANGE_LIST_CHANGES + k * VELK_CHANGE_WORDS;
        uint word = velk_light.data[w + VELK_CHANGE_LIGHT];
        uint light = velk_change_light(word);
        if (light != VELK_LIGHT_NONE) {
            uint map = velk_light_map_of(light);
            if (map != VELK_LIGHT_NONE && (map & VELK_LIGHT_MAP_STATE_MASK) == VELK_LIGHT_MAP_MOVING
                && velk_light_map_holds(light, map, center, radius)) {
                continue;
            }
        }
        bool small = light != VELK_LIGHT_NONE && (word & VELK_CHANGE_SMALL) != 0u;
        vec3 lo = velk_change_vec3(w + VELK_CHANGE_MIN) - cam;
        vec3 hi = velk_change_vec3(w + VELK_CHANGE_MAX) - cam;
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
            if (slots[s] == VELK_LIGHT_NONE || (hard & (1u << s)) != 0u) continue;
            bool hit = light != VELK_LIGHT_NONE
                         ? slots[s] == light
                         : velk_change_in_way(center, radius, velk_light_at(pc.lights_base + slots[s]), lo, hi);
            if (!hit) continue;
            altered |= 1u << s;
            if (!small) hard |= 1u << s;
        }
    }
    return altered;
}

// Whether a change this frame could alter the light of a sphere at `center` (relative to the
// camera) of `radius`, which uses the lights `slots`.
bool velk_change_alters(uint changes, vec3 center, float radius, uint slots[VELK_LIGHT_SLOTS])
{
    uint hard;
    return velk_change_slots(changes, center, radius, slots, hard) != 0u;
}

// The slots of `slots` with a light, a bit each.
uint velk_change_lit(uint slots[VELK_LIGHT_SLOTS])
{
    uint lit = 0u;
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        if (slots[s] != VELK_LIGHT_NONE) lit |= 1u << s;
    }
    return lit;
}

// Blocker codes `codes` with the slots of `bits` made due (VELK_LIGHT_BLOCKER_DUE): what the
// point has of them stays until their next ray replaces it.
uint velk_change_stale(uint codes, uint bits)
{
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        if ((bits & (1u << s)) != 0u) codes &= ~(15u << (4u * s));
    }
    return codes;
}

// Puts each light a change this frame names that could now reach a sphere at `center` of `radius`
// and is not among `slots` (a record's PAGE_SLOTS) into them: a free slot, else in place of the
// last of them when it goes before it, in velk_light_slots_at's order (velk_light_slot_rank). One among them
// that now brings nothing (gone dark, or out of reach) leaves its slot free, so that its points
// cast it no more rays. True when a slot changed.
bool velk_change_enters(uint changes, vec3 center, float radius, inout uint slots[VELK_LIGHT_SLOTS])
{
    uint count = min(velk_light.data[changes + VELK_CHANGE_LIST_COUNT], VELK_CHANGES_MAX);
    // None chosen: not traced yet, or every light that could reach it was dark when its trace
    // chose. A change that now reaches it has them chosen here, as its trace chooses them, so that
    // a light coming on enters a record that had none.
    if (slots[0] == VELK_LIGHT_NONE) {
        bool reaches = false;
        for (uint k = 0u; k < count && !reaches; ++k) {
            uint light = velk_change_light(velk_light.data[changes + VELK_CHANGE_LIST_CHANGES + k * VELK_CHANGE_WORDS + VELK_CHANGE_LIGHT]);
            reaches = light != VELK_LIGHT_NONE && velk_light_strength_sphere(velk_light_at(pc.lights_base + light), center, radius) > 0.0;
        }
        if (!reaches) return false;
        velk_light_slots_at(center, radius, slots);
        return slots[0] != VELK_LIGHT_NONE;
    }
    bool entered = false;
    for (uint k = 0u; k < count; ++k) {
        uint light = velk_change_light(velk_light.data[changes + VELK_CHANGE_LIST_CHANGES + k * VELK_CHANGE_WORDS + VELK_CHANGE_LIGHT]);
        if (light == VELK_LIGHT_NONE) continue;
        uint tier;
        float value;
        bool reaches = velk_light_slot_rank(light, center, radius, tier, value);
        bool kept = false;
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
            if (slots[s] != light) continue;
            kept = true;
            if (!reaches) {
                slots[s] = VELK_LIGHT_NONE;
                entered = true;
            }
        }
        if (kept || !reaches) continue;
        // In a free slot, else in place of the last of them in velk_light_slots_at's order, when
        // it goes before that one in the same order.
        uint last = VELK_LIGHT_SLOTS;
        uint last_tier = 0u;
        float last_value = 0.0;
        for (uint s = 0u; s < VELK_LIGHT_SLOTS && last == VELK_LIGHT_SLOTS; ++s) {
            if (slots[s] == VELK_LIGHT_NONE) last = s;
        }
        if (last == VELK_LIGHT_SLOTS) {
            for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
                uint st;
                float sv;
                velk_light_slot_rank(slots[s], center, radius, st, sv);
                if (last == VELK_LIGHT_SLOTS || velk_light_slot_before(last_tier, last_value, slots[last], st, sv, slots[s])) {
                    last = s;
                    last_tier = st;
                    last_value = sv;
                }
            }
            if (!velk_light_slot_before(tier, value, light, last_tier, last_value, slots[last])) continue;
        }
        slots[last] = light;
        entered = true;
    }
    // The lights it keeps first, so that a free first slot still means none chosen yet.
    if (entered) {
        uint kept = 0u;
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
            uint light = slots[s];
            slots[s] = VELK_LIGHT_NONE;
            if (light != VELK_LIGHT_NONE) slots[kept++] = light;
        }
    }
    return entered;
}


// A one value at `word` traced again on its next listing.
void velk_change_one(uint word)
{
    uint value = velk_light.data[word];
    if (value >= VELK_LIGHT_ONE_VALUE && value < VELK_LIGHT_PENDING) atomicAnd(velk_light.data[word], ~VELK_LIGHT_ONE_TRACED);
}

// A coarse light (VELK_PAGE_COARSE) traced again on its next listing, from nothing: no pixel
// reads it until it is traced, and light left in it would read as seeded (velk_light_seeded).
void velk_change_coarse(uint word)
{
    uint value = velk_light.data[word];
    if (value >= VELK_LIGHT_ONE_VALUE && value < VELK_LIGHT_PENDING) {
        atomicAnd(velk_light.data[word], ~(VELK_LIGHT_ONE_TRACED | VELK_LIGHT_ONE_SHADE_BITS));
    }
}

// The pieces pass (pc.mode 1), after the records': a thread a page of the pool. A piece of a
// record a change altered this frame is stale only where the change is in its own way: its
// triangle's part, placed by the record's instance, in a sphere a little wider than its points
// reach, tested as the record was.
void velk_change_pieces(uint pool, uint changes, uint page)
{
    if (page >= velk_light.data[pool + VELK_POOL_PAGES] || !velk_light_is_piece(pool, page)) return;
    uint at = velk_light_page(pool, page);
    uint owner = velk_light.data[at + VELK_PIECE_OWNER];
    if ((owner & 0xFFFFFFu) >= velk_light.data[pool + VELK_POOL_PAGES]) return;
    uint first = velk_light_page(pool, owner & 0xFFFFFFu);
    GlobalData g = VELK_GLOBALS;
    uint now = g.present_counter & 0x0FFFFFFFu;
    if (velk_light.data[first + VELK_PAGE_TOUCHED] != now) return;
    uint instance = velk_light.data[first + VELK_PAGE_INSTANCE];
    uint slot = owner >> 24u;
    if (instance == VELK_LIGHT_NONE || slot >= velk_light_pieced(first)) return;
    ElementInstance inst = velk_instances.data[instance];
    uint cluster = velk_light.data[first + VELK_PAGE_CLUSTER];
    uint place = velk_light.data[at + VELK_PIECE_PLACE];
    uint n = velk_piece_level(place);
    uint triangle = slot;
    if (triangle >= velk_culling.data[cluster + VELK_LOD_CLUSTER_TRIANGLES]) return;
    uint vertex_word = velk_culling.data[cluster + VELK_LOD_CLUSTER_VERTEX];
    uint first_index = velk_light.data[first + VELK_PAGE_INDEX] + velk_culling.data[cluster + VELK_LOD_CLUSTER_INDEX];
    vec3 v[3];
    for (uint k = 0u; k < 3u; ++k) {
        uint vw = vertex_word + velk_mesh_words.data[first_index + triangle * 3u + k] * VELK_VERTEX3D_WORDS;
        vec3 local = vec3(uintBitsToFloat(velk_mesh_words.data[vw]), uintBitsToFloat(velk_mesh_words.data[vw + 1u]),
                          uintBitsToFloat(velk_mesh_words.data[vw + 2u]));
        v[k] = velk_rel_position(inst.world_matrix, inst.offset.xyz + local * inst.size.xyz, g);
    }
    vec3 b0 = velk_piece_weights(place, uvec2(0u, 0u));
    vec3 b1 = velk_piece_weights(place, uvec2(n, 0u));
    vec3 b2 = velk_piece_weights(place, uvec2(0u, n));
    vec3 p0 = b0.x * v[0] + b0.y * v[1] + b0.z * v[2];
    vec3 p1 = b1.x * v[0] + b1.y * v[1] + b1.z * v[2];
    vec3 p2 = b2.x * v[0] + b2.y * v[1] + b2.z * v[2];
    vec3 center = (p0 + p1 + p2) / 3.0;
    float radius = max(max(length(p0 - center), length(p1 - center)), length(p2 - center)) * (1.0 + 0.5 / float(n));
    uint slots[VELK_LIGHT_SLOTS];
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) slots[s] = velk_light.data[first + VELK_PAGE_SLOTS + s];
    uint hard;
    uint altered = velk_change_slots(changes, center, radius, slots, hard);
    if (altered == 0u) return;
    // All its lights, not all by small moves, or all its record's: its points stale, traced from
    // none again. Else those lights due at its points (velk_change_stale), which keep the rest.
    if ((altered == velk_change_lit(slots) && hard != 0u) || velk_light.data[first + VELK_PAGE_CHANGED] == now) {
        velk_light.data[velk_piece_changed_word(pool, page)] = now;
        return;
    }
    for (uint q = 0u; q < VELK_PIECE_POINTS; ++q) {
        uint bw = velk_light_page_blocker(pool, page, 2u * q);
        velk_light.data[bw] = velk_change_stale(velk_light.data[bw], altered);
    }
}

void main()
{
    uint pool = pc.spare3;
    uint changes = pc.spare4;
    if (pc.mode == 1u) {
        velk_change_pieces(pool, changes, gl_WorkGroupID.x * 64u + gl_LocalInvocationIndex);
        return;
    }
    uint cut_entry = pc.spare1 + VELK_RAY_TOP_HEADER_WORDS + pc.spare2 * VELK_RAY_TOP_CUT_WORDS;
    uint cut = velk_culling.data[cut_entry + VELK_RAY_TOP_CUT_CUT];
    uint instances_base = velk_culling.data[cut_entry + VELK_RAY_TOP_CUT_INSTANCES_BASE];
    uint items_word = velk_culling.data[cut_entry + VELK_RAY_TOP_CUT_ITEMS];
    // A record of the pool a thread, a page a group (64 records): the prelude's groups are 8 by
    // 8. Only those a partition holds.
    uint record;
    uint state;
    uint at;
    if (!velk_cut_live_record(cut, gl_WorkGroupID.x * 64u + gl_LocalInvocationIndex, record, state, at)) return;
    uint entry = velk_culling.data[record + VELK_RECORD_ENTRY];
    uint cluster = velk_culling.data[record + VELK_RECORD_CLUSTER];
    uint slot = velk_culling.data[record + VELK_RECORD_SLOT];
    bool all = velk_light.data[changes + VELK_CHANGE_LIST_ALL] != 0u;
    GlobalData g = VELK_GLOBALS;
    if (!velk_light_tables(g)) return;
    vec3 cam = g.cam_pos.xyz;
    uint slots[VELK_LIGHT_SLOTS];

    // A quad: its light is on the node above it as wide as the light spacing, wherever the
    // camera is, so its node and all above it.
    if (entry == VELK_CUT_QUAD) {
        vec3 center = velk_change_culling_vec3(cluster + VELK_QUAD_NODE_CENTER) - cam;
        float radius = max(uintBitsToFloat(velk_culling.data[cluster + VELK_QUAD_NODE_RADIUS]), 0.0);
        velk_light_slots_at(center, radius, slots);
        if (!all && !velk_change_alters(changes, center, radius, slots)) return;
        uint tree = slot;
        uint i = (cluster - tree) / VELK_QUAD_NODE_WORDS;
        for (uint step = 0u; step < 32u; ++step) {
            velk_change_one(velk_node_light(g, tree, tree + i * VELK_QUAD_NODE_WORDS) + VELK_NODE_LIGHT_VALUE);
            if (i == 0u) break;
            i = (i - 1u) / 2u;
        }
        return;
    }
    uint light_word = velk_record_light(g, record) + VELK_RECORD_LIGHT_VALUE;
    uint value = velk_light.data[light_word];
    // A patch for rays (its slot a tree's word, not an instance's) or one whose batch words did
    // not carry over: no instance or cluster of its own to look at.
    if (entry == VELK_CUT_RAY_QUAD || entry == VELK_CUT_STALE) return;

    // Light of its own: points on pages, or a one value.
    bool own_points = false;
    uint first = 0u;
    if (value < VELK_LIGHT_ONE_VALUE) {
        if (value >= velk_light.data[pool + VELK_POOL_PAGES]) return;
        first = velk_light_page(pool, value);
        own_points = true;
    } else if (value >= VELK_LIGHT_PENDING) {
        return;
    }

    // Where it is: its cluster's own sphere, or a whole mesh's, or an item's instance box.
    uint instance = instances_base + slot;
    if (items_word != VELK_LIGHT_NONE) instance = velk_culling.data[items_word + slot * VELK_PLAIN_ITEM_WORDS];
    if (instance == VELK_LIGHT_NONE) return;
    ElementInstance inst = velk_instances.data[instance];
    mat3 to_world = mat3(inst.world_matrix);
    float scale = max(max(length(to_world[0] * inst.size.x), length(to_world[1] * inst.size.y)), length(to_world[2] * inst.size.z));
    vec3 local;
    float radius;
    if (entry == VELK_LIGHT_NONE && cluster == VELK_LIGHT_NONE) {
        local = vec3(0.5);
        radius = 0.5 * length(to_world * inst.size.xyz);
    } else {
        uint sphere = entry != VELK_LIGHT_NONE
                        ? velk_culling.data[(entry & ~VELK_CUT_FOR_RAYS) + VELK_CLUSTER_ENTRY_TABLE] + cluster * VELK_LOD_CLUSTER_WORDS + VELK_LOD_CLUSTER_OWN_SPHERE
                        : cluster;
        local = velk_change_culling_vec3(sphere);
        radius = uintBitsToFloat(velk_culling.data[sphere + 3u]) * scale;
    }
    vec3 center = velk_rel_position(inst.world_matrix, inst.offset.xyz + local * inst.size.xyz, VELK_GLOBALS);

    if (own_points) {
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) slots[s] = velk_light.data[first + VELK_PAGE_SLOTS + s];
    } else {
        velk_light_slots_at(center, radius, slots);
    }
    // Own points keep the lights chosen at their first trace: a light that moved into reach
    // takes a slot, and all its points are traced again. One values choose theirs as they are read.
    bool entered = own_points && !all && velk_change_enters(changes, center, radius, slots);
    if (entered) {
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) velk_light.data[first + VELK_PAGE_SLOTS + s] = slots[s];
        // For the log, as the trace's choice counts: the lights it could have.
        uint could[VELK_LIGHT_SLOTS];
        velk_light_slots_at(center, radius, could);
        atomicAdd(velk_light.data[pool + VELK_POOL_SUM_SLOT_CHOICES], 1u);
        if (g_slots_left_out >= 0.1 * g_slots_strongest && g_slots_left_out > 0.0) {
            atomicAdd(velk_light.data[pool + VELK_POOL_SUM_LEFT_OUT_TENTH], 1u);
        }
        if (g_slots_left_out >= 0.25 * g_slots_strongest && g_slots_left_out > 0.0) {
            atomicAdd(velk_light.data[pool + VELK_POOL_SUM_LEFT_OUT_QUARTER], 1u);
        }
    }
    uint hard = 0u;
    uint altered = all || entered ? velk_change_lit(slots) : velk_change_slots(changes, center, radius, slots, hard);
    if (!all && !entered && altered == 0u) return;
    atomicAdd(velk_light.data[pool + VELK_POOL_SUM_CHANGED], 1u);
    uint lit = velk_change_lit(slots);
    if (own_points && !all && !entered && (altered != lit || hard == 0u)) {
        // Some of its lights, or all only by small moves: those due at its vertices' points
        // (velk_change_stale), which keep what they have until their rays; its pieces likewise as
        // far as the change is in their way (the pieces pass, pc.mode 1). Its coarse light stays:
        // its points are trusted, and a coarse light's rays every frame a light moves would take
        // the budget from them.
        uint now = VELK_GLOBALS.present_counter & 0x0FFFFFFFu;
        velk_light.data[first + VELK_PAGE_INSTANCE] = instance;
        velk_light.data[first + VELK_PAGE_TOUCHED] = now;
        uint points = velk_light_own_points(first);
        for (uint p = 0u; p < points; ++p) {
            uint bw = velk_light_blocker_word(pool, first, p);
            velk_light.data[bw] = velk_change_stale(velk_light.data[bw], altered);
        }
        return;
    }
    if (own_points) {
        // Its coarse light traced again at once, and its points and its pieces' stale
        // (velk_light_point_traces): pixels read the light under them, its coarse pieces' points
        // traced again this frame as pixels read them, the rest from none as the budget allows.
        // When everything changed, their lights chosen again too: what changed may be one of them.
        // A light that came into reach is new to every point too. Else its vertices' points are
        // stale, and its pieces' as far as the change is in their way (the pieces pass, pc.mode 1,
        // which finds its instance here).
        velk_change_coarse(first + VELK_PAGE_COARSE);
        uint now = VELK_GLOBALS.present_counter & 0x0FFFFFFFu;
        if (all || entered) velk_light.data[first + VELK_PAGE_RESET] = now;
        if (all) {
            for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) velk_light.data[first + VELK_PAGE_SLOTS + s] = VELK_LIGHT_NONE;
        } else if (!entered) {
            velk_light.data[first + VELK_PAGE_INSTANCE] = instance;
            velk_light.data[first + VELK_PAGE_CHANGED] = now;
            velk_light.data[first + VELK_PAGE_TOUCHED] = now;
        }
    } else {
        velk_change_one(light_word);
    }
}
