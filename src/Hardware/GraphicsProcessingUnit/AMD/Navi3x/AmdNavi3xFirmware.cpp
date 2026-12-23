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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_navi3x {
namespace {

// `bytes` at `offset` of `file`, with no wrap-around.
[[nodiscard]] bool slice(ConstByteView file, uint64_t offset, uint64_t bytes, ConstByteView* out) {
  if (offset > file.size() || bytes > file.size() - offset) [[unlikely]] return false;
  *out = file.subview(offset, bytes);
  return true;
}

// "amdgpu/gc_11_<minor>_<revision>" or "amdgpu/sdma_6_<minor>_<revision>".
[[nodiscard]] bool versioned_prefix(StringView block, IpVersion version, FirmwareName* out) {
  out->clear();
  return out->append("amdgpu/") && out->append(block) && out->append_uint(version.major) && out->push_back('_') &&
         out->append_uint(version.minor) && out->push_back('_') && out->append_uint(version.revision);
}

[[nodiscard]] bool add_name(FirmwareNames* out, const FirmwareName& plain, FirmwareVariant variant) {
  if (out->count >= 2) [[unlikely]] return false;
  if (!amd_core::firmware_name_with_variant(plain.view(), variant, &out->names[out->count])) [[unlikely]] return false;
  ++out->count;
  return true;
}

[[nodiscard]] bool gc_name(IpVersion gc, StringView suffix, FirmwareName* out) { return versioned_prefix("gc_", gc, out) && out->append(suffix); }

}  // namespace

bool firmware_names(FirmwareEngine engine, IpVersion gc, IpVersion sdma, const FirmwareBoard& board, FirmwareVariant variant,
                    FirmwareNames* out) {
  out->count = 0;
  if (variant == FirmwareVariant::kUnknown) [[unlikely]] return false;
  if (chip_info(gc) == nullptr) [[unlikely]] return false;
  const bool navi31 = gc.base() == ip_version(11, 0, 0);
  const bool kicker = board.device == 0x744B && board.revision == 0x00;
  FirmwareName name;
  switch (engine) {
    case FirmwareEngine::kPfp: return gc_name(gc, "_pfp.bin", &name) && add_name(out, name, variant);
    case FirmwareEngine::kMe: return gc_name(gc, "_me.bin", &name) && add_name(out, name, variant);
    case FirmwareEngine::kMec: return gc_name(gc, "_mec.bin", &name) && add_name(out, name, variant);
    case FirmwareEngine::kRlc: {
      StringView suffix = "_rlc.bin";
      if (navi31 && board.device == 0x744C && board.revision == 0xCE) suffix = "_rlc_1.bin";
      if (navi31 && kicker) suffix = "_rlc_kicker.bin";
      return gc_name(gc, suffix, &name) && add_name(out, name, variant);
    }
    case FirmwareEngine::kImu:
      return gc_name(gc, navi31 && kicker ? StringView("_imu_kicker.bin") : StringView("_imu.bin"), &name) && add_name(out, name, variant);
    case FirmwareEngine::kMesScheduler: {
      FirmwareName fallback;
      return gc_name(gc, "_mes_2.bin", &name) && gc_name(gc, "_mes.bin", &fallback) && add_name(out, name, variant) &&
             add_name(out, fallback, variant);
    }
    case FirmwareEngine::kMesKiq: return gc_name(gc, "_mes1.bin", &name) && add_name(out, name, variant);
    case FirmwareEngine::kToc:
      if (!navi31) return false;   // the only GC 11 TOC in the firmware list
      return gc_name(gc, "_toc.bin", &name) && add_name(out, name, variant);
    case FirmwareEngine::kSdma:
      if (sdma.major != 6) [[unlikely]] return false;
      return versioned_prefix("sdma_", sdma, &name) && name.append(".bin") && add_name(out, name, variant);
  }
  return false;
}

bool imu_file_optional(const ChipInfo& chip, bool psp_loads) { return chip.apu && psp_loads; }

HeaderError cp_architecture(ConstByteView pfp_file, CpArchitecture* out) {
  amd_fw::CommonHeader header;
  const HeaderError error = amd_fw::parse_common(pfp_file, &header, nullptr);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (header.header_major == 2 && header.header_minor == 0) {
    *out = CpArchitecture::kRs64;
    return HeaderError::None;
  }
  if (header.header_major == 1 && header.header_minor == 0) {
    *out = CpArchitecture::kF32;
    return HeaderError::None;
  }
  return HeaderError::BadVersion;
}

HeaderError parse_imu_v1(ConstByteView file, ImuV1* out) {
  ImuV1 result;
  const HeaderError error = amd_fw::parse_common(file, &result.header, nullptr);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (result.header.header_major != 1) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader(file.subview(amd_fw::kCommonHeaderBytes));
  const uint32_t iram_bytes = reader.le32();
  result.iram_offset_field = reader.le32();
  const uint32_t dram_bytes = reader.le32();
  result.dram_offset_field = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  if ((iram_bytes & 3) != 0 || (dram_bytes & 3) != 0) [[unlikely]] return HeaderError::BadOffset;
  const uint64_t start = result.header.ucode_array_offset_bytes;
  if (!slice(file, start, iram_bytes, &result.iram)) [[unlikely]] return HeaderError::BadOffset;
  if (!slice(file, start + iram_bytes, dram_bytes, &result.dram)) [[unlikely]] return HeaderError::BadOffset;
  *out = result;
  return HeaderError::None;
}

HeaderError parse_sdma_v2(ConstByteView file, SdmaV2* out) {
  SdmaV2 result;
  const HeaderError error = amd_fw::parse_common(file, &result.header, nullptr);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (result.header.header_major != 2) [[unlikely]] return HeaderError::BadVersion;
  ByteReader reader(file.subview(amd_fw::kCommonHeaderBytes));
  result.feature_version = reader.le32();
  const uint32_t ctx_bytes = reader.le32();
  const uint32_t ctx_jt_offset = reader.le32();
  const uint32_t ctx_jt_size = reader.le32();
  const uint32_t ctl_offset = reader.le32();
  const uint32_t ctl_bytes = reader.le32();
  const uint32_t ctl_jt_offset = reader.le32();
  const uint32_t ctl_jt_size = reader.le32();
  if (!reader.ok()) [[unlikely]] return HeaderError::Truncated;
  const uint64_t start = result.header.ucode_array_offset_bytes;
  if (!slice(file, start, ctx_bytes, &result.context_thread)) [[unlikely]] return HeaderError::BadOffset;
  if (!slice(file, ctl_offset, ctl_bytes, &result.control_thread)) [[unlikely]] return HeaderError::BadOffset;
  // The direct load writes (jt offset + jt size) / 4 dwords; 64-bit sums cannot wrap.
  const uint64_t ctx_direct = (uint64_t{ctx_jt_offset} + ctx_jt_size) / 4 * 4;
  const uint64_t ctl_direct = (uint64_t{ctl_jt_offset} + ctl_jt_size) / 4 * 4;
  if (!slice(file, start, ctx_direct, &result.context_direct)) [[unlikely]] return HeaderError::BadOffset;
  if (!slice(file, ctl_offset, ctl_direct, &result.control_direct)) [[unlikely]] return HeaderError::BadOffset;
  *out = result;
  return HeaderError::None;
}

namespace {

// A (size, offset) pair from the file start; `dwords` requires a whole number of dwords.
[[nodiscard]] bool rlc_part(ConstByteView file, uint32_t bytes, uint32_t offset, bool dwords, ConstByteView* out) {
  if (dwords && (bytes & 3) != 0) [[unlikely]] return false;
  if (bytes == 0) {
    *out = ConstByteView();
    return true;
  }
  return slice(file, offset, bytes, out);
}

}  // namespace

HeaderError parse_rlc_v2(ConstByteView file, RlcV2* out) {
  RlcV2 r;
  ConstByteView payload;
  const HeaderError error = amd_fw::parse_common(file, &r.header, &payload);
  if (error != HeaderError::None) [[unlikely]] return error;
  if (r.header.header_major != 2 || r.header.header_minor > 4) [[unlikely]] return HeaderError::BadVersion;
  if ((payload.size() & 3) != 0) [[unlikely]] return HeaderError::BadOffset;
  r.minor = r.header.header_minor;
  r.rlc_g = payload;
  ConstByteView words;
  if (!slice(file, amd_fw::kCommonHeaderBytes, uint64_t{kRlcV2HeaderWords[r.minor]} * 4, &words)) [[unlikely]] return HeaderError::Truncated;
  ByteReader h(words);
  r.feature_version = h.le32();
  r.jt_offset = h.le32();
  r.jt_size = h.le32();
  r.save_and_restore_offset = h.le32();
  r.clear_state_descriptor_offset = h.le32();
  r.avail_scratch_ram_locations = h.le32();
  r.reg_restore_list_size = h.le32();
  r.reg_list_format_start = h.le32();
  r.reg_list_format_separate_start = h.le32();
  r.starting_offsets_start = h.le32();
  ConstByteView* const arrays[4] = {&r.reg_list_format, &r.reg_list, &r.reg_list_format_separate, &r.reg_list_separate};
  for (ConstByteView* target : arrays) {
    const uint32_t bytes = h.le32(), offset = h.le32();
    if (!rlc_part(file, bytes, offset, true, target)) [[unlikely]] return HeaderError::BadOffset;
  }
  if (r.minor >= 1) {
    r.reg_list_format_direct_reg_list_length = h.le32();
    RlcV2::Part* const parts[3] = {&r.restore_list_cntl, &r.restore_list_gpm, &r.restore_list_srm};
    for (RlcV2::Part* part : parts) {
      part->version = h.le32();
      part->feature_version = h.le32();
      const uint32_t bytes = h.le32(), offset = h.le32();
      if (!rlc_part(file, bytes, offset, false, &part->bytes)) [[unlikely]] return HeaderError::BadOffset;
    }
  }
  if (r.minor >= 2) {
    const uint32_t iram_bytes = h.le32(), iram_offset = h.le32(), dram_bytes = h.le32(), dram_offset = h.le32();
    if (!rlc_part(file, iram_bytes, iram_offset, true, &r.iram) || !rlc_part(file, dram_bytes, dram_offset, true, &r.dram)) [[unlikely]]
      return HeaderError::BadOffset;
  }
  if (r.minor >= 3) {
    RlcV2::Part* const parts[2] = {&r.rlcp, &r.rlcv};
    for (RlcV2::Part* part : parts) {
      part->version = h.le32();
      part->feature_version = h.le32();
      const uint32_t bytes = h.le32(), offset = h.le32();
      if (!rlc_part(file, bytes, offset, true, &part->bytes)) [[unlikely]] return HeaderError::BadOffset;
    }
  }
  if (r.minor >= 4) {
    ConstByteView* const taps[5] = {&r.global_tap_delays, &r.se_tap_delays[0], &r.se_tap_delays[1], &r.se_tap_delays[2], &r.se_tap_delays[3]};
    for (ConstByteView* tap : taps) {
      const uint32_t bytes = h.le32(), offset = h.le32();
      if (!rlc_part(file, bytes, offset, false, tap)) [[unlikely]] return HeaderError::BadOffset;
    }
  }
  if (!h.ok()) [[unlikely]] return HeaderError::Truncated;
  *out = r;
  return HeaderError::None;
}

bool mes_file_version(ConstByteView file, uint32_t* out) {
  ConstByteView word;
  if (!slice(file, kMesFileVersionOffset, 4, &word)) [[unlikely]] return false;
  ByteReader reader(word);
  *out = reader.le32() & 0xFFF;
  return true;
}

}  // namespace hardware::amd_navi3x
