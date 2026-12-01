#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint cut_word;
} pc;
#velk_include VELK_CUT_GLSL
// Takes `count` pages off the free stack; the kth is velk_cut_taken(cut, base, k). False when
// there are not that many. The count of pages taken only ever moves forward, past a take that
// fits, so that no two takes get the same pages; a swap that fails means another take moved it.
bool velk_cut_take(uint cut, uint count, out uint base)
{
    uint free_pages = velk_culling.data[cut + VELK_CUT_FREE_PAGES];
    // Read atomically: other invocations may be swapping it.
    uint taken = atomicAdd(velk_culling.data[cut + VELK_CUT_PAGES_TAKEN], 0u);
    base = 0u;
    for (uint tries = 0u; tries < 4096u; ++tries) {
        if (taken + count > free_pages) return false;
        uint seen = atomicCompSwap(velk_culling.data[cut + VELK_CUT_PAGES_TAKEN], taken, taken + count);
        if (seen == taken) {
            base = taken;
            return true;
        }
        taken = seen;
    }
    return false;
}

uint velk_cut_taken(uint cut, uint base, uint k)
{
    return velk_culling.data[velk_culling.data[cut + VELK_CUT_STACK_WORD] + velk_culling.data[cut + VELK_CUT_FREE_PAGES] - 1u - base - k];
}

void main()
{
    uint cut = pc.cut_word;
    uint index = gl_GlobalInvocationID.x;
    if (index >= velk_culling.data[cut + VELK_CUT_PARTITIONS]) return;
    uint state = velk_cut_state(cut, index);
    if (velk_culling.data[state + VELK_PART_CHOOSING] == 0u) return;
    uint pool_pages = velk_culling.data[cut + VELK_CUT_PAGES];
    uint count = velk_culling.data[state + VELK_PART_COUNT];
    uint pages = velk_cut_pages(count);
    uint base = 0u;
    uint first = 0u;
    // What the frame asks of the pool, placed or not, for the sweep to judge whether it is too
    // small (instance_cut_pages_src).
    if (pages != 0u) atomicAdd(velk_culling.data[cut + VELK_CUT_PAGES_DEMAND], pages);
    bool placed = pages == 0u || velk_cut_take(cut, pages, base);
    if (placed && pages != 0u) {
        first = atomicAdd(velk_culling.data[cut + VELK_CUT_TABLE_USED], pages);
        // Never so, since a page is in one table at most; the pages taken go free at the sweep.
        if (first + pages > pool_pages) placed = false;
    }
    if (!placed) {
        velk_culling.data[state + VELK_PART_CHOOSING] = 0u;
        uint old = velk_culling.data[state + VELK_PART_OLD_COUNT];
        uint old_pages = velk_cut_pages(old);
        uint was = velk_culling.data[state + VELK_PART_LAST_TABLE_FIRST];
        uint at = old != 0u && velk_culling.data[state + VELK_PART_SAME] != 0u
                ? atomicAdd(velk_culling.data[cut + VELK_CUT_TABLE_USED], old_pages) : pool_pages;
        if (at + old_pages <= pool_pages && was + old_pages <= pool_pages) {
            // Its old records as they were, and it chooses again on the next frame.
            uint from = velk_cut_table(cut, false) + was;
            uint to = velk_cut_table(cut, true) + at;
            for (uint p = 0u; p < old_pages; ++p) velk_culling.data[to + p] = velk_culling.data[from + p];
            velk_culling.data[state + VELK_PART_TABLE_FIRST] = at;
            velk_culling.data[state + VELK_PART_COUNT] = old;
            velk_culling.data[state + VELK_PART_RAY_COUNT] = velk_culling.data[state + VELK_PART_OLD_RAY_COUNT];
            velk_culling.data[state + VELK_PART_RETRY] = 1u;
        } else {
            velk_culling.data[state + VELK_PART_COUNT] = 0u;
            velk_culling.data[state + VELK_PART_RAY_COUNT] = 0u;
        }
        velk_culling.data[state + VELK_PART_OLD_COUNT] = 0u;
        return;
    }
    // Its pages in order, each page's header naming it.
    uint table = velk_cut_table(cut, true) + first;
    uint headers = velk_culling.data[cut + VELK_CUT_PAGE_HEADERS];
    for (uint p = 0u; p < pages; ++p) {
        uint page = velk_cut_taken(cut, base, p);
        velk_culling.data[table + p] = page;
        velk_culling.data[headers + page * VELK_CUT_PAGE_WORDS + VELK_CUT_PAGE_OWNER] = index;
        velk_culling.data[headers + page * VELK_CUT_PAGE_WORDS + VELK_CUT_PAGE_PLACE] = p;
    }
    velk_culling.data[state + VELK_PART_TABLE_FIRST] = first;
    // Each of its chunks' first place in its page table, in the order of its chunks.
    uint counts = velk_culling.data[cut + VELK_CUT_CHUNK_COUNTS_WORD] + velk_culling.data[state + VELK_PART_CHUNK_START];
    uint next = 0u;
    for (uint c = 0u; c < velk_culling.data[state + VELK_PART_CHUNKS]; ++c) {
        uint chunk_records = velk_culling.data[counts + c];
        velk_culling.data[counts + c] = next;
        next += chunk_records;
    }
}
