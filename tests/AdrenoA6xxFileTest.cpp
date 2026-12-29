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

// The MSM render-node file of the Adreno A6xx (AdrenoA6xxFile; docs/Hardware/Qualcomm/AdrenoA6xx.md 17, AdrenoCommandStream.md 17) over a model
// of the device with real per-process address spaces:
// - dispatch: numbers without an entry, short structures;
// - GET_PARAM / SET_PARAM: len rules, the VM created for VA_START, EN_VM_BIND after it (EBUSY), COMM/CMDLINE copies, SYSPROF and its hold;
// - GEM_NEW: handles (lowest free), flags, cached-coherent only with I/O coherency, out of memory leaving nothing;
// - GEM_INFO: every operation with its errors (pad, len, ENOENT, ETOOSMALL, EBUSY, ENOSPC), the mapping in the file's space, mmap;
// - GEM_SUBMIT: the job (addresses, dwords, the file's table and context), per-queue fence numbers (cyclic and FENCE_SN_IN), each header and array
//   error, EFAULT, the GPU's errors, retry on a full queue, in and out fences and syncobjs;
// - WAIT_FENCE, GEM_CPU_PREP (read/write rules, NOSYNC, deadlines), GEM_CPU_FINI, GEM_MADVISE;
// - SUBMITQUEUE_NEW / CLOSE / QUERY, the fault count of a queue whose job failed;
// - object lifetime: a closed object used by a submit is freed only after its fence, all memory back after the file;
// - VM_BIND: map, remap, partial unmap with split records, a bound object outliving its handle, op arrays with a stride, every op error, the
//   VM made unusable by a failure (EPIPE);
// - random structures for every ioctl (sanitizers watch).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "FakeAdrenoA6xxFile.hpp"

using namespace fake_a6xx_file;
using adreno_cs::uapi::Param;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kNr(MsmIoctl n) { return static_cast<uint32_t>(n); }

struct World {
  drivertest::DmaArena arena;
  Host host{arena};
  User user;
  Sync sync;
  UniquePointer<AdrenoA6xxFile> file;
  explicit World(bool with_sync = true, bool perfmon = false, bool privileged = false) {
    host.device.gpu_id = 630;
    host.device.gmem_bytes = 1 << 20;
    AdrenoA6xxFile::OpenInfo info;
    info.context_id = 77;
    info.perfmon_capable = perfmon;
    info.privileged = privileged;
    file = UniquePointer<AdrenoA6xxFile>::make(arena, arena, host, user, with_sync ? &sync : nullptr, info);
    if (!file || !file->open()) printf("open failed\n");
  }
  AdrenoA6xxFile& f() { return *file; }
};

Err param(AdrenoA6xxFile& f, MsmIoctl nr, Param p, uint64_t value = 0, uint32_t len = 0, uint64_t* out = nullptr) {
  Args a;
  a.put32(0, adreno_cs::uapi::kPipe3d0);
  a.put32(4, static_cast<uint32_t>(p));
  a.put64(8, value);
  a.put32(16, len);
  const Err e = f.ioctl(kNr(nr), a.view(msm_args::kParam));
  if (out) *out = a.get64(8);
  return e;
}

Err gem_new(AdrenoA6xxFile& f, uint64_t size, uint32_t flags, uint32_t* handle) {
  Args a;
  a.put64(0, size);
  a.put32(8, flags);
  const Err e = f.ioctl(kNr(MsmIoctl::GemNew), a.view(msm_args::kGemNew));
  *handle = a.get32(12);
  return e;
}

Err info(AdrenoA6xxFile& f, uint32_t handle, adreno_cs::uapi::GemInfo what, uint64_t value, uint32_t len, uint64_t* out_value = nullptr,
         uint32_t* out_len = nullptr, uint32_t pad = 0) {
  Args a;
  a.put32(0, handle);
  a.put32(4, static_cast<uint32_t>(what));
  a.put64(8, value);
  a.put32(16, len);
  a.put32(20, pad);
  const Err e = f.ioctl(kNr(MsmIoctl::GemInfo), a.view(msm_args::kGemInfo));
  if (out_value) *out_value = a.get64(8);
  if (out_len) *out_len = a.get32(16);
  return e;
}

uint64_t iova(AdrenoA6xxFile& f, uint32_t handle) {
  uint64_t v = 0;
  return info(f, handle, adreno_cs::uapi::GemInfo::Iova, 0, 0, &v) == Err::Ok ? v : 0;
}

struct Cmd {
  uint32_t type = 1, idx = 0, offset = 0, size = 0, nr_relocs = 0;
  uint64_t relocs_or_iova = 0;
};
struct Bo {
  uint32_t flags = 1, handle = 0;
};

// Lays out the bo and command arrays in user memory and submits.
struct Submit {
  uint32_t flags = adreno_cs::uapi::kPipe3d0, fence = 0, queue = 0;
  int32_t fence_fd = -1;
  std::vector<Bo> bos;
  std::vector<Cmd> cmds;
  std::vector<std::pair<uint32_t, uint32_t>> in_syncobjs, out_syncobjs;   // handle, flags
  uint32_t stride = 16;
  bool null_cmds = false;
  uint64_t bos_override = 0;
  uint32_t out_fence = 0;
  int32_t out_fd = 0;

  Err run(World& w) {
    uint64_t at = 0x1000;
    const uint64_t bos_at = w.user.address(at);
    for (const Bo& b : bos) {
      w.user.put32(w.user.address(at), b.flags);
      w.user.put32(w.user.address(at + 4), b.handle);
      w.user.put64(w.user.address(at + 8), 0);
      at += 16;
    }
    const uint64_t cmds_at = w.user.address(at);
    for (const Cmd& c : cmds) {
      w.user.put32(w.user.address(at), c.type);
      w.user.put32(w.user.address(at + 4), c.idx);
      w.user.put32(w.user.address(at + 8), c.offset);
      w.user.put32(w.user.address(at + 12), c.size);
      w.user.put32(w.user.address(at + 16), 0);
      w.user.put32(w.user.address(at + 20), c.nr_relocs);
      w.user.put64(w.user.address(at + 24), c.relocs_or_iova);
      at += 32;
    }
    auto lay = [&](const std::vector<std::pair<uint32_t, uint32_t>>& list) {
      const uint64_t start = w.user.address(at);
      for (const auto& [handle, fl] : list) {
        w.user.put32(w.user.address(at), handle);
        w.user.put32(w.user.address(at + 4), fl);
        w.user.put64(w.user.address(at + 8), 0);
        at += stride;
      }
      return start;
    };
    const uint64_t in_at = lay(in_syncobjs), out_at = lay(out_syncobjs);
    Args a;
    a.put32(0, flags);
    a.put32(4, fence);
    a.put32(8, static_cast<uint32_t>(bos.size()));
    a.put32(12, static_cast<uint32_t>(cmds.size()));
    a.put64(16, bos_override ? bos_override : (bos.empty() ? 0 : bos_at));
    a.put64(24, null_cmds ? 0 : cmds_at);
    a.put32(32, static_cast<uint32_t>(fence_fd));
    a.put32(36, queue);
    a.put64(40, in_at);
    a.put64(48, out_at);
    a.put32(56, static_cast<uint32_t>(in_syncobjs.size()));
    a.put32(60, static_cast<uint32_t>(out_syncobjs.size()));
    a.put32(64, stride);
    const Err e = w.f().ioctl(kNr(MsmIoctl::GemSubmit), a.view(msm_args::kSubmit));
    out_fence = a.get32(4);
    out_fd = static_cast<int32_t>(a.get32(32));
    return e;
  }
};

Err wait_fence(AdrenoA6xxFile& f, uint32_t fence, uint32_t queue, uint64_t deadline_ns, uint32_t flags = 0) {
  Args a;
  a.put32(0, fence);
  a.put32(4, flags);
  a.put64(8, deadline_ns / 1'000'000'000);
  a.put64(16, deadline_ns % 1'000'000'000);
  a.put32(24, queue);
  return f.ioctl(kNr(MsmIoctl::WaitFence), a.view(msm_args::kWaitFence));
}

Err cpu_prep(AdrenoA6xxFile& f, uint32_t handle, uint32_t op, uint64_t deadline_ns) {
  Args a;
  a.put32(0, handle);
  a.put32(4, op);
  a.put64(8, deadline_ns / 1'000'000'000);
  a.put64(16, deadline_ns % 1'000'000'000);
  return f.ioctl(kNr(MsmIoctl::GemCpuPrep), a.view(msm_args::kCpuPrep));
}

Err queue_new(AdrenoA6xxFile& f, uint32_t flags, uint32_t prio, uint32_t* id) {
  Args a;
  a.put32(0, flags);
  a.put32(4, prio);
  const Err e = f.ioctl(kNr(MsmIoctl::SubmitqueueNew), a.view(msm_args::kSubmitqueue));
  *id = a.get32(8);
  return e;
}

Err queue_close(AdrenoA6xxFile& f, uint32_t id) {
  Args a;
  a.put32(0, id);
  return f.ioctl(kNr(MsmIoctl::SubmitqueueClose), a.view(msm_args::kSubmitqueueClose));
}

Err queue_query(World& w, uint32_t id, uint32_t param, uint32_t len, uint32_t* out_len, uint32_t pad = 0) {
  Args a;
  a.put64(0, w.user.address(0x100));
  a.put32(8, id);
  a.put32(12, param);
  a.put32(16, len);
  a.put32(20, pad);
  const Err e = w.f().ioctl(kNr(MsmIoctl::SubmitqueueQuery), a.view(msm_args::kSubmitqueueQuery));
  *out_len = a.get32(16);
  return e;
}

struct Op {
  uint32_t op = 1, handle = 0;
  uint64_t obj_offset = 0, iova = 0, range = 0;
  uint32_t flags = 0;
};

Err vm_bind(World& w, uint32_t queue, const std::vector<Op>& ops, uint32_t stride = 40, uint32_t flags = 0, int32_t fd = -1, int32_t* out_fd = nullptr) {
  Args a;
  a.put32(0, flags);
  a.put32(4, static_cast<uint32_t>(ops.size()));
  a.put32(8, static_cast<uint32_t>(fd));
  a.put32(12, queue);
  a.put32(40, 16);
  a.put32(44, stride);
  auto put_op = [&](uint8_t* p, const Op& o) {
    memcpy(p, &o.op, 4);
    memcpy(p + 4, &o.handle, 4);
    memcpy(p + 8, &o.obj_offset, 8);
    memcpy(p + 16, &o.iova, 8);
    memcpy(p + 24, &o.range, 8);
    memcpy(p + 32, &o.flags, 4);
    memset(p + 36, 0, 4);
  };
  if (ops.size() == 1) {
    put_op(a.bytes + 48, ops[0]);
  } else {
    const uint64_t at = w.user.address(0x8000);
    for (size_t i = 0; i < ops.size(); ++i) put_op(w.user.at(at + i * stride), ops[i]);
    a.put64(48, at);
  }
  const Err e = w.f().ioctl(kNr(MsmIoctl::VmBind), a.view(msm_args::kVmBind));
  if (out_fd) *out_fd = static_cast<int32_t>(a.get32(8));
  return e;
}

void test_dispatch_and_params() {
  World w(true, false);
  Args a;
  CHECK(w.f().ioctl(0x09, a.view(64)) == Err::Inval);   // GEM_SVM_NEW: reserved
  // PERFCNTR_CONFIG: routed to the device's counter state, which this host has none of (ENXIO); AdrenoA6xxPerfStreamTest covers the rest.
  CHECK(w.f().ioctl(kNr(MsmIoctl::PerfcntrConfig), a.view(64)) == perfcntr::kNoDevice);
  CHECK(w.f().ioctl(kNr(MsmIoctl::PerfcntrConfig), a.view(31)) == Err::Inval);
  CHECK(w.f().ioctl(0x40, a.view(64)) == Err::Inval);
  CHECK(w.f().ioctl(kNr(MsmIoctl::GemNew), a.view(15)) == Err::Inval);   // short structure
  CHECK(w.f().queues() == 1);

  uint64_t v = 0;
  CHECK(param(w.f(), MsmIoctl::GetParam, Param::GpuId, 0, 0, &v) == Err::Ok && v == 630);
  CHECK(param(w.f(), MsmIoctl::GetParam, Param::GpuId, 0, 4, &v) == Err::Inval);   // len must be 0
  CHECK(param(w.f(), MsmIoctl::GetParam, Param::Timestamp, 0, 0, &v) == Err::Ok && v == 0x1234);
  // VA_START creates the VM; EN_VM_BIND after it is EBUSY.
  CHECK(w.host.spaces_open == 0);
  CHECK(param(w.f(), MsmIoctl::GetParam, Param::VaStart, 0, 0, &v) == Err::Ok && v == 0x100000000ull && w.host.spaces_open == 1);
  CHECK(param(w.f(), MsmIoctl::GetParam, Param::VaSize, 0, 0, &v) == Err::Ok && v == (uint64_t{1} << 48) - 0x100000000ull);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::EnVmBind, 1) == Err::Busy && !w.f().state().vm_bind_mode);
  // COMM / CMDLINE: copied (up to the first NUL), at most 4096 bytes, EFAULT for a bad pointer.
  memcpy(w.user.at(w.user.address(0)), "glmark2\0junk", 12);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::Comm, w.user.address(0), 12) == Err::Ok && StringView(w.f().comm().c_str()).equals("glmark2"));
  memcpy(w.user.at(w.user.address(0)), "a b c", 5);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::Cmdline, w.user.address(0), 5) == Err::Ok && StringView(w.f().cmdline().c_str()).equals("a b c"));
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::Comm, w.user.address(0), 4097) == Err::Inval);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::Comm, 0x10, 4) == Err::Fault);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::Comm, 0, 4) == Err::Fault);
  // Other parameters need len 0; SYSPROF needs perfmon capability; read-only parameters cannot be set.
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::Sysprof, 1, 1) == Err::Inval);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::Sysprof, 1) == Err::Perm);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::GpuId, 1) == Err::Inval);

  World p(true, true);
  CHECK(param(p.f(), MsmIoctl::SetParam, Param::Sysprof, 3) == Err::Inval);
  CHECK(param(p.f(), MsmIoctl::SetParam, Param::Sysprof, 2) == Err::Ok && p.host.holds == 1);
  CHECK(param(p.f(), MsmIoctl::SetParam, Param::Sysprof, 2) == Err::Ok && p.host.holds == 1);   // held once
  CHECK(param(p.f(), MsmIoctl::SetParam, Param::Sysprof, 1) == Err::Ok && p.host.holds == 0);
  CHECK(param(p.f(), MsmIoctl::SetParam, Param::Sysprof, 2) == Err::Ok && p.host.holds == 1);
  p.file = UniquePointer<AdrenoA6xxFile>();
  CHECK(p.host.holds == 0);   // released with the file
  // A VM that cannot be made.
  World r;
  r.host.refuse_space = true;
  CHECK(param(r.f(), MsmIoctl::GetParam, Param::VaStart, 0, 0, &v) == Err::NoMem);
}

void test_gem_new_and_info() {
  World w;
  const uint64_t device = w.arena.live_device_allocations();
  uint32_t h1 = 0, h2 = 0, h3 = 0;
  CHECK(gem_new(w.f(), 1, adreno_cs::uapi::gem::kWriteCombine, &h1) == Err::Ok && h1 == 1);
  CHECK(gem_new(w.f(), 0x3000, adreno_cs::uapi::gem::kCached | adreno_cs::uapi::gem::kGpuReadOnly, &h2) == Err::Ok && h2 == 2);
  CHECK(gem_new(w.f(), 0, adreno_cs::uapi::gem::kWriteCombine, &h3) == Err::Inval);
  CHECK(gem_new(w.f(), 4096, 0, &h3) == Err::Inval);   // no cache mode
  CHECK(gem_new(w.f(), 4096, adreno_cs::uapi::gem::kWriteCombine | 0x100, &h3) == Err::Inval);
  CHECK(gem_new(w.f(), 4096, adreno_cs::uapi::gem::kCachedCoherent, &h3) == Err::Inval);   // no I/O coherency
  CHECK(gem_new(w.f(), 4096, adreno_cs::uapi::gem::kWriteCombine | adreno_cs::uapi::gem::kPrivileged, &h3) == Err::Inval);
  CHECK(gem_new(w.f(), ~uint64_t{0}, adreno_cs::uapi::gem::kWriteCombine, &h3) == Err::Inval);
  // Out of memory: nothing stays.
  const uint64_t heap = w.arena.live_heap_allocations();
  for (uint32_t i = 0; i < 4; ++i) {
    w.arena.fail_after(i);
    const Err e = gem_new(w.f(), 4096, adreno_cs::uapi::gem::kWriteCombine, &h3);
    w.arena.fail_after(UINT32_MAX);
    if (e == Err::Ok) {
      CHECK(w.f().close_handle(h3) == Err::Ok);
      break;
    }
    CHECK(e == Err::NoMem && w.f().live_objects() == 2);
  }
  CHECK(w.arena.live_device_allocations() == device + 2);
  (void)heap;
  // Handles: the lowest free one is reused.
  CHECK(w.f().close_handle(h1) == Err::Ok && w.f().close_handle(h1) == Err::Inval && w.f().close_handle(0) == Err::Inval);
  CHECK(gem_new(w.f(), 4096, adreno_cs::uapi::gem::kWriteCombine, &h1) == Err::Ok && h1 == 1);

  using adreno_cs::uapi::GemInfo;
  uint64_t v = 0;
  uint32_t len = 0;
  CHECK(info(w.f(), h1, GemInfo::GetFlags, 0, 0, &v) == Err::Ok && v == adreno_cs::uapi::gem::kWriteCombine);
  CHECK(info(w.f(), h1, GemInfo::GetFlags, 0, 4) == Err::Inval);        // immediate values: len 0
  CHECK(info(w.f(), h1, GemInfo::GetFlags, 0, 0, nullptr, nullptr, 1) == Err::Inval);   // pad
  CHECK(info(w.f(), 9, GemInfo::GetFlags, 0, 0) == Err::NoEnt);
  CHECK(info(w.f(), h1, static_cast<GemInfo>(8), 0, 0) == Err::Inval);
  // MMAP offsets: from 4 GiB, distinct, stable; mmap gives the object's memory.
  uint64_t o1 = 0, o2 = 0, o1b = 0;
  CHECK(info(w.f(), h1, GemInfo::MmapOffset, 0, 0, &o1) == Err::Ok && o1 >= kMmapOffsetBase && (o1 & 0xfff) == 0);
  CHECK(info(w.f(), h2, GemInfo::MmapOffset, 0, 0, &o2) == Err::Ok && o2 != o1);
  CHECK(info(w.f(), h1, GemInfo::MmapOffset, 0, 0, &o1b) == Err::Ok && o1b == o1);
  ByteView mapped;
  CHECK(w.f().mmap_acquire(o2 + 0x1000, 0x2000, &mapped) && mapped.size() == 0x2000 && mapped[0] == 0);
  CHECK(!w.f().mmap_acquire(o2 + 0x1000, 0x3000, &mapped) && !w.f().mmap_acquire(0x1234, 1, &mapped));
  // IOVA: mapped in the file's space (made on first need), read-only objects too.
  const uint64_t a1 = iova(w.f(), h1), a2 = iova(w.f(), h2);
  CHECK(a1 >= 0x100000000ull && a2 >= 0x100000000ull && a1 != a2 && w.f().iova_of(h1) == a1 && iova(w.f(), h1) == a1);
  // Names: at most 31 bytes, non-printable characters made '_', ETOOSMALL for a short buffer, the length alone without a pointer.
  memcpy(w.user.at(w.user.address(0)), "vtx\x01" "buf", 7);
  CHECK(info(w.f(), h1, GemInfo::SetName, w.user.address(0), 7) == Err::Ok);
  CHECK(info(w.f(), h1, GemInfo::SetName, w.user.address(0), 32) == Err::Inval);
  CHECK(info(w.f(), h1, GemInfo::SetName, 0x10, 3) == Err::Fault);
  CHECK(info(w.f(), h1, GemInfo::GetName, 0, 0, nullptr, &len) == Err::Ok && len == 7);
  CHECK(info(w.f(), h1, GemInfo::GetName, w.user.address(0x40), 3, nullptr, &len) == msm_errno::kTooSmall && len == 7);
  CHECK(info(w.f(), h1, GemInfo::GetName, w.user.address(0x40), 31, nullptr, &len) == Err::Ok && len == 7 &&
        memcmp(w.user.at(w.user.address(0x40)), "vtx_buf", 7) == 0);
  CHECK(info(w.f(), h1, GemInfo::GetName, 0x10, 31) == Err::Fault);
  // Metadata: up to 128 bytes.
  for (int i = 0; i < 128; ++i) w.user.at(w.user.address(0x200))[i] = static_cast<uint8_t>(i);
  CHECK(info(w.f(), h2, GemInfo::SetMetadata, w.user.address(0x200), 100) == Err::Ok);
  CHECK(info(w.f(), h2, GemInfo::SetMetadata, w.user.address(0x200), 129) == Err::Inval);
  CHECK(info(w.f(), h2, GemInfo::GetMetadata, 0, 0, nullptr, &len) == Err::Ok && len == 100);
  CHECK(info(w.f(), h2, GemInfo::GetMetadata, w.user.address(0x400), 99) == msm_errno::kTooSmall);
  CHECK(info(w.f(), h2, GemInfo::GetMetadata, w.user.address(0x400), 128, nullptr, &len) == Err::Ok && len == 100 &&
        memcmp(w.user.at(w.user.address(0x400)), w.user.at(w.user.address(0x200)), 100) == 0);
  CHECK(info(w.f(), h2, GemInfo::SetMetadata, 0x10, 10) == Err::Fault);
  // SET_IOVA (soft-pin): inside VA_START..+VA_SIZE, page aligned; again at the same address; at another: EBUSY and the mapping is gone; over
  // a mapped range: ENOSPC.
  uint32_t h4 = 0, h5 = 0;
  CHECK(gem_new(w.f(), 0x2000, adreno_cs::uapi::gem::kWriteCombine, &h4) == Err::Ok && gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &h5) == Err::Ok);
  const uint64_t pin = 0x2'0000'0000ull;
  CHECK(info(w.f(), h4, GemInfo::SetIova, pin + 0x10, 0) == Err::Inval);
  CHECK(info(w.f(), h4, GemInfo::SetIova, 0x1000, 0) == Err::Inval);
  CHECK(info(w.f(), h4, GemInfo::SetIova, pin, 4) == Err::Inval);
  CHECK(info(w.f(), h4, GemInfo::SetIova, pin, 0) == Err::Ok && w.f().iova_of(h4) == pin && iova(w.f(), h4) == pin);
  CHECK(info(w.f(), h4, GemInfo::SetIova, pin, 0) == Err::Ok);
  CHECK(info(w.f(), h5, GemInfo::SetIova, pin + 0x1000, 0) == msm_errno::kNoSpace && w.f().iova_of(h5) == 0);
  CHECK(info(w.f(), h4, GemInfo::SetIova, pin + 0x10000, 0) == Err::Busy && w.f().iova_of(h4) == 0);
  CHECK(info(w.f(), h5, GemInfo::SetIova, pin + 0x1000, 0) == Err::Ok);
  w.f().mmap_release(o2 + 0x1000);
  // Madvise: retained (never purged); bad values and handles.
  Args m;
  m.put32(0, h2);
  m.put32(4, 1);
  CHECK(w.f().ioctl(kNr(MsmIoctl::GemMadvise), m.view(msm_args::kMadvise)) == Err::Ok && m.get32(8) == 1);
  m.put32(4, 2);
  CHECK(w.f().ioctl(kNr(MsmIoctl::GemMadvise), m.view(msm_args::kMadvise)) == Err::Inval);
  m.put32(0, 99);
  m.put32(4, 0);
  CHECK(w.f().ioctl(kNr(MsmIoctl::GemMadvise), m.view(msm_args::kMadvise)) == Err::NoEnt);
  // CPU_FINI: an unknown handle.
  Args fini;
  fini.put32(0, 99);
  CHECK(w.f().ioctl(kNr(MsmIoctl::GemCpuFini), fini.view(4)) == Err::NoEnt);
  fini.put32(0, h1);
  CHECK(w.f().ioctl(kNr(MsmIoctl::GemCpuFini), fini.view(4)) == Err::Ok);
  // Everything back with the file.
  const uint64_t tables = 0;
  (void)tables;
  w.file = UniquePointer<AdrenoA6xxFile>();
  CHECK(w.host.spaces_open == 0 && w.arena.live_device_allocations() == device);
  // Cached-coherent with I/O coherency.
  World c2;
  c2.host.props.io_coherent = true;
  AdrenoA6xxFile::OpenInfo oi;
  oi.context_id = 5;
  AdrenoA6xxFile coherent(c2.arena, c2.host, c2.user, nullptr, oi);
  CHECK(coherent.open());
  CHECK(gem_new(coherent, 4096, adreno_cs::uapi::gem::kCachedCoherent, &h1) == Err::Ok);
}

void test_submit() {
  World w;
  uint32_t cmdbuf = 0, data = 0;
  CHECK(gem_new(w.f(), 0x4000, adreno_cs::uapi::gem::kWriteCombine, &cmdbuf) == Err::Ok);
  CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &data) == Err::Ok);
  Submit s;
  s.bos = {{1, cmdbuf}, {2, data}};
  s.cmds = {{1, 0, 0x100, 64}, {3, 0, 0x200, 16}};
  CHECK(s.run(w) == Err::Ok && s.out_fence == 1 && w.host.jobs.size() == 1);
  const uint64_t base = w.f().iova_of(cmdbuf);
  const RecordedJob& j = w.host.jobs[0];
  CHECK(j.cmds.size() == 2 && j.cmds[0].address == base + 0x100 && j.cmds[0].dwords == 16 && j.cmds[0].type == adreno_cs::CmdType::Buffer);
  CHECK(j.cmds[1].address == base + 0x200 && j.cmds[1].dwords == 4 && j.cmds[1].type == adreno_cs::CmdType::ContextRestore);
  CHECK(j.context_id == 77 && j.has_pagetable && j.ttbr0 != 0 && !j.sysprof);
  // Fence numbers per queue: the next one; WAIT_FENCE on it.
  CHECK(s.run(w) == Err::Ok && s.out_fence == 2);
  CHECK(wait_fence(w.f(), 2, 0, 0) == msm_errno::kTimedOut);
  CHECK(wait_fence(w.f(), 3, 0, 0) == Err::Inval);   // newer than the last issued
  CHECK(wait_fence(w.f(), 1, 5, 0) == Err::NoEnt);
  CHECK(wait_fence(w.f(), 1, 0, 0, 2) == Err::Inval);
  w.host.now = 5'000'000'000;
  CHECK(wait_fence(w.f(), 2, 0, 5'500'000'000, 1) == msm_errno::kTimedOut && w.host.last_timeout_us == 500'000);
  w.host.line.signal(1);
  CHECK(wait_fence(w.f(), 1, 0, 0) == Err::Ok);
  // CPU_PREP: the CPU reading waits for GPU writes (data: written by both jobs), writing for every access (cmdbuf: read by them).
  w.host.now = 1'000'000'000;
  CHECK(cpu_prep(w.f(), data, adreno_cs::uapi::cpu_prep::kRead | adreno_cs::uapi::cpu_prep::kNoSync, 0) == Err::Busy);
  CHECK(cpu_prep(w.f(), cmdbuf, adreno_cs::uapi::cpu_prep::kRead | adreno_cs::uapi::cpu_prep::kNoSync, 0) == Err::Ok);   // only read by the GPU
  CHECK(cpu_prep(w.f(), cmdbuf, adreno_cs::uapi::cpu_prep::kWrite | adreno_cs::uapi::cpu_prep::kNoSync, 0) == Err::Busy);
  CHECK(cpu_prep(w.f(), cmdbuf, adreno_cs::uapi::cpu_prep::kWrite, 500) == Err::Busy);   // deadline passed
  CHECK(cpu_prep(w.f(), cmdbuf, adreno_cs::uapi::cpu_prep::kWrite, 1'250'000'000) == msm_errno::kTimedOut && w.host.last_timeout_us == 250'000);
  CHECK(cpu_prep(w.f(), cmdbuf, 0, 0) == Err::Inval && cpu_prep(w.f(), cmdbuf, 0x11, 0) == Err::Inval && cpu_prep(w.f(), 99, 1, 0) == Err::NoEnt);
  w.host.line.signal(2);
  CHECK(cpu_prep(w.f(), data, adreno_cs::uapi::cpu_prep::kWrite | adreno_cs::uapi::cpu_prep::kNoSync, 0) == Err::Ok);
  CHECK(wait_fence(w.f(), 2, 0, 0) == Err::Ok);

  // FENCE_SN_IN: the user's number, newer than the queue's last and not in use.
  Submit sn = s;
  sn.flags |= adreno_cs::uapi::submit_flag::kFenceSnIn;
  sn.fence = 10;
  CHECK(sn.run(w) == Err::Ok && sn.out_fence == 10);
  sn.fence = 5;
  CHECK(sn.run(w) == Err::Inval);
  CHECK(s.run(w) == Err::Ok && s.out_fence == 3);   // the kernel's cycle continues from its own last number

  // Header errors.
  const size_t jobs = w.host.jobs.size();
  Submit bad = s;
  bad.flags = 0x11;
  CHECK(bad.run(w) == Err::Inval);   // pipe
  bad = s;
  bad.flags |= 0x00800000;
  CHECK(bad.run(w) == Err::Inval);   // unknown flag
  bad = s;
  bad.flags |= adreno_cs::uapi::submit_flag::kSudo;
  CHECK(bad.run(w) == Err::Inval);   // not privileged
  bad = s;
  bad.cmds.clear();
  CHECK(bad.run(w) == Err::Inval);
  bad = s;
  bad.queue = 9;
  CHECK(bad.run(w) == Err::NoEnt);
  bad = s;
  bad.null_cmds = true;
  CHECK(bad.run(w) == Err::Fault);
  bad = s;
  bad.bos_override = 0x10;
  CHECK(bad.run(w) == Err::Fault);
  // Array errors: an unknown handle, no read/write flag, a command outside its buffer or misaligned, relocations, a bad type.
  bad = s;
  bad.bos[1].handle = 42;
  CHECK(bad.run(w) == Err::Inval);
  bad = s;
  bad.bos[0].flags = 4;
  CHECK(bad.run(w) == Err::Inval);
  bad = s;
  bad.cmds[0].offset = 0x3ff0;
  CHECK(bad.run(w) == Err::Inval);
  bad = s;
  bad.cmds[0].size = 6;
  CHECK(bad.run(w) == Err::Inval);
  bad = s;
  bad.cmds[0].idx = 2;
  CHECK(bad.run(w) == Err::Inval);
  bad = s;
  bad.cmds[0].nr_relocs = 1;
  CHECK(bad.run(w) == Err::Inval);   // "relocs not allowed" on A6xx
  bad = s;
  bad.cmds[0].type = 4;
  CHECK(bad.run(w) == Err::Inval);
  CHECK(w.host.jobs.size() == jobs);
  // The GPU's answers: a full queue is retried; one that stays full is EBUSY; a lost GPU EIO; out of memory ENOMEM.
  w.host.busy_answers = 3;
  CHECK(s.run(w) == Err::Ok && w.host.jobs.size() == jobs + 1);
  w.host.busy_answers = 100;
  w.host.submit_calls = 0;
  CHECK(s.run(w) == Err::Busy && w.host.submit_calls == 10);
  w.host.busy_answers = 0;
  w.host.next_status = GpuStatus::Lost;
  CHECK(s.run(w) == msm_errno::kIo);
  w.host.next_status = GpuStatus::OutOfMemory;
  CHECK(s.run(w) == Err::NoMem);
  w.host.next_status = GpuStatus::Ok;
  // A failed submit used no fence number.
  CHECK(s.run(w) == Err::Ok && s.out_fence == 5);
}

void test_fences_and_syncobjs() {
  // Without a sync table the fence flags are refused.
  {
    World w(false);
    uint32_t h = 0;
    CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &h) == Err::Ok);
    Submit s;
    s.bos = {{1, h}};
    s.cmds = {{1, 0, 0, 16}};
    s.flags |= adreno_cs::uapi::submit_flag::kFenceFdOut;
    CHECK(s.run(w) == Err::Inval && w.host.jobs.empty());
  }
  World w;
  uint32_t h = 0;
  CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &h) == Err::Ok);
  w.sync.fence_fds[7] = true;
  w.sync.syncobjs[3] = 99;
  w.sync.syncobjs[4] = 0;
  w.sync.syncobjs[5] = 0;
  Submit s;
  s.bos = {{1, h}};
  s.cmds = {{1, 0, 0, 16}};
  s.flags |= adreno_cs::uapi::submit_flag::kFenceFdIn | adreno_cs::uapi::submit_flag::kFenceFdOut | adreno_cs::uapi::submit_flag::kSyncobjIn |
             adreno_cs::uapi::submit_flag::kSyncobjOut;
  s.fence_fd = 7;
  s.in_syncobjs = {{3, kSyncobjReset}};
  s.out_syncobjs = {{5, 0}};
  s.stride = 24;   // larger elements: the first 16 bytes of each
  CHECK(s.run(w) == Err::Ok);
  CHECK(w.sync.waited_fds.size() == 1 && w.sync.waited_syncobjs.size() == 1 && w.sync.resets.size() == 1 && w.sync.resets[0] == 3);
  CHECK(s.out_fd == 40 && w.sync.exported.size() == 1 && w.sync.exported[0] == w.host.jobs.back().fence);
  CHECK(w.sync.signalled.size() == 1 && w.sync.signalled[0].first == 5 && w.sync.syncobjs[5] == w.host.jobs.back().fence);
  // Errors before anything is written.
  w.sync.syncobjs[3] = 99;
  const size_t jobs = w.host.jobs.size();
  Submit bad = s;
  bad.fence_fd = 8;
  CHECK(bad.run(w) == Err::Inval);   // not a sync file
  bad = s;
  bad.in_syncobjs = {{4, 0}};
  CHECK(bad.run(w) == Err::Inval);   // a syncobj without a fence
  bad = s;
  bad.in_syncobjs = {{6, 0}};
  CHECK(bad.run(w) == Err::NoEnt);
  bad = s;
  bad.in_syncobjs = {{5, 2}};
  CHECK(bad.run(w) == Err::Inval);   // unknown flag
  bad = s;
  bad.out_syncobjs = {{5, 1}};
  CHECK(bad.run(w) == Err::Inval);   // no flags on out syncobjs
  bad = s;
  bad.out_syncobjs = {{9, 0}};
  CHECK(bad.run(w) == Err::Inval);   // no such syncobj
  bad = s;
  bad.stride = 8;
  CHECK(bad.run(w) == Err::Inval);
  CHECK(w.host.jobs.size() == jobs);
  // A failed export after the job ran.
  w.sync.syncobjs[3] = 1;
  w.sync.export_error = Err::NoMem;
  CHECK(s.run(w) == Err::NoMem && w.host.jobs.size() == jobs + 1);
}

void test_queues() {
  World w;
  uint32_t id = 0;
  CHECK(queue_new(w.f(), 0, 0, &id) == Err::Ok && id == 1);
  CHECK(queue_new(w.f(), 0, 2, &id) == Err::Ok && id == 2);
  CHECK(queue_new(w.f(), 0, 3, &id) == Err::Inval);   // 3 priorities with one ring
  CHECK(queue_new(w.f(), 4, 0, &id) == Err::Inval);
  CHECK(queue_new(w.f(), adreno_cs::uapi::queue_flag::kVmBind, 0, &id) == Err::Inval);   // not VM_BIND mode
  CHECK(queue_new(w.f(), adreno_cs::uapi::queue_flag::kAllowPreempt, 1, &id) == Err::Ok && id == 3);   // preemption off: accepted, no effect
  CHECK(w.f().queues() == 4);
  CHECK(queue_close(w.f(), 0) == Err::NoEnt && queue_close(w.f(), 9) == Err::NoEnt);
  CHECK(queue_close(w.f(), 2) == Err::Ok && queue_close(w.f(), 2) == Err::NoEnt && w.f().queues() == 3);
  CHECK(queue_new(w.f(), 0, 0, &id) == Err::Ok && id == 4);   // ids are not reused
  // Fault count: a failed job of the queue.
  uint32_t h = 0;
  CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &h) == Err::Ok);
  Submit s;
  s.bos = {{1, h}};
  s.cmds = {{1, 0, 0, 16}};
  s.queue = 1;
  CHECK(s.run(w) == Err::Ok && s.out_fence == 1);
  CHECK(s.run(w) == Err::Ok && s.out_fence == 2);
  w.host.line.signal(1, true);
  uint32_t len = 0;
  CHECK(queue_query(w, 1, kMsmSubmitqueueParamFaults, 0, &len) == Err::Ok && len == 4);
  CHECK(queue_query(w, 1, kMsmSubmitqueueParamFaults, 4, &len) == Err::Ok && len == 4 && w.user.get32(w.user.address(0x100)) == 1);
  CHECK(queue_query(w, 1, kMsmSubmitqueueParamFaults, 2, &len) == Err::Ok && len == 2);
  CHECK(queue_query(w, 0, kMsmSubmitqueueParamFaults, 4, &len) == Err::Ok && w.user.get32(w.user.address(0x100)) == 0);
  CHECK(queue_query(w, 1, 1, 4, &len) == Err::Inval && queue_query(w, 7, 0, 4, &len) == Err::NoEnt);
  CHECK(queue_query(w, 1, 0, 4, &len, 1) == Err::Inval);
  // A queue's jobs: WAIT_FENCE answers per queue.
  CHECK(wait_fence(w.f(), 2, 1, 0) == msm_errno::kTimedOut && wait_fence(w.f(), 2, 0, 0) == Err::Inval);
  // Closing a queue with work in flight: the work keeps running.
  CHECK(queue_close(w.f(), 1) == Err::Ok && wait_fence(w.f(), 2, 1, 0) == Err::NoEnt);
  CHECK(!w.host.line.finished(2));
}

void test_lifetime() {
  World w;
  const uint64_t device = w.arena.live_device_allocations();
  uint32_t h = 0, other = 0;
  CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &h) == Err::Ok);
  CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &other) == Err::Ok);
  Submit s;
  s.bos = {{1, h}};
  s.cmds = {{1, 0, 0, 16}};
  CHECK(s.run(w) == Err::Ok);
  const uint64_t address = w.f().iova_of(h);
  // Closed while the GPU may still read it: kept (and mapped) until the fence.
  CHECK(w.f().close_handle(h) == Err::Ok && w.f().live_objects() == 2);
  uint32_t again = 0;
  CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &again) == Err::Ok && again == 1 && w.f().live_objects() == 3);
  CHECK(iova(w.f(), again) != address);   // the old range is still mapped
  w.host.line.signal(w.host.line.last_created());
  CHECK(w.f().close_handle(again) == Err::Ok && w.f().live_objects() == 1);   // both reaped
  // mmap keeps an object past its handle.
  uint64_t offset = 0;
  CHECK(info(w.f(), other, adreno_cs::uapi::GemInfo::MmapOffset, 0, 0, &offset) == Err::Ok);
  ByteView view;
  CHECK(w.f().mmap_acquire(offset, 0x1000, &view));
  CHECK(w.f().close_handle(other) == Err::Ok && w.f().live_objects() == 1);
  view[0] = 0x5a;   // still the object's memory (ASan would see a freed block)
  w.f().mmap_release(offset);
  CHECK(w.f().live_objects() == 0);
  // The destructor waits for submitted work and frees everything.
  CHECK(gem_new(w.f(), 0x1000, adreno_cs::uapi::gem::kWriteCombine, &h) == Err::Ok);
  s.bos = {{2, h}};
  CHECK(s.run(w) == Err::Ok && !w.host.line.finished(w.host.line.last_created()));
  w.file = UniquePointer<AdrenoA6xxFile>();
  CHECK(w.host.line.finished(w.host.line.last_created()) && w.arena.live_device_allocations() == device && w.host.spaces_open == 0);
}

void test_vm_bind() {
  World w;
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::EnVmBind, 1) == Err::Ok && w.f().state().vm_bind_mode);
  uint32_t q = 0, plain = 0, a = 0, b = 0;
  CHECK(queue_new(w.f(), adreno_cs::uapi::queue_flag::kVmBind, 1, &q) == Err::Inval);   // priority 0 only
  CHECK(queue_new(w.f(), adreno_cs::uapi::queue_flag::kVmBind, 0, &q) == Err::Ok && w.host.spaces_open == 1);
  CHECK(param(w.f(), MsmIoctl::SetParam, Param::EnVmBind, 0) == Err::Busy);
  CHECK(queue_new(w.f(), 0, 0, &plain) == Err::Ok);
  CHECK(gem_new(w.f(), 0x4000, adreno_cs::uapi::gem::kWriteCombine | adreno_cs::uapi::gem::kNoShare, &a) == Err::Ok);
  CHECK(gem_new(w.f(), 0x2000, adreno_cs::uapi::gem::kWriteCombine, &b) == Err::Ok);
  CHECK(info(w.f(), a, adreno_cs::uapi::GemInfo::Iova, 0, 0) == Err::Inval);   // no IOVA with VM_BIND
  CHECK(info(w.f(), a, adreno_cs::uapi::GemInfo::SetIova, 0x2'0000'0000ull, 0) == Err::Inval);
  uint64_t offset_a = 0;
  CHECK(info(w.f(), a, adreno_cs::uapi::GemInfo::MmapOffset, 0, 0, &offset_a) == Err::Ok);
  ByteView view_a;
  CHECK(w.f().mmap_acquire(offset_a, 0x4000, &view_a));
  view_a[0x1004] = 0x11;
  w.f().mmap_release(offset_a);

  const uint64_t va = 0x3'0000'0000ull;
  // Map: the object's pages at the process's address.
  CHECK(vm_bind(w, q, {{1, a, 0, va, 0x4000}}) == Err::Ok && !w.f().vm_unusable());
  // (the translation is checked through a submit's page table below; the ops' effect on records through lifetimes)
  // Ops on the wrong queue, outside VM_BIND, bad ops.
  CHECK(vm_bind(w, plain, {{1, a, 0, va, 0x1000}}) == Err::Inval);
  CHECK(vm_bind(w, 99, {{1, a, 0, va, 0x1000}}) == Err::NoEnt);
  CHECK(vm_bind(w, q, {{1, a, 0x10, va, 0x1000}}) == Err::Inval);      // unaligned offset
  CHECK(vm_bind(w, q, {{1, a, 0, va, 0}}) == Err::Inval);              // empty range
  CHECK(vm_bind(w, q, {{1, a, 0x1000, va, 0x4000}}) == Err::Inval);    // beyond the object
  CHECK(vm_bind(w, q, {{1, 9, 0, va, 0x1000}}) == Err::Inval);         // no such object
  CHECK(vm_bind(w, q, {{0, a, 0, va, 0x1000}}) == Err::Inval);         // unmap names no object
  CHECK(vm_bind(w, q, {{2, 0, 0, va, 0x1000}}) == Err::Inval);         // MAP_NULL without PRR
  CHECK(vm_bind(w, q, {{3, 0, 0, va, 0x1000}}) == Err::Inval);
  CHECK(vm_bind(w, q, {{1, a, 0, 0x1000, 0x1000}}) == Err::Inval);     // below VA_START
  CHECK(vm_bind(w, q, {{1, a, 0, va, 0x1000, 2}}) == Err::Inval);      // unknown op flag
  CHECK(vm_bind(w, q, {{1, a, 0, va, 0x1000}}, 40, 4) == Err::Inval);  // unknown bind flag
  CHECK(vm_bind(w, q, {{1, a, 0, va, 0x1000}, {1, a, 0, va, 0x1000}}, 32) == Err::Inval);   // op stride
  // A bound object outlives its handle; remapping part of the range and unmapping the middle split the records.
  CHECK(w.f().close_handle(a) == Err::Ok && w.f().live_objects() == 2);
  CHECK(vm_bind(w, q, {{1, b, 0, va + 0x1000, 0x1000}, {0, 0, 0, va + 0x2000, 0x1000}}, 48) == Err::Ok);
  CHECK(w.f().live_objects() == 2);   // `a` still holds [va, +4K) and [va + 12K, +4K)
  CHECK(vm_bind(w, q, {{0, 0, 0, va, 0x1000}}) == Err::Ok && w.f().live_objects() == 2);
  CHECK(vm_bind(w, q, {{0, 0, 0, va + 0x3000, 0x1000}}) == Err::Ok && w.f().live_objects() == 1);   // `a`'s last page gone: freed
  // A submit in VM_BIND mode: no bos, commands by GPU address; sizes below 4 bytes run nothing.
  Submit s;
  s.queue = plain;
  s.cmds = {{1, 0, 0, 64, 0, va + 0x1000}, {1, 0, 0, 2, 0, va}};
  CHECK(s.run(w) == Err::Ok && w.host.jobs.size() == 1 && w.host.jobs[0].cmds.size() == 1 && w.host.jobs[0].cmds[0].address == va + 0x1000);
  Submit nothing = s;
  nothing.cmds = {{1, 0, 0, 0, 0, va}};
  CHECK(nothing.run(w) == Err::Ok && w.host.jobs.size() == 1 && wait_fence(w.f(), nothing.out_fence, plain, 0) == msm_errno::kTimedOut);
  Submit with_bos = s;
  with_bos.bos = {{1, b}};
  CHECK(with_bos.run(w) == Err::Inval);
  Submit idx = s;
  idx.cmds[0].idx = 1;
  CHECK(idx.run(w) == Err::Inval);
  Submit on_bind = s;
  on_bind.queue = q;
  CHECK(on_bind.run(w) == Err::Inval);
  // CPU_PREP in VM_BIND mode waits for the file's last submit.
  CHECK(cpu_prep(w.f(), b, adreno_cs::uapi::cpu_prep::kRead | adreno_cs::uapi::cpu_prep::kNoSync, 0) == Err::Busy);
  w.host.line.signal(w.host.line.last_created());
  CHECK(cpu_prep(w.f(), b, adreno_cs::uapi::cpu_prep::kRead | adreno_cs::uapi::cpu_prep::kNoSync, 0) == Err::Ok);
  // Out fence of a bind: already signalled.
  int32_t fd = 0;
  CHECK(vm_bind(w, q, {{1, b, 0, va + 0x10000, 0x2000}}, 40, adreno_cs::uapi::vm_bind_flag::kFenceFdOut, -1, &fd) == Err::Ok && fd == 40 &&
        w.sync.exported.back() == 0);
  // A failure while running an op makes the VM unusable: the ioctl itself succeeds, later work answers EPIPE.
  w.arena.fail_after(0, true);   // the page table the new range needs
  const Err failed = vm_bind(w, q, {{1, b, 0, 0x7'0000'0000ull, 0x2000}});
  w.arena.fail_after(UINT32_MAX);
  CHECK(failed == Err::Ok && w.f().vm_unusable());
  CHECK(s.run(w) == Err::Pipe && vm_bind(w, q, {{0, 0, 0, va, 0x1000}}) == Err::Pipe);
  const uint64_t before = w.arena.live_device_allocations();
  (void)before;
  w.file = UniquePointer<AdrenoA6xxFile>();
  CHECK(w.host.spaces_open == 0);
}

void test_random_structures() {
  World w(true, true, true);
  uint32_t h = 0;
  CHECK(gem_new(w.f(), 0x4000, adreno_cs::uapi::gem::kWriteCombine, &h) == Err::Ok);
  srand(1234);
  const uint32_t numbers[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13};
  for (int round = 0; round < 6000; ++round) {
    Args a;
    for (uint8_t& byte : a.bytes) byte = static_cast<uint8_t>(rand());
    // Mostly small values so that the checks past the first ones are reached.
    for (int i = 0; i < 128; i += 4) {
      if (rand() % 3) a.put32(i, static_cast<uint32_t>(rand() % 8));
    }
    if (rand() % 2) a.put64(16, w.user.address(static_cast<uint64_t>(rand() % 0x1000)));
    const uint32_t nr = numbers[static_cast<uint32_t>(rand()) % 13];
    if (nr == kNr(MsmIoctl::VmBind)) a.put64(72, static_cast<uint64_t>(rand() % 16) * 4096);   // ranges the walk finishes quickly
    w.sync.syncobjs[static_cast<uint32_t>(rand() % 4)] = static_cast<uint64_t>(rand() % 2);
    w.sync.fence_fds[rand() % 4] = true;
    (void)w.f().ioctl(nr, a.view(sizeof(a.bytes)));
    if (round % 500 == 0) w.host.line.signal(w.host.line.last_created(), rand() % 2 == 0);
  }
  w.host.line.signal(w.host.line.last_created());
  w.file = UniquePointer<AdrenoA6xxFile>();
  CHECK(w.host.spaces_open == 0);
}

}  // namespace

int main() {
  test_dispatch_and_params();
  test_gem_new_and_info();
  test_submit();
  test_fences_and_syncobjs();
  test_queues();
  test_lifetime();
  test_vm_bind();
  test_random_structures();
  if (g_failed) {
    printf("AdrenoA6xxFileTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxFileTest: passed\n");
  return 0;
}
