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

// The presentation of the Presenter application (docs/Presenter.md): slides, each a stack of shapes (text boxes, rectangles, ellipses,
// lines and pictures) on a background, with speaker notes and a transition. The text of a shape is a word processor document
// (WordProcessor/Document.hpp), so slides have the same fonts, styles, lists and alignment as documents do. No user interface, no fonts
// and no files: drawing (SlidePainter.hpp), the file format (Pptx.hpp) and the controls (Gui/Controls/SlideView.hpp, SlideList.hpp,
// SlideShowView.hpp) are built on it.
//
// Lengths are twips (1/20 point, 1440 to the inch), as the word processor's are; a slide is 19200 x 10800 of them (13.33 x 7.5 inches,
// 16:9) unless a file says otherwise.
//
// Every change can be taken back. A change to one slide is made through a SlideEdit, which keeps the slide as it was; adding, removing
// and moving slides are steps of their own. A run of typing in one shape is one step. A change that runs out of memory leaves the
// presentation as it was.
#pragma once
#include <stdint.h>

#include "Allocators/IAllocator.hpp"
#include "Media/Image.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"
#include "WordProcessor/Document.hpp"

namespace presentation {

using wordprocessor::Status;

// A rectangle on a slide, in twips from the slide's top left corner.
struct Box {
  int32_t x = 0, y = 0;
  uint32_t width = 0, height = 0;
  constexpr bool operator==(const Box&) const = default;
};

enum class ShapeKind : uint8_t { TextBox, Rectangle, Ellipse, Line, Picture };
// What a shape is for on its slide: the title and the body are what a new slide asks to be filled in ("Click to add title").
enum class Placeholder : uint8_t { None, Title, Subtitle, Body };
// Where the text stands in its shape when it does not fill it.
enum class Anchor : uint8_t { Top, Middle, Bottom };
enum class SlideLayout : uint8_t { Title, TitleAndContent, TitleOnly, Blank };
// How a slide comes onto the screen in a slide show.
enum class Transition : uint8_t { None, Fade, Push, Wipe, Count };

// A picture on a slide: the file it came from (kept so that saving does not encode it again, and loses nothing) and its pixels.
// Shared between the copies of a shape (undo steps, duplicates), never changed.
struct Picture {
  explicit Picture(allocators::IAllocator& allocator) : file(allocator), image(allocator) {}
  ByteBuffer file;
  media::ImageFormat format = media::ImageFormat::Unknown;
  media::Image image;
};

class Shape {
 public:
  static constexpr uint32_t kMinSize = 120;            // twips: no shape is made smaller than this on either side (a line may be flat)
  static constexpr uint16_t kMaxLineWidth = 240;       // twips: 12 points
  static constexpr uint16_t kDefaultLineWidth = 20;    // twips: 1 point
  static constexpr uint32_t kTextInsetX = 144, kTextInsetY = 72;   // twips: between the shape's edge and its text

  explicit Shape(allocators::IAllocator& allocator) : text(allocator) {}
  Shape(const Shape&) = delete;
  Shape& operator=(const Shape&) = delete;

  // True for the kinds that hold text (a line and a picture do not).
  bool has_text_body() const { return kind != ShapeKind::Line && kind != ShapeKind::Picture; }
  bool text_empty() const { return text.byte_count() == 0 && text.paragraph_count() <= 1; }

  uint32_t id = 0;                // names the shape on its slide; a copy of the slide (an undo step) keeps it
  uint64_t text_serial = 0;       // names this very object's text: what is laid out for it is kept under it
  Box box;
  uint32_t fill = 0;              // 0xAARRGGBB; alpha 0: not filled
  uint32_t line = 0;              // the outline (the stroke of a line); alpha 0: none
  uint16_t line_width = kDefaultLineWidth;   // twips
  ShapeKind kind = ShapeKind::TextBox;
  Placeholder placeholder = Placeholder::None;
  Anchor anchor = Anchor::Top;
  bool flip_h = false, flip_v = false;   // a line runs from the box's top left to its bottom right, unless flipped
  wordprocessor::Document text;
  SharedPointer<const Picture> picture;
};

class Slide {
 public:
  static constexpr uint32_t kMaxShapes = 500;
  static constexpr uint64_t kMaxNotesBytes = 64 * 1024;

  explicit Slide(allocators::IAllocator& allocator) : notes(allocator), allocator_(allocator), shapes_(allocator) {}
  Slide(const Slide&) = delete;
  Slide& operator=(const Slide&) = delete;

  // The shapes, the bottom one first.
  uint32_t shape_count() const { return static_cast<uint32_t>(shapes_.count()); }
  const Shape& shape(uint32_t index) const { return *shapes_[index]; }
  Shape& shape(uint32_t index) { return *shapes_[index]; }
  // Where the shape with this id is in the stack; -1 if there is none.
  int32_t index_of(uint32_t id) const;
  const Shape* find(uint32_t id) const;
  Shape* find(uint32_t id);
  // Names this state of the slide: it changes with every change. Pictures of the slide (thumbnails) are kept under it.
  uint64_t revision() const { return revision_; }

  // A new shape on top, with one empty paragraph in `style`. Null if memory ran out or the slide is full.
  Shape* add_shape(ShapeKind kind, const Box& box, const wordprocessor::TextStyle& style = wordprocessor::TextStyle(),
                   const wordprocessor::ParagraphStyle& paragraph = wordprocessor::ParagraphStyle());
  // A copy of `source` (which may be on another slide) on top, under a new id.
  Shape* add_copy(const Shape& source);
  bool remove_shape(uint32_t id);
  // Moves the shape to the top or the bottom of the stack. False if it is there already (or is not on the slide).
  bool bring_to_front(uint32_t id);
  bool send_to_back(uint32_t id);

  uint32_t background = 0xFFFFFFFF;   // 0xAARRGGBB, opaque
  Transition transition = Transition::None;
  String notes;                       // the speaker's notes: plain text, '\n' between lines

 private:
  friend class Deck;
  friend class SlideEdit;
  allocators::IAllocator& allocator_;
  List<UniquePointer<Shape>> shapes_;
  uint32_t next_id_ = 1;
  uint64_t revision_ = 0;
};

// Why a slide is changed: neighbouring changes of one kind to one shape (or to the notes) join into one undo step.
enum class EditKind : uint8_t { Other, Typing, Erasing, Notes };

class Deck {
 public:
  static constexpr uint32_t kDefaultWidth = 19200, kDefaultHeight = 10800;
  static constexpr uint32_t kMinSide = 1440, kMaxSide = 69120;   // one to forty-eight inches
  static constexpr uint32_t kMaxSlides = 2000;
  static constexpr uint32_t kMaxUndoSteps = 100;

  explicit Deck(allocators::IAllocator& allocator);
  Deck(const Deck&) = delete;
  Deck& operator=(const Deck&) = delete;
  allocators::IAllocator& allocator() const { return allocator_; }

  // The size of every slide, in twips.
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  // At least one, always (unless memory ran out while the presentation was made: then reset() again).
  uint32_t slide_count() const { return static_cast<uint32_t>(slides_.count()); }
  const Slide& slide(uint32_t index) const { return *slides_[index]; }

  // --- Changing the list of slides. Each is one undo step.
  // A new slide before `index` (at the end if `index` is the count), with the placeholders of `layout`.
  [[nodiscard]] Status insert_slide(uint32_t index, SlideLayout layout);
  // A copy of the slide, right after it.
  [[nodiscard]] Status duplicate_slide(uint32_t index);
  // InvalidData for the only slide: a presentation has one at least.
  [[nodiscard]] Status remove_slide(uint32_t index);
  // The slide at `from` goes to stand at `to`.
  [[nodiscard]] Status move_slide(uint32_t from, uint32_t to);

  // --- Undo. `*where` gets the slide (and the shape, 0 if none in particular) the change was to.
  struct Change {
    uint32_t slide = 0;
    uint32_t shape = 0;
  };
  bool can_undo() const { return undo_.count() != 0; }
  bool can_redo() const { return redo_.count() != 0; }
  bool undo(Change* where);
  bool redo(Change* where);
  // The next change starts a step of its own (the selection moved, the presentation was saved).
  void break_typing() { joinable_ = false; }
  // The changes made between begin_group() and end_group() are undone and redone together (a change to every slide). See DeckGroup.
  void begin_group() {
    group_ = ++next_group_;
    joinable_ = false;
  }
  void end_group() {
    group_ = 0;
    joinable_ = false;
  }

  // --- The file
  bool modified() const { return state_ != saved_state_; }
  void mark_saved() {
    saved_state_ = state_;
    joinable_ = false;
  }

  // --- Building a presentation (a new one, reading a file): no undo steps; the history is emptied.
  // One title slide, of the default size.
  [[nodiscard]] Status reset();
  // No slides at all, of the given size: what a file reader starts from. It adds slides with append_slide() and ends with finish().
  void start(uint32_t width, uint32_t height);
  // An empty slide at the end. Null if memory ran out or there are too many.
  Slide* append_slide();
  // Fills an empty slide with the placeholders of `layout`.
  [[nodiscard]] Status apply_layout(Slide* slide, SlideLayout layout) const;
  // What was built is the saved state. A presentation without slides gets one. False if memory ran out.
  [[nodiscard]] bool finish();

 private:
  friend class SlideEdit;
  struct Step {
    enum class Kind : uint8_t { Modify, Insert, Remove, Move };
    UniquePointer<Slide> slide;   // Modify: the slide as it was (as it became, once undone); Remove: the slide taken out
    uint32_t index = 0, to = 0;   // Move: from `index` to `to`
    uint32_t shape = 0;
    uint32_t group = 0;           // steps of one group (not 0) are undone and redone as one
    uint64_t state_before = 0, state_after = 0;
    Kind kind = Kind::Modify;
    EditKind edit = EditKind::Other;
  };
  UniquePointer<Slide> clone(const Slide& slide) const;
  UniquePointer<Slide> make_slide(SlideLayout layout) const;
  // Room for one more step, so that recording a change that was made cannot fail.
  [[nodiscard]] bool reserve_step();
  void record(UniquePointer<Step> step);
  // Does what `step` holds and turns it into its opposite. False if memory ran out (nothing changed).
  [[nodiscard]] bool swap_step(Step& step, Change* where);
  void forget_history();

  allocators::IAllocator& allocator_;
  List<UniquePointer<Slide>> slides_;
  List<UniquePointer<Step>> undo_, redo_;
  uint32_t width_ = kDefaultWidth, height_ = kDefaultHeight;
  uint64_t state_ = 0, saved_state_ = 0, next_state_ = 0;
  uint32_t group_ = 0, next_group_ = 0;
  bool joinable_ = false;   // the last step may take the next change of its kind
};

// Makes the changes made while it lives one undo step.
class DeckGroup {
 public:
  explicit DeckGroup(Deck& deck) : deck_(deck) { deck_.begin_group(); }
  ~DeckGroup() { deck_.end_group(); }
  DeckGroup(const DeckGroup&) = delete;
  DeckGroup& operator=(const DeckGroup&) = delete;

 private:
  Deck& deck_;
};

// A change to one slide. While it lives the slide may be changed freely through slide(); when it goes the change is one undo step (or
// part of the step before, for typing that goes on). cancel() puts the slide back as it was.
//
//   SlideEdit edit(deck, index);
//   if (!edit) return Status::OutOfMemory;
//   edit.slide().background = 0xFF202020;
class SlideEdit {
 public:
  // `shape` is the shape the change is to (0: the slide as a whole); it is what undo reports, and typing joins only within one shape.
  SlideEdit(Deck& deck, uint32_t slide, EditKind kind = EditKind::Other, uint32_t shape = 0);
  ~SlideEdit() { commit(); }
  SlideEdit(const SlideEdit&) = delete;
  SlideEdit& operator=(const SlideEdit&) = delete;
  // False if the change cannot be made: there is no such slide, or no memory to keep it as it was.
  explicit operator bool() const { return slide_ != nullptr; }
  Slide& slide() { return *slide_; }
  // Ends the change now (the destructor does it otherwise).
  void commit();
  void cancel();

 private:
  Deck& deck_;
  Slide* slide_ = nullptr;
  UniquePointer<Deck::Step> step_;   // empty: the change joins the last step
  uint32_t index_ = 0;
  EditKind kind_ = EditKind::Other;
};

// The picture in a file's bytes (PNG, JPEG, GIF, BMP, WebP ... whatever Media/ImageCodecs.hpp reads; the first frame of an animation).
// Null if it is not a picture, is larger than `kMaxPictureBytes`, or memory ran out.
inline constexpr uint64_t kMaxPictureBytes = 32ull << 20;
SharedPointer<const Picture> load_picture(allocators::IAllocator& allocator, ConstByteView file);

// The text styles a placeholder starts with.
wordprocessor::TextStyle placeholder_text_style(Placeholder placeholder);
wordprocessor::ParagraphStyle placeholder_paragraph_style(Placeholder placeholder);

}  // namespace presentation
