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

// One Kepler PCI function as a driver instance (docs/Hardware/DriverArchitecture.md 3.14, NVE0Kepler.md sections 4, 7 and 14.1): the
// BAR walk of section 4, memory decoding and bus mastering, BAR0 through driver_register_space(), the PRAMIN window and the BAR1 and BAR2
// apertures mapped when the instance memory first asks for them, NvKeplerDevice brought up on them, then the interrupt: MSI when the
// platform hands out a message line and the message can be programmed, polling otherwise. It offers a probe (name, VRAM size, the
// PTHERM temperature).
//
// Concurrency. One kernel::Mutex guards the device and everything it owns: start(), stop(), suspend(), resume(), the probe's calls and
// the interrupt's thread half all take it, so the device's register sequences never interleave. The fast routine takes no lock: it reads
// the two PMC leaves and their masks, and when something of this device is pending disarms both leaves (14.1's entry) and signals the
// thread half, which runs the full dispatch (NvKeplerDevice::poll) under the lock; that dispatch re-arms the leaves and the MSI. The
// leaves are disarmed under the lock before the line is detached, and the line is detached and the thread stopped before the device is
// stopped, so no routine runs on a device that is going away.
//
// Without an interrupt line (no message line, a platform that delivers none, or a message that cannot be programmed) service() runs the
// dispatch; the probe's temperature read calls it, so a polled device is serviced whenever the pool reads its sensor.
#pragma once
#include <stdint.h>
#if defined(__x86_64__)
#include "Hardware/Bus/Pci/PciMsi.hpp"
#endif
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerPci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPreVoltaBackend.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::nv_kepler {

inline constexpr uint64_t kNvKeplerMaxBar1Mapping = 256ull << 20;   // the CPU maps at most this much of BAR1 (USERD lives at its start)

// Where the function's interrupt message goes. The PCI MSI capability in the kernel; a test double in host tests (which have no
// interrupt-message address for a core).
class INvKeplerMessageTarget {
 public:
  // Programs the message for `vector` and switches MSI on. False: it stays off (the instance then polls).
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  virtual void clear_message() = 0;

 protected:
  constexpr INvKeplerMessageTarget() = default;
  ~INvKeplerMessageTarget() = default;
};

// The function's MSI capability through PciMsi, one vector aimed at the boot core. Only the x86-64 image has PciMsi and message lines
// (DriverArchitecture.md 3.11); on the other images program_message() answers false and the instance polls.
class NvKeplerPciMsi final : public INvKeplerMessageTarget {
 public:
  NvKeplerPciMsi(const IPciBus& bus, PciAddress function);
  ~NvKeplerPciMsi() { clear_message(); }
  NvKeplerPciMsi(const NvKeplerPciMsi&) = delete;
  NvKeplerPciMsi& operator=(const NvKeplerPciMsi&) = delete;
  [[nodiscard]] bool program_message(uint32_t vector) override;
  void clear_message() override;

 private:
#if defined(__x86_64__)
  PciMsi msi_;
  PciAddress function_;
#endif
};

// The PRAMIN window (BAR0 + 0x700000) and the BAR1 and BAR2 apertures as CPU views, each mapped through the register mapper the first
// time it is asked for and kept until the instance stops.
class NvKeplerMappedWindows final : public INvKeplerVramWindows {
 public:
  NvKeplerMappedWindows(IRegisterMapper* mapper, const NvKeplerPciBars& bars) : mapper_(mapper), bars_(bars) {}
  ByteView pramin() override;
  ByteView bar2() override;
  ByteView bar1() override;

 private:
  ByteView map(uint64_t physical, uint64_t bytes, ByteView* cache);
  IRegisterMapper* mapper_;
  NvKeplerPciBars bars_;
  ByteView pramin_, bar1_, bar2_;
};

struct NvKeplerInstanceOptions {
  INvKeplerMessageTarget* messages = nullptr;   // null: the function's own MSI capability
  bool clock_gating = true;
  bool display = true;   // section 12: the display brought up and offered through display()
};

class NvKeplerInstance final : public driver::IDriverInstance, public IGpuProbe {
 public:
  explicit NvKeplerInstance(const driver::DriverBindContext& context, const NvKeplerInstanceOptions& options = NvKeplerInstanceOptions());
  ~NvKeplerInstance() { stop(); }
  NvKeplerInstance(const NvKeplerInstance&) = delete;
  NvKeplerInstance& operator=(const NvKeplerInstance&) = delete;

  // IDriverInstance and IGpuProbe share name(), status() and start().
  const char* name() const override { return name_; }
  const char* status() const override { return status_; }
  bool start() override;
  void stop() override;
  // 15.8: the interrupt line detached and the MSI off, then NvKeplerDevice::suspend (channels preempted and unbound, instance memory
  // saved, the units stopped) with every software object kept, and the PCI command register put back. resume() turns decoding and bus
  // mastering on again and runs NvKeplerDevice::resume when the BARs are where they were, then attaches the interrupt again. When the
  // device refuses the state-keeping suspend (status "suspended, state lost: ...") or its resume fails, it is stopped completely and
  // started from 7 again on resume, with devinit forced when the VBIOS image is there; a board that comes back unposted without a usable
  // image is refused: resume() false.
  bool suspend() override;
  bool resume() override;
  IGpuProbe* probe() override;
  // Section 12: the display device while the device runs and its display came up (null otherwise: no outputs in the VBIOS, a failed
  // bring-up, or a suspended device). It is destroyed by stop() and suspend(): callers must not keep it across them.
  IGraphicsProcessingUnit* display() override;
  // The SM 3.0 / SM 3.5 compiler of the chip (NvKeplerShaders.hpp: the ShaderIsa unit's NvIsaPreVoltaBackend for its generation) while
  // the device runs, null otherwise. The backend is made at the first successful start and lives as long as the instance, so a pointer
  // taken while the device ran stays valid across stop() and suspend() (compile() keeps no state and touches no hardware).
  gpu::IShaderBackend* shader_backend() override;
  // H3: the 3D device (NvKeplerGraphicsDevice) while the device runs with PGRAPH's context firmware, is not suspended and the 3D device
  // came up; null otherwise. Its present() copies into the display's framebuffer (the scanout area at the display's pitch), refreshed
  // here on every call. It is made after the bring-up and destroyed before the device tears down (the device's teardown hook) and by
  // stop(); suspend() saves its VRAM and resume() writes it back. Not on the AArch64 image (NvKeplerGraphicsDevice.hpp).
  graphics::IGraphicsDevice* graphics_device() override;
  // L3: H.264 decode on the VP5 engines (NvKeplerVideoDecode.hpp) while the device runs with all three video falcons (NVIDIA's firmware)
  // and its decode core opened; null otherwise. The core gets the top of the device's VRAM range (a quarter, at most 256 MiB, at least
  // 32 MiB; the 3D device the rest) and is opened after every start and resume, and closed before stop() and suspend() take the lock
  // (sessions start again at their next IDR picture). The codec device lives as long as the instance; sessions keep the core alive.
  IVideoCodecDevice* video_codec() override;

  uint64_t vram_bytes() const override;
  // Degrees Celsius x 1000, -1 without a usable sensor. Services a polled device first.
  int32_t temperature_millicelsius() override;

  // One dispatch pass when no interrupt line is attached; with one, runs the thread half if it is pending and has no thread.
  void service();
  bool interrupt_attached() const { return attached_; }
  bool device_lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  NvKeplerDeviceCounters counters() const;   // a copy, taken under the lock
  const NvKeplerPciBars& bars() const { return bars_; }

 private:
  [[nodiscard]] bool start_with(bool resumed);
  [[nodiscard]] bool bring_up_locked(bool resumed);
  void attach_interrupts();
  void tear_down();
  void detach_interrupts();
  void release_locked();
  void set_status(const char* text);
  void poll_locked();
  void start_graphics_locked();
  void plan_video_locked();
  void open_video();
  void close_video();
  void update_present_surface_locked();
  static void on_device_teardown(void* context);
  static bool on_interrupt(void* context);
  static void on_work(void* context);

  driver::DriverBindContext context_;
  NvKeplerInstanceOptions options_;
  mutable kernel::Mutex mutex_;
  NvKeplerPciBars bars_;
  uint16_t command_ = 0;
  bool command_saved_ = false;
  driver::MmioRegisterSpace bar0_storage_;
  driver::IRegisterSpace* bar0_ = nullptr;   // set before the line is attached, cleared after it is detached
  Optional<NvKeplerMappedWindows> windows_;
  UniquePointer<NvKeplerDevice> device_;
#if defined(NVK_GRAPHICS_DEVICE)
  UniquePointer<NvKeplerGraphicsDevice> graphics_;   // (uses device_; always reset before it)
#endif
  Optional<nv_isa::NvIsaPreVoltaBackend> backend_;
  SharedPointer<NvKeplerVdCore> video_core_;          // made at the first start; opened and closed without the lock held
  UniquePointer<NvKeplerVideoCodec> video_codec_;
  NvKeplerVdConfig video_config_;
  uint64_t graphics_vram_start_ = 0, graphics_vram_bytes_ = 0;   // 0 bytes: the 3D device's default range
  bool video_planned_ = false;
  Optional<NvKeplerPciMsi> msi_;
  INvKeplerMessageTarget* messages_ = nullptr;   // programmed: cleared on stop
  driver::DeferredWork work_;
  uint32_t line_ = 0;
  bool attached_ = false;
  bool lost_ = false;
  char name_[96] = "NVIDIA Kepler GPU";
  char status_[96] = "not started";
};

}  // namespace hardware::nv_kepler
