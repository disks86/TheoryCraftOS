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

#include "Database/Sqlite/Pager.hpp"
#include "Database/Sqlite/Sort.hpp"

namespace database::sqlite {

using filesystem::IFile;
using filesystem::OpenMode;
using filesystem::Status;

namespace {
constexpr uint8_t kJournalMagic[8] = {0xD9, 0xD5, 0x05, 0xF9, 0x20, 0xA1, 0x63, 0xD7};
constexpr char kFileMagic[16] = {'S', 'Q', 'L', 'i', 't', 'e', ' ', 'f', 'o', 'r', 'm', 'a', 't', ' ', '3', 0};
constexpr uint32_t kJournalHeaderBytes = 28;
constexpr uint32_t kVersionNumber = 3046001;   // the version of SQLite whose format this is

constexpr bool is_page_size(uint32_t n) { return n >= 512 && n <= 65536 && (n & (n - 1)) == 0; }
constexpr uint64_t round_up(uint64_t n, uint64_t unit) { return (n + unit - 1) / unit * unit; }

// (as ByteBuffer::put32 writes it)
uint32_t get32_little(ConstByteView b) { return __builtin_bswap32(get32(b, 0)); }

uint32_t journal_checksum(uint32_t nonce, ConstByteView page) {
  uint32_t sum = nonce;
  for (int64_t i = static_cast<int64_t>(page.size()) - 200; i > 0; i -= 200) sum += page[static_cast<uint64_t>(i)];
  return sum;
}
}  // namespace

const char* journal_mode_name(JournalMode mode) {
  static const char* const kNames[] = {"delete", "persist", "off", "truncate", "memory", "wal"};
  return kNames[static_cast<uint8_t>(mode)];
}

void PageRef::release() {
  if (!page_) return;
  Page* page = page_;
  page_ = nullptr;
  if (--page->pins == 0) pager_->unpin(page);
}

Pager::Pager(allocators::IAllocator& allocator, Fault& fault)
    : allocator_(allocator), fault_(fault), pages_(allocator), by_number_(allocator), journal_entries_(allocator), journaled_(allocator), savepoints_(allocator), scratch_(allocator) {}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The cache

void Pager::list_add(Page* page) {
  page->older = newest_;
  page->newer = nullptr;
  if (newest_) newest_->newer = page;
  newest_ = page;
  if (!oldest_) oldest_ = page;
}

void Pager::list_remove(Page* page) {
  if (page->newer) page->newer->older = page->older;
  else if (newest_ == page) newest_ = page->older;
  if (page->older) page->older->newer = page->newer;
  else if (oldest_ == page) oldest_ = page->newer;
  page->newer = page->older = nullptr;
}

void Pager::unpin(Page* page) {
  if (page->orphan) {
    (void)pages_.erase(page);
    return;
  }
  if (!page->dirty) list_add(page);
}

void Pager::discard(Page* page) {
  (void)by_number_.remove(page->number);
  if (page->dirty) --dirty_count_;
  else if (page->pins == 0) list_remove(page);
  if (page->pins == 0) (void)pages_.erase(page);
  else page->orphan = true;
}

void Pager::drop_cache() {
  ObjectCursor cursor;
  for (bool more = pages_.first(&cursor); more;) {
    Page* page = pages_.element(cursor);
    more = pages_.next(&cursor);
    if (!page->orphan) discard(page);
  }
  cache_version_ = 0;
}

bool Pager::add_to_cache(uint32_t number, Page** out) {
  const uint64_t limit = cache_pages_ ? cache_pages_ : kDefaultCacheBytes / page_size_;
  while (pages_.count() >= limit && oldest_) discard(oldest_);
  Page* page = pages_.emplace(allocator_, number);
  if (!page) [[unlikely]] return false;
  page->data = allocate_view<uint8_t>(allocator_, page_size_, 64);
  if (page->data.empty() || !by_number_.put(number, page)) [[unlikely]] {
    (void)pages_.erase(page);
    return false;
  }
  *out = page;
  return true;
}

bool Pager::read_page(uint32_t number, ByteView out) {
  if (uses_wal()) {
    kernel::ScopedMutex lock(shared_->mutex);
    const uint32_t frame = shared_->wal.find(number, writing() ? ~uint32_t{0} : wal_mark_);
    if (frame) return read_exactly(*shared_->wal.file, shared_->wal.frame_offset(frame) + WalState::kFrameHeaderBytes, out, false, fault_);
  }
  return read_exactly(*shared_->database, uint64_t{number - 1} * page_size_, out, true, fault_);
}

bool Pager::get(uint32_t number, PageRef* out) {
  if (Page** found = by_number_.find(number)) {
    Page* page = *found;
    if (page->pins == 0 && !page->dirty) list_remove(page);
    *out = PageRef(this, page);
    return true;
  }
  if (number == 0 || number > page_count_ || number == lock_page()) [[unlikely]] return fault_.corrupt();
  Page* page;
  if (!add_to_cache(number, &page)) [[unlikely]] return false;
  if (!read_page(number, page->data)) [[unlikely]] {
    page->pins = 0;
    list_add(page);
    discard(page);
    return false;
  }
  *out = PageRef(this, page);
  return true;
}

bool Pager::get_fresh(uint32_t number, PageRef* out) {
  if (number == 0 || number == lock_page()) [[unlikely]] return fault_.corrupt();
  if (number <= page_count_) {
    if (!get(number, out) || !make_writable(*out)) [[unlikely]] return false;
  } else {
    if (number == ~uint32_t{0}) [[unlikely]] return fault_.set(Code::Full);
    Page* page;
    if (Page** found = by_number_.find(number)) {   // a page that was cut off in this transaction: what it held may still have to be saved
      page = *found;
      if (page->pins == 0 && !page->dirty) list_remove(page);
    } else {
      if (!add_to_cache(number, &page)) [[unlikely]] return false;
      uint32_t known = original_pages_;
      for (const UniquePointer<Savepoint>& point : savepoints_) known = point->page_count > known ? point->page_count : known;
      if (number > known) page->data.fill(0);
      else if (!read_page(number, page->data)) [[unlikely]] {
        list_add(page);
        return false;
      }
    }
    *out = PageRef(this, page);
    page_count_ = number;
    if (!make_writable(*out)) [[unlikely]] return false;
  }
  out->writable().fill(0);
  out->page()->compact = false;
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Opening and the header

bool Pager::open(FileRegistry& registry, filesystem::IFileSystem* files, StringView path, bool create) {
  close();
  registry_ = &registry;
  return registry.open(files, path, create, &shared_, fault_);
}

void Pager::close() {
  if (!shared_) return;
  (void)end();
  drop_cache();
  {
    kernel::ScopedMutex lock(shared_->mutex);
    // The last one out copies the log to the database and removes it, so that the database is one file again.
    if (shared_->connections == 1 && shared_->wal.active && !shared_->read_only && !in_memory()) {
      Fault ignored(allocator_);
      bool busy = false;
      if (shared_->wal.committed == 0 || (checkpoint_locked(&busy) && !busy)) {
        shared_->wal.file.reset();
        shared_->wal.reset_frames();
        shared_->wal.page_size = 0;
        (void)shared_->remove_side_file("-wal", ignored);
        (void)shared_->remove_side_file("-shm", ignored);
      } else if (!busy) {
        fault_.clear();   // (the log stays, and with it everything that is in it)
      }
    }
  }
  registry_->close(shared_);
}

bool Pager::set_layout(uint32_t page_size, uint32_t reserved) {
  if (page_count_ != 0 || changed_ || !is_page_size(page_size) || reserved > 255 || page_size - reserved < 480) return false;
  if (page_size != page_size_) drop_cache();
  page_size_ = page_size;
  reserved_ = reserved;
  return true;
}

bool Pager::load_header() {
  uint8_t head[100];
  uint64_t file_bytes = shared_->database->size();
  const WalState& wal = shared_->wal;
  uint32_t size = 0;
  if (wal.active && wal_mark_) {
    size = wal.page_size;   // (and begin_read() took the number of pages from the log's last commit)
  } else {
    if (file_bytes == 0) {
      if (cache_version_ != read_version_) drop_cache();
      cache_version_ = read_version_;
      page_count_ = 0;
      return true;
    }
    if (file_bytes < 512) [[unlikely]] return fault_.set(Code::NotADb);
    if (!read_exactly(*shared_->database, 0, ByteView(head), false, fault_)) [[unlikely]] return false;
    if (!ConstByteView(head, 16).equals(ConstByteView(reinterpret_cast<const uint8_t*>(kFileMagic), 16))) return fault_.set(Code::NotADb);
    size = get16(ConstByteView(head), 16);
    if (size == 1) size = 65536;
    const ConstByteView stamp(head + 24, 16);
    if (!stamp.equals(ConstByteView(cache_stamp_, 16))) {
      drop_cache();
      (void)ByteView(cache_stamp_, 16).copy_from(stamp);
    }
    page_count_ = 1;   // (until the header says more)
  }
  if (!is_page_size(size)) [[unlikely]] return fault_.set(Code::NotADb);
  if (cache_version_ != read_version_ || size != page_size_) drop_cache();
  page_size_ = size;
  cache_version_ = read_version_;
  PageRef first;
  if (!get(1, &first)) [[unlikely]] return false;
  const ConstByteView page = first.data();
  if (!page.first(16).equals(ConstByteView(reinterpret_cast<const uint8_t*>(kFileMagic), 16))) [[unlikely]] return fault_.set(Code::NotADb);
  const uint32_t stated_size = get16(page, 16);
  if ((stated_size == 1 ? 65536 : stated_size) != size || page[21] != 64 || page[22] != 32 || page[23] != 32 || page[19] > 2) [[unlikely]] return fault_.set(Code::NotADb);
  reserved_ = page[20];
  if (size - reserved_ < 480) [[unlikely]] return fault_.set(Code::NotADb);
  if (!(wal.active && wal_mark_)) {
    const uint64_t in_file = file_bytes / size;
    const uint32_t stated = get32(page, 28);
    page_count_ = static_cast<uint32_t>(in_file > 0xFFFFFFFE ? 0xFFFFFFFE : in_file);
    if (stated != 0 && get32(page, 24) == get32(page, 92)) {
      if (stated > in_file) [[unlikely]] return fault_.corrupt();
      page_count_ = stated;
    }
    if (page_count_ == 0) [[unlikely]] return fault_.corrupt();
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Transactions

bool Pager::begin_read() {
  if (state_ != State::Idle) return true;
  if (!shared_) [[unlikely]] return fault_.set(Code::Misuse);
  {
    kernel::ScopedMutex lock(shared_->mutex);
    if (shared_->pending || shared_->exclusive) return fault_.set(Code::Busy);
    if (!shared_->readers.push_back(this)) [[unlikely]] return false;
    if (!clean_up_locked()) {
      (void)shared_->readers.remove_at(shared_->readers.count() - 1);
      return false;
    }
    wal_mark_ = shared_->wal.committed;
    page_count_ = shared_->wal.database_pages;
    read_version_ = shared_->version;
    state_ = State::Reading;
  }
  if (load_header()) return true;
  (void)end();
  return false;
}

// What has to be done before a database can be read: undo what a crash left half done, and look for a write-ahead log.
bool Pager::clean_up_locked() {
  if (in_memory() || shared_->wal.active) return true;
  if (!shared_->writer && !recover_journal()) return false;
  uint8_t versions[2] = {0, 0};
  if (shared_->database->size() >= 100 && !read_exactly(*shared_->database, 18, ByteView(versions), false, fault_)) [[unlikely]] return false;
  uint64_t log_size;
  const bool has_log = shared_->side_file_exists("-wal", &log_size);
  if (versions[1] != 2 && !(has_log && log_size > 0)) return true;
  if (shared_->writer) return true;   // (somebody is just switching to WAL mode)
  if (has_log && shared_->database->size() == 0) {   // left over from another database of the same name
    return shared_->read_only || shared_->remove_side_file("-wal", fault_);
  }
  return open_wal();
}

bool Pager::begin_write() {
  if (state_ == State::Writing) return true;
  if (state_ == State::Idle && !begin_read()) return false;
  if (read_only()) return fault_.set(Code::ReadOnly);
  if (page_count_) {
    PageRef first;
    if (!get(1, &first)) [[unlikely]] return false;
    if (first.data()[18] > 2) return fault_.set(Code::ReadOnly);   // a format that came after this program
  }
  kernel::ScopedMutex lock(shared_->mutex);
  if (shared_->writer) return fault_.set(Code::Busy);
  if (shared_->wal.active && wal_mark_ != shared_->wal.committed) return fault_.set(Code::BusySnapshot);
  shared_->writer = this;
  state_ = State::Writing;
  original_pages_ = page_count_;
  changed_ = prepared_ = file_touched_ = false;
  return true;
}

bool Pager::try_exclusive() {
  kernel::ScopedMutex lock(shared_->mutex);
  shared_->pending = true;   // (no new readers: the old ones go sooner or later)
  if (shared_->readers.count() > 1) return false;
  shared_->exclusive = true;
  return true;
}

bool Pager::lock_exclusive() {
  if (writing()) return true;
  if (!begin_write()) return false;
  if (uses_wal() || try_exclusive()) return true;   // (in WAL mode readers do not mind)
  kernel::ScopedMutex lock(shared_->mutex);
  shared_->writer = nullptr;
  shared_->pending = false;
  state_ = State::Reading;
  return fault_.set(Code::Busy);
}

void Pager::forget_changes() {
  savepoints_.clear();
  journal_entries_.clear();
  journaled_.clear();
  journal_.reset();
  journal_end_ = journal_header_ = 0;
  journal_unsynced_ = journal_records_ = 0;
  changed_ = prepared_ = file_touched_ = false;
  replacement_ = nullptr;
  super_written_ = truncated_ = false;
}

bool Pager::end() {
  if (state_ == State::Idle) return true;
  bool ok = true;
  if (state_ == State::Writing) {
    if (changed_ || journal_) {
      ok = undo();
      drop_cache();
    }
    forget_changes();
  }
  kernel::ScopedMutex lock(shared_->mutex);
  for (uint64_t i = 0; i < shared_->readers.count(); ++i)
    if (shared_->readers[i] == this) {
      (void)shared_->readers.remove_at(i);
      break;
    }
  if (shared_->writer == this) {
    shared_->writer = nullptr;
    shared_->pending = shared_->exclusive = false;
  }
  state_ = State::Idle;
  return ok;
}

bool Pager::undo() {
  Fault ignored(allocator_);
  if (uses_wal()) {
    kernel::ScopedMutex lock(shared_->mutex);
    WalState& wal = shared_->wal;
    wal.drop_behind(wal.committed);
    wal.checksum = wal.committed_checksum;
    return true;
  }
  if (!journal_) return true;
  if (file_touched_) {
    // (pages are written as they were, page by page, and only then is the journal removed: if anything fails it stays, and the next one to open the file finishes)
    ByteView page = allocate_view<uint8_t>(allocator_, page_size_);
    if (page.empty()) [[unlikely]] return false;
    bool ok = true;
    for (const JournalEntry& entry : journal_entries_)
      ok = ok && read_exactly(*journal_, entry.offset, page, false, ignored) && write_exactly(*shared_->database, uint64_t{entry.page - 1} * page_size_, page, ignored);
    release_view(allocator_, page);
    ok = ok && shared_->database->resize(uint64_t{original_pages_} * page_size_) == Status::Ok && shared_->database->flush() == Status::Ok;
    if (!ok) [[unlikely]] return false;
  }
  journal_.reset();
  const bool in_file = mode_ != JournalMode::Memory && mode_ != JournalMode::Off;
  return !in_file || shared_->remove_side_file("-journal", ignored);
}

bool Pager::sync(IFile& file, uint32_t level) {
  if (synchronous_ < level) return true;
  const Status s = file.flush();
  return s == Status::Ok || file_failure(fault_, s);
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Changing pages

// Makes sure that every savepoint can bring back the page as it is now. `clean`: it is the same in the file or the log.
bool Pager::save_for_savepoints(const Page& page, bool clean, bool in_journal) {
  SharedPointer<ByteBuffer> copy;
  for (UniquePointer<Savepoint>& point : savepoints_) {
    if (page.number > point->page_count || point->saved.contains(page.number)) continue;
    if (uses_wal() && clean) {
      if (!point->reload.push_back(page.number)) [[unlikely]] return false;
    } else if (uses_wal() || !in_journal) {
      if (!copy) {
        copy = SharedPointer<ByteBuffer>::make(allocator_, allocator_);
        if (!copy || !copy->put32(page.number) || !copy->append(page.data)) [[unlikely]] return false;
      }
      if (!point->copies.push_back(copy)) [[unlikely]] return false;
    }
    if (!point->saved.add(page.number)) [[unlikely]] return false;
  }
  return true;
}

bool Pager::prepare_page(Page* page) {
  if (state_ != State::Writing) [[unlikely]] return fault_.set(Code::ReadOnly);
  const uint64_t limit = spill_pages_ ? spill_pages_ : (uint64_t{64} << 20) / page_size_;
  if (dirty_count_ >= limit && !spill()) [[unlikely]] return false;
  const bool was_clean = !page->dirty;
  bool in_journal = true;   // whether the journal that is being written has the page as it is now
  if (!uses_wal()) {
    in_journal = false;
    if (!journal_ && !open_journal()) [[unlikely]] return false;
    if (page->number <= original_pages_ && !journaled_.contains(page->number)) {
      if (!journal_page(*page)) [[unlikely]] return false;
      in_journal = true;
    }
  }
  if (!save_for_savepoints(*page, was_clean, in_journal)) [[unlikely]] return false;
  if (was_clean) {
    page->dirty = true;
    ++dirty_count_;
  }
  page->ready = epoch_;
  changed_ = true;
  return true;
}

void Pager::truncate(uint32_t pages) {
  if (pages >= page_count_) return;
  ObjectCursor cursor;
  for (bool more = pages_.first(&cursor); more;) {
    Page* page = pages_.element(cursor);
    more = pages_.next(&cursor);
    // A page that a savepoint may want back is in that savepoint or in the journal only if it was changed: the others are still in the file.
    if (!page->orphan && page->number > pages && !page->dirty) discard(page);
  }
  page_count_ = pages;
  changed_ = truncated_ = true;
}

bool Pager::open_journal() {
  mode_ = in_memory() ? JournalMode::Memory : mode_;
  if (mode_ == JournalMode::Memory || mode_ == JournalMode::Off) {
    UniquePointer<MemoryFile> file = UniquePointer<MemoryFile>::make(allocator_, allocator_);
    if (!file) [[unlikely]] return false;
    journal_ = util::move(file);
  } else if (!shared_->open_side_file("-journal", mode_ == JournalMode::Persist ? OpenMode::CreateOrOpen : OpenMode::CreateTruncate, &journal_, fault_)) {
    return false;
  }
  nonce_ = static_cast<uint32_t>(random_number());
  journal_end_ = journal_header_ = 0;
  journal_records_ = journal_unsynced_ = 0;
  return write_journal_header();
}

bool Pager::write_journal_header() {
  uint8_t sector[kSectorBytes] = {};
  const ByteView head(sector);
  (void)head.copy_from(ConstByteView(kJournalMagic));
  put32(head, 8, 0);   // the number of records: filled in when they are safe
  put32(head, 12, nonce_);
  put32(head, 16, original_pages_);
  put32(head, 20, kSectorBytes);
  put32(head, 24, page_size_);
  journal_header_ = round_up(journal_end_, kSectorBytes);
  if (!write_exactly(*journal_, journal_header_, head, fault_)) [[unlikely]] return false;
  journal_end_ = journal_header_ + kSectorBytes;
  journal_records_ = 0;
  return true;
}

bool Pager::journal_page(const Page& page) {
  // After the journal was made safe a new header counts what follows, so that the old count is never written over.
  if (journal_records_ && journal_unsynced_ == 0 && !write_journal_header()) [[unlikely]] return false;
  scratch_.clear();
  if (!scratch_.put_zeros(4) || !scratch_.append(page.data) || !scratch_.put_zeros(4)) [[unlikely]] return false;
  const ByteView record = scratch_.writable_view();
  put32(record, 0, page.number);
  put32(record, 4 + page_size_, journal_checksum(nonce_, page.data));
  if (!journaled_.add(page.number) || !journal_entries_.push_back(JournalEntry{page.number, journal_end_ + 4})) [[unlikely]] return false;
  if (!write_exactly(*journal_, journal_end_, record, fault_)) [[unlikely]] return false;
  journal_end_ += record.size();
  ++journal_records_;
  ++journal_unsynced_;
  return true;
}

bool Pager::sync_journal() {
  if (!journal_) return true;
  if (journal_unsynced_ == 0 && journal_records_) return true;
  // A journal that is kept can have a header of an older transaction right behind the new records: it must not look like a part of this one.
  const uint64_t next = round_up(journal_end_, kSectorBytes);
  if (journal_->size() >= next + sizeof kJournalMagic) {
    uint8_t magic[sizeof kJournalMagic];
    if (!read_exactly(*journal_, next, ByteView(magic), false, fault_)) [[unlikely]] return false;
    static constexpr uint8_t kZero[1] = {};
    if (ConstByteView(magic).equals(ConstByteView(kJournalMagic)) && !write_exactly(*journal_, next, ConstByteView(kZero), fault_)) [[unlikely]] return false;
  }
  if (!sync(*journal_)) [[unlikely]] return false;
  uint8_t count[4];
  put32(ByteView(count), 0, journal_records_);
  if (!write_exactly(*journal_, journal_header_ + 8, ConstByteView(count), fault_) || !sync(*journal_)) [[unlikely]] return false;
  if (journal_header_ == 0 && synchronous_ && mode_ != JournalMode::Memory && mode_ != JournalMode::Off) shared_->sync_names();   // (the new file's name has to last as well)
  journal_unsynced_ = 0;
  return true;
}

bool Pager::collect_dirty(List<Page*>* out) {
  if (!out->reserve(dirty_count_)) [[unlikely]] return dirty_count_ == 0;
  ObjectCursor cursor;
  for (bool more = pages_.first(&cursor); more; more = pages_.next(&cursor)) {
    Page* page = pages_.element(cursor);
    if (page->dirty && !page->orphan && page->number <= page_count_ && !out->push_back(page)) [[unlikely]] return false;
  }
  sort(out->view(), [](const Page* a, const Page* b) { return a->number < b->number; });
  return true;
}

bool Pager::write_page_to_file(uint32_t number, ConstByteView data) {
  file_touched_ = true;
  return write_exactly(*shared_->database, uint64_t{number - 1} * page_size_, data, fault_);
}

bool Pager::write_dirty_pages(bool unpinned_only) {
  List<Page*> dirty(allocator_);
  if (!collect_dirty(&dirty)) [[unlikely]] return false;
  // A file that grows by much is made longer at once rather than page by page.
  uint32_t highest = 0;
  for (const Page* page : dirty)
    if (!(unpinned_only && page->pins) && page->number > highest) highest = page->number;
  const uint64_t bytes = uint64_t{highest} * page_size_;
  if (bytes > shared_->database->size() + 16 * uint64_t{page_size_}) {
    file_touched_ = true;
    const Status s = shared_->database->resize(bytes);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
  }
  for (Page* page : dirty) {
    if (unpinned_only && page->pins) continue;
    if (!write_page_to_file(page->number, page->data)) [[unlikely]] return false;
    page->dirty = false;
    page->ready = 0;
    --dirty_count_;
    if (page->pins == 0) list_add(page);
  }
  return true;
}

// Writes changed pages out before the transaction ends, so that a big one does not fill the memory.
bool Pager::spill() {
  if (replacement_ || in_memory()) return true;
  if (uses_wal()) return append_frames(false);
  if (!try_exclusive()) {   // somebody still reads the file: go on in memory
    kernel::ScopedMutex lock(shared_->mutex);
    shared_->pending = false;
    return true;
  }
  return sync_journal() && write_dirty_pages(true);
}

bool Pager::prepare_commit(StringView super_journal) {
  if (state_ != State::Writing || !changed_ || prepared_) return true;
  if (page_count_ && !replacement_) {
    PageRef first;
    if (!get(1, &first)) [[unlikely]] return false;
    // (with a log the first page is left out if nothing else in it changed: the log itself tells readers that there is something new)
    if (!uses_wal() || first.page()->dirty || dirty_count_ == 0 || get32(first.data(), 28) != page_count_) {
      if (!make_writable(first)) [[unlikely]] return false;
      const ByteView page = first.writable();
      const uint32_t counter = get32(page, 24) + 1;
      put32(page, 24, counter);
      put32(page, 28, page_count_);
      put32(page, 92, counter);
      put32(page, 96, kVersionNumber);
    }
  }
  if (uses_wal()) {
    if (replacement_) {
      if (replacement_->page_size_ != page_size_ || replacement_->reserved_ != reserved_) [[unlikely]] return fault_.set(Code::Internal);
      PageRef old;
      if (!get(1, &old)) [[unlikely]] return false;
      const uint32_t counter = get32(old.data(), 24) + 1;
      old.release();
      Pager& source = *replacement_;
      replacement_ = nullptr;   // (so that pages can be spilled)
      for (uint32_t i = 1; i <= source.page_count(); ++i) {
        if (i == lock_page()) continue;
        PageRef from, to;
        if (!source.get(i, &from) || !get_fresh(i, &to)) [[unlikely]] return false;
        (void)to.writable().copy_from(from.data());
        if (i != 1) continue;
        put32(to.writable(), 24, counter);
        put32(to.writable(), 92, counter);
        to.writable()[18] = to.writable()[19] = 2;
      }
      truncate(source.page_count());
    }
    prepared_ = append_frames(true);
    return prepared_;
  }
  if (!journal_ && !open_journal()) [[unlikely]] return false;
  // Pages that fall off the end are gone once the file is cut: they have to be in the journal too. A new content takes the place of all.
  const uint32_t final_pages = replacement_ ? replacement_->page_count() : page_count_;
  for (uint32_t i = replacement_ ? 1 : final_pages + 1; i <= original_pages_; ++i) {
    if (journaled_.contains(i) || i == lock_page()) continue;
    Page old(allocator_, i);
    old.data = allocate_view<uint8_t>(allocator_, page_size_);
    if (old.data.empty() || !read_page(i, old.data) || !journal_page(old)) [[unlikely]] return false;
  }
  if (!try_exclusive()) return fault_.set(Code::Busy);
  if (!super_journal.empty() && mode_ != JournalMode::Memory && mode_ != JournalMode::Off) {
    scratch_.clear();
    uint32_t sum = 0;
    for (char c : super_journal) sum += static_cast<uint32_t>(static_cast<int8_t>(c));
    if (!scratch_.put_zeros(4) || !scratch_.append(super_journal.bytes()) || !scratch_.put_zeros(8) || !scratch_.append(ConstByteView(kJournalMagic))) [[unlikely]] return false;
    const ByteView record = scratch_.writable_view();
    put32(record, 0, lock_page());
    put32(record, 4 + super_journal.size(), static_cast<uint32_t>(super_journal.size()));
    put32(record, 8 + super_journal.size(), sum);
    const uint64_t at = round_up(journal_end_, kSectorBytes);
    if (!write_exactly(*journal_, at, record, fault_)) [[unlikely]] return false;
    journal_end_ = at + record.size();
    super_written_ = true;
    ++journal_unsynced_;
    const Status s = journal_->resize(journal_end_);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
  }
  if (!sync_journal()) [[unlikely]] return false;
  if (replacement_) {
    uint8_t counter[4];
    if (!read_exactly(*shared_->database, 24, ByteView(counter), true, fault_)) [[unlikely]] return false;
    put32(ByteView(counter), 0, get32(ConstByteView(counter), 0) + 1);
    file_touched_ = true;
    for (uint32_t i = 1; i <= final_pages; ++i) {
      if (i == replacement_->lock_page()) continue;
      PageRef from;
      const uint64_t offset = uint64_t{i - 1} * replacement_->page_size_;
      if (!replacement_->get(i, &from) || !write_exactly(*shared_->database, offset, from.data(), fault_)) [[unlikely]] return false;
      if (i == 1 && (!write_exactly(*shared_->database, 24, ConstByteView(counter), fault_) || !write_exactly(*shared_->database, 92, ConstByteView(counter), fault_))) [[unlikely]] return false;
    }
  } else if (!write_dirty_pages(false)) [[unlikely]] {
    return false;
  }
  const uint64_t bytes = uint64_t{final_pages} * (replacement_ ? replacement_->page_size_ : page_size_);
  if (shared_->database->size() != bytes) {
    const Status s = shared_->database->resize(bytes);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
  }
  if (!sync(*shared_->database)) [[unlikely]] return false;
  prepared_ = true;
  return true;
}

// Makes the journal useless, which is the moment the transaction happens.
bool Pager::finish_journal() {
  if (!journal_) return true;
  if (mode_ == JournalMode::Truncate || (mode_ == JournalMode::Persist && super_written_)) {
    const Status s = journal_->resize(0);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
    if (!sync(*journal_)) [[unlikely]] return false;
  } else if (mode_ == JournalMode::Persist) {
    static constexpr uint8_t kZeros[kJournalHeaderBytes] = {};
    if (!write_exactly(*journal_, 0, ConstByteView(kZeros), fault_) || !sync(*journal_)) [[unlikely]] return false;
  }
  journal_.reset();
  if (mode_ == JournalMode::Delete) {
    if (!shared_->remove_side_file("-journal", fault_)) [[unlikely]] return false;
    if (synchronous_) shared_->sync_names();
  }
  return true;
}

bool Pager::finish_commit(bool decided) {
  if (state_ != State::Writing) return true;
  if (!changed_) {
    forget_changes();
  } else {
    if (!prepared_) [[unlikely]] return fault_.set(Code::IoErr);
    if (!uses_wal() && !finish_journal()) [[unlikely]] {
      if (!decided) return fault_.set(Code::IoErr);
      fault_.clear();
    }
    if (replacement_ || uses_wal()) cache_stamp_[0] ^= 0xFF;   // (read the header again next time)
    if (replacement_) drop_cache();
    if (truncated_) {
      ObjectCursor cursor;
      for (bool more = pages_.first(&cursor); more;) {
        Page* page = pages_.element(cursor);
        more = pages_.next(&cursor);
        if (!page->orphan && page->number > page_count_) discard(page);
      }
    }
    forget_changes();
  }
  kernel::ScopedMutex lock(shared_->mutex);
  WalState& wal = shared_->wal;
  if (wal.active && wal.committed != wal.frames.count()) {
    wal.committed = static_cast<uint32_t>(wal.frames.count());
    wal.committed_checksum = wal.checksum;
    wal.database_pages = page_count_;
    wal_mark_ = wal.committed;
  }
  ++shared_->version;
  if (cache_version_) cache_version_ = shared_->version;
  shared_->writer = nullptr;
  shared_->pending = shared_->exclusive = false;
  state_ = State::Reading;
  if (wal.active && auto_checkpoint_ && wal.committed >= auto_checkpoint_) {
    // (the transaction is safe in the log: that the log could not be copied is no failure of it)
    bool busy;
    if (!checkpoint_locked(&busy)) fault_.clear();
  } else if (!wal.active && by_number_.count()) {
    Page** first = by_number_.find(1);
    if (first) (void)ByteView(cache_stamp_, 16).copy_from((*first)->data.subview(24, 16));
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// Savepoints

bool Pager::open_savepoint() {
  UniquePointer<Savepoint> point = UniquePointer<Savepoint>::make(allocator_, allocator_);
  if (!point) [[unlikely]] return false;
  point->page_count = page_count_;
  point->journal_entries = journal_entries_.count();
  point->wal_frames = static_cast<uint32_t>(shared_->wal.frames.count());
  point->wal_checksum = shared_->wal.checksum;
  if (!savepoints_.push_back(util::move(point))) [[unlikely]] return false;
  ++epoch_;   // every page has to ask again before it is changed: the new savepoint has none of them
  return true;
}

void Pager::release_savepoints(uint32_t index) {
  while (savepoints_.count() > index) (void)savepoints_.remove_at(savepoints_.count() - 1);
}

bool Pager::rollback_to(uint32_t index) {
  release_savepoints(index + 1);
  Savepoint& point = *savepoints_[index];
  page_count_ = point.page_count;
  // Puts back the content of a page: it counts as changed, since the file may have something else by now.
  const auto restore = [&](uint32_t number, ConstByteView content) {
    Page* page;
    if (Page** found = by_number_.find(number)) {
      page = *found;
      if (!page->dirty && page->pins == 0) list_remove(page);
    } else if (!add_to_cache(number, &page)) [[unlikely]] {
      return false;
    }
    if (!page->dirty) {
      page->dirty = true;
      ++dirty_count_;
    }
    page->compact = false;
    return page->data.copy_from(content);
  };
  if (uses_wal()) {
    {
      kernel::ScopedMutex lock(shared_->mutex);
      shared_->wal.drop_behind(point.wal_frames);
      shared_->wal.checksum = point.wal_checksum;
    }
    for (uint32_t number : point.reload)
      if (Page** found = by_number_.find(number)) discard(*found);
  } else {
    ByteView content = allocate_view<uint8_t>(allocator_, page_size_);
    if (content.empty()) [[unlikely]] return false;
    bool ok = true;
    for (uint64_t i = point.journal_entries; ok && i < journal_entries_.count(); ++i) {
      const JournalEntry& entry = journal_entries_[i];
      if (entry.page <= point.page_count) ok = read_exactly(*journal_, entry.offset, content, false, fault_) && restore(entry.page, content);
    }
    release_view(allocator_, content);
    if (!ok) [[unlikely]] return false;
  }
  for (const SharedPointer<ByteBuffer>& copy : point.copies)
    if (!restore(get32_little(copy->view()), copy->view().dropped(4))) [[unlikely]] return false;
  // Pages that did not exist then.
  ObjectCursor cursor;
  for (bool more = pages_.first(&cursor); more;) {
    Page* page = pages_.element(cursor);
    more = pages_.next(&cursor);
    if (!page->orphan && page->number > page_count_) discard(page);
  }
  ++epoch_;
  point.saved.clear();
  point.copies.clear();
  point.reload.clear();
  point.journal_entries = journal_entries_.count();
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// After a crash

bool Pager::read_super_journal(IFile& journal, uint64_t size, String* name) {
  name->clear();
  uint8_t tail[16];
  if (size < 16) return true;
  if (!read_exactly(journal, size - 16, ByteView(tail), false, fault_)) [[unlikely]] return false;
  const ConstByteView t(tail);
  const uint32_t length = get32(t, 0);
  if (!t.dropped(8).equals(ConstByteView(kJournalMagic)) || length == 0 || length > 4096 || length > size - 16) return true;
  ByteBuffer text(allocator_);
  if (!text.put_zeros(length)) [[unlikely]] return false;
  if (!read_exactly(journal, size - 16 - length, text.writable_view(), false, fault_)) [[unlikely]] return false;
  uint32_t sum = 0;
  for (uint8_t c : text.view()) sum += static_cast<uint32_t>(static_cast<int8_t>(c));
  return sum != get32(t, 4) || name->assign(StringView(text.view()));
}

void Pager::remove_super_journal(StringView name) {
  UniquePointer<IFile> file;
  if (shared_->files->open_file(name, OpenMode::Read, &file) != Status::Ok) return;
  const uint64_t size = file->size();
  ByteBuffer list(allocator_);
  Fault ignored(allocator_);
  if (size > 65536 || !list.put_zeros(size) || !read_exactly(*file, 0, list.writable_view(), false, ignored)) return;
  file.reset();
  StringView rest(list.view()), journal;
  while (rest.next_token('\0', &journal)) {
    filesystem::DirectoryEntry entry;
    if (!journal.empty() && shared_->files->stat(journal, &entry) == Status::Ok) return;
  }
  (void)shared_->files->remove(name);
}

// Called with the lock on the shared file. A journal that is there although nobody is writing means that a transaction was cut off.
bool Pager::recover_journal() {
  uint64_t size;
  if (!shared_->side_file_exists("-journal", &size) || size == 0) return true;
  if (shared_->database->size() == 0) return shared_->read_only || shared_->remove_side_file("-journal", fault_);
  UniquePointer<IFile> journal;
  if (!shared_->open_side_file("-journal", OpenMode::Read, &journal, fault_)) return false;
  uint8_t first = 0;
  if (!read_exactly(*journal, 0, ByteView(&first, 1), true, fault_)) [[unlikely]] return false;
  if (first == 0) return true;   // finished (the header was cleared)
  if (shared_->readers.count() > 1) return fault_.set(Code::Busy);
  if (shared_->read_only) return fault_.set(Code::ReadOnly, "attempt to write a readonly database");
  String super(allocator_);
  if (!read_super_journal(*journal, journal->size(), &super)) return false;
  filesystem::DirectoryEntry entry;
  // With a super-journal the transaction is undone only while that file is there: without it, it did happen.
  const bool done = !super.empty() && shared_->files->stat(super.view(), &entry) != Status::Ok;
  if (!done) {
    if (!play_journal(*journal, journal->size())) return false;
    const Status s = shared_->database->flush();
    if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
  }
  journal.reset();
  if (!shared_->remove_side_file("-journal", fault_)) return false;
  if (!super.empty()) remove_super_journal(super.view());
  shared_->sync_names();
  ++shared_->version;
  return true;
}

bool Pager::play_journal(IFile& journal, uint64_t size) {
  uint64_t at = 0;
  uint32_t page_size = 0, sector = 0, pages = 0;
  PageSet done(allocator_);
  ByteBuffer record(allocator_);
  while (size >= kJournalHeaderBytes && at <= size - kJournalHeaderBytes) {
    uint8_t bytes[kJournalHeaderBytes];
    const ConstByteView head(bytes);
    if (!read_exactly(journal, at, ByteView(bytes), false, fault_)) [[unlikely]] return false;
    if (!head.first(8).equals(ConstByteView(kJournalMagic))) break;
    uint32_t count = get32(head, 8);
    const uint32_t nonce = get32(head, 12);
    if (at == 0) {
      pages = get32(head, 16);
      sector = get32(head, 20);
      page_size = get32(head, 24);
      if (!is_page_size(page_size) || sector < 32 || sector > 65536 || (sector & (sector - 1))) break;
      const Status s = shared_->database->size() > uint64_t{pages} * page_size ? shared_->database->resize(uint64_t{pages} * page_size) : Status::Ok;
      if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
      record.clear();
      if (!record.put_zeros(uint64_t{page_size} + 8)) [[unlikely]] return false;
    }
    at += sector;
    if (count == 0xFFFFFFFF) count = at < size ? static_cast<uint32_t>((size - at) / record.size()) : 0;
    for (; count; --count) {
      if (at > size || size - at < record.size()) return true;
      if (!read_exactly(journal, at, record.writable_view(), false, fault_)) [[unlikely]] return false;
      const uint32_t number = get32(record.view(), 0);
      const ConstByteView page = record.view().subview(4, page_size);
      if (number == 0 || number == kLockByte / page_size + 1 || get32(record.view(), 4 + page_size) != journal_checksum(nonce, page)) return true;
      at += record.size();
      if (number > pages || done.contains(number)) continue;
      if (!done.add(number)) [[unlikely]] return false;
      if (!write_exactly(*shared_->database, uint64_t{number - 1} * page_size, page, fault_)) [[unlikely]] return false;
    }
    at = round_up(at, sector);
  }
  return true;
}

// ------------------------------------------------------------------------------------------------------------------------------------------------------
// The write-ahead log

// Reads the log as far as it is whole, up to its last commit.
bool Pager::open_wal() {
  WalState& wal = shared_->wal;
  wal.reset_frames();
  wal.page_size = 0;
  wal.file.reset();
  uint64_t size;
  if (shared_->side_file_exists("-wal", &size) && size >= WalState::kHeaderBytes) {
    if (!shared_->open_side_file("-wal", shared_->read_only ? OpenMode::Read : OpenMode::ReadWrite, &wal.file, fault_)) return false;
    size = wal.file->size();
    uint8_t bytes[WalState::kHeaderBytes];
    const ConstByteView head(bytes);
    if (!read_exactly(*wal.file, 0, ByteView(bytes), false, fault_)) [[unlikely]] return false;
    const uint32_t magic = get32(head, 0), page_size = get32(head, 8);
    wal.big_endian = magic & 1;
    WalChecksum sum;
    sum.add(head.first(24), wal.big_endian);
    if ((magic & ~1u) == 0x377F0682 && get32(head, 4) == 3007000 && is_page_size(page_size) && sum.a == get32(head, 24) && sum.b == get32(head, 28)) {
      wal.page_size = page_size;
      wal.sequence = get32(head, 12);
      wal.salt[0] = get32(head, 16);
      wal.salt[1] = get32(head, 20);
      wal.committed_checksum = sum;
      ByteBuffer frame(allocator_);
      const uint64_t frame_bytes = uint64_t{page_size} + WalState::kFrameHeaderBytes;
      if (!frame.put_zeros(frame_bytes)) [[unlikely]] return false;
      for (uint64_t at = WalState::kHeaderBytes; size - at >= frame_bytes; at += frame_bytes) {
        if (!read_exactly(*wal.file, at, frame.writable_view(), false, fault_)) [[unlikely]] return false;
        const ConstByteView f = frame.view();
        const uint32_t page = get32(f, 0), commit = get32(f, 4);
        sum.add(f.first(8), wal.big_endian);
        sum.add(f.dropped(WalState::kFrameHeaderBytes), wal.big_endian);
        if (page == 0 || get32(f, 8) != wal.salt[0] || get32(f, 12) != wal.salt[1] || get32(f, 16) != sum.a || get32(f, 20) != sum.b) break;
        if (!wal.add(page)) [[unlikely]] return false;
        if (commit == 0) continue;
        wal.committed = static_cast<uint32_t>(wal.frames.count());
        wal.committed_checksum = sum;
        wal.database_pages = commit;
      }
      wal.drop_behind(wal.committed);
      wal.checksum = wal.committed_checksum;
    }
  }
  wal.active = true;
  ++shared_->version;
  return true;
}

bool Pager::write_wal_header(uint32_t sequence, uint32_t salt0, uint32_t salt1) {
  WalState& wal = shared_->wal;
  if (!wal.file && !shared_->open_side_file("-wal", OpenMode::CreateOrOpen, &wal.file, fault_)) return false;
  uint8_t bytes[WalState::kHeaderBytes];
  const ByteView head(bytes);
  put32(head, 0, 0x377F0682);
  put32(head, 4, 3007000);
  put32(head, 8, page_size_);
  put32(head, 12, sequence);
  put32(head, 16, salt0);
  put32(head, 20, salt1);
  WalChecksum sum;
  sum.add(head.first(24), false);
  put32(head, 24, sum.a);
  put32(head, 28, sum.b);
  wal.reset_frames();
  if (!write_exactly(*wal.file, 0, head, fault_) || !sync(*wal.file)) [[unlikely]] return false;
  wal.page_size = page_size_;
  wal.big_endian = false;
  wal.sequence = sequence;
  wal.salt[0] = salt0;
  wal.salt[1] = salt1;
  wal.checksum = wal.committed_checksum = sum;
  return true;
}

// Puts the changed pages in the log. With `commit` the last of them says that the transaction is complete; without, they are out of the way until it is.
bool Pager::append_frames(bool commit) {
  List<Page*> dirty(allocator_);
  if (!collect_dirty(&dirty)) [[unlikely]] return false;
  if (dirty.count() == 0) {   // everything was spilled before: the last page goes in once more, to carry the mark
    if (!commit) return true;
    PageRef first;
    if (!get(1, &first) || !make_writable(first) || !dirty.push_back(first.page())) [[unlikely]] return false;
  }
  kernel::ScopedMutex lock(shared_->mutex);
  WalState& wal = shared_->wal;
  if (wal.page_size != page_size_) {
    if (wal.committed) [[unlikely]] return fault_.corrupt();
    if (!write_wal_header(0, static_cast<uint32_t>(random_number()), static_cast<uint32_t>(random_number()))) return false;
  } else if (wal.frames.count() && wal.backfilled == wal.frames.count() && shared_->readers.count() == 1) {
    // All of the log is in the database file and nobody reads it: begin again at its start. Other numbers in the header make the old frames invalid.
    if (!write_wal_header(wal.sequence + 1, wal.salt[0] + 1, static_cast<uint32_t>(random_number()))) return false;
    for (UniquePointer<Savepoint>& point : savepoints_) {
      point->wal_frames = 0;
      point->wal_checksum = wal.checksum;
    }
  }
  uint64_t last = 0;
  for (uint64_t i = 0; i < dirty.count(); ++i)
    if (commit || dirty[i]->pins == 0) last = i;
  for (uint64_t i = 0; i < dirty.count(); ++i) {
    Page* page = dirty[i];
    if (!commit && page->pins) continue;
    // (a savepoint to which this is undone takes the frame out of the log again)
    if (!commit && !save_for_savepoints(*page, false, false)) [[unlikely]] return false;
    scratch_.clear();
    if (!scratch_.put_zeros(WalState::kFrameHeaderBytes) || !scratch_.append(page->data)) [[unlikely]] return false;
    const ByteView frame = scratch_.writable_view();
    put32(frame, 0, page->number);
    put32(frame, 4, commit && i == last ? page_count_ : 0);
    put32(frame, 8, wal.salt[0]);
    put32(frame, 12, wal.salt[1]);
    WalChecksum sum = wal.checksum;
    sum.add(frame.first(8), wal.big_endian);
    sum.add(page->data, wal.big_endian);
    put32(frame, 16, sum.a);
    put32(frame, 20, sum.b);
    if (!write_exactly(*wal.file, wal.frame_offset(static_cast<uint32_t>(wal.frames.count()) + 1), frame, fault_) || !wal.add(page->number)) [[unlikely]] return false;
    wal.checksum = sum;
    page->dirty = false;
    page->ready = 0;
    --dirty_count_;
    if (page->pins == 0) list_add(page);
  }
  return !commit || sync(*wal.file, 2);
}

// Copies what is in the log to the database file, as far as no reader still needs the pages as they were. Called with the lock on the shared file.
bool Pager::checkpoint_locked(bool* busy) {
  WalState& wal = shared_->wal;
  *busy = false;
  if (!wal.file || wal.committed == 0 || wal.backfilled == wal.committed) return true;
  if (shared_->read_only) return fault_.set(Code::ReadOnly);
  uint32_t safe = wal.committed;
  for (const Pager* reader : shared_->readers)
    if (reader != this && reader->wal_mark_ < safe) safe = reader->wal_mark_;
  *busy = safe != wal.committed;
  if (safe <= wal.backfilled) return true;
  if (!sync(*wal.file)) [[unlikely]] return false;
  List<WalState::Frame> copies(allocator_);   // (here `previous` is the frame itself)
  if (!copies.reserve(wal.newest.count())) [[unlikely]] return false;
  for (const auto& entry : wal.newest) {
    const uint32_t frame = wal.find(entry.key, safe);   // (not what a writer is just adding)
    if (frame > wal.backfilled && entry.key <= wal.database_pages && !copies.push_back(WalState::Frame{entry.key, frame})) [[unlikely]] return false;
  }
  sort(copies.view(), [](const WalState::Frame& a, const WalState::Frame& b) { return a.page < b.page; });
  ByteBuffer page(allocator_);
  if (!page.put_zeros(wal.page_size)) [[unlikely]] return false;
  for (const WalState::Frame& copy : copies) {
    if (!read_exactly(*wal.file, wal.frame_offset(copy.previous) + WalState::kFrameHeaderBytes, page.writable_view(), false, fault_)) [[unlikely]] return false;
    if (!write_exactly(*shared_->database, uint64_t{copy.page - 1} * wal.page_size, page.view(), fault_)) [[unlikely]] return false;
  }
  const uint64_t bytes = uint64_t{wal.database_pages} * wal.page_size;
  if (!*busy && shared_->database->size() != bytes) {   // (a reader of an older state may need what is behind the end)
    const Status s = shared_->database->resize(bytes);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
  }
  if (!sync(*shared_->database)) [[unlikely]] return false;
  wal.backfilled = safe;
  return true;
}

bool Pager::checkpoint(Checkpoint how, bool* busy, uint32_t* log_frames, uint32_t* copied_frames) {
  if (!begin_read()) return false;
  kernel::ScopedMutex lock(shared_->mutex);
  WalState& wal = shared_->wal;
  *busy = false;
  *log_frames = *copied_frames = wal.active ? 0 : ~uint32_t{0};
  if (!wal.active) return true;
  const bool writer = shared_->writer && shared_->writer != this;
  if (!(writer && how != Checkpoint::Passive) && !checkpoint_locked(busy)) return false;
  *busy = how != Checkpoint::Passive && (*busy || writer);
  *log_frames = wal.committed;
  *copied_frames = wal.backfilled;
  if (how == Checkpoint::Truncate && !*busy && wal.file) {
    if (shared_->readers.count() > 1) {
      *busy = true;
      return true;
    }
    wal.reset_frames();
    wal.page_size = 0;
    wal_mark_ = 0;
    *log_frames = *copied_frames = 0;
    const Status s = wal.file->resize(0);
    if (s != Status::Ok) [[unlikely]] return file_failure(fault_, s);
  }
  return true;
}

JournalMode Pager::journal_mode() const { return in_memory() ? JournalMode::Memory : shared_ && shared_->wal.active ? JournalMode::Wal : mode_; }

bool Pager::set_journal_mode(JournalMode mode) {
  if (in_memory()) return true;
  if (!begin_read()) return false;
  const bool wal = uses_wal();
  if (wal == (mode == JournalMode::Wal)) {
    if (!wal && mode_ == JournalMode::Persist && mode != mode_) (void)shared_->remove_side_file("-journal", fault_);
    if (!wal) mode_ = mode;
    return true;
  }
  if (read_only()) return fault_.set(Code::ReadOnly);
  if (wal) {
    bool busy;
    uint32_t frames, copied;
    if (!checkpoint(Checkpoint::Truncate, &busy, &frames, &copied)) return false;
    if (busy) return fault_.set(Code::Busy);
    kernel::ScopedMutex lock(shared_->mutex);
    if (shared_->readers.count() > 1 || shared_->writer) return fault_.set(Code::Busy);
    shared_->wal.file.reset();
    if (!shared_->remove_side_file("-wal", fault_) || !shared_->remove_side_file("-shm", fault_)) return false;
    shared_->wal.active = false;
    cache_stamp_[0] ^= 0xFF;
  }
  if (page_count_) {
    // The two bytes of the header that say which way the database is changed.
    PageRef first;
    if (!begin_write()) return false;
    if (!try_exclusive()) return fault_.set(Code::Busy);
    if (!get(1, &first) || !make_writable(first)) [[unlikely]] return false;
    first.writable()[18] = first.writable()[19] = mode == JournalMode::Wal ? 2 : 1;
    first.release();
    if (!commit()) return false;
  }
  if (mode != JournalMode::Wal) {
    mode_ = mode;
    return true;
  }
  if (!end()) return false;
  kernel::ScopedMutex lock(shared_->mutex);
  return open_wal();
}

}  // namespace database::sqlite
