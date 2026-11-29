#ifndef VELK_RENDER_INTF_GPU_COMMAND_BUFFER_H
#define VELK_RENDER_INTF_GPU_COMMAND_BUFFER_H

#include <velk/api/math_types.h>
#include <velk/array_view.h>
#include <velk/interface/intf_interface.h>
#include <velk/uid.h>

#include <cstdint>

namespace velk {

// Forward declarations: the handle / draw / dispatch types live in
// `intf_render_backend.h` (they're part of the backend's vocabulary).
// Including that header here would create a cycle since it returns
// `IGpuCommandBuffer::Ptr` — keep the forward decls.
struct DrawCall;
struct DispatchCall;
class IGpuBuffer;
class IGpuTexture;
class IRenderTextureGroup;
using TextureId = uint32_t;

/// Kinds of GPU work, for ordering one kind's work after another's (`record_barrier`, and what
/// a render pass declares).
enum class GpuWork : uint32_t
{
    None = 0,
    Compute = 1u << 0,  ///< Compute shader reads and writes of storage buffers and images.
    Graphics = 1u << 1, ///< Vertex, index and fragment shader reads and writes, attachment loads and stores.
    Indirect = 1u << 2, ///< Reads of indirect draw and dispatch arguments.
    Transfer = 1u << 3, ///< Copies, clears and buffer updates.
    All = Compute | Graphics | Indirect | Transfer,
};

constexpr GpuWork operator|(GpuWork a, GpuWork b)
{
    return static_cast<GpuWork>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
constexpr GpuWork operator&(GpuWork a, GpuWork b)
{
    return static_cast<GpuWork>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}
constexpr GpuWork operator~(GpuWork a)
{
    return static_cast<GpuWork>(~static_cast<uint32_t>(a) & static_cast<uint32_t>(GpuWork::All));
}
inline GpuWork& operator|=(GpuWork& a, GpuWork b)
{
    return a = a | b;
}
inline GpuWork& operator&=(GpuWork& a, GpuWork b)
{
    return a = a & b;
}
/// Whether @p w names any kind of work.
constexpr bool any(GpuWork w)
{
    return w != GpuWork::None;
}

/// One dependency of a render pass on earlier work: the work of @p after kinds in the pass
/// waits for earlier work of @p before kinds, and sees what it wrote.
struct GpuWait
{
    GpuWork before = GpuWork::All;
    GpuWork after = GpuWork::All;
};

/// One color attachment for `record_begin_rendering`.
struct ColorAttachment
{
    IGpuTexture* texture = nullptr;       ///< Renderable / storage texture to draw into.
    bool clear = true;                    ///< true → clear at begin; false → load existing.
    float clear_color[4] = {0, 0, 0, 1};  ///< Used when clear == true.
};

/// Optional depth attachment for `record_begin_rendering`.
struct DepthAttachment
{
    IGpuTexture* texture = nullptr;       ///< Depth (or depth-stencil) texture.
    bool clear = true;
    float clear_depth = 0.0f;             ///< The far plane, since depth is reversed.
    uint32_t clear_stencil = 0;
    bool store = true;                    ///< false when nothing reads the depth after the pass.
};


/**
 * @brief Pre-recorded sequence of GPU commands.
 *
 * Producers (render paths) record once when their pass content
 * changes; the render graph executor replays via
 * `IRenderBackend::execute(cmd)` each frame. This replaces the
 * legacy `GraphOp` flow where the executor walked an op list and
 * the backend translated each op every frame — moving the
 * translation work to "when the pass changes" instead of "every
 * frame".
 *
 * Maps onto Vulkan secondary command buffers, D3D12 command lists /
 * bundles, Metal indirect command buffers. The interface is
 * deliberately narrow: a recording lifecycle (`begin_recording` /
 * `end_recording`) plus the `record_*` family.
 *
 * Lifetime: producers hold `IGpuCommandBuffer::Ptr` in their cached
 * pass state. Dropping the Ptr releases the underlying backend
 * handle through the standard hive-pool destruction; the backend
 * defers the actual free until the in-flight frame completes (so
 * the GPU is never asked to read a freed cmd buffer).
 *
 * Recording is single-shot per call: `begin_recording` resets any
 * previous content. Re-record by calling `begin_recording` again.
 */
class IGpuCommandBuffer
    : public Interface<IGpuCommandBuffer, IInterface,
                       VELK_UID("84f711bf-cb74-4b90-ad55-531121e17c44")>
{
public:
    /// Begin recording a fresh command sequence. Any previously
    /// recorded content is discarded.
    virtual void begin_recording() = 0;

    /// Finish recording. The buffer is now executable via
    /// `IRenderBackend::execute`.
    virtual void end_recording() = 0;

    /// @name Debug labels.
    ///
    /// Push a labeled region inside the cmd buffer. RenderDoc / Nsight
    /// group nested events under the label name; useful for marking
    /// per-producer phases ("ForwardPath: opaque", "Tonemap"). Calls
    /// no-op when the backend's debug-utils extension isn't loaded.
    /// Pairs must nest properly: every push needs a matching pop
    /// before `end_recording`.
    /// @{

    virtual void push_label(const char* name) = 0;
    virtual void pop_label() = 0;

    /// @}

    /// @name Inside-renderpass commands.
    ///
    /// Valid only on cmd buffers created with a non-zero target_id
    /// (the buffer is bound to a render pass for inheritance). The
    /// backend may reject these on a compute-only cmd buffer.
    /// @{

    /// Set the viewport + scissor for subsequent draws. Zero
    /// width/height means "full target" (filled in by the backend
    /// from the current target's dims).
    virtual void set_viewport(rect viewport) = 0;

    /// Record the given draw calls into the buffer. Each `DrawCall`
    /// is bound + drawn in order (BindPipeline + PushConstants +
    /// optional BindIndexBuffer + DrawIndirectCount).
    virtual void record_draws(array_view<const DrawCall> calls) = 0;

    /// @}

    /// @name Dynamic rendering
    ///
    /// Producer-driven attachment binding via `vkCmdBeginRendering` /
    /// `vkCmdEndRendering`. Replaces the legacy
    /// `IRenderBackend::begin_pass` overloads + render-pass /
    /// framebuffer cache plumbing. The cmd buffer becomes
    /// self-contained: producers record begin → draws → end inside
    /// one secondary, no inheritance render pass required.
    /// @{

    /// Begin a dynamic-rendering pass into @p colors (and optional
    /// @p depth). All textures must have been created with
    /// renderable / color-attachment / storage usage; depth must be
    /// a depth-format texture. Layout transitions to / from
    /// COLOR_ATTACHMENT_OPTIMAL / DEPTH_ATTACHMENT_OPTIMAL are
    /// handled by the backend.
    virtual void record_begin_rendering(
        array_view<const ColorAttachment> colors,
        const DepthAttachment* depth) = 0;

    /// End a dynamic-rendering pass started with `record_begin_rendering`.
    virtual void record_end_rendering() = 0;

    /// @}

    /// @name Outside-renderpass commands.
    /// @{

    /// Record a compute dispatch.
    virtual void record_dispatch(const DispatchCall& call) = 0;

    /// Record a compute dispatch whose group counts are three words at @p offset in
    /// @p args. The call's own group counts are ignored. Barriers are up to the caller.
    virtual void record_dispatch_indirect(const DispatchCall& call, IGpuBuffer* args, uint64_t offset) = 0;

    /// Makes the work of @p after kinds recorded after this wait for the work of @p before
    /// kinds recorded before it, and see what that work wrote. Orders work within a pass;
    /// the graph orders passes by what they declare (IRenderPass::waits).
    virtual void record_barrier(GpuWork before, GpuWork after) = 0;

    /// Ends a timed region of the pass, from the previous call (or the pass's start) to the
    /// work recorded so far, labeled @p label: it shows in the backend's GPU timings under the
    /// pass's own. Adds no barrier. @p label must outlive the recording (a static literal).
    /// Only a few marks a pass are kept; ones past that are ignored.
    virtual void record_timestamp(const char* label) = 0;

    /// Copy @p size bytes between buffers.
    virtual void record_copy_buffer(IGpuBuffer* src, uint64_t src_offset, IGpuBuffer* dst, uint64_t dst_offset,
                                    uint64_t size) = 0;

    /// Fill @p size bytes of a buffer with zero. Both must be multiples of 4.
    virtual void record_clear_buffer(IGpuBuffer* buffer, uint64_t offset, uint64_t size) = 0;

    /// Record a blit from a storage / renderable texture into another
    /// renderable / sampleable texture. Source layout restored; dest
    /// ends in SHADER_READ_ONLY.
    virtual void record_blit_to_texture(IGpuTexture& source,
                                        IGpuTexture& dest,
                                        rect dst_rect) = 0;

    /// @}
};

} // namespace velk

#endif // VELK_RENDER_INTF_GPU_COMMAND_BUFFER_H
