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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsUapi.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::adreno_cs::uapi {

namespace {

// [start, start + bytes) inside [range.start, range.start + range.bytes), without wrapping.
bool inside(const VaRange& range, uint64_t start, uint64_t bytes) {
  if (start < range.start) [[unlikely]] return false;
  const uint64_t offset = start - range.start;
  return offset <= range.bytes && bytes <= range.bytes - offset;
}

bool page_aligned(uint64_t v) { return (v & (kPageBytes - 1)) == 0; }

// Reads `count` records of `record_bytes` from `bytes` with `read(reader, index)`; Fault when the view is short.
template <typename Read>
Err read_records(ConstByteView bytes, uint32_t count, uint64_t record_bytes, uint64_t out_size, Read&& read) {
  if (count > out_size) [[unlikely]] return Err::Inval;
  if (bytes.size() / record_bytes < count) [[unlikely]] return Err::Fault;
  for (uint32_t i = 0; i < count; ++i) {
    ByteReader in(bytes.subview(uint64_t{i} * record_bytes, record_bytes));
    const Err e = read(in, i);
    if (e != Err::Ok) [[unlikely]] return e;
  }
  return Err::Ok;
}

}  // namespace

const char* err_name(Err e) {
  switch (e) {
    case Err::Ok: return "ok";
    case Err::Perm: return "EPERM";
    case Err::NoEnt: return "ENOENT";
    case Err::TooBig: return "E2BIG";
    case Err::NoMem: return "ENOMEM";
    case Err::Fault: return "EFAULT";
    case Err::Busy: return "EBUSY";
    case Err::Inval: return "EINVAL";
    case Err::Pipe: return "EPIPE";
  }
  return "unknown";
}

// --- 17.1 ---

Optional<ParamArgs> parse_param(ConstByteView bytes) {
  ByteReader in(bytes);
  ParamArgs a;
  a.pipe = in.le32();
  a.param = in.le32();
  a.value = in.le64();
  a.len = in.le32();
  a.pad = in.le32();
  if (!in.ok()) [[unlikely]] return {};
  return a;
}

Err get_param(const ParamArgs& args, const DeviceInfo& device, const FileState& file, IParamSource& source, uint64_t* value) {
  if (args.pipe != kPipe3d0) [[unlikely]] return Err::Inval;
  switch (static_cast<Param>(args.param)) {
    case Param::GpuId: *value = device.gpu_id; return Err::Ok;
    case Param::GmemSize: *value = device.gmem_bytes; return Err::Ok;
    case Param::ChipId: *value = device.chip_id | (device.gpu_id == 0 ? uint64_t{device.speed_bin} << 32 : 0); return Err::Ok;
    case Param::MaxFreq: *value = device.max_freq_hz; return Err::Ok;
    case Param::Timestamp:
      if (!source.read_always_on(value)) [[unlikely]] return Err::Inval;
      return Err::Ok;
    case Param::GmemBase: *value = device.gmem_base; return Err::Ok;
    case Param::Priorities: *value = uint64_t{device.rings} * kPrioritiesPerRing; return Err::Ok;
    case Param::PpPgtable: *value = 0; return Err::Ok;
    case Param::Faults: *value = source.global_faults() + file.vm_faults   /* MSM_PARAM_FAULTS: global plus the VM's (15.3) */; return Err::Ok;
    case Param::Suspends: *value = source.suspends(); return Err::Ok;
    case Param::VaStart:
    case Param::VaSize:
      if (!file.per_process_vm) [[unlikely]] return Err::Inval;
      *value = static_cast<Param>(args.param) == Param::VaStart ? file.va_start : file.va_size;
      return Err::Ok;
    case Param::HighestBankBit: *value = device.highest_bank_bit; return Err::Ok;
    case Param::Raytracing: *value = device.raytracing; return Err::Ok;
    case Param::UbwcSwizzle: *value = device.ubwc_swizzle; return Err::Ok;
    case Param::MacrotileMode: *value = device.macrotile_mode; return Err::Ok;
    case Param::UcheTrapBase: *value = device.uche_trap_base; return Err::Ok;
    case Param::HasPrr: *value = device.has_prr; return Err::Ok;
    case Param::Aqe: *value = device.aqe; return Err::Ok;
    case Param::Sysprof:
    case Param::Comm:
    case Param::Cmdline:
    case Param::EnVmBind:
      break;   // write-only
  }
  return Err::Inval;
}

Err set_param(const ParamArgs& args, FileState& file, SetAction* action) {
  *action = SetAction::None;
  if (args.pipe != kPipe3d0) [[unlikely]] return Err::Inval;
  switch (static_cast<Param>(args.param)) {
    case Param::Sysprof:
      if (!file.perfmon_capable) [[unlikely]] return Err::Perm;
      if (args.value > 2) [[unlikely]] return Err::Inval;
      file.sysprof = static_cast<uint32_t>(args.value);
      *action = SetAction::Sysprof;
      return Err::Ok;
    case Param::Comm:
    case Param::Cmdline:
      if (args.len != 0 && args.value == 0) [[unlikely]] return Err::Fault;
      *action = static_cast<Param>(args.param) == Param::Comm ? SetAction::Comm : SetAction::Cmdline;
      return Err::Ok;
    case Param::EnVmBind:
      if (args.value > 1) [[unlikely]] return Err::Inval;
      if (file.vm_exists) [[unlikely]] return Err::Busy;
      file.vm_bind_mode = args.value == 1;
      *action = SetAction::EnableVmBind;
      return Err::Ok;
    default:
      return Err::Inval;
  }
}

// --- 17.2 ---

uint32_t GemNew::map_flags() const {
  return (gpu_read_only ? kMapReadOnly : 0u) | (cache == CacheMode::CachedCoherent ? kMapCachedCoherent : 0u);
}

Err validate_gem_new(uint64_t size, uint32_t flags, bool io_coherent, GemNew* out) {
  constexpr uint32_t kKnown = gem::kScanout | gem::kGpuReadOnly | gem::kNoShare | gem::kCacheMask;
  if (size == 0 || size > ~uint64_t{0} - (kPageBytes - 1) || (flags & ~kKnown) != 0) [[unlikely]] return Err::Inval;
  GemNew g;
  switch (flags & gem::kCacheMask) {
    case gem::kCached: g.cache = CacheMode::Cached; break;
    case gem::kWriteCombine:
    case gem::kUncached: g.cache = CacheMode::WriteCombine; break;
    case gem::kCachedCoherent:
      if (!io_coherent) [[unlikely]] return Err::Inval;
      g.cache = CacheMode::CachedCoherent;
      break;
    default:
      return Err::Inval;
  }
  g.bytes = (size + kPageBytes - 1) & ~(kPageBytes - 1);
  g.scanout = (flags & gem::kScanout) != 0;
  g.gpu_read_only = (flags & gem::kGpuReadOnly) != 0;
  g.no_share = (flags & gem::kNoShare) != 0;
  *out = g;
  return Err::Ok;
}

Optional<GemInfoArgs> parse_gem_info(ConstByteView bytes) {
  ByteReader in(bytes);
  GemInfoArgs a;
  a.handle = in.le32();
  a.info = in.le32();
  a.value = in.le64();
  a.len = in.le32();
  a.pad = in.le32();
  if (!in.ok()) [[unlikely]] return {};
  return a;
}

Err validate_gem_info(const GemInfoArgs& args, const FileState& file, uint64_t object_bytes) {
  switch (static_cast<GemInfo>(args.info)) {
    case GemInfo::MmapOffset:
    case GemInfo::GetFlags:
      return Err::Ok;
    case GemInfo::Iova:
      return file.vm_bind_mode ? Err::Inval : Err::Ok;
    case GemInfo::SetName:
      if (args.len > kGemNameMax) [[unlikely]] return Err::Inval;
      if (args.len != 0 && args.value == 0) [[unlikely]] return Err::Fault;
      return Err::Ok;
    case GemInfo::GetName:
    case GemInfo::GetMetadata:
      if (args.len != 0 && args.value == 0) [[unlikely]] return Err::Fault;
      return Err::Ok;
    case GemInfo::SetIova: {
      if (file.vm_bind_mode || !file.per_process_vm || !page_aligned(args.value)) [[unlikely]] return Err::Inval;
      const VaRange va{file.va_start, file.va_size};
      return inside(va, args.value, object_bytes) && object_bytes != 0 ? Err::Ok : Err::Inval;
    }
    case GemInfo::SetMetadata:
      if (args.len > kGemMetadataMax) [[unlikely]] return Err::Inval;
      if (args.len != 0 && args.value == 0) [[unlikely]] return Err::Fault;
      return Err::Ok;
  }
  return Err::Inval;
}

Err validate_cpu_prep(uint32_t op) {
  constexpr uint32_t kKnown = cpu_prep::kRead | cpu_prep::kWrite | cpu_prep::kNoSync | cpu_prep::kBoost;
  if ((op & ~kKnown) != 0 || (op & (cpu_prep::kRead | cpu_prep::kWrite)) == 0) [[unlikely]] return Err::Inval;
  return Err::Ok;
}

Err validate_madvise(uint32_t madv) { return madv <= 1 ? Err::Ok : Err::Inval; }

// --- 17.3 ---

Optional<SubmitArgs> parse_submit(ConstByteView bytes) {
  ByteReader in(bytes);
  SubmitArgs a;
  a.flags = in.le32();
  a.fence = in.le32();
  a.nr_bos = in.le32();
  a.nr_cmds = in.le32();
  a.bos = in.le64();
  a.cmds = in.le64();
  a.fence_fd = static_cast<int32_t>(in.le32());
  a.queue_id = in.le32();
  a.in_syncobjs = in.le64();
  a.out_syncobjs = in.le64();
  a.nr_in_syncobjs = in.le32();
  a.nr_out_syncobjs = in.le32();
  a.syncobj_stride = in.le32();
  a.pad = in.le32();
  if (!in.ok()) [[unlikely]] return {};
  return a;
}

Err validate_submit(const SubmitArgs& a, const SubmitContext& c) {
  if ((a.flags & submit_flag::kPipeMask) != kPipe3d0) [[unlikely]] return Err::Inval;
  if ((a.flags & ~(submit_flag::kAll | submit_flag::kPipeMask)) != 0) [[unlikely]] return Err::Inval;
  if ((a.flags & submit_flag::kSudo) && !c.privileged) [[unlikely]] return Err::Inval;
  if (a.nr_cmds == 0) [[unlikely]] return Err::Inval;
  if (c.vm_bind_mode && a.nr_bos != 0) [[unlikely]] return Err::Inval;
  if ((a.flags & submit_flag::kFenceSnIn) && c.any_fence && !fence_before(c.last_fence, a.fence)) [[unlikely]] return Err::Inval;
  const bool syncobjs = (a.flags & (submit_flag::kSyncobjIn | submit_flag::kSyncobjOut)) != 0;
  const bool in_used = (a.flags & submit_flag::kSyncobjIn) && a.nr_in_syncobjs != 0;
  const bool out_used = (a.flags & submit_flag::kSyncobjOut) && a.nr_out_syncobjs != 0;
  if (syncobjs && (in_used || out_used) && a.syncobj_stride < kSyncobjBytes) [[unlikely]] return Err::Inval;
  if ((in_used && a.in_syncobjs == 0) || (out_used && a.out_syncobjs == 0) || (a.nr_bos && a.bos == 0) || a.cmds == 0) [[unlikely]] return Err::Fault;
  return Err::Ok;
}

Err parse_submit_bos(ConstByteView bytes, uint32_t count, ArrayView<SubmitBo> out) {
  constexpr uint32_t kKnown = bo_flag::kRead | bo_flag::kWrite | bo_flag::kDump | bo_flag::kNoImplicit;
  return read_records(bytes, count, kSubmitBoBytes, out.size(), [&](ByteReader& in, uint32_t i) {
    SubmitBo b;
    b.flags = in.le32();
    b.handle = in.le32();
    b.presumed = in.le64();
    if ((b.flags & ~kKnown) != 0 || (b.flags & (bo_flag::kRead | bo_flag::kWrite)) == 0) [[unlikely]] return Err::Inval;
    out[i] = b;
    return Err::Ok;
  });
}

Err parse_submit_cmds(ConstByteView bytes, uint32_t count, ArrayView<RawSubmitCmd> out) {
  return read_records(bytes, count, kSubmitCmdBytes, out.size(), [&](ByteReader& in, uint32_t i) {
    RawSubmitCmd c;
    c.type = in.le32();
    c.submit_idx = in.le32();
    c.submit_offset = in.le32();
    c.size = in.le32();
    c.pad = in.le32();
    c.nr_relocs = in.le32();
    c.relocs_or_iova = in.le64();
    if (c.type < 1 || c.type > 3) [[unlikely]] return Err::Inval;
    out[i] = c;
    return Err::Ok;
  });
}

Err resolve_submit_cmds(ArrayView<const RawSubmitCmd> raw, ArrayView<const ResolvedBo> bos, Generation generation, bool vm_bind_mode,
                        ArrayView<SubmitCmd> out, uint32_t* count) {
  *count = 0;
  if (raw.size() > out.size()) [[unlikely]] return Err::Inval;
  uint32_t n = 0;
  for (const RawSubmitCmd& c : raw) {
    if (c.type < 1 || c.type > 3) [[unlikely]] return Err::Inval;
    const CmdType type = static_cast<CmdType>(c.type);
    if (vm_bind_mode) {
      if (c.submit_idx != 0 || c.submit_offset != 0 || c.nr_relocs != 0) [[unlikely]] return Err::Inval;
      if (c.size < 4) continue;   // runs nothing
      out[n++] = SubmitCmd{c.relocs_or_iova & ~uint64_t{3}, c.size / 4, type};
      continue;
    }
    if (c.size == 0 || (c.size & 3) != 0 || (c.submit_offset & 3) != 0 || c.submit_idx >= bos.size()) [[unlikely]] return Err::Inval;
    if (c.nr_relocs != 0 && generation >= Generation::A6xx) [[unlikely]] return Err::Inval;   // "relocs not allowed"
    const ResolvedBo& bo = bos[c.submit_idx];
    if (c.submit_offset > bo.bytes || c.size > bo.bytes - c.submit_offset) [[unlikely]] return Err::Inval;
    out[n++] = SubmitCmd{bo.iova + c.submit_offset, c.size / 4, type};
  }
  *count = n;
  return Err::Ok;
}

Err parse_relocs(ConstByteView bytes, uint32_t count, ArrayView<Reloc> out) {
  return read_records(bytes, count, kRelocBytes, out.size(), [&](ByteReader& in, uint32_t i) {
    Reloc r;
    r.submit_offset = in.le32();
    r.or_value = in.le32();
    r.shift = static_cast<int32_t>(in.le32());
    r.reloc_idx = in.le32();
    r.reloc_offset = in.le64();
    out[i] = r;
    return Err::Ok;
  });
}

Err apply_relocs(ByteView cmdbuf, ArrayView<const Reloc> relocs, ArrayView<const ResolvedBo> bos, Generation generation) {
  if (!relocs.empty() && generation >= Generation::A6xx) [[unlikely]] return Err::Inval;
  // Check everything first: a refused list leaves the buffer untouched.
  uint32_t last = 0;
  for (const Reloc& r : relocs) {
    const bool ordered = r.submit_offset >= last;
    const bool placed = (r.submit_offset & 3) == 0 && cmdbuf.size() >= 4 && r.submit_offset <= cmdbuf.size() - 4;
    const bool shift_ok = r.shift > -64 && r.shift < 64;
    if (!ordered || !placed || !shift_ok || r.reloc_idx >= bos.size()) [[unlikely]] return Err::Inval;
    last = r.submit_offset;
  }
  for (const Reloc& r : relocs) {
    const uint64_t address = bos[r.reloc_idx].iova + r.reloc_offset;
    const uint64_t shifted = r.shift >= 0 ? address << r.shift : address >> -r.shift;
    const uint32_t value = static_cast<uint32_t>(shifted) | r.or_value;
    const uint8_t le[4] = {static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 24)};
    if (!cmdbuf.subview(r.submit_offset, 4).copy_from(ConstByteView(le, 4))) [[unlikely]] return Err::Fault;
  }
  return Err::Ok;
}

Err validate_wait_fence(uint32_t fence, uint32_t flags, uint32_t last_issued) {
  if ((flags & ~1u) != 0 || fence_before(last_issued, fence)) [[unlikely]] return Err::Inval;
  return Err::Ok;
}

// --- 17.4 ---

Err validate_submitqueue(uint32_t flags, uint32_t priority, uint32_t rings, bool vm_bind_mode, bool preemption_disabled, QueueConfig* out) {
  if ((flags & ~(queue_flag::kAllowPreempt | queue_flag::kVmBind)) != 0) [[unlikely]] return Err::Inval;
  QueueConfig q;
  q.vm_bind = (flags & queue_flag::kVmBind) != 0;
  if (q.vm_bind && (!vm_bind_mode || priority != 0)) [[unlikely]] return Err::Inval;
  if (!priority_to_ring(priority, rings, &q.ring, &q.sched_priority)) [[unlikely]] return Err::Inval;
  if (flags & queue_flag::kAllowPreempt) {
    if (rings <= 1 && !preemption_disabled) [[unlikely]] return Err::Inval;
    q.allow_preempt = !preemption_disabled;
  }
  *out = q;
  return Err::Ok;
}

// --- 17.5 ---

Optional<VmBindOp> parse_vm_bind_op(ConstByteView bytes) {
  ByteReader in(bytes);
  VmBindOp o;
  o.op = in.le32();
  o.handle = in.le32();
  o.obj_offset = in.le64();
  o.iova = in.le64();
  o.range = in.le64();
  o.flags = in.le32();
  o.pad = in.le32();
  if (!in.ok()) [[unlikely]] return {};
  return o;
}

Optional<VmBindArgs> parse_vm_bind(ConstByteView bytes) {
  ByteReader in(bytes);
  VmBindArgs a;
  a.flags = in.le32();
  a.nr_ops = in.le32();
  a.fence_fd = static_cast<int32_t>(in.le32());
  a.queue_id = in.le32();
  a.in_syncobjs = in.le64();
  a.out_syncobjs = in.le64();
  a.nr_in_syncobjs = in.le32();
  a.nr_out_syncobjs = in.le32();
  a.syncobj_stride = in.le32();
  a.op_stride = in.le32();
  const ConstByteView op = in.take(kVmBindOpBytes);
  if (!in.ok()) [[unlikely]] return {};
  if (a.nr_ops == 1) {
    const Optional<VmBindOp> parsed = parse_vm_bind_op(op);
    if (!parsed.has_value()) [[unlikely]] return {};
    a.inline_op = *parsed;
  } else {
    ByteReader pointer(op);
    a.ops = pointer.le64();
  }
  return a;
}

Err validate_vm_bind(const VmBindArgs& a, bool vm_bind_mode) {
  if (!vm_bind_mode) [[unlikely]] return Err::Inval;
  if ((a.flags & ~(vm_bind_flag::kFenceFdIn | vm_bind_flag::kFenceFdOut)) != 0 || a.nr_ops == 0) [[unlikely]] return Err::Inval;
  if (a.nr_ops > 1 && a.op_stride < kVmBindOpBytes) [[unlikely]] return Err::Inval;
  if (a.nr_ops > 1 && a.ops == 0) [[unlikely]] return Err::Fault;
  if ((a.nr_in_syncobjs || a.nr_out_syncobjs) && a.syncobj_stride < kSyncobjBytes) [[unlikely]] return Err::Inval;
  return Err::Ok;
}

Err validate_vm_bind_op(const VmBindOp& op, const VaRange& va, bool has_prr, IGemObjects& objects) {
  bool ok = (op.flags & ~kVmBindOpDump) == 0;
  ok &= page_aligned(op.iova | op.obj_offset | op.range);
  ok &= op.range != 0;
  ok &= inside(va, op.iova, op.range);
  if (!ok) [[unlikely]] return Err::Inval;
  switch (static_cast<VmBindOpKind>(op.op)) {
    case VmBindOpKind::Unmap:
      return op.handle == 0 ? Err::Ok : Err::Inval;
    case VmBindOpKind::MapNull:
      return op.handle == 0 && has_prr ? Err::Ok : Err::Inval;
    case VmBindOpKind::Map: {
      uint64_t bytes = 0;
      uint32_t flags = 0;
      if (op.handle == 0 || !objects.lookup(op.handle, &bytes, &flags)) [[unlikely]] return Err::Inval;
      return op.obj_offset <= bytes && op.range <= bytes - op.obj_offset ? Err::Ok : Err::Inval;
    }
  }
  return Err::Inval;
}

VmStatus execute_vm_bind_op(const VmBindOp& op, AdrenoCsAddressSpace& space, IGemObjects& objects) {
  switch (static_cast<VmBindOpKind>(op.op)) {
    case VmBindOpKind::Unmap:
      return space.unbind(op.iova, op.range);
    case VmBindOpKind::MapNull:
      return space.bind_null(op.iova, op.range, 0);
    case VmBindOpKind::Map:
      break;
    default:
      return VmStatus::BadArgument;
  }
  uint64_t bytes = 0;
  uint32_t flags = 0;
  if (!objects.lookup(op.handle, &bytes, &flags) || op.obj_offset > bytes || op.range > bytes - op.obj_offset) [[unlikely]] {
    return VmStatus::BadArgument;
  }
  // One bind per physically contiguous run; on failure the runs already bound are taken out again.
  uint64_t done = 0;
  while (done < op.range) {
    uint64_t physical = 0, run = 0;
    if (!objects.physical_run(op.handle, op.obj_offset + done, &physical, &run) || run == 0 || !page_aligned(physical) || !page_aligned(run)) [[unlikely]] {
      if (done) (void)space.unbind(op.iova, done);
      return VmStatus::BadArgument;
    }
    const uint64_t chunk = run < op.range - done ? run : op.range - done;
    const VmStatus s = space.bind(op.iova + done, physical, chunk, flags);
    if (s != VmStatus::Ok) [[unlikely]] {
      if (done) (void)space.unbind(op.iova, done);
      return s;
    }
    done += chunk;
  }
  return VmStatus::Ok;
}

// --- 17.6 ---

Optional<PerfcntrConfig> parse_perfcntr_config(ConstByteView bytes) {
  ByteReader in(bytes);
  PerfcntrConfig c;
  c.flags = in.le32();
  c.nr_groups = in.le32();
  c.groups = in.le64();
  c.period_ns = in.le64();
  c.bufsz_shift = in.le32();
  c.group_stride = in.le32();
  if (!in.ok()) [[unlikely]] return {};
  return c;
}

Optional<PerfcntrGroup> parse_perfcntr_group(ConstByteView bytes) {
  ByteReader in(bytes);
  PerfcntrGroup g;
  for (char& c : g.name) c = static_cast<char>(in.u8());
  g.nr_countables = in.le32();
  g.pad = in.le32();
  g.countables = in.le64();
  if (!in.ok()) [[unlikely]] return {};
  return g;
}

Err validate_perfcntr(const PerfcntrConfig& config, ArrayView<const PerfcntrGroup> groups, bool perfmon_capable, ICounterGroups& known,
                      ArrayView<uint32_t> available, uint64_t* sample_bytes) {
  *sample_bytes = 0;
  if ((config.flags & ~(perfcntr_flag::kStream | perfcntr_flag::kUpdate)) != 0) [[unlikely]] return Err::Inval;
  if (config.nr_groups != groups.size() || available.size() < groups.size()) [[unlikely]] return Err::Inval;
  if (config.nr_groups > 1 && config.group_stride < kPerfcntrGroupBytes) [[unlikely]] return Err::Inval;
  if (config.flags & perfcntr_flag::kStream) {
    if (!perfmon_capable) [[unlikely]] return Err::Perm;
    if (config.period_ns == 0 || config.bufsz_shift >= 64 || (uint64_t{1} << config.bufsz_shift) > kPerfcntrMaxBuffer) [[unlikely]] return Err::Inval;
  }
  bool too_many = false;
  uint64_t countables = 0;
  for (uint64_t i = 0; i < groups.size(); ++i) {
    const PerfcntrGroup& g = groups[i];
    uint64_t length = 0;
    while (length < sizeof(g.name) && g.name[length] != 0) ++length;
    if (g.pad != 0 || length == sizeof(g.name) || length == 0) [[unlikely]] return Err::Inval;
    uint32_t index = 0, free_counters = 0;
    if (!known.find(StringView(g.name, length), &index, &free_counters)) [[unlikely]] return Err::Inval;
    if (g.nr_countables != 0 && g.countables == 0) [[unlikely]] return Err::Fault;
    available[i] = free_counters;
    too_many |= g.nr_countables > free_counters;
    countables += g.nr_countables;
  }
  if (too_many) [[unlikely]] return Err::TooBig;
  *sample_bytes = 16 + countables * 8;
  return Err::Ok;
}

}  // namespace hardware::adreno_cs::uapi
