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

#include "AgxIdentity.hpp"
#include "AgxRegisters.hpp"

namespace hardware::agx {

uint32_t firmware_revision_of(uint32_t revision_code, bool g14x) {
  switch (revision_code) {
    case 0x00: return 1;
    case 0x01: return 2;
    case 0x10: return 3;
    case 0x11: return g14x ? 3 : 4;   // the reference driver reports a G14X B1 to the firmware as B0
    case 0x20: return 5;
    case 0x21: return 6;
    default: return 0;
  }
}

Status read_identity(driver::IRegisterSpace& sgx, Soc soc, GpuIdentity* out) {
  const ChipConfig& config = chip_config(soc);
  GpuIdentity id;
  const uint32_t version = sgx.read32(reg::kIdVersion);
  id.id_unk08 = sgx.read32(reg::kIdUnk08);
  id.id_unk18 = sgx.read32(reg::kIdUnk18);
  const uint32_t generation_code = reg::kIdVersionGeneration.take(version);
  const uint32_t variant_code = reg::kIdVersionVariant.take(version);
  id.revision_code = reg::kIdVersionRevision.take(version);

  // Step 1: generation and revision.
  if (generation_code < reg::kGenerationCodeG13 || generation_code > reg::kGenerationCodeG14X) [[unlikely]] return Status::NoDevice;
  id.g14x = generation_code == reg::kGenerationCodeG14X;
  id.generation = generation_code == reg::kGenerationCodeG13 ? 13 : 14;
  id.firmware_revision = firmware_revision_of(id.revision_code, id.g14x);
  if (id.firmware_revision == 0) [[unlikely]] return Status::NoDevice;

  // Steps 3 and 4: counts.
  const uint32_t counts1 = sgx.read32(reg::kIdCounts1);
  id.cores_per_cluster = reg::kIdCounts1Cores.take(counts1);
  id.gps_per_cluster = reg::kIdCounts2Gps.take(sgx.read32(reg::kIdCounts2));
  id.frags_per_cluster = id.cores_per_cluster;
  if (id.g14x) {
    id.dies = reg::kIdCounts1Dies.take(counts1);
    id.clusters = reg::kIdCounts1ClustersPerDie.take(counts1) * id.dies;
  } else {
    id.dies = config.num_dies;
    id.clusters = reg::kIdClustersCount.take(sgx.read32(reg::kIdClusters));
  }

  // Step 2: variant (D is a C part with more than four clusters).
  switch (variant_code) {
    case 1: id.variant = 'P'; break;
    case 2: id.variant = 'G'; break;
    case 3: id.variant = 'S'; break;
    case 4: id.variant = id.clusters > 4 ? 'D' : 'C'; break;
    default: return Status::NoDevice;
  }

  // Step 5: core masks, one little-endian bit string cut into cores_per_cluster bits per cluster.
  const uint64_t* words = id.g14x ? reg::kCoreMaskG14X : reg::kCoreMaskG13;
  const uint32_t word_count = id.g14x ? 3 : 2;
  const uint32_t total_bits = word_count * 32;
  if (id.cores_per_cluster > 32 || id.clusters > kMaxClusters || id.clusters * id.cores_per_cluster > total_bits) [[unlikely]] return Status::NoDevice;
  uint32_t mask_words[3] = {};
  for (uint32_t i = 0; i < word_count; ++i) mask_words[i] = sgx.read32(words[i]);
  const auto bit = [&](uint32_t index) -> uint32_t { return (mask_words[index / 32] >> (index % 32)) & 1; };
  uint32_t position = 0;
  for (uint32_t cluster = 0; cluster < id.clusters; ++cluster) {
    uint32_t mask = 0;
    for (uint32_t core = 0; core < id.cores_per_cluster; ++core, ++position) mask |= bit(position) << core;
    id.core_masks[cluster] = mask;
  }
  for (; position < total_bits; ++position) {
    if (bit(position)) [[unlikely]] return Status::Io;
  }

  // Step 6: against the chip table and the compatible.
  const bool chip_is_g14x = config.gpu_gen == Generation::G14 && config.max_num_clusters > 1;
  if (id.generation != static_cast<uint32_t>(config.gpu_gen) || id.g14x != chip_is_g14x || id.variant != config.gpu_variant) [[unlikely]] return Status::Io;
  if (id.clusters == 0 || id.cores_per_cluster == 0 || id.clusters > config.max_num_clusters || id.cores_per_cluster > config.max_num_cores ||
      id.frags_per_cluster > config.max_num_frags || id.gps_per_cluster > config.max_num_gps || id.dies == 0 || id.dies > config.num_dies) [[unlikely]] {
    return Status::Io;
  }
  *out = id;
  return Status::Ok;
}

// --- Firmware versions

Status select_firmware_layout(Soc soc, uint32_t major, uint32_t minor, uint32_t patch, FirmwareLayout* out) {
  if (major == 12 && minor == 3 && patch == 1) patch = 0;              // 12.3.1 speaks 12.3.0
  if (major == 13 && minor == 6 && patch == 1) minor = 5, patch = 0;   // 13.6.1 speaks 13.5.0
  const ChipConfig& config = chip_config(soc);
  FirmwareLayout layout;
  layout.gpu = config.gpu_gen == Generation::G13 ? GpuLayout::G13 : (config.max_num_clusters > 1 ? GpuLayout::G14X : GpuLayout::G14);
  if (patch != 0) [[unlikely]] return Status::NoDevice;
  if (major == 13 && minor == 5) {
    layout.version = FirmwareVersion::V13_5;
  } else if (major == 12 && minor == 3 && layout.gpu == GpuLayout::G13) {
    layout.version = FirmwareVersion::V12_3;
  } else if (major == 12 && minor == 4 && layout.gpu == GpuLayout::G14) {
    layout.version = FirmwareVersion::V12_4;
  } else [[unlikely]] {
    return Status::NoDevice;
  }
  *out = layout;
  return Status::Ok;
}

DeviceControlTags device_control_tags(FirmwareLayout layout) {
  const uint32_t shift = layout.version >= FirmwareVersion::V13_3 ? 1 : 0;
  return {0xD + shift, 0xE + shift, 0xF + shift, 0x17 + shift, 0x19 + shift};
}

uint32_t device_control_message_bytes(FirmwareLayout layout) {
  return 4 + (layout.gpu == GpuLayout::G14 && layout.version >= FirmwareVersion::V13_2 ? 0x3C : 0x2C);
}

uint32_t statistics_message_bytes(FirmwareLayout layout) { return 4 + (layout.version >= FirmwareVersion::V13_0B4 ? 0x3C : 0x2C); }

uint32_t run_work_queue_message_bytes(FirmwareLayout layout) {
  return layout.gpu == GpuLayout::G14 && layout.version >= FirmwareVersion::V13_2 ? 0x40 : 0x30;
}

uint32_t io_mapping_entries(FirmwareLayout layout) {
  if (layout.version < FirmwareVersion::V13_0B4) return 0x14;
  if (layout.version < FirmwareVersion::V13_3) return 0x17;
  if (layout.version < FirmwareVersion::V13_5) return 0x18;
  return 0x19;
}

PendingStampInfo decode_pending_stamp_info(FirmwareLayout layout, uint32_t info) {
  if (layout.version >= FirmwareVersion::V13_5) return {(info >> 4) & 0x7F, info & 0xF};
  return {(info >> 3) & 0x7F, info & 0x7};
}

// --- Faults

namespace {
constexpr const char* kUnitsLow[15] = {"DCMP", "UL1C", "CMP", "GSL1", "IAP", "VCE", "TE", "RAS", "VDM", "PPP", "IPF", "IPF_CPF", "VF", "VF_CPF", "ZLS"};
constexpr const char* kUnitsA0[16] = {nullptr, "dPM", "dCDM_KS0", "dCDM_KS1", "dCDM_KS2", "dIPP", "dIPP_CS", "dVDM_CSD",
                                      "dVDM_SSD", "dVDM_ILF", "dVDM_ILD", "dRDE0", "dRDE1", "FC", "GSL2", nullptr};
constexpr const char* kUnitsB0[9] = {"GL2CC_META0", "GL2CC_META1", "GL2CC_META2", "GL2CC_META3", "GL2CC_META4",
                                     "GL2CC_META5", "GL2CC_META6", "GL2CC_META7", "GL2CC_MB"};
constexpr const char* kUnitsD0G14X[9] = {"gCDM_CS", "gCDM_ID", "gCDM_CSR", "gCDM_CSW", "gCDM_CTXR", "gCDM_CTXW", "gIPP", "gIPP_CS", "gKSM_RCE"};
constexpr const char* kUnitsE0[16] = {"gPM_SP", "gVDM_CSD", "gVDM_SSD", "gVDM_ILF", "gVDM_TFP", "gVDM_MMB", "gCDM_CS_KS0", "gCDM_CS_KS1",
                                      "gCDM_CS_KS2", "gCDM_KS0", "gCDM_KS1", "gCDM_KS2", "gIPP", "gIPP_CS", "gRDE0", "gRDE1"};
constexpr const char* kUnitsE0G14X[7] = {"gPM", "gVDM_CSD", "gVDM_SSD", "gVDM_ILF", "gVDM_TFP", "gVDM_MMB", "gRDE0"};
}  // namespace

const char* fault_unit_name(uint32_t unit, bool g14x, uint32_t* instance) {
  *instance = 0;
  const uint32_t low = unit & 0xF;
  const char* name = nullptr;
  if (unit <= 0x9F) {
    *instance = unit >> 4;
    name = low < 15 ? kUnitsLow[low] : nullptr;
  } else if (unit <= 0xAF) {
    name = kUnitsA0[low];
  } else if (unit <= 0xB8) {
    name = kUnitsB0[unit - 0xB0];
  } else if (unit >= 0xD0 && unit <= 0xD8) {
    name = g14x ? kUnitsD0G14X[unit - 0xD0] : nullptr;
  } else if (unit >= 0xE0 && unit <= 0xFF) {
    *instance = (unit >> 4) & 1;
    name = g14x ? (low < 7 ? kUnitsE0G14X[low] : nullptr) : kUnitsE0[low];
  }
  if (!name) {
    *instance = 0;
    return "unknown";
  }
  return name;
}

GpuFault decode_fault(uint64_t fault_info, uint64_t fault_addr, bool g14x) {
  GpuFault fault;
  fault.faulted = (fault_info & 1) != 0;
  fault.reason_code = static_cast<uint32_t>((fault_info >> 1) & 7);
  fault.reason = fault.reason_code <= 4 ? static_cast<FaultReason>(fault.reason_code) : FaultReason::Unknown;
  fault.read = ((fault_info >> 4) & 1) != 0;
  fault.level = static_cast<uint32_t>((fault_info >> 7) & 3);
  fault.unit = static_cast<uint32_t>((fault_info >> 9) & 0xFF);
  fault.vm_slot = static_cast<uint32_t>((fault_info >> 17) & 0x3F);
  fault.sideband = static_cast<uint32_t>((fault_info >> 23) & 0x7F);
  fault.address = g14x ? fault_addr << 6 : (fault_info >> 30) << 6;
  fault.unit_name = fault_unit_name(fault.unit, g14x, &fault.unit_instance);
  return fault;
}

GpuFault read_fault(driver::IRegisterSpace& sgx, bool g14x) {
  if (g14x) {
    const uint64_t info = sgx.read64(reg::kFaultInfoG14X);
    return decode_fault(info, sgx.read64(reg::kFaultAddrG14X), true);
  }
  return decode_fault(sgx.read64(reg::kFaultInfo), 0, false);
}

}  // namespace hardware::agx
