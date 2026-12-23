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

#include "AgxRender.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::agx {

namespace {
namespace M = fw::microseq;
namespace V = fw::vertex;
namespace F = fw::fragment;
namespace J = fw::job;
namespace W = fw::workqueue;
namespace B = fw::buffer;

bool is_g14x(fw::Combination c) { return c == fw::Combination::G14X_V13_5; }
bool is_g13(fw::Combination c) { return c == fw::Combination::G13_V12_3 || c == fw::Combination::G13_V13_5; }

constexpr uint32_t div_ceil(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }
constexpr uint32_t log2_samples(uint32_t samples) { return samples == 4 ? 2 : samples == 2 ? 1 : 0; }

AgxZlsBuffer read_zls(ByteReader& r) {
  AgxZlsBuffer z;
  z.base = r.le64();
  z.comp_base = r.le64();
  z.stride = r.le32();
  z.comp_stride = r.le32();
  return z;
}
AgxBgEot read_bg_eot(ByteReader& r) {
  AgxBgEot b;
  b.usc = r.le32();
  b.rsrc_spec = r.le32();
  return b;
}
AgxHelperProgram read_helper(ByteReader& r) {
  AgxHelperProgram h;
  h.binary = r.le32();
  h.cfg = r.le32();
  h.data = r.le64();
  return h;
}

void write_bg(AgxFwView& parent, const fw::Field& field, const AgxBgEot& program) {
  AgxFwView bg = parent.sub<F::BackgroundProgram>(field);
  bg.set(F::BackgroundProgram::rsrc_spec, program.rsrc_spec);
  bg.set(F::BackgroundProgram::address, program.usc);
  parent.absorb(bg);
}
void write_eot(AgxFwView& parent, const fw::Field& field, const AgxBgEot& program) {
  AgxFwView eot = parent.sub<F::EotProgram>(field);
  eot.set(F::EotProgram::rsrc_spec, program.rsrc_spec);
  eot.set(F::EotProgram::address, program.usc);
  parent.absorb(eot);
}
void write_array_addr(AgxFwView& parent, const fw::Field& field, uint64_t pointer) {
  AgxFwView a = parent.sub<F::ArrayAddr>(field);
  a.set(F::ArrayAddr::ptr, pointer);
  a.set(F::ArrayAddr::unk_padding, 0);
  parent.absorb(a);
}
void write_aux_fb_info(AgxFwView& parent, const fw::Field& field, uint32_t isp_ctl, const AgxRenderCommand& cmd) {
  AgxFwView aux = parent.sub<F::AuxFBInfo>(field);
  aux.set(F::AuxFBInfo::isp_ctl, isp_ctl);
  aux.set(F::AuxFBInfo::unk2, 0);
  aux.set(F::AuxFBInfo::width, cmd.width);
  aux.set(F::AuxFBInfo::height, cmd.height);
  if (aux.has(F::AuxFBInfo::unk3)) aux.set(F::AuxFBInfo::unk3, render::kAuxFbUnk3);
  parent.absorb(aux);
}

// The scene's addresses the commands name (10.13 table; the reference's Scene accessors).
struct ScenePointers {
  uint64_t info = 0, scene = 0, kernel_buffer = 0, tilemap = 0, heapmeta = 0, layermeta = 0, tpc = 0;
  uint64_t preempt1 = 0, preempt2 = 0, preempt3 = 0;
  bool clustered = false;
  uint64_t cluster_tilemaps = 0, cluster_layermeta = 0, meta[4] = {};   // 0 without clustering
};
ScenePointers scene_pointers(const AgxRenderInputs& in) {
  ScenePointers p;
  const AgxScene& s = *in.scene;
  p.info = in.binding.info_gpu;
  p.scene = s.scene_gpu();
  p.kernel_buffer = in.heap->kernel_buffer_gpu();
  p.tilemap = s.tilemap_gpu();
  p.heapmeta = s.heap_meta_gpu();
  p.layermeta = s.heap_meta_gpu() + render::kLayerMetaOffset;
  p.tpc = s.tpc_gpu();
  p.preempt1 = s.preempt_gpu();
  p.preempt2 = s.preempt_gpu() + s.preempt2_offset();
  p.preempt3 = s.preempt_gpu() + s.preempt3_offset();
  p.clustered = s.cluster_meta_gpu() != 0;
  if (p.clustered) {
    p.cluster_tilemaps = s.cluster_tilemaps_gpu();
    p.cluster_layermeta = s.cluster_meta_gpu();
    for (uint32_t n = 0; n < 4; ++n) p.meta[n] = s.cluster_meta_gpu() + s.meta_offset(n + 1);
  }
  return p;
}

}  // namespace

AgxRenderCommand agx_decode_render_command(ConstByteView payload) {
  uint8_t bytes[render::kUserCommandBytes] = {};
  const uint64_t take = payload.size() < sizeof(bytes) ? payload.size() : sizeof(bytes);
  (void)ByteView(bytes, sizeof(bytes)).copy_from(payload.first(take));
  ByteReader r(ConstByteView(bytes, sizeof(bytes)));
  AgxRenderCommand c;
  c.flags = r.le32();
  c.isp_zls_pixels = r.le32();
  c.vdm_ctrl_stream_base = r.le64();
  c.vertex_helper = read_helper(r);
  c.fragment_helper = read_helper(r);
  c.isp_scissor_base = r.le64();
  c.isp_dbias_base = r.le64();
  c.isp_oclqry_base = r.le64();
  c.depth = read_zls(r);
  c.stencil = read_zls(r);
  c.zls_ctrl = r.le64();
  c.ppp_multisamplectl = r.le64();
  c.sampler_heap = r.le64();
  c.ppp_ctrl = r.le32();
  c.width = r.le16();
  c.height = r.le16();
  c.layers = r.le16();
  c.sampler_count = r.le16();
  c.utile_width = r.u8();
  c.utile_height = r.u8();
  c.samples = r.u8();
  c.sample_size = r.u8();
  c.isp_merge_upper_x = r.le32();
  c.isp_merge_upper_y = r.le32();
  c.bg = read_bg_eot(r);
  c.eot = read_bg_eot(r);
  c.partial_bg = read_bg_eot(r);
  c.partial_eot = read_bg_eot(r);
  c.isp_bgobjdepth = r.le32();
  c.isp_bgobjvals = r.le32();
  for (uint32_t& word : c.ts_vertex) word = r.le32();
  for (uint32_t& word : c.ts_fragment) word = r.le32();
  return c;
}

Status agx_validate_render_command(const AgxRenderCommand& command, uint32_t chip_clusters, bool g14x, AgxTileInfo* info) {
  *info = AgxTileInfo();
  if ((command.flags & ~tiling::kKnownFlags) != 0) [[unlikely]] return Status::Invalid;
  AgxTilingInputs t;
  t.width = command.width;
  t.height = command.height;
  t.layers = command.layers;
  t.utile_width = command.utile_width;
  t.utile_height = command.utile_height;
  t.samples = command.samples;
  t.flags = command.flags;
  t.chip_clusters = chip_clusters;
  t.g14x = g14x;
  return agx_tile_info(t, info);
}

AgxRenderDerived agx_render_derived(const AgxRenderCommand& cmd, const AgxTileInfo& info, const ChipConfig& chip, fw::Combination c) {
  AgxRenderDerived d;
  const bool g14x = is_g14x(c), g13 = is_g13(c);
  d.clustering = info.clusters > 1;
  d.tile_config = render::kTileConfig | (info.layers > 1 ? render::kTileConfigLayers : 0) |
                  ((cmd.flags & tiling::kFlagProcessEmptyTiles) != 0 ? render::kTileConfigEmptyTiles : 0);
  d.utile_config = (uint32_t{cmd.utile_width} / 16) << 12 | (uint32_t{cmd.utile_height} / 16) << 14 | log2_samples(cmd.samples);
  d.blocks_per_utile = div_ceil(uint32_t{cmd.sample_size} * cmd.utile_width * cmd.utile_height * cmd.samples, 2048);
  d.isp_mtile_size = info.utiles_per_mtile_y | info.utiles_per_mtile_x << 16;
  d.isp_ctl = render::kIspCtl | (cmd.flags & tiling::kFlagDbiasIsInt);
  d.load_bgobjvals = cmd.isp_bgobjvals | (g13 ? render::kG13BgObjVals : 0);
  d.g14_unk = g13 ? 0 : render::kG14Unk;
  // The tiling control is the chip's on G13 and G14X (the G14 structures have no use for it), OR 1 without clustering.
  d.tiling_control = chip.tiling_control | (d.clustering ? 0 : render::kTilingControlNoClustering);
  d.tiling_control_2 = g14x ? render::kG14xTilingControl2 : 0;
  d.vtx_unk_f0 = g14x ? render::kUnk1C : render::kUnk1C + ((uint64_t{info.meta1_blocks} + 3) & ~uint64_t{3});
  d.frg_tilecfg = 0x36011ull | uint64_t{info.tiles_x - 1} << 44 | uint64_t{info.tiles_y - 1} << 53 | 0x2000000000ull |
                  (info.layers > 1 ? 0x100000000ull : 0) | uint64_t{d.utile_config & 0xf000} << 28;
  return d;
}

Status agx_write_barrier(AgxFwView& b, uint64_t wait_stamp_gpu, uint32_t wait_value, uint32_t wait_slot, uint32_t stamp_self, uint32_t uuid,
                         uint32_t internal_type) {
  b.set(W::Barrier::tag, job::kTagBarrier);
  b.set(W::Barrier::wait_stamp, wait_stamp_gpu);
  b.set(W::Barrier::wait_value, wait_value);
  b.set(W::Barrier::wait_slot, wait_slot);
  b.set(W::Barrier::stamp_self, stamp_self);
  b.set(W::Barrier::uuid, uuid);
  b.set(W::Barrier::external_barrier, 0);
  b.set(W::Barrier::internal_barrier_type, internal_type);
  return b.ok() ? Status::Ok : Status::Invalid;
}

void AgxRenderJob::release() {
  const struct {
    AgxAllocation* allocation;
    AgxKernelHeap heap;
  } owned[] = {{&run_vertex_, AgxKernelHeap::GpuReadOnly},   {&run_fragment_, AgxKernelHeap::GpuReadOnly},   {&barrier_, AgxKernelHeap::GpuReadOnly},
               {&init_buffer_, AgxKernelHeap::GpuReadOnly},  {&vertex_sequence_, AgxKernelHeap::Private},     {&fragment_sequence_, AgxKernelHeap::Private},
               {&timestamps_, AgxKernelHeap::Shared}};
  for (const auto& entry : owned) {
    if (entry.allocation->valid()) (void)space_.free(entry.heap, entry.allocation->gpu);
    *entry.allocation = AgxAllocation();
  }
  vertex_sequence_bytes_ = fragment_sequence_bytes_ = 0;
}

uint64_t AgxRenderJob::time(bool fragment, bool end) const {
  if (!timestamps_.valid()) [[unlikely]] return 0;
  AgxFwView t(timestamps_.cpu, J::RenderTimestamps::kLayout, combination_);
  AgxFwView pass = t.sub<J::JobTimestamps>(fragment ? J::RenderTimestamps::frag : J::RenderTimestamps::vtx);
  return pass.load64(end ? J::JobTimestamps::end : J::JobTimestamps::start);
}

AgxQueuedCommand AgxRenderJob::vertex_queued(uint64_t cookie, ArrayView<const uint64_t> barriers) const {
  AgxQueuedCommand q;
  q.gpu = run_vertex_.gpu;
  q.cookie = cookie;
  for (const uint64_t barrier : barriers) {
    if (q.prefix_count >= AgxQueuedCommand::kMaxPrefix - 1) [[unlikely]] break;   // room for InitBuffer stays
    q.prefix[q.prefix_count++] = barrier;
  }
  if (init_buffer_.valid()) q.prefix[q.prefix_count++] = init_buffer_.gpu;
  return q;
}

AgxQueuedCommand AgxRenderJob::fragment_queued(uint64_t cookie) const {
  AgxQueuedCommand q;
  q.gpu = run_fragment_.gpu;
  q.cookie = cookie;
  q.prefix[0] = barrier_.gpu;
  q.prefix_count = 1;
  return q;
}

Status AgxRenderJob::build(const AgxRenderInputs& in) {
  if (built() || in.command == nullptr || in.tiling == nullptr || in.chip == nullptr || in.heap == nullptr || in.scene == nullptr ||
      !in.scene->created() || in.binding.slot >= tvb::kSlots || in.binding.info_gpu == 0 || in.vertex_event.slot >= event::kSlots ||
      in.fragment_event.slot >= event::kSlots || in.vertex_event.queue_info_gpu == 0 || in.fragment_event.queue_info_gpu == 0 ||
      in.notifier_gpu == 0) [[unlikely]]
    return Status::Invalid;
  const fw::Combination c = combination_;
  const AgxRenderDerived d = agx_render_derived(*in.command, *in.tiling, *in.chip, c);
  Status status = space_.allocate(AgxKernelHeap::Shared, J::RenderTimestamps::kLayout.bytes(c), AgxHeap::kGranule, &timestamps_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::GpuReadOnly, V::RunVertex::kLayout.bytes(c), AgxHeap::kGranule, &run_vertex_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::GpuReadOnly, F::RunFragment::kLayout.bytes(c), AgxHeap::kGranule, &run_fragment_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::GpuReadOnly, W::Barrier::kLayout.bytes(c), AgxHeap::kGranule, &barrier_);
  if (status == Status::Ok && in.binding.init_buffer)
    status = space_.allocate(AgxKernelHeap::GpuReadOnly, B::InitBuffer::kLayout.bytes(c), AgxHeap::kGranule, &init_buffer_);
  AgxMicrosequenceBuilder vertex(c), fragment(c);
  if (status == Status::Ok) status = build_vertex_sequence(in, d, vertex);
  if (status == Status::Ok) status = build_fragment_sequence(in, fragment);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Private, vertex.size(), AgxHeap::kGranule, &vertex_sequence_);
  if (status == Status::Ok) status = space_.allocate(AgxKernelHeap::Private, fragment.size(), AgxHeap::kGranule, &fragment_sequence_);
  if (status == Status::Ok) status = vertex.copy_to(vertex_sequence_.cpu);
  if (status == Status::Ok) status = fragment.copy_to(fragment_sequence_.cpu);
  if (status == Status::Ok) {
    vertex_sequence_bytes_ = vertex.size();
    fragment_sequence_bytes_ = fragment.size();
    status = write_vertex(in, d);
  }
  if (status == Status::Ok) status = write_fragment(in, d);
  if (status == Status::Ok) status = write_barrier(in);
  if (status == Status::Ok && init_buffer_.valid()) {
    AgxFwView init(init_buffer_.cpu, B::InitBuffer::kLayout, c);
    agx_write_init_buffer(init, in.vm_slot, in.binding, in.vertex_event.completion());
    if (!init.ok()) [[unlikely]] status = Status::Invalid;
  }
  if (status != Status::Ok) [[unlikely]] {
    release();
    return status;
  }
  return Status::Ok;
}

Status AgxRenderJob::write_barrier(const AgxRenderInputs& in) {
  // 13.3: the fragment pass waits for this render's vertex pass; uuid_3d 0, internal type 0.
  AgxFwView b(barrier_.cpu, W::Barrier::kLayout, combination_);
  return agx_write_barrier(b, in.vertex_event.fw_stamp_gpu, in.vertex_event.completion(), in.vertex_event.slot, in.fragment_event.completion(), 0, 0);
}

Status AgxRenderJob::build_vertex_sequence(const AgxRenderInputs& in, const AgxRenderDerived& d, AgxMicrosequenceBuilder& builder) const {
  const fw::Combination c = combination_;
  const uint64_t run = run_vertex_.gpu;
  bool absent = false;
  const auto at = [&](const fw::Field& field) -> uint64_t {
    if (!field.present(c)) [[unlikely]] {
      absent = true;
      return 0;
    }
    return run + field.at(c);
  };
  const bool g14x = is_g14x(c);
  const AgxEventInfo& ev = in.vertex_event;
  const ScenePointers sp = scene_pointers(in);

  uint32_t start = 0;
  AgxFwView op = builder.add<M::StartVertex>(&start);
  op.set(M::StartVertex::header, microseq::kOpStartVertex);
  if (g14x) {
    op.set(M::StartVertex::tiling_params, 0);
    op.set(M::StartVertex::job_params1, 0);
    op.set(M::StartVertex::registers, at(V::RunVertex::registers));
  } else {
    op.set(M::StartVertex::tiling_params, at(V::RunVertex::tiling_params));
    op.set(M::StartVertex::job_params1, at(V::RunVertex::job_params1));
  }
  op.set(M::StartVertex::buffer, sp.info);
  op.set(M::StartVertex::scene, sp.scene);
  op.set(M::StartVertex::stats, in.vertex_stats_gpu);
  op.set(M::StartVertex::work_queue, ev.queue_info_gpu);
  op.set(M::StartVertex::vm_slot, in.vm_slot);
  op.set(M::StartVertex::unk_38, 1);
  op.set(M::StartVertex::event_generation, in.queue_id);
  op.set(M::StartVertex::buffer_slot, in.binding.slot);
  op.set(M::StartVertex::unk_44, 0);
  op.set(M::StartVertex::event_seq, ev.event_seq);
  op.set(M::StartVertex::unk_50, 0);
  op.set(M::StartVertex::unk_pointer, at(V::RunVertex::unk_pointee));
  op.set(M::StartVertex::unk_job_buf, at(V::RunVertex::unk_buf_0));
  op.set(M::StartVertex::unk_64, 0);
  op.set(M::StartVertex::unk_68, 0);   // unk1
  op.set(M::StartVertex::uuid, 0);
  if (in.vertex_attachments != nullptr) {
    AgxFwView list = op.sub<M::Attachments>(M::StartVertex::attachments);
    agx_write_attachments(list, *in.vertex_attachments);
    op.absorb(list);
  }
  op.set(M::StartVertex::padding, 0);
  if (op.has(M::StartVertex::counter)) {
    op.set(M::StartVertex::counter, in.counter + 1);
    op.set(M::StartVertex::notifier_buf, in.notifier_buf_gpu);
    op.set(M::StartVertex::unk_178, d.clustering ? 0 : 1);
  } else {
    op.set(M::StartVertex::unk_178, 0);
  }
  builder.absorb(op);

  const auto timestamp = [&](bool start_op) {
    AgxFwView ts = builder.add<M::Timestamp>();
    ts.set(M::Timestamp::header, microseq::timestamp_header(start_op));
    ts.set(M::Timestamp::command_time, at(V::RunVertex::command_time));
    ts.set(M::Timestamp::ts_pointers, at(V::RunVertex::timestamp_pointers));
    ts.set(M::Timestamp::update_ts,
           at(V::RunVertex::timestamp_pointers) + (start_op ? J::TimestampPointers::start_addr.at(c) : J::TimestampPointers::end_addr.at(c)));
    ts.set(M::Timestamp::work_queue, ev.queue_info_gpu);
    ts.set(M::Timestamp::user_ts_pointers, at(V::RunVertex::user_timestamp_pointers));
    if (ts.has(M::Timestamp::unk_ts)) ts.set(M::Timestamp::unk_ts, at(V::RunVertex::unk_ts));
    ts.set(M::Timestamp::uuid, 0);
    ts.set(M::Timestamp::unk_30_padding, 0);
    builder.absorb(ts);
  };
  const bool timestamps = in.vertex_timestamps.any();
  if (timestamps) timestamp(true);
  if (g14x) {
    AgxFwView wait = builder.add<M::WaitForIdle2>();
    wait.set(M::WaitForIdle2::header, microseq::kWaitForIdle2Header);
    builder.absorb(wait);
  } else {
    AgxFwView wait = builder.add<M::WaitForIdle>();
    wait.set(M::WaitForIdle::header, microseq::wait_for_idle_header(microseq::Pipe::Vertex));
    builder.absorb(wait);
  }
  if (timestamps) timestamp(false);

  const int32_t restart = builder.offset_to(start);
  AgxFwView fin = builder.add<M::FinalizeVertex>();
  fin.set(M::FinalizeVertex::header, microseq::kOpFinalizeVertex);
  fin.set(M::FinalizeVertex::scene, sp.scene);
  fin.set(M::FinalizeVertex::buffer, sp.info);
  fin.set(M::FinalizeVertex::stats, in.vertex_stats_gpu);
  fin.set(M::FinalizeVertex::work_queue, ev.queue_info_gpu);
  fin.set(M::FinalizeVertex::vm_slot, in.vm_slot);
  fin.set(M::FinalizeVertex::unk_pointer, at(V::RunVertex::unk_pointee));
  fin.set(M::FinalizeVertex::uuid, 0);
  fin.set(M::FinalizeVertex::fw_stamp, ev.fw_stamp_gpu);
  fin.set(M::FinalizeVertex::stamp_value, ev.completion());
  fin.set_signed(M::FinalizeVertex::restart_branch_offset, restart);
  fin.set(M::FinalizeVertex::has_attachments, in.vertex_attachments != nullptr && in.vertex_attachments->count > 0 ? 1 : 0);
  builder.absorb(fin);

  AgxFwView retire = builder.add<M::RetireStamp>();
  retire.set(M::RetireStamp::header, microseq::kRetireStampHeader);
  builder.absorb(retire);
  return builder.ok() && !absent ? Status::Ok : Status::Invalid;
}

Status AgxRenderJob::build_fragment_sequence(const AgxRenderInputs& in, AgxMicrosequenceBuilder& builder) const {
  const fw::Combination c = combination_;
  const uint64_t run = run_fragment_.gpu;
  bool absent = false;
  const auto at = [&](const fw::Field& field) -> uint64_t {
    if (!field.present(c)) [[unlikely]] {
      absent = true;
      return 0;
    }
    return run + field.at(c);
  };
  const bool g14x = is_g14x(c);
  const AgxEventInfo& ev = in.fragment_event;
  const ScenePointers sp = scene_pointers(in);

  uint32_t start = 0;
  AgxFwView op = builder.add<M::StartFragment>(&start);
  op.set(M::StartFragment::header, microseq::kOpStartFragment);
  if (g14x) {
    op.set(M::StartFragment::job_params1, 0);
    op.set(M::StartFragment::job_params2, 0);
    op.set(M::StartFragment::registers, at(F::RunFragment::registers));
  } else {
    op.set(M::StartFragment::job_params2, at(F::RunFragment::job_params2));
    op.set(M::StartFragment::job_params1, at(F::RunFragment::job_params1));
  }
  op.set(M::StartFragment::scene, sp.scene);
  op.set(M::StartFragment::stats, in.fragment_stats_gpu);
  op.set(M::StartFragment::busy_flag, at(F::RunFragment::busy_flag));
  op.set(M::StartFragment::tvb_overflow_count, at(F::RunFragment::tvb_overflow_count));
  op.set(M::StartFragment::unk_pointer, at(F::RunFragment::unk_pointee));
  op.set(M::StartFragment::work_queue, ev.queue_info_gpu);
  op.set(M::StartFragment::work_item, run);
  op.set(M::StartFragment::vm_slot, in.vm_slot);
  op.set(M::StartFragment::unk_50, 1);
  op.set(M::StartFragment::event_generation, in.queue_id);
  op.set(M::StartFragment::buffer_slot, in.binding.slot);
  op.set(M::StartFragment::sync_grow, 0);
  op.set(M::StartFragment::event_seq, ev.event_seq);
  op.set(M::StartFragment::unk_68, 0);
  op.set(M::StartFragment::unk_758_flag, at(F::RunFragment::unk_758_flag));
  op.set(M::StartFragment::unk_job_buf, at(F::RunFragment::unk_buf_0));
  if (op.has(M::StartFragment::unk_7c_0)) op.set(M::StartFragment::unk_7c_0, 0);
  op.set(M::StartFragment::unk_7c, 0);
  op.set(M::StartFragment::unk_80, 0);
  op.set(M::StartFragment::unk_84, 0);   // unk1
  op.set(M::StartFragment::uuid, 0);
  if (in.fragment_attachments != nullptr) {
    AgxFwView list = op.sub<M::Attachments>(M::StartFragment::attachments);
    agx_write_attachments(list, *in.fragment_attachments);
    op.absorb(list);
  }
  op.set(M::StartFragment::padding, 0);
  if (op.has(M::StartFragment::counter)) {
    op.set(M::StartFragment::counter, in.counter);
    op.set(M::StartFragment::notifier_buf, in.notifier_buf_gpu);
  }
  builder.absorb(op);

  const auto timestamp = [&](bool start_op) {
    AgxFwView ts = builder.add<M::Timestamp>();
    ts.set(M::Timestamp::header, microseq::timestamp_header(start_op));
    ts.set(M::Timestamp::command_time, at(F::RunFragment::command_time));
    ts.set(M::Timestamp::ts_pointers, at(F::RunFragment::timestamp_pointers));
    ts.set(M::Timestamp::update_ts,
           at(F::RunFragment::timestamp_pointers) + (start_op ? J::TimestampPointers::start_addr.at(c) : J::TimestampPointers::end_addr.at(c)));
    ts.set(M::Timestamp::work_queue, ev.queue_info_gpu);
    ts.set(M::Timestamp::user_ts_pointers, at(F::RunFragment::user_timestamp_pointers));
    if (ts.has(M::Timestamp::unk_ts)) ts.set(M::Timestamp::unk_ts, at(F::RunFragment::unk_ts));
    ts.set(M::Timestamp::uuid, 0);
    ts.set(M::Timestamp::unk_30_padding, 0);
    builder.absorb(ts);
  };
  const bool timestamps = in.fragment_timestamps.any();
  if (timestamps) timestamp(true);
  if (g14x) {
    AgxFwView wait = builder.add<M::WaitForIdle2>();
    wait.set(M::WaitForIdle2::header, microseq::kWaitForIdle2Header);
    builder.absorb(wait);
  } else {
    AgxFwView wait = builder.add<M::WaitForIdle>();
    wait.set(M::WaitForIdle::header, microseq::wait_for_idle_header(microseq::Pipe::Fragment));
    builder.absorb(wait);
  }
  if (timestamps) timestamp(false);

  const int32_t restart = builder.offset_to(start);
  AgxFwView fin = builder.add<M::FinalizeFragment>();
  fin.set(M::FinalizeFragment::header, microseq::kOpFinalizeFragment);
  fin.set(M::FinalizeFragment::uuid, 0);
  fin.set(M::FinalizeFragment::unk_8, 0);
  fin.set(M::FinalizeFragment::fw_stamp, ev.fw_stamp_gpu);
  fin.set(M::FinalizeFragment::stamp_value, ev.completion());
  fin.set(M::FinalizeFragment::unk_18, 0);
  fin.set(M::FinalizeFragment::scene, sp.scene);
  fin.set(M::FinalizeFragment::buffer, sp.info);
  fin.set(M::FinalizeFragment::unk_2c, 1);
  fin.set(M::FinalizeFragment::stats, in.fragment_stats_gpu);
  fin.set(M::FinalizeFragment::unk_pointer, at(F::RunFragment::unk_pointee));
  fin.set(M::FinalizeFragment::busy_flag, at(F::RunFragment::busy_flag));
  fin.set(M::FinalizeFragment::work_queue, ev.queue_info_gpu);
  fin.set(M::FinalizeFragment::work_item, run);
  fin.set(M::FinalizeFragment::vm_slot, in.vm_slot);
  fin.set(M::FinalizeFragment::unk_758_flag, at(F::RunFragment::unk_758_flag));
  fin.set_signed(M::FinalizeFragment::restart_branch_offset, restart);
  fin.set(M::FinalizeFragment::has_attachments, in.fragment_attachments != nullptr && in.fragment_attachments->count > 0 ? 1 : 0);
  builder.absorb(fin);

  AgxFwView retire = builder.add<M::RetireStamp>();
  retire.set(M::RetireStamp::header, microseq::kRetireStampHeader);
  builder.absorb(retire);
  return builder.ok() && !absent ? Status::Ok : Status::Invalid;
}

Status AgxRenderJob::write_vertex(const AgxRenderInputs& in, const AgxRenderDerived& d) {
  const fw::Combination c = combination_;
  const AgxRenderCommand& cmd = *in.command;
  const AgxTileInfo& t = *in.tiling;
  const ScenePointers sp = scene_pointers(in);
  const bool g13 = is_g13(c);
  AgxFwView run(run_vertex_.cpu, V::RunVertex::kLayout, c);
  run.set(V::RunVertex::tag, job::kTagRunVertex);
  if (run.has(V::RunVertex::counter)) run.set(V::RunVertex::counter, in.counter + 1);
  run.set(V::RunVertex::vm_slot, in.vm_slot);
  run.set(V::RunVertex::unk_8, 0);
  run.set(V::RunVertex::notifier, in.notifier_gpu);
  run.set(V::RunVertex::buffer_slot, in.binding.slot);
  run.set(V::RunVertex::unk_1c, 0);
  run.set(V::RunVertex::buffer, sp.info);
  run.set(V::RunVertex::scene, sp.scene);
  run.set(V::RunVertex::unk_buffer_buf, sp.kernel_buffer);
  run.set(V::RunVertex::unk_34, 0);
  if (is_g14x(c)) {
    // 14.2: the 57 registers, in the driver's order.
    AgxRegisterList r;
    r.add(0x10141, render::kVertexUnk0);
    r.add(0x1c039, sp.tilemap);
    r.add(0x1c9c8, sp.tilemap);
    r.add(0x1c041, sp.cluster_tilemaps);
    r.add(0x1c9d0, sp.cluster_tilemaps);
    r.add(0x1c0a1, sp.tpc);   // TE_TPC_ADDR
    r.add(0x1c031, sp.heapmeta | render::kHeapMetaFlag);
    r.add(0x1c9c0, sp.heapmeta | render::kHeapMetaFlag);
    r.add(0x1c051, render::kIogpuUnk54);
    r.add(0x1c061, render::kIogpuUnk56);
    r.add(0x10149, d.utile_config);
    r.add(0x10139, cmd.ppp_multisamplectl);   // PPP_MULTISAMPLECTL
    r.add(0x10111, sp.preempt1);
    r.add(0x1c9b0, sp.preempt1);
    r.add(0x10119, sp.preempt2);
    r.add(0x1c9b8, sp.preempt2);
    r.add(0x1c958, 1);
    r.add(0x1c950, sp.preempt3 | render::kPreempt3Flag);
    r.add(0x1c930, 0);   // VCE
    r.add(0x1c880, cmd.vdm_ctrl_stream_base);   // VDM_CTRL_STREAM_BASE
    r.add(0x1c898, 0);
    r.add(0x1c948, sp.meta[1]);
    r.add(0x1c888, sp.meta[2]);
    r.add(0x1c890, d.tiling_control);
    r.add(0x1c918, d.tiling_control_2);
    r.add(0x1c079, sp.layermeta);
    r.add(0x1c9d8, sp.layermeta);
    r.add(0x1c089, sp.cluster_layermeta);
    r.add(0x1c9e0, sp.cluster_layermeta);
    r.add(0x16c41, sp.meta[3]);
    r.add(0x1ca40, sp.meta[3]);
    r.add(0x1c9a8, d.vtx_unk_f0);
    r.add(0x1c920, sp.meta[0]);
    r.add(0x10151, 0);
    r.add(0x1c199, 0);
    r.add(0x1c1a1, 0);
    r.add(0x1c1a9, 0);
    r.add(0x1c1b1, 0);
    r.add(0x1c1b9, 0);
    r.add(0x10061, in.usc_exec_base);   // USC_EXEC_BASE_TA
    r.add(0x11801, cmd.vertex_helper.binary);
    r.add(0x11809, cmd.vertex_helper.data);
    r.add(0x11f71, cmd.vertex_helper.cfg);
    r.add(0x1c0b1, t.rgn_size);   // TE_PSG
    r.add(0x1c850, t.rgn_size);
    r.add(0x10131, tiling::kTilingUnk4);
    r.add(0x10121, cmd.ppp_ctrl);   // PPP_CTRL
    r.add(0x10129, (uint32_t{cmd.width} - 1) | (uint32_t{cmd.height} - 1) << 16);   // PPP_SCREEN
    r.add(0x101b9, t.te_screen);   // TE_SCREEN
    r.add(0x1c069, t.te_mtile1);   // TE_MTILE1
    r.add(0x1c071, t.te_mtile2);   // TE_MTILE2
    r.add(0x1c081, t.tiles_per_mtile);   // TE_MTILE
    r.add(0x1c0a9, t.tpc_mtile_stride);   // TE_TPC
    r.add(0x10171, tiling::kTilingUnk24);
    r.add(0x10169, t.unk_28);   // TA_RENDER_TARGET_MAX
    r.add(0x12099, render::kUnk1C);
    r.add(0x1c9e8, t.unk_28 & 0x4fff);
    if (r.count() != render::kVertexRegisters) [[unlikely]] return Status::Invalid;
    AgxFwView registers = run.sub<J::RegisterArray>(V::RunVertex::registers);
    const Status written = r.write(registers, run_vertex_.gpu + run.offset_of(V::RunVertex::registers));
    run.absorb(registers);
    if (written != Status::Ok) [[unlikely]] return written;
  } else {
    AgxFwView p1 = run.sub<V::JobParameters1>(V::RunVertex::job_params1);
    p1.set(V::JobParameters1::unk_0, render::kVertexUnk0);
    p1.set(V::JobParameters1::unk_8, render::kFloat1e20);
    p1.set(V::JobParameters1::unk_c, render::kFloat1e20);
    p1.set(V::JobParameters1::tvb_tilemap, sp.tilemap);
    p1.set(V::JobParameters1::tpc, sp.tpc);
    p1.set(V::JobParameters1::tvb_heapmeta, sp.heapmeta | render::kHeapMetaFlag);
    p1.set(V::JobParameters1::iogpu_unk_54, render::kIogpuUnk54);
    p1.set(V::JobParameters1::iogpu_unk_56, render::kIogpuUnk56);
    p1.set(V::JobParameters1::utile_config, d.utile_config);
    p1.set(V::JobParameters1::unk_4c, 0);
    p1.set(V::JobParameters1::ppp_multisamplectl, cmd.ppp_multisamplectl);
    p1.set(V::JobParameters1::tvb_layermeta, sp.layermeta);
    p1.set(V::JobParameters1::preempt_buf1, sp.preempt1);
    p1.set(V::JobParameters1::preempt_buf2, sp.preempt2);
    p1.set(V::JobParameters1::unk_80, 1);
    p1.set(V::JobParameters1::preempt_buf3, sp.preempt3 | render::kPreempt3Flag);
    p1.set(V::JobParameters1::vdm_ctrl_stream_base, cmd.vdm_ctrl_stream_base);
    p1.set(V::JobParameters1::usc_exec_base_ta, in.usc_exec_base);
    p1.set(V::JobParameters1::unk_f8, render::kUnk8c60);
    p1.set(V::JobParameters1::helper_program, cmd.vertex_helper.binary);
    p1.set(V::JobParameters1::unk_104, 0);
    p1.set(V::JobParameters1::helper_arg, cmd.vertex_helper.data);
    p1.set(V::JobParameters1::unk_110, 0);
    p1.set(V::JobParameters1::unk_118, render::kUnk1C);
    if (g13) {
      // The G13 fields (Agx.Firmware.md 13.4: G < G14).
      p1.set(V::JobParameters1::tvb_cluster_tilemaps, sp.cluster_tilemaps);
      p1.set(V::JobParameters1::tvb_cluster_meta1, sp.clustered ? sp.meta[0] | uint64_t{t.meta1_layer_stride} << render::kMeta1StrideShift : 0);
      p1.set(V::JobParameters1::tvb_cluster_layermeta, sp.cluster_layermeta);
      p1.set_element(V::JobParameters1::core_mask, 0, in.core_masks[0]);
      p1.set_element(V::JobParameters1::core_mask, 1, in.core_masks[1]);
      p1.set(V::JobParameters1::tvb_cluster_meta2, sp.meta[1]);
      p1.set(V::JobParameters1::tvb_cluster_meta3, sp.meta[2]);
      p1.set(V::JobParameters1::tiling_control, d.tiling_control);
      p1.set(V::JobParameters1::unk_ac, d.tiling_control_2);
      p1.set(V::JobParameters1::tvb_cluster_meta4, sp.clustered ? sp.meta[3] | render::kMeta4Flag : 0);
      p1.set(V::JobParameters1::unk_f0, d.vtx_unk_f0);
    }
    run.absorb(p1);
    AgxFwView tp = run.sub<V::TilingParameters>(V::RunVertex::tiling_params);
    agx_write_tiling_parameters(tp, t, cmd.width, cmd.height, cmd.ppp_ctrl, cmd.vertex_helper.cfg);
    run.absorb(tp);
  }
  run.set(V::RunVertex::tpc, sp.tpc);
  run.set(V::RunVertex::tpc_size, t.tpc_size);
  run.set(V::RunVertex::microsequence, vertex_sequence_.gpu);
  run.set(V::RunVertex::microsequence_size, vertex_sequence_bytes_);
  run.set(V::RunVertex::fragment_stamp_slot, in.fragment_event.slot);
  run.set(V::RunVertex::fragment_stamp_value, in.fragment_event.completion());
  run.set(V::RunVertex::unk_pointee, 0);
  run.set(V::RunVertex::unk_pad, 0);
  AgxFwView p2 = run.sub<V::JobParameters2>(V::RunVertex::job_params2);
  p2.set(V::JobParameters2::preempt_buf1, sp.preempt1);
  run.absorb(p2);
  AgxFwView encoder = run.sub<J::EncoderParams>(V::RunVertex::encoder_params);
  agx_write_encoder_params(encoder, cmd.sampler_heap, cmd.sampler_count);
  run.absorb(encoder);
  run.set(V::RunVertex::sync_grow, 0);
  run.set(V::RunVertex::uses_scratch, (cmd.flags & tiling::kFlagVertexScratch) != 0 ? 1 : 0);
  AgxFwView meta = run.sub<J::JobMeta>(V::RunVertex::meta);
  agx_write_job_meta(meta, in.vertex_event, in.flush_stamps, 0);
  run.absorb(meta);
  run.set(V::RunVertex::unk_after_meta, 0);   // unk1
  run.set(V::RunVertex::command_time, 0);
  const fw::Combination cc = c;
  AgxFwView pointers = run.sub<J::TimestampPointers>(V::RunVertex::timestamp_pointers);
  const uint64_t vtx = timestamps_.gpu + J::RenderTimestamps::vtx.at(cc);
  agx_write_timestamp_pointers(pointers, vtx + J::JobTimestamps::start.at(cc), vtx + J::JobTimestamps::end.at(cc));
  run.absorb(pointers);
  AgxFwView user = run.sub<J::TimestampPointers>(V::RunVertex::user_timestamp_pointers);
  agx_write_timestamp_pointers(user, in.vertex_timestamps.start, in.vertex_timestamps.end);
  run.absorb(user);
  run.set(V::RunVertex::client_sequence, in.queue_id & 0xff);
  return run.ok() ? Status::Ok : Status::Invalid;
}

Status AgxRenderJob::write_fragment(const AgxRenderInputs& in, const AgxRenderDerived& d) {
  const fw::Combination c = combination_;
  const AgxRenderCommand& cmd = *in.command;
  const AgxTileInfo& t = *in.tiling;
  const ScenePointers sp = scene_pointers(in);
  const uint64_t aux_fb = in.scene->aux_framebuffer_gpu();
  const uint64_t rgn = uint64_t{4} * t.rgn_size << 24;
  AgxFwView run(run_fragment_.cpu, F::RunFragment::kLayout, c);
  run.set(F::RunFragment::tag, job::kTagRunFragment);
  if (run.has(F::RunFragment::counter)) run.set(F::RunFragment::counter, in.counter);
  run.set(F::RunFragment::vm_slot, in.vm_slot);
  run.set(F::RunFragment::unk_8, 0);
  run.set(F::RunFragment::microsequence, fragment_sequence_.gpu);
  run.set(F::RunFragment::microsequence_size, fragment_sequence_bytes_);
  run.set(F::RunFragment::notifier, in.notifier_gpu);
  run.set(F::RunFragment::buffer, sp.info);
  run.set(F::RunFragment::scene, sp.scene);
  run.set(F::RunFragment::unk_buffer_buf, sp.kernel_buffer);
  run.set(F::RunFragment::tvb_tilemap, sp.tilemap);
  run.set(F::RunFragment::ppp_multisamplectl, cmd.ppp_multisamplectl);
  run.set(F::RunFragment::samples, cmd.samples);
  run.set(F::RunFragment::tiles_per_mtile_y, t.tiles_per_mtile_y);
  run.set(F::RunFragment::tiles_per_mtile_x, t.tiles_per_mtile_x);
  run.set(F::RunFragment::isp_merge_upper_x, cmd.isp_merge_upper_x);
  run.set(F::RunFragment::isp_merge_upper_y, cmd.isp_merge_upper_y);
  run.set(F::RunFragment::tile_count, t.tiles);
  if (is_g14x(c)) {
    // 14.1: the 67 registers, in the driver's order.
    AgxRegisterList r;
    r.add(0x1739, 1);
    r.add(0x10009, d.utile_config);
    r.add(0x15379, cmd.eot.rsrc_spec);
    r.add(0x15381, cmd.eot.usc);
    r.add(0x15369, cmd.bg.rsrc_spec);
    r.add(0x15371, cmd.bg.usc);
    r.add(0x15131, cmd.isp_merge_upper_x);
    r.add(0x15139, cmd.isp_merge_upper_y);
    r.add(0x100a1, 0);
    r.add(0x15069, 0);
    r.add(0x15071, 0);
    r.add(0x16058, 0);
    r.add(0x10019, cmd.ppp_multisamplectl);
    r.add(0x100b1, d.isp_mtile_size);   // ISP_MTILE_SIZE
    r.add(0x16030, d.isp_mtile_size);   // ISP_MTILE_SIZE
    r.add(0x100d9, t.te_screen);        // TE_SCREEN
    r.add(0x16098, sp.heapmeta);
    r.add(0x15109, cmd.isp_scissor_base);   // ISP_SCISSOR_BASE
    r.add(0x15101, cmd.isp_dbias_base);     // ISP_DBIAS_BASE
    r.add(0x15021, d.isp_ctl);
    r.add(0x15211, uint64_t{cmd.height} << 32 | cmd.width);
    r.add(0x15049, render::kAuxFbUnk3);
    r.add(0x10051, d.blocks_per_utile);
    r.add(0x15321, cmd.isp_zls_pixels);   // ISP_ZLS_PIXELS
    r.add(0x15301, cmd.isp_bgobjdepth);   // ISP_BGOBJDEPTH
    r.add(0x15309, d.load_bgobjvals);     // ISP_BGOBJVALS
    r.add(0x15311, cmd.isp_oclqry_base);  // ISP_OCLQRY_BASE
    r.add(0x15319, cmd.zls_ctrl);         // ISP_ZLSCTL
    r.add(0x15349, d.g14_unk);
    r.add(0x15351, 0);
    r.add(0x15329, cmd.depth.base);     // ISP_ZLOAD_BASE
    r.add(0x15331, cmd.depth.base);     // ISP_ZSTORE_BASE
    r.add(0x15339, cmd.stencil.base);   // ISP_STENCIL_LOAD_BASE
    r.add(0x15341, cmd.stencil.base);   // ISP_STENCIL_STORE_BASE
    r.add(0x15231, 0);
    r.add(0x15221, 0);
    r.add(0x15239, 0);
    r.add(0x15229, 0);
    r.add(0x15401, cmd.depth.stride);
    r.add(0x15421, cmd.depth.stride);
    r.add(0x15409, cmd.stencil.stride);
    r.add(0x15429, cmd.stencil.stride);
    r.add(0x153c1, cmd.depth.comp_base);
    r.add(0x15411, cmd.depth.comp_stride);
    r.add(0x153c9, cmd.depth.comp_base);
    r.add(0x15431, cmd.depth.comp_stride);
    r.add(0x153d1, cmd.stencil.comp_base);
    r.add(0x15419, cmd.stencil.comp_stride);
    r.add(0x153d9, cmd.stencil.comp_base);
    r.add(0x15439, cmd.stencil.comp_stride);
    r.add(0x16429, sp.tilemap);
    r.add(0x16060, sp.layermeta);
    r.add(0x16431, rgn);   // ISP_RGN
    r.add(0x10039, d.tile_config);
    r.add(0x16451, 0);     // ISP_RENDER_ORIGIN
    r.add(0x11821, cmd.fragment_helper.binary);
    r.add(0x11829, cmd.fragment_helper.data);
    r.add(0x11f79, cmd.fragment_helper.cfg);
    r.add(0x15359, 0);
    r.add(0x10069, in.usc_exec_base);
    r.add(0x16020, 0);
    r.add(0x16461, aux_fb);
    r.add(0x16090, aux_fb);
    r.add(0x120a1, render::kUnk1C);
    r.add(0x160a8, 0);
    r.add(0x16068, d.frg_tilecfg);
    r.add(0x160b8, 0);
    if (r.count() != render::kFragmentRegisters) [[unlikely]] return Status::Invalid;
    AgxFwView registers = run.sub<J::RegisterArray>(F::RunFragment::registers);
    const Status written = r.write(registers, run_fragment_.gpu + run.offset_of(F::RunFragment::registers));
    run.absorb(registers);
    if (written != Status::Ok) [[unlikely]] return written;
  } else {
    AgxFwView p1 = run.sub<F::JobParameters1>(F::RunFragment::job_params1);
    p1.set(F::JobParameters1::utile_config, d.utile_config);
    p1.set(F::JobParameters1::unk_4, 0);
    write_bg(p1, F::JobParameters1::bg, cmd.bg);
    p1.set(F::JobParameters1::ppp_multisamplectl, cmd.ppp_multisamplectl);
    p1.set(F::JobParameters1::isp_scissor_base, cmd.isp_scissor_base);
    p1.set(F::JobParameters1::isp_dbias_base, cmd.isp_dbias_base);
    write_aux_fb_info(p1, F::JobParameters1::aux_fb_info, d.isp_ctl, cmd);
    p1.set(F::JobParameters1::isp_zls_pixels, cmd.isp_zls_pixels);
    p1.set(F::JobParameters1::isp_oclqry_base, cmd.isp_oclqry_base);
    p1.set(F::JobParameters1::zls_ctrl, cmd.zls_ctrl);
    if (p1.has(F::JobParameters1::unk_58_g14_0)) {
      p1.set(F::JobParameters1::unk_58_g14_0, d.g14_unk);
      p1.set(F::JobParameters1::unk_58_g14_8, 0);
    }
    p1.set(F::JobParameters1::z_load, cmd.depth.base);
    p1.set(F::JobParameters1::z_store, cmd.depth.base);
    p1.set(F::JobParameters1::s_load, cmd.stencil.base);
    p1.set(F::JobParameters1::s_store, cmd.stencil.base);
    p1.set(F::JobParameters1::z_load_stride, cmd.depth.stride);
    p1.set(F::JobParameters1::z_store_stride, cmd.depth.stride);
    p1.set(F::JobParameters1::s_load_stride, cmd.stencil.stride);
    p1.set(F::JobParameters1::s_store_stride, cmd.stencil.stride);
    p1.set(F::JobParameters1::z_load_comp, cmd.depth.comp_base);
    p1.set(F::JobParameters1::z_load_comp_stride, cmd.depth.comp_stride);
    p1.set(F::JobParameters1::z_store_comp, cmd.depth.comp_base);
    p1.set(F::JobParameters1::z_store_comp_stride, cmd.depth.comp_stride);
    p1.set(F::JobParameters1::s_load_comp, cmd.stencil.comp_base);
    p1.set(F::JobParameters1::s_load_comp_stride, cmd.stencil.comp_stride);
    p1.set(F::JobParameters1::s_store_comp, cmd.stencil.comp_base);
    p1.set(F::JobParameters1::s_store_comp_stride, cmd.stencil.comp_stride);
    p1.set(F::JobParameters1::tvb_tilemap, sp.tilemap);
    p1.set(F::JobParameters1::tvb_layermeta, sp.layermeta);
    p1.set(F::JobParameters1::mtile_stride_dwords, rgn);
    p1.set(F::JobParameters1::tvb_heapmeta, sp.heapmeta);
    p1.set(F::JobParameters1::tile_config, d.tile_config);
    p1.set(F::JobParameters1::aux_fb, aux_fb);
    p1.set(F::JobParameters1::usc_exec_base_isp, in.usc_exec_base);
    p1.set(F::JobParameters1::unk_140, render::kUnk8c60);
    p1.set(F::JobParameters1::helper_program, cmd.fragment_helper.binary);
    p1.set(F::JobParameters1::unk_14c, 0);
    p1.set(F::JobParameters1::helper_arg, cmd.fragment_helper.data);
    p1.set(F::JobParameters1::unk_158, render::kUnk1C);
    p1.set(F::JobParameters1::unk_160, 0);
    run.absorb(p1);
    AgxFwView p2 = run.sub<F::JobParameters2>(F::RunFragment::job_params2);
    p2.set(F::JobParameters2::eot_rsrc_spec, cmd.eot.rsrc_spec);
    p2.set(F::JobParameters2::eot_usc, cmd.eot.usc);
    p2.set(F::JobParameters2::isp_merge_upper_x, cmd.isp_merge_upper_x);
    p2.set(F::JobParameters2::isp_merge_upper_y, cmd.isp_merge_upper_y);
    p2.set(F::JobParameters2::utiles_per_mtile_y, t.utiles_per_mtile_y);
    p2.set(F::JobParameters2::utiles_per_mtile_x, t.utiles_per_mtile_x);
    p2.set(F::JobParameters2::tile_counts, t.te_screen);
    p2.set(F::JobParameters2::tib_blocks, d.blocks_per_utile);
    p2.set(F::JobParameters2::isp_bgobjdepth, cmd.isp_bgobjdepth);
    p2.set(F::JobParameters2::isp_bgobjvals, d.load_bgobjvals);
    p2.set(F::JobParameters2::unk_3c, 1);
    p2.set(F::JobParameters2::helper_cfg, cmd.fragment_helper.cfg);
    run.absorb(p2);
  }
  if (run.has(F::RunFragment::job_params3)) {
    AgxFwView p3 = run.sub<F::JobParameters3>(F::RunFragment::job_params3);
    write_array_addr(p3, F::JobParameters3::isp_dbias_base, cmd.isp_dbias_base);
    write_array_addr(p3, F::JobParameters3::isp_scissor_base, cmd.isp_scissor_base);
    p3.set(F::JobParameters3::isp_oclqry_base, cmd.isp_oclqry_base);
    write_bg(p3, F::JobParameters3::unk_partial_bg, cmd.partial_bg);
    write_bg(p3, F::JobParameters3::partial_bg, cmd.partial_bg);
    p3.set(F::JobParameters3::zls_ctrl, cmd.zls_ctrl);   // reload_zlsctrl: the user's ZLS control (see the status file)
    p3.set(F::JobParameters3::unk_290, d.g14_unk);
    p3.set(F::JobParameters3::z_load, cmd.depth.base);
    p3.set(F::JobParameters3::z_partial_stride, cmd.depth.stride);
    p3.set(F::JobParameters3::z_partial_comp_stride, cmd.depth.comp_stride);
    p3.set(F::JobParameters3::z_store, cmd.depth.base);
    p3.set(F::JobParameters3::z_partial, cmd.depth.base);
    p3.set(F::JobParameters3::z_partial_comp, cmd.depth.comp_base);
    p3.set(F::JobParameters3::s_load, cmd.stencil.base);
    p3.set(F::JobParameters3::s_partial_stride, cmd.stencil.stride);
    p3.set(F::JobParameters3::s_partial_comp_stride, cmd.stencil.comp_stride);
    p3.set(F::JobParameters3::s_store, cmd.stencil.base);
    p3.set(F::JobParameters3::s_partial, cmd.stencil.base);
    p3.set(F::JobParameters3::s_partial_comp, cmd.stencil.comp_base);
    p3.set(F::JobParameters3::tib_blocks, d.blocks_per_utile);
    write_aux_fb_info(p3, F::JobParameters3::aux_fb_info, d.isp_ctl, cmd);
    p3.set(F::JobParameters3::tile_config, d.tile_config);
    write_eot(p3, F::JobParameters3::unk_partial_eot, cmd.partial_eot);
    write_eot(p3, F::JobParameters3::partial_eot, cmd.partial_eot);
    p3.set(F::JobParameters3::isp_bgobjdepth, cmd.isp_bgobjdepth);
    p3.set(F::JobParameters3::isp_bgobjvals, cmd.isp_bgobjvals);
    p3.set(F::JobParameters3::sample_size, cmd.sample_size);
    p3.set(F::JobParameters3::isp_zls_pixels, cmd.isp_zls_pixels);
    run.absorb(p3);
  }
  AgxFwView encoder = run.sub<J::EncoderParams>(F::RunFragment::encoder_params);
  agx_write_encoder_params(encoder, cmd.sampler_heap, cmd.sampler_count);
  run.absorb(encoder);
  run.set(F::RunFragment::process_empty_tiles, (cmd.flags & tiling::kFlagProcessEmptyTiles) != 0 ? 1 : 0);
  run.set(F::RunFragment::no_clear_pipeline_textures, 1);
  run.set(F::RunFragment::msaa_zs, 0);
  run.set(F::RunFragment::unk_pointee, 0);
  AgxFwView meta = run.sub<J::JobMeta>(F::RunFragment::meta);
  agx_write_job_meta(meta, in.fragment_event, in.flush_stamps, 0);
  run.absorb(meta);
  run.set(F::RunFragment::unk_after_meta, 0);   // unk1
  run.set(F::RunFragment::unk_buf_10, is_g14x(c) ? 0 : 1);
  run.set(F::RunFragment::command_time, 0);
  AgxFwView pointers = run.sub<J::TimestampPointers>(F::RunFragment::timestamp_pointers);
  const uint64_t frag = timestamps_.gpu + J::RenderTimestamps::frag.at(c);
  agx_write_timestamp_pointers(pointers, frag + J::JobTimestamps::start.at(c), frag + J::JobTimestamps::end.at(c));
  run.absorb(pointers);
  AgxFwView user = run.sub<J::TimestampPointers>(F::RunFragment::user_timestamp_pointers);
  agx_write_timestamp_pointers(user, in.fragment_timestamps.start, in.fragment_timestamps.end);
  run.absorb(user);
  run.set(F::RunFragment::client_sequence, in.queue_id & 0xff);
  return run.ok() ? Status::Ok : Status::Invalid;
}

}  // namespace hardware::agx
