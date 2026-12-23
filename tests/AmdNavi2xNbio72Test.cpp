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

// Register-model test of the NBIO 7.2 / 7.3 / 7.5 sequences of the GFX10.3 APUs (docs/Hardware/AMD/Navi2x.md section 7.2.1), with the
// RSMU port pair and the SMN pair modelled by FakeAmdNavi2xNbio.hpp.
#include <stdio.h>
#include "FakeAmdNavi2xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xNbio72.hpp"

using namespace hardware::amd_navi2x;
using hardware::amd_core::IpVersion;
using navi2xtest::FakeNbio;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

struct Rig {
  explicit Rig(IpVersion nbio) : mmio(fake.bar, time), nbio72(mmio, nbio) {}
  FakeNbio fake;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xNbio72 nbio72;
};

void test_port_byte_addresses() {
  // The port byte addresses of the table of 7.2.1.
  CHECK_EQ(uint64_t{nbio72::kSdma0DoorbellRange} * 4, 0x01403BC0);
  CHECK_EQ(uint64_t{nbio72::kIhDoorbellRange} * 4, 0x01403BC8);
  CHECK_EQ(uint64_t{nbio72::kVcn0DoorbellRange} * 4, 0x01403BCC);
  CHECK_EQ(uint64_t{nbio72::kPcieConfigCntl} * 4, 0x11180044);
  CHECK_EQ(uint64_t{nbio72::kPcieCntl2} * 4, 0x11180070);
  CHECK_EQ(uint64_t{nbio72::kCpmControl} * 4, 0x11180460);
  CHECK_EQ(uint64_t{nbio72::kBif1PcieTxPowerCtrl1} * 4, 0x1128061C);
  CHECK_EQ(uint64_t{nbio72::kBif1PcieMstCtrl3} * 4, 0x11280718);
}

void test_revision_and_support() {
  {
    Rig rig(v(7, 2, 0));
    CHECK(rig.nbio72.supported());
    rig.fake.bar.poke(0x034C4, 0x03000000);
    rig.fake.bar.poke(0x034D4, 0x05000000);
    uint32_t revision = 0;
    CHECK(rig.nbio72.read_revision(&revision) == NbioStatus::kOk);
    CHECK_EQ(revision, 3);
  }
  {
    Rig rig(v(7, 3, 0));
    rig.fake.bar.poke(0x034C4, 0x03000000);
    rig.fake.bar.poke(0x034D4, 0x05000000);
    uint32_t revision = 0;
    CHECK(rig.nbio72.read_revision(&revision) == NbioStatus::kOk);
    CHECK_EQ(revision, 5);
    rig.fake.bar.poke(0x0378C, 512);
    CHECK_EQ(rig.nbio72.memsize_mib(), 512);
  }
  {
    Rig rig(v(3, 3, 0));   // a discrete NBIO: not these sequences
    CHECK(!rig.nbio72.supported());
    uint32_t revision = 0;
    CHECK(rig.nbio72.read_revision(&revision) == NbioStatus::kNotSupported);
    CHECK(rig.nbio72.init_registers() == NbioStatus::kNotSupported);
    CHECK_EQ(rig.fake.port_log.size(), 0);
  }
  {
    Rig rig(v(7, 2, 0));
    rig.fake.set_dead(true);
    uint32_t revision = 0;
    CHECK(rig.nbio72.read_revision(&revision) == NbioStatus::kDeviceLost);
  }
}

void test_init_registers() {
  {  // 7.2.0: PCIE_CONFIG_CNTL, port access with index read-back and data read-back after the write.
    Rig rig(v(7, 2, 0));
    rig.fake.port_reg(nbio72::kPcieConfigCntl) = 0x00000005;
    rig.fake.bar.clear_log();
    CHECK(rig.nbio72.init_registers() == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kPcieConfigCntl), 0x18000005);
    const auto writes = rig.fake.port_writes();
    CHECK_EQ(writes.size(), 1);
    CHECK(rig.fake.bar.wrote_in_order({{0x50, 0x11180044}, {0x50, 0x11180044}, {0x54, 0x18000005}}));
    CHECK(rig.fake.bar.read_count(0x50) == 2);   // one read-back per index write
    CHECK(rig.fake.bar.read_count(0x54) == 2);   // the read, and the read-back after the write
    CHECK(rig.fake.smn_writes.empty());          // 7.2.0 keeps the soft-reset strap
    // Already set: nothing written the second time.
    CHECK(rig.nbio72.init_registers() == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_writes().size(), 1);
  }
  {  // 7.3.0: BIF1_PCIE_MST_CTRL_3 with _PRIV replaced, then the strap bit cleared through SMN.
    Rig rig(v(7, 3, 0));
    rig.fake.port_reg(nbio72::kBif1PcieMstCtrl3) = 0x20000000;   // PRIV = 2 before
    rig.fake.smn[0x10136008] = 0x000000FF;
    CHECK(rig.nbio72.init_registers() == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kBif1PcieMstCtrl3), 0x18000000);
    CHECK(rig.fake.port.count(uint64_t{nbio72::kPcieConfigCntl} * 4) == 0);
    CHECK_EQ(rig.fake.smn[0x10136008], 0x0000007F);
  }
  {  // 7.5.1: PCIE_CONFIG_CNTL and the strap.
    Rig rig(v(7, 5, 1));
    rig.fake.smn[0x10136008] = 0x00000080;
    CHECK(rig.nbio72.init_registers() == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kPcieConfigCntl), 0x18000000);
    CHECK_EQ(rig.fake.smn[0x10136008], 0);
  }
  {  // 7.5.0: the YC location, no strap.
    Rig rig(v(7, 5, 0));
    CHECK(rig.nbio72.init_registers() == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kBif1PcieMstCtrl3), 0x18000000);
    CHECK(rig.fake.smn_writes.empty());
  }
  {  // Dead device: a port read of all-ones is never written back.
    Rig rig(v(7, 3, 0));
    rig.fake.set_dead(true);
    CHECK(rig.nbio72.init_registers() == NbioStatus::kDeviceLost);
    CHECK(rig.fake.port_writes().empty());
    CHECK(rig.fake.smn_writes.empty());
  }
}

void test_direct_steps() {
  {
    Rig rig(v(7, 2, 0));
    rig.nbio72.remap_hdp(false);
    rig.nbio72.set_fb_access(true);
    rig.nbio72.set_doorbell_aperture(true);
    CHECK(rig.fake.bar.wrote_exactly({{0x03934, 0x7F000}, {0x03938, 0x7F004}, {0x0387C, 3}, {0x03780, 1}}));
    CHECK_EQ(rig.nbio72.hdp_flush_register(false), 0x7F000);
    CHECK_EQ(rig.nbio72.hdp_flush_register(true), 0x0385C);
    rig.fake.bar.clear_log();
    rig.nbio72.remap_hdp(true);   // VF or large pages: no remap
    rig.nbio72.set_fb_access(false);
    rig.nbio72.set_doorbell_aperture(false);
    CHECK(rig.fake.bar.wrote_exactly({{0x0387C, 0}, {0x03780, 0}}));
  }
  {
    Rig rig(v(7, 2, 1));
    rig.nbio72.set_fb_access(true);
    CHECK(rig.fake.bar.wrote_exactly({{0x03880, 3}}));
  }
  {
    Rig rig(v(7, 2, 0));
    rig.nbio72.enable_selfring_aperture(0x000000F012345000ull);
    rig.nbio72.disable_selfring_aperture();
    CHECK(rig.fake.bar.wrote_exactly({{0x03850, 0x12345000}, {0x0384C, 0xF0}, {0x03854, 3}, {0x03854, 0}}));
  }
  {
    Rig rig(v(7, 2, 0));
    rig.fake.bar.poke(0x03844, 0x0000000F);
    rig.nbio72.program_interrupt_control(0x0000001234567800ull);
    CHECK_EQ(rig.fake.bar.peek(0x03848), 0x12345678);
    CHECK_EQ(rig.fake.bar.peek(0x03844), 0x00000006);
  }
}

void test_doorbells() {
  Rig rig(v(7, 2, 0));
  CHECK_EQ(AmdNavi2xNbio72::doorbell_range_value(0x200, 2), 0x00020800);
  CHECK(rig.nbio72.set_sdma_doorbell_range(0x200, 4) == NbioStatus::kOk);   // SDMA 0: 64-bit doorbell 0x100 = slot 0x200
  CHECK(rig.nbio72.set_ih_doorbell_range(0x2F0, true) == NbioStatus::kOk);  // IH: 0x178 x 2
  CHECK(rig.nbio72.set_vcn_doorbell_range(0x310, true) == NbioStatus::kOk); // VCN: 0x188 x 2
  CHECK_EQ(rig.fake.port_reg(nbio72::kSdma0DoorbellRange), 0x00040800);
  CHECK_EQ(rig.fake.port_reg(nbio72::kIhDoorbellRange), 0x00020BC0);
  CHECK_EQ(rig.fake.port_reg(nbio72::kVcn0DoorbellRange), 0x00080C40);
  CHECK(rig.nbio72.set_ih_doorbell_range(0x2F0, false) == NbioStatus::kOk);
  CHECK_EQ(rig.fake.port_reg(nbio72::kIhDoorbellRange), 0x00000BC0);
  const size_t before = rig.fake.port_writes().size();
  CHECK(rig.nbio72.set_sdma_doorbell_range(0x400, 2) == NbioStatus::kBadArgument);
  CHECK(rig.nbio72.set_sdma_doorbell_range(0x10, 32) == NbioStatus::kBadArgument);
  CHECK(rig.nbio72.set_vcn_doorbell_range(0x400, true) == NbioStatus::kBadArgument);
  CHECK(rig.nbio72.set_ih_doorbell_range(0x400, true) == NbioStatus::kBadArgument);
  CHECK_EQ(rig.fake.port_writes().size(), before);
}

void test_clock_gating() {
  {
    Rig rig(v(7, 2, 0));
    rig.fake.port_reg(nbio72::kCpmControl) = 0x80000000;
    CHECK(rig.nbio72.set_medium_grain_clock_gating(true) == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kCpmControl), 0x800001E3);
    CHECK(rig.nbio72.set_medium_grain_clock_gating(false) == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kCpmControl), 0x80000000);
    CHECK(rig.nbio72.set_light_sleep(true) == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kPcieCntl2), 0x000D0000);
    CHECK(rig.fake.port.count(uint64_t{nbio72::kBif1PcieTxPowerCtrl1} * 4) == 0);
    CHECK(rig.nbio72.set_light_sleep(false) == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kPcieCntl2), 0);
  }
  {
    Rig rig(v(7, 3, 0));
    CHECK(rig.nbio72.set_light_sleep(true) == NbioStatus::kOk);
    CHECK_EQ(rig.fake.port_reg(nbio72::kPcieCntl2), 0x00010000);
    CHECK_EQ(rig.fake.port_reg(nbio72::kBif1PcieTxPowerCtrl1), 0x00000009);
    const size_t writes = rig.fake.port_writes().size();
    CHECK(rig.nbio72.set_light_sleep(true) == NbioStatus::kOk);   // unchanged: no writes
    CHECK_EQ(rig.fake.port_writes().size(), writes);
  }
  {
    Rig rig(v(7, 3, 0));
    rig.fake.set_dead(true);
    CHECK(rig.nbio72.set_light_sleep(true) == NbioStatus::kDeviceLost);
    CHECK(rig.nbio72.set_medium_grain_clock_gating(true) == NbioStatus::kDeviceLost);
    CHECK(rig.fake.port_writes().empty());
  }
}

}  // namespace

int main() {
  test_port_byte_addresses();
  test_revision_and_support();
  test_init_registers();
  test_direct_steps();
  test_doorbells();
  test_clock_gating();
  if (g_failed) {
    printf("AmdNavi2xNbio72Test: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xNbio72Test: all passed\n");
  return 0;
}
