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

// The PAT and MOCS tables and their programming (Xe2Xe3.md 9.5, 9.6). Expected values are worked out here from the document's
// columns, independently of the generated header.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelXe2Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Cache.hpp"

using namespace hardware::intel_xe2;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelXe2Device;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMedia = 0x380000;

void test_entry_encoding() {
  CHECK(pat_value(1, 1, 3, 3, 3, 3) == 0x6FF);
  CHECK(pat_value(0, 0, 0, 0, 3, 3) == 0x0F);
  CHECK(pat_register(0) == 0x4800 && pat_register(7) == 0x481C && pat_register(8) == 0x4848 && pat_register(31) == 0x48A4);
  CHECK(pat_coherency(0x0E) == Coherency::OneWay && pat_l3_policy(0x30) == L3Policy::Uncached && pat_compressed(0x200));
}

void test_tables() {
  Xe2PatTable t;
  CHECK(!pat_table(1270, &t));
  // 20.04 (Lunar Lake): 32 entries, no 16, 18, 19.
  CHECK(pat_table(2004, &t) && t.count == 32 && t.has_compression);
  CHECK(t.value[0] == 0x0C && t.value[1] == 0x0E && t.value[2] == 0x0F && t.value[3] == 0x3C);
  CHECK(t.value[4] == 0x32 && t.value[5] == 0x3E && t.value[6] == 0x41C && t.value[7] == 0x33 && t.value[8] == 0x30);
  CHECK(t.value[9] == 0x20C && t.value[10] == 0x230 && t.value[11] == 0x61C && t.value[12] == 0x23C);
  CHECK(t.value[13] == 0 && t.listed[13] && t.value[14] == 0x200 && t.value[15] == 0x614);
  CHECK(!t.listed[16] && t.value[16] == 0 && !t.listed[17] && !t.listed[18] && !t.listed[19]);
  CHECK(t.value[20] == 0x4C && t.value[21] == 0x24C && t.value[22] == 0x4E && t.value[23] == 0x4F);
  CHECK(t.value[24] == 0x8C && t.value[25] == 0x28C && t.value[26] == 0x8E && t.value[27] == 0x8F);
  CHECK(t.value[28] == 0xCC && t.value[29] == 0x2CC && t.value[30] == 0xCE && t.value[31] == 0xCF);
  // 20.01 (Battlemage): 28 entries.
  CHECK(pat_table(2001, &t) && t.count == 28 && !t.listed[28] && t.value[28] == 0 && t.value[27] == 0x8F);
  // 30.00: entry 16 appears.
  CHECK(pat_table(3000, &t) && t.listed[16] && t.value[16] == 0x20E && !t.listed[18]);
  // 35.10: 16, 18, 19.
  CHECK(pat_table(3510, &t) && t.value[16] == 0x20E && t.value[18] == 0x42C && t.value[19] == 0x42E && !t.listed[17]);
  // 35.11: own table, no compression bit.
  CHECK(pat_table(3511, &t) && t.count == 32 && !t.has_compression);
  CHECK(t.value[0] == 0x00 && t.value[1] == 0x02 && t.value[2] == 0x03 && t.value[3] == 0x3C && t.value[4] == 0x3E);
  CHECK(t.value[5] == 0x30 && t.value[6] == 0x32 && t.value[7] == 0x33 && t.value[8] == 0x0C && t.value[9] == 0x0E && t.value[10] == 0x0F);
  CHECK(!t.listed[11] && !t.listed[22] && t.value[23] == 0x40 && t.value[25] == 0x43 && t.value[26] == 0x80 && t.value[31] == 0xC3);
  for (uint32_t i = 0; i < 32; ++i) CHECK(!pat_compressed(t.value[i]));
}

void test_special_entries() {
  Xe2PatSpecial s = pat_special(2004, Gt::Primary, false);   // integrated 20.xx: ATS only
  CHECK(s.write_ats && s.ats == 0x0F && !s.write_pta && !s.write_tr_pta);
  s = pat_special(2001, Gt::Media, true);                    // discrete: PTA too, on both GTs
  CHECK(s.write_ats && s.ats == 0x0F && s.write_pta && s.pta == 0x0C && !s.write_tr_pta);
  s = pat_special(3510, Gt::Primary, false);
  CHECK(s.write_pta && s.pta == 0x03 && s.write_tr_pta && s.tr_pta == 0);
  s = pat_special(3510, Gt::Media, false);
  CHECK(s.write_pta && s.pta == 0x02 && s.write_tr_pta && s.tr_pta == 0);
  s = pat_special(3511, Gt::Primary, true);
  CHECK(s.write_ats && s.ats == 0x03 && s.write_pta && s.pta == 0 && !s.write_tr_pta);
}

void test_program_both_gts() {
  FakeIntelXe2Device dev;
  dev.add_steering(0);
  dev.add_steering(kMedia);
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Steering steering(mmio, time, 2001, 1301);
  // Primary GT of Battlemage: 28 multicast writes, each under the semaphore, then ATS and PTA.
  CHECK(program_pat(mmio, steering, Gt::Primary, 2001, true));
  std::vector<drivertest::RegisterModel::Write> want;
  Xe2PatTable t;
  CHECK(pat_table(2001, &t));
  for (uint32_t i = 0; i < 28; ++i) {
    want.push_back({pat_register(i), t.value[i]});
    want.push_back({0xFD0, 1});
  }
  want.push_back({0x47FC, 0x0F});
  want.push_back({0xFD0, 1});
  want.push_back({0x4820, 0x0C});
  want.push_back({0xFD0, 1});
  CHECK(dev.regs.wrote_exactly(want));
  CHECK(dev.regs.writes_to(pat_register(28)).empty());
  CHECK(dev.protocol_errors() == 0);
  // Media GT: plain writes at + 0x380000, no semaphore.
  dev.regs.clear_log();
  CHECK(program_pat(mmio, steering, Gt::Media, 2001, true));
  CHECK(dev.regs.write_count() == 30 && dev.semaphore_takes(kMedia) == 0);
  CHECK(dev.regs.writes_to(kMedia + 0x4800).size() == 1 && dev.regs.writes_to(kMedia + 0x4820) == std::vector<uint64_t>{0x0C});
  CHECK(dev.regs.writes_to(kMedia + 0x4848 + 4 * 19).back() == 0x8F);
  // 35.10, media GT: 32 entries then ATS, PTA 0x02, TR_PTA 0.
  dev.regs.clear_log();
  CHECK(program_pat(mmio, steering, Gt::Media, 3510, false));
  const auto w = dev.regs.writes();
  CHECK(w.size() == 35);
  if (w.size() == 35) {
    CHECK(w[32].offset == kMedia + 0x47FC && w[32].value == 0x0F);
    CHECK(w[33].offset == kMedia + 0x4820 && w[33].value == 0x02);
    CHECK(w[34].offset == kMedia + 0x48CC && w[34].value == 0);
    CHECK(w[18].offset == kMedia + 0x4848 + 4 * 10 && w[18].value == 0x42C);
  }
  CHECK(!program_pat(mmio, steering, Gt::Primary, 1270, false));
  CHECK(dev.regs.violations().empty());
}

void test_indices_and_user_checks() {
  Xe2PatIndices i = pat_indices(2004);
  CHECK(i.uncached == 3 && i.write_through == 15 && i.write_back == 2 && i.uncached_compressed == 12 && i.write_back_compressed == kNoPatIndex);
  i = pat_indices(3000);
  CHECK(i.write_back_compressed == 16 && i.uncached_compressed == 12);
  i = pat_indices(3510);
  CHECK(i.write_back_compressed == 16 && i.write_through == 15);
  i = pat_indices(3511);
  CHECK(i.uncached == 3 && i.write_through == 3 && i.write_back == 2 && i.uncached_compressed == kNoPatIndex && i.write_back_compressed == kNoPatIndex);
  // The kernel's own entries are what their names say.
  Xe2PatTable t;
  CHECK(pat_table(3000, &t));
  CHECK(pat_l3_policy(t.value[3]) == L3Policy::Uncached && pat_coherency(t.value[2]) == Coherency::TwoWay);
  CHECK(pat_compressed(t.value[12]) && pat_compressed(t.value[16]) && pat_coherency(t.value[16]) == Coherency::OneWay);

  CHECK(pat_table(2001, &t));
  CHECK(check_user_pat_index(t, 28, false, true, false) == PatCheck::OutOfRange);
  CHECK(check_user_pat_index(t, 27, true, true, false) == PatCheck::Ok);
  CHECK(check_user_pat_index(t, 0, true, true, false) == PatCheck::NoCoherencyCached);    // WC entry for a CPU-cached buffer
  CHECK(check_user_pat_index(t, 0, false, true, false) == PatCheck::Ok);
  CHECK(check_user_pat_index(t, 9, false, true, false) == PatCheck::Ok);
  CHECK(check_user_pat_index(t, 9, false, false, false) == PatCheck::CompressionRefused);  // no flat CCS
  CHECK(check_user_pat_index(t, 9, false, true, true) == PatCheck::CompressionRefused);    // no-compression flag
  CHECK(pat_table(2004, &t));
  CHECK(check_user_pat_index(t, 31, false, false, false) == PatCheck::Ok);
  CHECK(check_user_pat_index(t, 32, false, false, false) == PatCheck::OutOfRange);
  CHECK(pat_table(3511, &t));
  CHECK(check_user_pat_index(t, 1, true, false, true) == PatCheck::Ok);
}

void test_mocs() {
  const uint16_t (&x)[kMocsEntries] = mocs_table(Xe2Platform::Battlemage);
  CHECK(x[0] == 0x00C && x[1] == 0x10C && x[2] == 0x130 && x[3] == 0x13C && x[4] == 0x100);
  for (uint32_t n = 5; n < 16; ++n) CHECK(x[n] == x[4]);
  CHECK(&mocs_table(Xe2Platform::LunarLake) == &x && &mocs_table(Xe2Platform::NovaLakeP) == &x);
  const uint16_t (&c)[kMocsEntries] = mocs_table(Xe2Platform::CrescentIsland);
  CHECK(c[0] == 0x00C && c[1] == 0x03C && c[2] == 0x00C && c[3] == 0x030 && c[4] == 0x000 && c[15] == 0);
  CHECK(mocs_indices(Xe2Platform::PantherLake).uncached == 3 && mocs_indices(Xe2Platform::PantherLake).write_back == 4);
  CHECK(mocs_indices(Xe2Platform::CrescentIsland).uncached == 1 && mocs_indices(Xe2Platform::CrescentIsland).write_back == 4);
  // The driver's uncached index really is L3 and L4 uncached, its write-back index write-back in both.
  CHECK(((x[3] >> 4) & 3) == 3 && ((x[3] >> 2) & 3) == 3 && ((x[4] >> 4) & 3) == 0 && ((x[4] >> 2) & 3) == 0);
  CHECK(((c[1] >> 4) & 3) == 3 && ((c[1] >> 2) & 3) == 3);
  CHECK(mocs_field(kMesaMocsIndex, false) == 2 && mocs_field(kMesaMocsIndex, true) == 3);

  FakeIntelXe2Device dev;
  dev.add_steering(0);
  dev.add_steering(kMedia);
  FakeDriverTime time;
  IntelXe2Mmio mmio(dev.regs, false);
  IntelXe2Steering steering(mmio, time, 2004, 2000);
  program_mocs(steering, Gt::Primary, Xe2Platform::LunarLake);
  program_mocs(steering, Gt::Media, Xe2Platform::LunarLake);
  for (uint32_t n = 0; n < 16; ++n) {
    CHECK(dev.regs.writes_to(0x4000 + 4 * n) == std::vector<uint64_t>{x[n]});
    CHECK(dev.regs.writes_to(kMedia + 0x4000 + 4 * n) == std::vector<uint64_t>{x[n]});
  }
  CHECK(dev.semaphore_takes(0) == 16 && dev.semaphore_takes(kMedia) == 16 && dev.protocol_errors() == 0);
}

}  // namespace

int main() {
  test_entry_encoding();
  test_tables();
  test_special_entries();
  test_program_both_gts();
  test_indices_and_user_checks();
  test_mocs();
  if (g_failed) {
    printf("IntelXe2CacheTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXe2CacheTest: all passed\n");
  return 0;
}
