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

// The CPU side of the Tegra234/Tegra264 display (docs/Hardware/Nvidia/Tegra.Display234.md, checklist of section 12): the display node's resources, the
// DCE (NvTegraDce) with DCE_RM_INIT and the build check, the RM calls forwarded as RPCs, the DCE's events, the "nvdisplay" interrupt (raster-generator
// line and semaphore interrupts, 7), the ISO bandwidth requests (8.4), the refresh-limit mode (8.5), the device and MIPI calibration resets (9.3), and
// suspend and resume through LOW_POWER_MODE_ENTER and DCE_RM_INIT(bFromResume) (6.2).
//
// The display itself (heads, windows, SORs) is programmed by the DCE's RM, driven through the NVDisplay classes of section 4 by a mode-setting layer
// above this one (NVKMS's place, DisplayEvo.md): this class gives that layer its RM calls, its events and its bandwidth, and is not itself a frame buffer.
//
// Thread safety: the RM calls are serialized inside NvTegraDce; the bandwidth state has its own mutex; the interrupt bits are handed from the routine to
// the deferred work through per-head atomic masks.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDce.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

// Section 4: the chip from `nvidia,disp-sw-soc-chip-id`.
struct NvTegraDceChip {
  uint32_t hidrev;
  const char* rm_chip;
  const char* ip;   // display IP version
  NvTegraDceSoc soc;
  uint32_t display_class, sf_user_class, caps_class, cursor_class, window_immediate_class, core_class, window_class;
  bool any_channel_class;   // NVC77F
};
// The HAL id: (bits 15:8 << 4) | bits 7:4.
constexpr uint32_t dce_hidrev(uint32_t chip_id) { return ((chip_id >> 8) & 0xFF) << 4 | ((chip_id >> 4) & 0xF); }
static_assert(dce_hidrev(0x2350) == 0x235 && dce_hidrev(0x2650) == 0x265);
const NvTegraDceChip* dce_chip(uint32_t chip_id);
// Section 3.3: the Tegra aperture is the discrete NV_PDISP range moved down by 0x610000.
inline constexpr uint32_t kNvDisplayDiscreteBase = 0x610000;
// The aperture offset of a discrete BAR0 display offset; empty outside [0x610000, 0x610000 + aperture).
inline Optional<uint64_t> nvdisplay_offset(uint64_t discrete, uint64_t aperture_bytes) {
  // (a whole 32-bit register inside the aperture)
  if (discrete < kNvDisplayDiscreteBase || aperture_bytes < 4 || discrete - kNvDisplayDiscreteBase > aperture_bytes - 4) return Optional<uint64_t>();
  return Optional<uint64_t>(discrete - kNvDisplayDiscreteBase);
}

// The "nvdisplay" interrupt registers the CPU services (7; DisplayEvo.Registers.md v03_00/v04_01 excerpts, discrete offsets).
namespace nvdisp {
inline constexpr uint32_t kRmIntrDispatch = 0x611EC0;             // bit i HEAD_TIMING(i), bit 12 CTRL_DISP
inline constexpr uint32_t rm_intr_stat_head_timing(uint32_t head) { return 0x611C00 + 4 * head; }
inline constexpr uint32_t evt_stat_head_timing(uint32_t head) { return 0x611800 + 4 * head; }   // write 1 to clear
inline constexpr uint32_t kRmIntrStatCtrlDisp = 0x611C30;          // bit 9 WIN_SEM
inline constexpr uint32_t kEvtStatSemWin = 0x611868;               // bit i window channel i; write 1 to clear
inline constexpr uint32_t kDispatchCtrlDisp = 1u << 12;
inline constexpr uint32_t kCtrlDispWinSem = 1u << 9;
inline constexpr uint32_t kRgLineA = 1u << 5, kRgLineB = 1u << 6;
inline constexpr uint32_t kRgSemaphores = 0x3Fu << 16;   // RG_SEM(0..5)
inline constexpr uint32_t kHeadTimingCpuBits = kRgLineA | kRgLineB | kRgSemaphores;
inline constexpr uint32_t kMaxHeads = 8;
}  // namespace nvdisp

// The BPMP's message requests (integration request R18): MRQ_EMC_DISP_RFL for the refresh-limit mode (8.5).
class INvTegraBpmp {
 public:
  // Sends request `mrq` with `request` and fills `response`; the BPMP's return code (0 success), or a negative errno when the transfer itself failed.
  [[nodiscard]] virtual int32_t transfer(uint32_t mrq, ConstByteView request, ByteView response) = 0;

 protected:
  constexpr INvTegraBpmp() = default;
  ~INvTegraBpmp() = default;
};
inline constexpr uint32_t kMrqEmcDispRfl = 79;

// What the layer above the RM hears: the DCE's events and the CPU-side display interrupts.
class INvTegraDceDisplayClient : public INvTegraDceEvents {
 public:
  // RG_LINE_A (`line` 0) or RG_LINE_B (1) of `head` fired.
  virtual void rg_line(uint32_t head, uint32_t line) = 0;
  // RG semaphore `index` (0..5) of `head`.
  virtual void rg_semaphore(uint32_t head, uint32_t index) = 0;
  // The semaphore interrupt of window channel `channel`.
  virtual void window_semaphore(uint32_t channel) = 0;

 protected:
  constexpr INvTegraDceDisplayClient() = default;
  ~INvTegraDceDisplayClient() = default;
};

// The ISO bandwidth of 8.4: the maximum of the RM's request (DISPLAY_MODESET) and the client's, set on the "read-1" path; a client's lower request takes
// effect 30 s after the last flip that asked for it.
class NvTegraDceBandwidth {
 public:
  static constexpr uint64_t kLowerAfterUs = 30'000'000;
  struct Request {
    uint32_t iso_kbps = 0, floor_kbps = 0;
  };

  void initialize(driver::IResourceControl* resources, const driver::PlatformDevice* device, Request boot);
  // Each returns the platform's answer to the new value (Ok also when nothing changed). Unsupported turns bandwidth control off: later calls do nothing.
  [[nodiscard]] driver::ResourceStatus apply_boot();
  [[nodiscard]] driver::ResourceStatus rm_request(Request request);
  // Before a mode set: raised at once to at least `request`.
  [[nodiscard]] driver::ResourceStatus before_modeset(Request request);
  // After a flip whose mode needs only `request`: a raise is applied at once, a lowering 30 s after the last such flip (poll()).
  [[nodiscard]] driver::ResourceStatus after_flip(Request request, uint64_t now_us);
  [[nodiscard]] driver::ResourceStatus poll(uint64_t now_us);
  // Drops the vote to zero (stop): the platform may lower the memory clock. Requests are forgotten.
  void release();
  Request applied();
  bool controlled();

 private:
  driver::ResourceStatus apply_locked();

  kernel::Mutex lock_;
  driver::IResourceControl* resources_ = nullptr;
  const driver::PlatformDevice* device_ = nullptr;
  Request rm_{}, client_{}, applied_{}, pending_{};
  bool have_applied_ = false, pending_lower_ = false, unsupported_ = false;
  uint64_t lower_at_us_ = 0;
};

class NvTegraDceDisplay final : private INvTegraDceEvents {
 public:
  struct Config {
    const driver::PlatformDevice* display = nullptr;   // the display node (power domain, resets, interconnect)
    driver::IResourceControl* resources = nullptr;
    driver::ITimeSource* time = nullptr;
    driver::IInterruptLines* interrupts = nullptr;
    driver::IRegisterSpace* nvdisplay = nullptr;       // the "nvdisplay" aperture
    bool has_nvdisplay_line = false;
    uint32_t nvdisplay_line = 0;
    bool line_level = true, line_active_high = true;
    uint32_t chip_id = 0;                              // `nvidia,disp-sw-soc-chip-id` (required)
    NvTegraDce::Config dce;                            // the dce node
    NvTegraDceClockLimits limits;
    NvTegraDceBandwidth::Request boot_bandwidth;       // `nvidia,iso-bandwidth-kbps`, `nvidia,dram-floor-kbps`
    bool has_bandwidth_path = false;                   // "read-1" among the node's interconnect-names
    bool skip_clocks_and_resets = false;               // `nvidia,skip-clk-rsts`
    INvTegraBpmp* bpmp = nullptr;                      // optional (R18)
    INvTegraDceDisplayClient* client = nullptr;        // optional
  };

  enum class Error : uint8_t { None, BadConfig, UnknownChip, NoBandwidthPath, Power, Bandwidth, Dce, RmInit, RmObjects, Reset, NoBpmp, Bpmp, NotRunning };

  // The RM objects this instance owns for its own controls (GspRm.md 17.2 handles).
  static constexpr uint32_t kClient = 0xC1D00000, kDevice = 0xDE1D0000, kSubdevice = 0x5D1D0000;
  // The driver build the RPC layouts of this unit follow (6.2 step 2 compares the DCE RM's build with it).
  static constexpr char kDriverVersion[] = "620.85.02";

  NvTegraDceDisplay() = default;
  ~NvTegraDceDisplay() { stop(); }
  NvTegraDceDisplay(const NvTegraDceDisplay&) = delete;
  NvTegraDceDisplay& operator=(const NvTegraDceDisplay&) = delete;

  [[nodiscard]] Error start(const Config& config);
  // DCE_RM_INIT(bInit = false), the DCE's buffers freed, the partition powered down.
  void stop();
  bool running() const { return running_; }
  [[nodiscard]] Error suspend(bool hibernate);
  [[nodiscard]] Error resume();
  bool suspended() const { return suspended_; }
  // Services the DCE and the display interrupt without a line or a thread, and lowers the bandwidth when due.
  void poll();

  // Checklist item 4: the RM calls of the layer above, forwarded to the DCE.
  [[nodiscard]] NvTegraDce::Error rm_alloc(uint32_t client, uint32_t parent, uint32_t object, uint32_t class_id, ByteView params, uint32_t* status);
  [[nodiscard]] NvTegraDce::Error rm_control(uint32_t client, uint32_t object, uint32_t command, ByteView params, uint32_t* status);
  [[nodiscard]] NvTegraDce::Error rm_free(uint32_t client, uint32_t parent, uint32_t object, uint32_t* status);

  NvTegraDceBandwidth& bandwidth() { return bandwidth_; }
  // 8.5: MRQ_EMC_DISP_RFL {u32 mode}.
  [[nodiscard]] Error set_refresh_limit(bool enabled);
  // 9.3: "nvdisplay_reset", "dpaux0_reset", "dsi_core_reset" pulsed in that order (each only if the node names it); MIPI calibration on its own.
  [[nodiscard]] Error device_reset();
  [[nodiscard]] Error mipi_calibration_reset();

  const NvTegraDceChip* chip() const { return chip_; }
  NvTegraDce& dce() { return dce_; }
  uint32_t internal_client() const { return internal_client_; }
  // The DCE RM's driverVersionBuffer, and whether it matches kDriverVersion.
  const char* firmware_build() const { return build_.c_str(); }
  bool build_matches() const { return build_matches_; }
  const char* status() const { return status_.c_str(); }
  uint32_t unclaimed_interrupts() const { return __atomic_load_n(&unclaimed_, __ATOMIC_RELAXED); }

 private:
  static bool display_interrupt(void* context);
  static void display_work(void* context);
  void deliver_display_interrupts();
  Error fail(const char* step, Error error);
  Error bring_up_rm(bool from_resume);
  Error create_objects();
  void free_objects();
  Error pulse(StringView reset);
  void attach_line();
  void detach_line();

  // INvTegraDceEvents (the DCE's notify channel).
  void post_event(const NvTegraDcePostEvent& event, ConstByteView data) override;
  void rg_line_interrupt(uint32_t head, uint32_t rg_interrupt) override;
  void display_modeset(bool start, uint32_t iso_kbps, uint32_t floor_kbps) override;

  Config config_{};
  const NvTegraDceChip* chip_ = nullptr;
  NvTegraDce dce_;
  NvTegraDceBandwidth bandwidth_;
  bool powered_ = false, running_ = false, suspended_ = false, objects_ = false, rm_up_ = false;
  bool attached_ = false;
  driver::DeferredWork work_;
  uint32_t internal_client_ = 0;
  FixedString<64> build_;
  uint8_t build_params_[dce::kBuildVersionBytes] = {};   // NV0000_CTRL_SYSTEM_GET_BUILD_VERSION_V2_PARAMS
  bool build_matches_ = false;
  FixedString<160> status_;
  // Set by the interrupt routine, taken by the deferred work.
  uint32_t pending_heads_[nvdisp::kMaxHeads] = {};
  uint32_t pending_windows_ = 0;
  uint32_t unclaimed_ = 0;
};

const char* dce_display_error_name(NvTegraDceDisplay::Error error);

}  // namespace hardware::nv_tegra
