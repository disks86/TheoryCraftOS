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

#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompaction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuCompactionTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuTypes.hpp"

namespace hardware::intel_eu {

namespace {

namespace c = compaction;
namespace L = fields::legacy;
namespace G9 = fields::gen9;
namespace G12 = fields::gen12;
namespace X2 = fields::xe2;
namespace X3 = fields::xe3p;

constexpr Field bits(uint8_t hi, uint8_t lo) { return Field{1, {{hi, lo}}}; }

// A field stored as it is: `native` bits of the 128-bit word in `compact` bits of the 64-bit one.
struct Direct {
  Field native, compact;
};

// Where the indices and the direct fields of one family sit. Before Gen12 one table serves both sources (its key_source1 is source 1's).
struct Layout {
  const c::Table* control;
  const c::Table* datatype;
  const c::Table* datatype_two;      // Xe3P: the two-source variant (datatype is then the one-source one)
  const c::Table* subreg;
  const c::Table* src0;
  const c::Table* src1;              // null before Gen12: src0's table with key_source1
  Field i_control, i_datatype, i_subreg, i_src0, i_src1;
  Direct src1_reg;                   // replaced by the immediate when there is one
  const Direct* direct;
  uint32_t direct_count;
  bool xe;                           // Gen12 and later: the 12-bit immediate rule
  // Three sources (Gen8 and later); dpas_* on Xe2 and later.
  const c::Table* t_control;
  const c::Table* t_source;
  const c::Table* t_subreg;
  const c::Table* d_control;
  const c::Table* d_source;
  Field i3_control, i3_source, i3_subreg;
  const Direct* direct3;
  uint32_t direct3_count;
};

// --- Before Gen12 -----------------------------------------------------------------------------------------------------------------------

// G45 to Gen11 share the compacted word (Encoding companion); the native positions below are the same on every generation of that range.
constexpr Direct kPreDirect[] = {
    {bits(6, 0), bits(6, 0)},        // opcode
    {bits(30, 30), bits(7, 7)},      // debug
    {bits(27, 24), bits(27, 24)},    // condition modifier
    {bits(28, 28), bits(23, 23)},    // accumulator write (Gen6+), mask control ex (G45, Gen5)
    {bits(60, 53), bits(47, 40)},    // destination register
    {bits(76, 69), bits(55, 48)},    // source 0 register
};
// Gen6 and older add the flag subregister (native 89, compact 28).
constexpr Direct kPreDirectFlag[] = {
    {bits(6, 0), bits(6, 0)},     {bits(30, 30), bits(7, 7)},   {bits(27, 24), bits(27, 24)}, {bits(28, 28), bits(23, 23)},
    {bits(60, 53), bits(47, 40)}, {bits(76, 69), bits(55, 48)}, {bits(89, 89), bits(28, 28)},
};
constexpr Direct kPreSrc1Reg{bits(108, 101), bits(63, 56)};
// Three sources, Gen8 to Gen11: the low 7 bits of each register number (the top bit of the sources is in the source key), the 3-bit
// subregisters, the replicate controls, saturate and debug.
constexpr Direct kPreDirect3[] = {
    {bits(6, 0), bits(6, 0)},       {bits(30, 30), bits(30, 30)},   {bits(31, 31), bits(31, 31)},   {bits(62, 56), bits(18, 12)},
    {bits(82, 76), bits(49, 43)},   {bits(103, 97), bits(56, 50)},  {bits(124, 118), bits(63, 57)}, {bits(75, 73), bits(36, 34)},
    {bits(96, 94), bits(39, 37)},   {bits(117, 115), bits(42, 40)}, {bits(64, 64), bits(28, 28)},   {bits(85, 85), bits(32, 32)},
    {bits(106, 106), bits(33, 33)},
};

constexpr Field kPreControl = bits(12, 8), kPreDatatype = bits(17, 13), kPreSubreg = bits(22, 18), kPreSrc0 = bits(34, 30),
                kPreSrc1 = bits(39, 35), kPre3Control = bits(9, 8), kPre3Source = bits(11, 10);

constexpr Layout pre_layout(const c::Table& control, const c::Table& datatype, const c::Table& subreg, const c::Table& src, bool flag,
                            const c::Table* t_control, const c::Table* t_source, bool three) {
  return Layout{&control, &datatype, nullptr, &subreg, &src, nullptr, kPreControl, kPreDatatype, kPreSubreg, kPreSrc0, kPreSrc1,
                kPreSrc1Reg, flag ? kPreDirectFlag : kPreDirect, flag ? 7u : 6u, false,
                t_control, t_source, nullptr, nullptr, nullptr, kPre3Control, kPre3Source, Field{},
                three ? kPreDirect3 : nullptr, three ? uint32_t(sizeof(kPreDirect3) / sizeof(Direct)) : 0u};
}

constexpr Layout kG45Layout = pre_layout(c::kG45ControlIndex, c::kG45Datatype, c::kG45Subreg, c::kG45SrcIndex, true, nullptr, nullptr, false);
constexpr Layout kGen6Layout = pre_layout(c::kGfx6ControlIndex, c::kGfx6Datatype, c::kGfx6Subreg, c::kGfx6SrcIndex, true, nullptr, nullptr, false);
constexpr Layout kGen7Layout = pre_layout(c::kGfx7ControlIndex, c::kGfx7Datatype, c::kGfx7Subreg, c::kGfx7SrcIndex, false, nullptr, nullptr, false);
constexpr Layout kGen8Layout = pre_layout(c::kGfx8ControlIndexGen8, c::kGfx8DatatypeGen8, c::kGfx8SubregGen8, c::kGfx8SrcIndexGen8, false,
                                          &c::kGfx8ThreeSrcControlIndexGen8, &c::kGfx8ThreeSrcSourceIndexGen8, true);
constexpr Layout kGen9Layout = pre_layout(c::kGfx8ControlIndex, c::kGfx8Datatype, c::kGfx8Subreg, c::kGfx8SrcIndex, false,
                                          &c::kGfx8ThreeSrcControlIndex, &c::kGfx8ThreeSrcSourceIndex, true);
constexpr Layout kGen11Layout = pre_layout(c::kGfx8ControlIndex, c::kGfx11Datatype, c::kGfx8Subreg, c::kGfx8SrcIndex, false,
                                           &c::kGfx8ThreeSrcControlIndex, &c::kGfx8ThreeSrcSourceIndex, true);

// --- Gen12 and Gen12.5 ------------------------------------------------------------------------------------------------------------------

constexpr Direct kGen12Direct[] = {
    {bits(6, 0), bits(6, 0)}, {bits(30, 30), bits(7, 7)}, {bits(15, 8), bits(15, 8)}, {bits(63, 56), bits(23, 16)}, {bits(79, 72), bits(47, 40)},
};
constexpr Direct kGen12Direct3[] = {
    {bits(6, 0), bits(6, 0)},       {bits(30, 30), bits(7, 7)},     {bits(15, 8), bits(15, 8)},     {bits(63, 56), bits(23, 16)},
    {bits(79, 72), bits(47, 40)},   {bits(111, 104), bits(63, 56)}, {bits(127, 120), bits(55, 48)},
};
constexpr Direct kXeSrc1Reg{bits(111, 104), bits(63, 56)};

constexpr Layout kGen12Layout{&c::kGfx12ControlIndex, &c::kGfx12Datatype, nullptr, &c::kGfx12Subreg, &c::kGfx12Src0Index, &c::kGfx12Src1Index,
                              G12::kCompactControlIndex, G12::kCompactDatatypeIndex, G12::kCompactSubregIndex, G12::kCompactSrc0Index,
                              G12::kCompactSrc1Index, kXeSrc1Reg, kGen12Direct, 5, true,
                              &c::kGfx12ThreeSrcControlIndex, &c::kGfx12ThreeSrcSourceIndex, &c::kGfx12ThreeSrcSubreg, nullptr, nullptr,
                              G12::kCompactThreeSrcControlIndex, G12::kCompactThreeSrcSourceIndex, G12::kCompactThreeSrcSubregIndex,
                              kGen12Direct3, 7};
constexpr Layout kGen125Layout{&c::kGfx12ControlIndex, &c::kGfx12Datatype, nullptr, &c::kGfx12Subreg, &c::kXehpSrc0Index, &c::kXehpSrc1Index,
                               G12::kCompactControlIndex, G12::kCompactDatatypeIndex, G12::kCompactSubregIndex, G12::kCompactSrc0Index,
                               G12::kCompactSrc1Index, kXeSrc1Reg, kGen12Direct, 5, true,
                               &c::kXehpThreeSrcControlIndex, &c::kXehpThreeSrcSourceIndex, &c::kGfx12ThreeSrcSubreg, nullptr, nullptr,
                               G12::kCompactThreeSrcControlIndex, G12::kCompactThreeSrcSourceIndex, G12::kCompactThreeSrcSubregIndex,
                               kGen12Direct3, 7};

// --- Xe2 and later ----------------------------------------------------------------------------------------------------------------------

constexpr Direct kXe2Direct[] = {
    {bits(6, 0), bits(6, 0)}, {bits(30, 30), bits(7, 7)}, {bits(17, 8), bits(17, 8)}, {bits(63, 56), bits(39, 32)}, {bits(79, 72), bits(47, 40)},
};
constexpr Direct kXe2Direct3[] = {
    {bits(6, 0), bits(6, 0)},       {bits(30, 30), bits(7, 7)},     {bits(17, 8), bits(17, 8)},     {bits(63, 56), bits(39, 32)},
    {bits(79, 72), bits(47, 40)},   {bits(111, 104), bits(63, 56)}, {bits(127, 120), bits(55, 48)},
};

constexpr Layout kXe2Layout{&c::kXe2ControlIndex, &c::kXe2Datatype, nullptr, &c::kXe2Subreg, &c::kXe2Src0Index, &c::kXe2Src1Index,
                            X2::kCompactControlIndex, X2::kCompactDatatypeIndex, X2::kCompactSubregIndex, X2::kCompactSrc0Index,
                            X2::kCompactSrc1Index, kXeSrc1Reg, kXe2Direct, 5, true,
                            &c::kXe2ThreeSrcControlIndex, &c::kXe2ThreeSrcSourceIndex, &c::kXe2ThreeSrcSubreg,
                            &c::kXe2ThreeSrcDpasControlIndex, &c::kXe2ThreeSrcDpasSourceIndex,
                            X2::kCompactThreeSrcControlIndex, X2::kCompactThreeSrcSourceIndex, X2::kCompactThreeSrcSubregIndex,
                            kXe2Direct3, 7};
constexpr Layout kXe3pLayout{&c::kXe3pControlIndex, &c::kXe3p1srcDatatype, &c::kXe3p2srcDatatype, &c::kXe3pSubreg, &c::kXe3pSrc0Index,
                             &c::kXe3pSrc1Index, X3::kCompactControlIndex, X3::kCompactDatatypeIndex, X3::kCompactSubregIndex,
                             X3::kCompactSrc0Index, X3::kCompactSrc1Index, kXeSrc1Reg, kXe2Direct, 5, true,
                             &c::kXe3pThreeSrcControlIndex, &c::kXe3pThreeSrcSourceIndex, &c::kXe3pThreeSrcSubregIndex,
                             &c::kXe3pThreeSrcDpasControlIndex, &c::kXe3pThreeSrcDpasSourceIndex,
                             X3::kCompactThreeSrcControlIndex, X3::kCompactThreeSrcSourceIndex, X3::kCompactThreeSrcSubregIndex,
                             kXe2Direct3, 7};

const Layout* layout_of(Generation g) {
  switch (g) {
    case Generation::G45:
    case Generation::Gen5: return &kG45Layout;
    case Generation::Gen6: return &kGen6Layout;
    case Generation::Gen7:
    case Generation::Gen7_5: return &kGen7Layout;
    case Generation::Gen8: return &kGen8Layout;
    case Generation::Gen9: return &kGen9Layout;
    case Generation::Gen11: return &kGen11Layout;
    case Generation::Gen12: return &kGen12Layout;
    case Generation::Gen12_5: return &kGen125Layout;
    case Generation::Xe2:
    case Generation::Xe3: return &kXe2Layout;
    case Generation::Xe3P: return &kXe3pLayout;
    default: return nullptr;
  }
}

// --- Helpers ----------------------------------------------------------------------------------------------------------------------------

// The key a table entry stands for: Cherryview's longer three-source keys on Gen8 when the device has them.
const Field& table_key(const DeviceTraits& device, const c::Table& t, bool source1) {
  if (source1) return t.key_source1;
  if (device.cherryview_three_source_compaction && t.key_cherryview.present()) return t.key_cherryview;
  return t.key;
}

// The key bits whose native bit is free: set in `free_bits` (bits of the immediate, which the immediate rule rebuilds, or fields the
// instruction does not use). They match any table entry.
uint64_t free_key_mask(const Field& key, const Word128& free_bits) {
  uint64_t mask = 0;
  uint32_t position = 0;
  for (int32_t i = static_cast<int32_t>(key.count) - 1; i >= 0; --i) {
    const fields::BitRange r = key.parts[i];
    for (uint32_t b = r.lo; b <= r.hi; ++b, ++position) {
      if (free_bits.bit(b) && position < 64) mask |= uint64_t(1) << position;
    }
  }
  return mask;
}

[[nodiscard]] bool apply_table(const DeviceTraits& device, const c::Table& t, bool source1, uint64_t index, Word128& native) {
  if (index >= t.entries) [[unlikely]]
    return false;
  const Field& key = table_key(device, t, source1);
  return set_field(native, key, t.values[index] & low_mask(key.width()));
}

[[nodiscard]] Optional<uint32_t> find_entry(const DeviceTraits& device, const c::Table& t, bool source1, const Word128& native,
                                          const Word128& free_bits) {
  const Field& key = table_key(device, t, source1);
  const uint64_t keep = ~free_key_mask(key, free_bits) & low_mask(key.width());
  const uint64_t wanted = get_field(native, key) & keep;
  for (uint32_t i = 0; i < t.entries; ++i) {
    if ((t.values[i] & keep) == wanted) return i;
  }
  return {};
}

[[nodiscard]] bool copy_directs(const Direct* d, uint32_t count, const Word128& from, Word128& to, bool to_compact) {
  for (uint32_t i = 0; i < count; ++i) {
    const Field& src = to_compact ? d[i].native : d[i].compact;
    const Field& dst = to_compact ? d[i].compact : d[i].native;
    if (!set_field(to, dst, get_field(from, src))) [[unlikely]]
      return false;
  }
  return true;
}

bool is_three_source(Mnemonic m) {
  const Format f = format_of(m);
  return f == Format::ThreeSources || f == Format::Dpas;
}

// Which source of a one- or two-source native word is an immediate, and its type. Empty when none is (or the type code is unknown).
struct ImmediateInfo {
  bool present = false;
  Optional<Type> type;
};

ImmediateInfo immediate_info(Generation g, const Word128& w, bool two_sources) {
  ImmediateInfo info;
  const EncodingFamily family = encoding_family(g);
  if (family == EncodingFamily::Legacy || family == EncodingFamily::PreXe) {
    constexpr uint64_t kImmediateFile = 3;
    uint64_t f0, f1, t0, t1;
    if (family == EncodingFamily::Legacy) {
      const fields::LegacyColumn col = generation_info(g).legacy_column;
      f0 = get_field(w, L::kSrc0RegFile.at(col));
      f1 = get_field(w, L::kSrc1RegFile.at(col));
      t0 = get_field(w, L::kSrc0RegHwType.at(col));
      t1 = get_field(w, L::kSrc1RegHwType.at(col));
    } else {
      f0 = get_field(w, G9::kSrc0File);
      f1 = get_field(w, G9::kSrc1File);
      t0 = get_field(w, G9::kSrc0Type);
      t1 = get_field(w, G9::kSrc1Type);
    }
    const bool i0 = f0 == kImmediateFile, i1 = f1 == kImmediateFile;
    info.present = i0 || i1;
    if (info.present) info.type = immediate_type_from_code(g, static_cast<uint8_t>(i1 ? t1 : t0));
    return info;
  }
  // Gen12 and later: the "is immediate" bits 46 (source 0) and 47 (source 1).
  const bool i0 = w.bit(46), i1 = two_sources && w.bit(47);
  info.present = i0 || i1;
  if (!info.present) return info;
  uint8_t code;
  if (i0) {
    code = (g == Generation::Xe3P && two_sources) ? static_cast<uint8_t>((w.bits(39, 39) << 3) | w.bits(42, 40))
                                                  : static_cast<uint8_t>(w.bits(43, 40));
  } else {
    code = static_cast<uint8_t>(w.bits(91, 88));
  }
  info.type = immediate_type_from_code(g, code);
  return info;
}

bool two_source_format(Mnemonic m) {
  const Format f = format_of(m);
  return f != Format::OneSource && f != Format::Nop;
}

const c::Table& datatype_table(const Layout& l, Mnemonic m) {
  return (l.datatype_two && two_source_format(m)) ? *l.datatype_two : *l.datatype;
}

uint32_t sign_extend32(uint32_t value, uint32_t bits_count) {
  const uint32_t shift = 32u - bits_count;
  return static_cast<uint32_t>(static_cast<int32_t>(value << shift) >> shift);
}

bool writes_ip(Generation g, const Word128& w) {
  const fields::LegacyColumn col = generation_info(g).legacy_column;
  constexpr uint64_t kArchitectureFile = 0;
  return get_field(w, L::kDstRegFile.at(col)) == kArchitectureFile && get_field(w, L::kDstDaRegNr.at(col)) == arf::kIp;
}

}  // namespace

const char* compact_status_name(CompactStatus status) {
  switch (status) {
    case CompactStatus::Ok: return "ok";
    case CompactStatus::NotSupported: return "not supported";
    case CompactStatus::AlreadyCompacted: return "already compacted";
    case CompactStatus::Refused: return "refused";
    case CompactStatus::NoTableEntry: return "no table entry";
    case CompactStatus::ImmediateTooWide: return "immediate too wide";
    case CompactStatus::NotExact: return "not exact";
    case CompactStatus::UnknownOpcode: return "unknown opcode";
  }
  return "?";
}

const char* expand_status_name(ExpandStatus status) {
  switch (status) {
    case ExpandStatus::Ok: return "ok";
    case ExpandStatus::NotSupported: return "not supported";
    case ExpandStatus::NotCompacted: return "not compacted";
    case ExpandStatus::UnknownOpcode: return "unknown opcode";
    case ExpandStatus::BadIndex: return "bad index";
    case ExpandStatus::BadImmediate: return "bad immediate";
  }
  return "?";
}

// --- Immediates -------------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> compact_immediate(Generation g, Type type, uint32_t value) {
  if (!compaction_supported(g)) [[unlikely]]
    return {};
  if (type_size(type) == 8) [[unlikely]]
    return {};
  if (g < Generation::Gen12) {
    // 13 bits: the upper 20 bits equal bit 12.
    if (sign_extend32(value & 0x1FFFu, 13) != value) return {};
    return value & 0x1FFFu;
  }
  uint32_t c;
  switch (type) {
    case Type::F:
      c = value >> 20;
      break;
    case Type::HF:
      if ((value >> 16) != (value & 0xFFFFu)) return {};
      c = (value & 0xFFFFu) >> 4;
      break;
    case Type::UD: case Type::UV: case Type::V: case Type::VF:
      c = value & 0xFFFu;
      break;
    case Type::UW:
      if ((value >> 16) != (value & 0xFFFFu)) return {};
      c = value & 0xFFFu;
      break;
    case Type::D:
      c = value & 0xFFFu;
      break;
    case Type::W:
      if ((value >> 16) != (value & 0xFFFFu)) return {};
      c = value & 0xFFFu;
      break;
    default:
      return {};   // B, UB, BF and the 8-bit floats: never compacted
  }
  const Optional<uint32_t> back = expand_immediate(g, type, c);
  if (!back.has_value() || back.value() != value) return {};
  return c;
}

Optional<uint32_t> expand_immediate(Generation g, Type type, uint32_t c) {
  if (!compaction_supported(g) || type_size(type) == 8) [[unlikely]]
    return {};
  if (g < Generation::Gen12) {
    if (c > 0x1FFFu) [[unlikely]]
      return {};
    return sign_extend32(c, 13);
  }
  if (c > 0xFFFu) [[unlikely]]
    return {};
  switch (type) {
    case Type::F: return c << 20;
    case Type::HF: return replicate16(static_cast<uint16_t>(c << 4));
    case Type::UD: case Type::UV: case Type::V: case Type::VF: return c;
    case Type::UW: return replicate16(static_cast<uint16_t>(c));
    case Type::D: return sign_extend32(c, 12);
    case Type::W: return replicate16(static_cast<uint16_t>(sign_extend32(c, 12)));
    default: return {};
  }
}

// --- Words ------------------------------------------------------------------------------------------------------------------------------

ExpandStatus expand(const DeviceTraits& device, uint64_t compacted, Word128& native) {
  native = Word128{};
  const Generation g = device.generation;
  const Layout* l = layout_of(g);
  if (!compaction_supported(g) || !l) [[unlikely]]
    return ExpandStatus::NotSupported;
  Word128 w;
  w.qw[0] = compacted;
  if (!w.bit(29)) [[unlikely]]
    return ExpandStatus::NotCompacted;
  const Optional<Mnemonic> m = mnemonic_of(g, static_cast<uint8_t>(compacted & 0x7Fu));
  if (!m.has_value()) [[unlikely]]
    return ExpandStatus::UnknownOpcode;
  if (is_three_source(m.value())) {
    if (!l->t_control) [[unlikely]]
      return ExpandStatus::UnknownOpcode;
    const bool dpas = format_of(m.value()) == Format::Dpas && l->d_control;
    const c::Table& control = dpas ? *l->d_control : *l->t_control;
    const c::Table& source = dpas ? *l->d_source : *l->t_source;
    if (!apply_table(device, control, false, get_field(w, l->i3_control), native) ||
        !apply_table(device, source, false, get_field(w, l->i3_source), native) ||
        (l->t_subreg && !apply_table(device, *l->t_subreg, false, get_field(w, l->i3_subreg), native))) [[unlikely]]
      return ExpandStatus::BadIndex;
    if (!copy_directs(l->direct3, l->direct3_count, w, native, false)) [[unlikely]]
      return ExpandStatus::BadIndex;
    return ExpandStatus::Ok;
  }
  if (!apply_table(device, *l->control, false, get_field(w, l->i_control), native) ||
      !apply_table(device, datatype_table(*l, m.value()), false, get_field(w, l->i_datatype), native) ||
      !apply_table(device, *l->subreg, false, get_field(w, l->i_subreg), native) ||
      !apply_table(device, *l->src0, false, get_field(w, l->i_src0), native)) [[unlikely]]
    return ExpandStatus::BadIndex;
  if (!copy_directs(l->direct, l->direct_count, w, native, false)) [[unlikely]]
    return ExpandStatus::BadIndex;
  const ImmediateInfo imm = immediate_info(g, native, two_source_format(m.value()));
  if (imm.present) {
    const uint32_t src1_index = static_cast<uint32_t>(get_field(w, l->i_src1));
    const uint32_t src1_reg = static_cast<uint32_t>(get_field(w, l->src1_reg.compact));
    const uint32_t stored = l->xe ? (src1_reg << 4) | src1_index : (src1_index << 8) | src1_reg;
    // Before Gen12 the rule does not depend on the type; only 64-bit immediates never compact.
    const Optional<uint32_t> value = imm.type.has_value() ? expand_immediate(g, imm.type.value(), stored)
                                                          : (l->xe ? Optional<uint32_t>{} : expand_immediate(g, Type::UD, stored));
    if (!value.has_value()) [[unlikely]]
      return ExpandStatus::BadImmediate;
    native.set_bits(127, 96, value.value());
    return ExpandStatus::Ok;
  }
  const c::Table& src1 = l->src1 ? *l->src1 : *l->src0;
  if (!apply_table(device, src1, l->src1 == nullptr, get_field(w, l->i_src1), native) ||
      !set_field(native, l->src1_reg.native, get_field(w, l->src1_reg.compact))) [[unlikely]]
    return ExpandStatus::BadIndex;
  return ExpandStatus::Ok;
}

namespace {

// The native bits a table's key covers.
Word128 key_bits(const DeviceTraits& device, const c::Table& t, bool source1) {
  const Field& key = table_key(device, t, source1);
  Word128 m;
  for (uint32_t i = 0; i < key.count; ++i) {
    for (uint32_t b = key.parts[i].lo; b <= key.parts[i].hi; ++b) m.set_bits(b, b, 1);
  }
  return m;
}

Word128 or_bits(const Word128& a, const Word128& b) {
  Word128 r;
  r.qw[0] = a.qw[0] | b.qw[0];
  r.qw[1] = a.qw[1] | b.qw[1];
  return r;
}

Word128 and_not(const Word128& a, const Word128& b) {
  Word128 r;
  r.qw[0] = a.qw[0] & ~b.qw[0];
  r.qw[1] = a.qw[1] & ~b.qw[1];
  return r;
}

// Compacts `native`; bits set in `dont_care` may expand to other values (the caller has checked that the instruction does not use them).
// `expanded` is what the result expands to.
CompactStatus compact_core(const DeviceTraits& device, const Word128& native, const Word128& dont_care, uint64_t& compacted, Word128& expanded) {
  compacted = 0;
  const Generation g = device.generation;
  const Layout* l = layout_of(g);
  if (!compaction_supported(g) || !l) [[unlikely]]
    return CompactStatus::NotSupported;
  if (native.compacted()) [[unlikely]]
    return CompactStatus::AlreadyCompacted;
  const Optional<Mnemonic> mm = mnemonic_of(g, static_cast<uint8_t>(native.bits(6, 0)));
  if (!mm.has_value()) [[unlikely]]
    return CompactStatus::UnknownOpcode;
  const Mnemonic m = mm.value();
  // Step 1: what never compacts.
  if (m == Mnemonic::Sendg || m == Mnemonic::Sendgc || m == Mnemonic::Nop || m == Mnemonic::Nenop) return CompactStatus::Refused;
  if (is_send(m) && native.bit(g >= Generation::Gen12 ? 34 : 127)) return CompactStatus::Refused;
  if (g <= Generation::Gen5 && (m == Mnemonic::Jmpi || writes_ip(g, native))) return CompactStatus::Refused;
  const bool three = is_three_source(m);
  Word128 w;
  w.set_bits(29, 29, 1);
  if (three) {
    if (!l->t_control) return CompactStatus::Refused;   // Gen6 and Gen7 never compact three sources
    // Immediates in three sources: Gen11 Align1 file bits 43 / 45, Gen12 and later "is immediate" bits 46 / 47.
    const bool imm = (g == Generation::Gen11 && (native.bit(43) || native.bit(45))) || (g >= Generation::Gen12 && (native.bit(46) || native.bit(47)));
    if (imm) return CompactStatus::Refused;
    if (g == Generation::Gen8 && native.bits(36, 35) != 0) return CompactStatus::Refused;
    const bool dpas = format_of(m) == Format::Dpas && l->d_control;
    const c::Table& control = dpas ? *l->d_control : *l->t_control;
    const c::Table& source = dpas ? *l->d_source : *l->t_source;
    // Expansion applies control, source, then subregister: a bit two keys share (bit 49 of the Xe3P DPAS control and source keys) comes
    // from the later table, so the earlier one may hold anything there.
    const Word128 later_subreg = l->t_subreg ? key_bits(device, *l->t_subreg, false) : Word128{};
    const Word128 later_source = or_bits(key_bits(device, source, false), later_subreg);
    const Optional<uint32_t> ci = find_entry(device, control, false, native, or_bits(dont_care, later_source));
    const Optional<uint32_t> si = find_entry(device, source, false, native, or_bits(dont_care, later_subreg));
    const Optional<uint32_t> ri = l->t_subreg ? find_entry(device, *l->t_subreg, false, native, dont_care) : Optional<uint32_t>(0u);
    if (!ci.has_value() || !si.has_value() || !ri.has_value()) return CompactStatus::NoTableEntry;
    if (!set_field(w, l->i3_control, ci.value()) || !set_field(w, l->i3_source, si.value()) ||
        (l->t_subreg && !set_field(w, l->i3_subreg, ri.value())) || !copy_directs(l->direct3, l->direct3_count, native, w, true)) [[unlikely]]
      return CompactStatus::NotExact;
  } else {
    const ImmediateInfo imm = immediate_info(g, native, two_source_format(m));
    if (imm.present && imm.type.has_value() && type_size(imm.type.value()) == 8) return CompactStatus::Refused;
    // G45 and Gen5 compact no instruction with an immediate (the reference refuses them; the document's wording is unclear).
    if (imm.present && g <= Generation::Gen5) return CompactStatus::Refused;
    Word128 free_bits = dont_care;
    if (imm.present) free_bits.set_bits(127, 96, 0xFFFFFFFFu);
    const Optional<uint32_t> ci = find_entry(device, *l->control, false, native, free_bits);
    const Optional<uint32_t> di = find_entry(device, datatype_table(*l, m), false, native, free_bits);
    const Optional<uint32_t> ri = find_entry(device, *l->subreg, false, native, free_bits);
    const Optional<uint32_t> s0 = find_entry(device, *l->src0, false, native, free_bits);
    if (!ci.has_value() || !di.has_value() || !ri.has_value() || !s0.has_value()) return CompactStatus::NoTableEntry;
    if (!set_field(w, l->i_control, ci.value()) || !set_field(w, l->i_datatype, di.value()) || !set_field(w, l->i_subreg, ri.value()) ||
        !set_field(w, l->i_src0, s0.value()) || !copy_directs(l->direct, l->direct_count, native, w, true)) [[unlikely]]
      return CompactStatus::NotExact;
    if (imm.present) {
      if (l->xe && !imm.type.has_value()) return CompactStatus::ImmediateTooWide;
      const Optional<uint32_t> stored = compact_immediate(g, imm.type.has_value() ? imm.type.value() : Type::UD,
                                                          static_cast<uint32_t>(native.bits(127, 96)));
      if (!stored.has_value()) return CompactStatus::ImmediateTooWide;
      const uint32_t s = stored.value();
      const bool ok = l->xe ? set_field(w, l->i_src1, s & 0xFu) && set_field(w, l->src1_reg.compact, s >> 4)
                            : set_field(w, l->i_src1, s >> 8) && set_field(w, l->src1_reg.compact, s & 0xFFu);
      if (!ok) [[unlikely]]
        return CompactStatus::ImmediateTooWide;
    } else {
      const c::Table& src1 = l->src1 ? *l->src1 : *l->src0;
      const Optional<uint32_t> s1 = find_entry(device, src1, l->src1 == nullptr, native, dont_care);
      if (!s1.has_value()) return CompactStatus::NoTableEntry;
      if (!set_field(w, l->i_src1, s1.value()) || !set_field(w, l->src1_reg.compact, get_field(native, l->src1_reg.native))) [[unlikely]]
        return CompactStatus::NotExact;
    }
  }
  // The result must expand to the native word (18.11), exactly outside the free bits.
  if (expand(device, w.qw[0], expanded) != ExpandStatus::Ok || !(and_not(expanded, dont_care) == and_not(native, dont_care)))
    return CompactStatus::NotExact;
  compacted = w.qw[0];
  return CompactStatus::Ok;
}

}  // namespace

CompactStatus compact(const DeviceTraits& device, const Word128& native, uint64_t& compacted) {
  Word128 expanded;
  return compact_core(device, native, Word128{}, compacted, expanded);
}

// --- Logical instructions ---------------------------------------------------------------------------------------------------------------

Instruction canonicalize_for_compaction(Generation g, const Instruction& inst) {
  Instruction out = inst;
  const Format f = format_of(inst.op);
  if (g >= Generation::Gen12_5 && (f == Format::OneSource || f == Format::TwoSources)) {   // one- and two-source layouts only
    const uint32_t sources = g >= Generation::Xe3P ? 1u : 2u;
    for (uint32_t i = 0; i < sources; ++i) {
      Operand& s = out.src[i];
      if (s.file == RegFile::Grf && !s.indirect && s.region.vstride == s.region.width && s.region.hstride == 1 && s.region.width > 1) {
        s.region = Region{1, 1, 0};
      }
    }
  }
  if (g < Generation::Gen12 && inst.op == Mnemonic::Mov && inst.src[0].file == RegFile::Immediate && !inst.saturate &&
      inst.dst.file != RegFile::Immediate) {
    const Operand& s = inst.src[0];
    if (s.type == Type::F && s.imm == 0 && inst.dst.type == Type::F && inst.dst.hstride == 1) {
      out.src[0].type = Type::VF;
    } else if (s.type == Type::D && inst.dst.type == Type::D && inst.cond_modifier == 0) {
      out.src[0].type = Type::UD;
      out.dst.type = Type::UD;
    }
  }
  return out;
}

namespace {

// Gen12 and later with an immediate source 0 in a one-source instruction: the source 1 type field is unused unless the immediate is 64-bit;
// cleared when the decoder reads the word the same way.
Word128 clear_unused_source1_type(const DeviceTraits& device, const Instruction& inst, const Word128& word) {
  if (device.generation < Generation::Gen12 || format_of(inst.op) != Format::OneSource || inst.src[0].file != RegFile::Immediate ||
      type_size(inst.src[0].type) == 8 || word.bits(91, 88) == 0)
    return word;
  Word128 cleared = word;
  cleared.set_bits(91, 88, 0);
  Instruction a, b;
  if (decode(device, word, a) != DecodeStatus::Ok || decode(device, cleared, b) != DecodeStatus::Ok || !(a == b)) return word;
  return cleared;
}

// The source 1 fields of a one-source instruction, which it does not read: its type (and file), and its operand and region unless the
// immediate of source 0 lies there. (Before Gen12 the encoder writes source 1 as ARF with the immediate's type; the tables hold entries
// with other source 1 types beside a source 0 immediate, e.g. type 0 with a VF immediate, so the hardware does not read it.)
Word128 unused_source1_bits(Generation g, bool src0_immediate) {
  Word128 m;
  const EncodingFamily family = encoding_family(g);
  if (family == EncodingFamily::Legacy && g <= Generation::Gen7_5) {
    m.set_bits(46, 42, 0x1Fu);
  } else if (family == EncodingFamily::Legacy || family == EncodingFamily::PreXe) {
    m.set_bits(94, 89, 0x3Fu);
  } else {
    m.set_bits(91, 88, 0xFu);
    m.set_bits(47, 47, 1);
  }
  if (!src0_immediate) m.set_bits(127, 96, 0xFFFFFFFFu);
  return m;
}

CompactStatus compact_encoded(const DeviceTraits& device, const Instruction& inst, uint64_t& compacted) {
  Word128 w;
  if (encode(device, inst, w) != EncodeStatus::Ok) return CompactStatus::Refused;
  w = clear_unused_source1_type(device, inst, w);
  const CompactStatus exact = compact(device, w, compacted);
  if (exact == CompactStatus::Ok || format_of(inst.op) != Format::OneSource || is_send(inst.op)) return exact;
  // A one-source instruction: let its unused source 1 fields take whatever a table entry holds, provided the expansion decodes to the
  // same instruction.
  Word128 expanded;
  uint64_t c;
  const CompactStatus loose = compact_core(device, w, unused_source1_bits(device.generation, inst.src[0].file == RegFile::Immediate), c, expanded);
  if (loose != CompactStatus::Ok) return exact;
  Instruction a, b;
  if (decode(device, w, a) != DecodeStatus::Ok || decode(device, expanded, b) != DecodeStatus::Ok || !(a == b)) return exact;
  compacted = c;
  return CompactStatus::Ok;
}

}  // namespace

CompactStatus compact_instruction(const DeviceTraits& device, const Instruction& inst, uint64_t& compacted) {
  compacted = 0;
  if (!compaction_supported(device.generation)) [[unlikely]]
    return CompactStatus::NotSupported;
  const Instruction canonical = canonicalize_for_compaction(device.generation, inst);
  const CompactStatus s = compact_encoded(device, canonical, compacted);
  if (s == CompactStatus::Ok || canonical == inst) return s;
  return compact_encoded(device, inst, compacted);
}

}  // namespace hardware::intel_eu
