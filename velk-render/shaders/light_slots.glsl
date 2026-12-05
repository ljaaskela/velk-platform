// How much `light` could bring a place at `at`, as a luminance, whichever way the place faces.
float velk_light_strength(Light light, vec3 at)
{
    float bright = dot(light.color_intensity.rgb, vec3(0.2126, 0.7152, 0.0722)) * light.color_intensity.a;
    if (light.flags.x == 0u) return bright;
    vec3 to = light.position.xyz - at;
    float dist = length(to);
    float range = light.params.x;
    if (range > 0.0 && dist >= range) return 0.0;
    if (light.flags.x == 2u && dot(-to / max(dist, 1e-6), light.direction.xyz) <= light.params.z) return 0.0;
    float t = range > 0.0 ? 1.0 - dist / range : 1.0 / (1.0 + dist * dist);
    return bright * t * t;
}

// Offers light `i` to the slots velk_light_slots_at fills for the place `at`: kept in order of
// strength there, equal ones by the lower index.
void velk_light_slot_offer(uint i, vec3 at, inout uint slots[VELK_LIGHT_SLOTS], inout float values[VELK_LIGHT_SLOTS])
{
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        if (slots[s] == i) return;
    }
    float value = velk_light_strength(velk_light_at(pc.lights_base + i), at);
    if (value <= 0.0) return;
    const uint last = VELK_LIGHT_SLOTS - 1u;
    if (slots[last] != VELK_LIGHT_NONE && !(value > values[last] || (value == values[last] && i < slots[last]))) return;
    uint s = last;
    while (s > 0u && (slots[s - 1u] == VELK_LIGHT_NONE || value > values[s - 1u]
                      || (value == values[s - 1u] && i < slots[s - 1u]))) {
        slots[s] = slots[s - 1u];
        values[s] = values[s - 1u];
        --s;
    }
    slots[s] = i;
    values[s] = value;
}

// The lights that could bring the place `at` (relative to the camera) the most, as light indices
// from pc.lights_base, VELK_LIGHT_NONE in the slots left over: those that reach it, by their
// strength there (velk_light_strength), equal ones by the lower index. The lights of its grid cell,
// or every light when there is no grid.
void velk_light_slots_at(vec3 at, out uint slots[VELK_LIGHT_SLOTS])
{
    float values[VELK_LIGHT_SLOTS];
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        slots[s] = VELK_LIGHT_NONE;
        values[s] = 0.0;
    }
    float size = velk_light_grid_cell_size();
    if (size <= 0.0) {
        for (uint i = 0u; i < pc.light_count; ++i) velk_light_slot_offer(i, at, slots, values);
        return;
    }
    vec3 world = at + VELK_GLOBALS.cam_pos.xyz;
    uint first;
    uint candidates = velk_light_grid_count((floor(world / size) + 0.5) * size, first);
    for (uint c = 0u; c < candidates; ++c) velk_light_slot_offer(velk_light_grid_at(first, c), at, slots, values);
}
