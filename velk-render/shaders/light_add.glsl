#if defined(VELK_LIGHT_CODES) || defined(VELK_LIGHT_BLOCKERS)
// What the points a pixel read say of its record's lights, set by velk_light_add_points in the
// shaders that define VELK_LIGHT_CODES (the lighting while VELK_LIGHT_READ is set) or
// VELK_LIGHT_BLOCKERS (the shadow pack): the record's first page, VELK_LIGHT_NONE where the pixel
// read no pieces' points; a bit a slot whose light one of the points has not traced yet, or a
// change made stale; and 4 bits a slot, how far away what kept its light from the points that
// found it blocked is (velk_light_blocker_code, the nearest of theirs), VELK_LIGHT_BLOCKER_CLEAR
// where none did.
uint g_light_codes_first = 0xFFFFFFFFu;
uint g_light_pending_slots = 0u;
uint g_light_slot_codes = 0xFFFFFFFFu;
// And a bit a slot whose light the points cannot place an edge of at the pixel: pending, or
// differing among the points around it while they are farther apart than the light spacing.
uint g_light_unresolved_slots = 0u;

// The slot of the record velk_light_add_points read (g_light_codes_first) that holds light `i`,
// VELK_LIGHT_SLOTS for none.
uint velk_light_codes_slot(uint i)
{
    if (g_light_codes_first == VELK_LIGHT_NONE) return VELK_LIGHT_SLOTS;
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        if (velk_light.data[g_light_codes_first + VELK_PAGE_SLOTS + s] == i) return s;
    }
    return VELK_LIGHT_SLOTS;
}
#endif

#ifdef VELK_LIGHT_RECEIVERS
// For VELK_LIGHT_RECEIVERS (debug), set by velk_light_direct: what the pixel read (0 none, 1
// coarse: a record's one value or a quad node's, 2 a piece coarser than it wants, 3 the piece it
// wants, or what stands for it: an exact coarse cell, or the vertex points of a triangle no wider
// than the light spacing), and its receiver's size on screen in pixels (its triangle's longest
// edge, or the sphere's diameter of a one value or a node), below 0 where not known.
uint g_receiver_source = 0u;
float g_receiver_px = -1.0;
#endif

// A pixel's or a hit's lights: up to VELK_LIGHT_SLOTS of them, filled in order, the rest
// VELK_LIGHT_NONE, each with its weight and its weight times what of its light gets through.
// Every loop over them goes over all the places, so that the compiler keeps them in registers
// rather than in scratch memory.

// Adds `weight` of `light` getting `through` of its light: in its place if it has one, else the
// first free one; past VELK_LIGHT_SLOTS lights, not at all.
void velk_light_add(uint light, float weight, float through, inout uint lights[VELK_LIGHT_SLOTS],
                    inout vec2 sums[VELK_LIGHT_SLOTS])
{
    if (light == VELK_LIGHT_NONE || weight <= 0.0) return;
    bool placed = false;
    for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
        if (!placed && (lights[k] == light || lights[k] == VELK_LIGHT_NONE)) {
            lights[k] = light;
            sums[k] += vec2(weight, weight * through);
            placed = true;
        }
    }
}

// The sphere the one value of the record at `record`, of instance `inst`, has its lights chosen
// for: its cluster's own sphere, or its whole mesh's, or around a shape's instance box; `center`
// relative to the camera. The same sphere its trace chooses them for, so that its 3 bits a slot
// name the lights they were traced for.
void velk_light_one_sphere(uint record, ElementInstance inst, out vec3 center, out float radius)
{
    uint entry = velk_culling.data[record + VELK_RECORD_ENTRY];
    uint sphere = entry == 0xFFFFFFFFu ? velk_culling.data[record + VELK_RECORD_MESH_TABLE]
                : velk_culling.data[(entry & ~VELK_CUT_FOR_RAYS) + VELK_CLUSTER_ENTRY_TABLE] + velk_culling.data[record + VELK_RECORD_CLUSTER] * VELK_LOD_CLUSTER_WORDS + VELK_LOD_CLUSTER_OWN_SPHERE;
    mat3 to_world = mat3(inst.world_matrix);
    vec3 local = vec3(0.5);
    if (sphere == VELK_LIGHT_NONE) {
        radius = 0.5 * length(to_world * inst.size.xyz);
    } else {
        local = vec3(uintBitsToFloat(velk_culling.data[sphere]), uintBitsToFloat(velk_culling.data[sphere + 1u]),
                     uintBitsToFloat(velk_culling.data[sphere + 2u]));
        float scale = max(max(length(to_world[0] * inst.size.x), length(to_world[1] * inst.size.y)),
                          length(to_world[2] * inst.size.z));
        radius = uintBitsToFloat(velk_culling.data[sphere + 3u]) * scale;
    }
    center = velk_rel_position(inst.world_matrix, inst.offset.xyz + local * inst.size.xyz, VELK_GLOBALS);
}

// One value's lights and what of each it gets, chosen for a sphere at `center` (relative to the
// camera) of `radius`, as its trace chose them (velk_light_one_sphere).
void velk_light_add_one(uint value, vec3 center, float radius, inout uint lights[VELK_LIGHT_SLOTS],
                        inout vec2 sums[VELK_LIGHT_SLOTS])
{
    uint slots[VELK_LIGHT_SLOTS];
    velk_light_slots_at(center, radius, slots);
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        float blocked = float((value >> (3u * s)) & 7u) / 7.0;
        velk_light_add(slots[s], 1.0, 1.0 - blocked, lights, sums);
    }
}

// A point of light's lights, from its word `word` in the record whose first page is `owner`,
// with `weight`: its own once it is traced, else the record's coarse light. False when neither is
// traced yet.
bool velk_light_add_point(uint word, uint owner, float weight, inout uint lights[VELK_LIGHT_SLOTS],
                          inout vec2 sums[VELK_LIGHT_SLOTS])
{
    uint shade = velk_light.data[word];
    uint coarse = velk_light.data[owner + VELK_PAGE_COARSE];
    bool has_coarse = coarse >= VELK_LIGHT_ONE_VALUE && coarse < VELK_LIGHT_PENDING && (coarse & VELK_LIGHT_ONE_TRACED) != 0u;
    if (shade == VELK_LIGHT_NONE && !has_coarse) return false;
    uint traces = velk_light_point_traces(0u, owner, VELK_LIGHT_NONE, velk_light.data[word + 1u]);
    float trust = shade == VELK_LIGHT_NONE ? 0.0 : float(traces);
    if (!has_coarse) trust = 1.0;
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        uint light = velk_light.data[owner + VELK_PAGE_SLOTS + s];
        float through = 1.0 - float((coarse >> (3u * s)) & 7u) / 7.0;
        if (trust > 0.0) through = mix(through, 1.0 - float((shade >> (4u * s)) & 15u) / 15.0, trust);
        velk_light_add(light, weight, through, lights, sums);
    }
    return true;
}

// The light of the points around weights `l` of level `page` of a pixel's way down (a piece, or
// VELK_PIECE_VERTICES for the vertex points of the triangle with corners `corners`) in the record
// whose first page starts at `first`, over `under`, which holds light when `known`: each point by
// its trust, once traced fully, a point not traced yet, or stale since a change, showing what is
// under it, or left out when nothing is. True when every point it reads counts fully, so that
// what was under does not show.
bool velk_piece_light(uint pool, uint page, uint first, uvec3 corners, vec3 l, inout bool known,
                      inout float under[VELK_LIGHT_SLOTS])
{
    uint words[3];
    vec3 w;
    velk_way_around(pool, first, corners, page, l, words, w);
    float sum[VELK_LIGHT_SLOTS];
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) sum[s] = 0.0;
    float weight = 0.0;
    bool full = true;
    for (uint k = 0u; k < 3u; ++k) {
        if (w[k] <= 0.0) continue;
        uint shade = velk_light.data[words[k]];
        if (shade == VELK_LIGHT_NONE) {
            full = false;
            if (!known) continue;
        }
        float trust = 0.0;
        if (shade != VELK_LIGHT_NONE) {
            uint traces = velk_light_point_traces(pool, first, page == VELK_PIECE_VERTICES ? VELK_LIGHT_NONE : page,
                                                  velk_light.data[words[k] + 1u]);
            trust = !known ? 1.0 : min(float(traces), 1.0);
            if (trust < 1.0) full = false;
        }
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
            sum[s] += w[k] * mix(under[s], 1.0 - float((shade >> (4u * s)) & 15u) / 15.0, trust);
        }
        weight += w[k];
    }
    if (weight > 0.0) {
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) under[s] = sum[s] / weight;
        known = true;
    }
    return full;
}

// Whether the three points around weights `l` of level `page` (velk_way_around) are all traced
// and none stale since a change.
bool velk_way_fresh(uint pool, uint first, uvec3 corners, uint page, vec3 l)
{
    uint words[3];
    vec3 w;
    velk_way_around(pool, first, corners, page, l, words, w);
    for (uint k = 0u; k < 3u; ++k) {
        if (w[k] <= 0.0) continue;
        if (velk_light.data[words[k]] == VELK_LIGHT_NONE) return false;
        if (velk_light_point_traces(pool, first, page == VELK_PIECE_VERTICES ? VELK_LIGHT_NONE : page,
                                    velk_light.data[words[k] + 1u]) == 0u) {
            return false;
        }
    }
    return true;
}

// The lights of the points a pixel or hit at weights `b` of triangle `t` (corners `corners`) of
// the record whose first page starts at `first` reads, added one at a time. False when none of
// them is traced yet. `at` is relative to the camera, `px_per_world` the pixels a world unit is
// there and `tri_size` the triangle's longest edge; a hit passes 0 for both.
//
// In pieces: the level the pixel's way down reaches (velk_piece_way), over the record's coarse
// light; its coarse level where that level's cell is exact (velk_way_cell, its points traced and
// not stale). Where a point of it is not traced yet, or stale since a change, the levels above
// show through: its coarse level, then the one above it, then it. A hit, which has no size on
// screen, reads the deepest level down its triangle's pieces whose points around it are all
// traced and fresh (velk_way_fresh), over the record's coarse light; a hit whose triangle is not
// known, its triangle's corners.
bool velk_light_add_points(uint pool, uint first, uint t, uvec3 corners, vec3 b, vec3 at, float px_per_world,
                           float tri_size, inout uint lights[VELK_LIGHT_SLOTS], inout vec2 sums[VELK_LIGHT_SLOTS])
{
    bool traced = false;
    VelkLightRoot r = velk_light_root_of(first, t, b, tri_size);
    if (px_per_world <= 0.0 && r.slot != VELK_LIGHT_NONE) {
        uint pages = velk_light.data[pool + VELK_POOL_PAGES];
        uint best = VELK_PIECE_VERTICES;
        vec3 best_at = b;
        uint page = velk_light.data[velk_light_root_word(pool, first, r.slot)];
        vec3 l = r.at;
        for (uint depth = 0u; depth <= VELK_PIECE_DEEPEST && page < pages; ++depth) {
            if (velk_way_fresh(pool, first, corners, page, l)) {
                best = page;
                best_at = l;
            }
            vec3 down = l;
            uint k = velk_piece_step(down);
            page = velk_light.data[velk_light_page(pool, page) + VELK_PIECE_CHILDREN + k];
            l = down;
        }
        uint coarse = velk_light.data[first + VELK_PAGE_COARSE];
        bool known = coarse >= VELK_LIGHT_ONE_VALUE && coarse < VELK_LIGHT_PENDING && (coarse & VELK_LIGHT_ONE_TRACED) != 0u;
        float under[VELK_LIGHT_SLOTS];
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) under[s] = 1.0 - float((coarse >> (3u * s)) & 7u) / 7.0;
        velk_piece_light(pool, best, first, corners, best_at, known, under);
        if (!known) return false;
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
            velk_light_add(velk_light.data[first + VELK_PAGE_SLOTS + s], 1.0, under[s], lights, sums);
        }
        return true;
    }
    if (px_per_world > 0.0 && r.slot != VELK_LIGHT_NONE) {
        uint root = velk_light.data[velk_light_root_word(pool, first, r.slot)];
        float tri_px = tri_size * px_per_world;
        VelkPieceWay way = velk_piece_way(pool, root, b, tri_px, r, r.size * px_per_world, VELK_LIGHT_PIXELS);
        uint cell = velk_way_cell(pool, first, corners, way, true);
#ifdef VELK_LIGHTING_SKIP_WALK
        // VELK_LIGHTING_SKIP=walk (debug, the lighting's own build): the way down only, not the
        // points it reads; the scene's first lights in the slots, the piece reached kept in what
        // gets through by a part in ten million, so that the walk stays.
        for (uint s = 0u; s < VELK_LIGHT_SLOTS && s < pc.light_count; ++s) {
            lights[s] = s;
            sums[s] = vec2(1.0, 1.0 - float((way.piece ^ cell) & 1u) * 1e-7);
        }
        return true;
#endif
#ifdef VELK_LIGHT_RECEIVERS
        // Coarser than it wants: the piece it wants not made yet (no finer one there while points
        // are still farther apart than the spacing), or its points not all traced (below). An
        // exact coarse cell is what it wants, whatever is under it.
        bool coarser = cell != 1u && way.spacing > VELK_LIGHT_PIXELS && way.depth < VELK_PIECE_DEEPEST;
        g_receiver_px = tri_px;
#endif
        if (cell == 1u) velk_way_stop_at_coarse(way);
        uint coarse = velk_light.data[first + VELK_PAGE_COARSE];
        bool coarse_known = coarse >= VELK_LIGHT_ONE_VALUE && coarse < VELK_LIGHT_PENDING && (coarse & VELK_LIGHT_ONE_TRACED) != 0u;
        float base[VELK_LIGHT_SLOTS];
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) base[s] = 1.0 - float((coarse >> (3u * s)) & 7u) / 7.0;
        float under[VELK_LIGHT_SLOTS];
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) under[s] = base[s];
        bool known = coarse_known;
        if (!velk_piece_light(pool, way.piece, first, corners, way.at, known, under)) {
#ifdef VELK_LIGHT_RECEIVERS
            coarser = true;
#endif
            for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) under[s] = base[s];
            known = coarse_known;
            // Under levels just made, whose points are not traced yet: the deepest level above the
            // one it reads whose points around it are all traced and fresh, the vertex points
            // counting as the shallowest, so that it shows what that place showed before they
            // were made. Depth -1 is the vertex points, -2 none.
            int fresh_depth = -2;
            uint fresh_page = VELK_PIECE_VERTICES;
            vec3 fresh_at = b;
            if (way.piece != VELK_PIECE_VERTICES) {
                if (velk_way_fresh(pool, first, corners, VELK_PIECE_VERTICES, b)) fresh_depth = -1;
                uint pages = velk_light.data[pool + VELK_POOL_PAGES];
                uint page = root;
                vec3 l = r.at;
                for (uint depth = 0u; depth < way.depth && page < pages; ++depth) {
                    if (velk_way_fresh(pool, first, corners, page, l)) {
                        fresh_depth = int(depth);
                        fresh_page = page;
                        fresh_at = l;
                    }
                    uint k = velk_piece_step(l);
                    page = velk_light.data[velk_light_page(pool, page) + VELK_PIECE_CHILDREN + k];
                }
            }
            if (fresh_depth > -2) velk_piece_light(pool, fresh_page, first, corners, fresh_at, known, under);
            // Then each level finer than that, once, coarsest first.
            int coarse_depth = way.coarse == VELK_PIECE_VERTICES ? -1 : int(way.coarse_depth);
            int parent_depth = way.parent == VELK_PIECE_VERTICES ? -1 : int(way.depth) - 1;
            if (way.coarse != way.piece && way.coarse != way.parent && coarse_depth > fresh_depth) {
                velk_piece_light(pool, way.coarse, first, corners, way.coarse_at, known, under);
            }
            if (way.parent != VELK_LIGHT_NONE && parent_depth > fresh_depth) {
                velk_piece_light(pool, way.parent, first, corners, way.parent_at, known, under);
            }
            velk_piece_light(pool, way.piece, first, corners, way.at, known, under);
        }
        if (!known) return false;
#ifdef VELK_LIGHT_RECEIVERS
        g_receiver_source = coarser ? 2u : 3u;
#endif
#if defined(VELK_LIGHT_CODES) || defined(VELK_LIGHT_BLOCKERS)
        // What the points of the level read say of each light: which have not traced it yet, and
        // how far away what kept it from those that found it blocked is.
        g_light_codes_first = first;
        g_light_pending_slots = 0u;
        g_light_slot_codes = 0xFFFFFFFFu;
        g_light_unresolved_slots = 0u;
        {
            uint read_words[3];
            vec3 read_w;
            velk_way_around(pool, first, corners, way.piece, way.at, read_words, read_w);
            uint seen = VELK_LIGHT_NONE;
            uint differ = 0u;
            for (uint k = 0u; k < 3u; ++k) {
                if (read_w[k] <= 0.0) continue;
                uint value = velk_light.data[read_words[k]];
                if (value != VELK_LIGHT_NONE) {
                    if (seen != VELK_LIGHT_NONE) differ |= seen ^ value;
                    seen = value;
                }
                if (value == VELK_LIGHT_NONE) {
                    g_light_pending_slots = (1u << VELK_LIGHT_SLOTS) - 1u;
                    continue;
                }
                // Stale since a change of its record or piece (CHANGED, RESET): not traced again yet
                // for any light, whatever its blocker word still says.
                if (velk_light_point_traces(pool, first, way.piece == VELK_PIECE_VERTICES ? VELK_LIGHT_NONE : way.piece,
                                            velk_light.data[read_words[k] + 1u]) == 0u) {
                    g_light_pending_slots = (1u << VELK_LIGHT_SLOTS) - 1u;
                }
                uint codes = velk_light.data[velk_way_blocker(pool, first, corners, way.piece, k, read_words[k])];
                for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
                    uint c = (codes >> (4u * s)) & 15u;
                    if (c == VELK_LIGHT_BLOCKER_DUE) g_light_pending_slots |= 1u << s;
                    uint had = (g_light_slot_codes >> (4u * s)) & 15u;
                    if (velk_light_code_blocked(c) && c < had) {
                        g_light_slot_codes = (g_light_slot_codes & ~(15u << (4u * s))) | (c << (4u * s));
                    }
                }
            }
            // Points farther apart than the light spacing that disagree cannot place the edge
            // between them. Points that agree are trusted.
            g_light_unresolved_slots = g_light_pending_slots;
            if (way.spacing > VELK_LIGHT_PIXELS) {
                for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
                    if (((differ >> (4u * s)) & 15u) != 0u) g_light_unresolved_slots |= 1u << s;
                }
            }
        }
#endif
        for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
            velk_light_add(velk_light.data[first + VELK_PAGE_SLOTS + s], 1.0, under[s], lights, sums);
        }
        return true;
    }
    for (uint k = 0u; k < 3u; ++k) {
        uint words[3];
        uint ids[3];
        vec3 w;
        uint owner;
        velk_light_points(pool, first, corners[k], words, ids, w, owner);
        if (owner == VELK_LIGHT_NONE) continue;
        for (uint j = 0u; j < 3u; ++j) {
            if (words[j] == VELK_LIGHT_NONE) continue;
            traced = velk_light_add_point(words[j], owner, b[k] * w[j], lights, sums) || traced;
        }
    }
#ifdef VELK_LIGHT_RECEIVERS
    // Vertex points only: what it wants where its triangle is no wider than the spacing.
    if (px_per_world > 0.0) {
        g_receiver_px = tri_size * px_per_world;
        if (traced) g_receiver_source = g_receiver_px <= VELK_LIGHT_PIXELS ? 3u : 2u;
    }
#endif
    return traced;
}
