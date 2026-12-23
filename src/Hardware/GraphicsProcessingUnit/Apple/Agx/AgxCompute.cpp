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

#include "AgxCompute.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {
namespace M = fw::microseq;
namespace C = fw::compute;
namespace J = fw::job;

bool is_g14x(fw::Combination c) { return c == fw::Combination::G14X_V13_5; }

}  // namespace

AgxComputeCommand agx_decode_compute_command(ConstByteView payload) {
  uint8_t bytes[compute::kUserCommandBytes] = {};
  const uint64_t take = payload.size() < sizeof(bytes) ? payload.size() : sizeof(bytes);
  (void)ByteView(bytes, sizeof(bytes)).copy_from(payload.first(take));
  ByteReader r(ConstByteView(bytes, sizeof(bytes)));
  AgxComputeCommand command;
  command.flags = r.le32();
  command.sampler_count = r.le32();
  command.cdm_ctrl_stream_base = r.le64();
  command.cdm_ctrl_stream_end = r.le64();
  command.sampler_heap = r.le64();
  command.helper.binary = r.le32();
  command.helper.cfg = r.le32();
  command.helper.data = r.le64();
  command.ts_start_handle = r.le32();
  command.ts_start_offset = r.le32();
  command.ts_end_handle = r.le32();
  command.ts_end_offset = r.le32();
  return command;
}

Status agx_validate_compute_command(const AgxComputeCommand& command) {
  if (command.flags != 0) [[unlikely]] return Status::Invalid;
  return Status::Ok;
}

void AgxComputeJob::release() {
  if (run_.valid()) (void)space_.free(AgxKernelHeap::GpuReadOnly, run_.gpu);
  if (microsequence_.valid()) (void)space_.free(AgxKernelHeap::Private, microsequence_.gpu);
  if (timestamps_.valid()) (void)space_.free(AgxKernelHeap::Shared, timestamps_.gpu);
  if (preempt_.valid()) (void)vm_.free(AgxVmHeap::GpuShared, preempt_.gpu);
  run_ = microsequence_ = timestamps_ = preempt_ = AgxAllocation();
  microsequence_bytes_ = 0;
}

uint64_t AgxComputeJob::start_time() const {
  if (!timestamps_.valid()) [[unlikely]] return 0;
  AgxFwView t(timestamps_.cpu, J::JobTimestamps::kLayout, combination_);
  return t.load64(J::JobTimestamps::start);
}

uint64_t AgxComputeJob::end_time() const {
  if (!timestamps_.valid()) [[unlikely]] return 0;
  AgxFwView t(timestamps_.cpu, J::JobTimestamps::kLayout, combination_);
  return t.load64(J::JobTimestamps::end);
}

Status AgxComputeJob::build(const AgxComputeInputs& inputs) {
  if (built() || inputs.command == nullptr || inputs.event.slot >= event::kSlots || inputs.event.queue_info_gpu == 0 || inputs.notifier_gpu == 0 ||
      inputs.compute_preempt1_size == 0) [[unlikely]]
    return Status::Invalid;
  const Status valid = agx_validate_compute_command(*inputs.command);
  if (valid != Status::Ok) [[unlikely]] return valid;
  const fw::Combination c = combination_;
  Status status = vm_.allocate(AgxVmHeap::GpuShared, uint64_t{inputs.compute_preempt1_size} + compute::kPreemptExtraBytes, AgxHeap::kGranule, &preempt_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Shared, J::JobTimestamps::kLayout.bytes(c), AgxHeap::kGranule, &timestamps_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::GpuReadOnly, C::RunCompute::kLayout.bytes(c), AgxHeap::kGranule, &run_);
  AgxMicrosequenceBuilder builder(c);
  if (status == Status::Ok) status = build_microsequence(inputs, builder);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Private, builder.size(), AgxHeap::kGranule, &microsequence_);
  if (status == Status::Ok) status = builder.copy_to(microsequence_.cpu);
  if (status == Status::Ok) {
    microsequence_bytes_ = builder.size();
    status = write_run(inputs);
  }
  if (status != Status::Ok) [[unlikely]] {
    release();
    return status;
  }
  return Status::Ok;
}

Status AgxComputeJob::build_microsequence(const AgxComputeInputs& inputs, AgxMicrosequenceBuilder& builder) const {
  const fw::Combination c = combination_;
  const uint64_t run = run_.gpu;
  bool absent = false;   // a RunCompute field this combination lacks (a pointer to it would point elsewhere)
  const auto at = [&](const fw::Field& field) -> uint64_t {
    if (!field.present(c)) [[unlikely]] {
      absent = true;
      return 0;
    }
    return run + field.at(c);
  };
  const bool g14x = is_g14x(c);
  const AgxEventInfo& ev = inputs.event;

  uint32_t start = 0;
  AgxFwView op = builder.add<M::StartCompute>(&start);
  op.set(M::StartCompute::header, microseq::kOpStartCompute);
  op.set(M::StartCompute::unk_pointer, at(C::RunCompute::unk_pointee));
  if (g14x) {
    op.set(M::StartCompute::job_params1, 0);
    op.set(M::StartCompute::registers, at(C::RunCompute::registers));
  } else {
    op.set(M::StartCompute::job_params1, at(C::RunCompute::job_params1));
  }
  op.set(M::StartCompute::stats, inputs.stats_gpu);
  op.set(M::StartCompute::work_queue, ev.queue_info_gpu);
  op.set(M::StartCompute::vm_slot, inputs.vm_slot);
  op.set(M::StartCompute::unk_28, 1);
  op.set(M::StartCompute::event_generation, inputs.queue_id);
  op.set(M::StartCompute::event_seq, ev.event_seq);
  op.set(M::StartCompute::unk_38, 0);
  op.set(M::StartCompute::job_params2, at(C::RunCompute::job_params2));
  op.set(M::StartCompute::unk_44, 0);
  op.set(M::StartCompute::uuid, 0);
  if (inputs.attachments != nullptr) {
    AgxFwView list = op.sub<M::Attachments>(M::StartCompute::attachments);
    agx_write_attachments(list, *inputs.attachments);
    op.absorb(list);
  }
  op.set(M::StartCompute::padding, 0);
  if (op.has(M::StartCompute::unk_flag)) {
    op.set(M::StartCompute::unk_flag, at(C::RunCompute::unk_flag));
    op.set(M::StartCompute::counter, inputs.counter);
    op.set(M::StartCompute::notifier_buf, inputs.notifier_buf_gpu);
  }
  builder.absorb(op);

  // The Timestamp pair only when the command names user timestamp objects (10.11).
  const auto timestamp = [&](bool start_op) {
    AgxFwView ts = builder.add<M::Timestamp>();
    ts.set(M::Timestamp::header, microseq::timestamp_header(start_op));
    ts.set(M::Timestamp::command_time, at(C::RunCompute::command_time));
    ts.set(M::Timestamp::ts_pointers, at(C::RunCompute::timestamp_pointers));
    ts.set(M::Timestamp::update_ts, at(C::RunCompute::timestamp_pointers) + (start_op ? J::TimestampPointers::start_addr.at(c) : J::TimestampPointers::end_addr.at(c)));
    ts.set(M::Timestamp::work_queue, ev.queue_info_gpu);
    ts.set(M::Timestamp::user_ts_pointers, at(C::RunCompute::user_timestamp_pointers));
    if (ts.has(M::Timestamp::unk_ts)) ts.set(M::Timestamp::unk_ts, at(C::RunCompute::context_store_req));
    ts.set(M::Timestamp::uuid, 0);
    ts.set(M::Timestamp::unk_30_padding, 0);
    builder.absorb(ts);
  };
  const bool timestamps = inputs.user_timestamps.any();
  if (timestamps) timestamp(true);
  if (g14x) {
    AgxFwView wait = builder.add<M::WaitForIdle2>();
    wait.set(M::WaitForIdle2::header, microseq::kWaitForIdle2Header);
    builder.absorb(wait);
  } else {
    AgxFwView wait = builder.add<M::WaitForIdle>();
    wait.set(M::WaitForIdle::header, microseq::wait_for_idle_header(microseq::Pipe::Compute));
    builder.absorb(wait);
  }
  if (timestamps) timestamp(false);

  const int32_t restart = builder.offset_to(start);
  AgxFwView fin = builder.add<M::FinalizeCompute>();
  fin.set(M::FinalizeCompute::header, microseq::kOpFinalizeCompute);
  fin.set(M::FinalizeCompute::stats, inputs.stats_gpu);
  fin.set(M::FinalizeCompute::work_queue, ev.queue_info_gpu);
  fin.set(M::FinalizeCompute::vm_slot, inputs.vm_slot);
  if (fin.has(M::FinalizeCompute::unk_18)) fin.set(M::FinalizeCompute::unk_18, 0);
  fin.set(M::FinalizeCompute::job_params2, at(C::RunCompute::job_params2));
  fin.set(M::FinalizeCompute::uuid, 0);
  fin.set(M::FinalizeCompute::fw_stamp, ev.fw_stamp_gpu);
  fin.set(M::FinalizeCompute::stamp_value, ev.completion());
  fin.set_signed(M::FinalizeCompute::restart_branch_offset, restart);
  fin.set(M::FinalizeCompute::has_attachments, inputs.attachments != nullptr && inputs.attachments->count > 0 ? 1 : 0);
  if (fin.has(M::FinalizeCompute::unk_flag)) fin.set(M::FinalizeCompute::unk_flag, at(C::RunCompute::unk_flag));
  builder.absorb(fin);

  AgxFwView retire = builder.add<M::RetireStamp>();
  retire.set(M::RetireStamp::header, microseq::kRetireStampHeader);
  builder.absorb(retire);
  return builder.ok() && !absent ? Status::Ok : Status::Invalid;
}

Status AgxComputeJob::write_run(const AgxComputeInputs& inputs) {
  const fw::Combination c = combination_;
  const AgxComputeCommand& cmd = *inputs.command;
  const uint64_t preempt = preempt_.gpu;
  const uint64_t preempt2 = preempt + inputs.compute_preempt1_size, preempt3 = preempt2 + 8, preempt4 = preempt3 + 8, preempt5 = preempt4 + 8;
  AgxFwView run(run_.cpu, C::RunCompute::kLayout, c);
  run.set(C::RunCompute::tag, job::kTagRunCompute);
  if (run.has(C::RunCompute::counter)) run.set(C::RunCompute::counter, inputs.counter);
  run.set(C::RunCompute::unk_4, 0);
  run.set(C::RunCompute::vm_slot, inputs.vm_slot);
  run.set(C::RunCompute::notifier, inputs.notifier_gpu);
  run.set(C::RunCompute::unk_pointee, 0);
  if (is_g14x(c)) {
    // 14.3: the twelve registers, in the driver's order.
    AgxRegisterList list;
    list.add(0x1a510, preempt);
    list.add(0x1a420, cmd.cdm_ctrl_stream_base);
    list.add(0x1a4d0, preempt2);
    list.add(0x1a4d8, preempt3);
    list.add(0x1a4e0, preempt4);
    list.add(0x1a4e8, preempt5);
    list.add(0x10071, inputs.usc_exec_base);   // USC_EXEC_BASE_CP
    list.add(0x11841, cmd.helper.binary);
    list.add(0x11849, cmd.helper.data);
    list.add(0x11f81, cmd.helper.cfg);
    list.add(0x1a440, compute::kG14xUnk);
    list.add(0x12091, 0);
    AgxFwView registers = run.sub<J::RegisterArray>(C::RunCompute::registers);
    const Status written = list.write(registers, run_.gpu + run.offset_of(C::RunCompute::registers));
    run.absorb(registers);
    if (written != Status::Ok) [[unlikely]] return written;
  } else {
    AgxFwView p1 = run.sub<C::JobParameters1>(C::RunCompute::job_params1);
    p1.set(C::JobParameters1::preempt_buf1, preempt);
    p1.set(C::JobParameters1::cdm_ctrl_stream_base, cmd.cdm_ctrl_stream_base);
    p1.set(C::JobParameters1::preempt_buf2, preempt2);
    p1.set(C::JobParameters1::preempt_buf3, preempt3);
    p1.set(C::JobParameters1::preempt_buf4, preempt4);
    p1.set(C::JobParameters1::preempt_buf5, preempt5);
    p1.set(C::JobParameters1::usc_exec_base_cp, inputs.usc_exec_base);
    p1.set(C::JobParameters1::unk_38, compute::kUnk38);
    p1.set(C::JobParameters1::helper_program, cmd.helper.binary);
    p1.set(C::JobParameters1::unk_44, 0);
    p1.set(C::JobParameters1::helper_arg, cmd.helper.data);
    p1.set(C::JobParameters1::helper_cfg, cmd.helper.cfg);
    p1.set(C::JobParameters1::unk_54, 0);
    p1.set(C::JobParameters1::unk_58, 1);
    p1.set(C::JobParameters1::unk_5c, 0);
    p1.set(C::JobParameters1::iogpu_unk_40, 0);
    run.absorb(p1);
  }
  run.set(C::RunCompute::microsequence, microsequence_.gpu);
  run.set(C::RunCompute::microsequence_size, microsequence_bytes_);
  AgxFwView p2 = run.sub<C::JobParameters2>(C::RunCompute::job_params2);
  if (p2.has(C::JobParameters2::unk_0_0)) p2.set(C::JobParameters2::unk_0_0, 0);
  p2.set(C::JobParameters2::preempt_buf1, preempt);
  p2.set(C::JobParameters2::cdm_ctrl_stream_end, cmd.cdm_ctrl_stream_end);
  p2.set(C::JobParameters2::unk_g14x, is_g14x(c) ? compute::kG14xUnk : 0);
  p2.set(C::JobParameters2::unk_58, 0);
  if (p2.has(C::JobParameters2::unk_5c)) p2.set(C::JobParameters2::unk_5c, 0);
  run.absorb(p2);
  AgxFwView encoder = run.sub<J::EncoderParams>(C::RunCompute::encoder_params);
  agx_write_encoder_params(encoder, cmd.sampler_heap, cmd.sampler_count);
  run.absorb(encoder);
  AgxFwView meta = run.sub<J::JobMeta>(C::RunCompute::meta);
  agx_write_job_meta(meta, inputs.event, inputs.flush_stamps, 0);
  run.absorb(meta);
  run.set(C::RunCompute::command_time, 0);
  AgxFwView pointers = run.sub<J::TimestampPointers>(C::RunCompute::timestamp_pointers);
  agx_write_timestamp_pointers(pointers, timestamps_.gpu + J::JobTimestamps::start.at(c), timestamps_.gpu + J::JobTimestamps::end.at(c));
  run.absorb(pointers);
  AgxFwView user = run.sub<J::TimestampPointers>(C::RunCompute::user_timestamp_pointers);
  agx_write_timestamp_pointers(user, inputs.user_timestamps.start, inputs.user_timestamps.end);
  run.absorb(user);
  run.set(C::RunCompute::client_sequence, inputs.queue_id & 0xff);
  run.set(C::RunCompute::unk_2d4, 0);
  run.set(C::RunCompute::unk_2d8, 0);
  if (run.has(C::RunCompute::context_store_req)) {
    run.set(C::RunCompute::context_store_req, 0);
    run.set(C::RunCompute::context_store_compl, 0);
    run.set(C::RunCompute::unk_flag, 0);
  }
  return run.ok() ? Status::Ok : Status::Invalid;
}

}  // namespace hardware::agx
