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

// (included by tests/UiGuideTest.cpp)
// The Bible program (src/Desktop/BibleReader, src/Gui/Controls/ReadingView) on the real desktop with small modules made here: empty at first, modules added
// from the file explorer's way in and replaced, reading by mouse and keyboard, links, every page, searching, notes that save themselves, and everything as
// it was after the window (and the desktop) came back.
#include "../BibleTestModules.hpp"
#include "Desktop/BibleReader.hpp"

namespace bible_ui {

using desktop::BibleReader;

struct Modules {
  TestAllocator& a;
  filesystem::RamFileSystem& files;
  database::sqlite::FileRegistry registry;
  Modules(TestAllocator& a, filesystem::RamFileSystem& files) : a(a), files(files), registry(a) {}
  static std::string path(const std::string& name) { return "/Desktop/Downloads/" + name; }
  void make(const std::string& name, const std::vector<std::string>& statements) {
    database::sqlite::SqliteConnection c(a, registry, &files, 1 << 20);
    CHECK(c.open(path(name).c_str(), true) == database::DbStatus::Ok);
    for (const std::string& s : statements) CHECK(c.execute(s.c_str()) == database::DbStatus::Ok);
  }
};

std::string text_of(TestAllocator& a, const ReadingView& view) {
  String text(a);
  CHECK(view.document().text(&text));
  return std::string(text.view().data(), text.view().size());
}
bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

// The link that reads `shown` (-1: none).
int32_t link_named(const ReadingView& view, const char* shown) {
  static TestAllocator a;
  ControlDescription d(a);
  view.describe(&d);
  for (const ControlDescription::Part& part : d.parts.view())
    if (part.name().equals(shown)) return static_cast<int32_t>(part.key);
  return -1;
}
void click_link(Window& w, ReadingView& view, const char* shown) {
  const int32_t link = link_named(view, shown);
  CHECK(link >= 0);
  if (link < 0) return;
  view.reveal_part(static_cast<uint32_t>(link));
  const Rect2D box = view.link_rect(static_cast<uint32_t>(link));
  const Point at = view.window_origin();
  CHECK(box.width > 4 && view.link_at(box.x + static_cast<int32_t>(box.width) / 2, box.y + static_cast<int32_t>(box.height) / 2) == static_cast<uint32_t>(link));
  CHECK(view.cursor_shape(box.x + 2, box.y + static_cast<int32_t>(box.height) / 2) == CursorShape::Hand);
  click(w, at.x + box.x + static_cast<int32_t>(box.width) / 2, at.y + box.y + static_cast<int32_t>(box.height) / 2);
}

}  // namespace bible_ui

static void ui_guide_bible() {
  namespace bt = bible_ui;
  using bt::BibleReader;
  using bible::Reference;
  using bible::ModuleKind;
  using namespace hardware;
  TestAllocator a;
  {
    Screen screen(a, 1280, 800);
    filesystem::RamFileSystem fs(a);
    for (const char* folder : {"/Desktop", "/Desktop/Documents", "/Desktop/Downloads", "/AppStore"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    bt::Modules modules(a, fs);
    bible_test::make_modules(modules);
    kernel::Clipboard clipboard(a);
    {
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_clipboard(&clipboard);
      d.set_file_system(&fs);
      Window& w = d.window();
      filesystem::DirectoryEntry entry;
      CHECK(fs.stat("/AppStore/Bible", &entry) != filesystem::Status::Ok);   // (nothing is made before the program is used)
      BibleReader* opened = d.open_bible();
      CHECK(opened == &d.bible() && d.open_bible() == opened);               // (one window)
      if (!opened) return;
      BibleReader& m = *opened;
      MenuBar& bar = m.menu_bar();
      layout_checked(w);
      CHECK(standard_menu_order(bar) && menus_have_access_keys(m, bar) && help_menu_ends_in_about(bar, "Bible"));
      CHECK(bar.menu(0)->item(bar.menu(0)->item_count() - 1)->text.view().equals("Exit"));
      CHECK(m.title().equals("Bible"));
      battery_test::shot(screen, w, "bible-empty");

      // Nothing has been added: the window says so, and offers to.
      CHECK(bt::has(bt::text_of(a, m.scripture()), "No Bible has been added yet") && w.focus() == &m.scripture());
      CHECK(!m.search_button().enabled() && !m.remove_button().enabled() && !m.stop_button().enabled());
      bt::click_link(w, m.scripture(), "Add a module...");
      CHECK(d.file_dialog().showing() && d.file_dialog().folder().equals("/Desktop/Downloads"));
      press(w, key::kEscape);
      CHECK(!d.file_dialog().showing());

      // A module opened in the file explorer is added.
      CHECK(d.open_path("/Desktop/Downloads/KJV.bblx"));
      CHECK(m.status().equals("\"KJV.bblx\" was added.") && m.module_box(ModuleKind::Bible).selected_text().equals("King James Version"));
      CHECK(m.title().equals("Genesis 1 - Bible") && m.module_list().item_count() == 1 && m.address_box().text().equals("Genesis 1:1"));
      const std::string genesis = bt::text_of(a, m.scripture());
      CHECK(bt::has(genesis, "1 In the beginning") && bt::has(genesis, "H430") && bt::has(genesis, "2 And the earth"));
      for (const char* name : {"New.bbli", "Henry.cmtx", "Strong.dctx", "Book.topi", "Daily.devx", "New.cmti"}) {
        m.add_module(bt::Modules::path(name).c_str());
        CHECK(!m.question().showing() && !d.notice_dialog().showing());
      }
      CHECK(m.module_list().item_count() == 7);
      layout_checked(w);

      // Something that is no module is refused with the reason.
      battery_test::shot(screen, w, "bible-modules");
      {
        UniquePointer<filesystem::IFile> f;
        uint64_t done = 0;
        CHECK(fs.open_file("/Desktop/Downloads/Bad.bblx", filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok);
        CHECK(f && f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>("not a database"), 14), &done) == filesystem::Status::Ok);
      }
      m.add_module("/Desktop/Downloads/Bad.bblx");
      CHECK(d.notice_dialog().showing() && d.notice_dialog().kind() == NoticeKind::Error && m.module_list().item_count() == 7);
      press(w, key::kEnter);
      CHECK(!d.notice_dialog().showing());
      // One that is there already is only replaced when the user says so; Enter keeps it.
      m.add_module("/Desktop/Downloads/KJV.bblx");
      CHECK(m.question().showing() && m.question().default_choice() == MessageDialog::Choice::Decline);
      press(w, key::kEnter);
      CHECK(!m.question().showing() && m.module_list().item_count() == 7);
      m.add_module("/Desktop/Downloads/KJV.bblx");
      click_center(w, m.question().accept_button());
      CHECK(!m.question().showing() && m.module_list().item_count() == 7 && m.status().equals("\"KJV.bblx\" was added."));

      // Going to a verse by its name; Back and Forward.
      m.module_box(ModuleKind::Bible).set_selected_index(1);
      CHECK(m.module_box(ModuleKind::Bible).selected_text().equals("King James Version"));
      layout_checked(w);
      ctrl(w, 'g');
      CHECK(w.focus() == &m.address_box());
      type_text(w, "jn 3:16");
      press(w, key::kEnter);
      CHECK(m.place() == Reference::to(43, 3, 16) && m.title().equals("John 3 - Bible") && m.address_box().text().equals("John 3:16") && w.focus() == &m.scripture());
      ctrl(w, 'g');
      type_text(w, "Hezekiah 3");
      press(w, key::kEnter);
      CHECK(d.notice_dialog().showing() && m.place() == Reference::to(43, 3, 16));
      press(w, key::kEnter);
      press(w, key::kLeft, modifier::kLeftAlt);
      CHECK(m.place() == Reference::to(1, 1, 1));
      press(w, key::kRight, modifier::kLeftAlt);
      CHECK(m.place() == Reference::to(43, 3, 16));
      tools_look_through(w, bar);
      CHECK(tools_item_enabled(bar, "Go", "Back") && !tools_item_enabled(bar, "Go", "Forward"));
      // Chapters: the next one the Bible has (this one has John 3, then John 11's number as its last).
      press(w, 0x4B, modifier::kLeftControl);
      CHECK(m.place() == Reference::to(43, 2, 1));
      press(w, 0x4E, modifier::kLeftControl);
      CHECK(m.place() == Reference::to(43, 3, 1));

      // The commentary follows the verse that is marked: with the keys, and with a click.
      CHECK(m.go_to(Reference::to(1, 1, 1)));
      m.show_page(BibleReader::kCommentary);
      m.module_box(ModuleKind::Commentary).set_selected_index(0);
      CHECK(m.module_box(ModuleKind::Commentary).selected_text().equals("Henry"));
      std::string comment = bt::text_of(a, m.page_view(BibleReader::kCommentary));
      CHECK(bt::has(comment, "On the first verses") && bt::has(comment, "On chapter one") && bt::has(comment, "On Genesis"));
      w.set_focus(&m.scripture());
      press(w, key::kDown);
      CHECK(m.place() == Reference::to(1, 1, 2) && bt::has(bt::text_of(a, m.page_view(BibleReader::kCommentary)), "On one verse"));
      layout_checked(w);
      {
        const Rect2D box = m.scripture().paragraph_rect(1);
        const Point at = m.scripture().window_origin();
        click(w, at.x + box.x + static_cast<int32_t>(box.width) - 12, at.y + box.y + static_cast<int32_t>(box.height) - 6);
        CHECK(m.place() == Reference::to(1, 1, 1));
      }
      battery_test::shot(screen, w, "bible-genesis");

      // A Strong's number leads to the dictionary: with a click, and with the keys alone.
      bt::click_link(w, m.scripture(), "H430");
      CHECK(m.pages().selected_page() == BibleReader::kDictionary && bt::has(bt::text_of(a, m.page_view(BibleReader::kDictionary)), "elohim"));
      layout_checked(w);
      CHECK(m.topic_list(BibleReader::kDictionary).item_count() == 5);
      m.show_page(BibleReader::kCommentary);
      CHECK(m.go_to(Reference::to(43, 3, 16)));
      w.set_focus(&m.scripture());
      press(w, key::kRight);
      press(w, key::kRight);
      press(w, key::kEnter);
      CHECK(m.pages().selected_page() == BibleReader::kDictionary && bt::has(bt::text_of(a, m.page_view(BibleReader::kDictionary)), "agapao"));
      // Typing narrows the list; Enter shows the first that begins so.
      w.set_focus(&m.look_up_box(BibleReader::kDictionary));
      type_text(w, "aa");
      CHECK(m.topic_list(BibleReader::kDictionary).item_count() == 1);
      press(w, key::kEnter);
      CHECK(bt::has(bt::text_of(a, m.page_view(BibleReader::kDictionary)), "a priest"));
      m.look_up("G9999");
      CHECK(bt::has(bt::text_of(a, m.page_view(BibleReader::kDictionary)), "no entry for \"G9999\""));
      battery_test::shot(screen, w, "bible-dictionary");

      // Topics, the devotional, and the verse in every Bible.
      m.show_page(BibleReader::kTopics);
      CHECK(m.topic_list(BibleReader::kTopics).item_count() == 2);
      m.topic_list(BibleReader::kTopics).select_item(0);
      CHECK(bt::has(bt::text_of(a, m.page_view(BibleReader::kTopics)), "one") || bt::has(bt::text_of(a, m.page_view(BibleReader::kTopics)), "two"));
      m.show_page(BibleReader::kDevotions);
      CHECK(bt::has(bt::text_of(a, m.page_view(BibleReader::kDevotions)), "nothing for this day"));   // (no clock: the first of January)
      layout_checked(w);
      m.show_page(BibleReader::kCompare);
      CHECK(bt::has(bt::text_of(a, m.page_view(BibleReader::kCompare)), "King James Version") && bt::has(bt::text_of(a, m.page_view(BibleReader::kCompare)), "A New Bible") &&
            bt::has(bt::text_of(a, m.page_view(BibleReader::kCompare)), "does not have the verse"));
      layout_checked(w);

      // Searching.
      ctrl(w, 'f');
      CHECK(m.pages().selected_page() == BibleReader::kSearch && w.focus() == &m.search_box() && !m.search_button().enabled());
      type_text(w, "jesus");
      CHECK(m.search_button().enabled());
      press(w, key::kEnter);
      CHECK(m.hit_list().item_count() == 1 && m.status().equals("One verse was found.") && !m.working());
      m.hit_list().select_item(0);
      CHECK(m.place() == Reference::to(43, 11, 35));
      CHECK(m.search_box().set_text("the"));
      m.start_search();
      CHECK(m.hit_list().item_count() >= 3);
      m.search_range_box().set_selected_index(2);
      m.start_search();
      CHECK(m.hit_list().item_count() == 1);
      m.search_range_box().set_selected_index(0);
      layout_checked(w);
      battery_test::shot(screen, w, "bible-search");

      // A note: written, saved by going to another verse, marked in the chapter, and there again.
      CHECK(m.go_to(Reference::to(43, 3, 16)));
      m.show_page(BibleReader::kNotes);
      layout_checked(w);
      w.set_focus(&m.note_editor());
      type_text(w, "The gospel in one verse");
      CHECK(m.note_modified());
      battery_test::shot(screen, w, "bible-note");
      CHECK(m.go_to(Reference::to(43, 3, 17)) && !m.note_modified() && m.note_editor().document().byte_count() == 0);
      CHECK(bt::has(bt::text_of(a, m.scripture()), "[note]"));
      m.show_page(BibleReader::kCommentary);
      bt::click_link(w, m.scripture(), "[note]");
      CHECK(m.pages().selected_page() == BibleReader::kNotes && m.place() == Reference::to(43, 3, 16) && m.note_editor().document().byte_count() == 23);
      w.set_focus(&m.note_editor());
      press(w, 0x4D);
      type_text(w, "!");
      ctrl(w, 's');
      CHECK(!m.note_modified() && m.status().equals("The note was saved."));

      // Copying a verse with where it stands, and the selection.
      ctrl(w, 'c', modifier::kLeftShift);
      if (tools_clipboard(a, clipboard).find("(John") == std::string::npos) printf("  copied: %s\n", tools_clipboard(a, clipboard).c_str());
      CHECK(tools_clipboard(a, clipboard) == "For God so loved the world (John 3:16, KJV)");
      w.set_focus(&m.scripture());
      ctrl(w, 'a');
      ctrl(w, 'c');
      CHECK(bt::has(tools_clipboard(a, clipboard), "John 3") && bt::has(tools_clipboard(a, clipboard), "so loved"));
      press(w, key::kEscape);
      CHECK(!m.scripture().has_selection());

      // Without the Strong's numbers; larger; smaller than its least.
      CHECK(choose(w, bar, "View", "Strong's Numbers") && !bt::has(bt::text_of(a, m.scripture()), "G2316"));
      CHECK(choose(w, bar, "View", "Strong's Numbers") && bt::has(bt::text_of(a, m.scripture()), "G2316"));
      press(w, 0x2E, modifier::kLeftControl);
      CHECK(m.scripture().zoom() == 110);
      m.set_zoom(5);
      CHECK(m.scripture().zoom() == 50);
      m.set_zoom(5000);
      CHECK(m.scripture().zoom() == 300);
      layout_checked(w);
      m.set_zoom(120);

      // The Bible's own notes, and a Bible in another markup.
      m.module_box(ModuleKind::Bible).set_selected_index(0);
      CHECK(m.module_box(ModuleKind::Bible).selected_text().equals("A New Bible"));
      CHECK(m.go_to(Reference::to(43, 1, 1)) && bt::has(bt::text_of(a, m.scripture()), "In the beginning was the Word"));
      CHECK(m.scripture().link_count() == 1);
      m.scripture().follow(0);
      CHECK(d.notice_dialog().showing() && d.notice_dialog().message().equals("Or Logos") && d.notice_dialog().title().equals("Note on John 1"));
      press(w, key::kEnter);
      CHECK(m.go_to(Reference::to(1, 1, 1)) && bt::has(bt::text_of(a, m.scripture()), "does not have the chapter"));
      CHECK(m.go_to(Reference::to(43, 1, 1)));

      // A module is removed after a question, also one that is open.
      m.show_page(BibleReader::kModules);
      for (uint32_t i = 0; i < m.module_list().item_count(); ++i) {
        String file(a);
        if (m.module_list().item_text(i, 2, &file) && file.view().equals("New.bbli")) m.module_list().select_item(static_cast<int32_t>(i));
      }
      CHECK(bt::has(bt::text_of(a, m.page_view(BibleReader::kModules)), "A New Bible"));
      layout_checked(w);
      battery_test::shot(screen, w, "bible-remove");
      right_click(w, center(m.module_list()).x, m.module_list().window_origin().y + 30);
      CHECK(w.popup() != nullptr);
      w.close_popup();
      click_center(w, m.remove_button());
      CHECK(m.question().showing() && m.question().default_choice() == MessageDialog::Choice::Decline);
      press(w, key::kEscape);
      CHECK(m.module_list().item_count() == 7);
      click_center(w, m.remove_button());
      click_center(w, m.question().accept_button());
      CHECK(m.module_list().item_count() == 6 && fs.stat("/AppStore/Bible/Modules/New.bbli", &entry) == filesystem::Status::NotFound);
      CHECK(m.module_box(ModuleKind::Bible).selected_text().equals("King James Version") && bt::has(bt::text_of(a, m.scripture()), "John 1"));
      CHECK(fs.stat("/Desktop/Downloads/New.bbli", &entry) == filesystem::Status::Ok);   // (the user's own copy is not touched)

      // Closing saves the note and the place.
      CHECK(m.go_to(Reference::to(43, 3, 17)));
      m.show_page(BibleReader::kNotes);
      w.set_focus(&m.note_editor());
      type_text(w, "Not to condemn");
      m.close();
      CHECK(!m.manager() && !m.note_modified());
    }
    {
      // Another day.
      desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
      d.set_clipboard(&clipboard);
      d.set_file_system(&fs);
      BibleReader* m = d.open_bible();
      CHECK(m && m->place() == Reference::to(43, 3, 17) && m->scripture().zoom() == 120 && m->module_box(ModuleKind::Bible).selected_text().equals("King James Version"));
      if (!m) return;
      m->show_page(BibleReader::kNotes);
      String note(a);
      CHECK(m->note_editor().document().text(&note) && note.view().equals("Not to condemn"));
      layout_checked(d.window());
      battery_test::shot(screen, d.window(), "bible-again");
      // The file system goes away: the window lets go of everything.
      d.set_file_system(nullptr);
      CHECK(bt::has(bt::text_of(a, m->scripture()), "no disk is ready") && !m->go_to(Reference::to(1, 1, 1)));
    }
  }
  CHECK(a.live == 0);
}
