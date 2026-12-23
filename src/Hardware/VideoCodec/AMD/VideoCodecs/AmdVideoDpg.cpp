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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDpg.hpp"

namespace hardware::amd_video {

namespace {

namespace lv = reg::local::amdgpu_vcn;

// The generation constants of the register companion, named where the generated header has them.
static_assert(lv::kVcnAonSocAddress20 == 0x1F800 && lv::kVcnAonIpAddress20 == kDpgAonIpAddress && lv::kVcnVidIpAddress20 == kDpgVideoIpAddress);
static_assert(reg::local::vcn_v2_0::kVcnVidSocAddress20 == 0x1FA00 && reg::local::vcn_v2_0::kVcn1VidSocAddress30 == 0x48200 &&
              reg::local::vcn_v2_0::kVcn1AonSocAddress30 == 0x48000);
static_assert(reg::local::vcn_v4_0::kVcnVidSocAddress20 == 0x1FB00 && reg::local::vcn_v4_0::kVcn1VidSocAddress30 == 0x48300);
static_assert(reg::local::vcn_v5_0_0::kVcnVidSocAddress == 0x1FC00 && reg::local::vcn_v5_0_0::kVcnAonSocAddress == 0x1F800 &&
              reg::local::vcn_v5_0_0::kVcn1VidSocAddress == 0x48300 && reg::local::vcn_v5_0_0::kVcn1AonSocAddress == 0x48000);

constexpr DpgAddressMap kMap20{reg::local::vcn_v2_0::kVcnVidSocAddress20, reg::local::vcn_v2_0::kVcn1VidSocAddress30, lv::kVcnAonSocAddress20,
                               reg::local::vcn_v2_0::kVcn1AonSocAddress30};
constexpr DpgAddressMap kMap40{reg::local::vcn_v4_0::kVcnVidSocAddress20, reg::local::vcn_v4_0::kVcn1VidSocAddress30, lv::kVcnAonSocAddress20,
                               reg::local::vcn_v4_0::kVcn1AonSocAddress30};
constexpr DpgAddressMap kMap50{reg::local::vcn_v5_0_0::kVcnVidSocAddress, reg::local::vcn_v5_0_0::kVcn1VidSocAddress,
                               reg::local::vcn_v5_0_0::kVcnAonSocAddress, reg::local::vcn_v5_0_0::kVcn1AonSocAddress};

constexpr bool inside(uint32_t address, uint32_t start, uint32_t bytes) { return address - start < bytes; }   // unsigned: below start wraps

constexpr uint32_t internal(const DpgAddressMap& map, uint32_t address) {
  if (inside(address, map.video, kDpgVideoWindowBytes)) return (address - map.video + kDpgVideoIpAddress) >> 2;
  if (inside(address, map.aon, kDpgAonWindowBytes)) return (address - map.aon + kDpgAonIpAddress) >> 2;
  if (inside(address, map.video1, kDpgVideoWindowBytes)) return (address - map.video1 + kDpgVideoIpAddress) >> 2;
  if (inside(address, map.aon1, kDpgAonWindowBytes)) return (address - map.aon1 + kDpgAonIpAddress) >> 2;
  return address >> 2;
}
// Navi 10's VCN segment 1 starts at dword 0x7E00 (byte 0x1F800): UVD_POWER_STATUS (0x0004) lies in the always-on window and
// UVD_VCPU_CNTL (0x0258) in the video window.
static_assert(internal(kMap20, (0x7E00 + 0x0004) * 4) == 0xC004 && internal(kMap20, (0x7E00 + 0x0258) * 4) == 0x1D8);
static_assert(internal(kMap20, 0x48200 + 0x10) == 0x4 && internal(kMap20, 0x48000 + 0x10) == 0xC004 && internal(kMap20, 0x100) == 0x40);

constexpr uint32_t kFullMask = 0xFFFFFFFFu;

static_assert(reg::vcn50::kUvdDpgLmaCtl.dword == reg::vcn405::kUvdDpgLmaCtl.dword &&
              reg::vcn50::kUvdDpgLmaCtl_ReadWriteAddr.shift == reg::vcn405::kUvdDpgLmaCtl_ReadWriteAddr.shift &&
              reg::vcn403::kUvdDpgLmaCtl_ReadWrite.shift == 0 && reg::vcn50::kUvdDpgLmaCtl_ReadWrite.shift == 0);

}  // namespace

bool dpg_address_map(VcnModel model, DpgAddressMap* out) {
  switch (model) {
    case VcnModel::Vcn20:
    case VcnModel::Vcn25:
    case VcnModel::Vcn30: *out = kMap20; return true;
    case VcnModel::Vcn40:
    case VcnModel::Vcn403:   // vcn_v4_0_3.c carries the VCN 4.0 window constants (register companion)
    case VcnModel::Vcn405: *out = kMap40; return true;
    case VcnModel::Vcn50:
    case VcnModel::Vcn501:   // 5.0.1 / 5.0.2 use the VCN 5.0.0 register header and its windows (status file)
    case VcnModel::Vcn502: *out = kMap50; return true;
    default: return false;   // VCN 1.0 (absolute offsets) and None
  }
}

bool vcn_normalizes_offsets(VcnModel model) {
  return model == VcnModel::Vcn403 || model == VcnModel::Vcn501 || model == VcnModel::Vcn502;
}

uint32_t vcn_ring_register(VcnModel model, uint32_t dword, bool rrmt) {
  return vcn_normalizes_offsets(model) && !rrmt ? (dword & kAidLocalDwordMask) : dword;
}

bool vcn_rrmt_enabled(AmdVideoRegisters& regs, VcnModel model, bool* enabled) {
  if (!vcn_normalizes_offsets(model)) [[unlikely]] return false;
  // VCN_RRMT_CNTL is at dword 0x0940 of segment 1 on 4.0.3 (its header) and on 5.0.1 / 5.0.2 (driver-local in vcn_v5_0_1.c).
  static_assert(reg::vcn403::kVcnRrmtCntl.dword == reg::local::vcn_v5_0_1::kVcnRrmtCntl &&
                reg::vcn403::kVcnRrmtCntl.segment == reg::local::vcn_v5_0_1::kVcnRrmtCntlBaseIdx);
  const uint32_t value = regs.read(reg::vcn403::kVcnRrmtCntl);
  if (regs.fault() || value == 0xFFFFFFFFu) [[unlikely]] return false;   // all-ones: a powered-off or removed device, no answer
  *enabled = (value & kRrmtEnableBit) != 0;
  return true;
}

uint32_t dpg_internal_offset(const DpgAddressMap& map, uint64_t byte_offset) {
  return internal(map, static_cast<uint32_t>(byte_offset & 0xFFFFF));
}

void DpgSramRecorder::record(uint32_t offset, uint32_t value) {
  if (!fits(1)) [[unlikely]] {
    overflow_ = true;
    return;
  }
  buffer_[used_] = offset;
  buffer_[used_ + 1] = value;
  used_ += 2;
}

DpgWriter::DpgWriter(AmdVideoRegisters& regs, VcnModel model, DpgSramRecorder* sram, bool rrmt)
    : regs_(regs), model_(model), sram_(sram), normalize_(vcn_normalizes_offsets(model) && !rrmt) {
  switch (model) {
    case VcnModel::Vcn10:
      lma_ctl_ = reg::vcn10::kUvdDpgLmaCtl, lma_data_ = reg::vcn10::kUvdDpgLmaData, lma_mask_ = reg::vcn10::kUvdDpgLmaMask;
      address_field_ = reg::vcn10::kUvdDpgLmaCtl_ReadWriteAddr;
      valid_ = sram == nullptr;   // VCN 1.0 has no SRAM path
      return;
    case VcnModel::Vcn403:
      lma_ctl_ = reg::vcn403::kUvdDpgLmaCtl, lma_data_ = reg::vcn403::kUvdDpgLmaData, lma_mask_ = reg::vcn403::kUvdDpgLmaMask;
      address_field_ = reg::vcn403::kUvdDpgLmaCtl_ReadWriteAddr;   // 31:16, as on VCN 2.0 to 4.0
      break;
    case VcnModel::Vcn50:
    case VcnModel::Vcn501:
    case VcnModel::Vcn502:
      lma_ctl_ = reg::vcn50::kUvdDpgLmaCtl, lma_data_ = reg::vcn50::kUvdDpgLmaData, lma_mask_ = reg::vcn50::kUvdDpgLmaMask;
      address_field_ = reg::vcn50::kUvdDpgLmaCtl_ReadWriteAddr;    // 31:14
      break;
    case VcnModel::Vcn405:
      lma_ctl_ = reg::vcn405::kUvdDpgLmaCtl, lma_data_ = reg::vcn405::kUvdDpgLmaData, lma_mask_ = reg::vcn405::kUvdDpgLmaMask;
      address_field_ = reg::vcn405::kUvdDpgLmaCtl_ReadWriteAddr;   // 31:14 from VCN 4.0.5 on
      break;
    default:
      lma_ctl_ = reg::vcn20::kUvdDpgLmaCtl, lma_data_ = reg::vcn20::kUvdDpgLmaData, lma_mask_ = reg::vcn20::kUvdDpgLmaMask;
      address_field_ = reg::vcn20::kUvdDpgLmaCtl_ReadWriteAddr;
      break;
  }
  valid_ = dpg_address_map(model, &map_);
}

bool DpgWriter::internal_offset(reg::Reg r, uint32_t* out) const {
  uint64_t byte = 0;
  if (!valid_ || !regs_.byte_offset(r, &byte)) [[unlikely]] return false;
  // 4.0.3 / 5.0.x with RRMT off: the AID-local dword (offset & 0x1FFFF) first, then the window fold (4.1, 7.7 "with the instance's AID
  // normalization"), so that every instance records the offsets instance 0 of AID 0 would.
  if (normalize_) byte = (byte >> 2 & kAidLocalDwordMask) << 2;
  const uint32_t offset = model_ == VcnModel::Vcn10 ? static_cast<uint32_t>(byte >> 2) : dpg_internal_offset(map_, byte);
  if (offset > address_field_.mask() >> address_field_.shift) [[unlikely]] return false;
  *out = offset;
  return true;
}

void DpgWriter::write(reg::Reg r, uint32_t value) {
  uint32_t offset = 0;
  if (!internal_offset(r, &offset)) [[unlikely]] {
    fault_ = true;
    return;
  }
  if (sram_ != nullptr) {
    sram_->record(offset, value);
    return;
  }
  const uint32_t read_write = reg::vcn20::kUvdDpgLmaCtl_ReadWrite.mask();
  regs_.write(lma_data_, value);
  if (model_ == VcnModel::Vcn10) {
    regs_.write(lma_mask_, kFullMask);
    regs_.write(lma_ctl_, read_write | address_field_.place(offset) | reg::vcn10::kUvdDpgLmaCtl_SramSel.place(0));
  } else {
    regs_.write(lma_ctl_, read_write | address_field_.place(offset));   // MASK_EN 0: every write the driver makes is a full write
  }
  if (regs_.fault()) [[unlikely]] fault_ = true;
}

}  // namespace hardware::amd_video
