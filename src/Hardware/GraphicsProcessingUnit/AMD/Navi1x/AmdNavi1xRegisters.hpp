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

// The privileged registers of Navi 10, 12, 14 and Cyan Skillfish that the kernel-side bring-up touches: every register and field of
// docs/Hardware/AMD/Navi1x.KernelRegisters.md, per IP block. Generated from that table by generate_registers.py beside this file; do
// not edit this file.
//
// Each register is its MMIO byte offset in the register BAR (BAR 5), that is 4 * (segment base + index); `kName_Field` is a field as
// {shift, bits}. Whole-register fields ([31:0]) and RESERVED fields are left out. `kSegmentBases` are the block's segment bases
// (dword indices) as the table gives them; registers of a segment above the BAR are reached through the PCIE pair.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::amd_navi1x::reg {

using Field = driver::RegisterField;

// --- Graphics core (GC 10.1: GRBM, CP, RLC, SPI/PA/VGT system registers, GFXHUB VM, SDMA 5.0)
namespace gc {
inline constexpr uint32_t kSegmentBases[] = {0x1260, 0xA000, 0x2402C00};
inline constexpr uint32_t kUsedSegments = 0x3;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kSdma0PowerCntl = 0x049E8;   // 0:0x001A
inline constexpr Field kSdma0PowerCntl_PgCntlEnable{0, 1};
inline constexpr Field kSdma0PowerCntl_ExtPgPowerOnReq{1, 1};
inline constexpr Field kSdma0PowerCntl_ExtPgPowerOffReq{2, 1};
inline constexpr Field kSdma0PowerCntl_OnOffConditionHoldTime{3, 5};
inline constexpr Field kSdma0PowerCntl_MemPowerOverride{8, 1};
inline constexpr Field kSdma0PowerCntl_MemPowerLsEn{9, 1};
inline constexpr Field kSdma0PowerCntl_MemPowerDsEn{10, 1};
inline constexpr Field kSdma0PowerCntl_MemPowerSdEn{11, 1};
inline constexpr Field kSdma0PowerCntl_MemPowerDelay{12, 10};
inline constexpr Field kSdma0PowerCntl_OnOffStatusDurationTime{26, 6};
inline constexpr uint32_t kSdma0ClkCtrl = 0x049EC;   // 0:0x001B
inline constexpr Field kSdma0ClkCtrl_OnDelay{0, 4};
inline constexpr Field kSdma0ClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kSdma0ClkCtrl_Utcl1ForceInvRetFifoFullEn{23, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride7{24, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride6{25, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride5{26, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride4{27, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride3{28, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride2{29, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride1{30, 1};
inline constexpr Field kSdma0ClkCtrl_SoftOverride0{31, 1};
inline constexpr uint32_t kSdma0Cntl = 0x049F0;   // 0:0x001C
inline constexpr Field kSdma0Cntl_TrapEnable{0, 1};
inline constexpr Field kSdma0Cntl_UtcL1Enable{1, 1};
inline constexpr Field kSdma0Cntl_SemWaitIntEnable{2, 1};
inline constexpr Field kSdma0Cntl_DataSwapEnable{3, 1};
inline constexpr Field kSdma0Cntl_FenceSwapEnable{4, 1};
inline constexpr Field kSdma0Cntl_MidcmdPreemptEnable{5, 1};
inline constexpr Field kSdma0Cntl_PageIntEnable{7, 1};
inline constexpr Field kSdma0Cntl_ChPerfcntEnable{16, 1};
inline constexpr Field kSdma0Cntl_MidcmdWorldswitchEnable{17, 1};
inline constexpr Field kSdma0Cntl_AutoCtxswEnable{18, 1};
inline constexpr Field kSdma0Cntl_CtxemptyIntEnable{28, 1};
inline constexpr Field kSdma0Cntl_FrozenIntEnable{29, 1};
inline constexpr Field kSdma0Cntl_IbPreemptIntEnable{30, 1};
inline constexpr uint32_t kSdma0ChickenBits = 0x049F4;   // 0:0x001D
inline constexpr Field kSdma0ChickenBits_CopyEfficiencyEnable{0, 1};
inline constexpr Field kSdma0ChickenBits_StallOnTransFullEnable{1, 1};
inline constexpr Field kSdma0ChickenBits_StallOnNoFreeDataBufferEnable{2, 1};
inline constexpr Field kSdma0ChickenBits_WriteBurstLength{8, 2};
inline constexpr Field kSdma0ChickenBits_WriteBurstWaitCycle{10, 3};
inline constexpr Field kSdma0ChickenBits_CopyOverlapEnable{16, 1};
inline constexpr Field kSdma0ChickenBits_RawCheckEnable{17, 1};
inline constexpr Field kSdma0ChickenBits_T2l256bEnable{18, 1};
inline constexpr Field kSdma0ChickenBits_GcrFgcgEnable{19, 1};
inline constexpr Field kSdma0ChickenBits_SrbmPollRetrying{20, 1};
inline constexpr Field kSdma0ChickenBits_ChFgcgEnable{21, 1};
inline constexpr Field kSdma0ChickenBits_CgStatusOutput{23, 1};
inline constexpr Field kSdma0ChickenBits_Utcl1FgcgEnable{24, 1};
inline constexpr Field kSdma0ChickenBits_TimeBasedQos{25, 1};
inline constexpr Field kSdma0ChickenBits_CeAfifoWatermark{26, 2};
inline constexpr Field kSdma0ChickenBits_CeDfifoWatermark{28, 2};
inline constexpr Field kSdma0ChickenBits_CeLfifoWatermark{30, 2};
inline constexpr uint32_t kSdma0GbAddrConfig = 0x049F8;   // 0:0x001E
inline constexpr Field kSdma0GbAddrConfig_NumPipes{0, 3};
inline constexpr Field kSdma0GbAddrConfig_PipeInterleaveSize{3, 3};
inline constexpr Field kSdma0GbAddrConfig_MaxCompressedFrags{6, 2};
inline constexpr Field kSdma0GbAddrConfig_BankInterleaveSize{8, 3};
inline constexpr Field kSdma0GbAddrConfig_NumBanks{12, 3};
inline constexpr Field kSdma0GbAddrConfig_NumShaderEngines{19, 2};
inline constexpr uint32_t kSdma0GbAddrConfigRead = 0x049FC;   // 0:0x001F
inline constexpr Field kSdma0GbAddrConfigRead_NumPipes{0, 3};
inline constexpr Field kSdma0GbAddrConfigRead_PipeInterleaveSize{3, 3};
inline constexpr Field kSdma0GbAddrConfigRead_MaxCompressedFrags{6, 2};
inline constexpr Field kSdma0GbAddrConfigRead_BankInterleaveSize{8, 3};
inline constexpr Field kSdma0GbAddrConfigRead_NumBanks{12, 3};
inline constexpr Field kSdma0GbAddrConfigRead_NumShaderEngines{19, 2};
inline constexpr uint32_t kSdma0RbRptrFetchHi = 0x04A00;   // 0:0x0020
inline constexpr uint32_t kSdma0SemWaitFailTimerCntl = 0x04A04;   // 0:0x0021
inline constexpr uint32_t kSdma0RbRptrFetch = 0x04A08;   // 0:0x0022
inline constexpr Field kSdma0RbRptrFetch_Offset{2, 30};
inline constexpr uint32_t kSdma0StatusReg = 0x04A14;   // 0:0x0025
inline constexpr Field kSdma0StatusReg_Idle{0, 1};
inline constexpr Field kSdma0StatusReg_RegIdle{1, 1};
inline constexpr Field kSdma0StatusReg_RbEmpty{2, 1};
inline constexpr Field kSdma0StatusReg_RbFull{3, 1};
inline constexpr Field kSdma0StatusReg_RbCmdIdle{4, 1};
inline constexpr Field kSdma0StatusReg_RbCmdFull{5, 1};
inline constexpr Field kSdma0StatusReg_IbCmdIdle{6, 1};
inline constexpr Field kSdma0StatusReg_IbCmdFull{7, 1};
inline constexpr Field kSdma0StatusReg_BlockIdle{8, 1};
inline constexpr Field kSdma0StatusReg_InsideIb{9, 1};
inline constexpr Field kSdma0StatusReg_ExIdle{10, 1};
inline constexpr Field kSdma0StatusReg_ExIdlePollTimerExpire{11, 1};
inline constexpr Field kSdma0StatusReg_PacketReady{12, 1};
inline constexpr Field kSdma0StatusReg_McWrIdle{13, 1};
inline constexpr Field kSdma0StatusReg_SrbmIdle{14, 1};
inline constexpr Field kSdma0StatusReg_ContextEmpty{15, 1};
inline constexpr Field kSdma0StatusReg_DeltaRptrFull{16, 1};
inline constexpr Field kSdma0StatusReg_RbMcRreqIdle{17, 1};
inline constexpr Field kSdma0StatusReg_IbMcRreqIdle{18, 1};
inline constexpr Field kSdma0StatusReg_McRdIdle{19, 1};
inline constexpr Field kSdma0StatusReg_DeltaRptrEmpty{20, 1};
inline constexpr Field kSdma0StatusReg_McRdRetStall{21, 1};
inline constexpr Field kSdma0StatusReg_McRdNoPollIdle{22, 1};
inline constexpr Field kSdma0StatusReg_PrevCmdIdle{25, 1};
inline constexpr Field kSdma0StatusReg_SemIdle{26, 1};
inline constexpr Field kSdma0StatusReg_SemReqStall{27, 1};
inline constexpr Field kSdma0StatusReg_SemRespState{28, 2};
inline constexpr Field kSdma0StatusReg_IntIdle{30, 1};
inline constexpr Field kSdma0StatusReg_IntReqStall{31, 1};
inline constexpr uint32_t kSdma0Status1Reg = 0x04A18;   // 0:0x0026
inline constexpr Field kSdma0Status1Reg_CeWreqIdle{0, 1};
inline constexpr Field kSdma0Status1Reg_CeWrIdle{1, 1};
inline constexpr Field kSdma0Status1Reg_CeSplitIdle{2, 1};
inline constexpr Field kSdma0Status1Reg_CeRreqIdle{3, 1};
inline constexpr Field kSdma0Status1Reg_CeOutIdle{4, 1};
inline constexpr Field kSdma0Status1Reg_CeInIdle{5, 1};
inline constexpr Field kSdma0Status1Reg_CeDstIdle{6, 1};
inline constexpr Field kSdma0Status1Reg_CeCmdIdle{9, 1};
inline constexpr Field kSdma0Status1Reg_CeAfifoFull{10, 1};
inline constexpr Field kSdma0Status1Reg_CeInfoFull{13, 1};
inline constexpr Field kSdma0Status1Reg_CeInfo1Full{14, 1};
inline constexpr Field kSdma0Status1Reg_ExStart{15, 1};
inline constexpr Field kSdma0Status1Reg_CeRdStall{17, 1};
inline constexpr Field kSdma0Status1Reg_CeWrStall{18, 1};
inline constexpr uint32_t kSdma0UcodeChecksum = 0x04A24;   // 0:0x0029
inline constexpr uint32_t kSdma0F32Cntl = 0x04A28;   // 0:0x002A
inline constexpr Field kSdma0F32Cntl_Halt{0, 1};
inline constexpr Field kSdma0F32Cntl_Step{1, 1};
inline constexpr Field kSdma0F32Cntl_ChecksumClr{8, 1};
inline constexpr Field kSdma0F32Cntl_Reset{9, 1};
inline constexpr uint32_t kSdma0Freeze = 0x04A2C;   // 0:0x002B
inline constexpr Field kSdma0Freeze_Preempt{0, 1};
inline constexpr Field kSdma0Freeze_ForcePreempt{1, 1};
inline constexpr Field kSdma0Freeze_Freeze{4, 1};
inline constexpr Field kSdma0Freeze_Frozen{5, 1};
inline constexpr Field kSdma0Freeze_F32Freeze{6, 1};
inline constexpr uint32_t kSdma0Phase0Quantum = 0x04A30;   // 0:0x002C
inline constexpr Field kSdma0Phase0Quantum_Unit{0, 4};
inline constexpr Field kSdma0Phase0Quantum_Value{8, 16};
inline constexpr Field kSdma0Phase0Quantum_Prefer{30, 1};
inline constexpr uint32_t kSdma0Phase1Quantum = 0x04A34;   // 0:0x002D
inline constexpr Field kSdma0Phase1Quantum_Unit{0, 4};
inline constexpr Field kSdma0Phase1Quantum_Value{8, 16};
inline constexpr Field kSdma0Phase1Quantum_Prefer{30, 1};
inline constexpr uint32_t kSdma0Status2Reg = 0x04A60;   // 0:0x0038
inline constexpr Field kSdma0Status2Reg_Id{0, 2};
inline constexpr Field kSdma0Status2Reg_F32InstrPtr{2, 10};
inline constexpr Field kSdma0Status2Reg_CmdOp{16, 16};
inline constexpr uint32_t kSdma0Utcl1Cntl = 0x04A70;   // 0:0x003C
inline constexpr Field kSdma0Utcl1Cntl_RedoEnable{0, 1};
inline constexpr Field kSdma0Utcl1Cntl_RedoDelay{1, 5};
inline constexpr Field kSdma0Utcl1Cntl_RedoWatermk{6, 3};
inline constexpr Field kSdma0Utcl1Cntl_RespMode{9, 3};
inline constexpr Field kSdma0Utcl1Cntl_ForceInvalidation{14, 1};
inline constexpr Field kSdma0Utcl1Cntl_ForceInvreqHeavy{15, 1};
inline constexpr Field kSdma0Utcl1Cntl_InvackDelay{16, 8};
inline constexpr Field kSdma0Utcl1Cntl_Reql2Credit{24, 5};
inline constexpr Field kSdma0Utcl1Cntl_VaddrWatermk{29, 3};
inline constexpr uint32_t kSdma0Utcl1RdStatus = 0x04A78;   // 0:0x003E
inline constexpr Field kSdma0Utcl1RdStatus_RqmcRetAddrFifoEmpty{0, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RqmcRetAddrFifoFull{1, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RqmcReqFifoEmpty{2, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RqmcReqFifoFull{3, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RtpgRetBufEmpty{4, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RtpgRetBufFull{5, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RtpgVaddrFifoEmpty{6, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RtpgVaddrFifoFull{7, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RqpgRedoFifoEmpty{8, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RqpgRedoFifoFull{9, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RqpgReqpageFifoEmpty{10, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RqpgReqpageFifoFull{11, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RedoArrEmpty{12, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RedoArrFull{13, 1};
inline constexpr Field kSdma0Utcl1RdStatus_PageFault{14, 1};
inline constexpr Field kSdma0Utcl1RdStatus_PageNull{15, 1};
inline constexpr Field kSdma0Utcl1RdStatus_Reql2Idle{16, 1};
inline constexpr Field kSdma0Utcl1RdStatus_NextRdVector{17, 4};
inline constexpr Field kSdma0Utcl1RdStatus_MergeState{21, 3};
inline constexpr Field kSdma0Utcl1RdStatus_AddrRdRtr{24, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RdXnackTimeout{25, 1};
inline constexpr Field kSdma0Utcl1RdStatus_PageNullSw{26, 1};
inline constexpr Field kSdma0Utcl1RdStatus_HitCache{27, 1};
inline constexpr Field kSdma0Utcl1RdStatus_RdDccEnable{28, 1};
inline constexpr Field kSdma0Utcl1RdStatus_NackTimeoutSw{29, 1};
inline constexpr Field kSdma0Utcl1RdStatus_DccPageFault{30, 1};
inline constexpr Field kSdma0Utcl1RdStatus_DccPageNull{31, 1};
inline constexpr uint32_t kSdma0Utcl1WrStatus = 0x04A7C;   // 0:0x003F
inline constexpr Field kSdma0Utcl1WrStatus_RqmcRetAddrFifoEmpty{0, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RqmcRetAddrFifoFull{1, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RqmcReqFifoEmpty{2, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RqmcReqFifoFull{3, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RtpgRetBufEmpty{4, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RtpgRetBufFull{5, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RtpgVaddrFifoEmpty{6, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RtpgVaddrFifoFull{7, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RqpgRedoFifoEmpty{8, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RqpgRedoFifoFull{9, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RqpgReqpageFifoEmpty{10, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RqpgReqpageFifoFull{11, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RedoArrEmpty{12, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RedoArrFull{13, 1};
inline constexpr Field kSdma0Utcl1WrStatus_PageFault{14, 1};
inline constexpr Field kSdma0Utcl1WrStatus_PageNull{15, 1};
inline constexpr Field kSdma0Utcl1WrStatus_Reql2Idle{16, 1};
inline constexpr Field kSdma0Utcl1WrStatus_NextWrVector{17, 4};
inline constexpr Field kSdma0Utcl1WrStatus_MergeState{21, 3};
inline constexpr Field kSdma0Utcl1WrStatus_F32WrRtr{24, 1};
inline constexpr Field kSdma0Utcl1WrStatus_WrXnackTimeout{25, 1};
inline constexpr Field kSdma0Utcl1WrStatus_PageNullSw{26, 1};
inline constexpr Field kSdma0Utcl1WrStatus_AtomicOp{27, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RptrDataFifoEmpty{28, 1};
inline constexpr Field kSdma0Utcl1WrStatus_RptrDataFifoFull{29, 1};
inline constexpr Field kSdma0Utcl1WrStatus_WrreqDataFifoEmpty{30, 1};
inline constexpr Field kSdma0Utcl1WrStatus_WrreqDataFifoFull{31, 1};
inline constexpr uint32_t kSdma0Utcl1RdXnack0 = 0x04A8C;   // 0:0x0043
inline constexpr uint32_t kSdma0Utcl1RdXnack1 = 0x04A90;   // 0:0x0044
inline constexpr Field kSdma0Utcl1RdXnack1_XnackAddrHi{0, 4};
inline constexpr Field kSdma0Utcl1RdXnack1_XnackVmid{4, 4};
inline constexpr Field kSdma0Utcl1RdXnack1_XnackVector{8, 18};
inline constexpr Field kSdma0Utcl1RdXnack1_IsXnack{26, 2};
inline constexpr uint32_t kSdma0Utcl1WrXnack0 = 0x04A94;   // 0:0x0045
inline constexpr uint32_t kSdma0Utcl1WrXnack1 = 0x04A98;   // 0:0x0046
inline constexpr Field kSdma0Utcl1WrXnack1_XnackAddrHi{0, 4};
inline constexpr Field kSdma0Utcl1WrXnack1_XnackVmid{4, 4};
inline constexpr Field kSdma0Utcl1WrXnack1_XnackVector{8, 18};
inline constexpr Field kSdma0Utcl1WrXnack1_IsXnack{26, 2};
inline constexpr uint32_t kSdma0Utcl1Page = 0x04AA0;   // 0:0x0048
inline constexpr Field kSdma0Utcl1Page_VmHole{0, 1};
inline constexpr Field kSdma0Utcl1Page_ReqType{1, 4};
inline constexpr Field kSdma0Utcl1Page_UseMtype{6, 4};
inline constexpr Field kSdma0Utcl1Page_UsePtSnoop{10, 1};
inline constexpr Field kSdma0Utcl1Page_UseIo{11, 1};
inline constexpr Field kSdma0Utcl1Page_RdL2Policy{12, 2};
inline constexpr Field kSdma0Utcl1Page_WrL2Policy{14, 2};
inline constexpr Field kSdma0Utcl1Page_DmaPageSize{16, 6};
inline constexpr Field kSdma0Utcl1Page_UseBc{22, 1};
inline constexpr Field kSdma0Utcl1Page_AddrIsPa{23, 1};
inline constexpr uint32_t kSdma0Status3Reg = 0x04AB0;   // 0:0x004C
inline constexpr Field kSdma0Status3Reg_CmdOpStatus{0, 16};
inline constexpr Field kSdma0Status3Reg_PrevVmCmd{16, 4};
inline constexpr Field kSdma0Status3Reg_ExceptionIdle{20, 1};
inline constexpr Field kSdma0Status3Reg_AqlPrevCmdIdle{21, 1};
inline constexpr Field kSdma0Status3Reg_TlbiIdle{22, 1};
inline constexpr Field kSdma0Status3Reg_GcrIdle{23, 1};
inline constexpr Field kSdma0Status3Reg_InvreqIdle{24, 1};
inline constexpr Field kSdma0Status3Reg_QueueIdMatch{25, 1};
inline constexpr Field kSdma0Status3Reg_IntQueueId{26, 4};
inline constexpr uint32_t kSdma0Phase2Quantum = 0x04ABC;   // 0:0x004F
inline constexpr Field kSdma0Phase2Quantum_Unit{0, 4};
inline constexpr Field kSdma0Phase2Quantum_Value{8, 16};
inline constexpr Field kSdma0Phase2Quantum_Prefer{30, 1};
inline constexpr uint32_t kSdma0IntStatus = 0x04B40;   // 0:0x0070
inline constexpr uint32_t kSdma0GfxRbCntl = 0x04B80;   // 0:0x0080
inline constexpr Field kSdma0GfxRbCntl_RbEnable{0, 1};
inline constexpr Field kSdma0GfxRbCntl_RbSize{1, 5};
inline constexpr Field kSdma0GfxRbCntl_RbSwapEnable{9, 1};
inline constexpr Field kSdma0GfxRbCntl_RptrWritebackEnable{12, 1};
inline constexpr Field kSdma0GfxRbCntl_RptrWritebackSwapEnable{13, 1};
inline constexpr Field kSdma0GfxRbCntl_RptrWritebackTimer{16, 5};
inline constexpr Field kSdma0GfxRbCntl_RbPriv{23, 1};
inline constexpr Field kSdma0GfxRbCntl_RbVmid{24, 4};
inline constexpr Field kSdma0GfxRbCntl_RptrWbIdle{31, 1};
inline constexpr uint32_t kSdma0GfxRbBase = 0x04B84;   // 0:0x0081
inline constexpr uint32_t kSdma0GfxRbBaseHi = 0x04B88;   // 0:0x0082
inline constexpr Field kSdma0GfxRbBaseHi_Addr{0, 24};
inline constexpr uint32_t kSdma0GfxRbRptr = 0x04B8C;   // 0:0x0083
inline constexpr uint32_t kSdma0GfxRbRptrHi = 0x04B90;   // 0:0x0084
inline constexpr uint32_t kSdma0GfxRbWptr = 0x04B94;   // 0:0x0085
inline constexpr uint32_t kSdma0GfxRbWptrHi = 0x04B98;   // 0:0x0086
inline constexpr uint32_t kSdma0GfxRbWptrPollCntl = 0x04B9C;   // 0:0x0087
inline constexpr Field kSdma0GfxRbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0GfxRbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0GfxRbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0GfxRbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0GfxRbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0GfxRbRptrAddrHi = 0x04BA0;   // 0:0x0088
inline constexpr uint32_t kSdma0GfxRbRptrAddrLo = 0x04BA4;   // 0:0x0089
inline constexpr Field kSdma0GfxRbRptrAddrLo_Addr{2, 30};
inline constexpr uint32_t kSdma0GfxIbCntl = 0x04BA8;   // 0:0x008A
inline constexpr Field kSdma0GfxIbCntl_IbEnable{0, 1};
inline constexpr Field kSdma0GfxIbCntl_IbSwapEnable{4, 1};
inline constexpr Field kSdma0GfxIbCntl_SwitchInsideIb{8, 1};
inline constexpr Field kSdma0GfxIbCntl_CmdVmid{16, 4};
inline constexpr uint32_t kSdma0GfxIbRptr = 0x04BAC;   // 0:0x008B
inline constexpr Field kSdma0GfxIbRptr_Offset{2, 20};
inline constexpr uint32_t kSdma0GfxIbOffset = 0x04BB0;   // 0:0x008C
inline constexpr Field kSdma0GfxIbOffset_Offset{2, 20};
inline constexpr uint32_t kSdma0GfxIbBaseLo = 0x04BB4;   // 0:0x008D
inline constexpr Field kSdma0GfxIbBaseLo_Addr{5, 27};
inline constexpr uint32_t kSdma0GfxIbBaseHi = 0x04BB8;   // 0:0x008E
inline constexpr uint32_t kSdma0GfxDoorbell = 0x04BC8;   // 0:0x0092
inline constexpr Field kSdma0GfxDoorbell_Enable{28, 1};
inline constexpr Field kSdma0GfxDoorbell_Captured{30, 1};
inline constexpr uint32_t kSdma0GfxDoorbellOffset = 0x04C2C;   // 0:0x00AB
inline constexpr Field kSdma0GfxDoorbellOffset_Offset{2, 26};
inline constexpr uint32_t kSdma0GfxIbSubRemain = 0x04C3C;   // 0:0x00AF
inline constexpr Field kSdma0GfxIbSubRemain_Size{0, 14};
inline constexpr uint32_t kSdma0GfxPreempt = 0x04C40;   // 0:0x00B0
inline constexpr Field kSdma0GfxPreempt_IbPreempt{0, 1};
inline constexpr uint32_t kSdma0GfxDummyReg = 0x04C44;   // 0:0x00B1
inline constexpr uint32_t kSdma0GfxRbWptrPollAddrHi = 0x04C48;   // 0:0x00B2
inline constexpr uint32_t kSdma0GfxRbWptrPollAddrLo = 0x04C4C;   // 0:0x00B3
inline constexpr Field kSdma0GfxRbWptrPollAddrLo_Addr{2, 30};
inline constexpr uint32_t kSdma0GfxMinorPtrUpdate = 0x04C54;   // 0:0x00B5
inline constexpr Field kSdma0GfxMinorPtrUpdate_Enable{0, 1};
inline constexpr uint32_t kSdma0PageRbCntl = 0x04D00;   // 0:0x00E0
inline constexpr Field kSdma0PageRbCntl_RbEnable{0, 1};
inline constexpr Field kSdma0PageRbCntl_RbSize{1, 5};
inline constexpr Field kSdma0PageRbCntl_RbSwapEnable{9, 1};
inline constexpr Field kSdma0PageRbCntl_RptrWritebackEnable{12, 1};
inline constexpr Field kSdma0PageRbCntl_RptrWritebackSwapEnable{13, 1};
inline constexpr Field kSdma0PageRbCntl_RptrWritebackTimer{16, 5};
inline constexpr Field kSdma0PageRbCntl_RbPriv{23, 1};
inline constexpr Field kSdma0PageRbCntl_RbVmid{24, 4};
inline constexpr Field kSdma0PageRbCntl_RptrWbIdle{31, 1};
inline constexpr uint32_t kSdma0PageRbRptr = 0x04D0C;   // 0:0x00E3
inline constexpr uint32_t kSdma0PageRbRptrHi = 0x04D10;   // 0:0x00E4
inline constexpr uint32_t kSdma0PageRbWptr = 0x04D14;   // 0:0x00E5
inline constexpr uint32_t kSdma0PageRbWptrHi = 0x04D18;   // 0:0x00E6
inline constexpr uint32_t kSdma0PageRbWptrPollCntl = 0x04D1C;   // 0:0x00E7
inline constexpr Field kSdma0PageRbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0PageRbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0PageRbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0PageRbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0PageRbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0PageIbOffset = 0x04D30;   // 0:0x00EC
inline constexpr Field kSdma0PageIbOffset_Offset{2, 20};
inline constexpr uint32_t kSdma0PageIbBaseLo = 0x04D34;   // 0:0x00ED
inline constexpr Field kSdma0PageIbBaseLo_Addr{5, 27};
inline constexpr uint32_t kSdma0PageIbBaseHi = 0x04D38;   // 0:0x00EE
inline constexpr uint32_t kSdma0PageDummyReg = 0x04DC4;   // 0:0x0111
inline constexpr uint32_t kSdma0Rlc0RbCntl = 0x04E80;   // 0:0x0140
inline constexpr Field kSdma0Rlc0RbCntl_RbEnable{0, 1};
inline constexpr Field kSdma0Rlc0RbCntl_RbSize{1, 5};
inline constexpr Field kSdma0Rlc0RbCntl_RbSwapEnable{9, 1};
inline constexpr Field kSdma0Rlc0RbCntl_RptrWritebackEnable{12, 1};
inline constexpr Field kSdma0Rlc0RbCntl_RptrWritebackSwapEnable{13, 1};
inline constexpr Field kSdma0Rlc0RbCntl_RptrWritebackTimer{16, 5};
inline constexpr Field kSdma0Rlc0RbCntl_RbPriv{23, 1};
inline constexpr Field kSdma0Rlc0RbCntl_RbVmid{24, 4};
inline constexpr Field kSdma0Rlc0RbCntl_RptrWbIdle{31, 1};
inline constexpr uint32_t kSdma0Rlc0RbRptr = 0x04E8C;   // 0:0x0143
inline constexpr uint32_t kSdma0Rlc0RbRptrHi = 0x04E90;   // 0:0x0144
inline constexpr uint32_t kSdma0Rlc0RbWptr = 0x04E94;   // 0:0x0145
inline constexpr uint32_t kSdma0Rlc0RbWptrHi = 0x04E98;   // 0:0x0146
inline constexpr uint32_t kSdma0Rlc0RbWptrPollCntl = 0x04E9C;   // 0:0x0147
inline constexpr Field kSdma0Rlc0RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc0RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc0RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc0RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc0RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0Rlc0IbOffset = 0x04EB0;   // 0:0x014C
inline constexpr Field kSdma0Rlc0IbOffset_Offset{2, 20};
inline constexpr uint32_t kSdma0Rlc0IbBaseLo = 0x04EB4;   // 0:0x014D
inline constexpr Field kSdma0Rlc0IbBaseLo_Addr{5, 27};
inline constexpr uint32_t kSdma0Rlc0IbBaseHi = 0x04EB8;   // 0:0x014E
inline constexpr uint32_t kSdma0Rlc0DummyReg = 0x04F44;   // 0:0x0171
inline constexpr uint32_t kSdma0Rlc1RbWptrPollCntl = 0x0501C;   // 0:0x01A7
inline constexpr Field kSdma0Rlc1RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc1RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc1RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc1RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc1RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0Rlc2RbWptrPollCntl = 0x0519C;   // 0:0x0207
inline constexpr Field kSdma0Rlc2RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc2RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc2RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc2RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc2RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0Rlc3RbWptrPollCntl = 0x0531C;   // 0:0x0267
inline constexpr Field kSdma0Rlc3RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc3RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc3RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc3RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc3RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0Rlc4RbWptrPollCntl = 0x0549C;   // 0:0x02C7
inline constexpr Field kSdma0Rlc4RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc4RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc4RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc4RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc4RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0Rlc5RbWptrPollCntl = 0x0561C;   // 0:0x0327
inline constexpr Field kSdma0Rlc5RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc5RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc5RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc5RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc5RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0Rlc6RbWptrPollCntl = 0x0579C;   // 0:0x0387
inline constexpr Field kSdma0Rlc6RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc6RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc6RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc6RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc6RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma0Rlc7RbWptrPollCntl = 0x0591C;   // 0:0x03E7
inline constexpr Field kSdma0Rlc7RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma0Rlc7RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma0Rlc7RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma0Rlc7RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma0Rlc7RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1ChickenBits = 0x061F4;   // 0:0x061D
inline constexpr Field kSdma1ChickenBits_CopyEfficiencyEnable{0, 1};
inline constexpr Field kSdma1ChickenBits_StallOnTransFullEnable{1, 1};
inline constexpr Field kSdma1ChickenBits_StallOnNoFreeDataBufferEnable{2, 1};
inline constexpr Field kSdma1ChickenBits_WriteBurstLength{8, 2};
inline constexpr Field kSdma1ChickenBits_WriteBurstWaitCycle{10, 3};
inline constexpr Field kSdma1ChickenBits_CopyOverlapEnable{16, 1};
inline constexpr Field kSdma1ChickenBits_RawCheckEnable{17, 1};
inline constexpr Field kSdma1ChickenBits_T2l256bEnable{18, 1};
inline constexpr Field kSdma1ChickenBits_GcrFgcgEnable{19, 1};
inline constexpr Field kSdma1ChickenBits_SrbmPollRetrying{20, 1};
inline constexpr Field kSdma1ChickenBits_ChFgcgEnable{21, 1};
inline constexpr Field kSdma1ChickenBits_CgStatusOutput{23, 1};
inline constexpr Field kSdma1ChickenBits_Utcl1FgcgEnable{24, 1};
inline constexpr Field kSdma1ChickenBits_TimeBasedQos{25, 1};
inline constexpr Field kSdma1ChickenBits_CeAfifoWatermark{26, 2};
inline constexpr Field kSdma1ChickenBits_CeDfifoWatermark{28, 2};
inline constexpr Field kSdma1ChickenBits_CeLfifoWatermark{30, 2};
inline constexpr uint32_t kSdma1GbAddrConfig = 0x061F8;   // 0:0x061E
inline constexpr Field kSdma1GbAddrConfig_NumPipes{0, 3};
inline constexpr Field kSdma1GbAddrConfig_PipeInterleaveSize{3, 3};
inline constexpr Field kSdma1GbAddrConfig_MaxCompressedFrags{6, 2};
inline constexpr Field kSdma1GbAddrConfig_BankInterleaveSize{8, 3};
inline constexpr Field kSdma1GbAddrConfig_NumBanks{12, 3};
inline constexpr Field kSdma1GbAddrConfig_NumShaderEngines{19, 2};
inline constexpr uint32_t kSdma1GbAddrConfigRead = 0x061FC;   // 0:0x061F
inline constexpr Field kSdma1GbAddrConfigRead_NumPipes{0, 3};
inline constexpr Field kSdma1GbAddrConfigRead_PipeInterleaveSize{3, 3};
inline constexpr Field kSdma1GbAddrConfigRead_MaxCompressedFrags{6, 2};
inline constexpr Field kSdma1GbAddrConfigRead_BankInterleaveSize{8, 3};
inline constexpr Field kSdma1GbAddrConfigRead_NumBanks{12, 3};
inline constexpr Field kSdma1GbAddrConfigRead_NumShaderEngines{19, 2};
inline constexpr uint32_t kSdma1StatusReg = 0x06214;   // 0:0x0625
inline constexpr Field kSdma1StatusReg_Idle{0, 1};
inline constexpr Field kSdma1StatusReg_RegIdle{1, 1};
inline constexpr Field kSdma1StatusReg_RbEmpty{2, 1};
inline constexpr Field kSdma1StatusReg_RbFull{3, 1};
inline constexpr Field kSdma1StatusReg_RbCmdIdle{4, 1};
inline constexpr Field kSdma1StatusReg_RbCmdFull{5, 1};
inline constexpr Field kSdma1StatusReg_IbCmdIdle{6, 1};
inline constexpr Field kSdma1StatusReg_IbCmdFull{7, 1};
inline constexpr Field kSdma1StatusReg_BlockIdle{8, 1};
inline constexpr Field kSdma1StatusReg_InsideIb{9, 1};
inline constexpr Field kSdma1StatusReg_ExIdle{10, 1};
inline constexpr Field kSdma1StatusReg_ExIdlePollTimerExpire{11, 1};
inline constexpr Field kSdma1StatusReg_PacketReady{12, 1};
inline constexpr Field kSdma1StatusReg_McWrIdle{13, 1};
inline constexpr Field kSdma1StatusReg_SrbmIdle{14, 1};
inline constexpr Field kSdma1StatusReg_ContextEmpty{15, 1};
inline constexpr Field kSdma1StatusReg_DeltaRptrFull{16, 1};
inline constexpr Field kSdma1StatusReg_RbMcRreqIdle{17, 1};
inline constexpr Field kSdma1StatusReg_IbMcRreqIdle{18, 1};
inline constexpr Field kSdma1StatusReg_McRdIdle{19, 1};
inline constexpr Field kSdma1StatusReg_DeltaRptrEmpty{20, 1};
inline constexpr Field kSdma1StatusReg_McRdRetStall{21, 1};
inline constexpr Field kSdma1StatusReg_McRdNoPollIdle{22, 1};
inline constexpr Field kSdma1StatusReg_PrevCmdIdle{25, 1};
inline constexpr Field kSdma1StatusReg_SemIdle{26, 1};
inline constexpr Field kSdma1StatusReg_SemReqStall{27, 1};
inline constexpr Field kSdma1StatusReg_SemRespState{28, 2};
inline constexpr Field kSdma1StatusReg_IntIdle{30, 1};
inline constexpr Field kSdma1StatusReg_IntReqStall{31, 1};
inline constexpr uint32_t kSdma1Utcl1Page = 0x062A0;   // 0:0x0648
inline constexpr Field kSdma1Utcl1Page_VmHole{0, 1};
inline constexpr Field kSdma1Utcl1Page_ReqType{1, 4};
inline constexpr Field kSdma1Utcl1Page_UseMtype{6, 4};
inline constexpr Field kSdma1Utcl1Page_UsePtSnoop{10, 1};
inline constexpr Field kSdma1Utcl1Page_UseIo{11, 1};
inline constexpr Field kSdma1Utcl1Page_RdL2Policy{12, 2};
inline constexpr Field kSdma1Utcl1Page_WrL2Policy{14, 2};
inline constexpr Field kSdma1Utcl1Page_DmaPageSize{16, 6};
inline constexpr Field kSdma1Utcl1Page_UseBc{22, 1};
inline constexpr Field kSdma1Utcl1Page_AddrIsPa{23, 1};
inline constexpr uint32_t kSdma1GfxRbWptrPollCntl = 0x0639C;   // 0:0x0687
inline constexpr Field kSdma1GfxRbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1GfxRbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1GfxRbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1GfxRbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1GfxRbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1GfxPreempt = 0x06440;   // 0:0x06B0
inline constexpr Field kSdma1GfxPreempt_IbPreempt{0, 1};
inline constexpr uint32_t kSdma1PageRbWptrPollCntl = 0x0651C;   // 0:0x06E7
inline constexpr Field kSdma1PageRbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1PageRbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1PageRbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1PageRbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1PageRbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc0RbWptrPollCntl = 0x0669C;   // 0:0x0747
inline constexpr Field kSdma1Rlc0RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc0RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc0RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc0RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc0RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc1RbWptrPollCntl = 0x0681C;   // 0:0x07A7
inline constexpr Field kSdma1Rlc1RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc1RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc1RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc1RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc1RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc2RbWptrPollCntl = 0x0699C;   // 0:0x0807
inline constexpr Field kSdma1Rlc2RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc2RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc2RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc2RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc2RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc3RbWptrPollCntl = 0x06B1C;   // 0:0x0867
inline constexpr Field kSdma1Rlc3RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc3RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc3RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc3RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc3RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc4RbWptrPollCntl = 0x06C9C;   // 0:0x08C7
inline constexpr Field kSdma1Rlc4RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc4RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc4RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc4RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc4RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc5RbWptrPollCntl = 0x06E1C;   // 0:0x0927
inline constexpr Field kSdma1Rlc5RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc5RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc5RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc5RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc5RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc6RbWptrPollCntl = 0x06F9C;   // 0:0x0987
inline constexpr Field kSdma1Rlc6RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc6RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc6RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc6RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc6RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kSdma1Rlc7RbWptrPollCntl = 0x0711C;   // 0:0x09E7
inline constexpr Field kSdma1Rlc7RbWptrPollCntl_Enable{0, 1};
inline constexpr Field kSdma1Rlc7RbWptrPollCntl_SwapEnable{1, 1};
inline constexpr Field kSdma1Rlc7RbWptrPollCntl_F32PollEnable{2, 1};
inline constexpr Field kSdma1Rlc7RbWptrPollCntl_Frequency{4, 12};
inline constexpr Field kSdma1Rlc7RbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kGrbmStatus2 = 0x08008;   // 0:0x0DA2
inline constexpr Field kGrbmStatus2_Me0pipe1CmdfifoAvail{0, 4};
inline constexpr Field kGrbmStatus2_Me0pipe1CfRqPending{4, 1};
inline constexpr Field kGrbmStatus2_Me0pipe1PfRqPending{5, 1};
inline constexpr Field kGrbmStatus2_Me1pipe0RqPending{6, 1};
inline constexpr Field kGrbmStatus2_Me1pipe1RqPending{7, 1};
inline constexpr Field kGrbmStatus2_Me1pipe2RqPending{8, 1};
inline constexpr Field kGrbmStatus2_Me1pipe3RqPending{9, 1};
inline constexpr Field kGrbmStatus2_Me2pipe0RqPending{10, 1};
inline constexpr Field kGrbmStatus2_Me2pipe1RqPending{11, 1};
inline constexpr Field kGrbmStatus2_Me2pipe2RqPending{12, 1};
inline constexpr Field kGrbmStatus2_Me2pipe3RqPending{13, 1};
inline constexpr Field kGrbmStatus2_RlcRqPending{14, 1};
inline constexpr Field kGrbmStatus2_Utcl2Busy{15, 1};
inline constexpr Field kGrbmStatus2_EaBusy{16, 1};
inline constexpr Field kGrbmStatus2_RmiBusy{17, 1};
inline constexpr Field kGrbmStatus2_Utcl2RqPending{18, 1};
inline constexpr Field kGrbmStatus2_CpfRqPending{19, 1};
inline constexpr Field kGrbmStatus2_EaLinkBusy{20, 1};
inline constexpr Field kGrbmStatus2_SdmaBusy{21, 1};
inline constexpr Field kGrbmStatus2_Sdma0RqPending{22, 1};
inline constexpr Field kGrbmStatus2_Sdma1RqPending{23, 1};
inline constexpr Field kGrbmStatus2_RlcBusy{24, 1};
inline constexpr Field kGrbmStatus2_TcpBusy{25, 1};
inline constexpr Field kGrbmStatus2_CpfBusy{28, 1};
inline constexpr Field kGrbmStatus2_CpcBusy{29, 1};
inline constexpr Field kGrbmStatus2_CpgBusy{30, 1};
inline constexpr Field kGrbmStatus2_CpaxiBusy{31, 1};
inline constexpr uint32_t kGrbmStatus = 0x08010;   // 0:0x0DA4
inline constexpr Field kGrbmStatus_Me0pipe0CmdfifoAvail{0, 4};
inline constexpr Field kGrbmStatus_RsmuRqPending{5, 1};
inline constexpr Field kGrbmStatus_Me0pipe0CfRqPending{7, 1};
inline constexpr Field kGrbmStatus_Me0pipe0PfRqPending{8, 1};
inline constexpr Field kGrbmStatus_GdsDmaRqPending{9, 1};
inline constexpr Field kGrbmStatus_DbClean{12, 1};
inline constexpr Field kGrbmStatus_CbClean{13, 1};
inline constexpr Field kGrbmStatus_TaBusy{14, 1};
inline constexpr Field kGrbmStatus_GdsBusy{15, 1};
inline constexpr Field kGrbmStatus_GeBusyNoDma{16, 1};
inline constexpr Field kGrbmStatus_SxBusy{20, 1};
inline constexpr Field kGrbmStatus_GeBusy{21, 1};
inline constexpr Field kGrbmStatus_SpiBusy{22, 1};
inline constexpr Field kGrbmStatus_BciBusy{23, 1};
inline constexpr Field kGrbmStatus_ScBusy{24, 1};
inline constexpr Field kGrbmStatus_PaBusy{25, 1};
inline constexpr Field kGrbmStatus_DbBusy{26, 1};
inline constexpr Field kGrbmStatus_CpCoherencyBusy{28, 1};
inline constexpr Field kGrbmStatus_CpBusy{29, 1};
inline constexpr Field kGrbmStatus_CbBusy{30, 1};
inline constexpr Field kGrbmStatus_GuiActive{31, 1};
inline constexpr uint32_t kGrbmStatusSe0 = 0x08014;   // 0:0x0DA5
inline constexpr Field kGrbmStatusSe0_DbClean{1, 1};
inline constexpr Field kGrbmStatusSe0_CbClean{2, 1};
inline constexpr Field kGrbmStatusSe0_Utcl1Busy{3, 1};
inline constexpr Field kGrbmStatusSe0_TcpBusy{4, 1};
inline constexpr Field kGrbmStatusSe0_Gl1ccBusy{5, 1};
inline constexpr Field kGrbmStatusSe0_RmiBusy{21, 1};
inline constexpr Field kGrbmStatusSe0_BciBusy{22, 1};
inline constexpr Field kGrbmStatusSe0_PaBusy{24, 1};
inline constexpr Field kGrbmStatusSe0_TaBusy{25, 1};
inline constexpr Field kGrbmStatusSe0_SxBusy{26, 1};
inline constexpr Field kGrbmStatusSe0_SpiBusy{27, 1};
inline constexpr Field kGrbmStatusSe0_ScBusy{29, 1};
inline constexpr Field kGrbmStatusSe0_DbBusy{30, 1};
inline constexpr Field kGrbmStatusSe0_CbBusy{31, 1};
inline constexpr uint32_t kGrbmStatusSe1 = 0x08018;   // 0:0x0DA6
inline constexpr Field kGrbmStatusSe1_DbClean{1, 1};
inline constexpr Field kGrbmStatusSe1_CbClean{2, 1};
inline constexpr Field kGrbmStatusSe1_Utcl1Busy{3, 1};
inline constexpr Field kGrbmStatusSe1_TcpBusy{4, 1};
inline constexpr Field kGrbmStatusSe1_Gl1ccBusy{5, 1};
inline constexpr Field kGrbmStatusSe1_RmiBusy{21, 1};
inline constexpr Field kGrbmStatusSe1_BciBusy{22, 1};
inline constexpr Field kGrbmStatusSe1_PaBusy{24, 1};
inline constexpr Field kGrbmStatusSe1_TaBusy{25, 1};
inline constexpr Field kGrbmStatusSe1_SxBusy{26, 1};
inline constexpr Field kGrbmStatusSe1_SpiBusy{27, 1};
inline constexpr Field kGrbmStatusSe1_ScBusy{29, 1};
inline constexpr Field kGrbmStatusSe1_DbBusy{30, 1};
inline constexpr Field kGrbmStatusSe1_CbBusy{31, 1};
inline constexpr uint32_t kGrbmStatus3 = 0x0801C;   // 0:0x0DA7
inline constexpr Field kGrbmStatus3_GrbmRlcIntrCreditPending{5, 1};
inline constexpr Field kGrbmStatus3_GrbmUtcl2IntrCreditPending{6, 1};
inline constexpr Field kGrbmStatus3_GrbmCpfIntrCreditPending{7, 1};
inline constexpr Field kGrbmStatus3_Mespipe0RqPending{8, 1};
inline constexpr Field kGrbmStatus3_Mespipe1RqPending{9, 1};
inline constexpr Field kGrbmStatus3_Mespipe2RqPending{10, 1};
inline constexpr Field kGrbmStatus3_Mespipe3RqPending{11, 1};
inline constexpr Field kGrbmStatus3_PhBusy{13, 1};
inline constexpr Field kGrbmStatus3_ChBusy{14, 1};
inline constexpr Field kGrbmStatus3_Gl2ccBusy{15, 1};
inline constexpr Field kGrbmStatus3_Gl1ccBusy{16, 1};
inline constexpr Field kGrbmStatus3_GusLinkBusy{28, 1};
inline constexpr Field kGrbmStatus3_GusBusy{29, 1};
inline constexpr Field kGrbmStatus3_Utcl1Busy{30, 1};
inline constexpr Field kGrbmStatus3_PmmBusy{31, 1};
inline constexpr uint32_t kGrbmSoftReset = 0x08020;   // 0:0x0DA8
inline constexpr Field kGrbmSoftReset_SoftResetCp{0, 1};
inline constexpr Field kGrbmSoftReset_SoftResetRlc{2, 1};
inline constexpr Field kGrbmSoftReset_SoftResetGfx{16, 1};
inline constexpr Field kGrbmSoftReset_SoftResetCpf{17, 1};
inline constexpr Field kGrbmSoftReset_SoftResetCpc{18, 1};
inline constexpr Field kGrbmSoftReset_SoftResetCpg{19, 1};
inline constexpr Field kGrbmSoftReset_SoftResetCac{20, 1};
inline constexpr Field kGrbmSoftReset_SoftResetCpaxi{21, 1};
inline constexpr Field kGrbmSoftReset_SoftResetEa{22, 1};
inline constexpr Field kGrbmSoftReset_SoftResetSdma0{23, 1};
inline constexpr Field kGrbmSoftReset_SoftResetSdma1{24, 1};
inline constexpr uint32_t kGrbmStatusSe2 = 0x08038;   // 0:0x0DAE
inline constexpr Field kGrbmStatusSe2_DbClean{1, 1};
inline constexpr Field kGrbmStatusSe2_CbClean{2, 1};
inline constexpr Field kGrbmStatusSe2_Utcl1Busy{3, 1};
inline constexpr Field kGrbmStatusSe2_TcpBusy{4, 1};
inline constexpr Field kGrbmStatusSe2_Gl1ccBusy{5, 1};
inline constexpr Field kGrbmStatusSe2_RmiBusy{21, 1};
inline constexpr Field kGrbmStatusSe2_BciBusy{22, 1};
inline constexpr Field kGrbmStatusSe2_PaBusy{24, 1};
inline constexpr Field kGrbmStatusSe2_TaBusy{25, 1};
inline constexpr Field kGrbmStatusSe2_SxBusy{26, 1};
inline constexpr Field kGrbmStatusSe2_SpiBusy{27, 1};
inline constexpr Field kGrbmStatusSe2_ScBusy{29, 1};
inline constexpr Field kGrbmStatusSe2_DbBusy{30, 1};
inline constexpr Field kGrbmStatusSe2_CbBusy{31, 1};
inline constexpr uint32_t kGrbmStatusSe3 = 0x0803C;   // 0:0x0DAF
inline constexpr Field kGrbmStatusSe3_DbClean{1, 1};
inline constexpr Field kGrbmStatusSe3_CbClean{2, 1};
inline constexpr Field kGrbmStatusSe3_Utcl1Busy{3, 1};
inline constexpr Field kGrbmStatusSe3_TcpBusy{4, 1};
inline constexpr Field kGrbmStatusSe3_Gl1ccBusy{5, 1};
inline constexpr Field kGrbmStatusSe3_RmiBusy{21, 1};
inline constexpr Field kGrbmStatusSe3_BciBusy{22, 1};
inline constexpr Field kGrbmStatusSe3_PaBusy{24, 1};
inline constexpr Field kGrbmStatusSe3_TaBusy{25, 1};
inline constexpr Field kGrbmStatusSe3_SxBusy{26, 1};
inline constexpr Field kGrbmStatusSe3_SpiBusy{27, 1};
inline constexpr Field kGrbmStatusSe3_ScBusy{29, 1};
inline constexpr Field kGrbmStatusSe3_DbBusy{30, 1};
inline constexpr Field kGrbmStatusSe3_CbBusy{31, 1};
inline constexpr uint32_t kGrbmGfxCntl = 0x08088;   // 0:0x0DC2
inline constexpr Field kGrbmGfxCntl_Pipeid{0, 2};
inline constexpr Field kGrbmGfxCntl_Meid{2, 2};
inline constexpr Field kGrbmGfxCntl_Vmid{4, 4};
inline constexpr Field kGrbmGfxCntl_Queueid{8, 3};
inline constexpr uint32_t kCpCpcStatus = 0x08210;   // 0:0x0E24
inline constexpr Field kCpCpcStatus_Mec1Busy{0, 1};
inline constexpr Field kCpCpcStatus_Mec2Busy{1, 1};
inline constexpr Field kCpCpcStatus_Dc0Busy{2, 1};
inline constexpr Field kCpCpcStatus_Dc1Busy{3, 1};
inline constexpr Field kCpCpcStatus_Rciu1Busy{4, 1};
inline constexpr Field kCpCpcStatus_Rciu2Busy{5, 1};
inline constexpr Field kCpCpcStatus_Roq1Busy{6, 1};
inline constexpr Field kCpCpcStatus_Roq2Busy{7, 1};
inline constexpr Field kCpCpcStatus_TciuBusy{10, 1};
inline constexpr Field kCpCpcStatus_ScratchRamBusy{11, 1};
inline constexpr Field kCpCpcStatus_QuBusy{12, 1};
inline constexpr Field kCpCpcStatus_Utcl2iuBusy{13, 1};
inline constexpr Field kCpCpcStatus_SaveRestoreBusy{14, 1};
inline constexpr Field kCpCpcStatus_GcriuBusy{15, 1};
inline constexpr Field kCpCpcStatus_MesBusy{16, 1};
inline constexpr Field kCpCpcStatus_MesScratchRamBusy{17, 1};
inline constexpr Field kCpCpcStatus_Rciu3Busy{18, 1};
inline constexpr Field kCpCpcStatus_MesInstructionCacheBusy{19, 1};
inline constexpr Field kCpCpcStatus_CpgCpcBusy{29, 1};
inline constexpr Field kCpCpcStatus_CpfCpcBusy{30, 1};
inline constexpr Field kCpCpcStatus_CpcBusy{31, 1};
inline constexpr uint32_t kCpCpcBusyStat = 0x08214;   // 0:0x0E25
inline constexpr Field kCpCpcBusyStat_Mec1LoadBusy{0, 1};
inline constexpr Field kCpCpcBusyStat_Mec1SemapohreBusy{1, 1};
inline constexpr Field kCpCpcBusyStat_Mec1MutexBusy{2, 1};
inline constexpr Field kCpCpcBusyStat_Mec1MessageBusy{3, 1};
inline constexpr Field kCpCpcBusyStat_Mec1EopQueueBusy{4, 1};
inline constexpr Field kCpCpcBusyStat_Mec1IqQueueBusy{5, 1};
inline constexpr Field kCpCpcBusyStat_Mec1IbQueueBusy{6, 1};
inline constexpr Field kCpCpcBusyStat_Mec1TcBusy{7, 1};
inline constexpr Field kCpCpcBusyStat_Mec1DmaBusy{8, 1};
inline constexpr Field kCpCpcBusyStat_Mec1PartialFlushBusy{9, 1};
inline constexpr Field kCpCpcBusyStat_Mec1Pipe0Busy{10, 1};
inline constexpr Field kCpCpcBusyStat_Mec1Pipe1Busy{11, 1};
inline constexpr Field kCpCpcBusyStat_Mec1Pipe2Busy{12, 1};
inline constexpr Field kCpCpcBusyStat_Mec1Pipe3Busy{13, 1};
inline constexpr Field kCpCpcBusyStat_Mec2LoadBusy{16, 1};
inline constexpr Field kCpCpcBusyStat_Mec2SemapohreBusy{17, 1};
inline constexpr Field kCpCpcBusyStat_Mec2MutexBusy{18, 1};
inline constexpr Field kCpCpcBusyStat_Mec2MessageBusy{19, 1};
inline constexpr Field kCpCpcBusyStat_Mec2EopQueueBusy{20, 1};
inline constexpr Field kCpCpcBusyStat_Mec2IqQueueBusy{21, 1};
inline constexpr Field kCpCpcBusyStat_Mec2IbQueueBusy{22, 1};
inline constexpr Field kCpCpcBusyStat_Mec2TcBusy{23, 1};
inline constexpr Field kCpCpcBusyStat_Mec2DmaBusy{24, 1};
inline constexpr Field kCpCpcBusyStat_Mec2PartialFlushBusy{25, 1};
inline constexpr Field kCpCpcBusyStat_Mec2Pipe0Busy{26, 1};
inline constexpr Field kCpCpcBusyStat_Mec2Pipe1Busy{27, 1};
inline constexpr Field kCpCpcBusyStat_Mec2Pipe2Busy{28, 1};
inline constexpr Field kCpCpcBusyStat_Mec2Pipe3Busy{29, 1};
inline constexpr uint32_t kCpCpcStalledStat1 = 0x08218;   // 0:0x0E26
inline constexpr Field kCpCpcStalledStat1_RciuTxFreeStall{3, 1};
inline constexpr Field kCpCpcStalledStat1_RciuPrivViolation{4, 1};
inline constexpr Field kCpCpcStalledStat1_TciuTxFreeStall{6, 1};
inline constexpr Field kCpCpcStalledStat1_Mec1DecodingPacket{8, 1};
inline constexpr Field kCpCpcStalledStat1_Mec1WaitOnRciu{9, 1};
inline constexpr Field kCpCpcStalledStat1_Mec1WaitOnRciuRead{10, 1};
inline constexpr Field kCpCpcStalledStat1_Mec1WaitOnRoqData{13, 1};
inline constexpr Field kCpCpcStalledStat1_Mec2DecodingPacket{16, 1};
inline constexpr Field kCpCpcStalledStat1_Mec2WaitOnRciu{17, 1};
inline constexpr Field kCpCpcStalledStat1_Mec2WaitOnRciuRead{18, 1};
inline constexpr Field kCpCpcStalledStat1_Mec2WaitOnRoqData{21, 1};
inline constexpr Field kCpCpcStalledStat1_Utcl2iuWaitingOnFree{22, 1};
inline constexpr Field kCpCpcStalledStat1_Utcl2iuWaitingOnTags{23, 1};
inline constexpr Field kCpCpcStalledStat1_Utcl1WaitingOnTrans{24, 1};
inline constexpr Field kCpCpcStalledStat1_GcriuWaitingOnFree{25, 1};
inline constexpr uint32_t kCpCpfStatus = 0x0821C;   // 0:0x0E27
inline constexpr Field kCpCpfStatus_PostWptrGfxBusy{0, 1};
inline constexpr Field kCpCpfStatus_CsfBusy{1, 1};
inline constexpr Field kCpCpfStatus_RoqAlignBusy{4, 1};
inline constexpr Field kCpCpfStatus_RoqRingBusy{5, 1};
inline constexpr Field kCpCpfStatus_RoqIndirect1Busy{6, 1};
inline constexpr Field kCpCpfStatus_RoqIndirect2Busy{7, 1};
inline constexpr Field kCpCpfStatus_RoqStateBusy{8, 1};
inline constexpr Field kCpCpfStatus_RoqCeRingBusy{9, 1};
inline constexpr Field kCpCpfStatus_RoqCeIndirect1Busy{10, 1};
inline constexpr Field kCpCpfStatus_RoqCeIndirect2Busy{11, 1};
inline constexpr Field kCpCpfStatus_SemaphoreBusy{12, 1};
inline constexpr Field kCpCpfStatus_InterruptBusy{13, 1};
inline constexpr Field kCpCpfStatus_TciuBusy{14, 1};
inline constexpr Field kCpCpfStatus_HqdBusy{15, 1};
inline constexpr Field kCpCpfStatus_PrtBusy{16, 1};
inline constexpr Field kCpCpfStatus_Utcl2iuBusy{17, 1};
inline constexpr Field kCpCpfStatus_RciuBusy{18, 1};
inline constexpr Field kCpCpfStatus_RciuGfxBusy{19, 1};
inline constexpr Field kCpCpfStatus_RciuCmpBusy{20, 1};
inline constexpr Field kCpCpfStatus_RoqDataBusy{21, 1};
inline constexpr Field kCpCpfStatus_RoqCeDataBusy{22, 1};
inline constexpr Field kCpCpfStatus_GcriuBusy{23, 1};
inline constexpr Field kCpCpfStatus_MesHqdBusy{24, 1};
inline constexpr Field kCpCpfStatus_CpfGfxBusy{26, 1};
inline constexpr Field kCpCpfStatus_CpfCmpBusy{27, 1};
inline constexpr Field kCpCpfStatus_GrbmCpfStatBusy{28, 2};
inline constexpr Field kCpCpfStatus_CpcCpfBusy{30, 1};
inline constexpr Field kCpCpfStatus_CpfBusy{31, 1};
inline constexpr uint32_t kCpCpfBusyStat = 0x08220;   // 0:0x0E28
inline constexpr Field kCpCpfBusyStat_RegBusFifoBusy{0, 1};
inline constexpr Field kCpCpfBusyStat_CsfRingBusy{1, 1};
inline constexpr Field kCpCpfBusyStat_CsfIndirect1Busy{2, 1};
inline constexpr Field kCpCpfBusyStat_CsfIndirect2Busy{3, 1};
inline constexpr Field kCpCpfBusyStat_CsfStateBusy{4, 1};
inline constexpr Field kCpCpfBusyStat_CsfCeIndr1Busy{5, 1};
inline constexpr Field kCpCpfBusyStat_CsfCeIndr2Busy{6, 1};
inline constexpr Field kCpCpfBusyStat_CsfArbiterBusy{7, 1};
inline constexpr Field kCpCpfBusyStat_CsfInputBusy{8, 1};
inline constexpr Field kCpCpfBusyStat_CsfDataBusy{9, 1};
inline constexpr Field kCpCpfBusyStat_CsfCeDataBusy{10, 1};
inline constexpr Field kCpCpfBusyStat_HpdProcessingEopBusy{11, 1};
inline constexpr Field kCpCpfBusyStat_HqdDispatchBusy{12, 1};
inline constexpr Field kCpCpfBusyStat_HqdIqTimerBusy{13, 1};
inline constexpr Field kCpCpfBusyStat_HqdDmaOffloadBusy{14, 1};
inline constexpr Field kCpCpfBusyStat_HqdWaitSemaphoreBusy{15, 1};
inline constexpr Field kCpCpfBusyStat_HqdSignalSemaphoreBusy{16, 1};
inline constexpr Field kCpCpfBusyStat_HqdMessageBusy{17, 1};
inline constexpr Field kCpCpfBusyStat_HqdPqFetcherBusy{18, 1};
inline constexpr Field kCpCpfBusyStat_HqdIbFetcherBusy{19, 1};
inline constexpr Field kCpCpfBusyStat_HqdIqFetcherBusy{20, 1};
inline constexpr Field kCpCpfBusyStat_HqdEopFetcherBusy{21, 1};
inline constexpr Field kCpCpfBusyStat_HqdConsumedRptrBusy{22, 1};
inline constexpr Field kCpCpfBusyStat_HqdFetcherArbBusy{23, 1};
inline constexpr Field kCpCpfBusyStat_HqdRoqAlignBusy{24, 1};
inline constexpr Field kCpCpfBusyStat_HqdRoqEopBusy{25, 1};
inline constexpr Field kCpCpfBusyStat_HqdRoqIqBusy{26, 1};
inline constexpr Field kCpCpfBusyStat_HqdRoqPqBusy{27, 1};
inline constexpr Field kCpCpfBusyStat_HqdRoqIbBusy{28, 1};
inline constexpr Field kCpCpfBusyStat_HqdWptrPollBusy{29, 1};
inline constexpr Field kCpCpfBusyStat_HqdPqBusy{30, 1};
inline constexpr Field kCpCpfBusyStat_HqdIbBusy{31, 1};
inline constexpr uint32_t kCpCpfStalledStat1 = 0x08224;   // 0:0x0E29
inline constexpr Field kCpCpfStalledStat1_RingFetchingData{0, 1};
inline constexpr Field kCpCpfStalledStat1_Indr1FetchingData{1, 1};
inline constexpr Field kCpCpfStalledStat1_Indr2FetchingData{2, 1};
inline constexpr Field kCpCpfStalledStat1_StateFetchingData{3, 1};
inline constexpr Field kCpCpfStalledStat1_TciuWaitingOnFree{5, 1};
inline constexpr Field kCpCpfStalledStat1_TciuWaitingOnTags{6, 1};
inline constexpr Field kCpCpfStalledStat1_Utcl2iuWaitingOnFree{7, 1};
inline constexpr Field kCpCpfStalledStat1_Utcl2iuWaitingOnTags{8, 1};
inline constexpr Field kCpCpfStalledStat1_GfxUtcl1WaitingOnTrans{9, 1};
inline constexpr Field kCpCpfStalledStat1_CmpUtcl1WaitingOnTrans{10, 1};
inline constexpr Field kCpCpfStalledStat1_RciuWaitingOnFree{11, 1};
inline constexpr Field kCpCpfStalledStat1_DataFetchingData{12, 1};
inline constexpr Field kCpCpfStalledStat1_GcriuWaitOnFree{13, 1};
inline constexpr uint32_t kCpCpcBusyStat2 = 0x08228;   // 0:0x0E2A
inline constexpr Field kCpCpcBusyStat2_MesLoadBusy{0, 1};
inline constexpr Field kCpCpcBusyStat2_MesMutexBusy{2, 1};
inline constexpr Field kCpCpcBusyStat2_MesMessageBusy{3, 1};
inline constexpr Field kCpCpcBusyStat2_MesTcBusy{7, 1};
inline constexpr Field kCpCpcBusyStat2_MesDmaBusy{8, 1};
inline constexpr Field kCpCpcBusyStat2_MesPipe0Busy{10, 1};
inline constexpr Field kCpCpcBusyStat2_MesPipe1Busy{11, 1};
inline constexpr Field kCpCpcBusyStat2_MesPipe2Busy{12, 1};
inline constexpr Field kCpCpcBusyStat2_MesPipe3Busy{13, 1};
inline constexpr uint32_t kCpMecCntl = 0x08234;   // 0:0x0E2D
inline constexpr Field kCpMecCntl_MecMe1Pipe0Reset{16, 1};
inline constexpr Field kCpMecCntl_MecMe1Pipe1Reset{17, 1};
inline constexpr Field kCpMecCntl_MecMe1Pipe2Reset{18, 1};
inline constexpr Field kCpMecCntl_MecMe1Pipe3Reset{19, 1};
inline constexpr Field kCpMecCntl_MecMe2Pipe0Reset{20, 1};
inline constexpr Field kCpMecCntl_MecMe2Pipe1Reset{21, 1};
inline constexpr Field kCpMecCntl_MecMe2Pipe2Reset{22, 1};
inline constexpr Field kCpMecCntl_MecMe2Pipe3Reset{23, 1};
inline constexpr Field kCpMecCntl_MecInvalidateIcache{27, 1};
inline constexpr Field kCpMecCntl_MecMe2Halt{28, 1};
inline constexpr Field kCpMecCntl_MecMe2Step{29, 1};
inline constexpr Field kCpMecCntl_MecMe1Halt{30, 1};
inline constexpr Field kCpMecCntl_MecMe1Step{31, 1};
inline constexpr uint32_t kCpMecMe1HeaderDump = 0x08238;   // 0:0x0E2E
inline constexpr uint32_t kCpMecMe2HeaderDump = 0x0823C;   // 0:0x0E2F
inline constexpr uint32_t kCpCpfBusyStat2 = 0x0824C;   // 0:0x0E33
inline constexpr Field kCpCpfBusyStat2_MesHqdDispatchBusy{12, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdDmaOffloadBusy{14, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdMessageBusy{17, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdPqFetcherBusy{18, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdConsumedRptrBusy{22, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdFetcherArbBusy{23, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdRoqAlignBusy{24, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdRoqPqBusy{27, 1};
inline constexpr Field kCpCpfBusyStat2_MesHqdPqBusy{30, 1};
inline constexpr uint32_t kCpStalledStat3 = 0x08670;   // 0:0x0F3C
inline constexpr Field kCpStalledStat3_CeToCsfNotRdyToRcv{0, 1};
inline constexpr Field kCpStalledStat3_CeToRamInitFetcherNotRdyToRcv{1, 1};
inline constexpr Field kCpStalledStat3_CeWaitingOnDataFromRamInitFetcher{2, 1};
inline constexpr Field kCpStalledStat3_CeToRamInitNotRdy{3, 1};
inline constexpr Field kCpStalledStat3_CeToRamDumpNotRdy{4, 1};
inline constexpr Field kCpStalledStat3_CeToRamWriteNotRdy{5, 1};
inline constexpr Field kCpStalledStat3_CeToIncFifoNotRdyToRcv{6, 1};
inline constexpr Field kCpStalledStat3_CeToWrFifoNotRdyToRcv{7, 1};
inline constexpr Field kCpStalledStat3_CeWaitingOnBufferData{10, 1};
inline constexpr Field kCpStalledStat3_CeWaitingOnCeBufferFlag{11, 1};
inline constexpr Field kCpStalledStat3_CeWaitingOnDeCounter{12, 1};
inline constexpr Field kCpStalledStat3_CeWaitingOnDeCounterUnderflow{13, 1};
inline constexpr Field kCpStalledStat3_TciuWaitingOnFree{14, 1};
inline constexpr Field kCpStalledStat3_TciuWaitingOnTags{15, 1};
inline constexpr Field kCpStalledStat3_CeStalledOnTcWrConfirm{16, 1};
inline constexpr Field kCpStalledStat3_CeStalledOnAtomicRtnData{17, 1};
inline constexpr Field kCpStalledStat3_Utcl2iuWaitingOnFree{18, 1};
inline constexpr Field kCpStalledStat3_Utcl2iuWaitingOnTags{19, 1};
inline constexpr Field kCpStalledStat3_Utcl1WaitingOnTrans{20, 1};
inline constexpr Field kCpStalledStat3_GcriuWaitingOnFree{21, 1};
inline constexpr uint32_t kCpStalledStat1 = 0x08674;   // 0:0x0F3D
inline constexpr Field kCpStalledStat1_RbiuToDmaNotRdyToRcv{0, 1};
inline constexpr Field kCpStalledStat1_RbiuToSemNotRdyToRcv{2, 1};
inline constexpr Field kCpStalledStat1_RbiuToMemwrNotRdyToRcv{4, 1};
inline constexpr Field kCpStalledStat1_MeHasActiveCeBufferFlag{10, 1};
inline constexpr Field kCpStalledStat1_MeHasActiveDeBufferFlag{11, 1};
inline constexpr Field kCpStalledStat1_MeStalledOnTcWrConfirm{12, 1};
inline constexpr Field kCpStalledStat1_MeStalledOnAtomicRtnData{13, 1};
inline constexpr Field kCpStalledStat1_MeWaitingOnTcReadData{14, 1};
inline constexpr Field kCpStalledStat1_MeWaitingOnRegReadData{15, 1};
inline constexpr Field kCpStalledStat1_RciuWaitingOnGdsFree{23, 1};
inline constexpr Field kCpStalledStat1_RciuWaitingOnGrbmFree{24, 1};
inline constexpr Field kCpStalledStat1_RciuWaitingOnVgtFree{25, 1};
inline constexpr Field kCpStalledStat1_RciuStalledOnMeRead{26, 1};
inline constexpr Field kCpStalledStat1_RciuStalledOnDmaRead{27, 1};
inline constexpr Field kCpStalledStat1_RciuStalledOnAppendRead{28, 1};
inline constexpr Field kCpStalledStat1_RciuHaltedByRegViolation{29, 1};
inline constexpr uint32_t kCpStalledStat2 = 0x08678;   // 0:0x0F3E
inline constexpr Field kCpStalledStat2_PfpToCsfNotRdyToRcv{0, 1};
inline constexpr Field kCpStalledStat2_PfpToMeqNotRdyToRcv{1, 1};
inline constexpr Field kCpStalledStat2_PfpToRciuNotRdyToRcv{2, 1};
inline constexpr Field kCpStalledStat2_PfpToVgtWritesPending{4, 1};
inline constexpr Field kCpStalledStat2_PfpRciuReadPending{5, 1};
inline constexpr Field kCpStalledStat2_PfpToMeqDdidNotRdyToRcv{6, 1};
inline constexpr Field kCpStalledStat2_PfpWaitingOnBufferData{8, 1};
inline constexpr Field kCpStalledStat2_MeWaitOnCeCounter{9, 1};
inline constexpr Field kCpStalledStat2_MeWaitOnAvailBuffer{10, 1};
inline constexpr Field kCpStalledStat2_GfxCntxNotAvailToMe{11, 1};
inline constexpr Field kCpStalledStat2_MeRciuNotRdyToRcv{12, 1};
inline constexpr Field kCpStalledStat2_MeToConstNotRdyToRcv{13, 1};
inline constexpr Field kCpStalledStat2_MeWaitingDataFromPfp{14, 1};
inline constexpr Field kCpStalledStat2_MeWaitingOnPartialFlush{15, 1};
inline constexpr Field kCpStalledStat2_MeqToMeNotRdyToRcv{16, 1};
inline constexpr Field kCpStalledStat2_StqToMeNotRdyToRcv{17, 1};
inline constexpr Field kCpStalledStat2_MeWaitingDataFromStq{18, 1};
inline constexpr Field kCpStalledStat2_PfpStalledOnTcWrConfirm{19, 1};
inline constexpr Field kCpStalledStat2_PfpStalledOnAtomicRtnData{20, 1};
inline constexpr Field kCpStalledStat2_EopdFifoNeedsScEopDone{21, 1};
inline constexpr Field kCpStalledStat2_EopdFifoNeedsWrConfirm{22, 1};
inline constexpr Field kCpStalledStat2_StrmoWrOfPrimDataPending{23, 1};
inline constexpr Field kCpStalledStat2_PipeStatsWrDataPending{24, 1};
inline constexpr Field kCpStalledStat2_AppendRdyWaitOnCsDone{25, 1};
inline constexpr Field kCpStalledStat2_AppendRdyWaitOnPsDone{26, 1};
inline constexpr Field kCpStalledStat2_AppendWaitOnWrConfirm{27, 1};
inline constexpr Field kCpStalledStat2_AppendActivePartition{28, 1};
inline constexpr Field kCpStalledStat2_AppendWaitingToSendMemwrite{29, 1};
inline constexpr Field kCpStalledStat2_SurfSyncNeedsIdleCntxs{30, 1};
inline constexpr Field kCpStalledStat2_SurfSyncNeedsAllClean{31, 1};
inline constexpr uint32_t kCpBusyStat = 0x0867C;   // 0:0x0F3F
inline constexpr Field kCpBusyStat_RegBusFifoBusy{0, 1};
inline constexpr Field kCpBusyStat_CoherCntNeqZero{6, 1};
inline constexpr Field kCpBusyStat_PfpParsingPackets{7, 1};
inline constexpr Field kCpBusyStat_MeParsingPackets{8, 1};
inline constexpr Field kCpBusyStat_RciuPfpBusy{9, 1};
inline constexpr Field kCpBusyStat_RciuMeBusy{10, 1};
inline constexpr Field kCpBusyStat_SemCmdfifoNotEmpty{12, 1};
inline constexpr Field kCpBusyStat_SemFailedAndHolding{13, 1};
inline constexpr Field kCpBusyStat_SemPollingForPass{14, 1};
inline constexpr Field kCpBusyStat_GfxContextBusy{15, 1};
inline constexpr Field kCpBusyStat_MeParserBusy{17, 1};
inline constexpr Field kCpBusyStat_EopDoneBusy{18, 1};
inline constexpr Field kCpBusyStat_StrmOutBusy{19, 1};
inline constexpr Field kCpBusyStat_PipeStatsBusy{20, 1};
inline constexpr Field kCpBusyStat_RciuCeBusy{21, 1};
inline constexpr Field kCpBusyStat_CeParsingPackets{22, 1};
inline constexpr uint32_t kCpStat = 0x08680;   // 0:0x0F40
inline constexpr Field kCpStat_RoqDbBusy{5, 1};
inline constexpr Field kCpStat_RoqCeDbBusy{6, 1};
inline constexpr Field kCpStat_RoqRingBusy{9, 1};
inline constexpr Field kCpStat_RoqIndirect1Busy{10, 1};
inline constexpr Field kCpStat_RoqIndirect2Busy{11, 1};
inline constexpr Field kCpStat_RoqStateBusy{12, 1};
inline constexpr Field kCpStat_DcBusy{13, 1};
inline constexpr Field kCpStat_Utcl2iuBusy{14, 1};
inline constexpr Field kCpStat_PfpBusy{15, 1};
inline constexpr Field kCpStat_MeqBusy{16, 1};
inline constexpr Field kCpStat_MeBusy{17, 1};
inline constexpr Field kCpStat_QueryBusy{18, 1};
inline constexpr Field kCpStat_SemaphoreBusy{19, 1};
inline constexpr Field kCpStat_InterruptBusy{20, 1};
inline constexpr Field kCpStat_SurfaceSyncBusy{21, 1};
inline constexpr Field kCpStat_DmaBusy{22, 1};
inline constexpr Field kCpStat_RciuBusy{23, 1};
inline constexpr Field kCpStat_ScratchRamBusy{24, 1};
inline constexpr Field kCpStat_GcriuBusy{25, 1};
inline constexpr Field kCpStat_CeBusy{26, 1};
inline constexpr Field kCpStat_TciuBusy{27, 1};
inline constexpr Field kCpStat_RoqCeRingBusy{28, 1};
inline constexpr Field kCpStat_RoqCeIndirect1Busy{29, 1};
inline constexpr Field kCpStat_RoqCeIndirect2Busy{30, 1};
inline constexpr Field kCpStat_CpBusy{31, 1};
inline constexpr uint32_t kCpMeHeaderDump = 0x08684;   // 0:0x0F41
inline constexpr uint32_t kCpPfpHeaderDump = 0x08688;   // 0:0x0F42
inline constexpr uint32_t kCpCeHeaderDump = 0x08690;   // 0:0x0F44
inline constexpr uint32_t kCpPfpInstrPntr = 0x08694;   // 0:0x0F45
inline constexpr Field kCpPfpInstrPntr_InstrPntr{0, 16};
inline constexpr uint32_t kCpMeInstrPntr = 0x08698;   // 0:0x0F46
inline constexpr Field kCpMeInstrPntr_InstrPntr{0, 16};
inline constexpr uint32_t kCpCeInstrPntr = 0x0869C;   // 0:0x0F47
inline constexpr Field kCpCeInstrPntr_InstrPntr{0, 16};
inline constexpr uint32_t kCpMec1InstrPntr = 0x086A0;   // 0:0x0F48
inline constexpr Field kCpMec1InstrPntr_InstrPntr{0, 16};
inline constexpr uint32_t kCpMec2InstrPntr = 0x086A4;   // 0:0x0F49
inline constexpr Field kCpMec2InstrPntr_InstrPntr{0, 16};
inline constexpr uint32_t kCpMeCntl = 0x086D8;   // 0:0x0F56
inline constexpr Field kCpMeCntl_CeInvalidateIcache{4, 1};
inline constexpr Field kCpMeCntl_PfpInvalidateIcache{6, 1};
inline constexpr Field kCpMeCntl_MeInvalidateIcache{8, 1};
inline constexpr Field kCpMeCntl_CePipe0Reset{16, 1};
inline constexpr Field kCpMeCntl_CePipe1Reset{17, 1};
inline constexpr Field kCpMeCntl_PfpPipe0Reset{18, 1};
inline constexpr Field kCpMeCntl_PfpPipe1Reset{19, 1};
inline constexpr Field kCpMeCntl_MePipe0Reset{20, 1};
inline constexpr Field kCpMeCntl_MePipe1Reset{21, 1};
inline constexpr Field kCpMeCntl_CeHalt{24, 1};
inline constexpr Field kCpMeCntl_CeStep{25, 1};
inline constexpr Field kCpMeCntl_PfpHalt{26, 1};
inline constexpr Field kCpMeCntl_PfpStep{27, 1};
inline constexpr Field kCpMeCntl_MeHalt{28, 1};
inline constexpr Field kCpMeCntl_MeStep{29, 1};
inline constexpr uint32_t kCpRb1Rptr = 0x086FC;   // 0:0x0F5F
inline constexpr Field kCpRb1Rptr_RbRptr{0, 20};
inline constexpr uint32_t kCpRb0Rptr = 0x08700;   // 0:0x0F60
inline constexpr Field kCpRb0Rptr_RbRptr{0, 20};
inline constexpr uint32_t kCpRbRptr = 0x08700;   // 0:0x0F60
inline constexpr Field kCpRbRptr_RbRptr{0, 20};
inline constexpr uint32_t kCpRbWptrDelay = 0x08704;   // 0:0x0F61
inline constexpr Field kCpRbWptrDelay_PreWriteTimer{0, 28};
inline constexpr Field kCpRbWptrDelay_PreWriteLimit{28, 4};
inline constexpr uint32_t kCpRbWptrPollCntl = 0x08708;   // 0:0x0F62
inline constexpr Field kCpRbWptrPollCntl_PollFrequency{0, 16};
inline constexpr Field kCpRbWptrPollCntl_IdlePollCount{16, 16};
inline constexpr uint32_t kVgtEsgsRingSize = 0x088C8;   // 0:0x0FD2
inline constexpr uint32_t kVgtGsvsRingSize = 0x088CC;   // 0:0x0FD3
inline constexpr uint32_t kIaUtcl1Status2 = 0x088DC;   // 0:0x0FD7
inline constexpr Field kIaUtcl1Status2_IaBusy{0, 1};
inline constexpr Field kIaUtcl1Status2_IaDmaBusy{1, 1};
inline constexpr Field kIaUtcl1Status2_IaDmaReqBusy{2, 1};
inline constexpr Field kIaUtcl1Status2_IaGrpBusy{3, 1};
inline constexpr Field kIaUtcl1Status2_IaAdcBusy{4, 1};
inline constexpr Field kIaUtcl1Status2_FaultDetected{5, 1};
inline constexpr Field kIaUtcl1Status2_RetryDetected{6, 1};
inline constexpr Field kIaUtcl1Status2_PrtDetected{7, 1};
inline constexpr Field kIaUtcl1Status2_FaultUtcl1id{8, 6};
inline constexpr Field kIaUtcl1Status2_RetryUtcl1id{16, 6};
inline constexpr Field kIaUtcl1Status2_PrtUtcl1id{24, 6};
inline constexpr uint32_t kWdUtcl1Status = 0x08910;   // 0:0x0FE4
inline constexpr Field kWdUtcl1Status_FaultDetected{0, 1};
inline constexpr Field kWdUtcl1Status_RetryDetected{1, 1};
inline constexpr Field kWdUtcl1Status_PrtDetected{2, 1};
inline constexpr Field kWdUtcl1Status_FaultUtcl1id{8, 6};
inline constexpr Field kWdUtcl1Status_RetryUtcl1id{16, 6};
inline constexpr Field kWdUtcl1Status_PrtUtcl1id{24, 6};
inline constexpr uint32_t kGePcCntl = 0x08914;   // 0:0x0FE5
inline constexpr Field kGePcCntl_PcSize{0, 16};
inline constexpr Field kGePcCntl_EnGen01LateAlloc{16, 1};
inline constexpr uint32_t kIaUtcl1Status = 0x0891C;   // 0:0x0FE7
inline constexpr Field kIaUtcl1Status_FaultDetected{0, 1};
inline constexpr Field kIaUtcl1Status_RetryDetected{1, 1};
inline constexpr Field kIaUtcl1Status_PrtDetected{2, 1};
inline constexpr Field kIaUtcl1Status_FaultUtcl1id{8, 6};
inline constexpr Field kIaUtcl1Status_RetryUtcl1id{16, 6};
inline constexpr Field kIaUtcl1Status_PrtUtcl1id{24, 6};
inline constexpr uint32_t kGeFastClks = 0x08920;   // 0:0x0FE8
inline constexpr Field kGeFastClks_Hysteresis{0, 30};
inline constexpr Field kGeFastClks_Lock{30, 1};
inline constexpr Field kGeFastClks_ForceFastClk{31, 1};
inline constexpr uint32_t kCcGcSaUnitDisable = 0x08924;   // 0:0x0FE9
inline constexpr Field kCcGcSaUnitDisable_SaDisable{8, 8};
inline constexpr uint32_t kGcUserSaUnitDisable = 0x08928;   // 0:0x0FEA
inline constexpr Field kGcUserSaUnitDisable_SaDisable{8, 8};
inline constexpr uint32_t kVgtTfRingSize = 0x08988;   // 0:0x1002
inline constexpr Field kVgtTfRingSize_Size{0, 16};
inline constexpr uint32_t kGePrivControl = 0x08990;   // 0:0x1004
inline constexpr Field kGePrivControl_DiscardLegacy{0, 1};
inline constexpr Field kGePrivControl_ClampPrimgrpSize{1, 9};
inline constexpr Field kGePrivControl_ResetOnPipelineChange{10, 1};
inline constexpr uint32_t kVgtGsMaxWaveId = 0x089A4;   // 0:0x1009
inline constexpr Field kVgtGsMaxWaveId_MaxWaveId{0, 12};
inline constexpr uint32_t kVgtHsOffchipParam = 0x089B0;   // 0:0x100C
inline constexpr Field kVgtHsOffchipParam_OffchipBuffering{0, 9};
inline constexpr Field kVgtHsOffchipParam_OffchipGranularity{9, 2};
inline constexpr uint32_t kVgtTfMemoryBase = 0x089B8;   // 0:0x100E
inline constexpr uint32_t kCcGcShaderArrayConfig = 0x089BC;   // 0:0x100F
inline constexpr Field kCcGcShaderArrayConfig_InactiveWgps{16, 16};
inline constexpr uint32_t kGcUserShaderArrayConfig = 0x089C0;   // 0:0x1010
inline constexpr Field kGcUserShaderArrayConfig_InactiveWgps{16, 16};
inline constexpr uint32_t kVgtTfMemoryBaseHi = 0x089E0;   // 0:0x1018
inline constexpr Field kVgtTfMemoryBaseHi_BaseHi{0, 8};
inline constexpr uint32_t kPaClCntlStatus = 0x08A10;   // 0:0x1024
inline constexpr Field kPaClCntlStatus_UtcFaultDetected{0, 1};
inline constexpr Field kPaClCntlStatus_UtcRetryDetected{1, 1};
inline constexpr Field kPaClCntlStatus_UtcPrtDetected{2, 1};
inline constexpr Field kPaClCntlStatus_ClBusy{31, 1};
inline constexpr uint32_t kPaClEnhance = 0x08A14;   // 0:0x1025
inline constexpr Field kPaClEnhance_ClipVtxReorderEna{0, 1};
inline constexpr Field kPaClEnhance_NumClipSeq{1, 2};
inline constexpr Field kPaClEnhance_ClippedPrimSeqStall{3, 1};
inline constexpr Field kPaClEnhance_VeNanProcDisable{4, 1};
inline constexpr Field kPaClEnhance_IgnorePipelineReset{6, 1};
inline constexpr Field kPaClEnhance_KillInnerEdgeFlags{7, 1};
inline constexpr Field kPaClEnhance_NggPaToAllSc{8, 1};
inline constexpr Field kPaClEnhance_TcLatencyTimeStampResolution{9, 2};
inline constexpr Field kPaClEnhance_NggBypassPrimFilter{11, 1};
inline constexpr Field kPaClEnhance_NggSidebandMemoryDepth{12, 2};
inline constexpr Field kPaClEnhance_NggPrimIndicesFifoDepth{14, 3};
inline constexpr Field kPaClEnhance_ProgNearClipPlaneEnable{17, 1};
inline constexpr Field kPaClEnhance_OutputSwitchToLegacyEvent{18, 1};
inline constexpr Field kPaClEnhance_NoSwitchToLegacyAfterVmidReset{19, 1};
inline constexpr Field kPaClEnhance_PolyInnerEdgeFlagDisable{20, 1};
inline constexpr Field kPaClEnhance_TcRequestPerfCntrEnable{21, 1};
inline constexpr Field kPaClEnhance_DisablePaPhIntfFineClockGate{22, 1};
inline constexpr Field kPaClEnhance_En32bitObjprimid{23, 1};
inline constexpr Field kPaClEnhance_EcoSpare3{28, 1};
inline constexpr Field kPaClEnhance_EcoSpare2{29, 1};
inline constexpr Field kPaClEnhance_EcoSpare1{30, 1};
inline constexpr Field kPaClEnhance_EcoSpare0{31, 1};
inline constexpr uint32_t kPaScBinnerEventCntl0 = 0x08B30;   // 0:0x106C
inline constexpr Field kPaScBinnerEventCntl0_SampleStreamoutstats1{2, 2};
inline constexpr Field kPaScBinnerEventCntl0_SampleStreamoutstats2{4, 2};
inline constexpr Field kPaScBinnerEventCntl0_SampleStreamoutstats3{6, 2};
inline constexpr Field kPaScBinnerEventCntl0_CacheFlushTs{8, 2};
inline constexpr Field kPaScBinnerEventCntl0_ContextDone{10, 2};
inline constexpr Field kPaScBinnerEventCntl0_CacheFlush{12, 2};
inline constexpr Field kPaScBinnerEventCntl0_CsPartialFlush{14, 2};
inline constexpr Field kPaScBinnerEventCntl0_VgtStreamoutSync{16, 2};
inline constexpr Field kPaScBinnerEventCntl0_VgtStreamoutReset{20, 2};
inline constexpr Field kPaScBinnerEventCntl0_EndOfPipeIncrDe{22, 2};
inline constexpr Field kPaScBinnerEventCntl0_EndOfPipeIbEnd{24, 2};
inline constexpr Field kPaScBinnerEventCntl0_RstPixCnt{26, 2};
inline constexpr Field kPaScBinnerEventCntl0_BreakBatch{28, 2};
inline constexpr Field kPaScBinnerEventCntl0_VsPartialFlush{30, 2};
inline constexpr uint32_t kPaScBinnerTimeoutCounter = 0x08B40;   // 0:0x1070
inline constexpr uint32_t kPaScEnhance2 = 0x08B70;   // 0:0x107C
inline constexpr Field kPaScEnhance2_EcoSpare0{0, 1};
inline constexpr Field kPaScEnhance2_EcoSpare1{1, 1};
inline constexpr Field kPaScEnhance2_EcoSpare2{2, 1};
inline constexpr Field kPaScEnhance2_EcoSpare3{3, 1};
inline constexpr Field kPaScEnhance2_EnableLpovWaveBreak{4, 1};
inline constexpr Field kPaScEnhance2_EnableFpovWaveBreak{5, 1};
inline constexpr Field kPaScEnhance2_EnableScSendDbVpzForCompoundIndexEn{6, 1};
inline constexpr Field kPaScEnhance2_EnableScSendDbVpzForEnPrimPayload{7, 1};
inline constexpr Field kPaScEnhance2_DisableBreakBatchOnGfxPipeSwitch{8, 1};
inline constexpr Field kPaScEnhance2_DisableFullTileWaveBreak{9, 1};
inline constexpr Field kPaScEnhance2_EnableVpzInjectionBeforeNullPrims{10, 1};
inline constexpr Field kPaScEnhance2_PbbTimeoutThresholdMode{11, 1};
inline constexpr Field kPaScEnhance2_DisablePackerGradFdceEnhance{12, 1};
inline constexpr Field kPaScEnhance2_DisableScSpiIntfEarlyWakeup{13, 1};
inline constexpr Field kPaScEnhance2_DisableScBciIntfEarlyWakeup{14, 1};
inline constexpr Field kPaScEnhance2_DisableExposedGtDetailRateTileCovAdj{15, 1};
inline constexpr Field kPaScEnhance2_PbbWarpClkMainClkWakeup{16, 1};
inline constexpr Field kPaScEnhance2_PbbMainClkRegBusyWakeup{17, 1};
inline constexpr Field kPaScEnhance2_DisableBreakBatchOnGfxPipelineReset{18, 1};
inline constexpr Field kPaScEnhance2_EnableBlockingWritesOfGen1Reg{19, 1};
inline constexpr Field kPaScEnhance2_EnableBlockingWritesOfGen2Reg{20, 1};
inline constexpr Field kPaScEnhance2_DisableScDbrDatapathFgcg{21, 1};
inline constexpr Field kPaScEnhance2_ProcessResetForceStileMaskToZero{23, 1};
inline constexpr Field kPaScEnhance2_DisablePbbEopInsertionForMixedBinningAndImmediate{24, 1};
inline constexpr Field kPaScEnhance2_DisableDfsmFlush{25, 1};
inline constexpr Field kPaScEnhance2_BreakWhenOneNullPrimBatch{26, 1};
inline constexpr Field kPaScEnhance2_NullPrimBreakBatchLimit{27, 3};
inline constexpr Field kPaScEnhance2_Rsvd{30, 2};
inline constexpr uint32_t kPaScEnhance3 = 0x08B94;   // 0:0x1085
inline constexpr Field kPaScEnhance3_ForcePbbWorkloadModeToZero{3, 1};
inline constexpr uint32_t kPaScEnhance = 0x08BF0;   // 0:0x109C
inline constexpr Field kPaScEnhance_EnablePaScOutOfOrder{0, 1};
inline constexpr Field kPaScEnhance_DisableScDbTileFix{1, 1};
inline constexpr Field kPaScEnhance_DisableAaMaskFullFix{2, 1};
inline constexpr Field kPaScEnhance_Enable1xmsaaSampleLocations{3, 1};
inline constexpr Field kPaScEnhance_Enable1xmsaaSampleLocCentroid{4, 1};
inline constexpr Field kPaScEnhance_DisableScissorFix{5, 1};
inline constexpr Field kPaScEnhance_SendUnlitStilesToPacker{6, 1};
inline constexpr Field kPaScEnhance_DisableDualgradPerfOptimization{7, 1};
inline constexpr Field kPaScEnhance_DisableScProcessResetPrim{8, 1};
inline constexpr Field kPaScEnhance_DisableScProcessResetSupertile{9, 1};
inline constexpr Field kPaScEnhance_DisableScProcessResetTile{10, 1};
inline constexpr Field kPaScEnhance_DisablePaScGuidance{11, 1};
inline constexpr Field kPaScEnhance_DisableEovAllCtrlOnlyCombinations{12, 1};
inline constexpr Field kPaScEnhance_EnableMulticycleBubbleFreeze{13, 1};
inline constexpr Field kPaScEnhance_DisableOutOfOrderPaScGuidance{14, 1};
inline constexpr Field kPaScEnhance_EnableOutOfOrderPolyMode{15, 1};
inline constexpr Field kPaScEnhance_DisableOutOfOrderEopSyncNullPrimsLast{16, 1};
inline constexpr Field kPaScEnhance_DisableOutOfOrderThresholdSwitching{17, 1};
inline constexpr Field kPaScEnhance_EnableOutOfOrderThresholdSwitchAtEopgOnly{18, 1};
inline constexpr Field kPaScEnhance_DisableOutOfOrderDesiredFifoEmptySwitching{19, 1};
inline constexpr Field kPaScEnhance_DisableOutOfOrderSelectedFifoEmptySwitching{20, 1};
inline constexpr Field kPaScEnhance_DisableOutOfOrderEmptySwitchingHysterysis{21, 1};
inline constexpr Field kPaScEnhance_EnableOutOfOrderDesiredFifoIsNextFeid{22, 1};
inline constexpr Field kPaScEnhance_DisableOooNoEopgSkewDesiredFifoIsCurrentFifo{23, 1};
inline constexpr Field kPaScEnhance_OooDisableEopOnFirstLivePrimHit{24, 1};
inline constexpr Field kPaScEnhance_OooDisableEopgSkewThresholdSwitching{25, 1};
inline constexpr Field kPaScEnhance_DisableEopLineStippleReset{26, 1};
inline constexpr Field kPaScEnhance_DisableVpzEopLineStippleReset{27, 1};
inline constexpr Field kPaScEnhance_IooDisableScanUnselectedFifosForDualGfxRingChange{28, 1};
inline constexpr Field kPaScEnhance_OooUseAbsoluteFifoCountInThresholdSwitching{29, 1};
inline constexpr uint32_t kPaScEnhance1 = 0x08BF4;   // 0:0x109D
inline constexpr Field kPaScEnhance1_RealignDquadsOverrideEnable{0, 1};
inline constexpr Field kPaScEnhance1_RealignDquadsOverride{1, 2};
inline constexpr Field kPaScEnhance1_DisableScBinning{3, 1};
inline constexpr Field kPaScEnhance1_BypassPbb{4, 1};
inline constexpr Field kPaScEnhance1_EcoSpare0{5, 1};
inline constexpr Field kPaScEnhance1_EcoSpare1{6, 1};
inline constexpr Field kPaScEnhance1_EcoSpare2{7, 1};
inline constexpr Field kPaScEnhance1_EcoSpare3{8, 1};
inline constexpr Field kPaScEnhance1_DisableScProcessResetPbb{9, 1};
inline constexpr Field kPaScEnhance1_DisablePbbScissorOpt{10, 1};
inline constexpr Field kPaScEnhance1_EnableDfsmFlushEventToFlushPopsCam{11, 1};
inline constexpr Field kPaScEnhance1_DisableScDbTileIntfFineClockGate{14, 1};
inline constexpr Field kPaScEnhance1_DisableScPipelineResetLegacyModeTransition{15, 1};
inline constexpr Field kPaScEnhance1_DisablePackerOdcEnhance{16, 1};
inline constexpr Field kPaScEnhance1_AllowScaleLineWidthPadWithBinning{17, 1};
inline constexpr Field kPaScEnhance1_OptimalBinSelection{18, 1};
inline constexpr Field kPaScEnhance1_DisableForceSopAllEvents{19, 1};
inline constexpr Field kPaScEnhance1_DisablePbbClkOptimization{20, 1};
inline constexpr Field kPaScEnhance1_DisablePbbScissorClkOptimization{21, 1};
inline constexpr Field kPaScEnhance1_DisablePbbBinningClkOptimization{22, 1};
inline constexpr Field kPaScEnhance1_DisableIntfCg{23, 1};
inline constexpr Field kPaScEnhance1_IooDisableEopOnFirstLivePrimHit{24, 1};
inline constexpr Field kPaScEnhance1_DisableShaderProfilingForPower{25, 1};
inline constexpr Field kPaScEnhance1_FlushOnBinningTransition{26, 1};
inline constexpr Field kPaScEnhance1_DisableQuadProcFdceEnhance{27, 1};
inline constexpr Field kPaScEnhance1_DisableScPsPaArbiterFix{28, 1};
inline constexpr Field kPaScEnhance1_DisableScPsPaArbiterFix1{29, 1};
inline constexpr Field kPaScEnhance1_PassVpzEventToSpi{30, 1};
inline constexpr uint32_t kSqConfig = 0x08C00;   // 0:0x10A0
inline constexpr Field kSqConfig_Unused{0, 7};
inline constexpr Field kSqConfig_OverrideLdsIdxBusy{11, 1};
inline constexpr Field kSqConfig_VgprSwizzleEn{12, 1};
inline constexpr Field kSqConfig_LdsBusyHysteresisCnt{13, 2};
inline constexpr Field kSqConfig_SpBusyHysteresisCnt{15, 2};
inline constexpr Field kSqConfig_EnableHiprioOnExpRdyVs{18, 1};
inline constexpr Field kSqConfig_PrioValOnExpRdyVs{19, 2};
inline constexpr Field kSqConfig_ReplaySleepCnt{21, 7};
inline constexpr Field kSqConfig_DisableSpRedundantThreadGating{29, 1};
inline constexpr Field kSqConfig_TaBusyHysteresisCnt{30, 2};
inline constexpr uint32_t kLdsConfig = 0x08C08;   // 0:0x10A2
inline constexpr Field kLdsConfig_AddrOutOfRangeReporting{0, 1};
inline constexpr uint32_t kShMemBases = 0x08C28;   // 0:0x10AA
inline constexpr Field kShMemBases_PrivateBase{0, 16};
inline constexpr Field kShMemBases_SharedBase{16, 16};
inline constexpr uint32_t kSqArbConfig = 0x08C30;   // 0:0x10AC
inline constexpr Field kSqArbConfig_WgRrInterval{0, 2};
inline constexpr Field kSqArbConfig_FwdProgInterval{4, 2};
inline constexpr Field kSqArbConfig_DisableSecondTry{8, 1};
inline constexpr uint32_t kShMemConfig = 0x08C34;   // 0:0x10AD
inline constexpr Field kShMemConfig_AddressMode{0, 1};
inline constexpr Field kShMemConfig_AlignmentMode{2, 2};
inline constexpr Field kShMemConfig_DefaultMtype{4, 3};
inline constexpr Field kShMemConfig_RetryMode{12, 2};
inline constexpr Field kShMemConfig_InitialInstPrefetch{14, 2};
inline constexpr Field kShMemConfig_NoPrefetchAcrossPage{16, 1};
inline constexpr Field kShMemConfig_IllegalInstCheckDisable{17, 1};
inline constexpr Field kShMemConfig_IcacheUseGl1{18, 1};
inline constexpr uint32_t kSqgUtcl0Status = 0x08C64;   // 0:0x10B9
inline constexpr Field kSqgUtcl0Status_FaultDetected{0, 1};
inline constexpr Field kSqgUtcl0Status_RetryDetected{1, 1};
inline constexpr Field kSqgUtcl0Status_PrtDetected{2, 1};
inline constexpr Field kSqgUtcl0Status_Unused{8, 24};
inline constexpr uint32_t kSqgConfig = 0x08C68;   // 0:0x10BA
inline constexpr Field kSqgConfig_Utcl0PrefetchPage{0, 4};
inline constexpr Field kSqgConfig_Utcl0RetryTimer{4, 7};
inline constexpr uint32_t kSqIndIndex = 0x08DE0;   // 0:0x1118
inline constexpr Field kSqIndIndex_WaveId{0, 5};
inline constexpr Field kSqIndIndex_WorkitemId{5, 6};
inline constexpr Field kSqIndIndex_AutoIncr{11, 1};
inline constexpr Field kSqIndIndex_Index{16, 16};
inline constexpr uint32_t kSqIndData = 0x08DE4;   // 0:0x1119
inline constexpr uint32_t kSqcIcacheUtcl0Status = 0x08F5C;   // 0:0x1177
inline constexpr Field kSqcIcacheUtcl0Status_FaultDetected{0, 1};
inline constexpr Field kSqcIcacheUtcl0Status_RetryDetected{1, 1};
inline constexpr Field kSqcIcacheUtcl0Status_PrtDetected{2, 1};
inline constexpr uint32_t kSqcDcacheUtcl0Status = 0x08F60;   // 0:0x1178
inline constexpr Field kSqcDcacheUtcl0Status_FaultDetected{0, 1};
inline constexpr Field kSqcDcacheUtcl0Status_RetryDetected{1, 1};
inline constexpr Field kSqcDcacheUtcl0Status_PrtDetected{2, 1};
inline constexpr uint32_t kSxDebug1 = 0x09060;   // 0:0x11B8
inline constexpr Field kSxDebug1_SxDbQuadCredit{0, 7};
inline constexpr Field kSxDebug1_DisableBlendOptDontRdDst{8, 1};
inline constexpr Field kSxDebug1_DisableBlendOptBypass{9, 1};
inline constexpr Field kSxDebug1_DisableBlendOptDiscardPixel{10, 1};
inline constexpr Field kSxDebug1_DisableQuadPairOpt{11, 1};
inline constexpr Field kSxDebug1_DisablePixEnZeroOpt{12, 1};
inline constexpr Field kSxDebug1_DisableRepFgcg{13, 1};
inline constexpr Field kSxDebug1_EnableSamePcGdsCgts{14, 1};
inline constexpr Field kSxDebug1_DisableRamFgcg{15, 1};
inline constexpr Field kSxDebug1_PcDisableSameAddrOpt{16, 1};
inline constexpr Field kSxDebug1_DisableColValReadOpt{17, 1};
inline constexpr Field kSxDebug1_DebugData{18, 14};
inline constexpr uint32_t kSpiStartPhase = 0x090EC;   // 0:0x11DB
inline constexpr Field kSpiStartPhase_PcXPhaseSe0{0, 2};
inline constexpr Field kSpiStartPhase_PcXPhaseSe1{2, 2};
inline constexpr Field kSpiStartPhase_PcXPhaseSe2{4, 2};
inline constexpr Field kSpiStartPhase_PcXPhaseSe3{6, 2};
inline constexpr uint32_t kSpiConfigCntl = 0x09100;   // 0:0x11E0
inline constexpr Field kSpiConfigCntl_GprWritePriority{0, 21};
inline constexpr Field kSpiConfigCntl_ExpPriorityOrder{21, 3};
inline constexpr Field kSpiConfigCntl_EnableSqgTopEvents{24, 1};
inline constexpr Field kSpiConfigCntl_EnableSqgBopEvents{25, 1};
inline constexpr Field kSpiConfigCntl_RsrcMgmtReset{26, 1};
inline constexpr Field kSpiConfigCntl_TtraceStallAll{27, 1};
inline constexpr Field kSpiConfigCntl_AllocArbLruEna{28, 1};
inline constexpr Field kSpiConfigCntl_ExpArbLruEna{29, 1};
inline constexpr Field kSpiConfigCntl_PsPkrPriorityCntl{30, 2};
inline constexpr uint32_t kSpiConfigCntl1 = 0x0913C;   // 0:0x11EF
inline constexpr Field kSpiConfigCntl1_VtxDoneDelay{0, 4};
inline constexpr Field kSpiConfigCntl1_InterpOnePrimPerRow{4, 1};
inline constexpr Field kSpiConfigCntl1_PcLimitEnable{5, 2};
inline constexpr Field kSpiConfigCntl1_PcLimitStrict{7, 1};
inline constexpr Field kSpiConfigCntl1_CrcSimdIdWaddrDisable{8, 1};
inline constexpr Field kSpiConfigCntl1_LbpwCuChkMode{9, 1};
inline constexpr Field kSpiConfigCntl1_LbpwCuChkCnt{10, 4};
inline constexpr Field kSpiConfigCntl1_CscPwrSaveDisable{14, 1};
inline constexpr Field kSpiConfigCntl1_CsgPwrSaveDisable{15, 1};
inline constexpr Field kSpiConfigCntl1_MaxVtxSyncCnt{16, 5};
inline constexpr Field kSpiConfigCntl1_EnUserAccum{21, 1};
inline constexpr uint32_t kTaCntlAux = 0x09508;   // 0:0x12E2
inline constexpr Field kTaCntlAux_ScoalDswizzleN{0, 1};
inline constexpr Field kTaCntlAux_DerivAdjustDis{4, 1};
inline constexpr Field kTaCntlAux_TfaultEnOverride{5, 1};
inline constexpr Field kTaCntlAux_GatherhDstSel{6, 1};
inline constexpr Field kTaCntlAux_DisableGather4BcSwizzle{7, 1};
inline constexpr Field kTaCntlAux_AnisoMagStepClamp{8, 1};
inline constexpr Field kTaCntlAux_AutoAlignFormat{9, 1};
inline constexpr Field kTaCntlAux_AnisoHalfThresh{10, 2};
inline constexpr Field kTaCntlAux_AnisoErrorFpVbias{12, 1};
inline constexpr Field kTaCntlAux_AnisoStepOrder{13, 1};
inline constexpr Field kTaCntlAux_AnisoStep{14, 1};
inline constexpr Field kTaCntlAux_MinmagUnnorm{15, 1};
inline constexpr Field kTaCntlAux_AnisoWeightMode{16, 1};
inline constexpr Field kTaCntlAux_AnisoRatioLut{17, 1};
inline constexpr Field kTaCntlAux_AnisoTap{18, 1};
inline constexpr Field kTaCntlAux_DeterminismReservedDisable{20, 1};
inline constexpr Field kTaCntlAux_DeterminismOpcodeStrictDisable{21, 1};
inline constexpr Field kTaCntlAux_DeterminismMiscDisable{22, 1};
inline constexpr Field kTaCntlAux_DeterminismSampleCDfmtDisable{23, 1};
inline constexpr Field kTaCntlAux_DeterminismSamplerMsaaDisable{24, 1};
inline constexpr Field kTaCntlAux_DeterminismWriteopReadfmtDisable{25, 1};
inline constexpr Field kTaCntlAux_DeterminismDfmtNfmtDisable{26, 1};
inline constexpr Field kTaCntlAux_DisableDwordX2Coalesce{27, 1};
inline constexpr Field kTaCntlAux_CubemapSliceClamp{28, 1};
inline constexpr Field kTaCntlAux_TruncSmallNeg{29, 1};
inline constexpr Field kTaCntlAux_ArrayRoundMode{30, 2};
inline constexpr uint32_t kGdsProtectionFault = 0x0970C;   // 0:0x1363
inline constexpr Field kGdsProtectionFault_WriteDis{0, 1};
inline constexpr Field kGdsProtectionFault_FaultDetected{1, 1};
inline constexpr Field kGdsProtectionFault_Grbm{2, 1};
inline constexpr Field kGdsProtectionFault_ShId{3, 3};
inline constexpr Field kGdsProtectionFault_CuId{6, 4};
inline constexpr Field kGdsProtectionFault_SimdId{10, 2};
inline constexpr Field kGdsProtectionFault_WaveId{12, 4};
inline constexpr Field kGdsProtectionFault_Address{16, 16};
inline constexpr uint32_t kGdsVmProtectionFault = 0x09710;   // 0:0x1364
inline constexpr Field kGdsVmProtectionFault_WriteDis{0, 1};
inline constexpr Field kGdsVmProtectionFault_FaultDetected{1, 1};
inline constexpr Field kGdsVmProtectionFault_Gws{2, 1};
inline constexpr Field kGdsVmProtectionFault_Oa{3, 1};
inline constexpr Field kGdsVmProtectionFault_Grbm{4, 1};
inline constexpr Field kGdsVmProtectionFault_Unused1{6, 2};
inline constexpr Field kGdsVmProtectionFault_Vmid{8, 4};
inline constexpr Field kGdsVmProtectionFault_Unused2{12, 4};
inline constexpr Field kGdsVmProtectionFault_Address{16, 16};
inline constexpr uint32_t kDbDebug = 0x09830;   // 0:0x13AC
inline constexpr Field kDbDebug_DebugStencilCompressDisable{0, 1};
inline constexpr Field kDbDebug_DebugDepthCompressDisable{1, 1};
inline constexpr Field kDbDebug_FetchFullZTile{2, 1};
inline constexpr Field kDbDebug_FetchFullStencilTile{3, 1};
inline constexpr Field kDbDebug_ForceZMode{4, 2};
inline constexpr Field kDbDebug_DebugForceDepthRead{6, 1};
inline constexpr Field kDbDebug_DebugForceStencilRead{7, 1};
inline constexpr Field kDbDebug_DebugForceHizEnable{8, 2};
inline constexpr Field kDbDebug_DebugForceHisEnable0{10, 2};
inline constexpr Field kDbDebug_DebugForceHisEnable1{12, 2};
inline constexpr Field kDbDebug_DebugFastZDisable{14, 1};
inline constexpr Field kDbDebug_DebugFastStencilDisable{15, 1};
inline constexpr Field kDbDebug_DebugNoopCullDisable{16, 1};
inline constexpr Field kDbDebug_DisableSummSquads{17, 1};
inline constexpr Field kDbDebug_DepthCacheForceMiss{18, 1};
inline constexpr Field kDbDebug_DebugForceFullZRange{19, 2};
inline constexpr Field kDbDebug_NeverFreeZOnly{21, 1};
inline constexpr Field kDbDebug_ZpassCountsLookAtPipeStatEvents{22, 1};
inline constexpr Field kDbDebug_DisableVportZplaneOptimization{23, 1};
inline constexpr Field kDbDebug_DecompressAfterNZplanes{24, 4};
inline constexpr Field kDbDebug_OneFreeInFlight{28, 1};
inline constexpr Field kDbDebug_ForceMissIfNotInflight{29, 1};
inline constexpr Field kDbDebug_DisableDepthSurfaceSync{30, 1};
inline constexpr Field kDbDebug_DisableHtileSurfaceSync{31, 1};
inline constexpr uint32_t kDbDebug2 = 0x09834;   // 0:0x13AD
inline constexpr Field kDbDebug2_AllowCompzByteMasking{0, 1};
inline constexpr Field kDbDebug2_DisableTcZrangeL0Cache{1, 1};
inline constexpr Field kDbDebug2_DisableTcMaskL0Cache{2, 1};
inline constexpr Field kDbDebug2_DtrRoundRobinArb{3, 1};
inline constexpr Field kDbDebug2_DtrPrezStallsForEtfRoom{4, 1};
inline constexpr Field kDbDebug2_DisablePrezlFifoStall{5, 1};
inline constexpr Field kDbDebug2_DisablePrezlFifoStallRez{6, 1};
inline constexpr Field kDbDebug2_EnableViewportStallOnAll{7, 1};
inline constexpr Field kDbDebug2_OptimizeHizMatchesFbDisable{8, 1};
inline constexpr Field kDbDebug2_ClkOffDelay{9, 5};
inline constexpr Field kDbDebug2_DisableTileCoveredForPsIter{14, 1};
inline constexpr Field kDbDebug2_FullTileCacheEvictOnHalfFull{15, 1};
inline constexpr Field kDbDebug2_DisableHtilePairedPipes{16, 1};
inline constexpr Field kDbDebug2_DisableNullEotForwarding{17, 1};
inline constexpr Field kDbDebug2_DisableDttDataForwarding{18, 1};
inline constexpr Field kDbDebug2_DisableQuadCoherencyStall{19, 1};
inline constexpr Field kDbDebug2_FullTileWaveBreakMode{20, 2};
inline constexpr Field kDbDebug2_DualPipeRezStallManualControl{22, 1};
inline constexpr Field kDbDebug2_DualPipeRezStallSelectNew{23, 1};
inline constexpr Field kDbDebug2_ForceIterate256{24, 2};
inline constexpr Field kDbDebug2_DisableVrObjPrimId{26, 1};
inline constexpr Field kDbDebug2_DisableVrPsInvoke{27, 1};
inline constexpr Field kDbDebug2_EnablePrezOfRezSumm{28, 1};
inline constexpr Field kDbDebug2_DisablePrezlViewportStall{29, 1};
inline constexpr Field kDbDebug2_DisableSingleStencilQuadSumm{30, 1};
inline constexpr Field kDbDebug2_DisableWriteStallOnRdwrConflict{31, 1};
inline constexpr uint32_t kDbDebug3 = 0x09838;   // 0:0x13AE
inline constexpr Field kDbDebug3_DisableClearZrangeCorrection{0, 1};
inline constexpr Field kDbDebug3_DisableReloadContextDrawData{1, 1};
inline constexpr Field kDbDebug3_ForceDbIsGood{2, 1};
inline constexpr Field kDbDebug3_DisableTlSsoNullSuppression{3, 1};
inline constexpr Field kDbDebug3_DisableHizOnVportClamp{4, 1};
inline constexpr Field kDbDebug3_EqaaInterpolateCompZ{5, 1};
inline constexpr Field kDbDebug3_EqaaInterpolateSrcZ{6, 1};
inline constexpr Field kDbDebug3_DisableTcpCamBypass{7, 1};
inline constexpr Field kDbDebug3_DisableZcmpDirtySuppression{8, 1};
inline constexpr Field kDbDebug3_DisableRedundantPlaneFlushesOpt{9, 1};
inline constexpr Field kDbDebug3_DisableRecompTo1zplaneWithoutFastop{10, 1};
inline constexpr Field kDbDebug3_EnableIncoherentEqaaReads{11, 1};
inline constexpr Field kDbDebug3_DisableOpZDataForwarding{12, 1};
inline constexpr Field kDbDebug3_DisableOpDfBypass{13, 1};
inline constexpr Field kDbDebug3_DisableOpDfWriteCombine{14, 1};
inline constexpr Field kDbDebug3_DisableOpDfDirectFeedback{15, 1};
inline constexpr Field kDbDebug3_DisableSlocsPerCtxtMatch{16, 1};
inline constexpr Field kDbDebug3_SlowPrezToA2mOmaskRate{17, 1};
inline constexpr Field kDbDebug3_DisableOpSDataForwarding{18, 1};
inline constexpr Field kDbDebug3_DisableTcUpdateWriteCombine{19, 1};
inline constexpr Field kDbDebug3_DisableHzTcWriteCombine{20, 1};
inline constexpr Field kDbDebug3_EnableRecompZdirtySuppressionOpt{21, 1};
inline constexpr Field kDbDebug3_EnableTcMaRoundRobinArb{22, 1};
inline constexpr Field kDbDebug3_DisableRamReadSuppresionOnFwd{23, 1};
inline constexpr Field kDbDebug3_DisableEqaaA2mPerfOpt{24, 1};
inline constexpr Field kDbDebug3_DisableDiDtStall{25, 1};
inline constexpr Field kDbDebug3_EnableDbProcessReset{26, 1};
inline constexpr Field kDbDebug3_DisableOverrasterizationFix{27, 1};
inline constexpr Field kDbDebug3_DontInsertContextSuspend{28, 1};
inline constexpr Field kDbDebug3_DeleteContextSuspend{29, 1};
inline constexpr Field kDbDebug3_DisableTsWriteL0{30, 1};
inline constexpr Field kDbDebug3_DisableMultidtagFlPanicRequirement{31, 1};
inline constexpr uint32_t kDbDebug4 = 0x0983C;   // 0:0x13AF
inline constexpr Field kDbDebug4_DisableQcZMaskSummation{0, 1};
inline constexpr Field kDbDebug4_DisableQcStencilMaskSummation{1, 1};
inline constexpr Field kDbDebug4_DisableResummToSingleStencil{2, 1};
inline constexpr Field kDbDebug4_DisablePrezPostzDtileConflictStall{3, 1};
inline constexpr Field kDbDebug4_DisableSeparateOpPipeClk{4, 1};
inline constexpr Field kDbDebug4_DisableSeparateDfsmClk{5, 1};
inline constexpr Field kDbDebug4_AlwaysOnRmiClkEn{6, 1};
inline constexpr Field kDbDebug4_EnableDbcbSlowFormatCollapse{7, 1};
inline constexpr Field kDbDebug4_DfsmConvertPassthroughToBypass{8, 1};
inline constexpr Field kDbDebug4_DisableUnmappedZIndicator{9, 1};
inline constexpr Field kDbDebug4_DisableUnmappedSIndicator{10, 1};
inline constexpr Field kDbDebug4_DisableUnmappedHIndicator{11, 1};
inline constexpr Field kDbDebug4_EnableA2mDquadOptimization{12, 1};
inline constexpr Field kDbDebug4_DisableDttFastHtilenackLookup{13, 1};
inline constexpr Field kDbDebug4_DisableRescheckMemcoherOptimization{14, 1};
inline constexpr Field kDbDebug4_DisableDynamicRamLightSleepMode{15, 1};
inline constexpr Field kDbDebug4_DisableHizTsCollisionDetect{16, 1};
inline constexpr Field kDbDebug4_DisableLastOfBurstOnAccumAllEot{17, 1};
inline constexpr Field kDbDebug4_DisableLastOfBurstOnFlushChunk0AllDone{18, 1};
inline constexpr Field kDbDebug4_EnableCzOverflowTestmode{19, 1};
inline constexpr Field kDbDebug4_DisableLatezNoExportPowerSaving{20, 1};
inline constexpr Field kDbDebug4_DisableMccBurstFifo{21, 1};
inline constexpr Field kDbDebug4_DisableMccBurstFifoConflict{22, 1};
inline constexpr Field kDbDebug4_DisableWrMemBurstFlfConsecutiveCheck{23, 1};
inline constexpr Field kDbDebug4_WrMemBurstCtl{24, 3};
inline constexpr Field kDbDebug4_DisableWrMemBurstPooling{27, 1};
inline constexpr Field kDbDebug4_DisableRdMemBurst{28, 1};
inline constexpr Field kDbDebug4_LateAckScoreboardNew{29, 1};
inline constexpr Field kDbDebug4_LateAckScoreboardMultipleSlot{30, 1};
inline constexpr Field kDbDebug4_LateAckPsdEopGfx9Method{31, 1};
inline constexpr uint32_t kDbLastOfBurstConfig = 0x09868;   // 0:0x13BA
inline constexpr Field kDbLastOfBurstConfig_Maxburst{0, 8};
inline constexpr Field kDbLastOfBurstConfig_Timeout{8, 3};
inline constexpr Field kDbLastOfBurstConfig_DbcbLobSwitchTimeout{11, 7};
inline constexpr Field kDbLastOfBurstConfig_EnableFgDefaultTimeout{18, 1};
inline constexpr Field kDbLastOfBurstConfig_DisableMccBurstCountResetOnLob{19, 1};
inline constexpr Field kDbLastOfBurstConfig_DisableFlqLobEvery256b{20, 1};
inline constexpr Field kDbLastOfBurstConfig_DisableZcacheFlOpEvenArb{21, 1};
inline constexpr Field kDbLastOfBurstConfig_DisableMccBurstForceFlushBeforeFifo{22, 1};
inline constexpr Field kDbLastOfBurstConfig_EnableTimeoutDkgLobGen{23, 1};
inline constexpr Field kDbLastOfBurstConfig_EnableTimeoutLpfLobGen{24, 1};
inline constexpr Field kDbLastOfBurstConfig_EnableTimeoutCbLobGen{25, 1};
inline constexpr Field kDbLastOfBurstConfig_EnableTimeoutFlBurst{26, 1};
inline constexpr Field kDbLastOfBurstConfig_EnableTimeoutFgLobFwdr{27, 1};
inline constexpr Field kDbLastOfBurstConfig_EnableTimeoutRdBaAccum{28, 1};
inline constexpr Field kDbLastOfBurstConfig_BypassSortRdBa{29, 1};
inline constexpr Field kDbLastOfBurstConfig_DisableRdBurst{30, 1};
inline constexpr Field kDbLastOfBurstConfig_LegacyLobInsertEn{31, 1};
inline constexpr uint32_t kDbExceptionControl = 0x0987C;   // 0:0x13BF
inline constexpr Field kDbExceptionControl_EarlyZPanicDisable{0, 1};
inline constexpr Field kDbExceptionControl_LateZPanicDisable{1, 1};
inline constexpr Field kDbExceptionControl_ReZPanicDisable{2, 1};
inline constexpr Field kDbExceptionControl_AutoFlushHtile{3, 1};
inline constexpr Field kDbExceptionControl_AutoFlushQuad{4, 1};
inline constexpr Field kDbExceptionControl_ExtraBitsGroupA{5, 3};
inline constexpr Field kDbExceptionControl_ForceSummarize{8, 4};
inline constexpr Field kDbExceptionControl_ExtraBitsGroupB{12, 12};
inline constexpr Field kDbExceptionControl_DtagWatermark{24, 7};
inline constexpr uint32_t kDbDfsmTilesInFlight = 0x098C8;   // 0:0x13D2
inline constexpr Field kDbDfsmTilesInFlight_HighWatermark{0, 16};
inline constexpr uint32_t kCcRbBackendDisable = 0x098F4;   // 0:0x13DD
inline constexpr Field kCcRbBackendDisable_BackendDisable{16, 8};
inline constexpr uint32_t kGbAddrConfig = 0x098F8;   // 0:0x13DE
inline constexpr Field kGbAddrConfig_NumPipes{0, 3};
inline constexpr Field kGbAddrConfig_PipeInterleaveSize{3, 3};
inline constexpr Field kGbAddrConfig_MaxCompressedFrags{6, 2};
inline constexpr Field kGbAddrConfig_NumPkrs{8, 3};
inline constexpr Field kGbAddrConfig_NumShaderEngines{19, 2};
inline constexpr Field kGbAddrConfig_NumRbPerSe{26, 2};
inline constexpr uint32_t kCbHwControl4 = 0x09A08;   // 0:0x1422
inline constexpr Field kCbHwControl4_ColorCacheFetchNumClsLog2{0, 3};
inline constexpr Field kCbHwControl4_FmaskCacheFetchNumClsLog2{3, 2};
inline constexpr Field kCbHwControl4_DisableUseOfQuadScoreboard{5, 1};
inline constexpr Field kCbHwControl4_DisableCmaskClockGating{6, 1};
inline constexpr Field kCbHwControl4_DisableFmaskClockGating{7, 1};
inline constexpr Field kCbHwControl4_DisableColorClockGating{8, 1};
inline constexpr Field kCbHwControl4_DisableQsbAaMode{9, 1};
inline constexpr Field kCbHwControl4_DisableQsbWaitForScore{10, 1};
inline constexpr Field kCbHwControl4_DisableQsbFragGt0{11, 1};
inline constexpr Field kCbHwControl4_ReverseKeyxfrRdPriority{12, 1};
inline constexpr Field kCbHwControl4_DisableKeyxfrHitReturns{13, 1};
inline constexpr Field kCbHwControl4_DisableBcColorCachePrefetch{14, 1};
inline constexpr Field kCbHwControl4_DisableMaWaitForLast{15, 1};
inline constexpr Field kCbHwControl4_DisableQsbSpeculative{16, 1};
inline constexpr Field kCbHwControl4_QsbWaitForScore{17, 5};
inline constexpr Field kCbHwControl4_DisableTileFgcg{22, 1};
inline constexpr Field kCbHwControl4_DisableLquadFgcg{23, 1};
inline constexpr Field kCbHwControl4_FcQsbFifoDepth{24, 8};
inline constexpr uint32_t kCbHwControl3 = 0x09A0C;   // 0:0x1423
inline constexpr Field kCbHwControl3_DisableSlowModeEmptyHalfQuadKill{0, 1};
inline constexpr Field kCbHwControl3_RamAddressConflictsDisallowed{1, 1};
inline constexpr Field kCbHwControl3_DisableFastClearFetchOpt{2, 1};
inline constexpr Field kCbHwControl3_DisableQuadMarkerDropStop{3, 1};
inline constexpr Field kCbHwControl3_DisableOverwriteCombinerCamClr{4, 1};
inline constexpr Field kCbHwControl3_DisableCcCacheOvwrStatusAccum{5, 1};
inline constexpr Field kCbHwControl3_DisableCcCachePanicGating{7, 1};
inline constexpr Field kCbHwControl3_DisableOverwriteCombinerTargetMaskValidation{8, 1};
inline constexpr Field kCbHwControl3_SplitAllFastModeTransfers{9, 1};
inline constexpr Field kCbHwControl3_DisableShaderBlendOpts{10, 1};
inline constexpr Field kCbHwControl3_DisableCmaskLastQuadInsertion{11, 1};
inline constexpr Field kCbHwControl3_DisableRop3FixesOfBug511967{12, 1};
inline constexpr Field kCbHwControl3_DisableRop3FixesOfBug520657{13, 1};
inline constexpr Field kCbHwControl3_DisableOcFixesOfBug522542{14, 1};
inline constexpr Field kCbHwControl3_ForceRmiLastHigh{15, 1};
inline constexpr Field kCbHwControl3_ForceRmiClkenHigh{16, 1};
inline constexpr Field kCbHwControl3_DisableEarlyWracksCc{17, 1};
inline constexpr Field kCbHwControl3_DisableEarlyWracksFc{18, 1};
inline constexpr Field kCbHwControl3_DisableEarlyWracksDc{19, 1};
inline constexpr Field kCbHwControl3_DisableEarlyWracksCm{20, 1};
inline constexpr Field kCbHwControl3_DisableNackProcessingCc{21, 1};
inline constexpr Field kCbHwControl3_DisableNackProcessingFc{22, 1};
inline constexpr Field kCbHwControl3_DisableNackProcessingDc{23, 1};
inline constexpr Field kCbHwControl3_DisableNackProcessingCm{24, 1};
inline constexpr Field kCbHwControl3_DisableNackColorRdWrOpt{25, 1};
inline constexpr Field kCbHwControl3_DisableBlenderClockGating{26, 1};
inline constexpr Field kCbHwControl3_DisableDualsrcWithObjprimidFix{27, 1};
inline constexpr Field kCbHwControl3_DisableFmaskNofetchOpt{30, 1};
inline constexpr Field kCbHwControl3_DisableFmaskNofetchOptBc{31, 1};
inline constexpr uint32_t kGcUserRbBackendDisable = 0x09B7C;   // 0:0x147F
inline constexpr Field kGcUserRbBackendDisable_BackendDisable{16, 8};
inline constexpr uint32_t kRmiUtcl1Status = 0x09E5C;   // 0:0x1537
inline constexpr Field kRmiUtcl1Status_FaultDetected{0, 1};
inline constexpr Field kRmiUtcl1Status_RetryDetected{1, 1};
inline constexpr Field kRmiUtcl1Status_PrtDetected{2, 1};
inline constexpr uint32_t kRmiSpare = 0x09E7C;   // 0:0x153F
inline constexpr Field kRmiSpare_RmiArbiterStallTimerEnabledAllowStreaming{0, 1};
inline constexpr Field kRmiSpare_Rmi2Gl1128bReadDisable{1, 1};
inline constexpr Field kRmiSpare_Rmi2Gl1RepeaterFgcgDisable{2, 1};
inline constexpr Field kRmiSpare_Rmi2RbRepeaterFgcgDisable{3, 1};
inline constexpr Field kRmiSpare_EarlyWriteAckEnableCRwNoaResolveDis{4, 1};
inline constexpr Field kRmiSpare_RmiReorderBypassChannelDis{5, 1};
inline constexpr Field kRmiSpare_SpareBit6{6, 1};
inline constexpr Field kRmiSpare_SpareBit7{7, 1};
inline constexpr Field kRmiSpare_NofillRmiCidCc{8, 1};
inline constexpr Field kRmiSpare_NofillRmiCidFc{9, 1};
inline constexpr Field kRmiSpare_NofillRmiCidCm{10, 1};
inline constexpr Field kRmiSpare_NofillRmiCidDc{11, 1};
inline constexpr Field kRmiSpare_NofillRmiCidZ{12, 1};
inline constexpr Field kRmiSpare_NofillRmiCidS{13, 1};
inline constexpr Field kRmiSpare_NofillRmiCidTile{14, 1};
inline constexpr Field kRmiSpare_SpareBit150{15, 1};
inline constexpr Field kRmiSpare_ArbiterAddressMask{16, 16};
inline constexpr uint32_t kGcrGeneralCntl = 0x09F8C;   // 0:0x1583
inline constexpr Field kGcrGeneralCntl_Force4kL2Resp{0, 1};
inline constexpr Field kGcrGeneralCntl_ReduceHalfMainWq{1, 1};
inline constexpr Field kGcrGeneralCntl_ReduceHalfPhyWq{2, 1};
inline constexpr Field kGcrGeneralCntl_ForceInvAll{3, 1};
inline constexpr Field kGcrGeneralCntl_HiPriorityCntl{4, 2};
inline constexpr Field kGcrGeneralCntl_HiPriorityDisable{6, 1};
inline constexpr Field kGcrGeneralCntl_BigPageFilterDisable{7, 1};
inline constexpr Field kGcrGeneralCntl_PerfCntrEnable{8, 1};
inline constexpr Field kGcrGeneralCntl_ForceSingleWq{9, 1};
inline constexpr Field kGcrGeneralCntl_Utcl2ReqPerm{10, 3};
inline constexpr Field kGcrGeneralCntl_TargetMgcgClkenDis{13, 1};
inline constexpr Field kGcrGeneralCntl_MixedRangeModeDis{14, 1};
inline constexpr Field kGcrGeneralCntl_Enable16kUtcl2Req{15, 1};
inline constexpr Field kGcrGeneralCntl_ClientId{20, 9};
inline constexpr uint32_t kUtcl1Ctrl = 0x09FA0;   // 0:0x1588
inline constexpr Field kUtcl1Ctrl_Utcl1SmallPageSize{0, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1LargePageSize{1, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1CacheCoreBypass{2, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1TcpBypass{3, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1SqciBypass{4, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1SqcdBypass{5, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1RmiBypass{6, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1SqgBypass{7, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1RmiDedicatedCacheCore{8, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1ForceRangeInvToVmid{9, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1ForceInvAll{10, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1ForceInvAllDone{11, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1Utcl2FgcgRepeatersOverride{12, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1InvFilter2m{13, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1RangeInvForceChkAll{14, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1MhInvFragSizeOverride{18, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1CacheWritePerm{19, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1MhCamDuplicate4kFilter{20, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1MhDisableDuplicates{21, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1MhDisableRequestSquashing{22, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1MhDisableRecentBuffer{23, 1};
inline constexpr Field kUtcl1Ctrl_Utcl1MissCcPriority{24, 2};
inline constexpr Field kUtcl1Ctrl_Utcl1ReduceCcSize{26, 2};
inline constexpr Field kUtcl1Ctrl_Utcl1ReduceMhCfifoSize{28, 2};
inline constexpr Field kUtcl1Ctrl_Utcl1ReduceMhCamSize{30, 2};
inline constexpr uint32_t kUtcl1Utcl0InvreqDisable = 0x09FA8;   // 0:0x158A
inline constexpr Field kUtcl1Utcl0InvreqDisable_Utcl1Utcl0InvreqDisable{0, 25};
inline constexpr uint32_t kGcrdSaTargetsDisable = 0x09FAC;   // 0:0x158B
inline constexpr Field kGcrdSaTargetsDisable_GcrdTargetsDisable{0, 19};
inline constexpr uint32_t kGcvmL2Cntl = 0x0A100;   // 0:0x15E0
inline constexpr Field kGcvmL2Cntl_EnableL2Cache{0, 1};
inline constexpr Field kGcvmL2Cntl_EnableL2FragmentProcessing{1, 1};
inline constexpr Field kGcvmL2Cntl_L2CachePteEndianSwapMode{2, 2};
inline constexpr Field kGcvmL2Cntl_L2CachePdeEndianSwapMode{4, 2};
inline constexpr Field kGcvmL2Cntl_L2Pde0CacheTagGenerationMode{8, 1};
inline constexpr Field kGcvmL2Cntl_EnableL2PteCacheLruUpdateByWrite{9, 1};
inline constexpr Field kGcvmL2Cntl_EnableL2Pde0CacheLruUpdateByWrite{10, 1};
inline constexpr Field kGcvmL2Cntl_EnableDefaultPageOutToSystemMemory{11, 1};
inline constexpr Field kGcvmL2Cntl_L2Pde0CacheSplitMode{12, 3};
inline constexpr Field kGcvmL2Cntl_EffectiveL2QueueSize{15, 3};
inline constexpr Field kGcvmL2Cntl_PdeFaultClassification{18, 1};
inline constexpr Field kGcvmL2Cntl_Context1IdentityAccessMode{19, 2};
inline constexpr Field kGcvmL2Cntl_IdentityModeFragmentSize{21, 5};
inline constexpr Field kGcvmL2Cntl_L2PteCacheAddrMode{26, 2};
inline constexpr uint32_t kGcvmL2Cntl2 = 0x0A104;   // 0:0x15E1
inline constexpr Field kGcvmL2Cntl2_InvalidateAllL1Tlbs{0, 1};
inline constexpr Field kGcvmL2Cntl2_InvalidateL2Cache{1, 1};
inline constexpr Field kGcvmL2Cntl2_DisableInvalidatePerDomain{21, 1};
inline constexpr Field kGcvmL2Cntl2_DisableBigkCacheOptimization{22, 1};
inline constexpr Field kGcvmL2Cntl2_L2PteCacheVmidMode{23, 3};
inline constexpr Field kGcvmL2Cntl2_InvalidateCacheMode{26, 2};
inline constexpr Field kGcvmL2Cntl2_PdeCacheEffectiveSize{28, 3};
inline constexpr uint32_t kGcvmL2Cntl3 = 0x0A108;   // 0:0x15E2
inline constexpr Field kGcvmL2Cntl3_BankSelect{0, 6};
inline constexpr Field kGcvmL2Cntl3_L2CacheUpdateMode{6, 2};
inline constexpr Field kGcvmL2Cntl3_L2CacheUpdateWildcardReferenceValue{8, 5};
inline constexpr Field kGcvmL2Cntl3_L2CacheBigkFragmentSize{15, 5};
inline constexpr Field kGcvmL2Cntl3_L2CacheBigkAssociativity{20, 1};
inline constexpr Field kGcvmL2Cntl3_L2Cache4kEffectiveSize{21, 3};
inline constexpr Field kGcvmL2Cntl3_L2CacheBigkEffectiveSize{24, 4};
inline constexpr Field kGcvmL2Cntl3_L2Cache4kForceMiss{28, 1};
inline constexpr Field kGcvmL2Cntl3_L2CacheBigkForceMiss{29, 1};
inline constexpr Field kGcvmL2Cntl3_PdeCacheForceMiss{30, 1};
inline constexpr Field kGcvmL2Cntl3_L2Cache4kAssociativity{31, 1};
inline constexpr uint32_t kGcvmL2ProtectionFaultCntl = 0x0A120;   // 0:0x15E8
inline constexpr Field kGcvmL2ProtectionFaultCntl_ClearProtectionFaultStatusAddr{0, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_AllowSubsequentProtectionFaultStatusAddrUpdates{1, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault{2, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_Pde0ProtectionFaultEnableDefault{3, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_Pde1ProtectionFaultEnableDefault{4, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_Pde2ProtectionFaultEnableDefault{5, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_TranslateFurtherProtectionFaultEnableDefault{6, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_NackProtectionFaultEnableDefault{7, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_DummyPageProtectionFaultEnableDefault{8, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_ValidProtectionFaultEnableDefault{9, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_ReadProtectionFaultEnableDefault{10, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_WriteProtectionFaultEnableDefault{11, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_ExecuteProtectionFaultEnableDefault{12, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_ClientIdNoRetryFaultInterrupt{13, 16};
inline constexpr Field kGcvmL2ProtectionFaultCntl_OtherClientIdNoRetryFaultInterrupt{29, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_CrashOnNoRetryFault{30, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl_CrashOnRetryFault{31, 1};
inline constexpr uint32_t kGcvmL2ProtectionFaultCntl2 = 0x0A124;   // 0:0x15E9
inline constexpr Field kGcvmL2ProtectionFaultCntl2_ClientIdPrtFaultInterrupt{0, 16};
inline constexpr Field kGcvmL2ProtectionFaultCntl2_OtherClientIdPrtFaultInterrupt{16, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl2_ActivePageMigrationPte{17, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry{18, 1};
inline constexpr Field kGcvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt{19, 1};
inline constexpr uint32_t kGcvmL2ProtectionFaultStatus = 0x0A130;   // 0:0x15EC
inline constexpr Field kGcvmL2ProtectionFaultStatus_MoreFaults{0, 1};
inline constexpr Field kGcvmL2ProtectionFaultStatus_WalkerError{1, 3};
inline constexpr Field kGcvmL2ProtectionFaultStatus_PermissionFaults{4, 4};
inline constexpr Field kGcvmL2ProtectionFaultStatus_MappingError{8, 1};
inline constexpr Field kGcvmL2ProtectionFaultStatus_Cid{9, 9};
inline constexpr Field kGcvmL2ProtectionFaultStatus_Rw{18, 1};
inline constexpr Field kGcvmL2ProtectionFaultStatus_Atomic{19, 1};
inline constexpr Field kGcvmL2ProtectionFaultStatus_Vmid{20, 4};
inline constexpr Field kGcvmL2ProtectionFaultStatus_Vf{24, 1};
inline constexpr Field kGcvmL2ProtectionFaultStatus_Vfid{25, 5};
inline constexpr uint32_t kGcvmL2ProtectionFaultDefaultAddrLo32 = 0x0A13C;   // 0:0x15EF
inline constexpr uint32_t kGcvmL2ProtectionFaultDefaultAddrHi32 = 0x0A140;   // 0:0x15F0
inline constexpr Field kGcvmL2ProtectionFaultDefaultAddrHi32_PhysicalPageAddrHi4{0, 4};
inline constexpr uint32_t kGcvmL2Context1IdentityApertureLowAddrLo32 = 0x0A148;   // 0:0x15F2
inline constexpr uint32_t kGcvmL2Context1IdentityApertureLowAddrHi32 = 0x0A14C;   // 0:0x15F3
inline constexpr Field kGcvmL2Context1IdentityApertureLowAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kGcvmL2Context1IdentityApertureHighAddrLo32 = 0x0A150;   // 0:0x15F4
inline constexpr uint32_t kGcvmL2Context1IdentityApertureHighAddrHi32 = 0x0A154;   // 0:0x15F5
inline constexpr Field kGcvmL2Context1IdentityApertureHighAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kGcvmL2ContextIdentityPhysicalOffsetLo32 = 0x0A158;   // 0:0x15F6
inline constexpr uint32_t kGcvmL2ContextIdentityPhysicalOffsetHi32 = 0x0A15C;   // 0:0x15F7
inline constexpr Field kGcvmL2ContextIdentityPhysicalOffsetHi32_PhysicalPageOffsetHi4{0, 4};
inline constexpr uint32_t kGcvmL2Cntl4 = 0x0A160;   // 0:0x15F8
inline constexpr Field kGcvmL2Cntl4_L2Cache4kPartitionCount{0, 6};
inline constexpr Field kGcvmL2Cntl4_VmcTapPdeRequestPhysical{6, 1};
inline constexpr Field kGcvmL2Cntl4_VmcTapPteRequestPhysical{7, 1};
inline constexpr Field kGcvmL2Cntl4_MmNonrtIfifoActiveTransactionLimit{8, 10};
inline constexpr Field kGcvmL2Cntl4_MmSoftrtIfifoActiveTransactionLimit{18, 10};
inline constexpr Field kGcvmL2Cntl4_BpmCgcglsOverride{28, 1};
inline constexpr Field kGcvmL2Cntl4_GcChFgcgOff{29, 1};
inline constexpr uint32_t kGcvmL2Cntl5 = 0x0A184;   // 0:0x1601
inline constexpr Field kGcvmL2Cntl5_L2CacheSmallkFragmentSize{0, 5};
inline constexpr Field kGcvmL2Cntl5_WalkerPriorityClientId{5, 9};
inline constexpr uint32_t kGcvmContext0Cntl = 0x0A200;   // 0:0x1620
inline constexpr Field kGcvmContext0Cntl_EnableContext{0, 1};
inline constexpr Field kGcvmContext0Cntl_PageTableDepth{1, 2};
inline constexpr Field kGcvmContext0Cntl_PageTableBlockSize{3, 4};
inline constexpr Field kGcvmContext0Cntl_RetryPermissionOrInvalidPageFault{7, 1};
inline constexpr Field kGcvmContext0Cntl_RetryOtherFault{8, 1};
inline constexpr Field kGcvmContext0Cntl_RangeProtectionFaultEnableInterrupt{9, 1};
inline constexpr Field kGcvmContext0Cntl_RangeProtectionFaultEnableDefault{10, 1};
inline constexpr Field kGcvmContext0Cntl_DummyPageProtectionFaultEnableInterrupt{11, 1};
inline constexpr Field kGcvmContext0Cntl_DummyPageProtectionFaultEnableDefault{12, 1};
inline constexpr Field kGcvmContext0Cntl_Pde0ProtectionFaultEnableInterrupt{13, 1};
inline constexpr Field kGcvmContext0Cntl_Pde0ProtectionFaultEnableDefault{14, 1};
inline constexpr Field kGcvmContext0Cntl_ValidProtectionFaultEnableInterrupt{15, 1};
inline constexpr Field kGcvmContext0Cntl_ValidProtectionFaultEnableDefault{16, 1};
inline constexpr Field kGcvmContext0Cntl_ReadProtectionFaultEnableInterrupt{17, 1};
inline constexpr Field kGcvmContext0Cntl_ReadProtectionFaultEnableDefault{18, 1};
inline constexpr Field kGcvmContext0Cntl_WriteProtectionFaultEnableInterrupt{19, 1};
inline constexpr Field kGcvmContext0Cntl_WriteProtectionFaultEnableDefault{20, 1};
inline constexpr Field kGcvmContext0Cntl_ExecuteProtectionFaultEnableInterrupt{21, 1};
inline constexpr Field kGcvmContext0Cntl_ExecuteProtectionFaultEnableDefault{22, 1};
inline constexpr uint32_t kGcvmContext1Cntl = 0x0A204;   // 0:0x1621
inline constexpr Field kGcvmContext1Cntl_EnableContext{0, 1};
inline constexpr Field kGcvmContext1Cntl_PageTableDepth{1, 2};
inline constexpr Field kGcvmContext1Cntl_PageTableBlockSize{3, 4};
inline constexpr Field kGcvmContext1Cntl_RetryPermissionOrInvalidPageFault{7, 1};
inline constexpr Field kGcvmContext1Cntl_RetryOtherFault{8, 1};
inline constexpr Field kGcvmContext1Cntl_RangeProtectionFaultEnableInterrupt{9, 1};
inline constexpr Field kGcvmContext1Cntl_RangeProtectionFaultEnableDefault{10, 1};
inline constexpr Field kGcvmContext1Cntl_DummyPageProtectionFaultEnableInterrupt{11, 1};
inline constexpr Field kGcvmContext1Cntl_DummyPageProtectionFaultEnableDefault{12, 1};
inline constexpr Field kGcvmContext1Cntl_Pde0ProtectionFaultEnableInterrupt{13, 1};
inline constexpr Field kGcvmContext1Cntl_Pde0ProtectionFaultEnableDefault{14, 1};
inline constexpr Field kGcvmContext1Cntl_ValidProtectionFaultEnableInterrupt{15, 1};
inline constexpr Field kGcvmContext1Cntl_ValidProtectionFaultEnableDefault{16, 1};
inline constexpr Field kGcvmContext1Cntl_ReadProtectionFaultEnableInterrupt{17, 1};
inline constexpr Field kGcvmContext1Cntl_ReadProtectionFaultEnableDefault{18, 1};
inline constexpr Field kGcvmContext1Cntl_WriteProtectionFaultEnableInterrupt{19, 1};
inline constexpr Field kGcvmContext1Cntl_WriteProtectionFaultEnableDefault{20, 1};
inline constexpr Field kGcvmContext1Cntl_ExecuteProtectionFaultEnableInterrupt{21, 1};
inline constexpr Field kGcvmContext1Cntl_ExecuteProtectionFaultEnableDefault{22, 1};
inline constexpr uint32_t kGcvmInvalidateEng0Sem = 0x0A244;   // 0:0x1631
inline constexpr Field kGcvmInvalidateEng0Sem_Semaphore{0, 1};
inline constexpr uint32_t kGcvmInvalidateEng0Req = 0x0A28C;   // 0:0x1643
inline constexpr Field kGcvmInvalidateEng0Req_PerVmidInvalidateReq{0, 16};
inline constexpr Field kGcvmInvalidateEng0Req_FlushType{16, 3};
inline constexpr Field kGcvmInvalidateEng0Req_InvalidateL2Ptes{19, 1};
inline constexpr Field kGcvmInvalidateEng0Req_InvalidateL2Pde0{20, 1};
inline constexpr Field kGcvmInvalidateEng0Req_InvalidateL2Pde1{21, 1};
inline constexpr Field kGcvmInvalidateEng0Req_InvalidateL2Pde2{22, 1};
inline constexpr Field kGcvmInvalidateEng0Req_InvalidateL1Ptes{23, 1};
inline constexpr Field kGcvmInvalidateEng0Req_ClearProtectionFaultStatusAddr{24, 1};
inline constexpr Field kGcvmInvalidateEng0Req_Invalidate4kPagesOnly{26, 1};
inline constexpr uint32_t kGcvmInvalidateEng1Req = 0x0A290;   // 0:0x1644
inline constexpr Field kGcvmInvalidateEng1Req_PerVmidInvalidateReq{0, 16};
inline constexpr Field kGcvmInvalidateEng1Req_FlushType{16, 3};
inline constexpr Field kGcvmInvalidateEng1Req_InvalidateL2Ptes{19, 1};
inline constexpr Field kGcvmInvalidateEng1Req_InvalidateL2Pde0{20, 1};
inline constexpr Field kGcvmInvalidateEng1Req_InvalidateL2Pde1{21, 1};
inline constexpr Field kGcvmInvalidateEng1Req_InvalidateL2Pde2{22, 1};
inline constexpr Field kGcvmInvalidateEng1Req_InvalidateL1Ptes{23, 1};
inline constexpr Field kGcvmInvalidateEng1Req_ClearProtectionFaultStatusAddr{24, 1};
inline constexpr Field kGcvmInvalidateEng1Req_Invalidate4kPagesOnly{26, 1};
inline constexpr uint32_t kGcvmInvalidateEng0Ack = 0x0A2D4;   // 0:0x1655
inline constexpr Field kGcvmInvalidateEng0Ack_PerVmidInvalidateAck{0, 16};
inline constexpr Field kGcvmInvalidateEng0Ack_Semaphore{16, 1};
inline constexpr uint32_t kGcvmInvalidateEng0AddrRangeLo32 = 0x0A31C;   // 0:0x1667
inline constexpr Field kGcvmInvalidateEng0AddrRangeLo32_SBit{0, 1};
inline constexpr Field kGcvmInvalidateEng0AddrRangeLo32_LogiPageAddrRangeLo31{1, 31};
inline constexpr uint32_t kGcvmInvalidateEng0AddrRangeHi32 = 0x0A320;   // 0:0x1668
inline constexpr Field kGcvmInvalidateEng0AddrRangeHi32_LogiPageAddrRangeHi5{0, 5};
inline constexpr uint32_t kGcvmInvalidateEng1AddrRangeLo32 = 0x0A324;   // 0:0x1669
inline constexpr Field kGcvmInvalidateEng1AddrRangeLo32_SBit{0, 1};
inline constexpr Field kGcvmInvalidateEng1AddrRangeLo32_LogiPageAddrRangeLo31{1, 31};
inline constexpr uint32_t kGcvmContext0PageTableBaseAddrLo32 = 0x0A3AC;   // 0:0x168B
inline constexpr uint32_t kGcvmContext0PageTableBaseAddrHi32 = 0x0A3B0;   // 0:0x168C
inline constexpr uint32_t kGcvmContext1PageTableBaseAddrLo32 = 0x0A3B4;   // 0:0x168D
inline constexpr uint32_t kGcvmContext0PageTableStartAddrLo32 = 0x0A42C;   // 0:0x16AB
inline constexpr uint32_t kGcvmContext0PageTableStartAddrHi32 = 0x0A430;   // 0:0x16AC
inline constexpr Field kGcvmContext0PageTableStartAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kGcvmContext1PageTableStartAddrLo32 = 0x0A434;   // 0:0x16AD
inline constexpr uint32_t kGcvmContext1PageTableStartAddrHi32 = 0x0A438;   // 0:0x16AE
inline constexpr Field kGcvmContext1PageTableStartAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kGcvmContext0PageTableEndAddrLo32 = 0x0A4AC;   // 0:0x16CB
inline constexpr uint32_t kGcvmContext0PageTableEndAddrHi32 = 0x0A4B0;   // 0:0x16CC
inline constexpr Field kGcvmContext0PageTableEndAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kGcvmContext1PageTableEndAddrLo32 = 0x0A4B4;   // 0:0x16CD
inline constexpr uint32_t kGcvmContext1PageTableEndAddrHi32 = 0x0A4B8;   // 0:0x16CE
inline constexpr Field kGcvmContext1PageTableEndAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kGcmcVmFbOffset = 0x0A5AC;   // 0:0x170B
inline constexpr Field kGcmcVmFbOffset_FbOffset{0, 24};
inline constexpr uint32_t kGcmcVmSystemApertureDefaultAddrLsb = 0x0A5B0;   // 0:0x170C
inline constexpr uint32_t kGcmcVmSystemApertureDefaultAddrMsb = 0x0A5B4;   // 0:0x170D
inline constexpr Field kGcmcVmSystemApertureDefaultAddrMsb_PhysicalPageNumberMsb{0, 4};
inline constexpr uint32_t kGcmcVmCacheableDramAddressEnd = 0x0A5C8;   // 0:0x1712
inline constexpr Field kGcmcVmCacheableDramAddressEnd_Address{0, 20};
inline constexpr uint32_t kGcmcVmFbLocationBase = 0x0A600;   // 0:0x1720
inline constexpr Field kGcmcVmFbLocationBase_FbBase{0, 24};
inline constexpr uint32_t kGcmcVmAgpTop = 0x0A608;   // 0:0x1722
inline constexpr Field kGcmcVmAgpTop_AgpTop{0, 24};
inline constexpr uint32_t kGcmcVmAgpBot = 0x0A60C;   // 0:0x1723
inline constexpr Field kGcmcVmAgpBot_AgpBot{0, 24};
inline constexpr uint32_t kGcmcVmAgpBase = 0x0A610;   // 0:0x1724
inline constexpr Field kGcmcVmAgpBase_AgpBase{0, 24};
inline constexpr uint32_t kGcmcVmSystemApertureLowAddr = 0x0A614;   // 0:0x1725
inline constexpr Field kGcmcVmSystemApertureLowAddr_LogicalAddr{0, 30};
inline constexpr uint32_t kGcmcVmSystemApertureHighAddr = 0x0A618;   // 0:0x1726
inline constexpr Field kGcmcVmSystemApertureHighAddr_LogicalAddr{0, 30};
inline constexpr uint32_t kGcmcVmMxL1TlbCntl = 0x0A61C;   // 0:0x1727
inline constexpr Field kGcmcVmMxL1TlbCntl_EnableL1Tlb{0, 1};
inline constexpr Field kGcmcVmMxL1TlbCntl_SystemAccessMode{3, 2};
inline constexpr Field kGcmcVmMxL1TlbCntl_SystemApertureUnmappedAccess{5, 1};
inline constexpr Field kGcmcVmMxL1TlbCntl_EnableAdvancedDriverModel{6, 1};
inline constexpr Field kGcmcVmMxL1TlbCntl_EcoBits{7, 4};
inline constexpr Field kGcmcVmMxL1TlbCntl_Mtype{11, 3};
inline constexpr uint32_t kGceaSdpTagReserve0 = 0x0ABEC;   // 0:0x189B
inline constexpr Field kGceaSdpTagReserve0_Vc0{0, 8};
inline constexpr Field kGceaSdpTagReserve0_Vc1{8, 8};
inline constexpr Field kGceaSdpTagReserve0_Vc2{16, 8};
inline constexpr Field kGceaSdpTagReserve0_Vc3{24, 8};
inline constexpr uint32_t kGceaSdpTagReserve1 = 0x0ABF0;   // 0:0x189C
inline constexpr Field kGceaSdpTagReserve1_Vc4{0, 8};
inline constexpr Field kGceaSdpTagReserve1_Vc5{8, 8};
inline constexpr Field kGceaSdpTagReserve1_Vc6{16, 8};
inline constexpr Field kGceaSdpTagReserve1_Vc7{24, 8};
inline constexpr uint32_t kTcpCntl = 0x0AC08;   // 0:0x18A2
inline constexpr Field kTcpCntl_ForceHit{0, 1};
inline constexpr Field kTcpCntl_ForceMiss{1, 1};
inline constexpr Field kTcpCntl_L0Size{2, 2};
inline constexpr Field kTcpCntl_BigPageAddrCombineDisable{4, 1};
inline constexpr Field kTcpCntl_FlatBufCacheSwizzle{5, 1};
inline constexpr Field kTcpCntl_ForceEowTotalCnt{15, 6};
inline constexpr Field kTcpCntl_ForceEowTagramCnt{22, 6};
inline constexpr Field kTcpCntl_DisableZMap{28, 1};
inline constexpr Field kTcpCntl_LfifoSize{29, 2};
inline constexpr Field kTcpCntl_AstcVeMsbTolerant{31, 1};
inline constexpr uint32_t kCpGfxError = 0x0C0EC;   // 0:0x1DDB
inline constexpr Field kCpGfxError_EdcErrorId{0, 4};
inline constexpr Field kCpGfxError_SuaError{4, 1};
inline constexpr Field kCpGfxError_CeDataFetcherUtcl1Error{5, 1};
inline constexpr Field kCpGfxError_DataFetcherUtcl1Error{6, 1};
inline constexpr Field kCpGfxError_SemUtcl1Error{7, 1};
inline constexpr Field kCpGfxError_QuStrmUtcl1Error{8, 1};
inline constexpr Field kCpGfxError_QuEopUtcl1Error{9, 1};
inline constexpr Field kCpGfxError_QuPipeUtcl1Error{10, 1};
inline constexpr Field kCpGfxError_QuReadUtcl1Error{11, 1};
inline constexpr Field kCpGfxError_SyncMemrdUtcl1Error{12, 1};
inline constexpr Field kCpGfxError_SyncMemwrUtcl1Error{13, 1};
inline constexpr Field kCpGfxError_ShadowUtcl1Error{14, 1};
inline constexpr Field kCpGfxError_AppendUtcl1Error{15, 1};
inline constexpr Field kCpGfxError_CeDmaUtcl1Error{16, 1};
inline constexpr Field kCpGfxError_PfpVgtdmaUtcl1Error{17, 1};
inline constexpr Field kCpGfxError_DmaSrcUtcl1Error{18, 1};
inline constexpr Field kCpGfxError_DmaDstUtcl1Error{19, 1};
inline constexpr Field kCpGfxError_PfpTcUtcl1Error{20, 1};
inline constexpr Field kCpGfxError_MeTcUtcl1Error{21, 1};
inline constexpr Field kCpGfxError_CeTcUtcl1Error{22, 1};
inline constexpr Field kCpGfxError_PrtLodUtcl1Error{23, 1};
inline constexpr Field kCpGfxError_RdptrRptUtcl1Error{24, 1};
inline constexpr Field kCpGfxError_RbFetcherUtcl1Error{25, 1};
inline constexpr Field kCpGfxError_I1FetcherUtcl1Error{26, 1};
inline constexpr Field kCpGfxError_I2FetcherUtcl1Error{27, 1};
inline constexpr Field kCpGfxError_C1FetcherUtcl1Error{28, 1};
inline constexpr Field kCpGfxError_C2FetcherUtcl1Error{29, 1};
inline constexpr Field kCpGfxError_StFetcherUtcl1Error{30, 1};
inline constexpr Field kCpGfxError_CeInitUtcl1Error{31, 1};
inline constexpr uint32_t kCpRb0Base = 0x0C100;   // 0:0x1DE0
inline constexpr uint32_t kCpRbBase = 0x0C100;   // 0:0x1DE0
inline constexpr uint32_t kCpRb0Cntl = 0x0C104;   // 0:0x1DE1
inline constexpr Field kCpRb0Cntl_RbBufsz{0, 6};
inline constexpr Field kCpRb0Cntl_RbBlksz{8, 6};
inline constexpr Field kCpRb0Cntl_BufSwap{16, 2};
inline constexpr Field kCpRb0Cntl_MinAvailsz{20, 2};
inline constexpr Field kCpRb0Cntl_MinIbAvailsz{22, 2};
inline constexpr Field kCpRb0Cntl_CachePolicy{24, 2};
inline constexpr Field kCpRb0Cntl_RbVolatile{26, 1};
inline constexpr Field kCpRb0Cntl_RbNoUpdate{27, 1};
inline constexpr Field kCpRb0Cntl_RbExe{28, 1};
inline constexpr Field kCpRb0Cntl_CeHqdNeqRbHqd{30, 1};
inline constexpr Field kCpRb0Cntl_RbRptrWrEna{31, 1};
inline constexpr uint32_t kCpRb0RptrAddr = 0x0C10C;   // 0:0x1DE3
inline constexpr Field kCpRb0RptrAddr_RbRptrAddr{2, 30};
inline constexpr uint32_t kCpRb0RptrAddrHi = 0x0C110;   // 0:0x1DE4
inline constexpr Field kCpRb0RptrAddrHi_RbRptrAddrHi{0, 16};
inline constexpr uint32_t kCpDeviceId = 0x0C12C;   // 0:0x1DEB
inline constexpr Field kCpDeviceId_DeviceId{0, 8};
inline constexpr uint32_t kCpRbVmid = 0x0C144;   // 0:0x1DF1
inline constexpr Field kCpRbVmid_Rb0Vmid{0, 4};
inline constexpr Field kCpRbVmid_Rb1Vmid{8, 4};
inline constexpr Field kCpRbVmid_Rb2Vmid{16, 4};
inline constexpr uint32_t kCpRb0Wptr = 0x0C150;   // 0:0x1DF4
inline constexpr uint32_t kCpRbWptr = 0x0C150;   // 0:0x1DF4
inline constexpr uint32_t kCpRb0WptrHi = 0x0C154;   // 0:0x1DF5
inline constexpr uint32_t kCpRb1Wptr = 0x0C158;   // 0:0x1DF6
inline constexpr uint32_t kCpRb1WptrHi = 0x0C15C;   // 0:0x1DF7
inline constexpr uint32_t kCpRb2Wptr = 0x0C160;   // 0:0x1DF8
inline constexpr Field kCpRb2Wptr_RbWptr{0, 20};
inline constexpr uint32_t kCpRbDoorbellRangeLower = 0x0C168;   // 0:0x1DFA
inline constexpr Field kCpRbDoorbellRangeLower_DoorbellRangeLower{2, 26};
inline constexpr uint32_t kCpRbDoorbellRangeUpper = 0x0C16C;   // 0:0x1DFB
inline constexpr Field kCpRbDoorbellRangeUpper_DoorbellRangeUpper{2, 26};
inline constexpr uint32_t kCpMecDoorbellRangeLower = 0x0C170;   // 0:0x1DFC
inline constexpr Field kCpMecDoorbellRangeLower_DoorbellRangeLower{2, 26};
inline constexpr uint32_t kCpMecDoorbellRangeUpper = 0x0C174;   // 0:0x1DFD
inline constexpr Field kCpMecDoorbellRangeUpper_DoorbellRangeUpper{2, 26};
inline constexpr uint32_t kCpRb1Base = 0x0C180;   // 0:0x1E00
inline constexpr uint32_t kCpRb1Cntl = 0x0C184;   // 0:0x1E01
inline constexpr Field kCpRb1Cntl_RbBufsz{0, 6};
inline constexpr Field kCpRb1Cntl_RbBlksz{8, 6};
inline constexpr Field kCpRb1Cntl_MinAvailsz{20, 2};
inline constexpr Field kCpRb1Cntl_MinIbAvailsz{22, 2};
inline constexpr Field kCpRb1Cntl_CachePolicy{24, 2};
inline constexpr Field kCpRb1Cntl_RbVolatile{26, 1};
inline constexpr Field kCpRb1Cntl_RbNoUpdate{27, 1};
inline constexpr Field kCpRb1Cntl_RbExe{28, 1};
inline constexpr Field kCpRb1Cntl_KmdQueue{29, 1};
inline constexpr Field kCpRb1Cntl_CeHqdNeqRbHqd{30, 1};
inline constexpr Field kCpRb1Cntl_RbRptrWrEna{31, 1};
inline constexpr uint32_t kCpRb1RptrAddr = 0x0C188;   // 0:0x1E02
inline constexpr Field kCpRb1RptrAddr_RbRptrAddr{2, 30};
inline constexpr uint32_t kCpRb1RptrAddrHi = 0x0C18C;   // 0:0x1E03
inline constexpr Field kCpRb1RptrAddrHi_RbRptrAddrHi{0, 16};
inline constexpr uint32_t kCpRb2Base = 0x0C194;   // 0:0x1E05
inline constexpr uint32_t kCpIntCntlRing0 = 0x0C1A8;   // 0:0x1E0A
inline constexpr Field kCpIntCntlRing0_ResumeIntEnable{8, 1};
inline constexpr Field kCpIntCntlRing0_SuspendIntEnable{9, 1};
inline constexpr Field kCpIntCntlRing0_DmaWatchIntEnable{10, 1};
inline constexpr Field kCpIntCntlRing0_CpVmDoorbellWrIntEnable{11, 1};
inline constexpr Field kCpIntCntlRing0_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpIntCntlRing0_GpfIntEnable{16, 1};
inline constexpr Field kCpIntCntlRing0_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpIntCntlRing0_CmpBusyIntEnable{18, 1};
inline constexpr Field kCpIntCntlRing0_CntxBusyIntEnable{19, 1};
inline constexpr Field kCpIntCntlRing0_CntxEmptyIntEnable{20, 1};
inline constexpr Field kCpIntCntlRing0_GfxIdleIntEnable{21, 1};
inline constexpr Field kCpIntCntlRing0_PrivInstrIntEnable{22, 1};
inline constexpr Field kCpIntCntlRing0_PrivRegIntEnable{23, 1};
inline constexpr Field kCpIntCntlRing0_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpIntCntlRing0_TimeStampIntEnable{26, 1};
inline constexpr Field kCpIntCntlRing0_Generic2IntEnable{29, 1};
inline constexpr Field kCpIntCntlRing0_Generic1IntEnable{30, 1};
inline constexpr Field kCpIntCntlRing0_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpIntCntlRing1 = 0x0C1AC;   // 0:0x1E0B
inline constexpr Field kCpIntCntlRing1_DmaWatchIntEnable{10, 1};
inline constexpr Field kCpIntCntlRing1_CpVmDoorbellWrIntEnable{11, 1};
inline constexpr Field kCpIntCntlRing1_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpIntCntlRing1_GpfIntEnable{16, 1};
inline constexpr Field kCpIntCntlRing1_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpIntCntlRing1_CmpBusyIntEnable{18, 1};
inline constexpr Field kCpIntCntlRing1_CntxBusyIntEnable{19, 1};
inline constexpr Field kCpIntCntlRing1_CntxEmptyIntEnable{20, 1};
inline constexpr Field kCpIntCntlRing1_GfxIdleIntEnable{21, 1};
inline constexpr Field kCpIntCntlRing1_PrivInstrIntEnable{22, 1};
inline constexpr Field kCpIntCntlRing1_PrivRegIntEnable{23, 1};
inline constexpr Field kCpIntCntlRing1_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpIntCntlRing1_TimeStampIntEnable{26, 1};
inline constexpr Field kCpIntCntlRing1_Generic2IntEnable{29, 1};
inline constexpr Field kCpIntCntlRing1_Generic1IntEnable{30, 1};
inline constexpr Field kCpIntCntlRing1_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpMemSlpCntl = 0x0C1E4;   // 0:0x1E19
inline constexpr Field kCpMemSlpCntl_CpMemLsEn{0, 1};
inline constexpr Field kCpMemSlpCntl_CpMemDsEn{1, 1};
inline constexpr Field kCpMemSlpCntl_CpLsDsBusyOverride{7, 1};
inline constexpr Field kCpMemSlpCntl_CpMemLsOnDelay{8, 8};
inline constexpr Field kCpMemSlpCntl_CpMemLsOffDelay{16, 8};
inline constexpr uint32_t kCpDebug = 0x0C1FC;   // 0:0x1E1F
inline constexpr uint32_t kCpMe1Pipe0IntCntl = 0x0C214;   // 0:0x1E25
inline constexpr Field kCpMe1Pipe0IntCntl_CmpQueryStatusIntEnable{12, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_DequeueRequestIntEnable{13, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_SuaViolationIntEnable{15, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_GpfIntEnable{16, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_PrivRegIntEnable{23, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_TimeStampIntEnable{26, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_Generic2IntEnable{29, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_Generic1IntEnable{30, 1};
inline constexpr Field kCpMe1Pipe0IntCntl_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpMe1Pipe1IntCntl = 0x0C218;   // 0:0x1E26
inline constexpr Field kCpMe1Pipe1IntCntl_CmpQueryStatusIntEnable{12, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_DequeueRequestIntEnable{13, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_SuaViolationIntEnable{15, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_GpfIntEnable{16, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_PrivRegIntEnable{23, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_TimeStampIntEnable{26, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_Generic2IntEnable{29, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_Generic1IntEnable{30, 1};
inline constexpr Field kCpMe1Pipe1IntCntl_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpMe1Pipe2IntCntl = 0x0C21C;   // 0:0x1E27
inline constexpr Field kCpMe1Pipe2IntCntl_CmpQueryStatusIntEnable{12, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_DequeueRequestIntEnable{13, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_SuaViolationIntEnable{15, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_GpfIntEnable{16, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_PrivRegIntEnable{23, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_TimeStampIntEnable{26, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_Generic2IntEnable{29, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_Generic1IntEnable{30, 1};
inline constexpr Field kCpMe1Pipe2IntCntl_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpMe1Pipe3IntCntl = 0x0C220;   // 0:0x1E28
inline constexpr Field kCpMe1Pipe3IntCntl_CmpQueryStatusIntEnable{12, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_DequeueRequestIntEnable{13, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_SuaViolationIntEnable{15, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_GpfIntEnable{16, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_PrivRegIntEnable{23, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_TimeStampIntEnable{26, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_Generic2IntEnable{29, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_Generic1IntEnable{30, 1};
inline constexpr Field kCpMe1Pipe3IntCntl_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpMe2Pipe0IntCntl = 0x0C224;   // 0:0x1E29
inline constexpr Field kCpMe2Pipe0IntCntl_CmpQueryStatusIntEnable{12, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_DequeueRequestIntEnable{13, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_SuaViolationIntEnable{15, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_GpfIntEnable{16, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_PrivRegIntEnable{23, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_TimeStampIntEnable{26, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_Generic2IntEnable{29, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_Generic1IntEnable{30, 1};
inline constexpr Field kCpMe2Pipe0IntCntl_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpMaxContext = 0x0C2B8;   // 0:0x1E4E
inline constexpr Field kCpMaxContext_MaxContext{0, 3};
inline constexpr uint32_t kCpRb0BaseHi = 0x0C2C4;   // 0:0x1E51
inline constexpr Field kCpRb0BaseHi_RbBaseHi{0, 8};
inline constexpr uint32_t kCpRb1BaseHi = 0x0C2C8;   // 0:0x1E52
inline constexpr Field kCpRb1BaseHi_RbBaseHi{0, 8};
inline constexpr uint32_t kCpVmidReset = 0x0C2CC;   // 0:0x1E53
inline constexpr Field kCpVmidReset_ResetRequest{0, 16};
inline constexpr Field kCpVmidReset_Pipe0Queues{16, 8};
inline constexpr Field kCpVmidReset_Pipe1Queues{24, 8};
inline constexpr uint32_t kCpcIntCntl = 0x0C2D0;   // 0:0x1E54
inline constexpr Field kCpcIntCntl_CmpQueryStatusIntEnable{12, 1};
inline constexpr Field kCpcIntCntl_DequeueRequestIntEnable{13, 1};
inline constexpr Field kCpcIntCntl_CpEccErrorIntEnable{14, 1};
inline constexpr Field kCpcIntCntl_SuaViolationIntEnable{15, 1};
inline constexpr Field kCpcIntCntl_GpfIntEnable{16, 1};
inline constexpr Field kCpcIntCntl_WrmPollTimeoutIntEnable{17, 1};
inline constexpr Field kCpcIntCntl_PrivRegIntEnable{23, 1};
inline constexpr Field kCpcIntCntl_OpcodeErrorIntEnable{24, 1};
inline constexpr Field kCpcIntCntl_TimeStampIntEnable{26, 1};
inline constexpr Field kCpcIntCntl_Generic2IntEnable{29, 1};
inline constexpr Field kCpcIntCntl_Generic1IntEnable{30, 1};
inline constexpr Field kCpcIntCntl_Generic0IntEnable{31, 1};
inline constexpr uint32_t kCpcIntStatus = 0x0C2D4;   // 0:0x1E55
inline constexpr Field kCpcIntStatus_CmpQueryStatusIntStatus{12, 1};
inline constexpr Field kCpcIntStatus_DequeueRequestIntStatus{13, 1};
inline constexpr Field kCpcIntStatus_CpEccErrorIntStatus{14, 1};
inline constexpr Field kCpcIntStatus_SuaViolationIntStatus{15, 1};
inline constexpr Field kCpcIntStatus_GpfIntStatus{16, 1};
inline constexpr Field kCpcIntStatus_WrmPollTimeoutIntStatus{17, 1};
inline constexpr Field kCpcIntStatus_PrivRegIntStatus{23, 1};
inline constexpr Field kCpcIntStatus_OpcodeErrorIntStatus{24, 1};
inline constexpr Field kCpcIntStatus_TimeStampIntStatus{26, 1};
inline constexpr Field kCpcIntStatus_Generic2IntStatus{29, 1};
inline constexpr Field kCpcIntStatus_Generic1IntStatus{30, 1};
inline constexpr Field kCpcIntStatus_Generic0IntStatus{31, 1};
inline constexpr uint32_t kCpGfxHpdStatus0 = 0x0C348;   // 0:0x1E72
inline constexpr Field kCpGfxHpdStatus0_QueueState{0, 5};
inline constexpr Field kCpGfxHpdStatus0_MappedQueue{5, 3};
inline constexpr Field kCpGfxHpdStatus0_QueueAvailable{8, 8};
inline constexpr Field kCpGfxHpdStatus0_ForceMappedQueue{16, 3};
inline constexpr Field kCpGfxHpdStatus0_ForceQueueState{20, 5};
inline constexpr Field kCpGfxHpdStatus0_SuspendReq{28, 1};
inline constexpr Field kCpGfxHpdStatus0_EnableOverideQueueid{29, 1};
inline constexpr Field kCpGfxHpdStatus0_OverideQueueid{30, 1};
inline constexpr Field kCpGfxHpdStatus0_ForceQueue{31, 1};
inline constexpr uint32_t kCpGfxMqdBaseAddr = 0x0C378;   // 0:0x1E7E
inline constexpr Field kCpGfxMqdBaseAddr_BaseAddr{2, 30};
inline constexpr uint32_t kCpGfxMqdBaseAddrHi = 0x0C37C;   // 0:0x1E7F
inline constexpr Field kCpGfxMqdBaseAddrHi_BaseAddrHi{0, 16};
inline constexpr Field kCpGfxMqdBaseAddrHi_AppVmid{28, 4};
inline constexpr uint32_t kCpGfxHqdActive = 0x0C380;   // 0:0x1E80
inline constexpr Field kCpGfxHqdActive_Active{0, 1};
inline constexpr uint32_t kCpGfxHqdVmid = 0x0C384;   // 0:0x1E81
inline constexpr Field kCpGfxHqdVmid_Vmid{0, 4};
inline constexpr uint32_t kCpGfxHqdQueuePriority = 0x0C390;   // 0:0x1E84
inline constexpr Field kCpGfxHqdQueuePriority_PriorityLevel{0, 4};
inline constexpr uint32_t kCpGfxHqdQuantum = 0x0C394;   // 0:0x1E85
inline constexpr Field kCpGfxHqdQuantum_QuantumEn{0, 1};
inline constexpr Field kCpGfxHqdQuantum_QuantumScale{3, 2};
inline constexpr Field kCpGfxHqdQuantum_QuantumDuration{8, 8};
inline constexpr Field kCpGfxHqdQuantum_QuantumActive{31, 1};
inline constexpr uint32_t kCpGfxHqdBase = 0x0C398;   // 0:0x1E86
inline constexpr uint32_t kCpGfxHqdBaseHi = 0x0C39C;   // 0:0x1E87
inline constexpr Field kCpGfxHqdBaseHi_RbBaseHi{0, 8};
inline constexpr uint32_t kCpGfxHqdRptr = 0x0C3A0;   // 0:0x1E88
inline constexpr Field kCpGfxHqdRptr_RbRptr{0, 20};
inline constexpr uint32_t kCpRbWptrPollAddrLo = 0x0C3AC;   // 0:0x1E8B
inline constexpr Field kCpRbWptrPollAddrLo_RbWptrPollAddrLo{2, 30};
inline constexpr uint32_t kCpRbWptrPollAddrHi = 0x0C3B0;   // 0:0x1E8C
inline constexpr Field kCpRbWptrPollAddrHi_RbWptrPollAddrHi{0, 16};
inline constexpr uint32_t kCpRbDoorbellControl = 0x0C3B4;   // 0:0x1E8D
inline constexpr Field kCpRbDoorbellControl_DoorbellBifDrop{1, 1};
inline constexpr Field kCpRbDoorbellControl_DoorbellOffset{2, 26};
inline constexpr Field kCpRbDoorbellControl_DoorbellEn{30, 1};
inline constexpr Field kCpRbDoorbellControl_DoorbellHit{31, 1};
inline constexpr uint32_t kCpGfxHqdOffset = 0x0C3B8;   // 0:0x1E8E
inline constexpr Field kCpGfxHqdOffset_RbOffset{0, 20};
inline constexpr Field kCpGfxHqdOffset_DisableRbOffset{31, 1};
inline constexpr uint32_t kCpGfxHqdCntl = 0x0C3BC;   // 0:0x1E8F
inline constexpr Field kCpGfxHqdCntl_RbBufsz{0, 6};
inline constexpr Field kCpGfxHqdCntl_RbBlksz{8, 6};
inline constexpr Field kCpGfxHqdCntl_BufSwap{16, 2};
inline constexpr Field kCpGfxHqdCntl_MinAvailsz{20, 2};
inline constexpr Field kCpGfxHqdCntl_MinIbAvailsz{22, 2};
inline constexpr Field kCpGfxHqdCntl_CachePolicy{24, 2};
inline constexpr Field kCpGfxHqdCntl_RbVolatile{26, 1};
inline constexpr Field kCpGfxHqdCntl_RbNoUpdate{27, 1};
inline constexpr Field kCpGfxHqdCntl_RbExe{28, 1};
inline constexpr Field kCpGfxHqdCntl_KmdQueue{29, 1};
inline constexpr Field kCpGfxHqdCntl_CeHqdNeqRbHqd{30, 1};
inline constexpr Field kCpGfxHqdCntl_RbRptrWrEna{31, 1};
inline constexpr uint32_t kCpGfxHqdCsmdRptr = 0x0C3C0;   // 0:0x1E90
inline constexpr Field kCpGfxHqdCsmdRptr_RbRptr{0, 20};
inline constexpr uint32_t kCpGfxHqdWptr = 0x0C3C4;   // 0:0x1E91
inline constexpr uint32_t kCpGfxHqdWptrHi = 0x0C3C8;   // 0:0x1E92
inline constexpr uint32_t kCpGfxHqdDequeueRequest = 0x0C3CC;   // 0:0x1E93
inline constexpr Field kCpGfxHqdDequeueRequest_DequeueReq{0, 1};
inline constexpr Field kCpGfxHqdDequeueRequest_IqReqPend{4, 1};
inline constexpr Field kCpGfxHqdDequeueRequest_IqReqPendEn{9, 1};
inline constexpr Field kCpGfxHqdDequeueRequest_DequeueReqEn{10, 1};
inline constexpr uint32_t kCpGfxHqdMapped = 0x0C3D0;   // 0:0x1E94
inline constexpr Field kCpGfxHqdMapped_Mapped{0, 1};
inline constexpr uint32_t kCpGfxHqdQueMgrControl = 0x0C3D4;   // 0:0x1E95
inline constexpr Field kCpGfxHqdQueMgrControl_Control{0, 24};
inline constexpr uint32_t kCpGfxHqdHqStatus0 = 0x0C3E0;   // 0:0x1E98
inline constexpr Field kCpGfxHqdHqStatus0_DequeueStatus{0, 1};
inline constexpr Field kCpGfxHqdHqStatus0_OsPreemptStatus{4, 2};
inline constexpr Field kCpGfxHqdHqStatus0_PreemptAck{6, 1};
inline constexpr Field kCpGfxHqdHqStatus0_QueueIdle{30, 1};
inline constexpr uint32_t kCpGfxHqdHqControl0 = 0x0C3E4;   // 0:0x1E99
inline constexpr Field kCpGfxHqdHqControl0_Command{0, 4};
inline constexpr uint32_t kCpGfxMqdControl = 0x0C3E8;   // 0:0x1E9A
inline constexpr Field kCpGfxMqdControl_Vmid{0, 4};
inline constexpr Field kCpGfxMqdControl_PrivState{8, 1};
inline constexpr Field kCpGfxMqdControl_ProcessingMqd{12, 1};
inline constexpr Field kCpGfxMqdControl_ProcessingMqdEn{13, 1};
inline constexpr Field kCpGfxMqdControl_ExeDisable{23, 1};
inline constexpr Field kCpGfxMqdControl_CachePolicy{24, 2};
inline constexpr uint32_t kCpGfxHqdCeWptrPollAddrLo = 0x0C41C;   // 0:0x1EA7
inline constexpr Field kCpGfxHqdCeWptrPollAddrLo_RbWptrPollAddrLo{2, 30};
inline constexpr uint32_t kCpGfxHqdCeWptrPollAddrHi = 0x0C420;   // 0:0x1EA8
inline constexpr Field kCpGfxHqdCeWptrPollAddrHi_RbWptrPollAddrHi{0, 16};
inline constexpr uint32_t kCpGfxHqdCeOffset = 0x0C424;   // 0:0x1EA9
inline constexpr Field kCpGfxHqdCeOffset_RbOffset{0, 20};
inline constexpr Field kCpGfxHqdCeOffset_DisableRbOffset{31, 1};
inline constexpr uint32_t kCpGfxHqdCeCsmdRptr = 0x0C42C;   // 0:0x1EAB
inline constexpr Field kCpGfxHqdCeCsmdRptr_RbRptr{0, 20};
inline constexpr uint32_t kCpGfxHqdCeWptr = 0x0C430;   // 0:0x1EAC
inline constexpr uint32_t kCpGfxHqdCeWptrHi = 0x0C434;   // 0:0x1EAD
inline constexpr uint32_t kCpRbActive = 0x0C680;   // 0:0x1F40
inline constexpr Field kCpRbActive_Active{0, 1};
inline constexpr uint32_t kCpRb1Active = 0x0C684;   // 0:0x1F41
inline constexpr Field kCpRb1Active_Active{0, 1};
inline constexpr uint32_t kCpfGcrCntl = 0x0C6CC;   // 0:0x1F53
inline constexpr Field kCpfGcrCntl_GcrGlCmd{0, 19};
inline constexpr uint32_t kCpgUtcl1Status = 0x0C6D0;   // 0:0x1F54
inline constexpr Field kCpgUtcl1Status_FaultDetected{0, 1};
inline constexpr Field kCpgUtcl1Status_RetryDetected{1, 1};
inline constexpr Field kCpgUtcl1Status_PrtDetected{2, 1};
inline constexpr Field kCpgUtcl1Status_FaultUtcl1id{8, 6};
inline constexpr Field kCpgUtcl1Status_RetryUtcl1id{16, 6};
inline constexpr Field kCpgUtcl1Status_PrtUtcl1id{24, 6};
inline constexpr uint32_t kCpcUtcl1Status = 0x0C6D4;   // 0:0x1F55
inline constexpr Field kCpcUtcl1Status_FaultDetected{0, 1};
inline constexpr Field kCpcUtcl1Status_RetryDetected{1, 1};
inline constexpr Field kCpcUtcl1Status_PrtDetected{2, 1};
inline constexpr Field kCpcUtcl1Status_FaultUtcl1id{8, 6};
inline constexpr Field kCpcUtcl1Status_RetryUtcl1id{16, 6};
inline constexpr Field kCpcUtcl1Status_PrtUtcl1id{24, 6};
inline constexpr uint32_t kCpfUtcl1Status = 0x0C6D8;   // 0:0x1F56
inline constexpr Field kCpfUtcl1Status_FaultDetected{0, 1};
inline constexpr Field kCpfUtcl1Status_RetryDetected{1, 1};
inline constexpr Field kCpfUtcl1Status_PrtDetected{2, 1};
inline constexpr Field kCpfUtcl1Status_FaultUtcl1id{8, 6};
inline constexpr Field kCpfUtcl1Status_RetryUtcl1id{16, 6};
inline constexpr Field kCpfUtcl1Status_PrtUtcl1id{24, 6};
inline constexpr uint32_t kCpSdCntl = 0x0C6DC;   // 0:0x1F57
inline constexpr Field kCpSdCntl_CpfEn{0, 1};
inline constexpr Field kCpSdCntl_CpgEn{1, 1};
inline constexpr Field kCpSdCntl_CpcEn{2, 1};
inline constexpr Field kCpSdCntl_RlcEn{3, 1};
inline constexpr Field kCpSdCntl_SpiEn{4, 1};
inline constexpr Field kCpSdCntl_GeEn{5, 1};
inline constexpr Field kCpSdCntl_Utcl1En{6, 1};
inline constexpr Field kCpSdCntl_RmiEn{8, 1};
inline constexpr Field kCpSdCntl_EaEn{9, 1};
inline constexpr Field kCpSdCntl_SdmaEn{10, 1};
inline constexpr Field kCpSdCntl_SdVmidvecOverride{31, 1};
inline constexpr uint32_t kSpiGdbgTrapConfig = 0x0C748;   // 0:0x1F72
inline constexpr Field kSpiGdbgTrapConfig_MeSel{0, 2};
inline constexpr Field kSpiGdbgTrapConfig_PipeSel{2, 2};
inline constexpr Field kSpiGdbgTrapConfig_QueueSel{4, 3};
inline constexpr Field kSpiGdbgTrapConfig_MeMatch{7, 1};
inline constexpr Field kSpiGdbgTrapConfig_PipeMatch{8, 1};
inline constexpr Field kSpiGdbgTrapConfig_QueueMatch{9, 1};
inline constexpr Field kSpiGdbgTrapConfig_TrapEn{15, 1};
inline constexpr Field kSpiGdbgTrapConfig_VmidSel{16, 16};
inline constexpr uint32_t kSpiGdbgTrapMask = 0x0C74C;   // 0:0x1F73
inline constexpr Field kSpiGdbgTrapMask_ExcpEn{0, 9};
inline constexpr Field kSpiGdbgTrapMask_Replace{9, 1};
inline constexpr uint32_t kSpiGdbgTrapData0 = 0x0C760;   // 0:0x1F78
inline constexpr uint32_t kSpiGdbgTrapData1 = 0x0C764;   // 0:0x1F79
inline constexpr uint32_t kSpiComputeQueueReset = 0x0C76C;   // 0:0x1F7B
inline constexpr Field kSpiComputeQueueReset_Reset{0, 1};
inline constexpr uint32_t kCpMqdBaseAddr = 0x0C824;   // 0:0x1FA9
inline constexpr Field kCpMqdBaseAddr_BaseAddr{2, 30};
inline constexpr uint32_t kCpMqdBaseAddrHi = 0x0C828;   // 0:0x1FAA
inline constexpr Field kCpMqdBaseAddrHi_BaseAddrHi{0, 16};
inline constexpr uint32_t kCpHqdActive = 0x0C82C;   // 0:0x1FAB
inline constexpr Field kCpHqdActive_Active{0, 1};
inline constexpr Field kCpHqdActive_BusyGate{1, 1};
inline constexpr uint32_t kCpHqdVmid = 0x0C830;   // 0:0x1FAC
inline constexpr Field kCpHqdVmid_Vmid{0, 4};
inline constexpr Field kCpHqdVmid_IbVmid{8, 4};
inline constexpr Field kCpHqdVmid_Vqid{16, 10};
inline constexpr uint32_t kCpHqdPersistentState = 0x0C834;   // 0:0x1FAD
inline constexpr Field kCpHqdPersistentState_PreloadReq{0, 1};
inline constexpr Field kCpHqdPersistentState_SuspendStatus{7, 1};
inline constexpr Field kCpHqdPersistentState_PreloadSize{8, 10};
inline constexpr Field kCpHqdPersistentState_WppClampEn{20, 1};
inline constexpr Field kCpHqdPersistentState_WppSwitchQosEn{21, 1};
inline constexpr Field kCpHqdPersistentState_IqSwitchQosEn{22, 1};
inline constexpr Field kCpHqdPersistentState_IbSwitchQosEn{23, 1};
inline constexpr Field kCpHqdPersistentState_EopSwitchQosEn{24, 1};
inline constexpr Field kCpHqdPersistentState_PqSwitchQosEn{25, 1};
inline constexpr Field kCpHqdPersistentState_TcOffloadQosEn{26, 1};
inline constexpr Field kCpHqdPersistentState_CacheFullPacketEn{27, 1};
inline constexpr Field kCpHqdPersistentState_RestoreActive{28, 1};
inline constexpr Field kCpHqdPersistentState_RelaunchWaves{29, 1};
inline constexpr Field kCpHqdPersistentState_QswitchMode{30, 1};
inline constexpr Field kCpHqdPersistentState_DispActive{31, 1};
inline constexpr uint32_t kCpHqdPipePriority = 0x0C838;   // 0:0x1FAE
inline constexpr Field kCpHqdPipePriority_PipePriority{0, 2};
inline constexpr uint32_t kCpHqdQueuePriority = 0x0C83C;   // 0:0x1FAF
inline constexpr Field kCpHqdQueuePriority_PriorityLevel{0, 4};
inline constexpr uint32_t kCpHqdQuantum = 0x0C840;   // 0:0x1FB0
inline constexpr Field kCpHqdQuantum_QuantumEn{0, 1};
inline constexpr Field kCpHqdQuantum_QuantumScale{4, 1};
inline constexpr Field kCpHqdQuantum_QuantumDuration{8, 6};
inline constexpr Field kCpHqdQuantum_QuantumActive{31, 1};
inline constexpr uint32_t kCpHqdPqBase = 0x0C844;   // 0:0x1FB1
inline constexpr uint32_t kCpHqdPqBaseHi = 0x0C848;   // 0:0x1FB2
inline constexpr Field kCpHqdPqBaseHi_AddrHi{0, 8};
inline constexpr uint32_t kCpHqdPqRptr = 0x0C84C;   // 0:0x1FB3
inline constexpr uint32_t kCpHqdPqRptrReportAddr = 0x0C850;   // 0:0x1FB4
inline constexpr Field kCpHqdPqRptrReportAddr_RptrReportAddr{2, 30};
inline constexpr uint32_t kCpHqdPqRptrReportAddrHi = 0x0C854;   // 0:0x1FB5
inline constexpr Field kCpHqdPqRptrReportAddrHi_RptrReportAddrHi{0, 16};
inline constexpr uint32_t kCpHqdPqWptrPollAddr = 0x0C858;   // 0:0x1FB6
inline constexpr Field kCpHqdPqWptrPollAddr_WptrAddr{3, 29};
inline constexpr uint32_t kCpHqdPqWptrPollAddrHi = 0x0C85C;   // 0:0x1FB7
inline constexpr Field kCpHqdPqWptrPollAddrHi_WptrAddrHi{0, 16};
inline constexpr uint32_t kCpHqdPqDoorbellControl = 0x0C860;   // 0:0x1FB8
inline constexpr Field kCpHqdPqDoorbellControl_DoorbellMode{0, 1};
inline constexpr Field kCpHqdPqDoorbellControl_DoorbellBifDrop{1, 1};
inline constexpr Field kCpHqdPqDoorbellControl_DoorbellOffset{2, 26};
inline constexpr Field kCpHqdPqDoorbellControl_DoorbellSource{28, 1};
inline constexpr Field kCpHqdPqDoorbellControl_DoorbellSchdHit{29, 1};
inline constexpr Field kCpHqdPqDoorbellControl_DoorbellEn{30, 1};
inline constexpr Field kCpHqdPqDoorbellControl_DoorbellHit{31, 1};
inline constexpr uint32_t kCpHqdPqControl = 0x0C868;   // 0:0x1FBA
inline constexpr Field kCpHqdPqControl_QueueSize{0, 6};
inline constexpr Field kCpHqdPqControl_WptrCarry{6, 1};
inline constexpr Field kCpHqdPqControl_RptrCarry{7, 1};
inline constexpr Field kCpHqdPqControl_RptrBlockSize{8, 6};
inline constexpr Field kCpHqdPqControl_QueueFullEn{14, 1};
inline constexpr Field kCpHqdPqControl_PqEmpty{15, 1};
inline constexpr Field kCpHqdPqControl_EndianSwap{16, 2};
inline constexpr Field kCpHqdPqControl_SlotBasedWptr{18, 2};
inline constexpr Field kCpHqdPqControl_MinAvailSize{20, 2};
inline constexpr Field kCpHqdPqControl_ExeDisable{23, 1};
inline constexpr Field kCpHqdPqControl_CachePolicy{24, 2};
inline constexpr Field kCpHqdPqControl_PqVolatile{26, 1};
inline constexpr Field kCpHqdPqControl_NoUpdateRptr{27, 1};
inline constexpr Field kCpHqdPqControl_UnordDispatch{28, 1};
inline constexpr Field kCpHqdPqControl_TunnelDispatch{29, 1};
inline constexpr Field kCpHqdPqControl_PrivState{30, 1};
inline constexpr Field kCpHqdPqControl_KmdQueue{31, 1};
inline constexpr uint32_t kCpHqdIbBaseAddr = 0x0C86C;   // 0:0x1FBB
inline constexpr Field kCpHqdIbBaseAddr_IbBaseAddr{2, 30};
inline constexpr uint32_t kCpHqdIbBaseAddrHi = 0x0C870;   // 0:0x1FBC
inline constexpr Field kCpHqdIbBaseAddrHi_IbBaseAddrHi{0, 16};
inline constexpr uint32_t kCpHqdIbRptr = 0x0C874;   // 0:0x1FBD
inline constexpr Field kCpHqdIbRptr_ConsumedOffset{0, 20};
inline constexpr uint32_t kCpHqdIbControl = 0x0C878;   // 0:0x1FBE
inline constexpr Field kCpHqdIbControl_IbSize{0, 20};
inline constexpr Field kCpHqdIbControl_MinIbAvailSize{20, 2};
inline constexpr Field kCpHqdIbControl_IbExeDisable{23, 1};
inline constexpr Field kCpHqdIbControl_IbCachePolicy{24, 2};
inline constexpr Field kCpHqdIbControl_IbVolatile{26, 1};
inline constexpr Field kCpHqdIbControl_ProcessingIb{31, 1};
inline constexpr uint32_t kCpHqdDequeueRequest = 0x0C884;   // 0:0x1FC1
inline constexpr Field kCpHqdDequeueRequest_DequeueReq{0, 4};
inline constexpr Field kCpHqdDequeueRequest_IqReqPend{4, 1};
inline constexpr Field kCpHqdDequeueRequest_DequeueInt{8, 1};
inline constexpr Field kCpHqdDequeueRequest_IqReqPendEn{9, 1};
inline constexpr Field kCpHqdDequeueRequest_DequeueReqEn{10, 1};
inline constexpr uint32_t kCpMqdControl = 0x0C8AC;   // 0:0x1FCB
inline constexpr Field kCpMqdControl_Vmid{0, 4};
inline constexpr Field kCpMqdControl_PrivState{8, 1};
inline constexpr Field kCpMqdControl_ProcessingMqd{12, 1};
inline constexpr Field kCpMqdControl_ProcessingMqdEn{13, 1};
inline constexpr Field kCpMqdControl_ExeDisable{23, 1};
inline constexpr Field kCpMqdControl_CachePolicy{24, 2};
inline constexpr Field kCpMqdControl_MqdVolatile{26, 1};
inline constexpr uint32_t kCpHqdEopBaseAddr = 0x0C8B8;   // 0:0x1FCE
inline constexpr uint32_t kCpHqdEopBaseAddrHi = 0x0C8BC;   // 0:0x1FCF
inline constexpr Field kCpHqdEopBaseAddrHi_BaseAddrHi{0, 8};
inline constexpr uint32_t kCpHqdEopControl = 0x0C8C0;   // 0:0x1FD0
inline constexpr Field kCpHqdEopControl_EopSize{0, 6};
inline constexpr Field kCpHqdEopControl_ProcessingEop{8, 1};
inline constexpr Field kCpHqdEopControl_ProcessEopEn{12, 1};
inline constexpr Field kCpHqdEopControl_ProcessingEopib{13, 1};
inline constexpr Field kCpHqdEopControl_ProcessEopibEn{14, 1};
inline constexpr Field kCpHqdEopControl_HaltFetcher{21, 1};
inline constexpr Field kCpHqdEopControl_HaltFetcherEn{22, 1};
inline constexpr Field kCpHqdEopControl_ExeDisable{23, 1};
inline constexpr Field kCpHqdEopControl_CachePolicy{24, 2};
inline constexpr Field kCpHqdEopControl_EopVolatile{26, 1};
inline constexpr Field kCpHqdEopControl_SigSemResult{29, 2};
inline constexpr Field kCpHqdEopControl_PendSigSem{31, 1};
inline constexpr uint32_t kCpHqdEopRptr = 0x0C8C4;   // 0:0x1FD1
inline constexpr Field kCpHqdEopRptr_Rptr{0, 13};
inline constexpr Field kCpHqdEopRptr_ResetFetcher{28, 1};
inline constexpr Field kCpHqdEopRptr_DequeuePend{29, 1};
inline constexpr Field kCpHqdEopRptr_RptrEqCsmdWptr{30, 1};
inline constexpr Field kCpHqdEopRptr_InitFetcher{31, 1};
inline constexpr uint32_t kCpHqdEopWptr = 0x0C8C8;   // 0:0x1FD2
inline constexpr Field kCpHqdEopWptr_Wptr{0, 13};
inline constexpr Field kCpHqdEopWptr_EopEmpty{15, 1};
inline constexpr Field kCpHqdEopWptr_EopAvail{16, 13};
inline constexpr uint32_t kCpHqdEopEvents = 0x0C8CC;   // 0:0x1FD3
inline constexpr Field kCpHqdEopEvents_EventCount{0, 12};
inline constexpr Field kCpHqdEopEvents_CsPartialFlushPend{16, 1};
inline constexpr uint32_t kCpHqdCtxSaveBaseAddrLo = 0x0C8D0;   // 0:0x1FD4
inline constexpr Field kCpHqdCtxSaveBaseAddrLo_Addr{12, 20};
inline constexpr uint32_t kCpHqdCtxSaveBaseAddrHi = 0x0C8D4;   // 0:0x1FD5
inline constexpr Field kCpHqdCtxSaveBaseAddrHi_AddrHi{0, 16};
inline constexpr uint32_t kCpHqdCtxSaveControl = 0x0C8D8;   // 0:0x1FD6
inline constexpr Field kCpHqdCtxSaveControl_Policy{3, 2};
inline constexpr Field kCpHqdCtxSaveControl_ExeDisable{23, 1};
inline constexpr uint32_t kCpHqdCntlStackOffset = 0x0C8DC;   // 0:0x1FD7
inline constexpr Field kCpHqdCntlStackOffset_Offset{2, 13};
inline constexpr uint32_t kCpHqdCntlStackSize = 0x0C8E0;   // 0:0x1FD8
inline constexpr Field kCpHqdCntlStackSize_Size{12, 3};
inline constexpr uint32_t kCpHqdWgStateOffset = 0x0C8E4;   // 0:0x1FD9
inline constexpr Field kCpHqdWgStateOffset_Offset{2, 23};
inline constexpr uint32_t kCpHqdCtxSaveSize = 0x0C8E8;   // 0:0x1FDA
inline constexpr Field kCpHqdCtxSaveSize_Size{12, 13};
inline constexpr uint32_t kCpHqdGdsResourceState = 0x0C8EC;   // 0:0x1FDB
inline constexpr Field kCpHqdGdsResourceState_OaRequired{0, 1};
inline constexpr Field kCpHqdGdsResourceState_OaAcquired{1, 1};
inline constexpr Field kCpHqdGdsResourceState_GwsSize{4, 6};
inline constexpr Field kCpHqdGdsResourceState_GwsPntr{12, 6};
inline constexpr uint32_t kCpHqdError = 0x0C8F0;   // 0:0x1FDC
inline constexpr Field kCpHqdError_EdcErrorId{0, 4};
inline constexpr Field kCpHqdError_SuaError{4, 1};
inline constexpr Field kCpHqdError_AqlError{5, 1};
inline constexpr Field kCpHqdError_PqUtcl1Error{8, 1};
inline constexpr Field kCpHqdError_IbUtcl1Error{9, 1};
inline constexpr Field kCpHqdError_EopUtcl1Error{10, 1};
inline constexpr Field kCpHqdError_IqUtcl1Error{11, 1};
inline constexpr Field kCpHqdError_RrptUtcl1Error{12, 1};
inline constexpr Field kCpHqdError_WppUtcl1Error{13, 1};
inline constexpr Field kCpHqdError_SemUtcl1Error{14, 1};
inline constexpr Field kCpHqdError_DmaSrcUtcl1Error{15, 1};
inline constexpr Field kCpHqdError_DmaDstUtcl1Error{16, 1};
inline constexpr Field kCpHqdError_SrUtcl1Error{17, 1};
inline constexpr Field kCpHqdError_QuUtcl1Error{18, 1};
inline constexpr Field kCpHqdError_TcUtcl1Error{19, 1};
inline constexpr uint32_t kCpHqdEopWptrMem = 0x0C8F4;   // 0:0x1FDD
inline constexpr Field kCpHqdEopWptrMem_Wptr{0, 13};
inline constexpr uint32_t kCpHqdPqWptrLo = 0x0C8FC;   // 0:0x1FDF
inline constexpr uint32_t kCpHqdPqWptrHi = 0x0C900;   // 0:0x1FE0
inline constexpr uint32_t kCpHqdSuspendCntlStackOffset = 0x0C904;   // 0:0x1FE1
inline constexpr Field kCpHqdSuspendCntlStackOffset_Offset{2, 13};
inline constexpr uint32_t kCpHqdSuspendCntlStackDwCnt = 0x0C908;   // 0:0x1FE2
inline constexpr Field kCpHqdSuspendCntlStackDwCnt_Cnt{0, 13};
inline constexpr uint32_t kCpHqdSuspendWgStateOffset = 0x0C90C;   // 0:0x1FE3
inline constexpr Field kCpHqdSuspendWgStateOffset_Offset{2, 23};
inline constexpr uint32_t kCpHqdDequeueStatus = 0x0C920;   // 0:0x1FE8
inline constexpr Field kCpHqdDequeueStatus_DequeueStat{0, 4};
inline constexpr Field kCpHqdDequeueStatus_SuspendReqPend{4, 1};
inline constexpr Field kCpHqdDequeueStatus_SuspendReqPendEn{9, 1};
inline constexpr Field kCpHqdDequeueStatus_DequeueStatEn{10, 1};
inline constexpr uint32_t kDidtIndIndex = 0x0CA00;   // 0:0x2020
inline constexpr uint32_t kDidtIndData = 0x0CA04;   // 0:0x2021
inline constexpr uint32_t kGcCacIndIndex = 0x0CA70;   // 0:0x203C
inline constexpr uint32_t kGcCacIndData = 0x0CA74;   // 0:0x203D
inline constexpr uint32_t kTcpUtcl0Status = 0x0CADC;   // 0:0x2057
inline constexpr Field kTcpUtcl0Status_FaultDetected{0, 1};
inline constexpr Field kTcpUtcl0Status_RetryDetected{1, 1};
inline constexpr Field kTcpUtcl0Status_PrtDetected{2, 1};
inline constexpr uint32_t kGdsVmid0Base = 0x0CC00;   // 0:0x20A0
inline constexpr Field kGdsVmid0Base_Base{0, 16};
inline constexpr Field kGdsVmid0Base_Unused{16, 16};
inline constexpr uint32_t kGdsVmid0Size = 0x0CC04;   // 0:0x20A1
inline constexpr Field kGdsVmid0Size_Size{0, 17};
inline constexpr Field kGdsVmid0Size_Unused{17, 15};
inline constexpr uint32_t kGdsGwsVmid0 = 0x0CC80;   // 0:0x20C0
inline constexpr Field kGdsGwsVmid0_Base{0, 6};
inline constexpr Field kGdsGwsVmid0_Unused1{6, 10};
inline constexpr Field kGdsGwsVmid0_Size{16, 7};
inline constexpr Field kGdsGwsVmid0_Unused2{23, 9};
inline constexpr uint32_t kGdsOaVmid0 = 0x0CCC0;   // 0:0x20D0
inline constexpr Field kGdsOaVmid0_Mask{0, 16};
inline constexpr Field kGdsOaVmid0_Unused{16, 16};
inline constexpr uint32_t kGdsComputeMaxWaveId = 0x0CD20;   // 0:0x20E8
inline constexpr Field kGdsComputeMaxWaveId_MaxWaveId{0, 12};
inline constexpr Field kGdsComputeMaxWaveId_Unused{12, 20};
inline constexpr uint32_t kPaScTileSteeringOverride = 0x2835C;   // 1:0x00D7
inline constexpr Field kPaScTileSteeringOverride_Enable{0, 1};
inline constexpr Field kPaScTileSteeringOverride_NumSe{1, 2};
inline constexpr Field kPaScTileSteeringOverride_NumRbPerSe{5, 2};
inline constexpr Field kPaScTileSteeringOverride_DisableSrbslDbOptimizedPacking{8, 1};
inline constexpr Field kPaScTileSteeringOverride_NumSc{12, 2};
inline constexpr Field kPaScTileSteeringOverride_NumRbPerSc{16, 2};
inline constexpr Field kPaScTileSteeringOverride_NumPackerPerSc{20, 1};
inline constexpr uint32_t kScratchReg0 = 0x30100;   // 1:0x2040
inline constexpr uint32_t kScratchReg1 = 0x30104;   // 1:0x2041
inline constexpr uint32_t kScratchReg2 = 0x30108;   // 1:0x2042
inline constexpr uint32_t kScratchReg3 = 0x3010C;   // 1:0x2043
inline constexpr uint32_t kCpCeIb1CmdBufsz = 0x302F8;   // 1:0x20BE
inline constexpr Field kCpCeIb1CmdBufsz_Ib1CmdReqsz{0, 20};
inline constexpr uint32_t kCpCeIb2CmdBufsz = 0x302FC;   // 1:0x20BF
inline constexpr Field kCpCeIb2CmdBufsz_Ib2CmdReqsz{0, 20};
inline constexpr uint32_t kCpIb1CmdBufsz = 0x30300;   // 1:0x20C0
inline constexpr Field kCpIb1CmdBufsz_Ib1CmdReqsz{0, 20};
inline constexpr uint32_t kCpIb2CmdBufsz = 0x30304;   // 1:0x20C1
inline constexpr Field kCpIb2CmdBufsz_Ib2CmdReqsz{0, 20};
inline constexpr uint32_t kCpCeIb1BaseLo = 0x30318;   // 1:0x20C6
inline constexpr Field kCpCeIb1BaseLo_Ib1BaseLo{2, 30};
inline constexpr uint32_t kCpCeIb1BaseHi = 0x3031C;   // 1:0x20C7
inline constexpr Field kCpCeIb1BaseHi_Ib1BaseHi{0, 16};
inline constexpr uint32_t kCpCeIb1Bufsz = 0x30320;   // 1:0x20C8
inline constexpr Field kCpCeIb1Bufsz_Ib1Bufsz{0, 20};
inline constexpr uint32_t kCpCeIb2BaseLo = 0x30324;   // 1:0x20C9
inline constexpr Field kCpCeIb2BaseLo_Ib2BaseLo{2, 30};
inline constexpr uint32_t kCpCeIb2BaseHi = 0x30328;   // 1:0x20CA
inline constexpr Field kCpCeIb2BaseHi_Ib2BaseHi{0, 16};
inline constexpr uint32_t kCpCeIb2Bufsz = 0x3032C;   // 1:0x20CB
inline constexpr Field kCpCeIb2Bufsz_Ib2Bufsz{0, 20};
inline constexpr uint32_t kCpIb1BaseLo = 0x30330;   // 1:0x20CC
inline constexpr Field kCpIb1BaseLo_Ib1BaseLo{2, 30};
inline constexpr uint32_t kCpIb1BaseHi = 0x30334;   // 1:0x20CD
inline constexpr Field kCpIb1BaseHi_Ib1BaseHi{0, 16};
inline constexpr uint32_t kCpIb1Bufsz = 0x30338;   // 1:0x20CE
inline constexpr Field kCpIb1Bufsz_Ib1Bufsz{0, 20};
inline constexpr uint32_t kCpIb2BaseLo = 0x3033C;   // 1:0x20CF
inline constexpr Field kCpIb2BaseLo_Ib2BaseLo{2, 30};
inline constexpr uint32_t kCpIb2BaseHi = 0x30340;   // 1:0x20D0
inline constexpr Field kCpIb2BaseHi_Ib2BaseHi{0, 16};
inline constexpr uint32_t kCpIb2Bufsz = 0x30344;   // 1:0x20D1
inline constexpr Field kCpIb2Bufsz_Ib2Bufsz{0, 20};
inline constexpr uint32_t kGrbmGfxIndex = 0x30800;   // 1:0x2200
inline constexpr Field kGrbmGfxIndex_InstanceIndex{0, 8};
inline constexpr Field kGrbmGfxIndex_SaIndex{8, 8};
inline constexpr Field kGrbmGfxIndex_SeIndex{16, 8};
inline constexpr Field kGrbmGfxIndex_SaBroadcastWrites{29, 1};
inline constexpr Field kGrbmGfxIndex_InstanceBroadcastWrites{30, 1};
inline constexpr Field kGrbmGfxIndex_SeBroadcastWrites{31, 1};
inline constexpr uint32_t kVgtEsgsRingSizeUmd = 0x30900;   // 1:0x2240
inline constexpr uint32_t kVgtGsvsRingSizeUmd = 0x30904;   // 1:0x2241
inline constexpr uint32_t kVgtTfRingSizeUmd = 0x30938;   // 1:0x224E
inline constexpr Field kVgtTfRingSizeUmd_Size{0, 16};
inline constexpr uint32_t kVgtHsOffchipParamUmd = 0x3093C;   // 1:0x224F
inline constexpr Field kVgtHsOffchipParamUmd_OffchipBuffering{0, 9};
inline constexpr Field kVgtHsOffchipParamUmd_OffchipGranularity{9, 2};
inline constexpr uint32_t kVgtTfMemoryBaseUmd = 0x30940;   // 1:0x2250
inline constexpr uint32_t kVgtTfMemoryBaseHiUmd = 0x30984;   // 1:0x2261
inline constexpr Field kVgtTfMemoryBaseHiUmd_BaseHi{0, 8};
inline constexpr uint32_t kPaScLineStippleState = 0x30A04;   // 1:0x2281
inline constexpr Field kPaScLineStippleState_CurrentPtr{0, 4};
inline constexpr Field kPaScLineStippleState_CurrentCount{8, 8};
inline constexpr uint32_t kSpiConfigCntlRemap = 0x31100;   // 1:0x2440
inline constexpr uint32_t kCpMesCntl = 0x3201C;   // 1:0x2807
inline constexpr Field kCpMesCntl_MesInvalidateIcache{4, 1};
inline constexpr Field kCpMesCntl_MesPipe0Reset{16, 1};
inline constexpr Field kCpMesCntl_MesPipe1Reset{17, 1};
inline constexpr Field kCpMesCntl_MesPipe2Reset{18, 1};
inline constexpr Field kCpMesCntl_MesPipe3Reset{19, 1};
inline constexpr Field kCpMesCntl_MesPipe0Active{26, 1};
inline constexpr Field kCpMesCntl_MesPipe1Active{27, 1};
inline constexpr Field kCpMesCntl_MesPipe2Active{28, 1};
inline constexpr Field kCpMesCntl_MesPipe3Active{29, 1};
inline constexpr Field kCpMesCntl_MesHalt{30, 1};
inline constexpr Field kCpMesCntl_MesStep{31, 1};
inline constexpr uint32_t kCpMesHeaderDump = 0x32034;   // 1:0x280D
inline constexpr uint32_t kCpMesInstrPntr = 0x3204C;   // 1:0x2813
inline constexpr Field kCpMesInstrPntr_InstrPntr{0, 20};
inline constexpr uint32_t kCpMesDebugInterruptInstrPntr = 0x32108;   // 1:0x2842
inline constexpr uint32_t kGl1DramBurstCtrl = 0x33410;   // 1:0x2D04
inline constexpr Field kGl1DramBurstCtrl_MaxDramBurst{0, 3};
inline constexpr Field kGl1DramBurstCtrl_BurstDisable{3, 1};
inline constexpr Field kGl1DramBurstCtrl_Gather64bMemoryBurstDisable{4, 1};
inline constexpr Field kGl1DramBurstCtrl_Gather64bIoBurstDisable{5, 1};
inline constexpr uint32_t kGl1PipeSteer = 0x33440;   // 1:0x2D10
inline constexpr Field kGl1PipeSteer_Pipe0{0, 2};
inline constexpr Field kGl1PipeSteer_Pipe1{2, 2};
inline constexpr Field kGl1PipeSteer_Pipe2{4, 2};
inline constexpr Field kGl1PipeSteer_Pipe3{6, 2};
inline constexpr Field kGl1PipeSteer_Pipe4{8, 2};
inline constexpr Field kGl1PipeSteer_Pipe5{10, 2};
inline constexpr Field kGl1PipeSteer_Pipe6{12, 2};
inline constexpr Field kGl1PipeSteer_Pipe7{14, 2};
inline constexpr Field kGl1PipeSteer_Pipe8{16, 2};
inline constexpr Field kGl1PipeSteer_Pipe9{18, 2};
inline constexpr Field kGl1PipeSteer_Pipe10{20, 2};
inline constexpr Field kGl1PipeSteer_Pipe11{22, 2};
inline constexpr Field kGl1PipeSteer_Pipe12{24, 2};
inline constexpr Field kGl1PipeSteer_Pipe13{26, 2};
inline constexpr Field kGl1PipeSteer_Pipe14{28, 2};
inline constexpr Field kGl1PipeSteer_Pipe15{30, 2};
inline constexpr uint32_t kChDramBurstCtrl = 0x33610;   // 1:0x2D84
inline constexpr Field kChDramBurstCtrl_MaxDramBurst{0, 3};
inline constexpr Field kChDramBurstCtrl_BurstDisable{3, 1};
inline constexpr Field kChDramBurstCtrl_Gather64bMemoryBurstDisable{4, 1};
inline constexpr Field kChDramBurstCtrl_Gather64bIoBurstDisable{5, 1};
inline constexpr uint32_t kChPipeSteer = 0x33640;   // 1:0x2D90
inline constexpr Field kChPipeSteer_Pipe0{0, 2};
inline constexpr Field kChPipeSteer_Pipe1{2, 2};
inline constexpr Field kChPipeSteer_Pipe2{4, 2};
inline constexpr Field kChPipeSteer_Pipe3{6, 2};
inline constexpr Field kChPipeSteer_Pipe4{8, 2};
inline constexpr Field kChPipeSteer_Pipe5{10, 2};
inline constexpr Field kChPipeSteer_Pipe6{12, 2};
inline constexpr Field kChPipeSteer_Pipe7{14, 2};
inline constexpr Field kChPipeSteer_Pipe8{16, 2};
inline constexpr Field kChPipeSteer_Pipe9{18, 2};
inline constexpr Field kChPipeSteer_Pipe10{20, 2};
inline constexpr Field kChPipeSteer_Pipe11{22, 2};
inline constexpr Field kChPipeSteer_Pipe12{24, 2};
inline constexpr Field kChPipeSteer_Pipe13{26, 2};
inline constexpr Field kChPipeSteer_Pipe14{28, 2};
inline constexpr Field kChPipeSteer_Pipe15{30, 2};
inline constexpr uint32_t kChVc5Enable = 0x33650;   // 1:0x2D94
inline constexpr Field kChVc5Enable_Utcl2Vc5Enable{1, 1};
inline constexpr uint32_t kGl2cCtrl2 = 0x33804;   // 1:0x2E01
inline constexpr Field kGl2cCtrl2_ProbeFifoSize{0, 4};
inline constexpr Field kGl2cCtrl2_AddrMatchDisable{4, 1};
inline constexpr Field kGl2cCtrl2_FillSize32{5, 1};
inline constexpr Field kGl2cCtrl2_RbToHiPriority{6, 1};
inline constexpr Field kGl2cCtrl2_HitUnderMissDisable{7, 1};
inline constexpr Field kGl2cCtrl2_RoDisable{8, 1};
inline constexpr Field kGl2cCtrl2_ForceMdcInv{9, 1};
inline constexpr Field kGl2cCtrl2_GcrArbCtrl{10, 3};
inline constexpr Field kGl2cCtrl2_GcrAllSet{13, 1};
inline constexpr Field kGl2cCtrl2_MdcPfBlock{14, 2};
inline constexpr Field kGl2cCtrl2_MdcPfMaxSize{16, 1};
inline constexpr Field kGl2cCtrl2_FillSize64{17, 1};
inline constexpr Field kGl2cCtrl2_UseEaEarlywrretOnWriteback{18, 1};
inline constexpr Field kGl2cCtrl2_WritebackAllWaitForAllEaWriteComplete{19, 1};
inline constexpr Field kGl2cCtrl2_MetadataVolatileEn{20, 1};
inline constexpr Field kGl2cCtrl2_RbVolatileEn{21, 1};
inline constexpr Field kGl2cCtrl2_ProbeUnsharedEn{22, 1};
inline constexpr Field kGl2cCtrl2_MaxMinCtrl{23, 2};
inline constexpr Field kGl2cCtrl2_MdcPfLinearMetadata{25, 1};
inline constexpr Field kGl2cCtrl2_MdcUcToCRoEn{26, 1};
inline constexpr Field kGl2cCtrl2_MdcPfMinPageSize{27, 2};
inline constexpr Field kGl2cCtrl2_MdcPfDisable{29, 3};
inline constexpr uint32_t kGl2cAddrMatchMask = 0x3380C;   // 1:0x2E03
inline constexpr uint32_t kGl2cCmCtrl1 = 0x33820;   // 1:0x2E08
inline constexpr Field kGl2cCmCtrl1_HashMask{0, 4};
inline constexpr Field kGl2cCmCtrl1_BurstTimer{8, 8};
inline constexpr Field kGl2cCmCtrl1_RvfSize{16, 4};
inline constexpr Field kGl2cCmCtrl1_WriteCohMode{23, 2};
inline constexpr Field kGl2cCmCtrl1_MdcArbMode{25, 1};
inline constexpr Field kGl2cCmCtrl1_ReadReqOnly{26, 1};
inline constexpr Field kGl2cCmCtrl1_CompToConstantEn{27, 1};
inline constexpr Field kGl2cCmCtrl1_CompToSingleEn{28, 1};
inline constexpr Field kGl2cCmCtrl1_BurstMode{29, 1};
inline constexpr Field kGl2cCmCtrl1_UncompReadbackFilter{30, 1};
inline constexpr Field kGl2cCmCtrl1_WaitAtomicRecompWrite{31, 1};
inline constexpr uint32_t kGl2cCtrl3 = 0x33830;   // 1:0x2E0C
inline constexpr Field kGl2cCtrl3_MetadataMtypeCoherency{0, 2};
inline constexpr Field kGl2cCtrl3_MdcPfColorUseReqMetadata{2, 1};
inline constexpr Field kGl2cCtrl3_MetadataNofill{3, 1};
inline constexpr Field kGl2cCtrl3_MetadataNextClPrefetch{4, 1};
inline constexpr Field kGl2cCtrl3_CompressedAtomicsAvoidEaRead{5, 1};
inline constexpr Field kGl2cCtrl3_HtileToHiPriority{6, 1};
inline constexpr Field kGl2cCtrl3_UncachedWriteAtomicToUcWrite{7, 1};
inline constexpr Field kGl2cCtrl3_IoChannelEnable{8, 1};
inline constexpr Field kGl2cCtrl3_FmaskToHiPriority{9, 1};
inline constexpr Field kGl2cCtrl3_DccCmaskToHiPriority{10, 1};
inline constexpr Field kGl2cCtrl3_BankLinearHashEnable{11, 1};
inline constexpr Field kGl2cCtrl3_CompToConstCamCheckEnable{12, 1};
inline constexpr Field kGl2cCtrl3_FgcgOverride{15, 1};
inline constexpr Field kGl2cCtrl3_Scratch{16, 16};
inline constexpr uint32_t kGl2aAddrMatchMask = 0x33884;   // 1:0x2E21
inline constexpr uint32_t kGl2PipeSteer0 = 0x33894;   // 1:0x2E25
inline constexpr Field kGl2PipeSteer0_Pipe0ToChanInQ0{0, 3};
inline constexpr Field kGl2PipeSteer0_Pipe1ToChanInQ0{4, 3};
inline constexpr Field kGl2PipeSteer0_Pipe2ToChanInQ0{8, 3};
inline constexpr Field kGl2PipeSteer0_Pipe3ToChanInQ0{12, 3};
inline constexpr Field kGl2PipeSteer0_Pipe0ToChanInQ1{16, 3};
inline constexpr Field kGl2PipeSteer0_Pipe1ToChanInQ1{20, 3};
inline constexpr Field kGl2PipeSteer0_Pipe2ToChanInQ1{24, 3};
inline constexpr Field kGl2PipeSteer0_Pipe3ToChanInQ1{28, 3};
inline constexpr uint32_t kGl2PipeSteer1 = 0x33898;   // 1:0x2E26
inline constexpr Field kGl2PipeSteer1_Pipe0ToChanInQ2{0, 3};
inline constexpr Field kGl2PipeSteer1_Pipe1ToChanInQ2{4, 3};
inline constexpr Field kGl2PipeSteer1_Pipe2ToChanInQ2{8, 3};
inline constexpr Field kGl2PipeSteer1_Pipe3ToChanInQ2{12, 3};
inline constexpr Field kGl2PipeSteer1_Pipe0ToChanInQ3{16, 3};
inline constexpr Field kGl2PipeSteer1_Pipe1ToChanInQ3{20, 3};
inline constexpr Field kGl2PipeSteer1_Pipe2ToChanInQ3{24, 3};
inline constexpr Field kGl2PipeSteer1_Pipe3ToChanInQ3{28, 3};
inline constexpr uint32_t kSqPerfcounter0Select = 0x36700;   // 1:0x39C0
inline constexpr Field kSqPerfcounter0Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter0Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter0Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter0Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter1Select = 0x36704;   // 1:0x39C1
inline constexpr Field kSqPerfcounter1Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter1Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter1Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter1Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter2Select = 0x36708;   // 1:0x39C2
inline constexpr Field kSqPerfcounter2Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter2Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter2Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter2Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter3Select = 0x3670C;   // 1:0x39C3
inline constexpr Field kSqPerfcounter3Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter3Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter3Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter3Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter4Select = 0x36710;   // 1:0x39C4
inline constexpr Field kSqPerfcounter4Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter4Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter4Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter4Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter5Select = 0x36714;   // 1:0x39C5
inline constexpr Field kSqPerfcounter5Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter5Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter5Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter5Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter6Select = 0x36718;   // 1:0x39C6
inline constexpr Field kSqPerfcounter6Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter6Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter6Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter6Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter7Select = 0x3671C;   // 1:0x39C7
inline constexpr Field kSqPerfcounter7Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter7Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter7Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter7Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter8Select = 0x36720;   // 1:0x39C8
inline constexpr Field kSqPerfcounter8Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter8Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter8Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter8Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter9Select = 0x36724;   // 1:0x39C9
inline constexpr Field kSqPerfcounter9Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter9Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter9Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter9Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter10Select = 0x36728;   // 1:0x39CA
inline constexpr Field kSqPerfcounter10Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter10Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter10Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter10Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter11Select = 0x3672C;   // 1:0x39CB
inline constexpr Field kSqPerfcounter11Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter11Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter11Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter11Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter12Select = 0x36730;   // 1:0x39CC
inline constexpr Field kSqPerfcounter12Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter12Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter12Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter12Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter13Select = 0x36734;   // 1:0x39CD
inline constexpr Field kSqPerfcounter13Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter13Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter13Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter13Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter14Select = 0x36738;   // 1:0x39CE
inline constexpr Field kSqPerfcounter14Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter14Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter14Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter14Select_PerfMode{28, 4};
inline constexpr uint32_t kSqPerfcounter15Select = 0x3673C;   // 1:0x39CF
inline constexpr Field kSqPerfcounter15Select_PerfSel{0, 9};
inline constexpr Field kSqPerfcounter15Select_SqcBankMask{12, 4};
inline constexpr Field kSqPerfcounter15Select_SpmMode{20, 4};
inline constexpr Field kSqPerfcounter15Select_PerfMode{28, 4};
inline constexpr uint32_t kRlcSpmDeserStartSkew = 0x3722C;   // 1:0x3C8B
inline constexpr Field kRlcSpmDeserStartSkew_DeserStartSkew{0, 7};
inline constexpr uint32_t kRlcSpmGlobalsSampleSkew = 0x37230;   // 1:0x3C8C
inline constexpr Field kRlcSpmGlobalsSampleSkew_GlobalsSampleSkew{0, 7};
inline constexpr uint32_t kRlcSpmGlobalsMuxselSkew = 0x37234;   // 1:0x3C8D
inline constexpr Field kRlcSpmGlobalsMuxselSkew_GlobalsMuxselSkew{0, 7};
inline constexpr uint32_t kRlcSpmSeSampleSkew = 0x37238;   // 1:0x3C8E
inline constexpr Field kRlcSpmSeSampleSkew_SeSampleSkew{0, 7};
inline constexpr uint32_t kRlcSpmSeMuxselSkew = 0x3723C;   // 1:0x3C8F
inline constexpr Field kRlcSpmSeMuxselSkew_SeMuxselSkew{0, 7};
inline constexpr uint32_t kRlcSpmGlbSampledelayIndAddr = 0x37240;   // 1:0x3C90
inline constexpr uint32_t kRlcSpmGlbSampledelayIndData = 0x37244;   // 1:0x3C91
inline constexpr Field kRlcSpmGlbSampledelayIndData_Data{0, 7};
inline constexpr uint32_t kRlcSpmSeSampledelayIndAddr = 0x37248;   // 1:0x3C92
inline constexpr uint32_t kRlcSpmSeSampledelayIndData = 0x3724C;   // 1:0x3C93
inline constexpr Field kRlcSpmSeSampledelayIndData_Data{0, 7};
inline constexpr uint32_t kRlcPerfmonClkCntl = 0x37390;   // 1:0x3CE4
inline constexpr Field kRlcPerfmonClkCntl_PerfmonClockState{0, 1};
inline constexpr uint32_t kRlcCntl = 0x3B000;   // 1:0x4C00
inline constexpr Field kRlcCntl_RlcEnableF32{0, 1};
inline constexpr Field kRlcCntl_ForceRetry{1, 1};
inline constexpr Field kRlcCntl_ReadCacheDisable{2, 1};
inline constexpr Field kRlcCntl_RlcStepF32{3, 1};
inline constexpr uint32_t kRlcStat = 0x3B010;   // 1:0x4C04
inline constexpr Field kRlcStat_RlcBusy{0, 1};
inline constexpr Field kRlcStat_RlcSrmBusy{1, 1};
inline constexpr Field kRlcStat_RlcGpmBusy{2, 1};
inline constexpr Field kRlcStat_RlcSpmBusy{3, 1};
inline constexpr Field kRlcStat_McBusy{4, 1};
inline constexpr Field kRlcStat_RlcThread0Busy{5, 1};
inline constexpr Field kRlcStat_RlcThread1Busy{6, 1};
inline constexpr Field kRlcStat_RlcThread2Busy{7, 1};
inline constexpr uint32_t kRlcSafeMode = 0x3B014;   // 1:0x4C05
inline constexpr Field kRlcSafeMode_Cmd{0, 1};
inline constexpr Field kRlcSafeMode_Message{1, 4};
inline constexpr Field kRlcSafeMode_Response{8, 4};
inline constexpr uint32_t kRlcMemSlpCntl = 0x3B018;   // 1:0x4C06
inline constexpr Field kRlcMemSlpCntl_RlcMemLsEn{0, 1};
inline constexpr Field kRlcMemSlpCntl_RlcMemDsEn{1, 1};
inline constexpr Field kRlcMemSlpCntl_RlcLsDsBusyOverride{7, 1};
inline constexpr Field kRlcMemSlpCntl_RlcMemLsOnDelay{8, 8};
inline constexpr Field kRlcMemSlpCntl_RlcMemLsOffDelay{16, 8};
inline constexpr uint32_t kSmuRlcResponse = 0x3B01C;   // 1:0x4C07
inline constexpr uint32_t kRlcSmuSafeMode = 0x3B024;   // 1:0x4C09
inline constexpr Field kRlcSmuSafeMode_Cmd{0, 1};
inline constexpr Field kRlcSmuSafeMode_Message{1, 4};
inline constexpr Field kRlcSmuSafeMode_Response{8, 4};
inline constexpr uint32_t kRlcIntStat = 0x3B060;   // 1:0x4C18
inline constexpr Field kRlcIntStat_LastCpRlcIntId{0, 8};
inline constexpr Field kRlcIntStat_CpRlcIntPending{8, 1};
inline constexpr uint32_t kRlcGpmDebugInstAddr = 0x3B074;   // 1:0x4C1D
inline constexpr uint32_t kRlcGpmDebugInstA = 0x3B088;   // 1:0x4C22
inline constexpr uint32_t kRlcGpmDebugInstB = 0x3B08C;   // 1:0x4C23
inline constexpr uint32_t kRlcPgCntl = 0x3B10C;   // 1:0x4C43
inline constexpr Field kRlcPgCntl_GfxPowerGatingEnable{0, 1};
inline constexpr Field kRlcPgCntl_GfxPowerGatingSrc{1, 1};
inline constexpr Field kRlcPgCntl_DynPerWgpPgEnable{2, 1};
inline constexpr Field kRlcPgCntl_StaticPerWgpPgEnable{3, 1};
inline constexpr Field kRlcPgCntl_GfxPipelinePgEnable{4, 1};
inline constexpr Field kRlcPgCntl_PgOverride{14, 1};
inline constexpr Field kRlcPgCntl_CpPgDisable{15, 1};
inline constexpr Field kRlcPgCntl_ChubHandshakeEnable{16, 1};
inline constexpr Field kRlcPgCntl_SmuClkSlowdownOnPuEnable{17, 1};
inline constexpr Field kRlcPgCntl_SmuClkSlowdownOnPdEnable{18, 1};
inline constexpr Field kRlcPgCntl_SmuHandshakeEnable{19, 1};
inline constexpr Field kRlcPgCntl_UltraLowVoltageEnable{21, 1};
inline constexpr uint32_t kRlcCgttMgcgOverride = 0x3B120;   // 1:0x4C48
inline constexpr Field kRlcCgttMgcgOverride_RlcCgttSclkOverride{1, 1};
inline constexpr Field kRlcCgttMgcgOverride_GfxipMgcgOverride{2, 1};
inline constexpr Field kRlcCgttMgcgOverride_GfxipCgcgOverride{3, 1};
inline constexpr Field kRlcCgttMgcgOverride_GfxipCglsOverride{4, 1};
inline constexpr Field kRlcCgttMgcgOverride_GrbmCgttSclkOverride{5, 1};
inline constexpr Field kRlcCgttMgcgOverride_GfxipMglsOverride{6, 1};
inline constexpr Field kRlcCgttMgcgOverride_GfxipGfx3dCgOverride{7, 1};
inline constexpr Field kRlcCgttMgcgOverride_GfxipFgcgOverride{8, 1};
inline constexpr Field kRlcCgttMgcgOverride_EnableCgtsLegacy{16, 1};
inline constexpr uint32_t kRlcCgcgCglsCtrl = 0x3B124;   // 1:0x4C49
inline constexpr Field kRlcCgcgCglsCtrl_CgcgEn{0, 1};
inline constexpr Field kRlcCgcgCglsCtrl_CglsEn{1, 1};
inline constexpr Field kRlcCgcgCglsCtrl_CglsRepCompansatDelay{2, 6};
inline constexpr Field kRlcCgcgCglsCtrl_CgcgGfxIdleThreshold{8, 19};
inline constexpr Field kRlcCgcgCglsCtrl_CgcgController{27, 1};
inline constexpr Field kRlcCgcgCglsCtrl_CgcgRegCtrl{28, 1};
inline constexpr Field kRlcCgcgCglsCtrl_SleepMode{29, 2};
inline constexpr Field kRlcCgcgCglsCtrl_SimSiliconEn{31, 1};
inline constexpr uint32_t kRlcGpmGeneral6 = 0x3B1A4;   // 1:0x4C69
inline constexpr uint32_t kRlcSpmMcCntl = 0x3B1C4;   // 1:0x4C71
inline constexpr Field kRlcSpmMcCntl_RlcSpmVmid{0, 4};
inline constexpr Field kRlcSpmMcCntl_RlcSpmPolicy{4, 2};
inline constexpr Field kRlcSpmMcCntl_RlcSpmPerfCntr{6, 1};
inline constexpr Field kRlcSpmMcCntl_RlcSpmFed{7, 1};
inline constexpr Field kRlcSpmMcCntl_RlcSpmMtypeOver{8, 1};
inline constexpr Field kRlcSpmMcCntl_RlcSpmMtype{9, 3};
inline constexpr Field kRlcSpmMcCntl_RlcSpmBc{12, 1};
inline constexpr Field kRlcSpmMcCntl_RlcSpmVol{14, 1};
inline constexpr Field kRlcSpmMcCntl_RlcSpmNofill{15, 1};
inline constexpr uint32_t kRlcSmuMessage = 0x3B1D8;   // 1:0x4C76
inline constexpr uint32_t kRlcPgDelay3 = 0x3B1E0;   // 1:0x4C78
inline constexpr Field kRlcPgDelay3_CgcgActiveBeforeCgpg{0, 8};
inline constexpr uint32_t kRlcSrmCntl = 0x3B200;   // 1:0x4C80
inline constexpr Field kRlcSrmCntl_SrmEnable{0, 1};
inline constexpr Field kRlcSrmCntl_AutoIncrAddr{1, 1};
inline constexpr uint32_t kRlcCsibAddrLo = 0x3B288;   // 1:0x4CA2
inline constexpr uint32_t kRlcCsibAddrHi = 0x3B28C;   // 1:0x4CA3
inline constexpr Field kRlcCsibAddrHi_Address{0, 16};
inline constexpr uint32_t kRlcCsibLength = 0x3B290;   // 1:0x4CA4
inline constexpr uint32_t kRlcSmuCommand = 0x3B2A4;   // 1:0x4CA9
inline constexpr uint32_t kRlcCpSchedulers = 0x3B2A8;   // 1:0x4CAA
inline constexpr Field kRlcCpSchedulers_Scheduler0{0, 8};
inline constexpr Field kRlcCpSchedulers_Scheduler1{8, 8};
inline constexpr Field kRlcCpSchedulers_Scheduler2{16, 8};
inline constexpr Field kRlcCpSchedulers_Scheduler3{24, 8};
inline constexpr uint32_t kRlcSmuArgument1 = 0x3B2AC;   // 1:0x4CAB
inline constexpr uint32_t kRlcSmuArgument2 = 0x3B2B0;   // 1:0x4CAC
inline constexpr uint32_t kRlcCgcgCglsCtrl3d = 0x3B314;   // 1:0x4CC5
inline constexpr Field kRlcCgcgCglsCtrl3d_CgcgEn{0, 1};
inline constexpr Field kRlcCgcgCglsCtrl3d_CglsEn{1, 1};
inline constexpr Field kRlcCgcgCglsCtrl3d_CglsRepCompansatDelay{2, 6};
inline constexpr Field kRlcCgcgCglsCtrl3d_CgcgGfxIdleThreshold{8, 19};
inline constexpr Field kRlcCgcgCglsCtrl3d_CgcgController{27, 1};
inline constexpr Field kRlcCgcgCglsCtrl3d_CgcgRegCtrl{28, 1};
inline constexpr Field kRlcCgcgCglsCtrl3d_SleepMode{29, 2};
inline constexpr Field kRlcCgcgCglsCtrl3d_SimSiliconEn{31, 1};
inline constexpr uint32_t kRlcSpareInt = 0x3B330;   // 1:0x4CCC
inline constexpr Field kRlcSpareInt_Interrupt{0, 1};
inline constexpr uint32_t kRlcUtcl1Status = 0x3B350;   // 1:0x4CD4
inline constexpr Field kRlcUtcl1Status_FaultDetected{0, 1};
inline constexpr Field kRlcUtcl1Status_RetryDetected{1, 1};
inline constexpr Field kRlcUtcl1Status_PrtDetected{2, 1};
inline constexpr Field kRlcUtcl1Status_FaultUtcl1id{8, 6};
inline constexpr Field kRlcUtcl1Status_RetryUtcl1id{16, 6};
inline constexpr Field kRlcUtcl1Status_PrtUtcl1id{24, 6};
inline constexpr uint32_t kRlcSmuArgument3 = 0x3B394;   // 1:0x4CE5
inline constexpr uint32_t kRlcSmuArgument4 = 0x3B398;   // 1:0x4CE6
inline constexpr uint32_t kRlcSppStatus = 0x3B470;   // 1:0x4D1C
inline constexpr Field kRlcSppStatus_SsfBusy{1, 1};
inline constexpr Field kRlcSppStatus_EventArbBusy{2, 1};
inline constexpr Field kRlcSppStatus_SppBusy{31, 1};
inline constexpr uint32_t kRlcLx6CorePdebugInst = 0x3B7AC;   // 1:0x4DEB
inline constexpr uint32_t kRlcRlcsGpmStat2 = 0x3B9D4;   // 1:0x4E75
inline constexpr Field kRlcRlcsGpmStat2_TcTransError{0, 1};
inline constexpr Field kRlcRlcsGpmStat2_RlcPwrNon3dStalled{1, 1};
inline constexpr Field kRlcRlcsGpmStat2_GfxPwrStalledStatus{2, 1};
inline constexpr Field kRlcRlcsGpmStat2_GfxUlvStatus{3, 1};
inline constexpr uint32_t kRlcRlcsBootloadStatus = 0x3BA34;   // 1:0x4E8D
inline constexpr Field kRlcRlcsBootloadStatus_RlcRlcgIramLoaded{0, 1};
inline constexpr Field kRlcRlcsBootloadStatus_BootloadComplete{31, 1};
inline constexpr uint32_t kCgtsSa0Quad0SmCtrlReg = 0x3C000;   // 1:0x5000
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_OnSeqDelay{0, 4};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_OffSeqDelay{4, 8};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_MaskOverride{15, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_BaseMode{16, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_SmMode{17, 3};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_SmModeEnable{20, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_Override{21, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_LsOverride{22, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_CgtsMgcgEn{23, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_CgtsClkenMode{24, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_CgtsSwClken{25, 1};
inline constexpr Field kCgtsSa0Quad0SmCtrlReg_CgtsClkenDelay{26, 6};
inline constexpr uint32_t kCgtsSa0Quad1SmCtrlReg = 0x3C008;   // 1:0x5002
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_OnSeqDelay{0, 4};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_OffSeqDelay{4, 8};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_MaskOverride{15, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_BaseMode{16, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_SmMode{17, 3};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_SmModeEnable{20, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_Override{21, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_LsOverride{22, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_CgtsMgcgEn{23, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_CgtsClkenMode{24, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_CgtsSwClken{25, 1};
inline constexpr Field kCgtsSa0Quad1SmCtrlReg_CgtsClkenDelay{26, 6};
inline constexpr uint32_t kCgtsSa1Quad0SmCtrlReg = 0x3C010;   // 1:0x5004
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_OnSeqDelay{0, 4};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_OffSeqDelay{4, 8};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_MaskOverride{15, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_BaseMode{16, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_SmMode{17, 3};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_SmModeEnable{20, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_Override{21, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_LsOverride{22, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_CgtsMgcgEn{23, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_CgtsClkenMode{24, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_CgtsSwClken{25, 1};
inline constexpr Field kCgtsSa1Quad0SmCtrlReg_CgtsClkenDelay{26, 6};
inline constexpr uint32_t kCgtsSa1Quad1SmCtrlReg = 0x3C018;   // 1:0x5006
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_OnSeqDelay{0, 4};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_OffSeqDelay{4, 8};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_MaskOverride{15, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_BaseMode{16, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_SmMode{17, 3};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_SmModeEnable{20, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_Override{21, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_LsOverride{22, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_CgtsMgcgEn{23, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_CgtsClkenMode{24, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_CgtsSwClken{25, 1};
inline constexpr Field kCgtsSa1Quad1SmCtrlReg_CgtsClkenDelay{26, 6};
inline constexpr uint32_t kCgtsTccDisable = 0x3C028;   // 1:0x500A
inline constexpr Field kCgtsTccDisable_HiTccDisable{8, 8};
inline constexpr Field kCgtsTccDisable_TccDisable{16, 16};
inline constexpr uint32_t kCgtsUserTccDisable = 0x3C02C;   // 1:0x500B
inline constexpr Field kCgtsUserTccDisable_HiTccDisable{8, 8};
inline constexpr Field kCgtsUserTccDisable_TccDisable{16, 16};
inline constexpr uint32_t kCgtsSa0Wgp00Cu0TcpCtrlReg = 0x3C04C;   // 1:0x5013
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp00Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp00Cu1TcpCtrlReg = 0x3C05C;   // 1:0x5017
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp00Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp01Cu0TcpCtrlReg = 0x3C06C;   // 1:0x501B
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp01Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp01Cu1TcpCtrlReg = 0x3C07C;   // 1:0x501F
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp01Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp02Cu0TcpCtrlReg = 0x3C08C;   // 1:0x5023
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp02Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp02Cu1TcpCtrlReg = 0x3C09C;   // 1:0x5027
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp02Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp10Cu0TcpCtrlReg = 0x3C0AC;   // 1:0x502B
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp10Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp10Cu1TcpCtrlReg = 0x3C0BC;   // 1:0x502F
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp10Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp11Cu0TcpCtrlReg = 0x3C0CC;   // 1:0x5033
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp11Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp11Cu1TcpCtrlReg = 0x3C0DC;   // 1:0x5037
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp11Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp00Cu0TcpCtrlReg = 0x3C0EC;   // 1:0x503B
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp00Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp00Cu1TcpCtrlReg = 0x3C0FC;   // 1:0x503F
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp00Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp01Cu0TcpCtrlReg = 0x3C10C;   // 1:0x5043
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp01Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp01Cu1TcpCtrlReg = 0x3C11C;   // 1:0x5047
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp01Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp02Cu0TcpCtrlReg = 0x3C12C;   // 1:0x504B
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp02Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp02Cu1TcpCtrlReg = 0x3C13C;   // 1:0x504F
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp02Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp10Cu0TcpCtrlReg = 0x3C14C;   // 1:0x5053
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp10Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp10Cu1TcpCtrlReg = 0x3C15C;   // 1:0x5057
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp10Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp11Cu0TcpCtrlReg = 0x3C16C;   // 1:0x505B
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp11Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp11Cu1TcpCtrlReg = 0x3C17C;   // 1:0x505F
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp11Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp12Cu0TcpCtrlReg = 0x3C18C;   // 1:0x5063
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp12Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa0Wgp12Cu1TcpCtrlReg = 0x3C19C;   // 1:0x5067
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa0Wgp12Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp12Cu0TcpCtrlReg = 0x3C1AC;   // 1:0x506B
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp12Cu0TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgtsSa1Wgp12Cu1TcpCtrlReg = 0x3C1BC;   // 1:0x506F
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_Tcpf{0, 4};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpfOverride{4, 1};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpfBusyOverride{5, 2};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpfLsOverride{7, 1};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpfSimdbusyOverride{8, 1};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_Tcpi{10, 4};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpiOverride{14, 1};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpiBusyOverride{15, 2};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpiLsOverride{17, 1};
inline constexpr Field kCgtsSa1Wgp12Cu1TcpCtrlReg_TcpiSimdbusyOverride{18, 1};
inline constexpr uint32_t kCgttSpiRa0ClkCtrl = 0x3C1E8;   // 1:0x507A
inline constexpr uint32_t kCgttSpiRa1ClkCtrl = 0x3C1EC;   // 1:0x507B
inline constexpr uint32_t kCgttSpiCsClkCtrl = 0x3C1F0;   // 1:0x507C
inline constexpr uint32_t kCgttSpiPsClkCtrl = 0x3C1F4;   // 1:0x507D
inline constexpr Field kCgttSpiPsClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttSpiPsClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttSpiPsClkCtrl_SoftStallOverride6{16, 1};
inline constexpr Field kCgttSpiPsClkCtrl_SoftStallOverride5{17, 1};
inline constexpr Field kCgttSpiPsClkCtrl_SoftStallOverride4{18, 1};
inline constexpr Field kCgttSpiPsClkCtrl_SoftStallOverride3{19, 1};
inline constexpr Field kCgttSpiPsClkCtrl_SoftStallOverride2{20, 1};
inline constexpr Field kCgttSpiPsClkCtrl_SoftStallOverride1{21, 1};
inline constexpr Field kCgttSpiPsClkCtrl_SoftStallOverride0{22, 1};
inline constexpr Field kCgttSpiPsClkCtrl_Grp6Override{24, 1};
inline constexpr Field kCgttSpiPsClkCtrl_Grp5Override{25, 1};
inline constexpr Field kCgttSpiPsClkCtrl_Grp4Override{26, 1};
inline constexpr Field kCgttSpiPsClkCtrl_Grp3Override{27, 1};
inline constexpr Field kCgttSpiPsClkCtrl_Grp2Override{28, 1};
inline constexpr Field kCgttSpiPsClkCtrl_Grp1Override{29, 1};
inline constexpr Field kCgttSpiPsClkCtrl_Grp0Override{30, 1};
inline constexpr Field kCgttSpiPsClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kCgttSpiClkCtrl = 0x3C200;   // 1:0x5080
inline constexpr Field kCgttSpiClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttSpiClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttSpiClkCtrl_SoftStallOverride6{16, 1};
inline constexpr Field kCgttSpiClkCtrl_SoftStallOverride5{17, 1};
inline constexpr Field kCgttSpiClkCtrl_SoftStallOverride4{18, 1};
inline constexpr Field kCgttSpiClkCtrl_SoftStallOverride3{19, 1};
inline constexpr Field kCgttSpiClkCtrl_SoftStallOverride2{20, 1};
inline constexpr Field kCgttSpiClkCtrl_SoftStallOverride1{21, 1};
inline constexpr Field kCgttSpiClkCtrl_SoftStallOverride0{22, 1};
inline constexpr Field kCgttSpiClkCtrl_Grp6Override{24, 1};
inline constexpr Field kCgttSpiClkCtrl_Grp5Override{25, 1};
inline constexpr Field kCgttSpiClkCtrl_Grp4Override{26, 1};
inline constexpr Field kCgttSpiClkCtrl_Grp3Override{27, 1};
inline constexpr Field kCgttSpiClkCtrl_Grp2Override{28, 1};
inline constexpr Field kCgttSpiClkCtrl_Grp1Override{29, 1};
inline constexpr Field kCgttSpiClkCtrl_Grp0Override{30, 1};
inline constexpr Field kCgttSpiClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kCgttVgtClkCtrl = 0x3C210;   // 1:0x5084
inline constexpr Field kCgttVgtClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttVgtClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttVgtClkCtrl_PerfEnable{15, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftOverride9{24, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftOverride8{25, 1};
inline constexpr Field kCgttVgtClkCtrl_SoftOverride7{26, 1};
inline constexpr Field kCgttVgtClkCtrl_PrimgenOverride{27, 1};
inline constexpr Field kCgttVgtClkCtrl_TessOverride{28, 1};
inline constexpr Field kCgttVgtClkCtrl_GsOverride{29, 1};
inline constexpr Field kCgttVgtClkCtrl_CoreOverride{30, 1};
inline constexpr Field kCgttVgtClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kCgttIaClkCtrl = 0x3C214;   // 1:0x5085
inline constexpr Field kCgttIaClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttIaClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride7{16, 1};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kCgttIaClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kCgttIaClkCtrl_SoftOverride7{24, 1};
inline constexpr Field kCgttIaClkCtrl_PerfEnable{25, 1};
inline constexpr Field kCgttIaClkCtrl_SoftOverride4{27, 1};
inline constexpr Field kCgttIaClkCtrl_SoftOverride3{28, 1};
inline constexpr Field kCgttIaClkCtrl_SoftOverride2{29, 1};
inline constexpr Field kCgttIaClkCtrl_CoreOverride{30, 1};
inline constexpr Field kCgttIaClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kCgttWdClkCtrl = 0x3C218;   // 1:0x5086
inline constexpr Field kCgttWdClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttWdClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttWdClkCtrl_PerfEnable{15, 1};
inline constexpr Field kCgttWdClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kCgttWdClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kCgttWdClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kCgttWdClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kCgttWdClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kCgttWdClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kCgttWdClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kCgttWdClkCtrl_SoftOverride8{25, 1};
inline constexpr Field kCgttWdClkCtrl_SoftOverride7{26, 1};
inline constexpr Field kCgttWdClkCtrl_PrimgenOverride{27, 1};
inline constexpr Field kCgttWdClkCtrl_TessOverride{28, 1};
inline constexpr Field kCgttWdClkCtrl_CoreOverride{29, 1};
inline constexpr Field kCgttWdClkCtrl_RbiuInputOverride{30, 1};
inline constexpr Field kCgttWdClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kCgttGsNggClkCtrl = 0x3C21C;   // 1:0x5087
inline constexpr Field kCgttGsNggClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttGsNggClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttGsNggClkCtrl_PerfEnable{15, 1};
inline constexpr Field kCgttGsNggClkCtrl_DbgEnable{16, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftOverride7{24, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftOverride6{25, 1};
inline constexpr Field kCgttGsNggClkCtrl_SoftOverride5{26, 1};
inline constexpr Field kCgttGsNggClkCtrl_PrimgenOverride{27, 1};
inline constexpr Field kCgttGsNggClkCtrl_Gs1Override{28, 1};
inline constexpr Field kCgttGsNggClkCtrl_Gs0Override{29, 1};
inline constexpr Field kCgttGsNggClkCtrl_RbiuInputOverride{30, 1};
inline constexpr Field kCgttGsNggClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kCgttSqClkCtrl = 0x3C230;   // 1:0x508C
inline constexpr Field kCgttSqClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttSqClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride7{16, 1};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kCgttSqClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kCgttSqClkCtrl_Wclk2dclkOverride{27, 1};
inline constexpr Field kCgttSqClkCtrl_WclkOverride{28, 1};
inline constexpr Field kCgttSqClkCtrl_PerfmonOverride{29, 1};
inline constexpr Field kCgttSqClkCtrl_CoreOverride{30, 1};
inline constexpr Field kCgttSqClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kCgttSqgClkCtrl = 0x3C234;   // 1:0x508D
inline constexpr Field kCgttSqgClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttSqgClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride7{16, 1};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kCgttSqgClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kCgttSqgClkCtrl_TtraceOverride{28, 1};
inline constexpr Field kCgttSqgClkCtrl_PerfmonOverride{29, 1};
inline constexpr Field kCgttSqgClkCtrl_CoreOverride{30, 1};
inline constexpr Field kCgttSqgClkCtrl_RegOverride{31, 1};
inline constexpr uint32_t kSqAluClkCtrl = 0x3C238;   // 1:0x508E
inline constexpr Field kSqAluClkCtrl_ForceWgpOnSa0{0, 16};
inline constexpr Field kSqAluClkCtrl_ForceWgpOnSa1{16, 16};
inline constexpr uint32_t kSqLdsClkCtrl = 0x3C240;   // 1:0x5090
inline constexpr Field kSqLdsClkCtrl_ForceWgpOnSa0{0, 16};
inline constexpr Field kSqLdsClkCtrl_ForceWgpOnSa1{16, 16};
inline constexpr uint32_t kGl2cCgttSclkCtrl = 0x3C2B0;   // 1:0x50AC
inline constexpr Field kGl2cCgttSclkCtrl_OnDelay{0, 4};
inline constexpr Field kGl2cCgttSclkCtrl_OffHysteresis{4, 8};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride7{16, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride7{24, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride6{25, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride5{26, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride4{27, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride3{28, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride2{29, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride1{30, 1};
inline constexpr Field kGl2cCgttSclkCtrl_SoftOverride0{31, 1};
inline constexpr uint32_t kCgttCpfClkCtrl = 0x3C2C4;   // 1:0x50B1
inline constexpr Field kCgttCpfClkCtrl_OnDelay{0, 4};
inline constexpr Field kCgttCpfClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kCgttCpfClkCtrl_MglsOverride{15, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride7{16, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftOverridePerfmon{26, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftOverridePrt{27, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftOverrideCmp{28, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftOverrideGfx{29, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftOverrideDyn{30, 1};
inline constexpr Field kCgttCpfClkCtrl_SoftOverrideReg{31, 1};
inline constexpr uint32_t kUtcl1CgttClkCtrl = 0x3C30C;   // 1:0x50C3
inline constexpr Field kUtcl1CgttClkCtrl_OnDelay{0, 4};
inline constexpr Field kUtcl1CgttClkCtrl_OffHysteresis{4, 8};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride7{16, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride6{17, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride5{18, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride4{19, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride3{20, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride2{21, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride1{22, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftStallOverride0{23, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftOverride6{25, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftOverride5{26, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftOverride4{27, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftOverride3{28, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftOverride2{29, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftOverride1{30, 1};
inline constexpr Field kUtcl1CgttClkCtrl_SoftOverride0{31, 1};
inline constexpr uint32_t kCpHypPfpUcodeAddr = 0x3E050;   // 1:0x5814
inline constexpr uint32_t kCpHypPfpUcodeData = 0x3E054;   // 1:0x5815
inline constexpr uint32_t kCpHypMeUcodeAddr = 0x3E058;   // 1:0x5816
inline constexpr uint32_t kCpHypMeUcodeData = 0x3E05C;   // 1:0x5817
inline constexpr uint32_t kCpHypCeUcodeAddr = 0x3E060;   // 1:0x5818
inline constexpr uint32_t kCpHypCeUcodeData = 0x3E064;   // 1:0x5819
inline constexpr uint32_t kCpMecMe1UcodeAddr = 0x3E068;   // 1:0x581A
inline constexpr Field kCpMecMe1UcodeAddr_UcodeAddr{0, 20};
inline constexpr uint32_t kCpMecMe1UcodeData = 0x3E06C;   // 1:0x581B
inline constexpr uint32_t kCpPfpIcBaseLo = 0x3E100;   // 1:0x5840
inline constexpr Field kCpPfpIcBaseLo_IcBaseLo{12, 20};
inline constexpr uint32_t kCpPfpIcBaseHi = 0x3E104;   // 1:0x5841
inline constexpr Field kCpPfpIcBaseHi_IcBaseHi{0, 16};
inline constexpr uint32_t kCpPfpIcBaseCntl = 0x3E108;   // 1:0x5842
inline constexpr Field kCpPfpIcBaseCntl_Vmid{0, 4};
inline constexpr Field kCpPfpIcBaseCntl_AddressClamp{4, 1};
inline constexpr Field kCpPfpIcBaseCntl_ExeDisable{23, 1};
inline constexpr Field kCpPfpIcBaseCntl_CachePolicy{24, 2};
inline constexpr uint32_t kCpPfpIcOpCntl = 0x3E10C;   // 1:0x5843
inline constexpr Field kCpPfpIcOpCntl_InvalidateCache{0, 1};
inline constexpr Field kCpPfpIcOpCntl_InvalidateCacheComplete{1, 1};
inline constexpr Field kCpPfpIcOpCntl_PrimeIcache{4, 1};
inline constexpr Field kCpPfpIcOpCntl_IcachePrimed{5, 1};
inline constexpr uint32_t kCpMeIcBaseLo = 0x3E110;   // 1:0x5844
inline constexpr Field kCpMeIcBaseLo_IcBaseLo{12, 20};
inline constexpr uint32_t kCpMeIcBaseHi = 0x3E114;   // 1:0x5845
inline constexpr Field kCpMeIcBaseHi_IcBaseHi{0, 16};
inline constexpr uint32_t kCpMeIcBaseCntl = 0x3E118;   // 1:0x5846
inline constexpr Field kCpMeIcBaseCntl_Vmid{0, 4};
inline constexpr Field kCpMeIcBaseCntl_AddressClamp{4, 1};
inline constexpr Field kCpMeIcBaseCntl_ExeDisable{23, 1};
inline constexpr Field kCpMeIcBaseCntl_CachePolicy{24, 2};
inline constexpr uint32_t kCpMeIcOpCntl = 0x3E11C;   // 1:0x5847
inline constexpr Field kCpMeIcOpCntl_InvalidateCache{0, 1};
inline constexpr Field kCpMeIcOpCntl_InvalidateCacheComplete{1, 1};
inline constexpr Field kCpMeIcOpCntl_PrimeIcache{4, 1};
inline constexpr Field kCpMeIcOpCntl_IcachePrimed{5, 1};
inline constexpr uint32_t kCpCeIcBaseLo = 0x3E120;   // 1:0x5848
inline constexpr Field kCpCeIcBaseLo_IcBaseLo{12, 20};
inline constexpr uint32_t kCpCeIcBaseHi = 0x3E124;   // 1:0x5849
inline constexpr Field kCpCeIcBaseHi_IcBaseHi{0, 16};
inline constexpr uint32_t kCpCeIcBaseCntl = 0x3E128;   // 1:0x584A
inline constexpr Field kCpCeIcBaseCntl_Vmid{0, 4};
inline constexpr Field kCpCeIcBaseCntl_AddressClamp{4, 1};
inline constexpr Field kCpCeIcBaseCntl_ExeDisable{23, 1};
inline constexpr Field kCpCeIcBaseCntl_CachePolicy{24, 2};
inline constexpr uint32_t kCpCeIcOpCntl = 0x3E12C;   // 1:0x584B
inline constexpr Field kCpCeIcOpCntl_InvalidateCache{0, 1};
inline constexpr Field kCpCeIcOpCntl_InvalidateCacheComplete{1, 1};
inline constexpr Field kCpCeIcOpCntl_PrimeIcache{4, 1};
inline constexpr Field kCpCeIcOpCntl_IcachePrimed{5, 1};
inline constexpr uint32_t kCpCpcIcBaseLo = 0x3E130;   // 1:0x584C
inline constexpr Field kCpCpcIcBaseLo_IcBaseLo{12, 20};
inline constexpr uint32_t kCpCpcIcBaseHi = 0x3E134;   // 1:0x584D
inline constexpr Field kCpCpcIcBaseHi_IcBaseHi{0, 16};
inline constexpr uint32_t kCpCpcIcBaseCntl = 0x3E138;   // 1:0x584E
inline constexpr Field kCpCpcIcBaseCntl_Vmid{0, 4};
inline constexpr Field kCpCpcIcBaseCntl_AddressClamp{4, 1};
inline constexpr Field kCpCpcIcBaseCntl_ExeDisable{23, 1};
inline constexpr Field kCpCpcIcBaseCntl_CachePolicy{24, 2};
inline constexpr uint32_t kCpCpcIcOpCntl = 0x3E13C;   // 1:0x584F
inline constexpr Field kCpCpcIcOpCntl_InvalidateCache{0, 1};
inline constexpr Field kCpCpcIcOpCntl_InvalidateCacheComplete{1, 1};
inline constexpr Field kCpCpcIcOpCntl_PrimeIcache{4, 1};
inline constexpr Field kCpCpcIcOpCntl_IcachePrimed{5, 1};
inline constexpr uint32_t kSdma0UcodeAddr = 0x3E200;   // 1:0x5880
inline constexpr Field kSdma0UcodeAddr_Value{0, 14};
inline constexpr uint32_t kSdma0UcodeData = 0x3E204;   // 1:0x5881
inline constexpr uint32_t kSdma0VmCntl = 0x3E24C;   // 1:0x5893
inline constexpr Field kSdma0VmCntl_Cmd{0, 4};
inline constexpr uint32_t kGrbmCamIndex = 0x3E810;   // 1:0x5A04
inline constexpr Field kGrbmCamIndex_CamIndex{0, 4};
inline constexpr uint32_t kGrbmCamData = 0x3E814;   // 1:0x5A05
inline constexpr Field kGrbmCamData_CamAddr{0, 16};
inline constexpr Field kGrbmCamData_CamRemapaddr{16, 16};
inline constexpr uint32_t kGrbmCamDataUpper = 0x3E818;   // 1:0x5A06
inline constexpr Field kGrbmCamDataUpper_CamAddr{0, 2};
inline constexpr Field kGrbmCamDataUpper_CamRemapaddr{16, 2};
inline constexpr uint32_t kRlcClkCntl = 0x3ECC4;   // 1:0x5B31
inline constexpr Field kRlcClkCntl_RlcSrmClkCntl{0, 2};
inline constexpr Field kRlcClkCntl_RlcSpmClkCntl{2, 2};
inline constexpr Field kRlcClkCntl_RlcGpmClkCntl{4, 1};
inline constexpr Field kRlcClkCntl_RlcCmnClkCntl{5, 1};
inline constexpr Field kRlcClkCntl_RlcTcClkCntl{6, 1};
inline constexpr Field kRlcClkCntl_RlcSramClkGaterOverride{8, 1};
inline constexpr Field kRlcClkCntl_RlcSppClkCntl{10, 2};
inline constexpr Field kRlcClkCntl_RlcTcFgcgRepOverride{12, 1};
inline constexpr Field kRlcClkCntl_RlcDfllClkCntl{13, 1};
inline constexpr uint32_t kRlcHypResetVector = 0x3ED50;   // 1:0x5B54
inline constexpr Field kRlcHypResetVector_ColdBootExit{0, 1};
inline constexpr Field kRlcHypResetVector_VddgfxExit{1, 1};
inline constexpr Field kRlcHypResetVector_WarmResetExit{2, 1};
inline constexpr Field kRlcHypResetVector_VfFlrExit{3, 1};
inline constexpr uint32_t kRlcHypBootloadSize = 0x3ED70;   // 1:0x5B5C
inline constexpr Field kRlcHypBootloadSize_Size{0, 26};
inline constexpr uint32_t kRlcHypBootloadAddrLo = 0x3ED74;   // 1:0x5B5D
inline constexpr uint32_t kRlcHypBootloadAddrHi = 0x3ED78;   // 1:0x5B5E
inline constexpr uint32_t kRlcGpmUcodeAddr = 0x3ED84;   // 1:0x5B61
inline constexpr Field kRlcGpmUcodeAddr_UcodeAddr{0, 14};
inline constexpr uint32_t kRlcGpmUcodeData = 0x3ED88;   // 1:0x5B62
inline constexpr uint32_t kCpgPspDebug = 0x3F040;   // 1:0x5C10
inline constexpr Field kCpgPspDebug_GpaOverride{3, 1};
inline constexpr uint32_t kCpcPspDebug = 0x3F044;   // 1:0x5C11
inline constexpr Field kCpcPspDebug_GpaOverride{3, 1};
}  // namespace gc

// --- Multimedia hub (MMHUB 2.0)
namespace mmhub {
inline constexpr uint32_t kSegmentBases[] = {0x1A000, 0x2408800};
inline constexpr uint32_t kUsedSegments = 0x1;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kDagb0CntlMisc2 = 0x681C4;   // 0:0x0071
inline constexpr Field kDagb0CntlMisc2_UrgBoostEnable{0, 1};
inline constexpr Field kDagb0CntlMisc2_UrgHaltEnable{1, 1};
inline constexpr Field kDagb0CntlMisc2_DisableWrreqCg{2, 1};
inline constexpr Field kDagb0CntlMisc2_DisableWrretCg{3, 1};
inline constexpr Field kDagb0CntlMisc2_DisableRdreqCg{4, 1};
inline constexpr Field kDagb0CntlMisc2_DisableRdretCg{5, 1};
inline constexpr Field kDagb0CntlMisc2_DisableTlbwrCg{6, 1};
inline constexpr Field kDagb0CntlMisc2_DisableTlbrdCg{7, 1};
inline constexpr Field kDagb0CntlMisc2_DisableEawrreqBusy{8, 1};
inline constexpr Field kDagb0CntlMisc2_DisableEardreqBusy{9, 1};
inline constexpr Field kDagb0CntlMisc2_SwapCtl{10, 1};
inline constexpr Field kDagb0CntlMisc2_EnableParityCheck{11, 1};
inline constexpr uint32_t kMmAtcL2MiscCg = 0x69928;   // 0:0x064A
inline constexpr Field kMmAtcL2MiscCg_Offdly{6, 6};
inline constexpr Field kMmAtcL2MiscCg_Enable{18, 1};
inline constexpr Field kMmAtcL2MiscCg_MemLsEnable{19, 1};
inline constexpr uint32_t kMmvmL2Cntl = 0x69A00;   // 0:0x0680
inline constexpr Field kMmvmL2Cntl_EnableL2Cache{0, 1};
inline constexpr Field kMmvmL2Cntl_EnableL2FragmentProcessing{1, 1};
inline constexpr Field kMmvmL2Cntl_L2CachePteEndianSwapMode{2, 2};
inline constexpr Field kMmvmL2Cntl_L2CachePdeEndianSwapMode{4, 2};
inline constexpr Field kMmvmL2Cntl_L2Pde0CacheTagGenerationMode{8, 1};
inline constexpr Field kMmvmL2Cntl_EnableL2PteCacheLruUpdateByWrite{9, 1};
inline constexpr Field kMmvmL2Cntl_EnableL2Pde0CacheLruUpdateByWrite{10, 1};
inline constexpr Field kMmvmL2Cntl_EnableDefaultPageOutToSystemMemory{11, 1};
inline constexpr Field kMmvmL2Cntl_L2Pde0CacheSplitMode{12, 3};
inline constexpr Field kMmvmL2Cntl_EffectiveL2QueueSize{15, 3};
inline constexpr Field kMmvmL2Cntl_PdeFaultClassification{18, 1};
inline constexpr Field kMmvmL2Cntl_Context1IdentityAccessMode{19, 2};
inline constexpr Field kMmvmL2Cntl_IdentityModeFragmentSize{21, 5};
inline constexpr Field kMmvmL2Cntl_L2PteCacheAddrMode{26, 2};
inline constexpr uint32_t kMmvmL2Cntl2 = 0x69A04;   // 0:0x0681
inline constexpr Field kMmvmL2Cntl2_InvalidateAllL1Tlbs{0, 1};
inline constexpr Field kMmvmL2Cntl2_InvalidateL2Cache{1, 1};
inline constexpr Field kMmvmL2Cntl2_DisableInvalidatePerDomain{21, 1};
inline constexpr Field kMmvmL2Cntl2_DisableBigkCacheOptimization{22, 1};
inline constexpr Field kMmvmL2Cntl2_L2PteCacheVmidMode{23, 3};
inline constexpr Field kMmvmL2Cntl2_InvalidateCacheMode{26, 2};
inline constexpr Field kMmvmL2Cntl2_PdeCacheEffectiveSize{28, 3};
inline constexpr uint32_t kMmvmL2Cntl3 = 0x69A08;   // 0:0x0682
inline constexpr Field kMmvmL2Cntl3_BankSelect{0, 6};
inline constexpr Field kMmvmL2Cntl3_L2CacheUpdateMode{6, 2};
inline constexpr Field kMmvmL2Cntl3_L2CacheUpdateWildcardReferenceValue{8, 5};
inline constexpr Field kMmvmL2Cntl3_L2CacheBigkFragmentSize{15, 5};
inline constexpr Field kMmvmL2Cntl3_L2CacheBigkAssociativity{20, 1};
inline constexpr Field kMmvmL2Cntl3_L2Cache4kEffectiveSize{21, 3};
inline constexpr Field kMmvmL2Cntl3_L2CacheBigkEffectiveSize{24, 4};
inline constexpr Field kMmvmL2Cntl3_L2Cache4kForceMiss{28, 1};
inline constexpr Field kMmvmL2Cntl3_L2CacheBigkForceMiss{29, 1};
inline constexpr Field kMmvmL2Cntl3_PdeCacheForceMiss{30, 1};
inline constexpr Field kMmvmL2Cntl3_L2Cache4kAssociativity{31, 1};
inline constexpr uint32_t kMmvmL2ProtectionFaultCntl = 0x69A20;   // 0:0x0688
inline constexpr Field kMmvmL2ProtectionFaultCntl_ClearProtectionFaultStatusAddr{0, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_AllowSubsequentProtectionFaultStatusAddrUpdates{1, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_RangeProtectionFaultEnableDefault{2, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_Pde0ProtectionFaultEnableDefault{3, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_Pde1ProtectionFaultEnableDefault{4, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_Pde2ProtectionFaultEnableDefault{5, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_TranslateFurtherProtectionFaultEnableDefault{6, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_NackProtectionFaultEnableDefault{7, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_DummyPageProtectionFaultEnableDefault{8, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_ValidProtectionFaultEnableDefault{9, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_ReadProtectionFaultEnableDefault{10, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_WriteProtectionFaultEnableDefault{11, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_ExecuteProtectionFaultEnableDefault{12, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_ClientIdNoRetryFaultInterrupt{13, 16};
inline constexpr Field kMmvmL2ProtectionFaultCntl_OtherClientIdNoRetryFaultInterrupt{29, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_CrashOnNoRetryFault{30, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl_CrashOnRetryFault{31, 1};
inline constexpr uint32_t kMmvmL2ProtectionFaultCntl2 = 0x69A24;   // 0:0x0689
inline constexpr Field kMmvmL2ProtectionFaultCntl2_ClientIdPrtFaultInterrupt{0, 16};
inline constexpr Field kMmvmL2ProtectionFaultCntl2_OtherClientIdPrtFaultInterrupt{16, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl2_ActivePageMigrationPte{17, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl2_ActivePageMigrationPteReadRetry{18, 1};
inline constexpr Field kMmvmL2ProtectionFaultCntl2_EnableRetryFaultInterrupt{19, 1};
inline constexpr uint32_t kMmvmL2ProtectionFaultStatus = 0x69A30;   // 0:0x068C
inline constexpr Field kMmvmL2ProtectionFaultStatus_MoreFaults{0, 1};
inline constexpr Field kMmvmL2ProtectionFaultStatus_WalkerError{1, 3};
inline constexpr Field kMmvmL2ProtectionFaultStatus_PermissionFaults{4, 4};
inline constexpr Field kMmvmL2ProtectionFaultStatus_MappingError{8, 1};
inline constexpr Field kMmvmL2ProtectionFaultStatus_Cid{9, 9};
inline constexpr Field kMmvmL2ProtectionFaultStatus_Rw{18, 1};
inline constexpr Field kMmvmL2ProtectionFaultStatus_Atomic{19, 1};
inline constexpr Field kMmvmL2ProtectionFaultStatus_Vmid{20, 4};
inline constexpr Field kMmvmL2ProtectionFaultStatus_Vf{24, 1};
inline constexpr Field kMmvmL2ProtectionFaultStatus_Vfid{25, 5};
inline constexpr uint32_t kMmvmL2ProtectionFaultDefaultAddrLo32 = 0x69A3C;   // 0:0x068F
inline constexpr uint32_t kMmvmL2ProtectionFaultDefaultAddrHi32 = 0x69A40;   // 0:0x0690
inline constexpr Field kMmvmL2ProtectionFaultDefaultAddrHi32_PhysicalPageAddrHi4{0, 4};
inline constexpr uint32_t kMmvmL2Context1IdentityApertureLowAddrLo32 = 0x69A48;   // 0:0x0692
inline constexpr uint32_t kMmvmL2Context1IdentityApertureLowAddrHi32 = 0x69A4C;   // 0:0x0693
inline constexpr Field kMmvmL2Context1IdentityApertureLowAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kMmvmL2Context1IdentityApertureHighAddrLo32 = 0x69A50;   // 0:0x0694
inline constexpr uint32_t kMmvmL2Context1IdentityApertureHighAddrHi32 = 0x69A54;   // 0:0x0695
inline constexpr Field kMmvmL2Context1IdentityApertureHighAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kMmvmL2ContextIdentityPhysicalOffsetLo32 = 0x69A58;   // 0:0x0696
inline constexpr uint32_t kMmvmL2ContextIdentityPhysicalOffsetHi32 = 0x69A5C;   // 0:0x0697
inline constexpr Field kMmvmL2ContextIdentityPhysicalOffsetHi32_PhysicalPageOffsetHi4{0, 4};
inline constexpr uint32_t kMmvmL2Cntl4 = 0x69A60;   // 0:0x0698
inline constexpr Field kMmvmL2Cntl4_L2Cache4kPartitionCount{0, 6};
inline constexpr Field kMmvmL2Cntl4_VmcTapPdeRequestPhysical{6, 1};
inline constexpr Field kMmvmL2Cntl4_VmcTapPteRequestPhysical{7, 1};
inline constexpr Field kMmvmL2Cntl4_MmNonrtIfifoActiveTransactionLimit{8, 10};
inline constexpr Field kMmvmL2Cntl4_MmSoftrtIfifoActiveTransactionLimit{18, 10};
inline constexpr Field kMmvmL2Cntl4_BpmCgcglsOverride{28, 1};
inline constexpr Field kMmvmL2Cntl4_GcChFgcgOff{29, 1};
inline constexpr uint32_t kMmvmL2Cntl5 = 0x69A84;   // 0:0x06A1
inline constexpr Field kMmvmL2Cntl5_L2CacheSmallkFragmentSize{0, 5};
inline constexpr Field kMmvmL2Cntl5_WalkerPriorityClientId{5, 9};
inline constexpr uint32_t kMmvmContext0Cntl = 0x69B00;   // 0:0x06C0
inline constexpr Field kMmvmContext0Cntl_EnableContext{0, 1};
inline constexpr Field kMmvmContext0Cntl_PageTableDepth{1, 2};
inline constexpr Field kMmvmContext0Cntl_PageTableBlockSize{3, 4};
inline constexpr Field kMmvmContext0Cntl_RetryPermissionOrInvalidPageFault{7, 1};
inline constexpr Field kMmvmContext0Cntl_RetryOtherFault{8, 1};
inline constexpr Field kMmvmContext0Cntl_RangeProtectionFaultEnableInterrupt{9, 1};
inline constexpr Field kMmvmContext0Cntl_RangeProtectionFaultEnableDefault{10, 1};
inline constexpr Field kMmvmContext0Cntl_DummyPageProtectionFaultEnableInterrupt{11, 1};
inline constexpr Field kMmvmContext0Cntl_DummyPageProtectionFaultEnableDefault{12, 1};
inline constexpr Field kMmvmContext0Cntl_Pde0ProtectionFaultEnableInterrupt{13, 1};
inline constexpr Field kMmvmContext0Cntl_Pde0ProtectionFaultEnableDefault{14, 1};
inline constexpr Field kMmvmContext0Cntl_ValidProtectionFaultEnableInterrupt{15, 1};
inline constexpr Field kMmvmContext0Cntl_ValidProtectionFaultEnableDefault{16, 1};
inline constexpr Field kMmvmContext0Cntl_ReadProtectionFaultEnableInterrupt{17, 1};
inline constexpr Field kMmvmContext0Cntl_ReadProtectionFaultEnableDefault{18, 1};
inline constexpr Field kMmvmContext0Cntl_WriteProtectionFaultEnableInterrupt{19, 1};
inline constexpr Field kMmvmContext0Cntl_WriteProtectionFaultEnableDefault{20, 1};
inline constexpr Field kMmvmContext0Cntl_ExecuteProtectionFaultEnableInterrupt{21, 1};
inline constexpr Field kMmvmContext0Cntl_ExecuteProtectionFaultEnableDefault{22, 1};
inline constexpr uint32_t kMmvmContext1Cntl = 0x69B04;   // 0:0x06C1
inline constexpr Field kMmvmContext1Cntl_EnableContext{0, 1};
inline constexpr Field kMmvmContext1Cntl_PageTableDepth{1, 2};
inline constexpr Field kMmvmContext1Cntl_PageTableBlockSize{3, 4};
inline constexpr Field kMmvmContext1Cntl_RetryPermissionOrInvalidPageFault{7, 1};
inline constexpr Field kMmvmContext1Cntl_RetryOtherFault{8, 1};
inline constexpr Field kMmvmContext1Cntl_RangeProtectionFaultEnableInterrupt{9, 1};
inline constexpr Field kMmvmContext1Cntl_RangeProtectionFaultEnableDefault{10, 1};
inline constexpr Field kMmvmContext1Cntl_DummyPageProtectionFaultEnableInterrupt{11, 1};
inline constexpr Field kMmvmContext1Cntl_DummyPageProtectionFaultEnableDefault{12, 1};
inline constexpr Field kMmvmContext1Cntl_Pde0ProtectionFaultEnableInterrupt{13, 1};
inline constexpr Field kMmvmContext1Cntl_Pde0ProtectionFaultEnableDefault{14, 1};
inline constexpr Field kMmvmContext1Cntl_ValidProtectionFaultEnableInterrupt{15, 1};
inline constexpr Field kMmvmContext1Cntl_ValidProtectionFaultEnableDefault{16, 1};
inline constexpr Field kMmvmContext1Cntl_ReadProtectionFaultEnableInterrupt{17, 1};
inline constexpr Field kMmvmContext1Cntl_ReadProtectionFaultEnableDefault{18, 1};
inline constexpr Field kMmvmContext1Cntl_WriteProtectionFaultEnableInterrupt{19, 1};
inline constexpr Field kMmvmContext1Cntl_WriteProtectionFaultEnableDefault{20, 1};
inline constexpr Field kMmvmContext1Cntl_ExecuteProtectionFaultEnableInterrupt{21, 1};
inline constexpr Field kMmvmContext1Cntl_ExecuteProtectionFaultEnableDefault{22, 1};
inline constexpr uint32_t kMmvmInvalidateEng0Sem = 0x69B44;   // 0:0x06D1
inline constexpr Field kMmvmInvalidateEng0Sem_Semaphore{0, 1};
inline constexpr uint32_t kMmvmInvalidateEng0Req = 0x69B8C;   // 0:0x06E3
inline constexpr Field kMmvmInvalidateEng0Req_PerVmidInvalidateReq{0, 16};
inline constexpr Field kMmvmInvalidateEng0Req_FlushType{16, 3};
inline constexpr Field kMmvmInvalidateEng0Req_InvalidateL2Ptes{19, 1};
inline constexpr Field kMmvmInvalidateEng0Req_InvalidateL2Pde0{20, 1};
inline constexpr Field kMmvmInvalidateEng0Req_InvalidateL2Pde1{21, 1};
inline constexpr Field kMmvmInvalidateEng0Req_InvalidateL2Pde2{22, 1};
inline constexpr Field kMmvmInvalidateEng0Req_InvalidateL1Ptes{23, 1};
inline constexpr Field kMmvmInvalidateEng0Req_ClearProtectionFaultStatusAddr{24, 1};
inline constexpr Field kMmvmInvalidateEng0Req_LogRequest{25, 1};
inline constexpr Field kMmvmInvalidateEng0Req_Invalidate4kPagesOnly{26, 1};
inline constexpr uint32_t kMmvmInvalidateEng1Req = 0x69B90;   // 0:0x06E4
inline constexpr Field kMmvmInvalidateEng1Req_PerVmidInvalidateReq{0, 16};
inline constexpr Field kMmvmInvalidateEng1Req_FlushType{16, 3};
inline constexpr Field kMmvmInvalidateEng1Req_InvalidateL2Ptes{19, 1};
inline constexpr Field kMmvmInvalidateEng1Req_InvalidateL2Pde0{20, 1};
inline constexpr Field kMmvmInvalidateEng1Req_InvalidateL2Pde1{21, 1};
inline constexpr Field kMmvmInvalidateEng1Req_InvalidateL2Pde2{22, 1};
inline constexpr Field kMmvmInvalidateEng1Req_InvalidateL1Ptes{23, 1};
inline constexpr Field kMmvmInvalidateEng1Req_ClearProtectionFaultStatusAddr{24, 1};
inline constexpr Field kMmvmInvalidateEng1Req_LogRequest{25, 1};
inline constexpr Field kMmvmInvalidateEng1Req_Invalidate4kPagesOnly{26, 1};
inline constexpr uint32_t kMmvmInvalidateEng0Ack = 0x69BD4;   // 0:0x06F5
inline constexpr Field kMmvmInvalidateEng0Ack_PerVmidInvalidateAck{0, 16};
inline constexpr Field kMmvmInvalidateEng0Ack_Semaphore{16, 1};
inline constexpr uint32_t kMmvmInvalidateEng0AddrRangeLo32 = 0x69C1C;   // 0:0x0707
inline constexpr Field kMmvmInvalidateEng0AddrRangeLo32_SBit{0, 1};
inline constexpr Field kMmvmInvalidateEng0AddrRangeLo32_LogiPageAddrRangeLo31{1, 31};
inline constexpr uint32_t kMmvmInvalidateEng0AddrRangeHi32 = 0x69C20;   // 0:0x0708
inline constexpr Field kMmvmInvalidateEng0AddrRangeHi32_LogiPageAddrRangeHi5{0, 5};
inline constexpr uint32_t kMmvmInvalidateEng1AddrRangeLo32 = 0x69C24;   // 0:0x0709
inline constexpr Field kMmvmInvalidateEng1AddrRangeLo32_SBit{0, 1};
inline constexpr Field kMmvmInvalidateEng1AddrRangeLo32_LogiPageAddrRangeLo31{1, 31};
inline constexpr uint32_t kMmvmContext0PageTableBaseAddrLo32 = 0x69CAC;   // 0:0x072B
inline constexpr uint32_t kMmvmContext0PageTableBaseAddrHi32 = 0x69CB0;   // 0:0x072C
inline constexpr uint32_t kMmvmContext1PageTableBaseAddrLo32 = 0x69CB4;   // 0:0x072D
inline constexpr uint32_t kMmvmContext0PageTableStartAddrLo32 = 0x69D2C;   // 0:0x074B
inline constexpr uint32_t kMmvmContext0PageTableStartAddrHi32 = 0x69D30;   // 0:0x074C
inline constexpr Field kMmvmContext0PageTableStartAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kMmvmContext1PageTableStartAddrLo32 = 0x69D34;   // 0:0x074D
inline constexpr uint32_t kMmvmContext1PageTableStartAddrHi32 = 0x69D38;   // 0:0x074E
inline constexpr Field kMmvmContext1PageTableStartAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kMmvmContext0PageTableEndAddrLo32 = 0x69DAC;   // 0:0x076B
inline constexpr uint32_t kMmvmContext0PageTableEndAddrHi32 = 0x69DB0;   // 0:0x076C
inline constexpr Field kMmvmContext0PageTableEndAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kMmvmContext1PageTableEndAddrLo32 = 0x69DB4;   // 0:0x076D
inline constexpr uint32_t kMmvmContext1PageTableEndAddrHi32 = 0x69DB8;   // 0:0x076E
inline constexpr Field kMmvmContext1PageTableEndAddrHi32_LogicalPageNumberHi4{0, 4};
inline constexpr uint32_t kMmmcVmSystemApertureDefaultAddrLsb = 0x6A160;   // 0:0x0858
inline constexpr uint32_t kMmmcVmSystemApertureDefaultAddrMsb = 0x6A164;   // 0:0x0859
inline constexpr Field kMmmcVmSystemApertureDefaultAddrMsb_PhysicalPageNumberMsb{0, 4};
inline constexpr uint32_t kMmmcVmAgpTop = 0x6A1B8;   // 0:0x086E
inline constexpr Field kMmmcVmAgpTop_AgpTop{0, 24};
inline constexpr uint32_t kMmmcVmAgpBot = 0x6A1BC;   // 0:0x086F
inline constexpr Field kMmmcVmAgpBot_AgpBot{0, 24};
inline constexpr uint32_t kMmmcVmAgpBase = 0x6A1C0;   // 0:0x0870
inline constexpr Field kMmmcVmAgpBase_AgpBase{0, 24};
inline constexpr uint32_t kMmmcVmSystemApertureLowAddr = 0x6A1C4;   // 0:0x0871
inline constexpr Field kMmmcVmSystemApertureLowAddr_LogicalAddr{0, 30};
inline constexpr uint32_t kMmmcVmSystemApertureHighAddr = 0x6A1C8;   // 0:0x0872
inline constexpr Field kMmmcVmSystemApertureHighAddr_LogicalAddr{0, 30};
inline constexpr uint32_t kMmmcVmMxL1TlbCntl = 0x6A1CC;   // 0:0x0873
inline constexpr Field kMmmcVmMxL1TlbCntl_EnableL1Tlb{0, 1};
inline constexpr Field kMmmcVmMxL1TlbCntl_SystemAccessMode{3, 2};
inline constexpr Field kMmmcVmMxL1TlbCntl_SystemApertureUnmappedAccess{5, 1};
inline constexpr Field kMmmcVmMxL1TlbCntl_EnableAdvancedDriverModel{6, 1};
inline constexpr Field kMmmcVmMxL1TlbCntl_EcoBits{7, 4};
inline constexpr Field kMmmcVmMxL1TlbCntl_Mtype{11, 3};
}  // namespace mmhub

// --- Interrupt handler and system (OSSSYS 5.0)
namespace osssys {
inline constexpr uint32_t kSegmentBases[] = {0x10A0, 0x240A000};
inline constexpr uint32_t kUsedSegments = 0x1;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kIhVmid0Lut = 0x04280;   // 0:0x0000
inline constexpr Field kIhVmid0Lut_Pasid{0, 16};
inline constexpr uint32_t kIhVmid0LutMm = 0x042C0;   // 0:0x0010
inline constexpr Field kIhVmid0LutMm_Pasid{0, 16};
inline constexpr uint32_t kIhRbCntl = 0x04480;   // 0:0x0080
inline constexpr Field kIhRbCntl_RbEnable{0, 1};
inline constexpr Field kIhRbCntl_RbSize{1, 5};
inline constexpr Field kIhRbCntl_RbGpuTsEnable{7, 1};
inline constexpr Field kIhRbCntl_WptrWritebackEnable{8, 1};
inline constexpr Field kIhRbCntl_RbFullDrainEnable{9, 1};
inline constexpr Field kIhRbCntl_FullDrainClear{10, 1};
inline constexpr Field kIhRbCntl_PageRbClear{11, 1};
inline constexpr Field kIhRbCntl_RbUsedIntThreshold{12, 4};
inline constexpr Field kIhRbCntl_WptrOverflowEnable{16, 1};
inline constexpr Field kIhRbCntl_EnableIntr{17, 1};
inline constexpr Field kIhRbCntl_McSwap{18, 2};
inline constexpr Field kIhRbCntl_McSnoop{20, 1};
inline constexpr Field kIhRbCntl_RptrRearm{21, 1};
inline constexpr Field kIhRbCntl_McRo{22, 1};
inline constexpr Field kIhRbCntl_McVmid{24, 4};
inline constexpr Field kIhRbCntl_McSpace{28, 3};
inline constexpr Field kIhRbCntl_WptrOverflowClear{31, 1};
inline constexpr uint32_t kIhRbBase = 0x04484;   // 0:0x0081
inline constexpr uint32_t kIhRbBaseHi = 0x04488;   // 0:0x0082
inline constexpr Field kIhRbBaseHi_Addr{0, 8};
inline constexpr uint32_t kIhRbRptr = 0x0448C;   // 0:0x0083
inline constexpr Field kIhRbRptr_Offset{2, 16};
inline constexpr uint32_t kIhRbWptr = 0x04490;   // 0:0x0084
inline constexpr Field kIhRbWptr_RbOverflow{0, 1};
inline constexpr Field kIhRbWptr_Offset{2, 16};
inline constexpr Field kIhRbWptr_RbLeftNone{18, 1};
inline constexpr Field kIhRbWptr_RbMayOverflow{19, 1};
inline constexpr uint32_t kIhRbWptrAddrHi = 0x04494;   // 0:0x0085
inline constexpr Field kIhRbWptrAddrHi_Addr{0, 16};
inline constexpr uint32_t kIhRbWptrAddrLo = 0x04498;   // 0:0x0086
inline constexpr Field kIhRbWptrAddrLo_Addr{2, 30};
inline constexpr uint32_t kIhDoorbellRptr = 0x0449C;   // 0:0x0087
inline constexpr Field kIhDoorbellRptr_Offset{0, 26};
inline constexpr Field kIhDoorbellRptr_Enable{28, 1};
inline constexpr uint32_t kIhRbCntlRing1 = 0x044B0;   // 0:0x008C
inline constexpr Field kIhRbCntlRing1_RbEnable{0, 1};
inline constexpr Field kIhRbCntlRing1_RbSize{1, 5};
inline constexpr Field kIhRbCntlRing1_RbGpuTsEnable{7, 1};
inline constexpr Field kIhRbCntlRing1_RbFullDrainEnable{9, 1};
inline constexpr Field kIhRbCntlRing1_FullDrainClear{10, 1};
inline constexpr Field kIhRbCntlRing1_PageRbClear{11, 1};
inline constexpr Field kIhRbCntlRing1_RbUsedIntThreshold{12, 4};
inline constexpr Field kIhRbCntlRing1_WptrOverflowEnable{16, 1};
inline constexpr Field kIhRbCntlRing1_McSwap{18, 2};
inline constexpr Field kIhRbCntlRing1_McSnoop{20, 1};
inline constexpr Field kIhRbCntlRing1_McRo{22, 1};
inline constexpr Field kIhRbCntlRing1_McVmid{24, 4};
inline constexpr Field kIhRbCntlRing1_McSpace{28, 3};
inline constexpr Field kIhRbCntlRing1_WptrOverflowClear{31, 1};
inline constexpr uint32_t kIhRbBaseRing1 = 0x044B4;   // 0:0x008D
inline constexpr uint32_t kIhRbBaseHiRing1 = 0x044B8;   // 0:0x008E
inline constexpr Field kIhRbBaseHiRing1_Addr{0, 8};
inline constexpr uint32_t kIhRbRptrRing1 = 0x044BC;   // 0:0x008F
inline constexpr Field kIhRbRptrRing1_Offset{2, 16};
inline constexpr uint32_t kIhRbWptrRing1 = 0x044C0;   // 0:0x0090
inline constexpr Field kIhRbWptrRing1_RbOverflow{0, 1};
inline constexpr Field kIhRbWptrRing1_Offset{2, 16};
inline constexpr Field kIhRbWptrRing1_RbLeftNone{18, 1};
inline constexpr Field kIhRbWptrRing1_RbMayOverflow{19, 1};
inline constexpr uint32_t kIhDoorbellRptrRing1 = 0x044CC;   // 0:0x0093
inline constexpr Field kIhDoorbellRptrRing1_Offset{0, 26};
inline constexpr Field kIhDoorbellRptrRing1_Enable{28, 1};
inline constexpr uint32_t kIhRbCntlRing2 = 0x044E0;   // 0:0x0098
inline constexpr Field kIhRbCntlRing2_RbEnable{0, 1};
inline constexpr Field kIhRbCntlRing2_RbSize{1, 5};
inline constexpr Field kIhRbCntlRing2_RbGpuTsEnable{7, 1};
inline constexpr Field kIhRbCntlRing2_RbFullDrainEnable{9, 1};
inline constexpr Field kIhRbCntlRing2_FullDrainClear{10, 1};
inline constexpr Field kIhRbCntlRing2_PageRbClear{11, 1};
inline constexpr Field kIhRbCntlRing2_RbUsedIntThreshold{12, 4};
inline constexpr Field kIhRbCntlRing2_WptrOverflowEnable{16, 1};
inline constexpr Field kIhRbCntlRing2_McSwap{18, 2};
inline constexpr Field kIhRbCntlRing2_McSnoop{20, 1};
inline constexpr Field kIhRbCntlRing2_McRo{22, 1};
inline constexpr Field kIhRbCntlRing2_McVmid{24, 4};
inline constexpr Field kIhRbCntlRing2_McSpace{28, 3};
inline constexpr Field kIhRbCntlRing2_WptrOverflowClear{31, 1};
inline constexpr uint32_t kIhRbBaseRing2 = 0x044E4;   // 0:0x0099
inline constexpr uint32_t kIhRbBaseHiRing2 = 0x044E8;   // 0:0x009A
inline constexpr Field kIhRbBaseHiRing2_Addr{0, 8};
inline constexpr uint32_t kIhRbRptrRing2 = 0x044EC;   // 0:0x009B
inline constexpr Field kIhRbRptrRing2_Offset{2, 16};
inline constexpr uint32_t kIhRbWptrRing2 = 0x044F0;   // 0:0x009C
inline constexpr Field kIhRbWptrRing2_RbOverflow{0, 1};
inline constexpr Field kIhRbWptrRing2_Offset{2, 16};
inline constexpr Field kIhRbWptrRing2_RbLeftNone{18, 1};
inline constexpr Field kIhRbWptrRing2_RbMayOverflow{19, 1};
inline constexpr uint32_t kIhDoorbellRptrRing2 = 0x044FC;   // 0:0x009F
inline constexpr Field kIhDoorbellRptrRing2_Offset{0, 26};
inline constexpr Field kIhDoorbellRptrRing2_Enable{28, 1};
inline constexpr uint32_t kIhCntl2 = 0x04584;   // 0:0x00C1
inline constexpr Field kIhCntl2_SelfIvForceWptrUpdateTimeout{0, 5};
inline constexpr Field kIhCntl2_SelfIvForceWptrUpdateEnable{8, 1};
inline constexpr uint32_t kIhClkCtrl = 0x045EC;   // 0:0x00DB
inline constexpr Field kIhClkCtrl_IhBufferMemClkSoftOverride{26, 1};
inline constexpr Field kIhClkCtrl_DbusMuxClkSoftOverride{27, 1};
inline constexpr Field kIhClkCtrl_OsssysShareClkSoftOverride{28, 1};
inline constexpr Field kIhClkCtrl_LimitSmnClkSoftOverride{29, 1};
inline constexpr Field kIhClkCtrl_DynClkSoftOverride{30, 1};
inline constexpr Field kIhClkCtrl_RegClkSoftOverride{31, 1};
inline constexpr uint32_t kIhChicken = 0x048B0;   // 0:0x018C
inline constexpr Field kIhChicken_ActiveFcnIdProtEnable{0, 1};
inline constexpr Field kIhChicken_DbguTriggerEnable{1, 1};
inline constexpr Field kIhChicken_CrossTriggerEnable{2, 1};
inline constexpr Field kIhChicken_McSpaceFbpaEnable{3, 1};
inline constexpr Field kIhChicken_McSpaceGpaEnable{4, 1};
inline constexpr Field kIhChicken_RegFirewallEnable{5, 1};
}  // namespace osssys

// --- Bus interface (NBIO 2.3)
namespace nbio {
inline constexpr uint32_t kSegmentBases[] = {0x0, 0x14, 0xD20, 0x10400, 0x241B000};
inline constexpr uint32_t kUsedSegments = 0x5;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kPcieIndex2 = 0x00038;   // 0:0x000E
inline constexpr uint32_t kPcieData2 = 0x0003C;   // 0:0x000F
inline constexpr uint32_t kRccBifStrap2 = 0x03488;   // 2:0x0002
inline constexpr Field kRccBifStrap2_StrapPcieswusIndexAperRange{0, 1};
inline constexpr Field kRccBifStrap2_StrapSucIndAccessDis{3, 1};
inline constexpr Field kRccBifStrap2_StrapSumIndAccessDis{4, 1};
inline constexpr Field kRccBifStrap2_StrapEndpLinkdownDropDma{5, 1};
inline constexpr Field kRccBifStrap2_StrapSwitchLinkdownDropDma{6, 1};
inline constexpr Field kRccBifStrap2_StrapGmiDnsSdpClkreqToggleDis{8, 1};
inline constexpr Field kRccBifStrap2_StrapAcsMsksevEpHideDis{9, 1};
inline constexpr Field kRccBifStrap2_StrapCfgPgFwInterlockExitEn{10, 2};
inline constexpr Field kRccBifStrap2_StrapLtrInAspml1Dis{14, 1};
inline constexpr Field kRccBifStrap2_StrapGfxazPowerstateInterlockEn{15, 1};
inline constexpr Field kRccBifStrap2_StrapPwrbrkDeglitchCycle{16, 8};
inline constexpr Field kRccBifStrap2_StrapPwrbrkDeglitchBypass{24, 1};
inline constexpr uint32_t kRccBifStrap3 = 0x0348C;   // 2:0x0003
inline constexpr Field kRccBifStrap3_StrapVlinkAspmIdleTimer{0, 16};
inline constexpr Field kRccBifStrap3_StrapVlinkPmL1EntryTimer{16, 16};
inline constexpr uint32_t kRccBifStrap5 = 0x03494;   // 2:0x0005
inline constexpr Field kRccBifStrap5_StrapVlinkLdnEntryTimer{0, 16};
inline constexpr Field kRccBifStrap5_StrapVlinkLdnOnSwusLdnEn{16, 1};
inline constexpr Field kRccBifStrap5_StrapVlinkLdnOnSwusSecrstEn{17, 1};
inline constexpr Field kRccBifStrap5_StrapVlinkEnterComplianceDis{18, 1};
inline constexpr Field kRccBifStrap5_StrapIgnorePsnOnVdm1Dis{19, 1};
inline constexpr Field kRccBifStrap5_StrapSmnErrStatusMaskEnUps{20, 1};
inline constexpr Field kRccBifStrap5_StrapSmnErrrspDataForce{22, 2};
inline constexpr Field kRccBifStrap5_StrapIntermediaterspDataAllfDataForce{24, 1};
inline constexpr Field kRccBifStrap5_StrapEmerPowerReductionSupported{25, 2};
inline constexpr Field kRccBifStrap5_StrapEmerPowerReductionInitReq{27, 1};
inline constexpr Field kRccBifStrap5_StrapPwrbrkStatusTimer{28, 3};
inline constexpr uint32_t kRccDev0Epf0Strap0 = 0x034C4;   // 2:0x0011
inline constexpr Field kRccDev0Epf0Strap0_StrapDeviceIdDev0F0{0, 16};
inline constexpr Field kRccDev0Epf0Strap0_StrapMajorRevIdDev0F0{16, 4};
inline constexpr Field kRccDev0Epf0Strap0_StrapMinorRevIdDev0F0{20, 4};
inline constexpr Field kRccDev0Epf0Strap0_StrapAtiRevIdDev0F0{24, 4};
inline constexpr Field kRccDev0Epf0Strap0_StrapFuncEnDev0F0{28, 1};
inline constexpr Field kRccDev0Epf0Strap0_StrapLegacyDeviceTypeEnDev0F0{29, 1};
inline constexpr Field kRccDev0Epf0Strap0_StrapD1SupportDev0F0{30, 1};
inline constexpr Field kRccDev0Epf0Strap0_StrapD2SupportDev0F0{31, 1};
inline constexpr uint32_t kRccDev0Epf0RccConfigMemsize = 0x0378C;   // 2:0x00C3
inline constexpr uint32_t kInterruptCntl = 0x03844;   // 2:0x00F1
inline constexpr Field kInterruptCntl_IhDummyRdOverride{0, 1};
inline constexpr Field kInterruptCntl_IhDummyRdEn{1, 1};
inline constexpr Field kInterruptCntl_IhReqNonsnoopEn{3, 1};
inline constexpr Field kInterruptCntl_IhIntrDlyCntr{4, 4};
inline constexpr Field kInterruptCntl_GenIhIntEn{8, 1};
inline constexpr Field kInterruptCntl_BifRbReqNonsnoopEn{15, 1};
inline constexpr Field kInterruptCntl_DummyrdBypassInMsiEn{16, 1};
inline constexpr Field kInterruptCntl_AlwaysSendIntpktAfterDummyrdDis{17, 1};
inline constexpr Field kInterruptCntl_BifRbReqRelaxOrderEn{18, 1};
inline constexpr uint32_t kInterruptCntl2 = 0x03848;   // 2:0x00F2
inline constexpr uint32_t kBifBxPfDoorbellSelfringGpaAperBaseHigh = 0x0384C;   // 2:0x00F3
inline constexpr uint32_t kBifBxPfDoorbellSelfringGpaAperBaseLow = 0x03850;   // 2:0x00F4
inline constexpr uint32_t kBifBxPfDoorbellSelfringGpaAperCntl = 0x03854;   // 2:0x00F5
inline constexpr Field kBifBxPfDoorbellSelfringGpaAperCntl_DoorbellSelfringGpaAperEn{0, 1};
inline constexpr Field kBifBxPfDoorbellSelfringGpaAperCntl_DoorbellSelfringGpaAperMode{1, 1};
inline constexpr Field kBifBxPfDoorbellSelfringGpaAperCntl_DoorbellSelfringGpaAperSize{8, 12};
inline constexpr uint32_t kBifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl = 0x0385C;   // 2:0x00F7
inline constexpr Field kBifBxDev0Epf0Vf0HdpMemCoherencyFlushCntl_HdpMemFlushAddr{0, 1};
inline constexpr uint32_t kBifDoorbellIntCntl = 0x03874;   // 2:0x00FD
inline constexpr Field kBifDoorbellIntCntl_DoorbellInterruptStatus{0, 1};
inline constexpr Field kBifDoorbellIntCntl_RasCntlrInterruptStatus{1, 1};
inline constexpr Field kBifDoorbellIntCntl_RasAthubErrEventInterruptStatus{2, 1};
inline constexpr Field kBifDoorbellIntCntl_DoorbellInterruptClear{16, 1};
inline constexpr Field kBifDoorbellIntCntl_RasCntlrInterruptClear{17, 1};
inline constexpr Field kBifDoorbellIntCntl_RasAthubErrEventInterruptClear{18, 1};
inline constexpr Field kBifDoorbellIntCntl_DoorbellInterruptDisable{24, 1};
inline constexpr Field kBifDoorbellIntCntl_RasCntlrInterruptDisable{25, 1};
inline constexpr Field kBifDoorbellIntCntl_RasAthubErrEventInterruptDisable{26, 1};
inline constexpr Field kBifDoorbellIntCntl_SetDbIntrStatusWhenRbEnable{28, 1};
inline constexpr Field kBifDoorbellIntCntl_SetIohRasIntrStatusWhenRbEnable{29, 1};
inline constexpr Field kBifDoorbellIntCntl_SetAthRasIntrStatusWhenRbEnable{30, 1};
inline constexpr uint32_t kBifFbEn = 0x0387C;   // 2:0x00FF
inline constexpr Field kBifFbEn_FbReadEn{0, 1};
inline constexpr Field kBifFbEn_FbWriteEn{1, 1};
inline constexpr uint32_t kBifBxPfGpuHdpFlushReq = 0x03898;   // 2:0x0106
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp0{0, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp1{1, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp2{2, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp3{3, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp4{4, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp5{5, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp6{6, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp7{7, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp8{8, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Cp9{9, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Sdma0{10, 1};
inline constexpr Field kBifBxPfGpuHdpFlushReq_Sdma1{11, 1};
inline constexpr uint32_t kBifBxPfGpuHdpFlushDone = 0x0389C;   // 2:0x0107
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp0{0, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp1{1, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp2{2, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp3{3, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp4{4, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp5{5, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp6{6, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp7{7, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp8{8, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Cp9{9, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Sdma0{10, 1};
inline constexpr Field kBifBxPfGpuHdpFlushDone_Sdma1{11, 1};
inline constexpr uint32_t kRemapHdpMemFlushCntl = 0x03934;   // 2:0x012D
inline constexpr Field kRemapHdpMemFlushCntl_Address{2, 17};
inline constexpr uint32_t kRemapHdpRegFlushCntl = 0x03938;   // 2:0x012E
inline constexpr Field kRemapHdpRegFlushCntl_Address{2, 17};
inline constexpr uint32_t kBifRbCntl = 0x0393C;   // 2:0x012F
inline constexpr Field kBifRbCntl_RbEnable{0, 1};
inline constexpr Field kBifRbCntl_RbSize{1, 5};
inline constexpr Field kBifRbCntl_WptrWritebackEnable{8, 1};
inline constexpr Field kBifRbCntl_WptrWritebackTimer{9, 5};
inline constexpr Field kBifRbCntl_BifRbTran{17, 1};
inline constexpr Field kBifRbCntl_RbIntrFixPriority{26, 3};
inline constexpr Field kBifRbCntl_RbIntrArbMode{29, 1};
inline constexpr Field kBifRbCntl_RbRstByFlrDisable{30, 1};
inline constexpr Field kBifRbCntl_WptrOverflowClear{31, 1};
inline constexpr uint32_t kBifSdma0DoorbellRange = 0x03BC0;   // 2:0x01D0
inline constexpr Field kBifSdma0DoorbellRange_Offset{2, 10};
inline constexpr Field kBifSdma0DoorbellRange_Size{16, 5};
inline constexpr uint32_t kBifSdma1DoorbellRange = 0x03BC4;   // 2:0x01D1
inline constexpr Field kBifSdma1DoorbellRange_Offset{2, 10};
inline constexpr Field kBifSdma1DoorbellRange_Size{16, 5};
inline constexpr uint32_t kBifIhDoorbellRange = 0x03BC8;   // 2:0x01D2
inline constexpr Field kBifIhDoorbellRange_Offset{2, 10};
inline constexpr Field kBifIhDoorbellRange_Size{16, 5};
inline constexpr uint32_t kBifMmsch0DoorbellRange = 0x03BCC;   // 2:0x01D3
inline constexpr Field kBifMmsch0DoorbellRange_Offset{2, 10};
inline constexpr Field kBifMmsch0DoorbellRange_Size{16, 5};
}  // namespace nbio

// --- Address translation hub (ATHUB 2.0)
namespace athub {
inline constexpr uint32_t kSegmentBases[] = {0xC00, 0x2408C00};
inline constexpr uint32_t kUsedSegments = 0x1;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kAtcVmid0PasidMapping = 0x03030;   // 0:0x000C
inline constexpr Field kAtcVmid0PasidMapping_Pasid{0, 16};
inline constexpr Field kAtcVmid0PasidMapping_NoInvalidation{30, 1};
inline constexpr Field kAtcVmid0PasidMapping_Valid{31, 1};
inline constexpr uint32_t kAthubMiscCntl = 0x03028;   // 0:0x000A
inline constexpr Field kAthubMiscCntl_CgOffdly{6, 6};
inline constexpr Field kAthubMiscCntl_CgEnable{18, 1};
inline constexpr Field kAthubMiscCntl_CgMemLsEnable{19, 1};
inline constexpr Field kAthubMiscCntl_PgEnable{20, 1};
inline constexpr Field kAthubMiscCntl_PgOffdly{21, 6};
inline constexpr Field kAthubMiscCntl_CgStatus{27, 1};
inline constexpr Field kAthubMiscCntl_PgStatus{28, 1};
}  // namespace athub

// --- Host data path (HDP 5.0)
namespace hdp {
inline constexpr uint32_t kSegmentBases[] = {0xF20, 0x240A400};
inline constexpr uint32_t kUsedSegments = 0x1;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kHdpReadCacheInvalidate = 0x03FC4;   // 0:0x00D1
inline constexpr Field kHdpReadCacheInvalidate_ReadCacheInvalidate{0, 1};
inline constexpr uint32_t kHdpMiscCntl = 0x03FCC;   // 0:0x00D3
inline constexpr Field kHdpMiscCntl_FlushInvalidateCache{0, 1};
inline constexpr Field kHdpMiscCntl_IdleHysteresisCntl{2, 2};
inline constexpr Field kHdpMiscCntl_OutstandingWriteCount1024{5, 1};
inline constexpr Field kHdpMiscCntl_MultipleReads{6, 1};
inline constexpr Field kHdpMiscCntl_RawAddrCamEnable{7, 1};
inline constexpr Field kHdpMiscCntl_MmhubEarlyWrackEnable{8, 1};
inline constexpr Field kHdpMiscCntl_SimultaneousReadsWrites{11, 1};
inline constexpr Field kHdpMiscCntl_FedEnable{21, 1};
inline constexpr Field kHdpMiscCntl_AtomicFedEnable{22, 1};
inline constexpr Field kHdpMiscCntl_SyshubChannelPriority{23, 1};
inline constexpr Field kHdpMiscCntl_MmhubWrburstEnable{24, 1};
inline constexpr Field kHdpMiscCntl_AllFunctionCachelineInvalid{25, 1};
inline constexpr Field kHdpMiscCntl_HdpMmhubPendingWrTagCheck{26, 1};
inline constexpr Field kHdpMiscCntl_XdpMmhubPendingWrTagCheck{27, 1};
inline constexpr Field kHdpMiscCntl_VariableCachelineSize{28, 1};
inline constexpr Field kHdpMiscCntl_AdaptiveCachelineSize{29, 1};
inline constexpr Field kHdpMiscCntl_MmhubWrburstSize{30, 1};
inline constexpr uint32_t kHdpMemPowerCtrl = 0x03FD0;   // 0:0x00D4
inline constexpr Field kHdpMemPowerCtrl_IphMemPowerCtrlEn{0, 1};
inline constexpr Field kHdpMemPowerCtrl_IphMemPowerLsEn{1, 1};
inline constexpr Field kHdpMemPowerCtrl_IphMemPowerDsEn{2, 1};
inline constexpr Field kHdpMemPowerCtrl_IphMemPowerSdEn{3, 1};
inline constexpr Field kHdpMemPowerCtrl_IphMemIdleHysteresis{4, 3};
inline constexpr Field kHdpMemPowerCtrl_IphMemPowerUpRecoverDelay{8, 6};
inline constexpr Field kHdpMemPowerCtrl_IphMemPowerDownLsEnterDelay{14, 2};
inline constexpr Field kHdpMemPowerCtrl_RcMemPowerCtrlEn{16, 1};
inline constexpr Field kHdpMemPowerCtrl_RcMemPowerLsEn{17, 1};
inline constexpr Field kHdpMemPowerCtrl_RcMemPowerDsEn{18, 1};
inline constexpr Field kHdpMemPowerCtrl_RcMemPowerSdEn{19, 1};
inline constexpr Field kHdpMemPowerCtrl_RcMemIdleHysteresis{20, 3};
inline constexpr Field kHdpMemPowerCtrl_RcMemPowerUpRecoverDelay{24, 6};
inline constexpr Field kHdpMemPowerCtrl_RcMemPowerDownLsEnterDelay{30, 2};
inline constexpr uint32_t kHdpClkCntl = 0x03FE0;   // 0:0x00D8
inline constexpr Field kHdpClkCntl_RegClkEnableCount{0, 4};
inline constexpr Field kHdpClkCntl_RegWakeDynClk{4, 1};
inline constexpr Field kHdpClkCntl_IphMemClkSoftOverride{26, 1};
inline constexpr Field kHdpClkCntl_RcMemClkSoftOverride{27, 1};
inline constexpr Field kHdpClkCntl_DbusClkSoftOverride{28, 1};
inline constexpr Field kHdpClkCntl_DynClkSoftOverride{29, 1};
inline constexpr Field kHdpClkCntl_XdpRegClkSoftOverride{30, 1};
inline constexpr Field kHdpClkCntl_HdpRegClkSoftOverride{31, 1};
}  // namespace hdp

// --- SMU I/O (SMUIO 11.0)
namespace smuio {
inline constexpr uint32_t kSegmentBases[] = {0x16800, 0x16A00, 0x440000, 0x2401000};
inline constexpr uint32_t kUsedSegments = 0x3;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kSmusvi0TelPlane0 = 0x5A010;   // 0:0x0004
inline constexpr Field kSmusvi0TelPlane0_Svi0Plane0Iddcor{0, 8};
inline constexpr Field kSmusvi0TelPlane0_Svi0Plane0Vddcor{16, 9};
inline constexpr uint32_t kCgttRomClkCtrl0 = 0x5A38C;   // 0:0x00E3
inline constexpr Field kCgttRomClkCtrl0_OnDelay{0, 4};
inline constexpr Field kCgttRomClkCtrl0_OffHysteresis{4, 8};
inline constexpr Field kCgttRomClkCtrl0_SoftOverride1{30, 1};
inline constexpr Field kCgttRomClkCtrl0_SoftOverride0{31, 1};
inline constexpr uint32_t kRomIndex = 0x5A390;   // 0:0x00E4
inline constexpr Field kRomIndex_RomIndex{0, 24};
inline constexpr uint32_t kRomData = 0x5A394;   // 0:0x00E5
inline constexpr uint32_t kGoldenTscCountUpper = 0x5AC08;   // 1:0x0102
inline constexpr Field kGoldenTscCountUpper_Goldentsccountupper{0, 24};
inline constexpr uint32_t kGoldenTscCountLower = 0x5AC0C;   // 1:0x0103
}  // namespace smuio

// --- Platform security and SMU mailboxes (MP 11.0)
namespace mp {
inline constexpr uint32_t kSegmentBases[] = {0x16000, 0xDC0000, 0xE00000, 0xE40000, 0x243FC00};
inline constexpr uint32_t kUsedSegments = 0x1;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kMp0SmnC2pmsg33 = 0x58184;   // 0:0x0061
inline constexpr uint32_t kMp0SmnC2pmsg35 = 0x5818C;   // 0:0x0063
inline constexpr uint32_t kMp0SmnC2pmsg36 = 0x58190;   // 0:0x0064
inline constexpr uint32_t kMp0SmnC2pmsg64 = 0x58200;   // 0:0x0080
inline constexpr uint32_t kMp0SmnC2pmsg67 = 0x5820C;   // 0:0x0083
inline constexpr uint32_t kMp0SmnC2pmsg69 = 0x58214;   // 0:0x0085
inline constexpr uint32_t kMp0SmnC2pmsg70 = 0x58218;   // 0:0x0086
inline constexpr uint32_t kMp0SmnC2pmsg71 = 0x5821C;   // 0:0x0087
inline constexpr uint32_t kMp0SmnC2pmsg81 = 0x58244;   // 0:0x0091
inline constexpr uint32_t kMp0SmnC2pmsg101 = 0x58294;   // 0:0x00A5
inline constexpr uint32_t kMp0SmnC2pmsg102 = 0x58298;   // 0:0x00A6
inline constexpr uint32_t kMp0SmnC2pmsg103 = 0x5829C;   // 0:0x00A7
inline constexpr uint32_t kMp1SmnC2pmsg66 = 0x58A08;   // 0:0x0282
inline constexpr uint32_t kMp1SmnC2pmsg82 = 0x58A48;   // 0:0x0292
inline constexpr uint32_t kMp1SmnC2pmsg90 = 0x58A68;   // 0:0x029A
inline constexpr uint32_t kMp1SmnIhSwInt = 0x58B08;   // 0:0x02C2
inline constexpr Field kMp1SmnIhSwInt_Id{0, 8};
inline constexpr Field kMp1SmnIhSwInt_Valid{8, 1};
inline constexpr uint32_t kMp1SmnIhSwIntCtrl = 0x58B0C;   // 0:0x02C3
inline constexpr Field kMp1SmnIhSwIntCtrl_IntMask{0, 1};
inline constexpr Field kMp1SmnIhSwIntCtrl_IntAck{8, 1};
}  // namespace mp

// --- Thermal (THM 11.0)
namespace thm {
inline constexpr uint32_t kSegmentBases[] = {0x16600, 0x2400C00};
inline constexpr uint32_t kUsedSegments = 0x1;   // bit s: a register of this table lies in segment s
inline constexpr uint32_t kThmThermalIntEna = 0x59828;   // 0:0x000A
inline constexpr Field kThmThermalIntEna_ThermInthSet{0, 1};
inline constexpr Field kThmThermalIntEna_ThermIntlSet{1, 1};
inline constexpr Field kThmThermalIntEna_ThermTriggerSet{2, 1};
inline constexpr Field kThmThermalIntEna_ThermInthClr{3, 1};
inline constexpr Field kThmThermalIntEna_ThermIntlClr{4, 1};
inline constexpr Field kThmThermalIntEna_ThermTriggerClr{5, 1};
inline constexpr uint32_t kThmThermalIntCtrl = 0x5982C;   // 0:0x000B
inline constexpr Field kThmThermalIntCtrl_DigThermInth{0, 8};
inline constexpr Field kThmThermalIntCtrl_DigThermIntl{8, 8};
inline constexpr Field kThmThermalIntCtrl_TempThreshold{16, 8};
inline constexpr Field kThmThermalIntCtrl_ThermInthMask{24, 1};
inline constexpr Field kThmThermalIntCtrl_ThermIntlMask{25, 1};
inline constexpr Field kThmThermalIntCtrl_ThermTriggerMask{26, 1};
inline constexpr Field kThmThermalIntCtrl_ThermProchotMask{27, 1};
inline constexpr Field kThmThermalIntCtrl_ThermIhHwEna{28, 1};
inline constexpr Field kThmThermalIntCtrl_MaxIhCredit{29, 3};
inline constexpr uint32_t kCgFdoCtrl0 = 0x5999C;   // 0:0x0067
inline constexpr Field kCgFdoCtrl0_FdoStaticDuty{0, 8};
inline constexpr uint32_t kCgFdoCtrl1 = 0x599A0;   // 0:0x0068
inline constexpr Field kCgFdoCtrl1_FmaxDuty100{0, 8};
inline constexpr uint32_t kCgFdoCtrl2 = 0x599A4;   // 0:0x0069
inline constexpr Field kCgFdoCtrl2_Tmin{0, 8};
inline constexpr Field kCgFdoCtrl2_FdoPwmMode{11, 3};
inline constexpr uint32_t kCgTachCtrl = 0x599A8;   // 0:0x006A
inline constexpr Field kCgTachCtrl_TargetPeriod{3, 29};
inline constexpr uint32_t kCgTachStatus = 0x599AC;   // 0:0x006B
inline constexpr uint32_t kCgThermalStatus = 0x599B0;   // 0:0x006C
inline constexpr Field kCgThermalStatus_FdoPwmDuty{9, 8};
inline constexpr uint32_t kThmBacoCntl = 0x59A04;   // 0:0x0081
}  // namespace thm

inline constexpr uint32_t kRegisterCount = 703;   // registers in Navi1x.KernelRegisters.md

}  // namespace hardware::amd_navi1x::reg
