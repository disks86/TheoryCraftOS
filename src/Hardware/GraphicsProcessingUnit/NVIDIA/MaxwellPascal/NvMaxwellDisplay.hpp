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

// The Maxwell / Pascal display (docs/Hardware/Nvidia/MaxwellPascal.md section 12, 7 step 7 "PFIFO, copy engines, display"; the engine
// itself is DisplayEvo.md 6.3, 6.5, 7.3, 7.5, 12 and 14), brought up on this unit's memory and interrupt paths, with the DisplayEvo unit
// doing every register and method sequence:
//
//   0. identification (12's table): GM107_DISP 0x9470 / core 0x947d, GM200_DISP 0x9570 / 0x957d, GP100_DISP 0x9770 / 0x977d, GP102_DISP
//      0x9870 / 0x987d, with the GK110 base (0x927c) and the GK104 overlay (0x917e), overlay immediate (0x917b) and cursor (0x917a) channels;
//      the GF119 channel-control scheme on GM107..GP100, the GP102 scheme (push registers at 0x611494, errors at 0x6111f0) on GP102..GP108.
//      DisplayEvo's identification is checked against this table, so a disagreement between the two documents refuses the display.
//      GM108 has GM107_DISP (1.3: most boards use no output of it, which their DCB says); the Tegra parts have no EVO display.
//   1. memory (DisplayEvo.md 6.5, 7.5 steps 1 and 3): one VRAM block holding the 64 KiB instance block (64 KiB aligned), the 4 KiB sync
//      buffer and the 4 KiB core push buffer (push buffers in VRAM: the GP10x 40-bit push-buffer limit of DisplayEvo.md 16 cannot arise),
//      the RAMHT cleared and the core channel's three ctxdmas bound (SYNCBUF 0xf0000000, VRAM 0xf0000001 over all of VRAM, the pitch
//      framebuffer ctxdma 0xfb000000); the CPU writes go through BAR1 and are flushed (0x070000) before INST points at the block;
//   2. NvEvoEngine::init (7.3) and the resource masks;
//   3. the core channel on its push buffer (6.3: the GP102 start-up of 12 on GP102..GP108), SET_CONTEXT_DMA_NOTIFIER and GET_CAPABILITIES
//      (7.5 steps 4 and 5);
//   4. the supervisor's stage work (NvEvoSuperStage: GM200+ SOR routing of 12), the interrupt (NvEvoIrq with the GPIO block: PMC bits
//      0x04000000 DISP and 0x00200000 GPIO/I2C, 5.1), what the VBIOS left lit (7.5 step 7), the output engine (DP training with the GM107
//      patterns or the GM200 per-lane drive of 12, HDMI 2.0 scrambling at 0x61c5bc, HD audio from 0x08a15c / 0x101034 / 0x10ebb0), and the
//      NvEvoDisplayDevice on a scanout area of VRAM seen through BAR1; the heads the VBIOS lit are taken over without blanking;
//   5. hot plug (DisplayEvo.md 12.13.2): each DCB connector with a hot-plug pin is watched on both edges; the GPIO edges come through
//      NvEvoIrq's GPIO block, so the deferred routine refreshes the connectors.
//
// The VRAM the display uses is seen by the CPU through BAR1 windows (NvMaxwellBar1DisplayMemory): BAR1 is the firmware's linear view of
// VRAM (NvMaxwellMemory), so each object gets a 2 MiB-aligned window carved from the top of that view below the USERD window, mapped onto
// its own VRAM block, and the linear view is put back when it is released.
//
// Not synchronized itself: the device calls start(), stop() and interrupt() under its owner's lock. The display device returned by
// display() has its own mutex and may be used from another thread (the desktop); a hot-plug refresh takes that mutex.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDisplayBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_maxwell {

// The scanout area: 3840 x 2160 at the EVO pitch is 31.6 MiB, so 32 MiB holds a 4K picture; a board that cannot give that much gets the
// largest power of two down to 8 MiB (1920 x 1080 needs 7.9 MiB).
inline constexpr uint64_t kNvMaxwellScanoutBytes = 32ull << 20;
inline constexpr uint64_t kNvMaxwellMinScanoutBytes = 8ull << 20;
// A BAR1 window: a 2 MiB multiple at a 2 MiB boundary, the largest page of the linear view (Pascal, 9.2), so that carving it out never
// cuts a page of that view.
inline constexpr uint64_t kNvMaxwellBar1WindowAlign = 2ull << 20;
// The display's objects in one VRAM block: the instance block at 0 (64 KiB, 64 KiB aligned), the sync buffer at 64 KiB, the core push
// buffer at 68 KiB (both 4 KiB, 4 KiB aligned: DisplayEvo.md 6.3, 9.4).
inline constexpr uint64_t kNvMaxwellDisplaySyncOffset = 0x10000, kNvMaxwellDisplayPushOffset = 0x11000;
inline constexpr uint64_t kNvMaxwellDisplayObjectBytes = 0x20000;

// Section 12's table, as this unit reads it.
struct NvMaxwellDisplayClasses {
  NvMaxwellDisplay display = NvMaxwellDisplay::None;
  uint32_t root = 0, core = 0, base = 0, overlay = 0, overlay_imm = 0, cursor = 0;
  bool gp102_scheme = false;   // the GP102 channel control (12): push registers at 0x611494, errors at 0x6111f0
};
// Empty for a chip without an EVO display engine (the Tegra parts).
Optional<NvMaxwellDisplayClasses> nvmaxwell_display_classes(const NvMaxwellChip& chip);

// The CPU's view of a BAR1 range (the kernel maps the aperture; host tests lend memory). Empty when it cannot be mapped. A view stays
// valid for as long as the provider lives.
class INvMaxwellAperture {
 public:
  [[nodiscard]] virtual ByteView map(uint64_t offset, uint64_t bytes) = 0;

 protected:
  INvMaxwellAperture() = default;
  ~INvMaxwellAperture() = default;
};

// One VRAM block of the display with its BAR1 window and CPU view.
struct NvMaxwellDisplayObject {
  NvMaxwellVramBlock vram;
  uint64_t window = 0;        // BAR1 offset of the window
  uint64_t window_bytes = 0;  // the window (a kNvMaxwellBar1WindowAlign multiple)
  ByteView view;              // the CPU view of [vram.address, vram.address + vram.bytes)
  bool valid() const { return vram.valid; }
};

class INvMaxwellDisplayMemory {
 public:
  // `bytes` of VRAM (a 64 KiB multiple) aligned to `align`, `scanout` for a displayable heap (7.4 steps 1-2), with a CPU view. Empty when
  // there is no room (VRAM or BAR1) or the view cannot be had.
  [[nodiscard]] virtual Optional<NvMaxwellDisplayObject> allocate(uint64_t bytes, uint64_t align, bool scanout) = 0;
  virtual void release(NvMaxwellDisplayObject& object) = 0;
  // The host write path flushed (0x070000) after CPU writes the engine is about to read.
  [[nodiscard]] virtual NvMaxwellStatus flush() = 0;

 protected:
  INvMaxwellDisplayMemory() = default;
  ~INvMaxwellDisplayMemory() = default;
};

// INvMaxwellDisplayMemory over the memory stage: VRAM from its allocator, windows carved downward from `top` (a 2 MiB-aligned BAR1 offset
// inside the linear view: the start of the USERD window) in BAR1's address space, each mapped with the pitch kind and the BAR1 TLB
// invalidated. release() maps the window back onto the linear view. At most kMaxWindows objects at a time.
class NvMaxwellBar1DisplayMemory final : public INvMaxwellDisplayMemory {
 public:
  static constexpr uint32_t kMaxWindows = 4;

  NvMaxwellBar1DisplayMemory(NvMaxwellMemory& memory, driver::IRegisterSpace& bar0, driver::ITimeSource& time, INvMaxwellAperture& cpu,
                             uint64_t top);
  ~NvMaxwellBar1DisplayMemory();
  NvMaxwellBar1DisplayMemory(const NvMaxwellBar1DisplayMemory&) = delete;
  NvMaxwellBar1DisplayMemory& operator=(const NvMaxwellBar1DisplayMemory&) = delete;

  [[nodiscard]] Optional<NvMaxwellDisplayObject> allocate(uint64_t bytes, uint64_t align, bool scanout) override;
  void release(NvMaxwellDisplayObject& object) override;
  [[nodiscard]] NvMaxwellStatus flush() override;
  uint32_t live() const { return live_; }
  uint64_t lowest_window() const { return cursor_; }

 private:
  struct Window {
    uint64_t start = 0, bytes = 0;
    bool used = false;
  };
  [[nodiscard]] bool map_window(uint64_t window, uint64_t window_bytes, const NvMaxwellVramBlock& block);
  void restore_window(uint64_t window, uint64_t window_bytes, uint64_t mapped_bytes);

  NvMaxwellMemory& memory_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  INvMaxwellAperture& cpu_;
  uint64_t top_ = 0, cursor_ = 0;
  Window windows_[kMaxWindows];
  uint32_t live_ = 0;
};

struct NvMaxwellDisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  INvMaxwellDisplayMemory* memory = nullptr;
  NvMaxwellDisplayBios* bios = nullptr;     // the board's DCB, GPIO, CCB, connector table and scripts
  NvMaxwellChip chip;
  uint64_t vram_bytes = 0;                  // all of VRAM (the VRAM and framebuffer ctxdmas cover it)
  const char* name = "NVIDIA Maxwell/Pascal display";
  // Test seams: where EDIDs and the sinks' AUX and DDC buses come from. Null: the board's DDC pins and AUX channels.
  nv_evo::INvEvoEdidSource* edid = nullptr;
  nv_evo::INvEvoLinkProvider* links = nullptr;
};

// The step of start() that failed.
enum class NvMaxwellDisplayStep : uint8_t { None, Identify, Memory, Instance, Engine, CoreChannel, CoreInit, Capabilities, BootState,
                                            Scanout, Hotplug };
const char* nvmaxwell_display_step_name(NvMaxwellDisplayStep step);

// DisplayEvo's status in this unit's terms: Timeout and DeviceLost keep their meaning, NoSpace is OutOfMemory, a table entry that is not
// there NoFirmware, GspOwned and Unsupported Unsupported, a refused argument or a truncated table BadArgument, a sink or link failure
// FirmwareError (the VBIOS scripts or the sink did not do what they should).
NvMaxwellStatus nvmaxwell_display_status(nv_evo::NvEvoStatus status);

class NvMaxwellDisplayEngine final : private nv_evo::INvEvoEventSink {
 public:
  explicit NvMaxwellDisplayEngine(const NvMaxwellDisplayConfig& config) : config_(config) {}
  ~NvMaxwellDisplayEngine() { stop(); }
  NvMaxwellDisplayEngine(const NvMaxwellDisplayEngine&) = delete;
  NvMaxwellDisplayEngine& operator=(const NvMaxwellDisplayEngine&) = delete;

  // Steps 0 to 5. BadArgument for a configuration without its services; Unsupported for a chip without a display engine or whose
  // DisplayEvo identification disagrees with section 12; the engine's and memory's statuses otherwise, with step() naming where. On
  // failure everything already done is undone.
  [[nodiscard]] NvMaxwellStatus start();
  void stop();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  NvMaxwellDisplayStep step() const { return step_; }
  nv_evo::NvEvoStatus evo_status() const { return evo_status_; }

  // The display device while running. lit(): it shows a picture (a board without a monitor and nothing lit has none until hot plug).
  nv_evo::NvEvoDisplayDevice* display() { return device_.has_value() ? &device_.value() : nullptr; }
  bool lit() const { return __atomic_load_n(&lit_, __ATOMIC_RELAXED); }
  // The PMC_INTR bits the display owns (5.1: DISP, GPIO/I2C).
  uint32_t interrupt_bits() const { return running_ ? pmc_.display | pmc_.gpio_aux : 0; }
  // The device's dispatch for those bits (14.1): NvEvoIrq's fast routine reads and acknowledges the display and GPIO status, then its
  // deferred work (supervisor stages, hot plug) runs here when no thread runs it. False when not running or nothing was ours.
  bool interrupt(uint32_t pmc_leaf0);

  // For the owner and the tests.
  const NvMaxwellDisplayClasses& classes() const { return classes_; }
  const nv_evo::NvEvoChip& evo_chip() const { return chip_; }
  const nv_evo::NvEvoResources& resources() const { return resources_; }
  const nv_evo::NvEvoCaps& caps() const { return caps_; }
  const nv_evo::NvEvoBootState& boot_state() const { return boot_; }
  const NvMaxwellDisplayObject& objects() const { return objects_; }
  const NvMaxwellDisplayObject& scanout() const { return scanout_; }
  uint64_t instance_address() const { return objects_.vram.address; }
  uint64_t sync_address() const { return objects_.vram.address + kNvMaxwellDisplaySyncOffset; }
  uint64_t push_address() const { return objects_.vram.address + kNvMaxwellDisplayPushOffset; }
  ArrayView<uint32_t> sync_words() { return sync_words_; }
  ArrayView<uint32_t> push_words() { return push_words_; }
  nv_evo::NvEvoUserArea core_user() const { return user_; }
  nv_evo::NvEvoChannelId core_channel() const { return core_; }
  uint32_t watched_connectors() const { return watched_; }
  uint32_t sync_ctxdma() const { return sync_ctxdma_; }
  uint32_t vram_ctxdma() const { return vram_ctxdma_; }
  uint32_t framebuffer_ctxdma() const { return fb_ctxdma_; }
  uint32_t hotplug_refreshes() const { return __atomic_load_n(&refreshes_, __ATOMIC_RELAXED); }
  uint32_t interrupts() const { return interrupts_; }
  uint32_t device_lost_events() const { return __atomic_load_n(&lost_events_, __ATOMIC_RELAXED); }
  uint32_t exceptions() const { return __atomic_load_n(&exceptions_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] NvMaxwellStatus fail(NvMaxwellDisplayStep step, NvMaxwellStatus status);
  [[nodiscard]] NvMaxwellStatus fail_evo(NvMaxwellDisplayStep step, nv_evo::NvEvoStatus status);
  [[nodiscard]] NvMaxwellStatus identify();
  [[nodiscard]] NvMaxwellStatus memory();
  [[nodiscard]] NvMaxwellStatus instance();
  [[nodiscard]] NvMaxwellStatus channel();
  [[nodiscard]] NvMaxwellStatus scanout_area();
  [[nodiscard]] NvMaxwellStatus hotplug();
  void teardown();

  // INvEvoEventSink: after the supervisor's stage work (NvEvoSuperSink runs it first), the rest of what the interrupt saw.
  void on_display_events(const nv_evo::NvEvoEvents& events) override;

  NvMaxwellDisplayConfig config_;
  NvMaxwellDisplayClasses classes_;
  nv_evo::NvEvoChip chip_;
  nv_evo::NvEvoPmcBits pmc_;
  nv_evo::NvEvoResources resources_;
  nv_evo::NvEvoCaps caps_;
  nv_evo::NvEvoBootState boot_;
  nv_evo::NvEvoChannelId core_;
  nv_evo::NvEvoUserArea user_;
  NvMaxwellDisplayObject objects_, scanout_;
  ArrayView<uint32_t> instance_words_, sync_words_, push_words_;
  uint32_t sync_ctxdma_ = 0, vram_ctxdma_ = 0, fb_ctxdma_ = 0;
  Optional<nv_evo::NvEvoEngine> engine_;
  bool engine_up_ = false;
  bool core_started_ = false;
  Optional<nv_evo::NvEvoPushBuffer> push_buffer_;
  Optional<nv_evo::NvEvoOutputs> outputs_;
  Optional<nv_evo::NvEvoSuperStage> stage_;
  Optional<nv_evo::NvEvoSuperSink> super_;
  Optional<nv_evo::NvEvoGpio> gpio_;
  Optional<nv_evo::NvEvoIrq> irq_;
  bool irq_started_ = false;
  Optional<nv_evo::NvEvoHotplug> hotplug_;
  uint32_t watched_ = 0;
  Optional<nv_evo::NvEvoCcbLinks> links_;
  Optional<nv_evo::NvEvoDdcEdidSource> edid_;
  Optional<nv_evo::NvEvoBiosOutputList> output_list_;
  Optional<nv_evo::NvEvoOutputEngine> output_engine_;
  Optional<nv_evo::NvEvoDisplayDevice> device_;
  bool lit_ = false;
  bool running_ = false;
  NvMaxwellDisplayStep step_ = NvMaxwellDisplayStep::None;
  nv_evo::NvEvoStatus evo_status_ = nv_evo::NvEvoStatus::Ok;
  uint32_t refreshes_ = 0, interrupts_ = 0, lost_events_ = 0, exceptions_ = 0;
};

}  // namespace hardware::nv_maxwell
