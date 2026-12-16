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

#include "Maps/MapService.hpp"
#include "Ai/Value.hpp"
#include "Desktop/AppMan/InstallFiles.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Kernel/Thread.hpp"
#include "Maps/MapDownload.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace shared = desktop::appman;
namespace layout = filesystem::layout;

namespace {

constexpr uint64_t kMaxCatalogBytes = 4u << 20, kMaxSettingsBytes = 16u << 10;
constexpr GeoBounds kWorld = {-180, -85, 180, 85};
constexpr uint32_t kRemoveTries = 100, kRemovePauseMs = 100;

bool same_area(const GeoBounds& a, const GeoBounds& b) { return a.west == b.west && a.south == b.south && a.east == b.east && a.north == b.north; }

}  // namespace

MapService::MapService(allocators::IAllocator& a, const MapHost& host)
    : allocator_(a), host_(host), store_(a, *host.files, host.clock), status_(a), records_(a), offers_(a), open_(a), found_(a), jobs_(a), removals_(a), wanted_(a) {
  progress_.changed = &MapService::on_progress;
  progress_.context = this;
}

MapService::~MapService() {
  {
    kernel::ScopedMutex guard(lock_);
    closing_ = true;
    jobs_.clear();
    removals_.clear();
    search_wanted_ = false;
  }
  progress_.request_cancel();
  __atomic_store_n(&stop_search_, true, __ATOMIC_RELAXED);
  __atomic_store_n(&stop_index_, true, __ATOMIC_RELAXED);
  while (__atomic_load_n(&threads_, __ATOMIC_ACQUIRE) != 0) kernel::sleep_us(1000);
}

void MapService::start() {
  MapOffers offers(allocator_);
  String text(allocator_);
  const bool published = shared::read_text_file(*host_.files, allocator_, layout::kMapsCatalog, kMaxCatalogBytes, &text) && parse_catalog(allocator_, text, &offers);
  if (!published && !built_in_catalog(allocator_, &offers)) [[unlikely]] offers.clear();
  {
    kernel::ScopedMutex guard(lock_);
    for (UniquePointer<MapOffer>& o : offers.view()) (void)offers_.push_back(util::move(o));
    ++status_.offers_serial;
  }
  reload();
}

void MapService::reload() {
  kernel::ScopedMutex one(reload_lock_);
  MapRecords records(allocator_);
  List<UniquePointer<OpenMap>> open(allocator_);
  if (!store_.list(&records)) [[unlikely]] return;
  for (const UniquePointer<MapRecord>& r : records.view()) {
    if (!r->finished) continue;
    UniquePointer<OpenMap> map = UniquePointer<OpenMap>::make(allocator_, allocator_);
    if (!map || !map->file.assign(r->file)) [[unlikely]] return;
    {
      kernel::ScopedMutex guard(lock_);
      for (const UniquePointer<OpenMap>& known : open_.view())
        if (known->file == r->file.view()) map->archive = known->archive, map->places = known->places;
    }
    if (!map->archive && store_.open(r->file, &map->archive) != ArchiveResult::Ok) {
      r->finished = false, r->bytes = 0;      // (shown as one that is no use: it can be deleted)
      continue;
    }
    if (!open.push_back(util::move(map))) [[unlikely]] return;
  }
  kernel::ScopedMutex guard(lock_);
  records_.clear(), open_.clear();
  for (UniquePointer<MapRecord>& r : records.view()) (void)records_.push_back(util::move(r));
  for (UniquePointer<OpenMap>& m : open.view()) (void)open_.push_back(util::move(m));
  ++status_.maps_serial;
}

// ---- what the window sees -----------------------------------------------------------------------------------------------------------------------------

bool MapService::status(MapStatus* out) const {
  kernel::ScopedMutex guard(lock_);
  const MapStatus& s = status_;
  out->phase = progress_.current_phase(), out->done = progress_.bytes_done(), out->total = progress_.bytes_total(), out->speed = progress_.speed();
  out->waiting = static_cast<uint32_t>(jobs_.count());
  out->failed = s.failed, out->searching = s.searching, out->measuring = s.measuring;
  out->maps_serial = s.maps_serial, out->offers_serial = s.offers_serial, out->found_serial = s.found_serial, out->sizes_serial = s.sizes_serial;
  return out->job.assign(s.job) && out->job_file.assign(s.job_file) && out->result.assign(s.result) && out->detail.assign(s.detail);
}

AreaSizes MapService::sizes() const {
  kernel::ScopedMutex guard(lock_);
  return sizes_;
}

bool MapService::open_maps(List<SharedPointer<MapArchive>>* out) const {
  kernel::ScopedMutex guard(lock_);
  out->clear();
  for (const UniquePointer<OpenMap>& m : open_.view())
    if (!out->push_back(m->archive)) [[unlikely]] return false;
  return true;
}

bool MapService::area_of(StringView file, GeoBounds* out) const {
  kernel::ScopedMutex guard(lock_);
  for (const UniquePointer<OpenMap>& m : open_.view()) {
    if (!(m->file == file)) continue;
    *out = m->archive->header().bounds;
    return true;
  }
  return false;
}

void MapService::on_progress(void* self, const MapProgress&) { static_cast<MapService*>(self)->tell(); }

bool MapService::load_view(MapCamera* camera) const {
  String text(allocator_);
  if (!shared::read_text_file(*host_.files, allocator_, layout::kMapsSettings, kMaxSettingsBytes, &text)) return false;
  const ai::Value v = ai::parse_json(allocator_, text);
  const double longitude = v.get("longitude").as_number(1000), latitude = v.get("latitude").as_number(1000);
  const int64_t step = v.get("zoom_step").as_int(-1);
  if (!(longitude >= -180 && longitude <= 180 && latitude >= -90 && latitude <= 90) || step < 0 || step > MapCamera::kMaxStep) return false;
  camera->center = to_world({longitude, latitude});
  camera->step = static_cast<int32_t>(step);
  return true;
}

bool MapService::save_view(const MapCamera& camera) {
  const GeoPoint p = to_geo(camera.center);
  ai::Value v = ai::Value::object(allocator_);
  String text(allocator_);
  return v.set("longitude", ai::Value::number(p.longitude)) && v.set("latitude", ai::Value::number(p.latitude)) && v.set("zoom_step", ai::Value::integer(camera.step)) && ai::write_json(v, ai::JsonStyle{2, false}, &text) &&
         shared::make_folders(*host_.files, layout::kMapsFolder) && shared::write_text_file(*host_.files, layout::kMapsSettings, text);
}

// ---- the commands -------------------------------------------------------------------------------------------------------------------------------------

bool MapService::post(UniquePointer<Job> job) {
  if (!job) [[unlikely]] return false;
  if (job->kind != Job::Kind::Import && !host_.network) return false;
  {
    kernel::ScopedMutex guard(lock_);
    if (closing_ || jobs_.count() >= kMaxWaiting) return false;
    if (job->kind == Job::Kind::Measure) {
      // (only the last question is of interest)
      for (uint64_t i = jobs_.count(); i-- > 0;)
        if (jobs_[i]->kind == Job::Kind::Measure) (void)jobs_.remove_at(i);
      status_.measuring = true;
    }
    if (job->kind == Job::Kind::Map) {
      if (status_.job_file == job->record.file.view()) return false;
      for (const UniquePointer<Job>& j : jobs_.view())
        if (j->kind == Job::Kind::Map && j->record.file == job->record.file.view()) return false;
    }
    // What takes a moment goes before what takes an hour.
    const bool quick = job->kind == Job::Kind::Measure || job->kind == Job::Kind::Offers;
    if (!(quick ? jobs_.insert(0, util::move(job)) : jobs_.push_back(util::move(job)))) [[unlikely]] return false;
  }
  tell();
  wake_fetcher();
  return true;
}

bool MapService::download_offer(StringView id) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job) [[unlikely]] return false;
  MapRecord& r = job->record;
  bool good = false;
  {
    kernel::ScopedMutex guard(lock_);
    for (const UniquePointer<MapOffer>& o : offers_.view())
      if (o->id == id) good = r.file.assign(o->id) && r.file.push_back('_') && r.file.append(o->version) && r.title.assign(o->title) && r.offer.assign(o->id) && r.version.assign(o->version) && r.url.assign(o->url);
    for (const UniquePointer<MapRecord>& known : records_.view()) {
      if (!(known->file == r.file.view())) continue;
      good = good && !known->finished;
      (void)r.digest.assign(known->digest);      // (so that what is here of it is used)
    }
  }
  r.origin = MapOrigin::Region;
  return good && plain_name(r.file) && post(util::move(job));
}

bool MapService::download_world() {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || !job->record.file.assign("world") || !job->record.title.assign("World overview")) [[unlikely]] return false;
  if (store_.size_of("world", ".part")) return resume("world");
  if (store_.size_of("world", ".pmtiles")) return false;
  job->record.origin = MapOrigin::World, job->record.area = kWorld, job->record.max_zoom = kWorldZoom;
  return post(util::move(job));
}

bool MapService::download_area(StringView title, const GeoBounds& area, uint32_t max_zoom) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || title.trimmed().empty() || title.size() > 200 || max_zoom > kMostDetail) return false;
  MapRecord& r = job->record;
  r.origin = MapOrigin::Area, r.area = area, r.max_zoom = max_zoom;
  if (!r.title.assign(title.trimmed())) [[unlikely]] return false;
  for (uint32_t n = 1;; ++n) {      // a name that is free
    if (!r.file.assign("area-") || !r.file.append_uint(n)) [[unlikely]] return false;
    bool taken = store_.size_of(r.file, ".json") || store_.size_of(r.file, ".pmtiles");
    kernel::ScopedMutex guard(lock_);
    taken = taken || status_.job_file == r.file.view();
    for (const UniquePointer<Job>& j : jobs_.view()) taken = taken || j->record.file == r.file.view();
    if (!taken) break;
  }
  return post(util::move(job));
}

bool MapService::resume(StringView file) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job) [[unlikely]] return false;
  bool good = false;
  {
    kernel::ScopedMutex guard(lock_);
    for (const UniquePointer<MapRecord>& r : records_.view())
      if (r->file == file) good = !r->finished && r->origin != MapOrigin::File && copy_record(*r, &job->record);
  }
  return good && post(util::move(job));
}

bool MapService::import_file(StringView path) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (!job || !job->path.assign(path)) [[unlikely]] return false;
  job->kind = Job::Kind::Import;
  return post(util::move(job));
}

bool MapService::refresh_offers() {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (job) job->kind = Job::Kind::Offers;
  return post(util::move(job));
}

bool MapService::measure(const GeoBounds& area) {
  UniquePointer<Job> job = UniquePointer<Job>::make(allocator_, allocator_);
  if (job) job->kind = Job::Kind::Measure, job->record.area = area;
  return post(util::move(job));
}

void MapService::cancel() { progress_.request_cancel(); }

void MapService::cancel_all() {
  {
    kernel::ScopedMutex guard(lock_);
    jobs_.clear();
    status_.measuring = false;
  }
  progress_.request_cancel();
  tell();
}

bool MapService::remove(StringView file) {
  bool running = false;
  {
    kernel::ScopedMutex guard(lock_);
    String name(allocator_);
    if (closing_ || !name.assign(file)) [[unlikely]] return false;
    running = status_.job_file == file;
    for (uint64_t i = jobs_.count(); i-- > 0;)
      if (jobs_[i]->record.file == file) (void)jobs_.remove_at(i);
    // Nobody is to open it again, and those who have it are told to let it go.
    for (uint64_t i = open_.count(); i-- > 0;)
      if (open_[i]->file == file) (void)open_.remove_at(i);
    for (uint64_t i = records_.count(); i-- > 0;)
      if (records_[i]->file == file) (void)records_.remove_at(i);
    ++status_.maps_serial;
    if (!removals_.push_back(util::move(name))) [[unlikely]] return false;
    __atomic_store_n(&stop_index_, true, __ATOMIC_RELAXED);
  }
  if (running) progress_.request_cancel();
  tell();
  wake_finder();
  return true;
}

bool MapService::search(StringView text, const WorldPoint& near) {
  {
    kernel::ScopedMutex guard(lock_);
    if (closing_ || !wanted_.assign(text.trimmed())) [[unlikely]] return false;
    wanted_near_ = near;
    search_wanted_ = true;
    status_.searching = !wanted_.empty();
    __atomic_store_n(&stop_search_, true, __ATOMIC_RELAXED);      // (what is looked for now is of no interest any more)
  }
  tell();
  wake_finder();
  return true;
}

// ---- the threads --------------------------------------------------------------------------------------------------------------------------------------

void MapService::wake_fetcher() {
  {
    kernel::ScopedMutex guard(lock_);
    if (fetching_ || closing_ || jobs_.count() == 0) return;
    fetching_ = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(&MapService::fetcher_main, this, "maps-download") : nullptr;
  if (thread) kernel::detach(thread);
  else fetch();
}

void MapService::wake_finder() {
  {
    kernel::ScopedMutex guard(lock_);
    if (finding_ || closing_ || (!search_wanted_ && removals_.count() == 0)) return;
    finding_ = true;
    __atomic_fetch_add(&threads_, 1u, __ATOMIC_ACQ_REL);
  }
  kernel::Thread* thread = kernel::running() ? kernel::spawn(&MapService::finder_main, this, "maps-search") : nullptr;
  if (thread) kernel::detach(thread);
  else find();
}

void MapService::fetch() {
  while (true) {
    UniquePointer<Job> job;
    {
      kernel::ScopedMutex guard(lock_);
      if (jobs_.count() && !closing_) {
        job = util::move(jobs_[0]);
        (void)jobs_.remove_at(0);
        __atomic_store_n(&progress_.cancel, false, __ATOMIC_RELAXED);
        __atomic_store_n(&progress_.phase, MapPhase::Asking, __ATOMIC_RELAXED);
        if (job->kind == Job::Kind::Map) (void)(status_.job.assign(job->record.title) && status_.job_file.assign(job->record.file));
        if (job->kind == Job::Kind::Import) (void)status_.job.assign(job->path.view().without_prefix(job->path.view().rfind('/') + 1));
        if (job->kind != Job::Kind::Measure) status_.result.clear(), status_.detail.clear(), status_.failed = false;
      } else {
        fetching_ = false;
      }
    }
    if (!job) break;
    tell();
    carry_out(*job);
    {
      kernel::ScopedMutex guard(lock_);
      status_.job.clear(), status_.job_file.clear();
      __atomic_store_n(&progress_.phase, MapPhase::Idle, __ATOMIC_RELAXED);
    }
    tell();
  }
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with `this`)
}

void MapService::carry_out(Job& job) {
  switch (job.kind) {
    case Job::Kind::Map: fetch_map(job); break;
    case Job::Kind::Offers: fetch_offers(); break;
    case Job::Kind::Measure: measure_area(job); break;
    case Job::Kind::Import: {
      const MapResult r = store_.import_file(job.path, &job.record, &progress_);
      reload();
      finished(job.record.title, r, {});
      break;
    }
  }
}

void MapService::finished(StringView title, MapResult result, StringView detail) {
  kernel::ScopedMutex guard(lock_);
  status_.failed = result != MapResult::Ok && result != MapResult::Cancelled;
  // (an import that was stopped leaves nothing that could go on, and a deleted download is not worth a word)
  const StringView text = result == MapResult::Ok ? StringView("Ready to use without a network.") : result_text(result);
  (void)(status_.result.assign(title) && (title.empty() || status_.result.append(": ")) && status_.result.append(text) && status_.detail.assign(result == MapResult::Ok ? StringView() : detail));
}

void MapService::fetch_map(Job& job) {
  MapDownload download(store_, *host_.network);
  MapRecord& record = job.record;
  const MapResult r = download.run(&record, &progress_);
  bool removed = false;
  {
    kernel::ScopedMutex guard(lock_);
    for (const String& file : removals_.view()) removed = removed || file == record.file.view();
  }
  if (removed) return;      // (the user deleted it meanwhile: the finder's thread does that now)
  // An older version of the same region has served its time.
  List<String> old(allocator_);
  if (r == MapResult::Ok && record.origin == MapOrigin::Region) {
    kernel::ScopedMutex guard(lock_);
    for (const UniquePointer<MapRecord>& known : records_.view()) {
      String name(allocator_);
      if (known->offer == record.offer.view() && known->file != record.file.view() && name.assign(known->file)) (void)old.push_back(util::move(name));
    }
  }
  reload();
  finished(record.title, r, download.detail());
  for (const String& file : old.view()) (void)remove(file);
}

void MapService::fetch_offers() {
  String body(allocator_);
  uint32_t status = 0;
  MapOffers offers(allocator_);
  const bool arrived = host_.network->fetch(kCatalogUrl, kMaxCatalogBytes, &body, &status) && status >= 200 && status < 300;
  const bool good = arrived && parse_catalog(allocator_, body, &offers);
  if (good) (void)(shared::make_folders(*host_.files, layout::kMapsFolder) && shared::write_text_file(*host_.files, layout::kMapsCatalog, body));
  kernel::ScopedMutex guard(lock_);
  status_.failed = !good;
  if (!good) {
    (void)(status_.result.assign("The list of maps could not be refreshed. ") && status_.result.append(result_text(arrived || status ? MapResult::ServerError : MapResult::NoConnection)) && status_.detail.assign(host_.network->last_error()));
    return;
  }
  offers_.clear();
  for (UniquePointer<MapOffer>& o : offers.view()) (void)offers_.push_back(util::move(o));
  ++status_.offers_serial;
  (void)status_.result.assign("The list of maps is up to date.");
}

void MapService::measure_area(const Job& job) {
  MapReporter report(&progress_, store_.clock());
  MapDownload download(store_, *host_.network);
  AreaPlan plan(allocator_);
  String url(allocator_), version(allocator_), detail(allocator_);
  AreaSizes sizes;
  sizes.result = download.newest(&url, &version, report);
  // As much detail as there is, or as can be had for an area so large.
  for (uint32_t zoom = kMostDetail; sizes.result == MapResult::Ok; zoom -= 2) {
    sizes.result = plan.make(*host_.network, url, job.record.area, zoom, report, &detail);
    if (sizes.result != MapResult::AreaTooLarge || zoom < 5) break;
    sizes.result = MapResult::Ok;
  }
  if (sizes.result == MapResult::Ok) {
    sizes.max_zoom = plan.max_zoom();
    for (uint32_t z = 0; z <= sizes.max_zoom; ++z) sizes.bytes[z] = plan.bytes_to(z);
  }
  kernel::ScopedMutex guard(lock_);
  bool newer = false;
  for (const UniquePointer<Job>& j : jobs_.view()) newer = newer || (j->kind == Job::Kind::Measure && !same_area(j->record.area, job.record.area));
  sizes_ = sizes;
  status_.measuring = newer;
  ++status_.sizes_serial;
}

void MapService::find() {
  while (true) {
    String file(allocator_), text(allocator_);
    WorldPoint near;
    bool removing = false, searching = false;
    {
      kernel::ScopedMutex guard(lock_);
      removing = removals_.count() && !closing_;
      searching = !removing && search_wanted_ && !closing_;
      if (removing) (void)file.assign(removals_[0]);
      if (searching) {
        (void)text.assign(wanted_);
        near = wanted_near_;
        search_wanted_ = false;
        __atomic_store_n(&stop_search_, false, __ATOMIC_RELAXED);
        __atomic_store_n(&stop_index_, false, __ATOMIC_RELAXED);
      }
      if (!removing && !searching) finding_ = false;
    }
    if (removing) remove_now(file);
    else if (searching) search_now(text, near);
    else break;
    tell();
  }
  __atomic_fetch_sub(&threads_, 1u, __ATOMIC_ACQ_REL);      // (the last thing done with `this`)
}

void MapService::remove_now(StringView file) {
  // The painter lets go of the map when it is done with its picture, the download when it looks at its cancel flag.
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
      (void)status_.result.assign("The map could not be deleted: the disk refused, or the file is in use.");
    }
  }
  if (!closing) reload();
}

void MapService::search_now(StringView text, const WorldPoint& near) {
  FoundPlaces found(allocator_);
  bool whole = true;
  GeoPoint position;
  if (parse_position(text, &position)) {
    UniquePointer<FoundPlace> p = UniquePointer<FoundPlace>::make(allocator_, allocator_);
    if (p && p->name.assign(text) && p->kind.assign("Position")) {
      p->at = to_world(position), p->zoom = 15;
      (void)found.push_back(util::move(p));
    }
  } else if (String folded(allocator_); !text.empty() && fold_name(text, &folded) && !folded.empty()) {
    List<SharedPointer<MapArchive>> archives(allocator_);
    for (uint64_t i = 0; whole; ++i) {
      SharedPointer<MapArchive> archive;
      SharedPointer<PlaceIndex> places;
      {
        kernel::ScopedMutex guard(lock_);
        if (i >= open_.count()) break;
        archive = open_[i]->archive, places = open_[i]->places;
      }
      if (!archives.push_back(archive)) [[unlikely]] break;
      if (!places) {
        places = SharedPointer<PlaceIndex>::make(allocator_, allocator_);
        if (!places) [[unlikely]] break;
        whole = places->build(*archive, &stop_index_);
        kernel::ScopedMutex guard(lock_);
        for (const UniquePointer<OpenMap>& m : open_.view())
          if (whole && m->archive.get() == archive.get()) m->places = places;
      }
      whole = whole && places->find(folded, near, &found);
    }
    whole = whole && find_nearby(allocator_, static_cast<const List<SharedPointer<MapArchive>>&>(archives).view(), folded, near, kMostFound, &stop_search_, &found);
    if (whole) arrange(&found, kMostFound);
  }
  kernel::ScopedMutex guard(lock_);
  if (!whole && __atomic_load_n(&stop_index_, __ATOMIC_RELAXED)) search_wanted_ = true;      // (once the map is gone)
  if (!whole && search_wanted_) return;      // (another one is wanted already)
  found_.clear();
  for (UniquePointer<FoundPlace>& p : found.view()) (void)found_.push_back(util::move(p));
  status_.searching = search_wanted_;
  ++status_.found_serial;
}

}  // namespace maps
