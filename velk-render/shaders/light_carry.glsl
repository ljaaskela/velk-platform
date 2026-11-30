#version 450
#define VELK_LIGHT_WRITE
#include "velk.glsl"

layout(local_size_x = 64) in;

layout(push_constant) uniform PC {
    uint cut_word;      // the view's kept cut, in the culling arena
    uint globals_base;  // the view's, whose record_light is the light of the cut's records
} pc;

#velk_include VELK_ARENA_LIGHT_GLSL
#velk_include VELK_LIGHT_TABLE_WORDS_GLSL
#velk_include VELK_LIGHT_POOL_DEFS_GLSL

// A thread an entry of the cut's carry list (VELK_CARRY_LIST): the light of the place written,
// from the record it was. The same record: its light as it was. Finer detail where a coarser
// record was: a traced one value as it is, points by their page (kLightInherit), anything else
// none, and its indirect light and the way it faces as they were. Nothing before it: none.
void main()
{
    uint cut = pc.cut_word;
    uint list = velk_culling.data[cut + VELK_CUT_CARRY_WORD];
    uint i = gl_GlobalInvocationID.x;
    if (i >= min(velk_culling.data[list + VELK_CARRY_LIST_COUNT], velk_culling.data[cut + VELK_CUT_CAPACITY])) return;
    uint e = list + VELK_CARRY_LIST_ENTRIES + i * VELK_CARRY_WORDS;
    uint place = velk_culling.data[e + VELK_CARRY_PLACE];
    uint source = velk_culling.data[e + VELK_CARRY_SOURCE];
    uint kind = source >> VELK_CARRY_KIND_SHIFT;
    uint from = source & ((1u << VELK_CARRY_KIND_SHIFT) - 1u);
    uint table = velk_globals.data[pc.globals_base].record_light;
    if (table == 0xFFFFFFFFu) return;
    uint entries = velk_light.data[table];
    if (place >= entries) return;
    uint light = VELK_LIGHT_NONE;
    uint radiance = VELK_LIGHT_NONE;
    uint radiance_dir = 0u;
    if (kind != VELK_CARRY_NONE && from < entries) {
        uint was = table + 1u + from * VELK_RECORD_LIGHT_WORDS;
        uint had = velk_light.data[was + VELK_RECORD_LIGHT_VALUE];
        if (kind == VELK_CARRY_EXACT) {
            light = had;
        } else if (had >= VELK_LIGHT_ONE_VALUE && had < VELK_LIGHT_PENDING && (had & VELK_LIGHT_ONE_TRACED) != 0u) {
            light = had;
        } else if (had < VELK_LIGHT_INHERIT) {
            light = VELK_LIGHT_INHERIT | had;
        }
        radiance = velk_light.data[was + VELK_RECORD_LIGHT_RADIANCE];
        radiance_dir = velk_light.data[was + VELK_RECORD_LIGHT_RADIANCE_DIR];
    }
    uint to = table + 1u + place * VELK_RECORD_LIGHT_WORDS;
    velk_light.data[to + VELK_RECORD_LIGHT_VALUE] = light;
    velk_light.data[to + VELK_RECORD_LIGHT_RADIANCE] = radiance;
    velk_light.data[to + VELK_RECORD_LIGHT_RADIANCE_DIR] = radiance_dir;
}
