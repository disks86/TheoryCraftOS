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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xTraining.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::amd_navi4x {

// --- CPU access to video memory -----------------------------------------------------------------------------------------------------------

bool AmdNavi4xVramAccess::inside(uint64_t offset, uint64_t bytes) const {
  return ((offset | bytes) & 3) == 0 && offset <= vram_bytes_ && bytes <= vram_bytes_ - offset;
}

bool AmdNavi4xVramAccess::read_vram(uint64_t offset, ByteView out) {
  if (!inside(offset, out.size())) [[unlikely]] return false;
  // AmdCoreMmio::vram_read takes the aperture for the part below its length and MM_INDEX for the rest.
  return core_.vram_read(offset, out, aperture_);
}

bool AmdNavi4xVramAccess::write_vram(uint64_t offset, ConstByteView in) {
  if (!inside(offset, in.size())) [[unlikely]] return false;
  const uint64_t window = aperture_ ? aperture_->length() : 0;
  for (uint64_t at = 0; at < in.size(); at += 4) {
    const uint32_t word = uint32_t{in[at]} | uint32_t{in[at + 1]} << 8 | uint32_t{in[at + 2]} << 16 | uint32_t{in[at + 3]} << 24;
    const uint64_t address = offset + at;
    if (address < window && window - address >= 4) {
      aperture_->write32(address, word);
    } else if (!core_.vram_write32(address, word)) [[unlikely]] {
      return false;
    }
  }
  return true;
}

// --- the runtime database (8.12) ------------------------------------------------------------------------------------------------------------

const char* runtime_db_source_name(RuntimeDbSource source) {
  switch (source) {
    case RuntimeDbSource::kRead: return "read";
    case RuntimeDbSource::kNoLocation: return "no database on this chip";
    case RuntimeDbSource::kReadFailed: return "read failed";
  }
  return "unknown";
}

bool read_runtime_db(amd_fw::IAmdFwVramAccess& vram, allocators::IAllocator& allocator, IpVersion mp0, uint64_t vram_bytes,
                     uint64_t discovery_offset, RuntimeDbReport* out) {
  RuntimeDbReport r;
  uint64_t offset = 0;
  const amd_fw::IpVersion fw_mp0{mp0.major, mp0.minor, mp0.revision};
  if (!amd_fw::runtime_db_location(fw_mp0, false, vram_bytes, discovery_offset, &offset) || offset > vram_bytes ||
      vram_bytes - offset < amd_fw::kRuntimeDbBytes) {
    r.source = RuntimeDbSource::kNoLocation;
    r.decision = amd_fw::runtime_db_decide(ConstByteView());
    *out = r;
    return true;
  }
  ByteBuffer bytes(allocator);
  if (!bytes.put_zeros(amd_fw::kRuntimeDbBytes)) [[unlikely]] return false;
  r.offset = offset;
  if (!vram.read_vram(offset, bytes.writable_view())) [[unlikely]] {
    r.source = RuntimeDbSource::kReadFailed;
    r.decision = amd_fw::runtime_db_decide(ConstByteView());
    *out = r;
    return true;
  }
  r.source = RuntimeDbSource::kRead;
  r.decision = amd_fw::runtime_db_decide(bytes.view());
  *out = r;
  return true;
}

// --- the training data area ------------------------------------------------------------------------------------------------------------------

const char* training_area_status_name(TrainingAreaStatus status) {
  switch (status) {
    case TrainingAreaStatus::kFound: return "found";
    case TrainingAreaStatus::kNoTable: return "no reserved-memory table";
    case TrainingAreaStatus::kBadTable: return "reserved-memory table invalid";
    case TrainingAreaStatus::kNotListed: return "no training-data region";
    case TrainingAreaStatus::kMisplaced: return "training-data region misplaced";
  }
  return "unknown";
}

TrainingAreaStatus find_training_area(const amd_core::DiscoveryTable& table, uint64_t vram_bytes, TrainingArea* out) {
  const amd_core::ReservedMemory& reserved = table.reserved;
  if (reserved.state == amd_core::OptionalTableState::kAbsent) return TrainingAreaStatus::kNoTable;
  if (reserved.state != amd_core::OptionalTableState::kValid) [[unlikely]] return TrainingAreaStatus::kBadTable;
  constexpr uint32_t kCapacity = sizeof(reserved.region) / sizeof(reserved.region[0]);
  const uint32_t count = reserved.count < kCapacity ? reserved.count : kCapacity;
  constexpr uint64_t kNeeded = amd_fw::kGddr6TrainingDataOffset + amd_fw::kGddr6TrainingDataBytes;
  for (uint32_t i = 0; i < count; ++i) {
    const amd_core::ReservedMemory::Region& region = reserved.region[i];
    if (region.id != static_cast<uint32_t>(amd_core::ReservedRegionId::kTrainingData)) continue;
    // The first region 8 decides: the bootloader takes offset >> 20, the data must fit, and all of it must be video memory.
    const bool aligned = (region.start & (amd_fw::kPspPrivateBufferBytes - 1)) == 0;
    const bool fits = region.size >= kNeeded && region.start <= vram_bytes && region.size <= vram_bytes - region.start;
    if (!aligned || !fits) [[unlikely]] return TrainingAreaStatus::kMisplaced;
    out->offset = region.start;
    out->bytes = region.size;
    return TrainingAreaStatus::kFound;
  }
  return TrainingAreaStatus::kNotListed;
}

// --- the decision -----------------------------------------------------------------------------------------------------------------------------

const char* training_plan_status_name(TrainingPlanStatus status) {
  switch (status) {
    case TrainingPlanStatus::kOff: return "off";
    case TrainingPlanStatus::kRun: return "run";
    case TrainingPlanStatus::kNoArea: return "wanted, no training area";
  }
  return "unknown";
}

bool plan_memory_training(amd_fw::IAmdFwVramAccess& vram, allocators::IAllocator& allocator, const MemoryTrainingFacts& facts,
                          MemoryTrainingPlan* out) {
  MemoryTrainingPlan plan;
  if (!read_runtime_db(vram, allocator, facts.mp0, facts.vram_bytes, 0, &plan.database)) [[unlikely]] return false;
  plan.area_status = facts.table ? find_training_area(*facts.table, facts.vram_bytes, &plan.area) : TrainingAreaStatus::kNoTable;
  const bool wanted = facts.gddr6 && plan.database.decision.memory_training;
  if (!wanted) {
    plan.status = TrainingPlanStatus::kOff;
  } else {
    plan.status = plan.area_status == TrainingAreaStatus::kFound ? TrainingPlanStatus::kRun : TrainingPlanStatus::kNoArea;
  }
  *out = plan;
  return true;
}

}  // namespace hardware::amd_navi4x
