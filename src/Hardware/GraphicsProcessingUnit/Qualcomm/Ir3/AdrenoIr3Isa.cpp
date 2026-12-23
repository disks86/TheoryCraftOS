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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Isa.hpp"

namespace hardware::adreno_ir3 {
namespace {

constexpr uint64_t kS2enBindlessBit = uint64_t{1} << 51;   // section 11.2.6

constexpr uint64_t field_mask(const FieldInfo& f) { return ((f.width >= 64 ? ~uint64_t{0} : (uint64_t{1} << f.width) - 1)) << f.low; }

// Walks the fields of a layout: the main fields (less those the bindless layout replaces, when it is selected), then the bindless ones.
template <class Visit>
void for_each_field(Encoding e, bool bindless, Visit&& visit) {
  const uint16_t index = static_cast<uint16_t>(e);
  const ArrayView<const FieldInfo> all(kFields);
  const ArrayView<const FieldInfo> main = all.subview(kEncodingFirstField[index], kEncodingFieldCount[index]);
  const bool alternate = bindless && kEncodingBindlessFieldCount[index] != 0;
  for (const FieldInfo& f : main) {
    if (alternate && (f.flags & kFieldNotBindless)) continue;
    if (!visit(f)) return;
  }
  if (!alternate) return;
  for (const FieldInfo& f : all.subview(kEncodingFirstBindlessField[index], kEncodingBindlessFieldCount[index]))
    if (!visit(f)) return;
}

// The decoder's preference among matching encodings (larger wins): clean unused bits, then a narrower generation range, then the number of
// fixed bits. Never 0, so 0 can mean "no match yet".
uint32_t selection_key(uint32_t index, uint64_t word) {
  const uint32_t clean = (word & kEncodingUnused[index]) == 0;
  const uint32_t narrowness = 8u - (kEncodingGenMax[index] - kEncodingGenMin[index]);   // 3..8
  const uint32_t fixed = static_cast<uint32_t>(__builtin_popcountll(kEncodingMask[index]));   // 3..64
  return (clean << 16) | (narrowness << 8) | fixed;
}

}  // namespace

DecodeResult decode(uint64_t word, uint8_t gen) {
  DecodeResult result;
  if (gen < 3 || gen > 8) [[unlikely]] {
    result.status = DecodeStatus::BadGeneration;
    return result;
  }
  const uint8_t category = category_of(word);
  // A few encodings overlap (the A8xx mova.r forms inside mov, the A6xx ldib.b/stib.b inside the older cat6 forms). The document gives
  // no precedence, so the most plausible reading wins, compared as one key: first a match that leaves its write-zero bits clear, then
  // the encoding limited to fewer generations (a later generation's refinement of a generic form), then the one with more fixed bits.
  int best = -1;
  uint32_t best_key = 0;
  bool tie = false;
  for (uint32_t i = kCategoryFirst[category]; i < kCategoryFirst[category + 1]; ++i) {
    if ((word & kEncodingMask[i]) != kEncodingValue[i]) continue;
    if (gen < kEncodingGenMin[i] || gen > kEncodingGenMax[i]) continue;
    const uint32_t key = selection_key(i, word);
    tie = key == best_key ? true : key > best_key ? false : tie;
    if (key > best_key) {
      best = static_cast<int>(i);
      best_key = key;
    }
  }
  if (best < 0) return result;   // an ordinary outcome for data that is not code
  if (tie) [[unlikely]] {
    result.status = DecodeStatus::Ambiguous;
    return result;
  }
  result.status = DecodeStatus::Ok;
  result.encoding = static_cast<Encoding>(best);
  return result;
}

bool uses_bindless_layout(Encoding e, uint64_t word) { return has_bindless_layout(e) && (word & kS2enBindlessBit) != 0; }

const FieldInfo* find_field(Encoding e, Field name, bool bindless) {
  const FieldInfo* found = nullptr;
  for_each_field(e, bindless, [&](const FieldInfo& f) {
    if (f.name != name) return true;
    found = &f;
    return false;
  });
  return found;
}

uint32_t layout_fields(Encoding e, bool bindless, ArrayView<const FieldInfo*> out) {
  uint32_t count = 0;
  for_each_field(e, bindless, [&](const FieldInfo& f) {
    if (count >= out.size()) return false;
    out[count++] = &f;
    return true;
  });
  return count;
}

bool read_field(Encoding e, uint64_t word, Field name, int64_t* value) {
  const FieldInfo* f = find_field(e, name, uses_bindless_layout(e, word));
  if (!f) [[unlikely]] return false;
  const uint64_t raw = (word & field_mask(*f)) >> f->low;
  if (kFieldTypeSigned[static_cast<uint8_t>(f->type)] && f->width < 64) {
    const uint64_t sign = uint64_t{1} << (f->width - 1);
    *value = static_cast<int64_t>((raw ^ sign) - sign);   // sign extension without a branch
  } else {
    *value = static_cast<int64_t>(raw);
  }
  return true;
}

const char* encode_status_name(EncodeStatus status) {
  static constexpr const char* kNames[] = {"ok", "wrong generation", "unknown field", "duplicate field", "value out of range", "not decodable", "variant violation"};
  const uint8_t index = static_cast<uint8_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

EncodeStatus encode(Encoding e, uint8_t gen, ArrayView<const FieldValue> values, uint64_t* word) {
  const uint16_t index = static_cast<uint16_t>(e);
  if (index >= kEncodingCount || !exists_on(e, gen)) [[unlikely]] return EncodeStatus::WrongGeneration;
  bool bindless = false;
  if (has_bindless_layout(e)) {
    for (const FieldValue& v : values)
      if (v.field == Field::S2enBindless) bindless = v.value != 0;
  }
  uint64_t out = kEncodingValue[index];
  uint64_t written = 0;
  for (const FieldValue& v : values) {
    const FieldInfo* f = find_field(e, v.field, bindless);
    if (!f) [[unlikely]] return EncodeStatus::UnknownField;
    const uint64_t mask = field_mask(*f);
    if (written & mask) [[unlikely]] return EncodeStatus::DuplicateField;
    const bool is_signed = kFieldTypeSigned[static_cast<uint8_t>(f->type)];
    if (!(is_signed ? fits_signed(v.value, f->width) : fits_unsigned(v.value, f->width))) [[unlikely]] return EncodeStatus::OutOfRange;
    out |= (static_cast<uint64_t>(v.value) << f->low) & mask;
    written |= mask;
  }
  const DecodeResult check = decode(out, gen);
  if (check.status != DecodeStatus::Ok || check.encoding != e) [[unlikely]] return EncodeStatus::NotDecodable;
  if (check_variants(e, gen, out) != VariantStatus::Ok) [[unlikely]] return EncodeStatus::VariantViolation;
  *word = out;
  return EncodeStatus::Ok;
}

namespace {

// A field the encoding has in the word's layout, or 0.
int64_t field_or_zero(Encoding e, uint64_t word, Field f) {
  int64_t v = 0;
  if (!read_field(e, word, f, &v)) return 0;
  return v;
}

}  // namespace

// --- variants -----------------------------------------------------------------------------------------------------------------------------

const char* variant_status_name(VariantStatus status) {
  static constexpr const char* kNames[] = {"ok", "(nopN) before A6xx", "alias source bits", "alias.rt bits", "ib offset without HAS_OFFSET"};
  const uint8_t index = static_cast<uint8_t>(status);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "unknown";
}

VariantStatus check_variants(Encoding e, uint8_t gen, uint64_t word) {
  const uint8_t category = category_of(kEncodingValue[static_cast<uint16_t>(e)]);
  if (category == 2 || category == 3) {
    // cat2-cat3-nop-encoding: REPEAT 0 with a relative-repeat bit set is (nopN), which A3xx-A5xx do not have.
    const bool nop_form = field_or_zero(e, word, Field::Repeat) == 0 &&
                          (field_or_zero(e, word, Field::Src1R) != 0 || field_or_zero(e, word, Field::Src2R) != 0);
    if (nop_form && gen < 6) [[unlikely]] return VariantStatus::NopBeforeA6xx;
    return VariantStatus::Ok;
  }
  if (e == Encoding::Alias) {
    const int64_t reg_type = field_or_zero(e, word, Field::SrcRegType);
    if (reg_type == 3) [[unlikely]] return VariantStatus::AliasSourceBits;
    if (reg_type == 0 && (word & 0xffffff00ull) != 0) [[unlikely]] return VariantStatus::AliasSourceBits;
    if (reg_type == 1 && (word & 0xfffff800ull) != 0) [[unlikely]] return VariantStatus::AliasSourceBits;
    const int64_t scope = (field_or_zero(e, word, Field::ScopeHi) << 1) | field_or_zero(e, word, Field::ScopeLo);
    if (scope == 1 && (word & (uint64_t{7} << 37)) != 0) [[unlikely]] return VariantStatus::AliasRenderTargetBits;
    return VariantStatus::Ok;
  }
  if (e == Encoding::StibB || e == Encoding::LdibB) {
    const uint64_t offset_bits = (uint64_t{3} << 4) | (uint64_t{0x1f} << 54);
    if (field_or_zero(e, word, Field::HasOffset) == 0 && (word & offset_bits) != 0) [[unlikely]] return VariantStatus::IbOffsetWithoutFlag;
  }
  return VariantStatus::Ok;
}

}  // namespace hardware::adreno_ir3
