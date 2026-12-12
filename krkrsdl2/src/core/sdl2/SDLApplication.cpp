#include "KrkrNSPaths.h"
/* SPDX-License-Identifier: MIT */
#include "KrkrNSPaths.h"
/* Copyright (c) Kirikiri SDL2 Developers */
#include "KrkrNSPaths.h"

#include "KrkrNSPaths.h"
#include "tjsCommHead.h"
#include "tjsDebug.h"
#include <thread>
#include <set>
#include "WindowImpl.h"
#include "LayerIntf.h"
#include "LayerBitmapImpl.h"
#include "DrawDevice.h"
#include "VirtualKey.h"
#include "Application.h"
#include "SystemImpl.h"
#include "TVPWindow.h"
#include "SysInitIntf.h"
#include "SysInitImpl.h"
#include "CharacterSet.h"
#include "WaveImpl.h"
#include "TimerThread.h"
#include "MsgIntf.h"
#include "DebugIntf.h"
#include "tjsArray.h"
#include "StorageIntf.h"
#include "XP3Archive.h"
#include "SevenZipArchive.h"
#include "SDLBitmapCompletion.h"
#include "PointerButtonDelay.h"
#ifdef __SWITCH__
#include "host/emote_lifecycle.h"
#include "SDLBitmapCompositor.h"
#include "SwitchGamepad.h"
#endif
#include "SDLBitmapBridge.h"
#include "SDLTextureUploadState.h"
#include "KrkrNSResourcePolicy.h"
#include "KrkrNSPerf.h"
#include "ScriptMgnIntf.h"
#include "SystemControl.h"
#include "PluginImpl.h"
#ifdef KRKRZ_ENABLE_CANVAS
#include "OpenGLScreenSDL2.h"
#endif
#ifdef _WIN32
#include <SDL_syswm.h>
#endif
#include <SDL.h>
#ifdef _WIN32
#include <shellapi.h>
#include <stdlib.h>
#endif

#ifndef _WIN32
#include <unistd.h>
#endif

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#include <emscripten/html5.h>
#endif

#ifdef __SWITCH__
#include <switch.h>
#include <sys/stat.h>
#include <dirent.h>
#include <algorithm>
#include <set>
#include <string>
#include <atomic>
#include <cstring>
#include <vector>
#include <memory>
#include <stdexcept>
#endif

#include "KrkrNSLog.h"
#include "KrkrNSProf.h"
#include "ThreadIntf.h"
#include "GLCompositeBridge.h"
#include "GraphicsLoaderIntf.h"
#ifdef __SWITCH__
#include "VideoOvlImpl.h" // overlay-mode movie present into the compose surface
#endif

#ifdef __SWITCH__
#include <fcntl.h>
#include <unistd.h>
#include <stdarg.h>
#include <cerrno>
#include <mutex>
#include "KrkrNSLogBatch.h"
// Set once the process starts tearing down.  The diagnostic heartbeat thread
// is detached and would otherwise keep calling write() after libnx has
// reclaimed its thread-local storage, faulting in armGetTls (observed as an
// "Invalid memory access at 0x0" right after the guest issued Exit).
std::atomic<bool> krkrsdl2_log_shutdown{false};
// Keep only the two newest krkrsdl2_debug_*.log files in the log folder (the
// current boot adds a third); every older boot log is deleted, so the log
// folder does not fill up with one file per launch.  The legacy fixed-name
// logs of earlier builds (written to the SD root) are removed as well.  Runs
// once, at the first log write of the process.
static void krkrsdl2_prune_old_logs(void)
{
	static const char * const logDir = KRKRNS_BASE_A "/log";
	static const char * const prefix = "krkrsdl2_debug_";
	static const size_t prefixLen = 15;
	DIR *d = opendir(logDir);
	if (!d) return;
	char newest1[64] = "", newest2[64] = "";
	struct dirent *ent;
	while ((ent = readdir(d)) != nullptr)
	{
		const char *n = ent->d_name;
		const size_t len = strlen(n);
		if (len < prefixLen + 5 || strncmp(n, prefix, prefixLen) != 0 ||
			strncmp(n + len - 4, ".log", 4) != 0)
			continue;
		if (strcmp(n, newest1) > 0)
		{
			snprintf(newest2, sizeof(newest2), "%s", newest1);
			snprintf(newest1, sizeof(newest1), "%s", n);
		}
		else if (strcmp(n, newest2) > 0)
		{
			snprintf(newest2, sizeof(newest2), "%s", n);
		}
	}
	closedir(d);
	// Second pass: unlink every timestamped log except the two newest.
	d = opendir(logDir);
	if (!d) return;
	while ((ent = readdir(d)) != nullptr)
	{
		const char *n = ent->d_name;
		const size_t len = strlen(n);
		const bool timestamped = len >= prefixLen + 5 &&
			strncmp(n, prefix, prefixLen) == 0 &&
			strncmp(n + len - 4, ".log", 4) == 0;
		if (!timestamped) continue;
		if (strcmp(n, newest1) == 0 || strcmp(n, newest2) == 0)
			continue;
		char path[128];
		snprintf(path, sizeof(path), "%s/%s", logDir, n);
		unlink(path);
	}
	closedir(d);
	// Legacy fixed-name logs of earlier builds, written to the SD root.
	unlink("sdmc:/krkrsdl2_debug.log");
	unlink("sdmc:/krkrsdl2_debug.log.prev");
}

static int krkrsdl2_log_fd = -1;
static std::mutex krkrsdl2_log_mutex;
static thread_local KrkrNSLogBatchBuffer<> krkrsdl2_log_buffer;
#ifdef KRKRNS_GAME_LOG_BATCH
// Ordinary engine messages share bounded storage so a worker may exit without
// leaving an unwritten TLS tail. The file mutex also orders urgent diagnostics.
static KrkrNSLogBatchBuffer<> krkrsdl2_game_log_buffer;
static unsigned krkrsdl2_game_log_poll_tick = 0;
#endif

// Caller holds the file lock through successful short writes.
static std::ptrdiff_t krkrsdl2_log_write_locked(const char* data, std::size_t size)
{
    if (krkrsdl2_log_fd < 0)
    {
        krkrsdl2_prune_old_logs();
        mkdir(KRKRNS_BASE_A "/log", 0777);
        char logname[128];
        std::snprintf(logname, sizeof(logname), KRKRNS_BASE_A "/log/krkrsdl2_debug_%lld.log",
            static_cast<long long>(time(nullptr)));
        krkrsdl2_log_fd = open(logname, O_WRONLY | O_CREAT | O_TRUNC);
    }
    if (krkrsdl2_log_fd < 0) return -1;
    std::size_t sent = 0;
    while (sent < size)
    {
        const auto count = write(krkrsdl2_log_fd, data + sent, size - sent);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return sent ? static_cast<std::ptrdiff_t>(sent) : count;
        sent += static_cast<std::size_t>(count);
    }
    return static_cast<std::ptrdiff_t>(sent);
}

static std::ptrdiff_t krkrsdl2_log_write(const char* data, std::size_t size)
{
    std::lock_guard<std::mutex> lock(krkrsdl2_log_mutex);
    if (krkrsdl2_log_shutdown) return -1;
#ifdef KRKRNS_GAME_LOG_BATCH
    if (!krkrsdl2_game_log_buffer.Flush(krkrsdl2_log_write_locked)) return -1;
#endif
    return krkrsdl2_log_write_locked(data, size);
}

void krkrsdl2_log_batch_begin() { krkrsdl2_log_buffer.Begin(); }
void krkrsdl2_log_batch_end() { krkrsdl2_log_buffer.End(krkrsdl2_log_write); }

/* Force the log out of the SD write cache.  A guest that dies right after the
   last line loses exactly the lines that matter (the emulator's virtual SD
   keeps them cached), so the lifecycle events worth diagnosing use this. */
void krkrsdl2_log_flush()
{
	std::lock_guard<std::mutex> lock(krkrsdl2_log_mutex);
	if (krkrsdl2_log_shutdown) return;
#ifdef KRKRNS_GAME_LOG_BATCH
	if (krkrsdl2_game_log_buffer.Flush(krkrsdl2_log_write_locked))
#endif
	krkrsdl2_log_buffer.Flush(krkrsdl2_log_write_locked);
	if (krkrsdl2_log_fd >= 0) fsync(krkrsdl2_log_fd);
}

static void krkrsdl2_log_shutdown_flush()
{
	std::lock_guard<std::mutex> lock(krkrsdl2_log_mutex);
	if (krkrsdl2_log_shutdown) return;
#ifdef KRKRNS_GAME_LOG_BATCH
	if (krkrsdl2_game_log_buffer.Flush(krkrsdl2_log_write_locked))
#endif
	krkrsdl2_log_buffer.Flush(krkrsdl2_log_write_locked);
	if (krkrsdl2_log_fd >= 0) fsync(krkrsdl2_log_fd);
	krkrsdl2_log_shutdown = true;
}

enum class KrkrNSLogDelivery { Immediate, Deferred, Game };

static void krkrsdl2_logv(const char *fmt, va_list ap, KrkrNSLogDelivery delivery)
{
	if (krkrsdl2_log_shutdown) return;
	char buf[4096];
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	if (n < 0) return;
	if (n >= (int)sizeof(buf)) n = sizeof(buf) - 1;
	buf[n++] = '\n';
#ifdef KRKRNS_GAME_LOG_BATCH
	if (delivery == KrkrNSLogDelivery::Game)
	{
		// Preserve this caller's report/sample ordering before its game line.
		if (!krkrsdl2_log_buffer.Flush(krkrsdl2_log_write)) return;
		std::lock_guard<std::mutex> lock(krkrsdl2_log_mutex);
		if (krkrsdl2_log_shutdown) return;
		krkrsdl2_game_log_buffer.Append(buf, n, krkrsdl2_log_write_locked);
		return;
	}
#endif
	if (delivery == KrkrNSLogDelivery::Deferred)
		krkrsdl2_log_buffer.Append(buf, n, krkrsdl2_log_write);
	else
		krkrsdl2_log_buffer.Immediate(buf, n, krkrsdl2_log_write);
}

void krkrsdl2_logf_impl(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	krkrsdl2_logv(fmt, ap, KrkrNSLogDelivery::Immediate);
	va_end(ap);
}

void krkrsdl2_logf_deferred_impl(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	krkrsdl2_logv(fmt, ap, KrkrNSLogDelivery::Deferred);
	va_end(ap);
}

bool krkrsdl2_cursor_trace_enabled()
{
	static const bool enabled = access(KRKRNS_BASE_A "/cursor-trace.txt", F_OK) == 0;
	return enabled;
}

#ifdef KRKRNS_GAME_LOG_BATCH
void krkrsdl2_logf_game_impl(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	krkrsdl2_logv(fmt, ap, KrkrNSLogDelivery::Game);
	va_end(ap);
}

void krkrsdl2_log_poll()
{
	const unsigned now = SDL_GetTicks();
	std::lock_guard<std::mutex> lock(krkrsdl2_log_mutex);
	if (krkrsdl2_log_shutdown || now - krkrsdl2_game_log_poll_tick < 1000) return;
	krkrsdl2_game_log_poll_tick = now;
	krkrsdl2_game_log_buffer.Flush(krkrsdl2_log_write_locked);
}
#endif

/* ---- Phase 0 per-frame profiler (see KrkrNSProf.h) ---- */
static uint64_t krkrsdl2_prof_freq()
{
	static uint64_t freq = 0;
	if (!freq) freq = SDL_GetPerformanceFrequency();
	return freq;
}

static struct {
	double seg[4];          // main-loop segments, ms
	double compose_ms;      // engine software raster (CompleteForWindow)
	double layer_prepare_ms, layer_raster_ms, layer_finish_ms;
	double surf_copy_ms;    // compose -> SDL surface memcpy
	double upload_ms;       // SDL_UpdateTexture
	double present_ms;      // RenderClear + RenderCopy + RenderPresent
	double emote_prog_ms;   // EmotePlayer::progress
	double emote_draw_ms;   // EmotePlayer::draw (render + readback + layer update)
	double emote_rb_ms;     // CopyRenderTargetToLayer inside draw
	double emote_lock_ms;   // GPU->CPU readback inside it
	double emote_cvt_ms;    // RGBA->BGRA convert + compare inside it
	double notify_ms;       // NotifyBitmapCompleted (per-layer presentation)
	unsigned long long emote_meshes;  // DrawMesh calls
	unsigned long long notify_calls;
	unsigned long long blend_hist[8]; // layer blend types, indexed by type & 7
	unsigned long long blt_n[2];      // [0]=layer dest, [1]=compose dest
	unsigned long long blt_px[2];
	double blt_ms[2];

	double bitmap_work_ms[3];
	unsigned long long bitmap_work_n[3], bitmap_work_px[3], bitmap_work_parallel[3];
	unsigned long long blt_method[64];
	unsigned long long blt_method_px[64];
	double blt_method_ms[64];
	unsigned long long copy_n, copy_px;
	double copy_ms;
	unsigned long long upload_bytes;
	unsigned long long layer_count;   // NotifyBitmapCompleted calls
	unsigned long long layer_px;      // sum of layer cliprect pixels
	unsigned loop_frames;   // Application::Run iterations
	unsigned update_frames; // frames with a graphic update (emit cadence)

	// KRKR-ns diagnosis (2026-09-15): who requests frames and what wakes the
	// pump.  req_* count needsGraphicUpdate sets by source; coal counts sets
	// that landed while the flag was already raised (requests faster than the
	// present loop).  gap = inter-present spacing; ev_src = SDL event classes
	// seen by the pump (index = event.type>>8 & 15), ev_wake = our wake-only
	// custom events.
	unsigned long long req_notify, req_invalidate, req_video, req_coalesced;
	unsigned long long ev_src[16];
	unsigned long long ev_wake;
	double pres_gap_ms, pres_gap_min_ms, pres_gap_max_ms;
	unsigned pres_gap_n;
	Uint64 last_pres_ticks;
	// Input-synthesis pushes and SDL_WaitEvent accounting.  SDL_WaitEvent(NULL)
	// removes one event from the queue and discards it, so events it eats are
	// invisible to ev_src; these counters close that blind spot (a push per
	// loop would keep the main loop from ever sleeping).
	unsigned long long gp_push_motion, gp_push_button, gp_push_key;
	unsigned long long wait_calls, wait_instant;
	double wait_ms;
	// Continuous-event delivery accounting (see KrkrNSProf.h).
	unsigned long long cont_deliveries, cont_calls, limit_ticks;
	unsigned long long win_upd_post, win_upd_deliver;
	unsigned long long emote_prog_calls, emote_draw_calls;
	unsigned long long tmr_fires, tmr_bucket[6];
} g_krkrns_prof;

void krkrsdl2_prof_seg(int which, double ms)
{
	if (which >= 0 && which < 4) g_krkrns_prof.seg[which] += ms;
}

void krkrsdl2_prof_accum_frame()
{
	g_krkrns_prof.loop_frames++;
}

void krkrsdl2_prof_wait_event(double ms)
{
	g_krkrns_prof.wait_calls++;
	g_krkrns_prof.wait_ms += ms;
	if (ms < 0.05) g_krkrns_prof.wait_instant++;
}

void krkrsdl2_prof_cont_delivery() { g_krkrns_prof.cont_deliveries++; }
void krkrsdl2_prof_cont_call() { g_krkrns_prof.cont_calls++; }
void krkrsdl2_prof_limit_tick() { g_krkrns_prof.limit_ticks++; }
void krkrsdl2_prof_win_update_post() { g_krkrns_prof.win_upd_post++; }
void krkrsdl2_prof_win_update_deliver() { g_krkrns_prof.win_upd_deliver++; }
void krkrsdl2_prof_emote_prog_call() { g_krkrns_prof.emote_prog_calls++; }
void krkrsdl2_prof_emote_draw_call() { g_krkrns_prof.emote_draw_calls++; }

void krkrsdl2_prof_timer_fire(unsigned interval_ms, unsigned pending)
{
	g_krkrns_prof.tmr_fires++;
	const int b = interval_ms < 20 ? 0 : interval_ms < 40 ? 1 : interval_ms < 80 ? 2
	              : interval_ms < 160 ? 3 : interval_ms < 320 ? 4 : 5;
	g_krkrns_prof.tmr_bucket[b]++;
	(void)pending;
}

static uint64_t g_compose_start = 0;
void krkrsdl2_prof_begin_compose()
{
	g_compose_start = SDL_GetPerformanceCounter();
}

void krkrsdl2_prof_end_compose()
{
	if (!g_compose_start) return;
	const uint64_t now = SDL_GetPerformanceCounter();
	g_krkrns_prof.compose_ms +=
		(double)(now - g_compose_start) * 1000.0 / (double)krkrsdl2_prof_freq();
	g_compose_start = 0;
}

void krkrsdl2_prof_accum_surface_copy(double ms)
{
	g_krkrns_prof.surf_copy_ms += ms;
}

void krkrsdl2_prof_layer_complete(double prepare_ms, double raster_ms, double finish_ms)
{
	g_krkrns_prof.layer_prepare_ms += prepare_ms;
	g_krkrns_prof.layer_raster_ms += raster_ms;
	g_krkrns_prof.layer_finish_ms += finish_ms;
}

void krkrsdl2_prof_accum_layer(unsigned w, unsigned h)
{
	g_krkrns_prof.layer_count++;
	g_krkrns_prof.layer_px += (unsigned long long)w * h;
}

// Completed engine content updates are independent of which hosted window
// owns the final swap. Resident GPU updates have zero display-upload bytes.
static tjs_uint64 krkrns_content_frame_counter_value = 0;
void krkrsdl2_prof_accum_upload(double ms, unsigned bytes)
{
	g_krkrns_prof.upload_ms += ms;
	g_krkrns_prof.upload_bytes += bytes;
	g_krkrns_prof.update_frames++;
	++krkrns_content_frame_counter_value;
}

// Display submissions include repeats of a resident canvas. Script progress
// protection separately observes completed content updates, so a static quad
// does not relax the eval-storm guard's existing limit.
static tjs_uint64 krkrns_frame_counter_value = 0;
void krkrsdl2_frame_tick() { krkrns_frame_counter_value++; }
tjs_uint64 krkrsdl2_frame_counter() { return krkrns_frame_counter_value; }
tjs_uint64 krkrsdl2_content_frame_counter() { return krkrns_content_frame_counter_value; }

// A game can do most of the work on button-down, before the existing
// release-to-present sample starts. Only arm after posting the button:
// a hover-only frame during pointer deferral must not finish the sample.
static struct {
	bool pending = false;
	bool deferred = false;
	bool released = false;
	Uint32 down = 0;
	Uint32 posted = 0;
	tjs_uint64 content = 0;
} krkrnsPress;

void krkrsdl2_prof_accum_present(double ms)
{
	g_krkrns_prof.present_ms += ms;
	krkrsdl2_frame_tick();
	krkrsdl2_perf_present();
	if (krkrnsPress.pending)
	{
		const Uint32 now = SDL_GetTicks();
		KRKRNS_LOG_DEFERRED("[perf-press] down-to-post=%ums post-to-present=%ums total=%ums deferred=%d released=%d content-update=%d",
			unsigned(krkrnsPress.posted - krkrnsPress.down), unsigned(now - krkrnsPress.posted),
			unsigned(now - krkrnsPress.down), int(krkrnsPress.deferred), int(krkrnsPress.released),
			int(krkrnsPress.content != krkrns_content_frame_counter_value));
		krkrnsPress.pending = false;
	}
}

void krkrsdl2_prof_emote_progress(double ms)
{
	g_krkrns_prof.emote_prog_ms += ms;
}

void krkrsdl2_prof_emote_draw(double ms)
{
	g_krkrns_prof.emote_draw_ms += ms;
}

void krkrsdl2_prof_emote_readback(double ms)
{
	g_krkrns_prof.emote_rb_ms += ms;
}

std::atomic<double> g_krkrns_emote_lock_last_ms{0.0};

void krkrsdl2_prof_emote_lock(double ms)
{
	g_krkrns_prof.emote_lock_ms += ms;
	g_krkrns_emote_lock_last_ms.store(ms, std::memory_order_relaxed);
}

double krkrsdl2_prof_emote_lock_last()
{
	return g_krkrns_emote_lock_last_ms.load(std::memory_order_relaxed);
}

// Readbacks happen on the render thread only, so a plain double is enough and
// avoids the floating-point std::atomic arithmetic that this libstdc++ lacks.
double g_krkrns_emote_pixel_read_ms = 0.0;

void krkrsdl2_prof_emote_pixel_read(double ms)
{
	g_krkrns_emote_pixel_read_ms += ms;
}

double krkrsdl2_prof_emote_pixel_read_take()
{
	const double total = g_krkrns_emote_pixel_read_ms;
	g_krkrns_emote_pixel_read_ms = 0.0;
	return total;
}

double krkrsdl2_prof_emote_pixel_read_peek()
{
	return g_krkrns_emote_pixel_read_ms;
}

void krkrsdl2_prof_emote_convert(double ms)
{
	g_krkrns_prof.emote_cvt_ms += ms;
}

void krkrsdl2_prof_emote_mesh()
{
	g_krkrns_prof.emote_meshes++;
}

void krkrsdl2_prof_notify(double ms, int blend_type)
{
	g_krkrns_prof.notify_ms += ms;
	g_krkrns_prof.notify_calls++;
	g_krkrns_prof.blend_hist[blend_type & 7]++;
}

void krkrsdl2_prof_blt(int compose_dest, int method, double ms, unsigned px)
{
	const int d = compose_dest ? 1 : 0;
	g_krkrns_prof.blt_n[d]++;
	g_krkrns_prof.blt_px[d] += px;
	g_krkrns_prof.blt_ms[d] += ms;
	if (method >= 0 && method < 64) {
		g_krkrns_prof.blt_method[method]++;
		g_krkrns_prof.blt_method_px[method] += px;
		g_krkrns_prof.blt_method_ms[method] += ms;
	}
	else if (method == -1) {
		g_krkrns_prof.copy_n++;
		g_krkrns_prof.copy_px += px;
		g_krkrns_prof.copy_ms += ms;
	}
}

void krkrsdl2_prof_bitmap_work(int operation, double ms, unsigned px, bool parallel)
{
	if (operation < 0 || operation >= 3) return;
	g_krkrns_prof.bitmap_work_ms[operation] += ms;
	g_krkrns_prof.bitmap_work_n[operation]++;
	g_krkrns_prof.bitmap_work_px[operation] += px;
	g_krkrns_prof.bitmap_work_parallel[operation] += parallel ? 1 : 0;
}

/* window_ms is the wall time covering the whole reporting window (all
 * update-frames since the previous emit), not a single frame — the caller
 * measures it from a timestamp it resets only when it emits. Dividing by the
 * frame count here is what makes total/fps real averages; the earlier code
 * fed a single-frame delta and printed it as "ms/f". */
void krkrsdl2_prof_emit_and_reset(double window_ms)
{
	KrkrNSLogBatch logBatch;
	const unsigned n = g_krkrns_prof.update_frames ? g_krkrns_prof.update_frames : 1;
	const unsigned loop = g_krkrns_prof.loop_frames ? g_krkrns_prof.loop_frames : 1;
	static unsigned prevPoolB = 0, prevPoolBig = 0;
	const unsigned poolB = krkrsdl2_pool_begins();
	const unsigned poolBig = krkrsdl2_pool_bigbegins();
	const double per_frame_ms = window_ms / (double)n;
	KRKRNS_LOG_DEFERRED("[prof] window=%llu updates=%u loops=%u total=%.1fms/f fps=%.1f | seg ev=%.2f disp=%.2f tick=%.2f wait=%.2f | compose=%.2f surfcopy=%.2f upload=%.2f present=%.2f | upMB/f=%.1f layers=%.1f lpxM=%.2f poolB=%.0f bigB=%.0f",
		(unsigned long long)krkrsdl2_perf_window_seq(),
		g_krkrns_prof.update_frames, g_krkrns_prof.loop_frames, per_frame_ms,
		per_frame_ms > 0.0 ? 1000.0 / per_frame_ms : 0.0,
		g_krkrns_prof.seg[0] / loop, g_krkrns_prof.seg[1] / loop,
		g_krkrns_prof.seg[2] / loop, g_krkrns_prof.seg[3] / loop,
		g_krkrns_prof.compose_ms / n, g_krkrns_prof.surf_copy_ms / n,
		g_krkrns_prof.upload_ms / n, g_krkrns_prof.present_ms / n,
		(double)g_krkrns_prof.upload_bytes / (1024.0 * 1024.0 * (double)n),
		(double)g_krkrns_prof.layer_count / (double)n,
		(double)g_krkrns_prof.layer_px / (1024.0 * 1024.0 * (double)n),
		(double)(poolB - prevPoolB) / n, (double)(poolBig - prevPoolBig) / n);
	// Frame attribution for the "disp" segment: E-mote progress/draw (readback
	// included) and the per-layer presentation cost.  Blend histogram: how many
	// layers each blend type contributed, in type order 0,1,2,3 (copy/alpha/
	// additive/...) — the GPU-composite path only implements a subset, so this
	// says whether it can take a given title's whole frame.
	KRKRNS_LOG_DEFERRED("[prof] window=%llu frame: emote prog=%.2f draw=%.2f rb=%.2f lock=%.2f cvt=%.2f meshes=%.0f | notify=%.2f calls=%.1f | blendTypes c0=%.0f c1=%.0f c2=%.0f c3=%.0f c4=%.0f c5=%.0f c6=%.0f c7=%.0f",
		(unsigned long long)krkrsdl2_perf_window_seq(),
		g_krkrns_prof.emote_prog_ms / n, g_krkrns_prof.emote_draw_ms / n,
		g_krkrns_prof.emote_rb_ms / n, g_krkrns_prof.emote_lock_ms / n,
		g_krkrns_prof.emote_cvt_ms / n, (double)g_krkrns_prof.emote_meshes / (double)n,
		g_krkrns_prof.notify_ms / n, (double)g_krkrns_prof.notify_calls / (double)n,
		(double)g_krkrns_prof.blend_hist[0] / (double)n,
		(double)g_krkrns_prof.blend_hist[1] / (double)n,
		(double)g_krkrns_prof.blend_hist[2] / (double)n,
		(double)g_krkrns_prof.blend_hist[3] / (double)n,
		(double)g_krkrns_prof.blend_hist[4] / (double)n,
		(double)g_krkrns_prof.blend_hist[5] / (double)n,
		(double)g_krkrns_prof.blend_hist[6] / (double)n,
		(double)g_krkrns_prof.blend_hist[7] / (double)n);
	// Layer-tree blends: how much CPU time and how many megapixels go into
	// the compose buffer (what GPU compositing would take over) vs into other
	// layer bitmaps.  methods = blt method histogram (bmCopy/bmAlpha/bmAdd…).
	KRKRNS_LOG_DEFERRED("[prof] blt: n=%.1f/%.1f pxM=%.2f/%.2f ms=%.2f/%.2f (layer/compose) | methods m0=%.1f m1=%.1f m2=%.1f m3=%.1f m4=%.1f m5=%.1f m6=%.1f m7=%.1f",
		(double)g_krkrns_prof.blt_n[0] / n, (double)g_krkrns_prof.blt_n[1] / n,
		(double)g_krkrns_prof.blt_px[0] / n / 1048576.0,
		(double)g_krkrns_prof.blt_px[1] / n / 1048576.0,
		g_krkrns_prof.blt_ms[0] / n, g_krkrns_prof.blt_ms[1] / n,
		(double)g_krkrns_prof.blt_method[0] / (double)n,
		(double)g_krkrns_prof.blt_method[1] / (double)n,
		(double)g_krkrns_prof.blt_method[2] / (double)n,
		(double)g_krkrns_prof.blt_method[3] / (double)n,
		(double)g_krkrns_prof.blt_method[4] / (double)n,
		(double)g_krkrns_prof.blt_method[5] / (double)n,
		(double)g_krkrns_prof.blt_method[6] / (double)n,
		(double)g_krkrns_prof.blt_method[7] / (double)n);
	prevPoolB = poolB;
	if (g_krkrns_prof.copy_n)
		KRKRNS_LOG_DEFERRED("[prof-copy] n=%.2f pxM=%.3f ms=%.3f calls=%llu pixels=%llu inclusive_total_ms=%.3f updates=%u",
			(double)g_krkrns_prof.copy_n / n, (double)g_krkrns_prof.copy_px / n / 1048576.0,
			g_krkrns_prof.copy_ms / n, (unsigned long long)g_krkrns_prof.copy_n,
			(unsigned long long)g_krkrns_prof.copy_px, g_krkrns_prof.copy_ms, g_krkrns_prof.update_frames);
	for (unsigned method = 0; method < 64; ++method) {
		if (g_krkrns_prof.blt_method[method])
			KRKRNS_LOG_DEFERRED("[prof-blend] method=%u n=%.2f pxM=%.3f ms=%.3f calls=%llu pixels=%llu inclusive_total_ms=%.3f updates=%u",
				method, (double)g_krkrns_prof.blt_method[method] / n,
				(double)g_krkrns_prof.blt_method_px[method] / n / 1048576.0,
				g_krkrns_prof.blt_method_ms[method] / n, (unsigned long long)g_krkrns_prof.blt_method[method],
				(unsigned long long)g_krkrns_prof.blt_method_px[method], g_krkrns_prof.blt_method_ms[method],
				g_krkrns_prof.update_frames);
	}
	KRKRNS_LOG_DEFERRED("[prof] layer complete: prepare=%.2f raster=%.2f finish=%.2fms/f",
		g_krkrns_prof.layer_prepare_ms / n,
		g_krkrns_prof.layer_raster_ms / n,
		g_krkrns_prof.layer_finish_ms / n);
	KRKRNS_LOG_DEFERRED("[prof] bitmap: fill=%.2fms n=%.1f pxM=%.2f | crossfade=%.2fms n=%.1f par=%.1f | universal=%.2fms n=%.1f par=%.1f",
		g_krkrns_prof.bitmap_work_ms[0] / n,
		(double)g_krkrns_prof.bitmap_work_n[0] / n,
		(double)g_krkrns_prof.bitmap_work_px[0] / n / 1048576.0,
		g_krkrns_prof.bitmap_work_ms[1] / n,
		(double)g_krkrns_prof.bitmap_work_n[1] / n,
		(double)g_krkrns_prof.bitmap_work_parallel[1] / n,
		g_krkrns_prof.bitmap_work_ms[2] / n,
		(double)g_krkrns_prof.bitmap_work_n[2] / n,
		(double)g_krkrns_prof.bitmap_work_parallel[2] / n);
	prevPoolBig = poolBig;
	// Frame-request sources and pump wakeups for the same window (see the
	// struct comment).  "coal" >> 0 means the game asked for updates faster
	// than frames were presented; "gap" shows the real present cadence and
	// whether it is quantized (e.g. every 2nd vblank) or content-bound.
	KRKRNS_LOG_DEFERRED("[prof] src: req n=%llu i=%llu v=%llu coal=%llu | gap=%.1f[%.1f..%.1f]ms n=%u | sdl q=%llu w=%llu k=%llu m=%llu p=%llu t=%llu g=%llu | wake=%llu | pad m=%llu b=%llu k=%llu | wev n=%llu inst=%llu ms=%.1f",
		g_krkrns_prof.req_notify, g_krkrns_prof.req_invalidate,
		g_krkrns_prof.req_video, g_krkrns_prof.req_coalesced,
		g_krkrns_prof.pres_gap_n ? g_krkrns_prof.pres_gap_ms / (double)g_krkrns_prof.pres_gap_n : 0.0,
		g_krkrns_prof.pres_gap_min_ms, g_krkrns_prof.pres_gap_max_ms,
		g_krkrns_prof.pres_gap_n,
		g_krkrns_prof.ev_src[1], g_krkrns_prof.ev_src[2], g_krkrns_prof.ev_src[3],
		g_krkrns_prof.ev_src[4], g_krkrns_prof.ev_src[6], g_krkrns_prof.ev_src[7],
		g_krkrns_prof.ev_src[8], g_krkrns_prof.ev_wake,
		g_krkrns_prof.gp_push_motion, g_krkrns_prof.gp_push_button,
		g_krkrns_prof.gp_push_key,
		g_krkrns_prof.wait_calls, g_krkrns_prof.wait_instant,
		g_krkrns_prof.wait_ms);
	KRKRNS_LOG_DEFERRED("[prof] tjs: deliv=%llu calls=%llu lim=%llu | win post=%llu deliver=%llu | emote prog=%llu draw=%llu",
		g_krkrns_prof.cont_deliveries, g_krkrns_prof.cont_calls,
		g_krkrns_prof.limit_ticks,
		g_krkrns_prof.win_upd_post, g_krkrns_prof.win_upd_deliver,
		g_krkrns_prof.emote_prog_calls, g_krkrns_prof.emote_draw_calls);
	KRKRNS_LOG_DEFERRED("[prof] tmr: fires=%llu <20=%llu 20-40=%llu 40-80=%llu 80-160=%llu 160-320=%llu >320=%llu",
		g_krkrns_prof.tmr_fires,
		g_krkrns_prof.tmr_bucket[0], g_krkrns_prof.tmr_bucket[1],
		g_krkrns_prof.tmr_bucket[2], g_krkrns_prof.tmr_bucket[3],
		g_krkrns_prof.tmr_bucket[4], g_krkrns_prof.tmr_bucket[5]);
	g_krkrns_prof = ((decltype(g_krkrns_prof)){});
}
#endif

#ifdef __EMSCRIPTEN__
EM_JS_DEPS(main, "$FS,$IDBFS");
#endif

#if defined(__IPHONEOS__) || defined(__ANDROID__) || defined(__EMSCRIPTEN__) || defined(__vita__) || defined(__SWITCH__)
#define KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
#endif

#if defined(__linux__)
// By specification of SDL_RenderPresent, the backbuffer should be
// considered invalidated after each call. This is required for
// some renderers to be enabled.
#define KRKRSDL2_RENDERER_FULL_UPDATES
#endif

extern void TVPLoadMessage();

class TVPWindowWindow;
static TVPWindowWindow *_lastWindowWindow, *_currentWindowWindow;
namespace
{
// Only menu-owned presses survive a Window/engine replacement, until their
// physical releases arrive. These SDL values retain no script-engine objects.
std::set<SDL_Keycode> krkrns_menu_consumed_keys;
std::set<Uint8> krkrns_menu_consumed_pointer_buttons;
std::set<std::pair<SDL_JoystickID, Uint8>> krkrns_menu_consumed_controller_buttons;
std::set<std::pair<SDL_JoystickID, Uint8>> krkrns_menu_consumed_joystick_buttons;
std::set<std::pair<SDL_TouchID, SDL_FingerID>> krkrns_menu_consumed_fingers;
}
#ifndef __SWITCH__
static SDL_GameController **sdl_controllers = nullptr;
static int sdl_controller_num = 0;
#endif

#ifdef __SWITCH__
namespace gp = krkrns::gamepad;
enum class GamepadMode { Inactive, Launcher, Game, Menu };
enum class GamepadCursorMove { Direct, Seek, Center };
static struct SwitchGamepadSession
{
	gp::Reader reader;
	TVPWindowWindow *window = nullptr;
	GamepadMode mode = GamepadMode::Inactive;
	gp::Buttons buttons = 0, directions = 0, stickDirection = 0, arrowPresses = 0;
	gp::Repeat navigationRepeat, wheelRepeat;
	Uint32 tick = 0, cursorDeadline = 0;
	bool skipHeld = false, cursorVisible = false;
	bool cursorWaitForNeutral = false, cursorMoving = false;
	Uint32 mouseButtons = 0;
	Uint32 snapCheckDue = 0;
	SDL_Point cursor{-1, -1};
	SDL_Point cursorAim{};
	SDL_Point cursorCanvas{};
	SDL_Rect cursorBounds{};
	gp::Stick intendedCursor;
	gp::CursorSnap snap;
} switchPad;
static constexpr Uint32 SwitchPadMouseId = SDL_TOUCH_MOUSEID - 1;
static unsigned switchPadGeneration = 0;
static bool switchPadNeedsRebase = false;
static gp::Buttons keyboardArrows = 0, mirroredArrows = 0;

static void switch_gamepad_applet_event(AppletHookType type, void *)
{
	if (type == AppletHookType_OnFocusState || type == AppletHookType_OnResume ||
		type == AppletHookType_OnOperationMode)
		switchPadNeedsRebase = true;
}

struct GamepadDirection
{
	gp::Buttons button;
	SDL_Scancode scancode;
	SDL_Keycode key;
};
static constexpr GamepadDirection gamepadDirections[] = {
	{gp::Up, SDL_SCANCODE_UP, SDLK_UP}, {gp::Down, SDL_SCANCODE_DOWN, SDLK_DOWN},
	{gp::Left, SDL_SCANCODE_LEFT, SDLK_LEFT}, {gp::Right, SDL_SCANCODE_RIGHT, SDLK_RIGHT}
};

static bool consume_mirrored_pad_arrow(const SDL_Event &event)
{
	if (event.type != SDL_KEYDOWN && event.type != SDL_KEYUP) return false;
	for (const auto &direction : gamepadDirections)
	{
		const auto button = direction.button;
		if (event.key.keysym.scancode != direction.scancode) continue;
		if (event.type == SDL_KEYUP)
		{
			const bool mirrored = (mirroredArrows & button) != 0;
			mirroredArrows &= ~button;
			keyboardArrows &= ~button;
			return mirrored;
		}
		if (keyboardArrows & button) return false;
		if (mirroredArrows & button) return true;
		// An emulator can forward one host key to both the guest D-pad and
		// the guest USB keyboard. Keep independent and modified keys usable.
		if (!(event.key.keysym.mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT | KMOD_GUI)) &&
			((switchPad.buttons | switchPad.arrowPresses) & button))
		{
			mirroredArrows |= button;
			return true;
		}
		keyboardArrows |= button;
		break;
	}
	return false;
}
#endif

#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
static void process_events();
#else
static bool process_events();
#endif

// Defined near the launcher code below; declared here because process_events()
// has to know whether a terminate means "exit" or "rebuild the engine".
extern bool krkrsdl2_engine_reinit_wanted;
// Also defined below: frees any window form still holding the single native
// window, which the rebuild needs before creating the launcher's own.
void krkrsdl2_release_leftover_windows();
// Render-trace: when set, `trace-render.once` is not consumed, so a capture is
// taken for every game session instead of only the first.  Enabled by writing
// the marker file as "keep" instead of empty.
extern bool krkrsdl2_trace_keep_marker;

#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
static int sdl_event_watch(void *userdata, SDL_Event *in_event);
#endif

#ifndef __SWITCH__
static void refresh_controllers()
{
#if defined(__IPHONEOS__) || defined(__ANDROID__)
	// TODO: check why invalid pointers get set in SDL's controller subsystem which causes segfault
	{
		return;
	}
#endif
	if (!SDL_WasInit(SDL_INIT_GAMECONTROLLER))
	{
		SDL_Init(SDL_INIT_GAMECONTROLLER);
	}
	if (sdl_controller_num && sdl_controllers)
	{
		for (int i = 0; i < sdl_controller_num; i += 1)
		{
			if (sdl_controllers[i])
			{
				SDL_GameControllerClose(sdl_controllers[i]);
				sdl_controllers[i] = nullptr;
			}
		}
		sdl_controller_num = 0;
		SDL_free(sdl_controllers);
		sdl_controllers = nullptr;
	}
	sdl_controller_num = SDL_NumJoysticks();
	if (sdl_controller_num > 0)
	{
		sdl_controllers = (SDL_GameController**)SDL_calloc(sdl_controller_num, sizeof(SDL_GameController*));
		if (!sdl_controllers)
		{
			sdl_controller_num = 0;
			TVPAddLog(ttstr("Could not allocate memory to store SDL controller information"));
			return;
		}
		for (int i = 0; i < sdl_controller_num; i += 1)
		{
			if (SDL_IsGameController(i))
			{
				sdl_controllers[i] = SDL_GameControllerOpen(i);
				if (!sdl_controllers[i])
				{
					TVPAddLog(ttstr("Could not open controller: ") + ttstr(SDL_GetError()));
				}
			}
		}
	}
}

static SDL_GameControllerButton vk_key_to_sdl_gamecontrollerbutton(tjs_uint key)
{
	switch (key)
	{
		case VK_PAD1: return SDL_CONTROLLER_BUTTON_A;
		case VK_PAD2: return SDL_CONTROLLER_BUTTON_B;
		case VK_PAD3: return SDL_CONTROLLER_BUTTON_X;
		case VK_PAD4: return SDL_CONTROLLER_BUTTON_Y;
		case VK_PAD7: return SDL_CONTROLLER_BUTTON_BACK;
		case VK_PAD8: return SDL_CONTROLLER_BUTTON_START;
		case VK_PAD9: return SDL_CONTROLLER_BUTTON_LEFTSTICK;
		case VK_PAD10: return SDL_CONTROLLER_BUTTON_RIGHTSTICK;
		case VK_PAD5: return SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
		case VK_PAD6: return SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
		case VK_PADUP: return SDL_CONTROLLER_BUTTON_DPAD_UP;
		case VK_PADDOWN: return SDL_CONTROLLER_BUTTON_DPAD_DOWN;
		case VK_PADLEFT: return SDL_CONTROLLER_BUTTON_DPAD_LEFT;
		case VK_PADRIGHT: return SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
		default: return SDL_CONTROLLER_BUTTON_INVALID;
	}
}

static tjs_uint sdl_gamecontrollerbutton_to_vk_key(Uint8 key)
{
	switch (key)
	{
		case SDL_CONTROLLER_BUTTON_A: return VK_PAD1;
		case SDL_CONTROLLER_BUTTON_B: return VK_PAD2;
		case SDL_CONTROLLER_BUTTON_X: return VK_PAD3;
		case SDL_CONTROLLER_BUTTON_Y: return VK_PAD4;
		case SDL_CONTROLLER_BUTTON_BACK: return VK_PAD7;
		case SDL_CONTROLLER_BUTTON_START: return VK_PAD8;
		case SDL_CONTROLLER_BUTTON_LEFTSTICK: return VK_PAD9;
		case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return VK_PAD10;
		case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return VK_PAD5;
		case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return VK_PAD6;
		case SDL_CONTROLLER_BUTTON_DPAD_UP: return VK_PADUP;
		case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return VK_PADDOWN;
		case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return VK_PADLEFT;
		case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return VK_PADRIGHT;
		default: return 0;
	}
}

#endif

#ifdef MK_SHIFT
#undef MK_SHIFT
#endif
#ifdef MK_CONTROL
#undef MK_CONTROL
#endif
#ifdef MK_ALT
#undef MK_ALT
#endif
#define MK_SHIFT 4
#define MK_CONTROL 8
#define MK_ALT (0x20)

static SDL_Cursor *sdl_system_cursors[SDL_NUM_SYSTEM_CURSORS] = {0};

static SDL_Keycode vk_key_to_sdl_key(tjs_uint key)
{
	// This is generated using regex find replace
	switch (key)
	{
		case VK_BACK: return SDLK_BACKSPACE;
		case VK_TAB: return SDLK_TAB;
		case VK_CLEAR: return SDLK_CLEAR;
		case VK_RETURN: return SDLK_RETURN;
		case VK_PAUSE: return SDLK_PAUSE;
		case VK_CAPITAL: return SDLK_CAPSLOCK;
		case VK_ESCAPE: return SDLK_ESCAPE;
		case VK_SPACE: return SDLK_SPACE;
		case VK_PRIOR: return SDLK_PAGEUP;
		case VK_NEXT: return SDLK_PAGEDOWN;
		case VK_END: return SDLK_END;
		case VK_HOME: return SDLK_HOME;
		case VK_LEFT: return SDLK_LEFT;
		case VK_UP: return SDLK_UP;
		case VK_RIGHT: return SDLK_RIGHT;
		case VK_DOWN: return SDLK_DOWN;
		case VK_SELECT: return SDLK_SELECT;
		case VK_EXECUTE: return SDLK_EXECUTE;
		case VK_SNAPSHOT: return SDLK_PRINTSCREEN;
		case VK_INSERT: return SDLK_INSERT;
		case VK_DELETE: return SDLK_DELETE;
		case VK_HELP: return SDLK_HELP;
		case VK_0: return SDLK_0;
		case VK_1: return SDLK_1;
		case VK_2: return SDLK_2;
		case VK_3: return SDLK_3;
		case VK_4: return SDLK_4;
		case VK_5: return SDLK_5;
		case VK_6: return SDLK_6;
		case VK_7: return SDLK_7;
		case VK_8: return SDLK_8;
		case VK_9: return SDLK_9;
		case VK_A: return SDLK_a;
		case VK_B: return SDLK_b;
		case VK_C: return SDLK_c;
		case VK_D: return SDLK_d;
		case VK_E: return SDLK_e;
		case VK_F: return SDLK_f;
		case VK_G: return SDLK_g;
		case VK_H: return SDLK_h;
		case VK_I: return SDLK_i;
		case VK_J: return SDLK_j;
		case VK_K: return SDLK_k;
		case VK_L: return SDLK_l;
		case VK_M: return SDLK_m;
		case VK_N: return SDLK_n;
		case VK_O: return SDLK_o;
		case VK_P: return SDLK_p;
		case VK_Q: return SDLK_q;
		case VK_R: return SDLK_r;
		case VK_S: return SDLK_s;
		case VK_T: return SDLK_t;
		case VK_U: return SDLK_u;
		case VK_V: return SDLK_v;
		case VK_W: return SDLK_w;
		case VK_X: return SDLK_x;
		case VK_Y: return SDLK_y;
		case VK_Z: return SDLK_z;
		case VK_LWIN: return SDLK_LGUI;
		case VK_RWIN: return SDLK_RGUI;
		case VK_SLEEP: return SDLK_SLEEP;
		case VK_NUMPAD0: return SDLK_KP_0;
		case VK_NUMPAD1: return SDLK_KP_1;
		case VK_NUMPAD2: return SDLK_KP_2;
		case VK_NUMPAD3: return SDLK_KP_3;
		case VK_NUMPAD4: return SDLK_KP_4;
		case VK_NUMPAD5: return SDLK_KP_5;
		case VK_NUMPAD6: return SDLK_KP_6;
		case VK_NUMPAD7: return SDLK_KP_7;
		case VK_NUMPAD8: return SDLK_KP_8;
		case VK_NUMPAD9: return SDLK_KP_9;
		case VK_MULTIPLY: return SDLK_KP_MULTIPLY;
		case VK_ADD: return SDLK_KP_PLUS;
		case VK_SUBTRACT: return SDLK_KP_MINUS;
		case VK_DECIMAL: return SDLK_KP_PERIOD;
		case VK_DIVIDE: return SDLK_KP_DIVIDE;
		case VK_F1: return SDLK_F1;
		case VK_F2: return SDLK_F2;
		case VK_F3: return SDLK_F3;
		case VK_F4: return SDLK_F4;
		case VK_F5: return SDLK_F5;
		case VK_F6: return SDLK_F6;
		case VK_F7: return SDLK_F7;
		case VK_F8: return SDLK_F8;
		case VK_F9: return SDLK_F9;
		case VK_F10: return SDLK_F10;
		case VK_F11: return SDLK_F11;
		case VK_F12: return SDLK_F12;
		case VK_F13: return SDLK_F13;
		case VK_F14: return SDLK_F14;
		case VK_F15: return SDLK_F15;
		case VK_F16: return SDLK_F16;
		case VK_F17: return SDLK_F17;
		case VK_F18: return SDLK_F18;
		case VK_F19: return SDLK_F19;
		case VK_F20: return SDLK_F20;
		case VK_F21: return SDLK_F21;
		case VK_F22: return SDLK_F22;
		case VK_F23: return SDLK_F23;
		case VK_F24: return SDLK_F24;
		case VK_NUMLOCK: return SDLK_NUMLOCKCLEAR;
		case VK_SCROLL: return SDLK_SCROLLLOCK;
		case VK_LSHIFT: return SDLK_LSHIFT;
		case VK_RSHIFT: return SDLK_RSHIFT;
		case VK_LCONTROL: return SDLK_LCTRL;
		case VK_RCONTROL: return SDLK_RCTRL;
		case VK_LMENU: return SDLK_LALT;
		case VK_RMENU: return SDLK_RALT;
		case VK_BROWSER_BACK: return SDLK_AC_BACK;
		case VK_BROWSER_FORWARD: return SDLK_AC_FORWARD;
		case VK_BROWSER_REFRESH: return SDLK_AC_REFRESH;
		case VK_BROWSER_STOP: return SDLK_AC_STOP;
		case VK_BROWSER_SEARCH: return SDLK_AC_SEARCH;
		case VK_BROWSER_FAVORITES: return SDLK_AC_BOOKMARKS;
		case VK_BROWSER_HOME: return SDLK_AC_HOME;
		case VK_VOLUME_MUTE: return SDLK_MUTE;
		case VK_VOLUME_DOWN: return SDLK_VOLUMEDOWN;
		case VK_VOLUME_UP: return SDLK_VOLUMEUP;
		case VK_MEDIA_NEXT_TRACK: return SDLK_AUDIONEXT;
		case VK_MEDIA_PREV_TRACK: return SDLK_AUDIOPREV;
		case VK_MEDIA_STOP: return SDLK_AUDIOSTOP;
		case VK_MEDIA_PLAY_PAUSE: return SDLK_AUDIOPLAY;
		case VK_LAUNCH_MAIL: return SDLK_MAIL;
		case VK_LAUNCH_MEDIA_SELECT: return SDLK_MEDIASELECT;
		default: return 0;
	}
}

static tjs_uint sdl_key_to_vk_key(SDL_Keycode key)
{
	// This is generated using regex find replace
	switch (key)
	{
		case SDLK_BACKSPACE: return VK_BACK;
		case SDLK_TAB: return VK_TAB;
		case SDLK_CLEAR: return VK_CLEAR;
		case SDLK_RETURN: return VK_RETURN;
		case SDLK_PAUSE: return VK_PAUSE;
		case SDLK_CAPSLOCK: return VK_CAPITAL;
		case SDLK_ESCAPE: return VK_ESCAPE;
		case SDLK_SPACE: return VK_SPACE;
		case SDLK_PAGEUP: return VK_PRIOR;
		case SDLK_PAGEDOWN: return VK_NEXT;
		case SDLK_END: return VK_END;
		case SDLK_HOME: return VK_HOME;
		case SDLK_LEFT: return VK_LEFT;
		case SDLK_UP: return VK_UP;
		case SDLK_RIGHT: return VK_RIGHT;
		case SDLK_DOWN: return VK_DOWN;
		case SDLK_SELECT: return VK_SELECT;
		case SDLK_EXECUTE: return VK_EXECUTE;
		case SDLK_PRINTSCREEN: return VK_SNAPSHOT;
		case SDLK_INSERT: return VK_INSERT;
		case SDLK_DELETE: return VK_DELETE;
		case SDLK_HELP: return VK_HELP;
		case SDLK_0: return VK_0;
		case SDLK_1: return VK_1;
		case SDLK_2: return VK_2;
		case SDLK_3: return VK_3;
		case SDLK_4: return VK_4;
		case SDLK_5: return VK_5;
		case SDLK_6: return VK_6;
		case SDLK_7: return VK_7;
		case SDLK_8: return VK_8;
		case SDLK_9: return VK_9;
		case SDLK_a: return VK_A;
		case SDLK_b: return VK_B;
		case SDLK_c: return VK_C;
		case SDLK_d: return VK_D;
		case SDLK_e: return VK_E;
		case SDLK_f: return VK_F;
		case SDLK_g: return VK_G;
		case SDLK_h: return VK_H;
		case SDLK_i: return VK_I;
		case SDLK_j: return VK_J;
		case SDLK_k: return VK_K;
		case SDLK_l: return VK_L;
		case SDLK_m: return VK_M;
		case SDLK_n: return VK_N;
		case SDLK_o: return VK_O;
		case SDLK_p: return VK_P;
		case SDLK_q: return VK_Q;
		case SDLK_r: return VK_R;
		case SDLK_s: return VK_S;
		case SDLK_t: return VK_T;
		case SDLK_u: return VK_U;
		case SDLK_v: return VK_V;
		case SDLK_w: return VK_W;
		case SDLK_x: return VK_X;
		case SDLK_y: return VK_Y;
		case SDLK_z: return VK_Z;
		case SDLK_LGUI: return VK_LWIN;
		case SDLK_RGUI: return VK_RWIN;
		case SDLK_SLEEP: return VK_SLEEP;
		case SDLK_KP_0: return VK_NUMPAD0;
		case SDLK_KP_1: return VK_NUMPAD1;
		case SDLK_KP_2: return VK_NUMPAD2;
		case SDLK_KP_3: return VK_NUMPAD3;
		case SDLK_KP_4: return VK_NUMPAD4;
		case SDLK_KP_5: return VK_NUMPAD5;
		case SDLK_KP_6: return VK_NUMPAD6;
		case SDLK_KP_7: return VK_NUMPAD7;
		case SDLK_KP_8: return VK_NUMPAD8;
		case SDLK_KP_9: return VK_NUMPAD9;
		case SDLK_KP_MULTIPLY: return VK_MULTIPLY;
		case SDLK_KP_PLUS: return VK_ADD;
		case SDLK_KP_MINUS: return VK_SUBTRACT;
		case SDLK_KP_PERIOD: return VK_DECIMAL;
		case SDLK_KP_DIVIDE: return VK_DIVIDE;
		case SDLK_F1: return VK_F1;
		case SDLK_F2: return VK_F2;
		case SDLK_F3: return VK_F3;
		case SDLK_F4: return VK_F4;
		case SDLK_F5: return VK_F5;
		case SDLK_F6: return VK_F6;
		case SDLK_F7: return VK_F7;
		case SDLK_F8: return VK_F8;
		case SDLK_F9: return VK_F9;
		case SDLK_F10: return VK_F10;
		case SDLK_F11: return VK_F11;
		case SDLK_F12: return VK_F12;
		case SDLK_F13: return VK_F13;
		case SDLK_F14: return VK_F14;
		case SDLK_F15: return VK_F15;
		case SDLK_F16: return VK_F16;
		case SDLK_F17: return VK_F17;
		case SDLK_F18: return VK_F18;
		case SDLK_F19: return VK_F19;
		case SDLK_F20: return VK_F20;
		case SDLK_F21: return VK_F21;
		case SDLK_F22: return VK_F22;
		case SDLK_F23: return VK_F23;
		case SDLK_F24: return VK_F24;
		case SDLK_NUMLOCKCLEAR: return VK_NUMLOCK;
		case SDLK_SCROLLLOCK: return VK_SCROLL;
		case SDLK_LSHIFT: return VK_LSHIFT;
		case SDLK_RSHIFT: return VK_RSHIFT;
		case SDLK_LCTRL: return VK_LCONTROL;
		case SDLK_RCTRL: return VK_RCONTROL;
		case SDLK_MENU: return VK_LMENU;
		case SDLK_LALT: return VK_LMENU;
		case SDLK_RALT: return VK_RMENU;
		case SDLK_AC_BACK: return VK_BROWSER_BACK;
		case SDLK_AC_FORWARD: return VK_BROWSER_FORWARD;
		case SDLK_AC_REFRESH: return VK_BROWSER_REFRESH;
		case SDLK_AC_STOP: return VK_BROWSER_STOP;
		case SDLK_AC_SEARCH: return VK_BROWSER_SEARCH;
		case SDLK_AC_BOOKMARKS: return VK_BROWSER_FAVORITES;
		case SDLK_AC_HOME: return VK_BROWSER_HOME;
		case SDLK_MUTE: return VK_VOLUME_MUTE;
		case SDLK_VOLUMEDOWN: return VK_VOLUME_DOWN;
		case SDLK_VOLUMEUP: return VK_VOLUME_UP;
		case SDLK_AUDIONEXT: return VK_MEDIA_NEXT_TRACK;
		case SDLK_AUDIOPREV: return VK_MEDIA_PREV_TRACK;
		case SDLK_AUDIOSTOP: return VK_MEDIA_STOP;
		case SDLK_AUDIOPLAY: return VK_MEDIA_PLAY_PAUSE;
		case SDLK_MAIL: return VK_LAUNCH_MAIL;
		case SDLK_MEDIASELECT: return VK_LAUNCH_MEDIA_SELECT;
		default: return 0;
	}
}

static int GetShiftState()
{
	int s = 0;
	s |= TVPGetAsyncKeyState(VK_MENU) ? MK_ALT : 0;
	s |= TVPGetAsyncKeyState(VK_LMENU) ? MK_ALT : 0;
	s |= TVPGetAsyncKeyState(VK_RMENU) ? MK_ALT : 0;
	s |= TVPGetAsyncKeyState(VK_SHIFT) ? MK_SHIFT : 0;
	s |= TVPGetAsyncKeyState(VK_LSHIFT) ? MK_SHIFT : 0;
	s |= TVPGetAsyncKeyState(VK_RCONTROL) ? MK_SHIFT : 0;
	s |= TVPGetAsyncKeyState(VK_CONTROL) ? MK_CONTROL : 0;
	s |= TVPGetAsyncKeyState(VK_LCONTROL) ? MK_CONTROL : 0;
	s |= TVPGetAsyncKeyState(VK_RCONTROL) ? MK_CONTROL : 0;
	return s;
}
static int GetMouseButtonState()
{
	int s = 0;
	s |= TVPGetAsyncKeyState(VK_LBUTTON) ? ssLeft : 0;
	s |= TVPGetAsyncKeyState(VK_RBUTTON) ? ssRight : 0;
	s |= TVPGetAsyncKeyState(VK_MBUTTON) ? ssMiddle : 0;
	s |= TVPGetAsyncKeyState(VK_XBUTTON1) ? ssX1 : 0;
	s |= TVPGetAsyncKeyState(VK_XBUTTON2) ? ssX2 : 0;
	return s;
}

#ifdef _WIN32
struct tTVPMessageReceiverRecord
{
	tTVPWindowMessageReceiver Proc;
	const void *UserData;
	bool Deliver(tTVPWindowMessage *Message)
	{
		return Proc(const_cast<void*>(UserData), Message);
	}
};
#endif

// KRKR-ns: every live TVPWindowWindow, so the game-mount path can release the
// native half of the launcher's window.  Switch SDL has a single native
// display: a second SDL_Window's renderer is never scanned out, so while the
// (hidden) launcher window owns the display a game window presents into the
// void and the screen stays black.
static std::vector<TVPWindowWindow *> krkrsdl2_live_windows;

// Presentation policy shared by the texture upload and the present path: a
// canvas taller than the window's fit-width height AND at least as wide as the
// window is presented as its TOP visibleH rows (KAGEX square-screen stages,
// e.g. LimeLight 1920x1440 on a 1920x1080 screen, mask the excess band
// themselves).  Anything else is presented whole, letterboxed.  Both call
// sites read this one predicate so an upload optimization cannot skip rows the
// present path actually samples.
/* How many rows of the paint box the screen shows.
 *
 * The reference model (Kirikiroid2's MainScene): the form's content size is
 * what the game declared through setSize/setInnerSize -- the VISIBLE SCREEN in
 * the game's own pixel space -- while the draw sprite carries the whole paint
 * box.  The declared area is what gets scaled into the view, so everything
 * below the declared height is clipped.  A KAGEX square-screen stage declares
 * scWidth x scHeight (1280x720) but its paint box is exWidth x exHeight
 * (1280x960, the extension meant for 4:3 displays); the earlier geometry
 * heuristic ("canvas wider than the window?") could not tell that apart from a
 * classic 4:3 title whose canvas IS the whole screen, and stretched the
 * 1280x960 canvas into a 16:9 window.
 *
 * Returns false (show the whole canvas, SDL letterboxes it) when the game
 * declared nothing or declared the full canvas; otherwise *visibleH is the
 * number of rows to present, in paint-box pixels. */
static bool krkrsdl2_present_crops(int texW, int texH, int declW, int declH,
                                   int winW, int winH, int *visibleH)
{
	if (visibleH) *visibleH = texH;
	if (texW <= 0 || texH <= 0) return false;
	if (declW > 0 && declH > 0 && declH < texH)
	{
		int visH = (int)(((int64_t)texW * declH) / declW);
		if (visH > texH) visH = texH;
		if (visH < 1) visH = 1;
		if (visibleH) *visibleH = visH;
		return visH < texH;
	}
	if (winW <= 0 || winH <= 0) return false;
	// No declaration to go by: keep the old square-canvas heuristic, which at
	// least covers the 1920x1440-in-1920x1080 case this port was verified on.
	int visH = (int)(((int64_t)winH * texW) / winW);
	if (visH > texH) visH = texH;
	if (visH < 1) visH = 1;
	if (visibleH) *visibleH = visH;
	return texH > visH && texW >= winW;
}

class TVPWindowWindow : public TTVPWindowForm
{
protected:
	SDL_Window *window;

	TVPWindowWindow *_prevWindow;
	TVPWindowWindow *_nextWindow;
	SDL_Texture *texture;
	SDL_Renderer *renderer;
	SDL_Surface *surface;
#ifdef KRKRZ_ENABLE_CANVAS
	SDL_GLContext context;
#endif
	tTJSNI_Window *TJSNativeInstance;
	bool hasDrawn = false;
	bool isVisible = true;
	bool visibilityHasInitialized = false;
	bool needsGraphicUpdate = false;
	bool isBeingDeleted = false;
	bool cursorTemporaryHidden = false;
	char *imeCompositionStr;
	size_t imeCompositionCursor;
	size_t imeCompositionLen;
	size_t imeCompositionSelection;
	SDL_Rect attentionPointRect;
	iTJSDispatch2 *fileDropArray;
	tjs_int fileDropArrayCount;
	TVPSDLBitmapCompletion *bitmapCompletion;
#ifdef __SWITCH__
	/* KRKR-ns patch: set by the trace marker, captured at the next present */
	bool traceCapturePending = false;
	bool gpuResidentPresentLogged = false;
	bool cachedFrameReady = false;
	bool needsCursorPresentation = false;
	/* Shadow of the last uploaded surface content. The engine's update_rect
	   under-reports scene switches, so the upload damage is derived from
	   actual pixel differences instead of that rect. */
	std::vector<uint32_t> uploadShadow;
	int uploadShadowW = 0;
	int uploadShadowH = 0;
	TVPSDLTextureUploadState textureUploadState;
#ifdef __SWITCH__
	bool displayTextureTarget = false;
	SDL_Texture* CreateDisplayTexture(int width, int height);
#endif
#endif
#ifdef KRKRZ_ENABLE_CANVAS
	tTVPOpenGLScreen *openGlScreen;
#endif
	int lastMouseX;
	int lastMouseY;
	/* The client size the game itself declared (Window.setSize / setInnerSize
	   from script).  The reference player keeps the form's content size for
	   this and clips the paint box to it: Kirikiroid2's PrimaryLayerArea has
	   the declared size while its draw sprite carries the WHOLE paint box, so
	   the rows below the declared height are cut off and the declared area is
	   scaled into the view.  A KAGEX square-screen stage declares
	   scWidth x scHeight (e.g. 1280x720) while its paint box is
	   exWidth x exHeight (1280x960, the extension used by 4:3 displays), and
	   that is what makes the difference between "show the visible band" and
	   "letterbox the whole canvas" -- geometry alone cannot tell them apart. */
	tjs_int declaredClientW;
	tjs_int declaredClientH;
	/* Pointer buttons that arrived together with a cursor jump wait for the
	   game's own per-frame logic to see the new position (see the button case in
	   window_receive_event_input).  frameStartMouse* is the cursor as the last
	   frame left it, i.e. what that logic has already looked at. */
	std::vector<SDL_Event> deferredPointerButtons;
	krkrns::PointerButtonDelay pointerDelay;
	int frameStartMouseX;
	int frameStartMouseY;
	bool redispatchingPointer;
	bool menuInputOwnedThisPoll = false;
#ifdef __SWITCH__
	bool dialogueCursorCenterPending = false;
#endif

#ifdef KRKRSDL2_ENABLE_ZOOM
	tTVPRect FullScreenDestRect;
	tTVPRect LastSentDrawDeviceDestRect;

	//-- layer position / size
	tjs_int LayerLeft = 0;
	tjs_int LayerTop = 0;
	tjs_int LayerWidth = 32;
	tjs_int LayerHeight = 32;
	tjs_int ZoomDenom = 1; // Zooming factor denominator (setting)
	tjs_int ZoomNumer = 1; // Zooming factor numerator (setting)
	tjs_int ActualZoomDenom = 1; // Zooming factor denominator (actual)
	tjs_int ActualZoomNumer = 1; // Zooming factor numerator (actual)
	tjs_int InnerWidth = 32;
	tjs_int InnerHeight = 32;
#endif
#ifdef _WIN32
	tObjectList<tTVPMessageReceiverRecord> WindowMessageReceivers;
#endif

public:
	TVPWindowWindow(tTJSNI_Window *w);
	virtual ~TVPWindowWindow();
	SDL_Renderer *GetSDLRenderer() const { return renderer; }
	/* Called from tTJSNI_Window */
	virtual void SetPaintBoxSize(tjs_int w, tjs_int h) override;
	void TranslateWindowToDrawArea(int &x, int &y);
	void TranslateDrawAreaToWindow(int &x, int &y);
	void NoteDeclaredClientSize(tjs_int w, tjs_int h);
#ifdef __SWITCH__
	/* KRKR-ns diagnostic: dump the engine layer tree to the log.  Comparing the
	   tree of a working session with one where art is missing says whether the
	   content layer exists at all, and with what size -- which a per-frame pixel
	   diff cannot tell apart from "present but empty". */
	void krkrsdl2_dump_layer_tree();
	void RequestDialogueCursorCenter() { dialogueCursorCenterPending = true; }
	void switch_process_gamepad_input();
	void switch_cancel_gamepad_input(gp::Buttons buttons);
	void switch_gamepad_key(SDL_Scancode key);
	void switch_launcher_pad_key(tjs_uint key);
	void switch_gamepad_wheel(int direction);
	void switch_gamepad_pointer(bool down, Uint8 button);
	bool switch_move_gamepad_cursor(gp::Stick velocity, float seconds, GamepadCursorMove move);
	bool switch_update_gamepad_snap(const SDL_Rect &bounds, gp::Stick velocity);
	SDL_Point switch_gamepad_cursor_aim(SDL_Point position) const;
	void switch_hide_gamepad_cursor();
	void switch_draw_gamepad_cursor();
	/* KRKR-ns patch: mark the whole compose surface as damaged so the next
	   frame re-uploads every pixel. Any (re)created SDL_TEXTUREACCESS_STREAMING
	   texture starts as undefined/black content, and the engine only reports
	   incremental damage, so a lost upload would otherwise never be retried. */
	void InvalidateFullSurface(bool recreateTexture = false);
#endif
	/* Called from tTJSNI_Window */
	virtual bool GetFormEnabled() override;
	/* Called from tTJSNI_Window */
	virtual void SetDefaultMouseCursor() override;
	/* Called from tTJSNI_Window */
	virtual void SetMouseCursor(tjs_int handle) override;
	/* Called from tTJSNI_Window */
	virtual void SetMouseCursorState(tTVPMouseCursorState mcs) override;
	/* Called from tTJSNI_Window */
	virtual tTVPMouseCursorState GetMouseCursorState() const override;
	void RestoreMouseCursor();
	/* Called from tTJSNI_Window */
	virtual void HideMouseCursor() override;
	/* Called from tTJSNI_Window */
	virtual void GetCursorPos(tjs_int &x, tjs_int &y) override;
	/* Called from tTJSNI_Window */
	virtual void SetCursorPos(tjs_int x, tjs_int y) override;
	/* Called from tTJSNI_Window */
	virtual void SetAttentionPoint(tjs_int left, tjs_int top, const struct tTVPFont * font) override;
	/* Called from tTJSNI_Window */
	virtual void BringToFront() override;
	/* Called from tTJSNI_Window */
	virtual void ShowWindowAsModal() override;
	/* Called from tTJSNI_Window */
	virtual bool GetVisible() override;
	/* Called from member SetVisibleFromScript */
	virtual void SetVisible(bool visible) override;
	/* Called from tTJSNI_Window */
	virtual void SetFullScreenMode(bool fullscreen) override;
	/* Called from tTJSNI_Window */
	virtual bool GetFullScreenMode() override;
	/* Called from tTJSNI_Window */
	virtual void SetBorderStyle(tTVPBorderStyle bs) override;
	/* Called from tTJSNI_Window */
	virtual tTVPBorderStyle GetBorderStyle() const override;
	/* Called from tTJSNI_Window */
	virtual tjs_string GetCaption() override;
	virtual void GetCaption(tjs_string & v) const override;
	/* Called from tTJSNI_Window */
	virtual void SetCaption(const tjs_string & v) override;
	/* Called from tTJSNI_Window */
	virtual void SetWidth(tjs_int w) override;
	/* Called from tTJSNI_Window */
	virtual void SetHeight(tjs_int h) override;
	/* Called from tTJSNI_Window */
	virtual void SetSize(tjs_int w, tjs_int h) override;
	virtual void GetSize(tjs_int &w, tjs_int &h) override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetWidth() const override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetHeight() const override;
	/* Called from tTJSNI_Window */
	virtual void SetMinWidth(tjs_int w) override;
	/* Called from tTJSNI_Window */
	virtual void SetMaxWidth(tjs_int w) override;
	/* Called from tTJSNI_Window */
	virtual void SetMinHeight(tjs_int h) override;
	/* Called from tTJSNI_Window */
	virtual void SetMaxHeight(tjs_int h) override;
	/* Called from tTJSNI_Window */
	virtual void SetMinSize(tjs_int w, tjs_int h) override;
	/* Called from tTJSNI_Window */
	virtual void SetMaxSize(tjs_int w, tjs_int h) override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetMinWidth() override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetMaxWidth() override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetMinHeight() override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetMaxHeight() override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetLeft() override;
	/* Called from tTJSNI_Window */
	virtual void SetLeft(tjs_int l) override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetTop() override;
	/* Called from tTJSNI_Window */
	virtual void SetTop(tjs_int t) override;
	/* Called from tTJSNI_Window */
	virtual void SetPosition(tjs_int l, tjs_int t) override;
	virtual TVPSDLBitmapCompletion *GetTVPSDLBitmapCompletion() override;
	bool EnsureCPUSurfaceCurrent() {
		return !bitmapCompletion || bitmapCompletion->SyncSurface();
	}
	SDL_Texture* PresentationTexture() const {
		SDL_Texture* resident = bitmapCompletion ? bitmapCompletion->ResidentTexture() : nullptr;
		if (!resident) return texture;
		SDL_SetTextureBlendMode(resident, SDL_BLENDMODE_NONE);
		SDL_SetTextureColorMod(resident, 255, 255, 255);
		SDL_SetTextureAlphaMod(resident, 255);
		return resident;
	}
#ifdef KRKRZ_ENABLE_CANVAS
	virtual void SetOpenGLScreen(tTVPOpenGLScreen *s) override;
	virtual void SetSwapInterval(int interval) override;
	virtual void GetDrawableSize(tjs_int &w, tjs_int &h) override;
	virtual void Swap() override;
#endif
	virtual void Show() override;
	/* Called from tTJSNI_Window */
	virtual void TickBeat() override;
	/* Called from tTJSNI_Window */
	virtual void InvalidateClose() override;
	/* Called from tTJSNI_Window */
	virtual bool GetWindowActive() override;
	bool Closing = false;
	bool ProgramClosing = false;
	bool CanCloseWork = false;
	bool in_mode_ = false; // is modal
	int modal_result_ = 0;
#ifdef __SWITCH__
	/* KRKR-ns: the Switch video driver allows exactly one SDL window, but KAG
	   titles open real secondary windows for their modal dialogs (KAG3's
	   system/CustomDialogWindow.tjs does "class YesNoDialogWindow extends
	   Window" and then showModal()).  A window that cannot get its own SDL
	   window hosts itself inside the primary one instead: it borrows the
	   host's SDL_Window and renderer, keeps its own surface/texture, presents
	   as an overlay at its own placement, and receives input translated into
	   its coordinates while it is modal.  Null for an ordinary window. */
	TVPWindowWindow *hostWindow = nullptr;
	/* Placement inside the host's logical (paint box) space.  SetPosition
	   records the game's wish; without one the window is centered. */
	bool hostHasPosition = false;
	int hostPosX = 0, hostPosY = 0;
	/* Destination rectangle of this window's texture in the host's logical
	   space, recomputed by every present and reused to translate input. */
	SDL_Rect hostDst = {0, 0, 0, 0};
	static TVPWindowWindow *find_host_for_secondary_window(TVPWindowWindow *self);
	/* The hosted child that currently owns input (modal), or null. */
	TVPWindowWindow *hosted_modal_child();
	TVPWindowWindow *PresentationOwner();
	void RequestHostPresentation(bool cursorOnly = false);
	void DrawHostedLayer(TVPWindowWindow *child, int logicalWidth, int logicalHeight);
	void DrawHostedPresentation();
	bool PresentCompletedFrame(bool gpuPresented, bool presentationOwner);
#endif
	enum CloseAction
	{
		caNone,
		caHide,
		caFree,
		caMinimize
	};
	void OnClose(CloseAction& action);
	bool OnCloseQuery();
	/* Called from tTJSNI_Window */
	virtual void Close() override;
	/* Called from tTJSNI_Window */
	virtual void OnCloseQueryCalled(bool b) override;
	/* Called from tTJSNI_Window */
	virtual void SetImeMode(tTVPImeMode mode) override;
	/* Called from tTJSNI_Window */
	virtual void ResetImeMode() override;
	/* Called from tTJSNI_Window */
	virtual void UpdateWindow(tTVPUpdateType type) override;
	/* Called from tTJSNI_Window */
	virtual void InternalKeyDown(tjs_uint16 key, tjs_uint32 shift) override;
	/* Called from tTJSNI_Window */
	virtual void OnKeyUp(tjs_uint16 vk, int shift) override;
	/* Called from tTJSNI_Window */
	virtual void OnKeyPress(tjs_uint16 vk, int repeat, bool prevkeystate, bool convertkey) override;
	void UpdateActualZoom(void);
	void SetDrawDeviceDestRect(void);
	// KRKR-ns (Switch): destroy this window's SDL texture/surface/renderer/
	// window and null them, leaving the TJS-side object alive.  See
	// krkrsdl2_live_windows above for why the game mount needs this.
	void ReleaseNativeForSwitch(void);
	/* Called from tTJSNI_Window */
	virtual void SetZoom(tjs_int numer, tjs_int denom, bool set_logical = true) override;
	/* Called from tTJSNI_Window */
	virtual void SetZoomNumer(tjs_int n) override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetZoomNumer() const override;
	/* Called from tTJSNI_Window */
	virtual void SetZoomDenom(tjs_int d) override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetZoomDenom() const override;
	/* Called from tTJSNI_Window */
	virtual void SetInnerWidth(tjs_int v) override;
	/* Called from tTJSNI_Window */
	virtual void SetInnerHeight(tjs_int v) override;
	/* Called from tTJSNI_Window */
	virtual void SetInnerSize(tjs_int w, tjs_int h) override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetInnerWidth() override;
	/* Called from tTJSNI_Window */
	virtual tjs_int GetInnerHeight() override;
#ifdef _WIN32
	virtual void RegisterWindowMessageReceiver(tTVPWMRRegMode mode, void *proc, const void *userdata) override;
	bool InternalDeliverMessageToReceiver(tTVPWindowMessage &msg);
	virtual HWND GetHandle() const override;
#endif
	bool should_try_parent_window(SDL_Event event);
	void window_receive_event(SDL_Event event);
	/* Note the cursor position the game's per-frame logic has seen, and release
	   the pointer buttons that were held back for it (both called once a frame
	   from sdl_process_events). */
	void note_frame_cursor() { this->frameStartMouseX = this->lastMouseX; this->frameStartMouseY = this->lastMouseY; }
	void flush_deferred_pointer_buttons();
	void begin_menu_input_poll() {
		this->menuInputOwnedThisPoll = false;
	}
	bool consume_menu_input(const SDL_Event &event);
	void discard_menu_pointer_buttons(const std::vector<SDL_Event> &events, size_t first = 0);
	bool window_receive_event_input(SDL_Event event);
};

SDL_Renderer *TVPGetPrimarySDLRenderer(void)
{
	TVPWindowWindow *window = _currentWindowWindow ? _currentWindowWindow : _lastWindowWindow;
	return window ? window->GetSDLRenderer() : nullptr;
}

#ifdef __SWITCH__
SDL_Texture* TVPWindowWindow::CreateDisplayTexture(int width, int height)
{
	static const bool useStaging = access(KRKRNS_BASE_A "/fullframe-upload.txt", F_OK) != 0 &&
		access(KRKRNS_BASE_A "/diffrows-upload.txt", F_OK) != 0;
	displayTextureTarget = false;
	if (useStaging && !hostWindow && krkrsdl2_force_software_composition() &&
		krkrsdl2_emote_gpu_allowed() && krkrns::GetBitmapCompositor().Renderer() == renderer)
	{
		if (auto* target = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB888,
			SDL_TEXTUREACCESS_TARGET, width, height))
		{
			displayTextureTarget = true;
			KRKRNS_LOG("[win] display staging enabled %dx%d", width, height);
			return target;
		}
	}
	return SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING, width, height);
}
#endif

TVPWindowWindow::TVPWindowWindow(tTJSNI_Window *w)
{
	this->window = nullptr;
	this->ResetImeMode();
	this->fileDropArray = nullptr;
	this->fileDropArrayCount = 0;
	this->lastMouseX = 0;
	this->lastMouseY = 0;
	this->declaredClientW = 0;
	this->declaredClientH = 0;
	this->frameStartMouseX = 0;
	this->frameStartMouseY = 0;
	this->redispatchingPointer = false;
	this->_nextWindow = nullptr;
	this->_prevWindow = _lastWindowWindow;
	_lastWindowWindow = this;
	if (this->_prevWindow)
	{
		this->_prevWindow->_nextWindow = this;
	}
	if (!_currentWindowWindow)
	{
		_currentWindowWindow = this;
	}
	this->TJSNativeInstance = w;

	KRKRNS_LOG("[ns] TVPWindowWindow: before SDL_Init(VIDEO)");
	if (!SDL_WasInit(SDL_INIT_VIDEO))
	{
		if (SDL_Init(SDL_INIT_VIDEO) < 0)
		{
			TVPThrowExceptionMessage(TJS_W("Cannot initialize SDL video subsystem: %1"), ttstr(SDL_GetError()));
		}
		KRKRNS_LOG("[ns] SDL_Init(VIDEO) ok, SDL_GetError=[%s]", SDL_GetError() ? SDL_GetError() : "");
#ifdef __SWITCH__
		padConfigureInput(8, HidNpadStyleSet_NpadStandard);
		hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);
#else
		refresh_controllers();
#endif
	}

	int new_window_x = SDL_WINDOWPOS_UNDEFINED;
	int new_window_y = SDL_WINDOWPOS_UNDEFINED;
	int new_window_w = 640;
	int new_window_h = 480;
#ifdef __SWITCH__
	// KRKR-ns patch: the switch SDL driver reports 1080p even in handheld,
	// which breaks the display path. Use the real screen resolution.
	if (appletGetOperationMode() == AppletOperationMode_Console)
	{
		new_window_w = 1920;
		new_window_h = 1080;
	}
	else
	{
		new_window_w = 1280;
		new_window_h = 720;
	}
	KRKRNS_LOG("[win] operation mode -> %dx%d", new_window_w, new_window_h);
#endif
	Uint32 window_flags = 0;

#ifdef SDL_HINT_RENDER_SCALE_QUALITY
	SDL_SetHintWithPriority(SDL_HINT_RENDER_SCALE_QUALITY, "2", SDL_HINT_DEFAULT);
#endif

#ifdef KRKRZ_ENABLE_CANVAS
	if (!TVPIsEnableDrawDevice())
	{
#ifdef SDL_HINT_OPENGL_ES_DRIVER
		SDL_SetHint(SDL_HINT_OPENGL_ES_DRIVER, "1");
#endif
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
		SDL_GL_SetAttribute(SDL_GL_RED_SIZE, 8);
		SDL_GL_SetAttribute(SDL_GL_GREEN_SIZE, 8);
		SDL_GL_SetAttribute(SDL_GL_BLUE_SIZE, 8);
		SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
		window_flags |= SDL_WINDOW_OPENGL;
	}
#endif

#ifdef SDL_HINT_TOUCH_MOUSE_EVENTS
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "1");
#endif
#ifdef SDL_HINT_MOUSE_TOUCH_EVENTS
	SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
#endif

#ifdef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	window_flags |= SDL_WINDOW_RESIZABLE;
	window_flags |= SDL_WINDOW_ALLOW_HIGHDPI;
#ifndef __EMSCRIPTEN__
	window_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
#endif
#ifdef __SWITCH__
	// KRKR-ns patch (onsyuri-proven combo): FULLSCREEN_DESKTOP plus the
	// EXPLICIT display-matched size (1280x720 handheld / 1920x1080 docked),
	// like ONScripter-jh-Switch. With size 0x0 the switch driver picks the
	// 1080p mode even in handheld and nothing is visible.
#else
	new_window_w = 0;
	new_window_h = 0;
#endif
#endif

#ifdef _WIN32
	window_flags |= SDL_WINDOW_HIDDEN;
#endif

	KRKRNS_LOG("[ns] before SDL_CreateWindow (w=%d h=%d)", new_window_w, new_window_h);
	this->window = SDL_CreateWindow("krkrsdl2", new_window_x, new_window_y, new_window_w, new_window_h, window_flags);
	if (!this->window)
	{
		KRKRNS_LOG("[ns] SDL_CreateWindow FAILED: [%s]", SDL_GetError() ? SDL_GetError() : "");
#ifdef __SWITCH__
		// Host this window inside the primary one instead of refusing.  KAG's
		// modal dialogs are real Window objects; letting the constructor throw
		// makes the game skip the action the dialog was asking about.
		if (TVPWindowWindow *host = find_host_for_secondary_window(this))
		{
			this->hostWindow = host;
			this->window = host->window; // borrowed: never destroyed here
			KRKRNS_LOG("[win] secondary window %p hosted in the primary SDL window %p",
				(void *)this, (void *)this->window);
		}
		else
#endif
		{
			TVPThrowExceptionMessage(TJS_W("Cannot create SDL window: %1"), ttstr(SDL_GetError()));
		}
	}
	KRKRNS_LOG("[ns] SDL_CreateWindow ok, video driver=[%s]", SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
#if defined(__EMSCRIPTEN__) && defined(KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE)
	EmscriptenFullscreenStrategy strategy;
	SDL_memset(&strategy, 0, sizeof(strategy));
	strategy.scaleMode = EMSCRIPTEN_FULLSCREEN_CANVAS_SCALE_STDDEF;
	strategy.filteringMode = EMSCRIPTEN_FULLSCREEN_FILTERING_DEFAULT;
	emscripten_enter_soft_fullscreen("#canvas", &strategy);
#endif
#ifdef KRKRZ_ENABLE_CANVAS
	this->context = nullptr;
	if (!TVPIsEnableDrawDevice())
	{
		this->context = SDL_GL_CreateContext(this->window);
		if (!this->context)
		{
			TVPThrowExceptionMessage(TJS_W("Cannot create SDL context: %1"), ttstr(SDL_GetError()));
		}
		SDL_GL_MakeCurrent(this->window, this->context);
	}
#endif
	this->renderer = nullptr;
	this->bitmapCompletion = nullptr;
#ifdef KRKRZ_ENABLE_CANVAS
	this->openGlScreen = nullptr;
#endif
	this->surface = nullptr;
#ifdef __SWITCH__
	if (this->hostWindow)
	{
		// A hosted secondary window has no SDL window of its own, and one SDL
		// window can only carry one presenting renderer, so draw with the
		// host's.  Its own surface/texture stay private: its layer tree
		// composits independently and only the present step shares the screen.
		this->renderer = this->hostWindow->renderer;
		KRKRNS_LOG("[win] secondary window %p uses host renderer %p", (void *)this, (void *)this->renderer);
	}
#endif
#ifdef KRKRZ_ENABLE_CANVAS
	if (TVPIsEnableDrawDevice())
#endif
	if (!this->hostWindow)
	{
#if !defined(__EMSCRIPTEN__) || (defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__))
		KRKRNS_LOG("[ns] before SDL_CreateRenderer(ACCELERATED|VSYNC)");
		this->renderer = SDL_CreateRenderer(this->window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
		if (!this->renderer)
		{
			KRKRNS_LOG("[ns] SDL_CreateRenderer failed: [%s] -> fallback to window surface", SDL_GetError() ? SDL_GetError() : "");
			TVPAddLog(ttstr("Cannot create SDL renderer: ") + ttstr(SDL_GetError()));
		}
else
			{
				SDL_RendererInfo renderer_info;
				SDL_zero(renderer_info);
				if (SDL_GetRendererInfo(this->renderer, &renderer_info) == 0)
				{
					KRKRNS_LOG("[ns] SDL renderer=%s flags=0x%x max=%dx%d",
						renderer_info.name ? renderer_info.name : "?",
						static_cast<unsigned>(renderer_info.flags),
						renderer_info.max_texture_width, renderer_info.max_texture_height);
				}
#ifdef __SWITCH__
				// Phase 0 baseline: one-time environment facts so every log
				// run is self-describing (CPU count, vsync, refresh rate).
				// SDL_GetCPUCount() is 1 on Horizon (its sysconf fallback), so
				// report the process core mask instead: the console has four
				// A57 cores, but HOS keeps core 3 and grants an application
				// cores 0..2 (mask 0x7). Draw partitions and workers are sized
				// from that mask, not from the hardware core count.
				SDL_DisplayMode dm;
				SDL_zero(dm);
				SDL_GetCurrentDisplayMode(0, &dm);
				u64 coreMask = 0;
				svcGetInfo(&coreMask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0);
				KRKRNS_LOG("[ns] env: granted-cores=%d mask=%llx drawT=%d vsync=%d refresh=%d pos=%dx%d",
					TVPGetProcessorNum(), (unsigned long long)coreMask,
					TVPGetThreadNum(),
					(renderer_info.flags & SDL_RENDERER_PRESENTVSYNC) != 0,
					dm.refresh_rate, new_window_w, new_window_h);
#endif
			}
#endif
	}

#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
		// move the event watch to after the SDL_RendererEventWatch to ensure transformed values are received
		SDL_DelEventWatch(sdl_event_watch, nullptr);
		SDL_AddEventWatch(sdl_event_watch, nullptr);
#endif

		// Only the renderer creation above is host-specific.  Everything from
		// here on runs for a hosted window as well: it needs its own bitmap
		// completion, texture and surface exactly like a window with its own
		// SDL window (those are what its layer tree composits into).
		this->bitmapCompletion = new TVPSDLBitmapCompletion();
#ifdef __SWITCH__
		if (this->renderer && !this->hostWindow) {
			if (!TVPSDLBitmapCompletion::SyncAllSurfaces())
				TVPThrowExceptionMessage(TJS_W("Cannot preserve GPU window pixels"));
			if (!krkrns::GetBitmapCompositor().BindRenderer(this->renderer)) {
				TVPSDLBitmapCompletion::DiscardAllDerivedFrames();
				krkrns::GetBitmapCompositor().DiscardRenderer();
				KRKRNS_LOG("[gpu-layer] renderer unavailable: %s; CPU composition", SDL_GetError());
			} else KRKRNS_LOG("[gpu-layer] resident ordinary-layer compositor bound");
		}
#endif
		// A hosted window must not fall back to SDL_GetWindowSurface(): that is
		// the host's screen buffer, and drawing the dialog into it would write
		// over the game's frame instead of on top of it.
		if (!this->renderer && !this->hostWindow)
		{
			this->surface = SDL_GetWindowSurface(this->window);
			if (!this->surface)
			{
				TVPAddLog(ttstr("Cannot get surface from SDL window: ") + ttstr(SDL_GetError()));
			}
			this->bitmapCompletion->surface = this->surface;
		}
		if (!this->renderer && !this->surface)
		{
			TVPThrowExceptionMessage(TJS_W("Cannot get surface or renderer from SDL window"));
		}
		this->texture = nullptr;
#ifdef __SWITCH__
		// KRKR-ns patch: krkrz never calls SetPaintBoxSize in this
		// build/device combo, so the compose surface stays NULL and the
		// engine's redraws go nowhere. Pre-create BOTH the texture and the
		// surface at the window size (must come AFTER `texture = nullptr`).
		if (this->renderer)
		{
			// The Switch SDL driver can report the 1920x1080 display mode here
			// even when the application requested a 1280x720 handheld window.
			// Use the requested logical size for this fallback buffer; games
			// which call SetPaintBoxSize will replace it with their own size.
			int cw = new_window_w;
			int ch = new_window_h;
			if (cw <= 0 || ch <= 0) { cw = 1280; ch = 720; }
			this->texture = this->CreateDisplayTexture(cw, ch);
			KRKRNS_LOG("[win] pre-created texture %p %dx%d", (void*)this->texture, cw, ch);
			this->surface = SDL_CreateRGBSurface(0, cw, ch, 32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0);
			KRKRNS_LOG("[win] pre-created surface %p %dx%d", (void*)this->surface, cw, ch);
			this->bitmapCompletion->surface = this->surface;
			// render the 720p content scaled to the (1080p fullscreen) window
			// -- but a hosted secondary window shares the host's renderer, so
			// the logical size there stays the host's paint box (the overlay
			// is placed inside it).
			if (!this->hostWindow)
			{
				SDL_RenderSetLogicalSize(this->renderer, cw, ch);
				KRKRNS_LOG("[win] renderer logical size %dx%d", cw, ch);
			}
			this->InvalidateFullSurface();
		}
#endif
		if (this->renderer)
		{
			SDL_SetRenderDrawColor(this->renderer, 0x00, 0x00, 0x00, 0xFF);
		}
#ifdef _WIN32
	::SetWindowLongPtr(this->GetHandle(), GWLP_USERDATA, (LONG_PTR)this);
#endif
	Application->AddWindow(this);
	krkrsdl2_live_windows.push_back(this);
}

TVPWindowWindow::~TVPWindowWindow()
{
#ifdef __SWITCH__
	if (switchPad.window == this)
	{
		switchPad = {};
		++switchPadGeneration;
	}
	TVPWindowWindow *presentationHost = this->hostWindow;
#endif
	// KRKR-ns diagnostic: the in-process engine restart depends on this running.
	// The engine restart deletes the Application, which deletes its window list,
	// and only here are the native SDL objects released.  If this never logs, the
	// new engine keeps drawing into the previous engine's SDL window/renderer --
	// which shows up as UI that renders while the background stays black.
	KRKRNS_LOG("[win] ~TVPWindowWindow %p: sdlwindow=%p renderer=%p texture=%p",
		this, (void *)this->window, (void *)this->renderer, (void *)this->texture);
	if (_lastWindowWindow == this)
	{
		_lastWindowWindow = this->_prevWindow;
	}
	if (this->_nextWindow)
	{
		this->_nextWindow->_prevWindow = this->_prevWindow;
	}
	if (this->_prevWindow)
	{
		this->_prevWindow->_nextWindow = this->_nextWindow;
	}
	if (_currentWindowWindow == this)
	{
		_currentWindowWindow = _lastWindowWindow;
	}
	if (this->bitmapCompletion)
	{
		delete this->bitmapCompletion;
		this->bitmapCompletion = nullptr;
	}
#ifdef KRKRZ_ENABLE_CANVAS
	if (this->context)
	{
		SDL_GL_DeleteContext(this->context);
		this->context = nullptr;
	}
#endif
	// These allocations can fail independently on a low-memory applet.  Do
	// not leak whichever half succeeded when construction later unwinds.
	if (this->texture)
	{
		SDL_DestroyTexture(this->texture);
		this->texture = nullptr;
	}
	if (this->surface)
	{
		SDL_FreeSurface(this->surface);
		this->surface = nullptr;
	}
	if (this->renderer && !this->hostWindow)
	{
#ifdef __SWITCH__
		if (krkrns::GetBitmapCompositor().Renderer() == this->renderer) {
			if (!TVPSDLBitmapCompletion::SyncAllSurfaces() ||
				!krkrns::GetBitmapCompositor().ResetRenderer()) {
				TVPSDLBitmapCompletion::DiscardAllDerivedFrames();
				krkrns::GetBitmapCompositor().DiscardRenderer();
			}
		}
#endif
		SDL_DestroyRenderer(this->renderer);
		this->renderer = nullptr;
	}
	if (this->window && !this->hostWindow)
	{
		SDL_DestroyWindow(this->window);
		this->window = nullptr;
	}
	this->renderer = nullptr;
	this->window = nullptr;

#ifdef _WIN32
	tjs_int count = this->WindowMessageReceivers.GetCount();
	for (tjs_int i = 0; i < count; i += 1)
	{
		tTVPMessageReceiverRecord *item = this->WindowMessageReceivers[i];
		if (!item)
		{
			continue;
		}
		delete item;
		this->WindowMessageReceivers.Remove(i);
	}
#endif

	Application->RemoveWindow(this);
	krkrsdl2_live_windows.erase(
		std::remove(krkrsdl2_live_windows.begin(), krkrsdl2_live_windows.end(), this),
		krkrsdl2_live_windows.end());
#ifdef __SWITCH__
	if (presentationHost &&
		std::find(krkrsdl2_live_windows.begin(), krkrsdl2_live_windows.end(), presentationHost) != krkrsdl2_live_windows.end())
		presentationHost->RequestHostPresentation();
#endif
}

void TVPWindowWindow::SetPaintBoxSize(tjs_int w, tjs_int h)
{
	KRKRNS_LOG("[win] SetPaintBoxSize window=%p w=%d h=%d renderer=%d host=%p",
		(void *)this, w, h, (this->renderer != nullptr), (void *)this->hostWindow);
	if (this->hostWindow) krkrsdl2_log_flush();
#ifdef KRKRSDL2_ENABLE_ZOOM
	this->LayerWidth = w;
	this->LayerHeight = h;
#endif
	if (this->renderer)
	{
		if (this->bitmapCompletion) this->bitmapCompletion->UseCPUSurface();
		if (this->texture)
		{
			SDL_DestroyTexture(this->texture);
			this->texture = nullptr;
		}
#ifdef __SWITCH__
		this->texture = this->CreateDisplayTexture(w, h);
#else
		this->texture = SDL_CreateTexture(this->renderer, SDL_PIXELFORMAT_RGB888, SDL_TEXTUREACCESS_STREAMING, w, h);
#endif
		if (!this->texture)
		{
			TVPThrowExceptionMessage(TJS_W("Cannot create texture texture: %1"), ttstr(SDL_GetError()));
		}
		this->bitmapCompletion->surface = nullptr;
		if (this->surface)
		{
			SDL_FreeSurface(this->surface);
			this->surface = nullptr;
		}
		this->surface = SDL_CreateRGBSurface(0, w, h, 32, 0x00ff0000, 0x0000ff00, 0x000000ff, 0);
		if (!this->surface)
		{
			TVPThrowExceptionMessage(TJS_W("Cannot create surface: %1"), ttstr(SDL_GetError()));
		}
		this->bitmapCompletion->surface = this->surface;
#ifdef __SWITCH__
		this->InvalidateFullSurface();
		if (this->hostWindow)
		{
			KRKRNS_LOG("[win] hosted paint box ready window=%p %dx%d texture=%p surface=%p",
				(void *)this, (int)w, (int)h, (void *)this->texture, (void *)this->surface);
			krkrsdl2_log_flush();
		}
#endif
	}
#ifndef KRKRSDL2_ENABLE_ZOOM
	SDL_Rect cliprect;
	cliprect.x = 0;
	cliprect.y = 0;
	cliprect.w = w;
	cliprect.h = h;
#endif
	if (this->renderer)
	{
#ifdef KRKRSDL2_ENABLE_ZOOM
		this->UpdateActualZoom();
#else
		// A hosted secondary window shares the host's renderer, whose logical
		// size must stay the HOST's paint box: that is the space the overlay is
		// placed in and the space input coordinates arrive in.
		if (!this->hostWindow)
		{
			SDL_RenderSetLogicalSize(this->renderer, w, h);
		}
#endif
	}
	if (this->TJSNativeInstance)
	{
		tTVPRect r;
		r.left = 0;
		r.top = 0;
		r.right = w;
		r.bottom = h;
		this->TJSNativeInstance->NotifyWindowExposureToLayer(r);
		iTVPDrawDevice *dev = this->TJSNativeInstance->GetDrawDevice();
		if (dev)
		{
			dev->SetClipRectangle(r);
			dev->SetDestRectangle(r);
		}
		else
		{
			KRKRNS_LOG("[win] SetPaintBoxSize: window %p has no draw device", (void *)this);
			if (this->hostWindow) krkrsdl2_log_flush();
		}
	}
}

void TVPWindowWindow::ReleaseNativeForSwitch(void)
{
#ifdef __SWITCH__
	if (this->renderer && !this->hostWindow &&
		krkrns::GetBitmapCompositor().Renderer() == this->renderer) {
		if (!TVPSDLBitmapCompletion::SyncAllSurfaces() ||
			!krkrns::GetBitmapCompositor().ResetRenderer()) {
			TVPSDLBitmapCompletion::DiscardAllDerivedFrames();
			krkrns::GetBitmapCompositor().DiscardRenderer();
		}
	}
#endif
	// The TJS object outlives this: TickBeat/SetVisible/UpdateActualZoom all
	// null-check the pointers below, and the destructor does too.
	if (this->texture)
	{
		SDL_DestroyTexture(this->texture);
		this->texture = nullptr;
	}
	if (this->bitmapCompletion)
	{
		this->bitmapCompletion->surface = nullptr;
	}
	if (this->surface)
	{
		SDL_FreeSurface(this->surface);
		this->surface = nullptr;
	}
	if (this->renderer && !this->hostWindow)
	{
		SDL_DestroyRenderer(this->renderer);
		this->renderer = nullptr;
	}
	if (this->window && !this->hostWindow)
	{
		SDL_DestroyWindow(this->window);
		this->window = nullptr;
	}
	this->renderer = nullptr;
	this->window = nullptr;
	this->uploadShadow.clear();
	this->uploadShadowW = 0;
	this->uploadShadowH = 0;
	this->textureUploadState.Invalidate();
	KRKRNS_LOG("[win] released native resources of window=%p", (void*)this);
}

#ifndef _WIN32
static int MulDiv(int nNumber, int nNumerator, int nDenominator)
{
	return (int)(((int64_t)nNumber * (int64_t)nNumerator) / nDenominator);
}
#endif

#ifdef __SWITCH__
TVPWindowWindow *TVPWindowWindow::find_host_for_secondary_window(TVPWindowWindow *self)
{
	for (TVPWindowWindow *w : krkrsdl2_live_windows)
	{
		if (w == self) continue;
		if (w->hostWindow) continue;              // a hosted window cannot host
		if (w->window && w->renderer) return w;   // the real SDL window owner
	}
	return nullptr;
}

TVPWindowWindow *TVPWindowWindow::hosted_modal_child()
{
	const auto eligible = [this](TVPWindowWindow *w) {
		return w && w->hostWindow == this && w->in_mode_ &&
			w->isVisible && !w->isBeingDeleted && w->renderer == this->renderer;
	};
	// Nested showModal calls leave the outer dialog's in_mode_ set. The
	// current window, then the last-created live modal, owns the top layer.
	if (eligible(_currentWindowWindow)) return _currentWindowWindow;
	for (auto it = krkrsdl2_live_windows.rbegin(); it != krkrsdl2_live_windows.rend(); ++it)
	{
		if (eligible(*it)) return *it;
	}
	return nullptr;
}

TVPWindowWindow *TVPWindowWindow::PresentationOwner()
{
	TVPWindowWindow *host = this->hostWindow ? this->hostWindow : this;
	if (!host->window || !host->renderer || !host->isVisible || host->isBeingDeleted)
		return nullptr;
	const Uint32 flags = SDL_GetWindowFlags(host->window);
	if (!(flags & SDL_WINDOW_SHOWN) || (flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)))
		return nullptr;
	if (auto *modal = host->hosted_modal_child()) return modal;
	const auto eligible = [host](TVPWindowWindow *w) {
		return w && w->hostWindow == host && w->isVisible && !w->isBeingDeleted &&
			w->renderer == host->renderer;
	};
	if (eligible(_currentWindowWindow)) return _currentWindowWindow;
	for (auto it = krkrsdl2_live_windows.rbegin(); it != krkrsdl2_live_windows.rend(); ++it)
		if (eligible(*it)) return *it;
	return host;
}

void TVPWindowWindow::RequestHostPresentation(bool cursorOnly)
{
	TVPWindowWindow *host = this->hostWindow ? this->hostWindow : this;
	if (std::find(krkrsdl2_live_windows.begin(), krkrsdl2_live_windows.end(), host) == krkrsdl2_live_windows.end())
		return;
	if (auto *presenter = host->PresentationOwner())
	{
		if (cursorOnly) presenter->needsCursorPresentation = true;
		else presenter->needsGraphicUpdate = true;
	}
}

void TVPWindowWindow::DrawHostedLayer(TVPWindowWindow *child, int logicalWidth, int logicalHeight)
{
	if (!child || !child->isVisible || child->isBeingDeleted ||
		!child->cachedFrameReady || !child->surface || !child->texture ||
		child->renderer != this->renderer) return;
	const int width = child->surface->w, height = child->surface->h;
	if (width <= 0 || height <= 0) { child->hostDst = SDL_Rect{0, 0, 0, 0}; return; }
	SDL_Rect destination{(logicalWidth - width) / 2, (logicalHeight - height) / 2, width, height};
	if (destination.x + width > logicalWidth) destination.x = logicalWidth - width;
	if (destination.y + height > logicalHeight) destination.y = logicalHeight - height;
	if (destination.x < 0) destination.x = 0;
	if (destination.y < 0) destination.y = 0;
	child->hostDst = destination;
	SDL_RenderCopy(this->renderer, child->PresentationTexture(), nullptr, &destination);
}

void TVPWindowWindow::DrawHostedPresentation()
{
	int logicalWidth = 0, logicalHeight = 0;
	SDL_RenderGetLogicalSize(this->renderer, &logicalWidth, &logicalHeight);
	if (logicalWidth <= 0 || logicalHeight <= 0)
		SDL_GetWindowSize(this->window, &logicalWidth, &logicalHeight);
	SDL_RenderClear(this->renderer);
	if (this->hostWindow->cachedFrameReady && this->hostWindow->texture && this->hostWindow->surface)
		SDL_RenderCopy(this->renderer, this->hostWindow->PresentationTexture(), nullptr, nullptr);
	// All hosted windows share the physical host, including nested modals.
	// Keep outer dialogs below the current owner and perform one final swap.
	for (TVPWindowWindow *child : krkrsdl2_live_windows)
		if (child != this && child->hostWindow == this->hostWindow)
			DrawHostedLayer(child, logicalWidth, logicalHeight);
	DrawHostedLayer(this, logicalWidth, logicalHeight);
}

bool TVPWindowWindow::PresentCompletedFrame(bool gpuPresented, bool presentationOwner)
{
	if (!gpuPresented && (!presentationOwner || !cachedFrameReady || !texture)) return false;
	const Uint64 presentStart = SDL_GetPerformanceCounter();
	// Legacy direct-GL composition already swapped. SDL owns the swap in the
	// ordinary path, with exactly one owner for the whole hosted-window stack.
	if (!gpuPresented) {
		this->switch_draw_gamepad_cursor();
		KrkrNSPerfScope perfPresent(KrkrNSPerfOp::Present);
		SDL_RenderPresent(this->renderer);
	}
	const double frequency = static_cast<double>(SDL_GetPerformanceFrequency());
	if (g_krkrns_prof.last_pres_ticks) {
		const double gap = (presentStart - g_krkrns_prof.last_pres_ticks) * 1000.0 / frequency;
		g_krkrns_prof.pres_gap_ms += gap;
		if (!g_krkrns_prof.pres_gap_n || gap < g_krkrns_prof.pres_gap_min_ms)
			g_krkrns_prof.pres_gap_min_ms = gap;
		if (gap > g_krkrns_prof.pres_gap_max_ms) g_krkrns_prof.pres_gap_max_ms = gap;
		++g_krkrns_prof.pres_gap_n;
	}
	g_krkrns_prof.last_pres_ticks = presentStart;
	krkrsdl2_prof_accum_present((SDL_GetPerformanceCounter() - presentStart) * 1000.0 / frequency);
	return true;
}
#endif

void TVPWindowWindow::TranslateWindowToDrawArea(int &x, int &y)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
#ifdef KRKRZ_ENABLE_CANVAS
	if (this->context)
	{
		return;
	}
#endif
	x -= this->LastSentDrawDeviceDestRect.left;
	y -= this->LastSentDrawDeviceDestRect.top;
	x = MulDiv(x, this->GetInnerWidth(), this->LastSentDrawDeviceDestRect.get_width());
	y = MulDiv(y, this->GetInnerHeight(), this->LastSentDrawDeviceDestRect.get_height());
#endif
}

void TVPWindowWindow::TranslateDrawAreaToWindow(int &x, int &y)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
#ifdef KRKRZ_ENABLE_CANVAS
	if (this->context)
	{
		return;
	}
#endif
	x = MulDiv(x, this->LastSentDrawDeviceDestRect.get_width(), this->GetInnerWidth());
	y = MulDiv(y, this->LastSentDrawDeviceDestRect.get_height(), this->GetInnerHeight());
	x += this->LastSentDrawDeviceDestRect.left;
	y += this->LastSentDrawDeviceDestRect.top;
#endif
}

bool TVPWindowWindow::GetFormEnabled()
{
	return (!!this->window && !!(SDL_GetWindowFlags(this->window) & SDL_WINDOW_SHOWN));
}
void TVPWindowWindow::SetDefaultMouseCursor()
{
	if (!sdl_system_cursors[0])
	{
		for (int i = 0; i < SDL_NUM_SYSTEM_CURSORS; i += 1)
		{
			sdl_system_cursors[i] = SDL_CreateSystemCursor((SDL_SystemCursor)i);
		}
	}
	SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_ARROW]);
}
void TVPWindowWindow::SetMouseCursor(tjs_int handle)
{
	if (!sdl_system_cursors[0])
	{
		for (int i = 0; i < SDL_NUM_SYSTEM_CURSORS; i += 1)
		{
			sdl_system_cursors[i] = SDL_CreateSystemCursor((SDL_SystemCursor)i);
		}
	}
	switch (handle)
	{
		case -2: // crArrow
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_ARROW]);
			break;
		case -3: // crCross
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_CROSSHAIR]);
			break;
		case -4: // crIBeam
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_IBEAM]);
			break;
		case -5: // crSize
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_SIZEALL]);
			break;
		case -6: // crSizeNESW
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_SIZENESW]);
			break;
		case -7: // crSizeNS
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_SIZENS]);
			break;
		case -8: // crSizeNWSE
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_SIZENWSE]);
			break;
		case -9: // crSizeWE
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_SIZEWE]);
			break;
		case -11: // crHourGlass
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_WAIT]);
			break;
		case -18: // crNo
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_NO]);
			break;
		case -19: // crAppStart
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_WAITARROW]);
			break;
		case -21: // crHandPoint
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_HAND]);
			break;
		case -22: // crSizeAll
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_SIZEALL]);
			break;
		default:
			SDL_SetCursor(sdl_system_cursors[SDL_SYSTEM_CURSOR_ARROW]);
			break;
	}
}
void TVPWindowWindow::SetMouseCursorState(tTVPMouseCursorState mcs)
{
	this->cursorTemporaryHidden = (mcs == mcsTempHidden);
	SDL_ShowCursor((mcs == mcsVisible) ? SDL_ENABLE : SDL_DISABLE);
}
tTVPMouseCursorState TVPWindowWindow::GetMouseCursorState() const
{
	return this->cursorTemporaryHidden ? mcsTempHidden : ((SDL_ShowCursor(SDL_QUERY) == SDL_ENABLE) ? mcsVisible : mcsHidden);
}
void TVPWindowWindow::HideMouseCursor()
{
	this->SetMouseCursorState(mcsTempHidden);
}
void TVPWindowWindow::RestoreMouseCursor()
{
	if (this->cursorTemporaryHidden)
	{
		this->SetMouseCursorState(mcsVisible);
	}
}
void TVPWindowWindow::GetCursorPos(tjs_int &x, tjs_int &y)
{
	x = this->lastMouseX;
	y = this->lastMouseY;
	if (this->window != SDL_GetMouseFocus())
	{
		this->pointerDelay.cancelFastPath();
		return;
	}
	tjs_int new_x = 0;
	tjs_int new_y = 0;
	SDL_GetMouseState(&new_x, &new_y);
	if (this->renderer)
	{
#ifdef __SWITCH__
		if (switchPad.window == this && switchPad.mode == GamepadMode::Game &&
			new_x == switchPad.cursor.x && new_y == switchPad.cursor.y)
		{
			const auto aim = this->switch_gamepad_cursor_aim({new_x, new_y});
			x = aim.x;
			y = aim.y;
			if (this->hostWindow && this->hostDst.w > 0)
			{
				x -= this->hostDst.x;
				y -= this->hostDst.y;
			}
			this->TranslateWindowToDrawArea(x, y);
			this->pointerDelay.observeCursor(x, y);
			return;
		}
#endif
#ifdef KRKRSDL2_ENABLE_ZOOM
		this->TranslateWindowToDrawArea(new_x, new_y);
#else
		float scale_x, scale_y;
		SDL_Rect viewport;
		int window_w, window_h;
		int output_w, output_h;
		SDL_RenderGetScale(this->renderer, &scale_x, &scale_y);
		SDL_RenderGetViewport(this->renderer, &viewport);
		SDL_GetWindowSize(this->window, &window_w, &window_h);
		SDL_GetRendererOutputSize(this->renderer, &output_w, &output_h);
		float dpi_scale_x = (float)window_w / output_w;
		float dpi_scale_y = (float)window_h / output_h;
		new_x -= (int)(viewport.x * dpi_scale_x);
		new_y -= (int)(viewport.y * dpi_scale_y);
		new_x = (int)(new_x / (scale_x * dpi_scale_x));
		new_y = (int)(new_y / (scale_x * dpi_scale_y));
#endif
	}
	x = new_x;
	y = new_y;
	this->pointerDelay.observeCursor(x, y);
}
void TVPWindowWindow::SetCursorPos(tjs_int x, tjs_int y)
{
	this->pointerDelay.cancelFastPath();
	this->RestoreMouseCursor();
	if (!this->window)
	{
		return;
	}
	tjs_int new_x = x;
	tjs_int new_y = y;

	if (this->renderer)
	{
#ifdef KRKRSDL2_ENABLE_ZOOM
		this->TranslateDrawAreaToWindow(new_x, new_y);
#else
		float scale_x, scale_y;
		SDL_Rect viewport;
		int window_w, window_h;
		int output_w, output_h;
		SDL_RenderGetScale(this->renderer, &scale_x, &scale_y);
		SDL_RenderGetViewport(this->renderer, &viewport);
		SDL_GetWindowSize(this->window, &window_w, &window_h);
		SDL_GetRendererOutputSize(this->renderer, &output_w, &output_h);
		float dpi_scale_x = (float)window_w / output_w;
		float dpi_scale_y = (float)window_h / output_h;
		new_x = (int)(new_x * (scale_x * dpi_scale_x));
		new_y = (int)(new_y * (scale_x * dpi_scale_y));
		new_x += (int)(viewport.x * dpi_scale_x);
		new_y += (int)(viewport.y * dpi_scale_y);
#endif
	}
	SDL_WarpMouseInWindow(this->window, new_x, new_y);
}
void TVPWindowWindow::SetAttentionPoint(tjs_int left, tjs_int top, const struct tTVPFont *font)
{
	if (!font)
	{
		return;
	}
	this->attentionPointRect.x = left;
	this->attentionPointRect.y = top;
	this->attentionPointRect.w = 0;
	this->attentionPointRect.h = font->Height;
	this->TranslateDrawAreaToWindow(this->attentionPointRect.x, this->attentionPointRect.y);
	SDL_SetTextInputRect(&this->attentionPointRect);
}
void TVPWindowWindow::BringToFront()
{
#ifdef __SWITCH__
	const bool changed = _currentWindowWindow != this;
#endif
	if (_currentWindowWindow != this)
	{
		if (_currentWindowWindow)
		{
			_currentWindowWindow->TJSNativeInstance->OnReleaseCapture();
		}
		_currentWindowWindow = this;
	}
	if (this->window)
	{
		SDL_RaiseWindow(this->window);
	}
#ifdef __SWITCH__
	if (changed) this->RequestHostPresentation();
#endif
}
void TVPWindowWindow::ShowWindowAsModal()
{
#if defined(KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE)
	// A window that would need its own OS window cannot be modal here, but a
	// HOSTED one (see hostWindow) can: it already lives inside the primary SDL
	// window, and the engine's own modality -- which points the current window
	// at the dialog and keeps pumping events in the loop below -- is all a
	// modal KAG dialog needs.  KAG3's askYesNo depends on it: without the loop
	// showModal throws, the caller aborts, and the answer never happens.
	if (!this->hostWindow)
	{
		TVPThrowExceptionMessage(TJS_W("Showing window as modal is not supported"));
	}
#endif
	KRKRNS_LOG("[win] modal enter window=%p host=%p", (void *)this, (void *)this->hostWindow);
	if (this->hostWindow) krkrsdl2_log_flush();
	this->in_mode_ = true;
	this->BringToFront();
#ifdef __SWITCH__
	this->RequestHostPresentation();
#endif
	this->modal_result_ = 0;
	while (this == _currentWindowWindow && !this->modal_result_)
	{
		process_events();
		if (::Application->IsTarminate())
		{
			this->modal_result_ = mrCancel;
		}
		else if (this->modal_result_)
		{
			break;
		}
	}
	this->in_mode_ = false;
#ifdef __SWITCH__
	this->RequestHostPresentation();
#endif
	KRKRNS_LOG("[win] modal leave window=%p result=%d", (void *)this, this->modal_result_);
	if (this->hostWindow) krkrsdl2_log_flush();
}
bool TVPWindowWindow::GetVisible()
{
	return (!this->visibilityHasInitialized) ? this->isVisible : (!!this->window && !!(SDL_GetWindowFlags(this->window) & SDL_WINDOW_SHOWN));
}
void TVPWindowWindow::SetVisible(bool visible)
{
#ifdef __SWITCH__
	const bool changed = this->isVisible != visible;
#endif
	this->isVisible = visible;
	if (!this->visibilityHasInitialized)
	{
		return;
	}
	if (this->window && !this->hostWindow)
	{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
		if (visible)
		{
			SDL_ShowWindow(this->window);
		}
		else
		{
			SDL_HideWindow(this->window);
		}
#endif
	}
	if (visible)
	{
		this->BringToFront();
	}
	else if (_currentWindowWindow == this)
	{
		_currentWindowWindow = this->_prevWindow ? this->_prevWindow : this->_nextWindow;
		if (_currentWindowWindow)
		{
			_currentWindowWindow->BringToFront();
		}
	}
#ifdef __SWITCH__
	if (changed) this->RequestHostPresentation();
#endif
}
void TVPWindowWindow::SetFullScreenMode(bool fullscreen)
{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_SetWindowFullscreen(this->window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
	}
	this->UpdateWindow(utNormal);
#endif
}
bool TVPWindowWindow::GetFullScreenMode()
{
	// Real SDL window state only.  The TJS-visible Window.fullScreen property
	// is overridden separately (tTJSNI_Window::GetFullScreen) so that game
	// scripts see the console as always-fullscreen while the guard and
	// engine/launcher window-geometry code keep working.
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	return !!this->window && !!(SDL_GetWindowFlags(this->window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP));
#else
	return false;
#endif
}
void TVPWindowWindow::SetBorderStyle(tTVPBorderStyle bs)
{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_SetWindowBordered(this->window, (bs == bsNone) ? SDL_FALSE : SDL_TRUE);
		SDL_SetWindowResizable(this->window, (bs == bsSizeable || bs == bsSizeToolWin) ? SDL_TRUE : SDL_FALSE);
	}
#endif
}
tTVPBorderStyle TVPWindowWindow::GetBorderStyle() const
{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		Uint32 flags = SDL_GetWindowFlags(this->window);
		if (flags & SDL_WINDOW_BORDERLESS)
		{
			return bsNone;
		}
		else if (flags & SDL_WINDOW_RESIZABLE)
		{
			return bsSizeable;
		}
	}
#endif
	return bsSingle;
}
tjs_string TVPWindowWindow::GetCaption()
{
	std::string v_utf8 = this->window ? SDL_GetWindowTitle(this->window) : "";
	tjs_string v_utf16;
	TVPUtf8ToUtf16(v_utf16, v_utf8);
	return v_utf16;
}
void TVPWindowWindow::GetCaption(tjs_string & v) const
{
	v.clear();
	std::string v_utf8 = this->window ? SDL_GetWindowTitle(this->window) : "";
	TVPUtf8ToUtf16(v, v_utf8);
}
void TVPWindowWindow::SetCaption(const tjs_string & v)
{
	if (!this->window)
	{
		return;
	}
	std::string v_utf8;
	if (!TVPUtf16ToUtf8(v_utf8, v))
	{
		return;
	}
	SDL_SetWindowTitle(this->window, v_utf8.c_str());
}
void TVPWindowWindow::SetWidth(tjs_int w)
{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		int h;
		SDL_GetWindowSize(this->window, nullptr, &h);
		SDL_SetWindowSize(this->window, w, h);
		if (!this->renderer && this->surface)
		{
			this->bitmapCompletion->surface = nullptr;
			this->surface = SDL_GetWindowSurface(this->window);
			if (!this->surface)
			{
				TVPThrowExceptionMessage(TJS_W("Cannot get surface from SDL window: %1"), ttstr(SDL_GetError()));
			}
			this->bitmapCompletion->surface = this->surface;
		}
	}
#endif
#ifdef KRKRSDL2_ENABLE_ZOOM
	this->UpdateActualZoom();
#else
	this->UpdateWindow(utNormal);
#endif
}
void TVPWindowWindow::SetHeight(tjs_int h)
{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		int w;
		SDL_GetWindowSize(this->window, &w, nullptr);
		SDL_SetWindowSize(this->window, w, h);
		if (!this->renderer && this->surface)
		{
			this->bitmapCompletion->surface = nullptr;
			this->surface = SDL_GetWindowSurface(this->window);
			if (!this->surface)
			{
				TVPThrowExceptionMessage(TJS_W("Cannot get surface from SDL window: %1"), ttstr(SDL_GetError()));
			}
			this->bitmapCompletion->surface = this->surface;
		}
	}
#endif
#ifdef KRKRSDL2_ENABLE_ZOOM
	this->UpdateActualZoom();
#else
	this->UpdateWindow(utNormal);
#endif
}
void TVPWindowWindow::SetSize(tjs_int w, tjs_int h)
{
	this->NoteDeclaredClientSize(w, h);
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_SetWindowSize(this->window, w, h);
		if (!this->renderer && this->surface)
		{
			this->bitmapCompletion->surface = nullptr;
			this->surface = SDL_GetWindowSurface(this->window);
			if (!this->surface)
			{
				TVPThrowExceptionMessage(TJS_W("Cannot get surface from SDL window: %1"), ttstr(SDL_GetError()));
			}
			this->bitmapCompletion->surface = this->surface;
		}
	}
#endif
#ifdef KRKRSDL2_ENABLE_ZOOM
	this->UpdateActualZoom();
#else
	this->UpdateWindow(utNormal);
#endif
}
void TVPWindowWindow::GetSize(tjs_int &w, tjs_int &h)
{
	w = 0;
	h = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowSize(this->window, &w, &h);
		return;
	}
#endif
	if (this->renderer)
	{
#ifdef KRKRSDL2_ENABLE_ZOOM
		SDL_GetRendererOutputSize(this->renderer, &w, &h);
#else
		SDL_RenderGetLogicalSize(this->renderer, &w, &h);
#endif
		return;
	}
}
tjs_int TVPWindowWindow::GetWidth() const
{
	int w = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowSize(this->window, &w, nullptr);
		return w;
	}
#endif
	if (this->renderer)
	{
		int h;
#ifdef KRKRSDL2_ENABLE_ZOOM
		SDL_GetRendererOutputSize(this->renderer, &w, &h);
#else
		SDL_RenderGetLogicalSize(this->renderer, &w, &h);
#endif
	}
	return w;
}
tjs_int TVPWindowWindow::GetHeight() const
{
	int h = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowSize(this->window, nullptr, &h);
		return h;
	}
#endif
	if (this->renderer)
	{
		int w;
#ifdef KRKRSDL2_ENABLE_ZOOM
		SDL_GetRendererOutputSize(this->renderer, &w, &h);
#else
		SDL_RenderGetLogicalSize(this->renderer, &w, &h);
#endif
	}
	return h;
}
void TVPWindowWindow::SetMinWidth(tjs_int w)
{
	this->SetMinSize(w, this->GetMinHeight());
}
void TVPWindowWindow::SetMaxWidth(tjs_int w)
{
	this->SetMaxSize(w, this->GetMaxHeight());
}
void TVPWindowWindow::SetMinHeight(tjs_int h)
{
	this->SetMinSize(this->GetMinWidth(), h);
}
void TVPWindowWindow::SetMaxHeight(tjs_int h)
{
	this->SetMaxSize(this->GetMaxWidth(), h);
}
void TVPWindowWindow::SetMinSize(tjs_int w, tjs_int h)
{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_SetWindowMinimumSize(this->window, w, h);
	}
#endif
}
void TVPWindowWindow::SetMaxSize(tjs_int w, tjs_int h)
{
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_SetWindowMaximumSize(this->window, w, h);
	}
#endif
}
tjs_int TVPWindowWindow::GetMinWidth()
{
	int w = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowMinimumSize(this->window, &w, nullptr);
		return w;
	}
#endif
	if (this->renderer)
	{
		int h;
#ifdef KRKRSDL2_ENABLE_ZOOM
		SDL_GetRendererOutputSize(this->renderer, &w, &h);
#else
		SDL_RenderGetLogicalSize(this->renderer, &w, &h);
#endif
	}
	return w;
}
tjs_int TVPWindowWindow::GetMaxWidth()
{
	int w = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowMaximumSize(this->window, &w, nullptr);
		return w;
	}
#endif
	if (this->renderer)
	{
		int h;
#ifdef KRKRSDL2_ENABLE_ZOOM
		SDL_GetRendererOutputSize(this->renderer, &w, &h);
#else
		SDL_RenderGetLogicalSize(this->renderer, &w, &h);
#endif
	}
	return w;
}
tjs_int TVPWindowWindow::GetMinHeight()
{
	int h = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowMinimumSize(this->window, &h, nullptr);
		return h;
	}
#endif
	if (this->renderer)
	{
		int w;
#ifdef KRKRSDL2_ENABLE_ZOOM
		SDL_GetRendererOutputSize(this->renderer, &w, &h);
#else
		SDL_RenderGetLogicalSize(this->renderer, &w, &h);
#endif
	}
	return h;
}
tjs_int TVPWindowWindow::GetMaxHeight()
{
	int h = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowMaximumSize(this->window, &h, nullptr);
		return h;
	}
#endif
	if (this->renderer)
	{
		int w;
#ifdef KRKRSDL2_ENABLE_ZOOM
		SDL_GetRendererOutputSize(this->renderer, &w, &h);
#else
		SDL_RenderGetLogicalSize(this->renderer, &w, &h);
#endif
	}
	return h;
}
tjs_int TVPWindowWindow::GetLeft()
{
	int x = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowPosition(this->window, &x, nullptr);
	}
#endif
	return x;
}
void TVPWindowWindow::SetLeft(tjs_int l)
{
	this->SetPosition(l, this->GetTop());
}
tjs_int TVPWindowWindow::GetTop()
{
	int y = 0;
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window)
	{
		SDL_GetWindowPosition(this->window, nullptr, &y);
	}
#endif
	return y;
}
void TVPWindowWindow::SetTop(tjs_int t)
{
	this->SetPosition(this->GetLeft(), t);
}
void TVPWindowWindow::SetPosition(tjs_int l, tjs_int t)
{
#ifdef __SWITCH__
	if (this->hostWindow)
	{
		// The game centers its dialog with setPos(); a hosted window has no
		// screen of its own, so remember the wish and place the overlay with
		// it instead of moving the shared SDL window.
		this->hostHasPosition = true;
		this->hostPosX = (int)l;
		this->hostPosY = (int)t;
		return;
	}
#endif
#ifndef KRKRSDL2_WINDOW_SIZE_IS_LAYER_SIZE
	if (this->window && !this->hostWindow)
	{
		SDL_SetWindowPosition(this->window, l, t);
	}
#endif
}
TVPSDLBitmapCompletion *TVPWindowWindow::GetTVPSDLBitmapCompletion()
{
	if (this->bitmapCompletion) this->bitmapCompletion->BeginCompletion();
	g_krkrns_prof.req_notify++;
	if (this->needsGraphicUpdate) g_krkrns_prof.req_coalesced++;
	this->needsGraphicUpdate = true;
	return this->bitmapCompletion;
}
#ifdef KRKRZ_ENABLE_CANVAS
void TVPWindowWindow::SetOpenGLScreen(tTVPOpenGLScreen *s)
{
	this->openGlScreen = s;
}
void TVPWindowWindow::SetSwapInterval(int interval)
{
	if (this->context)
	{
		SDL_GL_SetSwapInterval(interval);
	}
}
void TVPWindowWindow::GetDrawableSize(tjs_int &w, tjs_int &h)
{
	w = 0;
	h = 0;
	if (this->context)
	{
		SDL_GL_GetDrawableSize(this->window, &w, &h);
	}
}
void TVPWindowWindow::Swap()
{
	if (this->context)
	{
		SDL_GL_SwapWindow(this->window);
	}
}
#endif
void TVPWindowWindow::Show()
{
}
#ifdef __SWITCH__
/* Partial-texture-update self test.  The diff-rows upload relies on
 * glTexSubImage2D updating a band that is NOT the whole texture (yoffset>0).
 * Some compatibility GL implementations (the Nextendo emulator's software GL)
 * mishandle that: the device showed stale rows on screen with band uploads
 * while full-frame uploads were correct.  Probe once at startup by uploading
 * two rows of distinct colours and reading them back through the real
 * present path; if the band does not survive, fall back to full-frame uploads
 * (correct everywhere, just slower). */
static bool KRKRNS_UploadProbe(SDL_Renderer* renderer)
{
	if (!renderer) return false;
	// Probe at the REAL working size (1920x1080) with THREE one-row-ish bands
	// at different heights plus untouched rows between them.  This reproduces
	// the actual diff-rows workload; a small-texture probe cannot see the
	// "stale horizontal streaks" symptom reported on the emulator (some GL
	// implementations only mishandle partial updates on large textures).
	const int probeW = 1920;
	const int probeH = 1080;
	SDL_Texture* t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB888,
		SDL_TEXTUREACCESS_TARGET, probeW, probeH);
	if (!t) return false;
	std::vector<Uint8> gray((size_t)probeW * probeH * 4);
	std::vector<Uint8> red((size_t)probeW * 4, 0);
	std::vector<Uint8> green((size_t)probeW * 4, 0);
	std::vector<Uint8> blue((size_t)probeW * 4, 0);
	for (int x = 0; x < probeW; ++x)
	{
		// RGB888 memory order is B,G,R,X.
		size_t o = size_t(x) * 4;
		gray[o+0] = 128; gray[o+1] = 128; gray[o+2] = 128; gray[o+3] = 255;
		red[o+2] = 255; red[o+3] = 255;
		green[o+1] = 255; green[o+3] = 255;
		blue[o+0] = 255; blue[o+3] = 255;
	}
	const int rowPitch = probeW * 4;
	for (int y = 0; y < probeH; ++y)
		std::memcpy(gray.data() + size_t(y) * rowPitch, gray.data(), (size_t)probeW * 4);
	bool ok = false;
	if (SDL_UpdateTexture(t, nullptr, gray.data(), rowPitch) == 0)
	{
		SDL_Rect bands[3] = {{0, 100, probeW, 50},
		                     {0, 500, probeW, 60},
		                     {0, 1000, probeW, 20}};
		const std::vector<Uint8>* cols[3] = {&red, &green, &blue};
		bool all = true;
		for (int b = 0; b < 3 && all; ++b)
		{
			if (SDL_UpdateTexture(t, &bands[b], cols[b]->data(), rowPitch) != 0)
				all = false;
		}
		if (all)
		{
			SDL_RenderClear(renderer);
			SDL_RenderCopy(renderer, t, nullptr, nullptr);
			int ow = 0, oh = 0;
			if (SDL_GetRendererOutputSize(renderer, &ow, &oh) == 0 && ow > 0 && oh > 0)
			{
				// Expected: red band ~y=125, green ~y=530, blue ~y=1010,
				// untouched rows (300, 700, 900) stay gray.  x stays small:
				// the emulator truncates wide ReadPixels.
				struct { int texY; bool expectGray; const char* name; } probes[6] = {
					{125, false, "red-band"},
					{530, false, "green-band"},
					{1010, false, "blue-band"},
					{300, true, "gap-1"},
					{700, true, "gap-2"},
					{900, true, "gap-3"},
				};
				bool allGood = true;
				for (auto& p : probes)
				{
					const int px = std::min(96, ow - 8);
					const int py = std::min(oh - 8, int(double(p.texY) * oh / probeH));
					SDL_Rect r = {px, py, 8, 8};
					Uint8 pxb[8 * 8 * 3];
					if (SDL_RenderReadPixels(renderer, &r, SDL_PIXELFORMAT_RGB888,
							pxb, 8 * 3) != 0)
					{
						allGood = false;
						KRKRNS_LOG("[win] upload probe: %s read-fail", p.name);
						continue;
					}
					const Uint8 B = pxb[0], G = pxb[1], R = pxb[2];
					const bool isGray = std::abs(int(R) - 128) < 60 &&
						std::abs(int(G) - 128) < 60 && std::abs(int(B) - 128) < 60;
					const bool isRed = R > 200 && B < 60 && G < 60;
					const bool isGreen = G > 200 && B < 60 && R < 60;
					const bool isBlue = B > 200 && R < 60 && G < 60;
					const bool match = p.expectGray ? isGray : (isRed || isGreen || isBlue);
					if (!match) allGood = false;
					KRKRNS_LOG("[win] upload probe %s texY=%d -> rgb=%d,%d,%d %s",
						p.name, p.texY, R, G, B, match ? "ok" : "MISMATCH");
				}
				ok = allGood;
				KRKRNS_LOG("[win] upload probe: partial-update=%s", ok ? "OK" : "BROKEN");
			}
		}
	}
	SDL_DestroyTexture(t);
	return ok;
}
#endif

#ifdef __SWITCH__
void TVPWindowWindow::InvalidateFullSurface(bool recreateTexture)
{
	this->cachedFrameReady = false;
	// SDL_RENDER_DEVICE_RESET requires all textures to be recreated, including
	// hosted windows sharing the same renderer. TickBeat has the creation path.
	if (recreateTexture && this->texture)
	{
		SDL_DestroyTexture(this->texture);
		this->texture = nullptr;
	}
	this->textureUploadState.Invalidate();
	// A (re)created texture holds undefined content, so the upload shadow is
	// no longer a valid picture of what the GPU has — force the next upload to
	// cover everything.
	this->uploadShadowW = 0;
	this->uploadShadowH = 0;
	this->uploadShadow.clear();
	if (this->bitmapCompletion && this->surface)
	{
		tTVPRect r;
		r.left = 0;
		r.top = 0;
		r.right = this->surface->w;
		r.bottom = this->surface->h;
		this->bitmapCompletion->AddUpdateRect(r);
		g_krkrns_prof.req_invalidate++;
		if (this->needsGraphicUpdate) g_krkrns_prof.req_coalesced++;
		this->needsGraphicUpdate = true;
	}
}
#endif
#ifdef __SWITCH__
// Diagnostic helper: save each layer's own bitmap so a partial-scene defect
// can be attributed to the layer that produced it (bg content vs pool content
// vs manager composition vs upload).
static void KrkrDumpLayerBmps(tTJSNI_BaseLayer* layer, int depth, int& count, int path)
{
	if (!layer || depth > 5 || count >= 40) return;
	count++;
	try
	{
		ttstr name = ttstr(KRKRNS_BASE_A "/layer_") + ttstr(path) + ttstr(".bmp");
		layer->SaveLayerImage(name, TJS_W("bmp"));
	}
	catch(...)
	{
		// dumping is best-effort; never take the game down for it
	}
	for (tjs_int i = 0; i < (tjs_int)layer->GetCount(); i++)
	{
		KrkrDumpLayerBmps(layer->GetChildren(i), depth + 1, count, path * 10 + (i + 1));
	}
}

// Same access context as KrkrDumpLayerBmps: logs each layer's name, size and
// visibility.  A tree dump is far cheaper than one BMP per layer, so it can run
// at capture time and still say whether a missing artwork layer exists at all.
static void KrkrDumpLayerTree(tTJSNI_BaseLayer *layer, int depth, int manager)
{
	if (!layer || depth > 6) return;
	static int budget = 400;
	if (budget <= 0) return;
	--budget;
	KRKRNS_LOG("[layerdump] m%d %*s'%s' %ux%u visible=%d children=%d",
		manager, depth * 2, "", layer->GetName().AsNarrowStdString().c_str(),
		(unsigned)layer->GetImageWidth(), (unsigned)layer->GetImageHeight(),
		(int)layer->GetVisible(), (int)layer->GetCount());
	for (tjs_int i = 0; i < (tjs_int)layer->GetCount(); ++i)
		KrkrDumpLayerTree(layer->GetChildren(i), depth + 1, manager);
}
#endif
// Render-trace controls, at file scope so an engine restart can reset them.
static Uint32 krkrsdl2_last_trace_check = 0;
bool krkrsdl2_trace_keep_marker = false;

// One-shot frame capture state (see the capture block in TickBeat).  A real
// capture is written exactly once per process, driven by a delay read from
// sdmc:/switch/KRKR-ns/capture-once.txt.
static Uint32 krkrsdl2_capture_at_ms = 0;
static bool krkrsdl2_capture_armed = false;
static bool krkrsdl2_capture_done = false;
static Uint32 krkrsdl2_capture_launch_ms = 0;

// One-shot frame capture.
//
// Reads back what is actually on screen, so "the background is black" can be
// separated from "the background was composed but never presented".
//
// Marker sdmc:/switch/KRKR-ns/capture-once.txt holds a delay in seconds from
// process start.  Exactly ONE capture happens, then the marker is consumed, so
// this costs a single readback instead of the per-frame cost that made the
// earlier repeating trace stutter.
//
// Called from the top of the texture branch in TickBeat, i.e. on EVERY rendered
// frame.  It was first placed inside the dirty-rect update branch, which a
// static title screen never enters -- so the deadline passed capturing nothing.
static void krkrsdl2_maybe_capture_frame(TVPWindowWindow *win, SDL_Surface *surface, SDL_Renderer *renderer)
{
	if (krkrsdl2_capture_done) return;

	const Uint32 capNow = SDL_GetTicks();
	// Latch the baseline on the first frame: SDL_GetTicks() reads 0 before the
	// video subsystem is up, so reading it during platform init recorded
	// launch=0 and pushed the deadline a whole boot past what was asked for.
	if (krkrsdl2_capture_launch_ms == 0) krkrsdl2_capture_launch_ms = capNow;

	if (!krkrsdl2_capture_armed)
	{
		static Uint32 lastMarkerCheck = 0;
		if (lastMarkerCheck != 0 && capNow - lastMarkerCheck < 1000) return;
		lastMarkerCheck = capNow;
		FILE *cf = fopen(KRKRNS_BASE_A "/capture-once.txt", "rb");
		if (!cf) return;
		char cbuf[16] = {0};
		const size_t cn = fread(cbuf, 1, sizeof(cbuf) - 1, cf);
		fclose(cf);
		int secs = (cn > 0) ? atoi(cbuf) : 0;
		if (secs < 0) secs = 0;
		krkrsdl2_capture_at_ms = krkrsdl2_capture_launch_ms + (Uint32)secs * 1000u;
		krkrsdl2_capture_armed = true;
		KRKRNS_LOG("[capture] armed: %d s after process start (launch=%u now=%u fire=%u)",
			secs, (unsigned)krkrsdl2_capture_launch_ms, (unsigned)capNow,
			(unsigned)krkrsdl2_capture_at_ms);
		return;
	}

	if (capNow < krkrsdl2_capture_at_ms) return;
	krkrsdl2_capture_done = true;
	remove(KRKRNS_BASE_A "/capture-once.txt");
	KRKRNS_LOG("[capture] taking frame (surface=%p renderer=%p)",
		(void *)surface, (void *)renderer);

	// Dump the engine layer tree alongside the pixels.  The tree distinguishes
	// the three cases a pixel diff cannot: the content layer does not exist, it
	// exists but is empty/invisible, or it is fine and lost later in the pipeline.
	if (win) win->krkrsdl2_dump_layer_tree();

	// 1) What the game composed on the CPU side, before any present.  This is
	//    the trustworthy artifact here: the emulator's GPU readback is truncated.
	if (surface)
	{
		if (win && !win->EnsureCPUSurfaceCurrent())
			TVPThrowExceptionMessage(TJS_W("Cannot capture GPU window pixels"));
		SDL_SaveBMP(surface, KRKRNS_BASE_A "/capture-surface.bmp");
		KRKRNS_LOG("[capture] surface %dx%d saved", surface->w, surface->h);
	}
	else
	{
		KRKRNS_LOG("[capture] no CPU surface (renderer path active)");
	}

	// 2) What the renderer holds.  Advisory only -- the emulator's software
	//    GLES truncates this readback to a quarter width.
	if (renderer)
	{
		int ow = 0, oh = 0;
		if (SDL_GetRendererOutputSize(renderer, &ow, &oh) == 0 && ow > 0 && oh > 0)
		{
			SDL_Surface *shot =
				SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ABGR8888);
			if (shot)
			{
				if (SDL_RenderReadPixels(renderer, nullptr, shot->format->format,
						shot->pixels, shot->pitch) == 0)
				{
					SDL_SaveBMP(shot, KRKRNS_BASE_A "/capture-present.bmp");
					KRKRNS_LOG("[capture] present %dx%d saved", ow, oh);
				}
				else
				{
					KRKRNS_LOG("[capture] RenderReadPixels failed: %s", SDL_GetError());
				}
				SDL_FreeSurface(shot);
			}
		}
	}
}

#ifdef __SWITCH__
// Defined above, next to KrkrDumpLayerBmps (it needs that function's access).
static void KrkrDumpLayerTree(tTJSNI_BaseLayer *layer, int depth, int manager);

void TVPWindowWindow::krkrsdl2_dump_layer_tree()
{
	if (!this->TJSNativeInstance) return;
	iTVPDrawDevice *dev = this->TJSNativeInstance->GetDrawDevice();
	tTVPDrawDevice *zdev = dynamic_cast<tTVPDrawDevice *>(dev);
	if (!zdev) return;
	for (size_t m = 0; m < 16; ++m)
	{
		iTVPLayerManager *mgr = zdev->GetLayerManagerAt(m);
		if (!mgr) break;
		tTJSNI_BaseLayer *pri = mgr->GetPrimaryLayer();
		if (!pri)
		{
			KRKRNS_LOG("[layerdump] manager %u: no primary layer", (unsigned)m);
			continue;
		}
		KRKRNS_LOG("[layerdump] --- manager %u ---", (unsigned)m);
		KrkrDumpLayerTree(pri, 0, (int)m);
	}
}
#endif

void TVPWindowWindow::TickBeat()
{
	// KRKR-ns (Switch): native resources were released when a game took over
	// the single display; this object only survives until the session ends.
	if (!this->renderer)
	{
		return;
	}
	if (!this->visibilityHasInitialized)
	{
		this->visibilityHasInitialized = true;
		this->SetVisible(this->isVisible);
	}
#ifdef __SWITCH__
	// Opt-in diagnostics: create this marker on SD to capture the CPU
	// composite surface, the presented backbuffer and the real engine layer
	// tree, without changing scripts. Checked even when the scene is static,
	// then forces one full present so both captures are consistent.
	const Uint32 traceNow = SDL_GetTicks();
	if (traceNow - krkrsdl2_last_trace_check >= 1000)
	{
		krkrsdl2_last_trace_check = traceNow;
		const char* marker = KRKRNS_BASE_A "/trace-render.once";
		FILE* trace = fopen(marker, "rb");
		if (trace)
		{
			// A marker containing "keep" makes the trace repeat every second and
			// survive an engine restart, so each game session gets captured.
			char buf[8] = {0};
			const size_t n = fread(buf, 1, sizeof(buf) - 1, trace);
			fclose(trace);
			krkrsdl2_trace_keep_marker = (n > 0 && buf[0] == 'k');
			if (!krkrsdl2_trace_keep_marker)
				remove(marker);
			if (this->surface)
			{
				if (!EnsureCPUSurfaceCurrent())
					TVPThrowExceptionMessage(TJS_W("Cannot trace GPU window pixels"));
				SDL_SaveBMP(this->surface, KRKRNS_BASE_A "/render-surface.bmp");
			}
			// KRKR-ns diagnostic: sample the surface's actual pixels at dump
			// time -- "the BMP is black" and "the surface holds no content" are
			// different failures, and only the count separates them.
			if (this->surface)
			{
				const uint32_t* words = static_cast<const uint32_t*>(this->surface->pixels);
				const size_t count = size_t(this->surface->w) * size_t(this->surface->h);
				size_t lit = 0;
				for (size_t i = 0; i < count; i += 997)
					if (words[i] & 0x00ffffffu) ++lit;
				KRKRNS_LOG("[render-trace] surface lit samples=%zu/%zu", lit, count / 997 + 1);
			}
			KRKRNS_LOG("[render-trace] surface=%dx%d texture=%d update=%d,%d %dx%d",
				this->surface ? this->surface->w : 0,
				this->surface ? this->surface->h : 0,
				this->texture != nullptr,
				this->bitmapCompletion ? this->bitmapCompletion->update_rect.left : -1,
				this->bitmapCompletion ? this->bitmapCompletion->update_rect.top : -1,
				this->bitmapCompletion ? this->bitmapCompletion->update_rect.get_width() : 0,
				this->bitmapCompletion ? this->bitmapCompletion->update_rect.get_height() : 0);
			if (this->TJSNativeInstance)
				this->TJSNativeInstance->DumpPrimaryLayerStructure();
#ifdef __SWITCH__
			{
				iTVPDrawDevice* dev = this->TJSNativeInstance->GetDrawDevice();
				tTVPDrawDevice* zdev = dynamic_cast<tTVPDrawDevice*>(dev);
				if (zdev)
				{
					for (size_t m = 0; m < 16; m++)
					{
						iTVPLayerManager* mgr = zdev->GetLayerManagerAt(m);
						if (!mgr) break;
						tTJSNI_BaseLayer* pri = mgr->GetPrimaryLayer();
						if (!pri) continue;
						int count = 0;
						KrkrDumpLayerBmps(pri, 0, count, (int)(m * 1000));
					}
				}
			}
#endif
			this->InvalidateFullSurface();
			this->traceCapturePending = true;
		}
	}
#endif
#ifdef __SWITCH__
	// A movie in overlay/mixer mode has no DirectShow window (nor a layer) on
	// Switch, so its frame is blitted into the compose surface here -- above
	// the already-composited scene, i.e. where a win32 overlay video appears.
	// Doing it before the damage check matters: a movie playing over a static
	// scene produces no layer notification, and the blit must still be
	// uploaded and presented even when the layer tree reported no damage.
	if (this->surface && this->renderer)
	{
		if (krkrsdl2_video_overlay_pending())
		{
			g_krkrns_prof.req_video++;
			if (this->needsGraphicUpdate) g_krkrns_prof.req_coalesced++;
			this->needsGraphicUpdate = true;
		}
	}
#endif
#ifdef __SWITCH__
	TVPWindowWindow *presenter = this->PresentationOwner();
	const bool presentationOwner = presenter == this;
	const auto contentBefore = krkrns_content_frame_counter_value;
	// The pad cursor is drawn after the cached game texture. A change to
	// it alone must not run the surface upload or consume composition damage.
	const bool reuseCachedFrame = this->needsCursorPresentation && !this->needsGraphicUpdate &&
		this->cachedFrameReady && !krkrsdl2_glc_enabled();
	const bool needsPresentation = this->needsGraphicUpdate || this->needsCursorPresentation;
#else
	constexpr bool reuseCachedFrame = false;
	const bool needsPresentation = this->needsGraphicUpdate;
#endif
	if (needsPresentation)
	{
		if (this->bitmapCompletion)
		{
			SDL_Rect rect;
			rect.x = this->bitmapCompletion->update_rect.left;
			rect.y = this->bitmapCompletion->update_rect.top;
			rect.w = this->bitmapCompletion->update_rect.get_width();
			rect.h = this->bitmapCompletion->update_rect.get_height();
#ifdef __SWITCH__
			// StartBitmapCompletion requests presentation even when composition
			// produced no pixel writes. Keep that presentation, but reuse a valid
			// resident texture until a CPU writer or a forced invalidation occurs.
			bool surfaceWritten = rect.w > 0 && rect.h > 0;
			bool fullFrameUploadMode = true;
			SDL_Rect writtenRect = rect;
#endif
			if (this->renderer)
			{
#if defined(KRKRSDL2_ENABLE_ZOOM) || defined(KRKRSDL2_RENDERER_FULL_UPDATES)
#ifdef __SWITCH__
				if (presentationOwner)
#endif
				SDL_RenderFillRect(this->renderer, nullptr);
#else
				SDL_Rect logical_rect;
				SDL_RenderGetLogicalSize(this->renderer, &(logical_rect.w), &(logical_rect.h));
				if (logical_rect.w == rect.w && logical_rect.h == rect.h)
				{
					// Clear extra artifacts
					SDL_RenderSetLogicalSize(this->renderer, 0, 0);
					SDL_RenderFillRect(this->renderer, nullptr);
					SDL_RenderSetLogicalSize(this->renderer, logical_rect.w, logical_rect.h);
				}
#endif
				// Phase 3 v2.8: mode5 (gpu-composite-gpuonly.txt) blits the
				// compose FBO straight onto the window backbuffer inside
				// krkrsdl2_glc_readback; when it returns true the surface
				// upload + RenderClear/Copy are skipped and the empty SDL
				// queue is presented (swap only). Declared outside the
				// __SWITCH__ guards so the upload gate below compiles on
				// every platform (always false off-Switch).
				bool gpuPresented = false;
				// Set when this frame must reach the texture even though the
				// SDL texture is considered content-valid (static picture
				// healing, first frame, forced full refresh).
				bool forceTextureUpload = false;
				// Shadow validity across frames: reset as soon as anything other
				// than the CPU upload writes the window texture.
				static bool fShadowTrusted = false;
#ifdef __SWITCH__
				if (!this->texture && this->renderer)
				{
					// The texture must match the compose surface, not the
					// window: a mismatch silently clips SDL_UpdateTexture and
					// loses everything outside the intersection.
					int cw = 0, ch = 0;
					if (this->surface)
					{
						cw = this->surface->w;
						ch = this->surface->h;
					}
					else
					{
						SDL_GetWindowSize(this->window, &cw, &ch);
						if (cw <= 0 || ch <= 0) { cw = 1280; ch = 720; }
					}
					this->texture = this->CreateDisplayTexture(cw, ch);
					KRKRNS_LOG("[win] TickBeat late texture %p %dx%d", (void*)this->texture, cw, ch);
					this->InvalidateFullSurface();
				}
#endif
				if (this->texture)
				{
					// Capture on the next frame requested by the engine.
					krkrsdl2_maybe_capture_frame(this, this->surface, this->renderer);
					if (this->surface && !reuseCachedFrame)
					{
						static void* lastPresentSurface = (void*)-1;
						if (lastPresentSurface != (void*)this->surface)
						{
							lastPresentSurface = (void*)this->surface;
							int tw = 0, th = 0;
							SDL_QueryTexture(this->texture, nullptr, nullptr, &tw, &th);
							KRKRNS_LOG("[present] window=%p surface=%p %dx%d texture=%p %dx%d",
								(void*)this, (void*)this->surface,
								this->surface->w, this->surface->h,
								(void*)this->texture, tw, th);
						}
#ifdef __SWITCH__
						// One-shot diagnostic: a texture smaller than the
						// compose surface clips every upload (scene data loss).
						static bool sizeMismatchLogged = false;
						if (!sizeMismatchLogged)
						{
							int tw = 0, th = 0;
							if (SDL_QueryTexture(this->texture, nullptr, nullptr, &tw, &th) == 0 &&
								(tw != this->surface->w || th != this->surface->h))
							{
								sizeMismatchLogged = true;
								KRKRNS_LOG("[win] SIZE MISMATCH texture=%dx%d surface=%dx%d",
									tw, th, this->surface->w, this->surface->h);
							}
						}
#endif
#ifdef __SWITCH__
						// Upload only the rows that actually changed since the
						// last upload. Diffing against a shadow of the last
						// uploaded frame is exact and much cheaper than the old
						// full 1920x1080 (8.5ms/frame) transfer. Band uploads
						// need a driver that handles partial glTexSubImage2D
						// correctly.
						//
						// DEFAULT is full-frame: the previous automatic driver
						// probe (creating a 1920x1080 TARGET texture and calling
						// SDL_RenderReadPixels on first TickBeat) crashed the
						// launcher on a real Switch before the first frame was
						// shown.  diff-rows needs a marker to opt in after the
						// driver is verified on the target.
						// Markers (sdmc:/switch/KRKR-ns/):
						//   diffrows-upload.txt   band uploads (opt-in)
						//   fullframe-upload.txt  default, kept for clarity
						{
							static bool fUploadModeSet = false;
							static bool fFullFrameMode = true;
							if (!fUploadModeSet)
							{
								fUploadModeSet = true;
								FILE* full = fopen(KRKRNS_BASE_A "/fullframe-upload.txt", "rb");
								if (full) { fclose(full); fFullFrameMode = true; }
								FILE* diff = fopen(KRKRNS_BASE_A "/diffrows-upload.txt", "rb");
								if (diff) { fclose(diff); fFullFrameMode = false; }
								KRKRNS_LOG("[win] upload mode=%s",
									fFullFrameMode ? "full-frame" : "diff-rows");
								if (fFullFrameMode)
									this->InvalidateFullSurface();
							}
							// A resident GPU frame never compares stale CPU rows.
							const bool frameFull = fFullFrameMode ||
								(this->bitmapCompletion && this->bitmapCompletion->ResidentTexture());
							fullFrameUploadMode = frameFull;
const int sw = this->surface->w;
								const int sh = this->surface->h;
								// Periodic full refresh: guarantees any
								// band-upload edge case self-heals within a
								// second (60 frames) instead of lingering as
								// stale streaks.
								static Uint32 fFullNetCounter = 0;
								// The shadow is only meaningful for as long as the
								// window texture was written exclusively by this
								// upload path. A GPU composited frame (resident
								// canvas, GPU scene) or a cursor overlay writes the
								// texture without touching uploadShadow, so the next
								// CPU frame must NOT trust the diff: it re-uploads
								// the whole surface instead. Without this the title
								// screen (GPU composited while the CPU surface is
								// blank) received full width white bands where a
								// single row happened to change.
								const bool fullRefresh =
									(++fFullNetCounter % 300) == 1;
								const bool shadowValid =
									!frameFull && !fullRefresh && fShadowTrusted &&
									this->uploadShadowW == sw &&
									this->uploadShadowH == sh &&
									this->uploadShadow.size() == size_t(sw) * size_t(sh);
							if (shadowValid)
							{
								const auto* cur = static_cast<const uint32_t*>(this->surface->pixels);
								const size_t rowWords = size_t(sw);
								int top = -1, bottom = -1;
								for (int y = 0; y < sh; ++y)
								{
									if (std::memcmp(cur + size_t(y) * rowWords,
											this->uploadShadow.data() + size_t(y) * rowWords,
											rowWords * 4) != 0)
									{
										if (top < 0) top = y;
										bottom = y + 1;
									}
								}
								// Nothing changed: keep the texture as-is and
								// skip the upload entirely.
								rect = (top < 0) ? SDL_Rect{0, 0, 0, 0}
								                 : SDL_Rect{0, top, sw, bottom - top};
								// Band uploads were leaving full-width white
								// streaks on the title screen. Capture the CPU
								// surface at the moment such a band is sent so
								// the question "is the compose output white, or
								// is the upload wrong" is answerable from data.
								static const bool fDumpBands = [] {
									FILE* f = fopen(KRKRNS_BASE_A "/surface-dump.txt", "rb");
									if (f) { fclose(f); return true; }
									return false;
								}();
								static int fDumpBandsLeft = fDumpBands ? 6 : 0;
								static int fBandLogsLeft = fDumpBands ? 40 : 0;
								// Only the narrow bands are suspect: a full-frame
								// band is just the normal first upload.
								const int bandHeight = bottom - top;
								if (fBandLogsLeft > 0 && top >= 0 && bandHeight <= 400)
								{
									--fBandLogsLeft;
									// Is the compose output itself white inside the
									// band, or does it hold the artwork that the
									// texture is missing?
									const auto* band = static_cast<const uint32_t*>(this->surface->pixels) +
										size_t(top) * size_t(sw);
									size_t whitePixels = 0, sampled = 0;
									for (int y = 0; y < bandHeight; ++y)
										for (int x = 0; x < sw; x += 16)
										{
											const uint32_t v = band[size_t(y) * size_t(sw) + size_t(x)];
											++sampled;
											if ((v & 0x00F8F8F8u) == 0x00F8F8F8u) ++whitePixels;
										}
									int saved = -1;
									if (fDumpBandsLeft > 0)
									{
										--fDumpBandsLeft;
										char dumpPath[160];
										snprintf(dumpPath, sizeof(dumpPath),
											KRKRNS_BASE_A "/surface-band-%d.bmp", 6 - fDumpBandsLeft);
										saved = SDL_SaveBMP(this->surface, dumpPath);
									}
									KRKRNS_LOG("[win] diff band top=%d bottom=%d h=%d white=%zu/%zu dumped=%d",
										top, bottom, bandHeight, whitePixels, sampled, saved == 0);
								}
							}
							else
							{
								// First frame / size change / forced mode:
								// upload everything and (re)build the shadow.
								rect = SDL_Rect{0, 0, sw, sh};
								forceTextureUpload = true;
								if (frameFull)
								{
									// Full-frame mode can skip the rows no present
									// samples -- but only on frames that really are
									// presented as the top band.  A classic 4:3 canvas
									// (1024x768 on a 1080p window) is presented WHOLE,
									// letterboxed, so clipping it here left its bottom
									// rows black forever: the surface was fully
									// composed and clicks landed (the logical size, the
									// paint box, was right) while the texture never
									// received those rows.
									int vwinW = 0, vwinH = 0, visH = 0;
									SDL_GetWindowSize(this->window, &vwinW, &vwinH);
									if (krkrsdl2_present_crops(sw, sh, this->declaredClientW,
									                           this->declaredClientH, vwinW, vwinH, &visH))
										rect.h = visH;
								}
								if (!frameFull)
								{
									this->uploadShadow.resize(size_t(sw) * size_t(sh));
									this->uploadShadowW = sw;
									this->uploadShadowH = sh;
									// Content is copied after the upload
									// succeeds (below), so a failed upload
									// cannot leave the shadow claiming rows
									// that never reached the GPU.
								}
							}
						}
#endif
#ifdef __SWITCH__
						// Phase 3: GPU-composed frame read back into the
						// surface; the validated upload/present chain follows.
						// Mode 5 returns true when the frame was blitted to
						// the window backbuffer directly (see gpuPresented).
						bool movieOnGpu = false;
						if (this->surface)
						{
							// Mode 5: an overlay/mixer movie frame is drawn as a
							// GPU quad inside the compose FBO.  Letting it fall
							// back to the SDL chain instead put the raw GL swap
							// and the SDL present in the same frame, which
							// deadlocked the main thread (MAIN THREAD STALLED).
							movieOnGpu = krkrsdl2_glc_overlay_frame();
							gpuPresented = krkrsdl2_glc_readback(this->surface->pixels,
								this->surface->w, this->surface->h,
								this->surface->pitch);
						}
						// Overlay/mixer-mode movie frames go on top of the
						// composed scene (after the readback, so a GPU-composed
						// frame cannot overwrite them) and must reach the
						// texture through the normal upload path.  GPU frames
						// already carry the movie as a quad — only the CPU
						// path blits here.
						if (this->surface && !gpuPresented)
						{
							if (krkrsdl2_video_overlay_pending() && this->bitmapCompletion)
								this->bitmapCompletion->UseCPUSurface();
							SDL_Rect videoDirty;
							if (krkrsdl2_video_overlay_present(this->surface, &videoDirty) &&
								videoDirty.w > 0 && videoDirty.h > 0)
							{
								gpuPresented = false;
								SDL_Rect uni;
								SDL_UnionRect(&rect, &videoDirty, &uni);
								rect = uni;
								SDL_UnionRect(&writtenRect, &videoDirty, &uni);
								writtenRect = uni;
								surfaceWritten = true;
							}
						}
						(void)movieOnGpu;
						if (!krkrsdl2_glc_enabled())
						{
							const SDL_Rect bounds = {0, 0, this->surface->w, this->surface->h};
							SDL_Rect clipped;
							if (SDL_IntersectRect(&writtenRect, &bounds, &clipped))
								krkrsdl2_perf_bytes(KrkrNSPerfOp::SurfaceDamageBounds,
									static_cast<std::uint64_t>(clipped.w) * clipped.h * 4);
						}
#endif
						const Uint64 uploadStart = SDL_GetPerformanceCounter();
						int uploadResult = 0;
						std::uint64_t uploadBytes = 0;
#ifdef __SWITCH__
						if (!gpuPresented)
						{
							fShadowTrusted = false;
							if (this->bitmapCompletion && this->bitmapCompletion->ResidentTexture()) {
								// The completed target is already GPU-resident. Only
								// the final quad samples it; no readback or re-upload.
								this->textureUploadState.Invalidate();
								this->uploadShadow.clear();
								if (!this->gpuResidentPresentLogged) {
									this->gpuResidentPresentLogged = true;
									KRKRNS_LOG("[gpu-layer] window=%p presenting resident ordinary canvas %dx%d; CPU display transfer bypassed",
										(void*)this, this->surface->w, this->surface->h);
								}
							} else {
								if (!EnsureCPUSurfaceCurrent())
									TVPThrowExceptionMessage(TJS_W("Cannot synchronize GPU display surface"));
								if (this->bitmapCompletion && this->bitmapCompletion->ForceCPUUpload())
									this->textureUploadState.Invalidate();
								KrkrNSPerfScope perfUpload(KrkrNSPerfOp::TextureUpload);
								if (this->displayTextureTarget && this->textureUploadState.HasContent() &&
									surfaceWritten && !krkrsdl2_glc_enabled())
								{
									uploadBytes = krkrns::GetBitmapCompositor().UploadDisplayPatch(
										this->texture, *this->surface, writtenRect);
									if (uploadBytes) rect = writtenRect;
								}
								if (!uploadBytes)
								{
									const bool update = surfaceWritten || !fullFrameUploadMode ||
										krkrsdl2_glc_enabled() || forceTextureUpload;
									uploadResult = this->textureUploadState.Upload(this->renderer,
										this->texture, this->surface, rect, update);
									if (uploadResult != 0 && this->displayTextureTarget)
									{
										// The CPU surface is authoritative. Recreate the
										// streaming texture and restore all its pixels.
										KRKRNS_LOG("[win] display target upload failed: %s", SDL_GetError());
										SDL_DestroyTexture(this->texture);
										this->displayTextureTarget = false;
										this->texture = SDL_CreateTexture(this->renderer, SDL_PIXELFORMAT_RGB888,
											SDL_TEXTUREACCESS_STREAMING, this->surface->w, this->surface->h);
										this->textureUploadState.Invalidate();
										rect = {0, 0, this->surface->w, this->surface->h};
										uploadResult = this->textureUploadState.Upload(this->renderer,
											this->texture, this->surface, rect, true);
									}
									if (uploadResult == 0)
										uploadBytes = static_cast<std::uint64_t>(rect.w) * rect.h * 4;
								}
								if (uploadBytes && this->bitmapCompletion) this->bitmapCompletion->DidCPUUpload();
								perfUpload.Bytes(uploadBytes);
							}
						}
#else
						uploadResult = TVPUploadDirtySurface(this->renderer, this->texture, this->surface, rect);
#endif
						if (uploadResult != 0)
						{
							KRKRNS_LOG("[win] bitmap upload failed: %s", SDL_GetError());
							return; // Keep pending damage for the next frame.
						}
#ifdef __SWITCH__
						this->cachedFrameReady = true;
#endif
#ifdef __SWITCH__
						// Record what the GPU now holds. Rows outside `rect`
						// are unchanged by definition, so only the uploaded
						// band needs copying.
						if (gpuPresented)
							fShadowTrusted = false;
						if (!gpuPresented &&
							this->uploadShadow.size() == size_t(this->surface->w) * size_t(this->surface->h) &&
							rect.w > 0 && rect.h > 0)
						{
							fShadowTrusted = true;
							const size_t rowBytes = size_t(this->surface->w) * 4;
							std::memcpy(this->uploadShadow.data() + size_t(rect.y) * size_t(this->surface->w),
								static_cast<const uint8_t*>(this->surface->pixels) + size_t(rect.y) * rowBytes,
								size_t(rect.h) * rowBytes);
						}
#endif
#ifdef __SWITCH__
						{
							const Uint64 now = SDL_GetPerformanceCounter();
							const double freq = (double)SDL_GetPerformanceFrequency();
							krkrsdl2_prof_accum_upload(
								gpuPresented ? 0.0 : (now - uploadStart) * 1000.0 / freq,
								(unsigned)uploadBytes);
							static Uint32 uploadProf = 0;
							// Window start, advanced ONLY when the line is
							// emitted. It used to be stamped every frame, so
							// the "interval" was a single-frame delta and
							// total/fps were instantaneous, not per-frame
							// averages.
							static Uint64 windowStart = 0;
							if (!windowStart) windowStart = now;
							if (++uploadProf >= 60)
							{
								uploadProf = 0;
								const double window =
									(now - windowStart) * 1000.0 / freq;
								windowStart = now;
								KRKRNS_LOG("[win] frame profile: upload=%.2fms window=%.1fms",
									(now - uploadStart) * 1000.0 / freq, window);
#ifdef __SWITCH__
								// Periodic surface dump (surface-dump.txt) so the
								// CPU compose output can be inspected on a screen
								// that shows band artifacts but never uploads a
								// narrow band again (static title screen).
								{
									static const bool fDumpNow = [] {
										FILE* f = fopen(KRKRNS_BASE_A "/surface-dump.txt", "rb");
										if (f) { fclose(f); return true; }
										return false;
									}();
									static int fDumpOnDemand = 0;
									static int fDumpStateLogsLeft = fDumpNow ? 60 : 0;
									if (fDumpNow && this->surface)
									{
										if (fDumpStateLogsLeft > 0)
										{
											--fDumpStateLogsLeft;
											KRKRNS_LOG("[win] own gpuPresented=%d resident=%d uploadRect=%d,%d+%dx%d upload=%d",
												gpuPresented ? 1 : 0,
												(this->bitmapCompletion && this->bitmapCompletion->ResidentTexture()) ? 1 : 0,
												rect.x, rect.y, rect.w, rect.h, uploadResult);
										}
										FILE* once = fopen(KRKRNS_BASE_A "/surface-dump-once.txt", "rb");
										if (once)
										{
											fclose(once);
											remove(KRKRNS_BASE_A "/surface-dump-once.txt");
											++fDumpOnDemand;
											char dumpPath[160];
											snprintf(dumpPath, sizeof(dumpPath),
												KRKRNS_BASE_A "/surface-once-%d.bmp", fDumpOnDemand);
											const int saved = SDL_SaveBMP(this->surface, dumpPath);
											KRKRNS_LOG("[win] surface dump on demand %s saved=%d band=%d,%d+%d",
												dumpPath, saved == 0, rect.x, rect.y, rect.h);
										}
									}
								}
#endif
								krkrsdl2_prof_emit_and_reset(window);
							}
						}
#endif
					}
#ifdef __SWITCH__
					if (presentationOwner)
					{
#endif
#if defined(KRKRSDL2_ENABLE_ZOOM)
					SDL_Rect destrect;
					destrect.x = this->LastSentDrawDeviceDestRect.left;
					destrect.y = this->LastSentDrawDeviceDestRect.top;
					destrect.w = this->LastSentDrawDeviceDestRect.get_width();
					destrect.h = this->LastSentDrawDeviceDestRect.get_height();
					SDL_Rect srcrect;
					srcrect.x = 0;
					srcrect.y = 0;
					srcrect.w = this->GetInnerWidth();
					srcrect.h = this->GetInnerHeight();
					SDL_RenderCopy(this->renderer, PresentationTexture(), &srcrect, &destrect);
#elif defined(__SWITCH__)
						// A hosted secondary window (KAG's modal dialog) has no
						// SDL window of its own: draw the host's frame first and
						// this window on top of it, both in the host's logical
						// (paint box) space so the dialog sits in game pixels.
						// SDL does not preserve the backbuffer, so the host's
						// frame has to be redrawn here even though it presented
						// this same frame already.
						if (this->hostWindow && !gpuPresented)
							this->DrawHostedPresentation();
						// The Switch swapchain does not preserve untouched pixels after
						// Present, so redraw the complete resident texture each time.
						// (Skipped on GPU-presented frames: the blit already wrote the
						// backbuffer and the queue below is empty -> swap only.)
						if (!gpuPresented && !this->hostWindow && !this->hosted_modal_child())
						{
							// KRKR-ns: KAGEX square-screen stages extend BELOW the
							// visible area (LimeLight: 1920x1440 paint box on a
							// 1920x1080 screen; 魔女的夜宴: 1280x960 on a 1280x720
							// screen) and the bottom exHeight-scHeight band is hidden
							// by the game's own mask layers.  Present the TOP rows at
							// fit-width scale: the visible height is
							// windowH * textureW / windowW, which equals the game's
							// scHeight on both docked and handheld.  Stretching the
							// whole canvas into the window instead would distort it
							// (4:3 canvas into a 16:9 window) or shrink it with a
							// black band (taller-than-screen canvas).
							int tw = 0, th = 0;
							if (SDL_QueryTexture(this->texture, nullptr, nullptr, &tw, &th) != 0)
							{
								tw = th = 0;
							}
							int winW = 0, winH = 0;
							SDL_GetWindowSize(this->window, &winW, &winH);
							if (winW <= 0 || winH <= 0)
							{
								winW = tw;
								winH = th;
							}
							if (tw > 0 && th > 0 && winW > 0 && winH > 0)
							{
								int visibleH = 0;
								// Crop only the square-screen excess canvas: the
								// texture is taller than the window AND at least
								// as wide (KAGEX exHeight stages extend the
								// canvas downward beyond the screen and mask the
								// band themselves).  A smaller canvas in a
								// classic 4:3 aspect (1024x768 on a 1080p
								// screen) must be shown WHOLE, letterboxed --
								// cropping it would cut off its message window.
								// The upload path reads the same predicate to
								// decide whether the rows below the band may be
								// skipped.
								bool crop = krkrsdl2_present_crops(tw, th,
									this->declaredClientW, this->declaredClientH,
									winW, winH, &visibleH);
								static int lastCropState = -1;
								static int lastLogW = 0, lastLogH = 0;
								if (crop != (lastCropState == 1) || tw != lastLogW || th != lastLogH)
								{
									lastCropState = crop ? 1 : 0;
									lastLogW = tw;
									lastLogH = th;
									KRKRNS_LOG("[win] present: texture=%dx%d window=%dx%d declared=%dx%d visibleH=%d%s",
										tw, th, winW, winH,
										(int)this->declaredClientW, (int)this->declaredClientH,
										visibleH,
										crop ? " crop=top" : " whole");
								}
								if (crop)
								{
									SDL_Rect src;
									src.x = 0;
									src.y = 0;
									src.w = tw;
									src.h = visibleH;
									SDL_RenderSetLogicalSize(this->renderer, tw, visibleH);
									SDL_RenderClear(this->renderer);
									SDL_RenderCopy(this->renderer, PresentationTexture(), &src, nullptr);
								}
								else
								{
									// NB: do NOT touch SDL_RenderSetLogicalSize here.
									// SDL maps mouse/touch coordinates into the
									// renderer's logical size, and it is kept equal
									// to the TVP window (paint box) size elsewhere;
									// pointing it at the fullscreen SDL window made
									// every touch land at the wrong position.
									SDL_RenderClear(this->renderer);
									SDL_RenderCopy(this->renderer, PresentationTexture(), nullptr, nullptr);
								}
							}
							else
							{
								SDL_RenderClear(this->renderer);
								SDL_RenderCopy(this->renderer, PresentationTexture(), nullptr, nullptr);
							}
						}
#elif defined(KRKRSDL2_RENDERER_FULL_UPDATES)
						SDL_RenderCopy(this->renderer, PresentationTexture(), nullptr, nullptr);
#else
						SDL_RenderCopy(this->renderer, PresentationTexture(), &rect, &rect);
#endif
#ifdef __SWITCH__
					}
#endif
					}
				#ifdef __SWITCH__
					if (this->traceCapturePending && this->renderer && presentationOwner)
					{
					// Capture the presented backbuffer: comparing it with the
					// surface BMP decides whether a defect lives in layer
					// composition (surface already wrong) or in upload/present.
					this->traceCapturePending = false;
					int ow = 0, oh = 0;
					if (SDL_GetRendererOutputSize(this->renderer, &ow, &oh) == 0 && ow > 0 && oh > 0)
					{
							SDL_Surface* shot = SDL_CreateRGBSurfaceWithFormat(0, ow, oh, 32, SDL_PIXELFORMAT_ABGR8888);
							if (shot)
							{
								// NB: the 3rd argument is the destination pixel
								// FORMAT, not a pitch — passing shot->pitch made
								// SDL reject the readback as "YUV destination".
								if (SDL_RenderReadPixels(this->renderer, nullptr,
										shot->format->format, shot->pixels, shot->pitch) == 0)
								{
									SDL_SaveBMP(shot, KRKRNS_BASE_A "/render-present.bmp");
									const uint32_t* words = static_cast<const uint32_t*>(shot->pixels);
									const size_t count = size_t(shot->w) * size_t(shot->h);
									size_t lit = 0;
									for (size_t i = 0; i < count; i += 997)
										if (words[i] & 0x00ffffffu) ++lit;
									KRKRNS_LOG("[render-trace] present lit samples=%zu/%zu", lit, count / 997 + 1);
								}
								else
									KRKRNS_LOG("[render-trace] readpixels failed: %s", SDL_GetError());
								SDL_FreeSurface(shot);
							}
					}
				}
#endif
#ifdef __SWITCH__
				if (this->PresentCompletedFrame(gpuPresented, presentationOwner) &&
					presentationOwner && this == _currentWindowWindow &&
					contentBefore != krkrns_content_frame_counter_value)
					this->pointerDelay.presentedContent();
#else
				if (!gpuPresented) {
					KrkrNSPerfScope perfPresent(KrkrNSPerfOp::Present);
					SDL_RenderPresent(this->renderer);
				}
#endif
#if !defined(KRKRSDL2_ENABLE_ZOOM) && !defined(KRKRSDL2_RENDERER_FULL_UPDATES) && !defined(__SWITCH__)
				if (logical_rect.w == rect.w && logical_rect.h == rect.h)
				{
					// Clear extra artifacts (for the back buffer)
					SDL_RenderSetLogicalSize(this->renderer, 0, 0);
					SDL_RenderFillRect(this->renderer, nullptr);
					SDL_RenderSetLogicalSize(this->renderer, logical_rect.w, logical_rect.h);
				}
				if (this->texture)
				{
					SDL_RenderCopy(this->renderer, PresentationTexture(), &rect, &rect);
				}
#endif
				this->hasDrawn = true;
			}
			else if (this->window && this->surface)
			{
				SDL_UpdateWindowSurfaceRects(this->window, &rect, 1);
				this->hasDrawn = true;
			}
			// A hosted dialog presents all windows on the shared display. If a
			// lower window changes, request one composite from the owner too.
#ifdef __SWITCH__
			if (presenter && !presentationOwner && presenter->renderer == this->renderer)
				presenter->needsGraphicUpdate = true;
			this->needsCursorPresentation = false;
#endif
			if (!reuseCachedFrame) this->bitmapCompletion->update_rect.clear();
			this->needsGraphicUpdate = false;
		}
	}
#ifdef KRKRZ_ENABLE_CANVAS
	else if (this->context && this->TJSNativeInstance)
	{
		this->TJSNativeInstance->StartDrawing();
		this->hasDrawn = true;
	}
#endif
}
void TVPWindowWindow::InvalidateClose()
{
	if (this->TJSNativeInstance) this->TJSNativeInstance->NotifyWindowClose();
	this->TJSNativeInstance = nullptr;
	this->SetVisible(false);
	delete this;
}
bool TVPWindowWindow::GetWindowActive()
{
	return _currentWindowWindow == this && SDL_GetWindowFlags(this->window) & SDL_WINDOW_INPUT_FOCUS;
}
void TVPWindowWindow::OnClose(CloseAction& action)
{
	action = (!this->modal_result_) ? caNone : caHide;

	if (!this->ProgramClosing || !this->TJSNativeInstance)
	{
		return;
	}
	if (!this->TJSNativeInstance->IsMainWindow())
	{
		action = caFree;
	}
	iTJSDispatch2 *obj = this->TJSNativeInstance->GetOwnerNoAddRef();
	this->TJSNativeInstance->NotifyWindowClose();
	obj->Invalidate(0, nullptr, nullptr, obj);
	this->TJSNativeInstance = nullptr;
	this->SetVisible(false);
}
bool TVPWindowWindow::OnCloseQuery()
{
	// closing actions are 3 patterns;
	// 1. closing action by the user
	// 2. "close" method
	// 3. object invalidation

	if (TVPGetBreathing())
	{
		return false;
	}

	// the default event handler will invalidate this object when an onCloseQuery
	// event reaches the handler.
	if (!this->TJSNativeInstance)
	{
		return true;
	}
	if (this->modal_result_ && this->modal_result_ != mrCancel/* mrCancel=when close button is pushed in modal window */)
	{
		return true;
	}
	iTJSDispatch2 *obj = this->TJSNativeInstance->GetOwnerNoAddRef();
	if (!obj)
	{
		return true;
	}
	tTJSVariant arg[1] = { true };
	static ttstr eventname(TJS_W("onCloseQuery"));

	if (!this->ProgramClosing)
	{
		// close action does not happen immediately
		if (this->TJSNativeInstance)
		{
			TVPPostInputEvent(new tTVPOnCloseInputEvent(this->TJSNativeInstance));
		}

		this->Closing = true; // waiting closing...
	//	TVPSystemControl->NotifyCloseClicked();
		return false;
	}
	else
	{
		this->CanCloseWork = true;
		TVPPostEvent(obj, obj, eventname, 0, TVP_EPT_IMMEDIATE, sizeof(arg)/sizeof(arg[0]), arg);
		process_events(); // for post event
		// this event happens immediately
		// and does not return until done
		return this->CanCloseWork; // CanCloseWork is set by the event handler
	}
}
void TVPWindowWindow::Close()
{
	// closing action by "close" method
	if (this->Closing)
	{
		return; // already waiting closing...
	}

	this->ProgramClosing = true;
	try
	{
		//tTVPWindow::Close();
		if (this->in_mode_)
		{
			this->modal_result_ = mrCancel;
		}
		else if (this->OnCloseQuery())
		{
			CloseAction action = caFree;
			this->OnClose(action);
			switch (action)
			{
				case caNone:
					break;
				case caHide:
					this->SetVisible(false);
					break;
				case caMinimize:
					if (this->window)
					{
						SDL_MinimizeWindow(this->window);
					}
					break;
				case caFree:
				default:
					this->isBeingDeleted = true;
					//::PostMessage(this->GetHandle(), TVP_EV_WINDOW_RELEASE, 0, 0);
					break;
			}
		}
	}
	catch (...)
	{
		this->ProgramClosing = false;
		throw;
	}
	this->ProgramClosing = false;
}
void TVPWindowWindow::OnCloseQueryCalled(bool b)
{
	// closing is allowed by onCloseQuery event handler
	if (!this->ProgramClosing)
	{
		// closing action by the user
		if (b)
		{
			if (this->in_mode_)
			{
				this->modal_result_ = 1; // when modal
			}
			else
			{
				this->SetVisible(false);  // just hide
			}

			this->Closing = false;
			if (this->TJSNativeInstance)
			{
				if (this->TJSNativeInstance->IsMainWindow())
				{
					// this is the main window
					iTJSDispatch2 *obj = this->TJSNativeInstance->GetOwnerNoAddRef();
					obj->Invalidate(0, nullptr, nullptr, obj);
				}
			}
			else
			{
				delete this;
			}
		}
		else
		{
			this->Closing = false;
		}
	}
	else
	{
		// closing action by the program
		this->CanCloseWork = b;
	}
}
void TVPWindowWindow::SetImeMode(tTVPImeMode mode)
{
	if (!this->window || mode == ::imDisable || mode == ::imClose)
	{
		this->ResetImeMode();
	}
	else if (!SDL_IsTextInputActive())
	{
		SDL_SetTextInputRect(&this->attentionPointRect);
		SDL_StartTextInput();
	}
}
void TVPWindowWindow::ResetImeMode()
{
	this->imeCompositionStr = nullptr;
	this->imeCompositionLen = 0;
	this->imeCompositionCursor = 0;
	this->imeCompositionSelection = 0;
	this->attentionPointRect.x = 0;
	this->attentionPointRect.y = 0;
	this->attentionPointRect.w = 0;
	this->attentionPointRect.h = 0;
	if (this->window && SDL_IsTextInputActive())
	{
		SDL_SetTextInputRect(&this->attentionPointRect);
		SDL_StopTextInput();
	}
}
void TVPWindowWindow::UpdateWindow(tTVPUpdateType type)
{
	if (!this->TJSNativeInstance)
	{
		return;
	}
	tTVPRect r;
#ifdef KRKRSDL2_ENABLE_ZOOM
	r.left = 0;
	r.top = 0;
	r.right = this->LayerWidth;
	r.bottom = this->LayerHeight;
#else
	r.clear();
	if (this->renderer)
	{
		SDL_RenderGetLogicalSize(this->renderer, &(r.right), &(r.bottom));
		SDL_RenderSetLogicalSize(this->renderer, r.right, r.bottom);
	}
	else if (this->window)
	{
		SDL_GetWindowSize(this->window, &(r.right), &(r.bottom));
	}
#endif
	this->TJSNativeInstance->NotifyWindowExposureToLayer(r);
	TVPDeliverWindowUpdateEvents();
}
void TVPWindowWindow::InternalKeyDown(tjs_uint16 key, tjs_uint32 shift)
{
	TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, key, shift));
}
void TVPWindowWindow::OnKeyUp(tjs_uint16 vk, int shift)
{
	TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, vk, shift));
}
void TVPWindowWindow::OnKeyPress(tjs_uint16 vk, int repeat, bool prevkeystate, bool convertkey)
{
	TVPPostInputEvent(new tTVPOnKeyPressInputEvent(this->TJSNativeInstance, vk));
}

#ifdef KRKRSDL2_ENABLE_ZOOM
//---------------------------------------------------------------------------
//! @brief	do reduction for numer over denom
static void TVPDoReductionNumerAndDenom(tjs_int &n, tjs_int &d)
{
	tjs_int a = n;
	tjs_int b = d;
	while (b)
	{
		tjs_int t = b;
		b = a % b;
		a = t;
	}
	n = n / a;
	d = d / a;
}
#endif

void TVPWindowWindow::UpdateActualZoom(void)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	if (!this->renderer)
	{
		return;
	}
#ifdef KRKRZ_ENABLE_CANVAS
	if (this->context)
	{
		return;
	}
#endif
	// determine fullscreen zoom factor and client size
	int sb_w, sb_h, zoom_d, zoom_n, output_w, output_h;
	SDL_GetRendererOutputSize(this->renderer, &output_w, &output_h);

	float layer_aspect = (float)this->GetInnerWidth() / this->GetInnerHeight();
	float output_aspect = (float)output_w / output_h;

	// 0=letterbox, 1=crop
	int scale_policy = 0;
	SDL_Rect viewport;
	if (SDL_fabs(layer_aspect - output_aspect) < 0.0001)
	{
		zoom_n = 1;
		zoom_d = 1;
		viewport.x = 0;
		viewport.y = 0;
		viewport.w = this->GetInnerWidth();
		viewport.h = this->GetInnerHeight();
	}
	else if (layer_aspect > output_aspect)
	{
		if (scale_policy == 1)
		{
			// Crop left and right
			zoom_n = output_h;
			zoom_d = this->GetInnerHeight();
			TVPDoReductionNumerAndDenom(zoom_n, zoom_d);
			viewport.y = 0;
			viewport.h = output_h;
			viewport.w = MulDiv(this->GetInnerWidth(), zoom_n, zoom_d);
			viewport.x = (output_w - viewport.w) / 2;
		}
		else
		{
			// Top and bottom black bars (letterbox)
			zoom_n = output_w;
			zoom_d = this->GetInnerWidth();
			TVPDoReductionNumerAndDenom(zoom_n, zoom_d);
			viewport.x = 0;
			viewport.w = output_w;
			viewport.h = MulDiv(this->GetInnerHeight(), zoom_n, zoom_d);
			viewport.y = (output_h - viewport.h) / 2;
		}
	}
	else
	{
		if (scale_policy == 1)
		{
			// Crop top and bottom
			zoom_n = output_w;
			zoom_d = this->GetInnerWidth();
			TVPDoReductionNumerAndDenom(zoom_n, zoom_d);
			viewport.x = 0;
			viewport.w = output_w;
			viewport.h = MulDiv(this->GetInnerHeight(), zoom_n, zoom_d);
			viewport.y = (output_h - viewport.h) / 2;
		}
		else
		{
			// Left and right black bars (letterbox)
			zoom_n = output_h;
			zoom_d = this->GetInnerHeight();
			TVPDoReductionNumerAndDenom(zoom_n, zoom_d);
			viewport.y = 0;
			viewport.h = output_h;
			viewport.w = MulDiv(this->GetInnerWidth(), zoom_n, zoom_d);
			viewport.x = (output_w - viewport.w) / 2;
		}
	}
	this->FullScreenDestRect.set_size(viewport.w, viewport.h);
	this->FullScreenDestRect.set_offsets(viewport.x, viewport.y);

	this->ActualZoomNumer = zoom_n;
	this->ActualZoomDenom = zoom_d;
	this->SetDrawDeviceDestRect();
#endif
}

void TVPWindowWindow::SetDrawDeviceDestRect(void)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	tTVPRect destrect;
	tjs_int w = MulDiv(this->GetInnerWidth(),  this->ActualZoomNumer, this->ActualZoomDenom);
	tjs_int h = MulDiv(this->GetInnerHeight(), this->ActualZoomNumer, this->ActualZoomDenom);
	if (w < 1)
	{
		w = 1;
	}
	if (h < 1)
	{
		h = 1;
	}
	{
		destrect.left = this->FullScreenDestRect.left;
		destrect.top = this->FullScreenDestRect.top;
		destrect.right = destrect.left + w;
		destrect.bottom = destrect.top + h;
	}

	if (this->LastSentDrawDeviceDestRect != destrect)
	{
		this->LastSentDrawDeviceDestRect = destrect;
		this->UpdateWindow(utNormal);
	}
#endif
}

void TVPWindowWindow::SetZoom(tjs_int numer, tjs_int denom, bool set_logical)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	bool ischanged = false;
	// set layer zooming factor;
	// the zooming factor is passed in numerator/denoiminator style.
	// we must find GCM to optimize numer/denium via Euclidean algorithm.
	TVPDoReductionNumerAndDenom(numer, denom);
	if (set_logical)
	{
		if (this->ZoomNumer != numer || this->ZoomDenom != denom)
		{
			ischanged = true;
		}
		this->ZoomNumer = numer;
		this->ZoomDenom = denom;
	}
	this->UpdateActualZoom();
#endif
}

void TVPWindowWindow::SetZoomNumer(tjs_int n)
{
	this->SetZoom(n, this->GetZoomDenom());
}

tjs_int TVPWindowWindow::GetZoomNumer() const
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	return this->ZoomNumer;
#else
	return 1;
#endif
}

void TVPWindowWindow::SetZoomDenom(tjs_int d)
{
	this->SetZoom(this->GetZoomNumer(), d);
}

tjs_int TVPWindowWindow::GetZoomDenom() const
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	return this->ZoomDenom;
#else
	return 1;
#endif
}

void TVPWindowWindow::SetInnerWidth(tjs_int v)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	this->SetInnerSize(v, this->GetInnerHeight());
#else
	this->SetWidth(v);
#endif
}

void TVPWindowWindow::SetInnerHeight(tjs_int v)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	this->SetInnerSize(this->GetInnerWidth(), v);
#else
	this->SetHeight(v);
#endif
}

void TVPWindowWindow::SetInnerSize(tjs_int w, tjs_int h)
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	this->InnerWidth = w;
	this->InnerHeight = h;
	this->UpdateActualZoom();
#endif
	this->SetSize(w, h);
}

void TVPWindowWindow::NoteDeclaredClientSize(tjs_int w, tjs_int h)
{
	// Only a game's own declaration matters; the engine calls the setters
	// during window setup with the launcher's size, which is then replaced by
	// the paint box NoticeSrcResize reports.  First script-driven call wins so
	// the value cannot be shadowed by a later engine-side resize.
	if(w <= 0 || h <= 0) return;
	if(this->declaredClientW == w && this->declaredClientH == h) return;
	this->declaredClientW = w;
	this->declaredClientH = h;
#ifdef __SWITCH__
	// Previously hidden rows may become visible with the new declared size.
	this->InvalidateFullSurface();
#endif
	KRKRNS_LOG("[win] game declared client %dx%d (paintBox will follow)", (int)w, (int)h);
}

tjs_int TVPWindowWindow::GetInnerWidth()
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	return this->InnerWidth;
#else
	return this->GetWidth();
#endif
}

tjs_int TVPWindowWindow::GetInnerHeight()
{
#ifdef KRKRSDL2_ENABLE_ZOOM
	return this->InnerHeight;
#else
	return this->GetHeight();
#endif
}

#ifdef _WIN32
void TVPWindowWindow::RegisterWindowMessageReceiver(tTVPWMRRegMode mode, void *proc, const void *userdata)
{
	switch (mode)
	{
		case wrmRegister:
		case wrmUnregister:
		{
			tjs_int count = this->WindowMessageReceivers.GetCount();
			tjs_int i;
			for (i = 0; i < count; i += 1)
			{
				tTVPMessageReceiverRecord *item = this->WindowMessageReceivers[i];
				if (!item)
				{
					continue;
				}
				if ((void*)item->Proc == proc)
				{
					if (mode == wrmRegister)
					{
						break; // have already registered
					}
					if (mode == wrmUnregister)
					{
						// found
						this->WindowMessageReceivers.Remove(i);
						delete item;
					}
				}
			}
			if (mode == wrmRegister)
			{
				if (i == count)
				{
					// not have registered
					tTVPMessageReceiverRecord *item = new tTVPMessageReceiverRecord();
					item->Proc = (tTVPWindowMessageReceiver)proc;
					item->UserData = userdata;
					this->WindowMessageReceivers.Add(item);
				}
			}
			if (mode == wrmUnregister)
			{
				this->WindowMessageReceivers.Compact();
			}
			break;
		}
		default:
			break;
	}
}

bool TVPWindowWindow::InternalDeliverMessageToReceiver(tTVPWindowMessage &msg)
{
	if (!this->WindowMessageReceivers.GetCount() || !this->TJSNativeInstance)
	{
		return false;
	}
#ifdef KRKRSDL2_ENABLE_PLUGINS
	if (TVPPluginUnloadedAtSystemExit)
	{
		return false;
	}
#endif

	tObjectListSafeLockHolder<tTVPMessageReceiverRecord> holder(this->WindowMessageReceivers);
	tjs_int count = this->WindowMessageReceivers.GetSafeLockedObjectCount();

	bool block = false;
	for (tjs_int i = 0; i < count; i += 1)
	{
		tTVPMessageReceiverRecord *item = this->WindowMessageReceivers.GetSafeLockedObjectAt(i);
		if (!item)
		{
			continue;
		}
		bool b = item->Deliver(&msg);
		block = block || b;
	}
	return block;
}

HWND TVPWindowWindow::GetHandle() const
{
	SDL_SysWMinfo syswminfo;
	SDL_VERSION(&syswminfo.version);
	return SDL_GetWindowWMInfo(this->window, &syswminfo) ? syswminfo.info.win.window : nullptr;
}
#endif

bool TVPWindowWindow::should_try_parent_window(SDL_Event event)
{
	bool tryParentWindow = false;
	if (this->window && this->_prevWindow)
	{
		uint32_t windowID = SDL_GetWindowID(this->window);
		switch (event.type)
		{
			case SDL_DROPFILE:
			case SDL_DROPTEXT:
			case SDL_DROPBEGIN:
			case SDL_DROPCOMPLETE:
				tryParentWindow = event.drop.windowID != windowID;
				break;
			case SDL_KEYDOWN:
			case SDL_KEYUP:
				tryParentWindow = event.key.windowID != windowID;
				break;
			case SDL_MOUSEMOTION:
				tryParentWindow = event.motion.windowID != windowID;
				break;
			case SDL_MOUSEBUTTONDOWN:
			case SDL_MOUSEBUTTONUP:
				tryParentWindow = event.button.windowID != windowID;
				break;
			case SDL_MOUSEWHEEL:
				tryParentWindow = event.wheel.windowID != windowID;
				break;
			case SDL_TEXTEDITING:
				tryParentWindow = event.edit.windowID != windowID;
				break;
			case SDL_TEXTINPUT:
				tryParentWindow = event.text.windowID != windowID;
				break;
			case SDL_WINDOWEVENT:
				tryParentWindow = event.window.windowID != windowID;
				break;
			default:
				break;
		}
	}
	return tryParentWindow;
}

void TVPWindowWindow::window_receive_event(SDL_Event event)
{
	if (this->isBeingDeleted)
	{
		delete this;
		return;
	}
	if (this->should_try_parent_window(event))
	{
		if (!this->in_mode_)
		{
			this->_prevWindow->window_receive_event(event);
		}
		return;
	}
	if (this->window && this->hasDrawn)
	{
		tjs_uint32 s = TVP_TShiftState_To_uint32(GetShiftState());
		s |= GetMouseButtonState();
		if (this->TJSNativeInstance->CanDeliverEvents())
		{
			switch (event.type)
			{
				case SDL_TEXTINPUT:
				case SDL_TEXTEDITING:
				{
					if (!SDL_IsTextInputActive())
					{
						return;
					}
					// TODO: figure out vertical edit
					for (size_t i = 0; i < this->imeCompositionSelection; i += 1)
					{
						TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_LEFT, TVP_SS_SHIFT));
						TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_LEFT, TVP_SS_SHIFT));
#if 0
						TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_DOWN, TVP_SS_SHIFT));
						TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_DOWN, TVP_SS_SHIFT));
#endif
					}
					for (size_t i = 0; i < this->imeCompositionLen - this->imeCompositionCursor; i += 1)
					{
						TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_RIGHT, 0));
						TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_RIGHT, 0));
#if 0
						TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_DOWN, 0));
						TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_DOWN, 0));
#endif
					}
					for (size_t i = 0; i < this->imeCompositionLen; i += 1)
					{
						TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_BACK, 0));
						TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_BACK, 0));
					}
					switch (event.type)
					{
						case SDL_TEXTINPUT:
							this->imeCompositionStr = event.text.text;
							this->imeCompositionCursor = 0;
							this->imeCompositionSelection = 0;
							break;
						case SDL_TEXTEDITING:
							this->imeCompositionStr = event.edit.text;
							this->imeCompositionCursor = event.edit.start;
							this->imeCompositionSelection = event.edit.length;
							break;
					}
					size_t buffer_len = TVPUtf8ToWideCharString((const char*)(this->imeCompositionStr), nullptr);
					if (buffer_len == (size_t)-1)
					{
						return;
					}
					if (buffer_len)
					{
						this->imeCompositionLen = buffer_len;
						tjs_char *buffer = new tjs_char[buffer_len + 1];
						TVPUtf8ToWideCharString((const char*)(this->imeCompositionStr), buffer);
						for (size_t i = 0; i < buffer_len; i += 1)
						{
							TVPPostInputEvent(new tTVPOnKeyPressInputEvent(this->TJSNativeInstance, buffer[i]));
						}
						delete[] buffer;
					}
					else
					{
						this->imeCompositionStr = nullptr;
						this->imeCompositionLen = 0;
						this->imeCompositionCursor = 0;
						this->imeCompositionSelection = 0;
					}
					if (event.type == SDL_TEXTEDITING)
					{
						for (size_t i = 0; i < this->imeCompositionLen - this->imeCompositionCursor; i += 1)
						{
							TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_LEFT, 0));
							TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_LEFT, 0));
#if 0
							TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_UP, 0));
							TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_UP, 0));
#endif
						}
						for (size_t i = 0; i < this->imeCompositionSelection; i += 1)
						{
							TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_RIGHT, TVP_SS_SHIFT));
							TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_RIGHT, TVP_SS_SHIFT));
#if 0
							TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, VK_DOWN, TVP_SS_SHIFT));
							TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, VK_DOWN, TVP_SS_SHIFT));
#endif
						}
					}
					if (event.type == SDL_TEXTINPUT)
					{
						this->imeCompositionStr = nullptr;
						this->imeCompositionLen = 0;
					}
					return;
				}
				case SDL_DROPBEGIN:
				{
					if (!this->fileDropArray)
					{
						this->fileDropArray = TJSCreateArrayObject();
					}
					return;
				}
				case SDL_DROPCOMPLETE:
				{
					if (this->fileDropArray)
					{
						tTJSVariant arg(this->fileDropArray, this->fileDropArray);
						TVPPostInputEvent(new tTVPOnFileDropInputEvent(this->TJSNativeInstance, arg));
						this->fileDropArray->Release();
						this->fileDropArray = nullptr;
						this->fileDropArrayCount = 0;
					}
					return;
				}
				case SDL_DROPFILE:
				case SDL_DROPTEXT:
				{
					if (event.drop.file)
					{
						std::string f_utf8 = event.drop.file;
						tjs_string f_utf16;
						TVPUtf8ToUtf16(f_utf16, f_utf8);
						SDL_free(event.drop.file);
						if (TVPIsExistentStorageNoSearch(f_utf16))
						{
							tTJSVariant val = TVPNormalizeStorageName(ttstr(f_utf16));
							if (this->fileDropArray)
							{
								this->fileDropArray->PropSetByNum(TJS_MEMBERENSURE|TJS_IGNOREPROP, this->fileDropArrayCount, &val, this->fileDropArray);
								this->fileDropArrayCount += 1;
							}
							else
							{
								iTJSDispatch2 *file_drop_array_single = TJSCreateArrayObject();
								file_drop_array_single->PropSetByNum(TJS_MEMBERENSURE|TJS_IGNOREPROP, 0, &val, file_drop_array_single);
								{
									tTJSVariant arg(file_drop_array_single, file_drop_array_single);
									TVPPostInputEvent(new tTVPOnFileDropInputEvent(this->TJSNativeInstance, arg));
								}
								file_drop_array_single->Release();
							}
						}
					}
					return;
				}
				case SDL_WINDOWEVENT:
				{
					switch (event.window.event)
					{
						case SDL_WINDOWEVENT_EXPOSED:
						{
							this->UpdateWindow(utNormal);
							return;
						}
						case SDL_WINDOWEVENT_MINIMIZED:
						case SDL_WINDOWEVENT_MAXIMIZED:
						case SDL_WINDOWEVENT_RESTORED:
						case SDL_WINDOWEVENT_RESIZED:
						case SDL_WINDOWEVENT_SIZE_CHANGED:
						{
#ifdef KRKRSDL2_ENABLE_ZOOM
							this->UpdateActualZoom();
#else
							this->UpdateWindow(utNormal);
#endif
							TVPPostInputEvent(new tTVPOnResizeInputEvent(this->TJSNativeInstance), TVP_EPT_REMOVE_POST);
							return;
						}
						case SDL_WINDOWEVENT_ENTER:
						{
							TVPPostInputEvent(new tTVPOnMouseEnterInputEvent(this->TJSNativeInstance));
							return;
						}
						case SDL_WINDOWEVENT_LEAVE:
						{
							TVPPostInputEvent(new tTVPOnMouseOutOfWindowInputEvent(this->TJSNativeInstance));
							TVPPostInputEvent(new tTVPOnMouseLeaveInputEvent(this->TJSNativeInstance));
							return;
						}
						case SDL_WINDOWEVENT_FOCUS_GAINED:
						case SDL_WINDOWEVENT_FOCUS_LOST:
						{
							TVPPostInputEvent(new tTVPOnWindowActivateEvent(this->TJSNativeInstance, event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED), TVP_EPT_REMOVE_POST);
							return;
						}
						case SDL_WINDOWEVENT_CLOSE:
						{
							TVPPostInputEvent(new tTVPOnCloseInputEvent(this->TJSNativeInstance));
							return;
						}
						default:
						{
							return;
						}
					}
				}
				case SDL_QUIT:
				{
					TVPPostInputEvent(new tTVPOnCloseInputEvent(this->TJSNativeInstance));
					return;
				}
				default:
				{
#if !(defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__))
					this->window_receive_event_input(event);
#endif
					return;
				}
			}
		}
	}
}

bool TVPWindowWindow::window_receive_event_input(SDL_Event event)
{
	if (this->isBeingDeleted)
	{
		delete this;
		return false;
	}
	// A pointer that jumps delivers its position and the click together: a
	// touchscreen tap, an emulated mouse, and the pad's virtual cursor all work
	// that way.  KAG's dialogs answer a click with the hit test of their last
	// per-frame pass, so such a click is judged by wherever the cursor used to
	// be -- a check dialog parks the cursor on "No", which is how clicking "Yes"
	// ended up answering no and no save was ever deleted.  Hold the click back
	// until the game has had a frame with the new position; a click that lands
	// where the cursor already was (an ordinary mouse) stays immediate.
	const bool isPointerButton = (event.type == SDL_MOUSEBUTTONDOWN || event.type == SDL_MOUSEBUTTONUP);
#ifdef __SWITCH__
	if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT &&
		!this->redispatchingPointer && krkrsdl2_perf_enabled())
	{
		// A fresh press supersedes an idle one with no presentation. This
		// local event copy also carries the timestamp through deferral.
		krkrnsPress.pending = false;
		if (!event.button.timestamp) event.button.timestamp = SDL_GetTicks();
	}
#endif
	if (isPointerButton)
	{
		// Probe: a click that does nothing is the hardest thing to read from a
		// log, so record the position the game's per-frame logic has seen
		// (frameStartMouse*) next to the one the click carries.
		KRKRNS_LOG("[click] %s btn=%d pos=(%d,%d) gameCursor=(%d,%d)",
			event.type == SDL_MOUSEBUTTONDOWN ? "down" : "up", (int)event.button.button,
			(int)event.button.x, (int)event.button.y,
			(int)this->frameStartMouseX, (int)this->frameStartMouseY);
	}
	// Marker sdmc:/switch/KRKR-ns/no-click-delay.txt disables the delay, so the
	// behaviour can be told apart from a game's own problem in one run.
	static const bool clickDelayDisabled =
		TVPIsExistentStorage(ttstr(TJS_W("sdmc:/switch/KRKR-ns/no-click-delay.txt")));
	const auto buttonTick = isPointerButton ? SDL_GetTicks() : 0u;
	if (!clickDelayDisabled && !this->redispatchingPointer && isPointerButton &&
		(!this->deferredPointerButtons.empty() ||
		 this->pointerDelay.holdingRelease(buttonTick) ||
		 event.button.x != this->frameStartMouseX || event.button.y != this->frameStartMouseY))
	{
		this->lastMouseX = event.button.x;
		this->lastMouseY = event.button.y;
		this->TranslateWindowToDrawArea(this->lastMouseX, this->lastMouseY);
		this->deferredPointerButtons.push_back(event);
		if (this->deferredPointerButtons.size() == 1)
		{
			if (!this->pointerDelay.holdingRelease(buttonTick))
			{
				// Only advance an isolated game press. A trace probe also reads
				// the cursor, so it cannot establish that the game polled it.
				bool eligible = false;
#ifdef __SWITCH__
				extern bool krkrsdl2_game_mode;
				eligible = krkrsdl2_game_mode && this == _currentWindowWindow &&
					event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT &&
					!this->hostWindow && !this->in_mode_ && !this->hosted_modal_child() &&
					!krkrsdl2_cursor_trace_enabled();
#endif
				this->pointerDelay.begin(buttonTick, this->lastMouseX, this->lastMouseY, eligible);
			}
		}
		else this->pointerDelay.cancelFastPath();
		return true;
	}
#ifdef __SWITCH__
	// A hosted secondary window shares the host's SDL window, so the event
	// coordinates arrive in the host's logical (paint box) space.  Move them
	// into this window's own space, which is where its layers are laid out.
	// Keys carry no coordinates and pass through unchanged.
	if (this->hostWindow && this->hostDst.w > 0)
	{
		switch (event.type)
		{
			case SDL_MOUSEMOTION:
				event.motion.x -= this->hostDst.x;
				event.motion.y -= this->hostDst.y;
				break;
			case SDL_MOUSEBUTTONDOWN:
			case SDL_MOUSEBUTTONUP:
				event.button.x -= this->hostDst.x;
				event.button.y -= this->hostDst.y;
				break;
			default:
				break;
		}
	}
#endif
	if (this->should_try_parent_window(event))
	{
		if (!this->in_mode_)
		{
			return this->_prevWindow->window_receive_event_input(event);
		}
		return false;
	}
	if (this->window && this->hasDrawn)
	{
#ifdef __SWITCH__
		if (isPointerButton && event.button.which == SwitchPadMouseId && switchPad.window == this)
		{
			const Uint32 button = SDL_BUTTON(event.button.button);
			if (event.type == SDL_MOUSEBUTTONDOWN) switchPad.mouseButtons |= button;
			else switchPad.mouseButtons &= ~button;
		}
#endif
		tjs_uint32 s = TVP_TShiftState_To_uint32(GetShiftState());
		s |= GetMouseButtonState();
		if (this->TJSNativeInstance->CanDeliverEvents())
		{
			switch (event.type)
			{
				case SDL_MOUSEMOTION:
				{
					this->RestoreMouseCursor();
					this->lastMouseX = event.motion.x;
					this->lastMouseY = event.motion.y;
					this->TranslateWindowToDrawArea(this->lastMouseX, this->lastMouseY);
					TVPPostInputEvent(new tTVPOnMouseMoveInputEvent(this->TJSNativeInstance, this->lastMouseX, this->lastMouseY, s));
					return true;
				}
				case SDL_MOUSEBUTTONDOWN:
				case SDL_MOUSEBUTTONUP:
				{
					if (SDL_IsTextInputActive() && this->imeCompositionStr)
					{
						return false;
					}
					tTVPMouseButton btn;
					bool hasbtn = true;
					switch (event.button.button)
					{
						case SDL_BUTTON_RIGHT:
							btn = tTVPMouseButton::mbRight;
							break;
						case SDL_BUTTON_MIDDLE:
							btn = tTVPMouseButton::mbMiddle;
							break;
						case SDL_BUTTON_LEFT:
							btn = tTVPMouseButton::mbLeft;
							break;
						case SDL_BUTTON_X1:
							btn = tTVPMouseButton::mbX1;
							break;
						case SDL_BUTTON_X2:
							btn = tTVPMouseButton::mbX2;
							break;
						default:
							hasbtn = false;
							break;
					}
					if (hasbtn)
					{
						this->lastMouseX = event.button.x;
						this->lastMouseY = event.button.y;
						this->TranslateWindowToDrawArea(this->lastMouseX, this->lastMouseY);
						TVPPostInputEvent(new tTVPOnMouseMoveInputEvent(this->TJSNativeInstance, this->lastMouseX, this->lastMouseY, s));
						switch (event.type)
						{
							case SDL_MOUSEBUTTONDOWN:
#ifdef __SWITCH__
								// SDL can dispatch both a finger press and its synthesized mouse press.
								if (event.button.which != SDL_TOUCH_MOUSEID)
									this->TJSNativeInstance->NotePointerInput();
#endif
								TVPPostInputEvent(new tTVPOnMouseDownInputEvent(this->TJSNativeInstance, this->lastMouseX, this->lastMouseY, btn, s));
#ifdef __SWITCH__
								if (event.button.button == SDL_BUTTON_LEFT && krkrsdl2_perf_enabled())
									krkrnsPress = {true, this->redispatchingPointer, false,
										event.button.timestamp, SDL_GetTicks(), krkrns_content_frame_counter_value};
#endif
								break;
							case SDL_MOUSEBUTTONUP:
#ifdef __SWITCH__
								if (event.button.button == SDL_BUTTON_LEFT && krkrnsPress.pending)
									krkrnsPress.released = true;
								// A pad right click should only reach the game's right-button handler.
								if (event.button.which == SwitchPadMouseId && event.button.button == SDL_BUTTON_RIGHT)
								{
									TVPPostInputEvent(new tTVPOnMouseUpInputEvent(this->TJSNativeInstance, this->lastMouseX, this->lastMouseY, btn, s));
									break;
								}
#endif
								if (event.button.clicks >= 2)
								{
									TVPPostInputEvent(new tTVPOnDoubleClickInputEvent(this->TJSNativeInstance, this->lastMouseX, this->lastMouseY));
								}
								else
								{
									TVPPostInputEvent(new tTVPOnClickInputEvent(this->TJSNativeInstance, this->lastMouseX, this->lastMouseY));
								}
								TVPPostInputEvent(new tTVPOnMouseUpInputEvent(this->TJSNativeInstance, this->lastMouseX, this->lastMouseY, btn, s));
								break;
						}
						return true;
					}
					return false;
				}
				case SDL_MOUSEWHEEL:
				{
					this->TranslateWindowToDrawArea(this->lastMouseX, this->lastMouseY);
					TVPPostInputEvent(new tTVPOnMouseWheelInputEvent(this->TJSNativeInstance, event.wheel.x, event.wheel.y, this->lastMouseX, this->lastMouseY));
					return true;
				}
				case SDL_FINGERMOTION:
				{
					TVPPostInputEvent(new tTVPOnTouchMoveInputEvent(this->TJSNativeInstance, event.tfinger.x, event.tfinger.y, 1, 1, event.tfinger.fingerId));
					return true;
				}
				case SDL_FINGERDOWN:
				case SDL_FINGERUP:
				{
					switch (event.tfinger.type)
					{
						case SDL_FINGERDOWN:
#ifdef __SWITCH__
							if (event.tfinger.touchId != SDL_MOUSE_TOUCHID)
								this->TJSNativeInstance->NotePointerInput();
#endif
							TVPPostInputEvent(new tTVPOnTouchDownInputEvent(this->TJSNativeInstance, event.tfinger.x, event.tfinger.y, 1, 1, event.tfinger.fingerId));
							break;
						case SDL_FINGERUP:
							TVPPostInputEvent(new tTVPOnTouchUpInputEvent(this->TJSNativeInstance, event.tfinger.x, event.tfinger.y, 1, 1, event.tfinger.fingerId));
							break;
					}
					return true;
				}
				case SDL_MULTIGESTURE:
				{
#ifdef __SWITCH__
					this->TJSNativeInstance->NotePointerInput();
#endif
					TVPPostInputEvent(new tTVPOnTouchScalingInputEvent(this->TJSNativeInstance, 0, event.mgesture.dDist, event.mgesture.x, event.mgesture.y, 0));
					TVPPostInputEvent(new tTVPOnTouchRotateInputEvent(this->TJSNativeInstance, 0, event.mgesture.dTheta, event.mgesture.dDist, event.mgesture.x, event.mgesture.y, 0));
					return true;
				}
#ifndef __SWITCH__
				case SDL_CONTROLLERBUTTONDOWN:
				case SDL_CONTROLLERBUTTONUP:
				{
					switch (event.cbutton.state)
					{
						case SDL_PRESSED:
							TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, sdl_gamecontrollerbutton_to_vk_key(event.cbutton.button), s));
							break;
						case SDL_RELEASED:
							if (!SDL_IsTextInputActive())
							{
								TVPPostInputEvent(new tTVPOnKeyPressInputEvent(this->TJSNativeInstance, sdl_gamecontrollerbutton_to_vk_key(event.cbutton.button)));
							}
							TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, sdl_gamecontrollerbutton_to_vk_key(event.cbutton.button), s));
							break;
					}
					return true;
				}
#endif
				case SDL_KEYDOWN:
				{
					if (SDL_IsTextInputActive())
					{
						if (this->imeCompositionStr)
						{
							return false;
						}
					}
					if (event.key.repeat)
					{
						s |= TVP_SS_REPEAT;
					}
					tjs_uint unified_vk_key = 0;
					switch (event.key.keysym.sym)
					{
						case SDLK_LSHIFT:
						case SDLK_RSHIFT:
							unified_vk_key = VK_SHIFT;
							break;
						case SDLK_LCTRL:
						case SDLK_RCTRL:
							unified_vk_key = VK_CONTROL;
							break;
						case SDLK_LALT:
						case SDLK_RALT:
							unified_vk_key = VK_MENU;
							break;
					}
					TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, sdl_key_to_vk_key(event.key.keysym.sym), s));
					if (unified_vk_key)
					{
						TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, unified_vk_key, s));
					}
					SDL_SetTextInputRect(&this->attentionPointRect);
					return true;
				}
				case SDL_KEYUP:
				{
					if (SDL_IsTextInputActive())
					{
						if (this->imeCompositionStr)
						{
							return false;
						}
					}
					tjs_uint unified_vk_key = 0;
					switch (event.key.keysym.sym)
					{
						case SDLK_LSHIFT:
						case SDLK_RSHIFT:
							unified_vk_key = VK_SHIFT;
							break;
						case SDLK_LCTRL:
						case SDLK_RCTRL:
							unified_vk_key = VK_CONTROL;
							break;
						case SDLK_LALT:
						case SDLK_RALT:
							unified_vk_key = VK_MENU;
							break;
					}
					if (!SDL_IsTextInputActive())
					{
						TVPPostInputEvent(new tTVPOnKeyPressInputEvent(this->TJSNativeInstance, sdl_key_to_vk_key(event.key.keysym.sym)));
						if (unified_vk_key)
						{
							TVPPostInputEvent(new tTVPOnKeyPressInputEvent(this->TJSNativeInstance, unified_vk_key));
						}
					}
					TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, sdl_key_to_vk_key(event.key.keysym.sym), s));
					if (unified_vk_key)
					{
						TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, unified_vk_key, s));
					}
					SDL_SetTextInputRect(&this->attentionPointRect);
					return true;
				}
				default:
				{
					return false;
				}
			}
		}
	}
	return false;
}


namespace
{
// Look up the helper in the current engine on every call.  A cached closure
// would retain the previous game's Window and Layer objects across a restart.
struct tKRKRNSMenuGlobal
{
	iTJSDispatch2 *dispatch = TVPGetScriptDispatch();
	~tKRKRNSMenuGlobal() { if (dispatch) dispatch->Release(); }
};

bool krkrns_menu_is_active()
{
	tKRKRNSMenuGlobal global;
	if (!global.dispatch) return false;
	tTJSVariant active;
	return TJS_SUCCEEDED(global.dispatch->PropGet(0,
		TJS_W("__krkrnsMenuActive"), nullptr, &active, global.dispatch)) &&
		active.operator bool();
}

bool krkrns_menu_call(const tjs_char *name, tjs_int count, tTJSVariant **args)
{
	tKRKRNSMenuGlobal global;
	if (!global.dispatch) return false;
	tTJSVariant callback;
	if (TJS_FAILED(global.dispatch->PropGet(0, name, nullptr, &callback, global.dispatch)) ||
		callback.Type() != tvtObject || !callback.AsObjectNoAddRef())
		return false;
	tTJSVariant result;
	return TJS_SUCCEEDED(callback.AsObjectClosureNoAddRef().FuncCall(0,
		nullptr, nullptr, &result, count, args, global.dispatch)) && result.operator bool();
}
}

#ifdef __SWITCH__
void TVPWindowWindow::switch_launcher_pad_key(tjs_uint key)
{
	// Launcher's buttons have their own pressed animation and use both edges.
	TVPPostInputEvent(new tTVPOnKeyDownInputEvent(this->TJSNativeInstance, key, 0));
	TVPPostInputEvent(new tTVPOnKeyPressInputEvent(this->TJSNativeInstance, key));
	TVPPostInputEvent(new tTVPOnKeyUpInputEvent(this->TJSNativeInstance, key, 0));
}

void TVPWindowWindow::switch_gamepad_key(SDL_Scancode key)
{
	SDL_Event event{};
	event.type = SDL_KEYDOWN;
	event.key.state = SDL_PRESSED;
	event.key.keysym.scancode = key;
	event.key.keysym.sym = SDL_GetKeyFromScancode(key);
	event.key.keysym.mod = static_cast<Uint16>(SDL_GetModState());
	g_krkrns_prof.gp_push_key += 2;
	krkrsdl2_perf_input();
	if (this->consume_menu_input(event))
	{
		krkrns_menu_consumed_keys.erase(event.key.keysym.sym);
		return;
	}
	this->window_receive_event_input(event);
	event.type = SDL_KEYUP;
	event.key.state = SDL_RELEASED;
	this->window_receive_event_input(event);
}

static void switch_menu_pad_key(SDL_Keycode key)
{
	if (!krkrns_menu_is_active()) return;
	tTJSVariant kind(TJS_W("keyDown")), value(static_cast<tjs_int>(key)), zero(0);
	tTJSVariant *args[] = { &kind, &value, &zero, &zero };
	krkrns_menu_call(TJS_W("__krkrnsMenuInput"), 4, args);
}

static void switch_pad_set_skip(tTJSNI_Window *window, bool held)
{
	if (switchPad.skipHeld == held) return;
	switchPad.skipHeld = held;
	if (!window) return;
	for (const auto key : {VK_LCONTROL, VK_CONTROL})
	{
		if (held)
			TVPPostInputEvent(new tTVPOnKeyDownInputEvent(window, key, TVP_SS_CTRL));
		else
			TVPPostInputEvent(new tTVPOnKeyUpInputEvent(window, key, 0));
	}
}

void TVPWindowWindow::switch_cancel_gamepad_input(gp::Buttons buttons)
{
	if (switchPad.mode != GamepadMode::Game) return;
	if (buttons & gp::Skip) switch_pad_set_skip(this->TJSNativeInstance, false);
	Uint32 mouse = 0;
	if (buttons & gp::A) mouse |= SDL_BUTTON(SDL_BUTTON_LEFT);
	if (buttons & gp::B) mouse |= SDL_BUTTON(SDL_BUTTON_RIGHT);
	if (!mouse) return;
	auto &deferred = this->deferredPointerButtons;
	deferred.erase(std::remove_if(deferred.begin(), deferred.end(), [mouse](const SDL_Event &event) {
		return event.button.which == SwitchPadMouseId && (mouse & SDL_BUTTON(event.button.button));
	}), deferred.end());
	if (deferred.empty()) this->pointerDelay = {};
	// A regular mouse-up also generates a click in the engine. Release the
	// capture directly when a controller disappears or focus changes.
	if (switchPad.mouseButtons & mouse)
	{
		switchPad.mouseButtons &= ~mouse;
		if (this->TJSNativeInstance) this->TJSNativeInstance->PostReleaseCaptureEvent();
	}
}

static bool switch_is_snap_button(tTJSNI_BaseLayer &layer)
{
	// KAG buttons expose a hand cursor, focus, or their ButtonLayer class.
	// Check class metadata directly so discovery does not dispatch TJS events.
	auto *owner = layer.GetOwnerNoAddRef();
	if (!owner) return false;
	const bool marked = layer.GetCursor() == -21 || // crHandPoint
		(layer.GetFocusable() && layer.GetJoinFocusChain());
	bool button = false;
	for (tjs_uint i = 0; ; ++i)
	{
		tTJSVariant value;
		if (TJS_FAILED(owner->ClassInstanceInfo(TJS_CII_GET, i, &value))) break;
		const ttstr type = value;
		if (type == TJS_W("EditLayer") || type == TJS_W("SliderLayer") ||
			type == TJS_W("ScrollBarLayer"))
			return false;
		button = button || type == TJS_W("ButtonLayer") || type == TJS_W("CheckBoxLayer") ||
			type == TJS_W("RadioButtonLayer");
	}
	return marked || button;
}

bool TVPWindowWindow::switch_update_gamepad_snap(const SDL_Rect &bounds, gp::Stick velocity)
{
	auto &snap = switchPad.snap;
	const float scale = std::min(bounds.w, bounds.h) / 720.0f;
	if (!snap.Advance(switchPad.intendedCursor, velocity, scale)) return true;
	if (!SDL_TICKS_PASSED(switchPad.tick, switchPad.snapCheckDue)) return true;
	switchPad.snapCheckDue = switchPad.tick + 24;

	auto *device = dynamic_cast<tTVPDrawDevice *>(this->TJSNativeInstance->GetDrawDevice());
	auto *primary = device ? device->GetPrimaryLayer() : nullptr;
	const bool checkingHeld = snap.held.id != nullptr;
	const auto cancel = [&] { snap.held = {}; return true; };
	if (!primary) return cancel();
	const int width = primary->GetRect().get_width(), height = primary->GetRect().get_height();
	int left = 0, top = 0, right = width, bottom = height;
	if (width <= 0 || height <= 0 || !device->TransformFromPrimaryLayerManager(right, bottom))
		return cancel();
	this->TranslateDrawAreaToWindow(left, top);
	this->TranslateDrawAreaToWindow(right, bottom);
	if (this->hostWindow && this->hostDst.w > 0)
	{
		left += this->hostDst.x;
		right += this->hostDst.x;
		top += this->hostDst.y;
		bottom += this->hostDst.y;
	}
	int winLeft, winTop, winRight, winBottom;
	SDL_RenderLogicalToWindow(this->renderer, left, top, &winLeft, &winTop);
	SDL_RenderLogicalToWindow(this->renderer, right, bottom, &winRight, &winBottom);
	if (winLeft >= winRight || winTop >= winBottom) return cancel();
	const float sx = float(winRight - winLeft) / width, sy = float(winBottom - winTop) / height;
	const auto toWindow = [&](int x, int y) -> gp::Stick {
		return {winLeft + x * sx, winTop + y * sy};
	};
	const float margin = gp::CursorSnap::Margin * scale;
	const auto tip = switchPad.intendedCursor;
	gp::SnapTarget best;
	tTJSNI_BaseLayer *bestLayer = nullptr;
	SDL_Point bestCenter{};
	float bestScore = gp::CursorSnap::NoMatch;
	const auto visit = [&](auto &&descend, tTJSNI_BaseLayer *layer, int x, int y,
		const tTVPRect &clip) -> void {
		if (!layer || !layer->IsSeen()) return;
		const auto &local = layer->GetRect();
		const tTVPRect rect(x + local.left, y + local.top, x + local.right, y + local.bottom);
		tTVPRect visible;
		if (!TVPIntersectRect(&visible, rect, clip)) return;
		const auto tl = toWindow(visible.left, visible.top);
		const auto br = toWindow(visible.right, visible.bottom);
		const gp::SnapArea area{tl.x, tl.y, br.x, br.y};
		if (area.DistanceSquared(tip) > margin * margin) return;
		for (tjs_int i = static_cast<tjs_int>(layer->GetCount()); i > 0; )
			descend(descend, layer->GetChildren(--i), rect.left, rect.top, visible);
		if (layer == primary || (checkingHeld && layer != snap.held.id)) return;
		const SDL_Point center{rect.left + rect.get_width() / 2, rect.top + rect.get_height() / 2};
		if (center.x < visible.left || center.x >= visible.right ||
			center.y < visible.top || center.y >= visible.bottom) return;
		// Reject dialogue-sized regions and narrow tracks. The same limit
		// follows the window scale on LCD, TV and a letterboxed game.
		const float w = rect.get_width() * sx, h = rect.get_height() * sy;
		if (w < 4 * scale || h < 4 * scale || w > 320 * scale || h > 112 * scale ||
			w > 12 * h || h > 8 * w) return;
		const gp::SnapTarget target{layer, area, toWindow(center.x, center.y)};
		const float score = checkingHeld ? 0.0f : snap.Score(target, tip, velocity, scale);
		if (score >= bestScore || !layer->GetNodeEnabled() || !switch_is_snap_button(*layer)) return;
		best = target;
		bestCenter = center;
		bestLayer = layer;
		bestScore = score;
	};
	visit(visit, primary, -primary->GetRect().left, -primary->GetRect().top,
		tTVPRect(0, 0, width, height));
	if (!bestLayer) return cancel();

	SDL_Point aim = bestCenter;
	if (!device->TransformFromPrimaryLayerManager(aim.x, aim.y)) return cancel();
	this->TranslateDrawAreaToWindow(aim.x, aim.y);
	if (this->hostWindow && this->hostDst.w > 0)
	{
		aim.x += this->hostDst.x;
		aim.y += this->hostDst.y;
	}
	SDL_Point screen;
	SDL_RenderLogicalToWindow(this->renderer, aim.x, aim.y, &screen.x, &screen.y);
	if (!SDL_PointInRect(&screen, &bounds)) return cancel();
	best.center = {float(screen.x), float(screen.y)};
	if (checkingHeld)
	{
		const gp::Stick shift{best.center.x - snap.held.center.x, best.center.y - snap.held.center.y};
		if (shift.LengthSquared() == 0 && aim.x == switchPad.cursorAim.x && aim.y == switchPad.cursorAim.y)
		{
			snap.held = best;
			return true;
		}
		// Follow small hover/layout changes while this button still has the
		// lock. A large layout change releases it instead of moving the tip.
		const float maxShift = 24.0f * scale;
		if (shift.LengthSquared() > maxShift * maxShift) return cancel();
	}

	// Validate only the winner with Kirikiri's own hit test. Custom masks,
	// modal blockers and overlays can veto a center that is inside the rect.
	const unsigned generation = switchPadGeneration;
	tTJSVariant targetGuard(bestLayer->GetOwnerNoAddRef(), bestLayer->GetOwnerNoAddRef());
	tTJSNI_BaseLayer *hit = nullptr;
	try
	{
		hit = primary->GetMostFrontChildAt(bestCenter.x, bestCenter.y);
	}
	catch (const eTJS &)
	{
		// A custom onHitTest can fail at a center it does not support.
		// Veto the optional snap and let normal pointer movement continue.
	}
	if (_currentWindowWindow != this || switchPadGeneration != generation || this->isBeingDeleted)
		return false;
	for (; hit && hit != bestLayer; hit = hit->GetParent()) {}
	if (!hit || !bestLayer->IsSeen() || !bestLayer->GetNodeEnabled())
	{
		snap.suppressed = best;
		return cancel();
	}
	const auto near = switchPad.intendedCursor;
	if (checkingHeld) snap.Follow(best, switchPad.intendedCursor);
	else snap.Capture(best, switchPad.intendedCursor);
	switchPad.cursorAim = aim;
	if (krkrsdl2_perf_enabled())
		KRKRNS_LOG("[pad-snap%s] near=(%.1f,%.1f) window=(%d,%d) tip=(%d,%d) center=(%d,%d)",
			checkingHeld ? "-move" : "",
			near.x, near.y, screen.x, screen.y, aim.x, aim.y, bestCenter.x, bestCenter.y);
	return true;
}

SDL_Point TVPWindowWindow::switch_gamepad_cursor_aim(SDL_Point position) const
{
	if (!this->renderer) return position;
	if (position.x == switchPad.cursor.x && position.y == switchPad.cursor.y)
	{
		SDL_Point canvas;
		SDL_RenderGetLogicalSize(this->renderer, &canvas.x, &canvas.y);
		if (canvas.x == switchPad.cursorCanvas.x && canvas.y == switchPad.cursorCanvas.y)
			return switchPad.cursorAim;
	}
	float x, y;
	SDL_RenderWindowToLogical(this->renderer, position.x, position.y, &x, &y);
	return {static_cast<int>(x), static_cast<int>(y)};
}

bool TVPWindowWindow::switch_move_gamepad_cursor(gp::Stick velocity, float seconds, GamepadCursorMove move)
{
	SDL_Rect bounds{};
	SDL_GetWindowSize(this->window, &bounds.w, &bounds.h);
	if (bounds.w <= 0 || bounds.h <= 0) return false;
	SDL_Point canvas{};
	if (this->renderer)
	{
		SDL_RenderGetLogicalSize(this->renderer, &canvas.x, &canvas.y);
		SDL_Rect logical{0, 0, canvas.x, canvas.y};
		if (this->hostWindow && this->hostDst.w > 0) logical = this->hostDst;
		if (logical.w > 0 && logical.h > 0)
		{
			int left, top, right, bottom;
			SDL_RenderLogicalToWindow(this->renderer, logical.x, logical.y, &left, &top);
			SDL_RenderLogicalToWindow(this->renderer, logical.x + logical.w, logical.y + logical.h, &right, &bottom);
			SDL_Rect viewport{left, top, right - left, bottom - top};
			SDL_IntersectRect(&bounds, &viewport, &bounds);
			if (SDL_RectEmpty(&bounds)) return false;
		}
	}
	SDL_Point mouse;
	const Uint32 mouseButtons = SDL_GetMouseState(&mouse.x, &mouse.y);
	const bool unpositioned = switchPad.cursor.x < 0 && mouse.x == 0 && mouse.y == 0;
	const bool inView = !unpositioned && SDL_GetMouseFocus() == this->window && SDL_PointInRect(&mouse, &bounds);
	const bool center = move == GamepadCursorMove::Center;
	const bool rebase = center || !inView || mouse.x != switchPad.cursor.x || mouse.y != switchPad.cursor.y ||
		canvas.x != switchPad.cursorCanvas.x || canvas.y != switchPad.cursorCanvas.y ||
		!SDL_RectEquals(&bounds, &switchPad.cursorBounds);
	if (rebase)
	{
		const SDL_Point start = inView && !center
			? mouse : SDL_Point{bounds.x + bounds.w / 2, bounds.y + bounds.h / 2};
		switchPad.intendedCursor = {float(start.x), float(start.y)};
		switchPad.cursorBounds = bounds;
		switchPad.cursorCanvas = canvas;
		switchPad.cursor = {-1, -1};
		switchPad.snap = {};
		switchPad.snapCheckDue = switchPad.tick;
	}
	const bool moving = velocity.LengthSquared() > 0;
	const float distance = 0.66f * bounds.w * seconds;
	auto &tip = switchPad.intendedCursor;
	tip.x = std::clamp(tip.x + velocity.x * distance,
		float(bounds.x), float(bounds.x + bounds.w - 1));
	tip.y = std::clamp(tip.y + velocity.y * distance,
		float(bounds.y), float(bounds.y + bounds.h - 1));
	const auto oldAim = switchPad.cursorAim;
	const bool dragging = mouseButtons || switchPad.mouseButtons || (switchPad.buttons & (gp::A | gp::B));
	if (move != GamepadCursorMove::Seek || dragging)
	{
		if (moving) switchPad.snap = {};
		if (dragging) switchPad.snapCheckDue = switchPad.tick + 24;
	}
	else if (this->renderer && (moving || !rebase) && !this->switch_update_gamepad_snap(bounds, velocity))
		return false;

	const auto &held = switchPad.snap.held;
	const auto shown = held.id ? held.center : tip;
	const SDL_Point next{static_cast<int>(std::lround(shown.x)), static_cast<int>(std::lround(shown.y))};
	if (!held.id) switchPad.cursorAim = this->switch_gamepad_cursor_aim(next);
	switchPad.cursor = next;
	const bool moved = !inView || mouse.x != next.x || mouse.y != next.y;
	if (moved)
	{
		// Warp SDL itself so scripts that poll Window.cursorX/Y see the same
		// position as scripts that receive a mouse motion event.
		++g_krkrns_prof.gp_push_motion;
		SDL_WarpMouseInWindow(this->window, switchPad.cursor.x, switchPad.cursor.y);
	}
	if (moving)
	{
		if (!switchPad.cursorVisible) this->RequestHostPresentation(true);
		switchPad.cursorVisible = true;
		switchPad.cursorDeadline = switchPad.tick + 1800;
	}
	if (switchPad.cursorVisible && (moved || oldAim.x != switchPad.cursorAim.x ||
		oldAim.y != switchPad.cursorAim.y)) this->RequestHostPresentation(true);
	return true;
}

void TVPWindowWindow::switch_hide_gamepad_cursor()
{
	if (switchPad.window != this) return;
	// A held stick must return to neutral before it can show the cursor again.
	switchPad.cursorWaitForNeutral = true;
	switchPad.cursorMoving = false;
	switchPad.snap = {};
	switchPad.intendedCursor = {float(switchPad.cursor.x), float(switchPad.cursor.y)};
	if (!switchPad.cursorVisible) return;
	switchPad.cursorVisible = false;
	this->RequestHostPresentation(true);
}

void TVPWindowWindow::switch_draw_gamepad_cursor()
{
	if (switchPad.window != this || !switchPad.cursorVisible) return;
	SDL_Point mouse;
	SDL_GetMouseState(&mouse.x, &mouse.y);
	const SDL_Point aim = this->switch_gamepad_cursor_aim(mouse);
	int w, h;
	SDL_RenderGetLogicalSize(this->renderer, &w, &h);
	const float scale = h > 0 ? std::clamp(h / 1080.0f, 0.55f, 1.6f) : 1.0f;
	// The exterior's first vertex is the event coordinate, including when
	// a snapped center falls between two integer window pixels.
	constexpr SDL_FPoint shape[] = {
		{0, 0}, {18.5f, 12.6f}, {11.6f, 13.7f}, {15.6f, 20.4f},
		{10.3f, 23.3f}, {5.7f, 16.4f}, {0.75f, 20.5f},
		{2.4f, 4.5f}, {13.6f, 11.7f}, {8.6f, 12.6f}, {12.8f, 19.5f},
		{11.1f, 20.4f}, {6.2f, 13.6f}, {2.8f, 16.5f}
	};
	constexpr int triangles[] = {
		0, 1, 2, 0, 2, 5, 0, 5, 6, 2, 3, 4, 2, 4, 5,
		7, 8, 9, 7, 9, 12, 7, 12, 13, 9, 10, 11, 9, 11, 12
	};
	constexpr SDL_Color ink{39, 37, 50, 255}, paper{249, 246, 239, 255}, fold{182, 168, 200, 255};
	SDL_Vertex vertices[std::size(shape)]{};
	for (size_t i = 0; i < std::size(shape); ++i)
	{
		vertices[i].position = {aim.x + shape[i].x * scale, aim.y + shape[i].y * scale};
		vertices[i].color = i < 7 ? ink : (i == 10 || i == 11 ? fold : paper);
	}
	SDL_RenderGeometry(this->renderer, nullptr, vertices, std::size(vertices), triangles, std::size(triangles));
}

void TVPWindowWindow::switch_gamepad_pointer(bool down, Uint8 button)
{
	if (!this->switch_move_gamepad_cursor({}, 0, GamepadCursorMove::Direct)) return;
	const auto aim = switchPad.cursorAim;
	if (!down && button == SDL_BUTTON_LEFT) this->switch_hide_gamepad_cursor();
	SDL_Event event{};
	event.type = down ? SDL_MOUSEBUTTONDOWN : SDL_MOUSEBUTTONUP;
	event.button.windowID = SDL_GetWindowID(this->window);
	event.button.which = SwitchPadMouseId;
	event.button.button = button;
	event.button.state = down ? SDL_PRESSED : SDL_RELEASED;
	event.button.clicks = 1;
	event.button.x = aim.x;
	event.button.y = aim.y;
	++g_krkrns_prof.gp_push_button;
	if (!down) krkrsdl2_perf_input();
	this->window_receive_event_input(event);
}

void TVPWindowWindow::switch_gamepad_wheel(int direction)
{
	const tjs_uint32 shift = TVP_TShiftState_To_uint32(GetShiftState());
	TVPPostInputEvent(new tTVPOnMouseWheelInputEvent(this->TJSNativeInstance, shift,
		direction, this->lastMouseX, this->lastMouseY));
}

void TVPRequestDialogueCursorCenter(tTJSNI_Window *window)
{
	if (auto *form = static_cast<TVPWindowWindow *>(window->GetForm()))
		form->RequestDialogueCursorCenter();
}

void TVPWindowWindow::switch_process_gamepad_input()
{
	extern bool krkrsdl2_game_mode;
	const bool focused = appletGetFocusState() == AppletFocusState_InFocus;
	const bool ready = focused && !this->isBeingDeleted && this->window && this->hasDrawn &&
		this->TJSNativeInstance && this->TJSNativeInstance->CanDeliverEvents() &&
		!SDL_IsScreenKeyboardShown(this->window);
	GamepadMode mode = GamepadMode::Inactive;
	if (ready)
		mode = krkrns_menu_is_active() ? GamepadMode::Menu :
			(krkrsdl2_game_mode ? GamepadMode::Game : GamepadMode::Launcher);
	if (switchPad.window != this || switchPad.mode != mode || switchPadNeedsRebase)
	{
		if (auto *previous = switchPad.window)
		{
			previous->switch_cancel_gamepad_input(~gp::Buttons{0});
			if (switchPad.cursorVisible) previous->RequestHostPresentation(true);
		}
		switchPad = {};
		switchPad.window = this;
		switchPad.mode = mode;
		++switchPadGeneration;
		switchPadNeedsRebase = false;
	}
	if (!ready)
	{
		if (!focused) keyboardArrows = mirroredArrows = 0;
		this->flush_deferred_pointer_buttons();
		return;
	}

	// Keep a pending title click paired before moving its pointer into the story.
	if (mode == GamepadMode::Game && this->dialogueCursorCenterPending && !this->hostWindow && !this->in_mode_ &&
		this->deferredPointerButtons.empty() && !switchPad.mouseButtons && !(switchPad.buttons & (gp::A | gp::B)) &&
		this->switch_move_gamepad_cursor({}, 0, GamepadCursorMove::Center))
	{
		this->dialogueCursorCenterPending = false;
		switchPad.cursorWaitForNeutral = true;
		switchPad.cursorMoving = false;
		if (krkrsdl2_perf_enabled())
			KRKRNS_LOG("[pad] dialogue cursor centered (%d,%d)", switchPad.cursorAim.x, switchPad.cursorAim.y);
	}

	const unsigned generation = switchPadGeneration;
	const auto ownsInput = [&] {
		return _currentWindowWindow == this && generation == switchPadGeneration;
	};
	const Uint32 now = SDL_GetTicks();
	const float seconds = switchPad.tick ? std::min(now - switchPad.tick, Uint32{32}) / 1000.0f : 0;
	switchPad.tick = now;
	switchPad.arrowPresses = 0;

	std::vector<gp::Edge> edges;
	const auto state = switchPad.reader.Poll([&](gp::Edge edge) { edges.push_back(edge); });
	auto previous = switchPad.buttons;
	for (const auto &edge : edges)
	{
		if (edge.disconnected)
		{
			auto canceled = previous & ~edge.buttons;
			if (edge.buttons & gp::Skip) canceled &= ~gp::Skip;
			this->switch_cancel_gamepad_input(canceled);
		}
		previous = edge.buttons;
	}
	this->flush_deferred_pointer_buttons();
	if (!ownsInput()) return;
	if (mode == GamepadMode::Game)
	{
		const auto velocity = gp::PointerVelocity(state.left);
		const bool moving = velocity.LengthSquared() > 0;
		const bool settling = !moving && switchPad.cursorMoving;
		if (settling) switchPad.snapCheckDue = now;
		const bool checkSnap = switchPad.snap.held.id && SDL_TICKS_PASSED(now, switchPad.snapCheckDue);
		if (!switchPad.cursorWaitForNeutral &&
			(moving || (switchPad.cursorVisible && (settling || checkSnap))))
		{
			this->switch_move_gamepad_cursor(velocity, seconds, GamepadCursorMove::Seek);
			if (!ownsInput()) return;
		}
		switchPad.cursorMoving = moving;
		if (!moving)
		{
			if (switchPad.cursorVisible && !switchPad.mouseButtons && SDL_TICKS_PASSED(now, switchPad.cursorDeadline))
			{
				this->switch_hide_gamepad_cursor();
			}
			switchPad.cursorWaitForNeutral = false;
		}
	}
	else
	{
		switchPad.stickDirection = gp::StickDirection(state.left, switchPad.stickDirection);
	}

	const auto sendDirections = [&](gp::Buttons buttons) {
		for (const auto &direction : gamepadDirections)
		{
			if (!ownsInput()) return;
			if (!(buttons & direction.button) || (keyboardArrows & direction.button)) continue;
			if (mode == GamepadMode::Menu) switch_menu_pad_key(direction.key);
			else this->switch_gamepad_key(direction.scancode);
		}
	};
	const auto updateDirections = [&](gp::Buttons buttons) {
		const auto dpad = buttons & gp::Directions;
		const auto directions = dpad ? dpad : switchPad.stickDirection;
		const auto pressed = directions & ~switchPad.directions;
		switchPad.directions = directions;
		sendDirections(pressed);
	};
	for (const auto &edge : edges)
	{
		const auto held = switchPad.buttons;
		const auto pressed = edge.buttons & ~held;
		const auto released = held & ~edge.buttons;
		switchPad.buttons = edge.buttons;
		switchPad.arrowPresses |= pressed & gp::Directions;
		updateDirections(edge.buttons);
		if (!ownsInput()) return;
		if (mode == GamepadMode::Menu)
		{
			if (pressed & (gp::B | gp::Plus)) switch_menu_pad_key(SDLK_ESCAPE);
			else if (pressed & (gp::A | gp::X | gp::Y)) switch_menu_pad_key(SDLK_RETURN);
			else if (pressed & (gp::L | gp::R)) switch_menu_pad_key(pressed & gp::L ? SDLK_UP : SDLK_DOWN);
			if (!ownsInput() || !krkrns_menu_is_active()) return;
		}
		else if (mode == GamepadMode::Launcher)
		{
			constexpr tjs_uint keys[] = {
				VK_PAD1, VK_PAD2, VK_PAD3, VK_PAD4, VK_PAD5, VK_PAD6, VK_PAD8, VK_PAD7
			};
			for (size_t i = 0; i < std::size(keys); ++i)
				if (pressed & (gp::A << i)) this->switch_launcher_pad_key(keys[i]);
		}
		else
		{
			switch_pad_set_skip(this->TJSNativeInstance, (edge.buttons & gp::Skip) != 0);
			if (pressed & gp::A) this->switch_gamepad_pointer(true, SDL_BUTTON_LEFT);
			if (pressed & gp::B) this->switch_gamepad_pointer(true, SDL_BUTTON_RIGHT);
			if (!edge.disconnected)
			{
				if (released & gp::A) this->switch_gamepad_pointer(false, SDL_BUTTON_LEFT);
				if (released & gp::B) this->switch_gamepad_pointer(false, SDL_BUTTON_RIGHT);
			}
			if (pressed & gp::L) this->switch_gamepad_wheel(1);
			if (pressed & gp::R) this->switch_gamepad_wheel(-1);
			constexpr struct { gp::Buttons buttons; SDL_Scancode key; } keys[] = {
				{gp::X, SDL_SCANCODE_RETURN}, {gp::Y, SDL_SCANCODE_SPACE},
				{gp::Plus, SDL_SCANCODE_ESCAPE}, {gp::Minus, SDL_SCANCODE_F5},
				{gp::QuickLoad, SDL_SCANCODE_F7}
			};
			for (const auto &binding : keys)
			{
				if (!ownsInput()) return;
				if ((pressed & binding.buttons) && !(held & binding.buttons))
					this->switch_gamepad_key(binding.key);
			}
		}
	}
	if (!ownsInput()) return;
	updateDirections(state.buttons);
	if (!ownsInput()) return;
	if (mode == GamepadMode::Game)
	{
		const auto scroll = gp::StickDirection({0, state.right.y}, switchPad.wheelRepeat.direction);
		if (switchPad.wheelRepeat.Update(scroll, now, true))
			this->switch_gamepad_wheel(scroll == gp::Up ? 1 : -1);
	}
	else
	{
		const auto vertical = switchPad.directions & (gp::Up | gp::Down);
		if (switchPad.navigationRepeat.Update(vertical == (gp::Up | gp::Down) ? 0 : vertical, now))
			sendDirections(vertical);
	}
}
#endif

void TVPWindowWindow::discard_menu_pointer_buttons(const std::vector<SDL_Event> &events, size_t first)
{
	for (size_t i = first; i < events.size(); ++i)
	{
		if (events[i].type == SDL_MOUSEBUTTONDOWN)
			krkrns_menu_consumed_pointer_buttons.insert(events[i].button.button);
		else if (events[i].type == SDL_MOUSEBUTTONUP)
			krkrns_menu_consumed_pointer_buttons.erase(events[i].button.button);
	}
}

bool TVPWindowWindow::consume_menu_input(const SDL_Event &event)
{
	const bool active = krkrns_menu_is_active();
	if (active) this->menuInputOwnedThisPoll = true;
	const tjs_char *kind = nullptr;
	tjs_int value = 0;
	int x = 0, y = 0;
	switch (event.type)
	{
		case SDL_KEYDOWN:
		{
			if (!active && !krkrns_menu_consumed_keys.count(event.key.keysym.sym))
			{
				tTJSVariant key(static_cast<tjs_int>(event.key.keysym.sym));
				tTJSVariant mods(static_cast<tjs_int>(event.key.keysym.mod));
				iTJSDispatch2 *owner = this->TJSNativeInstance ? this->TJSNativeInstance->GetOwnerNoAddRef() : nullptr;
				tTJSVariant window(owner, owner);
				tTJSVariant *args[] = { &key, &mods, &window };
				krkrns_menu_consumed_keys.insert(event.key.keysym.sym);
				if (krkrns_menu_call(TJS_W("__krkrnsMenuShortcut"), 3, args)) return true;
				krkrns_menu_consumed_keys.erase(event.key.keysym.sym);
				return false;
			}
			krkrns_menu_consumed_keys.insert(event.key.keysym.sym);
			kind = TJS_W("keyDown");
			value = event.key.keysym.sym;
			break;
		}
		case SDL_KEYUP:
		{
			const bool paired = krkrns_menu_consumed_keys.erase(event.key.keysym.sym) != 0;
			if (!active && !paired) return false;
			kind = TJS_W("keyUp");
			value = event.key.keysym.sym;
			break;
		}
		case SDL_MOUSEBUTTONDOWN:
		case SDL_MOUSEBUTTONUP:
		{
			const bool down = event.type == SDL_MOUSEBUTTONDOWN;
			const bool paired = krkrns_menu_consumed_pointer_buttons.count(event.button.button) != 0;
			if (!active && !paired) return false;
			if (down) krkrns_menu_consumed_pointer_buttons.insert(event.button.button);
			else krkrns_menu_consumed_pointer_buttons.erase(event.button.button);
			kind = down ? TJS_W("pointerDown") : TJS_W("pointerUp");
			value = event.button.button;
			x = event.button.x;
			y = event.button.y;
#ifdef __SWITCH__
			if (this->hostWindow && this->hostDst.w > 0)
			{
				x -= this->hostDst.x;
				y -= this->hostDst.y;
			}
#endif
			this->TranslateWindowToDrawArea(x, y);
			break;
		}
		case SDL_MOUSEWHEEL:
			if (!active) return false;
			kind = TJS_W("wheel");
			value = event.wheel.y;
			break;
		case SDL_CONTROLLERBUTTONDOWN:
		case SDL_CONTROLLERBUTTONUP:
		case SDL_JOYBUTTONDOWN:
		case SDL_JOYBUTTONUP:
		{
			const bool controller = event.type == SDL_CONTROLLERBUTTONDOWN || event.type == SDL_CONTROLLERBUTTONUP;
			const bool down = event.type == SDL_CONTROLLERBUTTONDOWN || event.type == SDL_JOYBUTTONDOWN;
			auto &pressed = controller ? krkrns_menu_consumed_controller_buttons : krkrns_menu_consumed_joystick_buttons;
			const auto button = controller ? std::make_pair(event.cbutton.which, event.cbutton.button)
				: std::make_pair(event.jbutton.which, event.jbutton.button);
			if (!this->menuInputOwnedThisPoll && !pressed.count(button)) return false;
			if (down) pressed.insert(button);
			else pressed.erase(button);
			return true; // the pad's synthesized key/pointer event owns the action
		}
		case SDL_FINGERDOWN:
		case SDL_FINGERUP:
		case SDL_FINGERMOTION:
		{
			const auto finger = std::make_pair(event.tfinger.touchId, event.tfinger.fingerId);
			if (!this->menuInputOwnedThisPoll && !krkrns_menu_consumed_fingers.count(finger)) return false;
			if (event.type == SDL_FINGERDOWN) krkrns_menu_consumed_fingers.insert(finger);
			else if (event.type == SDL_FINGERUP) krkrns_menu_consumed_fingers.erase(finger);
			return true; // SDL's accompanying mouse event is the menu's pointer
		}
		case SDL_CONTROLLERAXISMOTION:
		case SDL_JOYAXISMOTION:
		case SDL_JOYBALLMOTION:
		case SDL_JOYHATMOTION:
		case SDL_MULTIGESTURE:
		case SDL_DOLLARGESTURE:
		case SDL_DOLLARRECORD:
			return this->menuInputOwnedThisPoll;
		case SDL_TEXTINPUT:
		case SDL_TEXTEDITING:
			return active || !krkrns_menu_consumed_keys.empty();
		case SDL_MOUSEMOTION:
			return active;
		default:
			return false;
	}
	// A handler can close the popup or invalidate its Window.  Record all
	// pairing state before entering script and never dereference this after it.
	if (active && kind)
	{
		tTJSVariant eventKind(kind), eventValue(value), eventX(x), eventY(y);
		tTJSVariant *args[] = { &eventKind, &eventValue, &eventX, &eventY };
		krkrns_menu_call(TJS_W("__krkrnsMenuInput"), 4, args);
	}
	return true;
}

void TVPWindowWindow::flush_deferred_pointer_buttons()
{
	if (this->deferredPointerButtons.empty())
	{
		return;
	}
	if (this->isBeingDeleted)
	{
		this->deferredPointerButtons.clear();
		this->pointerDelay = {};
		return;
	}
	if (krkrns_menu_is_active())
	{
		this->menuInputOwnedThisPoll = true;
		this->discard_menu_pointer_buttons(this->deferredPointerButtons);
		this->deferredPointerButtons.clear();
		this->pointerDelay = {};
		return;
	}
	bool eligible = false;
#ifdef __SWITCH__
	const auto &first = this->deferredPointerButtons.front();
	eligible = this->deferredPointerButtons.size() == 1 &&
		first.type == SDL_MOUSEBUTTONDOWN && first.button.button == SDL_BUTTON_LEFT &&
		this == _currentWindowWindow && !this->hostWindow && !this->in_mode_ &&
		!this->hosted_modal_child() && this->window == SDL_GetMouseFocus();
#endif
	if (!this->pointerDelay.ready(SDL_GetTicks(), this->frameStartMouseX, this->frameStartMouseY, eligible))
		return;
	std::vector<SDL_Event> pending;
	pending.swap(this->deferredPointerButtons);
	this->redispatchingPointer = true;
	for (size_t i = 0; i < pending.size(); i += 1)
	{
		if (this->isBeingDeleted)
		{
			return; // the handler deleted this window; drop what is left
		}
		if (krkrns_menu_is_active())
		{
			// Opening a popup cancels clicks already deferred for the game;
			// they must not be reinterpreted as a choice in the new popup.
			this->menuInputOwnedThisPoll = true;
			this->discard_menu_pointer_buttons(pending, i);
			break;
		}
		if (this->consume_menu_input(pending[i])) continue;
		// Straight back into the input path: the event was already routed (and
		// carries untouched coordinates), so it must not be routed again.
		this->window_receive_event_input(pending[i]);
	}
	this->redispatchingPointer = false;
}

void sdl_process_events()
{
	if (!SDL_WasInit(SDL_INIT_EVENTS))
	{
		return;
	}
	// KRKR-ns: events posted by timer/limiter threads are dispatched here on
	// the main thread (console SDL is single-threaded for events).
	krkrsdl2_drain_pending_native_events();
	SDL_Event event;
	// SDL pumps the applet and physical keyboard before we sample native pads.
	const bool hasEvent = SDL_PollEvent(&event) != 0;
	if (_currentWindowWindow)
	{
		// Remember the cursor the game's per-frame logic has already looked at
		// (it is the reference for what counts as a jump), then let the clicks
		// held back for that frame go out before this frame's own events.
		_currentWindowWindow->note_frame_cursor();
		_currentWindowWindow->begin_menu_input_poll();
#ifdef __SWITCH__
		_currentWindowWindow->switch_process_gamepad_input();
#else
		_currentWindowWindow->flush_deferred_pointer_buttons();
#endif
	}
	for (bool pending = hasEvent; pending; pending = SDL_PollEvent(&event) != 0)
	{
#ifdef __SWITCH__
		if (event.type == SDL_MOUSEBUTTONUP || event.type == SDL_KEYDOWN || event.type == SDL_FINGERUP)
			krkrsdl2_perf_input();
#endif
		g_krkrns_prof.ev_src[(event.type >> 8) & 15]++;
#ifdef __SWITCH__
		if (event.type == SDL_RENDER_DEVICE_RESET || event.type == SDL_RENDER_TARGETS_RESET)
		{
			// Only derived window targets are GPU-authoritative. Rebuild them
			// from CPU-owned layers after a device loss instead of reading lost
			// target pixels or reusing invalid cached source textures.
			SDL_Renderer* renderer = krkrns::GetBitmapCompositor().Renderer();
			TVPSDLBitmapCompletion::DiscardAllDerivedFrames();
			krkrns::GetBitmapCompositor().DiscardRenderer();
			if (renderer) krkrns::GetBitmapCompositor().BindRenderer(renderer);
			// Reset events have no window ID. Current-window dispatch alone would
			// leave another window's resident texture incorrectly marked valid.
			for (TVPWindowWindow* win : krkrsdl2_live_windows)
				win->InvalidateFullSurface(event.type == SDL_RENDER_DEVICE_RESET);
			continue;
		}
		if (consume_mirrored_pad_arrow(event)) continue;
		if (_currentWindowWindow &&
			(event.type == SDL_FINGERDOWN || event.type == SDL_MOUSEBUTTONDOWN))
			_currentWindowWindow->switch_hide_gamepad_cursor();
#endif
		if (_currentWindowWindow && _currentWindowWindow->consume_menu_input(event))
			continue;
#ifndef __SWITCH__
		if (event.type == SDL_CONTROLLERDEVICEADDED || event.type == SDL_CONTROLLERDEVICEREMOVED ||
			event.type == SDL_CONTROLLERDEVICEREMAPPED)
		{
			refresh_controllers();
		}
#endif
#if defined(_WIN32) && defined(KRKRSDL2_USE_WIN32_EVENT_QUEUE)
#else
		if (event.type == NativeEventQueueImplement::native_event_queue_custom_event_type)
		{
			// Wake-only markers carry no payload; real events are drained
			// from the pending list at the top of sdl_process_events().
			if (event.user.code == 0 && event.user.data2)
				((NativeEvent*)event.user.data2)->HandleEvent();
		}
		else
#endif
		if (_currentWindowWindow)
		{
			_currentWindowWindow->window_receive_event(event);
		}
		else if (event.type == SDL_QUIT)
		{
			Application->Terminate();
		}
	}
}

#ifdef _WIN32
static void sdl_windows_message_hook(void *userdata, void *hWnd, unsigned int message, Uint64 wParam, Sint64 lParam)
{
	TVPWindowWindow *win = reinterpret_cast<TVPWindowWindow*>(::GetWindowLongPtr((HWND)hWnd, GWLP_USERDATA));
	tTVPWindowMessage Message;
	Message.LParam = lParam;
	Message.WParam = wParam;
	Message.Msg = message;
	Message.Result = 0;
	if (win && win->InternalDeliverMessageToReceiver(Message))
	{
		// TODO: return Message.result and block
	}
}
#endif

#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
static int sdl_event_watch(void *userdata, SDL_Event *in_event)
{
	SDL_Event event;
	SDL_memcpy(&event, in_event, sizeof(SDL_Event));
#if defined(_WIN32) && defined(KRKRSDL2_USE_WIN32_EVENT_QUEUE)
#else
	if (event.type == NativeEventQueueImplement::native_event_queue_custom_event_type)
	{
		return 1;
	}
#endif
	if (_currentWindowWindow && _currentWindowWindow->window_receive_event_input(event) && TVPSystemControl)
	{
		// process events now
		// Some JS functions will only work in e.g. mouse down callback due to browser restrictions
		TVPSystemControl->ApplicationIdle();
	}
	return 1;
}
#endif

#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
static void process_events()
#else
static bool process_events()
#endif
{
	try
	{
		try
		{
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
			tTJSNI_WaveSoundBuffer::Trigger();
			tTVPTimerThread::Trigger();
#endif
			::Application->Run();
			if (::Application->IsTarminate())
			{
#ifdef __SWITCH__
				// Modal windows also pump events from inside script callbacks
				// and startup. Let those stacks unwind before destroying owners.
				if (::Application->IsEngineExecuting()) return false;
#endif
#ifdef KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD
				// Run and all native callbacks have unwound. Release queued
				// script owners while their engine and decoder plugins are alive.
				::Application->StopAsyncImageLoader();
#endif
				// KRKR-ns: on an in-process engine restart, do NOT run the final
				// system teardown.  TVPSystemUninit() is one-way: it latches
				// TVPSystemUninitCalled, calls TVPUninitTVPGL() (dropping the
				// SIMD dispatch tables that are only built once at startup) and
				// runs the atexit list via TVPCauseAtExit().  A freshly rebuilt
				// engine would come back to torn-down graphics and an exhausted
				// atexit list.  The rebuild path handles its own cleanup, so
				// just leave the loop and let krkrsdl2_run_main_loop() rebuild.
				if (krkrsdl2_engine_reinit_wanted)
				{
					KRKRNS_LOG("[reinit] terminate with engine restart pending: skipping system uninit");
					// Window forms are script-owned, so drop them while the
					// script engine is still alive.  This also lets go of the
					// single native window libnx permits before the rebuilt
					// engine creates the launcher's own.
					krkrsdl2_release_leftover_windows();
					return false;
				}
				TVPSystemUninit();
				if (TVPSystemControl)
				{
					delete TVPSystemControl;
					TVPSystemControl = nullptr;
				}
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
				emscripten_cancel_main_loop();
#else
				return false;
#endif
			}
		}
		TJS_CONVERT_TO_TJS_EXCEPTION
	}
	TVP_CATCH_AND_SHOW_SCRIPT_EXCEPTION(TJS_W("SDL event processing"));

#if !defined(__EMSCRIPTEN__) || (defined(__EMSCRIPTEN__) && defined(__EMSCRIPTEN_PTHREADS__))
	return true;
#endif
}

void krkrsdl2_pre_init_platform(void)
{
	TVPTerminateCode = 0;
#ifdef _WIN32
	_set_error_mode(_OUT_TO_STDERR);
#endif
}

void krkrsdl2_set_args(int argc, tjs_char **argv)
{
	_argc = argc;
	_wargv = argv;
}

void krkrsdl2_convert_set_args(int argc, char **argv)
{
	_argc = argc;
	_wargv = new tjs_char*[argc];

	for (int i = 0; i < argc; i += 1)
	{
		const char *narg;
#if !defined(__EMSCRIPTEN__) && !defined(__vita__) && !defined(__SWITCH__) && !defined(_WIN32)
		if (!i)
		{
			narg = realpath(argv[i], nullptr);
		}
		else
#endif
		{
			narg = argv[i];
		}
		if (!narg)
		{
			tjs_char *warg_copy = new tjs_char[1];
			warg_copy[0] = '\0';
			_wargv[i] = warg_copy;
			continue;
		}
		std::string v_utf8 = narg;
		tjs_string v_utf16;
		TVPUtf8ToUtf16(v_utf16, v_utf8);
#if !defined(__EMSCRIPTEN__) && !defined(__vita__) && !defined(__SWITCH__) && !defined(_WIN32)
		if (!i)
		{
			free((void*)narg);
		}
#endif
		tjs_char *warg_copy = new tjs_char[v_utf16.length() + 1];
		SDL_memcpy(warg_copy, v_utf16.c_str(), sizeof(tjs_char) * (v_utf16.length()));
		warg_copy[v_utf16.length()] = '\0';
		_wargv[i] = warg_copy;
	}
}


#ifdef __SWITCH__
// game-mode globals (used by StorageImpl.cpp GetLocalName)
bool krkrsdl2_game_mode = false;
ttstr krkrsdl2_game_dir(KRKRNS_BASE_U TJS_W("/Game/")); // non-const: extern-linked
static const char *krkrsdl2_game_root = KRKRNS_BASE_A "/Game";

/* ---- return-to-launcher support -------------------------------------------
 * The NRO hosts the game picker (romfs:/startup.tjs) plus the games mounted
 * from the Game folder (<base>/Game/<dir>).  A quit request inside a game (System.exit /
 * System.terminate / closing the game window / a fatal script error) must end
 * the *session*, not the process, so the player lands back on the picker.
 * TVPTerminate* (SysInitImpl.cpp) calls krkrsdl2_request_return_to_launcher();
 * the main loop (Application::Run) takes the flag and runs
 * krkrsdl2_return_to_launcher() below. */
static std::atomic<bool> krkrsdl2_return_to_launcher_flag{false};
void krkrsdl2_request_return_to_launcher()
{
	krkrsdl2_return_to_launcher_flag.store(true);
}
// Set when the in-process fallback decided to rebuild the engine instead of
// patching the live one; consumed by krkrsdl2_run_main_loop().
bool krkrsdl2_engine_reinit_wanted = false;
// Set for the WHOLE teardown window (chain-restart exit or in-process rebuild).
// While it is up, TVPGetRenderBackend refuses to select and self-test a fresh
// backend: E-mote destructors call it during script-engine shutdown, and
// creating a GL context there crashed the real device on exit.
volatile bool krkrsdl2_engine_teardown_active = false;

// KRKR-ns: record which signal killed the process.
//
// Sessions were dying during asset loads with no script exception, no
// std::bad_alloc and no message box, which leaves nothing in the log.  The
// handler appends one line to sdmc:/switch/KRKR-ns/log/last-crash.txt; the last
// log lines plus this marker identify the failing phase.  (This newlib exposes
// neither sigaction nor ucontext, so no fault address is available here.)
extern "C" void krkrsdl2_install_crash_handler()
{
#if defined(__SWITCH__)
	static bool installed = false;
	if (installed) return;
	installed = true;
	static const int signals[] = {SIGSEGV, SIGABRT, SIGBUS, SIGILL, SIGFPE};
	for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i)
	{
		signal(signals[i], [](int sig) {
			FILE *file = fopen(KRKRNS_BASE_A "/log/last-crash.txt", "a");
			if (file)
			{
				fprintf(file, "signal=%d\n", sig);
				fflush(file);
				fclose(file);
			}
			signal(sig, SIG_DFL);
			raise(sig);
		});
	}
	KRKRNS_LOG("[crash] fault handler installed");
#endif
}
bool krkrsdl2_take_return_to_launcher()
{
	return krkrsdl2_return_to_launcher_flag.exchange(false);
}

/* Closing the main window is NOT proof that the game ended: the launcher
 * hand-off destroys the launcher window before the game creates its own, KAG
 * may rebuild its window when it applies a display mode, and some titles only
 * create their window a while after their startup script returns.  So a close
 * counts only once this session has actually shown a window, and then only if
 * no window comes back within a short grace period. */
static bool krkrsdl2_window_close_pending = false;
static unsigned krkrsdl2_window_close_frames = 0;
static bool krkrsdl2_game_had_window = false;
void krkrsdl2_note_main_window_closed()
{
	if (!krkrsdl2_game_mode) return;
	if (!krkrsdl2_game_had_window)
	{
		// Launcher hand-off / before the game's own window: not a quit.
		return;
	}
	krkrsdl2_window_close_pending = true;
	krkrsdl2_window_close_frames = 0;
}
void krkrsdl2_service_window_close_pending()
{
	if (TVPGetWindowCount() > 0)
	{
		// A window exists: the session is alive.  Remember that a window was
		// seen, so a later close can be interpreted as a real quit, and cancel
		// any pending close (hand-off or rebuild).
		krkrsdl2_game_had_window = true;
		krkrsdl2_window_close_pending = false;
		return;
	}
	if (!krkrsdl2_window_close_pending) return;
	if (++krkrsdl2_window_close_frames > 30)
	{
		krkrsdl2_window_close_pending = false;
		KRKRNS_LOG("[launcher] game closed its window, ending session");
		krkrsdl2_request_return_to_launcher();
	}
}

// Auto-path entries added for the current game (removed when it ends);
// the compat/patch entries are permanent and stay.
static std::vector<ttstr> krkrsdl2_game_autopaths;

// Session-global bookkeeping.  A game (and the KAG layer it loads) adds globals
// on top of the launcher's set, and those reference objects that die with the
// game window -- KAG's hook table (__InjectionTable) keeps per-method wrappers
// around them, so the next game fails with "The object is already invalidated"
// while installing its own hooks.  The base set is captured before the first
// game mounts and everything added since is removed when a session ends.
//
// Removal uses the engine's DeleteMember rather than a script assignment: a
// game can leave a name behind as a read-only property (KAG's boot flags such
// as inXP3archivePacked), and a script cannot assign over that -- but the next
// game's startup script assigns these unconditionally, so the member has to go.
class tKRKRNSGlobalNameCollector : public tTJSDispatch
{
public:
	std::vector<ttstr> Names;
	tjs_error TJS_INTF_METHOD FuncCall(tjs_uint32 flag, const tjs_char *membername,
		tjs_uint32 *hint, tTJSVariant *result, tjs_int numparams,
		tTJSVariant **param, iTJSDispatch2 *objthis)
	{
		// EnumMembers() passes the member name as param[0] and the member
		// flags as param[1]; `membername` is null and `param[2]` holds the
		// VALUE, not the name.  Reading param[2] here silently collected
		// nothing (log: "base globals captured: 0"), which disabled the whole
		// cross-session cleanup.  Same contract as the engine's own enumerator
		// in ScriptMgnIntf.cpp (tTVPScriptObjectKeysCaller).
		if (numparams >= 2)
		{
			const tjs_int flags = (tjs_int)*param[1];
			if (param[0]->Type() == tvtString && (flags & TJS_HIDDENMEMBER) == 0)
				Names.push_back(ttstr(*param[0]));
		}
		if (result) *result = (tjs_int)1;
		return TJS_S_OK;
	}
};

static void krkrsdl2_collect_global_names(std::vector<ttstr> &out)
{
	out.clear();
	iTJSDispatch2 *global = TVPGetScriptDispatch();
	if (!global) return;
	tKRKRNSGlobalNameCollector *collector = new tKRKRNSGlobalNameCollector();
	{
		tTJSVariantClosure closure(collector);
		global->EnumMembers(TJS_IGNOREPROP | TJS_ENUM_NO_VALUE, &closure, nullptr);
		out = collector->Names;
		collector->Release();
	}
	global->Release();
}

static std::set<ttstr> krkrsdl2_base_globals;
static bool krkrsdl2_base_globals_captured = false;

// UTF-8 view of a ttstr for the log (ttstr is UTF-16; only the ASCII globals we
// care about are printed, the rest are truncated by maxlen).
static std::string krkrns_utf8_of(const ttstr &s, tjs_uint maxlen)
{
	std::string out;
	for (tjs_uint i = 0; i < s.GetLen() && i < maxlen; ++i)
	{
		tjs_uint32 ch = (tjs_uint32)s[i];
		if (ch < 0x80) out += (char)ch;
		else if (ch < 0x800) { out += (char)(0xC0 | (ch >> 6)); out += (char)(0x80 | (ch & 0x3F)); }
		else { out += (char)(0xE0 | (ch >> 12)); out += (char)(0x80 | ((ch >> 6) & 0x3F)); out += (char)(0x80 | (ch & 0x3F)); }
	}
	return out;
}

void krkrsdl2_capture_base_globals()
{
	if (krkrsdl2_base_globals_captured) return;
	krkrsdl2_base_globals_captured = true;
	std::vector<ttstr> names;
	krkrsdl2_collect_global_names(names);
	for (size_t i = 0; i < names.size(); ++i) krkrsdl2_base_globals.insert(names[i]);
	KRKRNS_LOG("[launcher] base globals captured: %d", (int)krkrsdl2_base_globals.size());
}

// KRKR-ns diagnostic: does `global.Krkr2CompatUtils.loadPlugin` exist right now?
// The KAG compatibility namespace is defined by compat/system/k2compat.tjs (and
// minimally by our own launcher script).  A game that calls it during startup
// fails with `Member "loadPlugin" does not exist`, so log the actual state
// around the session teardown instead of guessing which script defined what.
static const char *krkrns_compat_utils_state()
{
	iTJSDispatch2 *global = TVPGetScriptDispatch();
	if (!global) return "no-global";
	tTJSVariant value;
	const tjs_error err =
		global->PropGet(0, TJS_W("Krkr2CompatUtils"), nullptr, &value, global);
	const char *state = "absent";
	if (TJS_SUCCEEDED(err) && value.Type() == tvtObject && value.AsObjectNoAddRef())
	{
		iTJSDispatch2 *utils = value.AsObjectNoAddRef();
		tTJSVariant member;
		const tjs_error merr =
			utils->PropGet(0, TJS_W("loadPlugin"), nullptr, &member, utils);
		state = (TJS_SUCCEEDED(merr) && member.Type() != tvtVoid)
			? "present" : "missing-member";
	}
	global->Release();
	return state;
}

void krkrsdl2_drop_session_globals(){
	std::vector<ttstr> names;
	krkrsdl2_collect_global_names(names);
	iTJSDispatch2 *global = TVPGetScriptDispatch();
	if (!global) return;
	int dropped = 0, kept = 0;
	std::string sample;
	for (size_t i = 0; i < names.size(); ++i)
	{
		const ttstr &name = names[i];
		if (name.StartsWith(TJS_W("__krkrns_"))) continue; // our own bookkeeping
		if (krkrsdl2_base_globals.find(name) != krkrsdl2_base_globals.end()) continue;
		if (TJS_SUCCEEDED(global->DeleteMember(0, name.c_str(), nullptr, global)))
		{
			++dropped;
			if (sample.size() < 220) sample += krkrns_utf8_of(name, 40) + " ";
		}
		else
		{
			++kept;
		}
	}
	global->Release();
	KRKRNS_LOG("[launcher] dropped %d session globals (%d undeletable): %s",
		dropped, kept, sample.c_str());
}

// Test harness, inert unless sdmc:/switch/KRKR-ns/autocycle.txt exists: a
// running game asks to end itself after a while so the session hand-over
// (end game -> launcher -> next game) can be exercised without touching the UI.
// The launcher script picks the next game in turn under the same marker.
extern void TVPTerminateSync(int code);
static bool krkrsdl2_autocycle_checked = false;
static bool krkrsdl2_autocycle_on = false;
static unsigned krkrsdl2_autocycle_frames = 0;
static unsigned krkrsdl2_autocycle_rounds = 0;
// Read by Storages.getAutocycleRound (StorageIntf.cpp): this counter lives in
// native static storage, so it SURVIVES the in-process engine restart that
// ends a game session -- a TJS-side counter would reset to 0 on the rebuilt
// engine and the harness would pick the first folder forever.
unsigned krkrsdl2_autocycle_round_count() { return krkrsdl2_autocycle_rounds; }
// The harness could be left armed by an aborted test run, and while armed the
// launcher skips the picker and boots a game by itself -- which looks exactly
// like a broken build to whoever picks up the console next.  So it is
// self-limiting: it deletes its own marker after a few sessions, and every run
// therefore starts from the picker no matter what a previous run did.
static const unsigned KRKRNS_AUTOCYCLE_MAX_ROUNDS = 4;
static void krkrsdl2_autocycle_disarm(const char *why)
{
	krkrsdl2_autocycle_on = false;
	if (remove(KRKRNS_BASE_A "/autocycle.txt") == 0)
		KRKRNS_LOG("[autocycle] disarmed (%s), marker deleted", why);
	else
		KRKRNS_LOG("[autocycle] disarmed (%s), marker delete failed", why);
}
void krkrsdl2_service_autocycle()
{
	if (!krkrsdl2_autocycle_checked)
	{
		krkrsdl2_autocycle_checked = true;
		FILE *f = fopen(KRKRNS_BASE_A "/autocycle.txt", "rb");
		if (f)
		{
			fclose(f);
			krkrsdl2_autocycle_on = true;
			KRKRNS_LOG("[autocycle] enabled (max %u sessions)", KRKRNS_AUTOCYCLE_MAX_ROUNDS);
		}
	}
	if (!krkrsdl2_autocycle_on || !krkrsdl2_game_mode)
	{
		krkrsdl2_autocycle_frames = 0;
		return;
	}
	if (++krkrsdl2_autocycle_frames > 20 * 60)
	{
		krkrsdl2_autocycle_frames = 0;
		KRKRNS_LOG("[autocycle] ending game session");
		// Disarm BEFORE ending the session: the launcher script also checks this
		// marker, and with it gone the picker is rebuilt and simply stays up.
		if (++krkrsdl2_autocycle_rounds >= KRKRNS_AUTOCYCLE_MAX_ROUNDS)
			krkrsdl2_autocycle_disarm("round limit reached");
		TVPTerminateSync(0); // the real end-game entry; intercepted while in a game
	}
}

// Where this NRO was launched from (argv[0]); used to restart the application
// when a game session ends (see krkrsdl2_return_to_launcher).
static std::string krkrsdl2_own_path;
void krkrsdl2_set_own_path(const char* path)
{
	if (path && *path) krkrsdl2_own_path = path;
	// Ending a game restarts the NRO only when the loader supports it; log
	// the verdict once so a log alone tells which teardown path a run uses.
	KRKRNS_LOG("[launcher] own path=%s next-load=%d",
		krkrsdl2_own_path.empty() ? "(none)" : krkrsdl2_own_path.c_str(),
		(int)envHasNextLoad());
	// Build stamp: a log then says by itself which binary produced it, so a
	// fix can never be judged against a run of the previous NRO.
	KRKRNS_LOG("[launch] build %s %s", __DATE__, __TIME__);
}

// Some hosts (the emulator) hand the application no argv, so fall back to the
// NRO's usual install locations.  Only an existing file is accepted: passing a
// stale path to envSetNextLoad would chain-load a different copy.
static const char * const krkrsdl2_own_path_candidates[] = {
	KRKRNS_BASE_A "/krkrsdl2.nro",
	"sdmc:/switch/krkrsdl2/krkrsdl2.nro", // legacy install location
	"sdmc:/switch/krkrsdl2.nro",          // legacy install location
};
static bool krkrsdl2_resolve_own_path()
{
	if (!krkrsdl2_own_path.empty()) return true;
	for (size_t i = 0; i < sizeof(krkrsdl2_own_path_candidates) / sizeof(krkrsdl2_own_path_candidates[0]); ++i)
	{
		FILE *f = fopen(krkrsdl2_own_path_candidates[i], "rb");
		if (f)
		{
			fclose(f);
			krkrsdl2_own_path = krkrsdl2_own_path_candidates[i];
			KRKRNS_LOG("[launcher] using fallback NRO path: %s", krkrsdl2_own_path.c_str());
			return true;
		}
	}
	return false;
}
// Project/data paths saved when the game was mounted, restored on return.
static bool krkrsdl2_session_saved = false;
static ttstr krkrsdl2_saved_project_dir;
static tjs_string krkrsdl2_saved_native_project_dir;
static ttstr krkrsdl2_saved_data_path;
static tjs_string krkrsdl2_saved_native_data_path;
static ttstr krkrsdl2_saved_game_dir;

// Implemented in StorageIntf.cpp (file-local static helper there).
extern void krkrsdl2_clear_archive_cache();
// Implemented in psbfile/PsbFilePlugin.cpp (process-wide PSB resource map).
extern void krkrsdl2_psb_clear_resources();
extern void krkrsdl2_psb_stop_preparation();

static void krkrsdl2_get_process_memory(u64 &total, u64 &used)
{
	total = 0;
	used = 0;
	if (R_FAILED(svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0))) total = 0;
	if (R_FAILED(svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0))) used = 0;
}

// Album launches homebrew as a LibraryApplet with a much smaller memory
// budget.  Large KRKR games need application/title-override mode.  Some
// emulators expose an application-sized budget while reporting a generic
// applet type, so accept an independently verified >= 1 GiB process budget.
bool krkrsdl2_can_launch_game()
{
	const AppletType type = appletGetAppletType();
	u64 total = 0, used = 0;
	krkrsdl2_get_process_memory(total, used);
	const bool application = type == AppletType_Application || type == AppletType_SystemApplication;
	const bool enough_memory = total >= 1024ULL * 1024 * 1024;
	KRKRNS_LOG("[mem] launch check: applet=%d total=%llu used=%llu allowed=%d",
		static_cast<int>(type),
		static_cast<unsigned long long>(total),
		static_cast<unsigned long long>(used),
		application || enough_memory);
	return application || enough_memory;
}

static bool krkrsdl2_has_extension(const std::string &name, const char *extension)
{
	const size_t ext_len = strlen(extension);
	if (name.size() < ext_len) return false;
	return strcasecmp(name.c_str() + name.size() - ext_len, extension) == 0;
}

static bool krkrsdl2_safe_path_component(const std::string &name)
{
	return !name.empty() && name != "." && name != ".." && name[0] != '.' &&
		name.find('/') == std::string::npos && name.find('\\') == std::string::npos &&
		name.find(':') == std::string::npos;
}

static bool krkrsdl2_is_directory(const std::string &path)
{
	struct stat info;
	return stat(path.c_str(), &info) == 0 && S_ISDIR(info.st_mode);
}

static std::vector<ttstr> krkrsdl2_sorted_names(
	std::vector<std::pair<std::string, ttstr>> &entries)
{
	std::stable_sort(entries.begin(), entries.end(),
		[](const auto &left, const auto &right) {
			return strcasecmp(left.first.c_str(), right.first.c_str()) < 0;
		});
	std::vector<ttstr> result;
	result.reserve(entries.size());
	for (const auto &entry : entries) result.push_back(entry.second);
	return result;
}

// Preserve the spelling stored on the SD card.  The generic KRKR storage
// lister intentionally lower-cases names for auto-path lookup, which is not
// appropriate for a user-facing browser or for opening an exact archive.
std::vector<ttstr> krkrsdl2_list_game_directories()
{
	std::vector<std::pair<std::string, ttstr>> entries;
	DIR *dir = opendir(krkrsdl2_game_root);
	if (!dir) return {};

	struct dirent *ent;
	while ((ent = readdir(dir)) != nullptr)
	{
		const std::string name(ent->d_name);
		if (!krkrsdl2_safe_path_component(name)) continue;
		if (!krkrsdl2_is_directory(std::string(krkrsdl2_game_root) + "/" + name)) continue;

		tjs_string name16;
		if (!TVPUtf8ToUtf16(name16, name))
		{
			KRKRNS_LOG("[launcher] skipped non-UTF8 directory: %s", name.c_str());
			continue;
		}
		entries.emplace_back(name, ttstr(name16));
	}
	closedir(dir);
	return krkrsdl2_sorted_names(entries);
}

// The entry archive remembered for a game folder (see prepare_xp3_game).
// Returns an empty string when nothing valid is stored.
ttstr krkrsdl2_game_entry_preference(const ttstr &game_directory)
{
	std::string directory8;
	if(!TVPUtf16ToUtf8(directory8, game_directory.AsStdString()) ||
	   !krkrsdl2_safe_path_component(directory8))
		return ttstr();
	const std::string path = std::string(KRKRNS_BASE_A) + "/saves/" + directory8 + "/entry.txt";
	FILE * f = fopen(path.c_str(), "rb");
	if(!f) return ttstr();
	std::string data;
	char buf[256];
	size_t n;
	while((n = fread(buf, 1, sizeof buf, f)) > 0 && data.size() < 512) data.append(buf, n);
	fclose(f);
	while(!data.empty() && (data.back() == 10 || data.back() == 13)) data.pop_back();
	if(data.empty() || data.size() > 256) return ttstr();
	if(!krkrsdl2_safe_path_component(data) || !krkrsdl2_has_extension(data, ".xp3")) return ttstr();
	tjs_string utf16;
	if(!TVPUtf8ToUtf16(utf16, data)) return ttstr();
	return ttstr(utf16);
}

std::vector<ttstr> krkrsdl2_list_game_files(const ttstr &game_directory)
{
	std::string directory8;
	if (!TVPUtf16ToUtf8(directory8, game_directory.AsStdString()) ||
		!krkrsdl2_safe_path_component(directory8)) return {};

	const std::string native_directory = std::string(krkrsdl2_game_root) + "/" + directory8;
	if (!krkrsdl2_is_directory(native_directory)) return {};
	std::vector<std::pair<std::string, ttstr>> entries;
	DIR *dir = opendir(native_directory.c_str());
	if (!dir) return {};

	struct dirent *ent;
	while ((ent = readdir(dir)) != nullptr)
	{
		const std::string name(ent->d_name);
		if (!krkrsdl2_safe_path_component(name)) continue;
		// The KRKR picker exposes scripts and XP3 archives, matching the
		// launchable files shown by Kirikiroid-style front ends.
		if (!krkrsdl2_has_extension(name, ".xp3") &&
			!krkrsdl2_has_extension(name, ".tjs")) continue;
		if (krkrsdl2_is_directory(native_directory + "/" + name)) continue;

		tjs_string name16;
		if (!TVPUtf8ToUtf16(name16, name))
		{
			KRKRNS_LOG("[launcher] skipped non-UTF8 name: %s", name.c_str());
			continue;
		}
		entries.emplace_back(name, ttstr(name16));
	}
	closedir(dir);
	return krkrsdl2_sorted_names(entries);
}

static ttstr krkrsdl2_archive_path(const ttstr &file)
{
	return krkrsdl2_game_dir + file + TJS_W(">");
}

// Select and prepare one exact XP3.  Sibling archives become resource paths,
// while the selected archive is mounted last and its own startup.tjs is
// executed explicitly by Storages.launchXP3.  Game data remains read-only;
// saves are redirected to a separate per-game SD directory.
ttstr krkrsdl2_prepare_xp3_game(const ttstr &game_directory, const ttstr &selected)
{
	if (krkrsdl2_game_mode)
		throw eTJSError(TJS_W("A KRKR game is already running"));

#ifdef __SWITCH__
	// The game is about to create its own window.  Switch SDL scans out only
	// one native window, so the launcher's (hidden) window must give up its
	// SDL window/renderer first or the game presents into the void and the
	// screen stays black.  The launcher TJS object survives with null native
	// pointers; the in-process restart at session end rebuilds it.
	for (TVPWindowWindow *win : krkrsdl2_live_windows)
	{
		win->ReleaseNativeForSwitch();
	}
#endif

	// Remember the process' base global set once (before the first game runs).
	// Ending a session later drops everything the game and the KAG
	// compatibility layer added on top; without that the next game sees stale
	// globals pointing at objects destroyed with the previous window
	// ("The object is already invalidated" from k2compat/utils).
	krkrsdl2_capture_base_globals();
	// Arm the probes for EVERY game, not just the ones after the first session
	// boundary.  Arming them only at teardown made the two sessions
	// incomparable: the first game produced no probe results at all, so "game 2
	// has unresolved names" could not be told apart from "every game has them".
	{
		extern void GraphicsLoaderResetSessionProbe();
		extern void krkrsdl2_arm_miss_probe();
		GraphicsLoaderResetSessionProbe();
		krkrsdl2_arm_miss_probe();
	}
	// The compat namespace is repaired at each session end, so log it here too:
	// this is the state the game is about to boot with, and a `missing-member`
	// reading is exactly what produces
	// `Member "loadPlugin" does not exist` from KAGLoadScriptOnce.
	KRKRNS_LOG("[compat] namespace at game mount: %s", krkrns_compat_utils_state());

	std::string directory8;
	std::string selected8;
	if (!TVPUtf16ToUtf8(directory8, game_directory.AsStdString()) ||
		!krkrsdl2_safe_path_component(directory8))
		throw eTJSError(TJS_W("Invalid KRKR game directory"));
	if (!TVPUtf16ToUtf8(selected8, selected.AsStdString()) ||
		!krkrsdl2_safe_path_component(selected8) || !krkrsdl2_has_extension(selected8, ".xp3"))
		throw eTJSError(TJS_W("Invalid XP3 entry name"));

	const std::string native_game_dir = std::string(krkrsdl2_game_root) + "/" + directory8;
	if (!krkrsdl2_is_directory(native_game_dir))
		throw eTJSError(TJS_W("The selected KRKR game directory does not exist"));
	tjs_string game_dir16;
	if (!TVPUtf8ToUtf16(game_dir16, native_game_dir + "/"))
		throw eTJSError(TJS_W("Cannot encode the KRKR game directory"));
	krkrsdl2_game_dir = ttstr(game_dir16);

	const auto files = krkrsdl2_list_game_files(game_directory);
	bool found = false;
	bool selected_is_supported = false;
	std::vector<ttstr> archives;
	for (const auto &file : files)
	{
		std::string file8;
		if (!TVPUtf16ToUtf8(file8, file.AsStdString())) continue;
		if (!krkrsdl2_has_extension(file8, ".xp3")) continue;
		const bool is_selected = file == selected;
		if (is_selected) found = true;

		// Archive format is content-driven.  Kirikiroid-compatible games can
		// deliberately give a standard 7-Zip resource package an .xp3 suffix.
		// Accept both formats implemented by this runtime and skip only truly
		// unsupported siblings; game files remain untouched.
		const ttstr archive_storage = TVPNormalizeStorageName(krkrsdl2_game_dir + file);
		if (!TVPIsXP3Archive(archive_storage) && !TVPIs7ZArchive(archive_storage))
		{
			KRKRNS_LOG("[launcher] skipped unsupported archive sibling: %s", file8.c_str());
			continue;
		}
		archives.push_back(file);
		if (is_selected) selected_is_supported = true;
	}
	if (!found) throw eTJSError(TJS_W("The selected XP3 file does not exist"));
	if (!selected_is_supported) throw eTJSError(TJS_W("The selected file is not a supported archive"));

	// Queue the resource paths, but expose them only AFTER sibling patch.tjs.
	// Kirikiroid boot patches probe loose files before KAG installs auto paths;
	// eagerly indexing archives makes those probes match internal scripts and
	// can run delayed modules before their game globals have been initialized.
	krkrsdl2_game_autopaths.clear();
	for (const auto &file : archives)
		if (file != selected)
		{
			const ttstr ap = krkrsdl2_archive_path(file);
			krkrsdl2_game_autopaths.push_back(ap);
		}
	{
		const ttstr ap = krkrsdl2_archive_path(selected);
		krkrsdl2_game_autopaths.push_back(ap);
	}

	mkdir(KRKRNS_BASE_A "/saves", 0777);
	const std::string native_save = KRKRNS_BASE_A "/saves/" + directory8;
	mkdir(native_save.c_str(), 0777);
	// Remember the archive that was mounted as the entry: a Chinese
	// localisation ships as its own archive next to the original data.xp3 and
	// would otherwise have to be picked again on every boot.  The launcher
	// reads this back through Storages.getPreferredGameEntry().
	{
		FILE * entryFile = fopen((native_save + "/entry.txt").c_str(), "wb");
		if(entryFile)
		{
			fwrite(selected8.c_str(), 1, selected8.size(), entryFile);
			fputc(10, entryFile);
			fclose(entryFile);
		}
	}
	tjs_string save16;
	if (!TVPUtf8ToUtf16(save16, native_save + "/"))
		throw eTJSError(TJS_W("Cannot encode the KRKR save path"));

	krkrsdl2_game_mode = true;
	krkrsdl2_resource_policy_select_renderer(native_game_dir.c_str());
	krkrsdl2_resource_policy_begin_session();
	krkrsdl2_game_had_window = false; // a window close before the game's own
	                                  // window exists is not a quit
	krkrsdl2_saved_project_dir = TVPProjectDir;
	krkrsdl2_saved_native_project_dir = TVPNativeProjectDir;
	krkrsdl2_saved_data_path = TVPDataPath;
	krkrsdl2_saved_native_data_path = TVPNativeDataPath;
	krkrsdl2_saved_game_dir = krkrsdl2_game_dir;
	krkrsdl2_session_saved = true;
	TVPProjectDir = TVPNormalizeStorageName(krkrsdl2_game_dir);
	TVPNativeProjectDir = krkrsdl2_game_dir.AsStdString();
	TVPDataPath = TVPNormalizeStorageName(ttstr(save16));
	TVPNativeDataPath = save16;
	TVPSetCurrentDirectory(krkrsdl2_game_dir);
	chdir(native_game_dir.c_str());

	KRKRNS_LOG("[launch] console-thread-fix-2 (lazy decode threads)");
	KRKRNS_LOG("[launcher] launching directory/file: %s/%s", directory8.c_str(), selected8.c_str());
	KRKRNS_LOG("[launcher] save path: %s/", native_save.c_str());
	return krkrsdl2_archive_path(selected) + TJS_W("startup.tjs");
}

void krkrsdl2_mount_xp3_resources()
{
	// Drop the decoded-image cache the launcher filled with its artwork and
	// previews.  The game's boot needs the memory more than the picker does
	// (a real console failed to start the game's first sound decode thread
	// with only ~15MB free, while the launcher held ~90MB of surfaces); the
	// picker rebuilds lazily when it is shown again.
	TVPClearGraphicCache();

	// The launcher's entry archive is the game itself; tell the storage layer
	// so its files win over the sibling resource packages (see
	// krkrns_set_primary_archive in StorageIntf.cpp).
	extern void krkrns_set_primary_archive(const ttstr & archive_autopath);
	if (!krkrsdl2_game_autopaths.empty())
		krkrns_set_primary_archive(krkrsdl2_game_autopaths.back());

	// Keep the existing resource priority: siblings first, selected entry last.
	for (const auto &path : krkrsdl2_game_autopaths)
		TVPAddAutoPath(path);

	// The portable NRO contains the compatibility layer used by the verified
	// emulator build, so a real console only needs this NRO and untouched game
	// archives.  Keep the SD patch directory last so users can override a
	// bundled shim without rebuilding the application.
	//
	// The auto-path table is a hash table keyed by file name and the *last*
	// path wins, and TVPAddAutoPath ignores a path that is already listed.
	// Both of ours survive from the previous game session, so without the
	// explicit remove the second game's own system/k2compat.tjs and
	// system/win32dialog.tjs (KAG ships desktop copies of both) would be
	// appended after them and shadow our Switch stubs — the engine then loads
	// the desktop versions and KAG boot dies on the unavailable plugins.
	{
		const ttstr compat_path(TJS_W("file://?/romfs:/compat/system/"));
		const ttstr patch_path(KRKRNS_BASE_U TJS_W("/patch/system/"));
		TVPRemoveAutoPath(compat_path);
		TVPRemoveAutoPath(patch_path);
		mkdir(KRKRNS_BASE_A "/patch", 0777);
		mkdir(KRKRNS_BASE_A "/patch/system", 0777);
		TVPAddAutoPath(compat_path);
		TVPAddAutoPath(patch_path);
	}

	// The auto-path list at this instant decides which archive every unqualified
	// game resource name resolves to, so record exactly what it holds.
	{
		extern void krkrsdl2_log_autopath_state(const char *);
		krkrsdl2_log_autopath_state("at game mount");
	}

	// Kirikiroid2-compatible distributions ship their own compat layer at
	// k2compat/k2compat.tjs (it removes MenuItem/Window.menu when menu.dll is
	// absent so KAGEX titles use their own TJS menu model, and provides the
	// rest of the KAG2/Menu compatibility).  Our romfs fallback stub shadows
	// that path's basename, so record the distribution's own storage name for
	// the session: compat/system/k2compat.tjs executes it before installing
	// its fallback, exactly like Kirikiroid2 runs the shipped layer.
	{
		ttstr layer;
		for (const auto &ap : krkrsdl2_game_autopaths)
		{
			const ttstr cand = ap + TJS_W("k2compat/k2compat.tjs");
			if (TVPIsExistentStorageNoSearch(cand))
			{
				layer = cand;
				break;
			}
		}
		TVPExecuteScript(ttstr(TJS_W("global.__krkrns_game_k2compat = \"")) + layer + TJS_W("\";"));
		KRKRNS_LOG("[compat] game k2compat layer: %s",
			layer.IsEmpty() ? "absent" : "found");
	}
}

// Free any window form that still owns the single native window, even one that
// was already removed from the engine's window list: some close paths only mark
// the form for deletion without running the frame that frees it.  libnx allows
// one window, so without this the launcher (or the next game) cannot create its
// own and fails with "Switch only supports one window".
//
// The intrusive list pointers are cleared BEFORE deleting so the destructor
// cannot hand a half-freed neighbour back, and each form is deleted at most
// once (deleting a stale pointer here would be a use-after-free crash).
void krkrsdl2_release_leftover_windows()
{
	for (tjs_int guard = 0; guard < 8 && TVPGetWindowCount() > 0; ++guard)
	{
		tTJSNI_Window *w = TVPGetWindowListAt(0);
		if (!w) break;
		iTJSDispatch2 *owner = w->GetOwnerNoAddRef();
		// Invalidation breaks Window/menu-root references and can release the
		// last owner reference. Keep its native instance alive through fallback.
		tTJSVariant ownerGuard(owner, owner);
		if (owner)
		{
			try
			{
				tTJSVariantClosure clo(owner);
				clo.Invalidate(0, nullptr, nullptr, clo.ObjThis);
			}
			catch (...)
			{
				// A script finalize runs before native invalidation. If it
				// throws, the window remains registered and retrying through
				// the game's exceptionHandler never reaches the engine restart.
				KRKRNS_LOG("[reinit] window script invalidation threw; continuing native cleanup");
			}
		}
		if (TVPGetWindowCount() > 0 && TVPGetWindowListAt(0) == w)
		{
			try
			{
				w->Invalidate();
			}
			catch (...)
			{
				// BaseWindow unregisters itself before releasing its children.
				// A failing child must still give up the native form and must
				// not leave the old native instance pointing at the freed form.
				KRKRNS_LOG("[reinit] native window invalidation threw; releasing remaining form");
				TTVPWindowForm *form = w->GetForm();
				w->NotifyWindowClose();
				if (form) form->InvalidateClose();
			}
			if (TVPGetWindowCount() > 0 && TVPGetWindowListAt(0) == w)
			{
				KRKRNS_LOG("[reinit] window registry did not advance; stopping window cleanup");
				break;
			}
		}
	}
	for (int pass = 0; pass < 2; ++pass)
	{
		TVPWindowWindow *w = _currentWindowWindow;
		_currentWindowWindow = nullptr;
		if (w) w->InvalidateClose();
		w = _lastWindowWindow;
		_lastWindowWindow = nullptr;
		if (w) w->InvalidateClose();
	}
}

// Undo everything krkrsdl2_prepare_xp3_game() did and rebuild the picker.
// Runs on the main loop (see Application::Run) after a quit request.
void krkrsdl2_return_to_launcher()
{
	krkrnsPress.pending = false;
	// End the software session before destroying any GPU lease: releasing
	// E-mote during teardown must not restore FastLoad in the launcher.
	krkrsdl2_resource_policy_end_session();
	KRKRNS_STAGE("return to launcher");
	KRKRNS_LOG("[launcher] ending game session, returning to launcher");
	// From here on the engine (or the whole process) is going away.  Block
	// first-time render-backend selection: E-mote destructors fire during the
	// coming script-engine shutdown and used to trigger a GL context creation
	// plus self-test right in the middle of system teardown, which crashed the
	// real device before the chain restart could happen.  The in-process
	// rebuild clears this again once the fresh engine is up.
	krkrsdl2_engine_teardown_active = true;
	// The game window is still alive here, which is the only safe moment to
	// destroy E-mote's private GL context.  SDL keeps a destroyed window
	// referenced until the contexts built for it are gone, so leaving it alive
	// made the next session block while creating its window (the emulator hung
	// right after "drop plugin-side session caches" on every exit once E-mote
	// was running on the GPU).
	krkrsdl3::TVPReleaseRenderBackendForSessionEnd();

	// Preferred: restart the application.  Re-using one process/TJS engine
	// across games is fragile — game boot scripts define classes and globals
	// every time and expect a pristine engine.  On a real console libnx can
	// chain-load this same NRO, which both resets the engine completely and
	// lands on the launcher (the first screen).
	//
	// REALITY CHECK (device, 2026-09-12): even with a fully clean C++
	// teardown ([shutdown] complete in the log), the chain-restarted instance
	// died inside its own romfsInit, and once one session had run, every
	// subsequent launch (even direct from hbmenu) crashed the same way -- the
	// hbloader process carries the previous session's state.  The chain load
	// is therefore OFF by default; the in-process rebuild below is the same
	// code path the emulator uses and is verified end-to-end.  Create
	// sdmc:/switch/KRKR-ns/chainload.txt to experiment with it again.
	bool wantChainLoad = false;
	if (FILE* f = fopen(KRKRNS_BASE_A "/chainload.txt", "rb"))
	{
		fclose(f);
		wantChainLoad = true;
	}
	if (wantChainLoad && envHasNextLoad() && krkrsdl2_resolve_own_path())
	{
		if (R_SUCCEEDED(envSetNextLoad(krkrsdl2_own_path.c_str(), krkrsdl2_own_path.c_str())))
		{
			KRKRNS_LOG("[launcher] restarting application: %s", krkrsdl2_own_path.c_str());
			Application->Terminate();
			return;
		}
		KRKRNS_LOG("[launcher] envSetNextLoad failed, using in-process restart");
	}

	// In-process restart: rebuild the engine from scratch rather than patching
	// this one back into shape.
	//
	// The old approach cleaned the live engine (drop the game's auto paths,
	// remove the globals it added, repair the compat namespace) and every defect
	// in that cleanup leaked into the next game -- the second game showing the
	// first game's art, unresolved resources, stale globals, "Member ... does
	// not exist".  A fresh engine removes the entire class of bug instead of
	// chasing each symptom, and gives the same guarantee the console gets from
	// chain-loading the NRO: the launcher is the first screen of a new engine.
	//
	// Order matters.  The windows are script objects owned by the engine being
	// torn down, so release them while it is still alive; then signal the main
	// loop, which performs the teardown-and-rebuild outside this call stack
	// (doing it here would free the engine underneath the running frame).
	KRKRNS_STAGE("teardown: request engine restart");
	TVPTerminateOnWindowClose = false;
	// Ask the application to terminate, exactly as the console chain-load path
	// above does.  process_events() leaves the loop on IsTarminate(), i.e. on
	// tarminate_ -- which ONLY Terminate() sets.  Setting TVPTerminated instead
	// did nothing here: the main loop kept running, the rebuild was never
	// reached, and the game stayed on screen instead of returning to the menu.
	//
	// Only the signal happens here.  The engine teardown cannot run at this
	// point: this code is reached from inside a script callback, so the frame is
	// still on the stack and ::Application is still in use by process_events().
	// krkrsdl2_reinitialize_engine() does the teardown once the loop has left.
	Application->Terminate();
	krkrsdl2_engine_reinit_wanted = true;
	KRKRNS_LOG("[launcher] engine restart requested; main loop will rebuild");
	return;
}

// Called once before the normal startup-script resolver.  Always start the
// built-in browser; a game is mounted only after the user chooses an XP3.
#ifdef __SWITCH__
// KRKR-ns diagnostic heartbeat: proves the log thread keeps writing while the
// main thread is stuck (heartbeats continue) or stops (crashed).
static char krkrsdl2_stage_buf[2][224];
static volatile int krkrsdl2_stage_idx = 0;
static volatile unsigned krkrsdl2_stage_version = 0; // bumped on every set
static volatile unsigned long long krkrsdl2_main_tick_val = 0;
void krkrsdl2_heartbeat_main_progress() { krkrsdl2_main_tick_val++; }
unsigned long long krkrsdl2_heartbeat_main_tick() { return krkrsdl2_main_tick_val; }
static volatile unsigned krkrsdl2_frozen_version = 0; // last version seen by watchdog
static volatile int krkrsdl2_frozen_ticks = 0;       // watchdog consecutive same-version beats
static volatile bool krkrsdl2_watchdog_kick = false;
// Per-thread breadcrumbs.  The single stage above only remembers the last
// writer, which is useless when the thread that touches a bad pointer is not
// the main thread (2026-11-07: LimeLight_lj died with Ryujinx reporting a guest
// InvalidMemoryRegionException while the stage still read "opened").  Every
// thread publishes its own stage into a fixed slot table and the heartbeat dumps
// the table, so the last beats before a crash name the failing thread.
struct KrkrNSStageSlot
{
    std::atomic<unsigned long long> tid{0};
    std::atomic<unsigned> tick{0};
    char name[24] = {};
    char stage[96] = {};
};
static KrkrNSStageSlot krkrsdl2_stage_slots[16];
static thread_local KrkrNSStageSlot* krkrsdl2_stage_slot = nullptr;

static KrkrNSStageSlot* krkrsdl2_claim_stage_slot()
{
    const unsigned long long tid = SDL_ThreadID();
    for (auto& slot : krkrsdl2_stage_slots)
        if (slot.tid.load(std::memory_order_acquire) == tid) return &slot;
    for (auto& slot : krkrsdl2_stage_slots)
    {
        unsigned long long expected = 0;
        if (slot.tid.compare_exchange_strong(expected, tid)) return &slot;
    }
    // Table full: take the least recently updated slot so live threads keep
    // their identity instead of every new thread stealing slot 0.
    KrkrNSStageSlot* oldest = &krkrsdl2_stage_slots[0];
    for (auto& slot : krkrsdl2_stage_slots)
        if (slot.tick.load(std::memory_order_relaxed) < oldest->tick.load(std::memory_order_relaxed)) oldest = &slot;
    oldest->name[0] = 0;
    oldest->stage[0] = 0;
    oldest->tid.store(tid, std::memory_order_release);
    return oldest;
}
static KrkrNSStageSlot* krkrsdl2_stage_slot_for_this_thread()
{
    if (!krkrsdl2_stage_slot) krkrsdl2_stage_slot = krkrsdl2_claim_stage_slot();
    return krkrsdl2_stage_slot;
}
void krkrsdl2_set_stage_thread_name(const char* name)
{
    auto* slot = krkrsdl2_stage_slot_for_this_thread();
    int i = 0;
    for (; name[i] && i < (int)sizeof(slot->name) - 1; ++i) slot->name[i] = name[i];
    slot->name[i] = 0;
}
void krkrsdl2_log_stage_table()
{
    for (auto& slot : krkrsdl2_stage_slots)
    {
        const unsigned long long tid = slot.tid.load(std::memory_order_acquire);
        if (!tid) continue;
        const unsigned tick = slot.tick.load(std::memory_order_relaxed);
        const unsigned age = tick ? (SDL_GetTicks() - tick) / 1000u : 0u;
        KRKRNS_LOG("[stage] tid=%llu name=%s age=%us stage=%s", tid, slot.name, age, slot.stage);
    }
}
void krkrsdl2_set_stage(const char* stage)
{
    const int next = krkrsdl2_stage_idx ^ 1;
    char* dst = krkrsdl2_stage_buf[next];
    int i = 0;
    for (; stage[i] && i < 200; ++i) dst[i] = stage[i];
    dst[i] = 0;
    krkrsdl2_stage_idx = next;
    krkrsdl2_stage_version++;
    // Publish the same text into this thread's slot for the crash breadcrumb
    // table (the last global writer says nothing when another thread faults).
    auto* slot = krkrsdl2_stage_slot_for_this_thread();
    i = 0;
    for (; stage[i] && i < (int)sizeof(slot->stage) - 1; ++i) slot->stage[i] = stage[i];
    slot->stage[i] = 0;
    slot->tick.store(SDL_GetTicks(), std::memory_order_relaxed);
}
const char* krkrsdl2_get_stage() { return krkrsdl2_stage_buf[krkrsdl2_stage_idx]; }

static int krkrsdl2_heartbeat_thread(void* /*unused*/)
{
    krkrsdl2_set_stage_thread_name("heartbeat");
    int n = 0;
    unsigned long long lastMain = 0;
    int mainStill = 0;
    while (!krkrsdl2_log_shutdown)
    {
        SDL_Delay(3000);
        if (krkrsdl2_log_shutdown) break;
        const unsigned long long nowMain = krkrsdl2_heartbeat_main_tick();
        if (nowMain == lastMain) ++mainStill; else mainStill = 0;
        lastMain = nowMain;
        KRKRNS_LOG("[heartbeat] alive %d stage=[%s] main=%s",
                   ++n, krkrsdl2_get_stage(),
                   mainStill >= 2 ? "STALLED" : "ok");
        // Name every live thread's current stage: a guest fault on the audio
        // decode or image thread must be visible in the last beat before the
        // process dies.
        krkrsdl2_log_stage_table();
        if (mainStill >= 2)
        {
            KRKRNS_LOG("[heartbeat] MAIN THREAD STALLED for at least %d seconds "
                       "-- last stage=%s, tick=%llu",
                       mainStill * 3, krkrsdl2_get_stage(),
                       (unsigned long long)lastMain);
        }
        if (krkrsdl2_stage_version == krkrsdl2_frozen_version)
        {
            ++krkrsdl2_frozen_ticks;
        }
        else
        {
            krkrsdl2_frozen_version = krkrsdl2_stage_version;
            krkrsdl2_frozen_ticks = 0;
            krkrsdl2_watchdog_kick = false;
        }
    }
    return 0;
}



static void krkrsdl2_start_heartbeat()
{
    static bool started = false;
    if (started) return;
    started = true;
    SDL_Thread* thread = SDL_CreateThread(krkrsdl2_heartbeat_thread, "krkr-heartbeat", nullptr);
    (void)thread; // detached by design; lives for the process lifetime
}
#endif

void switch_game_mount(void)
{
	mkdir("sdmc:/switch/KRKR-ns", 0777);
	mkdir(krkrsdl2_game_root, 0777);
	krkrsdl2_game_mode = false;
	TVPStartupScriptName = ttstr(TJS_W("file://?/romfs:/startup.tjs"));
	// The launcher owns the library scan. Counting folders here would traverse
	// the same SD directory again solely for a diagnostic message.
	KRKRNS_LOG("[launcher] browser mode; library scan deferred to launcher");
}
#endif

// One-time platform bring-up.  This MUST NOT run twice: romfsInit() and
// socketInitializeDefault() take references that are never balanced again, and
// the diagnostics heartbeat is a detached thread.  The engine restart path
// therefore calls only krkrsdl2_create_engine() below.
static void krkrsdl2_init_platform_once()
{
	KRKRNS_LOG("[ns] init_platform: entry");
	KRKRNS_LOG("[ns] BUILD=REALMEM1(full-memory-guard)");
#ifdef __SWITCH__
	krkrsdl2_start_heartbeat();
	static AppletHookCookie gamepadAppletHook;
	appletHook(&gamepadAppletHook, switch_gamepad_applet_event, nullptr);
#endif
#ifdef __SWITCH__
	{
		// libnx initializes the applet service before main().  Calling
		// appletInitialize() again adds a service reference which is never
		// balanced by the automatic shutdown path.
		u64 total = 0, used = 0;
		krkrsdl2_get_process_memory(total, used);
		KRKRNS_LOG("[ns] applet=%d process-memory total=%llu used=%llu",
			static_cast<int>(appletGetAppletType()),
			static_cast<unsigned long long>(total),
			static_cast<unsigned long long>(used));
	}
	{
		KRKRNS_LOG("[ns] calling romfsInit (file-backed engine data)");
		Result r = romfsInit();
		KRKRNS_LOG("[ns] romfsInit result: 0x%x", (unsigned int)r);
		DIR *d = opendir("romfs:/");
		if (d) {
			int n = 0;
			struct dirent *ent;
			while ((ent = readdir(d)) != nullptr) {
				KRKRNS_LOG("[ns] romfs entry: [%s]", ent->d_name);
				n++;
			}
			closedir(d);
			KRKRNS_LOG("[ns] romfs opendir ok, %d entries", n);
		} else {
			KRKRNS_LOG("[ns] romfs opendir FAILED");
		}
		// direct file open probe
		FILE *fp = fopen("romfs:/startup.tjs", "rb");
		if (fp) {
			char buf[128] = {0};
			size_t r = fread(buf, 1, sizeof(buf) - 1, fp);
			fclose(fp);
			KRKRNS_LOG("[ns] fopen romfs:/startup.tjs ok, read %d bytes: [%s]", (int)r, buf);
		} else {
			KRKRNS_LOG("[ns] fopen romfs:/startup.tjs FAILED, errno=%d", errno);
		}
	}
	// make the game data (RomFS) the process working directory,
	// so relative storage names ("file://./") resolve to the game data
	chdir("romfs:/");
	KRKRNS_LOG("[ns] chdir(romfs:/) ok");
	// ensure the save/config directory exists
	mkdir("sdmc:/switch", 0777);
	mkdir("sdmc:/switch/KRKR-ns", 0777);
	mkdir(krkrsdl2_game_root, 0777);
	KRKRNS_LOG("[ns] sdmc save dir ensured");
	socketInitializeDefault();
	KRKRNS_LOG("[ns] socketInitializeDefault ok");
	nxlinkStdio();
	KRKRNS_LOG("[ns] nxlinkStdio ok");
	// KRKR-ns patch: seed the engine's auto-path with the game data root
	// (RomFS) so storage resolution does not depend on the relative
	// current-directory machinery.
	extern void TVPAddAutoPath(const ttstr &name);
	TVPAddAutoPath(TJS_W("file://?/romfs:/"));
	KRKRNS_LOG("[ns] auto path seeded");
#endif

	SDL_setenv("VITA_DISABLE_TOUCH_BACK", "1", 1);
	SDL_setenv("DBUS_FATAL_WARNINGS", "0", 0);

#ifdef _WIN32
#ifdef SDL_HINT_AUDIODRIVER
	SDL_SetHintWithPriority(SDL_HINT_AUDIODRIVER, "directsound", SDL_HINT_DEFAULT);
#endif
#ifdef SDL_HINT_IME_SHOW_UI
	SDL_SetHintWithPriority(SDL_HINT_IME_SHOW_UI, "1", SDL_HINT_DEFAULT);
#endif
#endif

#ifdef TVP_LOG_TO_COMMANDLINE_CONSOLE
	SDL_LogSetPriority(SDL_LOG_CATEGORY_APPLICATION, SDL_LOG_PRIORITY_VERBOSE);
#endif

	KRKRNS_LOG("[ns] before TVPLoadMessage");
	TVPLoadMessage();
	KRKRNS_LOG("[ns] TVPLoadMessage ok");

#ifdef _WIN32
	SDL_SetWindowsMessageHook(sdl_windows_message_hook, nullptr);
#endif
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
	SDL_AddEventWatch(sdl_event_watch, nullptr);
#endif
}

// Build the engine and run its startup sequence up to the startup script.
// Called once from main() and again on every in-process engine restart.
static bool krkrsdl2_create_engine()
{
	KRKRNS_LOG("[ns] before new tTVPApplication()");
	// Reserve heap headroom before the first engine allocation so the block is
	// contiguous: released back to the allocator the first time a session runs
	krkrsdl2_install_crash_handler();
	::Application = new tTVPApplication();
	KRKRNS_LOG("[ns] tTVPApplication created");
	bool ret;
	try {
		ret = ::Application->StartApplication(_argc, _wargv);
	} catch (...) {
#ifdef KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD
		// Startup's execution guard has unwound, but main() can return
		// directly from this failure without reaching the normal cleanup.
		::Application->StopAsyncImageLoader();
#endif
		throw;
	}
#ifdef KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD
	if (ret) ::Application->StopAsyncImageLoader();
#endif
	KRKRNS_LOG("[ns] StartApplication returned %d", (int)ret);
	return !!ret;
}

bool krkrsdl2_init_platform(void)
{
	krkrsdl2_init_platform_once();
	return krkrsdl2_create_engine();
}

// Restart the engine in this process.
//
// Hosts without next-load support (the emulator reports next-load=0 and passes
// no argv) cannot chain-load this NRO, so returning to the launcher used to
// mean patching the live engine back into shape -- removing the finished game's
// auto paths, dropping the globals it added, repairing the compat namespace and
// so on.  Every defect in that cleanup leaked into the next game (the second
// game showing the first game's art, missing resources, stale globals).
//
// Instead, tear the engine down and build a new one exactly like main() does at
// startup.  The launcher is then the first screen of a pristine engine, which is
// the same guarantee the real console gets from the chain-load restart.
static void krkrsdl2_reinitialize_engine()
{
#ifdef KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD
	if (::Application) ::Application->StopAsyncImageLoader();
#endif
	krkrsdl2_resource_policy_end_session();
	KRKRNS_STAGE("reinit: begin");
	KRKRNS_LOG("[reinit] ===== restarting engine in-process =====");
	// The game window and its GL context are already gone here.  Guard the whole
	// restart, not just one step: any plugin call that reaches a GPU backend while
	// this is false makes the context current on a dead window and the process
	// hangs (observed right after "drop plugin-side session caches" when an
	// E-mote target or a layer completion touched the retired context).
	// Cleared again at the end of the restart, before the new engine runs.
	krkrsdl2_engine_teardown_active = true;

	// KRKR-ns: Application is NOT destroyed here.  It owns the window list,
	// but the windows are script objects of the engine that is still alive, and
	// its destructor is not the only thing that runs: TJS finalizers executed
	// by step 5 log through Application->PrintConsole, and with Application
	// already gone that call crashed (guest dump: PrintConsole ->
	// tTJSString::~tTJSString, address 0).  The reference order is engine
	// teardown first, application last.  Only the window registry is cleared
	// here, which is what the original comment was after.
	KRKRNS_LOG("[reinit] step 1: detach windows from the application");
	krkrsdl2_release_leftover_windows();

	// Release the engine-side caches that hold decoded/parsed data.  Doing this
	// before the script engine shuts down keeps every owner alive while its
	// contents are freed.
	//
	// The decoded-image cache is keyed by the NAME AS REQUESTED (checked before
	// auto-path resolution), so two games that share a filename share a cache
	// slot: without this clear, the second game receives the first game's
	// decoded image for that name -- art from the wrong game, which reads as
	// "resources missing".  The audio stack keeps buffers/settings of the
	// finished game and is re-created on demand by the rebuilt engine.
	KRKRNS_LOG("[reinit] step 2: release engine caches");
	{
		extern void krkrsdl2_clear_archive_cache();
		krkrsdl2_clear_archive_cache();
	}
	{
		extern void krkrsdl2_psb_clear_resources();
		krkrsdl2_psb_clear_resources();
	}
	{
		extern void TVPClearGraphicCache();
		TVPClearGraphicCache();
	}
#ifdef KRKRSDL2_ENABLE_KAGPARSER
	{
		// KAG caches scenarios by the requested name, such as first.ks, before
		// resolving the current game's storage paths. A new script engine does
		// not own this process-global cache, so the next game would execute the
		// previous game's scenario when both request the same name.
		extern void TVPClearScnearioCache();
		TVPClearScnearioCache();
		KRKRNS_LOG("[reinit] KAG scenario cache cleared");
	}
#endif
	{
#ifdef TVP_FAUDIO_IMPLEMENT
		// WaveIntf creates QueueSoundBuffer on this build.  The legacy
		// DirectSound release only visits a different, unused buffer list.
		extern void TVPReleaseQueueSoundBuffers();
		TVPReleaseQueueSoundBuffers();
#else
		extern void TVPReleaseDirectSound();
		TVPReleaseDirectSound();
#endif
	}

	// Plugins register classes into the script engine, so unregister them while
	// the engine is still alive; their records would otherwise make the next
	// Plugins.link fail with "Already registerd class.".
	KRKRNS_LOG("[reinit] step 3: unload plugins");
	{
		extern void TVPUnloadBuiltinPlugins();
		TVPUnloadBuiltinPlugins();
	}

	// Shut the script engine down and forget that it ever ran.  TVPUninitScriptEngine
	// is guarded by a one-shot latch and TVPInitScriptEngine by an init latch;
	// both must be cleared or the restart below would be a silent no-op.
	//
	// Plugin-owned caches must be dropped FIRST: they hold script objects from
	// the engine about to die, survive in statics, and are reached again by the
	// next game.  E-mote caches its work layer that way, which produced a
	// dangling object and a null dereference inside
	// tTJSObjectProxy::PropGet -> tTJSCustomObject::Find.
	KRKRNS_LOG("[reinit] step 4: drop plugin-side session caches");
	{
		// The E-mote render backend caches SDL textures/targets built against
		// the renderer that just died with the old engine.  Its own
		// "renderer changed" check compares pointers, and the allocator often
		// reuses the same address, so reset it explicitly.
		krkrsdl3::TVPResetRenderBackendForEngineRestart();
	}
	KRKRNS_LOG("[reinit] step 5: shutdown script engine");	{
		// Script-registered continuous handlers live in a process-global
		// vector (EventIntf.cpp) that only process exit clears.  Left in
		// place, the rebuilt session's event delivery calls the dead engine's
		// closures: the device log showed the finished game's k2compat
		// GFX_Motion tick running in the launcher session and then dying
		// natively.  Drop them while the old engine can still Release them.
		extern void TVPClearContinuousHandlers();
		TVPClearContinuousHandlers();
		// Timer callbacks and queued idle events also retain script owners.
		// Stop the producer before releasing the queues; a fresh timer thread
		// is created lazily by the next engine's Timer constructors.
		tTVPTimerThread::Uninit();
		TVPClearEventsForEngineRestart();
		KRKRNS_LOG("[reinit] script timers and pending events cleared");
		// Same reasoning for the video-overlay registry: it is process-global
		// and must not hand the next session an overlay the game leaked.
		TVPClearVideoOverlays();
		extern void krkrsdl2_reset_script_engine_for_restart();
		krkrsdl2_reset_script_engine_for_restart();
	}
	// The script engine is down, so nothing can log through it any more: this
	// is the first point at which Application (and the windows it owns) may go
	// away without a finalizer calling into it.  See the note on step 1.
	KRKRNS_LOG("[reinit] step 5b: destroy application");
	delete ::Application;
	::Application = nullptr;
	{
		// Private fonts are process-global in the SDL FreeType backend, while
		// Kirikiroid2's normal one-title process lifetime makes them game-local.
		// The default rasterizer and its LastBitmap/Face state are also globals,
		// so explicitly retire those before deleting the catalog streams.
		TVPResetFontRasterizersForEngineRestart();
		KRKRNS_LOG("[reinit] font rasterizers reset");
		// Otherwise two games shipping different fonts under the same filename
		// collide and the second title fails with "Font ... cannot be used".
		extern void TVPClearPrivateFontsForEngineRestart();
		TVPClearPrivateFontsForEngineRestart();
		KRKRNS_LOG("[reinit] private game fonts cleared");
	}

	// Rebuild, mirroring the startup path in main().  Only the engine part is
	// repeated: romfs/socket/heartbeat stay as brought up once at process start.
	//
	// Reset the session-scoped path state first.  After a game ends these still
	// name the finished game, and the rebuilt engine resolves its startup script
	// and auto paths through them -- so the "fresh" session would begin pointing
	// at the previous game's directory instead of the launcher's.
	KRKRNS_LOG("[reinit] step 6: reset session paths");
	krkrsdl2_game_mode = false;
	krkrsdl2_session_saved = false;
	krkrsdl2_game_autopaths.clear();
	{
		extern void krkrns_clear_primary_archive();
		krkrns_clear_primary_archive();
	}
	krkrsdl2_game_dir = ttstr(KRKRNS_BASE_U TJS_W("/Game/"));
	TVPProjectDir = ttstr(TJS_W("file://?/romfs:/"));
	TVPNativeProjectDir = tjs_string(TJS_W("romfs:/"));
	// The finished game left TVPDataPath at its per-game save directory; boot
	// resolves it to the RomFS root (ApplicationSpecialPath, __SWITCH__) until
	// the next game mount sets its own.  Restore that default, not the
	// previous game's save dir.
	TVPNativeDataPath = tjs_string(TJS_W("file://romfs:/"));
	TVPDataPath = TVPNormalizeStorageName(ttstr(TJS_W("file://romfs:/")));
	TVPSetCurrentDirectory(ttstr(TJS_W("file://?/romfs:/")));
	chdir("romfs:/");
	// The auto-path LIST is process-global and survives the engine rebuild:
	// every archive the finished game mounted stayed in it (and the game's own
	// boot adds plain `file://` duplicates on top of our `file://?/` forms),
	// so the next game's resources resolved against the previous game's
	// archives.  Wipe the list, the name->path table and the lookup cache,
	// then re-seed what boot itself seeds.
	{
		extern void krkrsdl2_reset_auto_paths();
		krkrsdl2_reset_auto_paths();
	}

	KRKRNS_LOG("[reinit] step 7: recreate application");
	TVPTerminateCode = 0;
	TVPTerminateOnWindowClose = true;
	TVPStartupScriptName = ttstr(TJS_W("file://?/romfs:/startup.tjs"));
	{
		extern bool krkrsdl2_create_engine();
		krkrsdl2_create_engine();
	}
	KRKRNS_STAGE("reinit: done");
	// The fresh engine may select its render backend lazily again (first E-mote
	// draw of the next game lifts the teardown guard).
	krkrsdl2_engine_teardown_active = false;
}

bool krkrsdl2_take_engine_reinit()
{
	const bool wanted = krkrsdl2_engine_reinit_wanted;
	krkrsdl2_engine_reinit_wanted = false;
	return wanted;
}

void krkrsdl2_run_main_loop(void)
{
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
	emscripten_set_main_loop(process_events, 0, 0);
#else
	for (;;)
	{
		krkrsdl2_heartbeat_main_progress();
		while (process_events());
		// main()'s own path: nothing asked for a restart, so we are shutting
		// down for good (the console chain-load case lands here too).
		if (!krkrsdl2_take_engine_reinit()) return;
		krkrsdl2_reinitialize_engine();
	}
#endif
}

void krkrsdl2_cleanup(void)
{
#ifdef KRKRSDL2_ENABLE_ASYNC_IMAGE_LOAD
	if (::Application) ::Application->StopAsyncImageLoader();
#endif
#ifdef __SWITCH__
#ifdef KRKRSDL2_ENABLE_PSBFILE
	krkrsdl2_psb_stop_preparation();
#endif
	// Stop the detached diagnostic heartbeat before teardown: its log writes
	// would otherwise race libnx thread/TLS destruction and fault.
	krkrsdl2_log_shutdown_flush();
	// NOTE: deliberately NO romfsExit/socketExit here.  An earlier theory
	// blamed the chain-restart romfs double-mount on these unbalanced refs,
	// but calling them during this teardown crashed the device instead; the
	// chain restart is now disabled by default (see
	// krkrsdl2_return_to_launcher) and this path only runs on a true process
	// exit, where hbloader/hbmenu reclaims everything itself.
#endif
	// delete application and exit forcely
	// this prevents ugly exception message on exit
	delete ::Application;
	::Application = nullptr;
}

bool TVPGetKeyMouseAsyncState(tjs_uint keycode, bool getcurrent)
{
#ifdef __SWITCH__
	if (_currentWindowWindow == switchPad.window && switchPad.skipHeld &&
		(keycode == VK_CONTROL || keycode == VK_LCONTROL)) return true;
#endif
	if (keycode >= VK_LBUTTON && keycode <= VK_XBUTTON2 && keycode != VK_CANCEL)
	{
		Uint32 state = SDL_GetMouseState(nullptr, nullptr);
#ifdef __SWITCH__
		if (_currentWindowWindow == switchPad.window) state |= switchPad.mouseButtons;
#endif
		switch (keycode)
		{
			case VK_LBUTTON:
				return !!(state & SDL_BUTTON(SDL_BUTTON_LEFT));
			case VK_RBUTTON:
				return !!(state & SDL_BUTTON(SDL_BUTTON_RIGHT));
			case VK_MBUTTON:
				return !!(state & SDL_BUTTON(SDL_BUTTON_MIDDLE));
			case VK_XBUTTON1:
				return !!(state & SDL_BUTTON(SDL_BUTTON_X1));
			case VK_XBUTTON2:
				return !!(state & SDL_BUTTON(SDL_BUTTON_X2));
			default:
				return false;
		}
	}
	if (keycode >= VK_SHIFT && keycode <= VK_MENU)
	{
		Uint32 state = SDL_GetModState();
		switch (keycode)
		{
			case VK_SHIFT:
				return !!(state & KMOD_SHIFT);
			case VK_MENU:
				return !!(state & KMOD_ALT);
			case VK_CONTROL:
				return !!(state & KMOD_CTRL);
			default:
				return false;
		}
	}
	const Uint8 *state = SDL_GetKeyboardState(nullptr);
	return !!(state[SDL_GetScancodeFromKey(vk_key_to_sdl_key(keycode))]);
}

bool TVPGetJoyPadAsyncState(tjs_uint keycode, bool getcurrent)
{
#ifdef __SWITCH__
	// Game sessions receive Windows-compatible input. Exposing PAD keys
	// there as well would let scripts perform the same action twice.
	if (switchPad.mode != GamepadMode::Launcher || switchPad.window != _currentWindowWindow) return false;
	constexpr gp::Buttons padKeys[] = {
		gp::A, gp::B, gp::X, gp::Y, gp::L, gp::R, gp::Minus, gp::Plus, gp::StickL, gp::StickR
	};
	if (keycode >= VK_PAD1 && keycode <= VK_PAD10)
		return (switchPad.buttons & padKeys[keycode - VK_PAD1]) != 0;
	switch (keycode)
	{
		case VK_PADLEFT: return (switchPad.directions & gp::Left) != 0;
		case VK_PADUP: return (switchPad.directions & gp::Up) != 0;
		case VK_PADRIGHT: return (switchPad.directions & gp::Right) != 0;
		case VK_PADDOWN: return (switchPad.directions & gp::Down) != 0;
		default: return false;
	}
#else
	const auto button = vk_key_to_sdl_gamecontrollerbutton(keycode);
	if (button == SDL_CONTROLLER_BUTTON_INVALID) return false;
	bool is_pressed = false;
	if (sdl_controllers)
	{
		for (int i = 0; i < sdl_controller_num; i += 1)
		{
			if (sdl_controllers[i])
			{
				is_pressed = is_pressed || !!SDL_GameControllerGetButton(sdl_controllers[i], button);
			}
		}
	}
	return is_pressed;
#endif
}

TTVPWindowForm *TVPCreateAndAddWindow(tTJSNI_Window *w)
{
	return new TVPWindowWindow(w);
}

tjs_uint32 TVPGetCurrentShiftKeyState()
{
	tjs_uint32 f = 0;
	if (TVPGetAsyncKeyState(VK_SHIFT)) f |= TVP_SS_SHIFT;
	if (TVPGetAsyncKeyState(VK_MENU)) f |= TVP_SS_ALT;
	if (TVPGetAsyncKeyState(VK_CONTROL)) f |= TVP_SS_CTRL;
	if (TVPGetAsyncKeyState(VK_LBUTTON)) f |= TVP_SS_LEFT;
	if (TVPGetAsyncKeyState(VK_RBUTTON)) f |= TVP_SS_RIGHT;
	if (TVPGetAsyncKeyState(VK_MBUTTON)) f |= TVP_SS_MIDDLE;
	return f;
}

ttstr TVPGetPlatformName()
{
	// Some game patches branch on the platform name and their Switch branch
	// is not playable (hangs). A marker file opts the whole engine into
	// reporting "Windows", the same environment the release explicitly
	// supports (emulators).
	static int platformResolved = 0;
	static ttstr platformName;
	if (!platformResolved)
	{
		platformResolved = 1;
		platformName = ttstr(SDL_GetPlatform());
		if (FILE* f = fopen(KRKRNS_BASE_A "/platform-windows.txt", "rb"))
		{
			fclose(f);
			platformName = ttstr(TJS_W("Windows"));
			KRKRNS_LOG("[ns] platform override -> Windows (marker file)");
		}
	}
	return platformName;
}

ttstr TVPGetOSName()
{
	return TVPGetPlatformName();
}

tjs_uint32 TVP_TShiftState_To_uint32(TShiftState state)
{
	tjs_uint32 result = 0;
	if (state & MK_SHIFT) result |= ssShift;
	if (state & MK_CONTROL) result |= ssCtrl;
	if (state & MK_ALT) result |= ssAlt;
	return result;
}
TShiftState TVP_TShiftState_From_uint32(tjs_uint32 state)
{
	TShiftState result = 0;
	if (state & ssShift) result |= MK_SHIFT;
	if (state & ssCtrl) result |= MK_CONTROL;
	if (state & ssAlt) result |= MK_ALT;
	return result;
}

void TVPGetAllFontList(std::vector<tjs_string>& list) {}

const tjs_char *TVPGetDefaultFontName()
{
	if (!TVPGetCommandLine(TJS_W("-deffont"), nullptr))
	{
		// Keep the native fallback in sync with the font bundled in data/.
		// Games are still free to register and select their own fonts; this is
		// only used when a requested family is unavailable on the target.
		TVPSetCommandLine(TJS_W("-deffont"), TJS_W("Noto Sans SC"));
	}
	static tjs_int ArgumentGeneration = 0;
	if (ArgumentGeneration != TVPGetCommandLineArgumentGeneration())
	{
		ArgumentGeneration = TVPGetCommandLineArgumentGeneration();
		// Use that font, if specified on the command line
		tTJSVariant opt;
		if (TVPGetCommandLine(TJS_W("-deffont"), &opt))
		{
			ttstr str(opt);
			TVPDefaultFontName.AssignMessage(str.c_str());
		}
	}
	return TVPDefaultFontName;
}

void TVPSetDefaultFontName(const tjs_char *name)
{
	TVPSetCommandLine(TJS_W("-deffont"), name);
}

static ttstr TVPDefaultFaceNames;
const ttstr &TVPGetDefaultFaceNames()
{
	static tjs_int ArgumentGeneration = 0;
	if (ArgumentGeneration != TVPGetCommandLineArgumentGeneration())
	{
		ArgumentGeneration = TVPGetCommandLineArgumentGeneration();
		TVPDefaultFaceNames = TJS_W("");
	}
	if (TVPDefaultFaceNames.IsEmpty())
	{
		TVPDefaultFaceNames = ttstr(TVPGetDefaultFontName());
	}
	return TVPDefaultFaceNames;
}

#if defined(__vita__)
#define KRKRSDL2_OVERRIDE_NEW_ALLOCATOR_FUNCTIONS
#endif

// Override allocation functions by removing the std::bad_alloc throw and doing garbage collection.
#ifdef KRKRSDL2_OVERRIDE_NEW_ALLOCATOR_FUNCTIONS
void *operator new(std::size_t size) noexcept
{
	bool has_gced = false;

	if (!size)
		size = 1;
	void *p;
	while ((p = ::malloc(size)) == nullptr)
	{
		// If malloc fails, try to free up memory.
		if (has_gced)
			break;
		else
		{
			TVPDeliverCompactEvent(TVP_COMPACT_LEVEL_CRITICAL);
			has_gced = true;
		}
	}
	return p;
}

void *operator new(size_t size, const std::nothrow_t&) noexcept
{
	void *p = 0;
	p = ::operator new(size);
	return p;
}

void *operator new[](size_t size) noexcept
{
	return ::operator new(size);
}

void *operator new[](size_t size, const std::nothrow_t&) noexcept
{
	void *p = 0;
	p = ::operator new[](size);
	return p;
}

void operator delete(void *ptr) noexcept
{
	::free(ptr);
}

void operator delete(void *ptr, const std::nothrow_t&) noexcept
{
	::operator delete(ptr);
}

void operator delete(void *ptr, size_t) noexcept
{
	::operator delete(ptr);
}

void operator delete[] (void *ptr) noexcept
{
	::operator delete(ptr);
}

void operator delete[] (void *ptr, const std::nothrow_t&) noexcept
{
	::operator delete[](ptr);
}

void operator delete[] (void *ptr, size_t) noexcept
{
	::operator delete[](ptr);
}

#ifdef __cpp_aligned_new
void *operator new(std::size_t size, std::align_val_t alignment) noexcept
{
	bool has_gced = false;

	if (!size)
		size = 1;
	if (static_cast<size_t>(alignment) < sizeof(void*))
		alignment = std::align_val_t(sizeof(void*));
	void *p;
	while (::posix_memalign(&p, static_cast<size_t>(alignment), size))
	{
		// If posix_memalign fails, try to free up memory.
		if (has_gced)
		{
			p = nullptr; // posix_memalign doesn't initialize 'p' on failure
			break;
		}
		else
		{
			TVPDeliverCompactEvent(TVP_COMPACT_LEVEL_CRITICAL);
			has_gced = true;
		}
	}
	return p;
}

void *operator new(size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
	void *p = nullptr;
	p = ::operator new(size, alignment);
	return p;
}

void *operator new[](size_t size, std::align_val_t alignment) noexcept
{
	return ::operator new(size, alignment);
}

void *operator new[](size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
	void *p = nullptr;
	p = ::operator new[](size, alignment);
	return p;
}

void operator delete(void *ptr, std::align_val_t) noexcept
{
	::free(ptr);
}

void operator delete(void *ptr, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
	::operator delete(ptr, alignment);
}

void operator delete(void *ptr, size_t, std::align_val_t alignment) noexcept
{
	::operator delete(ptr, alignment);
}

void operator delete[] (void *ptr, std::align_val_t alignment) noexcept
{
	::operator delete(ptr, alignment);
}

void operator delete[] (void *ptr, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
	::operator delete[](ptr, alignment);
}

void operator delete[] (void *ptr, size_t, std::align_val_t alignment) noexcept
{
	::operator delete[](ptr, alignment);
}
#endif

#endif
