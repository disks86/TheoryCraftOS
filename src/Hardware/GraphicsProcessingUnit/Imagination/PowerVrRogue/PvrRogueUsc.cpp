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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueUsc.hpp"

namespace hardware::pvr_rogue {

using namespace usc_isa;

ArrayView<const FieldDef> usc_fields(BitSet set) {
  switch (set) {
    case BitSet::kIgrpHdr: return ArrayView<const FieldDef>(kIgrpHdrFields);
    case BitSet::kSrc: return ArrayView<const FieldDef>(kSrcFields);
    case BitSet::kIss: return ArrayView<const FieldDef>(kIssFields);
    case BitSet::kDst: return ArrayView<const FieldDef>(kDstFields);
    case BitSet::kMain: return ArrayView<const FieldDef>(kMainFields);
    case BitSet::kBackend: return ArrayView<const FieldDef>(kBackendFields);
    case BitSet::kBitwise: return ArrayView<const FieldDef>(kBitwiseFields);
    case BitSet::kCtrl: return ArrayView<const FieldDef>(kCtrlFields);
  }
  return ArrayView<const FieldDef>();
}

ArrayView<const VariantDef> usc_variants(BitSet set) {
  switch (set) {
    case BitSet::kIgrpHdr: return ArrayView<const VariantDef>(kIgrpHdrVariants);
    case BitSet::kSrc: return ArrayView<const VariantDef>(kSrcVariants);
    case BitSet::kIss: return ArrayView<const VariantDef>(kIssVariants);
    case BitSet::kDst: return ArrayView<const VariantDef>(kDstVariants);
    case BitSet::kMain: return ArrayView<const VariantDef>(kMainVariants);
    case BitSet::kBackend: return ArrayView<const VariantDef>(kBackendVariants);
    case BitSet::kBitwise: return ArrayView<const VariantDef>(kBitwiseVariants);
    case BitSet::kCtrl: return ArrayView<const VariantDef>(kCtrlVariants);
  }
  return ArrayView<const VariantDef>();
}

namespace {

constexpr uint32_t width_mask(uint32_t bits) { return bits >= 32 ? 0xFFFFFFFFu : (1u << bits) - 1; }

// The stored value spread over the field's pieces, the first piece taking the most significant bits.
void put_field(const FieldDef& field, uint32_t stored, uint8_t* bytes) {
  uint32_t remaining = field.bits;
  for (uint32_t i = 0; i < field.piece_count; ++i) {
    const Piece& p = field.pieces[i];
    const uint32_t width = uint32_t(p.high) - p.low + 1;
    remaining -= width;
    const uint32_t chunk = (stored >> remaining) & width_mask(width);
    const uint8_t mask = static_cast<uint8_t>(width_mask(width) << p.low);
    bytes[p.byte] = static_cast<uint8_t>((bytes[p.byte] & ~mask) | ((chunk << p.low) & mask));
  }
}

uint32_t get_field(const FieldDef& field, const uint8_t* bytes) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < field.piece_count; ++i) {
    const Piece& p = field.pieces[i];
    const uint32_t width = uint32_t(p.high) - p.low + 1;
    value = (value << width) | ((bytes[p.byte] >> p.low) & width_mask(width));
  }
  return value;
}

uint32_t last_byte(const FieldDef& field) {
  uint32_t last = 0;
  for (uint32_t i = 0; i < field.piece_count; ++i) last = field.pieces[i].byte > last ? field.pieces[i].byte : last;
  return last;
}

}  // namespace

bool usc_store_value(const FieldDef& field, uint32_t decoded, uint32_t* stored) {
  uint32_t value = decoded;
  switch (field.encoding) {
    case Encoding::Plain:
      break;
    case Encoding::PosInc:   // 1..4 as 0..3
      if (decoded < 1 || decoded > 4) [[unlikely]] return false;
      value = decoded - 1;
      break;
    case Encoding::PosWrap:   // 1..16, 16 as 0
      if (decoded < 1 || decoded > 16) [[unlikely]] return false;
      value = decoded % 16;
      break;
    case Encoding::Offset31:   // an even 32-bit value >> 1
      if (decoded & 1) [[unlikely]] return false;
      value = decoded >> 1;
      break;
    case Encoding::Mul4:   // a multiple of 4 >> 2
      if (decoded & 3) [[unlikely]] return false;
      value = decoded >> 2;
      break;
  }
  if (value > width_mask(field.bits)) [[unlikely]] return false;
  *stored = value;
  return true;
}

UscStatus usc_pack(BitSet set, uint32_t variant, ArrayView<const UscValue> values, UscPart* out) {
  const ArrayView<const FieldDef> fields = usc_fields(set);
  const ArrayView<const VariantDef> variants = usc_variants(set);
  if (variant >= variants.size()) [[unlikely]] return UscStatus::Invalid;
  const VariantDef& v = variants[variant];
  if (!v.usable) [[unlikely]] return UscStatus::Unusable;
  if (v.bytes > kUscMaxPartBytes) [[unlikely]] return UscStatus::Invalid;
  UscPart part;
  part.length = v.bytes;
  for (const UscValue& value : values) {
    if (value.field >= fields.size()) [[unlikely]] return UscStatus::Invalid;
    if (((v.free_mask[value.field / 64] >> (value.field % 64)) & 1) == 0) [[unlikely]] return UscStatus::Invalid;
    const FieldDef& field = fields[value.field];
    uint32_t stored = 0;
    if (!usc_store_value(field, value.value, &stored)) [[unlikely]] return UscStatus::Invalid;
    put_field(field, stored, part.bytes);
  }
  for (uint32_t i = 0; i < v.fixed_count; ++i) {
    const FixedValue& fixed = v.fixed[i];
    if (fixed.field >= fields.size()) [[unlikely]] return UscStatus::Invalid;
    put_field(fields[fixed.field], fixed.value, part.bytes);
  }
  *out = part;
  return UscStatus::Ok;
}

bool usc_unpack(BitSet set, uint32_t field_index, ArrayView<const uint8_t> part, uint32_t* value) {
  const ArrayView<const FieldDef> fields = usc_fields(set);
  if (field_index >= fields.size()) [[unlikely]] return false;
  const FieldDef& field = fields[field_index];
  if (last_byte(field) >= part.size()) [[unlikely]] return false;
  const uint32_t stored = get_field(field, part.data());
  switch (field.encoding) {
    case Encoding::Plain: *value = stored; break;
    case Encoding::PosInc: *value = stored + 1; break;
    case Encoding::PosWrap: *value = stored == 0 ? 16 : stored; break;
    case Encoding::Offset31: *value = stored << 1; break;
    case Encoding::Mul4: *value = stored << 2; break;
  }
  return true;
}

// ---- Instruction groups ------------------------------------------------------------------------------------------------------------------------

namespace {

struct GroupLayout {
  uint32_t header = 0;      // header bytes
  uint32_t body = 0;        // header + phases + sources + ISS + destinations
  uint32_t total = 0;       // body + word padding (even)
  uint32_t da = 0;
  uint32_t org = 0;         // oporg (main) or opcnt (bitwise)
  bool brief = false;
};

constexpr bool present(const UscGroup& g, uint32_t phase) { return g.phase_present[phase]; }

[[nodiscard]] bool layout_group(const UscGroup& g, GroupLayout* out) {
  GroupLayout l;
  uint32_t phase_bytes[kUscPhases] = {};
  bool any = false;
  for (uint32_t p = 0; p < kUscPhases; ++p) {
    if (!present(g, p)) {
      if (g.phases[p].length != 0) [[unlikely]] return false;   // bytes for a phase that is not there
      continue;
    }
    any = true;
    phase_bytes[p] = g.phases[p].length;
  }
  if (!any) [[unlikely]] return false;
  if (g.repeat < 1 || g.repeat > 4) [[unlikely]] return false;

  switch (g.kind) {
    case UscGroupKind::Main: {
      const bool p0 = present(g, 0), p1 = present(g, 1), p2 = present(g, 2) || present(g, 3) || present(g, 4), be = present(g, 5);
      // The organisations the header can name (oporg).
      const uint32_t key = (p0 ? 8u : 0u) | (p1 ? 4u : 0u) | (p2 ? 2u : 0u) | (be ? 1u : 0u);
      switch (key) {
        case 0b1000: l.org = static_cast<uint32_t>(Oporg::kP0); break;
        case 0b0010: l.org = static_cast<uint32_t>(Oporg::kP2); break;
        case 0b0001: l.org = static_cast<uint32_t>(Oporg::kBe); break;
        case 0b1100: l.org = static_cast<uint32_t>(Oporg::kP0P1); break;
        case 0b1010: l.org = static_cast<uint32_t>(Oporg::kP0P2); break;
        case 0b1110: l.org = static_cast<uint32_t>(Oporg::kP0P1P2); break;
        case 0b1011: l.org = static_cast<uint32_t>(Oporg::kP0P2Be); break;
        case 0b1111: l.org = static_cast<uint32_t>(Oporg::kP0P1P2Be); break;
        default: return false;
      }
      l.brief = !g.end && !g.atom && g.repeat == 1 && (g.cc == Cc::kE1Zx || g.cc == Cc::kE1Z1);
      l.header = l.brief ? 2 : 3;
      l.da = l.header;
      for (uint32_t p = 2; p < kUscPhases; ++p) l.da += phase_bytes[p];
      break;
    }
    case UscGroupKind::Bitwise: {
      if (present(g, 3) || present(g, 4) || present(g, 5)) [[unlikely]] return false;
      l.org = (present(g, 0) ? static_cast<uint32_t>(Opcnt::kP0) : 0u) | (present(g, 1) ? static_cast<uint32_t>(Opcnt::kP1) : 0u) |
              (present(g, 2) ? static_cast<uint32_t>(Opcnt::kP2) : 0u);
      l.header = 3;
      l.da = l.header;
      for (uint32_t p = 0; p < kUscPhases; ++p) l.da += phase_bytes[p];
      break;
    }
    case UscGroupKind::Control: {
      for (uint32_t p = 1; p < kUscPhases; ++p) {
        if (present(g, p)) [[unlikely]] return false;
      }
      if (!present(g, 0)) [[unlikely]] return false;
      l.header = 3;
      const bool none = g.lower_sources.length == 0 && g.upper_sources.length == 0 && g.destinations.length == 0;
      l.da = none ? 0 : l.header + phase_bytes[0];
      break;
    }
    default:
      return false;
  }
  if (l.da > 15) [[unlikely]] return false;   // a 4-bit field

  l.body = l.header + g.lower_sources.length + g.upper_sources.length + g.iss.length + g.destinations.length;
  for (uint32_t bytes : phase_bytes) l.body += bytes;
  l.total = l.body + (l.body & 1);
  if (l.total > kUscMaxGroupBytes) [[unlikely]] return false;
  *out = l;
  return true;
}

[[nodiscard]] UscStatus pack_header(const UscGroup& g, const GroupLayout& l, uint32_t total, UscPart* out) {
  const uint32_t units = total / 2;
  UscValue values[12];
  uint32_t n = 0;
  values[n++] = usc_value(IgrpHdrField::kDa, l.da);
  values[n++] = usc_value(IgrpHdrField::kLength, units);
  values[n++] = usc_value(IgrpHdrField::kOlchk, g.olchk ? 1u : 0u);
  values[n++] = usc_value(IgrpHdrField::kW1p, g.w1p ? 1u : 0u);
  values[n++] = usc_value(IgrpHdrField::kW0p, g.w0p ? 1u : 0u);
  switch (g.kind) {
    case UscGroupKind::Main:
      values[n++] = usc_value(IgrpHdrField::kOporg, l.org);
      if (l.brief) {
        values[n++] = usc_value(IgrpHdrField::kCc1, g.cc);
        return usc_pack(BitSet::kIgrpHdr, IgrpHdrVariant::kMainBrief, ArrayView<const UscValue>(values, n), out);
      }
      values[n++] = usc_value(IgrpHdrField::kCc, g.cc);
      values[n++] = usc_value(IgrpHdrField::kEnd, g.end ? 1u : 0u);
      values[n++] = usc_value(IgrpHdrField::kAtom, g.atom ? 1u : 0u);
      values[n++] = usc_value(IgrpHdrField::kRpt, g.repeat);
      return usc_pack(BitSet::kIgrpHdr, IgrpHdrVariant::kMain, ArrayView<const UscValue>(values, n), out);
    case UscGroupKind::Bitwise:
      values[n++] = usc_value(IgrpHdrField::kOpcnt, l.org);
      values[n++] = usc_value(IgrpHdrField::kCc, g.cc);
      values[n++] = usc_value(IgrpHdrField::kEnd, g.end ? 1u : 0u);
      values[n++] = usc_value(IgrpHdrField::kAtom, g.atom ? 1u : 0u);
      values[n++] = usc_value(IgrpHdrField::kRpt, g.repeat);
      return usc_pack(BitSet::kIgrpHdr, IgrpHdrVariant::kBitwise, ArrayView<const UscValue>(values, n), out);
    case UscGroupKind::Control:
      values[n++] = usc_value(IgrpHdrField::kCc, g.cc);
      values[n++] = usc_value(IgrpHdrField::kMiscctl, g.miscctl);
      values[n++] = usc_value(IgrpHdrField::kCtrlop, g.ctrlop);
      return usc_pack(BitSet::kIgrpHdr, IgrpHdrVariant::kControl, ArrayView<const UscValue>(values, n), out);
  }
  return UscStatus::Invalid;
}

constexpr uint32_t align_pad(uint32_t value) { return (kUscIcacheAlign - value % kUscIcacheAlign) % kUscIcacheAlign; }

}  // namespace

UscStatus usc_assemble(ArrayView<const UscGroup> groups, ArrayView<uint8_t> out, UscAssembly* result) {
  if (groups.size() == 0) [[unlikely]] return UscStatus::Invalid;
  // Pass 1: lengths, the offset of the last group and the two alignment paddings.
  uint32_t offset = 0, last_offset = 0, last_total = 0;
  for (uint32_t i = 0; i < groups.size(); ++i) {
    GroupLayout l;
    if (!layout_group(groups[i], &l)) [[unlikely]] return UscStatus::Invalid;
    last_offset = offset;
    last_total = l.total;
    offset += l.total;
  }
  const uint32_t pad_last = align_pad(last_total);          // the program ends aligned
  const uint32_t pad_penultimate = align_pad(last_offset);  // the last group starts aligned (0 for one group)
  const uint64_t size = uint64_t{offset} + pad_last + pad_penultimate;
  if (size > out.size()) [[unlikely]] return UscStatus::NoSpace;

  // Pass 2: write.
  uint32_t at = 0;
  for (uint32_t i = 0; i < groups.size(); ++i) {
    const UscGroup& g = groups[i];
    GroupLayout l;
    if (!layout_group(g, &l)) [[unlikely]] return UscStatus::Invalid;
    const uint32_t extra = (i + 1 == groups.size()) ? pad_last : (i + 2 == groups.size() ? pad_penultimate : 0);
    const uint32_t total = l.total + extra;
    if (total > kUscMaxGroupBytes) [[unlikely]] return UscStatus::Invalid;
    UscPart header;
    const UscStatus status = pack_header(g, l, total, &header);
    if (status != UscStatus::Ok) [[unlikely]] return status;
    if (header.length != l.header) [[unlikely]] return UscStatus::Invalid;
    auto put = [&](const UscPart& part) {
      for (uint32_t k = 0; k < part.length; ++k) out[at++] = part.bytes[k];
    };
    put(header);
    for (uint32_t p = kUscPhases; p-- > 0;) {
      if (g.phase_present[p]) put(g.phases[p]);
    }
    put(g.lower_sources);
    put(g.upper_sources);
    put(g.iss);
    put(g.destinations);
    if (l.body & 1) out[at++] = 0xFF;
    if (extra != 0) {
      out[at++] = static_cast<uint8_t>(0xF0 | (extra / 2));
      for (uint32_t k = 1; k < extra; ++k) out[at++] = 0xFF;
    }
  }
  result->bytes = at;
  result->groups = static_cast<uint32_t>(groups.size());
  return UscStatus::Ok;
}

}  // namespace hardware::pvr_rogue
