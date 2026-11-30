#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

layout(local_size_x = 1) in;

layout(push_constant) uniform PC {
    uint cut_word;
} pc;

void main()
{
    uint cut = pc.cut_word;
    velk_culling.data[cut + VELK_CUT_TABLE_PARITY] = 1u - velk_culling.data[cut + VELK_CUT_TABLE_PARITY];
    velk_culling.data[cut + VELK_CUT_TABLE_USED] = 0u;
    velk_culling.data[cut + VELK_CUT_PAGES_TAKEN] = 0u;
    velk_culling.data[cut + VELK_CUT_KEPT_PAGES] = 0u;
    velk_culling.data[cut + VELK_CUT_PAGES_DEMAND] = 0u;
    // A new frame of the takeover table: what it held is gone.
    velk_culling.data[cut + VELK_CUT_TAKEOVER_FRAME] += 1u;
    velk_culling.data[cut + VELK_CUT_LAST_FOR_RAYS_RECORDS] = velk_culling.data[cut + VELK_CUT_FOR_RAYS_RECORDS];
    velk_culling.data[cut + VELK_CUT_FOR_RAYS_RECORDS] = 0u;
    velk_culling.data[cut + VELK_CUT_LAST_REWRITTEN] = velk_culling.data[cut + VELK_CUT_REWRITTEN];
    velk_culling.data[cut + VELK_CUT_LAST_TOOK_OVER] = velk_culling.data[cut + VELK_CUT_TOOK_OVER];
    velk_culling.data[cut + VELK_CUT_REWRITTEN] = 0u;
    velk_culling.data[cut + VELK_CUT_TOOK_OVER] = 0u;
    velk_culling.data[cut + VELK_CUT_LAST_LONGEST_WALK] = velk_culling.data[cut + VELK_CUT_LONGEST_WALK];
    velk_culling.data[cut + VELK_CUT_LAST_MOST_CHOSEN] = velk_culling.data[cut + VELK_CUT_MOST_CHOSEN];
    velk_culling.data[cut + VELK_CUT_LONGEST_WALK] = 0u;
    velk_culling.data[cut + VELK_CUT_MOST_CHOSEN] = 0u;
    velk_culling.data[cut + VELK_CUT_CHOOSE_GROUPS] = 0u;
    velk_culling.data[cut + VELK_CUT_CHOSE_CHANGED] = 0u;
    velk_culling.data[cut + VELK_CUT_CHOOSERS] = 0u;
    velk_culling.data[cut + VELK_CUT_UNCHANGED] = 0u;
    velk_culling.data[cut + VELK_CUT_VISIBLE_GROUPS] = 0u;
    // The carry list starts the frame empty (VELK_CARRY_LIST); the pages pass sizes its dispatch.
    uint carry = velk_culling.data[cut + VELK_CUT_CARRY_WORD];
    velk_culling.data[carry + VELK_CARRY_LIST_COUNT] = 0u;
    velk_culling.data[carry + VELK_CARRY_LIST_GROUPS] = 0u;
}
