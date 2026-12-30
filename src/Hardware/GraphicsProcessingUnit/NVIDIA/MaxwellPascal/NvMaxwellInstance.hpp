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

// One Maxwell / Pascal PCI function as a driver instance (docs/Hardware/DriverArchitecture.md 3.14, MaxwellPascal.md sections 4, 7, 14.1
// and 15): the BAR walk of section 4, memory decoding and bus mastering, BAR0 through driver_register_space(), NvMaxwellDevice brought up
// on it, then the interrupt: MSI when the platform hands out a message line and the message can be programmed, polling otherwise. It
// offers a probe (name, VRAM size, temperature) and the SM 5.x / 6.x shader compiler of the ShaderIsa unit.
//
// Concurrency. One kernel::Mutex guards the device: start(), stop(), suspend(), resume(), the probe's calls and the interrupt's thread half
// take it. The fast routine takes no lock: NvMaxwellDevice::claim_interrupt() reads the two PMC leaves against the allowed masks and holds
// delivery off when something of this device is pending, then the thread half runs the dispatch (NvMaxwellDevice::service) under the lock,
// which re-arms and re-arms the MSI. The line is detached and the thread stopped before the device stops, so no routine runs on a device
// that is going away.
//
// Without an interrupt line (no message line, a platform that delivers none, a message that cannot be programmed) service() runs the
// dispatch; the probe's temperature read calls it, so a polled device is serviced whenever the pool reads its sensor.
#pragma once
#include <stdint.h>
#if defined(__x86_64__)
#include "Hardware/Bus/Pci/PciMsi.hpp"
#endif
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellPci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_maxwell {

// Where the function's interrupt message goes: the PCI MSI capability in the kernel, a test double in host tests.
class INvMaxwellMessageTarget {
 public:
  // Programs the message for `vector` and switches MSI on. False: it stays off (the instance then polls).
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  virtual void clear_message() = 0;

 protected:
  constexpr INvMaxwellMessageTarget() = default;
  ~INvMaxwellMessageTarget() = default;
};

// The function's MSI capability through PciMsi, one vector aimed at the boot core. Only the x86-64 image has PciMsi and message lines
// (DriverArchitecture.md 3.11); elsewhere program_message() answers false and the instance polls.
class NvMaxwellPciMsi final : public INvMaxwellMessageTarget {
 public:
  NvMaxwellPciMsi(const IPciBus& bus, PciAddress function);
  ~NvMaxwellPciMsi() { clear_message(); }
  NvMaxwellPciMsi(const NvMaxwellPciMsi&) = delete;
  NvMaxwellPciMsi& operator=(const NvMaxwellPciMsi&) = delete;
  [[nodiscard]] bool program_message(uint32_t vector) override;
  void clear_message() override;

 private:
#if defined(__x86_64__)
  PciMsi msi_;
  PciAddress function_;
#endif
};

// BAR1 ranges mapped for the CPU through the register mapper (DriverServices::registers), each mapped once and kept for the kernel's
// life, as the mapper does (a resume asks for the same windows again and gets the cached views). Without a mapper nothing is mapped.
class NvMaxwellBar1Mapper final : public INvMaxwellAperture {
 public:
  static constexpr uint32_t kMaxMappings = 4;
  NvMaxwellBar1Mapper() = default;
  void set(IRegisterMapper* mapper, uint64_t base, uint64_t bytes) {
    mapper_ = mapper;
    base_ = base;
    bytes_ = bytes;
  }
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

struct NvMaxwellInstanceOptions {
  INvMaxwellMessageTarget* messages = nullptr;   // null: the function's own MSI capability
  INvMaxwellAperture* bar1 = nullptr;            // null: BAR1 through the register mapper (no mapper: no display)
  bool display = true;                           // 12: the display brought up and offered through display()
};

class NvMaxwellInstance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit NvMaxwellInstance(const driver::DriverBindContext& context, const NvMaxwellInstanceOptions& options = NvMaxwellInstanceOptions());
  ~NvMaxwellInstance() { stop(); }
  NvMaxwellInstance(const NvMaxwellInstance&) = delete;
  NvMaxwellInstance& operator=(const NvMaxwellInstance&) = delete;

  // IDriverInstance and IGpuProbe share name(), status() and start().
  const char* name() const override { return name_; }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  // 15: everything is stopped (the interrupt first); resume() starts again with the devinit forced, since 0x02240c bit 1 and the devinit
  // state do not survive the power loss. The golden context image and the ZBC entries are kept in system memory over the suspend; the
  // resumed start reloads the ZBC tables and uses the kept image. A board that comes back unposted without a usable VBIOS image is refused: resume() false.
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override;
  // 12: the display device while the device runs and its display came up (null otherwise: switched off, no VBIOS display tables, no
  // BAR1 view, a failed display start; the device's display_missing() says which).
  IGraphicsProcessingUnit* display() override;
  gpu::IShaderBackend* shader_backend() override;
  // Q6: the 3D device over the command submission, made at the first call while the device runs with PGRAPH and its channels attached;
  // dropped when the device stops or suspends (every resource made through it must have been destroyed by then). Null otherwise, and
  // always on AArch64 (the interface needs floating-point registers the kernel is built without; status file, integration requests).
  graphics::IGraphicsDevice* graphics_device() override;

  uint64_t vram_bytes() const override;
  // Degrees Celsius x 1000, -1 without a usable sensor. Services a polled device first.
  int32_t temperature_millicelsius() override;

  // One dispatch pass when no interrupt line is attached; with one, runs the thread half if it is pending and has no thread.
  void service();
  bool interrupt_attached() const { return attached_; }
  bool device_lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  NvMaxwellDeviceCounters counters() const;   // a copy, taken under the lock
  NvMaxwellStage stage() const;
  // Golden generations done over the instance's life (a resume that kept the image adds none); for the tests.
  uint32_t golden_runs() const;
  bool pgraph_running() const;
  const NvMaxwellPciBars& bars() const { return bars_; }

 private:
  [[nodiscard]] bool start_with(bool resumed);
  [[nodiscard]] bool bring_up_locked(bool resumed);
  void attach_interrupts();
  void tear_down();
  void release_locked();
  void set_status(const char* text);
  void poll_locked();
  static bool on_interrupt(void* context);
  static void on_work(void* context);

  driver::DriverBindContext context_;
  NvMaxwellInstanceOptions options_;
  mutable kernel::Mutex mutex_;
  NvMaxwellPciBars bars_;
  uint16_t command_ = 0;
  bool command_saved_ = false;
  driver::MmioRegisterSpace bar0_storage_;
  driver::IRegisterSpace* bar0_ = nullptr;
  NvMaxwellBar1Mapper bar1_mapper_;
  // The command submission (17): its channels live in system memory it owns and survive a suspend (15); dropped with kept_. Declared
  // before the device, which detaches it when it stops.
  Optional<NvMaxwellSubmission> submission_;
  UniquePointer<NvMaxwellDevice> device_;
  // The golden image and the ZBC tables (15): kept over suspend / resume, dropped by stop() and by a failed first start.
  Optional<NvMaxwellPgraphKept> kept_;
  NvMaxwellDevice* fast_device_ = nullptr;   // what the fast routine sees: set before attach, cleared after detach
  Optional<nv_isa::Generation> generation_;
  Optional<nv_isa::NvIsaPreVoltaBackend> backend_;
#if defined(NV_MAXWELL_GRAPHICS_DEVICE)
  Optional<NvMaxwellGraphicsDevice> graphics_;   // over submission_, released before the device stops
#endif
  Optional<NvMaxwellPciMsi> msi_;
  INvMaxwellMessageTarget* messages_ = nullptr;   // programmed: cleared on stop
  driver::DeferredWork work_;
  uint32_t line_ = 0;
  bool attached_ = false;
  bool lost_ = false;
  char name_[96] = "NVIDIA Maxwell/Pascal GPU";
  char status_[96] = "not started";
};

}  // namespace hardware::nv_maxwell
