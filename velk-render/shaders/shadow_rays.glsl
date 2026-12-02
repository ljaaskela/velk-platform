#velk_include VELK_LIGHT_POOL_GLSL
#velk_include VELK_LIGHT_RAY_GLSL
#velk_include VELK_SHADOW_SOFT_GLSL
// The soft shadows' rays, between the packing and the tiles: a group a tile the packing listed to
// ray, a thread a pixel. Each light the packing marked VELK_SHADOW_RAY, where the points of light
// cannot place its edge at the pixel, takes what a ray from the pixel to the light's centre finds:
// all of it or none, and how far away what is in the way is, which the softening spreads over the
// penumbra as it does the points'. The mark stays, so that the softening keeps the ray's value
// where it does not spread it. pc.spare0 is the soft shadows' first word.

shared uint s_ray_flags;

void main()
{
    uint base = pc.spare0;
    uint width = velk_light.data[base + VELK_SHADOW_WIDTH];
    uint height = velk_light.data[base + VELK_SHADOW_HEIGHT];
    uint pixels = width * height;
    uint tiles_x = (width + VELK_SHADOW_TILE - 1u) / VELK_SHADOW_TILE;
    uint tiles = tiles_x * ((height + VELK_SHADOW_TILE - 1u) / VELK_SHADOW_TILE);
    uint listed = min(velk_light.data[base + VELK_SHADOW_RAY_LISTED], tiles);
    // Past 65535 tiles, a group takes every 65535th.
    for (uint n = gl_WorkGroupID.x; n < listed; n += 65535u) {
        uint tile = velk_light.data[velk_shadow_ray_list_word(base, pixels, tiles) + n];
        if (gl_LocalInvocationIndex == 0u) s_ray_flags = 0u;
        barrier();
        ivec2 coord = ivec2(int(tile % tiles_x), int(tile / tiles_x)) * int(VELK_SHADOW_TILE) + ivec2(gl_LocalInvocationID.xy);
        uint flags = 0u;
        if (uint(coord.x) < width && uint(coord.y) < height) {
            uint at = velk_shadow_pack_word(base, uint(coord.y) * width + uint(coord.x));
            vec2 uv = (vec2(coord) + 0.5) / vec2(float(pc.width), float(pc.height));
            vec3 p = velk_texture(pc.worldpos_tex_id, uv).xyz;
            vec3 n3 = velk_texture(pc.normal_tex_id, uv).xyz;
            bool stand_in = velk_stand_in_unpack(velk_texture(pc.material_tex_id, uv).a) >= 0.0;
            bool two_sided = velk_texture(pc.emissive_tex_id, uv).a > 0.0;
            // A stand-in for small pieces faces every way (velk_points_blocked).
            vec3 nrm = stand_in || dot(n3, n3) < 1e-6 ? vec3(0.0) : normalize(n3);
            float lift = velk_point_lift(p);
            for (uint j = 0u; j < VELK_SHADOW_LIGHTS; ++j) {
                uint packed = velk_light.data[at + j];
                if (!velk_shadow_rayed(packed)) continue;
                uint light = velk_shadow_light(packed);
                if (light >= pc.light_count) continue;
                bool blocked = velk_points_blocked(velk_light_at(pc.lights_base + light), p, nrm, lift, two_sided) > 0.0;
                uint code = blocked && velk_light_code_blocked(g_points_code) ? g_points_code : 0u;
                velk_light.data[at + j] = velk_shadow_pack(light, blocked ? 0.0 : 1.0, code) | VELK_SHADOW_RAY;
                flags |= blocked ? VELK_SHADOW_TILE_SHADOW : VELK_SHADOW_TILE_LIT;
            }
        }
        if (flags != 0u) atomicOr(s_ray_flags, flags);
        barrier();
        if (gl_LocalInvocationIndex == 0u && s_ray_flags != 0u) {
            atomicOr(velk_light.data[velk_shadow_tile_word(base, pixels, tile)], s_ray_flags);
        }
    }
}
