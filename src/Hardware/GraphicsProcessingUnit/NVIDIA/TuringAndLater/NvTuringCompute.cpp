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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringQmd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"

namespace hardware::nv_turing {

namespace {

using nv_memfifo::NvMemFifoPushWriter;
using Status = NvTuringQmdStatus;

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// align_up with an overflow check: false when the rounded value does not fit 64 bits.
[[nodiscard]] bool checked_align(uint64_t value, uint64_t alignment, uint64_t* out) {
  if (value > ~uint64_t{0} - (alignment - 1)) [[unlikely]] return false;
  *out = align_up(value, alignment);
  return true;
}

// The pick() of the Qmd companion: the smallest configuration that holds `wg` workgroups of `size` bytes.
uint32_t pick_shared(const NvTuringOccupancy& occupancy, uint64_t size, uint64_t wg) {
  const uint32_t highest = occupancy.shared_kib[occupancy.shared_config_count - 1];
  const uint64_t limit = uint64_t{highest} * 1024u / (size > 0 ? size : 1u);
  wg = wg < limit ? wg : limit;
  for (uint32_t i = 0; i < occupancy.shared_config_count; ++i) {
    const uint32_t s = occupancy.shared_kib[i];
    if (uint64_t{s} * 1024u >= size * wg) return s;
  }
  return highest;
}

// The checks every layout shares; the layout-specific ones follow in each builder.
Status check_common(const NvTuringDispatch& d, const NvTuringOccupancy& occupancy) {
  if (d.block[0] == 0 || d.block[1] == 0 || d.block[2] == 0) [[unlikely]] return Status::BadArgument;
  if (occupancy.shared_config_count == 0) [[unlikely]] return Status::BadArgument;
  if (uint64_t{d.shared_bytes} > occupancy.max_shared_bytes_per_workgroup()) [[unlikely]] return Status::BadArgument;
  if ((d.program_address & 0xf) != 0) [[unlikely]] return Status::Misaligned;
  for (const NvTuringQmdConstantBuffer& cb : d.constant_buffers) {
    if (!cb.valid) continue;
    if ((cb.address & 0x3f) != 0 || (cb.bytes & 0xf) != 0) [[unlikely]] return Status::Misaligned;
  }
  for (const NvTuringQmdRelease& r : d.releases) {
    if (!r.enable) continue;
    const uint64_t mask = r.one_word ? 0x3 : 0xf;
    if ((r.address & mask) != 0) [[unlikely]] return Status::Misaligned;
    if (!r.payload_64 && (r.payload >> 32) != 0) [[unlikely]] return Status::DoesNotFit;
  }
  if (d.dependent && (d.dependent_qmd & 0xff) != 0) [[unlikely]] return Status::Misaligned;
  return Status::Ok;
}

struct Common {
  uint32_t shared_bytes;      // rounded to 256
  uint32_t local_bytes;       // rounded to 16
  NvTuringSharedConfig config;
};

Status prepare(const NvTuringDispatch& d, const NvTuringOccupancy& occupancy, Common* c) {
  const Status status = check_common(d, occupancy);
  if (status != Status::Ok) [[unlikely]] return status;
  c->shared_bytes = static_cast<uint32_t>(align_up(d.shared_bytes, 0x100));
  uint64_t local = 0;
  if (!checked_align(d.local_bytes_per_thread, 16, &local) || local > 0xffffffffu) [[unlikely]] return Status::DoesNotFit;
  c->local_bytes = static_cast<uint32_t>(local);
  if (!nv_turing_shared_config(occupancy, d.block, c->shared_bytes, &c->config)) [[unlikely]] return Status::DoesNotFit;
  return Status::Ok;
}

Status build_v02_02(const NvTuringDispatch& d, const Common& c, NvTuringStructWriter& w) {
  namespace q = qmd::v02_02;
  for (const NvTuringQmdRelease& r : d.releases) {
    if (r.enable && r.payload_64) [[unlikely]] return Status::BadArgument;   // 2.2 has 32-bit payloads only
  }
  if (d.dependent && d.dependent_action != NvTuringDependentAction::Launch) [[unlikely]] return Status::BadArgument;
  if (d.dependence_counter != 0) [[unlikely]] return Status::BadArgument;
  uint64_t crs = 0;
  if (!checked_align(d.crs_bytes_per_warp, 0x200, &crs)) [[unlikely]] return Status::DoesNotFit;

  w.set(q::kQmdMajorVersion, 2);
  w.set(q::kQmdVersion, 2);
  w.set(q::kSmGlobalCachingEnable, 1);
  w.set(q::kApiVisibleCallLimit, q::api_visible_call_limit::kNoCheck);
  w.set(q::kSamplerIndex, q::sampler_index::kIndependently);
  w.set(q::kProgramAddressLower, d.program_address & 0xffffffffu);
  w.set(q::kProgramAddressUpper, d.program_address >> 32);
  w.set(q::kRegisterCountV, d.register_count);
  w.set(q::kBarrierCount, d.barrier_count);
  w.set(q::kCtaThreadDimension0, d.block[0]);
  w.set(q::kCtaThreadDimension1, d.block[1]);
  w.set(q::kCtaThreadDimension2, d.block[2]);
  w.set(q::kCtaRasterWidth, d.grid[0]);
  w.set(q::kCtaRasterHeight, d.grid[1]);
  w.set(q::kCtaRasterDepth, d.grid[2]);
  w.set(q::kSharedMemorySize, c.shared_bytes);
  w.set(q::kShaderLocalMemoryLowSize, c.local_bytes);
  w.set(q::kShaderLocalMemoryHighSize, 0);
  w.set(q::kShaderLocalMemoryCrsSize, crs);
  w.set(q::kMinSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.min_kib));
  w.set(q::kTargetSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.target_kib));
  w.set(q::kMaxSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.max_kib));
  for (uint32_t i = 0; i < 8; ++i) {
    const NvTuringQmdConstantBuffer& cb = d.constant_buffers[i];
    if (!cb.valid) continue;
    w.set(q::kConstantBufferValid, q::constant_buffer_valid::kTrue, i);
    w.set(q::kConstantBufferAddrLower, cb.address & 0xffffffffu, i);
    w.set(q::kConstantBufferAddrUpper, cb.address >> 32, i);
    w.set(q::kConstantBufferSizeShifted4, cb.bytes >> 4, i);
  }
  const StructField enable[2] = {q::kSemaphoreReleaseEnable0, q::kSemaphoreReleaseEnable1};
  const StructField lower[2] = {q::kRelease0AddressLower, q::kRelease1AddressLower};
  const StructField upper[2] = {q::kRelease0AddressUpper, q::kRelease1AddressUpper};
  const StructField size[2] = {q::kRelease0StructureSize, q::kRelease1StructureSize};
  const StructField payload[2] = {q::kRelease0Payload, q::kRelease1Payload};
  bool membar = false;
  for (uint32_t i = 0; i < 2; ++i) {
    const NvTuringQmdRelease& r = d.releases[i];
    if (!r.enable) continue;
    w.set(enable[i], 1);
    w.set(lower[i], r.address & 0xffffffffu);
    w.set(upper[i], r.address >> 32);
    w.set(size[i], r.one_word ? q::release0_structure_size::kOneWord : q::release0_structure_size::kFourWords);
    w.set(payload[i], r.payload);
    membar |= r.system_membar;
  }
  // 2.2 has one RELEASE_MEMBAR_TYPE for both releases.
  if (membar) w.set(q::kReleaseMembarType, q::release_membar_type::kFeSysmembar);
  if (d.dependent) {
    w.set(q::kDependentQmdScheduleEnable, 1);
    w.set(q::kDependentQmdType, q::dependent_qmd_type::kGrid);
    w.set(q::kDependentQmdFieldCopy, 1);
    w.set(q::kDependentQmdPointer, d.dependent_qmd >> 8);
  }
  return Status::Ok;
}

Status build_v03_00(const NvTuringDispatch& d, const Common& c, NvTuringStructWriter& w) {
  namespace q = qmd::v03_00;
  if (d.crs_bytes_per_warp != 0) [[unlikely]] return Status::BadArgument;   // no call/return stack from 3.0 on
  w.set(q::kQmdMajorVersion, 3);
  w.set(q::kQmdVersion, 0);
  w.set(q::kSmGlobalCachingEnable, 1);
  w.set(q::kApiVisibleCallLimit, q::api_visible_call_limit::kNoCheck);
  w.set(q::kSamplerIndex, q::sampler_index::kIndependently);
  w.set(q::kProgramAddressLower, d.program_address & 0xffffffffu);
  w.set(q::kProgramAddressUpper, d.program_address >> 32);
  w.set(q::kRegisterCountV, d.register_count);
  w.set(q::kBarrierCount, d.barrier_count);
  w.set(q::kCtaThreadDimension0, d.block[0]);
  w.set(q::kCtaThreadDimension1, d.block[1]);
  w.set(q::kCtaThreadDimension2, d.block[2]);
  w.set(q::kCtaRasterWidth, d.grid[0]);
  w.set(q::kCtaRasterHeight, d.grid[1]);
  w.set(q::kCtaRasterDepth, d.grid[2]);
  w.set(q::kSharedMemorySize, c.shared_bytes);
  w.set(q::kShaderLocalMemoryLowSize, c.local_bytes);
  w.set(q::kShaderLocalMemoryHighSize, 0);
  w.set(q::kMinSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.min_kib));
  w.set(q::kTargetSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.target_kib));
  w.set(q::kMaxSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.max_kib));
  w.set(q::kDependenceCounter, d.dependence_counter);
  for (uint32_t i = 0; i < 8; ++i) {
    const NvTuringQmdConstantBuffer& cb = d.constant_buffers[i];
    if (!cb.valid) continue;
    w.set(q::kConstantBufferValid, q::constant_buffer_valid::kTrue, i);
    w.set(q::kConstantBufferAddrLower, cb.address & 0xffffffffu, i);
    w.set(q::kConstantBufferAddrUpper, cb.address >> 32, i);
    w.set(q::kConstantBufferSizeShifted4, cb.bytes >> 4, i);
  }
  const StructField enable[2] = {q::kRelease0Enable, q::kRelease1Enable};
  const StructField lower[2] = {q::kRelease0AddressLower, q::kRelease1AddressLower};
  const StructField upper[2] = {q::kRelease0AddressUpper, q::kRelease1AddressUpper};
  const StructField size[2] = {q::kRelease0StructureSize, q::kRelease1StructureSize};
  const StructField membar[2] = {q::kRelease0MembarType, q::kRelease1MembarType};
  const StructField wide[2] = {q::kRelease0Payload64b, q::kRelease1Payload64b};
  const StructField payload_lo[2] = {q::kRelease0PayloadLower, q::kRelease1PayloadLower};
  const StructField payload_hi[2] = {q::kRelease0PayloadUpper, q::kRelease1PayloadUpper};
  for (uint32_t i = 0; i < 2; ++i) {
    const NvTuringQmdRelease& r = d.releases[i];
    if (!r.enable) continue;
    w.set(enable[i], 1);
    w.set(lower[i], r.address & 0xffffffffu);
    w.set(upper[i], r.address >> 32);
    w.set(size[i], r.one_word ? q::release0_structure_size::kSemaphoreOneWord : q::release0_structure_size::kSemaphoreFourWords);
    w.set(membar[i], r.system_membar ? q::release0_membar_type::kFeSysmembar : q::release0_membar_type::kFeNone);
    w.set(wide[i], r.payload_64 ? 1 : 0);
    w.set(payload_lo[i], r.payload & 0xffffffffu);
    w.set(payload_hi[i], r.payload >> 32);
  }
  if (d.dependent) {
    w.set(q::kDependentQmd0Enable, 1);
    w.set(q::kDependentQmd0Action, d.dependent_action == NvTuringDependentAction::Launch
                                       ? q::dependent_qmd0_action::kQmdInvalidateCopySchedule
                                       : q::dependent_qmd0_action::kQmdDecrementDependence);
    w.set(q::kDependentQmd0Pointer, d.dependent_qmd >> 8);
  }
  return Status::Ok;
}

Status build_v04_00(const NvTuringDispatch& d, const Common& c, NvTuringStructWriter& w) {
  namespace q = qmd::v04_00;
  if (d.crs_bytes_per_warp != 0) [[unlikely]] return Status::BadArgument;
  w.set(q::kQmdMajorVersion, 4);
  w.set(q::kQmdMinorVersion, 0);
  w.set(q::kApiVisibleCallLimit, q::api_visible_call_limit::kNoCheck);
  w.set(q::kSamplerIndex, q::sampler_index::kIndependently);
  w.set(q::kProgramAddressLower, d.program_address & 0xffffffffu);
  w.set(q::kProgramAddressUpper, d.program_address >> 32);
  w.set(q::kRegisterCount, d.register_count);
  w.set(q::kBarrierCount, d.barrier_count);
  w.set(q::kCtaThreadDimension0, d.block[0]);
  w.set(q::kCtaThreadDimension1, d.block[1]);
  w.set(q::kCtaThreadDimension2, d.block[2]);
  w.set(q::kGridWidth, d.grid[0]);
  w.set(q::kGridHeight, d.grid[1]);
  w.set(q::kGridDepth, d.grid[2]);
  w.set(q::kSharedMemorySize, c.shared_bytes);
  w.set(q::kShaderLocalMemoryLowSize, c.local_bytes);
  w.set(q::kShaderLocalMemoryHighSize, 0);
  w.set(q::kMinSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.min_kib));
  w.set(q::kTargetSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.target_kib));
  w.set(q::kMaxSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.max_kib));
  w.set(q::kDependenceCounter, d.dependence_counter);
  for (uint32_t i = 0; i < 8; ++i) {
    const NvTuringQmdConstantBuffer& cb = d.constant_buffers[i];
    if (!cb.valid) continue;
    w.set(q::kConstantBufferValid, q::constant_buffer_valid::kTrue, i);
    w.set(q::kConstantBufferAddrLowerShifted6, (cb.address >> 6) & 0xffffffffu, i);
    w.set(q::kConstantBufferAddrUpperShifted6, cb.address >> 38, i);
    w.set(q::kConstantBufferSizeShifted4, cb.bytes >> 4, i);
  }
  const StructField lower[2] = {q::kReleaseSemaphore0AddrLower, q::kReleaseSemaphore1AddrLower};
  const StructField upper[2] = {q::kReleaseSemaphore0AddrUpper, q::kReleaseSemaphore1AddrUpper};
  const StructField payload_lo[2] = {q::kReleaseSemaphore0PayloadLower, q::kReleaseSemaphore1PayloadLower};
  const StructField payload_hi[2] = {q::kReleaseSemaphore0PayloadUpper, q::kReleaseSemaphore1PayloadUpper};
  for (uint32_t i = 0; i < 2; ++i) {
    const NvTuringQmdRelease& r = d.releases[i];
    if (!r.enable) continue;
    w.set(q::kReleaseEnable, 1, i);
    w.set(q::kReleaseStructureSize, r.one_word ? q::release_structure_size::kSemaphoreOneWord : q::release_structure_size::kSemaphoreFourWords, i);
    w.set(q::kReleaseMembarType, r.system_membar ? q::release_membar_type::kFeSysmembar : q::release_membar_type::kFeNone, i);
    w.set(q::kReleasePayload64b, r.payload_64 ? 1 : 0, i);
    w.set(lower[i], r.address & 0xffffffffu);
    w.set(upper[i], r.address >> 32);
    w.set(payload_lo[i], r.payload & 0xffffffffu);
    w.set(payload_hi[i], r.payload >> 32);
  }
  if (d.dependent) {
    w.set(q::kDependentQmdEnable, 1, 0);
    w.set(q::kDependentQmdAction, d.dependent_action == NvTuringDependentAction::Launch
                                      ? q::dependent_qmd_action::kQmdInvalidateCopySchedule
                                      : q::dependent_qmd_action::kQmdDecrementDependence, 0);
    w.set(q::kDependentQmd0Pointer, d.dependent_qmd >> 8);
  }
  return Status::Ok;
}

Status build_v05_00(const NvTuringDispatch& d, const Common& c, NvTuringStructWriter& w) {
  namespace q = qmd::v05_00;
  if (d.crs_bytes_per_warp != 0) [[unlikely]] return Status::BadArgument;
  w.set(q::kQmdMajorVersion, 5);
  w.set(q::kQmdMinorVersion, 0);
  w.set(q::kQmdType, q::qmd_type::kGridCta);
  w.set(q::kQmdGroupId, 0x1f);
  w.set(q::kApiVisibleCallLimit, q::api_visible_call_limit::kNoCheck);
  w.set(q::kSamplerIndex, q::sampler_index::kIndependently);
  w.set(q::kProgramAddressLowerShifted4, (d.program_address >> 4) & 0xffffffffu);
  w.set(q::kProgramAddressUpperShifted4, d.program_address >> 36);
  w.set(q::kRegisterCount, d.register_count);
  w.set(q::kBarrierCount, d.barrier_count);
  w.set(q::kCtaThreadDimension0, d.block[0]);
  w.set(q::kCtaThreadDimension1, d.block[1]);
  w.set(q::kCtaThreadDimension2, d.block[2]);
  w.set(q::kGridWidth, d.grid[0]);
  w.set(q::kGridHeight, d.grid[1]);
  w.set(q::kGridDepth, d.grid[2]);
  w.set(q::kSharedMemorySizeShifted7, c.shared_bytes >> 7);
  w.set(q::kShaderLocalMemoryLowSizeShifted4, c.local_bytes >> 4);
  w.set(q::kShaderLocalMemoryHighSizeShifted4, 0);
  w.set(q::kMinSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.min_kib));
  w.set(q::kTargetSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.target_kib));
  w.set(q::kMaxSmConfigSharedMemSize, nv_turing_shared_config_encode(c.config.max_kib));
  w.set(q::kDependenceCounter, d.dependence_counter);
  for (uint32_t i = 0; i < 8; ++i) {
    const NvTuringQmdConstantBuffer& cb = d.constant_buffers[i];
    if (!cb.valid) continue;
    w.set(q::kConstantBufferValid, q::constant_buffer_valid::kTrue, i);
    w.set(q::kConstantBufferAddrLowerShifted6, (cb.address >> 6) & 0xffffffffu, i);
    w.set(q::kConstantBufferAddrUpperShifted6, cb.address >> 38, i);
    w.set(q::kConstantBufferSizeShifted4, cb.bytes >> 4, i);
  }
  const StructField lower[2] = {q::kReleaseSemaphore0AddrLower, q::kReleaseSemaphore1AddrLower};
  const StructField upper[2] = {q::kReleaseSemaphore0AddrUpper, q::kReleaseSemaphore1AddrUpper};
  const StructField payload_lo[2] = {q::kReleaseSemaphore0PayloadLower, q::kReleaseSemaphore1PayloadLower};
  const StructField payload_hi[2] = {q::kReleaseSemaphore0PayloadUpper, q::kReleaseSemaphore1PayloadUpper};
  for (uint32_t i = 0; i < 2; ++i) {
    const NvTuringQmdRelease& r = d.releases[i];
    if (!r.enable) continue;
    w.set(q::kReleaseEnable, 1, i);
    w.set(q::kReleaseStructureSize, r.one_word ? q::release_structure_size::kSemaphoreOneWord : q::release_structure_size::kSemaphoreFourWords, i);
    w.set(q::kReleaseMembarType, r.system_membar ? q::release_membar_type::kFeSysmembar : q::release_membar_type::kFeNone, i);
    w.set(q::kReleasePayload64b, r.payload_64 ? 1 : 0, i);
    w.set(lower[i], r.address & 0xffffffffu);
    w.set(upper[i], r.address >> 32);
    w.set(payload_lo[i], r.payload & 0xffffffffu);
    w.set(payload_hi[i], r.payload >> 32);
  }
  if (d.dependent) {
    w.set(q::kDependentQmd0Enable, 1);
    w.set(q::kDependentQmd0Action, d.dependent_action == NvTuringDependentAction::Launch
                                       ? q::dependent_qmd0_action::kQmdInvalidateCopySchedule
                                       : q::dependent_qmd0_action::kQmdDecrementDependence);
    w.set(q::kDependentQmd0Pointer, d.dependent_qmd >> 8);
  }
  return Status::Ok;
}

bool hopper_or_later(uint16_t compute_class) { return compute_class >= 0xcbc0; }

// Appends a group of methods or nothing (NvTuringPushGroup.hpp).
using Group = NvTuringPushGroup;

[[nodiscard]] bool pair(NvMemFifoPushWriter& push, uint32_t subc, uint32_t method, uint32_t a, uint32_t b) {
  const uint32_t data[2] = {a, b};
  return push.increasing(subc, method, ArrayView<const uint32_t>(data));
}
[[nodiscard]] bool triple(NvMemFifoPushWriter& push, uint32_t subc, uint32_t method, uint32_t a, uint32_t b, uint32_t c) {
  const uint32_t data[3] = {a, b, c};
  return push.increasing(subc, method, ArrayView<const uint32_t>(data));
}

}  // namespace

Optional<NvTuringQmdVersion> nv_turing_qmd_version(uint16_t compute_class) {
  switch (compute_class) {
    case 0xc5c0: return NvTuringQmdVersion::V02_02;
    case 0xc6c0:
    case 0xc7c0:
    case 0xc9c0: return NvTuringQmdVersion::V03_00;
    case 0xcbc0: return NvTuringQmdVersion::V04_00;
    case 0xcdc0:
    case 0xcec0: return NvTuringQmdVersion::V05_00;
    default: return {};
  }
}

uint32_t nv_turing_qmd_words(NvTuringQmdVersion version) {
  switch (version) {
    case NvTuringQmdVersion::V02_02: return qmd::v02_02::kWords;
    case NvTuringQmdVersion::V03_00: return qmd::v03_00::kWords;
    case NvTuringQmdVersion::V04_00: return qmd::v04_00::kWords;
    case NvTuringQmdVersion::V05_00: return qmd::v05_00::kWords;
  }
  return 0;
}

NvTuringQmdGridOffsets nv_turing_qmd_grid_offsets(NvTuringQmdVersion version) {
  const auto bytes = [](StructField f) { return static_cast<uint32_t>(f.lo / 8u); };
  switch (version) {
    case NvTuringQmdVersion::V02_02:
      return {bytes(qmd::v02_02::kCtaRasterWidth), bytes(qmd::v02_02::kCtaRasterHeight), bytes(qmd::v02_02::kCtaRasterDepth)};
    case NvTuringQmdVersion::V03_00:
      return {bytes(qmd::v03_00::kCtaRasterWidth), bytes(qmd::v03_00::kCtaRasterHeight), bytes(qmd::v03_00::kCtaRasterDepth)};
    case NvTuringQmdVersion::V04_00:
      return {bytes(qmd::v04_00::kGridWidth), bytes(qmd::v04_00::kGridHeight), bytes(qmd::v04_00::kGridDepth)};
    case NvTuringQmdVersion::V05_00:
      return {bytes(qmd::v05_00::kGridWidth), bytes(qmd::v05_00::kGridHeight), bytes(qmd::v05_00::kGridDepth)};
  }
  return {0, 0, 0};
}

bool nv_turing_shared_config(const NvTuringOccupancy& occupancy, const uint32_t (&block)[3], uint32_t shared_bytes,
                             NvTuringSharedConfig* out) {
  if (occupancy.shared_config_count == 0 || occupancy.shared_config_count > 10) [[unlikely]] return false;
  if (block[0] == 0 || block[1] == 0 || block[2] == 0) [[unlikely]] return false;
  uint64_t threads = 0;
  if (__builtin_mul_overflow(uint64_t{block[0]} * block[1], uint64_t{block[2]}, &threads)) [[unlikely]] return false;
  const uint64_t warps = (threads + 31u) / 32u;
  const uint64_t workgroups_per_sm = occupancy.max_warps_per_sm / warps;
  out->min_kib = pick_shared(occupancy, shared_bytes, 1);
  out->target_kib = pick_shared(occupancy, shared_bytes, workgroups_per_sm);
  out->max_kib = occupancy.shared_kib[occupancy.shared_config_count - 1];
  return true;
}

bool nv_turing_local_memory(const NvTuringOccupancy& occupancy, uint32_t slm_bytes_per_thread, uint32_t crs_bytes_per_warp,
                            uint32_t tpc_count, NvTuringLocalMemory* out) {
  if (tpc_count == 0) [[unlikely]] return false;
  NvTuringLocalMemory m;
  if (!checked_align(uint64_t{slm_bytes_per_thread} * 32u + crs_bytes_per_warp, 0x200, &m.bytes_per_warp)) [[unlikely]] return false;
  uint64_t per_tpc = 0;
  if (__builtin_mul_overflow(m.bytes_per_warp, uint64_t{occupancy.max_warps_per_sm} * 2u, &per_tpc)) [[unlikely]] return false;
  if (!checked_align(per_tpc, 0x8000, &m.bytes_per_tpc)) [[unlikely]] return false;
  uint64_t total = 0;
  if (__builtin_mul_overflow(m.bytes_per_tpc, uint64_t{tpc_count}, &total)) [[unlikely]] return false;
  if (!checked_align(total, 0x20000, &m.buffer_bytes)) [[unlikely]] return false;
  *out = m;
  return true;
}

const char* nv_turing_qmd_status_name(NvTuringQmdStatus status) {
  switch (status) {
    case Status::Ok: return "ok";
    case Status::UnknownClass: return "unknown compute class";
    case Status::ShortBuffer: return "output shorter than the QMD";
    case Status::Misaligned: return "misaligned address or size";
    case Status::DoesNotFit: return "value wider than its field";
    case Status::BadArgument: return "bad argument";
  }
  return "?";
}

NvTuringQmdStatus nv_turing_build_qmd(uint16_t compute_class, const NvTuringOccupancy& occupancy, const NvTuringDispatch& dispatch,
                                      ArrayView<uint32_t> out) {
  const Optional<NvTuringQmdVersion> version = nv_turing_qmd_version(compute_class);
  if (!version.has_value()) [[unlikely]] return Status::UnknownClass;
  const uint32_t words = nv_turing_qmd_words(version.value());
  if (out.size() < words) [[unlikely]] return Status::ShortBuffer;
  ArrayView<uint32_t> qmd = out.first(words);
  for (uint32_t& word : qmd) word = 0;
  Common common{};
  Status status = prepare(dispatch, occupancy, &common);
  NvTuringStructWriter writer(qmd);
  if (status == Status::Ok) {
    switch (version.value()) {
      case NvTuringQmdVersion::V02_02: status = build_v02_02(dispatch, common, writer); break;
      case NvTuringQmdVersion::V03_00: status = build_v03_00(dispatch, common, writer); break;
      case NvTuringQmdVersion::V04_00: status = build_v04_00(dispatch, common, writer); break;
      case NvTuringQmdVersion::V05_00: status = build_v05_00(dispatch, common, writer); break;
    }
  }
  if (status == Status::Ok && !writer.ok()) [[unlikely]] status = Status::DoesNotFit;
  if (status != Status::Ok) [[unlikely]] {
    for (uint32_t& word : qmd) word = 0;
  }
  return status;
}

bool nv_turing_compute_init(NvMemFifoPushWriter& push, uint16_t compute_class, const NvTuringComputeSetup& setup) {
  namespace c = mthd::compute;
  if (!nv_turing_qmd_version(compute_class).has_value()) [[unlikely]] return false;
  if (setup.texture_header_pool != 0 && (setup.texture_header_count == 0 || setup.texture_header_count - 1 > 0x3fffffu)) [[unlikely]] return false;
  if (setup.sampler_pool != 0 && (setup.sampler_count == 0 || setup.sampler_count - 1 > 0xfffffu)) [[unlikely]] return false;
  if ((setup.texture_header_pool >> 49) != 0 || (setup.sampler_pool >> 49) != 0 || (setup.local_memory_address >> 49) != 0) [[unlikely]] {
    return false;   // the _A halves are 17 bits
  }
  if ((setup.local_memory_bytes_per_tpc >> 40) != 0) [[unlikely]] return false;   // SIZE_UPPER is 8 bits
  const uint32_t s = kNvTuringComputeSubchannel;
  Group group(push);
  bool ok = push.set_object(s, compute_class);
  const uint64_t shared_window = hopper_or_later(compute_class) ? 0x100000000ull : 0xfe000000ull;
  ok = ok && pair(push, s, c::kSetShaderSharedMemoryWindowA, static_cast<uint32_t>(shared_window >> 32), static_cast<uint32_t>(shared_window));
  ok = ok && pair(push, s, c::kSetShaderLocalMemoryWindowA, 0, 0xff000000u);
  if (setup.local_memory_address != 0) {
    ok = ok && pair(push, s, c::kSetShaderLocalMemoryA, static_cast<uint32_t>(setup.local_memory_address >> 32),
                    static_cast<uint32_t>(setup.local_memory_address));
    ok = ok && triple(push, s, c::kSetShaderLocalMemoryNonThrottledA, static_cast<uint32_t>(setup.local_memory_bytes_per_tpc >> 32),
                      static_cast<uint32_t>(setup.local_memory_bytes_per_tpc), 0xff);
  }
  if (setup.texture_header_pool != 0) {
    ok = ok && triple(push, s, c::kSetTexHeaderPoolA, static_cast<uint32_t>(setup.texture_header_pool >> 32),
                      static_cast<uint32_t>(setup.texture_header_pool), setup.texture_header_count - 1);
    ok = ok && push.method(s, c::kInvalidateTextureHeaderCacheNoWfi, c::invalidate_texture_header_cache_no_wfi::lines::kAll);
  }
  if (setup.sampler_pool != 0) {
    ok = ok && triple(push, s, c::kSetTexSamplerPoolA, static_cast<uint32_t>(setup.sampler_pool >> 32),
                      static_cast<uint32_t>(setup.sampler_pool), setup.sampler_count - 1);
    ok = ok && push.method(s, c::kInvalidateSamplerCacheNoWfi, c::invalidate_sampler_cache_no_wfi::lines::kAll);
  }
  return group.finish(ok);
}

bool nv_turing_compute_launch(NvMemFifoPushWriter& push, uint16_t compute_class, uint64_t qmd_address) {
  namespace c = mthd::compute;
  if (!nv_turing_qmd_version(compute_class).has_value()) [[unlikely]] return false;
  if ((qmd_address & 0xff) != 0 || (qmd_address >> 40) != 0) [[unlikely]] return false;
  const uint32_t s = kNvTuringComputeSubchannel;
  Group group(push);
  bool ok = push.method(s, c::kSendPcasA, static_cast<uint32_t>(qmd_address >> 8));
  if (compute_class == 0xc5c0) {
    ok = ok && push.method(s, c::kSendSignalingPcasB,
                           c::send_signaling_pcas_b::kInvalidate.place(1) | c::send_signaling_pcas_b::kSchedule.place(1));
  } else {
    ok = ok && push.method(s, c::kSendSignalingPcas2B,
                           c::send_signaling_pcas2_b::kPcasAction.place(c::send_signaling_pcas2_b::pcas_action::kInvalidateCopySchedule));
  }
  return group.finish(ok);
}

}  // namespace hardware::nv_turing
