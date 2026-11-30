bool g_lbvh_balanced = false;
uint velk_lbvh_key(uint g);
uint velk_lbvh_leaf_ref(uint g);
void velk_lbvh_leaf_box(uint ref, out vec3 lo, out vec3 hi);
uint velk_lbvh_node_word(uint i);
uint velk_lbvh_node_ref(uint i);
uint velk_lbvh_ref_word(uint ref);
void velk_store_box(uint at, vec3 lo, vec3 hi);
vec3 velk_load_vec3(uint at);

// Whether a reference names a node, not a leaf or nothing.
bool velk_lbvh_is_node(uint ref)
{
    return ref != 0xFFFFFFFFu && (ref & 0x80000000u) == 0u;
}

// How many leading bits the keys of leaves i and j of n share; -1 past either end. Keys alike
// go on by their places.
int velk_lbvh_delta(int i, int j, int n)
{
    if (j < 0 || j >= n) return -1;
    uint a = g_lbvh_balanced ? uint(i) : velk_lbvh_key(uint(i));
    uint b = g_lbvh_balanced ? uint(j) : velk_lbvh_key(uint(j));
    if (a != b) return 31 - findMSB(a ^ b);
    return 63 - findMSB(uint(i ^ j));
}

// The children of internal node i (0 the root) of the radix tree over n leaves, n at least 2:
// a leaf as 0x80000000 and its place, else an internal node.
void velk_lbvh_children(int i, int n, out uint left, out uint right)
{
    int d = velk_lbvh_delta(i, i + 1, n) - velk_lbvh_delta(i, i - 1, n) >= 0 ? 1 : -1;
    // The other end of its range: past it the shared prefix is no longer than toward i - d.
    int dmin = velk_lbvh_delta(i, i - d, n);
    int lmax = 2;
    for (uint k = 0u; k < 30u && velk_lbvh_delta(i, i + lmax * d, n) > dmin; ++k) lmax *= 2;
    int l = 0;
    for (int t = lmax / 2; t >= 1; t /= 2) {
        if (velk_lbvh_delta(i, i + (l + t) * d, n) > dmin) l += t;
    }
    int j = i + l * d;
    // Where the range splits: the last leaf that shares more than the range does with i.
    int dnode = velk_lbvh_delta(i, j, n);
    int s = 0;
    int div = 2;
    for (uint k = 0u; k < 32u; ++k) {
        int t = (l + div - 1) / div;
        if (velk_lbvh_delta(i, i + (s + t) * d, n) > dnode) s += t;
        if (t <= 1) break;
        div *= 2;
    }
    int split = i + s * d + min(d, 0);
    left = min(i, j) == split ? 0x80000000u | uint(split) : uint(split);
    right = max(i, j) == split + 1 ? 0x80000000u | uint(split + 1) : uint(split + 1);
}

// Builds the radix tree over the `n` leaves into the tree's `node_count` nodes
// (velk_lbvh_node_word, kCutNodeWords each): internal node i at node_count - 1 - i, the root
// last, the nodes before the tree's cleared; then each node's boxes from its children's, from
// the bottom up, a round a level, and its height (VELK_CUT_NODE_LEVEL, 1 over leaves only).
// Returns the root's height, 0 when it did not finish. All `lanes` threads of the work group
// call it.
uint velk_lbvh_build(uint node_count, uint n, uint lane, uint lanes)
{
    uint internal = n > 1u ? n - 1u : 1u;
    for (uint s = lane; s + internal < node_count; s += lanes) {
        uint node = velk_lbvh_node_word(s);
        velk_store_box(node + VELK_CUT_NODE_LEFT_MIN, vec3(1e30), vec3(-1e30));
        velk_store_box(node + VELK_CUT_NODE_RIGHT_MIN, vec3(1e30), vec3(-1e30));
        velk_culling.data[node + VELK_CUT_NODE_LEFT_REF] = 0xFFFFFFFFu;
        velk_culling.data[node + VELK_CUT_NODE_RIGHT_REF] = 0xFFFFFFFFu;
        velk_culling.data[node + VELK_CUT_NODE_LEVEL] = 0u;
        velk_culling.data[node + VELK_CUT_NODE_ROOT] = 0u;
    }
    // Each internal node's children. Until the boxes are done, ROOT holds the round a node was
    // done in, plus one.
    for (uint i = lane; i < internal; i += lanes) {
        uint node = velk_lbvh_node_word(node_count - 1u - i);
        uint left = 0xFFFFFFFFu;
        uint right = 0xFFFFFFFFu;
        if (n >= 2u) {
            uint l;
            uint r;
            velk_lbvh_children(int(i), int(n), l, r);
            left = (l & 0x80000000u) != 0u ? velk_lbvh_leaf_ref(l & 0x7FFFFFFFu) : velk_lbvh_node_ref(node_count - 1u - l);
            right = (r & 0x80000000u) != 0u ? velk_lbvh_leaf_ref(r & 0x7FFFFFFFu) : velk_lbvh_node_ref(node_count - 1u - r);
        } else if (n == 1u) {
            left = velk_lbvh_leaf_ref(0u);
        }
        velk_culling.data[node + VELK_CUT_NODE_LEFT_REF] = left;
        velk_culling.data[node + VELK_CUT_NODE_RIGHT_REF] = right;
        velk_culling.data[node + VELK_CUT_NODE_LEVEL] = 0u;
        velk_culling.data[node + VELK_CUT_NODE_ROOT] = 0u;
    }
    memoryBarrierBuffer();
    barrier();
    // A node is done once its child nodes were done in an earlier round, whose boxes the
    // barrier since has made seen. The keys all differ, so the tree is at most 64 deep.
    uint root = velk_lbvh_node_word(node_count - 1u);
    for (uint round = 1u; round <= 72u; ++round) {
        for (uint i = lane; i < internal; i += lanes) {
            uint node = velk_lbvh_node_word(node_count - 1u - i);
            if (velk_culling.data[node + VELK_CUT_NODE_ROOT] != 0u) continue;
            uint height = 0u;
            bool ready = true;
            for (uint k = 0u; k < 2u; ++k) {
                uint ref = velk_culling.data[node + VELK_CUT_NODE_LEFT_REF + k];
                if (!velk_lbvh_is_node(ref)) continue;
                uint below = velk_lbvh_ref_word(ref);
                uint done = velk_culling.data[below + VELK_CUT_NODE_ROOT];
                if (done == 0u || done >= round) ready = false;
                height = max(height, velk_culling.data[below + VELK_CUT_NODE_LEVEL]);
            }
            if (!ready) continue;
            for (uint k = 0u; k < 2u; ++k) {
                uint ref = velk_culling.data[node + VELK_CUT_NODE_LEFT_REF + k];
                vec3 lo = vec3(1e30);
                vec3 hi = vec3(-1e30);
                if (ref == 0xFFFFFFFFu) {
                } else if ((ref & 0x80000000u) != 0u) {
                    velk_lbvh_leaf_box(ref, lo, hi);
                } else {
                    uint below = velk_lbvh_ref_word(ref);
                    lo = min(velk_load_vec3(below + VELK_CUT_NODE_LEFT_MIN), velk_load_vec3(below + VELK_CUT_NODE_RIGHT_MIN));
                    hi = max(velk_load_vec3(below + VELK_CUT_NODE_LEFT_MAX), velk_load_vec3(below + VELK_CUT_NODE_RIGHT_MAX));
                }
                velk_store_box(node + VELK_CUT_NODE_LEFT_MIN + k * (VELK_CUT_NODE_RIGHT_MIN - VELK_CUT_NODE_LEFT_MIN), lo, hi);
            }
            velk_culling.data[node + VELK_CUT_NODE_LEVEL] = height + 1u;
            velk_culling.data[node + VELK_CUT_NODE_ROOT] = round;
        }
        memoryBarrierBuffer();
        barrier();
        // Every thread reads whether the root is done before any thread goes on to the next
        // round, which may make it done: so all leave in the same round.
        const bool root_done = velk_culling.data[root + VELK_CUT_NODE_ROOT] != 0u;
        barrier();
        if (root_done) break;
    }
    uint height = velk_culling.data[root + VELK_CUT_NODE_ROOT] != 0u ? velk_culling.data[root + VELK_CUT_NODE_LEVEL] : 0u;
    memoryBarrierBuffer();
    barrier();
    for (uint i = lane; i < internal; i += lanes) {
        velk_culling.data[velk_lbvh_node_word(node_count - 1u - i) + VELK_CUT_NODE_ROOT] = i == 0u ? 1u : 0u;
    }
    memoryBarrierBuffer();
    barrier();
    return height;
}

#ifdef VELK_CUT_WIDE_WORDS
// The first of two words of a slot that neither a binary node (VELK_CUT_NODE_WORDS) nor a wide one
// (VELK_CUT_WIDE_HEIGHT is its last) holds: while a tree is collapsed, the slot at place k holds
// the k-th node word of the nodes to make wide in the first for an even round, in the second for
// an odd one.
#define VELK_LBVH_FRONTIER_WORD 29u
shared uint s_collapse_count[2];
void velk_lbvh_make_wide(uint node, uint next, uint node_count);

// Collapses the binary tree of `node_count` nodes, as built (its root last, every node's height
// in VELK_CUT_NODE_LEVEL), into nodes of up to four children (VELK_CUT_WIDE) in the same slots:
// each node at an even depth takes its children, and in place of each child node (at an odd
// depth) that node's children. A round a level of wide nodes from the root down: a round makes
// wide the nodes its list names and lists the nodes they take in's child nodes for the next. A
// node is listed once, by its one parent's parent, so a list has fewer entries than the tree has
// nodes. A node writes only its own slot past the binary node's words, then all of it, and reads
// only its own and the binary words of the nodes it takes in, which no node writes there, so no
// word is read while it is written. Every slot that is not a wide node gets height 0 and no
// references. All `lanes` threads of the work group call it, for the same tree.
void velk_lbvh_collapse(uint node_count, uint lane, uint lanes)
{
    for (uint i = lane; i < node_count; i += lanes) {
        uint node = velk_lbvh_node_word(i);
        for (uint k = 0u; k < 4u; ++k) velk_culling.data[node + VELK_CUT_WIDE_REFS + k] = 0xFFFFFFFFu;
        velk_culling.data[node + VELK_CUT_WIDE_HEIGHT] = 0u;
    }
    if (lane == 0u) {
        s_collapse_count[0] = node_count != 0u ? 1u : 0u;
        s_collapse_count[1] = 0u;
        if (node_count != 0u) {
            velk_culling.data[velk_lbvh_node_word(0u) + VELK_LBVH_FRONTIER_WORD] = velk_lbvh_node_word(node_count - 1u);
        }
    }
    memoryBarrierBuffer();
    memoryBarrierShared();
    barrier();
    for (uint round = 0u; round < 128u; ++round) {
        uint now = round & 1u;
        uint next = now ^ 1u;
        // The same for every thread: read before any thread empties it for the round after next.
        uint listed = min(s_collapse_count[now], node_count);
        barrier();
        if (listed == 0u) break;
        if (lane == 0u) s_collapse_count[now] = 0u;
        for (uint e = lane; e < listed; e += lanes) {
            uint node = velk_culling.data[velk_lbvh_node_word(e) + VELK_LBVH_FRONTIER_WORD + now];
            velk_lbvh_make_wide(node, next, node_count);
        }
        memoryBarrierBuffer();
        memoryBarrierShared();
        barrier();
    }
}

// Makes the binary node at word `node` wide, and lists the nodes below the ones it takes in in the
// collapse's list `next` (velk_lbvh_collapse), of fewer than `node_count`.
void velk_lbvh_make_wide(uint node, uint next, uint node_count)
{
    // Up to four children, from the binary node and the child nodes it takes in.
    uint refs[4] = uint[4](0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu);
    vec3 los[4] = vec3[4](vec3(3.4e38), vec3(3.4e38), vec3(3.4e38), vec3(3.4e38));
    vec3 his[4] = vec3[4](vec3(-3.4e38), vec3(-3.4e38), vec3(-3.4e38), vec3(-3.4e38));
    uint count = 0u;
    for (uint k = 0u; k < 2u; ++k) {
        uint ref = velk_culling.data[node + VELK_CUT_NODE_LEFT_REF + k];
        if (ref == 0xFFFFFFFFu) continue;
        uint side = k * (VELK_CUT_NODE_RIGHT_MIN - VELK_CUT_NODE_LEFT_MIN);
        if (!velk_lbvh_is_node(ref)) {
            refs[count] = ref;
            los[count] = velk_load_vec3(node + VELK_CUT_NODE_LEFT_MIN + side);
            his[count] = velk_load_vec3(node + VELK_CUT_NODE_LEFT_MAX + side);
            ++count;
            continue;
        }
        uint below = velk_lbvh_ref_word(ref);
        for (uint j = 0u; j < 2u; ++j) {
            uint inner = velk_culling.data[below + VELK_CUT_NODE_LEFT_REF + j];
            if (inner == 0xFFFFFFFFu) continue;
            uint inner_side = j * (VELK_CUT_NODE_RIGHT_MIN - VELK_CUT_NODE_LEFT_MIN);
            refs[count] = inner;
            los[count] = velk_load_vec3(below + VELK_CUT_NODE_LEFT_MIN + inner_side);
            his[count] = velk_load_vec3(below + VELK_CUT_NODE_LEFT_MAX + inner_side);
            ++count;
            if (velk_lbvh_is_node(inner)) {
                uint at = atomicAdd(s_collapse_count[next], 1u);
                if (at < node_count) velk_culling.data[velk_lbvh_node_word(at) + VELK_LBVH_FRONTIER_WORD + next] = velk_lbvh_ref_word(inner);
            }
        }
    }
    // Its height as a wide node: a binary height of 1 or 2 is 1, of 3 or 4 is 2.
    uint height = (velk_culling.data[node + VELK_CUT_NODE_LEVEL] + 1u) / 2u;
    for (uint k = 0u; k < 4u; ++k) {
        velk_culling.data[node + VELK_CUT_WIDE_MIN_X + k] = floatBitsToUint(los[k].x);
        velk_culling.data[node + VELK_CUT_WIDE_MAX_X + k] = floatBitsToUint(his[k].x);
        velk_culling.data[node + VELK_CUT_WIDE_MIN_Y + k] = floatBitsToUint(los[k].y);
        velk_culling.data[node + VELK_CUT_WIDE_MAX_Y + k] = floatBitsToUint(his[k].y);
        velk_culling.data[node + VELK_CUT_WIDE_MIN_Z + k] = floatBitsToUint(los[k].z);
        velk_culling.data[node + VELK_CUT_WIDE_MAX_Z + k] = floatBitsToUint(his[k].z);
        velk_culling.data[node + VELK_CUT_WIDE_REFS + k] = refs[k];
    }
    velk_culling.data[node + VELK_CUT_WIDE_HEIGHT] = max(height, 1u);
}
#endif

// Builds the radix tree over `n` leaves (velk_lbvh_build), and a balanced one instead where it
// is deeper than a balanced one by more than 16 levels, so that the walk's stack holds
// (VELK_TRACE_STACK_SIZE).
uint g_lbvh_tried_height = 0u;  // the radix tree's height the last build tried, for the log
void velk_lbvh_build_bounded(uint node_count, uint n, uint lane, uint lanes, bool balanced)
{
    g_lbvh_balanced = balanced;
    uint height = velk_lbvh_build(node_count, n, lane, lanes);
    g_lbvh_tried_height = height;
    uint most = (n > 1u ? uint(findMSB(n - 1u)) + 1u : 1u) + 16u;
    if (!balanced && (height == 0u || height > most)) {
        g_lbvh_balanced = true;
        velk_lbvh_build(node_count, n, lane, lanes);
    }
}
