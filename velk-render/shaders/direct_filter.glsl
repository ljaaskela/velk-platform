#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_SLOTS_GLSL
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_DIRECT_LIGHT_GLSL
// VELK_DIRECT_RAYS=1 (debug): what of its lights gets to each pixel, from the blocks' rays
// (direct_rays.glsl), a thread a pixel. The share the blocks around it found, each by the weight
// of the lights its receiver chose among, taking only receivers on a surface like the pixel's;
// blended into the share the pixel's surface had last frame, where it was on screen on the same
// surface; and whether what is on screen right in front of it keeps its strongest light from it.
// The blocks' words from pc.spare0, this frame's history from pc.spare1, the last frame's from
// pc.spare6, VELK_LIGHT_NONE for none (VELK_DIRECT_LIGHT_GLSL).

// The contact march: its steps and how far it goes, in pixels.
const uint kContactSteps = 16u;
const float kContactPixels = 24.0;

// Whether the receiver at `q` is on a surface like the one at `p` facing `n`, as the soft shadows
// take a pixel (velk_sun_alike).
bool velk_direct_alike(ivec2 q, vec3 p, vec3 n, float dist)
{
    vec3 nq = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], q, 0).xyz;
    if (dot(nq, nq) < 1e-6 || dot(normalize(nq), n) < 0.7) return false;
    vec3 pq = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], q, 0).xyz;
    return abs(dot(n, pq - p)) < 0.05 * length(pq - p) + 0.002 * dist;
}

// Whether a surface on screen is between `p`, lifted by `lift` off its surface facing `n`, and
// the light that way `way`, within kContactPixels of it, or `reach` if that is nearer.
bool velk_direct_contact_march(vec3 p, vec3 n, vec3 way, float reach, float lift, float dist)
{
    GlobalData g = VELK_GLOBALS;
    mat4 vp = g.view_projection;
    float pixels_per_unit = length(vec3(vp[0][1], vp[1][1], vp[2][1])) * g.viewport.y * 0.5;
    float length_along = min(kContactPixels * dist / max(pixels_per_unit, 1e-6), reach);
    vec3 origin = p + (dot(n, n) > 0.0 ? n : way) * lift;
    vec2 size = vec2(float(pc.width), float(pc.height));
    for (uint i = 1u; i <= kContactSteps; ++i) {
        vec3 s = origin + way * (length_along * float(i) / float(kContactSteps));
        vec4 clip = vp * vec4(s, 1.0);
        if (clip.w <= 1e-5) return false;
        vec2 at = (clip.xy / clip.w * 0.5 + 0.5) * size;
        if (any(lessThan(at, vec2(0.0))) || at.x >= size.x || at.y >= size.y) return false;
        ivec2 q = ivec2(at);
        vec3 nq = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], q, 0).xyz;
        if (dot(nq, nq) < 1e-6) continue;
        float ds = length(s);
        float dq = length(texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], q, 0).xyz);
        if (dq < ds && ds - dq < max(0.02 * ds, lift)) return true;
    }
    return false;
}

void main()
{
    uint width = pc.width;
    uint height = pc.height;
    ivec2 coord = ivec2(gl_GlobalInvocationID.xy);
    if (coord.x >= int(width) || coord.y >= int(height)) return;
    uint out_word = pc.spare1 + (uint(coord.y) * width + uint(coord.x)) * VELK_DIRECT_PIXEL_WORDS;

    vec3 n3 = texelFetch(velk_textures[nonuniformEXT(pc.normal_tex_id)], coord, 0).xyz;
    vec4 mat = texelFetch(velk_textures[nonuniformEXT(pc.material_tex_id)], coord, 0);
    uint lighting_mode = uint(mat.b * 255.0 + 0.5);
    // Sky, or a surface that takes no light: no history.
    if (dot(n3, n3) < 1e-6 || lighting_mode == 0u) {
        velk_light.data[out_word] = 0u;
        velk_light.data[out_word + 1u] = 0u;
        velk_light.data[out_word + 2u] = 0u;
        return;
    }
    vec3 p = texelFetch(velk_textures[nonuniformEXT(pc.worldpos_tex_id)], coord, 0).xyz;
    vec3 N = normalize(n3);
    float dist = length(p);
    GlobalData g = VELK_GLOBALS;

    // The last frame's share, where the pixel's surface was on screen then and its history kept
    // the same surface: as far from the camera within 5%, facing the same way within about 25°.
    float before = -1.0;
    uint age = 0u;
    if (pc.spare6 != VELK_LIGHT_NONE) {
        vec3 then_p = p + g.cam_moved;
        vec4 clip = g.prev_view_projection * vec4(then_p, 1.0);
        if (clip.w > 1e-5) {
            vec2 at = (clip.xy / clip.w * 0.5 + 0.5) * vec2(float(width), float(height));
            if (all(greaterThanEqual(at, vec2(0.0))) && at.x < float(width) && at.y < float(height)) {
                uint was = pc.spare6 + (uint(at.y) * width + uint(at.x)) * VELK_DIRECT_PIXEL_WORDS;
                uint word = velk_light.data[was];
                float then_dist = uintBitsToFloat(velk_light.data[was + 1u]);
                uint then_age = velk_direct_age(word);
                if (then_age != 0u && then_dist > 0.0 && abs(then_dist - length(then_p)) < 0.05 * then_dist
                    && dot(velk_direct_unoct(velk_light.data[was + 2u]), N) > 0.9) {
                    before = velk_direct_share(word);
                    age = then_age;
                }
            }
        }
    }

    // The blocks around: 3 by 3 with a history, 5 by 5 without.
    uvec2 blocks = (uvec2(width, height) + 3u) / 4u;
    ivec2 own = coord / 4;
    int reach = before >= 0.0 ? 1 : 2;
    float lit = 0.0;
    float total = 0.0;
    for (int dy = -reach; dy <= reach; ++dy) {
        for (int dx = -reach; dx <= reach; ++dx) {
            ivec2 b = own + ivec2(dx, dy);
            if (b.x < 0 || b.y < 0 || b.x >= int(blocks.x) || b.y >= int(blocks.y)) continue;
            uint word = pc.spare0 + (uint(b.y) * blocks.x + uint(b.x)) * VELK_DIRECT_BLOCK_WORDS;
            float weight = uintBitsToFloat(velk_light.data[word]);
            if (!(weight > 0.0)) continue;
            uint h = velk_direct_block_hash(uvec2(b), blocks.x);
            if (!velk_direct_alike(velk_direct_receiver(uvec2(b), h, width, height), p, N, dist)) continue;
            lit += weight * float(velk_light.data[word + 1u]);
            total += weight;
        }
    }

    // Blended in at 1 / (age + 1), then 1 / VELK_DIRECT_AGE_MAX; with no block and no history,
    // all of it gets through.
    float share = 1.0;
    if (total > 0.0) {
        float now = lit / total;
        share = before >= 0.0 ? mix(before, now, 1.0 / float(min(age + 1u, VELK_DIRECT_AGE_MAX))) : now;
        age = min(age + 1u, VELK_DIRECT_AGE_MAX);
    } else if (before >= 0.0) {
        share = before;
    }

    // What is on screen right in front of the pixel, toward its strongest light (slot 0, as the
    // lighting takes it).
    bool contact = false;
    uint slots[VELK_LIGHT_SLOTS];
    velk_light_slots_at(p, 0.0, slots);
    if (slots[0] != VELK_LIGHT_NONE) {
        Light light = velk_light_at(pc.lights_base + slots[0]);
        float to_light;
        vec3 way = velk_direct_way(light, p, to_light);
        bool stand_in = velk_stand_in_unpack(mat.a) >= 0.0;
        bool two_sided = texelFetch(velk_textures[nonuniformEXT(pc.emissive_tex_id)], coord, 0).a > 0.0;
        vec3 nrm = stand_in ? vec3(0.0) : (two_sided && dot(N, way) < 0.0 ? -N : N);
        if (dot(nrm, nrm) == 0.0 || dot(nrm, way) > 0.0) {
            contact = velk_direct_contact_march(p, nrm, way, to_light * 0.999, velk_point_lift(p), dist);
        }
    }

    velk_light.data[out_word] = velk_direct_pack(share, age, contact);
    velk_light.data[out_word + 1u] = floatBitsToUint(dist);
    velk_light.data[out_word + 2u] = velk_direct_oct(N);
}
