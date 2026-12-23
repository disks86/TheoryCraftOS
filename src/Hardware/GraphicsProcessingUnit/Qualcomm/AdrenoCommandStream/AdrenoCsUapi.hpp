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

// The msm render-node interface (docs/Hardware/Qualcomm/AdrenoCommandStream.md 17): parameters, buffer-object flags and GEM_INFO, submit
// validation (with relocations), submit queues and priorities, VM_BIND operations (validation and execution on an AdrenoCsAddressSpace) and
// performance-counter configuration. The structures arrive from user space as bytes: every parser reads them through ByteReader from a view the
// caller copied in, and refuses a short view. Errors are the Linux errno values the document names (EINVAL unless it says otherwise).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSmmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_cs::uapi {

// Linux errno values (positive; the ioctl returns the negative).
enum class Err : int32_t { Ok = 0, Perm = 1, NoEnt = 2, TooBig = 7, NoMem = 12, Fault = 14, Busy = 16, Inval = 22, Pipe = 32 };
const char* err_name(Err e);

inline constexpr uint32_t kPipe3d0 = 0x10;
inline constexpr uint32_t kInterfaceMajor = 1, kInterfaceMinor = 13, kInterfacePatch = 0;
inline constexpr uint64_t kPageBytes = 4096;

// --- 17.1 Parameters ---
enum class Param : uint32_t {
  GpuId = 0x01, GmemSize = 0x02, ChipId = 0x03, MaxFreq = 0x04, Timestamp = 0x05, GmemBase = 0x06, Priorities = 0x07, PpPgtable = 0x08,
  Faults = 0x09, Suspends = 0x0a, Sysprof = 0x0b, Comm = 0x0c, Cmdline = 0x0d, VaStart = 0x0e, VaSize = 0x0f, HighestBankBit = 0x10,
  Raytracing = 0x11, UbwcSwizzle = 0x12, MacrotileMode = 0x13, UcheTrapBase = 0x14, HasPrr = 0x15, EnVmBind = 0x16, Aqe = 0x17,
};
// drm_msm_param: pipe u32, param u32, value u64, len u32, pad u32 (24 bytes).
inline constexpr uint64_t kParamBytes = 24;
struct ParamArgs {
  uint32_t pipe = 0, param = 0;
  uint64_t value = 0;
  uint32_t len = 0, pad = 0;
};
[[nodiscard]] Optional<ParamArgs> parse_param(ConstByteView bytes);

// What the device knows (fixed after probe).
struct DeviceInfo {
  uint32_t gpu_id = 0;          // three-digit number, 0 for parts identified by chip ID only
  uint32_t chip_id = 0, speed_bin = 0;
  uint64_t gmem_bytes = 0, max_freq_hz = 0, gmem_base = 0;
  uint32_t rings = 1;
  uint32_t highest_bank_bit = 0, ubwc_swizzle = 0, macrotile_mode = 0;
  uint64_t uche_trap_base = 0;
  bool raytracing = false, has_prr = false, aqe = false;
};
// The state of one open file.
struct FileState {
  bool vm_bind_mode = false;   // EN_VM_BIND was written
  bool vm_exists = false;      // a VM was created for this file
  bool per_process_vm = false;
  uint64_t va_start = 0, va_size = 0;
  uint64_t vm_faults = 0;
  uint32_t sysprof = 0;
  bool perfmon_capable = false;
};
// Values that change at run time.
class IParamSource {
 public:
  // TIMESTAMP: the always-on counter; false when the GPU cannot be powered.
  [[nodiscard]] virtual bool read_always_on(uint64_t* value) = 0;
  virtual uint64_t global_faults() = 0;
  virtual uint64_t suspends() = 0;

 protected:
  ~IParamSource() = default;
};
[[nodiscard]] Err get_param(const ParamArgs& args, const DeviceInfo& device, const FileState& file, IParamSource& source, uint64_t* value);

// SET_PARAM. Sysprof: 0, 1 (keep perfcounters across contexts) or 2 (also forbid suspend), needs perfmon capability (Perm). Comm/Cmdline: the
// caller copies `len` bytes from `value`. EnVmBind: write once, Busy when a VM already exists. Read-only and unknown parameters: Inval.
enum class SetAction : uint8_t { None, Sysprof, Comm, Cmdline, EnableVmBind };
[[nodiscard]] Err set_param(const ParamArgs& args, FileState& file, SetAction* action);

// --- 17.2 Buffer objects ---
namespace gem {
inline constexpr uint32_t kScanout = 0x1, kGpuReadOnly = 0x2, kNoShare = 0x4;
inline constexpr uint32_t kCacheMask = 0x000F0000;
inline constexpr uint32_t kCached = 0x10000, kWriteCombine = 0x20000, kUncached = 0x40000, kCachedCoherent = 0x80000;
inline constexpr uint32_t kStolen = 0x10000000, kPrivileged = 0x20000000;   // kernel-internal
}  // namespace gem
enum class CacheMode : uint8_t { Cached, WriteCombine, CachedCoherent };
struct GemNew {
  uint64_t bytes = 0;   // page-rounded
  CacheMode cache = CacheMode::WriteCombine;
  bool scanout = false, gpu_read_only = false, no_share = false;
  uint32_t map_flags() const;   // the AdrenoCsAddressSpace kMap* flags
};
// GEM_NEW (size u64, flags u32, handle u32 out). Size 0 or one that wraps when rounded, unknown or kernel-internal bits, no cache mode or more
// than one, cached-coherent without I/O coherency: Inval. Uncached is taken as write-combined (deprecated).
[[nodiscard]] Err validate_gem_new(uint64_t size, uint32_t flags, bool io_coherent, GemNew* out);

enum class GemInfo : uint32_t { MmapOffset = 0, Iova = 1, SetName = 2, GetName = 3, SetIova = 4, GetFlags = 5, SetMetadata = 6, GetMetadata = 7 };
inline constexpr uint32_t kGemNameMax = 31;
inline constexpr uint32_t kGemMetadataMax = 128;
// drm_msm_gem_info: handle u32, info u32, value u64, len u32, pad u32 (24 bytes).
struct GemInfoArgs {
  uint32_t handle = 0, info = 0;
  uint64_t value = 0;
  uint32_t len = 0, pad = 0;
};
[[nodiscard]] Optional<GemInfoArgs> parse_gem_info(ConstByteView bytes);
// Checks one GEM_INFO request against the file and the object's size. Iova with VM_BIND, SetIova with VM_BIND or outside VA_START..+VA_SIZE (or
// not page aligned), a name over 31 bytes, metadata over 128 bytes, an unknown operation: Inval.
[[nodiscard]] Err validate_gem_info(const GemInfoArgs& args, const FileState& file, uint64_t object_bytes);

namespace cpu_prep {
inline constexpr uint32_t kRead = 1, kWrite = 2, kNoSync = 4, kBoost = 8;
}
// GEM_CPU_PREP op: at least read or write, no unknown bits.
[[nodiscard]] Err validate_cpu_prep(uint32_t op);
// GEM_MADVISE: 0 will need, 1 do not need.
[[nodiscard]] Err validate_madvise(uint32_t madv);

// --- 17.3 Submit ---
namespace submit_flag {
inline constexpr uint32_t kPipeMask = 0xFFFF;
inline constexpr uint32_t kNoImplicit = 0x80000000, kFenceFdIn = 0x40000000, kFenceFdOut = 0x20000000, kSudo = 0x10000000;
inline constexpr uint32_t kSyncobjIn = 0x08000000, kSyncobjOut = 0x04000000, kFenceSnIn = 0x02000000;
inline constexpr uint32_t kAll = kNoImplicit | kFenceFdIn | kFenceFdOut | kSudo | kSyncobjIn | kSyncobjOut | kFenceSnIn;
}  // namespace submit_flag
namespace bo_flag {
inline constexpr uint32_t kRead = 1, kWrite = 2, kDump = 4, kNoImplicit = 8;
}
inline constexpr uint64_t kSubmitBytes = 72, kSubmitBoBytes = 16, kSubmitCmdBytes = 32, kRelocBytes = 24, kSyncobjBytes = 16;

struct SubmitArgs {
  uint32_t flags = 0, fence = 0, nr_bos = 0, nr_cmds = 0;
  uint64_t bos = 0, cmds = 0;
  int32_t fence_fd = 0;
  uint32_t queue_id = 0;
  uint64_t in_syncobjs = 0, out_syncobjs = 0;
  uint32_t nr_in_syncobjs = 0, nr_out_syncobjs = 0, syncobj_stride = 0, pad = 0;
};
[[nodiscard]] Optional<SubmitArgs> parse_submit(ConstByteView bytes);
struct SubmitContext {
  Generation generation = Generation::A6xx;
  bool vm_bind_mode = false;
  bool privileged = false;      // may use SUDO
  uint32_t last_fence = 0;      // the queue's last fence, for FENCE_SN_IN
  bool any_fence = false;       // whether the queue has issued a fence yet
};
// Header checks: pipe 3D0, no unknown flag bits, SUDO only privileged, FENCE_SN_IN newer than the queue's last fence, at least one command,
// VM_BIND mode with buffers, syncobj arrays with a stride below 16 bytes when the flag asks for them.
[[nodiscard]] Err validate_submit(const SubmitArgs& args, const SubmitContext& context);

struct SubmitBo {
  uint32_t flags = 0, handle = 0;
  uint64_t presumed = 0;
};
// drm_msm_gem_submit_bo array (`count` entries of 16 bytes). Each needs read or write and no unknown flag.
[[nodiscard]] Err parse_submit_bos(ConstByteView bytes, uint32_t count, ArrayView<SubmitBo> out);

struct RawSubmitCmd {
  uint32_t type = 0, submit_idx = 0, submit_offset = 0, size = 0, pad = 0, nr_relocs = 0;
  uint64_t relocs_or_iova = 0;
};
[[nodiscard]] Err parse_submit_cmds(ConstByteView bytes, uint32_t count, ArrayView<RawSubmitCmd> out);

// A buffer of the bo list as the kernel resolved it.
struct ResolvedBo {
  uint64_t iova = 0, bytes = 0;
};
// The submit's command list for emit_submit(). Outside VM_BIND: type 1-3, size non-zero and a multiple of 4, submit_idx inside the bo list, the
// range inside the buffer, relocations only before A6xx. In VM_BIND mode the address and size are taken as given (the SMMU faults on a bad
// address), but submit_idx, submit_offset and nr_relocs must be 0; a size below 4 bytes runs nothing and is dropped.
[[nodiscard]] Err resolve_submit_cmds(ArrayView<const RawSubmitCmd> raw, ArrayView<const ResolvedBo> bos, Generation generation, bool vm_bind_mode,
                                      ArrayView<SubmitCmd> out, uint32_t* count);

struct Reloc {
  uint32_t submit_offset = 0, or_value = 0;
  int32_t shift = 0;
  uint32_t reloc_idx = 0;
  uint64_t reloc_offset = 0;
};
[[nodiscard]] Err parse_relocs(ConstByteView bytes, uint32_t count, ArrayView<Reloc> out);
// Patches a command buffer (bytes `cmdbuf`): sorted by offset (non-decreasing), dword aligned inside the buffer, reloc_idx inside the bo list.
// value = ((iova + reloc_offset) << shift, or >> -shift) | or.
[[nodiscard]] Err apply_relocs(ByteView cmdbuf, ArrayView<const Reloc> relocs, ArrayView<const ResolvedBo> bos, Generation generation);

// WAIT_FENCE: Inval when the fence is newer than the last one issued.
[[nodiscard]] Err validate_wait_fence(uint32_t fence, uint32_t flags, uint32_t last_issued);

// --- 17.4 Submit queues ---
namespace queue_flag {
inline constexpr uint32_t kAllowPreempt = 1, kVmBind = 2;
}
struct QueueConfig {
  uint32_t ring = 0, sched_priority = 0;
  bool vm_bind = false, allow_preempt = false;
};
// SUBMITQUEUE_NEW: unknown flags, an out-of-range priority, a VM_BIND queue outside VM_BIND mode or with a priority other than 0, ALLOW_PREEMPT
// with one ring (unless preemption was disabled on purpose, when it is accepted and ignored): Inval.
[[nodiscard]] Err validate_submitqueue(uint32_t flags, uint32_t priority, uint32_t rings, bool vm_bind_mode, bool preemption_disabled, QueueConfig* out);

// --- 17.5 VM_BIND ---
enum class VmBindOpKind : uint32_t { Unmap = 0, Map = 1, MapNull = 2 };
inline constexpr uint32_t kVmBindOpDump = 1;
inline constexpr uint64_t kVmBindOpBytes = 40;
struct VmBindOp {
  uint32_t op = 0, handle = 0;
  uint64_t obj_offset = 0, iova = 0, range = 0;
  uint32_t flags = 0, pad = 0;
};
[[nodiscard]] Optional<VmBindOp> parse_vm_bind_op(ConstByteView bytes);

namespace vm_bind_flag {
inline constexpr uint32_t kFenceFdIn = 1, kFenceFdOut = 2;
}
inline constexpr uint64_t kVmBindHeaderBytes = 48;
struct VmBindArgs {
  uint32_t flags = 0, nr_ops = 0;
  int32_t fence_fd = 0;
  uint32_t queue_id = 0;
  uint64_t in_syncobjs = 0, out_syncobjs = 0;
  uint32_t nr_in_syncobjs = 0, nr_out_syncobjs = 0, syncobj_stride = 0, op_stride = 0;
  VmBindOp inline_op;   // nr_ops == 1
  uint64_t ops = 0;     // nr_ops > 1: pointer to the array
};
// The header followed by the 40-byte union (one inline op or the pointer to the array).
[[nodiscard]] Optional<VmBindArgs> parse_vm_bind(ConstByteView bytes);
// Header checks: no unknown flags, at least one op, an op stride of at least 40 bytes when the ops are in an array.
[[nodiscard]] Err validate_vm_bind(const VmBindArgs& args, bool vm_bind_mode);

// The objects a VM_BIND names.
class IGemObjects {
 public:
  // Size and the AdrenoCsAddressSpace kMap* flags of `handle`; false when no such object.
  [[nodiscard]] virtual bool lookup(uint32_t handle, uint64_t* bytes, uint32_t* map_flags) = 0;
  // The physically contiguous run of `handle` that holds byte `offset`: its physical address and how many bytes follow in the same run.
  [[nodiscard]] virtual bool physical_run(uint32_t handle, uint64_t offset, uint64_t* physical, uint64_t* run_bytes) = 0;

 protected:
  ~IGemObjects() = default;
};
// Ioctl-time check of one op (any failure Inval).
[[nodiscard]] Err validate_vm_bind_op(const VmBindOp& op, const VaRange& va, bool has_prr, IGemObjects& objects);
// Runs a checked op on the VM. A failure here comes after the ioctl returned: the caller marks the VM unusable (Pipe for later work).
[[nodiscard]] VmStatus execute_vm_bind_op(const VmBindOp& op, AdrenoCsAddressSpace& space, IGemObjects& objects);

// --- 17.6 Performance counters ---
namespace perfcntr_flag {
inline constexpr uint32_t kStream = 1, kUpdate = 2;
}
inline constexpr uint64_t kPerfcntrConfigBytes = 32, kPerfcntrGroupBytes = 32;
inline constexpr uint64_t kPerfcntrMaxBuffer = 128ull * 1024 * 1024;
struct PerfcntrConfig {
  uint32_t flags = 0, nr_groups = 0;
  uint64_t groups = 0, period_ns = 0;
  uint32_t bufsz_shift = 0, group_stride = 0;
};
[[nodiscard]] Optional<PerfcntrConfig> parse_perfcntr_config(ConstByteView bytes);
struct PerfcntrGroup {
  char name[16] = {};
  uint32_t nr_countables = 0, pad = 0;
  uint64_t countables = 0;
};
[[nodiscard]] Optional<PerfcntrGroup> parse_perfcntr_group(ConstByteView bytes);
// The generation's counter groups.
class ICounterGroups {
 public:
  // The group named `name` (NUL-terminated within 16 bytes): its index and how many counters are free.
  [[nodiscard]] virtual bool find(StringView name, uint32_t* index, uint32_t* free_counters) = 0;

 protected:
  ~ICounterGroups() = default;
};
// Checks the configuration: unknown flags or a group stride below 32 bytes: Inval; streaming without perfmon capability: Perm; streaming with a
// zero period or a buffer over 128 MiB: Inval; a group with a non-zero pad, an unknown name or no NUL: Inval; more countables than free: TooBig,
// and with UPDATE `available[i]` holds each group's free count for the caller to write back. `sample_bytes` is the size of one sample.
[[nodiscard]] Err validate_perfcntr(const PerfcntrConfig& config, ArrayView<const PerfcntrGroup> groups, bool perfmon_capable, ICounterGroups& known,
                                    ArrayView<uint32_t> available, uint64_t* sample_bytes);

}  // namespace hardware::adreno_cs::uapi
