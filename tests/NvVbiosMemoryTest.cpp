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

// NvVbiosMemory: the memory tables of docs/Hardware/Nvidia/VideoBios.PerfTables.md (BIT 'M', section 13): the ramcfg rule, M0203,
// M0205 / M0209 with the GK104 training upload checked write by write on tests/RegisterModel.hpp, the rammap (0x10, 0x11) and its
// per-configuration sub-entries, the perf 0x3x ramcfg, the GK104 rammap scripts and the memory timing table (0x10, 0x20). The expected
// values come from the document's layouts, packed and unpacked by this file's own helpers; every table is also parsed after every
// truncation and every single-bit flip.
#include <stdio.h>
#include <vector>
#include "FakeNvVbiosImage.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosMemory.hpp"

using namespace hardware::nv_vbios;
using drivertest::RegisterModel;
using nvvbiostest::VbiosBuilder;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kToken = 0x300, kXlat = 0x400, kM0203 = 0x500, kM0205 = 0x600, kM0209 = 0x700, kRammap = 0xa00, kRammap10 = 0xb00,
                   kScriptList = 0xc00, kTiming = 0xd00, kTiming10 = 0xe00, kPerf = 0xf00;

// Packs `values` of `bits` each into a little-endian bit stream of `bytes` bytes.
std::vector<uint8_t> pack(const std::vector<uint32_t>& values, uint32_t bits, uint32_t bytes) {
  std::vector<uint8_t> out(bytes, 0);
  for (size_t i = 0; i < values.size(); ++i)
    for (uint32_t k = 0; k < bits; ++k)
      if ((values[i] >> k) & 1) {
        const size_t bit = i * bits + k;
        out[bit / 8] |= static_cast<uint8_t>(1u << (bit % 8));
      }
  return out;
}

// One M0209 entry: header bytes, then the packed sub-entry (8 bytes).
void put_m0209(VbiosBuilder& b, uint32_t index, uint8_t bits, uint8_t modulo, uint8_t remap, uint8_t v03, const std::vector<uint32_t>& values) {
  const uint32_t at = kM0209 + 5 + index * (4 + 8);
  b.bytes(at, {bits, modulo, remap, v03});
  const std::vector<uint8_t> packed = pack(values, bits & 0x3f, 8);
  for (uint32_t i = 0; i < 8; ++i) b.u8(at + 4 + i, packed[i]);
}

std::vector<uint32_t> nibbles(uint32_t seed) {
  std::vector<uint32_t> v(16);
  for (uint32_t i = 0; i < 16; ++i) v[i] = (i * 7 + seed) & 0x0f;
  return v;
}

const uint8_t kSlotTypes[8] = {0, 1, 4, 6, 7, 8, 9, 3};   // the last is not a training slot

VbiosBuilder memory_rom() {
  VbiosBuilder b(0x2000);
  b.image(0, 0x10, kImageTypePcAt, true);
  b.bit(0x100, {{'M', 2, 0x15, kToken}});
  b.u8(kToken, 3);
  b.u16(kToken + 1, kXlat);
  b.u16(kToken + 3, kM0203);
  b.u32(kToken + 5, kM0205);
  b.u32(kToken + 9, kM0209);
  b.u32(kToken + 0x0d, 0x800);
  b.u32(kToken + 0x11, 0x900);
  for (uint32_t i = 0; i < 16; ++i) b.u8(kXlat + i, static_cast<uint8_t>(0x20 + i));
  // M0203: a skip entry for strap 0, GDDR5 strap 5 -> group 2, DDR3 strap 7 -> group 9.
  b.bytes(kM0203, {0x10, 7, 2, 3, 0, 0x34, 0x12});
  b.bytes(kM0203 + 7, {0x0f, 0x01, 0x53, 0x02, 0x71, 0x09});
  // M0205: 8 entries of 1 byte, 2 sub-entries of 1 byte; ramcfg 1 names M0209 entry i, ramcfg 0 names entry 0.
  b.bytes(kM0205, {0x10, 6, 1, 1, 2, 8});
  for (uint32_t i = 0; i < 8; ++i) b.bytes(kM0205 + 6 + i * 3, {static_cast<uint8_t>(0xa0 | kSlotTypes[i]), 0, static_cast<uint8_t>(i)});
  // M0209: entries 0 - 5 direct (4 bits, modulo 16), entry 6 remapped through entry 8 (2 bits, modulo 4), entry 7 direct, entry 8 the
  // remap target (8 bits, modulo 8).
  b.bytes(kM0209, {0x10, 5, 4, 8, 9});
  for (uint32_t i = 0; i < 6; ++i) put_m0209(b, i, 4 | 0x40, 16, 1 | 0x40, 0, nibbles(i));
  put_m0209(b, 6, 2, 4, 2, 8, {3, 0, 2, 1});
  put_m0209(b, 7, 4, 16, 1, 0, nibbles(9));
  put_m0209(b, 8, 8, 8, 1, 0, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88});
  // Rammap 0x11: header 0x15 with three scripts, entries of 0x14 bytes, two sub-entries of 0x1a bytes.
  b.bytes(kRammap, {0x11, 0x15, 0x14, 0x1a, 2, 2});
  b.u32(kRammap + 0x10, kScriptList);
  b.u8(kRammap + 0x14, 3);
  const uint32_t r0 = kRammap + 0x15, r1 = r0 + 0x14 + 2 * 0x1a;
  b.u16(r0, 0xc000 | 100);
  b.u16(r0 + 2, 405);
  b.u16(r1, 406);
  b.u16(r1 + 2, 0x4000 | 3505);
  b.u32(r1 + 9, 0x0abcdef1);
  b.u32(r1 + 0x0d, 0x12345678);
  const uint32_t r1s1 = r1 + 0x14 + 0x1a;
  b.bytes(r1s1, {1, 0xa0, 0, 0, 0, 0, 0, 0, 0x80, 0, 0x40});
  b.u32(kScriptList, 0x1000);
  b.u32(kScriptList + 4, 0x1100);
  b.u32(kScriptList + 8, 0x1200);
  // Rammap 0x10: one entry of 4 bytes and one sub-entry of 10.
  b.bytes(kRammap10, {0x10, 6, 4, 0x0a, 1, 1});
  b.u16(kRammap10 + 6, 0xc064);
  b.u16(kRammap10 + 8, 0xc0c8);
  b.bytes(kRammap10 + 10, {0, 2, 0x40, 0, 0x08});
  // Timing 0x20: two entries of 0x4c bytes, each followed by one 0x0c-byte extended entry.
  b.bytes(kTiming, {0x20, 6, 0x4c, 0x0c, 1, 2});
  const uint32_t t1 = kTiming + 6 + 0x58;
  for (uint32_t i = 0; i < 11; ++i) b.u32(t1 + 4 * i, 0x01010101u * (i + 1) + 0x80000000u);
  b.u16(t1 + 0x2c, 0xbeef);
  b.bytes(t1 + 0x2e, {0x5a});
  // +0x2f - +0x37: drive strength 2, Voltage0 5, Voltage1 3, Voltage2 6, R2P 0x15, Voltage3 7, Voltage4 1, Voltage5 4, RDCRC 0x9.
  const uint64_t strength = 2ull | 5ull << 2 | 3ull << 5 | 6ull << 8 | 0x15ull << 11 | 7ull << 16 | 1ull << 20 | 4ull << 24 | 9ull << 32;
  for (uint32_t i = 0; i < 8; ++i) b.u8(t1 + 0x2f + i, static_cast<uint8_t>(strength >> (8 * i)));
  b.u8(t1 + 0x37, 0x3c);
  b.u32(t1 + 0x38, 0x2a5u | 0x7bu << 10);
  // Timing 0x10: two entries of 0x14 bytes.
  b.bytes(kTiming10, {0x10, 4, 2, 0x14});
  b.bytes(kTiming10 + 4 + 0x14, {10, 11, 12, 13, 0, 15, 0, 17, 0, 19, 20, 21, 22, 23, 0xfd, 0, 26, 0, 28, 29});
  // Perf 0x35 with two 11-byte ramcfg sub-entries.
  b.bytes(kPerf, {0x35, 6, 1, 0x18, 2, 11});
  b.u8(kPerf + 6, 0x0f);
  b.u8(kPerf + 6 + 0x16, 0x60);
  b.u8(kPerf + 6 + 0x17, 0x02);
  b.bytes(kPerf + 6 + 0x18 + 11, {0, 3, 0, 0x84});
  return b;
}

NvVbiosRom open_rom(const VbiosBuilder& b) {
  NvVbiosRom rom;
  CHECK(rom.open(b.view()) == NvVbiosRomStatus::Ok);
  return rom;
}

NvVbiosMemoryToken token_of(const NvVbiosRom& rom) {
  NvVbiosBit bit;
  NvVbiosMemoryToken m;
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_memory_token(bit, &m) == NvVbiosTableStatus::Ok);
  return m;
}

void test_token() {
  VbiosBuilder b = memory_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosMemoryToken m = token_of(rom);
  CHECK(m.version == 2 && m.ramcfg_count == 3 && m.strap_xlat == kXlat && m.m0203 == kM0203 && m.m0205 == kM0205 && m.m0209 == kM0209);
  CHECK(m.partition_info == 0x800 && m.script_list == 0x900 && m.m0203_lookup());
  // Length 9: M0209 and the later pointers are absent; length 5: M0203 is there but not used for the ramcfg (needs 7).
  b.bit(0x100, {{'M', 2, 9, kToken}});
  rom = open_rom(b);
  m = token_of(rom);
  CHECK(m.m0205 == kM0205 && m.m0209 == 0 && m.partition_info == 0 && m.script_list == 0 && m.m0203_lookup());
  b.bit(0x100, {{'M', 2, 5, kToken}});
  rom = open_rom(b);
  m = token_of(rom);
  CHECK(m.m0203 == kM0203 && m.m0205 == 0 && !m.m0203_lookup());
  // Too short, version 1, unknown version, no token.
  NvVbiosBit bit;
  b.bit(0x100, {{'M', 2, 2, kToken}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_memory_token(bit, &m) == NvVbiosTableStatus::Invalid);
  b.bit(0x100, {{'M', 1, 0x0d, kToken}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_memory_token(bit, &m) == NvVbiosTableStatus::Ok && m.version == 1);
  // Version 1 over the same bytes (03 00 04 00 05 00 06 00 00 00 07 00 00): +0 reset script, +2 count, +3 xlat, +5 .. +0x0b scripts.
  CHECK(m.reset_script == 0x0003 && m.ramcfg_count == 0x04 && m.strap_xlat == 0x0500 && m.m0203 == 0 && !m.m0203_lookup());
  CHECK(m.vref_on_script == 0x0600 && m.dqs_on_script == 0 && m.dlcell_on_script == 0x0700 && m.dlcell_off_script == 0);
  b.bit(0x100, {{'M', 1, 4, kToken}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_memory_token(bit, &m) == NvVbiosTableStatus::Invalid);
  b.bit(0x100, {{'M', 3, 0x15, kToken}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_memory_token(bit, &m) == NvVbiosTableStatus::UnknownVersion);
  b.bit(0x100, {{'N', 0, 0, 0}, {'P', 2, 4, 0x300}});
  rom = open_rom(b);
  CHECK(bit.open(rom) == NvVbiosBitStatus::Ok && read_memory_token(bit, &m) == NvVbiosTableStatus::Absent);
}

void test_ramcfg() {
  VbiosBuilder b = memory_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosMemoryToken m = token_of(rom);
  NvVbiosM0203Header h;
  CHECK(parse_m0203(rom, kM0203, &h) == NvVbiosTableStatus::Ok && h.header_length == 7 && h.entry_length == 2 && h.entry_count == 3);
  CHECK(h.type == 0 && h.has_pointer && h.pointer == 0x1234);
  NvVbiosM0203Entry e;
  CHECK(read_m0203_entry(rom, h, 0, &e) == NvVbiosTableStatus::Ok && e.skip() && e.strap == 0);
  CHECK(read_m0203_entry(rom, h, 1, &e) == NvVbiosTableStatus::Ok && e.memory_type == kMemoryGddr5 && e.strap == 5 && e.group == 2);
  CHECK(read_m0203_entry(rom, h, 3, &e) == NvVbiosTableStatus::Absent);

  NvVbiosRamcfg r;
  // Strap 5 (PEXTDEV_BOOT_0 bits 5:2, other bits set around it): M0203 group 2.
  CHECK(ramcfg_index(rom, &m, 0xffffffc3u | (5u << 2), &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfg::Source::M0203);
  CHECK(r.strap == 5 && r.index == 2 && r.count == 3 && r.has_memory_type && r.memory_type == kMemoryGddr5);
  CHECK(ramcfg_index(rom, &m, 7u << 2, &r) == NvVbiosTableStatus::Ok && r.index == 9 && r.memory_type == kMemoryDdr3);
  // Strap 0 only matches the skip entry: the translation table.
  CHECK(ramcfg_index(rom, &m, 0, &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfg::Source::Translation && r.index == 0x20);
  CHECK(!r.has_memory_type);
  CHECK(ramcfg_index(rom, &m, 0xbu << 2, &r) == NvVbiosTableStatus::Ok && r.index == 0x2b);
  // No translation table: the strap itself; no token at all: the strap.
  NvVbiosMemoryToken bare = m;
  bare.strap_xlat = 0;
  CHECK(ramcfg_index(rom, &bare, 0xbu << 2, &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfg::Source::Strap && r.index == 0x0b);
  CHECK(ramcfg_index(rom, nullptr, 0xbu << 2, &r) == NvVbiosTableStatus::Ok && r.index == 0x0b && r.count == 0);
  // A token too short for the M0203 rule uses the translation table even for strap 5.
  NvVbiosMemoryToken short_token = m;
  short_token.length = 6;
  CHECK(ramcfg_index(rom, &short_token, 5u << 2, &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfg::Source::Translation);
  // An unknown M0203 version is passed over; a truncated translation table is reported.
  b.u8(kM0203, 0x11);
  rom = open_rom(b);
  CHECK(ramcfg_index(rom, &m, 5u << 2, &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfg::Source::Translation && r.index == 0x25);
  NvVbiosMemoryToken far = m;
  far.strap_xlat = 0xfffc;
  CHECK(ramcfg_index(rom, &far, 0xfu << 2, &r) == NvVbiosTableStatus::Truncated);
  b.u8(kM0203, 0x10);
  b.u8(kM0203 + 1, 4);
  rom = open_rom(b);
  CHECK(ramcfg_index(rom, &m, 5u << 2, &r) == NvVbiosTableStatus::Invalid);
}

// Value i of an M0209 entry built by put_m0209, computed from the value lists.
uint32_t expected_slot(uint32_t slot_entry, uint32_t i) {
  if (slot_entry == 6) {
    static const uint32_t remap[4] = {3, 0, 2, 1};
    static const uint32_t target[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    return target[remap[i % 4] % 8];
  }
  return nibbles(slot_entry == 7 ? 9 : slot_entry)[i % 16];
}

void test_m0209_and_training() {
  VbiosBuilder b = memory_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosMemoryToken m = token_of(rom);
  NvVbiosM0205Header h5;
  CHECK(parse_m0205(rom, kM0205, &h5) == NvVbiosTableStatus::Ok && h5.entry_count == 8 && h5.sub_count == 2 && h5.stride() == 3);
  CHECK(!h5.has_frequency);
  NvVbiosM0205Entry e5;
  CHECK(read_m0205_entry(rom, h5, 2, 1, &e5) == NvVbiosTableStatus::Ok && e5.type == 4 && e5.m0209_entry == 2);
  CHECK(read_m0205_entry(rom, h5, 2, 2, &e5) == NvVbiosTableStatus::Invalid);
  CHECK(read_m0205_entry(rom, h5, 8, 1, &e5) == NvVbiosTableStatus::Absent);
  NvVbiosM0209Header h9;
  CHECK(parse_m0209(rom, kM0209, &h9) == NvVbiosTableStatus::Ok && h9.entry_count == 9 && h9.stride() == 12);
  NvVbiosM0209Entry e9;
  CHECK(read_m0209_entry(rom, h9, 3, &e9) == NvVbiosTableStatus::Ok && e9.bits == 4 && e9.v00_40 && e9.modulo == 16 && e9.v02_40);
  CHECK(e9.remap == 1 && e9.sub == kM0209 + 5 + 3 * 12 + 4 && e9.sub_size == 8);
  for (uint32_t i = 0; i < 512; i += 37) {
    uint32_t v = 0;
    CHECK(m0209_value(rom, e9, i, &v) == NvVbiosTableStatus::Ok && v == nibbles(3)[i % 16]);
  }
  CHECK(read_m0209_entry(rom, h9, 6, &e9) == NvVbiosTableStatus::Ok && e9.remap == 2 && e9.v03 == 8 && e9.bits == 2 && !e9.v00_40);
  // A width that does not fit the sub-entry, a modulo of 0, a width of 0 or above 25 bits.
  NvVbiosM0209Entry bad = e9;
  bad.bits = 5;
  bad.modulo = 16;
  uint32_t v = 0;
  CHECK(m0209_value(rom, bad, 11, &v) == NvVbiosTableStatus::Ok && m0209_value(rom, bad, 12, &v) == NvVbiosTableStatus::Invalid);
  bad.modulo = 0;
  CHECK(m0209_value(rom, bad, 0, &v) == NvVbiosTableStatus::Invalid);
  bad.modulo = 1;
  bad.bits = 0;
  CHECK(m0209_value(rom, bad, 0, &v) == NvVbiosTableStatus::Invalid);
  bad.bits = 26;
  bad.sub_size = 8;
  CHECK(m0209_value(rom, bad, 0, &v) == NvVbiosTableStatus::Invalid);

  // The upload for ramcfg 1: slot type k comes from M0209 entry (the M0205 index of that type).
  RegisterModel regs("gpu", 0x1000000);
  CHECK(gk104_upload_training(rom, m, 1, regs) == NvVbiosTableStatus::Ok);
  // Slot -> M0209 entry: types 0,1,4,6,7,8,9 are M0205 entries 0..6.
  auto t = [](uint32_t slot, uint32_t i) {
    static const uint32_t entry_of_slot[10] = {0, 1, 0, 0, 2, 0, 3, 4, 5, 6};
    return expected_slot(entry_of_slot[slot], i);
  };
  std::vector<RegisterModel::Write> want;
  for (uint32_t i = 0; i < 0x30; ++i)
    for (uint32_t j = 0; j <= 4; j += 4) {
      want.push_back({0x10f968 + j, i << 8});
      want.push_back({0x10f920 + j, t(8, i) << 4 | t(6, i)});
      want.push_back({0x10f918 + j, t(0, i)});
      want.push_back({0x10f920 + j, 0x100 | t(9, i) << 4 | t(7, i)});
      want.push_back({0x10f918 + j, t(1, i)});
    }
  for (uint32_t j = 0; j <= 4; j += 4)
    for (uint32_t i = 0; i < 0x100; ++i) {
      want.push_back({0x10f968 + j, i});
      want.push_back({0x10f900 + j, t(4, i)});
    }
  CHECK(regs.wrote_exactly(want));

  // ramcfg 0 names entry 0 for every slot: still complete, so it uploads.
  RegisterModel regs0("gpu", 0x1000000);
  CHECK(gk104_upload_training(rom, m, 0, regs0) == NvVbiosTableStatus::Ok && regs0.writes().size() == want.size());
  // No sub-entry for ramcfg 2.
  RegisterModel none("gpu", 0x1000000);
  CHECK(gk104_upload_training(rom, m, 2, none) == NvVbiosTableStatus::Invalid && none.writes().empty());
  // Slot 9 missing (its entry retyped to 2): fail, nothing written.
  b.u8(kM0205 + 6 + 6 * 3, 0x02);
  rom = open_rom(b);
  CHECK(gk104_upload_training(rom, m, 1, none) == NvVbiosTableStatus::Invalid && none.writes().empty());
  b.u8(kM0205 + 6 + 6 * 3, 0x09);
  // Remap mode 3: fail.
  b.u8(kM0209 + 5 + 6 * 12 + 2, 3);
  rom = open_rom(b);
  CHECK(gk104_upload_training(rom, m, 1, none) == NvVbiosTableStatus::Invalid && none.writes().empty());
  b.u8(kM0209 + 5 + 6 * 12 + 2, 2);
  // A remap target past the table, an M0209 index past the table.
  b.u8(kM0209 + 5 + 6 * 12 + 3, 9);
  rom = open_rom(b);
  CHECK(gk104_upload_training(rom, m, 1, none) == NvVbiosTableStatus::Invalid && none.writes().empty());
  b.u8(kM0209 + 5 + 6 * 12 + 3, 8);
  b.u8(kM0205 + 6 + 3 * 3 + 2, 40);
  rom = open_rom(b);
  CHECK(gk104_upload_training(rom, m, 1, none) == NvVbiosTableStatus::Invalid && none.writes().empty());
  b.u8(kM0205 + 6 + 3 * 3 + 2, 3);
  // A value that the sub-entry cannot hold (6 bits x 16 values in 8 bytes): fail before any write.
  b.u8(kM0209 + 5 + 4 * 12, 6);
  rom = open_rom(b);
  CHECK(gk104_upload_training(rom, m, 1, none) == NvVbiosTableStatus::Invalid && none.writes().empty());
  b.u8(kM0209 + 5 + 4 * 12, 4);
  // No M0205 table: absent.
  NvVbiosMemoryToken nom = m;
  nom.m0205 = 0;
  rom = open_rom(b);
  CHECK(gk104_upload_training(rom, nom, 1, none) == NvVbiosTableStatus::Absent && none.writes().empty());
  CHECK(gk104_upload_training(rom, m, 1, none) == NvVbiosTableStatus::Ok);
}

class RecordingScripts : public INvVbiosScriptCall {
 public:
  explicit RecordingScripts(RegisterModel& regs, uint32_t fail_at = 0) : regs_(regs), fail_at_(fail_at) {}
  bool run_script_at(uint32_t address) override {
    calls.push_back({address, static_cast<uint32_t>(regs_.peek(kGk104RamcfgField))});
    return address != fail_at_;
  }
  std::vector<std::pair<uint32_t, uint32_t>> calls;   // address, 0x10f65c when it ran

 private:
  RegisterModel& regs_;
  uint32_t fail_at_;
};

void test_rammap() {
  VbiosBuilder b = memory_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosRammapHeader h;
  CHECK(parse_rammap(rom, kRammap, &h) == NvVbiosTableStatus::Ok && h.version == 0x11 && h.entry_count == 2 && h.stride() == 0x14 + 0x34);
  CHECK(h.has_scripts && h.script_list == kScriptList && h.script_count == 3);
  NvVbiosRammapEntry e;
  CHECK(read_rammap_entry(rom, h, 0, &e) == NvVbiosTableStatus::Ok && e.min_mhz == 100 && e.max_mhz == 405);
  CHECK(find_rammap_entry(rom, h, 405, &e) == NvVbiosTableStatus::Ok && e.index == 0);
  CHECK(find_rammap_entry(rom, h, 406, &e) == NvVbiosTableStatus::Ok && e.index == 1 && e.max_mhz == 3505);
  CHECK(e.config0() == 0x0abcdef1 && e.config1() == 0x12345678 && e.bits(0x09, 0xff) == 0xf1 && e.bits(0x0c, 0xf0) == 0x0);
  CHECK(e.bits(0x0b, 0xf0) == 0x0b && e.byte(0x40) == 0);
  CHECK(find_rammap_entry(rom, h, 3506, &e) == NvVbiosTableStatus::Absent);
  CHECK(find_rammap_entry(rom, h, 99, &e) == NvVbiosTableStatus::Absent);
  CHECK(find_rammap_entry(rom, h, 1000, &e) == NvVbiosTableStatus::Ok);
  NvVbiosRamcfgEntry r;
  CHECK(read_rammap_ramcfg(rom, h, e, 1, &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfgEntry::Source::Rammap11);
  CHECK(r.timing_index() == 1 && r.dll_off() && r.alignment_pin() && r.gddr5_mrs7() && r.gddr5x_vrefc_50() && !r.fbvddq() && !r.has_fbvddq());
  CHECK(read_rammap_ramcfg(rom, h, e, 0, &r) == NvVbiosTableStatus::Ok && r.timing_index() == 0 && !r.dll_off() && !r.alignment_pin());
  CHECK(read_rammap_ramcfg(rom, h, e, 2, &r) == NvVbiosTableStatus::Invalid);

  NvVbiosRammapHeader h10;
  CHECK(parse_rammap(rom, kRammap10, &h10) == NvVbiosTableStatus::Ok && h10.version == 0x10 && !h10.has_scripts);
  CHECK(find_rammap_entry(rom, h10, 0xc0c8, &e) == NvVbiosTableStatus::Ok && e.min_mhz == 0xc064);   // version 0x10 keeps all 16 bits
  CHECK(read_rammap_ramcfg(rom, h10, e, 0, &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfgEntry::Source::Rammap10);
  CHECK(r.timing_index() == 2 && r.dll_off() && r.fbvddq() && r.has_fbvddq() && !r.gddr5_mrs7());

  // Perf 0x35 ramcfg.
  NvVbiosPerfHeader perf;
  CHECK(parse_perf_header(rom, kPerf, false, &perf) == NvVbiosTableStatus::Ok);
  CHECK(read_perf_ramcfg(rom, perf, 0, 1, &r) == NvVbiosTableStatus::Ok && r.source == NvVbiosRamcfgEntry::Source::Perf3x);
  CHECK(r.timing_index() == 3 && r.dll_off() && r.fbvddq() && r.has_perf_flags && r.perf_16 == 0x60 && r.perf_17 == 0x02);
  CHECK(read_perf_ramcfg(rom, perf, 0, 2, &r) == NvVbiosTableStatus::Invalid);
  CHECK(read_perf_ramcfg(rom, perf, 1, 0, &r) == NvVbiosTableStatus::Absent);
  b.u8(kPerf + 5, 10);   // sub-entries shorter than 11 bytes
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &perf) == NvVbiosTableStatus::Ok && read_perf_ramcfg(rom, perf, 0, 0, &r) == NvVbiosTableStatus::Invalid);
  b.u8(kPerf + 5, 11);
  b.u8(kPerf, 0x25);
  rom = open_rom(b);
  CHECK(parse_perf_header(rom, kPerf, false, &perf) == NvVbiosTableStatus::Ok);
  CHECK(read_perf_ramcfg(rom, perf, 0, 0, &r) == NvVbiosTableStatus::UnknownVersion);
  b.u8(kPerf, 0x35);
  rom = open_rom(b);

  // Header failures.
  b.u8(kRammap10, 0x12);
  rom = open_rom(b);
  CHECK(parse_rammap(rom, kRammap10, &h10) == NvVbiosTableStatus::UnknownVersion);
  b.u8(kRammap10, 0x10);
  b.u8(kRammap10 + 2, 3);
  rom = open_rom(b);
  CHECK(parse_rammap(rom, kRammap10, &h10) == NvVbiosTableStatus::Invalid);
  CHECK(parse_rammap(rom, 0, &h10) == NvVbiosTableStatus::Absent);
}

void test_rammap_scripts() {
  VbiosBuilder b = memory_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosRammapHeader h;
  CHECK(parse_rammap(rom, kRammap, &h) == NvVbiosTableStatus::Ok);
  // The current configuration is 1 (bits 7:4), with other bits that must survive.
  RegisterModel regs("gpu", 0x1000000);
  regs.poke(kGk104RamcfgField, 0xa0000013);
  regs.poke(kGk104RammapDone0, 0xffffffff);
  regs.poke(kGk104RammapDone2, 0x00000001);
  RecordingScripts scripts(regs);
  CHECK(gk104_run_rammap_scripts(rom, h, regs, scripts) == NvVbiosTableStatus::Ok);
  CHECK(scripts.calls.size() == 2 && scripts.calls[0].first == 0x1000 && scripts.calls[0].second == 0xa0000003);
  CHECK(scripts.calls[1].first == 0x1200 && scripts.calls[1].second == 0xa0000023);
  CHECK(regs.peek(kGk104RamcfgField) == 0xa0000013);
  CHECK(regs.peek(kGk104RammapDone0) == 0xeeffffff && regs.peek(kGk104RammapDone1) == 0xffffffff && regs.peek(kGk104RammapDone2) == 0x11);
  // A failing script: the field is restored, the closing writes are not made.
  RegisterModel failing("gpu", 0x1000000);
  failing.poke(kGk104RamcfgField, 0x20);
  RecordingScripts bad(failing, 0x1100);
  CHECK(gk104_run_rammap_scripts(rom, h, failing, bad) == NvVbiosTableStatus::Invalid && bad.calls.size() == 2);
  CHECK(failing.peek(kGk104RamcfgField) == 0x20 && failing.writes_to(kGk104RammapDone1).empty());
  // A list past the image: nothing runs, nothing is written.
  NvVbiosRammapHeader far = h;
  far.script_list = 0x1ffc;
  RegisterModel untouched("gpu", 0x1000000);
  RecordingScripts none(untouched);
  CHECK(gk104_run_rammap_scripts(rom, far, untouched, none) == NvVbiosTableStatus::Truncated && none.calls.empty() && untouched.writes().empty());
  far.script_list = kScriptList;
  far.script_count = 17;
  CHECK(gk104_run_rammap_scripts(rom, far, untouched, none) == NvVbiosTableStatus::Invalid && none.calls.empty() && untouched.writes().empty());
  far.has_scripts = false;
  CHECK(gk104_run_rammap_scripts(rom, far, untouched, none) == NvVbiosTableStatus::Absent);
}

void test_timing() {
  VbiosBuilder b = memory_rom();
  NvVbiosRom rom = open_rom(b);
  NvVbiosTimingHeader h;
  CHECK(parse_timing(rom, kTiming, &h) == NvVbiosTableStatus::Ok && h.version == 0x20 && h.entry_count == 2 && h.stride() == 0x58);
  NvVbiosTimingEntry e;
  CHECK(read_timing_entry(rom, h, 1, &e) == NvVbiosTableStatus::Ok && e.version == 0x20 && e.length == 0x4c);
  const NvVbiosTiming20& t = e.v20;
  CHECK(t.value[0] == 0x81010101 && t.value[1] == 0x82020202 && t.value[10] == 0x8b0b0b0b);
  // value 1 = 0x82020202: CL bits 4:0 = 2, CWL bits 11:7 = 4; value 2 = 0x83030303: WR bits 22:16 = 3.
  CHECK(t.cl() == 2 && t.cwl() == 4 && t.wr() == 3);
  // CONFIG0 = 0x81010101: RC 0x01, RFC 0x101, RAS 0x00, RP 0x01.
  CHECK(t.rc() == 0x01 && t.rfc() == 0x101 && t.ras() == 0x00 && t.rp() == 0x01);
  // CONFIG1 = 0x82020202: CL 0x02, WL 0x04, RD_RCD 0x08, WR_RCD 0x20.
  CHECK(t.config1_cl() == 0x02 && t.wl() == 0x04 && t.rd_rcd() == 0x08 && t.wr_rcd() == 0x20);
  // CONFIG2 = 0x83030303: RPRE 3, WPRE 0, CDLR 3, W2R_BUS 3, R2W_BUS 8.
  CHECK(t.rpre() == 3 && t.wpre() == 0 && t.cdlr() == 3 && t.w2r_bus() == 3 && t.r2w_bus() == 8);
  // CONFIG3 = 0x84040404: PDEX 4, PDEN2PDEX 0, FAW 2, AOND 2, CCDL 4, CCDS 8.
  CHECK(t.pdex() == 4 && t.pden2pdex() == 0 && t.faw() == 2 && t.aond() == 2 && t.ccdl() == 4 && t.ccds() == 8);
  // CONFIG4 = 0x85050505: REFRESH_LO 5, REFRESH 0x0a0, RRD 0x0a, DELAY0 0x28.
  CHECK(t.refresh_lo() == 5 && t.refresh() == 0x0a0 && t.rrd() == 0x0a && t.delay0() == 0x28);
  // CONFIG5 = 0x86060606: ADR_MIN 6, WRCRC 0x60, OFFSET0 0x20, DELAY0_MSB 1, OFFSET1 0, OFFSET2 6, DELAY0 8.
  CHECK(t.adr_min() == 6 && t.wrcrc() == 0x60 && t.offset0() == 0x20 && t.delay0_msb() == 1 && t.offset1() == 0 && t.offset2() == 6);
  CHECK(t.config5_delay0() == 8);
  CHECK(t.has_tail && t.u2c == 0xbeef && t.b2e == 0x5a && t.b2f == 0x76 && t.b30 == 0xae && t.u31 == 0x0417);
  CHECK(t.has_strength && t.drive_strength() == 2 && t.voltage(0) == 5 && t.voltage(1) == 3 && t.voltage(2) == 6 && t.voltage(3) == 7);
  CHECK(t.voltage(4) == 1 && t.voltage(5) == 4 && t.voltage(6) == 0 && t.r2p() == 0x15 && t.rdcrc() == 9 && t.strength_high == 0x3c);
  CHECK(t.has_timing22 && t.rfcsba() == 0x2a5 && t.rfcsbr() == 0x7b);
  RegisterModel regs("gpu", 0x1000000);
  CHECK(gk104_write_timing(e, regs));
  std::vector<RegisterModel::Write> want;
  for (uint32_t i = 0; i < 8; ++i) want.push_back({0x10f290 + 4 * i, t.value[i]});
  want.push_back({0x10f2cc, t.value[8]});
  want.push_back({0x10f2e8, t.value[9]});
  want.push_back({0x10f248, t.value[10]});
  CHECK(regs.wrote_exactly(want));
  CHECK(read_timing_entry(rom, h, 2, &e) == NvVbiosTableStatus::Absent);
  // Shorter entries lose the optional parts; below 0x2c the entry is invalid.
  b.u8(kTiming + 2, 0x38);
  rom = open_rom(b);
  CHECK(parse_timing(rom, kTiming, &h) == NvVbiosTableStatus::Ok && read_timing_entry(rom, h, 0, &e) == NvVbiosTableStatus::Ok);
  CHECK(e.v20.has_tail && e.v20.has_strength && !e.v20.has_timing22);
  b.u8(kTiming + 2, 0x33);
  rom = open_rom(b);
  CHECK(parse_timing(rom, kTiming, &h) == NvVbiosTableStatus::Ok && read_timing_entry(rom, h, 0, &e) == NvVbiosTableStatus::Ok);
  CHECK(e.v20.has_tail && !e.v20.has_strength);
  b.u8(kTiming + 2, 0x2b);
  rom = open_rom(b);
  CHECK(parse_timing(rom, kTiming, &h) == NvVbiosTableStatus::Ok && read_timing_entry(rom, h, 0, &e) == NvVbiosTableStatus::Invalid);

  NvVbiosTimingHeader h10;
  CHECK(parse_timing(rom, kTiming10, &h10) == NvVbiosTableStatus::Ok && h10.version == 0x10 && h10.entry_count == 2 && h10.stride() == 0x14);
  CHECK(read_timing_entry(rom, h10, 1, &e) == NvVbiosTableStatus::Ok);
  const NvVbiosTiming10& s = e.v10;
  CHECK(s.t_wr == 10 && s.t_wtr == 11 && s.cl == 12 && s.t_rc == 13 && s.t_rfc == 15 && s.t_ras == 17 && s.t_rp == 19 && s.t_rcd_read == 20);
  CHECK(s.t_rcd_write == 21 && s.t_rrd == 22 && s.unk13 == 23 && s.odt == 5 && s.unk16 == 26 && s.unk18 == 28 && s.cwl == 29);
  // Length 0x14: +0x14, +0x15 and +0x18 are absent (0, 0, 0xff).
  CHECK(s.unk20 == 0 && s.unk21 == 0 && s.unk24 == 0xff);
  CHECK(!gk104_write_timing(e, regs));
  b.u8(kTiming10 + 3, 0x0e);
  rom = open_rom(b);
  CHECK(parse_timing(rom, kTiming10, &h10) == NvVbiosTableStatus::Ok && read_timing_entry(rom, h10, 0, &e) == NvVbiosTableStatus::Invalid);
  b.u8(kTiming10 + 3, 0x19);
  rom = open_rom(b);
  CHECK(parse_timing(rom, kTiming10, &h10) == NvVbiosTableStatus::Ok && read_timing_entry(rom, h10, 0, &e) == NvVbiosTableStatus::Ok);
  CHECK(e.v10.unk24 == 0);
  b.u8(kTiming10, 0x30);
  rom = open_rom(b);
  CHECK(parse_timing(rom, kTiming10, &h10) == NvVbiosTableStatus::UnknownVersion);
  b.u8(kTiming10, 0x10);
  b.u8(kTiming10 + 1, 3);
  rom = open_rom(b);
  CHECK(parse_timing(rom, kTiming10, &h10) == NvVbiosTableStatus::Invalid);
}

void parse_all(const NvVbiosRom& rom, RegisterModel& regs) {
  NvVbiosBit bit;
  if (bit.open(rom) != NvVbiosBitStatus::Ok) return;
  NvVbiosMemoryToken m;
  if (read_memory_token(bit, &m) != NvVbiosTableStatus::Ok) return;
  NvVbiosRamcfg r;
  for (uint32_t strap = 0; strap < 16; ++strap) (void)ramcfg_index(rom, &m, strap << 2, &r);
  (void)gk104_upload_training(rom, m, 1, regs);
  NvVbiosRammapHeader rh;
  if (parse_rammap(rom, kRammap, &rh) == NvVbiosTableStatus::Ok) {
    NvVbiosRammapEntry e;
    NvVbiosRamcfgEntry c;
    for (uint32_t mhz : {50u, 200u, 1000u, 5000u})
      if (find_rammap_entry(rom, rh, mhz, &e) == NvVbiosTableStatus::Ok)
        for (uint8_t k = 0; k < 3; ++k)
          if (read_rammap_ramcfg(rom, rh, e, k, &c) == NvVbiosTableStatus::Ok) (void)(c.timing_index() + c.dll_off() + c.fbvddq());
    RecordingScripts scripts(regs);
    (void)gk104_run_rammap_scripts(rom, rh, regs, scripts);
  }
  NvVbiosPerfHeader ph;
  NvVbiosRamcfgEntry c;
  if (parse_perf_header(rom, kPerf, false, &ph) == NvVbiosTableStatus::Ok) (void)read_perf_ramcfg(rom, ph, 0, 1, &c);
  for (uint32_t table : {kTiming, kTiming10}) {
    NvVbiosTimingHeader th;
    NvVbiosTimingEntry te;
    if (parse_timing(rom, table, &th) == NvVbiosTableStatus::Ok)
      for (uint8_t i = 0; i < 3; ++i)
        if (read_timing_entry(rom, th, i, &te) == NvVbiosTableStatus::Ok) (void)gk104_write_timing(te, regs);
  }
}

void test_truncation_and_flips() {
  const VbiosBuilder b = memory_rom();
  const std::vector<uint8_t> good = b.rom;
  RegisterModel regs("gpu", 0x1000000);
  for (size_t length = kToken; length <= good.size(); length += 3) {
    NvVbiosRom rom;
    if (rom.open(ConstByteView(good.data(), length)) == NvVbiosRomStatus::Ok) parse_all(rom, regs);
  }
  std::vector<uint8_t> copy = good;
  for (size_t at = kToken; at < 0x1000; ++at) {
    if (good[at] == 0 && (at & 0xff) > 0x60) continue;
    for (int bitno = 0; bitno < 8; ++bitno) {
      copy[at] = static_cast<uint8_t>(good[at] ^ (1u << bitno));
      NvVbiosRom rom;
      if (rom.open(ConstByteView(copy.data(), copy.size())) == NvVbiosRomStatus::Ok) parse_all(rom, regs);
      copy[at] = good[at];
    }
  }
}

}  // namespace

int main() {
  test_token();
  test_ramcfg();
  test_m0209_and_training();
  test_rammap();
  test_rammap_scripts();
  test_timing();
  test_truncation_and_flips();
  if (g_failed) {
    printf("NvVbiosMemoryTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("NvVbiosMemoryTest: all passed\n");
  return 0;
}
