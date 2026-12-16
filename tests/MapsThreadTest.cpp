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

// The offline maps with real threads (tests/HostThreads.cpp), checked with the address sanitizer and ThreadSanitizer: the service downloads, searches, measures
// and deletes while its state is read from elsewhere and its maps are painted; and it ends in the middle of all that.
#include <stdio.h>
#include <stdlib.h>
#include <atomic>
#include <thread>
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Graphics/Graphics2D/Software/SoftwareRenderer2D.hpp"
#include "Gui/Controls/MapView.hpp"
#include "Gui/Window.hpp"
#include "MapTestData.hpp"
#include "Maps/MapPainter.hpp"
#include "Maps/MapService.hpp"

using namespace maps;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  void* allocate(uint64_t size) override { ++live; return malloc(size ? size : 1); }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
} g_a;

int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

constexpr GeoBounds kOahu{-158.3, 21.2, -157.6, 21.75};

bool wait(MapService& s, uint32_t seconds) {
  for (uint32_t i = 0; i < seconds * 100; ++i) {
    MapStatus now(g_a);
    if (s.status(&now) && now.job.empty() && now.waiting == 0 && !now.searching && !now.measuring && i > 2) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

// The control in a window: one thread draws, another moves the map, a third changes the maps, and the control's own paints.
void view(const std::string& file) {
  std::vector<uint32_t> pixels(400 * 300);
  graphics::Surface surface;
  surface.pixels = ArrayView<uint32_t>(pixels.data(), pixels.size()), surface.width = 400, surface.height = 300, surface.pitch = 400;
  graphics::SoftwareRenderer2D renderer(surface);
  gui::Theme theme;
  filesystem::RamFileSystem files(g_a);
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  CHECK(files.create_directory("/AppStore") == filesystem::Status::Ok && files.create_directory("/AppStore/Maps") == filesystem::Status::Ok);
  CHECK(files.open_file("/AppStore/Maps/world.pmtiles", filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok &&
        f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(file.data()), file.size()), &done) == filesystem::Status::Ok);
  f = UniquePointer<filesystem::IFile>();
  MapStore store(g_a, files);
  SharedPointer<MapArchive> archive;
  CHECK(store.open("world", &archive) == ArchiveResult::Ok);
  for (uint32_t round = 0; round < 3; ++round) {
    gui::Window w(g_a, renderer, theme, {400, 300});
    gui::MapView map(g_a);
    map.set_dock(gui::DockStyle::Fill);
    w.add(&map);
    w.layout();
    map.set_maps(ArrayView<const SharedPointer<MapArchive>>(&archive, 1));
    map.go_to(to_world({-157.86, 21.31}), 4);
    std::atomic<bool> stop{false};
    std::thread mover([&] {
      for (uint32_t i = 0; !stop; ++i) {
        map.pan(int32_t(i % 7) - 3, int32_t(i % 5) - 2);
        if (i % 50 == 0) map.zoom_by(i % 100 ? 1 : -1);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
    });
    std::thread changer([&] {
      for (uint32_t i = 0; !stop; ++i) {
        map.set_maps(ArrayView<const SharedPointer<MapArchive>>(&archive, 1));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
      }
    });
    for (uint32_t i = 0; i < 100; ++i) {
      w.render();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    stop = true;
    mover.join(), changer.join();
    // Left alone, the picture is the right one in the end.
    if (round < 2) {
      map.go_to(to_world({-157.86, 21.31}), 4);
      for (uint32_t i = 0; i < 2000; ++i) {
        w.render();
        if (!map.painting()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      w.render();
      String names(g_a);
      CHECK(!map.painting() && map.names(&names) && names.view().contains("Honolulu"));
    }
    // Without maps it lets go of the archive, so that the file can be deleted.
    if (round == 0) {
      map.set_maps({});
      for (uint32_t i = 0; i < 1000 && (map.painting() || archive.use_count() > 1); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
      CHECK(archive.use_count() == 1);
    }
    // (in the last round it goes while it paints)
    map.zoom_by(3);
    w.render();
    w.remove(&map);
  }
}

}  // namespace

int main() {
  const std::vector<map_test::Place> places = {{"Honolulu", "locality", "places", -157.86, 21.31, 2}, {"Pearl City", "locality", "places", -157.97, 21.39, 6}};
  map_test::ArchiveOptions o;
  o.max_zoom = 6, o.places = places, o.packed = true, o.leaf_entries = 200;
  const std::string world = map_test::archive(g_a, o);
  view(world);
  for (uint32_t round = 0; round < 4; ++round) {
    filesystem::RamFileSystem files(g_a);
    CHECK(files.create_directory("/AppStore") == filesystem::Status::Ok);
    map_test::Server server;
    server.publish_world(world);
    std::atomic<uint32_t> told{0};
    MapHost host;
    host.files = &files, host.network = &server, host.context = &told;
    host.changed = [](void* n) { ++*static_cast<std::atomic<uint32_t>*>(n); };
    UniquePointer<MapService> s = UniquePointer<MapService>::make(g_a, g_a, host);
    s->start();
    CHECK(s->download_world() && s->download_area("Oahu", kOahu, 6) && s->measure(kOahu));

    // One thread paints what there is, again and again, as the window does; another looks at the state and searches.
    std::atomic<bool> stop{false};
    std::atomic<uint32_t> painted{0}, found{0};
    std::thread painter([&] {
      MapPainter p(g_a);
      paint::Pixmap picture(g_a);
      uint32_t serial = ~0u;
      for (uint32_t i = 0; !stop; ++i) {
        MapStatus now(g_a);
        if (!s->status(&now)) break;
        if (now.maps_serial != serial) {
          List<SharedPointer<MapArchive>> open(g_a);
          p.maps().clear();
          if (s->open_maps(&open))
            for (const SharedPointer<MapArchive>& a : open.view()) (void)p.maps().add(a);
          p.maps_changed();
          serial = now.maps_serial;
        }
        MapCamera c;
        c.show(kOahu, 300, 200);
        c.step -= int32_t(i % 12);
        c.settle(200);
        if (p.paint(c, 300, 200, nullptr, &picture) && p.maps().archives().size()) ++painted;
      }
    });
    std::thread reader([&] {
      const WorldPoint near = to_world({-157.9, 21.3});
      for (uint32_t i = 0; !stop; ++i) {
        (void)s->search(i % 2 ? "honolulu" : "pearl", near);
        s->with_found([&](ArrayView<const UniquePointer<FoundPlace>> all) { found += all.size() == 1; });
        s->with_maps([](ArrayView<const UniquePointer<MapRecord>>) {});
        s->with_offers([](ArrayView<const UniquePointer<MapOffer>>) {});
        (void)s->sizes();
        std::this_thread::sleep_for(std::chrono::milliseconds(3));
      }
    });
    if (round < 3) {
      for (uint32_t i = 0; i < 3000 && (painted < 5 || found < 5); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
      CHECK(painted >= 5 && found >= 5);
      // The area is deleted while it is being painted: the painter lets go of it, and then it goes.
      CHECK(s->remove("area-1"));
      for (uint32_t i = 0; i < 1000; ++i) {
        filesystem::DirectoryEntry e;
        if (files.stat("/AppStore/Maps/area-1.pmtiles", &e) != filesystem::Status::Ok) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      filesystem::DirectoryEntry e;
      CHECK(files.stat("/AppStore/Maps/area-1.pmtiles", &e) != filesystem::Status::Ok && files.stat("/AppStore/Maps/world.pmtiles", &e) == filesystem::Status::Ok);
    }
    stop = true;
    painter.join(), reader.join();
    if (round < 3) {
      CHECK(wait(*s, 30));
      MapStatus now(g_a);
      CHECK(s->status(&now) && !now.failed && told > 5);
    }
    // (the last time it is ended while it works)
    if (round == 3) CHECK(s->download_area("Again", kOahu, 6) && s->search("honolulu", {}));
    s.reset();
  }
  CHECK(g_a.live == 0);
  printf("MapsThreadTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
