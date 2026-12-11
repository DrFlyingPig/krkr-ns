/* SPDX-License-Identifier: MIT */
#include "SDLBitmapCompositor.h"
#include "KrkrNSResourcePolicy.h"
#include "KrkrNSLog.h"
#include "KrkrNSPerf.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <exception>
#include <limits>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>
#include <zlib.h>
#if defined(__SWITCH__) && !defined(KRKRNS_BITMAP_GPU_TEST_BUDGET)
#include "KrkrNSPaths.h"
#endif
#if defined(__SWITCH__) && !defined(KRKRNS_BITMAP_GPU_TEST_BUDGET)
#include <switch.h>
#endif

namespace krkrns
{
namespace
{
#if defined(__SWITCH__) || defined(KRKRNS_GPU_FLIP_UPLOAD_TEST)
bool FlipUploadEnabled() noexcept
{
#if defined(KRKRNS_GPU_FLIP_UPLOAD_TEST)
    return SDL_GetHintBoolean("KRKRNS_TEST_FLIP_UPLOAD", SDL_TRUE) == SDL_TRUE;
#elif defined(__SWITCH__) && !defined(KRKRNS_BITMAP_GPU_TEST_BUDGET)
    static const bool enabled = [] {
        if (std::FILE* marker = std::fopen(KRKRNS_BASE_A "/gpu-flip-upload-off.txt", "rb")) {
            std::fclose(marker);
            KRKRNS_LOG("[gpu] bottom-up source upload disabled via gpu-flip-upload-off.txt");
            return false;
        }
        KRKRNS_LOG("[gpu] bottom-up source upload enabled");
        return true;
    }();
    return enabled;
#else
    return false;
#endif
}
#endif
std::uint64_t TextureBudget() noexcept
{
#ifdef KRKRNS_BITMAP_GPU_TEST_BUDGET
    return KRKRNS_BITMAP_GPU_TEST_BUDGET;
#elif defined(__SWITCH__)
    // Application/title takeover has the memory needed for the observed
    // ~132 MiB scene working set. Restricted applets retain the prior cap.
    const auto type = appletGetAppletType();
    return (type == AppletType_Application || type == AppletType_SystemApplication ? 160ull : 128ull) * 1024 * 1024;
#else
    return 128ull * 1024 * 1024;
#endif
}
constexpr int ReadTile = 512;
constexpr std::uint64_t MaxUploadPatchBytes = 4 * 1024 * 1024;
struct RendererEpoch;
class SubmittedGPUFailure final : public std::exception
{
public:
    const char* what() const noexcept override
        { return "GPU bitmap submission failed after drawing; CPU replay is unsafe"; }
};
}

struct ResidentFrameState
{
    std::atomic<SDL_Texture*> texture{nullptr};
    std::atomic<unsigned> snapshots{0};
    std::shared_ptr<RendererEpoch> epoch;
    int width = 0, height = 0;
    std::uint64_t bytes = 0;
    bool streaming = false; // SDL_TEXTUREACCESS_STREAMING (upload destination)
    bool opaque = false;    // SDL_PIXELFORMAT_RGB888 instead of ARGB8888
    // True when the texture holds a bottom-up copy of another context's target
    // (E-mote direct composition) and therefore has to be drawn flipped.
    bool directFlipped = false;
    ResidentFrameState* allPrevious = nullptr;
    ResidentFrameState* allNext = nullptr;
    ResidentFrameState* retiredNext = nullptr;
};

// Copies of one immutable frame share a pin. Live window canvases retain the
// resource lifetime but deliberately do not pin its pixels against later draws.
struct ResidentFrameSnapshot
{
    std::shared_ptr<ResidentFrameState> state;
    explicit ResidentFrameSnapshot(std::shared_ptr<ResidentFrameState> value)
        : state(std::move(value)) { state->snapshots.fetch_add(1, std::memory_order_relaxed); }
    ~ResidentFrameSnapshot() { state->snapshots.fetch_sub(1, std::memory_order_relaxed); }
};

struct LoadedBitmapSourceState
{
    const void* storage = nullptr;
    std::uint64_t serial = 0, version = 0;
    int width = 0, height = 0, pitch = 0;
    std::uint32_t bytes = 0;
    AllocateLoadedPixels allocate = nullptr;
    FreeLoadedPixels release = nullptr;
    mutable std::mutex cpuMutex;
    mutable void* cpu = nullptr;
    mutable bool cpuPublished = false;
    bool ownsCPU = false;
    mutable std::shared_ptr<const std::vector<std::uint8_t>> compressed;
    // Accessed by the renderer owner under Impl::mutex. Handle copies share
    // this control, rather than adding unaccounted immutable-frame pins.
    std::shared_ptr<ResidentFrameState> texture;
    ~LoadedBitmapSourceState() { if (ownsCPU && cpu && release) release(cpu); }

    const void* CPUBuffer() const noexcept
    {
        try {
            std::shared_ptr<const std::vector<std::uint8_t>> recovery;
            const void* existing = nullptr;
            {
                std::lock_guard<std::mutex> lock(cpuMutex);
                if (cpu) {
                    cpuPublished = true;
                    existing = cpu;
                    recovery = std::move(compressed);
                } else recovery = compressed;
            }
            if (existing) return existing; // Drops obsolete compressed bytes unlocked.
            if (!recovery || !allocate || !release) return nullptr;
            // AllocNoCompact can still take the engine allocator lock. Never
            // hold an asset lock across it: ordinary allocation can compact
            // caches while owning that allocator lock on another thread.
            void* restored = allocate(bytes, width, height);
            if (!restored) return nullptr;
            uLongf count = bytes;
            if (uncompress(static_cast<Bytef*>(restored), &count,
                    recovery->data(), static_cast<uLong>(recovery->size())) != Z_OK || count != bytes) {
                release(restored);
                return nullptr;
            }
            const void* published = nullptr;
            std::shared_ptr<const std::vector<std::uint8_t>> obsolete;
            {
                std::lock_guard<std::mutex> lock(cpuMutex);
                // Concurrent readers may both restore; only one allocation
                // becomes the stable mirror. Release a losing copy unlocked.
                if (!cpu) { cpu = restored; restored = nullptr; }
                cpuPublished = true;
                // The permanent immutable mirror is now the exact recovery.
                // In-flight restorers retain their own compressed snapshot.
                obsolete = std::move(compressed);
                published = cpu;
            }
            if (restored) release(restored);
            return published;
        } catch (...) { return nullptr; }
    }
    std::uint8_t* Row0(const void* base) const noexcept
    {
        auto* result = static_cast<std::uint8_t*>(const_cast<void*>(base));
        if (result && pitch < 0) result += std::size_t(height - 1) * std::size_t(-std::int64_t(pitch));
        return result;
    }
    // The GPU compositor keeps the decoded pixels of every loaded image so a
    // texture eviction can re-upload without decoding again. That mirror is the
    // game's bitmap cache by another allocator, and it is invisible to the
    // engine's bitmap accounting, so a budget can ask for the cheapest mirrors
    // back: zlib them into `compressed` and free the raw pixels. CPUBuffer()
    // restores the mirror from there when the layer needs CPU pixels again.
    bool CompressRetainedCPU() noexcept
    {
        try {
            void* pixels = nullptr;
            std::shared_ptr<const std::vector<std::uint8_t>> packed;
            {
                std::lock_guard<std::mutex> lock(cpuMutex);
                if (!cpu || !release || !bytes) return false;
                uLongf bound = compressBound(bytes);
                auto buffer = std::make_shared<std::vector<std::uint8_t>>(bound);
                uLongf count = bound;
                if (compress2(buffer->data(), &count, static_cast<const Bytef*>(cpu), bytes, 1) != Z_OK)
                    return false;
                buffer->resize(count);
                packed = std::move(buffer);
                pixels = cpu;
                cpu = nullptr;
                cpuPublished = false;
                compressed = packed;
            }
            release(pixels);
            return true;
        } catch (...) { return false; }
    }
    bool Matches(const BitmapView& view) const noexcept
    {
        return storage == view.storage && serial == view.serial && version == view.version &&
            width == view.width && height == view.height && pitch == view.pitch && view.bpp == 32;
    }
};

const void* LoadedBitmapSource::CPUBuffer() const noexcept
    { return state_ ? state_->CPUBuffer() : nullptr; }
const void* LoadedBitmapSource::PeekCPUBuffer() const noexcept
{
    try {
        if (!state_) return nullptr;
        std::lock_guard<std::mutex> lock(state_->cpuMutex);
        return state_->cpu;
    } catch (...) { return nullptr; }
}
bool LoadedBitmapSource::Matches(const BitmapView& view) const noexcept
    { return state_ && state_->Matches(view); }
std::uint64_t LoadedBitmapSource::CPUBackingBytes() const noexcept
{
    try {
        if (!state_) return 0;
        std::lock_guard<std::mutex> lock(state_->cpuMutex);
        return (state_->cpu ? state_->bytes : 0) +
            (state_->compressed ? std::uint64_t(state_->compressed->capacity()) : 0);
    } catch (...) { return 0; }
}
bool LoadedBitmapSource::ReleaseDecodedCPU() noexcept
{
    try {
        if (!state_) return false;
        void* pixels = nullptr;
        {
            std::lock_guard<std::mutex> lock(state_->cpuMutex);
            if (!state_->compressed || state_->cpuPublished || !state_->cpu) return false;
            pixels = state_->cpu;
            state_->cpu = nullptr;
        }
        state_->release(pixels);
        return true;
    } catch (...) { return false; }
}

namespace
{
struct RendererEpoch
{
    SDL_Renderer* renderer = nullptr;
    SDL_threadID owner = 0;
    std::atomic<bool> alive{true};
    std::atomic<std::uint64_t> bytes{0};
    std::mutex mutex;
    ResidentFrameState* resources = nullptr;
    ResidentFrameState* retired = nullptr;
    // Recycled upload textures. SDL_CreateTexture for a full-size layer costs
    // ~2.9 ms on the device and every scene transition builds a dozen of them,
    // so the GL objects are kept for the next layer of the same shape. The
    // retained bytes stay counted in 'bytes', so the texture budget still sees
    // them; only the owner thread touches this list.
    struct PooledTexture
    {
        SDL_Texture* texture = nullptr;
        int width = 0, height = 0;
        bool opaque = false;
        std::uint64_t bytes = 0;
    };
    std::vector<PooledTexture> pool;
    std::uint64_t poolBytes = 0;
};

// Bounded by bytes so the recycled set cannot crowd live layers out of the
// texture budget, while keeping enough entries to recycle small UI button and
// slot textures across page switches (Settings, Save/Load, Backlog).
constexpr std::size_t TexturePoolMaxEntries = 64;
constexpr std::uint64_t TexturePoolMaxBytes = 64ull * 1024 * 1024;

SDL_Texture* TakePooledTexture(RendererEpoch& epoch, int width, int height, bool opaque)
{
    for (auto it = epoch.pool.begin(); it != epoch.pool.end(); ++it)
    {
        if (it->width != width || it->height != height || it->opaque != opaque) continue;
        SDL_Texture* texture = it->texture;
        epoch.poolBytes -= it->bytes;
        epoch.pool.erase(it);
        return texture;
    }
    return nullptr;
}

void TrimTexturePool(RendererEpoch& epoch, std::uint64_t limit = 0)
{
    while (!epoch.pool.empty() && epoch.bytes.load(std::memory_order_relaxed) > limit) {
        const auto pooled = epoch.pool.front();
        epoch.pool.erase(epoch.pool.begin());
        SDL_DestroyTexture(pooled.texture);
        epoch.poolBytes -= pooled.bytes;
        epoch.bytes.fetch_sub(pooled.bytes, std::memory_order_relaxed);
    }
}

void Unlink(RendererEpoch& epoch, ResidentFrameState* state)
{
    if (state->allPrevious) state->allPrevious->allNext = state->allNext;
    else epoch.resources = state->allNext;
    if (state->allNext) state->allNext->allPrevious = state->allPrevious;
}

void DestroyTexture(RendererEpoch& epoch, ResidentFrameState& state, bool recycle = true)
{
    if (auto* texture = state.texture.exchange(nullptr)) {
        if (recycle && state.streaming && epoch.alive.load(std::memory_order_relaxed) &&
            epoch.pool.size() < TexturePoolMaxEntries &&
            epoch.poolBytes + state.bytes <= TexturePoolMaxBytes) {
            epoch.pool.push_back({texture, state.width, state.height, state.opaque, state.bytes});
            epoch.poolBytes += state.bytes;
            return; // Its bytes stay counted in epoch.bytes.
        }
        SDL_DestroyTexture(texture);
        epoch.bytes.fetch_sub(state.bytes, std::memory_order_relaxed);
    }
}

void RetireResource(ResidentFrameState* state) noexcept
{
    const auto epoch = state->epoch;
    bool remove = false;
    {
        std::lock_guard<std::mutex> lock(epoch->mutex);
        if (!epoch->alive.load(std::memory_order_acquire)) {
            // ResetRenderer already destroyed every tracked texture, even
            // ones retained solely by a frame or awaiting worker retirement.
            Unlink(*epoch, state);
            remove = true;
        } else if (SDL_ThreadID() == epoch->owner) {
            DestroyTexture(*epoch, *state);
            Unlink(*epoch, state);
            remove = true;
        } else {
            // No allocation and no renderer call from bitmap destruction on
            // a worker. The owner drains this intrusive retirement list.
            state->retiredNext = epoch->retired;
            epoch->retired = state;
        }
    }
    if (remove) delete state;
}

void DrainRetired(const std::shared_ptr<RendererEpoch>& epoch)
{
    ResidentFrameState* retired = nullptr;
    {
        std::lock_guard<std::mutex> lock(epoch->mutex);
        retired = epoch->retired;
        epoch->retired = nullptr;
        for (auto* state = retired; state; state = state->retiredNext) {
            DestroyTexture(*epoch, *state);
            Unlink(*epoch, state);
        }
    }
    while (retired) {
        auto* next = retired->retiredNext;
        delete retired;
        retired = next;
    }
}

bool ValidView(const BitmapView& view)
{
    const auto pitch = view.pitch < 0 ? -std::int64_t(view.pitch) : std::int64_t(view.pitch);
    bool pixels = view.sourceHandle ? view.sourceHandle.Matches(view) : view.row0 != nullptr;
    if (view.externalView) {
        const auto& tracked = *view.externalView;
        if (!tracked.revision || view.sourceHandle || view.gpuWriteTracked || view.gpuTexture ||
            !tracked.revision->alive.load(std::memory_order_acquire) ||
            tracked.revision->version.load(std::memory_order_acquire) != view.version)
            return false;
        if (tracked.frame) pixels = !view.row0 && !tracked.cpuPixels;
        else if (tracked.cpuPixels && view.width > 0 && view.height > 0 && pitch > 0) {
            const auto bytes = std::uint64_t(pitch) * std::uint64_t(view.height);
            pixels = bytes <= tracked.cpuPixels->size() && !view.row0;
        } else pixels = false;
    }
    return view.storage && view.serial && pixels && view.bpp == 32 &&
        view.width > 0 && view.height > 0 &&
        std::int64_t(view.width) * 4 <= pitch &&
        pitch <= (std::numeric_limits<int>::max)() &&
        std::uint64_t(pitch) * std::uint64_t(view.height) <=
            std::uint64_t((std::numeric_limits<std::ptrdiff_t>::max)());
}

bool SameCPULayout(const BitmapView& left, const BitmapView& right) noexcept
{
    return left.row0 == right.row0 && left.pitch == right.pitch &&
           left.width == right.width && left.height == right.height && left.bpp == right.bpp;
}

bool CanUseCPUWriteBounds(const BitmapView& view) noexcept
{
    return !view.volatileCPU && !view.sourceHandle && !view.externalView && !view.gpuTexture &&
           (!view.gpuWriteTracked || !view.gpuWriteTracked->load(std::memory_order_acquire));
}

bool AddExternalView(ExternalBitmapTransaction& transaction, const BitmapView& view)
{
    return !view.externalView || (view.externalView->revision &&
        transaction.Add(view.externalView->revision, view.version));
}

bool FlippedSourceRect(const SDL_Rect& source, int height, SDL_Rect& flipped)
{
    const auto y = std::int64_t(height) - source.y - source.h;
    if (y < (std::numeric_limits<int>::min)() || y > (std::numeric_limits<int>::max)())
        return false;
    flipped = source;
    flipped.y = int(y);
    return true;
}

struct Key
{
    const void* storage;
    std::uint64_t serial;
    bool operator==(const Key& other) const noexcept
        { return storage == other.storage && serial == other.serial; }
};
struct KeyHash
{
    std::size_t operator()(const Key& key) const noexcept
    {
        return std::hash<const void*>{}(key.storage) ^
            (std::hash<std::uint64_t>{}(key.serial) + std::size_t(0x9e3779b9));
    }
};
Key Identity(const BitmapView& view) { return {view.storage, view.serial}; }

// SDL owns the GL state cache. Use its target/viewport APIs exclusively and
// restore the complete public renderer state before returning to the engine.
class RendererScope
{
    SDL_Renderer* renderer;
    SDL_Texture* target;
    SDL_Rect viewport{}, clip{};
    float scaleX = 1, scaleY = 1;
    int logicalWidth = 0, logicalHeight = 0;
    SDL_bool integerScale = SDL_FALSE, clipped = SDL_FALSE;
    Uint8 red = 0, green = 0, blue = 0, alpha = 0;
    SDL_BlendMode blend = SDL_BLENDMODE_NONE;
    bool restored = false;
public:
    explicit RendererScope(SDL_Renderer* value) : renderer(value), target(SDL_GetRenderTarget(value))
    {
        if (target) {
            SDL_RenderGetViewport(renderer, &viewport);
            SDL_RenderGetClipRect(renderer, &clip);
            clipped = SDL_RenderIsClipEnabled(renderer);
            SDL_RenderGetScale(renderer, &scaleX, &scaleY);
            SDL_RenderGetLogicalSize(renderer, &logicalWidth, &logicalHeight);
            integerScale = SDL_RenderGetIntegerScale(renderer);
        }
        SDL_GetRenderDrawColor(renderer, &red, &green, &blue, &alpha);
        SDL_GetRenderDrawBlendMode(renderer, &blend);
    }
    bool Begin(SDL_Texture* texture)
    {
        // SDL sets pixel coordinates for the texture and backs up the
        // window viewport. Preserve that exact backup for fractional scaling.
        if (!target) return SDL_SetRenderTarget(renderer, texture) == 0;
        return SDL_SetRenderTarget(renderer, texture) == 0 &&
            SDL_RenderSetLogicalSize(renderer, 0, 0) == 0 &&
            SDL_RenderSetIntegerScale(renderer, SDL_FALSE) == 0 &&
            SDL_RenderSetScale(renderer, 1, 1) == 0 &&
            SDL_RenderSetViewport(renderer, nullptr) == 0 &&
            SDL_RenderSetClipRect(renderer, nullptr) == 0;
    }
    bool Restore()
    {
        if (restored) return true;
        bool good = SDL_SetRenderTarget(renderer, target) == 0;
        if (target) {
            good = SDL_RenderSetLogicalSize(renderer, logicalWidth, logicalHeight) == 0 && good;
            good = SDL_RenderSetIntegerScale(renderer, integerScale) == 0 && good;
            good = SDL_RenderSetScale(renderer, scaleX, scaleY) == 0 && good;
            good = SDL_RenderSetViewport(renderer, &viewport) == 0 && good;
            good = SDL_RenderSetClipRect(renderer, clipped ? &clip : nullptr) == 0 && good;
        }
        good = SDL_SetRenderDrawColor(renderer, red, green, blue, alpha) == 0 && good;
        good = SDL_SetRenderDrawBlendMode(renderer, blend) == 0 && good;
        restored = good;
        return good;
    }
    void Abandon() noexcept { restored = true; }
    ~RendererScope() { Restore(); }
};

bool ClipCopy(const BitmapView& target, int x, int y, const BitmapView& source,
              const SDL_Rect& original, SDL_Rect& from, SDL_Rect& to)
{
    std::int64_t sx = original.x, sy = original.y, dx = x, dy = y;
    std::int64_t width = original.w, height = original.h;
    if (width <= 0 || height <= 0) return false;
    if (sx < 0) { dx -= sx; width += sx; sx = 0; }
    if (sy < 0) { dy -= sy; height += sy; sy = 0; }
    if (dx < 0) { sx -= dx; width += dx; dx = 0; }
    if (dy < 0) { sy -= dy; height += dy; dy = 0; }
    width = (std::min)(width, (std::min)(std::int64_t(source.width) - sx,
                                      std::int64_t(target.width) - dx));
    height = (std::min)(height, (std::min)(std::int64_t(source.height) - sy,
                                        std::int64_t(target.height) - dy));
    if (width <= 0 || height <= 0) return false;
    from = {int(sx), int(sy), int(width), int(height)};
    to = {int(dx), int(dy), int(width), int(height)};
    return true;
}
}

// Copies a texture owned by another GL context (E-mote's render target) into an
// SDL streaming texture without a CPU round trip. Every entry point is resolved
// through SDL so this file keeps no GL headers; any failure returns false and
// the caller falls back to SDL_UpdateTexture, so a driver quirk can never leave
// the canvas blank.
struct GLTextureCopier
{
    typedef void (*GenFramebuffers)(int, unsigned*);
    typedef void (*DeleteFramebuffers)(int, const unsigned*);
    typedef void (*BindFramebuffer)(unsigned, unsigned);
    typedef void (*FramebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
    typedef unsigned (*CheckFramebufferStatus)(unsigned);
    typedef void (*CopyTexSubImage2D)(unsigned, int, int, int, int, int, int, int);
    typedef void (*PixelStorei)(unsigned, int);
    typedef void (*ReadPixels)(int, int, int, int, unsigned, unsigned, void*);
    typedef void (*GetIntegerv)(unsigned, int*);
    typedef unsigned (*GetError)();

    static constexpr unsigned kFramebuffer = 0x8D40;
    static constexpr unsigned kColorAttachment0 = 0x8CE0;
    static constexpr unsigned kTexture2D = 0x0DE1;
    static constexpr unsigned kFramebufferComplete = 0x8CD5;
    static constexpr unsigned kFramebufferBinding = 0x8CA6;
    static constexpr unsigned kTextureBinding2D = 0x8069;
    static constexpr unsigned kPackAlignment = 0x0D05;
    static constexpr unsigned kRgba = 0x1908;
    static constexpr unsigned kUnsignedByte = 0x1401;

    GenFramebuffers genFramebuffers = nullptr;
    DeleteFramebuffers deleteFramebuffers = nullptr;
    BindFramebuffer bindFramebuffer = nullptr;
    FramebufferTexture2D framebufferTexture2D = nullptr;
    CheckFramebufferStatus checkFramebufferStatus = nullptr;
    CopyTexSubImage2D copyTexSubImage2D = nullptr;
    PixelStorei pixelStorei = nullptr;
    ReadPixels readPixels = nullptr;
    GetIntegerv getIntegerv = nullptr;
    GetError getError = nullptr;
    unsigned framebuffer = 0;
    unsigned attachedTexture = 0;

    template <typename Fn>
    static Fn Load(const char* name) { return reinterpret_cast<Fn>(SDL_GL_GetProcAddress(name)); }

    bool Ready()
    {
        if (copyTexSubImage2D && genFramebuffers && deleteFramebuffers && bindFramebuffer &&
            framebufferTexture2D && checkFramebufferStatus && getIntegerv && getError &&
            pixelStorei && readPixels) return true;
        genFramebuffers = Load<GenFramebuffers>("glGenFramebuffers");
        deleteFramebuffers = Load<DeleteFramebuffers>("glDeleteFramebuffers");
        bindFramebuffer = Load<BindFramebuffer>("glBindFramebuffer");
        framebufferTexture2D = Load<FramebufferTexture2D>("glFramebufferTexture2D");
        checkFramebufferStatus = Load<CheckFramebufferStatus>("glCheckFramebufferStatus");
        copyTexSubImage2D = Load<CopyTexSubImage2D>("glCopyTexSubImage2D");
        pixelStorei = Load<PixelStorei>("glPixelStorei");
        readPixels = Load<ReadPixels>("glReadPixels");
        getIntegerv = Load<GetIntegerv>("glGetIntegerv");
        getError = Load<GetError>("glGetError");
        return copyTexSubImage2D && genFramebuffers && deleteFramebuffers && bindFramebuffer &&
            framebufferTexture2D && checkFramebufferStatus && getIntegerv && getError &&
            pixelStorei && readPixels;
    }
    void Release()
    {
        if (framebuffer && deleteFramebuffers) deleteFramebuffers(1, &framebuffer);
        framebuffer = 0; attachedTexture = 0;
    }
    bool Copy(unsigned source, SDL_Texture* destination, int width, int height)
    {
        if (!source || !destination || width <= 0 || height <= 0) return false;
        if (!Ready() || getError() != 0) return false;
        if (!framebuffer) genFramebuffers(1, &framebuffer);
        if (!framebuffer) return false;
        int previous = 0;
        getIntegerv(kFramebufferBinding, &previous);
        if (attachedTexture != source) {
            bindFramebuffer(kFramebuffer, framebuffer);
            framebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, source, 0);
            attachedTexture = source;
        }
        bindFramebuffer(kFramebuffer, framebuffer);
        const bool complete = checkFramebufferStatus(kFramebuffer) == kFramebufferComplete;
        if (!complete) {
            bindFramebuffer(kFramebuffer, unsigned(previous));
            return false;
        }
        // SDL_GL_BindTexture also flushes the renderer, so the destination name
        // it leaves bound is the one every pending SDL draw was queued for.
        if (SDL_GL_BindTexture(destination, nullptr, nullptr) != 0) {
            bindFramebuffer(kFramebuffer, unsigned(previous));
            return false;
        }
        int target = 0;
        getIntegerv(kTextureBinding2D, &target);
        bool good = false;
        if (target) {
            copyTexSubImage2D(kTexture2D, 0, 0, 0, 0, 0, width, height);
            good = getError() == 0;
        }
        SDL_GL_UnbindTexture(destination);
        bindFramebuffer(kFramebuffer, unsigned(previous));
        return good;
    }
    bool ReadBGRA(unsigned source, bool flipped, std::uint8_t* row0, std::ptrdiff_t pitch,
                  int width, int height, std::vector<std::uint8_t>& scratch, int readTile)
    {
        if (!source || !row0 || width <= 0 || height <= 0 || readTile <= 0) return false;
        if (!Ready()) return false;
        while (getError() != 0) {}
        if (!framebuffer) genFramebuffers(1, &framebuffer);
        if (!framebuffer) return false;
        int previousFbo = 0;
        int previousPack = 4;
        getIntegerv(kFramebufferBinding, &previousFbo);
        getIntegerv(kPackAlignment, &previousPack);
        bindFramebuffer(kFramebuffer, framebuffer);
        if (attachedTexture != source) {
            framebufferTexture2D(kFramebuffer, kColorAttachment0, kTexture2D, source, 0);
            attachedTexture = source;
        }
        const bool complete = checkFramebufferStatus(kFramebuffer) == kFramebufferComplete;
        if (!complete) {
            bindFramebuffer(kFramebuffer, unsigned(previousFbo));
            return false;
        }
        pixelStorei(kPackAlignment, 1);
        scratch.resize(std::size_t(readTile) * std::size_t(readTile) * 4u);
        for (int ty = 0; ty < height; ty += readTile) {
            const int th = (std::min)(readTile, height - ty);
            for (int tx = 0; tx < width; tx += readTile) {
                const int tw = (std::min)(readTile, width - tx);
                readPixels(tx, ty, tw, th, kRgba, kUnsignedByte, scratch.data());
                const std::size_t rowBytes = std::size_t(tw) * 4u;
                for (int r = 0; r < th; ++r) {
                    const int logicalY = flipped ? (height - 1 - (ty + r)) : (ty + r);
                    std::memcpy(row0 + std::ptrdiff_t(logicalY) * pitch + std::ptrdiff_t(tx) * 4,
                                scratch.data() + std::size_t(r) * rowBytes, rowBytes);
                }
            }
        }
        pixelStorei(kPackAlignment, previousPack);
        bindFramebuffer(kFramebuffer, unsigned(previousFbo));
        return getError() == 0;
    }
};

struct SDLBitmapCompositor::Impl
{    struct Entry
    {
        BitmapView view;
        bool opaqueTarget = false, targetValid = false, cpuStale = false;
        bool rgbaValid = false, opaqueValid = false, sceneOpaqueValid = false;
        std::uint64_t rgbaVersion = 0, opaqueVersion = 0, used = 0;
        std::uint64_t boundedWriteVersion = 0;
        SDL_Rect cpuWriteBounds{};
        std::shared_ptr<ResidentFrameState> target, rgba, opaque, sceneOpaque;
        std::weak_ptr<LoadedBitmapSourceState> loaded;
    };
    mutable std::mutex mutex;
    SDL_Renderer* renderer = nullptr;
    SDL_RendererInfo info{};
    std::shared_ptr<RendererEpoch> epoch;
    std::unordered_map<Key, Entry, KeyHash> entries;
    std::vector<std::uint8_t> scratch;
    std::array<std::shared_ptr<ResidentFrameState>, 2> uploadPatches;
    // Private group targets are reused by recursion depth, not script storage.
    // A child completes before a sibling can reuse its depth/format slot.
    std::vector<std::array<std::shared_ptr<ResidentFrameState>, 2>> scenePool;
    std::vector<std::array<std::uint64_t, 2>> scenePoolUsed;
    KrkrNSGpuResourceLease lease;
    std::uint64_t clock = 0;
    // Decoded CPU mirrors retained for re-upload. Bounded by
    // gpu-cpu-mirror-budget.txt; over-budget mirrors are compressed so the
    // texture stays authoritative and the pixels remain restorable.
    struct MirrorRecord
    {
        std::weak_ptr<LoadedBitmapSourceState> source;
        std::uint64_t bytes = 0;
    };
    std::vector<MirrorRecord> mirrors;
    std::uint64_t mirrorBytes = 0;
    unsigned batchDepth = 0;
    std::unique_ptr<RendererScope> drawScope;
    std::shared_ptr<ResidentFrameState> drawResource;
    SDL_Texture* drawTarget = nullptr;

    void RegisterMirror(const std::shared_ptr<LoadedBitmapSourceState>& source)
    {
        if (!source || !source->bytes) return;
        mirrors.push_back(MirrorRecord{source, source->bytes});
        mirrorBytes += source->bytes;
        TrimMirrors();
    }
    void TrimMirrors()
    {
        const std::uint64_t budget = krkrsdl2_gpu_cpu_mirror_budget();
        if (!budget) return;
        unsigned evicted = 0;
        std::uint64_t evictedBytes = 0;
        for (std::size_t i = 0; i < mirrors.size() && mirrorBytes > budget && evicted < 8;) {
            auto source = mirrors[i].source.lock();
            const std::uint64_t bytes = mirrors[i].bytes;
            mirrorBytes -= bytes <= mirrorBytes ? bytes : mirrorBytes;
            mirrors.erase(mirrors.begin() + std::ptrdiff_t(i));
            if (!source) continue;
            if (source->CompressRetainedCPU()) { evictedBytes += bytes; ++evicted; }
        }
        if (evicted) {
            KRKRNS_LOG("[gpu-layer] cpu-mirror compressed=%u bytes=%llu retained=%llu budget=%llu",
                evicted, static_cast<unsigned long long>(evictedBytes),
                static_cast<unsigned long long>(mirrorBytes),
                static_cast<unsigned long long>(budget));
        }
        // Dead handles otherwise accumulate one record per scene change.
        if (mirrors.size() > 512) {
            mirrors.erase(std::remove_if(mirrors.begin(), mirrors.end(),
                [](const MirrorRecord& record) { return record.source.expired(); }), mirrors.end());
        }
    }

    void EndTarget()
    {
        if (drawScope) {
            const bool good = drawScope->Restore();
            // Keep the original state available so teardown or a subsequent
            // synchronization can retry a transient driver restore failure.
            if (!good) throw SubmittedGPUFailure();
            drawScope.reset();
            drawTarget = nullptr;
            drawResource.reset();
        }
    }
    bool BeginTarget(const std::shared_ptr<ResidentFrameState>& resource)
    {
        auto* target = resource->texture.load();
        if (drawScope && drawTarget == target) return true;
        EndTarget();
        KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasTargetSwitch);
        drawScope = std::make_unique<RendererScope>(renderer);
        // A worker may retire the engine bitmap while this batch owns its
        // renderer target. Keep the resource alive until the target is unbound.
        drawResource = resource;
        if (!drawScope->Begin(target)) {
            EndTarget();
            return false;
        }
        drawTarget = target;
        return true;
    }
    void EndPrimitive() { if (!batchDepth) EndTarget(); }

    bool Owner() const noexcept
        { return epoch && epoch->alive.load() && SDL_ThreadID() == epoch->owner; }
    bool Fits(const BitmapView& view) const
    {
        return ValidView(view) &&
            view.width <= (info.max_texture_width ? info.max_texture_width : 4096) &&
            view.height <= (info.max_texture_height ? info.max_texture_height : 4096);
    }
    Entry* Find(const BitmapView& view)
    {
        auto found = entries.find(Identity(view));
        return found == entries.end() ? nullptr : &found->second;
    }
    Entry* Get(const BitmapView& view)
    {
        if (!Fits(view)) return nullptr;
        if (view.sourceHandle && !view.sourceHandle.Matches(view)) return nullptr;
        auto result = entries.emplace(Identity(view), Entry{});
        auto& entry = result.first->second;
        // A generation is immutable. Do not reuse a cached upload if a caller
        // supplies a different owned frame under the same storage/version.
        if (!result.second && entry.view.version == view.version &&
            entry.view.externalView != view.externalView &&
            (entry.view.externalView || view.externalView)) return nullptr;
        // A pre-promotion raw view cannot become a dangling CPU upload after
        // the loaded asset has taken ownership and released its decode buffer.
        if (!view.sourceHandle) {
            if (auto old = entry.loaded.lock(); old && old->Matches(view)) return nullptr;
        }
        if (!result.second && entry.cpuStale &&
            (entry.view.width != view.width || entry.view.height != view.height ||
             entry.view.row0 != view.row0 || entry.view.version != view.version)) {
            SDL_SetError("GPU bitmap changed without CPU synchronization");
            return nullptr;
        }
        if (entry.view.width != view.width || entry.view.height != view.height) {
            entry.target.reset(); DropSource(entry, entry.rgba); entry.opaque.reset(); entry.sceneOpaque.reset();
            entry.targetValid = entry.rgbaValid = entry.opaqueValid = entry.sceneOpaqueValid = false;
        }
        if (entry.boundedWriteVersion &&
            (!SameCPULayout(entry.view, view) || !CanUseCPUWriteBounds(view)))
            entry.boundedWriteVersion = 0;
        entry.view = view;
        entry.loaded = view.sourceHandle.state_;
        entry.view.sourceHandle = {}; // The file/bitmap cache owns the asset.
        entry.used = ++clock;
        return &entry;
    }
    std::shared_ptr<LoadedBitmapSourceState> CacheOwner(const Entry& entry,
        const std::shared_ptr<ResidentFrameState>& resource) const
    {
        auto asset = entry.loaded.lock();
        return asset && asset->texture == resource ? asset : nullptr;
    }
    bool Disposable(const Entry& entry, const std::shared_ptr<ResidentFrameState>& resource) const
    {
        if (!resource) return false;
        const auto asset = CacheOwner(entry, resource);
        // One Entry reference plus, at most, one shared asset control. Scene
        // commands and immutable completed frames add ordinary protected refs.
        return resource.use_count() == (asset ? 2 : 1);
    }
    void DropSource(Entry& entry, std::shared_ptr<ResidentFrameState>& resource)
    {
        if (auto asset = CacheOwner(entry, resource)) asset->texture.reset();
        resource.reset();
    }
    bool Reserve(std::uint64_t bytes, const Entry* protectedEntry)
    {
        KRKRNS_STAGE("gpu-reserve");
        const auto budget = TextureBudget();
        if (bytes > budget) return false;
        TrimTexturePool(*epoch, budget - bytes);
        for (auto& patch : uploadPatches)
            if (epoch->bytes.load() > budget - bytes) patch.reset();
        while (epoch->bytes.load() > budget - bytes) {
            Entry* victim = nullptr;
            for (auto& item : entries) {
                auto& entry = item.second;
                if (&entry == protectedEntry) continue;
                const bool disposable = Disposable(entry, entry.rgba) ||
                    (entry.opaque && entry.opaque.use_count() == 1) ||
                    (entry.sceneOpaque && entry.sceneOpaque.use_count() == 1);
                if (disposable && (!victim || entry.used < victim->used)) victim = &entry;
            }
            if (!victim) return false;
            if (Disposable(*victim, victim->rgba)) {
                DropSource(*victim, victim->rgba); victim->rgbaValid = false;
            }
            if (victim->opaque && victim->opaque.use_count() == 1) {
                victim->opaque.reset(); victim->opaqueValid = false;
            }
            if (victim->sceneOpaque && victim->sceneOpaque.use_count() == 1) {
                victim->sceneOpaque.reset(); victim->sceneOpaqueValid = false;
            }
            TrimTexturePool(*epoch, budget - bytes);
        }
        return true;
    }
    std::shared_ptr<ResidentFrameState> Create(const BitmapView& view, bool target,
                                               bool opaque, const Entry* protect)
    {
        struct CreationFailure
        {
            Impl& owner;
            bool succeeded = false;
            ~CreationFailure() {
                if (!succeeded && !owner.epoch->bytes.load(std::memory_order_relaxed))
                    owner.lease.Release();
            }
        } failure{*this};
        const std::uint64_t bytes = std::uint64_t(view.width) * view.height * 4;
        if (!lease.Acquire()) return {};
        DrainRetired(epoch);
        // The pool is already charged to the texture budget. A matching
        // allocation can be reused even when there is no room for a new one.
        SDL_Texture* texture = target ? nullptr : TakePooledTexture(*epoch, view.width, view.height, opaque);
        const bool recycled = texture != nullptr;
        if (!recycled && !Reserve(bytes, protect)) return {};
        KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasCreate, bytes);
        KRKRNS_STAGE("gpu-create");
        if (!texture)
        {
            texture = SDL_CreateTexture(renderer,
                opaque ? SDL_PIXELFORMAT_RGB888 : SDL_PIXELFORMAT_ARGB8888,
                target ? SDL_TEXTUREACCESS_TARGET : SDL_TEXTUREACCESS_STREAMING,
                view.width, view.height);
        }
        if (!texture) {
            if (!epoch->bytes.load()) lease.Release();
            return {};
        }
        auto* state = new (std::nothrow) ResidentFrameState;
        if (!state) {
            SDL_DestroyTexture(texture);
            if (recycled) epoch->bytes.fetch_sub(bytes, std::memory_order_relaxed);
            return {};
        }
        state->texture.store(texture);
        state->epoch = epoch; state->width = view.width; state->height = view.height;
        state->bytes = bytes;
        state->streaming = !target;
        state->opaque = opaque;
        {
            std::lock_guard<std::mutex> lock(epoch->mutex);
            state->allNext = epoch->resources;
            if (state->allNext) state->allNext->allPrevious = state;
            epoch->resources = state;
            // A recycled texture's bytes are already part of the total.
            if (!recycled) epoch->bytes.fetch_add(bytes);
        }
        std::shared_ptr<ResidentFrameState> result;
        try { result = std::shared_ptr<ResidentFrameState>(state, RetireResource); }
        catch (...) { return {}; } // shared_ptr invokes its deleter on failure.
        if (SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE) != 0 ||
            SDL_SetTextureScaleMode(texture, SDL_ScaleModeNearest) != 0) return {};
        failure.succeeded = true;
        return result;
    }
    bool Upload(const std::shared_ptr<ResidentFrameState>& resource, const BitmapView& view,
                bool ordinarySource = false)
    {
        if (view.externalView && view.externalView->frame)
        {
            const auto& frame = view.externalView->frame;
            if (const auto texture = frame->SharedTextureName()) {
                // FBO names are local to the current context. Never cache one
                // across renderer/window destruction or context replacement.
                GLTextureCopier copier;
                KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasCopy,
                    std::uint64_t(view.width) * view.height * 4);
                const bool copied = copier.Copy(texture, resource->texture.load(), view.width, view.height);
                copier.Release();
                if (copied) {
                    resource->directFlipped = frame->SharedTextureFlipped();
                    return true;
                }
            }
            // Import failures materialize this exact immutable generation;
            // the bitmap's CPU mirror may still contain an older frame.
            const std::size_t pitch = std::size_t(view.width) * 4;
            if (pitch > std::size_t((std::numeric_limits<int>::max)()) ||
                std::size_t(view.height) > (std::numeric_limits<std::size_t>::max)() / pitch)
                return false;
            scratch.resize(pitch * std::size_t(view.height));
            if (!frame->Readback(scratch.data(), std::ptrdiff_t(pitch),
                                 view.width, view.height)) return false;
            resource->directFlipped = false;
            return SDL_UpdateTexture(resource->texture.load(), nullptr, scratch.data(), int(pitch)) == 0;
        }
        // E-mote direct composition: the finished pixels already live in a GL
        // texture of the E-mote context, which shares this renderer's context.
        // Copy them on the GPU instead of round-tripping through glReadPixels.
        if (view.gpuTexture && krkrsdl2_emote_direct())
        {
            static GLTextureCopier copier;
            KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasCopy,
                std::uint64_t(view.width) * view.height * 4);
            if (copier.Copy(view.gpuTexture, resource->texture.load(), view.width, view.height))
            {
                resource->directFlipped = view.gpuTextureFlipped;
                return true;
            }
            resource->directFlipped = false;
            KRKRNS_LOG("[gpu] emote direct copy failed (texture=%u %dx%d); using CPU upload",
                view.gpuTexture, view.width, view.height);
        }
        KRKRNS_STAGE("gpu-upload");
        resource->directFlipped = false;
        KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasUpload,
            std::uint64_t(view.width) * view.height * 4);
        const auto* row0 = view.row0;
        if (view.externalView && view.externalView->cpuPixels) {
            row0 = view.externalView->cpuPixels->data();
            if (view.pitch < 0) row0 += std::size_t(-std::int64_t(view.pitch)) * (view.height - 1);
        }
        const void* pixels = row0;
        int pitch = view.pitch;
#if defined(__SWITCH__) || defined(KRKRNS_GPU_FLIP_UPLOAD_TEST)
        // Opt-in experiment for ordinary source textures only. Upload the
        // contiguous bottom-up storage and flip when sampled, avoiding a full
        // CPU row repack. Targets and exported loaded assets must remain in
        // logical top-down order because they can be written/read directly.
        if (ordinarySource && !view.sourceHandle && !view.externalView && pitch < 0) {
            pixels = row0 + std::ptrdiff_t(view.height - 1) * pitch;
            pitch = int(-std::int64_t(pitch));
            if (SDL_UpdateTexture(resource->texture.load(), nullptr, pixels, pitch) != 0) return false;
            resource->directFlipped = true;
            return true;
        }
#else
        (void)ordinarySource;
#endif
        if (pitch < 0) {
            // Attribution: a bottom-up source has to be re-packed before the
            // upload, which copies the whole layer a second time.
            KrkrNSPerfScope perfFlip(KrkrNSPerfOp::GpuCanvasUploadFlip,
                std::uint64_t(view.width) * view.height * 4);
            const std::size_t rowBytes = std::size_t(view.width) * 4;
            scratch.resize(rowBytes * view.height);
            for (int y = 0; y < view.height; ++y)
                std::memcpy(scratch.data() + std::size_t(y) * rowBytes,
                    row0 + std::ptrdiff_t(y) * view.pitch, rowBytes);
            pixels = scratch.data(); pitch = int(rowBytes);
        }
        return SDL_UpdateTexture(resource->texture.load(), nullptr, pixels, pitch) == 0;
    }
    bool MakeUploadHeadroom(std::uint64_t bytes, std::uint64_t reserved) noexcept
    {
        const auto budget = TextureBudget();
        if (reserved > budget || bytes > budget - reserved) return false;
        const auto limit = budget - reserved - bytes;
        if (epoch->bytes.load(std::memory_order_relaxed) - epoch->poolBytes > limit) return false;
        // Optional uploads may reclaim idle textures without evicting a
        // live layer or consuming the space reserved for this scene.
        TrimTexturePool(*epoch, limit);
        return true;
    }
    std::uint64_t UploadCPUWriteBounds(SDL_Texture* destination, const BitmapView& view,
                                      SDL_Rect rect, bool opaque, bool flipped,
                                      const Entry* protect, std::uint64_t reserved)
    {
        auto& patch = uploadPatches[opaque ? 1 : 0];
        const auto payload = std::uint64_t(rect.w) * rect.h * 4;
        const auto imageBytes = std::uint64_t(view.width) * view.height * 4;
        const auto limit = (std::min)(MaxUploadPatchBytes, imageBytes * 3 / 4);
        if (payload > limit) return 0;
        const int halfHeight = (rect.h + 1) / 2;
        if (!patch || patch->width < rect.w || patch->height < halfHeight ||
            patch->bytes > (std::min)(limit, payload * 2))
        {
            BitmapView patchSize;
            const auto alignPatch = [](int n, int maximum) {
                constexpr int PatchAlignment = 16;
                return (std::min)(maximum, ((n - 1) / PatchAlignment + 1) * PatchAlignment);
            };
            patchSize.width = alignPatch(rect.w, view.width);
            patchSize.height = alignPatch(rect.h, view.height);
            patch.reset();
            const auto fits = [&] {
                const auto size = std::uint64_t(patchSize.width) * patchSize.height * 4;
                return size <= limit && MakeUploadHeadroom(size, reserved);
            };
            if (!fits()) {
                // Limit a single update to two strips when the scene cannot
                // afford one staging texture for the entire dirty rectangle.
                patchSize.height = alignPatch(halfHeight, view.height);
                if (!fits()) return 0;
            }
            // The staging texture uses the same SDL format as its destination.
            // Allocate it outside the streaming recycle pool so varying patch
            // sizes cannot retain multiple staging allocations.
            patch = Create(patchSize, true, opaque, protect);
            if (!patch) return 0;
        }
        KRKRNS_STAGE("gpu-upload");
        const int rowBytes = rect.w * 4;
        const int patchPitch = patch->width * 4;
        const auto* pixels = view.row0 + std::ptrdiff_t(rect.y) * view.pitch + std::ptrdiff_t(rect.x) * 4;
        int stride = view.pitch;
        if (flipped) {
            pixels += std::ptrdiff_t(rect.h - 1) * stride;
            stride = -stride;
            rect.y = view.height - rect.y - rect.h;
        }
        auto* staging = patch->texture.load();
        std::uint64_t uploadedBytes = 0;
        // Some drivers corrupt texels outside a sub-image upload. Upload a
        // complete staging texture per strip and copy only its valid pixels.
        const auto copyStrip = [&](int offset) {
            KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasUpload, patch->bytes);
            KrkrNSPerfScope region(KrkrNSPerfOp::GpuCanvasUploadRegion, patch->bytes);
            const int rows = (std::min)(rect.h - offset, patch->height);
            const auto* input = pixels + std::ptrdiff_t(offset) * stride;
            const auto* uploadPixels = input;
            if (stride != rowBytes || patchPitch != rowBytes || rows != patch->height) {
                scratch.resize(std::size_t(patch->bytes));
                for (int y = 0; y < rows; ++y)
                    std::memcpy(scratch.data() + std::size_t(y) * patchPitch,
                                input + std::ptrdiff_t(y) * stride, rowBytes);
                uploadPixels = scratch.data();
            }
            if (SDL_UpdateTexture(staging, nullptr, uploadPixels, patchPitch) != 0) return false;
            uploadedBytes += patch->bytes;
            const SDL_Rect from{0, 0, rect.w, rows};
            const SDL_Rect to{rect.x, rect.y + offset, rect.w, rows};
            return SDL_RenderCopy(renderer, staging, &from, &to) == 0;
        };
        RendererScope scope(renderer);
        bool copied = scope.Begin(destination);
        for (int offset = 0; copied && offset < rect.h; offset += patch->height)
            copied = copyStrip(offset);
        if (!scope.Restore()) throw SubmittedGPUFailure();
        return copied ? uploadedBytes : 0;
    }
    bool Read(const std::shared_ptr<ResidentFrameState>& resource,
              std::uint8_t* row0, int pitch, Uint32 format)
    {
        if (!Owner() || !resource || !resource->texture.load()) return false;
        EndTarget();
        KRKRNS_STAGE("gpu-readback");
        KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasReadback,
            std::uint64_t(resource->width) * resource->height * 4);
        RendererScope scope(renderer);
        if (!scope.Begin(resource->texture.load())) return false;
        // SDL handles its own GLES framebuffer orientation and format. The
        // bounded read rectangles avoid drivers truncating a full large row.
        scratch.resize(std::size_t(ReadTile) * ReadTile * 4);
        for (int y = 0; y < resource->height; y += ReadTile) {
            for (int x = 0; x < resource->width; x += ReadTile) {
                SDL_Rect rect{x, y, (std::min)(ReadTile, resource->width - x),
                                   (std::min)(ReadTile, resource->height - y)};
                if (SDL_RenderReadPixels(renderer, &rect, format,
                    scratch.data(), rect.w * 4) != 0) return false;
                for (int row = 0; row < rect.h; ++row)
                    std::memcpy(row0 + std::ptrdiff_t(y + row) * pitch + x * 4,
                        scratch.data() + std::size_t(row) * rect.w * 4,
                        std::size_t(rect.w) * 4);
            }
        }
        return scope.Restore();
    }
    bool Sync(Entry& entry)
    {
        if (!entry.cpuStale) return true;
        if (!ValidView(entry.view) || !entry.targetValid ||
            !Read(entry.target, entry.view.row0, entry.view.pitch, SDL_PIXELFORMAT_ARGB8888))
            return false;
        entry.cpuStale = false;
        return true;
    }
    bool Target(Entry& entry, bool writing)
    {
        if (!entry.opaqueTarget || entry.view.volatileCPU) return false;
        if (!entry.target || (!entry.targetValid && entry.target->snapshots.load(std::memory_order_relaxed)))
            entry.target = Create(entry.view, true, false, &entry);
        if (!entry.target) return false;
        if (!entry.targetValid) {
            if (entry.cpuStale || !Upload(entry.target, entry.view)) return false;
            entry.targetValid = true;
        }
        if (writing && entry.target->snapshots.load(std::memory_order_relaxed)) {
            // Completed frames own GPU resources, not engine storage. Preserve
            // a queued frame when its bitmap is written again before display.
            auto copy = Create(entry.view, true, false, &entry);
            if (!copy) return false;
            EndTarget();
            KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasCopy,
                std::uint64_t(entry.view.width) * entry.view.height * 4);
            RendererScope scope(renderer);
            auto* source = entry.target->texture.load();
            if (!scope.Begin(copy->texture.load()) ||
                SDL_SetTextureColorMod(source, 255, 255, 255) != 0 ||
                SDL_SetTextureAlphaMod(source, 255) != 0 ||
                SDL_SetTextureBlendMode(source, SDL_BLENDMODE_NONE) != 0)
                return false;
            const bool copied = SDL_RenderCopy(renderer, source, nullptr, nullptr) == 0;
            const bool restored = scope.Restore();
            if (!copied || !restored) throw SubmittedGPUFailure();
            entry.target = std::move(copy);
        }
        return true;
    }
    std::shared_ptr<ResidentFrameState> Source(Entry& entry, bool opaque, bool allowFlipped = true,
                                               std::uint64_t reserved = 0)
    {
        if (!opaque && entry.opaqueTarget && entry.targetValid) return entry.target;
        if (auto asset = entry.loaded.lock(); asset && asset->Matches(entry.view)) {
            if (!opaque) {
                if (asset->texture && asset->texture->epoch == epoch && asset->texture->texture.load()) {
                    entry.rgba = asset->texture;
                    entry.rgbaValid = true; entry.rgbaVersion = entry.view.version;
                    return entry.rgba;
                }
                const auto* pixels = asset->CPUBuffer();
                if (!pixels) return {};
                auto view = entry.view;
                view.row0 = asset->Row0(pixels);
                auto texture = Create(view, false, false, &entry);
#if defined(__SWITCH__) || defined(KRKRNS_GPU_FLIP_UPLOAD_TEST)
                const bool flipAsset = FlipUploadEnabled();
#else
                constexpr bool flipAsset = false;
#endif
                if (!texture || !Upload(texture, view, flipAsset)) return {};
                asset->texture = texture;
                entry.rgba = texture;
                entry.rgbaValid = true; entry.rgbaVersion = entry.view.version;
                return texture;
            }
            // Legacy constant-opacity Copy still needs its RGB888 view.
            const auto* pixels = asset->CPUBuffer();
            if (!pixels) return {};
            entry.view.row0 = asset->Row0(pixels);
        }
        if (entry.cpuStale && !Sync(entry)) return {};
        auto& resource = opaque ? entry.opaque : entry.rgba;
        auto& valid = opaque ? entry.opaqueValid : entry.rgbaValid;
        auto& version = opaque ? entry.opaqueVersion : entry.rgbaVersion;
        // A source may already have been cached bottom-up before the same
        // storage is promoted to a loaded asset. Exported asset frames require
        // canonical orientation, so replace/re-upload even at the same version.
        const bool upload = !resource || !valid || entry.view.volatileCPU || version != entry.view.version ||
                            (!allowFlipped && resource->directFlipped);
        const bool reuse = upload && resource && resource.use_count() == 1;
        if (!resource || (upload && !reuse))
            resource = Create(entry.view, false, opaque, &entry);
        if (!resource) return {};
        if (upload) {
#if defined(__SWITCH__) || defined(KRKRNS_GPU_FLIP_UPLOAD_TEST)
            const bool ordinarySource = allowFlipped && FlipUploadEnabled() && entry.loaded.expired();
#else
            constexpr bool ordinarySource = false;
#endif
            const bool bounded = reuse && valid && !entry.opaqueTarget && entry.loaded.expired() &&
                entry.boundedWriteVersion && entry.boundedWriteVersion == entry.view.version &&
                version == entry.view.version - 1 && CanUseCPUWriteBounds(entry.view) &&
                resource->directFlipped == (ordinarySource && entry.view.pitch < 0);
            valid = false;
            bool uploaded = false;
            if (bounded) {
                const auto& rect = entry.cpuWriteBounds;
                if (!rect.w) uploaded = true;
                else if (!resource->streaming)
                    uploaded = UploadCPUWriteBounds(resource->texture.load(), entry.view,
                        rect, resource->opaque, resource->directFlipped, &entry, reserved) != 0;
                else if (std::uint64_t(rect.w) * rect.h * 4 <= MaxUploadPatchBytes) {
                    // A streaming texture cannot be the destination of the
                    // GPU copy. Its previous generation has no users, so
                    // release it before allocating the full-size replacement.
                    {
                        std::lock_guard<std::mutex> lock(epoch->mutex);
                        DestroyTexture(*epoch, *resource, false);
                    }
                    resource = Create(entry.view, true, opaque, &entry);
                    uploaded = resource && Upload(resource, entry.view, ordinarySource);
                    if (!uploaded) {
                        resource.reset();
                        resource = Create(entry.view, false, opaque, &entry);
                    }
                }
            }
            if (!uploaded && (!resource || !Upload(resource, entry.view, ordinarySource))) return {};
            valid = true; version = entry.view.version;
        }
        return resource;
    }
    std::shared_ptr<ResidentFrameState> SceneSource(Entry& entry, bool opaque, std::uint64_t reserved)
    {
        if (!opaque || !entry.cpuStale) return Source(entry, opaque, true, reserved);
        // Copy inside a private group ignores source alpha. Derive its RGB888
        // view on GPU when the source is already authoritative there; never
        // force a synchronous CPU mirror just to discard that alpha channel.
        if (!entry.opaqueTarget || !entry.targetValid || !entry.target) return {};
        if (!entry.sceneOpaque)
            entry.sceneOpaque = Create(entry.view, true, true, &entry);
        if (!entry.sceneOpaque) return {};
        if (!entry.sceneOpaqueValid) {
            EndTarget();
            RendererScope scope(renderer);
            auto* texture = entry.target->texture.load();
            bool good = scope.Begin(entry.sceneOpaque->texture.load()) &&
                SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE) == 0 &&
                SDL_SetTextureColorMod(texture, 255, 255, 255) == 0 &&
                SDL_SetTextureAlphaMod(texture, 255) == 0;
            if (!good) {
                if (!scope.Restore()) throw SubmittedGPUFailure();
                return {};
            }
            KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasCopy,
                std::uint64_t(entry.view.width) * entry.view.height * 4);
            good = SDL_RenderCopy(renderer, texture, nullptr, nullptr) == 0;
            const bool restored = scope.Restore();
            if (!good || !restored) throw SubmittedGPUFailure();
            entry.sceneOpaqueValid = true;
        }
        return entry.sceneOpaque;
    }
    bool Draw(Entry& target, const std::shared_ptr<ResidentFrameState>& source,
              const SDL_Rect& from, const SDL_Rect& to, BitmapBlend method,
              int opacity, bool holdAlpha)
    {
        SDL_Rect flipped{};
        if (source->directFlipped && !FlippedSourceRect(from, source->height, flipped)) return false;
        if (!Target(target, true)) return false;
        auto* texture = source->texture.load();
        SDL_BlendMode blend = SDL_BLENDMODE_NONE;
        Uint8 color = 255;
        if (method == BitmapBlend::Copy) {
            if (opacity != 255) blend = SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
            else if (holdAlpha) blend = SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ZERO, SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
        } else if (method == BitmapBlend::Alpha) {
            // NX RenderManager_ogl AlphaBlend uses exactly these factors,
            // preserving destination alpha on an opaque render target.
            blend = SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
        } else {
            // NX AdditiveAlphaBlend emits s*opacity, ONE / ONE_MINUS_SRC_ALPHA
            // for RGB and ZERO / ONE for alpha (premultiplied source).
            blend = SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
            color = Uint8(opacity);
        }
        if (SDL_SetTextureBlendMode(texture, blend) != 0 ||
            SDL_SetTextureColorMod(texture, color, color, color) != 0 ||
            SDL_SetTextureAlphaMod(texture, Uint8(opacity)) != 0) return false;
        // Draw() must never sample the canvas it is writing: that is a
        // feedback loop for GLES and a stall on the emulator's backend.
        if (target.target && texture == target.target->texture.load()) return false;
        if (!BeginTarget(target.target)) return false;
        // Mark before executing: even a failed partially executed submission
        // must synchronize its current GPU pixels before any CPU fallback.
        target.cpuStale = true;
        target.rgbaValid = target.opaqueValid = target.sceneOpaqueValid = false;
        KRKRNS_STAGE("gpu-draw");
        KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasDraw,
            std::uint64_t(to.w) * to.h * 4);
        const bool good = source->directFlipped
            ? SDL_RenderCopyEx(renderer, texture, &flipped, &to, 0.0, nullptr, SDL_FLIP_VERTICAL) == 0
            : SDL_RenderCopy(renderer, texture, &from, &to) == 0;
        if (!good) { EndTarget(); throw SubmittedGPUFailure(); }
        EndPrimitive();
        // Once a draw was attempted, neither a driver error nor a failure to
        // restore SDL state proves that no pixels were written. Returning
        // false here would replay Alpha/AddAlpha over those pixels on CPU.
        return true;
    }
};

ResidentFrame::ResidentFrame(std::shared_ptr<ResidentFrameState> state, bool snapshot)
    : state_(std::move(state))
{
    if (snapshot) snapshot_ = std::make_shared<ResidentFrameSnapshot>(state_);
}
SDL_Texture* ResidentFrame::Texture() const noexcept
{
    return state_ && state_->epoch->alive.load(std::memory_order_acquire) &&
        SDL_ThreadID() == state_->epoch->owner ? state_->texture.load() : nullptr;
}
int ResidentFrame::Width() const noexcept { return state_ ? state_->width : 0; }
int ResidentFrame::Height() const noexcept { return state_ ? state_->height : 0; }

SDLBitmapCompositor::SDLBitmapCompositor() = default;
SDLBitmapCompositor::~SDLBitmapCompositor()
{
    // Normal teardown calls ResetRenderer before SDL destroys its context.
    // Never issue late SDL calls from static destruction after that context.
    if (impl_ && impl_->epoch) {
        if (impl_->drawScope) impl_->drawScope->Abandon();
        std::lock_guard<std::mutex> lock(impl_->epoch->mutex);
        impl_->epoch->alive.store(false);
        for (auto* state = impl_->epoch->resources; state; state = state->allNext)
            state->texture.store(nullptr);
    }
}

bool SDLBitmapCompositor::BindRenderer(SDL_Renderer* renderer)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!renderer) return ResetRenderer();
    if (impl_ && impl_->renderer == renderer) return impl_->Owner();
    if (impl_ && !ResetRenderer()) return false;
    try {
        auto next = std::make_unique<Impl>();
        if (SDL_GetRendererInfo(renderer, &next->info) != 0 ||
            !(next->info.flags & SDL_RENDERER_TARGETTEXTURE) ||
            !(next->info.flags & SDL_RENDERER_ACCELERATED)) return false;
        next->renderer = renderer;
        next->epoch = std::make_shared<RendererEpoch>();
        next->epoch->renderer = renderer; next->epoch->owner = SDL_ThreadID();
        impl_ = std::move(next);
        return true;
    } catch (...) { return false; }
}

bool SDLBitmapCompositor::ResetRenderer()
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_) return true;
    if (!impl_->Owner()) return false;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        try { impl_->EndTarget(); } catch (...) { return false; }
        for (auto& item : impl_->entries) if (!impl_->Sync(item.second)) return false;
        DrainRetired(impl_->epoch);
        {
            std::lock_guard<std::mutex> epochLock(impl_->epoch->mutex);
            for (auto* state = impl_->epoch->resources; state; state = state->allNext)
                DestroyTexture(*impl_->epoch, *state);
            // Pooled textures are no longer owner-thread resources; the
            // renderer is about to go away with them.
            TrimTexturePool(*impl_->epoch);
            impl_->epoch->alive.store(false, std::memory_order_release);
        }
        // A worker may have retired a frame between the first drain and the
        // epoch lock. Once alive=false no new deferred retirement is possible.
        DrainRetired(impl_->epoch);
    }
    impl_.reset();
    return true;
}

void SDLBitmapCompositor::DiscardRenderer() noexcept
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_) return;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const bool owner = SDL_ThreadID() == impl_->epoch->owner;
        if (owner) { try { impl_->EndTarget(); } catch (...) {} }
        // Lost-device/foreign-thread teardown cannot restore a live renderer.
        // Invalidate the retained scope before its destructor can call SDL.
        if (impl_->drawScope) impl_->drawScope->Abandon();
        if (owner) DrainRetired(impl_->epoch);
        {
            std::lock_guard<std::mutex> epochLock(impl_->epoch->mutex);
            for (auto* state = impl_->epoch->resources; state; state = state->allNext) {
                if (owner) DestroyTexture(*impl_->epoch, *state);
                else state->texture.store(nullptr);
            }
            if (owner) TrimTexturePool(*impl_->epoch);
            impl_->epoch->alive.store(false, std::memory_order_release);
        }
        // All retired textures have been destroyed (or left owned by SDL for
        // SDL_DestroyRenderer on its thread). This drain only unlinks nodes.
        DrainRetired(impl_->epoch);
    }
    impl_.reset();
}

SDL_Renderer* SDLBitmapCompositor::Renderer() const noexcept
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    return impl_ ? impl_->renderer : nullptr;
}

std::uint64_t SDLBitmapCompositor::LogicalTextureBytes() const noexcept
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    return impl_ ? impl_->epoch->bytes.load(std::memory_order_relaxed) : 0;
}

std::uint64_t SDLBitmapCompositor::UploadDisplayPatch(SDL_Texture* target,
    const SDL_Surface& surface, const SDL_Rect& changed)
{
    if (!target || !surface.pixels || !surface.format ||
        surface.format->format != SDL_PIXELFORMAT_RGB888 || SDL_MUSTLOCK(&surface) ||
        surface.pitch < std::int64_t(surface.w) * 4 ||
        changed.w <= 0 || changed.h <= 0 || changed.x < 0 || changed.y < 0 ||
        std::int64_t(changed.x) + changed.w > surface.w ||
        std::int64_t(changed.y) + changed.h > surface.h ||
        std::uint64_t(changed.w) * changed.h > std::uint64_t(surface.w) * surface.h / 4)
        return 0;

    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner()) return 0;
    Uint32 format = SDL_PIXELFORMAT_UNKNOWN;
    int access = 0, width = 0, height = 0;
    if (SDL_QueryTexture(target, &format, &access, &width, &height) != 0 ||
        format != SDL_PIXELFORMAT_RGB888 || access != SDL_TEXTUREACCESS_TARGET ||
        width != surface.w || height != surface.h) return 0;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->EndTarget();
    BitmapView view;
    view.row0 = static_cast<std::uint8_t*>(surface.pixels);
    view.pitch = surface.pitch;
    view.width = surface.w;
    view.height = surface.h;
    try {
        return impl_->UploadCPUWriteBounds(target, view, changed, true, false, nullptr, 0);
    } catch (const SubmittedGPUFailure&) {
        throw;
    } catch (const std::bad_alloc&) {
        return 0;
    }
}

bool SDLBitmapCompositor::PrepareSource(const BitmapView& view)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || view.volatileCPU ||
        krkrsdl2_force_software_composition()) return false;
    ExternalBitmapTransaction transaction;
    if (!AddExternalView(transaction, view) || !transaction.TryAcquire()) return false;
    try {
        // Count eligible attempts, including cache hits and safe failures.
        // Nested gpu-canvas-upload records distinguish actual source uploads.
        KrkrNSPerfScope perfPrepare(KrkrNSPerfOp::GpuSourcePrepare);
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (auto* old = impl_->Find(view))
            if (!transaction.Defer(old->view.externalView)) return false;
        auto* entry = impl_->Get(view);
        if (!entry) return false;
        // Source() can normally materialize GPU-only pixels. Preparation must
        // instead reuse an already valid authoritative texture or do nothing.
        // CPU-current sources need only the normal versioned RGBA upload.
        if (entry->cpuStale && !(entry->opaqueTarget && entry->targetValid && entry->target))
            return false;
        return bool(impl_->Source(*entry, false));
    } catch (const SubmittedGPUFailure&) { throw; }
      catch (...) { return false; }
}

LoadedBitmapSource SDLBitmapCompositor::CreateLoadedSource(const BitmapView& view,
    void*& cpuAllocation, AllocateLoadedPixels allocate, FreeLoadedPixels release,
    bool allowCPURelease)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || view.sourceHandle || view.externalView || view.volatileCPU ||
        !view.row0 || !cpuAllocation || !allocate || !release ||
        krkrsdl2_force_software_composition() || !impl_->Fits(view) ||
        (view.gpuWriteTracked && view.gpuWriteTracked->load(std::memory_order_acquire))) return {};
    const auto pitch = view.pitch < 0 ? -std::int64_t(view.pitch) : std::int64_t(view.pitch);
    const auto bytes = std::uint64_t(pitch) * view.height;
    if (bytes > (std::numeric_limits<std::uint32_t>::max)() ||
        std::uint64_t(view.width) * view.height * 4 > TextureBudget()) return {};
    auto* base = view.row0 + (view.pitch < 0 ? std::ptrdiff_t(view.height - 1) * view.pitch : 0);
    if (base != cpuAllocation) return {};
    try {
        KrkrNSPerfScope perfPrepare(KrkrNSPerfOp::GpuSourcePrepare);
        auto asset = std::make_shared<LoadedBitmapSourceState>();
        asset->storage = view.storage; asset->serial = view.serial; asset->version = view.version;
        asset->width = view.width; asset->height = view.height; asset->pitch = view.pitch;
        asset->bytes = static_cast<std::uint32_t>(bytes);
        asset->allocate = allocate; asset->release = release;
        // The decoded pixels themselves are the recovery source: they are
        // already handed over just below (cpuAllocation -> asset->cpu), so a
        // device reset or texture eviction can re-upload them without a copy.
        //
        // This used to build a zlib-compressed copy on every load so the raw
        // pixels could be freed afterwards. That compression ran inside the
        // load path the engine reports as image decoding and cost ~60ms per
        // background image; on a 1920x263 title the codec itself needed 8ms of
        // the 68ms measured. Keeping the raw pixels trades memory for that
        // time, and the call sites do not release the CPU mirror while their
        // texture is live.
        (void)allowCPURelease;
        {
            std::lock_guard<std::mutex> lock(impl_->mutex);
            auto* entry = impl_->Get(view);
            if (!entry || entry->opaqueTarget || entry->cpuStale) return {};
            auto texture = impl_->Source(*entry, false, true);
            if (!texture) return {};
            asset->texture = std::move(texture);
            entry->loaded = asset;
            asset->cpu = cpuAllocation;
            asset->ownsCPU = true;
            cpuAllocation = nullptr;
        }
        // Compressing an over-budget mirror releases engine-allocated pixels,
        // so do it outside impl_->mutex (the allocator can compact caches).
        impl_->RegisterMirror(asset);
        return LoadedBitmapSource(std::move(asset));
    } catch (const SubmittedGPUFailure&) { throw; }
      catch (...) { return {}; }
}

bool SDLBitmapCompositor::SetOpaqueTarget(const BitmapView& view)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || view.volatileCPU || view.sourceHandle || view.externalView) return false;
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto* entry = impl_->Get(view);
        if (!entry) return false;
        entry->opaqueTarget = true;
        if (view.gpuWriteTracked)
            view.gpuWriteTracked->store(true, std::memory_order_release);
        return true;
    } catch (...) { return false; }
}

bool SDLBitmapCompositor::IsOpaqueTarget(const BitmapView& view) const noexcept
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || view.externalView) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto* entry = impl_->Find(view);
    return entry && entry->opaqueTarget && !view.volatileCPU;
}

bool SDLBitmapCompositor::HasGPUWrites(const BitmapView& view) const noexcept
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || view.externalView) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto* entry = impl_->Find(view);
    return entry && entry->cpuStale;
}

bool SDLBitmapCompositor::BeginBatch()
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner()) return false;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->EndTarget();
    ++impl_->batchDepth;
    return true;
}

void SDLBitmapCompositor::EndBatch()
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner()) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->batchDepth) --impl_->batchDepth;
    impl_->EndTarget();
}

bool SDLBitmapCompositor::TryCopy(const BitmapView& target, int x, int y,
    const BitmapView& source, const SDL_Rect& rect)
{
    return TryBlt(target, x, y, source, rect, BitmapBlend::Copy, 255, false);
}

bool SDLBitmapCompositor::TryBlt(const BitmapView& target, int x, int y,
    const BitmapView& source, const SDL_Rect& rect, BitmapBlend method, int opacity, bool holdAlpha)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || target.externalView || !ValidView(target) || !ValidView(source) ||
        Identity(target) == Identity(source) || opacity <= 0 || opacity > 255 ||
        (method != BitmapBlend::Copy && method != BitmapBlend::Alpha &&
         method != BitmapBlend::AddAlpha)) return false;
    ExternalBitmapTransaction transaction;
    if (!AddExternalView(transaction, source) || !transaction.TryAcquire()) return false;
    SDL_Rect from{}, to{};
    if (!ClipCopy(target, x, y, source, rect, from, to)) return false;
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto* destination = impl_->Find(target);
        if (!destination || !destination->opaqueTarget) return false;
        if (auto* old = impl_->Find(source))
            if (!transaction.Defer(old->view.externalView)) return false;
        destination = impl_->Get(target);
        auto* input = impl_->Get(source);
        if (!destination || !input) return false;
        auto texture = impl_->Source(*input, method == BitmapBlend::Copy && opacity < 255);
        return texture && impl_->Draw(*destination, texture, from, to, method, opacity, holdAlpha);
    } catch (const SubmittedGPUFailure&) { throw; }
      catch (...) { return false; }
}

bool SDLBitmapCompositor::TryFill(const BitmapView& target, const SDL_Rect& rect, std::uint32_t color)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || target.externalView || !ValidView(target)) return false;
    SDL_Rect clipped{}, bounds{0, 0, target.width, target.height};
    if (!SDL_IntersectRect(&rect, &bounds, &clipped)) return false;
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto* entry = impl_->Find(target);
        if (!entry || !entry->opaqueTarget) return false;
        entry = impl_->Get(target);
        if (!entry || !impl_->Target(*entry, true)) return false;
        if (!impl_->BeginTarget(entry->target) ||
            SDL_SetRenderDrawBlendMode(impl_->renderer, SDL_BLENDMODE_NONE) != 0 ||
            SDL_SetRenderDrawColor(impl_->renderer, Uint8(color >> 16), Uint8(color >> 8),
                                  Uint8(color), Uint8(color >> 24)) != 0) {
            impl_->EndTarget();
            return false;
        }
        entry->cpuStale = true;
        entry->rgbaValid = entry->opaqueValid = entry->sceneOpaqueValid = false;
        KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasDraw,
            std::uint64_t(clipped.w) * clipped.h * 4);
        const bool good = SDL_RenderFillRect(impl_->renderer, &clipped) == 0;
        if (!good) { impl_->EndTarget(); throw SubmittedGPUFailure(); }
        impl_->EndPrimitive();
        return true;
    } catch (const SubmittedGPUFailure&) { throw; }
      catch (...) { return false; }
}

bool SDLBitmapCompositor::TryRenderScene(const BitmapView& output,
    const std::vector<SceneGroup>& groups)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || output.externalView || !ValidView(output) || output.volatileCPU ||
        groups.empty() || groups.size() > 4096 || !groups[0].opaque ||
        groups[0].width != output.width || groups[0].height != output.height) {
        SDL_SetError("GPU scene: invalid owner, opaque output or root dimensions");
        return false;
    }
    ExternalBitmapTransaction transaction;
    bool submitted = false;
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto* destination = impl_->Find(output);
        if (!destination || !destination->opaqueTarget) {
            SDL_SetError("GPU scene: output is not a registered opaque canvas");
            return false;
        }
        impl_->EndTarget();
        constexpr std::size_t MaxDepth = 64, MaxDraws = 65536;
        std::vector<std::array<SDL_Point, 2>> sizes;
        std::vector<bool> active(groups.size()), reached(groups.size());
        std::size_t visits = 0, drawCount = 0;
        const auto rectValid = [](const SDL_Rect& r) {
            const auto right = std::int64_t(r.x) + r.w, bottom = std::int64_t(r.y) + r.h;
            return r.w >= 0 && r.h >= 0 && right <= (std::numeric_limits<int>::max)() &&
                right >= (std::numeric_limits<int>::min)() && bottom <= (std::numeric_limits<int>::max)() &&
                bottom >= (std::numeric_limits<int>::min)();
        };
        const auto validate = [&](auto&& self, std::size_t index, std::size_t depth) -> bool {
            if (index >= groups.size() || depth >= MaxDepth || active[index] || ++visits > MaxDraws) return false;
            const auto& group = groups[index];
            if ((group.opaque && group.additiveAlpha) || group.width <= 0 || group.height <= 0 ||
                group.width > (impl_->info.max_texture_width ? impl_->info.max_texture_width : 4096) ||
                group.height > (impl_->info.max_texture_height ? impl_->info.max_texture_height : 4096)) return false;
            if (sizes.size() <= depth) sizes.resize(depth + 1);
            auto& size = sizes[depth][group.opaque ? 1 : 0];
            size.x = (std::max)(size.x, group.width); size.y = (std::max)(size.y, group.height);
            active[index] = reached[index] = true;
            for (const auto& draw : group.draws) {
                if (++drawCount > MaxDraws || draw.opacity < 0 || draw.opacity > 255 ||
                    !rectValid(draw.destination) ||
                    (draw.blend != BitmapBlend::Copy && draw.blend != BitmapBlend::Alpha &&
                     draw.blend != BitmapBlend::AddAlpha)) return false;
                if (draw.kind == SceneDrawKind::Fill) continue;
                if (!rectValid(draw.source) || draw.source.w != draw.destination.w ||
                    draw.source.h != draw.destination.h) return false;
                if (draw.kind == SceneDrawKind::Group) {
                    if (!self(self, draw.group, depth + 1)) return false;
                } else if (draw.kind != SceneDrawKind::Bitmap || !impl_->Fits(draw.bitmap) ||
                           Identity(draw.bitmap) == Identity(output) ||
                           !AddExternalView(transaction, draw.bitmap)) return false;
            }
            active[index] = false;
            return true;
        };
        if (!validate(validate, 0, 0) ||
            std::find(reached.begin(), reached.end(), false) != reached.end()) {
            SDL_SetError("GPU scene: invalid graph, depth, size, opacity, source or one-to-one rectangle");
            return false;
        }
        // Validate all generations under globally ordered gates before any
        // scene submission; concurrent publishers fail rather than block.
        if (!transaction.TryAcquire()) return false;

        // Plan unique representations before any upload. A volatile CPU source
        // is captured once per scene, not once per occurrence in its tree.
        std::unordered_map<Key, unsigned, KeyHash> sourceNeeds;
        std::unordered_map<Key, BitmapView, KeyHash> sourceViews;
        for (std::size_t i = 0; i < groups.size(); ++i) {
            for (std::size_t j = 0; j < groups[i].draws.size(); ++j) {
                const auto& draw = groups[i].draws[j];
                if (draw.kind != SceneDrawKind::Bitmap || !draw.opacity ||
                    !draw.destination.w || !draw.destination.h) continue;
                const auto key = Identity(draw.bitmap);
                auto inserted = sourceViews.emplace(key, draw.bitmap);
                const auto& prior = inserted.first->second;
                if (prior.row0 != draw.bitmap.row0 || prior.width != draw.bitmap.width ||
                    prior.height != draw.bitmap.height || prior.pitch != draw.bitmap.pitch ||
                    prior.version != draw.bitmap.version || prior.volatileCPU != draw.bitmap.volatileCPU ||
                    prior.externalView != draw.bitmap.externalView)
                    return false;
                // Copy's constant coverage is applied by scene commands, so
                // every bitmap representation can reuse its RGBA source.
                sourceNeeds[key] |= 1u;
            }
        }
        // Budget planning must not disturb the legacy fallback's warm caches.
        // In particular, Get() can discard resized entries, so it belongs to
        // the commit below rather than this read-only working-set calculation.
        const auto compatible = [&](const BitmapView& view, const Impl::Entry* entry) {
            if (!impl_->Fits(view)) return false;
            if (entry && entry->cpuStale &&
                (entry->view.width != view.width || entry->view.height != view.height ||
                 entry->view.row0 != view.row0 || entry->view.version != view.version)) {
                SDL_SetError("GPU bitmap changed without CPU synchronization");
                return false;
            }
            return true;
        };
        const auto resized = [](const BitmapView& view, const Impl::Entry* entry) {
            return entry && (entry->view.width != view.width || entry->view.height != view.height);
        };
        if (!compatible(output, destination)) return false;
        for (const auto& item : sourceViews)
            if (!compatible(item.second, impl_->Find(item.second))) return false;

        struct Eviction {
            std::shared_ptr<ResidentFrameState>* resource;
            bool* valid;
            std::uint64_t used;
            std::shared_ptr<LoadedBitmapSourceState> asset;
        };
        std::vector<Eviction> optional;
        std::uint64_t additional = 0, mandatoryFreed = 0, optionalFreed = 0;
        std::uint64_t sourceAdditional = 0, outputAdditional = 0, poolAdditional = 0;
        const auto releasedBytes = [&](const auto& resource, const Impl::Entry* entry = nullptr) -> std::uint64_t {
            return resource && (entry ? impl_->Disposable(*entry, resource) : resource.use_count() == 1) ? resource->bytes : 0;
        };
        const auto disposable = [&](auto& resource, bool* valid, std::uint64_t used, bool keep,
                                    const Impl::Entry* entry = nullptr) {
            if (!keep && resource && (entry ? impl_->Disposable(*entry, resource) : resource.use_count() == 1)) {
                optional.push_back({&resource, valid, used, entry ? impl_->CacheOwner(*entry, resource) : nullptr});
                optionalFreed += resource->bytes;
            }
        };
        for (auto& patch : impl_->uploadPatches) disposable(patch, nullptr, 0, false);
        const bool outputResized = resized(output, destination);
        if (outputResized || !destination->target || destination->target->snapshots.load()) {
            outputAdditional = std::uint64_t(output.width) * output.height * 4;
            additional += outputAdditional;
        }
        for (auto& item : impl_->entries) {
            auto& entry = item.second;
            auto needed = sourceNeeds.find(item.first);
            const unsigned flags = needed == sourceNeeds.end() ? 0 : needed->second;
            auto source = sourceViews.find(item.first);
            const bool changedSize = &entry == destination ? outputResized :
                source != sourceViews.end() && resized(source->second, &entry);
            if (changedSize) {
                mandatoryFreed += releasedBytes(entry.target) + releasedBytes(entry.rgba, &entry) +
                    releasedBytes(entry.opaque) + releasedBytes(entry.sceneOpaque);
            } else {
                const bool direct = entry.opaqueTarget && entry.targetValid;
                disposable(entry.rgba, &entry.rgbaValid, entry.used, (flags & 1) && !direct, &entry);
                disposable(entry.opaque, &entry.opaqueValid, entry.used, (flags & 2) && !entry.cpuStale);
                disposable(entry.sceneOpaque, &entry.sceneOpaqueValid, entry.used, (flags & 2) && entry.cpuStale);
            }
        }
        for (const auto& item : sourceViews) {
            const auto& view = item.second;
            const auto* entry = impl_->Find(view);
            const unsigned flags = sourceNeeds.at(item.first);
            const bool sameSize = entry && !resized(view, entry);
            const bool direct = sameSize && entry->opaqueTarget && entry->targetValid;
            const auto asset = view.sourceHandle.state_;
            const bool residentAsset = asset && asset->texture && asset->texture->epoch == impl_->epoch &&
                asset->texture->texture.load();
            const auto bytes = std::uint64_t(view.width) * view.height * 4;
            if ((flags & 1) && !direct && !residentAsset && (!sameSize || !entry->rgba ||
                ((!entry->rgbaValid || view.volatileCPU || entry->rgbaVersion != view.version) && entry->rgba.use_count() > 1))) {
                additional += bytes; sourceAdditional += bytes;
            }
            if (flags & 2) {
                if (!sameSize || (entry->cpuStale ? !entry->sceneOpaque : (!entry->opaque ||
                    ((!entry->opaqueValid || view.volatileCPU || entry->opaqueVersion != view.version) && entry->opaque.use_count() > 1)))) {
                    additional += bytes; sourceAdditional += bytes;
                }
            }
        }
        // Keep inactive slots while memory is plentiful. A slot that must grow
        // is replaced only after feasibility is known; use this scene's actual
        // dimensions rather than multiplying unrelated width/height maxima.
        for (std::size_t depth = 1; depth < (std::max)(sizes.size(), impl_->scenePool.size()); ++depth) {
            for (unsigned opaque = 0; opaque != 2; ++opaque) {
                const auto size = depth < sizes.size() ? sizes[depth][opaque] : SDL_Point{};
                auto* target = depth < impl_->scenePool.size() ? &impl_->scenePool[depth][opaque] : nullptr;
                if (!size.x) {
                    if (target) disposable(*target, nullptr, impl_->scenePoolUsed[depth][opaque], false);
                } else if (!target || !*target || (*target)->width < size.x || (*target)->height < size.y) {
                    if (target) mandatoryFreed += releasedBytes(*target);
                    const auto bytes = std::uint64_t(size.x) * size.y * 4;
                    additional += bytes; poolAdditional += bytes;
                }
            }
        }
        DrainRetired(impl_->epoch);
        const auto allocated = impl_->epoch->bytes.load();
        const auto minimumRetained = allocated - impl_->epoch->poolBytes - mandatoryFreed - optionalFreed;
        const auto budget = TextureBudget();
        if (additional > budget || minimumRetained > budget - additional) {
            SDL_SetError("GPU scene: texture budget required=%llu limit=%llu retained=%llu source=%llu output=%llu pool=%llu reclaimable=%llu",
                static_cast<unsigned long long>(minimumRetained + additional),
                static_cast<unsigned long long>(budget), static_cast<unsigned long long>(minimumRetained),
                static_cast<unsigned long long>(sourceAdditional), static_cast<unsigned long long>(outputAdditional),
                static_cast<unsigned long long>(poolAdditional),
                static_cast<unsigned long long>(mandatoryFreed + optionalFreed));
            return false;
        }
        // Commit only enough LRU eviction to fit the planned peak. Required
        // source representations and externally pinned resources never enter
        // this list, so individual Create() calls cannot evict a later input.
        TrimTexturePool(*impl_->epoch, budget - additional + mandatoryFreed);
        const auto retained = impl_->epoch->bytes.load() - mandatoryFreed;
        const auto requiredFree = retained + additional > budget ? retained + additional - budget : 0;
        if (requiredFree) {
            std::sort(optional.begin(), optional.end(), [](const Eviction& a, const Eviction& b) { return a.used < b.used; });
            std::uint64_t freed = 0;
            for (const auto& victim : optional) {
                freed += (*victim.resource)->bytes;
                if (victim.asset) victim.asset->texture.reset();
                victim.resource->reset();
                if (victim.valid) *victim.valid = false;
                if (freed >= requiredFree) break;
            }
        }
        for (const auto& item : sourceViews) {
            if (auto* old = impl_->Find(item.second))
                if (!transaction.Defer(old->view.externalView)) return false;
        }
        for (const auto& item : sourceViews)
            if (!impl_->Get(item.second)) return false;
        destination = impl_->Get(output);
        if (!destination) return false;
        if (impl_->scenePool.size() < sizes.size()) {
            // Grow timestamps first: if either allocation fails, every
            // existing pool slot still has a valid timestamp on the retry.
            impl_->scenePoolUsed.resize(sizes.size());
            impl_->scenePool.resize(sizes.size());
        }
        for (std::size_t depth = 1; depth < sizes.size(); ++depth) for (unsigned opaque = 0; opaque != 2; ++opaque) {
            auto& target = impl_->scenePool[depth][opaque];
            const auto size = sizes[depth][opaque];
            if (!size.x) continue;
            if (target && (target->width < size.x || target->height < size.y)) target.reset();
            impl_->scenePoolUsed[depth][opaque] = ++impl_->clock;
        }
        // Allocation failures are still safe fallback, but an oversized scene
        // cannot churn through its CPU uploads before discovering the budget.
        std::unordered_map<Key, std::array<std::shared_ptr<ResidentFrameState>, 2>, KeyHash> sources;
        KRKRNS_STAGE("gpu-scene-sources");
        for (const auto& item : sourceNeeds) {
            auto* entry = impl_->Find(sourceViews.at(item.first));
            auto& textures = sources[item.first];
            for (unsigned opaque = 0; opaque != 2; ++opaque) if (item.second & (1u << opaque)) {
                textures[opaque] = impl_->SceneSource(*entry, opaque != 0, additional);
                if (!textures[opaque]) return false;
            }
        }
        KRKRNS_STAGE("gpu-scene-create");
        if (!impl_->Target(*destination, true)) return false;
        for (std::size_t depth = 1; depth < sizes.size(); ++depth) for (unsigned opaque = 0; opaque != 2; ++opaque) {
            const auto size = sizes[depth][opaque]; auto& target = impl_->scenePool[depth][opaque];
            if (size.x && !target) {
                BitmapView view{}; view.width = size.x; view.height = size.y;
                target = impl_->Create(view, true, opaque != 0, destination);
                if (!target) return false;
            }
        }
        struct Command {
            std::shared_ptr<ResidentFrameState> target, source;
            SDL_Rect from{}, to{};
            SDL_BlendMode blend = SDL_BLENDMODE_NONE;
            Uint8 colorMod = 255, alphaMod = 255;
            std::uint32_t color = 0;
            bool output = false, groupBlit = false;
        };
        std::vector<Command> commands;
        commands.reserve(drawCount * 2 + visits);
        const auto blendMode = [](BitmapBlend method, int opacity, bool transparent, bool additiveTarget) {
            if (method == BitmapBlend::Copy && opacity == 255) return SDL_BLENDMODE_NONE;
            return SDL_ComposeCustomBlendMode(
                method == BitmapBlend::AddAlpha || (method == BitmapBlend::Copy && additiveTarget)
                    ? SDL_BLENDFACTOR_ONE : SDL_BLENDFACTOR_SRC_ALPHA,
                SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                transparent ? SDL_BLENDFACTOR_ONE : SDL_BLENDFACTOR_ZERO,
                transparent ? SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA : SDL_BLENDFACTOR_ONE,
                SDL_BLENDOPERATION_ADD);
        };
        const auto build = [&](auto&& self, std::size_t index, std::size_t depth) -> void {
            const auto& group = groups[index];
            auto target = depth ? impl_->scenePool[depth][group.opaque ? 1 : 0] : destination->target;
            if (depth) {
                Command clear; clear.target = target; clear.to = {0, 0, group.width, group.height};
                commands.push_back(std::move(clear)); // transparent black (RGB888 ignores A).
            }
            BitmapView bounds{}; bounds.width = group.width; bounds.height = group.height;
            for (std::size_t j = 0; j < group.draws.size(); ++j) {
                const auto& draw = group.draws[j];
                if (!draw.opacity || !draw.destination.w || !draw.destination.h) continue;
                Command command; command.target = target; command.output = depth == 0;
                BitmapBlend method = draw.blend;
                if (draw.kind == SceneDrawKind::Fill) {
                    SDL_Rect area{0, 0, group.width, group.height};
                    if (!SDL_IntersectRect(&draw.destination, &area, &command.to)) continue;
                    const auto scaled = [op = draw.opacity](unsigned c) { return (c * op + 127) / 255; };
                    const unsigned a = method == BitmapBlend::Copy && (depth || draw.opacity < 255)
                        ? 255 : (draw.color >> 24);
                    const unsigned r = (draw.color >> 16) & 255, g = (draw.color >> 8) & 255, b = draw.color & 255;
                    command.color = scaled(a) << 24 |
                        (method == BitmapBlend::AddAlpha ? scaled(r) : r) << 16 |
                        (method == BitmapBlend::AddAlpha ? scaled(g) : g) << 8 |
                        (method == BitmapBlend::AddAlpha ? scaled(b) : b);
                } else {
                    BitmapView source{};
                    if (draw.kind == SceneDrawKind::Group) {
                        const auto& child = groups[draw.group];
                        source.width = child.width; source.height = child.height;
                        method = child.opaque ? BitmapBlend::Copy : BitmapBlend::AddAlpha;
                        command.source = impl_->scenePool[depth + 1][child.opaque ? 1 : 0];
                        command.groupBlit = true;
                    } else {
                        source = draw.bitmap;
                        command.source = sources.at(Identity(draw.bitmap))[0];
                    }
                    if (!ClipCopy(bounds, draw.destination.x, draw.destination.y, source,
                                  draw.source, command.from, command.to)) continue;
                    if (draw.kind == SceneDrawKind::Group) self(self, draw.group, depth + 1);
                    command.alphaMod = Uint8(draw.opacity);
                    command.colorMod = method == BitmapBlend::AddAlpha ? Uint8(draw.opacity) : 255;
                }
                command.blend = blendMode(method, draw.opacity, depth && !group.opaque, group.additiveAlpha);
                const bool constantCopy = draw.kind == SceneDrawKind::Bitmap &&
                    draw.blend == BitmapBlend::Copy && draw.opacity < 255;
                if (constantCopy) {
                    // ConstAlphaBlend ignores source A. First attenuate D with
                    // constant coverage, then add S.rgb*coverage using ONE/ONE.
                    // Reference ConstAlphaBlend_a on an AddAlpha target instead
                    // adds unscaled S.rgb; preserve that original target type.
                    // This avoids another full-size RGB888 input allocation.
                    Command attenuate;
                    attenuate.target = target;
                    attenuate.to = command.to;
                    attenuate.output = command.output;
                    attenuate.color = std::uint32_t(draw.opacity) << 24;
                    attenuate.blend = SDL_ComposeCustomBlendMode(
                        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD,
                        depth && !group.opaque ? SDL_BLENDFACTOR_ONE : SDL_BLENDFACTOR_ZERO,
                        depth && !group.opaque ? SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA : SDL_BLENDFACTOR_ONE,
                        SDL_BLENDOPERATION_ADD);
                    commands.push_back(std::move(attenuate));
                    command.colorMod = group.additiveAlpha ? 255 : Uint8(draw.opacity);
                    command.alphaMod = 255;
                    command.blend = SDL_ComposeCustomBlendMode(
                        SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD,
                        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
                }
                const bool copyOpaqueAlpha = depth && !group.opaque &&
                    draw.kind == SceneDrawKind::Bitmap && draw.blend == BitmapBlend::Copy && draw.opacity == 255;
                Command opaqueAlpha;
                if (copyOpaqueAlpha) {
                    // Reference CopyOpaqueImage copies RGB and emits A=1. Use
                    // the existing RGBA input, then replace just destination A
                    // instead of retaining another full RGB888 source texture.
                    opaqueAlpha.target = target;
                    opaqueAlpha.to = command.to;
                    opaqueAlpha.color = 0xff000000u;
                    opaqueAlpha.blend = SDL_ComposeCustomBlendMode(
                        SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD,
                        SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ZERO, SDL_BLENDOPERATION_ADD);
                }
                commands.push_back(std::move(command));
                if (copyOpaqueAlpha) commands.push_back(std::move(opaqueAlpha));
            }
        };
        build(build, 0, 0);

        // Sampling the texture that is currently bound as the render target is
        // a feedback loop: GLES rejects it and some drivers (and the emulator's
        // Vulkan backend) stall instead of returning an error. Detect it before
        // the first pixel is written so the caller falls back to the CPU path.
        for (const auto& command : commands) {
            SDL_Rect flipped{};
            if (command.source && command.source->directFlipped &&
                !FlippedSourceRect(command.from, command.source->height, flipped)) return false;
            if (command.source && command.source->texture.load() == command.target->texture.load()) {
                SDL_SetError("GPU scene: source is the render target (feedback)");
                return false;
            }
        }

        // Probe every target and every blend/modulation combination before
        // the first scene pixel write. The command array also removes all
        // application-side allocation from the submission loop.
        RendererScope scope(impl_->renderer);
        for (const auto& command : commands) {
            bool good = scope.Begin(command.target->texture.load());
            if (command.source) {
                auto* texture = command.source->texture.load();
                good = SDL_SetTextureBlendMode(texture, command.blend) == 0 && good;
                good = SDL_SetTextureColorMod(texture, command.colorMod, command.colorMod, command.colorMod) == 0 && good;
                good = SDL_SetTextureAlphaMod(texture, command.alphaMod) == 0 && good;
            } else {
                good = SDL_SetRenderDrawBlendMode(impl_->renderer, command.blend) == 0 && good;
                good = SDL_SetRenderDrawColor(impl_->renderer, Uint8(command.color >> 16), Uint8(command.color >> 8),
                    Uint8(command.color), Uint8(command.color >> 24)) == 0 && good;
            }
            if (!good) {
                char reason[256]; SDL_strlcpy(reason, SDL_GetError(), sizeof(reason));
                if (!scope.Restore()) throw SubmittedGPUFailure();
                SDL_SetError("GPU scene: target/blend/modulation preflight failed: %s", reason);
                return false;
            }
        }
        if (!scope.Restore()) throw SubmittedGPUFailure();
        KRKRNS_STAGE("gpu-scene-submit");
        RendererScope submissionScope(impl_->renderer);
        KrkrNSPerfScope scenePerf(KrkrNSPerfOp::GpuGroupRender);
        SDL_Texture* bound = nullptr;
        for (const auto& command : commands) {
            auto* target = command.target->texture.load();
            if (bound != target) {
                KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasTargetSwitch);
                if (!submissionScope.Begin(target)) {
                    if (!submissionScope.Restore() || submitted) throw SubmittedGPUFailure();
                    return false;
                }
                bound = target;
            }
            bool good;
            if (command.source) {
                auto* texture = command.source->texture.load();
                good = SDL_SetTextureBlendMode(texture, command.blend) == 0 &&
                    SDL_SetTextureColorMod(texture, command.colorMod, command.colorMod, command.colorMod) == 0 &&
                    SDL_SetTextureAlphaMod(texture, command.alphaMod) == 0;
            } else good = SDL_SetRenderDrawBlendMode(impl_->renderer, command.blend) == 0 &&
                SDL_SetRenderDrawColor(impl_->renderer, Uint8(command.color >> 16), Uint8(command.color >> 8),
                    Uint8(command.color), Uint8(command.color >> 24)) == 0;
            if (!good) {
                if (!submissionScope.Restore() || submitted) throw SubmittedGPUFailure();
                return false;
            }
            submitted = true;
            if (command.output) {
                destination->cpuStale = true;
                destination->rgbaValid = destination->opaqueValid = destination->sceneOpaqueValid = false;
            }
            {
                KrkrNSPerfScope perf(command.groupBlit ? KrkrNSPerfOp::GpuGroupBlit : KrkrNSPerfOp::GpuCanvasDraw,
                    std::uint64_t(command.to.w) * command.to.h * 4);
                if (!command.source) good = SDL_RenderFillRect(impl_->renderer, &command.to) == 0;
                else if (command.source->directFlipped) {
                    SDL_Rect flipped{};
                    FlippedSourceRect(command.from, command.source->height, flipped); // preflighted above
                    good = SDL_RenderCopyEx(impl_->renderer, command.source->texture.load(),
                        &flipped, &command.to, 0.0, nullptr, SDL_FLIP_VERTICAL) == 0;
                } else good = SDL_RenderCopy(impl_->renderer, command.source->texture.load(),
                    &command.from, &command.to) == 0;
            }
            if (!good) { submissionScope.Restore(); throw SubmittedGPUFailure(); }
        }
        if (!submissionScope.Restore()) throw SubmittedGPUFailure();
        return true;
    } catch (const SubmittedGPUFailure&) { throw; }
      catch (...) { if (submitted) throw SubmittedGPUFailure(); return false; }
}

bool SDLBitmapCompositor::SyncCPU(const BitmapView& view)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (view.externalView) return false; // source-only; its bitmap owns synchronization
    if (!impl_) return true;
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto* entry = impl_->Find(view);
        if (!entry || !entry->cpuStale) return true;
        if (!impl_->Owner() || entry->view.row0 != view.row0 ||
            entry->view.width != view.width || entry->view.height != view.height) return false;
        impl_->EndTarget();
        return impl_->Sync(*entry);
    } catch (...) { return false; }
}

void SDLBitmapCompositor::CPUWritten(const BitmapView& view) noexcept
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (view.externalView) return;
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (auto* entry = impl_->Find(view)) {
        entry->view = view;
        entry->loaded = view.sourceHandle.state_;
        entry->view.sourceHandle = {};
        entry->cpuStale = false;
        entry->targetValid = entry->rgbaValid = entry->opaqueValid = entry->sceneOpaqueValid = false;
        entry->boundedWriteVersion = 0;
    }
}

void SDLBitmapCompositor::RecordCPUWriteBounds(const BitmapView& before, const BitmapView& after,
                                               const SDL_Rect& changed) noexcept
{
    if (before.storage != after.storage || before.serial != after.serial ||
        !after.version || after.version - 1 != before.version ||
        !SameCPULayout(before, after) || !ValidView(after) ||
        !CanUseCPUWriteBounds(before) || !CanUseCPUWriteBounds(after))
        return;
    if (changed.x < 0 || changed.y < 0 || changed.w < 0 || changed.h < 0 ||
        (changed.w == 0) != (changed.h == 0) ||
        std::int64_t(changed.x) + changed.w > after.width ||
        std::int64_t(changed.y) + changed.h > after.height)
        return;
    // A full upload is cheaper once almost the entire image needs packing.
    if (std::uint64_t(changed.w) * changed.h > (std::uint64_t(after.width) * after.height * 3) / 4)
        return;
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner()) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    auto* entry = impl_->Find(before);
    if (!entry || entry->opaqueTarget || !entry->loaded.expired() ||
        !SameCPULayout(entry->view, before) || !CanUseCPUWriteBounds(entry->view))
        return;
    if ((!entry->rgbaValid || entry->rgbaVersion != before.version) &&
        (!entry->opaqueValid || entry->opaqueVersion != before.version))
        return;
    entry->boundedWriteVersion = after.version;
    entry->cpuWriteBounds = changed;
}

void SDLBitmapCompositor::Forget(const void* storage, std::uint64_t serial) noexcept
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_) return;
    std::lock_guard<std::mutex> lock(impl_->mutex);
    if (impl_->Owner()) {
        auto found = impl_->entries.find(Key{storage, serial});
        if (found != impl_->entries.end() && found->second.target &&
            impl_->drawTarget == found->second.target->texture.load())
            try { impl_->EndTarget(); } catch (...) {}
    }
    impl_->entries.erase(Key{storage, serial});
}

ResidentFrame SDLBitmapCompositor::GetResidentFrame(const BitmapView& view)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || view.externalView) return {};
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->EndTarget();
        auto* entry = impl_->Find(view);
        if (!entry || !entry->opaqueTarget) return {};
        entry = impl_->Get(view);
        if (!entry || !impl_->Target(*entry, false)) return {};
        auto* texture = entry->target->texture.load();
        if (SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE) != 0 ||
            SDL_SetTextureColorMod(texture, 255, 255, 255) != 0 ||
            SDL_SetTextureAlphaMod(texture, 255) != 0) return {};
        return ResidentFrame(entry->target, true);
    } catch (const SubmittedGPUFailure&) { throw; }
      catch (...) { return {}; }
}

ResidentFrame SDLBitmapCompositor::GetResidentCanvas(const BitmapView& view)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || view.externalView) return {};
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        auto* entry = impl_->Find(view);
        if (!entry || !entry->opaqueTarget) return {};
        entry = impl_->Get(view);
        if (!entry || !impl_->Target(*entry, false)) return {};
        return ResidentFrame(entry->target, false);
    } catch (const SubmittedGPUFailure&) { throw; }
      catch (...) { return {}; }
}

bool SDLBitmapCompositor::ReadFrame(const ResidentFrame& frame, SDL_Surface* surface)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || !frame.state_ || !surface ||
        frame.state_->epoch != impl_->epoch || frame.Width() != surface->w ||
        frame.Height() != surface->h || surface->format->BytesPerPixel != 4 ||
        (surface->format->format != SDL_PIXELFORMAT_RGB888 &&
         surface->format->format != SDL_PIXELFORMAT_ARGB8888)) return false;
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        const bool locked = SDL_MUSTLOCK(surface);
        if (locked && SDL_LockSurface(surface) != 0) return false;
        struct Unlock { SDL_Surface* surface; bool locked;
            ~Unlock() { if (locked) SDL_UnlockSurface(surface); } } unlock{surface, locked};
        return impl_->Read(frame.state_, static_cast<std::uint8_t*>(surface->pixels),
            surface->pitch, surface->format->format);
    } catch (...) { return false; }
}

bool SDLBitmapCompositor::ReadGPUDirectTexture(unsigned glTexture, bool flipped,
                                               std::uint8_t* row0, std::ptrdiff_t pitch,
                                               int width, int height)
{
    std::lock_guard<std::recursive_mutex> lifetimeLock(mutex_);
    if (!impl_ || !impl_->Owner() || !glTexture || !row0 || width <= 0 || height <= 0)
        return false;
    try {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->EndTarget();
        SDL_RenderFlush(impl_->renderer);
        KrkrNSPerfScope perf(KrkrNSPerfOp::GpuCanvasReadback,
            std::uint64_t(width) * std::uint64_t(height) * 4u);
        GLTextureCopier reader;
        const bool ok = reader.ReadBGRA(glTexture, flipped, row0, pitch, width, height,
                                        impl_->scratch, ReadTile);
        reader.Release();
        static unsigned syncCalls = 0;
        ++syncCalls;
        if (syncCalls <= 8 || (syncCalls % 60) == 0 || !ok) {
            KRKRNS_LOG("[gpu] emote direct lazy cpu sync #%u tex=%u %dx%d ok=%d",
                       syncCalls, glTexture, width, height, ok ? 1 : 0);
        }
        return ok;
    } catch (...) { return false; }
}

SDLBitmapCompositor& GetBitmapCompositor()
{
    // Global bitmap caches can release storage during static destruction.
    // Keep this small facade/mutex alive; real GPU allocations are released
    // by the renderer owner's explicit ResetRenderer/DiscardRenderer calls.
    static SDLBitmapCompositor* const compositor = new SDLBitmapCompositor;
    return *compositor;
}
}
