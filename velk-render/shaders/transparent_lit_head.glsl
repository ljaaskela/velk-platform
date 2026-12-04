layout(push_constant, scalar) uniform VelkPC {
    uint draw_base;
    uint cells_header;       // word of the light header. See CELLS_HEADER
    uint light_count;
    uint lights_base;
    uint env_texture_id;
    vec2 env_params;         // x = intensity, y = rotation_rad
    uint ltc_matrix_id;
    uint ltc_magnitude_id;
    uint ray_counts;         // VELK_DIRECT_RAY_COUNTS: the direct rays' counts in the debug arena, VELK_LIGHT_NONE for none
    uint probe_cells;        // the probes' cells in the light arena, VELK_LIGHT_NONE for none
} pc;

#define VELK_GLOBALS velk_globals.data[velk_draw_data.data[pc.draw_base].globals_base]
#define CELLS_HEADER pc.cells_header
