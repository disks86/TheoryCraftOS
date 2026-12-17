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

// The work behind the Maps window: the maps that are here, downloads, and the search, on threads of their own which exist only while there is something to do.
// The window asks for things and shows status(); `changed` (called on one of the threads, or in the caller) says that something is new. Without threads
// (kernel::running() is false: the tests) everything is done at once in the caller.
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Maps/MapCatalog.hpp"
#include "Maps/MapNetwork.hpp"
#include "Maps/MapPainter.hpp"
#include "Maps/MapStore.hpp"
#include "Maps/PlaceSearch.hpp"

namespace maps {

struct MapHost {
  filesystem::IFileSystem* files = nullptr;
  IMapNetwork* network = nullptr;      // null: nothing can be downloaded. Used by one thread at a time
  MapClock clock;
  void (*changed)(void* context) = nullptr;
  void* context = nullptr;
};

struct MapStatus {
  explicit MapStatus(allocators::IAllocator& a) : job(a), job_file(a), result(a), detail(a) {}
  String job, job_file;                  // what is being fetched: its title and file; "": nothing
  MapPhase phase = MapPhase::Idle;
  uint64_t done = 0, total = 0, speed = 0;
  uint32_t waiting = 0;                  // behind it
  String result, detail;                 // how the last one ended; "": nothing to say
  bool failed = false;
  bool searching = false, measuring = false;
  // These go up with every change of the maps, the offers, what was found, and the sizes.
  uint32_t maps_serial = 0, offers_serial = 0, found_serial = 0, sizes_serial = 0;
};

// How large a download of an area would be.
struct AreaSizes {
  MapResult result = MapResult::NothingThere;
  uint32_t max_zoom = 0;                 // the most detail there is (or that can be had for an area so large)
  uint64_t bytes[kMaxZoom + 1] = {};     // with the detail of that zoom
};

class MapService {
 public:
  static constexpr uint32_t kWorldZoom = 6;          // an overview of about 45 MB: countries, cities, the main roads
  static constexpr uint32_t kMostDetail = 15;
  static constexpr uint32_t kMostFound = 50;
  static constexpr uint32_t kMaxWaiting = 100;

  MapService(allocators::IAllocator& allocator, const MapHost& host);
  ~MapService();
  MapService(const MapService&) = delete;
  MapService& operator=(const MapService&) = delete;

  // Reads what is here. To be called once, before anything else.
  void start();

  [[nodiscard]] bool status(MapStatus* out) const;
  // use(ArrayView<const UniquePointer<...>>) with what there is at this moment; it must be quick and call nothing here.
  template <class F>
  void with_maps(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const MapRecords&>(records_).view());
  }
  template <class F>
  void with_offers(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const MapOffers&>(offers_).view());
  }
  // Both at once: use(maps, offers).
  template <class F>
  void with_maps_and_offers(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const MapRecords&>(records_).view(), static_cast<const MapOffers&>(offers_).view());
  }
  template <class F>
  void with_found(F&& use) const {
    kernel::ScopedMutex guard(lock_);
    use(static_cast<const FoundPlaces&>(found_).view());
  }
  AreaSizes sizes() const;
  // The finished maps, to be drawn. They are to be let go when maps_serial goes up: a file can be deleted only when nobody has it open.
  [[nodiscard]] bool open_maps(List<SharedPointer<MapArchive>>* out) const;

  // What an open map says it covers. False: there is no such map.
  bool area_of(StringView file, GeoBounds* out) const;

  // The commands. False: not possible (no network, too many, no such map, already here or asked for).
  bool download_offer(StringView id);
  bool download_world();
  bool download_area(StringView title, const GeoBounds& area, uint32_t max_zoom);
  bool resume(StringView file);              // a download that stopped
  bool import_file(StringView path);
  bool refresh_offers();
  bool measure(const GeoBounds& area);       // asks for sizes()
  void cancel();                             // the one in progress; those waiting go on
  void cancel_all();
  bool remove(StringView file);              // also an unfinished one
  // Looks for a name, or a position ("21.3, -157.86"). "" forgets what was found.
  bool search(StringView text, const WorldPoint& near);

  // Where the map was when it was last looked at.
  [[nodiscard]] bool load_view(MapCamera* camera) const;
  bool save_view(const MapCamera& camera);

 private:
  struct Job {
    enum class Kind : uint8_t { Map, Import, Offers, Measure };
    explicit Job(allocators::IAllocator& a) : record(a), path(a) {}
    Kind kind = Kind::Map;
    MapRecord record;
    String path;
  };
  struct OpenMap {
    explicit OpenMap(allocators::IAllocator& a) : file(a) {}
    String file;
    SharedPointer<MapArchive> archive;
    SharedPointer<PlaceIndex> places;      // null: not made yet
  };

  bool post(UniquePointer<Job> job);
  void wake_fetcher();
  void wake_finder();
  static void fetcher_main(void* self) { static_cast<MapService*>(self)->fetch(); }
  static void finder_main(void* self) { static_cast<MapService*>(self)->find(); }
  void fetch();
  void find();
  void carry_out(Job& job);
  void fetch_map(Job& job);
  void fetch_offers();
  void measure_area(const Job& job);
  void search_now(StringView text, const WorldPoint& near);
  void remove_now(StringView file);
  void reload();      // the folder of maps
  void finished(StringView title, MapResult result, StringView detail);
  void tell() const { if (host_.changed) host_.changed(host_.context); }
  static void on_progress(void* self, const MapProgress& progress);

  allocators::IAllocator& allocator_;
  MapHost host_;
  MapStore store_;

  mutable kernel::Mutex lock_;      // of everything up to the next comment
  MapStatus status_;
  MapRecords records_;
  MapOffers offers_;
  List<UniquePointer<OpenMap>> open_;
  FoundPlaces found_;
  AreaSizes sizes_;
  List<UniquePointer<Job>> jobs_;
  List<String> removals_;
  String wanted_;                   // to be looked for
  WorldPoint wanted_near_;
  bool search_wanted_ = false, fetching_ = false, finding_ = false, closing_ = false;

  kernel::Mutex reload_lock_;       // one reload() at a time
  uint32_t threads_ = 0;            // running (atomic)
  bool stop_search_ = false;        // (atomic) what is looked for is of no interest any more
  bool stop_index_ = false;         // (atomic) the list of a map's places is not to be finished: the map goes, or the service ends. A newer search needs it too
  MapProgress progress_;
};

}  // namespace maps
