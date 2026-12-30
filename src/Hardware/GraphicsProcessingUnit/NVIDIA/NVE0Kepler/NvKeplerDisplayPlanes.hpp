/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// The Kepler display's plane channels (NVE0Kepler.md section 12: base 0x917c/0x927c, overlay 0x917e, overlay-immediate 0x917b and cursor
// 0x917a; the channels themselves are DisplayEvo.md 5.5, 6.3 to 6.5, 9.1 to 9.4, 10.2 to 10.4) and the delivery of the display's vblank
// and channel-exception interrupts (DisplayEvo.md 5.6, 5.8, 14):
//
//   start()  for every head of the engine: a 4 KiB VRAM push buffer each for the base and the overlay channel, the SYNCBUF, VRAM and the
//            two framebuffer ctxdmas (pitch kind 0x00, block-linear kind 0xfe) bound in the RAMHT for both channels' user indices (6.5,
//            GF119 context word), the BAR write path flushed, the base and overlay channels started on their push buffers (6.3, GF119:
//            push word, 0x00010000, 1, CTRL 0x13) and the overlay-immediate and cursor PIO channels started (CTRL 1, state 0x10000);
//            then the core is told once, for every head, what the planes may scan out (HEAD_SET_BASE_CHANNEL_USAGE_BOUNDS and
//            HEAD_SET_OVERLAY_USAGE_BOUNDS, USABLE with 32 bpp and no LUT, 10.4). These are assembly state: the display device's first
//            commit (the takeover of 7.5 step 7) applies them, so start() runs before it.
//   flips    base: SET_PRESENT_CONTROL, the semaphore and notifier, ISO, processing and conversion, the surface and SET_BASE_LUT_LO
//            DISABLE, then the base UPDATE without core interlock (10.4, 10.2); overlay the same with POINT_IN, SIZE_IN, SIZE_OUT and the
//            composition, its position through the overlay-immediate channel. Each flip writes one of the plane's two notifier copies of
//            the sync buffer (9.4 layout: slot h for the base of head h, 4 + h for the overlay), reset to NOT_BEGUN first, and may wait
//            for BEGUN (10.3 step 10).
//   cursor   the image (A8R8G8B8, 32, 64 or 128 pixels square: Kepler's limit, 9.2) written into one of two 64 KiB VRAM buffers of the
//            head, shown by the core's HEAD_SET_CONTROL_CURSOR, CONTEXT_DMA_CURSOR and OFFSET_CURSOR with an UPDATE that is not waited for
//            (10.3 step 9, "a cursor-only change"); the position through the cursor PIO channel. A new image goes into the buffer that is
//            not on screen, so a picture is never shown half written.
//   vblank   per head, reference counted (HEAD_INTR_EN bit 0, 5.6); every vblank the display's interrupt delivers increments the head's
//            count and is handed to the listener; wait_vblank() polls the display interrupt while it waits.
//   errors   every channel exception the interrupt decoded (EXC_STAT method and type, 5.8; already acknowledged with 0x90000000 by
//            the fast routine, which lets the channel go on) is counted per channel kind, kept as the last one, and handed to the listener.
//
// Mode changes: the display device commits on the core alone (NvEvoDisplayDevice) and knows nothing of the planes, while 10.3 asks for a
// head's planes to be disabled before the head changes (step 1) and for the cursor offset to be sent again with every change of the
// head's ISO ctxdma. park() does both sides of that around a display-device call: it disables the enabled bases and overlays, hides the
// shown cursors and waits for the next vblank of those heads so the disables have latched; unpark() shows the cursors again (enable and
// offset sent anew). The bases and overlays stay off: their surfaces were sized for the old raster, so the client flips again (the
// listener is told through on_planes_parked). NvKeplerScreen calls these around every display-device call that may commit.
//
// Locking: one kernel::Mutex around every channel operation, the cursor's core commits and park()/unpark(); NvKeplerScreen holds it across
// the display device's calls, so the core push buffer, which the cursor shares with the display device, has one user at a time. The
// interrupt side (on_events) takes no lock: counts are atomics, the last exception is kept under a sequence count (one writer, readers
// retry while it is odd or moves), and the listener is called
// from the display's deferred interrupt routine, so it must not call back into this object or the screen.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCommit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

class INvKeplerDisplayMemory;

inline constexpr uint32_t kNvKeplerDisplayHeads = 4;                    // EVO2 (DisplayEvo.md 1.3)
inline constexpr uint32_t kNvKeplerCursorMax = 128;                     // 9.2: Kepler cursor images stay within 4 KiB pages
inline constexpr uint64_t kNvKeplerCursorBytes = uint64_t{kNvKeplerCursorMax} * kNvKeplerCursorMax * 4;   // one A8R8G8B8 image buffer
inline constexpr uint32_t kNvKeplerPlaneBpp = 32;                       // the depth the usage bounds announce for base and overlay
inline constexpr uint64_t kNvKeplerParkVblankUs = 100'000;              // park(): the vblank waited for (a head that is off has none)

// A surface in VRAM a plane scans out (9.1). `vram` is the VRAM address (the framebuffer ctxdmas cover all of VRAM from 0), 256-byte
// aligned; pitch layout: `pitch` a multiple of 256; block-linear (kind 0xfe, the 64-byte wide GOBs of 8 rows): `pitch` a multiple of 64
// and `block_height` the log2 of GOBs per block (0 to 5). `format` is a 9.1 code of at most kNvKeplerPlaneBpp bits.
struct NvKeplerPlaneImage {
  uint64_t vram = 0;
  uint32_t width = 0, height = 0, pitch = 0;
  bool block_linear = false;
  uint8_t block_height = 0;
  uint8_t format = 0xcf;        // A8R8G8B8
};
struct NvKeplerBaseFlip {
  NvKeplerPlaneImage image;
  bool vsync = true;            // false: the flip takes effect at once (BEGIN_MODE immediate), it may tear
  bool wait = false;            // wait (2 s) until the flip has begun (notifier BEGUN)
};
struct NvKeplerOverlayFlip {
  NvKeplerPlaneImage image;
  bool vsync = true;
  bool wait = false;
  uint32_t src_x = 0, src_y = 0;   // the part of the image shown (POINT_IN) ...
  uint32_t out_width = 0;          // ... and the width on the head (0: the image width; SIZE_OUT, horizontal scaling)
  uint8_t composition = nv_evo::overlay_composition::kOpaqueSuspendBase;
  uint32_t key_color = 0, key_mask = 0;
  uint8_t color_space = 0;         // 0 RGB, 1 YUV 601, 2 YUV 709 (the packed 4:2:2 formats 0x28 and 0x29)
};

enum class NvKeplerPlane : uint8_t { Base, Overlay };
enum class NvKeplerDisplayChannel : uint8_t { Core, Base, Overlay, OverlayImm, Cursor, Unknown };
inline constexpr uint32_t kNvKeplerDisplayChannelKinds = 6;
const char* nvk_display_channel_name(NvKeplerDisplayChannel channel);

// A channel exception (5.5 control index decoded, 5.8 type).
struct NvKeplerDisplayException {
  NvKeplerDisplayChannel channel = NvKeplerDisplayChannel::Unknown;
  uint32_t head = 0;            // for the per-head channels
  uint32_t chid = 0;            // the control index
  uint32_t method = 0;          // the method byte offset the channel stopped at
  nv_evo::NvEvoErrorType type = nv_evo::NvEvoErrorType::None;
  uint32_t data = 0, code = 0;  // EXC_DATA, EXC_CODE
};
// The channel a GF119-style control index belongs to (DisplayEvo.md 5.5: core 0, base 1 + h, overlay 5 + h, overlay-imm 9 + h,
// cursor 13 + h). Unknown above 16.
NvKeplerDisplayException nvk_display_exception(const nv_evo::NvEvoException& e);

// Told about the display's events. Called from the display's deferred interrupt routine: it must not call back into the planes or the
// screen, and should only record what it saw.
class INvKeplerDisplayListener {
 public:
  virtual void on_vblank(uint32_t head, uint64_t count) = 0;
  virtual void on_exception(const NvKeplerDisplayException& exception) = 0;
  // park() turned off the planes in `heads` (bit h): a mode change is under way, flip again for the new raster.
  virtual void on_planes_parked(uint32_t heads) = 0;

 protected:
  INvKeplerDisplayListener() = default;
  ~INvKeplerDisplayListener() = default;
};

struct NvKeplerDisplayPlanesConfig {
  const nv_evo::NvEvoChip* chip = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  INvKeplerDisplayMemory* memory = nullptr;
  nv_evo::NvEvoEngine* engine = nullptr;         // initialised
  nv_evo::NvEvoInstance* instance = nullptr;     // the display's instance block, with the objects below
  nv_evo::NvEvoIrq* irq = nullptr;               // polled by the waits for vblank
  nv_evo::NvEvoPushBuffer* core = nullptr;       // the core channel (usage bounds, the cursor)
  ArrayView<uint32_t> sync;                      // the sync buffer's CPU view (4 KiB)
  nv_evo::NvEvoInterruptContext interrupts;      // the head mask the interrupt serves
  uint32_t head_mask = 0;                        // the engine's heads (1.3)
  uint64_t vram_bytes = 0;                       // all of VRAM, what the framebuffer ctxdmas cover
  uint32_t sync_ctxdma = 0, vram_ctxdma = 0;     // object offsets of the SYNCBUF and VRAM ctxdmas
  uint32_t framebuffer_ctxdma = 0;               // ... of the pitch framebuffer ctxdma (kind 0x00)
  uint32_t framebuffer_bl_ctxdma = 0;            // ... of the block-linear framebuffer ctxdma (kind 0xfe)
};

// The step of start() that failed.
enum class NvKeplerPlanesStep : uint8_t { None, Config, Memory, Bind, Base, Overlay, OverlayImm, Cursor, UsageBounds };

class NvKeplerDisplayPlanes {
 public:
  explicit NvKeplerDisplayPlanes(const NvKeplerDisplayPlanesConfig& config) : config_(config) {}
  ~NvKeplerDisplayPlanes() { stop(); }
  NvKeplerDisplayPlanes(const NvKeplerDisplayPlanes&) = delete;
  NvKeplerDisplayPlanes& operator=(const NvKeplerDisplayPlanes&) = delete;

  // See the top of the file. BadArgument for a configuration without its services; the memory's and the engine's statuses otherwise,
  // with step() naming where. On failure everything already done is undone (the usage bounds, if sent, stay: they only allow).
  [[nodiscard]] NvKeplerStatus start();
  // Disables what is shown (no waits: the engine goes down after this), turns the vblank interrupts off, stops the channels and gives the
  // memory back.
  void stop();
  bool running() const { return running_; }
  NvKeplerPlanesStep step() const { return step_; }
  uint32_t head_mask() const { return running_ ? config_.head_mask : 0; }

  // --- Planes. BadState when not running; BadArgument for a head the engine lacks, an image the class cannot scan out (alignment,
  // sizes, a format of more than 32 bpp or not in the class, a surface past the end of VRAM, a pitch smaller than a row); Timeout when a
  // waited-for flip did not begin in 2 s; the push buffer's status otherwise.
  [[nodiscard]] NvKeplerStatus flip_base(uint32_t head, const NvKeplerBaseFlip& flip);
  [[nodiscard]] NvKeplerStatus disable_base(uint32_t head);
  [[nodiscard]] NvKeplerStatus flip_overlay(uint32_t head, const NvKeplerOverlayFlip& flip);
  [[nodiscard]] NvKeplerStatus disable_overlay(uint32_t head);
  // The overlay's top-left corner on the head (overlay-immediate SET_POINT_OUT); BadArgument outside -32768..32767.
  [[nodiscard]] NvKeplerStatus move_overlay(uint32_t head, int32_t x, int32_t y);
  bool enabled(NvKeplerPlane plane, uint32_t head) const;
  // The notifier of the plane's last flip: its status and presentation count (9.4). NotBegun for a plane never flipped.
  nv_evo::NvEvoNotifierState flip_state(NvKeplerPlane plane, uint32_t head) const;
  uint32_t present_count(NvKeplerPlane plane, uint32_t head) const;

  // --- Cursor. `argb` holds size x size A8R8G8B8 pixels row by row; `size` 32, 64 or 128. OutOfMemory when its buffers cannot be had.
  [[nodiscard]] NvKeplerStatus set_cursor(uint32_t head, ArrayView<const uint32_t> argb, uint32_t size);
  [[nodiscard]] NvKeplerStatus hide_cursor(uint32_t head);
  // The image's top-left corner on the head (the caller subtracts the hot spot, 9.2).
  [[nodiscard]] NvKeplerStatus move_cursor(uint32_t head, int32_t x, int32_t y);
  bool cursor_shown(uint32_t head) const;
  // The VRAM address of the buffer the cursor shows (0 when hidden).
  uint64_t cursor_image(uint32_t head) const;

  // --- Vblank. get/put enable the head's vblank interrupt while anyone wants it. wait_vblank waits for the next vblank of the head after
  // the call (Timeout after `timeout_us`).
  [[nodiscard]] NvKeplerStatus vblank_get(uint32_t head);
  void vblank_put(uint32_t head);
  uint64_t vblank_count(uint32_t head) const;
  [[nodiscard]] NvKeplerStatus wait_vblank(uint32_t head, uint64_t timeout_us);

  // --- Exceptions.
  uint32_t exception_count(NvKeplerDisplayChannel channel) const;
  NvKeplerDisplayException last_exception() const;

  // The listener (may be null). Set it before the planes are used from other threads.
  void set_listener(INvKeplerDisplayListener* listener) { __atomic_store_n(&listener_, listener, __ATOMIC_RELEASE); }

  // The display's interrupt events (NvKeplerDisplay's event sink, the deferred routine).
  void on_events(const nv_evo::NvEvoEvents& events);

  // --- Mode changes (NvKeplerScreen). The caller holds mutex().
  kernel::Mutex& mutex() { return mutex_; }
  void park_locked();
  void unpark_locked();
  uint32_t parks() const { return parks_; }

  // For the tests.
  const NvKeplerObject& push(NvKeplerPlane plane, uint32_t head) const;
  ArrayView<uint32_t> push_words(NvKeplerPlane plane, uint32_t head);
  nv_evo::NvEvoChannelId channel(NvKeplerDisplayChannel kind, uint32_t head) const;
  uint32_t notifier_offset(NvKeplerPlane plane, uint32_t head) const;

 private:
  struct PlaneChannel {
    nv_evo::NvEvoChannelId id;
    NvKeplerObject push_object;
    ArrayView<uint32_t> words;
    Optional<nv_evo::NvEvoPushBuffer> push;
    bool started = false;
    bool enabled = false;
    uint32_t copy = 0;            // the notifier copy of the last flip (9.4: two, alternated)
    bool flipped = false;
  };
  struct Head {
    PlaneChannel base, overlay;
    nv_evo::NvEvoChannelId overlay_imm, cursor;
    bool overlay_imm_started = false, cursor_started = false;
    NvKeplerObject cursor_buffers[2];
    uint32_t cursor_front = 0;    // the buffer on screen
    uint32_t cursor_size = 0;
    bool cursor_shown = false;
    bool cursor_parked = false;
    uint32_t vblank_refs = 0;
  };

  [[nodiscard]] NvKeplerStatus fail(NvKeplerPlanesStep step, NvKeplerStatus status);
  [[nodiscard]] NvKeplerStatus bind_channel(uint32_t user);
  [[nodiscard]] NvKeplerStatus start_plane(PlaneChannel& plane, nv_evo::NvEvoChannelKind kind);
  [[nodiscard]] NvKeplerStatus usage_bounds();
  [[nodiscard]] NvKeplerStatus surface(const NvKeplerPlaneImage& image, nv_evo::NvEvoPlaneSurface& out) const;
  [[nodiscard]] NvKeplerStatus commit_flip(PlaneChannel& plane, const nv_evo::NvEvoMethodList& methods, uint32_t notifier, uint32_t copy, bool wait);
  [[nodiscard]] NvKeplerStatus disable_locked(PlaneChannel& plane, bool overlay);
  [[nodiscard]] NvKeplerStatus cursor_core_locked(uint32_t head, bool enable);
  [[nodiscard]] NvKeplerStatus vblank_get_locked(uint32_t head);
  void vblank_put_locked(uint32_t head);
  [[nodiscard]] NvKeplerStatus wait_vblank_after(uint32_t head, uint64_t count, uint64_t timeout_us);
  bool valid_head(uint32_t head) const { return running_ && head < kNvKeplerDisplayHeads && (config_.head_mask >> head & 1u) != 0; }
  const PlaneChannel& plane_of(NvKeplerPlane plane, uint32_t head) const {
    return plane == NvKeplerPlane::Base ? heads_[head].base : heads_[head].overlay;
  }
  void release(NvKeplerObject& object);
  void teardown();

  NvKeplerDisplayPlanesConfig config_;
  Head heads_[kNvKeplerDisplayHeads];
  bool running_ = false;
  NvKeplerPlanesStep step_ = NvKeplerPlanesStep::None;
  uint32_t parks_ = 0;
  uint32_t parked_heads_ = 0;
  mutable kernel::Mutex mutex_;

  // The interrupt side (atomics; one writer, the deferred routine).
  uint64_t vblanks_[kNvKeplerDisplayHeads] = {};
  uint32_t exceptions_[kNvKeplerDisplayChannelKinds] = {};
  uint32_t last_seq_ = 0;          // odd while the writer is between the words below
  uint32_t last_words_[4] = {};    // packed channel/head/chid/type, method, data, code
  INvKeplerDisplayListener* listener_ = nullptr;
};

}  // namespace hardware::nv_kepler
