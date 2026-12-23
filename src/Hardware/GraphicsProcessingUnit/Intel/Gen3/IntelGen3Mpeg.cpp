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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Mpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gen2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Program.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3State3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Texture.hpp"

namespace hardware::intel_gen3 {

namespace {

using intel_mem::IntelMemCommandWriter;

constexpr uint32_t kStateSampler = 0, kStateProgram = kStateSampler + kMpegSamplerBlockDwords;
constexpr uint32_t kStateConstants = kStateProgram + kMpegProgramBlockDwords;
constexpr uint32_t kStateStatic = kStateConstants + kMpegConstantBlockDwords, kStateMap = kStateStatic + kMpegStaticBlockDwords;
static_assert(kStateMap + kMpegMapBlockDwords == kMpegStateDwords, "the blocks fill the state memory");

constexpr uint32_t kRetain = 1u << 15;   // 4.1: map state and program packets kept for the macroblock commands

constexpr uint32_t header(uint32_t opcode) { return (3u << 29) | (opcode << 19); }   // 5: the 10-bit 3DMPEG opcode in bits 28:19

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }

bool picture_type_ok(MpegPictureType t) { return t == MpegPictureType::I || t == MpegPictureType::P || t == MpegPictureType::B; }
bool structure_ok(MpegStructure s) { return static_cast<uint8_t>(s) <= 2; }

uint32_t vector_word(const int16_t (&v)[2], bool halve_vertical) {
  const int16_t vertical = halve_vertical ? static_cast<int16_t>(v[1] >> 1) : v[1];   // arithmetic shift (5.3)
  return (uint32_t{static_cast<uint16_t>(vertical)} << 16) | static_cast<uint16_t>(v[0]);
}

// The vector dwords of a non-intra macroblock (0, 2 or 4) and whether the vertical components are halved (5.3).
uint32_t vector_count(const MpegPicture& p, const MpegMacroblock& mb, bool* halve) {
  *halve = false;
  if (mb.intra) return 0;
  if (p.structure == MpegStructure::Frame) {
    if (mb.motion_type == 2) return 2;   // frame prediction
    *halve = true;                       // field prediction or dual prime: the vectors address fields of the frame
    return 4;
  }
  return mb.motion_type == 2 ? 4 : 2;   // 16 x 8 prediction: two vector pairs
}

Status check_macroblock(const MpegPicture& p, const MpegMacroblock& mb) {
  if (mb.coded_block_pattern > 0x3f || mb.field_select > 0xf) [[unlikely]] return Status::BadArgument;
  if (mb.intra) {
    if (mb.coded_block_pattern != 0x3f) [[unlikely]] return Status::BadArgument;   // an intra macroblock codes all six blocks
    return Status::Ok;
  }
  if (p.type == MpegPictureType::I) [[unlikely]] return Status::BadArgument;
  if (mb.motion_type < 1 || mb.motion_type > 3) [[unlikely]] return Status::BadArgument;
  if (!mb.forward && !mb.backward) [[unlikely]] return Status::BadArgument;   // a P macroblock without vectors has a zero forward one
  if (p.type == MpegPictureType::P && mb.backward) [[unlikely]] return Status::BadArgument;
  if (mb.motion_type == 3 && (p.type != MpegPictureType::P || mb.backward)) [[unlikely]] return Status::BadArgument;   // dual prime
  return Status::Ok;
}

uint32_t macroblock_dwords(const MpegPicture& p, const MpegMacroblock& mb) {
  bool halve = false;
  return mb.intra ? 1 : 2 + vector_count(p, mb, &halve);
}

// MS2 to MS4 of one 8-bit plane (4.2 map table): linear, X walk, maximum LOD 0, no cube faces, depth 0.
void plane_map(uint64_t address, uint32_t width, uint32_t height, uint32_t pitch, uint32_t* words) {
  words[0] = static_cast<uint32_t>(address);
  words[1] = ((height - 1) << mesa::kMs3HeightShift) | ((width - 1) << mesa::kMs3WidthShift) | (1u << mesa::kMs3MapsurfFormatShift);
  words[2] = (pitch / 4 - 1) << 21;
}

bool emit_words(IntelMemCommandWriter& w, ArrayView<const uint32_t> words) { return w.emit(words); }

}  // namespace

Status mpeg_surface_layout(const Chip& chip, uint32_t width, uint32_t height, MpegSurfaceLayout* out) {
  if (!chip.has_mpeg_mc()) [[unlikely]] return Status::Unsupported;
  if (width == 0 || height == 0 || width % 16 != 0 || height % 16 != 0 || width > kMpegMaxWidth || height > kMpegMaxHeight) [[unlikely]]
    return Status::BadArgument;
  MpegSurfaceLayout l;
  l.width = width;
  l.height = height;
  l.luma_pitch = align_up(width, 1024);
  l.chroma_pitch = align_up(width / 2, 1024);
  l.u_offset = uint64_t{l.luma_pitch} * height;
  l.v_offset = l.u_offset + uint64_t{l.chroma_pitch} * (height / 2);
  l.bytes = l.v_offset + uint64_t{l.chroma_pitch} * (height / 2);
  *out = l;
  return Status::Ok;
}

uint32_t mpeg_correction_bytes(uint8_t cbp) { return kMpegBlockBytes * static_cast<uint32_t>(__builtin_popcount(cbp & 0x3fu)); }

Status mpeg_fixed_blocks(ArrayView<uint32_t> state) {
  if (state.size() < kStateStatic) [[unlikely]] return Status::BadArgument;
  // Sampler block: samplers 0 and 1 reading maps 0 and 1 (4.1 table).
  SamplerWords samplers[2];
  for (uint32_t unit = 0; unit < 2; ++unit) {
    SamplerDesc s;
    s.unit = unit;
    s.min = s.mag = TexFilter::Linear;
    s.mip = MipFilter::None;
    s.max_anisotropy = 1;   // SS2 bit 4 clear: the 2x ratio
    s.normalized = false;
    s.wrap_u = s.wrap_v = s.wrap_w = AddressMode::ClampEdge;
    const Status st = sampler_words(s, TextureFormat::I8, &samplers[unit]);
    if (st != Status::Ok) [[unlikely]] return st;
  }
  IntelMemCommandWriter sw{state.subview(kStateSampler, kMpegSamplerBlockDwords)};
  Status st = emit_sampler_state(sw, ArrayView<const SamplerWords>(samplers));
  if (st != Status::Ok || sw.count() != kMpegSamplerBlockDwords) [[unlikely]] return st != Status::Ok ? st : Status::Invalid;

  // Program block: the four retained programs of 4.1.
  const Reg oc{RegType::OC, 0}, r0{RegType::R, 0}, r1{RegType::R, 1}, c0{RegType::Const, 0};
  const Reg t[4] = {{RegType::T, 0}, {RegType::T, 1}, {RegType::T, 2}, {RegType::T, 3}};
  FragmentProgramBuilder p[4];
  p[0].set_constant(0, 0.5f, 0.5f, 0.5f, 0.5f);
  p[0].alu(AluOp::Mov, oc, kMaskAll, true, src(c0));
  for (uint32_t k = 0; k < 2; ++k) {   // programs 1 (forward: t0, t1, sampler 0) and 2 (backward: t2, t3, sampler 1)
    FragmentProgramBuilder& b = p[1 + k];
    b.declare_input(static_cast<uint8_t>(2 * k), kMaskXy);
    b.declare_input(static_cast<uint8_t>(2 * k + 1), kMaskXy);
    b.declare_sampler(static_cast<uint8_t>(k), SamplerType::Tex2D);
    b.tex(TexOp::Texld, r0, static_cast<uint8_t>(k), t[2 * k]);
    b.alu(AluOp::Mov, oc, kMaskAll, false, src(r0));
  }
  for (uint8_t i = 0; i < 4; ++i) p[3].declare_input(i, kMaskXy);
  p[3].declare_sampler(0, SamplerType::Tex2D);
  p[3].declare_sampler(1, SamplerType::Tex2D);
  p[3].set_constant(0, 0.5f, 0.5f, 0.5f, 0.5f);
  p[3].tex(TexOp::Texld, r0, 0, t[0]);
  p[3].tex(TexOp::Texld, r1, 1, t[2]);
  p[3].alu(AluOp::Add, r0, kMaskAll, false, src(r0), src(r1));
  p[3].alu(AluOp::Mul, oc, kMaskAll, true, src(r0), src(c0));
  IntelMemCommandWriter pw{state.subview(kStateProgram, kMpegProgramBlockDwords)};
  FragmentProgram constants_program;
  for (uint32_t i = 0; i < 4; ++i) {
    FragmentProgram fp;
    const char* message = nullptr;
    st = p[i].finish(&fp, &message);
    if (st != Status::Ok) [[unlikely]] return Status::Invalid;   // fixed programs: not reached
    const uint64_t at = pw.count();
    st = emit_fragment_program(pw, fp);
    if (st != Status::Ok) [[unlikely]] return st;
    pw.space()[at] |= kRetain;
    if (i == 0) constants_program = fp;
  }
  if (pw.count() != kMpegProgramBlockDwords) [[unlikely]] return Status::Invalid;
  // Constant block: c0 = (0.5, 0.5, 0.5, 0.5).
  IntelMemCommandWriter cw{state.subview(kStateConstants, kMpegConstantBlockDwords)};
  st = emit_fragment_constants(cw, constants_program);
  if (st != Status::Ok || cw.count() != kMpegConstantBlockDwords) [[unlikely]] return st != Status::Ok ? st : Status::Invalid;
  return Status::Ok;
}

Status emit_mpeg_destination_variables(IntelMemCommandWriter& w, uint32_t width_mbs, MpegPictureType type) {
  if (width_mbs == 0 || width_mbs > 0x7f || !picture_type_ok(type)) [[unlikely]] return Status::BadArgument;
  const uint32_t d1 = (uint32_t{xvmc::kMpegDecodeMc} << 30) | (1u << 16) /* abort on error */ | (1u << 12) /* top field first */ |
                      (uint32_t{xvmc::kMcSub1h} << 10) | (uint32_t{xvmc::kMcSub1v} << 8) | width_mbs;
  const uint32_t dwords[3] = {(3u << 29) | (xvmc::kOpc3dstateDestBufferVariablesMpeg << 16) | 1u, d1, uint32_t{static_cast<uint8_t>(type)} << 1};
  if (!w.room(3)) [[unlikely]] return Status::NoSpace;
  return emit_words(w, ArrayView<const uint32_t>(dwords)) ? Status::Ok : Status::NoSpace;
}

Status emit_mpeg_set_origin(IntelMemCommandWriter& w, uint32_t x, uint32_t y) {
  if (x > 0x7f || y > 0x7f) [[unlikely]] return Status::BadArgument;
  const uint32_t dwords[2] = {header(xvmc::kOpc3dmpegSetOrigin), (x << 8) | y};
  if (!w.room(2)) [[unlikely]] return Status::NoSpace;
  return emit_words(w, ArrayView<const uint32_t>(dwords)) ? Status::Ok : Status::NoSpace;
}

Status emit_mpeg_macroblock(IntelMemCommandWriter& w, const MpegPicture& p, const MpegMacroblock& mb) {
  if (!picture_type_ok(p.type) || !structure_ok(p.structure)) [[unlikely]] return Status::BadArgument;
  const Status checked = check_macroblock(p, mb);
  if (checked != Status::Ok) [[unlikely]] return checked;
  const bool dct_field = mb.dct_field && mb.coded_block_pattern != 0;   // 4.3: pattern 0 takes the frame DCT type
  if (mb.intra) {
    const uint32_t d = header(xvmc::kOpc3dmpegMacroblockIpicture) | (dct_field ? 1u << 5 : 0u);
    if (!w.room(1)) [[unlikely]] return Status::NoSpace;
    return w.emit(d) ? Status::Ok : Status::NoSpace;
  }
  bool halve = false;
  const uint32_t vectors = vector_count(p, mb, &halve);
  uint32_t dwords[6] = {header(xvmc::kOpc3dmpegMacroblock) | vectors,
                        (uint32_t{mb.coded_block_pattern} << 16) | (uint32_t{mb.field_select} << 12) | (uint32_t{mb.motion_type} << 8) |
                            (dct_field ? 1u << 5 : 0u) | (mb.backward ? 1u << 2 : 0u) | (mb.forward ? 1u << 1 : 0u)};
  // Vector order: forward, backward (then the second pair) (5.3).
  dwords[2] = vector_word(mb.mv[0][0], halve);
  dwords[3] = vector_word(mb.mv[0][1], halve);
  if (vectors == 4) {
    dwords[4] = vector_word(mb.mv[1][0], halve);
    dwords[5] = vector_word(mb.mv[1][1], halve);
  }
  if (!w.room(2 + vectors)) [[unlikely]] return Status::NoSpace;
  return emit_words(w, ArrayView<const uint32_t>(dwords, 2 + vectors)) ? Status::Ok : Status::NoSpace;
}

Status emit_mpeg_picture(const Chip& chip, IntelMemCommandWriter& w, const MpegPicture& p, ArrayView<const MpegMacroblock> mbs) {
  MpegSurfaceLayout l;
  const Status ls = mpeg_surface_layout(chip, p.width, p.height, &l);
  if (ls != Status::Ok) [[unlikely]] return ls;
  if (!picture_type_ok(p.type) || !structure_ok(p.structure)) [[unlikely]] return Status::BadArgument;
  const bool field = p.structure != MpegStructure::Frame;
  if (field && p.height % 32 != 0) [[unlikely]] return Status::BadArgument;
  const uint32_t mb_width = p.width / 16, mb_height = field ? p.height / 32 : p.height / 16;
  // Surfaces: inside the 29-bit map address field (and so the 32-bit buffer info field).
  const MpegSurface* refs[2] = {&p.target, &p.target};   // 4.2: an I picture's maps point at the destination itself
  if (p.type == MpegPictureType::P) refs[0] = refs[1] = &p.past;
  if (p.type == MpegPictureType::B) {
    refs[0] = &p.past;
    refs[1] = &p.future;
  }
  const MpegSurface* surfaces[3] = {&p.target, refs[0], refs[1]};
  for (const MpegSurface* s : surfaces)
    if (!address_fits(s->address, l.bytes, kMapAddressBits)) [[unlikely]] return Status::BadArgument;
  if (!address_fits(p.correction_address, kMpegCorrectionBufferBytes, kBufferInfoAddressBits)) [[unlikely]] return Status::BadArgument;
  if (p.state.size() < kMpegStateDwords || !address_fits(p.state_address, uint64_t{kMpegStateDwords} * 4, 32)) [[unlikely]]
    return Status::BadArgument;
  // Macroblocks: valid, consecutive in raster order from the first, inside the picture; correction data within the buffer.
  if (mbs.size() == 0) [[unlikely]] return Status::BadArgument;
  uint64_t correction = 0, batch = 3 + 8 + 5 + 2;   // immediate 1, the two load indirects, SET_ORIGIN
  uint32_t x = mbs[0].x, y = mbs[0].y;
  for (const MpegMacroblock& mb : mbs) {
    if (mb.x != x || mb.y != y || x >= mb_width || y >= mb_height) [[unlikely]] return Status::BadArgument;
    const Status c = check_macroblock(p, mb);
    if (c != Status::Ok) [[unlikely]] return c;
    const uint32_t bytes = mpeg_correction_bytes(mb.coded_block_pattern);
    if (mb.blocks.size() != bytes / 2) [[unlikely]] return Status::BadArgument;
    correction += bytes;
    batch += macroblock_dwords(p, mb);
    if (++x == mb_width) {
      x = 0;
      ++y;
    }
  }
  if (correction > kMpegCorrectionBufferBytes || correction > p.correction.size()) [[unlikely]] return Status::BadArgument;   // 4.3
  if (!w.room(batch)) [[unlikely]] return Status::NoSpace;

  // Steps 2 and 3: the blocks, built in local memory first so that a refusal writes nothing.
  uint32_t local[kMpegStateDwords] = {};
  const ArrayView<uint32_t> state(local, kMpegStateDwords);
  Status st = mpeg_fixed_blocks(state);
  if (st != Status::Ok) [[unlikely]] return st;
  IntelMemCommandWriter sb{state.subview(kStateStatic, kMpegStaticBlockDwords)};
  RenderBuffer y_plane, u_plane, v_plane;
  y_plane.address = p.target.address;
  y_plane.pitch = l.luma_pitch;
  y_plane.width = p.width;
  y_plane.height = p.height;
  y_plane.bytes = l.u_offset;
  u_plane.address = p.target.address + l.u_offset;
  u_plane.pitch = l.chroma_pitch;
  u_plane.width = p.width / 2;
  u_plane.height = p.height / 2;
  u_plane.bytes = l.v_offset - l.u_offset;
  v_plane = u_plane;
  v_plane.address = p.target.address + l.v_offset;
  DestinationVariables dv;
  dv.color = ColorFormat::R8;
  dv.depth = DepthFormat::Fixed16;
  dv.lod_preclamp_gl = false;
  dv.vertical_line_stride = field;
  dv.vertical_line_offset = p.structure == MpegStructure::BottomField;
  st = emit_buffer_info(chip, sb, BufferId::Color, y_plane, 1);
  if (st == Status::Ok) st = emit_buffer_info(chip, sb, BufferId::Auxiliary, u_plane, 1, false);
  if (st == Status::Ok) st = emit_buffer_info(chip, sb, BufferId::Auxiliary, v_plane, 1, true);
  if (st == Status::Ok) st = emit_destination_variables(chip, sb, dv);
  if (st == Status::Ok) st = emit_mpeg_destination_variables(sb, mb_width, p.type);
  const uint32_t correction_info[3] = {mesa::k3dstateBufInfoCmd, uint32_t{xvmc::kBufferidMcIntraCorr} << 24,
                                       static_cast<uint32_t>(p.correction_address)};
  if (st == Status::Ok && !sb.emit(ArrayView<const uint32_t>(correction_info))) [[unlikely]] st = Status::NoSpace;
  if (st != Status::Ok || sb.count() != kMpegStaticBlockDwords) [[unlikely]] return st != Status::Ok ? st : Status::Invalid;
  IntelMemCommandWriter mb_w{state.subview(kStateMap, kMpegMapBlockDwords)};
  const uint64_t offsets[3] = {0, l.u_offset, l.v_offset};
  for (uint32_t plane = 0; plane < 3; ++plane) {
    const uint32_t pw = plane == 0 ? p.width : p.width / 2, ph = plane == 0 ? p.height : p.height / 2;
    const uint32_t pitch = plane == 0 ? l.luma_pitch : l.chroma_pitch;
    uint32_t words[8] = {mesa::k3dstateMapState | kRetain | 6u, 0x3u};
    plane_map(refs[0]->address + offsets[plane], pw, ph, pitch, &words[2]);
    plane_map(refs[1]->address + offsets[plane], pw, ph, pitch, &words[5]);
    if (!mb_w.emit(ArrayView<const uint32_t>(words))) [[unlikely]] return Status::Invalid;
  }

  // Step 1: the correction blocks, in macroblock order, as little-endian signed 16-bit values.
  uint64_t at = 0;
  for (const MpegMacroblock& mb : mbs)
    for (int16_t v : mb.blocks) {
      const uint16_t u = static_cast<uint16_t>(v);
      p.correction[at++] = static_cast<uint8_t>(u & 0xffu);
      p.correction[at++] = static_cast<uint8_t>(u >> 8);
    }
  for (uint32_t i = 0; i < kMpegStateDwords; ++i) p.state[i] = local[i];

  // The batch: one-time state (4.1), the per-picture load indirect (4.2), SET_ORIGIN, the macroblocks (4.3 steps 2 to 5).
  TexCoordFlags sets[kTexCoordSets];
  for (TexCoordFlags& s : sets) s.no_perspective = true;
  PixelState ps;
  ps.color_write = true;
  ps.depth_test = true;
  ps.depth_func = CompareFunc::Always;
  ps.src_factor = ps.dst_factor = BlendFactor::Zero;   // the value 1 in both fields (4.1)
  ps.provoking_vertex = 0;
  uint32_t s6 = 0;
  if (!s6_word(ps, &s6)) [[unlikely]] return Status::Invalid;
  const uint32_t imm[2] = {s3_word(sets), s6};
  st = emit_load_state_immediate1(w, (1u << 3) | (1u << 6), ArrayView<const uint32_t>(imm));
  IndirectState once[kIndirectBlocks] = {};
  once[static_cast<uint32_t>(IndirectBlock::Dynamic)] = {true, false, false, 0, 0};
  once[static_cast<uint32_t>(IndirectBlock::Sampler)] = {true, true, true, p.state_address + kStateSampler * 4, kMpegSamplerBlockDwords};
  once[static_cast<uint32_t>(IndirectBlock::Program)] = {true, true, true, p.state_address + kStateProgram * 4, kMpegProgramBlockDwords};
  once[static_cast<uint32_t>(IndirectBlock::Constants)] = {true, true, true, p.state_address + kStateConstants * 4, kMpegConstantBlockDwords};
  if (st == Status::Ok) st = emit_load_indirect(w, once, p.gtt);
  IndirectState picture[kIndirectBlocks] = {};
  picture[static_cast<uint32_t>(IndirectBlock::Static)] = {true, true, true, p.state_address + kStateStatic * 4, kMpegStaticBlockDwords};
  picture[static_cast<uint32_t>(IndirectBlock::Map)] = {true, true, true, p.state_address + kStateMap * 4, kMpegMapBlockDwords};
  if (st == Status::Ok) st = emit_load_indirect(w, picture, p.gtt);
  if (st == Status::Ok) st = emit_mpeg_set_origin(w, mbs[0].x, mbs[0].y);
  for (const MpegMacroblock& mb : mbs) {
    if (st != Status::Ok) break;
    st = emit_mpeg_macroblock(w, p, mb);
  }
  return st;
}

}  // namespace hardware::intel_gen3
