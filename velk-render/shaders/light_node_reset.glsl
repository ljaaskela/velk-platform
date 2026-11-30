#version 450
#define VELK_LIGHT_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint partition_table;  // the scene's partitions (kCullEntryWords an entry), in the culling arena
    uint partitions;       // the entries the view's node light has a seen generation for
    uint globals_base;     // the view's, whose node_light is the light of the trees' nodes
} pc;

#velk_include VELK_ARENA_LIGHT_GLSL
#velk_include VELK_LIGHT_TABLE_WORDS_GLSL

shared uint s_generation;

// A work group an entry of the scene's partition table: when its quad tree's generation
// (VELK_QUAD_TREE) is not the one the view last saw, the tree was built or numbered again since,
// and the light of each of its nodes starts over, none; then the view has seen it.
void main()
{
    uint p = gl_WorkGroupID.x;
    uint lane = gl_LocalInvocationIndex;
    if (p >= pc.partitions) return;
    uint table = velk_globals.data[pc.globals_base].node_light;
    if (table == 0xFFFFFFFFu) return;
    uint entries = velk_light.data[table];
    uint seen = table + 1u + (entries + 1u) * VELK_NODE_LIGHT_WORDS + p;
    uint entry = pc.partition_table + p * VELK_CULL_ENTRY_WORDS;
    uint tree = velk_culling.data[entry + VELK_PARTITION_ENTRY_QUAD_TREE];
    uint leaves = velk_culling.data[entry + VELK_PARTITION_ENTRY_TREE_LEAVES] & ~VELK_QUAD_LEAVES_ONLY;
    if (tree == 0xFFFFFFFFu || leaves == 0u || tree < VELK_QUAD_TREE_WORDS || tree >= uint(velk_culling.data.length())) return;
    uint header = tree - VELK_QUAD_TREE_WORDS;
    uint generation = velk_culling.data[header + VELK_QUAD_TREE_GENERATION];
    if (lane == 0u) s_generation = velk_light.data[seen];
    barrier();
    if (generation == s_generation) return;
    uint base = velk_culling.data[header + VELK_QUAD_TREE_NODE_BASE];
    uint nodes = velk_culling.data[header + VELK_QUAD_TREE_NODES];
    uint end = base < entries ? base + min(nodes, entries - base) : base;
    for (uint n = base + lane; n < end; n += 64u) {
        uint at = table + 1u + n * VELK_NODE_LIGHT_WORDS;
        velk_light.data[at + VELK_NODE_LIGHT_VALUE] = 0xFFFFFFFFu;
        velk_light.data[at + VELK_NODE_LIGHT_RADIANCE] = 0xFFFFFFFFu;
    }
    if (lane == 0u) velk_light.data[seen] = generation;
}
