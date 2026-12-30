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

// J1, the NV50-family display (docs/Hardware/Nvidia/NV50Tesla.md 12: the EVO engine of DisplayEvo.md, core classes 5070 / 8270 / 8370 /
// 8570 / 8870, two heads) brought up on this unit's memory and interrupt paths, with the DisplayEvo unit doing every register and method
// sequence. What section 12 adds is done here: the display DMA objects live in the display's own instance memory (not a channel's), the
// scanout surfaces use storage kind 0 (pitch) or 0x7a (tiled), and the display interrupt is PMC INTR_0 bit 26.
//
//   1. memory (DisplayEvo.md 6.5, 7.5 step 1): the 64 KiB display instance block (64 KiB aligned), the 4 KiB sync buffer and the 4 KiB
//      core push buffer, all objects of this unit's instance heap (VRAM, as EVO's INST word has no target); the RAMHT cleared and the core
//      channel's ctxdmas created and bound (SYNCBUF 0xf0000000 over the sync buffer, VRAM 0xf0000001 over all of VRAM, and the two
//      framebuffer ctxdmas of section 12: 0xfb000000 with pitch kind 0 and 0xfb00007a with the tiled kind 0x7a; on G80 the framebuffer
//      ctxdma carries no kind, 6.5), then the BAR write path flushed, so that the engine sees them before INST points at the block;
//   2. NvEvoEngine::init (DisplayEvo.md 7.2: the capability copies, the VBIOS hand-over, INST = (block >> 8) | 9, the supervisor and
//      VBIOS interrupt enables) and the resource masks;
//   3. the core channel started on its push buffer (6.3), SET_CONTEXT_DMA_NOTIFIER = SYNCBUF and the capabilities read through
//      GET_CAPABILITIES into the core notifier (7.5 steps 4 and 5);
//   4. the supervisor's stage work (NvEvoSuperStage), the display interrupt (NvEvoIrq), what the VBIOS left lit (7.5 step 7), the output
//      engine with the board's links, and the NvEvoDisplayDevice on a scanout area of VRAM mapped through BAR1 with kind 0: the heads the
//      VBIOS lit are taken over without blanking;
//   5. hot plug (DisplayEvo.md 12.13.2): each DCB connector with a hot-plug pin in the connector table is watched (both edges of its GPIO
//      line). The GPIO interrupt itself stays the device's (14.5: PMC bit 21, nv50_gpio_intr acknowledges it), so NvEvoIrq gets no GPIO or
//      AUX block and the device hands the edges it acknowledged to gpio_edges().
//
// The device (Nv50Device) owns the PMC side: it starts the display after every other unit (7.1), only when 0x154c bit 2 says the chip has
// one and the VBIOS describes outputs, calls interrupt() from its deferred pass for INTR_0 bit 26, stops the display first at suspend
// (15.5 steps 1-2: before the instance heap is copied, so that no display object is in it) and starts it again after resume. stop() undoes
// everything in reverse (the display device, the interrupt work, the watches, the core channel, the engine fini, the scanout unmapped, the
// objects given back); the picture the last commit showed stays on screen with the engine's interrupts off (DisplayEvo.md 7.2 fini).
//
// Not synchronized itself: the device calls start(), stop(), interrupt() and gpio_edges() under its lock. The display device returned by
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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50DisplayBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmc.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv50 {

// The scanout area the display asks for: 3840 x 2160 at the EVO pitch (15360 bytes) is 31.6 MiB, so 32 MiB holds every single-monitor 4K
// picture and the side-by-side layouts of the two heads at smaller sizes. A board whose VRAM range or BAR1 cannot give that much gets the
// largest power-of-two part down to kNv50MinScanoutBytes (8 MiB: 1920 x 1080 needs 7.9 MiB).
inline constexpr uint64_t kNv50ScanoutBytes = 32ull << 20;
inline constexpr uint64_t kNv50MinScanoutBytes = 8ull << 20;
// Section 12: the scanout storage kinds.
inline constexpr uint8_t kNv50ScanoutKindPitch = 0x00, kNv50ScanoutKindTiled = 0x7a;
// PMC INTR_0 bit 26 (12, 14.1).
inline constexpr uint32_t kNv50IntrDisplay = 1u << 26;

// The VRAM the display needs, as the device provides it: instance-heap objects with CPU views and a BAR1 view of the scanout area.
class INv50DisplayMemory {
 public:
  // `bytes` of zeroed VRAM aligned to `align`, with a CPU view. Empty when there is no room.
  [[nodiscard]] virtual Optional<Nv50Object> allocate(uint64_t bytes, uint64_t align) = 0;
  virtual void release(const Nv50Object& object) = 0;
  // The CPU view of [vram, vram + bytes) for drawing the picture (BAR1, kind 0). Empty when it cannot be mapped. One mapping at a time.
  [[nodiscard]] virtual Optional<ByteView> map_scanout(uint64_t vram, uint64_t bytes) = 0;
  virtual void unmap_scanout() = 0;
  // The BAR write-path flush after CPU writes the engine is about to read.
  [[nodiscard]] virtual bool flush() = 0;

 protected:
  INv50DisplayMemory() = default;
  ~INv50DisplayMemory() = default;
};

// INv50DisplayMemory over the instance memory: objects from its heap (BAR3 views), the scanout through bar1_map with kind 0 and 64 KiB
// pages (the area is 1 MiB aligned) and the owner's BAR1 window.
class Nv50InstmemDisplayMemory final : public INv50DisplayMemory {
 public:
  Nv50InstmemDisplayMemory(Nv50Instmem& instmem, INv50VramWindows& windows) : instmem_(instmem), windows_(windows) {}
  ~Nv50InstmemDisplayMemory() { unmap_scanout(); }
  Nv50InstmemDisplayMemory(const Nv50InstmemDisplayMemory&) = delete;
  Nv50InstmemDisplayMemory& operator=(const Nv50InstmemDisplayMemory&) = delete;

  [[nodiscard]] Optional<Nv50Object> allocate(uint64_t bytes, uint64_t align) override { return instmem_.allocate(bytes, align); }
  void release(const Nv50Object& object) override { (void)instmem_.release(object); }
  [[nodiscard]] Optional<ByteView> map_scanout(uint64_t vram, uint64_t bytes) override;
  void unmap_scanout() override;
  [[nodiscard]] bool flush() override { return instmem_.flush() == nv_memfifo::NvMemFifoWait::Ok; }
  bool mapped() const { return mapped_; }
  uint64_t bar1_offset() const { return bar1_offset_; }

 private:
  Nv50Instmem& instmem_;
  INv50VramWindows& windows_;
  uint64_t bar1_offset_ = 0;
  bool mapped_ = false;
};

struct Nv50DisplayConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  INv50DisplayMemory* memory = nullptr;
  Nv50DisplayBios* bios = nullptr;          // the board's DCB, GPIO, CCB, connector table and scripts
  uint16_t chipset = 0;                     // PMC_BOOT_0 bits 27:20
  uint64_t vram_bytes = 0;                  // all of VRAM (the VRAM and framebuffer ctxdmas cover it)
  uint64_t scanout_vram = 0;                // where the scanout area may start (rounded up to 1 MiB) ...
  uint64_t scanout_limit = 0;               // ... and the first byte past where it may end
  const char* name = "NVIDIA NV50 display";
  // Test seams: where EDIDs and the sinks' AUX and DDC buses come from. Null: the board's DDC pins and AUX channels.
  nv_evo::INvEvoEdidSource* edid = nullptr;
  nv_evo::INvEvoLinkProvider* links = nullptr;
};

// The step of start() that failed.
enum class Nv50DisplayStep : uint8_t { None, Identify, Memory, Instance, Engine, CoreChannel, CoreInit, Capabilities, BootState, Scanout,
                                       Hotplug };
const char* nv50_display_step_name(Nv50DisplayStep step);

// What start() and its steps return.
enum class Nv50DisplayStatus : uint8_t {
  Ok,
  BadArgument,    // a configuration without its services, a scanout range below kNv50MinScanoutBytes, a table or method refused
  Unsupported,    // a chipset whose display is not EVO1 with ctxdmas (DisplayEvo.md 1.1)
  OutOfMemory,    // an object or the scanout mapping could not be had
  Timeout,        // the VBIOS did not give the display up, a channel did not start, the capabilities never came, a flush never ended
  DeviceLost,     // all-ones
  NotFound,       // a table entry the engine needs is not in the VBIOS
  BadState,       // a sink or link failure, or start() while running
};
const char* nv50_display_status_name(Nv50DisplayStatus status);
Nv50DisplayStatus nv50_display_status(nv_evo::NvEvoStatus status);

class Nv50Display final : private nv_evo::INvEvoEventSink {
 public:
  explicit Nv50Display(const Nv50DisplayConfig& config) : config_(config) {}
  ~Nv50Display() { stop(); }
  Nv50Display(const Nv50Display&) = delete;
  Nv50Display& operator=(const Nv50Display&) = delete;

  // Steps 1 to 5 above. On failure everything already done is undone and step() names where.
  [[nodiscard]] Nv50DisplayStatus start();
  void stop();
  bool running() const { return running_; }
  Nv50DisplayStep step() const { return step_; }
  nv_evo::NvEvoStatus evo_status() const { return evo_status_; }

  // The display device: always there while running. lit() says whether it shows a picture (a board with no monitor and nothing the VBIOS
  // lit has none until a monitor is plugged in).
  nv_evo::NvEvoDisplayDevice* display() { return device_.has_value() ? &device_.value() : nullptr; }
  bool lit() const { return lit_; }

  // The device's handler for INTR_0 bit 26: the display's status registers read and acknowledged (NvEvoIrq's fast routine), then its
  // deferred work run here when no thread runs it. False when not running or when the display had nothing pending.
  bool interrupt();
  // GPIO edges the device acknowledged (14.5): the watched connectors they belong to are looked at again, and a display that showed
  // nothing is initialised again when a monitor appeared. Returns the connectors (DCB connector index bits) that changed.
  uint32_t gpio_edges(const Nv50GpioEvents& edges);

  // For the owner and the tests.
  const nv_evo::NvEvoChip& evo_chip() const { return chip_; }
  const nv_evo::NvEvoResources& resources() const { return resources_; }
  const nv_evo::NvEvoCaps& caps() const { return caps_; }
  const nv_evo::NvEvoBootState& boot_state() const { return boot_; }
  const Nv50Object& instance_block() const { return instance_; }
  const Nv50Object& sync_buffer() const { return sync_; }
  const Nv50Object& core_push() const { return push_; }
  ArrayView<uint32_t> sync_words() { return sync_words_; }
  ArrayView<uint32_t> push_words() { return push_words_; }
  nv_evo::NvEvoUserArea core_user() const { return user_; }
  uint64_t scanout_vram() const { return scanout_vram_; }
  uint64_t scanout_bytes() const { return scanout_bytes_; }
  uint32_t watched_connectors() const { return watched_; }
  // The object offsets of the four ctxdmas in the instance block.
  uint32_t sync_ctxdma() const { return sync_ctxdma_; }
  uint32_t vram_ctxdma() const { return vram_ctxdma_; }
  uint32_t framebuffer_ctxdma() const { return fb_ctxdma_; }
  uint32_t tiled_framebuffer_ctxdma() const { return tiled_ctxdma_; }
  uint32_t hotplug_refreshes() const { return refreshes_; }
  uint32_t interrupts() const { return interrupts_; }
  uint32_t device_lost_events() const { return lost_events_; }

 private:
  [[nodiscard]] Nv50DisplayStatus fail(Nv50DisplayStep step, Nv50DisplayStatus status);
  [[nodiscard]] Nv50DisplayStatus fail_evo(Nv50DisplayStep step, nv_evo::NvEvoStatus status);
  [[nodiscard]] Nv50DisplayStatus memory();
  [[nodiscard]] Nv50DisplayStatus instance();
  [[nodiscard]] Nv50DisplayStatus channel();
  [[nodiscard]] Nv50DisplayStatus scanout();
  [[nodiscard]] Nv50DisplayStatus hotplug();
  void teardown();
  void release(Nv50Object& object);

  // INvEvoEventSink: after the supervisor's stage work (NvEvoSuperSink runs it first), the rest of what the interrupt saw.
  void on_display_events(const nv_evo::NvEvoEvents& events) override;

  Nv50DisplayConfig config_;
  nv_evo::NvEvoChip chip_;
  nv_evo::NvEvoResources resources_;
  nv_evo::NvEvoCaps caps_;
  nv_evo::NvEvoBootState boot_;
  nv_evo::NvEvoChannelId core_;
  nv_evo::NvEvoUserArea user_;
  Nv50Object instance_, sync_, push_;
  ArrayView<uint32_t> sync_words_, push_words_;
  uint32_t sync_ctxdma_ = 0, vram_ctxdma_ = 0, fb_ctxdma_ = 0, tiled_ctxdma_ = 0;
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
  bool lit_ = false;
  bool running_ = false;
  Nv50DisplayStep step_ = Nv50DisplayStep::None;
  nv_evo::NvEvoStatus evo_status_ = nv_evo::NvEvoStatus::Ok;
  uint32_t refreshes_ = 0, interrupts_ = 0, lost_events_ = 0;
};

}  // namespace hardware::nv_nv50
