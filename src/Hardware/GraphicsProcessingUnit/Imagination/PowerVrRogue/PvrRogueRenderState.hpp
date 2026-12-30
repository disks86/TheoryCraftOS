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

// The register state of one render pass on a PowerVR Rogue core, as the user-mode side hands it to the kernel (docs/Hardware/Imagination/
// PowerVrRogue.md section 11 "Geometry job registers" and "Fragment job registers"; word layouts from PowerVrRogue.ControlStream.md through
// PvrRogueCsb.hpp; the streams through PvrRogueStreamWriter):
//
//   geometry   VDM_CTRL_STREAM_BASE, TPU_BORDER_COLOUR_TABLE_VDM, PPP_CTRL (wclampen, fixed_point_format), TE_PSG (completeonterminate on the last
//              geometry job, region_stride = region-header stride / 4096, forcenewstate on BRN52942 cores), VDM_CONTEXT_RESUME_TASK0_SIZE (a
//              VDMCTRL PDS_STATE0 word with usc_common_size), view_idx, and on BRN49927 cores TPU with tag_cem_4k_face_packing.
//   fragment   ISP_SCISSOR_BASE, ISP_DBIAS_BASE, ISP_OCLQRY_BASE, ISP_ZLSCTL with ISP_ZLOAD_BASE / ISP_STENCIL_LOAD_BASE (the depth and stencil
//              attachment), FB_CDC_ZLS on cores that need it set up, the PBE register words of each colour target, TPU_BORDER_COLOUR_TABLE_PDM,
//              the background (load-op) PDS program words and the same for the partial-render resume, the eight USC clear registers,
//              USC_PIXEL_OUTPUT_CTRL, ISP_BGOBJDEPTH, ISP_BGOBJVALS, ISP_AA, ISP_CTL, EVENT_PIXEL_PDS_INFO / _DATA of the end-of-tile program,
//              view_idx, the ZLS / SLS strides; on BRN49927 cores TPU as for geometry.
//
// Colour targets are linear (MEMLAYOUT LINEAR), one sample, one layer; their PBE words come from pbe_target_words (the register words that go in
// the fragment command) and pbe_state_words (the state words the end-of-tile PDS program writes to the common store, PvrRoguePdsBuilder
// pixel_event). Facts the document does not state and the readings taken are listed in the status file ("Render state").
//
// Pure functions of their arguments; nothing is kept.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueCsb.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStreamWriter.hpp"

namespace hardware::pvr_rogue {

// The user-mode (Mesa) quirks and enhancements of a core by its BVNC (PowerVrRogue.DeviceInfo.md); false for a core or a number the table lacks.
bool user_mode_quirk(const Bvnc& bvnc, uint32_t brn);
bool user_mode_enhancement(const Bvnc& bvnc, uint32_t ern);
// The user-mode feature values of a core by its BVNC (the Features table of PowerVrRogue.DeviceInfo.md): false for a core the table lacks.
struct UserCoreFeatures {
  uint32_t vdm_cam_size = 0;
  bool vdm_degenerate_culling = false;
  uint32_t max_multisample = 1;   // the most samples per pixel of a render pass (1, 2, 4 or 8)
};
[[nodiscard]] bool user_core_features(const Bvnc& bvnc, UserCoreFeatures* out);

inline constexpr uint32_t kRenderColourTargets = 8;
inline constexpr uint32_t kPbeWordsPerTarget = 3;
inline constexpr uint32_t kUscClearRegisters = csb::kmd_stream::kUscClearRegisterCount;

// The core facts the state depends on: the device information (features), and the user-mode quirks looked up by BVNC.
struct RenderCore {
  const PvrRogueDeviceInfo* info = nullptr;
  Bvnc bvnc;
};

struct GeometryJobDesc {
  uint64_t vdm_stream = 0;               // the VDM control stream (4-byte aligned)
  uint64_t border_colour_table = 0;      // the TPU border-colour table (4-byte aligned)
  bool last = true;                      // the last geometry job of the render (TE_PSG completeonterminate)
  uint64_t region_header_stride = 0;     // bytes per layer of the region headers (a multiple of 4096; PvrRogueRenderTarget)
  uint32_t resume_shared_registers = 0;  // shared registers of the resume task (VDM_CONTEXT_RESUME_TASK0_SIZE usc_common_size)
  uint32_t view_index = 0;               // multiview view index (0..255)
};

// The GEOM command stream. Invalid: a value does not fit its field (alignment, range, stride not a multiple of 4096) or no device information.
[[nodiscard]] GpuStatus write_geometry_stream(const RenderCore& core, const GeometryJobDesc& desc, ByteBuffer& out);

// A colour target: linear, one sample in memory. `packmode` is the memory format the PBE writes; `swizzle[i]` the source channel (PBESTATE SWIZ) stored in
// memory channel i; the pixel-output registers it reads start at `source_register` (0..7; 4..7 need the 8_OUTPUT_REGISTERS layout, not modelled:
// refused).
struct ColourTargetDesc {
  uint64_t address = 0;                  // 4-byte aligned
  uint32_t width = 0, height = 0;        // pixels, 1..16384
  uint32_t stride_pixels = 0;            // the row pitch in pixels (>= width)
  csb::pbestate::Packmode packmode = csb::pbestate::Packmode::kU8u8u8u8;
  uint8_t swizzle[4] = {0, 1, 2, 3};
  bool norm = false;                     // the pixel-output data is normalised (8_PER_CHANNEL source with norm)
  bool source_8bit = false;              // SOURCE_FORMAT: false F16_PER_CHANNEL (32-bit registers), true 8_PER_CHANNEL
  uint32_t source_register = 0;
  uint32_t mrt_index = 0;                // 0..7
  // REG_WORD0 downscale: the pass has several samples per pixel and the PBE writes each pixel as the average of its samples (the resolve at the end
  // of the tile; Mesa's PBE resolve). Linear single-sample memory either way.
  bool downscale = false;
};

// The three PBE register words of a target (REG_WORD0, REG_WORD1, REG_WORD2). False when a value does not fit.
[[nodiscard]] bool pbe_target_words(const RenderCore& core, const ColourTargetDesc& target, uint64_t words[kPbeWordsPerTarget]);
// The two PBE state words (STATE_WORD0, STATE_WORD1) the end-of-tile program emits for a target.
[[nodiscard]] bool pbe_state_words(const RenderCore& core, const ColourTargetDesc& target, uint32_t words[2]);

enum class DepthFormat : uint8_t { F32, Unorm24, Unorm16 };   // ZLS_FORMAT_TYPE F32Z, 24BITINT, 16BITINT

struct DepthTargetDesc {
  bool present = false;
  uint64_t address = 0;                  // 16-byte aligned
  DepthFormat format = DepthFormat::F32;
  uint32_t width = 0, height = 0;        // the physical extent in pixels
  bool load = false, store = true;       // depth load-op load, store-op store
  uint32_t clear_bits = 0;               // the clear value in the depth format (F32: float bits; 24 / 16-bit unorm)
  bool stencil = false;                  // a stencil attachment
  uint64_t stencil_address = 0;          // 16-byte aligned
  bool stencil_load = false, stencil_store = true;
  uint8_t stencil_clear = 0;
  uint32_t zls_stride = 0, sls_stride = 0;   // the depth and stencil load/store strides, as the stream carries them
};

// The background (load-op) programs of a fragment job, as the three PDS_BGRND words carry them (BGRND0, BGRND1, BGRND3_SIZEINFO): the PDS pixel
// program that starts the load shader, and the texture/uniform data-upload program run before it. Addresses are 16-byte aligned PDS-heap
// offsets.
struct BackgroundProgram {
  uint64_t pixel_program = 0;       // BGRND0 shader_addr
  uint64_t upload_code = 0;         // BGRND0 texunicode_addr
  uint64_t upload_data = 0;         // BGRND1 texturedata_addr
  uint32_t upload_data_bytes = 0;   // BGRND3 pds_texturestatesize
  uint32_t upload_temp_bytes = 0;   // BGRND3 pds_tempsize (at least one unit is given)
  uint32_t shared_bytes = 0;        // BGRND3 usc_sharedsize: the shared registers the upload loads
};

// The end-of-tile (pixel-event) program: its data segment and sizes (EVENT_PIXEL_PDS_DATA, EVENT_PIXEL_PDS_INFO).
struct EndOfTileProgram {
  uint64_t data = 0;                // 16-byte aligned PDS-heap offset
  uint32_t data_bytes = 0;          // const_size
  uint32_t temp_stride_bytes = 0;   // temp_stride
  uint32_t shared_bytes = 0;        // usc_sr_size
};

struct FragmentJobDesc {
  uint32_t width = 0, height = 0;          // the render size (pixels)
  uint32_t samples = 1;                    // 1, 2, 4, 8
  uint64_t scissor_table = 0;              // 4-byte aligned
  uint64_t depth_bias_table = 0;           // 4-byte aligned
  uint64_t occlusion_results = 0;          // 16-byte aligned, 0: no occlusion queries
  DepthTargetDesc depth;
  uint32_t colour_targets = 0;             // 0..8
  ColourTargetDesc colour[kRenderColourTargets];
  uint64_t border_colour_table = 0;        // 4-byte aligned
  BackgroundProgram background;            // the load-op programs
  BackgroundProgram partial_render_background;   // their partial-render resume twins
  uint32_t clear_registers[kUscClearRegisters] = {};
  uint32_t pixel_output_registers = 4;     // per pixel: 1, 2, 4 or 8 (USC_PIXEL_OUTPUT_CTRL width)
  EndOfTileProgram end_of_tile;
  bool depth_bias_is_int = false;          // ISP_CTL dbias_is_int (integer depth formats)
  bool process_empty_tiles = false;
  uint32_t view_index = 0;
};

// The FRAG command stream. Invalid: a value does not fit its field, a count out of range, or the core cannot send FRAG (BRN47217).
[[nodiscard]] GpuStatus write_fragment_stream(const RenderCore& core, const FragmentJobDesc& desc, ByteBuffer& out);

}  // namespace hardware::pvr_rogue
