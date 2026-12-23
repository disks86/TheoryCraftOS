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

// Ring management against docs/Hardware/Nvidia/MemoryAndFifo.md 6.5, 10.2, 10.9-10.11, on USERD register models: the NV04 ring's skip
// area, free-space rule with GET behind and ahead, wrap-around through the JUMP and the wait for the fetcher, GET values outside the ring,
// a hung or dead channel; the GPFIFO ring's free-entry rule, the full ring, kicks with and without the GV100+ doorbell, GP_GET garbage,
// TOP_LEVEL_GET and the progress-semaphore value.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoRing.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = NvMemFifoWait;

namespace {

constexpr uint64_t kUserd = 0x200;
constexpr uint32_t kOffset = 0x1000;

ArrayView<uint32_t> view(std::vector<uint32_t>& ring) { return ArrayView<uint32_t>(ring.data(), ring.size()); }
uint32_t at(uint32_t index) { return kOffset + index * 4; }

void dma_init() {
  std::vector<uint32_t> ring(0x400, 0xdeadbeef);
  CHECK(!NvMemFifoDmaRing(nvmftest::chip(0x50), view(ring), kOffset).init());           // GPFIFO chip
  CHECK(!NvMemFifoDmaRing(nvmftest::chip(0x40), view(ring), kOffset + 2).init());       // misaligned
  CHECK(!NvMemFifoDmaRing(nvmftest::chip(0x40), view(ring), 0x20000000).init());        // the ring's start beyond the JUMP's reach
  std::vector<uint32_t> tiny(34);
  CHECK(!NvMemFifoDmaRing(nvmftest::chip(0x40), view(tiny), kOffset).init());
  CHECK(ring[0] == 0xdeadbeef);                                                          // refused: nothing written

  NvMemFifoDmaRing r(nvmftest::chip(0x40), view(ring), kOffset);
  CHECK(r.space().size() == 0);                                                          // not initialized
  CHECK(r.init());
  for (uint32_t i = 0; i < 32; ++i) CHECK(ring[i] == 0);                                 // skip area of NOPs
  CHECK(ring[32] == 0xdeadbeef);
  CHECK(r.current() == 32 && r.put() == 32 && r.max() == 0x3fe && r.free() == 0x3fe - 32);
  CHECK(r.space().size() == r.free());
  CHECK(!r.advance(r.free() + 1));

  CHECK(!r.get_index(at(31)));                  // in the skip area
  CHECK(r.get_index(at(32)) && *r.get_index(at(32)) == 32);
  CHECK(r.get_index(at(0x3ff)) && *r.get_index(at(0x3ff)) == 0x3ff);
  CHECK(!r.get_index(at(0x400)));               // past the ring
  CHECK(!r.get_index(kOffset - 4));
  CHECK(!r.get_index(at(40) + 2));
  CHECK(!r.get_index(0xffffffff));
}

void dma_reserve() {
  std::vector<uint32_t> ring(0x400);
  NvMemFifoDmaRing r(nvmftest::chip(0x17), view(ring), kOffset);
  CHECK(r.init());
  RegisterModel userd("userd", kUserd);
  FakeDriverTime time;
  userd.poke(0x44, at(32));

  // Room at once: GET is not even read.
  CHECK(r.reserve(userd, time, 10) == W::Ok);
  CHECK(userd.read_count(0x44) == 0);
  CHECK(r.reserve(userd, time, 0) == W::BadArgument);
  CHECK(r.reserve(userd, time, 0x3fe - 32 + 1) == W::BadArgument);   // more than the ring can ever hold
  r.space()[0] = 0x00040000;
  CHECK(r.advance(10));
  r.kick(userd);
  CHECK(userd.writes_to(0x40) == std::vector<uint64_t>{at(42)});
  r.kick(userd);                                                     // nothing new: no write
  CHECK(userd.writes_to(0x40).size() == 1);

  // The end of the ring: JUMP to the start, PUT = 32 words, and the free space runs up to GET - 1.
  CHECK(r.advance(r.free()));
  CHECK(r.current() == 0x3fe);
  r.kick(userd);
  userd.poke(0x44, at(0x200));
  CHECK(r.reserve(userd, time, 100) == W::Ok);
  CHECK(ring[0x3fe] == 0x20000000u + kOffset);
  CHECK(userd.writes_to(0x40) == (std::vector<uint64_t>{at(42), at(0x3fe), at(32)}));
  CHECK(r.current() == 32 && r.put() == 32 && r.free() == 0x200 - 33);

  // GET ahead does not move: timeout after 2000 ms.
  uint64_t before = time.total_delay_us();
  CHECK(r.reserve(userd, time, 0x200 - 32) == W::Timeout);
  CHECK(time.total_delay_us() - before >= 2'000'000);
  // GET moving keeps the wait alive past 2000 ms in total.
  time.at(1'500'000, [&] { userd.poke(0x44, at(0x280)); });
  time.at(3'000'000, [&] { userd.poke(0x44, at(0x300)); });
  before = time.total_delay_us();
  CHECK(r.reserve(userd, time, 0x2c0) == W::Ok);
  CHECK(r.free() == 0x300 - 33);
  CHECK(time.total_delay_us() - before >= 3'000'000);

  // GET behind the current position: room up to the end.
  CHECK(r.advance(0x100));
  r.kick(userd);
  userd.poke(0x44, at(0x50));
  CHECK(r.reserve(userd, time, 0x3fe - 0x120) == W::Ok);
  CHECK(r.free() == 0x3fe - 0x120);
}

void dma_wrap_waits() {
  std::vector<uint32_t> ring(0x400);
  FakeDriverTime time;
  // GET sits at the end of the skip area: PUT = 32 would look idle. The pending words are pushed out and the wrap waits for GET to move.
  {
    NvMemFifoDmaRing r(nvmftest::chip(0x40), view(ring), kOffset);
    CHECK(r.init());
    CHECK(r.advance(r.free()));
    RegisterModel userd("userd", kUserd);
    userd.poke(0x44, at(32));
    userd.define(0x40).on_write([&](uint64_t value) {
      if (value == at(0x3fe)) userd.poke(0x44, at(0x80));
    });
    CHECK(r.reserve(userd, time, 1) == W::Ok);
    CHECK(userd.writes_to(0x40) == (std::vector<uint64_t>{at(0x3fe), at(32)}));
    CHECK(ring[0x3fe] == 0x20000000u + kOffset);
    CHECK(r.current() == 32 && r.free() == 0x80 - 33);
  }
  // GET never leaves the skip area: timeout, and PUT is never set to 32 words.
  {
    NvMemFifoDmaRing r(nvmftest::chip(0x40), view(ring), kOffset);
    CHECK(r.init());
    CHECK(r.advance(r.free()));
    RegisterModel userd("userd", kUserd);
    userd.poke(0x44, at(32));
    CHECK(r.reserve(userd, time, 1) == W::Timeout);
    CHECK(userd.writes_to(0x40) == std::vector<uint64_t>{at(0x3fe)});
    CHECK(r.current() == 0x3fe);
  }
  // GET values in the skip area, outside the ring, or from a dead GPU are ignored: timeout.
  for (const uint32_t get : {at(5), kOffset - 0x100, at(0x500), 0xffffffffu}) {
    NvMemFifoDmaRing r(nvmftest::chip(0x40), view(ring), kOffset);
    CHECK(r.init());
    CHECK(r.advance(r.free()));
    RegisterModel userd("userd", kUserd);
    userd.poke(0x44, get);
    CHECK(r.reserve(userd, time, 1) == W::Timeout);
    CHECK(r.current() == 0x3fe);
  }
  {
    NvMemFifoDmaRing r(nvmftest::chip(0x40), view(ring), kOffset);
    CHECK(r.init());
    CHECK(r.advance(r.free()));
    RegisterModel userd("userd", kUserd);
    userd.set_dead(true);
    CHECK(r.reserve(userd, time, 1) == W::Timeout);
  }
}

void gpfifo() {
  std::vector<uint32_t> ring(16, 0xdeadbeef);
  CHECK(!NvMemFifoGpfifoRing(nvmftest::chip(0x40), view(ring), 8).init());   // DMA chip
  CHECK(!NvMemFifoGpfifoRing(nvmftest::chip(0xc0), view(ring), 6).init());   // not a power of two
  CHECK(!NvMemFifoGpfifoRing(nvmftest::chip(0xc0), view(ring), 1).init());
  CHECK(!NvMemFifoGpfifoRing(nvmftest::chip(0xc0), view(ring), 16).init());  // buffer too small

  const NvMemFifoChip gf100 = nvmftest::chip(0xc0);
  NvMemFifoGpfifoRing g(gf100, view(ring), 8);
  NvMemFifoGpEntry e;
  e.address = 0x12'3456'7000;
  e.length_words = 0x40;
  CHECK(g.push(e) == NvMemFifoGpError::NotGpfifo);   // not initialized
  CHECK(g.init());
  CHECK(g.free() == 7);                              // the last entry is never filled
  uint32_t w0 = 0, w1 = 0;
  CHECK(nvmf_encode_gp_entry(gf100, e, &w0, &w1) == NvMemFifoGpError::None);
  for (uint32_t i = 0; i < 7; ++i) CHECK(g.push(e) == NvMemFifoGpError::None);
  CHECK(ring[0] == w0 && ring[1] == w1 && ring[12] == w0 && ring[13] == w1);
  CHECK(ring[14] == 0xdeadbeef);
  CHECK(g.free() == 0 && g.push(e) == NvMemFifoGpError::BadLength);
  NvMemFifoGpEntry bad = e;
  bad.address = 0x1002;   // not 4-byte aligned
  RegisterModel userd("userd", kUserd);
  FakeDriverTime time;
  CHECK(g.kick(userd, nullptr, {}) == W::Ok);
  CHECK(userd.writes_to(0x8c) == std::vector<uint64_t>{7});
  CHECK(userd.read_count(0x8c) == 0);                // no read-back before Volta

  CHECK(g.reserve(userd, time, 8) == W::BadArgument);
  CHECK(g.reserve(userd, time, 0) == W::BadArgument);
  CHECK(g.reserve(userd, time, 1) == W::Timeout);    // GP_GET stays 0
  userd.poke(0x88, 9);                               // garbage: kept out
  CHECK(!g.update_get(userd) && g.get() == 0);
  time.at(1'000'000, [&] { userd.poke(0x88, 3); });
  CHECK(g.reserve(userd, time, 3) == W::Ok);
  CHECK(g.get() == 3 && g.free() == 3);
  CHECK(g.push(bad) != NvMemFifoGpError::None);      // the encoder's refusal passes through; nothing moves
  CHECK(g.current() == 7 && g.free() == 3);
  CHECK(g.push(e) == NvMemFifoGpError::None && g.current() == 0);   // wraps to entry 0
  CHECK(ring[14] == w0);
}

void doorbell() {
  std::vector<uint32_t> ring(16);
  const NvMemFifoChip tu102 = nvmftest::chip(0x162);
  NvMemFifoGpfifoRing g(tu102, view(ring), 8);
  CHECK(g.init());
  NvMemFifoGpEntry e;
  e.address = 0x2000;
  e.length_words = 4;
  CHECK(g.push(e) == NvMemFifoGpError::None);
  RegisterModel userd("userd", kUserd);
  RegisterModel usermode("usermode", 0x10000);
  CHECK(g.kick(userd, &usermode, {}) == W::Unsupported);   // no token
  const Optional<uint32_t> token = nvmf_doorbell_token(tu102, 2, 5);
  CHECK(token.has_value());
  CHECK(g.kick(userd, nullptr, token) == W::Unsupported);  // no USERMODE
  CHECK(userd.write_count() == 0 && usermode.write_count() == 0);
  CHECK(g.kick(userd, &usermode, token) == W::Ok);
  CHECK(userd.writes_to(0x8c) == std::vector<uint64_t>{1});
  CHECK(userd.read_count(0x8c) == 1);                       // read back before the doorbell
  CHECK(usermode.writes_to(0x90) == std::vector<uint64_t>{*token});

  // GV100: the document gives no token form, so a kick cannot ring the doorbell.
  const NvMemFifoChip gv100 = nvmftest::chip(0x140);
  NvMemFifoGpfifoRing v(gv100, view(ring), 8);
  CHECK(v.init());
  CHECK(!nvmf_doorbell_token(gv100, 0, 0).has_value());
  CHECK(v.kick(userd, &usermode, nvmf_doorbell_token(gv100, 0, 0)) == W::Unsupported);
}

void top_level_get_and_progress() {
  RegisterModel userd("userd", kUserd);
  userd.poke(0x58, 0x89abcdef);
  userd.poke(0x5c, 0x00000012);
  CHECK(!nvmf_top_level_get(userd).has_value());            // not valid
  userd.poke(0x5c, 0x80000012);
  const Optional<uint64_t> got = nvmf_top_level_get(userd);
  CHECK(got.has_value() && *got == 0x12'89ab'cdefull);
  userd.define(0x5c).script({0x80000012, 0x80000013});      // a carry between the reads
  CHECK(!nvmf_top_level_get(userd).has_value());
  userd.set_dead(true);
  // A dead GPU answers all-ones: valid bit set, the high word steady, so the value is all-ones in 40 bits; callers bound it by the ring.
  const Optional<uint64_t> dead = nvmf_top_level_get(userd);
  CHECK(dead.has_value() && *dead == 0xff'ffff'ffffull);

  const Optional<uint32_t> p = nvmf_progress_value(5, 0x123);
  CHECK(p.has_value() && *p == ((5u << 15) | 0x123));
  CHECK(nvmf_progress_gp_index(*p) == 5 && nvmf_progress_push_word(*p) == 0x123);
  CHECK(nvmf_progress_value(0x1ffff, 0x7fff).has_value());
  CHECK(!nvmf_progress_value(0x20000, 0).has_value());
  CHECK(!nvmf_progress_value(0, 0x8000).has_value());
}

}  // namespace

int main() {
  dma_init();
  dma_reserve();
  dma_wrap_waits();
  gpfifo();
  doorbell();
  top_level_get_and_progress();
  return nvmftest::report("NvMemFifoRingTest");
}
