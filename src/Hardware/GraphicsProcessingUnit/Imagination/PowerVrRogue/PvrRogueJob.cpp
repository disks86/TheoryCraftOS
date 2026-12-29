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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStream.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::pvr_rogue {
namespace {

using Geom = fwif::RogueFwifCmdGeom;
using Frag = fwif::RogueFwifCmdFrag;
using Shared = fwif::RogueFwifCmdGeomFragShared;
using Kick = fwif::RogueFwifKccbCmdKickData;
using Combined = fwif::RogueFwifKccbCmdCombinedGeomFragKickData;
using Ufo = fwif::RogueFwifUfo;

constexpr uint32_t kLargestCommand = Frag::kSize;
static_assert(Geom::kSize <= kLargestCommand && fwif::RogueFwifCmdCompute::kSize <= kLargestCommand &&
              fwif::RogueFwifCmdTransfer::kSize <= kLargestCommand);

// What each job type is (section 10 and 17).
struct TypeInfo {
  ContextType context;
  QueueKind queue;
  streams::StreamKind stream;
  uint32_t command;
  uint32_t flags_offset;   // of the firmware flags in the command
  bool hwrt;               // takes an HWRT data set
};
constexpr TypeInfo kTypes[4] = {
    {ContextType::Render, QueueKind::Geometry, streams::StreamKind::Geom, cccb::kGeom, Geom::flags.offset, true},
    {ContextType::Render, QueueKind::Fragment, streams::StreamKind::Frag, cccb::kFrag, Frag::flags.offset, true},
    {ContextType::Compute, QueueKind::Compute, streams::StreamKind::Compute, cccb::kCdm, fwif::RogueFwifCmdCompute::flags.offset, false},
    {ContextType::TransferFrag, QueueKind::Transfer, streams::StreamKind::Transfer, cccb::kTq3d, fwif::RogueFwifCmdTransfer::flags.offset, false},
};

// uAPI flag bit i of a type becomes firmware bit kFlagBits[type][i]; kNoBit: defined but not a firmware flag (PARTIAL_RENDER).
constexpr uint8_t kNoBit = 0xFF;
constexpr uint32_t kValidFlags[4] = {0x07, 0xFF, 0x03, 0x01};
constexpr uint8_t kFlagBits[4][8] = {
    {0, 1, 3, kNoBit, kNoBit, kNoBit, kNoBit, kNoBit},   // FIRST, LAST, SINGLE_CORE
    {3, 7, 8, 26, 19, 5, kNoBit, 15},                     // SINGLE_CORE, DEPTHBUFFER, STENCILBUFFER, PREVENT_CDM_OVERLAP, SCRATCHBUFFER,
                                                          // GET_VIS_RESULTS, PARTIAL_RENDER, DISABLE_PIXELMERGE
    {1, 5, kNoBit, kNoBit, kNoBit, kNoBit, kNoBit, kNoBit},   // PREVENT_ALL_OVERLAP, SINGLE_CORE
    {1, kNoBit, kNoBit, kNoBit, kNoBit, kNoBit, kNoBit, kNoBit},   // SINGLE_CORE
};

// One UFO a job waits for: a queue's timeline reaching a sequence number, or (job >= 0) the sequence number job `job` of this submission gets.
struct UfoRef {
  const PvrRogueQueue* queue = nullptr;
  uint64_t sequence = 0;
  int32_t job = -1;
};

struct Prepared {
  const TypeInfo* type = nullptr;
  PvrRogueContext* context = nullptr;
  PvrRogueQueue* queue = nullptr;
  PvrRogueHwrtSet* hwrt = nullptr;
  const PvrRogueZsBuffer* pr_buffers[kPrBufferKinds] = {};
  uint32_t command_type = 0;
  uint32_t command_bytes = 0;
  uint32_t job_id = 0;
  uint32_t ufo_first = 0, ufo_count = 0;      // in the UFO list (and 8 bytes each in the fence bytes)
  uint32_t cccb_first = 0, cccb_count = 0;    // in the CCCB command list
  bool pairs_with_next = false;               // a geometry job paired with the fragment job after it
  bool paired_with_previous = false;          // that fragment job
  uint64_t sequence = 0;
  uint8_t command[kLargestCommand] = {};
  uint8_t update[Ufo::kSize] = {};
};

uint32_t fence_commands(uint32_t ufos) { return (ufos + kMaxUfosPerCommand - 1) / kMaxUfosPerCommand; }

void put32(ByteView bytes, uint32_t offset, uint32_t value) { ByteWriter(bytes.subview(offset, 4)).le32(value); }

// The queues of a submission, locked in address order and unlocked in reverse when it goes out of scope.
class QueueLocks {
 public:
  explicit QueueLocks(allocators::IAllocator& allocator) : queues_(allocator) {}
  ~QueueLocks() {
    for (uint64_t i = locked_; i > 0; --i) queues_[i - 1]->lock().unlock();
  }
  QueueLocks(const QueueLocks&) = delete;
  QueueLocks& operator=(const QueueLocks&) = delete;

  [[nodiscard]] bool add(PvrRogueQueue* queue) {
    for (PvrRogueQueue* known : queues_) {
      if (known == queue) return true;
    }
    // Insertion in address order: a submission names few queues.
    uint64_t at = queues_.count();
    while (at > 0 && reinterpret_cast<uintptr_t>(queues_[at - 1]) > reinterpret_cast<uintptr_t>(queue)) --at;
    return queues_.insert(at, queue);
  }
  void lock_all() {
    for (PvrRogueQueue* queue : queues_) {
      queue->lock().lock();
      ++locked_;
    }
  }
  ArrayView<PvrRogueQueue* const> queues() const { return queues_.view(); }

 private:
  List<PvrRogueQueue*> queues_;
  uint64_t locked_ = 0;
};

constexpr uint32_t kMaxCleanupControls = Kick::cleanup_ctl_fw_addr.bytes / 4;   // the two PR buffers and the HWRT data
static_assert(kMaxCleanupControls == kPrBufferKinds + 1);

// The cleanup controls of one KICK: a fragment job's PR buffers, then its HWRT data (FirmwareServices section 2); a geometry job's HWRT data.
struct CleanupControls {
  uint32_t address[kMaxCleanupControls] = {};
  uint32_t count = 0;
};
CleanupControls cleanup_controls(const Prepared& p, uint32_t hwrt_index, bool with_hwrt) {
  CleanupControls out;
  if (!with_hwrt || !p.hwrt) return out;
  if (p.command_type != cccb::kGeom) {
    for (const PvrRogueZsBuffer* buffer : p.pr_buffers) {
      if (buffer) out.address[out.count++] = buffer->cleanup_fw_address();
    }
  }
  out.address[out.count++] = p.hwrt->cleanup_state_fw_address(hwrt_index);
  return out;
}

void put_kick(FwCommand& command, uint32_t base, const PvrRogueQueue& queue, uint32_t write_offset, uint32_t wrap_mask, const CleanupControls& cleanup) {
  command.set32(FwCommand::kPayload + base + Kick::context_fw_addr.offset, queue.common_context_fw_address());
  command.set32(FwCommand::kPayload + base + Kick::client_woff_update.offset, write_offset);
  command.set32(FwCommand::kPayload + base + Kick::client_wrap_mask_update.offset, wrap_mask);
  command.set32(FwCommand::kPayload + base + Kick::num_cleanup_ctl.offset, cleanup.count);
  for (uint32_t i = 0; i < cleanup.count; ++i) command.set32(FwCommand::kPayload + base + Kick::cleanup_ctl_fw_addr.offset + i * 4, cleanup.address[i]);
}

GpuStatus from_fw(FwStatus status) { return status == FwStatus::Busy ? GpuStatus::Busy : GpuStatus::Lost; }

}  // namespace

bool map_job_flags(JobType type, uint32_t flags, uint32_t* fw_flags) {
  const uint32_t index = static_cast<uint32_t>(type);
  if (index >= 4 || (flags & ~kValidFlags[index]) != 0) [[unlikely]] return false;
  uint32_t out = 0;
  for (uint32_t bit = 0; bit < 8; ++bit) {
    const uint8_t to = kFlagBits[index][bit];
    if (to == kNoBit) continue;
    out |= ((flags >> bit) & 1u) << to;
  }
  *fw_flags = out;
  return true;
}

GpuStatus submit_jobs(allocators::IAllocator& allocator, PvrRogueFwRuntime& runtime, const PvrRogueDeviceInfo& info, ArrayView<const JobDesc> jobs,
                      ArrayView<SubmittedJob> out, uint32_t* submitted) {
  *submitted = 0;
  if (jobs.empty() || out.size() < jobs.size() || jobs.size() > UINT32_MAX / 2) [[unlikely]] return GpuStatus::Invalid;
  const uint32_t count = static_cast<uint32_t>(jobs.size());

  // --- 1, 2: every job checked and its command built; the pairs found.
  List<Prepared> prepared(allocator);
  List<UfoRef> ufos(allocator);
  if (!prepared.reserve(count)) [[unlikely]] return GpuStatus::NoMemory;
  for (uint32_t i = 0; i < count; ++i) {
    const JobDesc& job = jobs[i];
    const uint32_t type_index = static_cast<uint32_t>(job.type);
    if (type_index >= 4) [[unlikely]] return GpuStatus::Invalid;
    Prepared* p = prepared.emplace_back();
    if (!p) [[unlikely]] return GpuStatus::NoMemory;
    p->type = &kTypes[type_index];
    if (!job.context || !job.context->ready() || job.context->type() != p->type->context) [[unlikely]] return GpuStatus::Invalid;
    p->context = job.context.get();
    p->queue = p->context->queue_for(p->type->queue);
    if (!p->queue) [[unlikely]] return GpuStatus::Invalid;
    uint32_t fw_flags = 0;
    if (!map_job_flags(job.type, job.flags, &fw_flags)) [[unlikely]] return GpuStatus::Invalid;
    if (p->type->hwrt) {
      if (!job.hwrt || !job.hwrt->ready() || job.hwrt_index >= PvrRogueHwrtSet::kRtData) [[unlikely]] return GpuStatus::Invalid;
      p->hwrt = job.hwrt.get();
    } else if (job.hwrt || job.hwrt_index != 0) [[unlikely]] {
      return GpuStatus::Invalid;
    }
    // Partial-render buffers (FirmwareServices section 2): geometry and fragment jobs only, created in the job's address space.
    for (uint32_t k = 0; k < kPrBufferKinds; ++k) {
      const SharedPointer<PvrRogueZsBuffer>& buffer = job.pr_buffers[k];
      if (!buffer) continue;
      if (!p->type->hwrt || !buffer->ready() || buffer->vm().get() != job.context->vm_reference().get()) [[unlikely]] return GpuStatus::Invalid;
      p->pr_buffers[k] = buffer.get();
    }
    p->command_type = p->type->command;
    if (job.type == JobType::Fragment && (job.flags & job_flags::kFragPartialRender) != 0) p->command_type = cccb::kFragPr;
    p->command_bytes = stream_dest_bytes(p->type->stream);
    const ByteView command = ByteView(p->command).first(p->command_bytes);
    if (process_stream(p->type->stream, info, job.stream, command) != GpuStatus::Ok) [[unlikely]] return GpuStatus::Invalid;
    // The fields the host owns: frame_num 0 (offset 0 of every command), the flags, the HWRT data.
    put32(command, 0, 0);
    put32(command, p->type->flags_offset, fw_flags);
    if (p->hwrt) put32(command, Shared::hwrt_data_fw_addr.offset, p->hwrt->rt_data_fw_address(job.hwrt_index));
    for (uint32_t k = 0; k < kPrBufferKinds; ++k) {
      if (p->pr_buffers[k]) put32(command, Shared::pr_buffer_fw_addr.offset + k * 4, p->pr_buffers[k]->fw_address());
    }
    p->job_id = job.job_id;

    // Pairing: a geometry job, then a fragment job on the same context and HWRT data.
    if (job.type == JobType::Fragment && i > 0) {
      Prepared& before = prepared[i - 1];
      const JobDesc& geom = jobs[i - 1];
      if (geom.type == JobType::Geometry && before.context == p->context && before.hwrt == p->hwrt && geom.hwrt_index == job.hwrt_index) {
        before.pairs_with_next = true;
        p->paired_with_previous = true;
      }
    }

    // The waits: dependencies on other queues not yet signalled, and a paired fragment job's wait for its geometry job.
    p->ufo_first = static_cast<uint32_t>(ufos.count());
    for (const JobDependency& dependency : job.dependencies) {
      if (!dependency.context || !dependency.context->ready()) [[unlikely]] return GpuStatus::Invalid;
      PvrRogueQueue* queue = dependency.context->queue_for(dependency.queue);
      if (!queue || dependency.sequence == 0 || dependency.sequence > queue->last_sequence()) [[unlikely]] return GpuStatus::Invalid;
      if (queue == p->queue || queue->fences().finished(dependency.sequence)) continue;   // ordered already, or done (a failed one too)
      if (!ufos.push_back(UfoRef{queue, dependency.sequence, -1})) [[unlikely]] return GpuStatus::NoMemory;
    }
    if (p->paired_with_previous && !ufos.push_back(UfoRef{prepared[i - 1].queue, 0, static_cast<int32_t>(i - 1)})) [[unlikely]] {
      return GpuStatus::NoMemory;
    }
    p->ufo_count = static_cast<uint32_t>(ufos.count()) - p->ufo_first;
  }

  // The CCCB commands of every job, their payloads in storage that stays where it is from here on.
  ByteBuffer fence_bytes(allocator);
  if (ufos.count() > UINT32_MAX / Ufo::kSize || !fence_bytes.put_zeros(ufos.count() * Ufo::kSize)) [[unlikely]] return GpuStatus::NoMemory;
  List<CccbCommand> commands(allocator);
  for (Prepared& p : prepared) {
    p.cccb_first = static_cast<uint32_t>(commands.count());
    const ByteView fences = fence_bytes.writable_view().subview(uint64_t{p.ufo_first} * Ufo::kSize, uint64_t{p.ufo_count} * Ufo::kSize);
    for (uint32_t c = 0; c < fence_commands(p.ufo_count); ++c) {
      const uint32_t first = c * kMaxUfosPerCommand;
      const uint32_t n = p.ufo_count - first < kMaxUfosPerCommand ? p.ufo_count - first : kMaxUfosPerCommand;
      // FENCE_PR and UPDATE carry job reference 0; the job command the job ID in both.
      if (!commands.push_back(CccbCommand{cccb::kFencePr, 0, 0, fences.subview(uint64_t{first} * Ufo::kSize, uint64_t{n} * Ufo::kSize)})) [[unlikely]] {
        return GpuStatus::NoMemory;
      }
    }
    if (!commands.push_back(CccbCommand{p.command_type, p.job_id, p.job_id, ConstByteView(p.command).first(p.command_bytes)}) ||
        !commands.push_back(CccbCommand{cccb::kUpdate, 0, 0, ConstByteView(p.update)})) [[unlikely]] {
      return GpuStatus::NoMemory;
    }
    p.cccb_count = static_cast<uint32_t>(commands.count()) - p.cccb_first;
  }
  auto job_commands = [&](const Prepared& p) { return commands.view().subview(p.cccb_first, p.cccb_count); };

  // --- 3: the queues locked, the contexts usable, room for every job.
  QueueLocks locks(allocator);
  for (Prepared& p : prepared) {
    if (!locks.add(p.queue)) [[unlikely]] return GpuStatus::NoMemory;
  }
  locks.lock_all();
  for (const Prepared& p : prepared) {
    if (p.context->faulty()) [[unlikely]] return GpuStatus::Faulted;
  }
  for (PvrRogueQueue* queue : locks.queues()) {
    uint32_t at = queue->cccb().write_offset();
    uint64_t needed = 0;
    for (const Prepared& p : prepared) {
      if (p.queue != queue) continue;
      const uint64_t bytes = PvrRogueCccb::job_bytes_at(at, job_commands(p), &at);
      if (bytes == 0) [[unlikely]] return GpuStatus::Invalid;   // a job larger than half the ring
      needed += bytes;
    }
    if (needed > queue->cccb().free_bytes()) return GpuStatus::NoSpace;   // earlier jobs have not been read yet: an ordinary outcome
  }

  // --- 4: written and kicked, one job (or one pair) at a time.
  const ByteView fences = fence_bytes.writable_view();
  auto fill = [&](Prepared& p) {
    p.sequence = p.queue->last_sequence() + 1;   // taken for real once its KICK is in (the queue lock is held)
    for (uint32_t u = 0; u < p.ufo_count; ++u) {
      const UfoRef& ref = ufos[p.ufo_first + u];
      const Prepared* owner = ref.job >= 0 ? &prepared[static_cast<uint32_t>(ref.job)] : nullptr;
      const uint64_t sequence = owner ? owner->sequence : ref.sequence;
      const uint32_t at = (p.ufo_first + u) * Ufo::kSize;
      put32(fences, at + Ufo::addr.offset, owner ? owner->queue->timeline_fw_address() : ref.queue->timeline_fw_address());
      put32(fences, at + Ufo::value.offset, static_cast<uint32_t>(sequence));
    }
    put32(ByteView(p.update), Ufo::addr.offset, p.queue->timeline_fw_address());
    put32(ByteView(p.update), Ufo::value.offset, static_cast<uint32_t>(p.sequence));
    if (p.pairs_with_next) {
      const ByteView command = ByteView(p.command).first(p.command_bytes);
      put32(command, Geom::partial_render_geom_frag_fence.offset + Ufo::addr.offset, p.queue->timeline_fw_address());
      put32(command, Geom::partial_render_geom_frag_fence.offset + Ufo::value.offset, static_cast<uint32_t>(p.sequence - 1));
    }
  };
  for (uint32_t i = 0; i < count; ++i) {
    Prepared& first = prepared[i];
    Prepared* second = first.pairs_with_next ? &prepared[i + 1] : nullptr;
    fill(first);
    if (second) fill(*second);
    const uint32_t start_first = first.queue->cccb().write_offset();
    const uint32_t start_second = second ? second->queue->cccb().write_offset() : 0;
    GpuStatus written = first.queue->cccb().write_job(job_commands(first));
    if (written == GpuStatus::Ok && second) written = second->queue->cccb().write_job(job_commands(*second));
    if (written != GpuStatus::Ok) [[unlikely]] {
      first.queue->cccb().rewind(start_first);
      if (second) second->queue->cccb().rewind(start_second);
      return written;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the commands are in memory before the KICK publishes them
    FwCommand kick(second ? kccb::kCombinedGeomFragKick : kccb::kKick);
    put_kick(kick, 0, *first.queue, first.queue->cccb().write_offset(), first.queue->cccb().wrap_mask(), cleanup_controls(first, jobs[i].hwrt_index, true));
    if (second) {
      put_kick(kick, Combined::frag_cmd_kick_data.offset, *second->queue, second->queue->cccb().write_offset(), second->queue->cccb().wrap_mask(),
               cleanup_controls(*second, jobs[i + 1].hwrt_index, second->command_type != cccb::kFragPr));
    }
    const FwStatus sent = runtime.send(kick, nullptr);
    if (sent != FwStatus::Ok) [[unlikely]] {
      first.queue->cccb().rewind(start_first);
      if (second) second->queue->cccb().rewind(start_second);
      return from_fw(sent);
    }
    out[i] = SubmittedJob{first.queue, first.queue->next_sequence()};
    ++*submitted;
    if (second) {
      out[i + 1] = SubmittedJob{second->queue, second->queue->next_sequence()};
      ++*submitted;
      ++i;
    }
  }
  return GpuStatus::Ok;
}

}  // namespace hardware::pvr_rogue
