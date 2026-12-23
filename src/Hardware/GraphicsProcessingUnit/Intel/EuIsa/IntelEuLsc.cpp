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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLsc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuMessageCode.hpp"

namespace hardware::intel_eu {

namespace {

namespace e = enums;

// IGA's opcodes without a payload description in the document (11.11.5): strided load and store, uncompressed stores, the compression
// control surface operation; and the Xe2 append counters.
constexpr uint8_t kStridedLoad = 0x01, kStridedStore = 0x05, kLoadStatus = 0x1B, kUncompressedStore = 0x1C, kCcsUpdate = 0x1D,
                  kStateInfo = 0x1E, kUncompressedStoreCmask = 0x20, kAppendCounterFirst = 0x28, kAppendCounterLast = 0x2A;

bool lsc_sfid(Generation g, uint8_t sfid) {
  return sfid == e::kSfidUgm || sfid == e::kSfidTgm || sfid == e::kSfidSlm || (sfid == e::kSfidUrb && has_urb_through_lsc(g));
}

uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

bool signed_fits(int32_t v, uint32_t bits) {
  const int32_t lo = -(int32_t(1) << (bits - 1)), hi = (int32_t(1) << (bits - 1)) - 1;
  return v >= lo && v <= hi;
}
uint64_t field(int32_t v, uint32_t bits) { return static_cast<uint64_t>(static_cast<uint32_t>(v)) & ((uint64_t(1) << bits) - 1); }
int32_t sign_extend(uint64_t v, uint32_t bits) {
  const uint64_t m = uint64_t(1) << (bits - 1);
  const uint64_t x = v & ((uint64_t(1) << bits) - 1);
  return static_cast<int32_t>(static_cast<int64_t>(x ^ m) - static_cast<int64_t>(m));
}

bool cmask_opcode(uint8_t op) {
  return op == e::kLscOpLoadCmask || op == e::kLscOpStoreCmask || op == e::kLscOpLoadCmaskMsrt || op == e::kLscOpStoreCmaskMsrt ||
         op == kUncompressedStoreCmask;
}

bool store_like(LscOpClass c) {
  return c == LscOpClass::Store || c == LscOpClass::StoreCmask || c == LscOpClass::Atomic || c == LscOpClass::Block2dStore;
}

// Bytes of one element in memory (the index scale rule of the 64-bit descriptor counts these).
uint32_t memory_bytes(uint8_t data_size) {
  switch (data_size) {
    case e::kLscDataSizeD8: case e::kLscDataSizeD8u32: return 1;
    case e::kLscDataSizeD16: case e::kLscDataSizeD16u32: case e::kLscDataSizeD16bf32: return 2;
    case e::kLscDataSizeD32: return 4;
    case e::kLscDataSizeD64: return 8;
    default: return 0;
  }
}

constexpr uint8_t kVectorElements[8] = {1, 2, 3, 4, 8, 16, 32, 64};

bool power_of_two_channels(uint32_t c) { return c != 0 && c <= 32 && (c & (c - 1)) == 0; }

}  // namespace

Optional<LscOpClass> lsc_op_class(Generation g, uint8_t op) {
  if (!has_lsc(g)) [[unlikely]]
    return {};
  switch (op) {
    case e::kLscOpLoad: return LscOpClass::Load;
    case e::kLscOpStore: return LscOpClass::Store;
    case e::kLscOpLoadCmask: case e::kLscOpLoadCmaskMsrt: return LscOpClass::LoadCmask;
    case e::kLscOpStoreCmask: case e::kLscOpStoreCmaskMsrt: return LscOpClass::StoreCmask;
    case e::kLscOpLoad2dBlock: return LscOpClass::Block2dLoad;
    case e::kLscOpStore2dBlock: return LscOpClass::Block2dStore;
    case e::kLscOpFence: return LscOpClass::Fence;
    case kLoadStatus: return LscOpClass::LoadStatus;
    case kStateInfo: return LscOpClass::StateInfo;
    case kStridedLoad: case kStridedStore: case kUncompressedStore: case kCcsUpdate: case kUncompressedStoreCmask:
      return LscOpClass::Other;
    default:
      break;
  }
  if (op >= e::kLscOpAtomicInc && op <= e::kLscOpAtomicXor) return LscOpClass::Atomic;
  if (op >= kAppendCounterFirst && op <= kAppendCounterLast && g >= Generation::Xe2) return LscOpClass::Other;
  return {};
}

Optional<uint8_t> lsc_atomic_operands(uint8_t op) {
  if (op < e::kLscOpAtomicInc || op > e::kLscOpAtomicXor) [[unlikely]]
    return {};
  if (op == e::kLscOpAtomicInc || op == e::kLscOpAtomicDec || op == e::kLscOpAtomicLoad) return static_cast<uint8_t>(0);
  if (op == e::kLscOpAtomicCmpxchg || op == e::kLscOpAtomicFcmpxchg) return static_cast<uint8_t>(2);
  return static_cast<uint8_t>(1);
}

Optional<uint8_t> lsc_vector_code(uint32_t elements) {
  for (uint8_t code = 0; code < 8; ++code) {
    if (kVectorElements[code] == elements) return code;
  }
  return {};
}

uint32_t lsc_vector_elements(uint8_t code) { return code < 8 ? kVectorElements[code] : 0u; }

uint32_t lsc_data_lane_bytes(uint8_t data_size) {
  switch (data_size) {
    case e::kLscDataSizeD8: return 1;
    case e::kLscDataSizeD16: return 2;
    case e::kLscDataSizeD32: case e::kLscDataSizeD8u32: case e::kLscDataSizeD16u32: case e::kLscDataSizeD16bf32: return 4;
    case e::kLscDataSizeD64: return 8;
    default: return 0;
  }
}

uint32_t lsc_address_bytes(uint8_t addr_size) {
  switch (addr_size) {
    case e::kLscAddrSizeA16: return 2;
    case e::kLscAddrSizeA32: return 4;
    case e::kLscAddrSizeA64: return 8;
    default: return 0;
  }
}

bool lsc_cache_valid(Generation g, bool store, uint8_t cache) {
  if (g < Generation::Gen12_5) return false;
  if (g == Generation::Gen12_5) return cache <= 7;   // both 3-bit tables use every code
  // Xe2 and later: the even codes of the tables, plus the two "L3 cached-coherent" load codes 5 and 9.
  if (cache > 14) return false;
  if (store) return (cache & 1u) == 0;
  return (cache & 1u) == 0 || cache == e::kXe2LscCacheLoadL1ucL3cc || cache == e::kXe2LscCacheLoadL1cL3cc;
}

Optional<LscLengths> lsc_lengths(Generation g, const LscMessage& m) {
  const Optional<LscOpClass> cls = lsc_op_class(g, m.opcode);
  const uint32_t lane = lsc_data_lane_bytes(m.data_size);
  const uint32_t addr = lsc_address_bytes(m.addr_size);
  if (!cls.has_value() || lane == 0 || addr == 0 || !power_of_two_channels(m.channels)) [[unlikely]]
    return {};
  const LscOpClass c = cls.value();
  const uint32_t reg = grf_bytes(g);
  const uint32_t channels = m.transpose ? 1u : m.channels;
  uint32_t elements = m.elements;
  if (c == LscOpClass::LoadCmask || c == LscOpClass::StoreCmask) elements = static_cast<uint32_t>(__builtin_popcount(m.cmask));
  LscLengths l;
  // Typed surfaces send U, V, R and LOD as four UD vectors.
  const uint32_t mlen = m.sfid == e::kSfidTgm ? 4u * div_up(4u * channels, reg) : div_up(addr * channels, reg);
  const uint32_t data = m.transpose ? div_up(lane * elements, reg) : div_up(lane * elements * channels, reg);
  const uint32_t vector = div_up(lane * channels, reg);
  uint32_t rlen = 0, ex_mlen = 0;
  switch (c) {
    case LscOpClass::Load:
    case LscOpClass::LoadCmask: rlen = data; break;
    case LscOpClass::Store:
    case LscOpClass::StoreCmask: ex_mlen = data; break;
    case LscOpClass::Atomic:
      rlen = m.atomic_returns ? vector : 0u;
      ex_mlen = lsc_atomic_operands(m.opcode).value() * vector;
      break;
    case LscOpClass::LoadStatus: rlen = 1; break;
    case LscOpClass::StateInfo: rlen = g == Generation::Gen12_5 ? 2u : 1u; break;
    default:
      return {};
  }
  if (mlen > kMaxMessageLength || rlen > kMaxResponseLength || ex_mlen > max_extended_length(g)) [[unlikely]]
    return {};
  l.mlen = static_cast<uint8_t>(mlen);
  l.rlen = static_cast<uint8_t>(rlen);
  l.ex_mlen = static_cast<uint8_t>(ex_mlen);
  return l;
}

Optional<uint32_t> lsc_descriptor_value(Generation g, const LscMessage& m) {
  const Optional<LscOpClass> cls = lsc_op_class(g, m.opcode);
  if (!cls.has_value() || !lsc_sfid(g, m.sfid)) [[unlikely]]
    return {};
  const LscOpClass c = cls.value();
  const bool cmask = c == LscOpClass::LoadCmask || c == LscOpClass::StoreCmask;
  const Optional<uint8_t> vec = lsc_vector_code(m.elements);
  if (!vec.has_value() || m.surface_type > 3 || m.data_size > e::kLscDataSizeD16bf32) [[unlikely]]
    return {};
  // Channel masks only on the CMASK opcodes, vector sizes only elsewhere, atomics one element; transpose only for LOAD and STORE with one
  // address.
  if ((cmask ? (m.cmask == 0 || m.cmask > 15 || m.elements != 1) : m.cmask != 0) ||
      (c == LscOpClass::Atomic && m.elements != 1) ||
      (m.transpose && ((c != LscOpClass::Load && c != LscOpClass::Store) || m.channels != 1))) [[unlikely]]
    return {};
  if ((c == LscOpClass::LoadStatus && m.transpose) || !lsc_cache_valid(g, store_like(c), m.cache)) [[unlikely]]
    return {};
  // Address spaces: SLM is flat with 16- or 32-bit addresses, typed surfaces take A32 coordinates through a surface, the URB is flat A32.
  if (m.sfid == e::kSfidSlm && (m.surface_type != e::kLscAddrSurftypeFlat || m.addr_size == e::kLscAddrSizeA64)) [[unlikely]]
    return {};
  if (m.sfid == e::kSfidTgm && (m.surface_type == e::kLscAddrSurftypeFlat || m.addr_size != e::kLscAddrSizeA32 || m.transpose)) [[unlikely]]
    return {};
  if (m.sfid == e::kSfidUrb && (m.surface_type != e::kLscAddrSurftypeFlat || m.addr_size != e::kLscAddrSizeA32)) [[unlikely]]
    return {};
  const Optional<LscLengths> l = lsc_lengths(g, m);
  if (!l.has_value()) [[unlikely]]
    return {};
  const uint32_t size_field = cmask ? uint32_t(m.cmask) : uint32_t(vec.value());
  const uint32_t cache_shift = g == Generation::Gen12_5 ? 17u : 16u;
  return uint32_t(m.opcode) | (uint32_t(m.addr_size) << 7) | (uint32_t(m.data_size) << 9) | (size_field << 12) |
         (m.transpose ? 1u << 15 : 0u) | (uint32_t(m.cache) << cache_shift) | (uint32_t(l.value().rlen) << 20) |
         (uint32_t(l.value().mlen) << 25) | (uint32_t(m.surface_type) << 29);
}

Optional<Descriptor> lsc_descriptor(Generation g, const LscMessage& m) {
  const Optional<uint32_t> v = lsc_descriptor_value(g, m);
  if (!v.has_value()) [[unlikely]]
    return {};
  return parse_descriptor(g, v.value());
}

LscDescriptorFields parse_lsc_descriptor(Generation g, uint32_t desc) {
  LscDescriptorFields f;
  f.opcode = static_cast<uint8_t>(desc & 0x3Fu);
  f.addr_size = static_cast<uint8_t>((desc >> 7) & 3u);
  f.data_size = static_cast<uint8_t>((desc >> 9) & 7u);
  if (cmask_opcode(f.opcode)) {
    f.cmask = static_cast<uint8_t>((desc >> 12) & 0xFu);
  } else {
    f.vector_code = static_cast<uint8_t>((desc >> 12) & 7u);
    f.transpose = (desc >> 15) & 1u;
  }
  f.cache = static_cast<uint8_t>(g == Generation::Gen12_5 ? (desc >> 17) & 7u : (desc >> 16) & 0xFu);
  f.rlen = static_cast<uint8_t>((desc >> 20) & 0x1Fu);
  f.mlen = static_cast<uint8_t>((desc >> 25) & 0xFu);
  f.surface_type = static_cast<uint8_t>((desc >> 29) & 3u);
  return f;
}

uint8_t lsc_fence_flush(const LscFence& f) {
  // Wa_14012437816: scopes wider than "local" with flush type "none" take the second "none" (6).
  if (f.wa_14012437816 && f.scope > e::kLscFenceLocal && f.flush == e::kLscFlushTypeNone) return static_cast<uint8_t>(e::kLscFlushTypeNone6);
  return f.flush;
}

Optional<Descriptor> lsc_fence_descriptor(Generation g, const LscFence& f) {
  if (!has_lsc(g) || !lsc_sfid(g, f.sfid) || f.scope > e::kLscFenceSystemAcquire || f.flush > e::kLscFlushTypeNone6) [[unlikely]]
    return {};
  const uint32_t v = e::kLscOpFence | (uint32_t(f.scope) << 9) | (uint32_t(lsc_fence_flush(f)) << 12) | (f.route_to_lsc ? 1u << 18 : 0u) |
                     (1u << 20) | (1u << 25);
  return parse_descriptor(g, v);
}

Optional<Descriptor> lsc_block2d_descriptor(Generation g, const LscBlock2d& b) {
  if (!has_lsc(g) || b.data_size > e::kLscDataSizeD16bf32 || b.cache > 15 || (b.vnni && b.store) || b.mlen == 0 ||
      b.mlen > kMaxMessageLength || b.rlen > kMaxResponseLength || (b.store ? b.rlen != 0 : b.rlen == 0)) [[unlikely]]
    return {};
  if (g >= Generation::Xe2 && !lsc_cache_valid(g, b.store, b.cache)) [[unlikely]]
    return {};
  const uint32_t op = b.store ? e::kLscOpStore2dBlock : e::kLscOpLoad2dBlock;
  const uint32_t v = op | (b.vnni ? 1u << 7 : 0u) | (uint32_t(b.data_size) << 9) | (b.transpose ? 1u << 15 : 0u) | (uint32_t(b.cache) << 16) |
                     (uint32_t(b.rlen) << 20) | (uint32_t(b.mlen) << 25);
  return parse_descriptor(g, v);
}

Optional<uint32_t> lsc_ex_flat(Generation g, int32_t base_offset) {
  if (!has_lsc(g) || (base_offset != 0 && g < Generation::Xe2) || (base_offset & 3) != 0 || !signed_fits(base_offset, 20)) [[unlikely]]
    return {};
  return static_cast<uint32_t>(field(base_offset, 20) << 12);
}

Optional<uint32_t> lsc_ex_bti(Generation g, uint8_t bti, int32_t base_offset) {
  if (!has_lsc(g) || (base_offset != 0 && g < Generation::Xe2) || (base_offset & 3) != 0 || !signed_fits(base_offset, 12)) [[unlikely]]
    return {};
  return (uint32_t(bti) << 24) | static_cast<uint32_t>(field(base_offset, 12) << 12);
}

Optional<uint32_t> lsc_ss_base_offset_bits(Generation g, int32_t base_offset) {
  if (!has_lsc(g) || (base_offset != 0 && g < Generation::Xe2) || (base_offset & 3) != 0 || !signed_fits(base_offset, 17)) [[unlikely]]
    return {};
  const uint32_t v = static_cast<uint32_t>(field(base_offset, 17));
  return ((v >> 4) << 19) | ((v & 0xFu) << 12);
}

Optional<uint32_t> lsc_ex_block2d(Generation g, int32_t x, int32_t y) {
  if (!has_lsc(g) || !signed_fits(x, 10) || !signed_fits(y, 10)) [[unlikely]]
    return {};
  return static_cast<uint32_t>((field(x, 10) << 12) | (field(y, 10) << 22));
}

Optional<InstructionSequence> lsc_scratch_surface_code(const DeviceTraits& device, bool extended_bindless_offset) {
  const Generation g = device.generation;
  if (!has_lsc(g)) [[unlikely]]
    return {};
  Operand a0_2 = a0_descriptor_destination();
  a0_2.subnr = 8;
  Operand a0_2_src = arf_reg(arf::kAddress, 8, Type::UD);
  InstructionSequence s;
  bool ok = s.push(scalar_op(device, Mnemonic::And, a0_2, grf(0, r0::kScratchDword * 4, Type::UD, kScalarRegion),
                             immediate(Type::UD, r0::kScratchPointerMask)));
  if (g >= Generation::Xe2 || extended_bindless_offset) ok = ok && s.push(scalar_op(device, Mnemonic::Shr, a0_2, a0_2_src, immediate(Type::UD, 4)));
  if (!ok) [[unlikely]]
    return {};
  return s;
}

// --- 64-bit ------------------------------------------------------------------------------------------------------------------------

bool lsc64_stateless(uint8_t sfid, uint8_t ats) {
  if (sfid == e::kSfidSlm || sfid == e::kSfidUrb) return true;
  if (sfid == e::kSfidUgm) return ats != e::kLscAddrTypeSizeStatefulA32Index;
  return false;
}

Optional<uint64_t> lsc_descriptor64(Generation g, uint8_t sfid, const LscDescriptor64& d) {
  const Optional<LscOpClass> cls = lsc_op_class(g, d.opcode);
  if (!has_sendg(g) || !cls.has_value()) [[unlikely]]
    return {};
  const LscOpClass c = cls.value();
  if (c != LscOpClass::Load && c != LscOpClass::Store && c != LscOpClass::LoadCmask && c != LscOpClass::StoreCmask && c != LscOpClass::Atomic)
      [[unlikely]]
    return {};
  // Address type and size per SFID (11.11.5): SLM 0, URB 0 or 1, UGM one of the four; TGM has its own form (lsc_typed_descriptor64).
  bool ats_ok;
  if (sfid == e::kSfidSlm) ats_ok = d.addr_type_size == 0;
  else if (sfid == e::kSfidUrb) ats_ok = d.addr_type_size <= e::kLscUrbAddrTypeSizeA64;
  else if (sfid == e::kSfidUgm) ats_ok = d.addr_type_size <= e::kLscAddrTypeSizeStatefulA32Index;
  else ats_ok = false;
  const bool cmask = c == LscOpClass::LoadCmask || c == LscOpClass::StoreCmask;
  const Optional<uint8_t> vec = lsc_vector_code(d.elements);
  if (!ats_ok || !vec.has_value() || d.data_size > e::kLscDataSizeD16bf32 || d.cache > 15 || d.index_scale > 3 ||
      !lsc_cache_valid(g, store_like(c), d.cache)) [[unlikely]]
    return {};
  if ((cmask ? (d.cmask == 0 || d.cmask > 15 || d.elements != 1 || d.transpose) : d.cmask != 0) ||
      (c == LscOpClass::Atomic && (d.elements != 1 || d.transpose)) ||
      (d.transpose && c != LscOpClass::Load && c != LscOpClass::Store)) [[unlikely]]
    return {};
  // IGA: no index scale when one element group is wider than 32 bytes.
  if (d.index_scale != 0 && memory_bytes(d.data_size) * (cmask ? uint32_t(__builtin_popcount(d.cmask)) : d.elements) > 32) [[unlikely]]
    return {};
  const bool stateless = lsc64_stateless(sfid, d.addr_type_size);
  uint64_t place;
  if (stateless) {
    if (d.surface_index != 0 || !signed_fits(d.global_offset, 22)) [[unlikely]]
      return {};
    place = field(d.global_offset, 22) << 22;
  } else {
    if (d.surface_index > 31 || !signed_fits(d.global_offset, 17)) [[unlikely]]
      return {};
    place = (uint64_t(d.surface_index) << 22) | (field(d.global_offset, 17) << 27);
  }
  const uint64_t size_bits = cmask ? uint64_t(d.cmask) << 7 : (uint64_t(vec.value()) << 7) | (d.transpose ? 1ull << 10 : 0);
  return uint64_t(d.opcode) | size_bits | (uint64_t(d.data_size) << 11) | (uint64_t(d.addr_type_size) << 14) | (uint64_t(d.cache) << 16) |
         place | (uint64_t(d.index_scale) << 44);
}

Optional<LscDescriptor64> parse_lsc_descriptor64(uint8_t sfid, uint64_t desc) {
  if ((desc >> 46) != 0 || ((desc >> 20) & 3u) != 0 || ((desc >> 6) & 1u) != 0) [[unlikely]]
    return {};
  LscDescriptor64 d;
  d.opcode = static_cast<uint8_t>(desc & 0x3Fu);
  if (cmask_opcode(d.opcode)) {
    d.cmask = static_cast<uint8_t>((desc >> 7) & 0xFu);
  } else {
    d.elements = lsc_vector_elements(static_cast<uint8_t>((desc >> 7) & 7u));
    d.transpose = (desc >> 10) & 1u;
  }
  d.data_size = static_cast<uint8_t>((desc >> 11) & 7u);
  d.addr_type_size = static_cast<uint8_t>((desc >> 14) & 3u);
  d.cache = static_cast<uint8_t>((desc >> 16) & 0xFu);
  if (lsc64_stateless(sfid, d.addr_type_size)) {
    d.global_offset = sign_extend(desc >> 22, 22);
  } else {
    d.surface_index = static_cast<uint8_t>((desc >> 22) & 0x1Fu);
    d.global_offset = sign_extend(desc >> 27, 17);
  }
  d.index_scale = static_cast<uint8_t>((desc >> 44) & 3u);
  // Whatever does not re-encode to the same bits is not a descriptor this unit writes.
  const Optional<uint64_t> back = lsc_descriptor64(Generation::Xe3P, sfid, d);
  if (!back.has_value() || back.value() != desc) [[unlikely]]
    return {};
  return d;
}

Optional<uint64_t> lsc_typed_descriptor64(Generation g, const LscTyped64& d) {
  const Optional<LscOpClass> cls = lsc_op_class(g, d.opcode);
  if (!has_sendg(g) || !cls.has_value()) [[unlikely]]
    return {};
  const LscOpClass c = cls.value();
  const bool quad = c == LscOpClass::LoadCmask || c == LscOpClass::StoreCmask;
  if (!(quad || c == LscOpClass::Atomic)) [[unlikely]]
    return {};
  // Quad loads and stores: a channel mask and the surface type hint (0 to 6); atomics: one element of the given data size.
  if ((quad ? (d.cmask == 0 || d.cmask > 15 || d.data_size_or_hint > 6) : (d.cmask != 0 || d.data_size_or_hint > e::kLscDataSizeD16bf32)) ||
      d.cache > 15 || d.surface_index > 31 || !signed_fits(d.offset_r, 4) || !signed_fits(d.offset_v, 4) || !signed_fits(d.offset_u, 4) ||
      !lsc_cache_valid(g, store_like(c), d.cache)) [[unlikely]]
    return {};
  return uint64_t(d.opcode) | (uint64_t(d.cmask) << 7) | (uint64_t(d.data_size_or_hint) << 11) | (d.half_address ? 1ull << 14 : 0) |
         (d.half_return ? 1ull << 15 : 0) | (uint64_t(d.cache) << 16) | (uint64_t(d.surface_index) << 22) |
         (field(d.offset_r, 4) << 30) | (field(d.offset_v, 4) << 34) | (field(d.offset_u, 4) << 38);
}

Optional<LscTyped64> parse_lsc_typed_descriptor64(uint64_t desc) {
  LscTyped64 d;
  d.opcode = static_cast<uint8_t>(desc & 0x3Fu);
  d.cmask = static_cast<uint8_t>((desc >> 7) & 0xFu);
  d.data_size_or_hint = static_cast<uint8_t>((desc >> 11) & 7u);
  d.half_address = (desc >> 14) & 1u;
  d.half_return = (desc >> 15) & 1u;
  d.cache = static_cast<uint8_t>((desc >> 16) & 0xFu);
  d.surface_index = static_cast<uint8_t>((desc >> 22) & 0x1Fu);
  d.offset_r = static_cast<int8_t>(sign_extend(desc >> 30, 4));
  d.offset_v = static_cast<int8_t>(sign_extend(desc >> 34, 4));
  d.offset_u = static_cast<int8_t>(sign_extend(desc >> 38, 4));
  const Optional<uint64_t> back = lsc_typed_descriptor64(Generation::Xe3P, d);
  if (!back.has_value() || back.value() != desc) [[unlikely]]
    return {};
  return d;
}

Optional<uint64_t> lsc_block2d_descriptor64(Generation g, uint8_t sfid, const LscBlock2d64& d) {
  if (!has_sendg(g) || (sfid != e::kSfidUgm && sfid != e::kSfidTgm) || d.data_size > e::kLscDataSizeD16bf32 || d.cache > 15 ||
      (d.vnni && d.store) || !signed_fits(d.x_offset, 12) || !signed_fits(d.y_offset, 12) || !lsc_cache_valid(g, d.store, d.cache))
      [[unlikely]]
    return {};
  // UGM blocks use "flat A64 with A64 index", TGM blocks "stateful A32 index".
  const uint64_t ats = sfid == e::kSfidUgm ? e::kLscAddrTypeSizeFlatA64A64Index : e::kLscAddrTypeSizeStatefulA32Index;
  const uint64_t op = d.store ? e::kLscOpStore2dBlock : e::kLscOpLoad2dBlock;
  return op | (d.vnni ? 1ull << 9 : 0) | (d.transpose ? 1ull << 10 : 0) | (uint64_t(d.data_size) << 11) | (ats << 14) |
         (uint64_t(d.cache) << 16) | (field(d.x_offset, 12) << 22) | (field(d.y_offset, 12) << 34);
}

Optional<LscBlock2d64> parse_lsc_block2d_descriptor64(uint8_t sfid, uint64_t desc) {
  LscBlock2d64 d;
  const uint64_t op = desc & 0x3Fu;
  if (op != e::kLscOpStore2dBlock && op != e::kLscOpLoad2dBlock) [[unlikely]]
    return {};
  d.store = op == e::kLscOpStore2dBlock;
  d.vnni = (desc >> 9) & 1u;
  d.transpose = (desc >> 10) & 1u;
  d.data_size = static_cast<uint8_t>((desc >> 11) & 7u);
  d.cache = static_cast<uint8_t>((desc >> 16) & 0xFu);
  d.x_offset = static_cast<int16_t>(sign_extend(desc >> 22, 12));
  d.y_offset = static_cast<int16_t>(sign_extend(desc >> 34, 12));
  const Optional<uint64_t> back = lsc_block2d_descriptor64(Generation::Xe3P, sfid, d);
  if (!back.has_value() || back.value() != desc) [[unlikely]]
    return {};
  return d;
}

Optional<uint64_t> lsc_fence_descriptor64(Generation g, const LscFence& f) {
  if (!has_sendg(g) || !lsc_sfid(g, f.sfid) || f.scope > e::kLscFenceSystemAcquire || f.flush > e::kLscFlushTypeNone6 || f.route_to_lsc)
      [[unlikely]]
    return {};
  return uint64_t(e::kLscOpFence) | (uint64_t(lsc_fence_flush(f)) << 8) | (uint64_t(f.scope) << 11);
}

}  // namespace hardware::intel_eu
