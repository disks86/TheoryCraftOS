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

// The Kepler display (docs/Hardware/Nvidia/NVE0Kepler.md section 12: "GF119-style EVO with Kepler class numbers"; the engine itself is
// DisplayEvo.md 7.3 and 7.5) brought up on this unit's memory and interrupt paths, with the DisplayEvo unit doing every register and
// method sequence:
//
//   1. memory (DisplayEvo.md 6.5, 7.5 steps 1 and 3): the 64 KiB instance block (64 KiB aligned), the 4 KiB sync buffer and the 4 KiB core
//      push buffer, all VRAM objects of the instance heap; the RAMHT cleared and the core channel's three ctxdmas created and bound
//      (SYNCBUF 0xf0000000 over the sync buffer, VRAM 0xf0000001 over all of VRAM, the pitch framebuffer ctxdma 0xfb000000), then the BAR
//      write path flushed, so the engine sees them before INST points at the block;
//   2. NvEvoEngine::init (7.3: the capability copies, the VBIOS hand-over, INST = (block >> 8) | 9, the interrupt enables, the underflow
//      reporting some GK104 VBIOSes leave on turned off) and the resource masks;
//   3. the core channel started on its push buffer (6.3), its init methods (SET_CONTEXT_DMA_NOTIFIER = SYNCBUF) and the capability read
//      through GET_CAPABILITIES into the core notifier (7.5 steps 4 and 5);
//   4. the supervisor's stage work (NvEvoSuperStage), the display interrupt (NvEvoIrq, its deferred work feeding the stage work), what
//      the VBIOS left lit (7.5 step 7), the output engine with the board's links, and the NvEvoDisplayDevice on a scanout area of VRAM
//      mapped through BAR1, initialised: the heads the VBIOS lit are taken over without blanking;
//   4a. the plane channels (NvKeplerDisplayPlanes: base, overlay, overlay-immediate and cursor of every head, their RAMHT entries, the
//      usage bounds the takeover's UPDATE applies) and the vblank and exception delivery from the interrupt's deferred work to them. A
//      plane channel that does not start leaves the display running without planes (planes() null, planes_status() says why); only a
//      lost device fails the display. The display device is offered through NvKeplerScreen, which parks the planes around its commits;
//   5. hot plug (DisplayEvo.md 12.13.2): each DCB connector with a hot-plug pin in the connector table is watched (both edges of its GPIO
//      line). The GPIO interrupt itself stays NvKeplerGpio's (14.5: PMC bit 21 is acknowledged there), so NvEvoIrq is given no GPIO or
//      AUX block and the device hands the edges it acknowledged to gpio_edges().
//
// What stays the device's: the PMC routing. PDISP (PMC bit 0x04000000) is unmasked by the device once start() succeeded and masked again
// before stop(); the device's PDISP handler calls interrupt(). stop() undoes everything in reverse (the display device first, then the
// interrupt work, the watches, the core channel stopped, the engine fini, the scanout unmapped and the objects given back). The picture
// the last commit showed stays on screen with the engine's interrupts off, as DisplayEvo.md 7.4 describes for the VBIOS console.
//
// Not synchronized itself: the device calls start(), stop(), interrupt() and gpio_edges() under its owner's lock. The display device
// returned by display() has its own mutex and may be used from another thread (the desktop); a hot-plug refresh takes that mutex.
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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplayBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDisplayPlanes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerInstmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

// The scanout area the display asks for: 3840 x 2160 at the EVO pitch of 15360 bytes (nv_evo_framebuffer_pitch) is 31.6 MiB, so 32 MiB
// holds every single-monitor 4K picture and the side-by-side layouts of smaller monitors. A board whose VRAM or BAR1 cannot give that much
// gets the largest power-of-two part down to kNvKeplerMinScanoutBytes (8 MiB: 1920 x 1080 needs 7.9 MiB).
inline constexpr uint64_t kNvKeplerScanoutBytes = 32ull << 20;
inline constexpr uint64_t kNvKeplerMinScanoutBytes = 8ull << 20;

// The VRAM the display needs, as the device provides it: instance-heap objects with CPU views and a BAR1 view of the scanout area.
class INvKeplerDisplayMemory {
 public:
  // `bytes` of zeroed VRAM aligned to `align`, with a CPU view. Empty when there is no room.
  [[nodiscard]] virtual Optional<NvKeplerObject> allocate(uint64_t bytes, uint64_t align) = 0;
  virtual void release(const NvKeplerObject& object) = 0;
  // The CPU view of [vram, vram + bytes) for drawing the picture (BAR1). Empty when it cannot be mapped. One mapping at a time.
  [[nodiscard]] virtual Optional<ByteView> map_scanout(uint64_t vram, uint64_t bytes) = 0;
  virtual void unmap_scanout() = 0;
  // The BAR write-path flush after CPU writes the engine is about to read.
  [[nodiscard]] virtual NvKeplerStatus flush() = 0;

 protected:
  INvKeplerDisplayMemory() = default;
  ~INvKeplerDisplayMemory() = default;
};

// INvKeplerDisplayMemory over the instance memory: objects from its heap (BAR2 views), the scanout through bar1_map / bar1_view with the
// pitch kind 0x00 (DisplayEvo.md 9.1: the core surface is pitch linear here).
class NvKeplerInstmemDisplayMemory final : public INvKeplerDisplayMemory {
 public:
  explicit NvKeplerInstmemDisplayMemory(NvKeplerInstmem& instmem) : instmem_(instmem) {}
  ~NvKeplerInstmemDisplayMemory() { unmap_scanout(); }
  NvKeplerInstmemDisplayMemory(const NvKeplerInstmemDisplayMemory&) = delete;
  NvKeplerInstmemDisplayMemory& operator=(const NvKeplerInstmemDisplayMemory&) = delete;

  [[nodiscard]] Optional<NvKeplerObject> allocate(uint64_t bytes, uint64_t align) override { return instmem_.allocate(bytes, align); }
  void release(const NvKeplerObject& object) override { (void)instmem_.release(object); }
  [[nodiscard]] Optional<ByteView> map_scanout(uint64_t vram, uint64_t bytes) override;
  void unmap_scanout() override;
  [[nodiscard]] NvKeplerStatus flush() override { return instmem_.flush(); }
  bool mapped() const { return mapped_; }
  uint64_t bar1_offset() const { return bar1_offset_; }

 private:
  NvKeplerInstmem& instmem_;
  uint64_t bar1_offset_ = 0;
  bool mapped_ = false;
};

struct NvKeplerDisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  INvKeplerDisplayMemory* memory = nullptr;
  NvKeplerDisplayBios* bios = nullptr;      // the board's DCB, GPIO, CCB, connector table and scripts
  uint16_t chipset = 0;                     // PMC_BOOT_0 bits 28:20
  uint64_t vram_bytes = 0;                  // all of VRAM (the VRAM and framebuffer ctxdmas cover it)
  uint64_t scanout_vram = 0;                // where the scanout area may start (1 MiB aligned) ...
  uint64_t scanout_limit = 0;               // ... and the first byte past where it may end
  const char* name = "NVIDIA Kepler display";
  // Test seams: where EDIDs and the sinks' AUX and DDC buses come from. Null: the board's DDC pins and AUX channels (NvEvoDdcEdidSource,
  // NvEvoCcbLinks).
  nv_evo::INvEvoEdidSource* edid = nullptr;
  nv_evo::INvEvoLinkProvider* links = nullptr;
  bool planes = true;                       // bring the plane channels up (4a)
};

// The step of start() that failed.
enum class NvKeplerDisplayStep : uint8_t { None, Identify, Memory, Instance, Engine, CoreChannel, CoreInit, Capabilities, Interrupt,
                                           BootState, Planes, Scanout, Hotplug };
const char* nvk_display_step_name(NvKeplerDisplayStep step);

// DisplayEvo's status in this unit's terms: Timeout and DeviceLost keep their meaning, NoSpace is OutOfMemory, a table entry that is not
// there NoFirmware, GspOwned and Unsupported Unsupported, every refusal of an argument BadArgument, a sink or link failure BadState.
NvKeplerStatus nvk_display_status(nv_evo::NvEvoStatus status);

class NvKeplerDisplay final : private nv_evo::INvEvoEventSink {
 public:
  explicit NvKeplerDisplay(const NvKeplerDisplayConfig& config) : config_(config) {}
  ~NvKeplerDisplay() { stop(); }
  NvKeplerDisplay(const NvKeplerDisplay&) = delete;
  NvKeplerDisplay& operator=(const NvKeplerDisplay&) = delete;

  // Steps 1 to 5 above. BadArgument for a configuration without its services or with a scanout range smaller than
  // kNvKeplerMinScanoutBytes; Unsupported for a chip whose display is not EVO2 (DisplayEvo.md table 1.1); the engine's and memory's
  // statuses otherwise, with step() naming where. On failure everything already done is undone.
  [[nodiscard]] NvKeplerStatus start();
  void stop();
  bool running() const { return running_; }
  NvKeplerDisplayStep step() const { return step_; }
  nv_evo::NvEvoStatus evo_status() const { return evo_status_; }

  // The display device: always there while running. lit() says whether it shows a picture (a board with no monitor and nothing the VBIOS
  // lit has none until a monitor is plugged in).
  nv_evo::NvEvoDisplayDevice* display() { return device_.has_value() ? &device_.value() : nullptr; }
  // What the system is given: the display device with the planes parked around its commits. Always there while running.
  NvKeplerScreen* screen() { return screen_.has_value() ? &screen_.value() : nullptr; }
  // The plane channels and the vblank and exception delivery (4a); null when they did not start.
  NvKeplerDisplayPlanes* planes() { return planes_.has_value() && planes_->running() ? &planes_.value() : nullptr; }
  NvKeplerStatus planes_status() const { return planes_status_; }
  NvKeplerPlanesStep planes_step() const { return planes_step_; }
  bool lit() const { return lit_; }

  // The device's PDISP handler (14.1, PMC bit 26): the display's status registers read and acknowledged (NvEvoIrq's fast routine), then
  // its deferred work run here when no thread runs it. False when not running.
  bool interrupt();
  // GPIO edges the device acknowledged (NvKeplerGpio, 14.5): the watched connectors they belong to are looked at again, and a display that
  // showed nothing is initialised again when a monitor appeared. Returns the connectors (DCB connector index bits) that changed.
  uint32_t gpio_edges(const NvKeplerGpioIntr& edges);

  // For the owner and the tests.
  const nv_evo::NvEvoChip& evo_chip() const { return chip_; }
  const nv_evo::NvEvoResources& resources() const { return resources_; }
  const nv_evo::NvEvoCaps& caps() const { return caps_; }
  const nv_evo::NvEvoBootState& boot_state() const { return boot_; }
  const NvKeplerObject& instance_block() const { return instance_; }
  const NvKeplerObject& sync_buffer() const { return sync_; }
  const NvKeplerObject& core_push() const { return push_; }
  ArrayView<uint32_t> sync_words() { return sync_words_; }
  ArrayView<uint32_t> push_words() { return push_words_; }
  nv_evo::NvEvoUserArea core_user() const { return user_; }
  uint64_t scanout_vram() const { return scanout_vram_; }
  uint64_t scanout_bytes() const { return scanout_bytes_; }
  uint32_t watched_connectors() const { return watched_; }
  // The object offsets of the three ctxdmas in the instance block.
  uint32_t sync_ctxdma() const { return sync_ctxdma_; }
  uint32_t vram_ctxdma() const { return vram_ctxdma_; }
  uint32_t framebuffer_ctxdma() const { return fb_ctxdma_; }
  uint32_t framebuffer_bl_ctxdma() const { return fb_bl_ctxdma_; }   // kind 0xfe, for block-linear plane surfaces
  uint32_t hotplug_refreshes() const { return refreshes_; }
  uint32_t interrupts() const { return interrupts_; }
  uint32_t device_lost_events() const { return lost_events_; }

 private:
  [[nodiscard]] NvKeplerStatus fail(NvKeplerDisplayStep step, NvKeplerStatus status);
  [[nodiscard]] NvKeplerStatus fail_evo(NvKeplerDisplayStep step, nv_evo::NvEvoStatus status);
  [[nodiscard]] NvKeplerStatus memory();
  [[nodiscard]] NvKeplerStatus instance();
  [[nodiscard]] NvKeplerStatus channel();
  [[nodiscard]] NvKeplerStatus scanout();
  [[nodiscard]] NvKeplerStatus hotplug();
  [[nodiscard]] NvKeplerStatus start_planes();
  void teardown();
  void release(NvKeplerObject& object);

  // INvEvoEventSink: after the supervisor's stage work (NvEvoSuperSink runs it first), the rest of what the interrupt saw.
  void on_display_events(const nv_evo::NvEvoEvents& events) override;

  NvKeplerDisplayConfig config_;
  nv_evo::NvEvoChip chip_;
  nv_evo::NvEvoResources resources_;
  nv_evo::NvEvoCaps caps_;
  nv_evo::NvEvoBootState boot_;
  nv_evo::NvEvoChannelId core_;
  nv_evo::NvEvoUserArea user_;
  NvKeplerObject instance_, sync_, push_;
  ArrayView<uint32_t> sync_words_, push_words_;
  uint32_t sync_ctxdma_ = 0, vram_ctxdma_ = 0, fb_ctxdma_ = 0, fb_bl_ctxdma_ = 0;
  Optional<nv_evo::NvEvoInstance> block_;
  uint64_t scanout_vram_ = 0, scanout_bytes_ = 0;
  bool scanout_mapped_ = false;
  Optional<nv_evo::NvEvoEngine> engine_;
  bool engine_up_ = false;
  bool core_started_ = false;
  Optional<nv_evo::NvEvoPushBuffer> push_buffer_;
  Optional<nv_evo::NvEvoOutputs> outputs_;
  Optional<nv_evo::NvEvoSuperStage> stage_;
  Optional<nv_evo::NvEvoSuperSink> super_;
  Optional<nv_evo::NvEvoIrq> irq_;
  bool irq_started_ = false;
  Optional<nv_evo::NvEvoGpio> gpio_;
  Optional<nv_evo::NvEvoHotplug> hotplug_;
  uint32_t watched_ = 0;
  Optional<nv_evo::NvEvoCcbLinks> links_;
  Optional<nv_evo::NvEvoDdcEdidSource> edid_;
  Optional<nv_evo::NvEvoBiosOutputList> output_list_;
  Optional<nv_evo::NvEvoOutputEngine> output_engine_;
  Optional<nv_evo::NvEvoDisplayDevice> device_;
  Optional<NvKeplerDisplayPlanes> planes_;
  NvKeplerDisplayPlanes* planes_live_ = nullptr;   // what the event sink hands events to (atomic: the deferred routine may run on a thread)
  NvKeplerStatus planes_status_ = NvKeplerStatus::Unsupported;
  NvKeplerPlanesStep planes_step_ = NvKeplerPlanesStep::None;
  Optional<NvKeplerScreen> screen_;
  bool lit_ = false;
  bool running_ = false;
  NvKeplerDisplayStep step_ = NvKeplerDisplayStep::None;
  nv_evo::NvEvoStatus evo_status_ = nv_evo::NvEvoStatus::Ok;
  uint32_t refreshes_ = 0, interrupts_ = 0, lost_events_ = 0;
};

}  // namespace hardware::nv_kepler
