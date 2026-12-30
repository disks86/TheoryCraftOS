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

// The driver instance of an Xe2/Xe3 GPU (DriverArchitecture.md 3.14) and its probe (4.1), over IntelXe2Stack.
//
// start() is 7.1 steps 1 to 3 on the PCI function and then the stack: the match of 1.2 (Crescent Island and Nova Lake P are refused:
// the services carry no force-probe list, request R4), memory decoding and bus mastering switched on (step 1), BAR 0 sized and its
// first 16 MiB mapped through driver_register_space (step 3), BAR 2 sized (local memory or the stolen aperture, 4, 9.1), one MSI
// vector attached (4: MSI by default) where the platform has message interrupts and an x86 message address (elsewhere the device is
// polled: request R5), then IntelXe2Stack::start (7.1 steps 4 to 22 with the submission backend). A failure at any point gives back
// what was taken, in reverse: the stack, the line, MSI, the command register as it was.
//
// suspend()/resume() are 15.3 through the stack: the local memory of a discrete part evicted first (a failure refuses the sleep and
// the device keeps running), and on resume a power loss (read from the GGTT) handled by restoring the GGTT from its copies; a resume
// the device refuses leaves the instance failed: the host drops it and the function is offered again, the re-probe of 15.3. Runtime
// suspend has no call in IDriverInstance; IntelXe2Stack::runtime_suspend is there for a host that adds one. stop() is the removal of
// 7.1 with the FLR of 15.5.
//
// probe() (IGpuProbe): the platform, the memory (usable local memory on discrete parts, stolen memory on integrated ones) and the
// temperature, which is -1: the pcode replies that carry it are not in the document (K7, gap "Thermal and monitoring").
//
// shader_backend() is the EU unit's compiler for the generation and stepping read from the device (11.6, 1.6), from the end of start()
// to stop(); none in survivability mode and on Crescent Island, which has no render engine.
//
// graphics_device() is the 3D device (IntelXe2Graphics: the render queue and IntelXe2GraphicsDevice over the stack's kernel xe
// backend), made at the end of start() on a part with a render engine and a shader compiler, kept across suspend and resume, and
// destroyed first in stop() and whenever the instance gives the stack back. None on AArch64 (request R11), in survivability mode and
// on Crescent Island.
//
// status() is a static text: "running", "running (polled)", "survivability mode", "suspended", "wedged", "failed: <step>",
// "not bound: <reason>".
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Graphics.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RenderQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Stack.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xe2 {

// The PCI matches of 1.2, one per device ID: display class 0x03 / VGA 0x00 for the rows matched by class, any class for Crescent
// Island. The factory decides with match_pci() (forced IDs refused).
ArrayView<const driver::PciMatch> xe2_pci_matches();

// A memory BAR as sized through the configuration space (PCI 3.0 6.2.5.1).
struct Xe2PciBar {
  bool memory = false, is64 = false, prefetchable = false;
  uint64_t base = 0, size = 0;
};
// Sizes BAR `index` with memory and I/O decoding off for the moment it takes, then puts the BAR and the command register back. False
// for an I/O BAR, an absent one, or a 64-bit BAR in the last slot.
[[nodiscard]] bool xe2_read_bar(const IPciBus& pci, PciAddress address, uint8_t index, Xe2PciBar* out);

inline constexpr uint16_t kPciCommand = 0x04;
inline constexpr uint16_t kPciRevision = 0x08;
inline constexpr uint64_t kBar0MapBytes = uint64_t{16} << 20;   // 7.1 step 3: the first 16 MiB (registers and the GGTT)

class IntelXe2Instance;

class IntelXe2Probe final : public IGpuProbe {
 public:
  explicit IntelXe2Probe(IntelXe2Instance& owner) : owner_(owner) {}
  const char* name() const override;
  const char* status() const override;
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override;
  uint64_t vram_bytes() const override;
  int32_t temperature_millicelsius() override { return -1; }   // K7: see the header comment

 private:
  IntelXe2Instance& owner_;
};

class IntelXe2Instance final : public driver::IDriverInstance, private IXe2WedgeSink {
 public:
  explicit IntelXe2Instance(const driver::DriverBindContext& context) : context_(context), probe_(*this) {}
  ~IntelXe2Instance() { stop(); }
  IntelXe2Instance(const IntelXe2Instance&) = delete;
  IntelXe2Instance& operator=(const IntelXe2Instance&) = delete;

  const char* name() const override { return name_; }
  const char* status() const override { return __atomic_load_n(&status_, __ATOMIC_ACQUIRE); }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return usable() ? &probe_ : nullptr; }
  // 11.6 through the EU unit (IntelXe2ShaderBackend.hpp): made once the device runs, none in survivability mode or on Crescent Island.
  gpu::IShaderBackend* shader_backend() override { return shaders_.backend(); }
  // 11 through IntelXe2Graphics (x86-64 only, see the header comment).
  graphics::IGraphicsDevice* graphics_device() override;
  // Why there is no graphics_device(): NotReady without a render engine, compiler or xe backend (and always on AArch64), otherwise
  // the status the queue or the device was refused with. Ok while it exists.
  Xe2RenderStatus graphics_status() const { return graphics_status_; }

  // Running, or stopped in survivability mode (the probe still names the part).
  bool usable() const;
  bool polled() const { return !line_attached_; }
  IntelXe2Stack* stack() { return stack_.get(); }
  const IntelXe2Stack* stack() const { return stack_.get(); }

 private:
  void declare_wedged(WedgeRecovery recovery) override;
  static bool interrupt_routine(void* context);
  void attach_interrupt();
  void detach_interrupt();
  void set_status(const char* text) { __atomic_store_n(&status_, text, __ATOMIC_RELEASE); }
  // Undoes start() in reverse from wherever it got to.
  void release();

  driver::DriverBindContext context_;
  IntelXe2Probe probe_;
  const char* name_ = "Intel Xe2/Xe3 graphics";
  const char* status_ = "not started";
  driver::MmioRegisterSpace bar0_storage_;
  UniquePointer<IntelXe2Stack> stack_;
  IntelXe2ShaderCompiler shaders_;
#if !defined(__aarch64__)
  IntelXe2Graphics graphics_;
#endif
  Xe2RenderStatus graphics_status_ = Xe2RenderStatus::NotReady;
  Optional<PciMsi> msi_;
  uint32_t line_ = 0;
  bool line_attached_ = false;
  bool command_saved_ = false;
  uint16_t saved_command_ = 0;
};

void register_intel_xe2(driver::DriverRegistry& registry);

}  // namespace hardware::intel_xe2
