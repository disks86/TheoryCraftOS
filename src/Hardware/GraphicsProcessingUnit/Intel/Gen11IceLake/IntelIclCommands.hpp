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

// The commands and structures of Gen11 (Ice Lake, Elkhart Lake, Jasper Lake), generated from the Commands, VideoCommands, Structures
// and Blitter companions of docs/Hardware/Intel/Gen11IceLake.md by generate_commands.py beside this file. Do not edit: change the
// document and generate again.
//
// command::<name>    MI and render engine commands; video::<name> the video engine commands. kHeader is dword 0 with only the
//                    opcode fields set, kLength the total dwords (0 when variable), kBias what the DWord Length field leaves out,
//                    kEngines the engines that run it; each field as a CommandField (dword, low bit, width in bits; a width
//                    above 32 runs on into the next dwords), enumerated values as k<Field>_<Value>, groups (repeated entries)
//                    as kGroup<n> with their fields kGroup<n><Field> relative to one entry, kNonzero the fields that must not
//                    be left zero (MOCS).
// structure::<name>  indirect state and embedded structures, laid out the same way without a header.
// enums::<name>      the companion's enumerations.
// blt::<name>        the XY_* blitter commands of the Blitter companion, section 3: opcode, header, DWord Length and total
//                    dwords (kImmediate when n immediate dwords follow; both counts are then the n = 0 values).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommandField.hpp"

namespace hardware::intel_icl {

namespace command {
namespace mi_arb_check {   // MI_ARB_CHECK, gen60
inline constexpr uint32_t kHeader = 0x02800000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_arb_check
namespace mi_arb_on_off {   // MI_ARB_ON_OFF, gen110
inline constexpr uint32_t kHeader = 0x04000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kArbitrationEnable{0, 0, 1};
inline constexpr CommandField kAllowLiteRestore{0, 1, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_arb_on_off
namespace mi_atomic {   // MI_ATOMIC, gen90
inline constexpr uint32_t kHeader = 0x17800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kAtomicOpcode{0, 8, 8};
inline constexpr CommandField kReturnDataControl{0, 16, 1};
inline constexpr CommandField kCsStall{0, 17, 1};
inline constexpr CommandField kInlineData{0, 18, 1};
inline constexpr CommandField kDataSize{0, 19, 2};
inline constexpr uint32_t kDataSize_Dword = 0u;
inline constexpr uint32_t kDataSize_Qword = 1u;
inline constexpr uint32_t kDataSize_Octword = 2u;
inline constexpr uint32_t kDataSize_Reserved = 3u;
inline constexpr CommandField kPostSyncOperation{0, 21, 1};
inline constexpr CommandField kMemoryType{0, 22, 1};
inline constexpr uint32_t kMemoryType_PerProcessGraphicsAddress = 0u;
inline constexpr uint32_t kMemoryType_GlobalGraphicsAddress = 1u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMemoryAddress{1, 2, 46};
inline constexpr CommandField kOperand1DataDword0{3, 0, 32};
inline constexpr CommandField kOperand2DataDword0{4, 0, 32};
inline constexpr CommandField kOperand1DataDword1{5, 0, 32};
inline constexpr CommandField kOperand2DataDword1{6, 0, 32};
inline constexpr CommandField kOperand1DataDword2{7, 0, 32};
inline constexpr CommandField kOperand2DataDword2{8, 0, 32};
inline constexpr CommandField kOperand1DataDword3{9, 0, 32};
inline constexpr CommandField kOperand2DataDword3{10, 0, 32};
}  // namespace mi_atomic
namespace mi_batch_buffer_end {   // MI_BATCH_BUFFER_END, gen110
inline constexpr uint32_t kHeader = 0x05000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kEndContext{0, 0, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_batch_buffer_end
namespace mi_batch_buffer_start {   // MI_BATCH_BUFFER_START, gen110
inline constexpr uint32_t kHeader = 0x18800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kAddressSpaceIndicator{0, 8, 1};
inline constexpr uint32_t kAddressSpaceIndicator_Ggtt = 0u;
inline constexpr uint32_t kAddressSpaceIndicator_Ppgtt = 1u;
inline constexpr CommandField kResourceStreamerEnable{0, 10, 1};
inline constexpr CommandField kPredicationEnable{0, 15, 1};
inline constexpr CommandField kSecondLevelBatchBuffer{0, 22, 1};
inline constexpr uint32_t kSecondLevelBatchBuffer_FirstLevelBatch = 0u;
inline constexpr uint32_t kSecondLevelBatchBuffer_SecondLevelBatch = 1u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBatchBufferStartAddress{1, 2, 62};
}  // namespace mi_batch_buffer_start
namespace mi_clflush {   // MI_CLFLUSH, gen80
inline constexpr uint32_t kHeader = 0x13800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 10};
inline constexpr CommandField kUseGlobalGtt{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kStartingCachelineOffset{1, 6, 6};
inline constexpr CommandField kPageBaseAddress{1, 12, 36};
inline constexpr CommandGroup kGroup0{3, 0, 32, 0};
inline constexpr CommandField kGroup0DwRepresentingAHalfCacheLine{0, 0, 32};
}  // namespace mi_clflush
namespace mi_conditional_batch_buffer_end {   // MI_CONDITIONAL_BATCH_BUFFER_END, gen90
inline constexpr uint32_t kHeader = 0x1B000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kCompareMaskMode{0, 19, 1};
inline constexpr uint32_t kCompareMaskMode_CompareMaskModeDisabled = 0u;
inline constexpr uint32_t kCompareMaskMode_CompareMaskModeEnabled = 1u;
inline constexpr CommandField kCompareSemaphore{0, 21, 1};
inline constexpr CommandField kUseGlobalGtt{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCompareDataDword{1, 0, 32};
inline constexpr CommandField kCompareAddress{2, 3, 61};
}  // namespace mi_conditional_batch_buffer_end
namespace mi_copy_mem_mem {   // MI_COPY_MEM_MEM, gen80
inline constexpr uint32_t kHeader = 0x17000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kUseGlobalGttDestination{0, 21, 1};
inline constexpr CommandField kUseGlobalGttSource{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDestinationMemoryAddress{1, 2, 62};
inline constexpr CommandField kSourceMemoryAddress{3, 2, 62};
}  // namespace mi_copy_mem_mem
namespace mi_display_flip {   // MI_DISPLAY_FLIP, gen110
inline constexpr uint32_t kHeader = 0x0A000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender | kEngineBlitter;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kDisplayPlaneSelect{0, 8, 6};
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane1 = 0u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane2 = 1u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane3 = 2u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane4 = 4u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane5 = 5u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane6 = 6u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane7 = 7u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane8 = 8u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane9 = 9u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane10 = 10u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane11 = 11u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane12 = 12u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane13 = 13u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane14 = 14u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane15 = 15u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane16 = 16u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane17 = 17u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane18 = 18u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane19 = 19u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane20 = 20u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane21 = 21u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane22 = 22u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane23 = 23u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane24 = 24u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane25 = 25u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane26 = 26u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane27 = 27u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane28 = 28u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane29 = 29u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane30 = 30u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane31 = 31u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane32 = 32u;
inline constexpr CommandField kAsyncFlipIndicator{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kTileParameter{1, 0, 3};
inline constexpr CommandField kDisplayBufferPitch{1, 6, 10};
inline constexpr CommandField kStereoscopic3dMode{1, 31, 1};
inline constexpr CommandField kFlipType{2, 0, 2};
inline constexpr uint32_t kFlipType_SyncFlip = 0u;
inline constexpr uint32_t kFlipType_AsyncFlip = 1u;
inline constexpr uint32_t kFlipType_Stereo3dFlip = 2u;
inline constexpr CommandField kVrrMasterFlip{2, 11, 1};
inline constexpr CommandField kDisplayBufferBaseAddress{2, 12, 20};
inline constexpr CommandField kLeftEyeDisplayBufferBaseAddress{3, 12, 20};
}  // namespace mi_display_flip
namespace mi_flush_dw {   // MI_FLUSH_DW, gen110
inline constexpr uint32_t kHeader = 0x13000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineBlitter | kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 6};
inline constexpr CommandField kVideoPipelineCacheInvalidate{0, 7, 1};
inline constexpr CommandField kNotifyEnable{0, 8, 1};
inline constexpr CommandField kFlushLlc{0, 9, 1};
inline constexpr CommandField kPostSyncOperation{0, 14, 2};
inline constexpr uint32_t kPostSyncOperation_NoWrite = 0u;
inline constexpr uint32_t kPostSyncOperation_WriteImmediateData = 1u;
inline constexpr uint32_t kPostSyncOperation_WriteTimestamp = 3u;
inline constexpr CommandField kTlbInvalidate{0, 18, 1};
inline constexpr CommandField kStoreDataIndex{0, 21, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDestinationAddressType{1, 2, 1};
inline constexpr uint32_t kDestinationAddressType_Ppgtt = 0u;
inline constexpr uint32_t kDestinationAddressType_Ggtt = 1u;
inline constexpr CommandField kAddress{1, 3, 45};
inline constexpr CommandField kImmediateData{3, 0, 64};
}  // namespace mi_flush_dw
namespace mi_force_wakeup {   // MI_FORCE_WAKEUP, gen110
inline constexpr uint32_t kHeader = 0x0E800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kForceMediaSlice0Awake{1, 0, 1};
inline constexpr CommandField kForceRenderAwake{1, 1, 1};
inline constexpr CommandField kForceMediaSlice1Awake{1, 2, 1};
inline constexpr CommandField kForceMediaSlice2Awake{1, 3, 1};
inline constexpr CommandField kForceMediaSlice3Awake{1, 4, 1};
inline constexpr CommandField kMaskBits{1, 16, 16};
}  // namespace mi_force_wakeup
namespace mi_load_register_imm {   // MI_LOAD_REGISTER_IMM, gen110
inline constexpr uint32_t kHeader = 0x11000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kByteWriteDisables{0, 8, 4};
inline constexpr CommandField kAddCsMmioStartOffset{0, 19, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kRegisterOffset{1, 2, 21};
inline constexpr CommandField kDataDword{2, 0, 32};
inline constexpr CommandGroup kGroup0{3, 0, 64, 0};
inline constexpr CommandField kGroup0RegisterOffset{0, 2, 21};
inline constexpr CommandField kGroup0DataDword{1, 0, 32};
}  // namespace mi_load_register_imm
namespace mi_load_register_mem {   // MI_LOAD_REGISTER_MEM, gen110
inline constexpr uint32_t kHeader = 0x14800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kAddCsMmioStartOffset{0, 19, 1};
inline constexpr CommandField kAddLoopVariable{0, 20, 1};
inline constexpr CommandField kAsyncModeEnable{0, 21, 1};
inline constexpr CommandField kUseGlobalGtt{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kRegisterAddress{1, 2, 21};
inline constexpr CommandField kMemoryAddress{2, 2, 62};
}  // namespace mi_load_register_mem
namespace mi_load_register_reg {   // MI_LOAD_REGISTER_REG, gen110
inline constexpr uint32_t kHeader = 0x15000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kAddCsMmioStartOffsetSource{0, 18, 1};
inline constexpr CommandField kAddCsMmioStartOffsetDestination{0, 19, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSourceRegisterAddress{1, 2, 21};
inline constexpr CommandField kDestinationRegisterAddress{2, 2, 21};
}  // namespace mi_load_register_reg
namespace mi_load_scan_lines_excl {   // MI_LOAD_SCAN_LINES_EXCL, gen110
inline constexpr uint32_t kHeader = 0x09800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 6};
inline constexpr CommandField kDisplayPlaneSelect{0, 19, 3};
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlaneA = 0u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlaneB = 1u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlaneC = 4u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlaneD = 5u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kEndScanLineNumber{1, 0, 13};
inline constexpr CommandField kStartScanLineNumber{1, 16, 13};
}  // namespace mi_load_scan_lines_excl
namespace mi_load_scan_lines_incl {   // MI_LOAD_SCAN_LINES_INCL, gen110
inline constexpr uint32_t kHeader = 0x09000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 6};
inline constexpr CommandField kScanLineEventDoneForward{0, 17, 2};
inline constexpr CommandField kDisplayPlaneSelect{0, 19, 3};
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane1A = 0u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane1B = 1u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane1C = 4u;
inline constexpr uint32_t kDisplayPlaneSelect_DisplayPlane1D = 5u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kEndScanLineNumber{1, 0, 13};
inline constexpr CommandField kStartScanLineNumber{1, 16, 13};
}  // namespace mi_load_scan_lines_incl
namespace mi_math {   // MI_MATH, gen90
inline constexpr uint32_t kHeader = 0x0D000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 32, 0};
inline constexpr CommandField kGroup0Instruction{0, 0, 32};
}  // namespace mi_math
namespace mi_noop {   // MI_NOOP, gen60
inline constexpr uint32_t kHeader = 0x00000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kIdentificationNumber{0, 0, 22};
inline constexpr CommandField kIdentificationNumberRegisterWriteEnable{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_noop
namespace mi_predicate {   // MI_PREDICATE, gen70
inline constexpr uint32_t kHeader = 0x06000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kCompareOperation{0, 0, 2};
inline constexpr uint32_t kCompareOperation_True = 0u;
inline constexpr uint32_t kCompareOperation_False = 1u;
inline constexpr uint32_t kCompareOperation_SrcsEqual = 2u;
inline constexpr uint32_t kCompareOperation_DeltasEqual = 3u;
inline constexpr CommandField kCombineOperation{0, 3, 2};
inline constexpr uint32_t kCombineOperation_Set = 0u;
inline constexpr uint32_t kCombineOperation_And = 1u;
inline constexpr uint32_t kCombineOperation_Or = 2u;
inline constexpr uint32_t kCombineOperation_Xor = 3u;
inline constexpr CommandField kLoadOperation{0, 6, 2};
inline constexpr uint32_t kLoadOperation_Keep = 0u;
inline constexpr uint32_t kLoadOperation_Load = 2u;
inline constexpr uint32_t kLoadOperation_Loadinv = 3u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_predicate
namespace mi_report_head {   // MI_REPORT_HEAD, gen60
inline constexpr uint32_t kHeader = 0x03800000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_report_head
namespace mi_report_perf_count {   // MI_REPORT_PERF_COUNT, gen80
inline constexpr uint32_t kHeader = 0x14000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 6};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kUseGlobalGtt{1, 0, 1};
inline constexpr CommandField kCoreModeEnable{1, 4, 1};
inline constexpr CommandField kMemoryAddress{1, 6, 58};
inline constexpr CommandField kReportId{3, 0, 32};
}  // namespace mi_report_perf_count
namespace mi_rs_context {   // MI_RS_CONTEXT, gen75
inline constexpr uint32_t kHeader = 0x07800000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kResourceStreamerSave{0, 0, 1};
inline constexpr uint32_t kResourceStreamerSave_Restore = 0u;
inline constexpr uint32_t kResourceStreamerSave_Save = 1u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_rs_context
namespace mi_rs_control {   // MI_RS_CONTROL, gen75
inline constexpr uint32_t kHeader = 0x03000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kResourceStreamerControl{0, 0, 1};
inline constexpr uint32_t kResourceStreamerControl_Stop = 0u;
inline constexpr uint32_t kResourceStreamerControl_Start = 1u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_rs_control
namespace mi_rs_store_data_imm {   // MI_RS_STORE_DATA_IMM, gen80
inline constexpr uint32_t kHeader = 0x15800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCoreModeEnable{1, 0, 1};
inline constexpr CommandField kDestinationAddress{1, 2, 62};
inline constexpr CommandField kDataDword0{3, 0, 32};
}  // namespace mi_rs_store_data_imm
namespace mi_semaphore_signal {   // MI_SEMAPHORE_SIGNAL, gen110
inline constexpr uint32_t kHeader = 0x0D800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kTargetEngineSelect{0, 15, 4};
inline constexpr uint32_t kTargetEngineSelect_Rcs = 0u;
inline constexpr uint32_t kTargetEngineSelect_Vcs0 = 1u;
inline constexpr uint32_t kTargetEngineSelect_Bcs = 2u;
inline constexpr uint32_t kTargetEngineSelect_Vecs = 3u;
inline constexpr uint32_t kTargetEngineSelect_Vcs1 = 4u;
inline constexpr uint32_t kTargetEngineSelect_Vcs2 = 6u;
inline constexpr uint32_t kTargetEngineSelect_Vcs3 = 7u;
inline constexpr uint32_t kTargetEngineSelect_Vcs4 = 8u;
inline constexpr uint32_t kTargetEngineSelect_Vcs5 = 9u;
inline constexpr uint32_t kTargetEngineSelect_Vcs6 = 10u;
inline constexpr uint32_t kTargetEngineSelect_Vcs7 = 11u;
inline constexpr uint32_t kTargetEngineSelect_Vecs1 = 12u;
inline constexpr uint32_t kTargetEngineSelect_Vecs2 = 13u;
inline constexpr uint32_t kTargetEngineSelect_Vecs3 = 14u;
inline constexpr CommandField kPostSyncOperation{0, 21, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kTargetContextId{1, 0, 32};
}  // namespace mi_semaphore_signal
namespace mi_semaphore_wait {   // MI_SEMAPHORE_WAIT, gen90
inline constexpr uint32_t kHeader = 0x0E000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kCompareOperation{0, 12, 3};
inline constexpr uint32_t kCompareOperation_SadGreaterThanSdd = 0u;
inline constexpr uint32_t kCompareOperation_SadGreaterThanOrEqualSdd = 1u;
inline constexpr uint32_t kCompareOperation_SadLessThanSdd = 2u;
inline constexpr uint32_t kCompareOperation_SadLessThanOrEqualSdd = 3u;
inline constexpr uint32_t kCompareOperation_SadEqualSdd = 4u;
inline constexpr uint32_t kCompareOperation_SadNotEqualSdd = 5u;
inline constexpr CommandField kWaitMode{0, 15, 1};
inline constexpr uint32_t kWaitMode_PollingMode = 1u;
inline constexpr uint32_t kWaitMode_SignalMode = 0u;
inline constexpr CommandField kRegisterPollMode{0, 16, 1};
inline constexpr CommandField kMemoryType{0, 22, 1};
inline constexpr uint32_t kMemoryType_PerProcessGraphicsAddress = 0u;
inline constexpr uint32_t kMemoryType_GlobalGraphicsAddress = 1u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSemaphoreDataDword{1, 0, 32};
inline constexpr CommandField kSemaphoreAddress{2, 2, 62};
}  // namespace mi_semaphore_wait
namespace mi_set_context {   // MI_SET_CONTEXT, gen110
inline constexpr uint32_t kHeader = 0x0C000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kRestoreInhibit{1, 0, 1};
inline constexpr CommandField kForceRestore{1, 1, 1};
inline constexpr CommandField kResourceStreamerStateRestoreEnable{1, 2, 1};
inline constexpr CommandField kResourceStreamerStateSaveEnable{1, 3, 1};
inline constexpr CommandField kCoreModeEnable{1, 4, 1};
inline constexpr CommandField kReservedMustBe1{1, 8, 1};
inline constexpr CommandField kLogicalContextAddress{1, 12, 20};
}  // namespace mi_set_context
namespace mi_set_predicate {   // MI_SET_PREDICATE, gen110
inline constexpr uint32_t kHeader = 0x00800000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kPredicateEnable{0, 0, 4};
inline constexpr uint32_t kPredicateEnable_NoopNever = 0u;
inline constexpr uint32_t kPredicateEnable_NoopOnResult2Clear = 1u;
inline constexpr uint32_t kPredicateEnable_NoopOnResult2Set = 2u;
inline constexpr uint32_t kPredicateEnable_NoopOnResultClear = 3u;
inline constexpr uint32_t kPredicateEnable_NoopOnResultSet = 4u;
inline constexpr uint32_t kPredicateEnable_NoopAlways = 15u;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_set_predicate
namespace mi_store_data_imm {   // MI_STORE_DATA_IMM, gen80
inline constexpr uint32_t kHeader = 0x10000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 10};
inline constexpr CommandField kStoreQword{0, 21, 1};
inline constexpr CommandField kUseGlobalGtt{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCoreModeEnable{1, 0, 1};
inline constexpr CommandField kAddress{1, 2, 46};
inline constexpr CommandField kImmediateData{3, 0, 64};
}  // namespace mi_store_data_imm
namespace mi_store_data_index {   // MI_STORE_DATA_INDEX, gen80
inline constexpr uint32_t kHeader = 0x10800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kUsePerProcessHardwareStatusPage{0, 21, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kOffset{1, 2, 10};
inline constexpr CommandField kDataDword0{2, 0, 32};
inline constexpr CommandField kDataDword1{3, 0, 32};
}  // namespace mi_store_data_index
namespace mi_store_register_mem {   // MI_STORE_REGISTER_MEM, gen110
inline constexpr uint32_t kHeader = 0x12000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kAddCsMmioStartOffset{0, 19, 1};
inline constexpr CommandField kPredicateEnable{0, 21, 1};
inline constexpr CommandField kUseGlobalGtt{0, 22, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kRegisterAddress{1, 2, 21};
inline constexpr CommandField kMemoryAddress{2, 2, 62};
}  // namespace mi_store_register_mem
namespace mi_suspend_flush {   // MI_SUSPEND_FLUSH, gen60
inline constexpr uint32_t kHeader = 0x05800000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kSuspendFlush{0, 0, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_suspend_flush
namespace mi_topology_filter {   // MI_TOPOLOGY_FILTER, gen80
inline constexpr uint32_t kHeader = 0x06800000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kTopologyFilterValue{0, 0, 6};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_topology_filter
namespace mi_user_interrupt {   // MI_USER_INTERRUPT, gen60
inline constexpr uint32_t kHeader = 0x01000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineAll;
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_user_interrupt
namespace mi_wait_for_event {   // MI_WAIT_FOR_EVENT, gen90
inline constexpr uint32_t kHeader = 0x01800000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender | kEngineBlitter;
inline constexpr CommandField kDisplayPlnae1AScanLineWaitEnable{0, 0, 1};
inline constexpr CommandField kDisplayPlane1FlipPendingWaitEnable{0, 1, 1};
inline constexpr CommandField kDisplayPlane4FlipPendingWaitEnable{0, 2, 1};
inline constexpr CommandField kDisplayPlane1AVerticalBlankWaitEnable{0, 3, 1};
inline constexpr CommandField kDisplayPlane7FlipPendingWaitEnable{0, 6, 1};
inline constexpr CommandField kDisplayPlane8FlipPendingWaitEnable{0, 7, 1};
inline constexpr CommandField kDisplayPlane1BScanLineWaitEnable{0, 8, 1};
inline constexpr CommandField kDisplayPlane2FlipPendingWaitEnable{0, 9, 1};
inline constexpr CommandField kDisplayPlane5FlipPendingWaitEnable{0, 10, 1};
inline constexpr CommandField kDisplayPlane1BVerticalBlankWaitEnable{0, 11, 1};
inline constexpr CommandField kDisplayPlane1CScanLineWaitEnable{0, 14, 1};
inline constexpr CommandField kDisplayPlane3FlipPendingWaitEnable{0, 15, 1};
inline constexpr CommandField kDisplayPlane9FlipPendingWaitEnable{0, 16, 1};
inline constexpr CommandField kDisplayPlane10FlipPendingWaitEnable{0, 17, 1};
inline constexpr CommandField kDisplayPlane11FlipPendingWaitEnable{0, 18, 1};
inline constexpr CommandField kDisplayPlane12FlipPendingWaitEnable{0, 19, 1};
inline constexpr CommandField kDisplayPlane6FlipPendingWaitEnable{0, 20, 1};
inline constexpr CommandField kDisplayPlane1CVerticalBlankWaitEnable{0, 21, 1};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_wait_for_event
namespace mi_wait_for_event_2 {   // MI_WAIT_FOR_EVENT_2, gen110
inline constexpr uint32_t kHeader = 0x02000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender | kEngineBlitter;
inline constexpr CommandField kDisplayPlaneFlipPendingWaitEnable{0, 0, 6};
inline constexpr CommandField kDisplayPipeVerticalBlankWaitEnable{0, 8, 3};
inline constexpr CommandField kDisplayPipeScanLineWaitEnable{0, 12, 3};
inline constexpr CommandField kMiCommandOpcode{0, 23, 6};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mi_wait_for_event_2
namespace gfx3dprimitive {   // 3DPRIMITIVE, gen110
inline constexpr uint32_t kHeader = 0x7B000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 7;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kPredicateEnable{0, 8, 1};
inline constexpr CommandField kUavCoherencyRequired{0, 9, 1};
inline constexpr CommandField kIndirectParameterEnable{0, 10, 1};
inline constexpr CommandField kExtendedParametersPresent{0, 11, 1};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPrimitiveTopologyType{1, 0, 6};
inline constexpr CommandField kVertexAccessType{1, 8, 1};
inline constexpr uint32_t kVertexAccessType_Sequential = 0u;
inline constexpr uint32_t kVertexAccessType_Random = 1u;
inline constexpr CommandField kEndOffsetEnable{1, 9, 1};
inline constexpr CommandField kVertexCountPerInstance{2, 0, 32};
inline constexpr CommandField kStartVertexLocation{3, 0, 32};
inline constexpr CommandField kInstanceCount{4, 0, 32};
inline constexpr CommandField kStartInstanceLocation{5, 0, 32};
inline constexpr CommandField kBaseVertexLocation{6, 0, 32};
}  // namespace gfx3dprimitive
namespace gfx3dprimitive_extended {   // 3DPRIMITIVE_EXTENDED, gen110
inline constexpr uint32_t kHeader = 0x7B000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kPredicateEnable{0, 8, 1};
inline constexpr CommandField kUavCoherencyRequired{0, 9, 1};
inline constexpr CommandField kIndirectParameterEnable{0, 10, 1};
inline constexpr CommandField kExtendedParametersPresent{0, 11, 1};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPrimitiveTopologyType{1, 0, 6};
inline constexpr CommandField kVertexAccessType{1, 8, 1};
inline constexpr uint32_t kVertexAccessType_Sequential = 0u;
inline constexpr uint32_t kVertexAccessType_Random = 1u;
inline constexpr CommandField kEndOffsetEnable{1, 9, 1};
inline constexpr CommandField kVertexCountPerInstance{2, 0, 32};
inline constexpr CommandField kStartVertexLocation{3, 0, 32};
inline constexpr CommandField kInstanceCount{4, 0, 32};
inline constexpr CommandField kStartInstanceLocation{5, 0, 32};
inline constexpr CommandField kBaseVertexLocation{6, 0, 32};
inline constexpr CommandField kExtendedParameter0{7, 0, 32};
inline constexpr CommandField kExtendedParameter1{8, 0, 32};
inline constexpr CommandField kExtendedParameter2{9, 0, 32};
}  // namespace gfx3dprimitive_extended
namespace gfx3dstate_3d_mode {   // 3DSTATE_3D_MODE, gen110
inline constexpr uint32_t kHeader = 0x791E0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCrossSliceHashingMode{1, 0, 2};
inline constexpr uint32_t kCrossSliceHashingMode_NormalMode = 0u;
inline constexpr uint32_t kCrossSliceHashingMode_Disable = 1u;
inline constexpr uint32_t kCrossSliceHashingMode_Hashing32x32 = 3u;
inline constexpr CommandField kSubsliceHashingMode{1, 2, 2};
inline constexpr uint32_t kSubsliceHashingMode_Hashing8x8 = 0u;
inline constexpr uint32_t kSubsliceHashingMode_Hashing16x4 = 1u;
inline constexpr uint32_t kSubsliceHashingMode_Hashing8x4 = 2u;
inline constexpr uint32_t kSubsliceHashingMode_Hashing16x16 = 3u;
inline constexpr CommandField kSliceHashingTableEnable{1, 6, 1};
inline constexpr CommandField kMask{1, 16, 16};
}  // namespace gfx3dstate_3d_mode
namespace gfx3dstate_aa_line_parameters {   // 3DSTATE_AA_LINE_PARAMETERS, gen80
inline constexpr uint32_t kHeader = 0x790A0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kAaCoverageSlope{1, 0, 8};
inline constexpr CommandField kAaPointCoverageSlope{1, 8, 8};
inline constexpr CommandField kAaCoverageBias{1, 16, 8};
inline constexpr CommandField kAaPointCoverageBias{1, 24, 8};
inline constexpr CommandField kAaCoverageEndcapSlope{2, 0, 8};
inline constexpr CommandField kAaPointCoverageEndcapSlope{2, 8, 8};
inline constexpr CommandField kAaCoverageEndcapBias{2, 16, 8};
inline constexpr CommandField kAaPointCoverageEndcapBias{2, 24, 8};
}  // namespace gfx3dstate_aa_line_parameters
namespace gfx3dstate_binding_table_edit_ds {   // 3DSTATE_BINDING_TABLE_EDIT_DS, gen75
inline constexpr uint32_t kHeader = 0x78460000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 9};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBindingTableEditTarget{1, 0, 2};
inline constexpr uint32_t kBindingTableEditTarget_AllCores = 3u;
inline constexpr uint32_t kBindingTableEditTarget_Core1 = 2u;
inline constexpr uint32_t kBindingTableEditTarget_Core0 = 1u;
inline constexpr CommandField kBindingTableBlockClear{1, 16, 16};
inline constexpr CommandGroup kGroup0{2, 0, 32, 0};
inline constexpr CommandField kGroup0EntryN{0, 0, 32};
}  // namespace gfx3dstate_binding_table_edit_ds
namespace gfx3dstate_binding_table_edit_gs {   // 3DSTATE_BINDING_TABLE_EDIT_GS, gen75
inline constexpr uint32_t kHeader = 0x78440000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 9};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBindingTableEditTarget{1, 0, 2};
inline constexpr uint32_t kBindingTableEditTarget_AllCores = 3u;
inline constexpr uint32_t kBindingTableEditTarget_Core1 = 2u;
inline constexpr uint32_t kBindingTableEditTarget_Core0 = 1u;
inline constexpr CommandField kBindingTableBlockClear{1, 16, 16};
inline constexpr CommandGroup kGroup0{2, 0, 32, 0};
inline constexpr CommandField kGroup0EntryN{0, 0, 32};
}  // namespace gfx3dstate_binding_table_edit_gs
namespace gfx3dstate_binding_table_edit_hs {   // 3DSTATE_BINDING_TABLE_EDIT_HS, gen75
inline constexpr uint32_t kHeader = 0x78450000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 9};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBindingTableEditTarget{1, 0, 2};
inline constexpr uint32_t kBindingTableEditTarget_AllCores = 3u;
inline constexpr uint32_t kBindingTableEditTarget_Core1 = 2u;
inline constexpr uint32_t kBindingTableEditTarget_Core0 = 1u;
inline constexpr CommandField kBindingTableBlockClear{1, 16, 16};
inline constexpr CommandGroup kGroup0{2, 0, 32, 0};
inline constexpr CommandField kGroup0EntryN{0, 0, 32};
}  // namespace gfx3dstate_binding_table_edit_hs
namespace gfx3dstate_binding_table_edit_ps {   // 3DSTATE_BINDING_TABLE_EDIT_PS, gen75
inline constexpr uint32_t kHeader = 0x78470000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 9};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBindingTableEditTarget{1, 0, 2};
inline constexpr uint32_t kBindingTableEditTarget_AllCores = 3u;
inline constexpr uint32_t kBindingTableEditTarget_Core1 = 2u;
inline constexpr uint32_t kBindingTableEditTarget_Core0 = 1u;
inline constexpr CommandField kBindingTableBlockClear{1, 16, 16};
inline constexpr CommandGroup kGroup0{2, 0, 32, 0};
inline constexpr CommandField kGroup0EntryN{0, 0, 32};
}  // namespace gfx3dstate_binding_table_edit_ps
namespace gfx3dstate_binding_table_edit_vs {   // 3DSTATE_BINDING_TABLE_EDIT_VS, gen75
inline constexpr uint32_t kHeader = 0x78430000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 9};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBindingTableEditTarget{1, 0, 2};
inline constexpr uint32_t kBindingTableEditTarget_AllCores = 3u;
inline constexpr uint32_t kBindingTableEditTarget_Core1 = 2u;
inline constexpr uint32_t kBindingTableEditTarget_Core0 = 1u;
inline constexpr CommandField kBindingTableBlockClear{1, 16, 16};
inline constexpr CommandGroup kGroup0{2, 0, 32, 0};
inline constexpr CommandField kGroup0EntryN{0, 0, 32};
}  // namespace gfx3dstate_binding_table_edit_vs
namespace gfx3dstate_binding_table_pointers_ds {   // 3DSTATE_BINDING_TABLE_POINTERS_DS, gen70
inline constexpr uint32_t kHeader = 0x78280000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToDsBindingTable{1, 5, 11};
}  // namespace gfx3dstate_binding_table_pointers_ds
namespace gfx3dstate_binding_table_pointers_gs {   // 3DSTATE_BINDING_TABLE_POINTERS_GS, gen70
inline constexpr uint32_t kHeader = 0x78290000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToGsBindingTable{1, 5, 11};
}  // namespace gfx3dstate_binding_table_pointers_gs
namespace gfx3dstate_binding_table_pointers_hs {   // 3DSTATE_BINDING_TABLE_POINTERS_HS, gen70
inline constexpr uint32_t kHeader = 0x78270000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToHsBindingTable{1, 5, 11};
}  // namespace gfx3dstate_binding_table_pointers_hs
namespace gfx3dstate_binding_table_pointers_ps {   // 3DSTATE_BINDING_TABLE_POINTERS_PS, gen70
inline constexpr uint32_t kHeader = 0x782A0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToPsBindingTable{1, 5, 11};
}  // namespace gfx3dstate_binding_table_pointers_ps
namespace gfx3dstate_binding_table_pointers_vs {   // 3DSTATE_BINDING_TABLE_POINTERS_VS, gen70
inline constexpr uint32_t kHeader = 0x78260000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToVsBindingTable{1, 5, 11};
}  // namespace gfx3dstate_binding_table_pointers_vs
namespace gfx3dstate_binding_table_pool_alloc {   // 3DSTATE_BINDING_TABLE_POOL_ALLOC, gen80
inline constexpr uint32_t kHeader = 0x79190000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMocs{1, 0, 7};
inline constexpr CommandField kBindingTablePoolEnable{1, 11, 1};
inline constexpr CommandField kBindingTablePoolBaseAddress{1, 12, 52};
inline constexpr CommandField kBindingTablePoolBufferSize{3, 12, 20};
inline constexpr uint32_t kBindingTablePoolBufferSize_NoValidData = 0u;
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_binding_table_pool_alloc
namespace gfx3dstate_blend_state_pointers {   // 3DSTATE_BLEND_STATE_POINTERS, gen80
inline constexpr uint32_t kHeader = 0x78240000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBlendStatePointerValid{1, 0, 1};
inline constexpr CommandField kBlendStatePointer{1, 6, 26};
}  // namespace gfx3dstate_blend_state_pointers
namespace gfx3dstate_cc_state_pointers {   // 3DSTATE_CC_STATE_POINTERS, gen80
inline constexpr uint32_t kHeader = 0x780E0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kColorCalcStatePointerValid{1, 0, 1};
inline constexpr CommandField kColorCalcStatePointer{1, 6, 26};
}  // namespace gfx3dstate_cc_state_pointers
namespace gfx3dstate_chroma_key {   // 3DSTATE_CHROMA_KEY, gen60
inline constexpr uint32_t kHeader = 0x79040000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kChromakeyTableIndex{1, 30, 2};
inline constexpr CommandField kChromakeyLowValue{2, 0, 32};
inline constexpr CommandField kChromakeyHighValue{3, 0, 32};
}  // namespace gfx3dstate_chroma_key
namespace gfx3dstate_clear_params {   // 3DSTATE_CLEAR_PARAMS, gen80
inline constexpr uint32_t kHeader = 0x78040000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDepthClearValue{1, 0, 32};
inline constexpr CommandField kDepthClearValueValid{2, 0, 1};
}  // namespace gfx3dstate_clear_params
namespace gfx3dstate_clip {   // 3DSTATE_CLIP, gen80
inline constexpr uint32_t kHeader = 0x78120000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kUserClipDistanceCullTestEnableBitmask{1, 0, 8};
inline constexpr CommandField kStatisticsEnable{1, 10, 1};
inline constexpr CommandField kForceClipMode{1, 16, 1};
inline constexpr CommandField kForceUserClipDistanceClipTestEnableBitmask{1, 17, 1};
inline constexpr CommandField kEarlyCullEnable{1, 18, 1};
inline constexpr CommandField kVertexSubPixelPrecisionSelect{1, 19, 1};
inline constexpr uint32_t kVertexSubPixelPrecisionSelect_8Bit = 0u;
inline constexpr uint32_t kVertexSubPixelPrecisionSelect_4Bit = 1u;
inline constexpr CommandField kForceUserClipDistanceCullTestEnableBitmask{1, 20, 1};
inline constexpr CommandField kTriangleFanProvokingVertexSelect{2, 0, 2};
inline constexpr CommandField kLineStripListProvokingVertexSelect{2, 2, 2};
inline constexpr CommandField kTriangleStripListProvokingVertexSelect{2, 4, 2};
inline constexpr CommandField kNonPerspectiveBarycentricEnable{2, 8, 1};
inline constexpr CommandField kPerspectiveDivideDisable{2, 9, 1};
inline constexpr CommandField kClipMode{2, 13, 3};
inline constexpr uint32_t kClipMode_ClipmodeNormal = 0u;
inline constexpr uint32_t kClipMode_ClipmodeRejectAll = 3u;
inline constexpr uint32_t kClipMode_ClipmodeAcceptAll = 4u;
inline constexpr CommandField kUserClipDistanceClipTestEnableBitmask{2, 16, 8};
inline constexpr CommandField kGuardbandClipTestEnable{2, 26, 1};
inline constexpr CommandField kViewportXyClipTestEnable{2, 28, 1};
inline constexpr CommandField kApiMode{2, 30, 1};
inline constexpr uint32_t kApiMode_ApimodeOgl = 0u;
inline constexpr uint32_t kApiMode_ApimodeD3d = 1u;
inline constexpr CommandField kClipEnable{2, 31, 1};
inline constexpr CommandField kMaximumVpIndex{3, 0, 4};
inline constexpr CommandField kForceZeroRtaIndexEnable{3, 5, 1};
inline constexpr CommandField kMaximumPointWidth{3, 6, 11};
inline constexpr CommandField kMinimumPointWidth{3, 17, 11};
}  // namespace gfx3dstate_clip
namespace gfx3dstate_constant_ds {   // 3DSTATE_CONSTANT_DS, gen90
inline constexpr uint32_t kHeader = 0x781A0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMocs{0, 8, 7};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBody{1, 0, 320};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_constant_ds
namespace gfx3dstate_constant_gs {   // 3DSTATE_CONSTANT_GS, gen90
inline constexpr uint32_t kHeader = 0x78160000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMocs{0, 8, 7};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBody{1, 0, 320};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_constant_gs
namespace gfx3dstate_constant_hs {   // 3DSTATE_CONSTANT_HS, gen90
inline constexpr uint32_t kHeader = 0x78190000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMocs{0, 8, 7};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBody{1, 0, 320};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_constant_hs
namespace gfx3dstate_constant_ps {   // 3DSTATE_CONSTANT_PS, gen110
inline constexpr uint32_t kHeader = 0x78170000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMocs{0, 8, 7};
inline constexpr CommandField kDisableGatherAtSetShaderHint{0, 15, 1};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBody{1, 0, 320};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_constant_ps
namespace gfx3dstate_constant_vs {   // 3DSTATE_CONSTANT_VS, gen90
inline constexpr uint32_t kHeader = 0x78150000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kMocs{0, 8, 7};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBody{1, 0, 320};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_constant_vs
namespace gfx3dstate_cps {   // 3DSTATE_CPS, gen110
inline constexpr uint32_t kHeader = 0x78220000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 9;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMinCpSizeX{1, 0, 11};
inline constexpr CommandField kStatisticsEnable{1, 11, 1};
inline constexpr CommandField kCoarsePixelShadingMode{1, 12, 2};
inline constexpr uint32_t kCoarsePixelShadingMode_CpsModeNone = 0u;
inline constexpr uint32_t kCoarsePixelShadingMode_CpsModeConstant = 1u;
inline constexpr uint32_t kCoarsePixelShadingMode_CpsModeRadial = 2u;
inline constexpr CommandField kScaleAxis{1, 14, 1};
inline constexpr uint32_t kScaleAxis_XAxis = 0u;
inline constexpr uint32_t kScaleAxis_YAxis = 1u;
inline constexpr CommandField kMinCpSizeY{1, 16, 11};
inline constexpr CommandField kMaxCpSizeX{2, 0, 11};
inline constexpr CommandField kMaxCpSizeY{2, 16, 11};
inline constexpr CommandField kYFocal{3, 0, 16};
inline constexpr CommandField kXFocal{4, 0, 16};
inline constexpr CommandField kMY{5, 0, 32};
inline constexpr CommandField kMX{6, 0, 32};
inline constexpr CommandField kRMin{7, 0, 32};
inline constexpr CommandField kAspect{8, 0, 32};
}  // namespace gfx3dstate_cps
namespace gfx3dstate_depth_buffer {   // 3DSTATE_DEPTH_BUFFER, gen90
inline constexpr uint32_t kHeader = 0x78050000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 8;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfacePitch{1, 0, 18};
inline constexpr CommandField kSurfaceFormat{1, 18, 3};
inline constexpr uint32_t kSurfaceFormat_D32Float = 1u;
inline constexpr uint32_t kSurfaceFormat_D24UnormX8Uint = 3u;
inline constexpr uint32_t kSurfaceFormat_D16Unorm = 5u;
inline constexpr CommandField kHierarchicalDepthBufferEnable{1, 22, 1};
inline constexpr CommandField kStencilWriteEnable{1, 27, 1};
inline constexpr CommandField kDepthWriteEnable{1, 28, 1};
inline constexpr CommandField kSurfaceType{1, 29, 3};
inline constexpr uint32_t kSurfaceType_Surftype2d = 1u;
inline constexpr uint32_t kSurfaceType_SurftypeCube = 3u;
inline constexpr uint32_t kSurfaceType_SurftypeNull = 7u;
inline constexpr CommandField kSurfaceBaseAddress{2, 0, 64};
inline constexpr CommandField kLod{4, 0, 4};
inline constexpr CommandField kWidth{4, 4, 14};
inline constexpr CommandField kHeight{4, 18, 14};
inline constexpr CommandField kMocs{5, 0, 7};
inline constexpr CommandField kMinimumArrayElement{5, 10, 11};
inline constexpr CommandField kDepth{5, 21, 11};
inline constexpr CommandField kMipTailStartLod{6, 26, 4};
inline constexpr CommandField kTiledResourceMode{6, 30, 2};
inline constexpr uint32_t kTiledResourceMode_None = 0u;
inline constexpr uint32_t kTiledResourceMode_Tileyf = 1u;
inline constexpr uint32_t kTiledResourceMode_Tileys = 2u;
inline constexpr CommandField kSurfaceQpitch{7, 0, 15};
inline constexpr CommandField kRenderTargetViewExtent{7, 21, 11};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_depth_buffer
namespace gfx3dstate_drawing_rectangle {   // 3DSTATE_DRAWING_RECTANGLE, gen75
inline constexpr uint32_t kHeader = 0x79000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kCoreModeSelect{0, 14, 2};
inline constexpr uint32_t kCoreModeSelect_Legacy = 0u;
inline constexpr uint32_t kCoreModeSelect_Core0Enabled = 1u;
inline constexpr uint32_t kCoreModeSelect_Core1Enabled = 2u;
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kClippedDrawingRectangleXMin{1, 0, 16};
inline constexpr CommandField kClippedDrawingRectangleYMin{1, 16, 16};
inline constexpr CommandField kClippedDrawingRectangleXMax{2, 0, 16};
inline constexpr CommandField kClippedDrawingRectangleYMax{2, 16, 16};
inline constexpr CommandField kDrawingRectangleOriginX{3, 0, 16};
inline constexpr CommandField kDrawingRectangleOriginY{3, 16, 16};
}  // namespace gfx3dstate_drawing_rectangle
namespace gfx3dstate_ds {   // 3DSTATE_DS, gen110
inline constexpr uint32_t kHeader = 0x781D0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kKernelStartPointer{1, 6, 58};
inline constexpr CommandField kSoftwareExceptionEnable{3, 7, 1};
inline constexpr CommandField kIllegalOpcodeExceptionEnable{3, 13, 1};
inline constexpr CommandField kAccessesUav{3, 14, 1};
inline constexpr CommandField kFloatingPointMode{3, 16, 1};
inline constexpr uint32_t kFloatingPointMode_Ieee754 = 0u;
inline constexpr uint32_t kFloatingPointMode_Alternate = 1u;
inline constexpr CommandField kThreadDispatchPriority{3, 17, 1};
inline constexpr uint32_t kThreadDispatchPriority_High = 1u;
inline constexpr CommandField kBindingTableEntryCount{3, 18, 8};
inline constexpr CommandField kSamplerCount{3, 27, 3};
inline constexpr uint32_t kSamplerCount_NoSamplers = 0u;
inline constexpr uint32_t kSamplerCount_14Samplers = 1u;
inline constexpr uint32_t kSamplerCount_58Samplers = 2u;
inline constexpr uint32_t kSamplerCount_912Samplers = 3u;
inline constexpr uint32_t kSamplerCount_1316Samplers = 4u;
inline constexpr CommandField kVectorMaskEnable{3, 30, 1};
inline constexpr CommandField kPerThreadScratchSpace{4, 0, 4};
inline constexpr CommandField kScratchSpaceBasePointer{4, 10, 54};
inline constexpr CommandField kPatchUrbEntryReadOffset{6, 4, 6};
inline constexpr CommandField kPatchUrbEntryReadLength{6, 11, 7};
inline constexpr CommandField kDispatchGrfStartRegisterForUrbData{6, 20, 5};
inline constexpr CommandField kEnable{7, 0, 1};
inline constexpr CommandField kCacheDisable{7, 1, 1};
inline constexpr CommandField kComputeWCoordinateEnable{7, 2, 1};
inline constexpr CommandField kDispatchMode{7, 3, 2};
inline constexpr uint32_t kDispatchMode_Simd8SinglePatch = 1u;
inline constexpr uint32_t kDispatchMode_Simd8SingleOrDualPatch = 2u;
inline constexpr CommandField kStatisticsEnable{7, 10, 1};
inline constexpr CommandField kMaximumNumberOfThreads{7, 21, 10};
inline constexpr CommandField kUserClipDistanceCullTestEnableBitmask{8, 0, 8};
inline constexpr CommandField kUserClipDistanceClipTestEnableBitmask{8, 8, 8};
inline constexpr CommandField kVertexUrbEntryOutputLength{8, 16, 5};
inline constexpr CommandField kVertexUrbEntryOutputReadOffset{8, 21, 6};
inline constexpr CommandField kDualPatchKernelStartPointer{9, 6, 58};
}  // namespace gfx3dstate_ds
namespace gfx3dstate_gather_constant_ds {   // 3DSTATE_GATHER_CONSTANT_DS, gen90
inline constexpr uint32_t kHeader = 0x78370000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kUpdateGatherTableOnly{1, 1, 1};
inline constexpr uint32_t kUpdateGatherTableOnly_CommitGather = 0u;
inline constexpr uint32_t kUpdateGatherTableOnly_NonCommitGather = 1u;
inline constexpr CommandField kConstantBufferBindingTableBlock{1, 12, 4};
inline constexpr CommandField kConstantBufferValid{1, 16, 16};
inline constexpr CommandField kOnDieTable{2, 3, 1};
inline constexpr uint32_t kOnDieTable_Load = 0u;
inline constexpr uint32_t kOnDieTable_Read = 1u;
inline constexpr CommandField kConstantBufferDx9GenerateStall{2, 5, 1};
inline constexpr CommandField kGatherBufferOffset{2, 6, 17};
inline constexpr CommandGroup kGroup0{3, 0, 32, 0};
inline constexpr CommandField kGroup0Entry0{0, 0, 16};
inline constexpr CommandField kGroup0Entry1{0, 16, 16};
}  // namespace gfx3dstate_gather_constant_ds
namespace gfx3dstate_gather_constant_gs {   // 3DSTATE_GATHER_CONSTANT_GS, gen90
inline constexpr uint32_t kHeader = 0x78350000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kUpdateGatherTableOnly{1, 1, 1};
inline constexpr uint32_t kUpdateGatherTableOnly_CommitGather = 0u;
inline constexpr uint32_t kUpdateGatherTableOnly_NonCommitGather = 1u;
inline constexpr CommandField kConstantBufferBindingTableBlock{1, 12, 4};
inline constexpr CommandField kConstantBufferValid{1, 16, 16};
inline constexpr CommandField kOnDieTable{2, 3, 1};
inline constexpr uint32_t kOnDieTable_Load = 0u;
inline constexpr uint32_t kOnDieTable_Read = 1u;
inline constexpr CommandField kConstantBufferDx9GenerateStall{2, 5, 1};
inline constexpr CommandField kGatherBufferOffset{2, 6, 17};
inline constexpr CommandGroup kGroup0{3, 0, 32, 0};
inline constexpr CommandField kGroup0Entry0{0, 0, 16};
inline constexpr CommandField kGroup0Entry1{0, 16, 16};
}  // namespace gfx3dstate_gather_constant_gs
namespace gfx3dstate_gather_constant_hs {   // 3DSTATE_GATHER_CONSTANT_HS, gen90
inline constexpr uint32_t kHeader = 0x78360000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kUpdateGatherTableOnly{1, 1, 1};
inline constexpr uint32_t kUpdateGatherTableOnly_CommitGather = 0u;
inline constexpr uint32_t kUpdateGatherTableOnly_NonCommitGather = 1u;
inline constexpr CommandField kConstantBufferBindingTableBlock{1, 12, 4};
inline constexpr CommandField kConstantBufferValid{1, 16, 16};
inline constexpr CommandField kOnDieTable{2, 3, 1};
inline constexpr uint32_t kOnDieTable_Load = 0u;
inline constexpr uint32_t kOnDieTable_Read = 1u;
inline constexpr CommandField kConstantBufferDx9GenerateStall{2, 5, 1};
inline constexpr CommandField kGatherBufferOffset{2, 6, 17};
inline constexpr CommandGroup kGroup0{3, 0, 32, 0};
inline constexpr CommandField kGroup0Entry0{0, 0, 16};
inline constexpr CommandField kGroup0Entry1{0, 16, 16};
}  // namespace gfx3dstate_gather_constant_hs
namespace gfx3dstate_gather_constant_ps {   // 3DSTATE_GATHER_CONSTANT_PS, gen90
inline constexpr uint32_t kHeader = 0x78380000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDx9OnDieRegisterReadEnable{1, 0, 1};
inline constexpr CommandField kUpdateGatherTableOnly{1, 1, 1};
inline constexpr uint32_t kUpdateGatherTableOnly_CommitGather = 0u;
inline constexpr uint32_t kUpdateGatherTableOnly_NonCommitGather = 1u;
inline constexpr CommandField kConstantBufferBindingTableBlock{1, 12, 4};
inline constexpr CommandField kConstantBufferValid{1, 16, 16};
inline constexpr CommandField kOnDieTable{2, 3, 1};
inline constexpr uint32_t kOnDieTable_Load = 0u;
inline constexpr uint32_t kOnDieTable_Read = 1u;
inline constexpr CommandField kConstantBufferDx9Enable{2, 4, 1};
inline constexpr CommandField kConstantBufferDx9GenerateStall{2, 5, 1};
inline constexpr CommandField kGatherBufferOffset{2, 6, 17};
inline constexpr CommandGroup kGroup0{3, 0, 32, 0};
inline constexpr CommandField kGroup0Entry0{0, 0, 16};
inline constexpr CommandField kGroup0Entry1{0, 16, 16};
}  // namespace gfx3dstate_gather_constant_ps
namespace gfx3dstate_gather_constant_vs {   // 3DSTATE_GATHER_CONSTANT_VS, gen90
inline constexpr uint32_t kHeader = 0x78340000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDx9OnDieRegisterReadEnable{1, 0, 1};
inline constexpr CommandField kUpdateGatherTableOnly{1, 1, 1};
inline constexpr uint32_t kUpdateGatherTableOnly_CommitGather = 0u;
inline constexpr uint32_t kUpdateGatherTableOnly_NonCommitGather = 1u;
inline constexpr CommandField kConstantBufferBindingTableBlock{1, 12, 4};
inline constexpr CommandField kConstantBufferValid{1, 16, 16};
inline constexpr CommandField kOnDieTable{2, 3, 1};
inline constexpr uint32_t kOnDieTable_Load = 0u;
inline constexpr uint32_t kOnDieTable_Read = 1u;
inline constexpr CommandField kConstantBufferDx9Enable{2, 4, 1};
inline constexpr CommandField kConstantBufferDx9GenerateStall{2, 5, 1};
inline constexpr CommandField kGatherBufferOffset{2, 6, 17};
inline constexpr CommandGroup kGroup0{3, 0, 32, 0};
inline constexpr CommandField kGroup0Entry0{0, 0, 16};
inline constexpr CommandField kGroup0Entry1{0, 16, 16};
}  // namespace gfx3dstate_gather_constant_vs
namespace gfx3dstate_gather_pool_alloc {   // 3DSTATE_GATHER_POOL_ALLOC, gen80
inline constexpr uint32_t kHeader = 0x791A0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMocs{1, 0, 7};
inline constexpr CommandField kGatherPoolEnable{1, 11, 1};
inline constexpr CommandField kGatherPoolBaseAddress{1, 12, 52};
inline constexpr CommandField kGatherPoolBufferSize{3, 12, 20};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_gather_pool_alloc
namespace gfx3dstate_gs {   // 3DSTATE_GS, gen110
inline constexpr uint32_t kHeader = 0x78110000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kKernelStartPointer{1, 6, 58};
inline constexpr CommandField kExpectedVertexCount{3, 0, 6};
inline constexpr CommandField kSoftwareExceptionEnable{3, 7, 1};
inline constexpr CommandField kMaskStackExceptionEnable{3, 11, 1};
inline constexpr CommandField kAccessesUav{3, 12, 1};
inline constexpr CommandField kIllegalOpcodeExceptionEnable{3, 13, 1};
inline constexpr CommandField kFloatingPointMode{3, 16, 1};
inline constexpr uint32_t kFloatingPointMode_Ieee754 = 0u;
inline constexpr uint32_t kFloatingPointMode_Alternate = 1u;
inline constexpr CommandField kThreadDispatchPriority{3, 17, 1};
inline constexpr uint32_t kThreadDispatchPriority_High = 1u;
inline constexpr CommandField kBindingTableEntryCount{3, 18, 8};
inline constexpr CommandField kSamplerCount{3, 27, 3};
inline constexpr uint32_t kSamplerCount_NoSamplers = 0u;
inline constexpr uint32_t kSamplerCount_14Samplers = 1u;
inline constexpr uint32_t kSamplerCount_58Samplers = 2u;
inline constexpr uint32_t kSamplerCount_912Samplers = 3u;
inline constexpr uint32_t kSamplerCount_1316Samplers = 4u;
inline constexpr CommandField kVectorMaskEnable{3, 30, 1};
inline constexpr CommandField kSingleProgramFlow{3, 31, 1};
inline constexpr CommandField kPerThreadScratchSpace{4, 0, 4};
inline constexpr CommandField kScratchSpaceBasePointer{4, 10, 54};
inline constexpr CommandField kDispatchGrfStartRegisterForUrbData{6, 0, 4};
inline constexpr CommandField kVertexUrbEntryReadOffset{6, 4, 6};
inline constexpr CommandField kIncludeVertexHandles{6, 10, 1};
inline constexpr CommandField kVertexUrbEntryReadLength{6, 11, 6};
inline constexpr CommandField kOutputTopology{6, 17, 6};
inline constexpr CommandField kOutputVertexSize{6, 23, 6};
inline constexpr CommandField kDispatchGrfStartRegisterForUrbData54{6, 29, 2};
inline constexpr CommandField kEnable{7, 0, 1};
inline constexpr CommandField kDiscardAdjacency{7, 1, 1};
inline constexpr CommandField kReorderMode{7, 2, 1};
inline constexpr uint32_t kReorderMode_Leading = 0u;
inline constexpr uint32_t kReorderMode_Trailing = 1u;
inline constexpr CommandField kHint{7, 3, 1};
inline constexpr CommandField kIncludePrimitiveId{7, 4, 1};
inline constexpr CommandField kInvocationsIncrementValue{7, 5, 5};
inline constexpr CommandField kStatisticsEnable{7, 10, 1};
inline constexpr CommandField kDispatchMode{7, 11, 2};
inline constexpr uint32_t kDispatchMode_Simd8 = 3u;
inline constexpr CommandField kDefaultStreamId{7, 13, 2};
inline constexpr CommandField kInstanceControl{7, 15, 5};
inline constexpr CommandField kControlDataHeaderSize{7, 20, 4};
inline constexpr CommandField kMaximumNumberOfThreads{8, 0, 9};
inline constexpr CommandField kStaticOutputVertexCount{8, 16, 11};
inline constexpr CommandField kStaticOutput{8, 30, 1};
inline constexpr CommandField kControlDataFormat{8, 31, 1};
inline constexpr uint32_t kControlDataFormat_Cut = 0u;
inline constexpr uint32_t kControlDataFormat_Sid = 1u;
inline constexpr CommandField kUserClipDistanceCullTestEnableBitmask{9, 0, 8};
inline constexpr CommandField kUserClipDistanceClipTestEnableBitmask{9, 8, 8};
inline constexpr CommandField kVertexUrbEntryOutputLength{9, 16, 5};
inline constexpr CommandField kVertexUrbEntryOutputReadOffset{9, 21, 6};
}  // namespace gfx3dstate_gs
namespace gfx3dstate_hier_depth_buffer {   // 3DSTATE_HIER_DEPTH_BUFFER, gen80
inline constexpr uint32_t kHeader = 0x78070000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfacePitch{1, 0, 17};
inline constexpr CommandField kMocs{1, 25, 7};
inline constexpr CommandField kSurfaceBaseAddress{2, 0, 64};
inline constexpr CommandField kSurfaceQpitch{4, 0, 15};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_hier_depth_buffer
namespace gfx3dstate_hs {   // 3DSTATE_HS, gen110
inline constexpr uint32_t kHeader = 0x781B0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 9;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSoftwareExceptionEnable{1, 12, 1};
inline constexpr CommandField kIllegalOpcodeExceptionEnable{1, 13, 1};
inline constexpr CommandField kFloatingPointMode{1, 16, 1};
inline constexpr uint32_t kFloatingPointMode_Ieee754 = 0u;
inline constexpr uint32_t kFloatingPointMode_Alternate = 1u;
inline constexpr CommandField kThreadDispatchPriority{1, 17, 1};
inline constexpr uint32_t kThreadDispatchPriority_High = 1u;
inline constexpr CommandField kBindingTableEntryCount{1, 18, 8};
inline constexpr CommandField kSamplerCount{1, 27, 3};
inline constexpr uint32_t kSamplerCount_NoSamplers = 0u;
inline constexpr uint32_t kSamplerCount_14Samplers = 1u;
inline constexpr uint32_t kSamplerCount_58Samplers = 2u;
inline constexpr uint32_t kSamplerCount_912Samplers = 3u;
inline constexpr uint32_t kSamplerCount_1316Samplers = 4u;
inline constexpr CommandField kInstanceCount{2, 0, 4};
inline constexpr CommandField kMaximumNumberOfThreads{2, 8, 9};
inline constexpr CommandField kStatisticsEnable{2, 29, 1};
inline constexpr CommandField kEnable{2, 31, 1};
inline constexpr CommandField kKernelStartPointer{3, 6, 58};
inline constexpr CommandField kPerThreadScratchSpace{5, 0, 4};
inline constexpr CommandField kScratchSpaceBasePointer{5, 10, 54};
inline constexpr CommandField kIncludePrimitiveId{7, 0, 1};
inline constexpr CommandField kVertexUrbEntryReadOffset{7, 4, 6};
inline constexpr CommandField kVertexUrbEntryReadLength{7, 11, 6};
inline constexpr CommandField kDispatchMode{7, 17, 2};
inline constexpr uint32_t kDispatchMode_SinglePatch = 0u;
inline constexpr uint32_t kDispatchMode_8Patch = 2u;
inline constexpr CommandField kDispatchGrfStartRegisterForUrbData{7, 19, 5};
inline constexpr CommandField kIncludeVertexHandles{7, 24, 1};
inline constexpr CommandField kAccessesUav{7, 25, 1};
inline constexpr CommandField kVectorMaskEnable{7, 26, 1};
inline constexpr CommandField kSingleProgramFlow{7, 27, 1};
inline constexpr CommandField kDispatchGrfStartRegisterForUrbData5{7, 28, 1};
}  // namespace gfx3dstate_hs
namespace gfx3dstate_index_buffer {   // 3DSTATE_INDEX_BUFFER, gen80
inline constexpr uint32_t kHeader = 0x780A0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMocs{1, 0, 7};
inline constexpr CommandField kIndexFormat{1, 8, 2};
inline constexpr uint32_t kIndexFormat_Byte = 0u;
inline constexpr uint32_t kIndexFormat_Word = 1u;
inline constexpr uint32_t kIndexFormat_Dword = 2u;
inline constexpr CommandField kBufferStartingAddress{2, 0, 64};
inline constexpr CommandField kBufferSize{4, 0, 32};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_index_buffer
namespace gfx3dstate_line_stipple {   // 3DSTATE_LINE_STIPPLE, gen70
inline constexpr uint32_t kHeader = 0x79080000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kLineStipplePattern{1, 0, 16};
inline constexpr CommandField kCurrentStippleIndex{1, 16, 4};
inline constexpr CommandField kCurrentRepeatCounter{1, 21, 9};
inline constexpr CommandField kModifyEnable{1, 31, 1};
inline constexpr CommandField kLineStippleRepeatCount{2, 0, 9};
inline constexpr CommandField kLineStippleInverseRepeatCount{2, 15, 17};
}  // namespace gfx3dstate_line_stipple
namespace gfx3dstate_monofilter_size {   // 3DSTATE_MONOFILTER_SIZE, gen60
inline constexpr uint32_t kHeader = 0x79110000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMonochromeFilterHeight{1, 0, 3};
inline constexpr CommandField kMonochromeFilterWidth{1, 3, 3};
}  // namespace gfx3dstate_monofilter_size
namespace gfx3dstate_multisample {   // 3DSTATE_MULTISAMPLE, gen80
inline constexpr uint32_t kHeader = 0x780D0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kNumberOfMultisamples{1, 1, 3};
inline constexpr CommandField kPixelLocation{1, 4, 1};
inline constexpr uint32_t kPixelLocation_Center = 0u;
inline constexpr uint32_t kPixelLocation_UlCorner = 1u;
inline constexpr CommandField kPixelPositionOffsetEnable{1, 5, 1};
}  // namespace gfx3dstate_multisample
namespace gfx3dstate_poly_stipple_offset {   // 3DSTATE_POLY_STIPPLE_OFFSET, gen40
inline constexpr uint32_t kHeader = 0x79060000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPolygonStippleYOffset{1, 0, 5};
inline constexpr CommandField kPolygonStippleXOffset{1, 8, 5};
}  // namespace gfx3dstate_poly_stipple_offset
namespace gfx3dstate_poly_stipple_pattern {   // 3DSTATE_POLY_STIPPLE_PATTERN, gen40
inline constexpr uint32_t kHeader = 0x79070000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 33;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 32, 32};
inline constexpr CommandField kGroup0PatternRow{0, 0, 32};
}  // namespace gfx3dstate_poly_stipple_pattern
namespace gfx3dstate_ps {   // 3DSTATE_PS, gen110
inline constexpr uint32_t kHeader = 0x78200000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 12;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kKernelStartPointer0{1, 6, 58};
inline constexpr CommandField kSoftwareExceptionEnable{3, 7, 1};
inline constexpr CommandField kMaskStackExceptionEnable{3, 11, 1};
inline constexpr CommandField kIllegalOpcodeExceptionEnable{3, 13, 1};
inline constexpr CommandField kRoundingMode{3, 14, 2};
inline constexpr uint32_t kRoundingMode_Rtne = 0u;
inline constexpr uint32_t kRoundingMode_Ru = 1u;
inline constexpr uint32_t kRoundingMode_Rd = 2u;
inline constexpr uint32_t kRoundingMode_Rtz = 3u;
inline constexpr CommandField kFloatingPointMode{3, 16, 1};
inline constexpr uint32_t kFloatingPointMode_Ieee754 = 0u;
inline constexpr uint32_t kFloatingPointMode_Alternate = 1u;
inline constexpr CommandField kThreadDispatchPriority{3, 17, 1};
inline constexpr uint32_t kThreadDispatchPriority_High = 1u;
inline constexpr CommandField kBindingTableEntryCount{3, 18, 8};
inline constexpr CommandField kSinglePrecisionDenormalMode{3, 26, 1};
inline constexpr uint32_t kSinglePrecisionDenormalMode_FlushedToZero = 0u;
inline constexpr uint32_t kSinglePrecisionDenormalMode_Retained = 1u;
inline constexpr CommandField kSamplerCount{3, 27, 3};
inline constexpr uint32_t kSamplerCount_NoSamplers = 0u;
inline constexpr uint32_t kSamplerCount_14Samplers = 1u;
inline constexpr uint32_t kSamplerCount_58Samplers = 2u;
inline constexpr uint32_t kSamplerCount_912Samplers = 3u;
inline constexpr uint32_t kSamplerCount_1316Samplers = 4u;
inline constexpr CommandField kVectorMaskEnable{3, 30, 1};
inline constexpr CommandField kSingleProgramFlow{3, 31, 1};
inline constexpr CommandField kPerThreadScratchSpace{4, 0, 4};
inline constexpr CommandField kScratchSpaceBasePointer{4, 10, 54};
inline constexpr CommandField k8PixelDispatchEnable{6, 0, 1};
inline constexpr CommandField k16PixelDispatchEnable{6, 1, 1};
inline constexpr CommandField k32PixelDispatchEnable{6, 2, 1};
inline constexpr CommandField kPositionXyOffsetSelect{6, 3, 2};
inline constexpr uint32_t kPositionXyOffsetSelect_PosoffsetNone = 0u;
inline constexpr uint32_t kPositionXyOffsetSelect_PosoffsetCentroid = 2u;
inline constexpr uint32_t kPositionXyOffsetSelect_PosoffsetSample = 3u;
inline constexpr CommandField kRenderTargetResolveType{6, 6, 2};
inline constexpr uint32_t kRenderTargetResolveType_ResolveDisabled = 0u;
inline constexpr uint32_t kRenderTargetResolveType_ResolvePartial = 1u;
inline constexpr uint32_t kRenderTargetResolveType_FastClear0 = 2u;
inline constexpr uint32_t kRenderTargetResolveType_ResolveFull = 3u;
inline constexpr CommandField kRenderTargetFastClearEnable{6, 8, 1};
inline constexpr CommandField kPushConstantEnable{6, 11, 1};
inline constexpr CommandField kMaximumNumberOfThreadsPerPsd{6, 23, 9};
inline constexpr CommandField kDispatchGrfStartRegisterForConstantSetupData2{7, 0, 7};
inline constexpr CommandField kDispatchGrfStartRegisterForConstantSetupData1{7, 8, 7};
inline constexpr CommandField kDispatchGrfStartRegisterForConstantSetupData0{7, 16, 7};
inline constexpr CommandField kKernelStartPointer1{8, 6, 58};
inline constexpr CommandField kKernelStartPointer2{10, 6, 58};
}  // namespace gfx3dstate_ps
namespace gfx3dstate_ps_blend {   // 3DSTATE_PS_BLEND, gen90
inline constexpr uint32_t kHeader = 0x784D0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndependentAlphaBlendEnable{1, 7, 1};
inline constexpr CommandField kAlphaTestEnable{1, 8, 1};
inline constexpr CommandField kDestinationBlendFactor{1, 9, 5};
inline constexpr CommandField kSourceBlendFactor{1, 14, 5};
inline constexpr CommandField kDestinationAlphaBlendFactor{1, 19, 5};
inline constexpr CommandField kSourceAlphaBlendFactor{1, 24, 5};
inline constexpr CommandField kColorBufferBlendEnable{1, 29, 1};
inline constexpr CommandField kHasWriteableRt{1, 30, 1};
inline constexpr CommandField kAlphaToCoverageEnable{1, 31, 1};
}  // namespace gfx3dstate_ps_blend
namespace gfx3dstate_ps_extra {   // 3DSTATE_PS_EXTRA, gen110
inline constexpr uint32_t kHeader = 0x784F0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInputCoverageMaskState{1, 0, 2};
inline constexpr uint32_t kInputCoverageMaskState_None = 0u;
inline constexpr uint32_t kInputCoverageMaskState_Normal = 1u;
inline constexpr uint32_t kInputCoverageMaskState_InnerConservative = 2u;
inline constexpr uint32_t kInputCoverageMaskState_DepthCoverage = 3u;
inline constexpr CommandField kPixelShaderHasUav{1, 2, 1};
inline constexpr CommandField kPixelShaderPullsBary{1, 3, 1};
inline constexpr CommandField kPixelShaderIsPerCoarsePixel{1, 4, 1};
inline constexpr CommandField kPixelShaderComputesStencil{1, 5, 1};
inline constexpr CommandField kPixelShaderIsPerSample{1, 6, 1};
inline constexpr CommandField kPixelShaderDisablesAlphaToCoverage{1, 7, 1};
inline constexpr CommandField kAttributeEnable{1, 8, 1};
inline constexpr CommandField kSimplePsHint{1, 9, 1};
inline constexpr CommandField kPixelShaderRequiresSubpixelSampleOffsets{1, 18, 1};
inline constexpr CommandField kPixelShaderRequiresNonPerspectiveBaryPlaneCoefficients{1, 19, 1};
inline constexpr CommandField kPixelShaderRequiresPerspectiveBaryPlaneCoefficients{1, 20, 1};
inline constexpr CommandField kPixelShaderRequiresSourceDepthAndOrWPlaneCoefficients{1, 21, 1};
inline constexpr CommandField kPixelShaderRequiresRequestedCoarsePixelShadingSize{1, 22, 1};
inline constexpr CommandField kPixelShaderUsesSourceW{1, 23, 1};
inline constexpr CommandField kPixelShaderUsesSourceDepth{1, 24, 1};
inline constexpr CommandField kForceComputedDepth{1, 25, 1};
inline constexpr CommandField kPixelShaderComputedDepthMode{1, 26, 2};
inline constexpr uint32_t kPixelShaderComputedDepthMode_PscdepthOff = 0u;
inline constexpr uint32_t kPixelShaderComputedDepthMode_PscdepthOn = 1u;
inline constexpr uint32_t kPixelShaderComputedDepthMode_PscdepthOnGe = 2u;
inline constexpr uint32_t kPixelShaderComputedDepthMode_PscdepthOnLe = 3u;
inline constexpr CommandField kPixelShaderKillsPixel{1, 28, 1};
inline constexpr CommandField kOmaskPresentToRenderTarget{1, 29, 1};
inline constexpr CommandField kPixelShaderDoesNotWriteToRt{1, 30, 1};
inline constexpr CommandField kPixelShaderValid{1, 31, 1};
}  // namespace gfx3dstate_ps_extra
namespace gfx3dstate_push_constant_alloc_ds {   // 3DSTATE_PUSH_CONSTANT_ALLOC_DS, gen75
inline constexpr uint32_t kHeader = 0x79140000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBufferSize{1, 0, 6};
inline constexpr CommandField kConstantBufferOffset{1, 16, 5};
}  // namespace gfx3dstate_push_constant_alloc_ds
namespace gfx3dstate_push_constant_alloc_gs {   // 3DSTATE_PUSH_CONSTANT_ALLOC_GS, gen75
inline constexpr uint32_t kHeader = 0x79150000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBufferSize{1, 0, 6};
inline constexpr CommandField kConstantBufferOffset{1, 16, 5};
}  // namespace gfx3dstate_push_constant_alloc_gs
namespace gfx3dstate_push_constant_alloc_hs {   // 3DSTATE_PUSH_CONSTANT_ALLOC_HS, gen75
inline constexpr uint32_t kHeader = 0x79130000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBufferSize{1, 0, 6};
inline constexpr CommandField kConstantBufferOffset{1, 16, 5};
}  // namespace gfx3dstate_push_constant_alloc_hs
namespace gfx3dstate_push_constant_alloc_ps {   // 3DSTATE_PUSH_CONSTANT_ALLOC_PS, gen75
inline constexpr uint32_t kHeader = 0x79160000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBufferSize{1, 0, 6};
inline constexpr CommandField kConstantBufferOffset{1, 16, 5};
}  // namespace gfx3dstate_push_constant_alloc_ps
namespace gfx3dstate_push_constant_alloc_vs {   // 3DSTATE_PUSH_CONSTANT_ALLOC_VS, gen75
inline constexpr uint32_t kHeader = 0x79120000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kConstantBufferSize{1, 0, 6};
inline constexpr CommandField kConstantBufferOffset{1, 16, 5};
}  // namespace gfx3dstate_push_constant_alloc_vs
namespace gfx3dstate_raster {   // 3DSTATE_RASTER, gen90
inline constexpr uint32_t kHeader = 0x78500000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kViewportZNearClipTestEnable{1, 0, 1};
inline constexpr CommandField kScissorRectangleEnable{1, 1, 1};
inline constexpr CommandField kAntialiasingEnable{1, 2, 1};
inline constexpr CommandField kBackFaceFillMode{1, 3, 2};
inline constexpr uint32_t kBackFaceFillMode_Solid = 0u;
inline constexpr uint32_t kBackFaceFillMode_Wireframe = 1u;
inline constexpr uint32_t kBackFaceFillMode_Point = 2u;
inline constexpr CommandField kFrontFaceFillMode{1, 5, 2};
inline constexpr uint32_t kFrontFaceFillMode_Solid = 0u;
inline constexpr uint32_t kFrontFaceFillMode_Wireframe = 1u;
inline constexpr uint32_t kFrontFaceFillMode_Point = 2u;
inline constexpr CommandField kGlobalDepthOffsetEnablePoint{1, 7, 1};
inline constexpr CommandField kGlobalDepthOffsetEnableWireframe{1, 8, 1};
inline constexpr CommandField kGlobalDepthOffsetEnableSolid{1, 9, 1};
inline constexpr CommandField kDxMultisampleRasterizationMode{1, 10, 2};
inline constexpr uint32_t kDxMultisampleRasterizationMode_MsrastmodeOffPixel = 0u;
inline constexpr uint32_t kDxMultisampleRasterizationMode_MsrastmodeOffPattern = 1u;
inline constexpr uint32_t kDxMultisampleRasterizationMode_MsrastmodeOnPixel = 2u;
inline constexpr uint32_t kDxMultisampleRasterizationMode_MsrastmodeOnPattern = 3u;
inline constexpr CommandField kDxMultisampleRasterizationEnable{1, 12, 1};
inline constexpr CommandField kSmoothPointEnable{1, 13, 1};
inline constexpr CommandField kForceMultisampling{1, 14, 1};
inline constexpr CommandField kCullMode{1, 16, 2};
inline constexpr uint32_t kCullMode_Both = 0u;
inline constexpr uint32_t kCullMode_None = 1u;
inline constexpr uint32_t kCullMode_Front = 2u;
inline constexpr uint32_t kCullMode_Back = 3u;
inline constexpr CommandField kForcedSampleCount{1, 18, 3};
inline constexpr uint32_t kForcedSampleCount_Numrastsamples0 = 0u;
inline constexpr uint32_t kForcedSampleCount_Numrastsamples1 = 1u;
inline constexpr uint32_t kForcedSampleCount_Numrastsamples2 = 2u;
inline constexpr uint32_t kForcedSampleCount_Numrastsamples4 = 3u;
inline constexpr uint32_t kForcedSampleCount_Numrastsamples8 = 4u;
inline constexpr uint32_t kForcedSampleCount_Numrastsamples16 = 5u;
inline constexpr CommandField kFrontWinding{1, 21, 1};
inline constexpr uint32_t kFrontWinding_Clockwise = 0u;
inline constexpr uint32_t kFrontWinding_CounterClockwise = 1u;
inline constexpr CommandField kApiMode{1, 22, 2};
inline constexpr uint32_t kApiMode_Dx9Ogl = 0u;
inline constexpr uint32_t kApiMode_Dx100 = 1u;
inline constexpr uint32_t kApiMode_Dx101 = 2u;
inline constexpr CommandField kConservativeRasterizationEnable{1, 24, 1};
inline constexpr CommandField kViewportZFarClipTestEnable{1, 26, 1};
inline constexpr CommandField kGlobalDepthOffsetConstant{2, 0, 32};
inline constexpr CommandField kGlobalDepthOffsetScale{3, 0, 32};
inline constexpr CommandField kGlobalDepthOffsetClamp{4, 0, 32};
}  // namespace gfx3dstate_raster
namespace gfx3dstate_rs_constant_pointer {   // 3DSTATE_RS_CONSTANT_POINTER, gen90
inline constexpr uint32_t kHeader = 0x78540000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kOperationLoadOrStore{1, 12, 1};
inline constexpr uint32_t kOperationLoadOrStore_Store = 0u;
inline constexpr uint32_t kOperationLoadOrStore_Load = 1u;
inline constexpr CommandField kShaderSelect{1, 28, 3};
inline constexpr uint32_t kShaderSelect_Vs = 0u;
inline constexpr uint32_t kShaderSelect_Ps = 4u;
inline constexpr CommandField kGlobalConstantBufferAddress{2, 6, 26};
inline constexpr CommandField kGlobalConstantBufferAddressHigh{3, 0, 32};
}  // namespace gfx3dstate_rs_constant_pointer
namespace gfx3dstate_sampler_palette_load0 {   // 3DSTATE_SAMPLER_PALETTE_LOAD0, gen60
inline constexpr uint32_t kHeader = 0x79020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 32, 0};
inline constexpr CommandField kGroup0Entry{0, 0, 32};
}  // namespace gfx3dstate_sampler_palette_load0
namespace gfx3dstate_sampler_palette_load1 {   // 3DSTATE_SAMPLER_PALETTE_LOAD1, gen60
inline constexpr uint32_t kHeader = 0x790C0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 32, 0};
inline constexpr CommandField kGroup0PaletteAlpha0N1{0, 24, 8};
inline constexpr CommandField kGroup0PaletteRed0N1{0, 16, 8};
inline constexpr CommandField kGroup0PaletteGreen0N1{0, 8, 8};
inline constexpr CommandField kGroup0PaletteBlue0N1{0, 0, 8};
}  // namespace gfx3dstate_sampler_palette_load1
namespace gfx3dstate_sampler_state_pointers_ds {   // 3DSTATE_SAMPLER_STATE_POINTERS_DS, gen70
inline constexpr uint32_t kHeader = 0x782D0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToDsSamplerState{1, 5, 27};
}  // namespace gfx3dstate_sampler_state_pointers_ds
namespace gfx3dstate_sampler_state_pointers_gs {   // 3DSTATE_SAMPLER_STATE_POINTERS_GS, gen70
inline constexpr uint32_t kHeader = 0x782E0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToGsSamplerState{1, 5, 27};
}  // namespace gfx3dstate_sampler_state_pointers_gs
namespace gfx3dstate_sampler_state_pointers_hs {   // 3DSTATE_SAMPLER_STATE_POINTERS_HS, gen70
inline constexpr uint32_t kHeader = 0x782C0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToHsSamplerState{1, 5, 27};
}  // namespace gfx3dstate_sampler_state_pointers_hs
namespace gfx3dstate_sampler_state_pointers_ps {   // 3DSTATE_SAMPLER_STATE_POINTERS_PS, gen70
inline constexpr uint32_t kHeader = 0x782F0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToPsSamplerState{1, 5, 27};
}  // namespace gfx3dstate_sampler_state_pointers_ps
namespace gfx3dstate_sampler_state_pointers_vs {   // 3DSTATE_SAMPLER_STATE_POINTERS_VS, gen70
inline constexpr uint32_t kHeader = 0x782B0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPointerToVsSamplerState{1, 5, 27};
}  // namespace gfx3dstate_sampler_state_pointers_vs
namespace gfx3dstate_sample_mask {   // 3DSTATE_SAMPLE_MASK, gen80
inline constexpr uint32_t kHeader = 0x78180000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSampleMask{1, 0, 16};
}  // namespace gfx3dstate_sample_mask
namespace gfx3dstate_sample_pattern {   // 3DSTATE_SAMPLE_PATTERN, gen90
inline constexpr uint32_t kHeader = 0x791C0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 9;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField k16xSample0YOffset{1, 0, 4};
inline constexpr CommandField k16xSample0XOffset{1, 4, 4};
inline constexpr CommandField k16xSample1YOffset{1, 8, 4};
inline constexpr CommandField k16xSample1XOffset{1, 12, 4};
inline constexpr CommandField k16xSample2YOffset{1, 16, 4};
inline constexpr CommandField k16xSample2XOffset{1, 20, 4};
inline constexpr CommandField k16xSample3YOffset{1, 24, 4};
inline constexpr CommandField k16xSample3XOffset{1, 28, 4};
inline constexpr CommandField k16xSample4YOffset{2, 0, 4};
inline constexpr CommandField k16xSample4XOffset{2, 4, 4};
inline constexpr CommandField k16xSample5YOffset{2, 8, 4};
inline constexpr CommandField k16xSample5XOffset{2, 12, 4};
inline constexpr CommandField k16xSample6YOffset{2, 16, 4};
inline constexpr CommandField k16xSample6XOffset{2, 20, 4};
inline constexpr CommandField k16xSample7YOffset{2, 24, 4};
inline constexpr CommandField k16xSample7XOffset{2, 28, 4};
inline constexpr CommandField k16xSample8YOffset{3, 0, 4};
inline constexpr CommandField k16xSample8XOffset{3, 4, 4};
inline constexpr CommandField k16xSample9YOffset{3, 8, 4};
inline constexpr CommandField k16xSample9XOffset{3, 12, 4};
inline constexpr CommandField k16xSample10YOffset{3, 16, 4};
inline constexpr CommandField k16xSample10XOffset{3, 20, 4};
inline constexpr CommandField k16xSample11YOffset{3, 24, 4};
inline constexpr CommandField k16xSample11XOffset{3, 28, 4};
inline constexpr CommandField k16xSample12YOffset{4, 0, 4};
inline constexpr CommandField k16xSample12XOffset{4, 4, 4};
inline constexpr CommandField k16xSample13YOffset{4, 8, 4};
inline constexpr CommandField k16xSample13XOffset{4, 12, 4};
inline constexpr CommandField k16xSample14YOffset{4, 16, 4};
inline constexpr CommandField k16xSample14XOffset{4, 20, 4};
inline constexpr CommandField k16xSample15YOffset{4, 24, 4};
inline constexpr CommandField k16xSample15XOffset{4, 28, 4};
inline constexpr CommandField k8xSample4YOffset{5, 0, 4};
inline constexpr CommandField k8xSample4XOffset{5, 4, 4};
inline constexpr CommandField k8xSample5YOffset{5, 8, 4};
inline constexpr CommandField k8xSample5XOffset{5, 12, 4};
inline constexpr CommandField k8xSample6YOffset{5, 16, 4};
inline constexpr CommandField k8xSample6XOffset{5, 20, 4};
inline constexpr CommandField k8xSample7YOffset{5, 24, 4};
inline constexpr CommandField k8xSample7XOffset{5, 28, 4};
inline constexpr CommandField k8xSample0YOffset{6, 0, 4};
inline constexpr CommandField k8xSample0XOffset{6, 4, 4};
inline constexpr CommandField k8xSample1YOffset{6, 8, 4};
inline constexpr CommandField k8xSample1XOffset{6, 12, 4};
inline constexpr CommandField k8xSample2YOffset{6, 16, 4};
inline constexpr CommandField k8xSample2XOffset{6, 20, 4};
inline constexpr CommandField k8xSample3YOffset{6, 24, 4};
inline constexpr CommandField k8xSample3XOffset{6, 28, 4};
inline constexpr CommandField k4xSample0YOffset{7, 0, 4};
inline constexpr CommandField k4xSample0XOffset{7, 4, 4};
inline constexpr CommandField k4xSample1YOffset{7, 8, 4};
inline constexpr CommandField k4xSample1XOffset{7, 12, 4};
inline constexpr CommandField k4xSample2YOffset{7, 16, 4};
inline constexpr CommandField k4xSample2XOffset{7, 20, 4};
inline constexpr CommandField k4xSample3YOffset{7, 24, 4};
inline constexpr CommandField k4xSample3XOffset{7, 28, 4};
inline constexpr CommandField k2xSample0YOffset{8, 0, 4};
inline constexpr CommandField k2xSample0XOffset{8, 4, 4};
inline constexpr CommandField k2xSample1YOffset{8, 8, 4};
inline constexpr CommandField k2xSample1XOffset{8, 12, 4};
inline constexpr CommandField k1xSample0YOffset{8, 16, 4};
inline constexpr CommandField k1xSample0XOffset{8, 20, 4};
}  // namespace gfx3dstate_sample_pattern
namespace gfx3dstate_sbe {   // 3DSTATE_SBE, gen90
inline constexpr uint32_t kHeader = 0x781F0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPrimitiveIdOverrideAttributeSelect{1, 0, 5};
inline constexpr CommandField kVertexUrbEntryReadOffset{1, 5, 6};
inline constexpr CommandField kVertexUrbEntryReadLength{1, 11, 5};
inline constexpr CommandField kPrimitiveIdOverrideComponentX{1, 16, 1};
inline constexpr CommandField kPrimitiveIdOverrideComponentY{1, 17, 1};
inline constexpr CommandField kPrimitiveIdOverrideComponentZ{1, 18, 1};
inline constexpr CommandField kPrimitiveIdOverrideComponentW{1, 19, 1};
inline constexpr CommandField kPointSpriteTextureCoordinateOrigin{1, 20, 1};
inline constexpr uint32_t kPointSpriteTextureCoordinateOrigin_Upperleft = 0u;
inline constexpr uint32_t kPointSpriteTextureCoordinateOrigin_Lowerleft = 1u;
inline constexpr CommandField kAttributeSwizzleEnable{1, 21, 1};
inline constexpr CommandField kNumberOfSfOutputAttributes{1, 22, 6};
inline constexpr CommandField kForceVertexUrbEntryReadOffset{1, 28, 1};
inline constexpr CommandField kForceVertexUrbEntryReadLength{1, 29, 1};
inline constexpr CommandField kPointSpriteTextureCoordinateEnable{2, 0, 32};
inline constexpr CommandField kConstantInterpolationEnable{3, 0, 32};
inline constexpr CommandGroup kGroup0{4, 0, 2, 32};
inline constexpr CommandField kGroup0AttributeActiveComponentFormat{0, 0, 2};
inline constexpr uint32_t kGroup0AttributeActiveComponentFormat_Disabled = 0u;
inline constexpr uint32_t kGroup0AttributeActiveComponentFormat_Xy = 1u;
inline constexpr uint32_t kGroup0AttributeActiveComponentFormat_Xyz = 2u;
inline constexpr uint32_t kGroup0AttributeActiveComponentFormat_Xyzw = 3u;
}  // namespace gfx3dstate_sbe
namespace gfx3dstate_sbe_swiz {   // 3DSTATE_SBE_SWIZ, gen80
inline constexpr uint32_t kHeader = 0x78510000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 16, 16};
inline constexpr CommandField kGroup0Attribute{0, 0, 16};
inline constexpr CommandGroup kGroup1{9, 0, 4, 16};
inline constexpr CommandField kGroup1AttributeWrapShortestEnables{0, 0, 4};
}  // namespace gfx3dstate_sbe_swiz
namespace gfx3dstate_scissor_state_pointers {   // 3DSTATE_SCISSOR_STATE_POINTERS, gen60
inline constexpr uint32_t kHeader = 0x780F0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kScissorRectPointer{1, 5, 27};
}  // namespace gfx3dstate_scissor_state_pointers
namespace gfx3dstate_sf {   // 3DSTATE_SF, gen90
inline constexpr uint32_t kHeader = 0x78130000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kViewportTransformEnable{1, 1, 1};
inline constexpr CommandField kStatisticsEnable{1, 10, 1};
inline constexpr CommandField kLegacyGlobalDepthBiasEnable{1, 11, 1};
inline constexpr CommandField kLineWidth{1, 12, 18};
inline constexpr CommandField kLineEndCapAntialiasingRegionWidth{2, 16, 2};
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_05Pixels = 0u;
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_10Pixels = 1u;
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_20Pixels = 2u;
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_40Pixels = 3u;
inline constexpr CommandField kPointWidth{3, 0, 11};
inline constexpr CommandField kPointWidthSource{3, 11, 1};
inline constexpr uint32_t kPointWidthSource_Vertex = 0u;
inline constexpr uint32_t kPointWidthSource_State = 1u;
inline constexpr CommandField kVertexSubPixelPrecisionSelect{3, 12, 1};
inline constexpr uint32_t kVertexSubPixelPrecisionSelect_8Bit = 0u;
inline constexpr uint32_t kVertexSubPixelPrecisionSelect_4Bit = 1u;
inline constexpr CommandField kSmoothPointEnable{3, 13, 1};
inline constexpr CommandField kAaLineDistanceMode{3, 14, 1};
inline constexpr uint32_t kAaLineDistanceMode_AalinedistanceTrue = 1u;
inline constexpr CommandField kTriangleFanProvokingVertexSelect{3, 25, 2};
inline constexpr CommandField kLineStripListProvokingVertexSelect{3, 27, 2};
inline constexpr CommandField kTriangleStripListProvokingVertexSelect{3, 29, 2};
inline constexpr CommandField kLastPixelEnable{3, 31, 1};
}  // namespace gfx3dstate_sf
namespace gfx3dstate_slice_table_state_pointers {   // 3DSTATE_SLICE_TABLE_STATE_POINTERS, gen110
inline constexpr uint32_t kHeader = 0x79200000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSliceHashStatePointerValid{1, 0, 1};
inline constexpr CommandField kSliceHashTableStatePointer{1, 6, 26};
}  // namespace gfx3dstate_slice_table_state_pointers
namespace gfx3dstate_so_buffer {   // 3DSTATE_SO_BUFFER, gen80
inline constexpr uint32_t kHeader = 0x79180000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 8;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kStreamOutputBufferOffsetAddressEnable{1, 20, 1};
inline constexpr CommandField kStreamOffsetWriteEnable{1, 21, 1};
inline constexpr CommandField kMocs{1, 22, 7};
inline constexpr CommandField kSoBufferIndex{1, 29, 2};
inline constexpr CommandField kSoBufferEnable{1, 31, 1};
inline constexpr CommandField kSurfaceBaseAddress{2, 2, 46};
inline constexpr CommandField kSurfaceSize{4, 0, 30};
inline constexpr CommandField kStreamOutputBufferOffsetAddress{5, 2, 46};
inline constexpr CommandField kStreamOffset{7, 0, 32};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_so_buffer
namespace gfx3dstate_so_decl_list {   // 3DSTATE_SO_DECL_LIST, gen70
inline constexpr uint32_t kHeader = 0x79170000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 9};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kStreamToBufferSelects0{1, 0, 4};
inline constexpr CommandField kStreamToBufferSelects1{1, 4, 4};
inline constexpr CommandField kStreamToBufferSelects2{1, 8, 4};
inline constexpr CommandField kStreamToBufferSelects3{1, 12, 4};
inline constexpr CommandField kNumEntries0{2, 0, 8};
inline constexpr CommandField kNumEntries1{2, 8, 8};
inline constexpr CommandField kNumEntries2{2, 16, 8};
inline constexpr CommandField kNumEntries3{2, 24, 8};
inline constexpr CommandGroup kGroup0{3, 0, 64, 0};
inline constexpr CommandField kGroup0Entry{0, 0, 64};
}  // namespace gfx3dstate_so_decl_list
namespace gfx3dstate_stencil_buffer {   // 3DSTATE_STENCIL_BUFFER, gen80
inline constexpr uint32_t kHeader = 0x78060000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfacePitch{1, 0, 17};
inline constexpr CommandField kMocs{1, 22, 7};
inline constexpr CommandField kStencilBufferEnable{1, 31, 1};
inline constexpr CommandField kSurfaceBaseAddress{2, 0, 64};
inline constexpr CommandField kSurfaceQpitch{4, 0, 15};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace gfx3dstate_stencil_buffer
namespace gfx3dstate_streamout {   // 3DSTATE_STREAMOUT, gen80
inline constexpr uint32_t kHeader = 0x781E0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kForceRendering{1, 23, 2};
inline constexpr uint32_t kForceRendering_Resreved = 1u;
inline constexpr uint32_t kForceRendering_ForceOff = 2u;
inline constexpr uint32_t kForceRendering_ForceOn = 3u;
inline constexpr CommandField kSoStatisticsEnable{1, 25, 1};
inline constexpr CommandField kReorderMode{1, 26, 1};
inline constexpr uint32_t kReorderMode_Leading = 0u;
inline constexpr uint32_t kReorderMode_Trailing = 1u;
inline constexpr CommandField kRenderStreamSelect{1, 27, 2};
inline constexpr CommandField kRenderingDisable{1, 30, 1};
inline constexpr CommandField kSoFunctionEnable{1, 31, 1};
inline constexpr CommandField kStream0VertexReadLength{2, 0, 5};
inline constexpr CommandField kStream0VertexReadOffset{2, 5, 1};
inline constexpr CommandField kStream1VertexReadLength{2, 8, 5};
inline constexpr CommandField kStream1VertexReadOffset{2, 13, 1};
inline constexpr CommandField kStream2VertexReadLength{2, 16, 5};
inline constexpr CommandField kStream2VertexReadOffset{2, 21, 1};
inline constexpr CommandField kStream3VertexReadLength{2, 24, 5};
inline constexpr CommandField kStream3VertexReadOffset{2, 29, 1};
inline constexpr CommandField kBuffer0SurfacePitch{3, 0, 12};
inline constexpr CommandField kBuffer1SurfacePitch{3, 16, 12};
inline constexpr CommandField kBuffer2SurfacePitch{4, 0, 12};
inline constexpr CommandField kBuffer3SurfacePitch{4, 16, 12};
}  // namespace gfx3dstate_streamout
namespace gfx3dstate_te {   // 3DSTATE_TE, gen90
inline constexpr uint32_t kHeader = 0x781C0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kTeEnable{1, 0, 1};
inline constexpr CommandField kTeMode{1, 1, 2};
inline constexpr uint32_t kTeMode_HwTess = 0u;
inline constexpr CommandField kTeDomain{1, 4, 2};
inline constexpr uint32_t kTeDomain_Quad = 0u;
inline constexpr uint32_t kTeDomain_Tri = 1u;
inline constexpr uint32_t kTeDomain_Isoline = 2u;
inline constexpr CommandField kOutputTopology{1, 8, 2};
inline constexpr uint32_t kOutputTopology_Point = 0u;
inline constexpr uint32_t kOutputTopology_Line = 1u;
inline constexpr uint32_t kOutputTopology_TriCw = 2u;
inline constexpr uint32_t kOutputTopology_TriCcw = 3u;
inline constexpr CommandField kPartitioning{1, 12, 2};
inline constexpr uint32_t kPartitioning_Integer = 0u;
inline constexpr uint32_t kPartitioning_OddFractional = 1u;
inline constexpr uint32_t kPartitioning_EvenFractional = 2u;
inline constexpr CommandField kMaximumTessellationFactorOdd{2, 0, 32};
inline constexpr CommandField kMaximumTessellationFactorNotOdd{3, 0, 32};
}  // namespace gfx3dstate_te
namespace gfx3dstate_urb_clear {   // 3DSTATE_URB_CLEAR, gen90
inline constexpr uint32_t kHeader = 0x791D0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kUrbAddress{1, 0, 15};
inline constexpr CommandField kUrbClearLength{1, 16, 14};
}  // namespace gfx3dstate_urb_clear
namespace gfx3dstate_urb_ds {   // 3DSTATE_URB_DS, gen80
inline constexpr uint32_t kHeader = 0x78320000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDsNumberOfUrbEntries{1, 0, 16};
inline constexpr CommandField kDsUrbEntryAllocationSize{1, 16, 9};
inline constexpr CommandField kDsUrbStartingAddress{1, 25, 7};
}  // namespace gfx3dstate_urb_ds
namespace gfx3dstate_urb_gs {   // 3DSTATE_URB_GS, gen80
inline constexpr uint32_t kHeader = 0x78330000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kGsNumberOfUrbEntries{1, 0, 16};
inline constexpr CommandField kGsUrbEntryAllocationSize{1, 16, 9};
inline constexpr CommandField kGsUrbStartingAddress{1, 25, 7};
}  // namespace gfx3dstate_urb_gs
namespace gfx3dstate_urb_hs {   // 3DSTATE_URB_HS, gen80
inline constexpr uint32_t kHeader = 0x78310000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHsNumberOfUrbEntries{1, 0, 16};
inline constexpr CommandField kHsUrbEntryAllocationSize{1, 16, 9};
inline constexpr CommandField kHsUrbStartingAddress{1, 25, 7};
}  // namespace gfx3dstate_urb_hs
namespace gfx3dstate_urb_vs {   // 3DSTATE_URB_VS, gen80
inline constexpr uint32_t kHeader = 0x78300000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kVsNumberOfUrbEntries{1, 0, 16};
inline constexpr CommandField kVsUrbEntryAllocationSize{1, 16, 9};
inline constexpr CommandField kVsUrbStartingAddress{1, 25, 7};
}  // namespace gfx3dstate_urb_vs
namespace gfx3dstate_vertex_buffers {   // 3DSTATE_VERTEX_BUFFERS, gen40
inline constexpr uint32_t kHeader = 0x78080000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 128, 0};
inline constexpr CommandField kGroup0VertexBufferState{0, 0, 128};
}  // namespace gfx3dstate_vertex_buffers
namespace gfx3dstate_vertex_elements {   // 3DSTATE_VERTEX_ELEMENTS, gen40
inline constexpr uint32_t kHeader = 0x78090000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 64, 0};
inline constexpr CommandField kGroup0Element{0, 0, 64};
}  // namespace gfx3dstate_vertex_elements
namespace gfx3dstate_vf {   // 3DSTATE_VF, gen110
inline constexpr uint32_t kHeader = 0x780C0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kIndexedDrawCutIndexEnable{0, 8, 1};
inline constexpr CommandField kComponentPackingEnable{0, 9, 1};
inline constexpr CommandField kSequentialDrawCutIndexEnable{0, 10, 1};
inline constexpr CommandField kVertexidOffsetEnable{0, 11, 1};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCutIndex{1, 0, 32};
}  // namespace gfx3dstate_vf
namespace gfx3dstate_vf_component_packing {   // 3DSTATE_VF_COMPONENT_PACKING, gen90
inline constexpr uint32_t kHeader = 0x78550000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 4, 32};
inline constexpr CommandField kGroup0VertexElementEnables{0, 0, 4};
inline constexpr CommandGroup kGroup1{1, 0, 32, 4};
inline constexpr CommandField kGroup1VertexElementEnablesDw{0, 0, 32};
}  // namespace gfx3dstate_vf_component_packing
namespace gfx3dstate_vf_instancing {   // 3DSTATE_VF_INSTANCING, gen80
inline constexpr uint32_t kHeader = 0x78490000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kVertexElementIndex{1, 0, 6};
inline constexpr CommandField kInstancingEnable{1, 8, 1};
inline constexpr CommandField kInstanceDataStepRate{2, 0, 32};
}  // namespace gfx3dstate_vf_instancing
namespace gfx3dstate_vf_sgvs {   // 3DSTATE_VF_SGVS, gen80
inline constexpr uint32_t kHeader = 0x784A0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kVertexidElementOffset{1, 0, 6};
inline constexpr CommandField kVertexidComponentNumber{1, 13, 2};
inline constexpr uint32_t kVertexidComponentNumber_Comp0 = 0u;
inline constexpr uint32_t kVertexidComponentNumber_Comp1 = 1u;
inline constexpr uint32_t kVertexidComponentNumber_Comp2 = 2u;
inline constexpr uint32_t kVertexidComponentNumber_Comp3 = 3u;
inline constexpr CommandField kVertexidEnable{1, 15, 1};
inline constexpr CommandField kInstanceidElementOffset{1, 16, 6};
inline constexpr CommandField kInstanceidComponentNumber{1, 29, 2};
inline constexpr uint32_t kInstanceidComponentNumber_Comp0 = 0u;
inline constexpr uint32_t kInstanceidComponentNumber_Comp1 = 1u;
inline constexpr uint32_t kInstanceidComponentNumber_Comp2 = 2u;
inline constexpr uint32_t kInstanceidComponentNumber_Comp3 = 3u;
inline constexpr CommandField kInstanceidEnable{1, 31, 1};
}  // namespace gfx3dstate_vf_sgvs
namespace gfx3dstate_vf_sgvs_2 {   // 3DSTATE_VF_SGVS_2, gen110
inline constexpr uint32_t kHeader = 0x78560000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kXp0ElementOffset{1, 0, 6};
inline constexpr CommandField kXp0SourceSelect{1, 12, 1};
inline constexpr uint32_t kXp0SourceSelect_VertexLocation = 1u;
inline constexpr uint32_t kXp0SourceSelect_Xp0Parameter = 0u;
inline constexpr CommandField kXp0ComponentNumber{1, 13, 2};
inline constexpr uint32_t kXp0ComponentNumber_Comp0 = 0u;
inline constexpr uint32_t kXp0ComponentNumber_Comp1 = 1u;
inline constexpr uint32_t kXp0ComponentNumber_Comp2 = 2u;
inline constexpr uint32_t kXp0ComponentNumber_Comp3 = 3u;
inline constexpr CommandField kXp0Enable{1, 15, 1};
inline constexpr CommandField kXp1ElementOffset{1, 16, 6};
inline constexpr CommandField kXp1SourceSelect{1, 28, 1};
inline constexpr uint32_t kXp1SourceSelect_StartingInstanceLocation = 1u;
inline constexpr uint32_t kXp1SourceSelect_Xp1Parameter = 0u;
inline constexpr CommandField kXp1ComponentNumber{1, 29, 2};
inline constexpr uint32_t kXp1ComponentNumber_Comp0 = 0u;
inline constexpr uint32_t kXp1ComponentNumber_Comp1 = 1u;
inline constexpr uint32_t kXp1ComponentNumber_Comp2 = 2u;
inline constexpr uint32_t kXp1ComponentNumber_Comp3 = 3u;
inline constexpr CommandField kXp1Enable{1, 31, 1};
inline constexpr CommandField kXp2ElementOffset{2, 0, 6};
inline constexpr CommandField kXp2ComponentNumber{2, 13, 2};
inline constexpr uint32_t kXp2ComponentNumber_Comp0 = 0u;
inline constexpr uint32_t kXp2ComponentNumber_Comp1 = 1u;
inline constexpr uint32_t kXp2ComponentNumber_Comp2 = 2u;
inline constexpr uint32_t kXp2ComponentNumber_Comp3 = 3u;
inline constexpr CommandField kXp2Enable{2, 15, 1};
}  // namespace gfx3dstate_vf_sgvs_2
namespace gfx3dstate_vf_statistics {   // 3DSTATE_VF_STATISTICS, gen45
inline constexpr uint32_t kHeader = 0x680B0000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kStatisticsEnable{0, 0, 1};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace gfx3dstate_vf_statistics
namespace gfx3dstate_vf_topology {   // 3DSTATE_VF_TOPOLOGY, gen80
inline constexpr uint32_t kHeader = 0x784B0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPrimitiveTopologyType{1, 0, 6};
}  // namespace gfx3dstate_vf_topology
namespace gfx3dstate_viewport_state_pointers_cc {   // 3DSTATE_VIEWPORT_STATE_POINTERS_CC, gen70
inline constexpr uint32_t kHeader = 0x78230000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCcViewportPointer{1, 5, 27};
}  // namespace gfx3dstate_viewport_state_pointers_cc
namespace gfx3dstate_viewport_state_pointers_sf_clip {   // 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP, gen70
inline constexpr uint32_t kHeader = 0x78210000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSfClipViewportPointer{1, 6, 26};
}  // namespace gfx3dstate_viewport_state_pointers_sf_clip
namespace gfx3dstate_vs {   // 3DSTATE_VS, gen110
inline constexpr uint32_t kHeader = 0x78100000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 9;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kKernelStartPointer{1, 6, 58};
inline constexpr CommandField kSoftwareExceptionEnable{3, 7, 1};
inline constexpr CommandField kAccessesUav{3, 12, 1};
inline constexpr CommandField kIllegalOpcodeExceptionEnable{3, 13, 1};
inline constexpr CommandField kFloatingPointMode{3, 16, 1};
inline constexpr uint32_t kFloatingPointMode_Ieee754 = 0u;
inline constexpr uint32_t kFloatingPointMode_Alternate = 1u;
inline constexpr CommandField kThreadDispatchPriority{3, 17, 1};
inline constexpr uint32_t kThreadDispatchPriority_High = 1u;
inline constexpr CommandField kBindingTableEntryCount{3, 18, 8};
inline constexpr CommandField kSamplerCount{3, 27, 3};
inline constexpr uint32_t kSamplerCount_NoSamplers = 0u;
inline constexpr uint32_t kSamplerCount_14Samplers = 1u;
inline constexpr uint32_t kSamplerCount_58Samplers = 2u;
inline constexpr uint32_t kSamplerCount_912Samplers = 3u;
inline constexpr uint32_t kSamplerCount_1316Samplers = 4u;
inline constexpr CommandField kVectorMaskEnable{3, 30, 1};
inline constexpr CommandField kPerThreadScratchSpace{4, 0, 4};
inline constexpr CommandField kScratchSpaceBasePointer{4, 10, 54};
inline constexpr CommandField kVertexUrbEntryReadOffset{6, 4, 6};
inline constexpr CommandField kVertexUrbEntryReadLength{6, 11, 6};
inline constexpr CommandField kDispatchGrfStartRegisterForUrbData{6, 20, 5};
inline constexpr CommandField kEnable{7, 0, 1};
inline constexpr CommandField kVertexCacheDisable{7, 1, 1};
inline constexpr CommandField kSimd8DispatchEnable{7, 2, 1};
inline constexpr CommandField kSimd8SingleInstanceDispatchEnable{7, 9, 1};
inline constexpr CommandField kStatisticsEnable{7, 10, 1};
inline constexpr CommandField kMaximumNumberOfThreads{7, 22, 10};
inline constexpr CommandField kUserClipDistanceCullTestEnableBitmask{8, 0, 8};
inline constexpr CommandField kUserClipDistanceClipTestEnableBitmask{8, 8, 8};
inline constexpr CommandField kVertexUrbEntryOutputLength{8, 16, 5};
inline constexpr CommandField kVertexUrbEntryOutputReadOffset{8, 21, 6};
}  // namespace gfx3dstate_vs
namespace gfx3dstate_wm {   // 3DSTATE_WM, gen80
inline constexpr uint32_t kHeader = 0x78140000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kForceKillPixelEnable{1, 0, 2};
inline constexpr uint32_t kForceKillPixelEnable_Forceoff = 1u;
inline constexpr uint32_t kForceKillPixelEnable_Forceon = 2u;
inline constexpr CommandField kPointRasterizationRule{1, 2, 1};
inline constexpr uint32_t kPointRasterizationRule_RastruleUpperLeft = 0u;
inline constexpr uint32_t kPointRasterizationRule_RastruleUpperRight = 1u;
inline constexpr CommandField kLineStippleEnable{1, 3, 1};
inline constexpr CommandField kPolygonStippleEnable{1, 4, 1};
inline constexpr CommandField kLineAntialiasingRegionWidth{1, 6, 2};
inline constexpr uint32_t kLineAntialiasingRegionWidth_05Pixels = 0u;
inline constexpr uint32_t kLineAntialiasingRegionWidth_10Pixels = 1u;
inline constexpr uint32_t kLineAntialiasingRegionWidth_20Pixels = 2u;
inline constexpr uint32_t kLineAntialiasingRegionWidth_40Pixels = 3u;
inline constexpr CommandField kLineEndCapAntialiasingRegionWidth{1, 8, 2};
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_05Pixels = 0u;
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_10Pixels = 1u;
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_20Pixels = 2u;
inline constexpr uint32_t kLineEndCapAntialiasingRegionWidth_40Pixels = 3u;
inline constexpr CommandField kBarycentricInterpolationMode{1, 11, 6};
inline constexpr uint32_t kBarycentricInterpolationMode_BimPerspectivePixel = 1u;
inline constexpr uint32_t kBarycentricInterpolationMode_BimPerspectiveCentroid = 2u;
inline constexpr uint32_t kBarycentricInterpolationMode_BimPerspectiveSample = 4u;
inline constexpr uint32_t kBarycentricInterpolationMode_BimLinearPixel = 8u;
inline constexpr uint32_t kBarycentricInterpolationMode_BimLinearCentroid = 16u;
inline constexpr uint32_t kBarycentricInterpolationMode_BimLinearSample = 32u;
inline constexpr CommandField kPositionZwInterpolationMode{1, 17, 2};
inline constexpr uint32_t kPositionZwInterpolationMode_InterpPixel = 0u;
inline constexpr uint32_t kPositionZwInterpolationMode_InterpCentroid = 2u;
inline constexpr uint32_t kPositionZwInterpolationMode_InterpSample = 3u;
inline constexpr CommandField kForceThreadDispatchEnable{1, 19, 2};
inline constexpr uint32_t kForceThreadDispatchEnable_Forceoff = 1u;
inline constexpr uint32_t kForceThreadDispatchEnable_Forceon = 2u;
inline constexpr CommandField kEarlyDepthStencilControl{1, 21, 2};
inline constexpr uint32_t kEarlyDepthStencilControl_EdscNormal = 0u;
inline constexpr uint32_t kEarlyDepthStencilControl_EdscPsexec = 1u;
inline constexpr uint32_t kEarlyDepthStencilControl_EdscPreps = 2u;
inline constexpr CommandField kLegacyDiamondLineRasterization{1, 26, 1};
inline constexpr CommandField kLegacyHierarchicalDepthBufferResolveEnable{1, 27, 1};
inline constexpr CommandField kLegacyDepthBufferResolveEnable{1, 28, 1};
inline constexpr CommandField kLegacyDepthBufferClearEnable{1, 30, 1};
inline constexpr CommandField kStatisticsEnable{1, 31, 1};
}  // namespace gfx3dstate_wm
namespace gfx3dstate_wm_chromakey {   // 3DSTATE_WM_CHROMAKEY, gen80
inline constexpr uint32_t kHeader = 0x784C0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kChromakeyKillEnable{1, 31, 1};
}  // namespace gfx3dstate_wm_chromakey
namespace gfx3dstate_wm_depth_stencil {   // 3DSTATE_WM_DEPTH_STENCIL, gen90
inline constexpr uint32_t kHeader = 0x784E0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDepthBufferWriteEnable{1, 0, 1};
inline constexpr CommandField kDepthTestEnable{1, 1, 1};
inline constexpr CommandField kStencilBufferWriteEnable{1, 2, 1};
inline constexpr CommandField kStencilTestEnable{1, 3, 1};
inline constexpr CommandField kDoubleSidedStencilEnable{1, 4, 1};
inline constexpr CommandField kDepthTestFunction{1, 5, 3};
inline constexpr CommandField kStencilTestFunction{1, 8, 3};
inline constexpr CommandField kBackfaceStencilPassDepthPassOp{1, 11, 3};
inline constexpr CommandField kBackfaceStencilPassDepthFailOp{1, 14, 3};
inline constexpr CommandField kBackfaceStencilFailOp{1, 17, 3};
inline constexpr CommandField kBackfaceStencilTestFunction{1, 20, 3};
inline constexpr CommandField kStencilPassDepthPassOp{1, 23, 3};
inline constexpr CommandField kStencilPassDepthFailOp{1, 26, 3};
inline constexpr CommandField kStencilFailOp{1, 29, 3};
inline constexpr CommandField kBackfaceStencilWriteMask{2, 0, 8};
inline constexpr CommandField kBackfaceStencilTestMask{2, 8, 8};
inline constexpr CommandField kStencilWriteMask{2, 16, 8};
inline constexpr CommandField kStencilTestMask{2, 24, 8};
inline constexpr CommandField kBackfaceStencilReferenceValue{3, 0, 8};
inline constexpr CommandField kStencilReferenceValue{3, 8, 8};
}  // namespace gfx3dstate_wm_depth_stencil
namespace gfx3dstate_wm_hz_op {   // 3DSTATE_WM_HZ_OP, gen80
inline constexpr uint32_t kHeader = 0x78520000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kNumberOfMultisamples{1, 13, 3};
inline constexpr CommandField kStencilClearValue{1, 16, 8};
inline constexpr CommandField kFullSurfaceDepthAndStencilClear{1, 25, 1};
inline constexpr CommandField kPixelPositionOffsetEnable{1, 26, 1};
inline constexpr CommandField kHierarchicalDepthBufferResolveEnable{1, 27, 1};
inline constexpr CommandField kDepthBufferResolveEnable{1, 28, 1};
inline constexpr CommandField kScissorRectangleEnable{1, 29, 1};
inline constexpr CommandField kDepthBufferClearEnable{1, 30, 1};
inline constexpr CommandField kStencilBufferClearEnable{1, 31, 1};
inline constexpr CommandField kClearRectangleXMin{2, 0, 16};
inline constexpr CommandField kClearRectangleYMin{2, 16, 16};
inline constexpr CommandField kClearRectangleXMax{3, 0, 16};
inline constexpr CommandField kClearRectangleYMax{3, 16, 16};
inline constexpr CommandField kSampleMask{4, 0, 16};
}  // namespace gfx3dstate_wm_hz_op
namespace gpgpu_walker {   // GPGPU_WALKER, gen80
inline constexpr uint32_t kHeader = 0x71050000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 15;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField kPredicateEnable{0, 8, 1};
inline constexpr CommandField kIndirectParameterEnable{0, 10, 1};
inline constexpr CommandField kSubopcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInterfaceDescriptorOffset{1, 0, 6};
inline constexpr CommandField kIndirectDataLength{2, 0, 17};
inline constexpr CommandField kIndirectDataStartAddress{3, 6, 26};
inline constexpr CommandField kThreadWidthCounterMaximum{4, 0, 6};
inline constexpr CommandField kThreadHeightCounterMaximum{4, 8, 6};
inline constexpr CommandField kThreadDepthCounterMaximum{4, 16, 6};
inline constexpr CommandField kSimdSize{4, 30, 2};
inline constexpr uint32_t kSimdSize_Simd8 = 0u;
inline constexpr uint32_t kSimdSize_Simd16 = 1u;
inline constexpr uint32_t kSimdSize_Simd32 = 2u;
inline constexpr CommandField kThreadGroupIdStartingX{5, 0, 32};
inline constexpr CommandField kThreadGroupIdXDimension{7, 0, 32};
inline constexpr CommandField kThreadGroupIdStartingY{8, 0, 32};
inline constexpr CommandField kThreadGroupIdYDimension{10, 0, 32};
inline constexpr CommandField kThreadGroupIdStartingResumeZ{11, 0, 32};
inline constexpr CommandField kThreadGroupIdZDimension{12, 0, 32};
inline constexpr CommandField kRightExecutionMask{13, 0, 32};
inline constexpr CommandField kBottomExecutionMask{14, 0, 32};
}  // namespace gpgpu_walker
namespace media_curbe_load {   // MEDIA_CURBE_LOAD, gen60
inline constexpr uint32_t kHeader = 0x70010000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 16};
inline constexpr CommandField kSubopcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCurbeTotalDataLength{2, 0, 17};
inline constexpr CommandField kCurbeDataStartAddress{3, 0, 32};
}  // namespace media_curbe_load
namespace media_interface_descriptor_load {   // MEDIA_INTERFACE_DESCRIPTOR_LOAD, gen60
inline constexpr uint32_t kHeader = 0x70020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 16};
inline constexpr CommandField kSubopcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInterfaceDescriptorTotalLength{2, 0, 17};
inline constexpr CommandField kInterfaceDescriptorDataStartAddress{3, 0, 32};
}  // namespace media_interface_descriptor_load
namespace media_object {   // MEDIA_OBJECT, gen110
inline constexpr uint32_t kHeader = 0x71000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 15};
inline constexpr CommandField kMediaCommandSubOpcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kMediaCommandPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInterfaceDescriptorOffset{1, 0, 6};
inline constexpr CommandField kIndirectDataLength{2, 0, 17};
inline constexpr CommandField kSubsliceDestinationSelect{2, 17, 2};
inline constexpr uint32_t kSubsliceDestinationSelect_Subslice3 = 3u;
inline constexpr uint32_t kSubsliceDestinationSelect_Subslice2 = 2u;
inline constexpr uint32_t kSubsliceDestinationSelect_Subslice1 = 1u;
inline constexpr uint32_t kSubsliceDestinationSelect_Subslice0 = 0u;
inline constexpr CommandField kSliceDestinationSelect{2, 19, 2};
inline constexpr uint32_t kSliceDestinationSelect_Slice0 = 0u;
inline constexpr uint32_t kSliceDestinationSelect_Slice1 = 1u;
inline constexpr uint32_t kSliceDestinationSelect_Slice2 = 2u;
inline constexpr CommandField kForceDestination{2, 22, 1};
inline constexpr CommandField kThreadSynchronization{2, 24, 1};
inline constexpr uint32_t kThreadSynchronization_NoThreadSynchronization = 0u;
inline constexpr uint32_t kThreadSynchronization_ThreadDispatchIsSynchronizedByTheSpawnRootThreadMessage = 1u;
inline constexpr CommandField kSliceDestinationSelectMsbs{2, 25, 2};
inline constexpr CommandField kChildrenPresent{2, 31, 1};
inline constexpr CommandField kIndirectDataStartAddress{3, 0, 32};
inline constexpr CommandField kXPosition{4, 0, 9};
inline constexpr CommandField kYPosition{4, 16, 9};
inline constexpr CommandField kBlockColor{5, 16, 8};
inline constexpr CommandGroup kGroup0{6, 0, 32, 0};
inline constexpr CommandField kGroup0InlineData{0, 0, 32};
}  // namespace media_object
namespace media_object_grpid {   // MEDIA_OBJECT_GRPID, gen110
inline constexpr uint32_t kHeader = 0x71060000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 16};
inline constexpr CommandField kMediaCommandSubOpcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kMediaCommandPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInterfaceDescriptorOffset{1, 0, 6};
inline constexpr CommandField kIndirectDataLength{2, 0, 17};
inline constexpr CommandField kEndOfThreadGroup{2, 23, 1};
inline constexpr CommandField kIndirectDataStartAddress{3, 0, 32};
inline constexpr CommandField kXPosition{4, 0, 9};
inline constexpr CommandField kYPosition{4, 16, 9};
inline constexpr CommandField kBlockColor{5, 16, 8};
inline constexpr CommandField kGroupid{6, 0, 32};
inline constexpr CommandGroup kGroup0{7, 0, 32, 0};
inline constexpr CommandField kGroup0InlineData{0, 0, 32};
}  // namespace media_object_grpid
namespace media_object_prt {   // MEDIA_OBJECT_PRT, gen110
inline constexpr uint32_t kHeader = 0x71020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 16;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 15};
inline constexpr CommandField kSubopcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInterfaceDescriptorOffset{1, 0, 6};
inline constexpr CommandField kPrtFencetype{2, 22, 1};
inline constexpr uint32_t kPrtFencetype_RootThreadQueue = 0u;
inline constexpr uint32_t kPrtFencetype_VfeStateFlush = 1u;
inline constexpr CommandField kPrtFenceNeeded{2, 23, 1};
inline constexpr CommandField kChildrenPresent{2, 31, 1};
inline constexpr CommandGroup kGroup0{4, 0, 32, 12};
inline constexpr CommandField kGroup0InlineData{0, 0, 32};
}  // namespace media_object_prt
namespace media_object_walker {   // MEDIA_OBJECT_WALKER, gen110
inline constexpr uint32_t kHeader = 0x71030000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 15};
inline constexpr CommandField kSubopcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInterfaceDescriptorOffset{1, 0, 6};
inline constexpr CommandField kIndirectDataLength{2, 0, 17};
inline constexpr CommandField kMaskedDispatch{2, 22, 2};
inline constexpr CommandField kThreadSynchronization{2, 24, 1};
inline constexpr uint32_t kThreadSynchronization_NoThreadSynchronization = 0u;
inline constexpr uint32_t kThreadSynchronization_ThreadDispatchIsSynchronizedByTheSpawnRootThreadMessage = 1u;
inline constexpr CommandField kIndirectDataStartAddress{3, 0, 32};
inline constexpr CommandField kGroupIdLoopSelect{5, 8, 24};
inline constexpr uint32_t kGroupIdLoopSelect_NoGroups = 0u;
inline constexpr uint32_t kGroupIdLoopSelect_ColorGroups = 1u;
inline constexpr uint32_t kGroupIdLoopSelect_InnerlocalGroups = 2u;
inline constexpr uint32_t kGroupIdLoopSelect_MidlocalGroups = 3u;
inline constexpr uint32_t kGroupIdLoopSelect_OuterlocalGroups = 4u;
inline constexpr uint32_t kGroupIdLoopSelect_InnerglobalGroups = 5u;
inline constexpr CommandField kMidLoopUnitX{6, 8, 2};
inline constexpr CommandField kLocalMidLoopUnitY{6, 12, 2};
inline constexpr CommandField kMiddleLoopExtraSteps{6, 16, 5};
inline constexpr CommandField kColorCountMinusOne{6, 24, 8};
inline constexpr CommandField kLocalLoopExecCount{7, 0, 12};
inline constexpr CommandField kGlobalLoopExecCount{7, 16, 12};
inline constexpr CommandField kBlockResolutionX{8, 0, 11};
inline constexpr CommandField kBlockResolutionY{8, 16, 11};
inline constexpr CommandField kLocalStartX{9, 0, 11};
inline constexpr CommandField kLocalStartY{9, 16, 11};
inline constexpr CommandField kLocalOuterLoopStrideX{11, 0, 12};
inline constexpr CommandField kLocalOuterLoopStrideY{11, 16, 12};
inline constexpr CommandField kLocalInnerLoopUnitX{12, 0, 12};
inline constexpr CommandField kLocalInnerLoopUnitY{12, 16, 12};
inline constexpr CommandField kGlobalResolutionX{13, 0, 11};
inline constexpr CommandField kGlobalResolutionY{13, 16, 11};
inline constexpr CommandField kGlobalStartX{14, 0, 12};
inline constexpr CommandField kGlobalStartY{14, 16, 12};
inline constexpr CommandField kGlobalOuterLoopStrideX{15, 0, 12};
inline constexpr CommandField kGlobalOuterLoopStrideY{15, 16, 12};
inline constexpr CommandField kGlobalInnerLoopUnitX{16, 0, 12};
inline constexpr CommandField kGlobalInnerLoopUnitY{16, 16, 12};
inline constexpr CommandGroup kGroup0{17, 0, 32, 0};
inline constexpr CommandField kGroup0InlineData{0, 0, 32};
}  // namespace media_object_walker
namespace media_state_flush {   // MEDIA_STATE_FLUSH, gen110
inline constexpr uint32_t kHeader = 0x70040000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 16};
inline constexpr CommandField kSubopcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInterfaceDescriptorOffset{1, 0, 6};
inline constexpr CommandField kFlushToGo{1, 7, 1};
}  // namespace media_state_flush
namespace media_vfe_state {   // MEDIA_VFE_STATE, gen110
inline constexpr uint32_t kHeader = 0x70000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 9;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 16};
inline constexpr CommandField kSubopcode{0, 16, 8};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPerThreadScratchSpace{1, 0, 4};
inline constexpr CommandField kStackSize{1, 4, 4};
inline constexpr CommandField kScratchSpaceBasePointer{1, 10, 38};
inline constexpr CommandField kDispatchLoadBalance{3, 2, 1};
inline constexpr uint32_t kDispatchLoadBalance_ColorLsb = 1u;
inline constexpr uint32_t kDispatchLoadBalance_LeastLoaded = 0u;
inline constexpr CommandField kNumberOfUrbEntries{3, 8, 8};
inline constexpr CommandField kMaximumNumberOfThreads{3, 16, 16};
inline constexpr CommandField kMaximumNumberOfDualSubslices{4, 0, 8};
inline constexpr CommandField kCurbeAllocationSize{5, 0, 16};
inline constexpr CommandField kUrbEntryAllocationSize{5, 16, 16};
}  // namespace media_vfe_state
namespace pipeline_select {   // PIPELINE_SELECT, gen90
inline constexpr uint32_t kHeader = 0x69040000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kPipelineSelection{0, 0, 2};
inline constexpr uint32_t kPipelineSelection_3d = 0u;
inline constexpr uint32_t kPipelineSelection_Media = 1u;
inline constexpr uint32_t kPipelineSelection_Gpgpu = 2u;
inline constexpr CommandField kMediaSamplerDopClockGateEnable{0, 4, 1};
inline constexpr CommandField kForceMediaAwake{0, 5, 1};
inline constexpr CommandField kMaskBits{0, 8, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace pipeline_select
namespace pipe_control {   // PIPE_CONTROL, gen110
inline constexpr uint32_t kHeader = 0x7A000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDepthCacheFlushEnable{1, 0, 1};
inline constexpr CommandField kStallAtPixelScoreboard{1, 1, 1};
inline constexpr CommandField kStateCacheInvalidationEnable{1, 2, 1};
inline constexpr CommandField kConstantCacheInvalidationEnable{1, 3, 1};
inline constexpr CommandField kVfCacheInvalidationEnable{1, 4, 1};
inline constexpr CommandField kDcFlushEnable{1, 5, 1};
inline constexpr CommandField kPipeControlFlushEnable{1, 7, 1};
inline constexpr CommandField kNotifyEnable{1, 8, 1};
inline constexpr CommandField kIndirectStatePointersDisable{1, 9, 1};
inline constexpr CommandField kTextureCacheInvalidationEnable{1, 10, 1};
inline constexpr CommandField kInstructionCacheInvalidateEnable{1, 11, 1};
inline constexpr CommandField kRenderTargetCacheFlushEnable{1, 12, 1};
inline constexpr CommandField kDepthStallEnable{1, 13, 1};
inline constexpr CommandField kPostSyncOperation{1, 14, 2};
inline constexpr uint32_t kPostSyncOperation_NoWrite = 0u;
inline constexpr uint32_t kPostSyncOperation_WriteImmediateData = 1u;
inline constexpr uint32_t kPostSyncOperation_WritePsDepthCount = 2u;
inline constexpr uint32_t kPostSyncOperation_WriteTimestamp = 3u;
inline constexpr CommandField kGenericMediaStateClear{1, 16, 1};
inline constexpr CommandField kPsdSyncEnable{1, 17, 1};
inline constexpr CommandField kTlbInvalidate{1, 18, 1};
inline constexpr CommandField kGlobalSnapshotCountReset{1, 19, 1};
inline constexpr CommandField kCommandStreamerStallEnable{1, 20, 1};
inline constexpr CommandField kStoreDataIndex{1, 21, 1};
inline constexpr CommandField kLriPostSyncOperation{1, 23, 1};
inline constexpr uint32_t kLriPostSyncOperation_NoLriOperation = 0u;
inline constexpr uint32_t kLriPostSyncOperation_MmioWriteImmediateData = 1u;
inline constexpr CommandField kDestinationAddressType{1, 24, 1};
inline constexpr uint32_t kDestinationAddressType_Ppgtt = 0u;
inline constexpr uint32_t kDestinationAddressType_Ggtt = 1u;
inline constexpr CommandField kFlushLlc{1, 26, 1};
inline constexpr CommandField kCommandCacheInvalidateEnable{1, 29, 1};
inline constexpr CommandField kAddress{2, 2, 46};
inline constexpr CommandField kImmediateData{4, 0, 64};
}  // namespace pipe_control
namespace state_base_address {   // STATE_BASE_ADDRESS, gen110
inline constexpr uint32_t kHeader = 0x61010000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 22;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kGeneralStateBaseAddressModifyEnable{1, 0, 1};
inline constexpr CommandField kGeneralStateMocs{1, 4, 7};
inline constexpr CommandField kGeneralStateBaseAddress{1, 12, 52};
inline constexpr CommandField kStatelessDataPortAccessMocs{3, 16, 7};
inline constexpr CommandField kSurfaceStateBaseAddressModifyEnable{4, 0, 1};
inline constexpr CommandField kSurfaceStateMocs{4, 4, 7};
inline constexpr CommandField kSurfaceStateBaseAddress{4, 12, 52};
inline constexpr CommandField kDynamicStateBaseAddressModifyEnable{6, 0, 1};
inline constexpr CommandField kDynamicStateMocs{6, 4, 7};
inline constexpr CommandField kDynamicStateBaseAddress{6, 12, 52};
inline constexpr CommandField kIndirectObjectBaseAddressModifyEnable{8, 0, 1};
inline constexpr CommandField kIndirectObjectMocs{8, 4, 7};
inline constexpr CommandField kIndirectObjectBaseAddress{8, 12, 52};
inline constexpr CommandField kInstructionBaseAddressModifyEnable{10, 0, 1};
inline constexpr CommandField kInstructionMocs{10, 4, 7};
inline constexpr CommandField kInstructionBaseAddress{10, 12, 52};
inline constexpr CommandField kGeneralStateBufferSizeModifyEnable{12, 0, 1};
inline constexpr CommandField kGeneralStateBufferSize{12, 12, 20};
inline constexpr CommandField kDynamicStateBufferSizeModifyEnable{13, 0, 1};
inline constexpr CommandField kDynamicStateBufferSize{13, 12, 20};
inline constexpr CommandField kIndirectObjectBufferSizeModifyEnable{14, 0, 1};
inline constexpr CommandField kIndirectObjectBufferSize{14, 12, 20};
inline constexpr CommandField kInstructionBufferSizeModifyEnable{15, 0, 1};
inline constexpr CommandField kInstructionBufferSize{15, 12, 20};
inline constexpr CommandField kBindlessSurfaceStateBaseAddressModifyEnable{16, 0, 1};
inline constexpr CommandField kBindlessSurfaceStateMocs{16, 4, 7};
inline constexpr CommandField kBindlessSurfaceStateBaseAddress{16, 12, 52};
inline constexpr CommandField kBindlessSurfaceStateSize{18, 12, 20};
inline constexpr CommandField kBindlessSamplerStateBaseAddressModifyEnable{19, 0, 1};
inline constexpr CommandField kBindlessSamplerStateMocs{19, 4, 7};
inline constexpr CommandField kBindlessSamplerStateBaseAddress{19, 12, 52};
inline constexpr CommandField kBindlessSamplerStateBufferSize{21, 12, 20};
inline constexpr CommandField kNonzero[] = {kGeneralStateMocs, kStatelessDataPortAccessMocs, kSurfaceStateMocs, kDynamicStateMocs, kIndirectObjectMocs, kInstructionMocs, kBindlessSurfaceStateMocs, kBindlessSamplerStateMocs};
}  // namespace state_base_address
namespace state_sip {   // STATE_SIP, gen80
inline constexpr uint32_t kHeader = 0x61020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineRender;
inline constexpr CommandField kDwordLength{0, 0, 8};
inline constexpr CommandField k3dCommandSubOpcode{0, 16, 8};
inline constexpr CommandField k3dCommandOpcode{0, 24, 3};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSystemInstructionPointer{1, 4, 60};
}  // namespace state_sip
}  // namespace command

namespace video {
namespace hcp_bsd_object {   // HCP_BSD_OBJECT, gen90
inline constexpr uint32_t kHeader = 0x73A00000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectBsdDataLength{1, 0, 32};
inline constexpr CommandField kIndirectBsdDataStartAddress{2, 0, 29};
}  // namespace hcp_bsd_object
namespace hcp_fqm_state {   // HCP_FQM_STATE, gen90
inline constexpr uint32_t kHeader = 0x73850000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 34;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIntraInter{1, 0, 1};
inline constexpr uint32_t kIntraInter_Intra = 0u;
inline constexpr uint32_t kIntraInter_Inter = 1u;
inline constexpr CommandField kSizeid{1, 1, 2};
inline constexpr uint32_t kSizeid_4x4 = 0u;
inline constexpr uint32_t kSizeid_8x8 = 1u;
inline constexpr uint32_t kSizeid_16x16 = 2u;
inline constexpr uint32_t kSizeid_32x32 = 3u;
inline constexpr CommandField kColorComponent{1, 3, 2};
inline constexpr uint32_t kColorComponent_Luma = 0u;
inline constexpr uint32_t kColorComponent_ChromaCb = 1u;
inline constexpr uint32_t kColorComponent_ChromaCr = 2u;
inline constexpr CommandField kFqmDcValue{1, 16, 16};
inline constexpr CommandGroup kGroup0{2, 0, 8, 128};
inline constexpr CommandField kGroup0QuantizerMatrix8x8{0, 0, 8};
}  // namespace hcp_fqm_state
namespace hcp_ind_obj_base_addr_state {   // HCP_IND_OBJ_BASE_ADDR_STATE, gen110
inline constexpr uint32_t kHeader = 0x73830000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 29;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHcpIndirectBitstreamObjectBaseAddress{1, 0, 64};
inline constexpr CommandField kHcpIndirectBitstreamObjectAddressAttributes{3, 0, 32};
inline constexpr CommandField kHcpIndirectBitstreamObjectAccessUpperBound{4, 0, 64};
inline constexpr CommandField kHcpIndirectCuObjectBaseAddress{6, 0, 64};
inline constexpr CommandField kHcpIndirectCuObjectAddressAttributes{8, 0, 32};
inline constexpr CommandField kHcpPakBseObjectBaseAddress{9, 0, 64};
inline constexpr CommandField kHcpPakBseObjectAddressAttributes{11, 0, 32};
inline constexpr CommandField kHcpPakBseObjectAccessUpperBound{12, 0, 64};
inline constexpr CommandField kHcpVp9PakCompressedHeaderSyntaxStreamInBaseAddress{14, 0, 64};
inline constexpr CommandField kHcpVp9PakCompressedHeaderSyntaxStreamInAddressAttributes{16, 0, 32};
inline constexpr CommandField kHcpVp9PakProbabilityCounterStreamOutBaseAddress{17, 0, 64};
inline constexpr CommandField kHcpVp9PakProbabilityCounterStreamOutAddressAttributes{19, 0, 32};
inline constexpr CommandField kHcpVp9PakProbabilityDeltasStreamInBaseAddress{20, 0, 64};
inline constexpr CommandField kHcpVp9PakProbabilityDeltasStreamInAddressAttributes{22, 0, 32};
inline constexpr CommandField kHcpVp9PakTileRecordStreamOutBaseAddress{23, 0, 64};
inline constexpr CommandField kHcpVp9PakTileRecordStreamOutAddressAttributes{25, 0, 32};
inline constexpr CommandField kHcpVp9PakCuLevelStatisticStreamOutBaseAddress{26, 0, 64};
inline constexpr CommandField kHcpVp9PakCuLevelStatisticStreamOutAddressAttributes{28, 0, 32};
}  // namespace hcp_ind_obj_base_addr_state
namespace hcp_pak_insert_object {   // HCP_PAK_INSERT_OBJECT, gen110
inline constexpr uint32_t kHeader = 0x73A20000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kEndOfSlice{1, 1, 1};
inline constexpr CommandField kLastHeader{1, 2, 1};
inline constexpr CommandField kEmulationByteBitsInsertEnable{1, 3, 1};
inline constexpr CommandField kSkipEmulationByteCount{1, 4, 4};
inline constexpr CommandField kDataBitsInLastDw{1, 8, 6};
inline constexpr CommandField kSliceHeaderIndicator{1, 14, 1};
inline constexpr CommandField kHeaderLengthExcludedFromSize{1, 15, 1};
inline constexpr uint32_t kHeaderLengthExcludedFromSize_Accumulate = 0u;
inline constexpr uint32_t kHeaderLengthExcludedFromSize_NoAccumulation = 1u;
inline constexpr CommandField kDataByteOffset{1, 16, 2};
inline constexpr CommandField kIndirectPayloadEnable{1, 31, 1};
inline constexpr CommandGroup kGroup0{2, 0, 128, 0};
inline constexpr CommandField kGroup0IndirectPayload{0, 0, 128};
inline constexpr CommandField kGroup0InlinePayload{0, 0, 32};
}  // namespace hcp_pak_insert_object
namespace hcp_pak_object {   // HCP_PAK_OBJECT, gen110
inline constexpr uint32_t kHeader = 0x73A10000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSplitLevel2Part0{1, 0, 4};
inline constexpr CommandField kSplitLevel2Part1{1, 4, 4};
inline constexpr CommandField kSplitLevel2Part2{1, 8, 4};
inline constexpr CommandField kSplitLevel2Part3{1, 12, 4};
inline constexpr CommandField kSplitLevel1{1, 16, 4};
inline constexpr CommandField kSplitLevel0{1, 20, 1};
inline constexpr CommandField kCuCount{1, 24, 6};
inline constexpr CommandField kLastLcuOfTile{1, 30, 1};
inline constexpr CommandField kLastLcuOfSlice{1, 31, 1};
inline constexpr CommandField kCurrentLcuXAddress{2, 0, 16};
inline constexpr CommandField kCurrentLcuYAddress{2, 16, 16};
inline constexpr CommandField kEstimatedLcuSize{3, 0, 32};
inline constexpr CommandField kSseClassid32x320{4, 0, 4};
inline constexpr CommandField kSseClassid32x321{4, 4, 4};
inline constexpr CommandField kSseClassid32x322{4, 8, 4};
inline constexpr CommandField kSseClassid32x323{4, 12, 4};
inline constexpr CommandField kLcuForceZeroCoeff{4, 16, 1};
}  // namespace hcp_pak_object
namespace hcp_pic_state {   // HCP_PIC_STATE, gen110
inline constexpr uint32_t kHeader = 0x73900000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 38;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kFrameWidthInMinimumCodingBlockSize{1, 0, 11};
inline constexpr CommandField kPakTransformSkipEnable{1, 15, 1};
inline constexpr CommandField kFrameHeightInMinimumCodingBlockSize{1, 16, 11};
inline constexpr CommandField kMinCuSize{2, 0, 2};
inline constexpr uint32_t kMinCuSize_64x64 = 3u;
inline constexpr uint32_t kMinCuSize_32x32 = 2u;
inline constexpr uint32_t kMinCuSize_16x16 = 1u;
inline constexpr uint32_t kMinCuSize_8x8 = 0u;
inline constexpr CommandField kLcuSize{2, 2, 2};
inline constexpr uint32_t kLcuSize_64x64 = 3u;
inline constexpr uint32_t kLcuSize_32x32 = 2u;
inline constexpr uint32_t kLcuSize_16x16 = 1u;
inline constexpr uint32_t kLcuSize_IllegalReserved = 0u;
inline constexpr CommandField kMinTuSize{2, 4, 2};
inline constexpr uint32_t kMinTuSize_32x32 = 3u;
inline constexpr uint32_t kMinTuSize_16x16 = 2u;
inline constexpr uint32_t kMinTuSize_8x8 = 1u;
inline constexpr uint32_t kMinTuSize_4x4 = 0u;
inline constexpr CommandField kMaxTuSize{2, 6, 2};
inline constexpr uint32_t kMaxTuSize_32x32 = 3u;
inline constexpr uint32_t kMaxTuSize_16x16 = 2u;
inline constexpr uint32_t kMaxTuSize_8x8 = 1u;
inline constexpr uint32_t kMaxTuSize_4x4 = 0u;
inline constexpr CommandField kMinPcmSize{2, 8, 2};
inline constexpr uint32_t kMinPcmSize_32x32 = 2u;
inline constexpr uint32_t kMinPcmSize_16x16 = 1u;
inline constexpr uint32_t kMinPcmSize_8x8 = 0u;
inline constexpr CommandField kMaxPcmSize{2, 10, 2};
inline constexpr uint32_t kMaxPcmSize_32x32 = 2u;
inline constexpr uint32_t kMaxPcmSize_16x16 = 1u;
inline constexpr uint32_t kMaxPcmSize_8x8 = 0u;
inline constexpr CommandField kLog2SaoOffsetScaleLuma{2, 12, 3};
inline constexpr CommandField kLog2SaoOffsetScaleChroma{2, 16, 3};
inline constexpr CommandField kChromaQpOffsetListLength{2, 20, 3};
inline constexpr CommandField kDiffCuChromaQpOffsetDepth{2, 24, 4};
inline constexpr CommandField kChromaQpOffsetListEnable{2, 28, 1};
inline constexpr CommandField kChromaSubsampling{2, 29, 3};
inline constexpr uint32_t kChromaSubsampling_420 = 1u;
inline constexpr uint32_t kChromaSubsampling_422 = 2u;
inline constexpr uint32_t kChromaSubsampling_444 = 3u;
inline constexpr CommandField kCollocatedPictureIsISlice{3, 0, 1};
inline constexpr CommandField kCurrentPictureIsISlice{3, 1, 1};
inline constexpr CommandField kCabacZeroWordInsertionTestEnable{3, 2, 1};
inline constexpr CommandField kHighPrecisionOffsetsEnable{3, 19, 1};
inline constexpr CommandField kLog2MaxTransformSkipSize{3, 20, 3};
inline constexpr CommandField kCrossComponentPredictionEnable{3, 23, 1};
inline constexpr CommandField kCabacBypassAlignmentEnable{3, 24, 1};
inline constexpr CommandField kPersistentRiceAdaptationEnable{3, 25, 1};
inline constexpr CommandField kIntraSmoothingDisable{3, 26, 1};
inline constexpr CommandField kExplicitRdpcmEnable{3, 27, 1};
inline constexpr CommandField kImplicitRdpcmEnable{3, 28, 1};
inline constexpr CommandField kTransformSkipContextEnable{3, 29, 1};
inline constexpr CommandField kTransformSkipRotationEnable{3, 30, 1};
inline constexpr CommandField kSpsRangeExtensionEnable{3, 31, 1};
inline constexpr CommandField kSampleAdaptiveOffsetEnable{4, 3, 1};
inline constexpr CommandField kPcmEnable{4, 4, 1};
inline constexpr CommandField kCuQpDeltaEnable{4, 5, 1};
inline constexpr CommandField kMaxDqpDepth{4, 6, 2};
inline constexpr CommandField kPcmLoopFilterDisable{4, 8, 1};
inline constexpr CommandField kConstrainedIntraPrediction{4, 9, 1};
inline constexpr CommandField kLog2ParallelMergeLevel{4, 10, 3};
inline constexpr CommandField kSignDataHiding{4, 13, 1};
inline constexpr CommandField kLoopFilterEnable{4, 15, 1};
inline constexpr CommandField kEntropyCodingSyncEnable{4, 16, 1};
inline constexpr CommandField kTilingEnable{4, 17, 1};
inline constexpr CommandField kWeightedBipredicationEnable{4, 18, 1};
inline constexpr CommandField kWeightedPredicationEnable{4, 19, 1};
inline constexpr CommandField kFieldPic{4, 20, 1};
inline constexpr CommandField kTopField{4, 21, 1};
inline constexpr CommandField kTransformSkipEnable{4, 22, 1};
inline constexpr CommandField kAmpEnable{4, 23, 1};
inline constexpr CommandField kTransquantBypassEnable{4, 25, 1};
inline constexpr CommandField kStrongIntraSmoothingEnable{4, 26, 1};
inline constexpr CommandField kCuPacketStructure{4, 27, 1};
inline constexpr uint32_t kCuPacketStructure_Vme = 0u;
inline constexpr uint32_t kCuPacketStructure_Extenc = 1u;
inline constexpr CommandField kPictureCbQpOffset{5, 0, 5};
inline constexpr CommandField kPictureCrQpOffset{5, 5, 5};
inline constexpr CommandField kIntraMaxTransformHierarchyDepth{5, 10, 3};
inline constexpr CommandField kInterMaxTransformHierarchyDepth{5, 13, 3};
inline constexpr CommandField kChromaPcmSampleBitDepth{5, 16, 4};
inline constexpr CommandField kLumaPcmSampleBitDepth{5, 20, 4};
inline constexpr CommandField kChromaBitDepth{5, 24, 3};
inline constexpr uint32_t kChromaBitDepth_8Bit = 0u;
inline constexpr uint32_t kChromaBitDepth_9Bit = 1u;
inline constexpr uint32_t kChromaBitDepth_10Bit = 2u;
inline constexpr uint32_t kChromaBitDepth_11Bit = 3u;
inline constexpr uint32_t kChromaBitDepth_12Bit = 4u;
inline constexpr CommandField kLumaBitDepth{5, 27, 3};
inline constexpr uint32_t kLumaBitDepth_8Bit = 0u;
inline constexpr uint32_t kLumaBitDepth_9Bit = 1u;
inline constexpr uint32_t kLumaBitDepth_10Bit = 2u;
inline constexpr uint32_t kLumaBitDepth_11Bit = 3u;
inline constexpr uint32_t kLumaBitDepth_12Bit = 4u;
inline constexpr CommandField kLcuMaxBitSizeAllowed{6, 0, 16};
inline constexpr CommandField kNonFirstPass{6, 16, 1};
inline constexpr CommandField kLcuMaxSizeReport{6, 24, 1};
inline constexpr CommandField kFrameBitrateMaxReport{6, 25, 1};
inline constexpr CommandField kFrameBitrateMinReport{6, 26, 1};
inline constexpr CommandField kLoadBitstreamPointerPerSlice{6, 29, 1};
inline constexpr CommandField kFrameBitrateMax{7, 0, 14};
inline constexpr CommandField kFrameBitrateMaxUnit{7, 31, 1};
inline constexpr CommandField kFrameBitrateMin{8, 0, 14};
inline constexpr CommandField kFrameBitrateMinUnit{8, 31, 1};
inline constexpr CommandField kFrameBitrateMinDelta{9, 0, 15};
inline constexpr CommandField kFrameBitrateMaxDelta{9, 16, 15};
inline constexpr CommandField kFrameDeltaQpMax{10, 0, 64};
inline constexpr CommandField kFrameDeltaQpMin{12, 0, 64};
inline constexpr CommandField kFrameDeltaQpMaxRange{14, 0, 64};
inline constexpr CommandField kFrameDeltaQpMinRange{16, 0, 64};
inline constexpr CommandField kMinimumFrameSize{18, 0, 16};
inline constexpr CommandField kMinimumFrameSizeUnits{18, 30, 2};
inline constexpr uint32_t kMinimumFrameSizeUnits_4kb = 0u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16kb = 1u;
inline constexpr uint32_t kMinimumFrameSizeUnits_CompatibilityMode = 2u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16Bytes = 3u;
inline constexpr CommandField kFractionalQpInput{19, 0, 3};
inline constexpr CommandField kFractionalQpOffset{19, 3, 3};
inline constexpr CommandField kRhoDomainRateControlEnable{19, 6, 1};
inline constexpr CommandField kFractionalQpAdjustmentEnable{19, 7, 1};
inline constexpr CommandField kRhoDomainFrameLevelQp{19, 8, 6};
inline constexpr CommandField kPakDynamicSliceModeEnable{19, 14, 1};
inline constexpr CommandField kNoOutputOfPriorPics{19, 15, 1};
inline constexpr CommandField kFirstSliceSegmentInPic{19, 16, 1};
inline constexpr CommandField kNalUnitType{19, 17, 1};
inline constexpr CommandField kSlicePicParameterSetId{19, 18, 6};
inline constexpr CommandField kSseEnable{19, 24, 1};
inline constexpr CommandField kRdoqEnable{19, 25, 1};
inline constexpr CommandField kNumberOfLcusInnormalSliceSizeConformanceMode{19, 26, 2};
inline constexpr CommandField kIntraTuCountBasedRdoqDisable{20, 6, 1};
inline constexpr CommandField kSliceSizeThreshold{21, 0, 32};
inline constexpr CommandField kTargetSliceSize{22, 0, 32};
inline constexpr CommandField kClass0SseThreshold0{23, 0, 16};
inline constexpr CommandField kClass0SseThreshold1{23, 16, 16};
inline constexpr CommandField kSseThresholdsForClass18{24, 0, 256};
inline constexpr CommandField kCbQpOffsetList0{32, 0, 5};
inline constexpr CommandField kCbQpOffsetList1{32, 5, 5};
inline constexpr CommandField kCbQpOffsetList2{32, 10, 5};
inline constexpr CommandField kCbQpOffsetList3{32, 15, 5};
inline constexpr CommandField kCbQpOffsetList4{32, 20, 5};
inline constexpr CommandField kCbQpOffsetList5{32, 25, 5};
inline constexpr CommandField kCrQpOffsetList0{33, 0, 5};
inline constexpr CommandField kCrQpOffsetList1{33, 5, 5};
inline constexpr CommandField kCrQpOffsetList2{33, 10, 5};
inline constexpr CommandField kCrQpOffsetList3{33, 15, 5};
inline constexpr CommandField kCrQpOffsetList4{33, 20, 5};
inline constexpr CommandField kCrQpOffsetList5{33, 25, 5};
inline constexpr CommandField kRdoqIntraTuThreshold{37, 0, 16};
}  // namespace hcp_pic_state
namespace hcp_pipe_buf_addr_state {   // HCP_PIPE_BUF_ADDR_STATE, gen110
inline constexpr uint32_t kHeader = 0x73820000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 121;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDecodedPictureAddress{1, 0, 64};
inline constexpr CommandField kDecodedPictureAddressAttributes{3, 0, 32};
inline constexpr CommandField kDeblockingFilterLineBufferAddress{4, 0, 64};
inline constexpr CommandField kDeblockingFilterLineBufferAddressAttributes{6, 0, 32};
inline constexpr CommandField kDeblockingFilterTileLineBufferAddress{7, 0, 64};
inline constexpr CommandField kDeblockingFilterTileLineBufferAddressAttributes{9, 0, 32};
inline constexpr CommandField kDeblockingFilterTileColumnBufferAddress{10, 0, 64};
inline constexpr CommandField kDeblockingFilterTileColumnBufferAddressAttributes{12, 0, 32};
inline constexpr CommandField kMetadataLineBufferAddress{13, 0, 64};
inline constexpr CommandField kMetadataLineBufferAddressAttributes{15, 0, 32};
inline constexpr CommandField kMetadataTileLineBufferAddress{16, 0, 64};
inline constexpr CommandField kMetadataTileLineBufferAddressAttributes{18, 0, 32};
inline constexpr CommandField kMetadataTileColumnBufferAddress{19, 0, 64};
inline constexpr CommandField kMetadataTileColumnBufferAddressAttributes{21, 0, 32};
inline constexpr CommandField kSaoLineBufferAddress{22, 0, 64};
inline constexpr CommandField kSaoLineBufferAddressAttributes{24, 0, 32};
inline constexpr CommandField kSaoTileLineBufferAddress{25, 0, 64};
inline constexpr CommandField kSaoTileLineBufferAddressAttributes{27, 0, 32};
inline constexpr CommandField kSaoTileColumnBufferAddress{28, 0, 64};
inline constexpr CommandField kSaoTileColumnBufferAddressAttributes{30, 0, 32};
inline constexpr CommandField kCurrentMvTemporalBufferAddress{31, 0, 64};
inline constexpr CommandField kCurrentMvTemporalBufferAddressAttributes{33, 0, 32};
inline constexpr CommandField kReferencePictureAddressAttributes{53, 0, 32};
inline constexpr CommandField kOriginalUncompressedPictureSourceAddress{54, 0, 64};
inline constexpr CommandField kOriginalUncompressedPictureSourceAddressAttributes{56, 0, 32};
inline constexpr CommandField kStreamOutDataDestinationAddress{57, 0, 64};
inline constexpr CommandField kStreamOutDataDestinationAddressAttributes{59, 0, 32};
inline constexpr CommandField kDecodedPictureStatusBufferAddress{60, 0, 64};
inline constexpr CommandField kDecodedPictureStatusBufferAddressAttributes{62, 0, 32};
inline constexpr CommandField kLcuIldbStreamOutBufferAddress{63, 0, 64};
inline constexpr CommandField kLcuIldbStreamOutBufferAddressAttributes{65, 0, 32};
inline constexpr CommandField kCollocatedMvTemporalBufferAddressAttributes{82, 0, 32};
inline constexpr CommandField kVp9ProbabilityBufferAddress{83, 0, 64};
inline constexpr CommandField kVp9ProbabilityBufferAddressAttributes{85, 0, 32};
inline constexpr CommandField kVp9SegmentIdBufferAddress{86, 0, 64};
inline constexpr CommandField kVp9SegmentIdBufferAddressAttributes{88, 0, 32};
inline constexpr CommandField kVp9HvdLineRowStoreBufferAddress{89, 0, 64};
inline constexpr CommandField kVp9HvdLineRowStoreBufferAddressAttributes{91, 0, 32};
inline constexpr CommandField kVp9HvdTileRowStoreBufferAddress{92, 0, 64};
inline constexpr CommandField kVp9HvdTileRowStoreBufferAddressAttributes{94, 0, 32};
inline constexpr CommandField kSaoStreamOutDataDestinationBufferBaseAddress{95, 0, 64};
inline constexpr CommandField kSaoStreamOutDataDestinationBufferAddressAttributes{97, 0, 32};
inline constexpr CommandField kFrameStatisticsStreamOutDataDestinationBufferBaseAddress{98, 0, 64};
inline constexpr CommandField kFrameStatisticsStreamOutDataDestinationBufferAddressAttributes{100, 0, 32};
inline constexpr CommandField kSseSourcePixelRowStoreBufferBaseAddress{101, 0, 64};
inline constexpr CommandField kSseSourcePixelRowStoreBufferAddressAttributes{103, 0, 32};
inline constexpr CommandField kHcpScalabilitySliceStateBufferBaseAddress{104, 0, 64};
inline constexpr CommandField kHcpScalabilitySliceStateBufferAddressAttributes{106, 0, 32};
inline constexpr CommandField kHcpScalabilityCabacDecodedSyntaxElementsBufferBaseAddress{107, 0, 64};
inline constexpr CommandField kHcpScalabilityCabacDecodedSyntaxElementsBufferAddressAttributes{109, 0, 32};
inline constexpr CommandField kMvUpperRightColumnStoreBufferBaseAddress{110, 0, 64};
inline constexpr CommandField kMvUpperRightColumnStoreBufferAddressAttributes{112, 0, 32};
inline constexpr CommandField kIntraPredictionUpperRightColumnStoreBufferBaseAddress{113, 0, 64};
inline constexpr CommandField kIntraPredictionUpperRightColumnStoreBufferAddressAttributes{115, 0, 32};
inline constexpr CommandField kIntraPredictionLeftReconColumnStoreBufferBaseAddress{116, 0, 64};
inline constexpr CommandField kIntraPredictionLeftReconColumnStoreBufferAddressAttributes{118, 0, 32};
inline constexpr CommandField kHcpScalabilityCabacDecodedSyntaxElementsBufferMaxAddress{119, 0, 64};
inline constexpr CommandGroup kGroup0{37, 0, 64, 8};
inline constexpr CommandField kGroup0ReferencePictureAddress{0, 0, 64};
inline constexpr CommandGroup kGroup1{66, 0, 64, 8};
inline constexpr CommandField kGroup1CollocatedMvTemporalBufferAddress{0, 0, 64};
}  // namespace hcp_pipe_buf_addr_state
namespace hcp_pipe_mode_select {   // HCP_PIPE_MODE_SELECT, gen110
inline constexpr uint32_t kHeader = 0x73800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kCodecSelect{1, 0, 1};
inline constexpr uint32_t kCodecSelect_Decode = 0u;
inline constexpr uint32_t kCodecSelect_Encode = 1u;
inline constexpr CommandField kDeblockerStreamOutEnable{1, 1, 1};
inline constexpr CommandField kPakPipelineStreamOutEnable{1, 2, 1};
inline constexpr CommandField kPicStatusErrorReportEnable{1, 3, 1};
inline constexpr CommandField kCodecStandardSelect{1, 5, 3};
inline constexpr uint32_t kCodecStandardSelect_Hevc = 0u;
inline constexpr uint32_t kCodecStandardSelect_Vp9 = 1u;
inline constexpr CommandField kAdvancedRateControlEnable{1, 9, 1};
inline constexpr CommandField kVdencMode{1, 10, 1};
inline constexpr uint32_t kVdencMode_MbencMode = 0u;
inline constexpr uint32_t kVdencMode_VdencMode = 1u;
inline constexpr CommandField kRdoqEnable{1, 11, 1};
inline constexpr CommandField kPakFrameLevelStreamOutEnable{1, 12, 1};
inline constexpr CommandField kMultiEngineMode{1, 13, 2};
inline constexpr CommandField kPipeWorkingMode{1, 15, 2};
inline constexpr uint32_t kPipeWorkingMode_LegacyDecoderEncoderMode = 0u;
inline constexpr uint32_t kPipeWorkingMode_CabacFeOnlyDecodeMode = 1u;
inline constexpr uint32_t kPipeWorkingMode_DecoderBeOnlyOrEncoderMode = 2u;
inline constexpr CommandField kMediaSoftResetCounter{2, 0, 32};
inline constexpr CommandField kPicStatusErrorReportId{3, 0, 32};
}  // namespace hcp_pipe_mode_select
namespace hcp_qm_state {   // HCP_QM_STATE, gen110
inline constexpr uint32_t kHeader = 0x73840000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 18;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPredictionType{1, 0, 1};
inline constexpr uint32_t kPredictionType_Intra = 0u;
inline constexpr uint32_t kPredictionType_Inter = 1u;
inline constexpr CommandField kSizeid{1, 1, 2};
inline constexpr uint32_t kSizeid_4x4 = 0u;
inline constexpr uint32_t kSizeid_8x8 = 1u;
inline constexpr uint32_t kSizeid_16x16 = 2u;
inline constexpr uint32_t kSizeid_32x32 = 3u;
inline constexpr CommandField kColorComponent{1, 3, 2};
inline constexpr uint32_t kColorComponent_Luma = 0u;
inline constexpr uint32_t kColorComponent_ChromaCb = 1u;
inline constexpr uint32_t kColorComponent_ChromaCr = 2u;
inline constexpr CommandField kDcCoefficient{1, 5, 8};
inline constexpr CommandGroup kGroup0{2, 0, 8, 64};
inline constexpr CommandField kGroup0QuantizerMatrix8x8{0, 0, 8};
}  // namespace hcp_qm_state
namespace hcp_rdoq_state {   // HCP_RDOQ_STATE, gen110
inline constexpr uint32_t kHeader = 0x73950000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 9;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIntraRdoq{1, 0, 1};
inline constexpr CommandField kInterRdoq{1, 1, 1};
inline constexpr CommandGroup kGroup0{2, 0, 16, 26};
inline constexpr CommandField kGroup0LambdaIntraLuma{0, 0, 16};
inline constexpr CommandGroup kGroup1{15, 0, 16, 26};
inline constexpr CommandField kGroup1LambdaIntraChroma{0, 0, 16};
inline constexpr CommandGroup kGroup2{28, 0, 16, 26};
inline constexpr CommandField kGroup2LambdaInterLuma{0, 0, 16};
inline constexpr CommandGroup kGroup3{41, 0, 16, 26};
inline constexpr CommandField kGroup3LambdaInterChroma{0, 0, 16};
}  // namespace hcp_rdoq_state
namespace hcp_ref_idx_state {   // HCP_REF_IDX_STATE, gen90
inline constexpr uint32_t kHeader = 0x73920000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 18;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kReferencePictureListSelect{1, 0, 1};
inline constexpr CommandField kNumberOfReferenceIndexesActive{1, 1, 4};
inline constexpr CommandGroup kGroup0{2, 0, 32, 16};
inline constexpr CommandField kGroup0ReferenceListEntry{0, 0, 32};
}  // namespace hcp_ref_idx_state
namespace hcp_slice_state {   // HCP_SLICE_STATE, gen110
inline constexpr uint32_t kHeader = 0x73940000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSliceHorizontalPosition{1, 0, 10};
inline constexpr CommandField kSliceVerticalPosition{1, 16, 10};
inline constexpr CommandField kNextSliceHorizontalPosition{2, 0, 10};
inline constexpr CommandField kNextSliceVerticalPosition{2, 16, 11};
inline constexpr CommandField kSliceType{3, 0, 2};
inline constexpr uint32_t kSliceType_BSlice = 0u;
inline constexpr uint32_t kSliceType_PSlice = 1u;
inline constexpr uint32_t kSliceType_ISlice = 2u;
inline constexpr CommandField kLastSlice{3, 2, 1};
inline constexpr CommandField kSliceQpSign{3, 3, 1};
inline constexpr CommandField kDependentSlice{3, 4, 1};
inline constexpr CommandField kSliceTemporalMvpEnable{3, 5, 1};
inline constexpr CommandField kSliceQp{3, 6, 6};
inline constexpr CommandField kSliceCbQpOffset{3, 12, 5};
inline constexpr uint32_t kSliceCbQpOffset_12 = 20u;
inline constexpr uint32_t kSliceCbQpOffset_11 = 21u;
inline constexpr uint32_t kSliceCbQpOffset_10 = 22u;
inline constexpr uint32_t kSliceCbQpOffset_9 = 23u;
inline constexpr uint32_t kSliceCbQpOffset_8 = 24u;
inline constexpr uint32_t kSliceCbQpOffset_7 = 25u;
inline constexpr uint32_t kSliceCbQpOffset_6 = 26u;
inline constexpr uint32_t kSliceCbQpOffset_5 = 27u;
inline constexpr uint32_t kSliceCbQpOffset_4 = 28u;
inline constexpr uint32_t kSliceCbQpOffset_3 = 29u;
inline constexpr uint32_t kSliceCbQpOffset_2 = 30u;
inline constexpr uint32_t kSliceCbQpOffset_1 = 31u;
inline constexpr CommandField kSliceCrQpOffset{3, 17, 5};
inline constexpr uint32_t kSliceCrQpOffset_12 = 20u;
inline constexpr uint32_t kSliceCrQpOffset_11 = 21u;
inline constexpr uint32_t kSliceCrQpOffset_10 = 22u;
inline constexpr uint32_t kSliceCrQpOffset_9 = 23u;
inline constexpr uint32_t kSliceCrQpOffset_8 = 24u;
inline constexpr uint32_t kSliceCrQpOffset_7 = 25u;
inline constexpr uint32_t kSliceCrQpOffset_6 = 26u;
inline constexpr uint32_t kSliceCrQpOffset_5 = 27u;
inline constexpr uint32_t kSliceCrQpOffset_4 = 28u;
inline constexpr uint32_t kSliceCrQpOffset_3 = 29u;
inline constexpr uint32_t kSliceCrQpOffset_2 = 30u;
inline constexpr uint32_t kSliceCrQpOffset_1 = 31u;
inline constexpr CommandField kIntraRefFetchDisable{3, 22, 1};
inline constexpr CommandField kCuChromaQpOffsetEnable{3, 23, 1};
inline constexpr CommandField kLastSliceOfTile{3, 24, 1};
inline constexpr CommandField kSliceHeaderDisableDeblockingFilter{4, 0, 1};
inline constexpr CommandField kSliceTcOffsetDiv2{4, 1, 4};
inline constexpr CommandField kSliceBetaOffsetDiv2{4, 5, 4};
inline constexpr CommandField kSliceLoopFilterEnable{4, 10, 1};
inline constexpr CommandField kSliceSaoChroma{4, 11, 1};
inline constexpr CommandField kSliceSaoLuma{4, 12, 1};
inline constexpr CommandField kMvdL1Zero{4, 13, 1};
inline constexpr CommandField kLowDelay{4, 14, 1};
inline constexpr CommandField kCollocatedFromL0{4, 15, 1};
inline constexpr CommandField kLog2WeightDenominatorChroma{4, 16, 3};
inline constexpr CommandField kLog2WeightDenominatorLuma{4, 19, 3};
inline constexpr CommandField kCabacInit{4, 22, 1};
inline constexpr CommandField kMaxMergeIndex{4, 23, 3};
inline constexpr CommandField kCollocatedMvTemporalBufferIndex{4, 26, 3};
inline constexpr CommandField kSliceHeaderLength{5, 0, 16};
inline constexpr CommandField kRoundIntra{6, 20, 4};
inline constexpr uint32_t kRoundIntra_132 = 0u;
inline constexpr uint32_t kRoundIntra_232 = 1u;
inline constexpr uint32_t kRoundIntra_332 = 2u;
inline constexpr uint32_t kRoundIntra_432 = 3u;
inline constexpr uint32_t kRoundIntra_532 = 4u;
inline constexpr uint32_t kRoundIntra_632 = 5u;
inline constexpr uint32_t kRoundIntra_732 = 6u;
inline constexpr uint32_t kRoundIntra_832 = 7u;
inline constexpr uint32_t kRoundIntra_932 = 8u;
inline constexpr uint32_t kRoundIntra_1032 = 9u;
inline constexpr uint32_t kRoundIntra_1132 = 10u;
inline constexpr uint32_t kRoundIntra_1232 = 11u;
inline constexpr uint32_t kRoundIntra_1332 = 12u;
inline constexpr uint32_t kRoundIntra_1432 = 13u;
inline constexpr uint32_t kRoundIntra_1532 = 14u;
inline constexpr uint32_t kRoundIntra_1632 = 15u;
inline constexpr CommandField kRoundInter{6, 26, 4};
inline constexpr uint32_t kRoundInter_132 = 0u;
inline constexpr uint32_t kRoundInter_232 = 1u;
inline constexpr uint32_t kRoundInter_332 = 2u;
inline constexpr uint32_t kRoundInter_432 = 3u;
inline constexpr uint32_t kRoundInter_532 = 4u;
inline constexpr uint32_t kRoundInter_632 = 5u;
inline constexpr uint32_t kRoundInter_732 = 6u;
inline constexpr uint32_t kRoundInter_832 = 7u;
inline constexpr uint32_t kRoundInter_932 = 8u;
inline constexpr uint32_t kRoundInter_1032 = 9u;
inline constexpr uint32_t kRoundInter_1132 = 10u;
inline constexpr uint32_t kRoundInter_1232 = 11u;
inline constexpr uint32_t kRoundInter_1332 = 12u;
inline constexpr uint32_t kRoundInter_1432 = 13u;
inline constexpr uint32_t kRoundInter_1532 = 14u;
inline constexpr uint32_t kRoundInter_1632 = 15u;
inline constexpr CommandField kCabacZeroWordInsertionEnable{7, 1, 1};
inline constexpr CommandField kEmulationByteSliceInsertEnable{7, 2, 1};
inline constexpr CommandField kTailInsertionPresent{7, 8, 1};
inline constexpr CommandField kSliceDataInsertionPresent{7, 9, 1};
inline constexpr CommandField kHeaderInsertionPresent{7, 10, 1};
inline constexpr CommandField kIndirectPakBseDataStartOffset{8, 6, 23};
inline constexpr CommandField kTransformSkipLambda{9, 0, 16};
inline constexpr CommandField kForceSaoParametersToZero{9, 31, 1};
inline constexpr CommandField kTransformSkipNumberOfZeroCoeffsFactor0{10, 0, 8};
inline constexpr CommandField kTransformSkipNumberOfNonZeroCoeffsFactor0{10, 8, 8};
inline constexpr CommandField kTransformSkipNumberOfZeroCoeffsFactor1{10, 16, 8};
inline constexpr CommandField kTransformSkipNumberOfNonZeroCoeffsFactor1{10, 24, 8};
}  // namespace hcp_slice_state
namespace hcp_surface_state {   // HCP_SURFACE_STATE, gen110
inline constexpr uint32_t kHeader = 0x73810000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfacePitch{1, 0, 17};
inline constexpr CommandField kSurfaceId{1, 28, 4};
inline constexpr uint32_t kSurfaceId_CurrentDecodedPicture = 0u;
inline constexpr uint32_t kSurfaceId_SourceInputPicture = 1u;
inline constexpr uint32_t kSurfaceId_PrevReferencePicture = 2u;
inline constexpr uint32_t kSurfaceId_GoldenReferencePicture = 3u;
inline constexpr uint32_t kSurfaceId_AltrefReferencePicture = 4u;
inline constexpr CommandField kYOffsetForUCb{2, 0, 15};
inline constexpr CommandField kSurfaceFormat{2, 27, 5};
inline constexpr uint32_t kSurfaceFormat_Yuy2 = 0u;
inline constexpr uint32_t kSurfaceFormat_Rgb8 = 1u;
inline constexpr uint32_t kSurfaceFormat_Ayuv4444 = 2u;
inline constexpr uint32_t kSurfaceFormat_P010variant = 3u;
inline constexpr uint32_t kSurfaceFormat_Planar4208 = 4u;
inline constexpr uint32_t kSurfaceFormat_YcrcbSwapy = 5u;
inline constexpr uint32_t kSurfaceFormat_YcrcbSwapuv = 6u;
inline constexpr uint32_t kSurfaceFormat_YcrcbSwapuvy = 7u;
inline constexpr uint32_t kSurfaceFormat_Y216Y210 = 8u;
inline constexpr uint32_t kSurfaceFormat_Rgb10 = 9u;
inline constexpr uint32_t kSurfaceFormat_Y410 = 10u;
inline constexpr uint32_t kSurfaceFormat_Nv21Planar4208 = 11u;
inline constexpr uint32_t kSurfaceFormat_Y416 = 12u;
inline constexpr uint32_t kSurfaceFormat_P010 = 13u;
inline constexpr uint32_t kSurfaceFormat_P016 = 14u;
inline constexpr uint32_t kSurfaceFormat_Y216variant = 17u;
inline constexpr uint32_t kSurfaceFormat_Y416variant = 18u;
inline constexpr uint32_t kSurfaceFormat_Yuy2variant = 19u;
inline constexpr uint32_t kSurfaceFormat_Ayuv4444variant = 20u;
inline constexpr CommandField kDefaultAlphaValue{3, 0, 16};
inline constexpr CommandField kYOffsetForVCr{3, 16, 16};
}  // namespace hcp_surface_state
namespace hcp_tile_coding {   // HCP_TILE_CODING, gen110
inline constexpr uint32_t kHeader = 0x73950000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 14;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kTileColumnPosition{2, 0, 10};
inline constexpr CommandField kTileRowPosition{2, 16, 10};
inline constexpr CommandField kLastTileOfColumn{2, 31, 1};
inline constexpr CommandField kTileHeightInMinimumCodingBlockSize{3, 0, 11};
inline constexpr CommandField kTileWidthInMinimumCodingBlockSize{3, 16, 11};
inline constexpr CommandField kSaoParameterOffset{4, 0, 32};
inline constexpr CommandField kBitstreamByteOffset{4, 6, 26};
inline constexpr CommandField kPakFrameStatisticsOffset{5, 6, 26};
inline constexpr CommandField kCuLevelStreamOutOffset{6, 6, 26};
inline constexpr CommandField kSliceSizeStreamOutOffset{7, 6, 26};
inline constexpr CommandField kCuRecordOffset{8, 6, 26};
inline constexpr CommandField kSseRowStoreOffset{9, 6, 26};
inline constexpr CommandField kSaoRowStoreOffset{10, 6, 26};
inline constexpr CommandField kTileSizeStreamOutOffset{11, 6, 26};
inline constexpr CommandField kVp9ProbabilityCounterStreamOutOffset{12, 6, 26};
inline constexpr CommandField kHcpScalabilitySynchronizeBufferBaseAddress{13, 0, 64};
inline constexpr CommandField kHcpScalabilitySynchronizeBufferAttributes{15, 0, 32};
}  // namespace hcp_tile_coding
namespace hcp_tile_state {   // HCP_TILE_STATE, gen110
inline constexpr uint32_t kHeader = 0x73910000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 17;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kMediaInstructionCommand{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kNumberOfTileRows{1, 0, 5};
inline constexpr CommandField kNumberOfTileColumns{1, 5, 5};
inline constexpr CommandField kCtbColumnPositionMsb{13, 0, 64};
inline constexpr CommandField kCtbRowPositionMsb{15, 0, 64};
inline constexpr CommandGroup kGroup0{2, 0, 32, 5};
inline constexpr CommandField kGroup0ColumnPosition{0, 0, 32};
inline constexpr CommandGroup kGroup1{7, 0, 32, 6};
inline constexpr CommandField kGroup1RowPosition{0, 0, 32};
}  // namespace hcp_tile_state
namespace hcp_vp9_pak_object {   // HCP_VP9_PAK_OBJECT, gen110
inline constexpr uint32_t kHeader = 0x73B50000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSplitCodingUnitFlagX0Y0{1, 0, 21};
inline constexpr CommandField kCuCount{1, 24, 6};
inline constexpr CommandField kLastSbOfTile{1, 31, 1};
inline constexpr CommandField kCurrentSbXAddress{2, 0, 16};
inline constexpr CommandField kCurrentSbYAddress{2, 16, 16};
inline constexpr CommandField kSseClassid32x320{4, 0, 4};
inline constexpr CommandField kSseClassid32x321{4, 4, 4};
inline constexpr CommandField kSseClassid32x322{4, 8, 4};
inline constexpr CommandField kSseClassid32x323{4, 12, 4};
inline constexpr CommandField kLcuForceZeroCoeff{4, 16, 1};
}  // namespace hcp_vp9_pak_object
namespace hcp_vp9_pic_state {   // HCP_VP9_PIC_STATE, gen110
inline constexpr uint32_t kHeader = 0x73B00000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 42;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kFrameWidth{1, 0, 14};
inline constexpr CommandField kFrameHeight{1, 16, 14};
inline constexpr CommandField kFrameType{2, 0, 1};
inline constexpr uint32_t kFrameType_KeyFrame = 0u;
inline constexpr uint32_t kFrameType_InterFrame = 1u;
inline constexpr CommandField kAdaptProbabilities{2, 1, 1};
inline constexpr CommandField kIntraOnly{2, 2, 1};
inline constexpr CommandField kAllowHiPrecisionMv{2, 3, 1};
inline constexpr CommandField kMotionCompensationFilterType{2, 4, 3};
inline constexpr uint32_t kMotionCompensationFilterType_EightTap = 0u;
inline constexpr uint32_t kMotionCompensationFilterType_EightTapSmooth = 1u;
inline constexpr uint32_t kMotionCompensationFilterType_EightTapSharp = 2u;
inline constexpr uint32_t kMotionCompensationFilterType_Bilinear = 3u;
inline constexpr uint32_t kMotionCompensationFilterType_Switchable = 4u;
inline constexpr CommandField kReferenceFrameSignBias{2, 7, 3};
inline constexpr CommandField kUsePrevInFindMvReferences{2, 10, 1};
inline constexpr CommandField kHybridPredictionMode{2, 11, 1};
inline constexpr CommandField kSelectableTxMode{2, 12, 1};
inline constexpr CommandField kLastFrameType{2, 13, 1};
inline constexpr uint32_t kLastFrameType_KeyFrame = 0u;
inline constexpr uint32_t kLastFrameType_NonKeyFrame = 1u;
inline constexpr CommandField kRefreshFrameContextEnable{2, 14, 1};
inline constexpr CommandField kErrorResilientModeEnable{2, 15, 1};
inline constexpr CommandField kFrameParallelDecodingModeEnable{2, 16, 1};
inline constexpr CommandField kFilterLevel{2, 17, 6};
inline constexpr CommandField kSharpnessLevel{2, 23, 3};
inline constexpr CommandField kSegmentationEnable{2, 26, 1};
inline constexpr CommandField kSegmentationUpdateMap{2, 27, 1};
inline constexpr CommandField kSegmentationTemporalUpdate{2, 28, 1};
inline constexpr CommandField kLosslessMode{2, 29, 1};
inline constexpr CommandField kSegmentIdStreamOutEnable{2, 30, 1};
inline constexpr CommandField kSegmentIdStreamInEnable{2, 31, 1};
inline constexpr CommandField kLog2TileColumn{3, 0, 4};
inline constexpr uint32_t kLog2TileColumn_1TileColumn = 0u;
inline constexpr uint32_t kLog2TileColumn_2TileColumn = 1u;
inline constexpr uint32_t kLog2TileColumn_4TileColumn = 2u;
inline constexpr uint32_t kLog2TileColumn_8TileColumn = 3u;
inline constexpr uint32_t kLog2TileColumn_16TileColumn = 4u;
inline constexpr uint32_t kLog2TileColumn_32TileColumn = 5u;
inline constexpr uint32_t kLog2TileColumn_64TileColumn = 6u;
inline constexpr CommandField kLog2TileRow{3, 8, 2};
inline constexpr uint32_t kLog2TileRow_1TileRow = 0u;
inline constexpr uint32_t kLog2TileRow_2TileRow = 1u;
inline constexpr uint32_t kLog2TileRow_4TileRow = 2u;
inline constexpr CommandField kSseEnable{3, 21, 1};
inline constexpr CommandField kChromaSamplingFormat{3, 22, 2};
inline constexpr uint32_t kChromaSamplingFormat_Format420 = 0u;
inline constexpr uint32_t kChromaSamplingFormat_Format422 = 1u;
inline constexpr uint32_t kChromaSamplingFormat_Format444 = 2u;
inline constexpr CommandField kBitDepth{3, 24, 4};
inline constexpr uint32_t kBitDepth_8Bit = 0u;
inline constexpr uint32_t kBitDepth_10Bit = 2u;
inline constexpr uint32_t kBitDepth_12Bit = 4u;
inline constexpr CommandField kProfileLevel{3, 28, 4};
inline constexpr uint32_t kProfileLevel_Profile0 = 0u;
inline constexpr uint32_t kProfileLevel_Profile1 = 1u;
inline constexpr uint32_t kProfileLevel_Profile2 = 2u;
inline constexpr uint32_t kProfileLevel_Profile3 = 3u;
inline constexpr CommandField kVerticalScaleFactorForLast{4, 0, 16};
inline constexpr CommandField kHorizontalScaleFactorForLast{4, 16, 16};
inline constexpr CommandField kVerticalScaleFactorForGolden{5, 0, 16};
inline constexpr CommandField kHorizontalScaleFactorForGolden{5, 16, 16};
inline constexpr CommandField kVerticalScaleFactorForAltref{6, 0, 16};
inline constexpr CommandField kHorizontalScaleFactorForAltref{6, 16, 16};
inline constexpr CommandField kLastFrameWidth{7, 0, 14};
inline constexpr CommandField kLastFrameHeight{7, 16, 14};
inline constexpr CommandField kGoldenFrameWidth{8, 0, 14};
inline constexpr CommandField kGoldenFrameHeight{8, 16, 14};
inline constexpr CommandField kAltrefFrameWidth{9, 0, 14};
inline constexpr CommandField kAltrefFrameHeight{9, 16, 14};
inline constexpr CommandField kUncompressedHeaderLength{10, 0, 8};
inline constexpr CommandField kFirstPartitionSize{10, 16, 16};
inline constexpr CommandField kMotionCompScalingEnable{11, 1, 1};
inline constexpr CommandField kCompressedHeaderBinCount{13, 0, 16};
inline constexpr CommandField kLumaAcQIndexDelta{13, 16, 8};
inline constexpr CommandField kTailInsertionEnable{13, 24, 1};
inline constexpr CommandField kHeaderInsertionEnable{13, 25, 1};
inline constexpr CommandField kChromaAcQIndexDelta{14, 0, 5};
inline constexpr CommandField kChromaDcQIndexDelta{14, 8, 5};
inline constexpr CommandField kLumaDcQIndexDelta{14, 16, 5};
inline constexpr CommandField kLfRefDelta0{15, 0, 7};
inline constexpr CommandField kLfRefDelta1{15, 8, 7};
inline constexpr CommandField kLfRefDelta2{15, 16, 7};
inline constexpr CommandField kLfRefDelta3{15, 24, 7};
inline constexpr CommandField kLfModeDelta0{16, 0, 7};
inline constexpr CommandField kLfModeDelta1{16, 8, 7};
inline constexpr CommandField kBitOffsetForLfRefDelta{17, 0, 16};
inline constexpr CommandField kBitOffsetForLfModeDelta{17, 16, 16};
inline constexpr CommandField kBitOffsetForQindex{18, 0, 16};
inline constexpr CommandField kBitOffsetForLfLevel{18, 16, 16};
inline constexpr CommandField kNonFirstPass{19, 16, 1};
inline constexpr CommandField kVdencPakOnlyPass{19, 17, 1};
inline constexpr CommandField kFrameBitrateMaxReport{19, 25, 1};
inline constexpr CommandField kFrameBitrateMinReport{19, 26, 1};
inline constexpr CommandField kFrameBitrateMax{20, 0, 14};
inline constexpr CommandField kFrameBitrateMaxUnit{20, 31, 1};
inline constexpr CommandField kFrameBitrateMin{21, 0, 14};
inline constexpr CommandField kFrameBitrateMinUnit{21, 31, 1};
inline constexpr CommandField kFrameDeltaQindexMax{22, 0, 64};
inline constexpr CommandField kFrameDeltaQindexMin{24, 0, 32};
inline constexpr CommandField kFrameDeltaLfmax{25, 0, 64};
inline constexpr CommandField kFrameDeltaLfmin{27, 0, 32};
inline constexpr CommandField kFrameDeltaQindexLfmaxRange{28, 0, 64};
inline constexpr CommandField kFrameDeltaQindexLfminRange{30, 0, 32};
inline constexpr CommandField kMinimumFrameSize{31, 0, 16};
inline constexpr CommandField kMinimumFrameSizeUnits{31, 30, 2};
inline constexpr uint32_t kMinimumFrameSizeUnits_4kb = 0u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16kb = 1u;
inline constexpr uint32_t kMinimumFrameSizeUnits_ComaptibilityMode = 2u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16Bytes = 3u;
inline constexpr CommandField kBitOffsetForFirstPartitionSize{32, 0, 16};
inline constexpr CommandField kClass0SseThreshold0{33, 0, 16};
inline constexpr CommandField kClass0SseThreshold1{33, 16, 16};
inline constexpr CommandGroup kGroup0{34, 0, 32, 8};
inline constexpr CommandField kGroup0SseThresholdForClass18{0, 0, 32};
}  // namespace hcp_vp9_pic_state
namespace hcp_vp9_segment_state {   // HCP_VP9_SEGMENT_STATE, gen110
inline constexpr uint32_t kHeader = 0x73B20000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 8;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSegmentId{1, 0, 3};
inline constexpr CommandField kSegmentSkipped{2, 0, 1};
inline constexpr CommandField kSegmentReference{2, 1, 2};
inline constexpr CommandField kSegmentReferenceEnable{2, 3, 1};
inline constexpr CommandField kFilterLevelRef0Mode0{3, 0, 6};
inline constexpr CommandField kFilterLevelRef0Mode1{3, 8, 6};
inline constexpr CommandField kFilterLevelRef1Mode0{3, 16, 6};
inline constexpr CommandField kFilterLevelRef1Mode1{3, 24, 6};
inline constexpr CommandField kFilterLevelRef2Mode0{4, 0, 6};
inline constexpr CommandField kFilterLevelRef2Mode1{4, 8, 6};
inline constexpr CommandField kFilterLevelRef3Mode0{4, 16, 6};
inline constexpr CommandField kFilterLevelRef3Mode1{4, 24, 6};
inline constexpr CommandField kLumaDcQuantScale{5, 0, 15};
inline constexpr CommandField kLumaAcQuantScale{5, 16, 15};
inline constexpr CommandField kChromaDcQuantScale{6, 0, 15};
inline constexpr CommandField kChromaAcQuantScale{6, 16, 15};
inline constexpr CommandField kSegmentQindexDelta{7, 0, 9};
inline constexpr CommandField kSegmentLfLevelDelta{7, 16, 7};
}  // namespace hcp_vp9_segment_state
namespace hcp_weightoffset_state {   // HCP_WEIGHTOFFSET_STATE, gen110
inline constexpr uint32_t kHeader = 0x73930000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 42;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kReferencePictureListSelect{1, 0, 1};
inline constexpr CommandGroup kGroup0{2, 0, 32, 16};
inline constexpr CommandField kGroup0LumaOffsets{0, 0, 32};
inline constexpr CommandGroup kGroup1{18, 0, 32, 16};
inline constexpr CommandField kGroup1ChromaOffsets{0, 0, 32};
inline constexpr CommandGroup kGroup2{34, 0, 32, 8};
inline constexpr CommandField kGroup2ChromaOffsetsExt{0, 0, 32};
}  // namespace hcp_weightoffset_state
namespace hevc_vp9_rdoq_state {   // HEVC_VP9_RDOQ_STATE, gen90
inline constexpr uint32_t kHeader = 0x73880000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 62;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHtqPerformanceFix1Disable{1, 30, 1};
inline constexpr CommandField kHtqPerformanceFix0Disable{1, 31, 1};
inline constexpr CommandGroup kGroup0{2, 0, 32, 32};
inline constexpr CommandField kGroup0IntraLumaLambda{0, 0, 32};
inline constexpr CommandGroup kGroup1{34, 0, 32, 32};
inline constexpr CommandField kGroup1IntraChromaLambda{0, 0, 32};
inline constexpr CommandGroup kGroup2{66, 0, 32, 32};
inline constexpr CommandField kGroup2InterLumaLambda{0, 0, 32};
inline constexpr CommandGroup kGroup3{98, 0, 32, 32};
inline constexpr CommandField kGroup3InterChromaLambda{0, 0, 32};
}  // namespace hevc_vp9_rdoq_state
namespace huc_cfg_state {   // HUC_CFG_STATE, gen90
inline constexpr uint32_t kHeader = 0x75830000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kP24c{1, 0, 1};
inline constexpr uint32_t kP24c_NormalOperation = 0u;
inline constexpr uint32_t kP24c_ForceReset = 1u;
}  // namespace huc_cfg_state
namespace huc_dmem_state {   // HUC_DMEM_STATE, gen90
inline constexpr uint32_t kHeader = 0x75820000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHucDataSourceAddress{1, 0, 64};
inline constexpr CommandField kHucDataSourceAddressAttributes{3, 0, 32};
inline constexpr CommandField kHucDataDestinationAddress{4, 6, 11};
inline constexpr CommandField kHucDataLength{5, 6, 11};
}  // namespace huc_dmem_state
namespace huc_imem_state {   // HUC_IMEM_STATE, gen90
inline constexpr uint32_t kHeader = 0x75810000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHucFirmwareDescriptor{4, 0, 8};
}  // namespace huc_imem_state
namespace huc_ind_obj_base_addr_state {   // HUC_IND_OBJ_BASE_ADDR_STATE, gen90
inline constexpr uint32_t kHeader = 0x75850000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 11;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHucIndirectStreamInObjectAddress{1, 0, 64};
inline constexpr CommandField kHucIndirectStreamInObjectAddressAttributes{3, 0, 32};
inline constexpr CommandField kHucIndirectStreamInObjectAccessUpperBound{4, 0, 64};
inline constexpr CommandField kHucIndirectStreamOutObjectAddress{6, 0, 64};
inline constexpr CommandField kHucIndirectStreamOutObjectAddressAttributes{8, 0, 32};
inline constexpr CommandField kHucIndirectStreamOutObjectAccessUpperBound{9, 0, 64};
}  // namespace huc_ind_obj_base_addr_state
namespace huc_pipe_mode_select {   // HUC_PIPE_MODE_SELECT, gen90
inline constexpr uint32_t kHeader = 0x75800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectStreamOutEnable{1, 4, 1};
inline constexpr CommandField kMediaSoftResetCounter{2, 0, 32};
}  // namespace huc_pipe_mode_select
namespace huc_start {   // HUC_START, gen90
inline constexpr uint32_t kHeader = 0x75A10000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kLastStreamObject{1, 0, 1};
}  // namespace huc_start
namespace huc_stream_object {   // HUC_STREAM_OBJECT, gen90
inline constexpr uint32_t kHeader = 0x75A00000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectStreamInDataLength{1, 0, 32};
inline constexpr CommandField kIndirectStreamInAddress{2, 0, 29};
inline constexpr CommandField kHucProcessing{2, 31, 1};
inline constexpr CommandField kIndirectStreamOutAddress{3, 0, 29};
inline constexpr CommandField kStartCodeByte0{4, 0, 8};
inline constexpr CommandField kStartCodeByte1{4, 8, 8};
inline constexpr CommandField kStartCodeByte2{4, 16, 8};
inline constexpr CommandField kStartCodeSearchEngine{4, 24, 1};
inline constexpr CommandField kEmulationPreventionByteRemoval{4, 25, 1};
inline constexpr CommandField kStreamOut{4, 26, 1};
inline constexpr CommandField kDrmLengthMode{4, 27, 2};
inline constexpr uint32_t kDrmLengthMode_StartCodeMode = 0u;
inline constexpr uint32_t kDrmLengthMode_LengthMode = 1u;
inline constexpr CommandField kHucBitstreamEnable{4, 29, 1};
}  // namespace huc_stream_object
namespace huc_virtual_addr_state {   // HUC_VIRTUAL_ADDR_STATE, gen90
inline constexpr uint32_t kHeader = 0x75840000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 49;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcode{0, 16, 7};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 96, 16};
inline constexpr CommandField kGroup0HucVirtualAddressRegion{0, 0, 96};
}  // namespace huc_virtual_addr_state
namespace mfc_avc_pak_object {   // MFC_AVC_PAK_OBJECT, gen90
inline constexpr uint32_t kHeader = 0x71490000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 12;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectPakMvDataLength{1, 0, 10};
inline constexpr CommandField kIndirectPakMvDataStartAddressOffset{2, 0, 29};
inline constexpr CommandGroup kGroup0{3, 0, 32, 8};
inline constexpr CommandField kGroup0InlineData{0, 0, 32};
inline constexpr CommandGroup kGroup1{12, 0, 32, 12};
inline constexpr CommandField kGroup1VdencModeInlineData{0, 0, 32};
}  // namespace mfc_avc_pak_object
namespace mfc_jpeg_huff_table_state {   // MFC_JPEG_HUFF_TABLE_STATE, gen90
inline constexpr uint32_t kHeader = 0x77430000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 176;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHuffTableId{1, 0, 1};
inline constexpr CommandField kDcTable{2, 0, 384};
inline constexpr CommandField kAcTable{14, 0, 5184};
}  // namespace mfc_jpeg_huff_table_state
namespace mfc_jpeg_scan_object {   // MFC_JPEG_SCAN_OBJECT, gen90
inline constexpr uint32_t kHeader = 0x77490000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMcuCount{1, 0, 26};
inline constexpr CommandField kRestartInterval{2, 0, 16};
inline constexpr CommandField kLastScan{2, 16, 1};
inline constexpr CommandField kHeadPresent{2, 17, 1};
inline constexpr CommandField kHuffmanDcTable{2, 18, 3};
inline constexpr CommandField kHuffmanAcTable{2, 22, 3};
}  // namespace mfc_jpeg_scan_object
namespace mfc_mpeg2_pak_object {   // MFC_MPEG2_PAK_OBJECT, gen70
inline constexpr uint32_t kHeader = 0x73490000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 9;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 32, 8};
inline constexpr CommandField kGroup0InlineData{0, 0, 32};
}  // namespace mfc_mpeg2_pak_object
namespace mfc_mpeg2_slicegroup_state {   // MFC_MPEG2_SLICEGROUP_STATE, gen70
inline constexpr uint32_t kHeader = 0x73430000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 8;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kStreamId{1, 0, 2};
inline constexpr CommandField kSliceId{1, 4, 4};
inline constexpr CommandField kIntraSliceFlag{1, 12, 1};
inline constexpr CommandField kIntraSlice{1, 13, 1};
inline constexpr CommandField kFirstSliceHeaderDisable{1, 14, 1};
inline constexpr CommandField kTailInsertionPresent{1, 15, 1};
inline constexpr CommandField kSliceDataInsertionPresent{1, 16, 1};
inline constexpr CommandField kHeaderInsertionPresent{1, 17, 1};
inline constexpr CommandField kCompressedBitstreamOutputDisable{1, 18, 1};
inline constexpr CommandField kLastSlice{1, 19, 1};
inline constexpr CommandField kMbTypeSkipConversionDisable{1, 20, 1};
inline constexpr CommandField kRateControlPanicType{1, 22, 1};
inline constexpr uint32_t kRateControlPanicType_QpPanic = 0u;
inline constexpr uint32_t kRateControlPanicType_CbpPanic = 1u;
inline constexpr CommandField kRateControlPanicEnable{1, 23, 1};
inline constexpr CommandField kRateControlStableTolerance{1, 24, 4};
inline constexpr CommandField kRateControlTriggleMode{1, 28, 2};
inline constexpr uint32_t kRateControlTriggleMode_AlwaysRateControl = 0u;
inline constexpr uint32_t kRateControlTriggleMode_GentleRateControl = 1u;
inline constexpr uint32_t kRateControlTriggleMode_LooseRateControl = 2u;
inline constexpr CommandField kResetRateControlCounter{1, 30, 1};
inline constexpr CommandField kRateControlCounterEnable{1, 31, 1};
inline constexpr CommandField kFirstMbXCount{2, 0, 8};
inline constexpr CommandField kFirstMbYCount{2, 8, 8};
inline constexpr CommandField kNextSliceGroupMbXCount{2, 16, 8};
inline constexpr CommandField kNextSliceGroupMbYCount{2, 24, 8};
inline constexpr CommandField kSliceGroupQp{3, 0, 6};
inline constexpr CommandField kSliceGroupSkip{3, 8, 1};
inline constexpr CommandField kIndirectPakBseDataStartAddress{4, 0, 29};
inline constexpr CommandField kGrowInit{5, 0, 4};
inline constexpr CommandField kGrowResistance{5, 4, 4};
inline constexpr CommandField kShrinkInit{5, 8, 4};
inline constexpr CommandField kShrinkResistance{5, 12, 4};
inline constexpr CommandField kQpMaxPositiveModifierMagnitude{5, 16, 8};
inline constexpr CommandField kQpMaxNegativeModifierMagnitude{5, 24, 8};
inline constexpr CommandField kCorrect1{6, 0, 4};
inline constexpr CommandField kCorrect2{6, 4, 4};
inline constexpr CommandField kCorrect3{6, 8, 4};
inline constexpr CommandField kCorrect4{6, 12, 4};
inline constexpr CommandField kCorrect5{6, 16, 4};
inline constexpr CommandField kCorrect6{6, 20, 4};
inline constexpr CommandField kCv0{7, 0, 4};
inline constexpr CommandField kCv1{7, 4, 4};
inline constexpr CommandField kCv2{7, 8, 4};
inline constexpr CommandField kCv3{7, 12, 4};
inline constexpr CommandField kCv4{7, 16, 4};
inline constexpr CommandField kCv5{7, 20, 4};
inline constexpr CommandField kCv6{7, 24, 4};
inline constexpr CommandField kCv7{7, 28, 4};
}  // namespace mfc_mpeg2_slicegroup_state
namespace mfd_avc_bsd_object {   // MFD_AVC_BSD_OBJECT, gen110
inline constexpr uint32_t kHeader = 0x71280000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 7;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectBsdDataLength{1, 0, 32};
inline constexpr CommandField kIndirectBsdDataStartAddress{2, 0, 29};
inline constexpr CommandField kInlineData{3, 0, 96};
}  // namespace mfd_avc_bsd_object
namespace mfd_avc_dpb_state {   // MFD_AVC_DPB_STATE, gen90
inline constexpr uint32_t kHeader = 0x71260000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 27;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 1, 16};
inline constexpr CommandField kGroup0NonExistingFrame{0, 0, 1};
inline constexpr uint32_t kGroup0NonExistingFrame_Invalid = 1u;
inline constexpr uint32_t kGroup0NonExistingFrame_Valid = 0u;
inline constexpr CommandGroup kGroup1{1, 16, 1, 16};
inline constexpr CommandField kGroup1LongTermFrame{0, 0, 1};
inline constexpr CommandGroup kGroup2{2, 0, 2, 16};
inline constexpr CommandField kGroup2UsedForReference{0, 0, 2};
inline constexpr uint32_t kGroup2UsedForReference_NotReference = 0u;
inline constexpr uint32_t kGroup2UsedForReference_TopField = 1u;
inline constexpr uint32_t kGroup2UsedForReference_BottomField = 2u;
inline constexpr uint32_t kGroup2UsedForReference_Frame = 3u;
inline constexpr CommandGroup kGroup3{3, 0, 16, 16};
inline constexpr CommandField kGroup3LtstFrameNumberList{0, 0, 16};
inline constexpr CommandGroup kGroup4{11, 0, 16, 16};
inline constexpr CommandField kGroup4ViewId{0, 0, 16};
inline constexpr CommandGroup kGroup5{19, 0, 8, 16};
inline constexpr CommandField kGroup5L0ViewOrder{0, 0, 8};
inline constexpr CommandGroup kGroup6{23, 0, 8, 16};
inline constexpr CommandField kGroup6L1ViewOrder{0, 0, 8};
}  // namespace mfd_avc_dpb_state
namespace mfd_avc_picid_state {   // MFD_AVC_PICID_STATE, gen75
inline constexpr uint32_t kHeader = 0x71250000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPictureidRemappingDisable{1, 0, 1};
inline constexpr uint32_t kPictureidRemappingDisable_Use16BitsPictureId = 0u;
inline constexpr uint32_t kPictureidRemappingDisable_Use4BitsFramestoreid = 1u;
inline constexpr CommandGroup kGroup0{2, 0, 16, 16};
inline constexpr CommandField kGroup0PictureId{0, 0, 16};
}  // namespace mfd_avc_picid_state
namespace mfd_avc_sliceaddr {   // MFD_AVC_SLICEADDR, gen110
inline constexpr uint32_t kHeader = 0x71270000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectBsdDataLength{1, 0, 32};
inline constexpr CommandField kIndirectBsdDataStartAddress{2, 0, 29};
inline constexpr CommandField kDriverProvidedNalTypeValue{3, 0, 8};
inline constexpr CommandField kAvcNalTypeFirstByteOverride{3, 8, 1};
inline constexpr uint32_t kAvcNalTypeFirstByteOverride_UseBitstreamDecodedNalType = 0u;
inline constexpr uint32_t kAvcNalTypeFirstByteOverride_UseDriverProgrammedNalType = 1u;
}  // namespace mfd_avc_sliceaddr
namespace mfd_it_object {   // MFD_IT_OBJECT, gen70
inline constexpr uint32_t kHeader = 0x70290000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectItMvDataLength{1, 0, 10};
inline constexpr CommandField kIndirectItMvDataStartAddressOffset{2, 0, 29};
inline constexpr CommandField kIndirectItCoeffDataLength{3, 0, 12};
inline constexpr CommandField kIndirectItCoeffDataStartAddressOffset{4, 0, 29};
inline constexpr CommandField kIndirectItDblkControlDataLength{5, 0, 6};
inline constexpr CommandField kIndirectItDblkControlDataStartAddressOffset{6, 0, 29};
inline constexpr CommandGroup kGroup0{7, 0, 32, 0};
inline constexpr CommandField kGroup0InlineData{0, 0, 32};
}  // namespace mfd_it_object
namespace mfd_jpeg_bsd_object {   // MFD_JPEG_BSD_OBJECT, gen70
inline constexpr uint32_t kHeader = 0x77280000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectDataLength{1, 0, 32};
inline constexpr CommandField kIndirectDataStartAddress{2, 0, 29};
inline constexpr CommandField kScanVerticalPosition{3, 0, 13};
inline constexpr CommandField kScanHorizontalPosition{3, 16, 13};
inline constexpr CommandField kMcuCount{4, 0, 26};
inline constexpr CommandField kScanComponents{4, 27, 3};
inline constexpr CommandField kInterleaved{4, 30, 1};
inline constexpr CommandField kRestartInterval{5, 0, 16};
}  // namespace mfd_jpeg_bsd_object
namespace mfd_mpeg2_bsd_object {   // MFD_MPEG2_BSD_OBJECT, gen70
inline constexpr uint32_t kHeader = 0x73280000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectBsdDataLength{1, 0, 32};
inline constexpr CommandField kIndirectBsdDataStartAddress{2, 0, 29};
inline constexpr CommandField kInlineData{3, 0, 64};
}  // namespace mfd_mpeg2_bsd_object
namespace mfd_vc1_bsd_object {   // MFD_VC1_BSD_OBJECT, gen75
inline constexpr uint32_t kHeader = 0x72280000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectBsdDataLength{1, 0, 24};
inline constexpr CommandField kIndirectBsdDataStartAddress{2, 0, 29};
inline constexpr CommandField kNextSliceVerticalPosition{3, 0, 9};
inline constexpr CommandField kSliceStartVerticalPosition{3, 16, 8};
inline constexpr CommandField kFirstMbBitOffset{4, 0, 3};
inline constexpr CommandField kEmulationPreventionBytePresent{4, 4, 1};
inline constexpr CommandField kFirstMbByteOffsetOfSliceDataOrSliceHeader{4, 16, 16};
}  // namespace mfd_vc1_bsd_object
namespace mfd_vc1_long_pic_state {   // MFD_VC1_LONG_PIC_STATE, gen70
inline constexpr uint32_t kHeader = 0x72210000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPictureWidthInMbs{1, 0, 8};
inline constexpr CommandField kPictureHeightInMbs{1, 16, 8};
inline constexpr CommandField kVc1Profile{2, 0, 1};
inline constexpr uint32_t kVc1Profile_SimpleMainProfile = 0u;
inline constexpr uint32_t kVc1Profile_AdvancedProfile = 1u;
inline constexpr CommandField kSecondField{2, 3, 1};
inline constexpr CommandField kOverlapSmoothingEnable{2, 4, 1};
inline constexpr CommandField kLoopFilterEnable{2, 5, 1};
inline constexpr CommandField kRangeReductionEnable{2, 6, 1};
inline constexpr CommandField kRangeReductionScale{2, 7, 1};
inline constexpr CommandField kMvMode{2, 8, 4};
inline constexpr CommandField kSyncMarker{2, 12, 1};
inline constexpr CommandField kInterpolationRounderControl{2, 13, 1};
inline constexpr CommandField kImplicitQuantizer{2, 14, 1};
inline constexpr CommandField kDmvSurfaceValid{2, 15, 1};
inline constexpr CommandField kBitplaneBufferPitch{2, 24, 8};
inline constexpr CommandField kBScaleFactor{3, 0, 8};
inline constexpr CommandField kPqValue{3, 8, 5};
inline constexpr CommandField kAlternativePqValue{3, 16, 5};
inline constexpr CommandField kFrameCodingMode{3, 24, 2};
inline constexpr uint32_t kFrameCodingMode_ProgressiveFramePicture = 0u;
inline constexpr uint32_t kFrameCodingMode_InterlacedFramePicture = 1u;
inline constexpr uint32_t kFrameCodingMode_FieldPictureWithTopFieldFirst = 2u;
inline constexpr uint32_t kFrameCodingMode_FieldPictureWithBottomFieldFirst = 3u;
inline constexpr CommandField kPictureType{3, 26, 3};
inline constexpr CommandField kCondover{3, 29, 2};
inline constexpr CommandField kPqUniform{4, 0, 1};
inline constexpr CommandField kHalfQp{4, 1, 1};
inline constexpr CommandField kAlternativePqConfiguration{4, 2, 2};
inline constexpr CommandField kAlternativePqEdgeMask{4, 4, 4};
inline constexpr CommandField kExtendedMvRange{4, 8, 2};
inline constexpr CommandField kExtendedDmvRange{4, 10, 2};
inline constexpr CommandField kForwardReferenceDistance{4, 16, 4};
inline constexpr CommandField kBackwardReferenceDistance{4, 20, 4};
inline constexpr CommandField kNumberOfReferences{4, 24, 1};
inline constexpr uint32_t kNumberOfReferences_OneFieldReferenced = 0u;
inline constexpr uint32_t kNumberOfReferences_TwoFieldsReferenced = 1u;
inline constexpr CommandField kReferenceFieldPicturePolarity{4, 25, 1};
inline constexpr uint32_t kReferenceFieldPicturePolarity_TopEvenField = 0u;
inline constexpr uint32_t kReferenceFieldPicturePolarity_BottomOddField = 1u;
inline constexpr CommandField kFastUvMotionCompensation{4, 26, 1};
inline constexpr uint32_t kFastUvMotionCompensation_NoRounding = 0u;
inline constexpr uint32_t kFastUvMotionCompensation_QuarterPelOffsetsToHalfFullPelPositions = 1u;
inline constexpr CommandField kFourMvSwitch{4, 27, 1};
inline constexpr uint32_t kFourMvSwitch_Only1Mv = 0u;
inline constexpr uint32_t kFourMvSwitch_12Or4Mvs = 1u;
inline constexpr CommandField kUnifiedMvMode{4, 28, 2};
inline constexpr uint32_t kUnifiedMvMode_1MvHalfPelBilinear = 3u;
inline constexpr uint32_t kUnifiedMvMode_1Mv = 1u;
inline constexpr uint32_t kUnifiedMvMode_1MvHalfPel = 2u;
inline constexpr uint32_t kUnifiedMvMode_MixedMv = 0u;
inline constexpr CommandField kCodedBlockPatternTable{5, 0, 3};
inline constexpr CommandField kIntraTransformDcTable{5, 3, 1};
inline constexpr CommandField kPictureLevelTransformChromaAcCodingSetIndex{5, 4, 2};
inline constexpr CommandField kPictureLevelTransformLumaAcCodingSetIndex{5, 6, 2};
inline constexpr CommandField kMbModeTable{5, 8, 3};
inline constexpr CommandField kMbTransformType{5, 11, 1};
inline constexpr CommandField kPictureLevelTransformType{5, 12, 2};
inline constexpr uint32_t kPictureLevelTransformType_8x8Transform = 0u;
inline constexpr uint32_t kPictureLevelTransformType_8x4Transform = 1u;
inline constexpr uint32_t kPictureLevelTransformType_4x8Transform = 2u;
inline constexpr uint32_t kPictureLevelTransformType_4x4Transform = 3u;
inline constexpr CommandField k2MvBlockPatternTable{5, 16, 2};
inline constexpr CommandField k4MvBlockPatternTable{5, 18, 2};
inline constexpr CommandField kMvTable{5, 20, 3};
inline constexpr CommandField kFieldtxRaw{5, 24, 1};
inline constexpr CommandField kAcpredRaw{5, 25, 1};
inline constexpr CommandField kOverflagsRaw{5, 26, 1};
inline constexpr CommandField kDirectmbRaw{5, 27, 1};
inline constexpr CommandField kSkipmbRaw{5, 28, 1};
inline constexpr CommandField kMvtypembRaw{5, 29, 1};
inline constexpr CommandField kForwardmbRaw{5, 30, 1};
inline constexpr CommandField kBitplaneBufferPresent{5, 31, 1};
}  // namespace mfd_vc1_long_pic_state
namespace mfd_vc1_short_pic_state {   // MFD_VC1_SHORT_PIC_STATE, gen70
inline constexpr uint32_t kHeader = 0x72200000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPictureWidth{1, 0, 8};
inline constexpr CommandField kPictureHeight{1, 16, 8};
inline constexpr CommandField kPictureStructure{2, 0, 2};
inline constexpr CommandField kSecondField{2, 3, 1};
inline constexpr CommandField kIntraPicture{2, 4, 1};
inline constexpr CommandField kBackwardPredictionPresent{2, 5, 1};
inline constexpr CommandField kVc1Profile{2, 11, 1};
inline constexpr uint32_t kVc1Profile_SimpleMainProfile = 0u;
inline constexpr uint32_t kVc1Profile_AdvancedProfile = 1u;
inline constexpr CommandField kDmvSurfaceValid{2, 15, 1};
inline constexpr CommandField kMvMode{2, 16, 4};
inline constexpr CommandField kInterpolationRounderControl{2, 23, 1};
inline constexpr CommandField kBitplaneBufferPitch{2, 24, 8};
inline constexpr CommandField kVariableSizedTransformCoding{3, 0, 1};
inline constexpr CommandField kDquant{3, 1, 2};
inline constexpr CommandField kExtendedMvPresent{3, 3, 1};
inline constexpr CommandField kFastUvMotionCompensation{3, 4, 1};
inline constexpr uint32_t kFastUvMotionCompensation_NoRounding = 0u;
inline constexpr uint32_t kFastUvMotionCompensation_QuarterPelOffsetsToHalfFullPelPositions = 1u;
inline constexpr CommandField kLoopFilterEnable{3, 5, 1};
inline constexpr CommandField kRefdistFlag{3, 6, 1};
inline constexpr CommandField kPanscanPresent{3, 7, 1};
inline constexpr CommandField kMaxbframes{3, 8, 3};
inline constexpr CommandField kRangeredPresent{3, 11, 1};
inline constexpr CommandField kSyncmarkerPresent{3, 12, 1};
inline constexpr CommandField kMultiresPresent{3, 13, 1};
inline constexpr CommandField kQuantizer{3, 14, 2};
inline constexpr CommandField kPPicRefDistance{3, 16, 5};
inline constexpr CommandField kProgressivePicType{3, 22, 2};
inline constexpr CommandField kRangeReductionEnable{3, 28, 1};
inline constexpr CommandField kRangeReductionScale{3, 29, 1};
inline constexpr CommandField kOverlapSmoothingEnable{3, 30, 1};
inline constexpr CommandField kExtendedDmvPresent{4, 0, 1};
inline constexpr CommandField kPsf{4, 1, 1};
inline constexpr CommandField kRefpic{4, 2, 1};
inline constexpr CommandField kFinterflag{4, 3, 1};
inline constexpr CommandField kTfcntrflag{4, 4, 1};
inline constexpr CommandField kInterlace{4, 5, 1};
inline constexpr CommandField kPulldown{4, 6, 1};
inline constexpr CommandField kPostproc{4, 7, 1};
inline constexpr CommandField k4MvAllowed{4, 8, 1};
inline constexpr CommandField kBfractionEnumeration{4, 24, 5};
}  // namespace mfd_vc1_short_pic_state
namespace mfd_vp8_bsd_object {   // MFD_VP8_BSD_OBJECT, gen80
inline constexpr uint32_t kHeader = 0x74280000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 22;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPartition0FirstMbBitOffsetFromFrameHeader{1, 0, 3};
inline constexpr CommandField kCodedNumOfCoeffTokenPartitions{1, 4, 2};
inline constexpr CommandField kPartition0CpbacEntropyRange{1, 8, 8};
inline constexpr CommandField kPartition0CpbacEntropyCount{1, 16, 5};
inline constexpr CommandField kPartition0CpbacEntropyValue{2, 24, 8};
inline constexpr CommandField kIndirectPartition0DataLength{3, 0, 24};
inline constexpr CommandField kIndirectPartition0DataStartOffset{4, 0, 32};
inline constexpr CommandField kIndirectPartition1DataLength{5, 0, 24};
inline constexpr CommandField kIndirectPartition1DataStartOffset{6, 0, 32};
inline constexpr CommandField kIndirectPartition2DataLength{7, 0, 24};
inline constexpr CommandField kIndirectPartition2DataStartOffset{8, 0, 32};
inline constexpr CommandField kIndirectPartition3DataLength{9, 0, 24};
inline constexpr CommandField kIndirectPartition3DataStartOffset{10, 0, 32};
inline constexpr CommandField kIndirectPartition4DataLength{11, 0, 24};
inline constexpr CommandField kIndirectPartition4DataStartOffset{12, 0, 32};
inline constexpr CommandField kIndirectPartition5DataLength{13, 0, 24};
inline constexpr CommandField kIndirectPartition5DataStartOffset{14, 0, 32};
inline constexpr CommandField kIndirectPartition6DataLength{15, 0, 24};
inline constexpr CommandField kIndirectPartition6DataStartOffset{16, 0, 32};
inline constexpr CommandField kIndirectPartition7DataLength{17, 0, 24};
inline constexpr CommandField kIndirectPartition7DataStartOffset{18, 0, 32};
inline constexpr CommandField kIndirectPartition8DataLength{19, 0, 24};
inline constexpr CommandField kIndirectPartition8DataStartOffset{20, 0, 32};
inline constexpr CommandField kMbHeaderErrorHandling{21, 8, 1};
inline constexpr CommandField kEntropyErrorHandling{21, 10, 1};
inline constexpr CommandField kMprErrorMvOutOfRangeHandling{21, 12, 1};
inline constexpr CommandField kBsdPrematureCompleteErrorHandling{21, 14, 1};
inline constexpr CommandField kConcealmentPictureId{21, 16, 2};
inline constexpr CommandField kConcealmentMethod{21, 31, 1};
inline constexpr uint32_t kConcealmentMethod_Intra16x16Prediction = 0u;
inline constexpr uint32_t kConcealmentMethod_InterPCopy = 1u;
}  // namespace mfd_vp8_bsd_object
namespace mfx_avc_directmode_state {   // MFX_AVC_DIRECTMODE_STATE, gen80
inline constexpr uint32_t kHeader = 0x71020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 71;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDirectMvBufferAttributes{33, 0, 32};
inline constexpr CommandField kDirectMvBuffer{34, 0, 64};
inline constexpr CommandField kDirectMvBufferDw36{36, 0, 32};
inline constexpr CommandGroup kGroup0{1, 0, 64, 16};
inline constexpr CommandField kGroup0DirectMvBufferAddress{0, 0, 64};
inline constexpr CommandGroup kGroup1{37, 0, 32, 34};
inline constexpr CommandField kGroup1PocList{0, 0, 32};
}  // namespace mfx_avc_directmode_state
namespace mfx_avc_img_state {   // MFX_AVC_IMG_STATE, gen110
inline constexpr uint32_t kHeader = 0x71000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 21;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kFrameSize{1, 0, 16};
inline constexpr CommandField kFrameWidth{2, 0, 8};
inline constexpr CommandField kFrameHeight{2, 16, 8};
inline constexpr CommandField kImageStructure{3, 8, 2};
inline constexpr uint32_t kImageStructure_FramePicture = 0u;
inline constexpr uint32_t kImageStructure_TopFieldPicture = 1u;
inline constexpr uint32_t kImageStructure_BottomFieldPicture = 3u;
inline constexpr uint32_t kImageStructure_InvalidNotAllowed = 2u;
inline constexpr CommandField kWeightedBipredictionIdc{3, 10, 2};
inline constexpr uint32_t kWeightedBipredictionIdc_Default = 0u;
inline constexpr uint32_t kWeightedBipredictionIdc_Explicit = 1u;
inline constexpr uint32_t kWeightedBipredictionIdc_Implicit = 2u;
inline constexpr CommandField kWeightedPredictionEnable{3, 12, 1};
inline constexpr CommandField kRhoDomainRateControlEnable{3, 13, 1};
inline constexpr CommandField kFirstChromaQpOffset{3, 16, 5};
inline constexpr CommandField kSecondChromaQpOffset{3, 24, 5};
inline constexpr CommandField kFieldPicture{4, 0, 1};
inline constexpr CommandField kMbaffMode{4, 1, 1};
inline constexpr CommandField kFrameMbOnly{4, 2, 1};
inline constexpr CommandField k8x8IdctTransformMode{4, 3, 1};
inline constexpr CommandField kDirect8x8Inference{4, 4, 1};
inline constexpr CommandField kConstrainedIntraPrediction{4, 5, 1};
inline constexpr CommandField kNonReferencePicture{4, 6, 1};
inline constexpr CommandField kEntropyCodingSyncEnable{4, 7, 1};
inline constexpr CommandField kMbMvFormat{4, 8, 1};
inline constexpr uint32_t kMbMvFormat_Ignore = 0u;
inline constexpr uint32_t kMbMvFormat_Follow = 1u;
inline constexpr CommandField kChromaFormatIdc{4, 10, 2};
inline constexpr uint32_t kChromaFormatIdc_MonochromePicture = 0u;
inline constexpr uint32_t kChromaFormatIdc_420Picture = 1u;
inline constexpr uint32_t kChromaFormatIdc_422PictureNotSupported = 2u;
inline constexpr uint32_t kChromaFormatIdc_444PictureNotSupported = 3u;
inline constexpr CommandField kMvUnpackedEnable{4, 12, 1};
inline constexpr CommandField kLoadBitstreamPointerPerSlice{4, 14, 1};
inline constexpr CommandField kMbStatusRead{4, 15, 1};
inline constexpr CommandField kMinimumFrameSize{4, 16, 16};
inline constexpr CommandField kIntraMbMaxBitControl{5, 0, 1};
inline constexpr CommandField kInterMbMaxBitControl{5, 1, 1};
inline constexpr CommandField kFrameBitrateMaxReport{5, 2, 1};
inline constexpr CommandField kFrameBitrateMinReport{5, 3, 1};
inline constexpr CommandField kForceIpcmControl{5, 7, 1};
inline constexpr CommandField kMbLevelRateControl{5, 9, 1};
inline constexpr CommandField kMinimumFrameSizeUnits{5, 10, 2};
inline constexpr uint32_t kMinimumFrameSizeUnits_CompatibilityMode = 0u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16Bytes = 1u;
inline constexpr uint32_t kMinimumFrameSizeUnits_4kb = 2u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16kb = 3u;
inline constexpr CommandField kNonFirstPass{5, 16, 1};
inline constexpr CommandField kTrellisQuantizationChromaDisable{5, 27, 1};
inline constexpr CommandField kTrellisQuantizationRounding{5, 28, 3};
inline constexpr CommandField kTrellisQuantizationEnable{5, 31, 1};
inline constexpr CommandField kIntraMbConformanceMaxSize{6, 0, 12};
inline constexpr CommandField kInterMbConformanceMaxSize{6, 16, 12};
inline constexpr CommandField kSliceDeltaQpMax0{8, 0, 8};
inline constexpr CommandField kSliceDeltaQpMax1{8, 8, 8};
inline constexpr CommandField kSliceDeltaQpMax2{8, 16, 8};
inline constexpr CommandField kSliceDeltaQpMax3{8, 24, 8};
inline constexpr CommandField kSliceDeltaQpMin0{9, 0, 8};
inline constexpr CommandField kSliceDeltaQpMin1{9, 8, 8};
inline constexpr CommandField kSliceDeltaQpMin2{9, 16, 8};
inline constexpr CommandField kSliceDeltaQpMin3{9, 24, 8};
inline constexpr CommandField kFrameBitrateMin{10, 0, 14};
inline constexpr CommandField kFrameBitrateMinUnitMode{10, 14, 1};
inline constexpr uint32_t kFrameBitrateMinUnitMode_CompatibilityMode = 0u;
inline constexpr uint32_t kFrameBitrateMinUnitMode_NewMode = 1u;
inline constexpr CommandField kFrameBitrateMinUnit{10, 15, 1};
inline constexpr CommandField kFrameBitrateMax{10, 16, 14};
inline constexpr CommandField kFrameBitrateMaxUnitMode{10, 30, 1};
inline constexpr uint32_t kFrameBitrateMaxUnitMode_CompatibilityMode = 0u;
inline constexpr uint32_t kFrameBitrateMaxUnitMode_NewMode = 1u;
inline constexpr CommandField kFrameBitrateMaxUnit{10, 31, 1};
inline constexpr CommandField kFrameBitrateMinDelta{11, 0, 15};
inline constexpr CommandField kFrameBitrateMaxDelta{11, 16, 15};
inline constexpr CommandField kSliceStatsStreamOutEnable{11, 31, 1};
inline constexpr CommandField kInitialQpValue{13, 0, 8};
inline constexpr CommandField kNumberOfActiveReferencePicturesFromL0{13, 8, 6};
inline constexpr CommandField kNumberOfActiveReferencePicturesFromL1{13, 16, 6};
inline constexpr CommandField kNumberOfReferenceFrames{13, 24, 5};
inline constexpr CommandField kCurrentPictureHasPerformedMmco5{13, 29, 1};
inline constexpr CommandField kPicOrderPresent{14, 0, 1};
inline constexpr CommandField kDeltaPicOrderAlwaysZero{14, 1, 1};
inline constexpr CommandField kPicOrderCountType{14, 2, 2};
inline constexpr CommandField kSliceGroupMapType{14, 8, 3};
inline constexpr CommandField kRedundantPicCountPresent{14, 11, 1};
inline constexpr CommandField kNumberOfSliceGroups{14, 12, 3};
inline constexpr CommandField kDeblockingFilterControlPresent{14, 15, 1};
inline constexpr CommandField kLog2MaxFrameNumber{14, 16, 8};
inline constexpr CommandField kLog2MaxPicOrderCountLsb{14, 24, 8};
inline constexpr CommandField kSliceGroupChangeRate{15, 0, 16};
inline constexpr CommandField kCurrentPictureFrameNumber{15, 16, 16};
inline constexpr CommandField kCurrentFrameViewId{16, 0, 10};
inline constexpr CommandField kMaxViewIdxl0{16, 12, 4};
inline constexpr CommandField kMaxViewIdxl1{16, 18, 4};
inline constexpr CommandField kInterViewOrderDisable{16, 31, 1};
inline constexpr CommandField kFractionalQpInput{17, 0, 3};
inline constexpr CommandField kFractionalQpOffset{17, 3, 3};
inline constexpr CommandField kExtendedRhoDomainStatisticsEnable{17, 8, 1};
inline constexpr CommandField kRhoDomainAverageMbQp{17, 16, 6};
inline constexpr CommandField kThresholdSize{19, 0, 32};
inline constexpr CommandField kTargetSliceSize{20, 0, 32};
}  // namespace mfx_avc_img_state
namespace mfx_avc_ref_idx_state {   // MFX_AVC_REF_IDX_STATE, gen60
inline constexpr uint32_t kHeader = 0x71040000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kReferencePictureListSelect{1, 0, 1};
inline constexpr CommandGroup kGroup0{2, 0, 8, 32};
inline constexpr CommandField kGroup0ReferenceListEntry{0, 0, 8};
}  // namespace mfx_avc_ref_idx_state
namespace mfx_avc_slice_state {   // MFX_AVC_SLICE_STATE, gen90
inline constexpr uint32_t kHeader = 0x71030000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSliceType{1, 0, 4};
inline constexpr uint32_t kSliceType_PSlice = 0u;
inline constexpr uint32_t kSliceType_BSlice = 1u;
inline constexpr uint32_t kSliceType_ISlice = 2u;
inline constexpr CommandField kLog2WeightDenominatorLuma{2, 0, 3};
inline constexpr CommandField kLog2WeightDenominatorChroma{2, 8, 3};
inline constexpr CommandField kNumberOfReferencePicturesInInterPredictionList0{2, 16, 6};
inline constexpr CommandField kNumberOfReferencePicturesInInterPredictionList1{2, 24, 6};
inline constexpr CommandField kSliceAlphaC0OffsetDiv2{3, 0, 4};
inline constexpr CommandField kSliceBetaOffsetDiv2{3, 8, 4};
inline constexpr CommandField kSliceQuantizationParameter{3, 16, 6};
inline constexpr CommandField kCabacInitIdc{3, 24, 2};
inline constexpr CommandField kDisableDeblockingFilterIndicator{3, 27, 2};
inline constexpr CommandField kDirectPredictionType{3, 29, 1};
inline constexpr uint32_t kDirectPredictionType_Temporal = 0u;
inline constexpr uint32_t kDirectPredictionType_Spatial = 1u;
inline constexpr CommandField kWeightedPredictionIndicator{3, 30, 2};
inline constexpr CommandField kSliceStartMbNumber{4, 0, 15};
inline constexpr CommandField kSliceHorizontalPosition{4, 16, 8};
inline constexpr CommandField kSliceVerticalPosition{4, 24, 8};
inline constexpr CommandField kNextSliceHorizontalPosition{5, 0, 8};
inline constexpr CommandField kNextSliceVerticalPosition{5, 16, 8};
inline constexpr CommandField kStreamId{6, 0, 2};
inline constexpr CommandField kSliceId{6, 4, 4};
inline constexpr CommandField kCabacZeroWordInsertionEnable{6, 12, 1};
inline constexpr CommandField kEmulationByteSliceInsertEnable{6, 13, 1};
inline constexpr CommandField kTailInsertionPresent{6, 15, 1};
inline constexpr CommandField kSliceDataInsertionPresent{6, 16, 1};
inline constexpr CommandField kHeaderInsertionPresent{6, 17, 1};
inline constexpr CommandField kLastSliceGroup{6, 19, 1};
inline constexpr CommandField kMbTypeSkipConversionDisable{6, 20, 1};
inline constexpr CommandField kMbTypeDirectConversionDisable{6, 21, 1};
inline constexpr CommandField kRateControlPanicType{6, 22, 1};
inline constexpr uint32_t kRateControlPanicType_QpPanic = 0u;
inline constexpr uint32_t kRateControlPanicType_CbpPanic = 1u;
inline constexpr CommandField kRateControlPanicEnable{6, 23, 1};
inline constexpr CommandField kRateControlStableTolerance{6, 24, 4};
inline constexpr CommandField kRateControlTriggleMode{6, 28, 2};
inline constexpr uint32_t kRateControlTriggleMode_AlwaysRateControl = 0u;
inline constexpr uint32_t kRateControlTriggleMode_GentleRateControl = 1u;
inline constexpr uint32_t kRateControlTriggleMode_LooseRateControl = 2u;
inline constexpr CommandField kResetRateControlCounter{6, 30, 1};
inline constexpr CommandField kRateControlCounterEnable{6, 31, 1};
inline constexpr CommandField kIndirectPakBseDataStartAddress{7, 0, 29};
inline constexpr CommandField kGrowInit{8, 0, 4};
inline constexpr CommandField kGrowResistance{8, 4, 4};
inline constexpr CommandField kShrinkInit{8, 8, 4};
inline constexpr CommandField kShrinkResistance{8, 12, 4};
inline constexpr CommandField kQpMaxPositiveModifierMagnitude{8, 16, 8};
inline constexpr CommandField kQpMaxNegativeModifierMagnitude{8, 24, 8};
inline constexpr CommandField kCorrect1{9, 0, 4};
inline constexpr CommandField kCorrect2{9, 4, 4};
inline constexpr CommandField kCorrect3{9, 8, 4};
inline constexpr CommandField kCorrect4{9, 12, 4};
inline constexpr CommandField kCorrect5{9, 16, 4};
inline constexpr CommandField kCorrect6{9, 20, 4};
inline constexpr CommandField kRoundIntra{9, 24, 3};
inline constexpr uint32_t kRoundIntra_116 = 0u;
inline constexpr uint32_t kRoundIntra_216 = 1u;
inline constexpr uint32_t kRoundIntra_316 = 2u;
inline constexpr uint32_t kRoundIntra_416 = 3u;
inline constexpr uint32_t kRoundIntra_516 = 4u;
inline constexpr uint32_t kRoundIntra_616 = 5u;
inline constexpr uint32_t kRoundIntra_716 = 6u;
inline constexpr uint32_t kRoundIntra_816 = 7u;
inline constexpr CommandField kRoundIntraEnable{9, 27, 1};
inline constexpr CommandField kRoundInter{9, 28, 3};
inline constexpr uint32_t kRoundInter_116 = 0u;
inline constexpr uint32_t kRoundInter_216 = 1u;
inline constexpr uint32_t kRoundInter_316 = 2u;
inline constexpr uint32_t kRoundInter_416 = 3u;
inline constexpr uint32_t kRoundInter_516 = 4u;
inline constexpr uint32_t kRoundInter_616 = 5u;
inline constexpr uint32_t kRoundInter_716 = 6u;
inline constexpr uint32_t kRoundInter_816 = 7u;
inline constexpr CommandField kRoundInterEnable{9, 31, 1};
inline constexpr CommandField kCv0{10, 0, 4};
inline constexpr CommandField kCv1{10, 4, 4};
inline constexpr CommandField kCv2{10, 8, 4};
inline constexpr CommandField kCv3{10, 12, 4};
inline constexpr CommandField kCv4{10, 16, 4};
inline constexpr CommandField kCv5{10, 20, 4};
inline constexpr CommandField kCv6{10, 24, 4};
inline constexpr CommandField kCv7{10, 28, 4};
}  // namespace mfx_avc_slice_state
namespace mfx_avc_weightoffset_state {   // MFX_AVC_WEIGHTOFFSET_STATE, gen70
inline constexpr uint32_t kHeader = 0x71050000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 98;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kWeightAndOffsetSelect{1, 0, 1};
inline constexpr uint32_t kWeightAndOffsetSelect_L0Table = 0u;
inline constexpr uint32_t kWeightAndOffsetSelect_L1Table = 1u;
inline constexpr CommandGroup kGroup0{2, 0, 32, 96};
inline constexpr CommandField kGroup0WeightOffset{0, 0, 32};
}  // namespace mfx_avc_weightoffset_state
namespace mfx_bsp_buf_base_addr_state {   // MFX_BSP_BUF_BASE_ADDR_STATE, gen90
inline constexpr uint32_t kHeader = 0x70040000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBsdMpcRowStoreScratchBufferAddress{1, 6, 42};
inline constexpr CommandField kBsdMpcRowStoreScratchBufferAttributes{3, 0, 32};
inline constexpr CommandField kMprRowStoreScratchBufferAddress{4, 6, 42};
inline constexpr CommandField kMprRowStoreScratchBufferAttributes{6, 0, 32};
inline constexpr CommandField kBitplaneReadBufferAddress{7, 6, 42};
inline constexpr CommandField kBitplaneReadBufferAttributes{9, 0, 32};
}  // namespace mfx_bsp_buf_base_addr_state
namespace mfx_dbk_object {   // MFX_DBK_OBJECT, gen90
inline constexpr uint32_t kHeader = 0x70090000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 13;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPreDeblockingSourceAddress{1, 6, 42};
inline constexpr CommandField kPreDeblockingSourceMocs{3, 0, 7};
inline constexpr CommandField kPreDeblockingSourceArbitrationPriorityControl{3, 7, 2};
inline constexpr uint32_t kPreDeblockingSourceArbitrationPriorityControl_HighestPriority = 0u;
inline constexpr uint32_t kPreDeblockingSourceArbitrationPriorityControl_SecondHighestPriority = 1u;
inline constexpr uint32_t kPreDeblockingSourceArbitrationPriorityControl_ThirdHighestPriority = 2u;
inline constexpr uint32_t kPreDeblockingSourceArbitrationPriorityControl_LowestPriority = 3u;
inline constexpr CommandField kPreDeblockingSourceMemoryCompressionEnable{3, 9, 1};
inline constexpr CommandField kPreDeblockingSourceMemoryCompressionMode{3, 10, 1};
inline constexpr CommandField kPreDeblockingSourceTiledResourceMode{3, 13, 2};
inline constexpr uint32_t kPreDeblockingSourceTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kPreDeblockingSourceTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kPreDeblockingSourceTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kDeblockingControlAddress{4, 6, 42};
inline constexpr CommandField kDeblockingControlMocs{6, 0, 7};
inline constexpr CommandField kDeblockingControlArbitrationPriorityControl{6, 7, 2};
inline constexpr uint32_t kDeblockingControlArbitrationPriorityControl_HighestPriority = 0u;
inline constexpr uint32_t kDeblockingControlArbitrationPriorityControl_SecondHighestPriority = 1u;
inline constexpr uint32_t kDeblockingControlArbitrationPriorityControl_ThirdHighestPriority = 2u;
inline constexpr uint32_t kDeblockingControlArbitrationPriorityControl_LowestPriority = 3u;
inline constexpr CommandField kDeblockingControlMemoryCompressionEnable{6, 9, 1};
inline constexpr CommandField kDeblockingControlMemoryCompressionMode{6, 10, 1};
inline constexpr CommandField kDeblockingControlTiledResourceMode{6, 13, 2};
inline constexpr uint32_t kDeblockingControlTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kDeblockingControlTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kDeblockingControlTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kDeblockingDestinationAddressHigh{7, 6, 42};
inline constexpr CommandField kDeblockingDestinationMocs{9, 0, 7};
inline constexpr CommandField kDeblockingDestinationArbitrationPriorityControl{9, 7, 2};
inline constexpr uint32_t kDeblockingDestinationArbitrationPriorityControl_HighestPriority = 0u;
inline constexpr uint32_t kDeblockingDestinationArbitrationPriorityControl_SecondHighestPriority = 1u;
inline constexpr uint32_t kDeblockingDestinationArbitrationPriorityControl_ThirdHighestPriority = 2u;
inline constexpr uint32_t kDeblockingDestinationArbitrationPriorityControl_LowestPriority = 3u;
inline constexpr CommandField kDeblockingDestinationMemoryCompressionEnable{9, 9, 1};
inline constexpr CommandField kDeblockingDestinationMemoryCompressionMode{9, 10, 1};
inline constexpr CommandField kDeblockingDestinationTiledResourceMode{9, 13, 2};
inline constexpr uint32_t kDeblockingDestinationTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kDeblockingDestinationTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kDeblockingDestinationTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kDeblockRowStoreAddress{10, 6, 42};
inline constexpr CommandField kCoeffprobabilityStreamInMocs{12, 0, 7};
inline constexpr CommandField kDeblockRowStoreArbitrationPriorityControl{12, 7, 2};
inline constexpr uint32_t kDeblockRowStoreArbitrationPriorityControl_HighestPriority = 0u;
inline constexpr uint32_t kDeblockRowStoreArbitrationPriorityControl_SecondHighestPriority = 1u;
inline constexpr uint32_t kDeblockRowStoreArbitrationPriorityControl_ThirdHighestPriority = 2u;
inline constexpr uint32_t kDeblockRowStoreArbitrationPriorityControl_LowestPriority = 3u;
inline constexpr CommandField kDeblockRowStoreMemoryCompressionEnable{12, 9, 1};
inline constexpr CommandField kDeblockRowStoreMemoryCompressionMode{12, 10, 1};
inline constexpr CommandField kDeblockRowStoreTiledResourceMode{12, 13, 2};
inline constexpr uint32_t kDeblockRowStoreTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kDeblockRowStoreTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kDeblockRowStoreTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kNonzero[] = {kPreDeblockingSourceMocs, kDeblockingControlMocs, kDeblockingDestinationMocs, kCoeffprobabilityStreamInMocs};
}  // namespace mfx_dbk_object
namespace mfx_fqm_state {   // MFX_FQM_STATE, gen90
inline constexpr uint32_t kHeader = 0x70080000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 34;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kAvc{1, 0, 2};
inline constexpr uint32_t kAvc_Avc4x4IntraMatrix = 0u;
inline constexpr uint32_t kAvc_Avc4x4InterMatrix = 1u;
inline constexpr uint32_t kAvc_Avc8x8IntraMatrix = 2u;
inline constexpr uint32_t kAvc_Avc8x8InterMatrix = 3u;
inline constexpr CommandField kMpeg2{1, 0, 2};
inline constexpr uint32_t kMpeg2_MpegIntraQuantizerMatrix = 0u;
inline constexpr uint32_t kMpeg2_MpegNonIntraQuantizerMatrix = 1u;
inline constexpr CommandField kJpeg{1, 0, 2};
inline constexpr uint32_t kJpeg_JpegLumaYQuantizerMatrixOrR = 0u;
inline constexpr uint32_t kJpeg_JpegChromaCbQuantizerMatrixOrG = 1u;
inline constexpr uint32_t kJpeg_JpegChromaCrQuantizerMatrixOrB = 2u;
inline constexpr CommandGroup kGroup0{2, 0, 8, 128};
inline constexpr CommandField kGroup0QuantizerMatrix8x8{0, 0, 8};
}  // namespace mfx_fqm_state
namespace mfx_ind_obj_base_addr_state {   // MFX_IND_OBJ_BASE_ADDR_STATE, gen80
inline constexpr uint32_t kHeader = 0x70030000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 26;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMfxIndirectBitstreamObjectAddress{1, 0, 64};
inline constexpr CommandField kMfxIndirectBitstreamObjectAttributes{3, 0, 32};
inline constexpr CommandField kMfxIndirectBitstreamObjectUpperBound{4, 0, 64};
inline constexpr CommandField kMfxIndirectMvObjectAddress{6, 0, 64};
inline constexpr CommandField kMfxIndirectMvObjectAttributes{8, 0, 32};
inline constexpr CommandField kMfxIndirectMvObjectUpperBound{9, 0, 64};
inline constexpr CommandField kMfdIndirectItCoeffObjectAddress{11, 0, 64};
inline constexpr CommandField kMfdIndirectItCoeffObjectAttributes{13, 0, 32};
inline constexpr CommandField kMfdIndirectItCoeffObjectUpperBound{14, 0, 64};
inline constexpr CommandField kMfdIndirectItDblkObjectAddress{16, 0, 64};
inline constexpr CommandField kMfdIndirectItDblkObjectAttributes{18, 0, 32};
inline constexpr CommandField kMfdIndirectItDblkObjectUpperBound{19, 0, 64};
inline constexpr CommandField kMfcIndirectPakBseObjectAddress{21, 0, 64};
inline constexpr CommandField kMfcIndirectPakBseObjectAttributes{23, 0, 32};
inline constexpr CommandField kMfcIndirectPakBseObjectUpperBound{24, 0, 64};
}  // namespace mfx_ind_obj_base_addr_state
namespace mfx_jpeg_huff_table_state {   // MFX_JPEG_HUFF_TABLE_STATE, gen70
inline constexpr uint32_t kHeader = 0x77020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 831;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHuffmanTableId{1, 0, 1};
inline constexpr CommandGroup kGroup0{2, 0, 8, 12};
inline constexpr CommandField kGroup0DcBits{0, 0, 8};
inline constexpr CommandGroup kGroup1{5, 0, 8, 12};
inline constexpr CommandField kGroup1DcHuffval{0, 0, 8};
inline constexpr CommandGroup kGroup2{8, 0, 8, 16};
inline constexpr CommandField kGroup2AcBits{0, 0, 16};
inline constexpr CommandGroup kGroup3{12, 0, 8, 160};
inline constexpr CommandField kGroup3AcHuffval{0, 0, 8};
inline constexpr CommandGroup kGroup4{52, 0, 8, 2};
inline constexpr CommandField kGroup4AcHuffval2{0, 0, 8};
}  // namespace mfx_jpeg_huff_table_state
namespace mfx_jpeg_pic_state {   // MFX_JPEG_PIC_STATE, gen90
inline constexpr uint32_t kHeader = 0x77000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kInputFormatYuv{1, 0, 3};
inline constexpr CommandField kOutputMcuStructure{1, 0, 3};
inline constexpr uint32_t kOutputMcuStructure_Yuv400 = 0u;
inline constexpr uint32_t kOutputMcuStructure_Yuv420 = 1u;
inline constexpr uint32_t kOutputMcuStructure_Yuv422h2y = 2u;
inline constexpr uint32_t kOutputMcuStructure_Rgb = 3u;
inline constexpr CommandField kRotation{1, 4, 2};
inline constexpr CommandField kOutputFormatYuv{1, 8, 4};
inline constexpr CommandField kInputSurfaceFormatYuv{1, 8, 4};
inline constexpr uint32_t kInputSurfaceFormatYuv_Nv12 = 1u;
inline constexpr uint32_t kInputSurfaceFormatYuv_Uyvy = 2u;
inline constexpr uint32_t kInputSurfaceFormatYuv_Yuy2 = 3u;
inline constexpr uint32_t kInputSurfaceFormatYuv_Y8 = 4u;
inline constexpr uint32_t kInputSurfaceFormatYuv_Rgb = 5u;
inline constexpr CommandField kAverageDownSampling{1, 16, 1};
inline constexpr CommandField kVerticalDownSamplingEnable{1, 17, 1};
inline constexpr CommandField kHorizontalDownSamplingEnable{1, 18, 1};
inline constexpr CommandField kVerticalUpSamplingEnable{1, 20, 1};
inline constexpr CommandField kPixelsInVerticalLastMcu{1, 21, 5};
inline constexpr CommandField kPixelsInHorizontalLastMcu{1, 26, 5};
inline constexpr CommandField kFrameWidthInBlocks{2, 0, 13};
inline constexpr CommandField kRoundingQuant{2, 13, 3};
inline constexpr CommandField kFrameHeightInBlocks{2, 16, 13};
inline constexpr CommandField kOutputPixelNormalize{2, 29, 1};
}  // namespace mfx_jpeg_pic_state
namespace mfx_mpeg2_pic_state {   // MFX_MPEG2_PIC_STATE, gen110
inline constexpr uint32_t kHeader = 0x73000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kScanOrder{1, 6, 1};
inline constexpr uint32_t kScanOrder_MpegZigzagScan = 0u;
inline constexpr uint32_t kScanOrder_MpegAlternateVerticalScan = 1u;
inline constexpr CommandField kIntraVlcFormat{1, 7, 1};
inline constexpr CommandField kQuantizerScaleType{1, 8, 1};
inline constexpr uint32_t kQuantizerScaleType_MpegQscaleLinear = 0u;
inline constexpr uint32_t kQuantizerScaleType_MpegQscaleNonlinear = 1u;
inline constexpr CommandField kConcealmentMv{1, 9, 1};
inline constexpr CommandField kFramePredictionFrameDct{1, 10, 1};
inline constexpr CommandField kTopFieldFirst{1, 11, 1};
inline constexpr CommandField kPictureStructure{1, 12, 2};
inline constexpr uint32_t kPictureStructure_MpegTopField = 1u;
inline constexpr uint32_t kPictureStructure_MpegBottomField = 2u;
inline constexpr uint32_t kPictureStructure_MpegFrame = 3u;
inline constexpr CommandField kIntraDcPrecision{1, 14, 2};
inline constexpr CommandField kFCode00{1, 16, 4};
inline constexpr CommandField kFCode01{1, 20, 4};
inline constexpr CommandField kFCode10{1, 24, 4};
inline constexpr CommandField kFCode11{1, 28, 4};
inline constexpr CommandField kDisableMismatch{2, 0, 1};
inline constexpr CommandField kMismatchControlDisable{2, 1, 1};
inline constexpr CommandField kPictureCodingType{2, 9, 2};
inline constexpr uint32_t kPictureCodingType_MpegIPicture = 1u;
inline constexpr uint32_t kPictureCodingType_MpegPPicture = 2u;
inline constexpr uint32_t kPictureCodingType_MpegBPicture = 3u;
inline constexpr CommandField kLoadBitstreamPointerPerSlice{2, 14, 1};
inline constexpr CommandField kPBSlicePredictedMvOverride{2, 24, 1};
inline constexpr uint32_t kPBSlicePredictedMvOverride_Predicted = 0u;
inline constexpr uint32_t kPBSlicePredictedMvOverride_Zero = 1u;
inline constexpr CommandField kPBSlicePredictedBiDirectionMvTypeOverride{2, 25, 2};
inline constexpr uint32_t kPBSlicePredictedBiDirectionMvTypeOverride_Bid = 0u;
inline constexpr uint32_t kPBSlicePredictedBiDirectionMvTypeOverride_Reserved = 1u;
inline constexpr uint32_t kPBSlicePredictedBiDirectionMvTypeOverride_Fwd = 2u;
inline constexpr uint32_t kPBSlicePredictedBiDirectionMvTypeOverride_Bwd = 3u;
inline constexpr CommandField kPBSliceConcealmentMode{2, 28, 2};
inline constexpr uint32_t kPBSliceConcealmentMode_Inter = 0u;
inline constexpr uint32_t kPBSliceConcealmentMode_Left = 1u;
inline constexpr uint32_t kPBSliceConcealmentMode_Zero = 2u;
inline constexpr uint32_t kPBSliceConcealmentMode_Intra = 3u;
inline constexpr CommandField kISliceConcealmentMode{2, 31, 1};
inline constexpr uint32_t kISliceConcealmentMode_IntraConcealment = 0u;
inline constexpr uint32_t kISliceConcealmentMode_InterConcealment = 1u;
inline constexpr CommandField kFrameWidthInMbs{3, 0, 8};
inline constexpr CommandField kFrameHeightInMbs{3, 16, 8};
inline constexpr CommandField kSliceConcealmentDisable{3, 31, 1};
inline constexpr CommandField kRoundIntraDc{4, 1, 2};
inline constexpr CommandField kRoundInterDc{4, 4, 3};
inline constexpr CommandField kRoundIntraAc{4, 8, 3};
inline constexpr CommandField kRoundInterAc{4, 12, 3};
inline constexpr CommandField kMinimumFrameSize{4, 16, 16};
inline constexpr CommandField kIntraMbMaxBitControl{5, 0, 1};
inline constexpr CommandField kInterMbMaxBitControl{5, 1, 1};
inline constexpr CommandField kFrameBitrateMaxReport{5, 2, 1};
inline constexpr CommandField kFrameBitrateMinReport{5, 3, 1};
inline constexpr CommandField kMbratecontrolmask{5, 9, 1};
inline constexpr CommandField kMinimumFrameSizeUnits{5, 10, 2};
inline constexpr uint32_t kMinimumFrameSizeUnits_CompatibilityMode = 0u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16Bytes = 1u;
inline constexpr uint32_t kMinimumFrameSizeUnits_4kb = 2u;
inline constexpr uint32_t kMinimumFrameSizeUnits_16kb = 3u;
inline constexpr CommandField kInterMbForceCbpToZeroControl{5, 12, 1};
inline constexpr CommandField kFrameSizeControl{5, 16, 1};
inline constexpr CommandField kIntraMbConformanceMaxSize{6, 0, 12};
inline constexpr CommandField kInterMbConformanceMaxSize{6, 16, 12};
inline constexpr CommandField kSliceDeltaQpMax0{8, 0, 8};
inline constexpr CommandField kSliceDeltaQpMax1{8, 8, 8};
inline constexpr CommandField kSliceDeltaQpMax2{8, 16, 8};
inline constexpr CommandField kSliceDeltaQpMax3{8, 24, 8};
inline constexpr CommandField kSliceDeltaQpMin0{9, 0, 8};
inline constexpr CommandField kSliceDeltaQpMin1{9, 8, 8};
inline constexpr CommandField kSliceDeltaQpMin2{9, 16, 8};
inline constexpr CommandField kSliceDeltaQpMin3{9, 24, 8};
inline constexpr CommandField kFrameBitrateMin{10, 0, 14};
inline constexpr CommandField kFrameBitrateMinUnitMode{10, 14, 1};
inline constexpr uint32_t kFrameBitrateMinUnitMode_CompatibilityMode = 0u;
inline constexpr uint32_t kFrameBitrateMinUnitMode_NewMode = 1u;
inline constexpr CommandField kFrameBitrateMinUnit{10, 15, 1};
inline constexpr CommandField kFrameBitrateMax{10, 16, 14};
inline constexpr CommandField kFrameBitrateMaxUnitMode{10, 30, 1};
inline constexpr uint32_t kFrameBitrateMaxUnitMode_CompatibilityMode = 0u;
inline constexpr uint32_t kFrameBitrateMaxUnitMode_NewMode = 1u;
inline constexpr CommandField kFrameBitrateMaxUnit{10, 31, 1};
inline constexpr CommandField kFrameBitrateMinDelta{11, 0, 15};
inline constexpr CommandField kFrameBitrateMaxDelta{11, 16, 15};
}  // namespace mfx_mpeg2_pic_state
namespace mfx_pak_insert_object {   // MFX_PAK_INSERT_OBJECT, gen70
inline constexpr uint32_t kHeader = 0x70480000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBitstreamStartReset{1, 0, 1};
inline constexpr CommandField kEndOfSlice{1, 1, 1};
inline constexpr CommandField kLastHeader{1, 2, 1};
inline constexpr CommandField kEmulationByteBitsInsertEnable{1, 3, 1};
inline constexpr CommandField kSkipEmulationByteCount{1, 4, 4};
inline constexpr CommandField kDataBitsInLastDw{1, 8, 6};
inline constexpr CommandField kSliceHeaderIndicator{1, 14, 1};
inline constexpr uint32_t kSliceHeaderIndicator_SliceHeader = 1u;
inline constexpr uint32_t kSliceHeaderIndicator_Legacy = 0u;
inline constexpr CommandField kHeaderLengthExcludedFromSize{1, 15, 1};
inline constexpr uint32_t kHeaderLengthExcludedFromSize_NoAccumulation = 1u;
inline constexpr uint32_t kHeaderLengthExcludedFromSize_Accumulate = 0u;
inline constexpr CommandField kDataByteOffset{1, 16, 2};
inline constexpr CommandGroup kGroup0{2, 0, 32, 0};
inline constexpr CommandField kGroup0InsertDataPayload{0, 0, 32};
}  // namespace mfx_pak_insert_object
namespace mfx_pipe_buf_addr_state {   // MFX_PIPE_BUF_ADDR_STATE, gen110
inline constexpr uint32_t kHeader = 0x70020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 65;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPreDeblockingDestinationAddress{1, 6, 42};
inline constexpr CommandField kPreDeblockingDestinationAttributes{3, 0, 32};
inline constexpr CommandField kPostDeblockingDestinationAddress{4, 6, 42};
inline constexpr CommandField kPostDeblockingDestinationAttributes{6, 0, 32};
inline constexpr CommandField kOriginalUncompressedPictureSourceAddress{7, 6, 42};
inline constexpr CommandField kOriginalUncompressedPictureSourceAttributes{9, 0, 32};
inline constexpr CommandField kStreamOutDataDestinationAddress{10, 6, 42};
inline constexpr CommandField kStreamOutDataDestinationAttributes{12, 0, 32};
inline constexpr CommandField kIntraRowStoreScratchBufferAddress{13, 6, 42};
inline constexpr CommandField kIntraRowStoreScratchBufferAttributes{15, 0, 32};
inline constexpr CommandField kDeblockingFilterRowStoreScratchAddress{16, 6, 42};
inline constexpr CommandField kDeblockingFilterRowStoreScratchAttributes{18, 0, 32};
inline constexpr CommandField kReferencePictureAttributes{51, 0, 32};
inline constexpr CommandField kMbStatusBufferAddress{52, 6, 42};
inline constexpr CommandField kMbStatusBufferAttributes{54, 0, 32};
inline constexpr CommandField kMbIldbStreamOutBufferAddress{55, 6, 42};
inline constexpr CommandField kMbIldbStreamOutBufferAttributes{57, 0, 32};
inline constexpr CommandField kSecondMbIldbStreamOutBufferAddress{58, 6, 42};
inline constexpr CommandField kSecondMbIldbStreamOutBufferAttributes{60, 0, 32};
inline constexpr CommandField kScaledReferenceSurfaceAddress{62, 6, 42};
inline constexpr CommandField kScaledReferenceSurfaceAttributes{64, 0, 32};
inline constexpr CommandGroup kGroup0{19, 0, 64, 16};
inline constexpr CommandField kGroup0ReferencePictureAddress{0, 0, 64};
inline constexpr CommandGroup kGroup1{61, 0, 2, 16};
inline constexpr CommandField kGroup1ReferencePictureMemoryCompressionMode{0, 1, 1};
inline constexpr CommandField kGroup1ReferencePictureMemoryCompressionEnable{0, 0, 1};
}  // namespace mfx_pipe_buf_addr_state
namespace mfx_pipe_mode_select {   // MFX_PIPE_MODE_SELECT, gen110
inline constexpr uint32_t kHeader = 0x70000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 5;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kStandardSelect{1, 0, 4};
inline constexpr uint32_t kStandardSelect_Mpeg2 = 0u;
inline constexpr uint32_t kStandardSelect_Vc1 = 1u;
inline constexpr uint32_t kStandardSelect_Avc = 2u;
inline constexpr uint32_t kStandardSelect_Jpeg = 3u;
inline constexpr uint32_t kStandardSelect_Vp8 = 5u;
inline constexpr uint32_t kStandardSelect_Uvld = 15u;
inline constexpr CommandField kCodecSelect{1, 4, 1};
inline constexpr uint32_t kCodecSelect_Decode = 0u;
inline constexpr uint32_t kCodecSelect_Encode = 1u;
inline constexpr CommandField kStitchMode{1, 5, 1};
inline constexpr CommandField kFrameStatisticsStreamOutEnable{1, 6, 1};
inline constexpr CommandField kScaledSurfaceEnable{1, 7, 1};
inline constexpr CommandField kPreDeblockingOutputEnable{1, 8, 1};
inline constexpr CommandField kPostDeblockingOutputEnable{1, 9, 1};
inline constexpr CommandField kStreamOutEnable{1, 10, 1};
inline constexpr CommandField kPicErrorStatusReportEnable{1, 11, 1};
inline constexpr CommandField kDeblockerStreamOutEnable{1, 12, 1};
inline constexpr CommandField kVdencMode{1, 13, 1};
inline constexpr uint32_t kVdencMode_MbencMode = 0u;
inline constexpr uint32_t kVdencMode_VdencMode = 1u;
inline constexpr CommandField kStandaloneVdencModeEnable{1, 14, 1};
inline constexpr CommandField kDecoderModeSelect{1, 15, 2};
inline constexpr uint32_t kDecoderModeSelect_VldMode = 0u;
inline constexpr uint32_t kDecoderModeSelect_ItMode = 1u;
inline constexpr uint32_t kDecoderModeSelect_DeblockerMode = 2u;
inline constexpr uint32_t kDecoderModeSelect_InterlayerMode = 3u;
inline constexpr CommandField kDecoderShortFormatMode{1, 17, 1};
inline constexpr uint32_t kDecoderShortFormatMode_ShortFormatDriverInterface = 0u;
inline constexpr uint32_t kDecoderShortFormatMode_LongFormatDriverInterface = 1u;
inline constexpr CommandField kExtendedStreamOutEnable{1, 18, 1};
inline constexpr CommandField kAesControl{1, 24, 8};
inline constexpr CommandField kPicStatusErrorReportId{3, 0, 32};
}  // namespace mfx_pipe_mode_select
namespace mfx_qm_state {   // MFX_QM_STATE, gen90
inline constexpr uint32_t kHeader = 0x70070000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 18;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kAvc{1, 0, 2};
inline constexpr uint32_t kAvc_Avc4x4IntraMatrix = 0u;
inline constexpr uint32_t kAvc_Avc4x4InterMatrix = 1u;
inline constexpr uint32_t kAvc_Avc8x8IntraMatrix = 2u;
inline constexpr uint32_t kAvc_Avc8x8InterMatrix = 3u;
inline constexpr CommandField kMpeg2{1, 0, 2};
inline constexpr uint32_t kMpeg2_MpegIntraQuantizerMatrix = 0u;
inline constexpr uint32_t kMpeg2_MpegNonIntraQuantizerMatrix = 1u;
inline constexpr CommandField kJpeg{1, 0, 2};
inline constexpr uint32_t kJpeg_JpegLumaYQuantizerMatrixOrR = 0u;
inline constexpr uint32_t kJpeg_JpegChromaCbQuantizerMatrixOrG = 1u;
inline constexpr uint32_t kJpeg_JpegChromaCrQuantizerMatrixOrB = 2u;
inline constexpr CommandGroup kGroup0{2, 0, 8, 64};
inline constexpr CommandField kGroup0ForwardQuantizerMatrix{0, 0, 8};
}  // namespace mfx_qm_state
namespace mfx_state_pointer {   // MFX_STATE_POINTER, gen70
inline constexpr uint32_t kHeader = 0x70060000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kStatePointerIndex{1, 0, 2};
inline constexpr CommandField kStatePointer{1, 5, 27};
}  // namespace mfx_state_pointer
namespace mfx_stitch_object {   // MFX_STITCH_OBJECT, gen70
inline constexpr uint32_t kHeader = 0x704A0000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 0;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kEndOfSlice{1, 1, 1};
inline constexpr CommandField kLastHeader{1, 2, 1};
inline constexpr CommandField kSourceDataEndingBitInclusion{1, 8, 6};
inline constexpr CommandField kSourceDataStartingByteOffset{1, 16, 2};
inline constexpr CommandField kIndirectDataLength{2, 0, 19};
inline constexpr CommandField kIndirectDataStartAddress{3, 0, 32};
inline constexpr CommandGroup kGroup0{4, 0, 32, 0};
inline constexpr CommandField kGroup0InsertDataPayload{0, 0, 32};
}  // namespace mfx_stitch_object
namespace mfx_surface_state {   // MFX_SURFACE_STATE, gen90
inline constexpr uint32_t kHeader = 0x70010000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfaceId{1, 0, 4};
inline constexpr uint32_t kSurfaceId_ReferencePicture = 0u;
inline constexpr uint32_t kSurfaceId_SourceInputPicture = 4u;
inline constexpr uint32_t kSurfaceId_ReconstructedScaledReferencePicture = 5u;
inline constexpr CommandField kCrVCbUPixelOffsetVDirection{2, 0, 2};
inline constexpr CommandField kWidth{2, 4, 14};
inline constexpr CommandField kHeight{2, 18, 14};
inline constexpr CommandField kTileWalk{3, 0, 1};
inline constexpr uint32_t kTileWalk_Xmajor = 0u;
inline constexpr uint32_t kTileWalk_Ymajor = 1u;
inline constexpr CommandField kTiledSurface{3, 1, 1};
inline constexpr CommandField kHalfPitchForChroma{3, 2, 1};
inline constexpr CommandField kSurfacePitch{3, 3, 17};
inline constexpr CommandField kInterleaveChroma{3, 27, 1};
inline constexpr CommandField kSurfaceFormat{3, 28, 4};
inline constexpr uint32_t kSurfaceFormat_YcrcbNormal = 0u;
inline constexpr uint32_t kSurfaceFormat_YcrcbSwapuvy = 1u;
inline constexpr uint32_t kSurfaceFormat_YcrcbSwapuv = 2u;
inline constexpr uint32_t kSurfaceFormat_YcrcbSwapy = 3u;
inline constexpr uint32_t kSurfaceFormat_Planar4208 = 4u;
inline constexpr uint32_t kSurfaceFormat_Planar4118 = 5u;
inline constexpr uint32_t kSurfaceFormat_Planar4228 = 6u;
inline constexpr uint32_t kSurfaceFormat_StmmDnStatistics = 7u;
inline constexpr uint32_t kSurfaceFormat_R10g10b10a2Unorm = 8u;
inline constexpr uint32_t kSurfaceFormat_R8g8b8a8Unorm = 9u;
inline constexpr uint32_t kSurfaceFormat_R8b8UnormCrcb = 10u;
inline constexpr uint32_t kSurfaceFormat_R8UnormCrCb = 11u;
inline constexpr uint32_t kSurfaceFormat_Y8Unorm = 12u;
inline constexpr CommandField kYOffsetForUCb{4, 0, 15};
inline constexpr CommandField kXOffsetForUCb{4, 16, 15};
inline constexpr CommandField kYOffsetForVCr{5, 0, 16};
inline constexpr CommandField kXOffsetForVCr{5, 16, 13};
}  // namespace mfx_surface_state
namespace mfx_vc1_directmode_state {   // MFX_VC1_DIRECTMODE_STATE, gen80
inline constexpr uint32_t kHeader = 0x72020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 7;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDirectMvWriteBufferAddress{1, 0, 64};
inline constexpr CommandField kDirectMvWriteBufferAttributes{3, 0, 32};
inline constexpr CommandField kDirectMvReadBufferAddress{4, 0, 64};
inline constexpr CommandField kDirectMvReadBufferAttributes{6, 0, 32};
}  // namespace mfx_vc1_directmode_state
namespace mfx_vc1_pred_pipe_state {   // MFX_VC1_PRED_PIPE_STATE, gen70
inline constexpr uint32_t kHeader = 0x72010000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kReferenceFrameBoundaryReplicationMode{1, 4, 4};
inline constexpr CommandField kVinIntensitycompSingleBwden{1, 8, 2};
inline constexpr CommandField kVinIntensitycompSingleFwden{1, 10, 2};
inline constexpr CommandField kVinIntensitycompDoubleBwden{1, 12, 2};
inline constexpr CommandField kVinIntensitycompDoubleFwden{1, 14, 2};
inline constexpr CommandField kLumscale1SingleFwd{2, 0, 6};
inline constexpr CommandField kLumscale2SingleFwd{2, 8, 6};
inline constexpr CommandField kLumshift1SingleFwd{2, 16, 6};
inline constexpr CommandField kLumshift2SingleFwd{2, 24, 6};
inline constexpr CommandField kLumscale1DoubleFwd{3, 0, 6};
inline constexpr CommandField kLumscale2DoubleFwd{3, 8, 6};
inline constexpr CommandField kLumshift1DoubleFwd{3, 16, 6};
inline constexpr CommandField kLumshift2DoubleFwd{3, 24, 6};
inline constexpr CommandField kLumscale1SingleBwd{4, 0, 6};
inline constexpr CommandField kLumscale2SingleBwd{4, 8, 6};
inline constexpr CommandField kLumshift1SingleBwd{4, 16, 6};
inline constexpr CommandField kLumshift2SingleBwd{4, 24, 6};
inline constexpr CommandField kLumscale1DoubleBwd{5, 0, 6};
inline constexpr CommandField kLumscale2DoubleBwd{5, 8, 6};
inline constexpr CommandField kLumshift1DoubleBwd{5, 16, 6};
inline constexpr CommandField kLumshift2DoubleBwd{5, 24, 6};
}  // namespace mfx_vc1_pred_pipe_state
namespace mfx_vp8_bsp_buf_base_addr_state {   // MFX_VP8_BSP_BUF_BASE_ADDR_STATE, gen90
inline constexpr uint32_t kHeader = 0x74430000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kFrameHeaderAddress{1, 0, 64};
inline constexpr CommandField kFrameHeaderAttributes{3, 0, 32};
inline constexpr CommandField kIntermediateBufferAddress{4, 0, 64};
inline constexpr CommandField kIntermediateBufferAttributes{6, 0, 32};
inline constexpr CommandField kIntermediateBufferPartitionOffset{7, 0, 256};
inline constexpr CommandField kIntermediateBufferMaxSize{15, 0, 32};
inline constexpr CommandField kFinalFrameAddress{16, 0, 64};
inline constexpr CommandField kFinalFrameAttributes{18, 0, 32};
inline constexpr CommandField kFinalFrameByteOffset{19, 0, 6};
inline constexpr CommandField kStreamOutAddress{20, 0, 64};
inline constexpr CommandField kStreamOutAttributes{22, 0, 32};
inline constexpr CommandField kCoeffProbsStreamInSurfaceAddress{23, 0, 64};
inline constexpr CommandField kCoeffProbsStreamInSurfaceAttributes{25, 0, 32};
inline constexpr CommandField kTokenStatisticsSurfaceAddress{26, 0, 64};
inline constexpr CommandField kTokenStatisticsSurfaceAttributes{28, 0, 32};
inline constexpr CommandField kMpcRowStoreSurfaceAddress{29, 0, 64};
inline constexpr CommandField kMpcRowStoreSurfaceAttributes{31, 0, 32};
}  // namespace mfx_vp8_bsp_buf_base_addr_state
namespace mfx_vp8_encoder_cfg {   // MFX_VP8_ENCODER_CFG, gen110
inline constexpr uint32_t kHeader = 0x74410000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kPerformanceCounterEnable{1, 0, 1};
inline constexpr CommandField kFinalBitstreamOutputDisable{1, 1, 1};
inline constexpr CommandField kTokenStatisticsOutputEnable{1, 2, 1};
inline constexpr CommandField kBitstreamStatisticsOutputEnable{1, 3, 1};
inline constexpr CommandField kUpdateSegmentFeatureDataFlag{1, 4, 1};
inline constexpr CommandField kSkipFinalBitstreamWhenOverUnderflow{1, 5, 1};
inline constexpr CommandField kRateControlInitialPass{1, 6, 1};
inline constexpr CommandField kPerSegmentDeltaQindexLoopfilterDisable{1, 7, 1};
inline constexpr CommandField kFinerBrcEnable{1, 8, 1};
inline constexpr CommandField kCompressedBitstreamOutputDisable{1, 9, 1};
inline constexpr CommandField kVbspUnitPowerClockGatingDisable{1, 10, 1};
inline constexpr CommandField kMaxFrameBitCountRateControlEnable{2, 0, 1};
inline constexpr CommandField kMinFrameBitCountRateControlEnable{2, 1, 1};
inline constexpr CommandField kMaxInterMbBitCountCheckEnable{2, 2, 1};
inline constexpr CommandField kMaxIntraMbBitCountCheckEnable{2, 3, 1};
inline constexpr CommandField kIntermediateBitBufferOverrunEnable{2, 4, 1};
inline constexpr CommandField kFinalBitstreamBufferOverrunEnable{2, 5, 1};
inline constexpr CommandField kQindexClampHighForUnderflow{2, 6, 1};
inline constexpr CommandField kQindexClampHighForOverflow{2, 7, 1};
inline constexpr CommandField kMaxInterMbBitCount{3, 0, 12};
inline constexpr CommandField kMaxIntraMbBitCountLimit{3, 16, 12};
inline constexpr CommandField kFrameBitrateMax{4, 0, 14};
inline constexpr CommandField kFrameBitrateMaxUnit{4, 14, 1};
inline constexpr CommandField kFrameBitrateMaxUnitMode{4, 15, 1};
inline constexpr uint32_t kFrameBitrateMaxUnitMode_CompatibilityMode = 0u;
inline constexpr uint32_t kFrameBitrateMaxUnitMode_NewMode = 1u;
inline constexpr CommandField kFrameBitrateMin{4, 16, 14};
inline constexpr CommandField kFrameBitrateMinUnit{4, 30, 1};
inline constexpr CommandField kFrameBitrateMinUnitMode{4, 31, 1};
inline constexpr uint32_t kFrameBitrateMinUnitMode_CompatibilityMode = 0u;
inline constexpr uint32_t kFrameBitrateMinUnitMode_NewMode = 1u;
inline constexpr CommandField kFrameDeltaQindexMax0{5, 0, 8};
inline constexpr CommandField kFrameDeltaQindexMax1{5, 8, 8};
inline constexpr CommandField kFrameDeltaQindexMax2{5, 16, 8};
inline constexpr CommandField kFrameDeltaQindexMax3{5, 24, 8};
inline constexpr CommandField kFrameDeltaQindexMin0{6, 0, 8};
inline constexpr CommandField kFrameDeltaQindexMin1{6, 8, 8};
inline constexpr CommandField kFrameDeltaQindexMin2{6, 16, 8};
inline constexpr CommandField kFrameDeltaQindexMin3{6, 24, 8};
inline constexpr CommandField kPerSegmentFrameDeltaQindexMax1{7, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaQindexMin1{8, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaQindexMax2{9, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaQindexMin2{10, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaQindexMax3{11, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaQindexMin3{12, 0, 32};
inline constexpr CommandField kFrameDeltaLoopFilterMax0{13, 0, 8};
inline constexpr CommandField kFrameDeltaLoopFilterMax1{13, 8, 8};
inline constexpr CommandField kFrameDeltaLoopFilterMax2{13, 16, 8};
inline constexpr CommandField kFrameDeltaLoopFilterMax3{13, 24, 8};
inline constexpr CommandField kFrameDeltaLoopFilterMin0{14, 0, 8};
inline constexpr CommandField kFrameDeltaLoopFilterMin1{14, 8, 8};
inline constexpr CommandField kFrameDeltaLoopFilterMin2{14, 16, 8};
inline constexpr CommandField kFrameDeltaLoopFilterMin3{14, 24, 8};
inline constexpr CommandField kPerSegmentFrameDeltaLoopFilterMax1{15, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaLoopFilterMin1{16, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaLoopFilterMax2{17, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaLoopFilterMin2{18, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaLoopFilterMax3{19, 0, 32};
inline constexpr CommandField kPerSegmentFrameDeltaLoopFilterMin3{20, 0, 32};
inline constexpr CommandField kFrameBitrateMaxDelta{21, 0, 15};
inline constexpr CommandField kFrameBitrateMinDelta{21, 16, 15};
inline constexpr CommandField kMinimumFrameSize{22, 0, 16};
inline constexpr CommandField kMinimumFrameSizeUnit{22, 16, 2};
inline constexpr uint32_t kMinimumFrameSizeUnit_CompatibilityMode = 0u;
inline constexpr uint32_t kMinimumFrameSizeUnit_NewMode = 1u;
inline constexpr CommandField kBitstreamFormatVersion{22, 20, 3};
inline constexpr CommandField kShowFrame{22, 23, 1};
inline constexpr CommandField kHorizontalSizeCode{23, 0, 16};
inline constexpr CommandField kVerticalSizeCode{23, 16, 16};
inline constexpr CommandField kFrameHeaderBitCount{24, 0, 32};
inline constexpr CommandField kFrameHeaderBinBufferQindexUpdatePointer{25, 0, 32};
inline constexpr CommandField kFrameHeaderBinBufferLoopFilterUpdatePointer{26, 0, 32};
inline constexpr CommandField kFrameHeaderBinBufferTokenUpdatePointer{27, 0, 32};
inline constexpr CommandField kFrameHeaderBinBufferMvUpdatePointer{28, 0, 32};
inline constexpr CommandField kCv0{29, 0, 4};
inline constexpr CommandField kCv1{29, 4, 4};
inline constexpr CommandField kCv2{29, 8, 4};
inline constexpr CommandField kCv3{29, 12, 4};
inline constexpr CommandField kCv4{29, 16, 4};
inline constexpr CommandField kCv5{29, 20, 4};
inline constexpr CommandField kCv6{29, 24, 4};
inline constexpr CommandField kCv7{29, 28, 4};
}  // namespace mfx_vp8_encoder_cfg
namespace mfx_vp8_pak_object {   // MFX_VP8_PAK_OBJECT, gen90
inline constexpr uint32_t kHeader = 0x74490000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 7;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kIndirectPakMvDataLength{1, 0, 10};
inline constexpr CommandField kEnableInlineMvData{1, 29, 1};
inline constexpr CommandField kIndirectPakMvDataStartAddressOffset{2, 0, 29};
inline constexpr CommandField kInlineData{3, 0, 128};
}  // namespace mfx_vp8_pak_object
namespace mfx_vp8_pic_state {   // MFX_VP8_PIC_STATE, gen110
inline constexpr uint32_t kHeader = 0x74000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 3};
inline constexpr CommandField kMediaCommandOpcode{0, 24, 3};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kFrameWidth{1, 0, 8};
inline constexpr CommandField kFrameHeight{1, 16, 8};
inline constexpr CommandField kMcFilterSelect{2, 0, 1};
inline constexpr CommandField kChromaFullPixelMcFilterMode{2, 1, 1};
inline constexpr CommandField kDblkFilterType{2, 4, 1};
inline constexpr CommandField kKeyFrame{2, 5, 1};
inline constexpr CommandField kSegmentationIdStreamOutEnable{2, 6, 1};
inline constexpr CommandField kSegmentationIdStreamInEnable{2, 7, 1};
inline constexpr CommandField kSegmentEnable{2, 8, 1};
inline constexpr CommandField kUpdateMbSegmentMap{2, 9, 1};
inline constexpr CommandField kMbNocoeffSkip{2, 10, 1};
inline constexpr CommandField kModeReferenceLoopFilterDeltaEnable{2, 11, 1};
inline constexpr CommandField kGoldenRefPictureMvSignBias{2, 12, 1};
inline constexpr CommandField kAlternateRefPicMvSignBias{2, 13, 1};
inline constexpr CommandField kDeblockSharpnessLevel{2, 16, 3};
inline constexpr CommandField kLog2NumOfPartition{2, 24, 2};
inline constexpr uint32_t kLog2NumOfPartition_1TokenPartition = 0u;
inline constexpr uint32_t kLog2NumOfPartition_2TokenPartition = 1u;
inline constexpr uint32_t kLog2NumOfPartition_4TokenPartition = 2u;
inline constexpr uint32_t kLog2NumOfPartition_8TokenPartition = 3u;
inline constexpr CommandField kDblkFilterLevelForSegment0{3, 0, 6};
inline constexpr CommandField kDblkFilterLevelForSegment1{3, 8, 6};
inline constexpr CommandField kDblkFilterLevelForSegment2{3, 16, 6};
inline constexpr CommandField kDblkFilterLevelForSegment3{3, 24, 6};
inline constexpr CommandField kSegment0Qindex{4, 0, 7};
inline constexpr CommandField kSegment1Qindex{4, 8, 7};
inline constexpr CommandField kSegment2Qindex{4, 16, 7};
inline constexpr CommandField kSegment3Qindex{4, 24, 7};
inline constexpr CommandField kY2dcQindexDelta{5, 0, 4};
inline constexpr CommandField kY2acQindexDeltaSign{5, 4, 1};
inline constexpr CommandField kY2acQindexDelta{5, 8, 4};
inline constexpr CommandField kY2acQindexSign{5, 12, 1};
inline constexpr CommandField kUvdcQindexDelta{5, 16, 4};
inline constexpr CommandField kUvdcQindexDeltaSign{5, 20, 1};
inline constexpr CommandField kUvacQindexDelta{5, 24, 4};
inline constexpr CommandField kUvacQindexDeltaSign{5, 28, 1};
inline constexpr CommandField kY1dcQindexDelta{6, 0, 4};
inline constexpr CommandField kY1dcQindexDeltaSign{6, 4, 1};
inline constexpr CommandField kClampQindexLow{7, 0, 7};
inline constexpr CommandField kClampQindexHigh{7, 8, 7};
inline constexpr CommandField kQuantizerValue1Uvdc{8, 0, 9};
inline constexpr CommandField kQuantizerValue1Uvac{8, 16, 9};
inline constexpr CommandField kQuantizerValue1Y2dc{9, 0, 9};
inline constexpr CommandField kQuantizerValue1Y2ac{9, 16, 9};
inline constexpr CommandField kQuantizerValue2Y1dc{10, 0, 9};
inline constexpr CommandField kQuantizerValue2Y1ac{10, 16, 9};
inline constexpr CommandField kQuantizerValue2Uvdc{11, 0, 9};
inline constexpr CommandField kQuantizerValue2Uvac{11, 16, 9};
inline constexpr CommandField kQuantizerValue2Y2dc{12, 0, 9};
inline constexpr CommandField kQuantizerValue2Y2ac{12, 16, 9};
inline constexpr CommandField kQuantizerValue3Y1dc{13, 0, 9};
inline constexpr CommandField kQuantizerValue3Y1ac{13, 16, 9};
inline constexpr CommandField kQuantizerValue3Uvdc{14, 0, 9};
inline constexpr CommandField kQuantizerValue3Uvac{14, 16, 9};
inline constexpr CommandField kQuantizerValue3Y2dc{15, 0, 9};
inline constexpr CommandField kQuantizerValue3Y2ac{15, 16, 9};
inline constexpr CommandField kCoeffprobabilityStreamInAddress{16, 6, 42};
inline constexpr CommandField kCoeffprobabilityStreamInMocs{18, 0, 7};
inline constexpr CommandField kCoeffprobabilityStreamInArbitrationPriorityControl{18, 7, 2};
inline constexpr uint32_t kCoeffprobabilityStreamInArbitrationPriorityControl_HighestPriority = 0u;
inline constexpr uint32_t kCoeffprobabilityStreamInArbitrationPriorityControl_SecondHighestPriority = 1u;
inline constexpr uint32_t kCoeffprobabilityStreamInArbitrationPriorityControl_ThirdHighestPriority = 2u;
inline constexpr uint32_t kCoeffprobabilityStreamInArbitrationPriorityControl_LowestPriority = 3u;
inline constexpr CommandField kCoeffprobabilityStreamInMemoryCompressionEnable{18, 9, 1};
inline constexpr CommandField kCoeffprobabilityStreamInMemoryCompressionMode{18, 10, 1};
inline constexpr CommandField kCoeffprobabilityStreamInTiledResourceMode{18, 13, 2};
inline constexpr uint32_t kCoeffprobabilityStreamInTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kCoeffprobabilityStreamInTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kCoeffprobabilityStreamInTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kMbsegmentidtreeprobs0{19, 0, 8};
inline constexpr CommandField kMbsegmentidtreeprobs1{19, 8, 8};
inline constexpr CommandField kMbsegmentidtreeprobs2{19, 16, 8};
inline constexpr CommandField kInterpredfromgrefrefprob{20, 0, 8};
inline constexpr CommandField kInterpredfromlastrefprob{20, 8, 8};
inline constexpr CommandField kIntrambprob{20, 16, 8};
inline constexpr CommandField kMbnocoeffskipfalseprob{20, 24, 8};
inline constexpr CommandField kYmodeprob0{21, 0, 8};
inline constexpr CommandField kYmodeprob1{21, 8, 8};
inline constexpr CommandField kYmodeprob2{21, 16, 8};
inline constexpr CommandField kYmodeprob3{21, 24, 8};
inline constexpr CommandField kUvmodeprob0{22, 0, 8};
inline constexpr CommandField kUvmodeprob1{22, 8, 8};
inline constexpr CommandField kUvmodeprob2{22, 16, 8};
inline constexpr CommandField kMvupdateprobs00{23, 0, 8};
inline constexpr CommandField kMvupdateprobs01{23, 8, 8};
inline constexpr CommandField kMvupdateprobs02{23, 16, 8};
inline constexpr CommandField kMvupdateprobs03{23, 24, 8};
inline constexpr CommandField kMvupdateprobs04{24, 0, 8};
inline constexpr CommandField kMvupdateprobs05{24, 8, 8};
inline constexpr CommandField kMvupdateprobs06{24, 16, 8};
inline constexpr CommandField kMvupdateprobs07{24, 24, 8};
inline constexpr CommandField kMvupdateprobs08{25, 0, 8};
inline constexpr CommandField kMvupdateprobs09{25, 8, 8};
inline constexpr CommandField kMvupdateprobs010{25, 16, 8};
inline constexpr CommandField kMvupdateprobs011{25, 24, 8};
inline constexpr CommandField kMvupdateprobs012{26, 0, 8};
inline constexpr CommandField kMvupdateprobs013{26, 8, 8};
inline constexpr CommandField kMvupdateprobs014{26, 16, 8};
inline constexpr CommandField kMvupdateprobs015{26, 24, 8};
inline constexpr CommandField kMvupdateprobs016{27, 0, 8};
inline constexpr CommandField kMvupdateprobs017{27, 8, 8};
inline constexpr CommandField kMvupdateprobs018{27, 16, 8};
inline constexpr CommandField kMvupdateprobs10{28, 0, 8};
inline constexpr CommandField kMvupdateprobs11{28, 8, 8};
inline constexpr CommandField kMvupdateprobs12{28, 16, 8};
inline constexpr CommandField kMvupdateprobs13{28, 24, 8};
inline constexpr CommandField kMvupdateprobs14{29, 0, 8};
inline constexpr CommandField kMvupdateprobs15{29, 8, 8};
inline constexpr CommandField kMvupdateprobs16{29, 16, 8};
inline constexpr CommandField kMvupdateprobs17{29, 24, 8};
inline constexpr CommandField kMvupdateprobs18{30, 0, 8};
inline constexpr CommandField kMvupdateprobs19{30, 8, 8};
inline constexpr CommandField kMvupdateprobs110{30, 16, 8};
inline constexpr CommandField kMvupdateprobs111{30, 24, 8};
inline constexpr CommandField kMvupdateprobs112{31, 0, 8};
inline constexpr CommandField kMvupdateprobs113{31, 8, 8};
inline constexpr CommandField kMvupdateprobs114{31, 16, 8};
inline constexpr CommandField kMvupdateprobs115{31, 24, 8};
inline constexpr CommandField kMvupdateprobs116{32, 0, 8};
inline constexpr CommandField kMvupdateprobs117{32, 8, 8};
inline constexpr CommandField kMvupdateprobs118{32, 16, 8};
inline constexpr CommandField kReflfdelta0{33, 0, 7};
inline constexpr CommandField kReflfdelta1{33, 8, 7};
inline constexpr CommandField kReflfdelta2{33, 16, 7};
inline constexpr CommandField kReflfdelta3{33, 24, 7};
inline constexpr CommandField kModelfdelta0{34, 0, 7};
inline constexpr CommandField kModelfdelta1{34, 8, 7};
inline constexpr CommandField kModelfdelta2{34, 16, 7};
inline constexpr CommandField kModelfdelta3{34, 24, 7};
inline constexpr CommandField kSegmentationIdStreamAddress{35, 0, 48};
inline constexpr CommandField kCoeffprobabilityStreamInMocsDw37{37, 0, 7};
inline constexpr CommandField kSegmentationIdStreamArbitrationPriorityControl{37, 7, 2};
inline constexpr uint32_t kSegmentationIdStreamArbitrationPriorityControl_HighestPriority = 0u;
inline constexpr uint32_t kSegmentationIdStreamArbitrationPriorityControl_SecondHighestPriority = 1u;
inline constexpr uint32_t kSegmentationIdStreamArbitrationPriorityControl_ThirdHighestPriority = 2u;
inline constexpr uint32_t kSegmentationIdStreamArbitrationPriorityControl_LowestPriority = 3u;
inline constexpr CommandField kSegmentationIdStreamMemoryCompressionEnable{37, 9, 1};
inline constexpr CommandField kSegmentationIdStreamMemoryCompressionMode{37, 10, 1};
inline constexpr CommandField kSegmentationIdStreamTiledResourceMode{37, 13, 2};
inline constexpr uint32_t kSegmentationIdStreamTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kSegmentationIdStreamTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kSegmentationIdStreamTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kNonzero[] = {kCoeffprobabilityStreamInMocsDw37};
}  // namespace mfx_vp8_pic_state
namespace mfx_wait {   // MFX_WAIT, gen75
inline constexpr uint32_t kHeader = 0x68000000;
inline constexpr uint32_t kBias = 1;
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 6};
inline constexpr CommandField kMfxSyncControlFlag{0, 8, 1};
inline constexpr CommandField kSubopcode{0, 16, 11};
inline constexpr CommandField kCommandSubtype{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
}  // namespace mfx_wait
namespace sfc_avs_chroma_coeff_table {   // SFC_AVS_CHROMA_COEFF_TABLE, gen90
inline constexpr uint32_t kHeader = 0x75060000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 65;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kAvsChromaCoefficientTableBody{1, 0, 2048};
}  // namespace sfc_avs_chroma_coeff_table
namespace sfc_avs_luma_coeff_table {   // SFC_AVS_LUMA_COEFF_TABLE, gen90
inline constexpr uint32_t kHeader = 0x75050000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 129;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kAvsLumaCoefficientTableBody{1, 0, 4224};
}  // namespace sfc_avs_luma_coeff_table
namespace sfc_avs_state {   // SFC_AVS_STATE, gen110
inline constexpr uint32_t kHeader = 0x75020000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kAvsStateBody{1, 0, 1536};
}  // namespace sfc_avs_state
namespace sfc_frame_start {   // SFC_FRAME_START, gen90
inline constexpr uint32_t kHeader = 0x75040000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kFrameStartBody{1, 0, 32};
}  // namespace sfc_frame_start
namespace sfc_ief_state {   // SFC_IEF_STATE, gen90
inline constexpr uint32_t kHeader = 0x75030000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 24;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSfcIefStateBody{1, 0, 736};
}  // namespace sfc_ief_state
namespace sfc_lock {   // SFC_LOCK, gen90
inline constexpr uint32_t kHeader = 0x75000000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSfcLockBody{1, 0, 32};
}  // namespace sfc_lock
namespace sfc_state {   // SFC_STATE, gen110
inline constexpr uint32_t kHeader = 0x75010000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 32;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSfcPipeMode{1, 0, 4};
inline constexpr CommandField kSfcInputChromaSubSampling{1, 4, 4};
inline constexpr uint32_t kSfcInputChromaSubSampling_400 = 0u;
inline constexpr uint32_t kSfcInputChromaSubSampling_420 = 1u;
inline constexpr uint32_t kSfcInputChromaSubSampling_422Horizontal = 2u;
inline constexpr uint32_t kSfcInputChromaSubSampling_444ProgressiveInterleaved = 4u;
inline constexpr CommandField kVdVeInputOrderingMode{1, 8, 3};
inline constexpr CommandField kInputFrameResolutionWidth{2, 0, 12};
inline constexpr CommandField kInputFrameResolutionHeight{2, 16, 12};
inline constexpr CommandField kOutputSurfaceFormatType{3, 0, 4};
inline constexpr CommandField kRgbaChannelSwapEnable{3, 5, 1};
inline constexpr CommandField kOutputChromaDownsamplingCoSitingPositionVerticalDirection{3, 8, 4};
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_08LeftFullPixel = 0u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_18 = 1u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_1428 = 2u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_38 = 3u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_1248 = 4u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_58 = 5u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_3468 = 6u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_78 = 7u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionVerticalDirection_88 = 8u;
inline constexpr CommandField kOutputChromaDownsamplingCoSitingPositionHorizontalDirection{3, 12, 4};
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_08LeftFullPixel = 0u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_18 = 1u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_1428 = 2u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_38 = 3u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_1248 = 4u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_58 = 5u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_3468 = 6u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_78 = 7u;
inline constexpr uint32_t kOutputChromaDownsamplingCoSitingPositionHorizontalDirection_88 = 8u;
inline constexpr CommandField kIefEnable{4, 0, 1};
inline constexpr CommandField kSkinToneTunedIefEnable{4, 1, 1};
inline constexpr CommandField kIef4SmoothEnable{4, 2, 1};
inline constexpr CommandField kAvsFilterMode{4, 4, 2};
inline constexpr uint32_t kAvsFilterMode_5x5PolyPhaseFilterBilinear = 0u;
inline constexpr uint32_t kAvsFilterMode_8x8PolyPhaseFilterBilinear = 1u;
inline constexpr uint32_t kAvsFilterMode_BilinearFilterOnly = 2u;
inline constexpr CommandField kAdaptiveFilterForAllChannels{4, 6, 1};
inline constexpr CommandField kAvsScalingEnable{4, 7, 1};
inline constexpr CommandField kBypassYAdaptiveFiltering{4, 8, 1};
inline constexpr CommandField kBypassXAdaptiveFiltering{4, 9, 1};
inline constexpr CommandField kRgbAdaptive{4, 10, 1};
inline constexpr CommandField kChromaUpsamplingEnable{4, 12, 1};
inline constexpr CommandField kMirrorType{4, 13, 1};
inline constexpr uint32_t kMirrorType_HorizontalFlip = 0u;
inline constexpr uint32_t kMirrorType_VerticalFlip = 1u;
inline constexpr CommandField kMirrorMode{4, 14, 1};
inline constexpr CommandField kRotationMode{4, 16, 2};
inline constexpr uint32_t kRotationMode_0 = 0u;
inline constexpr uint32_t kRotationMode_90Cw = 1u;
inline constexpr uint32_t kRotationMode_180Cw = 2u;
inline constexpr uint32_t kRotationMode_270Cw = 3u;
inline constexpr CommandField kColorFillEnable{4, 18, 1};
inline constexpr CommandField kCscEnable{4, 19, 1};
inline constexpr CommandField kBitDepth{4, 20, 2};
inline constexpr uint32_t kBitDepth_10Bit = 0u;
inline constexpr uint32_t kBitDepth_16Bit = 1u;
inline constexpr CommandField kSourceRegionWidth{5, 0, 12};
inline constexpr CommandField kSourceRegionHeight{5, 16, 12};
inline constexpr CommandField kSourceRegionHorizontalOffset{6, 0, 12};
inline constexpr CommandField kSourceRegionVerticalOffset{6, 16, 12};
inline constexpr CommandField kOutputFrameWidth{7, 0, 12};
inline constexpr CommandField kOutputFrameHeight{7, 16, 12};
inline constexpr CommandField kScaledRegionSizeWidth{8, 0, 12};
inline constexpr CommandField kScaledRegionSizeHeight{8, 16, 12};
inline constexpr CommandField kScaledRegionHorizontalOffset{9, 0, 13};
inline constexpr CommandField kScaledRegionVerticalOffset{9, 16, 13};
inline constexpr CommandField kGrayBarPixelUG{10, 0, 10};
inline constexpr CommandField kGrayBarPixelYR{10, 16, 10};
inline constexpr CommandField kGrayBarPixelA{11, 0, 10};
inline constexpr CommandField kGrayBarPixelVB{11, 16, 10};
inline constexpr CommandField kUvDefaultValueForUChannel{12, 0, 10};
inline constexpr CommandField kUvDefaultValueForVChannel{12, 16, 10};
inline constexpr CommandField kAlphaDefaultValue{13, 0, 10};
inline constexpr CommandField kScalingFactorHeight{14, 0, 21};
inline constexpr CommandField kScalingFactorWidth{15, 0, 21};
inline constexpr CommandField kOutputFrameAddress{17, 12, 36};
inline constexpr CommandField kOutputFrameMocs{19, 0, 7};
inline constexpr CommandField kOutputFrameArbitrationPriorityControl{19, 7, 2};
inline constexpr CommandField kOutputFrameMemoryCompressionEnable{19, 9, 1};
inline constexpr CommandField kOutputFrameMemoryCompressionMode{19, 10, 1};
inline constexpr CommandField kOutputFrameCacheSelect{19, 12, 1};
inline constexpr CommandField kOutputFrameTiledMode{19, 13, 2};
inline constexpr uint32_t kOutputFrameTiledMode_TrmodeNone = 0u;
inline constexpr uint32_t kOutputFrameTiledMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kOutputFrameTiledMode_TrmodeTileys = 2u;
inline constexpr CommandField kAvsLineBufferAddress{20, 12, 36};
inline constexpr CommandField kAvsLineBufferMocs{22, 0, 7};
inline constexpr CommandField kAvsLineBufferArbitrationPriorityControl{22, 7, 2};
inline constexpr CommandField kAvsLineBufferMemoryCompressionEnable{22, 9, 1};
inline constexpr CommandField kAvsLineBufferMemoryCompressionMode{22, 10, 1};
inline constexpr uint32_t kAvsLineBufferMemoryCompressionMode_HorizontalCompressionMode = 0u;
inline constexpr CommandField kAvsLineBufferCacheSelect{22, 12, 1};
inline constexpr uint32_t kAvsLineBufferCacheSelect_Llc = 0u;
inline constexpr CommandField kAvsLineBufferTiledMode{22, 13, 2};
inline constexpr uint32_t kAvsLineBufferTiledMode_TrmodeNone = 0u;
inline constexpr uint32_t kAvsLineBufferTiledMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kAvsLineBufferTiledMode_TrmodeTileys = 2u;
inline constexpr CommandField kIefLineBufferAddress{23, 12, 36};
inline constexpr CommandField kIefLineBufferMocs{25, 0, 7};
inline constexpr CommandField kIefLineBufferArbitrationPriorityControl{25, 7, 2};
inline constexpr CommandField kIefLineBufferMemoryCompressionEnable{25, 9, 1};
inline constexpr CommandField kIefLineBufferMemoryCompressionMode{25, 10, 1};
inline constexpr CommandField kIefLineBufferCacheSelect{25, 12, 1};
inline constexpr CommandField kIefLineBufferTiledMode{25, 13, 2};
inline constexpr uint32_t kIefLineBufferTiledMode_TrmodeNone = 0u;
inline constexpr uint32_t kIefLineBufferTiledMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kIefLineBufferTiledMode_TrmodeTileys = 2u;
inline constexpr CommandField kOutputSurfaceTileWalk{29, 0, 1};
inline constexpr uint32_t kOutputSurfaceTileWalk_Xmajor = 0u;
inline constexpr uint32_t kOutputSurfaceTileWalk_Ymajor = 1u;
inline constexpr CommandField kOutputSurfaceTiled{29, 1, 1};
inline constexpr CommandField kOutputSurfaceHalfPitchForChroma{29, 2, 1};
inline constexpr CommandField kOutputSurfacePitch{29, 3, 17};
inline constexpr CommandField kOutputSurfaceInterleaveChromaEnable{29, 27, 1};
inline constexpr CommandField kOutputSurfaceFormat{29, 28, 4};
inline constexpr CommandField kOutputSurfaceYOffsetForU{30, 0, 14};
inline constexpr CommandField kOutputSurfaceXOffsetForU{30, 16, 14};
inline constexpr CommandField kOutputSurfaceYOffsetForV{31, 0, 14};
inline constexpr CommandField kOutputSurfaceXOffsetForV{31, 16, 14};
inline constexpr CommandField kNonzero[] = {kOutputFrameMocs, kAvsLineBufferMocs, kIefLineBufferMocs};
}  // namespace sfc_state
namespace vdenc_const_qpt_state {   // VDENC_CONST_QPT_STATE, gen90
inline constexpr uint32_t kHeader = 0x70860000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 61;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandGroup kGroup0{1, 0, 8, 42};
inline constexpr CommandField kGroup0QpLambdaArrayIndex{0, 0, 8};
inline constexpr CommandGroup kGroup1{12, 0, 16, 27};
inline constexpr CommandField kGroup1SkipThresholdArrayIndex{0, 0, 16};
inline constexpr CommandGroup kGroup2{26, 0, 16, 27};
inline constexpr CommandField kGroup2SicForwardTransformCoeffThresholdMatrix0ArrayIndex{0, 0, 16};
inline constexpr CommandGroup kGroup3{40, 0, 8, 27};
inline constexpr CommandField kGroup3SicForwardTransformCoeffThresholdMatrix135ArrayIndex{0, 0, 8};
inline constexpr CommandGroup kGroup4{47, 0, 8, 27};
inline constexpr CommandField kGroup4SicForwardTransformCoeffThresholdMatrix2ArrayIndex{0, 0, 8};
inline constexpr CommandGroup kGroup5{54, 0, 8, 27};
inline constexpr CommandField kGroup5SicForwardTransformCoeffThresholdMatrix46ArrayIndex{0, 0, 8};
}  // namespace vdenc_const_qpt_state
namespace vdenc_ds_ref_surface_state {   // VDENC_DS_REF_SURFACE_STATE, gen110
inline constexpr uint32_t kHeader = 0x70830000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfaceState0{2, 0, 128};
inline constexpr CommandField kSurfaceState1{6, 0, 128};
}  // namespace vdenc_ds_ref_surface_state
namespace vdenc_img_state {   // VDENC_IMG_STATE, gen110
inline constexpr uint32_t kHeader = 0x70850000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 35;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kBidirectionalMixDisable{1, 2, 1};
inline constexpr CommandField kVdencPerfmode{1, 3, 1};
inline constexpr uint32_t kVdencPerfmode_Speed = 1u;
inline constexpr CommandField kTimeBudgetOverflowCheck{1, 4, 1};
inline constexpr CommandField kVdencExtendedPakObjCmdEnable{1, 6, 1};
inline constexpr CommandField kTransform8x8{1, 7, 1};
inline constexpr CommandField kVdencL1CachePriority{1, 8, 2};
inline constexpr CommandField kLambdaValueForTrellis{1, 16, 16};
inline constexpr CommandField kBidirectionalWeight{2, 16, 6};
inline constexpr CommandField kUnidirectionalMixDisable{2, 28, 1};
inline constexpr CommandField kPictureWidth{3, 16, 16};
inline constexpr CommandField kSubPelMode{4, 12, 2};
inline constexpr CommandField kForwardTransformSkipCheckEnable{4, 17, 1};
inline constexpr CommandField kBmeDisableForFbrMessage{4, 18, 1};
inline constexpr CommandField kBlockBasedSkipEnable{4, 19, 1};
inline constexpr CommandField kInterSadMeasureAdjustment{4, 20, 2};
inline constexpr uint32_t kInterSadMeasureAdjustment_None = 0u;
inline constexpr uint32_t kInterSadMeasureAdjustment_HaarTransformAdjusted = 2u;
inline constexpr CommandField kIntraSadMeasureAdjustment{4, 22, 2};
inline constexpr uint32_t kIntraSadMeasureAdjustment_None = 0u;
inline constexpr uint32_t kIntraSadMeasureAdjustment_HaarTransformAdjusted = 2u;
inline constexpr CommandField kSubMbSubPartitionMask{4, 24, 7};
inline constexpr CommandField kBlockBasedSkipType{4, 31, 1};
inline constexpr CommandField kPictureHeight{5, 0, 16};
inline constexpr CommandField kCrePrefetchEnable{5, 16, 1};
inline constexpr CommandField kHmeRef1Disable{5, 17, 1};
inline constexpr CommandField kMbSliceThresholdValue{5, 18, 4};
inline constexpr CommandField kConstrainedIntraPrediction{5, 26, 1};
inline constexpr CommandField kPictureType{5, 29, 2};
inline constexpr uint32_t kPictureType_I = 0u;
inline constexpr uint32_t kPictureType_P = 1u;
inline constexpr CommandField kSliceMbHeight{6, 0, 16};
inline constexpr CommandField kHme0XOffset{7, 0, 8};
inline constexpr CommandField kHme0YOffset{7, 8, 8};
inline constexpr CommandField kHme1XOffset{7, 16, 8};
inline constexpr CommandField kHme1YOffset{7, 24, 8};
inline constexpr CommandField kLumaIntraPartitionMask{8, 0, 5};
inline constexpr CommandField kNonSkipZeroMvCostAdded{8, 5, 1};
inline constexpr CommandField kNonSkipMbModeCostAdded{8, 6, 1};
inline constexpr CommandField kMvCostScalingFactor{8, 16, 2};
inline constexpr uint32_t kMvCostScalingFactor_Qpel = 0u;
inline constexpr uint32_t kMvCostScalingFactor_Hpel = 1u;
inline constexpr uint32_t kMvCostScalingFactor_Pel = 2u;
inline constexpr uint32_t kMvCostScalingFactor_2pel = 3u;
inline constexpr CommandField kBilinearFilterEnable{8, 18, 1};
inline constexpr CommandField kRefidCostModeSelect{8, 22, 1};
inline constexpr CommandField kMode0Cost{9, 0, 8};
inline constexpr CommandField kMode1Cost{9, 8, 8};
inline constexpr CommandField kMode2Cost{9, 16, 8};
inline constexpr CommandField kMode3Cost{9, 24, 8};
inline constexpr CommandField kMode4Cost{10, 0, 8};
inline constexpr CommandField kMode5Cost{10, 8, 8};
inline constexpr CommandField kMode6Cost{10, 16, 8};
inline constexpr CommandField kMode7Cost{10, 24, 8};
inline constexpr CommandField kMode8Cost{11, 0, 8};
inline constexpr CommandField kMode9Cost{11, 8, 8};
inline constexpr CommandField kRefidCost{11, 16, 8};
inline constexpr CommandField kChromaIntraModeCost{11, 24, 8};
inline constexpr CommandField kMvCost{12, 0, 64};
inline constexpr CommandField kQpprimey{14, 0, 8};
inline constexpr CommandField kTargetsizeinword{14, 24, 8};
inline constexpr CommandField kAvcIntra4x4ModeMask{17, 0, 9};
inline constexpr CommandField kAvcIntra8x8ModeMask{17, 16, 9};
inline constexpr CommandField kAvcIntra16x16ModeMask{18, 0, 4};
inline constexpr CommandField kAvcIntraChromaModeMask{18, 4, 4};
inline constexpr CommandField kIntraComputeType{18, 8, 2};
inline constexpr CommandField kPenaltyForIntra16x16NonDcPrediction{20, 0, 8};
inline constexpr CommandField kPenaltyForIntra8x8NonDcPrediction{20, 8, 8};
inline constexpr CommandField kPenaltyForIntra4x4NonDcPrediction{20, 16, 8};
inline constexpr CommandField kIntraRefreshMbPosition{21, 0, 8};
inline constexpr CommandField kIntraRefreshMbSize{21, 8, 8};
inline constexpr CommandField kIntraRefreshEnable{21, 16, 1};
inline constexpr CommandField kIntraRefreshMode{21, 17, 1};
inline constexpr uint32_t kIntraRefreshMode_RowBased = 0u;
inline constexpr uint32_t kIntraRefreshMode_ColumnBased = 1u;
inline constexpr CommandField kQpAdjustmentForRollingI{21, 24, 8};
inline constexpr CommandField kPanicmodembthreshold{22, 0, 16};
inline constexpr CommandField kSmallmbsizeinword{22, 16, 8};
inline constexpr CommandField kLargembsizeinword{22, 24, 8};
inline constexpr CommandField kL0NumberOfReferences{23, 0, 8};
inline constexpr CommandField kL1NumberOfReferences{23, 16, 8};
inline constexpr CommandField kMacroblockBudget{24, 0, 16};
inline constexpr CommandField kInitialTime{24, 16, 16};
inline constexpr CommandField kHmeRefWindowsCombiningThreshold{26, 8, 8};
inline constexpr CommandField kMaxHorizontalMvRange{27, 0, 16};
inline constexpr CommandField kMaxVerticalMvRange{27, 16, 16};
inline constexpr CommandField kHmeMvCost{28, 0, 64};
inline constexpr CommandField kRoiQpAdjustmentForZone0{30, 0, 4};
inline constexpr CommandField kRoiQpAdjustmentForZone1{30, 4, 4};
inline constexpr CommandField kRoiQpAdjustmentForZone2{30, 8, 4};
inline constexpr CommandField kRoiQpAdjustmentForZone3{30, 12, 4};
inline constexpr CommandField kQpAdjustmentForShapeBestIntra4x4Winner{30, 16, 4};
inline constexpr CommandField kQpAdjustmentForShapeBestIntra8x8Winner{30, 20, 4};
inline constexpr CommandField kQpAdjustmentForShapeBestIntra16x16Winner{30, 24, 4};
inline constexpr CommandField kBestDistortionQpAdjustmentForZone0{31, 0, 4};
inline constexpr CommandField kBestDistortionQpAdjustmentForZone1{31, 4, 4};
inline constexpr CommandField kBestDistortionQpAdjustmentForZone2{31, 8, 4};
inline constexpr CommandField kBestDistortionQpAdjustmentForZone3{31, 12, 4};
inline constexpr CommandField kSadHaarThreshold0{31, 16, 16};
inline constexpr CommandField kSadHaarThreshold1{32, 0, 16};
inline constexpr CommandField kSadHaarThreshold2{32, 16, 16};
inline constexpr CommandField kMaxQp{33, 0, 8};
inline constexpr CommandField kMinQp{33, 8, 8};
inline constexpr CommandField kMaxDeltaQp{33, 24, 4};
inline constexpr CommandField kRoiEnable{34, 0, 1};
inline constexpr CommandField kFwdPredictor0MvEnable{34, 1, 1};
inline constexpr CommandField kBwdPredictor1MvEnable{34, 2, 1};
inline constexpr CommandField kMbLevelQpEnable{34, 3, 1};
inline constexpr CommandField kTargetsizeinwordsmbMaxsizeinwordsmbEnable{34, 4, 1};
inline constexpr CommandField kPpmvDisable{34, 8, 1};
inline constexpr CommandField kCoefficientClampEnable{34, 9, 1};
inline constexpr CommandField kLongTermReferenceFrameBwdRef0Indicator{34, 10, 1};
inline constexpr CommandField kLongTermReferenceFrameFwdRef2Indicator{34, 11, 1};
inline constexpr CommandField kLongTermReferenceFrameFwdRef1Indicator{34, 12, 1};
inline constexpr CommandField kLongTermReferenceFrameFwdRef0Indicator{34, 13, 1};
inline constexpr CommandField kMidpointSadHaar{34, 16, 16};
}  // namespace vdenc_img_state
namespace vdenc_pipe_buf_addr_state {   // VDENC_PIPE_BUF_ADDR_STATE, gen110
inline constexpr uint32_t kHeader = 0x70840000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 62;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kDsFwdRef0{1, 0, 96};
inline constexpr CommandField kDsFwdRef1{4, 0, 96};
inline constexpr CommandField kOriginalUncompressedPicture{10, 0, 96};
inline constexpr CommandField kStreamInDataPicture{13, 0, 96};
inline constexpr CommandField kRowStoreScratchBuffer{16, 0, 96};
inline constexpr CommandField kColocatedMvReadBuffer{19, 0, 96};
inline constexpr CommandField kFwdRef0{22, 0, 96};
inline constexpr CommandField kFwdRef1{25, 0, 96};
inline constexpr CommandField kFwdRef2{28, 0, 96};
inline constexpr CommandField kBwdRef0{31, 0, 96};
inline constexpr CommandField kVdencStatisticsStreamOut{34, 0, 96};
inline constexpr CommandField kDsFwdRef04x{37, 0, 96};
inline constexpr CommandField kDsFwdRef14x{40, 0, 96};
inline constexpr CommandField kVdencCuRecordStreamOutBuffer{46, 0, 96};
inline constexpr CommandField kVdencLcuPakObjCmdBuffer{49, 0, 96};
inline constexpr CommandField kScaledReferenceSurface8x{52, 0, 96};
inline constexpr CommandField kScaledReferenceSurface4x{55, 0, 96};
inline constexpr CommandField kVp9SegmentationMapStreamInBuffer{58, 0, 96};
inline constexpr CommandField kVp9SegmentationMapStreamOutBuffer{61, 0, 32};
inline constexpr CommandField kWeightsHistogramStreamOutOffset{62, 0, 96};
}  // namespace vdenc_pipe_buf_addr_state
namespace vdenc_pipe_mode_select {   // VDENC_PIPE_MODE_SELECT, gen110
inline constexpr uint32_t kHeader = 0x70800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kStandardSelect{1, 0, 4};
inline constexpr uint32_t kStandardSelect_Hevc = 0u;
inline constexpr uint32_t kStandardSelect_Vp9 = 1u;
inline constexpr uint32_t kStandardSelect_Avc = 2u;
inline constexpr CommandField kScalabilityMode{1, 4, 1};
inline constexpr CommandField kFrameStatisticsStreamOutEnable{1, 5, 1};
inline constexpr CommandField kVdencPakObjCmdStreamOutEnable{1, 6, 1};
inline constexpr CommandField kTlbPrefetchEnable{1, 7, 1};
inline constexpr CommandField kPakThresholdCheckEnable{1, 8, 1};
inline constexpr CommandField kVdencStreamInEnable{1, 9, 1};
inline constexpr CommandField kDownscaled8xWriteDisable{1, 10, 1};
inline constexpr CommandField kDownscaled4xWriteDisable{1, 11, 1};
inline constexpr CommandField kBitDepth{1, 12, 3};
inline constexpr uint32_t kBitDepth_8Bit = 0u;
inline constexpr uint32_t kBitDepth_10Bit = 2u;
inline constexpr CommandField kPakChromaSubSamplingType{1, 15, 2};
inline constexpr uint32_t kPakChromaSubSamplingType_420 = 1u;
inline constexpr uint32_t kPakChromaSubSamplingType_444 = 3u;
inline constexpr CommandField kOutputRangeControlAfterColorSpaceConversion{1, 17, 1};
inline constexpr CommandField kDisableSpeedModeFetchOptimization{1, 31, 1};
}  // namespace vdenc_pipe_mode_select
namespace vdenc_ref_surface_state {   // VDENC_REF_SURFACE_STATE, gen90
inline constexpr uint32_t kHeader = 0x70820000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfaceState{2, 0, 128};
}  // namespace vdenc_ref_surface_state
namespace vdenc_src_surface_state {   // VDENC_SRC_SURFACE_STATE, gen90
inline constexpr uint32_t kHeader = 0x70810000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kSurfaceState{2, 0, 128};
}  // namespace vdenc_src_surface_state
namespace vdenc_walker_state {   // VDENC_WALKER_STATE, gen110
inline constexpr uint32_t kHeader = 0x70870000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kMbLcuStartYPosition{1, 0, 9};
inline constexpr CommandField kMbLcuStartXPosition{1, 16, 9};
inline constexpr CommandField kFirstSuperSlice{1, 28, 1};
inline constexpr CommandField kNextSliceMbStartYPosition{2, 0, 10};
inline constexpr CommandField kNextSliceMbLcuStartXPosition{2, 16, 10};
inline constexpr CommandField kLog2WeightDenominatorLuma{3, 0, 3};
inline constexpr CommandField kHevcVp9Log2WeightDenominatorLuma{3, 4, 3};
inline constexpr CommandField kNumberOfParallelEngines{3, 9, 2};
inline constexpr CommandField kTileNumber{3, 24, 8};
inline constexpr CommandField kTileStartCtbY{4, 0, 16};
inline constexpr CommandField kTileStartCtbX{4, 16, 16};
inline constexpr CommandField kTileWidth{5, 0, 16};
inline constexpr CommandField kTileHeight{5, 16, 16};
inline constexpr CommandField kTileStreamInOffsetEnable{6, 0, 1};
inline constexpr CommandField kTileStreamInOffset{6, 6, 26};
inline constexpr CommandField kTileRowStoreOffsetEnable{7, 0, 1};
inline constexpr CommandField kTileRowStoreOffset{7, 6, 26};
inline constexpr CommandField kTileStreamOutOffsetEnable{8, 0, 1};
inline constexpr CommandField kTileStreamOutOffset{8, 6, 26};
inline constexpr CommandField kTileLcuStreamOutOffsetEnable{9, 0, 1};
inline constexpr CommandField kTileLcuStreamOutOffset{9, 6, 26};
}  // namespace vdenc_walker_state
namespace vdenc_weightsoffsets_state {   // VDENC_WEIGHTSOFFSETS_STATE, gen110
inline constexpr uint32_t kHeader = 0x70880000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kWeightsForwardReference0{1, 0, 8};
inline constexpr CommandField kOffsetForwardReference0{1, 8, 8};
inline constexpr CommandField kWeightsForwardReference1{1, 16, 8};
inline constexpr CommandField kOffsetForwardReference1{1, 24, 8};
inline constexpr CommandField kWeightsForwardReference2{2, 0, 8};
inline constexpr CommandField kOffsetForwardReference2{2, 8, 8};
inline constexpr CommandField kHevcVp9WeightsBackwardReference0{2, 16, 8};
inline constexpr CommandField kHevcVp9OffsetBackwardReference0{2, 24, 8};
}  // namespace vdenc_weightsoffsets_state
namespace vd_pipeline_flush {   // VD_PIPELINE_FLUSH, gen90
inline constexpr uint32_t kHeader = 0x77800000;
inline constexpr uint32_t kBias = 2;
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr uint32_t kEngines = kEngineVideo;
inline constexpr CommandField kDwordLength{0, 0, 12};
inline constexpr CommandField kSubopcodeB{0, 16, 5};
inline constexpr CommandField kSubopcodeA{0, 21, 2};
inline constexpr CommandField kMediaCommandOpcode{0, 23, 4};
inline constexpr CommandField kPipeline{0, 27, 2};
inline constexpr CommandField kCommandType{0, 29, 3};
inline constexpr CommandField kHevcPipelineDone{1, 0, 1};
inline constexpr CommandField kVdEncPipelineDone{1, 1, 1};
inline constexpr CommandField kMfxPipelineDone{1, 3, 1};
inline constexpr CommandField kVdCommandMessageParserDone{1, 4, 1};
inline constexpr CommandField kHevcPipelineCommandFlush{1, 16, 1};
inline constexpr CommandField kVdEncPipelineCommandFlush{1, 17, 1};
inline constexpr CommandField kMfxPipelineCommandFlush{1, 19, 1};
}  // namespace vd_pipeline_flush
}  // namespace video

namespace structure {
namespace gfx3dstate_constant_body {   // 3DSTATE_CONSTANT_BODY, gen80
inline constexpr uint32_t kLength = 10;   // dwords; 0: variable
inline constexpr CommandGroup kGroup0{0, 0, 16, 4};
inline constexpr CommandField kGroup0ReadLength{0, 0, 16};
inline constexpr CommandGroup kGroup1{2, 0, 64, 4};
inline constexpr CommandField kGroup1Buffer{0, 5, 59};
}  // namespace gfx3dstate_constant_body
namespace binding_table_edit_entry {   // BINDING_TABLE_EDIT_ENTRY, gen75
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kSurfaceStatePointer{0, 0, 16};
inline constexpr CommandField kBindingTableIndex{0, 16, 8};
}  // namespace binding_table_edit_entry
namespace binding_table_state {   // BINDING_TABLE_STATE, gen80
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kSurfaceStatePointer{0, 6, 26};
}  // namespace binding_table_state
namespace blend_state {   // BLEND_STATE, gen80
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kYDitherOffset{0, 19, 2};
inline constexpr CommandField kXDitherOffset{0, 21, 2};
inline constexpr CommandField kColorDitherEnable{0, 23, 1};
inline constexpr CommandField kAlphaTestFunction{0, 24, 3};
inline constexpr CommandField kAlphaTestEnable{0, 27, 1};
inline constexpr CommandField kAlphaToCoverageDitherEnable{0, 28, 1};
inline constexpr CommandField kAlphaToOneEnable{0, 29, 1};
inline constexpr CommandField kIndependentAlphaBlendEnable{0, 30, 1};
inline constexpr CommandField kAlphaToCoverageEnable{0, 31, 1};
inline constexpr CommandGroup kGroup0{1, 0, 64, 0};
inline constexpr CommandField kGroup0Entry{0, 0, 64};
}  // namespace blend_state
namespace blend_state_entry {   // BLEND_STATE_ENTRY, gen80
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kWriteDisableBlue{0, 0, 1};
inline constexpr CommandField kWriteDisableGreen{0, 1, 1};
inline constexpr CommandField kWriteDisableRed{0, 2, 1};
inline constexpr CommandField kWriteDisableAlpha{0, 3, 1};
inline constexpr CommandField kAlphaBlendFunction{0, 5, 3};
inline constexpr CommandField kDestinationAlphaBlendFactor{0, 8, 5};
inline constexpr CommandField kSourceAlphaBlendFactor{0, 13, 5};
inline constexpr CommandField kColorBlendFunction{0, 18, 3};
inline constexpr CommandField kDestinationBlendFactor{0, 21, 5};
inline constexpr CommandField kSourceBlendFactor{0, 26, 5};
inline constexpr CommandField kColorBufferBlendEnable{0, 31, 1};
inline constexpr CommandField kPostBlendColorClampEnable{1, 0, 1};
inline constexpr CommandField kPreBlendColorClampEnable{1, 1, 1};
inline constexpr CommandField kColorClampRange{1, 2, 2};
inline constexpr uint32_t kColorClampRange_ColorclampUnorm = 0u;
inline constexpr uint32_t kColorClampRange_ColorclampSnorm = 1u;
inline constexpr uint32_t kColorClampRange_ColorclampRtformat = 2u;
inline constexpr CommandField kPreBlendSourceOnlyClampEnable{1, 4, 1};
inline constexpr CommandField kLogicOpFunction{1, 27, 4};
inline constexpr CommandField kLogicOpEnable{1, 31, 1};
}  // namespace blend_state_entry
namespace cc_viewport {   // CC_VIEWPORT, gen40
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kMinimumDepth{0, 0, 32};
inline constexpr CommandField kMaximumDepth{1, 0, 32};
}  // namespace cc_viewport
namespace chroma_filter_coefficients_array {   // CHROMA_FILTER_COEFFICIENTS_ARRAY, gen110
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kTable1xFilterCoefficientN2{0, 0, 8};
inline constexpr CommandField kTable1yFilterCoefficientN2{0, 8, 8};
inline constexpr CommandField kTable1xFilterCoefficientN3{0, 16, 8};
inline constexpr CommandField kTable1yFilterCoefficientN3{0, 24, 8};
inline constexpr CommandField kTable1xFilterCoefficientN4{1, 0, 8};
inline constexpr CommandField kTable1yFilterCoefficientN4{1, 8, 8};
inline constexpr CommandField kTable1xFilterCoefficientN5{1, 16, 8};
inline constexpr CommandField kTable1yFilterCoefficientN5{1, 24, 8};
}  // namespace chroma_filter_coefficients_array
namespace clear_color {   // CLEAR_COLOR, gen110
inline constexpr uint32_t kLength = 8;   // dwords; 0: variable
inline constexpr CommandField kRawClearColorRed{0, 0, 32};
inline constexpr CommandField kRawClearColorGreen{1, 0, 32};
inline constexpr CommandField kRawClearColorBlue{2, 0, 32};
inline constexpr CommandField kRawClearColorAlpha{3, 0, 32};
inline constexpr CommandField kConvertedClearValueHiLow{4, 0, 64};
}  // namespace clear_color
namespace color_calc_state {   // COLOR_CALC_STATE, gen90
inline constexpr uint32_t kLength = 6;   // dwords; 0: variable
inline constexpr CommandField kAlphaTestFormat{0, 0, 1};
inline constexpr uint32_t kAlphaTestFormat_AlphatestUnorm8 = 0u;
inline constexpr uint32_t kAlphaTestFormat_AlphatestFloat32 = 1u;
inline constexpr CommandField kRoundDisableFunctionDisable{0, 15, 1};
inline constexpr CommandField kAlphaReferenceValueAsUnorm8{1, 0, 32};
inline constexpr CommandField kAlphaReferenceValueAsFloat32{1, 0, 32};
inline constexpr CommandField kBlendConstantColorRed{2, 0, 32};
inline constexpr CommandField kBlendConstantColorGreen{3, 0, 32};
inline constexpr CommandField kBlendConstantColorBlue{4, 0, 32};
inline constexpr CommandField kBlendConstantColorAlpha{5, 0, 32};
}  // namespace color_calc_state
namespace filter_coefficient {   // FILTER_COEFFICIENT, gen80
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kFilterCoefficient{0, 0, 8};
}  // namespace filter_coefficient
namespace framedeltaqp {   // FRAMEDELTAQP, gen90
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandGroup kGroup0{0, 0, 8, 8};
inline constexpr CommandField kGroup0FrameDeltaQp{0, 0, 8};
}  // namespace framedeltaqp
namespace framedeltaqprange {   // FRAMEDELTAQPRANGE, gen90
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandGroup kGroup0{0, 0, 8, 8};
inline constexpr CommandField kGroup0FrameDeltaQpRange{0, 0, 8};
}  // namespace framedeltaqprange
namespace gather_constant_entry {   // GATHER_CONSTANT_ENTRY, gen75
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kBindingTableIndexOffset{0, 0, 4};
inline constexpr CommandField kChannelMask{0, 4, 4};
inline constexpr CommandField kConstantBufferOffset{0, 8, 8};
}  // namespace gather_constant_entry
namespace hcp_pak_insert_object_indirect_payload {   // HCP_PAK_INSERT_OBJECT_INDIRECT_PAYLOAD, gen90
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr CommandField kIndirectPayloadDataSizeInBits{0, 0, 32};
inline constexpr CommandField kIndirectPayloadBaseAddress{1, 0, 64};
inline constexpr CommandField kIndirectPayloadBaseAddress2{3, 0, 32};
}  // namespace hcp_pak_insert_object_indirect_payload
namespace hcp_ref_list_entry {   // HCP_REF_LIST_ENTRY, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kReferencePictureTbValue{0, 0, 8};
inline constexpr CommandField kListEntry{0, 8, 3};
inline constexpr CommandField kChromaWeightedPrediction{0, 11, 1};
inline constexpr uint32_t kChromaWeightedPrediction_Default = 0u;
inline constexpr uint32_t kChromaWeightedPrediction_Explicit = 1u;
inline constexpr CommandField kLumaWeightedPrediction{0, 12, 1};
inline constexpr uint32_t kLumaWeightedPrediction_Default = 0u;
inline constexpr uint32_t kLumaWeightedPrediction_Explicit = 1u;
inline constexpr CommandField kLongTermReference{0, 13, 1};
inline constexpr CommandField kFieldPic{0, 14, 1};
inline constexpr CommandField kTopField{0, 15, 1};
}  // namespace hcp_ref_list_entry
namespace hcp_tile_position_in_ctb {   // HCP_TILE_POSITION_IN_CTB, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kCtbpos0I{0, 0, 8};
inline constexpr CommandField kCtbpos1I{0, 8, 8};
inline constexpr CommandField kCtbpos2I{0, 16, 8};
inline constexpr CommandField kCtbpos3I{0, 24, 8};
}  // namespace hcp_tile_position_in_ctb
namespace hcp_tile_position_in_ctb_msb {   // HCP_TILE_POSITION_IN_CTB_MSB, gen110
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandGroup kGroup0{0, 0, 2, 22};
inline constexpr CommandField kGroup0CtbRowPositionOfTileColumn{0, 0, 2};
}  // namespace hcp_tile_position_in_ctb_msb
namespace hcp_weightoffset_chroma_entry {   // HCP_WEIGHTOFFSET_CHROMA_ENTRY, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kDeltaChromaWeightLx0{0, 0, 8};
inline constexpr CommandField kChromaOffsetLx0{0, 8, 8};
inline constexpr CommandField kDeltaChromaWeightLx1{0, 16, 8};
inline constexpr CommandField kChromaOffsetLx1{0, 24, 8};
}  // namespace hcp_weightoffset_chroma_entry
namespace hcp_weightoffset_chroma_ext_entry {   // HCP_WEIGHTOFFSET_CHROMA_EXT_ENTRY, gen110
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kChromaOffsetLx0MsbyteI{0, 0, 8};
inline constexpr CommandField kChromaOffsetLx0MsbyteI1{0, 8, 8};
inline constexpr CommandField kChromaOffsetLx1MsbyteI{0, 16, 8};
inline constexpr CommandField kChromaOffsetLx1MsbyteI1{0, 24, 8};
}  // namespace hcp_weightoffset_chroma_ext_entry
namespace hcp_weightoffset_luma_entry {   // HCP_WEIGHTOFFSET_LUMA_ENTRY, gen110
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kDeltaLumaWeightLx{0, 0, 8};
inline constexpr CommandField kLumaOffsetLx{0, 8, 8};
inline constexpr CommandField kLumaOffsetLxMsbyte{0, 24, 8};
}  // namespace hcp_weightoffset_luma_entry
namespace hevc_arbitration_priority {   // HEVC_ARBITRATION_PRIORITY, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kPriority{0, 0, 2};
inline constexpr uint32_t kPriority_HighestPriority = 0u;
inline constexpr uint32_t kPriority_SecondHighestPriority = 1u;
inline constexpr uint32_t kPriority_ThirdHighestPriority = 2u;
inline constexpr uint32_t kPriority_LowestPriority = 3u;
}  // namespace hevc_arbitration_priority
namespace hevc_vp9_rdoq_lambda_fields {   // HEVC_VP9_RDOQ_LAMBDA_FIELDS, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kLambdaValue0{0, 0, 16};
inline constexpr CommandField kLambdaValue1{0, 16, 16};
}  // namespace hevc_vp9_rdoq_lambda_fields
namespace huc_virtual_addr_region {   // HUC_VIRTUAL_ADDR_REGION, gen90
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr CommandField kAddress{0, 0, 64};
inline constexpr CommandField kAddressAttributes{2, 0, 32};
}  // namespace huc_virtual_addr_region
namespace image_state_cost {   // IMAGE_STATE_COST, gen110
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kMv0Cost{0, 0, 8};
inline constexpr CommandField kMv1Cost{0, 8, 8};
inline constexpr CommandField kMv2Cost{0, 16, 8};
inline constexpr CommandField kMv3Cost{0, 24, 8};
inline constexpr CommandField kMv4Cost{1, 0, 8};
inline constexpr CommandField kMv5Cost{1, 8, 8};
inline constexpr CommandField kMv6Cost{1, 16, 8};
inline constexpr CommandField kMv7Cost{1, 24, 8};
}  // namespace image_state_cost
namespace inline_data_description_for_mfd_avc_bsd_object {   // INLINE_DATA_DESCRIPTION_FOR_MFD_AVC_BSD_OBJECT, gen110
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr CommandField kMbErrorConcealmentPSliceWeightPredictionDisable{0, 0, 1};
inline constexpr CommandField kMbErrorConcealmentPSliceMotionVectorsOverrideDisable{0, 1, 1};
inline constexpr CommandField kMbErrorConcealmentBSpatialWeightPredictionDisable{0, 3, 1};
inline constexpr CommandField kMbErrorConcealmentBSpatialMotionVectorsOverrideDisable{0, 4, 1};
inline constexpr CommandField kMbErrorConcealmentBSpatialPredictionMode{0, 6, 2};
inline constexpr CommandField kMbHeaderErrorHandling{0, 8, 1};
inline constexpr CommandField kEntropyErrorHandling{0, 10, 1};
inline constexpr CommandField kMprErrorHandling{0, 12, 1};
inline constexpr CommandField kBsdPrematureCompleteErrorHandling{0, 14, 1};
inline constexpr CommandField kConcealmentPictureId{0, 16, 6};
inline constexpr CommandField kMbErrorConcealmentBTemporalWeightPredictionDisable{0, 24, 1};
inline constexpr CommandField kMbErrorConcealmentBTemporalMotionVectorsOverrideEnable{0, 25, 1};
inline constexpr CommandField kMbErrorConcealmentBTemporalPredictionMode{0, 27, 2};
inline constexpr CommandField kIntraPredmode{0, 29, 1};
inline constexpr CommandField kInitCurrentMbNumber{0, 30, 1};
inline constexpr CommandField kConcealmentMethod{0, 31, 1};
inline constexpr CommandField kFirstMbBitOffset{1, 0, 3};
inline constexpr CommandField kLastSlice{1, 3, 1};
inline constexpr CommandField kEmulationPreventionBytePresent{1, 4, 1};
inline constexpr CommandField kFixPrevMbSkipped{1, 7, 1};
inline constexpr CommandField kFirstMbByteOffsetOfSliceDataOrSliceHeader{1, 16, 16};
inline constexpr CommandField kIntraPredictionErrorControl{2, 0, 1};
inline constexpr CommandField kIntra8x84x4PredictionErrorConcealmentControl{2, 1, 1};
inline constexpr CommandField kBSliceTemporalInterConcealmentMode{2, 4, 3};
inline constexpr CommandField kBSliceSpatialInterConcealmentMode{2, 8, 3};
inline constexpr CommandField kBSliceInterDirectTypeConcealmentMode{2, 12, 2};
inline constexpr CommandField kBSliceConcealmentMode{2, 15, 1};
inline constexpr uint32_t kBSliceConcealmentMode_IntraConcealment = 1u;
inline constexpr uint32_t kBSliceConcealmentMode_InterConcealment = 0u;
inline constexpr CommandField kPSliceInterConcealmentMode{2, 16, 3};
inline constexpr CommandField kPSliceConcealmentMode{2, 23, 1};
inline constexpr uint32_t kPSliceConcealmentMode_IntraConcealment = 1u;
inline constexpr uint32_t kPSliceConcealmentMode_InterConcealment = 0u;
inline constexpr CommandField kConcealmentReferencePictureFieldBit{2, 24, 6};
inline constexpr CommandField kISliceConcealmentMode{2, 31, 1};
inline constexpr uint32_t kISliceConcealmentMode_IntraConcealment = 1u;
inline constexpr uint32_t kISliceConcealmentMode_InterConcealment = 0u;
}  // namespace inline_data_description_for_mfd_avc_bsd_object
namespace interface_descriptor_data {   // INTERFACE_DESCRIPTOR_DATA, gen90
inline constexpr uint32_t kLength = 8;   // dwords; 0: variable
inline constexpr CommandField kKernelStartPointer{0, 6, 42};
inline constexpr CommandField kSoftwareExceptionEnable{2, 7, 1};
inline constexpr CommandField kMaskStackExceptionEnable{2, 11, 1};
inline constexpr CommandField kIllegalOpcodeExceptionEnable{2, 13, 1};
inline constexpr CommandField kFloatingPointMode{2, 16, 1};
inline constexpr uint32_t kFloatingPointMode_Ieee754 = 0u;
inline constexpr uint32_t kFloatingPointMode_Alternate = 1u;
inline constexpr CommandField kThreadPriority{2, 17, 1};
inline constexpr uint32_t kThreadPriority_NormalPriority = 0u;
inline constexpr uint32_t kThreadPriority_HighPriority = 1u;
inline constexpr CommandField kSingleProgramFlow{2, 18, 1};
inline constexpr CommandField kDenormMode{2, 19, 1};
inline constexpr uint32_t kDenormMode_Ftz = 0u;
inline constexpr uint32_t kDenormMode_Setbykernel = 1u;
inline constexpr CommandField kSamplerCount{3, 2, 3};
inline constexpr uint32_t kSamplerCount_NoSamplersUsed = 0u;
inline constexpr uint32_t kSamplerCount_Between1And4SamplersUsed = 1u;
inline constexpr uint32_t kSamplerCount_Between5And8SamplersUsed = 2u;
inline constexpr uint32_t kSamplerCount_Between9And12SamplersUsed = 3u;
inline constexpr uint32_t kSamplerCount_Between13And16SamplersUsed = 4u;
inline constexpr CommandField kSamplerStatePointer{3, 5, 27};
inline constexpr CommandField kBindingTableEntryCount{4, 0, 5};
inline constexpr CommandField kBindingTablePointer{4, 5, 11};
inline constexpr CommandField kConstantUrbEntryReadOffset{5, 0, 16};
inline constexpr CommandField kConstantUrbEntryReadLength{5, 16, 16};
inline constexpr CommandField kNumberOfThreadsInGpgpuThreadGroup{6, 0, 10};
inline constexpr CommandField kGlobalBarrierEnable{6, 15, 1};
inline constexpr CommandField kSharedLocalMemorySize{6, 16, 5};
inline constexpr uint32_t kSharedLocalMemorySize_Encodes0k = 0u;
inline constexpr uint32_t kSharedLocalMemorySize_Encodes1k = 1u;
inline constexpr uint32_t kSharedLocalMemorySize_Encodes2k = 2u;
inline constexpr uint32_t kSharedLocalMemorySize_Encodes4k = 3u;
inline constexpr uint32_t kSharedLocalMemorySize_Encodes8k = 4u;
inline constexpr uint32_t kSharedLocalMemorySize_Encodes16k = 5u;
inline constexpr uint32_t kSharedLocalMemorySize_Encodes32k = 6u;
inline constexpr uint32_t kSharedLocalMemorySize_Encodes64k = 7u;
inline constexpr CommandField kBarrierEnable{6, 21, 1};
inline constexpr CommandField kRoundingMode{6, 22, 2};
inline constexpr uint32_t kRoundingMode_Rtne = 0u;
inline constexpr uint32_t kRoundingMode_Ru = 1u;
inline constexpr uint32_t kRoundingMode_Rd = 2u;
inline constexpr uint32_t kRoundingMode_Rtz = 3u;
inline constexpr CommandField kCrossThreadConstantDataReadLength{7, 0, 8};
}  // namespace interface_descriptor_data
namespace luma_filter_coefficients_array {   // LUMA_FILTER_COEFFICIENTS_ARRAY, gen110
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr CommandField kTable0xFilterCoefficientN0{0, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN0{0, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN1{0, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN1{0, 24, 8};
inline constexpr CommandField kTable0xFilterCoefficientN2{1, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN2{1, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN3{1, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN3{1, 24, 8};
inline constexpr CommandField kTable0xFilterCoefficientN4{2, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN4{2, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN5{2, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN5{2, 24, 8};
inline constexpr CommandField kTable0xFilterCoefficientN6{3, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN6{3, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN7{3, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN7{3, 24, 8};
}  // namespace luma_filter_coefficients_array
namespace memoryaddressattributes {   // MEMORYADDRESSATTRIBUTES, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kMocs{0, 0, 7};
inline constexpr CommandField kArbitrationPriorityControl{0, 7, 2};
inline constexpr CommandField kMemoryCompressionEnable{0, 9, 1};
inline constexpr CommandField kMemoryCompressionMode{0, 10, 1};
inline constexpr CommandField kRowStoreScratchBufferCacheSelect{0, 12, 1};
inline constexpr uint32_t kRowStoreScratchBufferCacheSelect_Llc = 0u;
inline constexpr uint32_t kRowStoreScratchBufferCacheSelect_InternalMediaStorage = 1u;
inline constexpr CommandField kTiledResourceMode{0, 13, 2};
inline constexpr uint32_t kTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace memoryaddressattributes
namespace mfd_mpeg2_bsd_object_inline_data_description {   // MFD_MPEG2_BSD_OBJECT_INLINE_DATA_DESCRIPTION, gen75
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kFirstMbBitOffset{0, 0, 3};
inline constexpr CommandField kLastMb{0, 3, 1};
inline constexpr CommandField kLastPicSlice{0, 5, 1};
inline constexpr CommandField kSliceConcealmentType{0, 6, 1};
inline constexpr CommandField kSliceConcealmentOverride{0, 7, 1};
inline constexpr CommandField kMbCount{0, 8, 8};
inline constexpr CommandField kSliceVerticalPosition{0, 16, 8};
inline constexpr CommandField kSliceHorizontalPosition{0, 24, 8};
inline constexpr CommandField kNextSliceHorizontalPosition{1, 0, 8};
inline constexpr CommandField kNextSliceVerticalPosition{1, 8, 9};
inline constexpr CommandField kQuantizerScaleCode{1, 24, 5};
}  // namespace mfd_mpeg2_bsd_object_inline_data_description
namespace mi_math_alu_instruction {   // MI_MATH_ALU_INSTRUCTION, gen75
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kOperand2{0, 0, 10};
inline constexpr uint32_t kOperand2_Reg0 = 0u;
inline constexpr uint32_t kOperand2_Reg1 = 1u;
inline constexpr uint32_t kOperand2_Reg2 = 2u;
inline constexpr uint32_t kOperand2_Reg3 = 3u;
inline constexpr uint32_t kOperand2_Reg4 = 4u;
inline constexpr uint32_t kOperand2_Reg5 = 5u;
inline constexpr uint32_t kOperand2_Reg6 = 6u;
inline constexpr uint32_t kOperand2_Reg7 = 7u;
inline constexpr uint32_t kOperand2_Reg8 = 8u;
inline constexpr uint32_t kOperand2_Reg9 = 9u;
inline constexpr uint32_t kOperand2_Reg10 = 10u;
inline constexpr uint32_t kOperand2_Reg11 = 11u;
inline constexpr uint32_t kOperand2_Reg12 = 12u;
inline constexpr uint32_t kOperand2_Reg13 = 13u;
inline constexpr uint32_t kOperand2_Reg14 = 14u;
inline constexpr uint32_t kOperand2_Reg15 = 15u;
inline constexpr uint32_t kOperand2_Srca = 32u;
inline constexpr uint32_t kOperand2_Srcb = 33u;
inline constexpr uint32_t kOperand2_Accu = 49u;
inline constexpr uint32_t kOperand2_Zf = 50u;
inline constexpr uint32_t kOperand2_Cf = 51u;
inline constexpr CommandField kOperand1{0, 10, 10};
inline constexpr uint32_t kOperand1_Reg0 = 0u;
inline constexpr uint32_t kOperand1_Reg1 = 1u;
inline constexpr uint32_t kOperand1_Reg2 = 2u;
inline constexpr uint32_t kOperand1_Reg3 = 3u;
inline constexpr uint32_t kOperand1_Reg4 = 4u;
inline constexpr uint32_t kOperand1_Reg5 = 5u;
inline constexpr uint32_t kOperand1_Reg6 = 6u;
inline constexpr uint32_t kOperand1_Reg7 = 7u;
inline constexpr uint32_t kOperand1_Reg8 = 8u;
inline constexpr uint32_t kOperand1_Reg9 = 9u;
inline constexpr uint32_t kOperand1_Reg10 = 10u;
inline constexpr uint32_t kOperand1_Reg11 = 11u;
inline constexpr uint32_t kOperand1_Reg12 = 12u;
inline constexpr uint32_t kOperand1_Reg13 = 13u;
inline constexpr uint32_t kOperand1_Reg14 = 14u;
inline constexpr uint32_t kOperand1_Reg15 = 15u;
inline constexpr uint32_t kOperand1_Srca = 32u;
inline constexpr uint32_t kOperand1_Srcb = 33u;
inline constexpr uint32_t kOperand1_Accu = 49u;
inline constexpr uint32_t kOperand1_Zf = 50u;
inline constexpr uint32_t kOperand1_Cf = 51u;
inline constexpr CommandField kAluOpcode{0, 20, 12};
inline constexpr uint32_t kAluOpcode_Noop = 0u;
inline constexpr uint32_t kAluOpcode_Load = 128u;
inline constexpr uint32_t kAluOpcode_Loadinv = 1152u;
inline constexpr uint32_t kAluOpcode_Load0 = 129u;
inline constexpr uint32_t kAluOpcode_Load1 = 1153u;
inline constexpr uint32_t kAluOpcode_Add = 256u;
inline constexpr uint32_t kAluOpcode_Sub = 257u;
inline constexpr uint32_t kAluOpcode_And = 258u;
inline constexpr uint32_t kAluOpcode_Or = 259u;
inline constexpr uint32_t kAluOpcode_Xor = 260u;
inline constexpr uint32_t kAluOpcode_Store = 384u;
inline constexpr uint32_t kAluOpcode_Storeinv = 1408u;
}  // namespace mi_math_alu_instruction
namespace palette_entry {   // PALETTE_ENTRY, gen60
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kBlue{0, 0, 8};
inline constexpr CommandField kGreen{0, 8, 8};
inline constexpr CommandField kRed{0, 16, 8};
inline constexpr CommandField kAlpha{0, 24, 8};
}  // namespace palette_entry
namespace render_surface_state {   // RENDER_SURFACE_STATE, gen110
inline constexpr uint32_t kLength = 16;   // dwords; 0: variable
inline constexpr CommandField kCubeFaceEnablePositiveZ{0, 0, 1};
inline constexpr CommandField kCubeFaceEnableNegativeZ{0, 1, 1};
inline constexpr CommandField kCubeFaceEnablePositiveY{0, 2, 1};
inline constexpr CommandField kCubeFaceEnableNegativeY{0, 3, 1};
inline constexpr CommandField kCubeFaceEnablePositiveX{0, 4, 1};
inline constexpr CommandField kCubeFaceEnableNegativeX{0, 5, 1};
inline constexpr CommandField kMediaBoundaryPixelMode{0, 6, 2};
inline constexpr uint32_t kMediaBoundaryPixelMode_NormalMode = 0u;
inline constexpr uint32_t kMediaBoundaryPixelMode_ProgressiveFrame = 2u;
inline constexpr uint32_t kMediaBoundaryPixelMode_InterlacedFrame = 3u;
inline constexpr CommandField kRenderCacheReadWriteMode{0, 8, 1};
inline constexpr uint32_t kRenderCacheReadWriteMode_WriteOnlyCache = 0u;
inline constexpr uint32_t kRenderCacheReadWriteMode_ReadWriteCache = 1u;
inline constexpr CommandField kSamplerL2BypassModeDisable{0, 9, 1};
inline constexpr CommandField kVerticalLineStrideOffset{0, 10, 1};
inline constexpr CommandField kVerticalLineStride{0, 11, 1};
inline constexpr CommandField kTileMode{0, 12, 2};
inline constexpr uint32_t kTileMode_Linear = 0u;
inline constexpr uint32_t kTileMode_Wmajor = 1u;
inline constexpr uint32_t kTileMode_Xmajor = 2u;
inline constexpr uint32_t kTileMode_Ymajor = 3u;
inline constexpr CommandField kSurfaceHorizontalAlignment{0, 14, 2};
inline constexpr uint32_t kSurfaceHorizontalAlignment_Halign4 = 1u;
inline constexpr uint32_t kSurfaceHorizontalAlignment_Halign8 = 2u;
inline constexpr uint32_t kSurfaceHorizontalAlignment_Halign16 = 3u;
inline constexpr CommandField kSurfaceVerticalAlignment{0, 16, 2};
inline constexpr uint32_t kSurfaceVerticalAlignment_Valign4 = 1u;
inline constexpr uint32_t kSurfaceVerticalAlignment_Valign8 = 2u;
inline constexpr uint32_t kSurfaceVerticalAlignment_Valign16 = 3u;
inline constexpr CommandField kSurfaceFormat{0, 18, 10};
inline constexpr CommandField kSurfaceArray{0, 28, 1};
inline constexpr CommandField kSurfaceType{0, 29, 3};
inline constexpr uint32_t kSurfaceType_Surftype1d = 0u;
inline constexpr uint32_t kSurfaceType_Surftype2d = 1u;
inline constexpr uint32_t kSurfaceType_Surftype3d = 2u;
inline constexpr uint32_t kSurfaceType_SurftypeCube = 3u;
inline constexpr uint32_t kSurfaceType_SurftypeBuffer = 4u;
inline constexpr uint32_t kSurfaceType_SurftypeStrbuf = 5u;
inline constexpr uint32_t kSurfaceType_SurftypeNull = 7u;
inline constexpr CommandField kSurfaceQpitch{1, 0, 15};
inline constexpr CommandField kBaseMipLevel{1, 19, 5};
inline constexpr CommandField kMocs{1, 24, 7};
inline constexpr CommandField kEnableUnormPathInColorPipe{1, 31, 1};
inline constexpr CommandField kWidth{2, 0, 14};
inline constexpr CommandField kHeight{2, 16, 14};
inline constexpr CommandField kSurfacePitch{3, 0, 18};
inline constexpr CommandField kTileAddressMappingMode{3, 20, 1};
inline constexpr uint32_t kTileAddressMappingMode_Gfx9 = 0u;
inline constexpr uint32_t kTileAddressMappingMode_Gfx10 = 1u;
inline constexpr CommandField kDepth{3, 21, 11};
inline constexpr CommandField kMultisamplePositionPaletteIndex{4, 0, 3};
inline constexpr CommandField kNumberOfMultisamples{4, 3, 3};
inline constexpr uint32_t kNumberOfMultisamples_Multisamplecount1 = 0u;
inline constexpr uint32_t kNumberOfMultisamples_Multisamplecount2 = 1u;
inline constexpr uint32_t kNumberOfMultisamples_Multisamplecount4 = 2u;
inline constexpr uint32_t kNumberOfMultisamples_Multisamplecount8 = 3u;
inline constexpr uint32_t kNumberOfMultisamples_Multisamplecount16 = 4u;
inline constexpr CommandField kMultisampledSurfaceStorageFormat{4, 6, 1};
inline constexpr uint32_t kMultisampledSurfaceStorageFormat_MsfmtMss = 0u;
inline constexpr uint32_t kMultisampledSurfaceStorageFormat_MsfmtDepthStencil = 1u;
inline constexpr CommandField kRenderTargetViewExtent{4, 7, 11};
inline constexpr CommandField kMinimumArrayElement{4, 18, 11};
inline constexpr CommandField kRenderTargetAndSampleUnormRotation{4, 29, 2};
inline constexpr uint32_t kRenderTargetAndSampleUnormRotation_0deg = 0u;
inline constexpr uint32_t kRenderTargetAndSampleUnormRotation_90deg = 1u;
inline constexpr uint32_t kRenderTargetAndSampleUnormRotation_180deg = 2u;
inline constexpr uint32_t kRenderTargetAndSampleUnormRotation_270deg = 3u;
inline constexpr CommandField kMipCountLod{5, 0, 4};
inline constexpr CommandField kSurfaceMinLod{5, 4, 4};
inline constexpr CommandField kMipTailStartLod{5, 8, 4};
inline constexpr CommandField kCoherencyType{5, 14, 1};
inline constexpr uint32_t kCoherencyType_GpuCoherent = 0u;
inline constexpr uint32_t kCoherencyType_IaCoherent = 1u;
inline constexpr CommandField kTiledResourceMode{5, 18, 2};
inline constexpr uint32_t kTiledResourceMode_None = 0u;
inline constexpr uint32_t kTiledResourceMode_4kb = 1u;
inline constexpr uint32_t kTiledResourceMode_64kb = 2u;
inline constexpr uint32_t kTiledResourceMode_Tileyf = 1u;
inline constexpr uint32_t kTiledResourceMode_Tileys = 2u;
inline constexpr CommandField kEwaDisableForCube{5, 20, 1};
inline constexpr CommandField kYOffset{5, 21, 3};
inline constexpr CommandField kXOffset{5, 25, 7};
inline constexpr CommandField kAuxiliarySurfaceMode{6, 0, 3};
inline constexpr uint32_t kAuxiliarySurfaceMode_AuxNone = 0u;
inline constexpr uint32_t kAuxiliarySurfaceMode_AuxCcsD = 1u;
inline constexpr uint32_t kAuxiliarySurfaceMode_AuxAppend = 2u;
inline constexpr uint32_t kAuxiliarySurfaceMode_AuxHiz = 3u;
inline constexpr uint32_t kAuxiliarySurfaceMode_AuxCcsE = 5u;
inline constexpr CommandField kYOffsetForUOrUvPlane{6, 0, 14};
inline constexpr CommandField kAuxiliarySurfacePitch{6, 3, 9};
inline constexpr CommandField kAuxiliarySurfaceQpitch{6, 16, 15};
inline constexpr CommandField kXOffsetForUOrUvPlane{6, 16, 14};
inline constexpr CommandField kSeparateUvPlaneEnable{6, 31, 1};
inline constexpr CommandField kResourceMinLod{7, 0, 12};
inline constexpr CommandField kShaderChannelSelectAlpha{7, 16, 3};
inline constexpr CommandField kShaderChannelSelectBlue{7, 19, 3};
inline constexpr CommandField kShaderChannelSelectGreen{7, 22, 3};
inline constexpr CommandField kShaderChannelSelectRed{7, 25, 3};
inline constexpr CommandField kMemoryCompressionEnable{7, 30, 1};
inline constexpr CommandField kMemoryCompressionMode{7, 31, 1};
inline constexpr uint32_t kMemoryCompressionMode_Horizontal = 0u;
inline constexpr uint32_t kMemoryCompressionMode_Vertical = 1u;
inline constexpr CommandField kSurfaceBaseAddress{8, 0, 64};
inline constexpr CommandField kQuiltWidth{10, 0, 5};
inline constexpr CommandField kQuiltHeight{10, 5, 5};
inline constexpr CommandField kClearValueAddressEnable{10, 10, 1};
inline constexpr CommandField kAuxiliarySurfaceBaseAddress{10, 12, 52};
inline constexpr CommandField kAuxiliaryTableIndexForMediaCompressedSurface{10, 21, 11};
inline constexpr CommandField kYOffsetForVPlane{11, 0, 14};
inline constexpr CommandField kXOffsetForVPlane{11, 16, 14};
inline constexpr CommandField kRedClearColor{12, 0, 32};
inline constexpr CommandField kClearColorConversionEnable{12, 5, 1};
inline constexpr CommandField kClearValueAddress{12, 6, 42};
inline constexpr CommandField kGreenClearColor{13, 0, 32};
inline constexpr CommandField kBlueClearColor{14, 0, 32};
inline constexpr CommandField kAlphaClearColor{15, 0, 32};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace render_surface_state
namespace roundingprecisiontable_3_bits {   // ROUNDINGPRECISIONTABLE_3_BITS, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kRoundingPrecision{0, 0, 3};
inline constexpr uint32_t kRoundingPrecision_116 = 0u;
inline constexpr uint32_t kRoundingPrecision_216 = 1u;
inline constexpr uint32_t kRoundingPrecision_316 = 2u;
inline constexpr uint32_t kRoundingPrecision_416 = 3u;
inline constexpr uint32_t kRoundingPrecision_516 = 4u;
inline constexpr uint32_t kRoundingPrecision_616 = 5u;
inline constexpr uint32_t kRoundingPrecision_716 = 6u;
inline constexpr uint32_t kRoundingPrecision_816 = 7u;
}  // namespace roundingprecisiontable_3_bits
namespace sampler_border_color_state {   // SAMPLER_BORDER_COLOR_STATE, gen80
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr CommandField kBorderColorFloatRed{0, 0, 32};
inline constexpr CommandField kBorderColor32bitRed{0, 0, 32};
inline constexpr CommandField kBorderColorFloatGreen{1, 0, 32};
inline constexpr CommandField kBorderColor32bitGreen{1, 0, 32};
inline constexpr CommandField kBorderColorFloatBlue{2, 0, 32};
inline constexpr CommandField kBorderColor32bitBlue{2, 0, 32};
inline constexpr CommandField kBorderColorFloatAlpha{3, 0, 32};
inline constexpr CommandField kBorderColor32bitAlpha{3, 0, 32};
}  // namespace sampler_border_color_state
namespace sampler_indirect_state_border_color {   // SAMPLER_INDIRECT_STATE_BORDER_COLOR, gen110
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr CommandField kBorderColorRedAsS31{0, 0, 32};
inline constexpr CommandField kBorderColorRedAsU32{0, 0, 32};
inline constexpr CommandField kBorderColorRedAsFloat{0, 0, 32};
inline constexpr CommandField kBorderColorRedAsU8{0, 0, 8};
inline constexpr CommandField kBorderColorGreenAsU8{0, 8, 8};
inline constexpr CommandField kBorderColorBlueAsU8{0, 16, 8};
inline constexpr CommandField kBorderColorAlphaAsU8{0, 24, 8};
inline constexpr CommandField kBorderColorGreenAsS31{1, 0, 32};
inline constexpr CommandField kBorderColorGreenAsU32{1, 0, 32};
inline constexpr CommandField kBorderColorGreenAsFloat{1, 0, 32};
inline constexpr CommandField kBorderColorBlueAsS31{2, 0, 32};
inline constexpr CommandField kBorderColorBlueAsU32{2, 0, 32};
inline constexpr CommandField kBorderColorBlueAsFloat{2, 0, 32};
inline constexpr CommandField kBorderColorAlphaAsS31{3, 0, 32};
inline constexpr CommandField kBorderColorAlphaAsU32{3, 0, 32};
inline constexpr CommandField kBorderColorAlphaAsFloat{3, 0, 32};
}  // namespace sampler_indirect_state_border_color
namespace sampler_state {   // SAMPLER_STATE, gen110
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr CommandField kAnisotropicAlgorithm{0, 0, 1};
inline constexpr uint32_t kAnisotropicAlgorithm_Legacy = 0u;
inline constexpr uint32_t kAnisotropicAlgorithm_EwaApproximation = 1u;
inline constexpr CommandField kTextureLodBias{0, 1, 13};
inline constexpr CommandField kMinModeFilter{0, 14, 3};
inline constexpr uint32_t kMinModeFilter_Nearest = 0u;
inline constexpr uint32_t kMinModeFilter_Linear = 1u;
inline constexpr uint32_t kMinModeFilter_Anisotropic = 2u;
inline constexpr uint32_t kMinModeFilter_Mono = 6u;
inline constexpr CommandField kMagModeFilter{0, 17, 3};
inline constexpr uint32_t kMagModeFilter_Nearest = 0u;
inline constexpr uint32_t kMagModeFilter_Linear = 1u;
inline constexpr uint32_t kMagModeFilter_Anisotropic = 2u;
inline constexpr uint32_t kMagModeFilter_Mono = 6u;
inline constexpr CommandField kMipModeFilter{0, 20, 2};
inline constexpr uint32_t kMipModeFilter_None = 0u;
inline constexpr uint32_t kMipModeFilter_Nearest = 1u;
inline constexpr uint32_t kMipModeFilter_Linear = 3u;
inline constexpr CommandField kCoarseLodQualityMode{0, 22, 5};
inline constexpr CommandField kLodPreclampMode{0, 27, 2};
inline constexpr uint32_t kLodPreclampMode_None = 0u;
inline constexpr uint32_t kLodPreclampMode_Ogl = 2u;
inline constexpr CommandField kTextureBorderColorMode{0, 29, 1};
inline constexpr uint32_t kTextureBorderColorMode_Dx10Ogl = 0u;
inline constexpr uint32_t kTextureBorderColorMode_Dx9 = 1u;
inline constexpr CommandField kCpsLodCompensationEnable{0, 30, 1};
inline constexpr CommandField kSamplerDisable{0, 31, 1};
inline constexpr CommandField kCubeSurfaceControlMode{1, 0, 1};
inline constexpr uint32_t kCubeSurfaceControlMode_Programmed = 0u;
inline constexpr uint32_t kCubeSurfaceControlMode_Override = 1u;
inline constexpr CommandField kShadowFunction{1, 1, 3};
inline constexpr uint32_t kShadowFunction_Always = 0u;
inline constexpr uint32_t kShadowFunction_Never = 1u;
inline constexpr uint32_t kShadowFunction_Less = 2u;
inline constexpr uint32_t kShadowFunction_Equal = 3u;
inline constexpr uint32_t kShadowFunction_Lequal = 4u;
inline constexpr uint32_t kShadowFunction_Greater = 5u;
inline constexpr uint32_t kShadowFunction_Notequal = 6u;
inline constexpr uint32_t kShadowFunction_Gequal = 7u;
inline constexpr CommandField kChromakeyMode{1, 4, 1};
inline constexpr uint32_t kChromakeyMode_KeyfilterKillOnAnyMatch = 0u;
inline constexpr uint32_t kChromakeyMode_KeyfilterReplaceBlack = 1u;
inline constexpr CommandField kChromakeyIndex{1, 5, 2};
inline constexpr CommandField kChromakeyEnable{1, 7, 1};
inline constexpr CommandField kMaxLod{1, 8, 12};
inline constexpr CommandField kMinLod{1, 20, 12};
inline constexpr CommandField kLodClampMagnificationMode{2, 0, 1};
inline constexpr uint32_t kLodClampMagnificationMode_Mipnone = 0u;
inline constexpr uint32_t kLodClampMagnificationMode_Mipfilter = 1u;
inline constexpr CommandField kSrgbDecode{2, 1, 1};
inline constexpr uint32_t kSrgbDecode_DecodeExt = 0u;
inline constexpr uint32_t kSrgbDecode_SkipDecodeExt = 1u;
inline constexpr CommandField kReturnFilterWeightForNullTexels{2, 2, 1};
inline constexpr CommandField kReturnFilterWeightForBorderTexels{2, 3, 1};
inline constexpr CommandField kForceGather4Behavior{2, 5, 1};
inline constexpr CommandField kBorderColorPointer{2, 6, 18};
inline constexpr CommandField kTczAddressControlMode{3, 0, 3};
inline constexpr CommandField kTcyAddressControlMode{3, 3, 3};
inline constexpr CommandField kTcxAddressControlMode{3, 6, 3};
inline constexpr CommandField kReductionTypeEnable{3, 9, 1};
inline constexpr CommandField kNonNormalizedCoordinateEnable{3, 10, 1};
inline constexpr CommandField kTrilinearFilterQuality{3, 11, 2};
inline constexpr uint32_t kTrilinearFilterQuality_Full = 0u;
inline constexpr uint32_t kTrilinearFilterQuality_High = 1u;
inline constexpr uint32_t kTrilinearFilterQuality_Med = 2u;
inline constexpr uint32_t kTrilinearFilterQuality_Low = 3u;
inline constexpr CommandField kRAddressMinFilterRoundingEnable{3, 13, 1};
inline constexpr CommandField kRAddressMagFilterRoundingEnable{3, 14, 1};
inline constexpr CommandField kVAddressMinFilterRoundingEnable{3, 15, 1};
inline constexpr CommandField kVAddressMagFilterRoundingEnable{3, 16, 1};
inline constexpr CommandField kUAddressMinFilterRoundingEnable{3, 17, 1};
inline constexpr CommandField kUAddressMagFilterRoundingEnable{3, 18, 1};
inline constexpr CommandField kMaximumAnisotropy{3, 19, 3};
inline constexpr uint32_t kMaximumAnisotropy_Ratio21 = 0u;
inline constexpr uint32_t kMaximumAnisotropy_Ratio41 = 1u;
inline constexpr uint32_t kMaximumAnisotropy_Ratio61 = 2u;
inline constexpr uint32_t kMaximumAnisotropy_Ratio81 = 3u;
inline constexpr uint32_t kMaximumAnisotropy_Ratio101 = 4u;
inline constexpr uint32_t kMaximumAnisotropy_Ratio121 = 5u;
inline constexpr uint32_t kMaximumAnisotropy_Ratio141 = 6u;
inline constexpr uint32_t kMaximumAnisotropy_Ratio161 = 7u;
inline constexpr CommandField kReductionType{3, 22, 2};
inline constexpr uint32_t kReductionType_StdFilter = 0u;
inline constexpr uint32_t kReductionType_Comparison = 1u;
inline constexpr uint32_t kReductionType_Minimum = 2u;
inline constexpr uint32_t kReductionType_Maximum = 3u;
inline constexpr CommandField kAllowLowQualityLodCalculation{3, 24, 1};
}  // namespace sampler_state
namespace sampler_state_8x8_avs_coefficients {   // SAMPLER_STATE_8X8_AVS_COEFFICIENTS, gen90
inline constexpr uint32_t kLength = 8;   // dwords; 0: variable
inline constexpr CommandGroup kGroup0{0, 0, 8, 4};
inline constexpr CommandField kGroup0Table0FilterCoefficient{0, 0, 8};
inline constexpr CommandGroup kGroup1{0, 0, 32, 4};
inline constexpr CommandField kGroup1Table1FilterCoefficient0{0, 0, 8};
inline constexpr CommandField kGroup1Table1FilterCoefficient1{0, 8, 8};
}  // namespace sampler_state_8x8_avs_coefficients
namespace scissor_rect {   // SCISSOR_RECT, gen40
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kScissorRectangleXMin{0, 0, 16};
inline constexpr CommandField kScissorRectangleYMin{0, 16, 16};
inline constexpr CommandField kScissorRectangleXMax{1, 0, 16};
inline constexpr CommandField kScissorRectangleYMax{1, 16, 16};
}  // namespace scissor_rect
namespace sfc_avs_chroma_coeff_table_body {   // SFC_AVS_CHROMA_COEFF_TABLE_BODY, gen110
inline constexpr uint32_t kLength = 64;   // dwords; 0: variable
inline constexpr CommandField kTable1xFilterCoefficientN2{0, 0, 8};
inline constexpr CommandField kTable1yFilterCoefficientN2{0, 8, 8};
inline constexpr CommandField kTable1xFilterCoefficientN3{0, 16, 8};
inline constexpr CommandField kTable1yFilterCoefficientN3{0, 24, 8};
inline constexpr CommandField kTable1xFilterCoefficientN4{1, 0, 8};
inline constexpr CommandField kTable1yFilterCoefficientN4{1, 8, 8};
inline constexpr CommandField kTable1xFilterCoefficientN5{1, 16, 8};
inline constexpr CommandField kTable1yFilterCoefficientN5{1, 24, 8};
inline constexpr CommandGroup kGroup0{2, 0, 64, 31};
inline constexpr CommandField kGroup0FilterCoefficients{0, 0, 64};
}  // namespace sfc_avs_chroma_coeff_table_body
namespace sfc_avs_luma_coeff_table_body {   // SFC_AVS_LUMA_COEFF_TABLE_BODY, gen110
inline constexpr uint32_t kLength = 128;   // dwords; 0: variable
inline constexpr CommandField kTable0xFilterCoefficientN0{0, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN0{0, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN1{0, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN1{0, 24, 8};
inline constexpr CommandField kTable0xFilterCoefficientN2{1, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN2{1, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN3{1, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN3{1, 24, 8};
inline constexpr CommandField kTable0xFilterCoefficientN4{2, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN4{2, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN5{2, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN5{2, 24, 8};
inline constexpr CommandField kTable0xFilterCoefficientN6{3, 0, 8};
inline constexpr CommandField kTable0yFilterCoefficientN6{3, 8, 8};
inline constexpr CommandField kTable0xFilterCoefficientN7{3, 16, 8};
inline constexpr CommandField kTable0yFilterCoefficientN7{3, 24, 8};
inline constexpr CommandGroup kGroup0{4, 0, 128, 31};
inline constexpr CommandField kGroup0FilterCoefficients{0, 0, 128};
}  // namespace sfc_avs_luma_coeff_table_body
namespace sfc_avs_state_body {   // SFC_AVS_STATE_BODY, gen110
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr CommandField kTransitionAreaWith8Pixels{0, 0, 3};
inline constexpr CommandField kTransitionAreaWith4Pixels{0, 4, 3};
inline constexpr CommandField kSharpnessLevel{0, 24, 8};
inline constexpr CommandField kMaxDerivative8Pixels{1, 0, 8};
inline constexpr CommandField kMaxDerivative4Pixels{1, 16, 8};
inline constexpr CommandField kInputVerticalSiting{2, 0, 4};
inline constexpr uint32_t kInputVerticalSiting_18 = 1u;
inline constexpr uint32_t kInputVerticalSiting_28 = 2u;
inline constexpr uint32_t kInputVerticalSiting_38 = 3u;
inline constexpr uint32_t kInputVerticalSiting_48 = 4u;
inline constexpr uint32_t kInputVerticalSiting_58 = 5u;
inline constexpr uint32_t kInputVerticalSiting_68 = 6u;
inline constexpr uint32_t kInputVerticalSiting_78 = 7u;
inline constexpr uint32_t kInputVerticalSiting_88 = 8u;
}  // namespace sfc_avs_state_body
namespace sfc_ief_state_body {   // SFC_IEF_STATE_BODY, gen90
inline constexpr uint32_t kLength = 23;   // dwords; 0: variable
inline constexpr CommandField kGainFactor{0, 0, 6};
inline constexpr CommandField kWeakEdgeThreshold{0, 6, 6};
inline constexpr CommandField kStrongEdgeThreshold{0, 12, 6};
inline constexpr CommandField kR3xCoefficient{0, 18, 5};
inline constexpr CommandField kR3cCoefficient{0, 23, 5};
inline constexpr CommandField kGlobalNoiseEstimation{1, 0, 8};
inline constexpr CommandField kNonEdgeWeight{1, 8, 3};
inline constexpr CommandField kRegularWeight{1, 11, 3};
inline constexpr CommandField kStrongEdgeWeight{1, 14, 3};
inline constexpr CommandField kR5xCoefficient{1, 17, 5};
inline constexpr CommandField kR5cxCoefficient{1, 22, 5};
inline constexpr CommandField kR5cCoefficient{1, 27, 5};
inline constexpr CommandField kStdSinAlpha{2, 0, 8};
inline constexpr CommandField kStdCosAlpha{2, 8, 8};
inline constexpr CommandField kSatMax{2, 16, 6};
inline constexpr CommandField kHueMax{2, 22, 6};
inline constexpr CommandField kS3u{3, 0, 11};
inline constexpr CommandField kDiamondMargin{3, 12, 3};
inline constexpr CommandField kVyStdEnable{3, 15, 1};
inline constexpr CommandField kUMid{3, 16, 8};
inline constexpr CommandField kVMid{3, 24, 8};
inline constexpr CommandField kDiamondDv{4, 0, 7};
inline constexpr CommandField kDiamondTh{4, 7, 6};
inline constexpr CommandField kDiamondAlpha{4, 13, 8};
inline constexpr CommandField kHsMargin{4, 21, 3};
inline constexpr CommandField kDiamondDu{4, 24, 7};
inline constexpr CommandField kSkinDetailFactor{4, 31, 1};
inline constexpr uint32_t kSkinDetailFactor_DetailRevealed = 0u;
inline constexpr uint32_t kSkinDetailFactor_NotDetailRevealed = 1u;
inline constexpr CommandField kYPoint1{5, 0, 8};
inline constexpr CommandField kYPoint2{5, 8, 8};
inline constexpr CommandField kYPoint3{5, 16, 8};
inline constexpr CommandField kYPoint4{5, 24, 8};
inline constexpr CommandField kInvMarginVyl{6, 0, 16};
inline constexpr CommandField kInvMarginVyu{7, 0, 16};
inline constexpr CommandField kP0l{7, 16, 8};
inline constexpr CommandField kP1l{7, 24, 8};
inline constexpr CommandField kP2l{8, 0, 8};
inline constexpr CommandField kP3l{8, 8, 8};
inline constexpr CommandField kB0l{8, 16, 8};
inline constexpr CommandField kB1l{8, 24, 8};
inline constexpr CommandField kB2l{9, 0, 8};
inline constexpr CommandField kB3l{9, 8, 8};
inline constexpr CommandField kS0l{9, 16, 11};
inline constexpr CommandField kYSlope2{9, 27, 5};
inline constexpr CommandField kS1l{10, 0, 11};
inline constexpr CommandField kS2l{10, 11, 11};
inline constexpr CommandField kS3l{11, 0, 11};
inline constexpr CommandField kP0u{11, 11, 8};
inline constexpr CommandField kP1u{11, 19, 8};
inline constexpr CommandField kYSlope1{11, 27, 5};
inline constexpr CommandField kP2u{12, 0, 8};
inline constexpr CommandField kP3u{12, 8, 8};
inline constexpr CommandField kB0u{12, 16, 8};
inline constexpr CommandField kB1u{12, 24, 8};
inline constexpr CommandField kB2u{13, 0, 8};
inline constexpr CommandField kB3u{13, 8, 8};
inline constexpr CommandField kS0u{13, 16, 11};
inline constexpr CommandField kS1u{14, 0, 11};
inline constexpr CommandField kS2u{14, 11, 11};
inline constexpr CommandField kTransformEnable{15, 0, 1};
inline constexpr CommandField kYuvChannelSwap{15, 1, 1};
inline constexpr CommandField kC0{15, 3, 13};
inline constexpr CommandField kC1{15, 16, 13};
inline constexpr CommandField kC2{16, 0, 13};
inline constexpr CommandField kC3{16, 13, 13};
inline constexpr CommandField kC4{17, 0, 13};
inline constexpr CommandField kC5{17, 13, 13};
inline constexpr CommandField kC6{18, 0, 13};
inline constexpr CommandField kC7{18, 13, 13};
inline constexpr CommandField kC8{19, 0, 13};
inline constexpr CommandField kOffsetIn1{20, 0, 11};
inline constexpr CommandField kOffsetOut1{20, 11, 11};
inline constexpr CommandField kOffsetIn2{21, 0, 11};
inline constexpr CommandField kOffsetOut2{21, 11, 11};
inline constexpr CommandField kOffsetIn3{22, 0, 11};
inline constexpr CommandField kOffsetOut3{22, 11, 11};
}  // namespace sfc_ief_state_body
namespace sfc_lock_body {   // SFC_LOCK_BODY, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kVeSfcPipeSelect{0, 0, 1};
inline constexpr CommandField kPreScaledOutputSurfaceOutputEnable{0, 1, 1};
}  // namespace sfc_lock_body
namespace sf_clip_viewport {   // SF_CLIP_VIEWPORT, gen80
inline constexpr uint32_t kLength = 16;   // dwords; 0: variable
inline constexpr CommandField kViewportMatrixElementM00{0, 0, 32};
inline constexpr CommandField kViewportMatrixElementM11{1, 0, 32};
inline constexpr CommandField kViewportMatrixElementM22{2, 0, 32};
inline constexpr CommandField kViewportMatrixElementM30{3, 0, 32};
inline constexpr CommandField kViewportMatrixElementM31{4, 0, 32};
inline constexpr CommandField kViewportMatrixElementM32{5, 0, 32};
inline constexpr CommandField kXMinClipGuardband{8, 0, 32};
inline constexpr CommandField kXMaxClipGuardband{9, 0, 32};
inline constexpr CommandField kYMinClipGuardband{10, 0, 32};
inline constexpr CommandField kYMaxClipGuardband{11, 0, 32};
inline constexpr CommandField kXMinViewport{12, 0, 32};
inline constexpr CommandField kXMaxViewport{13, 0, 32};
inline constexpr CommandField kYMinViewport{14, 0, 32};
inline constexpr CommandField kYMaxViewport{15, 0, 32};
}  // namespace sf_clip_viewport
namespace sf_output_attribute_detail {   // SF_OUTPUT_ATTRIBUTE_DETAIL, gen60
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kSourceAttribute{0, 0, 5};
inline constexpr CommandField kSwizzleSelect{0, 6, 2};
inline constexpr uint32_t kSwizzleSelect_Inputattr = 0u;
inline constexpr uint32_t kSwizzleSelect_InputattrFacing = 1u;
inline constexpr uint32_t kSwizzleSelect_InputattrW = 2u;
inline constexpr uint32_t kSwizzleSelect_InputattrFacingW = 3u;
inline constexpr CommandField kConstantSource{0, 9, 2};
inline constexpr uint32_t kConstantSource_Const0000 = 0u;
inline constexpr uint32_t kConstantSource_Const0001Float = 1u;
inline constexpr uint32_t kConstantSource_Const1111Float = 2u;
inline constexpr uint32_t kConstantSource_PrimId = 3u;
inline constexpr CommandField kSwizzleControlMode{0, 11, 1};
inline constexpr CommandField kComponentOverrideX{0, 12, 1};
inline constexpr CommandField kComponentOverrideY{0, 13, 1};
inline constexpr CommandField kComponentOverrideZ{0, 14, 1};
inline constexpr CommandField kComponentOverrideW{0, 15, 1};
}  // namespace sf_output_attribute_detail
namespace slice_hash_table {   // SLICE_HASH_TABLE, gen110
inline constexpr uint32_t kLength = 32;   // dwords; 0: variable
inline constexpr CommandGroup kGroup0{0, 0, 64, 16};
}  // namespace slice_hash_table
namespace so_decl {   // SO_DECL, gen70
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kComponentMask{0, 0, 4};
inline constexpr CommandField kRegisterIndex{0, 4, 6};
inline constexpr CommandField kHoleFlag{0, 11, 1};
inline constexpr CommandField kOutputBufferSlot{0, 12, 2};
}  // namespace so_decl
namespace so_decl_entry {   // SO_DECL_ENTRY, gen70
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kStream0Decl{0, 0, 16};
inline constexpr CommandField kStream1Decl{0, 16, 16};
inline constexpr CommandField kStream2Decl{1, 0, 16};
inline constexpr CommandField kStream3Decl{1, 16, 16};
}  // namespace so_decl_entry
namespace vdenc_picture {   // VDENC_PICTURE, gen90
inline constexpr uint32_t kLength = 3;   // dwords; 0: variable
inline constexpr CommandField kAddress{0, 0, 64};
inline constexpr CommandField kPictureFields{2, 0, 32};
}  // namespace vdenc_picture
namespace vdenc_surface_control_bits {   // VDENC_SURFACE_CONTROL_BITS, gen90
inline constexpr uint32_t kLength = 1;   // dwords; 0: variable
inline constexpr CommandField kMocs{0, 0, 7};
inline constexpr CommandField kArbitrationPriorityControl{0, 7, 2};
inline constexpr uint32_t kArbitrationPriorityControl_HighestPriority = 0u;
inline constexpr uint32_t kArbitrationPriorityControl_SecondHighestPriority = 1u;
inline constexpr uint32_t kArbitrationPriorityControl_ThirdHighestPriority = 2u;
inline constexpr uint32_t kArbitrationPriorityControl_LowestPriority = 3u;
inline constexpr CommandField kMemoryCompressionEnable{0, 9, 1};
inline constexpr CommandField kMemoryCompressionMode{0, 10, 1};
inline constexpr CommandField kCacheSelect{0, 12, 1};
inline constexpr CommandField kTiledResourceMode{0, 13, 2};
inline constexpr uint32_t kTiledResourceMode_TrmodeNone = 0u;
inline constexpr uint32_t kTiledResourceMode_TrmodeTileyf = 1u;
inline constexpr uint32_t kTiledResourceMode_TrmodeTileys = 2u;
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace vdenc_surface_control_bits
namespace vdenc_surface_state_fields {   // VDENC_SURFACE_STATE_FIELDS, gen110
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr CommandField kCrVCbUPixelOffsetVDirection{0, 0, 2};
inline constexpr CommandField kSurfaceFormatByteSwizzle{0, 2, 1};
inline constexpr CommandField kColorSpaceSelection{0, 3, 1};
inline constexpr CommandField kWidth{0, 4, 14};
inline constexpr CommandField kHeight{0, 18, 14};
inline constexpr CommandField kTileWalk{1, 0, 1};
inline constexpr uint32_t kTileWalk_Xmajor = 0u;
inline constexpr uint32_t kTileWalk_Ymajor = 1u;
inline constexpr CommandField kTiledSurface{1, 1, 1};
inline constexpr CommandField kHalfPitchForChroma{1, 2, 1};
inline constexpr CommandField kSurfacePitch{1, 3, 17};
inline constexpr CommandField kChromaDownsampleFilterControl{1, 20, 3};
inline constexpr CommandField kSurfaceFormat{1, 27, 5};
inline constexpr uint32_t kSurfaceFormat_Yuv422 = 0u;
inline constexpr uint32_t kSurfaceFormat_Rgba4444 = 1u;
inline constexpr uint32_t kSurfaceFormat_Yuv444 = 2u;
inline constexpr uint32_t kSurfaceFormat_P010Variant = 3u;
inline constexpr uint32_t kSurfaceFormat_Planar4208 = 4u;
inline constexpr uint32_t kSurfaceFormat_P010 = 13u;
inline constexpr uint32_t kSurfaceFormat_Y8Unorm = 15u;
inline constexpr CommandField kYOffsetForUCb{2, 0, 15};
inline constexpr CommandField kXOffsetForUCb{2, 16, 15};
inline constexpr CommandField kYOffsetForVCr{3, 0, 16};
inline constexpr CommandField kXOffsetForVCr{3, 16, 13};
}  // namespace vdenc_surface_state_fields
namespace vertex_buffer_state {   // VERTEX_BUFFER_STATE, gen80
inline constexpr uint32_t kLength = 4;   // dwords; 0: variable
inline constexpr CommandField kBufferPitch{0, 0, 12};
inline constexpr CommandField kNullVertexBuffer{0, 13, 1};
inline constexpr CommandField kAddressModifyEnable{0, 14, 1};
inline constexpr CommandField kMocs{0, 16, 7};
inline constexpr CommandField kVertexBufferIndex{0, 26, 6};
inline constexpr CommandField kBufferStartingAddress{1, 0, 64};
inline constexpr CommandField kBufferSize{3, 0, 32};
inline constexpr CommandField kNonzero[] = {kMocs};
}  // namespace vertex_buffer_state
namespace vertex_element_state {   // VERTEX_ELEMENT_STATE, gen60
inline constexpr uint32_t kLength = 2;   // dwords; 0: variable
inline constexpr CommandField kSourceElementOffset{0, 0, 12};
inline constexpr CommandField kEdgeFlagEnable{0, 15, 1};
inline constexpr CommandField kSourceElementFormat{0, 16, 9};
inline constexpr CommandField kValid{0, 25, 1};
inline constexpr CommandField kVertexBufferIndex{0, 26, 6};
inline constexpr CommandField kComponent3Control{1, 16, 3};
inline constexpr CommandField kComponent2Control{1, 20, 3};
inline constexpr CommandField kComponent1Control{1, 24, 3};
inline constexpr CommandField kComponent0Control{1, 28, 3};
}  // namespace vertex_element_state
}  // namespace structure

namespace enums {
namespace gfx3d_color_buffer_blend_factor {   // 3D_Color_Buffer_Blend_Factor, prefix BLENDFACTOR, gen40
inline constexpr uint32_t kOne = 1u;
inline constexpr uint32_t kSrcColor = 2u;
inline constexpr uint32_t kSrcAlpha = 3u;
inline constexpr uint32_t kDstAlpha = 4u;
inline constexpr uint32_t kDstColor = 5u;
inline constexpr uint32_t kSrcAlphaSaturate = 6u;
inline constexpr uint32_t kConstColor = 7u;
inline constexpr uint32_t kConstAlpha = 8u;
inline constexpr uint32_t kSrc1Color = 9u;
inline constexpr uint32_t kSrc1Alpha = 10u;
inline constexpr uint32_t kZero = 17u;
inline constexpr uint32_t kInvSrcColor = 18u;
inline constexpr uint32_t kInvSrcAlpha = 19u;
inline constexpr uint32_t kInvDstAlpha = 20u;
inline constexpr uint32_t kInvDstColor = 21u;
inline constexpr uint32_t kInvConstColor = 23u;
inline constexpr uint32_t kInvConstAlpha = 24u;
inline constexpr uint32_t kInvSrc1Color = 25u;
inline constexpr uint32_t kInvSrc1Alpha = 26u;
}  // namespace gfx3d_color_buffer_blend_factor
namespace gfx3d_color_buffer_blend_function {   // 3D_Color_Buffer_Blend_Function, prefix BLENDFUNCTION, gen40
inline constexpr uint32_t kAdd = 0u;
inline constexpr uint32_t kSubtract = 1u;
inline constexpr uint32_t kReverseSubtract = 2u;
inline constexpr uint32_t kMin = 3u;
inline constexpr uint32_t kMax = 4u;
}  // namespace gfx3d_color_buffer_blend_function
namespace gfx3d_compare_function {   // 3D_Compare_Function, prefix COMPAREFUNCTION, gen40
inline constexpr uint32_t kAlways = 0u;
inline constexpr uint32_t kNever = 1u;
inline constexpr uint32_t kLess = 2u;
inline constexpr uint32_t kEqual = 3u;
inline constexpr uint32_t kLequal = 4u;
inline constexpr uint32_t kGreater = 5u;
inline constexpr uint32_t kNotequal = 6u;
inline constexpr uint32_t kGequal = 7u;
}  // namespace gfx3d_compare_function
namespace gfx3d_logic_op_function {   // 3D_Logic_Op_Function, prefix LOGICOP, gen40
inline constexpr uint32_t kClear = 0u;
inline constexpr uint32_t kNor = 1u;
inline constexpr uint32_t kAndInverted = 2u;
inline constexpr uint32_t kCopyInverted = 3u;
inline constexpr uint32_t kAndReverse = 4u;
inline constexpr uint32_t kInvert = 5u;
inline constexpr uint32_t kXor = 6u;
inline constexpr uint32_t kNand = 7u;
inline constexpr uint32_t kAnd = 8u;
inline constexpr uint32_t kEquiv = 9u;
inline constexpr uint32_t kNoop = 10u;
inline constexpr uint32_t kOrInverted = 11u;
inline constexpr uint32_t kCopy = 12u;
inline constexpr uint32_t kOrReverse = 13u;
inline constexpr uint32_t kOr = 14u;
inline constexpr uint32_t kSet = 15u;
}  // namespace gfx3d_logic_op_function
namespace gfx3d_prim_topo_type {   // 3D_Prim_Topo_Type, prefix 3DPRIM, gen70
inline constexpr uint32_t kPointlist = 1u;
inline constexpr uint32_t kLinelist = 2u;
inline constexpr uint32_t kLinestrip = 3u;
inline constexpr uint32_t kTrilist = 4u;
inline constexpr uint32_t kTristrip = 5u;
inline constexpr uint32_t kTrifan = 6u;
inline constexpr uint32_t kQuadlist = 7u;
inline constexpr uint32_t kQuadstrip = 8u;
inline constexpr uint32_t kLinelistAdj = 9u;
inline constexpr uint32_t kLinestripAdj = 10u;
inline constexpr uint32_t kTrilistAdj = 11u;
inline constexpr uint32_t kTristripAdj = 12u;
inline constexpr uint32_t kTristripReverse = 13u;
inline constexpr uint32_t kPolygon = 14u;
inline constexpr uint32_t kRectlist = 15u;
inline constexpr uint32_t kLineloop = 16u;
inline constexpr uint32_t kPointlistBf = 17u;
inline constexpr uint32_t kLinestripCont = 18u;
inline constexpr uint32_t kLinestripBf = 19u;
inline constexpr uint32_t kLinestripContBf = 20u;
inline constexpr uint32_t kTrifanNostipple = 22u;
inline constexpr uint32_t kPatchlist1 = 32u;
inline constexpr uint32_t kPatchlist2 = 33u;
inline constexpr uint32_t kPatchlist3 = 34u;
inline constexpr uint32_t kPatchlist4 = 35u;
inline constexpr uint32_t kPatchlist5 = 36u;
inline constexpr uint32_t kPatchlist6 = 37u;
inline constexpr uint32_t kPatchlist7 = 38u;
inline constexpr uint32_t kPatchlist8 = 39u;
inline constexpr uint32_t kPatchlist9 = 40u;
inline constexpr uint32_t kPatchlist10 = 41u;
inline constexpr uint32_t kPatchlist11 = 42u;
inline constexpr uint32_t kPatchlist12 = 43u;
inline constexpr uint32_t kPatchlist13 = 44u;
inline constexpr uint32_t kPatchlist14 = 45u;
inline constexpr uint32_t kPatchlist15 = 46u;
inline constexpr uint32_t kPatchlist16 = 47u;
inline constexpr uint32_t kPatchlist17 = 48u;
inline constexpr uint32_t kPatchlist18 = 49u;
inline constexpr uint32_t kPatchlist19 = 50u;
inline constexpr uint32_t kPatchlist20 = 51u;
inline constexpr uint32_t kPatchlist21 = 52u;
inline constexpr uint32_t kPatchlist22 = 53u;
inline constexpr uint32_t kPatchlist23 = 54u;
inline constexpr uint32_t kPatchlist24 = 55u;
inline constexpr uint32_t kPatchlist25 = 56u;
inline constexpr uint32_t kPatchlist26 = 57u;
inline constexpr uint32_t kPatchlist27 = 58u;
inline constexpr uint32_t kPatchlist28 = 59u;
inline constexpr uint32_t kPatchlist29 = 60u;
inline constexpr uint32_t kPatchlist30 = 61u;
inline constexpr uint32_t kPatchlist31 = 62u;
inline constexpr uint32_t kPatchlist32 = 63u;
}  // namespace gfx3d_prim_topo_type
namespace gfx3d_stencil_operation {   // 3D_Stencil_Operation, prefix STENCILOP, gen40
inline constexpr uint32_t kKeep = 0u;
inline constexpr uint32_t kZero = 1u;
inline constexpr uint32_t kReplace = 2u;
inline constexpr uint32_t kIncrsat = 3u;
inline constexpr uint32_t kDecrsat = 4u;
inline constexpr uint32_t kIncr = 5u;
inline constexpr uint32_t kDecr = 6u;
inline constexpr uint32_t kInvert = 7u;
}  // namespace gfx3d_stencil_operation
namespace gfx3d_vertex_component_control {   // 3D_Vertex_Component_Control, prefix VFCOMP, gen80
inline constexpr uint32_t kNostore = 0u;
inline constexpr uint32_t kStoreSrc = 1u;
inline constexpr uint32_t kStore0 = 2u;
inline constexpr uint32_t kStore1Fp = 3u;
inline constexpr uint32_t kStore1Int = 4u;
inline constexpr uint32_t kStorePid = 7u;
}  // namespace gfx3d_vertex_component_control
namespace atomic_opcode {   // Atomic_OPCODE, prefix MI_ATOMIC_OP, gen90
inline constexpr uint32_t kAnd = 1u;
inline constexpr uint32_t kOr = 2u;
inline constexpr uint32_t kXor = 3u;
inline constexpr uint32_t kMove = 4u;
inline constexpr uint32_t kInc = 5u;
inline constexpr uint32_t kDec = 6u;
inline constexpr uint32_t kAdd = 7u;
inline constexpr uint32_t kSub = 8u;
inline constexpr uint32_t kRsub = 9u;
inline constexpr uint32_t kImax = 10u;
inline constexpr uint32_t kImin = 11u;
inline constexpr uint32_t kUmax = 12u;
inline constexpr uint32_t kUmin = 13u;
inline constexpr uint32_t kCmpWr = 14u;
inline constexpr uint32_t kPredec = 15u;
inline constexpr uint32_t kAnd8b = 33u;
inline constexpr uint32_t kOr8b = 34u;
inline constexpr uint32_t kXor8b = 35u;
inline constexpr uint32_t kMove8b = 36u;
inline constexpr uint32_t kInc8b = 37u;
inline constexpr uint32_t kDec8b = 38u;
inline constexpr uint32_t kAdd8b = 39u;
inline constexpr uint32_t kSub8b = 40u;
inline constexpr uint32_t kRsub8b = 41u;
inline constexpr uint32_t kImax8b = 42u;
inline constexpr uint32_t kImin8b = 43u;
inline constexpr uint32_t kUmax8b = 44u;
inline constexpr uint32_t kUmin8b = 45u;
inline constexpr uint32_t kCmpWr8b = 46u;
inline constexpr uint32_t kPredec8b = 47u;
inline constexpr uint32_t kCmpWr16b = 78u;
}  // namespace atomic_opcode
namespace attribute_component_format {   // Attribute_Component_Format, prefix ACF, gen90
inline constexpr uint32_t kDisabled = 0u;
inline constexpr uint32_t kXy = 1u;
inline constexpr uint32_t kXyz = 2u;
inline constexpr uint32_t kXyzw = 3u;
}  // namespace attribute_component_format
namespace shader_channel_select {   // Shader Channel Select, prefix SCS, gen75
inline constexpr uint32_t kZero = 0u;
inline constexpr uint32_t kOne = 1u;
inline constexpr uint32_t kRed = 4u;
inline constexpr uint32_t kGreen = 5u;
inline constexpr uint32_t kBlue = 6u;
inline constexpr uint32_t kAlpha = 7u;
}  // namespace shader_channel_select
namespace texture_coordinate_mode {   // Texture Coordinate Mode, prefix TCM, gen110
inline constexpr uint32_t kWrap = 0u;
inline constexpr uint32_t kMirror = 1u;
inline constexpr uint32_t kClamp = 2u;
inline constexpr uint32_t kCube = 3u;
inline constexpr uint32_t kClampBorder = 4u;
inline constexpr uint32_t kMirrorOnce = 5u;
inline constexpr uint32_t kHalfBorder = 6u;
inline constexpr uint32_t kMirror101 = 7u;
}  // namespace texture_coordinate_mode
namespace wrap_shortest_enable {   // WRAP_SHORTEST_ENABLE, prefix WSE, gen80
inline constexpr uint32_t kX = 1u;
inline constexpr uint32_t kY = 2u;
inline constexpr uint32_t kXy = 3u;
inline constexpr uint32_t kZ = 4u;
inline constexpr uint32_t kXz = 5u;
inline constexpr uint32_t kYz = 6u;
inline constexpr uint32_t kXyz = 7u;
inline constexpr uint32_t kW = 8u;
inline constexpr uint32_t kXw = 9u;
inline constexpr uint32_t kYw = 10u;
inline constexpr uint32_t kXyw = 11u;
inline constexpr uint32_t kZw = 12u;
inline constexpr uint32_t kXzw = 13u;
inline constexpr uint32_t kYzw = 14u;
inline constexpr uint32_t kXyzw = 15u;
}  // namespace wrap_shortest_enable
}  // namespace enums

namespace blt {
inline constexpr uint32_t kClient = 2;   // bits 31:29, the 2D client
inline constexpr CommandField kOpcodeField{0, 22, 7};
inline constexpr CommandField kDwordLength{0, 0, 8};
namespace xy_setup_blt {
inline constexpr uint32_t kOpcode = 0x01;
inline constexpr uint32_t kHeader = 0x40400000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = false;
}  // namespace xy_setup_blt
namespace xy_setup_clip_blt {
inline constexpr uint32_t kOpcode = 0x03;
inline constexpr uint32_t kHeader = 0x40C00000;
inline constexpr uint32_t kDwordLength = 1;
inline constexpr uint32_t kLength = 3;
inline constexpr bool kImmediate = false;
}  // namespace xy_setup_clip_blt
namespace xy_setup_mono_pattern_sl_blt {
inline constexpr uint32_t kOpcode = 0x11;
inline constexpr uint32_t kHeader = 0x44400000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = false;
}  // namespace xy_setup_mono_pattern_sl_blt
namespace xy_pixel_blt {
inline constexpr uint32_t kOpcode = 0x24;
inline constexpr uint32_t kHeader = 0x49000000;
inline constexpr uint32_t kDwordLength = 0;
inline constexpr uint32_t kLength = 2;
inline constexpr bool kImmediate = false;
}  // namespace xy_pixel_blt
namespace xy_scanlines_blt {
inline constexpr uint32_t kOpcode = 0x25;
inline constexpr uint32_t kHeader = 0x49400000;
inline constexpr uint32_t kDwordLength = 1;
inline constexpr uint32_t kLength = 3;
inline constexpr bool kImmediate = false;
}  // namespace xy_scanlines_blt
namespace xy_text_blt {
inline constexpr uint32_t kOpcode = 0x26;
inline constexpr uint32_t kHeader = 0x49800000;
inline constexpr uint32_t kDwordLength = 3;
inline constexpr uint32_t kLength = 5;
inline constexpr bool kImmediate = false;
}  // namespace xy_text_blt
namespace xy_text_immediate_blt {
inline constexpr uint32_t kOpcode = 0x31;
inline constexpr uint32_t kHeader = 0x4C400000;
inline constexpr uint32_t kDwordLength = 1;
inline constexpr uint32_t kLength = 3;
inline constexpr bool kImmediate = true;
}  // namespace xy_text_immediate_blt
namespace xy_color_blt {
inline constexpr uint32_t kOpcode = 0x50;
inline constexpr uint32_t kHeader = 0x54000000;
inline constexpr uint32_t kDwordLength = 5;
inline constexpr uint32_t kLength = 7;
inline constexpr bool kImmediate = false;
}  // namespace xy_color_blt
namespace xy_pat_blt {
inline constexpr uint32_t kOpcode = 0x51;
inline constexpr uint32_t kHeader = 0x54400000;
inline constexpr uint32_t kDwordLength = 6;
inline constexpr uint32_t kLength = 8;
inline constexpr bool kImmediate = false;
}  // namespace xy_pat_blt
namespace xy_mono_pat_blt {
inline constexpr uint32_t kOpcode = 0x52;
inline constexpr uint32_t kHeader = 0x54800000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = false;
}  // namespace xy_mono_pat_blt
namespace xy_src_copy_blt {
inline constexpr uint32_t kOpcode = 0x53;
inline constexpr uint32_t kHeader = 0x54C00000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = false;
}  // namespace xy_src_copy_blt
namespace xy_mono_src_copy_blt {
inline constexpr uint32_t kOpcode = 0x54;
inline constexpr uint32_t kHeader = 0x55000000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = false;
}  // namespace xy_mono_src_copy_blt
namespace xy_full_blt {
inline constexpr uint32_t kOpcode = 0x55;
inline constexpr uint32_t kHeader = 0x55400000;
inline constexpr uint32_t kDwordLength = 10;
inline constexpr uint32_t kLength = 12;
inline constexpr bool kImmediate = false;
}  // namespace xy_full_blt
namespace xy_full_mono_src_blt {
inline constexpr uint32_t kOpcode = 0x56;
inline constexpr uint32_t kHeader = 0x55800000;
inline constexpr uint32_t kDwordLength = 10;
inline constexpr uint32_t kLength = 12;
inline constexpr bool kImmediate = false;
}  // namespace xy_full_mono_src_blt
namespace xy_full_mono_pattern_blt {
inline constexpr uint32_t kOpcode = 0x57;
inline constexpr uint32_t kHeader = 0x55C00000;
inline constexpr uint32_t kDwordLength = 12;
inline constexpr uint32_t kLength = 14;
inline constexpr bool kImmediate = false;
}  // namespace xy_full_mono_pattern_blt
namespace xy_full_mono_pattern_mono_src_blt {
inline constexpr uint32_t kOpcode = 0x58;
inline constexpr uint32_t kHeader = 0x56000000;
inline constexpr uint32_t kDwordLength = 12;
inline constexpr uint32_t kLength = 14;
inline constexpr bool kImmediate = false;
}  // namespace xy_full_mono_pattern_mono_src_blt
namespace xy_mono_pat_fixed_blt {
inline constexpr uint32_t kOpcode = 0x59;
inline constexpr uint32_t kHeader = 0x56400000;
inline constexpr uint32_t kDwordLength = 6;
inline constexpr uint32_t kLength = 8;
inline constexpr bool kImmediate = false;
}  // namespace xy_mono_pat_fixed_blt
namespace xy_mono_src_copy_immediate_blt {
inline constexpr uint32_t kOpcode = 0x71;
inline constexpr uint32_t kHeader = 0x5C400000;
inline constexpr uint32_t kDwordLength = 6;
inline constexpr uint32_t kLength = 8;
inline constexpr bool kImmediate = true;
}  // namespace xy_mono_src_copy_immediate_blt
namespace xy_pat_blt_immediate {
inline constexpr uint32_t kOpcode = 0x72;
inline constexpr uint32_t kHeader = 0x5C800000;
inline constexpr uint32_t kDwordLength = 4;
inline constexpr uint32_t kLength = 6;
inline constexpr bool kImmediate = true;
}  // namespace xy_pat_blt_immediate
namespace xy_src_copy_chroma_blt {
inline constexpr uint32_t kOpcode = 0x73;
inline constexpr uint32_t kHeader = 0x5CC00000;
inline constexpr uint32_t kDwordLength = 10;
inline constexpr uint32_t kLength = 12;
inline constexpr bool kImmediate = false;
}  // namespace xy_src_copy_chroma_blt
namespace xy_full_immediate_pattern_blt {
inline constexpr uint32_t kOpcode = 0x74;
inline constexpr uint32_t kHeader = 0x5D000000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = true;
}  // namespace xy_full_immediate_pattern_blt
namespace xy_full_mono_src_immediate_pattern_blt {
inline constexpr uint32_t kOpcode = 0x75;
inline constexpr uint32_t kHeader = 0x5D400000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = true;
}  // namespace xy_full_mono_src_immediate_pattern_blt
namespace xy_pat_chroma_blt {
inline constexpr uint32_t kOpcode = 0x76;
inline constexpr uint32_t kHeader = 0x5D800000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = false;
}  // namespace xy_pat_chroma_blt
namespace xy_pat_chroma_blt_immediate {
inline constexpr uint32_t kOpcode = 0x77;
inline constexpr uint32_t kHeader = 0x5DC00000;
inline constexpr uint32_t kDwordLength = 6;
inline constexpr uint32_t kLength = 8;
inline constexpr bool kImmediate = true;
}  // namespace xy_pat_chroma_blt_immediate
namespace xy_fast_copy_blt {
inline constexpr uint32_t kOpcode = 0x42;
inline constexpr uint32_t kHeader = 0x50800000;
inline constexpr uint32_t kDwordLength = 8;
inline constexpr uint32_t kLength = 10;
inline constexpr bool kImmediate = false;
}  // namespace xy_fast_copy_blt
struct BltInfo {
  const char* name;
  uint32_t opcode;
  uint32_t dword_length;
  uint32_t length;
  bool immediate;
};
inline constexpr BltInfo kCommands[] = {
    {"XY_SETUP_BLT", 0x01, 8, 10, false},
    {"XY_SETUP_CLIP_BLT", 0x03, 1, 3, false},
    {"XY_SETUP_MONO_PATTERN_SL_BLT", 0x11, 8, 10, false},
    {"XY_PIXEL_BLT", 0x24, 0, 2, false},
    {"XY_SCANLINES_BLT", 0x25, 1, 3, false},
    {"XY_TEXT_BLT", 0x26, 3, 5, false},
    {"XY_TEXT_IMMEDIATE_BLT", 0x31, 1, 3, true},
    {"XY_COLOR_BLT", 0x50, 5, 7, false},
    {"XY_PAT_BLT", 0x51, 6, 8, false},
    {"XY_MONO_PAT_BLT", 0x52, 8, 10, false},
    {"XY_SRC_COPY_BLT", 0x53, 8, 10, false},
    {"XY_MONO_SRC_COPY_BLT", 0x54, 8, 10, false},
    {"XY_FULL_BLT", 0x55, 10, 12, false},
    {"XY_FULL_MONO_SRC_BLT", 0x56, 10, 12, false},
    {"XY_FULL_MONO_PATTERN_BLT", 0x57, 12, 14, false},
    {"XY_FULL_MONO_PATTERN_MONO_SRC_BLT", 0x58, 12, 14, false},
    {"XY_MONO_PAT_FIXED_BLT", 0x59, 6, 8, false},
    {"XY_MONO_SRC_COPY_IMMEDIATE_BLT", 0x71, 6, 8, true},
    {"XY_PAT_BLT_IMMEDIATE", 0x72, 4, 6, true},
    {"XY_SRC_COPY_CHROMA_BLT", 0x73, 10, 12, false},
    {"XY_FULL_IMMEDIATE_PATTERN_BLT", 0x74, 8, 10, true},
    {"XY_FULL_MONO_SRC_IMMEDIATE_PATTERN_BLT", 0x75, 8, 10, true},
    {"XY_PAT_CHROMA_BLT", 0x76, 8, 10, false},
    {"XY_PAT_CHROMA_BLT_IMMEDIATE", 0x77, 6, 8, true},
    {"XY_FAST_COPY_BLT", 0x42, 8, 10, false},
};
}  // namespace blt

struct CommandInfo {
  const char* name;
  uint32_t header;
  uint32_t length;        // dwords; 0: variable
  uint32_t bias;
  uint32_t length_bits;   // width of the DWord Length field (0: the command has none)
  bool video;
};
inline constexpr CommandInfo kCommandTable[] = {
    {"MI_ARB_CHECK", 0x02800000, 1, 1, 0, false},
    {"MI_ARB_ON_OFF", 0x04000000, 1, 1, 0, false},
    {"MI_ATOMIC", 0x17800000, 3, 2, 8, false},
    {"MI_BATCH_BUFFER_END", 0x05000000, 1, 1, 0, false},
    {"MI_BATCH_BUFFER_START", 0x18800000, 3, 2, 8, false},
    {"MI_CLFLUSH", 0x13800000, 0, 2, 10, false},
    {"MI_CONDITIONAL_BATCH_BUFFER_END", 0x1B000000, 4, 2, 8, false},
    {"MI_COPY_MEM_MEM", 0x17000000, 5, 2, 8, false},
    {"MI_DISPLAY_FLIP", 0x0A000000, 3, 2, 8, false},
    {"MI_FLUSH_DW", 0x13000000, 5, 2, 6, false},
    {"MI_FORCE_WAKEUP", 0x0E800000, 2, 2, 8, false},
    {"MI_LOAD_REGISTER_IMM", 0x11000000, 3, 2, 8, false},
    {"MI_LOAD_REGISTER_MEM", 0x14800000, 4, 2, 8, false},
    {"MI_LOAD_REGISTER_REG", 0x15000000, 3, 2, 8, false},
    {"MI_LOAD_SCAN_LINES_EXCL", 0x09800000, 2, 2, 6, false},
    {"MI_LOAD_SCAN_LINES_INCL", 0x09000000, 2, 2, 6, false},
    {"MI_MATH", 0x0D000000, 0, 2, 8, false},
    {"MI_NOOP", 0x00000000, 1, 1, 0, false},
    {"MI_PREDICATE", 0x06000000, 1, 1, 0, false},
    {"MI_REPORT_HEAD", 0x03800000, 1, 1, 0, false},
    {"MI_REPORT_PERF_COUNT", 0x14000000, 4, 2, 6, false},
    {"MI_RS_CONTEXT", 0x07800000, 1, 1, 0, false},
    {"MI_RS_CONTROL", 0x03000000, 1, 1, 0, false},
    {"MI_RS_STORE_DATA_IMM", 0x15800000, 4, 2, 8, false},
    {"MI_SEMAPHORE_SIGNAL", 0x0D800000, 2, 2, 8, false},
    {"MI_SEMAPHORE_WAIT", 0x0E000000, 4, 2, 8, false},
    {"MI_SET_CONTEXT", 0x0C000000, 2, 2, 8, false},
    {"MI_SET_PREDICATE", 0x00800000, 1, 1, 0, false},
    {"MI_STORE_DATA_IMM", 0x10000000, 4, 2, 10, false},
    {"MI_STORE_DATA_INDEX", 0x10800000, 3, 2, 8, false},
    {"MI_STORE_REGISTER_MEM", 0x12000000, 4, 2, 8, false},
    {"MI_SUSPEND_FLUSH", 0x05800000, 1, 1, 0, false},
    {"MI_TOPOLOGY_FILTER", 0x06800000, 1, 1, 0, false},
    {"MI_USER_INTERRUPT", 0x01000000, 1, 1, 0, false},
    {"MI_WAIT_FOR_EVENT", 0x01800000, 1, 1, 0, false},
    {"MI_WAIT_FOR_EVENT_2", 0x02000000, 1, 1, 0, false},
    {"3DPRIMITIVE", 0x7B000000, 7, 2, 8, false},
    {"3DPRIMITIVE_EXTENDED", 0x7B000000, 10, 2, 8, false},
    {"3DSTATE_3D_MODE", 0x791E0000, 2, 2, 8, false},
    {"3DSTATE_AA_LINE_PARAMETERS", 0x790A0000, 3, 2, 8, false},
    {"3DSTATE_BINDING_TABLE_EDIT_DS", 0x78460000, 0, 2, 9, false},
    {"3DSTATE_BINDING_TABLE_EDIT_GS", 0x78440000, 0, 2, 9, false},
    {"3DSTATE_BINDING_TABLE_EDIT_HS", 0x78450000, 0, 2, 9, false},
    {"3DSTATE_BINDING_TABLE_EDIT_PS", 0x78470000, 0, 2, 9, false},
    {"3DSTATE_BINDING_TABLE_EDIT_VS", 0x78430000, 0, 2, 9, false},
    {"3DSTATE_BINDING_TABLE_POINTERS_DS", 0x78280000, 2, 2, 8, false},
    {"3DSTATE_BINDING_TABLE_POINTERS_GS", 0x78290000, 2, 2, 8, false},
    {"3DSTATE_BINDING_TABLE_POINTERS_HS", 0x78270000, 2, 2, 8, false},
    {"3DSTATE_BINDING_TABLE_POINTERS_PS", 0x782A0000, 2, 2, 8, false},
    {"3DSTATE_BINDING_TABLE_POINTERS_VS", 0x78260000, 2, 2, 8, false},
    {"3DSTATE_BINDING_TABLE_POOL_ALLOC", 0x79190000, 4, 2, 8, false},
    {"3DSTATE_BLEND_STATE_POINTERS", 0x78240000, 2, 2, 8, false},
    {"3DSTATE_CC_STATE_POINTERS", 0x780E0000, 2, 2, 8, false},
    {"3DSTATE_CHROMA_KEY", 0x79040000, 4, 2, 8, false},
    {"3DSTATE_CLEAR_PARAMS", 0x78040000, 3, 2, 8, false},
    {"3DSTATE_CLIP", 0x78120000, 4, 2, 8, false},
    {"3DSTATE_CONSTANT_DS", 0x781A0000, 11, 2, 8, false},
    {"3DSTATE_CONSTANT_GS", 0x78160000, 11, 2, 8, false},
    {"3DSTATE_CONSTANT_HS", 0x78190000, 11, 2, 8, false},
    {"3DSTATE_CONSTANT_PS", 0x78170000, 11, 2, 8, false},
    {"3DSTATE_CONSTANT_VS", 0x78150000, 11, 2, 8, false},
    {"3DSTATE_CPS", 0x78220000, 9, 2, 8, false},
    {"3DSTATE_DEPTH_BUFFER", 0x78050000, 8, 2, 8, false},
    {"3DSTATE_DRAWING_RECTANGLE", 0x79000000, 4, 2, 8, false},
    {"3DSTATE_DS", 0x781D0000, 11, 2, 8, false},
    {"3DSTATE_GATHER_CONSTANT_DS", 0x78370000, 0, 2, 8, false},
    {"3DSTATE_GATHER_CONSTANT_GS", 0x78350000, 0, 2, 8, false},
    {"3DSTATE_GATHER_CONSTANT_HS", 0x78360000, 0, 2, 8, false},
    {"3DSTATE_GATHER_CONSTANT_PS", 0x78380000, 0, 2, 8, false},
    {"3DSTATE_GATHER_CONSTANT_VS", 0x78340000, 0, 2, 8, false},
    {"3DSTATE_GATHER_POOL_ALLOC", 0x791A0000, 4, 2, 8, false},
    {"3DSTATE_GS", 0x78110000, 10, 2, 8, false},
    {"3DSTATE_HIER_DEPTH_BUFFER", 0x78070000, 5, 2, 8, false},
    {"3DSTATE_HS", 0x781B0000, 9, 2, 8, false},
    {"3DSTATE_INDEX_BUFFER", 0x780A0000, 5, 2, 8, false},
    {"3DSTATE_LINE_STIPPLE", 0x79080000, 3, 2, 8, false},
    {"3DSTATE_MONOFILTER_SIZE", 0x79110000, 2, 2, 8, false},
    {"3DSTATE_MULTISAMPLE", 0x780D0000, 2, 2, 8, false},
    {"3DSTATE_POLY_STIPPLE_OFFSET", 0x79060000, 2, 2, 8, false},
    {"3DSTATE_POLY_STIPPLE_PATTERN", 0x79070000, 33, 2, 8, false},
    {"3DSTATE_PS", 0x78200000, 12, 2, 8, false},
    {"3DSTATE_PS_BLEND", 0x784D0000, 2, 2, 8, false},
    {"3DSTATE_PS_EXTRA", 0x784F0000, 2, 2, 8, false},
    {"3DSTATE_PUSH_CONSTANT_ALLOC_DS", 0x79140000, 2, 2, 8, false},
    {"3DSTATE_PUSH_CONSTANT_ALLOC_GS", 0x79150000, 2, 2, 8, false},
    {"3DSTATE_PUSH_CONSTANT_ALLOC_HS", 0x79130000, 2, 2, 8, false},
    {"3DSTATE_PUSH_CONSTANT_ALLOC_PS", 0x79160000, 2, 2, 8, false},
    {"3DSTATE_PUSH_CONSTANT_ALLOC_VS", 0x79120000, 2, 2, 8, false},
    {"3DSTATE_RASTER", 0x78500000, 5, 2, 8, false},
    {"3DSTATE_RS_CONSTANT_POINTER", 0x78540000, 4, 2, 8, false},
    {"3DSTATE_SAMPLER_PALETTE_LOAD0", 0x79020000, 0, 2, 8, false},
    {"3DSTATE_SAMPLER_PALETTE_LOAD1", 0x790C0000, 0, 2, 8, false},
    {"3DSTATE_SAMPLER_STATE_POINTERS_DS", 0x782D0000, 2, 2, 8, false},
    {"3DSTATE_SAMPLER_STATE_POINTERS_GS", 0x782E0000, 2, 2, 8, false},
    {"3DSTATE_SAMPLER_STATE_POINTERS_HS", 0x782C0000, 2, 2, 8, false},
    {"3DSTATE_SAMPLER_STATE_POINTERS_PS", 0x782F0000, 2, 2, 8, false},
    {"3DSTATE_SAMPLER_STATE_POINTERS_VS", 0x782B0000, 2, 2, 8, false},
    {"3DSTATE_SAMPLE_MASK", 0x78180000, 2, 2, 8, false},
    {"3DSTATE_SAMPLE_PATTERN", 0x791C0000, 9, 2, 8, false},
    {"3DSTATE_SBE", 0x781F0000, 6, 2, 8, false},
    {"3DSTATE_SBE_SWIZ", 0x78510000, 11, 2, 8, false},
    {"3DSTATE_SCISSOR_STATE_POINTERS", 0x780F0000, 2, 2, 8, false},
    {"3DSTATE_SF", 0x78130000, 4, 2, 8, false},
    {"3DSTATE_SLICE_TABLE_STATE_POINTERS", 0x79200000, 2, 2, 8, false},
    {"3DSTATE_SO_BUFFER", 0x79180000, 8, 2, 8, false},
    {"3DSTATE_SO_DECL_LIST", 0x79170000, 0, 2, 9, false},
    {"3DSTATE_STENCIL_BUFFER", 0x78060000, 5, 2, 8, false},
    {"3DSTATE_STREAMOUT", 0x781E0000, 5, 2, 8, false},
    {"3DSTATE_TE", 0x781C0000, 4, 2, 8, false},
    {"3DSTATE_URB_CLEAR", 0x791D0000, 2, 2, 8, false},
    {"3DSTATE_URB_DS", 0x78320000, 2, 2, 8, false},
    {"3DSTATE_URB_GS", 0x78330000, 2, 2, 8, false},
    {"3DSTATE_URB_HS", 0x78310000, 2, 2, 8, false},
    {"3DSTATE_URB_VS", 0x78300000, 2, 2, 8, false},
    {"3DSTATE_VERTEX_BUFFERS", 0x78080000, 0, 2, 8, false},
    {"3DSTATE_VERTEX_ELEMENTS", 0x78090000, 0, 2, 8, false},
    {"3DSTATE_VF", 0x780C0000, 2, 2, 8, false},
    {"3DSTATE_VF_COMPONENT_PACKING", 0x78550000, 5, 2, 8, false},
    {"3DSTATE_VF_INSTANCING", 0x78490000, 3, 2, 8, false},
    {"3DSTATE_VF_SGVS", 0x784A0000, 2, 2, 8, false},
    {"3DSTATE_VF_SGVS_2", 0x78560000, 3, 2, 8, false},
    {"3DSTATE_VF_STATISTICS", 0x680B0000, 1, 1, 0, false},
    {"3DSTATE_VF_TOPOLOGY", 0x784B0000, 2, 2, 8, false},
    {"3DSTATE_VIEWPORT_STATE_POINTERS_CC", 0x78230000, 2, 2, 8, false},
    {"3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP", 0x78210000, 2, 2, 8, false},
    {"3DSTATE_VS", 0x78100000, 9, 2, 8, false},
    {"3DSTATE_WM", 0x78140000, 2, 2, 8, false},
    {"3DSTATE_WM_CHROMAKEY", 0x784C0000, 2, 2, 8, false},
    {"3DSTATE_WM_DEPTH_STENCIL", 0x784E0000, 4, 2, 8, false},
    {"3DSTATE_WM_HZ_OP", 0x78520000, 5, 2, 8, false},
    {"GPGPU_WALKER", 0x71050000, 15, 2, 8, false},
    {"MEDIA_CURBE_LOAD", 0x70010000, 4, 2, 16, false},
    {"MEDIA_INTERFACE_DESCRIPTOR_LOAD", 0x70020000, 4, 2, 16, false},
    {"MEDIA_OBJECT", 0x71000000, 0, 2, 15, false},
    {"MEDIA_OBJECT_GRPID", 0x71060000, 0, 2, 16, false},
    {"MEDIA_OBJECT_PRT", 0x71020000, 16, 2, 15, false},
    {"MEDIA_OBJECT_WALKER", 0x71030000, 0, 2, 15, false},
    {"MEDIA_STATE_FLUSH", 0x70040000, 2, 2, 16, false},
    {"MEDIA_VFE_STATE", 0x70000000, 9, 2, 16, false},
    {"PIPELINE_SELECT", 0x69040000, 1, 1, 0, false},
    {"PIPE_CONTROL", 0x7A000000, 6, 2, 8, false},
    {"STATE_BASE_ADDRESS", 0x61010000, 22, 2, 8, false},
    {"STATE_SIP", 0x61020000, 3, 2, 8, false},
    {"HCP_BSD_OBJECT", 0x73A00000, 3, 2, 12, true},
    {"HCP_FQM_STATE", 0x73850000, 34, 2, 12, true},
    {"HCP_IND_OBJ_BASE_ADDR_STATE", 0x73830000, 29, 2, 12, true},
    {"HCP_PAK_INSERT_OBJECT", 0x73A20000, 0, 2, 12, true},
    {"HCP_PAK_OBJECT", 0x73A10000, 2, 2, 12, true},
    {"HCP_PIC_STATE", 0x73900000, 38, 2, 12, true},
    {"HCP_PIPE_BUF_ADDR_STATE", 0x73820000, 121, 2, 12, true},
    {"HCP_PIPE_MODE_SELECT", 0x73800000, 6, 2, 12, true},
    {"HCP_QM_STATE", 0x73840000, 18, 2, 12, true},
    {"HCP_RDOQ_STATE", 0x73950000, 9, 2, 12, true},
    {"HCP_REF_IDX_STATE", 0x73920000, 18, 2, 12, true},
    {"HCP_SLICE_STATE", 0x73940000, 11, 2, 12, true},
    {"HCP_SURFACE_STATE", 0x73810000, 4, 2, 12, true},
    {"HCP_TILE_CODING", 0x73950000, 14, 1, 12, true},
    {"HCP_TILE_STATE", 0x73910000, 17, 2, 12, true},
    {"HCP_VP9_PAK_OBJECT", 0x73B50000, 2, 2, 12, true},
    {"HCP_VP9_PIC_STATE", 0x73B00000, 42, 2, 12, true},
    {"HCP_VP9_SEGMENT_STATE", 0x73B20000, 8, 2, 12, true},
    {"HCP_WEIGHTOFFSET_STATE", 0x73930000, 42, 2, 12, true},
    {"HEVC_VP9_RDOQ_STATE", 0x73880000, 62, 2, 12, true},
    {"HUC_CFG_STATE", 0x75830000, 2, 2, 12, true},
    {"HUC_DMEM_STATE", 0x75820000, 6, 2, 12, true},
    {"HUC_IMEM_STATE", 0x75810000, 5, 2, 12, true},
    {"HUC_IND_OBJ_BASE_ADDR_STATE", 0x75850000, 11, 2, 12, true},
    {"HUC_PIPE_MODE_SELECT", 0x75800000, 3, 2, 12, true},
    {"HUC_START", 0x75A10000, 2, 2, 12, true},
    {"HUC_STREAM_OBJECT", 0x75A00000, 5, 2, 12, true},
    {"HUC_VIRTUAL_ADDR_STATE", 0x75840000, 49, 2, 12, true},
    {"MFC_AVC_PAK_OBJECT", 0x71490000, 12, 2, 12, true},
    {"MFC_JPEG_HUFF_TABLE_STATE", 0x77430000, 176, 2, 12, true},
    {"MFC_JPEG_SCAN_OBJECT", 0x77490000, 3, 2, 12, true},
    {"MFC_MPEG2_PAK_OBJECT", 0x73490000, 9, 2, 12, true},
    {"MFC_MPEG2_SLICEGROUP_STATE", 0x73430000, 8, 2, 12, true},
    {"MFD_AVC_BSD_OBJECT", 0x71280000, 7, 2, 12, true},
    {"MFD_AVC_DPB_STATE", 0x71260000, 27, 2, 12, true},
    {"MFD_AVC_PICID_STATE", 0x71250000, 10, 2, 12, true},
    {"MFD_AVC_SLICEADDR", 0x71270000, 4, 2, 12, true},
    {"MFD_IT_OBJECT", 0x70290000, 0, 2, 12, true},
    {"MFD_JPEG_BSD_OBJECT", 0x77280000, 6, 2, 12, true},
    {"MFD_MPEG2_BSD_OBJECT", 0x73280000, 5, 2, 12, true},
    {"MFD_VC1_BSD_OBJECT", 0x72280000, 5, 2, 12, true},
    {"MFD_VC1_LONG_PIC_STATE", 0x72210000, 6, 2, 12, true},
    {"MFD_VC1_SHORT_PIC_STATE", 0x72200000, 5, 2, 12, true},
    {"MFD_VP8_BSD_OBJECT", 0x74280000, 22, 2, 12, true},
    {"MFX_AVC_DIRECTMODE_STATE", 0x71020000, 71, 2, 12, true},
    {"MFX_AVC_IMG_STATE", 0x71000000, 21, 2, 12, true},
    {"MFX_AVC_REF_IDX_STATE", 0x71040000, 10, 2, 12, true},
    {"MFX_AVC_SLICE_STATE", 0x71030000, 10, 2, 12, true},
    {"MFX_AVC_WEIGHTOFFSET_STATE", 0x71050000, 98, 2, 12, true},
    {"MFX_BSP_BUF_BASE_ADDR_STATE", 0x70040000, 10, 2, 12, true},
    {"MFX_DBK_OBJECT", 0x70090000, 13, 2, 12, true},
    {"MFX_FQM_STATE", 0x70080000, 34, 2, 12, true},
    {"MFX_IND_OBJ_BASE_ADDR_STATE", 0x70030000, 26, 2, 12, true},
    {"MFX_JPEG_HUFF_TABLE_STATE", 0x77020000, 831, 2, 12, true},
    {"MFX_JPEG_PIC_STATE", 0x77000000, 3, 2, 12, true},
    {"MFX_MPEG2_PIC_STATE", 0x73000000, 2, 2, 12, true},
    {"MFX_PAK_INSERT_OBJECT", 0x70480000, 0, 2, 12, true},
    {"MFX_PIPE_BUF_ADDR_STATE", 0x70020000, 65, 2, 12, true},
    {"MFX_PIPE_MODE_SELECT", 0x70000000, 5, 2, 12, true},
    {"MFX_QM_STATE", 0x70070000, 18, 2, 12, true},
    {"MFX_STATE_POINTER", 0x70060000, 2, 2, 12, true},
    {"MFX_STITCH_OBJECT", 0x704A0000, 0, 2, 12, true},
    {"MFX_SURFACE_STATE", 0x70010000, 6, 2, 12, true},
    {"MFX_VC1_DIRECTMODE_STATE", 0x72020000, 7, 2, 12, true},
    {"MFX_VC1_PRED_PIPE_STATE", 0x72010000, 6, 2, 12, true},
    {"MFX_VP8_BSP_BUF_BASE_ADDR_STATE", 0x74430000, 2, 2, 12, true},
    {"MFX_VP8_ENCODER_CFG", 0x74410000, 2, 2, 12, true},
    {"MFX_VP8_PAK_OBJECT", 0x74490000, 7, 2, 12, true},
    {"MFX_VP8_PIC_STATE", 0x74000000, 2, 2, 12, true},
    {"MFX_WAIT", 0x68000000, 1, 1, 6, true},
    {"SFC_AVS_CHROMA_COEFF_TABLE", 0x75060000, 65, 2, 12, true},
    {"SFC_AVS_LUMA_COEFF_TABLE", 0x75050000, 129, 2, 12, true},
    {"SFC_AVS_STATE", 0x75020000, 4, 2, 12, true},
    {"SFC_FRAME_START", 0x75040000, 2, 2, 12, true},
    {"SFC_IEF_STATE", 0x75030000, 24, 2, 12, true},
    {"SFC_LOCK", 0x75000000, 2, 2, 12, true},
    {"SFC_STATE", 0x75010000, 32, 2, 12, true},
    {"VDENC_CONST_QPT_STATE", 0x70860000, 61, 2, 12, true},
    {"VDENC_DS_REF_SURFACE_STATE", 0x70830000, 10, 2, 12, true},
    {"VDENC_IMG_STATE", 0x70850000, 35, 2, 12, true},
    {"VDENC_PIPE_BUF_ADDR_STATE", 0x70840000, 62, 2, 12, true},
    {"VDENC_PIPE_MODE_SELECT", 0x70800000, 6, 2, 12, true},
    {"VDENC_REF_SURFACE_STATE", 0x70820000, 6, 2, 12, true},
    {"VDENC_SRC_SURFACE_STATE", 0x70810000, 6, 2, 12, true},
    {"VDENC_WALKER_STATE", 0x70870000, 10, 2, 12, true},
    {"VDENC_WEIGHTSOFFSETS_STATE", 0x70880000, 3, 2, 12, true},
    {"VD_PIPELINE_FLUSH", 0x77800000, 2, 2, 12, true},
};

}  // namespace hardware::intel_icl
