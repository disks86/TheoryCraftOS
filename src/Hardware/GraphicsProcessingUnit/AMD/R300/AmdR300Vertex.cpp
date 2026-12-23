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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Vertex.hpp"

namespace hardware::amd_r300 {

namespace v = vertex_reg;

const char* vertex_status_name(VertexStatus status) {
  switch (status) {
    case VertexStatus::Ok: return "ok";
    case VertexStatus::BadElements: return "bad vertex elements";
    case VertexStatus::BadArrays: return "bad vertex arrays";
    case VertexStatus::BadDraw: return "bad draw";
    case VertexStatus::OddStart: return "16-bit indices at an odd start";
    case VertexStatus::BadRouting: return "bad RS routing";
    case VertexStatus::NoMemory: return "out of memory";
  }
  return "?";
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.2

namespace {

constexpr uint32_t kTypeCount = 13;
constexpr uint8_t kTypeDwords[kTypeCount] = {1, 2, 3, 4, 1, 1, 1, 2, 1, 1, 8, 1, 2};
constexpr uint8_t kTypeComponents[kTypeCount] = {1, 2, 3, 4, 4, 4, 2, 4, 3, 3, 4, 2, 4};

}  // namespace

uint32_t vertex_type_dwords(VertexType type) {
  const uint32_t index = static_cast<uint32_t>(type);
  return index < kTypeCount ? kTypeDwords[index] : 0u;
}

void default_selects(VertexElement* element) {
  const uint32_t index = static_cast<uint32_t>(element->type);
  const uint32_t supplied = index < kTypeCount ? kTypeComponents[index] : 4u;
  for (uint32_t c = 0; c < 4; ++c) {
    element->select[c] = c < supplied ? static_cast<VertexSelect>(c) : (c == 3 ? VertexSelect::One : VertexSelect::Zero);
  }
}

VertexStatus encode_vertex_elements(const AmdR300Chip& chip, ArrayView<const VertexElement> elements, VertexStreamRegisters* out) {
  // At least one element must be programmed, or the VAP locks up (11.2).
  if (elements.empty() || elements.size() > 16) [[unlikely]] return VertexStatus::BadElements;
  VertexStreamRegisters regs;
  uint32_t dwords = 0;
  for (uint32_t i = 0; i < elements.size(); ++i) {
    const VertexElement& element = elements[i];
    const uint32_t type = static_cast<uint32_t>(element.type);
    if (type >= kTypeCount || element.skip_dwords > 15 || element.destination > 31 || element.write_mask > 0xF) [[unlikely]] {
      return VertexStatus::BadElements;
    }
    if ((element.type == VertexType::Half2 || element.type == VertexType::Half4) && !chip.capabilities().half_float_vertex) [[unlikely]] {
      return VertexStatus::BadElements;
    }
    uint32_t ext = element.write_mask << 12;
    for (uint32_t c = 0; c < 4; ++c) {
      if (static_cast<uint32_t>(element.select[c]) > 5) [[unlikely]] return VertexStatus::BadElements;
      ext |= static_cast<uint32_t>(element.select[c]) << (3 * c);
    }
    const bool last = i + 1 == elements.size();
    const uint32_t entry = type | element.skip_dwords << 4 | element.destination << 8 | static_cast<uint32_t>(last) << 13 |
                           static_cast<uint32_t>(element.is_signed) << 14 | static_cast<uint32_t>(element.normalize) << 15;
    const uint32_t shift = (i & 1) ? 16u : 0u;
    regs.cntl[i / 2] |= entry << shift;
    regs.ext[i / 2] |= ext << shift;
    dwords += kTypeDwords[type] + element.skip_dwords;
  }
  if (dwords > 0x7F) [[unlikely]] return VertexStatus::BadElements;   // VAP_VTX_SIZE is 7 bits
  regs.register_count = static_cast<uint32_t>((elements.size() + 1) / 2);
  regs.vertex_dwords = dwords;
  *out = regs;
  return VertexStatus::Ok;
}

void append_vertex_elements(AmdR300CommandWriter& writer, const VertexStreamRegisters& regs) {
  if (regs.register_count == 0 || regs.register_count > 8) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.regs(v::kVapProgStreamCntl0, ArrayView<const uint32_t>(regs.cntl, regs.register_count));
  writer.regs(v::kVapProgStreamCntlExt0, ArrayView<const uint32_t>(regs.ext, regs.register_count));
}

uint32_t vap_cntl_status(bool tcl_bypass, uint32_t swap) { return (swap & 3u) | static_cast<uint32_t>(tcl_bypass) << 8; }

// ---------------------------------------------------------------------------------------------------------------------------- 11.3

VertexStatus append_vertex_arrays(AmdR300CommandWriter& writer, ArrayView<const VertexArray> arrays, bool indexed) {
  if (arrays.empty() || arrays.size() > 16) [[unlikely]] return VertexStatus::BadArrays;
  for (const VertexArray& array : arrays) {
    if (array.size_dwords == 0 || array.size_dwords > 255 || array.stride_dwords > 255 || array.buffer.address > 0xFFFFFFFFull ||
        (array.buffer.address & 3) != 0) [[unlikely]] {
      return VertexStatus::BadArrays;
    }
  }
  const uint32_t n = static_cast<uint32_t>(arrays.size());
  uint32_t params[vbpntr_parameter_count(16)] = {};
  uint32_t w = 0;
  params[w++] = n | static_cast<uint32_t>(!indexed) << 5;   // VC_FORCE_PREFETCH for non-indexed draws
  for (uint32_t i = 0; i < n; i += 2) {
    const VertexArray& a = arrays[i];
    if (i + 1 < n) {
      const VertexArray& b = arrays[i + 1];
      params[w++] = a.size_dwords | a.stride_dwords << 8 | b.size_dwords << 16 | b.stride_dwords << 24;
      params[w++] = static_cast<uint32_t>(a.buffer.address);
      params[w++] = static_cast<uint32_t>(b.buffer.address);
    } else {
      params[w++] = a.size_dwords | a.stride_dwords << 8;
      params[w++] = static_cast<uint32_t>(a.buffer.address);
    }
  }
  writer.packet3(packet::kLoadVbpntr, ArrayView<const uint32_t>(params, w));
  for (const VertexArray& array : arrays) writer.reloc(array.buffer);
  return writer.ok() ? VertexStatus::Ok : VertexStatus::NoMemory;
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.4

uint32_t vf_cntl(Primitive primitive, uint32_t walk, bool index32, uint32_t count, bool alt_count) {
  return (static_cast<uint32_t>(primitive) & 0xFu) | (walk & 3u) << 4 | static_cast<uint32_t>(index32) << 11 |
         static_cast<uint32_t>(alt_count) << 14 | (count & 0xFFFFu) << 16;
}

namespace {

constexpr uint32_t kMaxPacketCount = 0xFFFF;

VertexStatus check_setup(const AmdR300Chip& chip, const DrawSetup& setup) {
  const uint32_t primitive = static_cast<uint32_t>(setup.primitive);
  if (primitive == 0 || primitive > 15 || setup.max_index > 0xFFFFFF) [[unlikely]] return VertexStatus::BadDraw;
  if (setup.index_bias != 0 && !chip.r500_group()) [[unlikely]] return VertexStatus::BadDraw;
  if (setup.index_bias < -(1 << 24) || setup.index_bias > (1 << 24) - 1) [[unlikely]] return VertexStatus::BadDraw;
  return VertexStatus::Ok;
}

void append_setup(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup) {
  writer.reg(state_reg::kGaColorControl, setup.color_control);
  const uint32_t range[] = {setup.max_index, 0};
  writer.regs(state_reg::kVapVfMaxVtxIndx, ArrayView<const uint32_t>(range, 2));
  // R500: the bias in 24 bits with bit 24 as the sign (a 25-bit two's complement value).
  if (chip.r500_group()) writer.reg(v::kVapIndexOffset, static_cast<uint32_t>(setup.index_bias) & 0x1FFFFFFu);
}

VertexStatus finish(AmdR300CommandWriter& writer) { return writer.ok() ? VertexStatus::Ok : VertexStatus::NoMemory; }

}  // namespace

VertexStatus append_draw_arrays(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup, uint32_t count) {
  VertexStatus status = check_setup(chip, setup);
  if (status != VertexStatus::Ok) [[unlikely]] return status;
  if (count == 0 || count > 0xFFFFFF || (count > kMaxPacketCount && !chip.r500_group())) [[unlikely]] return VertexStatus::BadDraw;
  append_setup(writer, chip, setup);
  if (count > kMaxPacketCount) {
    writer.reg(v::kVapAltNumVertices, count);
    const uint32_t vf = vf_cntl(setup.primitive, kWalkVertexList, false, 0, true);
    writer.packet3(packet::kDrawVbuf2, ArrayView<const uint32_t>(&vf, 1));
  } else {
    const uint32_t vf = vf_cntl(setup.primitive, kWalkVertexList, false, count);
    writer.packet3(packet::kDrawVbuf2, ArrayView<const uint32_t>(&vf, 1));
  }
  return finish(writer);
}

namespace {

void append_index_buffer_draw(AmdR300CommandWriter& writer, Primitive primitive, const IndexBuffer& indices, uint64_t byte_offset,
                              uint32_t count) {
  const uint32_t vf = vf_cntl(primitive, kWalkIndices, indices.index32, count);
  writer.packet3(packet::kDrawIndx2, ArrayView<const uint32_t>(&vf, 1));
  const uint32_t dwords = indices.index32 ? count : (count + 1) / 2;
  const uint32_t params[] = {1u << 31 | (v::kVapPortIndex >> 2), static_cast<uint32_t>(indices.buffer.address + byte_offset), dwords};
  writer.packet3(packet::kIndxBuffer, ArrayView<const uint32_t>(params, 3));
  writer.reloc(indices.buffer);
}

}  // namespace

VertexStatus append_draw_indexed(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup, const IndexBuffer& indices,
                                 uint32_t count, ArrayView<const uint16_t> first_three) {
  VertexStatus status = check_setup(chip, setup);
  if (status != VertexStatus::Ok) [[unlikely]] return status;
  if (count == 0 || count > kMaxPacketCount) [[unlikely]] return VertexStatus::BadDraw;
  const uint32_t index_bytes = indices.index32 ? 4u : 2u;
  if ((indices.byte_offset & (index_bytes - 1)) != 0 || (indices.buffer.address & 3) != 0) [[unlikely]] return VertexStatus::BadDraw;
  const uint64_t last_byte = indices.buffer.address + indices.byte_offset + uint64_t{count} * index_bytes;
  if (indices.byte_offset > 0xFFFFFFFFull || last_byte > 0x100000000ull) [[unlikely]] return VertexStatus::BadDraw;
  const bool odd = !indices.index32 && (indices.byte_offset & 2) != 0;
  if (!odd) {
    append_setup(writer, chip, setup);
    append_index_buffer_draw(writer, setup.primitive, indices, indices.byte_offset, count);
    return finish(writer);
  }
  // 16-bit data must start on a dword: a triangle list sends its first triangle inline and the rest from 3 indices later (11.4).
  if (setup.primitive != Primitive::Triangles) return VertexStatus::OddStart;
  if (count < 3 || count % 3 != 0 || first_three.size() != 3) [[unlikely]] return VertexStatus::BadDraw;
  append_setup(writer, chip, setup);
  const uint32_t inline_words[] = {
      vf_cntl(Primitive::Triangles, kWalkIndices, false, 3),
      static_cast<uint32_t>(first_three[1]) << 16 | first_three[0],
      first_three[2],
  };
  writer.packet3(packet::kDrawIndx2, ArrayView<const uint32_t>(inline_words, 3));
  if (count > 3) append_index_buffer_draw(writer, setup.primitive, indices, indices.byte_offset + 6, count - 3);
  return finish(writer);
}

VertexStatus append_draw_inline_indices32(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup,
                                          ArrayView<const uint32_t> indices) {
  VertexStatus status = check_setup(chip, setup);
  if (status != VertexStatus::Ok) [[unlikely]] return status;
  // One packet holds 16384 words: the VF_CNTL word and up to 16383 indices.
  if (indices.empty() || indices.size() > 0x3FFF) [[unlikely]] return VertexStatus::BadDraw;
  append_setup(writer, chip, setup);
  const uint32_t count = static_cast<uint32_t>(indices.size());
  writer.word(packet::type3(packet::kDrawIndx2, count + 1));
  writer.word(vf_cntl(setup.primitive, kWalkIndices, true, count));
  for (uint32_t index : indices) writer.word(index);
  return finish(writer);
}

VertexStatus append_draw_inline_indices16(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup,
                                          ArrayView<const uint16_t> indices) {
  VertexStatus status = check_setup(chip, setup);
  if (status != VertexStatus::Ok) [[unlikely]] return status;
  // The VF_CNTL word and up to 16383 words of two indices each.
  if (indices.empty() || indices.size() > 2 * 0x3FFF) [[unlikely]] return VertexStatus::BadDraw;
  append_setup(writer, chip, setup);
  const uint32_t count = static_cast<uint32_t>(indices.size());
  const uint32_t words = (count + 1) / 2;
  writer.word(packet::type3(packet::kDrawIndx2, words + 1));
  writer.word(vf_cntl(setup.primitive, kWalkIndices, false, count));
  for (uint32_t i = 0; i < count; i += 2) {
    const uint32_t high = i + 1 < count ? indices[i + 1] : 0u;
    writer.word(high << 16 | indices[i]);
  }
  return finish(writer);
}

VertexStatus append_draw_immediate(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const DrawSetup& setup, uint32_t vertex_dwords,
                                   ArrayView<const uint32_t> vertices) {
  VertexStatus status = check_setup(chip, setup);
  if (status != VertexStatus::Ok) [[unlikely]] return status;
  if (vertex_dwords == 0 || vertex_dwords > 0x7F || vertices.empty() || vertices.size() % vertex_dwords != 0 ||
      vertices.size() > 0x3FFF) [[unlikely]] {
    return VertexStatus::BadDraw;
  }
  const uint32_t count = static_cast<uint32_t>(vertices.size() / vertex_dwords);
  append_setup(writer, chip, setup);
  writer.reg(v::kVapVtxSize, vertex_dwords);
  writer.word(packet::type3(packet::kDrawImmd2, static_cast<uint32_t>(vertices.size()) + 1));
  writer.word(vf_cntl(setup.primitive, kWalkEmbedded, false, count));
  for (uint32_t value : vertices) writer.word(value);
  return finish(writer);
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.9

RsTexcoord rs_fog_texcoord(int32_t temporary) {
  RsTexcoord t;
  t.select[0] = RsSelect::C0, t.select[1] = RsSelect::Zero, t.select[2] = RsSelect::Zero, t.select[3] = RsSelect::One;
  t.temporary = temporary;
  return t;
}

RsTexcoord rs_point_sprite_texcoord(int32_t temporary) {
  RsTexcoord t;
  t.select[0] = RsSelect::C0, t.select[1] = RsSelect::C1, t.select[2] = RsSelect::Zero, t.select[3] = RsSelect::One;
  t.temporary = temporary;
  return t;
}

namespace {

constexpr bool color_format_ok(RsColorFormat format) {
  const uint32_t code = static_cast<uint32_t>(format);
  return code <= 10 && code != 3 && code != 7;
}

}  // namespace

VertexStatus encode_rs(const AmdR300Chip& chip, const RsRouting& routing, RsRegisters* out) {
  const bool r500 = chip.r500_group();
  const int32_t max_temporary = r500 ? 127 : 31;
  if (routing.color_count > 4 || routing.texcoord_count > 8) [[unlikely]] return VertexStatus::BadRouting;
  RsRegisters regs;
  regs.r500 = r500;
  // At least one colour is always rasterized (11.9): a dummy 0001 colour that is not written when the routing has none.
  RsColor colors[4];
  uint32_t color_count = routing.color_count;
  for (uint32_t i = 0; i < color_count; ++i) colors[i] = routing.colors[i];
  const bool dummy = color_count == 0;
  if (dummy) {
    colors[0] = RsColor{0, RsColorFormat::Zero001, kRsUnrouted, false};
    color_count = 1;
  }
  for (uint32_t i = 0; i < color_count; ++i) {
    const RsColor& c = colors[i];
    if (c.vap_color > 3 || !color_format_ok(c.format) || c.temporary < kRsUnrouted || c.temporary > max_temporary ||
        (c.back_face && !r500)) [[unlikely]] {
      return VertexStatus::BadRouting;
    }
  }
  for (uint32_t i = 0; i < routing.texcoord_count; ++i) {
    const RsTexcoord& t = routing.texcoords[i];
    if (t.temporary < kRsUnrouted || t.temporary > max_temporary) [[unlikely]] return VertexStatus::BadRouting;
    for (RsSelect s : t.select) {
      if (static_cast<uint32_t>(s) > 5) [[unlikely]] return VertexStatus::BadRouting;
    }
  }
  const uint32_t interpolators = color_count > routing.texcoord_count ? color_count : routing.texcoord_count;
  for (uint32_t n = 0; n < interpolators; ++n) {
    uint32_t ip = 0, inst = 0;
    if (n < routing.texcoord_count) {
      const RsTexcoord& t = routing.texcoords[n];
      const uint32_t pointer = 4 * n;   // four interpolated components per coordinate set
      const bool write = t.temporary != kRsUnrouted;
      const uint32_t temp = write ? static_cast<uint32_t>(t.temporary) : 0u;
      if (r500) {
        for (uint32_t c = 0; c < 4; ++c) {
          const uint32_t s = static_cast<uint32_t>(t.select[c]);
          const uint32_t field = s < 4 ? pointer + s : (s == 4 ? 62u : 63u);
          ip |= field << (6 * c);
        }
        inst |= n | static_cast<uint32_t>(write) << 4 | temp << 5;
      } else {
        ip |= pointer;
        for (uint32_t c = 0; c < 4; ++c) ip |= static_cast<uint32_t>(t.select[c]) << (13 + 3 * c);
        inst |= n | static_cast<uint32_t>(write) << 3 | temp << 6;
      }
    }
    if (n < color_count) {
      const RsColor& c = colors[n];
      const bool write = c.temporary != kRsUnrouted;
      const uint32_t temp = write ? static_cast<uint32_t>(c.temporary) : 0u;
      const uint32_t format = static_cast<uint32_t>(c.format);
      if (r500) {
        ip |= c.vap_color << 24 | format << 27;
        const uint32_t mode = write ? (c.back_face ? 3u : 1u) : 0u;
        inst |= n << 12 | mode << 16 | temp << 18;
      } else {
        ip |= c.vap_color << 6 | format << 9;
        inst |= n << 11 | static_cast<uint32_t>(write) << 14 | temp << 17;
      }
    }
    regs.ip[n] = ip;
    regs.inst[n] = inst;
  }
  regs.interpolators = interpolators;
  regs.count = 4 * routing.texcoord_count | color_count << 7 | 1u << 18;
  regs.inst_count = interpolators - 1;
  // The VAP side: position always, the colours and coordinate sets the routing reads (each set four components).
  regs.vsm_vtx_assm = 1u | (routing.color_count > 0 ? 1u << 2 : 0u);
  regs.output_fmt0 = 1u | static_cast<uint32_t>(routing.point_size) << 16;
  if (!dummy) {
    for (uint32_t i = 0; i < color_count; ++i) regs.output_fmt0 |= 1u << (1 + colors[i].vap_color);
  }
  for (uint32_t n = 0; n < routing.texcoord_count; ++n) {
    regs.vsm_vtx_assm |= 1u << (10 + n);
    regs.output_fmt1 |= 4u << (3 * n);
  }
  *out = regs;
  return VertexStatus::Ok;
}

void append_rs(AmdR300CommandWriter& writer, const RsRegisters& regs) {
  if (regs.interpolators == 0 || regs.interpolators > (regs.r500 ? 16u : 8u)) [[unlikely]] {
    writer.fail();
    return;
  }
  writer.reg(v::kVapVsmVtxAssm, regs.vsm_vtx_assm);
  const uint32_t fmt[] = {regs.output_fmt0, regs.output_fmt1};
  writer.regs(v::kVapOutputVtxFmt0, ArrayView<const uint32_t>(fmt, 2));
  const uint32_t count[] = {regs.count, regs.inst_count};
  writer.regs(v::kRsCount, ArrayView<const uint32_t>(count, 2));
  writer.regs(regs.r500 ? v::kR500RsIp0 : v::kR300RsIp0, ArrayView<const uint32_t>(regs.ip, regs.interpolators));
  writer.regs(regs.r500 ? v::kR500RsInst0 : v::kR300RsInst0, ArrayView<const uint32_t>(regs.inst, regs.interpolators));
}

}  // namespace hardware::amd_r300
