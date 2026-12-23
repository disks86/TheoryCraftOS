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

// URB and push-constant allocation (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11): the allocation algorithm against cases
// worked out by hand from its seven steps, an exhaustive check of its invariants over entry sizes and stage sets, the default push
// split, the command words with the Ivy Bridge PIPE_CONTROLs, and every rejection.
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Urb.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kTlbScratch = 0x00100080;
constexpr ScratchTarget kScratch{0x00200040, true};

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}

UrbRequest request(uint32_t urb_kib, uint16_t vs, uint16_t hs = 0, uint16_t ds = 0, uint16_t gs = 0) {
  UrbRequest r;
  r.urb_kib = urb_kib;
  const uint16_t sizes[4] = {vs, hs, ds, gs};
  for (uint32_t s = 0; s < 4; ++s) {
    r.active[s] = sizes[s] != 0;
    r.entry_size[s] = sizes[s] != 0 ? sizes[s] : 1;
  }
  return r;
}

void test_cases() {
  UrbAllocation a;
  // Ivy Bridge GT2, 256 KiB, VS only with 128-byte entries: VS gets its 1 + 10 wanted chunks, 704 entries, from chunk 2.
  CHECK(allocate_urb(variant(0x0162), request(256, 2), &a) == MemStatus::Ok);
  CHECK(a.start[kUrbVs] == 2 && a.entries[kUrbVs] == 704 && a.entry_size[kUrbVs] == 2 && a.chunks[kUrbVs] == 11);
  for (uint32_t s = kUrbHs; s <= kUrbGs; ++s) CHECK(a.entries[s] == 0 && a.start[s] == 2 && a.entry_size[s] == 1);

  // VS and GS with 256-byte entries: free 28 chunks, wants 21 and 9; VS gets round(21 x 28 / 30) = 20 more, GS the remaining 8.
  CHECK(allocate_urb(variant(0x0162), request(256, 4, 0, 0, 4), &a) == MemStatus::Ok);
  CHECK(a.chunks[kUrbVs] == 21 && a.entries[kUrbVs] == 672 && a.start[kUrbVs] == 2);
  CHECK(a.chunks[kUrbGs] == 9 && a.entries[kUrbGs] == 288 && a.start[kUrbGs] == 23);
  CHECK(a.start[kUrbHs] == 2 && a.start[kUrbDs] == 2 && a.entries[kUrbHs] == 0);

  // Haswell GT3, 512 KiB, push space 32 KiB (4 chunks): VS with 64-byte entries reaches its maximum 1664 at chunk 4.
  CHECK(allocate_urb(variant(0x0422), request(512, 1), &a) == MemStatus::Ok);
  CHECK(a.start[kUrbVs] == 4 && a.entries[kUrbVs] == 1664 && a.chunks[kUrbVs] == 13);

  // Entry size 9 has granularity 1: VS minimum 32 entries = 3 chunks; Haswell GT1 maximum 640.
  CHECK(allocate_urb(variant(0x0402), request(128, 9), &a) == MemStatus::Ok);
  CHECK(a.entries[kUrbVs] <= 640 && a.chunks[kUrbVs] >= 3 && a.entries[kUrbVs] == a.chunks[kUrbVs] * 8192 / (9 * 64));

  // Tessellation: HS minimum 1 rounded up to 8 entries; DS minimum 10 rounded to 16.
  CHECK(allocate_urb(variant(0x0162), request(64, 2, 2, 2, 0), &a) == MemStatus::Ok);
  CHECK(a.entries[kUrbHs] >= 8 && a.entries[kUrbHs] % 8 == 0 && a.entries[kUrbDs] >= 16 && a.entries[kUrbDs] % 8 == 0);
  CHECK(a.start[kUrbHs] == a.start[kUrbVs] + a.chunks[kUrbVs] && a.start[kUrbDs] == a.start[kUrbHs] + a.chunks[kUrbHs]);

  // Rejections.
  CHECK(allocate_urb(variant(0x0162), request(16, 2), &a) == MemStatus::NoSpace);   // two chunks, both push constants
  UrbRequest no_vs = request(256, 2);
  no_vs.active[kUrbVs] = false;
  CHECK(allocate_urb(variant(0x0162), no_vs, &a) == MemStatus::BadArgument);
  UrbRequest zero = request(256, 2);
  zero.entry_size[kUrbVs] = 0;
  CHECK(allocate_urb(variant(0x0162), zero, &a) == MemStatus::BadArgument);
  CHECK(allocate_urb(variant(0x0162), request(256, 513), &a) == MemStatus::BadArgument);
  CHECK(allocate_urb(variant(0x0162), request(256, 512), &a) == MemStatus::NoSpace);   // 32 entries of 32 KiB: 128 chunks
  CHECK(allocate_urb(variant(0x0162), request(0, 2), &a) == MemStatus::BadArgument);
  CHECK(allocate_urb(variant(0x0162), request(252, 2), &a) == MemStatus::BadArgument);
  // A start past the 5-bit field of Gen7.0: with a 512 KiB URB GS would start at chunk 49.
  const UrbAllocation before = a;
  CHECK(allocate_urb(variant(0x0162), request(512, 64, 0, 0, 64), &a) == MemStatus::Invalid);
  CHECK(a.start[kUrbVs] == before.start[kUrbVs] && a.entries[kUrbVs] == before.entries[kUrbVs]);
  // Haswell's 6-bit field takes it.
  CHECK(allocate_urb(variant(0x0412), request(512, 64, 0, 0, 64), &a) == MemStatus::Ok && a.start[kUrbGs] > 31);
}

// Invariants of every allocation: minimums met, maximums kept, granularity, no overlap, inside the URB, past the push constants.
void test_invariants() {
  uint32_t runs = 0;
  for (uint16_t d : {0x0156, 0x0162, 0x0155, 0x0402, 0x0412, 0x0422}) {
    const Gen7Variant v = variant(d);
    const doc::UrbLimits& limits = urb_limits(v);
    const uint32_t push = push_constant_kib(v) / 8;
    for (uint32_t urb_kib : {64u, 128u, 256u, 512u})
      for (uint32_t stages = 1; stages < 16; stages += 2)   // VS always on
        for (uint16_t size = 1; size <= 40; size += 3) {
          UrbRequest r;
          r.urb_kib = urb_kib;
          for (uint32_t s = 0; s < 4; ++s) {
            r.active[s] = (stages >> s) & 1;
            r.entry_size[s] = static_cast<uint16_t>(size + s);
          }
          UrbAllocation a;
          const MemStatus status = allocate_urb(v, r, &a);
          if (status == MemStatus::NoSpace || (status == MemStatus::Invalid && !v.hsw())) continue;
          CHECK(status == MemStatus::Ok);
          if (status != MemStatus::Ok) continue;
          ++runs;
          uint32_t end = push;
          for (uint32_t s = 0; s < 4; ++s) {
            if (!r.active[s]) {
              CHECK(a.entries[s] == 0 && a.start[s] == push);
              continue;
            }
            const uint32_t gran = r.entry_size[s] < 9 ? 8 : 1;
            uint32_t minimum = limits.min_entries[s] < 1 ? 1 : limits.min_entries[s];
            minimum = (minimum + gran - 1) / gran * gran;
            CHECK(a.entries[s] >= minimum && a.entries[s] <= limits.max_entries[s] && a.entries[s] % gran == 0);
            CHECK(uint64_t{a.entries[s]} * r.entry_size[s] * 64 <= uint64_t{a.chunks[s]} * 8192);
            CHECK(a.start[s] == end);
            end += a.chunks[s];
          }
          CHECK(end <= urb_kib / 8);
        }
  }
  CHECK(runs > 500);
}

void test_push_constants() {
  PushConstantAllocation a = default_push_constants(variant(0x0162));
  const uint8_t ivb_offsets[5] = {0, 3, 6, 9, 12}, ivb_sizes[5] = {3, 3, 3, 3, 4};
  for (uint32_t s = 0; s < 5; ++s) CHECK(a.offset_kib[s] == ivb_offsets[s] && a.size_kib[s] == ivb_sizes[s]);
  CHECK(check_push_constants(variant(0x0162), a) == MemStatus::Ok);
  a = default_push_constants(variant(0x0422));
  const uint8_t gt3_offsets[5] = {0, 6, 12, 18, 24}, gt3_sizes[5] = {6, 6, 6, 6, 8};
  for (uint32_t s = 0; s < 5; ++s) CHECK(a.offset_kib[s] == gt3_offsets[s] && a.size_kib[s] == gt3_sizes[s]);
  CHECK(check_push_constants(variant(0x0422), a) == MemStatus::Ok);
  CHECK(push_constant_kib(variant(0x0422)) == 32 && push_constant_granularity_kib(variant(0x0422)) == 2);
  CHECK(push_constant_kib(variant(0x0412)) == 16 && push_constant_granularity_kib(variant(0x0412)) == 1);
  for (uint16_t d : {0x0156, 0x0155, 0x0402, 0x0412}) CHECK(check_push_constants(variant(d), default_push_constants(variant(d))) == MemStatus::Ok);

  // All to PS, as the golden state does.
  PushConstantAllocation ps;
  ps.size_kib[kPushPs] = 16;
  CHECK(check_push_constants(variant(0x0162), ps) == MemStatus::Ok);
  // Rejections.
  PushConstantAllocation odd = default_push_constants(variant(0x0422));
  odd.size_kib[kPushVs] = 5;
  CHECK(check_push_constants(variant(0x0422), odd) == MemStatus::BadArgument);
  odd = default_push_constants(variant(0x0422));
  odd.offset_kib[kPushPs] = 25;
  odd.size_kib[kPushPs] = 6;
  CHECK(check_push_constants(variant(0x0422), odd) == MemStatus::BadArgument);
  PushConstantAllocation overlap = default_push_constants(variant(0x0162));
  overlap.offset_kib[kPushHs] = 2;
  CHECK(check_push_constants(variant(0x0162), overlap) == MemStatus::BadArgument);
  PushConstantAllocation past = default_push_constants(variant(0x0162));
  past.size_kib[kPushPs] = 5;
  CHECK(check_push_constants(variant(0x0162), past) == MemStatus::BadArgument);
  PushConstantAllocation field;   // offset 16 with no size fits the space but not the 4-bit Gen7.0 field
  field.offset_kib[kPushPs] = 16;
  CHECK(check_push_constants(variant(0x0162), field) == MemStatus::BadArgument);
  CHECK(check_push_constants(variant(0x0412), field) == MemStatus::Ok);
}

void test_emit() {
  uint32_t space[64] = {};
  // Ivy Bridge: the depth-stall write before 3DSTATE_URB_VS.
  UrbAllocation a;
  CHECK(allocate_urb(variant(0x0162), request(256, 2), &a) == MemStatus::Ok);
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  IntelGen7PipeControl p(variant(0x0162), kTlbScratch);
  CHECK(emit_urb(w, p, variant(0x0162), a, kScratch) == MemStatus::Ok);
  const uint32_t expected[] = {0x7a000002, 0x01006000, 0x00200040, 0,
                               0x78300000, 0x040102c0, 0x78310000, 0x04000000, 0x78320000, 0x04000000, 0x78330000, 0x04000000};
  CHECK(w.count() == 12);
  for (uint32_t i = 0; i < 12; ++i) CHECK(space[i] == expected[i]);
  CHECK(p.since_cs_stall() == 1);

  // Bay Trail and Haswell: the four commands only; Haswell's start field is 6 bits.
  CHECK(allocate_urb(variant(0x0412), request(512, 64, 0, 0, 64), &a) == MemStatus::Ok);
  IntelMemCommandWriter h{ArrayView<uint32_t>(space)};
  IntelGen7PipeControl ph(variant(0x0412), kTlbScratch);
  CHECK(emit_urb(h, ph, variant(0x0412), a, kScratch) == MemStatus::Ok && h.count() == 8);
  CHECK(space[0] == 0x78300000 && (space[1] >> 25) == a.start[kUrbVs] && ((space[1] >> 16) & 0x1ff) == 63);
  CHECK(space[6] == 0x78330000 && (space[7] >> 25) == a.start[kUrbGs] && (space[7] & 0xffff) == a.entries[kUrbGs]);
  // Gen7.0 refuses that start; nothing is written.
  IntelMemCommandWriter r{ArrayView<uint32_t>(space)};
  CHECK(emit_urb(r, p, variant(0x0155), a, kScratch) == MemStatus::Invalid && r.count() == 0);
  UrbAllocation bad_size = a;
  bad_size.entry_size[kUrbHs] = 0;
  CHECK(emit_urb(r, ph, variant(0x0412), bad_size, kScratch) == MemStatus::Invalid && r.count() == 0);

  // Push constants on Ivy Bridge: five commands then a CS-stall write immediate.
  IntelMemCommandWriter c{ArrayView<uint32_t>(space)};
  IntelGen7PipeControl pc7(variant(0x0162), kTlbScratch);
  CHECK(emit_push_constants(c, pc7, variant(0x0162), default_push_constants(variant(0x0162)), kScratch) == MemStatus::Ok);
  const uint32_t push[] = {0x79120000, 0x00000003, 0x79130000, 0x00030003, 0x79140000, 0x00060003, 0x79150000, 0x00090003,
                           0x79160000, 0x000c0004, 0x7a000002, 0x01104000, 0x00200040, 0};
  CHECK(c.count() == 14);
  for (uint32_t i = 0; i < 14; ++i) CHECK(space[i] == push[i]);
  // Haswell GT3: sizes in KiB on the wider fields, no PIPE_CONTROL.
  IntelMemCommandWriter g{ArrayView<uint32_t>(space)};
  CHECK(emit_push_constants(g, ph, variant(0x0422), default_push_constants(variant(0x0422)), kScratch) == MemStatus::Ok);
  CHECK(g.count() == 10 && space[9] == ((24u << 16) | 8u) && space[1] == 6u);
  // A bad allocation writes nothing.
  PushConstantAllocation overlap = default_push_constants(variant(0x0162));
  overlap.offset_kib[kPushHs] = 2;
  IntelMemCommandWriter o{ArrayView<uint32_t>(space)};
  CHECK(emit_push_constants(o, pc7, variant(0x0162), overlap, kScratch) == MemStatus::BadArgument && o.count() == 0);
  // The VS-state workaround: Ivy Bridge only.
  IntelMemCommandWriter v{ArrayView<uint32_t>(space)};
  CHECK(emit_vs_state_workaround(v, ph, variant(0x0412), kScratch) == MemStatus::Ok && v.count() == 0);
  CHECK(emit_vs_state_workaround(v, ph, variant(0x0155), kScratch) == MemStatus::Ok && v.count() == 0);
  CHECK(emit_vs_state_workaround(v, pc7, variant(0x0156), kScratch) == MemStatus::Ok && v.count() == 4 && space[1] == 0x01006000);

  // No room at every size: nothing written, the counter kept.
  CHECK(allocate_urb(variant(0x0162), request(256, 2), &a) == MemStatus::Ok);
  for (uint32_t room = 0; room < 12; ++room) {
    uint32_t small[12] = {};
    IntelMemCommandWriter s{ArrayView<uint32_t>(small, room)};
    IntelGen7PipeControl q(variant(0x0162), kTlbScratch);
    CHECK(emit_urb(s, q, variant(0x0162), a, kScratch) == MemStatus::NoSpace && s.count() == 0 && q.since_cs_stall() == 0);
  }
  for (uint32_t room = 0; room < 14; ++room) {
    uint32_t small[14] = {};
    IntelMemCommandWriter s{ArrayView<uint32_t>(small, room)};
    IntelGen7PipeControl q(variant(0x0162), kTlbScratch);
    q.observe(0);
    CHECK(emit_push_constants(s, q, variant(0x0162), default_push_constants(variant(0x0162)), kScratch) == MemStatus::NoSpace);
    CHECK(s.count() == 0 && q.since_cs_stall() == 1);
  }
}

}  // namespace

int main() {
  test_cases();
  test_invariants();
  test_push_constants();
  test_emit();
  if (g_failed) {
    printf("IntelGen7UrbTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7UrbTest: all passed\n");
  return 0;
}
