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
// Education (src/Desktop/EducationWindow) with the made-up course of tests/EducationTestData.hpp and a pretended server: the first run, adding a course, getting
// parts of it, the lessons, an exercise answered with the keyboard, learning without a network, learners, deleting and an update. No threads run here, so
// everything asked for is there when the key was pressed.
#include "../EducationTestData.hpp"

namespace education_ui_test {

int32_t row(allocators::IAllocator& a, gui::ListView& list, const char* title) {
  String cell(a);
  for (uint32_t i = 0; i < list.item_count(); ++i)
    if (list.item_text(i, 0, &cell) && cell == title) return static_cast<int32_t>(i);
  return -1;
}
std::string cell(allocators::IAllocator& a, gui::ListView& list, const char* title, uint32_t column) {
  String text(a);
  const int32_t i = row(a, list, title);
  return i >= 0 && list.item_text(static_cast<uint32_t>(i), column, &text) ? text.c_str() : "(none)";
}

}  // namespace education_ui_test

static void ui_guide_education() {
  printf("Education\n");
  namespace et = education_ui_test;
  using namespace hardware;
  using E = desktop::EducationWindow;
  TestAllocator a;
  {
    Screen screen(a, 1000, 700);
    filesystem::RamFileSystem fs(a);
    for (const char* folder : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    edutest::FakeStudio studio;
    edutest::School school(a);
    school.questions = edutest::zip(a, {{"exercise.json", R"({"all_assessment_items": ["q1"], "mastery_model": "m_of_n", "m": 2, "n": 3, "randomize": true})"},
                                        {"q1.json", R"({"question": {"content": "What is 3 + 4?\n\n[[☃ numeric-input 1]]", "images": {}, "widgets": {"numeric-input 1": {"type": "numeric-input", "graded": true, "static": false,
                                          "options": {"answers": [{"value": 7, "status": "correct", "simplify": "required", "strict": false, "maxError": null, "message": ""}], "size": "normal", "coefficient": false, "labelText": ""}}}},
                                          "hints": [{"content": "Count on from 3.", "images": {}, "widgets": {}}]})"}});
    school.program = edutest::zip(a, {{"index.html", "<!DOCTYPE html><title>Number app</title><body style=\"background:#204080\"><p id=t>app</p><script src=\"code/run.js\"></script>"}, {"code/run.js", "document.getElementById('t').textContent = 'it runs'; document.title = 'it runs'"}});
    if (FILE* f = fopen("tests/data/pdf/enc_rc128.pdf", "rb")) {      // (one that opens without a password)
      char buffer[4096];
      school.pdf.clear();
      for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) school.pdf.append(buffer, n);
      fclose(f);
    }
    school.serve(a, &studio);
    studio.put("/api/public/v1/channels", "[{\"id\": \"" + school.channel + "\", \"name\": \"School\", \"language\": \"en\", \"description\": \"Numbers and stories\", \"total_resource_count\": 10, \"version\": 1, \"published_size\": 2700000},"
               "{\"id\": \"" + edutest::id('c', 2) + "\", \"name\": \"Escuela\", \"language\": \"es\", \"description\": \"Cuentos\", \"total_resource_count\": 7, \"version\": 1, \"published_size\": 1000},"
               "{\"id\": \"" + edutest::id('c', 3) + "\", \"name\": \"Gone course\", \"language\": \"en\", \"description\": \"\", \"total_resource_count\": 7, \"version\": 1, \"published_size\": 1000}]");
    uint64_t now = 1000000;
    desktop::Desktop d(a, screen.renderer, nullptr, nullptr);
    education::EducationHost host;
    host.network = &studio;
    host.clock = {[](void* ms) { return *static_cast<uint64_t*>(ms); }, [](void* ms, uint32_t n) { *static_cast<uint64_t*>(ms) += n; }, &now};
    host.today = [](void*) -> uint64_t { return 1797000000; };
    d.set_education_host(host);
    d.set_file_system(&fs);
    Window& w = d.window();
    E* opened = d.open_education();
    CHECK(opened && opened == &d.education_window() && d.open_education() == opened && opened->service());      // (one window)
    if (!opened || !opened->service()) return;
    E& e = *opened;
    MenuBar& bar = e.menu_bar();
    const auto shot = [&](const char* name) {
      layout_checked(w);
      battery_test::shot(screen, w, name);
    };
    layout_checked(w);
    CHECK(e.title().equals("Education") && standard_menu_order(bar) && menus_have_access_keys(e, bar) && help_menu_ends_in_about(bar, "Education"));
    CHECK(bar.menu(0)->item(bar.menu(0)->item_count() - 1)->text.view().equals("Exit"));

    // The first run: there is nothing to learn from, so the library is shown, and its list is fetched by itself. What there is nothing for is disabled.
    CHECK(e.tabs().selected_page() == E::kLibrary && e.courses().item_count() == 2 && et::row(a, e.courses(), "School") >= 0 && et::row(a, e.courses(), "Escuela") < 0);
    CHECK(!e.add_button().enabled() && !e.stop_button().enabled() && !e.open_button().enabled() && !e.next_button().enabled());
    shot("education-library");
    e.show_page(E::kLearn);
    layout_checked(w);
    CHECK(e.contents().item_count() == 0 && e.path().contains("Library") && !e.open_button().enabled() && !e.download_button().enabled() && e.reader().page_title().empty());
    shot("education-welcome");
    e.show_page(E::kLibrary);
    e.language_choice().set_selected_index(0);
    e.refresh();
    CHECK(e.filter_box().set_text("cuentos") && e.courses().item_count() == 1 && et::row(a, e.courses(), "Escuela") == 0);
    CHECK(e.filter_box().set_text("") && e.courses().item_count() == 3);

    // A course that the server does not have: said in plain words. Then one that it has, with the keyboard.
    e.courses().select_item(et::row(a, e.courses(), "Gone course"));
    CHECK(e.add_button().enabled() && e.add_selected() && e.status().contains("Gone course"));
    shot("education-failed");
    w.set_focus(&e.courses());
    e.courses().select_item(et::row(a, e.courses(), "School"));
    press(w, key::kEnter);
    CHECK(et::cell(a, e.courses(), "School", 4).find("Contents only") == 0 && !e.add_button().enabled());
    shot("education-added");
    press(w, key::kEnter);      // (now it opens it)
    layout_checked(w);
    CHECK(e.tabs().selected_page() == E::kLearn && e.contents().item_count() == 2 && e.path() == "School" && w.focus() == &e.contents());

    // One topic is downloaded, and then read without a network.
    e.contents().select_item(et::row(a, e.contents(), "Maths"));
    CHECK(et::cell(a, e.contents(), "Maths", 1) == "Not downloaded" && e.download_selected() && et::cell(a, e.contents(), "Maths", 1) == "0 of 3 finished");
    CHECK(et::cell(a, e.contents(), "Reading", 1) != "Not downloaded");      // (the same film is in it too)
    studio.offline = true;
    const uint32_t asked = studio.asked;
    press(w, key::kEnter);
    CHECK(e.path() == "School > Maths" && e.contents().item_count() == 3 && et::row(a, e.contents(), "Teaching numbers") < 0);
    CHECK(choose(w, bar, "View", "Materials for Teachers") && e.contents().item_count() == 4 && et::cell(a, e.contents(), "Teaching numbers", 1).find("Not here") == 0);
    CHECK(choose(w, bar, "View", "Materials for Teachers") && e.contents().item_count() == 3);
    e.contents().select_item(et::row(a, e.contents(), "Adding exercise"));
    CHECK(e.about().contains("License: CC BY") && e.about().contains("About this"));
    shot("education-topic");

    // An exercise: two right answers in a row of three finish it.
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(e.reader().script_errors() == 0 && e.reader().page_title() == StringView("Adding exercise") && e.next_button().enabled());
    if (e.reader().script_errors()) printf("%s\n", e.reader().script_log().data());
    shot("education-exercise");
    const auto settle = [&] {      // (the page's timers and answers)
      for (int i = 0; i < 12; ++i) {
        now += 50;
        d.step(now * 1000);
      }
    };
    settle();
    CHECK(et::cell(a, e.contents(), "Adding exercise", 1) == "New");
    type_text(w, "7");
    press(w, key::kEnter);
    settle();
    CHECK(et::cell(a, e.contents(), "Adding exercise", 1) == "50 % done");
    shot("education-answer");
    press(w, key::kEnter);      // (the next question)
    settle();
    type_text(w, "7");
    press(w, key::kEnter);
    settle();
    CHECK(et::cell(a, e.contents(), "Adding exercise", 1) == "Finished");
    shot("education-finished");

    // The app runs, in its own place; its links lead nowhere else without a question.
    press(w, key::kA + 13, modifier::kLeftControl);      // Ctrl+N
    layout_checked(w);
    CHECK(e.reader().page_title() == StringView("it runs") && e.reader().script_errors() == 0);
    shot("education-app");
    const std::string home = edutest::text(e.reader().address());
    CHECK(e.reader().navigate("https://example.org/") && e.question().showing() && e.question().default_choice() == MessageDialog::Choice::Accept);
    shot("education-web");
    press(w, key::kEscape);
    CHECK(!e.question().showing() && edutest::text(e.reader().address()) == home);
    for (int i = 0; i < 40; ++i) {      // (the time spent in it counts)
      now += 500;
      d.step(now * 1000);
    }
    CHECK(et::cell(a, e.contents(), "Number app", 1) != "New");
    press(w, key::kA + 3, modifier::kLeftControl);      // Ctrl+D: done with it
    CHECK(et::cell(a, e.contents(), "Number app", 1) == "Finished" && bar.find_item("Learn", "Start Over"));
    CHECK(studio.asked == asked);      // (nothing went out)

    // A film page is made although this film is none; the next lesson of another topic that is here is the same film.
    e.contents().select_item(et::row(a, e.contents(), "Adding numbers"));
    CHECK(e.open_selected() && e.reader().page_title() == StringView("Adding numbers") && e.reader().script_errors() == 0);
    shot("education-video");
    press(w, key::kUp, modifier::kLeftAlt);
    CHECK(e.path() == "School" && e.contents().item_count() == 2);
    studio.offline = false;

    // A book and a document.
    e.contents().select_item(et::row(a, e.contents(), "Reading"));
    CHECK(e.download_selected() && et::cell(a, e.contents(), "Reading", 1) == "0 of 5 finished" && e.open_selected());
    CHECK(et::cell(a, e.contents(), "Activity", 1) == "Cannot be shown here");
    e.contents().select_item(et::row(a, e.contents(), "Activity"));
    CHECK(!e.open_button().enabled() && !e.download_button().enabled() && e.about().contains("H5P"));
    e.contents().select_item(et::row(a, e.contents(), "A story"));
    CHECK(e.open_selected() && e.reader().address().contains(".app.internal/"));
    shot("education-book");
    e.contents().select_item(et::row(a, e.contents(), "Paper"));
    CHECK(e.open_selected() && e.document().visible() && !e.reader().visible() && e.document().page_count() > 0);
    d.step(now * 1000);
    shot("education-document");
    CHECK(et::cell(a, e.contents(), "Paper", 1) != "New");
    e.contents().select_item(et::row(a, e.contents(), "Pictures"));
    CHECK(e.open_selected() && !e.document().visible() && e.reader().visible() && e.reader().script_errors() == 0);
    shot("education-slides");
    e.contents().select_item(et::row(a, e.contents(), "Song"));
    CHECK(e.open_selected() && e.reader().script_errors() == 0);
    shot("education-song");

    // Searching: Ctrl+F, the words, Enter.
    press(w, key::kA + 5, modifier::kLeftControl);
    CHECK(w.focus() == &e.search_box());
    type_text(w, "adding");
    press(w, key::kEnter);
    CHECK(e.contents().item_count() == 2 && e.path().contains("adding") && e.about().contains("School"));
    shot("education-found");
    CHECK(e.search_box().set_text("xylophone") && e.search() && e.contents().item_count() == 0 && e.path().contains("xylophone"));
    e.clear_search();
    CHECK(e.path() == "School > Reading" && w.focus() == &e.search_box());
    press(w, 0x4A, modifier::kLeftAlt);      // Alt+Home: the courses, and what was begun
    CHECK(e.path() == "All courses" && et::row(a, e.contents(), "School") == 0 && e.contents().item_count() > 1);
    shot("education-home");

    // Another learner has a progress of their own.
    e.show_page(E::kLearners);
    layout_checked(w);
    CHECK(e.people().item_count() == 1 && et::cell(a, e.people(), "Learner 1", 1) == "3");
    w.set_focus(&e.name_box());
    ctrl(w, 'a');
    type_text(w, "Ada");
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(e.people().item_count() == 2 && e.learner_choice().item_count() == 2);
    e.people().select_item(et::row(a, e.people(), "Ada"));
    CHECK(!e.choose_learner() && et::cell(a, e.people(), "Ada", 1) == "0");      // (who was just added learns)
    e.people().select_item(et::row(a, e.people(), "Learner 1"));
    CHECK(e.choose_learner() && !e.choose_learner());
    e.people().select_item(et::row(a, e.people(), "Ada"));
    CHECK(e.choose_learner());
    CHECK(e.name_box().set_text("Ada L.") && e.rename_learner() && et::row(a, e.people(), "Ada L.") >= 0);
    shot("education-learners");
    e.show_page(E::kLearn);
    e.contents().select_item(0);
    CHECK(et::cell(a, e.contents(), "School", 1) == "0 of 8 finished" && e.contents().item_count() == 1);
    e.show_page(E::kLearners);
    e.people().select_item(et::row(a, e.people(), "Ada L."));
    w.set_focus(&e.people());
    press(w, key::kDelete);
    CHECK(e.question().showing() && e.question().default_choice() == MessageDialog::Choice::Decline);
    shot("education-delete-learner");
    e.question().accept_button().click();
    layout_checked(w);
    CHECK(e.people().item_count() == 1 && e.learner_choice().item_count() == 1);

    // A teacher makes a class, a lesson and a quiz, all from the keyboard where there is something to type.
    e.show_page(E::kClasses);
    layout_checked(w);
    desktop::ClassesPanel& c = e.classes();
    CHECK(c.class_choice().item_count() == 0 && !c.give_button().enabled() && c.about().contains("choose Add") && !bar.find_item("Class", "Save Report...")->enabled());
    shot("education-classes-empty");
    w.set_focus(&c.class_name());
    type_text(w, "Class 3");
    CHECK(c.add_class() && c.class_choice().selected_text() == "Class 3" && et::cell(a, c.members(), "Learner 1", 1) == "No");
    w.set_focus(&c.members());
    press(w, key::kEnter);
    layout_checked(w);
    CHECK(et::cell(a, c.members(), "Learner 1", 1) == "Yes" && c.member_button().text() == "Remove from Class");
    CHECK(c.plan_name().set_text("Week 1") && c.new_lesson() && et::cell(a, c.plans(), "Week 1", 2) == "Draft" && !c.give_button().enabled());
    e.show_page(E::kLearn);
    (void)e.go_home();
    e.contents().select_item(et::row(a, e.contents(), "School"));
    CHECK(e.open_selected());
    e.contents().select_item(et::row(a, e.contents(), "Maths"));
    w.set_focus(&e.contents());
    CHECK(bar.find_item("Class", "Add to \"Week 1\"") && bar.find_item("Class", "Add to \"Week 1\"")->enabled());
    press(w, key::kA + 11, modifier::kLeftControl);      // Ctrl+L
    CHECK(e.status() == "3 things were added to \"Week 1\".");
    CHECK(c.plan_name().set_text("Quiz 1") && c.new_quiz() && e.add_to_plan() && e.status() == "Added to \"Quiz 1\"." && !e.add_to_plan());
    e.show_page(E::kClasses);
    layout_checked(w);
    CHECK(c.report().item_count() == 1 && c.question_count().selected_text() == "10" && c.give_button().enabled());
    shot("education-classes");
    CHECK(c.give_or_close() && d.notice_dialog().showing() && c.give_button().text() == "Close");      // (only one question is there)
    shot("education-few-questions");
    press(w, key::kEnter);
    c.plans().select_item(et::row(a, c.plans(), "Week 1"));
    CHECK(c.report().item_count() == 3 && c.give_or_close() && et::cell(a, c.plans(), "Week 1", 2) == "Given" && et::cell(a, c.plans(), "Week 1", 3) == "0 of 1");
    shot("education-class-lesson");

    // The learner finds both first.
    e.show_page(E::kLearn);
    (void)e.go_home();
    layout_checked(w);
    CHECK(et::row(a, e.contents(), "Quiz 1") == 0 && et::cell(a, e.contents(), "Quiz 1", 1) == "New" && et::cell(a, e.contents(), "Week 1", 1) == "2 of 3 finished" && et::cell(a, e.contents(), "Week 1", 2) == "Lesson");
    e.contents().select_item(et::row(a, e.contents(), "Week 1"));
    CHECK(e.open_selected() && e.path() == "Week 1" && e.contents().item_count() == 3);
    e.contents().select_item(0);
    CHECK(e.open_selected());
    press(w, key::kA + 13, modifier::kLeftControl);      // Ctrl+N stays in the lesson
    CHECK(e.path() == "Week 1" && e.contents().selected_item() == 1);
    shot("education-given-lesson");
    CHECK(e.go_up() && e.path() == "All courses" && e.contents().selected_item() == et::row(a, e.contents(), "Week 1"));
    e.contents().select_item(0);
    w.set_focus(&e.contents());
    press(w, key::kEnter);
    settle();
    CHECK(e.reader().page_title() == StringView("Quiz 1") && e.reader().script_errors() == 0);
    if (e.reader().script_errors()) printf("%s\n", e.reader().script_log().data());
    shot("education-quiz");
    type_text(w, "7");
    settle();
    CHECK(et::cell(a, e.contents(), "Quiz 1", 1) == "1 of 1 answered");
    press(w, key::kTab);      // Hand In (Back and Next are disabled: there is one question)
    press(w, key::kEnter);
    settle();
    shot("education-quiz-sure");
    CHECK(et::cell(a, e.contents(), "Quiz 1", 1) == "1 of 1 answered");
    press(w, key::kEnter);
    settle();
    CHECK(et::cell(a, e.contents(), "Quiz 1", 1) == "1 of 1 right" && e.reader().script_errors() == 0);
    shot("education-quiz-over");

    // The report, by learner, saved as a table.
    e.show_page(E::kClasses);
    c.plans().select_item(et::row(a, c.plans(), "Quiz 1"));
    c.report_choice().set_selected_index(1);
    layout_checked(w);
    CHECK(et::cell(a, c.report(), "Learner 1", 1) == "1 of 1, over" && et::cell(a, c.report(), "Learner 1", 2) == "1 of 1");
    shot("education-report");
    CHECK(c.save_report() && d.file_dialog().showing());
    d.file_dialog().ok_button().click();
    layout_checked(w);
    {
      UniquePointer<filesystem::IFile> table;
      char text[400] = {};
      uint64_t got = 0;
      CHECK(fs.open_file("/Desktop/Documents/Quiz 1.csv", filesystem::OpenMode::Read, &table) == filesystem::Status::Ok && table->read(0, ByteView(reinterpret_cast<uint8_t*>(text), sizeof(text) - 1), &got) == filesystem::Status::Ok);
      CHECK(std::string(text).find("\"Learner 1\",\"1 of 1, over\",\"1 of 1\"") != std::string::npos);
    }
    // Deleting asks first.
    w.set_focus(&c.plans());
    press(w, key::kDelete);
    CHECK(e.question().showing() && e.question().default_choice() == MessageDialog::Choice::Decline);
    press(w, key::kEnter);
    CHECK(c.plans().item_count() == 2 && c.ask_delete_class());
    e.question().accept_button().click();
    layout_checked(w);
    CHECK(c.class_choice().item_count() == 0 && c.plans().item_count() == 0);

    // A newer version of the course: what changed is fetched, and the progress stays.
    studio.channel(school.channel, school.index(a, 2, true));
    studio.file(school.film + "better", "mp4");
    studio.put("/api/public/v1/channels", "[{\"id\": \"" + school.channel + "\", \"name\": \"School\", \"language\": \"en\", \"description\": \"Numbers and stories\", \"total_resource_count\": 10, \"version\": 2, \"published_size\": 2700000}]");
    e.show_page(E::kLibrary);
    press(w, key::kF1 + 4);
    CHECK(et::cell(a, e.courses(), "School", 4) == "Newer version available");
    e.courses().select_item(et::row(a, e.courses(), "School"));
    CHECK(e.add_button().enabled() && e.add_button().text() == "Update");
    shot("education-update");
    CHECK(e.add_selected() && et::cell(a, e.courses(), "School", 4).find("ewer") == std::string::npos);
    if (e.courses().item_count() && et::cell(a, e.courses(), "School", 4).find("omplete") == std::string::npos) CHECK(e.download_course());
    CHECK(et::cell(a, e.courses(), "School", 4) == "Complete, works offline");

    // Deleting asks first, and the safe answer is the default; the lesson may be the one that is shown.
    w.set_focus(&e.courses());
    press(w, key::kDelete);
    CHECK(e.question().showing() && e.question().default_choice() == MessageDialog::Choice::Decline);
    shot("education-delete");
    press(w, key::kEnter);
    CHECK(!e.question().showing() && e.service()->channel(edutest::parsed(school.channel)));
    press(w, key::kDelete);
    e.question().accept_button().click();
    layout_checked(w);
    CHECK(!e.service()->channel(edutest::parsed(school.channel)) && et::cell(a, e.courses(), "School", 4).empty());
    e.show_page(E::kLearn);
    layout_checked(w);
    CHECK(e.contents().item_count() == 0);

    // From a drive that Kolibri wrote, by the dialog: without the network.
    studio.offline = true;
    for (const char* folder : {"/Drive", "/Drive/KOLIBRI_DATA", "/Drive/KOLIBRI_DATA/content", "/Drive/KOLIBRI_DATA/content/databases", "/Drive/KOLIBRI_DATA/content/storage"}) CHECK(fs.create_directory(folder) == filesystem::Status::Ok);
    const std::string index = school.index(a), file = "/Drive/KOLIBRI_DATA/content/databases/" + school.channel + ".sqlite3";
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    CHECK(fs.open_file(edutest::view(file), filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok && f->write(0, edutest::view(index).bytes(), &done) == filesystem::Status::Ok);
    f = UniquePointer<filesystem::IFile>();
    press(w, key::kA + 14, modifier::kLeftControl);
    CHECK(d.file_dialog().showing() && d.file_dialog().name_box().set_text(edutest::view(file)));
    d.file_dialog().ok_button().click();
    layout_checked(w);
    CHECK(e.service()->channel(edutest::parsed(school.channel)) && et::row(a, e.contents(), "School") == 0);

    // Tab goes round the page without getting stuck in the page view.
    w.set_focus(&e.search_box());
    bool back = false;
    for (int i = 0; i < 40 && !back; ++i) {
      press(w, key::kTab);
      back = w.focus() == &e.search_box();
    }
    CHECK(back && menus_have_access_keys(e, bar));

    // Closed and opened again.
    e.close();
    CHECK(!e.manager() && d.open_education() == &e);
    layout_checked(w);
    CHECK(e.contents().item_count() > 0);
  }
  CHECK(a.live == 0 && edutest::ChannelMaker::failures == 0);
}
