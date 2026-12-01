#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

// A group an entry: its threads take its clusters 128 at a time (the invocations every device
// gives a group), in order, each run starting where the clusters before it end, as one thread
// taking them one by one would.
#define VELK_RUNS_GROUP 128u
layout(local_size_x = 128) in;

layout(push_constant) uniform PC {
    uint entry;
    uint entries_word;
    uint entry_count;
    uint chosen_word;
    uint second_phase;
    uint check_word;       // the GPU check (FrameGlobals::check), or 0xFFFFFFFF
} pc;
#velk_include VELK_GPU_CHECK_GLSL

// Of the group's clusters at a time: each one's count, summed into what comes up to it, at most
// the list's capacity (a scan that stops at it, so that no sum wraps); and whether each is
// drawn, likewise. The first command the check refused, past which none is in use.
shared uint s_count[VELK_RUNS_GROUP];
shared uint s_drawn[VELK_RUNS_GROUP];
shared uint s_refused;

void main()
{
    uint group = gl_WorkGroupID.x;
    uint lane = gl_LocalInvocationID.x;
    if (group >= pc.entry_count) return;
    g_check = pc.check_word;
    uint entry = pc.entry;
    if (pc.entries_word != 0xFFFFFFFFu) {
        entry = velk_culling.data[pc.entries_word + group];
    }
    velk_check_words(VELK_CHECK_ENTRY, entry, VELK_CLUSTER_ENTRY_END, entry, 0xFFFFFFFFu);
    if (group == 0u && lane == 0u) {
        velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_GROUPS] = (velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_COUNT] + 63u) / 64u;
        velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_GROUPS + 1u] = 1u;
        velk_culling.data[pc.chosen_word + VELK_CHOSEN_LIST_GROUPS + 2u] = 1u;
    }
    if (lane == 0u) s_refused = 0xFFFFFFFFu;

    uint capacity = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CAPACITY];
    uint table = velk_culling.data[entry + VELK_CLUSTER_ENTRY_TABLE];
    uint clusters = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CLUSTERS];
    uint counts = velk_culling.data[entry + VELK_CLUSTER_ENTRY_COUNTS];
    uint cursors = velk_culling.data[entry + VELK_CLUSTER_ENTRY_CURSORS];
    uint commands = velk_culling.data[entry + (pc.second_phase != 0u ? 11u : 6u)];

    uint start = pc.second_phase != 0u ? velk_culling.data[entry + VELK_CLUSTER_ENTRY_FIRST_POSITIONS] : 0u;
    // Divided, not multiplied, so that no count wraps past the check.
    const uint culling_words = uint(velk_culling.data.length());
    if (!velk_check_ok(VELK_CHECK_TABLE, table, culling_words, entry, clusters)
        || !velk_check_ok(VELK_CHECK_TABLE, clusters, (culling_words - table) / VELK_LOD_CLUSTER_WORDS + 1u, entry, clusters)
        || !velk_check_ok(VELK_CHECK_RUN, start, capacity + 1u, entry, 0xFFFFFFFFu)) {
        clusters = 0u;
    }
    // The positions left after the first phase's: a run takes at most these. Below 2^31, as the
    // list is in the arena, so two of them add up without wrapping.
    const uint room = capacity - start;

    // How many positions the clusters before this chunk took, at most `room`, and the commands
    // they wrote.
    uint before = 0u;
    uint draws = 0u;
    for (uint chunk = 0u; chunk < clusters; chunk += VELK_RUNS_GROUP) {
        uint c = chunk + lane;
        bool here = c < clusters;
        uint raw = here ? velk_culling.data[counts + c] : 0u;
        uint cluster = table + c * VELK_LOD_CLUSTER_WORDS;
        uint triangles = here ? velk_culling.data[cluster + VELK_LOD_CLUSTER_TRIANGLES] : 0u;
        if (here) {
            velk_check(VELK_CHECK_RUN, raw, capacity + 1u, entry, c);
        }
        // Clipped at the list's capacity as one by one: each run starts where the ones before end,
        // at most at the capacity, and takes what is left of it.
        uint taken = min(raw, room);
        s_count[lane] = taken;
        barrier();
        for (uint step = 1u; step < VELK_RUNS_GROUP; step <<= 1u) {
            uint add = lane >= step ? s_count[lane - step] : 0u;
            barrier();
            s_count[lane] = min(s_count[lane] + add, room);
            barrier();
        }
        uint prior = lane > 0u ? s_count[lane - 1u] : 0u;
        uint chunk_total = s_count[VELK_RUNS_GROUP - 1u];
        uint taken_before = min(before + prior, room);
        uint first = start + taken_before;
        uint end = start + min(taken_before + taken, room);
        uint count = end - first;
        // Its indices, which the hardware fetches from the mesh words with no bound but theirs.
        // A cluster with no triangles is never drawn: no command of no indices.
        bool drawn = here && count != 0u && triangles != 0u;
        if (drawn) {
            drawn = velk_check_ok(VELK_CHECK_TRIANGLES, triangles, VELK_CLUSTER_MAX_TRIANGLES + 1u, entry, c)
                && velk_check_ok(VELK_CHECK_INDEX_RUN, velk_culling.data[cluster + VELK_LOD_CLUSTER_INDEX],
                                 velk_check_limit(uint(velk_mesh_words.data.length()), triangles * 3u), entry, c);
        }
        barrier();
        s_drawn[lane] = drawn ? 1u : 0u;
        barrier();
        for (uint step = 1u; step < VELK_RUNS_GROUP; step <<= 1u) {
            uint add = lane >= step ? s_drawn[lane - step] : 0u;
            barrier();
            s_drawn[lane] += add;
            barrier();
        }
        uint index = draws + s_drawn[lane] - (drawn ? 1u : 0u);
        uint command = commands + index * 5u;
        uint chunk_draws = s_drawn[VELK_RUNS_GROUP - 1u];
        // A command the check refuses is not written, and none after it is used.
        if (drawn && !velk_check_ok(VELK_CHECK_COMMAND, command, velk_check_limit(uint(velk_culling.data.length()), 5u), entry, c)) {
            atomicMin(s_refused, index);
            drawn = false;
        }
        if (here) {
            velk_culling.data[counts + c] = 0u;
            velk_culling.data[cursors + c] = first;
        }
        if (drawn) {
            // Drawn without indices (VkDrawIndirectCommand, five words apart): its corners, each
            // taking its index from the cluster's indices in the vertex shader.
            velk_culling.data[command + 0u] = triangles * 3u;
            velk_culling.data[command + 1u] = count;
            velk_culling.data[command + 2u] = 0u;
            velk_culling.data[command + 3u] = first;
            velk_culling.data[command + 4u] = 0u;
        }
        before = min(before + chunk_total, room);
        draws += chunk_draws;
        barrier();
    }
    if (lane == 0u) {
        draws = min(draws, s_refused);
        if (pc.second_phase != 0u) {
            velk_culling.data[entry + VELK_CLUSTER_ENTRY_SECOND_DRAWS] = draws;
        } else {
            velk_culling.data[entry + VELK_CLUSTER_ENTRY_DRAWS] = draws;
            velk_culling.data[entry + VELK_CLUSTER_ENTRY_FIRST_POSITIONS] = start + before;
        }
    }
}
