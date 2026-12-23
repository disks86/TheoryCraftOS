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

// The kernel-to-user interface of docs/Hardware/Intel/Gen3.md 17 (IntelGen3Gem) on a running device of FakeIntelGen3Board.hpp: every
// service with its argument rules and errno values (MemoryAndSubmission.IoctlSemantics.md 1, MemoryAndSubmission.md 17), execbuffer
// with relocations through the command streamer model, fences for tiled objects (9.3, 9.4), busy/wait/throttle and a hung request,
// madvise and purging, the shrinker with the bit-17 fix-up of 9.5 on a Pineview with bit-17 swizzling, pread/pwrite on such objects, and
// everything given back.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen3Board.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gem.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Instance.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Registers.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using drivertest::FakeIntelGen3Board;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kBatchEnd = 0x05000000u;   // MI_BATCH_BUFFER_END

struct Rig {
  FakeIntelGen3Board board;
  driver::DriverRegistry registry;
  driver::DriverHost host;
  IntelGen3Instance* gen3 = nullptr;
  IntelGen3Device* device = nullptr;
  explicit Rig(uint16_t id, uint32_t dcc = 0) : board(id), host(registry, board.services()) {
    if (dcc) board.mmio.poke(reg::kDcc, dcc);
    register_intel_gen3(registry);
    gen3 = static_cast<IntelGen3Instance*>(host.bind_pci(board.graphics()));
    device = gen3 ? gen3->device() : nullptr;
  }
};

GemStatus write_words(IntelGen3Gem& gem, uint32_t handle, uint64_t offset, std::vector<uint32_t> words) {
  return gem.pwrite(handle, offset, ConstByteView(reinterpret_cast<const uint8_t*>(words.data()), words.size() * 4));
}

uint32_t read_word(IntelGen3Gem& gem, uint32_t handle, uint64_t offset) {
  uint32_t v = 0;
  if (gem.pread(handle, offset, ByteView(reinterpret_cast<uint8_t*>(&v), 4)) != GemStatus::Ok) return 0xDEADBEEF;
  return v;
}

uint32_t make_batch(IntelGen3Gem& gem) {
  uint32_t h = 0;
  if (gem.create(4096, &h) != GemStatus::Ok) return 0;
  if (write_words(gem, h, 0, {0, 0, 0, 0, kBatchEnd, 0}) != GemStatus::Ok) return 0;   // MI_NOOP x4, then the end
  return h;
}

void test_params(Rig& rig, IntelGen3Gem& gem, uint16_t id) {
  int32_t v = -1;
  CHECK(gem.get_param(gem::kParamChipsetId, &v) == GemStatus::Ok && v == id);
  CHECK(gem.get_param(gem::kParamNumFencesAvail, &v) == GemStatus::Ok && v == static_cast<int32_t>(rig.device->chip().fence_count()));
  CHECK(gem.get_param(1, &v) == GemStatus::NoDevice && gem.get_param(14, &v) == GemStatus::NoDevice);
  CHECK(gem.get_param(999, &v) == GemStatus::Invalid);
  CHECK(gem.get_param(35, &v) == GemStatus::Ok && v == (rig.device->chip().gen3() ? 1 : 0));
  CHECK(gem.get_param(37, &v) == GemStatus::Ok && v == 0);   // no soft pinning
  CHECK(gem.get_param(40, &v) == GemStatus::Ok && v == 5);
  CHECK(gem.get_param(59, &v) == GemStatus::Ok && v == -22);
  CHECK(gem.get_param(46, &v) == GemStatus::NoDevice);
  uint64_t size = 0, available = 0;
  CHECK(gem.get_aperture(&size, &available) == GemStatus::Ok && size == rig.device->memory().address_space() && available > 0 && available < size);
}

void test_objects(IntelGen3Gem& gem) {
  uint32_t h = 0;
  CHECK(gem.create(0, &h) == GemStatus::Invalid && h == 0);
  CHECK(gem.create(~uint64_t{0}, &h) == GemStatus::TooBig);
  CHECK(gem.create(5000, &h) == GemStatus::Ok && h != 0);
  CHECK(gem.close(h + 100) == GemStatus::NoEntry && gem.close(0) == GemStatus::NoEntry);
  // pwrite / pread.
  uint8_t data[300];
  for (uint32_t i = 0; i < sizeof data; ++i) data[i] = static_cast<uint8_t>(i * 7 + 1);
  CHECK(gem.pwrite(h, 4000, ConstByteView(data, sizeof data)) == GemStatus::Ok);   // crosses into the second page
  uint8_t back[300] = {};
  CHECK(gem.pread(h, 4000, ByteView(back, sizeof back)) == GemStatus::Ok && memcmp(back, data, sizeof data) == 0);
  CHECK(gem.pread(h, 8192 - 10, ByteView(back, 11)) == GemStatus::Invalid);   // past the rounded size
  CHECK(gem.pread(h, 9000, ByteView(back, 0)) == GemStatus::Ok);            // size 0 first
  CHECK(gem.pwrite(h + 50, 0, ConstByteView(data, 4)) == GemStatus::NoEntry);
  // mmap.
  ByteView view;
  CHECK(gem.mmap(h, 4000, 300, 0, &view) == GemStatus::Ok && view.size() == 300 && memcmp(view.data(), data, 300) == 0);
  CHECK(gem.mmap(h, 0, 1, 1, &view) == GemStatus::NoDevice);
  CHECK(gem.mmap(h, 0, 1, 2, &view) == GemStatus::Invalid);
  CHECK(gem.mmap(h, 8000, 1000, 0, &view) == GemStatus::Invalid && gem.mmap(h, 0, 0, 0, &view) == GemStatus::Invalid);
  uint64_t fake_offset = 1;
  CHECK(gem.mmap_gtt(h, &fake_offset) == GemStatus::NoDevice && fake_offset == 0);
  CHECK(gem.mmap_gtt(h + 9, &fake_offset) == GemStatus::NoEntry);
  // Domains.
  CHECK(gem.set_domain(h, gem::kDomainRender, 0) == GemStatus::Invalid);
  CHECK(gem.set_domain(h, gem::kDomainCpu | gem::kDomainGtt, gem::kDomainCpu) == GemStatus::Invalid);
  CHECK(gem.set_domain(h, gem::kDomainGtt, gem::kDomainGtt) == GemStatus::Ok);
  CHECK(gem.set_domain(h, gem::kDomainCpu, 0) == GemStatus::Ok && gem.set_domain(h, 0, 0) == GemStatus::Ok);
  CHECK(gem.sw_finish(h) == GemStatus::Ok && gem.sw_finish(h + 9) == GemStatus::NoEntry);
  // Busy and wait on an object the GPU never saw.
  uint32_t busy = 7;
  int64_t timeout = 0;
  CHECK(gem.busy(h, &busy) == GemStatus::Ok && busy == 0);
  CHECK(gem.wait(h, 0, &timeout) == GemStatus::Ok && gem.wait(h, 1, &timeout) == GemStatus::Invalid);
  CHECK(gem.wait(h + 9, 0, &timeout) == GemStatus::NoEntry);
  CHECK(gem.throttle() == GemStatus::Ok);
  // Madvise and purging: an object without pages marked DONTNEED is purged at once.
  uint32_t retained = 9, fresh = 0;
  CHECK(gem.madvise(h, 7, &retained) == GemStatus::Invalid);
  CHECK(gem.madvise(h, gem::kDontNeed, &retained) == GemStatus::Ok && retained == 1);   // it has pages: kept until memory is needed
  CHECK(gem.madvise(h, gem::kWillNeed, &retained) == GemStatus::Ok && retained == 1);
  CHECK(gem.create(4096, &fresh) == GemStatus::Ok);
  CHECK(gem.madvise(fresh, gem::kDontNeed, &retained) == GemStatus::Ok && retained == 0);
  CHECK(gem.pread(fresh, 0, ByteView(back, 4)) == GemStatus::Fault);
  CHECK(gem.madvise(fresh, gem::kWillNeed, &retained) == GemStatus::Ok && retained == 0);   // purged is sticky
  CHECK(gem.close(fresh) == GemStatus::Ok && gem.close(h) == GemStatus::Ok);
  CHECK(gem.object_count() == 0);
}

void test_tiling(Rig& rig, IntelGen3Gem& gem) {
  uint32_t h = 0;
  CHECK(gem.create(64 * 1024, &h) == GemStatus::Ok);
  GemTiling t;
  t.mode = 3;
  CHECK(gem.set_tiling(h, &t) == GemStatus::Invalid);
  t = GemTiling{gem::kTilingX, 0};
  CHECK(gem.set_tiling(h, &t) == GemStatus::Invalid);
  t = GemTiling{gem::kTilingX, 1000};
  CHECK(gem.set_tiling(h, &t) == GemStatus::Invalid);
  t = GemTiling{gem::kTilingX, 16384};
  CHECK(gem.set_tiling(h, &t) == GemStatus::Invalid);
  t = GemTiling{gem::kTilingX, 2048};
  CHECK(gem.set_tiling(h, &t) == GemStatus::Ok && t.mode == gem::kTilingX && t.stride == 2048);
  GemTiling got;
  CHECK(gem.get_tiling(h, &got) == GemStatus::Ok && got.mode == gem::kTilingX && got.stride == 2048 && got.swizzle == t.swizzle);
  CHECK(gem.get_tiling(h + 9, &got) == GemStatus::NoEntry);
  // A tiled target that needs a fence: bound at its fence size and alignment, the fence written (9.3, 9.4).
  const uint32_t batch = make_batch(gem);
  GemExecObject list[2];
  list[0].handle = h;
  list[0].flags = gem::kObjectNeedsFence;
  list[1].handle = batch;
  GemExecParams p;
  CHECK(gem.execbuffer(ArrayView<GemExecObject>(list, 2), p) == GemStatus::Ok);
  const uint64_t fence_bytes = fence_region_bytes(rig.device->chip(), 64 * 1024);
  CHECK(fence_bytes != 0 && (list[0].offset & (fence_bytes - 1)) == 0 && list[0].offset < rig.device->memory().mappable_bytes());
  bool fenced = false;
  for (uint32_t i = 0; i < rig.device->chip().fence_count(); ++i) fenced |= rig.board.mmio.peek(reg::fence(i)) != 0;
  CHECK(fenced);
  // Back to linear: the fence is given up.
  t = GemTiling{gem::kTilingNone, 0};
  CHECK(gem.set_tiling(h, &t) == GemStatus::Ok && t.mode == gem::kTilingNone && t.stride == 0);
  uint32_t live = 0;
  for (uint32_t i = 0; i < rig.device->chip().fence_count(); ++i) live += rig.device->fences().owner_of(i) != IntelGen3Fences::kNoOwner;
  CHECK(live == 0);
  CHECK(gem.close(h) == GemStatus::Ok && gem.close(batch) == GemStatus::Ok);
}

void test_execbuffer(Rig& rig, IntelGen3Gem& gem) {
  const uint32_t batch = make_batch(gem);
  uint32_t target = 0, other = 0;
  CHECK(batch != 0 && gem.create(8192, &target) == GemStatus::Ok && gem.create(4096, &other) == GemStatus::Ok);
  GemRelocation reloc;
  reloc.target_handle = target;
  reloc.delta = 0x10;
  reloc.offset = 8;
  reloc.presumed_offset = ~uint64_t{0};
  reloc.read_domains = gem::kDomainRender;
  reloc.write_domain = gem::kDomainRender;
  GemExecObject list[2];
  list[0].handle = target;
  list[1].handle = batch;
  list[1].relocations = ArrayView<GemRelocation>(&reloc, 1);
  GemExecParams p;
  const size_t before = rig.board.streamer.batches.size();
  CHECK(gem.execbuffer(ArrayView<GemExecObject>(list, 2), p) == GemStatus::Ok);
  CHECK(rig.board.streamer.batches.size() == before + 1);
  if (rig.board.streamer.batches.size() == before + 1) {
    // MI_BATCH_BUFFER_START's address dword: bit 0 set for a non-secure batch (10.3).
    const uint64_t a = rig.board.streamer.batches.back().address;
    CHECK((a & ~uint64_t{1}) == list[1].offset && (a & 1) == 1);
  }
  CHECK(list[0].offset >= gem::kLowReserve && list[1].offset >= gem::kLowReserve && list[1].offset < rig.device->memory().mappable_bytes());
  CHECK(read_word(gem, batch, 8) == static_cast<uint32_t>(list[0].offset + 0x10));
  CHECK(reloc.presumed_offset == list[0].offset);
  uint32_t busy = 9;
  int64_t timeout = 1'000'000'000;
  CHECK(gem.wait(target, 0, &timeout) == GemStatus::Ok && gem.busy(target, &busy) == GemStatus::Ok && busy == 0);
  // The relocation is skipped when the presumed offset is current: a changed batch word stays as written.
  CHECK(write_words(gem, batch, 8, {0}) == GemStatus::Ok);
  CHECK(gem.execbuffer(ArrayView<GemExecObject>(list, 2), p) == GemStatus::Ok && read_word(gem, batch, 8) == 0);
  // Handle LUT and batch-first.
  reloc.target_handle = 1;   // index of `target`
  reloc.presumed_offset = 0;
  GemExecObject lut[2];
  lut[0].handle = batch;
  lut[0].relocations = ArrayView<GemRelocation>(&reloc, 1);
  lut[1].handle = target;
  GemExecParams pl;
  pl.flags = gem::kExecHandleLut | gem::kExecBatchFirst | gem::kExecRender;
  CHECK(gem.execbuffer(ArrayView<GemExecObject>(lut, 2), pl) == GemStatus::Ok && read_word(gem, batch, 8) == static_cast<uint32_t>(lut[1].offset + 0x10));

  // The argument rules, in the order of 17.
  auto run = [&](GemExecParams params, GemExecObject* objects, uint32_t n) { return gem.execbuffer(ArrayView<GemExecObject>(objects, n), params); };
  GemExecObject one[1];
  one[0].handle = batch;
  GemExecParams bad;
  CHECK(run(bad, one, 0) == GemStatus::Invalid);
  bad.flags = gem::kExecSecure;
  CHECK(run(bad, one, 1) == GemStatus::Perm);
  bad.privileged = true;
  CHECK(run(bad, one, 1) == GemStatus::Ok);
  bad = GemExecParams{};
  bad.flags = gem::kExecFenceOut;
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad.flags = gem::kExecGen7SolReset;
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad.flags = gem::kExecConstantsMask;
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad.flags = 1ull << 40;
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad.flags = 2;   // BSD: no such ring on Gen3
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad = GemExecParams{};
  bad.context = 1;
  CHECK(run(bad, one, 1) == GemStatus::NoEntry);
  bad = GemExecParams{};
  bad.batch_len = 12;
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad.batch_len = 8192;
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad = GemExecParams{};
  bad.dr1 = 1;
  CHECK(run(bad, one, 1) == GemStatus::Invalid);
  bad = GemExecParams{};
  bad.dr4 = 0xFFFFFFFFu;
  CHECK(run(bad, one, 1) == GemStatus::Ok);
  GemExecParams ok;
  one[0].flags = gem::kObjectWrite;
  CHECK(run(ok, one, 1) == GemStatus::Invalid);   // the batch written
  one[0].flags = gem::kObjectPinned;
  CHECK(run(ok, one, 1) == GemStatus::Invalid);   // soft pinning is not offered
  one[0].flags = 1ull << 20;
  CHECK(run(ok, one, 1) == GemStatus::Invalid);
  one[0].flags = 0;
  one[0].alignment = 3000;
  CHECK(run(ok, one, 1) == GemStatus::Invalid);
  one[0].alignment = 0;
  one[0].handle = 4242;
  CHECK(run(ok, one, 1) == GemStatus::NoEntry);
  GemExecObject twice[2];
  twice[0].handle = twice[1].handle = batch;
  CHECK(run(ok, twice, 2) == GemStatus::Invalid);
  // Relocation rules.
  GemExecObject r[2];
  r[0].handle = target;
  r[1].handle = batch;
  r[1].relocations = ArrayView<GemRelocation>(&reloc, 1);
  reloc = GemRelocation{other, 0, 8, 0, gem::kDomainRender, 0};
  CHECK(run(ok, r, 2) == GemStatus::NoEntry);   // the target is not in the list
  reloc = GemRelocation{target, 0, 6, 0, gem::kDomainRender, 0};
  CHECK(run(ok, r, 2) == GemStatus::Invalid);   // not dword aligned
  reloc = GemRelocation{target, 0, 4096, 0, gem::kDomainRender, 0};
  CHECK(run(ok, r, 2) == GemStatus::Invalid);   // past the holder
  reloc = GemRelocation{target, 0, 8, 0, gem::kDomainCpu, 0};
  CHECK(run(ok, r, 2) == GemStatus::Invalid);   // a CPU domain
  reloc = GemRelocation{target, 0, 8, 0, gem::kDomainRender, gem::kDomainRender | gem::kDomainSampler};
  CHECK(run(ok, r, 2) == GemStatus::Invalid);   // two write domains
  GemExecParams lutp;
  lutp.flags = gem::kExecHandleLut;
  reloc = GemRelocation{2, 0, 8, 0, gem::kDomainRender, 0};
  CHECK(run(lutp, r, 2) == GemStatus::NoEntry);   // index outside the list

  // A hung request: wait times out with ETIME, busy says so, throttle waits for it after 20 ms.
  rig.board.streamer.execute = false;
  GemExecObject h[2];
  h[0].handle = other;
  h[0].flags = gem::kObjectWrite;
  h[1].handle = batch;
  CHECK(run(ok, h, 2) == GemStatus::Ok);
  uint32_t busy_bits = 0;
  CHECK(gem.busy(other, &busy_bits) == GemStatus::Ok && busy_bits == (gem::kBusyRenderReader | gem::kBusyRenderWriter));
  int64_t poll = 0;
  CHECK(gem.wait(other, 0, &poll) == GemStatus::Time);
  int64_t some = 2'000'000;   // 2 ms
  CHECK(gem.wait(other, 0, &some) == GemStatus::Time && some == 0);
  // A relocation that has to be patched into a batch which the outstanding request still reads waits for that request first; here it
  // is hung, so the wait ends with the hang recovery (which abandons it), and only then is the dword written.
  GemRelocation late{other, 0x20, 8, 0, gem::kDomainRender, 0};   // presumed offset 0: must be patched
  GemExecObject again[2];
  again[0].handle = other;
  again[1].handle = batch;
  again[1].relocations = ArrayView<GemRelocation>(&late, 1);
  const uint32_t recoveries = rig.device->recoveries();
  CHECK(run(ok, again, 2) == GemStatus::Ok);
  CHECK(rig.device->recoveries() == recoveries + 1);   // the call waited for the hung request instead of patching under it
  CHECK(read_word(gem, batch, 8) == static_cast<uint32_t>(again[0].offset + 0x20) && late.presumed_offset == again[0].offset);
  rig.board.streamer.execute = true;
  rig.board.mmio.poke(reg::kRingTail, rig.board.mmio.peek(reg::kRingTail));   // let the model move on
  int64_t forever = -1;
  CHECK(gem.wait(other, 0, &forever) == GemStatus::Ok);
  CHECK(gem.busy(other, &busy_bits) == GemStatus::Ok && busy_bits == 0);
  CHECK(gem.throttle() == GemStatus::Ok);
  CHECK(gem.close(target) == GemStatus::Ok && gem.close(other) == GemStatus::Ok && gem.close(batch) == GemStatus::Ok);
  CHECK(gem.object_count() == 0);
}

// The shrinker: purge DONTNEED, save and restore the rest; with bit-17 swizzling the pages whose bit 17 changed get their halves swapped
// so that the tiled layout the GPU sees stays the same (9.5). pread/pwrite apply the same correction.
void test_shrink(Rig& rig, IntelGen3Gem& gem) {
  const SwizzleModes s = rig.device->swizzle();
  const bool bit17 = swizzle_uses_bit17(s.x);
  uint32_t tiled = 0, keep = 0, junk = 0, spacer = 0;
  constexpr uint64_t kBytes = 256 * 1024;   // spans two 128 KiB bit-17 strides
  CHECK(gem.create(kBytes, &tiled) == GemStatus::Ok && gem.create(4096, &keep) == GemStatus::Ok && gem.create(4096, &junk) == GemStatus::Ok);
  GemTiling t{gem::kTilingX, 2048};
  CHECK(gem.set_tiling(tiled, &t) == GemStatus::Ok && t.mode == gem::kTilingX);
  if (bit17) {
    CHECK(t.swizzle == static_cast<uint32_t>(Swizzle::Bit9_10));   // 9_10_17 reported as 9_10
    GemTiling g;
    CHECK(gem.get_tiling(tiled, &g) == GemStatus::Ok && g.phys_swizzle == 5);
  }
  std::vector<uint8_t> pattern(kBytes);
  for (uint64_t i = 0; i < kBytes; ++i) pattern[i] = static_cast<uint8_t>((i * 131) ^ (i >> 7));
  CHECK(gem.pwrite(tiled, 0, ConstByteView(pattern.data(), kBytes)) == GemStatus::Ok);
  // In memory, a page with bus bit 17 set holds each 64-byte piece in the other half of its 128-byte span.
  ByteView raw;
  CHECK(gem.mmap(tiled, 0, kBytes, 0, &raw) == GemStatus::Ok);
  uint32_t flipped_pages = 0;
  for (uint64_t page = 0; page < kBytes / 4096; ++page) {
    const bool flip = bit17 && (gem.page_bus(tiled, page) >> 17 & 1);
    flipped_pages += flip;
    const uint64_t at = page * 4096 + 5;
    CHECK(raw[flip ? at ^ 64 : at] == pattern[at]);
  }
  if (bit17) CHECK(flipped_pages > 0 && flipped_pages < kBytes / 4096);
  CHECK(write_words(gem, keep, 0, {0x11223344}) == GemStatus::Ok && write_words(gem, junk, 0, {1}) == GemStatus::Ok);
  uint32_t retained = 0;
  CHECK(gem.madvise(junk, gem::kDontNeed, &retained) == GemStatus::Ok && retained == 1);
  // Swap everything out, then take memory so that the pages come back at other addresses.
  const uint64_t freed = gem.shrink(~uint64_t{0});
  CHECK(freed >= kBytes + 8192);
  CHECK(gem.madvise(junk, gem::kWillNeed, &retained) == GemStatus::Ok && retained == 0);   // purged
  CHECK(gem.create(128 * 1024, &spacer) == GemStatus::Ok && write_words(gem, spacer, 0, {7}) == GemStatus::Ok);
  std::vector<uint8_t> back(kBytes);
  CHECK(gem.pread(tiled, 0, ByteView(back.data(), kBytes)) == GemStatus::Ok && back == pattern);
  CHECK(gem.mmap(tiled, 0, kBytes, 0, &raw) == GemStatus::Ok);
  for (uint64_t page = 0; page < kBytes / 4096; ++page) {
    const bool flip = bit17 && (gem.page_bus(tiled, page) >> 17 & 1);
    const uint64_t at = page * 4096 + 77;
    CHECK(raw[flip ? at ^ 64 : at] == pattern[at]);   // the layout the GPU sees is the one written
  }
  CHECK(read_word(gem, keep, 0) == 0x11223344);
  uint8_t b[4];
  CHECK(gem.pread(junk, 0, ByteView(b, 4)) == GemStatus::Fault);
  CHECK(gem.close(tiled) == GemStatus::Ok && gem.close(keep) == GemStatus::Ok && gem.close(junk) == GemStatus::Ok && gem.close(spacer) == GemStatus::Ok);
}

void test_pin_and_aperture(Rig& rig, IntelGen3Gem& gem) {
  uint64_t size = 0, before = 0, during = 0, after = 0;
  CHECK(gem.get_aperture(&size, &before) == GemStatus::Ok);
  uint32_t h = 0;
  uint64_t address = 0;
  CHECK(gem.create(1 << 20, &h) == GemStatus::Ok && gem.pin(h, true, &address) == GemStatus::Ok);
  CHECK(address >= gem::kLowReserve && address + (1 << 20) <= rig.device->memory().mappable_bytes());
  CHECK(gem.get_aperture(&size, &during) == GemStatus::Ok && during == before - (1 << 20));
  CHECK(gem.pin(h + 9, true, &address) == GemStatus::NoEntry);
  gem.unpin(h);
  CHECK(gem.get_aperture(&size, &after) == GemStatus::Ok && after == before);   // bound but not pinned counts as available
  CHECK(gem.close(h) == GemStatus::Ok && gem.object_count() == 0);
}

// Pages that cannot be had: ENOMEM, nothing left behind.
void test_out_of_memory(Rig& rig, IntelGen3Gem& gem) {
  uint32_t h = 0;
  CHECK(gem.create(32ull << 20, &h) == GemStatus::Ok);
  uint8_t b[4] = {};
  CHECK(gem.pwrite(h, 0, ConstByteView(b, 4)) == GemStatus::Ok);   // fits the arena once
  uint32_t second = 0;
  CHECK(gem.create(48ull << 20, &second) == GemStatus::Ok);
  CHECK(gem.pwrite(second, 0, ConstByteView(b, 4)) == GemStatus::NoMemory);
  (void)rig;
  CHECK(gem.close(h) == GemStatus::Ok && gem.close(second) == GemStatus::Ok && gem.object_count() == 0);
}

void run_chip(uint16_t id, uint32_t dcc = 0) {
  Rig rig(id, dcc);
  CHECK(rig.device != nullptr && rig.gen3->gem() != nullptr);
  if (!rig.device || !rig.gen3->gem()) {
    printf("  chip %04x did not start\n", id);
    return;
  }
  IntelGen3Gem& gem = *rig.gen3->gem();
  test_params(rig, gem, id);
  test_objects(gem);
  test_tiling(rig, gem);
  test_execbuffer(rig, gem);
  test_shrink(rig, gem);
  test_pin_and_aperture(rig, gem);
  test_out_of_memory(rig, gem);
  // Objects left open (one bound, with a fence) are given back when the driver stops.
  uint32_t left = 0, batch = make_batch(gem);
  CHECK(gem.create(64 * 1024, &left) == GemStatus::Ok && batch != 0);
  GemTiling t{gem::kTilingX, 2048};
  CHECK(gem.set_tiling(left, &t) == GemStatus::Ok);
  GemExecObject list[2];
  list[0].handle = left;
  list[0].flags = gem::kObjectNeedsFence;
  list[1].handle = batch;
  CHECK(gem.execbuffer(ArrayView<GemExecObject>(list, 2), GemExecParams{}) == GemStatus::Ok);
  rig.gen3->stop();
  CHECK(rig.gen3->gem() == nullptr);
  CHECK(rig.board.arena.live_device_allocations() == 0);
  CHECK(rig.board.mmio.violations().empty() && rig.board.gtt().violations().empty());
}

}  // namespace

int main() {
  run_chip(0x2772);                              // 945G: swizzle none
  run_chip(0x2772, 2);                           // 945G dual channel interleaved: 9_10_11
  run_chip(0xa001, 2 | (1u << 9));               // Pineview with bit-17 swizzling
  run_chip(0x3577);                              // i830 (Gen2)
  run_chip(0x29b2);                              // G33
  if (g_failed) {
    printf("IntelGen3GemTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3GemTest: all checks passed\n");
  return 0;
}
