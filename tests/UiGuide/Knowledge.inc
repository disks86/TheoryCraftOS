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
// The Knowledge Base (src/Desktop/KnowledgeWindow) with the small library of tests/make_knowledge_data.py and a pretended server: the first run, getting
// libraries, reading and searching with the keys and the mouse, links to what is not a page, bookmarks, importing, deleting and an update. No threads run here,
// so everything asked for is there when the key was pressed.
#include "../KnowledgeTestData.hpp"
#include "../LabelTestData.hpp"

namespace knowledge_ui_test {

// The row with that title; -1: there is none.
int32_t row(allocators::IAllocator& a, desktop::KnowledgeWindow& k, const char* title) {
  String cell(a);
  for (uint32_t i = 0; i < k.list().item_count(); ++i)
    if (k.list().item_text(i, 0, &cell) && cell == title) return static_cast<int32_t>(i);
  return -1;
}
std::string state(allocators::IAllocator& a, desktop::KnowledgeWindow& k, const char* title) {
  String cell(a);
  const int32_t i = row(a, k, title);
  return i >= 0 && k.list().item_text(static_cast<uint32_t>(i), 4, &cell) ? cell.c_str() : "(none)";
}
bool found(allocators::IAllocator& a, desktop::KnowledgeWindow& k, const char* title) {
  String cell(a);
  for (uint32_t i = 0; i < k.results().item_count(); ++i)
    if (k.results().item_text(i, 0, &cell) && cell == title) return true;
  return false;
}
bool is_within(const Control& outer, const Control* c) {
  for (; c; c = c->parent())
    if (c == &outer) return true;
  return false;
}

}  // namespace knowledge_ui_test

static void ui_guide_knowledge() {
  printf("Knowledge Base\n");
  namespace kt = knowledge_ui_test;
  using namespace hardware;
  TestAllocator a;
  {
    Screen screen(a, 1000, 700);
    filesystem::RamFileSystem fs(a);
    for (const char* folder : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    const std::string& guide = knowledge_test::field_guide();
    map_test::Server server;
    std::vector<knowledge_test::Published> books;
    for (const char* id : {"burns_en", "plants_en", "water_en"}) books.push_back({id, "2026-01", std::string("Book of ") + id, knowledge_test::publish(a, server, id, "2026-01", id, guide), guide.size()});
    books.push_back({"gone_en", "2026-01", "Gone book", knowledge_test::url_of("gone_en", "2026-01"), 5});
    server.files[knowledge::kCollectionsUrl] = knowledge_test::collections("Medicine", books);
    server.files[knowledge::kWikipediaUrl] = "{\"options\":[{\"id\":\"top\",\"name\":\"Top articles\",\"description\":\"d\",\"size_mb\":300,\"url\":\"https://x.org/wikipedia_en_top_2026-02.zim\",\"version\":\"2026-02\"}]}";
    uint64_t now = 1000000;
    kernel::Clipboard clipboard(a);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_clipboard(&clipboard);
    knowledge::KnowledgeHost host;
    host.network = &server;
    host.clock = {[](void* ms) { return *static_cast<uint64_t*>(ms); }, [](void* ms, uint32_t n) { *static_cast<uint64_t*>(ms) += n; }, &now};
    d.set_knowledge_host(host);
    d.set_file_system(&fs);
    Window& w = d.window();
    desktop::KnowledgeWindow* opened = d.open_knowledge();
    CHECK(opened && opened == &d.knowledge_base() && d.open_knowledge() == opened && opened->service());      // (one window)
    if (!opened || !opened->service()) return;
    desktop::KnowledgeWindow& k = *opened;
    MenuBar& bar = k.menu_bar();
    layout_checked(w);
    CHECK(k.title().equals("Knowledge Base") && standard_menu_order(bar) && menus_have_access_keys(k, bar) && help_menu_ends_in_about(bar, "Knowledge Base"));
    CHECK(bar.menu(0)->item(bar.menu(0)->item_count() - 1)->text.view().equals("Exit"));
    battery_test::shot(screen, w, "knowledge-welcome");

    // Without a library the window says what to do, and what needs one is disabled.
    k.show_page(desktop::KnowledgeWindow::kRead);
    layout_checked(w);
    CHECK(!k.search_box().enabled() && !k.bookmark_button().enabled() && !bar.find_item("Go", "Random Page")->enabled() && !bar.find_item("Edit", "Copy Text of Page")->enabled() && k.status().size() > 10);
    k.show_page(desktop::KnowledgeWindow::kLibrary);
    layout_checked(w);
    CHECK(k.list().item_count() > 60 && !k.open_button().enabled() && !k.download_button().enabled() && !k.set_button().enabled() && !k.delete_button().enabled() && !k.stop_button().enabled());
    battery_test::shot(screen, w, "knowledge-library");
    press(w, key::kF1 + 4);      // (the list is fetched anew)
    CHECK(k.list().item_count() == 6);      // (with the drug labels)
    // One book, from the keyboard.
    w.set_focus(&k.list());
    k.list().select_item(kt::row(a, k, "Book of burns_en"));
    CHECK(k.download_button().enabled() && !k.open_button().enabled() && k.set_button().enabled() && k.details().size() > 10);
    CHECK(k.download_selected() && kt::state(a, k, "Book of burns_en") == "On this computer" && k.open_button().enabled() && k.delete_button().enabled() && !k.download_button().enabled());
    // A filter narrows the list.
    CHECK(k.filter_box().set_text("wiki") && k.list().item_count() == 1 && k.filter_box().set_text("PLANTS") && k.list().item_count() == 1 && k.filter_box().set_text(""));
    // One that the server does not have: said in plain words.
    k.list().select_item(kt::row(a, k, "Gone book"));
    CHECK(k.download_selected() && k.status().contains("Gone book") && kt::state(a, k, "Gone book") != "On this computer");
    layout_checked(w);

    // A set asks first, and says how much it is.
    k.list().select_item(kt::row(a, k, "Book of plants_en"));
    CHECK(k.ask_download_set() && k.question().showing());
    layout_checked(w);
    battery_test::shot(screen, w, "knowledge-set");
    press(w, key::kEscape);
    CHECK(!k.question().showing() && kt::state(a, k, "Book of plants_en") != "On this computer" && k.ask_download_set());
    k.question().accept_button().click();
    layout_checked(w);
    CHECK(kt::state(a, k, "Book of plants_en") == "On this computer");

    // Reading: the first page, in the page view, with the archive's own style and picture.
    k.list().select_item(kt::row(a, k, "Book of burns_en"));
    CHECK(k.open_selected() && k.tabs().selected_page() == desktop::KnowledgeWindow::kRead);
    layout_checked(w);
    desktop::WebBrowser& page = k.reader();
    const std::string base = std::string(page.address().data(), page.address().size() - 5);
    CHECK(page.address().ends_with("/index") && page.page_title() == StringView("Field Guide") && k.library_choice().selected_index() > 0 && k.bookmark_button().enabled() && !k.back_button().enabled());
    const Point o = page.window_origin();
    uint32_t blue = 0, red = 0;
    w.render();
    for (int32_t y = o.y; y < o.y + static_cast<int32_t>(page.bounds().height); ++y)
      for (int32_t x = o.x; x < o.x + static_cast<int32_t>(page.bounds().width); ++x) {
        const uint32_t p = screen.surface.pixels[static_cast<uint64_t>(y) * screen.surface.pitch + static_cast<uint64_t>(x)] & 0xFFFFFF;
        blue += p == 0x204080, red += p == 0xC81E1E;
      }
    CHECK(blue > 50 && red >= 64);
    battery_test::shot(screen, w, "knowledge-page");
    // Nothing is asked of the network for it.
    const uint32_t asked = server.asked;
    CHECK(page.navigate("https://example.org/") && k.question().showing());
    layout_checked(w);
    press(w, key::kEscape);
    CHECK(!k.question().showing() && page.address().ends_with("/index") && page.navigate(StringView((base + "burns").c_str())) && page.page_title() == StringView("Burns") && server.asked == asked);
    press(w, key::kLeft, modifier::kLeftAlt);
    CHECK(page.address().ends_with("/index"));
    press(w, key::kRight, modifier::kLeftAlt);
    CHECK(page.address().ends_with("/burns"));
    press(w, 0x4A, modifier::kLeftAlt);      // Alt+Home
    CHECK(page.address().ends_with("/index"));
    CHECK(page.navigate(StringView((base + "nowhere").c_str())) && page.page_title().contains("not in the library"));
    // A picture is shown on a page of its own; a table is opened in the program for it; what no program shows can be saved.
    CHECK(page.navigate(StringView((base + "picture.png").c_str())) && page.page_title().contains("icture") && page.address().contains("view-"));
    // (a PDF goes to the PDF Viewer; this one is no real one, which the viewer says)
    CHECK(page.navigate(StringView((base + "sheet.pdf").c_str())) && !k.question().showing() && d.pdf_viewer().manager() && d.pdf_viewer().path().ends_with("sheet.pdf") && d.notice_dialog().showing());
    while (d.notice_dialog().showing()) press(w, key::kEnter);
    d.pdf_viewer().close();
    k.activate();
    layout_checked(w);
    k.set_can_open([](StringView) { return false; });
    CHECK(page.navigate(StringView((base + "sheet.pdf").c_str())) && k.question().showing());
    layout_checked(w);
    battery_test::shot(screen, w, "knowledge-save");
    k.question().accept_button().click();
    layout_checked(w);
    filesystem::DirectoryEntry e;
    CHECK(fs.stat("/Desktop/Documents/sheet.pdf", &e) == filesystem::Status::Ok);
    while (d.notice_dialog().showing()) press(w, key::kEnter);
    k.set_can_open(&desktop::Desktop::can_show);
    CHECK(page.navigate(StringView((base + "data.csv").c_str())) && d.spreadsheet().manager());
    k.activate();
    layout_checked(w);

    // Searching: Ctrl+F, the words, Enter. The best page is opened, and the list has the others.
    press(w, key::kA + 5, modifier::kLeftControl);
    CHECK(w.focus() == &k.search_box());
    ctrl(w, 'a');
    type_text(w, "cool burn dressing");
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(kt::found(a, k, "Burns") && k.status().contains("found") && k.excerpt().contains("burn") && page.page_title() == StringView("Burns"));
    battery_test::shot(screen, w, "knowledge-found");
    CHECK(k.search_box().set_text("burn") && k.search() && k.results().item_count() >= 2);
    w.set_focus(&k.results());
    press(w, key::kDown);
    layout_checked(w);
    CHECK(k.results().selected_item() == 1 && page.page_title() != StringView("Burns"));
    CHECK(k.search_box().set_text("xylophone") && k.search() && k.results().item_count() == 0 && k.status().size() > 10);
    CHECK(choose(w, bar, "Edit", "Clear Search") && k.search_box().text().empty() && !bar.find_item("Edit", "Clear Search")->enabled());
    layout_checked(w);

    // Finding words on the page: F3, the words, Enter for the next place; the place is selected, and Escape leaves it so.
    CHECK(page.navigate(StringView((base + "burns").c_str())));
    String picked(a);
    press(w, key::kF1 + 2);
    layout_checked(w);
    CHECK(page.find_bar().visible() && w.focus() == &page.find_bar().box());
    type_text(w, "BURN");
    const uint64_t places = page.page().find_count();
    CHECK(places >= 3 && page.page().has_selection() && page.page().selected_text(&picked) && picked.view().equals_ignore_case("burn") && page.find_bar().status().contains("1 of"));
    battery_test::shot(screen, w, "knowledge-find");
    press(w, key::kEnter);
    CHECK(page.page().find_index() == 1 && page.find_bar().status().contains("2 of"));
    press(w, key::kEnter, modifier::kLeftShift);
    press(w, key::kF1 + 2, modifier::kLeftShift);
    CHECK(page.page().find_index() == places - 1);      // (round the beginning)
    ctrl(w, 'a');
    type_text(w, "xylophone");
    CHECK(page.find_bar().status().contains("Not found") && !page.page().has_selection());
    ctrl(w, 'a');
    type_text(w, "running water");
    press(w, key::kEscape);
    layout_checked(w);
    CHECK(!page.find_bar().visible() && w.focus() == &page.page() && page.page().find_count() == 0 && page.page().has_selection());
    const auto copied_text = [&] {
      String text(a);
      return clipboard.get_text(&text) ? std::string(text.c_str()) : std::string();
    };
    ctrl(w, 'c');
    CHECK(copied_text() == "running water" && bar.find_item("Edit", "Copy")->enabled());
    press(w, key::kRight, modifier::kLeftShift);      // (one character more)
    press(w, key::kRight, modifier::kLeftShift | modifier::kLeftControl);
    CHECK(choose(w, bar, "Edit", "Copy") && copied_text() == "running water for ");
    press(w, 0x4D, modifier::kLeftShift);
    ctrl(w, 'c');
    CHECK(copied_text().find("running water for twenty minutes") == 0 && copied_text().find("Cover") == std::string::npos);
    press(w, key::kDown, modifier::kLeftShift);
    ctrl(w, 'c');
    CHECK(copied_text().find("\nCover it") != std::string::npos);
    ctrl(w, 'a');
    ctrl(w, 'c');
    CHECK(copied_text().find("Burns\nCool the burn") != std::string::npos && copied_text().find("large burn.") != std::string::npos && copied_text().find("zebrawood") == std::string::npos);
    // With the mouse: a drag, and a click that lets go of it.
    const auto place_of = [&](const char* words) {
      CHECK(page.page().find(words));
      const Point in = page.page().window_origin();
      gui::PageText text(a);
      paint::IRect area;
      font::FontSet fonts(a);
      fonts.add_bundled_fonts();
      List<gui::TextRange> found(a);
      const browser::PagePicture* picture = page.page().picture();
      CHECK(picture && text.build(picture->list) && text.find(words, &found) && !found.empty() && text.area_of(picture->list, fonts, found[0], &area));
      page.page().stop_finding();
      page.page().clear_selection();
      return Rect2D{in.x + area.x, in.y + area.y, static_cast<uint32_t>(area.width), static_cast<uint32_t>(area.height)};
    };
    Rect2D at = place_of("running water");
    const int32_t middle = at.y + static_cast<int32_t>(at.height) / 2;
    w.mouse_move(at.x, middle);
    w.mouse_button(at.x, middle, MouseButton::Left, true);
    w.mouse_move(at.x + static_cast<int32_t>(at.width) / 2, middle);
    w.mouse_move(at.x + static_cast<int32_t>(at.width), middle);
    w.mouse_button(at.x + static_cast<int32_t>(at.width), middle, MouseButton::Left, false);
    ctrl(w, 'c');
    CHECK(copied_text() == "running water");
    battery_test::shot(screen, w, "knowledge-selected");
    click(w, at.x, middle);
    CHECK(!page.page().has_selection() && !bar.find_item("Edit", "Copy")->enabled());

    // Larger and smaller, from the keys and the menu; links are still where they are seen, and the size is kept.
    const int32_t css = page.page().viewport_width();
    press(w, 0x2E, modifier::kLeftControl);
    CHECK(page.zoom() == 110 && page.page().picture()->zoom == 110 && page.page().viewport_width() < css && choose(w, bar, "View", "Zoom In") && page.zoom() == 125);
    for (int i = 0; i < 20; ++i) press(w, 0x2E, modifier::kLeftControl);
    layout_checked(w);
    CHECK(page.zoom() == 300 && !bar.find_item("View", "Zoom In")->enabled() && bar.find_item("View", "Actual Size")->enabled());
    battery_test::shot(screen, w, "knowledge-large");
    CHECK(page.navigate(StringView((base + "index").c_str())) && page.page().picture()->zoom == 300);
    press(w, 0x2D, modifier::kLeftControl);
    press(w, 0x2D, modifier::kLeftControl);
    CHECK(page.zoom() == 200);
    at = place_of("Burns");
    click(w, at.x + 4, at.y + static_cast<int32_t>(at.height) / 2);
    CHECK(page.address().ends_with("/burns"));
    {
      UniquePointer<filesystem::IFile> settings;
      std::string text(4096, '\0');
      uint64_t got = 0;
      CHECK(fs.open_file(filesystem::layout::kKnowledgeSettings, filesystem::OpenMode::Read, &settings) == filesystem::Status::Ok && settings->read(0, ByteView(reinterpret_cast<uint8_t*>(text.data()), text.size()), &got) == filesystem::Status::Ok);
      CHECK(text.find("\"zoom\": 200") != std::string::npos);
    }
    press(w, 0x27, modifier::kLeftControl);
    CHECK(page.zoom() == 100 && page.page().viewport_width() == css);

    // Bookmarks.
    CHECK(page.navigate(StringView((base + "burns").c_str())));
    ctrl(w, 'd');
    CHECK(bar.find_item("Bookmarks", "Bookmark This Page")->checked());
    ctrl(w, 'b');
    layout_checked(w);
    CHECK(kt::found(a, k, "Burns") && k.results().item_count() == 1);
    CHECK(choose(w, bar, "Edit", "Copy Text of Page"));
    String copied(a);
    CHECK(clipboard.get_text(&copied) && copied.view().contains("running water") && !copied.view().contains("zebrawood"));
    CHECK(choose(w, bar, "View", "Dark Colors") && bar.find_item("View", "Dark Colors")->checked());
    layout_checked(w);
    battery_test::shot(screen, w, "knowledge-dark");
    CHECK(choose(w, bar, "View", "Dark Colors"));
    w.set_focus(&k.results());
    k.results().select_item(0);
    press(w, key::kDelete);
    CHECK(k.results().item_count() == 0 && !bar.find_item("Bookmarks", "Bookmark This Page")->checked());
    ctrl(w, 'b');
    CHECK(k.open_random_page() && page.address().starts_with(StringView(base.c_str())));

    // Deleting asks first, and the safe answer is the default. The library may be the one that is read.
    k.show_page(desktop::KnowledgeWindow::kLibrary);
    layout_checked(w);
    k.list().select_item(kt::row(a, k, "Book of burns_en"));
    w.set_focus(&k.list());
    press(w, key::kDelete);
    CHECK(k.question().showing() && k.question().default_choice() == MessageDialog::Choice::Decline);
    layout_checked(w);
    press(w, key::kEnter);
    CHECK(!k.question().showing() && kt::state(a, k, "Book of burns_en") == "On this computer");
    press(w, key::kDelete);
    k.question().accept_button().click();
    layout_checked(w);
    CHECK(kt::state(a, k, "Book of burns_en") != "On this computer");

    // A newer version is offered, and takes the old one's place.
    books[1].version = "2026-06", books[1].url = knowledge_test::publish(a, server, "plants_en", "2026-06", "plants_en", guide);
    server.files[knowledge::kCollectionsUrl] = knowledge_test::collections("Medicine", books);
    press(w, key::kF1 + 4);
    CHECK(kt::state(a, k, "Book of plants_en") != "On this computer");
    k.list().select_item(kt::row(a, k, "Book of plants_en"));
    CHECK(k.download_button().enabled() && k.open_button().enabled() && k.download_selected() && kt::state(a, k, "Book of plants_en") == "On this computer");

    // The Kiwix library, by what is in the filter box.
    String url(a);
    CHECK(knowledge::library_search_url("gardening", &url));
    server.files[knowledge_test::text_of(url)] = knowledge_test::library({{"garden_en", "2026-02", "Gardening", knowledge_test::publish(a, server, "garden_en", "2026-02", "Gardening", guide), guide.size()}});
    CHECK(k.filter_box().set_text("gardening") && k.ask_kiwix() && kt::row(a, k, "Gardening") >= 0);
    layout_checked(w);
    k.list().select_item(kt::row(a, k, "Gardening"));
    CHECK(k.download_selected() && kt::state(a, k, "Gardening") == "On this computer" && k.filter_box().set_text(""));

    // A file of the user's own, by the dialog, by dropping it here and from the file explorer.
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    for (const char* path : {"/Desktop/Mine.zim", "/Desktop/Other.zim", "/Desktop/Third.zim"})
      CHECK(fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok && f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(guide.data()), guide.size()), &done) == filesystem::Status::Ok);
    f = UniquePointer<filesystem::IFile>();
    const uint32_t before = k.list().item_count();
    press(w, key::kA + 14, modifier::kLeftControl);
    CHECK(d.file_dialog().showing() && d.file_dialog().name_box().set_text("/Desktop/Mine.zim"));
    d.file_dialog().ok_button().click();
    layout_checked(w);
    CHECK(k.list().item_count() == before + 1 && kt::state(a, k, "Field Guide") == "On this computer");
    const Point into = center(k.list());
    CHECK(!w.drop_at(into.x, into.y, "/Desktop/Letter.txt") && w.drop_at(into.x, into.y, "/Desktop/Other.zim") && k.list().item_count() == before + 2);
    CHECK(d.open_path("/Desktop/Third.zim"));
    CHECK(k.list().item_count() == before + 3);

    // The drug labels: downloaded, made into a library while the status line says how far that is, and read like the others.
    label_test::publish(a, server, "2026-12-30", 2, 12);
    k.show_page(desktop::KnowledgeWindow::kLibrary);
    k.list().select_item(kt::row(a, k, "Drug Labels (openFDA)"));
    CHECK(k.download_button().enabled() && k.details().contains("266,000") && k.details().contains("doctor"));
    layout_checked(w);
    battery_test::shot(screen, w, "knowledge-labels-offer");
    CHECK(k.download_selected() && kt::state(a, k, "Drug Labels (openFDA)") == "On this computer");
    k.list().select_item(kt::row(a, k, "Drug Labels (openFDA)"));
    CHECK(k.open_selected());
    layout_checked(w);
    CHECK(page.address().ends_with("/index") && page.page_title() == StringView("Drug labels"));
    battery_test::shot(screen, w, "knowledge-labels");
    CHECK(k.search_box().set_text("nordine receptor"));
    w.set_focus(&k.search_box());
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(k.results().item_count() > 3 && page.page_title().contains("Nordin"));
    battery_test::shot(screen, w, "knowledge-label");
    k.show_page(desktop::KnowledgeWindow::kLibrary);

    // Several at once.
    k.list().select_all();
    CHECK(k.delete_button().enabled() && !k.open_button().enabled());
    CHECK(menus_have_access_keys(k, bar));
    layout_checked(w);
    battery_test::shot(screen, w, "knowledge-many");

    // Tab goes round the page without getting stuck in the page view, whose links it visits on the way.
    k.show_page(desktop::KnowledgeWindow::kRead);
    layout_checked(w);
    w.set_focus(&k.search_box());
    bool inside = false, back = false;
    for (int i = 0; i < 400 && !back; ++i) {
      press(w, key::kTab);
      inside = inside || kt::is_within(page, w.focus());
      back = w.focus() == &k.search_box();
    }
    CHECK(inside && back);

    // Closed and opened again.
    k.close();
    CHECK(!k.manager() && d.open_knowledge() == &k);
    layout_checked(w);
    CHECK(k.library_choice().item_count() >= 6);
  }
  CHECK(a.live == 0);
}
