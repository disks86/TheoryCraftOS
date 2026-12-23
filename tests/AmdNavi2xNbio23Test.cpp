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

// Register-model test of the NBIO 2.3 / 3.3 common init of the discrete GFX10.3 chips (docs/Hardware/AMD/Navi2x.md 7.2, Navi1x.md 7.2,
// 14.2, 15.1 and 15.5), with the SMN pair modelled by FakeAmdNavi2xNbio.hpp.
#include <stdio.h>
#include <utility>
#include <vector>
#include "FakeAmdNavi2xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio23.hpp"

using namespace hardware::amd_navi2x;
using hardware::amd_core::IpVersion;
using navi2xtest::FakeNbio;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

struct Rig {
  explicit Rig(IpVersion nbio = v(3, 3, 1)) : mmio(fake.bar, time), nbio(mmio, nbio) {}
  FakeNbio fake;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xNbio23 nbio;
};

void test_supported_and_revision() {
  CHECK(Rig(v(2, 3, 0)).nbio.supported());
  CHECK(Rig(v(3, 3, 1)).nbio.supported());
  CHECK(!Rig(v(7, 2, 0)).nbio.supported());
  Rig rig;
  rig.fake.bar.poke(0x034C4, 0x0A000000);
  uint32_t revision = 0;
  CHECK(rig.nbio.read_revision(&revision) == Nbio23Status::kOk);
  CHECK_EQ(revision, 0xA);
  rig.fake.bar.poke(0x0378C, 16384);
  CHECK_EQ(rig.nbio.memsize_mib(), 16384);
}

void test_init_registers() {
  Rig rig;
  rig.fake.smn[nbio23::kPcieConfigCntl] = 0x30000011;   // PRIV = 3 replaced by 1, MODE set, the rest kept
  CHECK(rig.nbio.init_registers() == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn[nbio23::kPcieConfigCntl], 0x18000011);
  CHECK_EQ(rig.fake.smn_writes.size(), 1);
  // Already programmed: no write.
  CHECK(rig.nbio.init_registers() == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn_writes.size(), 1);
  // A dead device: nothing written back.
  rig.fake.set_dead(true);
  CHECK(rig.nbio.init_registers() == Nbio23Status::kDeviceLost);
  CHECK_EQ(rig.fake.smn_writes.size(), 1);
}

void test_remap_and_doorbells() {
  Rig rig;
  rig.nbio.remap_hdp(true);
  CHECK(rig.fake.bar.writes_to(0x03934).empty());
  rig.nbio.remap_hdp(false);
  CHECK(rig.fake.bar.writes_to(0x03934) == std::vector<uint64_t>{0x7F000});
  CHECK(rig.fake.bar.writes_to(0x03938) == std::vector<uint64_t>{0x7F004});

  rig.fake.bar.poke(0x03780, 0xF0);
  rig.nbio.set_doorbell_aperture(true);
  CHECK_EQ(rig.fake.bar.peek(0x03780), 0xF1);
  rig.nbio.set_doorbell_aperture(false);
  CHECK_EQ(rig.fake.bar.peek(0x03780), 0xF0);

  rig.nbio.enable_selfring_aperture(0x0000'00F8'1234'0000ull);
  CHECK_EQ(rig.fake.bar.peek(0x03850), 0x12340000);
  CHECK_EQ(rig.fake.bar.peek(0x0384C), 0xF8);
  CHECK_EQ(rig.fake.bar.peek(0x03854), 0x3);   // EN | MODE, SIZE 0
  rig.nbio.disable_selfring_aperture();
  CHECK_EQ(rig.fake.bar.peek(0x03854), 0);

  rig.nbio.set_fb_access(true);
  CHECK_EQ(rig.fake.bar.peek(0x0387C), 3);
  rig.nbio.set_fb_access(false);
  CHECK_EQ(rig.fake.bar.peek(0x0387C), 0);

  // SDMA 0-3 at 64-bit doorbells 0x100, 0x10A, 0x114, 0x11E: slot = number x 2, SIZE 20 (Navi1x.md 10.8).
  const uint64_t sdma_regs[4] = {0x03BC0, 0x03BC4, 0x03BD8, 0x03BDC};
  for (uint32_t i = 0; i < 4; ++i) {
    CHECK(rig.nbio.set_sdma_doorbell_range(i, (0x100 + 10 * i) * 2, 20) == Nbio23Status::kOk);
    CHECK_EQ(rig.fake.bar.peek(sdma_regs[i]), ((0x100u + 10 * i) * 2) << 2 | 20u << 16);
  }
  rig.fake.bar.clear_log();
  CHECK(rig.nbio.set_sdma_doorbell_range(4, 0, 0) == Nbio23Status::kBadArgument);
  CHECK(rig.nbio.set_sdma_doorbell_range(0, 0x400, 1) == Nbio23Status::kBadArgument);
  CHECK(rig.nbio.set_sdma_doorbell_range(0, 0, 32) == Nbio23Status::kBadArgument);
  CHECK(rig.nbio.set_ih_doorbell_range(0x400, true) == Nbio23Status::kBadArgument);
  CHECK(rig.nbio.set_vcn_doorbell_range(2, 0, true) == Nbio23Status::kBadArgument);
  CHECK(rig.fake.bar.writes().empty());

  CHECK(rig.nbio.set_ih_doorbell_range(0x178 * 2, true) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.bar.peek(0x03BC8), (0x2F0u << 2) | (2u << 16));
  CHECK(rig.nbio.set_ih_doorbell_range(0x178 * 2, false) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.bar.peek(0x03BC8), 0x2F0u << 2);
  CHECK(rig.nbio.set_vcn_doorbell_range(0, 0x310, true) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.bar.peek(0x03BCC), (0x310u << 2) | (8u << 16));
  CHECK(rig.nbio.set_vcn_doorbell_range(1, 0x318, true) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.bar.peek(0x03BE0), (0x318u << 2) | (8u << 16));
}

void test_interrupt_control() {
  Rig rig;
  rig.fake.bar.poke(0x03844, 0xFF);
  rig.nbio.program_interrupt_control(0x1'2345'6000ull);
  CHECK_EQ(rig.fake.bar.peek(0x03848), 0x01234560);
  CHECK_EQ(rig.fake.bar.peek(0x03844), 0xF6);
}

void test_baco_doorbell_interrupt() {
  {  // NBIO 3.3.0: ring off, status set: cleared.
    Rig rig(v(3, 3, 0));
    rig.fake.bar.poke(0x0393C, 0);
    rig.fake.bar.poke(0x03874, 1);
    bool cleared = false;
    CHECK(rig.nbio.clear_doorbell_interrupt_after_baco(&cleared) == Nbio23Status::kOk);
    CHECK(cleared);
    CHECK(rig.fake.bar.writes_to(0x03874) == std::vector<uint64_t>{0x10001});
  }
  {  // Ring enabled: nothing.
    Rig rig(v(3, 3, 0));
    rig.fake.bar.poke(0x0393C, 1);
    rig.fake.bar.poke(0x03874, 1);
    bool cleared = true;
    CHECK(rig.nbio.clear_doorbell_interrupt_after_baco(&cleared) == Nbio23Status::kOk);
    CHECK(!cleared);
    CHECK(rig.fake.bar.writes().empty());
  }
  {  // NBIO 2.3: never.
    Rig rig(v(2, 3, 0));
    rig.fake.bar.poke(0x03874, 1);
    bool cleared = true;
    CHECK(rig.nbio.clear_doorbell_interrupt_after_baco(&cleared) == Nbio23Status::kOk);
    CHECK(!cleared);
    CHECK_EQ(rig.fake.bar.read_count(0x03874), 0);
  }
  {  // A dead device.
    Rig rig(v(3, 3, 0));
    rig.fake.set_dead(true);
    bool cleared = true;
    CHECK(rig.nbio.clear_doorbell_interrupt_after_baco(&cleared) == Nbio23Status::kDeviceLost);
    CHECK(!cleared);
  }
  Rig rig;
  rig.nbio.set_doorbell_interrupt(false);
  CHECK_EQ(rig.fake.bar.peek(0x03874), 1u << 24);
  rig.nbio.set_doorbell_interrupt(true);
  CHECK_EQ(rig.fake.bar.peek(0x03874), 0);
}

void test_clock_gating() {
  Rig rig;
  rig.fake.smn[nbio23::kCpmControl] = 0x00010000;
  rig.fake.smn[nbio23::kPcieCntl2] = 0x00000001;
  CHECK(rig.nbio.set_medium_grain_clock_gating(true) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn[nbio23::kCpmControl], 0x000101E3);
  CHECK(rig.nbio.set_light_sleep(true) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn[nbio23::kPcieCntl2], 0x000D0001);
  const size_t writes = rig.fake.smn_writes.size();
  CHECK(rig.nbio.set_medium_grain_clock_gating(true) == Nbio23Status::kOk);
  CHECK(rig.nbio.set_light_sleep(true) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn_writes.size(), writes);   // no change, no write
  CHECK(rig.nbio.set_medium_grain_clock_gating(false) == Nbio23Status::kOk);
  CHECK(rig.nbio.set_light_sleep(false) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn[nbio23::kCpmControl], 0x00010000);
  CHECK_EQ(rig.fake.smn[nbio23::kPcieCntl2], 0x00000001);
  rig.fake.set_dead(true);
  CHECK(rig.nbio.set_medium_grain_clock_gating(true) == Nbio23Status::kDeviceLost);
  CHECK(rig.nbio.set_light_sleep(true) == Nbio23Status::kDeviceLost);
}

// The writes of the BAR in order, SMN data writes shown at their SMN address (the index written before them) and MMIO writes at their
// byte offset; index writes themselves are left out.
std::vector<std::pair<uint64_t, uint32_t>> ordered_writes(const FakeNbio& fake) {
  std::vector<std::pair<uint64_t, uint32_t>> out;
  uint64_t index = 0;
  for (const auto& w : fake.bar.writes()) {
    if (w.offset == 0x38) {
      index = w.value;
    } else if (w.offset == 0x3C) {
      out.push_back({index, static_cast<uint32_t>(w.value)});
    } else {
      out.push_back({w.offset, static_cast<uint32_t>(w.value)});
    }
  }
  return out;
}

void test_aspm_enable_disable() {
  CHECK_EQ(AmdNavi2xNbio23::aspm_lc_cntl(0x0001FF00, true, false), 0x0000A000);
  CHECK_EQ(AmdNavi2xNbio23::aspm_lc_cntl(0x0001FF00, true, true), 0x0000E000);
  CHECK_EQ(AmdNavi2xNbio23::aspm_lc_cntl(0x8000AF01, false, false), 0x80010001);
  Rig rig;
  rig.fake.smn[nbio23::kPcieLcCntl] = 0x00000003;
  CHECK(rig.nbio.set_aspm(true, false) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn[nbio23::kPcieLcCntl], 0x0000A003);
  const size_t writes = rig.fake.smn_writes.size();
  CHECK(rig.nbio.set_aspm(true, false) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn_writes.size(), writes);   // no change, no write
  CHECK(rig.nbio.set_aspm(false, false) == Nbio23Status::kOk);
  CHECK_EQ(rig.fake.smn[nbio23::kPcieLcCntl], 0x00010003);
  rig.fake.set_dead(true);
  CHECK(rig.nbio.set_aspm(true, false) == Nbio23Status::kDeviceLost);
}

void test_aspm_programming() {
  constexpr uint64_t kStrap2 = 0x03488, kStrap3 = 0x0348C, kStrap5 = 0x03494;
  {  // With LTR on the path, fixed device: the 15 steps in order.
    Rig rig;
    rig.fake.smn[nbio23::kPcieLcCntl] = 0x00003300;            // ASPM on from the firmware, L0s inactivity 3
    rig.fake.smn[nbio23::kPswusp0PcieLcCntl2] = 0x00200000;    // LC_RCV_L0_TO_RCV_L0S_DIS set
    rig.fake.smn[nbio23::kDeviceCntl2] = 0x00000400;           // LTR_EN set
    rig.fake.smn[nbio23::kEpPcieTxLtrCntl] = 0x00004000;
    rig.fake.bar.poke(kStrap3, 0x12345678);
    rig.fake.bar.poke(kStrap5, 0xAAAA5555);
    rig.fake.bar.poke(kStrap2, 0x00004001);
    CHECK(rig.nbio.program_aspm(false, true) == Nbio23Status::kOk);
    const std::vector<std::pair<uint64_t, uint32_t>> want = {
        {nbio23::kPcieLcCntl, 0x00010000},             // 1. inactivity cleared, PMI_TO_L1_DIS set
        {nbio23::kPcieLcCntl7, 0x00000010},            // 2.
        {nbio23::kNbifMgcgCtrlLclk, 0x00001000},       // 3.
        {nbio23::kPcieLcCntl3, 0x00800000},            // 4.
        {kStrap3, 0x00000000},                         // 5.
        {kStrap5, 0xAAAA0000},                         // 6.
        {nbio23::kDeviceCntl2, 0x00000000},            // 7.
        {nbio23::kPcieLtrCap, 0x10011001},             // 8.
        {nbio23::kPswusp0PcieLcCntl2, 0x00060000},     // 9.
        {nbio23::kPcieLcCntl6, 0x80200000},            // 10.
        {nbio23::kEpPcieTxLtrCntl, 0x000075EB},        // 11. the value, then
        {kStrap2, 0x00000001},                         //     STRAP_LTR_IN_ASPML1_DIS cleared
        {nbio23::kEpPcieTxLtrCntl, 0x000035EB},        //     LTR_PRIV_MSG_DIS_IN_PM_NON_D0 (bit 14 of 0x75EB) cleared
        {nbio23::kDeviceCntl2, 0x00000400},            //     LTR_EN
        {kStrap3, 0x00105DE0},                         // 12.
        {kStrap5, 0xAAAA0010},                         // 13.
        {nbio23::kPcieLcCntl, 0x0000A000},             // 14.
        {nbio23::kPcieLcCntl3, 0x00000000},            // 15.
    };
    const std::vector<std::pair<uint64_t, uint32_t>> got = ordered_writes(rig.fake);
    CHECK_EQ(got.size(), want.size());
    for (size_t i = 0; i < want.size() && i < got.size(); ++i) {
      CHECK_EQ(got[i].first, want[i].first);
      CHECK_EQ(got[i].second, want[i].second);
    }
  }
  {  // Removable, no LTR on the path: no step 11, L1 inactivity 0xE.
    Rig rig;
    rig.fake.smn[nbio23::kEpPcieTxLtrCntl] = 0x00004000;
    CHECK(rig.nbio.program_aspm(true, false) == Nbio23Status::kOk);
    CHECK_EQ(rig.fake.smn[nbio23::kPcieLcCntl], 0x0000E000);
    CHECK_EQ(rig.fake.smn[nbio23::kEpPcieTxLtrCntl], 0x00004000);
    CHECK_EQ(rig.fake.smn[nbio23::kDeviceCntl2], 0);
    CHECK_EQ(rig.fake.smn[nbio23::kPcieLtrCap], 0x10011001);
    CHECK_EQ(rig.fake.bar.peek(kStrap3), 0x00105DE0);
    CHECK_EQ(rig.fake.smn[nbio23::kNbifMgcgCtrlLclk], 0x00001000);   // left set
    CHECK_EQ(rig.fake.smn[nbio23::kPcieLcCntl3], 0);
  }
  {  // A dead device stops at step 1.
    Rig rig;
    rig.fake.set_dead(true);
    CHECK(rig.nbio.program_aspm(false, true) == Nbio23Status::kDeviceLost);
    CHECK_EQ(rig.fake.smn_writes.size(), 0);
  }
}

}  // namespace

int main() {
  test_supported_and_revision();
  test_init_registers();
  test_remap_and_doorbells();
  test_interrupt_control();
  test_baco_doorbell_interrupt();
  test_clock_gating();
  test_aspm_enable_disable();
  test_aspm_programming();
  if (g_failed) {
    printf("AmdNavi2xNbio23Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xNbio23Test: all passed\n");
  return 0;
}
