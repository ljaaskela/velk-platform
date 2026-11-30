#version 450
#define VELK_CULLING_WRITE
#include "velk.glsl"

layout(local_size_x = 1) in;

layout(push_constant) uniform PC {
    uint list_word;
    uint capacity;
} pc;

void main()
{
    uint count = min(velk_culling.data[pc.list_word + VELK_TINY_LIST_COUNT], pc.capacity);
    uint row = clamp(count, 1u, 65535u);
    velk_culling.data[pc.list_word + VELK_TINY_LIST_GROUPS] = count == 0u ? 0u : row;
    velk_culling.data[pc.list_word + VELK_TINY_LIST_GROUPS + 1u] = (count + row - 1u) / row;
    velk_culling.data[pc.list_word + VELK_TINY_LIST_GROUPS + 2u] = 1u;
    velk_culling.data[pc.list_word + VELK_TINY_LIST_DRAWN] = count;
}
