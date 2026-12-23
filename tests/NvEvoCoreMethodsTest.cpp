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

// Core channel methods of the NvEvo unit (DisplayEvo.md 12.4.1, 12.14.3, 10.1): the method list (bounds, merging of consecutive methods
// into one METHOD command, sending through a push buffer to the display engine model) and OR SET_CONTROL for DACs, SORs and PIORs of
// every core class family (507d, 827d without the depth field, 837d to 887d with it, 907d to 987d, c37d with PIORs, c57d and later
// without), with every rejected request (indexes, head masks, protocols and depths that do not fit, OR types a class lacks).
#include <stdio.h>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCoreMethods.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

// Encodes one control into a fresh list and returns the status; `offset` and `data` get the method written (0 when none).
NvEvoStatus encode(uint32_t chipset, const NvEvoOrControl& c, uint32_t& offset, uint32_t& data) {
  NvEvoMethodList list;
  offset = 0;
  data = 0;
  const NvEvoStatus s = nv_evo_or_control(chip(chipset), c, list);
  if (list.size() == 1) {
    offset = list.offsets()[0];
    data = list.data()[0];
  }
  return s;
}

NvEvoOrControl ctl(NvEvoOrType type, uint32_t index, uint32_t heads, uint8_t protocol) {
  NvEvoOrControl c;
  c.type = type;
  c.index = index;
  c.head_mask = heads;
  c.protocol = protocol;
  return c;
}

void evo1() {
  uint32_t o = 0, d = 0;
  // NV50 (507d): SOR 1 owned by head 1, TMDS A, negative syncs; the depth field does not exist and stays 0.
  NvEvoOrControl c = ctl(NvEvoOrType::Sor, 1, 2, 1);
  c.hsync_negative = c.vsync_negative = true;
  c.pixel_depth = 5;
  CHECK(encode(0x50, c, o, d) == NvEvoStatus::Ok && o == 0x640 && d == 0x3102u);
  CHECK(encode(0x50, ctl(NvEvoOrType::Sor, 2, 1, 1), o, d) == NvEvoStatus::BadArgument && o == 0);   // NV50 has two SORs
  // G84 (827d): no depth either.
  CHECK(encode(0x84, c, o, d) == NvEvoStatus::Ok && d == 0x3102u);
  // G94 (887d): SOR 3 on head 0, DP_A, 24 bpp 4:4:4, DE sync negative.
  c = ctl(NvEvoOrType::Sor, 3, 1, 8);
  c.pixel_depth = 5;
  c.de_sync_negative = true;
  CHECK(encode(0x94, c, o, d) == NvEvoStatus::Ok && o == 0x6c0 && d == (1u | 8u << 8 | 1u << 14 | 5u << 16));
  // GT215 (857d), GT200 (837d): the depth is there too.
  CHECK(encode(0xa3, c, o, d) == NvEvoStatus::Ok && (d >> 16) == 5);
  CHECK(encode(0xa0, ctl(NvEvoOrType::Sor, 1, 1, 8), o, d) == NvEvoStatus::Ok && o == 0x640);
  c.pixel_depth = 10;
  CHECK(encode(0x94, c, o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x94, ctl(NvEvoOrType::Sor, 4, 1, 8), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x94, ctl(NvEvoOrType::Sor, 0, 1, 0x10), o, d) == NvEvoStatus::BadArgument);
  // OWNER names one head: both heads, or a third head, are rejected. Owner 0 detaches.
  CHECK(encode(0x94, ctl(NvEvoOrType::Sor, 0, 3, 8), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x94, ctl(NvEvoOrType::Sor, 0, 4, 8), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x94, ctl(NvEvoOrType::Sor, 2, 0, 0), o, d) == NvEvoStatus::Ok && o == 0x680 && d == 0);
  // DACs: 0x400 + i * 0x80, three of them, a 6-bit protocol (TV protocols up to 7).
  CHECK(encode(0x50, ctl(NvEvoOrType::Dac, 2, 1, 0), o, d) == NvEvoStatus::Ok && o == 0x500 && d == 1);
  CHECK(encode(0x50, ctl(NvEvoOrType::Dac, 1, 2, 7), o, d) == NvEvoStatus::Ok && o == 0x480 && d == 0x702);
  CHECK(encode(0x50, ctl(NvEvoOrType::Dac, 3, 1, 0), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x50, ctl(NvEvoOrType::Dac, 0, 1, 0x40), o, d) == NvEvoStatus::BadArgument);
  // PIORs: 0x700 + i * 0x40, three, external TMDS or TV encoder, polarities and depth as the SOR.
  c = ctl(NvEvoOrType::Pior, 2, 2, pior_protocol::kExtTvEnc);
  c.vsync_negative = true;
  c.pixel_depth = 6;
  CHECK(encode(0xa3, c, o, d) == NvEvoStatus::Ok && o == 0x780 && d == (2u | 1u << 8 | 1u << 13 | 6u << 16));
  CHECK(encode(0xa3, ctl(NvEvoOrType::Pior, 3, 1, 0), o, d) == NvEvoStatus::BadArgument);
}

void evo2() {
  uint32_t o = 0, d = 0;
  // GF119 (907d): SOR 5 on heads 1 and 3, dual TMDS, DE sync negative; the syncs and depth are the head's and are not encoded.
  NvEvoOrControl c = ctl(NvEvoOrType::Sor, 5, 0xa, 5);
  c.de_sync_negative = true;
  c.hsync_negative = true;
  c.pixel_depth = 5;
  CHECK(encode(0xd9, c, o, d) == NvEvoStatus::Ok && o == 0x2a0 && d == (0xau | 5u << 8 | 1u << 14));
  CHECK(encode(0xd9, ctl(NvEvoOrType::Sor, 8, 1, 1), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0xd9, ctl(NvEvoOrType::Sor, 0, 0x10, 1), o, d) == NvEvoStatus::BadArgument);
  // DAC: 0x180 + i * 0x20, four of them, a 5-bit protocol.
  CHECK(encode(0xe4, ctl(NvEvoOrType::Dac, 3, 0xf, 0x1f), o, d) == NvEvoStatus::Ok && o == 0x1e0 && d == 0x1f0fu);
  CHECK(encode(0xe4, ctl(NvEvoOrType::Dac, 0, 1, 0x20), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0xe4, ctl(NvEvoOrType::Dac, 4, 1, 0), o, d) == NvEvoStatus::BadArgument);
  // PIOR: 0x300 + i * 0x20, four, heads 0 and 1 only.
  CHECK(encode(0x134, ctl(NvEvoOrType::Pior, 3, 2, 0), o, d) == NvEvoStatus::Ok && o == 0x360 && d == 2);
  CHECK(encode(0x134, ctl(NvEvoOrType::Pior, 0, 4, 0), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x134, ctl(NvEvoOrType::Pior, 4, 1, 0), o, d) == NvEvoStatus::BadArgument);
}

void nvdisplay() {
  uint32_t o = 0, d = 0;
  // GV100 (c37d): SOR 7 on heads 0 and 7, DP_A, DE sync at bit 16; PIOR 0 at 0x280; no DACs.
  NvEvoOrControl c = ctl(NvEvoOrType::Sor, 7, 0x81, 8);
  c.de_sync_negative = true;
  CHECK(encode(0x140, c, o, d) == NvEvoStatus::Ok && o == 0x3e0 && d == (0x81u | 8u << 8 | 1u << 16));
  CHECK(encode(0x140, ctl(NvEvoOrType::Pior, 0, 1, pior_protocol::kExtTmdsEnc), o, d) == NvEvoStatus::Ok && o == 0x280 && d == 1);
  CHECK(encode(0x140, ctl(NvEvoOrType::Pior, 1, 2, 6), o, d) == NvEvoStatus::Ok && o == 0x2a0 && d == 0x602);
  CHECK(encode(0x140, ctl(NvEvoOrType::Dac, 0, 1, 0), o, d) == NvEvoStatus::Unsupported);
  // TU102 and later: no PIOR methods; 8 SORs; 8 heads.
  CHECK(encode(0x162, ctl(NvEvoOrType::Pior, 0, 1, 0), o, d) == NvEvoStatus::Unsupported);
  CHECK(encode(0x162, ctl(NvEvoOrType::Sor, 8, 1, 8), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x162, ctl(NvEvoOrType::Sor, 0, 0x100, 8), o, d) == NvEvoStatus::BadArgument);
  CHECK(encode(0x172, ctl(NvEvoOrType::Sor, 0, 0, 0), o, d) == NvEvoStatus::Ok && o == 0x300 && d == 0);
  CHECK(encode(0x172, ctl(NvEvoOrType::Sor, 0, 1, 0x10), o, d) == NvEvoStatus::BadArgument);
  // GB202 (ca7d).
  CHECK(encode(0x1a2, ctl(NvEvoOrType::Sor, 2, 4, 9), o, d) == NvEvoStatus::Ok && o == 0x340 && d == 0x904);
  // NV04 has no core channel.
  CHECK(encode(0x40, ctl(NvEvoOrType::Sor, 0, 1, 0), o, d) == NvEvoStatus::Unsupported);
  CHECK(encode(0x40, ctl(NvEvoOrType::Dac, 0, 1, 0), o, d) == NvEvoStatus::Unsupported);
  // Offsets.
  CHECK(nv_evo_or_control_offset(chip(0x50), NvEvoOrType::Pior, 1) == 0x740);
  CHECK(nv_evo_or_control_offset(chip(0xd9), NvEvoOrType::Sor, 7) == 0x2e0);
  CHECK(nv_evo_or_control_offset(chip(0x162), NvEvoOrType::Pior, 0) == 0);
  CHECK(nv_evo_or_control_offset(chip(0x162), NvEvoOrType::Sor, 8) == 0);
}

void list_bounds() {
  NvEvoMethodList list;
  CHECK(list.add(0x82, 1) == NvEvoStatus::BadArgument && list.add(0x10000, 1) == NvEvoStatus::BadArgument && list.size() == 0);
  for (uint32_t i = 0; i < NvEvoMethodList::kCapacity; ++i) CHECK(list.add(0x400 + i * 4, i) == NvEvoStatus::Ok);
  CHECK(list.add(0x80, 0) == NvEvoStatus::NoSpace && list.size() == NvEvoMethodList::kCapacity);
  CHECK(nv_evo_or_control(chip(0x94), ctl(NvEvoOrType::Sor, 0, 1, 8), list) == NvEvoStatus::NoSpace);
  uint32_t v = 0;
  CHECK(list.find(0x400 + 7 * 4, v) && v == 7 && !list.find(0x80, v));
  list.clear();
  CHECK(list.size() == 0 && list.add(0x80, 5) == NvEvoStatus::Ok && list.add(0x80, 6) == NvEvoStatus::Ok);
  CHECK(list.find(0x80, v) && v == 6);   // the last write wins
}

struct Bench {
  explicit Bench(uint32_t chipset)
      : c(chip(chipset)), fake(c), ring(1024, 0xcccccccc), user{c.family == NvEvoFamily::NvDisplay ? 0x680000u : 0x640000u, 0x1000},
        push(c, fake.bar, fake.time, user, ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::SysCoherent) {
    fake.attach_ring(user.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
  }
  NvEvoChip c;
  FakeNvEvoDisplay fake;
  std::vector<uint32_t> ring;
  NvEvoUserArea user;
  NvEvoPushBuffer push;
};

void submit() {
  // Three consecutive methods, one alone, two consecutive: three METHOD commands, decoded by the engine model in order.
  Bench b(0x140);
  NvEvoMethodList list;
  const uint32_t offsets[6] = {0x80, 0x84, 0x88, 0x200, 0x100, 0x104};
  for (uint32_t i = 0; i < 6; ++i) CHECK(list.add(offsets[i], 10 + i) == NvEvoStatus::Ok);
  CHECK(list.submit(b.push) == NvEvoStatus::Ok && b.push.cur_words() == 9 && b.push.kick() == NvEvoStatus::Ok);
  CHECK(b.ring[0] == nv_evo_method_header(NvEvoPushFormat::Nvd14, 0x80, 3) && b.ring[4] == nv_evo_method_header(NvEvoPushFormat::Nvd14, 0x200, 1));
  CHECK(b.ring[6] == nv_evo_method_header(NvEvoPushFormat::Nvd14, 0x100, 2) && b.ring[8] == 15);
  const auto& m = b.fake.methods(b.user.offset);
  CHECK(m.size() == 6);
  for (uint32_t i = 0; i < 6 && i < m.size(); ++i) CHECK(m[i].method == offsets[i] && m[i].data == 10 + i);
  CHECK(b.fake.decode_errors.empty());
  // A full list of consecutive methods is one command; an OR control sent the same way.
  Bench e(0x94);
  NvEvoMethodList full;
  for (uint32_t i = 0; i < NvEvoMethodList::kCapacity; ++i) CHECK(full.add(0x400 + i * 4, i) == NvEvoStatus::Ok);
  CHECK(full.submit(e.push) == NvEvoStatus::Ok && e.push.cur_words() == NvEvoMethodList::kCapacity + 1);
  NvEvoMethodList one;
  CHECK(nv_evo_or_control(e.c, ctl(NvEvoOrType::Sor, 1, 2, 9), one) == NvEvoStatus::Ok && one.submit(e.push) == NvEvoStatus::Ok);
  CHECK(e.push.kick() == NvEvoStatus::Ok && e.fake.method_value(e.user.offset, 0x640) == (2u | 9u << 8));
  // A push buffer failure is passed up (a ring that is not 4 KiB).
  std::vector<uint32_t> small(100, 0);
  NvEvoPushBuffer wrong(b.c, b.fake.bar, b.fake.time, b.user, ArrayView<uint32_t>(small.data(), small.size()), NvEvoMemory::SysCoherent);
  CHECK(list.submit(wrong) == NvEvoStatus::BadArgument);
  // An empty list sends nothing.
  NvEvoMethodList empty;
  const uint32_t before = b.push.cur_words();
  CHECK(empty.submit(b.push) == NvEvoStatus::Ok && b.push.cur_words() == before);
}

}  // namespace

int main() {
  evo1();
  evo2();
  nvdisplay();
  list_bounds();
  submit();
  if (g_failed) {
    printf("NvEvoCoreMethodsTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvEvoCoreMethodsTest: all passed\n");
  return 0;
}
