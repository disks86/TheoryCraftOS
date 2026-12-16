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

// The PDF reader (src/Document/Pdf/Reader) and the worker behind the viewer (PdfPages): the structure of files (tables and streams of cross-references, object
// streams, updates, files without a table), the filters, pictures of the pages of tests/data/pdf beside those another program drew of them,
// or beside the pictures the samples were made from (scripts/make_pdf_references.py), text, links, outline and labels; and then the same files cut short, with wrong bits and bytes, and with memory running out,
// which must never lead outside a buffer, leak, or take for ever. Run with tests/run_host_tests.sh PdfReaderTest (ASan and UBSan).

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>

#include <chrono>
#include <random>
#include <string>
#include <vector>

#include "Document/Pdf/PdfPages.hpp"
#include "Document/Pdf/Reader/PdfDocument.hpp"
#include "FileSystem/Ram/RamFileSystem.hpp"
#include "PdfTestData.hpp"

using namespace document::pdf;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr const char* kFolder = "tests/data/pdf/";

struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;      // allocations that still succeed; -1: all of them
  int64_t count = 0;
  size_t used = 0, limit = size_t{1} << 30;
  void* give(void* p) {
    if (p) used += malloc_usable_size(p);
    return p;
  }
  bool take(uint64_t n) {
    ++count;
    if (n == 0 || n > limit || used + n > limit || left == 0) return false;
    left -= left > 0;
    return true;
  }
  void* allocate(uint64_t n) override { return take(n) ? give(malloc(n)) : nullptr; }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    return take(n) ? give(aligned_alloc(align, (n + align - 1) / align * align)) : nullptr;
  }
  void deallocate(void* p) override {
    if (p) used -= malloc_usable_size(p);
    free(p);
  }
};

ConstByteView bytes_of(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
std::string str(StringView v) { return std::string(v.data(), v.size()); }
std::string text_of(StringView v) {      // for comparing: without the last line ends
  std::string s = str(v);
  while (!s.empty() && (s.back() == '\n' || s.back() == ' ')) s.pop_back();
  return s;
}

std::string read_file(const std::string& name) {
  std::string out;
  if (FILE* f = fopen((kFolder + name).c_str(), "rb")) {
    char buffer[4096];
    for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) out.append(buffer, n);
    fclose(f);
  }
  return out;
}
const char* password_of(const std::string& name) { return name.find("_pw") != std::string::npos ? "user" : ""; }

OpenResult open(PdfDocument& d, const std::string& file, const char* password = "") {
  if (!d.data().append(bytes_of(file))) return OpenResult::OutOfMemory;
  return d.open(password);
}

// The first page at `scale`, a pixel each as 0xRRGGBB.
struct Picture {
  int32_t width = 0, height = 0;
  std::vector<uint32_t> pixels;
  uint32_t at(int32_t x, int32_t y) const { return pixels.at(static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)); }
};
Picture draw(const std::string& file, double scale = 1, const char* password = "", uint32_t page = 0) {
  TestAllocator a;
  Picture out;
  {
    PdfDocument d(a);
    if (open(d, file, password) != OpenResult::Ok) return out;
    double w = 0, h = 0;
    d.page_size(page, &w, &h);
    const IRect area{0, 0, static_cast<int32_t>(w * scale + 0.5), static_cast<int32_t>(h * scale + 0.5)};
    Canvas canvas(a);
    if (!d.render(page, scale, area, nullptr, &canvas)) return out;
    out.width = area.x1;
    out.height = area.y1;
    for (const uint32_t p : canvas.pixels()) out.pixels.push_back(p & 0xFFFFFF);
    if (out.pixels.size() < static_cast<size_t>(out.width) * static_cast<size_t>(out.height)) out = Picture();
  }
  CHECK(a.used == 0);
  return out;
}

std::string text(const std::string& file, uint32_t page = 0) {
  TestAllocator a;
  PdfDocument d(a);
  PageText t(a);
  return open(d, file) == OpenResult::Ok && d.text(page, nullptr, &t) ? text_of(t.text()) : "(none)";
}

// --- The samples --------------------------------------------------------------------------------------------------------------------------

std::vector<std::string> g_samples;

void samples() {
  const std::string all = read_file("references.txt");
  size_t at = 0;
  while (at < all.size()) {
    const size_t end = all.find('\n', at);
    const std::string line = all.substr(at, end - at);
    at = end + 1;
    char name[64], cells[1024];
    double scale = 0;
    int width = 0, height = 0;
    if (sscanf(line.c_str(), "%63s %lf %d %d %1023s", name, &scale, &width, &height, cells) != 5) {
      CHECK(!"a line of references.txt");
      continue;
    }
    g_samples.push_back(name);
    const Picture p = draw(read_file(name), scale, password_of(name));
    if (p.width != width || p.height != height) {
      printf("FAILED %s: %d by %d, not %d by %d\n", name, p.width, p.height, width, height);
      ++g_failed;
      continue;
    }
    // The mean colours of 12 by 12 cells. The two programs smooth edges and pictures in their own ways, so a little is allowed (broken decoding of a picture is 10 and more).
    constexpr int kCells = 12;
    double sum = 0;
    int worst = 0;
    for (int cy = 0; cy < kCells; ++cy)
      for (int cx = 0; cx < kCells; ++cx) {
        const int x0 = cx * width / kCells, x1 = (cx + 1) * width / kCells, y0 = cy * height / kCells, y1 = (cy + 1) * height / kCells;
        uint64_t total[3] = {};
        for (int y = y0; y < y1; ++y)
          for (int x = x0; x < x1; ++x)
            for (int c = 0; c < 3; ++c) total[c] += p.at(x, y) >> (16 - 8 * c) & 0xFF;
        for (int c = 0; c < 3; ++c) {
          int there = 0;
          (void)sscanf(cells + (cy * kCells + cx) * 6 + c * 2, "%2x", reinterpret_cast<unsigned*>(&there));
          const int away = abs(static_cast<int>(total[c] / static_cast<uint64_t>((x1 - x0) * (y1 - y0))) - there);
          sum += away;
          worst = away > worst ? away : worst;
        }
      }
    const double mean = sum / (kCells * kCells * 3);
    if (getenv("PDF_SHOW")) printf("%-24s mean %.2f worst %d\n", name, mean, worst);
    if (mean > 3.5 || worst > 32) {
      printf("FAILED %s: %.2f away from the reference, %d at worst\n", name, mean, worst);
      ++g_failed;
    }
  }
  CHECK(g_samples.size() > 90);
}

// --- Files --------------------------------------------------------------------------------------------------------------------------------

const std::string kSquare = "1 0 0 rg 50 25 100 50 re f";      // red, in the middle of the page pdf_test::page() makes
bool is_square(const Picture& p) { return p.width == 200 && p.at(100, 50) == 0xFF0000 && p.at(55, 30) == 0xFF0000 && p.at(45, 50) == 0xFFFFFF && p.at(100, 20) == 0xFFFFFF; }

std::string number(uint64_t n, int bytes) {
  std::string s;
  while (bytes-- > 0) s.push_back(static_cast<char>(n >> (8 * bytes)));
  return s;
}

void structure() {
  const std::string good = pdf_test::page(kSquare);
  CHECK(is_square(draw(good)));
  // Without the table, with its start wrong, with rubbish before the header and after the end: found all the same.
  pdf_test::File f;
  f.objects = {"<</Type/Catalog/Pages 2 0 R>>", "<</Type/Pages/Count 1/Kids[3 0 R]>>", "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R>>"};
  f.stream(kSquare);
  CHECK(is_square(draw(f.bytes())) && is_square(draw(f.bytes(false))) && is_square(draw("rubbish\n" + f.bytes())) && is_square(draw(f.bytes() + std::string(2000, '\n'))));
  std::string wrong = f.bytes();
  wrong.replace(wrong.find("startxref\n") + 10, 3, "999");
  TestAllocator a;
  {
    PdfDocument d(a);
    CHECK(is_square(draw(wrong)) && open(d, wrong) == OpenResult::Ok && d.repaired());
    PdfDocument whole(a);
    CHECK(open(whole, good) == OpenResult::Ok && !whole.repaired() && !whole.encrypted() && whole.may_copy() && whole.may_print());
  }
  // An update at the end of the file: the page gets another content.
  std::string updated = f.bytes();
  const size_t old_start = updated.rfind("xref\n0 "), object = updated.size();
  const std::string blue = "0 0 1 rg 0 0 200 100 re f";
  updated += "4 0 obj\n<</Length " + std::to_string(blue.size()) + ">>stream\n" + blue + "\nendstream\nendobj\n";
  const size_t start = updated.size();
  char row[32];
  snprintf(row, sizeof(row), "%010zu 00000 n \n", object);
  updated += "xref\n4 1\n" + std::string(row) + "trailer\n<</Size 5/Root 1 0 R/Prev " + std::to_string(old_start) + ">>\nstartxref\n" + std::to_string(start) + "\n%%EOF\n";
  CHECK(draw(updated).at(5, 5) == 0x0000FF);
  // A cross-reference stream, and the catalog, the pages and the page in an object stream.
  std::string inside, heads;
  for (int i = 0; i < 3; ++i) {
    heads += std::to_string(i + 1) + " " + std::to_string(inside.size()) + " ";
    inside += f.objects[static_cast<size_t>(i)] + " ";
  }
  std::string modern = "%PDF-1.5\n";
  const size_t content_at = modern.size();
  modern += "4 0 obj\n" + f.objects[3] + "\nendobj\n";
  const size_t stream_at = modern.size();
  modern += "5 0 obj\n<</Type/ObjStm/N 3/First " + std::to_string(heads.size()) + "/Length " + std::to_string(heads.size() + inside.size()) + ">>stream\n" + heads + inside + "\nendstream\nendobj\n";
  const size_t table_at = modern.size();
  std::string rows = number(0, 1) + number(0, 4) + number(0xFFFF, 2);
  for (int i = 0; i < 3; ++i) rows += number(2, 1) + number(5, 4) + number(static_cast<uint64_t>(i), 2);
  rows += number(1, 1) + number(content_at, 4) + number(0, 2) + number(1, 1) + number(stream_at, 4) + number(0, 2) + number(1, 1) + number(table_at, 4) + number(0, 2);
  modern += "6 0 obj\n<</Type/XRef/Size 7/W[1 4 2]/Root 1 0 R/Length " + std::to_string(rows.size()) + ">>stream\n" + rows + "\nendstream\nendobj\nstartxref\n" + std::to_string(table_at) + "\n%%EOF\n";
  CHECK(is_square(draw(modern)));
  CHECK(is_square(draw(modern.substr(0, table_at))));      // (cut before its table: the object streams are looked into)

  // No document; one with no page; pages that go round in circles.
  const auto result = [&](const std::string& file) {
    PdfDocument d(a);
    return open(d, file);
  };
  CHECK(result("") == OpenResult::NotPdf && result("Dear reader") == OpenResult::NotPdf && result("%PDF-1.4\nnothing") == OpenResult::Damaged);
  pdf_test::File round;
  round.objects = {"<</Type/Catalog/Pages 2 0 R>>", "<</Type/Pages/Count 1/Kids[2 0 R 2 0 R]>>"};
  CHECK(result(round.bytes()) == OpenResult::Damaged);
  // Turned pages, a crop box, inherited entries, a unit of its own.
  const Picture turned = draw(pdf_test::page("1 0 0 rg 0 0 50 100 re f", "", "/MediaBox[0 0 200 100]/Rotate 90"));
  CHECK(turned.width == 100 && turned.height == 200 && turned.at(50, 10) == 0xFF0000 && turned.at(50, 100) == 0xFFFFFF);
  const Picture cropped = draw(pdf_test::page("1 0 0 rg 0 0 50 100 re f", "", "/MediaBox[0 0 200 100]/CropBox[40 0 100 100]"));
  CHECK(cropped.width == 60 && cropped.at(5, 50) == 0xFF0000 && cropped.at(20, 50) == 0xFFFFFF);
  CHECK(draw(pdf_test::page("", "", "/MediaBox[0 0 200 100]/UserUnit 2")).width == 400);
}

void filters() {
  const auto filtered = [](const std::string& data, const std::string& entries) {
    pdf_test::File f;
    f.objects = {"<</Type/Catalog/Pages 2 0 R>>", "<</Type/Pages/Count 1/Kids[3 0 R]>>", "<</Type/Page/Parent 2 0 R/MediaBox[0 0 200 100]/Contents 4 0 R>>"};
    f.stream(data, entries);
    return is_square(draw(f.bytes()));
  };
  const auto hex = [](const std::string& s) {
    std::string out;
    char two[4];
    for (const char c : s) snprintf(two, sizeof(two), "%02x", static_cast<uint8_t>(c)), out += two;
    return out + ">";
  };
  const auto base85 = [](const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); i += 4) {
      uint32_t v = 0;
      const size_t n = s.size() - i < 4 ? s.size() - i : 4;
      for (size_t k = 0; k < 4; ++k) v = v << 8 | (k < n ? static_cast<uint8_t>(s[i + k]) : 0);
      char five[5];
      for (int k = 4; k >= 0; --k) five[k] = static_cast<char>('!' + v % 85), v /= 85;
      if (n == 4 && std::string(five, 5) == "!!!!!") out += "z";
      else out.append(five, n + 1);
    }
    return out + "~>";
  };
  const auto runs = [](const std::string& s) { return std::string(1, static_cast<char>(s.size() - 1)) + s + static_cast<char>(128); };
  const auto lzw = [](const std::string& s) {      // no strings, only single bytes: 9 bits each, and a fresh table often enough
    std::string out;
    uint32_t bits = 0, n = 0;
    const auto put = [&](uint32_t code) {
      bits = bits << 9 | code;
      for (n += 9; n >= 8; n -= 8) out.push_back(static_cast<char>(bits >> (n - 8)));
    };
    for (size_t i = 0; i < s.size(); ++i) {
      if (i % 200 == 0) put(256);
      put(static_cast<uint8_t>(s[i]));
    }
    put(257);
    out.push_back(static_cast<char>(bits << (8 - n)));
    return out;
  };
  const auto stored = [](const std::string& s) {      // a zlib stream that compresses nothing
    uint32_t x = 1, y = 0;
    for (const char c : s) x = (x + static_cast<uint8_t>(c)) % 65521, y = (y + x) % 65521;
    const uint16_t n = static_cast<uint16_t>(s.size());
    return std::string("\x78\x01\x01", 3) + static_cast<char>(n) + static_cast<char>(n >> 8) + static_cast<char>(~n) + static_cast<char>(~n >> 8) + s + number(uint64_t{y} << 16 | x, 4);
  };
  CHECK(filtered(hex(kSquare), "/Filter/ASCIIHexDecode") && filtered(base85(kSquare), "/Filter/ASCII85Decode") && filtered(runs(kSquare), "/Filter/RunLengthDecode"));
  CHECK(filtered(lzw(kSquare), "/Filter/LZWDecode") && filtered(stored(kSquare), "/Filter/FlateDecode") && filtered(hex(base85(stored(kSquare))), "/Filter[/AHx/A85/Fl]"));
  // PNG prediction: every row after one that says how it was made; here each way in turn.
  constexpr size_t kColumns = 5;
  std::string padded = kSquare, predicted;
  while (padded.size() % kColumns) padded += ' ';
  const auto at = [&](size_t row, size_t x) { return row == 0 ? 0 : static_cast<uint8_t>(padded[(row - 1) * kColumns + x]); };
  for (size_t row = 1; row <= padded.size() / kColumns; ++row) {
    const size_t way = (row - 1) % 5;
    predicted.push_back(static_cast<char>(way));
    for (size_t x = 0; x < kColumns; ++x) {
      const int left = x ? at(row, x - 1) : 0, up = at(row - 1, x), corner = x ? at(row - 1, x - 1) : 0, p = left + up - corner;
      const int pa = abs(p - left), pb = abs(p - up), pc = abs(p - corner), paeth = pa <= pb && pa <= pc ? left : pb <= pc ? up : corner;
      const int guess[] = {0, left, up, (left + up) / 2, paeth};
      predicted.push_back(static_cast<char>(at(row, x) - guess[way]));
    }
  }
  CHECK(filtered(stored(predicted), "/Filter/FlateDecode/DecodeParms<</Predictor 15/Columns 5>>"));
  CHECK(!filtered(kSquare, "/Filter/NoSuchFilter"));
}

// --- Text, links, outline -----------------------------------------------------------------------------------------------------------------

void contents() {
  CHECK(text(pdf_test::page("BT /F 12 Tf 10 50 Td (Hello,) Tj 40 0 Td (world) Tj -40 -20 Td (caf\\351 \\223x\\224) Tj ET")) == "Hello, world\ncaf\xC3\xA9 \xE2\x80\x9Cx\xE2\x80\x9D");
  // (letters moved apart by TJ are one word, words moved apart are two)
  CHECK(text(pdf_test::page("BT /F 12 Tf 10 50 Td [(W) 80 (ater) -600 (well)] TJ ET")) == "Water well");
  TestAllocator a;
  {
    PdfDocument d(a);
    CHECK(open(d, pdf_test::book()) == OpenResult::Ok && d.page_count() == 12);
    double w = 0, h = 0;
    d.page_size(11, &w, &h);
    CHECK(w == 612 && h == 792);
    String s(a);
    CHECK(d.title(&s) && s == "The Book of Knots");
    const auto label = [&](uint32_t page) { return d.page_label(page, &s) ? str(s) : std::string("(none)"); };
    CHECK(label(0) == "i" && label(1) == "ii" && label(2) == "1" && label(11) == "10");
    List<OutlineItem> outline(a);
    CHECK(d.outline(&outline) && outline.count() == 14);
    if (outline.count() == 14) {
      CHECK(outline[0].title == "Part One" && outline[0].level == 0 && outline[0].open && outline[0].has_children && outline[7].title == "Part Two" && !outline[7].open);
      CHECK(outline[5].title == "Chapter 5" && outline[5].level == 1 && outline[5].action.kind == Action::Kind::Go && outline[5].action.destination.page == 4 && outline[5].action.destination.y == 0);
    }
    List<Link> links(a);
    CHECK(d.links(0, &links) && links.count() == 4);
    if (links.count() == 4) {
      CHECK(links[0].action.kind == Action::Kind::Go && links[0].action.destination.page == 4 && links[0].action.destination.has_y && links[0].action.destination.y == 100);
      CHECK(links[0].box.x0 == 72 && links[0].box.y0 == 792 - 690 && links[0].box.y1 == 792 - 676);
      CHECK(links[1].action.kind == Action::Kind::Web && links[1].action.address == "http://example.com/knots");
      CHECK(links[2].action.kind == Action::Kind::File && links[2].action.address == "other.pdf" && links[2].action.destination.page == 2 && links[3].action.kind == Action::Kind::NextPage);
    }
    CHECK(d.links(3, &links) && links.count() == 0);
    // Searching: several words, whatever their case and the space between them; both ways; the end of the text.
    PageText t(a);
    CHECK(d.text(2, nullptr, &t) && t.complete());
    uint64_t b = 0, e = 0, first = 0, last = 0;
    CHECK(t.find("zebra TIES   no", 0, false, &b, &e) && str(t.text().substr(b, e - b)) == "zebra ties no");
    CHECK(t.find("line 1 of", 0, false, &b, &e) && t.find("water", e, false, &b, &e) && !t.find("giraffe", 0, false, &b, &e) && !t.find("", 0, false, &b, &e) && !t.find("  ", 0, false, &b, &e));
    const uint64_t forwards = b;
    CHECK(t.find("water", UINT64_MAX, true, &b, &e) && b > forwards);
    uint32_t found = 0;
    for (uint64_t at = 0; t.find("water", at, false, &b, &e); at = e) ++found;
    CHECK(found == 10);
    // Where characters are, and back.
    CHECK(t.find("zebra", 0, false, &b, &e));
    t.characters_of(b, e, &first, &last);
    CHECK(last == first + 5 && str(t.between(first, last)) == "zebra");
    const Box z = t.characters()[first].box;
    CHECK(t.place_at(z.x0 + 0.5, (z.y0 + z.y1) / 2) == first);
    t.word_at(first + 2, &b, &e);
    CHECK(b == first && e == last);
    t.line_at(first + 2, &b, &e);
    CHECK(text_of(t.between(b, e)) == "A zebra ties no knots.");
  }
  // Passwords: the one for reading, the owner's, a wrong one.
  for (const char* name : {"enc_rc40_pw.pdf", "enc_rc128_pw.pdf", "enc_aes128_pw.pdf", "enc_aes128m_pw.pdf", "enc_aes256r5_pw.pdf", "enc_aes256r6_pw.pdf"}) {
    PdfDocument d(a);
    CHECK(open(d, read_file(name)) == OpenResult::NeedsPassword && d.open("wrong") == OpenResult::NeedsPassword && d.open("user") == OpenResult::Ok && d.encrypted());
    PdfDocument owner(a);
    CHECK(open(owner, read_file(name), "owner") == OpenResult::Ok && owner.page_count() == 1);
  }
  CHECK(a.used == 0);
}

// --- The worker behind the viewer ---------------------------------------------------------------------------------------------------------

void pages() {
  TestAllocator a;
  {
    filesystem::RamFileSystem fs(a);
    const auto put = [&](const char* path, const std::string& bytes) {
      UniquePointer<filesystem::IFile> f;
      uint64_t done = 0;
      return fs.open_file(path, filesystem::OpenMode::CreateTruncate, &f) == filesystem::Status::Ok && f->write(0, bytes_of(bytes), &done) == filesystem::Status::Ok && done == bytes.size();
    };
    CHECK(put("/book.pdf", pdf_test::book()) && put("/letter.pdf", "Dear reader") && put("/secret.pdf", read_file("enc_aes128_pw.pdf")) && put("/empty.pdf", ""));
    uint32_t told = 0;
    PdfPages p(a);
    p.on_changed([](void* context, uint32_t what) { *static_cast<uint32_t*>(context) |= what; }, &told);
    CHECK(p.status().state == PdfPages::State::Empty && p.idle() && !p.info());
    CHECK(p.open(fs, "/book.pdf") && p.status().state == PdfPages::State::Ready && (told & PdfPages::kState));
    const uint32_t serial = p.status().serial;
    CHECK(p.info() && p.info()->sizes.count() == 12 && p.info()->labels.count() == 12 && p.info()->title == "The Book of Knots" && p.info()->outline.count() == 14);
    // Pages that are wanted are there afterwards, with their text.
    const IRect whole{0, 0, 612, 792}, part{100, 100, 200, 200}, more{50, 50, 300, 300};
    const PdfPages::Wanted wanted[] = {{0, 1, whole, whole, true}, {1, 1, part, more, true}, {2, 1, whole, whole, false}};
    told = 0;
    p.want(ArrayView<const PdfPages::Wanted>(wanted, 3));
    CHECK(told == (PdfPages::kImages | PdfPages::kContents));
    uint32_t images = 0;
    for (uint32_t page = 0; page < 12; ++page)
      p.images(page, [&](const SharedPointer<PdfPages::Image>& i) { images += i->surface().valid() && i->scale == 1 && (page != 1 || (i->surface().width == 250 && i->covers(1, 1, part))); });
    CHECK(images == 3 && p.contents(0) && p.contents(0)->links.count() == 4 && p.contents(1) && p.contents(2) && !p.contents(5));
    told = 0;
    p.want(ArrayView<const PdfPages::Wanted>(wanted, 3));
    CHECK(told == 0);      // (nothing to do)
    // Searching from a page on, past the end, the other way; what is not there.
    CHECK(p.find("ZEBRA", 3, 0, false) && p.found().found && p.found().page == 8 && !p.found().wrapped);
    CHECK(p.find("zebra", 8, PdfPages::Found().first + 1000, false) && p.found().found && p.found().page == 2 && p.found().wrapped);
    CHECK(p.find("zebra", 2, 0, true) && p.found().found && p.found().page == 8 && p.found().wrapped);
    CHECK(p.find("giraffe", 0, 0, false) && !p.found().found && p.found().any_text && !p.found().running);
    // Copying over pages.
    String copied(a);
    bool all = false;
    CHECK(!p.take_copied(&copied, &all) && p.copy(TextPlace{10, 0}, TextPlace{11, 9}) && p.take_copied(&copied, &all) && all);
    CHECK(copied.view().starts_with("Chapter 11\n") && copied.view().ends_with("Chapter 1") && !p.take_copied(&copied, &all));
    Canvas canvas(a);
    CHECK(p.draw(3, 0.5, &canvas) && canvas.pixels().count() >= 306u * 396u && !p.draw(12, 1, &canvas) && !p.draw(0, 1e9, &canvas));
    // Others.
    CHECK(p.open(fs, "/letter.pdf") && p.status().state == PdfPages::State::Failed && p.status().failure == PdfPages::Failure::NotPdf && p.status().serial != serial && !p.info() && !p.contents(0) && !p.draw(0, 1, &canvas));
    CHECK(p.open(fs, "/empty.pdf") && p.status().failure == PdfPages::Failure::NotPdf);
    CHECK(p.open(fs, "/none.pdf") && p.status().failure == PdfPages::Failure::File && p.status().file == filesystem::Status::NotFound);
    CHECK(p.open(fs, "/secret.pdf") && p.status().state == PdfPages::State::NeedsPassword && p.status().refusals == 0 && p.give_password("wrong") && p.status().state == PdfPages::State::NeedsPassword && p.status().refusals == 1);
    CHECK(p.give_password("user") && p.status().state == PdfPages::State::Ready && p.info()->encrypted && !p.give_password("user"));
    p.close();
    CHECK(p.status().state == PdfPages::State::Empty && !p.info());
    // Memory runs out somewhere on the way: said, or got over.
    for (int64_t left = 0; left < 400; left += 3) {
      a.left = left;
      if (p.open(fs, "/book.pdf")) {
        p.want(ArrayView<const PdfPages::Wanted>(wanted, 3));
        (void)p.find("zebra", 0, 0, false);
        if (p.copy(TextPlace{0, 0}, TextPlace{11, 0})) (void)p.take_copied(&copied, &all);
      }
      a.left = -1;
    }
    CHECK(p.open(fs, "/book.pdf") && p.status().state == PdfPages::State::Ready);
    p.shut_down();
    CHECK(!p.open(fs, "/book.pdf") && p.idle());
  }
  CHECK(a.used == 0);
}

// --- Damage -------------------------------------------------------------------------------------------------------------------------------

// Everything that can be asked of a file.
void use(TestAllocator& a, const std::string& file, const char* password) {
  PdfDocument d(a);
  if (open(d, file, password) != OpenResult::Ok) return;
  String s(a);
  (void)d.title(&s);
  List<OutlineItem> outline(a);
  (void)d.outline(&outline);
  for (uint32_t p = 0; p < d.page_count() && p < 2; ++p) {
    double w = 0, h = 0;
    d.page_size(p, &w, &h);
    const double longer = w > h ? w : h, scale = longer > 0 ? 150 / longer : 1;
    Canvas canvas(a);
    (void)d.render(p, scale, {0, 0, static_cast<int32_t>(w * scale + 1), static_cast<int32_t>(h * scale + 1)}, nullptr, &canvas);
    List<Link> links(a);
    (void)d.links(p, &links);
    PageText t(a);
    uint64_t b = 0, e = 0;
    if (d.text(p, nullptr, &t)) (void)t.find("a b", 0, false, &b, &e);
    (void)d.page_label(p, &s);
  }
}

void damage(const std::string& name, const std::string& file, const char* password, uint32_t rounds) {
  int64_t allocations = 0;
  {
    TestAllocator a;
    use(a, file, password);
    allocations = a.count;
  }
  for (uint32_t i = 0; i < rounds; ++i) {
    std::mt19937 random(i * 7919 + static_cast<uint32_t>(file.size()));
    std::string bad = file;
    TestAllocator a;
    switch (i % 4) {
      case 0: bad.resize(random() % file.size()); break;
      case 1:      // a few wrong bits
        for (uint32_t n = 1 + random() % 4; n > 0; --n) bad[random() % bad.size()] ^= static_cast<char>(1 << random() % 8);
        break;
      case 2: {      // wrong bytes, and a piece from elsewhere
        for (uint32_t n = 1 + random() % 30; n > 0; --n) bad[random() % bad.size()] = static_cast<char>(random());
        if (bad.size() > 64) bad.replace(random() % (bad.size() - 32), 32, bad.substr(random() % (bad.size() - 32), 32));
        break;
      }
      default: a.left = allocations ? static_cast<int64_t>(random() % static_cast<uint64_t>(allocations)) : 0; break;
    }
    const auto start = std::chrono::steady_clock::now();
    use(a, bad, password);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    if (a.used != 0 || seconds > 60) {
      printf("FAILED %s, damage %u: %zu bytes left behind, %.1f s\n", name.c_str(), i, a.used, seconds);
      ++g_failed;
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  const uint32_t rounds = argc > 1 ? static_cast<uint32_t>(atoi(argv[1])) : 8;
  samples();
  structure();
  filters();
  contents();
  pages();
  for (const std::string& name : g_samples) damage(name, read_file(name), password_of(name), rounds);
  damage("book", pdf_test::book(), "", rounds * 20);
  if (g_failed) {
    printf("PdfReaderTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("PdfReaderTest: all passed\n");
  return 0;
}
