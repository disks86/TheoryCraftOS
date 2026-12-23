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

// The VDM and CDM control streams of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md section 11, word layouts in
// PowerVrRogue.ControlStream.md): what a geometry job's VDM_CTRL_STREAM_BASE and a compute job's CDM_CTRL_STREAM_BASE point at.
//
//   Encoders     one block each, into a CsBlock: PPP_STATE0/1, PDS_STATE0..2, VDM_STATE0..5 (only the words whose presence bits are set, in word
//                order), INDEX_LIST0..9 (likewise), STREAM_LINK0/1 (with or without return), STREAM_RETURN, STREAM_TERMINATE; CDM KERNEL0..11
//                (KERNEL3..5 or, for an indirect dispatch, KERNEL6/7; KERNEL9..11 with global offsets), its STREAM_LINK and STREAM_TERMINATE.
//                Every value is checked against its field; counts that the hardware stores minus one (workgroup counts and sizes, the instance
//                count) are given as counts and encoded here.
//   PvrRogueCsWriter  writes blocks into a chain of GPU buffers (segments from an ICsSegmentSource). A block never straddles two segments: when it
//                does not fit before the reserved tail, the writer takes the next segment and links to it with STREAM_LINK. The reserved tail of
//                each segment is the link (2 dwords) plus GUARD_SIZE_DEFAULT (64 bytes) that is never written.
//
// Locking: a writer belongs to one command buffer and is used by one thread at a time.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsb.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::pvr_rogue {

enum class CsStatus : uint8_t {
  Ok,
  Invalid,        // a value does not fit its field, or the arguments contradict each other
  Unsupported,    // the request needs words whose layout the document does not give (tessellation, geometry shaders, event objects)
  NoMemory,       // the segment source has no further buffer
  BadSegment,     // a segment that is too small, unaligned or outside the 40-bit address space
  Ended,          // the stream was not begun, or was already terminated
};

inline constexpr uint32_t kCsMaxBlockWords = 12;   // CDM KERNEL0..11

struct CsBlock {
  uint32_t words[kCsMaxBlockWords] = {};
  uint32_t count = 0;
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(words, count); }
};

// ---- VDM blocks --------------------------------------------------------------------------------------------------------------------------------
// PPP_STATE0/1: the PPP state block at `address` (4-byte aligned) of `word_count` dwords (at most 31: the block's header and its words).
[[nodiscard]] CsStatus encode_ppp_state_update(uint64_t address, uint32_t word_count, CsBlock* out);

struct VdmPdsState {
  csb::vdmctrl::DmTarget dm_target = csb::vdmctrl::DmTarget::kVdm;
  csb::vdmctrl::UscTarget usc_target = csb::vdmctrl::UscTarget::kAll;
  uint32_t usc_common_bytes = 0;     // shared registers * 4
  uint32_t usc_unified_bytes = 0;
  uint32_t pds_temp_bytes = 0;
  uint32_t pds_data_bytes = 0;
  uint64_t pds_data_address = 0;     // PDS-heap offsets, 16-byte aligned
  uint64_t pds_code_address = 0;
  csb::vdmctrl::SdType sd_type = csb::vdmctrl::SdType::kNone;
  csb::vdmctrl::SdType sd_next_type = csb::vdmctrl::SdType::kNone;
};
[[nodiscard]] CsStatus encode_pds_state_update(const VdmPdsState& state, CsBlock* out);

struct VdmState {
  bool cut_index_present = false;    // VDM_STATE1
  uint32_t cut_index = 0;
  bool cut_index_enable = false;
  bool vs_data_present = false;      // VDM_STATE2
  uint64_t vs_pds_data_address = 0;
  bool vs_other_present = false;     // VDM_STATE3..5
  uint64_t vs_pds_code_address = 0;
  uint32_t vs_output_bytes = 0;      // unit 4 bytes
  uint32_t vs_max_instances = 0;     // the 5-bit field
  bool vs_max_instances_ext = false;
  uint32_t vs_usc_common_bytes = 0, vs_usc_unified_bytes = 0, vs_pds_temp_bytes = 0, vs_pds_data_bytes = 0;
  uint32_t cam_size = 0;
  csb::vdmctrl::UvsScratchSizeSelect uvs_scratch_size_select = csb::vdmctrl::UvsScratchSizeSelect::kFive;
  csb::vdmctrl::FlatshadeControl flatshade_control = csb::vdmctrl::FlatshadeControl::kVertex0;
  bool generate_primitive_id = false;
  // Tessellation and geometry shaders need further VDM_STATE words that the document does not lay out: Unsupported.
  bool tess_enable = false, gs_enable = false;
};
[[nodiscard]] CsStatus encode_vdm_state_update(const VdmState& state, CsBlock* out);

struct VdmIndexList {
  csb::vdmctrl::PrimitiveTopology topology = csb::vdmctrl::PrimitiveTopology::kTriList;
  csb::vdmctrl::IndexSize index_size = csb::vdmctrl::IndexSize::kB32;
  uint32_t patch_count = 0;
  bool degenerate_cull = false;       // only on cores with VDM_DEGENERATE_CULLING
  bool indexed = false;               // INDEX_LIST1 (and the address bits 39:32 in INDEX_LIST0)
  uint64_t index_address = 0;         // aligned to the index size
  bool count_present = true;          // INDEX_LIST2
  uint32_t index_count = 0;
  uint32_t instance_count = 1;        // INDEX_LIST3 when above 1, stored minus one
  bool offset_present = false;        // INDEX_LIST4
  uint32_t index_offset = 0;
  bool start_present = false;         // INDEX_LIST5 and INDEX_LIST6
  uint32_t start_index = 0, start_instance = 0;
  bool indirect = false;              // INDEX_LIST7/8
  uint64_t indirect_address = 0;      // 4-byte aligned
  bool split_present = false;         // INDEX_LIST9
  uint32_t split_count = 0;
};
// `core_degenerate_culling`: the core has VDM_DEGENERATE_CULLING (Mesa's core table; the firmware's device information does not carry it).
[[nodiscard]] CsStatus encode_index_list(const VdmIndexList& list, bool core_degenerate_culling, CsBlock* out);

// ---- CDM blocks --------------------------------------------------------------------------------------------------------------------------------
struct CdmKernel {
  bool indirect = false;
  uint64_t indirect_address = 0;      // 4-byte aligned: the three u32 workgroup counts
  uint32_t workgroups[3] = {1, 1, 1}; // global workgroup counts (at least 1 each), stored minus one
  bool global_offsets_present = false;
  uint32_t global_offset[3] = {};
  uint32_t usc_common_bytes = 0;      // at most 256 units of 64 bytes
  uint32_t usc_unified_bytes = 0, pds_temp_bytes = 0, pds_data_bytes = 0;
  csb::cdmctrl::UscTarget usc_target = csb::cdmctrl::UscTarget::kAll;
  bool fence = false;
  uint64_t pds_data_address = 0, pds_code_address = 0;   // PDS-heap offsets, 16-byte aligned
  csb::cdmctrl::SdType sd_type = csb::cdmctrl::SdType::kNone;
  bool usc_common_shared = false;
  bool one_workgroup_per_task = false;
  uint32_t max_instances = 32;        // 1..32 per task; 32 is encoded as 0
  uint32_t workgroup_size[3] = {1, 1, 1};   // 1..512 each, stored minus one
  // Event objects need words that the document does not lay out: Unsupported.
  bool event_object = false;
};
[[nodiscard]] CsStatus encode_compute_kernel(const CdmKernel& kernel, CsBlock* out);

// ---- Stream structure --------------------------------------------------------------------------------------------------------------------------
enum class CsKind : uint8_t { Vdm, Cdm };
// STREAM_LINK0/1 to `address` (4-byte aligned). `with_return` (VDM only): a call; the sub-stream ends with STREAM_RETURN.
[[nodiscard]] CsStatus encode_stream_link(CsKind kind, uint64_t address, bool with_return, CsBlock* out);
[[nodiscard]] CsStatus encode_stream_terminate(CsKind kind, bool context, CsBlock* out);
void encode_stream_return(CsBlock* out);   // VDM only

struct CsSegment {
  ArrayView<uint32_t> words;   // CPU view of the buffer
  uint64_t gpu_address = 0;    // its GPU address
};
class ICsSegmentSource {
 public:
  // The next buffer, or false when none can be had.
  [[nodiscard]] virtual bool next_segment(CsSegment* out) = 0;

 protected:
  ~ICsSegmentSource() = default;
};

class PvrRogueCsWriter {
 public:
  static constexpr uint32_t kLinkWords = 2;
  static constexpr uint32_t kGuardWords = csb::vdmctrl::kGuardSizeDefault / 4;
  static_assert(csb::vdmctrl::kGuardSizeDefault == csb::cdmctrl::kGuardSizeDefault);
  static constexpr uint32_t kReservedWords = kLinkWords + kGuardWords;
  // A segment must hold the reserved tail and at least one block of the largest size.
  static constexpr uint32_t kMinSegmentWords = kReservedWords + kCsMaxBlockWords;

  PvrRogueCsWriter(CsKind kind, ICsSegmentSource& source) : kind_(kind), source_(source) {}

  // Takes the first segment; its address is the stream's start (VDM_CTRL_STREAM_BASE / CDM_CTRL_STREAM_BASE).
  [[nodiscard]] CsStatus begin();
  // One block, whole in one segment; a link to a new segment first when it does not fit.
  [[nodiscard]] CsStatus emit(ArrayView<const uint32_t> block);
  [[nodiscard]] CsStatus emit(const CsBlock& block) { return emit(block.view()); }
  // STREAM_TERMINATE (a primary stream) or, VDM only, STREAM_RETURN (a stream reached through a link with return). The writer then takes no more.
  [[nodiscard]] CsStatus terminate(bool context = false);
  [[nodiscard]] CsStatus finish_with_return();

  uint64_t start_address() const { return start_address_; }
  uint32_t segments() const { return segments_; }
  uint64_t words_written() const { return words_written_; }
  bool ended() const { return ended_; }

 private:
  [[nodiscard]] CsStatus take_segment(CsSegment* out);
  void put(ArrayView<const uint32_t> block);
  [[nodiscard]] CsStatus finish(const CsBlock& last);

  CsKind kind_;
  ICsSegmentSource& source_;
  CsSegment current_;
  uint64_t used_ = 0;              // dwords written in the current segment
  uint64_t start_address_ = 0;
  uint64_t words_written_ = 0;
  uint32_t segments_ = 0;
  bool begun_ = false, ended_ = false;
};

}  // namespace hardware::pvr_rogue
