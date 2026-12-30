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

// The driver instance of an Xe-LP GPU (DriverArchitecture.md 3.14) and its probe (4.1).
//
// start() runs docs/Hardware/Intel/Gen12XeLP.md 7.1: step 1 here (memory decode and bus mastering on, BAR 0's register half and GGTT
// half mapped, device ID and revision to platform and stepping, BAR 2 sized), then steps 2 to 15 through IntelXeLpGt over the unit's
// hardware steps (IntelXeLpGtHardware): DG1 PCODE and local memory, forcewake, fuses, the reset of a GT left running, interrupts off,
// GGTT, PAT, steering and workarounds, MOCS, the engines in execlist mode, interrupts on, the default context images, RC6 and RPS. The
// GuC and HuC are not loaded (section 8 makes them optional; status file, item F1). suspend() and resume() are 15.5 through the same object.
//
// Interrupts: the GT's interrupt sources are programmed (14.2), but the instance takes no interrupt line yet: legacy INTx is masked in
// the command register (bit 10) while the GT runs, and the engines are driven by polling their status pages (DriverArchitecture.md 3.11:
// every unit must be able to poll).
//
// A start() that fails leaves the device as it was found: everything the bring-up enabled undone (IntelXeLpGt), the command register
// restored, every well released, nothing mapped kept.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGraphicsQueue.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpGtHardware.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xelp {

// One PCI function's configuration space as a register space (4 KiB): byte and word accesses are carried by the dword that holds them
// (a write by a read-modify-write of that dword), as the bus interface only has dword accesses.
class XeLpPciConfig final : public driver::IRegisterSpace {
 public:
  XeLpPciConfig() = default;
  XeLpPciConfig(const IPciBus& bus, PciAddress address) : bus_(&bus), address_(address) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 4096; }

 private:
  const IPciBus* bus_ = nullptr;
  PciAddress address_ = {};
};

inline constexpr uint16_t kPciCommand = 0x04, kPciRevision = 0x08;
inline constexpr uint16_t kPciMemoryEnable = 1u << 1, kPciBusMaster = 1u << 2, kPciInterruptDisable = 1u << 10;
inline constexpr uint16_t kPciBar0 = 0x10, kPciBar2 = 0x18;

// The length of a 64-bit memory BAR at config `offset` (low dword; the high one follows): the BAR is written all-ones with memory decode
// off and read back, then restored. 0 when it is not a 64-bit memory BAR or reads all-ones.
uint64_t pci_bar_length(driver::IRegisterSpace& config, uint16_t offset);

// The PCI matches of the device table of 1.1 (generated), vendor 0x8086, display class.
ArrayView<const driver::PciMatch> xelp_pci_matches();

class IntelXeLpInstance;

class IntelXeLpProbe final : public IGpuProbe {
 public:
  explicit IntelXeLpProbe(IntelXeLpInstance& owner) : owner_(owner) {}
  const char* name() const override;
  const char* status() const override;
  // The instance has identified the GPU already: true while it is started.
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override;
  // DG1: the local memory that may be handed out (4.1); integrated: the stolen memory.
  uint64_t vram_bytes() const override;
  // Section 15 gives no temperature register for these parts: unknown.
  int32_t temperature_millicelsius() override { return -1; }

 private:
  IntelXeLpInstance& owner_;
};

class IntelXeLpInstance final : public driver::IDriverInstance {
 public:
  explicit IntelXeLpInstance(const driver::DriverBindContext& context) : context_(context), probe_(*this) {}
  ~IntelXeLpInstance() { stop(); }
  IntelXeLpInstance(const IntelXeLpInstance&) = delete;
  IntelXeLpInstance& operator=(const IntelXeLpInstance&) = delete;

  const char* name() const override;
  const char* status() const override { return status_; }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
#if defined(INTEL_XELP_3D_DEVICE)
  // The 3D device (checklist I6) on the render engine, while the GT runs; null when it could not be made (status_3d() says why). Not on
  // AArch64, where the interface header cannot be built (integration request R12).
  graphics::IGraphicsDevice* graphics_device() override;
  const char* status_3d() const { return status_3d_; }
#endif

  bool started() const { return started_; }
  const XeLpIdentity& identity() const { return identity_; }
  const XeLpFeatures& features() const { return features_; }
  const XeLpTopology& topology() const { return topology_; }
  const XeLpMemory& memory() const { return memory_; }
  // How the DG1 PCODE start-up went (for the status and tests).
  bool pcode_retried() const { return pcode_retried_; }
  // The GT and its hardware steps while started (null otherwise).
  IntelXeLpGt* gt() const { return gt_.get(); }
  IntelXeLpGtHardware* hardware() const { return hardware_.get(); }

  // The status text of a failed bring-up step (static texts for the boot log).
  static const char* failure_text(XeLpGtStep step, intel_mem::MemStatus status);

 private:
  [[nodiscard]] bool fail(const char* status);
  void release();

  driver::DriverBindContext context_;
  IntelXeLpProbe probe_;
  const char* status_ = "not started";
  bool started_ = false;
  XeLpIdentity identity_;
  XeLpFeatures features_;
  XeLpTopology topology_;
  XeLpMemory memory_;
  XeLpPciConfig config_;
  driver::MmioRegisterSpace mmio_storage_;
  driver::MmioRegisterSpace gtt_storage_;
  uint16_t saved_command_ = 0;
  bool command_changed_ = false;
  bool pcode_retried_ = false;
  UniquePointer<IntelXeLpGtHardware> hardware_;
  UniquePointer<IntelXeLpGt> gt_;
#if defined(INTEL_XELP_3D_DEVICE)
  // Made after the GT started, released before it (the device's memory is mapped in the GT's kernel address space).
  void start_3d();
  const char* status_3d_ = "not started";
  UniquePointer<XeLpGtBatchRunner> runner_;
  UniquePointer<XeLpRenderQueue> queue_;
  UniquePointer<IntelXeLpGraphicsDevice> device_;
#endif
};

void register_intel_xelp(driver::DriverRegistry& registry);

}  // namespace hardware::intel_xelp
