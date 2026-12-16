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

#include "Knowledge/KnowledgeService.hpp"
#include "Knowledge/LabelDownload.hpp"
#include "Ai/Value.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Kernel/Thread.hpp"
#include "Maps/MapCatalog.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

namespace shared = desktop::appman;
namespace layout = filesystem::layout;

namespace {

constexpr uint64_t kMaxListBytes = 4u << 20, kMaxSettingsBytes = 1u << 20, kCopyPiece = 1u << 20;
constexpr uint32_t kRemoveTries = 100, kRemovePauseMs = 100, kExcerptsAtOnce = 8, kRandomTries = 400;

bool stopped(void* flag) { return __atomic_load_n(static_cast<const bool*>(flag), __ATOMIC_RELAXED); }

template <class T>
void move_all(List<UniquePointer<T>>* from, List<UniquePointer<T>>* to) {
  to->clear();
  for (UniquePointer<T>& one : from->view()) (void)to->push_back(util::move(one));
}

const BookOffer* find_offer(const BookOffers& offers, StringView id) {
  for (const UniquePointer<BookOffer>& o : offers.view())
    if (o->id == id) return o.get();
  return nullptr;
}

// The last part of an entry's path, as a name every file system takes. (The ending stays: it says which application opens the file.)
bool file_name_of(StringView path, String* out) {
  StringView name = path.without_prefix(path.rfind('/') == StringView::npos ? 0 : path.rfind('/') + 1);
  constexpr uint64_t kMaxName = 80;
  if (name.size() > kMaxName) name = name.last(kMaxName);
  out->clear();
  for (const char c : name) {
    const bool good = maps::plain_letter(c) || c == ' ' || c == '(' || c == ')';
    if (!out->push_back(good && !(c == '.' && out->empty()) ? c : '_')) [[unlikely]] return false;
  }
  return !out->empty() || out->assign("document");
}

}  // namespace

KnowledgeService::KnowledgeService(allocators::IAllocator& a, const KnowledgeHost& host)
    : allocator_(a), host_(host), store_(a, *host.files, host.clock), status_(a), records_(a), offers_(a), library_(a), open_(a), found_(a), bookmarks_(a), jobs_(a), removals_(a), wanted_(a), wanted_file_(a) {
  progress_[0].changed = &KnowledgeService::on_progress;
  progress_[0].context = this;
}

KnowledgeService::~KnowledgeService() {
  {
    kernel::ScopedMutex guard(lock_);
    closing_ = true;
    jobs_.clear();
    removals_.clear();
    search_wanted_ = false;
  }
  for (Progress& p : progress_) p.request_cancel();
  __atomic_store_n(&stop_search_, true, __ATOMIC_RELAXED);
  while (__atomic_load_n(&threads_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
}

void KnowledgeService::start() {
  BookOffers offers(allocator_);
  String text(allocator_);
  const bool published = shared::read_text_file(*host_.files, allocator_, layout::kKnowledgeCollections, kMaxListBytes, &text) && parse_collections(allocator_, text, &offers);
  if (published && shared::read_text_file(*host_.files, allocator_, layout::kKnowledgeWikipedias, kMaxListBytes, &text)) (void)parse_wikipedias(allocator_, text, &offers);
  if (!published && !built_in_catalog(allocator_, &offers)) [[unlikely]] offers.clear();
  LabelList labels(allocator_);
  const bool listed = shared::read_text_file(*host_.files, allocator_, layout::kKnowledgeLabels, kMaxListBytes, &text) && parse_label_list(text, &labels);
  (void)add_label_offer(allocator_, listed ? &labels : nullptr, &offers);
  {
    kernel::ScopedMutex guard(lock_);
    move_all(&offers, &offers_);
    ++status_.offers_serial;
  }
  (void)shared::remove_tree(*host_.files, allocator_, layout::kKnowledgeOpened);      // (copies for other applications, from the last time)
  load_settings();
  reload();
}

void KnowledgeService::reload() {
  kernel::ScopedMutex one(reload_lock_);
  KnowledgeRecords records(allocator_);
  List<UniquePointer<OpenBook>> open(allocator_);
  if (!store_.list(&records)) [[unlikely]] return;
  for (const UniquePointer<KnowledgeRecord>& r : records.view()) {
    if (!r->finished) continue;
    UniquePointer<OpenBook> book = UniquePointer<OpenBook>::make(allocator_, allocator_);
    if (!book || !book->file.assign(r->file)) [[unlikely]] return;
    {
      kernel::ScopedMutex guard(lock_);
      for (const UniquePointer<OpenBook>& known : open_.view())
        if (known->file == r->file.view()) book->book = known->book;
    }
    if (!book->book && store_.open_book(r->file, &book->book) != ZimResult::Ok) {
      r->broken = true;
      continue;
    }
    // A file of the user's says itself what it is.
    StringView id, version;
    if (r->offer.empty() && split_name(r->file, &id, &version)) (void)(r->offer.assign(id) && r->version.assign(version));
    if (r->url.empty() && !book->book->title().empty()) (void)r->title.assign(book->book->title());
    if (r->description.empty()) (void)r->description.assign(book->book->description());
    if (r->language.empty()) (void)r->language.assign(book->book->language());
    if (!book->offer.assign(r->offer) || !open.push_back(util::move(book))) [[unlikely]] return;
  }
  kernel::ScopedMutex guard(lock_);
  // (what is about to be deleted is not shown again)
  for (const String& gone : removals_.view()) {
    for (uint64_t i = records.count(); i-- > 0;)
      if (records[i]->file == gone.view()) (void)records.remove_at(i);
    for (uint64_t i = open.count(); i-- > 0;)
      if (open[i]->file == gone.view()) (void)open.remove_at(i);
  }
  move_all(&records, &records_);
  move_all(&open, &open_);
  ++status_.books_serial;
}

// ---- what the window sees -----------------------------------------------------------------------------------------------------------------------------

bool KnowledgeService::status(KnowledgeStatus* out) const {
  kernel::ScopedMutex guard(lock_);
  const KnowledgeStatus& s = status_;
  out->phase = progress_[0].current_phase(), out->done = progress_[0].bytes_done(), out->total = progress_[0].bytes_total(), out->speed = progress_[0].speed();
  out->waiting = 0;
  for (const UniquePointer<Job>& j : jobs_.view()) out->waiting += j->kind == Job::Kind::Book || j->kind == Job::Kind::Import;
  out->failed = s.failed, out->searching = s.searching, out->asking = s.asking, out->some_words = s.some_words, out->more_unread = s.more_unread, out->text_matches = s.text_matches;
  out->books_serial = s.books_serial, out->offers_serial = s.offers_serial, out->found_serial = s.found_serial, out->bookmarks_serial = s.bookmarks_serial;
  return out->job.assign(s.job) && out->job_file.assign(s.job_file) && out->result.assign(s.result) && out->detail.assign(s.detail);
}

void KnowledgeService::on_progress(void* self, const Progress&) { static_cast<KnowledgeService*>(self)->tell(); }

SharedPointer<Book> KnowledgeService::book_by_host(StringView host) {
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<OpenBook>& b : open_.view())
    if (b->book->host().equals_ignore_case(host)) return b->book;
  return {};
}

SharedPointer<Book> KnowledgeService::book_by_file(StringView file) const {
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<OpenBook>& b : open_.view())
    if (b->file == file) return b->book;
  return {};
}

bool KnowledgeService::main_page(StringView file, String* address) {
  const SharedPointer<Book> book = book_by_file(file);
  ZimEntry entry(allocator_);
  return book && book->archive().main_page(&entry) == ZimResult::Ok && book->archive().resolve(&entry) == ZimResult::Ok && entry_address(*book, entry, address);
}

bool KnowledgeService::random_page(StringView file, String* address) {
  const SharedPointer<Book> book = book_by_file(file);
  if (!book || book->archive().title_count() == 0) return false;
  uint64_t dice = store_.clock().now();
  {
    kernel::ScopedMutex guard(lock_);
    dice ^= ++dice_ * 0x9E3779B97F4A7C15u;
  }
  ZimArchive& archive = book->archive();
  ZimEntry entry(allocator_);
  for (uint32_t i = 0; i < kRandomTries; ++i) {
    // (SplitMix64)
    uint64_t x = dice += 0x9E3779B97F4A7C15u;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9u;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBu;
    x ^= x >> 31;
    if (archive.by_title(static_cast<uint32_t>(x % archive.title_count()), &entry) != ZimResult::Ok || entry.space != archive.content_space() || entry.redirect) continue;
    if (archive.mime_type(entry).starts_with("text/html")) return entry_address(*book, entry, address);
  }
  return false;
}

Result KnowledgeService::export_entry(StringView address, StringView folder, bool replace, String* path) {
  SharedPointer<Book> book;
  ZimEntry entry(allocator_);
  String name(allocator_);
  const PageKind kind = classify(*this, allocator_, address, &book, &entry);
  if (kind == PageKind::Foreign || kind == PageKind::Missing) return Result::NotThere;
  ZimArchive& archive = book->archive();
  uint64_t size = 0;
  if (const ZimResult r = archive.size_of(entry, &size); r != ZimResult::Ok) return archive_result(r);
  if (const Result room = store_.room_for(size); room != Result::Ok) return room;
  if (!file_name_of(entry.path, &name)) [[unlikely]] return Result::OutOfMemory;
  if (!shared::make_folders(*host_.files, folder)) return Result::FileError;
  filesystem::DirectoryEntry there;
  maps::FileAppender file(allocator_);
  filesystem::Status s = filesystem::Status::AlreadyExists;
  for (uint32_t n = 1; n < 100; ++n) {
    if (!path->assign(folder) || !path->push_back('/') || (n > 1 && (!path->append_uint(n) || !path->push_back(' '))) || !path->append(name)) [[unlikely]] return Result::OutOfMemory;
    if (host_.files->stat(*path, &there) == filesystem::Status::Ok && (!replace || host_.files->remove(*path) != filesystem::Status::Ok)) continue;
    s = file.open(*host_.files, *path, 0);
    break;
  }
  ByteBuffer buffer(allocator_);
  if (s == filesystem::Status::Ok && !buffer.append_unwritten(kCopyPiece)) [[unlikely]] return Result::OutOfMemory;
  for (uint64_t at = 0; at < size && s == filesystem::Status::Ok;) {
    const ByteView piece = buffer.writable_view().at_most(size - at);
    if (const ZimResult r = archive.read_part(entry, at, piece); r != ZimResult::Ok) [[unlikely]] return archive_result(r);
    s = file.append(piece);
    at += piece.size();
  }
  if (s == filesystem::Status::Ok) s = file.flush();
  return file_result(s);
}

// ---- bookmarks and settings ---------------------------------------------------------------------------------------------------------------------------

void KnowledgeService::load_settings() {
  String text(allocator_);
  if (!shared::read_text_file(*host_.files, allocator_, layout::kKnowledgeSettings, kMaxSettingsBytes, &text) &&
      !shared::read_text_file(*host_.files, allocator_, layout::kKnowledgeSettingsNew, kMaxSettingsBytes, &text)) return;
  const ai::Value v = ai::parse_json(allocator_, text);
  const ai::Value& list = v.get("bookmarks");
  kernel::ScopedMutex guard(lock_);
  dark_ = v.get("dark").as_bool();
  const int64_t zoom = v.get("zoom").as_int(100);
  zoom_ = zoom >= 10 && zoom <= 1000 ? static_cast<uint32_t>(zoom) : 100;
  for (uint64_t i = 0; i < list.size() && list.is_array() && bookmarks_.count() < kMaxBookmarks; ++i) {
    const ai::Value& one = list.at(i);
    ArchiveAddress address(allocator_);
    UniquePointer<Bookmark> b = UniquePointer<Bookmark>::make(allocator_, allocator_);
    if (!b) [[unlikely]] return;
    if (!parse_address(one.get("address").as_text(), &address)) continue;
    if (b->title.assign(one.get("title").as_text()) && b->library.assign(one.get("library").as_text()) && b->offer.assign(one.get("offer").as_text()) && b->address.assign(one.get("address").as_text()))
      (void)bookmarks_.push_back(util::move(b));
  }
  ++status_.bookmarks_serial;
}

bool KnowledgeService::save_settings() const {
  kernel::ScopedMutex one(settings_lock_);
  ai::Value v = ai::Value::object(allocator_), list = ai::Value::array(allocator_);
  String text(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    for (const UniquePointer<Bookmark>& b : bookmarks_.view()) {
      ai::Value entry = ai::Value::object(allocator_);
      if (!entry.set_text("title", b->title) || !entry.set_text("library", b->library) || !entry.set_text("offer", b->offer) || !entry.set_text("address", b->address) || !list.push(entry)) [[unlikely]] return false;
    }
    if (!v.set("dark", ai::Value::boolean(dark_)) || !v.set("zoom", ai::Value::integer(zoom_))) [[unlikely]] return false;
  }
  filesystem::IFileSystem& files = *host_.files;
  if (!v.set("bookmarks", list) || !ai::write_json(v, ai::JsonStyle{2, false}, &text) || !shared::make_folders(files, layout::kKnowledgeFolder)) [[unlikely]] return false;
  if (!shared::write_text_file(files, layout::kKnowledgeSettingsNew, text)) return false;
  (void)files.remove(layout::kKnowledgeSettings);
  return files.rename(layout::kKnowledgeSettingsNew, layout::kKnowledgeSettings) == filesystem::Status::Ok;
}

bool KnowledgeService::has_bookmark(StringView address) const {
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<Bookmark>& b : bookmarks_.view())
    if (b->address == address) return true;
  return false;
}

bool KnowledgeService::toggle_bookmark(StringView title, StringView address) {
  ArchiveAddress parts(allocator_);
  if (!parse_address(address, &parts)) return false;
  {
    kernel::ScopedMutex guard(lock_);
    bool removed = false;
    for (uint64_t i = bookmarks_.count(); i-- > 0;)
      if (bookmarks_[i]->address == address) removed = true, (void)bookmarks_.remove_at(i);
    if (!removed) {
      UniquePointer<Bookmark> b = UniquePointer<Bookmark>::make(allocator_, allocator_);
      if (!b || bookmarks_.count() >= kMaxBookmarks || !b->title.assign(title.empty() ? address : title) || !b->address.assign(address)) return false;
      for (const UniquePointer<OpenBook>& o : open_.view())
        if (o->book->host().equals_ignore_case(parts.host) && (!b->offer.assign(o->offer) || !b->library.assign(o->book->title()))) [[unlikely]] return false;
      if (!bookmarks_.insert(0, util::move(b))) [[unlikely]] return false;
    }
    ++status_.bookmarks_serial;
  }
  tell();
  return save_settings();
}

bool KnowledgeService::remove_bookmark(uint64_t index) {
  {
    kernel::ScopedMutex guard(lock_);
    if (index >= bookmarks_.count()) return false;
    (void)bookmarks_.remove_at(index);
    ++status_.bookmarks_serial;
  }
  tell();
  return save_settings();
}

bool KnowledgeService::bookmark_address(uint64_t index, String* address) const {
  kernel::ScopedMutex guard(lock_);
  if (index >= bookmarks_.count()) return false;
  const Bookmark& b = *bookmarks_[index];
  ArchiveAddress parts(allocator_);
  if (!parse_address(b.address, &parts)) return false;
  const OpenBook* there = nullptr;
  for (const UniquePointer<OpenBook>& o : open_.view()) {
    if (o->book->host().equals_ignore_case(parts.host)) return address->assign(b.address);
    if (!b.offer.empty() && o->offer == b.offer.view()) there = o.get();
  }
  // The page in the newer version.
  const uint64_t at = b.address.view().find(parts.host);
  return there && at != StringView::npos && address->assign(b.address.view().first(at)) && address->append(there->book->host()) && address->append(b.address.view().without_prefix(at + parts.host.size()));
}

bool KnowledgeService::dark() const {
  kernel::ScopedMutex guard(lock_);
  return dark_;
}

void KnowledgeService::set_dark(bool dark) {
  {
    kernel::ScopedMutex guard(lock_);
    if (dark_ == dark) return;
    dark_ = dark;
  }
  (void)save_settings();
}

uint32_t KnowledgeService::zoom() const {
  kernel::ScopedMutex guard(lock_);
  return zoom_;
}

void KnowledgeService::set_zoom(uint32_t percent) {
  {
    kernel::ScopedMutex guard(lock_);
    if (zoom_ == percent) return;
    zoom_ = percent;
  }
  (void)save_settings();
}

// ---- the commands -------------------------------------------------------------------------------------------------------------------------------------

bool KnowledgeService::is_asked_for(StringView offer) const {
  StringView id, version;
  if (split_name(status_.job_file, &id, &version) && id == offer) return true;
  for (const UniquePointer<Job>& j : jobs_.view())
    if (j->kind == Job::Kind::Book && j->record.offer == offer) return true;
  return false;
}

bool KnowledgeService::post(UniquePointer<Job> job) {
  if (!job) [[unlikely]] return false;
  if (job->kind != Job::Kind::Import && !host_.network) return false;
  const uint32_t lane = lane_of(*job);
  {
    kernel::ScopedMutex guard(lock_);
    if (closing_ || jobs_.count() >= kMaxWaiting) return false;
    if (job->kind == Job::Kind::Library) {
      // (only the last question is of interest)
      for (uint64_t i = jobs_.count(); i-- > 0;)
        if (jobs_[i]->kind == Job::Kind::Library) (void)jobs_.remove_at(i);
      status_.asking = true;
    }
    if (job->kind == Job::Kind::Book) {
      if (status_.job_file == job->record.file.view()) return false;
      for (const UniquePointer<Job>& j : jobs_.view())
        if (j->kind == Job::Kind::Book && j->record.file == job->record.file.view()) return false;
    }
    // What takes a moment goes before what takes an hour.
    const bool quick = job->kind == Job::Kind::Offers || job->kind == Job::Kind::Library;
    if (!(quick ? jobs_.insert(0, util::move(job)) : jobs_.push_back(util::move(job)))) [[unlikely]] return false;
  }
  tell();
  wake_fetcher(lane);
  return true;
}

// (with the lock) False if that version is here already.
bool KnowledgeService::make_job(const BookOffer& o, UniquePointer<Job>* out) const {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job) [[unlikely]] return false;
  KnowledgeRecord& r = job->record;
  if (!r.file.assign(o.id) || !r.file.push_back('_') || !r.file.append(o.version) || !r.title.assign(o.title) || !r.description.assign(o.description) || !r.group.assign(o.group) || !r.offer.assign(o.id) ||
      !r.version.assign(o.version) || !r.language.assign(o.language) || !r.url.assign(o.url)) [[unlikely]] return false;
  if (!maps::plain_name(r.file)) return false;
  for (const UniquePointer<KnowledgeRecord>& known : records_.view()) {
    if (!(known->offer == o.id.view())) continue;
    if (known->finished && !(known->version.view() < o.version.view())) return false;
    // (so that what is here of it is used)
    if (!known->finished && known->file == r.file.view() && !copy_record(*known, &r)) [[unlikely]] return false;
  }
  *out = util::move(job);
  return true;
}

bool KnowledgeService::download(StringView offer) {
  UniquePointer<Job> job;
  {
    kernel::ScopedMutex guard(lock_);
    const BookOffer* o = find_offer(offers_, offer);
    if (!o) o = find_offer(library_, offer);
    if (!o || is_asked_for(offer) || !make_job(*o, &job)) return false;
  }
  return post(util::move(job));
}

uint64_t KnowledgeService::set_bytes(StringView group, Tier tier, uint32_t* count) const {
  kernel::ScopedMutex guard(lock_);
  uint64_t bytes = 0;
  *count = 0;
  for (const UniquePointer<BookOffer>& o : offers_.view()) {
    UniquePointer<Job> job;
    if (!(o->group == group) || o->tier == Tier::None || o->tier > tier || is_asked_for(o->id) || !make_job(*o, &job)) continue;
    bytes += o->bytes;
    ++*count;
  }
  return bytes;
}

uint32_t KnowledgeService::download_set(StringView group, Tier tier) {
  List<UniquePointer<Job>> jobs(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    for (const UniquePointer<BookOffer>& o : offers_.view()) {
      UniquePointer<Job> job;
      if (o->group == group && o->tier != Tier::None && o->tier <= tier && !is_asked_for(o->id) && make_job(*o, &job)) (void)jobs.push_back(util::move(job));
    }
  }
  uint32_t asked = 0;
  for (UniquePointer<Job>& job : jobs.view()) asked += post(util::move(job));
  return asked;
}

bool KnowledgeService::resume(StringView file) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job) [[unlikely]] return false;
  bool good = false;
  {
    kernel::ScopedMutex guard(lock_);
    for (const UniquePointer<KnowledgeRecord>& r : records_.view())
      if (r->file == file) good = !r->finished && !r->url.empty() && copy_record(*r, &job->record);
  }
  return good && post(util::move(job));
}

bool KnowledgeService::import_file(StringView path) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || !job->text.assign(path)) [[unlikely]] return false;
  job->kind = Job::Kind::Import;
  return post(util::move(job));
}

bool KnowledgeService::refresh_offers() {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (job) job->kind = Job::Kind::Offers;
  return post(util::move(job));
}

bool KnowledgeService::ask_library(StringView words) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || words.trimmed().empty() || words.size() > 200 || !job->text.assign(words.trimmed())) return false;
  job->kind = Job::Kind::Library;
  return post(util::move(job));
}

void KnowledgeService::cancel() { progress_[0].request_cancel(); }

void KnowledgeService::cancel_all() {
  {
    kernel::ScopedMutex guard(lock_);
    jobs_.clear();
    status_.asking = false;
  }
  for (Progress& p : progress_) p.request_cancel();
  tell();
}

bool KnowledgeService::remove(StringView file) {
  bool running = false;
  {
    kernel::ScopedMutex guard(lock_);
    String name(allocator_);
    if (closing_ || !name.assign(file)) [[unlikely]] return false;
    running = status_.job_file == file;
    for (uint64_t i = jobs_.count(); i-- > 0;)
      if (jobs_[i]->kind == Job::Kind::Book && jobs_[i]->record.file == file) (void)jobs_.remove_at(i);
    // Nobody is to open it again; who reads a page of it lets it go a moment later.
    for (uint64_t i = open_.count(); i-- > 0;)
      if (open_[i]->file == file) (void)open_.remove_at(i);
    for (uint64_t i = records_.count(); i-- > 0;)
      if (records_[i]->file == file) (void)records_.remove_at(i);
    ++status_.books_serial;
    if (!removals_.push_back(util::move(name))) [[unlikely]] return false;
    if (status_.searching) {      // (again, without it; what was found already stays, and the rest of its excerpts are still fetched)
      search_wanted_ = true;
      __atomic_store_n(&stop_search_, true, __ATOMIC_RELAXED);
    }
  }
  if (running) progress_[0].request_cancel();
  tell();
  wake_finder();
  return true;
}

bool KnowledgeService::search(StringView words, StringView file) {
  {
    kernel::ScopedMutex guard(lock_);
    if (closing_ || !wanted_.assign(words.trimmed()) || !wanted_file_.assign(file)) [[unlikely]] return false;
    search_wanted_ = true;
    status_.searching = !wanted_.empty();
    __atomic_store_n(&stop_search_, true, __ATOMIC_RELAXED);      // (what is looked for now is of no interest any more)
  }
  tell();
  wake_finder();
  return true;
}

// ---- the threads --------------------------------------------------------------------------------------------------------------------------------------

void KnowledgeService::wake_fetcher(uint32_t lane) {
  {
    kernel::ScopedMutex guard(lock_);
    if (fetching_[lane] || closing_ || jobs_.count() == 0) return;
    fetching_[lane] = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(lane ? &KnowledgeService::lists_main : &KnowledgeService::fetcher_main, this, "knowledge-fetch") : nullptr;
  if (thread) kernel::detach(thread);
  else fetch(lane);
}

void KnowledgeService::wake_finder() {
  {
    kernel::ScopedMutex guard(lock_);
    if (finding_ || closing_ || (!search_wanted_ && removals_.count() == 0)) return;
    finding_ = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(&KnowledgeService::finder_main, this, "knowledge-find") : nullptr;
  if (thread) kernel::detach(thread);
  else find();
}

void KnowledgeService::fetch(uint32_t lane) {
  while (true) {
    UniquePointer<Job> job;
    {
      kernel::ScopedMutex guard(lock_);
      uint64_t next = 0;
      while (next < jobs_.count() && lane_of(*jobs_[next]) != lane) ++next;
      if (next < jobs_.count() && !closing_) {
        job = util::move(jobs_[next]);
        (void)jobs_.remove_at(next);
        __atomic_store_n(&progress_[lane].cancel, false, __ATOMIC_RELAXED);
        __atomic_store_n(&progress_[lane].phase, Phase::Asking, __ATOMIC_RELAXED);
        if (job->kind == Job::Kind::Book) (void)(status_.job.assign(job->record.title) && status_.job_file.assign(job->record.file));
        if (job->kind == Job::Kind::Import) (void)status_.job.assign(job->text.view().without_prefix(job->text.view().rfind('/') + 1));
        status_.result.clear(), status_.detail.clear(), status_.failed = false;
      } else {
        fetching_[lane] = false;
      }
    }
    if (!job) break;
    tell();
    switch (job->kind) {
      case Job::Kind::Book: fetch_book(*job); break;
      case Job::Kind::Offers: fetch_offers(); break;
      case Job::Kind::Library: fetch_library(job->text); break;
      case Job::Kind::Import: {
        const Result r = store_.import_file(job->text, &job->record, &progress_[lane]);
        reload();
        finished(job->record.title, r, {});
        break;
      }
    }
    {
      kernel::ScopedMutex guard(lock_);
      if (lane == 0) status_.job.clear(), status_.job_file.clear();
      __atomic_store_n(&progress_[lane].phase, Phase::Idle, __ATOMIC_RELAXED);
    }
    tell();
  }
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with `this`)
}

void KnowledgeService::finished(StringView title, Result result, StringView detail) {
  kernel::ScopedMutex guard(lock_);
  status_.failed = result != Result::Ok && result != Result::Cancelled;
  const StringView text = result == Result::Ok ? StringView("Ready to use without a network.") : result_text(result);
  (void)(status_.result.assign(title) && (title.empty() || status_.result.append(": ")) && status_.result.append(text) && status_.detail.assign(result == Result::Ok ? StringView() : detail));
}

void KnowledgeService::renamed(void* self, StringView file) {
  KnowledgeService& s = *static_cast<KnowledgeService*>(self);
  {
    kernel::ScopedMutex guard(s.lock_);
    // Deleted under its old name a moment ago, before this was known: that ends it as well.
    for (const String& name : s.removals_.view())
      if (name == s.status_.job_file.view()) s.progress_[0].request_cancel();
    (void)s.status_.job_file.assign(file);
  }
  s.reload();
}

void KnowledgeService::fetch_book(Job& job) {
  KnowledgeRecord& record = job.record;
  String asked(allocator_);
  if (!asked.assign(record.file)) [[unlikely]] return;
  String detail(allocator_);
  const auto run = [&](auto&& download) {
    download.on_renamed(&KnowledgeService::renamed, this);
    const Result result = download.run(&record, &progress_[0]);
    (void)detail.assign(download.detail());
    return result;
  };
  const Result r = record.offer == kLabelOffer ? run(LabelDownload(store_, *host_.network)) : run(KnowledgeDownload(store_, *host_.network));
  bool removed = false;
  List<String> old(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    for (const String& file : removals_.view()) removed = removed || file == asked.view() || file == record.file.view();
    // An older version has served its time.
    for (const UniquePointer<KnowledgeRecord>& known : records_.view()) {
      String name(allocator_);
      if (r == Result::Ok && !record.offer.empty() && known->offer == record.offer.view() && known->file != record.file.view() && name.assign(known->file)) (void)old.push_back(util::move(name));
    }
  }
  if (removed) {      // (the user deleted it meanwhile: the finder's thread does that now, under both names if it got a new one)
    if (!(record.file == asked.view())) (void)remove(record.file);
    return;
  }
  reload();
  finished(record.title, r, detail);
  for (const String& file : old.view()) (void)remove(file);
}

void KnowledgeService::list_trouble(StringView what, Result result, StringView detail) {
  kernel::ScopedMutex guard(lock_);
  status_.failed = result != Result::Cancelled;
  (void)(status_.result.assign(what) && status_.result.append(result == Result::Cancelled ? StringView("It was stopped.") : result == Result::NotThere ? result_text(Result::ServerError) : result == Result::NoConnection ? StringView("The server cannot be reached. Check the network connection and try again.") : result_text(result)) &&
         status_.detail.assign(detail));
}

void KnowledgeService::fetch_offers() {
  KnowledgeDownload download(store_, list_network(), 1);
  Reporter report(&list_progress(), store_.clock());
  String collections(allocator_), wikipedias(allocator_);
  BookOffers offers(allocator_);
  Result r = download.fetch(kCollectionsUrl, kMaxListBytes, report, &collections);
  if (r == Result::Ok) r = download.fetch(kWikipediaUrl, kMaxListBytes, report, &wikipedias);
  if (r == Result::Ok && !(parse_collections(allocator_, collections, &offers) && parse_wikipedias(allocator_, wikipedias, &offers))) r = Result::ServerError;
  if (r != Result::Ok) {
    list_trouble("The list of libraries could not be updated. ", r, download.detail());
    return;
  }
  filesystem::IFileSystem& files = *host_.files;
  // The drug labels have a list of their own; without an answer what was known of them stays.
  LabelList labels(allocator_);
  String text(allocator_), kept(allocator_);
  bool listed = download.fetch(kLabelListUrl, kMaxLabelListBytes, report, &text) == Result::Ok && parse_label_list(text, &labels);
  if (listed) (void)(write_label_list(labels, &kept) && shared::make_folders(files, layout::kKnowledgeFolder) && shared::write_text_file(files, layout::kKnowledgeLabels, kept));
  else listed = shared::read_text_file(files, allocator_, layout::kKnowledgeLabels, kMaxListBytes, &text) && parse_label_list(text, &labels);
  (void)add_label_offer(allocator_, listed ? &labels : nullptr, &offers);
  (void)(shared::make_folders(files, layout::kKnowledgeFolder) && shared::write_text_file(files, layout::kKnowledgeWikipedias, wikipedias) && shared::write_text_file(files, layout::kKnowledgeCollections, collections));
  kernel::ScopedMutex guard(lock_);
  move_all(&offers, &offers_);
  ++status_.offers_serial;
  (void)status_.result.assign("The list of libraries is up to date.");
}

void KnowledgeService::fetch_library(StringView words) {
  KnowledgeDownload download(store_, list_network(), 1);
  Reporter report(&list_progress(), store_.clock());
  String url(allocator_), body(allocator_);
  BookOffers found(allocator_);
  Result r = library_search_url(words, &url) ? download.fetch(url, kMaxListBytes, report, &body) : Result::OutOfMemory;
  if (r == Result::Ok && !parse_library(allocator_, body, &found)) r = Result::ServerError;
  if (r != Result::Ok) list_trouble("The Kiwix library could not be asked. ", r, download.detail());
  kernel::ScopedMutex guard(lock_);
  bool newer = false;
  for (const UniquePointer<Job>& j : jobs_.view()) newer = newer || j->kind == Job::Kind::Library;
  status_.asking = newer;
  if (r != Result::Ok) return;
  (void)(status_.result.append_uint(found.count()) && status_.result.append(found.count() == 1 ? " library was found." : " libraries were found."));
  move_all(&found, &library_);
  ++status_.offers_serial;
}

void KnowledgeService::find() {
  while (true) {
    String file(allocator_), words(allocator_);
    bool removing = false, searching = false;
    {
      kernel::ScopedMutex guard(lock_);
      removing = removals_.count() && !closing_;
      searching = !removing && search_wanted_ && !closing_;
      if (removing) (void)file.assign(removals_[0]);
      if (searching) {
        (void)(words.assign(wanted_) && file.assign(wanted_file_));
        search_wanted_ = false;
        __atomic_store_n(&stop_search_, false, __ATOMIC_RELAXED);
      }
      if (!removing && !searching) finding_ = false;
    }
    if (removing) remove_now(file);
    else if (searching) search_now(words, file);
    else break;
    tell();
  }
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with `this`)
}

void KnowledgeService::remove_now(StringView file) {
  // Who reads a page lets go of the library when the page is done, the download when it looks at its cancel flag.
  bool gone = false, closing = false;
  for (uint32_t i = 0; i < kRemoveTries && !gone && !closing; ++i) {
    if (i) store_.clock().sleep(kRemovePauseMs);
    bool running = false;
    {
      kernel::ScopedMutex guard(lock_);
      running = status_.job_file == file;
      closing = closing_;
    }
    if (!running) gone = store_.remove(file);
  }
  {
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = removals_.count(); i-- > 0;)
      if (removals_[i] == file) (void)removals_.remove_at(i);
    if (!gone && !closing_) {
      status_.failed = true;
      (void)status_.result.assign("The library could not be deleted: the disk refused, or the file is in use.");
    }
  }
  if (!closing) reload();
}

void KnowledgeService::search_now(StringView words, StringView file) {
  List<SharedPointer<Book>> books(allocator_);
  List<Hit> hits(allocator_);
  FoundPages found(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    for (const UniquePointer<OpenBook>& b : open_.view())
      if (file.empty() || b->file == file) (void)books.push_back(b->book);
  }
  const ArrayView<const SharedPointer<Book>> list = static_cast<const List<SharedPointer<Book>>&>(books).view();
  const Stop stop{&stopped, &stop_search_};
  SearchOutcome outcome;
  if (!words.empty()) outcome = knowledge::search(list, allocator_, words, kMostFound, /*titles_only=*/false, stop, &hits);
  for (const Hit& hit : hits.view()) {
    Book& book = *list[hit.book];
    ZimEntry entry(allocator_);
    UniquePointer<FoundPage> page = UniquePointer<FoundPage>::make(allocator_, allocator_);
    if (book.archive().entry(hit.page, &entry) != ZimResult::Ok) continue;
    if (!page || !page->title.assign(hit.title) || !page->library.assign(book.title()) || !entry_address(book, entry, &page->address)) [[unlikely]] break;
    page->page = hit.page;
    if (!found.push_back(util::move(page))) [[unlikely]] break;
  }
  const uint64_t count = found.count();
  {
    kernel::ScopedMutex guard(lock_);
    if (stopped(&stop_search_) && search_wanted_) return;      // (another one is wanted already)
    move_all(&found, &found_);
    status_.searching = search_wanted_;
    status_.some_words = outcome.some_words, status_.more_unread = outcome.more_unread, status_.text_matches = outcome.text_matches;
    ++status_.found_serial;
  }
  tell();
  // What the pages say about it, for the ones at the top. (Nobody else writes found_ while this thread is here.)
  for (uint64_t i = 0; i < count && i < kExcerpts && !stopped(&stop_search_); ++i) {
    ArchiveAddress address(allocator_);
    String excerpt(allocator_);
    uint32_t page = 0;
    {
      kernel::ScopedMutex guard(lock_);
      page = found_[i]->page;
      if (!parse_address(found_[i]->address, &address)) continue;
    }
    for (const SharedPointer<Book>& book : list)
      if (book->host().equals_ignore_case(address.host)) (void)make_excerpt(*book, page, words, kExcerptCharacters, &excerpt);
    const bool show = (i + 1) % kExcerptsAtOnce == 0 || i + 1 == count || i + 1 == kExcerpts;
    {
      kernel::ScopedMutex guard(lock_);
      (void)found_[i]->excerpt.assign(excerpt);
      status_.found_serial += show;
    }
    if (show) tell();
  }
}

}  // namespace knowledge
