#ifndef VELK_RENDER_VIEW_ENTRY_H
#define VELK_RENDER_VIEW_ENTRY_H

#include <velk-render/ext/render_state.h>
#include <velk-render/interface/intf_view_entry.h>
#include <velk-render/plugin.h>

#include <cstdint>

namespace velk::impl {

/**
 * @brief Concrete `IViewEntry` implementation. Hive-pooled.
 */
class ViewEntry : public ::velk::ext::RenderState<ViewEntry, ::velk::IViewEntry>
{
public:
    VELK_CLASS_UID(::velk::ClassId::ViewEntry, "ViewEntry");

    ::velk::IWindowSurface::Ptr surface() const override { return surface_; }
    void set_surface(::velk::IWindowSurface::Ptr surface) override
    {
        surface_ = std::move(surface);
    }

    ::velk::rect viewport() const override { return viewport_; }
    void set_viewport(::velk::rect viewport) override { viewport_ = viewport; }

    bool batches_dirty() const override { return batches_dirty_; }
    void set_batches_dirty(bool dirty) override { batches_dirty_ = dirty; }

    bool resources_pending() const override { return resources_pending_; }
    void set_resources_pending(bool pending) override { resources_pending_ = pending; }

    int cached_width() const override { return cached_width_; }
    int cached_height() const override { return cached_height_; }
    void set_cached_size(int width, int height) override
    {
        cached_width_ = width;
        cached_height_ = height;
    }

    uint64_t cached_native_handle() const override { return cached_native_handle_; }
    void set_cached_native_handle(uint64_t handle) override
    {
        cached_native_handle_ = handle;
    }

    void notify_view_changed(::velk::RenderStateChange what) override
    {
        notify_render_state_changed(what);
    }

private:
    ::velk::IWindowSurface::Ptr surface_;
    ::velk::rect viewport_{};
    bool batches_dirty_ = true;
    bool resources_pending_ = false;
    int cached_width_ = 0;
    int cached_height_ = 0;
    uint64_t cached_native_handle_ = UINT64_MAX;  ///< UINT64_MAX = unsynced.
};

} // namespace velk::impl

#endif // VELK_RENDER_VIEW_ENTRY_H
