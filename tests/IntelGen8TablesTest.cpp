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

// The generated tables of the Gen8 unit (generate_tables.py) against the facts the main document states in prose
// (docs/Hardware/Intel/Gen8Broadwell.md): register offsets of 5.1 to 5.9, the MI command headers of 10.8, the golden batch's framing of
// GoldenState.md, and the hand-kept constants of IntelGen8Hw.hpp that must agree with them.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8GoldenState.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Hw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Registers.hpp"

using namespace hardware::intel_gen8;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_registers() {
  // 5.1: the engine-relative registers.
  CHECK(reg::kRingTail == 0x30);
  CHECK(reg::kRingHwsPga == 0x80);
  CHECK(reg::kRingMiMode == 0x9c);
  CHECK(reg::kRingInstpm == 0xc0);
  CHECK(reg::kGen8RPwrClkState == 0xc8);
  CHECK(reg::kRingResetCtl == 0xd0);
  CHECK(reg::kRingIndirectCtx == 0x1c4);
  CHECK(reg::kRingIndirectCtxOffset == 0x1c8);
  CHECK(reg::kRingElsp == 0x230);
  CHECK(reg::kRingContextControl == 0x244);
  CHECK(reg::kGen8RingPdpLdw == 0x270 && reg::kGen8RingPdpLdwStride == 8);
  CHECK(reg::kGen8RingPdpUdw == 0x274);
  CHECK(reg::kRingContextStatusPtr == 0x3a0);
  // 5.2 / 5.7 / 5.9: the GT registers the unit's sequences use.
  CHECK(reg::kGamEcochk == 0x4090);
  CHECK(reg::kGen8Rtcr == 0x4260 && reg::kGen8M1tcr == 0x4264 && reg::kGen8M2tcr == 0x4268 && reg::kGen8Btcr == 0x426c &&
        reg::kGen8Vtcr == 0x4270);
  CHECK(reg::kGen8L3Lra1Gpgpu == 0x4dd4);
  CHECK(reg::kGen8L3Lra1Gpgpu_Gen8L3Lra1GpgpuDefaultValueBdw == hw::kL3LraBroadwell);
  CHECK(reg::kGen8L3Lra1Gpgpu_Gen8L3Lra1GpgpuDefaultValueChv == hw::kL3LraCherryview);
  CHECK(reg::kCacheMode0Gen7 == 0x7000 && reg::kCacheMode1 == 0x7004 && reg::kGen7GtMode == 0x7008 && reg::kHizChicken == 0x7018);
  CHECK(reg::kGen8L3cntlreg == hw::kL3cntlreg);
  CHECK(reg::kHdcChicken0 == 0x7300);
  CHECK(reg::kHswIdicr == 0x9008);
  CHECK(reg::kGen8Fuse2 == 0x9120 && reg::kGen8EuDisable0 == 0x9134 && reg::kGen8EuDisable1 == 0x9138 && reg::kGen8EuDisable2 == 0x913c);
  CHECK(reg::kGen6Ucgctl1 == 0x9400 && reg::kGen7Misccpctl == 0x9424 && reg::kGen8Ucgctl6 == 0x9430);
  CHECK(reg::kGen8L3sqcreg1 == 0xb100 && reg::kGen8L3sqcreg4 == 0xb118);
  CHECK(reg::kGen8HalfSliceChicken3 == 0xe184 && reg::kGen8RowChicken == 0xe4f0 && reg::kGen8RowChicken2 == 0xe4f4);
  CHECK(reg::kChvFuseGt == 0x182168);
  // Field values of the companion agree with the hand-kept bits of 16.1.
  CHECK(reg::kHdcChicken0_HdcForceNonCoherent == hw::kHdcForceNonCoherent);
  CHECK(reg::kHdcChicken0_HdcDonotFetchMemWhenMasked == hw::kHdcDoNotFetchWhenMasked);
  CHECK(reg::kHdcChicken0_HdcForceContextSaveRestoreNonCoherent == hw::kHdcForceCsrNonCoherent);
  CHECK(reg::kHdcChicken0_HdcFenceDestSlmDisable == hw::kHdcFenceDestToSlmDisable);
  CHECK(reg::kHizChicken_ChvHz8x8ModeIn1x == hw::kHizChicken8x8In1x);
  CHECK(reg::kGen8HalfSliceChicken3_Gen8SamplerPowerBypassDis == hw::kHalfSliceChicken3SamplerPowerBypassDisable);
  CHECK(reg::kGen8L3sqcreg4_Gen8LqscFlushCoherentLines == hw::kL3sqcreg4FlushCoherentLines);
}

void test_commands() {
  // 10.8's encodings.
  CHECK(cmd::kMiNoop == hw::kMiNoop);
  CHECK(cmd::kMiUserInterrupt == hw::kMiUserInterrupt);
  CHECK(cmd::kMiArbCheck == hw::kMiArbCheck);
  CHECK(cmd::kMiBatchBufferEnd == hw::kMiBatchBufferEnd);
  CHECK(cmd::kMiSemaphoreWait == hw::kMiSemaphoreWait);
  CHECK(cmd::kMiStoreRegisterMem == hw::kMiStoreRegisterMem);
  CHECK(cmd::kMiLoadRegisterMem == hw::kMiLoadRegisterMem);
  CHECK(cmd::kMiBatchBufferStart == hw::kMiBatchBufferStart);
  CHECK(cmd::kMiLoadRegisterImm == 0x11000001 && hw::mi_lri_header(1, false) == 0x11000001);
  CHECK(hw::mi_lri_header(8, true) == 0x1100100f);
  CHECK(cmd::kPipeControl == hw::kPipeControl && cmd::kPipeControlLength == 6);
  CHECK(cmd::kPipelineSelect == hw::kPipelineSelect);
  CHECK(cmd::k3dstateCcStatePointers == hw::kCcStatePointers);
  CHECK(cmd::k3dstateUrbVs == 0x78300000);
  // Every row has a name, a usable header and a known source; names are unique.
  for (uint32_t i = 0; i < cmd::kCommandCount; ++i) {
    const cmd::CommandInfo& c = cmd::kCommands[i];
    CHECK(c.name != nullptr && c.name[0] != 0);
    CHECK(c.engines != nullptr);
    for (uint32_t j = i + 1; j < cmd::kCommandCount; ++j) CHECK(strcmp(c.name, cmd::kCommands[j].name) != 0);
  }
  // The MFX and VEBOX commands of the video companion are there with the engine of that document.
  bool mfx = false;
  for (const cmd::CommandInfo& c : cmd::kCommands)
    if (strcmp(c.name, "MFX_PIPE_MODE_SELECT") == 0) mfx = c.dw0 == 0x70000003 && c.source == cmd::Source::Video;
  CHECK(mfx);
}

void test_golden() {
  CHECK(golden::kDwords == 944);
  CHECK(golden::kBatch[0] == hw::kPipeControl);               // the batch opens with a PIPE_CONTROL
  CHECK(golden::kBatch[6] == hw::kPipelineSelect);            // then PIPELINE_SELECT 3D
  CHECK(golden::kBatch[golden::kBatchEndOffset / 4] == hw::kMiBatchBufferEnd);
  // Past the end only the four blend constants of COLOR_CALC_STATE (0xdc8 to 0xdd4) are non-zero.
  for (uint32_t i = golden::kBatchEndOffset / 4 + 1; i < golden::kDwords; ++i)
    if (i < 0xdc8 / 4 || i > 0xdd4 / 4) CHECK(golden::kBatch[i] == 0);
  for (uint32_t off : golden::kRelocationOffsets) {
    CHECK(off % 4 == 0 && off / 4 + 1 < golden::kDwords);
    CHECK(golden::kBatch[off / 4 + 1] == 0);   // the high half of each relocated address is 0 before the carry
  }
  // The blend constants of the indirect state (1.0f).
  for (uint32_t off = 0xdc8; off <= 0xdd4; off += 4) CHECK(golden::kBatch[off / 4] == 0x3f800000);
  // Walk the headers: every command's length field lands on the next command, up to MI_BATCH_BUFFER_END.
  uint32_t at = 0, commands = 0;
  while (at < golden::kBatchEndOffset / 4) {
    const uint32_t h = golden::kBatch[at];
    const uint32_t type = h >> 29;
    uint32_t len = 1;
    if (type == 3) {
      // Subtype 1 (PIPELINE_SELECT, 3DSTATE_VF_STATISTICS) are single dwords with no length field.
      const bool single = ((h >> 27) & 3) == 1;
      // 3DSTATE_SO_DECL_LIST (0x7917) has a 9-bit length field, the others 8 bits.
      const uint32_t field = (h >> 16) == 0x7917 ? 0x1FFu : 0xFFu;
      len = single ? 1 : (h & field) + 2;
    } else if (type == 0 && ((h >> 23) & 0x3F) >= 0x10) {
      len = (h & 0xFF) + 2;   // MI commands with a length field
    }
    CHECK(len >= 1);
    at += len;
    ++commands;
  }
  CHECK(at == golden::kBatchEndOffset / 4);
  CHECK(commands + 1 == golden::kCommandCount);
}

}  // namespace

int main() {
  test_registers();
  test_commands();
  test_golden();
  if (g_failed) {
    printf("IntelGen8TablesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen8TablesTest: all passed\n");
  return 0;
}
