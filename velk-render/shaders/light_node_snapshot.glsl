#version 450
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint partition_table;  // the scene's partitions (kCullEntryWords an entry), in the culling arena
    uint partitions;       // the entries recorded, at most `room`
    uint globals_base;     // the view's, whose node_light is the light of the trees' nodes
    uint snapshot;         // the view's snapshot words in the debug arena
    uint slots;            // snapshots its ring holds
    uint room;             // partitions a snapshot holds
} pc;

#velk_include VELK_ARENA_LIGHT_GLSL
#velk_include VELK_LIGHT_TABLE_WORDS_GLSL
#velk_include VELK_ARENA_DEBUG_GLSL

shared uint s_count;

// A diagnostic (VELK_QUAD_REBUILD): a work group an entry of the scene's partition table records
// the generation the view has seen for it, its tree's nodes and how many of their light entries
// hold a value or radiance. The snapshot words are the frame tag and the ring slot the CPU wrote
// for this frame, then the ring: a slot is the tag, the partitions recorded and three words a
// partition.
void main()
{
    uint p = gl_WorkGroupID.x;
    uint lane = gl_LocalInvocationIndex;
    if (p >= pc.partitions || p >= pc.room) return;
    uint slot = velk_debug.data[pc.snapshot + 1u];
    if (slot >= pc.slots) return;
    uint at = pc.snapshot + 2u + slot * (2u + 3u * pc.room);
    if (p == 0u && lane == 0u) {
        velk_debug.data[at] = velk_debug.data[pc.snapshot];
        velk_debug.data[at + 1u] = pc.partitions;
    }
    uint seen = 0xFFFFFFFFu;
    uint nodes = 0u;
    uint table = velk_globals.data[pc.globals_base].node_light;
    uint base = 0u;
    uint end = 0u;
    if (table != 0xFFFFFFFFu) {
        uint entries = velk_light.data[table];
        seen = velk_light.data[table + 1u + (entries + 1u) * VELK_NODE_LIGHT_WORDS + p];
        uint entry = pc.partition_table + p * VELK_CULL_ENTRY_WORDS;
        uint tree = velk_culling.data[entry + VELK_PARTITION_ENTRY_QUAD_TREE];
        uint leaves = velk_culling.data[entry + VELK_PARTITION_ENTRY_TREE_LEAVES] & ~VELK_QUAD_LEAVES_ONLY;
        if (tree != 0xFFFFFFFFu && leaves != 0u && tree >= VELK_QUAD_TREE_WORDS && tree < uint(velk_culling.data.length())) {
            uint header = tree - VELK_QUAD_TREE_WORDS;
            base = velk_culling.data[header + VELK_QUAD_TREE_NODE_BASE];
            nodes = velk_culling.data[header + VELK_QUAD_TREE_NODES];
            end = base < entries ? base + min(nodes, entries - base) : base;
        }
    }
    if (lane == 0u) s_count = 0u;
    barrier();
    uint count = 0u;
    for (uint n = base + lane; n < end; n += 64u) {
        uint e = table + 1u + n * VELK_NODE_LIGHT_WORDS;
        if (velk_light.data[e + VELK_NODE_LIGHT_VALUE] != 0xFFFFFFFFu || velk_light.data[e + VELK_NODE_LIGHT_RADIANCE] != 0xFFFFFFFFu) {
            ++count;
        }
    }
    atomicAdd(s_count, count);
    barrier();
    if (lane == 0u) {
        uint out_at = at + 2u + 3u * p;
        velk_debug.data[out_at] = seen;
        velk_debug.data[out_at + 1u] = nodes;
        velk_debug.data[out_at + 2u] = s_count;
    }
}
