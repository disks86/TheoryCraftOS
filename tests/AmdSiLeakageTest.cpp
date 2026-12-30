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

// Host test of the leakage voltages (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 4.9 and 5.5):
//   - GFX6: the revision 2 maximum for every id, the revision 3 voltage of each id, the results dropped (0, equal to the id), no answer;
//     the id test of 4.9 over every 16-bit value; the patch with its stop at an unknown id and the non-decreasing pass, 20000 random
//     tables against a reference written here; the VCE minimum;
//   - GFX7: the EVV path (the engine clock of the entry carrying each id, ids nobody carries, a failing call), the bin path for VDDC and
//     VDDCI, no leakage id; the patch of every table 5.5 names, values that are not listed ids left alone;
//   - the video BIOS adapter with no interpreter and an image without the tables.
#include <stdio.h>
#include <map>
#include <random>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiLeakage.hpp"

using namespace hardware;
using namespace hardware::amd_si;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// A video BIOS that answers from maps and records the calls.
struct FakeBios final : IAmdSiLeakageBios {
  int revision = 3;   // SetVoltage revision: 2 answers max_vddc, 3 vddc_of_id
  uint16_t max = 0;
  std::map<uint16_t, uint16_t> by_id;
  bool has_leakage = true;
  uint16_t leakage = 0x40;
  std::map<std::pair<int, uint16_t>, uint16_t> bins;   // (rail, id) -> mv for leakage id `leakage`
  std::map<std::pair<uint16_t, uint32_t>, uint16_t> evv;
  std::vector<std::pair<uint16_t, uint32_t>> evv_calls;
  int max_calls = 0, id_calls = 0;

  bool max_vddc(uint16_t* mv) override {
    ++max_calls;
    if (revision != 2) return false;
    *mv = max;
    return true;
  }
  bool vddc_of_id(uint16_t id, uint16_t* mv) override {
    ++id_calls;
    if (revision != 3) return false;
    auto it = by_id.find(id);
    *mv = it == by_id.end() ? 0 : it->second;
    return true;
  }
  bool leakage_id(uint16_t* id) override {
    *id = leakage;
    return has_leakage;
  }
  bool profiled_voltage(amd_atom::AtomLeakageRail rail, uint16_t id, uint16_t l, uint16_t* mv) override {
    if (l != leakage) return false;
    auto it = bins.find({static_cast<int>(rail), id});
    *mv = it == bins.end() ? 0 : it->second;
    return true;
  }
  bool evv_voltage(uint16_t id, uint32_t sclk, uint16_t* mv) override {
    evv_calls.push_back({id, sclk});
    auto it = evv.find({id, sclk});
    if (it == evv.end()) return false;
    *mv = it->second;
    return true;
  }
};

CiDependencyTable table(std::initializer_list<uint16_t> voltages) {
  CiDependencyTable t;
  for (uint16_t v : voltages) {
    t.entries[t.count].clock_10khz = 10000 * (t.count + 1);
    t.entries[t.count].voltage_mv = v;
    ++t.count;
  }
  return t;
}

void test_si_list() {
  FakeBios b;
  b.revision = 2;
  b.max = 1250;
  LeakageList l = si_leakage_vddc(b);
  CHECK_EQ(l.count, 4);
  for (uint32_t i = 0; i < 4; ++i) CHECK(l.entries[i].id == 0xFF01 + i && l.entries[i].mv == 1250);
  CHECK_EQ(b.max_calls, 4);
  CHECK_EQ(b.id_calls, 0);
  // Revision 3: each id its own voltage; 0 and an answer equal to the id are dropped.
  FakeBios c;
  c.by_id = {{0xFF01, 900}, {0xFF02, 0}, {0xFF03, 0xFF03}, {0xFF04, 1100}};
  l = si_leakage_vddc(c);
  CHECK(l.count == 2 && l.entries[0].id == 0xFF01 && l.entries[0].mv == 900 && l.entries[1].id == 0xFF04 && l.entries[1].mv == 1100);
  CHECK(c.max_calls == 4 && c.id_calls == 4);
  uint16_t mv = 0;
  CHECK(l.find(0xFF04, &mv) && mv == 1100);
  CHECK(!l.find(0xFF02, &mv));
  CHECK_EQ(l.highest(), 1100);
  // Neither revision: nothing.
  FakeBios d;
  d.revision = 1;
  CHECK_EQ(si_leakage_vddc(d).count, 0);
  // revision 2 with a maximum of 0.
  FakeBios e;
  e.revision = 2;
  CHECK_EQ(si_leakage_vddc(e).count, 0);
}

void test_si_id() {
  uint32_t n = 0;
  for (uint32_t v = 0; v <= 0xFFFF; ++v) {
    const bool want = v >= 0xFF01 && v <= 0xFF05;
    CHECK(si_is_leakage_id(static_cast<uint16_t>(v)) == want);
    n += want;
  }
  CHECK_EQ(n, 5);
}

void test_si_patch() {
  LeakageList l;
  l.keep(0xFF01, 900);
  l.keep(0xFF02, 1000);
  // Patched, then made non-decreasing from the top.
  CiDependencyTable t = table({0xFF02, 950, 0xFF01, 1100});
  CHECK(si_patch_dependency_table(&t, l));
  CHECK(t.entries[0].voltage_mv == 900 && t.entries[1].voltage_mv == 900 && t.entries[2].voltage_mv == 900 && t.entries[3].voltage_mv == 1100);
  // 0xFF05 is a leakage id the list does not have: stop, entries before it patched, no pass.
  t = table({0xFF02, 1200, 0xFF05, 0xFF01, 800});
  CHECK(!si_patch_dependency_table(&t, l));
  CHECK(t.entries[0].voltage_mv == 1000 && t.entries[1].voltage_mv == 1200 && t.entries[2].voltage_mv == 0xFF05 && t.entries[3].voltage_mv == 0xFF01);
  // 0xFF06 is not a leakage id on GFX6: a plain (large) value.
  t = table({1300, 0xFF06});
  CHECK(si_patch_dependency_table(&t, l) && t.entries[0].voltage_mv == 1300 && t.entries[1].voltage_mv == 0xFF06);
  t = table({});
  CHECK(si_patch_dependency_table(&t, l) && t.count == 0);
  t = table({0xFF01});
  CHECK(si_patch_dependency_table(&t, l) && t.entries[0].voltage_mv == 900);
  // Random tables against the reference.
  std::mt19937 rng(9);
  for (int iter = 0; iter < 20000; ++iter) {
    LeakageList list;
    for (uint16_t id = 0xFF01; id <= 0xFF05; ++id) {
      if (rng() % 3) list.keep(id, static_cast<uint16_t>(700 + rng() % 700));
    }
    CiDependencyTable in;
    in.count = rng() % 17;
    for (uint32_t i = 0; i < in.count; ++i) in.entries[i].voltage_mv = rng() % 4 ? static_cast<uint16_t>(700 + rng() % 700) : static_cast<uint16_t>(0xFF00 + rng() % 8);
    std::vector<uint16_t> ref;
    bool ok = true;
    for (uint32_t i = 0; i < in.count; ++i) ref.push_back(in.entries[i].voltage_mv);
    for (uint32_t i = 0; i < in.count && ok; ++i) {
      if (ref[i] >= 0xFF01 && ref[i] <= 0xFF05) {
        uint16_t mv = 0;
        if (list.find(ref[i], &mv)) ref[i] = mv; else ok = false;
      }
    }
    if (ok) {
      for (int j = static_cast<int>(in.count) - 2; j >= 0; --j) ref[j] = std::min(ref[j], ref[j + 1]);
    }
    CiDependencyTable out = in;
    CHECK(si_patch_dependency_table(&out, list) == ok);
    for (uint32_t i = 0; i < in.count; ++i) CHECK_EQ(out.entries[i].voltage_mv, ref[i]);
  }
  CHECK_EQ(si_vce_min_vddc(1100, l), 1000);
  CHECK_EQ(si_vce_min_vddc(950, l), 950);
  CHECK_EQ(si_vce_min_vddc(950, LeakageList{}), 950);
}

void test_list_keep() {
  LeakageList l;
  for (uint16_t i = 0; i < 12; ++i) l.keep(static_cast<uint16_t>(0xFF01 + i), static_cast<uint16_t>(800 + i));
  CHECK_EQ(l.count, kCiLeakageIds);
  l = LeakageList{};
  l.keep(0xFF01, 0);
  l.keep(0xFF02, 0xFF02);
  CHECK_EQ(l.count, 0);
}

void test_ci_lists() {
  CiPowerPlay pp;
  pp.vddc_on_sclk = table({800, 0xFF01, 0xFF03, 0xFF03, 1150});   // clocks 10000 .. 50000
  // EVV: ids 0xFF01 (clock 20000) and 0xFF03 (first entry, 30000) asked; the others nobody carries.
  FakeBios b;
  b.evv = {{{0xFF01, 20000}, 900}, {{0xFF03, 30000}, 1000}};
  CiLeakage l = ci_leakage_voltages(b, pp, true);
  CHECK(b.evv_calls == (std::vector<std::pair<uint16_t, uint32_t>>{{0xFF01, 20000}, {0xFF03, 30000}}));
  CHECK(l.vddc.count == 2 && l.vddc.entries[0].id == 0xFF01 && l.vddc.entries[0].mv == 900 && l.vddc.entries[1].mv == 1000);
  CHECK_EQ(l.vddci.count, 0);
  // A failing EVV call: that id has no voltage.
  b.evv.erase({0xFF01, 20000});
  l = ci_leakage_voltages(b, pp, true);
  CHECK(l.vddc.count == 1 && l.vddc.entries[0].id == 0xFF03);
  // Bins.
  FakeBios c;
  c.bins = {{{0, 0xFF01}, 905}, {{0, 0xFF08}, 1210}, {{1, 0xFF02}, 950}, {{0, 0xFF04}, 0}, {{1, 0xFF05}, 0xFF05}};
  l = ci_leakage_voltages(c, pp, false);
  CHECK(l.vddc.count == 2 && l.vddc.entries[0].id == 0xFF01 && l.vddc.entries[1].id == 0xFF08 && l.vddc.entries[1].mv == 1210);
  CHECK(l.vddci.count == 1 && l.vddci.entries[0].id == 0xFF02 && l.vddci.entries[0].mv == 950);
  CHECK(c.evv_calls.empty());
  c.has_leakage = false;
  l = ci_leakage_voltages(c, pp, false);
  CHECK(l.vddc.count == 0 && l.vddci.count == 0);
}

void test_ci_patch() {
  CiPowerPlay pp;
  pp.vddc_on_sclk = table({800, 0xFF01, 0xFF02});
  pp.vddc_on_mclk = table({0xFF02, 1000});
  pp.vddci_on_mclk = table({0xFF01, 0xFF02});
  pp.mvdd_on_mclk = table({0xFF01});
  pp.uvd_count = 2;
  pp.uvd[0].voltage_mv = 0xFF01;
  pp.uvd[1].voltage_mv = 950;
  pp.vce = table({0xFF02});
  pp.samu = table({0xFF01});
  pp.acp = table({0xFF02, 0xFF07});
  pp.phase_count = 1;
  pp.phase[0].voltage_mv = 0xFF02;
  pp.dc_max_vddc = 0xFF01;
  pp.dc_max_vddci = 0xFF01;
  pp.cac_count = 2;
  pp.cac[0].vddc = 0xFF01;
  pp.cac[1].vddc = 0xFF02;
  CiLeakage l;
  l.vddc.keep(0xFF01, 900);
  l.vddc.keep(0xFF02, 1100);
  l.vddci.keep(0xFF01, 850);
  ci_patch_leakage(&pp, l);
  CHECK(pp.vddc_on_sclk.entries[0].voltage_mv == 800 && pp.vddc_on_sclk.entries[1].voltage_mv == 900 && pp.vddc_on_sclk.entries[2].voltage_mv == 1100);
  CHECK(pp.vddc_on_mclk.entries[0].voltage_mv == 1100 && pp.vddc_on_mclk.entries[1].voltage_mv == 1000);
  CHECK(pp.vddci_on_mclk.entries[0].voltage_mv == 850 && pp.vddci_on_mclk.entries[1].voltage_mv == 0xFF02);
  CHECK(pp.mvdd_on_mclk.entries[0].voltage_mv == 0xFF01);   // MVDD is not patched
  CHECK(pp.uvd[0].voltage_mv == 900 && pp.uvd[1].voltage_mv == 950);
  CHECK(pp.vce.entries[0].voltage_mv == 1100 && pp.samu.entries[0].voltage_mv == 900);
  CHECK(pp.acp.entries[0].voltage_mv == 1100 && pp.acp.entries[1].voltage_mv == 0xFF07);
  CHECK(pp.phase[0].voltage_mv == 1100 && pp.dc_max_vddc == 900 && pp.dc_max_vddci == 850);
  CHECK(pp.cac[0].vddc == 900 && pp.cac[1].vddc == 1100);
  // Empty lists change nothing.
  const CiPowerPlay before = pp;
  ci_patch_leakage(&pp, CiLeakage{});
  CHECK(pp.vddc_on_sclk.entries[1].voltage_mv == before.vddc_on_sclk.entries[1].voltage_mv && pp.acp.entries[1].voltage_mv == 0xFF07);
}

void test_adapter() {
  amdatomtest::ImageBuilder b;
  std::vector<uint8_t> bytes = b.build();
  amd_atom::AmdAtomImage image;
  CHECK(image.open(ConstByteView(bytes.data(), bytes.size())) == amd_atom::AtomError::None);
  AmdSiAtomLeakageBios bios(nullptr, image);
  uint16_t v = 7;
  CHECK(!bios.max_vddc(&v) && !bios.vddc_of_id(0xFF01, &v) && !bios.leakage_id(&v) && !bios.evv_voltage(0xFF01, 1000, &v));
  CHECK(!bios.profiled_voltage(amd_atom::AtomLeakageRail::Vddc, 0xFF01, 1, &v));
  CHECK_EQ(si_leakage_vddc(bios).count, 0);
  CiPowerPlay pp;
  const CiLeakage l = ci_leakage_voltages(bios, pp, false);
  CHECK(l.vddc.count == 0 && l.vddci.count == 0);
}

}  // namespace

int main() {
  test_si_list();
  test_si_id();
  test_si_patch();
  test_list_keep();
  test_ci_lists();
  test_ci_patch();
  test_adapter();
  if (g_failed == 0) printf("AmdSiLeakageTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
