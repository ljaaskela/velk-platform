#version 450
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(set = 1, binding = 16, std430) buffer CullWords { uint data[]; } cull_words;

layout(push_constant) uniform PC {
    uint ray_top_word;  // the view's top tree for rays (VELK_RAY_TOP)
    uint table_word;    // the lights with a map (kLightMapTable)
} pc;
#velk_include VELK_CUT_GLSL

// light_map_layout.h, as the shader reads it.
#define LIGHT_MAP_TABLE_HEADER_WORDS 4u
#define LIGHT_MAP_ENTRY_KIND 1u
#define LIGHT_MAP_ENTRY_POSITION 2u
#define LIGHT_MAP_ENTRY_RANGE 5u
#define LIGHT_MAP_ENTRY_DIRECTION 6u
#define LIGHT_MAP_ENTRY_COS_OUTER 9u
#define LIGHT_MAP_ENTRY_CASTERS 10u
#define LIGHT_MAP_ENTRY_WORDS 12u
#define LIGHT_CASTER_CAPACITY 16384u
#define LIGHT_CASTERS_COUNT 0u
#define LIGHT_CASTERS_OVERFLOW 1u
#define LIGHT_CASTERS_TRIANGLES 2u
#define LIGHT_CASTERS_CLUSTERS 3u
#define LIGHT_CASTERS_QUADS 4u
#define LIGHT_CASTERS_PATCHES 5u
#define LIGHT_CASTERS_MESHES 6u
#define LIGHT_CASTERS_SHAPES 7u
#define LIGHT_CASTERS_HEADER_WORDS 8u
#define LIGHT_CASTER_COMMAND_WORDS 4u
#define LIGHT_CASTER_RECORD_WORDS 2u

vec3 velk_light_cull_vec3(uint at)
{
    return vec3(uintBitsToFloat(cull_words.data[at]), uintBitsToFloat(cull_words.data[at + 1u]),
                uintBitsToFloat(cull_words.data[at + 2u]));
}

// Whether the light of table entry `light` can reach some place of the box from `lo` to `hi`: within
// its range of the box's nearest point, and for a spot, the box's sphere within its cone widened by
// the angle the sphere spans, or the light inside that sphere. Never false where it reaches.
bool velk_light_cull_reaches(uint light, vec3 lo, vec3 hi)
{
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

// Lists a record that draws `triangles` triangles, `instance` and `cluster` saying what they are
// (kLightCasterRecordWords), on the caster list at word `casters`; past its room it marks it short.
void velk_light_cull_list(uint casters, uint triangles, uint instance, uint cluster)
{
    uint i = atomicAdd(cull_words.data[casters + LIGHT_CASTERS_COUNT], 1u);
    if (i >= LIGHT_CASTER_CAPACITY) {
        cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
        return;
    }
    atomicAdd(cull_words.data[casters + LIGHT_CASTERS_TRIANGLES], triangles);
    uint command = casters + LIGHT_CASTERS_HEADER_WORDS + i * LIGHT_CASTER_COMMAND_WORDS;
    cull_words.data[command] = triangles * 3u;
    cull_words.data[command + 1u] = 1u;
    cull_words.data[command + 2u] = 0u;
    cull_words.data[command + 3u] = i;
    uint record = casters + LIGHT_CASTERS_HEADER_WORDS + LIGHT_CASTER_CAPACITY * LIGHT_CASTER_COMMAND_WORDS
                + i * LIGHT_CASTER_RECORD_WORDS;
    cull_words.data[record] = instance;
    cull_words.data[record + 1u] = cluster;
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
        if (lo.x > hi.x || !velk_light_cull_reaches(light, lo, hi)) continue;
        uint index = cull_words.data[ray_entry + VELK_CUT_RAY_INDEX];
        if (index >= capacity) {
            cull_words.data[casters + LIGHT_CASTERS_OVERFLOW] = 1u;
            continue;
        }
        uint r = records + index * VELK_RECORD_END;
        uint entry = cull_words.data[r + VELK_RECORD_ENTRY];
        uint cluster = cull_words.data[r + VELK_RECORD_CLUSTER];
        uint named = cull_words.data[r + VELK_RECORD_SLOT];
        if (entry == VELK_CUT_RAY_QUAD) {
            atomicAdd(cull_words.data[casters + LIGHT_CASTERS_PATCHES], 1u);
            continue;
        }
        if (velk_cut_for_rays(entry)) entry &= ~VELK_CUT_FOR_RAYS;
        if (entry == VELK_CUT_QUAD) {
            atomicAdd(cull_words.data[casters + LIGHT_CASTERS_QUADS], 1u);
            velk_light_cull_list(casters, 2u, cluster, 0xFFFFFFFFu);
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
        velk_light_cull_list(casters, cull_words.data[cluster_word + VELK_LOD_CLUSTER_TRIANGLES], instance, cluster_word);
    }
}
