#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

struct CullInstance {
    mat4 world_matrix;
    vec4 offset;
    vec4 size;
    vec4 color;
    uvec4 params;
};

layout(set = 1, binding = 3, scalar) readonly buffer CullInstances { CullInstance data[]; } cull_instances;
// The clusters' triangle trees (VelkMeshNode, 16 words each) and their ray headers, for a
// cluster's box (velk_cut_record_box).
layout(set = 1, binding = 12, std430) readonly buffer LodNodes { uint data[]; } lod_nodes;
layout(set = 1, binding = 13, std430) readonly buffer ClusterWords { uint data[]; } cluster_words;

layout(push_constant) uniform PC {
    uint cut_word;
    uint instances_base;
    uint items_word;
    float pad;
    uint globals_base;   // the view's, for sizes on screen
    float light_pixels;  // the light's level, as at instance_cut_choose_src
    uint mode;           // 0 a group a partition; 1 a group a queued list its scan left short
} pc;
#velk_include VELK_CUT_GLSL
#velk_include VELK_CUT_BOX_GLSL
#velk_include VELK_SORT_GLSL
#velk_include VELK_LBVH_GLSL
#velk_include VELK_RAY_ENTRY_GLSL
#velk_include VELK_CUT_TREE_NODES_GLSL
#velk_include VELK_CUT_RAY_RECORD_GLSL
#velk_include VELK_CUT_LARGE_QUEUE_GLSL
shared uint s_counts[64];
// After the sort: the key of each leaf of four records, that of its first, and how many records
// have a box, which the sort puts first.
shared uint s_leaf_key[kSortMax / 4u];
shared uint s_bounded;
// The box around what the partition draws and its counts, each thread's share, then added up.
shared vec3 s_lo[64];
shared vec3 s_hi[64];
shared uint s_always[64];
shared uint s_for_rays[64];
shared uint s_quads[64];
// A queued partition's place in the queue of the long lists, kCullNoSlot when its own group scans
// and sorts it; and the first block it took.
shared uint s_large_slot;
shared uint s_large_first;

// The word of entry `i` of the partition's ray list.
uint velk_tree_ray_word(uint i)
{
    return velk_cut_ray_word(pc.cut_word, velk_cut_place(g_table, i));
}

// The partition's ray list: the `records_count` records at state word `state` that rays trace,
// in their order, each thread a run of them, counted, then placed after the runs before; and the
// partition's box around all it draws and its counts. Returns the list's count. All threads of
// the group call it.
uint velk_scan_list(uint state, uint records_count, uint lane)
{
    uint cut = pc.cut_word;
    float pixels_per_unit = velk_ray_pixels_per_unit();
    vec3 viewpoint = velk_ray_viewpoint(state);
    uint per = (records_count + 63u) / 64u;
    uint from = min(lane * per, records_count);
    uint to = min(from + per, records_count);
    uint mine = 0u;
    vec3 draw_lo = vec3(1e30);
    vec3 draw_hi = vec3(-1e30);
    uint always = 0u;
    uint for_rays = 0u;
    uint quads = 0u;
    for (uint r = from; r < to; ++r) {
        uint place = velk_cut_place(g_table, r);
        uint record = velk_cut_record_word(cut, place);
        bool taken = velk_ray_record(record, place, viewpoint, pixels_per_unit);
        velk_mark_in_rays(place, taken);
        if (taken) ++mine;
        velk_draw_share(record, draw_lo, draw_hi, always, for_rays, quads);
    }
    s_counts[lane] = mine;
    s_lo[lane] = draw_lo;
    s_hi[lane] = draw_hi;
    s_always[lane] = always;
    s_for_rays[lane] = for_rays;
    s_quads[lane] = quads;
    barrier();
    if (lane == 0u) {
        for (uint i = 1u; i < 64u; ++i) {
            draw_lo = min(draw_lo, s_lo[i]);
            draw_hi = max(draw_hi, s_hi[i]);
            always |= s_always[i];
            for_rays += s_for_rays[i];
            quads += s_quads[i];
        }
        for (uint k = 0u; k < 3u; ++k) {
            velk_culling.data[state + VELK_PART_BOX + k] = floatBitsToUint(draw_lo[k]);
            velk_culling.data[state + VELK_PART_BOX + 3u + k] = floatBitsToUint(draw_hi[k]);
        }
        velk_culling.data[state + VELK_PART_ALWAYS] = always;
        velk_culling.data[state + VELK_PART_FOR_RAYS] = for_rays;
        velk_culling.data[state + VELK_PART_QUADS] = quads;
    }
    uint at = 0u;
    for (uint i = 0u; i < lane; ++i) at += s_counts[i];
    for (uint r = from; r < to; ++r) {
        uint place = velk_cut_place(g_table, r);
        if (!velk_ray_record(velk_cut_record_word(cut, place), place, viewpoint, pixels_per_unit)) continue;
        velk_write_ray_entry(velk_tree_ray_word(at), place);
        ++at;
    }
    uint count = 0u;
    for (uint i = 0u; i < 64u; ++i) count += s_counts[i];
    if (lane == 0u) velk_culling.data[state + VELK_PART_RAY_COUNT] = count;
    memoryBarrierBuffer();
    barrier();
    return count;
}

// The box around the centres of the `count` entries of the partition's ray list that have a box,
// the same in every thread. All threads of the group call it.
void velk_ray_list_box(uint count, uint lane, out vec3 lo, out vec3 hi)
{
    lo = vec3(1e30);
    hi = vec3(-1e30);
    for (uint i = lane; i < count; i += 64u) {
        vec3 blo, bhi, c;
        float radius;
        if (!velk_ray_entry_box(velk_tree_ray_word(i), blo, bhi, c, radius)) continue;
        lo = min(lo, c);
        hi = max(hi, c);
    }
    s_lo[lane] = lo;
    s_hi[lane] = hi;
    memoryBarrierShared();
    barrier();
    for (uint i = 0u; i < 64u; ++i) {
        lo = min(lo, s_lo[i]);
        hi = max(hi, s_hi[i]);
    }
    memoryBarrierShared();
    barrier();
}

// Puts the `count` entries of the partition's ray list in Morton order of their spheres' centres
// within the box around them, so that the tree's leaves of four hold records near each other;
// records at least a quarter as wide as that box go after them, together, so that they widen as
// few nodes as they can; records without a box last. Leaves s_leaf_key and s_bounded. All
// threads of the group call it.
void velk_sort_ray_list(uint count, uint lane)
{
    vec3 lo = vec3(1e30);
    vec3 hi = vec3(-1e30);
    for (uint i = lane; i < count; i += 64u) {
        vec3 blo, bhi, c;
        float radius;
        if (!velk_ray_entry_box(velk_tree_ray_word(i), blo, bhi, c, radius)) continue;
        lo = min(lo, c);
        hi = max(hi, c);
    }
    s_lo[lane] = lo;
    s_hi[lane] = hi;
    if (lane == 0u) s_bounded = 0u;
    memoryBarrierShared();
    barrier();
    for (uint i = 0u; i < 64u; ++i) {
        lo = min(lo, s_lo[i]);
        hi = max(hi, s_hi[i]);
    }
    float extent = max(max(hi.x - lo.x, hi.y - lo.y), hi.z - lo.z);
    uint n = 1u;
    while (n < count) n <<= 1u;
    for (uint i = lane; i < n; i += 64u) {
        uint key = 0xFFFFFFFFu;
        if (i < count) {
            uint at = velk_tree_ray_word(i);
            vec3 blo, bhi, c;
            float radius;
            // 20 bits of Morton code under a bit for the wide ones; a record without a box last,
            // its code above every other.
            uint code = 0x1FFFFFu;
            if (velk_ray_entry_box(at, blo, bhi, c, radius)) {
                code = ((radius >= 0.25 * extent ? 1u : 0u) << 20u) | min(velk_morton(c, lo, hi) >> 10u, 0xFFFFEu);
                atomicAdd(s_bounded, 1u);
            }
            key = (code << kSortIndexBits) | i;
        }
        s_order[i] = key;
    }
    memoryBarrierShared();
    barrier();
    velk_sort_keys(n, lane, 64u);
    // Each leaf's key, its last record with a box's, so that a leaf holding a wide record goes
    // with the wide ones; before the keys give way to the records.
    for (uint g = lane; g * 4u < count; g += 64u) s_leaf_key[g] = s_order[min(g * 4u + 3u, max(s_bounded, 1u) - 1u)];
    memoryBarrierShared();
    barrier();
    // Each place's record in the new order, read before any entry is written again.
    for (uint i = lane; i < count; i += 64u) {
        s_order[i] = velk_culling.data[velk_tree_ray_word(s_order[i] & kSortIndexMask) + VELK_CUT_RAY_INDEX];
    }
    memoryBarrierShared();
    barrier();
    for (uint i = lane; i < count; i += 64u) velk_write_ray_entry(velk_tree_ray_word(i), s_order[i]);
    memoryBarrierBuffer();
    barrier();
}


// Past kSortMax entries, the sort is a radix sort in the partition's node pages, before the tree
// is built on them: a page's kCutPageNodes nodes are four words for each of its kCutPageRecords
// entries, two buffers of (code, place in the list) pairs. A thread's run of entries is counted
// by digit, the counts summed in order of digit then thread, and the run moved in its order, so
// that each pass keeps the order of the one before. A partition the queue of long lists has room
// for is scanned and sorted by that instead, the same way over many work groups
// (instance_cut_scan_src, instance_cut_large_src).
shared uint s_radix[16u * 64u];
shared uint s_radix_sum[64];
// Whether the radix sort made the order: a leaf's key is then its code, made again from its entry
// (velk_lbvh_key); the box its codes are within.
bool g_large_sort = false;
vec3 g_sort_lo = vec3(0.0);
vec3 g_sort_hi = vec3(0.0);
float g_sort_extent = 0.0;

// Word `w` of the radix sort's scratch, in the partition's node pages.
uint velk_sort_scratch(uint w)
{
    return velk_lbvh_node_word(w / VELK_CUT_WIDE_WORDS) + w % VELK_CUT_WIDE_WORDS;
}

// The radix sort's code of the entry at word `at`: as velk_sort_ray_list's, all 30 bits of its
// Morton code under the bit for the wide ones, and above every other for one without a box.
uint velk_ray_code_large(uint at)
{
    return velk_ray_entry_code(at, g_sort_lo, g_sort_hi, g_sort_extent);
}

// Sets the box the codes of a list past kSortMax entries are within (velk_ray_code_large).
void velk_large_sort_box(vec3 lo, vec3 hi)
{
    g_sort_lo = lo;
    g_sort_hi = hi;
    g_sort_extent = max(max(hi.x - lo.x, hi.y - lo.y), hi.z - lo.z);
    g_large_sort = true;
}

// velk_sort_ray_list for more than kSortMax entries. Leaves s_bounded. All threads of the group
// call it.
void velk_sort_ray_list_large(uint count, uint lane)
{
    vec3 lo, hi;
    velk_ray_list_box(count, lane, lo, hi);
    if (lane == 0u) s_bounded = 0u;
    memoryBarrierShared();
    barrier();
    velk_large_sort_box(lo, hi);
    for (uint i = lane; i < count; i += 64u) {
        uint code = velk_ray_code_large(velk_tree_ray_word(i));
        if (code != 0xFFFFFFFFu) atomicAdd(s_bounded, 1u);
        velk_culling.data[velk_sort_scratch(2u * i)] = code;
        velk_culling.data[velk_sort_scratch(2u * i + 1u)] = i;
    }
    memoryBarrierBuffer();
    memoryBarrierShared();
    barrier();
    uint run = (count + 63u) / 64u;
    uint begin = min(lane * run, count);
    uint end = min(begin + run, count);
    uint from = 0u;
    uint to = 2u * count;
    for (uint pass = 0u; pass < 8u; ++pass) {
        uint shift = 4u * pass;
        for (uint d = 0u; d < 16u; ++d) s_radix[d * 64u + lane] = 0u;
        memoryBarrierShared();
        barrier();
        for (uint i = begin; i < end; ++i) {
            uint d = (velk_culling.data[velk_sort_scratch(from + 2u * i)] >> shift) & 15u;
            s_radix[d * 64u + lane] += 1u;
        }
        memoryBarrierShared();
        barrier();
        // Where each thread's entries of each digit go: the counts before it, digit then thread.
        uint sum = 0u;
        for (uint k = 0u; k < 16u; ++k) sum += s_radix[lane * 16u + k];
        s_radix_sum[lane] = sum;
        memoryBarrierShared();
        barrier();
        uint before = 0u;
        for (uint t = 0u; t < lane; ++t) before += s_radix_sum[t];
        for (uint k = 0u; k < 16u; ++k) {
            uint n = s_radix[lane * 16u + k];
            s_radix[lane * 16u + k] = before;
            before += n;
        }
        memoryBarrierShared();
        barrier();
        for (uint i = begin; i < end; ++i) {
            uint code = velk_culling.data[velk_sort_scratch(from + 2u * i)];
            uint place = velk_culling.data[velk_sort_scratch(from + 2u * i + 1u)];
            uint d = (code >> shift) & 15u;
            uint dst = s_radix[d * 64u + lane];
            s_radix[d * 64u + lane] = dst + 1u;
            velk_culling.data[velk_sort_scratch(to + 2u * dst)] = code;
            velk_culling.data[velk_sort_scratch(to + 2u * dst + 1u)] = place;
        }
        memoryBarrierBuffer();
        barrier();
        uint swap = from;
        from = to;
        to = swap;
    }
    // Each place's record in the new order, into the other buffer before any entry is written again.
    for (uint i = lane; i < count; i += 64u) {
        uint place = velk_culling.data[velk_sort_scratch(from + 2u * i + 1u)];
        velk_culling.data[velk_sort_scratch(to + i)] = velk_culling.data[velk_tree_ray_word(place) + VELK_CUT_RAY_INDEX];
    }
    memoryBarrierBuffer();
    barrier();
    for (uint i = lane; i < count; i += 64u) velk_write_ray_entry(velk_tree_ray_word(i), velk_culling.data[velk_sort_scratch(to + i)]);
    memoryBarrierBuffer();
    barrier();
}

uint velk_lbvh_key(uint g)
{
    if (g_large_sort) return velk_ray_code_large(velk_tree_ray_word(min(g * 4u + 3u, max(s_bounded, 1u) - 1u)));
    return s_leaf_key[g] >> kSortIndexBits;
}

// The tree over the partition at state word `state` with `count` entries in its ray list, the
// first `leaf_records` of them in leaves of four, in their order when `sorted`, else balanced; its
// root and whether it fell back to a balanced tree. All threads of the group call it.
void velk_build_tree(uint state, uint count, uint leaf_records, bool sorted, uint lane)
{
    g_leaf_records = leaf_records;
    uint node_count = velk_cut_tree_nodes(count);
    velk_lbvh_build_bounded(node_count, (leaf_records + 3u) / 4u, lane, 64u, !sorted);
    if (lane == 0u) {
        velk_culling.data[state + VELK_PART_ROOT] = velk_lbvh_node_ref(node_count - 1u);
        velk_culling.data[state + VELK_PART_BALANCED] = sorted && g_lbvh_balanced ? max(g_lbvh_tried_height, 1u) : 0u;
        velk_culling.data[state + VELK_PART_WIDE] = 0u;
    }
}

// The tree of a ray list of `count` entries, as a partition's own group always builds it: none for
// no entry; up to four in their order; up to kSortMax sorted in the group's memory. All threads of
// the group call it.
void velk_build_short(uint state, uint count, uint lane)
{
    if (count == 0u) return;
    bool sorted = count > 4u;
    uint leaf_records = count;
    if (sorted) {
        velk_sort_ray_list(count, lane);
        leaf_records = s_bounded;
    }
    velk_build_tree(state, count, leaf_records, sorted, lane);
}

// Whether the queue of long lists takes the partition at state word `state`, of `records` records,
// past kRayQueueFrom: its blocks if there is room for them all, then a place in the queue, which has
// one for every partition. The blocks of a partition there was no room for are named by none. When
// taken, its scan, sort and tree are made by instance_cut_scan_src and instance_cut_large_src
// (or for a list the scan leaves short, by mode 1 here). All threads of the group call it.
bool velk_large_take(uint state, uint records, uint lane)
{
    velk_large_words();
    uint blocks = (records + VELK_CUT_LARGE_BLOCK_ENTRIES - 1u) / VELK_CUT_LARGE_BLOCK_ENTRIES;
    uint cap = velk_culling.data[g_large + VELK_CUT_LARGE_CAP];
    if (lane == 0u) {
        uint first = atomicAdd(velk_culling.data[g_large + VELK_CUT_LARGE_BLOCKS], blocks);
        s_large_first = first;
        s_large_slot = first + blocks <= cap ? atomicAdd(velk_culling.data[g_large + VELK_CUT_LARGE_LISTS], 1u) : 0xFFFFFFFFu;
    }
    memoryBarrierShared();
    barrier();
    uint first = s_large_first;
    uint slot = s_large_slot;
    // Each block it took that is in the table: of its place, or of none.
    for (uint b = first + lane; b < first + blocks && b < cap; b += 64u) velk_culling.data[g_table_word + b] = slot;
    if (slot == 0xFFFFFFFFu) return false;
    if (lane == 0u) {
        uint at = velk_large_list_word(slot);
        velk_culling.data[at + VELK_CUT_LARGE_LIST_STATE] = state;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_TABLE] = g_table;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_RECORDS] = records;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_COUNT] = 0u;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_FIRST_BLOCK] = first;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_BOUNDED] = 0u;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_RETRY] = 0u;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_TRIED] = 0u;
        velk_culling.data[at + VELK_CUT_LARGE_LIST_SMALL] = 0u;
    }
    return true;
}

void main()
{
    uint cut = pc.cut_word;
    uint lane = gl_LocalInvocationIndex;
    // 2: a group a partition: its tree, built binary this frame, collapsed into wide nodes.
    if (pc.mode == 2u) {
        if (gl_WorkGroupID.x >= velk_culling.data[cut + VELK_CUT_PARTITIONS]) return;
        uint state = velk_cut_state(cut, gl_WorkGroupID.x);
        // The same for the whole group.
        uint count = velk_culling.data[state + VELK_PART_RAY_COUNT];
        if (count == 0u || velk_culling.data[state + VELK_PART_WIDE] != 0u) return;
        g_table = velk_cut_table(cut, true) + velk_culling.data[state + VELK_PART_TABLE_FIRST];
        velk_lbvh_collapse(velk_cut_tree_nodes(count), lane, 64u);
        if (lane == 0u) velk_culling.data[state + VELK_PART_WIDE] = 1u;
        return;
    }
    // 1: a group a queued list: one its scan left kRaySortMax entries or fewer, sorted and built
    // as a partition's own group builds such a list.
    if (pc.mode == 1u) {
        velk_large_words();
        if (gl_WorkGroupID.x >= velk_culling.data[g_large + VELK_CUT_LARGE_LISTS]) return;
        uint list = velk_large_list_word(gl_WorkGroupID.x);
        if (velk_culling.data[list + VELK_CUT_LARGE_LIST_SMALL] == 0u) return;
        g_table = velk_culling.data[list + VELK_CUT_LARGE_LIST_TABLE];
        velk_build_short(velk_culling.data[list + VELK_CUT_LARGE_LIST_STATE], velk_culling.data[list + VELK_CUT_LARGE_LIST_COUNT], lane);
        return;
    }
    if (gl_WorkGroupID.x >= velk_culling.data[cut + VELK_CUT_PARTITIONS]) return;
    uint state = velk_cut_state(cut, gl_WorkGroupID.x);
    // The same for the whole group.
    if (velk_culling.data[state + VELK_PART_CHOOSING] == 0u) return;
    uint records_count = velk_culling.data[state + VELK_PART_COUNT];
    // Chosen again for the camera only, as many records as it had, each the same as the old one
    // in its place in order and taken by rays alike (instance_cut_choose_src): its old pages,
    // tree and ray list stay, as when it keeps its records, the new pages it took going free at
    // the sweep.
    {
        uint old = velk_culling.data[state + VELK_PART_OLD_COUNT];
        bool keep = velk_culling.data[state + VELK_PART_MOVED_ONLY] != 0u && old != 0u && old == records_count
                 && velk_culling.data[state + VELK_PART_DIFFER] == 0u;
        barrier();
        if (keep) {
            if (lane == 0u) {
                uint pages = velk_cut_pages(old);
                uint from = velk_cut_table(cut, false) + velk_culling.data[state + VELK_PART_LAST_TABLE_FIRST];
                uint to = velk_cut_table(cut, true) + velk_culling.data[state + VELK_PART_TABLE_FIRST];
                for (uint p = 0u; p < pages; ++p) velk_culling.data[to + p] = velk_culling.data[from + p];
                velk_culling.data[state + VELK_PART_RAY_COUNT] = velk_culling.data[state + VELK_PART_OLD_RAY_COUNT];
                velk_culling.data[state + VELK_PART_OLD_COUNT] = 0u;
                velk_culling.data[state + VELK_PART_CHOOSING] = 0u;
                atomicAdd(velk_culling.data[cut + VELK_CUT_UNCHANGED], 1u);
                atomicAdd(velk_culling.data[cut + VELK_CUT_KEPT_AGAIN], 1u);
            }
            return;
        }
    }
    g_table = velk_cut_table(cut, true) + velk_culling.data[state + VELK_PART_TABLE_FIRST];

    // More records than kRayQueueFrom, when the queue of long lists has room: scanned, sorted and built
    // over many work groups instead (instance_cut_scan_src, instance_cut_large_src).
    if (records_count > kRayQueueFrom && velk_large_take(state, records_count, lane)) {
        if (lane == 0u) {
            atomicAdd(velk_culling.data[cut + VELK_CUT_QUEUED_BUILT], 1u);
            atomicAdd(velk_culling.data[cut + VELK_CUT_QUEUED_RECORDS], records_count);
        }
        return;
    }
    uint count = velk_scan_list(state, records_count, lane);
    if (lane == 0u && records_count != 0u) {
        uint built = count > kSortMax ? VELK_CUT_PAGED_BUILT : VELK_CUT_SHORT_BUILT;
        atomicAdd(velk_culling.data[cut + built], 1u);
        atomicAdd(velk_culling.data[cut + built + 1u], records_count);
    }
    // Where they are, those without a box last and left out of the leaves: sorted in the group's
    // memory as far as it holds them, past that in the partition's node pages.
    if (count > kSortMax) {
        velk_sort_ray_list_large(count, lane);
        velk_build_tree(state, count, s_bounded, true, lane);
        return;
    }
    velk_build_short(state, count, lane);
}
