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

// One NV30/NV40 board brought up (docs/Hardware/Nvidia/NV30NV40.md section 7, steps 2-16; section 15 "Reset and power gating").
//
// start(): the endian switch, identification, PMC (TurboCache window or ROM shadow), the card's AGP reset on an AGP board, the pre-POST
// check, the VBIOS and the POST when the board needs one, memory size and type, PTIMER, PBUS, instance memory, RAMHT and objects, the GART,
// the per-chip PFB step, PFIFO, PGRAPH, PMPEG, the on-die sensor where the chip has one, then the interrupt handler and PMC_INTR_EN last.
// Any failing step undoes the earlier ones (interrupts off, GART table freed, VGA owner and lock restored, every engine object dropped):
// a refused board is left as it was found, apart from the PMC enables and a POST, which only bring it to its documented power-on state.
//
// suspend() follows the order of section 15: the engines are stopped (PGRAPH idle, PFIFO paused, the PTIMER alarm and PMC interrupts off,
// the handler detached). Nothing in VRAM or instance memory belongs to a client of this device yet (no channel, buffer or display is
// offered upward: status file, items I2, K and L2), so nothing is evicted or saved; resume() re-POSTs with the flag forced (the VBIOS
// rule after a suspend: VRAM timings and PLLs are lost) and runs the whole of start() again, which rebuilds every object the device owns.
//
// Threads: start/stop/suspend/resume run in the driver host's thread, never concurrently with each other. The interrupt handler's thread
// half runs beside them only between install and uninstall.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Boot.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gart.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Graph.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Instmem.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Interrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Mpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Objects.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Therm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Vbios.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_nv30 {

struct Nv30DeviceConfig {
  allocators::IAllocator* allocator = nullptr;
  driver::IRegisterSpace* bar0 = nullptr;
  driver::IRegisterSpace* bar1 = nullptr;      // VRAM; null: COMPUTE_MEM (Rankine POST) cannot run
  driver::IRegisterSpace* bar2 = nullptr;      // Curie instance aperture; null: PEEPHOLE above the PRAMIN window
  driver::ITimeSource* time = nullptr;
  driver::IInterruptLines* lines = nullptr;    // null: the handler polls
  Nv30MessageTarget* message = nullptr;        // the board's MSI capability; null: the handler polls
  const IPciBus* pci = nullptr;                // null: no AGP reset, no NV46 re-arm through configuration space
  PciAddress function{};
  uint16_t pci_device = 0;
  uint16_t subsystem_vendor = 0, subsystem_device = 0;   // the board identity the DCB quirks look at
  uint64_t bar1_bytes = 0;
  bool pcie = false;                           // the board is on PCI Express (selects the NV41/NV44 GART)
  bool host_big_endian = false;
  Nv30VbiosSources vbios;
};

// Which step start() stopped at (for the status text).
enum class Nv30Step : uint8_t {
  None, Services, Endian, Identify, Display, PrePost, Vbios, Post, Memory, Instmem, Objects, Gart, Fifo, Graph, Mpeg, OutOfMemory,
};
const char* nv30_step_name(Nv30Step step);

class Nv30Device {
 public:
  explicit Nv30Device(allocators::IAllocator& allocator) : allocator_(allocator), vbios_(allocator) {}
  Nv30Device(const Nv30Device&) = delete;
  Nv30Device& operator=(const Nv30Device&) = delete;
  ~Nv30Device() { stop(); }

  // Section 7. `force_post` runs the VBIOS scripts even on a POSTed board (resume). The step that failed is in failed_step().
  [[nodiscard]] Nv30Status start(const Nv30DeviceConfig& config, bool force_post = false);
  void stop();
  // Section 15, "Reset and power gating" (see the header comment). Busy when PGRAPH does not go idle or PFIFO does not pause: the
  // device keeps running.
  [[nodiscard]] Nv30Status suspend();
  [[nodiscard]] Nv30Status resume();

  bool running() const { return running_; }
  bool suspended() const { return suspended_; }
  Nv30Step failed_step() const { return failed_; }
  Nv30Status failed_status() const { return failed_status_; }
  const Nv30Chip& chip() const { return chip_; }
  const Nv30Identity& identity() const { return identity_; }
  const Nv30Memory& memory() const { return memory_; }
  // Passes of the interrupt handler's thread half that reached the device's sink.
  uint64_t interrupt_passes() const { return __atomic_load_n(&interrupts_seen_, __ATOMIC_RELAXED); }
  bool posted_by_driver() const { return post_report_.ran_scripts; }
  const Nv30Vbios& vbios() const { return vbios_; }
  // The on-die sensor in thousandths of a degree; empty without a sensor, a calibration or a reading.
  [[nodiscard]] Optional<int32_t> temperature_millicelsius();

  // The parts, for the layers above (valid while running).
  Nv30Fifo* fifo() { return engines_ ? &engines_->fifo : nullptr; }
  Nv30Objects* objects() { return engines_ ? &engines_->objects : nullptr; }
  Nv30Instmem* instmem() { return engines_ ? &engines_->instmem : nullptr; }
  Nv30Gart* gart() { return engines_ ? &engines_->gart : nullptr; }
  Nv30Graph* graph() { return engines_ ? &engines_->graph : nullptr; }
  Nv30SoftwareObjects* software() { return engines_ ? &engines_->software : nullptr; }
  Nv30Interrupts* interrupts() { return engines_ ? &engines_->interrupts : nullptr; }

 private:
  struct Engines {
    explicit Engines(allocators::IAllocator& allocator) : instmem(allocator), gart(allocator) {}
    Nv30Instmem instmem;
    Nv30Objects objects;
    Nv30Gart gart;
    Nv30Fifo fifo;
    Nv30Graph graph;
    Nv30Mpeg mpeg;
    Nv30SoftwareObjects software;
    Nv30Interrupts interrupts;
    bool mpeg_ready = false;
  };

  [[nodiscard]] Nv30Status fail(Nv30Step step, Nv30Status status);
  [[nodiscard]] Nv30Status bring_up(bool force_post);
  void tear_down();
  static void on_interrupt(void* context, const Nv30InterruptReport& report);

  allocators::IAllocator& allocator_;
  Nv30DeviceConfig config_{};
  Nv30Vbios vbios_;
  UniquePointer<Engines> engines_;
  Optional<nv_evo::NvEvoNv04Vga> vga_;
  nv_evo::NvEvoNv04Config display_{};
  Nv30Endian endian_{};
  Nv30Identity identity_{};
  Nv30Chip chip_{};
  Nv30PostCheck check_{};
  Nv30PostReport post_report_{};
  Nv30Memory memory_{};
  nv_vbios::NvVbiosThermalSensor calibration_{};
  bool sensor_ready_ = false;
  bool vga_saved_ = false;
  bool running_ = false;
  bool suspended_ = false;
  Nv30Step failed_ = Nv30Step::None;
  Nv30Status failed_status_ = Nv30Status::Ok;
  uint64_t interrupts_seen_ = 0;   // atomic: the handler's sink counts its passes
};

}  // namespace hardware::nv_nv30
