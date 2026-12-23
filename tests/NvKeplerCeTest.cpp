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

// KEPLER_DMA_COPY_A (0xa0b5) against docs/Hardware/Nvidia/NVE0Kepler.md 13.1, 10.7, 10.8 and NVE0Kepler.MethodsOther.md: every field of
// LAUNCH_DMA, the method stream of pitch and block-linear copies with remapping and physical targets read back header by header, every
// launch-error condition refused before anything is written, a full push buffer taken back whole, and end to end on the register and
// VRAM models: a channel on CE0's runlist (instance memory, VM, FIFO, channel of this unit), the class bound on subchannel 4, a
// three-line pitch copy with a four-word semaphore release and the Linux fence (host SEMAPHORE release + NON_STALL_INTERRUPT), run by an
// independent host and copy-engine model (FakeNvKeplerHost), the copied bytes, the semaphore words and GP_GET checked by the CPU.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerHost.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerCeMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChannel.hpp"

using namespace hardware::nv_kepler;
namespace mf = hardware::nv_memfifo;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using nvktest::FakeNvKeplerHost;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;

mf::NvMemFifoChip memfifo() {
  mf::NvMemFifoChip m;
  CHECK(nvk_memfifo_chip(nvktest::chip(0xe4), &m) == NvKeplerStatus::Ok);
  return m;
}

NvKeplerCeCopy linear(uint64_t src, uint64_t dst, uint32_t bytes) {
  NvKeplerCeCopy c;
  c.src.address = src;
  c.dst.address = dst;
  c.line_bytes = bytes;
  return c;
}

// The (method, data) pairs of a stream for one subchannel, decoded from the 10.7 headers independently of the writer.
std::vector<std::pair<uint32_t, uint32_t>> decode(ArrayView<const uint32_t> words, uint32_t subc) {
  std::vector<std::pair<uint32_t, uint32_t>> out;
  for (uint64_t i = 0; i < words.size();) {
    const uint32_t h = words[i++];
    const uint32_t type = h >> 29, count = (h >> 16) & 0x1fff, method = (h & 0xfff) << 2;
    CHECK(((h >> 13) & 7) == subc);
    if (type == 4) {
      out.emplace_back(method, count);
      continue;
    }
    CHECK(type == 1 || type == 3 || type == 5);
    for (uint32_t k = 0; k < count && i < words.size(); ++k) {
      const uint32_t step = type == 1 ? k : (type == 5 ? (k ? 1u : 0u) : 0u);
      out.emplace_back(method + 4 * step, words[i++]);
    }
  }
  return out;
}

uint32_t value_of(const std::vector<std::pair<uint32_t, uint32_t>>& pairs, uint32_t method) {
  for (const auto& p : pairs) {
    if (p.first == method) return p.second;
  }
  return 0xdeadbeef;
}

void launch_fields() {
  uint32_t v = 0;
  // A one-line pitch copy, non-pipelined, flushed, nothing else.
  CHECK(nvk_ce_launch_value(linear(0x1000, 0x2000, 256), &v) == NvKeplerStatus::Ok);
  CHECK(v == (2u | (1u << 2) | (1u << 7) | (1u << 8)));
  NvKeplerCeCopy c = linear(0x1000, 0x20000, 64);
  c.lines = 4;
  c.src.pitch = 64;
  c.dst.pitch = 128;
  c.pipelined = true;
  c.flush = false;
  c.bypass_l2 = true;
  c.interrupt = NvKeplerCeInterrupt::NonBlocking;
  c.semaphore.kind = NvKeplerCeSemaphoreKind::OneWord;
  c.semaphore.address = 0x3004;
  c.semaphore.reduction = true;
  c.semaphore.reduction_op = 5;   // IADD
  c.semaphore.reduction_unsigned = true;
  CHECK(nvk_ce_launch_value(c, &v) == NvKeplerStatus::Ok);
  CHECK(v == (1u | (1u << 3) | (2u << 5) | (1u << 7) | (1u << 8) | (1u << 9) | (1u << 11) | (5u << 14) | (1u << 18) | (1u << 19)));
  // Block linear both sides, physical source in coherent memory, remap, four-word semaphore.
  NvKeplerCeCopy b = linear(0x100000, 0x200000, 16);
  b.src.physical = true;
  b.src.aperture = mf::NvMemFifoAperture::SystemCoherent;
  b.src.layout = b.dst.layout = NvKeplerCeLayout::BlockLinear;
  b.src.width = b.dst.width = 256;
  b.src.height = b.dst.height = 64;
  b.lines = 8;
  b.remap.enable = true;
  b.remap.component_bytes = 4;
  b.remap.src_components = 4;
  b.remap.dst_components = 4;
  b.semaphore.kind = NvKeplerCeSemaphoreKind::FourWord;
  b.semaphore.address = 0x4000;
  CHECK(nvk_ce_launch_value(b, &v) == NvKeplerStatus::Ok);
  CHECK(v == (2u | (1u << 2) | (2u << 3) | (1u << 9) | (1u << 10) | (1u << 12)));
}

void refusals() {
  uint32_t v = 0;
  std::vector<NvKeplerCeCopy> bad;
  NvKeplerCeCopy c = linear(0x1000, 0x2000, 64);
  bad.push_back(c), bad.back().line_bytes = 0;
  bad.push_back(c), bad.back().lines = 0;
  bad.push_back(c), bad.back().lines = 2, bad.back().src.pitch = 32, bad.back().dst.pitch = 64;   // SRC_LINE_EXCEEDS_PITCH
  bad.push_back(c), bad.back().lines = 2, bad.back().src.pitch = 64, bad.back().dst.pitch = 63;   // DST_LINE_EXCEEDS_PITCH
  bad.push_back(c), bad.back().src.address = uint64_t{1} << 40;
  bad.push_back(c), bad.back().dst.address = (uint64_t{1} << 40) - 32;                             // runs past 2^40
  NvKeplerCeCopy bl = c;
  bl.dst.layout = NvKeplerCeLayout::BlockLinear;
  bl.dst.width = 128;
  bl.dst.height = 8;
  bad.push_back(bl), bad.back().dst.origin_x = 100;                                               // MEM2MEM_RECT_OUT_OF_BOUNDS
  bad.push_back(bl), bad.back().lines = 9, bad.back().src.pitch = 64;
  bad.push_back(bl), bad.back().dst.layer = 1;                                                    // 2D_LAYER_EXCEEDS_DEPTH
  bad.push_back(bl), bad.back().dst.block_height_log2 = 6;
  bad.push_back(bl), bad.back().dst.width = 0;
  NvKeplerCeCopy r = c;
  r.remap.enable = true;
  r.remap.src_components = 2;
  r.remap.dst_components = 4;
  r.remap.component_bytes = 1;
  bad.push_back(r);                                                                               // dst Z/W select source Z/W of a 2-component pixel
  bad.push_back(r), bad.back().remap.dst[2] = 7, bad.back().remap.dst[3] = 6;
  bad.push_back(r), bad.back().remap.component_bytes = 5;
  NvKeplerCeCopy s = c;
  s.semaphore.kind = NvKeplerCeSemaphoreKind::FourWord;
  s.semaphore.address = 0x1004;                                                                   // not 16-byte aligned
  bad.push_back(s);
  s.semaphore.address = 0x1000;
  s.semaphore.reduction = true;                                                                   // reductions are one-word only
  bad.push_back(s);
  s.semaphore.kind = NvKeplerCeSemaphoreKind::OneWord;
  s.semaphore.reduction_op = 8;                                                                   // not a reduction
  bad.push_back(s);
  s.semaphore.kind = NvKeplerCeSemaphoreKind::None;                                               // a reduction without a semaphore
  s.semaphore.reduction_op = 5;
  bad.push_back(s);
  NvKeplerCeCopy p = c;
  p.src.physical = true;
  p.src.aperture = mf::NvMemFifoAperture::Peer;
  bad.push_back(p);
  NvKeplerCeCopy irq = c;
  irq.interrupt = static_cast<NvKeplerCeInterrupt>(3);
  bad.push_back(irq);
  std::vector<uint32_t> buffer(256, 0);
  mf::NvMemFifoPushWriter push(memfifo(), ArrayView<uint32_t>(buffer.data(), buffer.size()));
  for (const NvKeplerCeCopy& b : bad) {
    CHECK(nvk_ce_launch_value(b, &v) == NvKeplerStatus::BadArgument);
    CHECK(nvk_ce_copy(push, 4, b) == NvKeplerStatus::BadArgument);
  }
  CHECK(push.size() == 0);
  r.remap.dst[2] = r.remap.dst[3] = 6;   // NO_WRITE is allowed
  CHECK(nvk_ce_launch_value(r, &v) == NvKeplerStatus::Ok);
  CHECK(nvk_ce_launch_value(c, nullptr) == NvKeplerStatus::BadArgument);
  // A remapped line counts pixels: 64 pixels x 4 components x 4 bytes do not fit a 512-byte pitch.
  NvKeplerCeCopy rp = c;
  rp.remap.enable = true;
  rp.lines = 2;
  rp.src.pitch = 512;
  rp.dst.pitch = 1024;
  CHECK(nvk_ce_launch_value(rp, &v) == NvKeplerStatus::BadArgument);
  rp.src.pitch = 1024;
  CHECK(nvk_ce_launch_value(rp, &v) == NvKeplerStatus::Ok);
  CHECK(nvk_ce_copy(push, 3, c) == NvKeplerStatus::BadArgument && nvk_ce_bind(push, 2) == NvKeplerStatus::BadArgument);
}

void streams() {
  std::vector<uint32_t> buffer(256, 0);
  mf::NvMemFifoPushWriter push(memfifo(), ArrayView<uint32_t>(buffer.data(), buffer.size()));
  CHECK(nvk_ce_bind(push, 4) == NvKeplerStatus::Ok);
  NvKeplerCeCopy c = linear(0x0000001234567000ull, 0x0000009876540000ull, 0x100);
  c.lines = 3;
  c.src.pitch = 0x100;
  c.dst.pitch = 0x180;
  c.semaphore.kind = NvKeplerCeSemaphoreKind::FourWord;
  c.semaphore.address = 0x00000055aaaa0010ull;
  c.semaphore.payload = 0xc0ffee;
  CHECK(nvk_ce_copy(push, 4, c) == NvKeplerStatus::Ok);
  auto pairs = decode(push.words(), 4);
  CHECK(value_of(pairs, 0x0000) == 0xa0b5);
  CHECK(value_of(pairs, 0x400) == 0x12 && value_of(pairs, 0x404) == 0x34567000u && value_of(pairs, 0x408) == 0x98 && value_of(pairs, 0x40c) == 0x76540000u);
  CHECK(value_of(pairs, 0x410) == 0x100 && value_of(pairs, 0x414) == 0x180 && value_of(pairs, 0x418) == 0x100 && value_of(pairs, 0x41c) == 3);
  CHECK(value_of(pairs, 0x240) == 0x55 && value_of(pairs, 0x244) == 0xaaaa0010u && value_of(pairs, 0x248) == 0xc0ffee);
  CHECK(pairs.back().first == 0x300);   // LAUNCH_DMA last
  CHECK(value_of(pairs, 0x260) == 0xdeadbeef && value_of(pairs, 0x70c) == 0xdeadbeef);   // no phys modes, no block-linear words
  // Block-linear destination with remap and a physical non-coherent source.
  push.reset();
  NvKeplerCeCopy b = linear(0x80000, 0x200000, 16);
  b.src.physical = true;
  b.src.aperture = mf::NvMemFifoAperture::SystemNonCoherent;
  b.dst.layout = NvKeplerCeLayout::BlockLinear;
  b.dst.block_height_log2 = 4;
  b.dst.block_depth_log2 = 1;
  b.dst.quarter_gob_width = true;
  b.dst.width = 1024;
  b.dst.height = 512;
  b.dst.depth = 4;
  b.dst.layer = 3;
  b.dst.origin_x = 0x40;
  b.dst.origin_y = 0x21;
  b.lines = 2;
  b.src.pitch = 96;   // a line is 16 pixels x 3 components x 2 bytes
  b.remap.enable = true;
  b.remap.component_bytes = 2;
  b.remap.src_components = 3;
  b.remap.dst_components = 2;
  b.remap.dst[0] = 2;
  b.remap.dst[1] = 4;
  b.remap.const_a = 0x11;
  b.remap.const_b = 0x22;
  CHECK(nvk_ce_copy(push, 5, b) == NvKeplerStatus::Ok);
  pairs = decode(push.words(), 5);
  CHECK(value_of(pairs, 0x260) == 2 && value_of(pairs, 0x264) == 0xdeadbeef);
  CHECK(value_of(pairs, 0x700) == 0x11 && value_of(pairs, 0x704) == 0x22);
  // DST_X = SRC_Z, DST_Y = CONST_A, Z/W NO_WRITE, component size TWO, 3 source and 2 destination components.
  CHECK(value_of(pairs, 0x708) == (2u | (4u << 4) | (6u << 8) | (6u << 12) | (1u << 16) | (2u << 20) | (1u << 24)));
  CHECK(value_of(pairs, 0x70c) == (0xeu | (4u << 4) | (1u << 8) | (1u << 12)));
  CHECK(value_of(pairs, 0x710) == 1024 && value_of(pairs, 0x714) == 512 && value_of(pairs, 0x718) == 4 && value_of(pairs, 0x71c) == 3);
  CHECK(value_of(pairs, 0x720) == (0x40u | (0x21u << 16)));
  CHECK(value_of(pairs, 0x410) == 96 && value_of(pairs, 0x414) == 0);    // no pitch for a block-linear side
  CHECK(value_of(pairs, 0x728) == 0xdeadbeef);
  uint32_t launch = 0;
  CHECK(nvk_ce_launch_value(b, &launch) == NvKeplerStatus::Ok && value_of(pairs, 0x300) == launch);
  // A push buffer too small for the whole copy: nothing of it stays.
  std::vector<uint32_t> small(12, 0);
  mf::NvMemFifoPushWriter tiny(memfifo(), ArrayView<uint32_t>(small.data(), small.size()));
  CHECK(nvk_ce_bind(tiny, 4) == NvKeplerStatus::Ok);
  const uint64_t before = tiny.size();
  CHECK(nvk_ce_copy(tiny, 4, c) == NvKeplerStatus::OutOfMemory && tiny.size() == before && !tiny.failed());
}

void end_to_end() {
  DmaArena arena;
  RegisterModel bar0("bar0", nvktest::kBar0Bytes);
  FakeDriverTime time;
  FakeNvKeplerVram vram(bar0, 128 * kMiB, 64 * kMiB);
  bar0.poke(0x100c80, 0x00ff8000u);
  bar0.define(0x000204).read_only(~uint64_t{0x7});
  nvktest::write_ptop(bar0, nvktest::kepler_board());
  const NvKeplerChip chip = nvktest::chip(0xe4);
  NvKeplerInstmem instmem(arena, chip, bar0, time, vram);
  NvKeplerInstmemConfig ic;
  ic.heap_address = 32 * kMiB;
  ic.heap_bytes = 12 * kMiB;
  ic.bar1_bytes = 64 * kMiB;
  ic.bar2_bytes = 16 * kMiB;
  vram.bar2_bytes = ic.heap_bytes;
  CHECK(instmem.start(ic) == NvKeplerStatus::Ok);
  NvKeplerVm vm(arena, instmem, nullptr);
  CHECK(vm.initialize() == NvKeplerStatus::Ok);
  NvKeplerFifoManager fifo(arena, instmem);
  CHECK(fifo.start() == NvKeplerStatus::Ok);
  const Optional<uint32_t> ce0 = fifo.engine_runlist(NvKeplerEngineKind::Ce0);
  CHECK(ce0.has_value());
  NvKeplerChannel ch(fifo, vm);
  NvKeplerChannelConfig cc;
  cc.runlist = ce0.has_value() ? ce0.value() : 0;
  cc.gpfifo_entries = 32;
  cc.push_bytes = 0x4000;
  CHECK(ch.create(cc) == NvKeplerStatus::Ok);

  // Source, destination and semaphore buffers in VRAM, mapped in the channel's VM.
  const uint64_t src = 80 * kMiB, dst = 84 * kMiB, sem = 88 * kMiB;
  for (uint32_t i = 0; i < 0x300; ++i) vram.data()[src + i] = static_cast<uint8_t>(i * 7 + 3);
  for (uint32_t i = 0; i < 0x600; ++i) vram.data()[dst + i] = 0;
  for (uint32_t i = 0; i < 0x20; ++i) vram.data()[sem + i] = 0xee;
  NvKeplerMapRequest q;
  q.bytes = 0x1000;
  NvKeplerMapping ms, md, mm;
  q.physical = src;
  CHECK(vm.map(q, &ms) == NvKeplerStatus::Ok);
  q.physical = dst;
  CHECK(vm.map(q, &md) == NvKeplerStatus::Ok);
  q.physical = sem;
  CHECK(vm.map(q, &mm) == NvKeplerStatus::Ok);

  std::vector<uint32_t> words(512, 0);
  mf::NvMemFifoPushWriter push(fifo.instmem().memfifo(), ArrayView<uint32_t>(words.data(), words.size()));
  CHECK(nvk_ce_bind(push, kNvKeplerCopySubchannel) == NvKeplerStatus::Ok);
  NvKeplerCeCopy c = linear(ms.va, md.va, 0x100);
  c.lines = 3;
  c.src.pitch = 0x100;
  c.dst.pitch = 0x200;
  c.semaphore.kind = NvKeplerCeSemaphoreKind::FourWord;
  c.semaphore.address = mm.va;
  c.semaphore.payload = 0x600d;
  CHECK(nvk_ce_copy(push, kNvKeplerCopySubchannel, c) == NvKeplerStatus::Ok);
  // The Linux fence of 10.8: a host semaphore release (WFI, 16-byte report) and NON_STALL_INTERRUPT.
  uint32_t semaphored = 0;
  CHECK(mf::nvmf_semaphored_value(fifo.instmem().memfifo(), mf::NvMemFifoSemaphoreOp::Release, false, true, false, &semaphored));
  CHECK(push.semaphore(0, mm.va + 0x10, 42, semaphored) && push.non_stall_interrupt(0));
  CHECK(ch.submit(push.words()) == NvKeplerStatus::Ok);
  CHECK(!ch.idle());

  FakeNvKeplerHost host(vram, ch.instance().address, fifo.userd_bar1() + uint64_t{ch.id()} * 0x200);
  CHECK(host.run() == 1);
  CHECK(host.errors == 0 && host.unsupported == 0 && host.launches == 1 && host.non_stall == 1);
  CHECK(ch.idle());
  for (uint32_t y = 0; y < 3; ++y) {
    for (uint32_t x = 0; x < 0x100; ++x) CHECK(vram.data()[dst + y * 0x200 + x] == static_cast<uint8_t>((y * 0x100 + x) * 7 + 3));
    for (uint32_t x = 0x100; x < 0x200 && y < 2; ++x) CHECK(vram.data()[dst + y * 0x200 + x] == 0);   // between the lines: untouched
  }
  CHECK(vram.read32(sem) == 0x600d && vram.read32(sem + 4) == 0 && vram.read32(sem + 8) == 0x34567890u && vram.read32(sem + 12) == 0x12);
  CHECK(vram.read32(sem + 0x10) == 42 && vram.read32(sem + 0x14) == 0 && vram.read32(sem + 0x18) == 0x34567890u);

  // A second submission: a one-word semaphore with IADD on the copy engine.
  push.reset();
  NvKeplerCeCopy d = linear(ms.va, md.va + 0x800, 0x10);
  d.semaphore.kind = NvKeplerCeSemaphoreKind::OneWord;
  d.semaphore.address = mm.va;
  d.semaphore.payload = 3;
  d.semaphore.reduction = true;
  d.semaphore.reduction_op = 5;
  CHECK(nvk_ce_copy(push, kNvKeplerCopySubchannel, d) == NvKeplerStatus::Ok);
  CHECK(ch.submit(push.words()) == NvKeplerStatus::Ok);
  CHECK(host.run() == 1 && host.errors == 0);
  CHECK(vram.read32(sem) == 0x600d + 3 && vram.data()[dst + 0x80f] == static_cast<uint8_t>(15 * 7 + 3));

  CHECK(ch.destroy() == NvKeplerStatus::Ok);
  CHECK(vm.unmap(&ms) == NvKeplerStatus::Ok && vm.unmap(&md) == NvKeplerStatus::Ok && vm.unmap(&mm) == NvKeplerStatus::Ok);
  fifo.stop();
  vm.shutdown();
  instmem.stop();
  CHECK(arena.live_heap_allocations() == 0);
}

}  // namespace

int main() {
  launch_fields();
  refusals();
  streams();
  end_to_end();
  return nvktest::report("NvKeplerCeTest");
}
