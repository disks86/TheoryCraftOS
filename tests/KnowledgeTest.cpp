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
// Host-side tests for the Knowledge Base (src/Knowledge) with a small library the reference implementation wrote (tests/make_knowledge_data.py), on a RAM file
// system with a pretended server: the archive, its search index and the search, the addresses of pages, the catalogs, the files on the disk also when they are in
// parts, downloads with every way they can stop and go on, imports and the service's commands. What comes from outside is also cut short and has bits flipped.
#include <stdlib.h>
#include <atomic>
#include "Ai/ModelStore.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "FileSystem/SystemLayout.hpp"
#include "Knowledge/ArchivePages.hpp"
#include "Knowledge/KnowledgeDownload.hpp"
#include "Knowledge/KnowledgeSearch.hpp"
#include "Knowledge/KnowledgeService.hpp"
#include "Knowledge/KnowledgeStore.hpp"
#include "Knowledge/SearchText.hpp"
#include "KnowledgeTestData.hpp"
#include "LabelTestData.hpp"

using namespace knowledge;
using filesystem::RamFileSystem;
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
#define CHECK_IS(got, wanted) do { ++g_checks; const auto g_ = (got); if (!(g_ == (wanted))) { ++g_failed; printf("FAILED %s:%d: %s is %d, not %s\n", __FILE__, __LINE__, #got, int(g_), #wanted); } } while (0)

std::string str(StringView v) { return std::string(v.data() ? v.data() : "", v.size()); }
StringView view(const std::string& s) { return StringView(s.data(), s.size()); }
ConstByteView bytes(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

uint32_t g_random = 4711;
uint32_t random_number() { return g_random = g_random * 1664525 + 1013904223, g_random >> 8; }

SharedPointer<Book> open_bytes(const std::string& file, ZimResult* result = nullptr) {
  SharedPointer<Book> book = SharedPointer<Book>::make(g_a, g_a);
  const ZimResult r = book->open("guide", UniquePointer<media::MemoryByteSource>::make(g_a, bytes(file)));
  if (result) *result = r;
  return r == ZimResult::Ok ? book : SharedPointer<Book>();
}

std::string content(Book& book, const char* path, char space = 'C') {
  ZimEntry e(g_a);
  ByteBuffer out(g_a);
  if (book.archive().find(space, path, &e) != ZimResult::Ok || book.archive().resolve(&e) != ZimResult::Ok || book.archive().read(e, 1u << 20, &out) != ZimResult::Ok) return "(none)";
  return std::string(reinterpret_cast<const char*>(out.view().data()), out.view().size());
}

void test_archive() {
  SharedPointer<Book> book = open_bytes(knowledge_test::field_guide());
  CHECK(book);
  if (!book) return;
  CHECK(book->title() == "Field Guide" && book->description() == "First aid and plants, made up for tests" && book->language() == "eng" && book->date() == "2026-01-15" && book->stemming() == Stemming::English);
  CHECK(book->host().size() == 32 && book->text_index() && book->title_index());
  ZimArchive& z = book->archive();
  ZimEntry e(g_a);
  CHECK(z.main_page(&e) == ZimResult::Ok && e.path == "index" && z.mime_type(e) == "text/html");
  CHECK(content(*book, "burns").find("running water") != std::string::npos && content(*book, "water/boiling").find("2000 metres") != std::string::npos);
  CHECK(content(*book, "hot_things") == content(*book, "burns"));      // (a redirection to a redirection)
  CHECK(content(*book, "data.csv") == "plant,use\nMint,tea\n" && content(*book, "nowhere") == "(none)" && content(*book, "") == "(none)");
  CHECK(content(*book, "list?page=2").find("second page") != std::string::npos);
  // A limit, and parts of an entry.
  uint64_t size = 0;
  ByteBuffer some(g_a);
  uint8_t part[4] = {};
  CHECK(z.find('C', "data.csv", &e) == ZimResult::Ok && z.size_of(e, &size) == ZimResult::Ok && size == 19 && z.read(e, 18, &some) == ZimResult::TooLarge);
  CHECK(z.read_part(e, 6, ByteView(part, 3)) == ZimResult::Ok && part[0] == 'u' && part[2] == 'e' && z.read_part(e, 17, ByteView(part, 4)) != ZimResult::Ok);
  // Every entry can be found by its path, and they are in order.
  std::string before;
  for (uint32_t i = 0; i < z.header().entries; ++i) {
    ZimEntry found(g_a);
    CHECK(z.entry(i, &e) == ZimResult::Ok && z.find(e.space, e.path, &found) == ZimResult::Ok && found.index == i);
    const std::string path = std::string(1, e.space) + str(e.path);
    CHECK(before < path);
    before = path;
  }
  CHECK(z.entry(z.header().entries, &e) == ZimResult::Missing);
  // The titles: pages only, in order.
  uint32_t place = 0;
  CHECK(z.title_count() == 23 && z.title_place("Burn", &place) == ZimResult::Ok && z.by_title(place, &e) == ZimResult::Ok && e.title == "Burn creams");
  CHECK(z.title_place("zzz", &place) == ZimResult::Ok && place == z.title_count() - 0 && z.by_title(place, &e) == ZimResult::Missing);
  // The same out of pieces.
  UniquePointer<PartedByteSource> parts = UniquePointer<PartedByteSource>::make(g_a, g_a);
  const std::string& all = knowledge_test::field_guide();
  for (size_t at = 0; at < all.size(); at += 5000) CHECK(parts->add(UniquePointer<media::MemoryByteSource>::make(g_a, bytes(all).subview(at, at + 5000 < all.size() ? 5000 : all.size() - at))));
  SharedPointer<Book> pieces = SharedPointer<Book>::make(g_a, g_a);
  CHECK(parts->size() == all.size() && pieces->open("pieces", util::move(parts)) == ZimResult::Ok && content(*pieces, "burns") == content(*book, "burns"));
}

std::vector<std::string> found(Book& book, const char* words, SearchOutcome* outcome = nullptr, bool titles = false) {
  (void)book;
  static SharedPointer<Book> kept;
  kept = open_bytes(knowledge_test::field_guide());
  List<Hit> hits(g_a);
  const SearchOutcome o = search(ArrayView<const SharedPointer<Book>>(&kept, 1), g_a, words, 100, titles, Stop{}, &hits);
  kept = SharedPointer<Book>();
  if (outcome) *outcome = o;
  std::vector<std::string> out;
  for (const Hit& h : hits) out.push_back(str(h.title));
  return out;
}

void test_search() {
  SharedPointer<Book> book = open_bytes(knowledge_test::field_guide());
  if (!book) return;
  SearchOutcome o;
  auto hits = found(*book, "burns", &o);
  CHECK(o.ended && !o.some_words && hits.size() >= 4 && hits[0] == "Burns" && hits[1] == "Burn creams");
  CHECK(found(*book, "BURNS") == hits);
  hits = found(*book, "creme brulee");      // (without its accents)
  CHECK(!hits.empty() && hits[0] == "Crème brûlée");
  hits = found(*book, "scalds");            // (a redirection, by the name that was looked for)
  CHECK(hits.size() == 1 && hits[0] == "Scalds");
  hits = found(*book, "boiled metres", &o);      // (words of the text in another form)
  CHECK(hits.size() == 1 && hits[0] == "Boiling water" && !o.some_words && o.text_matches == 1);
  hits = found(*book, "dandelion twenty", &o);
  CHECK(o.some_words && hits.size() >= 2);
  hits = found(*book, "plant tea", &o);
  CHECK(found(*book, "leaves gather").size() == 15);
  CHECK(found(*book, "").empty() && found(*book, "  ?! ").empty() && found(*book, "xylophone").empty() && found(*book, "zebrawood").empty());
  hits = found(*book, "burn", nullptr, true);
  CHECK(hits.size() == 2);
  // Words in quotation marks: as they are written, one behind the other, over tags and line ends, in the title or the text.
  hits = found(*book, "\"running water\"", &o);
  CHECK(hits.size() == 1 && hits[0] == "Burns" && o.text_matches == 1 && !o.more_unread);
  CHECK(found(*book, "water running").size() == 1 && found(*book, "\"water running\"", &o).empty() && !o.some_words && o.text_matches == 0);
  CHECK(found(*book, "\"Running  WATER for twenty\" burn").size() == 1 && found(*book, "\"running water\" \"clean dressing\"").size() == 1 && found(*book, "\"running water\" \"rolling boil\"").empty());
  CHECK(found(*book, "\"run water\"").empty());                 // (not another form of a word)
  CHECK(found(*book, "\xE2\x80\x9C" "running water\xE2\x80\x9D").size() == 1 && found(*book, "\xC2\xAB" "running water\xC2\xBB").size() == 1);
  hits = found(*book, "\"burn creams\"");
  CHECK(hits.size() == 1 && hits[0] == "Burn creams");
  CHECK(found(*book, "\"cr\xC3\xA8me br\xC3\xBBl\xC3\xA9" "e\"").size() == 1 && found(*book, "\"\"").empty() && found(*book, "\"").empty() && found(*book, "burns \"").size() >= 4);
  {
    List<String> phrases(g_a);
    String plain(g_a);
    CHECK(take_phrases("a \"b  C\"d \"e, f", g_a, &phrases, &plain) && phrases.count() == 2 && phrases[0] == " b c " && phrases[1] == " e f" && plain == "a b  C d e, f");
  }
  // What a stopped search has found stays in the list.
  List<Hit> some(g_a);
  CHECK(!search(ArrayView<const SharedPointer<Book>>(&book, 1), g_a, "burns water", 100, false, Stop{[](void*) { return true; }, nullptr}, &some).ended);

  ZimEntry e(g_a);
  String text(g_a);
  CHECK(book->archive().find('C', "burns", &e) == ZimResult::Ok && make_excerpt(*book, e.index, "dressings", 80, &text) && text.view().contains("clean dressing & get") && !text.view().contains("zebrawood"));
  CHECK(make_excerpt(*book, e.index, "nothing here", 60, &text) && text.view().contains("Cool the burn") && text.size() < 100);
  CHECK(book->archive().find('C', "water/boiling", &e) == ZimResult::Ok && make_excerpt(*book, e.index, "\"boil it for three\"", 30, &text) && text.view().contains("boil it for"));
  CHECK(book->archive().find('C', "picture.png", &e) == ZimResult::Ok && make_excerpt(*book, e.index, "red", 60, &text) && text.empty());

  const auto plain = [](const char* html) {
    String out(g_a);
    CHECK(page_text(html, 10000, &out));
    return str(out);
  };
  CHECK(plain("a  <b>b</b>\n c&amp;d &lt;&#65;&#x42; &eacute;") == "a b c&d <AB é");
  CHECK(plain("<style>x</style>y<!-- z > --><script>if (a<b) </scr</script>w").find('x') == std::string::npos);
  for (const char* broken : {"<", "&", "&#", "&#x", "&#99999999999;", "<!--", "<script", "<script>", "</", "<a href=\"", "a&amp", "&;"}) (void)plain(broken);
}

void test_words() {
  const auto stem = [](const char* w) {
    String out(g_a);
    CHECK(stem_english(w, &out));
    return str(out);
  };
  // (from the algorithm's own list of examples)
  const char* const pairs[][2] = {{"consistency", "consist"}, {"knightly", "knight"}, {"knots", "knot"}, {"happy", "happi"}, {"dying", "die"}, {"generously", "generous"}, {"medicines", "medicin"}, {"ties", "tie"}, {"cries", "cri"},
                                  {"gas", "gas"}, {"kiwis", "kiwi"}, {"hopping", "hop"}, {"hoping", "hope"}, {"luxuriated", "luxuri"}, {"news", "news"}, {"skis", "ski"}, {"a", "a"}, {"", ""}};
  for (const auto& p : pairs) CHECK(stem(p[0]) == p[1]);
  // Other languages: what the reference implementation (libstemmer, and libzim's indexes) makes of the folded words.
  struct Language {
    const char *code, *words, *stems;
  };
  for (const Language& l : {Language{"fr", "continuellement royaume généralités chevaux pieuses mangerions", "continuel royaum generalit cheval pieus mang"},
                            {"de", "aufeinanderfolgenden Häuser gründlichkeiten größte Verhältnissen", "aufeinanderfolg haus grundlich grosst verhaltnis"},
                            {"es", "generalidades dándoselo trabajábamos instituciones sigue", "general dandosel trabajab institu sig"},
                            {"pt", "constitucionais felizmente quiséssemos maneiras cheguei", "constitucion feliz quisess maneir chegu"},
                            {"it", "abbandonandola pronunciazione continuamente qualche acqua", "abbandon pronunc continu qualc acqua"},
                            {"nl", "lichamelijkheden gemeenten lopend maan opglimpende", "licham gemeent lopend man opglimp"},
                            {"sv", "jaktkarlarne klokheten fullt möjligheterna", "jaktkarl klok fullt moj"},
                            {"nb", "havnedistriktene opning betydelige forsiktigheten", "havnedistrikt opning betyd forsikt"},
                            {"da", "indtægterne undersøgelsernes løst kontorer", "indtæg undersøg løst kontor"},
                            {"ru", "важнейшими пациентов пользовавшись здоровье лекарственный ёлками", "важнеиш пациент пользова здоров лекарственны елк"}}) {
    StringView words_left = l.words, stems_left = l.stems, word, wanted;
    while (words_left.next_token(' ', &word) && stems_left.next_token(' ', &wanted)) {
      String small(g_a), got(g_a);
      CHECK(fold_text(word, &small) && stem_word(stemming_of(l.code), small, &got));
      if (got != wanted) printf("%s: %s is %s, not %s\n", l.code, str(word).c_str(), got.c_str(), str(wanted).c_str());
      CHECK(got == wanted);
      // (cut short, and as bytes that are no letters)
      for (uint64_t n = 0; n <= small.size(); ++n) CHECK(stem_word(stemming_of(l.code), small.view().first(n), &got) && stem_word(stemming_of(l.code), small.view().substr(n), &got));
    }
  }
  String folded(g_a);
  List<String> words(g_a);
  CHECK(fold_text("Époque ÅNGSTRÖM Straße", &folded) && str(folded).substr(0, 15) == "epoque angstrom");
  CHECK(split_words("o'clock at&t 3.14, c++ (x) 水を沸かす", g_a, &words) && words.count() >= 7 && words[0] == "o'clock" && words[1] == "at&t" && words[2] == "3.14" && words[3] == "c++" && words[4] == "x");
  CHECK(fold_text("\xFF\xC3", &folded));
  CHECK(stemming_of("eng") == Stemming::English && stemming_of("en_US") == Stemming::English && stemming_of("eng,fra") == Stemming::English && stemming_of("deu") == Stemming::German && stemming_of("jpn") == Stemming::None && stemming_of("") == Stemming::None);
}

struct Shelf final : IBookShelf {
  SharedPointer<Book> book;
  SharedPointer<Book> book_by_host(StringView host) override { return book && book->host() == host ? book : SharedPointer<Book>(); }
};

void test_pages() {
  Shelf shelf;
  shelf.book = open_bytes(knowledge_test::field_guide());
  if (!shelf.book) return;
  ArchivePages pages(shelf, g_a);
  const std::string base = "https://" + str(shelf.book->host()) + ".zim.internal/";
  struct Case {
    const char* path;
    PageKind kind;
    int status;
    const char* type;
  };
  for (const Case& c : {Case{"burns", PageKind::Page, 200, "text/html"}, {"burns#top", PageKind::Page, 200, "text/html"}, {"scalds", PageKind::Page, 200, "text/html"}, {"water/boiling", PageKind::Page, 200, "text/html"},
                        {"list%3Fpage=2", PageKind::Page, 200, "text/html"}, {"list?page=2", PageKind::Page, 200, "text/html"}, {"picture.png", PageKind::Picture, 200, "image/png"}, {"sheet.pdf", PageKind::Document, 200, "application/pdf"},
                        {"data.csv", PageKind::Document, 200, "text/csv"}, {"notes.txt", PageKind::Page, 200, "text/plain"}, {"style.css", PageKind::Page, 200, "text/css"}, {"nowhere", PageKind::Missing, 404, "text/html"},
                        {"cr%C3%A8me", PageKind::Missing, 404, "text/html"}, {"", PageKind::Page, 200, "text/html"}}) {
    const std::string address = base + c.path;
    SharedPointer<Book> book;
    ZimEntry e(g_a);
    const PageKind kind = classify(shelf, g_a, view(address), &book, &e);
    if (kind != c.kind && std::string(c.path) != "style.css") {
      printf("%s: kind %d\n", c.path, int(kind));
      CHECK(kind == c.kind);
    }
    browser::PageResult r(g_a);
    (void)pages.fetch(view(address), &r);
    if (!(int(r.status) == c.status && r.content_type.view().starts_with(c.type))) {
      printf("%s: %d %s\n", c.path, int(r.status), r.content_type.c_str());
      CHECK(false);
    }
  }
  // Nothing else is ever answered, whatever it looks like.
  for (const char* other : {"https://example.org/", "http://127.0.0.1/", "file:///Desktop/x", "about:blank", "https://.zim.internal/burns", "https://00000000000000000000000000000000.zim.internal/burns", "", "https://", "data:text/html,x"}) {
    SharedPointer<Book> book;
    ZimEntry e(g_a);
    browser::PageResult r(g_a);
    const PageKind kind = classify(shelf, g_a, other, &book, &e);
    CHECK(kind == PageKind::Foreign || kind == PageKind::Missing);
    CHECK(!pages.fetch(other, &r) || r.status >= 400);
  }
  // A picture by itself, and the address of an entry.
  String picture(g_a), address(g_a);
  browser::PageResult r(g_a);
  CHECK(picture_address(view(base + "picture.png"), &picture) && pages.fetch(picture, &r) && r.status == 200 && r.content_type.view().starts_with("text/html"));
  ZimEntry e(g_a);
  CHECK(shelf.book->archive().find('C', "creme_brulee", &e) == ZimResult::Ok && entry_address(*shelf.book, e, &address) && address.view() == view(base + "creme_brulee"));
  CHECK(shelf.book->archive().find('C', "list?page=2", &e) == ZimResult::Ok && entry_address(*shelf.book, e, &address));
  ArchiveAddress parts(g_a);
  ZimEntry again(g_a);
  CHECK(parse_address(address, &parts) && find_entry(*shelf.book, parts, true, &again) == ZimResult::Ok && again.index == e.index);
  // A part of something.
  browser::NetRequest request;
  browser::NetResponse response(g_a);
  const std::string page = base + "burns";
  request.url = view(page);
  request.method = "POST";
  CHECK(!pages.exchange(request, &response) || response.status >= 400);
  // What is part of a page comes from the page's own library, whoever asks; another one's pages can only be gone to.
  const std::string own = base.substr(0, base.size() - 1), own_picture = "https://view-" + own.substr(8), other = "https://0123456789abcdef0123456789abcdef.zim.internal";
  const std::string red = base + "picture.png";
  request.method = "GET";
  request.url = view(red);
  for (const std::string& mine : {std::string(), own, own_picture}) {
    request.initiator = view(mine);
    CHECK(pages.exchange(request, &response) && response.status == 200 && response.body.size() > 0);
    const UniquePointer<media::IByteSource> source = pages.open_source(request);
    ByteBuffer read(g_a);
    CHECK(source && source->size() == response.body.size() && read.put_zeros(source->size() + 9) && source->read(0, read.writable_view()) == source->size() && read.view().first(source->size()).equals(response.body.view()));
    uint8_t three[3] = {};
    CHECK(source && source->read(source->size() - 2, three) == 2 && three[1] == response.body.view()[response.body.size() - 1] && source->read(source->size(), three) == 0 && source->read(UINT64_MAX, three) == 0);
  }
  for (const std::string& stranger : {other, std::string("null"), std::string("https://example.org"), own + ".example.org"}) {
    request.initiator = view(stranger);
    CHECK(pages.exchange(request, &response) && response.status == 403 && response.body.size() == 0);
    CHECK(!pages.open_source(request));
  }
  // What is compressed, or not there, is no source.
  for (const char* path : {"burns", "nowhere", ""}) {
    const std::string address_text = base + path;
    request.initiator = view(own);
    request.url = view(address_text);
    CHECK(!pages.open_source(request));
  }
  String escaped(g_a);
  CHECK(append_escaped("<a \"b\" & c>", &escaped) && escaped == "&lt;a &quot;b&quot; &amp; c&gt;");
}

void test_catalog() {
  BookOffers offers(g_a);
  CHECK(built_in_catalog(g_a, &offers) && offers.count() > 60);
  uint32_t medicine = 0, wikipedias = 0;
  for (const auto& o : offers) {
    CHECK(!o->id.empty() && !o->title.empty() && !o->group.empty() && o->bytes && o->url.view().starts_with("https://") && o->url.view().ends_with(".zim") && o->url.view().contains(o->id.view()));
    medicine += o->group == "Medicine", wikipedias += o->group == kWikipediaGroup;
  }
  CHECK(medicine > 5 && wikipedias > 3);

  const std::string json = knowledge_test::collections("Survival", {{"a_en", "2026-01", "A", "https://x.org/a_en_2026-01.zim", 0}, {"b_en", "2026-01", "B", "http://x.org/b_en_2026-01.zim", 0}, {"c_en", "2026-01", "C", "https://x.org/c_en_2026-01.zim", 0}});
  offers.clear();
  CHECK(parse_collections(g_a, view(json), &offers) && offers.count() >= 2 && offers[0]->id == "a_en" && offers[0]->tier == Tier::Essential && offers[0]->group == "Survival");
  for (const auto& o : offers) CHECK(o->url.view().starts_with("https://"));      // (nothing is fetched without a certificate)
  const uint64_t count = offers.count();
  for (const char* wrong : {"", "{}", "[]", "{\"categories\":5}", "{\"categories\":[{\"name\":\"x\",\"tiers\":[{\"resources\":[{\"id\":5}]}]}]}"}) CHECK(!parse_collections(g_a, wrong, &offers) && offers.count() == count);
  CHECK(parse_wikipedias(g_a, "{\"options\":[{\"id\":\"none\",\"name\":\"None\",\"url\":null,\"size_mb\":0},{\"id\":\"top\",\"name\":\"Top\",\"description\":\"d\",\"size_mb\":300,\"url\":\"https://x.org/wikipedia_en_top_2026-02.zim\",\"version\":\"2026-02\"}]}", &offers) && offers.count() == count + 1);

  const std::string xml = knowledge_test::library({{"b_en_all_maxi", "2026-03", "The &lt;B&gt;", "https://x.org/b_en_all_maxi_2026-03.zim", 12345}});
  CHECK(parse_library(g_a, view(xml), &offers) && offers.count() == 1 && offers[0]->id == "b_en_all_maxi" && offers[0]->version == "2026-03" && offers[0]->bytes == 12345 && offers[0]->url == "https://x.org/b_en_all_maxi_2026-03.zim" && offers[0]->title.view().contains("<B>"));
  CHECK(!parse_library(g_a, "<html></html>", &offers) && !parse_library(g_a, "", &offers) && !parse_library(g_a, view(xml.substr(0, 200)), &offers));
  String url(g_a), digest(g_a);
  CHECK(library_search_url("first aid & more", &url) && !url.view().contains(" ") && url.view().contains("%26") && library_versions_url("b_en_all_maxi", &url) && url.view().ends_with("name=b_en_all"));
  StringView id, version;
  CHECK(split_name("nhs.uk_en_medicines_2025-12", &id, &version) && id == "nhs.uk_en_medicines" && version == "2025-12");
  CHECK(split_name("labels_2025-12-31", &id, &version) && id == "labels" && version == "2025-12-31" && !split_name("labels_2025-12-3x", &id, &version) && !split_name("labels_2025-12x31", &id, &version));
  for (const char* name : {"", "_", "x", "x_2025", "_2025-12", "x_2025-1b", "2025-12"}) CHECK(!split_name(name, &id, &version));
  uint64_t size = 0;
  const std::string link = knowledge_test::metalink("hello");
  CHECK(parse_metalink(view(link), &size, &digest) && size == 5 && digest.view().starts_with("sha256:2cf24dba5fb0a30e"));
  for (size_t n = 0; n < link.size(); n += 7) (void)parse_metalink(view(link).first(n), &size, &digest);
  CHECK(!parse_metalink("<size>5</size><hash type=\"sha-256\">zz</hash>", &size, &digest) && !parse_metalink("", &size, &digest));
}

uint64_t g_now = 1000000;
const Clock kClock{[](void* c) { return *static_cast<uint64_t*>(c); }, [](void* c, uint32_t ms) { *static_cast<uint64_t*>(c) += ms; }, &g_now};

void make_folders(RamFileSystem& fs) {
  for (const char* folder : {"/Desktop", "/Desktop/Documents", "/AppStore"}) CHECK(fs.create_directory(folder) == Status::Ok);
}
void write_file(RamFileSystem& fs, const std::string& path, const std::string& content) {
  UniquePointer<filesystem::IFile> f;
  uint64_t done = 0;
  CHECK(fs.open_file(view(path), filesystem::OpenMode::CreateTruncate, &f) == Status::Ok && f->write(0, bytes(content), &done) == Status::Ok && done == content.size());
}
bool exists(RamFileSystem& fs, const std::string& path) {
  filesystem::DirectoryEntry e;
  return fs.stat(view(path), &e) == Status::Ok;
}
std::string in_folder(const char* name) { return str(filesystem::layout::kKnowledgeFolder) + "/" + name; }

void test_store() {
  RamFileSystem fs(g_a);
  make_folders(fs);
  const std::string& all = knowledge_test::field_guide();
  KnowledgeRecord r(g_a), back(g_a);
  CHECK(r.file.assign("guide_2026-01") && r.title.assign("A \"title\"\nin two lines") && r.offer.assign("guide") && r.version.assign("2026-01") && r.url.assign("https://x.org/a") && r.digest.assign("sha256:00"));
  r.bytes = all.size(), r.part_bytes = 20000;
  String text(g_a);
  CHECK(write_record(r, &text) && parse_record(text, "guide_2026-01", &back) && back.title == r.title && back.offer == "guide" && back.bytes == all.size() && back.part_bytes == 20000);
  CHECK(back.part_count == 0 && back.part_ends.count() == 0);
  r.part_count = 3;
  CHECK(r.part_ends.push_back(100) && r.part_ends.push_back(250) && write_record(r, &text) && parse_record(text, "x", &back) && back.part_count == 3 && back.part_ends.count() == 2 && back.part_ends[1] == 250);
  CHECK(parse_record("{\"part_count\":3,\"part_ends\":[5,9,9]}", "x", &back) && back.part_ends.count() == 2 && parse_record("{\"part_ends\":[5]}", "x", &back) && back.part_ends.count() == 0);
  for (uint64_t n = 0; n < text.size(); ++n) (void)parse_record(text.view().first(n), "x", &back);
  r.part_count = 0;
  r.part_ends.clear();

  // Written in parts, with a stop in between.
  KnowledgeStore store(g_a, fs, kClock, 20000);
  CHECK(store.save(r) && store.size_of("guide_2026-01", KnowledgeStore::State::Unfinished) == 0);
  {
    ArchiveAppender out(store);
    CHECK(out.open(r, 0) == Status::Ok);
    for (size_t at = 0; at < 45000; at += 7777) CHECK(out.append(bytes(all).subview(at, at + 7777 < 45000 ? 7777 : 45000 - at)) == Status::Ok);
    CHECK(out.flush() == Status::Ok && out.size() == 45000);
  }
  CHECK(store.size_of("guide_2026-01", KnowledgeStore::State::Unfinished) == 45000 && exists(fs, in_folder("guide_2026-01.partac")));
  KnowledgeRecords records(g_a);
  CHECK(store.list(&records) && records.count() == 1 && !records[0]->finished && records[0]->have == 45000);
  {
    ArchiveAppender out(store);
    CHECK(out.open(r, 41000) == Status::Ok && out.size() == 41000 && out.append(bytes(all).dropped(41000)) == Status::Ok && out.flush() == Status::Ok && out.size() == all.size());
  }
  CHECK_IS(store.finish(r), Result::Ok);
  CHECK(exists(fs, in_folder("guide_2026-01.zimaa")) && exists(fs, in_folder("guide_2026-01.zimad")) && !exists(fs, in_folder("guide_2026-01.partaa")));
  CHECK(store.list(&records) && records.count() == 1 && records[0]->finished && records[0]->have == all.size());
  SharedPointer<Book> book;
  CHECK(store.open_book("guide_2026-01", &book) == ZimResult::Ok && content(*book, "burns").find("running water") != std::string::npos);
  book = SharedPointer<Book>();
  for (const char* name : {"", "..", "../x", "a/b", "nothing"}) CHECK(store.open_book(name, &book) != ZimResult::Ok);

  // Files of the user's: whole and in parts, with a name that is there already, and what is no archive.
  KnowledgeStore whole(g_a, fs, kClock);
  write_file(fs, "/Desktop/Mine.zim", all);
  write_file(fs, "/Desktop/Split.zimaa", all.substr(0, 30000)), write_file(fs, "/Desktop/Split.zimab", all.substr(30000, 30000)), write_file(fs, "/Desktop/Split.zimac", all.substr(60000));
  write_file(fs, "/Desktop/Bad.zim", "not an archive"), write_file(fs, "/Desktop/Short.zim", all.substr(0, 40000)), write_file(fs, "/Desktop/Gap.zimaa", all.substr(0, 30000));
  KnowledgeRecord mine(g_a), split(g_a), bad(g_a);
  CHECK_IS(whole.import_file("/Desktop/Mine.zim", &mine, nullptr), Result::Ok);
  CHECK(exists(fs, in_folder("Mine.zim")) && exists(fs, "/Desktop/Mine.zim"));
  CHECK_IS(whole.import_file("/Desktop/Split.zimaa", &split, nullptr), Result::Ok);
  CHECK(whole.open_book(split.file, &book) == ZimResult::Ok && book && content(*book, "data.csv").size() == 19);
  book = SharedPointer<Book>();
  for (const char* path : {"/Desktop/Bad.zim", "/Desktop/Short.zim", "/Desktop/Gap.zimaa", "/Desktop/Nowhere.zim", ""}) {
    const Result result = whole.import_file(path, &bad, nullptr);
    if (result == Result::Ok) printf("%s was taken\n", path);
    CHECK(result != Result::Ok && result_text(result).size() > 10);
  }
  CHECK(whole.list(&records) && records.count() == 3);
  CHECK(whole.remove("Mine") && !exists(fs, in_folder("Mine.zim")) && whole.remove(split.file) && whole.list(&records) && records.count() == 1);
  CHECK(store.remove("guide_2026-01") && !exists(fs, in_folder("guide_2026-01.zimab")) && store.list(&records) && records.count() == 0);
}

struct Place {
  RamFileSystem fs{g_a};
  map_test::Server server;
  KnowledgeStore store;
  KnowledgeDownload download;
  KnowledgeRecord record{g_a};
  explicit Place(uint64_t part = 25000) : store(g_a, fs, kClock, part), download(store, server, 2) {
    make_folders(fs);
    const std::string url = knowledge_test::publish(g_a, server, "guide_en_all", "2026-01", "Guide", knowledge_test::field_guide());
    CHECK(record.file.assign("guide_en_all_2026-01") && record.title.assign("Guide") && record.offer.assign("guide_en_all") && record.version.assign("2026-01") && record.url.assign(view(url)));
  }
  bool good() {
    SharedPointer<Book> book;
    KnowledgeRecords all(g_a);
    return store.open_book(record.file, &book) == ZimResult::Ok && book->title() == "Field Guide" && store.list(&all) && all.count() == 1 && all[0]->finished;
  }
};

void test_download() {
  const std::string& all = knowledge_test::field_guide();
  {
    Place p;
    Progress progress;
    CHECK_IS(p.download.run(&p.record, &progress), Result::Ok);
    CHECK(p.good() && p.record.finished && p.record.bytes == all.size() && p.server.sent == all.size() && progress.done == all.size());
    CHECK_IS(p.download.run(&p.record, nullptr), Result::AlreadyThere);
  }
  {   // The connection breaks and goes on where it was.
    Place p;
    p.server.breaks = 2, p.server.breaks_after = 20500;
    CHECK_IS(p.download.run(&p.record, nullptr), Result::Ok);
    CHECK(p.good() && p.server.sent == all.size());
  }
  {   // It stops for good, and goes on another day; what is here is checked again.
    Place p;
    p.server.breaks = 99, p.server.breaks_after = 9000;
    CHECK_IS(p.download.run(&p.record, nullptr), Result::NoConnection);
    const uint64_t have = p.store.size_of(p.record.file, KnowledgeStore::State::Unfinished);
    CHECK(have == 27000 && p.download.detail().contains("closed"));
    p.server.breaks = 0, p.server.sent = 0;
    KnowledgeRecords here(g_a);
    KnowledgeRecord again(g_a);
    CHECK(p.store.list(&here) && here.count() == 1 && copy_record(*here[0], &again));
    CHECK_IS(p.download.run(&again, nullptr), Result::Ok);
    CHECK(p.good() && p.server.sent == all.size() - have);
  }
  {   // The server has trouble the next day, or sends nonsense: what is here stays, and is gone on with later.
    Place p;
    p.server.breaks = 99, p.server.breaks_after = 9000;
    CHECK_IS(p.download.run(&p.record, nullptr), Result::NoConnection);
    const std::string link = p.server.files[str(p.record.url) + ".meta4"];
    p.server.breaks = 0, p.server.sent = 0, p.server.troubled = ".meta4";
    CHECK_IS(p.download.run(&p.record, nullptr), Result::ServerError);
    p.server.troubled.clear(), p.server.files[str(p.record.url) + ".meta4"] = "<html>Back soon</html>";
    CHECK_IS(p.download.run(&p.record, nullptr), Result::ServerError);
    CHECK(p.store.size_of(p.record.file, KnowledgeStore::State::Unfinished) == 27000 && !p.record.digest.empty() && p.server.sent == 0);
    p.server.files.erase(str(p.record.url) + ".meta4"), p.server.troubled = "guide_en_all";      // (gone, and nobody says what there is instead)
    (void)p.download.run(&p.record, nullptr);
    p.server.troubled.clear(), p.server.files[str(p.record.url) + ".meta4"] = link;
    CHECK_IS(p.download.run(&p.record, nullptr), Result::Ok);
    CHECK(p.good());
  }
  {   // The last step was interrupted: some of the files of a split archive have their new names already.
    Place p;
    CHECK(p.store.save(p.record));
    p.record.part_bytes = 25000;
    {
      ArchiveAppender out(p.store);
      CHECK(out.open(p.record, 0) == Status::Ok && out.append(bytes(all)) == Status::Ok && out.flush() == Status::Ok);
    }
    const std::string base = std::string(filesystem::layout::kKnowledgeFolder) + "/" + str(p.record.file);
    CHECK(p.fs.rename(view(base + ".partac"), view(base + ".zimac")) == Status::Ok && p.store.size_of(p.record.file, KnowledgeStore::State::Unfinished) == 50000);
    p.server.files[str(p.record.url) + ".meta4"] = knowledge_test::metalink(all);
    String text(g_a);
    uint64_t size = 0;
    CHECK(parse_metalink(view(p.server.files[str(p.record.url) + ".meta4"]), &size, &p.record.digest));
    CHECK_IS(p.download.run(&p.record, nullptr), Result::Ok);
    CHECK(p.good() && p.server.sent == 0);
    // Deleted in that state, nothing is left behind.
    CHECK(p.fs.rename(view(base + ".zimaa"), view(base + ".partaa")) == Status::Ok && p.store.remove(p.record.file));
    filesystem::DirectoryEntry entry;
    for (const char* end : {".partaa", ".partab", ".partac", ".zimaa", ".zimab", ".zimac", ".json"}) CHECK(p.fs.stat(view(base + end), &entry) == Status::NotFound);
  }
  {   // Begun anew in one file where it was split, and the other way round: nothing of the old one is taken for the new one.
    for (const uint64_t first : {uint64_t{0}, uint64_t{25000}}) {
      Place p;
      p.record.part_bytes = first;
      CHECK(p.store.save(p.record));
      const std::string old(60000, 'x');
      {
        ArchiveAppender out(p.store);
        CHECK(out.open(p.record, 0) == Status::Ok && out.append(bytes(old)) == Status::Ok && out.flush() == Status::Ok);
      }
      p.record.part_bytes = 25000 - first;
      {
        ArchiveAppender out(p.store);
        CHECK(out.open(p.record, 0) == Status::Ok && out.append(bytes(all)) == Status::Ok && out.flush() == Status::Ok);
      }
      CHECK(p.store.size_of(p.record.file, KnowledgeStore::State::Unfinished) == all.size());
      CHECK_IS(p.store.finish(p.record), Result::Ok);
      CHECK(p.good());
    }
  }
  {   // A server that ignores where to go on.
    Place p;
    p.server.breaks = 1, p.server.breaks_after = 30000, p.server.ignores_ranges = true;
    CHECK_IS(p.download.run(&p.record, nullptr), Result::Ok);
    CHECK(p.good());
  }
  {   // Cancelled in the middle: what came stays.
    Place p;
    Progress progress;
    p.server.during = [&](uint64_t sent) { if (sent > 30000) progress.request_cancel(); };
    CHECK_IS(p.download.run(&p.record, &progress), Result::Cancelled);
    CHECK(p.store.size_of(p.record.file, KnowledgeStore::State::Unfinished) > 30000);
  }
  {   // Damaged on the way: it is not kept.
    Place p;
    p.server.files[str(p.record.url)][50000] ^= 1;
    CHECK_IS(p.download.run(&p.record, nullptr), Result::Damaged);
    KnowledgeRecords here(g_a);
    CHECK(p.store.list(&here) && here.count() == 0 && p.store.size_of(p.record.file, KnowledgeStore::State::Unfinished) == 0);
  }
  {   // Not an archive, though its checksum is right.
    Place p;
    p.server.files[str(p.record.url)] = "<html>moved</html>", p.server.files[str(p.record.url) + ".meta4"] = knowledge_test::metalink("<html>moved</html>");
    CHECK_IS(p.download.run(&p.record, nullptr), Result::NotAnArchive);
  }
  {   // The version is gone, a newer one is there.
    Place p;
    p.server.files.clear();
    (void)knowledge_test::publish(g_a, p.server, "guide_en_all", "2026-05", "Guide", all);
    CHECK_IS(p.download.run(&p.record, nullptr), Result::Ok);
    CHECK(p.good() && p.record.file == "guide_en_all_2026-05" && p.record.version == "2026-05");
    BookOffer newest(g_a);
    Reporter report(nullptr, kClock);
    CHECK_IS(p.download.newest("guide_en_all", &newest, report), Result::Ok);
    CHECK_IS(p.download.newest("other", &newest, report), Result::NotThere);
  }
  {   // Without a description there is no checksum, but the archive must still be one.
    Place p;
    p.server.files.erase(str(p.record.url) + ".meta4");
    CHECK_IS(p.download.run(&p.record, nullptr), Result::Ok);
    CHECK(p.good() && p.record.digest.empty());
  }
  {   // Nothing at all.
    Place p;
    p.server.files.clear();
    CHECK_IS(p.download.run(&p.record, nullptr), Result::NotThere);
    p.server.gone = true;
    CHECK_IS(p.download.run(&p.record, nullptr), Result::NoConnection);
  }
}

void test_service() {
  RamFileSystem fs(g_a);
  make_folders(fs);
  map_test::Server server;
  const std::string& all = knowledge_test::field_guide();
  std::vector<knowledge_test::Published> books;
  for (const char* id : {"first_en", "second_en", "third_en"}) books.push_back({id, "2026-01", id, knowledge_test::publish(g_a, server, id, "2026-01", id, all), all.size()});
  server.files[kCollectionsUrl] = knowledge_test::collections("Medicine", books);
  server.files[kWikipediaUrl] = "{\"options\":[{\"id\":\"top\",\"name\":\"Top\",\"description\":\"d\",\"size_mb\":300,\"url\":\"https://x.org/wikipedia_en_top_2026-02.zim\",\"version\":\"2026-02\"}]}";
  KnowledgeHost host;
  host.files = &fs, host.network = &server, host.clock = kClock;
  uint32_t changes = 0;
  host.changed = [](void* c) { ++*static_cast<uint32_t*>(c); }, host.context = &changes;
  const auto state = [](KnowledgeService& s) {
    KnowledgeStatus t(g_a);
    CHECK(s.status(&t));
    return t;
  };
  std::string first_file;
  {
    KnowledgeService s(g_a, host);
    s.start();
    uint64_t offers = 0;
    s.with_offers([&](ArrayView<const UniquePointer<BookOffer>> o, auto) { offers = o.size(); });
    CHECK(offers > 60);
    CHECK(s.refresh_offers());
    s.with_offers([&](ArrayView<const UniquePointer<BookOffer>> o, auto) { offers = o.size(); });
    CHECK(offers == 5 && changes > 0);      // (the drug labels are always among them)
    uint32_t count = 0;
    CHECK(s.set_bytes("Medicine", Tier::Standard, &count) > 0 && count == 2);
    CHECK(s.download("first_en") && !s.download("first_en") && !s.download("no_such"));
    s.with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> b) {
      CHECK(b.size() == 1 && b[0]->finished);
      first_file = b.size() ? str(b[0]->file) : "";
    });
    CHECK(!state(s).failed && s.set_bytes("Medicine", Tier::Standard, &count) > 0 && count == 1 && s.download_set("Medicine", Tier::Comprehensive) == 2);
    s.with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> b) { CHECK(b.size() == 3); });
    CHECK(s.remove("second_en_2026-01") && s.remove("third_en_2026-01"));

    // The drug labels: fetched from another server, and made into a library here. An update of the list says when there are newer ones.
    label_test::publish(g_a, server, "2026-12-30", 2, 10);
    const auto labels_offered = [&](StringView version) {
      bool right = false;
      s.with_offers([&](ArrayView<const UniquePointer<BookOffer>> o, auto) {
        for (const UniquePointer<BookOffer>& one : o) right = right || (one->id == kLabelOffer && one->version == version && one->group == "Medicine");
      });
      return right;
    };
    const auto labels_here = [&](StringView version) {
      uint32_t count = 0;
      bool right = false;
      s.with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> b) {
        for (const UniquePointer<KnowledgeRecord>& one : b)
          if (one->offer == kLabelOffer) ++count, right = one->finished && one->version == version;
      });
      return right && count == 1;
    };
    CHECK(labels_offered("2026-12-16") && s.download(kLabelOffer) && !state(s).failed && labels_here("2026-12-30"));      // (the list here was older than what the server has)
    CHECK(s.refresh_offers() && labels_offered("2026-12-30") && !s.download(kLabelOffer));
    label_test::publish(g_a, server, "2027-01-06", 2, 10);
    CHECK(s.refresh_offers() && labels_offered("2027-01-06") && s.download(kLabelOffer) && labels_here("2027-01-06"));
    CHECK(s.search("zorbine", "openfda_en_drug-labels_2027-01-06"));
    s.with_found([&](ArrayView<const UniquePointer<FoundPage>> f) { CHECK(f.size() == 20); });
    server.files.erase(kLabelListUrl);
    CHECK(s.refresh_offers() && labels_offered("2027-01-06"));      // (what was known stays)
    CHECK(s.remove("openfda_en_drug-labels_2027-01-06"));

    // Reading, searching, bookmarks.
    String address(g_a);
    CHECK(s.main_page(view(first_file), &address) && address.view().ends_with("/index"));
    for (int i = 0; i < 20; ++i) {
      CHECK(s.random_page(view(first_file), &address));
      SharedPointer<Book> book;
      ZimEntry e(g_a);
      CHECK(classify(s, g_a, address, &book, &e) == PageKind::Page);
    }
    CHECK(!s.main_page("nothing", &address) && s.search("burn water", ""));
    uint64_t found = 0;
    std::string burns;
    s.with_found([&](ArrayView<const UniquePointer<FoundPage>> f) {
      found = f.size();
      for (const auto& p : f)
        if (p->title == "Burns") {
          burns = str(p->address);
          CHECK(p->excerpt.view().contains("burn"));
        }
    });
    CHECK(found >= 1 && !burns.empty() && !state(s).searching);
    CHECK(s.search("", "") );
    s.with_found([&](ArrayView<const UniquePointer<FoundPage>> f) { CHECK(f.empty()); });
    CHECK(s.toggle_bookmark("Burns", view(burns)) && s.has_bookmark(view(burns)) && !s.toggle_bookmark("x", "https://example.org/"));
    s.set_dark(true);

    // Copies for other programs.
    const std::string base = burns.substr(0, burns.rfind('/') + 1);
    String path(g_a);
    CHECK_IS(s.export_entry(view(base + "sheet.pdf"), "/Desktop/Documents", false, &path), Result::Ok);
    CHECK(path == "/Desktop/Documents/sheet.pdf" && exists(fs, str(path)));
    CHECK_IS(s.export_entry(view(base + "sheet.pdf"), "/Desktop/Documents", false, &path), Result::Ok);
    CHECK(path != "/Desktop/Documents/sheet.pdf" && exists(fs, str(path)));
    CHECK(s.export_entry(view(base + "nowhere"), "/Desktop/Documents", false, &path) != Result::Ok && s.export_entry("https://example.org/x.pdf", "/Desktop/Documents", false, &path) != Result::Ok);

    // Files of the user's, and one that is none.
    write_file(fs, "/Desktop/Mine.zim", all), write_file(fs, "/Desktop/Bad.zim", "nothing");
    CHECK(s.import_file("/Desktop/Mine.zim"));
    s.with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> b) {
      CHECK(b.size() == 2);
      bool titled = false;
      for (const auto& r : b) titled |= r->file == "Mine" && r->title == "Field Guide";      // (the archive's own title)
      CHECK(titled);
    });
    CHECK(s.import_file("/Desktop/Bad.zim") && state(s).failed && !state(s).result.empty());
    // The Kiwix library.
    String url(g_a);
    CHECK(library_search_url("fourth book", &url));
    server.files[str(url)] = knowledge_test::library({{"fourth_en", "2026-02", "Fourth", knowledge_test::publish(g_a, server, "fourth_en", "2026-02", "Fourth", all), all.size()}});
    CHECK(s.ask_library("fourth book"));
    s.with_offers([&](auto, ArrayView<const UniquePointer<BookOffer>> l) { CHECK(l.size() == 1); });
    CHECK(s.download("fourth_en"));
    s.with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> b) { CHECK(b.size() == 3); });
  }
  {   // Another day: everything is as it was, and a newer version takes the old one's place; the bookmark goes with it.
    (void)knowledge_test::publish(g_a, server, "first_en", "2026-06", "first_en", all);
    books[0].version = "2026-06", books[0].url = knowledge_test::url_of("first_en", "2026-06");
    server.files[kCollectionsUrl] = knowledge_test::collections("Medicine", books);
    KnowledgeService s(g_a, host);
    s.start();
    CHECK(s.dark() && s.refresh_offers() && s.download("first_en"));
    uint32_t firsts = 0;
    s.with_books([&](ArrayView<const UniquePointer<KnowledgeRecord>> b) {
      for (const auto& r : b) firsts += r->offer == "first_en" && r->version == "2026-06" ? 1 : r->offer == "first_en" ? 100 : 0;
    });
    CHECK(firsts == 1);
    String address(g_a);
    CHECK(s.bookmark_address(0, &address) && address.view().ends_with("/burns") && s.remove_bookmark(0) && !s.bookmark_address(0, &address) && !s.remove_bookmark(0));
    // Without a connection it says so; what is here goes on working.
    server.gone = true;
    CHECK(s.ask_library("anything") && state(s).failed && s.main_page("first_en_2026-06", &address));
  }
  {   // Without a network.
    host.network = nullptr;
    KnowledgeService s(g_a, host);
    s.start();
    CHECK(!s.download("second_en") && !s.refresh_offers() && !s.ask_library("x") && s.search("burn", ""));
  }
}

// What a page, the search and the titles do with an archive that is not as it should be.
void use(const std::string& file) {
  SharedPointer<Book> book = open_bytes(file);
  if (!book) return;
  ZimArchive& z = book->archive();
  ZimEntry e(g_a);
  ByteBuffer out(g_a);
  (void)z.main_page(&e);
  for (uint32_t i = 0; i < z.header().entries && i < 60; i += 3)
    if (z.entry(i, &e) == ZimResult::Ok && z.resolve(&e) == ZimResult::Ok) out.clear(), (void)z.read(e, 1u << 20, &out);
  List<Hit> hits(g_a);
  (void)search(ArrayView<const SharedPointer<Book>>(&book, 1), g_a, "burn water", 50, false, Stop{}, &hits);
  String text(g_a);
  if (!hits.empty()) (void)make_excerpt(*book, hits[0].page, "burn", 200, &text);
}

void test_damage() {
  const std::string& all = knowledge_test::field_guide();
  use(all);
  for (size_t n = 0; n < all.size(); n += n < 200 ? 1 : 997) {
    ZimResult r = ZimResult::Ok;
    (void)open_bytes(all.substr(0, n), &r);
    CHECK(r != ZimResult::Ok);
  }
  for (int i = 0; i < 1500; ++i) {
    std::string damaged = all;
    for (uint32_t n = 1 + random_number() % 4; n; --n) {
      const uint32_t at = i % 3 == 0 ? random_number() % 80 : i % 3 == 1 ? random_number() % 4000 : random_number() % static_cast<uint32_t>(all.size());
      damaged[at] = static_cast<char>(i % 2 ? damaged[at] ^ (1 << random_number() % 8) : random_number());
    }
    use(damaged);
  }
  // The index by itself, where the bytes are not behind the archive's compression.
  SharedPointer<Book> book = open_bytes(all);
  if (!book) return;
  const std::string index = content(*book, "fulltext/xapian", 'X');
  CHECK(index.size() > 10000);
  const auto walk = [](const std::string& file) {
    XapianIndex x(g_a);
    if (!x.open(UniquePointer<media::MemoryByteSource>::make(g_a, bytes(file)))) return 0u;
    uint32_t terms = 0;
    (void)x.each_term("", [&](StringView term, uint32_t) {
      XapianIndex::Postings p(g_a);
      if (p.open(x, term))
        for (uint32_t n = 0; !p.at_end() && n < 200; ++n) p.advance();
      return ++terms < 200;
    });
    String path(g_a);
    for (uint32_t d = 0; d < 10; ++d) (void)x.document(d, &path);
    return terms;
  };
  CHECK(walk(index) > 50);
  {   // (the keys of an undamaged one only grow)
    XapianIndex x(g_a);
    uint32_t terms = 0;
    CHECK(x.open(UniquePointer<media::MemoryByteSource>::make(g_a, bytes(index))) && x.each_term("", [&](StringView, uint32_t) { return ++terms, true; }) && terms > 50);
  }
  for (size_t n = 0; n < index.size(); n += 499) (void)walk(index.substr(0, n));
  for (int i = 0; i < 1500; ++i) {
    std::string damaged = index;
    for (uint32_t n = 1 + random_number() % 6; n; --n) damaged[random_number() % (i % 2 ? 300 : damaged.size())] = static_cast<char>(random_number());
    (void)walk(damaged);
  }
}

// Memory runs out at every place once: nothing is lost and nothing breaks.
void test_memory() {
  for (int64_t n = 0; n < 400; n += n < 60 ? 1 : 7) {
    g_a.fail_after = n;
    {
      SharedPointer<Book> book = SharedPointer<Book>::make(g_a, g_a);
      auto source = UniquePointer<media::MemoryByteSource>::make(g_a, bytes(knowledge_test::field_guide()));
      if (book && source && book->open("guide", util::move(source)) == ZimResult::Ok) {
        List<Hit> hits(g_a);
        (void)search(ArrayView<const SharedPointer<Book>>(&book, 1), g_a, "burn", 50, false, Stop{}, &hits);
      }
    }
    g_a.fail_after = -1;
  }
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  CHECK(knowledge_test::field_guide().size() > 50000);
  test_words();
  test_archive();
  test_search();
  test_pages();
  test_catalog();
  test_store();
  test_download();
  test_service();
  test_memory();
  test_damage();
  CHECK(g_a.live == 0);
  if (g_failed) return printf("KnowledgeTest: %d of %d checks FAILED\n", g_failed, g_checks), 1;
  printf("KnowledgeTest: all %d checks passed\n", g_checks);
  return 0;
}
