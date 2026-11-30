#version 450
// Coherent: a tree's bottom-up build hands each node's boxes from one work group to another
// through its visit count (mode 9).
#define VELK_CULLING_COHERENT
#include "velk.glsl"

layout(local_size_x = 256) in;

struct CullInstance {
    mat4 world_matrix;
    vec4 offset;
    vec4 size;
    vec4 color;
    uvec4 params;
};

layout(set = 1, binding = 3, scalar) readonly buffer CullInstances { CullInstance data[]; } cull_instances;
// The clusters' triangle trees and their ray headers, for a cluster's box (velk_cut_record_box).
layout(set = 1, binding = 12, std430) readonly buffer LodNodes { uint data[]; } lod_nodes;
layout(set = 1, binding = 13, std430) readonly buffer ClusterWords { uint data[]; } cluster_words;

layout(push_constant) uniform PC {
    uint cut_word;
    uint instances_base;
    uint items_word;
    float pad;
    uint mode;    // which pass: see main
    uint shift;   // the digit's lowest bit, in the passes over digits
    uint source;  // the scratch buffer the pass reads, 0 or 1; it writes the other. In the tree's
                  // passes, the try: 0, or 1 for the balanced tree built again
} pc;
#velk_include VELK_CUT_GLSL
#velk_include VELK_CUT_BOX_GLSL
#velk_include VELK_SORT_GLSL
#velk_include VELK_RAY_ENTRY_GLSL
#velk_include VELK_LBVH_GLSL
#velk_include VELK_CUT_TREE_NODES_GLSL

// A list's tree by clustering in two levels (modes 12 and 13): chunks of 256 of its sorted leaves,
// each clustered by a group of its own (velk_chunk_ploc) down to a few clusters, then what all
// the chunks left clustered into one by one group the list, so that merges there cross chunks.
// All in shared memory: a cluster a thread, its reference, box and height in one list rewritten
// in place each round, the cluster each found, and a scan.
#define VELK_CHUNK_LEAVES 256u
#define VELK_CHUNK_RADIUS 8u
// What a chunk leaves for the top: each cluster's reference, box and height, 8 words each, in the
// list's parent-link words (which the radix build of modes 8 to 10 uses instead).
#define VELK_CHUNK_WORDS 8u
shared uint s_c_ref[VELK_CHUNK_LEAVES];
shared float s_c_box[VELK_CHUNK_LEAVES * 6u];
shared uint s_c_height[VELK_CHUNK_LEAVES];
shared uint s_c_found[VELK_CHUNK_LEAVES];
shared uint s_c_scan[VELK_CHUNK_LEAVES];

float velk_chunk_area(vec3 lo, vec3 hi)
{
    vec3 d = max(hi - lo, vec3(0.0));
    return d.x * d.y + d.y * d.z + d.z * d.x;
}

vec3 velk_chunk_lo(uint at)
{
    return vec3(s_c_box[at * 6u], s_c_box[at * 6u + 1u], s_c_box[at * 6u + 2u]);
}

vec3 velk_chunk_hi(uint at)
{
    return vec3(s_c_box[at * 6u + 3u], s_c_box[at * 6u + 4u], s_c_box[at * 6u + 5u]);
}

void velk_chunk_set(uint at, uint ref, vec3 lo, vec3 hi, uint height)
{
    s_c_ref[at] = ref;
    for (uint a = 0u; a < 3u; ++a) {
        s_c_box[at * 6u + a] = lo[a];
        s_c_box[at * 6u + 3u + a] = hi[a];
    }
    s_c_height[at] = height;
}

// How many clusters each chunk of a list of n leaves in `chunks` chunks leaves for the top to
// cluster together, so that merges cross chunks there: all chunks' fit the top's group, and their
// words (VELK_CHUNK_WORDS each) the list's words after its keys (three a leaf).
uint velk_chunk_keep(uint n, uint chunks)
{
    return max(1u, min(VELK_CHUNK_LEAVES / chunks, (3u * n) / (VELK_CHUNK_WORDS * chunks)));
}

// The clusters velk_chunk_ploc left.
uint g_chunk_left = 0u;

// The sum of `value` over this thread and those before it, by all 256 threads at once; the sum
// over all of them is then in s_c_scan's last word. All threads call it.
uint velk_chunk_scan(uint value, uint lane)
{
    s_c_scan[lane] = value;
    memoryBarrierShared();
    barrier();
    for (uint step = 1u; step < VELK_CHUNK_LEAVES; step <<= 1u) {
        uint add = lane >= step ? s_c_scan[lane - step] : 0u;
        barrier();
        s_c_scan[lane] += add;
        memoryBarrierShared();
        barrier();
    }
    return s_c_scan[lane];
}

// Clusters the m clusters in the shared list (m at most VELK_CHUNK_LEAVES, a thread each) down to
// `keep` or fewer: each round, each cluster finds the one within VELK_CHUNK_RADIUS places whose
// box with its own has the least surface area, by (area, lower place, higher place); each pair
// that find each other become a node, made by the first, at node_base and up in the order they
// are made; what is left, in order, is the next round's list, in the same place. Returns 0 when
// it is done (g_chunk_left clusters left, from place 0), or 2 when a round merged nothing. All 256
// threads call it.
uint velk_chunk_ploc(uint m, uint node_base, uint lane, uint keep)
{
    uint made_before = 0u;
    g_chunk_left = m;
    for (uint round = 0u; round < VELK_CHUNK_LEAVES && m > keep; ++round) {
        if (lane < m) {
            uint j = lane;
            vec3 alo = velk_chunk_lo(j);
            vec3 ahi = velk_chunk_hi(j);
            float best = 3.4e38;
            uint found = j;
            uint first = j > VELK_CHUNK_RADIUS ? j - VELK_CHUNK_RADIUS : 0u;
            uint last = min(j + VELK_CHUNK_RADIUS, m - 1u);
            for (uint k = first; k <= last; ++k) {
                if (k == j) continue;
                float area = velk_chunk_area(min(alo, velk_chunk_lo(k)), max(ahi, velk_chunk_hi(k)));
                uvec2 pk = uvec2(min(j, k), max(j, k));
                uvec2 pf = uvec2(min(j, found), max(j, found));
                if (area < best || (area == best && (pk.x < pf.x || (pk.x == pf.x && pk.y < pf.y)))) {
                    best = area;
                    found = k;
                }
            }
            s_c_found[j] = found;
        }
        memoryBarrierShared();
        barrier();
        // The pairs that find each other, in order, of which the first m - keep merge, so that
        // exactly `keep` are left at the end (a merge leaves one fewer); each merging pair's first
        // marks that it does, for its second.
        bool pair = false;
        uint other = 0u;
        if (lane < m) {
            other = s_c_found[lane];
            pair = other != lane && s_c_found[other] == lane;
        }
        uint first_of_pair = pair && lane < other ? 1u : 0u;
        uint rank = velk_chunk_scan(first_of_pair, lane) - first_of_pair;
        uint allowed = m - keep;
        bool merges = first_of_pair != 0u && rank < allowed;
        s_c_found[lane] = merges ? 0xFFFFFFFFu : (lane < m ? s_c_found[lane] : 0u);
        memoryBarrierShared();
        barrier();
        bool merged_into = pair && lane > other && s_c_found[other] == 0xFFFFFFFFu;
        // What each place leaves in the next list (low 16 bits) and the nodes it makes (high),
        // then their places.
        uint mine = lane < m && !merged_into ? 1u | (merges ? 0x10000u : 0u) : 0u;
        uint at = velk_chunk_scan(mine, lane) - mine;
        uint total = s_c_scan[VELK_CHUNK_LEAVES - 1u];
        // All a writer needs from the list as it is, read before anyone writes the new one over it.
        uint place = at & 0xFFFFu;
        uint ref = 0u;
        vec3 lo = vec3(0.0);
        vec3 hi = vec3(0.0);
        uint height = 0u;
        if (mine != 0u) {
            ref = s_c_ref[lane];
            lo = velk_chunk_lo(lane);
            hi = velk_chunk_hi(lane);
            height = s_c_height[lane];
            if (merges) {
                uint index = node_base + made_before + (at >> 16u);
                uint node = velk_lbvh_node_word(index);
                vec3 rlo = velk_chunk_lo(other);
                vec3 rhi = velk_chunk_hi(other);
                height = max(height, s_c_height[other]) + 1u;
                velk_store_box(node + VELK_CUT_NODE_LEFT_MIN, lo, hi);
                velk_store_box(node + VELK_CUT_NODE_RIGHT_MIN, rlo, rhi);
                velk_culling.data[node + VELK_CUT_NODE_LEFT_REF] = ref;
                velk_culling.data[node + VELK_CUT_NODE_RIGHT_REF] = s_c_ref[other];
                velk_culling.data[node + VELK_CUT_NODE_LEVEL] = height;
                velk_culling.data[node + VELK_CUT_NODE_ROOT] = 0u;
                ref = velk_lbvh_node_ref(index);
                lo = min(lo, rlo);
                hi = max(hi, rhi);
            }
        }
        barrier();
        if (mine != 0u) velk_chunk_set(place, ref, lo, hi, height);
        memoryBarrierBuffer();
        memoryBarrierShared();
        barrier();
        uint made = total >> 16u;
        if (made == 0u) return 2u;
        made_before += made;
        m = total & 0xFFFFu;
        g_chunk_left = m;
    }
    return m <= max(keep, 1u) ? 0u : 2u;
}
#velk_include VELK_CUT_LARGE_QUEUE_GLSL

shared uint s_digits[256];
shared uint s_bounded_here;

// The list this work group's block is of: its queue place's word, the block's first entry in the
// list, and the list's count of entries; false for a block of no list, or of a list its scan left
// kRayQueueFrom entries or fewer, which instance_cut_tree_src sorts and builds instead. A list's
// blocks were taken for its records, so its last ones may hold no entry.
bool velk_large_block(out uint list, out uint first, out uint count)
{
    count = 0u;
    if (!velk_large_block_slot(list, first)) return false;
    if (velk_culling.data[list + VELK_CUT_LARGE_LIST_SMALL] != 0u) return false;
    count = velk_culling.data[list + VELK_CUT_LARGE_LIST_COUNT];
    return true;
}

// The word of entry `i` of the list whose page table is at word `table`.
uint velk_large_entry_word(uint table, uint i)
{
    return velk_cut_ray_word(pc.cut_word, velk_cut_place(table, i));
}

// Word `w` of the list's scratch, in its partition's node pages: two buffers of (code, place in
// the list) pairs, as velk_sort_ray_list_large has them.
uint velk_large_scratch(uint table, uint w)
{
    return velk_cut_node_word(pc.cut_word, velk_cut_node_place(table, w / VELK_CUT_WIDE_WORDS)) + w % VELK_CUT_WIDE_WORDS;
}

// The tree of a queued list, built once it is sorted, the same tree velk_lbvh_build_bounded
// builds: its leaves of four, its internal nodes and all its nodes; and, in the digit counts of
// its blocks, which the sort is done with, each leaf's key, each leaf's and internal node's
// parent (its index times two, plus one for a right child) and each internal node's visits.
uint g_n = 0u;
uint g_internal = 0u;
uint g_node_count = 0u;
uint g_keys = 0u;
uint g_parent_leaf = 0u;
uint g_parent_node = 0u;
uint g_visit = 0u;

void velk_large_tree(uint list, uint count)
{
    g_table = velk_culling.data[list + VELK_CUT_LARGE_LIST_TABLE];
    g_leaf_records = velk_culling.data[list + VELK_CUT_LARGE_LIST_BOUNDED];
    g_n = (g_leaf_records + 3u) / 4u;
    g_internal = g_n > 1u ? g_n - 1u : 1u;
    g_node_count = velk_cut_tree_nodes(count);
    g_keys = g_counts_word + velk_culling.data[list + VELK_CUT_LARGE_LIST_FIRST_BLOCK] * 256u;
    g_parent_leaf = g_keys + g_n;
    g_parent_node = g_parent_leaf + g_n;
    g_visit = g_parent_node + g_internal;
    g_lbvh_balanced = velk_culling.data[list + VELK_CUT_LARGE_LIST_RETRY] != 0u;
}

uint velk_lbvh_key(uint g)
{
    return velk_culling.data[g_keys + g];
}

void main()
{
    uint lane = gl_LocalInvocationIndex;
    velk_large_words();
    // 10: a group a list, one thread: the tree's root, or the balanced tree to build again when
    // the sorted one is deeper than velk_lbvh_build_bounded allows; a tree of one node whole.
    if (pc.mode == 10u) {
        if (lane != 0u || gl_WorkGroupID.x >= velk_culling.data[g_large + VELK_CUT_LARGE_LISTS]) return;
        uint list = velk_large_list_word(gl_WorkGroupID.x);
        if (velk_culling.data[list + VELK_CUT_LARGE_LIST_SMALL] != 0u) return;
        velk_large_tree(list, velk_culling.data[list + VELK_CUT_LARGE_LIST_COUNT]);
        uint state = velk_culling.data[list + VELK_CUT_LARGE_LIST_STATE];
        uint root = velk_lbvh_node_word(g_node_count - 1u);
        if (g_n < 2u) {
            if (pc.source != 0u) return;
            vec3 lo = vec3(1e30);
            vec3 hi = vec3(-1e30);
            uint left = 0xFFFFFFFFu;
            if (g_n == 1u) {
                left = velk_lbvh_leaf_ref(0u);
                velk_lbvh_leaf_box(left, lo, hi);
            }
            velk_store_box(root + VELK_CUT_NODE_LEFT_MIN, lo, hi);
            velk_store_box(root + VELK_CUT_NODE_RIGHT_MIN, vec3(1e30), vec3(-1e30));
            velk_culling.data[root + VELK_CUT_NODE_LEFT_REF] = left;
            velk_culling.data[root + VELK_CUT_NODE_RIGHT_REF] = 0xFFFFFFFFu;
            velk_culling.data[root + VELK_CUT_NODE_LEVEL] = 1u;
            velk_culling.data[root + VELK_CUT_NODE_ROOT] = 1u;
            velk_culling.data[state + VELK_PART_ROOT] = velk_lbvh_node_ref(g_node_count - 1u);
            velk_culling.data[state + VELK_PART_BALANCED] = 0u;
            velk_culling.data[state + VELK_PART_WIDE] = 0u;
            return;
        }
        if (pc.source != 0u && !g_lbvh_balanced) return;
        if (pc.source == 0u) {
            // As velk_lbvh_build's rounds: a root not done in 72 of them has no height.
            uint height = velk_culling.data[root + VELK_CUT_NODE_LEVEL];
            uint tried = height > 72u ? 0u : height;
            uint most = uint(findMSB(g_n - 1u)) + 1u + 16u;
            if (tried == 0u || tried > most) {
                velk_culling.data[list + VELK_CUT_LARGE_LIST_RETRY] = 1u;
                velk_culling.data[list + VELK_CUT_LARGE_LIST_TRIED] = tried;
                return;
            }
        }
        velk_culling.data[root + VELK_CUT_NODE_ROOT] = 1u;
        velk_culling.data[state + VELK_PART_ROOT] = velk_lbvh_node_ref(g_node_count - 1u);
        velk_culling.data[state + VELK_PART_BALANCED] = g_lbvh_balanced ? max(velk_culling.data[list + VELK_CUT_LARGE_LIST_TRIED], 1u) : 0u;
        velk_culling.data[state + VELK_PART_WIDE] = 0u;
        return;
    }
    // 12: a group a block, each a chunk of VELK_CHUNK_LEAVES of the list's sorted leaves: clustered
    // (velk_chunk_ploc) down to the list's `keep` clusters, its nodes at its own run of the list's
    // internal nodes, and the clusters left for mode 13. Their heights 0 when it did not finish.
    if (pc.mode == 12u) {
        uint list, first, count;
        if (!velk_large_block(list, first, count)) return;
        velk_large_tree(list, count);
        if (g_n < 2u || first >= g_n) return;
        uint c = min(VELK_CHUNK_LEAVES, g_n - first);
        uint chunk = first / VELK_CHUNK_LEAVES;
        if (lane < c) {
            uint ref = velk_lbvh_leaf_ref(first + lane);
            vec3 lo;
            vec3 hi;
            velk_lbvh_leaf_box(ref, lo, hi);
            velk_chunk_set(lane, ref, lo, hi, 0u);
        }
        memoryBarrierShared();
        barrier();
        // Each chunk clusters down to `keep`, which the top then clusters together; a full chunk
        // makes VELK_CHUNK_LEAVES - keep nodes, so that the chunks' runs follow each other.
        uint keep = velk_chunk_keep(g_n, (g_n + VELK_CHUNK_LEAVES - 1u) / VELK_CHUNK_LEAVES);
        uint left = min(keep, c);
        uint node_base = g_node_count - g_internal + chunk * (VELK_CHUNK_LEAVES - keep);
        uint done = velk_chunk_ploc(c, node_base, lane, left);
        if (lane < left) {
            uint at = g_parent_leaf + (chunk * keep + lane) * VELK_CHUNK_WORDS;
            uint b = lane;
            velk_culling.data[at] = s_c_ref[b];
            for (uint a = 0u; a < 6u; ++a) velk_culling.data[at + 1u + a] = floatBitsToUint(s_c_box[b * 6u + a]);
            // Its height plus one, so that 0 says the chunk did not finish.
            velk_culling.data[at + 7u] = done == 2u ? 0u : s_c_height[b] + 1u;
        }
        return;
    }
    // 13: a group a list: the clusters the chunks left (mode 12) clustered into the top of the tree, the
    // root last at node_count - 1; the nodes before the tree's cleared. Where a chunk did not
    // finish, the whole grew too deep, or the list has fewer than two leaves: a balanced tree.
    if (pc.mode == 13u) {
        if (gl_WorkGroupID.x >= velk_culling.data[g_large + VELK_CUT_LARGE_LISTS]) return;
        uint list = velk_large_list_word(gl_WorkGroupID.x);
        if (velk_culling.data[list + VELK_CUT_LARGE_LIST_SMALL] != 0u) return;
        velk_large_tree(list, velk_culling.data[list + VELK_CUT_LARGE_LIST_COUNT]);
        uint chunks = (g_n + VELK_CHUNK_LEAVES - 1u) / VELK_CHUNK_LEAVES;
        uint keep = chunks != 0u ? velk_chunk_keep(g_n, chunks) : 1u;
        // What the chunks left: keep each, the last one's fewer where it is short.
        uint items = chunks == 0u ? 0u : (chunks - 1u) * keep + min(keep, g_n - (chunks - 1u) * VELK_CHUNK_LEAVES);
        bool whole = g_n >= 2u && chunks <= VELK_CHUNK_LEAVES && items <= VELK_CHUNK_LEAVES;
        if (whole) {
            for (uint s = lane; s + g_internal < g_node_count; s += 256u) {
                uint node = velk_lbvh_node_word(s);
                velk_store_box(node + VELK_CUT_NODE_LEFT_MIN, vec3(1e30), vec3(-1e30));
                velk_store_box(node + VELK_CUT_NODE_RIGHT_MIN, vec3(1e30), vec3(-1e30));
                velk_culling.data[node + VELK_CUT_NODE_LEFT_REF] = 0xFFFFFFFFu;
                velk_culling.data[node + VELK_CUT_NODE_RIGHT_REF] = 0xFFFFFFFFu;
                velk_culling.data[node + VELK_CUT_NODE_LEVEL] = 0u;
                velk_culling.data[node + VELK_CUT_NODE_ROOT] = 0u;
            }
            if (lane < items) {
                uint at = g_parent_leaf + lane * VELK_CHUNK_WORDS;
                uint height = velk_culling.data[at + 7u];
                if (height == 0u) whole = false;
                vec3 lo = vec3(uintBitsToFloat(velk_culling.data[at + 1u]), uintBitsToFloat(velk_culling.data[at + 2u]),
                               uintBitsToFloat(velk_culling.data[at + 3u]));
                vec3 hi = vec3(uintBitsToFloat(velk_culling.data[at + 4u]), uintBitsToFloat(velk_culling.data[at + 5u]),
                               uintBitsToFloat(velk_culling.data[at + 6u]));
                velk_chunk_set(lane, velk_culling.data[at], lo, hi, height == 0u ? 0u : height - 1u);
            }
            // Whether every chunk finished, the same for every thread.
            s_c_scan[lane] = whole ? 0u : 1u;
            memoryBarrierShared();
            barrier();
            for (uint t = 0u; t < items; ++t) whole = whole && s_c_scan[t] == 0u;
            barrier();
        }
        uint height = 0u;
        if (whole) {
            // The chunks' nodes take the first n - items internal ones; the top the rest.
            uint done = items == 1u ? 0u : velk_chunk_ploc(items, g_node_count - g_internal + (g_n - items), lane, 1u);
            if (done != 2u) height = s_c_height[0];
        }
        uint most = (g_n > 1u ? uint(findMSB(g_n - 1u)) + 1u : 1u) + 16u;
        bool balanced = !whole || height == 0u || height > most;
        if (balanced) velk_lbvh_build_bounded(g_node_count, g_n, lane, 256u, true);
        memoryBarrierBuffer();
        barrier();
        if (lane == 0u) {
            uint state = velk_culling.data[list + VELK_CUT_LARGE_LIST_STATE];
            if (!balanced) velk_culling.data[velk_lbvh_node_word(g_node_count - 1u) + VELK_CUT_NODE_ROOT] = 1u;
            velk_culling.data[state + VELK_PART_ROOT] = velk_lbvh_node_ref(g_node_count - 1u);
            velk_culling.data[state + VELK_PART_BALANCED] = balanced ? max(height, 1u) : 0u;
            velk_culling.data[state + VELK_PART_WIDE] = 0u;
        }
        return;
    }
    // 0: the group counts of the passes, from what was queued.
    if (pc.mode == 0u) {
        if (lane != 0u) return;
        uint lists = velk_culling.data[g_large + VELK_CUT_LARGE_LISTS];
        uint blocks = min(velk_culling.data[g_large + VELK_CUT_LARGE_BLOCKS], velk_culling.data[g_large + VELK_CUT_LARGE_CAP]);
        velk_culling.data[g_large + VELK_CUT_LARGE_LIST_GROUPS] = lists;
        velk_culling.data[g_large + VELK_CUT_LARGE_BLOCK_GROUPS] = blocks;
        return;
    }
    // 3: a group a list, a thread a digit: where each block's entries of each digit go, the
    // counts before them, digit then block.
    if (pc.mode == 3u) {
        if (gl_WorkGroupID.x >= velk_culling.data[g_large + VELK_CUT_LARGE_LISTS]) return;
        uint list = velk_large_list_word(gl_WorkGroupID.x);
        if (velk_culling.data[list + VELK_CUT_LARGE_LIST_SMALL] != 0u) return;
        uint count = velk_culling.data[list + VELK_CUT_LARGE_LIST_COUNT];
        uint first_block = velk_culling.data[list + VELK_CUT_LARGE_LIST_FIRST_BLOCK];
        uint blocks = (count + VELK_CUT_LARGE_BLOCK_ENTRIES - 1u) / VELK_CUT_LARGE_BLOCK_ENTRIES;
        uint total = 0u;
        for (uint b = 0u; b < blocks; ++b) total += velk_culling.data[g_counts_word + (first_block + b) * 256u + lane];
        s_digits[lane] = total;
        memoryBarrierShared();
        barrier();
        uint before = 0u;
        for (uint d = 0u; d < lane; ++d) before += s_digits[d];
        for (uint b = 0u; b < blocks; ++b) {
            uint at = g_counts_word + (first_block + b) * 256u + lane;
            uint n = velk_culling.data[at];
            velk_culling.data[at] = before;
            before += n;
        }
        return;
    }
    // The rest: a group a block, a thread an entry of it.
    uint list, first, count;
    if (!velk_large_block(list, first, count)) return;
    uint table = velk_culling.data[list + VELK_CUT_LARGE_LIST_TABLE];
    uint i = first + lane;
    // The list's tree, as velk_lbvh_build_bounded builds it, a thread a leaf or a node of it, of
    // which no list has more than entries; with `source` 1 only for those whose sorted tree was
    // too deep, built again balanced.
    if (pc.mode >= 7u && pc.mode <= 9u) {
        velk_large_tree(list, count);
        if (pc.source != 0u && !g_lbvh_balanced) return;
        // 7: each leaf's key, the code of its last entry with a box, as velk_lbvh_key's.
        if (pc.mode == 7u) {
            if (g_n < 2u || i >= g_n) return;
            vec3 lo = velk_load_vec3(list + VELK_CUT_LARGE_LIST_LO);
            vec3 hi = velk_load_vec3(list + VELK_CUT_LARGE_LIST_HI);
            float extent = max(max(hi.x - lo.x, hi.y - lo.y), hi.z - lo.z);
            uint entry = velk_large_entry_word(table, min(i * 4u + 3u, max(g_leaf_records, 1u) - 1u));
            velk_culling.data[g_keys + i] = velk_ray_entry_code(entry, lo, hi, extent);
            return;
        }
        // 8: the nodes before the tree's cleared; each internal node's children, its height and
        // root mark cleared; each child's parent; each internal node's visits none.
        if (pc.mode == 8u) {
            if (i < g_node_count - g_internal) {
                uint node = velk_lbvh_node_word(i);
                velk_store_box(node + VELK_CUT_NODE_LEFT_MIN, vec3(1e30), vec3(-1e30));
                velk_store_box(node + VELK_CUT_NODE_RIGHT_MIN, vec3(1e30), vec3(-1e30));
                velk_culling.data[node + VELK_CUT_NODE_LEFT_REF] = 0xFFFFFFFFu;
                velk_culling.data[node + VELK_CUT_NODE_RIGHT_REF] = 0xFFFFFFFFu;
                velk_culling.data[node + VELK_CUT_NODE_LEVEL] = 0u;
                velk_culling.data[node + VELK_CUT_NODE_ROOT] = 0u;
            }
            if (g_n < 2u || i >= g_internal) return;
            uint node = velk_lbvh_node_word(g_node_count - 1u - i);
            uint l;
            uint r;
            velk_lbvh_children(int(i), int(g_n), l, r);
            bool left_leaf = (l & 0x80000000u) != 0u;
            bool right_leaf = (r & 0x80000000u) != 0u;
            velk_culling.data[node + VELK_CUT_NODE_LEFT_REF] = left_leaf ? velk_lbvh_leaf_ref(l & 0x7FFFFFFFu) : velk_lbvh_node_ref(g_node_count - 1u - l);
            velk_culling.data[node + VELK_CUT_NODE_RIGHT_REF] = right_leaf ? velk_lbvh_leaf_ref(r & 0x7FFFFFFFu) : velk_lbvh_node_ref(g_node_count - 1u - r);
            velk_culling.data[node + VELK_CUT_NODE_LEVEL] = 0u;
            velk_culling.data[node + VELK_CUT_NODE_ROOT] = 0u;
            velk_culling.data[(left_leaf ? g_parent_leaf : g_parent_node) + (l & 0x7FFFFFFFu)] = i << 1u;
            velk_culling.data[(right_leaf ? g_parent_leaf : g_parent_node) + (r & 0x7FFFFFFFu)] = (i << 1u) | 1u;
            velk_culling.data[g_visit + i] = 0u;
            return;
        }
        // 9: from each leaf up: its box into its parent's side, made seen at the device's scope
        // before its parent's visit count is added to; the second to come to a node goes on with
        // both sides, which the first's count makes seen to it, its height and its box. No thread
        // waits for another, and a tree has fewer than 128 levels below its root.
        if (g_n < 2u || i >= g_n) return;
        vec3 lo, hi;
        velk_lbvh_leaf_box(velk_lbvh_leaf_ref(i), lo, hi);
        uint link = velk_culling.data[g_parent_leaf + i];
        for (uint up = 0u; up < 128u; ++up) {
            uint p = link >> 1u;
            if (p >= g_internal) return;
            uint node = velk_lbvh_node_word(g_node_count - 1u - p);
            velk_store_box(node + VELK_CUT_NODE_LEFT_MIN + (link & 1u) * (VELK_CUT_NODE_RIGHT_MIN - VELK_CUT_NODE_LEFT_MIN), lo, hi);
            memoryBarrierBuffer();
            if (atomicAdd(velk_culling.data[g_visit + p], 1u) == 0u) return;
            memoryBarrierBuffer();
            uint height = 0u;
            for (uint k = 0u; k < 2u; ++k) {
                uint ref = velk_culling.data[node + VELK_CUT_NODE_LEFT_REF + k];
                if (velk_lbvh_is_node(ref)) height = max(height, velk_culling.data[velk_lbvh_ref_word(ref) + VELK_CUT_NODE_LEVEL]);
            }
            velk_culling.data[node + VELK_CUT_NODE_LEVEL] = height + 1u;
            lo = min(velk_load_vec3(node + VELK_CUT_NODE_LEFT_MIN), velk_load_vec3(node + VELK_CUT_NODE_RIGHT_MIN));
            hi = max(velk_load_vec3(node + VELK_CUT_NODE_LEFT_MAX), velk_load_vec3(node + VELK_CUT_NODE_RIGHT_MAX));
            if (p == 0u) return;
            link = velk_culling.data[g_parent_node + p];
        }
        return;
    }
    bool here = i < count;
    // 1: each entry's code and place, in buffer 0, and the count of those with a box.
    if (pc.mode == 1u) {
        if (lane == 0u) s_bounded_here = 0u;
        memoryBarrierShared();
        barrier();
        if (here) {
            vec3 lo = velk_load_vec3(list + VELK_CUT_LARGE_LIST_LO);
            vec3 hi = velk_load_vec3(list + VELK_CUT_LARGE_LIST_HI);
            float extent = max(max(hi.x - lo.x, hi.y - lo.y), hi.z - lo.z);
            uint code = velk_ray_entry_code(velk_large_entry_word(table, i), lo, hi, extent);
            if (code != 0xFFFFFFFFu) atomicAdd(s_bounded_here, 1u);
            velk_culling.data[velk_large_scratch(table, 2u * i)] = code;
            velk_culling.data[velk_large_scratch(table, 2u * i + 1u)] = i;
        }
        memoryBarrierShared();
        barrier();
        if (lane == 0u && s_bounded_here != 0u) atomicAdd(velk_culling.data[list + VELK_CUT_LARGE_LIST_BOUNDED], s_bounded_here);
        return;
    }
    uint from = pc.source * 2u * count;
    uint to = (1u - pc.source) * 2u * count;
    uint block_counts = g_counts_word + gl_WorkGroupID.x * 256u;
    // 2: the block's count of each digit.
    if (pc.mode == 2u) {
        s_digits[lane] = 0u;
        memoryBarrierShared();
        barrier();
        if (here) atomicAdd(s_digits[(velk_culling.data[velk_large_scratch(table, from + 2u * i)] >> pc.shift) & 255u], 1u);
        memoryBarrierShared();
        barrier();
        velk_culling.data[block_counts + lane] = s_digits[lane];
        return;
    }
    // 4: each entry to its place in the other buffer: its digit's place for its block (mode 3),
    // and after the block's entries of that digit before it, which keeps their order.
    if (pc.mode == 4u) {
        uint code = here ? velk_culling.data[velk_large_scratch(table, from + 2u * i)] : 0u;
        uint digit = (code >> pc.shift) & 255u;
        s_digits[lane] = here ? digit : 0xFFFFFFFFu;
        memoryBarrierShared();
        barrier();
        if (!here) return;
        uint rank = 0u;
        for (uint j = 0u; j < lane; ++j) rank += s_digits[j] == digit ? 1u : 0u;
        uint dst = velk_culling.data[block_counts + digit] + rank;
        velk_culling.data[velk_large_scratch(table, to + 2u * dst)] = code;
        velk_culling.data[velk_large_scratch(table, to + 2u * dst + 1u)] = velk_culling.data[velk_large_scratch(table, from + 2u * i + 1u)];
        return;
    }
    if (!here) return;
    // 5: each place's record in the new order, into the other buffer before any entry is written
    // again.
    if (pc.mode == 5u) {
        uint place = velk_culling.data[velk_large_scratch(table, from + 2u * i + 1u)];
        velk_culling.data[velk_large_scratch(table, to + i)] = velk_culling.data[velk_large_entry_word(table, place) + VELK_CUT_RAY_INDEX];
        return;
    }
    // 6: the entries in their new order.
    if (pc.mode == 6u) {
        velk_write_ray_entry(velk_large_entry_word(table, i), velk_culling.data[velk_large_scratch(table, to + i)]);
    }
}
