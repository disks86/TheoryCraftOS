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

// The fonts a page brings with it, from @font-face rules and from scripts (document.fonts): which there are, where their files come from, and the files that were
// loaded. The page declares what its style sheets say, asks FontSet::find_wanted() which of the faces the text on show needs, and has those loaded; font::WebFontList is what the font sets get.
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

// Where a face can come from, as text: an absolute address or a data: URL; "local:" and the name of a font of the system; "buffer:" and a number that the scripts of
// the page gave to bytes they made the font from.
class PageFonts {
 public:
  static constexpr uint64_t kMaxFileBytes = 8u << 20, kMaxTotalBytes = 32u << 20;   // (unpacked; as FontSet::kMaxSingleFontBytes and kMaxWebFontBytes)
  static constexpr uint32_t kMaxScriptFaces = 4096;
  static constexpr StringView kLocal = "local:", kBuffer = "buffer:";
  enum class SourceState : uint8_t { Unknown, Loaded, Failed };

  explicit PageFonts(allocators::IAllocator& allocator) : allocator_(allocator), css_faces_(allocator), script_faces_(allocator), files_(allocator), asked_(allocator) {}
  PageFonts(const PageFonts&) = delete;
  PageFonts& operator=(const PageFonts&) = delete;

  // Takes the @font-face rules of `sheet`, read again; addresses in it are relative to `base`. Files loaded before stay loaded. False if memory ran out.
  [[nodiscard]] bool declare(const StyleSheet& sheet, StringView base);
  // Loads the faces with these numbers, each from the first of its sources that gives a font. One that has none is marked as failed. list() is a new one then, and
  // `changed` true. Faces made by scripts are not loaded here, as scripts follow how that goes: their numbers are kept for take_asked(). False if memory ran out.
  [[nodiscard]] bool load(ArrayView<const uint32_t> wanted, IFontSource& source, bool* changed);
  // What the font sets use; null while the page has none. The faces of the rules come first, then the ones of scripts.
  const SharedPointer<const font::WebFontList>& list() const { return list_; }
  // Another number for every list().
  uint64_t version() const { return version_; }

  // The next of some sources, one on each line; `at` starts as 0. False after the last.
  static bool next_source(StringView sources, uint64_t* at, StringView* source);
  // The source `value` of a rule or a script as it is kept here: an address is made absolute with `base`. False if it cannot be, or memory ran out.
  [[nodiscard]] static bool absolute(allocators::IAllocator& allocator, StringView base, StringView value, String* out);
  // document.fonts: the face at `index` of the ones scripts added (one past the last: a new one) is `family` from `sources` (one on each line, addresses relative to `base`),
  // with the descriptors of `css`; and one taken out again, the bytes only it used with it. False if memory ran out or the index is wrong.
  [[nodiscard]] bool set_script_face(uint32_t index, StringView family, const FontFace& css, StringView sources, StringView base);
  [[nodiscard]] bool remove_script_face(uint32_t index);
  // The script faces that the text on show needs and that are not loaded, since the last time.
  void take_asked(List<uint32_t>* out);
  // What is known of a source, and the bytes a script got for it (for a "local:" one: they are looked up here): are they a font this system can use?
  SourceState state(StringView source) const;
  [[nodiscard]] bool store(StringView source, ConstByteView bytes);

 private:
  struct Face {
    explicit Face(allocators::IAllocator& allocator) : sources(allocator) {}
    SharedPointer<const font::WebFontFace> face;
    String sources;   // one on each line
  };
  struct File {
    explicit File(allocators::IAllocator& allocator) : address(allocator) {}
    String address;
    SharedPointer<const font::WebFontFile> data;   // null: it could not be had, or is no font
  };
  const File* find(StringView address) const;
  const File* fetch(StringView address, IFontSource& source);
  const File* keep(StringView address, SharedPointer<const font::WebFontFile> data);
  uint64_t room() const;
  [[nodiscard]] bool make_face(StringView family, const FontFace& css, Face* out);
  // Brings what the face says of its file up to what is known of its sources; `changed` is set if that is new. False if memory ran out.
  [[nodiscard]] bool settle(Face& face, bool* changed);
  [[nodiscard]] bool publish();
  void drop_unused_buffers();

  allocators::IAllocator& allocator_;
  List<Face> css_faces_, script_faces_;
  List<File> files_;
  List<uint32_t> asked_;
  uint64_t loaded_bytes_ = 0, version_ = 0;
  SharedPointer<const font::WebFontList> list_;
};

// `css`, the text of a style sheet that came from `base`, with the addresses in its url()s made absolute: they are relative to the sheet, not to the page that
// uses it. Appended to `out`. False if memory ran out.
[[nodiscard]] bool rebase_css_urls(allocators::IAllocator& allocator, StringView css, StringView base, String* out);

}  // namespace browser
