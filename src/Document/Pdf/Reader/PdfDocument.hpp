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

// A PDF document as a program that shows it needs it: its pages and how big they are, what they look like, what they say and where, their links, the outline,
// and the names of places in it. docs/PdfViewer.md describes how the parts fit together.
//
// Places on a page are given the way the page is shown: in points (1/72 inch), from its top left corner, rightwards and down, with the page turned as the
// file wants it. One thread at a time may use a document.
#pragma once
#include "Document/Pdf/Reader/PdfContent.hpp"
#include "Utility/String.hpp"

namespace document::pdf {

struct Destination {
  static constexpr uint32_t kNowhere = UINT32_MAX;
  enum class Fit : uint8_t { Place, Page, Width, Height };
  uint32_t page = kNowhere;
  Fit fit = Fit::Place;
  bool has_x = false, has_y = false;
  double x = 0, y = 0;   // of the place that goes to the top left
  double zoom = 0;       // 0: as it is
};

struct Action {
  explicit Action(allocators::IAllocator& allocator) : address(allocator) {}
  enum class Kind : uint8_t { None, Go, Web, File, NextPage, PreviousPage, FirstPage, LastPage } kind = Kind::None;
  Destination destination;
  String address;   // Web: where; File: the name of another file
};

struct Box {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool contains(double x, double y) const { return x >= x0 && x < x1 && y >= y0 && y < y1; }
};

struct Link {
  explicit Link(allocators::IAllocator& allocator) : action(allocator) {}
  Box box;
  Action action;
};

struct OutlineItem {
  explicit OutlineItem(allocators::IAllocator& allocator) : title(allocator), action(allocator) {}
  String title;
  uint32_t level = 0;
  bool open = false, has_children = false;
  Action action;
};

// What a page says, in the order of its content, with the spaces and line ends put in that its layout means.
class PageText final : public ITextSink {
 public:
  static constexpr uint64_t kMaxCharacters = 4u << 20;
  struct Character {
    uint32_t offset = 0, size = 0;   // in text()
    uint32_t line = 0;
    Box box;
  };
  explicit PageText(allocators::IAllocator& allocator) : text_(allocator), characters_(allocator) {}

  StringView text() const { return text_.view(); }
  ArrayView<const Character> characters() const { return characters_.view(); }
  bool complete() const { return !failed_; }
  // Finds `words` at or after byte `from` (before it: the last one that begins there), whatever the case, the kind of white space, and whether a word is divided at
  // the end of a line. The bytes it takes up; false if it is not there.
  bool find(StringView words, uint64_t from, bool backwards, uint64_t* begin, uint64_t* end) const;
  // The place between characters that is nearest to a point: an index into characters(), or their count.
  uint64_t place_at(double x, double y) const;
  // The word or the line around a place.
  void word_at(uint64_t place, uint64_t* first, uint64_t* last) const;
  void line_at(uint64_t place, uint64_t* first, uint64_t* last) const;
  // The text from one place to another.
  StringView between(uint64_t first, uint64_t last) const;
  // The characters that bytes [begin, end) of the text are: [*first, *last).
  void characters_of(uint64_t begin, uint64_t end, uint64_t* first, uint64_t* last) const;

  void clear();
  void character(StringView text, const Matrix& m, double advance, double ascent, double descent, bool vertical) override;

 private:
  uint64_t match(StringView words, uint64_t at) const;   // where it ends; 0: no match
  String text_;
  List<Character> characters_;
  bool failed_ = false;
  // The character before, to tell how the next one follows.
  Point end_, direction_;
  double size_ = 0;
  uint32_t line_ = 0;
};

class PdfDocument final : public IVisibility {
 public:
  static constexpr uint32_t kMaxPages = 1u << 20;

  explicit PdfDocument(allocators::IAllocator& allocator) : allocator_(allocator), file_(allocator), cache_(file_), pages_(allocator), numbers_(allocator), hidden_(allocator) {}

  // Put the bytes of the file into data(), then open it; after NeedsPassword again with another password.
  ByteBuffer& data() { return file_.data(); }
  OpenResult open(StringView password);

  uint32_t page_count() const { return static_cast<uint32_t>(pages_.count()); }
  // In points, as it is shown.
  void page_size(uint32_t page, double* width, double* height) const;
  // Draws `area` of the page, which is `scale` pixels to the point, onto `canvas` (as big as the area). False if it was cancelled or parts are missing because memory
  // ran out; what there is can still be shown.
  bool render(uint32_t page, double scale, const IRect& area, const ICancel* cancel, Canvas* canvas);
  bool text(uint32_t page, const ICancel* cancel, PageText* out);

  // The four below return false if memory ran out.
  [[nodiscard]] bool title(String* out);
  // What the page calls itself: "iv", "12", "A-3".
  [[nodiscard]] bool page_label(uint32_t page, String* out);
  [[nodiscard]] bool outline(List<OutlineItem>* out);
  [[nodiscard]] bool links(uint32_t page, List<Link>* out);
  bool may_copy() const { return file_.may_copy(); }
  bool may_print() const { return file_.may_print(); }
  bool repaired() const { return file_.repaired(); }
  bool encrypted() const { return file_.encrypted(); }
  File& file() { return file_; }

  bool visible(const Object& optional_content) override;

 private:
  static constexpr uint32_t kMaxDepth = 48;
  struct Page {
    Object dictionary, resources;
    Box box;            // in the page's own space: y upwards
    uint32_t turned = 0;   // 0 to 3 quarters, clockwise
    double unit = 1;
  };
  struct Inherited {
    Object resources, media, crop, rotate;
  };

  [[nodiscard]] bool add_pages(const Object& node, const Inherited& from, uint32_t depth, ::Dictionary<uint32_t, bool>* seen);
  [[nodiscard]] bool add_page(const Object& page, uint32_t number, const Inherited& from);
  Matrix to_display(const Page& page) const;
  void read_visibility();
  bool expression(const Object& e, uint32_t depth);
  bool group_visible(const Object& group);
  void draw_annotations(const Page& page, const Matrix& m, const ICancel* cancel, Canvas* canvas, bool* incomplete);
  [[nodiscard]] bool make_appearance(const Dictionary* annotation, StringView kind, ByteBuffer* content, Object* resources);
  Object named_destination(const Object& name);
  Object find_name(const Object& node, ConstByteView name, uint32_t depth);
  Destination destination_of(const Object& object, uint32_t depth = 0);
  [[nodiscard]] bool action_of(const Dictionary* d, Action* out);
  Object find_label(const Object& node, uint32_t page, uint32_t* first, uint32_t depth);

  allocators::IAllocator& allocator_;
  File file_;
  ContentCache cache_;
  List<Page> pages_;
  ::Dictionary<uint32_t, uint32_t> numbers_;   // object number to page
  ::Dictionary<uint32_t, bool> hidden_;        // optional content groups by object number: whether they are hidden
  bool all_hidden_ = false;
};

}  // namespace document::pdf
