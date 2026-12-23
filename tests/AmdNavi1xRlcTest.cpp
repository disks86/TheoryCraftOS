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

// Host test of the Navi 1x RLC (Navi1x.md 7.6) and the clear-state stream (7.6, 7.8 step 3) against a register model: the primitives'
// exact writes and waits, the PSP bring-up (autoload completing late, never, or with the CP busy), direct microcode loading (dword order,
// the version write, a truncated image writing nothing), the backdoor boot checks, the guarded path of a VF, and the clear-state stream
// (headers, every extent with its defaults, the tile steering, SET_BASE, a buffer one word too small).
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGoldenTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRlc.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;
using hardware::amd_core::AmdCorePm4Writer;
using hardware::amd_core::CpGeneration;
using hardware::amd_core::pm4::type3_header;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kBootloadComplete = 1u << 31;

void test_primitives() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kRlcCntl, 1);
  rlc_stop(d.gc);
  CHECK(d.bar.peek(reg::gc::kRlcCntl) == 0);
  d.bar.clear_log();
  const uint64_t before = d.time.total_delay_us();
  rlc_reset(d.gc);
  CHECK(d.bar.writes_to(reg::gc::kGrbmSoftReset) == std::vector<uint64_t>({4, 0}));
  CHECK(d.time.total_delay_us() - before == 100);
  rlc_start(d.gc, false);
  CHECK(d.bar.peek(reg::gc::kRlcPgCntl) == kRlcPgHandshakeDisable && d.bar.peek(reg::gc::kRlcCntl) == 1);
  FakeAmdNavi1xDevice g;
  g.bar.poke(reg::gc::kRlcCntl, 0);
  rlc_start(g.gc, true);
  CHECK(g.bar.peek(reg::gc::kRlcPgCntl) == 0 && g.bar.peek(reg::gc::kRlcCntl) == 1);
  g.bar.poke(reg::gc::kRlcSrmCntl, 0x10);
  rlc_enable_srm(g.gc);
  CHECK(g.bar.peek(reg::gc::kRlcSrmCntl) == 0x13);
  g.bar.poke(reg::gc::kRlcSpmMcCntl, 0xFFF0);
  rlc_set_spm_vmid(g.gc);
  CHECK(g.bar.peek(reg::gc::kRlcSpmMcCntl) == 0xFFFF);
  g.bar.clear_log();
  CHECK(rlc_program_csib(g.gc, 0x0000001234567ABCull, 0x1000) == RlcStatus::kOk);
  CHECK(g.bar.wrote_exactly({{reg::gc::kRlcCsibAddrHi, 0x12}, {reg::gc::kRlcCsibAddrLo, 0x34567ABC}, {reg::gc::kRlcCsibLength, 0x1000}}));
  CHECK(rlc_program_csib(g.gc, 0x1002, 0x1000) == RlcStatus::kBadArgument);
  CHECK(rlc_program_csib(g.gc, 0x1000, 0) == RlcStatus::kBadArgument);
}

void test_psp_bring_up() {
  {  // Autoload completes after 30 us.
    FakeAmdNavi1xDevice d;
    d.time.at(30, [&] { d.bar.poke(reg::gc::kRlcRlcsBootloadStatus, kBootloadComplete); });
    CHECK(rlc_bring_up_psp(d.gc, 0x400000, 0x800) == RlcStatus::kOk);
    CHECK(d.bar.wrote_in_order({{reg::gc::kRlcCsibAddrHi, 0}, {reg::gc::kRlcCsibAddrLo, 0x400000}, {reg::gc::kRlcCsibLength, 0x800},
                                {reg::gc::kRlcSpmMcCntl, kSpmVmid}, {reg::gc::kRlcSrmCntl, 3}}));
  }
  {  // The CP stays busy: no writes, a time-out after 100 ms.
    FakeAmdNavi1xDevice d;
    d.bar.poke(reg::gc::kRlcRlcsBootloadStatus, kBootloadComplete);
    d.bar.poke(reg::gc::kCpStat, 0x80000000u);
    CHECK(rlc_bring_up_psp(d.gc, 0x400000, 0x800) == RlcStatus::kAutoloadTimeout);
    CHECK(d.bar.write_count() == 0 && d.time.total_delay_us() >= kAutoloadTimeoutUs);
  }
  {  // Autoload never completes.
    FakeAmdNavi1xDevice d;
    CHECK(rlc_bring_up_psp(d.gc, 0x400000, 0x800) == RlcStatus::kAutoloadTimeout);
  }
  {  // Dead device.
    FakeAmdNavi1xDevice d;
    d.bar.set_dead(true);
    CHECK(rlc_bring_up_psp(d.gc, 0x400000, 0x800) == RlcStatus::kAutoloadTimeout);
  }
}

void test_direct() {
  FakeAmdNavi1xDevice d;
  d.bar.poke(reg::gc::kRlcCgcgCglsCtrl, 0x3);
  d.bar.poke(reg::gc::kRlcPgCntl, 0x1);
  const uint8_t image[] = {0x11, 0x22, 0x33, 0x44, 0xAA, 0xBB, 0xCC, 0xDD};
  CHECK(rlc_bring_up_direct(d.gc, ConstByteView(image), 0x6A, 0x1000, 0x100, true) == RlcStatus::kOk);
  CHECK(d.bar.writes_to(reg::gc::kRlcGpmUcodeData) == std::vector<uint64_t>({0x44332211u, 0xDDCCBBAAu}));
  CHECK(d.bar.writes_to(reg::gc::kRlcGpmUcodeAddr) == std::vector<uint64_t>({kRlcGpmLoadAddress, 0x6A}));
  CHECK(d.bar.writes_to(reg::gc::kRlcCsibLength).size() == 2);
  CHECK(d.bar.wrote_in_order({{reg::gc::kRlcCsibLength, 0x100}, {reg::gc::kRlcCntl, 0}, {reg::gc::kRlcCgcgCglsCtrl, 0}, {reg::gc::kRlcPgCntl, 0},
                              {reg::gc::kRlcGpmUcodeAddr, kRlcGpmLoadAddress}, {reg::gc::kRlcGpmUcodeAddr, 0x6A}, {reg::gc::kRlcCsibLength, 0x100},
                              {reg::gc::kRlcSpmMcCntl, kSpmVmid}, {reg::gc::kRlcCntl, 1}}));
  // Truncated and empty images write nothing.
  FakeAmdNavi1xDevice t;
  CHECK(rlc_bring_up_direct(t.gc, ConstByteView(image, 7), 1, 0x1000, 0x100, true) == RlcStatus::kBadImage);
  CHECK(rlc_bring_up_direct(t.gc, ConstByteView(), 1, 0x1000, 0x100, true) == RlcStatus::kBadImage);
  CHECK(rlc_bring_up_direct(t.gc, ConstByteView(image), 1, 0x1001, 0x100, true) == RlcStatus::kBadArgument);
  CHECK(t.bar.write_count() == 0);
}

void test_backdoor() {
  {
    FakeAmdNavi1xDevice d;
    d.bar.poke(reg::gc::kRlcCntl, 0);
    d.bar.poke(reg::gc::kRlcHypResetVector, 1);
    d.bar.poke(reg::gc::kRlcRlcsBootloadStatus, kBootloadComplete);
    CHECK(rlc_backdoor_boot(d.gc, 0x0000000200345000ull, 0x9000, 0x1000, 0x100, false) == RlcStatus::kOk);
    CHECK(d.bar.writes_to(reg::gc::kRlcHypBootloadAddrHi) == std::vector<uint64_t>({2}));
    CHECK(d.bar.writes_to(reg::gc::kRlcHypBootloadAddrLo) == std::vector<uint64_t>({0x00345000}));
    CHECK(d.bar.peek(reg::gc::kRlcHypBootloadSize) == 0x9000);
    CHECK(d.bar.peek(reg::gc::kRlcSpmMcCntl) == kSpmVmid && (d.bar.peek(reg::gc::kRlcCntl) & 1) == 1);
  }
  {  // No exit flag, or the RLC running: nothing written.
    FakeAmdNavi1xDevice d;
    d.bar.poke(reg::gc::kRlcCntl, 0);
    d.bar.poke(reg::gc::kRlcHypResetVector, 0x4);   // warm reset exit only
    CHECK(rlc_backdoor_boot(d.gc, 0x1000, 0x100, 0x1000, 0x100, false) == RlcStatus::kNotBootable);
    d.bar.poke(reg::gc::kRlcHypResetVector, 2);
    d.bar.poke(reg::gc::kRlcCntl, 1);
    CHECK(rlc_backdoor_boot(d.gc, 0x1000, 0x100, 0x1000, 0x100, false) == RlcStatus::kNotBootable);
    CHECK(d.bar.write_count() == 0);
    CHECK(rlc_backdoor_boot(d.gc, 0x1000, 0, 0x1000, 0x100, false) == RlcStatus::kBadArgument);
    CHECK(rlc_backdoor_boot(d.gc, 0x1000, 1u << 26, 0x1000, 0x100, false) == RlcStatus::kBadArgument);
  }
}

void test_virtual_function() {
  hardware::amd_core::RlcgRegisters regs;
  regs.scratch0 = 0x100, regs.scratch1 = 0x101, regs.scratch2 = 0x102, regs.scratch3 = 0x103;
  regs.grbm_gfx_index = reg::gc::kGrbmGfxIndex / 4, regs.grbm_gfx_cntl = reg::gc::kGrbmGfxCntl / 4, regs.spare_int = 0x104;
  FakeAmdNavi1xDevice d;
  std::vector<uint32_t> targets;
  d.bar.define(0x101 * 4).on_write([&](uint64_t v) {
    targets.push_back(static_cast<uint32_t>(v) & 0xFFFFF);
    d.bar.poke(0x101 * 4, 0);
  });
  hardware::amd_core::AmdCoreRlcg rlcg(d.mmio, regs);
  AmdNavi1xGc vf(d.mmio, &rlcg);
  CHECK(rlc_program_csib(vf, 0x2000, 0x40) == RlcStatus::kOk);
  CHECK(targets == std::vector<uint32_t>({reg::gc::kRlcCsibAddrHi / 4, reg::gc::kRlcCsibAddrLo / 4, reg::gc::kRlcCsibLength / 4}));
  CHECK(d.bar.writes_to(reg::gc::kRlcCsibLength).empty());
  FakeAmdNavi1xDevice r;
  r.bar.define(0x101 * 4).on_write([&](uint64_t) { r.bar.poke(0x101 * 4, 0x02000000u); });
  hardware::amd_core::AmdCoreRlcg refused(r.mmio, regs);
  AmdNavi1xGc vf2(r.mmio, &refused);
  CHECK(rlc_program_csib(vf2, 0x2000, 0x40) == RlcStatus::kGuardedWriteFailed);
}

void test_clear_state() {
  CHECK(golden::kClearStateRegisters == 921);
  const uint32_t words = clear_state_words(false);
  CHECK(words == 5 + 8 * 2 + 921 + 3 + 2 + 2);
  CHECK(clear_state_words(true) == words + 4);
  std::vector<uint32_t> buffer(words + 4, 0xCDCDCDCDu);
  AmdCorePm4Writer writer(ArrayView<uint32_t>(buffer.data(), buffer.size()), CpGeneration::kGfx10);
  CHECK(write_clear_state(writer, 0x00122000u, true));
  CHECK(writer.written() == words + 4);
  CHECK(buffer[0] == type3_header(0x4A, 0) && buffer[1] == 0x20000000u);
  CHECK(buffer[2] == type3_header(0x28, 1) && buffer[3] == 0x80000000u && buffer[4] == 0x80000000u);
  // Walk the extents: header, start offset, values with the defaults.
  uint32_t at = 5;
  for (const golden::Extent& extent : golden::kExtents) {
    CHECK(buffer[at] == type3_header(0x69, extent.count) && buffer[at + 1] == extent.first_index);
    for (uint32_t i = 0; i < extent.count; ++i) {
      uint32_t wanted = 0;
      CHECK(clear_state_default(extent.first_index + i, &wanted));
      if (buffer[at + 2 + i] != wanted) printf("  context 0x%03X\n", extent.first_index + i);
      CHECK(buffer[at + 2 + i] == wanted);
    }
    at += 2 + extent.count;
  }
  CHECK(buffer[at] == type3_header(0x69, 1) && buffer[at + 1] == 0xD7 && buffer[at + 2] == 0x00122000u);
  CHECK(buffer[at + 3] == type3_header(0x4A, 0) && buffer[at + 4] == 0x30000000u);
  CHECK(buffer[at + 5] == type3_header(0x12, 0) && buffer[at + 6] == 0);
  CHECK(buffer[at + 7] == type3_header(0x11, 2) && buffer[at + 8] == 3 && buffer[at + 9] == 0x8000 && buffer[at + 10] == 0x8000);
  // Some defaults by value.
  uint32_t v = 0;
  CHECK(clear_state_default(0x00D, &v) && v == 0x40004000u);   // PA_SC_SCREEN_SCISSOR_BR
  CHECK(clear_state_default(0x2FA, &v) && v == 0x3F800000u);   // PA_CL_GB_VERT_CLIP_ADJ
  CHECK(clear_state_default(0x001, &v) && v == 0);
  CHECK(!clear_state_default(0x0D7, &v));                      // between extents 0 and 1
  CHECK(!clear_state_default(0x400, &v));
  // One word too small: nothing written, the writer failed.
  std::vector<uint32_t> small(words - 1, 0xCDCDCDCDu);
  AmdCorePm4Writer short_writer(ArrayView<uint32_t>(small.data(), small.size()), CpGeneration::kGfx10);
  CHECK(!write_clear_state(short_writer, 0, false) && !short_writer.ok() && short_writer.written() == 0 && small[0] == 0xCDCDCDCDu);
}

}  // namespace

int main() {
  test_primitives();
  test_psp_bring_up();
  test_direct();
  test_backdoor();
  test_virtual_function();
  test_clear_state();
  if (g_failed != 0) {
    printf("AmdNavi1xRlcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xRlcTest: all passed\n");
  return 0;
}
