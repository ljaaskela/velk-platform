#ifndef VELK_RENDER_FRAME_DEBUG_SWITCHES_H
#define VELK_RENDER_FRAME_DEBUG_SWITCHES_H

#include <cstdint>
#include <cstdlib>

// Diagnostic switches that make rare cases happen on a chosen frame. Each is read from the
// environment once; when it is not set, nothing it would do runs.

namespace velk {

/// Reads up to @p count unsigned numbers, comma separated, from the environment variable
/// @p name into @p out. Returns how many it read: 0 when it is not set.
inline uint32_t env_uint_list(const char* name, uint64_t* out, uint32_t count)
{
#ifdef _WIN32
    char* val = nullptr;
    size_t len = 0;
    if (_dupenv_s(&val, &len, name) != 0 || !val) return 0u;
    const char* text = val;
#else
    const char* text = std::getenv(name);
    if (!text) return 0u;
#endif
    uint32_t read = 0;
    const char* at = text;
    while (read < count && *at) {
        char* end = nullptr;
        const unsigned long long n = std::strtoull(at, &end, 10);
        if (end == at) break;
        out[read++] = n;
        if (*end != ',') break;
        at = end + 1;
    }
#ifdef _WIN32
    std::free(val);
#endif
    return read;
}

/// VELK_HOLD_MESH=<triangles>,<nth>,<release frame>: the renderer's upload sweep keeps the nth
/// mesh buffer it sees with that many triangles (its index bytes over 12), counted from 1, off
/// the GPU until the frame counter reaches the release frame. `triangles` is 0 when not set.
struct HoldMeshSwitch
{
    uint32_t triangles = 0;
    uint32_t nth = 1;
    uint64_t release = 0;
};

inline const HoldMeshSwitch& hold_mesh_switch()
{
    static const HoldMeshSwitch value = [] {
        HoldMeshSwitch s;
        uint64_t v[3] = {};
        if (env_uint_list("VELK_HOLD_MESH", v, 3) == 3 && v[0] != 0u) {
            s.triangles = static_cast<uint32_t>(v[0]);
            s.nth = v[1] != 0u ? static_cast<uint32_t>(v[1]) : 1u;
            s.release = v[2];
        }
        return s;
    }();
    return value;
}

/// VELK_SKIP_VIEW=<view index>,<from>,<to>: the renderer leaves the view at that index of its
/// views out of frames from to to, both included. `on` is false when not set.
struct SkipViewSwitch
{
    bool on = false;
    uint32_t view = 0;
    uint64_t from = 0;
    uint64_t to = 0;
};

inline const SkipViewSwitch& skip_view_switch()
{
    static const SkipViewSwitch value = [] {
        SkipViewSwitch s;
        uint64_t v[3] = {};
        if (env_uint_list("VELK_SKIP_VIEW", v, 3) == 3) {
            s.on = true;
            s.view = static_cast<uint32_t>(v[0]);
            s.from = v[1];
            s.to = v[2];
        }
        return s;
    }();
    return value;
}

/// VELK_RESOURCES_LOG=1: the renderer logs, once a second, how many frames its upload sweep found
/// a resource that became resident or had its storage replaced, and how many such resources;
/// render paths log each view change they receive other than a camera move.
inline bool resources_log_switch()
{
    static const bool value = [] {
        uint64_t v[1] = {};
        return env_uint_list("VELK_RESOURCES_LOG", v, 1) == 1 && v[0] != 0u;
    }();
    return value;
}

/// VELK_QUAD_REBUILD=<frame>: on that frame the scene's quad trees are built again as they
/// are, which gives each a new generation, and each view's light pass records its node light
/// as it is after its reset (DeferredPath's node light snapshot). `on` is false when not set.
struct QuadRebuildSwitch
{
    bool on = false;
    uint64_t frame = 0;
};

inline const QuadRebuildSwitch& quad_rebuild_switch()
{
    static const QuadRebuildSwitch value = [] {
        QuadRebuildSwitch s;
        uint64_t v[1] = {};
        if (env_uint_list("VELK_QUAD_REBUILD", v, 1) == 1) {
            s.on = true;
            s.frame = v[0];
        }
        return s;
    }();
    return value;
}

} // namespace velk

#endif // VELK_RENDER_FRAME_DEBUG_SWITCHES_H
