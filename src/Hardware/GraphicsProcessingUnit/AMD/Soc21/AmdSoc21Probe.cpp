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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdSoc21Probe.hpp"

namespace hardware {

namespace {
// A register: which base address of the block (the header's _BASE_IDX) and its offset in dwords.
struct Reg {
  uint8_t segment;
  uint32_t offset;
};
// gc_11_5_0_offset.h (SDMA 6 included)
constexpr Reg kGrbmStatus{0, 0x0da4}, kGrbmStatus2{0, 0x0da2}, kCpStat{0, 0x0f40}, kCpMeCntl{1, 0x0803}, kCpMecRs64Cntl{1, 0x2904},
    kCpMesCntl{1, 0x2807}, kRlcCntl{1, 0x4c00}, kRlcStat{1, 0x4c04}, kImuCoreCtrl{1, 0x40b6}, kSdma0F32Cntl{1, 0x589a}, kSdma0Queue0RbCntl{0, 0x0080};
// mp_14_0_2_offset.h for the PSP (MP0); the SMU (MP1) mailbox of the APUs as smu_v14_0_0_ppt.c defines it (C2PMSG_90 at 0x29a of segment 0)
constexpr Reg kPspC2pmsg35{0, 0x0063}, kPspC2pmsg64{0, 0x0080}, kPspC2pmsg81{0, 0x0091}, kSmuC2pmsg90{0, 0x029a};
// mmhub_3_3_0_offset.h
constexpr Reg kFbOffset{1, 0x09d7}, kFbLocationBase{1, 0x09ec}, kFbLocationTop{1, 0x09ed}, kAgpTop{1, 0x09ee}, kAgpBottom{1, 0x09ef}, kAgpBase{1, 0x09f0};
// osssys_6_1_0_offset.h
constexpr Reg kIhRbCntl{0, 0x0080};

class Reader {
 public:
  Reader(const AmdIpDiscoveryInfo& d, IVcnRegisters& r, uint64_t bar_dwords) : d_(d), r_(r), bar_dwords_(bar_dwords) {}
  AmdSoc21Register read(uint16_t hw_id, Reg reg) {
    AmdSoc21Register out;
    const AmdIpBlock* block = d_.find(hw_id);
    if (!block || reg.segment >= block->instance.base_count) return out;
    const uint64_t dword = block->instance.base[reg.segment] + reg.offset;
    if (dword >= bar_dwords_) return out;
    out.value = r_.read(static_cast<uint32_t>(dword));
    out.read = true;
    any_ = true;
    return out;
  }
  AmdIpVersion version(uint16_t hw_id) const {
    const AmdIpBlock* block = d_.find(hw_id);
    return block ? block->version : AmdIpVersion();
  }
  bool any() const { return any_; }

 private:
  const AmdIpDiscoveryInfo& d_;
  IVcnRegisters& r_;
  uint64_t bar_dwords_;
  bool any_ = false;
};
}  // namespace

AmdSoc21State amd_soc21_probe(const AmdIpDiscoveryInfo& discovery, IVcnRegisters& registers, uint64_t bar_dwords) {
  AmdSoc21State s;
  if (!discovery.valid) [[unlikely]] return s;
  Reader r(discovery, registers, bar_dwords);
  s.gc = r.version(kAmdHwIdGc);
  s.psp = r.version(kAmdHwIdMp0);
  s.smu = r.version(kAmdHwIdMp1);
  s.sdma = r.version(kAmdHwIdSdma0);
  s.ih = r.version(kAmdHwIdOsssys);
  s.mmhub = r.version(kAmdHwIdMmhub);
  s.dcn = r.version(kAmdHwIdDmu);
  s.nbio = r.version(kAmdHwIdNbif);
  s.psp_c2pmsg_64 = r.read(kAmdHwIdMp0, kPspC2pmsg64);
  s.psp_c2pmsg_81 = r.read(kAmdHwIdMp0, kPspC2pmsg81);
  s.psp_c2pmsg_35 = r.read(kAmdHwIdMp0, kPspC2pmsg35);
  s.smu_c2pmsg_90 = r.read(kAmdHwIdMp1, kSmuC2pmsg90);
  s.fb_location_base = r.read(kAmdHwIdMmhub, kFbLocationBase);
  s.fb_location_top = r.read(kAmdHwIdMmhub, kFbLocationTop);
  s.fb_offset = r.read(kAmdHwIdMmhub, kFbOffset);
  s.agp_base = r.read(kAmdHwIdMmhub, kAgpBase);
  s.agp_bottom = r.read(kAmdHwIdMmhub, kAgpBottom);
  s.agp_top = r.read(kAmdHwIdMmhub, kAgpTop);
  s.grbm_status = r.read(kAmdHwIdGc, kGrbmStatus);
  s.grbm_status2 = r.read(kAmdHwIdGc, kGrbmStatus2);
  s.cp_stat = r.read(kAmdHwIdGc, kCpStat);
  s.cp_me_cntl = r.read(kAmdHwIdGc, kCpMeCntl);
  s.cp_mec_rs64_cntl = r.read(kAmdHwIdGc, kCpMecRs64Cntl);
  s.cp_mes_cntl = r.read(kAmdHwIdGc, kCpMesCntl);
  s.rlc_cntl = r.read(kAmdHwIdGc, kRlcCntl);
  s.rlc_stat = r.read(kAmdHwIdGc, kRlcStat);
  s.imu_core_ctrl = r.read(kAmdHwIdGc, kImuCoreCtrl);
  s.sdma0_f32_cntl = r.read(kAmdHwIdGc, kSdma0F32Cntl);
  s.sdma0_queue0_rb_cntl = r.read(kAmdHwIdGc, kSdma0Queue0RbCntl);   // (SDMA 6's registers are in the graphics block's space, as sdma_v6_0.c reads them)
  s.ih_rb_cntl = r.read(kAmdHwIdOsssys, kIhRbCntl);
  s.valid = r.any();
  return s;
}

}  // namespace hardware
