#version 450
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(set = 1, binding = 16, std430) buffer CullWords { uint data[]; } cull_words;

layout(push_constant) uniform PC {
    uint ray_top_word;  // the view's top tree for rays (VELK_RAY_TOP)
    uint table_word;    // the lights with a map (kLightMapTable)
} pc;
#velk_include VELK_CUT_GLSL
#velk_include VELK_LIGHT_MAP_FACE_GLSL

// light_map_layout.h, as the shader reads it.
#define LIGHT_MAP_TABLE_HEADER_WORDS 4u
#define LIGHT_MAP_ENTRY_KIND 1u
#define LIGHT_MAP_ENTRY_POSITION 2u
#define LIGHT_MAP_ENTRY_RANGE 5u
#define LIGHT_MAP_ENTRY_DIRECTION 6u
#define LIGHT_MAP_ENTRY_COS_OUTER 9u
#define LIGHT_MAP_ENTRY_CASTERS 10u
#define LIGHT_MAP_ENTRY_CASCADES 12u
#define LIGHT_MAP_CASCADE_WORDS 5u
#define LIGHT_MAP_ENTRY_WORDS 42u
#define LIGHT_CASTER_CAPACITY 16384u
#define LIGHT_CASTERS_COUNT 0u
#define LIGHT_CASTERS_OVERFLOW 1u
#define LIGHT_CASTERS_TRIANGLES 2u
#define LIGHT_CASTERS_CLUSTERS 3u
#define LIGHT_CASTERS_QUADS 4u
#define LIGHT_CASTERS_PATCHES 5u
#define LIGHT_CASTERS_MESHES 6u
#define LIGHT_CASTERS_SHAPES 7u
#define LIGHT_CASTERS_FACE_COUNTS 8u
#define LIGHT_CASTERS_SUBMITTED 14u
#define LIGHT_CASTERS_HEADER_WORDS 16u
#define LIGHT_CASTER_COMMAND_WORDS 4u
#define LIGHT_CASTER_RECORD_WORDS 2u
// A listed record's cluster word for a patch of small members, its first word its quad node.
#define LIGHT_CASTER_PATCH 0xFFFFFFFEu
#define LIGHT_MAP_FACES 6u
#define LIGHT_CASTER_RECORDS (LIGHT_CASTERS_HEADER_WORDS + LIGHT_MAP_FACES * LIGHT_CASTER_CAPACITY * LIGHT_CASTER_COMMAND_WORDS)
// The cosine below which a spot light's cone is drawn as a cube (kLightMapSpotLeast).
#define LIGHT_MAP_SPOT_LEAST 0.2

vec3 velk_light_cull_vec3(uint at)
{
    return vec3(uintBitsToFloat(cull_words.data[at]), uintBitsToFloat(cull_words.data[at + 1u]),
                uintBitsToFloat(cull_words.data[at + 2u]));
}

// The cascades of the directional light of table entry `light` whose boxes (light_map_face.glsl's
// velk_light_map_sun_clip) the box from `lo` to `hi` overlaps, a bit each: along each of a
// cascade box's three ways, the box's middle no further from the cascade's than their two half
// widths that way. `beyond` is set where the box is across some cascade's box but reaches past
// its side toward the light: what that map cannot hold could shadow what it covers.
uint velk_light_cull_sun_cascades(uint light, vec3 lo, vec3 hi, out bool beyond)
{
    vec3 f = velk_light_cull_vec3(light + LIGHT_MAP_ENTRY_DIRECTION);
    vec3 r;
    vec3 u;
    velk_light_map_frame(f, r, u);
    vec3 h = 0.5 * (hi - lo);
    float across_r = dot(abs(r), h);
    float across_u = dot(abs(u), h);
    float depth = dot(abs(f), h);
    uint cascades = 0u;
    beyond = false;
    for (uint k = 0u; k < LIGHT_MAP_FACES; ++k) {
        uint at = light + LIGHT_MAP_ENTRY_CASCADES + k * LIGHT_MAP_CASCADE_WORDS;
        float half_width = uintBitsToFloat(cull_words.data[at + 3u]);
        float half_depth = uintBitsToFloat(cull_words.data[at + 4u]);
        vec3 c = 0.5 * (lo + hi) - velk_light_cull_vec3(at);
        if (abs(dot(c, r)) > half_width + across_r || abs(dot(c, u)) > half_width + across_u) continue;
        float along = dot(c, f);
        if (along - depth < -half_depth) beyond = true;
        if (abs(along) <= half_depth + depth) cascades |= 1u << k;
    }
    return cascades;
}

// Whether the light of table entry `light` can reach some place of the box from `lo` to `hi`: within
// its range of the box's nearest point, and for a spot, the box's sphere within its cone widened by
// the angle the sphere spans, or the light inside that sphere; for a directional light, within a
// cascade's box. Never false where it reaches.
bool velk_light_cull_reaches(uint light, vec3 lo, vec3 hi, uint casters)
{
    if (cull_words.data[light + LIGHT_MAP_ENTRY_KIND] == 0u) {
        // Past the side toward the light, the map cannot stand in for the light points: none this frame.
        bool beyond;
        uint cascades = velk_light_cull_sun_cascades(light, lo, hi, beyond);
        if (beyond) cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
        return cascades != 0u;
    }
    vec3 at = velk_light_cull_vec3(light + LIGHT_MAP_ENTRY_POSITION);
    float range = uintBitsToFloat(cull_words.data[light + LIGHT_MAP_ENTRY_RANGE]);
    if (range > 0.0 && distance(clamp(at, lo, hi), at) >= range) return false;
    if (cull_words.data[light + LIGHT_MAP_ENTRY_KIND] != 2u) return true;
    vec3 center = 0.5 * (lo + hi);
    float radius = 0.5 * length(hi - lo);
    vec3 to = center - at;
    float d = length(to);
    if (d <= radius) return true;
    vec3 axis = velk_light_cull_vec3(light + LIGHT_MAP_ENTRY_DIRECTION);
    float off_axis = acos(clamp(dot(to / d, axis), -1.0, 1.0));
    float outer = acos(clamp(uintBitsToFloat(cull_words.data[light + LIGHT_MAP_ENTRY_COS_OUTER]), -1.0, 1.0));
    return off_axis <= outer + asin(radius / d) + 1e-3;
}

// The faces of the light of table entry `light` whose view the box from `lo` to `hi` can show up
// in, a bit each (light_map_face.glsl's numbering): the one face of a spot drawn as one; a
// directional light's cascades whose boxes it overlaps; for a cube, each face whose pyramid's four
// side planes the box is not wholly outside, so that a box across a seam is in both faces, and
// every face when the light is in the box.
uint velk_light_cull_faces(uint light, vec3 lo, vec3 hi)
{
    uint kind = cull_words.data[light + LIGHT_MAP_ENTRY_KIND];
    if (kind == 0u) {
        bool beyond;
        return velk_light_cull_sun_cascades(light, lo, hi, beyond);
    }
    if (kind == 2u && uintBitsToFloat(cull_words.data[light + LIGHT_MAP_ENTRY_COS_OUTER]) > LIGHT_MAP_SPOT_LEAST) {
        return 1u;
    }
    vec3 c = 0.5 * (lo + hi) - velk_light_cull_vec3(light + LIGHT_MAP_ENTRY_POSITION);
    vec3 h = 0.5 * (hi - lo);
    if (all(lessThanEqual(abs(c), h))) return (1u << LIGHT_MAP_FACES) - 1u;
    uint faces = 0u;
    for (uint f = 0u; f < LIGHT_MAP_FACES; ++f) {
        uint k = f >> 1u;
        uint b = (k + 1u) % 3u;
        uint d = (k + 2u) % 3u;
        // The most of s * p[k] -+ p[b] and -+ p[d] over the box: none below 0 for the box to reach
        // the face's pyramid.
        float along = ((f & 1u) == 0u ? c[k] : -c[k]) + h[k];
        if (along - c[b] + h[b] >= 0.0 && along + c[b] + h[b] >= 0.0 && along - c[d] + h[d] >= 0.0
            && along + c[d] + h[d] >= 0.0) {
            faces |= 1u << f;
        }
    }
    return faces;
}

// Lists a record that draws `triangles` triangles, `instance` and `cluster` saying what they are
// (kLightCasterRecordWords), on the caster list at word `casters`, and a draw command of it for
// each face of `faces`; past its room it marks the list short.
void velk_light_cull_list(uint casters, uint triangles, uint instance, uint cluster, uint faces)
{
    if (faces == 0u) return;
    uint i = atomicAdd(cull_words.data[casters + LIGHT_CASTERS_COUNT], 1u);
    if (i >= LIGHT_CASTER_CAPACITY) {
        cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
        return;
    }
    atomicAdd(cull_words.data[casters + LIGHT_CASTERS_TRIANGLES], triangles);
    uint record = casters + LIGHT_CASTER_RECORDS + i * LIGHT_CASTER_RECORD_WORDS;
    cull_words.data[record] = instance;
    cull_words.data[record + 1u] = cluster;
    for (uint f = 0u; f < LIGHT_MAP_FACES; ++f) {
        if ((faces & (1u << f)) == 0u) continue;
        // No face has more commands than there are records, so none runs out of room first.
        uint j = atomicAdd(cull_words.data[casters + LIGHT_CASTERS_FACE_COUNTS + f], 1u);
        uint command = casters + LIGHT_CASTERS_HEADER_WORDS + (f * LIGHT_CASTER_CAPACITY + j) * LIGHT_CASTER_COMMAND_WORDS;
        cull_words.data[command] = triangles * 3u;
        cull_words.data[command + 1u] = 1u;
        cull_words.data[command + 2u] = 0u;
        cull_words.data[command + 3u] = i;
        atomicAdd(cull_words.data[casters + LIGHT_CASTERS_SUBMITTED], triangles);
    }
}

// A work group a partition of the view's top tree for rays (x) and a light with a map (y), a thread
// a record of the partition's ray list: each record shadow rays trace whose box the light reaches
// goes on the light's caster list, as what it draws.
void main()
{
    uint top = pc.ray_top_word;
    uint leaf_index = gl_WorkGroupID.x;
    if (gl_WorkGroupID.y >= cull_words.data[pc.table_word]) return;
    uint light = pc.table_word + LIGHT_MAP_TABLE_HEADER_WORDS + gl_WorkGroupID.y * LIGHT_MAP_ENTRY_WORDS;
    uint casters = cull_words.data[light + LIGHT_MAP_ENTRY_CASTERS];
    // What it cannot read is not known to cast nothing: the light gets no map this frame
    // (LIGHT_CASTERS_OVERFLOW), its shadows the light points'.
    if (cull_words.data[top + VELK_RAY_TOP_BUILT] == 0u) {
        cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
        return;
    }
    if (leaf_index >= cull_words.data[top + VELK_RAY_TOP_LEAVES]) return;

    uint cut_count = cull_words.data[top + VELK_RAY_TOP_CUTS];
    uint cuts = top + VELK_RAY_TOP_HEADER_WORDS;
    uint leaf = cuts + cut_count * VELK_RAY_TOP_CUT_WORDS + leaf_index * VELK_RAY_TOP_LEAF_WORDS;
    uint cut_index = cull_words.data[leaf + VELK_RAY_TOP_LEAF_CUT];
    uint part = cull_words.data[leaf + VELK_RAY_TOP_LEAF_PARTITION];
    if (cut_index >= cut_count) {
        cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
        return;
    }
    uint cut_entry = cuts + cut_index * VELK_RAY_TOP_CUT_WORDS;
    uint cut = cull_words.data[cut_entry + VELK_RAY_TOP_CUT_CUT];
    uint instances_base = cull_words.data[cut_entry + VELK_RAY_TOP_CUT_INSTANCES_BASE];
    uint items = cull_words.data[cut_entry + VELK_RAY_TOP_CUT_ITEMS];
    uint capacity = cull_words.data[cut + VELK_CUT_CAPACITY];
    uint pages = cull_words.data[cut + VELK_CUT_PAGES];
    if (part >= cull_words.data[cut + VELK_CUT_PARTITIONS]) {
        cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
        return;
    }
    uint state = velk_cut_state(cut, part);
    uint count = cull_words.data[state + VELK_PART_RAY_COUNT];
    uint table_first = cull_words.data[state + VELK_PART_TABLE_FIRST];
    // Its page table within the cut's: no more pages than the pool has.
    if (count > capacity || table_first > pages || velk_cut_pages(count) > pages - table_first) {
        cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
        return;
    }
    uint table = velk_cut_table(cut, true) + table_first;
    uint records = cull_words.data[cut + VELK_CUT_RECORD_POOL];

    for (uint i = gl_LocalInvocationIndex; i < count; i += 64u) {
        uint place = velk_cut_place(table, i);
        if (place >= capacity) {
            cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
            continue;
        }
        uint ray_entry = velk_cut_ray_word(cut, place);
        vec3 lo = velk_light_cull_vec3(ray_entry + VELK_CUT_RAY_MIN);
        vec3 hi = velk_light_cull_vec3(ray_entry + VELK_CUT_RAY_MAX);
        // Without a box, rays never meet it.
        if (lo.x > hi.x || !velk_light_cull_reaches(light, lo, hi, casters)) continue;
        uint index = cull_words.data[ray_entry + VELK_CUT_RAY_INDEX];
        if (index >= capacity) {
            cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
            continue;
        }
        uint r = records + index * VELK_RECORD_END;
        uint entry = cull_words.data[r + VELK_RECORD_ENTRY];
        uint cluster = cull_words.data[r + VELK_RECORD_CLUSTER];
        uint named = cull_words.data[r + VELK_RECORD_SLOT];
        // A patch of small members: the disk its sphere shows the light, as much of it as its
        // members cover (light_map_vertex_src, LIGHT_CASTER_PATCH).
        if (entry == VELK_CUT_RAY_QUAD) {
            atomicAdd(cull_words.data[casters + LIGHT_CASTERS_PATCHES], 1u);
            velk_light_cull_list(casters, 2u, cluster, LIGHT_CASTER_PATCH, velk_light_cull_faces(light, lo, hi));
            continue;
        }
        if (velk_cut_for_rays(entry)) entry &= ~VELK_CUT_FOR_RAYS;
        if (entry == VELK_CUT_QUAD) {
            atomicAdd(cull_words.data[casters + LIGHT_CASTERS_QUADS], 1u);
            velk_light_cull_list(casters, 2u, cluster, 0xFFFFFFFFu, velk_light_cull_faces(light, lo, hi));
            continue;
        }
        uint instance = instances_base + named;
        uint kind = 255u;
        if (items != 0xFFFFFFFFu) {
            uint item = items + named * VELK_PLAIN_ITEM_WORDS;
            instance = cull_words.data[item];
            kind = cull_words.data[item + VELK_PLAIN_ITEM_KIND];
        }
        // An instance without a place in its raster region is nothing to rays.
        if (instance == 0xFFFFFFFFu) continue;
        if (entry == 0xFFFFFFFFu) {
            atomicAdd(cull_words.data[casters + (kind == 255u ? LIGHT_CASTERS_MESHES : LIGHT_CASTERS_SHAPES)], 1u);
            continue;
        }
        atomicAdd(cull_words.data[casters + LIGHT_CASTERS_CLUSTERS], 1u);
        uint cluster_word = cull_words.data[entry + VELK_CLUSTER_ENTRY_TABLE] + cluster * VELK_LOD_CLUSTER_WORDS;
        velk_light_cull_list(casters, cull_words.data[cluster_word + VELK_LOD_CLUSTER_TRIANGLES], instance, cluster_word,
                             velk_light_cull_faces(light, lo, hi));
    }
}
