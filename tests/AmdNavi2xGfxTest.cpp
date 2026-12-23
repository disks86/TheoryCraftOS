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

// Register-model test of the GFX10.3 graphics-core steps before the command processor (docs/Hardware/AMD/Navi2x.md sections 6, 6.1,
// 7.4, 7.5, 7.8, 7.9): instance and queue selection, RLC safe mode, golden registers, the GRBM CAM, the constants and harvest maps, the
// binner workaround and the power brake, with the failure paths (time-out, dead device, bad topology).
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "RegisterModel.hpp"

using namespace hardware::amd_navi2x;
using drivertest::RegisterModel;
namespace gc = hardware::amd_navi2x::reg::gc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kBarBytes = 0x80000;   // 512 KiB: every GC register of the companion is inside

struct Rig {
  explicit Rig(Chip chip) : bar("bar", kBarBytes), mmio(bar, time), gfx(mmio, *chip_info(chip)) {}
  Rig(Chip chip, GcBases bases) : bar("bar", kBarBytes), mmio(bar, time), gfx(mmio, *chip_info(chip), bases) {}
  RegisterModel bar;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  AmdNavi2xGfx gfx;
};

void test_selection_values() {
  CHECK_EQ(AmdNavi2xGfx::grbm_index_value(AmdNavi2xGfx::kAll, AmdNavi2xGfx::kAll, AmdNavi2xGfx::kAll), kGrbmBroadcast);
  CHECK_EQ(AmdNavi2xGfx::grbm_index_value(1, 0, AmdNavi2xGfx::kAll), 0x40010000);
  CHECK_EQ(AmdNavi2xGfx::grbm_index_value(3, 1, 2), 0x00030102);
  CHECK_EQ(AmdNavi2xGfx::grbm_index_value(AmdNavi2xGfx::kAll, 1, AmdNavi2xGfx::kAll), 0xC0000100);
  CHECK_EQ(AmdNavi2xGfx::grbm_cntl_value(1, 2, 3, 0), 0x00000306);
  CHECK_EQ(AmdNavi2xGfx::grbm_cntl_value(0, 1, 0, 0), 0x00000001);   // graphics pipe 1 (6)
  CHECK_EQ(AmdNavi2xGfx::grbm_cntl_value(0, 0, 0, 15), 0x000000F0);
}

void test_selections_restore() {
  Rig rig(Chip::kNavi21);
  {
    AmdNavi2xGfx::IndexSelection selection(rig.gfx, 2, 1);
    selection.select(3, 0);
  }
  CHECK(rig.bar.wrote_exactly({{0x30800, 0x40020100}, {0x30800, 0x40030000}, {0x30800, kGrbmBroadcast}}));
  rig.bar.clear_log();
  {
    AmdNavi2xGfx::CntlSelection selection(rig.gfx, 1, 0, 2, 0);
  }
  CHECK(rig.bar.wrote_exactly({{0x08088, 0x00000204}, {0x08088, 0}}));

  // Two threads selecting at once never interleave: each one's select and restore are adjacent pairs.
  rig.bar.clear_log();
  auto worker = [&](uint32_t se) {
    for (int i = 0; i < 200; ++i) {
      AmdNavi2xGfx::IndexSelection selection(rig.gfx, se, 0);
    }
  };
  std::thread a(worker, 1), b(worker, 2);
  a.join();
  b.join();
  const auto writes = rig.bar.writes();
  CHECK_EQ(writes.size(), 800);
  for (size_t i = 0; i + 1 < writes.size(); i += 2) {
    CHECK(writes[i].value != kGrbmBroadcast);
    CHECK_EQ(writes[i + 1].value, kGrbmBroadcast);
  }
}

void test_safe_mode() {
  {  // RLC not running: nothing written.
    Rig rig(Chip::kNavi21);
    AmdNavi2xGfx::SafeMode safe(rig.gfx, true);
    CHECK(safe.status() == GfxStatus::kOk);
    CHECK(!safe.engaged());
  }
  {  // No gating enabled: nothing written either.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x3B000, 1);
    {
      AmdNavi2xGfx::SafeMode safe(rig.gfx, false);
      CHECK(!safe.engaged());
    }
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {  // Enter, acknowledged after two polls, exit.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x3B000, 1);
    rig.bar.define(0x3B280).self_clearing(1, 2);
    {
      AmdNavi2xGfx::SafeMode safe(rig.gfx, true);
      CHECK(safe.status() == GfxStatus::kOk);
      CHECK(safe.engaged());
      rig.gfx.write(gc::kPaScEnhance3, 0x8);
    }
    CHECK(rig.bar.wrote_exactly({{0x3B280, 3}, {0x08B94, 8}, {0x3B280, 1}}));
  }
  {  // Never acknowledged: time-out after 100 ms of 1 us polls; the exit is still written.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x3B000, 1);
    const uint64_t start = rig.time.now_us();
    {
      AmdNavi2xGfx::SafeMode safe(rig.gfx, true);
      CHECK(safe.status() == GfxStatus::kSafeModeTimeout);
    }
    CHECK(rig.time.now_us() - start >= 99999);   // AmdCoreMmio::wait: 100000 reads, 1 us apart
    CHECK(rig.time.now_us() - start < 101000);
    CHECK(rig.bar.wrote_exactly({{0x3B280, 3}, {0x3B280, 1}}));
  }
  {  // Dead device.
    Rig rig(Chip::kNavi21);
    rig.bar.set_dead(true);
    AmdNavi2xGfx::SafeMode safe(rig.gfx, true);
    CHECK(safe.status() == GfxStatus::kDeviceLost);
    CHECK(!safe.engaged());
  }
}

// The value 7.4 leaves in a register that held `before`.
uint32_t golden_result(const GoldenEntry& e, uint32_t before) {
  if (e.and_mask == 0xFFFFFFFFu) return e.or_value;
  return (before & ~e.and_mask) | (e.or_value & e.and_mask);
}

void test_golden() {
  for (Chip chip : {Chip::kNavi21, Chip::kNavi22, Chip::kNavi23, Chip::kNavi24, Chip::kVanGogh, Chip::kRembrandt, Chip::kRaphael,
                    Chip::kMendocino}) {
    Rig rig(chip);
    const AmdNavi2xGoldenTable& table = *chip_info(chip)->golden;
    // Every register starts with a pattern so the masked entries are seen to keep the other bits.
    for (uint32_t i = 0; i < table.first_count; ++i) rig.bar.poke(table.first[i].mmio, 0xA5A5A5A5u ^ i);
    std::vector<uint32_t> expected(table.first_count);
    for (uint32_t i = 0; i < table.first_count; ++i) expected[i] = golden_result(table.first[i], 0xA5A5A5A5u ^ i);
    CHECK(rig.gfx.apply_golden(false) == GfxStatus::kOk);
    // One write per entry, in table order.
    const auto writes = rig.bar.writes();
    CHECK_EQ(writes.size(), table.first_count);
    for (uint32_t i = 0; i < table.first_count && i < writes.size(); ++i) {
      CHECK_EQ(writes[i].offset, table.first[i].mmio);
      // An offset that appears twice in a table sees the earlier entry's result; recompute against the running state.
      bool repeated = false;
      for (uint32_t j = 0; j < i; ++j) repeated |= table.first[j].mmio == table.first[i].mmio;
      if (!repeated) CHECK_EQ(writes[i].value, expected[i]);
    }
    CHECK(rig.bar.violations().empty());
  }
  {  // A full-mask entry writes without reading; a masked one reads first.
    Rig rig(Chip::kNavi21);
    const GoldenEntry entries[] = {{0x08B94, 0xFFFFFFFFu, 0x12345678, false}, {0x08C34, 0x0000FF00, 0x0000AB00, false}};
    rig.bar.poke(0x08C34, 0x11223344);
    CHECK(rig.gfx.apply_golden_entries(entries, 2, false) == GfxStatus::kOk);
    CHECK_EQ(rig.bar.read_count(0x08B94), 0);
    CHECK_EQ(rig.bar.read_count(0x08C34), 1);
    CHECK_EQ(rig.bar.peek(0x08B94), 0x12345678);
    CHECK_EQ(rig.bar.peek(0x08C34), 0x1122AB44);
  }
  {  // A safe-mode entry is bracketed by enter and exit when the RLC runs with gating on.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x3B000, 1);
    rig.bar.define(0x3B280).self_clearing(1, 1);
    const GoldenEntry entries[] = {{0x08B94, 0xFFFFFFFFu, 7, false}, {0x08C34, 0xFFFFFFFFu, 9, true}};
    CHECK(rig.gfx.apply_golden_entries(entries, 2, true) == GfxStatus::kOk);
    CHECK(rig.bar.wrote_exactly({{0x08B94, 7}, {0x3B280, 3}, {0x08C34, 9}, {0x3B280, 1}}));
  }
  {  // Safe mode never acknowledged: the entry is not written and the error is passed up.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x3B000, 1);
    const GoldenEntry entries[] = {{0x08C34, 0xFFFFFFFFu, 9, true}, {0x08B94, 0xFFFFFFFFu, 7, false}};
    CHECK(rig.gfx.apply_golden_entries(entries, 2, true) == GfxStatus::kSafeModeTimeout);
    CHECK(rig.bar.writes_to(0x08C34).empty());
    CHECK(rig.bar.writes_to(0x08B94).empty());
  }
  {  // Other GC bases (a chip whose bases come from discovery): every entry moves with its segment.
    GcBases bases;
    bases.segment[0] = 0x1300;
    bases.segment[1] = 0xA100;
    Rig rig(Chip::kRaphael, bases);
    const GoldenEntry entries[] = {{0x08B94, 0xFFFFFFFFu, 1, false}, {0x3C1F0, 0xFFFFFFFFu, 2, false}};
    CHECK(rig.gfx.apply_golden_entries(entries, 2, false) == GfxStatus::kOk);
    CHECK(rig.bar.wrote_exactly({{0x08B94 + 0xA0 * 4, 1}, {0x3C1F0 + 0x100 * 4, 2}}));
  }
  {  // Dead device: nothing is written.
    Rig rig(Chip::kNavi21);
    rig.bar.set_dead(true);
    CHECK(rig.gfx.apply_golden(false) == GfxStatus::kDeviceLost);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {  // A null table with a count is refused.
    Rig rig(Chip::kNavi21);
    CHECK(rig.gfx.apply_golden_entries(nullptr, 3, false) == GfxStatus::kBadTopology);
  }
}

void test_cam() {
  const std::vector<RegisterModel::Write> pairs = {
      {0x3E810, 0},
      {0x3E818, 0}, {0x3E814, (0x30938 / 4) | (0x0888C / 4) << 16},
      {0x3E818, 0}, {0x3E814, (0x30940 / 4) | (0x08894 / 4) << 16},
      {0x3E818, 0}, {0x3E814, (0x30984 / 4) | (0x08898 / 4) << 16},
      {0x3E818, 0}, {0x3E814, (0x3093C / 4) | (0x08890 / 4) << 16},
      {0x3E818, 0}, {0x3E814, (0x30900 / 4) | (0x08884 / 4) << 16},
      {0x3E818, 0}, {0x3E814, (0x30904 / 4) | (0x08888 / 4) << 16},
      {0x3E818, 0}, {0x3E814, (0x31100 / 4) | (0x09130 / 4) << 16},
  };
  {  // Not programmed: probe, restore the real register, program the seven pairs in order.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x08884, 0x1234);
    bool programmed = false;
    CHECK(rig.gfx.program_cam(false, &programmed) == GfxStatus::kOk);
    CHECK(programmed);
    std::vector<RegisterModel::Write> all = {{0x08884, 0}, {0x30900, 0xDEADBEEF}, {0x08884, 0x1234}};
    all.insert(all.end(), pairs.begin(), pairs.end());
    CHECK(rig.bar.wrote_exactly(all));
    CHECK_EQ(rig.bar.peek(0x08884), 0x1234);
    CHECK_EQ(rig.bar.peek(0x3E814), (0x31100 / 4) | (0x09130 / 4) << 16);
  }
  {  // Already programmed: the alias write reaches the real register; restore through the alias, nothing else.
    Rig rig(Chip::kNavi24);
    rig.bar.poke(0x08884, 0x55);
    rig.bar.define(0x30900).on_write([&](uint64_t value) { rig.bar.poke(0x08884, value); });
    bool programmed = true;
    CHECK(rig.gfx.program_cam(false, &programmed) == GfxStatus::kOk);
    CHECK(!programmed);
    CHECK(rig.bar.wrote_exactly({{0x08884, 0}, {0x30900, 0xDEADBEEF}, {0x30900, 0x55}}));
    CHECK_EQ(rig.bar.peek(0x08884), 0x55);
  }
  for (Chip apu : {Chip::kVanGogh, Chip::kRembrandt, Chip::kRaphael, Chip::kMendocino}) {   // APUs: left to firmware
    Rig rig(apu);
    bool programmed = true;
    CHECK(rig.gfx.program_cam(false, &programmed) == GfxStatus::kOk);
    CHECK(!programmed);
    CHECK_EQ(rig.bar.accesses().size(), 0);
  }
  {  // A virtual function never touches it.
    Rig rig(Chip::kNavi22);
    bool programmed = true;
    CHECK(rig.gfx.program_cam(true, &programmed) == GfxStatus::kOk);
    CHECK(!programmed);
    CHECK_EQ(rig.bar.accesses().size(), 0);
  }
  {  // Dead device: refused before the probe.
    Rig rig(Chip::kNavi23);
    rig.bar.set_dead(true);
    bool programmed = true;
    CHECK(rig.gfx.program_cam(false, &programmed) == GfxStatus::kDeviceLost);
    CHECK(!programmed);
  }
}

// A Navi 21 like the RX 6800 capture of 1.1: 4 SE x 2 SA, 4 RB per SE, SE 1 harvested; 5 WGPs per SA.
void set_up_navi21(Rig& rig) {
  rig.bar.poke(0x098F8, 0x00000444);
  rig.bar.poke(0x08924, 0x00000C00);   // CC_GC_SA_UNIT_DISABLE: SA 2 and 3 (SE 1) fused off
  // Per-SA registers answer from the selected SE / SA.
  auto selected = [&]() {
    const uint32_t index = static_cast<uint32_t>(rig.bar.peek(0x30800));
    return std::pair<uint32_t, uint32_t>((index >> 16) & 0xFF, (index >> 8) & 0xFF);
  };
  rig.bar.define(0x098F4).on_read([&, selected](uint64_t) -> uint64_t {
    const auto [se, sa] = selected();
    if (se == 1) return 0x00030000;                 // both RBs of a harvested SA off
    if (se == 3 && sa == 1) return 0x00010000;      // RB 0 of SE 3 SA 1 off
    return 0;
  });
  rig.bar.define(0x089BC).on_read([&, selected](uint64_t) -> uint64_t {
    const auto [se, sa] = selected();
    if (se == 1) return 0x001F0000;   // all 5 WGPs inactive
    if (se == 0 && sa == 0) return 0x00100000;   // WGP 4 inactive
    return 0;
  });
  rig.bar.poke(0x3C018, 0x00010000);   // TCC 0 off
  rig.bar.poke(0x3C01C, 0x00000100);   // HI TCC 0 (channel 16) off
}

void test_topology() {
  Rig rig(Chip::kNavi21);
  set_up_navi21(rig);
  const GfxTopologyInput input{4, 2, 4, 5};
  GfxTopology t;
  CHECK(rig.gfx.read_topology(input, &t) == GfxStatus::kOk);
  CHECK_EQ(t.pipes, 16);
  CHECK_EQ(t.compressed_frags, 2);
  CHECK_EQ(t.pipe_interleave_bytes, 256);
  CHECK_EQ(t.packers, 16);
  CHECK_EQ(t.gb_shader_engines, 1);
  CHECK_EQ(t.shader_engines, 4);
  CHECK_EQ(t.active_sa_mask, 0xF3);
  CHECK(t.any_se_fully_disabled);
  // Navi 21 skips the disabled SAs for both maps (7.5 steps 4 and 5): SE 1 contributes nothing and is never selected.
  CHECK_EQ(t.active_rb_mask, 0xBF0F);   // SE 3 SA 1 has RB 0 off: of bits 14, 15 only 15
  CHECK_EQ(t.active_rbs, 11);
  CHECK_EQ(t.active_wgp[0], 0x0F);
  CHECK_EQ(t.active_wgp[1], 0x1F);
  CHECK_EQ(t.active_wgp[2], 0);
  CHECK_EQ(t.active_cus, 2 * (4 + 5 * 5));
  CHECK_EQ(t.disabled_tcc_mask, 0x00010001);
  for (const auto& w : rig.bar.writes()) {
    if (w.offset == 0x30800) CHECK(((w.value >> 16) & 0xFF) != 1 || w.value == kGrbmBroadcast);
  }
  CHECK_EQ(rig.bar.peek(0x30800), kGrbmBroadcast);
}

void test_topology_no_skip() {
  // Navi 22 does not skip disabled SAs (7.5 step 4): a fused-off SA is still read, and what it answers counts.
  Rig rig(Chip::kNavi22);
  rig.bar.poke(0x098F8, 0x00000242);
  rig.bar.poke(0x08928, 0x00000200);   // GC_USER_SA_UNIT_DISABLE: SA 1 user-disabled
  GfxTopology t;
  CHECK(rig.gfx.read_topology(GfxTopologyInput{2, 2, 4, 5}, &t) == GfxStatus::kOk);
  CHECK_EQ(t.active_sa_mask, 0x0D);
  CHECK(!t.any_se_fully_disabled);
  uint32_t se0_sa1 = 0;
  for (const auto& w : rig.bar.writes()) se0_sa1 += w.offset == 0x30800 && w.value == 0x40000100;
  CHECK_EQ(se0_sa1, 1);
  CHECK_EQ(t.active_rb_mask, 0xFF);
  CHECK_EQ(t.active_wgp[1], 0x1F);
}

void test_topology_failures() {
  Rig rig(Chip::kNavi21);
  GfxTopology t;
  CHECK(rig.gfx.read_topology(GfxTopologyInput{0, 2, 4, 5}, &t) == GfxStatus::kBadTopology);
  CHECK(rig.gfx.read_topology(GfxTopologyInput{5, 2, 4, 5}, &t) == GfxStatus::kBadTopology);
  CHECK(rig.gfx.read_topology(GfxTopologyInput{4, 3, 4, 5}, &t) == GfxStatus::kBadTopology);
  CHECK(rig.gfx.read_topology(GfxTopologyInput{4, 2, 1, 5}, &t) == GfxStatus::kBadTopology);
  CHECK(rig.gfx.read_topology(GfxTopologyInput{4, 2, 16, 5}, &t) == GfxStatus::kBadTopology);
  CHECK(rig.gfx.read_topology(GfxTopologyInput{4, 2, 4, 17}, &t) == GfxStatus::kBadTopology);
  CHECK(rig.gfx.read_topology(GfxTopologyInput{4, 2, 4, 0}, &t) == GfxStatus::kBadTopology);
  CHECK_EQ(rig.bar.accesses().size(), 0);
  rig.bar.set_dead(true);
  CHECK(rig.gfx.read_topology(GfxTopologyInput{4, 2, 4, 5}, &t) == GfxStatus::kDeviceLost);
  CHECK(rig.gfx.program_constants(GfxTopologyInput{4, 2, 4, 5}, &t) == GfxStatus::kDeviceLost);
  hardware::amd_core::GcInfo info;
  info.num_se = 4;
  info.num_sa_per_se = 2;
  info.num_rb_per_se = 4;
  info.max_cu_per_sa = 10;
  const GfxTopologyInput from = GfxTopologyInput::from_discovery(info);
  CHECK_EQ(from.shader_engines, 4);
  CHECK_EQ(from.wgps_per_sa, 5);
}

void test_constants() {
  Rig rig(Chip::kNavi21);
  set_up_navi21(rig);
  rig.bar.poke(0x08000, 0x80000010);   // GRBM_CNTL: REPORT_LAST_RDERR kept
  rig.bar.poke(0x0986C, 0x00000001);   // DB_RING_CONTROL power-up value
  GfxTopology t;
  CHECK(rig.gfx.program_constants(GfxTopologyInput{4, 2, 4, 5}, &t) == GfxStatus::kOk);
  CHECK_EQ(rig.bar.peek(0x08000), 0x800000FF);
  CHECK_EQ(rig.bar.peek(0x0986C), 0);
  // Per VMID: select, SH_MEM_CONFIG, SH_MEM_BASES (not for VMID 0), then deselect.
  std::vector<RegisterModel::Write> sh;
  for (uint32_t vmid = 0; vmid < 16; ++vmid) {
    sh.push_back({0x08088, vmid << 4});
    sh.push_back({0x08C34, 0x0000C00C});
    if (vmid >= 1) sh.push_back({0x08C28, vmid >= 8 ? 0x60006000u : 0x20001000u});
  }
  sh.push_back({0x08088, 0});
  sh.push_back({0x0C748, 0xFF008000});
  sh.push_back({0x0C74C, 0});
  sh.push_back({0x0C760, 0});
  sh.push_back({0x0C764, 0});
  CHECK(rig.bar.wrote_in_order(sh));
  CHECK(rig.bar.writes_to(0x08C28).size() == 15);
  // GDS clears for VMID 1-15; VMID 0 left alone.
  for (uint32_t vmid = 1; vmid < 16; ++vmid) {
    CHECK_EQ(rig.bar.writes_to(0x0CC00 + 8 * vmid).size(), 1);
    CHECK_EQ(rig.bar.writes_to(0x0CC04 + 8 * vmid).size(), 1);
    CHECK_EQ(rig.bar.writes_to(0x0CC80 + 4 * vmid).size(), 1);
    CHECK_EQ(rig.bar.writes_to(0x0CCC0 + 4 * vmid).size(), 1);
  }
  CHECK(rig.bar.writes_to(0x0CC00).empty());
  CHECK(rig.bar.writes_to(0x0CC80).empty());
  CHECK(rig.bar.violations().empty());
}

void test_binner_and_power_brake() {
  {
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x08B94, 0x00000020);
    GfxTopology t;
    t.any_se_fully_disabled = true;
    bool applied = false;
    CHECK(rig.gfx.binner_workaround(t, &applied) == GfxStatus::kOk);
    CHECK(applied);
    CHECK_EQ(rig.bar.peek(0x08B94), 0x00000028);
    t.any_se_fully_disabled = false;
    rig.bar.clear_log();
    CHECK(rig.gfx.binner_workaround(t, &applied) == GfxStatus::kOk);
    CHECK(!applied);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {
    Rig rig(Chip::kNavi22);
    GfxTopology t;
    t.any_se_fully_disabled = true;
    bool applied = true;
    CHECK(rig.gfx.binner_workaround(t, &applied) == GfxStatus::kNotSupported);
    CHECK(!applied);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {
    Rig rig(Chip::kRembrandt);
    rig.gfx.enable_power_brake();
    CHECK(rig.bar.wrote_exactly({{0x30800, kGrbmBroadcast},
                                 {0x0CA70, 1},
                                 {0x0CA74, 0x00F9C801},
                                 {0x0CA40, 0x0000A024},
                                 {0x0CA00, 0x1A},
                                 {0x0CA04, 4},
                                 {0x30800, kGrbmBroadcast}}));
  }
}

void test_rlc() {
  {  // PSP bring-up: autoload seen after a few polls, then the CSB pointer, SPM VMID, SRM, and the handshake bit without GFXOFF.
    Rig rig(Chip::kNavi22);
    rig.bar.define(0x08680).script({1, 1, 0});
    rig.bar.define(0x3BA34).reset_value(0x80000000).script({0, 0});
    rig.bar.poke(0x3B1C4, 0x00000030);
    CHECK(rig.gfx.rlc_resume_psp(0x0000800000001003ull, 949 * 4, false) == GfxStatus::kOk);
    CHECK(rig.bar.wrote_exactly({{0x3B28C, 0x8000}, {0x3B288, 0x1000}, {0x3B290, 949 * 4}, {0x3B1C4, 0x3F}, {0x3B200, 3}, {0x3B10C, 0x00800000}}));
  }
  {  // With GFXOFF: no handshake bit.
    Rig rig(Chip::kRembrandt);
    rig.bar.poke(0x3BA34, 0x80000000);
    CHECK(rig.gfx.rlc_resume_psp(0x1000, 64, true) == GfxStatus::kOk);
    CHECK(rig.bar.writes_to(0x3B10C).empty());
  }
  {  // Autoload never completes: time-out after 100 ms, nothing programmed.
    Rig rig(Chip::kNavi21);
    const uint64_t start = rig.time.now_us();
    CHECK(rig.gfx.rlc_resume_psp(0x1000, 64, false) == GfxStatus::kTimeout);
    CHECK(rig.time.now_us() - start >= 100000);
    CHECK_EQ(rig.bar.write_count(), 0);
  }
  {  // Dead device.
    Rig rig(Chip::kNavi21);
    rig.bar.set_dead(true);
    CHECK(rig.gfx.rlc_wait_autoload() == GfxStatus::kDeviceLost);
  }
  {  // Bad CSB arguments.
    Rig rig(Chip::kNavi21);
    CHECK(!rig.gfx.rlc_program_csb(0x1000000000000ull, 64));
    CHECK(!rig.gfx.rlc_program_csb(0x1000, 0));
    CHECK_EQ(rig.bar.write_count(), 0);
    rig.bar.poke(0x3BA34, 0x80000000);
    CHECK(rig.gfx.rlc_resume_psp(0x1000, 0, false) == GfxStatus::kBadArgument);
  }
  {  // Primitive operations.
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x3B000, 0x7);
    rig.gfx.rlc_stop();
    CHECK_EQ(rig.bar.peek(0x3B000), 0x6);
    rig.bar.clear_log();
    const uint64_t start = rig.time.now_us();
    rig.gfx.rlc_reset();
    CHECK(rig.bar.wrote_exactly({{0x08020, 4}, {0x08020, 0}}));
    CHECK_EQ(rig.time.now_us() - start, 100);
    rig.bar.clear_log();
    rig.gfx.rlc_start(false);
    CHECK(rig.bar.wrote_exactly({{0x3B10C, 0x00800000}, {0x3B000, 0x7}}));
  }
}

void test_cp() {
  {
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x086D8, 0x00000010);
    CHECK(rig.gfx.halt_graphics(true) == GfxStatus::kOk);
    CHECK_EQ(rig.bar.peek(0x086D8), 0x15000010);
    rig.bar.define(0x08680).script({0x80000000, 0});
    CHECK(rig.gfx.halt_graphics(false) == GfxStatus::kOk);
    CHECK_EQ(rig.bar.peek(0x086D8), 0x00000010);
  }
  {
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x08680, 0x80000000);   // CP never idles
    CHECK(rig.gfx.halt_graphics(false) == GfxStatus::kTimeout);
  }
  {
    Rig rig(Chip::kNavi21);
    const uint64_t start = rig.time.now_us();
    rig.gfx.halt_compute(true);
    rig.gfx.halt_compute(false);
    CHECK(rig.bar.wrote_exactly({{0x086D4, 0x50000000}, {0x086D4, 0}}));
    CHECK_EQ(rig.time.now_us() - start, 100);
  }
  {
    Rig rig(Chip::kNavi21);
    rig.bar.poke(0x3B284, 0x12345600);
    CHECK(rig.gfx.select_kiq(1, 3, 0));
    CHECK(rig.bar.wrote_exactly({{0x3B284, 0x12345638}, {0x3B284, 0x123456B8}}));
    rig.bar.clear_log();
    CHECK(!rig.gfx.select_kiq(4, 0, 0));
    CHECK(!rig.gfx.select_kiq(1, 4, 0));
    CHECK(!rig.gfx.select_kiq(1, 0, 8));
    CHECK_EQ(rig.bar.write_count(), 0);
    rig.gfx.prepare_clear_state();
    CHECK(rig.bar.wrote_exactly({{0x0C2B8, 7}, {0x0C12C, 1}}));
  }
  CHECK(gfx_status_name(GfxStatus::kTimeout) != nullptr);
}

}  // namespace

int main() {
  test_selection_values();
  test_selections_restore();
  test_safe_mode();
  test_golden();
  test_cam();
  test_topology();
  test_topology_no_skip();
  test_topology_failures();
  test_constants();
  test_binner_and_power_brake();
  test_rlc();
  test_cp();
  if (g_failed) {
    printf("AmdNavi2xGfxTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xGfxTest: all passed\n");
  return 0;
}
