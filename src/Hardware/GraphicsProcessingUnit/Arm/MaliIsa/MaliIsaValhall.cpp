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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaValhall.hpp"

namespace hardware::mali_isa::valhall {

namespace {

// Section 9.5. Index 21 is the v11-and-later value; small_constant() gives 0 for it on v9 and v10.
constexpr uint32_t kSmallConstants[32] = {
    0x00000000, 0xFFFFFFFF, 0x7FFFFFFF, 0xFAFCFDFE, 0x01000000, 0x80002000, 0x70605030, 0xC0B0A090,
    0x03020100, 0x07060504, 0x0B0A0908, 0x0F0E0D0C, 0x13121110, 0x17161514, 0x1B1A1918, 0x1F1E1D1C,
    0x3F800000, 0x3DCCCCCD, 0x3EA2F983, 0x3F317218, 0x40490FDB, 0x272428E0, 0x477FFF00, 0x5C005BF8,
    0x2E660000, 0x34000000, 0x38000000, 0x3C000000, 0x40000000, 0x44000000, 0x48000000, 0x42480000,
};

struct Special {
  uint8_t page, index, first_arch;   // first_arch: the first architecture (major << 4) that has it
  const char* name;
};
// Section 9.4.
constexpr Special kSpecials[] = {
    {0, 2, 0x90, "warp_id"},           {0, 4, 0x90, "fb_extent"},          {0, 5, 0x90, "atest_datum"},
    {0, 6, 0x90, "sample_positions"},  {0, 8, 0x90, "blend_descriptor_0"}, {0, 9, 0x90, "blend_descriptor_1"},
    {0, 10, 0x90, "blend_descriptor_2"}, {0, 11, 0x90, "blend_descriptor_3"}, {0, 12, 0x90, "blend_descriptor_4"},
    {0, 13, 0x90, "blend_descriptor_5"}, {0, 14, 0x90, "blend_descriptor_6"}, {0, 15, 0x90, "blend_descriptor_7"},
    {1, 1, 0x90, "tls_ptr"},           {1, 3, 0x90, "wls_ptr"},            {1, 7, 0x90, "resource_table"},
    {3, 1, 0x90, "lane_id"},           {3, 3, 0x90, "core_id"},            {3, 4, 0xC0, "shader_output_mask"},
    {3, 5, 0xD0, "prepass_state"},     {3, 15, 0x90, "program_counter"},
};

}  // namespace

Source decode_source(uint16_t field, uint8_t fau_page, bool v15) {
  Source s;
  const uint8_t page = fau_page & 3;
  if (v15) {
    if ((field & 0x100) == 0) return register_source(static_cast<uint8_t>(field & 0x7F), (field & 0x80) != 0);
    const uint8_t low = static_cast<uint8_t>(field);
    if ((low >> 6) == 2) return uniform_source(static_cast<uint8_t>(page * 32 + ((low >> 1) & 31)), low & 1);
    if ((low >> 5) == 6) return constant_source(low & 31);
    if ((low >> 5) == 7) return special_source(page, (low >> 1) & 15, low & 1);
    s.kind = SourceKind::Unknown;
    s.raw = field & 0x1FF;
    return s;
  }
  const uint8_t b = static_cast<uint8_t>(field);
  switch (b >> 6) {
    case 0: return register_source(b & 63, false);
    case 1: return register_source(b & 63, true);
    case 2: return uniform_source(static_cast<uint8_t>(page * 32 + ((b >> 1) & 31)), b & 1);
    default: return (b & 0x20) == 0 ? constant_source(b & 31) : special_source(page, (b >> 1) & 15, b & 1);
  }
}

bool encode_source(const Source& source, bool v15, uint16_t* field, uint8_t* fau_page) {
  const uint16_t ninth = v15 ? 0x100 : 0;
  uint8_t page = 0xFF;
  uint16_t f = 0;
  switch (source.kind) {
    case SourceKind::Register:
      if (source.index >= (v15 ? 128 : 64)) [[unlikely]] return false;
      f = v15 ? static_cast<uint16_t>(source.index | (source.last_use ? 0x80 : 0)) : static_cast<uint16_t>(source.index | (source.last_use ? 0x40 : 0));
      break;
    case SourceKind::Uniform:
      if (source.index >= 128 || source.word > 1) [[unlikely]] return false;
      page = source.index >> 5;
      f = static_cast<uint16_t>(ninth | 0x80 | ((source.index & 31) << 1) | source.word);
      break;
    case SourceKind::Constant:
      if (source.index >= 32) [[unlikely]] return false;
      f = static_cast<uint16_t>(ninth | 0xC0 | source.index);
      break;
    case SourceKind::Special:
      if (source.index >= 16 || source.page >= 4 || source.word > 1) [[unlikely]] return false;
      page = source.page;
      f = static_cast<uint16_t>(ninth | 0xE0 | (source.index << 1) | source.word);
      break;
    case SourceKind::Unknown:
      if (!v15 || (source.raw & ~0x1FFu) != 0) [[unlikely]] return false;
      f = source.raw;
      break;
  }
  if (page != 0xFF) {
    if (*fau_page != 0xFF && *fau_page != page) [[unlikely]] return false;
    *fau_page = page;
  }
  *field = f;
  return true;
}

uint32_t small_constant(uint8_t index, uint8_t arch) {
  if (index >= 32) [[unlikely]] return 0;
  if (index == 21 && arch < 0xB0) return 0;   // v9 and v10: a spare zero
  return kSmallConstants[index];
}

Optional<uint8_t> find_small_constant(uint32_t value, uint8_t arch) {
  for (uint8_t i = 0; i < 32; ++i)
    if (small_constant(i, arch) == value) return Optional<uint8_t>(i);
  return {};
}

StringView special_name(uint8_t page, uint8_t index) {
  for (const Special& s : kSpecials)
    if (s.page == page && s.index == index) return StringView(s.name);
  return StringView();
}

bool find_special(StringView name, uint8_t* page, uint8_t* index) {
  for (const Special& s : kSpecials) {
    if (StringView(s.name) != name) continue;
    *page = s.page;
    *index = s.index;
    return true;
  }
  return false;
}

bool special_exists(uint8_t page, uint8_t index, uint8_t arch) {
  for (const Special& s : kSpecials)
    if (s.page == page && s.index == index) return arch >= s.first_arch;
  return false;
}

uint8_t flow_waits(uint8_t value) {
  if (value >= flow::kWait0 && value <= flow::kWait012) return value;
  if (value == flow::kWait0126) return 0x47;
  if (value == flow::kWaitAll) return 0xC7;
  if (value == flow::kEnd) return 0x47;   // end implies every wait but the barrier's slot 7
  return 0;
}

uint8_t flow_for_waits(uint8_t slots) {
  if ((slots & 0x80) != 0) return flow::kWaitAll;
  if ((slots & 0x40) != 0) return flow::kWait0126;
  return slots & 7;
}

bool flow_exists(uint8_t value, uint8_t arch) {
  if (value > 15 || value == flow::kReserved) return false;
  if (value == flow::kWaitResource) return arch >= 0xA0;
  if (value == flow::kContinue) return arch >= 0xE0;
  return true;
}

Optional<uint8_t> combine_flow(uint8_t a, uint8_t b, uint8_t arch) {
  if (!flow_exists(a, arch) || !flow_exists(b, arch)) [[unlikely]] return {};
  if (a == b || b == flow::kNone) return Optional<uint8_t>(a);
  if (a == flow::kNone) return Optional<uint8_t>(b);
  const bool wait_a = a <= flow::kWaitAll, wait_b = b <= flow::kWaitAll;
  if (wait_a && wait_b) return Optional<uint8_t>(flow_for_waits(static_cast<uint8_t>(flow_waits(a) | flow_waits(b))));
  // End already waits for everything but slot 7.
  if ((a == flow::kEnd && wait_b && (flow_waits(b) & 0x80) == 0) || (b == flow::kEnd && wait_a && (flow_waits(a) & 0x80) == 0))
    return Optional<uint8_t>(flow::kEnd);
  return {};
}

const char* fau_error_name(FauError error) {
  static constexpr const char* kNames[] = {"none", "two FAU pages", "two uniform slots", "two special values", "a uniform and a special value",
                                           "more than 64 bits of FAU and constants", "a message reads a special value it cannot"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < 7 ? kNames[i] : "?";
}

FauError check_fau(ArrayView<const Source> sources, FauUse use, uint8_t arch) {
  // The distinct things read: 32-bit FAU words (uniform slot x 2 + word, or 256 + special x 2 + word), uniform slots, specials, constants.
  constexpr uint32_t kMaxWords = 16;
  uint16_t words[kMaxWords];
  uint32_t word_count = 0, constant_words = 0;
  int16_t uniform_slot = -1, special = -1;
  bool two_slots = false, two_specials = false;
  uint8_t page = 0xFF;
  uint32_t constants_seen = 0;
  auto add_word = [&](uint16_t w) {
    for (uint32_t i = 0; i < word_count; ++i)
      if (words[i] == w) return;
    if (word_count < kMaxWords) words[word_count++] = w;
  };
  for (const Source& s : sources) {
    switch (s.kind) {
      case SourceKind::Uniform:
      case SourceKind::Special: {
        const uint8_t p = s.kind == SourceKind::Uniform ? static_cast<uint8_t>(s.index >> 5) : s.page;
        if (page != 0xFF && page != p) return FauError::TwoPages;
        page = p;
        const uint16_t base = s.kind == SourceKind::Uniform ? static_cast<uint16_t>(s.index * 2) : static_cast<uint16_t>(256 + s.page * 32 + s.index * 2);
        if (s.wide && s.word == 0) {
          add_word(base);
          add_word(static_cast<uint16_t>(base + 1));
        } else {
          add_word(static_cast<uint16_t>(base + (s.wide ? 0 : s.word)));   // a wide read with word 1 is v14's .zext of the low word
        }
        if (s.kind == SourceKind::Uniform) {
          two_slots = two_slots || (uniform_slot >= 0 && uniform_slot != s.index);
          uniform_slot = s.index;
        } else {
          if (use != FauUse::Arithmetic && ((s.page == 0 && s.index == 2) || s.page == 3)) return FauError::MessageSpecial;
          const int16_t id = static_cast<int16_t>(s.page * 16 + s.index);
          two_specials = two_specials || (special >= 0 && special != id);
          special = id;
        }
        break;
      }
      case SourceKind::Constant: {
        // The zero constant counts against the limit only on v9 to v11; message instructions' constants never count.
        if (use == FauUse::Message || (s.index == 0 && arch >= 0xC0)) break;
        if (((constants_seen >> s.index) & 1u) == 0) {
          constants_seen |= 1u << s.index;
          ++constant_words;
        }
        break;
      }
      default:
        break;
    }
  }
  if (two_specials) return FauError::TwoSpecials;
  if (use != FauUse::Message && uniform_slot >= 0 && special >= 0) return FauError::UniformAndSpecial;
  // From v14 an arithmetic instruction may read words of different slots of one page, within the 64-bit limit.
  if (two_slots && (use != FauUse::Arithmetic || arch < 0xE0)) return FauError::TwoUniformSlots;
  if (use == FauUse::Message) {
    // One uniform slot and one special value at most (checked above); each at most 64 bits.
    return FauError::None;
  }
  if (word_count + constant_words > 2) return FauError::TooManyWords;
  return FauError::None;
}

}  // namespace hardware::mali_isa::valhall
