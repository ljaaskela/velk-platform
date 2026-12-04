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
    velk_culling.data[cut + VELK_CUT_LAST_FOR_RAYS_RECORDS] = velk_culling.data[cut + VELK_CUT_FOR_RAYS_RECORDS];
    velk_culling.data[cut + VELK_CUT_FOR_RAYS_RECORDS] = 0u;
    velk_culling.data[cut + VELK_CUT_LAST_LONGEST_WALK] = velk_culling.data[cut + VELK_CUT_LONGEST_WALK];
    velk_culling.data[cut + VELK_CUT_LAST_MOST_CHOSEN] = velk_culling.data[cut + VELK_CUT_MOST_CHOSEN];
    velk_culling.data[cut + VELK_CUT_LONGEST_WALK] = 0u;
    velk_culling.data[cut + VELK_CUT_MOST_CHOSEN] = 0u;
    velk_culling.data[cut + VELK_CUT_CHOOSE_GROUPS] = 0u;
    velk_culling.data[cut + VELK_CUT_CHOSE_CHANGED] = 0u;
    velk_culling.data[cut + VELK_CUT_CHOOSERS] = 0u;
    velk_culling.data[cut + VELK_CUT_UNCHANGED] = 0u;
    velk_culling.data[cut + VELK_CUT_VISIBLE_GROUPS] = 0u;
}
