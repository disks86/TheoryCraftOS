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

// The fonts whose outlines are programs of cubic curves: CFF (Adobe Technical Notes 5176 and 5177, what /FontFile3 holds, alone or in an OpenType file) and
// Type 1 (Adobe Type 1 Font Format, /FontFile). Hints are read over, not used: pages are drawn at sizes and resolutions where they would only distort.
//
// The bytes are untrusted: everything is read through checked views, and the programs run with bounded stacks, depths and numbers of steps.
#pragma once
#include "Document/Pdf/Reader/PdfObject.hpp"
#include "Document/Xps/XpsRaster.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/String.hpp"

namespace document::pdf {

// What both kinds have in common for the fonts of a page.
class IOutlineFont {
 public:
  static constexpr uint32_t kNoGlyph = UINT32_MAX;
  virtual uint32_t glyph_count() const = 0;
  virtual uint32_t glyph_named(StringView name) const = 0;     // kNoGlyph if it has none of that name
  // The font's own encoding: the glyph of a code (kNoGlyph), and its name ("": none).
  virtual uint32_t glyph_encoded(uint8_t code) const = 0;
  virtual StringView name_encoded(uint8_t code) const = 0;
  // The outline in units of the font size (the font's matrix applied), y upwards. False if the program is damaged (`out` has what it drew until then).
  virtual bool outline(uint32_t glyph, xps::PathData* out) const = 0;
  // Of the font size; negative if the font does not say.
  virtual double advance(uint32_t glyph) const = 0;

 protected:
  ~IOutlineFont() = default;
};

class CffFont final : public IOutlineFont {
 public:
  explicit CffFont(allocators::IAllocator& allocator) : allocator_(allocator), charset_(allocator) {}

  // `data` must outlive the font. False if it is not a CFF font, or its outlines cannot be found.
  [[nodiscard]] bool parse(ConstByteView data);
  // A font of CIDs (its charset says which glyph each is); its glyphs have no names.
  bool is_cid() const { return cid_; }
  uint32_t glyph_for_cid(uint32_t cid) const;   // kNoGlyph

  uint32_t glyph_count() const override { return static_cast<uint32_t>(charstrings_.count); }
  uint32_t glyph_named(StringView name) const override;
  uint32_t glyph_encoded(uint8_t code) const override;
  StringView name_encoded(uint8_t code) const override;
  bool outline(uint32_t glyph, xps::PathData* out) const override;
  double advance(uint32_t glyph) const override;

 private:
  struct Index {
    ConstByteView offsets, data;   // data starts at the byte before the first object, as offsets count from 1
    uint32_t count = 0;
    uint8_t offset_size = 1;
    ConstByteView operator[](uint32_t i) const;
  };
  struct Private {
    Index subrs;
    double default_width = 0, nominal_width = 0;
  };
  struct TopDict {
    uint32_t charset = 0, encoding = 0, charstrings = 0, private_size = 0, private_offset = 0, fd_array = 0, fd_select = 0;
    double matrix[6] = {0.001, 0, 0, 0.001, 0, 0};
    bool has_matrix = false, cid = false;
    int32_t charstring_type = 2;
  };
  struct Run;
  static constexpr uint32_t kMaxFontDicts = 256;

  static bool read_index(ConstByteView data, uint64_t* at, Index* out);
  static bool read_dict(ConstByteView dict, TopDict* top, Private* priv, uint32_t* subrs);
  bool read_private(const TopDict& top, Private* out) const;
  bool read_charset(uint32_t offset);
  bool read_encoding(uint32_t offset);
  uint32_t font_dict_of(uint32_t glyph) const;
  StringView string(uint32_t sid) const;
  bool run(ConstByteView program, Run* run, uint32_t depth) const;
  bool run_glyph(uint32_t glyph, xps::PathData* path, double* width, double x, double y, uint32_t depth) const;

  allocators::IAllocator& allocator_;
  ConstByteView data_;
  Index strings_, global_subrs_, charstrings_;
  List<uint16_t> charset_;          // glyph to string number, or to CID
  uint16_t encoding_[256] = {};     // code to glyph, 0: none
  bool cid_ = false;
  double matrix_[6] = {0.001, 0, 0, 0.001, 0, 0};
  struct FontDict {
    Private priv;
    double matrix[6];
  };
  FontDict dicts_[kMaxFontDicts];
  uint32_t dict_count_ = 1;
  ConstByteView fd_select_;
};

class Type1Font final : public IOutlineFont {
 public:
  explicit Type1Font(allocators::IAllocator& allocator) : allocator_(allocator), private_(allocator), clear_(allocator), subrs_(allocator), glyphs_(allocator), names_(allocator) {}

  // `data` is the file as /FontFile holds it, or a .pfb. It need not outlive the font. False if no outlines were found.
  [[nodiscard]] bool parse(ConstByteView data);

  uint32_t glyph_count() const override { return static_cast<uint32_t>(glyphs_.count()); }
  uint32_t glyph_named(StringView name) const override;
  uint32_t glyph_encoded(uint8_t code) const override;
  StringView name_encoded(uint8_t code) const override;
  bool outline(uint32_t glyph, xps::PathData* out) const override;
  double advance(uint32_t glyph) const override;

 private:
  struct Piece {
    uint32_t offset = 0, size = 0;   // in private_
  };
  struct Glyph {
    Piece name, program;
  };
  struct Run;
  [[nodiscard]] bool split(ConstByteView data);
  [[nodiscard]] bool read_clear();
  [[nodiscard]] bool read_private();
  ConstByteView piece(const Piece& p) const {
    ConstByteView v;
    (void)private_.view().try_subview(p.offset, p.size, &v);
    return v;
  }
  bool run(ConstByteView program, Run* run, uint32_t depth) const;
  bool run_glyph(uint32_t glyph, xps::PathData* path, double* width, double x, double y, uint32_t depth) const;

  allocators::IAllocator& allocator_;
  ByteBuffer private_, clear_;       // the decrypted part; the one before it
  List<Piece> subrs_;
  List<Glyph> glyphs_;
  ::Dictionary<uint64_t, uint32_t> names_;   // hash of the name to glyph
  struct Code {
    uint32_t offset = 0, size = 0;   // the name, in clear_
  };
  Code codes_[256] = {};
  bool standard_encoding_ = false;
  int32_t len_iv_ = 4;
  double matrix_[6] = {0.001, 0, 0, 0.001, 0, 0};
};

}  // namespace document::pdf
