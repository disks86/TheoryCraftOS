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

// The media pipeline and the video decode commands of these chips (docs/Hardware/Intel/Gen4Gen5.md section 13 and the Media companion
// Gen4Gen5.Media.md), the kernel-driver side: what the hardware takes, checked against every rule of the companion.
//
//  - 1     the feature map: which modes and units each group has (VLD not on the 965G, quirk 49; AVC-IT/AVC-MC/VC1-IT, MEDIA_OBJECT_EX,
//          VFE_STATE_EX and the remap table on G4X/ILK; the scoreboard on ILK; the BSD on the video ring of G4X/ILK).
//  - 2.2   the switch from 3D to media in its order: MI_FLUSH, the 965G/965GM vertex-cache toggle around PIPELINE_SELECT (quirk 48),
//          before Ironlake the empty 3D URB (an SF_STATE with no URB entries and a URB_FENCE whose 3D sections are empty), PIPELINE_SELECT
//          media, the one URB_FENCE of the sequence (VFE and CS), STATE_BASE_ADDRESS with the indirect object base, MEDIA_STATE_POINTERS,
//          CS_URB_STATE, STATE_SIP, the 965G/965GM vertex state of the media indirect loader, CONSTANT_BUFFER. A media state change is
//          MI_FLUSH then MEDIA_STATE_POINTERS; the way back is MI_FLUSH and PIPELINE_SELECT 3D, after which the caller emits all 3D state.
//  - 2.3   the URB split (VFE section from 0, CS after it, inside the chip's URB) and the reference's three splits.
//  - 2.4-2.9  VFE_STATE, VFE_STATE_EX, INTERFACE_DESCRIPTOR, MEDIA_STATE_POINTERS, MEDIA_OBJECT (generic and IS mode) and MEDIA_OBJECT_EX
//          with every field, from the generated IntelGen4MediaTables.hpp.
//  - 2.10  the H.264 scoreboard of the working driver.
//  - 3.1   VLD_STATE (the 965GM erratum on remap entries 8..15) and the VLD slice object (length, start and bit offset from the slice and
//          its macroblock offset); 3.3 the IS-mode inline data and coefficient dwords.
//  - 4     the BSD error registers; BSD_IND_OBJ_BASE_ADDR, AVC_BSD_IMG_STATE, AVC_BSD_QM_STATE, AVC_BSD_SLICE_STATE (the weight-128 rule:
//          bitmasks on Ironlake, refused on G4X), AVC_BSD_BUF_BASE_STATE, AVC_BSD_OBJECT and the phantom slice; the buffer sizes of 4.6;
//          the end of the AVC-IT command buffer and the jump into it for the render pass of 4.8.
//
// What this file does not have: the EU kernels every media thread runs (MPEG-2 IDCT and motion compensation, the AVC-IT, ILDB and
// scoreboard kernels). They are the ExecutionUnitIsa work of checklist item G12; decode through IVideoCodecDevice waits for them.
//
// Every encoder checks all of its arguments and the writer's room before it writes, so a refusal leaves the writer as it was. BadArgument:
// a rule of the companion is broken; Unsupported: the chip does not have the mode, unit or field; NoSpace: the writer is full.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4MediaTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Pipeline.hpp"

namespace hardware::intel_gen4 {

// --- 1: what each group offers

enum class MediaMode : uint8_t { Generic = 0, Vld = 1, Is = 2, AvcMc = 4, AvcIt = 7, Vc1It = 0xB };
// Generic and IS everywhere; VLD on 965GM, G4X and ILK (quirk 49); AVC-MC, AVC-IT and VC1-IT on G4X and ILK.
bool media_mode_supported(Group group, MediaMode mode);
// VFE_STATE_EX, MEDIA_OBJECT_EX and the interface descriptor remap table.
inline bool media_extended(Group group) { return group != Group::I965G && group != Group::I965GM; }
inline bool media_scoreboard(Group group) { return group == Group::Ironlake; }
// The BSD on the video ring.
inline bool media_bsd(Group group) { return media_extended(group); }

// --- 2.3

struct MediaUrb {
  uint32_t vfe_entries = 0;   // 1..64, one per thread in flight
  uint32_t vfe_rows = 0;      // entry size in 512-bit rows, 1..512
  uint32_t cs_entries = 0;    // 0 without constants
  uint32_t cs_rows = 0;       // 1..32 with constants
};
// The splits of the working driver (2.3).
inline constexpr MediaUrb kMediaUrbMpeg2Vld{28, 13, 1, 16};
inline constexpr MediaUrb kMediaUrbAvcItIronlake{63, 16, 1, 1};
inline constexpr MediaUrb kMediaUrbAvcItG4x{23, 16, 1, 1};

struct MediaUrbLayout {
  MediaUrb urb;
  uint32_t vfe_fence = 0;   // end of the VFE section
  uint32_t cs_fence = 0;    // end of the constant section: the URB size
  uint32_t max_threads_field = 0;   // VFE_STATE "maximum number of threads - 1": the VFE entry count minus 1
};
// BadArgument: a count or size outside its field; NoSpace: the sections do not fit in the chip's URB.
[[nodiscard]] MemStatus plan_media_urb(Group group, const MediaUrb& urb, MediaUrbLayout* out);

// --- 2.4

struct VfeStateDesc {
  MediaMode mode = MediaMode::Generic;
  uint32_t scratch_base = 0;        // offset from the general state base, 1 KiB aligned; 0 with scratch_kib 0: no scratch
  uint32_t scratch_kib = 0;         // per-thread scratch, 1..12 KiB, 0 for none
  bool children = false;            // spawned child threads (never in VLD mode)
  bool extended = false;            // a VFE_STATE_EX follows (G4X/ILK, not in VLD mode)
  uint32_t interface_descriptors = 0;   // offset of the descriptor array from the general state base, 16-byte aligned
};
inline constexpr uint32_t kVfeStateDwords = 3;
inline constexpr uint32_t kVfeStateAlignment = 32;
[[nodiscard]] MemStatus build_vfe_state(Group group, const VfeStateDesc& d, const MediaUrbLayout& urb, ArrayView<uint32_t> out);

// --- 2.5

struct ScoreboardDependency {
  int8_t dx = 0, dy = 0;   // -8..7
};
struct VfeStateExDesc {
  bool residual_fixed_offset = false;   // must be set in AVC-MC mode
  uint8_t sub_fields = 0;               // 0 none, 1 MV, 3 MV and weight/offset
  uint32_t residual_offset_dwords = 0;  // multiple of 8, below 256
  uint8_t weight_grf = 0, residual_grf = 0;   // 0..31
  uint8_t remap[16] = {};               // interface descriptor for selectors 0..15 (0..15 each)
  bool scoreboard = false;              // Ironlake
  uint8_t scoreboard_mask = 0;
  ScoreboardDependency dependencies[8];
};
inline constexpr uint32_t kVfeStateExDwords = 8;
[[nodiscard]] MemStatus build_vfe_state_ex(Group group, MediaMode mode, const VfeStateExDesc& d, ArrayView<uint32_t> out);
// 2.10: mask 0xFF and the eight neighbour deltas the working driver uses for H.264.
void avc_scoreboard(VfeStateExDesc* d);

// --- 2.6

struct InterfaceDescriptorDesc {
  uint32_t kernel = 0;                  // 965/G4X: offset from the general state base; ILK: from the instruction base; 64-byte aligned
  uint32_t grf_registers = 128;         // 8..128 in steps of 8 (the field is blocks - 1; 2.6 note: 128 is the safe value)
  uint32_t constant_read_length = 0;    // 256-bit units, 0..63
  uint32_t constant_read_offset = 0;    // 0..63
  bool single_program_flow = false;
  bool high_priority = false;           // Ironlake only
  bool alternate_float = false;
  bool illegal_opcode_exception = false, mask_stack_exception = false, software_exception = false;
  uint32_t sampler_state = 0;           // 32-byte aligned
  uint32_t samplers = 0;                // 0..16
  uint32_t binding_table = 0;           // offset from the surface state base, 32-byte aligned
  uint32_t binding_entries = 0;         // 0..31
};
inline constexpr uint32_t kInterfaceDescriptorDwords = 4;
inline constexpr uint32_t kMaxInterfaceDescriptors = 128;   // the 7-bit object field
[[nodiscard]] MemStatus build_interface_descriptor(Group group, const InterfaceDescriptorDesc& d, ArrayView<uint32_t> out);

// --- 2.7: pointers from the general state base, 32-byte aligned; `extended` 0 when no extended state is used.
[[nodiscard]] MemStatus emit_media_state_pointers(GenIndex gen, uint32_t extended, uint32_t vfe, IntelMemCommandWriter& w);

// --- 2.8, 3.3

inline constexpr uint32_t kMediaMaxIndirectBytes = 0x1FFFF;     // the 17-bit length field
inline constexpr uint32_t kMediaVldMaxSliceBytes = 0x1FFE0;
inline constexpr uint32_t kMediaPayloadBytes = 63 * 32;          // inline plus indirect data: 63 registers
inline constexpr uint32_t kMediaGenericMaxInline = 502;          // length - 2 at most 504
inline constexpr uint32_t kMediaGenericMaxIndirectBytes = 496 * 4;
inline constexpr uint32_t kMediaIsInlineDwords = 10;
inline constexpr uint32_t kMediaIndirectStartLimit = 1u << 29;

struct MediaObjectDesc {
  MediaMode mode = MediaMode::Generic;   // Generic or Is (VLD slices: emit_vld_slice)
  uint32_t interface_descriptor = 0;     // 0..127
  bool retain_urb_for_children = false;  // not on the 965G
  bool thread_sync = false;
  uint32_t indirect_bytes = 0;           // 0: none
  uint32_t indirect_start = 0;           // from the indirect object base, below 2^29
  ArrayView<const uint32_t> inline_data;
};
[[nodiscard]] MemStatus emit_media_object(Group group, const MediaObjectDesc& d, IntelMemCommandWriter& w);

// 3.3: one macroblock's inline data in IS mode (dwords 4 to 13 of MEDIA_OBJECT).
struct IsMacroblock {
  uint8_t motion_vertical_field_select = 0;   // 4 bits
  bool second_field = false;
  uint8_t motion_type = 0;                    // 2 bits
  bool field_dct = false;
  bool backward = false, forward = false, intra = false;
  uint8_t coded_block_pattern = 0;            // 6 bits
  uint32_t motion_vectors[4] = {};            // field 0 forward, field 0 backward, field 1 forward, field 1 backward (vertical 31:16)
  uint8_t picture_coding_type = 1;            // 1 I, 2 P, 3 B
  uint8_t picture_structure = 3;              // 1 top, 2 bottom, 3 frame
  uint32_t mb_x = 0, mb_y = 0;                // 0..127
};
[[nodiscard]] MemStatus build_is_inline(const IsMacroblock& mb, ArrayView<uint32_t> out);   // kMediaIsInlineDwords
// One indirect coefficient dword: the value, its raster index (0..63) and whether it is the block's last.
constexpr uint32_t is_coefficient(int16_t value, uint32_t raster_index, bool last) {
  return (static_cast<uint32_t>(static_cast<uint16_t>(value)) << 16) | ((raster_index & 63u) << 1) | (last ? 1u : 0u);
}

// --- 2.9

struct MediaObjectExDesc {
  MediaMode mode = MediaMode::Generic;   // Generic, AvcIt, AvcMc or Vc1It
  uint32_t selector = 0;                 // 0..127, before remapping
  bool thread_sync = false;
  uint32_t indirect_bytes = 0;
  uint32_t indirect_start = 0;
  // Ironlake scoreboard (2.10).
  bool use_scoreboard = false;
  uint32_t x = 0, y = 0;                 // 0..511
  uint32_t colour = 0;                   // 0..3
  uint8_t mask = 0xFF;                   // dependencies 0..7, ANDed with VFE_STATE_EX
  ArrayView<const uint32_t> inline_data; // at least one dword
};
[[nodiscard]] MemStatus emit_media_object_ex(Group group, const MediaObjectExDesc& d, IntelMemCommandWriter& w);

// --- 2.2

struct MediaPipelineSetup {
  // The pipeline the batch is in before the switch. Before Ironlake a switch from 3D needs the empty 3D URB: `transition` holds the 3D
  // unit states of the batch with `sf` pointing at an SF_STATE built by build_empty_sf_state(), resolved against `transition_bases`.
  bool from_3d = true;
  UnitStatePointers transition;
  StateBases transition_bases;
  MediaUrbLayout urb;
  BaseAddressSetting bases;              // indirect_object: the buffer holding the MEDIA_OBJECT indirect data
  uint32_t vfe_state = 0;                // general-state offsets, 32-byte aligned
  uint32_t extended_state = 0;           // VLD_STATE or VFE_STATE_EX; 0: none
  uint32_t sip = 0;                      // STATE_SIP system routine (0: none written)
  bool write_sip = false;
  ConstantBufferSetting curbe;           // valid only with CS entries; units = the CS entry size
  // 965G/965GM: the vertex buffer the media indirect loader reads (2.2 step 4; pitch 0x20, two elements of format 0x002).
  uint32_t loader_buffer = 0;
  uint32_t loader_bytes = 0;
};
// The empty SF_STATE of the 3D-to-media switch before Ironlake (URB entry count 0).
[[nodiscard]] MemStatus build_empty_sf_state(Group group, ArrayView<uint32_t> out);
[[nodiscard]] MemStatus emit_media_pipeline(Group group, const MediaPipelineSetup& s, uint64_t batch_dword_offset, IntelMemCommandWriter& w);
// A media state change between objects: MI_FLUSH, then MEDIA_STATE_POINTERS.
[[nodiscard]] MemStatus emit_media_state_change(GenIndex gen, uint32_t extended, uint32_t vfe, IntelMemCommandWriter& w);
// Back to 3D: MI_FLUSH and PIPELINE_SELECT 3D. The caller then emits all 3D state, the URB fences and pipelined pointers included.
[[nodiscard]] MemStatus emit_return_to_3d(GenIndex gen, IntelMemCommandWriter& w);

// --- 3.1

struct VldPicture {
  uint8_t f_code[2][2] = {{15, 15}, {15, 15}};   // [forward/backward][horizontal/vertical], 4 bits each
  uint8_t intra_dc_precision = 0;     // 0..3
  uint8_t picture_structure = 3;      // 1 top field, 2 bottom field, 3 frame
  bool top_field_first = false;
  bool frame_pred_frame_dct = false;
  bool concealment_motion_vectors = false;
  bool q_scale_type = false;
  bool intra_vlc_format = false;
  bool alternate_scan = false;
  uint8_t picture_coding_type = 1;    // 1 I, 2 P, 3 B
  uint8_t remap[16] = {};             // interface descriptor per selector; 8..15 frame pictures only, and not on the 965GM
};
inline constexpr uint32_t kVldStateDwords = 4;
[[nodiscard]] MemStatus build_vld_state(Group group, const VldPicture& p, ArrayView<uint32_t> out);

struct VldSlice {
  uint32_t slice_offset = 0;          // the slice's data from the indirect object base
  uint32_t slice_bytes = 0;
  uint32_t macroblock_offset_bits = 0;   // bit position of the first macroblock in the slice data
  uint32_t horizontal = 0, vertical = 0;   // slice position in macroblocks, 0..127
  uint32_t macroblocks = 127;         // 127: to the end of the slice
  uint32_t quantiser_scale_code = 1;  // 1..31
};
inline constexpr uint32_t kVldSliceDwords = 6;
[[nodiscard]] MemStatus emit_vld_slice(Group group, const VldSlice& s, IntelMemCommandWriter& w);

// --- 4.1

inline constexpr uint32_t kAvcBsdErrorStatus = 0x4400;
inline constexpr uint32_t kAvcBsdErrorCount = 0x4404;
struct BsdErrors {
  bool premature_completion = false, mv_out_of_range = false, vld = false, bsd = false;
  uint32_t count = 0;   // bits 11:0, saturating
};
// Reads the BSD error registers and clears the status bits that were set (write one to clear). Unsupported without the BSD; Dead for
// an all-ones read.
[[nodiscard]] MemStatus read_bsd_errors(Group group, IntelGen4Mmio& mmio, BsdErrors* out);

// --- 4.2 to 4.7

// 4.2 step 1: the bitstream buffer (4 KiB aligned) and its upper bound (4 KiB aligned, above the base; 0 = no check).
[[nodiscard]] MemStatus emit_bsd_ind_obj_base(Group group, uint32_t base, uint32_t upper_bound, IntelMemCommandWriter& w);

enum class AvcStructure : uint8_t { Frame = 0, TopField = 1, BottomField = 3 };
struct AvcPicture {
  uint32_t width_mb = 0, height_mb = 0;       // frame size in macroblocks, each 1..255, product below 0x8000
  int8_t chroma_qp_offset = 0, second_chroma_qp_offset = 0;   // -12..12
  bool ildb_special_scan = false, it_command_special_scan = false, it_data_special_scan = false;
  bool scaling_matrices = false;
  AvcStructure structure = AvcStructure::Frame;
  uint8_t frame_store = 16;                   // the current picture's frame store ID (the working driver: 16)
  uint8_t residual_offset = 0;
  bool thread_sync_overwrite = false, thread_sync = false;
  bool sixteen_mvs = false;
  uint8_t chroma_format = 1;                  // 0 monochrome, 1 4:2:0
  bool ildb_write = true;
  bool cabac = false;
  bool non_reference = false, constrained_intra = false, direct_8x8 = false, transform_8x8 = false;
  bool frame_mbs_only = true, mbaff = false, field_pic = false;
  uint32_t object_header = media::kMediaObjectExHeader + 10;   // MEDIA_OBJECT_EX of 12 dwords, as the working driver writes
};
[[nodiscard]] MemStatus emit_avc_bsd_img_state(Group group, const AvcPicture& p, IntelMemCommandWriter& w);

// 4.4: lists 0..5 are 4x4 (16 bytes), 6 and 7 are 8x8 (64 bytes); the present lists go out in ascending order.
struct AvcScalingLists {
  uint8_t present = 0;       // bit per list
  uint8_t use_default = 0;
  uint8_t list4x4[6][16] = {};
  uint8_t list8x8[2][64] = {};
};
[[nodiscard]] MemStatus emit_avc_bsd_qm_state(Group group, const AvcScalingLists& lists, IntelMemCommandWriter& w);

// 4.5
inline constexpr uint8_t kAvcRefNonExisting = 0xFF;
constexpr uint8_t avc_reference(uint8_t frame_store, bool long_term, bool bottom) {
  return static_cast<uint8_t>((frame_store & 31u) | (bottom ? 0x20u : 0u) | (long_term ? 0x40u : 0u));
}
struct AvcWeight {
  int16_t weight = 0;   // -128..128
  int8_t offset = 0;
};
struct AvcSliceTables {
  bool ref_present[2] = {false, false};
  uint8_t ref[2][32] = {};
  bool weight_present[2] = {false, false};
  AvcWeight weights[2][32][3] = {};   // [list][reference][Y, Cb, Cr]
};
// The weight-128 bitmasks of AVC_BSD_OBJECT dwords 12 to 15 (Ironlake), bit i for reference i.
struct AvcWeight128 {
  uint32_t luma[2] = {0, 0};
  uint32_t chroma[2] = {0, 0};
};
// Positions are fixed (2-9, 10-17, 18-65, 66-113); the command ends after the last present list, an absent list before it is written
// as non-existing references or zero weights. Nothing to send (no list present): BadArgument. A weight of 128: on Ironlake written as 0
// with the bit set in `weight128`; on G4X Unsupported (the byte cannot hold it and the companion gives no remapping).
[[nodiscard]] MemStatus emit_avc_bsd_slice_state(Group group, const AvcSliceTables& t, AvcWeight128* weight128, IntelMemCommandWriter& w);

struct AvcBuffers {
  uint32_t bsd_row_store = 0, mpr_row_store = 0, it_commands = 0;   // 64-byte aligned
  uint32_t it_data = 0;                 // 4 KiB aligned: the indirect object base of the render pass
  uint32_t it_data_offset_lines = 0;    // 0..63
  uint32_t ildb = 0;                    // 64-byte aligned; 0 when the ILDB data write is off
  uint32_t direct_mv_read[32] = {};     // 64-byte aligned, 0 = none
  uint32_t direct_mv_top = 0, direct_mv_bottom = 0;
  int32_t poc[34] = {};                 // frame store * 2 + bottom; 0 and 1 the current picture
};
[[nodiscard]] MemStatus emit_avc_bsd_buf_base_state(Group group, const AvcBuffers& b, IntelMemCommandWriter& w);

enum class AvcSliceType : uint8_t { P = 0, B = 1, I = 2 };
struct AvcSlice {
  uint32_t data_bytes = 0;              // first macroblock's byte to the last macroblock's last byte, 1..2^22-1
  uint32_t data_start = 0;              // from the BSD_IND_OBJ_BASE_ADDR base, below 2^29
  uint32_t first_mb_bit = 0;            // bit offset of the first macroblock in its byte (0 for CABAC)
  bool conceal_from_reference = false;  // concealment: copy (true) or intra 16x16 (false)
  bool init_current_mb = false;
  uint8_t rewind = 0;                   // 0..15
  uint8_t conceal_picture = 0;          // bit 5 field, 4:0 frame store
  bool interrupt_premature = false, interrupt_mv_range = false, interrupt_entropy = false, interrupt_mb_header = false;
  AvcSliceType type = AvcSliceType::I;
  uint8_t num_ref_l0 = 0, num_ref_l1 = 0;   // 0..32, P and B (l1: B only)
  uint8_t chroma_log2_denom = 0, luma_log2_denom = 0;   // 0..7
  uint8_t weighted_prediction = 0;      // P: 0 off, 1 explicit; B: 0 default, 1 explicit, 2 implicit
  bool direct_spatial = false;
  uint8_t deblocking_idc = 0;           // 0..2
  uint8_t cabac_init_idc = 0;           // 0..2
  uint8_t qp = 26;                      // 0..51
  int8_t beta_offset_div2 = 0, alpha_offset_div2 = 0;   // -6..6
  uint32_t vertical = 0, horizontal = 0;   // slice start in macroblocks, 0..255
  uint32_t first_mb = 0;                // doubled for MBAFF
  bool cabac = false;
  AvcWeight128 weight128;               // Ironlake (from emit_avc_bsd_slice_state)
};
// 4.7. Encrypted bitstreams are not offered (they need protected memory, which this kernel has none of): every encryption field is 0.
[[nodiscard]] MemStatus emit_avc_bsd_object(Group group, const AvcSlice& s, IntelMemCommandWriter& w);
// 4.2 step 5: the phantom slice after the last real one; dword 6 the picture's macroblock count (halved for a field picture).
[[nodiscard]] MemStatus emit_avc_phantom_slice(Group group, uint32_t picture_mbs, bool field, IntelMemCommandWriter& w);
uint32_t avc_bsd_object_dwords(Group group);

// 4.6 and 4.8: the buffers of one picture, in bytes.
struct AvcBufferSizes {
  uint32_t bsd_row_store = 0, mpr_row_store = 0;
  uint32_t it_commands = 0;   // the slots (64 bytes per macroblock, the first half kept for the scoreboard kernel) plus 8 bytes
  uint32_t it_data = 0;       // 2 KiB per macroblock, doubled for field pictures
  uint32_t ildb = 0;          // 128 bytes per macroblock
  uint32_t direct_mv = 0;     // one frame store's direct-MV buffer (128 macroblocks wide)
};
// BadArgument: a width of more than 128 macroblocks (the direct-MV layout's assumption) or a zero size.
[[nodiscard]] MemStatus avc_buffer_sizes(uint32_t width_mb, uint32_t height_mb, bool mbaff, bool field, bool scoreboard, AvcBufferSizes* out);
// 4.8 step 2: MI_BATCH_BUFFER_END after the last command slot of the AVC-IT command buffer; returns the byte offset of the first slot
// (the jump target of step 3). BadArgument when the buffer is too small.
[[nodiscard]] MemStatus finish_avc_it_commands(ArrayView<uint32_t> buffer, uint32_t picture_mbs, bool scoreboard, uint32_t* first_slot);
// 4.8 step 3: MI_BATCH_BUFFER_START (non-secure, GGTT) into the command buffer at `address`.
[[nodiscard]] MemStatus emit_avc_it_jump(GenIndex gen, uint32_t address, IntelMemCommandWriter& w);

}  // namespace hardware::intel_gen4
