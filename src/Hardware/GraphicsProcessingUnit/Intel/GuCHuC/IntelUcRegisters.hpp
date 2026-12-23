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

// The registers of the GuC shim, the doorbells and TLB controls, the GSC HECI blocks and the interrupt and reset registers the GuC code uses:
// every row of the register tables in sections 5.1 to 5.4 of docs/Hardware/Intel/GuCHuC.md, with every field the document names. Generated
// from that document by generate_abi.py beside this file, so that the two cannot drift: change the document and generate again; do not edit
// this file.
//
// Offsets are bytes from the GT's MMIO base (add 0x380000 for a standalone media GT: GuCHuC.md 4). The HECI registers (kHeci*) are offsets
// from a HECI block's base (GuCHuC.md 5.3: 0x116000/0x117000 on Meteor Lake and later, ...). An indexed register is a function of its index;
// k<Name>Count is the number of instances where the document gives it (0: it does not).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::intel_uc::reg {

using Field = driver::RegisterField;

// --- 5.1 GuC shim
inline constexpr uint32_t kGucStatus = 0xC000;
inline constexpr Field kGucStatus_AuthStatus{30, 2};
inline constexpr Field kGucStatus_Mia{16, 3};
inline constexpr Field kGucStatus_Ukernel{8, 8};
inline constexpr Field kGucStatus_Bootrom{1, 7};
inline constexpr Field kGucStatus_MiaInReset{0, 1};
inline constexpr uint32_t kBootHashChk = 0xC010;
inline constexpr Field kBootHashChk_UkernelValid{31, 1};
inline constexpr uint32_t kGucHeaderInfo = 0xC014;
inline constexpr uint32_t kGucWopcmSize = 0xC050;
inline constexpr Field kGucWopcmSize_Locked{0, 1};
inline constexpr uint32_t kGucShimControl = 0xC064;
inline constexpr Field kGucShimControl_MocsIndex{24, 4};
inline constexpr Field kGucShimControl_WcEnable{21, 1};
inline constexpr Field kGucShimControl_EnableMiaClockGating{15, 1};
inline constexpr Field kGucShimControl_ReadCacheForWopcmData{10, 1};
inline constexpr Field kGucShimControl_ReadCacheForSramData{9, 1};
inline constexpr Field kGucShimControl_MsgchEnable{4, 1};
inline constexpr Field kGucShimControl_EnableMiaCaching{2, 1};
inline constexpr Field kGucShimControl_EnableReadCacheLogic{1, 1};
inline constexpr Field kGucShimControl_DisableSramInitToZeroes{0, 1};
inline constexpr uint32_t kGucShimControl2 = 0xC068;
inline constexpr Field kGucShimControl2_GscLoadsHuc{30, 1};
inline constexpr Field kGucShimControl2_GucIsPrivileged{29, 1};
inline constexpr Field kGucShimControl2_EnableDebugReg{11, 1};
constexpr uint32_t kSoftScratch(uint32_t index) { return 0xC180u + 4u * index; }
inline constexpr uint32_t kSoftScratchCount = 16;
inline constexpr uint32_t kHucKernelLoadInfo = 0xC1DC;
inline constexpr Field kHucKernelLoadInfo_HucLoadSuccessful{0, 1};
constexpr uint32_t kUosRsaScratch(uint32_t index) { return 0xC200u + 4u * index; }
inline constexpr uint32_t kUosRsaScratchCount = 64;
inline constexpr uint32_t kDmaAddr0Low = 0xC300;
inline constexpr uint32_t kDmaAddr0High = 0xC304;
inline constexpr uint32_t kDmaAddr1Low = 0xC308;
inline constexpr uint32_t kDmaAddr1High = 0xC30C;
inline constexpr uint32_t kDmaCopySize = 0xC310;
inline constexpr uint32_t kDmaCtrl = 0xC314;
inline constexpr Field kDmaCtrl_HucUkernel{9, 1};
inline constexpr Field kDmaCtrl_UosMove{4, 1};
inline constexpr Field kDmaCtrl_StartDma{0, 1};
inline constexpr uint32_t kDmaGucWopcmOffset = 0xC340;
inline constexpr Field kDmaGucWopcmOffset_HucLoadingAgent{1, 1};
inline constexpr Field kDmaGucWopcmOffset_Valid{0, 1};
inline constexpr uint32_t kGucSramStatus = 0xC398;
inline constexpr Field kGucSramStatus_SramHandling{7, 2};
inline constexpr uint32_t kGucMaxIdleCount = 0xC3E4;
inline constexpr Field kGucMaxIdleCount_IdleFlowDisable{31, 1};
inline constexpr uint32_t kGucPmtimestampLo = 0xC3E8;
inline constexpr uint32_t kGucPmtimestampHi = 0xC3EC;
inline constexpr uint32_t kGucSendInterrupt = 0xC4C8;
inline constexpr Field kGucSendInterrupt_Trigger{0, 1};
inline constexpr uint32_t kGucIntrChicken = 0xC50C;
inline constexpr Field kGucIntrChicken_DisableSignalingEngines{1, 1};
inline constexpr uint32_t kGucBcsRcsIer = 0xC550;
inline constexpr uint32_t kGucVcs2Vcs1Ier = 0xC554;
inline constexpr uint32_t kGucWdVecsIer = 0xC558;
inline constexpr uint32_t kGucPmP24cIer = 0xC55C;
inline constexpr uint32_t kGucSemIntrEnables = 0xC71C;
inline constexpr Field kGucSemIntrEnables_RouteToGuc{31, 1};
inline constexpr uint32_t kGucAratC6dis = 0xA178;
inline constexpr uint32_t kGtPmConfig = 0x13816C;
inline constexpr Field kGtPmConfig_DoorbellEnable{0, 1};
inline constexpr uint32_t kGucHostInterrupt = 0x1901F0;
inline constexpr uint32_t kMedGucHostInterrupt = 0x190304;
constexpr uint32_t kVfSwFlag(uint32_t index) { return 0x190240u + 4u * index; }
inline constexpr uint32_t kVfSwFlagCount = 4;
constexpr uint32_t kMedVfSwFlag(uint32_t index) { return 0x190310u + 4u * index; }
inline constexpr uint32_t kMedVfSwFlagCount = 4;
// --- 5.2 Doorbells and TLB
inline constexpr uint32_t kDistDbsPopulated = 0xD08;
constexpr uint32_t kDrbregl(uint32_t index) { return 0x1000u + 8u * index; }
inline constexpr uint32_t kDrbreglCount = 256;
inline constexpr Field kDrbregl_Valid{0, 1};
constexpr uint32_t kDrbregu(uint32_t index) { return 0x1004u + 8u * index; }
inline constexpr uint32_t kDrbreguCount = 0;
inline constexpr uint32_t kGtcr = 0x4274;
inline constexpr Field kGtcr_Invalidate{0, 1};
inline constexpr uint32_t kGucTlbInvCr = 0xCEE8;
inline constexpr Field kGucTlbInvCr_Invalidate{0, 1};
inline constexpr uint32_t kPvcGucTlbInvDesc0 = 0xCF7C;
inline constexpr Field kPvcGucTlbInvDesc0_Valid{0, 1};
inline constexpr uint32_t kPvcGucTlbInvDesc1 = 0xCF80;
inline constexpr Field kPvcGucTlbInvDesc1_Invalidate{6, 1};
inline constexpr uint32_t kMainGamctrlMode = 0xEF00;
inline constexpr Field kMainGamctrlMode_QueueSelect{0, 1};
// --- 5.3 GSC
inline constexpr uint32_t kHeciHCsr = 0x4;
inline constexpr Field kHeciHCsr_Ie{0, 1};
inline constexpr Field kHeciHCsr_Is{1, 1};
inline constexpr Field kHeciHCsr_Ig{2, 1};
inline constexpr Field kHeciHCsr_Rdy{3, 1};
inline constexpr Field kHeciHCsr_Rst{4, 1};
inline constexpr uint32_t kHeciFwsts1 = 0xC40;
inline constexpr Field kHeciFwsts1_CurrentState{0, 4};
inline constexpr Field kHeciFwsts1_InitComplete{9, 1};
inline constexpr uint32_t kHeciFwsts2 = 0xC48;
inline constexpr Field kHeciFwsts2_NvmAccessMode{3, 1};
inline constexpr uint32_t kHeciHGs1 = 0xC4C;
inline constexpr Field kHeciHGs1_ErPrep{0, 1};
inline constexpr uint32_t kHeciFwsts3 = 0xC60;
inline constexpr uint32_t kHeciFwsts4 = 0xC64;
inline constexpr uint32_t kHeciFwsts5 = 0xC68;
inline constexpr Field kHeciFwsts5_HucAuthDone{19, 1};
inline constexpr uint32_t kHeciFwsts6 = 0xC6C;
inline constexpr uint32_t kGsciTimerStatus = 0x11CA28;
inline constexpr uint32_t kHucStatus2 = 0xD3B0;
inline constexpr Field kHucStatus2_HucFwVerified{7, 1};
// --- 5.4 Interrupt and reset registers used
inline constexpr uint32_t kGdrst = 0x941C;
inline constexpr Field kGdrst_GrdomGuc{3, 1};
inline constexpr uint32_t kPmintrmsk = 0xA168;
inline constexpr Field kPmintrmsk_AratExpiredIntrmsk{9, 1};
inline constexpr uint32_t kMisccpctl = 0x9424;
inline constexpr Field kMisccpctl_DopClockGateGucEnable{4, 1};
constexpr uint32_t kGtIntrDw(uint32_t index) { return 0x190018u + 4u * index; }
inline constexpr uint32_t kGtIntrDwCount = 0;
inline constexpr Field kGtIntrDw_Guc{25, 1};
inline constexpr Field kGtIntrDw_Mguc{24, 1};
inline constexpr Field kGtIntrDw_Gsc{31, 1};
inline constexpr uint32_t kGucSgIntrEnable = 0x190038;
inline constexpr uint32_t kGucSgIntrMask = 0x1900E8;
inline constexpr uint32_t kGunitGscIntrEnable = 0x190044;
inline constexpr uint32_t kGunitGscIntrMask = 0x1900F4;
inline constexpr uint32_t kHeci2RsvdIntrMask = 0x1900E4;
constexpr uint32_t kIntrIdentityReg(uint32_t index) { return 0x190060u + 4u * index; }
inline constexpr uint32_t kIntrIdentityRegCount = 0;

}  // namespace hardware::intel_uc::reg
