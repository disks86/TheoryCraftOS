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

#include "Hardware/GraphicsProcessingUnit/AMD/Soc21/AmdGfx11Draw.hpp"

namespace hardware {

namespace {

constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
constexpr uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
constexpr uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }
constexpr uint32_t f32(float v) { return __builtin_bit_cast(uint32_t, v); }
constexpr uint32_t kMaxDimension = 16384;
constexpr uint32_t kPitchPixels = 64;   // 256 bytes of 32-bit pixels: the linear pitch alignment of graphics 10.3 to 11 (ac_descriptors.c)

uint32_t pitch_of(uint32_t width) { return static_cast<uint32_t>(align_up(width, kPitchPixels)); }

}  // namespace

bool Gfx11DrawLayout::compute(const Gfx11DrawRequest& r) {
  *this = Gfx11DrawLayout{};
  if (r.vertex_code.empty() || r.pixel_code.empty() || r.vertex_info.fragment || !r.pixel_info.fragment) [[unlikely]] return false;
  if (r.width == 0 || r.height == 0 || r.width > kMaxDimension || r.height > kMaxDimension) [[unlikely]] return false;
  if (r.target_count == 0 || r.target_count > kGfx11MaxTargets || r.pixel_info.color_outputs < r.target_count) [[unlikely]] return false;
  if (r.vertex_count == 0 || r.vertex_count % 3 != 0 || r.vertex_stride == 0 || r.vertex_stride % 16 != 0) [[unlikely]] return false;
  if (r.vertex_info.param_exports > rdna3::abi::kMaxParams || r.pixel_info.ps_inputs > rdna3::abi::kMaxParams) [[unlikely]] return false;
  for (uint32_t i = 0; i < rdna3::abi::kMaxAttributes; ++i)
    if ((r.vertex_info.attributes_used >> i & 1) && 16u * (i + 1) > r.vertex_stride) [[unlikely]] return false;
  if (uint64_t{r.vertex_count} * r.vertex_stride > r.vertices.size()) [[unlikely]] return false;
  for (uint32_t k = 0; k < r.pixel_info.ps_inputs; ++k)
    if (r.ps_param[k] >= r.vertex_info.param_exports) [[unlikely]] return false;
  if (r.scissor_width == 0 || r.scissor_height == 0 || r.scissor_x > r.width || r.scissor_width > r.width - r.scissor_x || r.scissor_y > r.height ||
      r.scissor_height > r.height - r.scissor_y) [[unlikely]]
    return false;
  const uint64_t pixels = uint64_t{r.width} * r.height;
  for (uint32_t n = 0; n < r.target_count; ++n)
    if (r.targets[n].size() < pixels) [[unlikely]] return false;

  uint64_t at = 0;
  auto take = [&](uint64_t bytes) {
    const uint64_t start = at;
    at = align_up(at + (bytes ? bytes : 4), kAlignment);
    return start;
  };
  vertex_code = take(r.vertex_code.size() * 4);
  pixel_code = take(r.pixel_code.size() * 4);
  constants = take(r.constants.size() * 4);
  table = take(rdna3::abi::kTableBytes);
  fence = take(16);
  vertices = take(uint64_t{r.vertex_count} * r.vertex_stride);
  target_pitch = pitch_of(r.width);
  // (in place: the rows already have the engine's pitch, and the address its alignment)
  for (uint32_t n = 0; n < r.target_count; ++n) {
    target_in_place[n] = r.target_address[n] != 0;
    if (target_in_place[n] && (target_pitch != r.width || r.target_address[n] % kAlignment != 0)) [[unlikely]] return false;
    targets[n] = target_in_place[n] ? 0 : take(uint64_t{target_pitch} * r.height * 4);
  }
  for (uint32_t i = 0; i < rdna3::abi::kMaxSamplers; ++i) {
    const Gfx11Texture& t = r.textures[i];
    const bool used = r.pixel_info.samplers_used >> i & 1;
    if (!used) continue;
    if (t.width == 0 || t.height == 0 || t.width > kMaxDimension || t.height > kMaxDimension || t.pixels.size() < uint64_t{t.width} * t.height) [[unlikely]]
      return false;
    texture_pitch[i] = pitch_of(t.width);
    texture_in_place[i] = t.address != 0;
    if (texture_in_place[i] && (texture_pitch[i] != t.width || t.address % kAlignment != 0)) [[unlikely]] return false;
    textures[i] = texture_in_place[i] ? 0 : take(uint64_t{texture_pitch[i]} * t.height * 4);
  }
  attr_ring = align_up(at, 0x10000);
  bytes = attr_ring + kAttrRingPerSe * kShaderEngines;
  return true;
}

namespace gfx11 {

uint64_t target_address(const Gfx11DrawRequest& r, const Gfx11DrawLayout& layout, uint64_t base, uint32_t n) {
  return layout.target_in_place[n] ? r.target_address[n] : base + layout.targets[n];
}

uint64_t texture_address(const Gfx11DrawRequest& r, const Gfx11DrawLayout& layout, uint64_t base, uint32_t i) {
  return layout.texture_in_place[i] ? r.textures[i].address : base + layout.textures[i];
}

void build_descriptor_table(const Gfx11DrawRequest& r, const Gfx11DrawLayout& layout, uint64_t base, ArrayView<uint32_t> table) {
  table.fill(0);
  // The vertex inputs: one structured buffer each, the record's 16 bytes from 16 * i, R32G32B32A32_FLOAT (SQ_BUF_RSRC_WORD*).
  constexpr uint32_t kDstSelXyzw = 4u | 5u << 3 | 6u << 6 | 7u << 9;
  for (uint32_t i = 0; i < rdna3::abi::kMaxAttributes; ++i) {
    if (!(r.vertex_info.attributes_used >> i & 1)) continue;
    const uint64_t address = base + layout.vertices + 16u * i;
    const uint32_t at = i * rdna3::abi::kVertexBufferBytes / 4;
    table[at] = lo32(address);
    table[at + 1] = (hi32(address) & 0xFFFFu) | r.vertex_stride << 16;
    table[at + 2] = r.vertex_count;
    table[at + 3] = kDstSelXyzw | 63u << 12;   // FORMAT 32_32_32_32_FLOAT, OOB_SELECT structured with offset, TYPE buffer
  }
  // The textures: 2D, linear, 8_8_8_8_UNORM with the pitch in DEPTH (graphics 10.3+, a custom linear pitch), one level (SQ_IMG_RSRC_WORD*),
  // and their samplers (SQ_IMG_SAMP_WORD*). Bytes B, G, R, A in memory are read with red and blue swapped (DST_SEL Z, Y, X, W: radeonsi's
  // swizzle for B8G8R8A8).
  constexpr uint32_t kDstSelZyxw = 6u | 5u << 3 | 4u << 6 | 7u << 9;
  for (uint32_t i = 0; i < rdna3::abi::kMaxSamplers; ++i) {
    if (!(r.pixel_info.samplers_used >> i & 1)) continue;
    const Gfx11Texture& t = r.textures[i];
    const uint64_t address = texture_address(r, layout, base, i);
    const uint32_t w = t.width - 1, h = t.height - 1, pitch = layout.texture_pitch[i] - 1;
    const uint32_t at = (rdna3::abi::kImageOffset + i * rdna3::abi::kImageBytes) / 4;
    table[at] = lo32(address >> 8);
    table[at + 1] = (static_cast<uint32_t>(address >> 40) & 0xFFu) | 42u << 20 | (w & 3u) << 30;   // FORMAT 8_8_8_8_UNORM, WIDTH_LO
    table[at + 2] = (w >> 2) | h << 14;                                                            // WIDTH_HI, HEIGHT
    table[at + 3] = (t.rgba ? kDstSelXyzw : kDstSelZyxw) | 9u << 28;                               // SW_MODE linear, TYPE 2D
    table[at + 4] = (pitch & 0x1FFFu) | (pitch >> 13 & 1u) << 13;                                  // DEPTH: the pitch - 1, PITCH_MSB
    const uint32_t s = (rdna3::abi::kSamplerOffset + i * rdna3::abi::kSamplerBytes) / 4;
    table[s] = (t.wrap_u & 7u) | (t.wrap_v & 7u) << 3 | 2u << 6;                                   // CLAMP_X, _Y; Z clamped
    table[s + 1] = 0;                                                                               // MIN_LOD, MAX_LOD 0: the one level
    const uint32_t filter = t.linear ? 1u : 0u;                                                     // SQ_TEX_XY_FILTER_POINT 0, BILINEAR 1
    table[s + 2] = filter << 20 | filter << 22;                                                     // XY_MAG_FILTER, XY_MIN_FILTER; no mip filter
    table[s + 3] = static_cast<uint32_t>(t.border & 3u) << 30;                                      // BORDER_COLOR_TYPE
  }
}

namespace {

constexpr uint32_t kOpSetContextReg = 0x69, kOpSetShReg = 0x76, kOpSetUconfigReg = 0x79, kOpNumInstances = 0x2F, kOpDrawIndexAuto = 0x2D;
constexpr uint32_t packet3(uint32_t op, uint32_t count) { return 3u << 30 | (op & 0xFF) << 8 | (count & 0x3FFF) << 16; }

class Stream {
 public:
  explicit Stream(ArrayView<uint32_t> out) : out_(out) {}
  bool ok() const { return ok_; }
  uint32_t size() const { return at_; }
  void put(uint32_t v) {
    if (at_ >= out_.size()) [[unlikely]] {
      ok_ = false;
      return;
    }
    out_[at_++] = v;
  }
  void ctx(uint32_t reg, uint32_t value) { packet(kOpSetContextReg, reg - 0x28000u, value); }
  void sh(uint32_t reg, uint32_t value) { packet(kOpSetShReg, reg - 0xB000u, value); }
  void uconfig(uint32_t reg, uint32_t value) { packet(kOpSetUconfigReg, reg - 0x30000u, value); }

 private:
  void packet(uint32_t op, uint32_t offset_bytes, uint32_t value) {
    put(packet3(op, 1));
    put(offset_bytes >> 2);
    put(value);
  }
  ArrayView<uint32_t> out_;
  uint32_t at_ = 0;
  bool ok_ = true;
};

// SPI_SHADER_PGM_RSRC1_*: the VGPRs in granules of 8 (wave32) less one, FLOAT_MODE 0xC0 (denormals of 16 and 64 bit floats kept, 32 bit
// flushed: the graphics default), DX10_CLAMP, MEM_ORDERED.
uint32_t rsrc1(uint32_t vgprs) {
  const uint32_t granules = (vgprs < 8 ? 8 : vgprs) + 7;
  return (granules / 8 - 1) | 0xC0u << 12 | 1u << 21 | 1u << 25;
}

}  // namespace

uint32_t sx_blend_opt(const Gfx11Blend& b) {
  // SX_BLEND_OPT per CB_BLENDn factor (zero, one, src colour, 1 - src colour, src alpha, 1 - src alpha, then the factors of the destination:
  // preserve none, ignore none), for the colour and for the alpha (si_translate_blend_opt_factor)
  constexpr uint8_t kColor[11] = {0, 1, 2, 3, 4, 5, 7, 7, 7, 7, 6};
  constexpr uint8_t kAlpha[11] = {0, 1, 4, 5, 4, 5, 7, 7, 7, 7, 1};
  // SX_OPT_COMB_FCN per CombFunc (dst + src, src - dst, min, max, dst - src: si_translate_blend_opt_function)
  constexpr uint8_t kComb[5] = {1, 2, 3, 4, 5};
  auto pick = [](const uint8_t* table, uint8_t f) -> uint32_t { return f < 11 ? table[f] : 7u; };
  // (a source factor that reads the destination - dst colour or alpha, or the saturated alpha, which radeonsi counts for the alpha too -
  // leaves nothing of the destination to skip)
  auto uses_dest = [](uint8_t f) { return (f >= 6 && f <= 10); };
  uint32_t src_c = pick(kColor, b.color_src), dst_c = pick(kColor, b.color_dst), src_a = pick(kAlpha, b.alpha_src), dst_a = pick(kAlpha, b.alpha_dst);
  if (uses_dest(b.color_src)) dst_c = 7;
  if (uses_dest(b.alpha_src)) dst_a = 7;
  if (b.color_src == 10 && (b.color_dst == 0 || b.color_dst == 4 || b.color_dst == 10)) dst_c = 6;   // (PRESERVE_NONE_IGNORE_A0)
  const uint32_t comb_c = b.color_op < 5 ? kComb[b.color_op] : 6u, comb_a = b.alpha_op < 5 ? kComb[b.alpha_op] : 6u;
  return src_c | dst_c << 4 | comb_c << 8 | src_a << 16 | dst_a << 20 | comb_a << 24;
}

uint32_t build_draw_stream(const Gfx11DrawRequest& r, const Gfx11DrawLayout& layout, uint64_t base, ArrayView<uint32_t> out) {
  Stream s(out);
  const uint64_t vs = base + layout.vertex_code, ps = base + layout.pixel_code, constants = base + layout.constants, table = base + layout.table;
  const uint64_t ring = base + layout.attr_ring;

  // The preamble (gfx10_init_graphics_preamble_state and radeonsi's graphics 11 additions), as the triangle self-test has it.
  s.sh(0xB01C, 0xFFFFu | 0x3Fu << 16 | 1u << 22);   // SPI_SHADER_PGM_RSRC3_PS: CU_EN, WAVE_LIMIT, LDS_GROUP_SIZE 1
  s.sh(0xB324, static_cast<uint32_t>(vs >> 40));    // SPI_SHADER_PGM_HI_ES
  s.ctx(0x28030, 0);                                 // PA_SC_SCREEN_SCISSOR_TL
  s.ctx(0x28034, 0x40004000u);                       // PA_SC_SCREEN_SCISSOR_BR
  s.ctx(0x28240, 0x80000000u);                       // PA_SC_GENERIC_SCISSOR_TL: WINDOW_OFFSET_DISABLE
  s.ctx(0x28244, 0x40004000u);                       // PA_SC_GENERIC_SCISSOR_BR
  s.ctx(0x28750, 0xFF);                              // SX_PS_DOWNCONVERT_CONTROL
  s.ctx(0x28830, 1);                                 // PA_SU_SMALL_PRIM_FILTER_CNTL: SMALL_PRIM_FILTER_ENABLE
  s.ctx(0x28AAC, 1);                                 // VGT_ESGS_RING_ITEMSIZE
  s.ctx(0x28C50, 16);                                // PA_SC_NGG_MODE_CNTL: MAX_DEALLOCS_IN_WAVE
  s.ctx(0x28C54, 0);                                 // PA_SC_BINNER_CNTL_2
  s.ctx(0x28708, 1);                                 // SPI_SHADER_IDX_FORMAT: 1COMP
  s.ctx(0x286E0, 0);                                 // SPI_BARYC_CNTL
  s.ctx(0x28004, 1u << 2);                           // DB_COUNT_CONTROL: DISABLE_CONSERVATIVE_ZPASS_COUNTS
  s.uconfig(0x30924, 0);                             // GE_MIN_VTX_INDX
  s.uconfig(0x30964, 0xFFFFFFFFu);                   // GE_MAX_VTX_INDX
  s.uconfig(0x30928, 0);                             // GE_INDX_OFFSET
  s.uconfig(0x3092C, 1u << 2);                       // GE_MULTI_PRIM_IB_RESET_EN: DISABLE_FOR_AUTO_INDEX
  s.uconfig(0x30968, 0);                             // VGT_INSTANCE_BASE_ID
  s.uconfig(0x3097C, 0);                             // GE_STEREO_CNTL
  s.uconfig(0x30988, 0);                             // GE_USER_VGPR_EN
  // The attribute ring (ac_emit_cp_gfx11_ge_rings): the vertex shader stores its parameters there, the pixel shader's parameter loads read them.
  s.uconfig(0x31110, 0x12355123u);                   // SPI_GS_THROTTLE_CNTL1
  s.uconfig(0x31114, 0x1544Du);                      // SPI_GS_THROTTLE_CNTL2
  s.uconfig(0x31118, static_cast<uint32_t>(ring >> 16));                                                       // SPI_ATTRIBUTE_RING_BASE
  s.uconfig(0x3111C, (static_cast<uint32_t>(Gfx11DrawLayout::kAttrRingPerSe >> 16) - 1) | 1u << 16 | 1u << 17);   // SIZE, BIG_PAGE, L1_POLICY 1

  // The vertex shader, an NGG passthrough primitive shader (gfx10_shader_ngg), and its user SGPRs (Rdna3Compiler.hpp's ABI).
  const uint32_t params = r.vertex_info.param_exports;
  s.sh(0xB320, static_cast<uint32_t>(vs >> 8));     // SPI_SHADER_PGM_LO_ES
  s.sh(0xB228, rsrc1(r.vertex_info.vgprs));          // SPI_SHADER_PGM_RSRC1_GS
  s.sh(0xB22C, rdna3::abi::kVsUserSgprs << 1);       // SPI_SHADER_PGM_RSRC2_GS: USER_SGPR, the vertex index only
  s.sh(0xB230, lo32(constants));                     // SPI_SHADER_USER_DATA_GS_0 .. 5: the constants, the table, the attribute ring
  s.sh(0xB234, hi32(constants));
  s.sh(0xB238, lo32(table));
  s.sh(0xB23C, hi32(table));
  s.sh(0xB240, lo32(ring));
  s.sh(0xB244, hi32(ring));
  s.sh(0xB21C, 0xFFFFu | 0x3Fu << 16);               // SPI_SHADER_PGM_RSRC3_GS: CU_EN, WAVE_LIMIT
  s.sh(0xB204, 1u);                                  // SPI_SHADER_PGM_RSRC4_GS: CU_EN, no late alloc
  s.ctx(0x287FC, 128);                               // GE_MAX_OUTPUT_PER_SUBGROUP
  s.ctx(0x28B4C, 1);                                 // GE_NGG_SUBGRP_CNTL: PRIM_AMP_FACTOR 1
  s.ctx(0x28A84, 0);                                 // VGT_PRIMITIVEID_EN
  s.ctx(0x28B38, 1);                                 // VGT_GS_MAX_VERT_OUT
  s.ctx(0x28B90, 0);                                 // VGT_GS_INSTANCE_CNT
  s.ctx(0x286C4, ((params ? params : 1) - 1) << 1 | (params == 0 ? 1u << 7 : 0u));   // SPI_VS_OUT_CONFIG: VS_EXPORT_COUNT, NO_PC_EXPORT
  s.ctx(0x2870C, 4);                                 // SPI_SHADER_POS_FORMAT: POS0 4COMP
  s.ctx(0x28818, 0x43F);                             // PA_CL_VTE_CNTL: X/Y/Z scale and offset, W0 format
  s.ctx(0x2881C, 3u << 29);                          // PA_CL_VS_OUT_CNTL: bypass the VRS rate combiners
  s.ctx(0x28B54, 2u << 3 | 1u << 13 | 2u << 15 | 1u << 22 | 1u << 25 | 1u << 26);   // VGT_SHADER_STAGES_EN: ES real, PRIMGEN, wave32, passthrough
  s.ctx(0x28838, 30u << 2);                          // PA_CL_NGG_CNTL: VERTEX_REUSE_DEPTH 30
  s.uconfig(0x3096C, 128u | 128u << 9 | 252u << 21); // GE_CNTL
  s.uconfig(0x30980, 0x3FFu << 1);                   // GE_PC_ALLOC
  s.uconfig(0x30998, 2);                             // VGT_GS_OUT_PRIM_TYPE: TRISTRIP (triangles)
  s.uconfig(0x30908, 4);                             // VGT_PRIMITIVE_TYPE: DI_PT_TRILIST

  // The pixel shader: the constants and the table in s[0:3]; each input slot reads its vertex shader parameter.
  s.sh(0xB020, static_cast<uint32_t>(ps >> 8));     // SPI_SHADER_PGM_LO_PS
  s.sh(0xB024, static_cast<uint32_t>(ps >> 40));    // SPI_SHADER_PGM_HI_PS
  s.sh(0xB028, rsrc1(r.pixel_info.vgprs));           // SPI_SHADER_PGM_RSRC1_PS
  s.sh(0xB02C, rdna3::abi::kPsUserSgprs << 1);       // SPI_SHADER_PGM_RSRC2_PS: USER_SGPR (the primitive mask follows them)
  s.sh(0xB030, lo32(constants));                     // SPI_SHADER_USER_DATA_PS_0 .. 3
  s.sh(0xB034, hi32(constants));
  s.sh(0xB038, lo32(table));
  s.sh(0xB03C, hi32(table));
  s.sh(0xB004, 0xFFFFu);                             // SPI_SHADER_PGM_RSRC4_PS: CU_EN
  const uint32_t colors = r.pixel_info.color_outputs;
  // (the compiled pixel shader exports its colours as FP16_ABGR, the format RB+ wants for an 8-bit target; the SX converts them to
  // 8_8_8_8 on the way, with the blend optimisation's epsilon of half an 8-bit step: ac_set_sx_downconvert)
  uint32_t col_format = 0, shader_mask = 0, target_mask = 0, downconvert = 0, epsilon = 0;
  for (uint32_t n = 0; n < colors && n < kGfx11MaxTargets; ++n) {
    col_format |= 4u << (4 * n);                     // SPI_SHADER_FP16_ABGR
    shader_mask |= 0xFu << (4 * n);
    downconvert |= 5u << (4 * n);                    // SX_RT_EXPORT_8_8_8_8
    epsilon |= 6u << (4 * n);                        // 8BIT_FORMAT_0_5
  }
  for (uint32_t n = 0; n < r.target_count; ++n) target_mask |= static_cast<uint32_t>(r.blend.write_mask & 0xF) << (4 * n);
  s.ctx(0x28710, 0);                                 // SPI_SHADER_Z_FORMAT: none
  s.ctx(0x28714, col_format);                        // SPI_SHADER_COL_FORMAT
  const uint32_t input_enable = r.pixel_info.ps_input_enable ? r.pixel_info.ps_input_enable : rdna3::abi::kPsInputEnablePerspCenter;
  s.ctx(0x286CC, input_enable);                      // SPI_PS_INPUT_ENA
  s.ctx(0x286D0, input_enable);                      // SPI_PS_INPUT_ADDR
  s.ctx(0x286D8, r.pixel_info.ps_inputs | 1u << 15); // SPI_PS_IN_CONTROL: NUM_INTERP, PS_W32_EN
  for (uint32_t k = 0; k < r.pixel_info.ps_inputs; ++k) s.ctx(0x28644 + 4 * k, r.ps_param[k]);   // SPI_PS_INPUT_CNTL_k: OFFSET
  s.ctx(0x2880C, 1u << 4 | (r.pixel_info.kills ? 1u << 6 : 0u));   // DB_SHADER_CONTROL: EARLY_Z_THEN_LATE_Z, KILL_ENABLE
  s.ctx(0x2823C, shader_mask);                       // CB_SHADER_MASK
  s.ctx(0x28754, downconvert);                       // SX_PS_DOWNCONVERT
  s.ctx(0x28758, epsilon);                           // SX_BLEND_OPT_EPSILON
  // The SX's blend optimisations (RB+), as radeonsi sets them: SX_BLEND_OPT_CONTROL's two disable bits of a target mean BLEND_BYPASS (the
  // CB then stores the source unblended: what a value of 0x33333333 did on the Framework Desktop), so they are set only for the channels a
  // target does not write (ac_set_sx_blend_opt). SX_MRTn_BLEND_OPT describes the blend state: blending off (OPT_COMB_BLEND_DISABLED), or
  // its factors and functions (sx_blend_opt). OPT_COMB_NONE there blended the colour but gave the alpha the colour's factors.
  uint32_t opt_control = 0;
  for (uint32_t n = 0; n < kGfx11MaxTargets; ++n) {
    const bool used = n < r.target_count;
    opt_control |= ((used && (r.blend.write_mask & 7u)) ? 0u : 1u) << (4 * n);
    opt_control |= ((used && (r.blend.write_mask & 8u)) ? 0u : 2u) << (4 * n);
    s.ctx(0x28760 + 4 * n, r.blend.enable && used ? sx_blend_opt(r.blend) : 6u | 6u << 24);   // SX_MRTn_BLEND_OPT
  }
  s.ctx(0x2875C, opt_control);                       // SX_BLEND_OPT_CONTROL

  // The colour targets: linear 8_8_8_8 UNORM with the pitch in MIP0_WIDTH (graphics 10.3+), one blend state for all; bytes R, G, B, A in
  // memory are SWAP_STD, B, G, R, A SWAP_ALT (ac_translate_colorswap of B8G8R8A8).
  const Gfx11Blend& b = r.blend;
  const uint32_t blend = b.enable ? (b.color_src & 31u) | (b.color_op & 7u) << 5 | (b.color_dst & 31u) << 8 | (b.alpha_src & 31u) << 16 |
                                        (b.alpha_op & 7u) << 21 | (b.alpha_dst & 31u) << 24 | 1u << 29 | 1u << 30
                                  : 0u;
  for (uint32_t n = 0; n < kGfx11MaxTargets; ++n) {
    const uint32_t cb = 0x3Cu * n;
    if (n >= r.target_count) {
      s.ctx(0x28C70 + cb, 0);                        // CB_COLORn_INFO: COLOR_INVALID
      continue;
    }
    const uint64_t target = target_address(r, layout, base, n);
    s.ctx(0x28C60 + cb, static_cast<uint32_t>(target >> 8));        // CB_COLORn_BASE
    s.ctx(0x28E40 + 4 * n, static_cast<uint32_t>(target >> 40));    // CB_COLORn_BASE_EXT
    s.ctx(0x28C6C + cb, 0);                                         // CB_COLORn_VIEW
    const uint32_t swap = r.target_rgba[n] ? 0u : 1u;
    s.ctx(0x28C70 + cb, 10u | swap << 11 | 1u << 15 | 1u << 17);    // CB_COLORn_INFO: COLOR_8_8_8_8, UNORM, COMP_SWAP, BLEND_CLAMP, SIMPLE_FLOAT
    s.ctx(0x28C74 + cb, 0);                                         // CB_COLORn_ATTRIB
    s.ctx(0x28C78 + cb, 0);                                         // CB_COLORn_FDCC_CONTROL: no DCC
    s.ctx(0x28C94 + cb, 0);                                         // CB_COLORn_DCC_BASE
    // CB_COLORn_ATTRIB2: MIP0_HEIGHT in bits 0-13, MIP0_WIDTH (here the pitch) in 14-27 (sid.h). The other way round, every target that was
    // not square came out as a picture of its height by its width (seen on the Framework Desktop: a 128 x 64 target drawn 64 wide, two
    // rows of it in each row of the image).
    s.ctx(0x28EC0 + 4 * n, (r.height - 1) | (layout.target_pitch - 1) << 14);
    s.ctx(0x28EE0 + 4 * n, 1u << 24);                               // CB_COLORn_ATTRIB3: RESOURCE_TYPE 2D
    s.ctx(0x28780 + 4 * n, blend);                                  // CB_BLENDn_CONTROL
  }
  s.ctx(0x28040, 0);                                 // DB_Z_INFO: Z_INVALID
  s.ctx(0x28044, 0);                                 // DB_STENCIL_INFO: STENCIL_INVALID
  s.ctx(0x28800, 0);                                 // DB_DEPTH_CONTROL
  s.ctx(0x28000, 1u << 16);                          // DB_RENDER_CONTROL: OREO_MODE O_THEN_B
  s.ctx(0x28238, target_mask);                       // CB_TARGET_MASK
  s.ctx(0x28808, 1u << 4 | 0xCCu << 16);             // CB_COLOR_CONTROL: MODE NORMAL, ROP3 COPY

  // The rasteriser: the scissor (the window scissor), the viewport and its scissor, culling, clip space as IGraphicsDevice has it
  // (+Y down the screen, depth 0 to 1: DX_CLIP_SPACE_DEF).
  s.ctx(0x28204, 0x80000000u | r.scissor_x | r.scissor_y << 16);   // PA_SC_WINDOW_SCISSOR_TL: WINDOW_OFFSET_DISABLE
  s.ctx(0x28208, (r.scissor_x + r.scissor_width) | (r.scissor_y + r.scissor_height) << 16);
  s.ctx(0x28250, 0x80000000u);                       // PA_SC_VPORT_SCISSOR_0_TL
  s.ctx(0x28254, r.width | r.height << 16);          // PA_SC_VPORT_SCISSOR_0_BR: the target
  const float half_w = r.viewport_width / 2, half_h = r.viewport_height / 2;
  s.ctx(0x2843C, f32(half_w));                       // PA_CL_VPORT_XSCALE
  s.ctx(0x28440, f32(r.viewport_x + half_w));        // XOFFSET
  s.ctx(0x28444, f32(half_h));                       // YSCALE
  s.ctx(0x28448, f32(r.viewport_y + half_h));        // YOFFSET
  s.ctx(0x2844C, f32(r.max_depth - r.min_depth));    // ZSCALE
  s.ctx(0x28450, f32(r.min_depth));                  // ZOFFSET
  const float zmin = r.min_depth < r.max_depth ? r.min_depth : r.max_depth, zmax = r.min_depth < r.max_depth ? r.max_depth : r.min_depth;
  s.ctx(0x282D0, f32(zmin));                         // PA_SC_VPORT_ZMIN_0
  s.ctx(0x282D4, f32(zmax));                         // PA_SC_VPORT_ZMAX_0
  s.ctx(0x28810, 1u << 19 | 1u << 24);               // PA_CL_CLIP_CNTL: DX_CLIP_SPACE_DEF, DX_LINEAR_ATTR_CLIP_ENA
  // The guard band (si_emit_guardband): a triangle is clipped only where it leaves what the rasteriser's coordinates can hold, and the
  // scissors cut the rest. Clipping at the viewport's edges (a guard band of 1.0) lost parts of big triangles on the Framework Desktop: a
  // triangle over 128 x 64 pixels from (-1, -1) to (3, 3) came out without its middle. The range is half of what the 16.8 fixed-point
  // coordinates hold either way of the hardware screen offset (0 here), kept a step inside Mesa's 32767 since the offset is not centred.
  // Discarding stays at the viewport's edges (1.0, as Mesa has it for triangles).
  constexpr float kMaxRange = 16383.0f;
  auto guard_band = [&](float half, float centre) {
    const float scale = half < 0 ? -half : half;   // (a flipped viewport: the same band)
    if (!(scale > 0.0f)) [[unlikely]] return 1.0f;
    const float low = (-kMaxRange - centre) / scale, high = (kMaxRange - centre) / scale;
    const float band = -low < high ? -low : high;
    return band > 1.0f ? band : 1.0f;
  };
  s.ctx(0x28BE8, f32(guard_band(half_h, r.viewport_y + half_h)));   // PA_CL_GB_VERT_CLIP_ADJ
  s.ctx(0x28BEC, f32(1.0f));                                         // PA_CL_GB_VERT_DISC_ADJ
  s.ctx(0x28BF0, f32(guard_band(half_w, r.viewport_x + half_w)));   // PA_CL_GB_HORZ_CLIP_ADJ
  s.ctx(0x28BF4, f32(1.0f));                                         // PA_CL_GB_HORZ_DISC_ADJ
  const uint32_t cull = (r.cull == 1 ? 1u : 0u) | (r.cull == 2 ? 2u : 0u);
  s.ctx(0x28814, cull | (r.front_clockwise ? 1u << 2 : 0u));      // PA_SU_SC_MODE_CNTL: CULL_FRONT, CULL_BACK, FACE (clockwise front)
  s.ctx(0x28A48, 1u << 1 | 1u << 5);                 // PA_SC_MODE_CNTL_0: VPORT_SCISSOR_ENABLE, ALTERNATE_RBS_PER_TILE
  s.ctx(0x28804, 1u << 16 | 1u << 17 | 1u << 20);   // DB_EQAA
  s.ctx(0x28BE0, 0);                                 // PA_SC_AA_CONFIG
  s.ctx(0x28BE4, 0x2D);                              // PA_SU_VTX_CNTL: PIX_CENTER, ROUND_TO_EVEN, 16.8 fixed point
  s.ctx(0x28234, 0);                                 // PA_SU_HARDWARE_SCREEN_OFFSET

  // The draw: the vertices in order, one instance.
  s.put(packet3(kOpNumInstances, 0));
  s.put(1);
  s.put(packet3(kOpDrawIndexAuto, 1));
  s.put(r.vertex_count);
  s.put(2);                                          // VGT_DRAW_INITIATOR: SOURCE_SELECT auto index
  return s.ok() ? s.size() : 0;
}

}  // namespace gfx11
}  // namespace hardware
