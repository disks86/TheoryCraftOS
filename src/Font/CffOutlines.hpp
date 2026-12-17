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
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Font/Variations.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

// The outlines of CFF fonts, which are programs of cubic curves: CFF version 1 (Adobe Technical Notes 5176 and 5177; an OpenType file's "CFF " table, or what a PDF
// file's /FontFile3 holds) and version 2 (the OpenType specification; "CFF2"). Hints are read over, not used: glyphs are drawn with soft edges. A variable CFF2
// font shows the place in its design space that set_place() gives (its default instance without).
//
// The bytes are untrusted: everything is read through checked views, and the programs run with bounded stacks, depths and numbers of steps.
namespace font {

// What an outline is given to, contour after contour. False ends it.
class ICurveSink {
 public:
  virtual bool move_to(double x, double y) = 0;
  virtual bool line_to(double x, double y) = 0;
  virtual bool cubic_to(double x1, double y1, double x2, double y2, double x, double y) = 0;
  virtual bool close() = 0;

 protected:
  ~ICurveSink() = default;
};

class CffOutlines {
 public:
  static constexpr uint32_t kNoGlyph = UINT32_MAX;
  static constexpr uint32_t kStandardStrings = 391;   // string numbers below it are the standard's, not the font's

  explicit CffOutlines(allocators::IAllocator& allocator) : allocator_(allocator), charset_(allocator), dicts_(allocator) {}

  // `data` must outlive this. `units_per_em` counts if the font has no matrix. False if it is not a CFF font, or its outlines cannot be found.
  [[nodiscard]] bool parse(ConstByteView data, uint32_t units_per_em = 1000);

  uint32_t glyph_count() const { return charstrings_.count; }
  // Version 2: where in the design space the outlines are taken from. The coordinates must outlive this.
  void set_place(Coordinates at) { place_ = at; }
  // The outline in units of the font size (the font's matrix applied), y upwards. False if the program is damaged (the sink has what it drew until then).
  [[nodiscard]] bool outline(uint32_t glyph, ICurveSink& sink) const;
  // Of the font size; negative if the program is damaged. (Version 2 has none: 0.)
  double advance(uint32_t glyph) const;

  // Version 1 only. A font of CIDs: its charset says which CID each glyph is; else it says the number of the glyph's name.
  bool is_cid() const { return cid_; }
  ArrayView<const uint16_t> charset() const { return charset_.view(); }
  uint32_t charset_offset() const { return charset_offset_; }      // 0 to 2: one of the standard's, which the caller has the tables of
  void set_charset(uint32_t glyph, uint16_t string) { charset_[glyph] = string; }
  uint32_t encoding_offset() const { return encoding_offset_; }    // 0, 1: one of the standard's
  ConstByteView string(uint32_t number) const { return number < kStandardStrings ? ConstByteView() : strings_[number - kStandardStrings]; }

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
    uint32_t variation = 0;        // (version 2: vsindex)
  };
  struct TopDict {
    uint32_t charset = 0, encoding = 0, charstrings = 0, private_size = 0, private_offset = 0, fd_array = 0, fd_select = 0, variations = 0;
    double matrix[6] = {};
    bool has_matrix = false, cid = false;
    int32_t charstring_type = 2;
  };
  struct FontDict {
    Private priv;
    double matrix[6] = {};
  };
  struct Run;

  bool read_index(ConstByteView data, uint64_t* at, Index* out) const;
  static void read_dict(ConstByteView dict, TopDict* top, Private* priv, uint32_t* subrs);
  bool read_private(const TopDict& top, Private* out) const;
  bool read_charset(uint32_t offset);
  uint32_t font_dict_of(uint32_t glyph) const;
  bool run(ConstByteView program, Run* run, uint32_t depth) const;
  bool run_glyph(uint32_t glyph, ICurveSink* sink, double* width, double x, double y, uint32_t depth) const;
  uint32_t standard_glyph(double code) const;

  allocators::IAllocator& allocator_;
  ConstByteView data_;
  Index strings_, global_subrs_, charstrings_;
  List<uint16_t> charset_;          // glyph to string number, or to CID
  uint32_t charset_offset_ = 0, encoding_offset_ = 0;
  bool cid_ = false, version2_ = false;
  List<FontDict> dicts_;
  ConstByteView fd_select_;
  ItemVariationStore variations_;
  Coordinates place_;
};

}  // namespace font
