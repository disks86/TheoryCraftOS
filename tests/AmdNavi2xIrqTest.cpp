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

// Register-model test of the GC 10.3 interrupts (docs/Hardware/AMD/Navi2x.md 14.2, 14.4, 7.3 step 10): the OSSSYS 5.2 IH bring-up
// through AmdgpuCore (ring 0 at its GPU address, IH_DOORBELL_RPTR = 0x178 x 2 | ENABLE, the NBIO 2.3 interrupt control with the dummy
// page and the IH doorbell range, bus mastering, the self-interrupt write-pointer update, RB_USED_INT_THRESHOLD = 0 on rings 1 and 2),
// IH_CHICKEN at 0x048B4 (not AmdgpuCore's 0x048B0) on the versions that need the GPA bit, the IH clock-gating overrides, the source
// classification with Navi 21's SDMA 2/3 client IDs, the CP fault-interrupt enables, the SDMA trap enable; failure paths (unsupported
// OSSSYS, no ring 0, bus mastering refused on a vanished function, the doorbell range refused, a dead device).
#include <stdio.h>
#include <vector>
#include "FakeAmdCorePci.hpp"
#include "FakeAmdNavi2xNbio.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xSdma.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using namespace hardware;
using navi2xtest::FakeNbio;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// OSSSYS segment 0 at 0x10A0 (as every GFX10.3 base header): MMIO byte = 4 * 0x10A0 + 4 * offset = 0x4280 + 4 * offset.
constexpr uint64_t kIhRbCntl = 0x04480, kIhRbBase = 0x04484, kIhDoorbellRptr = 0x0449C, kIhRbCntlRing1 = 0x044B0,
                   kIhRbCntlRing2 = 0x044E0, kIhCntl2 = 0x04584, kIhClkCtrl = 0x045EC, kIhChickenCore = 0x048B0,
                   kIhChicken = 0x048B4;
// NBIO 2.3 (segment 2 base 0x0D20): INTERRUPT_CNTL 0x03844, INTERRUPT_CNTL2 0x03848, BIF_IH_DOORBELL_RANGE 0x03BC8.
constexpr uint64_t kInterruptCntl = 0x03844, kInterruptCntl2 = 0x03848, kIhDoorbellRange = 0x03BC8;
constexpr uint64_t kWbGpu = 0x8000'0000, kRing0Gpu = 0x9000'0000, kRing1Gpu = 0x9100'0000, kRing2Gpu = 0x9200'0000;
constexpr uint64_t kDummyPage = 0x12'3456'7000ull;

IpVersion v(uint8_t major, uint8_t minor, uint8_t revision) { return IpVersion{major, minor, revision, 0, 0}; }

struct Rig {
  explicit Rig(IpVersion oss = v(5, 2, 0), Chip chip = Chip::kNavi21) : mmio(nbio_fake.bar, time), nbio(mmio, v(3, 3, 0)) {
    id.info = chip_info(chip);
    id.oss = oss;
    id.oss_bases[0] = 0x10A0;
    id.oss_bases[1] = 0x0A000;
    gpu = &pci.add(3, 0, 0, 0x1002, 0x73BF, 0, 0x03);
  }
  FakeNbio nbio_fake;
  drivertest::RegisterModel doorbells{"doorbell", 0x4000};
  drivertest::FakeDriverTime time;
  amd_core::AmdCoreMmio mmio;
  AmdNavi2xNbio23 nbio;
  Navi2xIdentity id;
  amdcoretest::FakeAmdCorePci pci;
  amdcoretest::FakeAmdCorePci::Function* gpu;
  std::vector<uint32_t> wb_memory = std::vector<uint32_t>(amd_core::AmdCoreWriteback::kWords, 0);
  amd_core::AmdCoreWriteback wb{ArrayView<uint32_t>(wb_memory.data(), wb_memory.size()), kWbGpu};
};

struct Rings {
  explicit Rings(Rig& rig)
      : r0(ih_ring_config(0, false), ArrayView<uint32_t>(m0.data(), m0.size()), kRing0Gpu, rig.wb, rig.mmio, &rig.doorbells),
        r1(ih_ring_config(1, false), ArrayView<uint32_t>(m1.data(), m1.size()), kRing1Gpu, rig.wb, rig.mmio, &rig.doorbells),
        r2(ih_ring_config(2, false), ArrayView<uint32_t>(m2.data(), m2.size()), kRing2Gpu, rig.wb, rig.mmio, &rig.doorbells) {
    ok = r0.init(4096) == amd_core::IhError::kNone && r1.init(4096) == amd_core::IhError::kNone && r2.init(4096) == amd_core::IhError::kNone;
  }
  std::vector<uint32_t> m0 = std::vector<uint32_t>(1024), m1 = std::vector<uint32_t>(1024), m2 = std::vector<uint32_t>(1024);
  amd_core::AmdCoreIhRing r0, r1, r2;
  bool ok = false;
};

void test_layouts() {
  CHECK(ih_layout(v(5, 0, 0)) != nullptr && ih_layout(v(5, 2, 0)) != nullptr && ih_layout(v(5, 2, 1)) != nullptr);
  CHECK(ih_layout(v(4, 0, 0)) == nullptr && ih_layout(v(6, 0, 0)) == nullptr && ih_layout(v(5, 1, 0)) == nullptr);
  for (const IpVersion oss : {v(5, 0, 3), v(5, 2, 0), v(5, 2, 1)}) {
    const amd_core::reg::IhLayout* l = ih_layout(oss);
    CHECK(l->chicken.present() && l->chicken.offset == 0x018D && l->chicken_mc_space_gpa_enable.shift == 4);
  }
  for (const IpVersion oss : {v(5, 0, 0), v(5, 2, 2), v(5, 2, 3)}) {
    const amd_core::reg::IhLayout* l = ih_layout(oss);
    CHECK(!l->chicken.present() && l->chicken_mc_space_gpa_enable.bits == 0);
  }
  const amd_core::IhRingConfig c = ih_ring_config(0, false);
  CHECK(c.index == 0 && !c.bus_address && c.use_doorbell && c.doorbell_slot == 0x178 * 2 && !c.virtual_function);
  CHECK(ih_ring_config(1, true).doorbell_slot == (0x178 + 1) * 2 && ih_ring_config(1, true).virtual_function);
}

void test_init() {
  Rig rig;
  Rings rings(rig);
  CHECK(rings.ok);
  drivertest::RegisterModel& bar = rig.nbio_fake.bar;
  // RB_USED_INT_THRESHOLD [15:12] left non-zero by firmware on both secondary rings.
  bar.poke(kIhRbCntlRing1, 0x0000F000u);
  bar.poke(kIhRbCntlRing2, 0x0000F000u);
  bar.poke(kInterruptCntl, 0x9);   // IH_DUMMY_RD_OVERRIDE [0], IH_REQ_NONSNOOP_EN [3]
  amd_core::AmdCorePciFunction function(rig.pci, PciAddress{3, 0, 0});
  AmdNavi2xIhPlatform platform(rig.nbio, kDummyPage, function);
  AmdNavi2xIh ih(rig.mmio, rig.id);
  CHECK(ih.supported());
  CHECK(ih.init(platform, &rings.r0, &rings.r1, &rings.r2, false, true) == IhStatus::kOk && ih.enabled());
  // NBIO: dummy page >> 8, the two dummy-read bits cleared, the IH doorbell range (slot 0x2F0, SIZE 2).
  CHECK_EQ(bar.peek(kInterruptCntl2), kDummyPage >> 8 & 0xFFFFFFFFu);
  CHECK_EQ(bar.peek(kInterruptCntl) & 0x9, 0);
  CHECK_EQ(bar.peek(kIhDoorbellRange), (0x2F0u << 2) | (2u << 16));
  CHECK(function.bus_master());
  // IH.
  CHECK_EQ(bar.peek(kIhDoorbellRptr), 0x2F0u | 1u << 28);
  CHECK_EQ(bar.peek(kIhRbBase), kRing0Gpu >> 8);
  CHECK((bar.peek(kIhRbCntl) & 1) != 0);   // RB_ENABLE
  CHECK_EQ(bar.peek(kIhCntl2) & 0x11F, 0x108);   // SELF_IV_FORCE_WPTR_UPDATE_TIMEOUT 8, _ENABLE [8]
  CHECK_EQ(bar.peek(kIhRbCntlRing1) & 0x0000F000u, 0);
  CHECK_EQ(bar.peek(kIhRbCntlRing2) & 0x0000F000u, 0);
  CHECK(bar.writes_to(kIhChicken).empty() && bar.writes_to(kIhChickenCore).empty());   // GPU-addressed ring: no GPA bit
  // Rings 1 and 2 absent: the thresholds are still cleared (read-modify-write).
  {
    Rig r2;
    Rings rs(r2);
    r2.nbio_fake.bar.poke(kIhRbCntlRing1, 0x0500A000u);
    r2.nbio_fake.bar.poke(kIhRbCntlRing2, 0x0500A000u);
    amd_core::AmdCorePciFunction f2(r2.pci, PciAddress{3, 0, 0});
    AmdNavi2xIhPlatform p2(r2.nbio, kDummyPage, f2);
    AmdNavi2xIh ih2(r2.mmio, r2.id);
    CHECK(ih2.init(p2, &rs.r0, nullptr, nullptr, false, true) == IhStatus::kOk);
    CHECK_EQ(r2.nbio_fake.bar.peek(kIhRbCntlRing1), 0x05000000u);   // the threshold cleared, the rest kept
    CHECK_EQ(r2.nbio_fake.bar.peek(kIhRbCntlRing2), 0x05000000u);
  }
  // 14.2 step 5.
  bar.poke(kIhClkCtrl, 0x00000123u);
  ih.set_clock_gating(false);
  CHECK_EQ(bar.peek(kIhClkCtrl), 0xFC000123u);
  const size_t writes = bar.writes_to(kIhClkCtrl).size();
  ih.set_clock_gating(false);                       // already set: no second write
  CHECK_EQ(bar.writes_to(kIhClkCtrl).size(), writes);
  ih.set_clock_gating(true);
  CHECK_EQ(bar.peek(kIhClkCtrl), 0x00000123u);
  ih.disable();
  CHECK(!ih.enabled() && (bar.peek(kIhRbCntl) & 1) == 0);
}

void test_chicken() {
  // Direct loading with a bus-addressed ring 0 on OSSSYS 5.2.1: the GPA bit at 0x048B4, never at AmdgpuCore's 0x048B0.
  for (const IpVersion oss : {v(5, 2, 1), v(5, 0, 0)}) {
    Rig rig(oss, Chip::kVanGogh);
    amd_core::IhRingConfig c = ih_ring_config(0, false);
    c.bus_address = true;
    std::vector<uint32_t> m(1024 + 2);
    amd_core::AmdCoreIhRing ring(c, ArrayView<uint32_t>(m.data(), m.size()), kRing0Gpu, rig.wb, rig.mmio, &rig.doorbells);
    CHECK(ring.init(4096) == amd_core::IhError::kNone);
    amd_core::AmdCorePciFunction function(rig.pci, PciAddress{3, 0, 0});
    AmdNavi2xIhPlatform platform(rig.nbio, kDummyPage, function);
    AmdNavi2xIh ih(rig.mmio, rig.id);
    CHECK(ih.init(platform, &ring, nullptr, nullptr, true, true) == IhStatus::kOk);
    const bool wanted = oss.minor == 2;
    CHECK_EQ(rig.nbio_fake.bar.peek(kIhChicken), wanted ? 0x10u : 0u);
    CHECK(rig.nbio_fake.bar.writes_to(kIhChickenCore).empty());
  }
}

void test_failures() {
  {
    Rig rig(v(4, 4, 0));
    Rings rings(rig);
    amd_core::AmdCorePciFunction function(rig.pci, PciAddress{3, 0, 0});
    AmdNavi2xIhPlatform platform(rig.nbio, kDummyPage, function);
    AmdNavi2xIh ih(rig.mmio, rig.id);
    CHECK(!ih.supported());
    CHECK(ih.init(platform, &rings.r0, nullptr, nullptr, false, true) == IhStatus::kUnsupported);
    CHECK(rig.nbio_fake.bar.writes().empty());
  }
  {
    Rig rig;
    amd_core::AmdCorePciFunction function(rig.pci, PciAddress{3, 0, 0});
    AmdNavi2xIhPlatform platform(rig.nbio, kDummyPage, function);
    AmdNavi2xIh ih(rig.mmio, rig.id);
    CHECK(ih.init(platform, nullptr, nullptr, nullptr, false, true) == IhStatus::kNoRing0);
  }
  {
    // The function is not on the bus: bus mastering cannot be enabled.
    Rig rig;
    Rings rings(rig);
    amd_core::AmdCorePciFunction function(rig.pci, PciAddress{9, 0, 0});
    AmdNavi2xIhPlatform platform(rig.nbio, kDummyPage, function);
    AmdNavi2xIh ih(rig.mmio, rig.id);
    CHECK(ih.init(platform, &rings.r0, nullptr, nullptr, false, true) == IhStatus::kBusMaster && !ih.enabled());
  }
  {
    // A doorbell slot NBIO cannot hold: refused, the IH left off.
    Rig rig;
    amd_core::IhRingConfig c = ih_ring_config(0, false);
    std::vector<uint32_t> m(1024);
    amd_core::AmdCoreIhRing ring(c, ArrayView<uint32_t>(m.data(), m.size()), kRing0Gpu, rig.wb, rig.mmio, &rig.doorbells);
    CHECK(ring.init(4096) == amd_core::IhError::kNone);
    amd_core::AmdCorePciFunction function(rig.pci, PciAddress{3, 0, 0});
    AmdNavi2xIhPlatform platform(rig.nbio, kDummyPage, function);
    platform.nbio_ih_doorbell_range(0x400, 2);
    CHECK(platform.range_refused());
    platform.nbio_ih_doorbell_range(0x2F0, 2);
    CHECK(!platform.range_refused());
  }
  CHECK(ih_status_name(IhStatus::kDoorbellRange)[0] != 'u');
}

void test_classify() {
  amd_core::IvEntry iv;
  iv.client = 0x14;
  const struct { uint8_t source; Navi2xIrq kind; } cp[] = {
      {181, Navi2xIrq::kCpEndOfPipe}, {183, Navi2xIrq::kCpBadOpcode}, {184, Navi2xIrq::kCpPrivilegedRegister},
      {185, Navi2xIrq::kCpPrivilegedInstruction}, {177, Navi2xIrq::kCpGeneric}, {178, Navi2xIrq::kKiqFence},
      {197, Navi2xIrq::kCpEcc}, {201, Navi2xIrq::kCpFatal}, {239, Navi2xIrq::kOther}, {224, Navi2xIrq::kOther}};
  for (const auto& e : cp) {
    iv.source = e.source;
    CHECK(classify_navi2x(iv, 4).kind == e.kind);
  }
  // SDMA: 0x08, 0x09, and on Navi 21 0x01 and 0x05.
  const uint8_t clients[4] = {0x08, 0x09, 0x01, 0x05};
  for (uint8_t i = 0; i < 4; ++i) {
    iv.client = clients[i];
    iv.source = 224;
    Navi2xIrqClass c = classify_navi2x(iv, 4);
    CHECK(c.kind == Navi2xIrq::kSdmaTrap && c.instance == i);
    for (uint8_t s : {221, 222, 223}) {
      iv.source = s;
      CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kSdmaPageFault);
    }
    for (uint8_t s : {217, 220, 245, 247}) {
      iv.source = s;
      CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kSdmaError && classify_navi2x(iv, 4).instance == i);
    }
    iv.source = 216;
    CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kOther);
    iv.source = 248;
    CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kOther);
  }
  // On a two-instance chip, 0x01 and 0x05 are not SDMA (and 0x0A was never a fourth SDMA here).
  iv.source = 224;
  iv.client = 0x01;
  CHECK(classify_navi2x(iv, 2).kind == Navi2xIrq::kOther);
  iv.client = 0x05;
  CHECK(classify_navi2x(iv, 2).kind == Navi2xIrq::kOther);
  iv.client = 0x0A;
  CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kOther);
  // VM faults: VMC = MMHUB, UTCL2 = GFXHUB; bit 7 of src_data[1] marks the retry fault.
  iv.source = 0;
  iv.client = 0x12;
  iv.data[1] = 0x80;
  Navi2xIrqClass c = classify_navi2x(iv, 4);
  CHECK(c.kind == Navi2xIrq::kVmFault && c.instance == 1 && c.retry);
  iv.client = 0x1B;
  iv.data[1] = 0;
  c = classify_navi2x(iv, 4);
  CHECK(c.kind == Navi2xIrq::kVmFault && c.instance == 0 && !c.retry);
  iv.source = 1;
  CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kOther);
  iv.client = 0x17;
  iv.source = 0;
  CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kDfEcc);
  iv.client = 0x00;
  iv.source = amd_core::ih_source::kIhSelf;
  CHECK(classify_navi2x(iv, 4).kind == Navi2xIrq::kIhSelf);
  // Every client/source pair classifies without reading outside the tables.
  for (uint32_t client = 0; client < 256; ++client)
    for (uint32_t source = 0; source < 256; ++source) {
      iv.client = static_cast<uint8_t>(client);
      iv.source = static_cast<uint8_t>(source);
      CHECK(classify_navi2x(iv, 4).instance < 4);
    }
}

void test_cp_enables() {
  drivertest::RegisterModel bar("bar", 0x80000);
  drivertest::FakeDriverTime time;
  amd_core::AmdCoreMmio mmio(bar, time);
  AmdNavi2xGfx gfx(mmio, *chip_info(Chip::kNavi21));
  bar.poke(0x0C1A8, 0x00000100u);   // RESUME_INT_ENABLE kept
  set_cp_fault_interrupts(gfx, true);
  CHECK_EQ(bar.peek(0x0C1A8), 0x01C00100u);   // PRIV_INSTR 22, PRIV_REG 23, OPCODE_ERROR 24
  CHECK_EQ(bar.peek(0x0C1AC), 0x01C00000u);
  for (uint64_t at : {0x0C214ull, 0x0C218ull, 0x0C21Cull, 0x0C220ull}) CHECK_EQ(bar.peek(at), 0x01800000u);
  CHECK(bar.writes_to(0x0C224).empty());   // ME 2 untouched
  set_cp_fault_interrupts(gfx, false);
  CHECK_EQ(bar.peek(0x0C1A8), 0x00000100u);
  CHECK_EQ(bar.peek(0x0C220), 0);
  CHECK(set_cp_end_of_pipe_interrupt(gfx, 0, 1, true));
  CHECK_EQ(bar.peek(0x0C1AC), 1u << 26);
  CHECK(set_cp_end_of_pipe_interrupt(gfx, 1, 3, true));
  CHECK_EQ(bar.peek(0x0C220), 1u << 26);
  CHECK(set_cp_end_of_pipe_interrupt(gfx, 1, 3, false));
  CHECK_EQ(bar.peek(0x0C220), 0);
  CHECK(!set_cp_end_of_pipe_interrupt(gfx, 0, 2, true));
  CHECK(!set_cp_end_of_pipe_interrupt(gfx, 1, 4, true));
  CHECK(!set_cp_end_of_pipe_interrupt(gfx, 2, 0, true));
}

}  // namespace

int main() {
  test_layouts();
  test_init();
  test_chicken();
  test_failures();
  test_classify();
  test_cp_enables();
  if (g_failed) {
    printf("AmdNavi2xIrqTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xIrqTest: all passed\n");
  return 0;
}
