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

// Host test of hang detection and the resets (docs/Hardware/AMD/SouthernSeaIslands.md 5.2, 15.6) against FakeAmdSiGpu and a PCI
// configuration-space model. Covered: every status bit the detection uses, on both generations; the reset masks of both generations and the
// APU MC rule; the soft reset's order (gating, RLC, CP / MEC / engine halts, MC stop, GRBM then SRBM pulses, MC resume) and its refusals; the
// PCI configuration reset with GFX6's SPLL sequence, the bus-master and magic writes, GFX7's CONFIG_MEMSIZE wait and the APU GMCON save,
// programme and restore, with their time-outs.
#include <stdio.h>
#include <algorithm>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiReset.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

class FakePci final : public IPciBus {
 public:
  const char* name() const override { return "fake amdsi pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, PciDeviceInfo*) const override { return false; }
  uint32_t read32(PciAddress, uint16_t offset) const override { return offset < 256 ? config[offset / 4] : 0xFFFFFFFFu; }
  void write32(PciAddress, uint16_t offset, uint32_t value) const override {
    writes.push_back({offset, value});
    if (offset < 256) config[offset / 4] = value;
  }
  uint64_t memory_bar(PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(PciAddress, uint8_t) const override { return 0; }
  mutable uint32_t config[64] = {};
  mutable std::vector<std::pair<uint16_t, uint32_t>> writes;
};

struct Display final : IAmdSiDisplayStop {
  FakeAmdSiGpu* gpu = nullptr;
  bool fail = false;
  int stops = 0, resumes = 0;
  uint64_t writes_at_stop = 0, writes_at_resume = 0;
  bool stop() override {
    ++stops;
    writes_at_stop = gpu->bar.write_count();
    return !fail;
  }
  void resume() override {
    ++resumes;
    writes_at_resume = gpu->bar.write_count();
  }
  void disable_vga_renderer() override {}
  void mask_interrupts() override {}
};

struct Hooks final : IAmdSiResetHooks {
  FakeAmdSiGpu* gpu = nullptr;
  int calls = 0;
  uint64_t writes_at_call = 0;
  void disable_gating() override {
    ++calls;
    writes_at_call = gpu->bar.write_count();
  }
};

struct Rig {
  Rig(Gen gen, Chip chip)
      : gpu(gen), access(gpu.bar, gen == Gen::Gfx6 ? Generation::Gfx6 : Generation::Gfx7, time), rlc(access, chip), cp(access, chip),
        info(chip_info(chip)) {
    display.gpu = &gpu;
    hooks.gpu = &gpu;
    gpu.bar.poke(0xD034, 1);   // both engines idle
    gpu.bar.poke(0xD834, 1);
  }
  FakeAmdSiGpu gpu;
  drivertest::FakeDriverTime time;
  AmdSiRegisterAccess access;
  AmdSiRlc rlc;
  AmdSiCp cp;
  const ChipInfo& info;
  Display display;
  Hooks hooks;
  FakePci pci;
};

std::vector<Write> writes_to_any(const FakeAmdSiGpu& gpu, std::initializer_list<uint64_t> regs) {
  std::vector<Write> out;
  for (const Write& w : gpu.bar.writes()) {
    if (std::find(regs.begin(), regs.end(), w.offset) != regs.end()) out.push_back(w);
  }
  return out;
}

bool same(const std::vector<Write>& got, const std::vector<Write>& want) {
  if (got.size() != want.size()) return false;
  for (size_t i = 0; i < got.size(); ++i) {
    if (got[i].offset != want[i].offset || got[i].value != want[i].value) return false;
  }
  return true;
}

// --- Detection ------------------------------------------------------------------------------------------------------------------------

void test_detection() {
  for (Generation g : {Generation::Gfx6, Generation::Gfx7}) {
    HangStatus idle;
    CHECK_EQ(detect_hangs(g, idle), 0);
    for (uint32_t bit : {25u, 24u, 23u, 20u, 14u, 17u, 26u, 30u, 15u, 22u, 19u, 18u}) {
      HangStatus s;
      s.grbm_status = 1u << bit;
      CHECK_EQ(detect_hangs(g, s), kHangGfx);
    }
    for (uint32_t bit : {29u, 28u, 7u, 8u}) {
      HangStatus s;
      s.grbm_status = 1u << bit;
      CHECK_EQ(detect_hangs(g, s), kHangCp);
    }
    for (uint32_t bit : {0u, 1u, 2u, 3u, 31u, 12u, 13u}) {   // FIFO entries, GUI_ACTIVE, DB / CB clean: no hang by themselves
      HangStatus s;
      s.grbm_status = 1u << bit;
      CHECK_EQ(detect_hangs(g, s), 0);
    }
    HangStatus rlc;
    rlc.grbm_status2 = g == Generation::Gfx6 ? 1u << 8 : 1u << 24;
    CHECK_EQ(detect_hangs(g, rlc), kHangRlc);
    rlc.grbm_status2 = g == Generation::Gfx6 ? 1u << 24 : 1u << 8;   // the other generation's bit
    CHECK_EQ(detect_hangs(g, rlc), 0);
    HangStatus dma;
    dma.dma_status[1] = 0;
    CHECK_EQ(detect_hangs(g, dma), kHangDma1);
    dma.dma_status[1] = 1;
    dma.srbm_status2 = 1u << 5;
    CHECK_EQ(detect_hangs(g, dma), kHangDma0);
    const std::pair<uint32_t, uint32_t> srbm[] = {{17, kHangIh}, {14, kHangSem}, {5, kHangGrbm}, {8, kHangVmc}};
    for (const auto& [bit, hang] : srbm) {
      HangStatus s;
      s.srbm_status = 1u << bit;
      CHECK_EQ(detect_hangs(g, s), hang);
    }
    HangStatus l2;
    l2.vm_l2_status = 1;
    CHECK_EQ(detect_hangs(g, l2), kHangVmc);
    // MC busy alone is no hang; with another symptom it counts.
    for (uint32_t bit : {9u, 10u, 11u, 12u}) {
      HangStatus s;
      s.srbm_status = 1u << bit;
      CHECK_EQ(detect_hangs(g, s), 0);
      s.srbm_status |= 1u << 17;
      CHECK_EQ(detect_hangs(g, s), kHangMc | kHangIh);
    }
  }
}

void test_read_status() {
  {
    Rig rig(Gen::Gfx6, Chip::Tahiti);
    rig.gpu.bar.poke(0x8010, 0x20000000);
    rig.gpu.bar.poke(0x8008, 0x100);
    rig.gpu.bar.poke(0xE50, 0x20000);
    rig.gpu.bar.poke(0xEC4, 0x40);
    rig.gpu.bar.poke(0xE4C, 0x20);   // GFX7's SRBM_STATUS2: not read on GFX6
    rig.gpu.bar.poke(0x140C, 1);
    rig.gpu.bar.poke(0xD034, 0);
    const HangStatus s = read_hang_status(rig.access);
    CHECK_EQ(s.grbm_status, 0x20000000);
    CHECK_EQ(s.grbm_status2, 0x100);
    CHECK_EQ(s.srbm_status, 0x20000);
    CHECK_EQ(s.srbm_status2, 0x40);
    CHECK_EQ(s.vm_l2_status, 1);
    CHECK_EQ(s.dma_status[0], 0);
    CHECK_EQ(s.dma_status[1], 1);
    CHECK_EQ(detect_hangs(Generation::Gfx6, s), kHangCp | kHangRlc | kHangIh | kHangDma0 | kHangDma1 | kHangVmc);
  }
  {
    Rig rig(Gen::Gfx7, Chip::Hawaii);
    rig.gpu.bar.poke(0xE4C, 0x20);
    rig.gpu.bar.poke(0xEC4, 0x40);
    const HangStatus s = read_hang_status(rig.access);
    CHECK_EQ(s.srbm_status2, 0x20);
    CHECK_EQ(detect_hangs(Generation::Gfx7, s), kHangDma0);
  }
}

void test_masks() {
  const ChipInfo& tahiti = chip_info(Chip::Tahiti);
  const ChipInfo& bonaire = chip_info(Chip::Bonaire);
  const ChipInfo& kaveri = chip_info(Chip::Kaveri);
  CHECK_EQ(reset_masks(tahiti, kHangGfx).grbm, 0xDDFA);   // CB DB GDS PA SC BCI SPI SX TC TA VGT IA
  CHECK_EQ(reset_masks(tahiti, kHangCompute).grbm, 0xDDFA);
  CHECK_EQ(reset_masks(tahiti, kHangGfx).srbm, 0);
  CHECK_EQ(reset_masks(tahiti, kHangCp).grbm, 0xDDFB);
  CHECK_EQ(reset_masks(tahiti, kHangCp).srbm, 1u << 8);
  CHECK_EQ(reset_masks(tahiti, kHangRlc).grbm, 1u << 2);
  CHECK_EQ(reset_masks(bonaire, kHangGfx).grbm, 0x10001);   // CP | GFX
  CHECK_EQ(reset_masks(bonaire, kHangCompute).grbm, 0x10001);
  CHECK_EQ(reset_masks(bonaire, kHangCp).srbm, 1u << 8);
  CHECK_EQ(reset_masks(bonaire, kHangRlc).grbm, 1u << 2);
  CHECK_EQ(reset_masks(bonaire, kHangRlc | kHangGfx).grbm, 0x10005);
  const std::pair<uint32_t, uint32_t> srbm[] = {{kHangDma0, 1u << 20}, {kHangDma1, 1u << 6}, {kHangDisplay, 1u << 5}, {kHangSem, 1u << 15},
                                                {kHangIh, 1u << 10},   {kHangGrbm, 1u << 8}, {kHangVmc, 1u << 17},    {kHangMc, 1u << 11}};
  for (const auto& [hang, bit] : srbm) {
    CHECK_EQ(reset_masks(tahiti, hang).srbm, bit);
    CHECK_EQ(reset_masks(bonaire, hang).srbm, bit);
    CHECK_EQ(reset_masks(tahiti, hang).grbm, 0);
  }
  CHECK_EQ(reset_masks(kaveri, kHangMc).srbm, 0);   // never on GFX7 APUs
  CHECK_EQ(reset_masks(kaveri, kHangMc | kHangIh).srbm, 1u << 10);
}

// --- Soft reset -------------------------------------------------------------------------------------------------------------------------

void test_soft_reset_gfx6() {
  Rig rig(Gen::Gfx6, Chip::Tahiti);
  rig.gpu.bar.poke(0xE60, 1u << 1);    // another block's bit stays
  rig.gpu.bar.poke(0xD800, 0x101D);    // engine 1 running
  rig.gpu.bar.poke(0xD000, 0x101D);
  const SoftResetResult r = soft_reset(rig.access, rig.info, kHangGfx | kHangCp | kHangDma1, rig.rlc, rig.cp, &rig.display, &rig.hooks);
  CHECK(r.reset_done);
  CHECK(r.mc_stop == McMapStatus::Ok);
  CHECK_EQ(r.masks.grbm, 0xDDFB);
  CHECK_EQ(r.masks.srbm, 1u << 8 | 1u << 6);
  CHECK_EQ(rig.hooks.calls, 1);
  CHECK_EQ(rig.hooks.writes_at_call, 0);   // gating off before anything else
  CHECK(rig.gpu.bar.wrote_in_order({{0xC300, 0}, {0x86D8, 0x15000000}, {0xD800, 0x101C}, {0x20AC, 1}, {0x5490, 0},
                                    {0x8020, 0xDDFB}, {0x8020, 0}, {0xE60, 0x142}, {0xE60, 0x2}, {0x20AC, 0}, {0x5490, 3}}));
  CHECK(rig.gpu.bar.writes_to(0xD000).empty());   // engine 0 was not named
  CHECK_EQ(rig.display.stops, 1);
  CHECK_EQ(rig.display.resumes, 1);
  CHECK(rig.display.writes_at_stop < rig.display.writes_at_resume);
  CHECK_EQ(rig.gpu.bar.peek(0xE60), 2);
}

void test_soft_reset_gfx7() {
  Rig rig(Gen::Gfx7, Chip::Kaveri);
  const SoftResetResult r = soft_reset(rig.access, rig.info, kHangRlc | kHangDma0 | kHangMc, rig.rlc, rig.cp, &rig.display, nullptr);
  CHECK(r.reset_done);
  CHECK_EQ(r.masks.grbm, 1u << 2);
  CHECK_EQ(r.masks.srbm, 1u << 20);   // no MC on an APU
  CHECK(rig.gpu.bar.wrote_in_order({{0xC300, 0}, {0x86D8, 0x15000000}, {0x8234, 0x50000000}, {0xD048, 1}, {0x20AC, 1}, {0x8020, 4}, {0x8020, 0},
                                    {0xE60, 1u << 20}, {0xE60, 0}, {0x5490, 3}}));
  CHECK(rig.gpu.bar.writes_to(0xD848).empty());
}

void test_soft_reset_refusals() {
  {
    Rig rig(Gen::Gfx6, Chip::Pitcairn);
    CHECK(!soft_reset(rig.access, rig.info, 0, rig.rlc, rig.cp, &rig.display, &rig.hooks).reset_done);
    CHECK(!soft_reset(rig.access, rig.info, kHangMc, rig.rlc, rig.cp, &rig.display, &rig.hooks).reset_done);
    CHECK(rig.gpu.bar.writes().empty());
    CHECK_EQ(rig.hooks.calls, 0);
  }
  {
    // The display cannot be stopped: no reset pulses.
    Rig rig(Gen::Gfx7, Chip::Bonaire);
    rig.display.fail = true;
    const SoftResetResult r = soft_reset(rig.access, rig.info, kHangGfx, rig.rlc, rig.cp, &rig.display, nullptr);
    CHECK(!r.reset_done);
    CHECK(r.mc_stop == McMapStatus::DisplayStopFailed);
    CHECK(rig.gpu.bar.writes_to(0x8020).empty());
    CHECK(rig.gpu.bar.writes_to(0x20AC).empty());
    // A chip with a display and no display stop.
    Rig other(Gen::Gfx6, Chip::Oland);
    CHECK(soft_reset(other.access, other.info, kHangGfx, other.rlc, other.cp, nullptr, nullptr).mc_stop == McMapStatus::NoDisplayStop);
    CHECK(other.gpu.bar.writes_to(0x8020).empty());
  }
  {
    // The MC does not go idle: the reset still runs, and the MC is resumed after it.
    Rig rig(Gen::Gfx6, Chip::CapeVerde);
    rig.gpu.bar.poke(0xE50, 1u << 9);
    const SoftResetResult r = soft_reset(rig.access, rig.info, kHangDma0, rig.rlc, rig.cp, &rig.display, nullptr);
    CHECK(r.reset_done);
    CHECK(r.mc_stop == McMapStatus::McBusy);
    CHECK(rig.gpu.bar.wrote_in_order({{0x5490, 0}, {0xE60, 1u << 20}, {0xE60, 0}, {0x5490, 3}}));
    CHECK_EQ(rig.display.resumes, 1);
  }
  {
    // Hainan has no display: none is needed.
    Rig rig(Gen::Gfx6, Chip::Hainan);
    const SoftResetResult r = soft_reset(rig.access, rig.info, kHangIh, rig.rlc, rig.cp, nullptr, nullptr);
    CHECK(r.reset_done);
    CHECK(rig.gpu.bar.wrote_in_order({{0xE60, 1u << 10}, {0xE60, 0}}));
  }
}

// --- PCI configuration reset -----------------------------------------------------------------------------------------------------------

void test_pci_reset_gfx6() {
  Rig rig(Gen::Gfx6, Chip::Pitcairn);
  rig.pci.config[1] = 0x00100006;   // status (capabilities) | memory + bus master
  rig.gpu.bar.poke(0x614, 2);       // SPLL_CHG_STATUS
  rig.gpu.bar.poke(0x2BB0, 1u << 11 | 1u);
  rig.gpu.bar.poke(0x604, 0x1FF);
  rig.gpu.bar.poke(0xD000, 0x101D);
  rig.gpu.bar.poke(0xD800, 0x101D);
  const PciResetResult r = pci_config_reset(rig.access, rig.info, rig.pci, PciAddress{1, 0, 0}, rig.rlc, rig.cp, &rig.display, &rig.hooks);
  CHECK(r.status == PciResetStatus::Done);
  CHECK(r.mc_idle);
  CHECK(r.spll_changed);
  CHECK_EQ(rig.hooks.calls, 1);
  CHECK(rig.gpu.bar.wrote_in_order({{0x86D8, 0x15000000}, {0xD000, 0x101C}, {0xD800, 0x101C}, {0xC300, 0}, {0x20AC, 1}, {0x5490, 0}}));
  // Step 2 in order.
  CHECK(same(writes_to_any(rig.gpu, {0x600, 0x604, 0x618, 0x2BB0}),
             {{0x600, 0x8}, {0x604, 0x1FF | 1u << 23}, {0x604, 0x1FF}, {0x2BB0, 1}, {0x618, 1}, {0x600, 0x9}, {0x600, 0xB}, {0x618, 0}}));
  // Steps 4 and 5: the command half without the bus master bit, then the magic word.
  CHECK(rig.pci.writes == (std::vector<std::pair<uint16_t, uint32_t>>{{0x04, 0x0002}, {0x7C, 0x39D5E86B}}));
  CHECK_EQ(rig.gpu.bar.read_count(0x5428), 0);   // no CONFIG_MEMSIZE wait on GFX6
  CHECK(rig.gpu.bar.writes_to(0x3508).empty());
  // The MC is not resumed: the full initialisation follows.
  CHECK_EQ(rig.display.resumes, 0);
  // Without SPLL_CHG_STATUS the reset goes on.
  Rig late(Gen::Gfx6, Chip::Tahiti);
  const PciResetResult l = pci_config_reset(late.access, late.info, late.pci, PciAddress{1, 0, 0}, late.rlc, late.cp, &late.display, nullptr);
  CHECK(l.status == PciResetStatus::Done);
  CHECK(!l.spll_changed);
  CHECK_EQ(late.pci.writes.size(), 2);
}

void test_pci_reset_gfx7() {
  {
    Rig rig(Gen::Gfx7, Chip::Bonaire);
    rig.pci.config[1] = 0x00000007;
    rig.gpu.bar.define(0x5428).script({0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0x800});
    const PciResetResult r = pci_config_reset(rig.access, rig.info, rig.pci, PciAddress{2, 0, 0}, rig.rlc, rig.cp, &rig.display, nullptr);
    CHECK(r.status == PciResetStatus::Done);
    CHECK(rig.gpu.bar.wrote_in_order({{0x86D8, 0x15000000}, {0x8234, 0x50000000}, {0xD048, 1}, {0xD848, 1}, {0xC300, 0}}));
    CHECK(rig.gpu.bar.writes_to(0x600).empty());   // GFX7 leaves the clocks alone
    CHECK(rig.gpu.bar.writes_to(0x3508).empty());  // not an APU
    CHECK(rig.pci.writes == (std::vector<std::pair<uint16_t, uint32_t>>{{0x04, 0x0003}, {0x7C, 0x39D5E86B}}));
    CHECK_EQ(rig.gpu.bar.read_count(0x5428), 4);
  }
  {
    // Kaveri: the GMCON save, the eleven groups with their trailing zeros, the restore.
    Rig rig(Gen::Gfx7, Chip::Kaveri);
    rig.gpu.bar.poke(0x3508, 0x11);
    rig.gpu.bar.poke(0x350C, 0x10801 | 0x20);
    rig.gpu.bar.poke(0x3544, 0x77);
    rig.gpu.bar.poke(0x5428, 0x200);
    const PciResetResult r = pci_config_reset(rig.access, rig.info, rig.pci, PciAddress{0, 1, 0}, rig.rlc, rig.cp, &rig.display, nullptr);
    CHECK(r.status == PciResetStatus::Done);
    std::vector<Write> want = {{0x3508, 0x10}, {0x350C, 0x21}};
    const uint32_t groups[11][2] = {{0x00000000, 0x200010FF}, {0x00000000, 0x300010FF}, {0x00210000, 0xA00010FF}, {0x00021003, 0xB00010FF},
                                    {0x00002B00, 0xC00010FF}, {0x00000000, 0xD00010FF}, {0x00420000, 0x100010FF}, {0x00120202, 0x500010FF},
                                    {0x003E3E36, 0x600010FF}, {0x00373F3E, 0x700010FF}, {0x003E1332, 0xE00010FF}};
    for (int i = 0; i < 11; ++i) {
      want.push_back({0x353C, groups[i][0]});
      want.push_back({0x3538, groups[i][1]});
      if (i < 10) for (int z = 0; z < 5; ++z) want.push_back({0x353C, 0});
    }
    want.insert(want.end(), {{0x3544, 0x77}, {0x350C, 0x10821}, {0x3508, 0x11}});
    CHECK(same(writes_to_any(rig.gpu, {0x3508, 0x350C, 0x3538, 0x353C, 0x3544}), want));
    // The GMCON save happens before the PCI writes (the bar's last GMCON write before them is the masked RENG_EXECUTE).
    CHECK_EQ(rig.pci.writes.size(), 2);
  }
  {
    // The chip does not come back: CONFIG_MEMSIZE stays all ones; no GMCON programme.
    Rig rig(Gen::Gfx7, Chip::Kabini);
    rig.gpu.bar.poke(0x5428, 0xFFFFFFFFu);
    const PciResetResult r = pci_config_reset(rig.access, rig.info, rig.pci, PciAddress{0, 1, 0}, rig.rlc, rig.cp, &rig.display, nullptr);
    CHECK(r.status == PciResetStatus::MemsizeTimeout);
    CHECK(rig.gpu.bar.writes_to(0x3538).empty());
    CHECK_EQ(rig.gpu.bar.writes_to(0x3508).size(), 1);   // the masked write of step 3 only
    CHECK_EQ(rig.gpu.bar.read_count(0x5428), kRegisterTimeoutPolls + 1);
    CHECK(rig.time.now_us() >= kRegisterTimeoutPolls);
  }
  {
    // The display cannot be stopped: PCI untouched.
    Rig rig(Gen::Gfx7, Chip::Hawaii);
    rig.display.fail = true;
    const PciResetResult r = pci_config_reset(rig.access, rig.info, rig.pci, PciAddress{0, 1, 0}, rig.rlc, rig.cp, &rig.display, nullptr);
    CHECK(r.status == PciResetStatus::DisplayStopFailed);
    CHECK(rig.pci.writes.empty());
    CHECK(rig.gpu.bar.writes_to(0x20AC).empty());
  }
  CHECK(pci_reset_status_name(PciResetStatus::MemsizeTimeout)[0] != '?');
}

}  // namespace

int main() {
  test_detection();
  test_read_status();
  test_masks();
  test_soft_reset_gfx6();
  test_soft_reset_gfx7();
  test_soft_reset_refusals();
  test_pci_reset_gfx6();
  test_pci_reset_gfx7();
  if (g_failed != 0) {
    printf("AmdSiResetTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiResetTest: all passed\n");
  return 0;
}
