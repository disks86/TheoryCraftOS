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

// Push buffers of the NvEvo unit (DisplayEvo.md 6.4 and 10.1): header encodings for the three offset widths, the decoder with truncation and
// bit-flip cases, and the writer against the display model: kick with and without the BAR1 flush, the 12-word tail rule, wrap with JUMP
// (including GET at 0), waiting for GET, and every failure path.
#include <stdio.h>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPush.hpp"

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

struct Decoded {
  std::vector<uint32_t> methods, data;
};

NvEvoStatus decode(NvEvoPushFormat format, const std::vector<uint32_t>& ring, uint32_t get, uint32_t put, Decoded& out) {
  out = Decoded{};
  return nv_evo_decode_push(format, ArrayView<const uint32_t>(ring.data(), ring.size()), get, put, [&](uint32_t m, uint32_t d) {
    out.methods.push_back(m);
    out.data.push_back(d);
  });
}

void headers() {
  CHECK(nv_evo_method_header(NvEvoPushFormat::Evo, 0x80, 1) == 0x00040080u);
  CHECK(nv_evo_method_header(NvEvoPushFormat::Evo, 0x80, 1, true) == 0x40040080u);
  CHECK(nv_evo_method_header(NvEvoPushFormat::Nvd14, 0x2008, 2) == 0x00082008u);
  CHECK(nv_evo_method_header(NvEvoPushFormat::Nvd16, 0xfffc, 0x3ff) == 0x0ffcfffcu);
  CHECK(nv_evo_method_header(NvEvoPushFormat::Evo, 0x2008, 0) == 0x8u);   // offset bits above 11 are not in the EVO field
  CHECK(nv_evo_jump_header(NvEvoPushFormat::Evo, 0) == 0x20000000u);
  CHECK(nv_evo_jump_header(NvEvoPushFormat::Nvd14, 0x3ffc) == 0x20000ffcu);
  CHECK(nv_evo_jump_header(NvEvoPushFormat::Nvd16, 0x3ffc) == 0x20003ffcu);
  CHECK(nv_evo_subdevice_header(1) == 0x60000001u);
  CHECK(nv_evo_method_mask(NvEvoPushFormat::Nvd14) == 0x3ffc && nv_evo_jump_mask(NvEvoPushFormat::Nvd14) == 0xffc);
}

void decoder() {
  std::vector<uint32_t> ring(1024, 0);
  // METHOD 0x84 x2, NONINC 0x200 x2, SET_SUBDEVICE_MASK, NOP, JUMP to 0x100, METHOD 0x80 at 0x100.
  uint32_t at = 0;
  ring[at++] = nv_evo_method_header(NvEvoPushFormat::Evo, 0x84, 2);
  ring[at++] = 11;
  ring[at++] = 12;
  ring[at++] = nv_evo_method_header(NvEvoPushFormat::Evo, 0x200, 2, true);
  ring[at++] = 21;
  ring[at++] = 22;
  ring[at++] = nv_evo_subdevice_header(1);
  ring[at++] = 0;   // NOP
  ring[at++] = nv_evo_jump_header(NvEvoPushFormat::Evo, 0x100);
  ring[0x40] = nv_evo_method_header(NvEvoPushFormat::Evo, 0x80, 1);
  ring[0x41] = 31;
  Decoded d;
  CHECK(decode(NvEvoPushFormat::Evo, ring, 0, 0x108, d) == NvEvoStatus::Ok);
  CHECK((d.methods == std::vector<uint32_t>{0x84, 0x88, 0x200, 0x200, 0x80}));
  CHECK((d.data == std::vector<uint32_t>{11, 12, 21, 22, 31}));
  // From a GET in the middle.
  CHECK(decode(NvEvoPushFormat::Evo, ring, 12, 0x108, d) == NvEvoStatus::Ok && d.methods.size() == 3);
  // Truncation: PUT inside the data of the first command, at every cut.
  for (uint32_t put = 4; put < 12; put += 4) CHECK(decode(NvEvoPushFormat::Evo, ring, 0, put, d) == NvEvoStatus::Truncated);
  // A wrap at the end of the ring without a JUMP: the data stops at the last word.
  std::vector<uint32_t> tail(1024, 0);
  tail[1022] = nv_evo_method_header(NvEvoPushFormat::Evo, 0x80, 2);
  CHECK(decode(NvEvoPushFormat::Evo, tail, 1022 * 4, 8, d) == NvEvoStatus::Truncated);
  // Bad commands.
  std::vector<uint32_t> bad(1024, 0);
  bad[0] = 0x80000000u;   // opcode 4
  CHECK(decode(NvEvoPushFormat::Evo, bad, 0, 8, d) == NvEvoStatus::BadCommand);
  bad[0] = 0x10000000u | nv_evo_method_header(NvEvoPushFormat::Evo, 0x80, 0);   // reserved bit 28
  CHECK(decode(NvEvoPushFormat::Evo, bad, 0, 8, d) == NvEvoStatus::BadCommand);
  bad[0] = 0x00002000u;   // EVO: offset bits above 11 are reserved
  CHECK(decode(NvEvoPushFormat::Evo, bad, 0, 8, d) == NvEvoStatus::BadCommand);
  CHECK(decode(NvEvoPushFormat::Nvd14, bad, 0, 4, d) == NvEvoStatus::Ok);   // the same word is an NVDisplay method with no data
  bad[0] = 0x20003000u;   // JUMP past the ring
  CHECK(decode(NvEvoPushFormat::Nvd16, bad, 0, 8, d) == NvEvoStatus::BadCommand);
  bad[0] = 0x20000000u;   // JUMP to itself: never reaches PUT
  CHECK(decode(NvEvoPushFormat::Evo, bad, 0, 8, d) == NvEvoStatus::BadCommand);
  bad[0] = 0x60001000u;   // SET_SUBDEVICE_MASK with bits above 11
  CHECK(decode(NvEvoPushFormat::Evo, bad, 0, 8, d) == NvEvoStatus::BadCommand);
  // A METHOD whose data runs past the method space.
  bad[0] = nv_evo_method_header(NvEvoPushFormat::Evo, 0xffc, 3);
  CHECK(decode(NvEvoPushFormat::Evo, bad, 0, 16, d) == NvEvoStatus::BadCommand);
  // Bad arguments.
  CHECK(decode(NvEvoPushFormat::Evo, ring, 2, 8, d) == NvEvoStatus::BadArgument);
  CHECK(decode(NvEvoPushFormat::Evo, ring, 0, 4096, d) == NvEvoStatus::BadArgument);

  // Bit flips: every single-bit flip of every word of the first commands decodes to a status, never past the ring (ASan watches).
  uint32_t outcomes[4] = {0, 0, 0, 0};
  for (uint32_t word = 0; word < 9; ++word) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> flipped = ring;
      flipped[word] ^= 1u << bit;
      const NvEvoStatus s = decode(NvEvoPushFormat::Evo, flipped, 0, 0x108, d);
      CHECK(s == NvEvoStatus::Ok || s == NvEvoStatus::Truncated || s == NvEvoStatus::BadCommand);
      ++outcomes[s == NvEvoStatus::Ok ? 0 : s == NvEvoStatus::Truncated ? 1 : 2];
    }
  }
  CHECK(outcomes[0] > 0 && outcomes[1] > 0 && outcomes[2] > 0);
}

struct Bench {
  explicit Bench(uint32_t chipset, NvEvoMemory memory = NvEvoMemory::SysCoherent)
      : c(chip(chipset)), fake(c), ring(1024, 0xcccccccc), user{c.family == NvEvoFamily::NvDisplay ? 0x680000u : 0x640000u, 0x1000},
        push(c, fake.bar, fake.time, user, ArrayView<uint32_t>(ring.data(), ring.size()), memory) {
    fake.attach_ring(user.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
  }
  NvEvoChip c;
  FakeNvEvoDisplay fake;
  std::vector<uint32_t> ring;
  NvEvoUserArea user;
  NvEvoPushBuffer push;
};

void writer_basic() {
  Bench b(0x50, NvEvoMemory::Vram);
  CHECK(b.push.method(0x84, 0xf0000000u) == NvEvoStatus::Ok);
  const uint32_t two[2] = {1, 2};
  CHECK(b.push.method(0x88, ArrayView<const uint32_t>(two)) == NvEvoStatus::Ok);
  CHECK(b.push.method(0x200, ArrayView<const uint32_t>(two), true) == NvEvoStatus::Ok);
  CHECK(b.push.cur_words() == 8 && b.push.put_bytes() == 0);
  CHECK(b.push.kick() == NvEvoStatus::Ok);
  CHECK(b.push.put_bytes() == 32);
  CHECK(b.fake.bar.wrote_in_order({{0x070000, 1}, {0x640000, 32}}));
  const auto& m = b.fake.methods(0x640000);
  CHECK(m.size() == 5 && m[0].method == 0x84 && m[0].data == 0xf0000000u && m[2].method == 0x8c && m[4].method == 0x200 && m[4].data == 2);
  CHECK(b.fake.decode_errors.empty());

  // System memory: no BAR1 flush.
  Bench s(0x140);
  CHECK(s.push.method(0x200, 1) == NvEvoStatus::Ok && s.push.kick() == NvEvoStatus::Ok);
  CHECK(s.fake.bar.writes_to(0x070000).empty() && s.fake.bar.writes_to(0x680000).size() == 1);
  CHECK(s.ring[0] == nv_evo_method_header(NvEvoPushFormat::Nvd14, 0x200, 1));

  // Restart from a saved PUT.
  Bench r(0xd9);
  r.push.restart(0x40);
  r.fake.restart_at(0x640000, 0x40);
  CHECK(r.push.method(0x80, 0) == NvEvoStatus::Ok && r.push.kick() == NvEvoStatus::Ok && r.push.put_bytes() == 0x48);
  CHECK(r.fake.methods(0x640000).size() == 1);

  // Failure paths: bad method offset, too many words, a flush that never ends, a dead device.
  CHECK(b.push.method(0x1000, 0) == NvEvoStatus::BadArgument);
  std::vector<uint32_t> many(1100, 0);
  CHECK(b.push.method(0x80, ArrayView<const uint32_t>(many.data(), many.size())) == NvEvoStatus::BadArgument);
  CHECK(b.push.method(0x80, ArrayView<const uint32_t>(many.data(), 1010)) == NvEvoStatus::NoSpace);
  CHECK(b.push.reserve(0) == NvEvoStatus::NoSpace);
  b.fake.flush_stuck = true;
  CHECK(b.push.method(0x80, 0) == NvEvoStatus::Ok);
  CHECK(b.push.kick() == NvEvoStatus::Timeout);
  CHECK(b.push.put_bytes() == 32);   // PUT not moved
  b.fake.bar.set_dead(true);
  CHECK(b.push.reserve(4) == NvEvoStatus::DeviceLost);
  std::vector<uint32_t> small(100, 0);
  NvEvoPushBuffer wrong(b.c, b.fake.bar, b.fake.time, b.user, ArrayView<uint32_t>(small.data(), small.size()), NvEvoMemory::SysCoherent);
  CHECK(wrong.reserve(1) == NvEvoStatus::BadArgument);
  CHECK(b.fake.bar.violations().empty());
}

// Fills the buffer with 16-word methods, kicking each, until it wraps; returns the methods decoded by the model.
void writer_wrap(uint32_t chipset) {
  Bench b(chipset);
  const uint32_t max = nv_evo_push_usable_words(b.c);
  std::vector<uint32_t> data(15, 0);
  uint32_t sent = 0;
  bool wrapped = false;
  for (uint32_t i = 0; i < 100 && !wrapped; ++i) {
    for (uint32_t k = 0; k < 15; ++k) data[k] = i * 100 + k;
    const uint32_t before = b.push.cur_words();
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), data.size())) == NvEvoStatus::Ok);
    ++sent;
    if (b.push.cur_words() < before) {
      wrapped = true;
      // The JUMP sits where the command would have gone, never inside the last 12 words on classes with the tail bug.
      CHECK(b.ring[before] == nv_evo_jump_header(b.c.push_format, 0));
      CHECK(before + 16 >= max && before < max);
      CHECK(b.push.cur_words() == 16);
    }
    CHECK(b.push.kick() == NvEvoStatus::Ok);
  }
  CHECK(wrapped);
  const auto& m = b.fake.methods(b.user.offset);
  CHECK(m.size() == sent * 15);
  CHECK(!m.empty() && m.back().data == (sent - 1) * 100 + 14);
  CHECK(b.fake.decode_errors.empty());
}

void writer_waits() {
  // GET at 0 when the buffer must wrap and nothing was kicked: the writer kicks, then waits for GET to leave 0.
  {
    Bench b(0x94);
    std::vector<uint32_t> data(500, 7);
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), data.size())) == NvEvoStatus::Ok);
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), data.size())) == NvEvoStatus::Ok);
    CHECK(b.push.put_bytes() == 0);
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), 100)) == NvEvoStatus::Ok);   // wraps
    CHECK(b.fake.bar.writes_to(0x640000).size() == 1 && b.fake.bar.writes_to(0x640000)[0] == 1002 * 4);
    CHECK(b.push.cur_words() == 101);
  }
  // GET stuck at 0: the wrap times out after 2 s.
  {
    Bench b(0x94);
    b.fake.stall_get = true;
    std::vector<uint32_t> data(500, 7);
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), data.size())) == NvEvoStatus::Ok);
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), data.size())) == NvEvoStatus::Ok);
    const uint64_t t0 = b.fake.time.now_us();
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), 100)) == NvEvoStatus::Timeout);
    CHECK(b.fake.time.now_us() - t0 >= NvEvoPushBuffer::kTimeoutUs);
  }
  // After a wrap, GET ahead of the write position limits the room (5 words kept); the writer waits until GET moves.
  {
    Bench b(0x140);
    std::vector<uint32_t> data(900, 7);
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), 500)) == NvEvoStatus::Ok);
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), 500)) == NvEvoStatus::Ok);
    CHECK(b.push.kick() == NvEvoStatus::Ok);   // GET = PUT = 1002 words
    b.fake.stall_get = true;
    CHECK(b.push.method(0x400, ArrayView<const uint32_t>(data.data(), 900)) == NvEvoStatus::Ok);   // wraps, cur = 901
    CHECK(b.push.cur_words() == 901);
    // 1002 - 901 - 5 = 96 words free: 96 fit, 97 do not until GET moves.
    CHECK(b.push.reserve(96) == NvEvoStatus::Ok);
    b.fake.time.at(1000, [&] { b.fake.set_get(b.user.offset, 901 * 4); });
    const uint64_t t0 = b.fake.time.now_us();
    CHECK(b.push.reserve(97) == NvEvoStatus::Ok);   // GET reached cur: free = max - cur = 122
    CHECK(b.fake.time.now_us() - t0 >= 1000);
    // A request that does not fit before the end wraps again (GET is not 0): the JUMP goes at 901 and the room is before GET.
    CHECK(b.push.reserve(200) == NvEvoStatus::Ok && b.push.cur_words() == 0 && b.ring[901] == nv_evo_jump_header(NvEvoPushFormat::Nvd14, 0));
  }
}

}  // namespace

int main() {
  headers();
  decoder();
  writer_basic();
  writer_wrap(0x50);    // EVO1: tail bug
  writer_wrap(0x132);   // GP102: tail bug
  writer_wrap(0x140);   // GV100: whole buffer
  writer_wrap(0x172);
  writer_waits();
  if (g_failed) {
    printf("NvEvoPushTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoPushTest: all passed\n");
  return 0;
}
