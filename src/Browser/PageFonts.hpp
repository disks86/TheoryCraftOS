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

// The fonts a page declares with @font-face: which there are, where their files come from, and the files that were loaded. The page declares what its style
// sheets say, asks FontSet::find_wanted() which of the faces the text on show needs, and has those loaded; font::WebFontList is what the font sets get.
#pragma once
#include "Browser/Css.hpp"
#include "Font/WebFonts.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace browser {

// Where the files come from (the page: through its service worker, the cache and the network).
class IFontSource {
 public:
  virtual void prefetch_font(StringView address) = 0;   // it will be asked for soon
  virtual bool fetch_font(StringView address, uint64_t limit, ByteBuffer* out) = 0;

 protected:
  IFontSource() = default;
  ~IFontSource() = default;
};

class PageFonts {
 public:
  static constexpr uint64_t kMaxFileBytes = 8u << 20, kMaxTotalBytes = 32u << 20;   // (unpacked; as FontSet::kMaxSingleFontBytes and kMaxWebFontBytes)

  explicit PageFonts(allocators::IAllocator& allocator) : allocator_(allocator), sources_(allocator), faces_(allocator), files_(allocator) {}
  PageFonts(const PageFonts&) = delete;
  PageFonts& operator=(const PageFonts&) = delete;

  // Takes the @font-face rules of `sheet`, read again; addresses in it are relative to `base`. Files loaded before stay loaded. False if memory ran out.
  [[nodiscard]] bool declare(const StyleSheet& sheet, StringView base);
  // Loads the faces with these numbers, each from the first of its sources that gives a font. One that has none is marked as failed. list() is a new one then.
  // False if memory ran out.
  [[nodiscard]] bool load(ArrayView<const uint32_t> wanted, IFontSource& source);
  // What the font sets use; null while the page declares none.
  const SharedPointer<const font::WebFontList>& list() const { return list_; }

 private:
  struct Face {
    uint32_t first_source = 0, source_count = 0;
  };
  struct File {
    explicit File(allocators::IAllocator& allocator) : address(allocator) {}
    String address;
    SharedPointer<const font::WebFontFile> data;   // null: it could not be had, or is no font
  };
  const File* find(StringView address) const;
  const File* fetch(StringView address, IFontSource& source);

  allocators::IAllocator& allocator_;
  List<String> sources_;      // absolute addresses (or data: URLs)
  List<Face> faces_;          // one for each face of list_
  List<File> files_;
  uint64_t loaded_bytes_ = 0;
  SharedPointer<const font::WebFontList> list_;
};

// `css`, the text of a style sheet that came from `base`, with the addresses in its url()s made absolute: they are relative to the sheet, not to the page that
// uses it. Appended to `out`. False if memory ran out.
[[nodiscard]] bool rebase_css_urls(allocators::IAllocator& allocator, StringView css, StringView base, String* out);

}  // namespace browser
