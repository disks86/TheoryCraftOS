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

// The VEBOX of docs/Hardware/Intel/XeHPG.VideoProgramming.md section 9 on a VECS engine, without the SFC (de-noise, de-interlace,
// colour processing and format conversion), over the generated tables of XeHPG.CommandsVebox.md (IntelXeHpgVeboxTables.hpp).
//
// The state blocks VEBOX_STATE points at are built by the CPU into memory the caller owns and maps (each 4 KiB aligned): the DN/DI
// state (`build_vebox_dndi_state`), the IECP state of 133 dwords (`build_vebox_iecp_state`), the gamut / gamma table
// (`build_vebox_gamma_identity`) and the capture-pipe state (`vebox_default_image` of its defaults). Every builder starts from the
// documented default image (the generator's kDefaults) and then sets what the caller asked for; `vebox_apply_fields` changes any
// further field of a block, checked against the block and the field. `emit_vebox_frame` writes the whole batch of section 9 (the
// aux-table load on Meteor Lake / Arrow Lake, the status start tag, VEBOX_STATE, both VEBOX_SURFACE_STATEs, VEB_DI_IECP, MI_FLUSH_DW
// with an optional fence, MI_FLUSH_DW and the end tag, MI_BATCH_BUFFER_END) or nothing.
//
// Not offered (Unsupported, see the status file): the SFC (the document gives SFC_STATE's pipe mode and output formats no values),
// the camera pipe (Bayer input, demosaic, vignette, hot pixels), LACE (no LUT layout), HDR / FP16 / 3D LUT / forward gamma, and a
// frame split over several VEBOXes (no protocol in the document).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVeboxTables.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint32_t kVeboxStateAlignment = 4096;     // every state block and every VEB_DI_IECP surface (address bits 31:12)
inline constexpr uint32_t kVeboxLinearPitchAlignment = 64; // a linear surface's pitch (see the status file)
inline constexpr uint32_t kVeboxMaxDimension = 16384;      // Width / Height minus one in 14 bits
inline constexpr uint32_t kVeboxMaxPitch = 1u << 17;       // Surface Pitch minus one in 17 bits
inline constexpr uint32_t kVeboxStatusSlotBytes = 64;      // the frame's status slot: the start tag at dword 0, the end tag at dword 15
inline constexpr uint32_t kVeboxStatusStartDword = 0;
inline constexpr uint32_t kVeboxStatusEndDword = 15;

// --- State blocks.

// `out` cleared and the defaults written (`out` exactly `dwords` long). BadArgument for a length that is not the block's, or a default
// that does not fit (the generator rules that out).
[[nodiscard]] XeHpgStatus vebox_default_image(ArrayView<const vbx::FieldValue> defaults, uint16_t dwords, ArrayView<uint32_t> out);
// Each field set in `block`; every one checked first (inside the block, the value within the field), then all written or none.
[[nodiscard]] XeHpgStatus vebox_apply_fields(ArrayView<const vbx::FieldValue> fields, ArrayView<uint32_t> block);

struct VeboxDndiParams {
  bool chroma_denoise = false;     // ChromaDenoiseEnable
  bool progressive = true;         // ProgressiveDn: the input is a progressive frame (DN without DI)
  bool top_field_first = true;     // DnDiTopFirst (interlaced input)
  bool motion_compensated = false; // McdiEnable
};
// VEBOX_DNDI_STATE (53 dwords) from its defaults with the frame's flags.
[[nodiscard]] XeHpgStatus build_vebox_dndi_state(const VeboxDndiParams& params, ArrayView<uint32_t> out);

struct VeboxProcamp {
  bool enable = false;
  int32_t brightness = 0;          // s7.4 (-128.0 to 127.9375 in sixteenths)
  uint32_t contrast = 128;         // u4.7 (128 = 1.0)
  int32_t sin_cs = 0;              // s7.8: sin(hue) x contrast x saturation (256 = 1.0)
  int32_t cos_cs = 256;            // s7.8: cos(hue) x contrast x saturation
};
struct VeboxCsc {
  bool enable = false;
  int32_t c[9] = {65536, 0, 0, 0, 65536, 0, 0, 0, 65536};   // row-major 3x3, s2.16 in 19 bits (65536 = 1.0)
  uint16_t offset_in[3] = {};      // the fields' own encoding
  uint16_t offset_out[3] = {};
};
struct VeboxIecpParams {
  bool std_ste = false;            // skin tone detection / enhancement (VEBOX_STD_STE_STATE StdEnable, SteEnable)
  bool tcc = false;                // total colour control
  bool ace = false;                // automatic contrast enhancement
  VeboxProcamp procamp;
  VeboxCsc csc;                    // VEBOX_CSC_STATE (back end)
  VeboxCsc front_end_csc;          // VEBOX_FRONT_END_CSC_STATE
  bool alpha_from_state = false;   // VEBOX_ALPHA_AOI_STATE: the output alpha from `alpha` instead of the message
  uint16_t alpha = 0;
};
// VEBOX_IECP_STATE (133 dwords): every block's defaults at its offset, then the enables and values above.
[[nodiscard]] XeHpgStatus build_vebox_iecp_state(const VeboxIecpParams& params, ArrayView<uint32_t> out);
// Gamut_Expansion_Gamma_Correction (1024 dwords) as the identity curve the document names: entry n's fields n x 256, entry 255's 65535.
[[nodiscard]] XeHpgStatus build_vebox_gamma_identity(ArrayView<uint32_t> out);

// --- The frame.

enum class VeboxFormat : uint8_t {
  Nv12, P010, P016,                 // planar 4:2:0 with interleaved chroma
  P210, P216,                       // planar 4:2:2
  Yuy2, Yvyu, Uyvy, Vyuy, Y210, Y216,   // packed 4:2:2
  Ayuv, Y410, Y416,                 // packed 4:4:4
  Rgba8, Bgra8, Rgb10a2, Rgba16,    // RGB
  Y8, Y16,                          // luma only
};
enum class VeboxTiling : uint8_t { Linear = 0, Tile64 = 1, XMajor = 2, Tile4 = 3 };   // TileMode values (TILEF is Tile4)

struct VeboxSurface {
  VeboxFormat format = VeboxFormat::Nv12;
  VeboxTiling tiling = VeboxTiling::Linear;
  uint32_t width = 0, height = 0;  // the processed size (1 to 16384), aligned as the format needs (see vebox_surface_state)
  uint32_t pitch = 0;              // bytes; a multiple of 64 when linear
  uint32_t chroma_row = 0;         // planar formats: the row of the first chroma line (below 2^15), at least `height`
  uint32_t frame_row = 0;          // YOffsetForFrame (below 2^15)
  uint8_t compression_format = 0;  // CompressionFormat (0 to 15) of a compressed surface
};

struct VeboxBuffer {
  uint64_t address = 0;            // 0: not used; else 4 KiB aligned below 2^48
  uint8_t mocs = 0;                // MOCS index (6 bits)
  bool compressed = false;         // memory compression, then render (true) or media compression
  bool render_compression = false;
  uint8_t priority = 0;            // arbitration priority 0 (highest) to 3
};

enum class VeboxDiOutput : uint8_t { Both = 0, PreviousOnly = 1, CurrentOnly = 2 };

struct VeboxJob {
  bool denoise = false;            // DnEnable: the denoised current frame to `denoised_output`
  bool deinterlace = false;        // DiEnable
  bool first_frame = false;        // DnDiFirstFrame: there is no valid previous frame (no previous input read)
  VeboxDiOutput di_output = VeboxDiOutput::Both;
  bool disable_temporal_denoise = false;
  bool iecp = false;               // GlobalIecpEnable: the IECP state's blocks run
  bool gamut_expansion = false;    // ColorGamutExpansionEnable / Compression with the gamma table at `gamut_state`
  bool gamut_compression = false;
  bool gamut_expansion_front = false;   // GamutExpansionPosition
  uint8_t state_mocs = 0;          // MOCS index of the state blocks (StateSurfaceControlBits = index << 1)
  uint64_t dndi_state = 0;         // the state blocks: 4 KiB aligned below 2^48; 0 where the function is off
  uint64_t iecp_state = 0;
  uint64_t gamut_state = 0;
  uint64_t vertex_table = 0;
  uint64_t capture_pipe_state = 0;
  VeboxSurface input, output;      // VEBOX_SURFACE_STATE 0 (input and the denoised output) and 1 (every other output)
  VeboxBuffer current_input;       // always
  VeboxBuffer previous_input;      // DN or DI unless first_frame
  VeboxBuffer stmm_input, stmm_output;   // DI
  VeboxBuffer denoised_output;     // DN
  VeboxBuffer current_output;      // unless only DN runs
  VeboxBuffer previous_output;     // DI unless di_output is CurrentOnly
  VeboxBuffer statistics;          // DN or DI
  VeboxBuffer ace_histogram;       // ACE (LaceAceRgbHistogram output), optional
};

struct VeboxFrameSetup {
  uint32_t instance = 0;           // VECS instance (0 to 3)
  uint64_t status_slot = 0;        // 64-byte aligned, below 2^48
  bool status_ggtt = false;
  uint32_t submission = 0;         // the tags are submission + 1
  uint64_t aux_table_root = 0;     // Meteor Lake / Arrow Lake: the aux table of compressed surfaces (0: none)
  uint64_t fence_address = 0;      // 0: none; else 8-byte aligned, MI_FLUSH_DW stores fence_value
  uint32_t fence_value = 0;
};

// VEBOX_SURFACE_STATE for one surface: BadArgument for a size, pitch, offset or alignment the format does not take (NV12 / P01x even
// width and height, a multiple of 4 high with DI; packed 4:2:2 even width, even height with DI; AYUV / Y41x even width).
[[nodiscard]] XeHpgStatus vebox_surface_state(const VeboxSurface& surface, bool output, bool deinterlace, ArrayView<uint32_t> out);
uint32_t vebox_frame_dwords(const XeHpgIdentity& identity, const VeboxFrameSetup& setup);
// The batch of section 9 into `w`: Ok, or BadArgument / Unsupported / NoSpace with nothing written.
[[nodiscard]] XeHpgStatus emit_vebox_frame(const XeHpgIdentity& identity, intel_mem::IntelMemCommandWriter& w, const VeboxFrameSetup& setup,
                                           const VeboxJob& job);

// The status slot after the batch ran: `done` when both tags read submission + 1. BadArgument for a slot of the wrong size, Dead when
// both tags read all-ones.
[[nodiscard]] XeHpgStatus read_vebox_status(const VeboxFrameSetup& setup, ConstByteView slot, bool* done);

}  // namespace hardware::intel_xehpg
