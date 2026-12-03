// VELK_DIRECT_RAYS=1 (debug): sampling a surface's direct light with one shadow ray, as the
// screen's blocks (direct_rays.glsl) and the probes' and reflections' hits
// (light_probes_main.glsl) take it, for shaders after VELK_LIGHT_POOL_GLSL. Each takes its
// surface's lights (velk_light_slots_at), weighs each by what it brings the surface unshadowed in
// its own terms, picks one (velk_direct_pick), casts a ray to it (velk_points_blocked) and takes
// what it brings over the chance it was picked with.

uint velk_direct_hash(uint x)
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

// The slot of the light to sample among VELK_LIGHT_SLOTS lights weighing `weights`, `total` in
// all (above 0), for `h`: each with a chance in proportion to its weight, `chance` the picked one's.
uint velk_direct_pick(float weights[VELK_LIGHT_SLOTS], float total, uint h, out float chance)
{
    float pick = float(h >> 8u) * (1.0 / 16777216.0) * total;
    uint picked = 0u;
    for (uint k = 0u; k < VELK_LIGHT_SLOTS; ++k) {
        if (weights[k] <= 0.0) continue;
        picked = k;
        if (pick < weights[k]) break;
        pick -= weights[k];
    }
    chance = weights[picked] / total;
    return picked;
}
