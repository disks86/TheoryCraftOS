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

// The PM4 and SDMA packet definitions of GFX8 (docs/Hardware/AMD/VolcanicIslandsPolaris.Commands.md sections 1 and 3), written by
// generate_packets.py beside this file. Do not edit.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::amd_polaris::pm4 {

// Type-3 opcodes (header bits 15:8).
inline constexpr uint32_t kOpNop = 0x10;
inline constexpr uint32_t kOpSetBase = 0x11;
inline constexpr uint32_t kOpClearState = 0x12;
inline constexpr uint32_t kOpIndexBufferSize = 0x13;
inline constexpr uint32_t kOpDispatchDirect = 0x15;
inline constexpr uint32_t kOpDispatchIndirect = 0x16;
inline constexpr uint32_t kOpAtomicGds = 0x1D;
inline constexpr uint32_t kOpAtomicMem = 0x1E;
inline constexpr uint32_t kOpOcclusionQuery = 0x1F;
inline constexpr uint32_t kOpSetPredication = 0x20;
inline constexpr uint32_t kOpRegRmw = 0x21;
inline constexpr uint32_t kOpCondExec = 0x22;
inline constexpr uint32_t kOpPredExec = 0x23;
inline constexpr uint32_t kOpDrawIndirect = 0x24;
inline constexpr uint32_t kOpDrawIndexIndirect = 0x25;
inline constexpr uint32_t kOpIndexBase = 0x26;
inline constexpr uint32_t kOpDrawIndex2 = 0x27;
inline constexpr uint32_t kOpContextControl = 0x28;
inline constexpr uint32_t kOpIndexType = 0x2A;
inline constexpr uint32_t kOpDrawIndirectMulti = 0x2C;
inline constexpr uint32_t kOpDrawIndexAuto = 0x2D;
inline constexpr uint32_t kOpNumInstances = 0x2F;
inline constexpr uint32_t kOpDrawIndexMultiAuto = 0x30;
inline constexpr uint32_t kOpIndirectBufferConst = 0x33;
inline constexpr uint32_t kOpStrmoutBufferUpdate = 0x34;
inline constexpr uint32_t kOpDrawIndexOffset2 = 0x35;
inline constexpr uint32_t kOpDrawPreamble = 0x36;
inline constexpr uint32_t kOpWriteData = 0x37;
inline constexpr uint32_t kOpDrawIndexIndirectMulti = 0x38;
inline constexpr uint32_t kOpMemSemaphore = 0x39;
inline constexpr uint32_t kOpWaitRegMem = 0x3C;
inline constexpr uint32_t kOpIndirectBuffer = 0x3F;
inline constexpr uint32_t kOpCopyData = 0x40;
inline constexpr uint32_t kOpPfpSyncMe = 0x42;
inline constexpr uint32_t kOpSurfaceSync = 0x43;
inline constexpr uint32_t kOpCondWrite = 0x45;
inline constexpr uint32_t kOpEventWrite = 0x46;
inline constexpr uint32_t kOpEventWriteEop = 0x47;
inline constexpr uint32_t kOpEventWriteEos = 0x48;
inline constexpr uint32_t kOpReleaseMem = 0x49;
inline constexpr uint32_t kOpPreambleCntl = 0x4A;
inline constexpr uint32_t kOpDmaData = 0x50;
inline constexpr uint32_t kOpAcquireMem = 0x58;
inline constexpr uint32_t kOpRewind = 0x59;
inline constexpr uint32_t kOpLoadUconfigReg = 0x5E;
inline constexpr uint32_t kOpLoadShReg = 0x5F;
inline constexpr uint32_t kOpLoadConfigReg = 0x60;
inline constexpr uint32_t kOpLoadContextReg = 0x61;
inline constexpr uint32_t kOpSetConfigReg = 0x68;
inline constexpr uint32_t kOpSetContextReg = 0x69;
inline constexpr uint32_t kOpSetContextRegIndirect = 0x73;
inline constexpr uint32_t kOpSetShReg = 0x76;
inline constexpr uint32_t kOpSetShRegOffset = 0x77;
inline constexpr uint32_t kOpSetQueueReg = 0x78;
inline constexpr uint32_t kOpSetUconfigReg = 0x79;
inline constexpr uint32_t kOpScratchRamWrite = 0x7D;
inline constexpr uint32_t kOpScratchRamRead = 0x7E;
inline constexpr uint32_t kOpLoadConstRam = 0x80;
inline constexpr uint32_t kOpWriteConstRam = 0x81;
inline constexpr uint32_t kOpDumpConstRam = 0x83;
inline constexpr uint32_t kOpIncrementCeCounter = 0x84;
inline constexpr uint32_t kOpIncrementDeCounter = 0x85;
inline constexpr uint32_t kOpWaitOnCeCounter = 0x86;
inline constexpr uint32_t kOpWaitOnDeCounterDiff = 0x88;
inline constexpr uint32_t kOpSwitchBuffer = 0x8B;
inline constexpr uint32_t kOpFrameControl = 0x90;
inline constexpr uint32_t kOpSetResources = 0xA0;
inline constexpr uint32_t kOpMapQueues = 0xA2;
inline constexpr uint32_t kOpUnmapQueues = 0xA3;
inline constexpr uint32_t kOpQueryStatus = 0xA4;

// Body fields: a single bit as its mask (kBit...), a field as its lowest bit (kShift...), a constant as its value (k...).
inline constexpr uint32_t kShiftBaseIndex = 0;   // PACKET3_SET_BASE
inline constexpr uint32_t kCePartitionBase = 0x00000003u;   // PACKET3_SET_BASE
inline constexpr uint32_t kShiftWriteDataDstSel = 8;   // PACKET3_WRITE_DATA
inline constexpr uint32_t kBitWrOneAddr = 1u << 16;   // PACKET3_WRITE_DATA
inline constexpr uint32_t kBitWrConfirm = 1u << 20;   // PACKET3_WRITE_DATA
inline constexpr uint32_t kShiftWriteDataCachePolicy = 25;   // PACKET3_WRITE_DATA
inline constexpr uint32_t kShiftWriteDataEngineSel = 30;   // PACKET3_WRITE_DATA
inline constexpr uint32_t kSemUseMailbox = 0x00010000u;   // PACKET3_MEM_SEMAPHORE
inline constexpr uint32_t kSemSelSignalType = 0x00100000u;   // PACKET3_MEM_SEMAPHORE
inline constexpr uint32_t kSemSelSignal = 0xC0000000u;   // PACKET3_MEM_SEMAPHORE
inline constexpr uint32_t kSemSelWait = 0xE0000000u;   // PACKET3_MEM_SEMAPHORE
inline constexpr uint32_t kShiftWaitRegMemFunction = 0;   // PACKET3_WAIT_REG_MEM
inline constexpr uint32_t kShiftWaitRegMemMemSpace = 4;   // PACKET3_WAIT_REG_MEM
inline constexpr uint32_t kShiftWaitRegMemOperation = 6;   // PACKET3_WAIT_REG_MEM
inline constexpr uint32_t kShiftWaitRegMemEngine = 8;   // PACKET3_WAIT_REG_MEM
inline constexpr uint32_t kBitIndirectBufferTcl2Volatile = 1u << 22;   // PACKET3_INDIRECT_BUFFER
inline constexpr uint32_t kBitIndirectBufferValid = 1u << 23;   // PACKET3_INDIRECT_BUFFER
inline constexpr uint32_t kShiftIndirectBufferCachePolicy = 28;   // PACKET3_INDIRECT_BUFFER
inline constexpr uint32_t kShiftIndirectBufferPreEnb = 21;   // PACKET3_INDIRECT_BUFFER
inline constexpr uint32_t kBitDestBase0Ena = 1u << 0;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitDestBase1Ena = 1u << 1;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb0DestBaseEna = 1u << 6;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb1DestBaseEna = 1u << 7;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb2DestBaseEna = 1u << 8;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb3DestBaseEna = 1u << 9;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb4DestBaseEna = 1u << 10;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb5DestBaseEna = 1u << 11;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb6DestBaseEna = 1u << 12;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCb7DestBaseEna = 1u << 13;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitDbDestBaseEna = 1u << 14;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitTcl1VolActionEna = 1u << 15;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitTcVolActionEna = 1u << 16;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitTcWbActionEna = 1u << 18;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitDestBase2Ena = 1u << 19;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitDestBase3Ena = 1u << 21;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitTcl1ActionEna = 1u << 22;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitTcActionEna = 1u << 23;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitCbActionEna = 1u << 25;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitDbActionEna = 1u << 26;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitShKcacheActionEna = 1u << 27;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitShKcacheVolActionEna = 1u << 28;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kBitShIcacheActionEna = 1u << 29;   // PACKET3_SURFACE_SYNC
inline constexpr uint32_t kShiftEventType = 0;   // PACKET3_EVENT_WRITE
inline constexpr uint32_t kShiftEventIndex = 8;   // PACKET3_EVENT_WRITE
inline constexpr uint32_t kBitEopTcl1VolActionEn = 1u << 12;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kBitEopTcVolActionEn = 1u << 13;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kBitEopTcWbActionEn = 1u << 15;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kBitEopTcl1ActionEn = 1u << 16;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kBitEopTcActionEn = 1u << 17;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kBitEopTcl2Volatile = 1u << 24;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kShiftEopCachePolicy = 25;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kBitEopExec = 1u << 28;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kShiftDataSel = 29;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kShiftIntSel = 24;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kShiftDstSel = 16;   // PACKET3_EVENT_WRITE_EOP
inline constexpr uint32_t kPreambleBeginClearState = 0x20000000u;   // PACKET3_PREAMBLE_CNTL
inline constexpr uint32_t kPreambleEndClearState = 0x30000000u;   // PACKET3_PREAMBLE_CNTL
inline constexpr uint32_t kShiftDmaDataEngine = 0;   // PACKET3_DMA_DATA
inline constexpr uint32_t kShiftDmaDataSrcCachePolicy = 13;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataSrcVolatile = 1u << 15;   // PACKET3_DMA_DATA
inline constexpr uint32_t kShiftDmaDataDstSel = 20;   // PACKET3_DMA_DATA
inline constexpr uint32_t kShiftDmaDataDstCachePolicy = 25;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataDstVolatile = 1u << 27;   // PACKET3_DMA_DATA
inline constexpr uint32_t kShiftDmaDataSrcSel = 29;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataCpSync = 1u << 31;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataDisWc = 1u << 21;   // PACKET3_DMA_DATA
inline constexpr uint32_t kShiftDmaDataCmdSrcSwap = 22;   // PACKET3_DMA_DATA
inline constexpr uint32_t kShiftDmaDataCmdDstSwap = 24;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataCmdSas = 1u << 26;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataCmdDas = 1u << 27;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataCmdSaic = 1u << 28;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataCmdDaic = 1u << 29;   // PACKET3_DMA_DATA
inline constexpr uint32_t kBitDmaDataCmdRawWait = 1u << 30;   // PACKET3_DMA_DATA
inline constexpr uint32_t kSetConfigRegStart = 0x00002000u;   // PACKET3_SET_CONFIG_REG
inline constexpr uint32_t kSetConfigRegEnd = 0x00002C00u;   // PACKET3_SET_CONFIG_REG
inline constexpr uint32_t kSetContextRegStart = 0x0000A000u;   // PACKET3_SET_CONTEXT_REG
inline constexpr uint32_t kSetContextRegEnd = 0x0000A400u;   // PACKET3_SET_CONTEXT_REG
inline constexpr uint32_t kSetShRegStart = 0x00002C00u;   // PACKET3_SET_SH_REG
inline constexpr uint32_t kSetShRegEnd = 0x00003000u;   // PACKET3_SET_SH_REG
inline constexpr uint32_t kSetUconfigRegStart = 0x0000C000u;   // PACKET3_SET_UCONFIG_REG
inline constexpr uint32_t kSetUconfigRegEnd = 0x0000C400u;   // PACKET3_SET_UCONFIG_REG
inline constexpr uint32_t kShiftFrameCmd = 28;   // PACKET3_FRAME_CONTROL
inline constexpr uint32_t kShiftSetResourcesVmidMask = 0;   // PACKET3_SET_RESOURCES
inline constexpr uint32_t kShiftSetResourcesUnmapLatenty = 16;   // PACKET3_SET_RESOURCES
inline constexpr uint32_t kShiftSetResourcesQueueType = 29;   // PACKET3_SET_RESOURCES
inline constexpr uint32_t kShiftMapQueuesQueueSel = 4;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesVmid = 8;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesQueueType = 21;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesAllocFormat = 24;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesEngineSel = 26;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesNumQueues = 29;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesCheckDisable = 1;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesDoorbellOffset = 2;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesQueue = 26;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesPipe = 29;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftMapQueuesMe = 31;   // PACKET3_MAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesAction = 0;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesQueueSel = 4;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesEngineSel = 26;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesNumQueues = 29;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesPasid = 0;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesDoorbellOffset0 = 2;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesDoorbellOffset1 = 2;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesRbWptr = 0;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesDoorbellOffset2 = 2;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftUnmapQueuesDoorbellOffset3 = 2;   // PACKET3_UNMAP_QUEUES
inline constexpr uint32_t kShiftQueryStatusContextId = 0;   // PACKET3_QUERY_STATUS
inline constexpr uint32_t kShiftQueryStatusInterruptSel = 28;   // PACKET3_QUERY_STATUS
inline constexpr uint32_t kShiftQueryStatusCommand = 30;   // PACKET3_QUERY_STATUS
inline constexpr uint32_t kShiftQueryStatusPasid = 0;   // PACKET3_QUERY_STATUS
inline constexpr uint32_t kShiftQueryStatusDoorbellOffset = 2;   // PACKET3_QUERY_STATUS
inline constexpr uint32_t kShiftQueryStatusEngSel = 25;   // PACKET3_QUERY_STATUS

}  // namespace hardware::amd_polaris::pm4

namespace hardware::amd_polaris::sdma {

using Field = driver::RegisterField;

// Opcodes (header bits 7:0) and sub-opcodes (bits 15:8).
inline constexpr uint32_t kOpNop = 0;
inline constexpr uint32_t kOpCopy = 1;
inline constexpr uint32_t kOpWrite = 2;
inline constexpr uint32_t kOpIndirect = 4;
inline constexpr uint32_t kOpFence = 5;
inline constexpr uint32_t kOpTrap = 6;
inline constexpr uint32_t kOpSem = 7;
inline constexpr uint32_t kOpPollRegmem = 8;
inline constexpr uint32_t kOpCondExe = 9;
inline constexpr uint32_t kOpAtomic = 10;
inline constexpr uint32_t kOpConstFill = 11;
inline constexpr uint32_t kOpGenPtepde = 12;
inline constexpr uint32_t kOpTimestamp = 13;
inline constexpr uint32_t kOpSrbmWrite = 14;
inline constexpr uint32_t kOpPreExe = 15;
inline constexpr uint32_t kSubopTimestampSet = 0;
inline constexpr uint32_t kSubopTimestampGet = 1;
inline constexpr uint32_t kSubopTimestampGetGlobal = 2;
inline constexpr uint32_t kSubopCopyLinear = 0;
inline constexpr uint32_t kSubopCopyLinearSubWind = 4;
inline constexpr uint32_t kSubopCopyTiled = 1;
inline constexpr uint32_t kSubopCopyTiledSubWind = 5;
inline constexpr uint32_t kSubopCopyT2tSubWind = 6;
inline constexpr uint32_t kSubopCopySoa = 3;
inline constexpr uint32_t kSubopWriteLinear = 0;
inline constexpr uint32_t kSubopWriteTiled = 1;

// Packet layouts: k<Packet>Dwords is the packet length (the highest DW + 1); k<Packet>_<Field> is the field within its dword, and
// k<Packet>_<Field>Dw that dword's index.
inline constexpr uint32_t kCopyLinearDwords = 7;
inline constexpr Field kCopyLinear_Op{0, 8};
inline constexpr uint32_t kCopyLinear_OpDw = 0;
inline constexpr Field kCopyLinear_SubOp{8, 8};
inline constexpr uint32_t kCopyLinear_SubOpDw = 0;
inline constexpr Field kCopyLinear_Broadcast{27, 1};
inline constexpr uint32_t kCopyLinear_BroadcastDw = 0;
inline constexpr Field kCopyLinear_Count{0, 22};
inline constexpr uint32_t kCopyLinear_CountDw = 1;
inline constexpr Field kCopyLinear_DstSw{16, 2};
inline constexpr uint32_t kCopyLinear_DstSwDw = 2;
inline constexpr Field kCopyLinear_DstHa{22, 1};
inline constexpr uint32_t kCopyLinear_DstHaDw = 2;
inline constexpr Field kCopyLinear_SrcSw{24, 2};
inline constexpr uint32_t kCopyLinear_SrcSwDw = 2;
inline constexpr Field kCopyLinear_SrcHa{30, 1};
inline constexpr uint32_t kCopyLinear_SrcHaDw = 2;
inline constexpr Field kCopyLinear_SrcAddr310{0, 32};
inline constexpr uint32_t kCopyLinear_SrcAddr310Dw = 3;
inline constexpr Field kCopyLinear_SrcAddr6332{0, 32};
inline constexpr uint32_t kCopyLinear_SrcAddr6332Dw = 4;
inline constexpr Field kCopyLinear_DstAddr310{0, 32};
inline constexpr uint32_t kCopyLinear_DstAddr310Dw = 5;
inline constexpr Field kCopyLinear_DstAddr6332{0, 32};
inline constexpr uint32_t kCopyLinear_DstAddr6332Dw = 6;
inline constexpr uint32_t kCopyBroadcastLinearDwords = 9;
inline constexpr Field kCopyBroadcastLinear_Op{0, 8};
inline constexpr uint32_t kCopyBroadcastLinear_OpDw = 0;
inline constexpr Field kCopyBroadcastLinear_SubOp{8, 8};
inline constexpr uint32_t kCopyBroadcastLinear_SubOpDw = 0;
inline constexpr Field kCopyBroadcastLinear_Broadcast{27, 1};
inline constexpr uint32_t kCopyBroadcastLinear_BroadcastDw = 0;
inline constexpr Field kCopyBroadcastLinear_Count{0, 22};
inline constexpr uint32_t kCopyBroadcastLinear_CountDw = 1;
inline constexpr Field kCopyBroadcastLinear_Dst2Sw{8, 2};
inline constexpr uint32_t kCopyBroadcastLinear_Dst2SwDw = 2;
inline constexpr Field kCopyBroadcastLinear_Dst2Ha{14, 1};
inline constexpr uint32_t kCopyBroadcastLinear_Dst2HaDw = 2;
inline constexpr Field kCopyBroadcastLinear_Dst1Sw{16, 2};
inline constexpr uint32_t kCopyBroadcastLinear_Dst1SwDw = 2;
inline constexpr Field kCopyBroadcastLinear_Dst1Ha{22, 1};
inline constexpr uint32_t kCopyBroadcastLinear_Dst1HaDw = 2;
inline constexpr Field kCopyBroadcastLinear_SrcSw{24, 2};
inline constexpr uint32_t kCopyBroadcastLinear_SrcSwDw = 2;
inline constexpr Field kCopyBroadcastLinear_SrcHa{30, 1};
inline constexpr uint32_t kCopyBroadcastLinear_SrcHaDw = 2;
inline constexpr Field kCopyBroadcastLinear_SrcAddr310{0, 32};
inline constexpr uint32_t kCopyBroadcastLinear_SrcAddr310Dw = 3;
inline constexpr Field kCopyBroadcastLinear_SrcAddr6332{0, 32};
inline constexpr uint32_t kCopyBroadcastLinear_SrcAddr6332Dw = 4;
inline constexpr Field kCopyBroadcastLinear_Dst1Addr310{0, 32};
inline constexpr uint32_t kCopyBroadcastLinear_Dst1Addr310Dw = 5;
inline constexpr Field kCopyBroadcastLinear_Dst1Addr6332{0, 32};
inline constexpr uint32_t kCopyBroadcastLinear_Dst1Addr6332Dw = 6;
inline constexpr Field kCopyBroadcastLinear_Dst2Addr310{0, 32};
inline constexpr uint32_t kCopyBroadcastLinear_Dst2Addr310Dw = 7;
inline constexpr Field kCopyBroadcastLinear_Dst2Addr6332{0, 32};
inline constexpr uint32_t kCopyBroadcastLinear_Dst2Addr6332Dw = 8;
inline constexpr uint32_t kCopyLinearSubwinDwords = 13;
inline constexpr Field kCopyLinearSubwin_Op{0, 8};
inline constexpr uint32_t kCopyLinearSubwin_OpDw = 0;
inline constexpr Field kCopyLinearSubwin_SubOp{8, 8};
inline constexpr uint32_t kCopyLinearSubwin_SubOpDw = 0;
inline constexpr Field kCopyLinearSubwin_Elementsize{29, 3};
inline constexpr uint32_t kCopyLinearSubwin_ElementsizeDw = 0;
inline constexpr Field kCopyLinearSubwin_SrcAddr310{0, 32};
inline constexpr uint32_t kCopyLinearSubwin_SrcAddr310Dw = 1;
inline constexpr Field kCopyLinearSubwin_SrcAddr6332{0, 32};
inline constexpr uint32_t kCopyLinearSubwin_SrcAddr6332Dw = 2;
inline constexpr Field kCopyLinearSubwin_SrcX{0, 14};
inline constexpr uint32_t kCopyLinearSubwin_SrcXDw = 3;
inline constexpr Field kCopyLinearSubwin_SrcY{16, 14};
inline constexpr uint32_t kCopyLinearSubwin_SrcYDw = 3;
inline constexpr Field kCopyLinearSubwin_SrcZ{0, 11};
inline constexpr uint32_t kCopyLinearSubwin_SrcZDw = 4;
inline constexpr Field kCopyLinearSubwin_SrcPitch{16, 14};
inline constexpr uint32_t kCopyLinearSubwin_SrcPitchDw = 4;
inline constexpr Field kCopyLinearSubwin_SrcSlicePitch{0, 28};
inline constexpr uint32_t kCopyLinearSubwin_SrcSlicePitchDw = 5;
inline constexpr Field kCopyLinearSubwin_DstAddr310{0, 32};
inline constexpr uint32_t kCopyLinearSubwin_DstAddr310Dw = 6;
inline constexpr Field kCopyLinearSubwin_DstAddr6332{0, 32};
inline constexpr uint32_t kCopyLinearSubwin_DstAddr6332Dw = 7;
inline constexpr Field kCopyLinearSubwin_DstX{0, 14};
inline constexpr uint32_t kCopyLinearSubwin_DstXDw = 8;
inline constexpr Field kCopyLinearSubwin_DstY{16, 14};
inline constexpr uint32_t kCopyLinearSubwin_DstYDw = 8;
inline constexpr Field kCopyLinearSubwin_DstZ{0, 11};
inline constexpr uint32_t kCopyLinearSubwin_DstZDw = 9;
inline constexpr Field kCopyLinearSubwin_DstPitch{16, 14};
inline constexpr uint32_t kCopyLinearSubwin_DstPitchDw = 9;
inline constexpr Field kCopyLinearSubwin_DstSlicePitch{0, 28};
inline constexpr uint32_t kCopyLinearSubwin_DstSlicePitchDw = 10;
inline constexpr Field kCopyLinearSubwin_RectX{0, 14};
inline constexpr uint32_t kCopyLinearSubwin_RectXDw = 11;
inline constexpr Field kCopyLinearSubwin_RectY{16, 14};
inline constexpr uint32_t kCopyLinearSubwin_RectYDw = 11;
inline constexpr Field kCopyLinearSubwin_RectZ{0, 11};
inline constexpr uint32_t kCopyLinearSubwin_RectZDw = 12;
inline constexpr Field kCopyLinearSubwin_DstSw{16, 2};
inline constexpr uint32_t kCopyLinearSubwin_DstSwDw = 12;
inline constexpr Field kCopyLinearSubwin_DstHa{22, 1};
inline constexpr uint32_t kCopyLinearSubwin_DstHaDw = 12;
inline constexpr Field kCopyLinearSubwin_SrcSw{24, 2};
inline constexpr uint32_t kCopyLinearSubwin_SrcSwDw = 12;
inline constexpr Field kCopyLinearSubwin_SrcHa{30, 1};
inline constexpr uint32_t kCopyLinearSubwin_SrcHaDw = 12;
inline constexpr uint32_t kCopyTiledDwords = 12;
inline constexpr Field kCopyTiled_Op{0, 8};
inline constexpr uint32_t kCopyTiled_OpDw = 0;
inline constexpr Field kCopyTiled_SubOp{8, 8};
inline constexpr uint32_t kCopyTiled_SubOpDw = 0;
inline constexpr Field kCopyTiled_Detile{31, 1};
inline constexpr uint32_t kCopyTiled_DetileDw = 0;
inline constexpr Field kCopyTiled_TiledAddr310{0, 32};
inline constexpr uint32_t kCopyTiled_TiledAddr310Dw = 1;
inline constexpr Field kCopyTiled_TiledAddr6332{0, 32};
inline constexpr uint32_t kCopyTiled_TiledAddr6332Dw = 2;
inline constexpr Field kCopyTiled_PitchInTile{0, 11};
inline constexpr uint32_t kCopyTiled_PitchInTileDw = 3;
inline constexpr Field kCopyTiled_Height{16, 14};
inline constexpr uint32_t kCopyTiled_HeightDw = 3;
inline constexpr Field kCopyTiled_SlicePitch{0, 22};
inline constexpr uint32_t kCopyTiled_SlicePitchDw = 4;
inline constexpr Field kCopyTiled_ElementSize{0, 3};
inline constexpr uint32_t kCopyTiled_ElementSizeDw = 5;
inline constexpr Field kCopyTiled_ArrayMode{3, 4};
inline constexpr uint32_t kCopyTiled_ArrayModeDw = 5;
inline constexpr Field kCopyTiled_MitMode{8, 3};
inline constexpr uint32_t kCopyTiled_MitModeDw = 5;
inline constexpr Field kCopyTiled_TilesplitSize{11, 3};
inline constexpr uint32_t kCopyTiled_TilesplitSizeDw = 5;
inline constexpr Field kCopyTiled_BankW{15, 2};
inline constexpr uint32_t kCopyTiled_BankWDw = 5;
inline constexpr Field kCopyTiled_BankH{18, 2};
inline constexpr uint32_t kCopyTiled_BankHDw = 5;
inline constexpr Field kCopyTiled_NumBank{21, 2};
inline constexpr uint32_t kCopyTiled_NumBankDw = 5;
inline constexpr Field kCopyTiled_MatAspt{24, 2};
inline constexpr uint32_t kCopyTiled_MatAsptDw = 5;
inline constexpr Field kCopyTiled_PipeConfig{26, 5};
inline constexpr uint32_t kCopyTiled_PipeConfigDw = 5;
inline constexpr Field kCopyTiled_X{0, 14};
inline constexpr uint32_t kCopyTiled_XDw = 6;
inline constexpr Field kCopyTiled_Y{16, 14};
inline constexpr uint32_t kCopyTiled_YDw = 6;
inline constexpr Field kCopyTiled_Z{0, 12};
inline constexpr uint32_t kCopyTiled_ZDw = 7;
inline constexpr Field kCopyTiled_LinearSw{16, 2};
inline constexpr uint32_t kCopyTiled_LinearSwDw = 7;
inline constexpr Field kCopyTiled_TileSw{24, 2};
inline constexpr uint32_t kCopyTiled_TileSwDw = 7;
inline constexpr Field kCopyTiled_LinearAddr310{0, 32};
inline constexpr uint32_t kCopyTiled_LinearAddr310Dw = 8;
inline constexpr Field kCopyTiled_LinearAddr6332{0, 32};
inline constexpr uint32_t kCopyTiled_LinearAddr6332Dw = 9;
inline constexpr Field kCopyTiled_LinearPitch{0, 19};
inline constexpr uint32_t kCopyTiled_LinearPitchDw = 10;
inline constexpr Field kCopyTiled_Count{0, 20};
inline constexpr uint32_t kCopyTiled_CountDw = 11;
inline constexpr uint32_t kCopyL2tBroadcastDwords = 15;
inline constexpr Field kCopyL2tBroadcast_Op{0, 8};
inline constexpr uint32_t kCopyL2tBroadcast_OpDw = 0;
inline constexpr Field kCopyL2tBroadcast_SubOp{8, 8};
inline constexpr uint32_t kCopyL2tBroadcast_SubOpDw = 0;
inline constexpr Field kCopyL2tBroadcast_Videocopy{26, 1};
inline constexpr uint32_t kCopyL2tBroadcast_VideocopyDw = 0;
inline constexpr Field kCopyL2tBroadcast_Broadcast{27, 1};
inline constexpr uint32_t kCopyL2tBroadcast_BroadcastDw = 0;
inline constexpr Field kCopyL2tBroadcast_TiledAddr0310{0, 32};
inline constexpr uint32_t kCopyL2tBroadcast_TiledAddr0310Dw = 1;
inline constexpr Field kCopyL2tBroadcast_TiledAddr06332{0, 32};
inline constexpr uint32_t kCopyL2tBroadcast_TiledAddr06332Dw = 2;
inline constexpr Field kCopyL2tBroadcast_TiledAddr1310{0, 32};
inline constexpr uint32_t kCopyL2tBroadcast_TiledAddr1310Dw = 3;
inline constexpr Field kCopyL2tBroadcast_TiledAddr16332{0, 32};
inline constexpr uint32_t kCopyL2tBroadcast_TiledAddr16332Dw = 4;
inline constexpr Field kCopyL2tBroadcast_PitchInTile{0, 11};
inline constexpr uint32_t kCopyL2tBroadcast_PitchInTileDw = 5;
inline constexpr Field kCopyL2tBroadcast_Height{16, 14};
inline constexpr uint32_t kCopyL2tBroadcast_HeightDw = 5;
inline constexpr Field kCopyL2tBroadcast_SlicePitch{0, 22};
inline constexpr uint32_t kCopyL2tBroadcast_SlicePitchDw = 6;
inline constexpr Field kCopyL2tBroadcast_ElementSize{0, 3};
inline constexpr uint32_t kCopyL2tBroadcast_ElementSizeDw = 7;
inline constexpr Field kCopyL2tBroadcast_ArrayMode{3, 4};
inline constexpr uint32_t kCopyL2tBroadcast_ArrayModeDw = 7;
inline constexpr Field kCopyL2tBroadcast_MitMode{8, 3};
inline constexpr uint32_t kCopyL2tBroadcast_MitModeDw = 7;
inline constexpr Field kCopyL2tBroadcast_TilesplitSize{11, 3};
inline constexpr uint32_t kCopyL2tBroadcast_TilesplitSizeDw = 7;
inline constexpr Field kCopyL2tBroadcast_BankW{15, 2};
inline constexpr uint32_t kCopyL2tBroadcast_BankWDw = 7;
inline constexpr Field kCopyL2tBroadcast_BankH{18, 2};
inline constexpr uint32_t kCopyL2tBroadcast_BankHDw = 7;
inline constexpr Field kCopyL2tBroadcast_NumBank{21, 2};
inline constexpr uint32_t kCopyL2tBroadcast_NumBankDw = 7;
inline constexpr Field kCopyL2tBroadcast_MatAspt{24, 2};
inline constexpr uint32_t kCopyL2tBroadcast_MatAsptDw = 7;
inline constexpr Field kCopyL2tBroadcast_PipeConfig{26, 5};
inline constexpr uint32_t kCopyL2tBroadcast_PipeConfigDw = 7;
inline constexpr Field kCopyL2tBroadcast_X{0, 14};
inline constexpr uint32_t kCopyL2tBroadcast_XDw = 8;
inline constexpr Field kCopyL2tBroadcast_Y{16, 14};
inline constexpr uint32_t kCopyL2tBroadcast_YDw = 8;
inline constexpr Field kCopyL2tBroadcast_Z{0, 12};
inline constexpr uint32_t kCopyL2tBroadcast_ZDw = 9;
inline constexpr Field kCopyL2tBroadcast_Dst2Sw{8, 2};
inline constexpr uint32_t kCopyL2tBroadcast_Dst2SwDw = 10;
inline constexpr Field kCopyL2tBroadcast_Dst2Ha{14, 1};
inline constexpr uint32_t kCopyL2tBroadcast_Dst2HaDw = 10;
inline constexpr Field kCopyL2tBroadcast_LinearSw{16, 2};
inline constexpr uint32_t kCopyL2tBroadcast_LinearSwDw = 10;
inline constexpr Field kCopyL2tBroadcast_TileSw{24, 2};
inline constexpr uint32_t kCopyL2tBroadcast_TileSwDw = 10;
inline constexpr Field kCopyL2tBroadcast_LinearAddr310{0, 32};
inline constexpr uint32_t kCopyL2tBroadcast_LinearAddr310Dw = 11;
inline constexpr Field kCopyL2tBroadcast_LinearAddr6332{0, 32};
inline constexpr uint32_t kCopyL2tBroadcast_LinearAddr6332Dw = 12;
inline constexpr Field kCopyL2tBroadcast_LinearPitch{0, 19};
inline constexpr uint32_t kCopyL2tBroadcast_LinearPitchDw = 13;
inline constexpr Field kCopyL2tBroadcast_Count{0, 20};
inline constexpr uint32_t kCopyL2tBroadcast_CountDw = 14;
inline constexpr uint32_t kCopyT2tDwords = 15;
inline constexpr Field kCopyT2t_Op{0, 8};
inline constexpr uint32_t kCopyT2t_OpDw = 0;
inline constexpr Field kCopyT2t_SubOp{8, 8};
inline constexpr uint32_t kCopyT2t_SubOpDw = 0;
inline constexpr Field kCopyT2t_SrcAddr310{0, 32};
inline constexpr uint32_t kCopyT2t_SrcAddr310Dw = 1;
inline constexpr Field kCopyT2t_SrcAddr6332{0, 32};
inline constexpr uint32_t kCopyT2t_SrcAddr6332Dw = 2;
inline constexpr Field kCopyT2t_SrcX{0, 14};
inline constexpr uint32_t kCopyT2t_SrcXDw = 3;
inline constexpr Field kCopyT2t_SrcY{16, 14};
inline constexpr uint32_t kCopyT2t_SrcYDw = 3;
inline constexpr Field kCopyT2t_SrcZ{0, 11};
inline constexpr uint32_t kCopyT2t_SrcZDw = 4;
inline constexpr Field kCopyT2t_SrcPitchInTile{16, 12};
inline constexpr uint32_t kCopyT2t_SrcPitchInTileDw = 4;
inline constexpr Field kCopyT2t_SrcSlicePitch{0, 22};
inline constexpr uint32_t kCopyT2t_SrcSlicePitchDw = 5;
inline constexpr Field kCopyT2t_SrcElementSize{0, 3};
inline constexpr uint32_t kCopyT2t_SrcElementSizeDw = 6;
inline constexpr Field kCopyT2t_SrcArrayMode{3, 4};
inline constexpr uint32_t kCopyT2t_SrcArrayModeDw = 6;
inline constexpr Field kCopyT2t_SrcMitMode{8, 3};
inline constexpr uint32_t kCopyT2t_SrcMitModeDw = 6;
inline constexpr Field kCopyT2t_SrcTilesplitSize{11, 3};
inline constexpr uint32_t kCopyT2t_SrcTilesplitSizeDw = 6;
inline constexpr Field kCopyT2t_SrcBankW{15, 2};
inline constexpr uint32_t kCopyT2t_SrcBankWDw = 6;
inline constexpr Field kCopyT2t_SrcBankH{18, 2};
inline constexpr uint32_t kCopyT2t_SrcBankHDw = 6;
inline constexpr Field kCopyT2t_SrcNumBank{21, 2};
inline constexpr uint32_t kCopyT2t_SrcNumBankDw = 6;
inline constexpr Field kCopyT2t_SrcMatAspt{24, 2};
inline constexpr uint32_t kCopyT2t_SrcMatAsptDw = 6;
inline constexpr Field kCopyT2t_SrcPipeConfig{26, 5};
inline constexpr uint32_t kCopyT2t_SrcPipeConfigDw = 6;
inline constexpr Field kCopyT2t_DstAddr310{0, 32};
inline constexpr uint32_t kCopyT2t_DstAddr310Dw = 7;
inline constexpr Field kCopyT2t_DstAddr6332{0, 32};
inline constexpr uint32_t kCopyT2t_DstAddr6332Dw = 8;
inline constexpr Field kCopyT2t_DstX{0, 14};
inline constexpr uint32_t kCopyT2t_DstXDw = 9;
inline constexpr Field kCopyT2t_DstY{16, 14};
inline constexpr uint32_t kCopyT2t_DstYDw = 9;
inline constexpr Field kCopyT2t_DstZ{0, 11};
inline constexpr uint32_t kCopyT2t_DstZDw = 10;
inline constexpr Field kCopyT2t_DstPitchInTile{16, 12};
inline constexpr uint32_t kCopyT2t_DstPitchInTileDw = 10;
inline constexpr Field kCopyT2t_DstSlicePitch{0, 22};
inline constexpr uint32_t kCopyT2t_DstSlicePitchDw = 11;
inline constexpr Field kCopyT2t_DstArrayMode{3, 4};
inline constexpr uint32_t kCopyT2t_DstArrayModeDw = 12;
inline constexpr Field kCopyT2t_DstMitMode{8, 3};
inline constexpr uint32_t kCopyT2t_DstMitModeDw = 12;
inline constexpr Field kCopyT2t_DstTilesplitSize{11, 3};
inline constexpr uint32_t kCopyT2t_DstTilesplitSizeDw = 12;
inline constexpr Field kCopyT2t_DstBankW{15, 2};
inline constexpr uint32_t kCopyT2t_DstBankWDw = 12;
inline constexpr Field kCopyT2t_DstBankH{18, 2};
inline constexpr uint32_t kCopyT2t_DstBankHDw = 12;
inline constexpr Field kCopyT2t_DstNumBank{21, 2};
inline constexpr uint32_t kCopyT2t_DstNumBankDw = 12;
inline constexpr Field kCopyT2t_DstMatAspt{24, 2};
inline constexpr uint32_t kCopyT2t_DstMatAsptDw = 12;
inline constexpr Field kCopyT2t_DstPipeConfig{26, 5};
inline constexpr uint32_t kCopyT2t_DstPipeConfigDw = 12;
inline constexpr Field kCopyT2t_RectX{0, 14};
inline constexpr uint32_t kCopyT2t_RectXDw = 13;
inline constexpr Field kCopyT2t_RectY{16, 14};
inline constexpr uint32_t kCopyT2t_RectYDw = 13;
inline constexpr Field kCopyT2t_RectZ{0, 11};
inline constexpr uint32_t kCopyT2t_RectZDw = 14;
inline constexpr Field kCopyT2t_DstSw{16, 2};
inline constexpr uint32_t kCopyT2t_DstSwDw = 14;
inline constexpr Field kCopyT2t_SrcSw{24, 2};
inline constexpr uint32_t kCopyT2t_SrcSwDw = 14;
inline constexpr uint32_t kCopyTiledSubwinDwords = 14;
inline constexpr Field kCopyTiledSubwin_Op{0, 8};
inline constexpr uint32_t kCopyTiledSubwin_OpDw = 0;
inline constexpr Field kCopyTiledSubwin_SubOp{8, 8};
inline constexpr uint32_t kCopyTiledSubwin_SubOpDw = 0;
inline constexpr Field kCopyTiledSubwin_Detile{31, 1};
inline constexpr uint32_t kCopyTiledSubwin_DetileDw = 0;
inline constexpr Field kCopyTiledSubwin_TiledAddr310{0, 32};
inline constexpr uint32_t kCopyTiledSubwin_TiledAddr310Dw = 1;
inline constexpr Field kCopyTiledSubwin_TiledAddr6332{0, 32};
inline constexpr uint32_t kCopyTiledSubwin_TiledAddr6332Dw = 2;
inline constexpr Field kCopyTiledSubwin_TiledX{0, 14};
inline constexpr uint32_t kCopyTiledSubwin_TiledXDw = 3;
inline constexpr Field kCopyTiledSubwin_TiledY{16, 14};
inline constexpr uint32_t kCopyTiledSubwin_TiledYDw = 3;
inline constexpr Field kCopyTiledSubwin_TiledZ{0, 11};
inline constexpr uint32_t kCopyTiledSubwin_TiledZDw = 4;
inline constexpr Field kCopyTiledSubwin_PitchInTile{16, 12};
inline constexpr uint32_t kCopyTiledSubwin_PitchInTileDw = 4;
inline constexpr Field kCopyTiledSubwin_SlicePitch{0, 22};
inline constexpr uint32_t kCopyTiledSubwin_SlicePitchDw = 5;
inline constexpr Field kCopyTiledSubwin_ElementSize{0, 3};
inline constexpr uint32_t kCopyTiledSubwin_ElementSizeDw = 6;
inline constexpr Field kCopyTiledSubwin_ArrayMode{3, 4};
inline constexpr uint32_t kCopyTiledSubwin_ArrayModeDw = 6;
inline constexpr Field kCopyTiledSubwin_MitMode{8, 3};
inline constexpr uint32_t kCopyTiledSubwin_MitModeDw = 6;
inline constexpr Field kCopyTiledSubwin_TilesplitSize{11, 3};
inline constexpr uint32_t kCopyTiledSubwin_TilesplitSizeDw = 6;
inline constexpr Field kCopyTiledSubwin_BankW{15, 2};
inline constexpr uint32_t kCopyTiledSubwin_BankWDw = 6;
inline constexpr Field kCopyTiledSubwin_BankH{18, 2};
inline constexpr uint32_t kCopyTiledSubwin_BankHDw = 6;
inline constexpr Field kCopyTiledSubwin_NumBank{21, 2};
inline constexpr uint32_t kCopyTiledSubwin_NumBankDw = 6;
inline constexpr Field kCopyTiledSubwin_MatAspt{24, 2};
inline constexpr uint32_t kCopyTiledSubwin_MatAsptDw = 6;
inline constexpr Field kCopyTiledSubwin_PipeConfig{26, 5};
inline constexpr uint32_t kCopyTiledSubwin_PipeConfigDw = 6;
inline constexpr Field kCopyTiledSubwin_LinearAddr310{0, 32};
inline constexpr uint32_t kCopyTiledSubwin_LinearAddr310Dw = 7;
inline constexpr Field kCopyTiledSubwin_LinearAddr6332{0, 32};
inline constexpr uint32_t kCopyTiledSubwin_LinearAddr6332Dw = 8;
inline constexpr Field kCopyTiledSubwin_LinearX{0, 14};
inline constexpr uint32_t kCopyTiledSubwin_LinearXDw = 9;
inline constexpr Field kCopyTiledSubwin_LinearY{16, 14};
inline constexpr uint32_t kCopyTiledSubwin_LinearYDw = 9;
inline constexpr Field kCopyTiledSubwin_LinearZ{0, 11};
inline constexpr uint32_t kCopyTiledSubwin_LinearZDw = 10;
inline constexpr Field kCopyTiledSubwin_LinearPitch{16, 14};
inline constexpr uint32_t kCopyTiledSubwin_LinearPitchDw = 10;
inline constexpr Field kCopyTiledSubwin_LinearSlicePitch{0, 28};
inline constexpr uint32_t kCopyTiledSubwin_LinearSlicePitchDw = 11;
inline constexpr Field kCopyTiledSubwin_RectX{0, 14};
inline constexpr uint32_t kCopyTiledSubwin_RectXDw = 12;
inline constexpr Field kCopyTiledSubwin_RectY{16, 14};
inline constexpr uint32_t kCopyTiledSubwin_RectYDw = 12;
inline constexpr Field kCopyTiledSubwin_RectZ{0, 11};
inline constexpr uint32_t kCopyTiledSubwin_RectZDw = 13;
inline constexpr Field kCopyTiledSubwin_LinearSw{16, 2};
inline constexpr uint32_t kCopyTiledSubwin_LinearSwDw = 13;
inline constexpr Field kCopyTiledSubwin_TileSw{24, 2};
inline constexpr uint32_t kCopyTiledSubwin_TileSwDw = 13;
inline constexpr uint32_t kCopyStructDwords = 8;
inline constexpr Field kCopyStruct_Op{0, 8};
inline constexpr uint32_t kCopyStruct_OpDw = 0;
inline constexpr Field kCopyStruct_SubOp{8, 8};
inline constexpr uint32_t kCopyStruct_SubOpDw = 0;
inline constexpr Field kCopyStruct_Detile{31, 1};
inline constexpr uint32_t kCopyStruct_DetileDw = 0;
inline constexpr Field kCopyStruct_SbAddr310{0, 32};
inline constexpr uint32_t kCopyStruct_SbAddr310Dw = 1;
inline constexpr Field kCopyStruct_SbAddr6332{0, 32};
inline constexpr uint32_t kCopyStruct_SbAddr6332Dw = 2;
inline constexpr Field kCopyStruct_StartIndex{0, 32};
inline constexpr uint32_t kCopyStruct_StartIndexDw = 3;
inline constexpr Field kCopyStruct_Count{0, 32};
inline constexpr uint32_t kCopyStruct_CountDw = 4;
inline constexpr Field kCopyStruct_Stride{0, 11};
inline constexpr uint32_t kCopyStruct_StrideDw = 5;
inline constexpr Field kCopyStruct_StructSw{16, 2};
inline constexpr uint32_t kCopyStruct_StructSwDw = 5;
inline constexpr Field kCopyStruct_StructHa{22, 1};
inline constexpr uint32_t kCopyStruct_StructHaDw = 5;
inline constexpr Field kCopyStruct_LinearSw{24, 2};
inline constexpr uint32_t kCopyStruct_LinearSwDw = 5;
inline constexpr Field kCopyStruct_LinearHa{30, 1};
inline constexpr uint32_t kCopyStruct_LinearHaDw = 5;
inline constexpr Field kCopyStruct_LinearAddr310{0, 32};
inline constexpr uint32_t kCopyStruct_LinearAddr310Dw = 6;
inline constexpr Field kCopyStruct_LinearAddr6332{0, 32};
inline constexpr uint32_t kCopyStruct_LinearAddr6332Dw = 7;
inline constexpr uint32_t kWriteUntiledDwords = 5;
inline constexpr Field kWriteUntiled_Op{0, 8};
inline constexpr uint32_t kWriteUntiled_OpDw = 0;
inline constexpr Field kWriteUntiled_SubOp{8, 8};
inline constexpr uint32_t kWriteUntiled_SubOpDw = 0;
inline constexpr Field kWriteUntiled_DstAddr310{0, 32};
inline constexpr uint32_t kWriteUntiled_DstAddr310Dw = 1;
inline constexpr Field kWriteUntiled_DstAddr6332{0, 32};
inline constexpr uint32_t kWriteUntiled_DstAddr6332Dw = 2;
inline constexpr Field kWriteUntiled_Count{0, 22};
inline constexpr uint32_t kWriteUntiled_CountDw = 3;
inline constexpr Field kWriteUntiled_Sw{24, 2};
inline constexpr uint32_t kWriteUntiled_SwDw = 3;
inline constexpr Field kWriteUntiled_Data0{0, 32};
inline constexpr uint32_t kWriteUntiled_Data0Dw = 4;
inline constexpr uint32_t kWriteTiledDwords = 10;
inline constexpr Field kWriteTiled_Op{0, 8};
inline constexpr uint32_t kWriteTiled_OpDw = 0;
inline constexpr Field kWriteTiled_SubOp{8, 8};
inline constexpr uint32_t kWriteTiled_SubOpDw = 0;
inline constexpr Field kWriteTiled_DstAddr310{0, 32};
inline constexpr uint32_t kWriteTiled_DstAddr310Dw = 1;
inline constexpr Field kWriteTiled_DstAddr6332{0, 32};
inline constexpr uint32_t kWriteTiled_DstAddr6332Dw = 2;
inline constexpr Field kWriteTiled_PitchInTile{0, 11};
inline constexpr uint32_t kWriteTiled_PitchInTileDw = 3;
inline constexpr Field kWriteTiled_Height{16, 14};
inline constexpr uint32_t kWriteTiled_HeightDw = 3;
inline constexpr Field kWriteTiled_SlicePitch{0, 22};
inline constexpr uint32_t kWriteTiled_SlicePitchDw = 4;
inline constexpr Field kWriteTiled_ElementSize{0, 3};
inline constexpr uint32_t kWriteTiled_ElementSizeDw = 5;
inline constexpr Field kWriteTiled_ArrayMode{3, 4};
inline constexpr uint32_t kWriteTiled_ArrayModeDw = 5;
inline constexpr Field kWriteTiled_MitMode{8, 3};
inline constexpr uint32_t kWriteTiled_MitModeDw = 5;
inline constexpr Field kWriteTiled_TilesplitSize{11, 3};
inline constexpr uint32_t kWriteTiled_TilesplitSizeDw = 5;
inline constexpr Field kWriteTiled_BankW{15, 2};
inline constexpr uint32_t kWriteTiled_BankWDw = 5;
inline constexpr Field kWriteTiled_BankH{18, 2};
inline constexpr uint32_t kWriteTiled_BankHDw = 5;
inline constexpr Field kWriteTiled_NumBank{21, 2};
inline constexpr uint32_t kWriteTiled_NumBankDw = 5;
inline constexpr Field kWriteTiled_MatAspt{24, 2};
inline constexpr uint32_t kWriteTiled_MatAsptDw = 5;
inline constexpr Field kWriteTiled_PipeConfig{26, 5};
inline constexpr uint32_t kWriteTiled_PipeConfigDw = 5;
inline constexpr Field kWriteTiled_X{0, 14};
inline constexpr uint32_t kWriteTiled_XDw = 6;
inline constexpr Field kWriteTiled_Y{16, 14};
inline constexpr uint32_t kWriteTiled_YDw = 6;
inline constexpr Field kWriteTiled_Z{0, 12};
inline constexpr uint32_t kWriteTiled_ZDw = 7;
inline constexpr Field kWriteTiled_Sw{24, 2};
inline constexpr uint32_t kWriteTiled_SwDw = 7;
inline constexpr Field kWriteTiled_Count{0, 22};
inline constexpr uint32_t kWriteTiled_CountDw = 8;
inline constexpr Field kWriteTiled_Data0{0, 32};
inline constexpr uint32_t kWriteTiled_Data0Dw = 9;
inline constexpr uint32_t kWriteIncrDwords = 10;
inline constexpr Field kWriteIncr_Op{0, 8};
inline constexpr uint32_t kWriteIncr_OpDw = 0;
inline constexpr Field kWriteIncr_SubOp{8, 8};
inline constexpr uint32_t kWriteIncr_SubOpDw = 0;
inline constexpr Field kWriteIncr_DstAddr310{0, 32};
inline constexpr uint32_t kWriteIncr_DstAddr310Dw = 1;
inline constexpr Field kWriteIncr_DstAddr6332{0, 32};
inline constexpr uint32_t kWriteIncr_DstAddr6332Dw = 2;
inline constexpr Field kWriteIncr_MaskDw0{0, 32};
inline constexpr uint32_t kWriteIncr_MaskDw0Dw = 3;
inline constexpr Field kWriteIncr_MaskDw1{0, 32};
inline constexpr uint32_t kWriteIncr_MaskDw1Dw = 4;
inline constexpr Field kWriteIncr_InitDw0{0, 32};
inline constexpr uint32_t kWriteIncr_InitDw0Dw = 5;
inline constexpr Field kWriteIncr_InitDw1{0, 32};
inline constexpr uint32_t kWriteIncr_InitDw1Dw = 6;
inline constexpr Field kWriteIncr_IncrDw0{0, 32};
inline constexpr uint32_t kWriteIncr_IncrDw0Dw = 7;
inline constexpr Field kWriteIncr_IncrDw1{0, 32};
inline constexpr uint32_t kWriteIncr_IncrDw1Dw = 8;
inline constexpr Field kWriteIncr_Count{0, 19};
inline constexpr uint32_t kWriteIncr_CountDw = 9;
inline constexpr uint32_t kIndirectDwords = 6;
inline constexpr Field kIndirect_Op{0, 8};
inline constexpr uint32_t kIndirect_OpDw = 0;
inline constexpr Field kIndirect_SubOp{8, 8};
inline constexpr uint32_t kIndirect_SubOpDw = 0;
inline constexpr Field kIndirect_Vmid{16, 4};
inline constexpr uint32_t kIndirect_VmidDw = 0;
inline constexpr Field kIndirect_IbBase310{0, 32};
inline constexpr uint32_t kIndirect_IbBase310Dw = 1;
inline constexpr Field kIndirect_IbBase6332{0, 32};
inline constexpr uint32_t kIndirect_IbBase6332Dw = 2;
inline constexpr Field kIndirect_IbSize{0, 20};
inline constexpr uint32_t kIndirect_IbSizeDw = 3;
inline constexpr Field kIndirect_CsaAddr310{0, 32};
inline constexpr uint32_t kIndirect_CsaAddr310Dw = 4;
inline constexpr Field kIndirect_CsaAddr6332{0, 32};
inline constexpr uint32_t kIndirect_CsaAddr6332Dw = 5;
inline constexpr uint32_t kSemaphoreDwords = 3;
inline constexpr Field kSemaphore_Op{0, 8};
inline constexpr uint32_t kSemaphore_OpDw = 0;
inline constexpr Field kSemaphore_SubOp{8, 8};
inline constexpr uint32_t kSemaphore_SubOpDw = 0;
inline constexpr Field kSemaphore_WriteOne{29, 1};
inline constexpr uint32_t kSemaphore_WriteOneDw = 0;
inline constexpr Field kSemaphore_Signal{30, 1};
inline constexpr uint32_t kSemaphore_SignalDw = 0;
inline constexpr Field kSemaphore_Mailbox{31, 1};
inline constexpr uint32_t kSemaphore_MailboxDw = 0;
inline constexpr Field kSemaphore_Addr310{0, 32};
inline constexpr uint32_t kSemaphore_Addr310Dw = 1;
inline constexpr Field kSemaphore_Addr6332{0, 32};
inline constexpr uint32_t kSemaphore_Addr6332Dw = 2;
inline constexpr uint32_t kFenceDwords = 4;
inline constexpr Field kFence_Op{0, 8};
inline constexpr uint32_t kFence_OpDw = 0;
inline constexpr Field kFence_SubOp{8, 8};
inline constexpr uint32_t kFence_SubOpDw = 0;
inline constexpr Field kFence_Addr310{0, 32};
inline constexpr uint32_t kFence_Addr310Dw = 1;
inline constexpr Field kFence_Addr6332{0, 32};
inline constexpr uint32_t kFence_Addr6332Dw = 2;
inline constexpr Field kFence_Data{0, 32};
inline constexpr uint32_t kFence_DataDw = 3;
inline constexpr uint32_t kSrbmWriteDwords = 3;
inline constexpr Field kSrbmWrite_Op{0, 8};
inline constexpr uint32_t kSrbmWrite_OpDw = 0;
inline constexpr Field kSrbmWrite_SubOp{8, 8};
inline constexpr uint32_t kSrbmWrite_SubOpDw = 0;
inline constexpr Field kSrbmWrite_ByteEn{28, 4};
inline constexpr uint32_t kSrbmWrite_ByteEnDw = 0;
inline constexpr Field kSrbmWrite_Addr{0, 16};
inline constexpr uint32_t kSrbmWrite_AddrDw = 1;
inline constexpr Field kSrbmWrite_Data{0, 32};
inline constexpr uint32_t kSrbmWrite_DataDw = 2;
inline constexpr uint32_t kPreExeDwords = 2;
inline constexpr Field kPreExe_Op{0, 8};
inline constexpr uint32_t kPreExe_OpDw = 0;
inline constexpr Field kPreExe_SubOp{8, 8};
inline constexpr uint32_t kPreExe_SubOpDw = 0;
inline constexpr Field kPreExe_DevSel{16, 8};
inline constexpr uint32_t kPreExe_DevSelDw = 0;
inline constexpr Field kPreExe_ExecCount{0, 14};
inline constexpr uint32_t kPreExe_ExecCountDw = 1;
inline constexpr uint32_t kCondExeDwords = 5;
inline constexpr Field kCondExe_Op{0, 8};
inline constexpr uint32_t kCondExe_OpDw = 0;
inline constexpr Field kCondExe_SubOp{8, 8};
inline constexpr uint32_t kCondExe_SubOpDw = 0;
inline constexpr Field kCondExe_Addr310{0, 32};
inline constexpr uint32_t kCondExe_Addr310Dw = 1;
inline constexpr Field kCondExe_Addr6332{0, 32};
inline constexpr uint32_t kCondExe_Addr6332Dw = 2;
inline constexpr Field kCondExe_Reference{0, 32};
inline constexpr uint32_t kCondExe_ReferenceDw = 3;
inline constexpr Field kCondExe_ExecCount{0, 14};
inline constexpr uint32_t kCondExe_ExecCountDw = 4;
inline constexpr uint32_t kConstantFillDwords = 5;
inline constexpr Field kConstantFill_Op{0, 8};
inline constexpr uint32_t kConstantFill_OpDw = 0;
inline constexpr Field kConstantFill_SubOp{8, 8};
inline constexpr uint32_t kConstantFill_SubOpDw = 0;
inline constexpr Field kConstantFill_Sw{16, 2};
inline constexpr uint32_t kConstantFill_SwDw = 0;
inline constexpr Field kConstantFill_Fillsize{30, 2};
inline constexpr uint32_t kConstantFill_FillsizeDw = 0;
inline constexpr Field kConstantFill_DstAddr310{0, 32};
inline constexpr uint32_t kConstantFill_DstAddr310Dw = 1;
inline constexpr Field kConstantFill_DstAddr6332{0, 32};
inline constexpr uint32_t kConstantFill_DstAddr6332Dw = 2;
inline constexpr Field kConstantFill_SrcData310{0, 32};
inline constexpr uint32_t kConstantFill_SrcData310Dw = 3;
inline constexpr Field kConstantFill_Count{0, 22};
inline constexpr uint32_t kConstantFill_CountDw = 4;
inline constexpr uint32_t kPollRegmemDwords = 6;
inline constexpr Field kPollRegmem_Op{0, 8};
inline constexpr uint32_t kPollRegmem_OpDw = 0;
inline constexpr Field kPollRegmem_SubOp{8, 8};
inline constexpr uint32_t kPollRegmem_SubOpDw = 0;
inline constexpr Field kPollRegmem_HdpFlush{26, 1};
inline constexpr uint32_t kPollRegmem_HdpFlushDw = 0;
inline constexpr Field kPollRegmem_Func{28, 3};
inline constexpr uint32_t kPollRegmem_FuncDw = 0;
inline constexpr Field kPollRegmem_MemPoll{31, 1};
inline constexpr uint32_t kPollRegmem_MemPollDw = 0;
inline constexpr Field kPollRegmem_Addr310{0, 32};
inline constexpr uint32_t kPollRegmem_Addr310Dw = 1;
inline constexpr Field kPollRegmem_Addr6332{0, 32};
inline constexpr uint32_t kPollRegmem_Addr6332Dw = 2;
inline constexpr Field kPollRegmem_Value{0, 32};
inline constexpr uint32_t kPollRegmem_ValueDw = 3;
inline constexpr Field kPollRegmem_Mask{0, 32};
inline constexpr uint32_t kPollRegmem_MaskDw = 4;
inline constexpr Field kPollRegmem_Interval{0, 16};
inline constexpr uint32_t kPollRegmem_IntervalDw = 5;
inline constexpr Field kPollRegmem_RetryCount{16, 12};
inline constexpr uint32_t kPollRegmem_RetryCountDw = 5;
inline constexpr uint32_t kAtomicDwords = 8;
inline constexpr Field kAtomic_Op{0, 8};
inline constexpr uint32_t kAtomic_OpDw = 0;
inline constexpr Field kAtomic_Loop{16, 1};
inline constexpr uint32_t kAtomic_LoopDw = 0;
inline constexpr Field kAtomic_AtomicOp{25, 7};
inline constexpr uint32_t kAtomic_AtomicOpDw = 0;
inline constexpr Field kAtomic_Addr310{0, 32};
inline constexpr uint32_t kAtomic_Addr310Dw = 1;
inline constexpr Field kAtomic_Addr6332{0, 32};
inline constexpr uint32_t kAtomic_Addr6332Dw = 2;
inline constexpr Field kAtomic_SrcData310{0, 32};
inline constexpr uint32_t kAtomic_SrcData310Dw = 3;
inline constexpr Field kAtomic_SrcData6332{0, 32};
inline constexpr uint32_t kAtomic_SrcData6332Dw = 4;
inline constexpr Field kAtomic_CmpData310{0, 32};
inline constexpr uint32_t kAtomic_CmpData310Dw = 5;
inline constexpr Field kAtomic_CmpData6332{0, 32};
inline constexpr uint32_t kAtomic_CmpData6332Dw = 6;
inline constexpr Field kAtomic_LoopInterval{0, 13};
inline constexpr uint32_t kAtomic_LoopIntervalDw = 7;
inline constexpr uint32_t kTimestampSetDwords = 3;
inline constexpr Field kTimestampSet_Op{0, 8};
inline constexpr uint32_t kTimestampSet_OpDw = 0;
inline constexpr Field kTimestampSet_SubOp{8, 8};
inline constexpr uint32_t kTimestampSet_SubOpDw = 0;
inline constexpr Field kTimestampSet_InitData310{0, 32};
inline constexpr uint32_t kTimestampSet_InitData310Dw = 1;
inline constexpr Field kTimestampSet_InitData6332{0, 32};
inline constexpr uint32_t kTimestampSet_InitData6332Dw = 2;
inline constexpr uint32_t kTimestampGetDwords = 3;
inline constexpr Field kTimestampGet_Op{0, 8};
inline constexpr uint32_t kTimestampGet_OpDw = 0;
inline constexpr Field kTimestampGet_SubOp{8, 8};
inline constexpr uint32_t kTimestampGet_SubOpDw = 0;
inline constexpr Field kTimestampGet_WriteAddr313{3, 29};
inline constexpr uint32_t kTimestampGet_WriteAddr313Dw = 1;
inline constexpr Field kTimestampGet_WriteAddr6332{0, 32};
inline constexpr uint32_t kTimestampGet_WriteAddr6332Dw = 2;
inline constexpr uint32_t kTimestampGetGlobalDwords = 3;
inline constexpr Field kTimestampGetGlobal_Op{0, 8};
inline constexpr uint32_t kTimestampGetGlobal_OpDw = 0;
inline constexpr Field kTimestampGetGlobal_SubOp{8, 8};
inline constexpr uint32_t kTimestampGetGlobal_SubOpDw = 0;
inline constexpr Field kTimestampGetGlobal_WriteAddr313{3, 29};
inline constexpr uint32_t kTimestampGetGlobal_WriteAddr313Dw = 1;
inline constexpr Field kTimestampGetGlobal_WriteAddr6332{0, 32};
inline constexpr uint32_t kTimestampGetGlobal_WriteAddr6332Dw = 2;
inline constexpr uint32_t kTrapDwords = 2;
inline constexpr Field kTrap_Op{0, 8};
inline constexpr uint32_t kTrap_OpDw = 0;
inline constexpr Field kTrap_SubOp{8, 8};
inline constexpr uint32_t kTrap_SubOpDw = 0;
inline constexpr Field kTrap_IntContext{0, 28};
inline constexpr uint32_t kTrap_IntContextDw = 1;
inline constexpr uint32_t kNopDwords = 1;
inline constexpr Field kNop_Op{0, 8};
inline constexpr uint32_t kNop_OpDw = 0;
inline constexpr Field kNop_SubOp{8, 8};
inline constexpr uint32_t kNop_SubOpDw = 0;
inline constexpr Field kNop_Count{16, 14};
inline constexpr uint32_t kNop_CountDw = 0;

}  // namespace hardware::amd_polaris::sdma
