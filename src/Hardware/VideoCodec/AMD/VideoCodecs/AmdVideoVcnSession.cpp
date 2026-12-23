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

#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoVcnSession.hpp"
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoDecodeBridge.hpp"
#include "Hardware/VideoCodec/ColorConvert.hpp"
#include "Hardware/VideoCodec/Software/Av1.hpp"
#include "Hardware/VideoCodec/Software/H264.hpp"
#include "Hardware/VideoCodec/Software/H265.hpp"

namespace hardware::amd_video {

using namespace encode;

namespace {

constexpr uint32_t kMaxQuantiser = 51;
constexpr uint32_t kAv1MaxQuantiser = 255;     // AV1 rate control works in qindex (0 .. 255)
constexpr uint32_t kAv1PQuantiserStep = 8;     // AV1 inter frames: this much coarser than key frames

// quality 1 .. 100 -> QP 51 .. 15 (the VCE sessions' mapping).
uint32_t quantiser_for(uint32_t quality) {
  const uint32_t q = quality < 1 ? 1 : (quality > 100 ? 100 : quality);
  return 51 - q * 36 / 100;
}

// AV1: quality 1 .. 100 -> qindex 250 .. 4 (qindex 0 would be lossless, which the firmware is not asked for).
uint32_t av1_quantiser_for(uint32_t quality) {
  const uint32_t q = quality < 1 ? 1 : (quality > 100 ? 100 : quality);
  return 4 + (100 - q) * 246 / 99;
}

// VCN 4.0.2, 4.0.5 and 4.0.6 take session-init WA_flags 1 for AV1 (11.1).
bool av1_workaround(IpVersion vcn) { return vcn.major == 4 && vcn.minor == 0 && (vcn.revision == 2 || vcn.revision == 5 || vcn.revision == 6); }

}  // namespace

// The packets of one picture task live here, not on the stack: the VCN 5 context alone is several kilobytes.
struct AmdVideoVcnEncoder::Scratch {
  VcnEncPicture picture;
  VcnEncH264 h264;
  VcnEncHevc hevc;
  VcnEncAv1 av1;
  uint32_t av1_instructions[kAv1MaxInstructionDwords];
  VcnEncCtx context;
  VcnEncCtxOverride context_override;
  VcnEncLayer layer[1];
  uint32_t ib[kIbDwords];
};

AmdVideoVcnEncoder::AmdVideoVcnEncoder(allocators::IAllocator& allocator, const AmdVideoVcnEncodeTarget& target,
                                               const EncoderConfig& config)
    : allocator_(allocator), target_(target), config_(config), yuv_(allocator), scratch_buffer_(allocator), out_(allocator) {}

AmdVideoVcnEncoder::~AmdVideoVcnEncoder() {
  close_session();
  if (leased_) {
    target_.memory->reset();
    target_.memory->release_lease();
  }
}

bool AmdVideoVcnEncoder::prepare() {
  if (leased_) [[unlikely]] return false;
  if ((config_.codec != VideoCodec::H264 && config_.codec != VideoCodec::Hevc && config_.codec != VideoCodec::Av1) || !target_.ring ||
      !target_.time || !target_.memory || !target_.memory->configured()) {
    return false;
  }
  if (target_.ring->flavor() != RingFlavor::VcnEncode || target_.interface_version == 0) [[unlikely]] return false;
  if (config_.input != PixelFormat::I420 && config_.input != PixelFormat::Nv12 && config_.input != PixelFormat::Bgra8888) return false;
  if (config_.width == 0 || config_.height == 0 || ((config_.width | config_.height) & 1) != 0) return false;
  if (config_.fps_numerator == 0 || config_.fps_denominator == 0) return false;
  VcnEncodeGeneration generation;
  if (!vcn_encode_generation(vcn_model(target_.vcn), &generation)) [[unlikely]] return false;
  const bool five = generation >= VcnEncodeGeneration::Vcn5;
  if (av1()) {
    // AV1 encoding starts with VCN 4 and needs the firmware's default CDF table.
    if (generation < VcnEncodeGeneration::Vcn4 || target_.av1_default_cdf.size() != kEncodeAv1CdfBytes) return false;
    if (config_.width < 16 || config_.height < 16) return false;
  }
  const EncodeCodec codec = av1() ? EncodeCodec::Av1 : (hevc() ? EncodeCodec::Hevc : EncodeCodec::H264);
  if (!encode_session_size(EncodeEngine::Vcn, codec, target_.vcn, config_.width, config_.height, &size_)) return false;

  if (av1()) {
    av1_headers_.width = config_.width;
    av1_headers_.height = config_.height;
    av1_headers_.coded_width = size_.width;
    av1_headers_.coded_height = size_.height;
    av1_headers_.level_idx = av1_level(size_.width, size_.height, config_.fps_numerator, config_.fps_denominator);
    av1_headers_.enable_cdef = false;
    if (!av1_tile_layout(size_.width, size_.height, &av1_tiles_)) [[unlikely]] return false;
    // The VCN 5 tile configuration packet holds at most two tile columns and sixteen rows.
    if (five && (av1_tiles_.cols > kRencodeAv1TileConfigMaxNumCols || av1_tiles_.rows > kRencodeAv1TileConfigMaxNumRows)) return false;
    if (!write_av1_stream_headers(av1_headers_, true, ByteView(parameter_sets_), &parameter_set_bytes_)) [[unlikely]] return false;
  } else if (hevc()) {
    hevc_headers_.width = config_.width;
    hevc_headers_.height = config_.height;
    hevc_headers_.aligned_width = size_.width;
    hevc_headers_.aligned_height = size_.height;
    hevc_headers_.fps_numerator = config_.fps_numerator;
    hevc_headers_.fps_denominator = config_.fps_denominator;
    hevc_headers_.level_idc = hevc_level(size_.width, size_.height, config_.fps_numerator, config_.fps_denominator);
    if (!write_hevc_parameter_sets(hevc_headers_, ByteView(parameter_sets_), &parameter_set_bytes_)) return false;
  } else {
    headers_.width = config_.width;
    headers_.height = config_.height;
    headers_.aligned_width = size_.width;
    headers_.aligned_height = size_.height;
    headers_.fps_numerator = config_.fps_numerator;
    headers_.fps_denominator = config_.fps_denominator;
    headers_.level_idc = h264_level(size_.width, size_.height, config_.fps_numerator, config_.fps_denominator);
    if (!write_h264_parameter_sets(headers_, ByteView(parameter_sets_), &parameter_set_bytes_)) return false;
  }

  EncodeDpbParams dpb;
  dpb.vcn = target_.vcn;
  dpb.codec = codec;
  dpb.width = config_.width;
  dpb.height = config_.height;
  dpb.pictures = kReconstructedPictures;
  if (!encode_dpb_layout(dpb, &dpb_)) return false;

  stream_.context.generation = generation;
  stream_.context.standard = av1() ? kRencodeEncodeStandardAv1 : (hevc() ? kRencodeEncodeStandardHevc : kRencodeEncodeStandardH264);
  stream_.rc_form = VcnRcPerPicForm::Legacy;
  stream_.signature = target_.signature;
  if (av1()) {
    qp_i_ = av1_quantiser_for(config_.quality);
    qp_p_ = qp_i_ + kAv1PQuantiserStep < kAv1MaxQuantiser ? qp_i_ + kAv1PQuantiserStep : kAv1MaxQuantiser;
  } else {
    qp_i_ = quantiser_for(config_.quality);
    qp_p_ = qp_i_ + kPQuantiserStep < kMaxQuantiser ? qp_i_ + kPQuantiserStep : kMaxQuantiser;
  }

  // 9.3: the input picture as NV12 with the pitch aligned to 256 bytes and the aligned height; chroma after the luma plane.
  input_pitch_ = static_cast<uint32_t>(align_up(size_.width, kEncodeBufferAlignment));
  input_chroma_ = align_up(uint64_t{input_pitch_} * size_.height, kEncodeBufferAlignment);
  const uint64_t input_bytes = input_chroma_ + uint64_t{input_pitch_} * (size_.height / 2);
  const uint64_t bitstream = uint64_t{size_.width} * size_.height * 2;
  bitstream_bytes_ = static_cast<uint32_t>(align_up(bitstream > kMinBitstreamBytes ? bitstream : kMinBitstreamBytes, AmdVcnWorkMemory::kPage));

  scratch_ = UniquePointer<Scratch>::make(allocator_);
  if (!scratch_ || !yuv_.allocate({config_.width, config_.height, PixelFormat::I420})) [[unlikely]] return false;
  if (!target_.memory->try_lease()) return false;   // one session holds the engine's memory at a time
  leased_ = true;

  AmdVcnWorkMemory& memory = *target_.memory;
  memory.reset();
  const uint64_t page = AmdVcnWorkMemory::kPage;
  bool ok = memory.allocate(kSessionBytes, page, &session_) && memory.allocate(dpb_.dpb_bytes, page, &dpb_piece_) &&
            memory.allocate(input_bytes, page, &input_) && memory.allocate(bitstream_bytes_, page, &bitstream_) &&
            memory.allocate(kFeedbackBytes, page, &feedback_) && memory.allocate(uint64_t{kIbDwords} * 4, page, &ib_);
  if (ok && dpb_.metadata_bytes != 0) ok = memory.allocate(dpb_.metadata_bytes, page, &metadata_);
  if (ok && av1()) ok = memory.allocate(kEncodeAv1CdfBytes, page, &cdf_);
  const AmdVcnWorkMemory::Piece* const pieces[] = {&session_, &dpb_piece_, &input_, &bitstream_, &feedback_, &ib_, &metadata_, &cdf_};
  for (const AmdVcnWorkMemory::Piece* piece : pieces) ok = ok && (piece->gpu_address >> 48) == 0;
  if (!ok) [[unlikely]] {
    memory.reset();
    memory.release_lease();
    leased_ = false;
    return false;
  }
  // Everything the engine reads starts as zeros, as Mesa clears its buffers when it makes them.
  for (const AmdVcnWorkMemory::Piece* piece : pieces) {
    if (piece->valid()) mmio_fill(piece->cpu, 0, piece->bytes, 0);
  }
  // AV1: the CDF buffer starts as the firmware's default table (the engine reads it whenever use_cdf_default is set).
  if (av1()) mmio_write_bytes(cdf_.cpu, 0, target_.av1_default_cdf);
  return true;
}

VcnEncTaskHeader AmdVideoVcnEncoder::task_header() {
  VcnEncTaskHeader header;
  header.session.interface_version = target_.interface_version;
  header.session.session_address = session_.gpu_address;
  header.task.task_id = ++task_id_;
  header.task.allowed_max_num_feedbacks = 0;
  return header;
}

void AmdVideoVcnEncoder::fill_layer(VcnEncLayer& layer, uint32_t qp) const {
  layer = VcnEncLayer();
  // Rate control NONE: the frame rate, no bit rates; the quantisers come with the per-picture packet (AV1: in qindex).
  const uint32_t max_qp = av1() ? kAv1MaxQuantiser : kMaxQuantiser;
  layer.rc_layer_init.frame_rate_num = config_.fps_numerator;
  layer.rc_layer_init.frame_rate_den = config_.fps_denominator;
  VcnEncRcPerPic& pic = layer.rc_per_pic;
  pic.qp_obs = qp;   // VCN 1-4: the quantiser of the picture this packet goes with
  pic.min_qp_app_obs = 0;
  pic.max_qp_app_obs = max_qp;
  pic.qp_i = qp_i_;  // VCN 5: the quantisers of every picture type
  pic.qp_p = qp_p_;
  pic.qp_b = qp_p_;
  pic.max_qp_i = pic.max_qp_p = pic.max_qp_b = max_qp;
}

bool AmdVideoVcnEncoder::run_task(uint32_t dwords) {
  if (dwords == 0 || dwords > kIbDwords) [[unlikely]] return false;
  for (uint32_t i = 0; i < dwords; ++i) ib_.cpu.write32(uint64_t{i} * 4, scratch_->ib[i]);
  AmdVideoRingJob job;
  job.ib_address = ib_.gpu_address;
  job.ib_dwords = dwords;
  job.vmid = 0;
  RingStatus refused = RingStatus::Ok;
  switch (run_ring_job(*target_.ring, *target_.time, job, target_.job_timeout_us, &refused)) {
    case RingJobOutcome::Done: return true;
    case RingJobOutcome::Refused: return false;
    case RingJobOutcome::Timeout:
    case RingJobOutcome::Failed: break;
  }
  // The engine never finished the task (or the family unit reset it under the job): the firmware's session is gone.
  wedged_ = true;
  open_ = false;
  if (target_.wedged) __atomic_store_n(target_.wedged, true, __ATOMIC_RELEASE);
  return false;
}

bool AmdVideoVcnEncoder::open_session() {
  VcnEncBegin begin;
  begin.header = task_header();
  begin.session_init.encode_standard = stream_.context.standard;
  begin.session_init.aligned_picture_width = size_.width;
  begin.session_init.aligned_picture_height = size_.height;
  begin.session_init.padding_width = size_.width - config_.width;
  begin.session_init.padding_height = size_.height - config_.height;
  begin.session_init.pre_encode_mode = kRencodePreencodeModeNone;
  begin.session_init.wa_flags = av1() && av1_workaround(target_.vcn) ? 1 : 0;
  begin.layer_control.max_num_temporal_layers = 1;
  begin.layer_control.num_temporal_layers = 1;
  begin.rc_session_init.rate_control_method = kRencodeRateControlMethodNone;
  begin.latency.encode_latency = 0;
  // The first picture is an IDR: the per-picture packet carries its quantiser.
  fill_layer(scratch_->layer[0], qp_i_);
  begin.layers = ArrayView<const VcnEncLayer>(scratch_->layer);
  DwordWriter w{ArrayView<uint32_t>(scratch_->ib)};
  if (vcn_encode_begin_task(w, stream_, begin) != EncodeStatus::Ok) [[unlikely]] return false;
  if (!run_task(static_cast<uint32_t>(w.position()))) [[unlikely]] return false;
  sent_qp_ = qp_i_;
  open_ = true;
  return true;
}

void AmdVideoVcnEncoder::close_session() {
  if (!open_ || wedged_) return;
  open_ = false;
  DwordWriter w{ArrayView<uint32_t>(scratch_->ib)};
  if (vcn_encode_destroy_task(w, stream_, task_header()) != EncodeStatus::Ok) [[unlikely]] return;
  (void)run_task(static_cast<uint32_t>(w.position()));
}

bool AmdVideoVcnEncoder::pack_input() {
  // Limited range, as the stream says nothing of its range (decoders take video as limited); the padding repeats the last row and
  // column so that the engine codes no edge.
  const uint32_t width = config_.width, height = config_.height;
  const uint64_t bytes = input_chroma_ + uint64_t{input_pitch_} * (size_.height / 2);
  scratch_buffer_.clear();
  if (!scratch_buffer_.put_zeros(bytes)) [[unlikely]] return false;
  ByteView out = scratch_buffer_.writable_view();
  const ConstByteView y = yuv_.plane(0), u = yuv_.plane(1), v = yuv_.plane(2);
  for (uint32_t row = 0; row < size_.height; ++row) {
    const uint32_t src_row = row < height ? row : height - 1;
    for (uint32_t col = 0; col < size_.width; ++col) {
      const uint32_t src_col = col < width ? col : width - 1;
      const uint32_t value = y[uint64_t{src_row} * width + src_col];
      out[uint64_t{row} * input_pitch_ + col] = static_cast<uint8_t>(16 + (value * 219 + 127) / 255);
    }
  }
  const uint32_t cw = width / 2, ch = height / 2;
  for (uint32_t row = 0; row < size_.height / 2; ++row) {
    const uint32_t src_row = row < ch ? row : ch - 1;
    for (uint32_t col = 0; col < size_.width / 2; ++col) {
      const uint32_t src_col = col < cw ? col : cw - 1;
      const int32_t cu = u[uint64_t{src_row} * cw + src_col], cv = v[uint64_t{src_row} * cw + src_col];
      const uint64_t at = input_chroma_ + uint64_t{row} * input_pitch_ + uint64_t{col} * 2;
      out[at] = static_cast<uint8_t>(128 + ((cu - 128) * 224 + (cu >= 128 ? 127 : -127)) / 255);
      out[at + 1] = static_cast<uint8_t>(128 + ((cv - 128) * 224 + (cv >= 128 ? 127 : -127)) / 255);
    }
  }
  mmio_write_bytes(input_.cpu, 0, ConstByteView(out));
  return true;
}

bool AmdVideoVcnEncoder::fill_h264(bool idr, uint32_t since) {
  VcnEncH264& h = scratch_->h264;
  h = VcnEncH264();
  h.slice_control.slice_control_mode = kRencodeH264SliceControlModeFixedMbs;
  h.slice_control.num_mbs_per_slice = (size_.width / 16) * (size_.height / 16);   // one slice
  h.spec_misc.constrained_intra_pred_flag = 0;
  h.spec_misc.cabac_enable = 0;
  h.spec_misc.half_pel_enabled = 1;
  h.spec_misc.quarter_pel_enabled = 1;
  h.spec_misc.profile_idc = kH264ProfileConstrainedBaseline;
  h.spec_misc.level_idc = headers_.level_idc;
  h.deblocking.disable_deblocking_filter_idc = kRencodeH264DisableDeblockingFilterIdcEnable;
  VcnEncEncodeParamsH264& hp = h.params;
  hp.input_picture_structure = kRencodeH264PictureStructureFrame;
  hp.interlaced_mode = kRencodeH264InterlacingModeProgressive;
  hp.reference_picture_structure = kRencodeH264PictureStructureFrame;
  hp.reference_picture1_index = kNoReference;
  hp.input_pic_order_cnt = 2 * since;
  hp.is_reference = 1;
  hp.l0_reference_picture1_index = kNoReference;
  hp.l1_reference_picture0_index = kNoReference;
  if (!idr) {
    hp.picture_info_l0_reference_picture0_pic_type = reference_.pic_type;
    hp.picture_info_l0_reference_picture0_picture_structure = kRencodeH264PictureStructureFrame;
    hp.picture_info_l0_reference_picture0_pic_order_cnt = reference_.pic_order_cnt;
  }
  // VCN 5: the reference list names the slot; "LSM" entry 0 points at list 0 index 0 for a P picture and at nothing otherwise.
  hp.ref_list0[0] = idr ? 0 : reference_.slot;
  hp.num_active_references_l0 = idr ? 0 : 1;
  hp.lsm_reference_pictures_0_list = 0;
  hp.lsm_reference_pictures_0_list_index = idr ? kNoReference : 0;
  hp.lsm_reference_pictures_1_list = 0;
  hp.lsm_reference_pictures_1_list_index = kNoReference;
  scratch_->picture.h264 = &h;

  H264SliceParams slice;
  slice.idr = idr;
  slice.frame_num = since & ((1u << kH264Log2MaxFrameNum) - 1);
  slice.idr_pic_id = idr_pic_id_ & 0xFFFF;
  return h264_slice_header(slice, &scratch_->picture.slice_header);
}

bool AmdVideoVcnEncoder::fill_hevc(bool idr, uint32_t since) {
  VcnEncHevc& h = scratch_->hevc;
  h = VcnEncHevc();
  const uint32_t ctb = 1u << kHevcLog2CtbSize;
  const uint32_t ctbs = ((size_.width + ctb - 1) / ctb) * ((size_.height + ctb - 1) / ctb);
  h.slice_control.slice_control_mode = kRencodeHevcSliceControlModeFixedCtbs;
  h.slice_control.fixed_ctbs_per_slice_num_ctbs_per_slice = ctbs;            // one slice
  h.slice_control.fixed_ctbs_per_slice_num_ctbs_per_slice_segment = ctbs;    // of one segment
  h.spec_misc.log2_min_luma_coding_block_size_minus3 = kHevcLog2MinCbSize - 3;
  h.spec_misc.amp_disabled = 1;
  h.spec_misc.strong_intra_smoothing_enabled = 0;
  h.spec_misc.constrained_intra_pred_flag = 0;
  h.spec_misc.cabac_init_flag = 0;
  h.spec_misc.half_pel_enabled = 1;
  h.spec_misc.quarter_pel_enabled = 1;
  h.spec_misc.cu_qp_delta_enabled_flag = 0;   // rate control NONE, no QP map (VCN 2+; VCN 1 follows the rate control)
  h.spec_misc.transform_skip_disabled = 1;    // (VCN 3+)
  h.deblocking.loop_filter_across_slices_enabled = 0;
  h.deblocking.deblocking_filter_disabled = 0;
  h.deblocking.beta_offset_div2 = 0;
  h.deblocking.tc_offset_div2 = 0;
  h.deblocking.cb_qp_offset = 0;
  h.deblocking.cr_qp_offset = 0;
  h.deblocking.disable_sao = 1;               // (VCN 2+; the SPS has no SAO)
  // VCN 5: list 0 names the reference slot, "LSM" points at list 0 index 0 for a P picture and at nothing otherwise.
  h.params.ref_list0_0 = idr ? 0 : reference_.slot;
  h.params.num_active_references_l0 = idr ? 0 : 1;
  h.params.lsm_reference_pictures_list_index = idr ? kNoReference : 0;
  scratch_->picture.hevc = &h;

  HevcSliceParams slice;
  slice.idr = idr;
  slice.pic_order_cnt = since;
  slice.reference_distance = 1;
  return hevc_slice_header(slice, &scratch_->picture.slice_header);
}

bool AmdVideoVcnEncoder::fill_av1(bool idr, uint32_t since) {
  VcnEncAv1& a = scratch_->av1;
  a = VcnEncAv1();
  const bool five = stream_.context.generation >= VcnEncodeGeneration::Vcn5;
  a.spec_misc.palette_mode_enable = 0;
  a.spec_misc.mv_precision = kRencodeAv1MvPrecisionDisallowHighPrecision;   // quarter-sample vectors (allow_high_precision_mv 0)
  a.spec_misc.cdef_mode = kRencodeAv1CdefModeDisable;                        // (the sequence header has enable_cdef 0)
  a.spec_misc.disable_cdf_update = 0;
  a.spec_misc.disable_frame_end_update_cdf = 1;   // no frame loads them: every frame starts from the default CDFs
  a.spec_misc.num_of_tiles = av1_tiles_.count();  // (VCN 4: the firmware writes tile_info)
  a.spec_misc.disallow_skip_mode = 1;              // (VCN 5) single-reference frames: skip_mode_present is never coded
  if (five) {
    // The uniform layout the instructions' tile_info() describes: every column but the last col_width_sb superblocks wide, and so on.
    VcnEncTileConfigAv1& t = a.tile_config;
    t.num_tile_cols = av1_tiles_.cols;
    t.num_tile_rows = av1_tiles_.rows;
    for (uint32_t i = 0; i < av1_tiles_.cols; ++i) {
      const uint32_t start = i * av1_tiles_.col_width_sb;
      t.tile_widths[i] = i + 1 < av1_tiles_.cols ? av1_tiles_.col_width_sb : av1_tiles_.sb_cols - start;
    }
    for (uint32_t i = 0; i < av1_tiles_.rows; ++i) {
      const uint32_t start = i * av1_tiles_.row_height_sb;
      t.tile_height[i] = i + 1 < av1_tiles_.rows ? av1_tiles_.row_height_sb : av1_tiles_.sb_rows - start;
    }
    t.num_tile_groups = 1;
    t.tile_groups_start[0] = 0;
    t.tile_groups_end[0] = av1_tiles_.count() - 1;
    t.context_update_tile_id_mode = kRencodeAv1ContextUpdateTileIdModeDefault;
    t.context_update_tile_id = 0;
    t.tile_size_bytes_minus_1 = 3;
    // The references: all seven name the reference's slot; list 0's entry is LAST (index 0).
    for (uint32_t& ref : a.params.ref_frames) ref = idr ? kNoReference : reference_.slot;
    a.params.lsm_reference_frame_index_0 = idr ? kNoReference : 0;
    a.params.lsm_reference_frame_index_1 = kNoReference;
    a.params.cur_order_hint = since & ((1u << kAv1OrderHintBits) - 1);
  }
  a.cdf.use_cdf_default = 1;   // primary_ref_frame is PRIMARY_REF_NONE on every frame
  a.cdf.cdf_address = cdf_.gpu_address;

  Av1FrameParams f;
  f.generation = five ? VcnEncodeGeneration::Vcn5 : VcnEncodeGeneration::Vcn4;
  f.key = idr;
  f.order_hint = since;
  f.refresh_frame_flags = 0x01;   // inter frames refresh slot 0, which the next frame refers to
  for (uint8_t& idx : f.ref_frame_idx) idx = 0;
  f.disable_cdf_update = a.spec_misc.disable_cdf_update != 0;
  f.disable_frame_end_update_cdf = a.spec_misc.disable_frame_end_update_cdf != 0;
  f.frame_obu = true;
  f.tiles = av1_tiles_;
  f.tile_size_bytes_minus_1 = 3;
  uint32_t dwords = 0;
  if (!av1_frame_instructions(av1_headers_, f, ArrayView<uint32_t>(scratch_->av1_instructions), &dwords)) [[unlikely]] return false;
  a.instructions.instructions = ArrayView<const uint32_t>(scratch_->av1_instructions).first(dwords);
  scratch_->picture.av1 = &a;
  return true;
}

bool AmdVideoVcnEncoder::fill_picture(bool idr, uint32_t slot, uint32_t qp, uint32_t since) {
  Scratch& s = *scratch_;
  const VcnEncodeGeneration gen = stream_.context.generation;
  const bool five = gen >= VcnEncodeGeneration::Vcn5;
  const bool rc_change = !five && qp != sent_qp_;
  fill_layer(s.layer[0], qp);

  VcnEncPicture& p = s.picture;
  p = VcnEncPicture();
  p.header = task_header();
  p.need_rate_control = false;
  p.need_rc_per_pic = rc_change;
  p.layers = ArrayView<const VcnEncLayer>(s.layer);
  p.num_temporal_layers = 1;
  p.temporal_layer_index = 0;
  p.quality = VcnEncQualityParams();   // no VBAQ, no scene-change detection, no two-pass search-centre map
  const bool codec_filled = av1() ? fill_av1(idr, since) : (hevc() ? fill_hevc(idr, since) : fill_h264(idr, since));
  if (!codec_filled) [[unlikely]] return false;

  p.params.pic_type = idr ? kRencodePictureTypeI : kRencodePictureTypeP;
  p.params.allowed_max_bitstream_size = bitstream_bytes_;
  p.params.input_luma_address = input_.gpu_address;
  p.params.input_chroma_address = input_.gpu_address + input_chroma_;
  p.params.input_pic_luma_pitch = input_pitch_;
  p.params.input_pic_chroma_pitch = input_pitch_;
  p.params.input_pic_swizzle_mode = kRencodeInputSwizzleModeLinear;
  p.params.reference_picture_index = idr ? kNoReference : reference_.slot;
  p.params.reconstructed_picture_index = slot;

  VcnEncCtx& c = s.context;
  c = VcnEncCtx();
  c.context_address = dpb_piece_.gpu_address;
  c.swizzle_mode = kRencodeRecSwizzleModeLinear;
  c.rec_luma_pitch = dpb_.pitch;
  c.rec_chroma_pitch = dpb_.chroma_pitch;
  c.num_reconstructed_pictures = kReconstructedPictures;
  c.colloc_buffer_offset = dpb_.has_colocated ? static_cast<uint32_t>(dpb_.colocated) : kRencodeInvalidColocOffset;
  c.two_pass_search_center_map_offset = dpb_.has_search_map ? static_cast<uint32_t>(dpb_.search_map) : 0;
  c.pre_encode_input_picture_rgb_red_offset = static_cast<uint32_t>(dpb_.rgb[0]);
  c.pre_encode_input_picture_rgb_green_offset = static_cast<uint32_t>(dpb_.rgb[1]);
  c.pre_encode_input_picture_rgb_blue_offset = static_cast<uint32_t>(dpb_.rgb[2]);
  VcnEncCtxOverride& o = s.context_override;
  o = VcnEncCtxOverride();
  for (uint32_t i = 0; i < kReconstructedPictures; ++i) {
    const EncodePicture& pic = dpb_.picture[i];
    c.reconstructed_pictures_luma_offset[i] = static_cast<uint32_t>(pic.luma);
    c.reconstructed_pictures_chroma_offset[i] = static_cast<uint32_t>(pic.chroma);
    c.reconstructed_pictures_frame_context_buffer_offset[i] = static_cast<uint32_t>(pic.metadata);
    c.reconstructed_pictures_h264_colloc_buffer_offset[i] = dpb_.has_colocated ? static_cast<uint32_t>(pic.colocated) : kRencodeInvalidColocOffset;
    c.reconstructed_pictures_encode_metadata_offset[i] = 0;   // the 1024 bytes at the start of the picture's metadata block
    // AV1: the picture's CDF frame context and CDEF context (9.3: in the DPB before VCN 5, relative to the metadata block on VCN 5).
    c.reconstructed_pictures_av1_av1_cdf_frame_context_offset[i] = av1() ? static_cast<uint32_t>(pic.av1_cdf) : 0;
    c.reconstructed_pictures_av1_av1_cdef_algorithm_context_offset[i] = av1() ? static_cast<uint32_t>(pic.av1_cdef) : 0;
    o.reconstructed_pictures_luma_offset[i] = static_cast<uint32_t>(pic.luma);
    o.reconstructed_pictures_chroma_offset[i] = static_cast<uint32_t>(pic.chroma);
  }
  c.av1_av1_sdb_intermediate_context_offset = av1() && dpb_.has_sdb ? static_cast<uint32_t>(dpb_.sdb) : 0;
  p.context = &c;
  if (five) {
    c.metadata_address = metadata_.gpu_address;
    p.context_override = &o;
    p.metadata.metadata_address = metadata_.gpu_address;
    p.metadata.two_pass_search_center_map_offset = dpb_.has_search_map ? static_cast<uint32_t>(dpb_.search_map) : 0;
  }

  p.bitstream.mode = kRencodeVideoBitstreamBufferModeLinear;
  p.bitstream.bitstream_address = bitstream_.gpu_address;
  p.bitstream.video_bitstream_buffer_size = bitstream_bytes_;
  p.bitstream.video_bitstream_data_offset = 0;
  p.feedback.mode = kRencodeFeedbackBufferModeLinear;
  p.feedback.feedback_address = feedback_.gpu_address;
  p.feedback.feedback_buffer_size = kFeedbackBufferSize;
  p.feedback.feedback_data_size = kFeedbackDataSize;
  p.intra_refresh.intra_refresh_mode = kRencodeIntraRefreshModeNone;
  p.qp_map.qp_map_type = kRencodeQpMapTypeNone;
  p.input_format.input_color_volume = kRencodeColorVolumeG22Bt709;
  p.input_format.input_color_space = kRencodeColorSpaceYuv;
  p.input_format.input_color_range = kRencodeColorRangeStudio;
  p.input_format.input_chroma_subsampling = kRencodeChromaSubsampling420;
  p.input_format.input_chroma_location = kRencodeChromaLocationInterstitial;
  p.input_format.input_color_bit_depth = kRencodeColorBitDepth8Bit;
  p.input_format.input_color_packing_format = kRencodeColorPackingFormatNv12;
  p.output_format.output_color_volume = kRencodeColorVolumeG22Bt709;
  p.output_format.output_color_range = kRencodeColorRangeStudio;
  p.output_format.output_chroma_location = kRencodeChromaLocationInterstitial;
  p.output_format.output_color_bit_depth = kRencodeColorBitDepth8Bit;
  p.output_format.output_chroma_subsampling = kRencodeChromaSubsampling420;
  p.preset.preset_mode = kRencodeIbOpSetBalanceEncodingMode;
  return true;
}

SubmitResult AmdVideoVcnEncoder::submit(const VideoFrame& frame) {
  if (!leased_ || wedged_) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (pending_) return SubmitResult::Full;
  if (frame.format.width != config_.width || frame.format.height != config_.height || frame.format.pixel_format != config_.input ||
      !convert_frame(frame, yuv_)) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (!open_ && !open_session()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }

  // The picture's place: an IDR starts a group of pictures (frame number and order count 0); a P picture follows the last picture, its
  // reference, and goes into the other slot.
  const uint32_t interval = config_.keyframe_interval < 1 ? 1 : config_.keyframe_interval;
  const bool idr = force_idr_ || !reference_.valid || gop_position_ + 1 >= interval;
  const uint32_t since = idr ? 0 : since_idr_ + 1;
  const uint32_t pic_order_cnt = hevc() ? since : 2 * since;
  const uint32_t slot = reference_.valid ? 1 - reference_.slot : 0;
  const uint32_t qp = idr ? qp_i_ : qp_p_;
  const bool rc_change = stream_.context.generation < VcnEncodeGeneration::Vcn5 && qp != sent_qp_;

  if (!pack_input()) [[unlikely]] {
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  mmio_fill(feedback_.cpu, 0, kFeedbackBytes, 0);
  DwordWriter w{ArrayView<uint32_t>(scratch_->ib)};
  const bool built = fill_picture(idr, slot, qp, since) && vcn_encode_picture_task(w, stream_, scratch_->picture) == EncodeStatus::Ok;
  if (!built || !run_task(static_cast<uint32_t>(w.position()))) [[unlikely]] {
    // What the firmware holds is no longer known: the next picture starts again from an IDR with the rate control sent again.
    force_idr_ = true;
    sent_qp_ = kNoReference;
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  if (rc_change) {
    sent_qp_ = qp;
    ++rc_updates_;
  }

  uint8_t raw[kVcnEncodeFeedbackBytes];
  mmio_read_bytes(feedback_.cpu, 0, ByteView(raw));
  EncodeFeedback feedback;
  if (read_vcn_encode_feedback(ConstByteView(raw), bitstream_bytes_, &feedback) != FeedbackStatus::Ready || feedback.bitstream_bytes == 0)
      [[unlikely]] {
    force_idr_ = true;
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  out_.clear();
  // H.264 / H.265: the parameter sets before an IDR picture's slice. AV1: a temporal delimiter before every frame, the sequence header
  // before a key frame.
  uint32_t header_bytes = idr ? parameter_set_bytes_ : 0;
  if (av1() && !write_av1_stream_headers(av1_headers_, idr, ByteView(parameter_sets_), &header_bytes)) [[unlikely]] {
    force_idr_ = true;
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  const uint64_t headers = header_bytes;
  if (!out_.append(ConstByteView(parameter_sets_).first(headers)) || !out_.put_zeros(feedback.bitstream_bytes)) [[unlikely]] {
    force_idr_ = true;
    ++stats_.errors;
    return SubmitResult::Invalid;
  }
  mmio_read_bytes(bitstream_.cpu, 0, out_.writable_view().subview(headers, feedback.bitstream_bytes));

  // The reconstruction in `slot` is the next picture's reference.
  reference_.valid = true;
  reference_.slot = slot;
  reference_.pic_type = idr ? kRencodePictureTypeI : kRencodePictureTypeP;
  reference_.pic_order_cnt = pic_order_cnt;
  gop_position_ = idr ? 0 : gop_position_ + 1;
  since_idr_ = since;
  if (idr) ++idr_pic_id_;
  force_idr_ = false;
  ++encoded_;
  ++stats_.frames;
  pts_ = frame.pts_us;
  key_ = idr;
  pending_ = true;
  return SubmitResult::Accepted;
}

bool AmdVideoVcnEncoder::receive(VideoPacket* packet) {
  if (!pending_) return false;
  pending_ = false;
  packet->data = out_.view();
  packet->pts_us = pts_;
  packet->keyframe = key_;
  ++stats_.packets;
  stats_.bytes += packet->data.size();
  return true;
}

// --- the engine

// A session on the engine, counted while it is open; the inner session is closed (its destroy task sent) before the count drops.
class AmdVideoVcnEncodeEngine::Session final : public IVideoEncoder {
 public:
  Session(UniquePointer<AmdVideoVcnEncoder> inner, uint32_t* open) : inner_(util::move(inner)), open_(open) {
    __atomic_add_fetch(open_, 1, __ATOMIC_ACQ_REL);
  }
  ~Session() {
    inner_.reset();
    __atomic_sub_fetch(open_, 1, __ATOMIC_ACQ_REL);
  }
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;
  VideoCodec codec() const override { return inner_->codec(); }
  SubmitResult submit(const VideoFrame& frame) override { return inner_->submit(frame); }
  bool receive(VideoPacket* packet) override { return inner_->receive(packet); }
  void flush() override { inner_->flush(); }
  VideoCodecStatistics statistics() const override { return inner_->statistics(); }

 private:
  UniquePointer<AmdVideoVcnEncoder> inner_;
  uint32_t* open_;
};

AmdVideoVcnEncodeEngine::AmdVideoVcnEncodeEngine(allocators::IAllocator& allocator, driver::ITimeSource& time)
    : allocator_(allocator), time_(time), av1_cdf_(allocator) {}

AmdVideoVcnEncodeEngine::~AmdVideoVcnEncodeEngine() { disable(); }

namespace {

uint32_t codec_bit(VideoCodec codec) { return codec_mask(codec); }

// `codecs`: what passed; `av1_table`: the engine's capability table lists AV1 encode; `av1_cdf`: the default CDF table was handed over.
const char* ready_status(uint32_t codecs, bool av1_table, bool av1_cdf) {
  const uint32_t h264 = codec_bit(VideoCodec::H264), hevc = codec_bit(VideoCodec::Hevc), av1 = codec_bit(VideoCodec::Av1);
  if (codecs == (h264 | hevc | av1)) return "H.264, H.265 and AV1 encode on the engine (self-tests passed)";
  if (codecs == (h264 | hevc)) {
    if (av1_table && !av1_cdf) return "H.264 and H.265 encode on the engine (self-tests passed; AV1 on the CPU: no default CDF table)";
    if (av1_table) return "H.264 and H.265 encode on the engine (self-tests passed; the AV1 self-test failed)";
    return "H.264 and H.265 encode on the engine (self-tests passed)";
  }
  if (codecs == h264) return "H.264 encode on the engine (self-test passed; no H.265 encode)";
  if (codecs == hevc) return "H.265 encode on the engine (self-test passed; H.264 on the CPU)";
  if (codecs == av1) return "AV1 encode on the engine (self-test passed; H.264 and H.265 on the CPU)";
  if ((codecs & av1) != 0) return "AV1 and one of H.264 / H.265 encode on the engine (self-tests passed)";
  return "encode on the engine (self-tests passed)";
}

}  // namespace

void AmdVideoVcnEncodeEngine::tear_down() {
  __atomic_store_n(&ready_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&set_up_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&wedged_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&codecs_, 0u, __ATOMIC_RELEASE);
  work_ = AmdVcnWorkMemory();
  caps_h264_ = CodecCap();
  caps_hevc_ = CodecCap();
  caps_av1_ = CodecCap();
  av1_cdf_.clear();
  config_ = AmdVideoVcnEncodeConfig();
}

void AmdVideoVcnEncodeEngine::disable() {
  kernel::ScopedMutex guard(mutex_);
  const bool was_set_up = __atomic_load_n(&set_up_, __ATOMIC_ACQUIRE);
  tear_down();
  if (was_set_up) set_status("encode engine given up");
}

AmdVideoVcnEncodeTarget AmdVideoVcnEncodeEngine::target() {
  AmdVideoVcnEncodeTarget t;
  t.ring = config_.ring;
  t.time = &time_;
  t.memory = &work_;
  t.vcn = config_.vcn;
  t.interface_version = config_.interface_version;
  t.signature = config_.signature;
  t.job_timeout_us = config_.job_timeout_us;
  t.wedged = &wedged_;
  t.av1_default_cdf = av1_cdf_.view();
  return t;
}

namespace {

// The CPU decoder of a self-test, by codec.
class SelfTestDecoder {
 public:
  SelfTestDecoder(allocators::IAllocator& allocator, VideoCodec codec) : codec_(codec), h264_(allocator), hevc_(allocator), av1_(allocator) {}
  bool decode(ConstByteView data, int64_t pts) {
    switch (codec_) {
      case VideoCodec::Hevc: return hevc_.decode(data, pts);
      case VideoCodec::Av1: return av1_.decode(data, pts);
      default: return h264_.decode(data, pts);
    }
  }
  bool receive(VideoFrame* out) {
    switch (codec_) {
      case VideoCodec::Hevc: return hevc_.receive(out);
      case VideoCodec::Av1: return av1_.receive(out);
      default: return h264_.receive(out);
    }
  }
  void flush() {
    switch (codec_) {
      case VideoCodec::Hevc: hevc_.flush(); break;
      case VideoCodec::Av1: av1_.flush(); break;
      default: h264_.flush(); break;
    }
  }

 private:
  VideoCodec codec_;
  H264Decoder h264_;
  H265Decoder hevc_;
  Av1Decoder av1_;
};

}  // namespace

AmdVideoVcnEncodeEngine::TestOutcome AmdVideoVcnEncodeEngine::self_test(VideoCodec codec) {
  bool passed = false;
  {
    // (The session is closed, its destroy task sent, before the outcome is read.)
    EncoderConfig config;
    config.codec = codec;
    config.width = kSelfTestWidth;
    config.height = kSelfTestHeight;
    config.input = PixelFormat::I420;
    config.quality = 75;
    config.keyframe_interval = kSelfTestPictures;
    AmdVideoVcnEncoder session(allocator_, target(), config);
    SelfTestDecoder decoder(allocator_, codec);
    VideoFrameBuffer source(allocator_);
    if (session.prepare() && source.allocate({kSelfTestWidth, kSelfTestHeight, PixelFormat::I420})) {
      passed = true;
      for (uint32_t i = 0; passed && i < kSelfTestPictures; ++i) {
        paint_encode_test_picture(source, kSelfTestWidth, kSelfTestHeight, i);
        VideoPacket packet;
        VideoFrame out;
        passed = session.submit(source.frame(int64_t{i} * 1000, i == 0)) == SubmitResult::Accepted && session.receive(&packet) &&
                 packet.data.size() != 0 && packet.keyframe == (i == 0) && decoder.decode(packet.data, packet.pts_us);
        if (passed && !decoder.receive(&out)) {
          decoder.flush();
          passed = decoder.receive(&out);
        }
        passed = passed && out.format.width == kSelfTestWidth && out.format.height == kSelfTestHeight &&
                 encode_luma_error(source.frame(0, true), out, kSelfTestWidth, kSelfTestHeight) <= kMaxSelfTestError;
      }
    }
  }
  if (__atomic_load_n(&wedged_, __ATOMIC_ACQUIRE)) [[unlikely]] return TestOutcome::Wedged;
  return passed ? TestOutcome::Passed : TestOutcome::Failed;
}

EncodeEnable AmdVideoVcnEncodeEngine::enable(const AmdVideoVcnEncodeConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  tear_down();
  VcnEncodeGeneration generation;
  if (!vcn_encode_generation(vcn_model(config.vcn), &generation) || !config.ring || config.ring->flavor() != RingFlavor::VcnEncode)
      [[unlikely]] {
    set_status("no VCN encoder or no encode ring");
    return EncodeEnable::BadConfig;
  }
  if (config.interface_version == 0) [[unlikely]] {
    set_status("the firmware reports no encoder interface version");
    return EncodeEnable::BadConfig;
  }
  CapsPair caps;
  if (!video_caps(config.vcn, config.instance, config.codec_disable_mask, &caps)) [[unlikely]] {
    set_status("no capability table for this VCN version");
    return EncodeEnable::BadConfig;
  }
  const bool table_h264 = caps.encode[CapsCodec::Avc].valid, table_hevc = caps.encode[CapsCodec::Hevc].valid;
  // AV1 needs VCN 4 or later (the table says so) and the firmware's default CDF table, which the configuration must carry.
  const bool table_av1 = caps.encode[CapsCodec::Av1].valid && generation >= VcnEncodeGeneration::Vcn4;
  const bool av1_cdf = config.av1_default_cdf.size() == kEncodeAv1CdfBytes;
  if (!table_h264 && !table_hevc && !(table_av1 && av1_cdf)) {
    set_status("the engine encodes nothing a session here runs");
    return EncodeEnable::NoEncode;
  }
  if (!work_.configure(config.mapper, config.work_gpu, config.work_physical, config.work_bytes)) [[unlikely]] {
    tear_down();
    set_status("no work memory for encoding");
    return EncodeEnable::BadConfig;
  }
  if (table_av1 && av1_cdf && !av1_cdf_.append(config.av1_default_cdf)) [[unlikely]] {
    tear_down();
    set_status("no memory for the AV1 default CDF table");
    return EncodeEnable::BadConfig;
  }
  config_ = config;
  config_.av1_default_cdf = ConstByteView();   // (the engine's copy is the one sessions use)
  caps_h264_ = caps.encode[CapsCodec::Avc];
  caps_hevc_ = caps.encode[CapsCodec::Hevc];
  caps_av1_ = caps.encode[CapsCodec::Av1];
  __atomic_store_n(&set_up_, true, __ATOMIC_RELEASE);

  // H.264 first, then H.265, then AV1; a self-test job that never finished ends the whole engine.
  uint32_t codecs = 0;
  const VideoCodec order[] = {VideoCodec::H264, VideoCodec::Hevc, VideoCodec::Av1};
  for (const VideoCodec codec : order) {
    const bool listed = codec == VideoCodec::H264 ? table_h264 : (codec == VideoCodec::Hevc ? table_hevc : table_av1 && av1_cdf);
    if (!listed) continue;
    switch (self_test(codec)) {
      case TestOutcome::Passed: codecs |= codec_bit(codec); break;
      case TestOutcome::Failed: break;
      case TestOutcome::Wedged:
        tear_down();
        set_status("an encode self-test job never finished; encoding runs on the CPU");
        return EncodeEnable::EngineFailed;
    }
  }
  if (codecs == 0) {
    tear_down();
    set_status("the encode self-test failed; encoding runs on the CPU");
    return EncodeEnable::TestFailed;
  }
  __atomic_store_n(&codecs_, codecs, __ATOMIC_RELEASE);
  __atomic_store_n(&ready_, true, __ATOMIC_RELEASE);
  set_status(ready_status(codecs, table_av1, av1_cdf));
  return EncodeEnable::Enabled;
}

UniquePointer<IVideoEncoder> AmdVideoVcnEncodeEngine::create_encoder(const EncoderConfig& config) {
  kernel::ScopedMutex guard(mutex_);
  if (!ready() || !running() || (codecs() & codec_bit(config.codec)) == 0) return UniquePointer<IVideoEncoder>();
  // 1.3: the table's largest picture for the codec.
  const CodecCap& caps = config.codec == VideoCodec::Hevc ? caps_hevc_ : (config.codec == VideoCodec::Av1 ? caps_av1_ : caps_h264_);
  if (config.width > caps.max_width || config.height > caps.max_height) return UniquePointer<IVideoEncoder>();
  if (caps.max_pixels_per_frame != 0 && uint64_t{config.width} * config.height > caps.max_pixels_per_frame) return UniquePointer<IVideoEncoder>();
  UniquePointer<AmdVideoVcnEncoder> session = UniquePointer<AmdVideoVcnEncoder>::make(allocator_, allocator_, target(), config);
  if (!session || !session->prepare()) return UniquePointer<IVideoEncoder>();
  UniquePointer<Session> counted = UniquePointer<Session>::make(allocator_, util::move(session), &open_sessions_);
  if (!counted) [[unlikely]] return UniquePointer<IVideoEncoder>();
  return UniquePointer<IVideoEncoder>(util::move(counted));
}

}  // namespace hardware::amd_video
