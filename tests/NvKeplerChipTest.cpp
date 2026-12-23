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

// The Kepler chip description against docs/Hardware/Nvidia/NVE0Kepler.md: table 1.1 and the block-version table, the identification
// rules of 1.2 and 7.1, the crystal strap, the per-chip facts of 7.5, 10.1, 11.1, 11.2, 11.7, 12, 15.4 and 16, and the firmware names
// of 8.1.
#include <string.h>
#include "FakeNvKeplerCheck.hpp"

using namespace hardware::nv_kepler;

namespace {

void table_rows() {
  struct Row {
    uint16_t chipset;
    NvKeplerDie die;
    const char* name;
    const char* family;
    uint32_t threed, compute, gpfifo;
    uint32_t channels;
    bool tsg;
    uint8_t ppc;
    NvKeplerGr gr;
    NvKeplerFifo fifo;
  };
  static const Row rows[] = {
      {0x0e4, NvKeplerDie::Gk104, "GK104", "NVE4", 0xa097, 0xa0c0, 0xa06f, 4096, false, 1, NvKeplerGr::Gk104, NvKeplerFifo::Gk104},
      {0x0e6, NvKeplerDie::Gk106, "GK106", "NVE6", 0xa097, 0xa0c0, 0xa06f, 4096, false, 1, NvKeplerGr::Gk104, NvKeplerFifo::Gk104},
      {0x0e7, NvKeplerDie::Gk107, "GK107", "NVE7", 0xa097, 0xa0c0, 0xa06f, 4096, false, 1, NvKeplerGr::Gk104, NvKeplerFifo::Gk104},
      {0x0f0, NvKeplerDie::Gk110, "GK110", "NVF0", 0xa197, 0xa1c0, 0xa16f, 4096, true, 2, NvKeplerGr::Gk110, NvKeplerFifo::Gk110},
      {0x0f1, NvKeplerDie::Gk110b, "GK110B", "NVF1", 0xa197, 0xa1c0, 0xa16f, 4096, true, 2, NvKeplerGr::Gk110b, NvKeplerFifo::Gk110},
      {0x106, NvKeplerDie::Gk208b, "GK208B", "NV106", 0xa197, 0xa1c0, 0xa06f, 1024, true, 1, NvKeplerGr::Gk208, NvKeplerFifo::Gk208},
      {0x108, NvKeplerDie::Gk208, "GK208", "NV108", 0xa197, 0xa1c0, 0xa06f, 1024, true, 1, NvKeplerGr::Gk208, NvKeplerFifo::Gk208},
  };
  for (const Row& row : rows) {
    NvKeplerChip c;
    CHECK(nv_kepler_describe(row.chipset, &c));
    CHECK(c.chipset == row.chipset && c.die == row.die);
    CHECK(strcmp(c.name, row.name) == 0 && strcmp(c.family, row.family) == 0);
    CHECK(c.classes.threed == row.threed && c.classes.compute == row.compute && c.classes.gpfifo == row.gpfifo);
    CHECK(c.channels == row.channels && c.channel_mask == row.channels - 1);
    CHECK(c.tsg == row.tsg && c.ppc_per_gpc == row.ppc && c.gr == row.gr && c.fifo == row.fifo);
    CHECK(c.classes.twod == 0x902d && c.classes.copy == 0xa0b5);
    CHECK(c.classes.channel_group == (row.tsg ? 0xa06cu : 0u));
    const bool kepler_a = row.threed == 0xa097;
    CHECK(c.classes.inline_to_memory == (kepler_a ? 0xa040u : 0xa140u));
    CHECK(c.classes.display == (kepler_a ? 0x9170u : 0x9270u));
    CHECK(c.classes.display_core == (kepler_a ? 0x917du : 0x927du) && c.classes.display_base == (kepler_a ? 0x917cu : 0x927cu));
    CHECK(c.classes.display_overlay == 0x917e && c.classes.display_overlay_immediate == 0x917b && c.classes.display_cursor == 0x917a);
    CHECK(c.classes.msvld == 0x95b1 && c.classes.mspdec == 0x95b2 && c.classes.msppp == 0x90b3 && c.classes.msenc == 0x90b7);
    CHECK(c.sm_version == (kepler_a ? 30 : 35) && c.spa_version == (kepler_a ? 0x300u : 0x400u));
    CHECK(c.cwd_ref_counters == !kepler_a);
    CHECK(c.i2c_auto_dpcd == !kepler_a && c.gk110_fb == !kepler_a);
    CHECK(c.bundle_cb_bytes == 0x3000);
  }
}

void per_chip_quirks() {
  const NvKeplerChip gk104 = nvktest::chip(0xe4), gk110 = nvktest::chip(0xf0), gk110b = nvktest::chip(0xf1), gk208 = nvktest::chip(0x108),
                     gk208b = nvktest::chip(0x106);
  // 11.2: token limits and GPM FIFO depths.
  CHECK(gk104.bundle_token_limit == 0x600 && gk110.bundle_token_limit == 0x7c0 && gk110b.bundle_token_limit == 0x600 &&
        gk208.bundle_token_limit == 0x200 && gk208b.bundle_token_limit == 0x200);
  CHECK(gk104.bundle_min_gpm_fifo_depth == 0x180 && gk110.bundle_min_gpm_fifo_depth == 0x180 && gk208.bundle_min_gpm_fifo_depth == 0xc2);
  // 14.1, 15.6, 16: MC variants.
  CHECK(gk104.mc_unk260 && gk110.mc_unk260 && gk110b.mc_unk260 && !gk208.mc_unk260 && !gk208b.mc_unk260);
  CHECK(!gk104.mc_gk20a && !gk110b.mc_gk20a && gk208.mc_gk20a && gk208b.mc_gk20a);
  // 7.5 step 11, 16: FECS exception configuration.
  CHECK(gk104.fecs_exception_gk104 && gk104.fecs_exception_config == 0x000f0001 && gk104.fecs_exception_config_fuc == 0x000f0001);
  for (const NvKeplerChip* c : {&gk110, &gk110b, &gk208}) {
    CHECK(!c->fecs_exception_gk104 && c->fecs_exception_config == 0x000e0000 && c->fecs_exception_config_fuc == 0x000e0001);
  }
  // 7.5 step 16, 11.5 step 7.7, 11.6 step 7.
  CHECK(gk104.sm_tweak == NvKeplerSmTweak::SetBit12 && gk110.sm_tweak == NvKeplerSmTweak::PulseBits12To15 &&
        gk110b.sm_tweak == NvKeplerSmTweak::PulseBits12To15 && gk208.sm_tweak == NvKeplerSmTweak::None);
  CHECK(!gk104.golden_419eb0_bit12 && gk110.golden_419eb0_bit12 && gk110b.golden_419eb0_bit12 && !gk208.golden_419eb0_bit12);
  CHECK(gk104.sm_419f78_clear == 0x9 && gk110.sm_419f78_clear == 0x8 && gk208.sm_419f78_clear == 0x8);
  // 7.8: GK208 writes the PBDMA timeout.
  CHECK(!gk104.pbdma_timeout_write && !gk110b.pbdma_timeout_write && gk208.pbdma_timeout_write && gk208b.pbdma_timeout_write);
  // 15.4 step 7: the PRIV workaround values.
  const NvKeplerChip gk106 = nvktest::chip(0xe6), gk107 = nvktest::chip(0xe7);
  CHECK(gk104.priv_workaround.size() == 4 && gk104.priv_workaround[0] == 0x04 && gk104.priv_workaround[3] == 0x0e);
  CHECK(gk106.priv_workaround.size() == 3 && gk106.priv_workaround[2] == 0x0a);
  CHECK(gk107.priv_workaround.size() == 1 && gk107.priv_workaround[0] == 0x02);
  CHECK(gk110.priv_workaround.empty() && gk208.priv_workaround.empty());
  // Block-version table: PMU builds.
  CHECK(gk104.pmu == NvKeplerPmu::Gk104 && gk110.pmu == NvKeplerPmu::Gk110 && gk110b.pmu == NvKeplerPmu::Gk110 && gk208.pmu == NvKeplerPmu::Gk208);
}

void identification() {
  NvKeplerChip c;
  CHECK(nv_kepler_identify(0x0e4000a1, &c) && c.chipset == 0x0e4 && c.revision == 0xa1);
  CHECK(nv_kepler_identify(0x108000a1, &c) && c.chipset == 0x108 && c.die == NvKeplerDie::Gk208);
  CHECK(nv_kepler_identify(0x0f1000a1, &c) && c.die == NvKeplerDie::Gk110b);
  // Bits outside 28:20 and 7:0 do not change the chipset.
  CHECK(nv_kepler_identify(0xee4f0fa2, &c) && c.chipset == 0x0e4 && c.revision == 0xa2);
  NvKeplerChip untouched;
  untouched.chipset = 0x1234;
  CHECK(!nv_kepler_identify(0xffffffffu, &untouched) && untouched.chipset == 0x1234);   // device lost
  CHECK(!nv_kepler_identify(0x0ea000a1, &untouched) && untouched.chipset == 0x1234);    // GK20A: the Tegra unit's
  CHECK(!nv_kepler_identify(0x0c0000a1, &untouched));                                    // Fermi
  CHECK(!nv_kepler_identify(0x117000a1, &untouched));                                    // GM107: Maxwell
  CHECK(!nv_kepler_identify(0x0e5000a1, &untouched));                                    // in the NV_E0 group, not in table 1.1
  CHECK(!nv_kepler_identify(0x0e4000a1, nullptr));
  CHECK(nv_kepler_card_type(0x0e4) && nv_kepler_card_type(0x0f1) && nv_kepler_card_type(0x108) && !nv_kepler_card_type(0x117) &&
        !nv_kepler_card_type(0x0d9));
  CHECK(nv_kepler_chipset(0x1ff00000u) == 0x1ff);
  for (uint32_t chipset = 0; chipset < 0x200; ++chipset) {
    NvKeplerChip k;
    const bool known = nv_kepler_describe(static_cast<uint16_t>(chipset), &k);
    const bool expected = chipset == 0xe4 || chipset == 0xe6 || chipset == 0xe7 || chipset == 0xf0 || chipset == 0xf1 || chipset == 0x106 ||
                          chipset == 0x108;
    CHECK(known == expected);
  }
}

void crystal() {
  CHECK(nv_kepler_crystal_khz(0x00000000).value() == 13500);
  CHECK(nv_kepler_crystal_khz(0x00000040).value() == 14318);
  CHECK(nv_kepler_crystal_khz(0x00400000).value() == 27000);
  CHECK(nv_kepler_crystal_khz(0x00400040).value() == 25000);
  CHECK(nv_kepler_crystal_khz(0x12bfffbf | 0x00400000).value() == 27000);   // other strap bits are ignored
  CHECK(!nv_kepler_crystal_khz(0xffffffffu).has_value());
}

void firmware_names() {
  char buffer[48];
  const NvKeplerChip gk104 = nvktest::chip(0xe4), gk110b = nvktest::chip(0xf1), gk208 = nvktest::chip(0x108), gk208b = nvktest::chip(0x106);
  CHECK(nv_kepler_firmware_name(gk104, "fuc409c", true, buffer) && strcmp(buffer, "nouveau/nve4_fuc409c") == 0);
  CHECK(nv_kepler_firmware_name(gk110b, "fuc41ad", true, buffer) && strcmp(buffer, "nouveau/nvf1_fuc41ad") == 0);
  CHECK(nv_kepler_firmware_name(gk208, "fuc084", true, buffer) && strcmp(buffer, "nouveau/nv108_fuc084") == 0);
  CHECK(nv_kepler_firmware_name(gk208b, "fuc085d", true, buffer) && strcmp(buffer, "nouveau/nv106_fuc085d") == 0);
  CHECK(nv_kepler_firmware_name(gk104, "fuc409c", false, buffer) && strcmp(buffer, "nouveau/fuc409c") == 0);
  char small[16];
  CHECK(!nv_kepler_firmware_name(gk104, "fuc409c", true, small) && small[0] == '\0');
  char exact[21];   // "nouveau/nve4_fuc409c" is 20 characters plus the terminator
  CHECK(nv_kepler_firmware_name(gk104, "fuc409c", true, exact) && strcmp(exact, "nouveau/nve4_fuc409c") == 0);
  char one_short[20];
  CHECK(!nv_kepler_firmware_name(gk104, "fuc409c", true, one_short));
  CHECK(!nv_kepler_firmware_name(gk104, nullptr, true, buffer));
  NvKeplerChip blank;
  CHECK(!nv_kepler_firmware_name(blank, "fuc409c", true, buffer));
}

}  // namespace

int main() {
  table_rows();
  per_chip_quirks();
  identification();
  crystal();
  firmware_names();
  return nvktest::report("NvKeplerChipTest");
}
