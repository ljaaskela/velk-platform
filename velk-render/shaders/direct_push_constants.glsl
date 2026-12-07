// The direct light's passes' push constants, each its own, on the deferred prelude in place of
// deferred_push_constants.glsl: VELK_DIRECT_RAYS_PC for the rays (direct_rays.glsl),
// VELK_DIRECT_FILTER_PC for the filter (direct_filter.glsl). The CPU mirrors are DirectRaysPushC and
// DirectFilterPushC (direct_light.h), which assert each offset. The prelude's and its includes'
// fields keep their names: globals_base (VELK_GLOBALS), lights_base, env_texture_id and env_params
// (surface_light.glsl), width, height, normal_tex_id and worldpos_tex_id (direct_light.glsl); the
// rays' light_count and cells_header (the light grid) and the LTC tables (deferred_area_light.glsl).
// Words named *_word, blocks, changes, history, table index the arena their comment names;
// kLightNone (0xFFFFFFFF) is none.
#velk_include VELK_DIRECT_LAYOUT_GLSL
#if defined(VELK_DIRECT_RAYS_PC)
layout(push_constant, scalar) uniform PC {
    uint globals_base;         // 0   the view's FrameGlobals index
    uint width;                // 4
    uint height;               // 8
    uint light_count;          // 12
    uint lights_base;          // 16  index into velk_lights (set = 1 slot 5)
    uint cells_header;         // 20  light arena: the light header. See CELLS_HEADER
    vec2 env_params;           // 24  x = intensity, y = rotation in radians
    uint env_texture_id;       // 32
    uint albedo_tex_id;        // 36  G-buffer textures
    uint normal_tex_id;        // 40
    uint worldpos_tex_id;      // 44
    uint material_tex_id;      // 48
    uint emissive_tex_id;      // 52
    uint specular_tex_id;      // 56
    uint ltc_matrix_id;        // 60  LTC transform table; 0 = area specular off
    uint ltc_magnitude_id;     // 64  LTC energy / Fresnel table
    uint blocks_word;          // 68  light arena: the blocks' words (VELK_DIRECT_LIGHT_GLSL)
    uint changes_now;          // 72  light arena: this frame's change list
    uint changes_last;         // 76  light arena: last frame's change list
    uint fast_table;           // 80  light arena: VELK_DIRECT_FAST's sample places
    uint counts_word;          // 84  debug arena: this frame's slot of the ray counts
    uint trial_word;           // 88  debug arena: this frame's slot of the gradient's or reuse trial's counts
    uint trial_rect[2];        // 92  the trial's rectangle: its two corners, x | y << 16
    uint vis_table;            // 100 light arena: cell-light visibility hash table (VELK_DIRECT_VIS_BUCKETS)
} pc;
#elif defined(VELK_DIRECT_FILTER_PC)
layout(push_constant, scalar) uniform PC {
    uint globals_base;         // 0   the view's FrameGlobals index
    uint width;                // 4
    uint height;               // 8
    uint lights_base;          // 12  index into velk_lights (set = 1 slot 5)
    vec2 env_params;           // 16  x = intensity, y = rotation in radians
    uint env_texture_id;       // 24
    uint albedo_tex_id;        // 28  G-buffer textures
    uint normal_tex_id;        // 32
    uint worldpos_tex_id;      // 36
    uint material_tex_id;      // 40
    uint specular_tex_id;      // 44
    uint blocks_word;          // 48  light arena: the blocks' words (VELK_DIRECT_LIGHT_GLSL)
    uint history_out;          // 52  light arena: the history this frame writes
    uint history_last;         // 56  light arena: last frame's history
    uint counts_word;          // 60  debug arena: the filter's part of this frame's ray counts slot
    uint trace_word;           // 64  debug arena: VELK_DIRECT_TRACE's records
    uint trace_pixels[VELK_DIRECT_TRACE_PIXELS];      // 68  VELK_DIRECT_TRACE's pixels, x | y << 16
} pc;
#endif
