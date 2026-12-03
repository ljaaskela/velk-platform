#ifndef VELK_RENDER_FRAME_RAY_WALK_H
#define VELK_RENDER_FRAME_RAY_WALK_H

#include <velk/string_view.h>

// What rays read beside the culling arena: the ray geometry and the material records as raw words
// (VELK_RAY_GEOMETRY_GLSL), declared here for every shader that traces, compute or fragment.
#include <velk-render/glsl/ray_geometry.inc>
#include <velk-render/glsl/ray_walk.inc>

namespace velk {

/**
 * The walk behind every ray, registered as the "velk_trace.glsl" include. Rays see what a view
 * draws: its kept cuts, through the top tree over their partitions (FrameGlobals::ray_top,
 * kRayTopHeaderWords) and each partition's tree over its records (kCutNodeWords). A record is
 * tested in its instance's own space: a cluster through its triangle tree (its ray header), a
 * deforming mesh's cluster through its triangles as drawn, a whole mesh through its own tree,
 * and an item rays see that its own pass draws through its visual's analytic shape. Nothing in
 * the walk chooses a level of detail: the cut has.
 *
 * The including shader declares velk_cluster_words, velk_mesh_nodes, velk_mesh_static_records
 * and, through velk-ui.glsl, velk_instances, defines VELK_GLOBALS and VELK_TRACE_STACK_SIZE, and
 * includes velk_intersect.glsl before it. Rays are relative to the camera, as positions are.
 */
inline constexpr string_view velk_trace_src = VELK_RAY_WALK_GLSL;

} // namespace velk

#endif // VELK_RENDER_FRAME_RAY_WALK_H
