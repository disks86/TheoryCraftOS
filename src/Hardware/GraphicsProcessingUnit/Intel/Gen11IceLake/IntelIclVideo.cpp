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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_icl {
namespace {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;
using intel_mem::RegisterWrite;

constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
constexpr uint32_t kMaxPictureSide = 16384;

bool is_video_engine(IclEngine engine) { return engine == IclEngine::Vcs0 || engine == IclEngine::Vcs2 || engine == IclEngine::Vecs0; }

// Companion 2, indexed by VideoStatus.
constexpr uint32_t kStatusRegisters[kVideoStatusCount] = {
    0x1C008C,                                                       // CsEngineId
    0x1C0800, 0x1C0850, 0x1C0868,                                   // MFX error flags, frame CRC, MB count
    0x1C08A0, 0x1C08A4, 0x1C08B4, 0x1C08B8, 0x1C08BC, 0x1C08D0, 0x1C0954,
    0x1C0900, 0x1C0904, 0x1C0908, 0x1C090C, 0x1C0910, 0x1C0914, 0x1C0918, 0x1C091C, 0x1C0920, 0x1C0924, 0x1C0928,   // VP8 BRC
    0x1C2000, 0x1C2014, 0x1C23B0,                                   // HuC
    0x1C2800, 0x1C2804, 0x1C2828,                                   // HCP decode, CABAC, front-end stream-out size
    0x1C28A0, 0x1C28A4, 0x1C28A8, 0x1C28B8, 0x1C28BC, 0x1C28C0, 0x1C28C8, 0x1C28DC,
    0x1C28E0, 0x1C28E4, 0x1C28F0, 0x1C28F4,
};
static_assert(sizeof(kStatusRegisters) / sizeof(kStatusRegisters[0]) == kVideoStatusCount);

using S = VideoStatus;
constexpr VideoStatus kMfxDecodeSet[] = {S::MfxErrorFlags, S::MfxMbCount, S::MfxFrameCrc};
constexpr VideoStatus kMfxEncodeSet[] = {S::MfcBitstreamBytes, S::MfcSyntaxBits,  S::MfcImageStatusMask, S::MfcImageStatusControl,
                                         S::MfcQpStatusCount,  S::MfcBitstreamBytesSlice, S::MfcAvcSlices};
constexpr VideoStatus kVp8EncodeSet[] = {S::MfcBitstreamBytes,  S::MfcSyntaxBits,  S::MfcImageStatusMask,
                                         S::MfcImageStatusControl, S::MfcQpStatusCount,
                                         S::Vp8Brc0,
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 1),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 2),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 3),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 4),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 5),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 6),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 7),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 8),
                                         static_cast<S>(static_cast<uint32_t>(S::Vp8Brc0) + 9),
                                         S::Vp8Brc10};
constexpr VideoStatus kHcpDecodeSet[] = {S::HcpDecodeStatus, S::HcpCabacStatus};
constexpr VideoStatus kFrontEndSet[] = {S::HcpDecodeStatus, S::HcpCabacStatus, S::HcpFrontEndStreamOutSize};
constexpr VideoStatus kHevcEncodeSet[] = {S::HcpBitstreamBytes,    S::HcpBitstreamBytesNoHeader, S::HcpSyntaxBits, S::HcpImageStatusMask,
                                          S::HcpImageStatusControl, S::HcpQpStatusCount,         S::HcpSliceCount, S::VdencModeTimer};
constexpr VideoStatus kVp9EncodeSet[] = {S::HcpVp9BitstreamBytes, S::HcpVp9BitstreamBytesNoHeader, S::HcpVp9ImageStatusMask,
                                         S::HcpVp9ImageStatusControl};
constexpr VideoStatus kHucSet[] = {S::HucStatus, S::HucStatus2};

// Command walking (companion 3). MI commands: opcode in bits 28:23, one dword below opcode 0x10, otherwise the DWord Length of the
// command's own width (the Commands companion) + 2.
struct MiLength {
  uint8_t opcode;
  uint32_t mask;
};
constexpr uint32_t mi_opcode(uint32_t header) { return (header >> 23) & 0x3Fu; }
constexpr MiLength kMiLengths[] = {
    {mi_opcode(command::mi_store_data_imm::kHeader), 0x3FF},
    {mi_opcode(command::mi_store_data_index::kHeader), 0xFF},
    {mi_opcode(command::mi_load_register_imm::kHeader), 0xFF},
    {mi_opcode(command::mi_store_register_mem::kHeader), 0xFF},
    {mi_opcode(command::mi_load_register_mem::kHeader), 0xFF},
    {mi_opcode(command::mi_load_register_reg::kHeader), 0xFF},
    {mi_opcode(command::mi_flush_dw::kHeader), 0x3F},
    {mi_opcode(command::mi_conditional_batch_buffer_end::kHeader), 0xFF},
    {mi_opcode(command::mi_batch_buffer_start::kHeader), 0xFF},
    {mi_opcode(command::mi_semaphore_wait::kHeader), 0xFF},
    {mi_opcode(command::mi_atomic::kHeader), 0xFF},
    {mi_opcode(command::mi_math::kHeader), 0xFF},
    {mi_opcode(command::mi_copy_mem_mem::kHeader), 0xFF},
};

constexpr uint32_t top16(uint32_t header) { return header >> 16; }

// One codec command of a sequence: `count` between `min` and `max`; `alternative` another header that counts as this element (0: none).
struct OrderElement {
  uint32_t header;
  uint32_t alternative;
  uint8_t min;
  uint8_t max;
  bool not_in_last_group;   // (MFD_AVC_SLICEADDR: every slice but the last)
};
struct OrderPattern {
  ArrayView<const OrderElement> picture;
  ArrayView<const OrderElement> slice;
  uint32_t slices_min;
  uint32_t slices_max;   // 0: no limit
  bool hcp;              // ends with VD_PIPELINE_FLUSH before the MI_FLUSH_DW
};

namespace v = video;
constexpr uint8_t kMany = 255;

constexpr OrderElement kHevcPicture[] = {
    {v::hcp_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::hcp_surface_state::kHeader, 0, 1, 8, false},
    {v::hcp_pipe_buf_addr_state::kHeader, 0, 1, 1, false},
    {v::hcp_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::hcp_qm_state::kHeader, 0, 0, 16, false},
    {v::hcp_pic_state::kHeader, 0, 1, 1, false},
    {v::hcp_tile_state::kHeader, 0, 0, 1, false},
    {v::hcp_tile_coding::kHeader, 0, 0, 1, false},
};
constexpr OrderElement kHevcSlice[] = {
    {v::hcp_slice_state::kHeader, 0, 1, 1, false},
    {v::hcp_ref_idx_state::kHeader, 0, 0, 2, false},
    {v::hcp_weightoffset_state::kHeader, 0, 0, 2, false},
    {v::hcp_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kVp9Picture[] = {
    {v::hcp_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::hcp_surface_state::kHeader, 0, 1, 4, false},
    {v::hcp_pipe_buf_addr_state::kHeader, 0, 1, 1, false},
    {v::hcp_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::hcp_vp9_segment_state::kHeader, 0, 1, 8, false},
    {v::hcp_vp9_pic_state::kHeader, 0, 1, 1, false},
    {v::hcp_tile_coding::kHeader, 0, 0, 1, false},
};
constexpr OrderElement kVp9Slice[] = {
    {v::hcp_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kAvcPicture[] = {
    {v::mfx_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::mfx_surface_state::kHeader, 0, 1, 1, false},
    {v::mfx_pipe_buf_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_bsp_buf_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfd_avc_dpb_state::kHeader, 0, 1, 1, false},
    {v::mfd_avc_picid_state::kHeader, 0, 0, 1, false},
    {v::mfx_avc_img_state::kHeader, 0, 1, 1, false},
    {v::mfx_qm_state::kHeader, 0, 1, 4, false},
    {v::mfx_avc_directmode_state::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kAvcLongSlice[] = {
    {v::mfx_avc_ref_idx_state::kHeader, 0, 0, 1, false},          // list 0 (or the dummy reference of an I slice)
    {v::mfx_avc_weightoffset_state::kHeader, 0, 0, 1, false},     // P with weighted prediction, list 0
    {v::mfx_avc_ref_idx_state::kHeader, 0, 0, 1, false},          // B: list 1
    {v::mfx_avc_weightoffset_state::kHeader, 0, 0, 2, false},     // B with explicit weights: lists 0 and 1
    {v::mfx_avc_slice_state::kHeader, 0, 1, 1, false},
    {v::mfd_avc_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kAvcShortSlice[] = {
    {v::mfd_avc_sliceaddr::kHeader, 0, 0, 1, true},
    {v::mfd_avc_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kMpeg2Picture[] = {
    {v::mfx_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::mfx_surface_state::kHeader, 0, 1, 1, false},
    {v::mfx_pipe_buf_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_bsp_buf_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_mpeg2_pic_state::kHeader, 0, 1, 1, false},
    {v::mfx_qm_state::kHeader, 0, 1, 2, false},
};
constexpr OrderElement kMpeg2Slice[] = {
    {v::mfd_mpeg2_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kJpegPicture[] = {
    {v::mfx_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::mfx_surface_state::kHeader, 0, 1, 1, false},
    {v::mfx_pipe_buf_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_jpeg_pic_state::kHeader, 0, 1, 1, false},
    {v::mfx_qm_state::kHeader, 0, 1, 4, false},
    {v::mfx_jpeg_huff_table_state::kHeader, 0, 1, 4, false},
};
constexpr OrderElement kJpegSlice[] = {
    {v::mfd_jpeg_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kVc1Picture[] = {
    {v::mfx_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::mfx_surface_state::kHeader, 0, 1, 1, false},
    {v::mfx_pipe_buf_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_bsp_buf_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_vc1_pred_pipe_state::kHeader, 0, 1, 1, false},
    {v::mfd_vc1_long_pic_state::kHeader, v::mfd_vc1_short_pic_state::kHeader, 1, 1, false},
    {v::mfx_vc1_directmode_state::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kVc1Slice[] = {
    {v::mfd_vc1_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kVp8Picture[] = {
    {v::mfx_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::mfx_surface_state::kHeader, 0, 1, 1, false},
    {v::mfx_pipe_buf_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::mfx_bsp_buf_base_addr_state::kHeader, v::mfx_vp8_bsp_buf_base_addr_state::kHeader, 1, 1, false},
    {v::mfx_vp8_pic_state::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kVp8Slice[] = {
    {v::mfd_vp8_bsd_object::kHeader, 0, 1, 1, false},
};
constexpr OrderElement kHucPicture[] = {
    {v::huc_imem_state::kHeader, 0, 1, 1, false},
    {v::huc_pipe_mode_select::kHeader, 0, 1, 1, false},
    {v::huc_ind_obj_base_addr_state::kHeader, 0, 1, 1, false},
    {v::huc_virtual_addr_state::kHeader, 0, 1, 1, false},
    {v::huc_dmem_state::kHeader, 0, 1, 1, false},
    {v::huc_stream_object::kHeader, 0, 1, kMany, false},
    {v::huc_start::kHeader, 0, 1, 1, false},
};

OrderPattern pattern_of(VideoSequence sequence) {
  using A = ArrayView<const OrderElement>;
  switch (sequence) {
    case VideoSequence::HevcDecode: return {A(kHevcPicture), A(kHevcSlice), 1, 0, true};
    case VideoSequence::Vp9Decode: return {A(kVp9Picture), A(kVp9Slice), 1, 1, true};
    case VideoSequence::AvcDecodeLong: return {A(kAvcPicture), A(kAvcLongSlice), 1, 0, false};
    case VideoSequence::AvcDecodeShort: return {A(kAvcPicture), A(kAvcShortSlice), 1, 0, false};
    case VideoSequence::Mpeg2Decode: return {A(kMpeg2Picture), A(kMpeg2Slice), 1, 0, false};
    case VideoSequence::JpegDecode: return {A(kJpegPicture), A(kJpegSlice), 1, 0, false};
    case VideoSequence::Vc1Decode: return {A(kVc1Picture), A(kVc1Slice), 1, 0, false};
    case VideoSequence::Vp8Decode: return {A(kVp8Picture), A(kVp8Slice), 1, 1, false};
    case VideoSequence::HucShortToLong: return {A(kHucPicture), A(), 0, 0, true};
  }
  return {A(kHevcPicture), A(kHevcSlice), 1, 0, true};
}

bool element_matches(const OrderElement& e, uint32_t dw0) {
  const uint32_t id = top16(dw0);
  return id == top16(e.header) || (e.alternative != 0 && id == top16(e.alternative));
}

// The order state machine over the codec commands.
class OrderWalker {
 public:
  explicit OrderWalker(const OrderPattern& p) : p_(p) {}

  // False when `dw0` does not fit the sequence here.
  bool accept(uint32_t dw0) {
    if (!in_slices_) {
      while (index_ < p_.picture.size()) {
        const OrderElement& e = p_.picture[index_];
        if (element_matches(e, dw0) && count_ < e.max) {
          ++count_;
          return true;
        }
        if (count_ < e.min) [[unlikely]] return false;
        ++index_;
        count_ = 0;
      }
      in_slices_ = true;
      index_ = 0;
      count_ = 0;
      group_open_ = false;
    }
    if (p_.slice.empty()) [[unlikely]] return false;
    // A new group starts when the current one is complete and the command can begin one; at most two passes over the elements (the
    // rest of the current group, then a fresh one).
    for (uint32_t pass = 0; pass < 2; ++pass) {
      while (index_ < p_.slice.size()) {
        const OrderElement& e = p_.slice[index_];
        if (element_matches(e, dw0) && count_ < e.max) {
          if (!group_open_) {
            if (p_.slices_max != 0 && groups_ >= p_.slices_max) [[unlikely]] return false;
            group_open_ = true;
            ++groups_;
            group_has_last_only_ = false;
          }
          ++count_;
          group_has_last_only_ = group_has_last_only_ || e.not_in_last_group;
          return true;
        }
        if (count_ < e.min) [[unlikely]] return false;
        ++index_;
        count_ = 0;
      }
      // The group ran to its end: close it and try the command as the start of the next.
      index_ = 0;
      count_ = 0;
      if (!group_open_) [[unlikely]] return false;
      group_open_ = false;
    }
    return false;
  }

  // The codec part is complete (called at the first flush or the end of the batch).
  bool complete() const {
    if (!in_slices_) {
      for (uint32_t i = index_; i < p_.picture.size(); ++i) {
        const uint32_t have = i == index_ ? count_ : 0u;
        if (have < p_.picture[i].min) return false;
      }
      return p_.slices_min == 0;
    }
    if (group_open_) {
      for (uint32_t i = index_; i < p_.slice.size(); ++i) {
        const uint32_t have = i == index_ ? count_ : 0u;
        if (have < p_.slice[i].min) return false;
      }
    }
    if (groups_ < p_.slices_min) return false;
    // The slice-address command is for every slice but the last.
    return !group_has_last_only_;
  }
  // A second-level batch carries the slice commands (companion 3.1 step 8): the picture level must be complete.
  bool picture_complete() const {
    if (in_slices_) return true;
    for (uint32_t i = index_; i < p_.picture.size(); ++i) {
      const uint32_t have = i == index_ ? count_ : 0u;
      if (have < p_.picture[i].min) return false;
    }
    return true;
  }
  uint32_t groups() const { return groups_; }
  bool started() const { return in_slices_ || index_ > 0 || count_ > 0; }

 private:
  const OrderPattern& p_;
  uint32_t index_ = 0;
  uint32_t count_ = 0;
  bool in_slices_ = false;
  bool group_open_ = false;
  bool group_has_last_only_ = false;
  uint32_t groups_ = 0;
};

enum class Kind : uint8_t { Unknown, Skip, End, FlushDw, BatchStart, Codec, VdFlush };

struct Walked {
  Kind kind;
  uint32_t length;
};

Walked walk(uint32_t dw0) {
  const uint32_t type = dw0 >> 29;
  if (type == 0) {
    const uint32_t opcode = mi_opcode(dw0);
    if (dw0 == command::mi_noop::kHeader) return {Kind::Skip, 1};
    if (opcode == mi_opcode(command::mi_batch_buffer_end::kHeader)) return {Kind::End, 1};
    if (opcode < 0x10) return {Kind::Skip, 1};
    for (const MiLength& m : kMiLengths) {
      if (m.opcode != opcode) continue;
      const uint32_t length = (dw0 & m.mask) + 2;
      if (opcode == mi_opcode(command::mi_flush_dw::kHeader)) return {Kind::FlushDw, length};
      if (opcode == mi_opcode(command::mi_batch_buffer_start::kHeader)) return {Kind::BatchStart, length};
      return {Kind::Skip, length};
    }
    return {Kind::Unknown, 1};
  }
  if (type == 3) {
    const uint32_t pipeline = (dw0 >> 27) & 3u;
    if (top16(dw0) == top16(video::mfx_wait::kHeader)) return {Kind::Skip, 1};
    if (pipeline == 2) {
      const uint32_t length = (dw0 & 0xFFFu) + 2;
      if (top16(dw0) == top16(video::vd_pipeline_flush::kHeader)) return {Kind::VdFlush, length};
      return {Kind::Codec, length};
    }
  }
  return {Kind::Unknown, 1};
}

// The HuC fields the S2L sequence fixes: kernel descriptor 1 in HUC_IMEM_STATE, DMEM loaded at 0x2000.
bool huc_fields_ok(ArrayView<const uint32_t> command) {
  uint64_t value = 0;
  const uint32_t id = top16(command[0]);
  if (id == top16(video::huc_imem_state::kHeader))
    return get_field(command, video::huc_imem_state::kHucFirmwareDescriptor, &value) &&
           value == static_cast<uint32_t>(HucKernel::ShortToLong);
  if (id == top16(video::huc_dmem_state::kHeader))
    return get_field(command, video::huc_dmem_state::kHucDataDestinationAddress, &value) &&
           (value << video::huc_dmem_state::kHucDataDestinationAddress.lo) == kHucDmemOffset;
  return true;
}

// Ceiling division for picture sizes (both operands small and non-zero).
constexpr uint64_t div_up(uint64_t a, uint64_t b) { return (a + b - 1) / b; }
constexpr uint64_t align64(uint64_t a) { return (a + 63u) & ~uint64_t{63}; }

// Companion 5.1 `k` tables, indexed [bit depth > 8][LCU index 16/32/64].
constexpr uint8_t kIntraK422444[2][3] = {{1, 2, 3}, {2, 3, 6}};
constexpr uint8_t kIntraK420[2][3] = {{1, 1, 2}, {1, 2, 4}};
constexpr uint8_t kSaoK420422[2][3] = {{2, 3, 5}, {2, 3, 5}};
constexpr uint8_t kSaoK444[2][3] = {{2, 4, 7}, {3, 4, 8}};
// The SAO tile-column `k`, indexed [chroma 4:2:0, 4:2:2, 4:4:4][LCU index].
constexpr uint8_t kSaoColumnK[3][3] = {{4, 5, 9}, {5, 7, 12}, {5, 7, 12}};

constexpr uint64_t kMaxFrameBytes = uint64_t{1} << 40;

}  // namespace

// --- engines

IclVideoEngines video_engines(IclPlatform platform, const IclTopology& topology) {
  IclVideoEngines e;
  constexpr IclEngine kVdboxes[] = {IclEngine::Vcs0, IclEngine::Vcs2};
  for (IclEngine engine : kVdboxes) {
    if (!topology.has(engine)) continue;
    const uint32_t physical = engine_info(engine).instance;
    e.hevc_vdbox[e.vdbox_count] = true;
    e.vdbox[e.vdbox_count++] = engine;
    if (topology.vdbox_sfc_mask & (1u << physical)) e.sfc_engines |= engine_bit(engine);
  }
  e.vebox = topology.has(IclEngine::Vecs0);
  if (e.vebox) {
    e.sfc_engines |= engine_bit(IclEngine::Vecs0);
    e.vebox_slices = platform == IclPlatform::IceLake && topology.subslices >= 4 ? 2 : 1;
  }
  e.scalable_decode = e.vdbox_count == 2;
  return e;
}

MemStatus check_sfc_user(const IclTopology& topology, IclEngine engine) {
  if (!topology.has(engine)) [[unlikely]] return MemStatus::Unsupported;
  if (engine == IclEngine::Vecs0) return MemStatus::Ok;
  if (engine != IclEngine::Vcs0 && engine != IclEngine::Vcs2) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t physical = engine_info(engine).instance;
  return (topology.vdbox_sfc_mask & (1u << physical)) != 0 ? MemStatus::Ok : MemStatus::Unsupported;
}

MemStatus read_sfc_owner(intel_mem::IntelMemUncore& uncore, const IclTopology& topology, bool* in_use, IclEngine* owner) {
  *in_use = false;
  uint32_t claims = 0;
  IclEngine found = IclEngine::Vcs0;
  constexpr IclEngine kSfcCandidates[] = {IclEngine::Vcs0, IclEngine::Vcs2, IclEngine::Vecs0};
  for (IclEngine engine : kSfcCandidates) {
    if (check_sfc_user(topology, engine) != MemStatus::Ok) continue;
    const bool vebox = engine == IclEngine::Vecs0;
    const uint32_t offset = engine_info(engine).base + (vebox ? kVecsSfcUsage : kVcsSfcLockStatus);
    uint32_t value = 0;
    if (!uncore.read32(offset, &value)) [[unlikely]] return MemStatus::NoWake;
    if (value == kAllOnes) [[unlikely]] return MemStatus::Dead;
    if ((value & (vebox ? kVecsSfcInUse : kVcsSfcInUse)) != 0) {
      ++claims;
      found = engine;
    }
  }
  if (claims > 1) [[unlikely]] return MemStatus::Invalid;
  *in_use = claims == 1;
  if (claims == 1) *owner = found;
  return MemStatus::Ok;
}

// --- relative MMIO

MemStatus video_absolute(IclEngine engine, uint32_t vcs0_offset, uint32_t* out) {
  const VideoMmio m = video_mmio(vcs0_offset);
  if (!m.relative || !is_video_engine(engine)) [[unlikely]] return MemStatus::BadArgument;
  *out = engine_info(engine).base + m.offset;
  return MemStatus::Ok;
}

MemStatus IntelIclVideoMmio::load_register_imm(IntelMemCommandWriter& w, ArrayView<const RegisterWrite> writes) const {
  if (writes.empty()) [[unlikely]] return MemStatus::BadArgument;
  // The commands this takes: one per run of equal relativity, each of at most 126 registers.
  uint64_t dwords = 0;
  uint32_t run = 0;
  bool relative = false;
  for (uint32_t i = 0; i < writes.size(); ++i) {
    if ((writes[i].offset & 3u) != 0) [[unlikely]] return MemStatus::BadArgument;
    const bool r = video_mmio(writes[i].offset).relative;
    if (i == 0 || r != relative || run == intel_mem::cmd::kMiLoadRegisterImmMaxRegs) {
      dwords += 1;
      run = 0;
      relative = r;
    }
    dwords += 2;
    ++run;
  }
  if (!w.room(dwords)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  RegisterWrite chunk[intel_mem::cmd::kMiLoadRegisterImmMaxRegs];
  uint32_t used = 0;
  for (uint32_t i = 0; i < writes.size(); ++i) {
    const VideoMmio m = video_mmio(writes[i].offset);
    if (used != 0 && (m.relative != relative || used == intel_mem::cmd::kMiLoadRegisterImmMaxRegs)) {
      const MemStatus st = commands_.load_register_imm(w, ArrayView<const RegisterWrite>(chunk, used), relative);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      used = 0;
    }
    relative = m.relative;
    chunk[used++] = RegisterWrite{m.offset, writes[i].value};
  }
  return commands_.load_register_imm(w, ArrayView<const RegisterWrite>(chunk, used), relative);
}

MemStatus IntelIclVideoMmio::store_register_mem(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt) const {
  const VideoMmio m = video_mmio(offset);
  return commands_.store_register_mem(w, m.offset, address, intel_mem::RegisterCommandFlags{ggtt, m.relative});
}

MemStatus IntelIclVideoMmio::load_register_mem(IntelMemCommandWriter& w, uint32_t offset, uint64_t address, bool ggtt) const {
  const VideoMmio m = video_mmio(offset);
  return commands_.load_register_mem(w, m.offset, address, intel_mem::RegisterCommandFlags{ggtt, m.relative});
}

MemStatus IntelIclVideoMmio::load_register_reg(IntelMemCommandWriter& w, uint32_t source, uint32_t destination) const {
  const VideoMmio s = video_mmio(source);
  const VideoMmio d = video_mmio(destination);
  return commands_.load_register_reg(w, s.offset, d.offset, s.relative, d.relative);
}

// --- status registers

uint32_t video_status_register(VideoStatus status) {
  const uint32_t i = static_cast<uint32_t>(status);
  return i < kVideoStatusCount ? kStatusRegisters[i] : 0u;
}

ArrayView<const VideoStatus> status_set(VideoOperation operation) {
  using A = ArrayView<const VideoStatus>;
  switch (operation) {
    case VideoOperation::MfxDecode: return A(kMfxDecodeSet);
    case VideoOperation::MfxEncode: return A(kMfxEncodeSet);
    case VideoOperation::Vp8Encode: return A(kVp8EncodeSet);
    case VideoOperation::HevcDecode:
    case VideoOperation::Vp9Decode: return A(kHcpDecodeSet);
    case VideoOperation::ScalableFrontEnd: return A(kFrontEndSet);
    case VideoOperation::HevcEncode: return A(kHevcEncodeSet);
    case VideoOperation::Vp9Encode: return A(kVp9EncodeSet);
    case VideoOperation::Huc: return A(kHucSet);
  }
  return A();
}

MfxImageStatus decode_mfx_image_status(uint32_t c) {
  MfxImageStatus s;
  s.max_mb_size_exceeded = (c & 1u) != 0;
  s.frame_bit_count_exceeded = (c & 2u) != 0;
  s.panic = (c & 4u) != 0;
  s.missing_huffman_code = (c & 8u) != 0;
  s.passes = static_cast<uint8_t>((c >> 8) & 0xFu);
  s.slice_overflow = (c & (1u << 12)) != 0;
  s.passes_polarity_change = static_cast<uint8_t>((c >> 13) & 3u);
  s.slice_qp_polarity_change = (c & (1u << 15)) != 0;
  s.suggested_slice_qp_delta = static_cast<int8_t>(static_cast<uint8_t>(c >> 16));
  s.cumulative_slice_delta_qp = static_cast<int8_t>(static_cast<uint8_t>(c >> 24));
  return s;
}

HcpImageStatus decode_hcp_image_status(uint32_t c) {
  HcpImageStatus s;
  s.lcu_max_size_violated = (c & 1u) != 0;
  s.frame_bit_count_overrun = (c & 2u) != 0;
  s.frame_bit_count_underrun = (c & 4u) != 0;
  s.passes = static_cast<uint8_t>((c >> 8) & 0xFu);
  s.cumulative_loop_filter_delta = static_cast<uint8_t>((c >> 16) & 0x7Fu);
  s.cumulative_frame_delta_qp = static_cast<int8_t>(static_cast<uint8_t>(c >> 24));
  return s;
}

HucStatus decode_huc_status(uint32_t v) {
  return HucStatus{(v & kHucStatusKernelOk) != 0, (v & (1u << 29)) != 0, (v & (1u << 30)) != 0, (v & (1u << 31)) != 0};
}

HucStatus2 decode_huc_status2(uint32_t v) {
  constexpr uint32_t kLoaded = 1u << 6;
  return HucStatus2{(v & kLoaded) != 0, static_cast<uint16_t>(v & 0xFFFEu & ~kLoaded)};
}

// --- frame

MemStatus IntelIclVideoFrame::prolog(IntelMemCommandWriter& w, const VideoFrameStatus& status) const {
  return commands_.store_dword(w, status.tag_address, status.started_tag, status.ggtt);
}

uint32_t IntelIclVideoFrame::epilog_dwords(VideoOperation operation, uint32_t vd_flush, bool end) {
  const uint32_t registers = status_set(operation).size();
  return (vd_flush != 0 ? 2u : 0u) + intel_mem::IntelMemCommands::flush_dw_dwords(1100, intel_mem::PostSync::None) + 4u * registers + 4u +
         (end ? 1u : 0u);
}

MemStatus IntelIclVideoFrame::vd_pipeline_flush(IntelMemCommandWriter& w, uint32_t flags) const {
  if (flags == 0 || (flags & ~kVdFlushDefined) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(2)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t header = video::vd_pipeline_flush::kHeader |
                          command_length(video::vd_pipeline_flush::kLength, video::vd_pipeline_flush::kBias);
  return w.emit(header) && w.emit(flags) ? MemStatus::Ok : MemStatus::NoSpace;
}

MemStatus IntelIclVideoFrame::mfx_wait(IntelMemCommandWriter& w, bool sync) const {
  const uint32_t header = video::mfx_wait::kHeader | (sync ? video::mfx_wait::kMfxSyncControlFlag.place(1) : 0u);
  if (!w.emit(header)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelIclVideoFrame::epilog(IntelMemCommandWriter& w, VideoOperation operation, uint32_t vd_flush, const VideoFrameStatus& status,
                                     bool end) const {
  if ((vd_flush & ~kVdFlushDefined) != 0 || (status.registers & 3u) != 0 || (status.tag_address & 3u) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (!w.room(epilog_dwords(operation, vd_flush, end))) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus st = MemStatus::Ok;
  if (vd_flush != 0) st = vd_pipeline_flush(w, vd_flush);
  if (st == MemStatus::Ok) st = commands_.flush_dw(w, command::mi_flush_dw::kVideoPipelineCacheInvalidate.place(1));
  uint64_t slot = status.registers;
  for (VideoStatus s : status_set(operation)) {
    if (st != MemStatus::Ok) [[unlikely]] break;
    st = mmio_.store_register_mem(w, video_status_register(s), slot, status.ggtt);
    slot += 4;
  }
  if (st == MemStatus::Ok) st = commands_.store_dword(w, status.tag_address, status.done_tag, status.ggtt);
  if (st == MemStatus::Ok && end) st = commands_.batch_buffer_end(w);
  return st;
}

// --- order

VideoOrderResult check_video_order(VideoSequence sequence, ArrayView<const uint32_t> batch) {
  const OrderPattern pattern = pattern_of(sequence);
  OrderWalker walker(pattern);
  VideoOrderResult r;
  bool codec_closed = false;   // the codec commands ended (a VD_PIPELINE_FLUSH, or the MI_FLUSH_DW of an MFX frame)
  bool vd_flushed = false;
  bool second_level = false;
  uint32_t i = 0;
  auto fail = [&](MemStatus status, uint32_t at) {
    r.status = status;
    r.dword = at;
    r.slices = walker.groups();
    return r;
  };
  while (i < batch.size()) {
    const uint32_t dw0 = batch[i];
    const Walked c = walk(dw0);
    if (c.kind == Kind::Unknown) [[unlikely]] return fail(MemStatus::Invalid, i);
    if (c.length > batch.size() - i) [[unlikely]] return fail(MemStatus::Invalid, i);
    const ArrayView<const uint32_t> command = batch.subview(i, c.length);
    if (c.kind == Kind::End) break;
    switch (c.kind) {
      case Kind::Codec:
        if (codec_closed || r.flushed || !walker.accept(dw0)) [[unlikely]] return fail(MemStatus::BadArgument, i);
        if (sequence == VideoSequence::HucShortToLong && !huc_fields_ok(command)) [[unlikely]] return fail(MemStatus::BadArgument, i);
        break;
      case Kind::VdFlush:
        if (!walker.started()) break;   // a flush before the frame (of an earlier pipeline) is not the frame's
        if (codec_closed || r.flushed) [[unlikely]] return fail(MemStatus::BadArgument, i);
        if (!(second_level ? walker.picture_complete() : walker.complete())) [[unlikely]] return fail(MemStatus::BadArgument, i);
        codec_closed = true;
        vd_flushed = true;
        break;
      case Kind::FlushDw: {
        const bool invalidate = (dw0 & command::mi_flush_dw::kVideoPipelineCacheInvalidate.mask()) != 0;
        if (!walker.started() || r.flushed || !invalidate) break;
        if (pattern.hcp && !vd_flushed) [[unlikely]] return fail(MemStatus::BadArgument, i);
        if (!codec_closed && !(second_level ? walker.picture_complete() : walker.complete())) [[unlikely]]
          return fail(MemStatus::BadArgument, i);
        codec_closed = true;
        r.flushed = true;
        break;
      }
      case Kind::BatchStart:
        if (walker.started()) second_level = true;
        break;
      default:
        break;
    }
    i += c.length;
  }
  r.slices = walker.groups();
  if (!r.flushed) [[unlikely]] return fail(MemStatus::BadArgument, static_cast<uint32_t>(batch.size() < i ? batch.size() : i));
  return r;
}

// --- scratch buffers

MemStatus hevc_scratch_sizes(const HevcScratchRequest& q, HevcScratchSizes* out) {
  if (q.width == 0 || q.height == 0 || q.width > kMaxPictureSide || q.height > kMaxPictureSide) [[unlikely]] return MemStatus::BadArgument;
  if (q.log2_lcu < 4 || q.log2_lcu > 6 || q.bit_depth < 8 || q.bit_depth > 12 || q.max_frame_bytes > kMaxFrameBytes) [[unlikely]]
    return MemStatus::BadArgument;
  if (q.chroma == VideoChroma::Monochrome) [[unlikely]] return MemStatus::Unsupported;
  const uint64_t wctb = div_up(q.width, 16), hctb = div_up(q.height, 16);
  const uint32_t lcu = q.log2_lcu - 4;    // 0, 1, 2 for 16, 32, 64
  const uint32_t high = q.bit_depth > 8 ? 1u : 0u;
  const uint64_t bd = high + 1u;
  const uint64_t nbu = uint64_t{1} << (q.log2_lcu - 2);
  const bool c444 = q.chroma == VideoChroma::Yuv444;
  const bool c420 = q.chroma == VideoChroma::Yuv420;
  // 2 * f with f = 1.5 or 1: exact integers, so the reference's floating-point truncation gives the same values.
  const uint64_t line_2f = c444 ? 3u : 2u;
  const uint64_t column_2f = c420 ? 2u : 3u;
  HevcScratchSizes s;
  s.deblocking_line = ((line_2f * nbu * 128u * bd + 511u) / 512u) * 64u * wctb;
  s.deblocking_tile_line = s.deblocking_line;
  s.deblocking_tile_column = ((column_2f * nbu * 128u * bd + 3u * 128u * bd + 511u) / 512u) * 64u * hctb;
  const uint64_t lcu64 = q.log2_lcu == 6 ? 2u : 1u;
  s.mv_up_right_column = lcu64 * 64u * hctb;
  s.metadata_line = lcu64 * 64u * wctb;
  s.metadata_tile_line = s.metadata_line;
  s.metadata_tile_column = lcu64 * 64u * hctb;
  const uint64_t k_intra = c420 ? kIntraK420[high][lcu] : kIntraK422444[high][lcu];
  s.intra_up_right_column = k_intra * 64u * hctb;
  s.intra_left_recon_column = s.intra_up_right_column;
  const uint64_t k_sao = c444 ? kSaoK444[high][lcu] : kSaoK420422[high][lcu];
  s.sao_line = k_sao * 64u * wctb;
  s.sao_tile_line = s.sao_line;
  const uint32_t chroma_index = c420 ? 0u : (c444 ? 2u : 1u);
  s.sao_tile_column = uint64_t{kSaoColumnK[chroma_index][lcu]} * 64u * hctb;
  const uint64_t a = div_up(q.width, 64) * div_up(q.height, 16);
  const uint64_t b = div_up(q.width, 32) * div_up(q.height, 32);
  uint64_t mv = a > b ? a : b;
  mv += mv & 1u;
  s.mv_temporal = mv * 64u;
  if (q.max_frame_bytes != 0) {
    const uint64_t info = (c420 && high == 0 ? 4u : 6u) * 64u;
    s.cabac_stream_out = align64(wctb * hctb * info + wctb * hctb + 3u * q.max_frame_bytes);
  }
  *out = s;
  return MemStatus::Ok;
}

MemStatus vp9_scratch_sizes(const Vp9ScratchRequest& q, Vp9ScratchSizes* out) {
  if (q.width == 0 || q.height == 0 || q.width > kMaxPictureSide || q.height > kMaxPictureSide) [[unlikely]] return MemStatus::BadArgument;
  if (q.bit_depth < 8 || q.bit_depth > 12 || q.max_frame_bytes > kMaxFrameBytes) [[unlikely]] return MemStatus::BadArgument;
  if (q.chroma != VideoChroma::Yuv420 && q.chroma != VideoChroma::Yuv444) [[unlikely]] return MemStatus::Unsupported;
  const uint64_t wsb = div_up(q.width, 64), hsb = div_up(q.height, 64);
  // Columns of 5.2: 4:2:0 8-bit, 4:2:0 10-bit, 4:4:4 8-bit, 4:4:4 10-bit.
  constexpr uint8_t kLine[4] = {18, 36, 27, 54};
  constexpr uint8_t kColumn[4] = {17, 34, 25, 50};
  constexpr uint8_t kIntra[4] = {2, 4, 3, 6};
  const uint32_t high = q.bit_depth > 8 ? 1u : 0u;
  const uint32_t col = (q.chroma == VideoChroma::Yuv444 ? 2u : 0u) + high;
  Vp9ScratchSizes s;
  s.deblocking_line = uint64_t{kLine[col]} * 64u * wsb;
  s.deblocking_tile_line = s.deblocking_line;
  s.deblocking_tile_column = uint64_t{kColumn[col]} * 64u * hsb;
  s.intra_up_right_column = uint64_t{kIntra[col]} * 64u * hsb;
  s.intra_left_recon_column = s.intra_up_right_column;
  s.hvd_line = 64u * wsb;
  s.hvd_tile_line = s.hvd_line;
  s.metadata_line = 5u * 64u * wsb;
  s.metadata_tile_line = s.metadata_line;
  s.metadata_tile_column = 5u * 64u * hsb;
  s.mv_temporal = 9u * 64u * wsb * hsb;
  s.segment_id = 64u * wsb * hsb;
  if (q.max_frame_bytes != 0) {
    const uint64_t blocks = (wsb * 8u) * (hsb * 8u);
    const uint64_t info = (col == 0 ? 4u : 6u) * 64u;
    s.cabac_stream_out = align64(blocks * info + blocks + 3u * q.max_frame_bytes);
  }
  *out = s;
  return MemStatus::Ok;
}

// --- row store

namespace {
RowStoreSlot sram(bool supported, uint32_t address) { return supported ? RowStoreSlot{true, address} : RowStoreSlot{}; }
}  // namespace

RowStorePlacement hevc_row_store(uint32_t width, uint32_t bit_depth, VideoChroma chroma, const RowStoreSupport& support) {
  RowStorePlacement p;
  const bool c444 = chroma == VideoChroma::Yuv444;
  const bool high = bit_depth > 8;
  if (width <= 1920) {
    if (!high && !c444) {
      p.dat = sram(support.dat, 0);
      p.df = sram(support.df, 120);
      p.sao = sram(support.sao, 360);
    } else if (!high) {
      p.df = sram(support.df, 0);
      p.sao = sram(support.sao, 360);
    } else if (!c444) {
      p.dat = sram(support.dat, 0);
      p.df = sram(support.df, 120);
    } else {
      p.dat = sram(support.dat, 0);
      p.sao = sram(support.sao, 120);
    }
  } else if (width <= 3840) {
    p.sao = sram(support.sao, 0);
  }
  return p;
}

RowStorePlacement vp9_row_store(uint32_t width, uint32_t bit_depth, VideoChroma chroma, const RowStoreSupport& support) {
  RowStorePlacement p;
  if (width > 3840) return p;
  p.hvd = sram(support.hvd, 0);
  if (width <= 1920) {
    if (chroma == VideoChroma::Yuv420 && bit_depth <= 8)
      p.df = sram(support.df, 30);
    else
      p.dat = sram(support.dat, 30);
  } else {
    p.dat = sram(support.dat, 60);
  }
  return p;
}

RowStoreSlot vdenc_vp9_row_store(uint32_t width, uint32_t bit_depth, VideoChroma chroma, const RowStoreSupport& support) {
  if (width > 1920) return RowStoreSlot{};
  const bool wide_layout = chroma == VideoChroma::Yuv444 || bit_depth > 8;
  return sram(support.vdenc, wide_layout ? 570u : 180u);
}

// --- scalable decode

uint32_t hcp_pipe_mode_bits(HcpPipeRole role) {
  namespace p = video::hcp_pipe_mode_select;
  switch (role) {
    case HcpPipeRole::Legacy: return p::kPipeWorkingMode.place(p::kPipeWorkingMode_LegacyDecoderEncoderMode) | p::kMultiEngineMode.place(0);
    case HcpPipeRole::FrontEnd: return p::kPipeWorkingMode.place(p::kPipeWorkingMode_CabacFeOnlyDecodeMode) | p::kMultiEngineMode.place(0);
    case HcpPipeRole::BackEndLeft:
      return p::kPipeWorkingMode.place(p::kPipeWorkingMode_DecoderBeOnlyOrEncoderMode) | p::kMultiEngineMode.place(1);
    case HcpPipeRole::BackEndRight:
      return p::kPipeWorkingMode.place(p::kPipeWorkingMode_DecoderBeOnlyOrEncoderMode) | p::kMultiEngineMode.place(2);
  }
  return 0;
}

bool use_scalable_decode(const IclVideoEngines& engines, const ScalableDecodeRequest& q) {
  if (!engines.scalable_decode || !q.balanced_engine || q.width <= 2048) return false;
  const uint64_t area = uint64_t{q.width} * q.height;
  const bool range_extension = q.chroma == VideoChroma::Yuv422 || q.chroma == VideoChroma::Yuv444;
  if (q.chroma == VideoChroma::Monochrome) return false;
  const uint64_t threshold = range_extension ? uint64_t{3840} * 1440 : uint64_t{5120} * 2160;
  return area >= threshold;
}

}  // namespace hardware::intel_icl
