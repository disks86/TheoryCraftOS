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

// The asahi interface structures (Agx.md 17.1 to 17.4): the ioctl numbers of the table, every decoder at the offsets typed in from the
// document, every refusal (pad, must-be-zero, unknown flags, alignment, window, overflow, wrong block size), every truncation and a bit flip
// of every byte, the out-field encoders, params_global at its 17.2 offsets, the GET_TIME conversion against 128-bit arithmetic, and the
// fences and sync objects (binary and timeline, waits from several threads).
#include <stdio.h>
#include <string.h>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxInitData.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxSync.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxVm.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

template <class T>
void put(std::vector<uint8_t>& b, size_t at, T v) {
  memcpy(b.data() + at, &v, sizeof(T));
}
template <class T>
T get(const std::vector<uint8_t>& b, size_t at) {
  T v;
  memcpy(&v, b.data() + at, sizeof(T));
  return v;
}
ConstByteView view(const std::vector<uint8_t>& b) { return ConstByteView(b.data(), b.size()); }
ByteView wview(std::vector<uint8_t>& b) { return ByteView(b.data(), b.size()); }

void test_numbers() {
  // The table of 17.1.
  CHECK(uapi::kGetParams == 0x40186440u && uapi::kGetTime == 0xC0106441u && uapi::kVmCreate == 0xC0186442u && uapi::kVmDestroy == 0x40086443u &&
        uapi::kVmBind == 0x40186444u && uapi::kGemCreate == 0xC0186445u && uapi::kGemMmapOffset == 0xC0106446u &&
        uapi::kGemBindObject == 0xC0286447u && uapi::kQueueCreate == 0xC0186448u && uapi::kQueueDestroy == 0x40086449u &&
        uapi::kSubmit == 0x4028644Au);
  CHECK(uapi::ioctl_bytes(uapi::kGemBindObject) == 40 && uapi::ioctl_bytes(uapi::kSubmit) == 40 && uapi::ioctl_index(uapi::kSubmit) == 10);
}

// Every decoder refuses blocks one byte short or long.
template <class Args, class Decode>
void check_sizes(Decode decode, uint32_t bytes) {
  for (uint32_t n : {0u, bytes - 1, bytes + 1, bytes * 2}) {
    std::vector<uint8_t> b(n, 0);
    Args a;
    CHECK(decode(view(b), &a) == Status::Invalid);
  }
}

void test_get_params_and_time() {
  std::vector<uint8_t> b(24, 0);
  put<uint64_t>(b, 8, 0x1122334455667788ull);
  put<uint64_t>(b, 16, 592);
  AgxGetParamsArgs p;
  CHECK(agx_decode_get_params(view(b), &p) == Status::Ok && p.pointer == 0x1122334455667788ull && p.size == 592 && p.param_group == 0);
  put<uint32_t>(b, 0, 1);   // param_group must be 0
  CHECK(agx_decode_get_params(view(b), &p) == Status::Invalid);
  put<uint32_t>(b, 0, 0);
  put<uint32_t>(b, 4, 1);   // pad
  CHECK(agx_decode_get_params(view(b), &p) == Status::Invalid);
  check_sizes<AgxGetParamsArgs>(agx_decode_get_params, 24);

  std::vector<uint8_t> t(16, 0);
  put<uint64_t>(t, 8, 0xdead);   // out field: ignored on the way in
  AgxGetTimeArgs g;
  CHECK(agx_decode_get_time(view(t), &g) == Status::Ok);
  put<uint64_t>(t, 0, 1);
  CHECK(agx_decode_get_time(view(t), &g) == Status::Invalid);
  check_sizes<AgxGetTimeArgs>(agx_decode_get_time, 16);
  g.gpu_timestamp = 0x0102030405060708ull;
  CHECK(agx_encode_get_time(g, wview(t)) == Status::Ok && get<uint64_t>(t, 8) == 0x0102030405060708ull && get<uint64_t>(t, 0) == 1);
  std::vector<uint8_t> small(8, 0);
  CHECK(agx_encode_get_time(g, wview(small)) == Status::Invalid);

  // ticks x 125 / 3 exactly, for values that overflow a naive ticks x 10^9.
  for (uint64_t ticks : {0ull, 1ull, 2ull, 3ull, 24000000ull, 24000001ull, 0x123456789abcdefull, 0xffffffffffffffull, ~0ull / 125}) {
    const unsigned __int128 exact = static_cast<unsigned __int128>(ticks) * 1000000000u / 24000000u;
    CHECK(agx_ticks_to_ns(ticks) == static_cast<uint64_t>(exact));
  }
  CHECK(agx_ticks_to_ns(24000000) == 1000000000ull);
}

void test_vm_create() {
  std::vector<uint8_t> b(24, 0);
  put<uint64_t>(b, 0, 0x4000000000ull);
  put<uint64_t>(b, 8, 0x4020000000ull);
  put<uint32_t>(b, 16, 77);   // vm_id: out
  AgxVmCreateArgs a;
  CHECK(agx_decode_vm_create(view(b), &a) == Status::Ok && a.kernel_start == 0x4000000000ull && a.kernel_end == 0x4020000000ull);
  struct Case {
    uint64_t start, end;
    Status status;
  } cases[] = {
      {0x4000, 0x4000 + 0x20000000, Status::Ok},                             // the window's first page
      {0x7fffff8000ull - 0x20000000, 0x7fffff8000ull, Status::Ok},       // ends at vm_end
      {0x0, 0x20000000, Status::Invalid},                                    // below vm_start
      {0x4000000000ull, 0x4000000000ull + 0x1fffc000, Status::Invalid},      // shorter than vm_kernel_min_size
      {0x4000002000ull, 0x4020002000ull, Status::Invalid},                   // not 16 KiB aligned
      {0x7fffff8000ull - 0x20000000, 0x7fffffc000ull, Status::Invalid},  // past vm_end
      {0x4020000000ull, 0x4000000000ull, Status::Invalid},                   // reversed
  };
  for (const Case& c : cases) {
    put<uint64_t>(b, 0, c.start);
    put<uint64_t>(b, 8, c.end);
    CHECK(agx_decode_vm_create(view(b), &a) == c.status);
  }
  put<uint64_t>(b, 0, 0x4000000000ull);
  put<uint64_t>(b, 8, 0x4020000000ull);
  put<uint32_t>(b, 20, 1);   // pad
  CHECK(agx_decode_vm_create(view(b), &a) == Status::Invalid);
  check_sizes<AgxVmCreateArgs>(agx_decode_vm_create, 24);
  put<uint32_t>(b, 20, 0);
  a.vm_id = 0x55667788;
  CHECK(agx_encode_vm_create(a, wview(b)) == Status::Ok && get<uint32_t>(b, 16) == 0x55667788 && get<uint64_t>(b, 0) == 0x4000000000ull);

  std::vector<uint8_t> d(8, 0);
  put<uint32_t>(d, 0, 9);
  AgxIdArgs id;
  CHECK(agx_decode_id(view(d), &id) == Status::Ok && id.id == 9);
  put<uint32_t>(d, 4, 1);
  CHECK(agx_decode_id(view(d), &id) == Status::Invalid);
  check_sizes<AgxIdArgs>(agx_decode_id, 8);
}

void test_vm_bind() {
  std::vector<uint8_t> b(24, 0);
  put<uint32_t>(b, 0, 3);
  put<uint32_t>(b, 4, 5);
  put<uint32_t>(b, 8, 32);
  put<uint64_t>(b, 16, 0x7000000000ull);
  AgxVmBindArgs a;
  CHECK(agx_decode_vm_bind(view(b), &a) == Status::Ok && a.vm_id == 3 && a.num_binds == 5 && a.stride == 32 && a.userptr == 0x7000000000ull);
  put<uint32_t>(b, 8, 0);   // stride 0
  CHECK(agx_decode_vm_bind(view(b), &a) == Status::Invalid);
  put<uint32_t>(b, 8, 32);
  put<uint32_t>(b, 12, 1);  // pad
  CHECK(agx_decode_vm_bind(view(b), &a) == Status::Invalid);
  check_sizes<AgxVmBindArgs>(agx_decode_vm_bind, 24);

  std::vector<uint8_t> op(32, 0);
  put<uint32_t>(op, 0, vm::kBindRead | vm::kBindWrite);
  put<uint32_t>(op, 4, 12);
  put<uint64_t>(op, 8, 0x8000);
  put<uint64_t>(op, 16, 0x10000);
  put<uint64_t>(op, 24, 0x1000000000ull);
  AgxBindOp o;
  CHECK(agx_decode_bind_op(view(op), &o) == Status::Ok && o.flags == 6 && o.handle == 12 && o.offset == 0x8000 && o.range == 0x10000 &&
        o.addr == 0x1000000000ull);
  // Shorter (older) elements are zero-extended: 24 bytes lose `addr`, which then is 0.
  CHECK(agx_decode_bind_op(view(op).first(24), &o) == Status::Ok && o.addr == 0 && o.range == 0x10000);
  // Longer elements: zero tail accepted, nonzero refused.
  std::vector<uint8_t> longer(op);
  longer.resize(40, 0);
  CHECK(agx_decode_bind_op(view(longer), &o) == Status::Ok);
  longer[39] = 1;
  CHECK(agx_decode_bind_op(view(longer), &o) == Status::Invalid);
  // Every flag bit outside the four.
  for (uint32_t bit = 4; bit < 32; ++bit) {
    std::vector<uint8_t> f(op);
    put<uint32_t>(f, 0, (vm::kBindRead) | (1u << bit));
    CHECK(agx_decode_bind_op(view(f), &o) == Status::Invalid);
  }
  struct Case {
    uint32_t flags;
    uint64_t offset, range, addr;
    Status status;
  } cases[] = {
      {vm::kBindRead, 0x2000, 0x4000, 0x8000, Status::Invalid},                        // offset misaligned
      {vm::kBindRead, 0, 0x6000, 0x8000, Status::Invalid},                             // range misaligned
      {vm::kBindRead, 0, 0x4000, 0x9000, Status::Invalid},                             // addr misaligned
      {vm::kBindRead, 0, 0, 0x8000, Status::Invalid},                                  // empty
      {0, 0, 0x4000, 0x8000, Status::Invalid},                                         // neither READ nor WRITE
      {vm::kBindWrite, ~0ull - 0x3fff, 0x8000, 0x8000, Status::Invalid},              // offset + range overflows
      {vm::kBindWrite, 0, 0x8000, ~0ull - 0x3fff, Status::Invalid},                    // addr + range overflows
      {vm::kBindUnbind, 0x2001, 0x4000, 0x8000, Status::Ok},                           // unbind: offset ignored
      {vm::kBindUnbind, 0, 0x4000, 0x8001, Status::Invalid},                           // unbind: addr still checked
      {vm::kBindRead | vm::kBindSinglePage, 0x4000, 0x40000, 0x80000, Status::Ok},
  };
  for (const Case& c : cases) {
    std::vector<uint8_t> e(op);
    put<uint32_t>(e, 0, c.flags);
    put<uint64_t>(e, 8, c.offset);
    put<uint64_t>(e, 16, c.range);
    put<uint64_t>(e, 24, c.addr);
    CHECK(agx_decode_bind_op(view(e), &o) == c.status);
    if (c.status == Status::Ok && (c.flags & vm::kBindUnbind)) CHECK(o.offset == 0 && o.handle == 0);
  }
}

void test_gem() {
  std::vector<uint8_t> b(24, 0);
  put<uint64_t>(b, 0, 0x4001);
  put<uint32_t>(b, 8, uapi::kGemWriteback);
  AgxGemCreateArgs a;
  CHECK(agx_decode_gem_create(view(b), &a) == Status::Ok && a.size == 0x4001 && a.flags == 1 && a.vm_id == 0);
  put<uint32_t>(b, 12, 4);   // vm_id without VM_PRIVATE
  CHECK(agx_decode_gem_create(view(b), &a) == Status::Invalid);
  put<uint32_t>(b, 8, uapi::kGemVmPrivate);
  CHECK(agx_decode_gem_create(view(b), &a) == Status::Ok && a.vm_id == 4);
  put<uint32_t>(b, 8, 4);    // unknown flag
  CHECK(agx_decode_gem_create(view(b), &a) == Status::Invalid);
  put<uint32_t>(b, 8, 0);
  put<uint32_t>(b, 12, 0);
  put<uint64_t>(b, 0, 0);    // empty
  CHECK(agx_decode_gem_create(view(b), &a) == Status::Invalid);
  put<uint64_t>(b, 0, ~0ull);   // cannot be rounded to 16 KiB
  CHECK(agx_decode_gem_create(view(b), &a) == Status::Invalid);
  put<uint64_t>(b, 0, 0x4000);
  put<uint32_t>(b, 20, 1);   // pad
  CHECK(agx_decode_gem_create(view(b), &a) == Status::Invalid);
  put<uint32_t>(b, 20, 0);
  check_sizes<AgxGemCreateArgs>(agx_decode_gem_create, 24);
  a.handle = 0x31;
  CHECK(agx_encode_gem_create(a, wview(b)) == Status::Ok && get<uint32_t>(b, 16) == 0x31 && get<uint32_t>(b, 20) == 0);

  std::vector<uint8_t> m(16, 0);
  put<uint32_t>(m, 0, 8);
  AgxGemMmapOffsetArgs mo;
  CHECK(agx_decode_gem_mmap_offset(view(m), &mo) == Status::Ok && mo.handle == 8);
  put<uint32_t>(m, 4, 1);
  CHECK(agx_decode_gem_mmap_offset(view(m), &mo) == Status::Invalid);
  check_sizes<AgxGemMmapOffsetArgs>(agx_decode_gem_mmap_offset, 16);
  mo.offset = 0x80000000000ull;
  CHECK(agx_encode_gem_mmap_offset(mo, wview(m)) == Status::Ok && get<uint64_t>(m, 8) == 0x80000000000ull);

  std::vector<uint8_t> o(40, 0);
  put<uint32_t>(o, 4, uapi::kBindObjectTimestamps);
  put<uint32_t>(o, 8, 5);
  put<uint64_t>(o, 16, 0x4000);
  put<uint64_t>(o, 24, 0x8000);
  put<uint32_t>(o, 32, 99);   // out for a bind
  AgxGemBindObjectArgs bo;
  CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Ok && bo.op == 0 && bo.handle == 5 && bo.offset == 0x4000 && bo.range == 0x8000 &&
        bo.object_handle == 0);
  put<uint32_t>(o, 0, 1);     // unbind: object_handle is an input
  CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Ok && bo.object_handle == 99);
  put<uint32_t>(o, 0, 2);     // unknown op
  CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Invalid);
  put<uint32_t>(o, 0, 0);
  for (uint32_t flags : {0u, 2u, 3u, 0x80000001u}) {
    put<uint32_t>(o, 4, flags);
    CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Invalid);
  }
  put<uint32_t>(o, 4, 1);
  put<uint32_t>(o, 12, 1);    // vm_id must be 0
  CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Invalid);
  put<uint32_t>(o, 12, 0);
  put<uint32_t>(o, 36, 1);    // pad
  CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Invalid);
  put<uint32_t>(o, 36, 0);
  put<uint64_t>(o, 16, 0x1000);   // misaligned
  CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Invalid);
  put<uint64_t>(o, 16, 0);
  put<uint64_t>(o, 24, 0);        // empty
  CHECK(agx_decode_gem_bind_object(view(o), &bo) == Status::Invalid);
  check_sizes<AgxGemBindObjectArgs>(agx_decode_gem_bind_object, 40);
  bo.object_handle = 0x1234;
  CHECK(agx_encode_gem_bind_object(bo, wview(o)) == Status::Ok && get<uint32_t>(o, 32) == 0x1234);
}

void test_queue_and_submit() {
  std::vector<uint8_t> q(24, 0);
  put<uint32_t>(q, 4, 7);
  put<uint32_t>(q, 8, 1);
  put<uint64_t>(q, 16, 0x1100000000ull);
  AgxQueueCreateArgs a;
  CHECK(agx_decode_queue_create(view(q), &a) == Status::Ok && a.vm_id == 7 && a.priority == 1 && a.usc_exec_base == 0x1100000000ull);
  for (uint32_t priority : {2u, 3u, 4u, 0xffffffffu}) {
    put<uint32_t>(q, 8, priority);
    CHECK(agx_decode_queue_create(view(q), &a) == Status::Invalid);
  }
  put<uint32_t>(q, 8, 0);
  put<uint32_t>(q, 0, 1);   // flags
  CHECK(agx_decode_queue_create(view(q), &a) == Status::Invalid);
  put<uint32_t>(q, 0, 0);
  check_sizes<AgxQueueCreateArgs>(agx_decode_queue_create, 24);
  a.queue_id = 0x42;
  CHECK(agx_encode_queue_create(a, wview(q)) == Status::Ok && get<uint32_t>(q, 12) == 0x42 && get<uint64_t>(q, 16) == 0x1100000000ull);

  std::vector<uint8_t> s(40, 0);
  put<uint64_t>(s, 0, 0x100);
  put<uint64_t>(s, 8, 0x200);
  put<uint32_t>(s, 20, 3);
  put<uint32_t>(s, 24, 2);
  put<uint32_t>(s, 28, 1);
  put<uint32_t>(s, 32, 0x300);
  AgxSubmitArgs sa;
  CHECK(agx_decode_submit(view(s), &sa) == Status::Ok && sa.syncs == 0x100 && sa.cmdbuf == 0x200 && sa.queue_id == 3 && sa.in_sync_count == 2 &&
        sa.out_sync_count == 1 && sa.cmdbuf_size == 0x300);
  put<uint32_t>(s, 16, 1);
  CHECK(agx_decode_submit(view(s), &sa) == Status::Invalid);
  put<uint32_t>(s, 16, 0);
  put<uint32_t>(s, 36, 1);
  CHECK(agx_decode_submit(view(s), &sa) == Status::Invalid);
  check_sizes<AgxSubmitArgs>(agx_decode_submit, 40);

  std::vector<uint8_t> y(16, 0);
  put<uint32_t>(y, 0, 1);
  put<uint32_t>(y, 4, 9);
  put<uint64_t>(y, 8, 44);
  AgxSync sy;
  CHECK(agx_decode_sync(view(y), &sy) == Status::Ok && sy.sync_type == 1 && sy.handle == 9 && sy.timeline_value == 44);
  put<uint32_t>(y, 0, 0);   // binary with a point
  CHECK(agx_decode_sync(view(y), &sy) == Status::Invalid);
  put<uint64_t>(y, 8, 0);
  CHECK(agx_decode_sync(view(y), &sy) == Status::Ok);
  put<uint32_t>(y, 0, 2);
  CHECK(agx_decode_sync(view(y), &sy) == Status::Invalid);
  check_sizes<AgxSync>(agx_decode_sync, 16);
}

// A bit flip of every byte of every block: decoders never read outside, and each flip of a checked field is refused or decoded as is.
void test_bit_flips() {
  for (uint32_t n : {8u, 16u, 24u, 40u}) {
    for (uint32_t bit = 0; bit < n * 8; ++bit) {
      std::vector<uint8_t> f(n, 0);
      f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      AgxGetParamsArgs p;
      AgxGetTimeArgs t;
      AgxVmCreateArgs v;
      AgxIdArgs i;
      AgxVmBindArgs vb;
      AgxGemCreateArgs g;
      AgxGemMmapOffsetArgs m;
      AgxGemBindObjectArgs o;
      AgxQueueCreateArgs q;
      AgxSubmitArgs s;
      AgxSync y;
      AgxBindOp op;
      (void)agx_decode_get_params(view(f), &p);
      (void)agx_decode_get_time(view(f), &t);
      (void)agx_decode_vm_create(view(f), &v);
      (void)agx_decode_id(view(f), &i);
      (void)agx_decode_vm_bind(view(f), &vb);
      (void)agx_decode_gem_create(view(f), &g);
      (void)agx_decode_gem_mmap_offset(view(f), &m);
      (void)agx_decode_gem_bind_object(view(f), &o);
      (void)agx_decode_queue_create(view(f), &q);
      (void)agx_decode_submit(view(f), &s);
      (void)agx_decode_sync(view(f), &y);
      (void)agx_decode_bind_op(view(f), &op);
      // A pad bit of SUBMIT (bytes 36..39) or its flags (16..19) is always refused.
      if (n == 40 && ((bit / 8 >= 36) || (bit / 8 >= 16 && bit / 8 < 20))) CHECK(agx_decode_submit(view(f), &s) == Status::Invalid);
      // A pad or must-be-zero bit of VM_DESTROY.
      if (n == 8 && bit / 8 >= 4) CHECK(agx_decode_id(view(f), &i) == Status::Invalid);
    }
  }
}

void test_params() {
  GpuIdentity id;
  id.generation = 14;
  id.variant = 'S';
  id.revision_code = 0x11;
  id.dies = 1;
  id.clusters = 2;
  id.cores_per_cluster = 6;
  id.core_masks[0] = 0x3f;
  id.core_masks[1] = 0x1f;
  const AgxParamsGlobal p = agx_params_global(id, 0x6020, 1398000000ull, kDefaultFaultControl);
  std::vector<uint8_t> out(592, 0xEE);
  agx_encode_params_global(p, wview(out));
  CHECK(get<uint64_t>(out, 0) == uapi::kFeatureSoftFaults && get<uint32_t>(out, 8) == 14 && get<uint32_t>(out, 12) == 'S' && get<uint32_t>(out, 16) == 0x11 &&
        get<uint32_t>(out, 20) == 0x6020 && get<uint32_t>(out, 24) == 1 && get<uint32_t>(out, 28) == 2 && get<uint32_t>(out, 32) == 6 &&
        get<uint32_t>(out, 36) == 1398000);
  CHECK(get<uint64_t>(out, 40) == 0x3f && get<uint64_t>(out, 48) == 0x1f && get<uint64_t>(out, 56) == 0 && get<uint64_t>(out, 40 + 63 * 8) == 0);
  CHECK(get<uint64_t>(out, 552) == 0x4000 && get<uint64_t>(out, 560) == 0x7fffff8000ull && get<uint64_t>(out, 568) == 0x20000000 &&
        get<uint32_t>(out, 576) == 64 && get<uint32_t>(out, 580) == 16 && get<uint64_t>(out, 584) == 1000000000ull);
  // Hard faults (fault_control 0): no feature bit.
  CHECK(agx_params_global(id, 0x6020, 0, 0).features == 0);
}

// --- Fences and sync objects

void test_sync_objects() {
  DmaArena arena{16ull << 20};
  AgxSyncObjects syncs(arena);
  uint32_t a = 0, b = 0, c = 0;
  CHECK(syncs.create(false, &a) == Status::Ok && syncs.create(true, &b) == Status::Ok && a == 1 && b == 2 && syncs.count() == 2);
  List<AgxFenceRef> fences(arena);
  // A binary object without a fence has nothing to wait for; a signalled one gives its fence.
  CHECK(syncs.wait_fences(a, uapi::kSyncBinary, 0, fences) == Status::Invalid);
  CHECK(syncs.wait_fences(b, uapi::kSyncBinary, 0, fences) == Status::Ok && fences.count() == 1 && fences[0]->signalled());
  CHECK(syncs.wait_fences(9, uapi::kSyncBinary, 0, fences) == Status::NotFound && syncs.wait_fences(0, uapi::kSyncBinary, 0, fences) == Status::NotFound);
  fences.clear();
  // Binary: attach replaces.
  AgxFenceRef f1 = AgxFenceRef::make(arena), f2 = AgxFenceRef::make(arena);
  CHECK(syncs.attach(a, uapi::kSyncBinary, 0, f1) == Status::Ok && syncs.attach(a, uapi::kSyncBinary, 0, f2) == Status::Ok);
  CHECK(syncs.wait_fences(a, uapi::kSyncBinary, 0, fences) == Status::Ok && fences.count() == 1 && fences[0].get() == f2.get());
  fences.clear();
  CHECK(syncs.reset(a) == Status::Ok && syncs.wait_fences(a, uapi::kSyncBinary, 0, fences) == Status::Invalid);
  // Timeline: increasing points; a wait takes the first point at or above, plus the unsignalled ones before it.
  CHECK(syncs.create(false, &c) == Status::Ok);
  AgxFenceRef p1 = AgxFenceRef::make(arena), p3 = AgxFenceRef::make(arena), p5 = AgxFenceRef::make(arena);
  CHECK(syncs.check_attach(c, uapi::kSyncTimeline, 0) == Status::Invalid);
  CHECK(syncs.attach(c, uapi::kSyncTimeline, 1, p1) == Status::Ok && syncs.attach(c, uapi::kSyncTimeline, 3, p3) == Status::Ok);
  CHECK(syncs.attach(c, uapi::kSyncTimeline, 3, p5) == Status::Invalid && syncs.check_attach(c, uapi::kSyncTimeline, 2) == Status::Invalid);
  CHECK(syncs.check_attach(c, uapi::kSyncTimeline, 5) == Status::Ok && syncs.attach(c, uapi::kSyncTimeline, 5, p5) == Status::Ok);
  CHECK(syncs.wait_fences(c, uapi::kSyncTimeline, 2, fences) == Status::Ok && fences.count() == 2 && fences[0].get() == p1.get() &&
        fences[1].get() == p3.get());
  fences.clear();
  p1->signal(Status::Ok);
  CHECK(syncs.wait_fences(c, uapi::kSyncTimeline, 4, fences) == Status::Ok && fences.count() == 2 && fences[0].get() == p3.get() &&
        fences[1].get() == p5.get());
  fences.clear();
  CHECK(syncs.wait_fences(c, uapi::kSyncTimeline, 6, fences) == Status::Invalid);   // not submitted yet
  // Signalled points below the newest signalled one go when a point is added.
  p3->signal(Status::Io);
  AgxFenceRef p7 = AgxFenceRef::make(arena);
  CHECK(syncs.attach(c, uapi::kSyncTimeline, 7, p7) == Status::Ok);
  CHECK(syncs.wait_fences(c, uapi::kSyncTimeline, 1, fences) == Status::Ok && fences.count() == 1 && fences[0].get() == p3.get() &&
        fences[0]->error() == Status::Io);
  fences.clear();
  CHECK(syncs.destroy(c) == Status::Ok && syncs.destroy(c) == Status::NotFound && syncs.count() == 2);
  // The freed handle is reused.
  uint32_t d = 0;
  CHECK(syncs.create(false, &d) == Status::Ok && d == c);

  // Waits from several threads: all wake on one signal; a timed wait times out.
  AgxFenceRef shared = AgxFenceRef::make(arena);
  CHECK(shared->wait(1000) == Status::TimedOut && shared->error() == Status::Ok);
  int woke = 0;
  std::vector<std::thread> waiters;
  for (int i = 0; i < 4; ++i) waiters.emplace_back([&] {
    if (shared->wait(0) == Status::Ok && shared->error() == Status::Canceled) __atomic_add_fetch(&woke, 1, __ATOMIC_RELAXED);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  shared->signal(Status::Canceled);
  shared->signal(Status::Ok);   // the first signal wins
  for (std::thread& t : waiters) t.join();
  CHECK(woke == 4 && shared->error() == Status::Canceled);
  // Objects created and destroyed from several threads.
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) workers.emplace_back([&] {
    for (int i = 0; i < 200; ++i) {
      uint32_t h = 0;
      if (syncs.create(true, &h) != Status::Ok) continue;
      List<AgxFenceRef> mine(arena);
      if (syncs.wait_fences(h, uapi::kSyncBinary, 0, mine) != Status::Ok || mine.count() != 1) __atomic_add_fetch(&g_failed, 1, __ATOMIC_RELAXED);
      if (syncs.destroy(h) != Status::Ok) __atomic_add_fetch(&g_failed, 1, __ATOMIC_RELAXED);
    }
  });
  for (std::thread& t : workers) t.join();
  CHECK(syncs.count() == 3);
  // The limit.
  AgxSyncObjects small(arena);
  uint32_t h = 0;
  uint32_t made = 0;
  while (small.create(false, &h) == Status::Ok) ++made;
  CHECK(made == AgxSyncObjects::kMaxObjects);
}

}  // namespace

int main() {
  test_numbers();
  test_get_params_and_time();
  test_vm_create();
  test_vm_bind();
  test_gem();
  test_queue_and_submit();
  test_bit_flips();
  test_params();
  test_sync_objects();
  if (g_failed != 0) {
    printf("AgxUapiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxUapiTest: all passed\n");
  return 0;
}
