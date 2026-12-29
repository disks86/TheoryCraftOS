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

// The IB side of submission (docs/Hardware/Nvidia/NV50Tesla.md 10.4) and the indexed draw that reads the index buffer through its own IB
// entry (11.4). A model of the DMA pusher written from 10.4 walks the IB from GET to the published PUT, decodes each entry by the
// document's bit layout (not through nv50_ib_decode), fetches the segment from a flat VM, keeps MGET for the main-ring segments, counts
// IB_EMPTY, and decodes the method headers across segment boundaries (a long non-increasing header whose data is the next segment). A
// model of the 3D class's element methods applies U8_SETUP / U16_SETUP (OFFSET in bytes skipped, COUNT elements taken) and collects the
// indices, so a draw from the index buffer is compared index for index with the inline form of the same draw.
#include <stdint.h>
#include <map>
#include <vector>
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Graphics.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50IbRing.hpp"

using namespace hardware::nv_nv50;
using S = Nv50GfxStatus;
namespace d3 = mthd_d3;

namespace {

// The VM: a flat window near the top of the 40-bit space, so that the high address byte matters. The pushbuffer sits at its start, the
// index buffer 1 MiB in.
constexpr uint64_t kBase = 0xfe00000000ull;
constexpr uint64_t kWords = (10u << 20) / 4;
constexpr uint64_t kIndexOffset = 1u << 20;
constexpr uint32_t kPushWords = (1u << 20) / 4;

struct Vm {
  std::vector<uint32_t> words = std::vector<uint32_t>(kWords, 0);
  bool in(uint64_t a, uint64_t n) const { return a >= kBase && (a - kBase) / 4 <= kWords && n <= kWords - (a - kBase) / 4; }
  void set8(uint64_t a, uint8_t v) {
    uint32_t& w = words[(a - kBase) / 4];
    const uint32_t shift = 8 * static_cast<uint32_t>(a & 3);
    w = (w & ~(0xffu << shift)) | (uint32_t{v} << shift);
  }
  ArrayView<uint32_t> push_view() { return ArrayView<uint32_t>(words.data(), kPushWords); }
};

struct Call {
  uint32_t subc, method, data;
};

// The pusher and the 3D element model.
struct Gpu {
  Vm& vm;
  uint32_t get = 0;
  uint64_t mget = 0;
  int ib_empty = 0, fault = 0, bad_header = 0, element_errors = 0;
  std::vector<Call> calls;
  std::vector<uint32_t> elements;
  std::vector<uint32_t> setups;   // every SETUP value written, in order
  int begins = 0, ends = 0;
  // Header state carried across segments.
  uint32_t remaining = 0, method = 0, subc = 0;
  bool incr = false, want_count = false;
  // SETUP state: bytes still to skip and elements still to take; active while COUNT was non-zero.
  uint32_t setup_method = 0, skip = 0, take = 0;
  bool setup_active = false;

  explicit Gpu(Vm& v) : vm(v) {}

  void run(ArrayView<const uint32_t> ring, uint32_t put) {
    const uint32_t entries = static_cast<uint32_t>(ring.size() / 2);
    while (get != put) {
      const uint32_t w0 = ring[2 * get], w1 = ring[2 * get + 1];
      const uint64_t address = (uint64_t{w1 & 0xff} << 32) | (w0 & 0xfffffffcu);
      const uint32_t length = (w1 >> 10) & 0x1fffff;
      const bool not_main = (w1 >> 9) & 1;
      get = get + 1 == entries ? 0 : get + 1;
      if (length == 0) {
        ++ib_empty;
        continue;
      }
      if (!vm.in(address, length) || (w0 & 3) != 0 || (w1 & 0x100) != 0) {
        ++fault;
        continue;
      }
      for (uint32_t i = 0; i < length; ++i) word(vm.words[(address - kBase) / 4 + i]);
      if (!not_main) mget = address + uint64_t{length} * 4;
    }
  }

  void word(uint32_t w) {
    if (want_count) {
      want_count = false;
      remaining = w & 0xffffff;
      if (remaining == 0) ++bad_header;
      return;
    }
    if (remaining != 0) {
      call(subc, method, w);
      if (incr) method += 4;
      --remaining;
      return;
    }
    subc = (w >> 13) & 7;
    method = w & 0x1ffc;
    const uint32_t count = (w >> 18) & 0x7ff;
    if ((w >> 29) == 0 && (w & 0xffff0003u) == 0x00030000u) {
      incr = false;
      want_count = true;
    } else if ((w >> 29) == 0 || (w >> 29) == 2) {
      incr = (w >> 29) == 0;
      remaining = count;
      if (count == 0) ++bad_header;
    } else {
      ++bad_header;
    }
  }

  void take_element(uint32_t value, uint32_t bytes_in_word) {
    if (!setup_active) return elements.push_back(value);
    if (skip >= bytes_in_word) {
      skip -= bytes_in_word;
      return;
    }
    if (skip != 0) ++element_errors;   // OFFSET must land on an element boundary
    if (take == 0) return;             // padding after the last element of the run
    elements.push_back(value);
    --take;
  }

  void call(uint32_t s, uint32_t m, uint32_t data) {
    calls.push_back({s, m, data});
    if (s != kNv50Subc3d) return;
    if (m == d3::VB_ELEMENT_U8_SETUP || m == d3::VB_ELEMENT_U16_SETUP) {
      setups.push_back(data);
      if (data == 0) {
        if (setup_active && take != 0) ++element_errors;   // fewer elements arrived than COUNT promised
        setup_active = false;
        return;
      }
      setup_active = true;
      setup_method = m;
      skip = data >> 30;
      take = data & 0x3fffffff;
      return;
    }
    if (m == d3::VERTEX_BEGIN_GL) ++begins;
    if (m == d3::VERTEX_END_GL) {
      ++ends;
      if (setup_active) ++element_errors;   // the setup must be back to 0 before the end
    }
    if (m == d3::VB_ELEMENT_U8) {
      if (setup_active && setup_method != d3::VB_ELEMENT_U8_SETUP) ++element_errors;
      for (uint32_t k = 0; k < 4; ++k) take_element((data >> (8 * k)) & 0xff, 1);
    } else if (m == d3::VB_ELEMENT_U16) {
      if (setup_active && setup_method != d3::VB_ELEMENT_U16_SETUP) ++element_errors;
      for (uint32_t k = 0; k < 2; ++k) take_element((data >> (16 * k)) & 0xffff, 2);
    } else if (m == d3::VB_ELEMENT_U32) {
      if (setup_active) ++element_errors;
      elements.push_back(data);
    }
  }

  uint32_t last(uint32_t m) const {
    uint32_t v = 0xdeadbeef;
    for (const Call& c : calls)
      if (c.subc == kNv50Subc3d && c.method == m) v = c.data;
    return v;
  }
};

struct Ring {
  std::vector<uint32_t> storage;
  Nv50IbRing ring;
  explicit Ring(uint32_t entries = kNv50IbNouveauEntries)
      : storage(uint64_t{entries} * 2, 0), ring(ArrayView<uint32_t>(storage.data(), storage.size())) {}
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(storage.data(), storage.size()); }
};

void entry_encoding() {
  Nv50IbEntry e;
  e.address = 0x1234567890ull;
  e.words = 0x1234;
  e.not_main = true;
  e.no_prefetch = true;
  uint32_t w[2] = {};
  CHECK(nv50_ib_encode(e, w));
  CHECK(w[0] == 0x34567890u && w[1] == (0x12u | 0x200u | (0x1234u << 10) | 0x80000000u));
  const Optional<Nv50IbEntry> back = nv50_ib_decode(w[0], w[1]);
  CHECK(back.has_value() && back->address == e.address && back->words == e.words && back->not_main && back->no_prefetch);
  e.not_main = e.no_prefetch = false;
  e.words = kNv50IbMaxWords;
  e.address = 0x1000;
  CHECK(nv50_ib_encode(e, w) && w[0] == 0x1000 && w[1] == (0x1fffffu << 10));
  // Refusals: misaligned, beyond 40 bits, crossing 2^40, empty (IB_EMPTY), too long.
  uint32_t keep[2] = {7, 7};
  Nv50IbEntry bad = e;
  bad.address = 0x1002;
  CHECK(!nv50_ib_encode(bad, keep) && keep[0] == 7 && keep[1] == 7);
  bad.address = kNv50IbAddressLimit;
  CHECK(!nv50_ib_encode(bad, keep));
  bad.address = kNv50IbAddressLimit - 8;
  bad.words = 3;
  CHECK(!nv50_ib_encode(bad, keep));
  bad.words = 2;
  CHECK(nv50_ib_encode(bad, keep) && keep[1] == (0xffu | (2u << 10)));
  bad = e;
  bad.words = 0;
  CHECK(!nv50_ib_encode(bad, keep));
  bad.words = kNv50IbMaxWords + 1;
  CHECK(!nv50_ib_encode(bad, keep));
  CHECK(!nv50_ib_encode(e, nullptr));
  // Decode refusals: address bits 1:0, the unknown bit 8, length 0.
  CHECK(!nv50_ib_decode(0x1001, 1u << 10).has_value());
  CHECK(!nv50_ib_decode(0x1000, (1u << 10) | 0x100).has_value());
  CHECK(!nv50_ib_decode(0x1000, 0x200).has_value());
  CHECK(nv50_ib_decode(0x1000, 1u << 10).has_value());
}

void ring_rules() {
  Ring r;
  CHECK(r.ring.valid() && r.ring.entries() == 1024 && r.ring.free_entries() == 1023);
  Nv50IbEntry e;
  e.address = kBase;
  e.words = 1;
  for (int i = 0; i < 1023; ++i) CHECK(r.ring.push(e));
  CHECK(!r.ring.push(e) && r.ring.put() == 1023 && r.ring.free_entries() == 0);
  CHECK(r.ring.publish() == 1023 && r.ring.pending() == 1023);
  // GET moves forward only, up to the published PUT, and inside the ring.
  CHECK(r.ring.update_get(500) && r.ring.get() == 500 && r.ring.free_entries() == 500);
  CHECK(!r.ring.update_get(400) && r.ring.get() == 500);
  CHECK(!r.ring.update_get(1024) && !r.ring.update_get(0xffffffff));
  CHECK(r.ring.update_get(1023) && r.ring.pending() == 0 && r.ring.free_entries() == 1023);
  // Wrap: PUT goes through 1023 to 0.
  CHECK(r.ring.push(e) && r.ring.put() == 0);
  CHECK(r.ring.push(e) && r.ring.put() == 1);
  CHECK(!r.ring.update_get(1));   // not published yet
  const uint32_t mark = r.ring.put();
  CHECK(r.ring.push(e) && r.ring.push(e) && r.ring.put() == 3);
  CHECK(r.ring.rewind(mark) && r.ring.put() == 1);
  CHECK(!r.ring.rewind(1000));   // before the published PUT
  CHECK(!r.ring.rewind(2));      // after the current PUT
  CHECK(r.ring.publish() == 1 && r.ring.update_get(1) && r.ring.get() == 1);
  CHECK(!r.ring.rewind(0) && r.ring.put() == 1);
  // An invalid entry is refused and changes nothing.
  Nv50IbEntry z = e;
  z.words = 0;
  CHECK(!r.ring.push(z) && r.ring.put() == 1);
  r.ring.reset();
  CHECK(r.ring.get() == 0 && r.ring.put() == 0 && r.ring.published() == 0);
  // Rings that cannot be used: an odd number of words, a single entry, nothing.
  std::vector<uint32_t> odd(5), one(2);
  Nv50IbRing ro(ArrayView<uint32_t>(odd.data(), odd.size())), r1(ArrayView<uint32_t>(one.data(), one.size())), r0{ArrayView<uint32_t>()};
  CHECK(!ro.valid() && !r1.valid() && !r0.valid());
  CHECK(!ro.push(e) && ro.free_entries() == 0 && ro.publish() == 0 && !ro.update_get(0) && !ro.rewind(0));
  // The pusher sees exactly the entries written.
  Vm vm;
  Ring q;
  Nv50PushBuffer push(vm.push_view());
  CHECK(push.single(2, 0x100, 0xabc));
  Nv50IbEntry p;
  p.address = kBase;
  p.words = push.size();
  CHECK(q.ring.push(p));
  Gpu g(vm);
  g.run(q.view(), q.ring.publish());
  CHECK(g.calls.size() == 1 && g.calls[0].subc == 2 && g.calls[0].method == 0x100 && g.calls[0].data == 0xabc);
  CHECK(g.mget == kBase + 8 && g.ib_empty == 0 && g.fault == 0);
  // An empty entry written behind the ring's back is reported as IB_EMPTY by the model (the ring itself never writes one).
  q.storage[2 * 1] = static_cast<uint32_t>(kBase);
  q.storage[2 * 1 + 1] = 0xfe;
  g.run(q.view(), 2);
  CHECK(g.ib_empty == 1);
}

void writer_rules() {
  Vm vm;
  Ring r;
  Nv50PushBuffer push(vm.push_view());
  Nv50IbWriter ib(push, kBase, r.ring);
  CHECK(ib.valid() && ib.entries_to_flush() == 0);
  CHECK(ib.flush() && r.ring.put() == 0);   // nothing to flush
  CHECK(push.single(1, 0x200, 1) && push.single(1, 0x204, 2));
  CHECK(ib.entries_to_flush() == 1 && ib.flush() && r.ring.put() == 1 && ib.flushed_words() == 4);
  CHECK(push.single(1, 0x208, 3));
  CHECK(ib.reference(kBase + kIndexOffset, 3, false) && r.ring.put() == 3);
  const Optional<Nv50IbEntry> e0 = nv50_ib_decode(r.storage[0], r.storage[1]);
  const Optional<Nv50IbEntry> e1 = nv50_ib_decode(r.storage[2], r.storage[3]);
  const Optional<Nv50IbEntry> e2 = nv50_ib_decode(r.storage[4], r.storage[5]);
  CHECK(e0.has_value() && e0->address == kBase && e0->words == 4 && !e0->not_main);
  CHECK(e1.has_value() && e1->address == kBase + 16 && e1->words == 2 && !e1->not_main);
  CHECK(e2.has_value() && e2->address == kBase + kIndexOffset && e2->words == 3 && e2->not_main && !e2->no_prefetch);
  // A reference that cannot be encoded or does not fit leaves the ring and the flush point alone.
  CHECK(push.single(1, 0x20c, 4));
  const uint32_t put = r.ring.put(), flushed = ib.flushed_words();
  CHECK(!ib.reference(kBase + 2, 1, false) && !ib.reference(kBase, 0, false) && r.ring.put() == put && ib.flushed_words() == flushed);
  // Mark and rewind; refused once something after the mark was published.
  const Nv50IbWriter::Mark m = ib.mark();
  CHECK(push.single(1, 0x210, 5) && ib.flush());
  CHECK(ib.rewind(m) && push.size() == m.push_words && r.ring.put() == m.ring_put && ib.flushed_words() == m.flushed);
  CHECK(push.single(1, 0x210, 5) && ib.flush());
  (void)r.ring.publish();
  const uint32_t size = push.size();
  CHECK(!ib.rewind(m) && push.size() == size);
  ib.restart();
  CHECK(push.size() == 0 && ib.flushed_words() == 0);
  // An unaligned or out-of-range pushbuffer address makes the writer invalid.
  Nv50IbWriter bad(push, kBase + 2, r.ring), far(push, kNv50IbAddressLimit, r.ring);
  CHECK(!bad.valid() && !bad.flush() && !far.valid());

  // A pushbuffer longer than one entry holds is cut into entries of kNv50IbMaxWords words.
  std::vector<uint32_t> big(uint64_t{kNv50IbMaxWords} + 10, 0);
  Nv50PushBuffer bp(ArrayView<uint32_t>(big.data(), big.size()));
  std::vector<uint32_t> data(uint64_t{kNv50IbMaxWords} + 5, 0x11);
  CHECK(bp.long_non_increasing(0, 0x100, ArrayView<const uint32_t>(data.data(), data.size())));
  Ring br;
  Nv50IbWriter bw(bp, 0x100000, br.ring);
  CHECK(bw.entries_to_flush() == 2 && bw.flush() && br.ring.put() == 2);
  const Optional<Nv50IbEntry> b0 = nv50_ib_decode(br.storage[0], br.storage[1]);
  const Optional<Nv50IbEntry> b1 = nv50_ib_decode(br.storage[2], br.storage[3]);
  CHECK(b0.has_value() && b0->address == 0x100000 && b0->words == kNv50IbMaxWords);
  CHECK(b1.has_value() && b1->address == 0x100000 + uint64_t{kNv50IbMaxWords} * 4 && b1->words == 7);
  // Without room for both entries nothing is written.
  Ring tiny(2);
  Nv50IbWriter tw(bp, 0x100000, tiny.ring);
  CHECK(!tw.flush() && tiny.ring.put() == 0 && tw.flushed_words() == 0);
}

constexpr uint32_t element_bytes(Nv50IndexSize s) { return s == Nv50IndexSize::U8 ? 1 : s == Nv50IndexSize::U16 ? 2 : 4; }

// Writes `values` as elements of `size` into the index buffer at kBase + kIndexOffset.
void fill_indices(Vm& vm, Nv50IndexSize size, const std::vector<uint32_t>& values) {
  const uint32_t bytes = element_bytes(size);
  for (uint64_t i = 0; i < values.size(); ++i)
    for (uint32_t b = 0; b < bytes; ++b) vm.set8(kBase + kIndexOffset + i * bytes + b, static_cast<uint8_t>(values[i] >> (8 * b)));
}

void index_buffer_draws() {
  const Nv50IndexSize sizes[] = {Nv50IndexSize::U8, Nv50IndexSize::U16, Nv50IndexSize::U32};
  for (const Nv50IndexSize size : sizes) {
    const uint32_t bytes = element_bytes(size);
    const uint32_t mask = bytes == 4 ? 0xffffffffu : (1u << (8 * bytes)) - 1;
    std::vector<uint32_t> values(64);
    for (uint32_t i = 0; i < values.size(); ++i) values[i] = (i * 2654435761u + 17) & mask;
    for (uint32_t first = 0; first < 4; ++first) {
      for (const uint32_t count : {1u, 2u, 3u, 5u, 8u, 13u}) {
        Vm vm;
        fill_indices(vm, size, values);
        Ring r;
        Nv50PushBuffer push(vm.push_view());
        Nv50IbWriter ib(push, kBase, r.ring);
        Nv50IndexBufferDraw d;
        d.primitive = 5;
        d.address = kBase + kIndexOffset;
        d.size = size;
        d.first = first;
        d.count = count;
        d.base_vertex = -7;
        d.instances = 2;
        d.first_instance = 3;
        d.restart = size != Nv50IndexSize::U8;
        d.restart_index = mask;
        CHECK(nv50_emit_draw_index_buffer(ib, d) == S::Ok);
        CHECK(ib.flush());
        Gpu g(vm);
        g.run(r.view(), r.ring.publish());
        CHECK(g.fault == 0 && g.ib_empty == 0 && g.bad_header == 0 && g.element_errors == 0);
        CHECK(g.begins == 2 && g.ends == 2);
        bool same = g.elements.size() == 2 * count;
        for (uint32_t i = 0; same && i < 2 * count; ++i) same = g.elements[i] == values[first + i % count];
        CHECK(same);
        // The SETUP words of 11.4: U8 (start & 3) << 30 | count, U16 (odd start) << 31 | count, each reset to 0; none for U32.
        if (size == Nv50IndexSize::U32) {
          CHECK(g.setups.empty());
        } else {
          const uint32_t expected = size == Nv50IndexSize::U8 ? ((first & 3) << 30) | count : ((first & 1) << 31) | count;
          CHECK(g.setups.size() == 4 && g.setups[0] == expected && g.setups[1] == 0 && g.setups[2] == expected && g.setups[3] == 0);
        }
        CHECK(g.last(d3::VB_ELEMENT_BASE) == static_cast<uint32_t>(-7) && g.last(d3::VB_INSTANCE_BASE) == 3);
        CHECK(g.last(d3::PRIM_RESTART_ENABLE) == (d.restart ? 1u : 0u));
        if (d.restart) CHECK(g.last(d3::PRIM_RESTART_INDEX) == mask);
        // The ring: main, indices, main, indices, main; the index entries NOT_MAIN at the word holding element `first`.
        CHECK(r.ring.put() == 5);
        const uint64_t word_address = (kBase + kIndexOffset + uint64_t{first} * bytes) & ~uint64_t{3};
        const uint32_t words = static_cast<uint32_t>(((uint64_t{first} * bytes & 3) + uint64_t{count} * bytes + 3) / 4);
        for (uint32_t i = 0; i < 5; ++i) {
          const Optional<Nv50IbEntry> e = nv50_ib_decode(r.storage[2 * i], r.storage[2 * i + 1]);
          CHECK(e.has_value() && e->not_main == (i % 2 == 1) && !e->no_prefetch);
          if (e.has_value() && e->not_main) CHECK(e->address == word_address && e->words == words);
        }
        // MGET is the end of the last main segment, which is the end of the pushbuffer.
        CHECK(g.mget == kBase + uint64_t{push.size()} * 4);

        // The same draw inline: the same elements and the same state.
        std::vector<uint8_t> raw(uint64_t{count} * bytes);
        for (uint32_t i = 0; i < count; ++i)
          for (uint32_t b = 0; b < bytes; ++b) raw[i * bytes + b] = static_cast<uint8_t>(values[first + i] >> (8 * b));
        Vm vm2;
        Ring r2;
        Nv50PushBuffer push2(vm2.push_view());
        Nv50IbWriter ib2(push2, kBase, r2.ring);
        Nv50IndexedDraw inl;
        inl.primitive = d.primitive;
        inl.indices = ArrayView<const uint8_t>(raw.data(), raw.size());
        inl.size = size;
        inl.base_vertex = d.base_vertex;
        inl.instances = d.instances;
        inl.first_instance = d.first_instance;
        inl.restart = d.restart;
        inl.restart_index = d.restart_index;
        CHECK(nv50_emit_draw_indexed(push2, inl) == S::Ok && ib2.flush());
        Gpu g2(vm2);
        g2.run(r2.view(), r2.ring.publish());
        CHECK(g2.elements == g.elements && g2.begins == g.begins && g2.last(d3::VERTEX_BEGIN_GL) == g.last(d3::VERTEX_BEGIN_GL));
      }
    }
  }
  // The indices the GPU writes itself carry the no-prefetch bit.
  Vm vm;
  Ring r;
  Nv50PushBuffer push(vm.push_view());
  Nv50IbWriter ib(push, kBase, r.ring);
  Nv50IndexBufferDraw d;
  d.address = kBase + kIndexOffset;
  d.count = 3;
  d.gpu_written = true;
  CHECK(nv50_emit_draw_index_buffer(ib, d) == S::Ok && r.ring.put() == 2);
  const Optional<Nv50IbEntry> e = nv50_ib_decode(r.storage[2], r.storage[3]);
  CHECK(e.has_value() && e->not_main && e->no_prefetch && e->words == 3);
}

void long_index_runs() {
  // More indices than one IB entry holds: U32 from element 3, two runs of at most kNv50IbMaxWords words.
  Vm vm;
  const uint32_t count = kNv50IbMaxWords + 5;
  std::vector<uint32_t> values(uint64_t{count} + 3);
  for (uint32_t i = 0; i < values.size(); ++i) values[i] = i ^ 0x5a5a5a5au;
  fill_indices(vm, Nv50IndexSize::U32, values);
  Ring r;
  Nv50PushBuffer push(vm.push_view());
  Nv50IbWriter ib(push, kBase, r.ring);
  Nv50IndexBufferDraw d;
  d.address = kBase + kIndexOffset;
  d.first = 3;
  d.count = count;
  CHECK(nv50_emit_draw_index_buffer(ib, d) == S::Ok && ib.flush() && r.ring.put() == 5);
  const Optional<Nv50IbEntry> a = nv50_ib_decode(r.storage[2], r.storage[3]);
  const Optional<Nv50IbEntry> b = nv50_ib_decode(r.storage[6], r.storage[7]);
  CHECK(a.has_value() && a->address == kBase + kIndexOffset + 12 && a->words == kNv50IbMaxWords);
  CHECK(b.has_value() && b->address == kBase + kIndexOffset + 12 + uint64_t{kNv50IbMaxWords} * 4 && b->words == 5);
  Gpu g(vm);
  g.run(r.view(), r.ring.publish());
  CHECK(g.bad_header == 0 && g.fault == 0 && g.element_errors == 0 && g.begins == 1 && g.ends == 1);
  bool same = g.elements.size() == count;
  for (uint32_t i = 0; same && i < count; ++i) same = g.elements[i] == values[3 + i];
  CHECK(same);

  // U8 with an unaligned start over a run boundary: the second run starts word-aligned with OFFSET 0.
  Vm vm8;
  const uint32_t count8 = kNv50IbMaxWords * 4 + 9;
  std::vector<uint32_t> v8(uint64_t{count8} + 2);
  for (uint32_t i = 0; i < v8.size(); ++i) v8[i] = (i * 7 + 1) & 0xff;
  fill_indices(vm8, Nv50IndexSize::U8, v8);
  Ring r8;
  Nv50PushBuffer push8(vm8.push_view());
  Nv50IbWriter ib8(push8, kBase, r8.ring);
  d.size = Nv50IndexSize::U8;
  d.first = 2;
  d.count = count8;
  CHECK(nv50_emit_draw_index_buffer(ib8, d) == S::Ok && ib8.flush());
  Gpu g8(vm8);
  g8.run(r8.view(), r8.ring.publish());
  CHECK(g8.bad_header == 0 && g8.fault == 0 && g8.element_errors == 0);
  CHECK(g8.setups.size() == 4 && g8.setups[0] == ((2u << 30) | (kNv50IbMaxWords * 4 - 2)) && g8.setups[2] == 11);
  same = g8.elements.size() == count8;
  for (uint32_t i = 0; same && i < count8; ++i) same = g8.elements[i] == v8[2 + i];
  CHECK(same);
}

void refusals() {
  Vm vm;
  Ring r;
  Nv50PushBuffer push(vm.push_view());
  Nv50IbWriter ib(push, kBase, r.ring);
  Nv50IndexBufferDraw ok;
  ok.address = kBase + kIndexOffset;
  ok.size = Nv50IndexSize::U16;
  ok.count = 4;
  auto refused = [&](const Nv50IndexBufferDraw& d) {
    return nv50_emit_draw_index_buffer(ib, d) == S::BadArgument && push.size() == 0 && r.ring.put() == 0;
  };
  Nv50IndexBufferDraw d = ok;
  d.count = 0;
  CHECK(refused(d));
  d.count = 0x40000000;
  CHECK(refused(d));
  d = ok;
  d.instances = 0;
  CHECK(refused(d));
  d = ok;
  d.primitive = 0xe;
  CHECK(refused(d));
  d = ok;
  d.address += 1;   // a U16 buffer at an odd address
  CHECK(refused(d));
  d = ok;
  d.size = Nv50IndexSize::U32;
  d.address += 2;
  CHECK(refused(d));
  d = ok;
  d.address = kNv50IbAddressLimit;
  CHECK(refused(d));
  d = ok;
  d.address = kNv50IbAddressLimit - 4;   // the elements run past 2^40
  CHECK(refused(d));
  d = ok;
  d.address = kNv50IbAddressLimit - 4;
  d.first = 0xffffffff;
  CHECK(refused(d));
  Nv50IbWriter bad(push, kBase + 1, r.ring);
  CHECK(nv50_emit_draw_index_buffer(bad, ok) == S::BadArgument);

  // A ring without room for every entry: nothing written (two instances need four entries; three are free).
  Ring small(4);
  Nv50IbWriter sw(push, kBase, small.ring);
  d = ok;
  d.instances = 2;
  CHECK(nv50_emit_draw_index_buffer(sw, d) == S::Overflow && push.size() == 0 && small.ring.put() == 0);
  d.instances = 1;
  CHECK(nv50_emit_draw_index_buffer(sw, d) == S::Ok && small.ring.put() == 2);

  // A pushbuffer that fills up half way: the words and the entries written before it are taken back.
  for (uint32_t room = 1; room < 30; ++room) {
    std::vector<uint32_t> words(room);
    Nv50PushBuffer tight(ArrayView<uint32_t>(words.data(), words.size()));
    Ring tr;
    Nv50IbWriter tw(tight, kBase, tr.ring);
    d = ok;
    d.instances = 2;
    d.restart = true;
    const S s = nv50_emit_draw_index_buffer(tw, d);
    if (s == S::Ok) {
      CHECK(tr.ring.put() == 4);
    } else {
      CHECK(s == S::Overflow && tight.size() == 0 && !tight.overflowed() && tr.ring.put() == 0 && tw.flushed_words() == 0);
    }
  }
  // Words already pending before the draw stay as they were on a refusal.
  CHECK(push.single(1, 0x100, 9));
  const uint32_t before = push.size();
  Ring none(2);
  Nv50IbWriter nw(push, kBase, none.ring);
  d = ok;
  CHECK(nv50_emit_draw_index_buffer(nw, d) == S::Overflow && push.size() == before && none.ring.put() == 0);
}

}  // namespace

int main() {
  entry_encoding();
  ring_rules();
  writer_rules();
  index_buffer_draws();
  long_index_runs();
  refusals();
  return nv50test::report("Nv50IbRingTest");
}
