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

// Maps (src/Desktop/MapsWindow) with small maps and a pretended server (tests/MapTestData.hpp): the first run, getting maps, looking around with the keys and
// the mouse, searching, an area, importing, deleting and an update. No threads run here, so everything asked for is there when the key was pressed.
#include "../MapTestData.hpp"

namespace maps_test {

constexpr const char* kUrl = "https://github.com/o/r/raw/refs/heads/master/pmtiles/oahu_1.pmtiles";
const std::vector<map_test::Place> kPlaces = {{"Honolulu", "locality", "places", -157.86, 21.31, 2}, {"Pearl City", "locality", "places", -157.97, 21.39, 6}, {"Pearl Harbor", "locality", "places", -157.95, 21.36, 6}};

std::string catalog(const char* version) {
  return std::string(R"({"collections":[{"name":"Pacific","resources":[{"id":"oahu","version":")") + version + R"(","title":"Oahu","size_mb":1,"url":")" + kUrl +
         R"("},{"id":"maui","version":"1","title":"Maui","size_mb":2,"url":"https://github.com/o/r/raw/refs/heads/master/pmtiles/maui_1.pmtiles"}]}]})";
}

// The row with that title; -1: there is none.
int32_t row(allocators::IAllocator& a, desktop::MapsWindow& m, const char* title) {
  String cell(a);
  for (uint32_t i = 0; i < m.list().item_count(); ++i)
    if (m.list().item_text(i, 0, &cell) && cell == title) return static_cast<int32_t>(i);
  return -1;
}
std::string state(allocators::IAllocator& a, desktop::MapsWindow& m, const char* title) {
  String cell(a);
  const int32_t i = row(a, m, title);
  return i >= 0 && m.list().item_text(static_cast<uint32_t>(i), 3, &cell) ? cell.c_str() : "(none)";
}

}  // namespace maps_test

static void ui_guide_maps() {
  printf("Maps\n");
  namespace mt = maps_test;
  using namespace hardware;
  TestAllocator a;
  {
    Screen screen(a, 1000, 700);
    filesystem::RamFileSystem fs(a);
    for (const char* folder : {"/Desktop", "/AppStore"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    map_test::Server server;
    map_test::ArchiveOptions world, oahu;
    world.max_zoom = 6, world.places = mt::kPlaces, world.leaf_entries = 200;      // (the first directory is within the first 16 KB, as the format wants it)
    oahu.max_zoom = 14, oahu.area = {-158.0, 21.28, -157.8, 21.42}, oahu.places = mt::kPlaces;
    const std::string oahu_bytes = map_test::archive(a, oahu);
    server.publish_world(map_test::archive(a, world));
    server.publish(a, mt::kUrl, oahu_bytes);
    server.files[maps::kCatalogUrl] = mt::catalog("1");
    uint64_t now = 1000000;
    kernel::Clipboard clipboard(a);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_clipboard(&clipboard);
    maps::MapHost host;
    host.network = &server;
    host.clock = {[](void* ms) { return *static_cast<uint64_t*>(ms); }, [](void* ms, uint32_t n) { *static_cast<uint64_t*>(ms) += n; }, &now};
    d.set_maps_host(host);
    d.set_file_system(&fs);
    Window& w = d.window();
    desktop::MapsWindow* opened = d.open_maps();
    CHECK(opened && opened == &d.maps() && d.open_maps() == opened && opened->service());      // (one window)
    if (!opened || !opened->service()) return;
    desktop::MapsWindow& m = *opened;
    MenuBar& bar = m.menu_bar();
    layout_checked(w);
    CHECK(m.title().equals("Maps") && standard_menu_order(bar) && menus_have_access_keys(m, bar) && help_menu_ends_in_about(bar, "Maps"));
    CHECK(bar.menu(0)->item(bar.menu(0)->item_count() - 1)->text.view().equals("Exit"));
    battery_test::shot(screen, w, "maps-welcome");

    // Without a map the window says what to do, and what needs one is disabled.
    CHECK(!m.map().has_maps() && m.status() == StringView("No map on this computer yet.") && !m.search_box().enabled() && !m.area_button().enabled() && !bar.find_item("View", "Zoom In")->enabled());
    press(w, key::kTab, modifier::kLeftControl);
    m.show_page(desktop::MapsWindow::kOffline);
    layout_checked(w);
    CHECK(mt::row(a, m, "World overview") == 0 && m.list().item_count() == 51 && !m.show_button().enabled() && !m.download_button().enabled() && !m.delete_button().enabled() && !m.stop_button().enabled());
    press(w, key::kF1 + 4);      // (the list is fetched anew)
    CHECK(m.list().item_count() == 3 && m.status().contains("up to date"));
    // The overview of the world, from the keyboard.
    w.set_focus(&m.list());
    press(w, key::kDown);
    m.list().select_item(0);
    CHECK(m.download_button().enabled() && !m.show_button().enabled() && m.details().contains("whole world"));
    alt(w, 'd');
    CHECK(mt::state(a, m, "World overview") == "On this computer" && m.map().has_maps() && m.status().contains("Ready to use"));
    // A filter narrows the list by the map or its region.
    CHECK(m.filter_box().set_text("pac") && m.list().item_count() == 2 && m.filter_box().set_text("MAUI") && m.list().item_count() == 1 && m.filter_box().set_text(""));
    layout_checked(w);
    battery_test::shot(screen, w, "maps-offline");
    // One that the server does not have: said in plain words, and nothing is left behind as if it were there.
    m.list().select_item(mt::row(a, m, "Maui"));
    CHECK(m.download_selected() && m.status().contains("Maui") && mt::state(a, m, "Maui") != "On this computer");
    m.list().select_item(mt::row(a, m, "Oahu"));
    CHECK(m.download_selected() && mt::state(a, m, "Oahu") == "On this computer" && !m.download_button().enabled() && m.delete_button().enabled() && m.show_button().enabled());
    layout_checked(w);
    alt(w, 's');

    // The map: shown where the region is, and it has the keyboard.
    layout_checked(w);
    MapView& map = m.map();
    CHECK(m.tabs().selected_page() == desktop::MapsWindow::kMap && w.focus() == &map && map.camera().tile_zoom() >= 10);
    maps::GeoPoint middle = maps::to_geo(map.camera().center);
    CHECK(middle.longitude > -157.95 && middle.longitude < -157.85 && middle.latitude > 21.3 && middle.latitude < 21.4);
    w.render();
    String names(a);
    CHECK(map.names(&names) && names.view().contains("Honolulu"));
    battery_test::shot(screen, w, "maps-region");
    // The arrows move it, + and - zoom, Home shows everything.
    const maps::MapCamera before = map.camera();
    press(w, key::kRight);
    CHECK(map.camera().center.x > before.center.x && map.camera().center.y == before.center.y);
    press(w, key::kLeft);
    press(w, key::kDown);
    CHECK(map.camera().center.y > before.center.y);
    type_text(w, "+");
    CHECK(map.camera().step == before.step + maps::kZoomSteps);
    type_text(w, "--");
    CHECK(map.camera().step == before.step - maps::kZoomSteps);
    layout_checked(w);
    press(w, 0x4A);
    CHECK(map.camera().tile_zoom() <= 1);
    layout_checked(w);
    battery_test::shot(screen, w, "maps-world");
    // The mouse: dragging moves what is under the pointer along, the wheel and a double click zoom in on it.
    const Point o = map.window_origin();
    map.go_to(maps::to_world({-157.86, 21.31}), 10);
    layout_checked(w);
    const maps::WorldPoint grabbed = map.place_at(300, 200);
    w.mouse_button(o.x + 300, o.y + 200, MouseButton::Left, true);
    w.mouse_move(o.x + 250, o.y + 260);
    w.mouse_button(o.x + 250, o.y + 260, MouseButton::Left, false);
    maps::WorldPoint under = map.place_at(250, 260);
    const double pixel = 1 / map.camera().world_side();
    CHECK(under.x - grabbed.x < pixel && grabbed.x - under.x < pixel && under.y - grabbed.y < pixel && grabbed.y - under.y < pixel);
    const int32_t step = map.camera().step;
    w.mouse_wheel(o.x + 250, o.y + 260, 1);
    under = map.place_at(250, 260);
    CHECK(map.camera().step > step && under.x - grabbed.x < pixel && grabbed.x - under.x < pixel);
    layout_checked(w);

    // Finding a place: Ctrl+F, the name, Enter. The best match is shown with a pin.
    press(w, key::kA + 5, modifier::kLeftControl);
    CHECK(w.focus() == &m.search_box());
    type_text(w, "pearl");
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(m.results().visible() && m.results().item_count() == 2 && map.has_pin() && m.status().contains("2 places"));
    battery_test::shot(screen, w, "maps-found");
    const maps::WorldPoint first = map.camera().center;
    w.set_focus(&m.results());
    press(w, key::kDown);      // Down: the next one
    CHECK(map.camera().center.x != first.x && bar.find_item("Edit", "Remove Pin")->enabled());
    CHECK(choose(w, bar, "Edit", "Copy Position"));
    String copied(a);
    CHECK(clipboard.get_text(&copied) && copied.view().contains(" N, 157.") && copied.view().ends_with(" W"));
    CHECK(m.search_box().set_text("no such place") && m.search() && !m.results().visible() && m.status().contains("Nothing of that name"));
    CHECK(choose(w, bar, "Edit", "Clear Search") && !map.has_pin() && m.search_box().text().empty() && !bar.find_item("Edit", "Clear Search")->enabled());
    layout_checked(w);

    // An area out of the map of the world: the dialog has a name and the sizes.
    map.go_to(maps::to_world({-157.86, 21.31}), 5);
    layout_checked(w);
    press(w, key::kA + 3, modifier::kLeftControl);
    desktop::MapAreaDialog& area = m.area_dialog();
    CHECK(area.showing() && area.area_title() == StringView("Honolulu") && area.download_button().enabled() && area.detail_box().item_count() >= 1 && area.max_zoom() == 6 && w.focus() == &area.title_box());
    layout_checked(w);
    battery_test::shot(screen, w, "maps-area");
    CHECK(area.title_box().set_text("  ") && !area.download_button().enabled());
    press(w, key::kEnter);
    CHECK(area.showing());
    CHECK(area.title_box().set_text("The islands"));
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(!area.showing() && m.tabs().selected_page() == desktop::MapsWindow::kOffline && mt::state(a, m, "The islands") == "On this computer");
    // Escape leaves everything as it was; without a server the reason is said and nothing can be downloaded.
    server.gone = true;
    m.show_page(desktop::MapsWindow::kMap);
    layout_checked(w);
    CHECK(m.ask_area() && area.showing() && !area.download_button().enabled() && area.note().size() > 10 && !area.note().contains("Asking"));
    press(w, key::kEscape);
    CHECK(!area.showing());
    server.gone = false;

    // Deleting asks first, and the safe answer is the default.
    m.show_page(desktop::MapsWindow::kOffline);
    layout_checked(w);
    m.list().select_item(mt::row(a, m, "The islands"));
    w.set_focus(&m.list());
    press(w, key::kDelete);
    CHECK(m.question().showing() && m.question().default_choice() == MessageDialog::Choice::Decline);
    layout_checked(w);
    press(w, key::kEnter);
    CHECK(!m.question().showing() && mt::row(a, m, "The islands") >= 0);
    press(w, key::kDelete);
    m.question().accept_button().click();
    CHECK(mt::row(a, m, "The islands") < 0);

    // A newer version of a map that is here is offered, and takes its place.
    server.files[maps::kCatalogUrl] = mt::catalog("2");
    press(w, key::kF1 + 4);
    CHECK(mt::state(a, m, "Oahu").find("Update available") != std::string::npos);
    m.list().select_item(mt::row(a, m, "Oahu"));
    CHECK(m.download_button().enabled() && m.show_button().enabled() && m.details().contains("newer") && m.download_selected() && mt::state(a, m, "Oahu") == "On this computer");

    // A file of the user's own, by the dialog and by dropping it here.
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    for (const char* path : {"/Desktop/Mine.pmtiles", "/Desktop/Other.pmtiles"})
      CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok &&
            f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(oahu_bytes.data()), oahu_bytes.size()), &done) == filesystem::Status::Ok);
    f = UniquePointer<filesystem::IFile>();
    press(w, key::kA + 14, modifier::kLeftControl);
    CHECK(d.file_dialog().showing() && d.file_dialog().name_box().set_text("/Desktop/Mine.pmtiles"));
    d.file_dialog().ok_button().click();
    layout_checked(w);
    CHECK(mt::state(a, m, "Mine") == "On this computer");
    const Point into = center(m.list());
    CHECK(!w.drop_at(into.x, into.y, "/Desktop/Letter.txt") && w.drop_at(into.x, into.y, "/Desktop/Other.pmtiles") && mt::state(a, m, "Other") == "On this computer");

    // Several at once.
    m.list().select_all();
    CHECK(m.delete_button().enabled() && !m.show_button().enabled() && m.details().contains("maps are selected"));
    CHECK(menus_have_access_keys(m, bar));
    layout_checked(w);

    // Closed and opened again, it is where it was.
    m.show_page(desktop::MapsWindow::kMap);
    map.go_to(maps::to_world({-157.86, 21.31}), 9);
    m.close();
    filesystem::DirectoryEntry e;
    CHECK(!m.manager() && fs.stat(filesystem::layout::kMapsSettings, &e) == filesystem::Status::Ok);
  }
  CHECK(a.live == 0);
}
