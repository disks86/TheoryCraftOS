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

// One display controller head (docs/Hardware/Nvidia/Tegra.md 3.4, 4.2, 5.4, 6.1, 6.2, 7.2, 9.2, 9.3, 12.1-12.6, 14.2, 15.6): the legacy DC of Tegra20-210
// (windows A, B, C, a cursor from Tegra124) and the nvdisplay head of Tegra186/194 (windows 0-5 assigned through the display hub, a cursor, an output
// LUT). It owns the head's power (the DIS/DISB partition sequence where the chip has one, the coupled DCs of Tegra20), the CRTC enable and disable
// sequences, window and cursor programming with the double-buffered commit, and the interrupt that counts frames, vblanks and underflows.
//
//   NvTegraDc dc;
//   if (!dc.initialize(config)) ...                         // the node is not a DC of this SoC
//   int error = dc.enable(mode, clock, NvTegraDcOutput::Rgb);   // 7.2: clock, power, syncpoint, interrupts, timings, C_DISPLAY, commit
//   error = dc.set_window(0, plane);                       // 12.2 or 12.4, blending (12.3), commit (6.1 / 6.2)
//   error = dc.set_cursor(cursor);                         // 12.5
//   dc.set_vblank_events(true);                            // 14.2
//   dc.disable();                                          // 7.2 CRTC disable, then the head is powered down
//
// Errors are negative errno values (uapi_err): -EINVAL for a plane or mode the hardware cannot show, -EBUSY for a window another head owns, -ETIMEDOUT
// when the hardware did not take a commit or stop, -EIO when a clock, reset or power domain refused.
//
// Thread safety: every call but the fast interrupt routine takes the head's mutex (window and cursor programming are register sequences); the power count
// has a mutex of its own. The fast routine only reads and writes DC_CMD_INT_STATUS and updates atomics. Lock order: a head's mutex, then any head's power
// mutex (its own; the coupled Tegra20 DC0 from DC1; the head that powers a window group), then the hub's mutex. Nothing holding the hub's mutex takes a
// head's lock, and a power mutex never takes a head's main mutex.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraModifiers.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

class NvTegraDisplayHub;

inline constexpr uint32_t kLegacyWindows = 3;     // A, B, C
inline constexpr uint32_t kNvdisplayWindows = 6;  // 0-5, shared through the hub
inline constexpr uint32_t kMaxWindows = 6;
inline constexpr uint32_t kCursorIndex = 6;       // the cursor's index in the commit formula (6.1)

// What drives the head's pins (12.6); decides the steps of 7.2 that are output-specific.
enum class NvTegraDcOutput : uint8_t { Rgb, Hdmi, Dsi, Sor };

// One window's picture (12.2, 12.4). Source coordinates are 16.16 fixed point (a fractional start feeds the initial DDA), source sizes whole pixels.
struct NvTegraPlane {
  uint32_t fourcc = 0;
  uint64_t modifier = kModifierLinear;
  uint64_t address[3] = {};   // bus addresses of the planes the format has
  uint32_t pitch[3] = {};     // bytes per row of each plane
  uint32_t src_x = 0, src_y = 0;   // 16.16
  uint32_t src_w = 0, src_h = 0;
  uint32_t dst_x = 0, dst_y = 0, dst_w = 0, dst_h = 0;
  uint32_t zpos = 0;          // 0 = bottom
  bool reflect_x = false, reflect_y = false;
};

// The hardware cursor (12.5).
struct NvTegraCursor {
  uint64_t address = 0;       // 1 KiB aligned
  uint32_t size = 0;          // 32, 64, 128 or 256 (square)
  uint32_t fourcc = 0;        // the chip's cursor format (RGBA8888 on legacy-blending chips, else ARGB8888)
  int32_t x = 0, y = 0;
};

// Counters of the DC interrupt (14.2), each on its own line: the fast routine of one head writes them while readers on other cores poll.
struct NvTegraDcCounters {
  alignas(kCacheLineSeparation) uint64_t frames = 0;   // FRAME_END
  uint64_t vblanks = 0;                                 // VBLANK
  uint64_t window_underflows[kLegacyWindows] = {};      // WIN_A/B/C_UF
  uint64_t window_overflows[kLegacyWindows] = {};       // WIN_A/B/C_OF
  uint64_t head_underflows = 0;                         // HEAD_UF (nvdisplay)
  uint64_t interrupts = 0;
};
static_assert(sizeof(NvTegraDcCounters) <= kCacheLineSeparation);

class NvTegraDc {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;
    uint32_t pipe = 0;                               // the head index ("nvidia,head"): 0-1 legacy, 0-2 nvdisplay
    driver::IRegisterSpace* registers = nullptr;     // the DC aperture
    driver::IResourceControl* resources = nullptr;   // null: the power is the firmware's
    driver::ITimeSource* time = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // null or a line that cannot be attached: counters are updated by poll()
    uint32_t interrupt_number = 0;
    bool has_interrupt = false, interrupt_level = true, interrupt_active_high = true;
    NvTegraDc* coupled = nullptr;                    // Tegra20 DC1: DC0, powered with it (coupled_pm)
    NvTegraDisplayHub* hub = nullptr;                // nvdisplay: the display hub; required there
    Optional<uint32_t> syncpoint;                    // the head's vsync syncpoint (7.2 step 3)
  };

  NvTegraDc() = default;
  ~NvTegraDc();
  NvTegraDc(const NvTegraDc&) = delete;
  NvTegraDc& operator=(const NvTegraDc&) = delete;

  // False (nothing touched) when the configuration lacks what the head needs or the SoC has no DC of this kind.
  [[nodiscard]] bool initialize(const Config& config);

  // --- power (7.2, 7.3, 15.6), counted: the first get powers the head up, the last put powers it down.
  [[nodiscard]] int power_get();
  void power_put();
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  // The head has been taken out of reset at least once (HW01/02 then free its boot-loader vblank syncpoint, 6.4).
  bool reset_done() const { return __atomic_load_n(&reset_done_, __ATOMIC_ACQUIRE); }

  // --- the CRTC (7.2). enable() takes a power reference that disable() returns.
  [[nodiscard]] int enable(const NvTegraMode& mode, const NvTegraDcClock& clock, NvTegraDcOutput output);
  [[nodiscard]] int disable();
  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }
  const NvTegraMode& mode() const { return mode_; }

  // --- windows (12.2-12.4): `window` is 0-2 (A-C) on the legacy controller, 0-5 on nvdisplay (assigned to this head through the hub on first use).
  [[nodiscard]] int set_window(uint32_t window, const NvTegraPlane& plane);
  [[nodiscard]] int disable_window(uint32_t window);
  bool window_enabled(uint32_t window) const { return window < kMaxWindows && windows_[window].enabled; }
  // --- the cursor (12.5): -EOPNOTSUPP on chips without one (Tegra20-114 use window C).
  [[nodiscard]] int set_cursor(const NvTegraCursor& cursor);
  [[nodiscard]] int move_cursor(int32_t x, int32_t y);
  [[nodiscard]] int disable_cursor();

  // --- outputs (12.6): the bits of DC_DISP_DISP_WIN_OPTIONS an output's enable sets or clears, and the SOR protocol on nvdisplay.
  [[nodiscard]] int set_output_bits(uint32_t mask, uint32_t bits);
  static uint32_t sor_enable_bit(uint32_t sor);
  // nvdisplay: DC_DISP_CORE_SOR_SET_CONTROL(sor).PROTOCOL.
  [[nodiscard]] int set_sor_protocol(uint32_t sor, uint32_t protocol);
  // nvdisplay head colour pipeline (12.4): the output LUT at `lut` (1025 entries of 64 bits), interpolated, and CMU_ENABLE.
  [[nodiscard]] int set_output_lut(uint64_t lut);

  // --- the register file, for the outputs that program the head's pins and options (12.7): word offsets of Tegra.DisplayRegisters.md. An output runs
  // its register sequence inside locked(), which holds the head's mutex; read(), write() and commit_general() do not lock.
  template <class Sequence>
  void locked(Sequence&& sequence) {
    kernel::ScopedMutex guard(mutex_);
    sequence(*this);
  }
  uint32_t read(uint32_t word);
  void write(uint32_t word, uint32_t value);
  // A full-head commit (6.1: GENERAL_ACT_REQ << 8, then GENERAL_ACT_REQ).
  void commit_general();

  // --- interrupts (14.2)
  void set_vblank_events(bool on);
  const NvTegraDcCounters& counters() const { return counters_; }
  uint64_t vblanks() const { return __atomic_load_n(&counters_.vblanks, __ATOMIC_ACQUIRE); }
  uint64_t frames() const { return __atomic_load_n(&counters_.frames, __ATOMIC_ACQUIRE); }
  // Waits until the vblank count passes its value at the call; false on a timeout (vblank events must be on).
  [[nodiscard]] bool wait_vblank(uint64_t timeout_us);
  // Without an attached line: reads and clears the interrupt status (what the fast routine does). Harmless with one.
  void poll();
  bool interrupt_driven() const { return attached_; }

  // --- system sleep: an enabled head is disabled and powered down, and set up again by resume() with the same mode and windows.
  void suspend();
  [[nodiscard]] int resume();

  bool nvdisplay() const { return features_ && features_->has_nvdisplay; }
  uint32_t pipe() const { return config_.pipe; }
  uint32_t windows() const { return nvdisplay() ? kNvdisplayWindows : kLegacyWindows; }
  const tables::DcFeatures& features() const { return *features_; }
  const Config& config() const { return config_; }
  // The last step taken or the step that failed. status() is for a caller that knows no other thread is changing the head (a test, the boot log after
  // bring-up); status_text() copies it under its lock.
  const char* status() const { return status_.c_str(); }
  FixedString<128> status_text() const;

  // The word of logical window register `word` (0x500-0x638, 0x700-0x719, 0x800-0x839) of `window` in the head's aperture (5.4). For the hub.
  uint32_t window_word(uint32_t window, uint32_t word) const;
  uint32_t window_read(uint32_t window, uint32_t word);
  void window_write(uint32_t window, uint32_t word, uint32_t value);
  // nvdisplay window update and activate for `window` (6.2): false when the hardware did not take it within 1 s. (Mutex held by the caller.)
  [[nodiscard]] bool commit_window_nvdisplay(uint32_t window);
  // nvdisplay hub update (6.2). (Mutex held by the caller.)
  void commit_hub();

 private:
  struct Undo {
    enum class Kind : uint8_t { ClockOff, ResetAssert, PowerOff, CoupledPut, HubPut } kind = Kind::ClockOff;
    FixedString<24> name;
  };
  static constexpr uint32_t kMaxUndo = 8;
  struct WindowState {
    bool enabled = false;
    bool assigned = false;   // nvdisplay: owned by this head
    NvTegraPlane plane;
    NvTegraWindowFormat format;
  };

  enum class ResourceCall : uint8_t { ClockOn, ResetRelease, ResetAssert, PowerOn };

  static bool interrupt_routine(void* context);
  bool service();
  // (mutex_ held)
  [[nodiscard]] int power_up();
  void power_down();
  [[nodiscard]] int remember(Undo::Kind kind, StringView name);
  [[nodiscard]] int resource(ResourceCall call, StringView name, bool undescribed_ok = false);
  [[nodiscard]] bool unwind(bool report);
  [[nodiscard]] int apply_clock(const NvTegraDcClock& clock);
  [[nodiscard]] int program_crtc();
  [[nodiscard]] int stop_crtc();
  void program_interrupts();
  void attach_interrupt();
  void detach_interrupt();
  [[nodiscard]] int check_plane(uint32_t window, const NvTegraPlane& plane, NvTegraWindowFormat* format) const;
  [[nodiscard]] int program_window_legacy(uint32_t window);
  [[nodiscard]] int program_window_nvdisplay(uint32_t window);
  void program_legacy_blending(uint32_t* planes);
  void commit_legacy(uint32_t planes);
  [[nodiscard]] int program_cursor();
  [[nodiscard]] int release_window(uint32_t window);
  void fail(const char* step, StringView detail = StringView());
  [[nodiscard]] int power_error(const char* step, StringView name, driver::ResourceStatus status);

  Config config_;
  const tables::DcFeatures* features_ = nullptr;
  bool initialized_ = false;
  kernel::Mutex mutex_;         // the head's state and register sequences
  kernel::Mutex power_mutex_;   // the power count (taken inside mutex_, also by other heads: see the lock order above)
  uint32_t power_users_ = 0;
  bool powered_ = false;
  bool reset_done_ = false;
  bool enabled_ = false;
  bool sleeping_ = false;
  bool resume_enabled_ = false;   // enabled when suspend() came
  bool attached_ = false;
  bool vblank_events_ = false;
  bool left_to_firmware_ = false;
  NvTegraMode mode_;
  NvTegraDcClock clock_;
  NvTegraDcOutput output_ = NvTegraDcOutput::Rgb;
  WindowState windows_[kMaxWindows];
  NvTegraCursor cursor_;
  bool cursor_enabled_ = false;
  uint64_t lut_ = 0;
  Undo undo_[kMaxUndo];
  uint32_t undo_count_ = 0;
  void set_status(StringView text);
  mutable kernel::Mutex status_mutex_;
  FixedString<128> status_;
  NvTegraDcCounters counters_;
};

}  // namespace hardware::nv_tegra
