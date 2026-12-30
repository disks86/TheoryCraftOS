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

// One Fermi GPU brought up in the order of docs/Hardware/Nvidia/NVC0Fermi.md 7.1:
//
//   1. the chip from BOOT0 and the byte order (BOOT1);
//   2. DEVINIT through the VBIOS init scripts when the board was not POSTed, or always after a suspend (NvFermiVbios, nvf_devinit);
//   3. every engine out of reset, both interrupt trees disarmed (14.1);
//   4. PBUS, PRIVRING, PTIMER, the PCIe set-up and the engine fuses;
//   5. the memory size and layout, the LTC layout (9.6, 9.7);
//   6. with the apertures (BAR1 and the instance BAR mapped): the MMU control, the BAR2 and BAR1 spaces, instance memory, the comptag RAM
//      and the flush page (NvFermiMemory);
//   7. the temperature sensor and the clocks the VBIOS set (15.2, 15.6);
//   8. PFIFO (10.2, NvFermiFifo), then PGRAPH (7.6 with NVIDIA's context-switch firmware from config.firmware, the golden context of
//      11.3: NvFermiGraph), the copy engines (8.1 with the images in config.copy) and the video engines (8.5 with NVIDIA's images from
//      config.firmware: NvFermiEngineSet), then the PMU (15.5 with the images in config.pmu: NvFermiPmu), then the display (section 12:
//      the VBIOS's display tables, NvFermiDisplayEngine with the scanout area in BAR1 from config.bar1_scanout), then the PMC trees armed
//      for the units the device services, the interrupt line attached (or polling).
//
// That is the "driving" tier: channels, submissions and fences work, and with PGRAPH up a channel created with `graph` gets its PGRAPH
// context (11.2) and the 2D, M2MF, 3D and compute classes. PGRAPH is not required: without NVIDIA's firmware (the built-in images are the
// status file's G6 gap), or when its bring-up fails, the device drives PFIFO alone and `gr_step()`/`gr_status()` say why. The PMU is not
// required either: without images (there is no PMU firmware to load on Fermi, G6), on GF117 or when its bring-up fails it stays off and
// `pmu_status()` says why. The copy and video engines are not required either: each one without its firmware (the copy engines' image
// is G6; NVIDIA's video images may not be installed) or whose bring-up failed stays down, its class unoffered, and `engine_status()`
// says why. The display is not required either: a board whose display is fused off or has empty masks, without a VBIOS or without the
// BAR1 view for its scanout area, or whose display bring-up failed, runs without it and `display_status()`/`display_step()` say why.
// Without apertures the device stops after step 5 and 7 (the "probe" tier: identified and watched, not driven).
//
// start() fails without leaving anything behind: PFIFO and the memory are stopped, the interrupt line detached, the engine enables of
// 0x000200 restored and both interrupt trees disarmed.
//
// Interrupts (14.1, DriverArchitecture.md 3.11). The fast routine (`on_interrupt`) only reads 0x000100/0x000104, and when a unit is
// pending disarms the two trees and signals the deferred work; it takes no lock. The deferred work runs the PMC routine of 14.1 under the
// device lock and dispatches PFIFO (14.3, with the recovery of 10.11), PBUS, PRIVRING, PTIMER, GPIO/AUX (its edges go on to the display's
// hot plug), PDISP (bit 26, to the display) and LTC; the trees are re-armed at its end (with the MSI re-arm of 4.2). Without a line or a thread, poll() and the waits run both halves themselves.
//
// Lock order: the device lock (`lock_`) is the only lock of the unit; NvFermiMemory and NvFermiFifo are reached only under it. Calls from
// several threads are safe; start(), stop() and resume() must not race with each other (the owning instance serializes them).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplayBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiDisplayEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiEngineSet.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGraph.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiGrTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiLtc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMaster.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmcInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiPmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiTherm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiUnitInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiVbios.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_fermi {

// BAR1 address of the USERD array (128 x 4 KiB, 10.4): the first MiB of BAR1 stays unused, the array takes the second.
inline constexpr uint64_t kNvfUserdBar1 = 0x100000;
// The part of BAR1 the CPU needs mapped: up to the end of the USERD array.
inline constexpr uint64_t kNvfBar1Window = kNvfUserdBar1 + uint64_t{kNvfChannels} * kNvfUserdBytes;

struct NvFermiDeviceConfig {
  bool big_endian_host = false;
  bool pcie = true;            // the function has a PCI Express capability (extended tags, 4.2)
  bool force_post = false;     // run the init scripts even when the board looks POSTed (after a suspend: VideoBios section 7)
  NvFermiVbiosSources vbios;   // where the image may come from besides BAR0 (PRAMIN, PROM)
  // The driving tier. Both apertures, or the device stays at the probe tier.
  NvFermiBarLayout bars;                  // nvf_size_bars
  driver::IRegisterSpace* bar1 = nullptr; // BAR1 from offset 0, at least kNvfBar1Window bytes
  ByteView instance_view;                 // the instance BAR from offset 0 (the CPU's view of instance memory)
  uint64_t instance_bytes = 0;            // 0: NvFermiMemory's default
  // Interrupt delivery: a line to attach to (`interrupts` null: poll), and whether it is MSI (4.2 re-arm).
  driver::IInterruptLines* interrupts = nullptr;
  uint32_t line = 0;
  bool line_level = true;
  bool msi = false;
  // NVIDIA's firmware images (8.2, 8.5); null: PGRAPH is not brought up.
  driver::IFirmwareSource* firmware = nullptr;
  // The PMU firmware (15.5, the owner's images: G6); empty: the PMU is not brought up.
  NvFermiPmuImages pmu;
  // The copy-engine firmware (8.5, the owner's images: G6); empty: CE0 and CE1 are not brought up. (The video engines take NVIDIA's
  // images from `firmware`.)
  NvFermiCopyImages copy;
  // The display (section 12). `bar1_scanout`: the CPU's mapping of BAR1 from kNvfBar1Window (write-combined where the kernel can), where
  // the scanout area is mapped; empty: no display. `display_edid` / `display_links`: test seams for NvFermiDisplayEngineConfig (null:
  // the board's DDC pins and AUX channels).
  bool display = true;
  ByteView bar1_scanout;
  nv_evo::INvEvoEdidSource* display_edid = nullptr;
  nv_evo::INvEvoLinkProvider* display_links = nullptr;
};

// Where start() stopped.
enum class NvFermiStartStep : uint8_t {
  None, Identify, ByteOrder, Post, Pmc, Ptimer, Fuses, Memory, Thermal, Clocks, MemorySpaces, Pfifo, Interrupts, Done,
};
const char* nvf_start_step_name(NvFermiStartStep step);

enum class NvFermiTier : uint8_t { Off, Probe, Driving };

// The engines a channel may use (section 17): PGRAPH with its golden context, each copy engine with its firmware (8.1), each video
// engine with NVIDIA's firmware (8.5, bit 0 MSVLD, 1 MSPDEC, 2 MSPPP).
struct NvFermiEnginesUp {
  bool gr = false;
  uint8_t copy = 0;    // kNvfCopyEngine0 / kNvfCopyEngine1
  uint8_t video = 0;
};

// What the deferred work has handled since start().
struct NvFermiInterruptStats {
  uint32_t fast_claimed = 0;       // fast-routine calls that found a pending unit
  uint32_t fast_ignored = 0;       // calls that found nothing armed pending (a shared line, a spurious one)
  uint32_t runs = 0;               // deferred-work passes
  uint32_t pfifo = 0, pbus = 0, privring = 0, ptimer = 0, gpio = 0, ltc = 0, pgraph = 0, pmu = 0;
  uint32_t copy = 0, video = 0;    // copy- and video-engine passes (14.2)
  uint32_t display = 0;            // PDISP passes (section 12, bit 26)
  uint32_t hotplug_changes = 0;    // GPIO passes whose edges changed a watched connector (DisplayEvo.md 12.13.2)
  uint32_t engine_channel_errors = 0;   // copy-engine errors that queued their channel for 10.11 (8.5)
  uint32_t engines_halted = 0;     // engine falcons whose firmware stopped (taken down)
  uint32_t engine_restarts = 0;    // copy/video firmware restarted as the reinit of 10.11
  NvFermiEngineInterrupt last_engine;
  NvFermiPmuEvents last_pmu;       // the PMU's events after the last PMU pass
  uint32_t gr_channel_errors = 0;  // PGRAPH errors that queued a channel for the recovery of 10.11
  uint32_t gr_recoveries = 0;      // 7.7 resets run as the PFIFO recovery's reinit of PGRAPH
  NvFermiGrReport last_gr;         // the last PGRAPH pass
  uint32_t masked_units = 0;       // PMC bits taken out of 0x000640 (pending without a handler)
  uint32_t recoveries = 0;         // 10.11 passes
  uint32_t channels_killed = 0;
  bool device_lost = false;
  NvFermiFifoReport last_fifo;     // the last PFIFO pass
  NvFermiPbusReport last_pbus;
};

class NvFermiDevice final : private INvFermiEngineRecovery, private INvFermiUnitInterruptHandler {
 public:
  NvFermiDevice(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time)
      : allocator_(allocator), bar0_(bar0), time_(time), vbios_(allocator) {}
  ~NvFermiDevice() { stop(); }
  NvFermiDevice(const NvFermiDevice&) = delete;
  NvFermiDevice& operator=(const NvFermiDevice&) = delete;

  // The sequence of the file comment. NotFermi, NoDevice, Timeout, DeviceError, NoSpace as the steps report them; NoFirmware for a board
  // that needs DEVINIT and has no readable VBIOS image or init table; DeviceError for a boot script that failed. `failed_step()` says
  // where, `status()` in words.
  [[nodiscard]] NvFermiStatus start(const NvFermiDeviceConfig& config);
  // Detaches the line, stops PFIFO (every channel killed, its fences failed) and the memory, disarms both interrupt trees. The engines
  // stay enabled (another driver, or the next start, expects the GPU as the VBIOS left it).
  void stop();

  bool running() const { return tier_ != NvFermiTier::Off; }
  NvFermiTier tier() const { return tier_; }
  NvFermiStartStep failed_step() const { return failed_; }
  const char* status() const { return status_; }
  const NvFermiDevinitReport& devinit_report() const { return devinit_; }
  bool posted_by_driver() const { return devinit_.step == NvFermiDevinitStep::Done; }

  const NvFermiChip& chip() const { return chip_; }
  uint32_t crystal_khz() const { return crystal_khz_; }
  const NvFermiFb& fb() const { return fb_; }
  const NvFermiEngineFuses& fuses() const { return fuses_; }
  const NvFermiClocks& clocks() const { return clocks_; }
  uint8_t copy_engines() const { return copy_engines_; }
  bool sensor() const { return therm_.calibrated; }
  // The temperature in degrees C. Unsupported without the calibrated sensor (15.6), NoDevice for a GPU that fell off the bus.
  [[nodiscard]] NvFermiStatus temperature(uint32_t* celsius);

  // ---- Section 17: what a user-mode driver asks for (thread-safe) ----

  uint16_t pci_device() const { return pci_device_; }      // the PCI function's device ID (config.vbios.ids)
  uint64_t vram_bytes() const { return fb_.vram.size; }    // the VRAM size (9.6)
  uint64_t bar1_bytes() const { return bar1_bytes_; }      // the BAR1 aperture (4.1)
  // The VRAM the device holds (NvFermiMemory::vram_in_use); 0 below the driving tier.
  uint64_t vram_in_use();
  // PTIMER (7.4) in ns. BadArgument when not running, NoDevice for a GPU that fell off the bus, Timeout when the high word never settles.
  [[nodiscard]] NvFermiStatus gpu_time_ns(uint64_t* time_ns);
  // The PGRAPH topology of 7.6 steps 1-3, read once per start (PMU power-gating needs no request on Fermi: 15.5, nvkm_pmu_pgob is a
  // no-op before GK104). BadArgument when not running; NoDevice or DeviceError from nvf_gr_read_topology (not cached, so a later call
  // reads again).
  [[nodiscard]] NvFermiStatus gr_topology(NvFermiGrTopology* out);
  // Which engines can take work now (what CHANNEL_ALLOC may bind, section 17 / 1.4): PGRAPH, the copy engines and the video engines
  // that are up (an engine whose firmware halted or whose restart failed leaves the set).
  NvFermiEnginesUp engines_up();
  // Why a copy or video engine is (not) up: see NvFermiEngineSet::status. NoFirmware below the driving tier.
  NvFermiStatus engine_status(NvFermiFalconId id);
  FixedString<64> engine_missing_firmware(NvFermiFalconId id);
  // Why PGRAPH is (not) up: Done when it is, Firmware with `gr_missing_firmware()` naming the image not found, None without a firmware
  // source or below the driving tier; `gr_status()` the status of the step that failed.
  NvFermiGraphStep gr_step();
  NvFermiStatus gr_status();
  FixedString<64> gr_missing_firmware();
  // The PGRAPH context size of a channel (11.2), 0 when PGRAPH is not up.
  uint32_t gr_context_bytes();
  // ZBC table management (11.8, section 17: FERMI_A ZBC_COLOR / ZBC_DEPTH). Unsupported when PGRAPH is not up; see NvFermiGraph.
  [[nodiscard]] NvFermiStatus zbc_color(uint8_t format, const uint32_t (&ds)[4], const uint32_t (&l2)[4], uint8_t* index);
  [[nodiscard]] NvFermiStatus zbc_depth(uint8_t format, uint32_t ds, uint32_t l2, uint8_t* index);

  // The PMU (15.5): up in the driving tier when config.pmu held images and the bring-up worked. `pmu_status()`: Ok when up, Unsupported
  // on GF117, NoFirmware without images or below the driving tier, otherwise the status of the failed bring-up; DeviceError after the
  // firmware halted.
  bool pmu_up();
  NvFermiStatus pmu_status();
  // The PMU's I2C_ process and MEMX scripts (NvFermiPmu). Unsupported when the PMU is not up.
  [[nodiscard]] NvFermiStatus pmu_i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value);
  [[nodiscard]] NvFermiStatus pmu_i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync);
  [[nodiscard]] NvFermiStatus pmu_run_memx(ArrayView<const NvFermiMemxOp> ops, nv_falcon::NvFalconMemxResult* result);

  // The display (section 12). `display_device()`: the framebuffer and monitors (DriverArchitecture.md 4: what `display()` of the
  // instance offers), null when the display is not up; it stays valid until stop() or suspend. `display_status()`: Ok when up;
  // Unsupported off (config.display false), without the BAR1 view, fused off or with empty masks; NoFirmware without a VBIOS image;
  // otherwise the failed step's status, with `display_step()` naming it. `display_lit()`: a picture is shown.
  nv_evo::NvEvoDisplayDevice* display_device();
  NvFermiStatus display_status();
  NvFermiDisplayStep display_step();
  bool display_lit();
  // For the tests: the display engine (null when not up). Same rule as fifo_under_lock().
  NvFermiDisplayEngine* display_under_lock() { return display_.get(); }

  // ---- The driving tier (thread-safe). BadArgument when the device is not driving. ----

  // A channel (10.3) on the runlist; see NvFermiFifo::create_channel. With `config.graph` it also gets its PGRAPH context (11.2):
  // Unsupported when PGRAPH is not up, and the statuses of NvFermiGraph::attach (the channel is destroyed again). With `config.engines`
  // it gets the copy/video engine contexts of 13.3: Unsupported when one of them is not up, the statuses of NvFermiEngineSet::attach.
  [[nodiscard]] NvFermiStatus create_channel(const NvFermiChannelConfig& config, uint32_t* id);
  [[nodiscard]] NvFermiStatus destroy_channel(uint32_t id);
  // One submission and its fence; see NvFermiFifo::submit.
  [[nodiscard]] NvFermiStatus submit(uint32_t id, const NvFermiSubmission& submission, uint64_t* fence);
  [[nodiscard]] NvFermiStatus wait_on(uint32_t id, uint32_t other, uint64_t fence);
  // Waits up to `timeout_us` for a fence of channel `id`: reads the semaphore slots, runs the interrupt halves while waiting (polling
  // when no line is attached) and never holds the device lock while it sleeps. Failed for a channel that was killed or destroyed.
  [[nodiscard]] driver::FenceStatus wait_fence(uint32_t id, uint64_t fence, uint64_t timeout_us);
  // Maps a buffer into a channel's address space (9.2, 9.3) at a free range; see NvFermiMemory::map.
  [[nodiscard]] NvFermiStatus map_channel(uint32_t id, const NvFermiMapping& mapping, NvFermiMapped* out, uint64_t* va);
  [[nodiscard]] NvFermiStatus unmap_channel(uint32_t id, uint64_t va, uint64_t bytes, const NvFermiMapped& mapped);
  // VRAM for the caller's buffers (9.6); see NvFermiMemory::allocate_vram.
  [[nodiscard]] Optional<nv_memfifo::NvMemFifoVramBlock> allocate_vram(const nv_memfifo::NvMemFifoVramRequest& request);
  [[nodiscard]] bool release_vram(uint64_t address);
  // Maps VRAM into BAR1 (9.5) at `mapping.va`, a BAR1 address the caller manages (the CPU then reaches it through its BAR1 window); see
  // NvFermiMemory::map. BadArgument for a range below kNvfBar1Window (the USERD array), one that overlaps the display's scanout mapping
  // or leaves BAR1, or a mapping that is not VRAM.
  [[nodiscard]] NvFermiStatus map_bar1(const NvFermiMapping& mapping, NvFermiMapped* out);
  [[nodiscard]] NvFermiStatus unmap_bar1(uint64_t va, uint64_t bytes, const NvFermiMapped& mapped);
  // The BAR write flush of 9.5: after the CPU wrote through BAR1 and before the GPU reads what it wrote.
  [[nodiscard]] NvFermiStatus bar_flush();
  // Where the display scans out from (the VRAM it allocated and how much); false when the display is not up.
  [[nodiscard]] bool display_scanout(uint64_t* vram, uint64_t* bytes);

  // ---- Interrupts ----

  // The fast routine of the line (static, for IInterruptLines::attach). Lock-free.
  static bool on_interrupt(void* context);
  // Without a line: the fast routine, then the deferred work in the caller. With one: only the deferred work if it is pending.
  void poll();
  bool line_attached() const { return line_attached_; }
  bool work_threaded() const { return work_.threaded(); }
  uint32_t armed_units() const { return __atomic_load_n(&armed_, __ATOMIC_RELAXED); }
  NvFermiInterruptStats interrupt_stats();

  // For the tests' GPU model, which runs inside a register hook while the device holds its lock: the PFIFO object. Null below the
  // driving tier. Never call it from outside such a hook.
  NvFermiFifo* fifo_under_lock() { return fifo_.get(); }
  NvFermiMemory* memory_under_lock() { return memory_.get(); }
  NvFermiGraph* graph_under_lock() { return graph_.get(); }
  NvFermiEngineSet* engines_under_lock() { return engines_.get(); }

 private:
  [[nodiscard]] NvFermiStatus fail(NvFermiStartStep step, NvFermiStatus status, const char* text);
  [[nodiscard]] NvFermiStatus master_setup();
  [[nodiscard]] NvFermiStatus post(const NvFermiDeviceConfig& config);
  [[nodiscard]] NvFermiStatus start_driving(const NvFermiDeviceConfig& config);
  void stop_driving();
  void start_graph(const NvFermiDeviceConfig& config);   // PGRAPH, not fatal (the file comment)
  void start_pmu(const NvFermiDeviceConfig& config);     // the PMU, not fatal
  void start_engines(const NvFermiDeviceConfig& config); // the copy and video engines, not fatal
  void start_display(const NvFermiDeviceConfig& config); // the display, not fatal
  void stop_display();                                   // under lock_
  void engine_interrupt(NvFermiFalconId id);             // one engine's PMC unit (deferred work)
  [[nodiscard]] bool claim();             // the fast routine's work
  static void on_work(void* context);
  void service();                         // the deferred work (under the lock)
  void pump_interrupts();
  bool driving() const { return tier_ == NvFermiTier::Driving; }   // under lock_ (or in the thread that runs start/stop)
  void set_tier(NvFermiTier tier);

  // INvFermiEngineRecovery: PGRAPH gets the reset of 7.7 (NvFermiGraph::recover); a failed one takes PGRAPH and its classes away. A
  // copy or video engine gets its firmware loaded and started again (NvFermiEngineSet::reinit); a failed restart takes it away.
  bool reinit_engine(NvFermiEngine engine) override;
  // INvFermiUnitInterruptHandler: one PMC unit of the deferred work.
  void on_unit_interrupt(uint32_t bit) override;

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  kernel::Mutex lock_;
  NvFermiVbios vbios_;
  NvFermiDevinitReport devinit_;
  NvFermiChip chip_;
  uint32_t crystal_khz_ = 0;
  NvFermiFb fb_;
  NvFermiLtcLayout ltc_;
  NvFermiEngineFuses fuses_;
  NvFermiClocks clocks_;
  NvFermiThermState therm_;
  uint8_t copy_engines_ = 0;
  uint16_t pci_device_ = 0;
  uint64_t bar1_bytes_ = 0;
  NvFermiGrTopology topology_;            // under lock_; valid when topology_read_
  bool topology_read_ = false;
  NvFermiEnginesUp engines_up_;           // under lock_
  uint32_t saved_enables_ = 0;
  NvFermiTier tier_ = NvFermiTier::Off;
  NvFermiStartStep failed_ = NvFermiStartStep::None;
  const char* status_ = "not started";

  UniquePointer<NvFermiMemory> memory_;
  UniquePointer<NvFermiFifo> fifo_;
  UniquePointer<NvFermiGraph> graph_;
  NvFermiGraphStep gr_step_ = NvFermiGraphStep::None;   // under lock_
  NvFermiStatus gr_status_ = NvFermiStatus::Ok;
  FixedString<64> gr_missing_;
  UniquePointer<NvFermiEngineSet> engines_;              // under lock_; non-null in the driving tier
  UniquePointer<NvFermiPmu> pmu_;                       // under lock_; non-null only while the PMU is up
  NvFermiStatus pmu_status_ = NvFermiStatus::NoFirmware;  // under lock_
  // The display (under lock_; destroyed in reverse order of creation): the VBIOS tables it reads are vbios_, loaded for it.
  UniquePointer<NvFermiDisplayBios> display_bios_;
  UniquePointer<NvFermiMemoryDisplayMemory> display_memory_;
  UniquePointer<NvFermiDisplayEngine> display_;
  NvFermiStatus display_status_ = NvFermiStatus::Unsupported;
  NvFermiDisplayStep display_step_ = NvFermiDisplayStep::None;

  driver::DeferredWork work_;
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  bool msi_ = false;
  uint32_t armed_ = 0;                    // the PMC stall enables (0x000640) the device armed; atomic: the fast routine reads it
  NvFermiInterruptStats stats_;           // under lock_
  uint32_t fast_claimed_ = 0, fast_ignored_ = 0;   // atomics: the fast routine counts here
};

}  // namespace hardware::nv_fermi
