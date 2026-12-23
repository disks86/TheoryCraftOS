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

// Host test of the NBIF 6.3.1, HDP 7.0 and PCIE programming of docs/Hardware/AMD/Navi4x.md (sections 4, 6.5, 7.1, 7.2, 14.2, 15.3) against
// the register model, including the registers that lie beyond the register window (NBIO segment 5, PCIE segment 1: RSMU path).
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t s2a(uint32_t enable, uint32_t awid, uint32_t offset, uint32_t size, uint32_t awaddr) {
  return enable | (awid << 1) | (offset << 7) | (size << 17) | (awaddr << 28);
}

void test_doorbell_layout() {
  CHECK(doorbell::byte_offset(doorbell::kIhRing0) == 0x178 * 8 && doorbell::dword_index(doorbell::kSdmaEngine[1]) == 0x214);
  CHECK(doorbell::kMinimumBarBytes == 0x191 * 8);
  CHECK(doorbell::kSdmaEngine[1] - doorbell::kSdmaEngine[0] == 10);   // 20 32-bit slots per engine
}

void test_s2a() {
  FakeNavi4xGpu gpu;
  s2a_program_gfx(gpu.mmio);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kGdcS2a0S2aDoorbellEntry0Ctrl), 0x30000007}, {gpu.at(reg::kGdcS2a0S2aDoorbellEntry3Ctrl), 0x3000000D}}));

  // Read-modify-write: the fence, 64-bit, deduct and drop bits of the old value are kept.
  const uint64_t ih = gpu.at(reg::kGdcS2a0S2aDoorbellEntry1Ctrl);
  const uint32_t kept = (1u << 6) | (1u << 25) | (1u << 26) | (1u << 27);
  gpu.regs.poke(ih, kept | s2a(0, 0x1F, 0x3FF, 0xFF, 0xF));
  CHECK(s2a_program_ih(gpu.mmio, doorbell::kIhRing0) == S2aStatus::kOk);
  CHECK(gpu.regs.peek(ih) == (kept | s2a(1, 0, 0x2F0, 8, 0)));

  CHECK(s2a_program_sdma(gpu.mmio, doorbell::kSdmaEngine[0], 2) == S2aStatus::kOk);
  CHECK(gpu.regs.peek(gpu.at(reg::kGdcS2a0S2aDoorbellEntry2Ctrl)) == s2a(1, 0xE, 0x200, 40, 3));
  CHECK(s2a_program_vcn0(gpu.mmio, 0x188) == S2aStatus::kOk);
  CHECK(gpu.regs.peek(gpu.at(reg::kGdcS2a0S2aDoorbellEntry4Ctrl)) == s2a(1, 4, 0x310, 8, 4));
  CHECK(s2a_program_entry5(gpu.mmio, S2aSecondEngine::kVcn1, 0x18C) == S2aStatus::kOk);
  CHECK(gpu.regs.peek(gpu.at(reg::kGdcS2a0S2aDoorbellEntry5Ctrl)) == s2a(1, 7, 0x318, 8, 7));
  CHECK(s2a_program_entry5(gpu.mmio, S2aSecondEngine::kVpe, doorbell::kVpe) == S2aStatus::kOk);
  CHECK(gpu.regs.peek(gpu.at(reg::kGdcS2a0S2aDoorbellEntry5Ctrl)) == s2a(1, 0xF, 0x320, 8, 0xF));

  // Values that do not fit: nothing written.
  gpu.regs.clear_log();
  CHECK(s2a_program_ih(gpu.mmio, 0x200) == S2aStatus::kBadValue);   // dword index 0x400 > 10 bits
  CHECK(s2a_program_sdma(gpu.mmio, 0x100, 0) == S2aStatus::kBadValue && s2a_program_sdma(gpu.mmio, 0x100, 5) == S2aStatus::kBadValue);
  CHECK(gpu.regs.write_count() == 0);

  // Disable: RANGE_SIZE 0, the enable bit kept.
  s2a_disable(gpu.mmio, S2aEntry::kIh);
  CHECK(gpu.regs.peek(ih) == (kept | s2a(1, 0, 0x2F0, 0, 0)));
  CHECK(s2a_register(S2aEntry::kGfx2).index == reg::kGdcS2a0S2aDoorbellEntry3Ctrl.index);
}

void test_common() {
  FakeNavi4xGpu gpu;
  // The strap is beyond the window: written through the RSMU pair.
  gpu.far_poke(reg::kRccDev0Epf2Strap2, 0xFFFFFFFF);
  clear_no_soft_reset_strap(gpu.mmio);
  CHECK(gpu.far_peek(reg::kRccDev0Epf2Strap2) == (0xFFFFFFFFu & ~(1u << 7)));
  CHECK(gpu.far_writes(reg::kRccDev0Epf2Strap2).size() == 1);

  const HdpRemap hole = hdp_remap(gpu.mmio, 4096, false);
  CHECK(hole.hole && hole.mem_flush_byte == 0x7F000 && hole.reg_flush_byte == 0x7F004);
  program_hdp_remap(gpu.mmio, hole);
  CHECK(gpu.regs.peek(gpu.at(reg::kBifBx0RemapHdpMemFlushCntl)) == 0x7F000 && gpu.regs.peek(gpu.at(reg::kBifBx0RemapHdpRegFlushCntl)) == 0x7F004);
  gpu.regs.clear_log();
  hdp_flush(gpu.mmio, hole);
  CHECK(gpu.regs.wrote_exactly({{0x7F000, 0}}) && gpu.regs.read_count(gpu.at(reg::kRccDev0Epf0RccConfigMemsize)) == 1);

  for (const HdpRemap none : {hdp_remap(gpu.mmio, 16384, false), hdp_remap(gpu.mmio, 4096, true)}) {
    CHECK(!none.hole && none.mem_flush_byte == gpu.at(reg::kBifBxPf0HdpMemCoherencyFlushCntl));
    gpu.regs.clear_log();
    program_hdp_remap(gpu.mmio, none);
    CHECK(gpu.regs.write_count() == 0);
    hdp_flush(gpu.mmio, none);
    CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kBifBxPf0HdpMemCoherencyFlushCntl), 0}}));
  }

  gpu.regs.clear_log();
  set_selfring_aperture(gpu.mmio, true, 0x0000008012340000ull);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kBifBxPf0DoorbellSelfringGpaAperBaseLow), 0x12340000},
                                {gpu.at(reg::kBifBxPf0DoorbellSelfringGpaAperBaseHigh), 0x80},
                                {gpu.at(reg::kBifBxPf0DoorbellSelfringGpaAperCntl), 0x3}}));
  set_selfring_aperture(gpu.mmio, false, 0);
  CHECK(gpu.regs.peek(gpu.at(reg::kBifBxPf0DoorbellSelfringGpaAperCntl)) == 0);

  gpu.regs.poke(gpu.at(reg::kRccDev0Epf0RccConfigMemsize), 16384);
  CHECK(vram_mib(gpu.mmio) == 16384);
}

void test_hdp_power() {
  FakeNavi4xGpu gpu;
  const uint64_t clk = gpu.at(reg::kHdpClkCntl), power = gpu.at(reg::kHdpMemPowerCtrl);
  gpu.regs.poke(clk, 0x5);
  gpu.regs.poke(power, 0x00FF00FF);   // every enable set, hysteresis bits too
  set_hdp_memory_power(gpu.mmio, true);
  const uint32_t override_bit = 1u << 27;
  CHECK(gpu.regs.wrote_exactly({{clk, 0x5u | override_bit}, {power, 0x00F000F0}, {power, 0x00F800F8}, {power, 0x00F900F9}, {clk, 0x5}}));
  gpu.regs.clear_log();
  set_hdp_memory_power(gpu.mmio, false);
  CHECK(gpu.regs.wrote_exactly({{clk, 0x5u | override_bit}, {power, 0x00F000F0}, {clk, 0x5}}));
}

void test_aspm() {
  FakeNavi4xGpu gpu;
  // Every PCIE_LC register is beyond the window (PCIE segment 1 base 0x30000).
  gpu.far_poke(reg::kPcieLcCntl, (0xFu << 8) | (0xFu << 12));
  gpu.far_poke(reg::kPcieLcCntl2, 1u << 21);
  gpu.regs.poke(gpu.at(reg::kRccStrap0RccBifStrap3), 0xFFFFFFFF);
  gpu.regs.poke(gpu.at(reg::kRccStrap0RccBifStrap5), 0x0001FFFF);
  gpu.regs.poke(gpu.at(reg::kRccStrap0RccBifStrap2), 1u << 14);
  CHECK(program_aspm(gpu.mmio, true));
  CHECK(gpu.far_writes(reg::kPcieLcCntl) == std::vector<uint32_t>({1u << 16, 9u << 12}));
  CHECK(gpu.far_peek(reg::kPcieLcCntl7) == (1u << 4));
  CHECK(gpu.far_writes(reg::kPcieLcCntl3) == std::vector<uint32_t>({1u << 23, 0}));
  CHECK(gpu.far_peek(reg::kPcieLcCntl2) == ((1u << 17) | (1u << 18)));
  CHECK(gpu.far_peek(reg::kPcieLcCntl4) == (1u << 4) && gpu.far_peek(reg::kPcieLcRxrecoverRxstandbyCntl) == (1u << 16));
  CHECK(gpu.regs.writes_to(gpu.at(reg::kRccStrap0RccBifStrap3)) == std::vector<uint64_t>({0, 0x00105DE0}));
  CHECK(gpu.regs.writes_to(gpu.at(reg::kRccStrap0RccBifStrap5)) == std::vector<uint64_t>({0x00010000, 0x00010010}));
  CHECK(gpu.regs.peek(gpu.at(reg::kRccEpDev00EpPcieTxLtrCntl)) == 0x35EB && gpu.regs.peek(gpu.at(reg::kRccStrap0RccBifStrap2)) == 0);

  // A second run changes only what steps 1/3 and 11/12 toggle; the rest is skipped as unchanged.
  const uint64_t far_before = gpu.far_write_count();
  gpu.regs.clear_log();
  CHECK(program_aspm(gpu.mmio, true));
  CHECK(gpu.far_write_count() - far_before == 4);   // LC_CNTL twice, LC_CNTL3 twice
  CHECK(gpu.regs.writes_to(gpu.at(reg::kRccEpDev00EpPcieTxLtrCntl)).empty());

  // Without LTR support step 9 is skipped.
  FakeNavi4xGpu no_ltr;
  no_ltr.regs.poke(no_ltr.at(reg::kRccStrap0RccBifStrap2), 1u << 14);
  CHECK(program_aspm(no_ltr.mmio, false));
  CHECK(no_ltr.regs.writes_to(no_ltr.at(reg::kRccEpDev00EpPcieTxLtrCntl)).empty() && no_ltr.regs.peek(no_ltr.at(reg::kRccStrap0RccBifStrap2)) == (1u << 14));

  // Without the PCIE block nothing is written.
  SegmentBases bases = drivertest::fake_navi4x_bases();
  bases.count[static_cast<uint32_t>(reg::Block::kPcie)] = 0;
  FakeNavi4xGpu none(bases);
  CHECK(!program_aspm(none.mmio, true) && none.regs.write_count() == 0);
}

void test_interrupts_and_sos() {
  FakeNavi4xGpu gpu;
  gpu.regs.poke(gpu.at(reg::kBifBx0InterruptCntl), 0xFF);
  CHECK(program_interrupt_control(gpu.mmio, 0x0000001234567800ull));
  CHECK(gpu.regs.peek(gpu.at(reg::kBifBx0InterruptCntl2)) == 0x12345678 && gpu.regs.peek(gpu.at(reg::kBifBx0InterruptCntl)) == 0xF6);
  gpu.regs.clear_log();
  CHECK(!program_interrupt_control(gpu.mmio, 0x1234567801ull) && !program_interrupt_control(gpu.mmio, 1ull << 40));
  CHECK(gpu.regs.write_count() == 0);

  CHECK(!sos_alive(gpu.mmio));
  gpu.regs.poke(gpu.at(reg::kMpaspSmnC2pmsg81), 0x80000001);
  CHECK(sos_alive(gpu.mmio));
  const uint64_t t0 = gpu.time.now_us();
  CHECK(!sos_changed_across_resume(gpu.mmio) && gpu.time.now_us() - t0 == 100'000);
  gpu.regs.define(gpu.at(reg::kMpaspSmnC2pmsg81)).script({5, 6});
  CHECK(sos_changed_across_resume(gpu.mmio));
}

}  // namespace

int main() {
  test_doorbell_layout();
  test_s2a();
  test_common();
  test_hdp_power();
  test_aspm();
  test_interrupts_and_sos();
  if (g_failed) {
    printf("AmdNavi4xNbifTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xNbifTest: all passed\n");
  return 0;
}
