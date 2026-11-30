#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint table_word;
    uint entry_count;
    uint globals_base;
    uint cut_word;
    float refresh;
} pc;
#velk_include VELK_CUT_GLSL
// Keeps partition `index`'s records, or lists it to choose again. `away` is from the camera
// to its bounds; `look` which way the camera looks. A partition that chose some clusters at
// the light's level only because they were out of view chooses again once the camera has
// turned by about 20 degrees, so that what comes into view gets its detail.
void velk_cut_decide(uint index, uint entry, uint chunks, vec3 cam, vec3 away, vec3 look)
{
    uint cut = pc.cut_word;
    uint state = velk_cut_state(cut, index);
    velk_culling.data[state + VELK_PART_CHOOSING] = 0u;
    if (chunks == 0u) {
        velk_culling.data[state + VELK_PART_COUNT] = 0u;
        velk_culling.data[state + VELK_PART_RAY_COUNT] = 0u;
        return;
    }
    vec3 viewpoint = vec3(uintBitsToFloat(velk_culling.data[state + VELK_PART_FROM]), uintBitsToFloat(velk_culling.data[state + VELK_PART_FROM + 1u]),
                          uintBitsToFloat(velk_culling.data[state + VELK_PART_FROM + 2u]));
    uint count = velk_culling.data[state + VELK_PART_COUNT];
    bool same = velk_culling.data[state + VELK_PART_CHUNK_FIRST] == velk_culling.data[entry + VELK_PARTITION_ENTRY_FIRST_CHUNK]
             && velk_culling.data[state + VELK_PART_CHUNKS] == chunks
             && velk_culling.data[state + VELK_PART_QUAD_TREE] == velk_culling.data[entry + VELK_PARTITION_ENTRY_QUAD_TREE];
    vec3 looked = vec3(uintBitsToFloat(velk_culling.data[state + VELK_PART_LOOKED]), uintBitsToFloat(velk_culling.data[state + VELK_PART_LOOKED + 1u]),
                       uintBitsToFloat(velk_culling.data[state + VELK_PART_LOOKED + 2u]));
    bool turned = velk_culling.data[state + VELK_PART_OUT_OF_VIEW] != 0u && dot(looked, look) < 0.94;
    bool retry = velk_culling.data[state + VELK_PART_RETRY] != 0u;
    velk_culling.data[state + VELK_PART_RETRY] = 0u;
    if (same && count != 0u && !turned && !retry && length(cam - viewpoint) <= pc.refresh * length(away)) {
        // Kept: its pages stay, its page table goes into the current one.
        uint pages = velk_cut_pages(count);
        uint first = atomicAdd(velk_culling.data[cut + VELK_CUT_TABLE_USED], pages);
        uint was = velk_culling.data[state + VELK_PART_TABLE_FIRST];
        if (first + pages <= velk_culling.data[cut + VELK_CUT_PAGES] && was + pages <= velk_culling.data[cut + VELK_CUT_PAGES]) {
            uint from = velk_cut_table(cut, false) + was;
            uint to = velk_cut_table(cut, true) + first;
            for (uint p = 0u; p < pages; ++p) velk_culling.data[to + p] = velk_culling.data[from + p];
            velk_culling.data[state + VELK_PART_TABLE_FIRST] = first;
            velk_culling.data[state + VELK_PART_OLD_COUNT] = 0u;
            atomicAdd(velk_culling.data[cut + VELK_CUT_KEPT_PAGES], pages);
            return;
        }
        // Never so, since a page is in one table at most: nothing for it this frame.
        velk_culling.data[state + VELK_PART_COUNT] = 0u;
        velk_culling.data[state + VELK_PART_RAY_COUNT] = 0u;
        return;
    }
    // Choosing again, its new records take over the light of its old ones that are the same
    // (entry, cluster and slot), which stay on its old pages: also when its members changed, as
    // when one of them moved, so that what stayed keeps its light. Its pages and ray list as
    // they were, kept for the frame should no free pages be there for its new ones.
    velk_culling.data[state + VELK_PART_LAST_TABLE_FIRST] = velk_culling.data[state + VELK_PART_TABLE_FIRST];
    // When it chose: the clusters whose errors change after it have it choose again.
    velk_culling.data[state + VELK_PART_CHOSE] = velk_globals.data[pc.globals_base].present_counter + 1u;
    velk_culling.data[state + VELK_PART_OLD_COUNT] = count;
    velk_culling.data[state + VELK_PART_OLD_RAY_COUNT] = count != 0u ? velk_culling.data[state + VELK_PART_RAY_COUNT] : 0u;
    velk_culling.data[state + VELK_PART_SAME] = same ? 1u : 0u;
    // Whether only the camera moved or turned, its members, their clusters and its geometry as
    // they were (none of its records deforming), so that choosing what it had it keeps it
    // (instance_cut_tree_src).
    bool moved_only = same && count != 0u && !retry && velk_culling.data[state + VELK_PART_ALWAYS] == 0u;
    velk_culling.data[state + VELK_PART_MOVED_ONLY] = moved_only ? 1u : 0u;
    velk_culling.data[state + VELK_PART_DIFFER] = 0u;
    velk_culling.data[state + VELK_PART_FROM] = floatBitsToUint(cam.x);
    velk_culling.data[state + VELK_PART_FROM + 1u] = floatBitsToUint(cam.y);
    velk_culling.data[state + VELK_PART_FROM + 2u] = floatBitsToUint(cam.z);
    velk_culling.data[state + VELK_PART_LOOKED] = floatBitsToUint(look.x);
    velk_culling.data[state + VELK_PART_LOOKED + 1u] = floatBitsToUint(look.y);
    velk_culling.data[state + VELK_PART_LOOKED + 2u] = floatBitsToUint(look.z);
    velk_culling.data[state + VELK_PART_OUT_OF_VIEW] = 0u;
    velk_culling.data[state + VELK_PART_CHUNK_FIRST] = velk_culling.data[entry + VELK_PARTITION_ENTRY_FIRST_CHUNK];
    velk_culling.data[state + VELK_PART_CHUNKS] = chunks;
    velk_culling.data[state + VELK_PART_QUAD_TREE] = velk_culling.data[entry + VELK_PARTITION_ENTRY_QUAD_TREE];
    velk_culling.data[state + VELK_PART_COUNT] = 0u;
    // Nothing for rays until its tree pass lists its new records, or the place pass gives its
    // old ones back when no free pages are there for the new.
    velk_culling.data[state + VELK_PART_RAY_COUNT] = 0u;
    velk_culling.data[state + VELK_PART_CHOOSING] = 1u;
    // Its members, their clusters' errors or its records changed, not only the camera: the top
    // tree over the partitions is built again, its order no longer to be trusted.
    if (!same || count == 0u || retry) atomicAdd(velk_culling.data[cut + VELK_CUT_CHOSE_CHANGED], 1u);
    atomicAdd(velk_culling.data[cut + VELK_CUT_CHOOSERS], 1u);
    atomicAdd(velk_culling.data[cut + VELK_CUT_CHOSE_AGAIN], 1u);
    uint at = atomicAdd(velk_culling.data[cut + VELK_CUT_CHOOSE_GROUPS], chunks);
    velk_culling.data[state + VELK_PART_CHUNK_START] = at;
    uint list = velk_culling.data[cut + VELK_CUT_CHOOSE_WORD];
    uint first_chunk = velk_culling.data[entry + VELK_PARTITION_ENTRY_FIRST_CHUNK];
    for (uint c = 0u; c < chunks; ++c) {
        velk_culling.data[list + (at + c) * VELK_CHUNK_END + VELK_CHUNK_FIRST_SLOT] = first_chunk + c * 64u;
        velk_culling.data[list + (at + c) * VELK_CHUNK_END + VELK_CHUNK_PARTITION] = index;
    }
}

void main()
{
    uint index = gl_GlobalInvocationID.x;
    if (index >= pc.entry_count) return;

    uint entry = pc.table_word + index * VELK_CULL_ENTRY_WORDS;
    uint chunks = velk_culling.data[entry + VELK_PARTITION_ENTRY_CHUNKS];

    vec3 lo = vec3(uintBitsToFloat(velk_culling.data[entry + VELK_PARTITION_ENTRY_MIN]),
                   uintBitsToFloat(velk_culling.data[entry + VELK_PARTITION_ENTRY_MIN + 1u]),
                   uintBitsToFloat(velk_culling.data[entry + VELK_PARTITION_ENTRY_MIN + 2u]));
    vec3 hi = vec3(uintBitsToFloat(velk_culling.data[entry + VELK_PARTITION_ENTRY_MAX]),
                   uintBitsToFloat(velk_culling.data[entry + VELK_PARTITION_ENTRY_MAX + 1u]),
                   uintBitsToFloat(velk_culling.data[entry + VELK_PARTITION_ENTRY_MAX + 2u]));

    GlobalData globals = velk_globals.data[pc.globals_base];
    lo -= globals.cam_pos.xyz;
    hi -= globals.cam_pos.xyz;
    vec3 away = max(max(lo, -hi), vec3(0.0));
    mat4 vp = globals.view_projection;
    vec3 look = normalize(vec3(vp[0][3], vp[1][3], vp[2][3]));

    velk_cut_decide(index, entry, chunks, globals.cam_pos.xyz, away, look);
}
