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

// One NV50-family GPU brought up and kept running (docs/Hardware/Nvidia/NV50Tesla.md 7.1, 14, 15.5): the start sequence in the order of
// 7.1 over the parts of this unit, the interrupt service of 14.1 (a lock-free fast routine and one deferred pass that calls every unit's
// handler), channel fault recovery (15.5), PGRAPH reset and re-initialisation (15.5, F6 of the status file) and the channel calls the
// layers above use.
//
// Start (7.1): 1 identify (1.2, with the unit fuses of step 4), 2 the VBIOS shadow (Nv50Vbios, C1), 3 devinit (the posted test, the
// boot and output scripts when needed, the GPIO reset: nv50_devinit, C2), 5-6 PMC
// and PBUS, 7 PTIMER, 8 PFB with the flush page, 9-10 instance memory and the BARs, 11 PFIFO, 12 PGRAPH with the context program, then
// the media engines (PMPEG 13.2 and PCRYPT 13.4, which need no microcode; the falcon engines of 8.2 whose images the owner has: MSVLD,
// MSPDEC, MSPPP, SEC, PCE0; the xtensa engines of 8.3 whose images the owner's firmware source has: PVP, PBSP). One whose start
// fails, or that has no images, is held in reset and left out. Then the PMU of the GT215 family and MCP89 (15.3, Nv50Pmu) when the
// owner passes its microcode (Nv50FalconFirmware::pmu_code); without it the PMU is not touched. Last comes the display (J1, Nv50Display) when the owner asks for
// it. A media engine's context is attached to a channel when
// its first object of that engine's class is created (10.8). Step 13 (arming) is
// enable_interrupts(), called by the owner once its interrupt line (if any) is attached. A start that fails at any step undoes the
// earlier ones (instance memory freed, the BARs disabled, INTR_EN_0 = 0) and names the step.
//
// Interrupts (14.1). interrupt() is the fast routine: INTR_EN_0 = 0 (read back), INTR_0 read; with nothing pending on a shared line it
// re-arms and says "not mine"; otherwise it signals the deferred pass. The pass, under the device lock: every handler whose bit is set
// (the PFB fault check first when any VM-client bit is set; PFIFO with 0x2500 saved, written 0 and restored around nvmf_nv04_pfifo_intr;
// PGRAPH; PBUS; PTIMER; GPIO), INTR_0 read again, then INTR_EN_0 = 1 and the MSI re-arm (the BAR0 mirror or the configuration space,
// section 4). A unit whose bit is still pending after kStormPasses passes in a row is masked: PGRAPH is reset and re-initialised, an
// engine with PMC.ENABLE bits is held in reset, anything else (PFIFO, the display, PBUS, ...) makes the device stop arming and poll.
// Without an interrupt line the device polls: a thread every kPollIntervalUs, or poll() when no thread can be started.
//
// Faults. An MMU fault (14.4) and a DMA_PUSHER error (14.2) stop the channel they name (Nv50Fifo::fault_channel): its work is lost and
// it stays faulted until it is closed. PGRAPH traps and DATA_ERRORs are counted against their channel and reported (14.3 step 4).
//
// Locking: one kernel::Mutex for everything below the device (instance memory, PFIFO, PGRAPH); the fast routine takes none and touches
// only INTR_EN_0, INTR_0 and atomics. Lock order: the device mutex, then nothing (the parts take no lock of their own).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFault.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50ClockGt215.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Ctxprog.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Display.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Falcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Fb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Gr.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Media.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pcounter.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Pmu.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Ram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Vbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Xtensa.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_nv50 {

enum class Nv50StartStep : uint8_t {
  None,
  Identify,     // 7.1 step 1 (1.2): not an NV50-family chip, or the device does not answer
  Post,         // steps 2-3: the board needs a POST and its VBIOS could not be read or its scripts failed
  Pmc,          // steps 5-6
  Timer,        // step 7
  Fb,           // step 8 (or the flush page could not be allocated)
  Instmem,      // steps 9-10
  Fifo,         // step 11
  Graph,        // step 12: the context program or PGRAPH init
  Done,
};
const char* nv50_start_step_name(Nv50StartStep step);

struct Nv50DeviceConfig {
  uint16_t pci_device_id = 0;
  uint64_t bar1_bytes = 0;      // the PCI sizes of BAR1 and BAR3 (section 4)
  uint64_t bar3_bytes = 0;
  uint64_t instmem_bytes = 0;   // 0: nv50_instmem_default_bytes(bar3_bytes)
  bool cpu_big_endian = false;
  uint16_t subsystem_vendor = 0, subsystem_device = 0;   // PCI 0x2c (the DCB quirks of the VideoBios unit)
  Nv50VbiosSources vbios;       // copies of the VBIOS other layers have (the PRAMIN copy and the PROM are always tried)
  bool force_post = false;      // run the VBIOS init scripts even on a board that looks posted (resume after a suspend, 15.5)
  Nv50FalconFirmware falcons;   // the falcon engines' images (8.2), and in `falcons.source` the xtensa images of 8.3 (nv84_xucYYY);
                                // an engine without them is held in reset
  // J1, section 12: bring the display up (Nv50Display) after the rest of the GPU when the chip has one (0x154c bit 2) and the VBIOS
  // describes outputs (its DCB). Off: the display is left as the firmware set it up (a GPU used for compute only, or tests of the other
  // parts).
  bool display = false;
  // Where the display's scanout area may end (the first byte past it); 0: the first quarter of VRAM, at most 64 MiB (the part the 3D
  // device leaves to the display), and never into the instance heap.
  uint64_t display_scanout_limit = 0;
  // Test seams of the display (null: the board's DDC pins and AUX channels).
  nv_evo::INvEvoEdidSource* display_edid = nullptr;
  nv_evo::INvEvoLinkProvider* display_links = nullptr;
};

// What the interrupt service has seen since start().
struct Nv50InterruptStats {
  uint64_t fast_calls = 0;        // interrupt() calls
  uint64_t not_mine = 0;          // of those, with nothing pending
  uint64_t passes = 0;            // deferred or polled passes
  uint64_t fifo = 0, graph = 0, bus = 0, timer_alarms = 0, gpio = 0, fb_faults = 0;
  uint64_t unclaimed = 0;         // passes that found an INTR_0 bit no handler of this unit took
  uint32_t last_unclaimed = 0;    // those bits, the last time
  uint64_t channel_faults = 0;    // channels stopped by fault recovery
  uint64_t dma_pusher = 0, cache_errors_dropped = 0, non_stall = 0;
  uint64_t graph_traps = 0, graph_data_errors = 0, graph_resets = 0;
  uint64_t mmio_faults = 0;
  uint64_t display = 0, display_hotplug = 0;                 // INTR_0 bit 26 passes (12), hot-plug edges handed to the display
  uint64_t mpeg = 0, mpeg_binds = 0, mpeg_errors = 0;          // PMPEG interrupts (13.2), first binds answered, error reports
  uint64_t crypt = 0, crypt_queries = 0, crypt_errors = 0;     // PCRYPT interrupts (13.4), QUERY events, error reports
  uint64_t falcon = 0, falcon_method_errors = 0, falcon_queries = 0, falcon_halts = 0;   // falcon engines (13.5)
  uint64_t xtensa = 0, xtensa_watchdogs = 0, xtensa_faults = 0, xtensa_booted = 0;     // PVP and PBSP (13.3, 8.3 step 8)
  uint64_t pmu = 0;                   // PMC bit 18 passes the PMU handled (15.3; what it delivered: pmu_events())
  uint64_t resumes = 0;               // successful resume() calls (15.5)
  uint64_t suspend_kick_timeouts = 0; // suspends whose runlist update or context kick ran out
  uint32_t masked_bits = 0;       // INTR_0 bits masked after a storm
  uint32_t gpio_rising = 0, gpio_falling = 0;   // lines seen to change, ORed
  bool device_lost = false;       // INTR_0 read all-ones
};

// A performance level of the VBIOS performance table (VideoBios.PerfTables.md section 2), as the reclock API takes it.
struct Nv50PerfLevel {
  uint32_t index = 0;            // the entry's position in the table
  uint8_t pstate = 0;
  uint32_t core_khz = 0, shader_khz = 0, memory_khz = 0, vdec_khz = 0;
  uint32_t core_intermediate_khz = 0;   // GT215 family (version 0x40 domain 6); 0 elsewhere
  bool has_voltage = false;
  uint8_t voltage_id = 0;
};
// What set_performance_level() did: the engine clocks (I2 on G80-GT200, I3a on the GT215 family) and the memory clock (I4).
struct Nv50ReclockResult {
  Nv50ClockStatus engine = Nv50ClockStatus::Ok;
  Nv50RamStatus memory = Nv50RamStatus::Ok;
  bool engine_changed = false, memory_changed = false;
  bool refused = false;   // the level is above the boot clocks (a voltage change this unit does not make), or the device is not running
  bool ok() const { return !refused && engine == Nv50ClockStatus::Ok && memory == Nv50RamStatus::Ok; }
};

class Nv50Device {
 public:
  static constexpr uint32_t kStormPasses = 16;
  static constexpr uint64_t kPollIntervalUs = 1000;

  Nv50Device(allocators::IAllocator& allocator, driver::IRegisterSpace& bar0, driver::ITimeSource& time, INv50VramWindows& windows);
  ~Nv50Device() { stop(); }
  Nv50Device(const Nv50Device&) = delete;
  Nv50Device& operator=(const Nv50Device&) = delete;

  // 7.1 steps 1-12. False: failed_step() says where; everything done before it is undone.
  [[nodiscard]] bool start(const Nv50DeviceConfig& config);
  // Step 13: unit interrupts are on since their init; INTR_EN_0 = 1 now. `messages`: the MSI target when an MSI line is attached (the
  // device then re-arms it after every pass); null: no interrupt line, the device polls. With a scheduler, a deferred-work thread that
  // cannot be started falls back to the poll thread; false when that cannot be started either (the device is then not armed and its
  // status says so) or when the device is not running or already armed. Without a scheduler the owner calls poll().
  [[nodiscard]] bool enable_interrupts(INv50MessageTarget* messages);
  // Disarms (INTR_EN_0 = 0), ends the deferred work and the poll thread, closes every channel, stops PFIFO and instance memory.
  void stop();
  bool running() const { return running_; }
  // 15.5 suspend: disarmed, the deferred work and the poll thread ended, every running channel stopped and off the runlist with its
  // engine contexts saved into their images, the media engines stopped and held in reset, PTHERM off, the whole instance heap copied
  // into system memory and the BARs disabled. Channels, objects, mappings and compression tags stay open; every channel call returns
  // NotReady until resume(). The display (J1) is stopped first (steps 1-2; resume() starts it again); the owner's own VRAM buffers are
  // the owner's to save first. The PCI side (configuration save, D3hot) is the instance's. False when not running, or when the copy could not be made: the device is then stopped (as by
  // stop(), every channel lost) and status() says why.
  [[nodiscard]] bool suspend();
  // 15.5 resume, after the PCI side is back in D0: the same chip identified again, devinit (`config.force_post` as the VideoBios resume
  // rule says), PMC, PTIMER, PTHERM, PFB, the instance heap written back with the BARs, PFIFO with every channel that was running bound
  // and on the runlist again, PGRAPH with the context program, the media engines loaded again. Then the owner calls enable_interrupts()
  // as after start(). False: failed_step() says where; the device is then stopped (every channel lost).
  [[nodiscard]] bool resume(const Nv50DeviceConfig& config);
  bool suspended() const { return suspended_; }
  Nv50StartStep failed_step() const { return failed_step_; }
  const char* status() const { return __atomic_load_n(&status_, __ATOMIC_ACQUIRE); }

  // The fast routine (InterruptLines.hpp): lock-free.
  bool interrupt();
  static bool interrupt_entry(void* self) { return static_cast<Nv50Device*>(self)->interrupt(); }
  // Without a thread: runs a signalled deferred pass, or a polled pass when the device polls. True if a pass ran.
  bool poll();
  bool polling() const { return polling_; }
  bool threaded() const { return deferred_.threaded() || poll_thread_ != nullptr; }

  // ---- Channels for the layers above (10.3, 10.8, 9.2) ----
  // A channel with its PGRAPH context (the initial values of the context program written into it, F3).
  [[nodiscard]] Nv50FifoStatus open_channel(uint32_t* id);
  [[nodiscard]] Nv50FifoStatus start_channel(uint32_t id, uint64_t ib_va, uint32_t ib_entries);
  [[nodiscard]] Nv50FifoStatus close_channel(uint32_t id);
  [[nodiscard]] Nv50FifoStatus kick(uint32_t id, uint32_t ib_put);
  [[nodiscard]] Nv50FifoStatus create_object(uint32_t id, uint32_t handle, uint16_t cls);
  // A DMA object (10.6) under `handle` in the channel's RAMHT.
  [[nodiscard]] Nv50FifoStatus create_dma_object(uint32_t id, uint32_t handle, const nv_memfifo::NvMemFifoDmaObject& object);
  // The GPU's IB_GET of the channel (USERD 0x88, 10.4): the next IB entry it will fetch.
  [[nodiscard]] Nv50FifoStatus ib_get(uint32_t id, uint32_t* out);
  // A mapping in the channel's VM. A PGRAPH that never goes idle for the TLB flush (9.3) is taken as hung: it is reset and initialised
  // again (recover_graph) and the flush repeated.
  [[nodiscard]] Nv50FifoStatus map(uint32_t id, const nv_memfifo::NvMemFifoMapRequest& request);
  [[nodiscard]] Nv50FifoStatus unmap(uint32_t id, uint64_t va, uint64_t bytes);
  // ---- Compression tags (9.2, D3b) ----
  // The pool of 0x100320 (+1) tag cells (none on the IGPs). A compressed VRAM buffer needs tags_for(bytes, mode) consecutive cells: one
  // per 64 KiB in SINGLE mode (1), two in DOUBLE mode (2). The owner allocates them with the buffer and passes the first in every
  // mapping of it (NvMemFifoMapRequest: tags, comptag_first, nv50_comp); map() refuses a tagged request whose cells do not lie in one
  // allocation of this pool, or that is not VRAM; compression without tags is refused too (MemoryAndFifo, 9.5: VRAM, 64 KiB pages).
  // Empty when the pool is exhausted (an ordinary outcome), the chip has none, or the request is malformed.
  [[nodiscard]] Optional<uint32_t> allocate_comptags(uint64_t bytes, uint8_t comp_mode);
  [[nodiscard]] bool release_comptags(uint32_t first);
  uint32_t comptag_cells() const { return comptags_.tags(); }
  bool channel_faulted(uint32_t id);
  // Whether the channel's PGRAPH context was lost to a PGRAPH reset since it was opened (it starts again from the initial values).
  bool graph_context_lost(uint32_t id);
  // Channel errors reported by PGRAPH (traps, DATA_ERROR, the reported INTR bits of 14.3 step 4) since it was opened.
  uint32_t graph_errors(uint32_t id);
  // Errors PCRYPT reported against the channel (13.4: INVALID_STATE, ILLEGAL_MTHD, ILLEGAL_CLASS, FAULT) since it was opened. PMPEG's
  // reports carry no channel (13.2) and are only counted in stats().
  uint32_t media_errors(uint32_t id);

  // ---- Recovery (15.5) ----
  // PGRAPH reset through PMC.ENABLE, the whole of 7.4 again (the context program uploaded), and every channel's PGRAPH context set back
  // to the initial values (its saved state is lost). For a hang the owner's watchdog detects, and called by the device itself.
  [[nodiscard]] Nv50GrStatus recover_graph();

  // ---- What the device is ----
  const Nv50Chip& chip() const { return chip_; }
  const nv_memfifo::NvMemFifoChip& memfifo() const { return memfifo_; }
  const Nv50Identity& identity() const { return identity_; }
  const Nv50FbState& fb() const { return fb_; }
  Nv50EngineSet active_engines() const { return active_; }
  // The VBIOS read at start (C1; not loaded when no source gave one) and what devinit did (C2). Valid while running.
  const Nv50Vbios& vbios() const { return vbios_; }
  Nv50VbiosStatus vbios_status() const { return vbios_status_; }
  const Nv50DevinitReport& devinit() const { return devinit_; }
  // I5: PTHERM. Why the sensor is not usable (Ok when it is) and the temperature, the fan duty and the tachometer, under the device lock.
  Nv50ThermStatus thermal_status() const { return therm_status_; }
  [[nodiscard]] Nv50ThermStatus temperature(int32_t* celsius);
  [[nodiscard]] Nv50ThermStatus set_fan_percent(uint32_t percent);
  [[nodiscard]] Nv50ThermStatus fan_percent(uint32_t* percent);
  [[nodiscard]] Nv50ThermStatus fan_pulses(uint32_t* pulses);
  // The thermal state (alarms crossed, interrupt counts), a copy taken under the device lock.
  Nv50ThermState thermal_state();
  // K1: PCOUNTER (NV50Tesla.Pcounter.md), under the device lock. NotConfigured while the device is not running (or suspended: the
  // counters are stopped by suspend() and stop(), and every domain is back in single mode after resume()). Record mode writes into a
  // buffer of one of the owner's channels through a DMA object of it (`dma_handle`, created with create_dma_object): closing or
  // faulting that channel stops every domain recording into it first. See Nv50Pcounter for the calls.
  Nv50PcounterStatus pcounter_status() const { return pcounter_status_; }
  [[nodiscard]] Nv50PcounterStatus pcounter_start(uint32_t domain, const Nv50PcounterConfig& config);
  [[nodiscard]] Nv50PcounterStatus pcounter_start_record(uint32_t domain, const Nv50PcounterConfig& config, uint32_t channel,
                                                         uint32_t dma_handle, uint64_t va, uint64_t bytes);
  [[nodiscard]] Nv50PcounterStatus pcounter_restart_record(uint32_t domain);
  [[nodiscard]] Nv50PcounterStatus pcounter_record_progress(uint32_t domain, Nv50PcounterRecordProgress* out);
  [[nodiscard]] Nv50PcounterStatus pcounter_stop(uint32_t domain);
  [[nodiscard]] Nv50PcounterStatus pcounter_read(uint32_t domain, Nv50PcounterSample* out);
  [[nodiscard]] Nv50PcounterStatus pcounter_swap(uint32_t domain);
  [[nodiscard]] Nv50PcounterStatus pcounter_collect(uint32_t domain, Nv50PcounterSample* out, bool* got);
  [[nodiscard]] Nv50PcounterStatus pcounter_hold(bool record_reset, bool periodic_reset);
  [[nodiscard]] Nv50PcounterStatus pcounter_user_trigger(uint32_t domain, uint32_t bits);
  [[nodiscard]] Nv50PcounterStatus pcounter_signal(uint32_t domain, uint8_t number, bool* level);
  bool pcounter_recording();
  // I1: the current clocks (15.1/15.3) from the clock tree.
  [[nodiscard]] bool clocks(Nv50Clocks* out);
  uint32_t context_image_bytes() const { return ctxprog_.image_words * 4; }
  // A copy of the counters (taken under the device lock).
  Nv50InterruptStats stats();
  // The last PGRAPH interrupt and MMU fault the service read (under the device lock).
  Nv50GrInterrupt last_graph_interrupt();
  nv_memfifo::NvMemFifoNv50Trap last_vm_trap();
  // The state of a falcon engine (8.2: absent, no firmware, failed, running, halted), under the device lock.
  Nv50FalconState falcon_state(Nv50Engine engine);
  // The state of an xtensa engine (8.3: absent, no firmware, failed, loaded, running, hung), under the device lock.
  Nv50XtensaState xtensa_state(Nv50Engine engine);
  Nv50XtensaInterrupt last_xtensa_interrupt();
  // The last PMPEG, PCRYPT and falcon interrupts the service read (under the device lock).
  Nv50FalconInterrupt last_falcon_interrupt();
  // The PMU (15.3, GT215 family and MCP89): its state (absent, no firmware, failed, running, stopped), what its interrupt
  // delivered, and its I2C_ process (one byte read or written on a port the PMU drives). Under the device lock; BadArgument when the PMU
  // is not running.
  Nv50PmuState pmu_state();
  Nv50PmuEvents pmu_events();
  // Why the last boot of the PMU failed (Ok after one that worked; NoFirmware without the microcode).
  nv_falcon::NvFalconStatus pmu_status();
  [[nodiscard]] nv_falcon::NvFalconStatus pmu_i2c_read8(uint8_t port, uint16_t address, uint8_t reg, uint8_t* value);
  [[nodiscard]] nv_falcon::NvFalconStatus pmu_i2c_write8(uint8_t port, uint16_t address, uint8_t reg, uint8_t value, bool sync);
  Nv50MpegInterrupt last_mpeg_interrupt();
  Nv50CryptInterrupt last_crypt_interrupt();
  // Performance levels (15.1, 15.3, 15.6): the VBIOS performance table's entries, and a reclock to one of them. The engine clocks go
  // through I2 (the HWSQ script of 15.1, NVPLL / SPLL limits from the VBIOS) on G80-GT200 or I3a (15.3, the PLL table's 0x4200 / 0x4220
  // entries) on the GT215 family and MCP89; with `memory`, the memory clock through I4 (15.6, G80-GT200 GDDR3 only: on the GT215 family
  // the MEMX script of 15.6 is not built, I4b, and the memory result is Unsupported). This unit does not change the core voltage (the document
  // describes no voltage control for the family), so a level with any clock above the one the board booted with is refused: the boot
  // voltage carries the boot clocks and every slower level. Taken under the lock; channels may be open (PFIFO is frozen around the change).
  [[nodiscard]] uint32_t performance_level_count();
  [[nodiscard]] bool performance_level(uint32_t index, Nv50PerfLevel* out);
  [[nodiscard]] Nv50ReclockResult set_performance_level(uint32_t index, bool memory = true);
  // The clocks read at the first start (I1), the ceiling of set_performance_level().
  const Nv50Clocks& boot_clocks() const { return boot_clocks_; }

  // J1, section 12: the display device (connectors, modes, the scanout), null when the display is not running; display_status() says
  // why (Unsupported: switched off, no display engine or no DCB outputs; NotFound: no VBIOS; otherwise the step's status, with
  // display_step() naming the step). The pointer stays the same across suspend and resume while the device runs. Taken under the lock.
  nv_evo::NvEvoDisplayDevice* display_device();
  Nv50Display* display();
  Nv50DisplayStatus display_status() const { return display_status_; }
  Nv50DisplayStep display_step() const { return display_step_; }
  // For tests and the owner's diagnostics; valid while running. The caller holds no reference past stop().
  Nv50Fifo* fifo() { return fifo_.get(); }
  Nv50Instmem* instmem() { return instmem_.get(); }

 private:
  [[nodiscard]] bool fail(Nv50StartStep step, const char* text);
  [[nodiscard]] bool bring_up(const Nv50DeviceConfig& config);
  [[nodiscard]] bool pmc_timer_therm(const Nv50DeviceConfig& config);
  void undo();
  void service_locked(bool rearm);
  void fb_fault_locked();
  void fifo_locked();
  void graph_locked();
  void media_start(const Nv50DeviceConfig& config);
  void falcon_locked(Nv50Engine engine);
  void xtensa_locked(Nv50Engine engine);
  void pmu_locked();
  uint32_t handled_bits() const;
  void media_stop();
  // J1: the display after everything else (a failure other than a lost device leaves the GPU running without it), and its stop.
  void display_on(const Nv50DeviceConfig& config);
  void display_off(bool keep);
  void display_locked();
  [[nodiscard]] bool perf_header_locked(nv_vbios::NvVbiosPerfHeader* out) const;
  [[nodiscard]] bool perf_level_locked(uint32_t index, Nv50PerfLevel* out) const;
  [[nodiscard]] bool ram_bios_locked(Nv50RamBios* out) const;
  void mpeg_locked();
  void crypt_locked();
  void drop_engines_locked(Nv50EngineSet engines);
  [[nodiscard]] Nv50FifoStatus attach_media_context(uint32_t id, const Nv50ClassInfo& info, bool* attached);
  void release_pcounter_locked(uint32_t id);
  void storm_check_locked(uint32_t still_pending);
  void mask_bit_locked(uint32_t bit);
  void rearm_locked();
  [[nodiscard]] Nv50GrStatus recover_graph_locked();
  [[nodiscard]] bool write_initial_context(const Nv50Object& image);
  void set_status(const char* text) { __atomic_store_n(&status_, text, __ATOMIC_RELEASE); }
  static void deferred_entry(void* self);
  static void poll_main(void* self);

  allocators::IAllocator& allocator_;
  driver::IRegisterSpace& bar0_;
  driver::ITimeSource& time_;
  INv50VramWindows& windows_;
  kernel::Mutex mutex_;

  Nv50Chip chip_;
  Nv50Identity identity_;
  Nv50Vbios vbios_;
  Nv50VbiosStatus vbios_status_ = Nv50VbiosStatus::NoImage;
  Nv50DevinitReport devinit_;
  Nv50Therm therm_;
  Nv50Pcounter pcounter_;
  Nv50PcounterStatus pcounter_status_ = Nv50PcounterStatus::NotConfigured;
  Nv50ThermStatus therm_status_ = Nv50ThermStatus::NoSensor;
  bool therm_started_ = false;
  nv_memfifo::NvMemFifoChip memfifo_;
  struct TagRange {
    uint32_t first = 0, count = 0;
  };
  nv_memfifo::NvMemFifoTagAllocator comptags_;
  List<TagRange> tag_ranges_;
  Nv50EngineSet active_ = 0;     // the engines this unit drives and has started
  bool gddr5_ = false;
  driver::DmaBuffer flush_page_;
  Nv50FbState fb_;
  UniquePointer<Nv50Instmem> instmem_;
  UniquePointer<Nv50Fifo> fifo_;
  UniquePointer<Nv50Falcons> falcons_;
  UniquePointer<Nv50Xtensas> xtensas_;
  UniquePointer<Nv50Pmu> pmu_;
  UniquePointer<Nv50DisplayBios> display_bios_;
  UniquePointer<Nv50InstmemDisplayMemory> display_memory_;
  UniquePointer<Nv50Display> display_;
  Nv50DisplayStatus display_status_ = Nv50DisplayStatus::Unsupported;
  Nv50DisplayStep display_step_ = Nv50DisplayStep::None;
  Nv50Clocks boot_clocks_;
  bool boot_clocks_read_ = false;
  Nv50Ctxprog ctxprog_;
  List<uint32_t> initial_image_;

  // Interrupt state.
  INv50MessageTarget* messages_ = nullptr;
  bool armed_ = false;
  bool polling_ = false;
  driver::DeferredWork deferred_;
  kernel::Thread* poll_thread_ = nullptr;
  bool poll_stop_ = false;       // atomics: read by the poll thread
  uint64_t fast_calls_ = 0;      // atomics: counted by the fast routine
  uint64_t not_mine_ = 0;
  bool touched_ = false;         // PMC was written: stop() and undo() disarm
  uint8_t storm_[32] = {};
  Nv50InterruptStats stats_;
  Nv50GrInterrupt graph_report_;
  nv_memfifo::NvMemFifoPfifoReport fifo_report_;
  nv_memfifo::NvMemFifoNv50Trap vm_trap_;
  uint32_t graph_errors_[kNv50Channels] = {};
  uint32_t media_errors_[kNv50Channels] = {};
  Nv50MpegInterrupt mpeg_report_;
  Nv50CryptInterrupt crypt_report_;
  Nv50FalconInterrupt falcon_report_;
  Nv50XtensaInterrupt xtensa_report_;
  uint64_t context_lost_[2] = {};

  bool running_ = false;
  bool suspended_ = false;
  Nv50StartStep failed_step_ = Nv50StartStep::None;
  const char* status_ = "not started";
};

}  // namespace hardware::nv_nv50
