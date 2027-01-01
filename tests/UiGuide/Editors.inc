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
// The document applications: the text editor, Paint, the spreadsheet and the Database window.
#include "Desktop/DatabaseQuery.hpp"
#include "Desktop/FileDialog.hpp"
#include "Desktop/Notepad.hpp"
#include "Desktop/Paint.hpp"
#include "Desktop/Spreadsheet.hpp"
#include "Desktop/WordProcessor.hpp"
#include "Desktop/AudioEditor.hpp"
#include "Desktop/ModelEditor.hpp"
#include "Desktop/Presenter.hpp"
#include "Desktop/VideoEditor.hpp"

// "<Type> <number> - <Application>": the title of a document that has no file yet (7.1).
static bool editors_new_title(StringView title, const char* type, const char* application) {
  const std::string t(title.data(), title.size()), head = std::string(type) + " ", tail = std::string(" - ") + application;
  if (t.size() <= head.size() + tail.size() || t.compare(0, head.size(), head) != 0 || t.compare(t.size() - tail.size(), tail.size(), tail) != 0) return false;
  for (size_t i = head.size(); i < t.size() - tail.size(); ++i)
    if (t[i] < '0' || t[i] > '9') return false;
  return true;
}
static void editors_make_file(filesystem::RamFileSystem& fs, const char* path, const char* text) {
  UniquePointer<filesystem::IFile> file;
  uint64_t written = 0;
  if (fs.open_file(path, filesystem::OpenMode::CreateTruncate, &file) == filesystem::Status::Ok)
    file->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(text), strlen(text)), &written);
}
static bool editors_item_enabled(MenuBar& bar, const char* menu, const char* item) {
  const MenuItem* i = bar.find_item(menu, item);
  return i && i->enabled();
}

// --- Word processor ------------------------------------------------------------------------------------------------------------------------
static void ui_guide_word_processor() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    kernel::Clipboard cb(a);
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    {
      desktop::WordProcessor wp(a);
      wp.set_notices(&notices);
      CHECK(mgr.add_window(&wp));
      layout_checked(w);
      MenuBar& bar = wp.menu_bar();
      // The title names the document first; the menus are the standard ones in the standard order, each with access keys, ending in Help > About.
      CHECK(editors_new_title(wp.title(), "Document", "Word Processor"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(wp, bar) && help_menu_ends_in_about(bar, "Word Processor"));
      CHECK(bar.find_item("File", "Exit") && !bar.find_item("File", "Close"));
      Menu* edit = bar.menu(1);
      CHECK(edit->item(0)->text.view().equals("Undo") && edit->item(1)->text.view().equals("Redo") && bar.find_item("Edit", "Delete")->shortcut.view().equals("Del"));
      // Commands that need more input end in "...", the others do not.
      CHECK(bar.find_item("File", "Open...") && bar.find_item("File", "Save As...") && bar.find_item("File", "Print...") && bar.find_item("Edit", "Find...") &&
            bar.find_item("Edit", "Replace...") && bar.find_item("Format", "Text Color...") && bar.find_item("File", "Save") && bar.find_item("Tools", "Word Count"));
      // What cannot work is disabled, not answered with a message.
      bar.open_menu(1);
      w.close_popup();
      CHECK(!editors_item_enabled(bar, "Edit", "Undo") && !editors_item_enabled(bar, "Edit", "Redo") && !editors_item_enabled(bar, "Edit", "Cut") && !editors_item_enabled(bar, "Edit", "Copy") &&
            !editors_item_enabled(bar, "Edit", "Delete") && !editors_item_enabled(bar, "Edit", "Paste") && !editors_item_enabled(bar, "Edit", "Find Next"));
      CHECK(!choose(w, bar, "File", "Open...") && !choose(w, bar, "File", "Save As...") && !choose(w, bar, "File", "Print...") && !choose(w, bar, "Format", "Text Color...") && !notices.showing());
      // (no proofing service in this test: there is nothing to check with, and the items say so by being grey)
      CHECK(!editors_item_enabled(bar, "Tools", "Check Spelling") && !editors_item_enabled(bar, "Tools", "Check Grammar"));
      ctrl(w, 'o');
      CHECK(!notices.showing() && !dlg.showing());
      wp.set_file_system(&fs);
      wp.set_file_dialog(&dlg);
      // Everything on the format bar is in a menu too, under the name the bar's button has.
      for (uint32_t i = 0; i < desktop::WordProcessor::kToolCount; ++i) {
        ToolButton& tool = wp.tool(static_cast<ToolGlyph>(i));
        const std::string name(tool.name().data(), tool.name().size());
        CHECK(!name.empty() && (bar.find_item("Format", name.c_str()) || bar.find_item("Paragraph", name.c_str())));
      }
      // The keyboard alone: type, undo and redo from the menu, and the format bar's buttons take the keyboard and Space.
      w.set_focus(&wp.view());
      type_text(w, "hello");
      CHECK(choose(w, bar, "Edit", "Undo") && wp.view().document().byte_count() == 0 && choose(w, bar, "Edit", "Redo") && wp.view().document().byte_count() == 5);
      w.set_focus(&wp.tool(ToolGlyph::Bold));
      CHECK(wp.status_label().text().equals("Bold (Ctrl+B)"));
      press(w, key::kSpace);
      CHECK(wp.view().text_style().bold() && wp.view().focused());
      alt(w, 'f');
      CHECK(bar.open_menu_index() == 0);
      press(w, key::kEscape);
      CHECK(bar.open_menu_index() == -1);
      // The find bar: its buttons are disabled while there is nothing to look for, Esc puts it away.
      ctrl(w, 'h');
      CHECK(wp.find_bar().visible() && wp.find_box().focused() && !wp.find_next_button().enabled() && !wp.replace_button().enabled() && !wp.replace_all_button().enabled());
      type_text(w, "zzz");
      CHECK(wp.find_next_button().enabled());
      press(w, key::kEnter);
      CHECK(wp.status_label().text().equals("\"zzz\" was not found.") && !notices.showing());
      press(w, key::kEscape);
      CHECK(!wp.find_bar().visible() && wp.view().focused());
      // New with unsaved changes asks Save / Don't Save / Cancel; Esc leaves everything as it was.
      gui::MessageDialog& ask = wp.save_question();
      CHECK(choose(w, bar, "File", "New") && ask.showing() && wp.view().document().byte_count() == 5);
      CHECK(ask.accept_button().text().equals("Save") && ask.alternate_button().text().equals("Don't Save") && ask.decline_button().text().equals("Cancel"));
      press(w, key::kEscape);
      CHECK(!ask.showing() && wp.view().modified());
      // Save needs a name first: Save As offers the document's name as a Word document (the format of a new document).
      ctrl(w, 's');
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.title().equals("Save As") && dlg.name_box().text().substr(dlg.name_box().text().size() - 5).equals(".docx"));
      dlg.name_box().set_text("memo.docx");
      dlg.ok_button().click();
      CHECK(wp.title().equals("memo.docx - Word Processor") && wp.status_label().text().equals("Saved \"memo.docx\".") && !wp.view().modified());
      // Messages are whole sentences that name the document and say what to do.
      CHECK(!wp.open_file("/gone.rtf") && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"gone.rtf\" could not be opened. It is no longer there. It may have been moved, renamed or deleted."));
      notices.ok_button().click();
      CHECK(choose(w, bar, "Help", "About Word Processor") && notices.showing() && notices.kind() == NoticeKind::Information && notices.title().equals("About Word Processor"));
      notices.ok_button().click();
      // Closing with unsaved changes asks; Cancel keeps the frame, Don't Save closes it.
      w.set_focus(&wp.view());
      type_text(w, "z");
      wp.close();
      CHECK(wp.manager() == &mgr && ask.showing());
      press(w, key::kEscape);
      CHECK(wp.manager() == &mgr && !ask.showing());
      CHECK(choose(w, bar, "File", "Exit") && ask.showing());
      ask.alternate_button().click();
      CHECK(wp.manager() == nullptr);
    }
  }
  CHECK(a.live == 0);
}

// --- Presenter ----------------------------------------------------------------------------------------------------------------------------
static void ui_guide_presenter() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    kernel::Clipboard cb(a);
    Screen screen(a, 1100, 760);
    Theme theme;
    Window w(a, screen.renderer, theme, {1100, 760});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    {
      desktop::Presenter app(a);
      app.set_notices(&notices);
      CHECK(mgr.add_window(&app));
      layout_checked(w);
      MenuBar& bar = app.menu_bar();
      const presentation::Deck& deck = app.deck();
      // The title names the presentation first; the menus are the standard ones in the standard order, each with access keys, ending in Help > About.
      CHECK(editors_new_title(app.title(), "Presentation", "Presenter"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(app, bar) && help_menu_ends_in_about(bar, "Presenter"));
      CHECK(bar.find_item("File", "Exit") && !bar.find_item("File", "Close"));
      Menu* edit = bar.menu(1);
      CHECK(edit->item(0)->text.view().equals("Undo") && edit->item(1)->text.view().equals("Redo") && bar.find_item("Edit", "Delete")->shortcut.view().equals("Del"));
      // Commands that need more input end in "...", the others do not.
      CHECK(bar.find_item("File", "Open...") && bar.find_item("File", "Save As...") && bar.find_item("File", "Print...") && bar.find_item("Insert", "Picture...") &&
            bar.find_item("Format", "Text Color...") && bar.find_item("Shape", "Fill Color...") && bar.find_item("Shape", "Line Color...") && bar.find_item("Slide", "Background Color...") &&
            bar.find_item("File", "Save") && bar.find_item("Insert", "New Slide") && bar.find_item("Slide", "Delete Slide") && bar.find_item("Slide Show", "Start from Beginning"));
      // What cannot work is disabled, not answered with a message.
      bar.open_menu(1);
      w.close_popup();
      CHECK(!editors_item_enabled(bar, "Edit", "Undo") && !editors_item_enabled(bar, "Edit", "Redo") && !editors_item_enabled(bar, "Edit", "Cut") && !editors_item_enabled(bar, "Edit", "Copy") &&
            !editors_item_enabled(bar, "Edit", "Delete") && !editors_item_enabled(bar, "Edit", "Duplicate") && !editors_item_enabled(bar, "Slide", "Delete Slide") &&
            !editors_item_enabled(bar, "Format", "Bold") && !editors_item_enabled(bar, "Paragraph", "Center") && !editors_item_enabled(bar, "Shape", "No Fill") &&
            !editors_item_enabled(bar, "Shape", "Bring to Front"));
      CHECK(!choose(w, bar, "File", "Open...") && !choose(w, bar, "File", "Save As...") && !choose(w, bar, "File", "Print...") && !choose(w, bar, "Format", "Text Color...") &&
            !choose(w, bar, "Shape", "Fill Color...") && !choose(w, bar, "Slide", "Background Color...") && !choose(w, bar, "Insert", "Picture...") && !notices.showing());
      ctrl(w, 'o');
      CHECK(!notices.showing() && !dlg.showing());
      app.set_file_system(&fs);
      app.set_file_dialog(&dlg);
      // Everything on the tool bar is in a menu too, under the name the bar's button has.
      for (uint32_t i = 0; i < desktop::Presenter::kToolCount; ++i) {
        ToolButton& tool = app.tool(i);
        const std::string name(tool.name().data(), tool.name().size());
        CHECK(!name.empty() && (bar.find_item("Insert", name.c_str()) || bar.find_item("Format", name.c_str()) || bar.find_item("Paragraph", name.c_str()) || bar.find_item("Slide Show", name.c_str())));
      }
      // The keyboard alone: the slide has the keyboard to start with; Tab picks a shape, typing goes into it, the menus undo and redo it.
      CHECK(app.view().focused());
      press(w, key::kTab);
      type_text(w, "hello");
      CHECK(deck.slide(0).shape(0).text.byte_count() == 5 && choose(w, bar, "Edit", "Undo") && deck.slide(0).shape(0).text.byte_count() == 0 && choose(w, bar, "Edit", "Redo") &&
            deck.slide(0).shape(0).text.byte_count() == 5);
      // The tool bar's buttons take the keyboard and Space, say what they are in the status bar, and give the keyboard back to the slide.
      w.set_focus(&app.tool(ToolGlyph::Bold));
      CHECK(app.status_label().text().equals("Bold (Ctrl+B)"));
      press(w, key::kSpace);
      CHECK(app.view().text_style().bold() && app.view().focused());
      w.set_focus(&app.tool(ToolGlyph::NewSlide));
      CHECK(app.status_label().text().equals("New Slide (Ctrl+M)"));
      press(w, key::kSpace);
      CHECK(deck.slide_count() == 2 && app.view().slide_index() == 1);
      alt(w, 'f');
      CHECK(bar.open_menu_index() == 0);
      press(w, key::kEscape);
      CHECK(bar.open_menu_index() == -1);
      // Deleting a slide does not ask: the status bar says that Undo brings it back, and it does.
      CHECK(choose(w, bar, "Slide", "Delete Slide") && deck.slide_count() == 1 && !notices.showing() && app.status_label().text().equals("Deleted the slide. Undo brings it back."));
      CHECK(choose(w, bar, "Edit", "Undo") && deck.slide_count() == 2);
      // The slide show needs no mouse either: F5 starts it, Esc ends it and the window is as it was.
      press(w, key::kF1 + 4);
      CHECK(app.showing_slides() && app.show().focused());
      press(w, key::kEscape);
      CHECK(!app.showing_slides() && app.view().focused() && bar.visible());
      // New with unsaved changes asks Save / Don't Save / Cancel; Esc leaves everything as it was.
      gui::MessageDialog& ask = app.save_question();
      CHECK(choose(w, bar, "File", "New") && ask.showing() && deck.slide_count() == 2);
      CHECK(ask.accept_button().text().equals("Save") && ask.alternate_button().text().equals("Don't Save") && ask.decline_button().text().equals("Cancel"));
      press(w, key::kEscape);
      CHECK(!ask.showing() && app.modified());
      // Save needs a name first: Save As offers the presentation's name as a PowerPoint file.
      ctrl(w, 's');
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.title().equals("Save As") && dlg.name_box().text().substr(dlg.name_box().text().size() - 5).equals(".pptx"));
      dlg.name_box().set_text("talk.pptx");
      dlg.ok_button().click();
      CHECK(app.title().equals("talk.pptx - Presenter") && app.status_label().text().equals("Saved \"talk.pptx\".") && !app.modified());
      // Messages are whole sentences that name the file and say what to do.
      CHECK(!app.open_file("/gone.pptx") && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"gone.pptx\" could not be opened. It is no longer there. It may have been moved, renamed or deleted."));
      notices.ok_button().click();
      CHECK(choose(w, bar, "Help", "About Presenter") && notices.showing() && notices.kind() == NoticeKind::Information && notices.title().equals("About Presenter"));
      notices.ok_button().click();
      // Closing with unsaved changes asks; Cancel keeps the frame, Don't Save closes it.
      w.set_focus(&app.view());
      CHECK(choose(w, bar, "Insert", "Rectangle") && app.modified());
      app.close();
      CHECK(app.manager() == &mgr && ask.showing());
      press(w, key::kEscape);
      CHECK(app.manager() == &mgr && !ask.showing());
      CHECK(choose(w, bar, "File", "Exit") && ask.showing());
      ask.alternate_button().click();
      CHECK(app.manager() == nullptr);
    }
  }
  CHECK(a.live == 0);
}

static void ui_guide_video_editor() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    kernel::Clipboard cb(a);
    Screen screen(a, 1280, 800);
    Theme theme;
    Window w(a, screen.renderer, theme, {1280, 800});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    {
      desktop::VideoEditor app(a);
      app.set_notices(&notices);
      CHECK(mgr.add_window(&app));
      layout_checked(w);
      MenuBar& bar = app.menu_bar();
      const videoedit::Project& project = app.project();
      // The title names the project first; the menus are the standard ones in the standard order, each with access keys, ending in Help > About.
      CHECK(editors_new_title(app.title(), "Project", "Video Editor"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(app, bar) && help_menu_ends_in_about(bar, "Video Editor"));
      CHECK(bar.find_item("File", "Exit") && !bar.find_item("File", "Close"));
      Menu* edit = bar.menu(1);
      CHECK(edit->item(0)->text.view().equals("Undo") && edit->item(1)->text.view().equals("Redo") && bar.find_item("Edit", "Delete")->shortcut.view().equals("Del"));
      // Commands that need more input end in "...", the others do not.
      CHECK(bar.find_item("File", "Open...") && bar.find_item("File", "Save As...") && bar.find_item("File", "Export...") && bar.find_item("Media", "Add Media...") &&
            bar.find_item("Media", "New Title...") && bar.find_item("Media", "New Color Clip...") && bar.find_item("File", "Save") && bar.find_item("Clip", "Split Clip") &&
            bar.find_item("Timeline", "Add Video Track"));
      // What cannot work is disabled, not answered with a message.
      bar.open_menu(1);
      w.close_popup();
      CHECK(!editors_item_enabled(bar, "Edit", "Undo") && !editors_item_enabled(bar, "Edit", "Redo") && !editors_item_enabled(bar, "Edit", "Cut") && !editors_item_enabled(bar, "Edit", "Copy") &&
            !editors_item_enabled(bar, "Edit", "Paste") && !editors_item_enabled(bar, "Edit", "Delete") && !editors_item_enabled(bar, "Clip", "Split Clip") &&
            !editors_item_enabled(bar, "File", "Export...") && !editors_item_enabled(bar, "File", "Stop Export") && !editors_item_enabled(bar, "Timeline", "Play") &&
            !editors_item_enabled(bar, "Media", "Rename") && !editors_item_enabled(bar, "Media", "Remove from Project"));
      CHECK(!choose(w, bar, "File", "Open...") && !choose(w, bar, "File", "Save As...") && !choose(w, bar, "Media", "Add Media...") && !choose(w, bar, "File", "Export...") && !notices.showing());
      ctrl(w, 'o');
      CHECK(!notices.showing() && !dlg.showing());
      app.set_file_system(&fs);
      app.set_file_dialog(&dlg);
      // Everything on the tool bar is in a menu too, under the name the bar's button has (with "..." when it asks for more).
      for (uint32_t i = 0; i < desktop::VideoEditor::kToolCount; ++i) {
        ToolButton& tool = app.tool(i);
        const std::string name(tool.name().data(), tool.name().size());
        const std::string more = name + "...";
        bool found = false;
        for (uint32_t m = 0; m < bar.menu_count(); ++m) {
          const StringView title = bar.menu(m)->title();
          const std::string menu(title.data(), title.size());
          found |= bar.find_item(menu.c_str(), name.c_str()) != nullptr || bar.find_item(menu.c_str(), more.c_str()) != nullptr;
        }
        CHECK(!name.empty() && found);
      }
      // The keyboard alone: the timeline has the keyboard to start with; tracks are added and removed from the menus, and undone.
      CHECK(app.timeline().focused());
      const uint32_t tracks = project.track_count();
      CHECK(choose(w, bar, "Timeline", "Add Video Track") && project.track_count() == tracks + 1 && app.modified());
      ctrl(w, 'z');
      CHECK(project.track_count() == tracks);
      CHECK(choose(w, bar, "Edit", "Redo") && project.track_count() == tracks + 1);
      // Removing a track does not ask: the status bar says that Undo brings it back.
      CHECK(choose(w, bar, "Timeline", "Remove Track") && project.track_count() == tracks && !notices.showing());
      // The tool bar's buttons take the keyboard and Space, say what they are in the status bar, and give the keyboard back to the timeline.
      w.set_focus(&app.tool(ToolGlyph::GoToEnd));
      CHECK(app.status_label().text().equals("Go to End (End)"));
      press(w, key::kSpace);
      CHECK(app.timeline().focused());
      alt(w, 'f');
      CHECK(bar.open_menu_index() == 0);
      press(w, key::kEscape);
      CHECK(bar.open_menu_index() == -1);
      // F6 goes around the parts of the window: the bin, the timeline, the properties, the tool bar.
      press(w, key::kF1 + 5);
      CHECK(app.bin().focused() || app.timeline().focused() || app.property(0).focused() || app.tool(0).focused());
      // New with unsaved changes asks Save / Don't Save / Cancel; Esc leaves everything as it was.
      gui::MessageDialog& ask = app.save_question();
      CHECK(choose(w, bar, "File", "New") && ask.showing());
      CHECK(ask.accept_button().text().equals("Save") && ask.alternate_button().text().equals("Don't Save") && ask.decline_button().text().equals("Cancel"));
      press(w, key::kEscape);
      CHECK(!ask.showing() && app.modified());
      // Save needs a name first: Save As offers the project's name as a .tcvideo file.
      ctrl(w, 's');
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.title().equals("Save As") && dlg.name_box().text().substr(dlg.name_box().text().size() - 8).equals(".tcvideo"));
      dlg.name_box().set_text("holiday.tcvideo");
      dlg.ok_button().click();
      CHECK(app.title().equals("holiday.tcvideo - Video Editor") && app.status_label().text().equals("Saved \"holiday.tcvideo\".") && !app.modified());
      // Messages are whole sentences that name the file and say what to do.
      CHECK(!app.open_file("/gone.tcvideo") && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"gone.tcvideo\" could not be opened. It is no longer there. It may have been moved, renamed or deleted."));
      notices.ok_button().click();
      CHECK(choose(w, bar, "Help", "About Video Editor") && notices.showing() && notices.kind() == NoticeKind::Information && notices.title().equals("About Video Editor"));
      notices.ok_button().click();
      // Closing with unsaved changes asks; Cancel keeps the frame, Don't Save closes it.
      CHECK(choose(w, bar, "Timeline", "Add Audio Track") && app.modified());
      app.close();
      CHECK(app.manager() == &mgr && ask.showing());
      press(w, key::kEscape);
      CHECK(app.manager() == &mgr && !ask.showing());
      CHECK(choose(w, bar, "File", "Exit") && ask.showing());
      ask.alternate_button().click();
      CHECK(app.manager() == nullptr);
    }
  }
  CHECK(a.live == 0);
}

static void ui_guide_model_editor() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    kernel::Clipboard cb(a);
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    {
      desktop::ModelEditor app(a);
      app.set_notices(&notices);
      CHECK(mgr.add_window(&app));
      layout_checked(w);
      MenuBar& bar = app.menu_bar();
      model3d::Scene& scene = app.scene();
      CHECK(desktop::ModelEditor::is_model_name("a/b.TC3D") && desktop::ModelEditor::is_model_name("x.obj") && desktop::ModelEditor::is_model_name("x.stl") &&
            desktop::ModelEditor::is_model_name("x.ply") && desktop::ModelEditor::is_model_name("x.gltf") && desktop::ModelEditor::is_model_name("x.glb") &&
            desktop::ModelEditor::is_model_name("x.dae") && desktop::ModelEditor::is_model_name("x.x3d") && desktop::ModelEditor::is_model_name("x.3mf") &&
            !desktop::ModelEditor::is_model_name("x.txt") && !desktop::ModelEditor::is_model_name("x.fbx"));
      // The title names the model first; the menus are the standard ones in the standard order, each with access keys, ending in Help > About.
      CHECK(editors_new_title(app.title(), "Model", "3D Editor"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(app, bar) && help_menu_ends_in_about(bar, "3D Editor"));
      CHECK(bar.find_item("File", "Exit") && !bar.find_item("File", "Close"));
      Menu* edit = bar.menu(1);
      CHECK(edit->item(0)->text.view().equals("Undo") && edit->item(1)->text.view().equals("Redo") && bar.find_item("Edit", "Delete")->shortcut.view().equals("Del"));
      // Commands that need more input end in "...", the others do not.
      CHECK(bar.find_item("File", "Open...") && bar.find_item("File", "Save As...") && bar.find_item("File", "Save") &&
            bar.find_item("Add", "Cube") && bar.find_item("Object", "Reset Transform") && bar.find_item("Tools", "Move") &&
            bar.find_item("View", "Frame All") && bar.find_item("Edit", "Duplicate") && bar.find_item("Help", "About 3D Editor"));
      // What cannot work is disabled, not answered with a message.
      bar.open_menu(1);
      w.close_popup();
      CHECK(!editors_item_enabled(bar, "Edit", "Undo") && !editors_item_enabled(bar, "Edit", "Redo"));
      CHECK(!editors_item_enabled(bar, "File", "Open...") && !editors_item_enabled(bar, "File", "Save As...") &&
            !editors_item_enabled(bar, "File", "Save"));
      CHECK(!choose(w, bar, "File", "Open...") && !choose(w, bar, "File", "Save As...") && !choose(w, bar, "Edit", "Undo") && !notices.showing());
      alt(w, 'f');
      CHECK(bar.open_menu_index() == 0);
      press(w, key::kEscape);
      CHECK(bar.open_menu_index() == -1);
      app.set_file_system(&fs);
      app.set_file_dialog(&dlg);
      bar.open_menu(0);
      w.close_popup();
      CHECK(editors_item_enabled(bar, "File", "Open...") && editors_item_enabled(bar, "File", "Save As...") && editors_item_enabled(bar, "File", "Save"));
      CHECK(editors_item_enabled(bar, "Edit", "Delete") && editors_item_enabled(bar, "Edit", "Duplicate") && editors_item_enabled(bar, "Edit", "Deselect") &&
            editors_item_enabled(bar, "Object", "Reset Transform"));
      CHECK(choose(w, bar, "Edit", "Deselect") && scene.selected_index() == -1);
      bar.open_menu(1);
      w.close_popup();
      CHECK(!editors_item_enabled(bar, "Edit", "Delete") && !editors_item_enabled(bar, "Edit", "Duplicate") &&
            !editors_item_enabled(bar, "Edit", "Deselect") && !editors_item_enabled(bar, "Object", "Reset Transform"));
      CHECK(!choose(w, bar, "Edit", "Delete") && !choose(w, bar, "Object", "Reset Transform") && !notices.showing());
      // Every tool of the strip is a menu command too, and the tool in use has the check mark.
      const char* tool_names[] = {"Select", "Move", "Rotate", "Scale"};
      CHECK(app.tools().tool_count() == 4);
      for (uint32_t i = 0; i < app.tools().tool_count(); ++i)
        CHECK(app.tools().tool_name(i).equals(tool_names[i]) && bar.find_item("Tools", tool_names[i]));
      CHECK(choose(w, bar, "Tools", "Rotate") && app.viewport().tool() == ViewportTool::Rotate && app.tools().selected_tool() == 2);
      bar.open_menu(5);
      w.close_popup();
      CHECK(bar.find_item("Tools", "Rotate")->checked() && !bar.find_item("Tools", "Select")->checked());
      // G, R and S pick a tool while the view has the focus.
      w.set_focus(&app.viewport());
      press(w, key::kA + 6);   // G
      CHECK(app.viewport().tool() == ViewportTool::Move && app.tools().selected_tool() == 1 && app.status_label().text().first(10).equals("Move tool:"));
      press(w, key::kA + 17);  // R
      CHECK(app.viewport().tool() == ViewportTool::Rotate && app.tools().selected_tool() == 2);
      press(w, key::kA + 18);  // S
      CHECK(app.viewport().tool() == ViewportTool::Scale && app.tools().selected_tool() == 3);
      CHECK(choose(w, bar, "Tools", "Select") && app.viewport().tool() == ViewportTool::Select);
      // View presets and Wireframe show a check mark when they are in effect.
      CHECK(choose(w, bar, "View", "Top") && app.viewport().view_preset() == ViewPreset::Top);
      bar.open_menu(2);
      w.close_popup();
      CHECK(bar.find_item("View", "Top")->checked() && !bar.find_item("View", "Perspective")->checked());
      CHECK(choose(w, bar, "View", "Wireframe") && app.viewport().wireframe());
      bar.open_menu(2);
      w.close_popup();
      CHECK(bar.find_item("View", "Wireframe")->checked());
      CHECK(choose(w, bar, "View", "Perspective") && app.viewport().view_preset() == ViewPreset::Perspective);
      // Add, duplicate, delete, undo and redo from the menus and the keyboard.
      CHECK(choose(w, bar, "Add", "Cube") && scene.object_count() == 2 && app.modified() && scene.selected_index() == 1 &&
            app.status_label().text().equals("Added Cube.001."));
      ctrl(w, 'z');
      CHECK(scene.object_count() == 1 && scene.selected_index() == -1);
      ctrl(w, 'y');
      CHECK(scene.object_count() == 2 && scene.selected_index() == 1);
      ctrl(w, 'd');
      CHECK(scene.object_count() == 3 && scene.selected_object()->name.view().equals("Cube.001.001"));
      CHECK(choose(w, bar, "Edit", "Delete") && scene.object_count() == 2 && app.status_label().text().equals("Deleted the object."));
      CHECK(choose(w, bar, "Edit", "Undo") && scene.object_count() == 3);
      // New with unsaved changes asks Save / Don't Save / Cancel; Esc leaves everything as it was.
      gui::MessageDialog& ask = app.save_question();
      CHECK(choose(w, bar, "File", "New") && ask.showing() && scene.object_count() == 3 && !notices.showing());
      CHECK(ask.accept_button().text().equals("Save") && ask.alternate_button().text().equals("Don't Save") && ask.decline_button().text().equals("Cancel"));
      press(w, key::kEscape);
      CHECK(!ask.showing() && app.modified() && scene.object_count() == 3);
      // Save needs a name first: Save As offers the model's name as a .tc3d project.
      ctrl(w, 's');
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.title().equals("Save As") &&
            dlg.name_box().text().first(6).equals("Model ") && dlg.name_box().text().ends_with(".tc3d"));
      // The dialog offers a filter for every model format.
      gui::DropDown& types = dlg.type_box();
      CHECK(types.item_count() == 10);
      CHECK(types.item(0).equals("3D Models") && types.item(1).equals("3D Editor Projects") && types.item(2).equals("Wavefront OBJ") &&
            types.item(3).equals("STL Models") && types.item(4).equals("PLY Models") && types.item(5).equals("glTF Models") &&
            types.item(6).equals("COLLADA Models") && types.item(7).equals("X3D Models") && types.item(8).equals("3MF Models") &&
            types.item(9).equals("All Files"));
      dlg.name_box().set_text("scene.tc3d");
      dlg.ok_button().click();
      CHECK(app.title().equals("scene.tc3d - 3D Editor") && app.status_label().text().equals("Saved \"scene.tc3d\".") && !app.modified());
      const std::string project_path(app.path().data(), app.path().size());
      CHECK(StringView(project_path.data(), project_path.size()).ends_with(".tc3d"));
      // The Open dialog has the same filters.
      CHECK(choose(w, bar, "File", "Open...") && dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Open && dlg.type_box().item_count() == 10 &&
            dlg.type_box().item(0).equals("3D Models") && dlg.type_box().item(5).equals("glTF Models") &&
            dlg.type_box().item(7).equals("X3D Models") && dlg.type_box().item(8).equals("3MF Models"));
      dlg.cancel_button().click();
      CHECK(!dlg.showing());
      // Messages are whole sentences that name the file and say what to do.
      CHECK(!app.open_file("/gone.tc3d") && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"gone.tc3d\" could not be opened. It is no longer there. It may have been moved, renamed or deleted."));
      notices.ok_button().click();
      CHECK(choose(w, bar, "Help", "About 3D Editor") && notices.showing() && notices.kind() == NoticeKind::Information &&
            notices.title().equals("About 3D Editor"));
      notices.ok_button().click();
      // The chosen filter gives a name without an extension its extension.
      CHECK(choose(w, bar, "File", "Save As...") && dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save);
      dlg.type_box().choose(8);
      dlg.name_box().set_text("/filtered");
      dlg.ok_button().click();
      CHECK(!dlg.showing() && app.path().equals("/filtered.3mf") && !app.modified());
      // Every format saves and opens through the file system; STL and PLY combine the objects.
      const char* formats[] = {"/model.stl", "/model.ply", "/model.gltf", "/model.glb", "/model.dae", "/model.x3d", "/model.3mf"};
      for (const char* path : formats) {
        CHECK(app.open_file(StringView(project_path.data(), project_path.size())) && scene.object_count() == 3);
        CHECK(app.save_file(path));
        CHECK(app.path().equals(path) && app.title().ends_with(" - 3D Editor") && !app.modified());
        UniquePointer<filesystem::IFile> file;
        CHECK(fs.open_file(path, filesystem::OpenMode::Read, &file) == filesystem::Status::Ok && file->size() > 0);
        file.reset();
        CHECK(app.open_file(path) && !app.modified());
        if (StringView(path).ends_with(".stl") || StringView(path).ends_with(".ply"))
          CHECK(scene.object_count() == 1 && scene.object(0)->mesh.vertex_count() > 0 && scene.object(0)->mesh.face_count() > 0);
        else
          CHECK(scene.object_count() == 3 && scene.object(0)->name.view().equals("Cube"));
      }
      // Closing with unsaved changes asks; Cancel keeps the frame, Don't Save closes it.
      CHECK(choose(w, bar, "Add", "Torus") && app.modified());
      app.close();
      CHECK(app.manager() == &mgr && ask.showing());
      press(w, key::kEscape);
      CHECK(app.manager() == &mgr && !ask.showing());
      CHECK(choose(w, bar, "File", "Exit") && ask.showing());
      ask.alternate_button().click();
      CHECK(app.manager() == nullptr);
    }
  }
  CHECK(a.live == 0);
}


static void ui_guide_audio_editor() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    kernel::Clipboard cb(a);
    Screen screen(a, 1000, 700);
    Theme theme;
    Window w(a, screen.renderer, theme, {1000, 700});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    {
      desktop::AudioEditor app(a);
      app.set_notices(&notices);
      CHECK(mgr.add_window(&app));
      layout_checked(w);
      MenuBar& bar = app.menu_bar();
      audioedit::Document& doc = app.document();
      // The title names the sound first; the menus are the standard ones in the standard order, each with access keys, ending in Help > About.
      CHECK(editors_new_title(app.title(), "Sound", "Audio Editor"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(app, bar) && help_menu_ends_in_about(bar, "Audio Editor"));
      CHECK(bar.find_item("File", "Exit") && !bar.find_item("File", "Close"));
      Menu* edit = bar.menu(1);
      CHECK(edit->item(0)->text.view().equals("Undo") && edit->item(1)->text.view().equals("Redo") && bar.find_item("Edit", "Delete")->shortcut.view().equals("Del"));
      // Commands that need more input end in "...", the others do not.
      CHECK(bar.find_item("File", "Open...") && bar.find_item("File", "Save As...") && bar.find_item("File", "Export...") &&
            bar.find_item("Edit", "Insert Silence...") && bar.find_item("Effect", "Amplify...") && bar.find_item("Effect", "Normalize...") &&
            bar.find_item("Effect", "Change Sample Rate...") && bar.find_item("File", "Save") && bar.find_item("Edit", "Select All") &&
            bar.find_item("View", "Fit to Window") && bar.find_item("Transport", "Play / Pause"));
      // What cannot work is disabled, not answered with a message.
      bar.open_menu(1);
      w.close_popup();
      bar.open_menu(3);
      w.close_popup();
      bar.open_menu(4);
      w.close_popup();
      CHECK(!editors_item_enabled(bar, "Edit", "Undo") && !editors_item_enabled(bar, "Edit", "Redo") && !editors_item_enabled(bar, "Edit", "Cut") &&
            !editors_item_enabled(bar, "Edit", "Copy") && !editors_item_enabled(bar, "Edit", "Paste") && !editors_item_enabled(bar, "Edit", "Delete") &&
            !editors_item_enabled(bar, "Edit", "Select All") && !editors_item_enabled(bar, "Edit", "Select None") &&
            !editors_item_enabled(bar, "Edit", "Duplicate") && !editors_item_enabled(bar, "Edit", "Trim to Selection"));
      CHECK(!editors_item_enabled(bar, "Effect", "Amplify...") && !editors_item_enabled(bar, "Effect", "Normalize...") &&
            !editors_item_enabled(bar, "Effect", "Fade In") && !editors_item_enabled(bar, "Effect", "Reverse") &&
            !editors_item_enabled(bar, "Effect", "Invert") && !editors_item_enabled(bar, "Effect", "Silence") &&
            !editors_item_enabled(bar, "Effect", "Change Sample Rate..."));
      CHECK(!editors_item_enabled(bar, "File", "Export...") && !editors_item_enabled(bar, "Transport", "Play / Pause") &&
            !editors_item_enabled(bar, "Transport", "Stop") && !editors_item_enabled(bar, "View", "Fit to Window"));
      CHECK(editors_item_enabled(bar, "Edit", "Insert Silence..."));
      CHECK(!choose(w, bar, "File", "Open...") && !choose(w, bar, "File", "Save As...") && !choose(w, bar, "File", "Export...") &&
            !choose(w, bar, "Edit", "Undo") && !notices.showing());
      alt(w, 'f');
      CHECK(bar.open_menu_index() == 0);
      press(w, key::kEscape);
      CHECK(bar.open_menu_index() == -1);
      app.set_file_system(&fs);
      app.set_file_dialog(&dlg);
      bar.open_menu(0);
      w.close_popup();
      CHECK(editors_item_enabled(bar, "File", "Open...") && editors_item_enabled(bar, "File", "Save As...") && editors_item_enabled(bar, "File", "Save"));
      // The keyboard alone: the waveform has the keyboard to start with; insert silence from the Edit menu.
      CHECK(app.waveform().focused());
      CHECK(choose(w, bar, "Edit", "Insert Silence...") && app.value_dialog().showing() && app.value_dialog().title().equals("Insert Silence"));
      app.value_dialog().value_box().set_value(1);
      app.value_dialog().ok_button().click();
      CHECK(doc.frames() == 48000 && app.modified() && doc.can_undo());
      ctrl(w, 'z');
      CHECK(doc.frames() == 0 && !app.modified());
      ctrl(w, 'y');
      CHECK(doc.frames() == 48000 && app.modified());
      // Select all, copy, duplicate and delete with the keyboard; undo restores.
      ctrl(w, 'a');
      CHECK(doc.has_selection() && doc.selection_frames() == 48000);
      ctrl(w, 'c');
      bar.open_menu(1);
      w.close_popup();
      CHECK(editors_item_enabled(bar, "Edit", "Paste") && editors_item_enabled(bar, "Edit", "Cut") && editors_item_enabled(bar, "Edit", "Copy") &&
            editors_item_enabled(bar, "Edit", "Delete") && editors_item_enabled(bar, "Edit", "Duplicate"));
      ctrl(w, 'd');
      CHECK(doc.frames() == 96000);
      press(w, key::kDelete);
      CHECK(doc.frames() == 48000);
      ctrl(w, 'z');
      CHECK(doc.frames() == 96000);
      ctrl(w, 'z');
      CHECK(doc.frames() == 48000);
      press(w, key::kEscape);
      CHECK(!doc.has_selection());
      // View shortcuts change the zoom, and fit it again.
      const uint32_t zoom = app.waveform().zoom_level();
      press(w, 0x2E, static_cast<uint8_t>(hardware::modifier::kLeftControl));
      CHECK(app.waveform().zoom_level() == zoom + 1);
      press(w, 0x2D, static_cast<uint8_t>(hardware::modifier::kLeftControl));
      CHECK(app.waveform().zoom_level() == zoom);
      press(w, 0x27, static_cast<uint8_t>(hardware::modifier::kLeftControl));
      CHECK(app.waveform().zoom_level() < gui::WaveformView::kZoomCount);
      // Effects from the menus: Reverse and Invert change the sound and Undo brings it back.
      CHECK(choose(w, bar, "Effect", "Reverse") && app.modified());
      ctrl(w, 'z');
      CHECK(choose(w, bar, "Effect", "Invert") && app.modified());
      ctrl(w, 'z');
      // New with unsaved changes asks Save / Don't Save / Cancel; Esc leaves everything as it was.
      gui::MessageDialog& ask = app.save_question();
      CHECK(doc.frames() == 48000 && choose(w, bar, "Edit", "Duplicate") == false && !notices.showing());
      ctrl(w, 'a');
      ctrl(w, 'd');
      CHECK(doc.frames() == 96000 && choose(w, bar, "File", "New") && ask.showing());
      CHECK(ask.accept_button().text().equals("Save") && ask.alternate_button().text().equals("Don't Save") && ask.decline_button().text().equals("Cancel"));
      press(w, key::kEscape);
      CHECK(!ask.showing() && app.modified() && doc.frames() == 96000);
      // Save needs a name first: Ctrl+S opens Save As with the sound's name and a .tcaudio extension.
      ctrl(w, 's');
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.title().equals("Save As") &&
            dlg.name_box().text().ends_with(".tcaudio"));
      dlg.name_box().set_text("take.tcaudio");
      dlg.ok_button().click();
      CHECK(app.title().equals("take.tcaudio - Audio Editor") && app.status_label().text().equals("Saved \"take.tcaudio\".") && !app.modified());
      // Export offers every format the encoders write, with the bitrate only for the lossy formats.
      app.select_none();
      CHECK(!doc.has_selection());
      CHECK(choose(w, bar, "File", "Export...") && app.export_dialog().showing() && app.export_dialog().title().equals("Export"));
      gui::DropDown& formats = app.export_dialog().format_box();
      CHECK(formats.item_count() == 15);
      CHECK(formats.item(0).equals("WAV Sound (.wav)") && formats.item(1).equals("AIFF Sound (.aiff)") && formats.item(2).equals("AU Sound (.au)") &&
            formats.item(3).equals("FLAC Sound (.flac)") && formats.item(4).equals("AAC Sound (.aac)") && formats.item(5).equals("MP3 Sound (.mp3)") &&
            formats.item(6).equals("Ogg Vorbis Sound (.ogg)") && formats.item(7).equals("Ogg Opus Sound (.opus)") &&
            formats.item(8).equals("WavPack Sound (.wv)") && formats.item(9).equals("TTA Sound (.tta)") && formats.item(10).equals("QOA Sound (.qoa)") &&
            formats.item(11).equals("CAF Sound (.caf)") && formats.item(12).equals("ALAC Sound (.m4a)") &&
            formats.item(13).equals("Ogg FLAC Sound (.oga)") && formats.item(14).equals("Ogg Speex Sound (.spx)"));
      CHECK(!app.export_dialog().bitrate_box().enabled());
      CHECK(!app.export_dialog().selection_box().enabled());
      formats.choose(5);
      CHECK(app.export_dialog().format() == audioedit::Format::Mp3 && app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".mp3"));
      formats.choose(6);
      CHECK(app.export_dialog().format() == audioedit::Format::Vorbis && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".ogg"));
      formats.choose(7);
      CHECK(app.export_dialog().format() == audioedit::Format::Opus && app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".opus"));
      formats.choose(4);
      CHECK(app.export_dialog().format() == audioedit::Format::Aac && app.export_dialog().bitrate_box().enabled());
      formats.choose(8);
      CHECK(app.export_dialog().format() == audioedit::Format::WavPack && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".wv"));
      formats.choose(9);
      CHECK(app.export_dialog().format() == audioedit::Format::Tta && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".tta"));
      formats.choose(10);
      CHECK(app.export_dialog().format() == audioedit::Format::Qoa && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".qoa"));
      formats.choose(11);
      CHECK(app.export_dialog().format() == audioedit::Format::Caf && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".caf"));
      formats.choose(12);
      CHECK(app.export_dialog().format() == audioedit::Format::Alac && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".m4a"));
      formats.choose(13);
      CHECK(app.export_dialog().format() == audioedit::Format::OggFlac && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".oga"));
      formats.choose(14);
      CHECK(app.export_dialog().format() == audioedit::Format::Speex && !app.export_dialog().bitrate_box().enabled() &&
            app.export_dialog().file_box().text().ends_with(".spx"));
      app.export_dialog().cancel_button().click();
      CHECK(!app.export_dialog().showing());
      // Messages are whole sentences that name the file and say what to do.
      CHECK(!app.open_file("/gone.tcaudio") && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"gone.tcaudio\" could not be opened. It is no longer there. It may have been moved, renamed or deleted."));
      notices.ok_button().click();
      CHECK(choose(w, bar, "Help", "About Audio Editor") && notices.showing() && notices.kind() == NoticeKind::Information &&
            notices.title().equals("About Audio Editor"));
      notices.ok_button().click();
      // Closing with unsaved changes asks; Cancel keeps the frame, Don't Save closes it.
      CHECK(choose(w, bar, "Effect", "Reverse") && app.modified());
      app.close();
      CHECK(app.manager() == &mgr && ask.showing());
      press(w, key::kEscape);
      CHECK(app.manager() == &mgr && !ask.showing());
      CHECK(choose(w, bar, "File", "Exit") && ask.showing());
      ask.alternate_button().click();
      CHECK(app.manager() == nullptr);
    }
  }
  CHECK(a.live == 0);
}

static void ui_guide_editors() {
  ui_guide_word_processor();
  ui_guide_presenter();
  ui_guide_video_editor();
  ui_guide_model_editor();
  ui_guide_audio_editor();
  // --- Text editor ---------------------------------------------------------------------------------------------------------------------------
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    editors_make_file(fs, "/a.txt", "abc");
    kernel::Clipboard cb(a);
    Screen screen(a, 800, 600);
    Theme theme;
    Window w(a, screen.renderer, theme, {800, 600});
    w.set_clipboard(&cb);
    WindowManager mgr(a);
    mgr.set_dock(DockStyle::Fill);
    w.add(&mgr);
    NoticeDialog notices(a);
    desktop::FileDialog dlg(a);
    dlg.set_file_system(&fs);
    {
      desktop::Notepad np(a);
      np.set_notices(&notices);
      CHECK(mgr.add_window(&np));
      layout_checked(w);
      MenuBar& bar = np.menu_bar();
      // The title names the document first; a new one is its type and a number. The menus are the standard ones in the standard order.
      CHECK(editors_new_title(np.title(), "Document", "Text Editor"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(np, bar) && help_menu_ends_in_about(bar, "Text Editor"));
      CHECK(bar.menu_count() == 3 && bar.find_item("File", "Exit") && !bar.find_item("File", "Close"));
      Menu* edit = bar.menu(1);
      CHECK(edit->item(0)->text.view().equals("Undo") && edit->item(1)->text.view().equals("Redo") && bar.find_item("Edit", "Delete")->shortcut.view().equals("Del"));
      // What cannot work is disabled, not answered with a message: nothing to undo or cut, no file dialog, nothing to print.
      bar.open_menu(1);
      w.close_popup();
      CHECK(!editors_item_enabled(bar, "Edit", "Undo") && !editors_item_enabled(bar, "Edit", "Redo") && !editors_item_enabled(bar, "Edit", "Cut") &&
            !editors_item_enabled(bar, "Edit", "Delete") && !editors_item_enabled(bar, "Edit", "Paste"));
      CHECK(!choose(w, bar, "File", "Open...") && !choose(w, bar, "File", "Save As...") && !choose(w, bar, "File", "Print...") && !notices.showing());
      press(w, key::kA + 14, modifier::kLeftControl);   // Ctrl+O with nothing to open with: nothing happens
      CHECK(!notices.showing() && !dlg.showing());
      np.set_file_system(&fs);
      np.set_file_dialog(&dlg);
      // Undo and Redo from the menu; Delete removes the selection.
      w.set_focus(&np.editor());
      type_text(w, "hello");
      CHECK(choose(w, bar, "Edit", "Undo") && np.editor().text().empty() && choose(w, bar, "Edit", "Redo") && np.editor().text().equals("hello"));
      CHECK(choose(w, bar, "Edit", "Select All") && choose(w, bar, "Edit", "Delete") && np.editor().text().empty());
      type_text(w, "note");
      // Alt and the access key of a title opens the menu from the keyboard.
      alt(w, 'f');
      CHECK(bar.open_menu_index() == 0);
      press(w, key::kEscape);
      CHECK(bar.open_menu_index() == -1);
      // New with unsaved changes asks Save / Don't Save / Cancel. Esc (Cancel) leaves everything as it was.
      gui::MessageDialog& ask = np.save_question();
      CHECK(choose(w, bar, "File", "New") && ask.showing() && np.editor().text().equals("note") && ask.title().equals(np.document_name()));
      CHECK(ask.accept_button().text().equals("Save") && ask.alternate_button().text().equals("Don't Save") && ask.decline_button().text().equals("Cancel"));
      press(w, key::kEscape);
      CHECK(!ask.showing() && np.editor().text().equals("note") && np.editor().modified());
      // Don't Save: the new document starts, with the next number.
      String before(a);
      before.assign(np.title());
      press(w, key::kA + 13, modifier::kLeftControl);   // Ctrl+N
      CHECK(ask.showing());
      ask.alternate_button().click();
      CHECK(!ask.showing() && np.editor().text().empty() && !np.editor().modified() && editors_new_title(np.title(), "Document", "Text Editor") && !np.title().equals(before.view()));
      // Open with unsaved changes: Save needs a name first (Save As offers the document's name), and the Open dialog follows the save.
      type_text(w, "keep");
      CHECK(choose(w, bar, "File", "Open...") && ask.showing() && !dlg.showing());
      press(w, key::kEnter);   // the default button: Save
      CHECK(!ask.showing() && dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Save && dlg.title().equals("Save As"));
      CHECK(dlg.name_box().text().size() > 13 && dlg.name_box().text().first(9).equals("Document ") && dlg.name_box().text().substr(dlg.name_box().text().size() - 4).equals(".txt"));
      dlg.name_box().set_text("kept.txt");
      dlg.ok_button().click();
      CHECK(np.title().equals("kept.txt - Text Editor") && np.status_label().text().equals("Saved \"kept.txt\".") && !np.editor().modified());
      CHECK(dlg.showing() && dlg.mode() == desktop::FileDialog::Mode::Open && dlg.title().equals("Open"));
      dlg.name_box().set_text("a.txt");
      dlg.ok_button().click();
      CHECK(!dlg.showing() && np.editor().text().equals("abc") && np.title().equals("a.txt - Text Editor") && np.status_label().text().equals("Opened \"a.txt\"."));
      // A Save As that is cancelled drops what waited for it: the document stays.
      type_text(w, "x");
      CHECK(np.new_document() == false && ask.showing());
      ask.alternate_button().click();
      type_text(w, "y");
      CHECK(choose(w, bar, "File", "New") && ask.showing());
      press(w, key::kEnter);
      CHECK(dlg.showing());
      dlg.cancel_button().click();
      CHECK(!dlg.showing() && np.editor().text().equals("y") && np.editor().modified());
      CHECK(choose(w, bar, "File", "Save As...") && dlg.showing());   // an ordinary save afterwards does not start a new document
      dlg.name_box().set_text("y.txt");
      dlg.ok_button().click();
      CHECK(np.editor().text().equals("y") && np.title().equals("y.txt - Text Editor"));
      // Messages are whole sentences that name the document and say what to do.
      CHECK(!np.open_file("/gone.txt") && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"gone.txt\" could not be opened. It is no longer there. It may have been moved, renamed or deleted."));
      notices.ok_button().click();
      CHECK(!np.save_file("/missing/x.txt") && notices.showing() && notices.message().first(33).equals("\"x.txt\" could not be saved. The f") && np.path().equals("/y.txt"));
      notices.ok_button().click();
      // Help > About.
      CHECK(choose(w, bar, "Help", "About Text Editor") && notices.showing() && notices.kind() == NoticeKind::Information && notices.title().equals("About Text Editor"));
      notices.ok_button().click();
      // Closing the frame with unsaved changes asks too; Cancel keeps it open, Don't Save closes it and the changes are gone.
      type_text(w, "z");
      np.close();
      CHECK(np.manager() == &mgr && ask.showing());
      press(w, key::kEscape);
      CHECK(np.manager() == &mgr && !ask.showing());
      CHECK(choose(w, bar, "File", "Exit") && ask.showing() && np.manager() == &mgr);
      ask.alternate_button().click();
      CHECK(np.manager() == nullptr && np.editor().text().empty() && !np.editor().modified());
      // Save on closing: the file is written, then the frame closes.
      CHECK(mgr.add_window(&np));
      layout_checked(w);
      w.set_focus(&np.editor());
      CHECK(np.open_file("/a.txt"));
      type_text(w, "!");
      np.close();
      CHECK(ask.showing());
      ask.accept_button().click();
      CHECK(np.manager() == nullptr && !np.editor().modified());
      UniquePointer<filesystem::IFile> file;
      CHECK(fs.open_file("/a.txt", filesystem::OpenMode::Read, &file) == filesystem::Status::Ok && file->size() == 4);
      file.reset();
      // Nothing to lose: it just closes.
      CHECK(mgr.add_window(&np));
      np.close();
      CHECK(np.manager() == nullptr && !ask.showing());
    }

    // --- Paint ---------------------------------------------------------------------------------------------------------------------------------
    {
      desktop::Paint paint(a);
      paint.set_notices(&notices);
      paint.set_file_system(&fs);
      paint.set_file_dialog(&dlg);
      CHECK(mgr.add_window(&paint));
      layout_checked(w);
      MenuBar& bar = paint.menu_bar();
      DrawingCanvas& c = paint.canvas();
      CHECK(editors_new_title(paint.title(), "Picture", "Paint"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(paint, bar) && help_menu_ends_in_about(bar, "Paint"));
      // No "Options" menu: the drawing tools and their switch are in Tools, the colors in Colors.
      CHECK(!bar.find_item("Options", "Filled Shapes") && bar.find_item("Tools", "Filled Shapes") && bar.find_item("Colors", "Primary Color...") && bar.find_item("File", "Exit"));
      CHECK(bar.find_item("Edit", "Delete") && paint.tools().tool_name(6).equals("Color Picker"));
      // Every tool of the strip is a menu command too (nothing lives only on a toolbar); the tool in use has the check mark.
      CHECK(choose(w, bar, "Tools", "Rectangle") && c.tool() == PaintTool::Rectangle && paint.tools().selected_tool() == 3);
      bar.open_menu(3);
      w.close_popup();
      CHECK(bar.find_item("Tools", "Rectangle")->checked() && !bar.find_item("Tools", "Pencil")->checked());
      CHECK(choose(w, bar, "Tools", "Pencil") && c.tool() == PaintTool::Pencil);
      // Disabled, not left to fail: no selection to cut or delete, no picture to paste, no print or color dialog, nothing to zoom out of.
      CHECK(!choose(w, bar, "Edit", "Cut") && !choose(w, bar, "Edit", "Delete") && !choose(w, bar, "Edit", "Paste") && !choose(w, bar, "Edit", "Undo"));
      CHECK(!choose(w, bar, "File", "Print...") && !choose(w, bar, "Colors", "Primary Color...") && !choose(w, bar, "View", "Zoom Out") && !choose(w, bar, "View", "Actual Size"));
      CHECK(!notices.showing());
      CHECK(choose(w, bar, "View", "Zoom In") && c.zoom() == 2 && choose(w, bar, "View", "Actual Size") && c.zoom() == 1);
      press(w, key::kA + 23, modifier::kLeftControl);   // Ctrl+X with nothing selected: nothing happens, no message
      CHECK(!notices.showing() && !c.modified());
      // The label of the brush size ends in a colon, so Alt and its letter moves the focus to the slider.
      alt(w, 's');
      CHECK(w.focus() == &paint.size_slider());
      // A stroke, then New: the question; Cancel keeps the picture, Don't Save starts the next one.
      const Point at = c.image_to_view(20, 20);
      const Point origin = c.window_origin();
      click(w, origin.x + at.x, origin.y + at.y);
      CHECK(c.modified() && c.pixel(20, 20) == 0xFF000000);
      gui::MessageDialog& ask = paint.save_question();
      CHECK(choose(w, bar, "File", "New") && ask.showing() && c.pixel(20, 20) == 0xFF000000);
      press(w, key::kEscape);
      CHECK(!ask.showing() && c.modified());
      CHECK(choose(w, bar, "Edit", "Undo") && c.pixel(20, 20) == 0xFFFFFFFF && choose(w, bar, "Edit", "Redo") && c.pixel(20, 20) == 0xFF000000);
      paint.close();
      CHECK(paint.manager() == &mgr && ask.showing());
      press(w, key::kEnter);   // Save: Save As offers "Picture N.png"
      CHECK(dlg.showing() && dlg.name_box().text().first(8).equals("Picture ") && dlg.name_box().text().substr(dlg.name_box().text().size() - 4).equals(".png"));
      dlg.name_box().set_text("dot.png");
      dlg.ok_button().click();
      CHECK(paint.manager() == nullptr && paint.title().equals("dot.png - Paint") && !c.modified());
      // A file that is not a picture: the message names it and says why.
      CHECK(mgr.add_window(&paint));
      CHECK(!paint.open_file("/a.txt") && notices.showing() && notices.kind() == NoticeKind::Error &&
            notices.message().equals("\"a.txt\" could not be opened. It is not a picture of a kind Paint can read, or the file is damaged."));
      notices.ok_button().click();
      paint.close();
    }

    // --- Spreadsheet ---------------------------------------------------------------------------------------------------------------------------
    {
      desktop::Spreadsheet sp(a);
      sp.set_notices(&notices);
      sp.set_file_system(&fs);
      sp.set_file_dialog(&dlg);
      CHECK(mgr.add_window(&sp));
      layout_checked(w);
      MenuBar& bar = sp.menu_bar();
      CHECK(editors_new_title(sp.title(), "Sheet", "Spreadsheet"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(sp, bar) && help_menu_ends_in_about(bar, "Spreadsheet") && bar.find_item("File", "Exit"));
      CHECK(!choose(w, bar, "Edit", "Undo") && !choose(w, bar, "Edit", "Redo"));
      // An entry, then Undo and Redo from the keyboard and from the menu.
      w.set_focus(&sp.grid());
      type_text(w, "5");
      press(w, key::kEnter);
      CHECK(sp.sheet().text(0, 0).equals("5") && sp.can_undo() && !sp.can_redo());
      ctrl(w, 'z');
      CHECK(sp.sheet().text(0, 0).empty() && sp.can_redo() && sp.grid().active_row() == 0);
      ctrl(w, 'y');
      CHECK(sp.sheet().text(0, 0).equals("5"));
      CHECK(choose(w, bar, "Edit", "Undo") && sp.sheet().text(0, 0).empty() && choose(w, bar, "Edit", "Redo") && sp.sheet().text(0, 0).equals("5"));
      // Delete is not final any more: it can be taken back.
      sp.grid().select(0, 0);
      CHECK(choose(w, bar, "Edit", "Delete") && sp.sheet().text(0, 0).empty() && choose(w, bar, "Edit", "Undo") && sp.sheet().text(0, 0).equals("5"));
      // The cells have a context menu; a right click on a cell outside the selection selects it first. Its commands are those of the Edit menu.
      const Rect2D cell = sp.grid().cell_rect(1, 2);
      const Point origin = sp.grid().window_origin();
      right_click(w, origin.x + cell.x + 5, origin.y + cell.y + 5);
      CHECK(sp.cell_menu().open() && sp.grid().active_column() == 1 && sp.grid().active_row() == 2);
      CHECK(sp.cell_menu().find_item("Cut") && sp.cell_menu().find_item("Paste") && sp.cell_menu().find_item("Delete") && sp.cell_menu().find_item("Select All"));
      CHECK(!sp.cell_menu().find_item("Paste")->enabled());   // nothing on the clipboard
      w.close_popup();
      sp.grid().select(0, 0);
      CHECK(choose(w, bar, "Edit", "Copy") && cb.has_text());
      sp.grid().select(1, 2);
      CHECK(choose(w, bar, "Edit", "Paste") && sp.sheet().text(1, 2).equals("5") && choose(w, bar, "Edit", "Undo") && sp.sheet().text(1, 2).empty());
      CHECK(sp.summary_label().text().empty());
      sp.grid().select(0, 0);
      sp.grid().select(0, 1, true);
      CHECK(sp.summary_label().text().equals("Count: 1   Sum: 5   Average: 5"));
      // Save needs a name first: Save As offers the sheet's name as an Excel workbook; Esc saves nothing. With one sheet there is none to go to.
      ctrl(w, 's');
      CHECK(dlg.showing() && dlg.title().equals("Save As") && dlg.name_box().text().ends_with(".xlsx"));
      press(w, key::kEscape);
      CHECK(!dlg.showing() && sp.modified());
      CHECK(!bar.find_item("Sheet", "Previous Sheet")->enabled() && !bar.find_item("Sheet", "Next Sheet")->enabled());
      // Unsaved changes: New asks; Cancel keeps the sheet; closing asks; Don't Save closes.
      gui::MessageDialog& ask = sp.save_question();
      CHECK(choose(w, bar, "File", "New") && ask.showing());
      press(w, key::kEscape);
      CHECK(sp.sheet().text(0, 0).equals("5"));
      sp.close();
      CHECK(sp.manager() == &mgr && ask.showing());
      ask.alternate_button().click();
      CHECK(sp.manager() == nullptr && sp.sheet().text(0, 0).empty() && !sp.can_undo());
    }

    // --- Database ------------------------------------------------------------------------------------------------------------------------------
    {
      desktop::DatabaseQuery q(a);
      q.set_notices(&notices);
      q.set_file_system(&fs);
      q.set_file_dialog(&dlg);
      CHECK(mgr.add_window(&q));
      layout_checked(w);
      MenuBar& bar = q.menu_bar();
      CHECK(editors_new_title(q.title(), "Query", "Database"));
      CHECK(standard_menu_order(bar) && menus_have_access_keys(q, bar) && help_menu_ends_in_about(bar, "Database") && bar.find_item("File", "Exit"));
      CHECK(bar.find_item("Query", "Run Script")->shortcut.view().equals("F5") && bar.find_item("Query", "Run Statement")->shortcut.view().equals("Ctrl+Enter"));
      // Nothing to connect to, no connection, no table: the commands are disabled.
      CHECK(!choose(w, bar, "Query", "Run Script") && !choose(w, bar, "Query", "Stop") && !choose(w, bar, "Query", "Commit") && !choose(w, bar, "Query", "Disconnect"));
      CHECK(!choose(w, bar, "Connection", "New Connection...") && !choose(w, bar, "Connection", "Delete Connection...") && !choose(w, bar, "Connection", "View Rows"));
      CHECK(!choose(w, bar, "File", "Export Results...") && !choose(w, bar, "Edit", "Copy Results") && !notices.showing());
      // The tree is left of the queries, and the results are below the SQL.
      CHECK(q.navigator().window_origin().x < q.tabs().window_origin().x && q.editor().window_origin().y < q.active().results().window_origin().y);
      // The pointer on a button of the tool bar says in the status bar what it does, with its keys.
      const gui::Point run = q.tool(6).window_origin();
      w.mouse_move(run.x + 5, run.y + 5);
      CHECK(!q.tool(6).enabled() || q.status_label().text().equals("Run Script (F5)"));
      // The two menus of the things in the tree, and that of the results, hold commands of the menu bar.
      CHECK(q.results_menu().find_item("Copy Results") && q.results_menu().find_item("Export Results...") && q.object_menu().find_item("View Rows") && q.source_menu().find_item("Connect"));
      // The SQL is a document like any other: Undo in the menu, the question before it is lost. A file opens in a query of its own.
      w.set_focus(&q.editor());
      type_text(w, "SELECT 1");
      CHECK(choose(w, bar, "Edit", "Undo") && q.editor().text().empty() && choose(w, bar, "Edit", "Redo") && q.editor().text().equals("SELECT 1"));
      gui::MessageDialog& ask = q.save_question();
      CHECK(q.open_file("/a.txt") && !ask.showing() && q.query_count() == 2);
      CHECK(q.editor().text().equals("!abc") && q.title().equals("a.txt - Database") && q.status_label().text().equals("Opened \"a.txt\"."));
      CHECK(choose(w, bar, "File", "Close Query") && !ask.showing() && q.query_count() == 1 && q.editor().text().equals("SELECT 1"));
      q.close();
      CHECK(q.manager() == &mgr && ask.showing());
      press(w, key::kEscape);
      CHECK(q.manager() == &mgr);
      CHECK(choose(w, bar, "File", "Exit") && ask.showing());
      ask.alternate_button().click();
      CHECK(q.manager() == nullptr);
    }
  }
  CHECK(a.live == 0);
}
