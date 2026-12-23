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

// The sizing rules of docs/Hardware/Arm/MaliBifrost.md section 11 (MaliBifrostDispatch): the Invocation encoding of compute and vertex work (every
// field position, the 32-bit limit, a decode of the packed counter back into the six counts for many dispatches), the job task split, the padded
// per-instance vertex count (the document's rule, and that every result is at least the count and has the shift/odd form), the sample-position buffer
// byte for byte, the thread-local and workgroup-local storage sizes and the Local Storage descriptor, and (MaliBifrostTiler) the hierarchy mask
// selection and the Tiler Heap and Tiler Context descriptors, with their refusals.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDispatch.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostTiler.hpp"

using namespace hardware;
using namespace hardware::mali_bifrost;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t field_of(uint32_t packed, uint32_t from, uint32_t to) {
  const uint32_t width = to - from;
  if (width == 0) return 0;
  return (packed >> from) & (width >= 32 ? 0xFFFFFFFFu : ((1u << width) - 1));
}

void test_compute_invocation() {
  InvocationFields f;
  CHECK(compute_invocation({8, 8, 1}, {64, 32, 1}, &f));
  // 7, 7, 0, 63, 31, 0 in 3, 3, 0, 6, 5, 0 bits.
  CHECK(f.size_y_shift == 3 && f.size_z_shift == 6 && f.workgroups_x_shift == 6 && f.workgroups_y_shift == 12 && f.workgroups_z_shift == 17);
  CHECK(f.invocations == 0x1FFFF && f.thread_group_split == 6);
  // A single thread, a single group: everything zero.
  CHECK(compute_invocation({1, 1, 1}, {1, 1, 1}, &f) && f.invocations == 0 && f.workgroups_z_shift == 0 && f.thread_group_split == 0);
  // Exactly 32 bits, and one bit too many.
  CHECK(compute_invocation({1, 1, 1}, {65536, 65536, 1}, &f) && f.invocations == 0xFFFFFFFF && f.workgroups_y_shift == 16 && f.workgroups_z_shift == 32);
  CHECK(!compute_invocation({1, 1, 1}, {65536, 65536, 2}, &f));
  CHECK(!compute_invocation({0, 1, 1}, {1, 1, 1}, &f) && !compute_invocation({1, 1, 1}, {1, 1, 0}, &f));
  // Decoding the counter with the shifts gives every count back.
  uint32_t checked = 0;
  for (uint32_t sx = 1; sx <= 33; sx += 4)
    for (uint32_t sy = 1; sy <= 9; sy += 2)
      for (uint32_t wx = 1; wx <= 300; wx += 37)
        for (uint32_t wz = 1; wz <= 70; wz += 23) {
          const Dimensions local{sx, sy, 3}, groups{wx, 5, wz};
          if (!compute_invocation(local, groups, &f)) continue;
          ++checked;
          CHECK(field_of(f.invocations, 0, f.size_y_shift) + 1 == sx);
          CHECK(field_of(f.invocations, f.size_y_shift, f.size_z_shift) + 1 == sy);
          CHECK(field_of(f.invocations, f.size_z_shift, f.workgroups_x_shift) + 1 == 3);
          CHECK(field_of(f.invocations, f.workgroups_x_shift, f.workgroups_y_shift) + 1 == wx);
          CHECK(field_of(f.invocations, f.workgroups_y_shift, f.workgroups_z_shift) + 1 == 5);
          CHECK((f.invocations >> f.workgroups_z_shift) + 1 == wz);
        }
  CHECK(checked > 400);
  CHECK(compute_job_task_split({8, 8, 1}) == 4 + 4 + 1 && compute_job_task_split({1, 1, 1}) == 3 && compute_job_task_split({1024, 1, 1}) == 13);
}

void test_vertex_invocation() {
  InvocationFields f;
  CHECK(vertex_invocation(100, 1, &f));
  CHECK(f.invocations == 99 && f.size_y_shift == 0 && f.size_z_shift == 0 && f.workgroups_x_shift == 0 && f.workgroups_y_shift == 0);
  CHECK(f.workgroups_z_shift == 32 && f.thread_group_split == 2);
  CHECK(vertex_invocation(100, 3, &f) && f.invocations == (99u | 2u << 7) && f.workgroups_z_shift == 7 && f.thread_group_split == 2);
  CHECK(vertex_invocation(1, 1, &f) && f.invocations == 0 && f.workgroups_z_shift == 32);
  CHECK(!vertex_invocation(0, 1, &f) && !vertex_invocation(4, 0, &f));
  // The descriptor: written, read back; a refused field leaves it as it was.
  uint8_t bytes[8];
  memset(bytes, 0xA5, sizeof(bytes));
  CHECK(vertex_invocation(100, 3, &f) && write_invocation(ByteView(bytes, 8), f));
  InvocationFields back;
  CHECK(read_invocation(ConstByteView(bytes, 8), &back) && back.invocations == f.invocations && back.workgroups_z_shift == 7 && back.thread_group_split == 2);
  uint8_t before[8];
  memcpy(before, bytes, 8);
  InvocationFields bad = f;
  bad.size_y_shift = 32;   // (5 bits)
  CHECK(!write_invocation(ByteView(bytes, 8), bad) && memcmp(before, bytes, 8) == 0);
  bad = f;
  bad.thread_group_split = 16;   // (4 bits)
  CHECK(!write_invocation(ByteView(bytes, 8), bad) && memcmp(before, bytes, 8) == 0);
  CHECK(!write_invocation(ByteView(bytes, 7), f) && !read_invocation(ConstByteView(bytes, 7), &back));
}

void test_padded_vertex_count() {
  CHECK(padded_vertex_count(0, false) == 0 && padded_vertex_count(1, false) == 1 && padded_vertex_count(9, false) == 9);
  CHECK(padded_vertex_count(10, false) == 10 && padded_vertex_count(11, false) == 12 && padded_vertex_count(19, false) == 20);
  CHECK(padded_vertex_count(20, false) == 24);   // h 5, n 1, top 0b1010: 3 << 3
  CHECK(padded_vertex_count(32, false) == 36);   // top 0b1000: 9 << 2
  CHECK(padded_vertex_count(36, false) == 40);   // top 0b1001: 5 << 3
  CHECK(padded_vertex_count(48, false) == 56);   // top 0b1100: 7 << 3
  CHECK(padded_vertex_count(60, false) == 64);   // top 0b1111: 1 << 6
  CHECK(padded_vertex_count(5, true) == 8 && padded_vertex_count(21, true) == 28);   // (rounded to 4 first: 8; 24 -> 7 << 2)
  for (uint32_t c = 1; c < 200000; c += (c < 1000 ? 1 : 97)) {
    for (bool idvs : {false, true}) {
      const uint32_t p = padded_vertex_count(c, idvs);
      CHECK(p >= c);
      if (idvs) CHECK(p >= ((c + 3) & ~3u));
      uint32_t stored = 0;
      CHECK(desc::encode_padded(p, &stored) && desc::decode_padded(stored) == p);
      CHECK(p < 2 * c + 8);
    }
  }
  CHECK(padded_vertex_count(0xFFFFFFFFu, false) == 0);   // (past the 32-bit counter)
}

void test_sample_positions() {
  CHECK(*sample_pattern_for(1) == 0 && *sample_pattern_for(4) == 2 && *sample_pattern_for(8) == 3 && *sample_pattern_for(16) == 4);
  CHECK(!sample_pattern_for(2).has_value() && !sample_pattern_for(0).has_value() && !sample_pattern_for(32).has_value());
  CHECK(sample_pattern_samples(0) == 1 && sample_pattern_samples(1) == 4 && sample_pattern_samples(4) == 16 && sample_pattern_samples(5) == 0);
  uint8_t buffer[kSamplePositionBytes + 4];
  memset(buffer, 0xCC, sizeof(buffer));
  CHECK(!write_sample_positions(ByteView(buffer, kSamplePositionBytes - 1)) && buffer[0] == 0xCC);
  CHECK(write_sample_positions(ByteView(buffer, sizeof(buffer))));
  CHECK(buffer[kSamplePositionBytes] == 0xCC);   // nothing past the five blocks
  auto entry = [&](uint32_t pattern, uint32_t index, uint16_t* x, uint16_t* y) {
    memcpy(x, buffer + pattern * 256 + index * 4, 2);
    memcpy(y, buffer + pattern * 256 + index * 4 + 2, 2);
  };
  uint16_t x, y;
  entry(0, 0, &x, &y);
  CHECK(x == 128 && y == 128);                     // single sampled: the centre
  entry(2, 0, &x, &y);
  CHECK(x == 96 && y == 32);                       // rotated 4x (-2, -6): (6 * 16, 2 * 16)
  entry(4, 15, &x, &y);
  CHECK(x == 16 && y == 0);                        // D3D 16x (-7, -8)
  entry(3, 7, &x, &y);
  CHECK(x == 240 && y == 16);                      // D3D 8x (7, -7)
  for (uint32_t p = 0; p < kSamplePatternCount; ++p) {
    entry(p, 32, &x, &y);
    CHECK(x == 128 && y == 128);                   // the origin entry
    for (uint32_t i = 0; i < 64; ++i) {
      entry(p, i, &x, &y);
      int32_t sx = 0, sy = 0;
      if (i < sample_pattern_samples(p)) {
        CHECK(sample_position(p, i, &sx, &sy) && x == (sx + 8) * 16 && y == (sy + 8) * 16);
      } else if (i != 32) {
        CHECK(x == 0 && y == 0 && !sample_position(p, i, &sx, &sy));
      }
    }
  }
}

Properties g52_like() {
  Properties p;
  p.max_threads = 768;
  p.max_tasks_per_core = 4;
  p.tls_instances_per_core = 768;
  p.core_id_range = 4;   // SHADER_PRESENT 0b1011: the hole counts
  return p;
}

void test_local_storage() {
  const Properties p = g52_like();
  LocalStorageRequest r;
  r.tls_bytes_per_thread = 100;
  Optional<LocalStorageSizes> s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->tls_size_field == 3 && s->tls_bytes == 128ull * 768 * 4 && !s->wls && s->wls_instances == kNoWorkgroupMem);
  r.tls_bytes_per_thread = 16;
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->tls_size_field == 0 && s->tls_bytes == 16ull * 768 * 4);
  r.tls_bytes_per_thread = 17;
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->tls_size_field == 1 && s->tls_bytes == 32ull * 768 * 4);
  r.tls_bytes_per_thread = 0;
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->tls_size_field == 0 && s->tls_bytes == 0);
  r.tls_bytes_per_thread = 0xFFFFFFFF;
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->tls_size_field == 28);

  // WLS: 100 bytes -> 128 (scale 8); 64 threads per group, 192 threads per task: 3 groups per task, 12 resident -> 16; a 10-group dispatch -> 16.
  r = LocalStorageRequest();
  r.wls_bytes = 100;
  r.local = {8, 8, 1};
  r.groups = {10, 1, 1};
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->wls && s->wls_instance_size == 128 && s->wls_size_scale == 8 && s->wls_instances == 16 && s->wls_bytes == 128ull * 16 * 4);
  r.groups = {3, 1, 1};   // fewer groups than can be resident: npot(3) = 4
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->wls_instances == 4);
  r.groups = {1000, 1000, 1000};
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->wls_instances == 16);
  r.wls_bytes = 5000;
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && s->wls_instance_size == 8192 && s->wls_size_scale == 14);
  r.local = {0, 1, 1};
  CHECK(!local_storage_sizes(p, r).has_value());

  // The descriptor.
  r = LocalStorageRequest();
  r.tls_bytes_per_thread = 100;
  r.wls_bytes = 100;
  r.local = {8, 8, 1};
  r.groups = {10, 1, 1};
  s = local_storage_sizes(p, r);
  uint8_t d[32];
  memset(d, 0xEE, sizeof(d));
  CHECK(s.has_value() && write_local_storage(ByteView(d, 32), *s, 0x10000000, 0x20000000));
  uint64_t v = 0;
  CHECK(desc::unpack(ConstByteView(d, 32), desc::common::local_storage::kTLSSize, &v) && v == 3);
  CHECK(desc::unpack(ConstByteView(d, 32), desc::common::local_storage::kWLSInstances, &v) && v == 16);
  CHECK(desc::unpack(ConstByteView(d, 32), desc::common::local_storage::kWLSSizeScale, &v) && v == 8);
  CHECK(desc::unpack(ConstByteView(d, 32), desc::common::local_storage::kTLSBasePointer, &v) && v == 0x10000000);
  CHECK(desc::unpack(ConstByteView(d, 32), desc::common::local_storage::kWLSBasePointer, &v) && v == 0x20000000);
  CHECK(d[4] == 4);   // WLS Instances stored as log2(16)
  // Refusals leave the descriptor as it was.
  uint8_t before[32];
  memcpy(before, d, 32);
  CHECK(!write_local_storage(ByteView(d, 32), *s, 0x10000000, 0x20000800) && memcmp(before, d, 32) == 0);    // not 4 KiB aligned
  CHECK(!write_local_storage(ByteView(d, 32), *s, 0x10000000, 0xFFFFF000) && memcmp(before, d, 32) == 0);    // crosses 4 GiB
  CHECK(!write_local_storage(ByteView(d, 32), *s, 0, 0x20000000) && !write_local_storage(ByteView(d, 32), *s, 0x10000000, 0));
  CHECK(!write_local_storage(ByteView(d, 31), *s, 0x10000000, 0x20000000));
  // No WLS: the NO_WORKGROUP_MEM encoding (stored 31), no WLS pointer.
  r.wls_bytes = 0;
  s = local_storage_sizes(p, r);
  CHECK(s.has_value() && write_local_storage(ByteView(d, 32), *s, 0x10000000, 0));
  CHECK((d[4] & 0x1F) == 31 && desc::unpack(ConstByteView(d, 32), desc::common::local_storage::kWLSInstances, &v) && v == kNoWorkgroupMem);
  CHECK(desc::unpack(ConstByteView(d, 32), desc::common::local_storage::kWLSBasePointer, &v) && v == 0);
  // Nothing at all: an all-zero descriptor but for NO_WORKGROUP_MEM.
  s = local_storage_sizes(p, LocalStorageRequest());
  CHECK(s.has_value() && write_local_storage(ByteView(d, 32), *s, 0, 0));
  uint32_t nonzero = 0;
  for (uint32_t i = 0; i < 32; ++i) nonzero += d[i] != 0 && i != 4;
  CHECK(nonzero == 0 && d[4] == 31);
}

void test_tiler() {
  constexpr uint64_t kMiB = 1ull << 20;
  // 1920 x 1080 with eight levels: 120x68 + 60x34 + 30x17 + 15x9 + 8x5 + 4x3 + 2x2 + 1x1 = 10902 bins, rounded to 10904, 8 bytes each.
  CHECK(hierarchy_bins_bytes(0xFF, 1920, 1080) == 10904ull * 8);
  HierarchyChoice c = choose_hierarchy(8, 1920, 1080, 2 * kMiB);
  CHECK(c.mask == 0xFF && c.fits && c.bins_bytes == 10904ull * 8);
  // A small heap: the finest level goes (2742 bins -> 2744).
  c = choose_hierarchy(8, 1920, 1080, 64 * 1024);
  CHECK(c.mask == 0xFE && c.fits && c.bins_bytes == 2744ull * 8);
  // A heap too small for anything: only the coarsest level is left, and it does not fit.
  c = choose_hierarchy(8, 1920, 1080, 8);
  CHECK(c.mask == 0x80 && !c.fits);
  // Fewer than eight levels: the table, treated as eight.
  CHECK(choose_hierarchy(3, 256, 256, 2 * kMiB).mask == 0xA2 && choose_hierarchy(7, 256, 256, 2 * kMiB).mask == 0xFE);
  CHECK(choose_hierarchy(1, 256, 256, 2 * kMiB).mask == 0x80);
  CHECK(choose_hierarchy(0, 256, 256, 2 * kMiB).mask == 0 && !choose_hierarchy(0, 256, 256, 2 * kMiB).fits);
  // A framebuffer larger than the levels cover: shifted so that the coarsest level covers it (65536 / 16 = 4096: bit length 13, shift 5).
  c = choose_hierarchy(8, 65536, 16, 512 * kMiB);
  CHECK(c.mask == 0x1FE0 && c.fits);
  CHECK(choose_hierarchy(12, 64, 64, 2 * kMiB).mask == 0xFFF);
  CHECK(choose_hierarchy(15, 64, 64, 2 * kMiB).mask == 0x1FFF);   // (the 13-bit field)
  // A tile size: levels whose bins are smaller than the tile are cleared.
  CHECK(choose_hierarchy(8, 1920, 1080, 2 * kMiB, 32, 32).mask == 0xFE && choose_hierarchy(8, 1920, 1080, 2 * kMiB, 16, 16).mask == 0xFF);
  CHECK(choose_hierarchy(8, 1920, 1080, 2 * kMiB, 64, 16).mask == 0xFC);

  // The Tiler Heap.
  uint8_t heap[32];
  memset(heap, 0xEE, sizeof(heap));
  CHECK(write_tiler_heap(ByteView(heap, 32), 0x40000000, 4 * kMiB));
  uint64_t v = 0;
  CHECK(desc::unpack(ConstByteView(heap, 32), desc::common::tiler_heap::kSizeField, &v) && v == 4 * kMiB);
  CHECK(desc::unpack(ConstByteView(heap, 32), desc::common::tiler_heap::kBase, &v) && v == 0x40000000);
  CHECK(desc::unpack(ConstByteView(heap, 32), desc::common::tiler_heap::kBottom, &v) && v == 0x40000000);
  CHECK(desc::unpack(ConstByteView(heap, 32), desc::common::tiler_heap::kTop, &v) && v == 0x40000000 + 4 * kMiB);
  CHECK(heap[0] == 0 && heap[3] == 0);   // word 0 is zero
  uint8_t before[32];
  memcpy(before, heap, 32);
  CHECK(!write_tiler_heap(ByteView(heap, 32), 0x40000100, 4 * kMiB) && !write_tiler_heap(ByteView(heap, 32), 0x40000000, 4 * kMiB + 1));
  CHECK(!write_tiler_heap(ByteView(heap, 32), 0x40000000, 0) && !write_tiler_heap(ByteView(heap, 32), 0, 4096));
  CHECK(!write_tiler_heap(ByteView(heap, 32), 0x40000000, 8ull << 30) && !write_tiler_heap(ByteView(heap, 31), 0x40000000, 4096));
  CHECK(memcmp(before, heap, 32) == 0);

  // The Tiler Context.
  uint8_t context[192];
  memset(context, 0xEE, sizeof(context));
  TilerContextFields f;
  f.hierarchy_mask = 0xFE;
  f.sample_pattern = desc::common::sample_pattern::kRotated4xGrid;
  f.width = 1920;
  f.height = 1080;
  f.heap_descriptor = 0x50000040;
  CHECK(write_tiler_context(ByteView(context, 192), f));
  CHECK(desc::unpack(ConstByteView(context, 192), desc::common::tiler_context::kHierarchyMask, &v) && v == 0xFE);
  CHECK(desc::unpack(ConstByteView(context, 192), desc::common::tiler_context::kSamplePattern, &v) && v == 2);
  CHECK(desc::unpack(ConstByteView(context, 192), desc::common::tiler_context::kFBWidth, &v) && v == 1920);
  CHECK(desc::unpack(ConstByteView(context, 192), desc::common::tiler_context::kFBHeight, &v) && v == 1080);
  CHECK(desc::unpack(ConstByteView(context, 192), desc::common::tiler_context::kHeap, &v) && v == 0x50000040);
  uint32_t word3 = 0;
  memcpy(&word3, context + 12, 4);
  CHECK(word3 == (1919u | 1079u << 16));   // stored minus one
  uint32_t nonzero = 0;
  for (uint32_t i = 0; i < 192; ++i) nonzero += context[i] != 0 && !(i >= 8 && i < 16) && !(i >= 24 && i < 32);
  CHECK(nonzero == 0);   // polygon list, weights and state zero
  memcpy(before, context, 32);
  TilerContextFields bad = f;
  bad.heap_descriptor = 0x50000020;
  CHECK(!write_tiler_context(ByteView(context, 192), bad));
  bad = f;
  bad.hierarchy_mask = 0;
  CHECK(!write_tiler_context(ByteView(context, 192), bad));
  bad = f;
  bad.width = 0;
  CHECK(!write_tiler_context(ByteView(context, 192), bad));
  bad = f;
  bad.height = 65537;
  CHECK(!write_tiler_context(ByteView(context, 192), bad));
  bad = f;
  bad.sample_pattern = 5;
  CHECK(!write_tiler_context(ByteView(context, 192), bad) && !write_tiler_context(ByteView(context, 191), f));
  CHECK(memcmp(before, context, 32) == 0);
}

}  // namespace

int main() {
  test_tiler();
  test_compute_invocation();
  test_vertex_invocation();
  test_padded_vertex_count();
  test_sample_positions();
  test_local_storage();
  if (g_failed) {
    printf("MaliBifrostDispatchTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("MaliBifrostDispatchTest: all passed\n");
  return 0;
}
