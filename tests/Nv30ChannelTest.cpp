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

// The kernel channel of the Nv30 unit (docs/Hardware/Nvidia/NV30NV40.md sections 10, 11 and 17): the objects and RAMHT entries it makes,
// the RAMFC start, the OBJECT binds of subchannels 1, 2 and 4, the method header forms, CALL, PUT after a write barrier, the ring wrap
// through a JUMP with Curie's CGET, the reference-counter fence with its wrap-safe comparison and its timeout, the M2MF copy sequence with
// the 2047-line split, and every refusal with nothing left behind.
//
// The GPU side is modelled by the register model: GET (CGET on Curie) is a hook that reads back the last PUT, i.e. a fetcher that consumes
// everything at once; REF is poked by the test.
#include <algorithm>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNv30Check.hpp"
#include "FakeNv30Vram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Channel.hpp"

using namespace hardware::nv_nv30;
namespace mf = hardware::nv_memfifo;

namespace {

constexpr uint64_t kVram = 64ull << 20;
constexpr uint64_t kPushVram = 0x100000;

struct Board {
  explicit Board(uint8_t chipset, bool with_gart = true, bool pcie = false)
      : chip(nv30test::chip(chipset)), vram(kVram, chip.ramin_reversal_unit), instmem(arena), gart(arena), push(kNv30PushWords, 0xdeadbeef) {
    bar0.hook = &vram;
    bar0.registers.define(0x002100).write_one_to_clear();
    bar0.registers.define(0x100810).on_read([](uint64_t) { return uint64_t{0x20}; });   // NV41 GART flush done
    Nv30InstmemConfig config;
    config.vram_bytes = kVram;
    config.pbus_units = 0x0300;
    CHECK(instmem.initialize(chip, bar0, config) == Nv30Status::Ok);
    CHECK(objects.initialize(chip, instmem) == Nv30Status::Ok);
    CHECK(fifo.initialize(chip, bar0, instmem, objects) == Nv30Status::Ok);
    if (with_gart) CHECK(gart.initialize(chip, instmem, bar0, time, pcie) == Nv30Status::Ok);
    bar0.registers.clear_log();
  }
  Nv30ChannelSetup setup(uint32_t channel) {
    Nv30ChannelSetup s;
    s.chip = &chip;
    s.bar0 = &bar0;
    s.time = &time;
    s.fifo = &fifo;
    s.objects = &objects;
    s.software = &software;
    s.gart = &gart;
    s.channel = channel;
    s.push = ArrayView<uint32_t>(push.data(), push.size());
    s.push_offset = kPushVram;
    s.vram_bytes = kVram;
    return s;
  }
  uint32_t userd(uint32_t channel) const { return fifo.userd(channel).value(); }
  // A fetcher that has consumed everything up to PUT: GET (or CGET) reads back PUT.
  void consume_all(uint32_t channel) {
    const uint32_t base = userd(channel);
    const uint32_t get = chip.curie ? base + 0x54 : base + 0x44;
    bar0.registers.define(get).on_read([this, base](uint64_t) { return bar0.registers.peek(base + 0x40); });
  }
  uint32_t put(uint32_t channel) { return static_cast<uint32_t>(bar0.registers.peek(userd(channel) + 0x40)); }

  Nv30Chip chip;
  drivertest::DmaArena arena;
  nv30test::Bar0Model bar0;
  nv30test::Nv30VramModel vram;
  drivertest::FakeDriverTime time;
  Nv30Instmem instmem;
  Nv30Objects objects;
  Nv30Fifo fifo;
  Nv30Gart gart;
  Nv30SoftwareObjects software;
  std::vector<uint32_t> push;
};

constexpr uint32_t inc(uint32_t subc, uint32_t method, uint32_t count) { return count << 18 | subc << 13 | method; }

void open_rankine() {
  Board b(0x34);
  Nv30KernelChannel ch;
  CHECK(ch.open(b.setup(3)) == Nv30Status::Ok);
  CHECK(ch.is_open() && ch.channel() == 3 && ch.has_gart());
  // The VRAM DMA object over all of VRAM (class 0x3d | 0x3000, limit VRAM - 1), the push buffer's object too.
  const uint32_t vram = ch.vram_object();
  CHECK(b.vram.instance(vram) == 0x303du && b.vram.instance(vram + 4) == kVram - 1);
  // RAMFC: PUT = GET = the ring start, DMA_INSTANCE = the VRAM object.
  const uint32_t e = 0x18000 + 3 * 64;
  CHECK(b.vram.instance(e + 0x00) == kPushVram && b.vram.instance(e + 0x04) == kPushVram);
  CHECK(b.vram.instance(e + 0x0c) == (vram >> 4));
  CHECK((b.bar0.registers.peek(0x002504) & (1u << 3)) != 0);
  // RAMHT: VRAM, GART (the NV04 table object itself), M2MF, blit 0x5f, software (dummy instance).
  CHECK(b.objects.lookup(3, kNv30HandleVram).has_value());
  CHECK(b.objects.lookup(3, kNv30HandleGart).has_value());
  CHECK(b.objects.lookup(3, kNv30HandleM2mf).has_value());
  CHECK(b.objects.lookup(3, kNv30HandleBlit).has_value());
  CHECK(b.objects.lookup(3, kNv30HandleSoftware).has_value());
  // The skip area is NOPs, then OBJECT on subchannels 1, 2, 4 and PUT after them.
  for (uint32_t i = 0; i < 32; ++i) CHECK(b.push[i] == 0);
  CHECK(b.push[32] == inc(1, 0, 1) && b.push[33] == kNv30HandleSoftware);
  CHECK(b.push[34] == inc(2, 0, 1) && b.push[35] == kNv30HandleBlit);
  CHECK(b.push[36] == inc(4, 0, 1) && b.push[37] == kNv30HandleM2mf);
  CHECK(b.put(3) == kPushVram + 38 * 4);
  CHECK(b.userd(3) == 0x830000);
  // The software object answers its bind (subchannel 1) from the interrupt half.
  CHECK(b.software.bind_object(3, 1, kNv30HandleSoftware));

  ch.close();
  CHECK(!ch.is_open());
  CHECK(!b.objects.lookup(3, kNv30HandleVram).has_value() && !b.objects.lookup(3, kNv30HandleSoftware).has_value());
  CHECK(b.vram.instance(e + 0x0c) == 0);                       // the RAMFC entry is freed
  CHECK((b.bar0.registers.peek(0x002504) & (1u << 3)) == 0);
  CHECK(!b.software.bind_object(3, 1, kNv30HandleSoftware));
  ch.close();   // nothing happens twice
  // The heap space comes back: a second open places the VRAM object where the first was.
  CHECK(ch.open(b.setup(3)) == Nv30Status::Ok);
  CHECK(ch.vram_object() == vram);
  ch.close();
}

void methods_and_call() {
  Board b(0x30);
  b.consume_all(1);
  Nv30KernelChannel ch;
  CHECK(ch.open(b.setup(1)) == Nv30Status::Ok);
  const uint32_t two[] = {0x11, 0x22};
  CHECK(ch.method(7, 0x1ffc, ArrayView<const uint32_t>(two)) == Nv30Status::Ok);
  CHECK(b.push[38] == (2u << 18 | 7u << 13 | 0x1ffc) && b.push[39] == 0x11 && b.push[40] == 0x22);
  CHECK(ch.method_repeat(5, 0x400, ArrayView<const uint32_t>(two)) == Nv30Status::Ok);
  CHECK(b.push[41] == (0x40000000u | 2u << 18 | 5u << 13 | 0x400));
  // CALL a user buffer at VRAM 0x200000 (offset | 2), then a NOP.
  CHECK(ch.call(0x200000, 0x40) == Nv30Status::Ok);
  CHECK(b.push[44] == (0x200000u | 2) && b.push[45] == 0);
  // Nothing is submitted before kick; then PUT is the next word.
  CHECK(b.put(1) == kPushVram + 38 * 4);
  ch.kick();
  CHECK(b.put(1) == kPushVram + 46 * 4);
  // Refusals write nothing.
  const uint32_t one[] = {1};
  std::vector<uint32_t> many(2048, 0);
  CHECK(ch.method(8, 0x100, ArrayView<const uint32_t>(one)) == Nv30Status::BadArgument);
  CHECK(ch.method(0, 0x2000, ArrayView<const uint32_t>(one)) == Nv30Status::BadArgument);
  CHECK(ch.method(0, 0x102, ArrayView<const uint32_t>(one)) == Nv30Status::BadArgument);
  CHECK(ch.method(0, 0x100, ArrayView<const uint32_t>()) == Nv30Status::BadArgument);
  CHECK(ch.method(0, 0x100, ArrayView<const uint32_t>(many.data(), many.size())) == Nv30Status::BadArgument);
  CHECK(ch.method_repeat(8, 0x100, ArrayView<const uint32_t>(one)) == Nv30Status::BadArgument);
  CHECK(ch.call(0x200002, 0x40) == Nv30Status::BadArgument);
  CHECK(ch.call(0x200000, 0) == Nv30Status::BadArgument);
  CHECK(ch.call(kVram - 0x20, 0x40) == Nv30Status::BadArgument);
  CHECK(ch.call(kVram + 4, 4) == Nv30Status::BadArgument);
  CHECK(b.push[46] == 0xdeadbeef);
  // The largest method fits: 2047 words.
  CHECK(ch.method(0, 0x100, ArrayView<const uint32_t>(many.data(), 2047)) == Nv30Status::Ok);
  ch.close();
  CHECK(ch.method(0, 0x100, ArrayView<const uint32_t>(one)) == Nv30Status::BadArgument);   // closed
  ch.kick();
}

void ring_wrap_curie() {
  Board b(0x4b);
  b.consume_all(6);
  const uint32_t base = b.userd(6);
  CHECK(base == 0xc06000);
  b.bar0.registers.poke(base + 0x44, 0x7ffffff0);   // GET inside a subroutine: must not be used on Curie
  Nv30KernelChannel ch;
  Nv30ChannelSetup s = b.setup(6);
  s.write_combined = true;
  CHECK(ch.open(s) == Nv30Status::Ok);
  std::vector<uint32_t> data(2047);
  for (uint32_t i = 0; i < 2047; ++i) data[i] = i;
  // 38 + 7 * 2048 = 14374; the eighth method does not fit before word 16382 and wraps.
  for (int i = 0; i < 7; ++i) CHECK(ch.method(0, 0x100, ArrayView<const uint32_t>(data.data(), data.size())) == Nv30Status::Ok);
  CHECK(ch.method(0, 0x100, ArrayView<const uint32_t>(data.data(), data.size())) == Nv30Status::Ok);
  CHECK(b.push[14374] == (0x20000000u | kPushVram));        // JUMP to the ring start
  CHECK(b.push[32] == inc(0, 0x100, 2047) && b.push[33] == 0);   // continued after the skip area
  ch.kick();
  CHECK(b.put(6) == kPushVram + (32 + 2048) * 4);
  ch.close();
}

void ring_timeout() {
  Board b(0x31);
  Nv30KernelChannel ch;
  CHECK(ch.open(b.setup(2)) == Nv30Status::Ok);
  // GET stays 0 (outside the ring proper): the ring never drains.
  std::vector<uint32_t> data(2047, 0);
  Nv30Status last = Nv30Status::Ok;
  for (int i = 0; i < 9 && last == Nv30Status::Ok; ++i) last = ch.method(0, 0x100, ArrayView<const uint32_t>(data.data(), data.size()));
  CHECK(last == Nv30Status::Timeout);
  CHECK(b.time.now_us() >= 2'000'000);
  ch.close();
}

void fences() {
  Board b(0x35);
  Nv30KernelChannel ch;
  CHECK(ch.open(b.setup(4)) == Nv30Status::Ok);
  uint32_t seq = 0;
  CHECK(ch.fence(&seq) == Nv30Status::Ok && seq == 1 && ch.last_sequence() == 1);
  CHECK(b.push[38] == inc(0, 0x50, 1) && b.push[39] == 1);
  CHECK(b.put(4) == kPushVram + 40 * 4);
  const uint32_t ref = b.userd(4) + 0x48;
  CHECK(!ch.fence_done(1));
  b.bar0.registers.poke(ref, 1);
  CHECK(ch.fence_done(1) && ch.wait(1) == Nv30Status::Ok);
  CHECK(ch.fence(&seq) == Nv30Status::Ok && seq == 2);
  CHECK(!ch.fence_done(2));
  // Timeout after the given time.
  const uint64_t before = b.time.now_us();
  CHECK(ch.wait(2, 5000) == Nv30Status::Timeout);
  CHECK(b.time.now_us() - before >= 5000);
  // Wrap-safe: a reference just past 2^32 has reached a sequence just below it; one 2^31 behind has not.
  b.bar0.registers.poke(ref, 3);
  CHECK(ch.fence_done(0xfffffffeu));
  b.bar0.registers.poke(ref, 0x80000002u);   // 2^31 ahead counts as behind
  CHECK(!ch.fence_done(2));
  // The device fell off the bus.
  b.bar0.registers.poke(ref, 0);
  b.bar0.set_dead(true);
  CHECK(ch.wait(2) == Nv30Status::NoDevice);
  b.bar0.set_dead(false);
  ch.close();
  CHECK(!ch.fence_done(1));
  CHECK(ch.wait(1) == Nv30Status::BadArgument);
}

void m2mf_copy() {
  Board b(0x40);
  b.consume_all(0);
  Nv30KernelChannel ch;
  CHECK(ch.open(b.setup(0)) == Nv30Status::Ok);
  Nv30Copy c;
  c.src_handle = kNv30HandleGart;
  c.dst_handle = kNv30HandleVram;
  c.src_offset = 0x1000;
  c.dst_offset = 0x800000;
  c.src_pitch = 256;
  c.dst_pitch = 512;
  c.line_bytes = 256;
  c.lines = 5000;
  CHECK(ch.copy(c) == Nv30Status::Ok);
  uint32_t at = 38;
  CHECK(b.push[at] == inc(4, 0x184, 2) && b.push[at + 1] == kNv30HandleGart && b.push[at + 2] == kNv30HandleVram);
  at += 3;
  const uint32_t chunks[3] = {2047, 2047, 906};
  uint32_t src = 0x1000, dst = 0x800000;
  for (uint32_t lines : chunks) {
    CHECK(b.push[at] == inc(4, 0x30c, 8));
    CHECK(b.push[at + 1] == src && b.push[at + 2] == dst && b.push[at + 3] == 256 && b.push[at + 4] == 512);
    CHECK(b.push[at + 5] == 256 && b.push[at + 6] == lines && b.push[at + 7] == 0x101 && b.push[at + 8] == 0);
    CHECK(b.push[at + 9] == inc(4, 0x100, 1) && b.push[at + 10] == 0);
    CHECK(b.push[at + 11] == inc(4, 0x310, 1) && b.push[at + 12] == 0);
    at += 13;
    src += 256 * lines;
    dst += 512 * lines;
  }
  // A negative pitch walks upwards; the last line must not fall below offset 0.
  Nv30Copy up;
  up.src_offset = 0x10000;
  up.src_pitch = -0x100;
  up.dst_offset = 0;
  up.dst_pitch = 0x100;
  up.line_bytes = 0x100;
  up.lines = 0x101;
  CHECK(ch.copy(up) == Nv30Status::Ok);
  CHECK(b.push[at + 3 + 3] == 0xffffff00u);   // PITCH_IN as a signed word
  up.lines = 0x102;
  CHECK(ch.copy(up) == Nv30Status::BadArgument);
  // The end of the 32-bit range.
  Nv30Copy end;
  end.src_offset = 0xffffff00u;
  end.line_bytes = 0x100;
  end.lines = 1;
  CHECK(ch.copy(end) == Nv30Status::Ok);
  end.line_bytes = 0x101;
  CHECK(ch.copy(end) == Nv30Status::BadArgument);
  end.line_bytes = 0;
  CHECK(ch.copy(end) == Nv30Status::BadArgument);
  end.line_bytes = 4;
  end.lines = 0;
  CHECK(ch.copy(end) == Nv30Status::BadArgument);
  end.lines = 2;
  end.dst_offset = 0xfffffff0u;
  end.dst_pitch = 0x10;
  CHECK(ch.copy(end) == Nv30Status::BadArgument);
  ch.close();
}

void gart_nv41_owned() {
  Board b(0x43, true, true);
  CHECK(b.gart.kind() == Nv30GartKind::Nv41);
  Nv30KernelChannel ch;
  CHECK(ch.open(b.setup(9)) == Nv30Status::Ok);
  const Optional<uint32_t> gart = b.objects.lookup(9, kNv30HandleGart);
  CHECK(gart.has_value());
  ch.close();
  CHECK(!b.objects.lookup(9, kNv30HandleGart).has_value());
  // Without a GART the channel has no GART object.
  Board n(0x43, false);
  CHECK(ch.open(n.setup(9)) == Nv30Status::Ok);
  CHECK(!ch.has_gart() && !n.objects.lookup(9, kNv30HandleGart).has_value());
  ch.close();
}

void refusals() {
  Board b(0x36);
  Nv30KernelChannel ch;
  CHECK(ch.open(b.setup(31)) == Nv30Status::BadArgument);   // the "no channel" id
  Nv30ChannelSetup s = b.setup(2);
  s.push = s.push.first(kNv30PushWords - 1);
  CHECK(ch.open(s) == Nv30Status::BadArgument);
  s = b.setup(2);
  s.push_offset = kVram - kNv30PushBytes + 4;
  CHECK(ch.open(s) == Nv30Status::BadArgument);
  s.push_offset = 0x20000000;   // above the JUMP's reach
  s.vram_bytes = 1ull << 30;
  CHECK(ch.open(s) == Nv30Status::BadArgument);
  s = b.setup(2);
  s.push_offset = 2;
  CHECK(ch.open(s) == Nv30Status::BadArgument);
  s = b.setup(2);
  s.fifo = nullptr;
  CHECK(ch.open(s) == Nv30Status::BadArgument);
  Nv30Fifo idle;
  s = b.setup(2);
  s.fifo = &idle;
  CHECK(ch.open(s) == Nv30Status::BadArgument);   // PFIFO not initialized
  CHECK(!ch.is_open());
  // A handle that the channel already uses: refused, the other entries and objects undone, the existing entry kept, the channel not
  // started.
  CHECK(b.objects.bind(2, kNv30HandleBlit, Nv30Engine::Software, {}) == mf::NvMemFifoRamhtStatus::Ok);
  CHECK(ch.open(b.setup(2)) == Nv30Status::Busy);
  CHECK(!b.objects.lookup(2, kNv30HandleVram).has_value() && !b.objects.lookup(2, kNv30HandleM2mf).has_value());
  CHECK(b.objects.lookup(2, kNv30HandleBlit).has_value());
  CHECK((b.bar0.registers.peek(0x002504) & (1u << 2)) == 0);
  CHECK(!b.software.bind_object(2, 1, kNv30HandleSoftware));
  CHECK(b.objects.unbind(2, kNv30HandleBlit));
  CHECK(ch.open(b.setup(2)) == Nv30Status::Ok);
  CHECK(ch.open(b.setup(3)) == Nv30Status::Busy);            // already open
  ch.close();
  // USERD: out-of-window accesses read all-ones and are dropped.
  Nv30Userd userd(b.bar0, 0x800000, false);
  CHECK(userd.read32(kNv30UserdBytes) == 0xffffffffu);
  userd.write32(kNv30UserdBytes - 2, 1);
  CHECK(userd.length() == kNv30UserdBytes);
}

// The push buffer in the GART aperture (section 3: "memory (VRAM or system memory)"): RAMFC names the GART object, CALL targets are
// aperture offsets. A user channel (section 17): the client's two handles, no other objects, nothing bound on the subchannels.
void gart_push_and_user_channel() {
  Board b(0x35);
  Nv30KernelChannel ch;
  Nv30ChannelSetup s = b.setup(5);
  s.push_in_gart = true;
  s.push_offset = 0x10000;
  CHECK(ch.open(s) == Nv30Status::Ok);
  CHECK(ch.push_in_gart() && ch.push_space_bytes() == b.gart.aperture_bytes() && ch.push_offset() == 0x10000);
  const uint32_t e = 0x18000 + 5 * 64;
  CHECK(b.vram.instance(e + 0x00) == 0x10000 && b.vram.instance(e + 0x0c) == (b.gart.table_instance() >> 4));
  CHECK(ch.gart_object() == b.gart.table_instance());
  CHECK(b.push[32] == inc(1, 0, 1));
  // A CALL anywhere in the aperture, not limited by VRAM.
  CHECK(ch.call(kVram + 0x1000, 0x40) == Nv30Status::Ok);
  CHECK(ch.call(b.gart.aperture_bytes() - 0x20, 0x40) == Nv30Status::BadArgument);
  CHECK(ch.ring() != nullptr && ch.userd() != nullptr);
  ch.close();
  CHECK(ch.ring() == nullptr && ch.userd() == nullptr);
  // Push in GART without a GART, or past the aperture: refused.
  Board n(0x35, false);
  s = n.setup(5);
  s.push_in_gart = true;
  CHECK(ch.open(s) == Nv30Status::BadArgument);
  s = b.setup(5);
  s.push_in_gart = true;
  s.push_offset = b.gart.aperture_bytes() - kNv30PushBytes + 4;
  CHECK(ch.open(s) == Nv30Status::BadArgument);

  // A user channel.
  std::fill(b.push.begin(), b.push.end(), 0xdeadbeefu);
  s = b.setup(6);
  s.kernel_objects = false;
  s.vram_handle = 0xbeef0201;
  s.gart_handle = 0xbeef0202;
  CHECK(ch.open(s) == Nv30Status::Ok);
  CHECK(b.objects.lookup(6, 0xbeef0201).has_value() && b.objects.lookup(6, 0xbeef0202).has_value());
  CHECK(!b.objects.lookup(6, kNv30HandleM2mf).has_value() && !b.objects.lookup(6, kNv30HandleSoftware).has_value());
  CHECK(b.push[32] == 0xdeadbeef);   // nothing but the skip area written
  CHECK(!b.software.bind_object(6, 1, kNv30HandleSoftware));
  ch.close();
  CHECK(!b.objects.lookup(6, 0xbeef0201).has_value());
  // Handles: 0, ~0, equal, or one the kernel objects use.
  const uint32_t bad[][2] = {{0, 1}, {1, 0}, {~0u, 1}, {1, ~0u}, {7, 7}, {kNv30HandleM2mf, 1}};
  for (const auto& pair : bad) {
    s = b.setup(6);
    s.vram_handle = pair[0];
    s.gart_handle = pair[1];
    CHECK(ch.open(s) == Nv30Status::BadArgument);
  }
}

// The channel's PGRAPH context: Curie binds it through RAMFC +0x38 after the channel is started and before the first kick; Rankine
// enters it in the context table. Closing unloads and frees it.
void graph_context() {
  for (uint8_t chipset : {0x35, 0x43}) {
    Board b(chipset);
    Nv30Graph graph;
    Nv30GraphConfig gc;
    gc.bar1_bytes = 256ull << 20;
    CHECK(graph.initialize(b.chip, b.bar0, b.instmem, gc) == Nv30Status::Ok);
    Nv30KernelChannel ch;
    Nv30ChannelSetup s = b.setup(2);
    s.graph = &graph;
    CHECK(ch.open(s) == Nv30Status::Ok);
    CHECK(ch.context() != 0);
    if (b.chip.curie) {
      CHECK(b.vram.instance(0x20000 + 2 * 128 + 0x38) == ch.context() >> 4);
    } else {
      CHECK(b.vram.instance(graph.context_table() + 4 * 2) == ch.context() >> 4);
    }
    ch.close();
    CHECK(ch.context() == 0);
    if (!b.chip.curie) CHECK(b.vram.instance(graph.context_table() + 4 * 2) == 0);
    // The context comes back: a second open takes the same image.
    CHECK(ch.open(s) == Nv30Status::Ok);
    ch.close();
  }
}

}  // namespace

int main() {
  open_rankine();
  methods_and_call();
  ring_wrap_curie();
  ring_timeout();
  fences();
  m2mf_copy();
  gart_nv41_owned();
  refusals();
  gart_push_and_user_channel();
  graph_context();
  return nv30test::report("Nv30ChannelTest");
}
