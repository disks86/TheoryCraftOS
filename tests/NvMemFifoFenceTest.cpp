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

// Fences against docs/Hardware/Nvidia/MemoryAndFifo.md 10.8 and 10.9: the method sequence of every generation, decoded back with the
// pushbuffer reader and compared with values worked out by hand from the document (headers, SEMAPHORED and SEM_EXECUTE words, MEM_OP
// membar); the cross-channel waits (G84 ACQ_GEQ, GF100 ACQ_GEQ | ACQUIRE_SWITCH, GV100 ACQ_CIRC_GEQ | ACQUIRE_SWITCH_TSG, none on
// Blackwell, the NV17-NV50 DMA-object semaphore protocol advancing by 2); all-or-nothing appends into full and failed writers; slot
// offsets; the three readers on register models (USERD +0x48, slots, the long release's timestamp with a carry between reads), wrap-around,
// timeouts and a device that fell off the bus; and the software fence written from one thread while another reads it.
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFence.hpp"

using namespace hardware::nv_memfifo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using Res = NvMemFifoFenceResult;

namespace {

struct Method {
  uint32_t subc;
  uint32_t method;
  uint32_t value;
  bool operator==(const Method& o) const { return subc == o.subc && method == o.method && value == o.value; }
};

// Every method write of a pushbuffer, one per data word.
std::vector<Method> methods(const NvMemFifoChip& chip, ArrayView<const uint32_t> words) {
  std::vector<Method> out;
  NvMemFifoPushReader reader(chip, words);
  NvMemFifoPushCommand c;
  while (reader.next(&c)) {
    if (c.kind == NvMemFifoPushKind::Immediate) {
      out.push_back({c.subchannel, c.method, c.value});
      continue;
    }
    for (uint64_t i = 0; i < c.data.size(); ++i) {
      const uint32_t m = c.kind == NvMemFifoPushKind::Increasing ? c.method + 4 * static_cast<uint32_t>(i) : c.method;
      out.push_back({c.subchannel, m, c.data[i]});
    }
  }
  CHECK(reader.error() == NvMemFifoPushError::None);
  return out;
}

struct Push {
  explicit Push(uint16_t chipset, uint32_t size = 64) : chip(nvmftest::chip(chipset)), buffer(size, 0xdeadbeef), writer(chip, view()) {}
  ArrayView<uint32_t> view() { return ArrayView<uint32_t>(buffer.data(), buffer.size()); }
  std::vector<Method> decoded() const { return methods(chip, writer.words()); }
  NvMemFifoChip chip;
  std::vector<uint32_t> buffer;
  NvMemFifoPushWriter writer;
};

void schemes() {
  using E = NvMemFifoFenceEmit;
  using S = NvMemFifoFenceSync;
  using Rd = NvMemFifoFenceRead;
  struct Row {
    uint16_t chipset;
    E emit;
    Rd read;
    S sync;
    bool nsi;
    bool membar;
  };
  const Row rows[] = {
      {0x04, E::SoftwareMethod, Rd::SoftwareObject, S::None, false, false},
      {0x05, E::SoftwareMethod, Rd::SoftwareObject, S::None, false, false},
      {0x10, E::Reference, Rd::Userd, S::None, false, false},
      {0x1a, E::Reference, Rd::Userd, S::None, false, false},
      {0x17, E::Reference, Rd::Userd, S::DmaSemaphore, false, false},
      {0x34, E::Reference, Rd::Userd, S::DmaSemaphore, false, false},
      {0x44, E::Reference, Rd::Userd, S::DmaSemaphore, false, false},
      {0x50, E::Reference, Rd::Userd, S::DmaSemaphore, false, false},
      {0x84, E::Semaphore, Rd::Slot, S::SemaphoreGeq, true, false},
      {0xa3, E::Semaphore, Rd::Slot, S::SemaphoreGeq, true, false},
      {0xc0, E::LongSemaphore, Rd::Slot, S::SemaphoreGeq, true, false},
      {0xe4, E::LongSemaphore, Rd::Slot, S::SemaphoreGeq, true, false},
      {0x130, E::LongSemaphore, Rd::Slot, S::SemaphoreGeq, true, false},
      {0x140, E::SemExecute, Rd::Slot, S::SemExecuteCircGeq, true, true},
      {0x162, E::SemExecute, Rd::Slot, S::SemExecuteCircGeq, true, true},
      {0x172, E::SemExecute, Rd::Slot, S::SemExecuteCircGeq, true, true},
      {0x180, E::SemExecute, Rd::Slot, S::SemExecuteCircGeq, true, true},
      {0x1a0, E::SemExecute, Rd::Slot, S::None, true, true},
  };
  for (const Row& r : rows) {
    const NvMemFifoFenceScheme s = nvmf_fence_scheme(nvmftest::chip(r.chipset));
    CHECK(s.emit == r.emit && s.read == r.read && s.sync == r.sync && s.non_stall_interrupt == r.nsi && s.membar == r.membar);
  }
  const NvMemFifoFenceScheme none = nvmf_fence_scheme(NvMemFifoChip{});
  CHECK(none.emit == E::None && none.read == Rd::None && none.sync == S::None);
  CHECK(nvmf_fence_buffer_aperture(nvmftest::chip(0xc0)) == NvMemFifoAperture::Vram);
  CHECK(nvmf_fence_buffer_aperture(nvmftest::chip(0xea)) == NvMemFifoAperture::SystemCoherent);   // GK20A: no VRAM

  CHECK(!nvmf_fence_buffer_bytes(0).has_value());
  CHECK(nvmf_fence_buffer_bytes(128).value() == 2048);
  CHECK(nvmf_fence_buffer_bytes(0xffffffffu).value() == uint64_t{0xffffffffu} * 16);
  CHECK(nvmf_fence_slot_offset(128, 64, 3).value() == 16 * 67);
  CHECK(nvmf_fence_slot_offset(128, 0, 127).value() == 16 * 127);
  CHECK(!nvmf_fence_slot_offset(128, 120, 8).has_value());
  CHECK(!nvmf_fence_slot_offset(128, 0xffffffffu, 0xffffffffu).has_value());   // no wrap of base + channel

  CHECK(nvmf_fence_passed(5, 5) && nvmf_fence_passed(6, 5) && !nvmf_fence_passed(4, 5));
  CHECK(nvmf_fence_passed(2, 0xfffffffeu) && !nvmf_fence_passed(0xfffffffeu, 2));   // wrap-around
  CHECK(nvmf_fence_passed(0x7fffffffu, 0) && !nvmf_fence_passed(0x80000000u, 0));
}

// NV04/NV05: SET_OBJECT 0x006e on subchannel 1 once, then method 0x0150 = sequence on subchannel 1.
void nv04() {
  Push p(0x04);
  NvMemFifoFenceChannel ch;
  ch.subchannel = 5;   // ignored: the software object is on subchannel 1
  CHECK(nvmf_fence_channel_init(p.chip, p.writer, ch) == Res::Ok);
  CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 0x1234) == Res::Ok);
  // NV04 increasing header: count << 18 | subc << 13 | method.
  CHECK(p.writer.size() == 4 && p.buffer[0] == 0x00042000 && p.buffer[1] == 0x6e && p.buffer[2] == 0x00042150 && p.buffer[3] == 0x1234);
  CHECK(nvmf_fence_sync(p.chip, p.writer, ch, 0x1000, 1) == Res::Unsupported);
  CHECK(p.writer.size() == 4);

  NvMemFifoSoftwareFence fence;
  CHECK(fence.current() == 0);
  CHECK(fence.method(kNvmfFenceSoftwareMethod, 0x1234));
  CHECK(!fence.method(0x0154, 7));                  // not the fence method: the caller's illegal method
  CHECK(fence.current() == 0x1234);
  const NvMemFifoFenceReader reader = NvMemFifoFenceReader::software(fence);
  CHECK(reader.current().value() == 0x1234);
  CHECK(!reader.timestamp().has_value());
  FakeDriverTime time;
  CHECK(reader.wait(time, 0x1234, 100) == NvMemFifoWait::Ok);
  const uint64_t start = time.now_us();
  CHECK(reader.wait(time, 0x1235, 100) == NvMemFifoWait::Timeout);
  CHECK(time.now_us() - start >= 100);
  fence.reset(0);
  CHECK(fence.current() == 0);
}

// NV10-NV50: SET_REFERENCE (0x50) on the channel's subchannel; read at USERD +0x48.
void reference() {
  for (uint16_t chipset : {0x10, 0x17, 0x40, 0x50}) {
    Push p(chipset);
    NvMemFifoFenceChannel ch;
    ch.subchannel = 2;
    CHECK(nvmf_fence_channel_init(p.chip, p.writer, ch) == Res::Ok && p.writer.size() == 0);
    CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 77) == Res::Ok);
    CHECK(p.writer.size() == 2 && p.buffer[0] == ((1u << 18) | (2u << 13) | 0x50) && p.buffer[1] == 77);
    CHECK(nvmf_fence_sync(p.chip, p.writer, ch, 0x1000, 1) == Res::Unsupported);   // NV17-NV50 go through NvMemFifoSemaphoreSync
  }
  RegisterModel userd("userd", 0x200);
  userd.define(0x48).script({7, 8, 9});
  NvMemFifoFenceReader reader = NvMemFifoFenceReader::userd(userd);
  FakeDriverTime time;
  const uint64_t start = time.now_us();
  CHECK(reader.wait(time, 9, 1000) == NvMemFifoWait::Ok);
  CHECK(userd.read_count(0x48) == 3 && time.now_us() - start == 20);   // two polls of 10 us
  userd.poke(0x48, 9);
  CHECK(reader.wait(time, 12, 1000) == NvMemFifoWait::Timeout);
  userd.poke(0x48, 3);
  CHECK(reader.wait(time, 0xfffffff0u, 1000) == NvMemFifoWait::Ok);   // passed, wrapped
  // A device that fell off the bus reads all-ones everywhere; with the presence check that is not a passed fence.
  RegisterModel bar0("bar0", 0x1000);
  bar0.poke(0, 0x0a0000a1);
  reader.set_presence_check(&bar0);
  userd.poke(0x48, 0xffffffffu);
  CHECK(reader.current().value() == 0xffffffffu);   // a real all-ones sequence, the device is there
  bar0.set_dead(true);
  userd.set_dead(true);
  CHECK(!reader.current().has_value());
  CHECK(reader.wait(time, 5, 1000) == NvMemFifoWait::NoDevice);
  // USERD too short for +0x48.
  RegisterModel tiny("tiny", 0x48);
  CHECK(!NvMemFifoFenceReader::userd(tiny).current().has_value());
  CHECK(NvMemFifoFenceReader().wait(time, 1, 10) == NvMemFifoWait::BadArgument);
}

// G84-GT21x: SET_CONTEXT_DMA_SEMAPHORE = the VM DMA object, SEMAPHOREA-D (A = VA bits 39:32, B = low, C = payload, D = RELEASE 2),
// NON_STALL_INTERRUPT; waits: ACQ_GEQ (4), no ACQUIRE_SWITCH on 0x826f.
void g84() {
  Push p(0x84);
  NvMemFifoFenceChannel ch;
  ch.subchannel = 3;
  ch.slot_va = 0x12'3456'7890ull;
  ch.vm_dma_handle = 0xbeef0001;
  CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 41) == Res::Ok);
  const std::vector<Method> want = {{3, 0x60, 0xbeef0001}, {3, 0x10, 0x12}, {3, 0x14, 0x34567890}, {3, 0x18, 41},
                                    {3, 0x1c, 2},          {3, 0x20, 0}};
  CHECK(p.decoded() == want);
  p.writer.reset();
  CHECK(nvmf_fence_sync(p.chip, p.writer, ch, 0x3f'ffff'f000ull, 40) == Res::Ok);
  const std::vector<Method> wait = {{3, 0x60, 0xbeef0001}, {3, 0x10, 0x3f}, {3, 0x14, 0xfffff000u}, {3, 0x18, 40}, {3, 0x1c, 4}};
  CHECK(p.decoded() == wait);
  // The SEMAPHOREA address field is 8 bits: 2^40 and misaligned slots are refused with nothing written.
  p.writer.reset();
  ch.slot_va = uint64_t{1} << 40;
  CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 1) == Res::BadArgument);
  ch.slot_va = 0x1002;
  CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 1) == Res::BadArgument);
  CHECK(nvmf_fence_sync(p.chip, p.writer, ch, uint64_t{1} << 40, 1) == Res::BadArgument);
  CHECK(p.writer.size() == 0 && !p.writer.failed());
}

// GF100-GP10x: SEMAPHORED = RELEASE (2) | RELEASE_WFI 0 (wait) | RELEASE_SIZE 0 (16 bytes) = 0x2; waits ACQ_GEQ | ACQUIRE_SWITCH = 0x1004.
void gf100() {
  for (uint16_t chipset : {0xc0, 0xe4, 0x117, 0x130}) {
    Push p(chipset);
    NvMemFifoFenceChannel ch;
    ch.subchannel = 0;
    ch.slot_va = 0x0001'0000'0010ull;
    CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 0xabcdef01u) == Res::Ok);
    const std::vector<Method> want = {{0, 0x10, 0x01}, {0, 0x14, 0x10}, {0, 0x18, 0xabcdef01u}, {0, 0x1c, 0x2}, {0, 0x20, 0}};
    CHECK(p.decoded() == want);
    // Raw GF100 headers: INC (1 << 29) | count << 16 | subc << 13 | method >> 2.
    CHECK(p.buffer[0] == 0x20040004 && p.buffer[5] == 0x20010008 && p.writer.size() == 7);
    p.writer.reset();
    CHECK(nvmf_fence_sync(p.chip, p.writer, ch, 0x2000, 0xabcdef00u) == Res::Ok);
    const std::vector<Method> wait = {{0, 0x10, 0}, {0, 0x14, 0x2000}, {0, 0x18, 0xabcdef00u}, {0, 0x1c, 0x1004}};
    CHECK(p.decoded() == wait);
  }
}

// GV100+: SEM_ADDR_LO/HI, SEM_PAYLOAD_LO/HI, SEM_EXECUTE = RELEASE (1) | RELEASE_WFI (1 << 20) = 0x100001; MEM_OP_A-D with C = 0
// (SYS_MEMBAR) or 1 (MEMBAR) and D = MEMBAR (5) << 27; NON_STALL_INTERRUPT. Waits: ACQ_CIRC_GEQ (3) | ACQUIRE_SWITCH_TSG (1 << 12).
void gv100() {
  for (uint16_t chipset : {0x140, 0x162, 0x172, 0x180}) {
    Push p(chipset);
    NvMemFifoFenceChannel ch;
    ch.subchannel = 1;
    ch.slot_va = 0x00ab'cdef'1230ull;
    CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 9) == Res::Ok);
    const std::vector<Method> want = {{1, 0x5c, 0xcdef1230u}, {1, 0x60, 0xab}, {1, 0x64, 9}, {1, 0x68, 0}, {1, 0x6c, 0x100001},
                                      {1, 0x28, 0},          {1, 0x2c, 0},    {1, 0x30, 0}, {1, 0x34, 0x28000000u},
                                      {1, 0x20, 0}};
    CHECK(p.decoded() == want);
    p.writer.reset();
    ch.system_membar = false;
    CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 9) == Res::Ok);
    CHECK(p.decoded()[7] == (Method{1, 0x30, 1}));
    p.writer.reset();
    CHECK(nvmf_fence_sync(p.chip, p.writer, ch, 0x4000, 8) == Res::Ok);
    const std::vector<Method> wait = {{1, 0x5c, 0x4000}, {1, 0x60, 0}, {1, 0x64, 8}, {1, 0x68, 0}, {1, 0x6c, 0x1003}};
    CHECK(p.decoded() == wait);
  }
  // GH100 (0xc86f): SEM_ADDR_HI is 25 bits, so a VA above 2^40 is fine; Volta's is 8 bits.
  Push h(0x180);
  NvMemFifoFenceChannel ch;
  ch.slot_va = uint64_t{1} << 48;
  CHECK(nvmf_fence_emit(h.chip, h.writer, ch, 1) == Res::Ok);
  CHECK(h.decoded()[1] == (Method{0, 0x60, 0x10000}));
  Push v(0x140);
  CHECK(nvmf_fence_emit(v.chip, v.writer, ch, 1) == Res::BadArgument && v.writer.size() == 0);
  // Blackwell: the release works, the GPU-side wait does not exist.
  Push b(0x1a0);
  ch.slot_va = 0x1000;
  CHECK(nvmf_fence_emit(b.chip, b.writer, ch, 1) == Res::Ok);
  CHECK(b.decoded()[4] == (Method{0, 0x6c, 0x100001}));
  const uint64_t used = b.writer.size();
  CHECK(nvmf_fence_sync(b.chip, b.writer, ch, 0x1000, 1) == Res::Unsupported && b.writer.size() == used);
}

// Groups go in whole or not at all.
void all_or_nothing() {
  // Exactly enough room for the GF100 fence (7 words), then one word short.
  Push fit(0xc0, 7);
  NvMemFifoFenceChannel ch;
  ch.slot_va = 0x1000;
  CHECK(nvmf_fence_emit(fit.chip, fit.writer, ch, 1) == Res::Ok && fit.writer.remaining() == 0);
  Push p(0xc0, 9);
  CHECK(p.writer.nop() && p.writer.nop() && p.writer.nop());
  CHECK(nvmf_fence_emit(p.chip, p.writer, ch, 1) == Res::NoRoom);
  CHECK(p.writer.size() == 3 && !p.writer.failed() && p.buffer[3] == 0xdeadbeef);
  // A writer that already failed is not written to.
  Push f(0xc0);
  CHECK(!f.writer.yield(0, 4));
  CHECK(f.writer.failed());
  CHECK(nvmf_fence_emit(f.chip, f.writer, ch, 1) == Res::BadArgument && f.writer.size() == 0);
  // An unknown chip.
  NvMemFifoChip unknown;
  std::vector<uint32_t> words(16);
  NvMemFifoPushWriter w(unknown, ArrayView<uint32_t>(words.data(), words.size()));
  CHECK(nvmf_fence_emit(unknown, w, ch, 1) == Res::Unsupported);
  CHECK(nvmf_fence_channel_init(unknown, w, ch) == Res::Unsupported);
  CHECK(nvmf_fence_sync(unknown, w, ch, 0, 1) == Res::Unsupported);
  // NV04's SET_OBJECT into a full writer.
  Push n(0x04, 1);
  CHECK(nvmf_fence_channel_init(n.chip, n.writer, ch) == Res::NoRoom && n.writer.size() == 0);
  // rewind() itself.
  Push r(0xc0, 8);
  CHECK(r.writer.nop() && r.writer.nop());
  CHECK(!r.writer.rewind(3));
  CHECK(r.writer.rewind(1) && r.writer.size() == 1);
  CHECK(std::string(nvmf_fence_result_name(Res::NoRoom)) == "no room");
}

// G84+ slots read through the buffer's register space; the long release's timestamp.
void slots() {
  RegisterModel buffer("fences", 2048);
  const uint64_t slot = nvmf_fence_slot_offset(128, 64, 3).value();
  buffer.poke(slot, 41);
  NvMemFifoFenceReader reader = NvMemFifoFenceReader::slot(buffer, slot);
  CHECK(reader.current().value() == 41);
  FakeDriverTime time;
  CHECK(reader.wait(time, 41, 10) == NvMemFifoWait::Ok);
  buffer.poke(slot + 8, 0x89abcdef);
  buffer.poke(slot + 12, 0x01234567);
  CHECK(reader.timestamp().value() == 0x0123456789abcdefull);
  // A carry between the reads of the high word: read again.
  buffer.define(slot + 12).script({0x00000001, 0x00000002, 0x00000002, 0x00000002});
  buffer.poke(slot + 8, 0x10);
  CHECK(reader.timestamp().value() == ((uint64_t{2} << 32) | 0x10));
  // The high word never settles.
  buffer.define(slot + 12).script({1, 2, 3, 4, 5, 6});
  CHECK(!reader.timestamp().has_value());
  // A slot past the buffer, a misaligned slot.
  CHECK(!NvMemFifoFenceReader::slot(buffer, 2048).current().has_value());
  CHECK(!NvMemFifoFenceReader::slot(buffer, 2046).current().has_value());
  CHECK(!NvMemFifoFenceReader::slot(buffer, 2040).timestamp().has_value());
  CHECK(!NvMemFifoFenceReader::userd(buffer).timestamp().has_value());
}

// NV17-NV50 cross-channel waits: the waited-on channel ACQUIRE v, RELEASE v + 1; the waiting channel ACQUIRE v + 1, RELEASE v + 2.
void semaphore_sync() {
  for (uint16_t chipset : {0x17, 0x40, 0x50}) {
    const NvMemFifoChip chip = nvmftest::chip(chipset);
    uint8_t word[8];
    memset(word, 0xff, sizeof(word));
    NvMemFifoSemaphoreSync sync;
    CHECK(!sync.ready());
    CHECK(!sync.initialize(chip, ByteView(word, 4), 0xd0000001, 0x102));     // misaligned
    CHECK(!sync.initialize(chip, ByteView(word, 2), 0xd0000001, 0x100));     // short view
    CHECK(sync.initialize(chip, ByteView(word, 4), 0xd0000001, chip.gpfifo ? 0x1000 : 0x100) == true);
    CHECK(word[0] == 0 && word[3] == 0 && word[4] == 0xff);                    // the word starts at 0
    const uint32_t offset = chip.gpfifo ? 0x1000 : 0x100;
    Push a(chipset), b(chipset);
    CHECK(sync.sync(a.writer, 1, b.writer, 2) == Res::Ok);
    CHECK(sync.value() == 2);
    const std::vector<Method> first = {{1, 0x60, 0xd0000001}, {1, 0x64, offset}, {1, 0x68, 0},
                                       {1, 0x60, 0xd0000001}, {1, 0x64, offset}, {1, 0x6c, 1}};
    const std::vector<Method> second = {{2, 0x60, 0xd0000001}, {2, 0x64, offset}, {2, 0x68, 1},
                                        {2, 0x60, 0xd0000001}, {2, 0x64, offset}, {2, 0x6c, 2}};
    CHECK(a.decoded() == first && b.decoded() == second);
    // The next wait, the other way round, continues from 2.
    a.writer.reset();
    b.writer.reset();
    CHECK(sync.sync(b.writer, 2, a.writer, 1) == Res::Ok && sync.value() == 4);
    CHECK(b.decoded()[2] == (Method{2, 0x68, 2}) && b.decoded()[5] == (Method{2, 0x6c, 3}));
    CHECK(a.decoded()[2] == (Method{1, 0x68, 3}) && a.decoded()[5] == (Method{1, 0x6c, 4}));
    // The waiting channel has no room: neither channel gets anything and the value stays.
    Push c(chipset, 64), d(chipset, 9);
    CHECK(sync.sync(c.writer, 0, d.writer, 0) == Res::NoRoom);
    CHECK(c.writer.size() == 0 && d.writer.size() == 0 && sync.value() == 4);
    Push e(chipset, 9), g(chipset, 64);
    CHECK(sync.sync(e.writer, 0, g.writer, 0) == Res::NoRoom && e.writer.size() == 0 && g.writer.size() == 0);
    CHECK(sync.sync(c.writer, 0, c.writer, 1) == Res::BadArgument);      // a channel cannot wait for itself
    CHECK(sync.sync(c.writer, 8, d.writer, 0) == Res::BadArgument);      // no subchannel 8
    CHECK(c.writer.size() == 0 && sync.value() == 4);
  }
  // Offsets: 12 bits before NV50, 16 bits on NV50; no DMA-object semaphores on NV04-NV1x or from G84.
  uint8_t word[4];
  NvMemFifoSemaphoreSync s;
  CHECK(!s.initialize(nvmftest::chip(0x17), ByteView(word, 4), 1, 0x1000));
  CHECK(s.initialize(nvmftest::chip(0x50), ByteView(word, 4), 1, 0xfffc));
  NvMemFifoSemaphoreSync t;
  CHECK(!t.initialize(nvmftest::chip(0x50), ByteView(word, 4), 1, 0x10000));
  CHECK(!t.initialize(nvmftest::chip(0x10), ByteView(word, 4), 1, 0));
  CHECK(!t.initialize(nvmftest::chip(0x84), ByteView(word, 4), 1, 0));
  Push x(0x17), y(0x17);
  CHECK(t.sync(x.writer, 0, y.writer, 0) == Res::BadArgument && x.writer.size() == 0);
}

// The software fence is written by the CACHE_ERROR handler on one core and read by waiters on others: a reader must only ever see values
// the writer stored, in order.
void software_threads() {
  NvMemFifoSoftwareFence fence;
  constexpr uint32_t kLast = 200000;
  std::thread writer([&] {
    for (uint32_t i = 1; i <= kLast; ++i) (void)fence.method(kNvmfFenceSoftwareMethod, i);
  });
  bool ordered = true;
  uint32_t previous = 0;
  std::thread reader([&] {
    const NvMemFifoFenceReader r = NvMemFifoFenceReader::software(fence);
    while (previous != kLast) {
      const uint32_t v = r.current().value();
      if (v < previous) ordered = false;
      previous = v;
    }
  });
  writer.join();
  reader.join();
  CHECK(ordered && fence.current() == kLast);
}

}  // namespace

int main() {
  schemes();
  nv04();
  reference();
  g84();
  gf100();
  gv100();
  all_or_nothing();
  slots();
  semaphore_sync();
  software_threads();
  return nvmftest::report("NvMemFifoFenceTest");
}
