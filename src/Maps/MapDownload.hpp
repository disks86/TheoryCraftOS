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

// Fetches maps into the store: a whole one of the catalog, or an area cut out of the map of the world (MapExtract.hpp). Takes as long as it takes: on a thread
// of its own. A download that stops (cancelled, network gone, power cut) leaves what it has, and the next run() of the same record goes on from there. A
// connection that breaks is taken up again a few times before giving up. What the server has a checksum for is checked against it.
#pragma once
#include "Maps/MapExtract.hpp"
#include "Maps/MapNetwork.hpp"
#include "Maps/MapStore.hpp"

namespace maps {

class MapDownload {
 public:
  MapDownload(MapStore& store, IMapNetwork& network, uint32_t retries = 5) : store_(store), network_(network), retries_(retries), detail_(store.allocator()) {}

  // `record` says what: the file's name, the title, and for a Region the url, or for an Area or the World the area and the zoom (its url, if it has none yet, is
  // that of the newest map of the world). `progress` may be null.
  [[nodiscard]] MapResult run(MapRecord* record, MapProgress* progress);
  // Where the newest map of the world is.
  [[nodiscard]] MapResult newest(String* url, String* version, MapReporter& report);
  // After a failure: the technical reason (what the network said), or "".
  StringView detail() const { return detail_; }

 private:
  MapResult run_region(MapRecord* record, MapReporter& report);
  MapResult run_area(MapRecord* record, MapReporter& report);
  MapResult fetch(StringView url, uint64_t limit, MapReporter& report, String* body);
  bool pause(uint32_t attempt, MapReporter& report);

  MapStore& store_;
  IMapNetwork& network_;
  uint32_t retries_;
  String detail_;
};

}  // namespace maps
