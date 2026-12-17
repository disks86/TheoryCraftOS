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

#include "Font/WebFonts.hpp"
#include "Font/BundledFonts.hpp"
#include "Font/TrueType.hpp"
#include "Font/WoffDecode.hpp"

namespace font {

SharedPointer<const WebFontFile> load_web_font(allocators::IAllocator& allocator, ConstByteView data, uint64_t max_bytes) {
  SharedPointer<WebFontFile> file = SharedPointer<WebFontFile>::make(allocator, allocator);
  TrueTypeFont font(allocator);
  if (!file || !font_to_sfnt(data, &file->sfnt, max_bytes) || !font.parse(file->sfnt.view())) [[unlikely]] return SharedPointer<const WebFontFile>();
  return file;
}

namespace {

// Takes `ending` off the end of `name` if it is there (and is not all of it).
bool drop_ending(StringView* name, StringView ending) {
  if (name->size() <= ending.size() || !name->ends_with(ending)) return false;
  *name = name->first(name->size() - ending.size());
  return true;
}

}  // namespace

SharedPointer<const WebFontFile> load_local_font(allocators::IAllocator& allocator, StringView name, uint64_t max_bytes) {
  // Full names and PostScript names say the same with other separators: "Liberation Sans Bold Italic", "LiberationSans-BoldItalic".
  String plain(allocator);
  for (const char c : name) {
    if (c == ' ' || c == '-' || c == '_') continue;
    if (!plain.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c)) [[unlikely]] return SharedPointer<const WebFontFile>();
  }
  StringView family = plain.view();
  drop_ending(&family, "mt");
  if (!drop_ending(&family, "regular")) drop_ending(&family, "normal");
  const bool italic = drop_ending(&family, "italic") || drop_ending(&family, "oblique");
  const bool bold = drop_ending(&family, "bold");
  struct Known {
    StringView name;
    ArrayView<const BundledFontInfo> (*faces)();
  };
  static const Known kKnown[] = {
      {"tcossans", bundled_sans_faces}, {"arial", bundled_sans_faces}, {"helvetica", bundled_sans_faces}, {"liberationsans", bundled_sans_faces}, {"arimo", bundled_sans_faces},
      {"tcosserif", bundled_serif_faces}, {"timesnewroman", bundled_serif_faces}, {"timesnewromanps", bundled_serif_faces}, {"times", bundled_serif_faces},
      {"timesroman", bundled_serif_faces}, {"liberationserif", bundled_serif_faces}, {"tinos", bundled_serif_faces},
      {"tcosmono", bundled_mono_faces}, {"couriernew", bundled_mono_faces}, {"couriernewps", bundled_mono_faces}, {"courier", bundled_mono_faces},
      {"liberationmono", bundled_mono_faces}, {"cousine", bundled_mono_faces},
      {"tcosfallback", bundled_fallback_faces}, {"tcosscripture", bundled_scripture_faces}, {"tcossymbols", bundled_symbols_faces}, {"tcosarabic", bundled_arabic_faces},
  };
  for (const Known& known : kKnown) {
    if (!family.equals(known.name)) continue;
    for (const BundledFontInfo& face : known.faces())
      if ((face.weight >= 600) == bold && face.italic == italic) return load_web_font(allocator, face.woff, max_bytes);
  }
  return SharedPointer<const WebFontFile>();
}

}  // namespace font
