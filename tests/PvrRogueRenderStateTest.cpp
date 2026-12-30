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

// PvrRogueRenderState: the geometry and fragment command streams of a render pass, each written, read back through the kernel's process_stream
// and checked against register words worked out by hand from PowerVrRogue.ControlStream.md and section 11; the PBE words of a colour target; the
// user-mode quirk table against PowerVrRogue.DeviceInfo.md; every refusal; an allocation failure at every point.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueRenderState.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using streams::StreamKind;
namespace pbe = hardware::pvr_rogue::csb::pbestate;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(...) do { ++g_checks; if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

drivertest::DmaArena g_arena(4ull << 20);

constexpr Bvnc kBxs{36, 53, 104, 796};    // BXS-4-64: BRN72168 and BRN72463, no BRN52942
constexpr Bvnc kGx6250{4, 40, 2, 51};     // GX6250: BRN52942 and BRN49927
constexpr Bvnc kUnknown{1, 2, 3, 4};

uint32_t get32(const std::vector<uint8_t>& d, uint32_t at) {
  uint32_t v;
  memcpy(&v, d.data() + at, 4);
  return v;
}
uint64_t get64(const std::vector<uint8_t>& d, uint32_t at) {
  uint64_t v;
  memcpy(&v, d.data() + at, 8);
  return v;
}

std::vector<uint8_t> process(StreamKind kind, const PvrRogueDeviceInfo& info, const ByteBuffer& stream) {
  std::vector<uint8_t> dest(stream_dest_bytes(kind), 0xEE);
  const GpuStatus status = process_stream(kind, info, stream.view(), ByteView(dest.data(), dest.size()));
  CHECK(status == GpuStatus::Ok);
  return dest;
}

void test_user_quirks() {
  CHECK(user_mode_quirk(kGx6250, 52942) && user_mode_quirk(kGx6250, 49927) && !user_mode_quirk(kGx6250, 72168));
  CHECK(!user_mode_quirk(kBxs, 52942) && user_mode_quirk(kBxs, 72168) && user_mode_quirk(kBxs, 72463) && user_mode_quirk(kBxs, 44079));
  CHECK(user_mode_quirk(Bvnc{33, 15, 11, 3}, 70165) && !user_mode_quirk(Bvnc{33, 15, 11, 3}, 44079));
  CHECK(!user_mode_quirk(kUnknown, 70165) && !user_mode_quirk(kGx6250, 12345));
  CHECK(user_mode_enhancement(Bvnc{33, 15, 11, 3}, 42307) && !user_mode_enhancement(Bvnc{5, 9, 1, 46}, 42307) && user_mode_enhancement(Bvnc{5, 9, 1, 46}, 35421));
  CHECK(!user_mode_enhancement(kUnknown, 35421));
}

using GeomCmd = fwif::RogueFwifCmdGeom;
using GeomRegs = fwif::RogueFwifGeomRegs;
using FragCmd = fwif::RogueFwifCmdFrag;
using FragRegs = fwif::RogueFwifFragRegs;
constexpr uint32_t kG = GeomCmd::regs.offset;
constexpr uint32_t kF = FragCmd::regs.offset;

GeometryJobDesc geometry() {
  GeometryJobDesc g;
  g.vdm_stream = 0x80'1234'5674ull;
  g.border_colour_table = 0x80'0000'1000ull;
  g.last = true;
  g.region_header_stride = 3 * 4096;
  g.resume_shared_registers = 33;   // 132 bytes: 3 units of 64
  g.view_index = 5;
  return g;
}

void test_geometry() {
  ByteBuffer out(g_arena);
  PvrRogueDeviceInfo plain;
  RenderCore bxs{&plain, kBxs};
  CHECK(write_geometry_stream(bxs, geometry(), out) == GpuStatus::Ok && out.size() == 40);
  std::vector<uint8_t> d = process(StreamKind::Geom, plain, out);
  // VDM_CTRL_STREAM_BASE addr 39:2 (>> 2): the address itself; TPU_BORDER_COLOUR_TABLE_VDM 37:0 (>> 2).
  CHECK(get64(d, kG + GeomRegs::vdm_ctrl_stream_base.offset) == 0x80'1234'5674ull);
  CHECK(get64(d, kG + GeomRegs::tpu_border_colour_table.offset) == (0x80'0000'1000ull >> 2));
  // PPP_CTRL: wclampen (1) and fixed_point_format (9).
  CHECK(get32(d, kG + GeomRegs::ppp_ctrl.offset) == (1u << 1 | 1u << 9));
  // TE_PSG: completeonterminate (17), region_stride 10:0 = 3, no forcenewstate (13) without BRN52942.
  CHECK(get32(d, kG + GeomRegs::te_psg.offset) == (1u << 17 | 3u));
  // VDM_CONTEXT_RESUME_TASK0_SIZE: PDS_STATE0 usc_common_size 24:16 = ceil(33 * 4 / 64) = 3.
  CHECK(get32(d, kG + GeomRegs::vdm_context_resume_task0_size.offset) == 3u << 16);
  CHECK(get32(d, kG + GeomRegs::view_idx.offset) == 5 && get32(d, kG + GeomRegs::tpu.offset) == 0);

  // GX6250: forcenewstate; BRN49927 (a must-have of the firmware's list): TPU tag_cem_4k_face_packing (5) in the extension header.
  PvrRogueDeviceInfo quirk;
  quirk.set(Quirk::Brn49927);
  RenderCore gx{&quirk, kGx6250};
  GeometryJobDesc g = geometry();
  g.last = false;
  CHECK(write_geometry_stream(gx, g, out) == GpuStatus::Ok && out.size() == 48);
  d = process(StreamKind::Geom, quirk, out);
  CHECK(get32(d, kG + GeomRegs::te_psg.offset) == (1u << 13 | 3u) && get32(d, kG + GeomRegs::tpu.offset) == 1u << 5);

  // Refusals: nothing left in `out`.
  auto refused = [&](const RenderCore& core, const GeometryJobDesc& desc) {
    CHECK(out.put32(0xDEAD));
    return write_geometry_stream(core, desc, out) == GpuStatus::Invalid && out.size() == 0;
  };
  g = geometry();
  g.vdm_stream = 0x1002;
  CHECK(refused(bxs, g));
  g = geometry();
  g.vdm_stream = 1ull << 40;
  CHECK(refused(bxs, g));
  g = geometry();
  g.border_colour_table = 0x1001;
  CHECK(refused(bxs, g));
  g = geometry();
  g.region_header_stride = 4096 + 64;
  CHECK(refused(bxs, g));
  g = geometry();
  g.region_header_stride = uint64_t{2048} * 4096;   // region_stride is 11 bits: 2047 pages at most
  CHECK(refused(bxs, g));
  g.region_header_stride = uint64_t{2047} * 4096;
  CHECK(write_geometry_stream(bxs, g, out) == GpuStatus::Ok);
  g = geometry();
  g.view_index = 256;
  CHECK(refused(bxs, g));
  g = geometry();
  g.resume_shared_registers = 512 * 16;   // usc_common_size 9 bits: 511 units of 64 bytes = 8176 registers
  CHECK(refused(bxs, g));
  g.resume_shared_registers = 8176;
  CHECK(write_geometry_stream(bxs, g, out) == GpuStatus::Ok);
  CHECK(refused(RenderCore{nullptr, kBxs}, geometry()));
}

ColourTargetDesc colour(uint64_t address) {
  ColourTargetDesc t;
  t.address = address;
  t.width = 64;
  t.height = 32;
  t.stride_pixels = 64;
  t.packmode = pbe::Packmode::kU8u8u8u8;
  t.swizzle[0] = 2;
  t.swizzle[1] = 1;
  t.swizzle[2] = 0;
  t.swizzle[3] = 3;
  t.norm = true;
  t.source_8bit = true;
  return t;
}

void test_pbe_words() {
  PvrRogueDeviceInfo plain;
  RenderCore core{&plain, kBxs};
  uint64_t w[3] = {9, 9, 9};
  const ColourTargetDesc t = colour(0xAB'CDEF'1230ull);
  CHECK(pbe_target_words(core, t, w));
  // REG_WORD0: linestride 49:34 = (64 - 1) / 2 = 31, memlayout LINEAR (0), swizzles 31:29 = 3, 28:26 = 0, 25:23 = 1, 22:20 = 2, minclip_x 0.
  CHECK(w[0] == (uint64_t{31} << 34 | 3u << 29 | 0u << 26 | 1u << 23 | 2u << 20));
  // REG_WORD1: maxclip_x 45:32 = 63, maxclip_y 13:0 = 31, the minimum clips and sizes 0. REG_WORD2: 0.
  CHECK(w[1] == (uint64_t{63} << 32 | 31u) && w[2] == 0);
  // A multisampled pass: REG_WORD0 downscale (bit 56), the rest unchanged.
  ColourTargetDesc resolved = t;
  resolved.downscale = true;
  uint64_t r[3] = {};
  CHECK(pbe_target_words(core, resolved, r) && r[0] == (w[0] | uint64_t{1} << 56) && r[1] == w[1] && r[2] == 0);
  // An odd stride counts from 0 in units of two pixels: 65 -> 32.
  ColourTargetDesc odd = t;
  odd.stride_pixels = 65;
  CHECK(pbe_target_words(core, odd, w) && (w[0] >> 34 & 0xFFFF) == 32);
  ColourTargetDesc bad = t;
  bad.stride_pixels = 63;
  CHECK(!pbe_target_words(core, bad, w));
  bad = t;
  bad.width = 0;
  CHECK(!pbe_target_words(core, bad, w));
  bad = t;
  bad.height = 16385;
  CHECK(!pbe_target_words(core, bad, w));
  bad = t;
  bad.swizzle[2] = 6;
  CHECK(!pbe_target_words(core, bad, w));
  bad = t;
  bad.width = bad.stride_pixels = 16384;
  bad.height = 16384;
  CHECK(pbe_target_words(core, bad, w) && (w[1] >> 32 & 0x3FFF) == 16383 && (w[1] & 0x3FFF) == 16383);

  // STATE_WORD0: address bits 33:2; STATE_WORD1: bits 39:34 in 5:0, packmode 12:7, norm 13, source_pos 15:14, mrt_index 18:16, source_format 19.
  uint32_t s[2] = {};
  ColourTargetDesc st = t;
  st.source_register = 2;
  st.mrt_index = 5;
  CHECK(pbe_state_words(core, st, s));
  CHECK(s[0] == static_cast<uint32_t>(0xAB'CDEF'1230ull >> 2));
  CHECK(s[1] == ((0xAB'CDEF'1230ull >> 34) | 0u << 7 | 1u << 13 | 2u << 14 | 5u << 16 | 1u << 19));
  st = t;
  st.packmode = pbe::Packmode::kF32f32f32f32;
  st.norm = false;
  st.source_8bit = false;
  CHECK(pbe_state_words(core, st, s) && s[1] == ((0xAB'CDEF'1230ull >> 34) | 0xDu << 7));
  bad = t;
  bad.source_register = 4;
  CHECK(!pbe_state_words(core, bad, s));
  bad = t;
  bad.mrt_index = 8;
  CHECK(!pbe_state_words(core, bad, s));
  bad = t;
  bad.address = 0x1002;
  CHECK(!pbe_state_words(core, bad, s));
  bad = t;
  bad.address = 1ull << 40;
  CHECK(!pbe_state_words(core, bad, s));
  bad = t;
  bad.packmode = pbe::Packmode::kInvalid;
  CHECK(!pbe_state_words(core, bad, s));
}

FragmentJobDesc fragment() {
  FragmentJobDesc f;
  f.width = 64;
  f.height = 32;
  f.scissor_table = 0x80'0000'2004ull;
  f.depth_bias_table = 0x80'0000'3008ull;
  f.occlusion_results = 0;
  f.depth.present = true;
  f.depth.address = 0x80'0010'0000ull;
  f.depth.format = DepthFormat::F32;
  f.depth.width = 70;    // 5 x 3 tiles of 16
  f.depth.height = 33;
  f.depth.load = false;
  f.depth.store = true;
  f.depth.clear_bits = 0x3F80'0000u;   // 1.0f
  f.depth.zls_stride = 0x1234;
  f.depth.sls_stride = 0x5678;
  f.colour_targets = 2;
  f.colour[0] = colour(0x80'0020'0000ull);
  f.colour[1] = colour(0x80'0030'0000ull);
  f.colour[1].stride_pixels = 128;
  f.border_colour_table = 0x80'0000'4000ull;
  f.background.pixel_program = 0x1230;
  f.background.upload_code = 0x4560;
  f.background.upload_data = 0x7890;
  f.background.upload_data_bytes = 80;   // 5 units of 4 dwords (TA / CR sizes count registers: csb::set_register_bytes)
  f.background.upload_temp_bytes = 0;    // one unit given
  f.background.shared_bytes = 136;       // 3 units of 16 registers (the last one partly used)
  f.partial_render_background = f.background;
  f.partial_render_background.pixel_program = 0x2000;
  for (uint32_t i = 0; i < kUscClearRegisters; ++i) f.clear_registers[i] = 0x1111'1111u * (i + 1);
  f.pixel_output_registers = 4;
  f.end_of_tile.data = 0xABC0;
  f.end_of_tile.data_bytes = 96;          // const_size 6 (units of 4 dwords)
  f.end_of_tile.temp_stride_bytes = 32;   // temp_stride 2
  f.end_of_tile.shared_bytes = 192;       // usc_sr_size 3 (units of 16 registers)
  f.view_index = 2;
  return f;
}

void test_fragment() {
  ByteBuffer out(g_arena);
  PvrRogueDeviceInfo plain;
  RenderCore bxs{&plain, kBxs};
  CHECK(write_fragment_stream(bxs, fragment(), out) == GpuStatus::Ok);
  std::vector<uint8_t> d = process(StreamKind::Frag, plain, out);
  CHECK(get64(d, kF + FragRegs::isp_scissor_base.offset) == 0x80'0000'2004ull && get64(d, kF + FragRegs::isp_dbias_base.offset) == 0x80'0000'3008ull);
  CHECK(get64(d, kF + FragRegs::isp_oclqry_base.offset) == 0);
  // ISP_ZLSCTL: extents 5 - 1 (12:3) and 3 - 1 (36:27), formats F32Z (0), zstoreen 19, forcezstore 2, no loads.
  CHECK(get64(d, kF + FragRegs::isp_zlsctl.offset) == (uint64_t{4} << 3 | uint64_t{2} << 27 | 1u << 19 | 1u << 2));
  CHECK(get64(d, kF + FragRegs::isp_zload_store_base.offset) == 0x80'0010'0000ull && get64(d, kF + FragRegs::isp_stencil_load_store_base.offset) == 0);
  // The PBE words of the two targets; targets 2..7 zero.
  const uint64_t swiz = 3u << 29 | 1u << 23 | 2u << 20;
  CHECK(get64(d, kF + FragRegs::pbe_word.offset) == (uint64_t{31} << 34 | swiz) && get64(d, kF + FragRegs::pbe_word.offset + 8) == (uint64_t{63} << 32 | 31u));
  CHECK(get64(d, kF + FragRegs::pbe_word.offset + 24) == (uint64_t{63} << 34 | swiz) && get64(d, kF + FragRegs::pbe_word.offset + 48) == 0);
  CHECK(get64(d, kF + FragRegs::tpu_border_colour_table.offset) == (0x80'0000'4000ull >> 2));
  // PDS_BGRND0: shader_addr 31:4, texunicode_addr 63:36; BGRND1: texturedata_addr 63:36; BGRND3: usc_sharedsize 63:55 = 3,
  // pds_texturestatesize 22:16 = 5, pds_tempsize 3:0 = 1.
  CHECK(get64(d, kF + FragRegs::pds_bgnd.offset) == (uint64_t{0x123} << 4 | uint64_t{0x456} << 36));
  CHECK(get64(d, kF + FragRegs::pds_bgnd.offset + 8) == uint64_t{0x789} << 36);
  CHECK(get64(d, kF + FragRegs::pds_bgnd.offset + 16) == (uint64_t{3} << 55 | 5u << 16 | 1u));
  CHECK(get64(d, kF + FragRegs::pds_pr_bgnd.offset) == (uint64_t{0x200} << 4 | uint64_t{0x456} << 36));
  bool clears = true;
  for (uint32_t i = 0; i < kUscClearRegisters; ++i) clears = clears && get32(d, kF + FragRegs::usc_clear_register.offset + 4 * i) == 0x1111'1111u * (i + 1);
  CHECK(clears);
  // USC_PIXEL_OUTPUT_CTRL width 4REGISTERS (1); ISP_BGOBJDEPTH the clear bits; ISP_BGOBJVALS enablebgtag 9, mask 8; ISP_AA AA_NONE.
  CHECK(get32(d, kF + FragRegs::usc_pixel_output_ctrl.offset) == 1 && get32(d, kF + FragRegs::isp_bgobjdepth.offset) == 0x3F80'0000u);
  CHECK(get32(d, kF + FragRegs::isp_bgobjvals.offset) == (1u << 9 | 1u << 8) && get32(d, kF + FragRegs::isp_aa.offset) == 0);
  // ISP_CTL: sample_pos 16 only (no multicore).
  CHECK(get32(d, kF + FragRegs::isp_ctl.offset) == 1u << 16);
  // EVENT_PIXEL_PDS_INFO: usc_sr_size 14:9 = 3, temp_stride 8:5 = 2, const_size 4:0 = 6; EVENT_PIXEL_PDS_DATA addr 31:4.
  CHECK(get32(d, kF + FragRegs::event_pixel_pds_info.offset) == (3u << 9 | 2u << 5 | 6u) && get32(d, kF + FragRegs::event_pixel_pds_data.offset) == 0xABC0);
  CHECK(get32(d, kF + FragRegs::view_idx.offset) == 2 && get32(d, FragCmd::zls_stride.offset) == 0x1234 && get32(d, FragCmd::sls_stride.offset) == 0x5678);
  CHECK(get32(d, kF + FragRegs::tpu.offset) == 0);

  // Depth loaded, a stencil attachment, 24-bit depth, 4 samples, 8 pixel-output registers, integer depth bias, empty tiles processed.
  FragmentJobDesc f = fragment();
  f.depth.load = true;
  f.depth.format = DepthFormat::Unorm24;
  f.depth.clear_bits = 0xFF'FFFF;
  f.depth.stencil = true;
  f.depth.stencil_address = 0x80'0040'0010ull;
  f.depth.stencil_load = true;
  f.depth.stencil_store = false;
  f.depth.stencil_clear = 0x7F;
  f.samples = 4;
  f.pixel_output_registers = 8;
  f.depth_bias_is_int = true;
  f.process_empty_tiles = true;
  CHECK(write_fragment_stream(bxs, f, out) == GpuStatus::Ok);
  d = process(StreamKind::Frag, plain, out);
  CHECK(get64(d, kF + FragRegs::isp_zlsctl.offset) ==
        (uint64_t{4} << 3 | uint64_t{2} << 27 | uint64_t{1} << 23 | uint64_t{1} << 25 | 1u << 15 | 1u << 19 | 1u << 14 | 1u << 1 | 1u << 2));
  CHECK(get64(d, kF + FragRegs::isp_stencil_load_store_base.offset) == (0x80'0040'0010ull | 1));
  CHECK(get32(d, kF + FragRegs::isp_bgobjdepth.offset) == 0xFF'FFFF && get32(d, kF + FragRegs::isp_bgobjvals.offset) == (1u << 9 | 1u << 8 | 0x7F));
  CHECK(get32(d, kF + FragRegs::isp_aa.offset) == 2 && get32(d, kF + FragRegs::usc_pixel_output_ctrl.offset) == 2);
  CHECK(get32(d, kF + FragRegs::isp_ctl.offset) == (1u << 16 | 1u << 17 | 1u << 20));
  // No depth or stencil: ZLSCTL 0, the clear depth 0, the stencil clear 0.
  f = fragment();
  f.depth.present = false;
  CHECK(write_fragment_stream(bxs, f, out) == GpuStatus::Ok);
  d = process(StreamKind::Frag, plain, out);
  CHECK(get64(d, kF + FragRegs::isp_zlsctl.offset) == 0 && get64(d, kF + FragRegs::isp_zload_store_base.offset) == 0 &&
        get32(d, kF + FragRegs::isp_bgobjdepth.offset) == 0);

  // skip_init_hdrs (31) on a multicore core with the simple internal parameter format, not on BRN72168 / BRN72463 cores; BRN49927's TPU word.
  PvrRogueDeviceInfo multi;
  multi.set(Feature::GpuMulticoreSupport);
  multi.set(Feature::SimpleInternalParameterFormat, 2);
  multi.set(Quirk::Brn49927);
  RenderCore other{&multi, Bvnc{33, 15, 11, 3}};
  CHECK(write_fragment_stream(other, fragment(), out) == GpuStatus::Ok);
  d = process(StreamKind::Frag, multi, out);
  CHECK(get32(d, kF + FragRegs::isp_ctl.offset) == (1u << 16 | 1u << 31) && get32(d, kF + FragRegs::tpu.offset) == 1u << 5);
  RenderCore bxs_multi{&multi, kBxs};
  CHECK(write_fragment_stream(bxs_multi, fragment(), out) == GpuStatus::Ok);
  d = process(StreamKind::Frag, multi, out);
  CHECK(get32(d, kF + FragRegs::isp_ctl.offset) == 1u << 16);

  // Refusals.
  auto refused = [&](const RenderCore& core, const FragmentJobDesc& desc) {
    CHECK(out.put32(0xDEAD));
    return write_fragment_stream(core, desc, out) == GpuStatus::Invalid && out.size() == 0;
  };
  f = fragment();
  f.samples = 3;
  CHECK(refused(bxs, f));
  f = fragment();
  f.pixel_output_registers = 3;
  CHECK(refused(bxs, f));
  f = fragment();
  f.colour_targets = 9;
  CHECK(refused(bxs, f));
  f = fragment();
  f.width = 0;
  CHECK(refused(bxs, f));
  f = fragment();
  f.view_index = 256;
  CHECK(refused(bxs, f));
  f = fragment();
  f.depth.width = 0;
  CHECK(refused(bxs, f));
  f = fragment();
  f.depth.address = 0x80'0010'0008ull;   // 16-byte aligned
  CHECK(refused(bxs, f));
  f = fragment();
  f.depth.format = DepthFormat::Unorm24;
  f.depth.clear_bits = 0x100'0000;
  CHECK(refused(bxs, f));
  f = fragment();
  f.depth.format = DepthFormat::Unorm16;
  f.depth.clear_bits = 0x1'0000;
  CHECK(refused(bxs, f));
  f = fragment();
  f.depth.width = 16 * 1025;   // zlsextent is 10 bits: 1024 tiles
  CHECK(refused(bxs, f));
  f = fragment();
  f.colour[1].stride_pixels = 10;
  CHECK(refused(bxs, f));
  f = fragment();
  f.scissor_table = 0x80'0000'2006ull;
  CHECK(refused(bxs, f));
  f = fragment();
  f.occlusion_results = 0x1008;
  CHECK(refused(bxs, f));
  f = fragment();
  f.background.pixel_program = 0x1238;
  CHECK(refused(bxs, f));
  f = fragment();
  f.background.shared_bytes = 512 * 64;   // usc_sharedsize 9 bits
  CHECK(refused(bxs, f));
  f.background.shared_bytes = 511 * 64;   // the largest
  CHECK(write_fragment_stream(bxs, f, out) == GpuStatus::Ok);
  f = fragment();
  f.end_of_tile.data_bytes = 31 * 16 + 1;   // const_size 5 bits: one byte past the largest
  CHECK(refused(bxs, f));
  f = fragment();
  f.end_of_tile.data = 0x1'0000'0000ull;  // EVENT_PIXEL_PDS_DATA holds a 32-bit offset
  CHECK(refused(bxs, f));
  f = fragment();
  f.end_of_tile.data_bytes = 32 * 16;     // const_size 5 bits
  CHECK(refused(bxs, f));
  CHECK(refused(RenderCore{nullptr, kBxs}, fragment()));
  // A BRN47217 core cannot send FRAG through this kernel interface.
  PvrRogueDeviceInfo brn47217;
  brn47217.set(Quirk::Brn47217);
  CHECK(refused(RenderCore{&brn47217, kBxs}, fragment()));
}

void test_allocation_failures() {
  PvrRogueDeviceInfo quirk;
  quirk.set(Quirk::Brn49927);
  RenderCore core{&quirk, kGx6250};
  for (int kind = 0; kind < 2; ++kind) {
    bool all = true;
    uint32_t n = 0;
    for (;; ++n) {
      ByteBuffer out(g_arena);
      g_arena.fail_after(n);
      const GpuStatus status = kind == 0 ? write_geometry_stream(core, geometry(), out) : write_fragment_stream(core, fragment(), out);
      g_arena.clear_failures();
      if (status == GpuStatus::Ok) break;
      all = all && status == GpuStatus::NoMemory && out.size() == 0;
      if (n > 64) break;
    }
    CHECK(all && n <= 64 && n > 0);
  }
}

}  // namespace

int main() {
  test_user_quirks();
  test_geometry();
  test_pbe_words();
  test_fragment();
  test_allocation_failures();
  if (g_failed) {
    printf("PvrRogueRenderStateTest: %d of %d checks failed\n", g_failed, g_checks);
    return 1;
  }
  printf("PvrRogueRenderStateTest: all %d checks passed\n", g_checks);
  return 0;
}
