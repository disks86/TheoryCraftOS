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

#include "Document/Pdf/PdfPages.hpp"

#include "Kernel/Thread.hpp"
#include "Utility/Move.hpp"

namespace document::pdf {

namespace {
constexpr uint64_t kReadStep = 256u << 10;
}  // namespace

graphics::Surface PdfPages::Image::surface() {
  graphics::Surface s;
  if (area.empty() || bytes == 0) return s;
  s.width = static_cast<uint32_t>(area.x1 - area.x0);
  s.height = static_cast<uint32_t>(area.y1 - area.y0);
  s.pitch = s.width;
  if (canvas.pixels().count() >= uint64_t{s.pitch} * s.height) s.pixels = canvas.pixels().view();
  return s;
}

PdfPages::PdfPages(allocators::IAllocator& allocator)
    : allocator_(allocator), path_(allocator), password_(allocator), wanted_(allocator), images_(allocator), contents_(allocator), search_(allocator), copying_(allocator) {}

// --- What is asked for --------------------------------------------------------------------------------------------------------------------

bool PdfPages::open(filesystem::IFileSystem& files, StringView path) {
  {
    kernel::ScopedMutex guard(lock_);
    if (shut_ || !path_.assign(path)) [[unlikely]] return false;
    files_ = &files;
    const uint32_t serial = status_.serial + 1;
    status_ = Status();
    status_.serial = serial;
    status_.state = State::Reading;
    drop_all();
    open_asked_ = true;
    close_asked_ = password_asked_ = false;
    cancel_.set(true);
  }
  tell(kState);
  wake();
  return true;
}

bool PdfPages::give_password(StringView password) {
  {
    kernel::ScopedMutex guard(lock_);
    if (shut_ || status_.state != State::NeedsPassword || !password_.assign(password)) return false;
    password_asked_ = true;
  }
  wake();
  return true;
}

void PdfPages::close() {
  {
    kernel::ScopedMutex guard(lock_);
    if (shut_) return;
    const uint32_t serial = status_.serial + 1;
    status_ = Status();
    status_.serial = serial;
    drop_all();
    open_asked_ = password_asked_ = false;
    close_asked_ = true;
    cancel_.set(true);
  }
  tell(kState);
  wake();
}

void PdfPages::shut_down() {
  {
    kernel::ScopedMutex guard(lock_);
    shut_ = true;
    cancel_.set(true);
  }
  while (__atomic_load_n(&threads_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
  kernel::ScopedMutex document(document_lock_);      // (a printer may still draw a page)
  kernel::ScopedMutex guard(lock_);
  status_.state = State::Empty;
  drop_all();
  document_.reset();
}

bool PdfPages::idle() {
  kernel::ScopedMutex guard(lock_);
  return !active_ && __atomic_load_n(&threads_, __ATOMIC_ACQUIRE) == 0;
}

void PdfPages::drop_all() {
  info_ = nullptr;
  wanted_.clear();
  images_.clear();
  contents_.clear();
  const uint32_t serial = found_.serial;
  found_ = Found();
  found_.serial = serial;
  copying_.running = copying_.ready = false;
  copying_.text.clear();
  // (the password is forgotten as soon as it has been tried)
  password_.clear();
}

PdfPages::Status PdfPages::status() {
  kernel::ScopedMutex guard(lock_);
  return status_;
}

SharedPointer<const PdfPages::Info> PdfPages::info() {
  kernel::ScopedMutex guard(lock_);
  return info_;
}

void PdfPages::want(ArrayView<const Wanted> pages) {
  bool any = false;
  {
    kernel::ScopedMutex guard(lock_);
    if (shut_ || status_.state != State::Ready) return;
    wanted_.clear();
    ++clock_;
    bool still = false;
    for (const Wanted& w : pages) {
      if (w.page >= info_->sizes.count() || w.needed.empty() || w.area.empty() || wanted_.count() >= kMaxWanted) continue;
      if (!wanted_.push_back(w)) [[unlikely]] break;
      still |= drawing_now_ && drawing_.page == w.page && drawing_.scale == w.scale && w.needed.intersect(drawing_.area).x0 == w.needed.x0 && w.needed.intersect(drawing_.area).y0 == w.needed.y0 &&
               w.needed.intersect(drawing_.area).x1 == w.needed.x1 && w.needed.intersect(drawing_.area).y1 == w.needed.y1;
      for (SharedPointer<Image>& i : images_)
        if (i->page == w.page) i->used = clock_;
    }
    if (drawing_now_ && !still) cancel_.set(true);
    Wanted next;
    any = !active_ && choose(&next) != Job::None;
  }
  if (any) wake();
}

SharedPointer<const PdfPages::Contents> PdfPages::contents(uint32_t page) {
  kernel::ScopedMutex guard(lock_);
  for (const SharedPointer<Contents>& c : contents_)
    if (c->page == page) return c;
  return nullptr;
}

bool PdfPages::find(StringView words, uint32_t page, uint64_t from, bool backwards) {
  words = words.trimmed();
  {
    kernel::ScopedMutex guard(lock_);
    if (status_.state != State::Ready || words.empty() || page >= info_->sizes.count() || !search_.words.assign(words)) return false;
    search_.page = search_.start = page;
    search_.from = from;
    search_.backwards = backwards;
    const uint32_t serial = found_.serial + 1;
    found_ = Found();
    found_.serial = serial;
    found_.running = true;
  }
  wake();
  return true;
}

void PdfPages::stop_finding() {
  kernel::ScopedMutex guard(lock_);
  found_.running = false;
}

PdfPages::Found PdfPages::found() {
  kernel::ScopedMutex guard(lock_);
  return found_;
}

bool PdfPages::copy(TextPlace from, TextPlace to) {
  {
    kernel::ScopedMutex guard(lock_);
    if (status_.state != State::Ready || !info_->may_copy || !(from < to) || from.page >= info_->sizes.count()) return false;
    const uint32_t last = static_cast<uint32_t>(info_->sizes.count()) - 1;
    copying_.at = from;
    copying_.to = to.page > last ? TextPlace{last, TextPlace::kEnd} : to;
    copying_.text.clear();
    copying_.ready = false;
    copying_.running = true;
  }
  wake();
  return true;
}

bool PdfPages::take_copied(String* out, bool* whole) {
  kernel::ScopedMutex guard(lock_);
  if (!copying_.ready) return false;
  copying_.ready = false;
  *whole = copying_.whole;
  const bool good = out->assign(copying_.text);
  copying_.text.clear();
  return good;
}

bool PdfPages::draw(uint32_t page, double scale, Canvas* canvas) {
  kernel::ScopedMutex document(document_lock_);
  if (!document_ || page >= document_->page_count() || status().state != State::Ready) return false;
  double width = 0, height = 0;
  document_->page_size(page, &width, &height);
  const double w = width * scale + 0.5, h = height * scale + 0.5;
  if (!(w >= 1 && h >= 1 && w * h < 4.0e8)) return false;
  return document_->render(page, scale, IRect{0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h)}, nullptr, canvas);
}

// --- The thread ---------------------------------------------------------------------------------------------------------------------------

void PdfPages::wake() {
  {
    kernel::ScopedMutex guard(lock_);
    if (shut_ || active_) return;
    active_ = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  if (kernel::running()) {
    if (kernel::Thread* thread = kernel::spawn(&PdfPages::thread_main, this, "pdf-pages")) {
      kernel::detach(thread);
      return;
    }
  }
  thread_main(this);      // (no threads here, or none to be had)
}

void PdfPages::thread_main(void* self) {
  auto* pages = static_cast<PdfPages*>(self);
  while (pages->step()) {
  }
  __atomic_fetch_sub(&pages->threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with it: shut_down() may free it now)
}

const PdfPages::Wanted* PdfPages::missing(bool in_view) const {
  for (const Wanted& w : wanted_) {
    if (w.in_view != in_view) continue;
    bool there = false;
    for (const SharedPointer<Image>& i : images_) there |= i->covers(w.page, w.scale, w.needed);
    if (!there) return &w;
  }
  return nullptr;
}

bool PdfPages::unread(bool in_view, Wanted* wanted) const {
  for (const Wanted& w : wanted_) {
    bool there = w.in_view != in_view;
    for (const SharedPointer<Contents>& c : contents_) there |= c->page == w.page;
    if (there) continue;
    *wanted = w;
    return true;
  }
  return false;
}

PdfPages::Job PdfPages::choose(Wanted* wanted) {
  if (close_asked_) return Job::Close;
  if (open_asked_) return Job::Open;
  if (password_asked_) return Job::Password;
  if (status_.state != State::Ready) return Job::None;
  if (const Wanted* w = missing(true)) {
    *wanted = *w;
    return Job::Draw;
  }
  if (unread(/*in_view=*/true, wanted)) return Job::Read;
  if (copying_.running) return Job::Copy;
  if (found_.running) return Job::Find;
  if (const Wanted* w = missing(false)) {
    *wanted = *w;
    return Job::Draw;
  }
  return unread(/*in_view=*/false, wanted) ? Job::Read : Job::None;
}

bool PdfPages::step() {
  Wanted wanted;
  Job job = Job::None;
  {
    kernel::ScopedMutex guard(lock_);
    if (!shut_) job = choose(&wanted);
    if (job == Job::None) {
      active_ = false;
      return false;
    }
    cancel_.set(false);
    if (job == Job::Draw) drawing_ = wanted, drawing_now_ = true;
    if (job == Job::Open) open_asked_ = false;
    if (job == Job::Password) password_asked_ = false;
    if (job == Job::Close) close_asked_ = false;
  }
  kernel::ScopedMutex document(document_lock_);
  switch (job) {
    case Job::Open: do_open(); break;
    case Job::Password: do_password(); break;
    case Job::Close: document_.reset(); break;
    case Job::Draw: do_draw(wanted); break;
    case Job::Read: do_read(wanted.page); break;
    case Job::Find: do_find(); break;
    case Job::Copy: do_copy(); break;
    case Job::None: break;
  }
  return true;
}

// --- The work -----------------------------------------------------------------------------------------------------------------------------

void PdfPages::do_open() {
  document_.reset();      // (the one before: the memory is needed)
  Status now;
  String path(allocator_);
  filesystem::IFileSystem* files = nullptr;
  {
    kernel::ScopedMutex guard(lock_);
    now = status_;
    files = files_;
    if (!path.assign(path_)) [[unlikely]] now.failure = Failure::OutOfMemory;
  }
  const auto fail = [&](Failure why, filesystem::Status status) {
    document_.reset();
    {
      kernel::ScopedMutex guard(lock_);
      if (status_.serial != now.serial) return;      // (something else was asked for meanwhile)
      status_.state = State::Failed;
      status_.failure = why;
      status_.file = status;
    }
    tell(kState);
  };
  if (now.failure != Failure::None) [[unlikely]] return fail(now.failure, filesystem::Status::OutOfMemory);
  UniquePointer<filesystem::IFile> file;
  const filesystem::Status status = files->open_file(path, filesystem::OpenMode::Read, &file);
  if (status != filesystem::Status::Ok) [[unlikely]] return fail(Failure::File, status);
  const uint64_t size = file->size();
  if (size > kMaxFileBytes) [[unlikely]] return fail(Failure::TooLarge, status);
  document_ = UniquePointer<PdfDocument>::make(allocator_, allocator_);
  if (!document_ || !document_->data().append_unwritten(size)) [[unlikely]] return fail(Failure::OutOfMemory, status);
  uint64_t at = 0;
  while (at < size) {
    if (cancel_.cancelled()) return;
    const uint64_t part = size - at < kReadStep ? size - at : kReadStep;
    uint64_t got = 0;
    const filesystem::Status read = file->read(at, document_->data().writable_view().subview(at, part), &got);
    if (read != filesystem::Status::Ok || got == 0 || got > part) [[unlikely]] return fail(Failure::File, read == filesystem::Status::Ok ? filesystem::Status::IoError : read);
    at += got;
    const bool news = at * 20 / size != (at - got) * 20 / size;      // (twenty times in all)
    if (!news) continue;
    {
      kernel::ScopedMutex guard(lock_);
      if (status_.serial == now.serial) status_.read = at, status_.size = size;
    }
    tell(kState);
  }
  file.reset();
  opened(document_->open(StringView()), /*password=*/false);
}

void PdfPages::do_password() {
  if (!document_) return;
  String password(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    password = util::move(password_);
    password_.clear();
  }
  opened(document_->open(password), /*password=*/true);
}

void PdfPages::opened(OpenResult result, bool password) {
  SharedPointer<Info> info;
  bool good = true;
  if (result == OpenResult::Ok) {
    info = SharedPointer<Info>::make(allocator_, allocator_);
    good = static_cast<bool>(info);
    if (good) {
      const uint32_t pages = document_->page_count();
      good = document_->title(&info->title) && document_->outline(&info->outline) && info->sizes.reserve(pages);
      bool named = false;      // a page is called something else than its number
      String number(allocator_);
      for (uint32_t p = 0; good && p < pages; ++p) {
        double w = 0, h = 0;
        document_->page_size(p, &w, &h);
        good = info->sizes.push_back(PageSize{static_cast<float>(w), static_cast<float>(h)});
        if (p >= kMaxLabels || !good) continue;
        String label(allocator_);
        number.clear();
        good = document_->page_label(p, &label) && number.append_uint(uint64_t{p} + 1);
        named |= !label.view().equals(number);
        good = good && info->labels.push_back(util::move(label));
      }
      if (!named) info->labels.clear();
      info->may_copy = document_->may_copy();
      info->may_print = document_->may_print();
      info->encrypted = document_->encrypted();
      info->repaired = document_->repaired();
    }
  }
  if (!good) [[unlikely]] result = OpenResult::OutOfMemory;
  if (result != OpenResult::Ok && result != OpenResult::NeedsPassword) document_.reset();
  {
    kernel::ScopedMutex guard(lock_);
    if (open_asked_ || close_asked_ || shut_) return;
    switch (result) {
      case OpenResult::Ok:
        info_ = util::move(info);
        status_.state = State::Ready;
        break;
      case OpenResult::NeedsPassword:
        status_.state = State::NeedsPassword;
        status_.password_refused = password;
        break;
      default:
        status_.state = State::Failed;
        status_.failure = result == OpenResult::NotPdf ? Failure::NotPdf : result == OpenResult::Damaged ? Failure::Damaged : result == OpenResult::UnsupportedSecurity ? Failure::Security : Failure::OutOfMemory;
        break;
    }
  }
  tell(kState);
}

void PdfPages::do_draw(const Wanted& wanted) {
  SharedPointer<Image> image = SharedPointer<Image>::make(allocator_, allocator_);
  // (What could not be drawn for want of memory is missing from the picture; the rest is shown.)
  const bool drawn = image && document_ && (document_->render(wanted.page, wanted.scale, wanted.area, &cancel_, &image->canvas) || image->canvas.depth() != 0);
  {
    kernel::ScopedMutex guard(lock_);
    drawing_now_ = false;
    if (cancel_.cancelled() || !image || status_.state != State::Ready) return;
    image->page = wanted.page;
    image->scale = wanted.scale;
    image->area = wanted.area;
    image->used = clock_;
    if (drawn) image->bytes = image->canvas.pixels().count() * sizeof(uint32_t);
    keep(image);
  }
  tell(kImages);
}

void PdfPages::keep(const SharedPointer<Image>& image) {
  // What it takes the place of.
  for (uint64_t i = images_.count(); i-- > 0;) {
    const Image& old = *images_[i];
    if (old.page == image->page && (old.scale != image->scale || image->covers(old.page, old.scale, old.area))) images_.remove_at(i);
  }
  uint64_t bytes = image->bytes;
  for (const SharedPointer<Image>& i : images_) bytes += i->bytes;
  while (bytes > kMaxImageBytes) {
    uint64_t oldest = images_.count();
    for (uint64_t i = 0; i < images_.count(); ++i) {
      bool needed = false;
      for (const Wanted& w : wanted_) needed |= w.in_view && images_[i]->covers(w.page, w.scale, w.needed);
      if (!needed && (oldest == images_.count() || images_[i]->used < images_[oldest]->used)) oldest = i;
    }
    if (oldest == images_.count()) break;
    bytes -= images_[oldest]->bytes;
    images_.remove_at(oldest);
  }
  (void)images_.push_back(image);
}

void PdfPages::keep(const SharedPointer<Contents>& contents) {
  for (uint64_t i = contents_.count(); i-- > 0;)
    if (contents_[i]->page == contents->page) contents_.remove_at(i);
  for (uint64_t i = 0; contents_.count() >= kMaxContents && i < contents_.count();) {
    bool needed = false;
    for (const Wanted& w : wanted_) needed |= w.in_view && contents_[i]->page == w.page;
    if (needed) ++i;
    else contents_.remove_at(i);
  }
  (void)contents_.push_back(contents);
}

SharedPointer<PdfPages::Contents> PdfPages::read_contents(uint32_t page) {
  {
    kernel::ScopedMutex guard(lock_);
    for (const SharedPointer<Contents>& c : contents_)
      if (c->page == page) return c;
  }
  SharedPointer<Contents> made = SharedPointer<Contents>::make(allocator_, allocator_);
  if (!made || !document_) [[unlikely]] return nullptr;
  made->page = page;
  // (What memory there was not for is left out: a page without its links can still be read.)
  (void)document_->text(page, &cancel_, &made->text);
  if (!cancel_.cancelled() && !document_->links(page, &made->links)) [[unlikely]] made->links.clear();
  return cancel_.cancelled() ? nullptr : made;
}

void PdfPages::do_read(uint32_t page) {
  SharedPointer<Contents> made = read_contents(page);
  {
    kernel::ScopedMutex guard(lock_);
    if (cancel_.cancelled() || status_.state != State::Ready) return;
    if (!made) {      // (no memory: the page is not asked for again and again)
      for (uint64_t i = wanted_.count(); i-- > 0;)
        if (wanted_[i].page == page) wanted_.remove_at(i);
      return;
    }
    keep(made);
  }
  tell(kContents);
}

void PdfPages::do_find() {
  Search now(allocator_);
  Found result;
  uint32_t pages = 0;
  {
    kernel::ScopedMutex guard(lock_);
    if (!info_ || !now.words.assign(search_.words)) [[unlikely]] {
      found_.running = false;
      return;
    }
    now.page = search_.page;
    now.start = search_.start;
    now.from = search_.from;
    now.backwards = search_.backwards;
    result = found_;
    pages = static_cast<uint32_t>(info_->sizes.count());
  }
  const SharedPointer<Contents> page = read_contents(now.page);
  if (cancel_.cancelled()) return;
  uint64_t begin = 0, end = 0;
  if (page) {
    result.any_text |= !page->text.text().empty();
    result.found = page->text.find(now.words, now.from, now.backwards, &begin, &end);
  }
  ++result.pages_done;
  if (result.found) {
    result.page = now.page;
    page->text.characters_of(begin, end, &result.first, &result.last);
    bool first = true;
    for (uint64_t i = result.first; i < result.last && i < page->text.characters().size(); ++i) {
      const Box& b = page->text.characters()[i].box;
      if (first) result.box = b;
      first = false;
      result.box.x0 = b.x0 < result.box.x0 ? b.x0 : result.box.x0;
      result.box.y0 = b.y0 < result.box.y0 ? b.y0 : result.box.y0;
      result.box.x1 = b.x1 > result.box.x1 ? b.x1 : result.box.x1;
      result.box.y1 = b.y1 > result.box.y1 ? b.y1 : result.box.y1;
    }
  }
  // (the page it began on is looked at once more at the end, for what is on the other side of where it began)
  result.running = !result.found && result.pages_done <= pages;
  const bool turns = now.backwards ? now.page == 0 : now.page + 1 >= pages;
  const bool tells = !result.running || result.pages_done % 16 == 0;
  {
    kernel::ScopedMutex guard(lock_);
    if (found_.serial != result.serial || !found_.running) return;      // (another search, or none, by now)
    if (result.running) {
      result.wrapped |= turns;
      search_.page = turns ? (now.backwards ? pages - 1 : 0) : now.backwards ? now.page - 1 : now.page + 1;
      search_.from = now.backwards ? TextPlace::kEnd : 0;
    } else if (result.found) {
      keep(page);
    }
    found_ = result;
  }
  if (tells) tell(kFound);
}

void PdfPages::do_copy() {
  TextPlace at, to;
  {
    kernel::ScopedMutex guard(lock_);
    at = copying_.at;
    to = copying_.to;
  }
  const SharedPointer<Contents> page = read_contents(at.page);
  if (cancel_.cancelled()) return;
  {
    kernel::ScopedMutex guard(lock_);
    if (!copying_.running || !(copying_.at == at) || !(copying_.to == to)) return;      // (something else is to be copied by now)
    bool good = true;
    if (page) {
      const StringView text = page->text.between(at.index, at.page == to.page ? to.index : TextPlace::kEnd);
      if (text.size() > kMaxCopied - copying_.text.size()) good = false;
      else good = (copying_.text.empty() || text.empty() || copying_.text.push_back('\n')) && copying_.text.append(text);
    }
    if (good && at.page < to.page) {
      copying_.at = TextPlace{at.page + 1, 0};
      return;
    }
    copying_.running = false;
    copying_.ready = !copying_.text.empty();
    copying_.whole = good;      // (else: as many pages as there was room for)
  }
  tell(kCopied);
}

}  // namespace document::pdf
