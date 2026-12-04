#define VELK_LIGHT_NONE 0xFFFFFFFFu
#define VELK_LIGHT_SLOTS 8u
// kLightPixels.
#define VELK_LIGHT_PIXELS 4.0

// A read pixel's probes (VELK_DEBUG_PROBE_READS), floats as their bits. From the lighting: the
// frame (present counter), then for each of the 3 by 3 probes it reads, its index (VELK_LIGHT_NONE
// for none), its weight and the luminance of its light seen from the pixel's normal, 9 words each
// kind. From the decide, for the probe whose square holds the pixel, from VELK_PROBE_READ_DECIDE:
// the frame, its mode, its cell's samples, whether a change woke it, the samples it went on from
// and its cell. From the trace, from VELK_PROBE_READ_TRACE, for that probe or else the probe that
// added to its cell this frame: the frame, whether it added to its cell, the samples it went on
// from, the cell, the cell's light before (3) and after (3), the probe, and the most emission a
// ray counted (velk_probe_emission_ceiling). Then its rays, VELK_PROBE_READ_RAY_WORDS each from
// VELK_PROBE_READ_RAYS: hit and lit (bits 0 and 1) and where the hit's indirect light came from
// (bits 8 on: 1 cell, 2 last frame's probe, 4 sky); the distance; emission (3); albedo times
// direct (3); albedo times indirect (3); the light that gave the direct light, how much
// (luminance, before albedo) and how far from the hit it is; a spare word. Then, from
// VELK_PROBE_READ_RAW, the 3 by 3 probes' own light before the filter, as the decide or the trace
// wrote it: the luminance of each, then how it got it (0 its rays alone, 1 read from its cell,
// 2 added to its cell) with its samples from bit 8.
#define VELK_PROBE_READ_WORDS 128u
#define VELK_PROBE_READ_RAW 110u
#define VELK_PROBE_READ_DECIDE 32u
#define VELK_PROBE_READ_TRACE 38u
#define VELK_PROBE_READ_RAYS 50u
#define VELK_PROBE_READ_RAY_WORDS 15u
