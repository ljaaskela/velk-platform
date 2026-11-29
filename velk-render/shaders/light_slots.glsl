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

// How much `light` could bring some place of a sphere at `center` (relative to the camera) of
// `radius`, as velk_light_strength judges a place: from the sphere's nearest point, and for a spot
// light within its cone widened by the sphere, or anywhere when the light is inside it.
float velk_light_strength_sphere(Light light, vec3 center, float radius)
{
    float bright = dot(light.color_intensity.rgb, vec3(0.2126, 0.7152, 0.0722)) * light.color_intensity.a;
    if (light.flags.x == 0u) return bright;
    vec3 to = light.position.xyz - center;
    float d = length(to);
    float dist = max(d - radius, 0.0);
    float range = light.params.x;
    if (range > 0.0 && dist >= range) return 0.0;
    if (light.flags.x == 2u && d > radius && dot(-to / d, light.direction.xyz) <= light.params.z - radius / d) return 0.0;
    float t = range > 0.0 ? 1.0 - dist / range : 1.0 / (1.0 + dist * dist);
    return bright * t * t;
}

// The strongest light velk_light_slots_at last left out, and the strongest it took, for the log.
float g_slots_left_out = 0.0;
float g_slots_strongest = 0.0;

// Whether a light ranked (`tier`, `value`, index `light`) goes before one ranked (`other_tier`,
// `other_value`, `other_light`): a higher tier, then a larger value, then the lower index.
bool velk_light_slot_before(uint tier, float value, uint light, uint other_tier, float other_value, uint other_light)
{
    if (tier != other_tier) return tier > other_tier;
    if (value != other_value) return value > other_value;
    return light < other_light;
}

// The rank of light `i` for a sphere at `center` of `radius`, as velk_light_slot_before compares
// them: tier 2 and its strength at the middle when it reaches the middle, else tier 1 and its
// strength where it reaches the sphere; false when it does not reach the sphere at all.
bool velk_light_slot_rank(uint i, vec3 center, float radius, out uint tier, out float value)
{
    Light light = velk_light_at(pc.lights_base + i);
    float reach = velk_light_strength_sphere(light, center, radius);
    float at_center = velk_light_strength(light, center);
    tier = at_center > 0.0 ? 2u : 1u;
    value = at_center > 0.0 ? at_center : reach;
    return reach > 0.0;
}

// Offers light `i` to the slots velk_light_slots_at fills for a sphere at `center` of `radius`.
void velk_light_slot_offer(uint i, vec3 center, float radius, inout uint slots[VELK_LIGHT_SLOTS],
                           inout uint tiers[VELK_LIGHT_SLOTS], inout float values[VELK_LIGHT_SLOTS])
{
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        if (slots[s] == i) return;
    }
    uint tier;
    float value;
    if (!velk_light_slot_rank(i, center, radius, tier, value)) return;
    const uint last = VELK_LIGHT_SLOTS - 1u;
    if (slots[last] != VELK_LIGHT_NONE) {
        if (!velk_light_slot_before(tier, value, i, tiers[last], values[last], slots[last])) {
            g_slots_left_out = max(g_slots_left_out, value);
            return;
        }
        g_slots_left_out = max(g_slots_left_out, values[last]);
    }
    uint s = last;
    while (s > 0u && (slots[s - 1u] == VELK_LIGHT_NONE
                      || velk_light_slot_before(tier, value, i, tiers[s - 1u], values[s - 1u], slots[s - 1u]))) {
        slots[s] = slots[s - 1u];
        tiers[s] = tiers[s - 1u];
        values[s] = values[s - 1u];
        --s;
    }
    slots[s] = i;
    tiers[s] = tier;
    values[s] = value;
}

// The lights that could bring a sphere at `center` (relative to the camera) of `radius` the most,
// as light indices from pc.lights_base, VELK_LIGHT_NONE in the slots left over. Any light that
// reaches some place of the sphere may take a slot (velk_light_strength_sphere); those that reach
// its centre come first, by their strength there, then those that reach only part of it, by their
// strength at its nearest point; equal ones by the lower index. The same sphere gives the same
// lights in the same slots wherever they are chosen, which a one value's readers rely on.
void velk_light_slots_at(vec3 center, float radius, out uint slots[VELK_LIGHT_SLOTS])
{
    uint tiers[VELK_LIGHT_SLOTS];
    float values[VELK_LIGHT_SLOTS];
    for (uint s = 0u; s < VELK_LIGHT_SLOTS; ++s) {
        slots[s] = VELK_LIGHT_NONE;
        tiers[s] = 0u;
        values[s] = 0.0;
    }
    g_slots_left_out = 0.0;
    radius = max(radius, 0.0);
    // The lights of every grid cell the sphere's box overlaps; every light when it spans more than
    // two cells a side, or there is no grid.
    vec3 world = center + VELK_GLOBALS.cam_pos.xyz;
    float size = velk_light_grid_cell_size();
    ivec3 lo = ivec3(0);
    ivec3 span = ivec3(2);
    if (size > 0.0) {
        lo = ivec3(floor((world - radius) / size));
        span = ivec3(floor((world + radius) / size)) - lo;
    }
    if (any(greaterThan(span, ivec3(1)))) {
        for (uint i = 0u; i < pc.light_count; ++i) velk_light_slot_offer(i, center, radius, slots, tiers, values);
    } else {
        for (int z = 0; z <= span.z; ++z) {
            for (int y = 0; y <= span.y; ++y) {
                for (int x = 0; x <= span.x; ++x) {
                    uint first;
                    vec3 cell = (vec3(lo + ivec3(x, y, z)) + 0.5) * size;
                    uint candidates = velk_light_grid_count(cell, first);
                    for (uint c = 0u; c < candidates; ++c) {
                        velk_light_slot_offer(velk_light_grid_at(first, c), center, radius, slots, tiers, values);
                    }
                }
            }
        }
    }
    g_slots_strongest = values[0];
}
