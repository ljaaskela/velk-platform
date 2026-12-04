// A ray toward a light from a surface, for shaders that have the walk.

uint g_rays = 0u;        // the rays this thread cast

// Whether the light of `light` is kept from `p` (facing `n`, `lift` off its surface): 1 where
// something is in the way of a ray to its centre (along its direction for a directional light),
// patches of small members on the way (VELK_CUT_RAY_QUAD) counting when they block more than
// half; 0 where nothing is.
float velk_points_blocked(Light light, vec3 p, vec3 n, float lift, bool two_sided)
{
    vec3 dir;
    float t_max = 1e30;
    if (light.flags.x == 0u) {
        dir = normalize(-light.direction.xyz);
    } else {
        vec3 to = light.position.xyz - p;
        float dist = length(to);
        dir = to / max(dist, 1e-6);
        t_max = dist * 0.999;
    }
    // Facing away, the surface is in its own way. A stand-in for small pieces (`n` of no length)
    // faces every way: its ray starts off it toward the light. One seen from both sides
    // (`two_sided`) is lit on the side the light is on, from that side.
    bool faces = dot(n, n) > 0.0;
    if (two_sided && dot(n, dir) < 0.0) n = -n;
    if (faces && dot(n, dir) <= 0.0) return 1.0;
    Ray ray;
    ray.origin = p + (faces ? n : dir) * lift;
    ray.dir = dir;
    ++g_rays;
    return trace_visibility(ray, max(t_max - lift, 0.0)) > 0.5 ? 0.0 : 1.0;
}

// How far off a surface at `p`, relative to the camera, its rays start: a share of the light
// spacing there, so that it does not shadow itself and still sees what stands on it.
float velk_point_lift(vec3 p)
{
    GlobalData g = VELK_GLOBALS;
    mat4 vp = g.view_projection;
    float spacing = VELK_LIGHT_PIXELS / max(length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5, 1e-6);
    return max(0.05 * spacing * length(p), length(p) * 1e-4);
}
