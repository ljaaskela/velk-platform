#version 450
#define VELK_LIGHT_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint pool_word;
    uint begin;
} pc;
#velk_include VELK_ARENA_LIGHT_GLSL
#velk_include VELK_LIGHT_POOL_HEADER_GLSL
void main()
{
    uint pool = pc.pool_word;
    uint word = gl_GlobalInvocationID.x;
    if (pc.begin != 0u) {
        if (word == 0u) {
            velk_light.data[pool + VELK_POOL_LAST_RECORDS_PAGED] = velk_light.data[pool + VELK_POOL_RECORDS_PAGED];
            velk_light.data[pool + VELK_POOL_LAST_RECORDS_ONE_VALUE] = velk_light.data[pool + VELK_POOL_RECORDS_ONE_VALUE];
            velk_light.data[pool + VELK_POOL_LAST_SEARCHED] = velk_light.data[pool + VELK_POOL_SEARCHED];
            velk_light.data[pool + VELK_POOL_LAST_TRACES] = velk_light.data[pool + VELK_POOL_TRACES];
            velk_light.data[pool + VELK_POOL_TRACES] = 0u;
            velk_light.data[pool + VELK_POOL_LAST_UNTRACED_PIXELS] = velk_light.data[pool + VELK_POOL_UNTRACED_PIXELS];
            velk_light.data[pool + VELK_POOL_UNTRACED_PIXELS] = 0u;
            // While VELK_LIGHT_READ names pixels, its debug block: the last frame's rays of the points
            // and its pending lights, then those cleared for this one; and the frame they are of,
            // which the lighting writes last in a frame, so that this begin of the next one finds it
            // still that frame's.
            const uint light_debug = velk_light.data[pool + VELK_POOL_DEBUG];
            if (light_debug != 0xFFFFFFFFu) {
                velk_light.data[light_debug + VELK_DEBUG_LAST_RAYS_CAST] = velk_light.data[pool + VELK_POOL_RAYS_CAST];
                velk_light.data[light_debug + VELK_DEBUG_LAST_RAYS_CAST + 1u] = velk_light.data[light_debug + VELK_DEBUG_PENDING];
                velk_light.data[light_debug + VELK_DEBUG_LAST_RAYS_CAST + 2u] = velk_light.data[light_debug + VELK_DEBUG_READ_STAMP];
                velk_light.data[light_debug + VELK_DEBUG_PENDING] = 0u;
                // VELK_LIGHT_RECEIVERS' counts, the same frame's: all 0 without the switch.
                for (uint k = 0u; k < VELK_RECEIVERS_WORDS; ++k) {
                    velk_light.data[light_debug + VELK_DEBUG_LAST_RECEIVERS + k] = velk_light.data[light_debug + VELK_DEBUG_RECEIVERS + k];
                    velk_light.data[light_debug + VELK_DEBUG_RECEIVERS + k] = 0u;
                }
            }
            // What the frame's work was charged: the lights listed for tracing and the points.
            const uint charged = velk_light.data[pool + VELK_POOL_RAYS_LISTED] + velk_light.data[pool + VELK_POOL_POINT_RAYS_CHARGED];
            velk_light.data[pool + VELK_POOL_RAYS_LISTED] = 0u;
            velk_light.data[pool + VELK_POOL_POINT_RAYS_CHARGED] = 0u;
            velk_light.data[pool + VELK_POOL_LAST_UNTRACED_POINTS] = velk_light.data[pool + VELK_POOL_UNTRACED_POINTS];
            velk_light.data[pool + VELK_POOL_LAST_COARSE_POINTS] = velk_light.data[pool + VELK_POOL_COARSE_POINTS];
            velk_light.data[pool + VELK_POOL_LAST_FINE_POINTS] = velk_light.data[pool + VELK_POOL_FINE_POINTS];
            velk_light.data[pool + VELK_POOL_LAST_MARK_PIECES] = velk_light.data[pool + VELK_POOL_MARK_PIECES];
            velk_light.data[pool + VELK_POOL_LAST_MARK_DEEPEST] = velk_light.data[pool + VELK_POOL_MARK_DEEPEST];
            velk_light.data[pool + VELK_POOL_MARK_PIECES] = 0u;
            velk_light.data[pool + VELK_POOL_MARK_DEEPEST] = 0u;
            velk_light.data[pool + VELK_POOL_LAST_SPLITS] = velk_light.data[pool + VELK_POOL_SPLITS];
            velk_light.data[pool + VELK_POOL_SPLITS] = 0u;
            velk_light.data[pool + VELK_POOL_FRAME] = velk_light.data[pool + VELK_POOL_FRAME] + 1u;
            velk_light.data[pool + VELK_POOL_UNTRACED_POINTS] = 0u;
            velk_light.data[pool + VELK_POOL_COARSE_POINTS] = 0u;
            velk_light.data[pool + VELK_POOL_FINE_POINTS] = 0u;
            velk_light.data[pool + VELK_POOL_LIST_RAYS] = 0u;
            velk_light.data[pool + VELK_POOL_LIST_RAYS + 1u] = 0u;
            velk_light.data[pool + VELK_POOL_LIST_RAYS + 2u] = 0u;
            // For the budget in rays, which the CPU sets from the trace's time (adjust_light_rays):
            // whether the frame's work used it.
            velk_light.data[pool + VELK_POOL_LAST_RAYS_CHARGED] = charged;
            velk_light.data[pool + VELK_POOL_LAST_FIRST_RAYS_ASKED] = velk_light.data[pool + VELK_POOL_FIRST_RAYS_ASKED];
            velk_light.data[pool + VELK_POOL_FIRST_RAYS_ASKED] = 0u;
            // The frame whose walks took the most steps since the log last read it.
            if (velk_light.data[pool + VELK_POOL_STEPS] > velk_light.data[pool + VELK_POOL_WORST_STEPS]) {
                velk_light.data[pool + VELK_POOL_WORST_RAYS] = velk_light.data[pool + VELK_POOL_RAYS_CAST];
                velk_light.data[pool + VELK_POOL_WORST_STEPS] = velk_light.data[pool + VELK_POOL_STEPS];
                velk_light.data[pool + VELK_POOL_WORST_FIRST_RAYS] = velk_light.data[pool + VELK_POOL_FIRST_RAYS];
            }
            velk_light.data[pool + VELK_POOL_RAYS_CAST] = 0u;
            velk_light.data[pool + VELK_POOL_STEPS] = 0u;
            velk_light.data[pool + VELK_POOL_FIRST_RAYS] = 0u;
            velk_light.data[pool + VELK_POOL_LAST_FREE_PAGES] = velk_light.data[pool + VELK_POOL_FREE_PAGES]
                - min(velk_light.data[pool + VELK_POOL_PAGES_TAKEN], velk_light.data[pool + VELK_POOL_FREE_PAGES]);
            velk_light.data[pool + VELK_POOL_FREE_PAGES] = 0u;
            // Kept for the pool's growth, which looks only now and then.
            velk_light.data[pool + VELK_POOL_MOST_PAGES_WANTED] = max(velk_light.data[pool + VELK_POOL_MOST_PAGES_WANTED],
                                                                       velk_light.data[pool + VELK_POOL_PAGES_WANTED]);
            velk_light.data[pool + VELK_POOL_DEMAND_FRAMES] = velk_light.data[pool + VELK_POOL_PAGES_WANTED] > 0u
                ? min(velk_light.data[pool + VELK_POOL_DEMAND_FRAMES] + 1u, 3u) : 0u;
            velk_light.data[pool + VELK_POOL_PAGES_WANTED] = 0u;
            velk_light.data[pool + VELK_POOL_RECORDS_PAGED] = 0u;
            velk_light.data[pool + VELK_POOL_RECORDS_ONE_VALUE] = 0u;
            velk_light.data[pool + VELK_POOL_PAGES_TAKEN] = 0u;
            velk_light.data[pool + VELK_POOL_SEARCHED] = 0u;
            velk_light.data[pool + VELK_POOL_REPLAY] = 0u;
            velk_light.data[pool + VELK_POOL_REPLAY_BLENDED] = 0u;
        }
        return;
    }
    uint pages = velk_light.data[pool + VELK_POOL_PAGES];
    if (word * 32u >= pages) return;
    uint marks = velk_light.data[pool + VELK_POOL_MARKS_WORD] + word;
    uint used = velk_light.data[marks];
    uint free_pages = 0u;
    for (uint b = 0u; b < 32u && word * 32u + b < pages; ++b) {
        if ((used & (1u << b)) == 0u) ++free_pages;
    }
    uint at = velk_light.data[pool + VELK_POOL_STACK_WORD] + atomicAdd(velk_light.data[pool + VELK_POOL_FREE_PAGES], free_pages);
    for (uint b = 0u; b < 32u && word * 32u + b < pages; ++b) {
        if ((used & (1u << b)) == 0u) velk_light.data[at++] = word * 32u + b;
    }
    velk_light.data[marks] = 0u;
    // A free page is no piece.
    velk_light.data[velk_light.data[pool + VELK_POOL_PIECES_WORD] + word] &= used;
}
