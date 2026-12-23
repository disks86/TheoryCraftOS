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

// R600/R700 hang detection, resets and temperature (R600R700/AmdR600Reset) against a register model: the 15.1 engine rows and the
// frozen-CRTC test, the GRBM and SRBM bit choice of 15.2 per generation (and MC only on discrete chips), the soft reset register by
// register with its waits and the BIOS scratch flag, the PCI configuration reset of 15.3 with the R7xx clock bypass (RV730/RV710 bit),
// a failed configuration write and a chip that never comes back, and the temperature decoders and limits of 15.6.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Reset.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using V = std::vector<uint64_t>;

struct Board {
  FakeDriverTime time;
  RegisterModel bar{"bar2", 0x10000};
  AmdR600Chip chip;
  AmdR600Mmio mmio;
  explicit Board(const AmdR600Chip& c) : chip(c), mmio(bar, chip, time) {
    bar.define(r6::kDmaStatusReg).reset_value(1);
    bar.define(r6::kConfigMemsize).reset_value(0x10000000);
  }
};

struct Pci final : IAmdR600PciControl {
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  std::vector<bool> bus_master;
  bool fail = false;
  bool config_write32(uint32_t offset, uint32_t value) override {
    writes.push_back({offset, value});
    return !fail;
  }
  void set_bus_master(bool on) override { bus_master.push_back(on); }
};

void test_bits() {
  const AmdR600Chip r6 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
  const AmdR600Chip r7 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  const AmdR600Chip igp = AmdR600Chip::for_tests(Family::RS780, 0x9610, true);
  AmdR600ResetMask gfx;
  gfx.gfx = true;
  const uint32_t common = (1u << 3) | (1u << 1) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 10) | (1u << 9) | (1u << 11) | (1u << 12) |
                          (1u << 13) | (1u << 14);
  CHECK(grbm_reset_bits(r7, gfx) == common);
  CHECK(grbm_reset_bits(r6, gfx) == (common | (1u << 2) | (1u << 7)));
  AmdR600ResetMask cp;
  cp.cp = true;
  CHECK(grbm_reset_bits(r7, cp) == ((1u << 0) | (1u << 14)) && srbm_reset_bits(r7, cp) == (1u << 8));
  AmdR600ResetMask dma;
  dma.dma = true;
  CHECK(srbm_reset_bits(r6, dma) == (1u << 12) && srbm_reset_bits(r7, dma) == (1u << 20) && grbm_reset_bits(r7, dma) == 0);
  AmdR600ResetMask sys;
  sys.rlc = sys.sem = sys.ih = sys.grbm = sys.vmc = sys.mc = true;
  const uint32_t want = (1u << 13) | (1u << 15) | (1u << 10) | (1u << 8) | (1u << 17);
  CHECK(srbm_reset_bits(r7, sys) == (want | (1u << 11)));
  CHECK(srbm_reset_bits(igp, sys) == want);   // MC only on discrete chips
  CHECK(!AmdR600ResetMask{}.any() && sys.any());
}

void test_detect() {
  Board b(AmdR600Chip::for_tests(Family::RV730, 0x9490));
  CHECK(!detect_hang(b.mmio).any());
  b.bar.poke(r6::kGrbmStatus, 1u << 29);   // CP_BUSY
  AmdR600ResetMask m = detect_hang(b.mmio);
  CHECK(m.cp && !m.gfx && !m.grbm && !m.dma);
  b.bar.poke(r6::kGrbmStatus, 1u << 10);   // GRBM_EE_BUSY: GRBM, GFX and CP
  m = detect_hang(b.mmio);
  CHECK(m.grbm && m.gfx && m.cp);
  b.bar.poke(r6::kGrbmStatus, 1u << 25);   // PA busy
  b.bar.poke(r6::kDmaStatusReg, 0);
  b.bar.poke(r6::kSrbmStatus, 0x3F00);     // MC busy: normal activity
  m = detect_hang(b.mmio);
  CHECK(m.gfx && !m.cp && m.dma && !m.mc && !m.display);
  // CRTC 2 enabled with a frozen counter; CRTC 1 enabled with a moving one.
  b.bar.poke(r6::kGrbmStatus, 0);
  b.bar.poke(r6::kDmaStatusReg, 1);
  b.bar.poke(0x6080, 1);
  b.bar.poke(0x6880, 1);
  uint32_t counter = 0;
  b.bar.define(0x60AC).on_read([&counter](uint64_t) { return uint64_t{++counter}; });
  b.bar.poke(0x68AC, 0x1234);
  CHECK(!crtc_hung(b.mmio, 0));
  const uint64_t before = b.time.total_delay_us();
  CHECK(crtc_hung(b.mmio, 1) && b.time.total_delay_us() - before == 1000 && b.bar.read_count(0x68AC) == 11);
  CHECK(!crtc_hung(b.mmio, 2));
  m = detect_hang(b.mmio);
  CHECK(m.display && !m.gfx);
  b.bar.poke(0x6880, 0);   // disabled: never hung
  CHECK(!crtc_hung(b.mmio, 1));
}

void test_soft_reset(Family family) {
  Board b(AmdR600Chip::for_tests(family, 0x1234));
  b.bar.poke(kBiosScratch3, 0x5);
  b.bar.poke(r6::kDmaRbCntl, 0x1D);
  AmdR600ResetMask mask;
  mask.gfx = mask.cp = mask.dma = true;
  const uint64_t delays = b.time.total_delay_us();
  const AmdR600ResetResult r = soft_reset(b.mmio, mask, 0);
  CHECK(r.mc_idle && r.grbm_bits == grbm_reset_bits(b.chip, mask) && r.srbm_bits == srbm_reset_bits(b.chip, mask));
  CHECK(b.bar.peek(kBiosScratch3) == (0x5u | kAtomS3AsicGuiEngineHung));
  const uint32_t halt = b.chip.r7xx() ? ((1u << 28) | (1u << 26)) : (1u << 28);
  CHECK(b.bar.writes_to(r6::kCpMeCntl) == V({halt}) && b.bar.writes_to(r6::kRlcCntl) == V({0}));
  CHECK(b.bar.peek(r6::kDmaRbCntl) == 0x1C);
  CHECK(b.bar.writes_to(r6::kGrbmSoftReset) == V({r.grbm_bits, 0}) && b.bar.writes_to(r6::kSrbmSoftReset) == V({r.srbm_bits, 0}));
  CHECK(b.bar.read_count(r6::kGrbmSoftReset) == 4 && b.bar.read_count(r6::kSrbmSoftReset) == 4);
  CHECK(b.bar.wrote_in_order({{kBiosScratch3, 0x5u | kAtomS3AsicGuiEngineHung}, {r6::kCpMeCntl, halt}, {r6::kRlcCntl, 0},
                              {r6::kGrbmSoftReset, r.grbm_bits}, {r6::kGrbmSoftReset, 0}, {r6::kSrbmSoftReset, r.srbm_bits},
                              {r6::kSrbmSoftReset, 0}}));
  CHECK(b.time.total_delay_us() - delays >= kResetHaltDelayUs + 2 * kResetPulseUs + kResetSettleUs + kResetPulseUs);
  set_hang_flag(b.mmio, false);
  CHECK(b.bar.peek(kBiosScratch3) == 0x5u);
  // Nothing to pulse: no reset register written, the DMA ring left alone.
  b.bar.clear_log();
  b.bar.poke(r6::kDmaRbCntl, 0x1D);
  const AmdR600ResetResult none = soft_reset(b.mmio, AmdR600ResetMask{}, 0);
  CHECK(none.grbm_bits == 0 && none.srbm_bits == 0 && b.bar.writes_to(r6::kGrbmSoftReset).empty() && b.bar.peek(r6::kDmaRbCntl) == 0x1D);
  // An MC that never idles is reported.
  b.bar.poke(r6::kSrbmStatus, 0x100);
  CHECK(!soft_reset(b.mmio, mask, 0).mc_idle);
}

void test_pci_reset(Family family) {
  Board b(AmdR600Chip::for_tests(family, 0x1234));
  Pci pci;
  b.bar.poke(r7::kCgSpllFuncCntl_2, 0xF0000155u);
  b.bar.define(r7::kCgSpllStatus).script({0, 0, 2});
  b.bar.poke(r7::kMpllCntlMode, 0xFFFFFFFFu);
  b.bar.define(r6::kConfigMemsize).script({0xFFFFFFFFu, 0xFFFFFFFFu, 0x20000000u});
  CHECK(pci_config_reset(b.mmio, pci) == AmdR600PciResetStatus::Ok);
  CHECK(pci.bus_master == std::vector<bool>({false}));
  CHECK(pci.writes.size() == 1 && pci.writes[0].first == 0x7C && pci.writes[0].second == 0x39D5E86Bu);
  CHECK((b.bar.peek(r6::kBusCntl) & (1u << 9)) != 0 && b.bar.read_count(r6::kBifScratch0) == 1);
  CHECK(b.bar.writes_to(r6::kSrbmSoftReset) == V({1u << 1, 0}));
  if (b.chip.r7xx()) {
    // SCLK_MUX_SEL = 1 with the other bits kept, then the update bit, then the update bit cleared.
    CHECK(b.bar.writes_to(r7::kCgSpllFuncCntl_2) == V({0xF0000001u, 0xF4000001u, 0xF0000001u}));
    CHECK(b.bar.read_count(r7::kCgSpllStatus) == 3);
    const bool rv7x0 = family == Family::RV730 || family == Family::RV710;
    CHECK(b.bar.peek(r7::kMpllCntlMode) == ~(rv7x0 ? 1u << 25 : 1u << 11));
  } else {
    CHECK(b.bar.writes_to(r7::kCgSpllFuncCntl_2).empty() && b.bar.writes_to(r7::kMpllCntlMode).empty());
  }
  CHECK(b.bar.wrote_in_order({{r6::kCpMeCntl, b.chip.r7xx() ? ((1u << 28) | (1u << 26)) : (1u << 28)}, {r6::kRlcCntl, 0},
                              {r6::kSrbmSoftReset, 1u << 1}, {r6::kSrbmSoftReset, 0}}));
  // A failed configuration write and a chip that never comes back.
  Board f(AmdR600Chip::for_tests(family, 0x1234));
  Pci bad;
  bad.fail = true;
  CHECK(pci_config_reset(f.mmio, bad) == AmdR600PciResetStatus::ConfigWriteFailed && f.bar.writes_to(r6::kSrbmSoftReset).empty());
  Board n(AmdR600Chip::for_tests(family, 0x1234));
  n.bar.poke(r6::kConfigMemsize, 0xFFFFFFFFu);
  Pci ok;
  CHECK(pci_config_reset(n.mmio, ok, 500) == AmdR600PciResetStatus::NoReturn);
  CHECK(pci_reset_status_name(AmdR600PciResetStatus::NoReturn)[0] != 0);
}

void test_temperature() {
  CHECK(decode_rv6xx_temperature(0x050) == 80000 && decode_rv6xx_temperature(0x1FF) == -1000 && decode_rv6xx_temperature(0x100) == -256000);
  CHECK(decode_rv6xx_temperature(0xFFFFF050u) == 80000);   // only bits 8:0 count
  CHECK(decode_r7xx_temperature(0x0A0) == 80000 && decode_r7xx_temperature(0x0A1) == 80500);
  CHECK(decode_r7xx_temperature(0x200) == 127500 && decode_r7xx_temperature(0x3FF) == 127500);   // saturated
  CHECK(decode_r7xx_temperature(0x1FE) == -1000 && decode_r7xx_temperature(0x100) == -128000);
  int32_t t = 0;
  Board r600(AmdR600Chip::for_tests(Family::R600, 0x9400));
  CHECK(!read_temperature(r600.mmio, &t) && !set_thermal_limits(r600.mmio, 0, 90));
  Board rv6(AmdR600Chip::for_tests(Family::RV635, 0x9598));
  rv6.bar.poke(r6::kCgThermalStatus, 0xFE00 | 0x03C);
  CHECK(read_temperature(rv6.mmio, &t) && t == 60000);
  Board rv7(AmdR600Chip::for_tests(Family::RV740, 0x94B3));
  rv7.bar.poke(r7::kCgMultThermalStatus, (0x0B4u << 16) | 0xFFFF);
  CHECK(read_temperature(rv7.mmio, &t) && t == 90000);
  rv7.bar.poke(0x734, (1u << 24) | (1u << 25) | 0xFF);
  CHECK(set_thermal_limits(rv7.mmio, -5, 300) && rv7.bar.peek(0x734) == ((1u << 24) | (1u << 25) | 0xFF | (255u << 8)));
  CHECK(set_thermal_limits(rv6.mmio, 40, 95) && rv6.bar.peek(0x7F8) == ((95u << 8) | (40u << 16)));
}

}  // namespace

int main() {
  test_bits();
  test_detect();
  for (Family family : {Family::R600, Family::RV670, Family::RV770, Family::RV730}) test_soft_reset(family);
  for (Family family : {Family::RV610, Family::RV770, Family::RV730, Family::RV710, Family::RV740}) test_pci_reset(family);
  test_temperature();
  if (g_failed) {
    printf("AmdR600ResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600ResetTest: all passed\n");
  return 0;
}
