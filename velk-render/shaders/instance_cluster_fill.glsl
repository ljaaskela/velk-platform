#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint chosen_word;
    uint chosen_capacity;
    uint check_word;       // the GPU check (FrameGlobals::check), or 0xFFFFFFFF
} pc;
#velk_include VELK_GPU_CHECK_GLSL

void main()
{
    uint index = gl_GlobalInvocationID.x;
    if (index >= min(velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_COUNT], pc.chosen_capacity)) return;
    g_check = pc.check_word;
    uint record = pc.chosen_word + VELK_CHOSEN_LIST_RECORDS + index * VELK_CHOSEN_END;
    uint entry = velk_culling.data[record + VELK_CHOSEN_ENTRY];
    uint cluster = velk_culling.data[record + VELK_CHOSEN_CLUSTER];
    velk_check_words(VELK_CHECK_ENTRY, entry, VELK_CLUSTER_ENTRY_END, entry, cluster);
    velk_check_words(VELK_CHECK_COUNTS, velk_culling.data[entry + VELK_CLUSTER_ENTRY_CURSORS] + cluster, 1u, entry, cluster);
    uint at = atomicAdd(velk_culling.data[velk_culling.data[entry + VELK_CLUSTER_ENTRY_CURSORS] + velk_culling.data[record + VELK_CHOSEN_CLUSTER]], 1u);
    uint capacity = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CAPACITY];
    if (at < capacity) {
        uint list = velk_culling.data[entry + VELK_CLUSTER_ENTRY_LIST];
        velk_check_words(VELK_CHECK_LIST, list + capacity * 2u + at, 1u, entry, cluster);
        velk_culling.data[list + at] = velk_culling.data[record + VELK_CHOSEN_SLOT];
        velk_culling.data[list + capacity + at] = velk_culling.data[record + VELK_CHOSEN_CUT_RECORD];
        velk_culling.data[list + capacity * 2u + at] = velk_culling.data[entry + VELK_CLUSTER_ENTRY_TABLE]
                                                   + velk_culling.data[record + VELK_CHOSEN_CLUSTER] * VELK_LOD_CLUSTER_WORDS;
    }
}
