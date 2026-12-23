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

// The R7xx SMC tables (docs/Hardware/AMD/R600R700.md 8.4 "Tables in SMC RAM", R600R700.Dpm.md 7.6, 7.8, 7.10 step 4): the byte layout
// of the 1304-byte state table at every field boundary in both memory clock forms, the round trip, short buffers, every truncated
// prefix and every single-bit flip of the decoder, the upload to 0xB000 and the state copy over its slot against the SMC model (also
// while the firmware is halted), read-back, the soft registers and their bounds, the response times, R6xx refusals, and threads.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdR600Smc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600SmcTable.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

struct Board {
  explicit Board(Family family, uint16_t device)
      : chip(AmdR600Chip::for_tests(family, device)), bar("bar2", 0x10000), smc_model(bar), mmio(bar, chip, time), smc(mmio),
        tables(smc, chip) {}
  AmdR600Chip chip;
  RegisterModel bar;
  FakeDriverTime time;
  FakeAmdR600Smc smc_model;
  AmdR600Mmio mmio;
  AmdR600Smc smc;
  AmdR600SmcTables tables;
};

uint32_t be32_at(const std::vector<uint8_t>& b, uint32_t at) {
  return uint32_t{b[at]} << 24 | uint32_t{b[at + 1]} << 16 | uint32_t{b[at + 2]} << 8 | b[at + 3];
}

// A table whose every field holds a value derived from `seed` and its position, so that a misplaced field shows.
AmdR600SmcLevel make_level(uint32_t seed) {
  AmdR600SmcLevel l;
  l.arb_value = static_cast<uint8_t>(seed + 1);
  l.seq_value = static_cast<uint8_t>(seed + 2);
  l.display_watermark = static_cast<uint8_t>(seed + 3);
  l.gen2_pcie = static_cast<uint8_t>(seed + 4);
  l.gen2_xsp = static_cast<uint8_t>(seed + 5);
  l.backbias = static_cast<uint8_t>(seed + 6);
  l.strobe_mode = static_cast<uint8_t>(seed + 7);
  l.mc_flags = static_cast<uint8_t>(seed + 8);
  l.a_t = 0xA0000000u + seed;
  l.b_sp = 0xB0000000u + seed;
  l.sclk = {0xC1000000u + seed, 0xC2000000u + seed, 0xC3000000u + seed, 0xC4000000u + seed, 0xC5000000u + seed, 0xC6000000u + seed};
  l.mclk770 = {0xD1000000u + seed, 0xD2000000u + seed, 0xD3000000u + seed, 0xD4000000u + seed, 0xD5000000u + seed,
               0xD6000000u + seed, 0xD7000000u + seed, 0xD8000000u + seed, 0xD9000000u + seed};
  l.mclk730 = {0xE1000000u + seed, 0xE2000000u + seed, 0xE3000000u + seed, 0xE4000000u + seed,
               0xE5000000u + seed, 0xE6000000u + seed, 0xE7000000u + seed, 0xE8000000u + seed};
  l.vddc = {static_cast<uint16_t>(0x1100 + seed), static_cast<uint8_t>(0x21 + seed)};
  l.mvdd = {static_cast<uint16_t>(0x1200 + seed), static_cast<uint8_t>(0x22 + seed)};
  l.vddci = {static_cast<uint16_t>(0x1300 + seed), static_cast<uint8_t>(0x23 + seed)};
  l.state_flags = static_cast<uint8_t>(0x40 + seed);
  return l;
}

AmdR600SmcStateTable make_table() {
  AmdR600SmcStateTable t;
  t.thermal_protect_type = smc_table::kThermalExternal;
  t.system_flags = smc_table::kSystemGpioDc | smc_table::kSystemGddr5;
  t.max_vddc_index = 5;
  t.extra_flags = smc_table::kExtraDontWaitForVblank;
  for (uint32_t i = 0; i < kSmcSmioEntries; ++i) {
    t.high_smio[i] = static_cast<uint8_t>(0x80 + i);
    t.low_smio[i] = 0x01020300u + i;
  }
  for (uint32_t i = 0; i < 4; ++i) {
    t.high_mask[i] = static_cast<uint8_t>(0x90 + i);
    t.low_mask[i] = 0x0A0B0C00u + i;
  }
  for (uint32_t s = 0; s < 4; ++s) {
    t.states[s].flags = static_cast<uint8_t>(0x60 + s);
    for (uint32_t l = 0; l < 3; ++l) t.states[s].levels[l] = make_level(s * 16 + l * 4);
  }
  return t;
}

std::vector<uint8_t> encode(const AmdR600SmcStateTable& t, AmdR600SmcMclkForm form) {
  std::vector<uint8_t> out(kSmcStateTableBytes, 0xEE);
  CHECK(encode_state_table(t, form, ByteView(out.data(), out.size())));
  return out;
}

void test_layout() {
  const AmdR600SmcStateTable t = make_table();
  const std::vector<uint8_t> b = encode(t, AmdR600SmcMclkForm::Rv770);
  CHECK(b[0] == 0x01 && b[1] == 0x05 && b[2] == 5 && b[3] == 0x08);
  CHECK(b[4] == 0x80 && b[35] == 0x80 + 31);
  CHECK(be32_at(b, 36) == 0x01020300u && be32_at(b, 36 + 31 * 4) == 0x01020300u + 31);
  CHECK(b[164] == 0x90 && b[167] == 0x93);
  CHECK(be32_at(b, 168) == 0x0A0B0C00u && be32_at(b, 180) == 0x0A0B0C03u);
  for (uint32_t s = 0; s < 4; ++s) {
    const uint32_t state = kSmcTableHeaderBytes + s * kSmcSwStateBytes;
    CHECK(b[state] == 0x60 + s && b[state + 1] == 0 && b[state + 2] == 0 && b[state + 3] == 0);
    for (uint32_t l = 0; l < 3; ++l) {
      const uint32_t at = state + 4 + l * kSmcLevelBytes, seed = s * 16 + l * 4;
      for (uint32_t k = 0; k < 8; ++k) CHECK(b[at + k] == static_cast<uint8_t>(seed + 1 + k));
      CHECK(be32_at(b, at + 8) == 0xA0000000u + seed && be32_at(b, at + 12) == 0xB0000000u + seed);
      for (uint32_t k = 0; k < 6; ++k) CHECK(be32_at(b, at + 16 + 4 * k) == 0xC1000000u + 0x01000000u * k + seed);
      for (uint32_t k = 0; k < 9; ++k) CHECK(be32_at(b, at + 40 + 4 * k) == 0xD1000000u + 0x01000000u * k + seed);
      CHECK(b[at + 76] == 0x11 && b[at + 77] == static_cast<uint8_t>(seed) && b[at + 78] == 0x21 + seed && b[at + 79] == 0);
      CHECK(b[at + 80] == 0x12 && b[at + 82] == 0x22 + seed && b[at + 84] == 0x13 && b[at + 86] == 0x23 + seed);
      CHECK(b[at + 88] == 0 && b[at + 89] == 0 && b[at + 90] == 0x40 + seed && b[at + 91] == 0);
    }
  }
  CHECK(smc_slot_address(AmdR600SmcSlot::Driver) == 0xB000 + 184 + 560);

  // The RV730 form: eight words, then a zero word to fill the union.
  const std::vector<uint8_t> c = encode(t, AmdR600SmcMclkForm::Rv730);
  const uint32_t at = kSmcTableHeaderBytes + 4;
  for (uint32_t k = 0; k < 8; ++k) CHECK(be32_at(c, at + 40 + 4 * k) == 0xE1000000u + 0x01000000u * k);
  CHECK(be32_at(c, at + 72) == 0);
  CHECK(c[at + 76] == 0x11);
}

void test_round_trip_and_short() {
  const AmdR600SmcStateTable t = make_table();
  for (AmdR600SmcMclkForm form : {AmdR600SmcMclkForm::Rv770, AmdR600SmcMclkForm::Rv730}) {
    const std::vector<uint8_t> b = encode(t, form);
    AmdR600SmcStateTable back;
    CHECK(decode_state_table(ConstByteView(b.data(), b.size()), form, &back));
    CHECK(encode(back, form) == b);
    AmdR600SmcSwState state;
    CHECK(decode_sw_state(ConstByteView(b.data(), b.size()).subview(kSmcTableHeaderBytes + kSmcSwStateBytes), form, &state));
    uint8_t one[kSmcSwStateBytes];
    CHECK(encode_sw_state(state, form, ByteView(one, sizeof(one))));
    bool same = true;
    for (uint32_t i = 0; i < kSmcSwStateBytes; ++i) same &= one[i] == b[kSmcTableHeaderBytes + kSmcSwStateBytes + i];
    CHECK(same);
  }
  std::vector<uint8_t> small(kSmcStateTableBytes - 1);
  CHECK(!encode_state_table(t, AmdR600SmcMclkForm::Rv770, ByteView(small.data(), small.size())));
  CHECK(!encode_sw_state(t.states[0], AmdR600SmcMclkForm::Rv770, ByteView(small.data(), kSmcSwStateBytes - 1)));
  AmdR600SmcStateTable back;
  AmdR600SmcSwState state;
  CHECK(!decode_state_table(ConstByteView(small.data(), small.size()), AmdR600SmcMclkForm::Rv770, &back));
  CHECK(!decode_sw_state(ConstByteView(small.data(), kSmcSwStateBytes - 1), AmdR600SmcMclkForm::Rv770, &state));
}

// Every truncated prefix is refused; every single-bit flip decodes and encodes back to the flipped bytes, except in the padding (which
// the encoder writes as 0) and, in the RV730 form, the unused last word of the memory union.
void test_truncation_and_flips() {
  AmdR600SmcStateTable ones;
  ones.thermal_protect_type = ones.system_flags = ones.max_vddc_index = ones.extra_flags = 0xFF;
  for (uint8_t& v : ones.high_smio) v = 0xFF;
  for (uint32_t& v : ones.low_smio) v = 0xFFFFFFFFu;
  for (uint8_t& v : ones.high_mask) v = 0xFF;
  for (uint32_t& v : ones.low_mask) v = 0xFFFFFFFFu;
  for (AmdR600SmcSwState& s : ones.states) {
    s.flags = 0xFF;
    for (AmdR600SmcLevel& l : s.levels) {
      l = make_level(0);
      l.arb_value = l.seq_value = l.display_watermark = l.gen2_pcie = l.gen2_xsp = l.backbias = l.strobe_mode = l.mc_flags = 0xFF;
      l.a_t = l.b_sp = 0xFFFFFFFFu;
      l.sclk = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
      l.mclk770 = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
      l.mclk730 = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u};
      l.vddc = l.mvdd = l.vddci = {0xFFFF, 0xFF};
      l.state_flags = 0xFF;
    }
  }
  const AmdR600SmcStateTable t = make_table();
  for (AmdR600SmcMclkForm form : {AmdR600SmcMclkForm::Rv770, AmdR600SmcMclkForm::Rv730}) {
    const std::vector<uint8_t> used = encode(ones, form);   // 0 where nothing is encoded
    const std::vector<uint8_t> b = encode(t, form);
    AmdR600SmcStateTable back;
    for (uint32_t n = 0; n < kSmcStateTableBytes; ++n) CHECK(!decode_state_table(ConstByteView(b.data(), n), form, &back));
    uint32_t mismatches = 0;
    for (uint32_t bit = 0; bit < kSmcStateTableBytes * 8; ++bit) {
      std::vector<uint8_t> flipped = b;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      if (!decode_state_table(ConstByteView(flipped.data(), flipped.size()), form, &back)) {
        ++mismatches;
        continue;
      }
      std::vector<uint8_t> again = encode(back, form);
      for (uint32_t i = 0; i < kSmcStateTableBytes; ++i) {
        if (used[i] == 0) flipped[i] = 0;
      }
      mismatches += again != flipped;
    }
    CHECK(mismatches == 0);
  }
}

void test_upload() {
  Board b(Family::RV770, 0x9440);
  b.smc_model.fill_ram(0xEE);
  b.smc.stop();
  const AmdR600SmcStateTable t = make_table();
  CHECK(b.tables.present() && b.tables.form() == AmdR600SmcMclkForm::Rv770);
  CHECK(b.tables.upload(t) == AmdR600SmcStatus::Ok);
  const std::vector<uint8_t> want = encode(t, AmdR600SmcMclkForm::Rv770);
  bool same = true;
  for (uint32_t i = 0; i < kSmcStateTableBytes; ++i) same &= b.smc_model.ram(kSmcStateTable + i) == want[i];
  CHECK(same);
  CHECK(b.smc_model.ram(kSmcStateTable - 1) == 0xEE && b.smc_model.ram(kSmcStateTable + kSmcStateTableBytes) == 0xEE);
  CHECK(b.smc_model.data_writes() == kSmcStateTableBytes / 4);
  AmdR600SmcStateTable back;
  CHECK(b.tables.read_back(&back) == AmdR600SmcStatus::Ok);
  CHECK(encode(back, AmdR600SmcMclkForm::Rv770) == want);

  // 7.10 step 4: Halt, the driver state over its slot (280 bytes, nothing else), Resume.
  b.smc.start();
  CHECK(b.smc.send(AmdR600SmcMessage::Halt) == AmdR600SmcStatus::Ok);
  AmdR600SmcSwState next = t.states[0];
  next.flags = 0x77;
  next.levels[2].sclk.sclk_value = 0x00012345;
  const uint64_t before = b.smc_model.data_writes();
  CHECK(b.tables.upload_state(AmdR600SmcSlot::Driver, next) == AmdR600SmcStatus::Ok);
  CHECK(b.smc_model.data_writes() - before == kSmcSwStateBytes / 4);
  CHECK(b.smc.send(AmdR600SmcMessage::Resume) == AmdR600SmcStatus::Ok);
  CHECK(b.smc_model.ram(smc_slot_address(AmdR600SmcSlot::Driver)) == 0x77);
  CHECK(b.smc_model.ram(smc_slot_address(AmdR600SmcSlot::Acpi)) == 0x61);   // the neighbours kept
  CHECK(b.smc_model.ram(smc_slot_address(AmdR600SmcSlot::Ulv)) == 0x63);
  CHECK(b.tables.read_back(&back) == AmdR600SmcStatus::Ok);
  CHECK(back.states[2].flags == 0x77 && back.states[2].levels[2].sclk.sclk_value == 0x00012345);
  CHECK(b.tables.upload_state(static_cast<AmdR600SmcSlot>(4), next) == AmdR600SmcStatus::BadAddress);
  CHECK(b.smc_model.violations().empty());

  // The RV730 form is used on RV730 and RV710, the RV770 form on RV740.
  Board c(Family::RV730, 0x9490);
  CHECK(c.tables.form() == AmdR600SmcMclkForm::Rv730);
  c.smc.stop();
  CHECK(c.tables.upload(t) == AmdR600SmcStatus::Ok);
  CHECK(c.smc_model.ram(kSmcStateTable + kSmcTableHeaderBytes + 4 + 40) == 0xE1);
  AmdR600SmcMclkForm form;
  CHECK(smc_mclk_form(AmdR600Chip::for_tests(Family::RV710, 0x9540), &form) && form == AmdR600SmcMclkForm::Rv730);
  CHECK(smc_mclk_form(AmdR600Chip::for_tests(Family::RV740, 0x94B3), &form) && form == AmdR600SmcMclkForm::Rv770);
  CHECK(!smc_mclk_form(AmdR600Chip::for_tests(Family::RV670, 0x9501), &form));
}

void test_soft_registers() {
  Board b(Family::RV710, 0x9540);
  b.smc.stop();
  CHECK(b.tables.write_soft(smc_soft::kVoltageDelay, 0x12345678u) == AmdR600SmcStatus::Ok);
  CHECK(b.smc_model.ram(0x114) == 0x12 && b.smc_model.ram(0x117) == 0x78);
  uint32_t v = 0;
  CHECK(b.tables.read_soft(smc_soft::kVoltageDelay, &v) == AmdR600SmcStatus::Ok && v == 0x12345678u);
  CHECK(b.tables.write_soft(2, 1) == AmdR600SmcStatus::BadAddress);
  CHECK(b.tables.read_soft(2, &v) == AmdR600SmcStatus::BadAddress);
  CHECK(b.tables.write_soft(kSmcRamEnd - kSmcSoftRegisters - 4, 1) == AmdR600SmcStatus::Ok);   // the last word below 0xC000
  CHECK(b.tables.write_soft(kSmcRamEnd - kSmcSoftRegisters, 1) == AmdR600SmcStatus::BadAddress);
  CHECK(b.tables.write_soft(0xFFFFFFFCu, 1) == AmdR600SmcStatus::BadAddress);

  // 7.8 at a 27 MHz reference (2700 in 10 kHz units).
  const AmdR600SmcResponseTimes times = smc_response_times(2700);
  CHECK(times.voltage_delay == 1687 && times.backbias_delay == 1687 && times.acpi_delay == 25312 && times.mclk_change_timeout == 168750);
  const AmdR600SmcResponseTimes other = smc_response_times(10000, 500, 2000);
  CHECK(other.voltage_delay == 3125 && other.backbias_delay == 12500);
  CHECK(smc_response_times(0xFFFFFFFFu).mclk_change_timeout == 0xFFFFFFFFu);   // clamped
  CHECK(b.tables.write_response_times(times) == AmdR600SmcStatus::Ok);
  CHECK(b.tables.read_soft(smc_soft::kVoltageDelay, &v) == AmdR600SmcStatus::Ok && v == 1687);
  CHECK(b.tables.read_soft(smc_soft::kBackBiasDelay, &v) == AmdR600SmcStatus::Ok && v == 1687);
  CHECK(b.tables.read_soft(smc_soft::kAcpiDelay, &v) == AmdR600SmcStatus::Ok && v == 25312);
  CHECK(b.tables.read_soft(smc_soft::kMclkChangeTimeout, &v) == AmdR600SmcStatus::Ok && v == 168750);
  CHECK(b.smc_model.ram(0x130) == 0 && b.smc_model.ram(0x133) == (25312 & 0xFF));
  CHECK(b.smc_model.violations().empty());
}

void test_r6xx() {
  Board b(Family::RV670, 0x9501);
  const AmdR600SmcStateTable t = make_table();
  AmdR600SmcStateTable back;
  uint32_t v = 0;
  CHECK(!b.tables.present());
  CHECK(b.tables.upload(t) == AmdR600SmcStatus::NoSmc);
  CHECK(b.tables.upload_state(AmdR600SmcSlot::Driver, t.states[0]) == AmdR600SmcStatus::NoSmc);
  CHECK(b.tables.read_back(&back) == AmdR600SmcStatus::NoSmc);
  CHECK(b.tables.write_soft(0, 1) == AmdR600SmcStatus::NoSmc);
  CHECK(b.tables.read_soft(0, &v) == AmdR600SmcStatus::NoSmc);
  CHECK(b.tables.write_response_times(smc_response_times(2700)) == AmdR600SmcStatus::NoSmc);
  CHECK(b.bar.write_count() == 0);
}

// Two threads copy states into the initial and ULV slots while two others write and read their own soft registers: the shared
// address/data pair is never interleaved.
void test_threads() {
  Board b(Family::RV770, 0x9440);
  b.smc.stop();
  const AmdR600SmcStateTable t = make_table();
  std::vector<std::thread> threads;
  for (uint32_t k = 0; k < 2; ++k) {
    threads.emplace_back([&b, &t, k] {
      const AmdR600SmcSlot slot = k == 0 ? AmdR600SmcSlot::Initial : AmdR600SmcSlot::Ulv;
      for (int i = 0; i < 40; ++i) CHECK(b.tables.upload_state(slot, t.states[k == 0 ? 0 : 3]) == AmdR600SmcStatus::Ok);
    });
    threads.emplace_back([&b, k] {
      const uint32_t offset = k == 0 ? smc_soft::kUvdEnabled : smc_soft::kIsLombok;
      for (uint32_t i = 0; i < 200; ++i) {
        uint32_t v = 0;
        CHECK(b.tables.write_soft(offset, 0x1000u * k + i) == AmdR600SmcStatus::Ok);
        CHECK(b.tables.read_soft(offset, &v) == AmdR600SmcStatus::Ok && v == 0x1000u * k + i);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  const std::vector<uint8_t> want = encode(t, AmdR600SmcMclkForm::Rv770);
  bool same = true;
  for (uint32_t i = 0; i < kSmcSwStateBytes; ++i) {
    same &= b.smc_model.ram(smc_slot_address(AmdR600SmcSlot::Initial) + i) == want[kSmcTableHeaderBytes + i];
    same &= b.smc_model.ram(smc_slot_address(AmdR600SmcSlot::Ulv) + i) == want[kSmcTableHeaderBytes + 3 * kSmcSwStateBytes + i];
  }
  CHECK(same);
  CHECK(b.smc_model.violations().empty());
}

}  // namespace

int main() {
  test_layout();
  test_round_trip_and_short();
  test_truncation_and_flips();
  test_upload();
  test_soft_registers();
  test_r6xx();
  test_threads();
  if (g_failed) {
    printf("AmdR600SmcTableTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600SmcTableTest: all passed\n");
  return 0;
}
