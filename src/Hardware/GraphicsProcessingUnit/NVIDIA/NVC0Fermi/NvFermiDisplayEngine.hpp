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

// The display bring-up of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md section 12 and the last part of 7.1 step 8: "display
// (DisplayEvo.md)"). Section 12 splits the family: GF100 to GF116 have the GT215-style EVO display (EVO1 of DisplayEvo.md 1.1, classes
// 0x857x), GF117 and GF119 the GF119-style one (EVO2, classes 0x907x). Both have ctxdmas in the display's own 64 KiB instance block, so the
// sequence is one, with the DisplayEvo unit doing every register and method sequence of either generation:
//
//   1. identify (section 12, 7.2): the style and NvEvo's description of the chip (nvf_display_identify): a display fuse 0x022500 bit 0
//      that removes the engine is Unsupported, as is an NvEvo description other than table 12's;
//   2. memory (DisplayEvo.md 6.5, 7.5 steps 1 and 3): the 64 KiB instance block (64 KiB aligned), the 4 KiB sync buffer and the 4 KiB core
//      push buffer in instance memory (VRAM: EVO's INST word has no target); the RAMHT cleared and the core channel's three ctxdmas created
//      and bound (SYNCBUF 0xf0000000 over the sync buffer, VRAM 0xf0000001 over all of VRAM, the pitch framebuffer ctxdma 0xfb000000), then
//      the BAR write path flushed (9.5), so that the engine sees them before INST points at the block;
//   3. NvEvoEngine::init (7.2 for EVO1, 7.3 for EVO2: the capability copies, the VBIOS hand-over, INST = (block >> 8) | 9, the interrupt
//      enables), then the head, DAC, SOR and PIOR masks of section 12 (nvf_display_read_resources: on GT215 style 0x610184 is the copy the
//      init made): a display with no head or no output resource is Unsupported ("a die or board without display is recognised by that
//      fuse, or by empty masks");
//   4. the core channel started on its push buffer (6.3), SET_CONTEXT_DMA_NOTIFIER = SYNCBUF, and the capabilities through
//      GET_CAPABILITIES into the core notifier at the start of the sync buffer (7.5 steps 4 and 5);
//   5. the supervisor's stage work (NvEvoSuperStage), the display interrupt (NvEvoIrq: its deferred work runs from interrupt() and from the
//      commits' waits), what the VBIOS left lit (7.5 step 7), the output engine over the board's links and GPIO, and the
//      NvEvoDisplayDevice on a scanout area of VRAM mapped through BAR1 (the scanout memory of the owner): the heads the VBIOS lit are taken
//      over without blanking;
//   6. hot plug (DisplayEvo.md 12.13.2): each DCB connector with a hot-plug pin in the connector table is watched on both edges of its GPIO
//      line. The GPIO interrupt itself stays the device's (14.7: PMC bit 21, nvf_gpio_interrupt acknowledges it), so NvEvoIrq is given no
//      GPIO or AUX block and the device hands the edges it acknowledged to gpio_edges().
//
// What stays the device's: the PMC routing. PDISP (PMC bit 26, section 12 and 14.1) is armed by the device while the display runs; its
// deferred work calls interrupt(). stop() undoes everything in reverse (the display device first, then the output engine, the watches,
// the interrupt work, the core channel stopped, the engine fini, the scanout unmapped, the objects given back). The picture the last commit
// showed stays on screen with the engine's interrupts off, as DisplayEvo.md 7.2 describes for the VBIOS console.
//
// Not synchronized itself: the device calls start(), stop(), interrupt() and gpio_edges() under its lock. The display device returned by
// display() has its own mutex and may be used from another thread (the desktop); a hot-plug refresh takes that mutex (lock order: the
// device lock, then the display device's).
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
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplayBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_fermi {

// The scanout area the display asks for: 3840 x 2160 at the EVO pitch of 15360 bytes (nv_evo_framebuffer_pitch) is 31.6 MiB, so 32 MiB
// holds every single-monitor 4K picture and the side-by-side layouts of smaller monitors. A board whose VRAM or BAR1 cannot give that much
// gets the largest power-of-two area down to kNvfMinScanoutBytes (8 MiB: 1920 x 1080 needs 7.9 MiB).
inline constexpr uint64_t kNvfScanoutBytes = 32ull << 20;
inline constexpr uint64_t kNvfMinScanoutBytes = 8ull << 20;

// A scanout area: VRAM the planes name by address (the framebuffer ctxdma covers all of VRAM, 6.5) and the CPU's view of it.
struct NvFermiScanout {
  uint64_t vram = 0;
  ByteView cpu;
};

// The memory the display needs, as the device provides it.
class INvFermiDisplayMemory {
 public:
  // `bytes` of zeroed instance memory aligned to `align` (a power of two up to 64 KiB) with its CPU view. Empty when there is no room.
  [[nodiscard]] virtual Optional<NvFermiInstanceBlock> allocate(uint64_t bytes, uint64_t align) = 0;
  virtual void release(const NvFermiInstanceBlock& block) = 0;
  // `bytes` of VRAM for the picture (1 MiB aligned, pitch kind 0x00: DisplayEvo.md 9.1, the core surface is pitch linear) with the CPU's
  // view of it through BAR1. Empty when VRAM or BAR1 cannot give that much (the caller asks for less). One area at a time.
  [[nodiscard]] virtual Optional<NvFermiScanout> map_scanout(uint64_t bytes) = 0;
  virtual void unmap_scanout() = 0;
  // The BAR write-path flush (9.5) after CPU writes the engine is about to read.
  [[nodiscard]] virtual NvFermiStatus flush() = 0;

 protected:
  INvFermiDisplayMemory() = default;
  ~INvFermiDisplayMemory() = default;
};

// INvFermiDisplayMemory over NvFermiMemory: objects from instance memory (BAR2 views); the scanout area from the VRAM allocator, mapped
// into BAR1 at `bar1_offset` with 4 KiB pages and kind 0x00 (9.2, 9.5), its CPU view the part of `bar1_view` (the kernel's mapping of
// BAR1 from `bar1_offset`) it covers. Not synchronized: the device calls it under its lock.
class NvFermiMemoryDisplayMemory final : public INvFermiDisplayMemory {
 public:
  NvFermiMemoryDisplayMemory(NvFermiMemory& memory, driver::IRegisterSpace& bar0, driver::ITimeSource& time, uint64_t bar1_offset,
                             ByteView bar1_view)
      : memory_(memory), bar0_(bar0), time_(time), bar1_offset_(bar1_offset), bar1_view_(bar1_view) {}
  ~NvFermiMemoryDisplayMemory() { unmap_scanout(); }
  NvFermiMemoryDisplayMemory(const NvFermiMemoryDisplayMemory&) = delete;
  NvFermiMemoryDisplayMemory& operator=(const NvFermiMemoryDisplayMemory&) = delete;

  [[nodiscard]] Optional<NvFermiInstanceBlock> allocate(uint64_t bytes, uint64_t align) override;
  void release(const NvFermiInstanceBlock& block) override;
  [[nodiscard]] Optional<NvFermiScanout> map_scanout(uint64_t bytes) override;
  void unmap_scanout() override;
  [[nodiscard]] NvFermiStatus flush() override;
  bool mapped() const { return mapped_; }
  uint64_t scanout_vram() const { return scanout_vram_; }
  uint64_t scanout_bytes() const { return scanout_bytes_; }

 private:
  NvFermiMemory& memory_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  uint64_t bar1_offset_;
  ByteView bar1_view_;
  uint64_t scanout_vram_ = 0, scanout_bytes_ = 0;
  NvFermiMapped scanout_mapped_;
  bool allocated_ = false, mapped_ = false;
};

struct NvFermiDisplayEngineConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::ITimeSource* time = nullptr;
  INvFermiDisplayMemory* memory = nullptr;
  NvFermiDisplayBios* bios = nullptr;       // the board's DCB, GPIO, CCB, connector table and scripts
  NvFermiChip chip;                         // nvf_identify
  uint64_t vram_bytes = 0;                  // all of VRAM (the VRAM and framebuffer ctxdmas cover it)
  const char* name = "NVIDIA Fermi display";
  // Test seams: where EDIDs and the sinks' AUX and DDC buses come from. Null: the board's DDC pins and AUX channels (NvEvoDdcEdidSource,
  // NvEvoCcbLinks).
  nv_evo::INvEvoEdidSource* edid = nullptr;
  nv_evo::INvEvoLinkProvider* links = nullptr;
};

// The step of start() that failed.
enum class NvFermiDisplayStep : uint8_t { None, Identify, Memory, Instance, Engine, Resources, CoreChannel, CoreInit, Capabilities,
                                          BootState, Scanout, Hotplug };
const char* nvf_display_step_name(NvFermiDisplayStep step);

// DisplayEvo's status in this unit's terms: Timeout keeps its meaning, DeviceLost is NoDevice, NoSpace NoSpace, a VBIOS table entry that
// is not there NoFirmware, GspOwned and Unsupported Unsupported, every refusal of an argument (and a push buffer the decoder refuses)
// BadArgument, a sink or link failure DeviceError.
NvFermiStatus nvf_display_status(nv_evo::NvEvoStatus status);

class NvFermiDisplayEngine final : private nv_evo::INvEvoEventSink {
 public:
  explicit NvFermiDisplayEngine(const NvFermiDisplayEngineConfig& config) : config_(config) {}
  ~NvFermiDisplayEngine() { stop(); }
  NvFermiDisplayEngine(const NvFermiDisplayEngine&) = delete;
  NvFermiDisplayEngine& operator=(const NvFermiDisplayEngine&) = delete;

  // Steps 1 to 6 above. BadArgument for a configuration without its services; Unsupported for a display the fuse removed, that NvEvo
  // describes otherwise than table 12, or whose masks are empty; NoDevice for a GPU that fell off the bus; the engine's and memory's
  // statuses otherwise, with step() naming where and evo_status() DisplayEvo's own status. BadState-like repeats (start while running)
  // are BadArgument. On failure everything already done is undone.
  [[nodiscard]] NvFermiStatus start();
  void stop();
  bool running() const { return running_; }
  NvFermiDisplayStep step() const { return step_; }
  nv_evo::NvEvoStatus evo_status() const { return evo_status_; }

  // The display device: always there while running. lit() says whether it shows a picture (a board with no monitor and nothing the VBIOS
  // lit has none until a monitor is plugged in).
  nv_evo::NvEvoDisplayDevice* display() { return device_.has_value() ? &device_.value() : nullptr; }
  bool lit() const { return lit_; }

  // The device's PDISP pass (14.1, PMC bit 26): the display's status registers read and acknowledged (NvEvoIrq's fast routine), then its
  // deferred work run here when no thread runs it. False when not running or when the display had nothing pending.
  bool interrupt();
  // GPIO edges the device acknowledged (nvf_gpio_interrupt, 14.7): the watched connectors they belong to are looked at again, and a
  // display that showed nothing is initialised again when a monitor appeared. Returns the connectors (DCB connector index bits) that
  // changed.
  uint32_t gpio_edges(uint32_t rising, uint32_t falling);

  // For the owner and the tests.
  const NvFermiDisplay& identity() const { return identity_; }
  const nv_evo::NvEvoChip& evo_chip() const { return identity_.evo; }
  const nv_evo::NvEvoResources& resources() const { return identity_.resources; }
  const nv_evo::NvEvoCaps& caps() const { return caps_; }
  const nv_evo::NvEvoBootState& boot_state() const { return boot_; }
  const NvFermiInstanceBlock& instance_block() const { return instance_; }
  const NvFermiInstanceBlock& sync_buffer() const { return sync_; }
  const NvFermiInstanceBlock& core_push() const { return push_; }
  ArrayView<uint32_t> sync_words() { return sync_words_; }
  ArrayView<uint32_t> push_words() { return push_words_; }
  nv_evo::NvEvoUserArea core_user() const { return user_; }
  uint64_t scanout_vram() const { return scanout_.vram; }
  uint64_t scanout_bytes() const { return scanout_.cpu.size(); }
  uint32_t watched_connectors() const { return watched_; }
  // The object offsets of the three ctxdmas in the instance block.
  uint32_t sync_ctxdma() const { return sync_ctxdma_; }
  uint32_t vram_ctxdma() const { return vram_ctxdma_; }
  uint32_t framebuffer_ctxdma() const { return fb_ctxdma_; }
  uint32_t hotplug_refreshes() const { return refreshes_; }
  uint32_t interrupts() const { return interrupts_; }
  uint32_t device_lost_events() const { return __atomic_load_n(&lost_events_, __ATOMIC_RELAXED); }
  uint32_t vblank_events() const { return __atomic_load_n(&vblank_events_, __ATOMIC_RELAXED); }

 private:
  [[nodiscard]] NvFermiStatus fail(NvFermiDisplayStep step, NvFermiStatus status);
  [[nodiscard]] NvFermiStatus fail_evo(NvFermiDisplayStep step, nv_evo::NvEvoStatus status);
  [[nodiscard]] NvFermiStatus memory();
  [[nodiscard]] NvFermiStatus instance();
  [[nodiscard]] NvFermiStatus channel();
  [[nodiscard]] NvFermiStatus scanout();
  [[nodiscard]] NvFermiStatus hotplug();
  void teardown();
  void release(NvFermiInstanceBlock& block);

  // INvEvoEventSink: after the supervisor's stage work (NvEvoSuperSink runs it first), the rest of what the interrupt saw. Runs in
  // NvEvoIrq's deferred routine (the device's deferred work, or a commit's wait on the desktop's thread): counts only, with atomics.
  void on_display_events(const nv_evo::NvEvoEvents& events) override;

  NvFermiDisplayEngineConfig config_;
  NvFermiDisplay identity_;
  nv_evo::NvEvoCaps caps_;
  nv_evo::NvEvoBootState boot_;
  nv_evo::NvEvoChannelId core_;
  nv_evo::NvEvoUserArea user_;
  NvFermiInstanceBlock instance_, sync_, push_;
  ArrayView<uint32_t> sync_words_, push_words_;
  uint32_t sync_ctxdma_ = 0, vram_ctxdma_ = 0, fb_ctxdma_ = 0;
  NvFermiScanout scanout_;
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
  NvFermiDisplayStep step_ = NvFermiDisplayStep::None;
  nv_evo::NvEvoStatus evo_status_ = nv_evo::NvEvoStatus::Ok;
  uint32_t refreshes_ = 0, interrupts_ = 0;
  uint32_t lost_events_ = 0, vblank_events_ = 0;   // atomics (on_display_events)
};

}  // namespace hardware::nv_fermi
