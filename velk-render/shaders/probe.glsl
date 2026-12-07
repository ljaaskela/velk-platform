#velk_include VELK_ARENA_LIGHT_GLSL
// The probes, their list and their cells are in the light arena (velk_light).
// A probe's square on screen, in pixels a side (kLightProbePixels), which a cell's width follows.
#define VELK_PROBE_PIXELS 16u
// The probe list's words (kProbeListHeaderWords, kProbeListEntryWords): how many probes cast rays,
// the trace's dispatch arguments (a group for each four); the luminance of what the probes' rays
// found this frame, before any ceiling, summed in VELK_PROBE_SUM_SCALE steps, and how many probes
// that sum holds; its mean from the last frame any probe cast rays, a float; then each probe's:
// its index (bits 0 to 22), bit 23 when its cell was woken this frame, its cell's samples before
// (bits 24 to 29: a listed probe's cell holds fewer than VELK_CELL_SETTLED, 64), bit 30 when a
// change near it this frame invalidated its history, and bit 31 when its rays go into its cell; and the cell.
#define VELK_PROBE_LIST_COUNT 0u
#define VELK_PROBE_LIST_ARGS 1u
#define VELK_PROBE_LIST_SUM 4u
#define VELK_PROBE_LIST_SUMMED 5u
#define VELK_PROBE_LIST_MEAN 6u
#define VELK_PROBE_LIST_ENTRIES 8u
#define VELK_PROBE_LIST_ADD 0x80000000u
#define VELK_PROBE_LIST_CHANGED 0x40000000u
#define VELK_PROBE_LIST_HAD 0x3Fu
#define VELK_PROBE_LIST_WOKEN 0x00800000u
#define VELK_PROBE_LIST_INDEX 0x007FFFFFu
// The sum's steps, and the most one probe adds to it: a probe adds at most 16384, so the sum
// cannot wrap below 262144 probes.
#define VELK_PROBE_SUM_SCALE 64.0
#define VELK_PROBE_SUM_MOST 256.0

// A probe's light: `e` the mean radiance arriving at its own normal, weighted by cosine, and for
// each colour the L1 direction of the radiance, three times its mean times the direction.
struct VelkProbeLight {
    vec3 e;
    vec3 r;
    vec3 g;
    vec3 b;
};

VelkProbeLight velk_probe_read(uint at)
{
    vec2 h0 = unpackHalf2x16(velk_light.data[at + VELK_PROBE_LIGHT]);
    vec2 h1 = unpackHalf2x16(velk_light.data[at + VELK_PROBE_LIGHT + 1u]);
    vec2 h2 = unpackHalf2x16(velk_light.data[at + VELK_PROBE_LIGHT + 2u]);
    vec2 h3 = unpackHalf2x16(velk_light.data[at + VELK_PROBE_LIGHT + 3u]);
    vec2 h4 = unpackHalf2x16(velk_light.data[at + VELK_PROBE_LIGHT + 4u]);
    vec2 h5 = unpackHalf2x16(velk_light.data[at + VELK_PROBE_LIGHT + 5u]);
    VelkProbeLight p;
    p.e = vec3(h0.x, h0.y, h1.x);
    p.r = vec3(h1.y, h2.x, h2.y);
    p.g = vec3(h3.x, h3.y, h4.x);
    p.b = vec3(h4.y, h5.x, h5.y);
    return p;
}

// The probe's normal at `at`, octahedral.
vec3 velk_probe_normal(uint at)
{
    vec2 e = unpackSnorm2x16(velk_light.data[at + VELK_PROBE_NORMAL]);
    vec3 n = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (n.z < 0.0) n.xy = (1.0 - abs(n.yx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.y >= 0.0 ? 1.0 : -1.0);
    return normalize(n);
}

vec3 velk_probe_position(uint at)
{
    return vec3(uintBitsToFloat(velk_light.data[at + VELK_PROBE_POSITION]),
                uintBitsToFloat(velk_light.data[at + VELK_PROBE_POSITION + 1u]),
                uintBitsToFloat(velk_light.data[at + VELK_PROBE_POSITION + 2u]));
}

// What a probe at normal `pn` with light `p` brings a surface facing `n`, unclamped: its light at
// its own normal, moved by its directions to `n`. For sums, clamped once after them.
vec3 velk_probe_eval_raw(VelkProbeLight p, vec3 pn, vec3 n)
{
    vec3 d = n - pn;
    return p.e + vec3(dot(p.r, d), dot(p.g, d), dot(p.b, d)) / 3.0;
}

// The same, never below zero.
vec3 velk_probe_eval(VelkProbeLight p, vec3 pn, vec3 n)
{
    return max(velk_probe_eval_raw(p, pn, n), vec3(0.0));
}
