#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint entry;
    uint entries_word;
    uint entry_count;
    uint chosen_word;
    uint second_phase;
    uint check_word;       // the GPU check (FrameGlobals::check), or 0xFFFFFFFF
} pc;
#velk_include VELK_GPU_CHECK_GLSL

void main()
{
    uint invocation = gl_GlobalInvocationID.x;
    if (invocation >= pc.entry_count) return;
    g_check = pc.check_word;
    uint entry = pc.entry;
    if (pc.entries_word != 0xFFFFFFFFu) {
        entry = velk_culling.data[pc.entries_word + invocation];
    }
    velk_check_words(VELK_CHECK_ENTRY, entry, VELK_CLUSTER_ENTRY_END, entry, 0xFFFFFFFFu);
    if (invocation == 0u) {
        velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_GROUPS] = (velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_COUNT] + 63u) / 64u;
        velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_GROUPS + 1u] = 1u;
        velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_GROUPS + 2u] = 1u;
    }

    uint capacity = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CAPACITY];
    uint table = velk_culling.data[entry + VELK_CLUSTER_ENTRY_TABLE];
    uint clusters = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CLUSTERS];
    uint counts = velk_culling.data[entry + VELK_CLUSTER_ENTRY_COUNTS];
    uint cursors = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CURSORS];
    uint commands = velk_culling.data[entry + (pc.second_phase != 0u ? 11u : 6u)];

    uint first = pc.second_phase != 0u ? velk_culling.data[entry + VELK_CLUSTER_ENTRY_FIRST_POSITIONS] : 0u;
    uint draws = 0u;
    // Divided, not multiplied, so that no count wraps past the check.
    const uint culling_words = uint(velk_culling.data.length());
    if (!velk_check_ok(VELK_CHECK_TABLE, table, culling_words, entry, clusters)
        || !velk_check_ok(VELK_CHECK_TABLE, clusters, (culling_words - table) / VELK_LOD_CLUSTER_WORDS + 1u, entry, clusters)
        || !velk_check_ok(VELK_CHECK_RUN, first, capacity + 1u, entry, 0xFFFFFFFFu)) {
        clusters = 0u;
    }
    for (uint c = 0u; c < clusters; ++c) {
        velk_check(VELK_CHECK_RUN, velk_culling.data[counts + c], capacity - first + 1u, entry, c);
        uint count = min(velk_culling.data[counts + c], capacity - first);
        velk_culling.data[counts + c] = 0u;
        velk_culling.data[cursors + c] = first;
        uint cluster = table + c * VELK_LOD_CLUSTER_WORDS;
        uint command = commands + draws * 5u;
        // Its indices, which the hardware fetches from the mesh words with no bound but theirs.
        // A cluster with no triangles is never drawn: no command of no indices.
        if (count != 0u && velk_culling.data[cluster + VELK_LOD_CLUSTER_TRIANGLES] != 0u
            && velk_check_ok(VELK_CHECK_COMMAND, command,
                             velk_check_limit(uint(velk_culling.data.length()), 5u), entry, c)
            && velk_check_ok(VELK_CHECK_TRIANGLES, velk_culling.data[cluster + VELK_LOD_CLUSTER_TRIANGLES],
                             VELK_CLUSTER_MAX_TRIANGLES + 1u, entry, c)
            && velk_check_ok(VELK_CHECK_INDEX_RUN, velk_culling.data[cluster + VELK_LOD_CLUSTER_INDEX],
                             velk_check_limit(uint(velk_mesh_words.data.length()),
                                              velk_culling.data[cluster + VELK_LOD_CLUSTER_TRIANGLES] * 3u),
                             entry, c)) {
            // Drawn without indices (VkDrawIndirectCommand, five words apart): its corners, each
            // taking its index from the cluster's indices in the vertex shader.
            velk_culling.data[command + 0u] = velk_culling.data[cluster + VELK_LOD_CLUSTER_TRIANGLES] * 3u;
            velk_culling.data[command + 1u] = count;
            velk_culling.data[command + 2u] = 0u;
            velk_culling.data[command + 3u] = first;
            velk_culling.data[command + 4u] = 0u;
            ++draws;
        }
        first += count;
    }
    // The slots past the commands written draw nothing, for a draw of every slot without a count.
    uint slots = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CLUSTERS];
    for (uint k = draws; k < slots; ++k) {
        uint command = commands + k * 5u;
        velk_culling.data[command + 0u] = 0u;
        velk_culling.data[command + 1u] = 0u;
        velk_culling.data[command + 2u] = 0u;
        velk_culling.data[command + 3u] = 0u;
        velk_culling.data[command + 4u] = 0u;
    }
    if (pc.second_phase != 0u) {
        velk_culling.data[entry + VELK_CLUSTER_ENTRY_SECOND_DRAWS] = draws;
    } else {
        velk_culling.data[entry + VELK_CLUSTER_ENTRY_DRAWS] = draws;
        velk_culling.data[entry + VELK_CLUSTER_ENTRY_FIRST_POSITIONS] = first;
    }
}
