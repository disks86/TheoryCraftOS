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

// The fonts of a page (ISO 32000-1, 9.5 to 9.10): how the bytes of a string become glyphs, how far each moves the pen, what it looks like and what text it
// stands for. Type 1, CFF, TrueType, OpenType and composite (Type 0) fonts; a Type 3 font's glyphs are drawn by the page renderer, as they are content
// themselves. A font that is not in the file is replaced by the bundled one that is closest, made as wide as the file says.
#pragma once
#include "Document/Pdf/Reader/CMap.hpp"
#include "Document/Pdf/Reader/CharstringFont.hpp"
#include "Document/Pdf/Reader/PdfFile.hpp"
#include "Font/FontSet.hpp"
#include "Utility/UniquePointer.hpp"

namespace document::pdf {

// The system's own fonts, for what is not embedded. Shared by the fonts of a document, and used by one thread at a time like it.
class SubstituteFonts {
 public:
  enum class Family : uint8_t { Sans, Serif, Mono };
  explicit SubstituteFonts(allocators::IAllocator& allocator) : allocator_(allocator), fonts_(allocator), run_(allocator) {}
  struct Glyph {
    uint32_t face = 0, glyph = 0;
    double advance = 0;   // of the font size
    bool found = false;
  };
  Glyph find(Family family, bool bold, bool italic, uint32_t code_point);
  [[nodiscard]] bool outline(const Glyph& glyph, xps::PathData* out);

 private:
  allocators::IAllocator& allocator_;
  font::FontSet fonts_;
  font::GlyphRun run_;
  font::FontHandle handles_[12] = {};
  bool ready_[12] = {};
  bool added_ = false;
};

// The character map and glyph names of a TrueType or OpenType file, read the way PDF asks (by platform and encoding, not just by Unicode).
class SfntNames {
 public:
  void parse(ConstByteView file);
  static ConstByteView table(ConstByteView file, const char (&tag)[5]);
  bool has_symbol() const { return !symbol_.empty(); }
  bool has_mac() const { return !mac_.empty(); }
  bool has_unicode() const { return !unicode_.empty(); }
  // 0: none.
  uint32_t symbol(uint32_t code) const;
  uint32_t mac(uint32_t code) const { return lookup(mac_, code); }
  uint32_t unicode(uint32_t code_point) const { return lookup(unicode_, code_point); }
  uint32_t named(StringView name) const;   // by the post table

 private:
  static uint32_t lookup(ConstByteView map, uint32_t code);
  ConstByteView symbol_, mac_, unicode_, post_;
};

class Font {
 public:
  // One character of a string as it is shown.
  struct Char {
    uint32_t code = 0, bytes = 0, cid = 0;
    double advance = 0;              // along the line, of the font size (downwards, and so negative, in vertical writing)
    double origin_x = 0, origin_y = 0;   // vertical writing: where the glyph's own origin is moved from
  };

  Font(File& file, SubstituteFonts& substitutes)
      : file_(file), allocator_(file.allocator()), substitutes_(substitutes), program_(allocator_), widths_(allocator_), vertical_(allocator_), cmap_(allocator_), collection_unicode_(allocator_), to_unicode_(allocator_), gids_(allocator_) {}

  // Null only if memory ran out: a damaged font is shown as well as it can be.
  static SharedPointer<Font> load(File& file, SubstituteFonts& substitutes, const Object& object);

  bool is_type3() const { return kind_ == Kind::Type3; }
  bool vertical() const { return composite_ && cmap_.vertical(); }
  // Takes the next character off the front of a string. False at its end.
  bool next(ConstByteView* text, Char* out) const;
  // The outline in units of the font size, y upwards. Nothing is drawn for a character without a glyph. False if memory ran out or the glyph is damaged.
  bool outline(const Char& c, xps::PathData* out) const;
  // What the character says, as UTF-8; nothing if the file does not let one know. False: no memory.
  [[nodiscard]] bool append_text(const Char& c, String* out) const;
  // Of the font size: how far letters reach above and below the line.
  double ascent() const { return ascent_; }
  double descent() const { return descent_; }   // negative

  // Type 3.
  Object char_procedure(uint32_t code) const;
  const double* matrix() const { return matrix_; }
  const Object& resources() const { return resources_; }

 private:
  enum class Kind : uint8_t { Simple, Cid, Type3 };
  enum class Program : uint8_t { None, TrueType, Cff, Type1 };
  struct Vertical {
    float advance = 0, x = 0, y = 0;
    bool set = false;
  };

  [[nodiscard]] bool load_simple(const Dictionary* d);
  [[nodiscard]] bool load_composite(const Dictionary* d);
  [[nodiscard]] bool load_descriptor(const Dictionary* d);
  [[nodiscard]] bool load_program(const Dictionary* descriptor);
  [[nodiscard]] bool load_encoding(const Dictionary* d);
  [[nodiscard]] bool load_cid_widths(const Dictionary* d);
  void map_simple_glyphs(bool encoded);
  uint32_t true_type_glyph(uint32_t code, bool encoded) const;
  uint32_t glyph_of(const Char& c) const;
  uint32_t code_point_of(const Char& c) const;
  SubstituteFonts::Glyph substitute(const Char& c) const;
  StringView name_of(uint32_t code) const { return code < 256 ? StringView(names_[code].bytes()) : StringView(); }

  File& file_;
  allocators::IAllocator& allocator_;
  SubstituteFonts& substitutes_;
  Kind kind_ = Kind::Simple;
  Program program_kind_ = Program::None;
  bool composite_ = false;
  ByteBuffer program_;
  UniquePointer<font::TrueTypeFont> true_type_;
  UniquePointer<CffFont> cff_;
  UniquePointer<Type1Font> type1_;
  SfntNames sfnt_;

  // Simple fonts.
  Object names_[256];             // the name of each code's glyph; null if it has none
  uint32_t glyphs_[256] = {};     // IOutlineFont::kNoGlyph: none
  // By code or by CID, of the font size; negative: not said.
  List<float> widths_;
  float default_width_ = -1;
  bool standard14_ = false;

  // Composite fonts.
  List<Vertical> vertical_;
  double vertical_origin_ = 0.88, vertical_advance_ = -1;
  CMap cmap_, collection_unicode_;
  bool has_collection_ = false;
  TextMap to_unicode_;
  ByteBuffer gids_;               // /CIDToGIDMap
  bool has_gids_ = false;

  // What takes the place of a font that is not there.
  SubstituteFonts::Family family_ = SubstituteFonts::Family::Sans;
  bool bold_ = false, italic_ = false, symbolic_ = false;
  double ascent_ = 0.75, descent_ = -0.25;

  // Type 3.
  Object procedures_[1], resources_;
  double matrix_[6] = {0.001, 0, 0, 0.001, 0, 0};
};

}  // namespace document::pdf
