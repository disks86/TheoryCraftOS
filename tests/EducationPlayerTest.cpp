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

// Host-side tests for the exercise player of the Education application (src/Education/Player), run by the system's own browser engine: questions made up for every
// kind of part, each with no answer, a wrong one and a right one (tests/data/education/player.js), and some answered with the keys and the pointer as a learner uses them.
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include "Allocators/Allocator.hpp"
#include "Browser/Page.hpp"
#include "Browser/PagePicture.hpp"
#include "Paint/HitTest.hpp"

using namespace browser;

namespace {

constexpr const char* kTex =
#include "Education/Player/TexScript.inc"
    ;
constexpr const char* kMarkdown =
#include "Education/Player/MarkdownScript.inc"
    ;
constexpr const char* kAlgebra =
#include "Education/Player/AlgebraScript.inc"
    ;
constexpr const char* kGraph =
#include "Education/Player/GraphScript.inc"
    ;
constexpr const char* kWidget =
#include "Education/Player/WidgetScript.inc"
    ;
constexpr const char* kExercise =
#include "Education/Player/ExerciseScript.inc"
    ;
constexpr const char* kStyle =
#include "Education/Player/PlayerStyle.inc"
    ;
// (the body of the page that CoursePages.cpp makes, without its data: the questions' script adds that)
constexpr const char* kPage =
    "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>Player</title><link rel=\"stylesheet\" href=\"player/style.css\"></head><body><header><h1 id=\"title\"></h1>"
    "<div class=\"goal-row\"><span id=\"goal\"></span><span id=\"dots\" role=\"img\"></span><span class=\"track\"><span id=\"bar\"></span></span><span id=\"part\"></span></div></header>"
    "<main><div id=\"question\"></div><div id=\"hints\"></div></main><footer><button type=\"button\" id=\"check\" class=\"main\">Check</button><button type=\"button\" id=\"hint\">Get a hint</button>"
    "<button type=\"button\" id=\"next\" hidden>Next question</button><div id=\"said\" role=\"status\"></div></footer><script src=\"player/tex.js\"></script><script src=\"player/markdown.js\"></script>"
    "<script src=\"player/algebra.js\"></script><script src=\"player/graph.js\"></script><script src=\"player/widget.js\"></script><script src=\"test.js\"></script><script src=\"player/exercise.js\"></script>"
    "<script>if (!/only=/.test(location.search)) window.runPlayer();</script></body></html>";

int failures = 0;
void check(bool ok, const std::string& what) {
  if (ok) return;
  ++failures;
  printf("FAILED %s\n", what.c_str());
}

struct HostAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return size ? allocate_aligned(size, 64) : nullptr; }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    void* p = nullptr;
    return posix_memalign(&p, alignment < sizeof(void*) ? sizeof(void*) : alignment, size) == 0 ? p : nullptr;
  }
  void deallocate(void* p) override { free(p); }
};

std::string questions;

struct Environment final : IPageEnvironment {
  explicit Environment(allocators::IAllocator& a) : local(a), session(a), hub(a), jar(a) {}
  StorageHub local, session;
  PageHub hub;
  CookieJar jar;
  uint64_t clock = 1700000000000ull;
  bool fetch_text(StringView address, uint64_t, String* text) override {
    const struct { const char* name; const char* body; } files[] = {{"player/tex.js", kTex}, {"player/markdown.js", kMarkdown}, {"player/algebra.js", kAlgebra}, {"player/graph.js", kGraph},
                                                                  {"player/widget.js", kWidget}, {"player/exercise.js", kExercise}, {"player/style.css", kStyle}, {"/test.js", questions.c_str()}};
    for (const auto& f : files) {
      if (address.contains(f.name)) return text->assign(f.body), true;
    }
    return false;
  }
  void navigate(StringView, bool) override {}
  void set_hash(StringView) override {}
  void reload() override {}
  void history_go(int32_t) override {}
  uint32_t history_length() override { return 1; }
  void push_state(StringView, StringView, bool, bool) override {}
  void alert(StringView) override {}
  bool confirm(StringView) override { return false; }
  void scroll_to(int32_t, int32_t) override {}
  uint64_t now_ms() override { return clock; }
  uint64_t monotonic_us() override { return clock * 1000; }
  void console(int, StringView) override {}
  StorageHub& local_storage_hub() override { return local; }
  StorageHub& session_storage_hub() override { return session; }
  PageHub& page_hub() override { return hub; }
  CookieJar& cookies() override { return jar; }
};

MediaEnvironment display() {
  MediaEnvironment media;
  media.width = 820, media.height = 900;
  return media;
}

// The player's page, drawn again after everything that happens, as in the window.
struct Player {
  Player(allocators::IAllocator& a, const std::string& address) : env(a), fonts(a), picture(a), page(a, env, StringView(address.data(), address.size()), display(), true) {
    fonts.add_bundled_fonts();
    page.set_script_limits(uint64_t{1} << 36, 512u << 20);      // (all the questions in one page)
    page.set_layout_fonts(&fonts);
    page.load(kPage);
    run(20);
  }
  void run(int frames) {
    for (int i = 0; i < frames; ++i) {
      if (page.changed()) check(page.render_picture(&picture, fonts), "the page was not drawn");
      env.clock += 10;
      page.run_due_timers(static_cast<double>(env.clock));
    }
  }
  std::string log() { return std::string(page.log().data(), page.log().size()); }
  std::string last(const char* what) {      // the rest of the last line of the log that begins so
    const std::string text = log();
    const size_t at = text.rfind(what);
    if (at == std::string::npos) return {};
    const size_t from = at + std::string(what).size();
    return text.substr(from, text.find('\n', from) - from);
  }
  void key(Page::FormKey k, int times = 1, uint8_t modifiers = 0) {
    for (int i = 0; i < times; ++i) page.key(k, 0, modifiers), run(4);
  }
  void type(const char* text) {
    for (; *text; ++text) page.key(Page::FormKey::Character, *text, 0), run(1);
  }
  // Steps with Tab to the control whose label begins with `name`.
  bool tab_to(const std::string& name, uint8_t modifiers = 0) {
    for (int i = 0; i < 60; ++i) {
      key(Page::FormKey::Tab, 1, modifiers);
      if (last("focus: ").compare(0, name.size(), name) == 0) return true;
    }
    check(false, "Tab does not reach " + name);
    return false;
  }
  bool press(const std::string& name) { return tab_to(name) && (key(Page::FormKey::Enter), true); }
  std::string answer() {
    press("Check");
    run(4);
    return last("said: ");
  }
  // Takes hold of what is at (x, y), carries it by (dx, dy) and lets go.
  void drag(int32_t x, int32_t y, int32_t dx, int32_t dy) {
    for (int step = 0; step <= 5; ++step) {
      const int32_t at_x = x + dx * (step > 4 ? 4 : step) / 4, at_y = y + dy * (step > 4 ? 4 : step) / 4;
      paint::HitResult hit;
      paint::hit_test(picture.list, &page.document(), at_x, at_y, &hit);
      const auto send = [&](Page::PointerInput::Kind kind, uint8_t buttons) {
        Page::PointerInput in;
        in.kind = kind, in.buttons = buttons, in.node = hit.node, in.x = at_x, in.y = at_y;
        page.pointer(in);
      };
      if (step == 0) send(Page::PointerInput::Kind::Move, 0), send(Page::PointerInput::Kind::Down, 1);
      else if (step < 5) send(Page::PointerInput::Kind::Move, 1);
      else send(Page::PointerInput::Kind::Up, 0), page.click(hit.node, at_x, at_y);
      run(2);
    }
  }
  Environment env;
  font::FontSet fonts;
  PagePicture picture;
  Page page;
};

std::string index_of(const std::string& cases, const std::string& name) {
  int n = 0;
  for (size_t at = 0; at < cases.size(); ++n) {
    const size_t end = cases.find('|', at);
    if (end == std::string::npos) break;
    if (cases.compare(at, end - at, name) == 0) return "https://lesson.example/?only=" + std::to_string(n);
    at = end + 1;
  }
  check(false, "no question " + name);
  return "https://lesson.example/?only=0";
}

void expect(Player& p, const char* what, const char* wanted) {
  const std::string said = p.answer();
  check(said == wanted, std::string(what) + ": said \"" + said + "\", not \"" + wanted + "\"");
}

}  // namespace

int main() {
  FILE* f = fopen("tests/data/education/player.js", "rb");
  if (!f) return printf("no tests/data/education/player.js\n"), 1;
  for (int c; (c = fgetc(f)) != EOF;) questions.push_back(static_cast<char>(c));
  fclose(f);
  HostAllocator a;
  std::string cases;
  {   // every kind of part, answered by the script
    Player p(a, "https://lesson.example/");
    for (int i = 0; i < 4000 && p.last("player: ").empty(); ++i) p.run(1);
    const std::string log = p.log();
    cases = p.last("cases: ");
    for (size_t at = 0; at < log.size();) {
      const size_t end = log.find('\n', at) == std::string::npos ? log.size() : log.find('\n', at);
      const std::string line = log.substr(at, end - at);
      if (line.compare(0, 7, "cases: ") != 0) printf("%s\n", line.c_str());
      at = end + 1;
    }
    check(log.find(" tries, 0 failed") != std::string::npos, "the questions (see above)");
    check(p.page.errors() == 0, "a script had an error");
  }
  using Key = Page::FormKey;
  {   // the keys alone
    Player p(a, index_of(cases, "transformer: translation"));
    p.press("Translate");
    p.tab_to("The shape");
    p.key(Key::Left, 3);
    expect(p, "a shape moved too little", "wrong");
    p.tab_to("The shape");
    p.key(Key::Left), p.key(Key::Down, 4);
    expect(p, "a shape moved with the keys", "right");
  }
  {
    Player p(a, index_of(cases, "fill-in-the-blank"));
    expect(p, "empty blanks", "wait");
    p.press("cat"), p.press("dog"), p.press("dog");
    expect(p, "blanks filled with the keys", "right");
  }
  {
    Player p(a, index_of(cases, "sorter"));
    p.tab_to("1");
    for (int i = 0; i < 2; ++i) p.key(Key::Left);      // (to the first place, with the focus still on it)
    check(p.last("focus: ").compare(0, 1, "1") == 0, "a card that was moved lost the focus");
    p.tab_to("3");
    for (int i = 0; i < 2; ++i) p.key(Key::Right);
    expect(p, "cards sorted with the keys", "right");
  }
  {
    Player p(a, index_of(cases, "graph: circle"));
    p.tab_to("Center");
    p.key(Key::Left), p.key(Key::Down);
    expect(p, "a circle that is too small", "wrong");
    p.tab_to("Radius");
    p.key(Key::Right);
    expect(p, "a circle drawn with the keys", "right");
  }
  {
    Player p(a, index_of(cases, "unit-input"));
    p.key(Key::Tab, 1);
    p.tab_to("Your answer");
    p.type("5.30 N");
    expect(p, "a quantity that was typed", "right");
  }
  {   // the pointer: the handle of the number line and a tile
    Player p(a, index_of(cases, "number-line"));
    p.tab_to("Number");
    const std::string at = p.last("focus: ");
    int x = 0, y = 0;
    const size_t place = at.rfind('@');
    check(place != std::string::npos && sscanf(at.c_str() + place, "@%d,%d", &x, &y) == 2, "where the handle is: " + at);
    p.drag(x, y, 2000, 0);
    expect(p, "the number line, dragged to its end", "wrong");
    p.tab_to("Number");
    p.key(Key::Left, 5);      // (from 4 to 1.5 by halves)
    expect(p, "the number line, then with the keys", "right");
  }
  {
    Player p(a, index_of(cases, "fill-in-the-blank"));
    const auto place = [&](const char* name, int* x, int* y) { p.tab_to(name); const std::string at = p.last("focus: "); const size_t k = at.rfind('@'); check(k != std::string::npos && sscanf(at.c_str() + k, "@%d,%d", x, y) == 2, at); };
    int x = 0, y = 0, to_x = 0, to_y = 0;
    for (const auto& [tile, blank] : {std::pair{"cat", "Blank 1"}, std::pair{"dog", "Blank 3"}, std::pair{"dog", "Blank 2"}}) {
      place(blank, &to_x, &to_y);
      place(tile, &x, &y);
      p.drag(x, y, to_x - x, to_y - y);
    }
    expect(p, "tiles dragged into the blanks", "right");
  }
  {
    Player p(a, index_of(cases, "sorter"));
    for (const char* card : {"1", "3"}) {
      p.tab_to(card);
      const std::string at = p.last("focus: ");
      int x = 0, y = 0;
      const size_t k = at.rfind('@');
      check(k != std::string::npos && sscanf(at.c_str() + k, "@%d,%d", &x, &y) == 2, at);
      p.drag(x, y, *card == '1' ? -x + 2 : 300, 0);
    }
    expect(p, "cards dragged into their order", "right");
  }
  if (failures) return printf("%d education player checks failed\n", failures), 1;
  printf("education player tests passed\n");
  return 0;
}
