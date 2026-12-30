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

// Host test of the graphics core sequences of docs/Hardware/AMD/Navi4x.md section 7.3 and 7.6 against the register model: the autoload
// wait and its time-outs, golden registers per revision, GB_ADDR_CONFIG, harvesting, RS64 start addresses with the reset pulse, SH_MEM per
// VMID, the RLC steps, the CP doorbell ranges, halts and un-halts and the interrupt enables.
#include <stdio.h>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDoorbell.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGfx.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

void test_autoload() {
  FakeNavi4xGpu gpu;
  gpu.regs.define(gpu.at(reg::kCpStat)).script({0x80000000u, 0});
  gpu.regs.define(gpu.at(reg::kRlcRlcsBootloadStatus)).script({0x3F, 0x8000003Fu});
  CHECK(wait_autoload_complete(gpu.mmio));
  CHECK(gpu.time.total_delay_us() == 2);
  // CP never idles.
  FakeNavi4xGpu busy;
  busy.regs.poke(busy.at(reg::kCpStat), 1);
  CHECK(!wait_autoload_complete(busy.mmio, 500));
  CHECK(busy.regs.read_count(busy.at(reg::kRlcRlcsBootloadStatus)) == 0);
  // Bootload never completes.
  FakeNavi4xGpu never;
  CHECK(!wait_autoload_complete(never.mmio, 500) && never.time.now_us() >= 500);
  // A dead card reads CP_STAT as all ones.
  FakeNavi4xGpu dead;
  dead.regs.set_dead(true);
  CHECK(!wait_autoload_complete(dead.mmio, 100));
}

void test_golden() {
  FakeNavi4xGpu gpu;
  gpu.regs.poke(gpu.at(reg::kDbMemConfig), 0x00000100);
  gpu.regs.poke(gpu.at(reg::kGl2cCtrl5), 0x00000050);
  CHECK(apply_golden(gpu.mmio, GoldenContext{0, false, false}) == 4);
  CHECK(gpu.regs.peek(gpu.at(reg::kDbMemConfig)) == 0x0000810F);
  CHECK(gpu.regs.peek(gpu.at(reg::kCbHwControl1)) == 0x03000000);
  CHECK(gpu.regs.peek(gpu.at(reg::kGl2cCtrl5)) == 0x00000020);
  CHECK(gpu.regs.writes_to(gpu.at(reg::kDbMemConfig)) == std::vector<uint64_t>({0x00008100, 0x0000810F}));

  FakeNavi4xGpu rev1;
  CHECK(apply_golden(rev1.mmio, GoldenContext{1, false, false}) == 1);
  CHECK(rev1.regs.peek(rev1.at(reg::kDbMemConfig)) == 0x8000 && rev1.regs.writes_to(rev1.at(reg::kCbHwControl1)).empty());

  FakeNavi4xGpu vf;
  CHECK(apply_golden(vf.mmio, GoldenContext{0, false, true}) == 0 && vf.regs.write_count() == 0);
  CHECK(apply_golden(vf.mmio, GoldenContext{0, true, false}) == 0 && vf.regs.write_count() == 0);
}

void test_addr_config() {
  const AddrConfig c = decode_addr_config(0x08200545);
  CHECK(c.pipes == 32 && c.pipe_interleave_bytes == 256 && c.max_compressed_frags == 2 && c.packers == 32 && c.rb_per_se == 4);
  // 7.6 read literally: NUM_SHADER_ENGINES = 4, so 16 engines (the captured board has 4; see the open gaps of the status file).
  CHECK(c.shader_engines == 16);
  const AddrConfig zero = decode_addr_config(0);
  CHECK(zero.pipes == 1 && zero.pipe_interleave_bytes == 256 && zero.shader_engines == 1 && zero.rb_per_se == 1);
  const AddrConfig max = decode_addr_config(0xFFFFFFFF);
  CHECK(max.pipes == 128 && max.pipe_interleave_bytes == 256u << 7 && max.shader_engines == 1u << 15 && max.rb_per_se == 8);
}

void test_topology() {
  FakeNavi4xGpu gpu;
  GfxIndex index(gpu.mmio);
  // 4 SEs x 2 SAs, 16 CUs per SA (8 WGPs), 4 RBs per SE. SA 5 (SE 2, SA 1) harvested by the fuse; RB 0 disabled by the user mask;
  // WGP 7 of every array inactive by fuse, WGP 0 of (SE 0, SA 0) by the user mask.
  gpu.regs.poke(gpu.at(reg::kGrbmCcGcSaUnitDisable), (1u << 5) << 8);
  gpu.regs.poke(gpu.at(reg::kGcUserRbBackendDisable), 1u << 4);
  const uint64_t cc_wgp = gpu.at(reg::kCcGcShaderArrayConfig), user_wgp = gpu.at(reg::kGcUserShaderArrayConfig);
  const uint64_t gfx_index = gpu.at(reg::kGrbmGfxIndex);
  gpu.regs.define(cc_wgp).on_read([&](uint64_t) -> uint64_t { return 0x80u << 16; });
  gpu.regs.define(user_wgp).on_read([&](uint64_t) -> uint64_t {
    return gpu.regs.peek(gfx_index) == GfxIndex::value(0, 0, GfxIndex::kBroadcast) ? 1u << 16 : 0;
  });
  Topology t;
  CHECK(read_topology(gpu.mmio, index, TopologyLimits{4, 2, 16, 4}, &t));
  CHECK(t.active_arrays == (0xFFu & ~(1u << 5)));
  // Each array owns 2 RBs: array 5 owns RBs 10-11 (dropped), RB 0 disabled.
  CHECK(t.rb_mask == (0xFFFFu & ~(3u << 10) & ~1u) && t.rb_count == 13);
  CHECK(t.cu_bitmap[0][0] == 0x3FFC && t.cu_bitmap[0][1] == 0x3FFF && t.cu_bitmap[2][1] == 0 && t.cu_bitmap[3][1] == 0x3FFF);
  CHECK(t.cu_count == 14 * 6 + 12);
  CHECK(gpu.regs.peek(gfx_index) == kGfxIndexBroadcast);
  // The harvested array is never selected.
  bool selected_harvested = false;
  for (uint64_t value : gpu.regs.writes_to(gfx_index)) selected_harvested |= value == GfxIndex::value(2, 1, GfxIndex::kBroadcast);
  CHECK(!selected_harvested);

  Topology untouched;
  untouched.cu_count = 99;
  CHECK(!read_topology(gpu.mmio, index, TopologyLimits{9, 2, 16, 4}, &untouched) && untouched.cu_count == 99);
  CHECK(!read_topology(gpu.mmio, index, TopologyLimits{4, 3, 16, 4}, &untouched));
  CHECK(!read_topology(gpu.mmio, index, TopologyLimits{4, 2, 15, 4}, &untouched));
  CHECK(!read_topology(gpu.mmio, index, TopologyLimits{4, 2, 34, 4}, &untouched));
  CHECK(!read_topology(gpu.mmio, index, TopologyLimits{4, 2, 16, 3}, &untouched));
  CHECK(!read_topology(gpu.mmio, index, TopologyLimits{8, 2, 16, 8}, &untouched));   // 64 RBs do not fit the mask
  CHECK(!read_topology(gpu.mmio, index, TopologyLimits{0, 2, 16, 4}, &untouched) && untouched.cu_count == 99);
}

void test_start_addresses() {
  FakeNavi4xGpu gpu;
  GrbmBanks banks(gpu.mmio);
  const uint64_t cntl = gpu.at(reg::kGrbmGfxCntl), lo = gpu.at(reg::kCpPfpPrgrmCntrStart), hi = gpu.at(reg::kCpPfpPrgrmCntrStartHi);
  const uint64_t me_cntl = gpu.at(reg::kCpMeCntl);
  gpu.regs.poke(me_cntl, 0x14000000);   // ME and PFP halted
  program_rs64_start(gpu.mmio, banks, Rs64Engine::kPfp, 0x0000000500003000ull);
  const uint32_t lo_value = (5u << 30) | (0x3000u >> 2), hi_value = 5u >> 2;
  const uint32_t resets = (1u << 18) | (1u << 19);
  CHECK(gpu.regs.wrote_exactly({{cntl, GrbmBanks::value(0, 0, 0, 0)},
                                {cntl, GrbmBanks::value(0, 0, 0, 0)}, {lo, lo_value}, {hi, hi_value},
                                {cntl, GrbmBanks::value(0, 1, 0, 0)}, {lo, lo_value}, {hi, hi_value},
                                {cntl, 0},
                                {me_cntl, 0x14000000u | resets}, {me_cntl, 0x14000000u}}));

  FakeNavi4xGpu mec;
  GrbmBanks mec_banks(mec.mmio);
  program_rs64_start(mec.mmio, mec_banks, Rs64Engine::kMec, 0x3000, 2);
  const uint64_t mec_cntl = mec.at(reg::kCpMecRs64Cntl);
  CHECK(mec.regs.writes_to(mec_cntl) == std::vector<uint64_t>({(1u << 16) | (1u << 17), 0}));
  CHECK(mec.regs.writes_to(mec.at(reg::kCpMecRs64PrgrmCntrStart)) == std::vector<uint64_t>({0xC00, 0xC00}));
  std::vector<uint64_t> selects = mec.regs.writes_to(mec.at(reg::kGrbmGfxCntl));
  CHECK(selects == std::vector<uint64_t>({GrbmBanks::value(1, 0, 0, 0), GrbmBanks::value(1, 0, 0, 0), GrbmBanks::value(1, 1, 0, 0), 0}));

  FakeNavi4xGpu me;
  GrbmBanks me_banks(me.mmio);
  program_rs64_start(me.mmio, me_banks, Rs64Engine::kMe, 0x3000);
  CHECK(me.regs.writes_to(me.at(reg::kCpMeCntl)) == std::vector<uint64_t>({(1u << 20) | (1u << 21), 0}));
  CHECK(me.regs.writes_to(me.at(reg::kCpMePrgrmCntrStart)).size() == 2);
  // Four MEC pipes after a PSP load; more than four is limited to four.
  FakeNavi4xGpu four;
  GrbmBanks four_banks(four.mmio);
  program_rs64_start(four.mmio, four_banks, Rs64Engine::kMec, 0x3000, 9);
  CHECK(four.regs.writes_to(four.at(reg::kCpMecRs64Cntl))[0] == (0xFu << 16));
}

void test_sh_mem() {
  FakeNavi4xGpu gpu;
  GrbmBanks banks(gpu.mmio);
  program_sh_mem(gpu.mmio, banks);
  const uint32_t config = sh_mem_config_value();
  CHECK(config == ((3u << 2) | (3u << 14)));
  const uint64_t cntl = gpu.at(reg::kGrbmGfxCntl), cfg = gpu.at(reg::kShMemConfig), bases = gpu.at(reg::kShMemBases);
  const uint64_t trap = gpu.at(reg::kSpiGdbgPerVmidCntl);
  std::vector<drivertest::RegisterModel::Write> want;
  want.push_back({cntl, 0});
  for (uint32_t vmid = 0; vmid < 16; ++vmid) {
    want.push_back({cntl, GrbmBanks::value(0, 0, 0, vmid)});
    want.push_back({cfg, config});
    if (vmid) want.push_back({bases, 0x20001000});
  }
  uint32_t trap_value = 0;
  for (uint32_t vmid = 8; vmid < 16; ++vmid) {
    want.push_back({cntl, GrbmBanks::value(0, 0, 0, vmid)});
    want.push_back({cfg, config});
    want.push_back({bases, 0x00010002});
    trap_value = 1u << 3;   // (the model keeps one value: SPI_GDBG_PER_VMID_CNTL is banked on hardware)
    want.push_back({trap, trap_value});
  }
  want.push_back({cntl, 0});
  CHECK(gpu.regs.wrote_exactly(want));

  // Without kernel queues every VMID from 1 is a compute VMID; VMID 0 stays the kernel's.
  FakeNavi4xGpu all;
  GrbmBanks all_banks(all.mmio);
  program_sh_mem(all.mmio, all_banks, 0);
  CHECK(all.regs.writes_to(all.at(reg::kSpiGdbgPerVmidCntl)).size() == 15);
}

// 7.3 step 7 constants: READ_TIMEOUT = 0xFF (field write, other bits kept), COUNTER_CONTROL = 1 only with one graphics pipe, no
// GRBM_CNTL write on a virtual function.
void test_gfx_constants() {
  FakeNavi4xGpu gpu;
  const uint64_t grbm = gpu.at(kGrbmCntl), db = gpu.at(kDbRingControl);
  gpu.regs.poke(grbm, 0x80000F18u);
  gpu.regs.poke(db, 0x00000102u);
  program_gfx_constants(gpu.mmio, false, true);
  CHECK(gpu.regs.peek(grbm) == 0x800000FFu);
  CHECK(gpu.regs.peek(db) == 0x00000101u);
  CHECK(gpu.regs.writes_to(grbm).size() == 1 && gpu.regs.writes_to(db).size() == 1);

  FakeNavi4xGpu two;
  program_gfx_constants(two.mmio, false, false);
  CHECK(two.regs.writes_to(two.at(kGrbmCntl)).size() == 1 && two.regs.writes_to(two.at(kDbRingControl)).empty());

  FakeNavi4xGpu vf;
  program_gfx_constants(vf.mmio, true, true);
  CHECK(vf.regs.writes_to(vf.at(kGrbmCntl)).empty() && vf.regs.peek(vf.at(kDbRingControl)) == 1);
}

void test_rlc() {
  FakeNavi4xGpu gpu;
  const uint64_t cntl = gpu.at(reg::kRlcCntl), pg = gpu.at(reg::kRlcPgCntl), cg = gpu.at(reg::kRlcCgcgCglsCtrl);
  gpu.regs.poke(cntl, 0x5);
  gpu.regs.poke(pg, 0xFFFF);
  rlc_prepare(gpu.mmio);
  CHECK(gpu.regs.wrote_exactly({{cntl, 0x4}, {cg, 0}, {pg, 0}}));

  gpu.regs.clear_log();
  CHECK(rlc_program_csib(gpu.mmio, 0x0000123456789AB0ull, 0x400));
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kRlcCsibAddrHi), 0x1234}, {gpu.at(reg::kRlcCsibAddrLo), 0x56789AB0}, {gpu.at(reg::kRlcCsibLength), 0x400}}));
  gpu.regs.clear_log();
  CHECK(!rlc_program_csib(gpu.mmio, 0x1002, 0x400) && !rlc_program_csib(gpu.mmio, 0x1000, 0) && !rlc_program_csib(gpu.mmio, 1ull << 48, 4));
  CHECK(gpu.regs.write_count() == 0);

  rlc_enable_srm(gpu.mmio);
  CHECK(gpu.regs.peek(gpu.at(reg::kRlcSrmCntl)) == 0x3);

  gpu.regs.clear_log();
  const uint64_t t0 = gpu.time.now_us();
  rlc_start(gpu.mmio, false);
  CHECK(gpu.regs.wrote_exactly({{pg, 1u << 23}, {cntl, 0x5}}) && gpu.time.now_us() - t0 == 50);
  gpu.regs.clear_log();
  rlc_start(gpu.mmio, true);
  CHECK(gpu.regs.wrote_exactly({{cntl, 0x5}}));

  gpu.regs.clear_log();
  const uint64_t t1 = gpu.time.now_us();
  rlc_soft_reset(gpu.mmio);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kGrbmSoftReset), 1u << 2}, {gpu.at(reg::kGrbmSoftReset), 0}}) && gpu.time.now_us() - t1 == 100);

  // RLC_CP_SCHEDULERS: 0xE8 for the MES KIQ (me 3, pipe 1, queue 0); bits 31:8 kept.
  CHECK(cp_schedulers_value(0xABCDEF12, 3, 1, 0) == 0xABCDEFE8);
  gpu.regs.poke(gpu.at(reg::kRlcCpSchedulers), 0x11223344);
  set_kiq(gpu.mmio, 1, 0, 0);
  CHECK(gpu.regs.peek(gpu.at(reg::kRlcCpSchedulers)) == 0x112233A0);
}

void test_cp() {
  FakeNavi4xGpu gpu;
  const CpDoorbellRanges r = cp_doorbell_ranges();
  CHECK(r.rb_lower == 0x458 && r.rb_upper == 0x7F8 && r.mec_lower == 0 && r.mec_upper == 0x450);
  program_cp_doorbell_ranges(gpu.mmio);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kCpRbDoorbellRangeLower), 0x458}, {gpu.at(reg::kCpRbDoorbellRangeUpper), 0x7F8},
                                {gpu.at(reg::kCpMecDoorbellRangeLower), 0}, {gpu.at(reg::kCpMecDoorbellRangeUpper), 0x450}}));

  const uint64_t ring0 = gpu.at(reg::kCpIntCntlRing0);
  gpu.regs.poke(ring0, 0xFFFFFFFF);
  set_gui_idle_interrupts(gpu.mmio, false);
  CHECK(gpu.regs.peek(ring0) == (0xFFFFFFFFu & ~(0xFu << 18)));
  set_cp_fault_interrupts(gpu.mmio, false);
  CHECK(gpu.regs.peek(ring0) == (0xFFFFFFFFu & ~(0xFu << 18) & ~((1u << 22) | (1u << 23) | (1u << 24) | (1u << 26))));
  set_cp_fault_interrupts(gpu.mmio, true);
  set_gui_idle_interrupts(gpu.mmio, true);
  CHECK(gpu.regs.peek(ring0) == 0xFFFFFFFFu);

  const uint64_t me = gpu.at(reg::kCpMeCntl);
  gpu.regs.poke(me, 0x14000000 | 0x5);
  gpu.regs.define(gpu.at(reg::kCpStat)).script({1, 1, 0});
  CHECK(gfx_unhalt(gpu.mmio) && gpu.regs.peek(me) == 0x5);
  gfx_halt(gpu.mmio);
  CHECK(gpu.regs.peek(me) == 0x14000005);
  FakeNavi4xGpu stuck;
  stuck.regs.poke(stuck.at(reg::kCpStat), 1);
  CHECK(!gfx_unhalt(stuck.mmio));

  const uint64_t mec = gpu.at(reg::kCpMecRs64Cntl);
  gpu.regs.poke(mec, 0x4000000F | (0xFu << 16) | (1u << 4));
  const uint64_t t0 = gpu.time.now_us();
  mec_unhalt(gpu.mmio);
  CHECK(gpu.regs.peek(mec) == (0xFu | (0xFu << 26)) && gpu.time.now_us() - t0 == 50);
  mec_halt(gpu.mmio);
  CHECK(gpu.regs.peek(mec) == (0xFu | (1u << 4) | (0xFu << 16) | (1u << 30)));

  gpu.regs.clear_log();
  program_cp_constants(gpu.mmio);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(reg::kCpMaxContext), 7}, {gpu.at(reg::kCpDeviceId), 1}}));

  gpu.regs.poke(gpu.at(reg::kCpcPspDebug), 0x1);
  disable_gpa_mode(gpu.mmio);
  CHECK(gpu.regs.peek(gpu.at(reg::kCpcPspDebug)) == 0x9 && gpu.regs.peek(gpu.at(reg::kCpgPspDebug)) == 0x8);
  CHECK(gpu.regs.violations().empty());
}

void test_clock_gating() {
  FakeNavi4xGpu gpu;
  const uint64_t safe = gpu.at(reg::kRlcSafeMode);
  gpu.regs.define(safe).on_write([&](uint64_t value) {
    if (value == 3) gpu.regs.poke_bits(safe, 0, 1);
  });
  RlcSafeMode mode(gpu.mmio);
  const uint64_t ovr = gpu.at(reg::kRlcCgttMgcgOverride), cg = gpu.at(reg::kRlcCgcgCglsCtrl), cg3d = gpu.at(reg::kRlcCgcgCglsCtrl3d);
  gpu.regs.poke(ovr, 0x7FF);
  gpu.regs.poke(cg, 0x80000000u);
  CHECK(set_gfx_clock_gating(gpu.mmio, mode, true));
  CHECK(gpu.regs.peek(ovr) == (0x7FFu & ~kCgOverrideBits) && (0x7FFu & ~kCgOverrideBits) == 0x440);   // MGLS override and perfmon left
  const uint32_t ctrl = (0x36u << 8) | (0xFu << 2) | 0x3u;
  CHECK(gpu.regs.peek(cg) == (0x80000000u | ctrl) && gpu.regs.peek(cg3d) == ctrl);
  CHECK(gpu.regs.peek(gpu.at(reg::kCpRbWptrPollCntl)) == ((0x90u << 16) | 0x100u));
  CHECK(gpu.regs.peek(gpu.at(reg::kCpIntCntl)) == (0xFu << 18));
  CHECK(gpu.regs.peek(gpu.at(reg::kSdma0RlcCgcgCtrl)) == 2 && gpu.regs.peek(gpu.at(reg::kSdma1RlcCgcgCtrl)) == 2);
  // Everything happened inside safe mode: the enter request first, the leave last.
  const auto writes = gpu.regs.writes();
  CHECK(writes.front().offset == safe && writes.front().value == 3 && writes.back().offset == safe && writes.back().value == 1);
  CHECK(mode.depth() == 0);

  CHECK(set_gfx_clock_gating(gpu.mmio, mode, false));
  CHECK(gpu.regs.peek(ovr) == 0x7FF && gpu.regs.peek(cg) == (0x80000000u | (0x36u << 8) | (0xFu << 2)) && (gpu.regs.peek(cg3d) & 3) == 0);

  // Safe mode never acknowledged: nothing but the request is written.
  FakeNavi4xGpu stuck;
  RlcSafeMode never(stuck.mmio);
  CHECK(!set_gfx_clock_gating(stuck.mmio, never, true));
  CHECK(stuck.regs.write_count() == 1 && stuck.regs.writes()[0].offset == stuck.at(reg::kRlcSafeMode));
}

}  // namespace

int main() {
  test_clock_gating();
  test_autoload();
  test_golden();
  test_addr_config();
  test_topology();
  test_start_addresses();
  test_sh_mem();
  test_gfx_constants();
  test_rlc();
  test_cp();
  if (g_failed) {
    printf("AmdNavi4xGfxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xGfxTest: all passed\n");
  return 0;
}
