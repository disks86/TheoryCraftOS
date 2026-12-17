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

// PDF Viewer (src/Desktop/PdfViewer) with a small book made by tests/PdfTestData.hpp: opening from the desktop, moving around, the zoom, links, the outline,
// selecting and copying, searching, a password, printing and files that are not what they should be. No threads run here, so what was asked for is there when
// the key was pressed.
#include "../PdfTestData.hpp"
#include "Desktop/Desktop.hpp"

namespace pdf_viewer_test {

bool put(filesystem::RamFileSystem& fs, const char* path, const std::string& bytes) {
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  return fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok &&
         f->write(0, ConstByteView(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()), &done) == filesystem::Status::Ok && done == bytes.size();
}

std::string sample(const char* name) {
  std::string out;
  if (FILE* f = fopen((std::string("tests/data/pdf/") + name).c_str(), "rb")) {
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) out.append(buffer, n);
    fclose(f);
  }
  return out;
}

// One printer that remembers what it got.
struct Printer final : desktop::IPrintService {
  uint32_t pages = 0, width = 0, height = 0, dark = 0;
  std::string name;
  uint32_t printer_count() override { return 1; }
  bool printer(uint32_t index, desktop::PrinterListing* out) override {
    if (index != 0) return false;
    *out = desktop::PrinterListing();
    snprintf(out->name, sizeof(out->name), "Office laser");
    out->paper_sizes = 0x03;
    return true;
  }
  uint32_t default_printer() override { return 0; }
  bool print_text(uint32_t, StringView, StringView, const desktop::PrintOptions&, String*) override { return false; }
  bool print_picture(uint32_t, const graphics::Surface&, StringView, const desktop::PrintOptions&, String*) override { return false; }
  bool print_xps(uint32_t, ConstByteView, StringView, const desktop::PrintOptions&, String*) override { return false; }
  bool print_pages(uint32_t, desktop::IPrintPages& from, StringView job, const desktop::PrintOptions& o, String*) override {
    name.assign(job.data(), job.size());
    pages = 0;
    for (uint32_t i = o.first_page - 1; i < (o.last_page ? o.last_page : from.page_count()); ++i) {
      const graphics::Surface s = from.page(i);
      if (!s.valid()) return false;
      ++pages;
      width = s.width;
      height = s.height;
      dark = 0;
      for (uint32_t y = 0; y < s.height; ++y)
        for (uint32_t x = 0; x < s.width; ++x) dark += (s.row(y)[x] & 0xFF) < 128;
    }
    return true;
  }
};

}  // namespace pdf_viewer_test

static void ui_guide_pdf() {
  printf("PDF Viewer\n");
  namespace pt = pdf_viewer_test;
  using namespace hardware;
  using desktop::PdfViewer;
  constexpr uint8_t kHome = 0x4A, kEnd = 0x4D;
  TestAllocator a;
  {
    Screen screen(a, 1000, 700);
    filesystem::RamFileSystem fs(a);
    for (const char* folder : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    CHECK(pt::put(fs, "/Desktop/Documents/Knots.pdf", pdf_test::book()) && pt::put(fs, "/Desktop/Documents/other.pdf", pdf_test::book()) && pt::put(fs, "/Desktop/Documents/Secret.PDF", pt::sample("enc_aes256r6_pw.pdf")) &&
          pt::put(fs, "/Desktop/Documents/Letter.pdf", "Dear reader, this is no PDF document.") && pt::put(fs, "/Desktop/Documents/Scan.pdf", pt::sample("fax_g4.pdf")));
    kernel::Clipboard clipboard(a);
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    d.set_clipboard(&clipboard);
    d.set_file_system(&fs);
    Window& w = d.window();

    // From the Start menu: an empty window that says what to do, with everything disabled that needs a document.
    PdfViewer* opened = d.open_pdf_viewer();
    CHECK(opened && opened == &d.pdf_viewer());
    if (!opened) return;
    PdfViewer& v = *opened;
    PdfView& view = v.view();
    MenuBar& bar = v.menu_bar();
    layout_checked(w);
    CHECK(v.title().equals("PDF Viewer") && standard_menu_order(bar) && menus_have_access_keys(v, bar) && help_menu_ends_in_about(bar, "PDF Viewer"));
    CHECK(bar.menu(0)->item(bar.menu(0)->item_count() - 1)->text.view().equals("Exit") && bar.find_item("File", "Open...")->enabled());
    CHECK(view.hint().contains("File > Open") && !v.page_box().enabled() && !v.find_box().enabled() && !v.zoom_box().enabled() && !v.next_button().enabled() && !bar.find_item("Edit", "Copy")->enabled() &&
          !bar.find_item("File", "Print...")->enabled() && !bar.find_item("View", "Outline")->enabled() && !bar.find_item("File", "Enter Password...")->enabled());
    battery_test::shot(screen, w, "pdf-empty");

    // A file of the explorer opens in the empty window; the same file again does not open another one.
    CHECK(desktop::Desktop::can_show("Knots.pdf") && desktop::Desktop::can_show("KNOTS.PDF") && !desktop::Desktop::can_show("pdf"));
    CHECK(d.open_path("/Desktop/Documents/Knots.pdf") && d.pdf_viewer_count() == 1 && d.open_path("/Desktop/Documents/Knots.pdf") && d.pdf_viewer_count() == 1);
    layout_checked(w);
    w.render();
    CHECK(v.title().equals("Knots.pdf - PDF Viewer") && view.page_count() == 12 && view.current_page() == 0 && w.focus() == &view);
    CHECK(v.page_box().text().equals("i") && v.status() == StringView("Page i (1 of 12)") && !v.previous_button().enabled() && v.next_button().enabled() && bar.find_item("File", "Print...")->enabled());
    CHECK(menus_have_access_keys(v, bar) && bar.find_item("View", "Outline")->checked() && v.zoom_box().selected_text().equals("Fit Width"));
    battery_test::shot(screen, w, "pdf-book");
    // The page is as wide as the view.
    CHECK(view.page_rect(0).width + 2 * PdfView::kGap <= view.body_rect().width && view.page_rect(0).width + 2 * PdfView::kGap + 2 >= view.body_rect().width);

    // The outline: the first part open, the second closed; a chapter leads to its page.
    TreeView& tree = v.outline();
    CHECK(tree.visible() && tree.visible_count() == 8 && tree.node_text(tree.node_at_row(0)).equals("Part One") && tree.node_text(tree.node_at_row(7)).equals("Part Two") && !tree.expanded(tree.node_at_row(7)));
    press(w, key::kF1 + 5, modifier::kLeftShift);      // Shift+F6: the pages, then the outline before them
    CHECK(w.focus() == &tree);
    press(w, key::kDown);
    press(w, key::kDown);
    press(w, key::kDown);
    layout_checked(w);
    CHECK(tree.node_text(tree.selected()).equals("Chapter 2") && view.current_page() == 1 && v.page_box().text().equals("ii"));
    press(w, key::kF1 + 8);      // F9
    layout_checked(w);
    CHECK(!tree.visible() && w.focus() == &view && !bar.find_item("View", "Outline")->checked());
    press(w, key::kF1 + 8);
    layout_checked(w);
    CHECK(tree.visible());

    // Moving: the ends, pages, screenfuls, lines, the wheel, the box and the buttons.
    w.set_focus(&view);
    press(w, kHome);
    layout_checked(w);
    CHECK(view.current_page() == 0 && view.scroll_position() == 0);
    press(w, key::kPageDown, modifier::kLeftControl);
    press(w, key::kPageDown, modifier::kLeftControl);
    layout_checked(w);
    CHECK(view.current_page() == 2 && v.page_box().text().equals("1") && v.status() == StringView("Page 1 (3 of 12)"));
    press(w, key::kPageUp, modifier::kLeftControl);
    CHECK(view.current_page() == 1);
    const int64_t before = view.scroll_position();
    press(w, key::kPageDown);
    CHECK(view.scroll_position() > before + static_cast<int64_t>(view.body_rect().height) / 2 && view.scroll_position() < before + view.body_rect().height);
    press(w, key::kPageUp);
    press(w, key::kDown);
    press(w, key::kUp);
    const Point middle = center(view);
    w.mouse_wheel(middle.x, middle.y, -1);
    CHECK(view.scroll_position() > before);
    w.mouse_wheel(middle.x, middle.y, 1);
    CHECK(view.scroll_position() == before);
    press(w, kEnd);
    layout_checked(w);
    CHECK(view.current_page() == 11 && !v.next_button().enabled() && v.previous_button().enabled());
    v.previous_button().click();
    layout_checked(w);
    CHECK(view.current_page() == 10);
    ctrl(w, 'g');
    CHECK(w.focus() == &v.page_box() && v.page_box().set_text("3"));      // (called 3: the fifth)
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(view.current_page() == 4 && w.focus() == &view);
    ctrl(w, 'g');
    CHECK(v.page_box().set_text("seven"));
    press(w, key::kEnter);
    CHECK(view.current_page() == 4 && v.status().contains("no page \"seven\"") && w.focus() == &v.page_box());
    press(w, key::kLeft, modifier::kLeftAlt);
    layout_checked(w);
    CHECK(view.current_page() == 10 && bar.find_item("Go", "Forward")->enabled());
    press(w, key::kRight, modifier::kLeftAlt);
    layout_checked(w);
    CHECK(view.current_page() == 4);

    // The zoom: the box, the keys, what is shown stays shown.
    w.set_focus(&view);
    press(w, 0x1E, modifier::kLeftControl);      // Ctrl+1
    layout_checked(w);
    CHECK(view.fit() == PdfView::Fit::None && view.zoom() == 100 && v.status() == StringView("Page 3 (5 of 12)") && view.page_rect(4).width == 816 && v.zoom_box().selected_text().equals("100%") && bar.find_item("View", "Actual Size")->checked() && view.current_page() == 4);
    CHECK(view.horizontal_scroll_bar().visible());
    press(w, 0x2E, modifier::kLeftControl);      // Ctrl++
    layout_checked(w);
    CHECK(view.zoom() == 110 && v.zoom_box().selected_text().equals("110%") && view.current_page() == 4);
    press(w, 0x2D, modifier::kLeftControl);
    press(w, 0x2D, modifier::kLeftControl);
    layout_checked(w);
    CHECK(view.zoom() == 90);
    v.zoom_box().set_selected_index(1);
    layout_checked(w);
    w.render();
    CHECK(view.fit() == PdfView::Fit::Page && view.page_rect(4).height + 2 * PdfView::kGap <= view.body_rect().height && view.current_page() == 4 && !view.horizontal_scroll_bar().visible());
    battery_test::shot(screen, w, "pdf-fit-page");
    for (int i = 0; i < 30; ++i) view.zoom_step(1);
    layout_checked(w);
    w.render();      // (a page too large to be drawn whole: the part in view)
    CHECK(view.zoom() == 800 && !bar.find_item("View", "Zoom In")->enabled());
    battery_test::shot(screen, w, "pdf-large");
    for (int i = 0; i < 30; ++i) view.zoom_step(-1);
    layout_checked(w);
    w.render();
    CHECK(view.zoom() == 10 && !bar.find_item("View", "Zoom Out")->enabled());
    CHECK(choose(w, bar, "View", "Fit Width"));
    layout_checked(w);
    CHECK(view.fit() == PdfView::Fit::Width);

    // Links: from the keyboard and with the mouse.
    w.set_focus(&view);
    press(w, kHome);
    layout_checked(w);
    press(w, key::kRight);
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(view.current_page() == 4);
    press(w, key::kLeft, modifier::kLeftAlt);
    layout_checked(w);
    CHECK(view.current_page() == 0 && view.scroll_position() == 0);
    press(w, key::kRight);
    CHECK(v.status() == StringView("http://example.com/knots"));
    w.render();
    battery_test::shot(screen, w, "pdf-link");
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(v.question().showing() && v.question().default_choice() == MessageDialog::Choice::Accept);
    battery_test::shot(screen, w, "pdf-question");
    press(w, key::kEscape);
    CHECK(!v.question().showing() && !d.web_browser().manager());
    press(w, key::kRight);
    press(w, key::kRight);
    press(w, key::kRight);      // (there are four: it stays)
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(view.current_page() == 1);
    press(w, kHome);
    layout_checked(w);
    {
      const SharedPointer<const PdfView::PdfPages::Contents> page = view.pages().contents(0);
      CHECK(page && page->links.count() == 4);
      const Point o = view.window_origin();
      const Rect2D there = view.box_rect(0, page->links[0].box);
      CHECK(view.cursor_shape(there.x + 5, there.y + 5) == CursorShape::Hand);
      click(w, o.x + there.x + 5, o.y + there.y + 5);
      layout_checked(w);
      CHECK(view.current_page() == 4);
    }
    // The other file, at the page the link says: a window of its own.
    press(w, kHome);
    layout_checked(w);
    press(w, key::kEscape);
    for (int i = 0; i < 3; ++i) press(w, key::kRight);
    CHECK(v.status() == StringView("other.pdf"));
    press(w, key::kEnter);
    CHECK(v.question().showing());
    v.question().accept_button().click();
    layout_checked(w);
    CHECK(d.pdf_viewer_count() == 2);
    press(w, key::kF1 + 3, modifier::kLeftAlt);      // Alt+F4
    v.activate();
    layout_checked(w);
    CHECK(d.pdf_viewer_count() == 1);

    // Text: selected with the keys and the mouse, copied, and searched.
    w.set_focus(&view);
    press(w, kHome);
    layout_checked(w);
    String copied(a);
    const SharedPointer<const PdfView::PdfPages::Contents> first = view.pages().contents(0);
    CHECK(first && first->text.text().contains("Line 10 of page 1"));
    const auto place = [&](const char* words, bool end) {
      uint64_t b = 0, e = 0, f = 0, l = 0;
      CHECK(first->text.find(words, 0, false, &b, &e));
      first->text.characters_of(b, e, &f, &l);
      const document::pdf::Box box = first->text.characters()[end ? l - 1 : f].box;
      const Rect2D r = view.box_rect(0, box);
      const Point o = view.window_origin();
      return Point{o.x + r.x + (end ? static_cast<int32_t>(r.width) - 1 : 1), o.y + r.y + static_cast<int32_t>(r.height) / 2};
    };
    const Point from = place("Line 1 of", false), to = place("Line 2 of", true);
    w.mouse_move(from.x, from.y);
    CHECK(view.cursor_shape(from.x - view.window_origin().x, from.y - view.window_origin().y) == CursorShape::IBeam);
    w.mouse_button(from.x, from.y, MouseButton::Left, true);
    w.mouse_move(to.x, to.y);
    w.mouse_button(to.x, to.y, MouseButton::Left, false);
    ctrl(w, 'c');
    CHECK(view.has_selection() && clipboard.get_text(&copied) && copied.view().equals("Line 1 of page 1 is about water and knots.\nLine 2 of"));
    w.render();
    battery_test::shot(screen, w, "pdf-selected");
    press(w, key::kRight, static_cast<uint8_t>(modifier::kLeftShift | modifier::kLeftControl));
    press(w, key::kLeft, modifier::kLeftShift);
    press(w, key::kDown, modifier::kLeftShift);
    CHECK(view.selection_end().index > view.selection_start().index + 60);
    press(w, key::kEscape);
    CHECK(!view.has_selection() && !view.can_copy());
    ctrl(w, 'a');
    ctrl(w, 'c');
    CHECK(clipboard.get_text(&copied) && copied.view().starts_with("Chapter 1\n") && copied.view().trimmed().ends_with("Line 10 of page 12 is about water and knots.") && copied.view().contains("zebra"));
    press(w, key::kEscape);
    // (a double click takes the word, a third click the line; the clock of the desktop stands still, so all clicks are close together)
    const Point word = place("water", false);
    click(w, word.x + 4, word.y);
    click(w, word.x + 4, word.y);
    ctrl(w, 'c');
    CHECK(clipboard.get_text(&copied) && copied.view().trimmed().equals("water"));
    click(w, word.x + 4, word.y);
    ctrl(w, 'c');
    CHECK(clipboard.get_text(&copied) && copied.view().trimmed().equals("Line 1 of page 1 is about water and knots."));
    // The menu of a right click.
    right_click(w, word.x, word.y);
    CHECK(w.popup() && click_popup_item(w, &view.menu().menu(), "Select All") && view.has_selection());
    press(w, key::kEscape);
    press(w, kHome);
    layout_checked(w);

    ctrl(w, 'f');
    CHECK(w.focus() == &v.find_box() && !v.find_button().enabled());
    type_text(w, "ZEBRA");
    CHECK(v.find_button().enabled());
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(view.has_selection() && view.selection_start().page == 2 && view.current_page() == 2 && bar.find_item("Edit", "Copy")->enabled());
    w.render();
    battery_test::shot(screen, w, "pdf-found");
    press(w, key::kF1 + 2);
    layout_checked(w);
    CHECK(view.selection_start().page == 8 && v.status() == StringView("Page 7 (9 of 12)"));
    press(w, key::kF1 + 2);
    layout_checked(w);
    CHECK(view.selection_start().page == 2 && v.status().contains("other end"));
    press(w, key::kF1 + 2, modifier::kLeftShift);
    layout_checked(w);
    CHECK(view.selection_start().page == 8);
    CHECK(v.find_box().set_text("giraffe") && v.find_next() && v.status().contains("not found") && view.selection_start().page == 8);

    // Printing: the range can be chosen; the pages arrive as large pictures.
    pt::Printer printer;
    d.set_print_service(&printer);
    ctrl(w, 'p');
    desktop::PrintDialog& print = d.print_dialog();
    layout_checked(w);
    CHECK(print.showing() && print.page_range_button().visible() && print.to_page_box().value() == 12);
    battery_test::shot(screen, w, "pdf-print");
    print.page_range_button().set_checked(true);
    print.from_page_box().set_value(2);
    print.to_page_box().set_value(3);
    print.print_button().click();
    CHECK(!print.showing() && printer.pages == 2 && printer.name == "Knots.pdf" && printer.height == 3300 && printer.width == 2550 && printer.dark > 1000 && v.status().contains("sent to the printer"));

    // A password: asked for, refused, asked for again; given up, and asked for from the menu.
    CHECK(v.accepts_drop("/Desktop/Documents/Secret.PDF", 0, 0, nullptr) && !v.accepts_drop("/Desktop/Letter.txt", 0, 0, nullptr));
    CHECK(v.open_file("/Desktop/Documents/Secret.PDF"));
    layout_checked(w);
    desktop::CredentialsDialog& password = v.password_dialog();
    CHECK(password.showing() && w.focus() == &password.password_box() && !password.user_box().parent()->visible() && password.heading_label().text().contains("Secret.PDF"));
    battery_test::shot(screen, w, "pdf-password");
    type_text(w, "wrong");
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(password.showing() && password.note().contains("not the right password") && password.password().empty());
    press(w, key::kEscape);
    layout_checked(w);
    CHECK(!password.showing() && view.page_count() == 0 && v.page_box().text().empty() && view.hint().contains("Enter Password") && bar.find_item("File", "Enter Password...")->enabled());
    CHECK(choose(w, bar, "File", "Enter Password...") && password.showing());
    type_text(w, "user");
    press(w, key::kEnter);
    layout_checked(w);
    w.render();
    CHECK(!password.showing() && view.page_count() == 1 && !tree.visible() && !bar.find_item("File", "Enter Password...")->enabled() && v.title().equals("Secret.PDF - PDF Viewer"));
    battery_test::shot(screen, w, "pdf-secret");

    // A scan has no text: the search says so. What is no PDF document, or is not there, is said in plain words.
    CHECK(v.open_file("/Desktop/Documents/Scan.pdf"));
    layout_checked(w);
    CHECK(view.page_count() == 1 && v.find_box().set_text("word") && v.find_next() && v.status().contains("pictures"));
    CHECK(v.open_file("/Desktop/Documents/Letter.pdf"));
    layout_checked(w);
    CHECK(d.notice_dialog().showing() && d.notice_dialog().message().contains("not a PDF document") && view.page_count() == 0 && view.hint().contains("Letter.pdf"));
    press(w, key::kEnter);
    CHECK(!d.notice_dialog().showing() && v.open_file("/Desktop/Documents/Gone.pdf") && d.notice_dialog().message().contains("no longer there"));
    press(w, key::kEnter);

    // By the dialog. A file that has changed is read again.
    ctrl(w, 'o');
    CHECK(d.file_dialog().showing() && d.file_dialog().name_box().set_text("/Desktop/Documents/Knots.pdf"));
    d.file_dialog().ok_button().click();
    layout_checked(w);
    CHECK(view.page_count() == 12 && pt::put(fs, "/Desktop/Documents/Knots.pdf", pdf_test::page("BT /F 12 Tf 10 50 Td (Short) Tj ET")) && v.open_file("/Desktop/Documents/Knots.pdf") && view.page_count() == 1);

    // A small window: the controls go to more rows, nothing is cut off.
    (v.host() ? v.host() : &v)->set_bounds({20, 20, 420, 420});
    layout_checked(w);
    w.render();
    battery_test::shot(screen, w, "pdf-small");
    // It describes itself.
    ControlDescription about(a);
    view.describe(&about);
    CHECK(about.kind.equals("document") && about.value.view().contains("Short"));

    // Closed, it lets go of the document; opened again it is empty.
    v.close();
    CHECK(!v.manager() && view.page_count() == 0 && v.path().empty());
    CHECK(d.open_pdf_viewer() == &v && v.title().equals("PDF Viewer") && view.hint().contains("File > Open"));
    v.close();
  }
  CHECK(a.live == 0);
}
