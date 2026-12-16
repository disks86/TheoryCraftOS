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

// A PDF document that is on show: a PdfDocument (Reader/PdfDocument.hpp) that a thread of its own reads, draws, searches and copies from, so that a page that
// takes long to draw holds up nothing. What shows the document says which pages it needs (want()) and takes what is there; each time there is more, `changed` is
// called. docs/PdfViewer.md.
//
//  - The thread exists only while there is something to do. Without threads (kernel::running() is false: the tests) the work is done in the call that asks for it.
//  - The document is used by one thread at a time (document_lock_); what it gave is shared, is not changed any more, and is found under lock_, which is held
//    only for moments. `changed` is called with neither held.
//  - What is on view comes first, then what is searched for, then the pages beside those on view. Drawing a page that nobody wants any more is given up.
#pragma once
#include "Document/Pdf/Reader/PdfDocument.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Graphics/GraphicsTypes.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace document::pdf {

// A place in the text of a document: before character `index` of a page (PageText::characters(); past the last one: its end).
struct TextPlace {
  static constexpr uint64_t kEnd = UINT64_MAX;
  uint32_t page = 0;
  uint64_t index = 0;
  bool operator==(const TextPlace& o) const { return page == o.page && index == o.index; }
  bool operator<(const TextPlace& o) const { return page != o.page ? page < o.page : index < o.index; }
};

class PdfPages {
 public:
  using IRect = xps::IRect;
  static constexpr uint64_t kMaxFileBytes = uint64_t{2} << 30;
  static constexpr uint64_t kMaxImageBytes = 192u << 20;   // of drawn pages that are kept
  static constexpr uint64_t kMaxContents = 64;             // pages whose text and links are kept
  static constexpr uint64_t kMaxCopied = 32u << 20;        // bytes of text that are copied at once
  static constexpr uint32_t kMaxLabels = 1u << 16;
  static constexpr uint32_t kMaxWanted = 32;

  enum class State : uint8_t { Empty, Reading, NeedsPassword, Ready, Failed };
  enum class Failure : uint8_t { None, File, TooLarge, NotPdf, Damaged, Security, OutOfMemory };
  struct Status {
    State state = State::Empty;
    Failure failure = Failure::None;
    filesystem::Status file = filesystem::Status::Ok;   // Failure::File: why
    uint32_t refusals = 0;                              // NeedsPassword: how many were given that were not right
    uint32_t serial = 0;                                // another one for each document
    uint64_t read = 0, size = 0;                        // Reading: bytes
  };

  struct PageSize {
    float width = 0, height = 0;   // points
  };
  // What is known of a document from the start.
  struct Info {
    explicit Info(allocators::IAllocator& a) : title(a), sizes(a), labels(a), outline(a) {}
    String title;
    List<PageSize> sizes;
    List<String> labels;           // what the pages call themselves; those past the last one are called by their number
    List<OutlineItem> outline;
    bool may_copy = true, may_print = true, encrypted = false, repaired = false;
  };
  struct Contents {
    explicit Contents(allocators::IAllocator& a) : text(a), links(a) {}
    uint32_t page = 0;
    PageText text;
    List<Link> links;
  };
  struct Image {
    explicit Image(allocators::IAllocator& a) : canvas(a) {}
    uint32_t page = 0;
    double scale = 1;              // pixels to the point
    IRect area;                    // of the page at that scale
    Canvas canvas;                 // it was drawn on
    uint64_t bytes = 0;            // 0: there was not enough memory to draw it
    uint64_t used = 0;             // (when it was last wanted)
    graphics::Surface surface();   // not valid(): not drawn
    bool covers(uint32_t p, double s, const IRect& a) const { return page == p && scale == s && a.x0 >= area.x0 && a.y0 >= area.y0 && a.x1 <= area.x1 && a.y1 <= area.y1; }
  };
  // `needed` of a page has to be there; if it is not, `area`, which holds it, is drawn.
  struct Wanted {
    uint32_t page = 0;
    double scale = 1;
    IRect needed, area;
    bool in_view = false;          // false: it may soon be
  };
  struct Found {
    uint32_t serial = 0;           // another one for each search
    bool running = false, found = false;
    bool wrapped = false;          // it went past the end, or the start, and on from the other
    bool any_text = false;         // of the pages that were looked at
    uint32_t pages_done = 0;
    uint32_t page = 0;
    uint64_t first = 0, last = 0;  // characters of the page
    Box box;
  };

  enum Change : uint32_t { kState = 1, kImages = 2, kContents = 4, kFound = 8, kCopied = 16 };

  explicit PdfPages(allocators::IAllocator& allocator);
  ~PdfPages() { shut_down(); }
  PdfPages(const PdfPages&) = delete;
  PdfPages& operator=(const PdfPages&) = delete;

  // `what`: Change bits. Called on the thread that did the work. Set it before anything else.
  void on_changed(void (*changed)(void* context, uint32_t what), void* context) { changed_ = changed, context_ = context; }

  // Reads a document; the one before goes away. `files` must outlive this object. False if memory ran out.
  bool open(filesystem::IFileSystem& files, StringView path);
  // After NeedsPassword.
  bool give_password(StringView password);
  void close();
  // Gives up what is going on and waits until it has ended. Nothing can be opened any more.
  void shut_down();
  bool idle();

  Status status();
  SharedPointer<const Info> info();        // null: not Ready

  // The pages that are needed now, those in view first; what was wanted before is wanted no longer.
  void want(ArrayView<const Wanted> pages);
  // Calls use(image) for what there is of a page, the oldest first. The pixels stay as they are as long as the pointer is kept.
  template <class F>
  void images(uint32_t page, F&& use) {
    kernel::ScopedMutex guard(lock_);
    for (const SharedPointer<Image>& i : images_)
      if (i->page == page) use(i);
  }
  SharedPointer<const Contents> contents(uint32_t page);   // null: not yet

  // Looks for `words` from byte `from` of the text of `page` (kEnd: its end) to the end and on from the start, or the other way.
  bool find(StringView words, uint32_t page, uint64_t from, bool backwards);
  void stop_finding();
  Found found();
  // Puts together the text between two places; take_copied() has it when kCopied is told. False if memory ran out.
  bool copy(TextPlace from, TextPlace to);
  bool take_copied(String* out, bool* whole);      // whole: false if there was more than can be copied

  // Draws a page here and now (for a printer). False if that is not possible.
  bool draw(uint32_t page, double scale, Canvas* canvas);

 private:
  struct Cancel final : ICancel {
    bool cancelled() const override { return __atomic_load_n(&on, __ATOMIC_ACQUIRE); }
    void set(bool v) { __atomic_store_n(&on, v, __ATOMIC_RELEASE); }
    bool on = false;
  };
  enum class Job : uint8_t { None, Open, Password, Close, Draw, Read, Find, Copy };
  struct Search {
    explicit Search(allocators::IAllocator& a) : words(a) {}
    String words;
    uint32_t page = 0, start = 0;
    uint64_t from = 0;
    bool backwards = false;
  };
  struct Copying {
    explicit Copying(allocators::IAllocator& a) : text(a) {}
    bool running = false, ready = false, whole = true;
    TextPlace at, to;
    String text;
  };

  void wake();                                                // work was added
  static void thread_main(void* self);
  bool step();                                                // does one job; false: there is none, and the thread is counted out
  Job choose(Wanted* wanted);                                 // (with lock_ held)
  const Wanted* missing(bool in_view) const;                  // (with lock_ held) the first one that is not drawn
  bool unread(bool in_view, Wanted* wanted) const;            // (with lock_ held) the first one whose text is not there; false: none
  void tell(uint32_t what) const { if (changed_ != nullptr) changed_(context_, what); }

  void do_open();
  void do_password();
  void opened(OpenResult result, bool password);
  void do_draw(const Wanted& wanted);
  void do_read(uint32_t page);
  void do_find();
  void do_copy();
  SharedPointer<Contents> read_contents(uint32_t page);       // from the document, or what is kept
  void keep(const SharedPointer<Contents>& contents);         // (with lock_ held)
  void keep(const SharedPointer<Image>& image);               // (with lock_ held)
  void drop_all();                                            // (with lock_ held)

  allocators::IAllocator& allocator_;
  void (*changed_)(void*, uint32_t) = nullptr;
  void* context_ = nullptr;

  kernel::Mutex document_lock_{true};                         // (fair: the printer gets its turn)
  UniquePointer<PdfDocument> document_;

  kernel::Mutex lock_;                                        // everything below
  Status status_;
  SharedPointer<Info> info_;
  filesystem::IFileSystem* files_ = nullptr;
  String path_, password_;
  bool open_asked_ = false, close_asked_ = false, password_asked_ = false;
  List<Wanted> wanted_;
  Wanted drawing_;
  bool drawing_now_ = false;
  List<SharedPointer<Image>> images_;
  List<SharedPointer<Contents>> contents_;                    // the one used last is at the end
  uint64_t clock_ = 0;                                        // counts calls of want()
  Found found_;
  Search search_;
  Copying copying_;
  bool active_ = false, shut_ = false;
  uint32_t threads_ = 0;                                      // (atomic) started and not yet finished
  Cancel cancel_;
};

}  // namespace document::pdf
