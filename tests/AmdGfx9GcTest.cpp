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

// Host test of the GFX9 graphics-core register layer (docs/Hardware/AMD/Vega.md 6.1-6.4, 7.5-7.7, 11.8, 15.5, 15.6) against
// FakeAmdGfx9Gpu: the SE/SH and queue selections and their restore values, safe-mode nesting and its timeout, the GPU clock capture with
// GFXOFF held off and the Renoir TSC read, RB and CU discovery, SH_MEM per VMID, CP halt words, the RLC stop with a stuck serdes, the
// soft reset, the RLCG path of a virtual function, the GFXOFF exit poll, and several threads selecting at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Gc.hpp"

using namespace hardware::amd_gfx9;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::gc_byte;
namespace gcr = hardware::amd_gfx9::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10) : mmio(gpu.bar, time), gc(mmio, chip, bases(chip)) {}
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdGfx9Gc gc;
};

class CountingGfxoff final : public IGfxoffControl {
 public:
  void disallow_gfxoff() override { ++disallowed; }
  void allow_gfxoff() override { ++allowed; }
  int disallowed = 0, allowed = 0;
};

void test_addressing() {
  Rig rig;
  uint32_t word = 0;
  CHECK(rig.gc.gc_word(gcr::kGrbmGfxIndex, &word));
  CHECK_EQ(word, 0xA000 + 0x2200);
  CHECK(rig.gc.gc_word(gcr::kGrbmCntl, &word));
  CHECK_EQ(word, 0x2000);
  CHECK(!rig.gc.gc_word(hardware::amd_gfx9::reg::Reg{2, 0}, &word));   // no third GC segment on Vega 10
  CHECK_EQ(rig.gc.read(hardware::amd_gfx9::reg::Reg{2, 0}), 0xFFFFFFFFu);
  CHECK_EQ(grbm_gfx_index_value(kBroadcast, kBroadcast, kBroadcast), kGrbmGfxIndexBroadcast);
  CHECK_EQ(grbm_gfx_index_value(3, 1, kBroadcast), 0x40030100u);
  CHECK_EQ(grbm_gfx_index_value(2, 0, 5), 0x00020005u);
  CHECK_EQ(grbm_gfx_cntl_value(1, 2, 3, 0), (1u << 2) | 2u | (3u << 8));
  CHECK_EQ(grbm_gfx_cntl_value(0, 0, 0, 9), 9u << 4);
  // PWR exists on Vega 10 but not on Aldebaran.
  CHECK(rig.gc.pwr_word(hardware::amd_gfx9::reg::pwr::kPwrMiscCntlStatus, &word));
  CHECK_EQ(word, 0x16A00 + 0x183);
  Rig alde(Chip::kAldebaran);
  CHECK(!alde.gc.pwr_word(hardware::amd_gfx9::reg::pwr::kPwrMiscCntlStatus, &word));
}

void test_selections() {
  Rig rig;
  rig.gpu.bar.clear_log();
  {
    AmdGfx9Gc::IndexSelection selection(rig.gc, 1, 0, kBroadcast);
    CHECK_EQ(rig.gpu.grbm_gfx_index(), 0x40010000u);
    selection.select(2, 1, 3);
    CHECK_EQ(rig.gpu.grbm_gfx_index(), 0x00020103u);
  }
  CHECK_EQ(rig.gpu.grbm_gfx_index(), kGrbmGfxIndexBroadcast);
  const uint64_t index = gc_byte(gcr::kGrbmGfxIndex);
  CHECK(rig.gpu.bar.wrote_exactly({{index, 0x40010000u}, {index, 0x00020103u}, {index, 0xE0000000u}}));
  rig.gpu.bar.clear_log();
  {
    AmdGfx9Gc::QueueSelection queue(rig.gc, 1, 0, 2, 0);
  }
  const uint64_t cntl = gc_byte(gcr::kGrbmGfxCntl);
  CHECK(rig.gpu.bar.wrote_exactly({{cntl, grbm_gfx_cntl_value(1, 0, 2, 0)}, {cntl, 0}}));

  // Several threads selecting at once: each sees its own selection for the whole scope, and broadcast is restored at the end.
  std::vector<std::thread> threads;
  int mismatches = 0;
  std::mutex mismatch_mutex;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, &mismatches, &mismatch_mutex, t]() {
      for (int i = 0; i < 200; ++i) {
        AmdGfx9Gc::IndexSelection selection(rig.gc, t, 0, 0);
        if (rig.gpu.grbm_gfx_index() != grbm_gfx_index_value(t, 0, 0)) {
          std::lock_guard<std::mutex> guard(mismatch_mutex);
          ++mismatches;
        }
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
  CHECK_EQ(mismatches, 0);
  CHECK_EQ(rig.gpu.grbm_gfx_index(), kGrbmGfxIndexBroadcast);
}

void test_safe_mode() {
  Rig rig;
  const uint64_t safe = gc_byte(gcr::kRlcSafeMode);
  // RLC not running: nothing is written, but the calls still nest.
  CHECK(rig.gc.enter_safe_mode() == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.writes_to(safe).size(), 0);
  rig.gc.exit_safe_mode();
  CHECK_EQ(rig.gc.safe_mode_depth(), 0);
  // RLC running.
  rig.gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);
  CHECK(rig.gc.enter_safe_mode() == GcStatus::kOk);
  CHECK(rig.gc.enter_safe_mode() == GcStatus::kOk);
  CHECK_EQ(rig.gc.safe_mode_depth(), 2);
  rig.gc.exit_safe_mode();
  CHECK_EQ(rig.gpu.bar.writes_to(safe).size(), 1);   // the inner exit sends nothing
  rig.gc.exit_safe_mode();
  const std::vector<uint64_t> written = rig.gpu.bar.writes_to(safe);
  CHECK(written.size() == 2 && written[0] == 0x3 && written[1] == 0x1);
  rig.gc.exit_safe_mode();   // an unbalanced exit is ignored
  CHECK_EQ(rig.gc.safe_mode_depth(), 0);
  CHECK_EQ(rig.gpu.bar.writes_to(safe).size(), 2);
  // An RLC that never acknowledges: timeout after the usual 100 ms, polled every microsecond, and the call does not count.
  rig.gpu.set_rlc_deaf(true);
  const uint64_t before = rig.time.now_us();
  CHECK(rig.gc.enter_safe_mode() == GcStatus::kTimeout);
  CHECK(rig.time.now_us() - before >= kUsualTimeoutUs);
  CHECK_EQ(rig.gc.safe_mode_depth(), 0);
}

void test_clock() {
  Rig rig;
  CountingGfxoff gfxoff;
  const uint64_t first = rig.gc.gpu_clock_counter(&gfxoff);
  CHECK_EQ(first, 0x100000001ull);
  CHECK_EQ(rig.gc.gpu_clock_counter(nullptr), 0x200000002ull);
  CHECK(gfxoff.disallowed == 1 && gfxoff.allowed == 1);
  CHECK(rig.gpu.bar.wrote_in_order({{gc_byte(gcr::kRlcCaptureGpuClockCount), 1}}));
  // Renoir: SMUIO TSC upper, lower, upper; the upper word changes between the reads, so lower is read again.
  Rig renoir(Chip::kRenoir);
  const uint64_t upper = 4 * (0x16A00 + 0x25);
  const uint64_t lower = 4 * (0x16A00 + 0x26);
  renoir.gpu.bar.define(upper).script({0x7, 0x8});
  renoir.gpu.bar.define(lower).script({0xFFFFFFF0, 0x00000004});
  CountingGfxoff unused;
  CHECK_EQ(renoir.gc.gpu_clock_counter(&unused), 0x800000004ull);
  CHECK_EQ(unused.disallowed, 0);
  renoir.gpu.bar.define(upper).script({0x9, 0x9});
  renoir.gpu.bar.define(lower).script({0x1234});
  CHECK_EQ(renoir.gc.gpu_clock_counter(nullptr), 0x900001234ull);
}

void test_rb_and_cu() {
  Rig rig;
  GcConfig config;
  config.shader_engines = 4;
  config.sh_per_se = 1;
  config.cu_per_sh = 16;
  config.rb_per_se = 4;
  rig.gpu.set_rb_disable(1, 0, 0x00030000);   // SE 1: RBs 0 and 1 disabled
  rig.gpu.set_rb_disable(3, 0, 0x000F0000);   // SE 3: all disabled
  CHECK_EQ(rig.gc.read_active_rb_mask(config), 0x0FCF);
  CHECK_EQ(rig.gpu.grbm_gfx_index(), kGrbmGfxIndexBroadcast);
  Rig compute(Chip::kArcturus);
  CHECK_EQ(compute.gc.read_active_rb_mask(config), 0);   // no graphics pipe
  GcConfig bad = config;
  bad.sh_per_se = 0;
  CHECK_EQ(rig.gc.read_active_rb_mask(bad), 0);

  rig.gpu.set_cu_disable(0, 0, 0xC0000000);   // CUs 14, 15 fused off on SE 0
  const uint32_t user[4] = {0, 0x0001, 0, 0};  // the user disables CU 0 on SE 1
  const CuInfo info = rig.gc.read_cu_info(config, ArrayView<const uint32_t>(user, 4));
  CHECK_EQ(info.bitmap[0][0], 0x3FFF);
  CHECK_EQ(info.bitmap[1][0], 0xFFFE);
  CHECK_EQ(info.bitmap[2][0], 0xFFFF);
  CHECK_EQ(info.active_cus, 14 + 15 + 16 + 16);
  CHECK_EQ(rig.gpu.user_cu_disable(1, 0), 0x00010000u);
  // Always-on: the first 12 active CUs of SE 0 SH 0 and SE 1 SH 0 (discrete, not Vega 12).
  CHECK_EQ(info.ao_cu_mask & 0xFFFF, 0x0FFF);
  CHECK_EQ((info.ao_cu_mask >> 16) & 0xFFFF, 0x1FFE);
  CHECK_EQ(info.always_on_lb_mask, 0x0FFF);
  // Arcturus: 8 SEs x 1 SH; SEs 4-7 land in column 1.
  GcConfig arct = config;
  arct.shader_engines = 8;
  compute.gpu.set_cu_disable(5, 0, 0xFFF00000);
  const CuInfo a = compute.gc.read_cu_info(arct, ArrayView<const uint32_t>());
  CHECK_EQ(a.bitmap[1][1], 0x000F);
  CHECK_EQ(a.bitmap[1][0], 0xFFFF);
  GcConfig too_wide = config;
  too_wide.cu_per_sh = 17;
  CHECK_EQ(rig.gc.read_cu_info(too_wide, ArrayView<const uint32_t>()).active_cus, 0);
}

void test_vmid_apertures() {
  Rig rig;
  CHECK(rig.gc.init_vmid_apertures(true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.sh_mem_config(0), (3u << 3) | (1u << 12));
  CHECK_EQ(rig.gpu.sh_mem_bases(0), 0);
  CHECK_EQ(rig.gpu.sh_mem_config(7), (3u << 3) | (1u << 12));
  CHECK_EQ(rig.gpu.sh_mem_bases(7), 0x20001000u);
  CHECK_EQ(rig.gpu.sh_mem_config(8), (3u << 3) | 1u);
  CHECK_EQ(rig.gpu.sh_mem_bases(8), 0x60006000u);
  CHECK_EQ(rig.gpu.sh_mem_bases(15), 0x60006000u);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmGfxCntl)), 0);
  // GDS for VMID 15: base 0x1300 + 30, GWS 0x1320 + 15, OA 0x1330 + 15, all written 0.
  CHECK_EQ(rig.gpu.bar.writes_to(4 * (0x2000 + 0x1300 + 30)).size(), 1);
  CHECK_EQ(rig.gpu.bar.writes_to(4 * (0x2000 + 0x1330 + 15)).size(), 1);
  CHECK_EQ(rig.gpu.bar.writes_to(4 * (0x2000 + 0x1300)).size(), 0);   // VMID 0 keeps its GDS
  Rig arct(Chip::kArcturus);
  CHECK(arct.gc.init_vmid_apertures(false) == GcStatus::kOk);
  CHECK_EQ(arct.gpu.sh_mem_config(2), 3u << 3);
  CHECK_EQ(arct.gpu.sh_mem_bases(3), 0x60006000u);
}

void test_cp_and_rlc() {
  Rig rig;
  const uint64_t me = gc_byte(gcr::kCpMeCntl);
  const uint64_t mec = gc_byte(gcr::kCpMecCntl);
  const uint64_t delays = rig.time.now_us();
  CHECK(rig.gc.cp_gfx_enable(false) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(me), 0x153F0150u);
  CHECK(rig.time.now_us() - delays >= kCpSettleUs);
  CHECK(rig.gc.cp_gfx_enable(true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(me), 0);
  CHECK(rig.gc.cp_compute_enable(false) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(mec), 0x503F0010u);
  CHECK(rig.gc.cp_compute_enable(true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(mec), 0);

  GcConfig config;
  config.shader_engines = 2;
  config.sh_per_se = 1;
  rig.gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);
  rig.gpu.bar.poke(gc_byte(gcr::kCpIntCntlRing0), 0x003C0000u | 0x00800000u);
  CHECK(rig.gc.rlc_stop(config) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCntl)), 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)), 0x00800000u);   // only the GUI-idle enables cleared
  rig.gpu.set_serdes_busy(1, 0, 0x1);
  CHECK(rig.gc.rlc_stop(config) == GcStatus::kTimeout);
  CHECK_EQ(rig.gpu.grbm_gfx_index(), kGrbmGfxIndexBroadcast);
  rig.gpu.set_serdes_busy(1, 0, 0);
  rig.gpu.bar.poke(gc_byte(gcr::kRlcSerdesNoncuMasterBusy), 0x00010000u);   // GC_MASTER_BUSY stuck
  CHECK(rig.gc.rlc_stop(config) == GcStatus::kTimeout);
  rig.gpu.bar.poke(gc_byte(gcr::kRlcSerdesNoncuMasterBusy), 0x00020000u);   // GC_GFX_MASTER_BUSY is not waited for
  CHECK(rig.gc.rlc_stop(config) == GcStatus::kOk);
  rig.gc.rlc_start(true);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCntl)) & 1, 1);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)) & 0x003C0000u, 0x003C0000u);

  CHECK(rig.gc.program_csb(0x0000001234567890ull, 0x480) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCsibAddrHi)), 0x12);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCsibAddrLo)), 0x34567890);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kRlcCsibLength)), 0x480);
  CHECK(rig.gc.program_csb(0x1002, 0x480) == GcStatus::kBadArgument);
  CHECK(rig.gc.program_csb(0x1000, 0) == GcStatus::kBadArgument);

  CHECK(rig.gc.init_grbm_read_timeout() == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kGrbmCntl)) & 0xFF, 0xFF);
  CHECK_EQ(rig.gc.read_gb_addr_config(), 0x2A114042u);
  Rig v20(Chip::kVega20);
  v20.gpu.bar.poke(gc_byte(gcr::kGbAddrConfig), 0x04080000);
  CHECK_EQ(v20.gc.read_gb_addr_config(), 0x26094042u);
}

void test_soft_reset() {
  Rig rig;
  GcConfig config;
  config.shader_engines = 1;
  config.sh_per_se = 1;
  CHECK_EQ(rig.gc.soft_reset_bits(), 0);
  CHECK_EQ(rig.gc.soft_reset(config), 0);
  CHECK_EQ(rig.gpu.bar.writes_to(gc_byte(gcr::kGrbmSoftReset)).size(), 0);
  rig.gpu.bar.poke(gc_byte(gcr::kGrbmStatus), 1u << 29);   // CP busy only
  CHECK_EQ(rig.gc.soft_reset_bits(), 0x1);
  rig.gpu.bar.poke(gc_byte(gcr::kGrbmStatus), 1u << 25);   // PA busy
  rig.gpu.bar.poke(gc_byte(gcr::kGrbmStatus2), 1u << 24);  // RLC busy
  CHECK_EQ(rig.gc.soft_reset_bits(), 0x10005u);
  CHECK_EQ(rig.gc.soft_reset(config), 0x10005u);
  const std::vector<uint64_t> pulses = rig.gpu.bar.writes_to(gc_byte(gcr::kGrbmSoftReset));
  CHECK(pulses.size() == 2 && pulses[0] == 0x10005u && pulses[1] == 0);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMeCntl)), 0x153F0150u);   // CP halted first
  rig.gpu.bar.clear_log();
  rig.gc.rlc_soft_reset();
  const std::vector<uint64_t> rlc = rig.gpu.bar.writes_to(gc_byte(gcr::kGrbmSoftReset));
  CHECK(rlc.size() == 2 && rlc[0] == 0x4 && rlc[1] == 0);
}

void test_gfxoff_exit() {
  Rig raven(Chip::kRaven);
  const uint64_t pwr = 4 * (0x16A00 + 0x183);
  raven.gpu.bar.define(pwr).script({0x0, 0x2, 0x4});   // in GFXOFF, leaving, on
  CHECK(raven.gc.wait_gfxoff_exit() == GcStatus::kOk);
  raven.gpu.bar.poke(pwr, 0);
  CHECK(raven.gc.wait_gfxoff_exit(5) == GcStatus::kTimeout);
  Rig renoir(Chip::kRenoir);
  const uint64_t misc = 4 * (0x16800 + 0xC8);
  renoir.gpu.bar.poke(misc, 0x6);   // status 3: entering
  const uint64_t before = renoir.time.now_us();
  CHECK(renoir.gc.wait_gfxoff_exit() == GcStatus::kTimeout);
  CHECK(renoir.time.now_us() - before >= 500'000);
  renoir.gpu.bar.poke(misc, 0x4);
  CHECK(renoir.gc.wait_gfxoff_exit() == GcStatus::kOk);
  Rig vega(Chip::kVega20);
  CHECK(vega.gc.wait_gfxoff_exit() == GcStatus::kOk);
}

void test_virtual_function() {
  FakeAmdGfx9Gpu gpu;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
  const Bases b = bases(Chip::kVega10);
  hardware::amd_core::RlcgRegisters regs;
  CHECK(hardware::amd_core::rlcg_registers(hardware::amd_core::IpVersion{9, 0, 1, 0, 0}, ArrayView<const uint32_t>(b.gc, 2), &regs));
  const uint64_t scratch1 = 4ull * regs.scratch1;
  // The RLC handles the request when the spare interrupt is raised: it clears the offset bits of SCRATCH_REG1.
  gpu.bar.define(4ull * regs.spare_int).on_write([&gpu, scratch1](uint64_t) { gpu.bar.poke(scratch1, gpu.bar.peek(scratch1) & ~0xFFFFFull); });
  hardware::amd_core::AmdCoreRlcg rlcg(mmio, regs);
  AmdGfx9Gc gc(mmio, Chip::kVega10, b, &rlcg);
  CHECK(gc.virtual_function());
  CHECK(gc.write_rlc(gcr::kCpMecCntl, 0x50000000u) == GcStatus::kOk);
  CHECK_EQ(gpu.bar.peek(4ull * regs.scratch0), 0x50000000u);
  uint32_t word = 0;
  CHECK(gc.gc_word(gcr::kCpMecCntl, &word));
  CHECK(gpu.bar.wrote_in_order({{4ull * regs.scratch0, 0x50000000u}, {scratch1, word | 0x80000000u}, {4ull * regs.spare_int, 1}}));
  // A refusal (bits 27:24) is reported.
  gpu.bar.define(4ull * regs.spare_int).on_write([&gpu, scratch1](uint64_t) { gpu.bar.poke(scratch1, 0x01000000u); });
  CHECK(gc.write_rlc(gcr::kShMemConfig, 1) == GcStatus::kRlcRefused);
  // A RLC that never answers.
  gpu.bar.define(4ull * regs.spare_int).on_write([](uint64_t) {});
  CHECK(gc.write_rlc(gcr::kShMemConfig, 1) == GcStatus::kTimeout);
}

void test_dead_device() {
  Rig rig;
  rig.gpu.bar.set_dead(true);
  rig.gpu.bar.poke(gc_byte(gcr::kRlcCntl), 1);
  // A dead device reads all-ones: safe mode times out rather than spinning forever.
  CHECK(rig.gc.enter_safe_mode() == GcStatus::kTimeout);
  CHECK_EQ(rig.gc.gpu_clock_counter(nullptr), ~0ull);
  CHECK(rig.gc.soft_reset_bits() != 0);
}

void test_cp_interrupts() {
  Rig rig;
  rig.gpu.bar.poke(gc_byte(gcr::kCpIntCntlRing0), 0x1);
  CHECK(rig.gc.enable_cp_fault_interrupts(true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)), 0x1u | (1u << 22) | (1u << 23) | (1u << 24));
  CHECK(rig.gc.set_cp_interrupt(CpInterrupt::kEndOfPipe, kCpInterruptGraphics, true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)) & (1u << 26), 1u << 26);
  CHECK(rig.gc.enable_cp_fault_interrupts(false) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpIntCntlRing0)), 0x1u | (1u << 26));
  // MEC1 pipes: end of pipe, ECC; privileged instruction only exists on the graphics register.
  CHECK(rig.gc.set_cp_interrupt(CpInterrupt::kEndOfPipe, 2, true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMe1Pipe2IntCntl)), 1u << 26);
  CHECK(rig.gc.set_cp_interrupt(CpInterrupt::kEccError, 3, true) == GcStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(gc_byte(gcr::kCpMe1Pipe3IntCntl)), 1u << 14);
  rig.gpu.bar.clear_log();
  CHECK(rig.gc.set_cp_interrupt(CpInterrupt::kPrivilegedInstruction, 0, true) == GcStatus::kBadArgument);
  CHECK(rig.gc.set_cp_interrupt(CpInterrupt::kEndOfPipe, 4, true) == GcStatus::kBadArgument);
  CHECK(rig.gpu.bar.writes().empty());
  // Compute-only chips have no graphics ring register to program.
  Rig arct(Chip::kArcturus);
  CHECK(arct.gc.enable_cp_fault_interrupts(true) == GcStatus::kOk);
  CHECK(arct.gpu.bar.writes().empty());
  CHECK(arct.gc.set_cp_interrupt(CpInterrupt::kBadOpcode, kCpInterruptGraphics, true) == GcStatus::kBadArgument);
  CHECK(arct.gc.set_cp_interrupt(CpInterrupt::kBadOpcode, 0, true) == GcStatus::kOk);
}

}  // namespace

int main() {
  test_addressing();
  test_selections();
  test_safe_mode();
  test_clock();
  test_rb_and_cu();
  test_vmid_apertures();
  test_cp_and_rlc();
  test_soft_reset();
  test_gfxoff_exit();
  test_virtual_function();
  test_dead_device();
  test_cp_interrupts();
  if (g_failed) {
    printf("AmdGfx9GcTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9GcTest: all passed\n");
  return 0;
}
