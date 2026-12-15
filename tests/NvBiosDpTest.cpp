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

// The video BIOS's DisplayPort and display output tables (Nvkm/NvBiosDp): the BIT 'd' table in every version nouveau knows (0x20, 0x21, 0x30,
// 0x40, 0x41, 0x42) and the BIT 'U' one, on images written here byte by byte from the offsets nvbios_dpout_parse, nvbios_dpcfg_parse/_match,
// nvbios_outp_parse and nvbios_ocfg/oclk_match read in the nouveau module of Linux 7.2; the scripts they name are run and seen at the
// registers. The hostile cases: the image cut at every length and random bit flips. No real board's image is tested.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvBiosDp.hpp"
#include "NvBiosImages.hpp"

using namespace hardware;
using namespace hardware::nv;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct Regs final : INvRegisters {
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  uint32_t read32(uint32_t) override { return 0; }
  void write32(uint32_t offset, uint32_t value) override { writes.push_back({offset, value}); }
  void delay_us(uint32_t) override {}
};

constexpr size_t kTable = 0x1000, kOutput = 0x1200, kDisplay = 0x1800, kDisplayOutput = 0x1900, kScripts = 0x2000, kRates = 0x2800;

// Script n writes n to 0x100000 + n * 4 (INIT_ZM_REG 0x7a, INIT_DONE 0x71).
static uint16_t script(Bytes& v, uint32_t n) {
  const size_t at = kScripts + n * 0x10;
  put8(v, at, 0x7a); put32(v, at + 1, 0x100000 + n * 4); put32(v, at + 5, n); put8(v, at + 9, 0x71);
  return static_cast<uint16_t>(at);
}

// The level (swing, pre) of the group and post cursor, as four distinct bytes
static uint32_t level_byte(uint32_t index, uint32_t what) { return (index * 4 + what * 0x40 + 1) & 0xff; }

// A GK104-like image with a DP table of `version`: an unused output, one that does not match, and DP on SOR0 link A (hasht 0x0006, hashm 0x0f41).
static Bytes dp_image(uint8_t version) {
  Bytes v;
  rom_header(v, 0, 0x40, 0x00, true, false);
  bit_table(v, 0x100, 0x180, kKeplerVersion);                // its 'd' entry points at 0x420
  put16(v, 0x420, kTable);
  put8(v, kTable, version); put8(v, kTable + 1, 0x08); put8(v, kTable + 2, 4); put8(v, kTable + 3, 3);
  put16(v, kTable + 8, 0); put16(v, kTable + 12, kOutput + 0x400); put16(v, kTable + 16, kOutput);
  put16(v, kOutput + 0x400, 0x0006); put16(v, kOutput + 0x402, 0x0f42);
  put16(v, kOutput, 0x0006); put16(v, kOutput + 2, version == 0x20 ? 0x0f01 : 0x0f41);
  const bool old = version < 0x30, shared = version >= 0x40;
  if (!shared) {
    put8(v, kTable + 4, 0x12); put8(v, kTable + 5, 0x11);     // entry header 18 bytes, a level 17 (so that script 4 is there)
    put8(v, kOutput + 4, 10); put8(v, kOutput + 5, 0x04);
    put16(v, kOutput + 6, script(v, 1)); put16(v, kOutput + 8, script(v, 2)); put16(v, kOutput + 0x0a, kRates);
    put16(v, kOutput + 0x0c, script(v, 3)); put16(v, kOutput + 0x0e, script(v, 4)); put16(v, kOutput + 0x10, script(v, 5));
    uint32_t n = 0;
    for (uint32_t s = 0; s < 4; ++s)
      for (uint32_t p = 0; p + s < 4; ++p, ++n) {
        // (the versions that name their levels: in another order)
        const size_t at = kOutput + 0x12 + (old ? 9 - n : n) * 0x11;
        if (old) { put8(v, at, s); put8(v, at + 1, p); for (uint32_t w = 1; w < 4; ++w) put8(v, at + 1 + w, level_byte(n, w)); }
        else for (uint32_t w = 0; w < 4; ++w) put8(v, at + w, level_byte(n, w));
      }
  } else {
    // the shared levels after the three table entries (8 + 3 * 4): 5 bytes each, 2 groups; the output uses group 1
    const uint32_t per_group = version == 0x42 ? 10 : 40;
    put8(v, kTable + 4, 0x12); put8(v, kTable + 5, per_group); put8(v, kTable + 6, 5); put8(v, kTable + 7, 2);
    put8(v, kOutput + 4, 0x04); put16(v, kOutput + 5, script(v, 1)); put16(v, kOutput + 7, script(v, 2)); put16(v, kOutput + 9, kRates);
    put16(v, kOutput + 0x0b, script(v, 3)); put16(v, kOutput + 0x0d, script(v, 4)); put16(v, kOutput + 0x0f, script(v, 5));
    put8(v, kOutput + 0x11, 1);
    for (uint32_t i = 0; i < per_group * 2; ++i) {
      const size_t at = kTable + 20 + i * 5;
      // the entries outside the group are poison
      const bool mine = i >= per_group && i < per_group + 10;
      for (uint32_t w = 0; w < 4; ++w) {
        const uint32_t where = version == 0x42 ? w - 1 : w;   // 0x42: no post cursor byte
        if (version == 0x42 && w == 0) continue;
        put8(v, at + where, mine ? level_byte(i - per_group, w) : 0xee);
      }
    }
  }
  if (version < 0x30) {
    put16(v, kRates + 0, 54000); put16(v, kRates + 2, script(v, 6)); put16(v, kRates + 4, 27000); put16(v, kRates + 6, script(v, 7));
    put16(v, kRates + 8, 0); put16(v, kRates + 10, script(v, 8));
  } else {
    put8(v, kRates + 0, 0x14); put16(v, kRates + 1, script(v, 6)); put8(v, kRates + 3, 0x0a); put16(v, kRates + 4, script(v, 7));
    put8(v, kRates + 6, 0); put16(v, kRates + 7, script(v, 8));
  }
  // The display output table: the DP output on head 1, and a dual-link TMDS one on SOR2, any head.
  put16(v, 0x430, kDisplay);
  add_bit_entry(v, 0x100, 'U', 1, 8, 0x430);
  put8(v, kDisplay, 0x21); put8(v, kDisplay + 1, 0x05); put8(v, kDisplay + 2, 4); put8(v, kDisplay + 3, 2); put8(v, kDisplay + 4, 0x0c);
  put16(v, kDisplay + 5, kDisplayOutput); put16(v, kDisplay + 9, kDisplayOutput + 0x80);
  for (uint32_t o = 0; o < 2; ++o) {
    const size_t at = kDisplayOutput + o * 0x80;
    put16(v, at, o ? 0x0002 : 0x0006); put16(v, at + 2, o ? 0x0f44 : 0x0241); put8(v, at + 5, 2);
    put16(v, at + 6, 0); put16(v, at + 8, script(v, 0x10 + o)); put16(v, at + 10, script(v, 0x12 + o));
    put8(v, at + 12, o ? 0x05 : 0xff); put8(v, at + 13, o ? 1 : 0); put16(v, at + 14, 0x2900 + o * 0x40); put16(v, at + 16, 0x2920 + o * 0x40);
    put8(v, at + 18, 0x01); put8(v, at + 19, 0); put16(v, at + 20, 0); put16(v, at + 22, 0);
    for (uint32_t stage = 0; stage < 2; ++stage) {
      const size_t c = 0x2900 + o * 0x40 + stage * 0x20;
      put16(v, c, 16500); put16(v, c + 2, script(v, 0x14 + o * 4 + stage * 2)); put16(v, c + 4, 0); put16(v, c + 6, script(v, 0x15 + o * 4 + stage * 2));
    }
  }
  return v;
}

static DcbOutput dp_output() {
  DcbOutput o;
  o.type = DcbOutputType::Dp;
  o.heads = 0xf;
  o.or_mask = 1;
  o.sorconf_link = 1;
  o.hasht = 0x0006;
  o.hashm = 0x0f41;
  return o;
}

static void test_versions() {
  for (const uint8_t version : {uint8_t{0x20}, uint8_t{0x21}, uint8_t{0x30}, uint8_t{0x40}, uint8_t{0x41}, uint8_t{0x42}}) {
    const Bytes image = dp_image(version);
    const NvBios bios(view(image));
    const Optional<NvBiosDpOutput> out = find_dp_output(bios, 0x0006, 0x0f41);
    CHECK(out.has_value());
    if (!out) continue;
    CHECK(out->version == version && out->flags == 0x04 && out->entry == kOutput && out->link_compare == kRates);
    for (uint32_t i = 0; i < 5; ++i) CHECK(out->script[i] == kScripts + (i + 1) * 0x10);
    CHECK(!find_dp_output(bios, 0x0006, 0x0f44) && !find_dp_output(bios, 0x0002, 0x0f41));

    Regs regs;
    NvOutputBios source(bios, chip_of(0x0e4000a1), regs);
    DpDriveTable table;
    CHECK(source.drive_table(dp_output(), &table));
    uint32_t n = 0;
    for (uint32_t s = 0; s < 4; ++s)
      for (uint32_t p = 0; p + s < 4; ++p, ++n) {
        const DpDriveLevel& l = table.level[s][p];
        CHECK(l.drive_current == level_byte(n, 1) && l.pre_emphasis == level_byte(n, 2) && l.tx_pu == level_byte(n, 3));
        CHECK(l.post_cursor == (version == 0x30 || version == 0x40 || version == 0x41 ? level_byte(n, 0) : 0));
      }
    DcbOutput other = dp_output();
    other.hashm = 0x0f48;
    CHECK(!source.drive_table(other, &table));

    // the scripts, each seen by its write
    const struct { DpScript which; uint8_t code; uint32_t wrote; } runs[] = {
        {DpScript::SpreadOn, 0x14, 3}, {DpScript::SpreadOff, 0x14, 4}, {DpScript::BeforeTraining, 0x14, 1}, {DpScript::LinkRate, 0x14, 6},
        {DpScript::LinkRate, 0x1e, 6}, {DpScript::LinkRate, 0x0a, 7},  {DpScript::LinkRate, 0x06, 8},       {DpScript::AfterTraining, 0x14, 2},
        {DpScript::Disable, 0, 5}};
    for (const auto& r : runs) {
      regs.writes.clear();
      source.run_dp_script(r.which, dp_output(), 0, 1, r.code);
      CHECK(regs.writes.size() == 1 && regs.writes[0].first == 0x100000 + r.wrote * 4 && regs.writes[0].second == r.wrote);
    }
    CHECK(source.scripts_run() == 9 && source.scripts_failed() == 0);
  }
  Bytes unknown = dp_image(0x30);
  unknown[kTable] = 0x22;
  CHECK(!find_dp_output(NvBios(view(unknown)), 0x0006, 0x0f41));
  // a level past the count is not a level: the whole table is refused
  Bytes few = dp_image(0x30);
  few[kOutput + 4] = 9;
  const NvBios bios(view(few));
  Regs regs;
  NvOutputBios source(bios, chip_of(0x0e4000a1), regs);
  DpDriveTable table;
  CHECK(!source.drive_table(dp_output(), &table));
  // short levels: the later script pointers do not exist
  Bytes shorter = dp_image(0x30);
  shorter[kTable + 5] = 0x0b;
  const Optional<NvBiosDpOutput> s = find_dp_output(NvBios(view(shorter)), 0x0006, 0x0f41);
  CHECK(s && s->script[1] != 0 && s->link_compare == 0 && s->script[2] == 0 && s->script[3] == 0 && s->script[4] == 0);
}

// Ampere: script[0] is a table of {code, script}, used for the link rate and not run by itself.
static void test_ampere() {
  Bytes image = dp_image(0x42);
  put16(image, kOutput + 5, 0x2a00);
  put8(image, 0x2a00, 0x14); put16(image, 0x2a01, script(image, 0x20)); put8(image, 0x2a03, 0); put16(image, 0x2a04, script(image, 0x21));
  const NvBios bios(view(image));
  Regs regs;
  Chip chip = chip_of(0x0e4000a1);
  chip.card_type = 0x170;
  NvOutputBios source(bios, chip, regs);
  source.run_dp_script(DpScript::BeforeTraining, dp_output(), 0, 1, 0x14);
  CHECK(regs.writes.empty());
  source.run_dp_script(DpScript::LinkRate, dp_output(), 0, 1, 0x0a);
  CHECK(regs.writes.size() == 2 && regs.writes[0].second == 0x21 && regs.writes[1].second == 7);
}

static void test_output_scripts() {
  const Bytes image = dp_image(0x30);
  const NvBios bios(view(image));
  Regs regs;
  NvOutputBios source(bios, chip_of(0x0e4000a1), regs);
  DcbOutput tmds;
  tmds.type = DcbOutputType::Tmds;
  tmds.or_mask = 4;
  tmds.sorconf_link = 3;
  tmds.hasht = 0x0002;
  const struct { const DcbOutput output; OutputScript which; uint32_t head, protocol; uint8_t flags; uint32_t khz, wrote; } runs[] = {
      {dp_output(), OutputScript::Off1, 1, 8, 0, 0, 0x10},       {dp_output(), OutputScript::Off2, 1, 8, 0, 0, 0x12},
      {dp_output(), OutputScript::Off1, 0, 8, 0, 0, 0},          // (its entry is for head 1 only)
      {dp_output(), OutputScript::On2, 1, 8, 0, 165000, 0x14},   {dp_output(), OutputScript::On2, 1, 8, 0, 164999, 0x15},
      {dp_output(), OutputScript::On3, 1, 8, 0, 165000, 0x16},   {dp_output(), OutputScript::On3, 1, 8, 1, 165000, 0},
      {tmds, OutputScript::Off1, 3, 5, 0, 0, 0x11},              {tmds, OutputScript::On2, 0, 5, 1, 297000, 0x18},
      {tmds, OutputScript::On3, 0, 5, 1, 148500, 0x1b},          {tmds, OutputScript::On2, 0, 1, 0, 148500, 0},
      {tmds, OutputScript::On2, 0, 2, 0, 148500, 0}};
  for (const auto& r : runs) {
    regs.writes.clear();
    source.run_output_script(r.which, r.output, r.head, 0, 1, r.protocol, r.flags, r.khz);
    if (r.wrote) CHECK(regs.writes.size() == 1 && regs.writes[0].second == r.wrote);
    else CHECK(regs.writes.empty());
  }
  CHECK(source.scripts_failed() == 0);
}

// nv50_devinit_init: after a POST, the first script of every output that has an entry
static void test_encoder_scripts() {
  Bytes image = dp_image(0x30);
  put16(image, kDisplayOutput + 6, script(image, 0x20));
  put16(image, kDisplayOutput + 0x80 + 6, script(image, 0x21));
  const NvBios bios(view(image));
  Regs regs;
  NvOutputBios source(bios, chip_of(0x0e4000a1), regs);
  BoardInfo board;
  board.output_count = 3;
  board.outputs[0] = dp_output();
  board.outputs[0].hashm = 0x0241;
  board.outputs[1] = dp_output();                      // (its heads are not the entry's: no match)
  board.outputs[2].type = DcbOutputType::Tmds;
  board.outputs[2].or_mask = 4;
  board.outputs[2].sorconf_link = 1;
  board.outputs[2].hasht = 0x0002;
  board.outputs[2].hashm = 0x0f44;
  source.run_encoder_scripts(board);
  CHECK(regs.writes.size() == 2 && regs.writes[0].second == 0x20 && regs.writes[1].second == 0x21);
  CHECK(source.scripts_run() == 2 && source.scripts_failed() == 0);
}

static void use_everything(const Bytes& image) {
  // (an exact heap copy, so that ASan sees a read one byte past the end)
  std::unique_ptr<uint8_t[]> copy(new uint8_t[image.size() + 1]);
  if (!image.empty()) memcpy(copy.get(), image.data(), image.size());
  std::unique_ptr<uint8_t[]> exact(new uint8_t[image.size()]);
  if (!image.empty()) memcpy(exact.get(), image.data(), image.size());
  const NvBios bios(ConstByteView(exact.get(), image.size()));
  Regs regs;
  NvOutputBios source(bios, chip_of(0x0e4000a1), regs);
  DpDriveTable table;
  (void)source.drive_table(dp_output(), &table);
  for (uint32_t i = 0; i < 6; ++i) source.run_dp_script(static_cast<DpScript>(i), dp_output(), 0, 1, 0x14);
  for (uint32_t i = 0; i < 4; ++i) source.run_output_script(static_cast<OutputScript>(i), dp_output(), 1, 0, 1, 8, 0, 148500);
}

static void test_hostile() {
  uint32_t seed = 0x1234567;
  auto next = [&] { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; };
  for (const uint8_t version : {uint8_t{0x21}, uint8_t{0x30}, uint8_t{0x42}}) {
    const Bytes good = dp_image(version);
    for (size_t n = 0; n < 0x2a00; n += n < 0x200 || n >= kTable ? 1 : 7) use_everything(Bytes(good.begin(), good.begin() + static_cast<long>(n)));
    for (int round = 0; round < 3000; ++round) {
      Bytes bad = good;
      for (uint32_t flips = 1 + next() % 8; flips; --flips) {
        // mostly in the tables and scripts
        static const size_t kAreas[][2] = {{0x100, 0x100}, {kTable, 0x340}, {kDisplay, 0x200}, {kScripts, 0x200}, {kRates, 0x180}, {0, 0x3000}};
        const auto& area = kAreas[next() % 6];
        bad[area[0] + next() % area[1]] ^= static_cast<uint8_t>(1u << (next() % 8));
      }
      use_everything(bad);
    }
  }
  // rate tables without an entry the rate reaches: the walk ends
  Bytes endless = dp_image(0x30);
  for (size_t at = kRates; at < 0x7fff; ++at) endless[at] = 0xff;
  const NvBios bios(view(endless));
  CHECK(find_dp_link_script(bios, kRates, true, 0x14) == 0 && find_dp_link_script(bios, kRates, false, 0x14) == 0);
  CHECK(find_dp_link_script(bios, 0, true, 0x14) == 0);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_versions();
  test_ampere();
  test_encoder_scripts();
  test_output_scripts();
  test_hostile();
  if (g_failed) {
    printf("NvBiosDpTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvBiosDpTest: all passed\n");
  return 0;
}
