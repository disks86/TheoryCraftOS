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

// The generated tables of the Vc4V3d unit (Vc4V3dRegisters.hpp, Vc4V3dPackets.hpp, Vc4V3dQpuDefs.hpp, from generate_tables.py) checked against
// values typed in from docs/Hardware/Broadcom/VideoCoreIV.md and its companions: a wrong parse of a table row shows up here.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dQpuDefs.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dRegisters.hpp"

using namespace hardware::vc4_v3d;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void registers() {
  // Section 5 offsets.
  CHECK(reg::kIdent0 == 0x000 && reg::kIdent1 == 0x004 && reg::kIdent2 == 0x008);
  CHECK(reg::kL2cactl == 0x020 && reg::kSlcactl == 0x024);
  CHECK(reg::kIntctl == 0x030 && reg::kIntena == 0x034 && reg::kIntdis == 0x038);
  CHECK(reg::kCt0Cs == 0x100 && reg::kCt1Cs == 0x104 && reg::kCt0Ea == 0x108 && reg::kCt1Ea == 0x10c && reg::kCt0Ca == 0x110 && reg::kCt1Ca == 0x114);
  CHECK(reg::ct_cs(1) == 0x104 && reg::ct_ea(1) == 0x10c && reg::ct_ca(1) == 0x114);
  CHECK(reg::kBpca == 0x300 && reg::kBpcs == 0x304 && reg::kBpoa == 0x308 && reg::kBpos == 0x30c);
  CHECK(reg::kVpmbase == 0x504);
  CHECK(reg::kPctrc == 0x670 && reg::kPctre == 0x674 && reg::pctr(0) == 0x680 && reg::pctrs(0) == 0x684 && reg::pctr(15) == 0x6f8 && reg::pctrs(15) == 0x6fc);
  CHECK(reg::kErrstat == 0xf20);
  CHECK(reg::kPerformanceCounters == 16);
  CHECK(reg::kPctre_Enable == 0x80000000u);
  // Fields.
  CHECK(reg::kIdent0_Tver.shift == 24 && reg::kIdent0_Tver.bits == 8);
  CHECK(reg::kIdent1_Rev.shift == 0 && reg::kIdent1_Rev.bits == 4);
  CHECK(reg::kIdent1_Nslc.shift == 4 && reg::kIdent1_Qups.shift == 8 && reg::kIdent1_Tups.shift == 12 && reg::kIdent1_Nsem.shift == 16 && reg::kIdent1_Vpmsz.shift == 28);
  CHECK(reg::kSlcactl_T1cc.mask() == 0x0f000000 && reg::kSlcactl_T0cc.mask() == 0x000f0000 && reg::kSlcactl_Ucc.mask() == 0x00000f00 && reg::kSlcactl_Icc.mask() == 0x0000000f);
  CHECK(reg::kL2cactl_L2cclr.mask() == 4);
  CHECK(reg::kIntSpilluse == 8 && reg::kIntOutomem == 4 && reg::kIntFldone == 2 && reg::kIntFrdone == 1);
  CHECK(reg::kIdent0Value == 0x02443356);
  // Section 15: the PM and ASB constants.
  CHECK(reg::kPmPassword == 0x5a000000 && reg::kPmGrafx == 0x10c);
  CHECK(reg::kPmGrafx_Powup.mask() == 1 && reg::kPmGrafx_Powok.mask() == 2 && reg::kPmGrafx_Ispow.mask() == 4 && reg::kPmGrafx_Memrep.mask() == 8);
  CHECK(reg::kPmGrafx_Mrdone.mask() == 0x10 && reg::kPmGrafx_Isfunc.mask() == 0x20 && reg::kPmGrafx_V3drstn.mask() == 0x40);
  CHECK(reg::kPmGrafx_Inrush.shift == 13 && reg::kPmGrafx_Inrush.bits == 2);
  CHECK(reg::kAsbV3dSlaveCtrl == 0x08 && reg::kAsbV3dMasterCtrl == 0x0c && reg::kAsbBridgeId == 0x20 && reg::kAsbBridgeIdValue == 0x62726467);
  CHECK(reg::kAsbRequestStop == 1 && reg::kAsbAcknowledge == 2);
  // The name table is sorted and unique.
  for (uint32_t i = 1; i < reg::kRegisterCount; ++i) CHECK(reg::kRegisterNames[i - 1].offset < reg::kRegisterNames[i].offset);
  CHECK(strcmp(reg::kRegisterNames[0].name, "IDENT0") == 0);
}

void packets() {
  using namespace packet;
  CHECK(kPacketCount == 40);
  CHECK(kHalt == 0 && kNop == 1 && kFlush == 4 && kFlushAll == 5 && kStartTileBinning == 6);
  CHECK(kBranch == 16 && kBranchToSubList == 17 && kReturnFromSubList == 18);
  CHECK(kStoreMsTileBuffer == 24 && kStoreMsTileBufferAndEof == 25 && kStoreTileBufferGeneral == 28 && kLoadTileBufferGeneral == 29);
  CHECK(kGlIndexedPrimitive == 32 && kGlArrayPrimitive == 33);
  CHECK(kGlShaderState == 64 && kGlShaderStateLength == 5);
  CHECK(kConfigurationBits == 96 && kClipWindow == 102);
  CHECK(kTileBinningModeConfig == 112 && kTileBinningModeConfigLength == 16);
  CHECK(kTileRenderingModeConfig == 113 && kTileRenderingModeConfigLength == 11);
  CHECK(kClearColors == 114 && kTileCoordinates == 115 && kTileCoordinatesLength == 3);
  CHECK(kBranchLength == 5 && kStoreTileBufferGeneralLength == 7 && kGlIndexedPrimitiveLength == 14 && kGlArrayPrimitiveLength == 10);
  // The by-code table agrees with the list; codes not in the list have length 0.
  uint32_t defined = 0;
  for (uint32_t code = 0; code < 256; ++code) defined += kLengthByCode[code] != 0;
  CHECK(defined == kPacketCount);
  for (const PacketInfo& info : kPackets) CHECK(kLengthByCode[info.code] == info.length && info.length >= 1);
  CHECK(kLengthByCode[2] == 0 && kLengthByCode[255] == 0);
  // A few fields (bit positions counted from the opcode byte's end: byte 1 = bit 0).
  CHECK(kStoreTileBufferGeneral_Format_Lt == 2);
  CHECK(kShaderRecord_FragmentShaderCodeAddress.lo == 32 && kShaderRecord_FragmentShaderCodeAddress.bits == 32);
  CHECK(kShaderRecord_VertexShaderNumberOfUniforms.lo == 96);
}

void qpu_defs() {
  using namespace qpu;
  CHECK(kSig.shift == 60 && kSig.bits == 4);
  CHECK(kWaddrAdd.shift == 38 && kWaddrMul.shift == 32 && kOpAdd.shift == 24 && kOpMul.shift == 29);
  CHECK(kRaddrA.shift == 18 && kRaddrB.shift == 12 && kMulB.shift == 0 && kAddA.shift == 9);
  CHECK(kNop == 0x100009e7009e7000ull);
  // The nop decodes as: sig 1 (no signal), waddr 39 for both, add and mul nop, raddr 39 for both.
  CHECK(kSig.take(kNop) == 1 && kWaddrAdd.take(kNop) == 39 && kWaddrMul.take(kNop) == 39 && kRaddrA.take(kNop) == 39 && kRaddrB.take(kNop) == 39);
  CHECK(kOpAdd.take(kNop) == 0 && kOpMul.take(kNop) == 0);
  CHECK(strcmp(kAddMnemonics[12], "add") == 0 && strcmp(kAddMnemonics[31], "v8subs") == 0);
  CHECK(strcmp(kSigMnemonics[15], "sig_branch") == 0 && strcmp(kSigMnemonics[3], "sig_end") == 0);
  CHECK(kSmallImmediateValues[15] == 15 && kSmallImmediateValues[16] == 0xfffffff0 && kSmallImmediateValues[32] == 0x3f800000 && kSmallImmediateValues[47] == 0x3f000000);
  CHECK(kSmallImmediateRotateR5 == 48 && kSmallImmediateLast == 63);
  CHECK(raddr::kUnif == 32 && raddr::kVary == 35 && raddr::kNop == 39 && raddr::kVpm == 48);
  CHECK(waddr::kAcc0 == 32 && waddr::kHostInt == 38 && waddr::kTlbZ == 44 && waddr::kTlbColorAll == 46 && waddr::kTmu0S == 56 && waddr::kTmu1B == 63);
  // place/take round trip on the 64-bit fields.
  const uint64_t word = kSig.place(13) | kRaddrB.place(5);
  CHECK(kSig.take(word) == 13 && kRaddrB.take(word) == 5);
}

}  // namespace

int main() {
  registers();
  packets();
  qpu_defs();
  if (g_failed) return 1;
  printf("Vc4V3dTablesTest: all passed\n");
  return 0;
}
