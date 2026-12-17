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
// Made-up channels of Kolibri's library for the Education tests, written with the system's own SQLite engine and zip writer, and a server that has them.
#pragma once
#include <stdio.h>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Database/Sqlite/SqliteConnection.hpp"
#include "Education/CourseService.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Media/Zip.hpp"

namespace edutest {

inline StringView view(const std::string& s) { return StringView(s.data(), s.size()); }
inline std::string text(StringView s) { return std::string(s.data(), s.size()); }

inline std::string md5(const std::string& bytes) {
  crypto::Hasher h(crypto::HashKind::Md5);
  h.update(view(bytes).bytes());
  uint8_t d[16];
  h.finish(d);
  std::string out;
  char two[3];
  for (const uint8_t b : d) snprintf(two, 3, "%02x", b), out += two;
  return out;
}

// "<digit><31 zeros and the number>": ids that can be read in a failure
inline std::string id(char kind, int number) {
  char b[40];
  snprintf(b, sizeof(b), "%c%031x", kind, number);
  return b;
}
inline education::Id parsed(const std::string& s) {
  education::Id i;
  (void)education::parse_id(view(s), &i);
  return i;
}

inline std::string zip(allocators::IAllocator& a, const std::vector<std::pair<std::string, std::string>>& members) {
  ByteBuffer out(a);
  media::ZipWriter w(a, &out);
  for (const auto& m : members) (void)w.add(view(m.first), view(m.second).bytes());
  (void)w.finish();
  return text(StringView(out.view()));
}

inline std::string read_file(filesystem::IFileSystem& files, const std::string& path) {
  UniquePointer<filesystem::IFile> f;
  if (files.open_file(view(path), filesystem::OpenMode::Read, &f) != filesystem::Status::Ok) return {};
  std::string out(f->size(), 0);
  uint64_t got = 0;
  (void)f->read(0, ByteView(reinterpret_cast<uint8_t*>(out.data()), out.size()), &got);
  return out;
}

struct Made {
  std::string id, node, content, kind, title;
  std::string parent;
  int left = 0;
};

// A channel: one "topic" after the other with things in them. finish() gives the bytes of its index.
class ChannelMaker {
 public:
  ChannelMaker(allocators::IAllocator& a, std::string channel, std::string name, int version) : a_(a), files_(a), registry_(a), db_(a, registry_, &files_, 64u << 20), channel_(channel) {
    (void)db_.open("/made.sqlite3", true);
    run("CREATE TABLE content_channelmetadata (id char(32) PRIMARY KEY, name varchar(200), description varchar(400), author varchar(400), version integer, thumbnail text, root_pk char(32))");
    run("CREATE TABLE content_contentnode (id char(32) PRIMARY KEY, title varchar(200), content_id char(32), channel_id char(32), description text, sort_order real, license_name varchar(50), license_owner varchar(200), "
        "author varchar(200), kind varchar(200), available bool, coach_content bool, lang_id varchar(14), lft integer, rght integer, parent_id char(32), duration integer)");
    run("CREATE TABLE content_file (id char(32) PRIMARY KEY, extension varchar(40), file_size integer, preset varchar(150), supplementary bool, thumbnail bool, priority integer, contentnode_id char(32), lang_id varchar(14), local_file_id varchar(32))");
    run("CREATE TABLE content_assessmentmetadata (id char(32) PRIMARY KEY, assessment_item_ids text, number_of_assessments integer, mastery_model text, randomize bool, is_manipulable bool, contentnode_id char(32))");
    run("INSERT INTO content_channelmetadata VALUES ('" + channel + "', '" + name + "', 'About " + name + "', 'Somebody', " + std::to_string(version) + ", '', '" + channel + "')");
    node(channel, name, "topic", "", channel);
  }
  // `content`: "" makes one of its own.
  void node(const std::string& id, const std::string& title, const std::string& kind, const std::string& parent, const std::string& content, int seconds = 0, bool coach = false) {
    run("INSERT INTO content_contentnode VALUES ('" + id + "', '" + title + "', '" + content + "', '" + channel_ + "', 'About this', 1, 'CC BY', 'Owner', 'Author', '" + kind + "', 0, " + (coach ? "1" : "0") + ", 'en', " +
        std::to_string(++left_) + ", 0, " + (parent.empty() ? "NULL" : "'" + parent + "'") + ", " + (seconds ? std::to_string(seconds) : "NULL") + ")");
  }
  void file(const std::string& node, const std::string& bytes, const std::string& ending, const std::string& preset, const std::string& language = "", bool supplementary = false, bool thumbnail = false) {
    run("INSERT INTO content_file VALUES ('" + edutest::id('f', ++count_) + "', '" + ending + "', " + std::to_string(bytes.size()) + ", '" + preset + "', " + (supplementary ? "1" : "0") + ", " + (thumbnail ? "1" : "0") + ", 1, '" + node + "', " +
        (language.empty() ? "NULL" : "'" + language + "'") + ", '" + md5(bytes) + "')");
  }
  void mastery(const std::string& node, const std::string& model, int questions, bool random = true) {
    run("INSERT INTO content_assessmentmetadata VALUES ('" + edutest::id('a', ++count_) + "', '[]', " + std::to_string(questions) + ", '" + model + "', " + (random ? "1" : "0") + ", 1, '" + node + "')");
  }
  void run(const std::string& sql) {
    UniquePointer<database::IResultSet> r;
    if (db_.execute(view(sql), ArrayView<const database::DbParam>(), &r) != database::DbStatus::Ok) printf("FAILED SQL: %s\n%s\n", sql.c_str(), text(db_.last_error().message.view()).c_str()), ++failures;
  }
  std::string finish() {
    db_.close();
    return read_file(files_, "/made.sqlite3");
  }
  static inline std::atomic<int> failures{0};

 private:
  allocators::IAllocator& a_;
  filesystem::RamFileSystem files_;
  database::sqlite::FileRegistry registry_;
  database::sqlite::SqliteConnection db_;
  std::string channel_;
  int left_ = 0, count_ = 0;
};

// The server of Kolibri Studio.
class FakeStudio final : public education::INetwork {
 public:
  std::map<std::string, std::string> pages;      // by address
  std::atomic<bool> offline{false};
  std::atomic<uint64_t> break_after{0};          // downloads break off after so many bytes
  std::atomic<uint32_t> asked{0}, broken{0};
  std::atomic<uint64_t> sent{0};
  std::atomic<uint32_t> slow_us{0};

  void channel(const std::string& id, const std::string& index) { put("/content/databases/" + id + ".sqlite3", index); }
  std::string file(const std::string& bytes, const std::string& ending) {
    const std::string m = md5(bytes);
    put("/content/storage/" + m.substr(0, 1) + "/" + m.substr(1, 1) + "/" + m + "." + ending, bytes);
    return m;
  }
  void put(const std::string& path, const std::string& bytes) {
    std::lock_guard<std::mutex> g(lock_);
    pages["https://studio.learningequality.org" + path] = bytes;
  }
  void drop(const std::string& path) {
    std::lock_guard<std::mutex> g(lock_);
    pages.erase("https://studio.learningequality.org" + path);
  }

  bool fetch(StringView url, uint64_t limit, String* body, uint32_t* status) override {
    ++asked;
    std::string p;
    *status = 0;
    if (offline) return error_ = "no connection", false;
    if (!find(url, &p)) return *status = 404, error_ = "the server answered 404", false;
    if (p.size() > limit) return error_ = "too long", false;
    *status = 200;
    sent += p.size();
    return body->assign(view(p));
  }
  bool download(StringView url, uint64_t offset, uint64_t, uint64_t* start, Sink sink, void* context, const bool* cancel) override {
    ++asked;
    std::string p;
    if (offline) return error_ = "no connection", false;
    if (!find(url, &p)) return error_ = "the server answered 404", false;
    *start = offset;
    uint64_t now = 0;
    for (uint64_t at = offset; at < p.size();) {
      if (cancel && __atomic_load_n(cancel, __ATOMIC_RELAXED)) return error_ = "stopped", false;
      if (break_after && now >= break_after) return ++broken, error_ = "the connection broke", false;
      const uint64_t n = std::min<uint64_t>(p.size() - at, 10007);
      if (slow_us) kernel::sleep_us(slow_us);
      if (!sink(context, view(p).bytes().subview(at, n))) return error_ = "stopped", false;
      at += n, now += n, sent += n;
    }
    return true;
  }
  StringView last_error() const override { return error_; }

 private:
  bool find(StringView url, std::string* out) {
    std::lock_guard<std::mutex> g(lock_);
    const auto p = pages.find(text(url));
    if (p == pages.end()) return false;
    *out = p->second;
    return true;
  }
  std::mutex lock_;
  const char* error_ = "";
};

// A small school: a video with subtitles in two resolutions, an exercise, an app, a book, slides, a document, something for teachers, and an H5P activity.
struct School {
  std::string channel = id('c', 1), maths = id('1', 1), reading = id('1', 2);
  std::string video = id('2', 1), exercise = id('2', 2), app = id('2', 3), book = id('2', 4), slides = id('2', 5), paper = id('2', 6), coach = id('2', 7), activity = id('2', 8), sound = id('2', 9), copy = id('2', 10);
  std::string film = std::string(2500000, 'F') + "film", small_film = std::string(90000, 'S') + "small", english = "WEBVTT\n\n00:00.000 --> 00:01.000\nHello\n", french = "WEBVTT\n\n00:00.000 --> 00:01.000\nBonjour\n";
  std::string questions, program, epub, pdf = "%PDF-1.4 made up", advice = "%PDF-1.4 for teachers", h5p, slide1 = "\x89PNG one", slide2 = "\x89PNG two", mp3 = std::string(40000, 'M');

  explicit School(allocators::IAllocator& a) {
    questions = zip(a, {{"exercise.json", R"({"all_assessment_items": ["q1", "q2", "gone"], "mastery_model": "m_of_n", "m": 2, "n": 3, "randomize": true})"},
                        {"q1.json", R"({"question": {"content": "2 + 2", "widgets": {}}})"}, {"q2.json", R"({"question": {"content": "3 + 3", "widgets": {}}})"}, {"images/a.svg", "<svg/>"}});
    program = zip(a, {{"index.html", "<!DOCTYPE html><title>App</title><script src=\"code/run.js\"></script>"}, {"code/run.js", "1"}, {"a b.png", "picture"}});
    // The main program needs two others, one of which needs the other (and, by mistake, the main one), and the other is in a folder with its full version.
    h5p = zip(a, {{"h5p.json", R"({"title": "x", "mainLibrary": "H5P.Quiz", "preloadedDependencies": [{"machineName": "H5P.Quiz", "majorVersion": "1", "minorVersion": 2}, {"machineName": "Base", "majorVersion": 3, "minorVersion": 1}, {"machineName": "Gone", "majorVersion": 1, "minorVersion": 0}]})"},
                  {"content/content.json", R"({"text": "</script>2 + 2"})"}, {"content/images/a b.png", "picture"},
                  {"H5P.Quiz-1.2/library.json", R"({"preloadedJs": [{"path": "quiz.js"}], "preloadedCss": [{"path": "quiz.css"}], "preloadedDependencies": [{"machineName": "Helper", "majorVersion": 1, "minorVersion": 1}]})"},
                  {"H5P.Quiz-1.2/quiz.js", "quiz"}, {"H5P.Quiz-1.2/quiz.css", "style"}, {"H5P.Quiz-1.20/library.json", "{}"},
                  {"Helper-1.1/library.json", R"({"preloadedJs": [{"path": "help/me.js"}], "preloadedDependencies": [{"machineName": "Base", "majorVersion": 3, "minorVersion": 1}, {"machineName": "H5P.Quiz", "majorVersion": 1, "minorVersion": 2}]})"},
                  {"Helper-1.1/help/me.js", "helper"}, {"Base-3.1.7/library.json", R"({"preloadedJs": [{"path": "base.js"}]})"}, {"Base-3.1.7/base.js", "base"}});
    epub = zip(a, {{"mimetype", "application/epub+zip"},
                   {"META-INF/container.xml", R"(<?xml version="1.0"?><container xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="OEBPS/content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>)"},
                   {"OEBPS/content.opf", R"(<?xml version="1.0"?><package xmlns="http://www.idpf.org/2007/opf"><manifest><item id="b" href="text/two%20b.xhtml"/><item id="a" href="text/one.xhtml"/></manifest><spine><itemref idref="a"/><itemref idref="b"/></spine></package>)"},
                   {"OEBPS/text/one.xhtml", "<html><body><h1>One</h1></body></html>"}, {"OEBPS/text/two b.xhtml", "<html><body><h1>Two</h1></body></html>"}});
  }
  std::string index(allocators::IAllocator& a, int version = 1, bool with_more = false) const {
    ChannelMaker m(a, channel, "School", version);
    m.node(maths, "Maths", "topic", channel, maths);
    m.node(video, "Adding numbers", "video", maths, id('3', 1), 100);
    m.file(video, with_more ? film + "better" : film, "mp4", "high_res_video");
    m.file(video, small_film, "mp4", "low_res_video");
    m.file(video, english, "vtt", "video_subtitle", "en", true);
    m.file(video, french, "vtt", "video_subtitle", "fr", true);
    m.file(video, "thumb", "png", "video_thumbnail", "", true, true);
    m.node(exercise, "Adding exercise", "exercise", maths, id('3', 2));
    m.file(exercise, questions, "perseus", "exercise");
    m.mastery(exercise, R"({"type": "m_of_n", "m": "2", "n": 3})", 3);
    m.node(app, "Number app", "html5", maths, id('3', 3));
    m.file(app, program, "zip", "html5_zip");
    m.node(coach, "Teaching numbers", "document", maths, id('3', 7), 0, true);
    m.file(coach, advice, "pdf", "document");
    m.node(reading, "Reading", "topic", channel, reading);
    m.node(book, "A story", "document", reading, id('3', 4));
    m.file(book, epub, "epub", "epub");
    m.node(slides, "Pictures", "slideshow", reading, id('3', 5));
    m.file(slides, slide1, "png", "slideshow_image");
    m.file(slides, slide2, "png", "slideshow_image");
    m.node(paper, "Paper", "document", reading, id('3', 6));
    m.file(paper, pdf, "pdf", "document");
    m.node(activity, "Activity", "h5p", reading, id('3', 8));
    m.file(activity, h5p, "h5p", "h5p");
    m.node(sound, "Song", "audio", reading, id('3', 9), 60);
    m.file(sound, mp3, "mp3", "audio");
    m.node(copy, "Adding numbers again", "video", reading, id('3', 1), 100);
    m.file(copy, with_more ? film + "better" : film, "mp4", "high_res_video");
    return m.finish();
  }
  void serve(allocators::IAllocator& a, FakeStudio* s) const {
    s->channel(channel, index(a));
    for (const auto& f : {std::pair<std::string, std::string>{film, "mp4"}, {small_film, "mp4"}, {english, "vtt"}, {french, "vtt"}, {questions, "perseus"}, {program, "zip"}, {epub, "epub"}, {h5p, "h5p"}, {pdf, "pdf"}, {advice, "pdf"}, {slide1, "png"}, {slide2, "png"}, {mp3, "mp3"}})
      s->file(f.first, f.second);
  }
};

}  // namespace edutest
