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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRegisters.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

// The features of section 8 marked "=v", by bit.
constexpr bool kValued[kFeatureCount] = {
    false, true,  false, true,  false, false, false, false, false, true,  true,  true,  true,  true,  true,  false,   //  0..15
    false, false, false, false, true,  true,  false, true,  true,  true,  true,  false, true,  true,  true,  true,    // 16..31
    false, false, false, false, true,  false, false, false, false, false, true,  true,  true,  false, true,  false,   // 32..47
    false, false, false, true,  true,  false, false, false, false, true,  false, false, true,  false, false, true,    // 48..63
    false, false, true,  true,  true,  false, false,                                                                  // 64..70
};

constexpr uint32_t kQuirkCount = static_cast<uint32_t>(Quirk::Count);
constexpr uint32_t kEnhancementCount = static_cast<uint32_t>(Enhancement::Count);

// Reads a mask of `words` 64-bit words; bits below `known` go into `known_bits` (as many words as it has), the set bits above count as unknown.
bool read_mask(ByteReader& in, uint64_t words, uint64_t* known_bits, uint32_t known_words, uint32_t known, uint32_t& unknown) {
  for (uint64_t word = 0; word < words; ++word) {
    uint64_t value = in.le64();
    if (!in.ok()) [[unlikely]] return false;
    if (word < known_words) {
      const uint64_t first = word * 64;
      const uint64_t keep = known <= first ? 0 : (known - first >= 64 ? ~uint64_t{0} : (uint64_t{1} << (known - first)) - 1);
      known_bits[word] = value & keep;
      value &= ~keep;
    }
    unknown += static_cast<uint32_t>(__builtin_popcountll(value));
  }
  return true;
}

}  // namespace

Bvnc read_bvnc(driver::IRegisterSpace& registers) {
  const uint64_t pbvnc = registers.read64(reg::kCoreIdPbvnc);
  if (reg::kCoreId_BranchId_Pbvnc.take(pbvnc) != 0) return Bvnc::unpack(pbvnc);
  // A core older than the PBVNC register.
  const uint32_t revision = registers.read32(reg::kCoreRevision);
  const uint32_t id = registers.read32(reg::kCoreId);
  const uint32_t config = static_cast<uint32_t>(reg::kCoreId_Config.take(id));
  return Bvnc{static_cast<uint16_t>(reg::kCoreRevision_Major.take(revision)), static_cast<uint16_t>(reg::kCoreRevision_Minor.take(revision)),
              static_cast<uint16_t>(config >> 8), static_cast<uint16_t>(config & 0xFF)};
}

bool core_supported(const Bvnc& bvnc) {
  for (const Bvnc& core : kSupportedCores)
    if (core == bvnc) return true;
  return false;
}

bool firmware_file_name(const Bvnc& bvnc, FirmwareName& out) {
  out.clear();
  bool ok = out.append("powervr/rogue_");
  ok &= out.append_uint(bvnc.b) && out.push_back('.') && out.append_uint(bvnc.v) && out.push_back('.');
  ok &= out.append_uint(bvnc.n) && out.push_back('.') && out.append_uint(bvnc.c);
  ok &= out.append("_v1.fw");
  return ok;
}

bool feature_has_value(Feature feature) {
  const uint32_t index = static_cast<uint32_t>(feature);
  return index < kFeatureCount && kValued[index];
}

const char* device_info_error_name(DeviceInfoError error) {
  switch (error) {
    case DeviceInfoError::None: return "ok";
    case DeviceInfoError::Truncated: return "device information truncated";
    case DeviceInfoError::TooLarge: return "device information count too large";
    case DeviceInfoError::MissingValue: return "device information lacks a feature value";
  }
  return "?";
}

void PvrRogueDeviceInfo::set(Feature feature, uint64_t value) {
  const uint32_t index = static_cast<uint32_t>(feature);
  if (index >= kFeatureCount) [[unlikely]] return;
  features_[index / 64] |= uint64_t{1} << (index % 64);
  values_[index] = kValued[index] ? value : 0;
}

void PvrRogueDeviceInfo::clear(Feature feature) {
  const uint32_t index = static_cast<uint32_t>(feature);
  if (index >= kFeatureCount) [[unlikely]] return;
  features_[index / 64] &= ~(uint64_t{1} << (index % 64));
  values_[index] = 0;
}

bool PvrRogueDeviceInfo::cdm_user_mode_queue() const {
  const uint64_t format = value(Feature::CdmControlStreamFormat);
  return has(Feature::CdmControlStreamFormat) && format >= 2 && format <= 4;
}

bool PvrRogueDeviceInfo::requires_fb_cdc_zls_setup() const {
  // Taken as "the core has FBCDC_ALGORITHM and its value is below 3": the AXE-1-16M has no FBCDC_ALGORITHM and Mesa's table does not give it the
  // derived feature (PowerVrRogue.DeviceInfo.md), so an absent value does not count as 0.
  return (has(Feature::FbcdcAlgorithm) && value(Feature::FbcdcAlgorithm) < 3) || has(Feature::FbCdcV4);
}

FirmwareProcessor PvrRogueDeviceInfo::processor() const {
  if (has(Feature::Meta)) return FirmwareProcessor::Meta;
  if (has(Feature::Mips)) return FirmwareProcessor::Mips;
  if (has(Feature::RiscvFwProcessor)) return FirmwareProcessor::RiscV;
  return FirmwareProcessor::None;
}

Optional<RuntimeInfo> PvrRogueDeviceInfo::runtime_info() const {
  RuntimeInfo info;
  const bool xe = has(Feature::Roguexe);
  info.free_list_min_pages = xe ? (has(Quirk::Brn66011) ? 40 : 25) : 50;
  info.free_list_max_pages = (uint64_t{2} << 30) / 4096;

  const int64_t tile_x = static_cast<int64_t>(value(Feature::TileSizeX));
  const int64_t tile_y = static_cast<int64_t>(value(Feature::TileSizeY));
  const int64_t partitions = static_cast<int64_t>(value(Feature::MaxPartitions));
  if (partitions > (int64_t{1} << 20) || tile_x > 1024 || tile_y > 1024) [[unlikely]] return {};
  const int64_t outputs = static_cast<int64_t>(value(Feature::UscMinOutputRegistersPerPix));
  if (outputs > 1024) [[unlikely]] return {};
  const int64_t partition_space = (tile_x == 16 && tile_y == 16) ? tile_x * tile_y * partitions * outputs : partitions * 1024;

  const uint64_t common_store = value(Feature::CommonStoreSizeInDwords, 8192);
  if (common_store > (uint64_t{1} << 32)) [[unlikely]] return {};
  int64_t alloc_region = static_cast<int64_t>(common_store) - 1024 - partition_space;
  if (has(Quirk::Brn44079) && alloc_region > 768 * 4 * 4 - 256 * 4) alloc_region = 768 * 4 * 4 - 256 * 4;

  const int64_t phantoms = this->phantoms();
  if (phantoms == 0) [[unlikely]] return {};
  const uint64_t tiles = value(Feature::IspMaxTilesInFlight);
  if (tiles > (uint64_t{1} << 20)) [[unlikely]] return {};
  const int64_t tiles_per_phantom = (static_cast<int64_t>(tiles) + phantoms - 1) / phantoms;
  const bool no_overlap_brn48492 = has(Quirk::Brn48492) && !has(Feature::ComputeOverlap);
  const int64_t reserved = tiles_per_phantom * 1024 + 1024 + (has(Enhancement::Ern38020) ? 2048 : 0) + (has(Enhancement::Ern38748) ? 0 : 2048);
  const int64_t max_coeffs = alloc_region + (no_overlap_brn48492 ? 2048 : 0) - reserved;
  int64_t local = max_coeffs - ((no_overlap_brn48492 && xe) ? 2 * 1024 : 0);
  if (local > 64 * 256 / 4) local = 64 * 256 / 4;
  if (partition_space < 0 || alloc_region < 0 || max_coeffs < 0 || local < 0 || alloc_region > INT32_MAX || partition_space > INT32_MAX) [[unlikely]] return {};

  info.common_store_partition_space_size = static_cast<uint32_t>(partition_space);
  info.common_store_alloc_region_size = static_cast<uint32_t>(alloc_region);
  info.max_coeffs = static_cast<uint32_t>(max_coeffs);
  info.cdm_max_local_mem_size_regs = static_cast<uint32_t>(local);
  return info;
}

ReportedQuirks PvrRogueDeviceInfo::reported_quirks() const {
  ReportedQuirks out;
  static constexpr Quirk kMustHave[] = {Quirk::Brn47217, Quirk::Brn49927, Quirk::Brn62269};
  static constexpr Quirk kOthers[] = {Quirk::Brn48545, Quirk::Brn51764};
  for (Quirk quirk : kMustHave)
    if (has(quirk)) out.numbers[out.count++] = kQuirkNumbers[static_cast<uint32_t>(quirk)];
  out.musthave_count = out.count;
  for (Quirk quirk : kOthers)
    if (has(quirk)) out.numbers[out.count++] = kQuirkNumbers[static_cast<uint32_t>(quirk)];
  return out;
}

ReportedEnhancements PvrRogueDeviceInfo::reported_enhancements() const {
  ReportedEnhancements out;
  static constexpr Enhancement kReported[] = {Enhancement::Ern35421, Enhancement::Ern42064};
  for (Enhancement enhancement : kReported)
    if (has(enhancement)) out.numbers[out.count++] = kEnhancementNumbers[static_cast<uint32_t>(enhancement)];
  return out;
}

DeviceInfoError parse_device_info(ConstByteView block, PvrRogueDeviceInfo& out) {
  ByteReader in(block);
  uint64_t counts[4];
  for (uint64_t& count : counts) count = in.le64();
  if (!in.ok()) [[unlikely]] return DeviceInfoError::Truncated;
  for (uint64_t count : counts) {
    if (count > UINT64_MAX / 8) [[unlikely]] return DeviceInfoError::TooLarge;
  }
  // Every count must fit in what is left (checked one by one, so that their sum cannot wrap).
  uint64_t left = in.remaining();
  for (uint64_t count : counts) {
    if (count * 8 > left) [[unlikely]] return DeviceInfoError::Truncated;
    left -= count * 8;
  }

  PvrRogueDeviceInfo info;
  uint32_t unknown = 0;
  if (!read_mask(in, counts[0], &info.quirks_, 1, kQuirkCount, unknown)) [[unlikely]] return DeviceInfoError::Truncated;
  if (!read_mask(in, counts[1], &info.enhancements_, 1, kEnhancementCount, unknown)) [[unlikely]] return DeviceInfoError::Truncated;
  if (!read_mask(in, counts[2], info.features_, 2, kFeatureCount, unknown)) [[unlikely]] return DeviceInfoError::Truncated;

  uint64_t values_left = counts[3];
  for (uint32_t index = 0; index < kFeatureCount; ++index) {
    if (!kValued[index] || !PvrRogueDeviceInfo::bit(info.features_, index)) continue;
    if (values_left == 0) [[unlikely]] return DeviceInfoError::MissingValue;
    info.values_[index] = in.le64();
    --values_left;
    if (!in.ok()) [[unlikely]] return DeviceInfoError::Truncated;
  }
  info.unknown_bits_ = unknown;
  out = info;
  return DeviceInfoError::None;
}

}  // namespace hardware::pvr_rogue
