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

// The Haswell video enhancement engine (VEBOX, ring base 0x1a000) of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 13 and
// docs/Hardware/Intel/Gen7IvyBridgeHaswell.Video.md sections 8 and 9:
//
//  - the three commands VEB_STATE, VEB_SURFACE_STATE and VEB_DNDI_IECP_STATE, each checked field by field and written whole or
//    not at all;
//  - the DN/DI state table (the generated defaults with the per-frame bits: MCDI enable, progressive DN, the field-order bit)
//    and the IECP state table (97 dwords cleared, then STD/STE with one of the four enhancement curves, ACE, TCC, ProcAmp, CSC
//    and AOI as enabled);
//  - the CSC choice (RGB to YUV, YUV to RGB, the identity matrix for another format change or for a pass with no filter);
//  - IntelGen7VeboxStream, the per-stream state the frames share: the STMM pair that swaps roles every new frame, the
//    current / previous input slots, the first-frame and second-field rules of deinterlacing, and which output slot receives the
//    caller's surface. One frame is MI_FLUSH_DW (without the video-cache invalidate), VEB_STATE, the input and output
//    VEB_SURFACE_STATEs, VEB_DNDI_IECP_STATE and MI_BATCH_BUFFER_END, in one batch.
//
// The gamut compression / expansion tables and the vertex table (VEB_STATE DW4 and DW5) are never filled on Haswell by the only
// source, so the gamut enables are never set; their pages are still given to the engine, as the source does.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7VideoTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

namespace veb {
// VEB_STATE DW1 (Video companion section 8).
inline constexpr uint32_t kPipeSyncDisable = 1u << 10;
inline constexpr uint32_t kOutputSelectShift = 8;
inline constexpr uint32_t kOutputBothFrames = 0, kOutputPreviousOnly = 1, kOutputCurrentOnly = 2;
inline constexpr uint32_t kDownsample444To422 = 1u << 7, kDownsample422To420 = 1u << 6;
inline constexpr uint32_t kFirstFrame = 1u << 5, kDeinterlace = 1u << 4, kDenoise = 1u << 3, kIecp = 1u << 2;
inline constexpr uint32_t kGamutCompression = 1u << 1, kGamutExpansion = 1u << 0;
// VEB_SURFACE_STATE.
inline constexpr uint32_t kSurfaceOutput = 1u << 0;
inline constexpr uint32_t kChromaInterleave = 1u << 27, kHalfPitchChroma = 1u << 2, kTiled = 1u << 1, kTileWalkY = 1u << 0;
inline constexpr uint32_t kMaxDimension = 1u << 14;   // DW2: 14-bit width - 1 and height - 1
inline constexpr uint32_t kMaxPitch = 1u << 17;       // DW3 bits 19:3: pitch - 1
inline constexpr uint32_t kMaxOffset = 1u << 13;      // DW4 / DW5: X offset bits 28:16
inline constexpr uint32_t kMaxRow = 1u << 15;         // DW4 / DW5: Y offset bits 14:0
// State tables: one 4 KiB page each.
inline constexpr uint32_t kTablePage = 4096, kTablePageDwords = kTablePage / 4;
inline constexpr uint32_t kDnDiDwords = 10;
// Every frame starts with the 4-dword MI_FLUSH_DW and ends with MI_BATCH_BUFFER_END, then one MI_NOOP when the batch's count
// would be odd (kFrameDwords counts the end but not that pad).
inline constexpr uint32_t kFlushDwords = 4;
inline constexpr uint32_t kFrameDwords = kFlushDwords + vebox::kVebStateDwords + 2 * vebox::kVebSurfaceStateDwords +
                                         vebox::kVebDndiIecpStateDwords + 1;
// The width VEB_DNDI_IECP_STATE processes is the input width rounded up to this.
inline constexpr uint32_t kProcessWidthAlign = 64;
// The Y tile (section 9): 128 bytes wide, 4 KiB.
inline constexpr uint32_t kYTileWidth = 128, kTileBytes = 4096;
}  // namespace veb

// The formats the engine is fed (section 8: other formats are converted on the render engine first).
enum class VeboxFormat : uint8_t { Nv12, Yuy2, Ayuv, Rgba };
uint32_t vebox_format_code(VeboxFormat format);   // VEB_SURFACE_STATE DW3 bits 31:28
bool vebox_format_is_yuv(VeboxFormat format);
uint32_t vebox_bytes_per_pixel(VeboxFormat format);   // of the first plane (NV12: luma, 1)

struct VeboxSurface {
  uint32_t address = 0;              // graphics address of the first byte
  uint32_t width = 0, height = 0;    // the picture, pixels
  uint32_t surface_width = 0;        // the allocated width (0: the picture width); limits the processed width
  uint32_t pitch = 0;                // bytes per row
  VeboxFormat format = VeboxFormat::Nv12;
  bool tiled = false;                // Y-tiled with the Y-major walk (the only tiling the companion names for the engine)
  uint32_t chroma_row = 0;           // NV12: the row (in luma pitches) at which the interleaved CbCr plane begins
};
// The surface rules: sizes in the 14-bit fields, the pitch in its 17-bit field and at least a row of pixels, the planes inside
// the 4 GiB space, the chroma plane of NV12 below the luma rows and on an even row, a Y-tiled surface 4 KiB aligned with a
// pitch of whole tiles.
[[nodiscard]] intel_mem::MemStatus check_vebox_surface(const VeboxSurface& surface);

// VEB_STATE.
struct VebStateFlags {
  uint32_t output_select = veb::kOutputCurrentOnly;
  bool first_frame = false;
  bool deinterlace = false;
  bool denoise = false;
  bool iecp = false;
};
struct VeboxTables {
  uint32_t dndi = 0, iecp = 0, gamut = 0, vertex = 0;   // graphics addresses of four 4 KiB pages
};
[[nodiscard]] intel_mem::MemStatus veb_state(intel_mem::IntelMemCommandWriter& w, const VebStateFlags& flags, const VeboxTables& tables);
[[nodiscard]] intel_mem::MemStatus veb_surface_state(intel_mem::IntelMemCommandWriter& w, const VeboxSurface& surface, bool output);

// VEB_DNDI_IECP_STATE DW2 to DW9.
struct VeboxFrameStore {
  uint32_t current_input = 0, previous_input = 0;
  uint32_t stmm_input = 0, stmm_output = 0;
  uint32_t denoised_output = 0, current_output = 0, previous_output = 0;
  uint32_t statistics = 0;
};
// The processed width: `input.width` rounded up to 64, limited to the allocated width.
uint32_t vebox_process_width(const VeboxSurface& input);
[[nodiscard]] intel_mem::MemStatus veb_dndi_iecp_state(intel_mem::IntelMemCommandWriter& w, const VeboxSurface& input,
                                                       const VeboxFrameStore& store);

// ---------------------------------------------------------------------------------------------------------- state tables

// The per-frame bits of the DN/DI table (section 9, DW7).
struct VeboxDnDiBits {
  bool motion_compensated = false;   // MCDI enable
  bool deinterlace = false;          // progressive DN is the inverse
  bool top_first = true;             // DN/DI Top First
};
// The DN/DI table into a whole page: the defaults, the frame's bits, the rest of the page zero.
[[nodiscard]] intel_mem::MemStatus fill_vebox_dndi_table(ArrayView<uint32_t> page, const VeboxDnDiBits& bits);

// ProcAmp in the units of its fields (section 9): brightness signed 7.4, contrast unsigned 4.7, and the hue as cos and sin in
// signed 1.8 with the saturation in unsigned 4.7. cos and sin terms are the products cos(hue) x contrast x saturation (and sin).
struct VeboxProcAmp {
  int32_t brightness_q4 = 0;       // -2048 .. 2047 (-128.0 .. 127.9375)
  uint32_t contrast_q7 = 0x80;     // 0 .. 2047 (1.0 = 128)
  uint32_t saturation_q7 = 0x80;   // 1.0 = 128
  int32_t cos_hue_q8 = 256;        // cos(hue) x 256
  int32_t sin_hue_q8 = 0;
};
// The two dwords of the block, or BadArgument when a value or a product does not fit its field.
[[nodiscard]] intel_mem::MemStatus encode_vebox_procamp(const VeboxProcAmp& amp, uint32_t out[2]);

// The colour-space conversion: a 3x3 matrix in row order in signed 2.10 and per-channel offsets on the 10-bit scale.
struct VeboxCsc {
  int16_t coefficient[9];
  int16_t input_offset[3];
  int16_t output_offset[3];
};
enum class VeboxCscKind : uint8_t { None, RgbToYuv, YuvToRgb, Identity };
inline constexpr VeboxCsc kVeboxCscRgbToYuv601 = {{263, 516, 100, -152, -298, 450, 450, -377, -73}, {0, 0, 0}, {64, 512, 512}};
// BT.601 video range with the columns in Y, Cb, Cr order. The companion's G row has the Cb and Cr weights swapped and R's Cr weight
// 1.569 (the source's values); the matrix follows the BT.601 formula that section 19's test compares with (status file: gap).
inline constexpr VeboxCsc kVeboxCscYuvToRgb601 = {{1192, 0, 1634, 1192, -401, -833, 1192, 2065, 0}, {-64, -512, -512}, {0, 0, 0}};
inline constexpr VeboxCsc kVeboxCscIdentity = {{1024, 0, 0, 0, 1024, 0, 0, 0, 1024}, {0, 0, 0}, {0, 0, 0}};
// The CSC a pass needs (section 9): RGB to YUV or back, the identity for another format change or when no other filter runs.
VeboxCscKind choose_vebox_csc(VeboxFormat input, VeboxFormat output, bool other_filters);
const VeboxCsc* vebox_csc_matrix(VeboxCscKind kind);   // null for None
// The eight dwords of the CSC block (enabled), or BadArgument when a coefficient or an offset does not fit.
[[nodiscard]] intel_mem::MemStatus encode_vebox_csc(const VeboxCsc& csc, uint32_t out[8]);

struct VeboxIecpConfig {
  bool skin_tone = false;     // STD/STE with the curve of `ste_factor`
  uint8_t ste_factor = 0;     // 0, 3, 6 or 9 (any other value uses the factor 0 curve, as the source does)
  bool ace = false;
  bool tcc = false;
  bool procamp = false;
  VeboxProcAmp amp;
  VeboxCscKind csc = VeboxCscKind::None;
  bool enabled() const { return skin_tone || ace || tcc || procamp || csc != VeboxCscKind::None; }
};
// The IECP table into a whole page: cleared, then each enabled block; AOI whenever any block is enabled. BadArgument when the
// ProcAmp values do not fit (the page is then left untouched).
[[nodiscard]] intel_mem::MemStatus fill_vebox_iecp_table(ArrayView<uint32_t> page, const VeboxIecpConfig& config);

// ---------------------------------------------------------------------------------------------------------- the stream

enum class VeboxDeinterlace : uint8_t { Off, Bob, MotionAdaptive, MotionCompensated };

struct VeboxFilters {
  bool denoise = false;
  VeboxDeinterlace deinterlace = VeboxDeinterlace::Off;
  bool top_field_first = true;    // the stream's field order
  bool top_field = true;          // the field this call processes (the second call of a frame processes the other field)
  VeboxIecpConfig iecp;           // skin tone, ACE, TCC, ProcAmp; the CSC is chosen by the stream from the formats
};

// The internal surfaces of a stream: the STMM pair (Y-tiled, the input's size), the statistics output and the frame-store slots
// that do not receive the caller's output. All are graphics addresses of surfaces the caller allocated for the stream.
struct VeboxScratch {
  uint32_t stmm[2] = {0, 0};
  uint32_t statistics = 0;
  uint32_t denoised = 0, current = 0, previous = 0;
};

// What a built frame did (for the caller's bookkeeping and the tests).
struct VeboxFrameInfo {
  VebStateFlags state;
  VeboxFrameStore store;
  VeboxDnDiBits dndi;
  VeboxCscKind csc = VeboxCscKind::None;
  bool second_field = false;
};

// One stream of frames. Not thread safe: a stream is fed by one thread, and its batches run in order on the VEBOX ring.
class IntelGen7VeboxStream {
 public:
  IntelGen7VeboxStream(const Gen7Variant& variant, const VeboxScratch& scratch, const VeboxTables& tables)
      : hsw_(variant.hsw()), scratch_(scratch), tables_(tables) {}

  // Builds one frame: the table pages (written through `dndi_page` and `iecp_page`, the CPU views of tables.dndi and
  // tables.iecp) and the batch into `w`. `forward_reference` is the previous input frame (0 for none); motion-adaptive and
  // motion-compensated deinterlacing need one except on the stream's first frame. The second field of a frame (filters.top_field
  // differs from filters.top_field_first) must name the same input as the first. Unsupported off Haswell; BadArgument for a rule
  // the request breaks; NoSpace when the batch has no room. On any failure nothing is written and the stream does not advance.
  [[nodiscard]] intel_mem::MemStatus build_frame(intel_mem::IntelMemCommandWriter& w, ArrayView<uint32_t> dndi_page,
                                                 ArrayView<uint32_t> iecp_page, const VeboxSurface& input,
                                                 uint32_t forward_reference, const VeboxSurface& output,
                                                 const VeboxFilters& filters, VeboxFrameInfo* info = nullptr);

  // Forget the history (a seek, a new stream): the next frame is a first frame.
  void reset() {
    current_input_ = 0;
    previous_input_ = 0;
    stmm_index_ = 0;
    frames_ = 0;
  }
  uint64_t frames() const { return frames_; }
  uint32_t stmm_index() const { return stmm_index_; }

 private:
  [[nodiscard]] intel_mem::MemStatus check_setup() const;

  bool hsw_;
  VeboxScratch scratch_;
  VeboxTables tables_;
  uint32_t current_input_ = 0;    // the current-input slot of the last frame (0: none yet)
  uint32_t previous_input_ = 0;   // its previous-input slot (0: that frame had no reference)
  uint32_t stmm_index_ = 0;       // which of the pair is this frame's STMM output
  uint64_t frames_ = 0;
};

}  // namespace hardware::intel_gen7
