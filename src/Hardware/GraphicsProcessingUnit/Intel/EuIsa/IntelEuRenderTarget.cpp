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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;

// Header DW0 bits of a Gen6 to Gen10 render target write header (11.11.3).
constexpr uint32_t kHeaderSrc0Alpha = 1u << 11;
constexpr uint32_t kHeaderStencil = 1u << 14;
constexpr uint32_t kHeaderReadClear = 0xFu << 11;   // a read header clears DW0 bits 14:11
// The extended descriptor bits (Gen9 and later).
constexpr uint32_t kExNull = 1u << 20, kExSrc0Alpha = 1u << 15;
constexpr uint32_t kExXe2OMask = 1u << 12, kExXe2Depth = 1u << 13, kExXe2Stencil = 1u << 14;

uint32_t vector_registers(Generation g, uint32_t channels, uint32_t bytes) {
  const uint32_t reg = grf_bytes(g);
  const uint32_t n = (channels * bytes + reg - 1) / reg;
  return n ? n : 1;
}

// One whole register copied: MOV dst:UD, src<8;8,1>:UD, NoMask, one register of dword channels.
Optional<Instruction> copy_register(const DeviceTraits& device, const Operand& dst_reg, uint16_t src_nr) {
  Instruction inst;
  inst.op = Mnemonic::Mov;
  inst.exec_size = register_channels(device.generation);
  inst.no_mask = true;
  inst.dst = dst_reg;
  inst.dst.type = Type::UD;
  inst.dst.hstride = 1;
  inst.src[0] = grf(src_nr, 0, Type::UD, Region{8, 8, 1});
  return if_encodable(device, inst);
}

Operand next_register(const Operand& reg) {
  Operand o = reg;
  o.nr = static_cast<uint16_t>(reg.nr + 1);
  return o;
}

// A word scalar the pixel mask may come from: a flag subregister or a GRF word.
bool pixel_mask_ok(const Operand& m) {
  if (m.indirect || m.negate || m.abs || (m.type != Type::UW && m.type != Type::W)) return false;
  if (m.file == RegFile::Grf) return (m.subnr & 1u) == 0;
  return m.file == RegFile::Arf && (m.nr & 0xF0u) == arf::kFlag0;
}

Optional<Instruction> move_word(const DeviceTraits& device, const Operand& dst, const Operand& src) {
  Instruction inst;
  inst.op = Mnemonic::Mov;
  inst.exec_size = 1;
  inst.no_mask = true;
  inst.dst = dst;
  inst.dst.type = Type::UW;
  inst.dst.hstride = 1;
  inst.src[0] = src;
  inst.src[0].region = kScalarRegion;
  return if_encodable(device, inst);
}

bool header_pair_ok(const DeviceTraits& device, const Operand& header) {
  const Generation g = device.generation;
  if (!header_register_ok(g, header)) return false;
  const uint32_t limit = header.file == RegFile::Mrf ? 16u : register_limit(g, device.registers_per_thread);
  return header.nr + 1u < limit;
}

}  // namespace

Optional<uint8_t> rt_write_subtype_value(Generation g, RtWriteSubtype s) {
  if (g >= Generation::Xe2) {
    switch (s) {
      case RtWriteSubtype::Simd16: return static_cast<uint8_t>(e::kXe2RtWriteSubtypeSimd16);
      case RtWriteSubtype::Simd32: return static_cast<uint8_t>(e::kXe2RtWriteSubtypeSimd32);
      case RtWriteSubtype::Simd16Dual: return static_cast<uint8_t>(e::kXe2RtWriteSubtypeSimd16Dualsrc);
      default: return {};
    }
  }
  switch (s) {
    case RtWriteSubtype::Simd16: return static_cast<uint8_t>(e::kRtWriteSubtypeSimd16);
    // Replicated data up to Gen11 (rule 4).
    case RtWriteSubtype::Simd16Replicated:
      if (g >= Generation::Gen12) [[unlikely]]
        return {};
      return static_cast<uint8_t>(e::kRtWriteSubtypeSimd16Repdata);
    case RtWriteSubtype::Simd8DualLow: return static_cast<uint8_t>(e::kRtWriteSubtypeSimd8DualsrcLow);
    case RtWriteSubtype::Simd8DualHigh: return static_cast<uint8_t>(e::kRtWriteSubtypeSimd8DualsrcHigh);
    case RtWriteSubtype::Simd8: return static_cast<uint8_t>(e::kRtWriteSubtypeSimd8);
    default: return {};
  }
}

uint32_t rt_write_channels(RtWriteSubtype s) {
  switch (s) {
    case RtWriteSubtype::Simd8DualLow:
    case RtWriteSubtype::Simd8DualHigh:
    case RtWriteSubtype::Simd8: return 8;
    case RtWriteSubtype::Simd32: return 32;
    default: return 16;
  }
}

bool render_target_write_needs_header(Generation g, const RenderTargetWrite& w) {
  if (g <= Generation::Gen5) return true;
  if (g >= Generation::Gen11) return false;
  // Gen6 to Gen10: dual source, a target other than 0, the DW0 flags (source 0 alpha, stencil), and a discard on Gen6 and Ivy Bridge.
  return rt_write_dual_source(w.subtype) || w.render_target_index != 0 || w.src0_alpha || w.stencil ||
         (w.discards && g <= Generation::Gen7);
}

Optional<Descriptor> render_target_write_descriptor(Generation g, const RenderTargetWrite& w) {
  const Optional<uint8_t> subtype = rt_write_subtype_value(g, w.subtype);
  if (!subtype.has_value()) [[unlikely]]
    return {};
  // What each generation has (11.11.3 and the payload table).
  const bool header_ok = g >= Generation::Gen11 ? !w.header : (w.header || !render_target_write_needs_header(g, w));
  if (!header_ok || (w.slot_group_high && g < Generation::Gen6) || (w.per_sample && g < Generation::Gen7) ||
      (w.coarse && g < Generation::Gen11) || (w.aa_alpha_stencil && g > Generation::Gen5) ||
      (w.destination_depth && g > Generation::Gen6) || (w.stencil && g < Generation::Gen9) ||
      (w.null_render_target && g < Generation::Gen8) || ((w.src0_alpha || w.omask) && g < Generation::Gen6) ||
      (w.render_target_index != 0 && g <= Generation::Gen5)) [[unlikely]]
    return {};
  if (w.subtype == RtWriteSubtype::Simd16Replicated &&
      (w.src0_alpha || w.omask || w.source_depth || w.destination_depth || w.stencil || w.aa_alpha_stencil)) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = w.mlen;
  d.header_present = g >= Generation::Gen5 && w.header;
  uint32_t fc = w.binding_table_index | (uint32_t(subtype.value()) << 8);
  if (g <= Generation::Gen5) {
    // Message control 11:8 (subtype, last render target at bit 11), message type 14:12.
    fc |= (w.last_render_target ? 1u << 11 : 0u) | (e::kElkDataportWriteMessageRenderTargetWrite << 12);
  } else if (g == Generation::Gen6) {
    fc |= (w.slot_group_high ? 1u << 11 : 0u) | (w.last_render_target ? 1u << 12 : 0u) | (e::kGfx6DataportWriteMessageRenderTargetWrite << 13);
  } else {
    fc |= (w.slot_group_high ? 1u << 11 : 0u) | (w.last_render_target ? 1u << 12 : 0u) | (w.per_sample ? 1u << 13 : 0u) |
          (e::kGfx7DataportRcRenderTargetWrite << 14) | (w.coarse ? 1u << 18 : 0u);
  }
  d.function_control = fc;
  return d;
}

Optional<uint32_t> render_target_write_ex_bits(Generation g, const RenderTargetWrite& w) {
  if (g < Generation::Gen9) [[unlikely]]
    return {};
  const uint32_t null_bit = w.null_render_target ? kExNull : 0u;
  if (g == Generation::Gen9) {
    // The other flags live in the header on Gen9.
    return null_bit;
  }
  if (g < Generation::Xe2) {
    if (w.render_target_index > 7) [[unlikely]]
      return {};
    return (uint32_t(w.render_target_index) << 12) | (w.src0_alpha ? kExSrc0Alpha : 0u) | null_bit;
  }
  return (w.omask ? kExXe2OMask : 0u) | (w.source_depth ? kExXe2Depth : 0u) | (w.stencil ? kExXe2Stencil : 0u) |
         (w.src0_alpha ? kExSrc0Alpha : 0u) | null_bit | (uint32_t(w.render_target_index) << 21);
}

Optional<RtPayload> render_target_payload(Generation g, const RenderTargetWrite& w) {
  // The descriptor's checks decide what exists on the generation.
  RenderTargetWrite probe = w;
  probe.mlen = 0;
  if (!render_target_write_descriptor(g, probe).has_value()) [[unlikely]]
    return {};
  RtPayload p;
  uint32_t total = 0;
  auto add = [&](RtPayloadItem item, uint32_t registers) {
    p.items[p.count] = item;
    p.registers[p.count] = static_cast<uint8_t>(registers);
    ++p.count;
    total += registers;
  };
  const uint32_t channels = rt_write_channels(w.subtype);
  const uint32_t vec = vector_registers(g, channels, 4);
  if (w.header) add(RtPayloadItem::Header, 2);
  if (w.subtype == RtWriteSubtype::Simd16Replicated) {
    add(RtPayloadItem::ReplicatedColor, 1);
  } else {
    if (w.aa_alpha_stencil) add(RtPayloadItem::AaAlphaStencil, 1);
    if (w.src0_alpha) add(RtPayloadItem::Src0Alpha, vec);
    if (w.omask) add(RtPayloadItem::OMask, 1);
    add(RtPayloadItem::Red, vec);
    add(RtPayloadItem::Green, vec);
    add(RtPayloadItem::Blue, vec);
    add(RtPayloadItem::Alpha, vec);
    // The second colour: the SIMD8 dual-source subtypes before Xe2, the SIMD16 dual-source subtype from Xe2.
    if (rt_write_dual_source(w.subtype)) {
      add(RtPayloadItem::Red2, vec);
      add(RtPayloadItem::Green2, vec);
      add(RtPayloadItem::Blue2, vec);
      add(RtPayloadItem::Alpha2, vec);
    }
    if (w.source_depth) add(RtPayloadItem::SourceDepth, vec);
    if (w.destination_depth) add(RtPayloadItem::DestinationDepth, vec);
    if (w.stencil) add(RtPayloadItem::Stencil, vector_registers(g, channels, 1));
  }
  if (total > 0xFFu) [[unlikely]]
    return {};
  p.mlen = static_cast<uint8_t>(total);
  return p;
}

Optional<InstructionSequence> render_target_header_code(const DeviceTraits& device, const Operand& header, const RenderTargetWrite& w,
                                                       const Operand& pixel_mask) {
  const Generation g = device.generation;
  if (g >= Generation::Gen11 || !header_pair_ok(device, header) || (w.discards && !pixel_mask_ok(pixel_mask))) [[unlikely]]
    return {};
  InstructionSequence s;
  bool ok = true;
  if (g <= Generation::Gen5) {
    // r0 arrives by the implied move into the first message register; r1 goes into the second; a discard writes r0.0's low word.
    if (w.render_target_index != 0 || w.src0_alpha || w.stencil || w.slot_group_high) [[unlikely]]
      return {};
    ok = s.push(copy_register(device, next_register(header), 1));
    if (w.discards) ok = ok && s.push(move_word(device, grf_dst(0, 0, Type::UW), pixel_mask));
  } else {
    ok = s.push(copy_r0_header(device, header));
    ok = ok && s.push(copy_register(device, next_register(header), w.slot_group_high ? 2 : 1));
    const uint32_t dw0 = (w.src0_alpha ? kHeaderSrc0Alpha : 0u) | (w.stencil ? kHeaderStencil : 0u);
    // The flags are ORed into the copy of r0.0 (read from r0 itself: an MRF header cannot be read back).
    if (dw0 != 0)
      ok = ok && s.push(header_scalar_op(device, Mnemonic::Or, header, 0, grf(0, 0, Type::UD, kScalarRegion), immediate(Type::UD, dw0)));
    if (w.render_target_index != 0) ok = ok && s.push(set_header_dword(device, header, 2, w.render_target_index));
    if (w.discards) {
      // The dispatched pixel enables: the low word of header DW15, DW7 of the second register.
      Operand dst = next_register(header);
      dst.subnr = 28;
      ok = ok && s.push(move_word(device, dst, pixel_mask));
    }
  }
  if (!ok) [[unlikely]]
    return {};
  return s;
}

Optional<Instruction> build_render_target_write(const DeviceTraits& device, const RenderTargetSend& send) {
  const Generation g = device.generation;
  const RenderTargetWrite& w = send.write;
  // Rule 1: EOT ends the pixel, which "last render target" also does: the two go together.
  if (send.eot && !w.last_render_target) [[unlikely]]
    return {};
  const Optional<Descriptor> desc = render_target_write_descriptor(g, w);
  if (!desc.has_value()) [[unlikely]]
    return {};
  SendRequest req;
  req.sfid = static_cast<uint8_t>(g <= Generation::Gen5 ? e::kElkSfidDataportWrite : e::kGfx6SfidDataportRenderCache);
  req.desc = desc.value();
  req.payload = send.payload;
  req.exec_size = send.exec_size;
  req.conditional = g >= Generation::Gen6;
  req.eot = send.eot;
  req.base_mrf = send.base_mrf;
  if (g >= Generation::Gen9) {
    const Optional<uint32_t> ex = render_target_write_ex_bits(g, w);
    if (!ex.has_value()) [[unlikely]]
      return {};
    req.ex_function_bits = ex.value();
  } else if (g == Generation::Gen8) {
    // Instruction bit 80, the low bit of source 0's horizontal stride code: <8;8,1> (code 1) for a null target, <0;1,0> otherwise.
    req.payload.src0.region = w.null_render_target ? Region{8, 8, 1} : kScalarRegion;
  }
  Optional<Instruction> inst = build_send(device, req);
  if (!inst.has_value()) [[unlikely]]
    return {};
  if (send.predicated) {
    if (send.flag_nr >= flag_register_count(g) || send.flag_subnr > 1) [[unlikely]]
      return {};
    Instruction p = inst.value();
    p.pred_control = 1;
    p.flag_nr = send.flag_nr;
    p.flag_subnr = send.flag_subnr;
    return if_encodable(device, p);
  }
  return inst;
}

Optional<Descriptor> render_target_read_descriptor(Generation g, const RenderTargetRead& r) {
  if (g < Generation::Gen9 || g > Generation::Gen12_5) [[unlikely]]
    return {};
  Descriptor d;
  d.mlen = 2;
  d.header_present = true;
  d.rlen = static_cast<uint8_t>(4u * vector_registers(g, r.simd8 ? 8u : 16u, 4));
  d.function_control = r.binding_table_index | (r.simd8 ? 1u << 8 : 0u) | (r.slot_group_high ? 1u << 11 : 0u) |
                       (r.per_sample ? 1u << 13 : 0u) | (e::kDataportRcRenderTargetRead << 14);
  return d;
}

Optional<InstructionSequence> render_target_read_header_code(const DeviceTraits& device, const Operand& header, const RenderTargetRead& r) {
  const Generation g = device.generation;
  if (g < Generation::Gen9 || g > Generation::Gen12_5 || header.file != RegFile::Grf || !header_pair_ok(device, header)) [[unlikely]]
    return {};
  InstructionSequence s;
  bool ok = s.push(copy_r0_header(device, header));
  ok = ok && s.push(copy_register(device, next_register(header), r.slot_group_high ? 2 : 1));
  ok = ok && s.push(header_scalar_op(device, Mnemonic::And, header, 0, header_dword_source(header, 0), immediate(Type::UD, ~kHeaderReadClear)));
  // Gen12: the upper 16 channels' second polygon information, r1.1, goes into header DW9 (DW1 of the second register).
  if (g >= Generation::Gen12 && r.slot_group_high)
    ok = ok && s.push(header_scalar_op(device, Mnemonic::Mov, next_register(header), 1, grf(1, 4, Type::UD, kScalarRegion), null_operand()));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

Optional<uint64_t> render_target_descriptor64(Generation g, const RenderTargetDescriptor64& d) {
  const bool opcode_ok = d.opcode == e::kGfx35RenderTargetWrite || d.opcode == e::kGfx35RenderTargetRead ||
                         d.opcode == e::kGfx35RenderTargetDualSourceWrite;
  if (!has_sendg(g) || !opcode_ok || d.component_mask == 0 || d.component_mask > 15) [[unlikely]]
    return {};
  return uint64_t(d.opcode) | (uint64_t(d.component_mask) << 7) | (d.last_render_target ? 1ull << 14 : 0) |
         (d.null_render_target ? 1ull << 21 : 0) | (d.omask ? 1ull << 34 : 0) | (d.source_depth ? 1ull << 35 : 0) |
         (d.stencil ? 1ull << 36 : 0) | (d.src0_alpha ? 1ull << 37 : 0);
}

Optional<RenderTargetDescriptor64> parse_render_target_descriptor64(uint64_t desc) {
  constexpr uint64_t kKnown = 0x3Full | (0xFull << 7) | (1ull << 14) | (1ull << 21) | (0xFull << 34);
  if ((desc & ~kKnown) != 0) [[unlikely]]
    return {};
  RenderTargetDescriptor64 d;
  d.opcode = static_cast<uint8_t>(desc & 0x3Fu);
  d.component_mask = static_cast<uint8_t>((desc >> 7) & 0xFu);
  d.last_render_target = (desc >> 14) & 1u;
  d.null_render_target = (desc >> 21) & 1u;
  d.omask = (desc >> 34) & 1u;
  d.source_depth = (desc >> 35) & 1u;
  d.stencil = (desc >> 36) & 1u;
  d.src0_alpha = (desc >> 37) & 1u;
  if (!render_target_descriptor64(Generation::Xe3P, d).has_value()) [[unlikely]]
    return {};
  return d;
}

}  // namespace hardware::intel_eu
