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

// The A5xx unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14) and the probe steps of section 7 that read the device
// tree (docs/Hardware/Qualcomm/AdrenoA5xx.md 1, 4, 7 "Probe", 9):
//
//   describe_gpu_node()   the GPU node: chip ID (compatible or `qcom,chipid`) and catalogue entry, the register region, the interrupt, the SMMU
//                         the node's `iommus` names and its kind, the machine (root) compatible with the highest bank bit and the zap-shader
//                         assumption. Only nodes of an A5xx (core 5) are this unit's: the others go to the next unit with the compatible.
//   smmu_bank_layout()    where context bank 0 and global space 1 lie in the SMMU's window, from SMMU_IDR1
//   AdrenoA5xxInstance    the IDriverInstance: start() powers the SMMU, programs context bank 0 for the GPU address space, builds the
//                         AdrenoA5xxDevice and starts it; stop(), suspend(), resume(); probe() for identification; status() names the step
//                         that failed; params() the kernel-to-user parameters (17)
//
// What the device tree holds and this unit cannot read (status file, open gaps and integration requests): the OPP table's children and the
// speed-bin nvmem cell (the fast rate is the rate the firmware left on the `core` clock, the only operating point), the `zap-shader` child (assumed
// present on the SoCs whose SoC files carry it, 4), and the SMMU's stream matching (stream 0 to context bank 0 is taken as the firmware set it).
//
// The SMMU-v2 architecture facts used below (SMMU_IDR1 at byte 0x004 of global space 0; PAGESIZE bit 31 for 64 KiB pages; NUMPAGENDXB bits 30:28,
// 2^(n + 1) pages of global space before the banks; NUMCB bits 7:0) come from the ARM SMMU architecture as docs/Hardware/Qualcomm/
// AdrenoCommandStream.md 9.3 uses them, not from the A5xx document.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxAddressSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxParams.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a5xx {

inline constexpr const char* kGpuCompatible = "qcom,adreno";
inline constexpr const char* kRegisterRegion = "kgsl_3d0_reg_memory";
inline constexpr uint64_t kRegisterRegionMinBytes = 0x3f000;   // the smallest region of section 4 (MSM8996)

namespace smmu {
inline constexpr uint64_t kIdr1 = 0x004;
inline constexpr uint32_t kIdr1PageSize64K = 1u << 31;
inline constexpr uint32_t kIdr1NumPageShift = 28, kIdr1NumPageMask = 0x7;
inline constexpr uint32_t kIdr1NumCbMask = 0xff;
}  // namespace smmu

struct SmmuLayout {
  uint64_t page_bytes = 0;   // 4 KiB or 64 KiB
  uint64_t global1 = 0;      // global register space 1 (one page in)
  uint64_t bank = 0;         // context bank `bank`
  uint32_t banks = 0;
};
// False when the SMMU has no such bank or the window is too small for it (or for global space 1).
[[nodiscard]] bool smmu_bank_layout(uint32_t idr1, uint64_t window_bytes, uint32_t bank, SmmuLayout* out);

enum class SmmuKind : uint8_t {
  None,          // no `iommus`, or its provider is not a device of the bus
  SmmuV2,        // an ARM SMMU-v2 / MMU-500 instance (`qcom,<soc>-smmu-v2`, `qcom,adreno-smmu`, `qcom,smmu-500`, `arm,mmu-500`, ...)
  MsmIommuV2,    // the Qualcomm "msm-iommu-v2" of MSM8953 and MSM8976: another programming model, not driven here
  Unknown,
};
SmmuKind smmu_kind(const driver::PlatformDevice& smmu);

enum class NodeError : uint8_t {
  None,
  NotA5xx,        // the node is another generation's (or has no chip ID): not this unit's
  UnknownChip,    // an A5xx chip ID that is not in the catalogue (1: not probed)
  NoRegisters,    // no register region, or one smaller than section 4's
  NoSmmu,         // no `iommus` provider on the bus
  SmmuNotSupported,   // the provider is an msm-iommu-v2 or not an SMMU this unit knows
  NoBankBit,      // the machine gives no highest bank bit (A510 on MSM8956/8976 without SMEM, 9)
};
const char* node_error_name(NodeError error);

struct GpuNodeDescription {
  uint32_t chip_id = 0;
  const ChipInfo* chip = nullptr;
  const driver::PlatformRange* registers = nullptr;
  const driver::PlatformInterrupt* interrupt = nullptr;   // null: polled
  const driver::PlatformDevice* smmu = nullptr;
  SmmuKind smmu_kind = SmmuKind::None;
  StringView machine;            // the root node's first compatible ("qcom,msm8996"), empty when the bus has no root description
  uint8_t soc_hbb = 0;           // soc_highest_bank_bit(machine)
  uint8_t highest_bank_bit = 0;  // the value used (no SMEM in this OS: the SoC table)
  bool zap_expected = false;     // the SoC file carries a zap-shader node (MSM8953, MSM8996, SDM630/636/660, 4)
};
// The probe steps 1 and 2 of section 7 on the device tree. `out` is filled as far as it got.
[[nodiscard]] NodeError describe_gpu_node(const driver::IPlatformBus& bus, const driver::PlatformDevice& gpu, GpuNodeDescription* out);
// The SoCs whose own device-tree files carry the zap-shader node (4).
bool soc_has_zap_node(StringView machine);

class AdrenoA5xxInstance;

// Identification for the pool (DriverArchitecture.md 4.1): the chip, and the instance's status. A5xx memory is the system's (GMEM is on-chip
// tile memory, not video memory) and the GPU has no temperature sensor of its own (the SoC's TSENS is another device).
class AdrenoA5xxProbe final : public IGpuProbe {
 public:
  AdrenoA5xxProbe(AdrenoA5xxInstance& instance, const ChipInfo& chip);
  const char* name() const override { return name_.c_str(); }
  const char* status() const override;
  [[nodiscard]] bool start() override;
  [[nodiscard]] bool resume() override;
  uint64_t vram_bytes() const override { return 0; }
  int32_t temperature_millicelsius() override { return -1; }

 private:
  AdrenoA5xxInstance& instance_;
  FixedString<32> name_;
};

class AdrenoA5xxInstance final : public driver::IDriverInstance {
 public:
  AdrenoA5xxInstance(const driver::DriverBindContext& context, const GpuNodeDescription& description, NodeError error);
  ~AdrenoA5xxInstance() { stop(); }
  AdrenoA5xxInstance(const AdrenoA5xxInstance&) = delete;
  AdrenoA5xxInstance& operator=(const AdrenoA5xxInstance&) = delete;

  const char* name() const override { return name_.c_str(); }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
  IGpuProbe* probe() override { return started_ ? &probe_ : nullptr; }
#if defined(ADRENO_A5XX_GRAPHICS_DEVICE)
  // The 3D device (J8), when its programs compiled and its memory was there; not on AArch64 (the interface needs floating-point registers there).
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  bool running() const { return started_; }
  // Valid from a successful start() until stop().
  AdrenoA5xxDevice* device() { return started_ ? device_.get() : nullptr; }
  AdrenoA5xxParams* params() { return started_ ? params_.get() : nullptr; }
  AdrenoA5xxAddressSpace* address_space() { return started_ ? space_.get() : nullptr; }
  const GpuNodeDescription& description() const { return description_; }

 private:
  [[nodiscard]] bool fail(const char* why);
  [[nodiscard]] bool bring_up();
  [[nodiscard]] bool smmu_power(bool on);
  [[nodiscard]] bool attach_smmu();
  void tear_down();

  driver::DriverServices services_;
  const driver::PlatformDevice& node_;
  GpuNodeDescription description_;
  NodeError node_error_;
  AdrenoA5xxProbe probe_;
  driver::MmioRegisterSpace gpu_storage_;
  driver::MmioRegisterSpace smmu_storage_;
  driver::IRegisterSpace* gpu_ = nullptr;
  UniquePointer<driver::RegisterWindow> bank_window_;
  UniquePointer<driver::RegisterWindow> global1_window_;
  UniquePointer<adreno_cs::AdrenoCsContextBank> bank_;
  // (Declared before the device, which unmaps its buffers through the space when it is destroyed.)
  UniquePointer<AdrenoA5xxAddressSpace> space_;
  UniquePointer<AdrenoA5xxDevice> device_;
  UniquePointer<AdrenoA5xxParams> params_;
#if defined(ADRENO_A5XX_GRAPHICS_DEVICE)
  // (Declared after the device: its buffers are unmapped through the space before the device stops.)
  UniquePointer<AdrenoA5xxGraphicsDevice> graphics_;
#endif
  OperatingPoint fast_;
  uint32_t smmu_clocks_on_ = 0;   // bit i: references[i] of the SMMU node enabled by this instance
  bool smmu_domain_on_ = false;
  bool started_ = false;
  FixedString<32> name_;
  FixedString<160> status_;
};

void register_adreno_a5xx(driver::DriverRegistry& registry);

}  // namespace hardware::adreno_a5xx
