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

// Host test of the GFX9 common block (docs/Hardware/AMD/Vega.md 7.1, 7.1a, 10.4, 15.2, 15.6) against the register BAR model and the
// SMN model behind PCIE_INDEX2/PCIE_DATA2: the per-version init registers, the HDP remap and MMIO flush, the doorbell aperture, the
// SDMA / IH / MMSCH ranges of every layout (Arcturus and Aldebaran engine registers included), the self-ring, the IH interrupt
// control, BIF_FB_EN, the doorbell interrupt, the RAS vector, PCIE_BIF RAS counting and its interrupt path, NBIO 6.1 clock gating,
// hw_init / fini / resume with the aborted-S3 reset, a dead device, and several threads using the block at once.
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Smn.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Nbio.hpp"

using namespace hardware::amd_gfx9;
using namespace hardware::amd_gfx9::nbio_reg;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9Smn;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t nb(uint32_t index) { return 4 * (uint64_t{0x0D20} + index); }   // NBIO segment 2 byte offset

struct Rig {
  explicit Rig(Chip chip = Chip::kVega10, bool vf = false) : smn(gpu.bar), mmio(gpu.bar, time), nbio(mmio, chip, bases(chip), vf) {}
  FakeAmdGfx9Gpu gpu;
  FakeAmdGfx9Smn smn;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdGfx9Nbio nbio;
};

class FakeReset final : public INbioAsicReset {
 public:
  bool reset_asic() override {
    ++calls;
    return succeed;
  }
  bool succeed = true;
  int calls = 0;
};

void test_families() {
  CHECK(nbio_family(Chip::kVega10) == NbioFamily::kNbio61);
  CHECK(nbio_family(Chip::kVega12) == NbioFamily::kNbio61);   // NBIO 6.2.0 runs the 6.1 code
  CHECK(nbio_family(Chip::kVega20) == NbioFamily::kNbio74);
  CHECK(nbio_family(Chip::kArcturus) == NbioFamily::kNbio74);
  CHECK(nbio_family(Chip::kAldebaran) == NbioFamily::kNbio74);
  CHECK(nbio_family(Chip::kRaven) == NbioFamily::kNbio70);
  CHECK(nbio_family(Chip::kPicasso) == NbioFamily::kNbio70);
  CHECK(nbio_family(Chip::kRaven2) == NbioFamily::kNbio70);
  CHECK(nbio_family(Chip::kRenoir) == NbioFamily::kNbio70);   // NBIO 2.5.0 runs the 7.0 code
  CHECK(nbio_family(Chip::kGreenSardine) == NbioFamily::kNbio70);
}

void test_init_registers() {
  // NBIO 6.1: bits 27 and 28 of PCIE_CONFIG_CNTL are set; PCIE_CI_CNTL already has bit 8, so it is not written.
  Rig rig;
  rig.smn.set(kSmnPcieConfigCntl, 0x00000011);
  rig.smn.set(kSmnPcieCiCntl, 0x00000100);
  CHECK(rig.nbio.init_registers() == NbioStatus::kOk);
  CHECK_EQ(rig.smn.value(kSmnPcieConfigCntl), 0x18000011u);
  CHECK(rig.smn.writes_to(kSmnPcieConfigCntl).size() == 1);
  CHECK(rig.smn.writes_to(kSmnPcieCiCntl).empty());
  CHECK_EQ(rig.smn.read_count(kSmnPcieCiCntl), 1u);
  // A second init changes nothing and writes nothing.
  rig.smn.clear_log();
  CHECK(rig.nbio.init_registers() == NbioStatus::kOk);
  CHECK(rig.smn.writes().empty());
  // Vega 12 (NBIO 6.2) the same.
  Rig v12(Chip::kVega12);
  CHECK(v12.nbio.init_registers() == NbioStatus::kOk);
  CHECK_EQ(v12.smn.value(kSmnPcieConfigCntl), 0x18000000u);
  CHECK_EQ(v12.smn.value(kSmnPcieCiCntl), 0x100u);

  // NBIO 7.4.4 (Aldebaran): BACO_EN and BACO_DUMMY_EN cleared, other bits kept.
  Rig alde(Chip::kAldebaran);
  alde.gpu.bar.poke(nb(kBacoCntl), 0x105);
  alde.gpu.bar.clear_log();
  CHECK(alde.nbio.init_registers() == NbioStatus::kOk);
  CHECK(alde.gpu.bar.writes_to(nb(kBacoCntl)) == std::vector<uint64_t>{0x100});
  alde.gpu.bar.clear_log();
  CHECK(alde.nbio.init_registers() == NbioStatus::kOk);   // already clear: no write
  CHECK(alde.gpu.bar.writes_to(nb(kBacoCntl)).empty());
  Rig alde_vf(Chip::kAldebaran, true);
  alde_vf.gpu.bar.poke(nb(kBacoCntl), 0x5);
  CHECK(alde_vf.nbio.init_registers() == NbioStatus::kOk);
  CHECK_EQ(alde_vf.gpu.bar.peek(nb(kBacoCntl)), 0x5u);
  // NBIO 7.4.0 and 7.0: no init writes at all (no SMN, no BACO_CNTL).
  for (Chip chip : {Chip::kVega20, Chip::kArcturus, Chip::kRaven, Chip::kRenoir}) {
    Rig other(chip);
    other.gpu.bar.poke(nb(kBacoCntl), 0x5);
    other.gpu.bar.clear_log();
    CHECK(other.nbio.init_registers() == NbioStatus::kOk);
    CHECK(other.gpu.bar.writes().empty());
    CHECK(other.smn.writes().empty());
  }
}

void test_hdp_remap_and_flush() {
  Rig rig;
  rig.gpu.bar.poke(nb(kConfigMemsize), 8192);
  rig.nbio.remap_hdp(4096);
  CHECK(rig.nbio.hdp_remapped());
  CHECK(rig.gpu.bar.wrote_exactly({{nb(kRemapHdpMemFlushCntl), 0x7F000}, {nb(kRemapHdpRegFlushCntl), 0x7F004}}));
  rig.gpu.bar.clear_log();
  rig.nbio.hdp_flush();
  CHECK(rig.gpu.bar.wrote_exactly({{0x7F000, 0}}));
  CHECK_EQ(rig.gpu.bar.read_count(nb(kConfigMemsize)), 1u);   // the posting read
  CHECK_EQ(rig.nbio.config_memsize_mib(), 8192u);
  CHECK_EQ(rig.nbio.hdp_flush_req_byte(), nb(kGpuHdpFlushReq));
  CHECK_EQ(rig.nbio.hdp_flush_done_byte(), nb(kGpuHdpFlushDone));

  // Larger CPU pages, or a VF: no remap; the flush uses HDP_MEM_COHERENCY_FLUSH_CNTL.
  Rig big;
  big.nbio.remap_hdp(16384);
  CHECK(!big.nbio.hdp_remapped());
  CHECK(big.gpu.bar.writes().empty());
  big.nbio.hdp_flush();
  CHECK(big.gpu.bar.wrote_exactly({{nb(kHdpMemCoherencyFlushCntl), 0}}));
  Rig vf(Chip::kVega10, true);
  vf.nbio.remap_hdp(4096);
  CHECK(!vf.nbio.hdp_remapped());
  CHECK(vf.gpu.bar.writes().empty());

  // 10.4: which parts flush at all.
  CHECK(hdp_flush_needed(Chip::kVega10, true, false, false));
  CHECK(!hdp_flush_needed(Chip::kRaven, true, false, false));
  CHECK(hdp_flush_needed(Chip::kRaven, true, true, false));     // passed through to a VM
  CHECK(hdp_flush_needed(Chip::kRaven, false, false, false));   // an APU on another CPU architecture
  CHECK(!hdp_flush_needed(Chip::kAldebaran, true, false, true));

  // Ring bits.
  CHECK(hdp_flush_bit(HdpFlushClient::kGraphics, 0) && *hdp_flush_bit(HdpFlushClient::kGraphics, 0) == 1u);
  CHECK(*hdp_flush_bit(HdpFlushClient::kGraphics, 1) == 2u);
  CHECK(!hdp_flush_bit(HdpFlushClient::kGraphics, 2));
  CHECK(*hdp_flush_bit(HdpFlushClient::kCompute, 0) == 4u);
  CHECK(*hdp_flush_bit(HdpFlushClient::kCompute, 3) == 0x20u);
  CHECK(!hdp_flush_bit(HdpFlushClient::kCompute, 4));
  CHECK(*hdp_flush_bit(HdpFlushClient::kKiq, 0) == 0x200u);
  CHECK(*hdp_flush_bit(HdpFlushClient::kSdma, 0) == 0x400u);
  CHECK(*hdp_flush_bit(HdpFlushClient::kSdma, 1) == 0x800u);
  CHECK(!hdp_flush_bit(HdpFlushClient::kSdma, 2));   // would be a firmware-reserved bit
}

void test_doorbell_aperture_and_fb() {
  Rig rig;
  rig.gpu.bar.poke(nb(kDoorbellAperEn), 0x10);
  rig.nbio.enable_doorbell_aperture(true);
  CHECK_EQ(rig.gpu.bar.peek(nb(kDoorbellAperEn)), 0x11u);
  rig.nbio.enable_doorbell_aperture(false);
  CHECK_EQ(rig.gpu.bar.peek(nb(kDoorbellAperEn)), 0x10u);
  rig.nbio.set_fb_access(true);
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifFbEn)), 3u);
  rig.nbio.set_fb_access(false);
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifFbEn)), 0u);
}

void test_sdma_ranges() {
  {
    Rig rig;   // Vega 10 layout: SIZE 4
    CHECK(rig.nbio.program_sdma_doorbell_ranges() == NbioStatus::kOk);
    CHECK(rig.gpu.bar.wrote_exactly({{nb(0x1D0), (0xF0u << 1) << 2 | 4u << 16}, {nb(0x1D1), (0xF2u << 1) << 2 | 4u << 16}}));
  }
  {
    Rig rig(Chip::kRaven);   // one engine
    CHECK(rig.nbio.program_sdma_doorbell_ranges() == NbioStatus::kOk);
    CHECK(rig.gpu.bar.wrote_exactly({{nb(0x1D0), 0x780u | 4u << 16}}));
    CHECK(rig.nbio.set_sdma_doorbell_range(1, 0x10, 4) == NbioStatus::kAbsent);
  }
  {
    Rig rig(Chip::kVega20);   // Vega 20 layout: SIZE 20
    CHECK(rig.nbio.program_sdma_doorbell_ranges() == NbioStatus::kOk);
    CHECK(rig.gpu.bar.wrote_exactly({{nb(0x1D0), 0x800u | 20u << 16}, {nb(0x1D1), 0x850u | 20u << 16}}));
  }
  {
    Rig rig(Chip::kArcturus);   // eight engines; 2-7 at SDMA0 + engine + 4
    CHECK(rig.nbio.program_sdma_doorbell_ranges() == NbioStatus::kOk);
    std::vector<drivertest::RegisterModel::Write> want;
    for (uint32_t e = 0; e < 8; ++e) {
      const uint32_t index = e == 0 ? 0x1D0 : e == 1 ? 0x1D1 : 0x1D0 + e + 4;
      want.push_back({nb(index), ((0x100u + 10 * e) << 1) << 2 | 20u << 16});
    }
    CHECK(rig.gpu.bar.wrote_exactly(want));
    CHECK(*rig.nbio.sdma_doorbell_range_index(7) == 0x1DBu);
  }
  {
    Rig rig(Chip::kAldebaran);   // five engines; engine 4 at SDMA0 + 9
    CHECK(rig.nbio.program_sdma_doorbell_ranges() == NbioStatus::kOk);
    const uint32_t index[5] = {0x1D0, 0x1D1, 0x1D6, 0x1D7, 0x1D9};
    std::vector<drivertest::RegisterModel::Write> want;
    for (uint32_t e = 0; e < 5; ++e) want.push_back({nb(index[e]), ((0x100u + 10 * e) << 1) << 2 | 20u << 16});
    CHECK(rig.gpu.bar.wrote_exactly(want));
    CHECK(!rig.nbio.sdma_doorbell_range_index(5));
  }
  {
    Rig vf(Chip::kVega10, true);   // the host programs them
    CHECK(vf.nbio.program_sdma_doorbell_ranges() == NbioStatus::kOk);
    CHECK(vf.gpu.bar.writes().empty());
  }
  // Values that do not fit, size 0 disables (offset kept).
  Rig rig;
  CHECK(rig.nbio.set_sdma_doorbell_range(0, 0x400, 4) == NbioStatus::kBadValue);
  CHECK(rig.nbio.set_sdma_doorbell_range(0, 0x10, 32) == NbioStatus::kBadValue);
  CHECK(rig.nbio.set_sdma_doorbell_range(2, 0x10, 4) == NbioStatus::kAbsent);
  CHECK(rig.gpu.bar.writes().empty());
  CHECK(rig.nbio.set_sdma_doorbell_range(0, 0x3FF, 31) == NbioStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(nb(0x1D0)), 0x3FFu << 2 | 31u << 16);
  CHECK(rig.nbio.set_sdma_doorbell_range(0, 0, 0) == NbioStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(nb(0x1D0)), 0x3FFu << 2);
}

void test_ih_and_mmsch_ranges() {
  {
    Rig rig;   // NBIO 6.1: SIZE 6
    CHECK(rig.nbio.set_ih_doorbell_range(0xF4, true) == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kIhDoorbellRange)), (0xF4u << 1) << 2 | 6u << 16);
    CHECK(rig.nbio.set_ih_doorbell_range(0xF4, false) == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kIhDoorbellRange)), (0xF4u << 1) << 2);
    CHECK(rig.nbio.set_mmsch_doorbell_range(0, 0x1F0, 8) == NbioStatus::kAbsent);
  }
  {
    Rig rig(Chip::kRenoir);   // NBIO 7.0 code: SIZE 2
    CHECK(rig.nbio.set_ih_doorbell_range(0xF4, true) == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kIhDoorbellRange)), 0x7A0u | 2u << 16);
    CHECK(rig.nbio.set_mmsch_doorbell_range(0, 0x1F0, 8) == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kMmsch0DoorbellRange)), 0x1F0u << 2 | 8u << 16);
    CHECK(rig.nbio.set_mmsch_doorbell_range(1, 0x1F8, 8) == NbioStatus::kAbsent);
  }
  {
    Rig rig(Chip::kVega20);   // NBIO 7.4: SIZE 8
    CHECK(rig.nbio.set_ih_doorbell_range(0x178, true) == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kIhDoorbellRange)), (0x178u << 1) << 2 | 8u << 16);
  }
  {
    Rig rig(Chip::kArcturus);
    CHECK(rig.nbio.set_mmsch_doorbell_range(1, 0x318, 8) == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kMmsch1DoorbellRange)), 0x318u << 2 | 8u << 16);
    CHECK(rig.nbio.set_mmsch_doorbell_range(2, 0x318, 8) == NbioStatus::kAbsent);
  }
  {
    Rig rig(Chip::kAldebaran);
    CHECK(rig.nbio.set_mmsch_doorbell_range(1, 0x318, 8) == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kMmsch1DoorbellRangeAldebaran)), 0x318u << 2 | 8u << 16);
  }
  {
    Rig vf(Chip::kVega20, true);
    CHECK(vf.nbio.set_ih_doorbell_range(0x178, true) == NbioStatus::kOk);
    CHECK(vf.gpu.bar.writes().empty());
  }
}

void test_selfring_and_interrupt_control() {
  for (Chip chip : {Chip::kVega10, Chip::kVega20}) {
    Rig rig(chip);
    CHECK(rig.nbio.set_selfring_aperture(true, 0x1234567000ull) == NbioStatus::kOk);
    CHECK(rig.gpu.bar.wrote_exactly({{nb(kSelfringBaseLow), 0x34567000}, {nb(kSelfringBaseHigh), 0x12}, {nb(kSelfringCntl), 0x3}}));
    rig.gpu.bar.clear_log();
    CHECK(rig.nbio.set_selfring_aperture(false, 0) == NbioStatus::kOk);
    CHECK(rig.gpu.bar.wrote_exactly({{nb(kSelfringCntl), 0}}));
  }
  Rig raven(Chip::kRaven);
  CHECK(raven.nbio.set_selfring_aperture(true, 0x1000) == NbioStatus::kAbsent);
  CHECK(raven.gpu.bar.writes().empty());

  Rig rig;
  rig.gpu.bar.poke(nb(kInterruptCntl), 0xFF);
  CHECK(rig.nbio.program_interrupt_control(0x123456700ull) == NbioStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(nb(kInterruptCntl2)), 0x1234567u);
  CHECK_EQ(rig.gpu.bar.peek(nb(kInterruptCntl)), 0xF6u);
  rig.gpu.bar.clear_log();
  CHECK(rig.nbio.program_interrupt_control(0x1000080ull) == NbioStatus::kBadValue);   // not 256-byte aligned
  CHECK(rig.nbio.program_interrupt_control(uint64_t{1} << 40) == NbioStatus::kBadValue);
  CHECK(rig.gpu.bar.writes().empty());
}

// BIF_DOORBELL_INT_CNTL: status bits 0-2 read-only, a 1 in CLEAR bits 16-18 clears the matching status bit and is not stored.
void model_doorbell_int_cntl(Rig& rig, uint64_t byte) {
  rig.gpu.bar.define(byte).read_only(0x7).on_write([&rig, byte](uint64_t v) {
    uint64_t now = rig.gpu.bar.peek(byte);
    now &= ~((v >> 16) & 0x7);
    now &= ~uint64_t{0x70000};
    rig.gpu.bar.poke(byte, now);
  });
}

void test_doorbell_interrupt_and_vector() {
  Rig rig(Chip::kVega20);
  model_doorbell_int_cntl(rig, nb(kBifDoorbellIntCntl));
  rig.gpu.bar.poke(nb(kBifDoorbellIntCntl), 0x01000006);   // disabled, two RAS events pending
  CHECK(rig.nbio.set_doorbell_interrupt(true) == NbioStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifDoorbellIntCntl)), 0x6u);   // the pending events were not cleared by the RMW
  CHECK((rig.gpu.bar.writes_to(nb(kBifDoorbellIntCntl)).back() & kDoorbellIntClearBits) == 0);
  CHECK(rig.nbio.set_doorbell_interrupt(false) == NbioStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifDoorbellIntCntl)), 0x01000006u);
  Rig raven(Chip::kRaven);
  CHECK(raven.nbio.set_doorbell_interrupt(true) == NbioStatus::kAbsent);
  Rig alde(Chip::kAldebaran);
  CHECK(alde.nbio.set_doorbell_interrupt(false) == NbioStatus::kOk);
  CHECK_EQ(alde.gpu.bar.peek(nb(kBifDoorbellIntCntlAldebaran)), kDoorbellIntDisable);

  rig.gpu.bar.poke(nb(kBifIntrCntl), 0x3);
  CHECK(rig.nbio.select_ras_interrupt_vector() == NbioStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifIntrCntl)), 0x2u);
  alde.gpu.bar.poke(nb(kBifIntrCntlAldebaran), 0x1);
  CHECK(alde.nbio.select_ras_interrupt_vector() == NbioStatus::kOk);
  CHECK_EQ(alde.gpu.bar.peek(nb(kBifIntrCntlAldebaran)), 0u);
  Rig vf(Chip::kVega20, true);
  CHECK(vf.nbio.select_ras_interrupt_vector() == NbioStatus::kVirtualFunction);
  Rig v10;
  CHECK(v10.nbio.select_ras_interrupt_vector() == NbioStatus::kAbsent);
}

void ras_registers(Rig& rig, uint32_t global_address, uint32_t parity_address) {
  rig.smn.write_one_to_clear(global_address);
  rig.smn.write_one_to_clear(parity_address);
  rig.smn.write_one_to_clear(kSmnBiflRasCentralStatus, 1u << 30);
}

void test_ras_query() {
  {
    Rig rig(Chip::kVega20);
    ras_registers(rig, kSmnRasGlobalStatusLo, kSmnParityErrorStatusUncorrGrp2);
    rig.smn.set(kSmnRasGlobalStatusLo, 0x5);   // correctable and fatal
    rig.smn.set(kSmnParityErrorStatusUncorrGrp2, 0xABC);
    rig.smn.set(kSmnBiflRasCentralStatus, 0x40000010);
    rig.smn.set(kSmnIohcInterruptEoi, 0x10);
    NbioRasCounts counts;
    CHECK(rig.nbio.query_ras_errors(&counts) == NbioStatus::kOk);
    CHECK_EQ(counts.correctable, 1u);
    CHECK_EQ(counts.uncorrectable, 1u);
    const std::vector<std::pair<uint32_t, uint32_t>> want = {{kSmnRasGlobalStatusLo, 0x5},
                                                             {kSmnParityErrorStatusUncorrGrp2, 0xABC},
                                                             {kSmnBiflRasCentralStatus, 0x40000010},
                                                             {kSmnIohcInterruptEoi, 0x11}};
    CHECK(rig.smn.writes() == want);
    CHECK_EQ(rig.smn.value(kSmnRasGlobalStatusLo), 0u);
    CHECK_EQ(rig.smn.value(kSmnParityErrorStatusUncorrGrp2), 0u);
    CHECK_EQ(rig.smn.value(kSmnBiflRasCentralStatus), 0x10u);
    // Cleared now: a second query counts nothing and writes nothing.
    rig.smn.clear_log();
    CHECK(rig.nbio.query_ras_errors(&counts) == NbioStatus::kOk);
    CHECK_EQ(counts.correctable, 1u);
    CHECK_EQ(counts.uncorrectable, 1u);
    CHECK(rig.smn.writes().empty());
    CHECK_EQ(rig.smn.read_count(kSmnBiflRasCentralStatus), 0u);
  }
  {
    // Non-fatal only: not counted, the global status is cleared, the parity status is not; no controller interrupt, no EOI.
    Rig rig(Chip::kArcturus);
    ras_registers(rig, kSmnRasGlobalStatusLo, kSmnParityErrorStatusUncorrGrp2);
    rig.smn.set(kSmnRasGlobalStatusLo, 0x2);
    rig.smn.set(kSmnParityErrorStatusUncorrGrp2, 0x1);
    NbioRasCounts counts;
    CHECK(rig.nbio.query_ras_errors(&counts) == NbioStatus::kOk);
    CHECK_EQ(counts.correctable + counts.uncorrectable, 0u);
    const std::vector<std::pair<uint32_t, uint32_t>> want = {{kSmnRasGlobalStatusLo, 0x2}};
    CHECK(rig.smn.writes() == want);
    CHECK_EQ(rig.smn.value(kSmnParityErrorStatusUncorrGrp2), 1u);
  }
  {
    // Aldebaran's addresses.
    Rig rig(Chip::kAldebaran);
    ras_registers(rig, kSmnRasGlobalStatusLoAldebaran, kSmnParityErrorStatusUncorrGrp2Aldebaran);
    rig.smn.set(kSmnRasGlobalStatusLoAldebaran, 0x1);
    rig.smn.set(kSmnRasGlobalStatusLo, 0x4);   // the Vega 20 address must not be read
    NbioRasCounts counts;
    CHECK(rig.nbio.query_ras_errors(&counts) == NbioStatus::kOk);
    CHECK_EQ(counts.correctable, 1u);
    CHECK_EQ(counts.uncorrectable, 0u);
    CHECK_EQ(rig.smn.read_count(kSmnRasGlobalStatusLo), 0u);
    CHECK_EQ(rig.smn.value(kSmnRasGlobalStatusLoAldebaran), 0u);
  }
  NbioRasCounts counts;
  Rig vf(Chip::kVega20, true);
  CHECK(vf.nbio.query_ras_errors(&counts) == NbioStatus::kVirtualFunction);
  Rig v10;
  CHECK(v10.nbio.query_ras_errors(&counts) == NbioStatus::kAbsent);
  Rig dead(Chip::kVega20);
  dead.gpu.bar.set_dead(true);
  CHECK(dead.nbio.query_ras_errors(&counts) == NbioStatus::kSmnFailed);
  CHECK_EQ(counts.correctable + counts.uncorrectable, 0u);
}

void test_ras_interrupt() {
  Rig rig(Chip::kVega20);
  model_doorbell_int_cntl(rig, nb(kBifDoorbellIntCntl));
  ras_registers(rig, kSmnRasGlobalStatusLo, kSmnParityErrorStatusUncorrGrp2);
  rig.smn.set(kSmnRasGlobalStatusLo, 0x4);
  rig.gpu.bar.poke(nb(kBifDoorbellIntCntl), 0x2);   // controller interrupt
  NbioRasCounts counts;
  NbioRasEvents events;
  CHECK(rig.nbio.handle_ras_interrupt(&counts, &events) == NbioStatus::kOk);
  CHECK(events.controller && !events.athub && events.fatal());
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifDoorbellIntCntl)), 0u);
  CHECK(rig.gpu.bar.writes_to(nb(kBifDoorbellIntCntl)) == std::vector<uint64_t>{0x2 | kDoorbellIntRasCntlrClear});
  CHECK_EQ(counts.uncorrectable, 1u);

  // ATHUB event: cleared, sent to the global handler, no counting (no SMN access).
  rig.smn.clear_log();
  rig.gpu.bar.poke(nb(kBifDoorbellIntCntl), 0x4);
  CHECK(rig.nbio.handle_ras_interrupt(&counts, &events) == NbioStatus::kOk);
  CHECK(!events.controller && events.athub && events.fatal());
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifDoorbellIntCntl)), 0u);
  CHECK_EQ(rig.smn.read_count(kSmnRasGlobalStatusLo), 0u);

  // Nothing pending.
  rig.gpu.bar.clear_log();
  CHECK(rig.nbio.handle_ras_interrupt(&counts, &events) == NbioStatus::kOk);
  CHECK(!events.fatal());
  CHECK(rig.gpu.bar.writes().empty());

  rig.gpu.bar.set_dead(true);
  CHECK(rig.nbio.handle_ras_interrupt(&counts, &events) == NbioStatus::kSmnFailed);
  CHECK(!events.fatal());
}

void test_clock_gating() {
  Rig rig;
  rig.smn.set(kSmnCpmControl, 0x8);
  CHECK(rig.nbio.set_medium_grain_clock_gating(true) == NbioStatus::kOk);
  CHECK_EQ(rig.smn.value(kSmnCpmControl), 0x8u | kCpmControlGateBits);
  rig.smn.clear_log();
  CHECK(rig.nbio.set_medium_grain_clock_gating(true) == NbioStatus::kOk);   // unchanged: no write
  CHECK(rig.smn.writes().empty());
  CHECK(rig.nbio.set_medium_grain_clock_gating(false) == NbioStatus::kOk);
  CHECK_EQ(rig.smn.value(kSmnCpmControl), 0x8u);
  rig.smn.set(kSmnPcieCntl2, 0x1);
  CHECK(rig.nbio.set_light_sleep(true) == NbioStatus::kOk);
  CHECK_EQ(rig.smn.value(kSmnPcieCntl2), 0xD0001u);
  CHECK(rig.nbio.set_light_sleep(false) == NbioStatus::kOk);
  CHECK_EQ(rig.smn.value(kSmnPcieCntl2), 0x1u);
  Rig v12(Chip::kVega12);
  CHECK(v12.nbio.set_medium_grain_clock_gating(true) == NbioStatus::kOk);
  CHECK_EQ(v12.smn.value(kSmnCpmControl), kCpmControlGateBits);
  for (Chip chip : {Chip::kRaven, Chip::kVega20}) {
    Rig other(chip);
    CHECK(other.nbio.set_medium_grain_clock_gating(true) == NbioStatus::kAbsent);
    CHECK(other.nbio.set_light_sleep(true) == NbioStatus::kAbsent);
    CHECK(other.smn.writes().empty());
  }
}

void test_init_fini_resume() {
  {
    Rig rig;
    CHECK(rig.nbio.hw_init(NbioInitParams{}) == NbioStatus::kOk);
    CHECK(rig.gpu.bar.wrote_in_order({{nb(kRemapHdpMemFlushCntl), 0x7F000},
                                      {nb(kRemapHdpRegFlushCntl), 0x7F004},
                                      {nb(kDoorbellAperEn), 1},
                                      {nb(0x1D0), 0x40780},
                                      {nb(0x1D1), 0x40790}}));
    CHECK_EQ(rig.smn.value(kSmnPcieConfigCntl), 0x18000000u);
    // The SMN accesses came before the first BAR register write of step 2.
    rig.gpu.bar.clear_log();
    CHECK(rig.nbio.set_selfring_aperture(true, 0x8000000000ull) == NbioStatus::kOk);
    CHECK(rig.nbio.hw_fini() == NbioStatus::kOk);
    CHECK_EQ(rig.gpu.bar.peek(nb(kDoorbellAperEn)) & 1, 0u);
    CHECK_EQ(rig.gpu.bar.peek(nb(kSelfringCntl)), 0u);
    CHECK(rig.nbio.suspend() == NbioStatus::kOk);
  }
  {
    Rig raven(Chip::kRaven);
    CHECK(raven.nbio.hw_fini() == NbioStatus::kOk);
    CHECK(raven.gpu.bar.writes_to(nb(kSelfringCntl)).empty());
  }
  // Resume after an aborted S3: reset, then hw_init.
  Identity v10{Chip::kVega10, 0x687F, 1, 0xC1, 0, 0};
  {
    Rig rig;
    FakeReset reset;
    bool performed = false;
    CHECK(rig.nbio.resume(NbioInitParams{}, true, v10, &reset, &performed) == NbioStatus::kOk);
    CHECK(performed);
    CHECK_EQ(reset.calls, 1);
    CHECK_EQ(rig.gpu.bar.peek(nb(kDoorbellAperEn)), 1u);
    FakeReset again;
    CHECK(rig.nbio.resume(NbioInitParams{}, false, v10, &again, &performed) == NbioStatus::kOk);
    CHECK(!performed);
    CHECK_EQ(again.calls, 0);
  }
  {
    Rig rig;
    FakeReset reset;
    reset.succeed = false;
    bool performed = true;
    CHECK(rig.nbio.resume(NbioInitParams{}, true, v10, &reset, &performed) == NbioStatus::kResetFailed);
    CHECK(!performed);
    CHECK(rig.gpu.bar.writes().empty());   // nothing initialised after a failed reset
    CHECK(rig.nbio.resume(NbioInitParams{}, true, v10, nullptr, &performed) == NbioStatus::kResetFailed);
  }
  {
    // Device 0x15DD never resets (15.6): resume goes straight to hw_init.
    Rig rig(Chip::kRaven);
    FakeReset reset;
    bool performed = true;
    Identity raven{Chip::kRaven, 0x15DD, 0, 0xC2, 0, 0};
    CHECK(rig.nbio.resume(NbioInitParams{}, true, raven, &reset, &performed) == NbioStatus::kOk);
    CHECK(!performed);
    CHECK_EQ(reset.calls, 0);
    // 0x15D8 with rev_id >= 8 resets on an aborted S3.
    Rig r2(Chip::kRaven2);
    Identity raven2{Chip::kRaven2, 0x15D8, 8, 0xC1, 0, 0};
    CHECK(r2.nbio.resume(NbioInitParams{}, true, raven2, &reset, &performed) == NbioStatus::kOk);
    CHECK(performed);
    CHECK_EQ(reset.calls, 1);
  }
}

void test_dead_device() {
  Rig rig;
  rig.gpu.bar.set_dead(true);
  // Every SMN register reads all-ones; setting bits that read as set writes nothing.
  CHECK(rig.nbio.init_registers() == NbioStatus::kOk);
  CHECK(rig.smn.writes().empty());
  CHECK_EQ(rig.nbio.config_memsize_mib(), 0xFFFFFFFFu);
}

void test_threads() {
  Rig rig(Chip::kVega20);
  model_doorbell_int_cntl(rig, nb(kBifDoorbellIntCntl));
  ras_registers(rig, kSmnRasGlobalStatusLo, kSmnParityErrorStatusUncorrGrp2);
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t) {
    threads.emplace_back([&rig, t] {
      for (int i = 0; i < 200; ++i) {
        if (t == 0) rig.gpu.bar.poke_bits(nb(kBifDoorbellIntCntl), 0x2);
        NbioRasCounts counts;
        NbioRasEvents events;
        if ((t & 1) == 0) {
          (void)rig.nbio.handle_ras_interrupt(&counts, &events);
        } else {
          (void)rig.nbio.set_doorbell_interrupt((i & 1) == 0);
          (void)rig.nbio.query_ras_errors(&counts);
        }
        rig.nbio.hdp_flush();
      }
    });
  }
  for (std::thread& t : threads) t.join();
  NbioRasCounts counts;
  NbioRasEvents events;
  CHECK(rig.nbio.handle_ras_interrupt(&counts, &events) == NbioStatus::kOk);
  CHECK(rig.nbio.set_doorbell_interrupt(true) == NbioStatus::kOk);
  CHECK_EQ(rig.gpu.bar.peek(nb(kBifDoorbellIntCntl)), 0u);
  CHECK(rig.gpu.bar.violations().empty());
}

}  // namespace

int main() {
  test_families();
  test_init_registers();
  test_hdp_remap_and_flush();
  test_doorbell_aperture_and_fb();
  test_sdma_ranges();
  test_ih_and_mmsch_ranges();
  test_selfring_and_interrupt_control();
  test_doorbell_interrupt_and_vector();
  test_ras_query();
  test_ras_interrupt();
  test_clock_gating();
  test_init_fini_resume();
  test_dead_device();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9NbioTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9NbioTest: all passed\n");
  return 0;
}
