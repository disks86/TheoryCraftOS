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

// The host-driven display of TU10x, TU11x and GA102 to GA107 without GSP-RM (docs/Hardware/Nvidia/TuringAndLater.md 12, 14.1, 5.1, 5.6;
// the engine is DisplayEvo.md's NVDisplay: 5.7, 6.3 to 6.5, 7.4, 7.5, 9.1, 9.4, 10.3, 12, 14.4, 14.5), brought up on this unit's host
// memory and interrupt path with the DisplayEvo unit doing every register and method sequence:
//
//   0. identification: section 12's classes for the chip (TU102_DISP 0xc570 / core 0xc57d / window 0xc57e / window-immediate 0xc57b /
//      cursor 0xc57a on TU10x and TU11x, the 0xc67x set on GA10x, GV100_DISP_CAPS 0xc373 on both) checked against DisplayEvo's
//      identification of the chipset (an NVDisplay engine with ctxdmas whose GSP-RM is optional), so a disagreement between the two
//      documents refuses the display. Chips without a display (GA100), with a display only GSP-RM may drive (AD10x, GB20x) and Hopper are
//      refused; the display fuse (5.6) is the owner's check;
//   1. memory (DisplayEvo.md 6.5, 7.5 steps 1 and 3): one VRAM block with the 64 KiB instance block (64 KiB aligned: RAMHT of 0x2000 bytes,
//      ctxdma objects after it), the 4 KiB sync buffer and the 4 KiB push buffers of the core and of window 2h of every head (push buffers
//      in VRAM: either target works from Volta on, 7.5 step 3; one block keeps them in one BAR1 window). The CPU reaches it through BAR1;
//   2. the RAMHT and the ctxdmas: SYNCBUF 0xf0000000 over the sync buffer, VRAM 0xf0000001 over all of VRAM and the pitch framebuffer
//      ctxdma 0xfb000000 (GV100 form, large pages), bound for the core and every window channel (7.5 step 2), the block flushed through
//      BAR1 (0x070000) before INST names it;
//   3. NvEvoEngine::init (7.4: ownership, the capability area, INST, the interrupt enables) and the resource masks;
//   4. the core channel on its push buffer (6.3), the core init methods with the window usage bounds (7.5 step 4) and the capability area
//      read (7.5 step 5, 5.10); then the window channels of the heads (7.5 step 6: window 2h of head h, the static mapping the display
//      device uses; window-immediate and cursor channels are not made, nothing of the device sends to them);
//   5. the interrupt: the supervisor's stage work (NvEvoSuperStage) and NvEvoIrq with the GPIO block, fed from this unit's interrupt path:
//      on TU10x / TU11x the PMC stall tree bits 26 (display) and 21 (GPIO and I2C) of 5.1 and 14.1, on GA10x vectors 154 and 149 of leaf
//      4 of the vector tree (14.1); the fast routine reads and acknowledges the display's status (NvEvoIrq::fast), the deferred work runs
//      the stages and hot plug;
//   6. what the VBIOS left lit (7.5 step 7, 12.3.6), the output engine (OR choice and routing, DP training, HDMI, HD audio, panel power,
//      backlight) and the NvEvoDisplayDevice on a scanout area of VRAM seen through BAR1 (32 MiB, or the largest power of two down to
//      8 MiB): the heads the VBIOS lit are taken over without blanking, a dark connector with a monitor is lit at its preferred timing;
//   7. hot plug (DisplayEvo.md 12.13.2): each DCB connector with a hot-plug pin in the connector table is watched on both edges.
//
// The memory comes through INvTuringDisplayMemory: VRAM blocks with a CPU view and the BAR1 write flush. NvTuringHostDisplayMemory is the
// one over the non-GSP host (NvTuringInstmem's VRAM, NvTuringHost::bar1_map, the CPU's mapping of BAR1); NvTuringHostDisplay puts the
// two together, registered as a user of the host so that a host stop takes the display down first.
//
// Not synchronized itself: start() and stop() come from the owner's thread. The display device returned by display() has its own mutex and
// may be used from another thread (the desktop); a hot-plug refresh takes that mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreInit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHotplug.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoModeset.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoSuperStage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoTakeover.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringDisplayBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringHost.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringIrq.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

// The scanout area: 3840 x 2160 at 4 bytes a pixel is 31.6 MiB, so 32 MiB holds a 4K picture; a board that cannot give that much gets the
// largest power of two down to 8 MiB (1920 x 1080 needs 7.9 MiB).
inline constexpr uint64_t kNvTuringScanoutBytes = 32ull << 20;
inline constexpr uint64_t kNvTuringMinScanoutBytes = 8ull << 20;
inline constexpr uint64_t kNvTuringScanoutAlign = 1ull << 20;
// The display's objects in one VRAM block: the instance block at 0 (64 KiB, 64 KiB aligned), the sync buffer at 64 KiB, the core push
// buffer at 68 KiB and the push buffer of window n at 72 KiB + 4 KiB n (all 4 KiB, 4 KiB aligned: DisplayEvo.md 6.3, 9.4).
inline constexpr uint32_t kNvTuringDisplayWindows = 8;
inline constexpr uint64_t kNvTuringDisplaySyncOffset = 0x10000, kNvTuringDisplayCorePushOffset = 0x11000, kNvTuringDisplayWindowPushOffset = 0x12000;
inline constexpr uint64_t kNvTuringDisplayObjectBytes = 0x20000;
inline constexpr uint64_t kNvTuringDisplayObjectAlign = 0x10000;
// 14.1: the display and GPIO/I2C sources. TU10x and TU11x: PMC stall bits; GA10x: fixed bits of leaf 4 of the vector tree.
inline constexpr uint32_t kNvTuringPmcDisplayBit = 26, kNvTuringPmcGpioBit = 21;
inline constexpr uint32_t kNvTuringDisplayVector = 154, kNvTuringGpioVector = 149;
// DisplayEvo.md 6.4: the BAR1 write flush before the engine reads what the CPU wrote through BAR1.
inline constexpr uint32_t kNvTuringBar1Flush = 0x070000;
inline constexpr uint64_t kNvTuringBar1FlushTimeoutUs = 2'000'000;

// One VRAM block of the display with its CPU view.
struct NvTuringDisplayObject {
  uint64_t vram = 0;        // VRAM address
  uint64_t bytes = 0;
  uint64_t bar1 = 0;        // BAR1 offset of the CPU's view
  ByteView view;            // the CPU view of [vram, vram + bytes)
  uint64_t handle = 0;      // non-zero while allocated
  bool valid() const { return handle != 0; }
};

class INvTuringDisplayMemory {
 public:
  // `bytes` of VRAM (a 4 KiB multiple) aligned to `align` (a power of two, at least 4 KiB), with a CPU view. Empty when there is no room
  // (VRAM or BAR1) or no view can be had. The VRAM is not cleared.
  [[nodiscard]] virtual Optional<NvTuringDisplayObject> allocate(uint64_t bytes, uint64_t align) = 0;
  virtual void release(NvTuringDisplayObject& object) = 0;
  // The BAR1 write path flushed (DisplayEvo.md 6.4: 1 to 0x070000, bit 1 polled clear for 2 s). False on a timeout or a lost GPU.
  [[nodiscard]] virtual bool flush() = 0;

 protected:
  INvTuringDisplayMemory() = default;
  ~INvTuringDisplayMemory() = default;
};

// The CPU's view of a BAR1 range (the kernel maps the aperture; host tests lend memory). Empty when it cannot be mapped. A view stays valid
// for as long as the provider lives.
class INvTuringAperture {
 public:
  [[nodiscard]] virtual ByteView map(uint64_t offset, uint64_t bytes) = 0;

 protected:
  INvTuringAperture() = default;
  ~INvTuringAperture() = default;
};

// INvTuringAperture over the kernel's register mapper: the CPU's mapping of [BAR1 base + offset, + bytes). Mappings are kept (the mapper
// has no unmap) and handed out again for the same offset; a range of a scanout's size (8 MiB or more) is also asked to combine writes.
class NvTuringBar1Aperture final : public INvTuringAperture {
 public:
  static constexpr uint32_t kMaxMappings = 8;
  void set(IRegisterMapper* mapper, uint64_t base, uint64_t bytes);
  [[nodiscard]] ByteView map(uint64_t offset, uint64_t bytes) override;

 private:
  struct Mapping {
    uint64_t offset = 0, bytes = 0;
    ByteView view;
  };
  IRegisterMapper* mapper_ = nullptr;
  uint64_t base_ = 0, bytes_ = 0;
  Mapping mappings_[kMaxMappings];
};

// The BAR1 write flush of DisplayEvo.md 6.4 on `bar0`.
[[nodiscard]] bool nv_turing_bar1_flush(driver::IRegisterSpace& bar0, driver::ITimeSource& time);

// INvTuringDisplayMemory over a running non-GSP host: VRAM-only blocks of its instance memory, each mapped through BAR1 with the pitch kind
// at 4 KiB pages (NvTuringHost::bar1_map), seen through `bar1`. At most kMaxObjects at a time.
class NvTuringHostDisplayMemory final : public INvTuringDisplayMemory {
 public:
  static constexpr uint32_t kMaxObjects = 4;
  NvTuringHostDisplayMemory(NvTuringHost& host, INvTuringAperture& bar1) : host_(host), bar1_(bar1) {}
  ~NvTuringHostDisplayMemory() { release_all(); }
  NvTuringHostDisplayMemory(const NvTuringHostDisplayMemory&) = delete;
  NvTuringHostDisplayMemory& operator=(const NvTuringHostDisplayMemory&) = delete;

  [[nodiscard]] Optional<NvTuringDisplayObject> allocate(uint64_t bytes, uint64_t align) override;
  void release(NvTuringDisplayObject& object) override;
  [[nodiscard]] bool flush() override;
  void release_all();
  uint32_t live() const { return live_; }

 private:
  struct Slot {
    NvTuringVramObject vram;
    uint64_t bar1 = 0, mapped = 0;
  };
  NvTuringHost& host_;
  INvTuringAperture& bar1_;
  Slot slots_[kMaxObjects];
  uint32_t live_ = 0;
};

// Section 12's classes of the chips this display drives (TU10x, TU11x, GA10x). Empty for any other chip.
[[nodiscard]] Optional<NvTuringDisplayClasses> nv_turing_host_display_classes(const NvTuringChip& chip);

struct NvTuringDisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  INvTuringDisplayMemory* memory = nullptr;
  NvTuringIrq* irq = nullptr;               // started by the owner
  NvTuringDisplayBios* bios = nullptr;      // loaded: the board's DCB, GPIO, CCB, connector table, display tables and scripts
  const NvTuringChip* chip = nullptr;
  uint64_t vram_bytes = 0;                  // usable VRAM (the VRAM and framebuffer ctxdmas cover it)
  const char* name = "NVIDIA Turing display";
  // Test seams: where EDIDs and the sinks' AUX and DDC buses come from. Null: the board's DDC pins and AUX channels.
  nv_evo::INvEvoEdidSource* edid = nullptr;
  nv_evo::INvEvoLinkProvider* links = nullptr;
};

// The step of start() that failed.
enum class NvTuringDisplayStep : uint8_t { None, Identify, Memory, Instance, Engine, CoreChannel, CoreInit, Capabilities, Windows,
                                           Interrupt, BootState, Scanout, Hotplug };
[[nodiscard]] const char* nv_turing_display_step_name(NvTuringDisplayStep step);

class NvTuringDisplay final : private nv_evo::INvEvoEventSink {
 public:
  explicit NvTuringDisplay(const NvTuringDisplayConfig& config) : config_(config) {}
  ~NvTuringDisplay() { stop(); }
  NvTuringDisplay(const NvTuringDisplay&) = delete;
  NvTuringDisplay& operator=(const NvTuringDisplay&) = delete;

  // Steps 0 to 7. BadArgument for a configuration without its services or a BIOS that is not loaded; Unsupported for a chip this display
  // does not drive or whose DisplayEvo identification disagrees with section 12; NoSpace when memory runs out; the engine's statuses
  // otherwise, with step() naming where. On failure everything already done is undone.
  [[nodiscard]] nv_evo::NvEvoStatus start();
  void stop();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  NvTuringDisplayStep step() const { return step_; }

  // The display device while running. lit(): it shows a picture (a board without a monitor and nothing lit has none until hot plug).
  nv_evo::NvEvoDisplayDevice* display() { return running() && device_.has_value() ? &device_.value() : nullptr; }
  bool lit() const { return __atomic_load_n(&lit_, __ATOMIC_RELAXED); }

  // For the owner and the tests.
  const NvTuringDisplayClasses& classes() const { return classes_; }
  const nv_evo::NvEvoChip& evo_chip() const { return evo_; }
  const nv_evo::NvEvoResources& resources() const { return resources_; }
  const nv_evo::NvEvoCaps& caps() const { return caps_; }
  const nv_evo::NvEvoBootState& boot_state() const { return boot_; }
  const NvTuringDisplayObject& objects() const { return objects_; }
  const NvTuringDisplayObject& scanout() const { return scanout_; }
  uint64_t instance_address() const { return objects_.vram; }
  nv_evo::NvEvoChannelId core_channel() const { return core_; }
  uint32_t window_channels() const { return window_mask_; }   // bit n: window n's channel runs
  uint32_t sync_ctxdma() const { return sync_ctxdma_; }
  uint32_t vram_ctxdma() const { return vram_ctxdma_; }
  uint32_t framebuffer_ctxdma() const { return fb_ctxdma_; }
  uint32_t watched_connectors() const { return watched_; }
  bool uses_pmc() const { return pmc_; }
  uint32_t interrupts() const { return __atomic_load_n(&interrupts_, __ATOMIC_RELAXED); }
  uint32_t hotplug_refreshes() const { return __atomic_load_n(&refreshes_, __ATOMIC_RELAXED); }
  uint32_t device_lost_events() const { return __atomic_load_n(&lost_events_, __ATOMIC_RELAXED); }
  uint32_t exceptions() const { return __atomic_load_n(&exceptions_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] nv_evo::NvEvoStatus fail(NvTuringDisplayStep step, nv_evo::NvEvoStatus status);
  [[nodiscard]] nv_evo::NvEvoStatus identify();
  [[nodiscard]] nv_evo::NvEvoStatus memory();
  [[nodiscard]] nv_evo::NvEvoStatus instance();
  [[nodiscard]] nv_evo::NvEvoStatus core();
  [[nodiscard]] nv_evo::NvEvoStatus windows();
  [[nodiscard]] nv_evo::NvEvoStatus interrupt();
  [[nodiscard]] nv_evo::NvEvoStatus scanout_area();
  [[nodiscard]] nv_evo::NvEvoStatus hotplug();
  void teardown();

  // The interrupt path's routines (context = this): the fast one hands the source to NvEvoIrq, the work pumps its deferred routine.
  static bool fast_routine(void* self, uint32_t vector);
  static void work_routine(void* self, uint32_t vector);

  // INvEvoEventSink: after the supervisor's stage work (NvEvoSuperSink runs it first), the rest of what the interrupt saw.
  void on_display_events(const nv_evo::NvEvoEvents& events) override;

  NvTuringDisplayConfig config_;
  NvTuringDisplayClasses classes_;
  nv_evo::NvEvoChip evo_;
  nv_evo::NvEvoPmcBits pmc_bits_;
  nv_evo::NvEvoResources resources_;
  nv_evo::NvEvoCaps caps_;
  nv_evo::NvEvoBootState boot_;
  nv_evo::NvEvoChannelId core_;
  nv_evo::NvEvoChannelId window_ids_[kNvTuringDisplayWindows];
  uint32_t planned_windows_ = 0;   // window 2h of every head that exists
  uint32_t window_mask_ = 0;       // the window channels started
  NvTuringDisplayObject objects_, scanout_;
  ArrayView<uint32_t> instance_words_, sync_words_, core_words_;
  ArrayView<uint32_t> window_words_[kNvTuringDisplayWindows];
  uint32_t sync_ctxdma_ = 0, vram_ctxdma_ = 0, fb_ctxdma_ = 0;
  Optional<nv_evo::NvEvoEngine> engine_;
  bool engine_up_ = false, core_started_ = false;
  Optional<nv_evo::NvEvoPushBuffer> core_push_;
  Optional<nv_evo::NvEvoPushBuffer> window_push_[kNvTuringDisplayWindows];
  nv_evo::NvEvoPushBuffer* window_list_[kNvTuringDisplayWindows] = {};
  Optional<nv_evo::NvEvoOutputs> outputs_;
  Optional<nv_evo::NvEvoSuperStage> stage_;
  Optional<nv_evo::NvEvoSuperSink> super_;
  Optional<nv_evo::NvEvoGpio> gpio_;
  Optional<nv_evo::NvEvoIrq> irq_;
  bool irq_started_ = false;
  bool pmc_ = false;                    // the sources come through the PMC tree (TU10x, TU11x)
  uint32_t routines_ = 0;               // bit 0 display, bit 1 GPIO: registered with the interrupt path
  Optional<nv_evo::NvEvoHotplug> hotplug_;
  uint32_t watched_ = 0;
  Optional<nv_evo::NvEvoCcbLinks> links_;
  Optional<nv_evo::NvEvoDdcEdidSource> edid_;
  Optional<nv_evo::NvEvoBiosOutputList> output_list_;
  Optional<nv_evo::NvEvoOutputEngine> output_engine_;
  Optional<nv_evo::NvEvoDisplayDevice> device_;
  bool lit_ = false;
  bool running_ = false;
  NvTuringDisplayStep step_ = NvTuringDisplayStep::None;
  // Counted from the interrupt path and the deferred work on any core; read by the owner.
  alignas(kCacheLineBytes) uint32_t interrupts_ = 0;
  uint32_t refreshes_ = 0, lost_events_ = 0, exceptions_ = 0;
};

// The display of a running non-GSP host: the memory over the host and the display on it, a user of the host (a host stop or suspend takes
// the display down before the host's memory goes).
class NvTuringHostDisplay final : private INvTuringHostUser {
 public:
  NvTuringHostDisplay(NvTuringHost& host, INvTuringAperture& bar1) : host_(host), memory_(host, bar1) {}
  ~NvTuringHostDisplay() { stop(); }
  NvTuringHostDisplay(const NvTuringHostDisplay&) = delete;
  NvTuringHostDisplay& operator=(const NvTuringHostDisplay&) = delete;

  // `config.memory` is ignored (the host's is used). BadArgument when the host is not running or has no room for another user.
  [[nodiscard]] nv_evo::NvEvoStatus start(const NvTuringDisplayConfig& config);
  void stop();
  bool running() const { return display_.has_value() && display_->running(); }
  NvTuringDisplay* display() { return display_.has_value() ? &display_.value() : nullptr; }
  NvTuringDisplayStep step() const { return step_; }
  const NvTuringHostDisplayMemory& memory() const { return memory_; }

 private:
  void host_stopping() override;

  NvTuringHost& host_;
  NvTuringHostDisplayMemory memory_;
  Optional<NvTuringDisplay> display_;
  NvTuringDisplayStep step_ = NvTuringDisplayStep::None;
  bool user_ = false;
};

}  // namespace hardware::nv_turing
