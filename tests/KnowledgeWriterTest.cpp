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
// Host-side tests for what the Knowledge Base makes itself (src/Knowledge): ZIM archives and Xapian indexes, read back by the program's own readers (and kept
// in build/ for tests/check_made_library.py, which lets the reference implementation read them), and the drug labels of openFDA turned into such a library, from
// made-up records in the real files' form, also damaged and cut short.
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <atomic>
#include <map>
#include <string>
#include <vector>
#include "Crypto/Crypto.hpp"
#include "Knowledge/Book.hpp"
#include "Knowledge/KnowledgeSearch.hpp"
#include "Knowledge/XapianIndex.hpp"
#include "Knowledge/XapianWriter.hpp"
#include "Knowledge/ZimWriter.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "Knowledge/KnowledgeStore.hpp"
#include "Knowledge/LabelDownload.hpp"
#include "Knowledge/LabelLibrary.hpp"
#include "LabelTestData.hpp"

using namespace knowledge;
using filesystem::Status;

namespace {

struct TestAllocator final : allocators::IAllocator {
  std::atomic<int> live{0};
  int64_t fail_after = -1;      // so many more succeed; -1: all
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

std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
StringView view(const std::string& s) { return StringView(s.data(), s.size()); }
ConstByteView bytes(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

struct Output final : IByteOutput {
  std::string data;
  uint64_t room = ~uint64_t{0};
  Status append(ConstByteView b) override {
    if (b.size() > room) return Status::NoSpace;
    room -= b.size();
    data.append(reinterpret_cast<const char*>(b.data()), b.size());
    return Status::Ok;
  }
};

constexpr uint8_t kUuid[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};

using Document = std::map<std::string, uint32_t>;

// An index of documents whose data is "C/<number>".
std::string make_index(const std::vector<Document>& documents, uint32_t run, Status* result = nullptr) {
  Output scratch, out;
  scratch.data = "something before";
  XapianWriter w(g_a, scratch, scratch.data.size(), run);
  Status s = w.add_note("language", "eng") && w.add_note("stopwords", "") ? Status::Ok : Status::OutOfMemory;
  for (size_t i = 0; i < documents.size() && s == Status::Ok; ++i) {
    for (const auto& [term, count] : documents[i])
      if (!w.add_term(view(term), count)) s = Status::OutOfMemory;
    if (s == Status::Ok) s = w.end_document(view("C/" + std::to_string(i + 1)));
  }
  if (s == Status::Ok) s = w.flush_run();
  if (s == Status::Ok) {
    media::MemoryByteSource source(bytes(scratch.data));
    s = w.finish(source, out, ConstByteView(kUuid), Stop(), {});
  }
  if (result) *result = s;
  if (s != Status::Ok) return {};
  out.data.replace(0, w.header().size(), reinterpret_cast<const char*>(w.header().data()), w.header().size());
  return out.data;
}

void check_index(const std::vector<Document>& documents, const std::string& file) {
  XapianIndex index(g_a);
  CHECK(index.open(UniquePointer<media::MemoryByteSource>::make(g_a, bytes(file))));
  CHECK(index.documents() == documents.size());
  std::map<std::string, std::map<uint32_t, uint32_t>> by_term;
  for (size_t i = 0; i < documents.size(); ++i) {
    for (const auto& [term, count] : documents[i])
      if (term.size() <= XapianWriter::kMaxTermBytes) by_term[term][static_cast<uint32_t>(i + 1)] = count;
    if (i % 37 == 0 || i + 1 == documents.size()) {
      String data(g_a);
      CHECK(index.document(static_cast<uint32_t>(i + 1), &data) && str(data.view()) == "C/" + std::to_string(i + 1));
    }
  }
  for (const auto& [term, wanted] : by_term) {
    bool good = index.frequency(view(term)) == wanted.size();
    XapianIndex::Postings list(g_a);
    good = good && list.open(index, view(term));
    for (const auto& [document, count] : wanted) good = good && !list.at_end() && list.document() == document && list.count() == count && (list.advance(), true);
    good = good && list.at_end();
    if (!good) printf("term %s\n", term.c_str());
    CHECK(good);
  }
}

uint32_t g_random = 99;
uint32_t random_number() { return g_random = g_random * 1664525 + 1013904223, g_random >> 8; }

void test_index() {
  check_index({}, make_index({}, 100));
  std::vector<Document> few = {{{"burn", 3}, {"water", 1}}, {{"water", 2}}, {}, {{std::string("a\0b", 3), 1}, {std::string(245, 'x'), 1}, {std::string(200, 'y'), 7}}};
  check_index(few, make_index(few, 1));
  check_index(few, make_index(few, 1000));
  // Many terms, long lists over several chunks and blocks, some kinds of numbers.
  std::vector<Document> many(40000);
  for (size_t i = 0; i < many.size(); ++i) {
    many[i]["all"] = 1 + i % 300;
    if (i % 3 == 0) many[i]["third"] = 1;
    if (i > 33000) many[i]["late"] = 70000;
    for (int k = 0; k < 3; ++k) many[i]["w" + std::to_string(random_number() % (1 + random_number() % 60000))] += 1;
    if (i % 50 == 0) many[i][std::string(1 + random_number() % 200, static_cast<char>('a' + random_number() % 26))] = 2;
  }
  const std::string one = make_index(many, 10000000), runs = make_index(many, 9000);
  check_index(many, one);
  CHECK(one == runs);
  if (FILE* f = fopen("build/made-index.glass", "wb")) fwrite(one.data(), 1, one.size(), f), fclose(f);
  // Memory that runs out is said, whenever it does.
  for (int64_t n = 0;; n += 1 + n / 9) {
    g_a.fail_after = n;
    Status s = Status::Ok;
    const std::string file = make_index(few, 2, &s);
    const bool all = g_a.fail_after > 0;
    g_a.fail_after = -1;
    CHECK(all ? s == Status::Ok : s == Status::OutOfMemory);
    if (all) break;
  }
}

void test_archive() {
  Output out;
  ZimWriter w(g_a, out);
  const StringView types[] = {"text/html", "text/plain", "application/octet-stream+xapian", "application/octet-stream+zimlisting"};
  CHECK(w.begin(types) == Status::Ok);
  std::map<std::string, std::string> pages;
  for (int i = 0; i < 3000; ++i) {
    const std::string path = "page/" + std::to_string(random_number() % 100000);
    std::string text = "<html><head><title>x</title></head><body>Page " + path;
    for (uint32_t k = random_number() % 400; k-- > 0;) text += " word" + std::to_string(random_number() % 500);
    CHECK(w.add('C', view(path), view("Title " + std::to_string(i)), 0, bytes(text), ZimWriter::Listed::Yes) == Status::Ok);
    pages.emplace(path, text);      // (the first one stays)
  }
  CHECK(w.add('C', "index", "Start", 0, bytes("<html><body>Start</body></html>"), ZimWriter::Listed::Yes) == Status::Ok);
  CHECK(w.add('C', "empty", "", 1, ConstByteView()) == Status::Ok);
  CHECK(w.add_redirect('C', "start", "To the start", 'C', "index") == Status::Ok && w.add_redirect('C', "lost", "", 'C', "nowhere") == Status::Ok && w.add_redirect('C', "lost/too", "", 'C', "lost") == Status::Ok);
  CHECK(w.add('M', "Title", "", 1, bytes("Made here")) == Status::Ok && w.add('M', "Language", "", 1, bytes("eng")) == Status::Ok);
  CHECK(w.add('C', "", "", 1, ConstByteView()) == Status::InvalidArgument);
  std::string index = make_index({{{"page", 1}}}, 10);
  media::MemoryByteSource content(bytes(index));
  CHECK(w.add_whole('X', "fulltext/xapian", 2, bytes(index).first(8192), content) == Status::Ok);
  CHECK(w.finish("index", 3, ConstByteView(kUuid)) == Status::Ok);
  std::string& file = out.data;
  CHECK(w.size() == file.size());
  file.replace(0, w.header().size(), reinterpret_cast<const char*>(w.header().data()), w.header().size());
  uint8_t digest[16];
  crypto::hash(crypto::HashKind::Md5, bytes(file), digest);
  file.append(reinterpret_cast<const char*>(digest), 16);
  if (FILE* f = fopen("build/made-archive.zim", "wb")) fwrite(file.data(), 1, file.size(), f), fclose(f);

  ZimArchive z(g_a);
  CHECK(z.open(UniquePointer<media::MemoryByteSource>::make(g_a, bytes(file))) == ZimResult::Ok);
  ZimEntry e(g_a);
  CHECK(z.main_page(&e) == ZimResult::Ok && e.path == "index" && z.mime_type(e) == "text/html");
  const auto content_of = [&](char space, const std::string& path) {
    ByteBuffer b(g_a);
    if (z.find(space, view(path), &e) != ZimResult::Ok || z.resolve(&e) != ZimResult::Ok || z.read(e, 1u << 24, &b) != ZimResult::Ok) return std::string("(none)");
    return std::string(reinterpret_cast<const char*>(b.view().data()), b.size());
  };
  for (const auto& [path, text] : pages) CHECK(content_of('C', path) == text);
  CHECK(content_of('C', "start") == content_of('C', "index") && content_of('C', "lost") == "(none)" && content_of('C', "lost/too") == "(none)" && content_of('C', "empty").empty());
  CHECK(content_of('M', "Title") == "Made here" && content_of('X', "fulltext/xapian") == index);
  CHECK(z.title_count() == pages.size() + 1);
}

// ---- the labels ---------------------------------------------------------------------------------------------------------------------------------------------

// Gives a file to the reader in pieces of `piece` bytes.
struct Collector final : LabelFileReader::ISink {
  std::vector<std::string> ids;
  std::string date;
  uint64_t total = 0;
  LabelFileReader::Result on_info(const LabelFileInfo& info) override { return date = str(info.date), total = info.total, LabelFileReader::Result::Ok; }
  LabelFileReader::Result on_record(const ai::Value& record) override { return ids.push_back(str(record.get("set_id").as_text())), LabelFileReader::Result::Ok; }
};
LabelFileReader::Result read_labels(const std::string& text, size_t piece, Collector* out, bool only_count = false) {
  LabelFileReader reader(g_a, *out, only_count);
  for (size_t at = 0; at < text.size(); at += piece)
    if (const auto r = reader.feed(bytes(text).subview(at, std::min(piece, text.size() - at))); r != LabelFileReader::Result::Ok) return r;
  const auto r = reader.finish();
  if (r == LabelFileReader::Result::Ok && only_count) CHECK(reader.records() > 0 && out->ids.empty());
  return r;
}

void test_label_reader() {
  const std::string text = label_test::file("2026-12-16", 100, 12, 500);
  for (const size_t piece : {size_t{1}, size_t{2}, size_t{7}, size_t{1000}, text.size()}) {
    Collector c, counted;
    CHECK(read_labels(text, piece, &c) == LabelFileReader::Result::Ok && c.date == "2026-12-16" && c.total == 500 && c.ids.size() == 12 && c.ids[11] == label_test::id_of(111));
    CHECK(read_labels(text, piece, &counted, true) == LabelFileReader::Result::Ok);
  }
  // Whatever is cut off, it is not taken for whole; whatever is changed, it ends.
  for (size_t n = 0; n < text.size(); n += n < 400 || n + 40 > text.size() ? 1 : 61) {
    Collector c;
    CHECK(read_labels(text.substr(0, n), 4096, &c) != LabelFileReader::Result::Ok);
  }
  for (int i = 0; i < 3000; ++i) {
    std::string bad = text;
    bad[random_number() % bad.size()] ^= static_cast<char>(1u << (random_number() % 8));
    Collector c;
    (void)read_labels(bad, 1 + random_number() % 5000, &c);
  }
  for (const char* other : {"", "[]", "{}", "null", "{\"results\":[{\"set_id\":\"1\"}]}", "{\"meta\":{},\"results\":[]}", "}", "{\"meta\":5,\"results\":[{}]}"}) {
    Collector c;
    CHECK(read_labels(other, 100, &c) == LabelFileReader::Result::NotLabels);
  }
}

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
uint32_t count_of(const std::string& text, const std::string& part) {
  uint32_t n = 0;
  for (size_t at = 0; (at = text.find(part, at)) != std::string::npos; at += part.size()) ++n;
  return n;
}

LabelResult page_of(const std::string& json, LabelPage* page) { return make_label_page(ai::parse_json(g_a, view(json)), "2026-12-16", page); }

// Members of an archive that are handed over in pieces are the same as whole ones.
void test_unzip() {
  struct Sink final : media::ZipReader::ISink {
    std::string got;
    uint64_t most = ~uint64_t{0};
    bool take(ConstByteView b) override {
      got.append(reinterpret_cast<const char*>(b.data()), b.size());
      return got.size() <= most;
    }
  };
  for (const size_t size : {size_t{0}, size_t{1}, size_t{300}, size_t{32768}, size_t{65536}, size_t{300001}, size_t{3000000}})
    for (const uint32_t level : {0u, 1u, 6u}) {
      std::string text;
      while (text.size() < size) text += random_number() % 3 ? std::string("some words again ") : std::string(1 + random_number() % 700, static_cast<char>(random_number()));
      text.resize(size);
      ByteBuffer file(g_a);
      media::ZipWriter w(g_a, &file, level);
      CHECK(w.add("x", bytes(text)) && w.finish());
      media::MemoryZipSource source(file.view());
      media::ZipReader r(g_a, source);
      Sink all, some;
      some.most = size / 2;
      CHECK(r.open() && r.extract_to(r.entries()[0], all) && all.got == text);
      CHECK(size == 0 || !r.extract_to(r.entries()[0], some));
      for (int i = 0; i < (size < 1000 ? 200 : 12) && size; ++i) {
        std::string bad(reinterpret_cast<const char*>(file.view().data()), file.size());
        bad[random_number() % bad.size()] ^= static_cast<char>(1u << (random_number() % 8));
        media::MemoryZipSource other(bytes(bad));
        media::ZipReader z(g_a, other);
        Sink s;
        if (z.open() && z.entries().size() == 1 && z.extract_to(z.entries()[0], s)) CHECK(s.got == text);      // (or it says that it is damaged)
      }
    }
}

void test_label_page() {
  LabelPage page(g_a);
  CHECK(page_of(label_test::record(5), &page) == LabelResult::Ok);
  std::string html = str(page.html);
  CHECK(page.id == view(label_test::id_of(5)) && page.name == "Brisk Relief" && page.substance == "Briskamine hydrochloride" && page.title == "Brisk Relief (Briskamine hydrochloride) – Maker 5, Inc.");
  CHECK(has(html, "<h2 id=\"s3\">1 What it is used for</h2>\n<p>This medicine number 5 is for:</p>\n<ul>\n<li>pain &lt;3 days</li>\n<li>fever &amp; chills</li></ul>"));
  // The parts of the warnings are shown where they are in them, and nowhere else.
  CHECK(has(html, "<p>For external use only.</p>\n<p><strong>Do not use</strong> on broken skin.</p>\n<p><strong>Stop use and ask a doctor if</strong> a rash appears.</p>\n<p><strong>Keep out of reach of children</strong>"));
  CHECK(count_of(html, "broken skin") == 1 && count_of(html, "a rash appears") == 1 && count_of(html, "zorbine") == 1);
  CHECK(has(html, "<h3>12.1 How it works</h3>\n<p>It calms the zorbine receptor.</p>\n<p><strong>12.2</strong> Elimination Half is gone in (12.1) hours.</p>"));
  CHECK(has(html, "<p>One tablet a day.</p>\n<p><strong>2.1</strong> Children Half a tablet.</p>"));
  CHECK(has(html, "<table><caption>Doses</caption><tbody><tr><td colspan=\"2\"><p>Age &lt; 12</p></td></tr><tr><td></td><td>alert(1)10 mg<sup>2</sup></td></tr></tbody></table>"));
  CHECK(!has(html, "<script") && !has(html, "onclick") && !has(html, "styleCode") && has(html, "Something nobody knows.") && has(html, "Version 6 of 2025-08-15") && has(html, "as of 2026-12-16"));
  CHECK(has(str(page.words), "zorbine") && !has(str(page.words), "<t"));
  // One the directory does not know: its name is in its data.
  CHECK(page_of(label_test::record(4), &page) == LabelResult::Ok && page.name == "Herbal Number 4" && page.substance.empty() && page.title == "Herbal Number 4");
  CHECK(page_of("{\"set_id\":\"A1\",\"spl_product_data_elements\":[\"Refresh Tears Lubricant CARBOXYMETHYLCELLULOSE SODIUM\"]}", &page) == LabelResult::Ok && page.name == "Refresh Tears Lubricant" && page.id == "a1");
  for (const char* none : {"{}", "{\"set_id\":\"a1\"}", "{\"set_id\":\"../x\",\"spl_product_data_elements\":[\"A b\"]}", "{\"set_id\":5}", "[]"}) CHECK(page_of(none, &page) == LabelResult::NoLabel);
  // Markup in every place where text is.
  CHECK(page_of("{\"set_id\":\"a\",\"version\":\"<b>\",\"effective_time\":\"<i>\",\"openfda\":{\"brand_name\":[\"<u>x\"],\"generic_name\":[\"<u>y\"],\"manufacturer_name\":[\"<u>z\"],\"route\":[\"<u>\"]},\"<s>\":[\"<s>\"],\"warnings\":[\"<s>\"],\"warnings_table\":[\"<table><tr></table></td></tr><td colspan=\\\"<b>\\\">\"]}", &page) == LabelResult::Ok);
  html = str(page.html);
  CHECK(!has(html, "<u>") && !has(html, "<s>") && !has(html, "<b>") && !has(html, "<i>") && count_of(html, "<table") == 2 && count_of(html, "</table>") == 2);
  // Damaged records are pages or not, but nothing worse.
  const std::string good = label_test::record(5);
  for (int i = 0; i < 4000; ++i) {
    std::string bad = good;
    for (uint32_t k = 1 + random_number() % 3; k-- > 0;) bad[random_number() % bad.size()] ^= static_cast<char>(1u << (random_number() % 8));
    (void)page_of(bad, &page);
  }
}

struct Made {
  LabelLibraryResult result = LabelLibraryResult::Ok;
  std::string file;
};
Made make_library(const std::vector<std::string>& files, uint64_t room = ~uint64_t{0}, int stop_after = -1) {
  Output archive, scratch, index;
  archive.room = room;
  Stop stop{[](void* left) { return *static_cast<int*>(left) >= 0 && (*static_cast<int*>(left))-- == 0; }, &stop_after};
  LabelLibrary library(g_a, archive, scratch, index, stop);
  Made m;
  m.result = library.begin();
  for (size_t i = 0; i < files.size() && m.result == LabelLibraryResult::Ok; ++i) {
    media::MemoryZipSource source(bytes(files[i]));
    m.result = library.add_file(source, {});
  }
  if (m.result == LabelLibraryResult::Ok && !library.is_complete()) m.result = LabelLibraryResult::Damaged;
  if (m.result == LabelLibraryResult::Ok) m.result = library.end_files();
  if (m.result == LabelLibraryResult::Ok) {
    media::MemoryByteSource source(bytes(scratch.data));
    m.result = library.make_index(source, {});
  }
  if (m.result == LabelLibraryResult::Ok) {
    media::MemoryByteSource source(bytes(index.data));
    m.result = library.finish(source);
  }
  if (m.result != LabelLibraryResult::Ok) return m;
  m.file = archive.data;
  m.file.replace(0, library.archive_header().size(), reinterpret_cast<const char*>(library.archive_header().data()), library.archive_header().size());
  uint8_t digest[16];
  crypto::hash(crypto::HashKind::Md5, bytes(m.file), digest);
  m.file.append(reinterpret_cast<const char*>(digest), 16);
  return m;
}

std::vector<std::string> found(const SharedPointer<Book>& book, const char* words) {
  std::vector<std::string> titles;
  List<Hit> hits(g_a);
  (void)search(ArrayView<const SharedPointer<Book>>(&book, 1), g_a, words, 100, false, Stop{}, &hits);
  for (const Hit& h : hits) titles.push_back(str(h.title));
  return titles;
}

void test_label_library() {
  std::vector<std::string> files;
  for (uint32_t i = 0; i < 3; ++i) files.push_back(label_test::zipped(g_a, label_test::file("2026-12-16", i * 400, i < 2 ? 400 : 250, 1050, 400)));
  const Made m = make_library(files);
  CHECK(m.result == LabelLibraryResult::Ok);
  if (FILE* f = fopen("build/made-labels.zim", "wb")) fwrite(m.file.data(), 1, m.file.size(), f), fclose(f);
  SharedPointer<Book> book = SharedPointer<Book>::make(g_a, g_a);
  CHECK(book->open("labels", UniquePointer<media::MemoryByteSource>::make(g_a, bytes(m.file))) == ZimResult::Ok);
  CHECK(book->title() == "Drug Labels (openFDA)" && book->date() == "2026-12-16" && book->language() == "eng" && book->text_index() && book->title_index() && book->text_index()->documents() == 1050 + 4);
  ZimArchive& z = book->archive();
  ZimEntry e(g_a);
  CHECK(z.main_page(&e) == ZimResult::Ok && e.path == "index");
  // Every link on every page leads somewhere.
  uint32_t links = 0;
  for (uint32_t i = 0; i < z.header().entries; ++i) {
    ByteBuffer b(g_a);
    CHECK(z.entry(i, &e) == ZimResult::Ok);
    if (e.space != 'C' || z.mime_type(e) != "text/html") continue;
    CHECK(z.read(e, 1u << 24, &b) == ZimResult::Ok);
    const std::string html(reinterpret_cast<const char*>(b.view().data()), b.size()), path = str(e.path), folder = path.find('/') == std::string::npos ? "" : path.substr(0, path.find('/') + 1);
    for (size_t at = 0; (at = html.find("href=\"", at)) != std::string::npos;) {
      at += 6;
      std::string to = html.substr(at, html.find('"', at) - at);
      if (to[0] == '#' || to.compare(0, 8, "https://") == 0) continue;
      to = to.compare(0, 3, "../") == 0 ? to.substr(3) : folder + to;
      ++links;
      ZimEntry target(g_a);
      if (z.find('C', view(to), &target) != ZimResult::Ok) printf("%s: %s\n", path.c_str(), to.c_str()), ++g_failed;
    }
  }
  CHECK(links > 1050 * 3);
  std::vector<std::string> pages = found(book, "nordine");
  CHECK(!pages.empty() && pages[0] == "Nordine");
  pages = found(book, "medicine number 777");
  CHECK(!pages.empty() && has(pages[0], "Brisk Relief"));
  CHECK(found(book, "\"calms the zorbine\"").size() > 5 && found(book, "unobtainium").empty());
  book = SharedPointer<Book>();

  // The same files make the same library. Missing, damaged and foreign ones make none.
  CHECK(make_library(files).file == m.file);
  CHECK(make_library({files[0], files[1]}).result == LabelLibraryResult::Damaged);
  CHECK(make_library({files[0], label_test::zipped(g_a, label_test::file("2026-12-17", 400, 400, 1050))}).result == LabelLibraryResult::OtherSet);
  CHECK(make_library({label_test::zipped(g_a, label_test::file("2026-12-16", 0, 30, 1050, 400))}).result == LabelLibraryResult::Damaged);      // (says 400, has 30)
  const std::string small = label_test::zipped(g_a, label_test::file("2026-12-16", 0, 20, 20));
  CHECK(make_library({small}).result == LabelLibraryResult::Ok && make_library({small}, 3000).result == LabelLibraryResult::File);
  for (int n = 0; n < 24; ++n) CHECK(make_library({small}, ~uint64_t{0}, n).result == LabelLibraryResult::Stopped);
  for (size_t n = 0; n < small.size(); n += 1 + small.size() / 150) CHECK(make_library({small.substr(0, n)}).result == LabelLibraryResult::Damaged);
  for (int i = 0; i < 400; ++i) {
    std::string bad = small;
    bad[random_number() % bad.size()] ^= static_cast<char>(1u << (random_number() % 8));
    const Made r = make_library({bad});
    CHECK(r.result == LabelLibraryResult::Damaged || r.result == LabelLibraryResult::Ok);
  }
  const std::string tiny = label_test::zipped(g_a, label_test::file("2026-12-16", 0, 2, 2));
  for (int64_t n = 0;; n += 1 + n / 25) {
    g_a.fail_after = n;
    const LabelLibraryResult r = make_library({tiny}).result;
    const bool all = g_a.fail_after > 0;
    g_a.fail_after = -1;
    if (all) {
      CHECK(r == LabelLibraryResult::Ok);
      break;
    }
    CHECK(r != LabelLibraryResult::Ok);
  }
}

// ---- the download -----------------------------------------------------------------------------------------------------------------------------------------

uint64_t g_now = 1000000;
const Clock kClock{[](void* c) { return *static_cast<uint64_t*>(c); }, [](void* c, uint32_t ms) { *static_cast<uint64_t*>(c) += ms; }, &g_now};

std::vector<std::string> names_in(filesystem::RamFileSystem& fs) {
  std::vector<std::string> names;
  UniquePointer<filesystem::IDirectory> folder;
  filesystem::DirectoryEntry entry;
  if (fs.open_directory("/AppStore/KnowledgeBase", &folder) != Status::Ok) return names;
  while (folder->next(&entry) == Status::Ok) names.push_back(str(entry.name));
  std::sort(names.begin(), names.end());
  return names;
}

void test_label_list() {
  map_test::Server server;
  label_test::publish(g_a, server, "2026-12-16", 3, 4);
  const std::string text = server.files[kLabelListUrl];
  LabelList list(g_a), again(g_a);
  CHECK(parse_label_list(view(text), &list) && list.date == "2026-12-16" && list.urls.count() == 3 && list.bytes > 0 && list.urls[2] == view(label_test::url_of(2)));
  String kept(g_a);
  CHECK(write_label_list(list, &kept) && parse_label_list(kept, &again) && again.date == list.date.view() && again.urls.count() == 3 && again.bytes > 0);
  for (size_t n = 0; n < text.size(); ++n) CHECK(!parse_label_list(view(text).first(n), &list));
  for (int i = 0; i < 1000; ++i) {
    std::string bad = text;
    bad[random_number() % bad.size()] ^= static_cast<char>(1u << (random_number() % 8));
    if (parse_label_list(view(bad), &list))
      for (const String& url : list.urls) CHECK(url.view().starts_with("https://download.open.fda.gov/"));      // (never anywhere else)
  }
  BookOffers offers(g_a);
  CHECK(add_label_offer(g_a, nullptr, &offers) && offers.count() == 1 && offers[0]->group == "Medicine" && offers[0]->bytes > 1u << 30);
  CHECK(parse_label_list(kept, &list) && add_label_offer(g_a, &list, &offers) && offers.count() == 1 && offers[0]->version == "2026-12-16");
}

void test_label_download() {
  map_test::Server server;
  label_test::publish(g_a, server, "2026-12-16", 3, 60);
  const auto fresh = [](KnowledgeRecord* r, const char* date) {
    return r->file.assign("openfda_en_drug-labels_") && r->file.append(date) && r->title.assign("Labels") && r->offer.assign(kLabelOffer) && r->version.assign(date) && r->url.assign(kLabelListUrl);
  };
  const std::string name = "openfda_en_drug-labels_2026-12-16";
  const std::vector<std::string> finished = {name + ".json", name + ".zim"};
  const auto is_good = [&](KnowledgeStore& store, const std::string& file) {
    SharedPointer<Book> book;
    ZimEntry e(g_a);
    return store.open_book(view(file), &book) == ZimResult::Ok && book->text_index() && book->text_index()->documents() == 184 && book->archive().find('C', view("label/" + label_test::id_of(179)), &e) == ZimResult::Ok;
  };
  struct Place {
    filesystem::RamFileSystem fs{g_a};
    KnowledgeStore store{g_a, fs, kClock};
    Place() { CHECK(fs.create_directory("/AppStore") == Status::Ok); }
  };
  {
    Place p;
    KnowledgeRecord r(g_a);
    Progress progress;
    CHECK(fresh(&r, "2026-12-16"));
    LabelDownload d(p.store, server);
    CHECK(d.run(&r, &progress) == Result::Ok && r.finished && is_good(p.store, name) && names_in(p.fs) == finished);
    KnowledgeRecords records(g_a);
    CHECK(p.store.list(&records) && records.count() == 1 && records[0]->finished && records[0]->part_count == 0 && records[0]->version == "2026-12-16" && records[0]->have == r.bytes);
    CHECK(d.run(&r, &progress) == Result::AlreadyThere);
    CHECK(p.store.remove(view(name)) && names_in(p.fs).empty());
  }
  // Stopped after every so many bytes, by a broken connection or by the user, and taken up again: nothing is fetched twice, but for the piece on the way.
  uint64_t whole = 0;
  for (uint32_t i = 0; i < 3; ++i) whole += server.files[label_test::url_of(i)].size();
  for (uint64_t step = 900; step < whole; step = step * 2 + 137) {
    Place p;
    uint32_t runs = 0;
    server.sent = 0;
    Result result = Result::NoConnection;
    for (; runs < 1000 && result != Result::Ok; ++runs) {
      KnowledgeRecords records(g_a);
      KnowledgeRecord r(g_a);
      CHECK(p.store.list(&records) && (records.count() ? copy_record(*records[0], &r) : fresh(&r, "2026-12-16")));
      server.breaks = 1, server.breaks_after = step;
      LabelDownload d(p.store, server, 0);
      result = d.run(&r, nullptr);
      CHECK(result == Result::Ok || result == Result::NoConnection);
      if (result != Result::Ok) CHECK(names_in(p.fs) == (std::vector<std::string>{name + ".json", name + ".part"}));
    }
    server.breaks = 0;
    if (!(server.sent < whole + runs * 1000)) printf("step %llu: %u runs, sent %llu of %llu\n", (unsigned long long)step, runs, (unsigned long long)server.sent, (unsigned long long)whole);
    CHECK(result == Result::Ok && is_good(p.store, name) && server.sent < whole + runs * 1000);
  }
  for (int stop_at = 0; stop_at < 60; ++stop_at) {
    Place p;
    KnowledgeRecord r(g_a);
    struct Stopper {
      int left;
      Phase seen = Phase::Idle;
    } stopper{stop_at};
    Progress progress;
    progress.context = &stopper;
    progress.changed = [](void* c, const Progress& now) {
      g_now += 1000;
      if (static_cast<Stopper*>(c)->left-- == 0) static_cast<Stopper*>(c)->seen = now.current_phase(), const_cast<Progress&>(now).request_cancel();
    };
    CHECK(fresh(&r, "2026-12-16"));
    LabelDownload d(p.store, server);
    const Result first = d.run(&r, &progress);
    CHECK(first == Result::Cancelled || (first == Result::Ok && (stopper.left >= 0 || stopper.seen == Phase::Preparing)));
    if (first == Result::Ok) continue;
    for (const std::string& file : names_in(p.fs)) CHECK(file == name + ".json" || file == name + ".part");
    KnowledgeRecords records(g_a);
    KnowledgeRecord again(g_a);
    CHECK(p.store.list(&records) && (records.count() ? copy_record(*records[0], &again) : fresh(&again, "2026-12-16")));
    if (again.part_count && again.part_ends.count() == 3) server.gone = true;      // (all is here: no network is needed to go on)
    CHECK(d.run(&again, nullptr) == Result::Ok && is_good(p.store, name) && names_in(p.fs) == finished);
    server.gone = false;
  }
  // A server without ranges, one that has trouble, and one that is not there.
  {
    Place p;
    KnowledgeRecord r(g_a);
    server.ignores_ranges = true, server.breaks = 2, server.breaks_after = 5000;
    CHECK(fresh(&r, "2026-12-16") && LabelDownload(p.store, server).run(&r, nullptr) == Result::Ok && is_good(p.store, name));
    server.ignores_ranges = false, server.breaks = 0;
    KnowledgeRecord other(g_a);
    CHECK(p.store.remove(view(name)) && fresh(&other, "2026-12-16"));
    server.gone = true;
    CHECK(LabelDownload(p.store, server, 1).run(&other, nullptr) == Result::NoConnection);
    server.gone = false;
    const std::string list = server.files[kLabelListUrl];
    server.files[kLabelListUrl] = "{\"results\":{}}";
    CHECK(LabelDownload(p.store, server, 1).run(&other, nullptr) == Result::ServerError);
    server.files[kLabelListUrl] = list;
  }
  // A damaged file is fetched once more, and not kept; the good ones before it stay.
  {
    Place p;
    KnowledgeRecord r(g_a);
    const std::string good = server.files[label_test::url_of(1)];
    server.files[label_test::url_of(1)][good.size() / 2] ^= 4;
    CHECK(fresh(&r, "2026-12-16"));
    LabelDownload d(p.store, server);
    CHECK(d.run(&r, nullptr) == Result::Damaged && r.part_ends.count() == 1 && p.store.size_of(view(name), KnowledgeStore::State::Unfinished) == r.part_ends[0]);
    server.files[label_test::url_of(1)] = good.substr(0, good.size() - 5);
    CHECK(d.run(&r, nullptr) == Result::Damaged && r.part_ends.count() == 1);
    server.files[label_test::url_of(1)] = good;
    server.sent = 0;
    CHECK(d.run(&r, nullptr) == Result::Ok && is_good(p.store, name) && server.sent < whole - server.files[label_test::url_of(0)].size() + 1000);
  }
  // A newer set: known from the list before it begins, or found when one of the files is of another day.
  {
    Place p;
    KnowledgeRecord r(g_a);
    std::string told;
    CHECK(fresh(&r, "2026-12-16"));
    server.breaks = 1, server.breaks_after = 3000;
    CHECK(LabelDownload(p.store, server, 0).run(&r, nullptr) == Result::NoConnection);
    server.breaks = 0;
    const std::string old_list = server.files[kLabelListUrl];
    label_test::publish(g_a, server, "2026-12-23", 3, 60);
    const std::string new_list = server.files[kLabelListUrl];
    LabelDownload d(p.store, server);
    d.on_renamed([](void* c, StringView file) { *static_cast<std::string*>(c) = str(file); }, &told);
    server.files[kLabelListUrl] = old_list;      // (the files are new already, the list is not)
    CHECK(d.run(&r, nullptr) == Result::Damaged || d.run(&r, nullptr) == Result::ServerError);
    server.files[kLabelListUrl] = new_list;
    const std::string newer = "openfda_en_drug-labels_2026-12-23";
    CHECK(d.run(&r, nullptr) == Result::Ok && told == newer && r.version == "2026-12-23" && is_good(p.store, newer) && names_in(p.fs) == (std::vector<std::string>{newer + ".json", newer + ".zim"}));
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_index();
  test_archive();
  test_unzip();
  test_label_reader();
  test_label_page();
  test_label_library();
  test_label_list();
  test_label_download();
  CHECK(g_a.live == 0);
  if (g_failed) return printf("KnowledgeWriterTest: %d of %d checks FAILED\n", g_failed, g_checks), 1;
  printf("KnowledgeWriterTest: all %d checks passed\n", g_checks);
  return 0;
}
