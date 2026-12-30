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

#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Rlc.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_gfx9 {

using namespace reg::gc;

namespace {

constexpr uint32_t kPowerGatingJumpTable = kPgGfx | kPgCp | kPgRlcSmuHandshake;   // 7.7 step 6

// Dword `index` of a view that holds a whole number of dwords (checked by the parsers); 0 past the end.
uint32_t word_at(ConstByteView words, uint64_t index) {
  ConstByteView bytes;
  if (index >= words.size() / 4 || !words.try_subview(index * 4, 4, &bytes)) [[unlikely]] return 0;
  ByteReader in(bytes);
  return in.le32();
}

// A section [offset, offset + size) of `file`, a whole number of dwords. False when it does not fit.
bool dword_section(ConstByteView file, uint32_t offset, uint32_t size, ConstByteView* out) {
  if ((size & 3) != 0 || (offset & 3) != 0 || offset > file.size() || size > file.size() - offset) [[unlikely]] return false;
  *out = file.subview(offset, size);
  return true;
}

RlcStatus from_gc(GcStatus status) {
  switch (status) {
    case GcStatus::kOk: return RlcStatus::kOk;
    case GcStatus::kRlcRefused: return RlcStatus::kRlcRefused;
    case GcStatus::kBadRegister: return RlcStatus::kBadRegister;
    case GcStatus::kTimeout: return RlcStatus::kTimeout;
    case GcStatus::kBadArgument: break;
  }
  return RlcStatus::kBadArgument;
}

// 7.7 step 5: the save/restore list is loaded on GC 9.2.1 (Vega 12) and Raven2.
bool loads_save_restore_list(Chip chip) { return chip == Chip::kVega12 || chip == Chip::kRaven2; }

}  // namespace

FirmwareImageError parse_gfx_firmware(ConstByteView file, GfxFirmware* out) {
  amd_core::CommonFirmwareHeader common;
  const FirmwareImageError error = amd_core::parse_common_header(file, &common);
  if (error != FirmwareImageError::kNone) [[unlikely]] return error;
  if (common.header_major != 1 || common.header_size_bytes < kGfxHeaderV1Bytes) [[unlikely]] return FirmwareImageError::kBadHeader;
  GfxFirmware f;
  f.version = common.ucode_version;
  ByteReader in(file);
  in.seek(amd_core::kCommonHeaderBytes);
  f.feature_version = in.le32();
  f.jt_offset = in.le32();
  f.jt_size = in.le32();
  if (!in.ok()) [[unlikely]] return FirmwareImageError::kTruncated;
  if (!dword_section(file, common.ucode_array_offset_bytes, common.ucode_size_bytes, &f.ucode) || f.ucode.empty()) [[unlikely]] {
    return FirmwareImageError::kBadSection;
  }
  if (f.jt_offset > f.words() || f.jt_size > f.words() - f.jt_offset) [[unlikely]] return FirmwareImageError::kBadSection;
  *out = f;
  return FirmwareImageError::kNone;
}

FirmwareImageError parse_rlc_firmware(ConstByteView file, RlcFirmware* out) {
  amd_core::CommonFirmwareHeader common;
  const FirmwareImageError error = amd_core::parse_common_header(file, &common);
  if (error != FirmwareImageError::kNone) [[unlikely]] return error;
  const uint32_t needed = common.header_minor >= 1 ? kRlcHeaderV21Bytes : kRlcHeaderV20Bytes;
  if (common.header_major != 2 || common.header_size_bytes < needed) [[unlikely]] return FirmwareImageError::kBadHeader;
  RlcFirmware f;
  f.version = common.ucode_version;
  f.header_minor = common.header_minor;
  ByteReader in(file);
  in.seek(amd_core::kCommonHeaderBytes);
  f.feature_version = in.le32();
  in.skip(5 * 4);   // jt_offset, jt_size, save_and_restore_offset, clear_state_descriptor_offset, avail_scratch_ram_locations
  f.reg_restore_list_size = in.le32();
  f.reg_list_format_start = in.le32();
  in.skip(4);       // reg_list_format_separate_start
  f.starting_offsets_start = in.le32();
  const uint32_t format_bytes = in.le32();
  const uint32_t format_offset = in.le32();
  const uint32_t list_bytes = in.le32();
  const uint32_t list_offset = in.le32();
  in.skip(4 * 4);   // the separate lists (not used by GFX9)
  if (f.v2_1()) f.direct_reg_list_length = in.le32();
  uint32_t lists[3][4] = {};   // {version, feature version, size, offset} of CNTL, GPM, SRM
  const bool has_lists = f.v2_1() && common.header_size_bytes >= kRlcHeaderV21ListsBytes;
  if (has_lists) {
    for (auto& list : lists) {
      for (uint32_t& field : list) field = in.le32();
    }
  }
  if (!in.ok()) [[unlikely]] return FirmwareImageError::kTruncated;
  ConstByteView* const list_views[3] = {&f.restore_list_cntl, &f.restore_list_gpm, &f.restore_list_srm};
  for (uint32_t k = 0; k < 3 && has_lists; ++k) {
    const uint32_t size = lists[k][2], offset = lists[k][3];
    if (size == 0) continue;
    if (offset > file.size() || size > file.size() - offset) [[unlikely]] return FirmwareImageError::kBadSection;
    *list_views[k] = file.subview(offset, size);
    f.restore_list_version[k] = lists[k][0];
  }
  if (!dword_section(file, common.ucode_array_offset_bytes, common.ucode_size_bytes, &f.ucode) || f.ucode.empty() ||
      !dword_section(file, format_offset, format_bytes, &f.reg_list_format) || !dword_section(file, list_offset, list_bytes, &f.reg_list) ||
      (list_bytes & 7) != 0 || f.direct_reg_list_length > format_bytes / 4) [[unlikely]] {
    return FirmwareImageError::kBadSection;
  }
  *out = f;
  return FirmwareImageError::kNone;
}

bool plan_save_restore(const RlcFirmware& firmware, SaveRestorePlan* out) {
  SaveRestorePlan plan;
  const uint64_t words = firmware.reg_list_format.size() / 4;
  uint64_t i = firmware.direct_reg_list_length;
  while (i < words) {
    if (plan.start_count == kRlcStartOffsets) [[unlikely]] return false;
    plan.start_offsets[plan.start_count++] = static_cast<uint32_t>(i);
    for (;;) {
      if (i >= words) [[unlikely]] return false;   // a block without its marker
      if (word_at(firmware.reg_list_format, i) == kRlcFormatMarker) break;
      if (words - i < 3) [[unlikely]] return false;   // a triple cut short
      const uint32_t r = word_at(firmware.reg_list_format, i + 2);
      bool known = false;
      for (uint32_t k = 0; k < plan.indirect_count; ++k) known |= plan.indirect[k] == r;
      if (!known) {
        if (plan.indirect_count == kRlcMaxIndirectRegisters) [[unlikely]] return false;
        plan.indirect[plan.indirect_count++] = r;
      }
      i += 3;
    }
    ++i;   // past the marker
  }
  *out = plan;
  return true;
}

RlcStatus AmdGfx9Rlc::load_save_restore_list(const RlcFirmware& firmware) {
  if (gc_.virtual_function()) [[unlikely]] return RlcStatus::kBadArgument;
  SaveRestorePlan plan;
  if (!plan_save_restore(firmware, &plan)) [[unlikely]] return RlcStatus::kBadFirmware;
  // Step 2: the restore list into the ARAM.
  gc_.update(kRlcSrmCntl, kRlcSrmCntl_AutoIncrAddr.mask(), kRlcSrmCntl_AutoIncrAddr.mask());
  gc_.write(kRlcSrmAramAddr, 0);
  const uint64_t list_words = firmware.reg_list.size() / 4;
  for (uint64_t k = 0; k < list_words; ++k) gc_.write(kRlcSrmAramData, word_at(firmware.reg_list, k));
  // Step 3: the format list, the indirect registers replaced by their index.
  gc_.write(kRlcGpmScratchAddr, firmware.reg_list_format_start);
  const uint64_t words = firmware.reg_list_format.size() / 4;
  for (uint64_t k = 0; k < firmware.direct_reg_list_length; ++k) gc_.write(kRlcGpmScratchData, word_at(firmware.reg_list_format, k));
  for (uint64_t k = firmware.direct_reg_list_length; k < words; ++k) {
    const uint32_t word = word_at(firmware.reg_list_format, k);
    if (word == kRlcFormatMarker) {
      gc_.write(kRlcGpmScratchData, word);
      continue;
    }
    // plan_save_restore checked that a whole triple is here and that its register is in the plan.
    gc_.write(kRlcGpmScratchData, word);
    gc_.write(kRlcGpmScratchData, word_at(firmware.reg_list_format, k + 1));
    const uint32_t r = word_at(firmware.reg_list_format, k + 2);
    uint32_t index = 0;
    for (uint32_t n = 0; n < plan.indirect_count; ++n) index = plan.indirect[n] == r ? n : index;
    gc_.write(kRlcGpmScratchData, index);
    k += 2;
  }
  // Step 4: the list size in register / value pairs.
  gc_.write(kRlcGpmScratchAddr, firmware.reg_restore_list_size);
  gc_.write(kRlcGpmScratchData, static_cast<uint32_t>(list_words / 2));
  // Step 5: the 10 start offsets (unused ones 0).
  gc_.write(kRlcGpmScratchAddr, firmware.starting_offsets_start);
  for (uint32_t offset : plan.start_offsets) gc_.write(kRlcGpmScratchData, offset);
  // Step 6.
  static constexpr reg::Reg kAddr[kRlcMaxIndirectRegisters] = {kRlcSrmIndexCntlAddr0, kRlcSrmIndexCntlAddr1, kRlcSrmIndexCntlAddr2,
                                                                kRlcSrmIndexCntlAddr3, kRlcSrmIndexCntlAddr4, kRlcSrmIndexCntlAddr5,
                                                                kRlcSrmIndexCntlAddr6, kRlcSrmIndexCntlAddr7};
  static constexpr reg::Reg kData[kRlcMaxIndirectRegisters] = {kRlcSrmIndexCntlData0, kRlcSrmIndexCntlData1, kRlcSrmIndexCntlData2,
                                                                kRlcSrmIndexCntlData3, kRlcSrmIndexCntlData4, kRlcSrmIndexCntlData5,
                                                                kRlcSrmIndexCntlData6, kRlcSrmIndexCntlData7};
  for (uint32_t n = 0; n < plan.indirect_count; ++n) {
    gc_.write(kAddr[n], plan.indirect[n] & 0x3FFFFu);
    gc_.write(kData[n], plan.indirect[n] >> 20);
  }
  return RlcStatus::kOk;
}

void AmdGfx9Rlc::enable_save_restore_machine() {
  gc_.update(kRlcSrmCntl, kRlcSrmCntl_SrmEnable.mask(), kRlcSrmCntl_SrmEnable.mask());
}

void AmdGfx9Rlc::write_ucode(reg::Reg address_reg, reg::Reg data_reg, uint32_t start, ConstByteView words, uint32_t version) {
  gc_.write(address_reg, start);
  const uint64_t count = words.size() / 4;
  for (uint64_t k = 0; k < count; ++k) gc_.write(data_reg, word_at(words, k));
  gc_.write(address_reg, version);
}

RlcStatus AmdGfx9Rlc::load_rlc_microcode(const RlcFirmware& firmware) {
  if (gc_.virtual_function() || firmware.ucode.empty() || (firmware.ucode.size() & 3) != 0) [[unlikely]] return RlcStatus::kBadArgument;
  write_ucode(kRlcGpmUcodeAddr, kRlcGpmUcodeData, kRlcUcodeLoadAddress, firmware.ucode, firmware.version);
  return RlcStatus::kOk;
}

RlcStatus AmdGfx9Rlc::load_gfx_microcode(const GfxFirmware& pfp, const GfxFirmware& ce, const GfxFirmware& me) {
  if (gc_.virtual_function() || !chip_info(gc_.chip()).graphics) [[unlikely]] return RlcStatus::kBadArgument;
  const GfxFirmware* const files[] = {&pfp, &ce, &me};
  for (const GfxFirmware* f : files) {
    if (f->ucode.empty() || (f->ucode.size() & 3) != 0) [[unlikely]] return RlcStatus::kBadFirmware;
  }
  const GcStatus halted = gc_.cp_gfx_enable(false);
  if (halted != GcStatus::kOk) [[unlikely]] return from_gc(halted);
  write_ucode(kCpPfpUcodeAddr, kCpPfpUcodeData, 0, pfp.ucode, pfp.version);
  write_ucode(kCpCeUcodeAddr, kCpCeUcodeData, 0, ce.ucode, ce.version);
  write_ucode(kCpMeRamWaddr, kCpMeRamData, 0, me.ucode, me.version);
  return RlcStatus::kOk;
}

RlcStatus AmdGfx9Rlc::load_mec_microcode(const GfxFirmware& mec, uint64_t image_address) {
  if (gc_.virtual_function() || (image_address & (kMecImageAlignment - 1)) != 0 || (image_address >> 48) != 0) [[unlikely]] {
    return RlcStatus::kBadArgument;
  }
  if (mec.ucode.empty() || (mec.ucode.size() & 3) != 0 || mec.jt_offset > mec.words() || mec.jt_size > mec.words() - mec.jt_offset)
      [[unlikely]] {
    return RlcStatus::kBadFirmware;
  }
  const GcStatus halted = gc_.cp_compute_enable(false);
  if (halted != GcStatus::kOk) [[unlikely]] return from_gc(halted);
  gc_.write(kCpCpcIcBaseCntl, kCpCpcIcBaseCntl_Vmid.place(0) | kCpCpcIcBaseCntl_CachePolicy.place(0));
  gc_.write(kCpCpcIcBaseLo, static_cast<uint32_t>(image_address) & 0xFFFFF000u);
  gc_.write(kCpCpcIcBaseHi, static_cast<uint32_t>(image_address >> 32));
  write_ucode(kCpMecMe1UcodeAddr, kCpMecMe1UcodeData, mec.jt_offset, mec.ucode.subview(uint64_t{mec.jt_offset} * 4, uint64_t{mec.jt_size} * 4),
              mec.version);
  return RlcStatus::kOk;
}

RlcResumeResult AmdGfx9Rlc::resume(const RlcResumeParams& params) {
  RlcResumeResult result;
  const Chip chip = gc_.chip();
  // Step 1.
  if (gc_.virtual_function()) {
    result.status = from_gc(gc_.program_csb(params.csb_address, params.csb_bytes));
    return result;
  }
  // Everything that can be refused, before the first write.
  const bool lbpw_chip = static_cast<bool>(lbpw_values(chip));
  const bool jump_table = (params.pg_flags & kPowerGatingJumpTable) != 0;
  if (params.firmware == nullptr || (params.csb_address & 3) != 0 || params.csb_bytes == 0 || (lbpw_chip && params.cus == nullptr) ||
      (jump_table && ((params.cp_table_address & 0xFF) != 0 || (params.cp_table_address >> 40) != 0))) [[unlikely]] {
    result.status = RlcStatus::kBadArgument;
    return result;
  }
  const RlcFirmware& firmware = *params.firmware;
  const bool srm_list = firmware.v2_1() && loads_save_restore_list(chip);
  SaveRestorePlan plan;
  if ((srm_list && !plan_save_restore(firmware, &plan)) || (!params.psp_loaded && (firmware.ucode.empty() || (firmware.ucode.size() & 3) != 0)))
      [[unlikely]] {
    result.status = RlcStatus::kBadFirmware;
    return result;
  }
  // Step 2 (a serdes timeout is reported, not fatal), step 3.
  result.serdes_timeout = gc_.rlc_stop(params.config) == GcStatus::kTimeout;
  gc_.write(kRlcCgcgCglsCtrl, 0);
  // Step 4.
  GcStatus status = gc_.program_csb(params.csb_address, params.csb_bytes);
  if (status != GcStatus::kOk) [[unlikely]] {
    result.status = from_gc(status);
    return result;
  }
  // Step 5.
  if (firmware.v2_1()) {
    if (srm_list) {
      const RlcStatus loaded = load_save_restore_list(firmware);
      if (loaded != RlcStatus::kOk) [[unlikely]] {
        result.status = loaded;
        return result;
      }
    }
    enable_save_restore_machine();
  }
  // Step 6.
  status = power_.init_power_gating(params.pg_flags, params.cp_table_address);
  if (status != GcStatus::kOk) [[unlikely]] {
    result.status = from_gc(status);
    return result;
  }
  // Step 7.
  if (!params.psp_loaded) {
    const RlcStatus loaded = load_rlc_microcode(firmware);
    if (loaded != RlcStatus::kOk) [[unlikely]] {
      result.status = loaded;
      return result;
    }
  }
  // Step 8.
  if (lbpw_chip) {
    status = power_.init_lbpw(params.config, *params.cus);
    if (status != GcStatus::kOk) [[unlikely]] {
      result.status = from_gc(status);
      return result;
    }
    const bool apu_default = chip_info(chip).apu;   // GC 9.1.0 / 9.2.2 on by default, GC 9.4.0 only when asked
    power_.enable_lbpw(params.lbpw == LbpwOption::kOn || (params.lbpw == LbpwOption::kDefault && apu_default));
  }
  // Step 9.
  gc_.update(kRlcSpmMcCntl, kRlcSpmMcCntl_RlcSpmVmid.mask(), kRlcSpmMcCntl_RlcSpmVmid.place(kRlcSpmVmid));
  // Step 10.
  gc_.rlc_start(!chip_info(chip).apu);
  if (params.debug_rlc) result.debug_rlc_build = gc_.program_rlc_debug_build();
  return result;
}

}  // namespace hardware::amd_gfx9
