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

struct NvMaxwellInstanceOptions {
  INvMaxwellMessageTarget* messages = nullptr;   // null: the function's own MSI capability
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
  // state do not survive the power loss. A board that comes back unposted without a usable VBIOS image is refused: resume() false.
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override;
  gpu::IShaderBackend* shader_backend() override;

  uint64_t vram_bytes() const override;
  // Degrees Celsius x 1000, -1 without a usable sensor. Services a polled device first.
  int32_t temperature_millicelsius() override;

  // One dispatch pass when no interrupt line is attached; with one, runs the thread half if it is pending and has no thread.
  void service();
  bool interrupt_attached() const { return attached_; }
  bool device_lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  NvMaxwellDeviceCounters counters() const;   // a copy, taken under the lock
  NvMaxwellStage stage() const;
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
  UniquePointer<NvMaxwellDevice> device_;
  NvMaxwellDevice* fast_device_ = nullptr;   // what the fast routine sees: set before attach, cleared after detach
  Optional<nv_isa::Generation> generation_;
  Optional<nv_isa::NvIsaPreVoltaBackend> backend_;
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
