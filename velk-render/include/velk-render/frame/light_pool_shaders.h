#ifndef VELK_RENDER_FRAME_LIGHT_POOL_SHADERS_H
#define VELK_RENDER_FRAME_LIGHT_POOL_SHADERS_H

#include <velk/string_view.h>

#include <velk-render/frame/light_pool_layout.h>

// The light's shaders: the screen probes, the reflections and what the direct light shares with
// them. Their text is in velk-render/shaders, each file built in as the macro VELK_<NAME>_GLSL that
// its generated header <velk-render/glsl/<name>.inc> defines.

namespace velk {

// The light arena (velk_light, VELK_ARENA_LIGHT_GLSL, which it declares: a shader that writes it
// defines VELK_LIGHT_WRITE or VELK_LIGHT_COHERENT first), the probes' and reflections' counts'
// words (VELK_PROBE_COUNTS), the light's constants and RGB9E5 colours.
#include <velk-render/glsl/arena_light.inc>
#include <velk-render/glsl/light_pool_defs.inc>
#include <velk-render/glsl/rgb9e5.inc>
#define VELK_LIGHT_POOL_GLSL VELK_ARENA_LIGHT_GLSL VELK_LIGHT_LIST_LAYOUT_GLSL VELK_PROBE_COUNTS_GLSL VELK_LIGHT_POOL_DEFS_GLSL VELK_RGB9E5_GLSL

// The lights by where they reach, rebuilt each frame (DeferredPath::build_light_grid), in the
// light arena at the word the light header holds, 0xFFFFFFFF if there is none. Its words: how many
// buckets, a power of two; the size of its cubes, a float; how many lights are listed
// everywhere, and a spare word; those lights; then two words a bucket, where its lights start
// from the grid's first word and how many; then the buckets' lights. A light is listed in the
// cubes its range's box covers, or everywhere. A bucket holds the lights of the cubes that hash
// to it, so it can list lights that do not reach a place in its cube. Follows the declaration
// of CELLS_HEADER.
#include <velk-render/glsl/light_grid.inc>

// The lights a place keeps, for a shader built on the deferred prelude with the light grid
// (VELK_LIGHT_GRID_GLSL): Light, velk_light_at, VELK_GLOBALS and pc.lights_base. Positions are
// relative to the camera.
#include <velk-render/glsl/light_slots.inc>

// The deferred compute shaders' push constants (PC pc), as deferred_compute_prelude_src declares
// them, for a shader that takes the same push constants without the prelude.
#include <velk-render/glsl/deferred_push_constants.inc>

// A ray toward a light from a surface (velk_points_blocked), for the direct rays, the probes'
// and reflections' hits and the blended surfaces' fragments.
#include <velk-render/glsl/light_ray.inc>

// Picking one of a surface's lights to sample its direct light with, for the screen's blocks and
// the probes' and reflections' hits.
#include <velk-render/glsl/direct_sample.inc>

// A probe's light (VELK_PROBE_LIGHT), in the light arena, which it declares: read, written and
// seen from a normal.
#include <velk-render/glsl/probe.inc>

// Writing a probe whole (VELK_PROBE), after VELK_PROBE_GLSL, for a shader that declares the light
// arena writable (VELK_LIGHT_WRITE).
#include <velk-render/glsl/probe_write.inc>

// The probes' cells (kProbeCellSlots), for a shader with VELK_PROBE_GLSL: a cell's words, and
// finding one; taking a slot for one only where the light arena is writable (VELK_LIGHT_WRITE).
#include <velk-render/glsl/probe_cell.inc>

/**
 * The screen probes' gather, in two dispatches. The first, a thread a probe, decides what each
 * probe does with its cell (velk_probes_decide): those that read it are done, those that cast
 * rays go to a list, which sizes the second, an indirect dispatch of four probes of the list a
 * group of kLightProbeGroupThreads, a ray a thread, kLightProbeRays a probe (velk_probes_trace),
 * so that its cost follows the probes that cast rays. The rays are spread over the hemisphere
 * around the probe's normal by cosine: each takes its own quarter of a 4 by 4 grid of directions,
 * a different cell of it each frame so that four frames cover all sixteen, staggered by the
 * probe's place so that each 2 by 2 block of probes covers them all every frame, moved within the
 * cell by a value of the probe's own. A hit brings its direct light from one shadow ray to a light
 * picked by what it brings (velk_probe_direct_sampled) and its indirect light
 * (velk_probe_hit_indirect), times its albedo, and what it gives off; a miss the environment. The
 * probe's light from its rays goes to the ray store; light_probes_filter_src then filters it.
 *
 * A hit's albedo and emission come from its draw's shading summary (velk_probe_surface), so it is
 * composed by compose_rt_trace, without the materials' code. pc.shapes_base is the counts
 * (VELK_PROBE_COUNTS), pc.env.z the light header (where the grid is), pc.env.w the last frame's probe
 * store, pc.extras the ray store, the G-buffer's size (x low, y high), its world position and its
 * normal, pc.more the cells, the frame everything last changed, this frame's change list and the
 * probe list (bit 31 set for the trace). The reflections read the depth pyramid in its arena.
 */
#include <velk-render/glsl/arena_depth_pyramid.inc>
#include <velk-render/glsl/light_probes_main.inc>
#include <velk-render/glsl/light_eval.inc>
#include <velk-render/glsl/light_area.inc>
inline constexpr string_view light_probes_main_src = VELK_LIGHT_PROBES_MAIN_GLSL;

/**
 * The reflections' resolve, after their trace (light_probes_main_src with VELK_REFLECT): a thread a
 * pixel, 8 by 8 a group. The trace left a sample a 2 by 2 block (pc.extras.x), from the block's
 * pixel of this frame. A pixel that reflects finds the last frame's result where its reflection
 * was then: through its image along the view ray, behind the surface by how far the ray went, or
 * for a miss the view ray's direction; else where the surface was. A mirror takes its own sample
 * where it is the pixel traced, else that last result, else its block's sample. A glossy surface
 * takes the samples of the 3 by 3 blocks around, by how much the surfaces they were traced from
 * agree with its own, blended with the last result kept to their spread. Into this frame's result
 * (pc.more.z): the light, and how many frames it holds, 0 for no reflection. Traces nothing:
 * composed after rt_compute_prelude_src alone. pc.extras.y is the G-buffer's size (x low, y
 * high), z its positions, w its normals; pc.more.x its material parameters, y the last frame's
 * result, w not 0 when there is none; pc.env.w the most frames a glossy result blends
 * (kReflectMovingFrames, kReflectSettledFrames).
 */
#include <velk-render/glsl/reflect_resolve.inc>
inline constexpr string_view reflect_resolve_src = VELK_REFLECT_RESOLVE_GLSL;

/**
 * The screen probes' filter, after the gather (light_probes_main_src): a thread a probe. Its light
 * is the mean of its own and its 3 by 3 neighbours' light, each by how near its surface is to the
 * probe's plane and the probe to its, and how much their normals agree. What a probe brings over
 * frames is its cell's (VELK_PROBE_CELL_GLSL), which keeps it in the world while the camera
 * moves. With pc.extras.w 1 it instead lets go of cells no probe read for VELK_CELL_KEEP frames, a
 * thread a slot, after the filter, so that the next gather only takes free slots. Traces nothing:
 * composed after rt_compute_prelude_src alone. pc.extras.x is the ray store, pc.extras.y the
 * G-buffer's size (x low, y high), pc.extras.z this frame's probe store, pc.env.w the cells,
 * pc.more.w the gather's probe list, which it empties.
 */
#include <velk-render/glsl/light_probes_filter.inc>
inline constexpr string_view light_probes_filter_src = VELK_LIGHT_PROBES_FILTER_GLSL;

// The debug arena's binding (VELK_ARENA_DEBUG_GLSL), for the direct rays' counts.
#include <velk-render/glsl/arena_debug.inc>

} // namespace velk

#endif // VELK_RENDER_FRAME_LIGHT_POOL_SHADERS_H
