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

// Host test of the direct firmware load (docs/Hardware/AMD/Navi4x.md 8.3) and the RLC backdoor autoload (8.4) against the register
// model and a CPU-visible video memory: the VRAM writer (padding, truncation, refusals), the PFP/ME/MEC/MES/SDMA register sequences with
// every cache poll timing out in turn, the loaders (image placement, per-pipe data copies, HDP flush, refusals, buffers given back on
// every failure), the TOC parse (truncation and bit flips), the buffer size rule, the copy of every piece with truncation and zero
// padding, the TOC format dword, the boot-loader location and both starts.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "FakeAmdNavi4xVram.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xUcode.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xGpu;
using drivertest::FakeNavi4xVram;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kVramStart = 0x8000000000ull;
constexpr uint64_t kReserved = 0x10000;

MemoryPlan make_plan(uint64_t visible) {
  VramLocation v;
  v.fb_base = kVramStart;
  v.bytes = 16ull << 30;
  MemoryPlan p;
  CHECK(plan_memory(v, IpVersion{12, 0, 1}, 0xC0, visible, kReserved, &p) == MemoryStatus::kOk);
  return p;
}

uint32_t peek32(FakeNavi4xVram& vram, uint64_t offset) {
  const uint64_t pair = vram.peek64(offset & ~7ull);
  return static_cast<uint32_t>((offset & 4) ? pair >> 32 : pair);
}

std::vector<uint8_t> pattern(uint64_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint64_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(seed + i * 7);
  return out;
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

// Whether video memory at `offset` holds `bytes` followed by zeros up to `total`.
bool holds(FakeNavi4xVram& vram, uint64_t offset, const std::vector<uint8_t>& bytes, uint64_t total) {
  for (uint64_t at = 0; at < total; at += 4) {
    uint32_t want = 0;
    for (uint32_t b = 0; b < 4; ++b) {
      if (at + b < bytes.size() && at + b < total) want |= uint32_t{bytes[at + b]} << (8 * b);
    }
    if (peek32(vram, offset + at) != want) return false;
  }
  return true;
}

// The cache operations of 8.3 as the model answers them: PFP/ME invalidate already complete, a prime sets PRIMED, a data or instruction
// invalidate sets its COMPLETE bit, an SDMA prime sets PRIMED and UCODE_INIT_DONE. `broken` names one register whose answer never comes.
void arm_caches(FakeNavi4xGpu& gpu, reg::Reg broken = reg::Reg{reg::Block::kGc, 0, 0}, uint32_t broken_bit = 0) {
  auto is_broken = [&](reg::Reg r, uint32_t bit) { return r.index == broken.index && r.segment == broken.segment && bit == broken_bit; };
  struct Gfx {
    reg::Reg op;
    uint32_t complete, prime, primed;
  };
  const Gfx gfx[2] = {
      {reg::kCpPfpIcOpCntl, reg::kCpPfpIcOpCntl_InvalidateCacheComplete.mask(), reg::kCpPfpIcOpCntl_PrimeIcache.mask(),
       reg::kCpPfpIcOpCntl_IcachePrimed.mask()},
      {reg::kCpMeIcOpCntl, reg::kCpMeIcOpCntl_InvalidateCacheComplete.mask(), reg::kCpMeIcOpCntl_PrimeIcache.mask(),
       reg::kCpMeIcOpCntl_IcachePrimed.mask()},
  };
  for (const Gfx& g : gfx) {
    const uint64_t at = gpu.at(g.op);
    const bool complete = !is_broken(g.op, g.complete), primes = !is_broken(g.op, g.primed);
    const uint32_t prime = g.prime, primed = g.primed;
    gpu.regs.define(at).reset_value(complete ? g.complete : 0).on_write([&gpu, at, prime, primed, primes](uint64_t v) {
      if ((v & prime) && primes) gpu.regs.poke_bits(at, primed);
    });
  }
  struct Invalidate {
    reg::Reg op;
    uint32_t go, done;
  };
  const Invalidate inv[3] = {
      {reg::kCpGfxRs64DcOpCntl, reg::kCpGfxRs64DcOpCntl_InvalidateDcache.mask(), reg::kCpGfxRs64DcOpCntl_InvalidateDcacheComplete.mask()},
      {reg::kCpMecDcOpCntl, reg::kCpMecDcOpCntl_InvalidateDcache.mask(), reg::kCpMecDcOpCntl_InvalidateDcacheComplete.mask()},
      {reg::kCpCpcIcOpCntl, reg::kCpCpcIcOpCntl_InvalidateCache.mask(), reg::kCpCpcIcOpCntl_InvalidateCacheComplete.mask()},
  };
  for (const Invalidate& i : inv) {
    const uint64_t at = gpu.at(i.op);
    const uint32_t go = i.go, done = i.done;
    const bool answers = !is_broken(i.op, i.done);
    gpu.regs.define(at).on_write([&gpu, at, go, done, answers](uint64_t v) {
      if ((v & go) && answers) gpu.regs.poke_bits(at, done);
    });
  }
  for (uint32_t engine = 0; engine < kSdmaEngines; ++engine) {
    const uint64_t op = gpu.at(sdma_reg(reg::kSdma0IcOpCntl, engine)), status = gpu.at(sdma_reg(reg::kSdma0StatusReg, engine));
    const bool primes = !is_broken(sdma_reg(reg::kSdma0IcOpCntl, engine), reg::kSdma0IcOpCntl_IcachePrimed.mask());
    const bool init = !is_broken(sdma_reg(reg::kSdma0StatusReg, engine), reg::kSdma0StatusReg_UcodeInitDone.mask());
    gpu.regs.define(op).on_write([&gpu, op, status, primes, init](uint64_t v) {
      if (!(v & reg::kSdma0IcOpCntl_PrimeIcache.mask())) return;
      if (primes) gpu.regs.poke_bits(op, reg::kSdma0IcOpCntl_IcachePrimed.mask());
      if (init) gpu.regs.poke_bits(status, reg::kSdma0StatusReg_UcodeInitDone.mask());
    });
  }
}

// --- VRAM writer

void test_write_vram() {
  FakeNavi4xVram vram(64 << 10);
  const std::vector<uint8_t> seven = {1, 2, 3, 4, 5, 6, 7};
  CHECK(write_vram(vram, 0x100, view(seven), 16));
  CHECK(peek32(vram, 0x100) == 0x04030201u && peek32(vram, 0x104) == 0x00070605u && peek32(vram, 0x108) == 0 && peek32(vram, 0x10C) == 0);
  CHECK(vram.writes() == 4);
  // Truncated to the size given.
  const std::vector<uint8_t> long_image = pattern(20, 1);
  CHECK(write_vram(vram, 0x200, view(long_image), 8) && holds(vram, 0x200, long_image, 8));
  CHECK(peek32(vram, 0x208) == 0xA5A5A5A5u);   // untouched beyond
  // Refusals write nothing: misaligned offset or size, past the end, an offset beyond the aperture.
  const uint64_t before = vram.writes();
  CHECK(!write_vram(vram, 0x102, view(seven), 8));
  CHECK(!write_vram(vram, 0x100, view(seven), 6));
  CHECK(!write_vram(vram, (64 << 10) - 4, view(seven), 8));
  CHECK(!write_vram(vram, ~0ull & ~3ull, view(seven), 8));
  CHECK(vram.writes() == before);
  // An empty image only zero-fills.
  CHECK(write_vram(vram, 0x300, ConstByteView(), 8) && peek32(vram, 0x300) == 0 && peek32(vram, 0x304) == 0);
  CHECK(vram.violations().empty());
}

void test_sdma_reg() {
  CHECK(sdma_reg(reg::kSdma0StatusReg, 1).index == reg::kSdma1StatusReg.index);
  CHECK(sdma_reg(reg::kSdma0ChickenBits, 1).index == reg::kSdma1ChickenBits.index);
  CHECK(sdma_reg(reg::kSdma0McuCntl, 1).index == 0x588E + 0x20 && sdma_reg(reg::kSdma0McuCntl, 1).segment == 1);
  CHECK(sdma_reg(reg::kSdma0IcCntl, 1).index == 0x5894 + 0x20);
  CHECK(sdma_reg(reg::kSdma0IcBaseLo, 0).index == 0x588F);
  // The hypervisor range ends at 0x589A; a segment 0 register at the same index is not in it.
  CHECK(sdma_reg(reg::Reg{reg::Block::kGc, 1, 0x589A}, 1).index == 0x589A + 0x20);
  CHECK(sdma_reg(reg::Reg{reg::Block::kGc, 1, 0x589B}, 1).index == 0x589B + 0x600);
  CHECK(sdma_reg(reg::Reg{reg::Block::kGc, 1, 0x587F}, 1).index == 0x587F + 0x600);
  CHECK(sdma_reg(reg::Reg{reg::Block::kGc, 0, 0x5880}, 1).index == 0x5880 + 0x600);
}

// --- 8.3 register sequences

void test_pfp_me() {
  for (Rs64Engine engine : {Rs64Engine::kPfp, Rs64Engine::kMe}) {
    const bool pfp = engine == Rs64Engine::kPfp;
    FakeNavi4xGpu gpu;
    GrbmBanks banks(gpu.mmio);
    arm_caches(gpu);
    const uint64_t cntl = gpu.at(reg::kGrbmGfxCntl);
    const uint64_t ic_lo = gpu.at(pfp ? reg::kCpPfpIcBaseLo : reg::kCpMeIcBaseLo), ic_hi = gpu.at(pfp ? reg::kCpPfpIcBaseHi : reg::kCpMeIcBaseHi);
    const uint64_t ic_cntl = gpu.at(pfp ? reg::kCpPfpIcBaseCntl : reg::kCpMeIcBaseCntl), op = gpu.at(pfp ? reg::kCpPfpIcOpCntl : reg::kCpMeIcOpCntl);
    const uint64_t dc_lo = gpu.at(pfp ? reg::kCpGfxRs64DcBase0Lo : reg::kCpGfxRs64DcBase1Lo);
    const uint64_t dc_hi = gpu.at(pfp ? reg::kCpGfxRs64DcBase0Hi : reg::kCpGfxRs64DcBase1Hi);
    const uint64_t dc_cntl = gpu.at(reg::kCpGfxRs64DcBaseCntl), dc_op = gpu.at(reg::kCpGfxRs64DcOpCntl);
    const uint64_t start_lo = gpu.at(pfp ? reg::kCpPfpPrgrmCntrStart : reg::kCpMePrgrmCntrStart);
    // The base control has VMID 3, a cache policy and EXE_DISABLE set, plus a bit outside those fields that must stay.
    gpu.regs.poke(ic_cntl, 0x3u | (1u << 23) | (2u << 24) | (1u << 10));
    gpu.regs.poke(dc_cntl, 0x5u | (1u << 24) | (1u << 8));
    const uint64_t data[2] = {kVramStart + 0x100000, kVramStart + 0x110000};
    CHECK(rs64_gfx_program(gpu.mmio, banks, engine, kVramStart + 0x40000, data, 0x0000000200001000ull) == UcodeStatus::kOk);
    const uint32_t complete = pfp ? reg::kCpPfpIcOpCntl_InvalidateCacheComplete.mask() : reg::kCpMeIcOpCntl_InvalidateCacheComplete.mask();
    const uint32_t prime = pfp ? reg::kCpPfpIcOpCntl_PrimeIcache.mask() : reg::kCpMeIcOpCntl_PrimeIcache.mask();
    const StartAddress start = rs64_start_registers(0x0000000200001000ull);
    CHECK(gpu.regs.wrote_in_order({{ic_lo, 0x00040000}, {ic_hi, 0x80}, {ic_cntl, 1u << 10}, {op, complete | prime},
                                   {cntl, GrbmBanks::value(0, 0, 0, 0)}, {dc_lo, 0x00100000}, {dc_hi, 0x80},
                                   {cntl, GrbmBanks::value(0, 1, 0, 0)}, {dc_lo, 0x00110000}, {dc_hi, 0x80}, {cntl, 0},
                                   {dc_cntl, 1u << 8}, {dc_op, reg::kCpGfxRs64DcOpCntl_InvalidateDcache.mask()},
                                   {start_lo, start.lo_register}, {start_lo, start.lo_register}}));
    // The other engine's data base registers are untouched.
    CHECK(gpu.regs.writes_to(gpu.at(pfp ? reg::kCpGfxRs64DcBase1Lo : reg::kCpGfxRs64DcBase0Lo)).empty());
    CHECK(gpu.regs.writes_to(gpu.at(reg::kCpMeCntl)).size() == 2);   // the reset pulse
  }
  // Each poll timing out in turn: nothing after the poll is written.
  {
    FakeNavi4xGpu gpu;
    GrbmBanks banks(gpu.mmio);
    arm_caches(gpu, reg::kCpPfpIcOpCntl, reg::kCpPfpIcOpCntl_InvalidateCacheComplete.mask());
    const uint64_t data[2] = {0, 0x10000};
    CHECK(rs64_gfx_program(gpu.mmio, banks, Rs64Engine::kPfp, 0, data, 0) == UcodeStatus::kTimeout);
    CHECK(gpu.regs.writes_to(gpu.at(reg::kCpPfpIcOpCntl)).empty() && gpu.regs.writes_to(gpu.at(reg::kGrbmGfxCntl)).empty());
    CHECK(gpu.time.now_us() >= kUcodeCacheTimeoutUs);
  }
  {
    FakeNavi4xGpu gpu;
    GrbmBanks banks(gpu.mmio);
    arm_caches(gpu, reg::kCpMeIcOpCntl, reg::kCpMeIcOpCntl_IcachePrimed.mask());
    const uint64_t data[2] = {0, 0x10000};
    CHECK(rs64_gfx_program(gpu.mmio, banks, Rs64Engine::kMe, 0, data, 0) == UcodeStatus::kTimeout);
    CHECK(gpu.regs.writes_to(gpu.at(reg::kCpGfxRs64DcBase1Lo)).empty());
  }
  {
    FakeNavi4xGpu gpu;
    GrbmBanks banks(gpu.mmio);
    arm_caches(gpu, reg::kCpGfxRs64DcOpCntl, reg::kCpGfxRs64DcOpCntl_InvalidateDcacheComplete.mask());
    const uint64_t data[2] = {0, 0x10000};
    CHECK(rs64_gfx_program(gpu.mmio, banks, Rs64Engine::kPfp, 0, data, 0) == UcodeStatus::kTimeout);
    CHECK(gpu.regs.writes_to(gpu.at(reg::kCpPfpPrgrmCntrStart)).empty());
  }
  // MEC is not a graphics engine.
  {
    FakeNavi4xGpu gpu;
    GrbmBanks banks(gpu.mmio);
    const uint64_t data[2] = {0, 0};
    CHECK(rs64_gfx_program(gpu.mmio, banks, Rs64Engine::kMec, 0, data, 0) == UcodeStatus::kBadImage && gpu.regs.write_count() == 0);
  }
}

void test_mec() {
  FakeNavi4xGpu gpu;
  GrbmBanks banks(gpu.mmio);
  arm_caches(gpu);
  const uint64_t cntl = gpu.at(reg::kGrbmGfxCntl), md_lo = gpu.at(reg::kCpMecMdbaseLo), md_hi = gpu.at(reg::kCpMecMdbaseHi);
  const uint64_t ic_lo = gpu.at(reg::kCpCpcIcBaseLo), ic_hi = gpu.at(reg::kCpCpcIcBaseHi);
  const uint64_t ic_cntl = gpu.at(reg::kCpCpcIcBaseCntl), dc_cntl = gpu.at(reg::kCpMecDcBaseCntl);
  gpu.regs.poke(ic_cntl, 0xFu | (1u << 23) | (3u << 24) | (1u << 5));   // PER_PIPE (bit 5) is kept
  const uint64_t data[4] = {kVramStart + 0x200000, kVramStart + 0x210000, kVramStart + 0x220000, kVramStart + 0x230000};
  CHECK(mec_program(gpu.mmio, banks, kVramStart + 0x1F0000, ArrayView<const uint64_t>(data, 4), 0x2000) == UcodeStatus::kOk);
  std::vector<Write> want = {{ic_cntl, 1u << 5}, {dc_cntl, 0}, {cntl, GrbmBanks::value(1, 0, 0, 0)}};
  for (uint32_t pipe = 0; pipe < 4; ++pipe) {
    want.push_back({cntl, GrbmBanks::value(1, pipe, 0, 0)});
    want.push_back({md_lo, static_cast<uint32_t>(data[pipe])});
    want.push_back({md_hi, 0x80});
    want.push_back({ic_lo, 0x001F0000});
    want.push_back({ic_hi, 0x80});
  }
  want.push_back({cntl, 0});
  want.push_back({gpu.at(reg::kCpMecDcOpCntl), reg::kCpMecDcOpCntl_InvalidateDcache.mask()});
  want.push_back({gpu.at(reg::kCpCpcIcOpCntl), reg::kCpCpcIcOpCntl_InvalidateCache.mask()});
  CHECK(gpu.regs.wrote_in_order(want));
  CHECK(gpu.regs.writes_to(gpu.at(reg::kCpMecRs64PrgrmCntrStart)).size() == 4);
  CHECK(gpu.regs.writes_to(gpu.at(reg::kCpMecRs64Cntl))[0] == (0xFu << 16));

  // Two pipes after a backdoor load: two start writes, resets of pipes 0 and 1.
  FakeNavi4xGpu two;
  GrbmBanks two_banks(two.mmio);
  arm_caches(two);
  CHECK(mec_program(two.mmio, two_banks, 0, ArrayView<const uint64_t>(data, 2), 0) == UcodeStatus::kOk);
  CHECK(two.regs.writes_to(two.at(reg::kCpMecMdbaseLo)).size() == 2 && two.regs.writes_to(two.at(reg::kCpMecRs64Cntl))[0] == (3u << 16));
  // No pipes or more than four: refused, nothing written.
  const uint64_t five[5] = {};
  FakeNavi4xGpu bad;
  GrbmBanks bad_banks(bad.mmio);
  CHECK(mec_program(bad.mmio, bad_banks, 0, ArrayView<const uint64_t>(five, 5), 0) == UcodeStatus::kBadImage);
  CHECK(mec_program(bad.mmio, bad_banks, 0, ArrayView<const uint64_t>(), 0) == UcodeStatus::kBadImage && bad.regs.write_count() == 0);
  // The data invalidate, then the instruction invalidate, never completing.
  for (int which = 0; which < 2; ++which) {
    FakeNavi4xGpu stuck;
    GrbmBanks stuck_banks(stuck.mmio);
    if (which == 0) {
      arm_caches(stuck, reg::kCpMecDcOpCntl, reg::kCpMecDcOpCntl_InvalidateDcacheComplete.mask());
    } else {
      arm_caches(stuck, reg::kCpCpcIcOpCntl, reg::kCpCpcIcOpCntl_InvalidateCacheComplete.mask());
    }
    CHECK(mec_program(stuck.mmio, stuck_banks, 0, ArrayView<const uint64_t>(data, 4), 0) == UcodeStatus::kTimeout);
    CHECK(stuck.regs.writes_to(stuck.at(reg::kCpMecRs64PrgrmCntrStart)).empty());
    CHECK(stuck.regs.writes_to(stuck.at(reg::kCpCpcIcOpCntl)).size() == (which == 0 ? 0u : 1u));
  }
}

void test_mes() {
  FakeNavi4xGpu gpu;
  GrbmBanks banks(gpu.mmio);
  const uint64_t mes_cntl = gpu.at(reg::kCpMesCntl);
  gpu.regs.poke(mes_cntl, (1u << 26) | (1u << 27) | 0x3u);   // both pipes active, spare low bits kept
  mes_halt(gpu.mmio);
  CHECK(gpu.regs.writes_to(mes_cntl) == std::vector<uint64_t>({0x3u | (1u << 4) | (1u << 16) | (1u << 17) | (1u << 30)}));
  gpu.regs.clear_log();
  mes_program_pipe(gpu.mmio, banks, 1, kVramStart + 0x5000, kVramStart + 0x60000);
  const uint64_t cntl = gpu.at(reg::kGrbmGfxCntl);
  CHECK(gpu.regs.wrote_exactly({{cntl, GrbmBanks::value(3, 1, 0, 0)},
                                {gpu.at(reg::kCpMesIcBaseCntl), 0},
                                {gpu.at(reg::kCpMesIcBaseLo), 0x5000},
                                {gpu.at(reg::kCpMesIcBaseHi), 0x80},
                                {gpu.at(reg::kCpMesMiboundLo), 0x1FFFFF},
                                {gpu.at(reg::kCpMesMdbaseLo), 0x60000},
                                {gpu.at(reg::kCpMesMdbaseHi), 0x80},
                                {gpu.at(reg::kCpMesMdboundLo), 0x7FFFF},
                                {cntl, 0}}));
  gpu.regs.clear_log();
  const uint64_t op = gpu.at(reg::kCpMesIcOpCntl);
  gpu.regs.poke(op, reg::kCpMesIcOpCntl_PrimeIcache.mask() | (1u << 8));
  mes_prime_icache(gpu.mmio);
  CHECK(gpu.regs.writes_to(op) == std::vector<uint64_t>({(1u << 8) | 1u, (1u << 8) | 1u | (1u << 4)}));
}

void test_sdma() {
  FakeNavi4xGpu gpu;
  arm_caches(gpu);
  const reg::Reg ic_cntl = sdma_reg(reg::kSdma0IcCntl, 1);
  gpu.regs.poke(gpu.at(ic_cntl), (2u << 2) | 1u);   // GPA 2, CID_SEL kept
  CHECK(sdma_program(gpu.mmio, 1, kVramStart + 0x7000) == UcodeStatus::kOk);
  CHECK(gpu.regs.wrote_exactly({{gpu.at(ic_cntl), 1u},
                                {gpu.at(sdma_reg(reg::kSdma0IcBaseLo, 1)), 0x7000},
                                {gpu.at(sdma_reg(reg::kSdma0IcBaseHi, 1)), 0x80},
                                {gpu.at(sdma_reg(reg::kSdma0IcOpCntl, 1)), reg::kSdma0IcOpCntl_PrimeIcache.mask()}}));
  CHECK(gpu.regs.writes_to(gpu.at(reg::kSdma0IcBaseLo)).empty());   // engine 0 untouched
  CHECK(sdma_program(gpu.mmio, 2, 0) == UcodeStatus::kBadImage);
  // Halt and un-halt keep the other bits.
  gpu.regs.poke(gpu.at(sdma_reg(reg::kSdma0McuCntl, 1)), 1u << 1);
  sdma_set_halt(gpu.mmio, 1, true);
  CHECK(gpu.regs.peek(gpu.at(sdma_reg(reg::kSdma0McuCntl, 1))) == 3u);
  sdma_set_halt(gpu.mmio, 1, false);
  CHECK(gpu.regs.peek(gpu.at(sdma_reg(reg::kSdma0McuCntl, 1))) == 2u);
  // PRIMED without UCODE_INIT_DONE, and the reverse: both time out.
  {
    FakeNavi4xGpu stuck;
    arm_caches(stuck, sdma_reg(reg::kSdma0StatusReg, 0), reg::kSdma0StatusReg_UcodeInitDone.mask());
    CHECK(sdma_program(stuck.mmio, 0, 0) == UcodeStatus::kTimeout && stuck.time.now_us() >= kUcodeCacheTimeoutUs);
  }
  {
    FakeNavi4xGpu stuck;
    arm_caches(stuck, sdma_reg(reg::kSdma0IcOpCntl, 0), reg::kSdma0IcOpCntl_IcachePrimed.mask());
    CHECK(sdma_program(stuck.mmio, 0, 0) == UcodeStatus::kTimeout);
  }
}

// --- 8.3 loaders

struct Rig {
  static constexpr uint64_t kAperture = 32ull << 20;
  FakeNavi4xGpu gpu;
  GrbmBanks banks{gpu.mmio};
  FakeNavi4xVram aperture;
  MemoryPlan plan;
  AmdNavi4xVram vram;
  HdpRemap hdp;
  UcodeContext context;
  explicit Rig(uint64_t aperture_bytes = kAperture, uint64_t visible = kAperture)
      : aperture(aperture_bytes), plan(make_plan(visible)), hdp(hdp_remap(gpu.mmio, 4096, false)),
        context{gpu.mmio, banks, vram, aperture, plan, hdp} {
    CHECK(vram.reset(plan));
    arm_caches(gpu);
  }
  bool flushed() { return !gpu.regs.writes_to(hdp.mem_flush_byte).empty(); }
  // The first free offset for `alignment`: what an allocation after release() gets again.
  uint64_t probe(uint64_t alignment) {
    const Optional<uint64_t> at = vram.allocate(kGpuPageBytes, alignment);
    CHECK(at.has_value());
    if (at.has_value()) (void)vram.release(at.value());
    return at.has_value() ? at.value() : 0;
  }
};

Rs64Image rs64(const std::vector<uint8_t>& code, const std::vector<uint8_t>& data, uint64_t start) {
  Rs64Image image;
  image.code = view(code);
  image.data = view(data);
  image.start_address = start;
  return image;
}

void test_load_cp() {
  Rig rig;
  const std::vector<uint8_t> pfp_code = pattern(0x1234, 1), pfp_data = pattern(0x10004, 2);   // data just over 64 KiB: a 128 KiB stride
  const std::vector<uint8_t> me_code = pattern(0x800, 3), me_data = pattern(0x40, 4);
  const std::vector<uint8_t> mec_code = pattern(0x2000, 5), mec_data = pattern(0x100, 6);
  const Rs64Image pfp = rs64(pfp_code, pfp_data, 0x1000), me = rs64(me_code, me_data, 0x2000), mec = rs64(mec_code, mec_data, 0x3000);
  AmdNavi4xDirectLoad load;
  CHECK(load.load_cp(rig.context, pfp, me, mec, 4) == UcodeStatus::kOk);
  CHECK(load.cp().count() == 6);
  const AmdNavi4xFirmwareVram::Buffer& pc = load.cp().buffer(0);
  const AmdNavi4xFirmwareVram::Buffer& pd = load.cp().buffer(1);
  CHECK(pc.offset % kUcodeLargeAlignment == 0 && pd.offset % kUcodeLargeAlignment == 0 && pd.bytes == 2 * 0x20000);
  CHECK(holds(rig.aperture, pc.offset, pfp_code, pc.bytes));
  CHECK(holds(rig.aperture, pd.offset, pfp_data, 0x20000) && holds(rig.aperture, pd.offset + 0x20000, pfp_data, 0x20000));
  const AmdNavi4xFirmwareVram::Buffer& md = load.cp().buffer(5);
  CHECK(md.bytes == 4 * kUcodeLargeAlignment);
  for (uint32_t pipe = 0; pipe < 4; ++pipe) CHECK(holds(rig.aperture, md.offset + pipe * kUcodeLargeAlignment, mec_data, 0x100));
  CHECK(rig.flushed());
  // The registers carry the buffers' GPU addresses: PFP's pipe 1 data is one stride above pipe 0.
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kCpPfpIcBaseLo)) == std::vector<uint64_t>({static_cast<uint32_t>(pc.gpu_address)}));
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kCpGfxRs64DcBase0Lo)) ==
        std::vector<uint64_t>({static_cast<uint32_t>(pd.gpu_address), static_cast<uint32_t>(pd.gpu_address + 0x20000)}));
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kCpMecMdbaseLo)).size() == 4);
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kCpMePrgrmCntrStart))[0] == rs64_start_registers(0x2000).lo_register);
  // A second load while loaded is refused; release gives every buffer back.
  CHECK(load.load_cp(rig.context, pfp, me, mec, 4) == UcodeStatus::kNotReady);
  const uint64_t first = pc.offset;
  load.release(rig.vram);
  CHECK(load.cp().count() == 0 && rig.probe(kUcodeLargeAlignment) == first);
  CHECK(rig.aperture.violations().empty() && rig.gpu.regs.violations().empty());

  // Bad images: no code, no data, bad pipe count. Nothing allocated or written.
  const Rs64Image empty_data = rs64(pfp_code, {}, 0);
  const uint64_t writes = rig.aperture.writes();
  CHECK(load.load_cp(rig.context, pfp, empty_data, mec, 4) == UcodeStatus::kBadImage);
  CHECK(load.load_cp(rig.context, pfp, me, mec, 0) == UcodeStatus::kBadImage);
  CHECK(load.load_cp(rig.context, pfp, me, mec, 5) == UcodeStatus::kBadImage);
  CHECK(rig.aperture.writes() == writes && load.cp().count() == 0);

  // A cache time-out in the MEC step (after PFP and ME succeeded): every buffer is given back.
  {
    Rig stuck;
    arm_caches(stuck.gpu, reg::kCpCpcIcOpCntl, reg::kCpCpcIcOpCntl_InvalidateCacheComplete.mask());
    const uint64_t free_at = stuck.probe(kUcodeLargeAlignment);
    AmdNavi4xDirectLoad l;
    CHECK(l.load_cp(stuck.context, pfp, me, mec, 4) == UcodeStatus::kTimeout);
    CHECK(l.cp().count() == 0 && stuck.probe(kUcodeLargeAlignment) == free_at);
  }
  // Video memory the CPU cannot reach: the aperture is smaller than the plan says.
  {
    Rig small(0x40000, Rig::kAperture);
    AmdNavi4xDirectLoad l;
    CHECK(l.load_cp(small.context, pfp, me, mec, 4) == UcodeStatus::kNoRoom);
    CHECK(l.cp().count() == 0 && small.probe(kUcodeLargeAlignment) == kReserved);
    CHECK(small.gpu.regs.writes_to(small.gpu.at(reg::kCpPfpIcBaseLo)).empty());
  }
}

void test_load_mes_sdma() {
  Rig rig;
  const std::vector<uint8_t> code0 = pattern(0x1800, 7), data0 = pattern(0x300, 8), code1 = pattern(0x900, 9), data1 = pattern(0x20, 10);
  MesImage p0, p1;
  p0.code = view(code0);
  p0.data = view(data0);
  p1.code = view(code1);
  p1.data = view(data1);
  AmdNavi4xDirectLoad load;
  CHECK(load.load_mes(rig.context, p0, p1) == UcodeStatus::kOk && load.mes().count() == 4);
  const AmdNavi4xFirmwareVram::Buffer& c0 = load.mes().buffer(0);
  const AmdNavi4xFirmwareVram::Buffer& d0 = load.mes().buffer(1);
  const AmdNavi4xFirmwareVram::Buffer& c1 = load.mes().buffer(2);
  CHECK(c0.bytes == 0x2000 && c0.offset % kGpuPageBytes == 0 && d0.offset % kUcodeLargeAlignment == 0);
  CHECK(holds(rig.aperture, c0.offset, code0, c0.bytes) && holds(rig.aperture, d0.offset, data0, d0.bytes) &&
        holds(rig.aperture, c1.offset, code1, c1.bytes));
  // MES halted first, the HDP flush after the images, both pipes, then the icache.
  const uint64_t cntl = rig.gpu.at(reg::kGrbmGfxCntl);
  CHECK(rig.gpu.regs.wrote_in_order({{rig.gpu.at(reg::kCpMesCntl), (1u << 4) | (3u << 16) | (1u << 30)},
                                     {rig.hdp.mem_flush_byte, 0},
                                     {cntl, GrbmBanks::value(3, 0, 0, 0)},
                                     {rig.gpu.at(reg::kCpMesIcBaseLo), static_cast<uint32_t>(c0.gpu_address)},
                                     {cntl, GrbmBanks::value(3, 1, 0, 0)},
                                     {rig.gpu.at(reg::kCpMesIcBaseLo), static_cast<uint32_t>(c1.gpu_address)},
                                     {rig.gpu.at(reg::kCpMesIcOpCntl), 1u}}));
  CHECK(load.load_mes(rig.context, p0, p1) == UcodeStatus::kNotReady);
  MesImage empty;
  AmdNavi4xDirectLoad other;
  CHECK(other.load_mes(rig.context, p0, empty) == UcodeStatus::kBadImage && other.mes().count() == 0);

  const std::vector<uint8_t> sdma_code = pattern(0x3001, 11);   // not a whole number of dwords
  SdmaImage sdma;
  sdma.code = view(sdma_code);
  CHECK(load.load_sdma(rig.context, sdma) == UcodeStatus::kOk && load.sdma().count() == 1);
  const AmdNavi4xFirmwareVram::Buffer& s = load.sdma().buffer(0);
  CHECK(s.bytes == 0x4000 && holds(rig.aperture, s.offset, sdma_code, s.bytes));
  for (uint32_t engine = 0; engine < kSdmaEngines; ++engine) {
    CHECK((rig.gpu.regs.peek(rig.gpu.at(sdma_reg(reg::kSdma0McuCntl, engine))) & 1u) == 1u);   // left halted
    CHECK(rig.gpu.regs.writes_to(rig.gpu.at(sdma_reg(reg::kSdma0IcBaseLo, engine))) ==
          std::vector<uint64_t>({static_cast<uint32_t>(s.gpu_address)}));
  }
  CHECK(load.load_sdma(rig.context, sdma) == UcodeStatus::kNotReady);
  load.release(rig.vram);
  CHECK(load.mes().count() == 0 && load.sdma().count() == 0);
  // Engine 1 never initialises: the buffer is given back.
  {
    Rig stuck;
    arm_caches(stuck.gpu, sdma_reg(reg::kSdma0StatusReg, 1), reg::kSdma0StatusReg_UcodeInitDone.mask());
    AmdNavi4xDirectLoad l;
    CHECK(l.load_sdma(stuck.context, sdma) == UcodeStatus::kTimeout && l.sdma().count() == 0);
    CHECK(stuck.probe(kGpuPageBytes) == kReserved);
    SdmaImage none;
    CHECK(l.load_sdma(stuck.context, none) == UcodeStatus::kBadImage);
  }
  // A full video memory.
  {
    Rig full;
    CHECK(full.vram.allocate(full.plan.gart_table_offset - kReserved, kGpuPageBytes).has_value());
    const uint64_t above = full.plan.gart_table_offset + full.plan.gart_table_bytes;
    CHECK(full.vram.allocate(full.plan.vram.bytes - above, kGpuPageBytes).has_value());
    AmdNavi4xDirectLoad l;
    CHECK(l.load_mes(full.context, p0, p1) == UcodeStatus::kNoRoom && l.load_sdma(full.context, sdma) == UcodeStatus::kNoRoom);
    CHECK(full.aperture.writes() == 0);
  }
}

// --- 8.4 autoload

struct TocEntry {
  uint32_t id, offset_units, size_units;
  bool x16;
};

// A TOC file: the common header (version 1.0) and the entries (two dwords each), then a terminating entry of id 0.
std::vector<uint8_t> toc_file(const std::vector<TocEntry>& entries, uint16_t major = 1) {
  std::vector<uint8_t> payload;
  auto le32 = [](std::vector<uint8_t>& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  for (const TocEntry& e : entries) {
    le32(payload, (e.id << 25) | (e.offset_units & 0x1FFFFFF));
    le32(payload, (e.size_units << 14) | (e.x16 ? 1u << 12 : 0u) | (2u << 3));
  }
  le32(payload, 0);
  le32(payload, 0);
  std::vector<uint8_t> file;
  const uint32_t total = 32 + static_cast<uint32_t>(payload.size());
  le32(file, total);
  le32(file, 32);
  le32(file, major | (0u << 16));
  le32(file, 0);
  le32(file, 0x77);
  le32(file, static_cast<uint32_t>(payload.size()));
  le32(file, 32);
  le32(file, 0);
  file.insert(file.end(), payload.begin(), payload.end());
  return file;
}

// Offsets in units of 32 bytes, sizes in dwords.
std::vector<TocEntry> standard_entries() {
  using namespace autoload_id;
  return {
      {kRlcGUcode, 0x0000, 0x400, false},       // 4 KiB at 0
      {kRlcToc, 0x0100, 0x40, false},           // 256 bytes at 8 KiB
      {kRlcgScratch, 0x0200, 0x40, false},
      {kRlcSrmAram, 0x0300, 0x40, false},
      {kRlx6Ucode, 0x0400, 0x40, false},
      {kRlx6DramBoot, 0x0500, 0x40, false},
      {kSdmaUcodeTh0, 0x0600, 0x10, false},     // 64 bytes: the SDMA image is longer and is truncated
      {kRs64Pfp, 0x0800, 0x1, true},            // 4 KiB through the x16 bit
      {kRs64PfpP0Stack, 0x1000, 0x40, false},
      {kRs64PfpP1Stack, 0x1100, 0x40, false},
      {kRs64Mec, 0x1200, 0x100, false},
      {kRs64MecP0Stack + 3, 0x1300, 0x40, false},
      {kRs64MesP0, 0x1400, 0x100, false},
      {kRs64MesP0Stack, 0x1500, 0x40, false},
  };
}

void test_toc_parse() {
  const std::vector<uint8_t> file = toc_file(standard_entries());
  hardware::amd_fw::AutoloadToc toc;
  ConstByteView payload;
  CHECK(parse_navi4x_toc(view(file), &toc, &payload) == UcodeStatus::kOk);
  CHECK(payload.size() == file.size() - 32);
  CHECK(toc.entry_count == 14);
  CHECK(toc.entries[autoload_id::kRlcGUcode].offset == 0 && toc.entries[autoload_id::kRlcGUcode].bytes == 4096);
  CHECK(toc.entries[autoload_id::kRlcToc].offset == 0x100 * 32 && toc.entries[autoload_id::kRlcToc].bytes == 256);
  CHECK(toc.entries[autoload_id::kRs64Pfp].bytes == 4096);   // size x 1024 x 4
  CHECK(!toc.entries[autoload_id::kRs64Me].present);

  // Refusals: header version 2, a file size that does not match, entries cut in the middle, no RLC_TOC, no RLC_G_UCODE, an RLC_TOC too
  // small for the format dword.
  CHECK(parse_navi4x_toc(view(toc_file(standard_entries(), 2)), &toc, &payload) == UcodeStatus::kBadToc);
  std::vector<uint8_t> cut = file;
  cut.pop_back();
  CHECK(parse_navi4x_toc(view(cut), &toc, &payload) == UcodeStatus::kBadToc);
  std::vector<uint8_t> odd = file;
  odd[20] = static_cast<uint8_t>(odd[20] - 4);   // payload size 4 short of the last entry: an entry cut in half
  odd.resize(odd.size() - 4);
  odd[0] = static_cast<uint8_t>(odd[0] - 4);
  CHECK(parse_navi4x_toc(view(odd), &toc, &payload) == UcodeStatus::kBadToc);
  std::vector<TocEntry> no_toc = standard_entries();
  no_toc.erase(no_toc.begin() + 1);
  CHECK(parse_navi4x_toc(view(toc_file(no_toc)), &toc, &payload) == UcodeStatus::kBadToc);
  std::vector<TocEntry> no_rlc = standard_entries();
  no_rlc.erase(no_rlc.begin());
  CHECK(parse_navi4x_toc(view(toc_file(no_rlc)), &toc, &payload) == UcodeStatus::kBadToc);
  std::vector<TocEntry> tiny = standard_entries();
  tiny[1].size_units = 1;
  CHECK(parse_navi4x_toc(view(toc_file(tiny)), &toc, &payload) == UcodeStatus::kBadToc);

  // Every truncation and every single-bit flip: no crash, and a success only with both required entries.
  for (uint64_t n = 0; n < file.size(); ++n) {
    std::vector<uint8_t> part(file.begin(), file.begin() + static_cast<long>(n));
    CHECK(parse_navi4x_toc(view(part), &toc, &payload) == UcodeStatus::kBadToc);
  }
  for (uint64_t bit = 0; bit < file.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = file;
    flipped[bit / 8] = static_cast<uint8_t>(flipped[bit / 8] ^ (1u << (bit % 8)));
    hardware::amd_fw::AutoloadToc t;
    ConstByteView p;
    if (parse_navi4x_toc(view(flipped), &t, &p) == UcodeStatus::kOk) {
      CHECK(t.entries[autoload_id::kRlcGUcode].present && t.entries[autoload_id::kRlcToc].bytes >= 8);
      CHECK(autoload_buffer_bytes(t) >= hardware::amd_fw::kAutoloadGc12MinBytes);
    }
  }
}

void test_buffer_bytes() {
  hardware::amd_fw::AutoloadToc toc;
  toc.gc = hardware::amd_fw::AutoloadGc::Gc12;
  toc.id_count = hardware::amd_fw::kAutoloadMaxIds;
  // Small images: at least 23 MiB.
  toc.entries[1] = {true, 0, 0x1000};
  toc.entries[2] = {true, 0x1000, 0x100};
  CHECK(autoload_buffer_bytes(toc) == hardware::amd_fw::kAutoloadGc12MinBytes);
  // Id 76 above the sum: its offset + size (rounded up to 64 KiB).
  toc.entries[76] = {true, 30u << 20, 0x100};
  CHECK(autoload_buffer_bytes(toc) == (30ull << 20) + 0x10000);
  // The sum above id 76's offset: the sum, grown to the furthest entry.
  toc.entries[76] = {true, 0x2000, 0x100};
  toc.entries[5] = {true, 24u << 20, 4u << 20};
  CHECK(autoload_buffer_bytes(toc) == 28ull << 20);
  // A large sum with every entry inside it: the sum.
  hardware::amd_fw::AutoloadToc big;
  big.gc = hardware::amd_fw::AutoloadGc::Gc12;
  big.id_count = hardware::amd_fw::kAutoloadMaxIds;
  big.entries[1] = {true, 0, 20u << 20};
  big.entries[2] = {true, 20u << 20, 5u << 20};
  CHECK(autoload_buffer_bytes(big) == 25ull << 20);
}

void test_pieces() {
  const std::vector<uint8_t> a = pattern(64, 1), b = pattern(64, 2);
  Rs64Image pfp = rs64(a, b, 0), me = rs64(a, b, 0), mec = rs64(a, b, 0);
  RlcImage rlc;
  rlc.code = view(a);
  rlc.minor = 2;
  rlc.save_restore_gpm.bytes = view(a);
  rlc.save_restore_srm.bytes = view(b);
  rlc.iram = view(a);
  rlc.dram = view(b);
  SdmaImage sdma;
  sdma.code = view(a);
  MesImage mes0, mes1;
  mes0.code = mes1.code = view(a);
  mes0.data = mes1.data = view(b);
  AutoloadImages images;
  images.pfp = &pfp;
  images.me = &me;
  images.mec = &mec;
  images.rlc = &rlc;
  images.sdma = &sdma;
  images.mes[0] = &mes0;
  images.mes[1] = &mes1;
  AutoloadPiece pieces[kMaxAutoloadPieces];
  const uint32_t n = autoload_pieces(images, view(a), pieces);
  const uint32_t want[] = {11, 18, 23, 24, 19, 25, 26, 20, 27, 28, 29, 30, 1, 3, 4, 7, 9, 16, 21, 17, 22, 2};
  CHECK(n == sizeof(want) / sizeof(want[0]));
  for (uint32_t i = 0; i < n && i < sizeof(want) / sizeof(want[0]); ++i) CHECK(pieces[i].id == want[i]);
  CHECK(pieces[2].bytes.data() == b.data() && pieces[13].bytes.data() == a.data() && pieces[14].bytes.data() == b.data());
  // RLC v2.0: no lists, no LX6 parts; no images at all: only the TOC.
  rlc.minor = 0;
  CHECK(autoload_pieces(images, view(a), pieces) == n - 4);
  AutoloadImages none;
  CHECK(autoload_pieces(none, view(a), pieces) == 1 && pieces[0].id == autoload_id::kRlcToc);
  CHECK(autoload_pieces(none, ConstByteView(), pieces) == 0);
}

void test_autoload() {
  Rig rig;
  const std::vector<uint8_t> file = toc_file(standard_entries());
  const std::vector<uint8_t> rlc_code = pattern(0x800, 21), gpm = pattern(0x40, 22), srm = pattern(0x100, 23), iram = pattern(0x300, 24);
  const std::vector<uint8_t> dram = pattern(0x80, 25), sdma_code = pattern(0x200, 26), pfp_code = pattern(0x1000, 27),
                             pfp_data = pattern(0x44, 28), mec_code = pattern(0x400, 29), mec_data = pattern(0x100, 30),
                             mes_code = pattern(0x400, 31), mes_data = pattern(0x80, 32);
  RlcImage rlc;
  rlc.minor = 2;
  rlc.code = view(rlc_code);
  rlc.save_restore_gpm.bytes = view(gpm);
  rlc.save_restore_srm.bytes = view(srm);
  rlc.iram = view(iram);
  rlc.dram = view(dram);
  SdmaImage sdma;
  sdma.code = view(sdma_code);
  const Rs64Image pfp = rs64(pfp_code, pfp_data, 0), me = rs64(pfp_code, pfp_data, 0), mec = rs64(mec_code, mec_data, 0);
  MesImage mes0;
  mes0.code = view(mes_code);
  mes0.data = view(mes_data);
  AutoloadImages images;
  images.pfp = &pfp;
  images.me = &me;   // the TOC has no ME entries: skipped
  images.mec = &mec;
  images.rlc = &rlc;
  images.sdma = &sdma;
  images.mes[0] = &mes0;

  AmdNavi4xAutoload autoload;
  CHECK(autoload.program_bootloader(rig.gpu.mmio) == UcodeStatus::kNotReady);
  CHECK(autoload.start(rig.gpu.mmio, false, nullptr, false) == UcodeStatus::kNotReady);
  CHECK(autoload.build(rig.context, view(file), images) == UcodeStatus::kOk);
  CHECK(autoload.built() && autoload.bytes() == hardware::amd_fw::kAutoloadGc12MinBytes);
  CHECK(autoload.vram_offset() % kUcodeLargeAlignment == 0 && autoload.gpu_address() == kVramStart + autoload.vram_offset());
  // 14 entries, all filled: RLC (5), SDMA, PFP and its two stacks, MEC and stack 3, MES P0 and its stack, the TOC.
  CHECK(autoload.copied() == 14);
  const uint64_t base = autoload.vram_offset();
  CHECK(holds(rig.aperture, base + 0, rlc_code, 4096));                 // zero-padded from 2 KiB to the entry's 4 KiB
  CHECK(holds(rig.aperture, base + 0x200 * 32, gpm, 256) && holds(rig.aperture, base + 0x300 * 32, srm, 256));
  CHECK(holds(rig.aperture, base + 0x400 * 32, iram, 256));             // 768 bytes truncated to 256
  CHECK(holds(rig.aperture, base + 0x500 * 32, dram, 256));
  CHECK(holds(rig.aperture, base + 0x600 * 32, sdma_code, 64));
  CHECK(peek32(rig.aperture, base + 0x600 * 32 + 64) == 0xA5A5A5A5u);  // nothing past the SDMA entry
  CHECK(holds(rig.aperture, base + 0x800 * 32, pfp_code, 4096));
  CHECK(holds(rig.aperture, base + 0x1000 * 32, pfp_data, 256) && holds(rig.aperture, base + 0x1100 * 32, pfp_data, 256));
  CHECK(holds(rig.aperture, base + 0x1300 * 32, mec_data, 256));
  CHECK(holds(rig.aperture, base + 0x1400 * 32, mes_code, 1024) && holds(rig.aperture, base + 0x1500 * 32, mes_data, 256));
  // The TOC copy: the payload, zero-padded to 256 bytes, with dword 256/4 - 2 = 62 set to the format version.
  std::vector<uint8_t> toc_copy(file.begin() + 32, file.end());
  toc_copy.resize(256, 0);
  const uint32_t magic = (165u << 24) | 1;
  for (int i = 0; i < 4; ++i) toc_copy[62 * 4 + i] = static_cast<uint8_t>(magic >> (8 * i));
  CHECK(holds(rig.aperture, base + 0x100 * 32, toc_copy, 256));
  CHECK(rig.flushed());
  CHECK(autoload.build(rig.context, view(file), images) == UcodeStatus::kNotReady);

  // Step 4: the RLC_G_UCODE entry relative to the start of video memory, and its size.
  rig.gpu.regs.clear_log();
  CHECK(autoload.program_bootloader(rig.gpu.mmio) == UcodeStatus::kOk);
  CHECK(rig.gpu.regs.wrote_exactly({{rig.gpu.at(reg::kGfxImuRlcBootloaderAddrHi), 0},
                                    {rig.gpu.at(reg::kGfxImuRlcBootloaderAddrLo), base},
                                    {rig.gpu.at(reg::kGfxImuRlcBootloaderSize), 4096}}));
  // Step 5 without DPM: the GPM threads and the RLC.
  rig.gpu.regs.clear_log();
  CHECK(autoload.start(rig.gpu.mmio, false, nullptr, false) == UcodeStatus::kOk);
  CHECK((rig.gpu.regs.peek(rig.gpu.at(reg::kRlcGpmThreadEnable)) & 3u) == 3u);
  CHECK((rig.gpu.regs.peek(rig.gpu.at(reg::kRlcCntl)) & reg::kRlcCntl_RlcEnableF32.mask()) != 0);
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kCpcPspDebug)).empty());
  // Step 5 with DPM: no IMU image; the IMU never leaving reset; then the IMU coming up and GPA mode off.
  CHECK(autoload.start(rig.gpu.mmio, true, nullptr, true) == UcodeStatus::kBadImage);
  const std::vector<uint8_t> imu_iram = pattern(16, 40), imu_dram = pattern(8, 41);
  ImuImage imu;
  imu.iram = view(imu_iram);
  imu.dram = view(imu_dram);
  imu.version = 0x55;
  CHECK(autoload.start(rig.gpu.mmio, true, &imu, true) == UcodeStatus::kTimeout);
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kCpcPspDebug)).empty());
  CHECK(rig.gpu.regs.writes_to(rig.gpu.at(reg::kGfxImuIRamData)).size() == 4);
  rig.gpu.regs.poke(rig.gpu.at(reg::kGfxImuGfxResetCtrl), 0x1F);
  CHECK(autoload.start(rig.gpu.mmio, true, &imu, true) == UcodeStatus::kOk);
  CHECK((rig.gpu.regs.peek(rig.gpu.at(reg::kCpcPspDebug)) & reg::kCpcPspDebug_GpaOverride.mask()) != 0);
  CHECK((rig.gpu.regs.peek(rig.gpu.at(reg::kCpgPspDebug)) & reg::kCpgPspDebug_GpaOverride.mask()) != 0);
  CHECK((rig.gpu.regs.peek(rig.gpu.at(reg::kGfxImuC2pmsg16)) & 1u) == 1u);

  // Released: the buffer is free again and a new build takes the same place.
  autoload.release(rig.vram);
  CHECK(!autoload.built() && autoload.program_bootloader(rig.gpu.mmio) == UcodeStatus::kNotReady);
  CHECK(autoload.build(rig.context, view(file), images) == UcodeStatus::kOk && autoload.vram_offset() == base);
  autoload.release(rig.vram);
  CHECK(rig.aperture.violations().empty() && rig.gpu.regs.violations().empty());

  // A bad TOC keeps nothing and writes nothing; so does an aperture too small for 23 MiB.
  {
    Rig other;
    AmdNavi4xAutoload a;
    std::vector<uint8_t> bad = file;
    bad[8] = 3;
    CHECK(a.build(other.context, view(bad), images) == UcodeStatus::kBadToc && !a.built() && other.aperture.writes() == 0);
  }
  {
    Rig small(16ull << 20, Rig::kAperture);
    AmdNavi4xAutoload a;
    CHECK(a.build(small.context, view(file), images) == UcodeStatus::kNoRoom && !a.built());
    CHECK(small.aperture.writes() == 0 && small.probe(kUcodeLargeAlignment) == kReserved);
  }
}

}  // namespace

int main() {
  test_write_vram();
  test_sdma_reg();
  test_pfp_me();
  test_mec();
  test_mes();
  test_sdma();
  test_load_cp();
  test_load_mes_sdma();
  test_toc_parse();
  test_buffer_bytes();
  test_pieces();
  test_autoload();
  if (g_failed) {
    printf("AmdNavi4xUcodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xUcodeTest: all passed\n");
  return 0;
}
