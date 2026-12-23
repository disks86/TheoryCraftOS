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

// The generated SVGA tables (VmwSvgaRegisters.hpp, VmwSvgaCommands.hpp, VmwSvgaEnums.hpp, from the companions of docs/Hardware/VMware/Svga.md) against
// values the main document states in its own text, so a generator or table mistake shows up as a mismatch with a second source.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisters.hpp"

using namespace hardware::vmw_svga;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_registers() {
  // Svga.md 6.3 and 7.1.
  CHECK(reg::kRegId == 0);
  CHECK(reg::kRegCapabilities == 17);
  CHECK(reg::kRegCap2 == 59);
  CHECK(reg::kRegFence == 69);
  CHECK(reg::kRegIrqStatus == 82);
  CHECK(reg::kCapCap2Register == 0x80000000u);
  CHECK(reg::kId2 == 0x90000002u);
  CHECK(reg::kId3 == 0x90000003u);
  CHECK(reg::kFifoMin == 0 && reg::kFifoMax == 1 && reg::kFifoNextCmd == 2 && reg::kFifoStop == 3);
  CHECK(reg::kFifoCapabilities == 4);
  CHECK(reg::kFifo3dHwversion == 7);
  CHECK(reg::kFifo3dHwversionRevised == 17);
  CHECK(reg::kFifo3dCaps == 32);
  CHECK(reg::kFifoBusy == 290);
  CHECK(reg::kHwversionWs8B1 == 0x20001);
  CHECK(reg::kSyncGeneric == 1 && reg::kSyncFifofull == 2);
  CHECK(reg::kRegEnableEnable == 1 && reg::kRegEnableHide == 2);
  CHECK(reg::kDevcapMax == 262);
  CHECK(reg::kDevcapDxcontext == 95);
  CHECK(reg::kDevcapSm41 == 244);
  CHECK(reg::kDevcapSm5 == 258);
  CHECK(reg::kDevcapGl43 == 261);
  CHECK(reg::kFifoCapsRecordDevcaps == 0x100);
  CHECK(reg::kCbMaxCommandSize == 32 * 1024);
}

void test_commands() {
  CHECK(cmd::kMax2d == 47);
  CHECK(cmd::kUpdate == 1);
  CHECK(cmd::kFence == 30);
  CHECK(cmd::kEscape == 33);
  CHECK(cmd::kBody2dBytes[cmd::kUpdate] == 16);
  CHECK(cmd::kBody2dBytes[cmd::kFence] == 4);
  CHECK(cmd::kBody2dBytes[cmd::kEscape] == 8);
  CHECK(cmd::kBody2dBytes[cmd::kDefineCursor] == 28);
  CHECK(cmd::kBody2dBytes[cmd::kDefineAlphaCursor] == 20);
  CHECK(cmd::kBody2dBytes[cmd::kRemapGmr2] == 16);
  CHECK(cmd::kBody2dBytes[cmd::kInvalidCmd] == cmd::kNoBody2d || cmd::kInvalidCmd == 0);
  CHECK(cmd::k3dFirst == 1040);
  CHECK(cmd::k3dLast == 1291);
  CHECK(cmd::k3dDefineGbMob == 1093);
  CHECK(cmd::k3dDestroyGbMob == 1094);
  CHECK(cmd::k3dSetOtableBase == 1091);
  CHECK(cmd::k3dSetOtableBase64 == 1115);
  CHECK(cmd::k3dDefineGbMob64 == 1135);
  CHECK(cmd::k3dGrowOtable == 1236);
  CHECK(cmd::kBody3dBytes[cmd::k3dDefineGbMob64 - cmd::k3dFirst] == 20);
  CHECK(cmd::kBody3dBytes[cmd::k3dSetOtableBase64 - cmd::k3dFirst] == 24);
  CHECK(cmd::kBody3dBytes[cmd::k3dDestroyGbMob - cmd::k3dFirst] == 4);
  CHECK(layout::SVGACBHeader::kBytes == 64);
  CHECK(layout::SVGACBHeader::errorOffset == 4);
  CHECK(layout::SVGACBHeader::length == 20);
  CHECK(layout::SVGA3dCmdDefineGBMob64::base == 8);
  CHECK(layout::SVGA3dCmdSetOTableBase64::ptDepth == 20);
  CHECK(layout::SVGA3dDXSOState::kBytes == 16);
  // Every 3D slot is either a known body or the no-body marker, and every 2D fixed body is whole dwords.
  for (uint32_t body : cmd::kBody3dBytes) CHECK(body == cmd::kNoBody3d || (body % 4) == 0);
  for (uint16_t body : cmd::kBody2dBytes) CHECK(body == cmd::kNoBody2d || (body % 4) == 0);
}

void test_enums() {
  CHECK(def::kOtableMob == 0 && def::kOtableDxcontext == 5);
  CHECK(def::kMobfmtPt0 == 0 && def::kMobfmtPt1 == 1 && def::kMobfmtPt2 == 2 && def::kMobfmtRange == 3);
  CHECK(def::kMobfmtPt640 == 4 && def::kMobfmtPt641 == 5 && def::kMobfmtPt642 == 6);
  CHECK(def::kMobfmtInvalid == 0xFFFFFFFFu);
  CHECK(def::kSurfaceCubemap == 1);
  CHECK(def::kSurfaceMultisample == 0x100000000ull);
  CHECK(def::kNv12 == 44 && def::kYv12 == 121);
  CHECK(def::kFormats[def::kNv12].block_width == 2 && def::kFormats[def::kNv12].bytes_per_block == 6 && def::kFormats[def::kNv12].planar == 1);
  CHECK(def::kFormats[def::kYv12].pitch_bytes_per_block == 2);
  CHECK(def::kFormats[1].bytes_per_block == 4);   // X8R8G8B8
  CHECK(def::kFormats[def::kFormatInvalid].bytes_per_block == 0);
  // Block-compressed formats: 4x4 blocks.
  uint32_t four_by_four = 0;
  for (const def::FormatBlock& f : def::kFormats) four_by_four += f.block_width == 4 && f.block_height == 4;
  CHECK(four_by_four >= 14);
}

}  // namespace

int main() {
  test_registers();
  test_commands();
  test_enums();
  if (g_failed) {
    printf("VmwSvgaDefinitionsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("VmwSvgaDefinitionsTest: all passed\n");
  return 0;
}
