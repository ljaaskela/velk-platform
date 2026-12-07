#ifndef VELK_RENDER_PATH_DEFERRED_SWITCHES_H
#define VELK_RENDER_PATH_DEFERRED_SWITCHES_H

#include <velk-render/frame/direct_light_layout.h>
#include <velk-render/frame/light_pool_layout.h>

#include <cstdint>

namespace velk {

/// The debug switches the deferred path reads from the environment, once, when it is made (each
/// is described where deferred_debug.cpp reads it, DeferredPath::read_switches). All off when none
/// is set.
struct DeferredSwitches
{
    uint32_t visibility_debug = 0;       ///< VELK_VISIBILITY_DEBUG
    uint32_t visibility_debug_from = 0;  ///< VELK_VISIBILITY_DEBUG_FROM
    uint32_t tiny_pixels = 0;            ///< VELK_TINY_PIXELS
    bool tiny_two_pass = false;          ///< VELK_TINY_TWO_PASS
    bool no_occlusion = false;           ///< VELK_NO_OCCLUSION
    bool test_diagnostics = false;       ///< VELK_TEST_DIAGNOSTICS
    bool test_flicker_view = false;      ///< VELK_TEST_FLICKER_VIEW
    bool test_flicker_albedo = false;    ///< VELK_TEST_FLICKER_SOURCE=albedo
    bool test_tiles_up = false;          ///< VELK_TEST_TILES_UP
    bool mesh_trace = false;             ///< VELK_MESH_TRACE
    uint64_t lighting_term = 0;          ///< VELK_LIGHTING_TERM: 1 direct, 2 indirect, 3 reflect, 4 ao
    uint64_t lighting_skip = 0;          ///< VELK_LIGHTING_SKIP: 1 probes, 2 transmission, 3 direct, 4 indirect, 5 env, 6 probe reflections
    bool no_indirect_stand_in = false;   ///< VELK_NO_INDIRECT_STAND_IN
    bool no_gtao = false;                ///< VELK_NO_GTAO
    bool probe_counts = false;           ///< VELK_PROBE_COUNTS
    bool probe_single_update = false;    ///< VELK_PROBE_SINGLE_UPDATE
    bool probe_prior_counts = false;     ///< VELK_PROBE_PRIOR_COUNTS
    bool no_probe_prior = false;         ///< VELK_NO_PROBE_PRIOR
    bool probes_own_rays = false;        ///< VELK_PROBES_OWN_RAYS
    bool light_reads = false;            ///< VELK_LIGHT_READ names a pixel
    uint32_t light_read_pixels[kLightReadPixels] = {};
    bool light_change_log = false;       ///< VELK_LIGHT_CHANGE_LOG
    uint32_t light_changes_room = kLightChanges;  ///< VELK_LIGHT_CHANGES_ROOM
    uint64_t light_log_every = 0;        ///< VELK_LIGHT_LOG_EVERY: 0 for no periodic light log
    bool direct_ray_counts = false;      ///< VELK_DIRECT_RAY_COUNTS
    bool no_direct_ris = false;          ///< VELK_NO_DIRECT_RIS
    bool direct_closest = false;         ///< VELK_DIRECT_CLOSEST
    bool direct_receiver_cycle = false;  ///< VELK_DIRECT_RECEIVER_CYCLE
    uint32_t direct_hold_from = 0;       ///< VELK_DIRECT_HOLD_FROM
    bool direct_all_moving = false;      ///< VELK_DIRECT_ALL_MOVING
    bool direct_trace = false;           ///< VELK_DIRECT_TRACE names a pixel
    uint32_t direct_trace_pixels[kDirectTracePixels] = {0xFFFFFFFFu, 0xFFFFFFFFu};
    bool direct_gradient = false;        ///< VELK_DIRECT_GRADIENT
    uint32_t direct_gradient_rect[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};  ///< VELK_DIRECT_GRADIENT_RECT
    bool d1_camera_place = false;        ///< VELK_D1_CAMERA_PLACE
    bool direct_reuse = false;           ///< VELK_DIRECT_REUSE
    uint32_t direct_reuse_rect[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};     ///< VELK_DIRECT_REUSE_RECT
    uint64_t direct_reuse_from = 60;     ///< VELK_DIRECT_REUSE_FROM
};

} // namespace velk

#endif // VELK_RENDER_PATH_DEFERRED_SWITCHES_H
