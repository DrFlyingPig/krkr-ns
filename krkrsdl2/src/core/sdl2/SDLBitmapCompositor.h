/* SPDX-License-Identifier: MIT */
#pragma once
#include <SDL.h>
#include <cstdint>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>
#include "LoadedBitmapSource.h"
#include "ExternalBitmapAuthority.h"

namespace krkrns
{
// Pixels are native KiriKiri BGRA words. row0 is the logical top row and
// pitch may be negative; these raw fields never invoke engine accessors.
struct BitmapView
{
    const void* storage = nullptr;
    std::uint64_t serial = 0;
    std::uint64_t version = 0;
    std::uint8_t* row0 = nullptr;
    int width = 0, height = 0, pitch = 0, bpp = 32;
    bool volatileCPU = false;
    // Optional allocation-owned latch. Only registered GPU write targets
    // need CPU read synchronization; cached CPU source textures do not.
    std::atomic<bool>* gpuWriteTracked = nullptr;
    LoadedBitmapSource sourceHandle;
    // E-mote direct composition: a GL texture (in a context sharing the
    // renderer's) already holds these pixels, so the compositor samples it
    // instead of uploading row0. The texture is stored bottom-up, which is why
    // draws of such a source have to flip vertically.
    unsigned gpuTexture = 0;
    bool gpuTextureFlipped = false;
    // Optional source-only immutable CPU snapshot or owned external frame.
    // Empty for ordinary bitmaps, which retain their existing behavior.
    std::shared_ptr<const ExternalBitmapView> externalView;
};

enum class BitmapBlend { Copy, Alpha, AddAlpha };
enum class SceneDrawKind { Bitmap, Fill, Group };
struct SceneDraw
{
    SceneDrawKind kind = SceneDrawKind::Bitmap;
    BitmapView bitmap{};
    SDL_Rect source{}, destination{};
    BitmapBlend blend = BitmapBlend::Copy;
    int opacity = 255;
    std::uint32_t color = 0;
    std::size_t group = 0;
};
struct SceneGroup
{
    int width = 0, height = 0;
    bool opaque = false;
    std::vector<SceneDraw> draws;
    // Retain the engine's original target semantics after conversion to a
    // private premultiplied texture (ltAlpha and ltAddAlpha differ for Copy).
    bool additiveAlpha = false;
};
// On the opaque internal target, Alpha/AddAlpha and translucent Copy follow
// NX's GL methods: RGB is blended, destination alpha is retained. Ordinary
// script-visible alpha bitmaps are never accepted as GPU write targets.
struct ResidentFrameState;
struct ResidentFrameSnapshot;

// A frame owns its SDL texture, not its engine bitmap. Storage destruction or
// COW cannot dangle a queued frame. ResetRenderer invalidates every frame.
class ResidentFrame
{
    std::shared_ptr<ResidentFrameState> state_;
    std::shared_ptr<ResidentFrameSnapshot> snapshot_;
    explicit ResidentFrame(std::shared_ptr<ResidentFrameState> state, bool snapshot);
    friend class SDLBitmapCompositor;
public:
    ResidentFrame() = default;
    SDL_Texture* Texture() const noexcept;
    int Width() const noexcept;
    int Height() const noexcept;
    explicit operator bool() const noexcept { return Texture() != nullptr; }
};

class SDLBitmapCompositor
{
    struct Impl;
    mutable std::recursive_mutex mutex_;
    std::unique_ptr<Impl> impl_;
public:
    SDLBitmapCompositor();
    ~SDLBitmapCompositor();
    SDLBitmapCompositor(const SDLBitmapCompositor&) = delete;
    SDLBitmapCompositor& operator=(const SDLBitmapCompositor&) = delete;

    // Bind/reset run on the renderer owner thread. Reset synchronizes live
    // GPU-only targets before destroying textures; false leaves them alive.
    bool BindRenderer(SDL_Renderer* renderer);
    bool ResetRenderer();
    // Device-loss teardown only: discard derived target data without pretending
    // it was synchronized. The caller must invalidate/repaint the primary tree.
    void DiscardRenderer() noexcept;
    SDL_Renderer* Renderer() const noexcept;
    std::uint64_t LogicalTextureBytes() const noexcept;
    // Update an already initialized opaque display target from its CPU
    // surface. Returns the transferred bytes, or zero for a full upload.
    std::uint64_t UploadDisplayPatch(SDL_Texture* target, const SDL_Surface& surface,
                                     const SDL_Rect& changed);
    // Best-effort read-only RGBA preparation on the OpenGL renderer owner.
    // Volatile CPU buffers are skipped. This never registers GPU-write
    // authority, writes engine pixels, or reads GPU pixels back to the CPU.
    bool PrepareSource(const BitmapView& source);
    // On success the immutable asset takes ownership of cpuAllocation and sets
    // it to null. On failure all engine pixels and their ownership stay intact.
    LoadedBitmapSource CreateLoadedSource(const BitmapView& source,
        void*& cpuAllocation, AllocateLoadedPixels allocate, FreeLoadedPixels release,
        bool allowCPURelease);
    bool SetOpaqueTarget(const BitmapView& target);
    bool IsOpaqueTarget(const BitmapView& target) const noexcept;
    bool HasGPUWrites(const BitmapView& bitmap) const noexcept;

    // Group draws to the same canvas without rebinding SDL's framebuffer for
    // every primitive. EndBatch restores the caller's complete renderer state.
    // A failed restore throws; already submitted draws must never be replayed.
    bool BeginBatch();
    void EndBatch();

    bool TryCopy(const BitmapView& target, int x, int y,
                 const BitmapView& source, const SDL_Rect& sourceRect);
    // False means safe CPU fallback before submission. A post-submit driver
    // or state-restore failure throws: replaying an alpha blend is unsafe.
    bool TryBlt(const BitmapView& target, int x, int y,
                const BitmapView& source, const SDL_Rect& sourceRect,
                BitmapBlend blend, int opacity, bool holdDestinationAlpha);
    bool TryFill(const BitmapView& target, const SDL_Rect& rect,
                 std::uint32_t bgra);
    // groups[0] renders to an already registered opaque engine canvas.
    // Other groups are private RGB/premultiplied RGBA targets; they never
    // become authoritative script bitmaps. Rectangles are one-to-one copies.
    // A false result precedes scene submission; later failures throw.
    bool TryRenderScene(const BitmapView& opaqueOutput,
                        const std::vector<SceneGroup>& groups);

    // SyncCPU never invalidates a correct GPU texture. Before any CPU writer
    // the engine must SyncCPU, increment its version, then call CPUWritten.
    bool SyncCPU(const BitmapView& bitmap);
    // Materialize a GPU-direct texture (e.g. native E-mote FBO texture) into a
    // bitmap's CPU mirror on demand when CPU composition or transitions read it.
    bool ReadGPUDirectTexture(unsigned glTexture, bool flipped,
                              std::uint8_t* row0, std::ptrdiff_t pitch,
                              int width, int height);
    void CPUWritten(const BitmapView& bitmap) noexcept;
    // A bounded CPU writer can certify one consecutive generation for an
    // existing source texture. An empty rectangle certifies unchanged pixels.
    void RecordCPUWriteBounds(const BitmapView& before, const BitmapView& after,
                             const SDL_Rect& changed) noexcept;
    void Forget(const void* storage, std::uint64_t serial) noexcept;
    // Immutable snapshots trigger COW. A live canvas is for same-thread window
    // presentation and follows later writes to that texture without COW.
    ResidentFrame GetResidentFrame(const BitmapView& bitmap);
    ResidentFrame GetResidentCanvas(const BitmapView& bitmap);
    bool ReadFrame(const ResidentFrame& frame, SDL_Surface* surface);
};

SDLBitmapCompositor& GetBitmapCompositor();
}
