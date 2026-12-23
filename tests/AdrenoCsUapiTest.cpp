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

// Host test of the msm render-node interface checks (AdrenoCsUapi) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 17: structure sizes
// and field order (records built byte by byte as user space lays them out), every parameter, set-param rules, GEM flags and GEM_INFO,
// CPU_PREP/MADVISE, submit header, bo, command and relocation checks (VM_BIND and classic mode, A5xx relocations, A6xx refusal), wait-fence,
// submit queues and priorities, VM_BIND operation validation and execution on a real address space (multi-run objects, rollback on failure),
// and performance-counter configuration (E2BIG with available counts, streaming limits). Every parser gets truncation at every length and
// random bit flips (it must refuse or decode without reading outside the view).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using namespace hardware::adreno_cs::uapi;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Bytes {
  std::vector<uint8_t> b;
  Bytes& u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return *this;
  }
  Bytes& u64(uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return *this;
  }
  Bytes& raw(const char* s, size_t n) {
    for (size_t i = 0; i < n; ++i) b.push_back(static_cast<uint8_t>(s[i]));
    return *this;
  }
  ConstByteView view() const { return ConstByteView(b.data(), b.size()); }
  ConstByteView first(size_t n) const { return ConstByteView(b.data(), n); }
};

struct Source final : IParamSource {
  bool powered = true;
  bool read_always_on(uint64_t* v) override {
    *v = 0x1234'5678'9abcull;
    return powered;
  }
  uint64_t global_faults() override { return 4; }
  uint64_t suspends() override { return 9; }
};

void test_params() {
  const Bytes raw = Bytes().u32(0x10).u32(0x03).u64(0x55).u32(7).u32(0);
  CHECK(raw.b.size() == kParamBytes);
  const auto p = parse_param(raw.view());
  CHECK(p.has_value() && p->pipe == 0x10 && p->param == 3 && p->value == 0x55 && p->len == 7);
  for (size_t n = 0; n < kParamBytes; ++n) CHECK(!parse_param(raw.first(n)).has_value());

  DeviceInfo dev;
  dev.gpu_id = 0;
  dev.chip_id = 0x43050a01;
  dev.speed_bin = 2;
  dev.gmem_bytes = 3 << 20;
  dev.rings = 4;
  dev.has_prr = true;
  dev.aqe = false;
  FileState file;
  file.per_process_vm = true;
  file.va_start = 4ull << 30;
  file.va_size = 1ull << 40;
  file.vm_faults = 2;
  Source src;
  uint64_t v = 0;
  ParamArgs a;
  a.pipe = kPipe3d0;
  auto get = [&](Param param) {
    a.param = static_cast<uint32_t>(param);
    v = 0xDEAD;
    return get_param(a, dev, file, src, &v);
  };
  CHECK(get(Param::ChipId) == Err::Ok && v == (0x43050a01ull | 2ull << 32));
  dev.gpu_id = 630;
  CHECK(get(Param::ChipId) == Err::Ok && v == 0x43050a01ull);
  CHECK(get(Param::GpuId) == Err::Ok && v == 630);
  CHECK(get(Param::GmemSize) == Err::Ok && v == 3u << 20);
  CHECK(get(Param::Priorities) == Err::Ok && v == 12);
  CHECK(get(Param::PpPgtable) == Err::Ok && v == 0);
  CHECK(get(Param::Faults) == Err::Ok && v == 6);
  CHECK(get(Param::Suspends) == Err::Ok && v == 9);
  CHECK(get(Param::Timestamp) == Err::Ok && v == 0x1234'5678'9abcull);
  src.powered = false;
  CHECK(get(Param::Timestamp) == Err::Inval);
  CHECK(get(Param::VaStart) == Err::Ok && v == 4ull << 30 && get(Param::VaSize) == Err::Ok && v == 1ull << 40);
  CHECK(get(Param::HasPrr) == Err::Ok && v == 1 && get(Param::Aqe) == Err::Ok && v == 0);
  for (Param wo : {Param::Sysprof, Param::Comm, Param::Cmdline, Param::EnVmBind}) CHECK(get(wo) == Err::Inval);
  a.param = 0x18;
  CHECK(get_param(a, dev, file, src, &v) == Err::Inval);
  a.param = 0;
  CHECK(get_param(a, dev, file, src, &v) == Err::Inval);
  file.per_process_vm = false;
  CHECK(get(Param::VaStart) == Err::Inval);
  a.pipe = 0x11;
  CHECK(get(Param::GpuId) == Err::Inval);
  a.pipe = kPipe3d0;
  // SET_PARAM.
  SetAction act;
  a.param = static_cast<uint32_t>(Param::Sysprof);
  a.value = 1;
  CHECK(set_param(a, file, &act) == Err::Perm);
  file.perfmon_capable = true;
  CHECK(set_param(a, file, &act) == Err::Ok && act == SetAction::Sysprof && file.sysprof == 1);
  a.value = 3;
  CHECK(set_param(a, file, &act) == Err::Inval && file.sysprof == 1);
  a.param = static_cast<uint32_t>(Param::EnVmBind);
  a.value = 1;
  file.vm_exists = true;
  CHECK(set_param(a, file, &act) == Err::Busy && !file.vm_bind_mode);
  file.vm_exists = false;
  CHECK(set_param(a, file, &act) == Err::Ok && file.vm_bind_mode && act == SetAction::EnableVmBind);
  a.value = 2;
  CHECK(set_param(a, file, &act) == Err::Inval);
  a.param = static_cast<uint32_t>(Param::Comm);
  a.value = 0x1000;
  a.len = 5;
  CHECK(set_param(a, file, &act) == Err::Ok && act == SetAction::Comm);
  a.value = 0;
  CHECK(set_param(a, file, &act) == Err::Fault);
  a.param = static_cast<uint32_t>(Param::GpuId);
  CHECK(set_param(a, file, &act) == Err::Inval && act == SetAction::None);
  CHECK(std::string(err_name(Err::TooBig)) == "E2BIG");
}

void test_gem() {
  GemNew g;
  CHECK(validate_gem_new(5000, gem::kWriteCombine | gem::kGpuReadOnly, false, &g) == Err::Ok && g.bytes == 8192 && g.gpu_read_only &&
        g.cache == CacheMode::WriteCombine && g.map_flags() == kMapReadOnly);
  CHECK(validate_gem_new(4096, gem::kUncached, false, &g) == Err::Ok && g.cache == CacheMode::WriteCombine);
  CHECK(validate_gem_new(4096, gem::kCached | gem::kScanout | gem::kNoShare, false, &g) == Err::Ok && g.cache == CacheMode::Cached && g.scanout && g.no_share);
  CHECK(validate_gem_new(4096, gem::kCachedCoherent, false, &g) == Err::Inval);
  CHECK(validate_gem_new(4096, gem::kCachedCoherent, true, &g) == Err::Ok && g.map_flags() == kMapCachedCoherent);
  CHECK(validate_gem_new(0, gem::kCached, false, &g) == Err::Inval);
  CHECK(validate_gem_new(~0ull, gem::kCached, false, &g) == Err::Inval);
  CHECK(validate_gem_new(4096, 0, false, &g) == Err::Inval);                                    // no cache mode
  CHECK(validate_gem_new(4096, gem::kCached | gem::kWriteCombine, false, &g) == Err::Inval);     // two
  CHECK(validate_gem_new(4096, gem::kCached | gem::kPrivileged, false, &g) == Err::Inval);       // kernel-internal
  CHECK(validate_gem_new(4096, gem::kCached | gem::kStolen, false, &g) == Err::Inval);
  CHECK(validate_gem_new(4096, gem::kCached | 0x8, false, &g) == Err::Inval);
  // GEM_INFO.
  const Bytes raw = Bytes().u32(3).u32(4).u64(0x1'0000'0000ull).u32(0).u32(0);
  const auto info = parse_gem_info(raw.view());
  CHECK(info.has_value() && info->handle == 3 && info->info == 4 && info->value == 0x1'0000'0000ull);
  for (size_t n = 0; n < 24; ++n) CHECK(!parse_gem_info(raw.first(n)).has_value());
  FileState file;
  file.per_process_vm = true;
  file.va_start = 4ull << 30;
  file.va_size = 4ull << 30;
  GemInfoArgs a;
  a.info = 4;
  a.value = 5ull << 30;
  CHECK(validate_gem_info(a, file, 8192) == Err::Ok);
  a.value = (8ull << 30) - 4096;
  CHECK(validate_gem_info(a, file, 4096) == Err::Ok && validate_gem_info(a, file, 8192) == Err::Inval);
  a.value = (5ull << 30) + 2048;
  CHECK(validate_gem_info(a, file, 4096) == Err::Inval);
  a.value = 3ull << 30;
  CHECK(validate_gem_info(a, file, 4096) == Err::Inval);
  file.vm_bind_mode = true;
  a.value = 5ull << 30;
  CHECK(validate_gem_info(a, file, 4096) == Err::Inval);
  a.info = 1;
  CHECK(validate_gem_info(a, file, 4096) == Err::Inval);
  file.vm_bind_mode = false;
  CHECK(validate_gem_info(a, file, 4096) == Err::Ok);
  a.info = 2;
  a.len = 31;
  a.value = 0x1000;
  CHECK(validate_gem_info(a, file, 4096) == Err::Ok);
  a.len = 32;
  CHECK(validate_gem_info(a, file, 4096) == Err::Inval);
  a.info = 6;
  a.len = 128;
  CHECK(validate_gem_info(a, file, 4096) == Err::Ok);
  a.len = 129;
  CHECK(validate_gem_info(a, file, 4096) == Err::Inval);
  a.len = 4;
  a.value = 0;
  CHECK(validate_gem_info(a, file, 4096) == Err::Fault);
  for (uint32_t op : {0u, 3u, 5u, 7u}) {
    a.info = op;
    a.len = 0;
    CHECK(validate_gem_info(a, file, 4096) == Err::Ok);
  }
  a.info = 8;
  CHECK(validate_gem_info(a, file, 4096) == Err::Inval);
  CHECK(validate_cpu_prep(cpu_prep::kRead | cpu_prep::kNoSync) == Err::Ok && validate_cpu_prep(cpu_prep::kNoSync) == Err::Inval &&
        validate_cpu_prep(cpu_prep::kWrite | 0x10) == Err::Inval && validate_cpu_prep(cpu_prep::kWrite | cpu_prep::kBoost) == Err::Ok);
  CHECK(validate_madvise(0) == Err::Ok && validate_madvise(1) == Err::Ok && validate_madvise(2) == Err::Inval);
}

Bytes submit_bytes(uint32_t flags, uint32_t nr_bos, uint32_t nr_cmds) {
  return Bytes().u32(flags).u32(77).u32(nr_bos).u32(nr_cmds).u64(nr_bos ? 0x1000 : 0).u64(0x2000).u32(static_cast<uint32_t>(-1)).u32(3).u64(0x3000)
      .u64(0x4000).u32(1).u32(2).u32(16).u32(0);
}

void test_submit() {
  const Bytes raw = submit_bytes(kPipe3d0 | submit_flag::kSyncobjIn, 2, 1);
  CHECK(raw.b.size() == kSubmitBytes);
  const auto s = parse_submit(raw.view());
  CHECK(s.has_value() && s->flags == (kPipe3d0 | submit_flag::kSyncobjIn) && s->fence == 77 && s->nr_bos == 2 && s->nr_cmds == 1 && s->bos == 0x1000 &&
        s->cmds == 0x2000 && s->fence_fd == -1 && s->queue_id == 3 && s->in_syncobjs == 0x3000 && s->out_syncobjs == 0x4000 && s->nr_in_syncobjs == 1 &&
        s->nr_out_syncobjs == 2 && s->syncobj_stride == 16);
  for (size_t n = 0; n < kSubmitBytes; ++n) CHECK(!parse_submit(raw.first(n)).has_value());
  SubmitContext c;
  CHECK(validate_submit(*s, c) == Err::Ok);
  SubmitArgs a = *s;
  a.flags = 0x11;
  CHECK(validate_submit(a, c) == Err::Inval);
  a.flags = kPipe3d0 | 0x00010000;
  CHECK(validate_submit(a, c) == Err::Inval);
  a.flags = kPipe3d0 | submit_flag::kSudo;
  CHECK(validate_submit(a, c) == Err::Inval);
  c.privileged = true;
  CHECK(validate_submit(a, c) == Err::Ok);
  a.flags = kPipe3d0;
  a.nr_cmds = 0;
  CHECK(validate_submit(a, c) == Err::Inval);
  a.nr_cmds = 1;
  c.vm_bind_mode = true;
  CHECK(validate_submit(a, c) == Err::Inval);
  a.nr_bos = 0;
  CHECK(validate_submit(a, c) == Err::Ok);
  // FENCE_SN_IN must be newer than the queue's last fence (wrapping).
  a.flags = kPipe3d0 | submit_flag::kFenceSnIn;
  c.any_fence = true;
  c.last_fence = 77;
  CHECK(validate_submit(a, c) == Err::Inval);
  c.last_fence = 76;
  CHECK(validate_submit(a, c) == Err::Ok);
  c.last_fence = 0xFFFFFFF0u;
  CHECK(validate_submit(a, c) == Err::Ok);
  // Syncobj stride and pointers.
  a.flags = kPipe3d0 | submit_flag::kSyncobjOut;
  a.syncobj_stride = 8;
  CHECK(validate_submit(a, c) == Err::Inval);
  a.syncobj_stride = 24;
  a.out_syncobjs = 0;
  CHECK(validate_submit(a, c) == Err::Fault);

  // Bos.
  const Bytes bos = Bytes().u32(bo_flag::kRead | bo_flag::kDump).u32(5).u64(0).u32(bo_flag::kWrite).u32(6).u64(0x10);
  SubmitBo out[2];
  CHECK(parse_submit_bos(bos.view(), 2, ArrayView<SubmitBo>(out, 2)) == Err::Ok && out[0].handle == 5 && out[1].flags == bo_flag::kWrite);
  CHECK(parse_submit_bos(bos.first(31), 2, ArrayView<SubmitBo>(out, 2)) == Err::Fault);
  CHECK(parse_submit_bos(bos.view(), 3, ArrayView<SubmitBo>(out, 2)) == Err::Inval);
  const Bytes nobits = Bytes().u32(bo_flag::kDump).u32(5).u64(0);
  CHECK(parse_submit_bos(nobits.view(), 1, ArrayView<SubmitBo>(out, 2)) == Err::Inval);
  const Bytes unknown = Bytes().u32(bo_flag::kRead | 0x10).u32(5).u64(0);
  CHECK(parse_submit_bos(unknown.view(), 1, ArrayView<SubmitBo>(out, 2)) == Err::Inval);

  // Commands.
  const Bytes cmds = Bytes().u32(1).u32(1).u32(0x100).u32(64).u32(0).u32(0).u64(0).u32(3).u32(0).u32(0).u32(16).u32(0).u32(2).u64(0x9000);
  RawSubmitCmd rc[2];
  CHECK(parse_submit_cmds(cmds.view(), 2, ArrayView<RawSubmitCmd>(rc, 2)) == Err::Ok && rc[0].submit_idx == 1 && rc[0].submit_offset == 0x100 &&
        rc[0].size == 64 && rc[1].type == 3 && rc[1].nr_relocs == 2 && rc[1].relocs_or_iova == 0x9000);
  for (size_t n = 0; n < 64; ++n) CHECK(parse_submit_cmds(cmds.first(n), 2, ArrayView<RawSubmitCmd>(rc, 2)) == Err::Fault);
  const Bytes badtype = Bytes().u32(4).u32(0).u32(0).u32(4).u32(0).u32(0).u64(0);
  CHECK(parse_submit_cmds(badtype.view(), 1, ArrayView<RawSubmitCmd>(rc, 2)) == Err::Inval);
  const ResolvedBo resolved[2] = {{0x1'0000'0000ull, 0x1000}, {0x2'0000'0000ull, 0x200}};
  SubmitCmd sc[2];
  uint32_t count = 0;
  CHECK(resolve_submit_cmds(ArrayView<const RawSubmitCmd>(rc, 2), ArrayView<const ResolvedBo>(resolved, 2), Generation::A5xx, false,
                            ArrayView<SubmitCmd>(sc, 2), &count) == Err::Ok &&
        count == 2 && sc[0].address == 0x2'0000'0100ull && sc[0].dwords == 16 && sc[0].type == CmdType::Buffer && sc[1].type == CmdType::ContextRestore);
  // A6xx: relocations refused.
  CHECK(resolve_submit_cmds(ArrayView<const RawSubmitCmd>(rc, 2), ArrayView<const ResolvedBo>(resolved, 2), Generation::A6xx, false,
                            ArrayView<SubmitCmd>(sc, 2), &count) == Err::Inval && count == 0);
  RawSubmitCmd bad = rc[0];
  bad.size = 0x101;   // past the buffer (and not a multiple of 4)
  auto resolve1 = [&](const RawSubmitCmd& one, bool vm_bind) {
    return resolve_submit_cmds(ArrayView<const RawSubmitCmd>(&one, 1), ArrayView<const ResolvedBo>(resolved, 2), Generation::A6xx, vm_bind,
                               ArrayView<SubmitCmd>(sc, 2), &count);
  };
  CHECK(resolve1(bad, false) == Err::Inval);
  bad.size = 0x104;
  CHECK(resolve1(bad, false) == Err::Inval);
  bad.size = 0x100;
  CHECK(resolve1(bad, false) == Err::Ok);
  bad.submit_idx = 2;
  CHECK(resolve1(bad, false) == Err::Inval);
  bad = rc[0];
  bad.size = 0;
  CHECK(resolve1(bad, false) == Err::Inval);
  // VM_BIND: the address is the command's, unchecked; indices must be 0.
  RawSubmitCmd vb{1, 0, 0, 4096, 0, 0, 0x7'0000'0000ull};
  CHECK(resolve1(vb, true) == Err::Ok && count == 1 && sc[0].address == 0x7'0000'0000ull && sc[0].dwords == 1024);
  vb.size = 2;
  CHECK(resolve1(vb, true) == Err::Ok && count == 0);
  vb.submit_offset = 4;
  CHECK(resolve1(vb, true) == Err::Inval);

  // Relocations (A5xx): value = ((iova + offset) << shift | or), >> for negative shifts.
  const Bytes relocs = Bytes().u32(0).u32(0x3).u32(0).u32(0).u64(0x10).u32(8).u32(0).u32(static_cast<uint32_t>(-32)).u32(1).u64(0);
  Reloc r[2];
  CHECK(parse_relocs(relocs.view(), 2, ArrayView<Reloc>(r, 2)) == Err::Ok && r[1].shift == -32 && r[0].reloc_offset == 0x10);
  CHECK(parse_relocs(relocs.first(47), 2, ArrayView<Reloc>(r, 2)) == Err::Fault);
  uint8_t buf[16] = {};
  CHECK(apply_relocs(ByteView(buf, 16), ArrayView<const Reloc>(r, 2), ArrayView<const ResolvedBo>(resolved, 2), Generation::A5xx) == Err::Ok);
  uint32_t w0, w2;
  memcpy(&w0, buf, 4);
  memcpy(&w2, buf + 8, 4);
  CHECK(w0 == 0x13 && w2 == 2);
  // Unsorted, unaligned, outside, bad index, A6xx: buffer untouched.
  uint8_t clean[16] = {};
  Reloc unsorted[2] = {r[1], r[0]};
  CHECK(apply_relocs(ByteView(clean, 16), ArrayView<const Reloc>(unsorted, 2), ArrayView<const ResolvedBo>(resolved, 2), Generation::A5xx) == Err::Inval);
  Reloc odd = r[0];
  odd.submit_offset = 2;
  CHECK(apply_relocs(ByteView(clean, 16), ArrayView<const Reloc>(&odd, 1), ArrayView<const ResolvedBo>(resolved, 2), Generation::A5xx) == Err::Inval);
  odd.submit_offset = 16;
  CHECK(apply_relocs(ByteView(clean, 16), ArrayView<const Reloc>(&odd, 1), ArrayView<const ResolvedBo>(resolved, 2), Generation::A5xx) == Err::Inval);
  odd = r[0];
  odd.reloc_idx = 2;
  CHECK(apply_relocs(ByteView(clean, 16), ArrayView<const Reloc>(&odd, 1), ArrayView<const ResolvedBo>(resolved, 2), Generation::A5xx) == Err::Inval);
  odd = r[0];
  odd.shift = 64;
  CHECK(apply_relocs(ByteView(clean, 16), ArrayView<const Reloc>(&odd, 1), ArrayView<const ResolvedBo>(resolved, 2), Generation::A5xx) == Err::Inval);
  CHECK(apply_relocs(ByteView(clean, 16), ArrayView<const Reloc>(r, 1), ArrayView<const ResolvedBo>(resolved, 2), Generation::A6xx) == Err::Inval);
  bool untouched = true;
  for (uint8_t b : clean) untouched &= b == 0;
  CHECK(untouched);
  // WAIT_FENCE.
  CHECK(validate_wait_fence(5, 0, 5) == Err::Ok && validate_wait_fence(6, 0, 5) == Err::Inval && validate_wait_fence(1, 1, 5) == Err::Ok &&
        validate_wait_fence(1, 2, 5) == Err::Inval && validate_wait_fence(0xFFFFFFFFu, 0, 3) == Err::Ok);
}

void test_queues() {
  QueueConfig q;
  CHECK(validate_submitqueue(0, 7, 4, false, false, &q) == Err::Ok && q.ring == 2 && q.sched_priority == 1 && !q.vm_bind && !q.allow_preempt);
  CHECK(validate_submitqueue(queue_flag::kAllowPreempt, 0, 4, false, false, &q) == Err::Ok && q.allow_preempt);
  CHECK(validate_submitqueue(queue_flag::kAllowPreempt, 0, 1, false, false, &q) == Err::Inval);
  CHECK(validate_submitqueue(queue_flag::kAllowPreempt, 0, 1, false, true, &q) == Err::Ok && !q.allow_preempt);
  CHECK(validate_submitqueue(queue_flag::kVmBind, 0, 4, true, false, &q) == Err::Ok && q.vm_bind);
  CHECK(validate_submitqueue(queue_flag::kVmBind, 1, 4, true, false, &q) == Err::Inval);
  CHECK(validate_submitqueue(queue_flag::kVmBind, 0, 4, false, false, &q) == Err::Inval);
  CHECK(validate_submitqueue(0, 12, 4, false, false, &q) == Err::Inval);
  CHECK(validate_submitqueue(4, 0, 4, false, false, &q) == Err::Inval);
}

// An object table: handle 1 is 64 KiB in two physical runs; handle 2 is 8 KiB read-only; handle 3 has a run of 0 bytes (broken).
struct Objects final : IGemObjects {
  bool lookup(uint32_t handle, uint64_t* bytes, uint32_t* flags) override {
    if (handle == 1) return (*bytes = 64 * 1024, *flags = 0, true);
    if (handle == 2) return (*bytes = 8192, *flags = kMapReadOnly, true);
    if (handle == 3) return (*bytes = 8192, *flags = 0, true);
    return false;
  }
  bool physical_run(uint32_t handle, uint64_t offset, uint64_t* physical, uint64_t* run) override {
    if (handle == 1) {
      if (offset < 16384) return (*physical = 0x8000'0000ull + offset, *run = 16384 - offset, true);
      return (*physical = 0x9000'0000ull + (offset - 16384), *run = 64 * 1024 - offset, true);
    }
    if (handle == 2) return (*physical = 0xA000'0000ull + offset, *run = 8192 - offset, true);
    if (handle == 3) return (*physical = 0xB000'0000ull, *run = offset == 0 ? 4096 : 0, true);
    return false;
  }
};

void test_vm_bind() {
  const Bytes op = Bytes().u32(1).u32(1).u64(4096).u64(0x2'0000'0000ull).u64(8192).u32(kVmBindOpDump).u32(0);
  CHECK(op.b.size() == kVmBindOpBytes);
  const auto parsed = parse_vm_bind_op(op.view());
  CHECK(parsed.has_value() && parsed->op == 1 && parsed->handle == 1 && parsed->obj_offset == 4096 && parsed->iova == 0x2'0000'0000ull &&
        parsed->range == 8192 && parsed->flags == 1);
  for (size_t n = 0; n < kVmBindOpBytes; ++n) CHECK(!parse_vm_bind_op(op.first(n)).has_value());
  // Header with one inline op, and with an array pointer.
  Bytes one = Bytes().u32(vm_bind_flag::kFenceFdOut).u32(1).u32(5).u32(2).u64(0).u64(0).u32(0).u32(0).u32(0).u32(0);
  CHECK(one.b.size() == kVmBindHeaderBytes);
  one.b.insert(one.b.end(), op.b.begin(), op.b.end());
  const auto args = parse_vm_bind(one.view());
  CHECK(args.has_value() && args->nr_ops == 1 && args->queue_id == 2 && args->inline_op.range == 8192);
  for (size_t n = 0; n < one.b.size(); ++n) CHECK(!parse_vm_bind(one.first(n)).has_value());
  CHECK(validate_vm_bind(*args, true) == Err::Ok && validate_vm_bind(*args, false) == Err::Inval);
  Bytes many = Bytes().u32(0).u32(3).u32(0).u32(2).u64(0).u64(0).u32(0).u32(0).u32(0).u32(40).u64(0x5000).u64(0).u64(0).u64(0).u64(0);
  const auto margs = parse_vm_bind(many.view());
  CHECK(margs.has_value() && margs->ops == 0x5000 && validate_vm_bind(*margs, true) == Err::Ok);
  VmBindArgs m = *margs;
  m.op_stride = 32;
  CHECK(validate_vm_bind(m, true) == Err::Inval);
  m = *margs;
  m.flags = 4;
  CHECK(validate_vm_bind(m, true) == Err::Inval);
  m = *margs;
  m.nr_ops = 0;
  CHECK(validate_vm_bind(m, true) == Err::Inval);
  m = *margs;
  m.ops = 0;
  CHECK(validate_vm_bind(m, true) == Err::Fault);

  // Op validation.
  Objects objects;
  const VaRange va{4ull << 30, 1ull << 40};
  VmBindOp o = *parsed;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Ok);
  o.flags = 2;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o = *parsed;
  o.iova += 512;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o = *parsed;
  o.range = 0;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o = *parsed;
  o.range = 64 * 1024;   // offset + range past the object
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o = *parsed;
  o.handle = 9;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o.handle = 0;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o.op = 0;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Ok);
  o.handle = 1;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o.handle = 0;
  o.op = 2;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Ok && validate_vm_bind_op(o, va, false, objects) == Err::Inval);
  o.op = 3;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o.op = 0;
  o.iova = (4ull << 30) - 4096;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o.iova = va.start + va.bytes - 4096;
  o.range = 8192;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);
  o.iova = ~0ull & ~4095ull;
  CHECK(validate_vm_bind_op(o, va, true, objects) == Err::Inval);

  // Execution on a VM_BIND address space.
  DmaArena arena;
  AdrenoCsAddressSpace space(arena, SpaceKind::Process, 48, false, false, true);
  CHECK(space.initialize());
  space.set_prr_page(0xC000'0000ull);
  VmBindOp map{1, 1, 0, 0x3'0000'0000ull, 64 * 1024, 0, 0};
  CHECK(execute_vm_bind_op(map, space, objects) == VmStatus::Ok);
  CHECK(space.translate(0x3'0000'0000ull).value_or(0) == 0x8000'0000ull && space.translate(0x3'0000'4000ull).value_or(0) == 0x9000'0000ull &&
        space.translate(0x3'0000'F000ull).value_or(0) == 0x9000'B000ull);
  VmBindOp ro{1, 2, 4096, 0x3'1000'0000ull, 4096, 0, 0};
  CHECK(execute_vm_bind_op(ro, space, objects) == VmStatus::Ok && space.translate(0x3'1000'0000ull).value_or(0) == 0xA000'1000ull);
  uint64_t entry = 0;
  uint32_t level = 0;
  CHECK(space.entry_for(0x3'1000'0000ull, &entry, &level) && (entry & pte::kApReadOnly) != 0);
  VmBindOp null{2, 0, 0, 0x3'2000'0000ull, 8192, 0, 0};
  CHECK(execute_vm_bind_op(null, space, objects) == VmStatus::Ok && space.translate(0x3'2000'1000ull).value_or(0) == 0xC000'0000ull);
  VmBindOp unmap{0, 0, 0, 0x3'0000'0000ull, 64 * 1024, 0, 0};
  CHECK(execute_vm_bind_op(unmap, space, objects) == VmStatus::Ok && !space.translate(0x3'0000'4000ull).has_value());
  // A broken object (second run empty): the first page is taken out again.
  VmBindOp broken{1, 3, 0, 0x3'3000'0000ull, 8192, 0, 0};
  CHECK(execute_vm_bind_op(broken, space, objects) == VmStatus::BadArgument && !space.translate(0x3'3000'0000ull).has_value());
  // Overlap: AlreadyMapped, nothing new left behind.
  VmBindOp overlap{1, 1, 0, 0x3'1000'0000ull - 16384, 32 * 1024, 0, 0};
  CHECK(execute_vm_bind_op(overlap, space, objects) == VmStatus::AlreadyMapped && !space.translate(0x3'1000'0000ull - 16384).has_value() &&
        space.translate(0x3'1000'0000ull).has_value());
  VmBindOp unknown{7, 0, 0, 0x3'0000'0000ull, 4096, 0, 0};
  CHECK(execute_vm_bind_op(unknown, space, objects) == VmStatus::BadArgument);
}

struct Groups final : ICounterGroups {
  bool find(StringView name, uint32_t* index, uint32_t* free_counters) override {
    if (name == StringView("CP")) return (*index = 0, *free_counters = 4, true);
    if (name == StringView("SP")) return (*index = 1, *free_counters = 2, true);
    return false;
  }
};

void test_perfcntr() {
  const Bytes cfg = Bytes().u32(perfcntr_flag::kStream).u32(2).u64(0x1000).u64(1'000'000).u32(20).u32(32);
  CHECK(cfg.b.size() == kPerfcntrConfigBytes);
  const auto c = parse_perfcntr_config(cfg.view());
  CHECK(c.has_value() && c->nr_groups == 2 && c->period_ns == 1'000'000 && c->bufsz_shift == 20 && c->group_stride == 32);
  for (size_t n = 0; n < kPerfcntrConfigBytes; ++n) CHECK(!parse_perfcntr_config(cfg.first(n)).has_value());
  const Bytes g0 = Bytes().raw("CP\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 16).u32(3).u32(0).u64(0x2000);
  CHECK(g0.b.size() == kPerfcntrGroupBytes);
  const auto pg = parse_perfcntr_group(g0.view());
  CHECK(pg.has_value() && pg->name[0] == 'C' && pg->name[1] == 'P' && pg->name[2] == 0 && pg->nr_countables == 3 && pg->countables == 0x2000);
  for (size_t n = 0; n < kPerfcntrGroupBytes; ++n) CHECK(!parse_perfcntr_group(g0.first(n)).has_value());
  PerfcntrGroup groups[2] = {*pg, *pg};
  groups[1].name[0] = 'S';
  groups[1].nr_countables = 2;
  Groups known;
  uint32_t available[2] = {};
  uint64_t sample = 0;
  CHECK(validate_perfcntr(*c, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Ok &&
        sample == 16 + 5 * 8);
  CHECK(validate_perfcntr(*c, ArrayView<const PerfcntrGroup>(groups, 2), false, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Perm);
  PerfcntrConfig cc = *c;
  cc.period_ns = 0;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  cc = *c;
  cc.bufsz_shift = 28;   // 256 MiB
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  cc.bufsz_shift = 27;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Ok);
  cc.bufsz_shift = 200;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  cc = *c;
  cc.flags = perfcntr_flag::kUpdate;
  groups[1].nr_countables = 3;
  available[0] = available[1] = 99;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), false, known, ArrayView<uint32_t>(available, 2), &sample) == Err::TooBig &&
        available[0] == 4 && available[1] == 2 && sample == 0);
  groups[1].nr_countables = 2;
  cc.flags = 4;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  cc = *c;
  cc.group_stride = 16;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  cc = *c;
  groups[1].pad = 1;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  groups[1].pad = 0;
  groups[1].name[0] = 'X';
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  memset(groups[1].name, 'A', 16);   // no NUL
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
  groups[1] = groups[0];
  groups[1].countables = 0;
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 2), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Fault);
  CHECK(validate_perfcntr(cc, ArrayView<const PerfcntrGroup>(groups, 1), true, known, ArrayView<uint32_t>(available, 2), &sample) == Err::Inval);
}

// Random bytes and bit flips: every parser refuses or decodes within its view (ASan checks the reads), every validator returns.
void test_fuzz() {
  srand(11);
  Objects objects;
  Groups known;
  for (int round = 0; round < 20000; ++round) {
    std::vector<uint8_t> b(static_cast<size_t>(rand() % 100));
    for (auto& x : b) x = static_cast<uint8_t>(rand());
    const ConstByteView v(b.data(), b.size());
    if (auto p = parse_param(v)) {
      DeviceInfo d;
      FileState f;
      Source s;
      uint64_t out = 0;
      SetAction act;
      (void)get_param(*p, d, f, s, &out);
      (void)set_param(*p, f, &act);
    }
    if (auto g = parse_gem_info(v)) (void)validate_gem_info(*g, FileState{}, 4096);
    if (auto s = parse_submit(v)) (void)validate_submit(*s, SubmitContext{});
    SubmitBo bos[4];
    (void)parse_submit_bos(v, static_cast<uint32_t>(rand() % 5), ArrayView<SubmitBo>(bos, 4));
    RawSubmitCmd cmds[3];
    if (parse_submit_cmds(v, 3, ArrayView<RawSubmitCmd>(cmds, 3)) == Err::Ok) {
      const ResolvedBo resolved[1] = {{0x1000, 0x100}};
      SubmitCmd out[3];
      uint32_t count = 0;
      (void)resolve_submit_cmds(ArrayView<const RawSubmitCmd>(cmds, 3), ArrayView<const ResolvedBo>(resolved, 1), Generation::A5xx, rand() & 1,
                                ArrayView<SubmitCmd>(out, 3), &count);
      CHECK(count <= 3);
    }
    Reloc relocs[4];
    if (parse_relocs(v, 4, ArrayView<Reloc>(relocs, 4)) == Err::Ok) {
      uint8_t buf[32] = {};
      const ResolvedBo resolved[2] = {{0x1000, 0x100}, {0x2000, 0x100}};
      (void)apply_relocs(ByteView(buf, 32), ArrayView<const Reloc>(relocs, 4), ArrayView<const ResolvedBo>(resolved, 2), Generation::A4xx);
    }
    if (auto o = parse_vm_bind_op(v)) (void)validate_vm_bind_op(*o, VaRange{4ull << 30, 1ull << 40}, rand() & 1, objects);
    if (auto a = parse_vm_bind(v)) (void)validate_vm_bind(*a, true);
    if (auto c = parse_perfcntr_config(v)) {
      PerfcntrGroup g[1];
      if (auto pg = parse_perfcntr_group(v.subview(v.size() > 32 ? 32 : v.size()))) g[0] = *pg;
      uint32_t available[1];
      uint64_t sample = 0;
      c->nr_groups = 1;
      (void)validate_perfcntr(*c, ArrayView<const PerfcntrGroup>(g, 1), true, known, ArrayView<uint32_t>(available, 1), &sample);
    }
  }
  // Bit flips of a valid submit: decoded or refused, never more than the header.
  const Bytes good = submit_bytes(kPipe3d0, 1, 1);
  for (int bit = 0; bit < 72 * 8; ++bit) {
    Bytes flipped = good;
    flipped.b[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const auto s = parse_submit(flipped.view());
    CHECK(s.has_value());
    const Err e = validate_submit(*s, SubmitContext{});
    // The flag word's pipe bits and the reserved bits must be refused.
    if (bit < 32 && ((1u << bit) & ~submit_flag::kAll)) CHECK(e == Err::Inval);
  }
}

}  // namespace

int main() {
  test_params();
  test_gem();
  test_submit();
  test_queues();
  test_vm_bind();
  test_perfcntr();
  test_fuzz();
  if (g_failed) {
    printf("AdrenoCsUapiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsUapiTest: all passed\n");
  return 0;
}
