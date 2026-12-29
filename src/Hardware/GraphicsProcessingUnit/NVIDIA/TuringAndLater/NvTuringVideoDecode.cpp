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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideoDecode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPushGroup.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringStruct.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVideo.hpp"

namespace hardware::nv_turing {

namespace mf = nv_memfifo;
namespace dec = vmthd::nvdec;
namespace enc = vmthd::nvenc;
namespace jpg = vmthd::nvjpg;
namespace pic = vstruct::nvdec_h264_pic_s;
namespace dpb = vstruct::nvdec_dpb_entry_s;
namespace st = vstruct::nvdec_status_s;

namespace {

// The common methods sit at the same offsets on all three engines (13.2), and the SEMAPHORE_D and EXECUTE fields this file writes
// (STRUCTURE_SIZE ONE/FOUR, AWAKEN_ENABLE, OPERATION, FLUSH_DISABLE; NOTIFY, NOTIFY_ON, AWAKEN) at the same bits: one encoding serves
// every engine, and these checks keep it so if the companion changes.
static_assert(dec::kSetApplicationId == enc::kSetApplicationId && dec::kSetApplicationId == jpg::kSetApplicationId);
static_assert(dec::kSetWatchdogTimer == enc::kSetWatchdogTimer && dec::kSetWatchdogTimer == jpg::kSetWatchdogTimer);
static_assert(dec::kSemaphoreA == enc::kSemaphoreA && dec::kSemaphoreA == jpg::kSemaphoreA);
static_assert(dec::kSemaphoreB == dec::kSemaphoreA + 4 && dec::kSemaphoreC == dec::kSemaphoreA + 8);
static_assert(enc::kSemaphoreB == dec::kSemaphoreB && enc::kSemaphoreC == dec::kSemaphoreC && jpg::kSemaphoreB == dec::kSemaphoreB &&
              jpg::kSemaphoreC == dec::kSemaphoreC);
static_assert(dec::kSemaphoreD == enc::kSemaphoreD && dec::kSemaphoreD == jpg::kSemaphoreD);
static_assert(dec::kExecute == enc::kExecute && dec::kExecute == jpg::kExecute);
static_assert(dec::kSetPredicationOffsetUpper == enc::kSetPredicationOffsetUpper &&
              dec::kSetPredicationOffsetLower == dec::kSetPredicationOffsetUpper + 4 &&
              enc::kSetPredicationOffsetLower == dec::kSetPredicationOffsetLower);
static_assert(dec::semaphore_d::kAwakenEnable.shift == enc::semaphore_d::kAwakenEnable.shift &&
              dec::semaphore_d::kAwakenEnable.shift == jpg::semaphore_d::kAwakenEnable.shift);
static_assert(dec::semaphore_d::kOperation.shift == enc::semaphore_d::kOperation.shift &&
              dec::semaphore_d::kOperation.shift == jpg::semaphore_d::kOperation.shift);
static_assert(dec::semaphore_d::kFlushDisable.shift == enc::semaphore_d::kFlushDisable.shift &&
              dec::semaphore_d::kFlushDisable.shift == jpg::semaphore_d::kFlushDisable.shift);
static_assert(dec::semaphore_d::kStructureSize.shift == 0 && enc::semaphore_d::kStructureSize.shift == 0 &&
              jpg::semaphore_d::kStructureSize.shift == 0 && dec::semaphore_d::structure_size::kFour == 1 &&
              enc::semaphore_d::structure_size::kFour == 1 && jpg::semaphore_d::structure_size::kFour == 1);
static_assert(dec::semaphore_d::operation::kTrap == enc::semaphore_d::operation::kTrap &&
              dec::semaphore_d::operation::kTrap == jpg::semaphore_d::operation::kTrap);
static_assert(dec::execute::kNotify.shift == jpg::execute::kNotify.shift && dec::execute::kNotifyOn.shift == jpg::execute::kNotifyOn.shift &&
              dec::execute::kAwaken.shift == jpg::execute::kAwaken.shift && dec::execute::kNotifyOn.shift == enc::execute::kNotifyOn.shift &&
              dec::execute::kAwaken.shift == enc::execute::kAwaken.shift && dec::execute::kPredication.shift == enc::execute::kPredication.shift &&
              dec::execute::kPredicationOp.shift == enc::execute::kPredicationOp.shift);

// NVDEC classes of 11.1 / 13.1 that the companion does not tabulate; NVK writes them with the 0xc5b0 method set (13.2).
constexpr uint16_t kNvdecWithTuringMethods[] = {0xc4b0, 0xb8b0, 0xcdb0, 0xcfb0};

template <uint64_t N>
bool find_class(const uint16_t (&classes)[N], uint16_t cls, uint32_t* bit) {
  for (uint32_t i = 0; i < N; ++i) {
    if (classes[i] == cls) {
      *bit = i;
      return true;
    }
  }
  return false;
}

bool defines(uint32_t mask, const NvTuringVideoClass& vc) { return ((mask >> vc.mask_bit) & 1u) != 0; }

// The class mask of one common method for the class's engine.
uint32_t common_mask(const NvTuringVideoClass& vc, uint32_t dec_mask, uint32_t enc_mask, uint32_t jpg_mask) {
  switch (vc.engine) {
    case NvTuringVideoEngine::Nvdec: return dec_mask;
    case NvTuringVideoEngine::Nvenc: return enc_mask;
    case NvTuringVideoEngine::Nvjpg: return jpg_mask;
  }
  return 0;
}

constexpr uint64_t kAddressLimit = uint64_t{1} << 40;

// A 256-byte aligned address below 2^40 as the NVDEC methods carry it (13.2: address >> 8).
bool offset256(uint64_t address, uint32_t* out) {
  if ((address & 0xffu) != 0 || address >= kAddressLimit) [[unlikely]] return false;
  *out = static_cast<uint32_t>(address >> 8);
  return true;
}

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }

// A value of a signed bit field in two's complement, or false when it does not fit.
bool signed_field(int32_t value, uint32_t bits, uint64_t* out) {
  const int64_t low = -(int64_t{1} << (bits - 1));
  const int64_t high = (int64_t{1} << (bits - 1)) - 1;
  if (value < low || value > high) [[unlikely]] return false;
  *out = static_cast<uint64_t>(static_cast<uint32_t>(value)) & ((uint64_t{1} << bits) - 1);
  return true;
}

// Element `index` of a structure member (a scalar or an array of 1-, 2- or 4-byte elements) as a bit field of the word view.
StructField element(const Member& member, uint32_t index = 0) {
  const uint32_t element_bytes = member.bytes / member.elements;
  return StructField{static_cast<uint16_t>(member.offset * 8 + index * element_bytes * 8), static_cast<uint8_t>(element_bytes * 8), 0};
}

class MemberWriter {
 public:
  explicit MemberWriter(ArrayView<uint32_t> words) : words_(words) {}
  void set(const Member& member, uint64_t value, uint32_t index = 0) {
    if (index >= member.elements || !nv_turing_struct_set(words_, element(member, index), value)) [[unlikely]] ok_ = false;
  }
  void set_signed(const Member& member, int32_t value, uint32_t index = 0) { set(member, static_cast<uint32_t>(value), index); }
  void field(StructField f, uint64_t value) {
    if (!nv_turing_struct_set(words_, f, value)) [[unlikely]] ok_ = false;
  }
  void signed_bits(StructField f, int32_t value) {
    uint64_t v = 0;
    if (!signed_field(value, f.bits, &v)) [[unlikely]] {
      ok_ = false;
      return;
    }
    field(f, v);
  }
  void fail() { ok_ = false; }
  [[nodiscard]] bool ok() const { return ok_; }

 private:
  ArrayView<uint32_t> words_;
  bool ok_ = true;
};

uint32_t read_member(ArrayView<const uint32_t> words, const Member& member) {
  uint64_t v = 0;
  (void)nv_turing_struct_get(words, element(member), &v);   // the caller checked the view's size
  return static_cast<uint32_t>(v);
}

// H.264 bounds of the picture size in macroblocks: sqrt(8 * MaxFS) for the largest level (6.2, MaxFS 139264; ITU-T H.264 A.3.1).
constexpr uint32_t kH264MaxDimensionInMbs = 1055;

}  // namespace

bool nv_turing_video_class(uint16_t cls, NvTuringVideoClass* out) {
  uint32_t bit = 0;
  if (find_class(dec::kClasses, cls, &bit)) {
    *out = {NvTuringVideoEngine::Nvdec, bit};
    return true;
  }
  if (find_class(kNvdecWithTuringMethods, cls, &bit)) {
    *out = {NvTuringVideoEngine::Nvdec, 0};   // the 0xc5b0 set
    return true;
  }
  if (find_class(enc::kClasses, cls, &bit)) {
    *out = {NvTuringVideoEngine::Nvenc, bit};
    return true;
  }
  if (find_class(jpg::kClasses, cls, &bit)) {
    *out = {NvTuringVideoEngine::Nvjpg, bit};
    return true;
  }
  return false;
}

bool nv_turing_video_set_application(mf::NvMemFifoPushWriter& push, uint16_t cls, uint32_t application) {
  NvTuringVideoClass vc;
  if (!nv_turing_video_class(cls, &vc)) [[unlikely]] return false;
  bool valid = false;
  switch (vc.engine) {
    case NvTuringVideoEngine::Nvdec:
      // MPEG12 1 to PASS1 0xa, HEVC_PARSER 0xc to HW_DRM_PR4_DECRYPTCONTENTMULTIPLE 0x13, DHKE 0x20.
      valid = (application >= dec::set_application_id::id::kMpeg12 && application <= dec::set_application_id::id::kPass1) ||
              (application >= dec::set_application_id::id::kHevcParser &&
               application <= dec::set_application_id::id::kHwDrmPr4Decryptcontentmultiple) ||
              application == dec::set_application_id::id::kDhke;
      break;
    case NvTuringVideoEngine::Nvenc:
      valid = application >= enc::set_application_id::id::kNvencH264 && application <= enc::set_application_id::id::kNvencAv1;
      break;
    case NvTuringVideoEngine::Nvjpg:
      valid = application == jpg::set_application_id::id::kNvjpgDecoder || application == jpg::set_application_id::id::kNvjpgEncoder;
      break;
  }
  if (!valid || !defines(common_mask(vc, dec::kSetApplicationIdClasses, enc::kSetApplicationIdClasses, jpg::kSetApplicationIdClasses), vc))
      [[unlikely]] {
    return false;
  }
  NvTuringPushGroup group(push);
  return group.finish(push.method(kNvTuringVideoSubchannel, dec::kSetApplicationId, application));
}

bool nv_turing_video_set_watchdog(mf::NvMemFifoPushWriter& push, uint16_t cls, uint32_t timer) {
  NvTuringVideoClass vc;
  if (!nv_turing_video_class(cls, &vc)) [[unlikely]] return false;
  if (!defines(common_mask(vc, dec::kSetWatchdogTimerClasses, enc::kSetWatchdogTimerClasses, jpg::kSetWatchdogTimerClasses), vc))
      [[unlikely]] {
    return false;
  }
  NvTuringPushGroup group(push);
  return group.finish(push.method(kNvTuringVideoSubchannel, dec::kSetWatchdogTimer, timer));
}

bool nv_turing_video_semaphore(mf::NvMemFifoPushWriter& push, uint16_t cls, const NvTuringVideoSemaphore& semaphore) {
  NvTuringVideoClass vc;
  if (!nv_turing_video_class(cls, &vc)) [[unlikely]] return false;
  const uint64_t alignment = semaphore.four_words ? 16 : 4;
  if ((semaphore.address & (alignment - 1)) != 0 || semaphore.address >= kAddressLimit) [[unlikely]] return false;
  const bool has_abc = defines(common_mask(vc, dec::kSemaphoreAClasses, enc::kSemaphoreAClasses, jpg::kSemaphoreAClasses), vc) &&
                       defines(common_mask(vc, dec::kSemaphoreBClasses, enc::kSemaphoreBClasses, jpg::kSemaphoreBClasses), vc) &&
                       defines(common_mask(vc, dec::kSemaphoreCClasses, enc::kSemaphoreCClasses, jpg::kSemaphoreCClasses), vc);
  const bool has_d = defines(common_mask(vc, dec::kSemaphoreDClasses, enc::kSemaphoreDClasses, jpg::kSemaphoreDClasses), vc);
  if (!has_abc || !has_d) [[unlikely]] return false;

  namespace d = dec::semaphore_d;
  const uint32_t abc[3] = {dec::semaphore_a::kUpper.place(static_cast<uint32_t>(semaphore.address >> 32)),
                           static_cast<uint32_t>(semaphore.address), semaphore.payload};
  const uint32_t value = d::kStructureSize.place(semaphore.four_words ? d::structure_size::kFour : d::structure_size::kOne) |
                         d::kAwakenEnable.place(semaphore.awaken ? 1u : 0u) |
                         d::kOperation.place(semaphore.trap ? d::operation::kTrap : d::operation::kRelease) |
                         d::kFlushDisable.place(semaphore.flush_disable ? 1u : 0u);
  NvTuringPushGroup group(push);
  bool ok = nv_turing_push_run(push, kNvTuringVideoSubchannel, dec::kSemaphoreA, abc);
  ok = ok && push.method(kNvTuringVideoSubchannel, dec::kSemaphoreD, value);
  return group.finish(ok);
}

bool nv_turing_video_execute(mf::NvMemFifoPushWriter& push, uint16_t cls, const NvTuringVideoExecute& execute) {
  NvTuringVideoClass vc;
  if (!nv_turing_video_class(cls, &vc)) [[unlikely]] return false;
  if (!defines(common_mask(vc, dec::kExecuteClasses, enc::kExecuteClasses, jpg::kExecuteClasses), vc)) [[unlikely]] return false;
  namespace e = dec::execute;
  uint32_t value = e::kNotify.place(execute.notify ? 1u : 0u) | e::kNotifyOn.place(execute.notify_on_begin ? 1u : 0u) |
                   e::kAwaken.place(execute.awaken ? 1u : 0u);
  NvTuringPushGroup group(push);
  bool ok = true;
  if (execute.predicated) {
    // NVJPG has neither the predication methods nor the EXECUTE fields.
    const bool has = vc.engine != NvTuringVideoEngine::Nvjpg &&
                     defines(vc.engine == NvTuringVideoEngine::Nvdec ? dec::kSetPredicationOffsetUpperClasses
                                                                      : enc::kSetPredicationOffsetUpperClasses, vc) &&
                     defines(vc.engine == NvTuringVideoEngine::Nvdec ? dec::kSetPredicationOffsetLowerClasses
                                                                      : enc::kSetPredicationOffsetLowerClasses, vc);
    if (!has || (execute.predicate_address & 3u) != 0 || execute.predicate_address >= kAddressLimit) [[unlikely]] return false;
    const uint32_t offset[2] = {dec::set_predication_offset_upper::kOffset.place(static_cast<uint32_t>(execute.predicate_address >> 32)),
                                static_cast<uint32_t>(execute.predicate_address)};
    ok = nv_turing_push_run(push, kNvTuringVideoSubchannel, dec::kSetPredicationOffsetUpper, offset);
    value |= e::kPredication.place(e::predication::kEnable) |
             e::kPredicationOp.place(execute.run_when_not_zero ? e::predication_op::kNotEqualZero : e::predication_op::kEqualZero);
  }
  ok = ok && push.method(kNvTuringVideoSubchannel, dec::kExecute, value);
  return group.finish(ok);
}

// ---- H.264 ----

bool nv_turing_h264_session_sizes(uint32_t width_in_mbs, uint32_t height_in_map_units, uint32_t max_num_ref_frames,
                                  NvTuringH264SessionSizes* out) {
  if (width_in_mbs == 0 || width_in_mbs > kH264MaxDimensionInMbs || height_in_map_units == 0 ||
      height_in_map_units > kH264MaxDimensionInMbs || max_num_ref_frames > 16) [[unlikely]] {
    return false;
  }
  // Both factors are at most 1056 and 1055, so neither product nor the subtraction (at least 64 - 63) can wrap.
  const uint64_t w = width_in_mbs;
  const uint64_t coloc_one = align_up(align_up(height_in_map_units, 2) * w * 64 - 63, 256);
  out->coloc = coloc_one * (uint64_t{max_num_ref_frames} + 1);
  out->mbhist = align_up(w * 104, 256);
  out->history = align_up(w * 0x300, 512);
  return true;
}

bool nv_turing_h264_dpb_entry(ArrayView<uint32_t> words, const NvTuringH264Reference& reference) {
  if (words.size() != dpb::kBytes / 4) [[unlikely]] return false;
  words.fill(0);
  if (reference.slot >= kNvTuringH264Slots || (!reference.top_field && !reference.bottom_field)) [[unlikely]] return false;
  const uint32_t marking = reference.long_term ? 2 : 1;
  NvTuringStructWriter w(words);
  w.set(dpb::kIndex, reference.slot);
  w.set(dpb::kColIdx, reference.slot);
  w.set(dpb::kState, (reference.top_field ? 1u : 0u) | (reference.bottom_field ? 2u : 0u));
  w.set(dpb::kIsLongTerm, reference.long_term ? 1 : 0);
  w.set(dpb::kNotExisting, reference.non_existing ? 1 : 0);
  w.set(dpb::kIsField, reference.is_field ? 1 : 0);
  w.set(dpb::kTopFieldMarking, reference.top_field ? marking : 0);
  w.set(dpb::kBottomFieldMarking, reference.bottom_field ? marking : 0);
  MemberWriter m(words);
  m.set(dpb::kFieldordercnt, reference.field_order_count[0], 0);
  m.set(dpb::kFieldordercnt, reference.field_order_count[1], 1);
  m.set_signed(dpb::kFrameidx, reference.frame_index);
  if (!w.ok() || !m.ok()) [[unlikely]] {
    words.fill(0);
    return false;
  }
  return true;
}

namespace {

bool h264_picture_in_range(const NvTuringH264Picture& p) {
  bool ok = p.slice_count != 0 && p.log2_max_pic_order_cnt_lsb_minus4 <= 12 && p.log2_max_frame_num_minus4 <= 12 &&
            p.chroma_format_idc <= 3 && p.pic_order_cnt_type <= 2 && p.max_num_ref_frames <= 16 &&
            p.num_ref_idx_l0_default_active_minus1 <= 31 && p.num_ref_idx_l1_default_active_minus1 <= 31 &&
            p.weighted_bipred_idc <= 2 && p.pic_init_qp_minus26 >= -26 && p.pic_init_qp_minus26 <= 25 &&
            p.chroma_qp_index_offset >= -12 && p.chroma_qp_index_offset <= 12 && p.second_chroma_qp_index_offset >= -12 &&
            p.second_chroma_qp_index_offset <= 12 && p.current_slot < kNvTuringH264Slots && p.luma_pitch != 0 &&
            p.chroma_pitch != 0 && (p.chroma_pitch & 1u) == 0 && p.gob_height_log2 >= 1 && p.gob_height_log2 <= 8 &&
            p.references.size() <= kNvTuringH264DpbEntries;
  // frame_num is below MaxFrameNum = 2^(log2_max_frame_num_minus4 + 4) (7.4.3) and the field fits in 16 bits.
  ok = ok && (uint64_t{p.frame_num} >> (p.log2_max_frame_num_minus4 + 4)) == 0;
  // field_pic_flag is only present without frame_mbs_only_flag, bottom_field_flag and a second field only with field_pic_flag, and
  // MBAFF only with frames and fields (7.4.2.1, 7.4.3).
  ok = ok && !(p.frame_mbs_only_flag && (p.field_pic_flag || p.mb_adaptive_frame_field_flag));
  ok = ok && (p.field_pic_flag || (!p.bottom_field_flag && !p.second_field));
  return ok;
}

}  // namespace

bool nv_turing_h264_picture(ArrayView<uint32_t> words, const NvTuringH264Picture& p) {
  if (words.size() != kNvTuringH264PictureWords) [[unlikely]] return false;
  static_assert(pic::kBytes == kNvTuringH264PictureWords * 4);
  words.fill(0);
  NvTuringH264SessionSizes sizes;
  if (!h264_picture_in_range(p) || !nv_turing_h264_session_sizes(p.width_in_mbs, p.height_in_map_units, p.max_num_ref_frames, &sizes))
      [[unlikely]] {
    return false;
  }
  constexpr uint32_t kEosBytes = 16;
  if (p.bitstream_bytes > UINT32_MAX - kEosBytes) [[unlikely]] return false;

  MemberWriter m(words);
  // The end-of-sequence marker: 00 00 01 0b twice, then zero bytes (13.3 step 1).
  constexpr uint8_t kEos[8] = {0x00, 0x00, 0x01, 0x0b, 0x00, 0x00, 0x01, 0x0b};
  for (uint32_t i = 0; i < 8; ++i) m.set(pic::kEos, kEos[i], i);
  m.set(pic::kExpliciteospresentflag, 1);
  m.set(pic::kStreamLen, p.bitstream_bytes + kEosBytes);
  m.set(pic::kSliceCount, p.slice_count);
  m.set(pic::kMbhistBufferSize, sizes.mbhist);
  m.set(pic::kGptimerTimeoutValue, kNvTuringH264GpTimerTimeout);
  m.set(pic::kLog2MaxPicOrderCntLsbMinus4, p.log2_max_pic_order_cnt_lsb_minus4);
  m.set(pic::kDeltaPicOrderAlwaysZeroFlag, p.delta_pic_order_always_zero_flag ? 1 : 0);
  m.set(pic::kFrameMbsOnlyFlag, p.frame_mbs_only_flag ? 1 : 0);
  m.set(pic::kPicwidthinmbs, p.width_in_mbs);
  // FrameHeightInMbs = (2 - frame_mbs_only_flag) * PicHeightInMapUnits (7.4.2.1.1).
  m.set(pic::kFrameheightinmbs, p.height_in_map_units * (p.frame_mbs_only_flag ? 1u : 2u));
  m.field(pic::kTileformat, 1);                      // block linear
  m.field(pic::kGobHeight, p.gob_height_log2 - 1);
  m.set(pic::kEntropyCodingModeFlag, p.entropy_coding_mode_flag ? 1 : 0);
  m.set(pic::kPicOrderPresentFlag, p.bottom_field_pic_order_in_frame_present_flag ? 1 : 0);
  m.set(pic::kNumRefIdxL0ActiveMinus1, p.num_ref_idx_l0_default_active_minus1);
  m.set(pic::kNumRefIdxL1ActiveMinus1, p.num_ref_idx_l1_default_active_minus1);
  m.set(pic::kDeblockingFilterControlPresentFlag, p.deblocking_filter_control_present_flag ? 1 : 0);
  m.set(pic::kRedundantPicCntPresentFlag, p.redundant_pic_cnt_present_flag ? 1 : 0);
  m.set(pic::kTransform8x8ModeFlag, p.transform_8x8_mode_flag ? 1 : 0);
  m.set(pic::kPitchLuma, p.luma_pitch);
  m.set(pic::kPitchChroma, p.chroma_pitch);
  m.set(pic::kLumaBotOffset, p.width_in_mbs * 16);
  m.set(pic::kChromaBotOffset, p.chroma_pitch / 2);
  m.set(pic::kHistbuffersize, sizes.history / 256);
  m.field(pic::kMbaffframeflag, (p.mb_adaptive_frame_field_flag && !p.field_pic_flag) ? 1 : 0);
  m.field(pic::kDirect8x8InferenceFlag, p.direct_8x8_inference_flag ? 1 : 0);
  m.field(pic::kWeightedPredFlag, p.weighted_pred_flag ? 1 : 0);
  m.field(pic::kConstrainedIntraPredFlag, p.constrained_intra_pred_flag ? 1 : 0);
  m.field(pic::kRefPicFlag, p.ref_pic_flag ? 1 : 0);
  m.field(pic::kFieldPicFlag, p.field_pic_flag ? 1 : 0);
  m.field(pic::kBottomFieldFlag, p.bottom_field_flag ? 1 : 0);
  m.field(pic::kSecondField, p.second_field ? 1 : 0);
  m.field(pic::kLog2MaxFrameNumMinus4, p.log2_max_frame_num_minus4);
  m.field(pic::kChromaFormatIdc, p.chroma_format_idc);
  m.field(pic::kPicOrderCntType, p.pic_order_cnt_type);
  m.signed_bits(pic::kPicInitQpMinus26, p.pic_init_qp_minus26);
  m.signed_bits(pic::kChromaQpIndexOffset, p.chroma_qp_index_offset);
  m.signed_bits(pic::kSecondChromaQpIndexOffset, p.second_chroma_qp_index_offset);
  m.field(pic::kWeightedBipredIdc, p.weighted_bipred_idc);
  m.field(pic::kCurrpicidx, p.current_slot);
  m.field(pic::kCurrcolidx, p.current_slot);
  m.field(pic::kFrameNum, p.frame_num);
  m.field(pic::kFrameSurfaces, p.frame_surfaces ? 1 : 0);
  m.field(pic::kOutputMemoryLayout, p.output_memory_layout ? 1 : 0);
  m.set_signed(pic::kCurrfieldordercnt, p.field_order_count[0], 0);
  m.set_signed(pic::kCurrfieldordercnt, p.field_order_count[1], 1);
  m.field(pic::kLosslessIpred8x8FilterEnable, p.lossless_ipred8x8_filter_enable ? 1 : 0);
  m.field(pic::kQpprimeYZeroTransformBypassFlag, p.qpprime_y_zero_transform_bypass_flag ? 1 : 0);

  static_assert(pic::kWeightscale.elements == 6 * 16 && pic::kWeightscale8x8.elements == 2 * 64);
  for (uint32_t list = 0; list < 6; ++list) {
    for (uint32_t i = 0; i < 16; ++i) m.set(pic::kWeightscale, p.has_scaling_lists ? p.weight_scale_4x4[list][i] : 16, list * 16 + i);
  }
  for (uint32_t list = 0; list < 2; ++list) {
    for (uint32_t i = 0; i < 64; ++i) m.set(pic::kWeightscale8x8, p.has_scaling_lists ? p.weight_scale_8x8[list][i] : 16, list * 64 + i);
  }

  static_assert(pic::kDpb.elements == kNvTuringH264DpbEntries && pic::kDpb.bytes == kNvTuringH264DpbEntries * dpb::kBytes);
  uint32_t entry = 0;
  for (const NvTuringH264Reference& reference : p.references) {
    if (!nv_turing_h264_dpb_entry(words.subview(pic::kDpb.offset / 4 + entry * (dpb::kBytes / 4), dpb::kBytes / 4), reference))
        [[unlikely]] {
      m.fail();
      break;
    }
    ++entry;
  }
  if (!m.ok()) [[unlikely]] {
    words.fill(0);
    return false;
  }
  return true;
}

bool nv_turing_h264_slice_offsets(ArrayView<uint32_t> out, ArrayView<const uint32_t> starts, uint32_t end) {
  if (starts.size() == 0 || out.size() != starts.size() + 1) [[unlikely]] return false;
  uint32_t previous = 0;
  for (const uint32_t start : starts) {
    if (start < previous) [[unlikely]] return false;
    previous = start;
  }
  if (end < previous) [[unlikely]] return false;
  uint64_t i = 0;
  for (const uint32_t start : starts) out[i++] = start;
  out[i] = end;
  return true;
}

bool nv_turing_nvdec_h264_decode(mf::NvMemFifoPushWriter& push, uint16_t nvdec_class, const NvTuringH264Decode& d) {
  NvTuringVideoClass vc;
  if (!nv_turing_video_class(nvdec_class, &vc) || vc.engine != NvTuringVideoEngine::Nvdec || d.max_num_ref_frames > 16) [[unlikely]] {
    return false;
  }
  constexpr uint32_t kUsed[] = {dec::kSetApplicationIdClasses,    dec::kSetControlParamsClasses,     dec::kSetDrvPicSetupOffsetClasses,
                                dec::kSetInBufBaseOffsetClasses,  dec::kSetPictureIndexClasses,      dec::kSetSliceOffsetsBufOffsetClasses,
                                dec::kSetColocDataOffsetClasses,  dec::kSetHistoryOffsetClasses,     dec::kSetNvdecStatusOffsetClasses,
                                dec::kSetPictureLumaOffset0Classes, dec::kSetPictureChromaOffset16Classes,
                                dec::kH264SetMbhistBufOffsetClasses, dec::kExecuteClasses};
  for (const uint32_t mask : kUsed) {
    if (!defines(mask, vc)) [[unlikely]] return false;
  }
  static_assert(dec::kSetInBufBaseOffset == dec::kSetDrvPicSetupOffset + 4 && dec::kSetHistoryOffset == dec::kSetDrvPicSetupOffset + 20);
  static_assert(dec::kSetPictureChromaOffset0 == dec::kSetPictureLumaOffset0 + 4 * kNvTuringH264Slots &&
                dec::kSetPictureChromaOffset16 == dec::kSetPictureLumaOffset0 + 4 * (2 * kNvTuringH264Slots - 1));

  uint32_t buffers[6] = {};
  uint32_t status = 0, mbhist = 0;
  bool ok = offset256(d.picture_setup, &buffers[0]) && offset256(d.bitstream, &buffers[1]) && offset256(d.slice_offsets, &buffers[3]) &&
            offset256(d.coloc, &buffers[4]) && offset256(d.history, &buffers[5]) && offset256(d.status, &status) &&
            offset256(d.mbhist, &mbhist);
  buffers[2] = d.frame_counter;
  uint32_t planes[2 * kNvTuringH264Slots] = {};
  for (uint32_t i = 0; i < kNvTuringH264Slots; ++i) {
    ok = ok && offset256(d.luma[i], &planes[i]) && offset256(d.chroma[i], &planes[kNvTuringH264Slots + i]);
  }
  if (!ok) [[unlikely]] return false;

  namespace c = dec::set_control_params;
  const uint32_t error_frame = d.max_num_ref_frames != 0 ? d.frame_counter % d.max_num_ref_frames : 0;
  const uint32_t control = c::kCodecType.place(c::codec_type::kH264) | c::kGptimerOn.place(1) | c::kErrConcealOn.place(1) |
                           c::kErrorFrmIdx.place(error_frame) | c::kMbtimerOn.place(1);

  NvTuringPushGroup group(push);
  ok = push.method(kNvTuringVideoSubchannel, dec::kSetApplicationId, dec::set_application_id::id::kH264);
  ok = ok && push.method(kNvTuringVideoSubchannel, dec::kSetControlParams, control);
  ok = ok && nv_turing_push_run(push, kNvTuringVideoSubchannel, dec::kSetDrvPicSetupOffset, buffers);
  ok = ok && push.method(kNvTuringVideoSubchannel, dec::kSetNvdecStatusOffset, status);
  ok = ok && nv_turing_push_run(push, kNvTuringVideoSubchannel, dec::kSetPictureLumaOffset0, planes);
  ok = ok && push.method(kNvTuringVideoSubchannel, dec::kH264SetMbhistBufOffset, mbhist);
  ok = ok && nv_turing_video_execute(push, nvdec_class, NvTuringVideoExecute{});
  ok = ok && nv_turing_video_semaphore(push, nvdec_class, d.completion);
  return group.finish(ok);
}

bool nv_turing_nvdec_read_status(ArrayView<const uint32_t> words, NvTuringNvdecStatus* out) {
  if (words.size() < st::kBytes / 4) [[unlikely]] return false;
  out->mbs_correctly_decoded = read_member(words, st::kMbsCorrectlyDecoded);
  out->mbs_in_error = read_member(words, st::kMbsInError);
  out->cycle_count = read_member(words, st::kCycleCount);
  out->error_status = read_member(words, st::kErrorStatus);
  out->slice_header_error_code = read_member(words, st::kSliceHeaderErrorCode);
  return true;
}

// ---- Other codecs ----

namespace {
constexpr uint32_t kMaxCodecDimension = 65536;
constexpr uint64_t ceil_div(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }
}  // namespace

bool nv_turing_hevc_buffer_sizes(uint32_t width, uint32_t height, NvTuringHevcBufferSizes* out) {
  if (width == 0 || width > kMaxCodecDimension || height == 0 || height > kMaxCodecDimension) [[unlikely]] return false;
  // 640 = align(632, 128): the deblocking top buffer's bytes per 16-pixel column.
  out->deblock_top = align_up((align_up(width, 16) / 16 + 2) * 640, 256);
  out->deblock_left = align_up((align_up(height, 16) / 16 + 2) * 512, 256);
  out->sao_left = align_up((align_up(height, 16) / 16 + 2) * 768, 256);
  return true;
}

bool nv_turing_vp9_buffer_sizes(uint32_t width, uint32_t height, NvTuringVp9BufferSizes* out) {
  if (width == 0 || width > kMaxCodecDimension || height == 0 || height > kMaxCodecDimension) [[unlikely]] return false;
  const uint64_t columns = ceil_div(width, 64), rows = ceil_div(height, 64);
  out->deblock_top = align_up((align_up(width, 64) / 64 + 2) * 2048, 256);
  out->deblock_left = align_up((align_up(height, 64) / 64 + 2) * 1664, 256);
  out->hint_dump = align_up(2048 * columns * rows, 256);
  out->segment_map = 32 * columns * rows;
  return true;
}

}  // namespace hardware::nv_turing
