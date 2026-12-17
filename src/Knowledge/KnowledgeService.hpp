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

// The work behind the Knowledge Base's window: the libraries that are here, downloads, the search, and the bookmarks, on threads of its own which exist only
// while there is something to do. The window asks for things and shows status(); `changed` (called on one of the threads, or in the caller) says that something is
// new. Without threads (kernel::running() is false: the tests) everything is done at once in the caller.
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Knowledge/ArchivePages.hpp"
#include "Knowledge/KnowledgeCatalog.hpp"
#include "Knowledge/KnowledgeDownload.hpp"
#include "Knowledge/KnowledgeSearch.hpp"
#include "Knowledge/KnowledgeStore.hpp"

namespace knowledge {

struct KnowledgeHost {
  filesystem::IFileSystem* files = nullptr;
  INetwork* network = nullptr;      // null: nothing can be downloaded. Used by one thread at a time
  INetwork* lists = nullptr;        // another one for the lists of libraries, so that they can be asked for during a long download; null: they wait for its end
  Clock clock;
  void (*changed)(void* context) = nullptr;
  void* context = nullptr;
};

struct KnowledgeStatus {
  explicit KnowledgeStatus(allocators::IAllocator& a) : job(a), job_file(a), result(a), detail(a) {}
  String job, job_file;                  // what is being fetched: its title and file; "": nothing
  Phase phase = Phase::Idle;
  uint64_t done = 0, total = 0, speed = 0;
  uint32_t waiting = 0;                  // behind it
  String result, detail;                 // how the last one ended; "": nothing to say
  bool failed = false;
  bool searching = false;                // for words in the libraries
  bool asking = false;                   // the Kiwix library
  bool some_words = false;               // no page has all the words that were looked for
  bool more_unread = false;              // more pages may have the words in quotation marks than were read
  uint64_t text_matches = 0;             // how many pages have them
  // These go up with every change of the libraries here, the offers, the pages found, and the bookmarks.
  uint32_t books_serial = 0, offers_serial = 0, found_serial = 0, bookmarks_serial = 0;
};

// A page the search found.
struct FoundPage {
  explicit FoundPage(allocators::IAllocator& a) : title(a), library(a), address(a), excerpt(a) {}
  String title, library, address;
  String excerpt;                        // comes a moment later
  uint32_t page = 0;
};
using FoundPages = List<UniquePointer<FoundPage>>;

struct Bookmark {
  explicit Bookmark(allocators::IAllocator& a) : title(a), library(a), offer(a), address(a) {}
  String title;                          // the page's
  String library;                        // the library's title
  String offer;                          // BookOffer::id, so that it still works when the library is replaced by a newer version
  String address;
};
using Bookmarks = List<UniquePointer<Bookmark>>;

class KnowledgeService final : public IBookShelf {
 public:
  static constexpr uint32_t kMostFound = 200, kMaxWaiting = 200, kMaxBookmarks = 500, kExcerpts = 40, kExcerptCharacters = 220;

  KnowledgeService(allocators::IAllocator& allocator, const KnowledgeHost& host);
  ~KnowledgeService();
  KnowledgeService(const KnowledgeService&) = delete;
  KnowledgeService& operator=(const KnowledgeService&) = delete;

  // Reads what is here. To be called once, before anything else.
  void start();

  [[nodiscard]] bool status(KnowledgeStatus* out) const;
  // use(...) with what there is at this moment; it must be quick and call nothing here. Offers are the collections, then what the Kiwix library answered.
  template <class F>
  void with_books(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const KnowledgeRecords&>(records_).view());
  }
  template <class F>
  void with_offers(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const BookOffers&>(offers_).view(), static_cast<const BookOffers&>(library_).view());
  }
  // Also which of the offers are being fetched or wait for it: use(books, offers, library, waiting(id)).
  template <class F>
  void with_everything(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    const auto waiting = [this](StringView offer) { return is_asked_for(offer); };
    use(static_cast<const KnowledgeRecords&>(records_).view(), static_cast<const BookOffers&>(offers_).view(), static_cast<const BookOffers&>(library_).view(), waiting);
  }
  template <class F>
  void with_found(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const FoundPages&>(found_).view());
  }
  template <class F>
  void with_bookmarks(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const Bookmarks&>(bookmarks_).view());
  }

  SharedPointer<Book> book_by_host(StringView host) override;
  SharedPointer<Book> book_by_file(StringView file) const;

  // The commands. False: not possible (no network, too many, no such library, already here or asked for).
  bool download(StringView offer);                         // a BookOffer::id; also the newer version of one that is here
  uint32_t download_set(StringView group, Tier tier);      // what is missing of a collection; how many were asked for
  uint64_t set_bytes(StringView group, Tier tier, uint32_t* count) const;      // how much that would be
  bool resume(StringView file);                            // a download that stopped
  bool import_file(StringView path);
  bool refresh_offers();
  bool ask_library(StringView words);                      // the Kiwix library, for archives
  void cancel();                                           // the one in progress; those waiting go on
  void cancel_all();
  bool remove(StringView file);                            // also an unfinished one
  // Looks for words in one library, or in all ("" for its file). "" forgets what was found.
  bool search(StringView words, StringView file);

  // The address of the page a library starts with, and of any page of it.
  [[nodiscard]] bool main_page(StringView file, String* address);
  [[nodiscard]] bool random_page(StringView file, String* address);
  // Copies what is at an address (a PDF, a table, ...) into a file in `folder`. A file of that name that is there is replaced if `replace` and it is not in use;
  // otherwise the copy gets a number.
  [[nodiscard]] Result export_entry(StringView address, StringView folder, bool replace, String* path);

  // Puts the page at the top of the list, or takes it out if it is there.
  bool toggle_bookmark(StringView title, StringView address);
  bool has_bookmark(StringView address) const;
  bool remove_bookmark(uint64_t index);
  // Its address in the version of the library that is here now. False if the library is not here.
  [[nodiscard]] bool bookmark_address(uint64_t index, String* address) const;
  // Dark pages, and the library that was chosen last.
  bool dark() const;
  void set_dark(bool dark);
  // How large the pages are shown, in percent.
  uint32_t zoom() const;
  void set_zoom(uint32_t percent);

 private:
  struct Job {
    enum class Kind : uint8_t { Book, Import, Offers, Library };
    explicit Job(allocators::IAllocator& a) : record(a), text(a) {}
    Kind kind = Kind::Book;
    KnowledgeRecord record;
    String text;      // the path, the words
  };
  struct OpenBook {
    explicit OpenBook(allocators::IAllocator& a) : file(a), offer(a) {}
    String file, offer;
    SharedPointer<Book> book;
  };

  bool is_asked_for(StringView offer) const;      // (with the lock)
  bool post(UniquePointer<Job> job);
  bool make_job(const BookOffer& offer, UniquePointer<Job>* out) const;
  // Downloads and imports are done on one lane, the lists on another if there is a network for it.
  uint32_t lane_of(const Job& job) const { return host_.lists && (job.kind == Job::Kind::Offers || job.kind == Job::Kind::Library); }
  INetwork& list_network() const { return host_.lists ? *host_.lists : *host_.network; }
  Progress& list_progress() { return progress_[host_.lists != nullptr]; }
  void wake_fetcher(uint32_t lane);
  void wake_finder();
  static void fetcher_main(void* self) { static_cast<KnowledgeService*>(self)->fetch(0); }
  static void lists_main(void* self) { static_cast<KnowledgeService*>(self)->fetch(1); }
  static void finder_main(void* self) { static_cast<KnowledgeService*>(self)->find(); }
  void fetch(uint32_t lane);
  void find();
  void fetch_book(Job& job);
  static void renamed(void* self, StringView file);      // (KnowledgeDownload::on_renamed())
  void fetch_offers();
  void fetch_library(StringView words);
  void search_now(StringView words, StringView file);
  void remove_now(StringView file);
  void reload();      // the folder of libraries
  void finished(StringView title, Result result, StringView detail);
  void list_trouble(StringView what, Result result, StringView detail);
  void load_settings();
  bool save_settings() const;
  void tell() const { if (host_.changed) host_.changed(host_.context); }
  static void on_progress(void* self, const Progress& progress);

  allocators::IAllocator& allocator_;
  KnowledgeHost host_;
  KnowledgeStore store_;

  mutable kernel::Mutex lock_;      // of everything up to the next comment
  KnowledgeStatus status_;
  KnowledgeRecords records_;
  BookOffers offers_, library_;
  List<UniquePointer<OpenBook>> open_;
  FoundPages found_;
  Bookmarks bookmarks_;
  bool dark_ = false;
  uint32_t zoom_ = 100;
  List<UniquePointer<Job>> jobs_;
  List<String> removals_;
  String wanted_, wanted_file_;     // to be looked for
  bool search_wanted_ = false, fetching_[2] = {}, finding_ = false, closing_ = false;
  uint64_t dice_ = 0;

  mutable kernel::Mutex settings_lock_;      // one save at a time
  kernel::Mutex reload_lock_;       // one reload() at a time
  uint32_t threads_ = 0;            // running (atomic)
  bool stop_search_ = false;        // (atomic) what is looked for is of no interest any more
  Progress progress_[2];            // of the lanes
};

}  // namespace knowledge
