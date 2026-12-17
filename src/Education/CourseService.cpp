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
#include "Education/CourseService.hpp"
#include "Ai/Value.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Utility/Move.hpp"

namespace education {

namespace shared = desktop::appman;
namespace layout = filesystem::layout;
using filesystem::Status;

namespace {

constexpr uint64_t kMaxSettingsBytes = 16u << 20;

// Small letters, of the Latin alphabet without accents only.
constexpr char lower(char c) { return static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c | 0x20) : c; }

bool has_word(StringView text, StringView word) {
  for (uint64_t at = 0; word.size() <= text.size() - at; ++at) {
    uint64_t same = 0;
    while (same < word.size() && lower(text[at + same]) == lower(word[same])) ++same;
    if (same == word.size()) return true;
    if (at == text.size()) break;
  }
  return false;
}

bool has_all_words(StringView text, StringView words) {
  StringView word;
  while (words.next_token(' ', &word))
    if (!word.empty() && !has_word(text, word)) return false;
  return true;
}

// Which of the files of a thing are needed to show it: one video, not all resolutions, and one of several documents.
bool is_needed(ArrayView<const ContentFile> files, uint64_t index, bool small) {
  const ContentFile& file = files[index];
  if (file.role != ContentFile::Role::Main && file.role != ContentFile::Role::Smaller) return true;
  const ContentFile::Role wanted = small ? ContentFile::Role::Smaller : ContentFile::Role::Main;
  uint64_t best = files.size();
  for (uint64_t i = 0; i < files.size(); ++i) {
    const ContentFile::Role role = files[i].role;
    if (role != ContentFile::Role::Main && role != ContentFile::Role::Smaller) continue;
    if (best == files.size() || (role == wanted && files[best].role != wanted)) best = i;
  }
  return best == index;
}

StringView last_part(StringView path) {
  while (path.ends_with('/')) path = path.without_suffix(1);
  return path.rfind('/') == StringView::npos ? path : path.without_prefix(path.rfind('/') + 1);
}

}  // namespace

bool CourseService::comes_before(StringView a, StringView b) {
  const uint64_t n = a.size() < b.size() ? a.size() : b.size();
  for (uint64_t i = 0; i < n; ++i)
    if (lower(a[i]) != lower(b[i])) return static_cast<uint8_t>(lower(a[i])) < static_cast<uint8_t>(lower(b[i]));
  return a.size() < b.size();
}

struct CourseService::Files {
  explicit Files(allocators::IAllocator& a) : list(a), known(a) {}
  List<ContentFile> list;
  Dictionary<Id, uint32_t, IdHash> known;
  uint64_t bytes = 0;
  [[nodiscard]] bool add(const ContentFile& f) {
    if (known.contains(f.md5)) return true;
    if (f.bytes > ~uint64_t{0} - bytes) [[unlikely]] return false;
    bytes += f.bytes;
    return list.push_back(f) && known.put(f.md5, 0);
  }
};

CourseService::CourseService(allocators::IAllocator& a, const EducationHost& host)
    : allocator_(a), host_(host), store_(a, *host.files, host.clock), registry_(a), status_(a), channels_(a), offers_(a), learners_(a), classroom_(a), jobs_(a) {
  progress_[0].changed = &CourseService::on_progress;
  progress_[0].context = this;
}

CourseService::~CourseService() {
  {
    kernel::ScopedMutex guard(lock_);
    closing_ = true;
  }
  for (Progress& p : progress_) p.request_cancel();
  while (__atomic_load_n(&threads_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
}

void CourseService::start() {
  String text(allocator_);
  ChannelOffers offers(allocator_);
  if (load_text(*host_.files, allocator_, layout::kEducationChannels, kMaxChannelListBytes, &text)) (void)parse_channels(allocator_, text, &offers);
  List<Id> people(allocator_);
  (void)list_learners(*host_.files, &people);
  List<UniquePointer<Learner>> read(allocator_);
  for (const Id& id : people.view()) {
    UniquePointer<Learner> one = UniquePointer<Learner>::make(allocator_, allocator_, id);
    if (one && one->load(*host_.files)) (void)read.push_back(util::move(one));
  }
  {
    kernel::ScopedMutex guard(lock_);
    if (offers_.empty())      // (else a newer list has come meanwhile)
      for (UniquePointer<ChannelOffer>& o : offers) (void)offers_.push_back(util::move(o));
    for (UniquePointer<Learner>& l : read) (void)learners_.push_back(util::move(l));
  }
  load_settings();
  load_classes();
  load_queue();
  Id id;
  if (people.empty() && !add_learner("Learner 1", &id)) [[unlikely]] finished("Learner 1", Result::FileError, {}, {});
  {
    kernel::ScopedMutex guard(lock_);
    if (!learner_of(learner_) && learners_.count()) learner_ = learners_[0]->id();
    reading_ = true;
  }
  wake(0);
}

void CourseService::read_channels() {
  (void)store_.start();
  List<Id> ids(allocator_);
  (void)store_.channels(&ids);
  String path(allocator_), name(allocator_);
  for (const Id& id : ids.view()) {
    SharedPointer<Channel> channel;
    {
      kernel::ScopedMutex guard(lock_);
      if (closing_) return;
    }
    if (!CourseStore::index_path(id, &path)) [[unlikely]] return;
    const Channel::Result r = Channel::open(allocator_, registry_, *host_.files, path, &channel);
    if (r == Channel::Result::Ok && channel->id() == id && put_channel(util::move(channel))) continue;
    name.clear();
    (void)append_id(id, &name);
    finished(name, r == Channel::Result::OutOfMemory ? Result::OutOfMemory : Result::Damaged, "its table of contents cannot be read", {});
  }
  courses_changed();
}

bool CourseService::put_channel(SharedPointer<Channel> channel) {
  {
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = 0; i < channels_.count(); ++i)
      if (channels_[i]->id() == channel->id()) (void)channels_.remove_at(i--);
    uint64_t at = channels_.count();
    while (at > 0 && comes_before(channel->name(), channels_[at - 1]->name())) --at;
    if (!channels_.insert(at, util::move(channel))) [[unlikely]] return false;
  }
  courses_changed();
  return true;
}

void CourseService::courses_changed() {
  {
    kernel::ScopedMutex guard(lock_);
    ++status_.courses_serial;
  }
  tell();
}

bool CourseService::status(EducationStatus* out) const {
  kernel::ScopedMutex guard(lock_);
  const Progress& p = progress_[0];
  out->phase = p.current_phase();
  out->done = p.bytes_done(), out->total = p.bytes_total(), out->speed = p.speed();
  out->waiting = 0, out->asking = false;
  for (const UniquePointer<Job>& j : jobs_.view()) (j->kind == Job::Kind::Offers ? out->asking = true : out->waiting += 1 != 0);
  out->asking = out->asking || status_.asking;
  out->stopped = paused_ && out->waiting;
  out->failed = status_.failed;
  out->courses_serial = status_.courses_serial, out->offers_serial = status_.offers_serial, out->learners_serial = status_.learners_serial, out->classes_serial = status_.classes_serial;
  return out->job.assign(status_.job) && out->result.assign(status_.result) && out->detail.assign(status_.detail);
}

bool CourseService::channels(Channels* out) const {
  kernel::ScopedMutex guard(lock_);
  out->clear();
  for (const SharedPointer<Channel>& c : channels_.view())
    if (!out->push_back(c)) [[unlikely]] return false;
  return true;
}

SharedPointer<Channel> CourseService::channel(const Id& id) const {
  kernel::ScopedMutex guard(lock_);
  for (const SharedPointer<Channel>& c : channels_.view())
    if (c->id() == id) return c;
  return {};
}

bool CourseService::lesson(const Id& node, Lesson* out) {
  kernel::ScopedMutex guard(lock_);
  for (const SharedPointer<Channel>& c : channels_.view()) {
    const uint32_t at = c->find(node);
    if (at == kNoNode) continue;
    out->channel = c;
    out->index = at;
    return true;
  }
  return false;
}

bool CourseService::is_waiting(const Id& channel) const {
  kernel::ScopedMutex guard(lock_);
  if (busy_ && busy_->channel == channel) return true;
  for (const UniquePointer<Job>& j : jobs_.view())
    if (j->channel == channel) return true;
  return false;
}

bool CourseService::is_waiting(const Id& channel, const Id& node) const {
  const auto has = [&](const Job& j) {
    if (j.kind != Job::Kind::Files || !(j.channel == channel)) return false;
    for (const Id& n : j.nodes.view())
      if (n == node) return true;
    return false;
  };
  kernel::ScopedMutex guard(lock_);
  if (busy_ && has(*busy_)) return true;
  for (const UniquePointer<Job>& j : jobs_.view())
    if (has(*j)) return true;
  return false;
}

// ---- what is in the channels -------------------------------------------------------------------------------------------------------------------------------

bool CourseService::node_wanted(const Channel& channel, uint32_t index) const {
  const Node& n = channel.node(index);
  return can_show(n.kind) && n.file_count && (!n.for_teachers || teaching());
}

bool CourseService::is_here(const Lesson& lesson) const {
  const ContentFile* file = nullptr;
  return look_of(store_, lesson, &file) != Look::Nothing;
}

bool CourseService::collect(const Channel& channel, uint32_t first, uint32_t end, bool small, Files* out) const {
  for (uint32_t i = first; i < end; ++i) {
    if (!node_wanted(channel, i)) continue;
    const ArrayView<const ContentFile> files = channel.files(channel.node(i));
    // (a video that is here in the other resolution is not fetched again)
    bool have = false;
    for (const ContentFile& f : files) have = have || ((f.role == ContentFile::Role::Main || f.role == ContentFile::Role::Smaller) && store_.has(f.md5));
    for (uint64_t k = 0; k < files.size(); ++k) {
      const bool main = files[k].role == ContentFile::Role::Main || files[k].role == ContentFile::Role::Smaller;
      if (main && have ? store_.has(files[k].md5) : is_needed(files, k, small))
        if (!out->add(files[k])) [[unlikely]] return false;
    }
  }
  return true;
}

Amount CourseService::amount(const Channel& channel, uint32_t node) const {
  Amount a;
  Files files(allocator_);
  const Node& top = channel.node(node);
  const bool teachers = teaching();
  if (!collect(channel, node, top.end, small_videos(), &files)) [[unlikely]] return a;
  for (const ContentFile& f : files.list.view()) {
    a.bytes += f.bytes;
    if (!store_.has(f.md5)) a.missing += f.bytes;
  }
  for (uint32_t i = node; i < top.end; ++i) {
    const Node& n = channel.node(i);
    if (n.kind == Kind::Topic || (n.for_teachers && !teachers)) continue;
    if (!can_show(n.kind) || n.file_count == 0) {
      ++a.cannot_show;
      continue;
    }
    ++a.things;
    bool here = n.kind == Kind::Slideshow;
    for (const ContentFile& f : channel.files(n)) {
      if (n.kind == Kind::Slideshow) here = here && (f.role != ContentFile::Role::Slide || store_.has(f.md5));
      else here = here || ((f.role == ContentFile::Role::Main || f.role == ContentFile::Role::Smaller) && store_.has(f.md5));
    }
    a.here += here;
  }
  kernel::ScopedMutex guard(lock_);
  const Learner* who = current();
  for (uint32_t i = node; who && i < top.end; ++i) {
    const Node& n = channel.node(i);
    if (!can_show(n.kind) || n.file_count == 0 || (n.for_teachers && !teachers)) continue;
    const Study* s = who->find(n.content);
    a.done += s && s->complete;
    a.begun += s && !s->complete;
  }
  return a;
}

bool CourseService::search(StringView words, List<Lesson>* out) const {
  out->clear();
  words = words.trimmed();
  if (words.empty()) return true;
  Channels all(allocator_);
  if (!channels(&all)) [[unlikely]] return false;
  Dictionary<Id, bool, IdHash> seen(allocator_);
  // First what is here, then what could be downloaded.
  for (uint32_t round = 0; round < 2; ++round) {
    for (const SharedPointer<Channel>& c : all.view()) {
      for (uint32_t i = 1; i < c->nodes().size() && out->count() < kMostFound; ++i) {
        if (!node_wanted(*c, i) || !has_all_words(c->title(i), words) || seen.contains(c->node(i).content)) continue;
        Lesson lesson{c, i};
        if (is_here(lesson) != (round == 0)) continue;
        if (!seen.put(c->node(i).content, true) || !out->push_back(util::move(lesson))) [[unlikely]] return false;
      }
    }
  }
  return true;
}

bool CourseService::recent(List<Lesson>* out) const {
  struct Begun {
    Id content;
    uint64_t last;
  };
  out->clear();
  List<Begun> begun(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    const Learner* who = current();
    if (!who) return true;
    bool good = true;
    who->for_each([&](const Id& content, const Study& s) {
      if (s.complete || !s.last) return;
      uint64_t at = begun.count();
      while (at > 0 && begun[at - 1].last < s.last) --at;
      if (at < kMostRecent * 4) good = begun.insert(at, Begun{content, s.last}) && good;
    });
    if (!good) [[unlikely]] return false;
  }
  Channels all(allocator_);
  if (!channels(&all)) [[unlikely]] return false;
  Dictionary<Id, uint32_t, IdHash> wanted(allocator_);
  for (uint32_t i = 0; i < begun.count() && i < kMostRecent * 4; ++i)
    if (!wanted.put(begun[i].content, i)) [[unlikely]] return false;
  List<Lesson> found(allocator_);
  for (uint32_t i = 0; i < wanted.count(); ++i)
    if (!found.push_back(Lesson())) [[unlikely]] return false;
  for (const SharedPointer<Channel>& c : all.view()) {
    for (uint32_t i = 1; i < c->nodes().size(); ++i) {
      const uint32_t* at = can_show(c->node(i).kind) ? wanted.find(c->node(i).content) : nullptr;
      if (at && !found[*at].channel && is_here({c, i})) found[*at] = Lesson{c, i};
    }
  }
  for (Lesson& l : found)
    if (l.channel && out->count() < kMostRecent && !out->push_back(util::move(l))) [[unlikely]] return false;
  return true;
}

// ---- downloads --------------------------------------------------------------------------------------------------------------------------------------------

bool CourseService::post(UniquePointer<Job> job) {
  const uint32_t lane = lane_of(*job);
  const bool kept = job->kind == Job::Kind::Files || job->kind == Job::Kind::Index;
  {
    kernel::ScopedMutex guard(lock_);
    if (closing_ || jobs_.count() >= kMaxWaiting || !jobs_.push_back(util::move(job))) return false;
    if (lane == 0) paused_ = false;
  }
  if (kept) (void)save_queue();
  wake(lane);
  tell();
  return true;
}

void CourseService::wake(uint32_t lane) {
  {
    kernel::ScopedMutex guard(lock_);
    if (working_[lane] || closing_ || (jobs_.count() == 0 && !reading_)) return;
    working_[lane] = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(lane ? &CourseService::lists_main : &CourseService::fetcher_main, this, "education") : nullptr;
  if (thread) kernel::detach(thread);
  else work(lane);
}

void CourseService::work(uint32_t lane) {
  while (true) {
    UniquePointer<Job> job;
    bool read = false;
    {
      kernel::ScopedMutex guard(lock_);
      read = lane == 0 && reading_ && !closing_;
      if (read) {
        reading_ = false;
      } else {
        uint64_t next = 0;
        while (next < jobs_.count() && lane_of(*jobs_[next]) != lane) ++next;
        if (next < jobs_.count() && !closing_ && !(lane == 0 && paused_)) {
          job = util::move(jobs_[next]);
          (void)jobs_.remove_at(next);
          __atomic_store_n(&progress_[lane].cancel, false, __ATOMIC_RELAXED);
          __atomic_store_n(&progress_[lane].phase, Phase::Asking, __ATOMIC_RELAXED);
          __atomic_store_n(&progress_[lane].done, uint64_t{0}, __ATOMIC_RELAXED);
          __atomic_store_n(&progress_[lane].total, uint64_t{0}, __ATOMIC_RELAXED);
          if (job->kind == Job::Kind::Offers) status_.asking = true;
          else (void)status_.job.assign(job->kind == Job::Kind::Import ? last_part(job->title) : job->title.view());
          status_.result.clear(), status_.detail.clear(), status_.failed = false;
        } else {
          working_[lane] = false;
        }
      }
    }
    if (read) {
      read_channels();
      continue;
    }
    if (!job) break;
    bool over = true;
    Job* mine = job.get();
    const bool offers = job->kind == Job::Kind::Offers;
    if (!offers) {      // (so that others see what is being done; only this thread changes or frees it)
      kernel::ScopedMutex guard(lock_);
      busy_ = util::move(job);
    }
    tell();
    switch (mine->kind) {
      case Job::Kind::Files: over = do_files(*mine); break;
      case Job::Kind::Index: over = do_index(*mine); break;
      case Job::Kind::Import: over = do_import(*mine); break;
      case Job::Kind::Offers: do_offers(); break;
    }
    bool last = false;
    {
      kernel::ScopedMutex guard(lock_);
      if (offers) {
        status_.asking = false;
      } else {
        status_.job.clear();
        if (!over && !closing_) {      // (the network is gone: what follows would fail too)
          paused_ = true;
          (void)jobs_.insert(0, util::move(busy_));
        }
        if (!closing_) busy_.reset();
        last = lane == 0 && !closing_;
        for (const UniquePointer<Job>& j : jobs_.view()) last = last && j->kind == Job::Kind::Offers;
        ++status_.courses_serial;
      }
      __atomic_store_n(&progress_[lane].phase, Phase::Idle, __ATOMIC_RELAXED);
    }
    if (!offers) {
      if (last) (void)shared::remove_tree(*host_.files, allocator_, layout::kEducationDownloads);      // (parts of what nobody wants any more)
      (void)save_queue();
    }
    tell();
  }
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with `this`)
}

void CourseService::finished(StringView title, Result result, StringView detail, StringView good) {
  kernel::ScopedMutex guard(lock_);
  if (closing_) return;
  status_.failed = result != Result::Ok && result != Result::Cancelled;
  const StringView text = result == Result::Ok ? good : result == Result::Damaged ? StringView("What arrived is damaged. Try again.") : knowledge::result_text(result);
  (void)(status_.result.assign(title) && (title.empty() || status_.result.append(": ")) && status_.result.append(text) && status_.detail.assign(result == Result::Ok ? StringView() : detail));
}

bool CourseService::do_files(Job& job) {
  const SharedPointer<Channel> channel = this->channel(job.channel);
  if (!channel) return true;      // (deleted meanwhile)
  Files files(allocator_), missing(allocator_);
  for (const Id& id : job.nodes.view()) {
    const uint32_t at = channel->find(id);
    if (at != kNoNode && !collect(*channel, at, channel->node(at).end, small_videos(), &files)) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
  }
  for (const ContentFile& f : files.list.view())
    if (!store_.has(f.md5) && !missing.add(f)) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
  Reporter report(&progress_[0], host_.clock);
  if (const Result room = store_.room_for(missing.bytes); room != Result::Ok) return finished(job.title, room, {}, {}), true;
  report.phase(Phase::Downloading, 0, missing.bytes);
  CourseDownload download(store_, *host_.network);
  uint64_t before = 0, since = 0;
  uint32_t bad = 0, good = 0;
  for (const ContentFile& f : missing.list.view()) {
    const Result r = download.fetch_file(f, before, report);
    if (r == Result::NotThere || r == Result::Damaged) {      // (one that is wrong does not stop the others)
      ++bad;
    } else if (r != Result::Ok) {
      finished(job.title, r, download.detail(), {});
      kernel::ScopedMutex guard(lock_);
      return r != Result::NoConnection && r != Result::ServerError && !closing_;
    } else {
      ++good;
    }
    before += f.bytes;
    since += f.bytes;
    report.advance(before);
    constexpr uint64_t kTellBytes = 32u << 20;
    if (since >= kTellBytes) since = 0, courses_changed();      // (more can be opened by now)
  }
  if (!bad) return finished(job.title, Result::Ok, {}, "Ready to use without a network."), true;
  String text(allocator_);
  (void)(text.append_uint(bad) && text.append(" of ") && text.append_uint(bad + good) && text.append(" files are missing on the server or arrived damaged"));
  return finished(job.title, good ? Result::Damaged : Result::NotThere, text, {}), true;
}

bool CourseService::do_index(Job& job) {
  allocators::IAllocator& a = allocator_;
  String fresh(a), path(a);
  if (!fresh.assign(layout::kEducationDownloads) || !fresh.push_back('/') || !append_id(job.channel, &fresh) || !fresh.append(".sqlite3") || !CourseStore::index_path(job.channel, &path)) [[unlikely]]
    return finished(job.title, Result::OutOfMemory, {}, {}), true;
  Reporter report(&progress_[0], host_.clock);
  CourseDownload download(store_, *host_.network);
  const Result r = download.fetch_index(job.channel, registry_, fresh, report);
  if (r != Result::Ok) {
    finished(job.title, r, download.detail(), {});
    kernel::ScopedMutex guard(lock_);
    return r != Result::NoConnection && !closing_;
  }
  // What was here of the version before: it is fetched again where the new one has other files.
  const SharedPointer<Channel> old = channel(job.channel);
  SharedPointer<Channel> now;
  UniquePointer<Job> next = UniquePointer<Job>::make(a, a);
  if (!next || Channel::open(a, registry_, *host_.files, fresh, &now) != Channel::Result::Ok) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
  next->channel = job.channel;
  List<CourseStore::Named> gone(a);
  if (old) {
    Dictionary<Id, bool, IdHash> needed(a);
    for (const ContentFile& f : now->files())
      if (!needed.put(f.md5, true)) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
    Channels all(a);
    if (!channels(&all)) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
    for (const SharedPointer<Channel>& c : all.view()) {
      if (c->id() == job.channel) continue;
      for (const ContentFile& f : c->files())
        if (!needed.put(f.md5, true)) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
    }
    for (const ContentFile& f : old->files())
      if (!needed.contains(f.md5) && store_.has(f.md5) && !gone.push_back({f.md5, f.type})) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
    for (uint32_t i = 0; i < old->nodes().size(); ++i) {
      if (!node_wanted(*old, i) || !is_here({old, i})) continue;
      const uint32_t at = now->find(old->node(i).id);
      if (at != kNoNode && !is_here({now, at}) && !next->nodes.push_back(old->node(i).id)) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
    }
  }
  if (!shared::make_folders(*host_.files, layout::kEducationDatabases)) return finished(job.title, Result::FileError, {}, {}), true;
  (void)host_.files->remove(path);
  if (const Status s = host_.files->rename(fresh, path); s != Status::Ok) [[unlikely]] return finished(job.title, knowledge::file_result(s), {}, {}), true;
  const bool more = next->nodes.count() != 0 && next->title.assign(now->name());
  if (!put_channel(now)) [[unlikely]] return finished(job.title, Result::OutOfMemory, {}, {}), true;
  (void)store_.remove(gone.view());      // (what is open stays until the folders are looked through again)
  finished(job.title, Result::Ok, {}, old ? StringView("The newer version is here.") : StringView("The table of contents is here. Choose what to download."));
  if (more) (void)post(util::move(next));
  return true;
}

bool CourseService::do_import(Job& job) {
  allocators::IAllocator& a = allocator_;
  const StringView title = last_part(job.title);
  const auto failed = [&](Result r, StringView detail) { return finished(title, r, detail, {}), true; };
  // The folder Kolibri keeps its things in, or one around it.
  String root(a), path(a);
  bool found = false;
  constexpr StringView kPlaces[] = {"/content", "/KOLIBRI_DATA/content", "", "/.kolibri/content"};
  for (const StringView inside : kPlaces) {
    filesystem::DirectoryEntry entry;
    if (!root.assign(job.title) || !root.append(inside) || !path.assign(root) || !path.append("/databases")) [[unlikely]] return failed(Result::OutOfMemory, {});
    found = host_.files->stat(path, &entry) == Status::Ok && entry.type == filesystem::NodeType::Directory;
    if (found) break;
  }
  if (!found) return failed(Result::NotThere, "there is no folder called content/databases in it");
  List<Id> ids(a);
  {
    UniquePointer<filesystem::IDirectory> folder;
    if (host_.files->open_directory(path, &folder) != Status::Ok) return failed(Result::FileError, {});
    filesystem::DirectoryEntry entry;
    constexpr StringView kEnding = ".sqlite3";
    while (folder->next(&entry) == Status::Ok) {
      Id id;
      const StringView name = entry.name.view();
      if (name.ends_with(kEnding) && parse_id(name.without_suffix(kEnding.size()), &id) && !ids.push_back(id)) [[unlikely]] return failed(Result::OutOfMemory, {});
    }
  }
  Reporter report(&progress_[0], host_.clock);
  report.phase(Phase::Checking, 0, 0);
  Files files(a);
  String name(a);
  const auto source_of = [&](const ContentFile& f) {
    name.clear();
    return append_id(f.md5, &name) && path.assign(root) && path.append("/storage/") && path.push_back(name[0]) && path.push_back('/') && path.push_back(name[1]) && path.push_back('/') && path.append(name) && path.push_back('.') &&
           path.append(file_ending(f.type));
  };
  uint32_t bad = 0, added = 0;
  for (const Id& id : ids.view()) {
    SharedPointer<Channel> theirs;
    if (report.cancelled()) return failed(Result::Cancelled, {});
    if (!path.assign(root) || !path.append("/databases/") || !append_id(id, &path) || !path.append(".sqlite3")) [[unlikely]] return failed(Result::OutOfMemory, {});
    if (Channel::open(a, registry_, *host_.files, path, &theirs) != Channel::Result::Ok || !(theirs->id() == id)) {
      ++bad;
      continue;
    }
    for (const ContentFile& f : theirs->files()) {
      filesystem::DirectoryEntry entry;
      if (store_.has(f.md5) || files.known.contains(f.md5)) continue;
      if (!source_of(f)) [[unlikely]] return failed(Result::OutOfMemory, {});
      if (host_.files->stat(path, &entry) == Status::Ok && entry.size == f.bytes && !files.add(f)) [[unlikely]] return failed(Result::OutOfMemory, {});
    }
    const SharedPointer<Channel> ours = channel(id);
    if (ours && ours->version() >= theirs->version()) {
      ++added;
      continue;
    }
    // Its table of contents: read whole by now, so the copy is made from the file again and looked at once more.
    String to(a), fresh(a);
    UniquePointer<filesystem::IFile> from;
    ByteBuffer buffer(a);
    constexpr uint64_t kPiece = 1u << 20;
    if (!path.assign(root) || !path.append("/databases/") || !append_id(id, &path) || !path.append(".sqlite3") || !CourseStore::index_path(id, &to) || !fresh.assign(to) || !fresh.append(".new") ||
        !buffer.append_unwritten(kPiece)) [[unlikely]] return failed(Result::OutOfMemory, {});
    if (!shared::make_folders(*host_.files, layout::kEducationDatabases) || host_.files->open_file(path, filesystem::OpenMode::Read, &from) != Status::Ok) return failed(Result::FileError, {});
    if (const Result room = store_.room_for(from->size()); room != Result::Ok) return failed(room, {});
    Status s = Status::Ok;
    {
      maps::FileAppender out(a);
      s = out.open(*host_.files, fresh, 0);
      for (uint64_t at = 0; at < from->size() && s == Status::Ok;) {
        uint64_t got = 0;
        const ByteView piece = buffer.writable_view().at_most(from->size() - at);
        s = from->read(at, piece, &got);
        if (s == Status::Ok && got != piece.size()) return failed(Result::FileError, {});
        if (s == Status::Ok) s = out.append(piece);
        at += got;
      }
      if (s == Status::Ok) s = out.flush();
    }
    SharedPointer<Channel> copy;
    if (s != Status::Ok) [[unlikely]] return (void)host_.files->remove(fresh), failed(knowledge::file_result(s), {});
    if (Channel::open(a, registry_, *host_.files, fresh, &copy) != Channel::Result::Ok) return (void)host_.files->remove(fresh), failed(Result::Damaged, {});
    (void)host_.files->remove(to);
    if (s = host_.files->rename(fresh, to); s != Status::Ok) [[unlikely]] return failed(knowledge::file_result(s), {});
    if (!put_channel(util::move(copy))) [[unlikely]] return failed(Result::OutOfMemory, {});
    ++added;
  }
  if (!added) return failed(bad ? Result::Damaged : Result::NotThere, "there is no channel in it that can be read");
  if (const Result room = store_.room_for(files.bytes); room != Result::Ok) return failed(room, {});
  report.phase(Phase::Copying, 0, files.bytes);
  uint64_t before = 0;
  for (const ContentFile& f : files.list.view()) {
    if (!source_of(f)) [[unlikely]] return failed(Result::OutOfMemory, {});
    const Result r = copy_file(store_, path, f, before, report);
    if (r == Result::Damaged || r == Result::NotThere) ++bad;
    else if (r != Result::Ok) return failed(r, {});
    before += f.bytes;
    report.advance(before);
  }
  if (!bad) return finished(title, Result::Ok, {}, "Ready to use without a network."), true;
  String text(a);
  (void)(text.append_uint(bad) && text.append(" files were damaged and left out"));
  return failed(Result::Damaged, text);
}

void CourseService::do_offers() {
  const uint32_t lane = host_.lists != nullptr;
  Reporter report(&progress_[lane], host_.clock);
  CourseDownload download(store_, host_.lists ? *host_.lists : *host_.network, 1);
  String body(allocator_), kept(allocator_);
  ChannelOffers offers(allocator_);
  Result r = download.fetch(kChannelListUrl, kMaxChannelListBytes, report, &body);
  if (r == Result::Ok && !parse_channels(allocator_, body, &offers)) r = Result::ServerError;
  if (r != Result::Ok) return finished("The list of channels", r, download.detail(), {});
  if (write_channels(allocator_, offers.view(), &kept)) (void)save_text(*host_.files, allocator_, layout::kEducationChannels, kept);
  kernel::ScopedMutex guard(lock_);
  offers_.clear();
  for (UniquePointer<ChannelOffer>& o : offers) (void)offers_.push_back(util::move(o));
  ++status_.offers_serial;
}

bool CourseService::refresh_offers() {
  {
    kernel::ScopedMutex guard(lock_);
    if (!host_.network || status_.asking) return false;
    for (const UniquePointer<Job>& j : jobs_.view())
      if (j->kind == Job::Kind::Offers) return false;
  }
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job) [[unlikely]] return false;
  job->kind = Job::Kind::Offers;
  return post(util::move(job));
}

bool CourseService::add_channel(const Id& id, StringView name) {
  if (!host_.network || is_waiting(id)) return false;
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || !job->title.assign(name)) [[unlikely]] return false;
  job->kind = Job::Kind::Index;
  job->channel = id;
  return post(util::move(job));
}

bool CourseService::download(const Channel& channel, uint32_t node) {
  const Node& n = channel.node(node);
  if (!host_.network || is_waiting(channel.id(), n.id) || amount(channel, node).missing == 0) return false;
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || !job->title.assign(channel.title(node)) || !job->nodes.push_back(n.id)) [[unlikely]] return false;
  job->channel = channel.id();
  return post(util::move(job));
}

bool CourseService::import_folder(StringView path) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  while (path.size() > 1 && path.ends_with('/')) path = path.without_suffix(1);
  // (not its own folder into itself)
  if (!job || path.empty() || path.starts_with(layout::kEducationFolder) || !job->title.assign(path)) return false;
  job->kind = Job::Kind::Import;
  return post(util::move(job));
}

bool CourseService::resume() {
  {
    kernel::ScopedMutex guard(lock_);
    if (!paused_ || !host_.network) return false;
    paused_ = false;
  }
  wake(0);
  tell();
  return true;
}

void CourseService::cancel() {
  bool busy = false;
  {
    kernel::ScopedMutex guard(lock_);
    busy = static_cast<bool>(busy_);
    if (busy) progress_[0].request_cancel();
  }
  if (!busy) cancel_all();      // (what was left from before)
}

void CourseService::cancel_all() {
  {
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = jobs_.count(); i-- > 0;)
      if (jobs_[i]->kind != Job::Kind::Offers) (void)jobs_.remove_at(i);
    if (busy_) progress_[0].request_cancel();
    else (void)shared::remove_tree(*host_.files, allocator_, layout::kEducationDownloads);
  }
  (void)save_queue();
  tell();
}

bool CourseService::remove_files(const Channel& channel, uint32_t first, uint32_t end) {
  Channels all(allocator_);
  Dictionary<Id, bool, IdHash> needed(allocator_);
  List<CourseStore::Named> gone(allocator_);
  if (!channels(&all)) [[unlikely]] return false;
  for (const SharedPointer<Channel>& c : all.view()) {
    const bool same = c->id() == channel.id();
    for (uint32_t i = 0; i < c->nodes().size(); ++i) {
      if (same && i >= first && i < end) continue;
      for (const ContentFile& f : c->files(c->node(i)))
        if (store_.has(f.md5) && !needed.put(f.md5, true)) [[unlikely]] return false;
    }
  }
  for (uint32_t i = first; i < end; ++i)
    for (const ContentFile& f : channel.files(channel.node(i)))
      if (store_.has(f.md5) && !needed.contains(f.md5) && !gone.push_back({f.md5, f.type})) [[unlikely]] return false;
  return store_.remove(gone.view());
}

bool CourseService::remove(const Channel& channel, uint32_t node) {
  if (is_waiting(channel.id())) return false;
  const bool good = remove_files(channel, node, channel.node(node).end);
  courses_changed();
  return good;
}

bool CourseService::remove_channel(const Id& id) {
  const SharedPointer<Channel> c = channel(id);
  if (!c || is_waiting(id)) return false;
  bool good = remove_files(*c, 0, c->node(0).end);
  if (!store_.remove_index(id)) return false;
  {
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = channels_.count(); i-- > 0;)
      if (channels_[i]->id() == id) (void)channels_.remove_at(i);
  }
  courses_changed();
  return good;
}

bool CourseService::save_queue() const {
  kernel::ScopedMutex one(save_lock_);
  String text(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    ai::Value list = ai::Value::array(allocator_);
    const auto add = [&](const Job& j) {
      if (j.kind != Job::Kind::Files && j.kind != Job::Kind::Index) return true;
      ai::Value v = ai::Value::object(allocator_), nodes = ai::Value::array(allocator_);
      String digits(allocator_);
      for (const Id& id : j.nodes.view()) {
        digits.clear();
        if (!append_id(id, &digits) || !nodes.push(ai::Value::text(allocator_, digits))) [[unlikely]] return false;
      }
      digits.clear();
      return append_id(j.channel, &digits) && v.set_text("channel", digits) && v.set_text("title", j.title) && v.set("nodes", nodes) && list.push(v);
    };
    // (what the end of the program broke off goes on next time, what the user cancelled does not)
    if (busy_ && (closing_ || !progress_[0].cancelled()) && !add(*busy_)) [[unlikely]] return false;
    for (const UniquePointer<Job>& j : jobs_.view())
      if (!add(*j)) [[unlikely]] return false;
    if (!ai::write_json(list, ai::JsonStyle{}, &text)) [[unlikely]] return false;
  }
  return save_text(*host_.files, allocator_, layout::kEducationQueue, text);
}

void CourseService::load_queue() {
  String text(allocator_);
  if (!load_text(*host_.files, allocator_, layout::kEducationQueue, kMaxSettingsBytes, &text)) return;
  const ai::Value list = ai::parse_json(allocator_, text);
  kernel::ScopedMutex guard(lock_);
  for (uint64_t i = 0; i < list.size() && jobs_.count() < kMaxWaiting; ++i) {
    const ai::Value &v = list.at(i), &nodes = v.get("nodes");
    UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
    if (!job || !parse_id(v.get("channel").as_text(), &job->channel) || !job->title.assign(v.get("title").as_text())) continue;
    for (uint64_t n = 0; n < nodes.size(); ++n) {
      Id id;
      if (parse_id(nodes.at(n).as_text(), &id)) (void)job->nodes.push_back(id);
    }
    job->kind = job->nodes.empty() ? Job::Kind::Index : Job::Kind::Files;
    (void)jobs_.push_back(util::move(job));
  }
  paused_ = jobs_.count() != 0;      // (the user says when to go on: the network may be slow or cost money)
}

// ---- learners ---------------------------------------------------------------------------------------------------------------------------------------------

Learner* CourseService::learner_of(const Id& id) const {
  for (const UniquePointer<Learner>& l : learners_.view())
    if (l->id() == id) return l.get();
  return nullptr;
}
Learner* CourseService::current() const { return learner_of(learner_); }

Id CourseService::fresh_id() {
  // Only different from the others on this computer: nobody else sees it.
  while (true) {
    dice_ += host_.clock.now() + (host_.today ? host_.today(host_.context) : 0) + 1;
    const Id id{mix_hash(dice_), mix_hash(~dice_)};
    if (!id.empty() && !learner_of(id) && !classroom_.find(id) && !classroom_.plan(id, nullptr)) return id;
  }
}

bool CourseService::save_learner(const Id& id) const {
  kernel::ScopedMutex one(save_lock_);
  String text(allocator_), path(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    const Learner* who = learner_of(id);
    if (!who) return true;
    if (!who->write(&text)) [[unlikely]] return false;
  }
  return Learner::path_of(id, &path) && save_text(*host_.files, allocator_, path, text);
}

bool CourseService::learners(LearnerList* out) const {
  out->clear();
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<Learner>& l : learners_.view()) {
    UniquePointer<LearnerInfo> i = UniquePointer<LearnerInfo>::make(allocator_, allocator_);
    if (!i || !i->name.assign(l->name())) [[unlikely]] return false;
    i->id = l->id();
    l->for_each([&](const Id&, const Study& s) {
      i->done += s.complete, i->begun += !s.complete, i->seconds += s.seconds;
      i->last = s.last > i->last ? s.last : i->last;
    });
    uint64_t at = out->count();
    while (at > 0 && comes_before(i->name, (*out)[at - 1]->name)) --at;
    if (!out->insert(at, util::move(i))) [[unlikely]] return false;
  }
  return true;
}

Id CourseService::learner() const {
  kernel::ScopedMutex guard(lock_);
  return learner_;
}

bool CourseService::choose_learner(const Id& id) {
  {
    kernel::ScopedMutex guard(lock_);
    if (!learner_of(id)) return false;
    learner_ = id;
    ++status_.learners_serial;
  }
  (void)save_settings();
  tell();
  return true;
}

bool CourseService::add_learner(StringView name, Id* id) {
  {
    kernel::ScopedMutex guard(lock_);
    if (learners_.count() >= kMaxLearners) return false;
    *id = fresh_id();
    UniquePointer<Learner> one = UniquePointer<Learner>::make(allocator_, allocator_, *id);
    if (!one || !one->rename(name) || !learners_.push_back(util::move(one))) return false;
  }
  const bool saved = save_learner(*id);
  return choose_learner(*id) && saved;
}

bool CourseService::rename_learner(const Id& id, StringView name) {
  {
    kernel::ScopedMutex guard(lock_);
    Learner* who = learner_of(id);
    if (!who || !who->rename(name)) return false;
    ++status_.learners_serial;
  }
  const bool saved = save_learner(id);
  tell();
  return saved;
}

bool CourseService::remove_learner(const Id& id) {
  {
    kernel::ScopedMutex one(save_lock_);
    String path(allocator_);
    {
      kernel::ScopedMutex guard(lock_);
      if (learners_.count() < 2 || !learner_of(id)) return false;
    }
    if (!Learner::path_of(id, &path)) [[unlikely]] return false;
    if (const Status s = host_.files->remove(path); s != Status::Ok && s != Status::NotFound) [[unlikely]] return false;
    if (path.append(".new")) (void)host_.files->remove(path);
    kernel::ScopedMutex guard(lock_);
    for (uint64_t i = learners_.count(); i-- > 0;)
      if (learners_[i]->id() == id) (void)learners_.remove_at(i);
    if (learner_ == id) learner_ = learners_[0]->id();
    ++status_.learners_serial;
    for (UniquePointer<SchoolClass>& c : classroom_.classes())
      for (uint64_t i = c->members.count(); i-- > 0;)
        if (c->members[i] == id) (void)c->members.remove_at(i);
  }
  (void)save_settings();
  (void)save_classes();
  return true;
}

Study CourseService::study(const Lesson& lesson) const {
  kernel::ScopedMutex guard(lock_);
  const Learner* who = current();
  const Study* s = who ? who->find(lesson.node().content) : nullptr;
  return s ? *s : Study();
}

bool CourseService::change_study(const Lesson& lesson, void (*change)(Study&, const Lesson&, const Report&), const Report& report, Study* now) {
  Id who;
  {
    kernel::ScopedMutex guard(lock_);
    Learner* learner = current();
    Study* s = learner ? learner->study(lesson.node().content) : nullptr;
    if (!s) return false;
    change(*s, lesson, report);
    s->last = host_.today ? host_.today(host_.context) : 0;
    *now = *s;
    who = learner_;
    ++status_.learners_serial;
  }
  const bool saved = save_learner(who);
  tell();
  return saved;
}

bool CourseService::report(const Lesson& lesson, const Report& report, Study* now) {
  return change_study(lesson, [](Study& s, const Lesson& l, const Report& r) {
    const Node& n = l.node();
    if (r.what == Report::What::Finished) return s.finish();
    if (r.what == Report::What::Answered || r.what == Report::What::Used) {
      if (r.what == Report::What::Answered) s.answer(r.right, n.mastery);
      else s.used(r.seconds);
      return;
    }
    s.place = r.place;
    if (r.what == Report::What::Played) s.played(r.seconds, n.seconds ? n.seconds : r.length);
    else s.read(r.seen, r.length);
  }, report, now);
}

bool CourseService::finish(const Lesson& lesson) {
  Study now;
  return change_study(lesson, [](Study& s, const Lesson&, const Report&) { s.finish(); }, Report(), &now);
}

bool CourseService::forget(const Lesson& lesson) {
  Id who;
  {
    kernel::ScopedMutex guard(lock_);
    Learner* learner = current();
    if (!learner) return false;
    learner->forget(lesson.node().content);
    who = learner_;
    ++status_.learners_serial;
  }
  const bool saved = save_learner(who);
  tell();
  return saved;
}

// ---- settings ---------------------------------------------------------------------------------------------------------------------------------------------

bool CourseService::save_settings() const {
  kernel::ScopedMutex one(save_lock_);
  String text(allocator_), digits(allocator_);
  {
    kernel::ScopedMutex guard(lock_);
    ai::Value v = ai::Value::object(allocator_);
    if (!append_id(learner_, &digits) || !v.set_text("learner", digits) || !v.set("smallVideos", ai::Value::boolean(small_videos_)) || !v.set("teaching", ai::Value::boolean(teaching_)) ||
        !v.set("zoom", ai::Value::integer(zoom_)) || !ai::write_json(v, ai::JsonStyle{}, &text)) [[unlikely]] return false;
  }
  return save_text(*host_.files, allocator_, layout::kEducationSettings, text);
}

void CourseService::load_settings() {
  String text(allocator_);
  if (!load_text(*host_.files, allocator_, layout::kEducationSettings, kMaxSettingsBytes, &text)) return;
  const ai::Value v = ai::parse_json(allocator_, text);
  kernel::ScopedMutex guard(lock_);
  (void)parse_id(v.get("learner").as_text(), &learner_);
  small_videos_ = v.get("smallVideos").as_bool();
  teaching_ = v.get("teaching").as_bool();
  const int64_t zoom = v.get("zoom").as_int(100);
  zoom_ = zoom >= 25 && zoom <= 500 ? static_cast<uint32_t>(zoom) : 100;
}

bool CourseService::small_videos() const {
  kernel::ScopedMutex guard(lock_);
  return small_videos_;
}
bool CourseService::teaching() const {
  kernel::ScopedMutex guard(lock_);
  return teaching_;
}
uint32_t CourseService::zoom() const {
  kernel::ScopedMutex guard(lock_);
  return zoom_;
}
void CourseService::set_small_videos(bool on) {
  {
    kernel::ScopedMutex guard(lock_);
    small_videos_ = on;
  }
  (void)save_settings();
  courses_changed();
}
void CourseService::set_teaching(bool on) {
  {
    kernel::ScopedMutex guard(lock_);
    teaching_ = on;
  }
  (void)save_settings();
  courses_changed();
}
void CourseService::set_zoom(uint32_t percent) {
  {
    kernel::ScopedMutex guard(lock_);
    zoom_ = percent;
  }
  (void)save_settings();
}

}  // namespace education
