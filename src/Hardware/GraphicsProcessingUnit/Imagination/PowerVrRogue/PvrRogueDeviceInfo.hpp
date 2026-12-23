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

// Identification of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md sections 1, 8 and 17): the BVNC, how it is read from the register
// bank, the cores the driver accepts, the firmware file name, and the feature / quirk (BRN) / enhancement (ERN) sets of the device-information block
// inside the firmware file, with the values derived from them (runtime information, the quirk lists user space is given).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/Optional.hpp"

namespace hardware::pvr_rogue {

// Branch, Version, Number of scalable units, Configuration. Packed: B << 48 | V << 32 | N << 16 | C.
struct Bvnc {
  uint16_t b = 0, v = 0, n = 0, c = 0;
  constexpr uint64_t packed() const { return uint64_t{b} << 48 | uint64_t{v} << 32 | uint64_t{n} << 16 | c; }
  static constexpr Bvnc unpack(uint64_t value) {
    return Bvnc{static_cast<uint16_t>(value >> 48), static_cast<uint16_t>(value >> 32), static_cast<uint16_t>(value >> 16), static_cast<uint16_t>(value)};
  }
  constexpr bool operator==(const Bvnc& other) const { return packed() == other.packed(); }
};

// Reads the GPU ID (section 1): CORE_ID in its PBVNC layout at 0x20; a branch of 0 means a core older than that register, whose ID is CORE_REVISION
// (MAJOR = B, MINOR = V) and CORE_ID (CONFIG bits 15:8 = N, 7:0 = C).
Bvnc read_bvnc(driver::IRegisterSpace& registers);

// The three cores the Linux driver binds without exp_hw_support (section 1), in this order.
inline constexpr Bvnc kSupportedCores[] = {{33, 15, 11, 3}, {36, 52, 104, 182}, {36, 53, 104, 796}};
bool core_supported(const Bvnc& bvnc);

// "powervr/rogue_<B>.<V>.<N>.<C>_v1.fw" (firmware major version 1 is the only one accepted).
using FirmwareName = FixedString<48>;
[[nodiscard]] bool firmware_file_name(const Bvnc& bvnc, FirmwareName& out);

// Feature bits of the device-information block (section 8), in bit order.
enum class Feature : uint8_t {
  AxiAcelite, CdmControlStreamFormat, ClusterGrouping, CommonStoreSizeInDwords, Compute, ComputeMortonCapable, ComputeOverlap, CoreidPerOs,
  DynamicDustPower, EccRams, Fbcdc, FbcdcAlgorithm, FbcdcArchitecture, FbcMaxDefaultDescriptors, FbcMaxLargeDescriptors, FbCdcV4,
  GpuMulticoreSupport, GpuVirtualisation, GsRtaSupport, IrqPerOs, IspMaxTilesInFlight, IspSamplesPerPixel, IspZlsD24S8PackingOglMode, LayoutMars,
  MaxPartitions, Meta, MetaCorememSize, Mips, NumClusters, NumIspIppPipes, NumOsids, NumRasterPipes,
  Pbe2InXe, PbvncCoreidReg, Perfbus, PerfCounterBatch, PhysBusWidth, RiscvFwProcessor, Roguexe, S7TopInfrastructure,
  SimpleInternalParameterFormat, SimpleInternalParameterFormatV2, SimpleParameterFormatVersion, SlcBanks, SlcCacheLineSizeBits, SlcSizeConfigurable,
  SlcSizeInKilobytes, SocTimer, SysBusSecureReset, Tessellation, TileRegionProtection, TileSizeX, TileSizeY, Tla,
  TpuCemDatamasterGlobalRegisters, TpuDmGlobalRegisters, TpuFilteringModeControl, UscMinOutputRegistersPerPix, VdmDrawindirect, VdmObjectLevelLls,
  VirtualAddressSpaceBits, WatchdogTimer, WorkgroupProtection, XeArchitecture, XeMemoryHierarchy, XeTpu2, XpuMaxRegbanksAddrWidth, XpuMaxSlaves,
  XpuRegisterBroadcast, XtTopInfrastructure, ZlsSubtile,
  Count
};
inline constexpr uint32_t kFeatureCount = static_cast<uint32_t>(Feature::Count);
static_assert(kFeatureCount == 71);
// Whether the feature carries a value in the parameter list ("=v" in section 8).
bool feature_has_value(Feature feature);

// Quirk (BRN) and enhancement (ERN) bits, in bit order, and the number each bit stands for.
enum class Quirk : uint8_t { Brn44079, Brn47217, Brn48492, Brn48545, Brn49927, Brn50767, Brn51764, Brn62269, Brn63142, Brn63553, Brn66011, Brn71242, Count };
enum class Enhancement : uint8_t { Ern35421, Ern38020, Ern38748, Ern42064, Ern42290, Ern42606, Ern47025, Ern57596, Count };
inline constexpr uint32_t kQuirkNumbers[] = {44079, 47217, 48492, 48545, 49927, 50767, 51764, 62269, 63142, 63553, 66011, 71242};
inline constexpr uint32_t kEnhancementNumbers[] = {35421, 38020, 38748, 42064, 42290, 42606, 47025, 57596};
static_assert(sizeof(kQuirkNumbers) / sizeof(kQuirkNumbers[0]) == static_cast<uint32_t>(Quirk::Count));
static_assert(sizeof(kEnhancementNumbers) / sizeof(kEnhancementNumbers[0]) == static_cast<uint32_t>(Enhancement::Count));

// The firmware processor (section 7, probe step 5).
enum class FirmwareProcessor : uint8_t { None, Meta, Mips, RiscV };

// DEV_QUERY RUNTIME_INFO (section 17).
struct RuntimeInfo {
  uint64_t free_list_min_pages = 0;
  uint64_t free_list_max_pages = 0;
  uint32_t common_store_alloc_region_size = 0;
  uint32_t common_store_partition_space_size = 0;
  uint32_t max_coeffs = 0;
  uint32_t cdm_max_local_mem_size_regs = 0;
};

// The quirks and enhancements reported to user space (DEV_QUERY QUIRKS / ENHANCEMENTS): numbers of those present, must-have quirks first.
struct ReportedQuirks {
  uint32_t numbers[5] = {};
  uint16_t count = 0;
  uint16_t musthave_count = 0;
};
struct ReportedEnhancements {
  uint32_t numbers[2] = {};
  uint16_t count = 0;
};

enum class DeviceInfoError : uint8_t {
  None,
  Truncated,        // the header or a mask runs past the block
  TooLarge,         // a count whose byte size overflows
  MissingValue,     // the parameter list ended before every valued feature had its value
};
const char* device_info_error_name(DeviceInfoError error);

class PvrRogueDeviceInfo {
 public:
  bool has(Feature feature) const { return bit(features_, static_cast<uint32_t>(feature)); }
  // The feature's value, or `fallback` when the feature is absent.
  uint64_t value(Feature feature, uint64_t fallback = 0) const { return has(feature) ? values_[static_cast<uint32_t>(feature)] : fallback; }
  bool has(Quirk quirk) const { return bit(&quirks_, static_cast<uint32_t>(quirk)); }
  bool has(Enhancement enhancement) const { return bit(&enhancements_, static_cast<uint32_t>(enhancement)); }

  // For tests and for building the set by hand: set a feature (with its value), a quirk, an enhancement.
  void set(Feature feature, uint64_t value = 0);
  void clear(Feature feature);
  void set(Quirk quirk) { quirks_ |= uint64_t{1} << static_cast<uint32_t>(quirk); }
  void set(Enhancement enhancement) { enhancements_ |= uint64_t{1} << static_cast<uint32_t>(enhancement); }

  // Derived features (section 8).
  bool cdm_user_mode_queue() const;
  bool requires_fb_cdc_zls_setup() const;

  // Section 7, probe step 5: META (a value) if present, else MIPS, else RISCV_FW_PROCESSOR, else none (refused).
  FirmwareProcessor processor() const;
  // Section 3: dusts = (clusters + 1) / 2, phantoms = (clusters + 3) / 4.
  uint32_t clusters() const { return static_cast<uint32_t>(value(Feature::NumClusters)); }
  uint32_t dusts() const { return (clusters() + 1) / 2; }
  uint32_t phantoms() const { return (clusters() + 3) / 4; }

  // Section 17. Empty when the feature values give a negative size (a device-information block no real core has).
  Optional<RuntimeInfo> runtime_info() const;
  ReportedQuirks reported_quirks() const;
  ReportedEnhancements reported_enhancements() const;

  // Set bits of the file beyond the ones this driver knows (they are ignored; section 8 says "with a warning").
  uint32_t unknown_bits() const { return unknown_bits_; }

 private:
  friend DeviceInfoError parse_device_info(ConstByteView block, PvrRogueDeviceInfo& out);
  static bool bit(const uint64_t* words, uint32_t index) { return (words[index / 64] >> (index % 64)) & 1; }

  uint64_t features_[2] = {};
  uint64_t quirks_ = 0;
  uint64_t enhancements_ = 0;
  uint64_t values_[kFeatureCount] = {};
  uint32_t unknown_bits_ = 0;
};

// Parses the device-information block (section 8): a header of four 64-bit word counts, the BRN, ERN and feature masks, then one 64-bit value per set
// valued feature in increasing bit order. `out` is replaced only on success.
[[nodiscard]] DeviceInfoError parse_device_info(ConstByteView block, PvrRogueDeviceInfo& out);

}  // namespace hardware::pvr_rogue
