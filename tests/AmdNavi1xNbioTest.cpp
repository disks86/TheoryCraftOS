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

// Host test of the Navi 1x NBIO steps (Navi1x.md 7.2, 15.5) against a register model with an SMN space behind the PCIE pair: the link
// workarounds per chip and link width, PCIE_CONFIG_CNTL written only on change, ASPM enable/disable, the 15 ASPM programming steps in
// order with and without LTR, the bus-interface gating, the frame-buffer switch, the whole 7.2 sequence on bare metal and on a virtual
// function (no HDP remap), the late self-ring aperture, and a dead device.
#include <stdio.h>
#include <utility>
#include <vector>
#include "FakeAmdNavi1xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xNbio.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRegisters.hpp"

using namespace hardware::amd_navi1x;
using navi1xtest::FakeAmdNavi1xDevice;
using SmnWrite = std::pair<uint32_t, uint32_t>;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Rig {
  Rig() : core(d.mmio, *hardware::amd_core::nbio_layout(hardware::amd_core::IpVersion{2, 3, 0, 0, 0}),
               ArrayView<const uint32_t>(reg::nbio::kSegmentBases)),
          nbio(d.mmio, core) {
    d.enable_smn();
  }
  FakeAmdNavi1xDevice d;
  hardware::amd_core::AmdCoreNbio core;
  AmdNavi1xNbio nbio;
};

bool wrote_smn_in_order(const Rig& r, const std::vector<SmnWrite>& wanted) {
  size_t at = 0;
  for (const SmnWrite& w : wanted) {
    while (at < r.d.smn_writes.size() && r.d.smn_writes[at] != w) ++at;
    if (at == r.d.smn_writes.size()) return false;
    ++at;
  }
  return true;
}

void test_link() {
  {  // Navi 10 on an x4 link: both workarounds.
    Rig r;
    r.d.smn[smn::kPcieLcLinkWidthCntl] = 3u << 4;
    r.d.smn[smn::kPcieLcCntl6] = 0xFFFFFFCFu;
    CHECK(r.nbio.link_workarounds(Chip::kNavi10));
    CHECK(r.d.smn[smn::kPcieLcCntl6] == 0xFFFFFFEFu);
    CHECK(r.d.smn[smn::kPcieLcLinkWidthCntl] == (3u << 4 | 0x00020000u));
  }
  {  // Navi 14 on an x16 link: nothing.
    Rig r;
    r.d.smn[smn::kPcieLcLinkWidthCntl] = 6u << 4;
    CHECK(r.nbio.link_workarounds(Chip::kNavi14));
    CHECK(r.d.smn_writes.empty());
  }
  {  // Already set: no write (write only on change).
    Rig r;
    r.d.smn[smn::kPcieLcLinkWidthCntl] = 3u << 4 | 0x00020000u;
    r.d.smn[smn::kPcieLcCntl6] = 2u << 4;
    CHECK(r.nbio.link_workarounds(Chip::kNavi10) && r.d.smn_writes.empty());
  }
  {  // Cyan Skillfish: not touched.
    Rig r;
    CHECK(r.nbio.link_workarounds(Chip::kCyanSkillfish) && r.d.bar.write_count() == 0);
  }
}

void test_init_registers() {
  Rig r;
  r.d.smn[smn::kPcieConfigCntl] = 0x00000001u;
  CHECK(r.nbio.init_registers());
  CHECK(r.d.smn[smn::kPcieConfigCntl] == (0x00000001u | 1u << 27 | 1u << 28));
  r.d.smn_writes.clear();
  CHECK(r.nbio.init_registers() && r.d.smn_writes.empty());
}

void test_aspm() {
  Rig r;
  r.d.smn[smn::kPcieLcCntl] = 0x00010F00u;
  CHECK(r.nbio.aspm_enable(true, false) && r.d.smn[smn::kPcieLcCntl] == 0x0000A000u);
  CHECK(r.nbio.aspm_enable(true, true) && r.d.smn[smn::kPcieLcCntl] == 0x0000E000u);
  CHECK(r.nbio.aspm_enable(false, false) && r.d.smn[smn::kPcieLcCntl] == 0x00010000u);
  // Programming, without LTR.
  Rig p;
  p.d.smn[smn::kPcieLcCntl] = 0x0000A300u;
  p.d.smn[smn::kDeviceCntl2] = 1u << 10;
  p.d.smn[smn::kPswusp0PcieLcCntl2] = 1u << 21;
  p.d.bar.poke(reg::nbio::kRccBifStrap3, 0x12345678u);
  p.d.bar.poke(reg::nbio::kRccBifStrap5, 0x0003FFFFu);
  CHECK(p.nbio.program_aspm(false, false));
  CHECK(wrote_smn_in_order(p, {{smn::kPcieLcCntl, 0x00010000u},
                               {smn::kPcieLcCntl7, 1u << 4},
                               {smn::kNbifMgcgCtrlLclk, 1u << 12},
                               {smn::kPcieLcCntl3, 1u << 23},
                               {smn::kDeviceCntl2, 0},
                               {smn::kPcieLtrCap, kLtrCapValue},
                               {smn::kPswusp0PcieLcCntl2, 1u << 17 | 1u << 18},
                               {smn::kPcieLcCntl6, 1u << 21 | 1u << 31},
                               {smn::kPcieLcCntl, 0x0000A000u},
                               {smn::kPcieLcCntl3, 0}}));
  CHECK(p.d.smn.find(smn::kEpPcieTxLtrCntl) == p.d.smn.end());
  CHECK(p.d.smn[smn::kNbifMgcgCtrlLclk] == 1u << 12);   // left set
  CHECK(p.d.bar.writes_to(reg::nbio::kRccBifStrap3) == std::vector<uint64_t>({0, 0x00105DE0u}));
  CHECK(p.d.bar.writes_to(reg::nbio::kRccBifStrap5) == std::vector<uint64_t>({0x00030000u, 0x00030010u}));
  // With LTR on the path, removable.
  Rig l;
  l.d.smn[smn::kEpPcieTxLtrCntl] = 0;
  l.d.bar.poke(reg::nbio::kRccBifStrap2, 0xFFFFFFFFu);
  l.d.smn_writes.clear();
  CHECK(l.nbio.program_aspm(true, true));
  CHECK(wrote_smn_in_order(l, {{smn::kPcieLtrCap, kLtrCapValue}, {smn::kPcieLcCntl6, 1u << 21 | 1u << 31}, {smn::kEpPcieTxLtrCntl, 0x75EBu},
                               {smn::kEpPcieTxLtrCntl, 0x75EBu & ~(1u << 14)}, {smn::kDeviceCntl2, 1u << 10}, {smn::kPcieLcCntl, 0x0000E000u}}));
  CHECK(l.d.bar.peek(reg::nbio::kRccBifStrap2) == (0xFFFFFFFFu & ~(1u << 14)));
}

void test_gating_and_fb() {
  Rig r;
  CHECK(r.nbio.bif_medium_grain(true) && r.d.smn[smn::kCpmControl] == 0x1E3u);
  CHECK(r.nbio.bif_medium_grain(false) && r.d.smn[smn::kCpmControl] == 0);
  r.d.smn[smn::kPcieCntl2] = 0x1;
  CHECK(r.nbio.bif_light_sleep(true) && r.d.smn[smn::kPcieCntl2] == (0x1u | 0xD0000u));
  CHECK(r.nbio.bif_light_sleep(false) && r.d.smn[smn::kPcieCntl2] == 0x1u);
  r.nbio.frame_buffer_access(true);
  CHECK(r.d.bar.peek(reg::nbio::kBifFbEn) == 3);
  r.nbio.frame_buffer_access(false);
  CHECK(r.d.bar.peek(reg::nbio::kBifFbEn) == 0);
}

void test_sequence() {
  {  // Bare metal Navi 10 without ASPM.
    Rig r;
    r.d.smn[smn::kPcieLcLinkWidthCntl] = 3u << 4;
    CHECK(r.nbio.hardware_init(Chip::kNavi10, false, false, false, false) == NbioInitStatus::kOk);
    CHECK(r.d.bar.peek(0x03934) == 0x7F000u && r.d.bar.peek(0x03938) == 0x7F004u);   // REMAP_HDP_MEM/REG_FLUSH_CNTL
    CHECK((r.d.bar.peek(0x03780) & 1) == 1);                                         // BIF_DOORBELL_APER_EN
    CHECK(r.d.smn[smn::kPcieConfigCntl] == (1u << 27 | 1u << 28));
    CHECK(r.d.smn.find(smn::kPcieLtrCap) == r.d.smn.end());   // no ASPM
    CHECK(r.nbio.late_init(0x0000000FE0000000ull) == NbioInitStatus::kOk);
    CHECK(r.d.bar.peek(reg::nbio::kBifBxPfDoorbellSelfringGpaAperBaseLow) == 0xE0000000u);
    CHECK(r.d.bar.peek(reg::nbio::kBifBxPfDoorbellSelfringGpaAperBaseHigh) == 0xFu);
    CHECK(r.d.bar.peek(reg::nbio::kBifBxPfDoorbellSelfringGpaAperCntl) == 3u);
  }
  {  // A Navi 12 virtual function: no HDP remap.
    Rig r;
    CHECK(r.nbio.hardware_init(Chip::kNavi12, true, true, false, false) == NbioInitStatus::kOk);
    CHECK(r.d.bar.writes_to(0x03934).empty() && (r.d.bar.peek(0x03780) & 1) == 1);
    CHECK(r.d.smn[smn::kPcieLtrCap] == kLtrCapValue);
  }
  {  // A dead device: the PCIE pair reads back all-ones and the first SMN step fails.
    Rig r;
    r.d.bar.set_dead(true);
    CHECK(r.nbio.hardware_init(Chip::kNavi14, false, false, false, false) != NbioInitStatus::kOk);
  }
}

}  // namespace

int main() {
  test_link();
  test_init_registers();
  test_aspm();
  test_gating_and_fb();
  test_sequence();
  if (g_failed != 0) {
    printf("AmdNavi1xNbioTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi1xNbioTest: all passed\n");
  return 0;
}
