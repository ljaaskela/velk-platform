#version 450
#define VELK_LIGHT_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint cut_word;
    uint pool_word;
    uint instances_base;  // the cut's, as instance_cut_choose_src has them
    uint items_word;
    uint globals_base;    // the view's
} pc;

#velk_include VELK_LIGHT_POOL_GLSL
// Lists the one value at word `at` of the light arena, of kind `kind` (VELK_LIGHT_TRACE_*), of
// `target` (a record's or a node's word in the culling arena), when a probe's ray asked for it and
// it is due, as a later trace: of the rays the last frame's first traces left, at most half the
// frame's, and at most half the trace list, so that the claim's first traces after it always have
// room. Its frame goes into it, so that nothing lists it again this frame; when it finds no room it
// is given back, so that a pixel's claim can still list it, and it is listed again on a later
// frame.
void velk_light_list_asked(uint at, uint kind, uint target, uint instance, uint table, uint frame)
{
    uint pool = pc.pool_word;
    uint value = velk_light.data[at];
    if (value < VELK_LIGHT_ONE_VALUE || value >= VELK_LIGHT_PENDING) return;
    if ((value & VELK_LIGHT_ONE_ASKED) == 0u || !velk_light_one_due(value)) return;
    uint listed = (value & ~(31u << VELK_LIGHT_ONE_QUEUED_SHIFT)) | ((frame & 31u) << VELK_LIGHT_ONE_QUEUED_SHIFT);
    if (listed == value || atomicCompSwap(velk_light.data[at], value, listed) != value) return;
    uint rays = 8u * clamp(velk_light.data[pool + VELK_POOL_LIGHTS], 1u, VELK_LIGHT_SLOTS);
    uint budget = velk_light.data[pool + VELK_POOL_RAY_BUDGET];
    uint most = min(budget - min(velk_light.data[pool + VELK_POOL_LAST_FIRST_RAYS_ASKED], budget), budget / 2u);
    bool room = velk_light.data[pool + VELK_POOL_TRACES] < VELK_LIGHT_TRACE_CAPACITY / 2u;
    if (room) {
        uint before = atomicAdd(velk_light.data[pool + VELK_POOL_RAYS_LISTED], rays);
        if (before + rays > most) {
            atomicAdd(velk_light.data[pool + VELK_POOL_RAYS_LISTED], 0u - rays);
            room = false;
        }
    }
    if (room) {
        // Every place under the count is written, as velk_light_list_entry writes them.
        uint i = atomicAdd(velk_light.data[pool + VELK_POOL_TRACES], 1u);
        if (i < VELK_LIGHT_TRACE_CAPACITY) {
            uint w = velk_light.data[pool + VELK_POOL_TRACE_WORD] + i * VELK_LIGHT_TRACE_WORDS;
            velk_light.data[w + VELK_TRACE_ENTRY_HOW] = kind;
            velk_light.data[w + VELK_TRACE_ENTRY_AT] = target;
            velk_light.data[w + VELK_TRACE_ENTRY_INSTANCE] = instance;
            velk_light.data[w + VELK_TRACE_ENTRY_TABLE] = table;
            return;
        }
        atomicAdd(velk_light.data[pool + VELK_POOL_RAYS_LISTED], 0u - rays);
    }
    atomicCompSwap(velk_light.data[at], listed, value);
}

// Never past the pool's pages, whatever a record says.
void velk_light_mark(uint page)
{
    if (page >= velk_light.data[pc.pool_word + VELK_POOL_PAGES]) return;
    atomicOr(velk_light.data[velk_light.data[pc.pool_word + VELK_POOL_MARKS_WORD] + (page >> 5u)], 1u << (page & 31u));
}

// A record's first page and its others. Its pieces are marked apart (light_pieces_src).
void velk_light_mark_record(uint light)
{
    velk_light_mark(light);
    uint first = velk_light_page(pc.pool_word, light);
    for (uint k = 1u; k < VELK_LIGHT_DIRECT_PAGES; ++k) velk_light_mark(velk_light.data[first + VELK_PAGE_PAGES - 1u + k]);
}

void main()
{
    uint cut = pc.cut_word;
    // A record of the pool a thread, only those a partition holds.
    uint record;
    uint state;
    uint at;
    if (!velk_cut_live_record(cut, gl_GlobalInvocationID.x, record, state, at)) return;
    uint entry = velk_culling.data[record + VELK_RECORD_ENTRY];
    GlobalData g = velk_globals.data[pc.globals_base];
    if (!velk_light_tables(g)) return;
    uint frame = g.present_counter;
    // A quad's light is on the node over it as wide as the light spacing, as the claim finds it.
    if (entry == VELK_CUT_QUAD) {
        mat4 vp = g.view_projection;
        float pixels_per_unit = length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5;
        uint tree = velk_culling.data[record + VELK_RECORD_QUAD_TREE];
        uint node = velk_light_quad_node(tree, velk_culling.data[record + VELK_RECORD_QUAD_NODE], g.cam_pos.xyz, pixels_per_unit,
                                         VELK_LIGHT_PIXELS);
        velk_light_list_asked(velk_node_light(g, tree, node) + VELK_NODE_LIGHT_VALUE, VELK_LIGHT_TRACE_NODE, node, 0u, tree,
                              frame);
        return;
    }
    uint light_word = velk_record_light(g, record) + VELK_RECORD_LIGHT_VALUE;
    uint light = velk_light.data[light_word];
    if (light == VELK_LIGHT_NONE || light == VELK_LIGHT_PENDING) return;
    // Inheriting (kLightInherit): the coarser record's pages it lays its own out from are kept.
    if (velk_light_inherits(light)) {
        uint parent = light & ~VELK_LIGHT_INHERIT;
        if (parent < velk_light.data[pc.pool_word + VELK_POOL_PAGES]) velk_light_mark_record(parent);
        return;
    }
    if (light >= VELK_LIGHT_ONE_VALUE) {
        atomicAdd(velk_light.data[pc.pool_word + VELK_POOL_RECORDS_ONE_VALUE], 1u);
        // Asked for by a probe's ray: traced as the claim traces it, from its cluster's sphere or
        // its whole mesh's. A record for rays only (kCutForRays) is its cluster's too.
        if ((light & VELK_LIGHT_ONE_ASKED) == 0u || entry == VELK_CUT_RAY_QUAD || entry == VELK_CUT_STALE) return;
        if (velk_cut_for_rays(entry)) entry &= ~VELK_CUT_FOR_RAYS;
        uint slot = velk_culling.data[record + VELK_RECORD_SLOT];
        uint instance = pc.instances_base + slot;
        if (pc.items_word != VELK_LIGHT_NONE) instance = velk_culling.data[pc.items_word + slot * VELK_PLAIN_ITEM_WORDS];
        if (instance == VELK_LIGHT_NONE) return;
        if (entry == 0xFFFFFFFFu) {
            uint table = velk_culling.data[record + VELK_RECORD_MESH_TABLE];
            velk_light_list_asked(light_word, VELK_LIGHT_TRACE_MESH, record, instance, table, frame);
        } else {
            uint cluster = velk_culling.data[entry + VELK_CLUSTER_ENTRY_TABLE] + velk_culling.data[record + VELK_RECORD_CLUSTER] * VELK_LOD_CLUSTER_WORDS;
            velk_light_list_asked(light_word, VELK_LIGHT_TRACE_CLUSTER, record, instance, cluster, frame);
        }
        return;
    }
    uint pages = velk_light.data[pc.pool_word + VELK_POOL_PAGES];
    if (light >= pages) return;
    atomicAdd(velk_light.data[pc.pool_word + VELK_POOL_RECORDS_PAGED], 1u);
    velk_light_mark_record(light);
    velk_light.data[velk_light_page(pc.pool_word, light) + VELK_PAGE_READ] = 0u;
}
