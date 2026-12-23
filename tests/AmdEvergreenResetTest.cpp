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

// Hang detection and reset (docs/Hardware/AMD/EvergreenNorthernIslands.md 15.1 - 15.3, 6.2) against the register model: every status
// bit of the reset mask on both paths, the display hang test, the soft-reset register sequence with its read-backs, the PCI
// configuration reset with the clock bypass and its failure paths, and the reset policy with the BIOS "engine hung" flag.
#include <stdint.h>
#include <stdio.h>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenReset.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kCayman = 0x6718, kSumo = 0x9640;
constexpr uint32_t kGrbmStatus = 0x8010, kSrbmStatus = 0xE50, kSrbmStatus2 = 0xEC4, kDmaStatus = 0xD034, kVmL2Status = 0x140C;
constexpr uint32_t kGrbmSoftReset = 0x8020, kSrbmSoftReset = 0xE60, kCpMeCntl = 0x86D8, kDmaRbCntl = 0xD000;
constexpr uint32_t kCrtcControl = 0x6E70, kCrtcHvCount = 0x6EA0, kBiosScratch3 = 0x1730, kHung = 0x20000000;
constexpr uint32_t kConfigMemsize = 0x5428, kSpllFuncCntl2 = 0x604, kSpllStatus = 0x60C, kMpllCntlMode = 0x61C, kRlcCntl = 0x3F00;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// An idle GPU: both DMA engines report idle.
void idle(FakeAmdEvergreenGpu& gpu) {
  gpu.mmio.poke(kDmaStatus, 1);
  gpu.mmio.poke(kDmaStatus + 0x800, 1);
}

class FakePci final : public IAmdEvergreenPciFunction {
 public:
  bool clear_bus_master() override {
    ++master_off;
    return master_ok;
  }
  bool config_reset() override {
    ++resets;
    if (on_reset) on_reset();
    return reset_ok;
  }
  uint32_t master_off = 0, resets = 0;
  bool master_ok = true, reset_ok = true;
  std::function<void()> on_reset;
};

void mask_bits() {
  using namespace reset;
  struct Row { uint32_t reg, value, eg_mask, ni_mask; };
  const Row rows[] = {
      {kGrbmStatus, 1u << 25, kGfx, kGfx},      // PA
      {kGrbmStatus, 1u << 24, kGfx, kGfx},      // SC
      {kGrbmStatus, 1u << 21, kGfx, kGfx},      // SH
      {kGrbmStatus, 1u << 20, kGfx, kGfx},      // SX
      {kGrbmStatus, 1u << 14, kGfx, kGfx},      // TA
      {kGrbmStatus, 1u << 17, kGfx, kGfx},      // VGT
      {kGrbmStatus, 1u << 26, kGfx, kGfx},      // DB
      {kGrbmStatus, 1u << 30, kGfx, kGfx},      // CB
      {kGrbmStatus, 1u << 22, kGfx, kGfx},      // SPI
      {kGrbmStatus, 1u << 16, kGfx, 0},         // VGT_BUSY_NO_DMA (Evergreen list only)
      {kGrbmStatus, 1u << 15, 0, kGfx},         // GDS (Cayman)
      {kGrbmStatus, 1u << 19, 0, kGfx},         // IA
      {kGrbmStatus, 1u << 18, 0, kGfx},         // IA_BUSY_NO_DMA
      {kGrbmStatus, 1u << 7, kCp, kCp},         // CF_RQ_PENDING
      {kGrbmStatus, 1u << 8, kCp, kCp},         // PF_RQ_PENDING
      {kGrbmStatus, 1u << 29, kCp, kCp},        // CP_BUSY
      {kGrbmStatus, 1u << 28, kCp, kCp},        // CP_COHERENCY_BUSY
      {kGrbmStatus, 1u << 10, kGrbm | kGfx | kCp, kGrbm | kGfx | kCp},   // GRBM_EE_BUSY
      {kGrbmStatus, 1u << 31, 0, 0},            // GUI_ACTIVE alone is not a hang
      {kSrbmStatus2, 1u << 5, kDma, kDma},
      {kSrbmStatus2, 1u << 6, 0, kDma1},
      {kSrbmStatus, 1u << 3, kRlc, kRlc},
      {kSrbmStatus, 1u << 15, kRlc, kRlc},
      {kSrbmStatus, 1u << 17, kIh, kIh},
      {kSrbmStatus, 1u << 14, kSem, kSem},
      {kSrbmStatus, 1u << 5, kGrbm, kGrbm},
      {kSrbmStatus, 1u << 8, kVmc, kVmc},
      {kSrbmStatus, 0x1E00, 0, 0},              // MC busy: removed again
      {kVmL2Status, 1, kVmc, kVmc},
  };
  for (const Row& row : rows) {
    for (uint16_t device : {kCypress, kCayman}) {
      FakeAmdEvergreenGpu gpu(chip(device));
      idle(gpu);
      gpu.mmio.poke(row.reg, row.value);
      const uint32_t want = device == kCayman ? row.ni_mask : row.eg_mask;
      const uint32_t got = check_soft_reset(gpu.hw);
      if (got != want) printf("  reg 0x%x value 0x%x device 0x%x: mask 0x%x, want 0x%x\n", row.reg, row.value, device, got, want);
      CHECK(got == want);
    }
  }
  // DMA_IDLE clear: DMA (and DMA1 only on the Cayman path).
  FakeAmdEvergreenGpu eg(chip(kCypress));
  eg.mmio.poke(kDmaStatus + 0x800, 1);
  CHECK(check_soft_reset(eg.hw) == kDma);
  FakeAmdEvergreenGpu eg2(chip(kCypress));
  eg2.mmio.poke(kDmaStatus, 1);
  CHECK(check_soft_reset(eg2.hw) == 0);   // there is no DMA1 before Cayman
  FakeAmdEvergreenGpu ni(chip(kCayman));
  ni.mmio.poke(kDmaStatus, 1);
  CHECK(check_soft_reset(ni.hw) == kDma1);

  CHECK(reset_mask_covers_ring(kCp, hardware::amd_radeon::RingIndex::Gfx) &&
        reset_mask_covers_ring(kGfx, hardware::amd_radeon::RingIndex::Cp2) &&
        !reset_mask_covers_ring(kDma, hardware::amd_radeon::RingIndex::Gfx) &&
        reset_mask_covers_ring(kDma, hardware::amd_radeon::RingIndex::Dma0) &&
        !reset_mask_covers_ring(kDma, hardware::amd_radeon::RingIndex::Dma1) &&
        reset_mask_covers_ring(kDma1, hardware::amd_radeon::RingIndex::Dma1) &&
        !reset_mask_covers_ring(~0u, hardware::amd_radeon::RingIndex::Uvd));
}

void display() {
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    CHECK(!display_hung(gpu.hw) && gpu.time.total_delay_us() == 0);   // no CRTC on
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kCrtcControl + 0x9800, 1);   // CRTC 2 on, its counter stuck
    gpu.mmio.poke(kCrtcHvCount + 0x9800, 1234);
    CHECK(display_hung(gpu.hw) && gpu.time.total_delay_us() == 1000);
    CHECK(gpu.mmio.read_count(kCrtcHvCount + 0x9800) == 11);
    CHECK(check_soft_reset(gpu.hw) == reset::kDisplay);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kCrtcControl, 1);
    gpu.mmio.poke(kCrtcControl + 0xC00, 1);
    uint32_t n = 0;
    gpu.mmio.define(kCrtcHvCount).on_read([&](uint64_t) -> uint64_t { return n++; });   // CRTC 0 moves
    gpu.mmio.poke(kCrtcHvCount + 0xC00, 7);                                             // CRTC 1 stuck
    CHECK(display_hung(gpu.hw));
    CHECK(gpu.mmio.read_count(kCrtcHvCount) == 2);   // dropped after the first round
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kCrtcControl, 1);
    uint32_t n = 0;
    gpu.mmio.define(kCrtcHvCount).on_read([&](uint64_t) -> uint64_t { return n++ < 5 ? 3 : 4; });   // moves in round 5
    CHECK(!display_hung(gpu.hw) && gpu.time.total_delay_us() == 500);
  }
  {
    // CRTCs past the chip's count are not looked at (Sumo has 2 by default: 1.1).
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    idle(gpu);
    gpu.mmio.poke(kCrtcControl + 0x9800, 1);
    CHECK(!display_hung(gpu.hw));
  }
}

void soft() {
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    SoftResetReport r;
    soft_reset(gpu.hw, 0, 0, &r);
    CHECK(gpu.mmio.write_count() == 0 && r.grbm_bits == 0 && r.srbm_bits == 0);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kDmaRbCntl, 0x1001);
    gpu.mmio.poke(kGrbmSoftReset, 0x10000);   // an unrelated bit stays
    SoftResetReport r;
    soft_reset(gpu.hw, reset::kGfx | reset::kCp | reset::kDma | reset::kDisplay | reset::kDma1, 0x123400000, &r);
    // Evergreen GFX bits: DB 3, CB 1, PA 5, SC 6, SPI 8, SX 10, SH 9, TC 11, TA 12, VC 13, VGT 14; CP adds CP 0 and VGT.
    const uint32_t gfx = (1u << 3) | (1u << 1) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 10) | (1u << 9) | (1u << 11) | (1u << 12) |
                         (1u << 13) | (1u << 14);
    CHECK(r.grbm_bits == (gfx | 1u));
    // SRBM: GRBM (from CP) 8, DMA 20, DC 5; no DMA1 before Cayman.
    CHECK(r.srbm_bits == ((1u << 8) | (1u << 20) | (1u << 5)));
    CHECK(gpu.mmio.writes_to(kCpMeCntl).size() >= 1 && gpu.mmio.writes_to(kCpMeCntl)[0] == ((1u << 28) | (1u << 26)));
    CHECK(gpu.mmio.peek(kDmaRbCntl) == 0x1000);
    CHECK(gpu.mmio.writes_to(kGrbmSoftReset) == (std::vector<uint64_t>{0x10000 | gfx | 1u, 0x10000}));
    CHECK(gpu.mmio.writes_to(kSrbmSoftReset) == (std::vector<uint64_t>{r.srbm_bits, 0}));
    CHECK(gpu.mmio.read_count(kGrbmSoftReset) == 3 && gpu.mmio.read_count(kSrbmSoftReset) == 3);   // RMW + two read-backs
    CHECK(gpu.mmio.read_count(0x14F8) == 0);   // no fault logging before Cayman
    // GRBM pulse before SRBM; the CP halt before both.
    CHECK(gpu.mmio.wrote_in_order({{kCpMeCntl, (1u << 28) | (1u << 26)}, {kGrbmSoftReset, 0x10000 | gfx | 1u}, {kGrbmSoftReset, 0x10000},
                                   {kSrbmSoftReset, r.srbm_bits}, {kSrbmSoftReset, 0}}));
    CHECK(gpu.time.total_delay_us() >= 4 * 50 && r.mc_idle);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kCayman));
    idle(gpu);
    gpu.mmio.poke(0x14F8, 0xABC);
    gpu.mmio.poke(0x14DC, 0x55);
    gpu.mmio.poke(kDmaRbCntl + 0x800, 1);
    gpu.mmio.poke(kSrbmStatus, 0x100);   // the MC idle wait (bits 12:8) times out: only reported
    SoftResetReport r;
    soft_reset(gpu.hw, reset::kGfx | reset::kDma1 | reset::kRlc | reset::kSem | reset::kIh | reset::kGrbm | reset::kVmc | reset::kMc, 0,
               &r);
    const uint32_t gfx = (1u << 1) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 6) | (1u << 8) | (1u << 9) | (1u << 10) | (1u << 11) |
                         (1u << 12) | (1u << 14) | (1u << 15);
    CHECK(r.grbm_bits == gfx);
    CHECK(r.srbm_bits == ((1u << 6) | (1u << 13) | (1u << 15) | (1u << 10) | (1u << 8) | (1u << 17) | (1u << 11)));
    CHECK(r.fault_addr[0] == 0xABC && r.fault_status[1] == 0x55 && !r.mc_idle);
    CHECK(gpu.mmio.peek(kDmaRbCntl + 0x800) == 0 && gpu.mmio.writes_to(kDmaRbCntl).empty());
  }
  {
    // An IGP never resets its MC.
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    idle(gpu);
    SoftResetReport r;
    soft_reset(gpu.hw, reset::kMc, 0, &r);
    CHECK(r.srbm_bits == 0 && gpu.mmio.writes_to(kSrbmSoftReset).empty());
  }
}

void pci() {
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    FakePci pci;
    gpu.mmio.poke(kSpllStatus, 2);
    gpu.mmio.poke(kSpllFuncCntl2, 0x1FF | 0x10000);
    gpu.mmio.poke(kMpllCntlMode, (1u << 11) | 1);
    gpu.mmio.poke(kRlcCntl, 1);
    gpu.mmio.poke(kDmaRbCntl, 1);
    pci.on_reset = [&] { gpu.mmio.define(kConfigMemsize).script({0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF}); };
    CHECK(pci_config_reset(gpu.hw, pci) == PciResetResult::Ok);
    CHECK(pci.master_off == 1 && pci.resets == 1);
    CHECK(gpu.mmio.writes_to(kSpllFuncCntl2) == (std::vector<uint64_t>{0x10000 | 1 | (1u << 26), 0x10000 | 1}));
    CHECK(gpu.mmio.peek(kMpllCntlMode) == 1 && gpu.mmio.peek(kRlcCntl) == 0 && gpu.mmio.peek(kDmaRbCntl) == 0);
    CHECK(gpu.mmio.read_count(kConfigMemsize) == 4);
    CHECK(gpu.mmio.wrote_in_order({{kCpMeCntl, (1u << 28) | (1u << 26)}, {kDmaRbCntl, 0}, {kRlcCntl, 0}, {kSpllFuncCntl2, 0x10000 | 1 | (1u << 26)}}));
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    FakePci pci;   // the SPLL never reports the change: bypass is late but the reset goes on; the memory size never comes back
    gpu.mmio.define(kConfigMemsize).on_read([](uint64_t) -> uint64_t { return 0xFFFFFFFF; });
    CHECK(!clock_bypass(gpu.hw));
    CHECK(pci_config_reset(gpu.hw, pci) == PciResetResult::Timeout && pci.resets == 1);
  }
  {
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    FakePci pci;
    pci.reset_ok = false;
    CHECK(pci_config_reset(gpu.hw, pci) == PciResetResult::ConfigFailed);
    FakePci pci2;
    pci2.master_ok = false;
    CHECK(pci_config_reset(gpu.hw, pci2) == PciResetResult::ConfigFailed && pci2.resets == 0);
  }
  {
    // IGPs have no clock bypass step; the second Cayman DMA engine is not touched.
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    idle(gpu);
    FakePci pci;
    CHECK(clock_bypass(gpu.hw) && gpu.mmio.write_count() == 0);
    FakeAmdEvergreenGpu cayman(chip(kCayman));
    idle(cayman);
    cayman.mmio.poke(kDmaRbCntl + 0x800, 1);
    cayman.mmio.poke(kSpllStatus, 2);
    CHECK(pci_config_reset(cayman.hw, pci) == PciResetResult::Ok && cayman.mmio.peek(kDmaRbCntl + 0x800) == 1);
  }
}

void policy() {
  {
    // Hard: the PCI reset only.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kSpllStatus, 2);
    FakePci pci;
    ResetOptions o;
    o.hard = true;
    ResetReport r;
    CHECK(asic_reset(gpu.hw, pci, o, &r) && r.pci_reset && !r.soft_reset && pci.resets == 1 && gpu.mmio.writes_to(kGrbmSoftReset).empty());
  }
  {
    // Nothing hung: no flag set, no reset; the Evergreen path clears the flag after its final check.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kBiosScratch3, kHung | 5);
    FakePci pci;
    ResetReport r;
    CHECK(asic_reset(gpu.hw, pci, ResetOptions{}, &r) && !r.soft_reset && !r.pci_reset && r.bios_flag_cleared);
    CHECK(gpu.mmio.peek(kBiosScratch3) == 5 && gpu.mmio.writes_to(kGrbmSoftReset).empty());
  }
  {
    // Hung, the soft reset helps.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kGrbmStatus, 1u << 29);
    gpu.mmio.define(kGrbmSoftReset).on_write([&](uint64_t v) { if (v & 1) gpu.mmio.poke(kGrbmStatus, 0); });
    FakePci pci;
    ResetReport r;
    CHECK(asic_reset(gpu.hw, pci, ResetOptions{}, &r));
    CHECK(r.first_mask == reset::kCp && r.after_soft == 0 && r.final_mask == 0 && r.soft_reset && !r.pci_reset && pci.resets == 0);
    CHECK(gpu.mmio.writes_to(kBiosScratch3) == (std::vector<uint64_t>{kHung, 0}));
  }
  {
    // Evergreen, still hung, no hard_reset option: no PCI reset, the flag stays, failure.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kGrbmStatus, 1u << 29);
    FakePci pci;
    ResetReport r;
    CHECK(!asic_reset(gpu.hw, pci, ResetOptions{}, &r));
    CHECK(r.after_soft == reset::kCp && !r.pci_reset && pci.resets == 0 && !r.bios_flag_cleared && gpu.mmio.peek(kBiosScratch3) == kHung);
  }
  {
    // Evergreen with the option: the PCI reset, which clears the hang; the flag is cleared after the final check.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    idle(gpu);
    gpu.mmio.poke(kSpllStatus, 2);
    gpu.mmio.poke(kGrbmStatus, 1u << 29);
    FakePci pci;
    pci.on_reset = [&] { gpu.mmio.poke(kGrbmStatus, 0); };
    ResetOptions o;
    o.hard_reset_option = true;
    ResetReport r;
    CHECK(asic_reset(gpu.hw, pci, o, &r) && r.pci_reset && r.pci_result == PciResetResult::Ok && r.final_mask == 0 && r.bios_flag_cleared);
  }
  {
    // Cayman: the PCI reset always follows a failed soft reset, and the flag is always cleared (even when still hung).
    FakeAmdEvergreenGpu gpu(chip(kCayman));
    idle(gpu);
    gpu.mmio.poke(kSpllStatus, 2);
    gpu.mmio.poke(kSrbmStatus, 1u << 17);
    FakePci pci;
    ResetReport r;
    CHECK(asic_reset(gpu.hw, pci, ResetOptions{}, &r));
    CHECK(r.first_mask == reset::kIh && r.pci_reset && pci.resets == 1 && r.bios_flag_cleared && gpu.mmio.peek(kBiosScratch3) == 0);
    FakePci failing;
    failing.reset_ok = false;
    CHECK(!asic_reset(gpu.hw, failing, ResetOptions{}, &r) && r.pci_result == PciResetResult::ConfigFailed && r.bios_flag_cleared);
  }
}

}  // namespace

int main() {
  mask_bits();
  display();
  soft();
  pci();
  policy();
  if (g_failed) {
    printf("AmdEvergreenResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenResetTest: all passed\n");
  return 0;
}
