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
#include "Allocators/IAllocator.hpp"
#include "Browser/Svg.hpp"
#include "Dom/Dom.hpp"
#include "ObjectContainer/List.hpp"
#include "Paint/DisplayList.hpp"
#include "Paint/Raster.hpp"
#include "Utility/UniquePointer.hpp"

namespace font { class FontSet; }

namespace browser {

class IObjectPainter;

// The pictures of what the <foreignObject>s of a page hold: painted from the groups the display list keeps for them (DisplayList::parts), and handed to the
// drawings, which draw them in their places among their shapes (ISvgParts).
class PartPictures final : public ISvgParts {
 public:
  explicit PartPictures(allocators::IAllocator& allocator) : allocator_(allocator), pictures_(allocator) {}
  PartPictures(const PartPictures&) = delete;
  PartPictures& operator=(const PartPictures&) = delete;

  // Paints the parts of `list` whose elements are in `doc` (those of the pages of frames are their pages' own) in place of what was there. `objects`
  // draws the pictures in them (null: none). False if memory ran out.
  [[nodiscard]] bool paint(const paint::DisplayList& list, font::FontSet& fonts, IObjectPainter* objects, const dom::Document& doc);
  void clear() { pictures_.clear(); }
  uint64_t count() const { return pictures_.count(); }
  // A number that changes whenever one of the pictures of the parts in this drawing does (0: it has none).
  uint64_t fingerprint(const dom::Node* svg) const;

  bool svg_part(const dom::Node* foreign_object, SvgPartPicture* out) override;

  // The largest picture of one part (what is past it is not shown).
  static constexpr int32_t kMaxSide = 4096;
  static constexpr uint64_t kMaxPixels = uint64_t{4} << 20;

 private:
  struct Picture {
    uint32_t element = 0;
    UniquePointer<paint::Pixmap> pixels;
    double x = 0, y = 0, width = 0, height = 0;   // in the element's box
    uint64_t hash = 0;
  };
  allocators::IAllocator& allocator_;
  List<Picture> pictures_;
  const dom::Document* doc_ = nullptr;
};

// The <foreignObject>s of a drawing in a file of its own (a .svg picture): the HTML in them is laid out and painted (with the file's own style sheets, at the
// drawing's natural size) when the drawing first asks for one.
class SvgFileParts final : public ISvgParts {
 public:
  SvgFileParts(allocators::IAllocator& allocator, SvgFile& file, font::FontSet* fonts) : allocator_(allocator), file_(file), fonts_(fonts), pictures_(allocator) {}

  bool svg_part(const dom::Node* foreign_object, SvgPartPicture* out) override;

 private:
  [[nodiscard]] bool lay_out();

  allocators::IAllocator& allocator_;
  SvgFile& file_;
  font::FontSet* fonts_;
  PartPictures pictures_;
  bool tried_ = false;
};

}  // namespace browser
