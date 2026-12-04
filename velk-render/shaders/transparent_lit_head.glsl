layout(push_constant, scalar) uniform VelkPC {
    uint draw_base;
    uint pool_word;          // the light pool, VELK_LIGHT_NONE for none
    float light_pixels;      // kLightPixels
    uint cells_header;       // word of the light header. See CELLS_HEADER
    uint light_count;
    uint lights_base;
    uint env_texture_id;
    vec2 env_params;         // x = intensity, y = rotation_rad
    uint ltc_matrix_id;
    uint ltc_magnitude_id;
    uint ray_counts;         // VELK_TRANSPARENT_DIRECT_RAYS: the direct rays' counts in the debug arena, VELK_LIGHT_NONE for none
    uint probe_cells;        // VELK_TRANSPARENT_DIRECT_RAYS: the probes' cells in the light arena, VELK_LIGHT_NONE for none
} pc;

#define VELK_GLOBALS velk_globals.data[velk_draw_data.data[pc.draw_base].globals_base]
#define CELLS_HEADER pc.cells_header
