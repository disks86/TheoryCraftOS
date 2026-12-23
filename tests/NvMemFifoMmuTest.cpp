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

// The MMU register side of the NvMemFifo unit against docs/Hardware/Nvidia/MemoryAndFifo.md 6.1, 6.2, 6.4 and 9.4: the GF100+
// instance-block PDB (every field, the 64 subcontexts), every TLB invalidate sequence with its exact writes and its 2000 ms timeout,
// the trigger fields per generation, the PRAMIN window with its save and restore, and the BAR flushes and bind waits.
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoMmu.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using A = NvMemFifoAperture;
using W = NvMemFifoWait;

namespace {

constexpr uint64_t kBar0 = 0x1000000;

uint32_t word(const std::vector<uint8_t>& memory, uint64_t offset) {
  uint32_t v = 0;
  if (!nvmf_load32(ConstByteView(memory.data(), memory.size()), offset, &v)) ++nvmftest::g_failed;
  return v;
}
ByteView view(std::vector<uint8_t>& memory) { return ByteView(memory.data(), memory.size()); }

void pdb() {
  NvMemFifoPdb p;
  p.address = 0x12'3456'7000ull;
  p.limit = 0xff'ffff'ffffull;
  CHECK(nvmf_pdb_word(nvmftest::chip(0xc0), p).value() == 0x34567000u);
  CHECK(!nvmf_pdb_word(nvmftest::chip(0x50), p).has_value());
  CHECK(!nvmf_pdb_word(nvmftest::chip(0x180), p).has_value());   // VER3: GSP-RM owns the instance blocks
  p.aperture = A::SystemCoherent;
  p.volatile_ = true;
  CHECK(nvmf_pdb_word(nvmftest::chip(0xe4), p).value() == (0x34567000u | 2 | 4));
  p.big_page_64k = true;
  CHECK(!nvmf_pdb_word(nvmftest::chip(0xe4), p).has_value());    // GM200+ only
  CHECK(nvmf_pdb_word(nvmftest::chip(0x120), p).value() == (0x34567000u | 2 | 4 | 0x800));
  p.fault_replay_tex = p.fault_replay_gcc = true;
  CHECK(!nvmf_pdb_word(nvmftest::chip(0x120), p).has_value());   // GP100+ only
  CHECK(nvmf_pdb_word(nvmftest::chip(0x130), p).value() == (0x34567000u | 2 | 4 | 0x10 | 0x20 | 0x400 | 0x800));
  p = NvMemFifoPdb{};
  p.address = 0x1000;
  p.aperture = A::Peer;
  CHECK(!nvmf_pdb_word(nvmftest::chip(0xc0), p).has_value());
  p.aperture = A::SystemNonCoherent;
  CHECK(nvmf_pdb_word(nvmftest::chip(0xc0), p).value() == 0x1003);
  p.address = 0x1800;
  CHECK(!nvmf_pdb_word(nvmftest::chip(0xc0), p).has_value());
  p.address = 0x1000;
  p.aperture = A::Vram;
  CHECK(!nvmf_pdb_word(nvmftest::chip(0xea), p).has_value());    // Tegra: no VRAM
}

void bind() {
  std::vector<uint8_t> block(0x1000, 0xee);
  NvMemFifoPdb p;
  p.address = 0x12'3456'7000ull;
  p.limit = 0xff'ffff'ffffull;
  CHECK(nvmf_bind_instance_pdb(nvmftest::chip(0xe4), view(block), p));
  CHECK(word(block, 0x200) == 0x34567000 && word(block, 0x204) == 0x12 && word(block, 0x208) == 0xffffffff && word(block, 0x20c) == 0xff);
  CHECK(word(block, 0x21c) == 0xeeeeeeee && word(block, 0x298) == 0xeeeeeeee);   // no subcontexts before GV100
  p.subcontext_mask = 3;
  CHECK(!nvmf_bind_instance_pdb(nvmftest::chip(0xe4), view(block), p));

  // GV100: subcontext 0 and 63 valid; the others TARGET 1 ("invalid") in both words.
  std::fill(block.begin(), block.end(), 0xee);
  p.subcontext_mask = 1 | (1ull << 63);
  CHECK(nvmf_bind_instance_pdb(nvmftest::chip(0x140), view(block), p));
  const uint32_t lo = 0x34567000u | 0x400;
  CHECK(word(block, 0x200) == lo && word(block, 0x21c) == 0 && word(block, 0x298) == 1 && word(block, 0x29c) == 0x80000000u);
  for (uint32_t i = 0; i < 64; ++i) {
    const bool valid = i == 0 || i == 63;
    CHECK(word(block, 0x2a0 + 0x10 * i) == (valid ? lo : 1u) && word(block, 0x2a4 + 0x10 * i) == (valid ? 0x12u : 1u) &&
          word(block, 0x2a8 + 0x10 * i) == 0);
    CHECK(word(block, 0x2ac + 0x10 * i) == 0xeeeeeeee);
  }
  CHECK(nvmf_unbind_instance_pdb(view(block)) && word(block, 0x200) == 0 && word(block, 0x208) == 0 && word(block, 0x204) == 0x12);
  std::vector<uint8_t> small(0xfff, 0);
  CHECK(!nvmf_bind_instance_pdb(nvmftest::chip(0x140), view(small), p));
  CHECK(small == std::vector<uint8_t>(0xfff, 0));
  std::vector<uint8_t> tiny(0x200, 0);
  CHECK(!nvmf_unbind_instance_pdb(view(tiny)));
}

void nv50_tlb() {
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  bar0.define(0x100c80).self_clearing(1, 2);
  CHECK(nvmf_nv50_tlb_flush(nvmftest::chip(0x50), bar0, time, kNvmfNv50TlbBar) == W::Ok);
  CHECK(nvmf_nv50_tlb_flush(nvmftest::chip(0xac), bar0, time, kNvmfNv50TlbCe) == W::Ok);
  CHECK(bar0.wrote_exactly({{0x100c80, 0x60001}, {0x100c80, 0xd0001}}));
  CHECK(nvmf_nv50_tlb_flush(nvmftest::chip(0xc0), bar0, time, 0) == W::Unsupported);
  CHECK(nvmf_nv50_tlb_flush(nvmftest::chip(0x50), bar0, time, 0x10) == W::BadArgument);
  RegisterModel stuck("bar0", kBar0);
  FakeDriverTime t2;
  CHECK(nvmf_nv50_tlb_flush(nvmftest::chip(0x84), stuck, t2, 0) == W::Timeout);
  CHECK(t2.total_delay_us() >= 2'000'000 && t2.total_delay_us() < 2'100'000);
}

void invalidate_fields() {
  // nouveau's types decode to the documented fields and encode back.
  const uint32_t types[] = {1, 5, 7, 0x0b, 0x1b | (1u << 20) | (3u << 15) | (5u << 9)};
  for (uint32_t t : types) {
    const NvMemFifoInvalidate r = nvmf_invalidate_from_type(t);
    CHECK(nvmf_invalidate_type(nvmftest::chip(0x164), r).value() == t);
  }
  NvMemFifoInvalidate r = nvmf_invalidate_from_type(0x0b);
  CHECK(r.all_va && r.all_pdb && !r.hub_only && r.replay == NvMemFifoReplay::Start);
  CHECK(!nvmf_invalidate_type(nvmftest::chip(0x120), r).has_value());   // REPLAY is GP100+
  CHECK(nvmf_invalidate_type(nvmftest::chip(0x130), r).value() == 0x0b);
  CHECK(nvmf_invalidate_type(nvmftest::chip(0xc0), nvmf_invalidate_from_type(7)).value() == 7);
  r = NvMemFifoInvalidate{};
  r.use_pasid = true;
  CHECK(!nvmf_invalidate_type(nvmftest::chip(0x140), r).has_value() && nvmf_invalidate_type(nvmftest::chip(0x162), r).value() == (1u | (1u << 21)));
  r = NvMemFifoInvalidate{};
  r.cache_level = 7;
  r.ack = 2;
  r.sys_membar = true;
  CHECK(nvmf_invalidate_type(nvmftest::chip(0x140), r).value() == (1u | (1u << 6) | (2u << 7) | (7u << 24)));
  r.ack = 3;
  CHECK(!nvmf_invalidate_type(nvmftest::chip(0x140), r).has_value());
  r.ack = 0;
  r.cancel_client = 0x40;
  CHECK(!nvmf_invalidate_type(nvmftest::chip(0x140), r).has_value());
  r.cancel_client = 0;
  r.replay = static_cast<NvMemFifoReplay>(6);
  CHECK(!nvmf_invalidate_type(nvmftest::chip(0x140), r).has_value());
  CHECK(!nvmf_invalidate_type(nvmftest::chip(0x50), NvMemFifoInvalidate{}).has_value());
  CHECK(nvmf_wait_name(W::Timeout)[0] == 't');
}

void invalidate_gf100() {
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  bar0.poke(0x100c80, 0x00208000);   // space 32, queue empty
  NvMemFifoInvalidate one = nvmf_invalidate_from_type(1);
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0xe4), bar0, time, A::Vram, 0x12'3456'7000ull, one) == W::Ok);
  CHECK(bar0.wrote_exactly({{0x100cb8, static_cast<uint32_t>(((0x12'3456'7000ull >> 12) << 4))}, {0x100cbc, 0x80000001}}));
  bar0.clear_log();
  // GP100+: the high word too; the system coherent aperture is 2.
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x134), bar0, time, A::SystemCoherent, 0x123'4567'8000ull, one) == W::Ok);
  const uint64_t v = ((0x123'4567'8000ull >> 12) << 4) | 2;
  CHECK(bar0.wrote_exactly({{0x100cb8, static_cast<uint32_t>(v)}, {0x100cec, static_cast<uint32_t>(v >> 32)}, {0x100cbc, 0x80000001}}));
  bar0.clear_log();
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x140), bar0, time, A::Vram, 0, nvmf_invalidate_from_type(7)) == W::Ok);   // every PDB
  CHECK(bar0.wrote_exactly({{0x100cbc, 0x80000007}}));
  bar0.clear_log();
  NvMemFifoInvalidate targeted;
  targeted.all_va = false;
  targeted.va = 0x12'3456'7000ull | (0x5ull << 40);
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x140), bar0, time, A::Vram, 0x1000, targeted) == W::Ok);
  CHECK(bar0.wrote_exactly({{0x100cb8, 0x10}, {0x100cec, 0}, {0x100cb4, static_cast<uint32_t>(0x1234567ull << 4)}, {0x100ce8, 0x5},
                            {0x100cbc, 0x80000000}}));
  bar0.clear_log();
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0xe4), bar0, time, A::Peer, 0x1000, one) == W::BadArgument);
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0xe4), bar0, time, A::Vram, 0x1800, one) == W::BadArgument);
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x50), bar0, time, A::Vram, 0x1000, one) == W::Unsupported);
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x180), bar0, time, A::Vram, 0x1000, one) == W::Unsupported);   // GSP-RM only
  CHECK(bar0.write_count() == 0);

  {
    RegisterModel full("bar0", kBar0);   // no queue space: nothing is written
    FakeDriverTime t;
    full.poke(0x100c80, 0x00008000);
    CHECK(nvmf_tlb_invalidate(nvmftest::chip(0xe4), full, t, A::Vram, 0x1000, one) == W::Timeout);
    CHECK(full.write_count() == 0 && t.total_delay_us() >= 2'000'000);
  }
  {
    RegisterModel busy("bar0", kBar0);   // never empties
    FakeDriverTime t;
    busy.poke(0x100c80, 0x00200000);
    CHECK(nvmf_tlb_invalidate(nvmftest::chip(0xe4), busy, t, A::Vram, 0x1000, one) == W::Timeout);
    CHECK(busy.write_count() == 2 && t.total_delay_us() >= 2'000'000);
  }
}

void invalidate_tu102() {
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  bar0.define(0xb830b0).self_clearing(0x80000000u, 1);
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x164), bar0, time, A::Vram, 0x23'4567'8000ull, nvmf_invalidate_from_type(1)) == W::Ok);
  CHECK(bar0.wrote_exactly({{0xb830a0, 0x23456780}, {0xb830a4, 0}, {0xb830b0, 0x80000001}}));
  bar0.clear_log();
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x172), bar0, time, A::SystemNonCoherent, 0x123'4567'8000ull, nvmf_invalidate_from_type(7)) == W::Ok);
  CHECK(bar0.wrote_exactly({{0xb830b0, 0x80000007}}));
  bar0.clear_log();
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x172), bar0, time, A::SystemCoherent, 0x123'4567'8000ull, nvmf_invalidate_from_type(5)) == W::Ok);
  CHECK(bar0.wrote_exactly({{0xb830a0, 0x23456782}, {0xb830a4, 0x1}, {0xb830b0, 0x80000005}}));
  NvMemFifoInvalidate targeted;
  targeted.all_va = false;
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x164), bar0, time, A::Vram, 0x1000, targeted) == W::BadArgument);
  RegisterModel stuck("bar0", kBar0);
  FakeDriverTime t;
  stuck.define(0xb830b0).on_write([&](uint64_t value) { stuck.poke(0xb830b0, static_cast<uint32_t>(value)); });
  CHECK(nvmf_tlb_invalidate(nvmftest::chip(0x164), stuck, t, A::Vram, 0x1000, nvmf_invalidate_from_type(1)) == W::Timeout);
  CHECK(t.total_delay_us() >= 2'000'000);
}

void pramin() {
  {
    RegisterModel bar0("bar0", kBar0);   // NV04-NV4x: direct, VRAM only, below 1 MiB
    NvMemFifoPramin p(nvmftest::chip(0x40), bar0);
    bar0.poke(0x710000, 0xabcd);
    uint32_t v = 0;
    CHECK(p.read32(A::Vram, 0x10000, &v) && v == 0xabcd);
    CHECK(p.write32(A::Vram, 0xffffc, 7) && bar0.read32(0x7ffffc) == 7);
    CHECK(!p.read32(A::Vram, 0x100000, &v) && !p.read32(A::SystemCoherent, 0, &v) && !p.write32(A::Vram, 2, 0));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // NV50-AD10x: the window moves to the 1 MiB holding the address, then goes back
    bar0.poke(0x001700, 0x00000030);
    {
      NvMemFifoPramin p(nvmftest::chip(0x50), bar0);
      CHECK(p.write32(A::Vram, 0x12'3456'7890ull, 0x55));
      CHECK(p.write32(A::Vram, 0x12'345f'fffcull, 0x66));   // the same window: no second move
      uint32_t v = 0;
      CHECK(p.read32(A::SystemNonCoherent, 0x100004, &v));
      CHECK(!p.read32(A::Peer, 0, &v) && !p.read32(A::Vram, 1ull << 40, &v));
    }
    CHECK(bar0.wrote_exactly({{0x001700, 0x123450},
                              {0x767890, 0x55},
                              {0x7ffffc, 0x66},
                              {0x001700, 0x03000010},
                              {0x001700, 0x30}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GH100+: 0x10fd40, VRAM only
    NvMemFifoPramin p(nvmftest::chip(0x180), bar0);
    CHECK(p.write32(A::Vram, 0x4'0010'0000ull, 1));
    uint32_t v = 0;
    CHECK(!p.read32(A::SystemCoherent, 0, &v));
    p.restore();
    p.restore();
    CHECK(bar0.wrote_exactly({{0x10fd40, 0x40010}, {0x700000, 1}, {0x10fd40, 0}}));
  }
  RegisterModel bar0("bar0", kBar0);
  NvMemFifoPramin unknown(NvMemFifoChip{}, bar0);
  uint32_t v = 0;
  CHECK(!unknown.read32(A::Vram, 0, &v));
}

void bar_flush() {
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(0x00330c).self_clearing(2, 2);
    bar0.define(0x070000).self_clearing(2, 2);
    CHECK(nvmf_bar_flush(nvmftest::chip(0x50), bar0, time) == W::Ok);
    CHECK(nvmf_bar_flush(nvmftest::chip(0x84), bar0, time) == W::Ok);
    CHECK(nvmf_bar_flush(nvmftest::chip(0x194), bar0, time) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x00330c, 1}, {0x070000, 1}, {0x070000, 1}}));
    CHECK(nvmf_bar_flush(nvmftest::chip(0x40), bar0, time) == W::Unsupported);
  }
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.define(0x070000).on_write([&](uint64_t) { bar0.poke(0x070000, 3); });
    CHECK(nvmf_bar_flush(nvmftest::chip(0xa3), bar0, time) == W::Timeout && time.total_delay_us() >= 2'000'000);
  }
  {
    // GH100+: token 100 started; completed passes it (the difference wraps past 140), or the XAL goes idle.
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    bar0.poke(0x10f800, 100);
    int reads = 0;
    bar0.define(0x10f804).on_read([&](uint64_t) -> uint64_t { return ++reads < 3 ? 0x80000000u | 50 : 0x80000000u | 101; });
    CHECK(nvmf_bar_flush(nvmftest::chip(0x180), bar0, time) == W::Ok && reads == 3);
    CHECK(bar0.write_count() == 0);
    reads = 0;
    bar0.define(0x10f804).on_read([&](uint64_t) -> uint64_t { return ++reads < 2 ? 0x80000000u : 0; });
    CHECK(nvmf_bar_flush(nvmftest::chip(0x1a2), bar0, time) == W::Ok && reads == 2);
    bar0.define(0x10f804).on_read([](uint64_t) -> uint64_t { return 0x80000000u | 99; });
    FakeDriverTime t;
    CHECK(nvmf_bar_flush(nvmftest::chip(0x180), bar0, t) == W::Timeout && t.total_delay_us() >= 2'000'000);
    bar0.poke(0x10f800, 0x80000005);   // bit 31 of the token register is not part of the token
    bar0.define(0x10f804).on_read([](uint64_t) -> uint64_t { return 0x80000000u | 0x7ffffff0; });
    FakeDriverTime t2;
    CHECK(nvmf_bar_flush(nvmftest::chip(0x180), bar0, t2) == W::Timeout);
    bar0.define(0x10f804).on_read([](uint64_t) -> uint64_t { return 0x80000000u | 6; });
    CHECK(nvmf_bar_flush(nvmftest::chip(0x180), bar0, t2) == W::Ok);
  }
}

void bind_wait() {
  {
    RegisterModel bar0("bar0", kBar0);   // GF100-GK2xx: two flushes
    FakeDriverTime time;
    bar0.define(0x070000).self_clearing(2, 1);
    CHECK(nvmf_bar_bind_wait(nvmftest::chip(0xe4), bar0, time, 1) == W::Ok);
    CHECK(bar0.wrote_exactly({{0x070000, 1}, {0x070000, 1}}));
  }
  {
    RegisterModel bar0("bar0", kBar0);   // GM107+: the status bits of the BAR asked for
    FakeDriverTime time;
    bar0.poke(0x001710, 0xc);
    CHECK(nvmf_bar_bind_wait(nvmftest::chip(0x117), bar0, time, 1) == W::Ok && time.total_delay_us() == 0);
    CHECK(nvmf_bar_bind_wait(nvmftest::chip(0x117), bar0, time, 2) == W::Timeout && time.total_delay_us() >= 2'000'000);
    bar0.poke(0xb80f50, 0x3);
    CHECK(nvmf_bar_bind_wait(nvmftest::chip(0x164), bar0, time, 2) == W::Ok);
    CHECK(nvmf_bar_bind_wait(nvmftest::chip(0x164), bar0, time, 3) == W::BadArgument);
    CHECK(nvmf_bar_bind_wait(nvmftest::chip(0xa3), bar0, time, 1) == W::Unsupported);
    CHECK(nvmf_bar_bind_wait(nvmftest::chip(0x180), bar0, time, 1) == W::Unsupported);
    CHECK(bar0.write_count() == 0);
  }
}

}  // namespace

int main() {
  pdb();
  bind();
  nv50_tlb();
  invalidate_fields();
  invalidate_gf100();
  invalidate_tu102();
  pramin();
  bar_flush();
  bind_wait();
  return nvmftest::report("NvMemFifoMmuTest");
}
