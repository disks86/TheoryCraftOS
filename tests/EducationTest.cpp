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
// Education without threads: the list of channels, the index of a channel (also a damaged one), downloads that break off or arrive wrong, what is deleted and what
// stays, updates, import, learners and the rules for what counts as learned, and the pages. With TCOS_EDUCATION_SAMPLES set to a folder with db/<channel>.sqlite3,
// files/<md5>.<ending> and channels.json, also real ones.
#include <dirent.h>
#include <stdlib.h>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <vector>
#include "Education/H5p.hpp"
#include "EducationTestData.hpp"
#include "FileSystem/SystemLayout.hpp"

using namespace education;
using namespace edutest;

namespace {

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  int64_t fail_after = -1;      // (so many allocations work)
  void* allocate(uint64_t size) override {
    if (fail_after == 0) return nullptr;
    if (fail_after > 0) --fail_after;
    ++live;
    return malloc(size ? size : 1);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
} g_a;

int g_failed = 0, g_checks = 0;
#define CHECK(x) do { ++g_checks; if (!(x)) { ++g_failed; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

uint64_t g_now = 1000;
const Clock kClock{[](void*) { return g_now; }, [](void*, uint32_t ms) { g_now += ms; }, nullptr};

struct Setup {
  filesystem::RamFileSystem files{g_a};
  FakeStudio studio;
  School school{g_a};
  UniquePointer<CourseService> service;
  UniquePointer<CoursePages> pages;
  Setup() { school.serve(g_a, &studio); begin(); }
  void begin() {      // also: the computer is started again
    pages.reset();
    service.reset();
    EducationHost h;
    h.files = &files;
    h.network = &studio;
    h.clock = kClock;
    h.today = [](void*) { return uint64_t{1700000000} + g_now / 1000; };
    service = UniquePointer<CourseService>::make(g_a, g_a, h);
    service->start();
    pages = UniquePointer<CoursePages>::make(g_a, static_cast<ICourses&>(*service), g_a);
  }
  SharedPointer<Channel> channel() { return service->channel(parsed(school.channel)); }
  Lesson lesson(const std::string& node) {
    Lesson l;
    CHECK(service->lesson(parsed(node), &l));
    return l;
  }
  bool here(const std::string& node) { return service->is_here(lesson(node)); }
  bool add() { return service->add_channel(parsed(school.channel), "School"); }
  bool get(const std::string& node) { const auto c = channel(); return service->download(*c, c->find(parsed(node))); }
  std::string result() {
    EducationStatus s(g_a);
    CHECK(service->status(&s));
    return text(s.result) + (s.failed ? " (failed)" : "") + (s.stopped ? " (stopped)" : "");
  }
  struct Got { uint32_t status = 0; std::string headers, body; bool answered = false; };
  Got ask(const std::string& url, const std::string& from = "", const char* method = "GET", const std::string& body = "") {
    browser::NetRequest q;
    browser::NetResponse r(g_a);
    q.method = method, q.url = view(url), q.initiator = view(from), q.body = view(body).bytes();
    Got g;
    g.answered = pages->exchange(q, &r);
    g.status = r.status, g.headers = text(r.headers), g.body = text(StringView(r.body.view()));
    return g;
  }
};

bool has(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

void ids() {
  Id i;
  String out(g_a);
  CHECK(parse_id("c9d7f950ab6b5a1199e3d6c10d7f0103", &i) && append_id(i, &out) && out == "c9d7f950ab6b5a1199e3d6c10d7f0103");
  CHECK(parse_id("C9D7F950-AB6B-5A11-99E3-D6C10D7F0103", &i) && i.high == 0xc9d7f950ab6b5a11ull && i.low == 0x99e3d6c10d7f0103ull);
  for (const char* bad : {"", "c9d7f950ab6b5a1199e3d6c10d7f010", "c9d7f950ab6b5a1199e3d6c10d7f01033", "g9d7f950ab6b5a1199e3d6c10d7f0103", "../../../../../../../../etc/pass", "c9d7f950ab6b5a1199e3d6c10d7f010`"}) CHECK(!parse_id(bad, &i));
}

void catalog() {
  const std::string json = R"([{"id": "c9d7f950ab6b5a1199e3d6c10d7f0103", "name": "zebra\nschool", "language": "es-MX", "included_languages": ["en", "fr"], "description": "D", "total_resource_count": 5, "version": 7,
    "kind_count": [{"count": 2, "kind_id": "video"}, {"count": 9, "kind_id": "topic"}, {"count": 3, "kind_id": "h5p"}], "published_size": 4238745761.0, "icon_encoding": "data:x"},
    {"id": "nonsense", "name": "bad"}, {"id": "19d7f950ab6b5a1199e3d6c10d7f0103", "name": "Apple", "kind_count": null, "total_resource_count": 4, "published_size": null}])";
  ChannelOffers o(g_a), again(g_a);
  CHECK(parse_channels(g_a, view(json), &o) && o.count() == 2);
  CHECK(o[0]->name == "Apple" && o[0]->things == 4 && o[0]->bytes == 0);
  CHECK(o[1]->name == "zebra school" && o[1]->bytes == 4238745761ull && o[1]->things == 5 && o[1]->version == 7 && o[1]->languages == "en fr" && o[1]->counts[static_cast<int>(Kind::H5p)] == 3);
  String kept(g_a), name(g_a);
  CHECK(write_channels(g_a, o.view(), &kept) && parse_channels(g_a, kept, &again) && again.count() == 2 && again[1]->bytes == o[1]->bytes && again[1]->things == 5 && again[1]->languages == "en fr" && again[0]->things == 4);
  CHECK(append_language("es-MX", &name) && name == "Spanish (Mexico)");
  name.clear();
  CHECK(append_language("xx", &name) && name == "xx");
  for (uint64_t n = 0; n < json.size(); n += 3) (void)parse_channels(g_a, view(json).first(n), &again);
  CHECK(again.count() == 2);      // (what is no list changes nothing)
}

void mastery() {
  CHECK((parse_mastery(g_a, R"({"type": "m_of_n", "m": 5, "n": 7})", 20) == Mastery{5, 7}));
  CHECK((parse_mastery(g_a, R"({"type": "m_of_n", "m": "3", "n": "5"})", 20) == Mastery{3, 5}));
  CHECK((parse_mastery(g_a, R"({"type": "num_correct_in_a_row_10"})", 20) == Mastery{10, 10}));
  CHECK((parse_mastery(g_a, R"({"type": "do_all"})", 12) == Mastery{12, 12}));
  CHECK((parse_mastery(g_a, R"({"type": "do_all"})", 0) == Mastery{3, 5}));
  CHECK((parse_mastery(g_a, R"({"type": "m_of_n", "m": 9, "n": 4})", 20) == Mastery{4, 4}));
  for (const char* odd : {"", "{", "[]", "null", R"({"type": "m_of_n", "m": -1, "n": 1e300})"}) CHECK((parse_mastery(g_a, odd, 20) == Mastery{3, 5}));

  Study s;
  const Mastery goal{3, 5};
  s.answer(true, goal), s.answer(false, goal), s.answer(true, goal);
  CHECK(!s.complete && s.part == 666 && s.answers == 3 && s.right == 2);
  s.answer(false, goal), s.answer(false, goal);
  CHECK(!s.complete && s.part == 666);      // 1 0 1 0 0
  s.answer(true, goal);
  CHECK(!s.complete && s.part == 666);      // 0 1 0 0 1
  s.answer(true, goal);
  CHECK(s.complete && s.part == Study::kWhole);      // 1 0 0 1 1
  for (int i = 0; i < 9; ++i) s.answer(false, goal);
  CHECK(s.complete && s.part == Study::kWhole);
  Study all;
  const Mastery hundred{100, 100};
  for (int i = 0; i < 63; ++i) all.answer(true, hundred);
  CHECK(!all.complete);
  all.answer(true, hundred);
  CHECK(all.complete);
  Study v;
  v.played(50, 100);
  CHECK(v.part == 500 && !v.complete);
  v.played(40, 100);
  CHECK(v.complete && v.seconds == 90);
  Study odd;
  odd.played(50, 0), odd.read(3, 0);
  CHECK(odd.part == 0 && !odd.complete);
  odd.read(3, 4);
  CHECK(odd.part == 750);
  odd.read(1, 4);
  CHECK(odd.part == 750);
  odd.used(0xFFFFFFFF), odd.used(0xFFFFFFFF);
  CHECK(odd.complete && odd.seconds == 0xFFFFFFFF);
}

Channel::Result open_bytes(const std::string& bytes, SharedPointer<Channel>* out) {
  filesystem::RamFileSystem files(g_a);
  database::sqlite::FileRegistry registry(g_a);
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  CHECK(files.open_file("/x.sqlite3", filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok && f->write(0, view(bytes).bytes(), &done) == filesystem::Status::Ok);
  f.reset();
  return Channel::open(g_a, registry, files, "/x.sqlite3", out);
}

void index() {
  School school(g_a);
  const std::string bytes = school.index(g_a);
  SharedPointer<Channel> c;
  CHECK(open_bytes(bytes, &c) == Channel::Result::Ok);
  if (!c) return;
  CHECK(c->name() == "School" && c->id() == parsed(school.channel) && c->version() == 1 && c->nodes().size() == 13);
  const uint32_t maths = c->find(parsed(school.maths)), video = c->find(parsed(school.video));
  CHECK(c->node(0).child == maths && c->node(maths).parent == 0 && c->node(maths).child == video && c->node(0).end == 13 && c->node(maths).end == 6);
  CHECK(c->title(video) == "Adding numbers" && c->node(video).seconds == 100 && c->text(c->node(video).license) == "CC BY, Owner");
  CHECK(c->files(c->node(video)).size() == 3);      // (no French, no thumbnail)
  const Node& e = c->node(c->find(parsed(school.exercise)));
  CHECK((e.mastery == Mastery{2, 3}) && e.questions == 3 && e.random);
  uint32_t children = 0;
  for (uint32_t i = c->node(0).child; i != kNoNode; i = c->node(i).next) ++children;
  CHECK(children == 2);

  // Rows that contradict each other: a topic inside itself, a thing without one, two of the same number.
  ChannelMaker odd(g_a, id('c', 5), "Odd", 1);
  odd.node(id('1', 1), "Inside itself", "topic", id('1', 1), id('1', 1));
  odd.node(id('1', 2), "In something later", "topic", id('1', 3), id('1', 2));
  odd.node(id('1', 3), "Later", "topic", id('1', 2), id('1', 3));
  odd.node("nonsense", "No number", "video", id('1', 3), "x");
  odd.node(id('1', 4), "In nothing", "unheard", id('9', 9), "x");
  odd.file(id('9', 9), "x", "mp4", "high_res_video");
  odd.file(id('1', 4), "x", "exe", "high_res_video");
  odd.mastery(id('9', 9), "{", 1);
  CHECK(open_bytes(odd.finish(), &c) == Channel::Result::Ok && c->nodes().size() == 5);
  for (uint32_t i = 1; i < c->nodes().size(); ++i) CHECK(c->node(i).parent < i && c->node(i).end > i && c->node(i).end <= c->node(c->node(i).parent).end);

  // Older layouts lack columns.
  ChannelMaker old(g_a, id('c', 6), "Old", 1);
  old.run("DROP TABLE content_contentnode");
  old.run("CREATE TABLE content_contentnode (id char(32), title text, kind text, lft integer, parent_id char(32))");
  old.run("INSERT INTO content_contentnode VALUES ('" + id('c', 6) + "', 'Old', 'topic', 1, NULL)");
  old.run("INSERT INTO content_contentnode VALUES ('" + id('2', 1) + "', 'Film', 'video', 2, '" + id('c', 6) + "')");
  CHECK(open_bytes(old.finish(), &c) == Channel::Result::Ok && c->nodes().size() == 2 && c->node(1).content == c->node(1).id);

  ChannelMaker other(g_a, id('c', 7), "Other", 1);
  other.run("DROP TABLE content_channelmetadata");
  CHECK(open_bytes(other.finish(), &c) == Channel::Result::NotAChannel);
  CHECK(open_bytes("", &c) != Channel::Result::Ok && open_bytes("hello", &c) != Channel::Result::Ok);

  // Damaged ones: anything may come of it but a wrong access or an endless loop.
  for (uint64_t n = 0; n < bytes.size(); n += 997) (void)open_bytes(bytes.substr(0, n), &c);
  uint32_t seed = 7, good = 0;
  for (int i = 0; i < 400; ++i) {
    std::string b = bytes;
    for (int k = 0; k < 3; ++k) seed = seed * 1103515245 + 12345, b[(seed >> 8) % b.size()] ^= static_cast<char>(1 << (seed & 7));
    good += open_bytes(b, &c) == Channel::Result::Ok;
  }
  CHECK(good > 20);
  // Without memory at any moment.
  const int live = g_a.live;
  for (int64_t n = 0; n < 4000; n += 37) {
    filesystem::RamFileSystem files(g_a);
    database::sqlite::FileRegistry registry(g_a);
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    (void)files.open_file("/x.sqlite3", filesystem::OpenMode::CreateTruncate, &f);
    (void)f->write(0, view(bytes).bytes(), &done);
    f.reset();
    SharedPointer<Channel> none;
    g_a.fail_after = n;
    (void)Channel::open(g_a, registry, files, "/x.sqlite3", &none);
    g_a.fail_after = -1;
  }
  c = SharedPointer<Channel>();
  CHECK(g_a.live <= live);
}

void downloads() {
  Setup t;
  const School& s = t.school;
  CHECK(t.add());
  CHECK(has(t.result(), "The table of contents is here") && t.channel());
  if (!t.channel()) return;
  Amount a = t.service->amount(*t.channel(), 0);
  CHECK(a.things == 8 && a.here == 0 && a.cannot_show == 1 && a.missing == a.bytes && a.bytes == s.film.size() + s.english.size() + s.questions.size() + s.program.size() + s.epub.size() + s.slide1.size() + s.slide2.size() + s.pdf.size() + s.mp3.size());
  CHECK(!t.here(s.video));

  // The connection breaks again and again, but something arrives every time.
  t.studio.break_after = 700000;
  CHECK(t.get(s.video) && t.here(s.video) && t.studio.broken > 0);
  CHECK(!t.here(s.exercise) && t.here(s.copy));
  t.studio.break_after = 0;
  CHECK(!t.get(s.video));      // (nothing is missing)
  const ContentFile* file = nullptr;
  CHECK(look_of(t.service->store(), t.lesson(s.video), &file) == Look::Page && file && file->bytes == s.film.size());

  // No network: it waits, also over a restart, and what is here can be used.
  t.studio.offline = true;
  CHECK(t.get(s.maths) && has(t.result(), "(failed) (stopped)"));
  t.begin();
  CHECK(has(t.result(), "(stopped)") && t.here(s.video) && !t.here(s.exercise) && t.service->is_waiting(parsed(s.channel), parsed(s.maths)));
  CHECK(!t.service->remove_channel(parsed(s.channel)));
  t.studio.offline = false;
  CHECK(t.service->resume() && t.here(s.exercise) && t.here(s.app) && !has(t.result(), "stopped"));
  a = t.service->amount(*t.channel(), t.channel()->find(parsed(s.maths)));
  CHECK(a.things == 3 && a.here == 3 && a.missing == 0);

  // One file is gone on the server, one is another than it should be: the rest arrives.
  const std::string m = md5(s.mp3), e = md5(s.epub);
  t.studio.drop("/content/storage/" + m.substr(0, 1) + "/" + m.substr(1, 1) + "/" + m + ".mp3");
  t.studio.put("/content/storage/" + e.substr(0, 1) + "/" + e.substr(1, 1) + "/" + e + ".epub", std::string(s.epub.size(), 'x'));
  CHECK(t.get(s.reading) && has(t.result(), "(failed)") && !t.here(s.sound) && !t.here(s.book) && t.here(s.slides) && t.here(s.paper));
  s.serve(g_a, &t.studio);
  CHECK(t.get(s.reading) && t.here(s.sound) && t.here(s.book) && has(t.result(), "Ready"));
  CHECK(t.service->amount(*t.channel(), 0).here == 8);

  // For teachers
  t.service->set_teaching(true);
  CHECK(t.service->amount(*t.channel(), 0).things == 9 && !t.here(s.coach) && t.get(s.maths) && t.here(s.coach));
  t.service->set_teaching(false);

  // Deleting a topic leaves what another one has.
  t.pages->let_go();
  CHECK(t.service->remove(*t.channel(), t.channel()->find(parsed(s.maths))) && !t.here(s.exercise) && t.here(s.copy) && t.here(s.video) && t.here(s.sound));
  // The list of files survives, and is made again when it is lost.
  t.begin();
  CHECK(!t.here(s.exercise) && t.here(s.sound));
  CHECK(t.files.remove(filesystem::layout::kEducationFiles) == filesystem::Status::Ok);
  t.begin();
  CHECK(!t.here(s.exercise) && t.here(s.sound) && t.here(s.paper));
  CHECK(t.service->remove_channel(parsed(s.channel)) && !t.channel());
  t.begin();
  CHECK(!t.channel() && !t.service->store().has(parsed(md5(s.film))));
}

void small_and_new() {
  Setup t;
  const School& s = t.school;
  t.service->set_small_videos(true);
  CHECK(t.add() && t.get(s.video));
  const ContentFile* file = nullptr;
  CHECK(look_of(t.service->store(), t.lesson(s.video), &file) == Look::Page && file->bytes == s.small_film.size() && !t.here(s.copy));
  t.service->set_small_videos(false);
  CHECK(!t.get(s.video));      // (one is enough)
  CHECK(t.get(s.copy) && t.get(s.exercise));

  // A newer version with another film: what was here is fetched again, the old film goes.
  t.studio.channel(s.channel, s.index(g_a, 2, true));
  t.studio.file(s.film + "better", "mp4");
  CHECK(t.add() && t.channel()->version() == 2 && t.here(s.copy) && t.here(s.exercise) && !t.here(s.sound));
  CHECK(!t.service->store().has(parsed(md5(s.film))) && t.service->store().has(parsed(md5(s.film + "better"))));
  // An index that is none changes nothing.
  t.studio.channel(s.channel, "nonsense");
  CHECK(t.add() && has(t.result(), "(failed)") && t.channel()->version() == 2 && t.here(s.copy));
}

void import() {
  Setup t;
  const School& s = t.school;
  const auto put = [&](const std::string& path, const std::string& bytes) {
    for (uint64_t i = 1; i < path.size(); ++i)
      if (path[i] == '/') (void)t.files.create_directory(view(path).first(i));
    UniquePointer<filesystem::IFile> f;
    uint64_t done = 0;
    CHECK(t.files.open_file(view(path), filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok && f->write(0, view(bytes).bytes(), &done) == filesystem::Status::Ok);
  };
  const auto store = [](const std::string& bytes, const char* ending) { const std::string m = md5(bytes); return "/usb/KOLIBRI_DATA/content/storage/" + m.substr(0, 1) + "/" + m.substr(1, 1) + "/" + m + "." + ending; };
  CHECK(t.service->import_folder("/usb") && has(t.result(), "(failed)"));
  put("/usb/KOLIBRI_DATA/content/databases/" + s.channel + ".sqlite3", s.index(g_a));
  put(store(s.film, "mp4"), s.film);
  put(store(s.questions, "perseus"), s.questions);
  put(store(s.pdf, "pdf"), std::string(s.pdf.size(), 'x'));
  t.studio.offline = true;
  CHECK(t.service->import_folder("/usb/") && t.channel() && t.here(s.video) && t.here(s.exercise) && !t.here(s.paper) && !t.here(s.sound));
  CHECK(has(t.result(), "(failed)"));      // (the paper)
  CHECK(!t.service->import_folder("/AppStore/Education"));
}

void people() {
  Setup t;
  const School& s = t.school;
  Id ann, first = t.service->learner();
  CHECK(!first.empty() && t.add() && t.get(s.maths));
  CHECK(t.service->add_learner("  Ann  ", &ann) && t.service->learner() == ann && !t.service->add_learner("   ", &ann));
  ann = t.service->learner();
  Study now;
  Report r;
  r.what = Report::What::Played, r.seconds = 30, r.place = 30;
  CHECK(t.service->report(t.lesson(s.video), r, &now) && now.part == 300 && now.last);
  CHECK(t.service->study(t.lesson(s.copy)).part == 300);      // (the same film)
  List<Lesson> recent(g_a);
  CHECK(t.service->recent(&recent) && recent.count() == 1 && recent[0].title() == "Adding numbers");
  t.begin();
  CHECK(t.service->learner() == ann && t.service->study(t.lesson(s.video)).place == 30 && t.service->amount(*t.channel(), 0).begun == 2);
  CHECK(t.service->choose_learner(first) && t.service->study(t.lesson(s.video)).part == 0);
  CHECK(t.service->finish(t.lesson(s.app)) && t.service->amount(*t.channel(), 0).done == 1 && t.service->forget(t.lesson(s.app)) && t.service->amount(*t.channel(), 0).done == 0);
  CHECK(t.service->rename_learner(ann, "Anna"));
  LearnerList list(g_a);
  CHECK(t.service->learners(&list) && list.count() == 2 && list[0]->name == "Anna" && list[0]->begun == 1 && list[0]->seconds == 30);
  CHECK(t.service->remove_learner(ann) && !t.service->remove_learner(first));
  t.begin();
  CHECK(t.service->learners(&list) && list.count() == 1 && t.service->learner() == first);
  List<Lesson> found(g_a);
  CHECK(t.service->search("ADD numb", &found) && found.count() == 1 && t.service->search("adding", &found) && found.count() == 2 && t.service->search("zzz", &found) && found.empty());

  // Damaged files of learners
  String path(g_a), bytes(g_a);
  Learner one(g_a, parsed(id('e', 1)));
  CHECK(one.rename("Bo") && one.study(parsed(id('3', 1))) && one.write(&bytes) && Learner::path_of(one.id(), &path));
  for (uint64_t n = 0; n <= bytes.size(); ++n) {
    CHECK(save_text(t.files, g_a, path, bytes.view().first(n)));
    Learner again(g_a, one.id());
    const bool good = again.load(t.files);
    CHECK(good == (n == bytes.size()));
  }
}

// Classes, lessons and quizzes
std::string question(const char* kind, const char* more = "") {
  return std::string(R"({"question": {"content": "How many? [[x 1]]", "images": {}, "widgets": {"x 1": {"type": ")") + kind + R"(", "graded": true)" + more + R"(, "options": {}}}}, "hints": []})";
}

void classroom() {
  Setup t;
  const School& s = t.school;
  t.school.questions = zip(g_a, {{"exercise.json", R"({"all_assessment_items": ["q1", "q2", "gone", "essay", "plain", "still", "q3"]})"}, {"q1.json", question("numeric-input")}, {"q2.json", question("radio")},
                                 {"essay.json", question("free-response")}, {"plain.json", R"({"question": {"content": "2 + 2", "widgets": {}}})"}, {"still.json", question("radio", R"(, "static": true)")},
                                 {"q3.json", question("expression")}, {"images/a.svg", "<svg/>"}});
  t.school.serve(g_a, &t.studio);
  CHECK(t.add() && t.get(s.maths));
  CourseService& c = *t.service;
  Id ann, bob, first = c.learner(), three, lesson, quiz, none{1, 1};
  CHECK(c.add_learner("Ann", &ann) && c.add_learner("bob", &bob));
  CHECK(!c.add_class("  ", &three) && c.add_class(" Class 3 ", &three) && c.set_member(three, ann, true) && c.set_member(three, bob, true) && c.set_member(three, bob, true) && !c.set_member(three, none, true) &&
        !c.set_member(none, ann, true) && c.is_member(three, ann) && !c.is_member(three, first));
  ClassList classes(g_a);
  CHECK(c.classes(&classes) && classes.count() == 1 && classes[0]->name == "Class 3" && classes[0]->members == 2);

  // A lesson: a topic brings what is in it, without what is for teachers, and nothing twice.
  uint32_t added = 0;
  CHECK(c.add_plan(three, "Week 1", false, &lesson) && c.give(lesson) == CourseService::Given::Empty && c.add_to_plan(lesson, t.lesson(s.exercise), &added) && added == 1);
  CHECK(c.add_to_plan(lesson, t.lesson(s.maths), &added) && added == 2 && c.add_to_plan(lesson, t.lesson(s.maths), &added) && added == 0);
  ReportList lines(g_a);
  CHECK(c.report_parts(lesson, &lines) && lines.count() == 3 && lines[0]->name == "Adding exercise" && lines[0]->of == 2);
  CHECK(c.move_part(lesson, 0, true) && !c.move_part(lesson, 0, false) && !c.move_part(lesson, 2, true) && c.report_parts(lesson, &lines) && lines[1]->name == "Adding exercise");
  AssignedList given(g_a);
  List<Lesson> things(g_a);
  String title(g_a);
  CHECK(c.learner() == bob && c.assigned(&given) && given.empty() && !c.lessons_of(lesson, &title, &things));      // (a draft)
  CHECK(c.give(lesson) == CourseService::Given::Ok && c.assigned(&given) && given.count() == 1 && given[0]->of == 3 && given[0]->from == "Class 3" && !given[0]->quiz);
  CHECK(c.lessons_of(lesson, &title, &things) && title == "Week 1" && things.count() == 3 && things[1].title() == "Adding exercise");
  CHECK(c.finish(t.lesson(s.video)) && c.assigned(&given) && given[0]->done == 1 && c.report_learners(lesson, &lines) && lines.count() == 2 && lines[0]->name == "Ann" && lines[0]->done == 0 && lines[1]->done == 1);
  CHECK(c.report_parts(lesson, &lines) && lines[0]->done + lines[1]->done + lines[2]->done == 1);
  CHECK(c.choose_learner(first) && c.assigned(&given) && given.empty() && !c.lessons_of(lesson, &title, &things));      // (not in the class)
  CHECK(c.close_plan(lesson) && !c.close_plan(lesson) && c.choose_learner(bob) && c.assigned(&given) && given.empty() && c.give(lesson) == CourseService::Given::Ok);

  // A quiz: only questions that can be checked, each once.
  CHECK(c.add_plan(three, "Quiz 1", true, &quiz) && c.add_to_plan(quiz, t.lesson(s.video), &added) && added == 0 && c.add_to_plan(quiz, t.lesson(s.maths), &added) && added == 1 && c.set_questions(quiz, 20) &&
        !c.set_questions(quiz, 0) && !c.set_questions(quiz, 65));
  const std::string place = "https://" + [&] { String digits(g_a); CHECK(append_id(quiz, &digits)); return text(digits); }() + ".quiz.internal";
  CHECK(t.ask(place + "/").status == 410 && c.give(quiz) == CourseService::Given::Ok && !c.set_questions(quiz, 5) && !c.remove_part(quiz, 0) && !c.add_to_plan(quiz, t.lesson(s.maths), &added));
  Quiz q(g_a);
  CHECK(c.quiz(quiz, &q) && q.questions.count() == 3 && !q.over && q.tried.answered == 0);
  std::string names;
  for (const auto& one : q.questions.view()) names += text(one->item) + " ";
  CHECK(has(names, "q1 ") && has(names, "q2 ") && has(names, "q3 ") && !has(names, "gone"));
  Id found;
  String address(g_a);
  CHECK(quiz_address(quiz, &address) && text(address) == place + "/" && parse_quiz_address(g_a, address, &found) && found == quiz && !parse_quiz_address(g_a, "https://example.com/", &found));
  auto g = t.ask(place + "/");
  CHECK(g.status == 200 && has(g.body, "player/quiz.js") && has(g.body, "\"answered\":[false,false,false]") && !has(g.body, "\"right\"") && t.ask(place + "/player/quiz.js", place).status == 200);
  CHECK(has(t.ask(place + "/q0/files/" + text(q.questions[0]->item) + ".json", place).body, "How many?") && has(t.ask(place + "/q2/files/images/a.svg", place).headers, "image/svg+xml"));
  for (const char* bad : {"/q3/files/q1.json", "/q/files/q1.json", "/q0/other", "/q0", "/q99999999999999999999/files/q1.json", "/none"}) CHECK(t.ask(place + bad, place).status == 404);
  const std::string stranger = "https://" + s.app + ".app.internal", right = R"({"question": 1, "correct": true})";
  CHECK(t.ask(place + "/answer", "", "POST", right).status == 403 && t.ask(place + "/answer", stranger, "POST", right).status == 403 && t.ask(place + "/", stranger).status == 403);
  for (const char* bad : {"", "{}", R"({"question": 3, "correct": true})", R"({"question": -1, "correct": true})", R"({"question": 1})"}) CHECK(t.ask(place + "/answer", place, "POST", bad).status == 400);
  g = t.ask(place + "/answer", place, "POST", right);
  CHECK(g.status == 200 && g.body == "{}" && t.ask(place + "/answer", place, "POST", R"({"question": 0, "correct": true})").status == 200 && t.ask(place + "/answer", place, "POST", R"({"question": 0, "correct": false})").status == 200);
  CHECK(c.assigned(&given) && given.count() == 2 && given[0]->quiz && given[0]->tried && given[0]->done == 2 && !given[0]->over);
  t.begin();      // (it goes on after a restart)
  CourseService& d = *t.service;
  CHECK(has(t.ask(place + "/").body, "\"answered\":[true,true,false]") && d.report_learners(quiz, &lines) && lines[1]->done == 2 && lines[1]->right == 1 && !lines[1]->over && lines[0]->begun == 0);
  g = t.ask(place + "/finish", place, "POST", "{}");
  CHECK(g.status == 200 && has(g.body, "\"right\":[false,true,false]") && t.ask(place + "/answer", place, "POST", right).status == 409 && has(t.ask(place + "/").body, "\"over\":true"));
  CHECK(d.report_parts(quiz, &lines) && lines.count() == 3 && lines[0]->done == 1 && lines[0]->right == 0 && lines[1]->right == 1 && lines[2]->done == 0);
  PlanList plans(g_a);
  CHECK(d.plans(three, &plans) && plans.count() == 2 && plans[0]->quiz && plans[0]->finished == 1 && plans[0]->members == 2 && plans[0]->questions == 3 && plans[1]->title == "Week 1");
  // Ann never begins; when the teacher ends it, it goes away for her, and stays with its result for the other.
  CHECK(d.choose_learner(ann) && d.assigned(&given) && given.count() == 2 && d.close_plan(quiz) && d.assigned(&given) && given.count() == 1 && t.ask(place + "/answer", place, "POST", right).status == 410);
  CHECK(d.choose_learner(bob) && d.assigned(&given) && given.count() == 2 && given[0]->over && given[0]->right == 1);

  // What is written can be read at every length; what is gone is left out.
  String path(g_a), bytes(g_a), again(g_a);
  CHECK(load_text(t.files, g_a, filesystem::layout::kEducationClasses, 1 << 20, &bytes));
  Classroom room(g_a);
  CHECK(room.read(bytes) && room.classes().count() == 1 && room.write(&again) && again == bytes.view());
  for (uint64_t n = 0; n < bytes.size(); ++n) CHECK(room.read(bytes.view().first(n)));
  for (uint64_t n = 0; n < bytes.size(); ++n) {
    std::string bent = text(bytes);
    bent[n] = static_cast<char>(bent[n] ^ 1 << n % 7);
    CHECK(room.read(view(bent)));
    for (const auto& one : room.classes().view())
      for (const auto& p : one->plans.view())
        for (const auto& w : p->questions.view()) CHECK(w->part < p->parts.count());
  }

  // Without its course a lesson keeps its names. Then everything goes, with the answers.
  CHECK(d.remove_channel(parsed(s.channel)) && d.report_parts(lesson, &lines) && lines.count() == 3 && d.lessons_of(lesson, &title, &things) && things.empty());
  CHECK(t.ask(place + "/q0/files/q1.json", place).status == 404 && d.rename_plan(lesson, "Week one") && d.rename_class(three, "Third"));
  CHECK(d.remove_learner(ann) && d.report_learners(lesson, &lines) && lines.count() == 1);
  CHECK(d.remove_plan(quiz) && !d.remove_plan(quiz) && !d.quiz(quiz, &q) && d.remove_class(three) && d.classes(&classes) && classes.empty() && d.assigned(&given) && given.empty());
  Learner one(g_a, bob);
  CHECK(one.load(t.files) && !one.find_quiz(quiz));
}

void pages() {
  Setup t;
  const School& s = t.school;
  CHECK(t.add() && t.get(s.maths) && t.get(s.reading));
  String address(g_a);
  const auto lesson = [](const std::string& node) { return "https://" + node + ".lesson.internal"; };
  const auto app = [](const std::string& node) { return "https://" + node + ".app.internal"; };
  CHECK(lesson_address(t.lesson(s.exercise), &address) && text(address) == lesson(s.exercise) + "/");
  CHECK(lesson_address(t.lesson(s.app), &address) && text(address) == app(s.app) + "/");
  Id node;
  CHECK(parse_address(g_a, address, &node) && node == parsed(s.app) && !parse_address(g_a, "https://example.com/", &node));

  // An exercise, worked on
  auto g = t.ask(lesson(s.exercise) + "/");
  CHECK(g.status == 200 && has(g.body, "\"items\":[\"q1\",\"q2\"]") && has(g.body, "Get 2 of the last 3 questions right") && has(g.body, "player/exercise.js") && !has(g.body, "gone"));
  CHECK(has(t.ask(lesson(s.exercise) + "/files/q1.json", lesson(s.exercise)).body, "2 + 2") && has(t.ask(lesson(s.exercise) + "/files/a.svg", lesson(s.exercise)).headers, "image/svg+xml"));
  CHECK(has(t.ask(lesson(s.exercise) + "/player/tex.js").headers, "text/javascript") && t.ask(lesson(s.exercise) + "/player/none.js").status == 404);
  const std::string right = R"({"item": "q1", "correct": true, "hinted": false})";
  CHECK(t.ask(lesson(s.exercise) + "/attempt", "", "POST", right).status == 403 && t.ask(lesson(s.exercise) + "/attempt", app(s.exercise), "POST", right).status == 403 && t.ask(lesson(s.exercise) + "/attempt", lesson(s.video), "POST", right).status == 403);
  g = t.ask(lesson(s.exercise) + "/attempt", lesson(s.exercise), "POST", right);
  CHECK(g.status == 200 && has(g.body, "\"progress\":0.5") && has(g.body, "\"complete\":false") && has(g.body, "\"recent\":[true]"));
  CHECK(has(t.ask(lesson(s.exercise) + "/attempt", lesson(s.exercise), "POST", R"({"correct": true, "hinted": true})").body, "\"recent\":[true,false]"));
  CHECK(has(t.ask(lesson(s.exercise) + "/attempt", lesson(s.exercise), "POST", right).body, "\"complete\":true"));
  CHECK(t.ask(lesson(s.exercise) + "/attempt", lesson(s.exercise), "POST", "nonsense").status == 400 && t.ask(lesson(s.exercise) + "/progress", lesson(s.exercise), "POST", "{}").status == 400);

  // A video
  g = t.ask(lesson(s.video) + "/");
  CHECK(g.status == 200 && has(g.body, "\"source\":\"/media.mp4\"") && has(g.body, "\"name\":\"English\"") && !has(g.body, "Bonjour"));
  const uint64_t at = g.body.find("/part-");
  CHECK(at != std::string::npos && has(t.ask(lesson(s.video) + g.body.substr(at, g.body.find('"', at) - at), lesson(s.video)).body, "Hello"));
  browser::NetRequest q;
  const std::string media = lesson(s.video) + "/media.mp4", from = lesson(s.video), stranger = app(s.app);
  q.url = view(media), q.initiator = view(from);
  {
    UniquePointer<media::IByteSource> source = t.pages->open_source(q);
    uint8_t four[4];
    CHECK(source && source->size() == s.film.size() && source->read(2500000, ByteView(four, 4)) == 4 && four[0] == 'f');
    q.initiator = view(stranger);
    CHECK(!t.pages->open_source(q));
  }
  CHECK(has(t.ask(lesson(s.video) + "/progress", lesson(s.video), "POST", R"({"seconds": 1e9, "place": 50, "length": 100})").body, "\"complete\":true"));      // (at most 120 at a time)
  CHECK(has(t.ask(lesson(s.sound) + "/").body, "\"kind\":\"audio\"") && has(t.ask(lesson(s.slides) + "/").body, "\"kind\":\"slides\""));
  CHECK(has(t.ask(lesson(s.slides) + "/progress", lesson(s.slides), "POST", R"({"place": 1, "seen": 2, "length": 2})").body, "\"complete\":true"));

  // An app, which reaches nothing but itself
  g = t.ask(app(s.app) + "/");
  CHECK(g.status == 302 && has(g.headers, (app(s.app) + "/index.html").c_str()));
  CHECK(has(t.ask(app(s.app) + "/index.html").body, "run.js") && t.ask(app(s.app) + "/code/run.js", app(s.app)).body == "1" && t.ask(app(s.app) + "/a%20b.png?x=1", app(s.app)).body == "picture");
  CHECK(t.ask(app(s.app) + "/none", app(s.app)).status == 404 && t.ask(lesson(s.app) + "/", app(s.app)).status == 403 && t.ask(app(s.book) + "/", app(s.app)).status == 403);
  CHECK(t.ask(app(s.app) + "/progress", app(s.app), "POST", "{}").status == 405);
  CHECK(!t.ask("https://example.com/", app(s.app)).answered && !t.ask("file:///AppStore/Education/settings.json").answered);

  // A book
  g = t.ask(app(s.book) + "/");
  CHECK(g.status == 302 && has(g.headers, "/OEBPS/text/one.xhtml"));
  g = t.ask(app(s.book) + "/OEBPS/text/one.xhtml");
  CHECK(has(g.body, "<h1>One</h1>") && has(g.body, "/OEBPS/text/two%20b.xhtml\">Next") && has(g.body, "Part 1 of 2") && !has(g.body, ">Back<") && has(g.headers, "text/html"));
  CHECK(has(t.ask(app(s.book) + "/OEBPS/text/two%20b.xhtml").body, ">Back<") && t.service->study(t.lesson(s.book)).complete);
  CHECK(has(t.ask(app(s.book) + "/").headers, "two%20b"));      // (where the reader was)

  const ContentFile* file = nullptr;
  CHECK(look_of(t.service->store(), t.lesson(s.paper), &file) == Look::Pdf && look_of(t.service->store(), t.lesson(s.activity), &file) == Look::Nothing);
  t.pages->let_go();
  CHECK(t.service->remove_channel(parsed(s.channel)) && t.ask(lesson(s.exercise) + "/").status == 410);
}

// H5P, with a core library made up for this. (The real one is not in the repository.)
void activities() {
  static const uint8_t script[] = "core", style[] = "look";
  static const H5pFile core[] = {{"js/one.js", ConstByteView(script, 4)}, {"js/two.js", ConstByteView(script, 4)}, {"styles/h5p.css", ConstByteView(style, 4)}, {"LICENSE.txt", ConstByteView(style, 4)}};
  CHECK(!can_show(Kind::H5p));
  use_h5p_core(core);
  CHECK(can_show(Kind::H5p) && !can_show(Kind::Other) && !can_show(Kind::Topic));
  Setup t;
  const School& s = t.school;
  CHECK(t.add() && t.get(s.reading) && t.get(s.maths));
  const std::string from = "https://" + s.activity + ".app.internal", done = R"({"complete": true})";
  const ContentFile* file = nullptr;
  String address(g_a);
  CHECK(look_of(t.service->store(), t.lesson(s.activity), &file) == Look::Page && lesson_address(t.lesson(s.activity), &address) && text(address) == from + "/");
  const auto g = t.ask(from + "/");
  const auto at = [&g](const char* what) { return g.body.find(what); };
  CHECK(g.status == 200 && has(g.body, "\"library\":\"H5P.Quiz 1.2\"") && has(g.body, "\\u003c/script>2 + 2") && has(g.body, R"("folders":{"Base-3.1":"Base-3.1.7"})") && has(g.body, "class=\"h5p-content\""));
  // The order: the core, then each program after those that it needs, and each once.
  CHECK(at("src=\"/h5p-core/js/one.js") < at("src=\"/h5p-core/js/two.js") && at("/h5p-core/js/two.js") < at("/package/Base-3.1.7/base.js") && at("/package/Base-3.1.7/base.js") < at("/package/Helper-1.1/help/me.js") &&
        at("/package/Helper-1.1/help/me.js") < at("/package/H5P.Quiz-1.2/quiz.js") && at("/package/H5P.Quiz-1.2/quiz.js") != std::string::npos && at("quiz.js") == g.body.rfind("quiz.js") && !has(g.body, "LICENSE"));
  CHECK(t.ask(from + "/h5p-core/js/one.js", from).body == "core" && has(t.ask(from + "/h5p-core/styles/h5p.css", from).headers, "text/css") && t.ask(from + "/h5p-core/none.js", from).status == 404);
  CHECK(t.ask(from + "/package/H5P.Quiz-1.2/quiz.js", from).body == "quiz" && t.ask(from + "/package/content/images/a%20b.png", from).body == "picture" && t.ask(from + "/quiz.js", from).status == 404);
  // What it tells counts for itself, and for nothing else.
  CHECK(t.ask(from + "/h5p-report", "", "POST", done).status == 403 && t.ask(from + "/h5p-report", "https://" + s.app + ".app.internal", "POST", done).status == 403 && t.ask(from + "/h5p-report", from, "POST", "[").status == 400);
  CHECK(t.ask("https://" + s.app + ".app.internal/h5p-report", "https://" + s.app + ".app.internal", "POST", done).status == 405 && t.ask(from + "/other", from, "POST", done).status == 405);
  CHECK(!t.service->study(t.lesson(s.activity)).complete && t.ask(from + "/h5p-report", from, "POST", done).status == 200 && t.service->study(t.lesson(s.activity)).complete && !t.service->study(t.lesson(s.app)).complete);

  // Packages cut short and with wrong bits: refused, or shown as far as they go.
  for (uint32_t round = 0; round < 700; ++round) {
    std::string bad = s.h5p;
    if (round < 200) bad.resize(bad.size() * round / 200);
    else for (uint32_t i = 0; i < 1 + round % 3; ++i) bad[(round * 7919u + i * 104729u) % bad.size()] ^= static_cast<char>(1u << (round + i) % 8);
    struct Source final : media::IZipSource {
      explicit Source(const std::string& b) : bytes(b) {}
      uint64_t size() const override { return bytes.size(); }
      bool read(uint64_t offset, ByteView out) override {
        if (offset > bytes.size() || out.size() > bytes.size() - offset) return false;
        for (uint64_t i = 0; i < out.size(); ++i) out[i] = static_cast<uint8_t>(bytes[offset + i]);
        return true;
      }
      const std::string& bytes;
    } source(bad);
    media::ZipReader zip(g_a, source);
    String page(g_a);
    if (zip.open() && h5p_page(g_a, zip, "Bad", "en", &page)) CHECK(has(text(page), "h5p-content"));
  }
  use_h5p_core({});
}

std::string disk(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  std::stringstream s;
  s << f.rdbuf();
  return s.str();
}

// Real channels and files.
void samples(const std::string& folder) {
  ChannelOffers offers(g_a);
  const std::string list = disk(folder + "/channels.json");
  CHECK(parse_channels(g_a, view(list), &offers) && offers.count() > 100);
  Setup t;
  std::vector<std::string> ids, names;
  for (const char* sub : {"/db", "/files"}) {
    DIR* d = opendir((folder + sub).c_str());
    while (dirent* e = d ? readdir(d) : nullptr) {
      const std::string n = e->d_name;
      if (n.size() > 33 && n[32] == '.') (sub[1] == 'd' ? ids : names).push_back(n);
    }
    if (d) closedir(d);
  }
  for (const std::string& n : names) CHECK(t.studio.file(disk(folder + "/files/" + n), n.substr(33)) == n.substr(0, 32));
  for (const std::string& n : ids) {
    t.studio.channel(n.substr(0, 32), disk(folder + "/db/" + n));
    CHECK(t.service->add_channel(parsed(n.substr(0, 32)), "real"));
    const auto c = t.service->channel(parsed(n.substr(0, 32)));
    CHECK(c);
    if (!c) { printf("%s: %s\n", n.c_str(), t.result().c_str()); continue; }
    const Amount a = t.service->amount(*c, 0);
    printf("%-45.45s version %3u, %6llu nodes, %6u things, %4u not to be shown, %llu MB\n", text(c->name()).c_str(), c->version(), (unsigned long long)c->nodes().size(), a.things, a.cannot_show, (unsigned long long)(a.bytes >> 20));
    uint32_t got = 0, shown = 0;
    for (uint32_t i = 1; i < c->nodes().size(); ++i) {
      bool there = false;
      for (const ContentFile& f : c->files(c->node(i))) {
        String name(g_a);
        (void)append_id(f.md5, &name);
        there = there || ((f.role == ContentFile::Role::Main || f.role == ContentFile::Role::Smaller) && std::count_if(names.begin(), names.end(), [&](const std::string& m) { return m.substr(0, 32) == text(name); }));
      }
      if (!there || c->node(i).kind == Kind::H5p) continue;
      Lesson l{c, i};
      for (const bool small : {false, true}) {
        if (t.service->is_here(l)) break;
        t.service->set_small_videos(small);
        (void)t.service->download(*c, i);
      }
      ++got;
      const ContentFile* file = nullptr;
      const Look look = look_of(t.service->store(), l, &file);
      String address(g_a);
      if (look == Look::Pdf) { ++shown; continue; }
      if (look != Look::Page || !lesson_address(l, &address)) { printf("  not shown: %s (%s)\n", text(l.title()).c_str(), t.result().c_str()); continue; }
      browser::PageResult page(g_a);
      const bool good = t.pages->fetch(address, &page) && page.status == 200;
      if (!good) printf("  no page: %s\n", text(l.title()).c_str());
      shown += good;
    }
    CHECK(got == shown);
    printf("  %u of %u samples can be opened\n", shown, got);
  }
}

}  // namespace

int main() {
  ids();
  catalog();
  mastery();
  index();
  downloads();
  small_and_new();
  import();
  people();
  classroom();
  pages();
  activities();
  if (const char* folder = getenv("TCOS_EDUCATION_SAMPLES")) samples(folder);
  CHECK(ChannelMaker::failures == 0);
  CHECK(g_a.live == 0);
  printf("%d checks, %d failed\n", g_checks, g_failed);
  return g_failed != 0;
}
