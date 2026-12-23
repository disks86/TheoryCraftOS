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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonVm.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {

namespace {

constexpr uint32_t kR600Class[] = {0x8010, 0x8014, 0x0e50, 0xd034, 0xf6bc};
constexpr uint32_t kEvergreenClass[] = {0x8010, 0x8014, 0x8018, 0x0e50, 0x0ec4, 0xd034, 0xf6bc};
constexpr uint32_t kCaymanClass[] = {0x8010, 0x8014, 0x8018, 0x0e50, 0x0ec4, 0xd034, 0xf6bc, 0xd834};
constexpr uint32_t kSiClass[] = {0x8010, 0x8014, 0x8018, 0x0e50, 0x0ec4, 0xd034, 0xf6bc, 0xd834, 0x8008};
constexpr uint32_t kCikClass[] = {0x8010, 0x8008, 0x8014, 0x8018, 0x8038, 0x803c, 0x0e50, 0x0e4c, 0xd034, 0xd834, 0xf6bc};

bool listed(ArrayView<const uint32_t> list, uint32_t offset) {
  bool found = false;
  for (uint32_t entry : list) found |= entry == offset;
  return found;
}

void put32(uint8_t (&out)[128], uint32_t value) {
  ByteWriter writer(ByteView(out, sizeof(out)));
  writer.le32(value);
}

}  // namespace

bool read_reg_allowed(const AmdRadeonChip& chip, uint32_t offset) {
  if (chip.before(Family::R600)) return false;
  if (chip.before(Family::Cedar)) return listed(ArrayView<const uint32_t>(kR600Class), offset);
  if (chip.before(Family::Cayman)) return listed(ArrayView<const uint32_t>(kEvergreenClass), offset);
  if (chip.before(Family::Tahiti)) return listed(ArrayView<const uint32_t>(kCaymanClass), offset);
  if (chip.before(Family::Bonaire)) return listed(ArrayView<const uint32_t>(kSiClass), offset);
  return listed(ArrayView<const uint32_t>(kCikClass), offset);
}

CsError AmdRadeonInfo::grant(uint64_t* owner, uint32_t* value, uint64_t client) {
  if (*value >= 2) [[unlikely]] return CsError::Invalid;
  kernel::ScopedMutex guard(lock_);
  if (*value == 1 && *owner == 0) *owner = client;          // wants the rights: granted if free
  else if (*value == 0 && *owner == client) *owner = 0;     // gives them back
  *value = *owner == client ? 1 : 0;
  return CsError::Ok;
}

void AmdRadeonInfo::forget_client(uint64_t client) {
  kernel::ScopedMutex guard(lock_);
  if (hyperz_owner_ == client) hyperz_owner_ = 0;
  if (cmask_owner_ == client) cmask_owner_ = 0;
}

uint64_t AmdRadeonInfo::hyperz_owner() const {
  kernel::ScopedMutex guard(lock_);
  return hyperz_owner_;
}

uint64_t AmdRadeonInfo::cmask_owner() const {
  kernel::ScopedMutex guard(lock_);
  return cmask_owner_;
}

CsError AmdRadeonInfo::query(ConstByteView info, IAmdRadeonUserMemory& memory, uint64_t client) {
  ByteReader reader(info);
  const uint32_t request = reader.le32();
  (void)reader.le32();
  const uint64_t pointer = reader.le64();
  if (!reader.ok() || client == 0) [[unlikely]] return CsError::Invalid;

  uint8_t answer[128] = {};
  uint64_t answer_bytes = 4;
  const auto input = [&](uint32_t* value) {
    uint8_t bytes[4] = {};
    if (!memory.copy_from_user(pointer, ByteView(bytes, 4))) return false;
    *value = uint32_t(bytes[0]) | uint32_t(bytes[1]) << 8 | uint32_t(bytes[2]) << 16 | uint32_t(bytes[3]) << 24;
    return true;
  };
  const auto put64 = [&](uint64_t value) {
    ByteWriter writer(ByteView(answer, sizeof(answer)));
    writer.le64(value);
    answer_bytes = 8;
  };
  const auto put_words = [&](ArrayView<const uint32_t> words) {
    ByteWriter writer(ByteView(answer, sizeof(answer)));
    for (uint32_t word : words) writer.le32(word);
    answer_bytes = words.size() * 4;
  };
  const bool r600 = chip_.at_least(Family::R600), cedar = chip_.at_least(Family::Cedar), cayman = chip_.at_least(Family::Cayman),
             tahiti = chip_.at_least(Family::Tahiti), bonaire = chip_.at_least(Family::Bonaire);

  switch (request) {
    case info::kDeviceId: put32(answer, chip_.device_id()); break;
    case info::kNumGbPipes: put32(answer, facts_.num_gb_pipes); break;
    case info::kNumZPipes: put32(answer, facts_.num_z_pipes); break;
    case info::kAccelWorking:
      // Cedar to Hemlock answer no (an old X driver relies on it, section 16).
      put32(answer, chip_.accel_working_query_answers_no() ? 0u : state_.accel_working() ? 1u : 0u);
      break;
    case info::kCrtcFromId: {
      uint32_t id = 0, index = 0;
      if (!input(&id)) [[unlikely]] return CsError::Fault;
      if (!state_.crtc_from_object(id, &index)) [[unlikely]] return CsError::Invalid;
      put32(answer, index);
      break;
    }
    case info::kAccelWorking2:
      if (chip_.is(Family::Hawaii)) put32(answer, state_.accel_working() ? (facts_.new_firmware ? 3u : 2u) : 0u);
      else put32(answer, state_.accel_working() ? 1u : 0u);
      break;
    case info::kTilingConfig:
      if (!r600) [[unlikely]] return CsError::Invalid;
      put32(answer, facts_.tile_config);
      break;
    case info::kWantHyperz:
    case info::kWantCmask: {
      uint32_t value = 0;
      if (!input(&value)) [[unlikely]] return CsError::Fault;
      const CsError error = grant(request == info::kWantHyperz ? &hyperz_owner_ : &cmask_owner_, &value, client);
      if (error != CsError::Ok) [[unlikely]] return error;
      put32(answer, value);
      break;
    }
    case info::kClockCrystalFreq: put32(answer, facts_.reference_clock_10khz * 10); break;
    case info::kNumBackends:
      if (!r600) [[unlikely]] return CsError::Invalid;
      put32(answer, cayman ? facts_.max_backends_per_se * facts_.max_shader_engines : facts_.max_backends);
      break;
    case info::kNumTilePipes:
      if (!r600) [[unlikely]] return CsError::Invalid;
      put32(answer, facts_.max_tile_pipes);
      break;
    case info::kFusionGartWorking: put32(answer, 1); break;
    case info::kBackendMap:
      if (!r600) [[unlikely]] return CsError::Invalid;
      put32(answer, facts_.backend_map);
      break;
    case info::kVaStart:
      if (!cayman) [[unlikely]] return CsError::Invalid;   // also how user space learns whether VM is supported
      put32(answer, static_cast<uint32_t>(vm::kReservedBytes));
      break;
    case info::kIbVmMaxSize:
      if (!cayman) [[unlikely]] return CsError::Invalid;
      put32(answer, cs::kIbVmMaxWords);
      break;
    case info::kMaxPipes:
      if (!r600) [[unlikely]] return CsError::Invalid;
      put32(answer, facts_.max_pipes);
      break;
    case info::kTimestamp:
      if (!r600) [[unlikely]] return CsError::Invalid;
      put64(state_.gpu_clock_counter());
      break;
    case info::kMaxSe:
      put32(answer, cayman ? facts_.max_shader_engines : cedar ? facts_.evergreen_num_ses : 1u);
      break;
    case info::kMaxShPerSe:
      if (!tahiti) [[unlikely]] return CsError::Invalid;
      put32(answer, facts_.max_sh_per_se);
      break;
    case info::kFastfbWorking: put32(answer, facts_.fastfb_working ? 1u : 0u); break;
    case info::kRingWorking: {
      uint32_t ring = 0;
      if (!input(&ring)) [[unlikely]] return CsError::Fault;
      bool ready = false;
      switch (ring) {
        case cs::kRingGfx:
        case cs::kRingCompute: ready = state_.ring_ready(RingIndex::Gfx); break;
        case cs::kRingDma: ready = state_.ring_ready(RingIndex::Dma0) || state_.ring_ready(RingIndex::Dma1); break;
        case cs::kRingUvd: ready = state_.ring_ready(RingIndex::Uvd); break;
        case cs::kRingVce: ready = state_.ring_ready(RingIndex::Vce1); break;
        default: return CsError::Invalid;
      }
      put32(answer, ready ? 1u : 0u);
      break;
    }
    case info::kSiTileModeArray:
      if (!tahiti) [[unlikely]] return CsError::Invalid;
      put_words(ArrayView<const uint32_t>(facts_.tile_mode_array));
      break;
    case info::kCikMacrotileModeArray:
      if (!bonaire) [[unlikely]] return CsError::Invalid;
      put_words(ArrayView<const uint32_t>(facts_.macrotile_mode_array));
      break;
    case info::kSiCpDmaCompute: put32(answer, 1); break;
    case info::kSiBackendEnabledMask:
      if (!tahiti) [[unlikely]] return CsError::Invalid;
      put32(answer, facts_.backend_enable_mask);
      break;
    case info::kMaxSclk: put32(answer, facts_.max_sclk_10khz * 10); break;
    case info::kVceFwVersion: put32(answer, facts_.vce_fw_version); break;
    case info::kVceFbVersion: put32(answer, facts_.vce_fb_version); break;
    case info::kNumBytesMoved: put64(state_.bytes_moved()); break;
    case info::kVramUsage: put64(state_.vram_usage()); break;
    case info::kGttUsage: put64(state_.gtt_usage()); break;
    case info::kActiveCuCount: put32(answer, r600 ? facts_.active_cus : 1u); break;
    case info::kCurrentGpuTemp: {
      int32_t millicelsius = 0;
      put32(answer, state_.temperature(&millicelsius) ? static_cast<uint32_t>(millicelsius) : 0u);
      break;
    }
    case info::kCurrentGpuSclk: put32(answer, state_.current_sclk_10khz() / 100); break;
    case info::kCurrentGpuMclk: put32(answer, state_.current_mclk_10khz() / 100); break;
    case info::kReadReg: {
      uint32_t offset = 0;
      if (!input(&offset)) [[unlikely]] return CsError::Fault;
      if (!read_reg_allowed(chip_, offset)) [[unlikely]] return CsError::Invalid;
      put32(answer, state_.read_register(offset));
      break;
    }
    case info::kVaUnmapWorking: put32(answer, 1); break;
    case info::kGpuResetCounter: put32(answer, state_.reset_counter()); break;
    default: return CsError::Invalid;
  }
  if (!memory.copy_to_user(pointer, ConstByteView(answer, answer_bytes))) [[unlikely]] return CsError::Fault;
  return CsError::Ok;
}

GemVaStatus gem_va_check(ConstByteView request, bool vm_enabled, GemVaRequest* out) {
  using Layout = uapi::GemVaLayout;
  if (request.size() < Layout::kStructBytes) [[unlikely]] return GemVaStatus::Invalid;
  ByteReader reader(request);
  GemVaRequest parsed;
  parsed.handle = reader.le32();
  parsed.operation = reader.le32();
  parsed.vm_id = reader.le32();
  parsed.flags = reader.le32();
  parsed.offset = reader.le64();
  if (!reader.ok()) [[unlikely]] return GemVaStatus::Invalid;
  *out = parsed;
  // The order of the checks is the reference order, so the same request fails the same way.
  if (!vm_enabled) [[unlikely]] return GemVaStatus::NoVm;
  if (parsed.vm_id != 0) [[unlikely]] return GemVaStatus::Invalid;   // reserved for later use: must stay 0
  if (parsed.offset < vm::kReservedBytes) [[unlikely]] return GemVaStatus::Invalid;
  if ((parsed.flags & (uapi::kRadeonVmPageValid | uapi::kRadeonVmPageSystem)) != 0) [[unlikely]] return GemVaStatus::Invalid;
  if (parsed.operation != uapi::kRadeonVaMap && parsed.operation != uapi::kRadeonVaUnmap) [[unlikely]] return GemVaStatus::Invalid;
  return GemVaStatus::Ok;
}

int gem_va_errno(GemVaStatus status) {
  switch (status) {
    case GemVaStatus::Ok: return 0;
    case GemVaStatus::NoVm: return -25;
    case GemVaStatus::Invalid: return -22;
  }
  return -22;
}

bool gem_va_with_result(ConstByteView request, uint32_t result, ByteView out) {
  using Layout = uapi::GemVaLayout;
  if (request.size() < Layout::kStructBytes || out.size() < Layout::kStructBytes) [[unlikely]] return false;
  out.first(Layout::kStructBytes).copy_from(request.first(Layout::kStructBytes));
  ByteWriter writer(out.subview(Layout::kOperationOffset, 4));
  writer.le32(result);
  return true;
}

}  // namespace hardware::amd_radeon
