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

// The generated tables of the Sandy Bridge unit (generate_tables.py from docs/Hardware/Intel/Gen6SandyBridge*.md): their invariants
// (sorted, unique, consistent lengths) and spot values checked against the document's text.
#include <stdio.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6CommandTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6FormatTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"

using namespace hardware::intel_gen6;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void test_registers() {
  // Sorted by offset, no duplicates, dword aligned.
  const uint32_t n = sizeof(reg::kRegisterInfo) / sizeof(reg::kRegisterInfo[0]);
  CHECK(n > 100);
  for (uint32_t i = 0; i < n; ++i) {
    CHECK((reg::kRegisterInfo[i].offset & 3u) == 0);
    CHECK(reg::kRegisterInfo[i].name && reg::kRegisterInfo[i].name[0]);
    if (i) CHECK(reg::kRegisterInfo[i - 1].offset < reg::kRegisterInfo[i].offset);
  }
  // Section 5 facts.
  CHECK(reg::kRcsBase == 0x2000 && reg::kVcsBase == 0x12000 && reg::kBcsBase == 0x22000);
  CHECK(reg::kRingTail == 0x30 && reg::kRingCtl == 0x3C && reg::kRingMiMode == 0x9C && reg::kRingInstpm == 0xC0);
  CHECK(reg::kRingHwsPga == 0x2080 && reg::kRingPpDirDclv == 0x220 && reg::kRingPpDirBase == 0x228);
  CHECK(reg::kForcewake == 0xA18C && reg::kForcewakeAck == 0x130090 && reg::kGtfifoctl == 0x120008);
  CHECK(reg::kGfxMode == 0x2520 && reg::kArbMode == 0x4030 && reg::kGtMode == 0x20D0 && reg::kCacheMode0 == 0x2120);
  CHECK(reg::kGen6Ucgctl1 == 0x9400 && reg::kGen6Ucgctl2 == 0x9404 && reg::kMchSskpd == 0x145D10);
  CHECK(reg::kTilectl == 0x101000 && reg::kDispArbCtl == 0x45000 && reg::kGamEcochk == 0x4090 && reg::kGacEcoBits == 0x14090);
  CHECK(reg::kGabCtl == 0x24000 && reg::kMadDimmC0 == 0x145004 && reg::kMadDimmC1 == 0x145008);
  CHECK(reg::fence_lo(0) == 0x100000 && reg::fence_hi(0) == 0x100004 && reg::fence_lo(15) == 0x100078);
  CHECK(reg::sema_reg(0) == reg::kSemaReg0);
  // Flags: masked registers (6.4) and the forcewake flag.
  bool saw_gfx_mode = false, saw_fw = false, saw_ps_depth = false;
  for (const reg::RegisterInfo& r : reg::kRegisterInfo) {
    if (r.offset == 0x2520) saw_gfx_mode = r.masked && r.forcewake;
    if (r.offset == 0xA18C) saw_fw = !r.forcewake && r.masked;
    if (r.offset == 0x2350) saw_ps_depth = r.read_only && r.wide;
  }
  CHECK(saw_gfx_mode && saw_fw && saw_ps_depth);
  const uint32_t e = sizeof(reg::kEngineRegisterInfo) / sizeof(reg::kEngineRegisterInfo[0]);
  for (uint32_t i = 1; i < e; ++i) CHECK(reg::kEngineRegisterInfo[i - 1].offset < reg::kEngineRegisterInfo[i].offset);
}

void test_commands() {
  const uint32_t n = sizeof(cmd::kInstructions) / sizeof(cmd::kInstructions[0]);
  CHECK(n >= 90);
  for (uint32_t i = 0; i < n; ++i) {
    const cmd::InstructionInfo& c = cmd::kInstructions[i];
    CHECK(c.name && c.engines != 0 && (c.engines & ~7u) == 0);
    CHECK(c.dwords >= 1);
    // A length field in bits 7:0 (or 5:0) holds dwords - bias; the one-dword MI commands have none.
    const uint32_t type = c.header >> 29;
    if (c.dwords > 1 && !c.variable && (type == 3 || type == 0)) CHECK((c.header & 0xFFu) + c.bias == c.dwords);
    for (uint32_t j = i + 1; j < n; ++j) CHECK(strcmp(c.name, cmd::kInstructions[j].name) != 0);
  }
  // Spot values the document states in prose (10.3, 10.5, 11.9).
  CHECK(cmd::pipe_control::kHeader == 0x7A000003 && cmd::pipe_control::kDwords == 5);
  CHECK(cmd::pipe_control::kCommandStreamerStallEnable.place(1) == (1u << 20));
  CHECK(cmd::pipe_control::kPostSyncOperation.place(cmd::pipe_control::kPostSyncOperation_WriteImmediateData) == (1u << 14));
  CHECK(cmd::pipe_control::kAddress.dword == 2 && cmd::pipe_control::kAddress.shift == 3);
  CHECK(cmd::mi_batch_buffer_start::kHeader == 0x18800000 && cmd::mi_batch_buffer_start::kAddressSpaceIndicator.place(1) == 0x100);
  CHECK(cmd::mi_set_context::kHeader == 0x0C000000 && cmd::mi_set_context::kReservedMustBe1.place(1) == 0x100);
  CHECK(cmd::mi_user_interrupt::kHeader == 0x01000000 && cmd::mi_batch_buffer_end::kHeader == 0x05000000);
  CHECK(cmd::mi_store_register_mem::kHeader == 0x12000001 && cmd::mi_store_register_mem::kUseGlobalGtt.place(1) == (1u << 22));
  CHECK(cmd::mi_flush_dw::kTlbInvalidate.place(1) == (1u << 18) && cmd::mi_flush_dw::kStoreDataIndex.place(1) == (1u << 21));
  CHECK(cmd::mi_load_register_imm::kHeader == 0x11000001);
  CHECK(cmd::x3dprimitive::kHeader == 0x7B000004 && cmd::x3dprimitive::kDwords == 6);
  // Field helpers.
  constexpr cmd::Field f{1, 4, 3};
  CHECK(f.mask() == 0x70 && f.place(5) == 0x50 && f.place(9) == 0x10 && f.take(0xFFFFFFFFu) == 7);
  CHECK(f.fits(7) && !f.fits(8));
  constexpr cmd::Field whole{0, 0, 32};
  CHECK(whole.mask() == 0xFFFFFFFFu && whole.fits(0xFFFFFFFFu) && !whole.fits(0x100000000ull));
}

void test_state() {
  CHECK(state::render_surface_state::kDwords == 6);
  CHECK(state::sampler_border_color_state::kDwords == 12);
  CHECK(state::blend_state_entry::kDwords == 2);
  CHECK(state::interface_descriptor_data::kDwords == 8);
}

void test_formats() {
  const uint32_t n = sizeof(format::kFormats) / sizeof(format::kFormats[0]);
  CHECK(n > 150);
  for (uint32_t i = 0; i < n; ++i) {
    const format::FormatInfo& f = format::kFormats[i];
    CHECK(f.value <= 0x1FF && f.bits_per_block > 0 && f.block_width >= 1 && f.block_height >= 1 && f.name);
    if (i) CHECK(format::kFormats[i - 1].value < f.value);
    // A render target that blends is a render target.
    if (f.caps & format::kAlphaBlend) CHECK((f.caps & format::kRenderTarget) != 0);
  }
  CHECK(format::kR8g8b8a8Unorm == 0x0C7 && format::kB8g8r8a8Unorm == 0x0C0 && format::kBc1Unorm == 0x186);
  bool found = false;
  for (const format::FormatInfo& f : format::kFormats) {
    if (f.value == format::kBc1Unorm) found = f.bits_per_block == 64 && f.block_width == 4 && f.block_height == 4 &&
                                              (f.caps & format::kRenderTarget) == 0 && strcmp(f.name, "BC1_UNORM") == 0;
  }
  CHECK(found);
}

}  // namespace

int main() {
  test_registers();
  test_commands();
  test_state();
  test_formats();
  if (g_failed) {
    printf("IntelGen6TablesTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6TablesTest: all passed\n");
  return 0;
}
