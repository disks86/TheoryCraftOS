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

// Host test of the Word 97-2003 format of the word processor (src/WordProcessor/Doc.cpp) and of the compound file writer under it
// (src/Media/CompoundFileWriter.cpp). The writer's files are read back by media::CompoundFile, their directory tree checked against the
// red-black rules and the specification's order, and large ones grow DIFAT sectors. A document that uses everything the model holds is
// written, read back and written again (the same bytes); files built here byte by byte read as Word's do: compressed and Unicode pieces out
// of order, fields, tables, colours by index, toggled properties over chains of styles, character styles, lists and their overrides,
// hidden and special characters, page breaks, a PAPX in the Data stream. Files cut short, with a bit wrong, or meeting an allocator that
// fails are read without a crash or a leak. Run with tests/run_host_tests.sh DocTest (ASan and UBSan).
//
//   DocTest write <file.doc>   writes the sample document (for checking it in another word processor)
//   DocTest read <file.doc>    prints what the reader makes of a file

#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <vector>

#include "Media/CompoundFile.hpp"
#include "Media/CompoundFileWriter.hpp"
#include "Media/Zip.hpp"
#include "WordProcessor/Doc.hpp"
#include "WordProcessor/Document.hpp"

using namespace wordprocessor;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;   // allocations that still succeed; -1: all of them
  int64_t live = 0;    // allocations not yet given back
  bool take() {
    if (left < 0) return true;
    if (left == 0) return false;
    --left;
    return true;
  }
  void* allocate(uint64_t n) override {
    void* p = n && take() ? malloc(n) : nullptr;
    live += p != nullptr;
    return p;
  }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    void* p = n && take() ? aligned_alloc(align, (n + align - 1) / align * align) : nullptr;
    live += p != nullptr;
    return p;
  }
  void deallocate(void* p) override {
    live -= p != nullptr;
    free(p);
  }
};

std::string str(StringView v) { return std::string(v.data(), v.size()); }
std::string str(ConstByteView v) { return std::string(reinterpret_cast<const char*>(v.data()), v.size()); }
ConstByteView view_of(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

void put16(std::string& s, uint32_t v) {
  s += static_cast<char>(v & 0xFF);
  s += static_cast<char>((v >> 8) & 0xFF);
}
void put32(std::string& s, uint32_t v) {
  put16(s, v & 0xFFFF);
  put16(s, v >> 16);
}
void set32(std::string& s, uint64_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) s[at + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
}
uint32_t get16(const std::string& s, uint64_t at) { return static_cast<uint8_t>(s[at]) | (static_cast<uint8_t>(s[at + 1]) << 8); }
uint32_t get32(const std::string& s, uint64_t at) { return get16(s, at) | (get16(s, at + 2) << 16); }

void print(const Document& d);
// "0-5:B 5-9:" - the runs of a paragraph with the letters of what is set (Bold, Italic, Underline, Strike, s<size>, f<family>, c<colour>).
std::string runs_of(const Paragraph& paragraph) {
  std::string out;
  uint32_t start = 0;
  for (const Run& run : paragraph.runs()) {
    if (!out.empty()) out += ' ';
    out += std::to_string(start) + "-" + std::to_string(run.end) + ":";
    if (run.style.bold()) out += 'B';
    if (run.style.italic()) out += 'I';
    if (run.style.underline()) out += 'U';
    if (run.style.strike()) out += 'S';
    if (run.style.size != TextStyle::kDefaultSize) out += "s" + std::to_string(run.style.size);
    if (run.style.family != FontFamily::Sans) out += "f" + std::to_string(static_cast<int>(run.style.family));
    if (run.style.color != 0xFF000000u) {
      char hex[16];
      snprintf(hex, sizeof(hex), "c%06X", run.style.color & 0xFFFFFF);
      out += hex;
    }
    start = run.end;
  }
  return out;
}

// "L720 F-360 A1 S150 P240 B N*" - a paragraph's style: Left indent, First indent, Alignment, line Spacing, sPace after, page Break, list.
std::string style_of(const Paragraph& paragraph) {
  const ParagraphStyle& s = paragraph.style();
  std::string out;
  if (s.left_indent) out += "L" + std::to_string(s.left_indent) + " ";
  if (s.first_indent) out += "F" + std::to_string(s.first_indent) + " ";
  if (s.alignment != Alignment::Left) out += "A" + std::to_string(static_cast<int>(s.alignment)) + " ";
  if (s.line_spacing != 100) out += "S" + std::to_string(s.line_spacing) + " ";
  if (s.space_after) out += "P" + std::to_string(s.space_after) + " ";
  if (s.page_break_before) out += "B ";
  if (s.list == ListKind::Bullet) out += "*";
  if (s.list == ListKind::Number) out += "#";
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

bool same_documents(const Document& a, const Document& b) {
  if (a.paragraph_count() != b.paragraph_count()) return false;
  for (uint32_t p = 0; p < a.paragraph_count(); ++p) {
    const Paragraph &x = a.paragraph(p), &y = b.paragraph(p);
    if (!x.text().equals(y.text()) || !(x.style() == y.style()) || x.runs().size() != y.runs().size()) {
      printf("  paragraph %u differs: [%s] %s / [%s] %s\n", p, str(x.text()).c_str(), style_of(x).c_str(), str(y.text()).c_str(), style_of(y).c_str());
      return false;
    }
    for (uint64_t r = 0; r < x.runs().size(); ++r) {
      if (x.runs()[r].end != y.runs()[r].end || !(x.runs()[r].style == y.runs()[r].style)) {
        printf("  paragraph %u runs differ: %s / %s\n", p, runs_of(x).c_str(), runs_of(y).c_str());
        return false;
      }
    }
  }
  return true;
}

// What must hold of every document a read gives.
void check_document(const Document& document) {
  CHECK(document.paragraph_count() >= 1);
  for (uint32_t p = 0; p < document.paragraph_count(); ++p) {
    const Paragraph& paragraph = document.paragraph(p);
    const ParagraphStyle& style = paragraph.style();
    CHECK(style.left_indent <= ParagraphStyle::kMaxIndent && style.line_spacing >= ParagraphStyle::kMinLineSpacing &&
          style.line_spacing <= ParagraphStyle::kMaxLineSpacing && style.space_after <= ParagraphStyle::kMaxSpace);
    for (const Run& run : paragraph.runs())
      CHECK(run.style.size >= TextStyle::kMinSize && run.style.size <= TextStyle::kMaxSize && run.style.family < FontFamily::Count && (run.style.color >> 24) == 0xFF);
  }
}

// --- the compound file writer ---------------------------------------------------------------------------------------------------------

std::vector<uint16_t> units_of(const std::string& name) {
  std::vector<uint16_t> out;
  for (char c : name) out.push_back(static_cast<uint8_t>(c));
  return out;
}

std::string pattern(uint64_t size, uint32_t seed) {
  std::string out(size, '\0');
  uint32_t x = seed * 2654435761u + 1;
  for (char& c : out) {
    x = x * 1103515245u + 12345u;
    c = static_cast<char>(x >> 16);
  }
  return out;
}

// The directory of a compound file written with 512-byte sectors: its entries' names (as text), colours and links.
struct DirEntry {
  std::u16string name;
  uint8_t type, color;
  uint32_t left, right, child;
};

std::vector<DirEntry> directory_of(const std::string& file) {
  std::vector<DirEntry> out;
  uint32_t sector = get32(file, 48);
  std::vector<uint32_t> fat;
  for (uint32_t i = 0; i < 109 && i < get32(file, 44); ++i) {
    const uint32_t s = get32(file, 76 + 4 * i);
    for (uint32_t k = 0; k < 128; ++k) fat.push_back(get32(file, (uint64_t{s} + 1) * 512 + 4 * k));
  }
  for (uint32_t guard = 0; sector < 0xFFFFFFFA && guard < 1000; ++guard) {
    for (uint32_t e = 0; e < 4; ++e) {
      const uint64_t at = (uint64_t{sector} + 1) * 512 + 128 * e;
      DirEntry entry;
      const uint32_t length = get16(file, at + 64);
      for (uint32_t i = 0; i + 1 < length / 2; ++i) entry.name += static_cast<char16_t>(get16(file, at + 2 * i));
      entry.type = static_cast<uint8_t>(file[at + 66]);
      entry.color = static_cast<uint8_t>(file[at + 67]);
      entry.left = get32(file, at + 68);
      entry.right = get32(file, at + 72);
      entry.child = get32(file, at + 76);
      out.push_back(entry);
    }
    sector = sector < fat.size() ? fat[sector] : 0xFFFFFFFE;
  }
  return out;
}

int compare_names(const std::u16string& a, const std::u16string& b) {
  if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
  for (size_t i = 0; i < a.size(); ++i) {
    const uint16_t x = a[i] >= 'a' && a[i] <= 'z' ? a[i] - 32 : a[i], y = b[i] >= 'a' && b[i] <= 'z' ? b[i] - 32 : b[i];
    if (x != y) return x < y ? -1 : 1;
  }
  return 0;
}

// Walks the tree under `node`: the names in order, the black height (-1 if the red-black rules are broken).
int walk_tree(const std::vector<DirEntry>& entries, uint32_t node, bool parent_red, std::vector<std::u16string>* order) {
  if (node == 0xFFFFFFFF) return 0;
  if (node >= entries.size()) return -1;
  const DirEntry& entry = entries[node];
  const bool red = entry.color == 0;
  if (red && parent_red) return -1;
  const int left = walk_tree(entries, entry.left, red, order);
  order->push_back(entry.name);
  const int right = walk_tree(entries, entry.right, red, order);
  if (left < 0 || right < 0 || left != right) return -1;
  return left + (red ? 0 : 1);
}

void check_tree(const std::string& file, size_t streams) {
  const std::vector<DirEntry> entries = directory_of(file);
  CHECK(!entries.empty() && entries[0].type == 5 && entries[0].color == 1);
  if (entries.empty()) return;
  std::vector<std::u16string> order;
  const uint32_t root = entries[0].child;
  CHECK(root == 0xFFFFFFFF || entries[root].color == 1);   // (the root of the tree is black)
  CHECK(walk_tree(entries, root, false, &order) >= 0);
  CHECK(order.size() == streams);
  for (size_t i = 1; i < order.size(); ++i) CHECK(compare_names(order[i - 1], order[i]) < 0);
  for (size_t i = 1 + streams; i < entries.size(); ++i) CHECK(entries[i].type == 0 && entries[i].left == 0xFFFFFFFF && entries[i].child == 0xFFFFFFFF);
}

void test_compound_writer(TestAllocator& a) {
  using media::CompoundWriteStatus;
  // Streams of every kind of size: empty, in the mini stream (up to the cutoff), and in sectors of their own.
  const std::vector<std::pair<std::string, uint64_t>> streams = {{"WordDocument", 9000}, {"1Table", 4095}, {"\x01" "CompObj", 114}, {"Data", 4096},
                                                                 {"empty", 0},           {"b", 1},          {"a", 64},                 {"ZZ", 65},
                                                                 {"\x05SummaryInformation", 513}, {"x123456789012345678901234567890", 3000}};
  for (int pass = 0; pass < 2; ++pass) {
    std::string files[2];
    for (int copy = 0; copy < 2; ++copy) {
      media::CompoundFileWriter writer(a);
      for (size_t i = 0; i < streams.size(); ++i) {
        const std::string data = pattern(streams[i].second, static_cast<uint32_t>(i));
        CHECK(writer.add_stream(StringView(streams[i].first.data(), streams[i].first.size()), view_of(data)) == CompoundWriteStatus::Ok);
      }
      ByteBuffer out(a);
      CHECK(writer.finish(&out) == CompoundWriteStatus::Ok);
      files[copy] = str(out.view());
    }
    CHECK(files[0] == files[1]);   // (the same streams give the same bytes)
    const std::string& file = files[0];
    CHECK(file.size() % 512 == 0);
    check_tree(file, streams.size());
    media::MemoryZipSource source(view_of(file));
    media::CompoundFile reader(a, source);
    CHECK(reader.open());
    CHECK(reader.entries().size() == streams.size());
    for (size_t i = 0; i < streams.size(); ++i) {
      const std::vector<uint16_t> name = units_of(streams[i].first);
      const media::CompoundEntry* entry = reader.find(ArrayView<const uint16_t>(name.data(), name.size()));
      CHECK(entry && entry->size == streams[i].second);
      if (!entry) continue;
      ByteBuffer data(a);
      CHECK(reader.read_stream(*entry, 1u << 20, &data) && str(data.view()) == pattern(streams[i].second, static_cast<uint32_t>(i)));
    }
  }

  // Names: the specification's comparison (case does not matter) finds duplicates; bad names are refused.
  {
    media::CompoundFileWriter writer(a);
    CHECK(writer.add_stream("Name", ConstByteView()) == CompoundWriteStatus::Ok);
    CHECK(writer.add_stream("nAME", ConstByteView()) == CompoundWriteStatus::Duplicate);
    CHECK(writer.add_stream("Name", ConstByteView()) == CompoundWriteStatus::Duplicate);
    CHECK(writer.add_stream("", ConstByteView()) == CompoundWriteStatus::BadName);
    CHECK(writer.add_stream("a/b", ConstByteView()) == CompoundWriteStatus::BadName);
    CHECK(writer.add_stream("a!b", ConstByteView()) == CompoundWriteStatus::BadName);
    CHECK(writer.add_stream("12345678901234567890123456789012", ConstByteView()) == CompoundWriteStatus::BadName);   // (32 units)
    CHECK(writer.add_stream("\xC3", ConstByteView()) == CompoundWriteStatus::BadName);
    CHECK(writer.add_stream("\xC3\xA9t\xC3\xA9", ConstByteView()) == CompoundWriteStatus::Ok);
    CHECK(writer.add_stream("\xC3\x89T\xC3\x89", ConstByteView()) == CompoundWriteStatus::Duplicate);   // ("ÉTÉ" is "été" upper-cased)
    CHECK(writer.add_stream("\xF0\x9F\x98\x80", ConstByteView()) == CompoundWriteStatus::Ok);           // (an astral character: two units)
    ByteBuffer out(a);
    CHECK(writer.finish(&out) == CompoundWriteStatus::Ok);
    check_tree(str(out.view()), 3);
  }
  // No streams at all.
  {
    media::CompoundFileWriter writer(a);
    ByteBuffer out(a);
    CHECK(writer.finish(&out) == CompoundWriteStatus::Ok && out.size() == 3 * 512);
    media::MemoryZipSource source(out.view());
    media::CompoundFile reader(a, source);
    CHECK(reader.open() && reader.entries().empty());
  }
  // Many streams: a directory of many sectors, trees of every size.
  for (uint32_t count : {1u, 2u, 3u, 4u, 5u, 7u, 8u, 9u, 15u, 16u, 17u, 31u, 100u, 300u}) {
    media::CompoundFileWriter writer(a);
    for (uint32_t i = 0; i < count; ++i) {
      const std::string name = "s" + std::to_string((i * 7919u) % 1000u) + "_" + std::to_string(i);
      CHECK(writer.add_stream(StringView(name.data(), name.size()), view_of(std::string(i % 5, 'x'))) == CompoundWriteStatus::Ok);
    }
    ByteBuffer out(a);
    CHECK(writer.finish(&out) == CompoundWriteStatus::Ok);
    check_tree(str(out.view()), count);
    media::MemoryZipSource source(out.view());
    media::CompoundFile reader(a, source);
    CHECK(reader.open() && reader.entries().size() == count);
  }
  // A file whose allocation table needs more than the header's 109 sectors: DIFAT sectors.
  {
    const std::string big = pattern(8u << 20, 99);
    media::CompoundFileWriter writer(a);
    CHECK(writer.add_stream("big", view_of(big)) == CompoundWriteStatus::Ok && writer.add_stream("small", view_of(std::string("tiny"))) == CompoundWriteStatus::Ok);
    ByteBuffer out(a);
    CHECK(writer.finish(&out) == CompoundWriteStatus::Ok);
    const std::string file = str(out.view());
    CHECK(get32(file, 44) > 109 && get32(file, 72) >= 1 && get32(file, 68) != 0xFFFFFFFE);
    media::MemoryZipSource source(out.view());
    media::CompoundFile reader(a, source);
    CHECK(reader.open());
    const std::vector<uint16_t> name = units_of("big");
    const media::CompoundEntry* entry = reader.find(ArrayView<const uint16_t>(name.data(), name.size()));
    ByteBuffer data(a);
    CHECK(entry && reader.read_stream(*entry, 16u << 20, &data) && str(data.view()) == big);
  }
  // Running out of memory: a clean failure, nothing leaked.
  for (int64_t n = 0; n < 40; ++n) {
    const int64_t live = a.live;
    {
      media::CompoundFileWriter writer(a);
      a.left = n;
      CompoundWriteStatus status = writer.add_stream("one", view_of(std::string(5000, 'a')));
      if (status == CompoundWriteStatus::Ok) status = writer.add_stream("two", view_of(std::string(10, 'b')));
      ByteBuffer out(a);
      if (status == CompoundWriteStatus::Ok) status = writer.finish(&out);
      a.left = -1;
      CHECK(status == CompoundWriteStatus::Ok || (status == CompoundWriteStatus::OutOfMemory && out.size() == 0));
    }
    CHECK(a.live == live);
  }
}

// --- the sample document --------------------------------------------------------------------------------------------------------------

TextStyle style(FontFamily family, uint16_t size, uint8_t flags, uint32_t color = 0xFF000000) {
  TextStyle s;
  s.family = family;
  s.size = size;
  s.flags = flags;
  s.color = color;
  return s;
}

ParagraphStyle paragraph(Alignment alignment = Alignment::Left, uint16_t left = 0, int16_t first = 0, uint16_t spacing = 100, uint16_t after = 0,
                         ListKind list = ListKind::None, bool page_break = false) {
  ParagraphStyle s;
  s.alignment = alignment;
  s.left_indent = left;
  s.first_indent = first;
  s.line_spacing = spacing;
  s.space_after = after;
  s.list = list;
  s.page_break_before = page_break;
  return s;
}

// Every property the model holds: fonts, sizes, the four flags, colours, alignments, indents, spacing, a page break, line breaks, tabs,
// non-ASCII and astral characters, bullets and numbers at two levels, and empty paragraphs.
void build_sample(Document* d) {
  CHECK(d->reset() == Status::Ok);
  struct Piece {
    const char* text;
    TextStyle style;
  };
  struct Para {
    std::vector<Piece> pieces;
    ParagraphStyle style;
  };
  const TextStyle plain = style(FontFamily::Sans, 22, 0);
  const std::vector<Para> paragraphs = {
      {{{"Title of the document", style(FontFamily::Serif, 48, TextStyle::kBold, 0xFF1F3864)}}, paragraph(Alignment::Center, 0, 0, 100, 240)},
      {{{"Plain, ", plain}, {"bold, ", style(FontFamily::Sans, 22, TextStyle::kBold)}, {"italic, ", style(FontFamily::Sans, 22, TextStyle::kItalic)},
        {"underlined, ", style(FontFamily::Sans, 22, TextStyle::kUnderline)}, {"struck", style(FontFamily::Sans, 22, TextStyle::kStrike)},
        {" and all four.", style(FontFamily::Sans, 22, TextStyle::kBold | TextStyle::kItalic | TextStyle::kUnderline | TextStyle::kStrike)}},
       paragraph(Alignment::Justify, 0, 360, 150, 120)},
      {{{"Serif 12 pt red ", style(FontFamily::Serif, 24, 0, 0xFFFF0000)}, {"mono 9 pt green", style(FontFamily::Mono, 18, 0, 0xFF00A000)},
        {" tiny", style(FontFamily::Sans, 12, 0)}, {" huge", style(FontFamily::Sans, 192, 0, 0xFF0000FF)}},
       paragraph(Alignment::Right, 1440, -720, 200)},
      {{{"Tabs\tand a line\xE2\x80\xA8" "break, caf\xC3\xA9 \xE2\x82\xAC \xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80 \xF0\x9D\x84\x9E", plain}}, paragraph(Alignment::Left, 0, 0, 50)},
      {{{"First bullet", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Bullet)},
      {{{"Nested bullet", plain}}, paragraph(Alignment::Left, 720, 0, 100, 0, ListKind::Bullet)},
      {{{"One", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Number)},
      {{{"Two", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Number)},
      {{{"Two point one", plain}}, paragraph(Alignment::Left, 720, 0, 100, 0, ListKind::Number)},
      {{{"Two point two", plain}}, paragraph(Alignment::Left, 720, 0, 100, 0, ListKind::Number)},
      {{{"Three (restarts, as the layout numbers it)", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Number)},
      {{}, paragraph()},
      {{{"On a new page", style(FontFamily::Mono, 28, TextStyle::kItalic, 0xFF808080)}}, paragraph(Alignment::Left, 0, 0, 400, 1440, ListKind::None, true)},
      {{{"Another numbered list", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Number)},
      {{{"Indented deep", plain}}, paragraph(Alignment::Left, 8640, -360)},
      {{}, paragraph(Alignment::Center)},
  };
  bool first = true;
  for (const Para& para : paragraphs) {
    if (!first) CHECK(d->append_paragraph(plain, ParagraphStyle()) == Status::Ok);
    first = false;
    for (const Piece& piece : para.pieces) CHECK(d->append_text(piece.text, piece.style) == Status::Ok);
    d->set_last_paragraph_style(para.style);
  }
  d->set_last_empty_style(style(FontFamily::Serif, 30, TextStyle::kUnderline, 0xFF123456));
}

std::string write(const Document& d, bool is_template = false) {
  ByteBuffer out(d.allocator());
  CHECK(write_doc(d, is_template, &out) == Status::Ok);
  return str(out.view());
}

void test_round_trip(TestAllocator& a) {
  Document d(a);
  build_sample(&d);
  const std::string file = write(d);
  CHECK(looks_like_doc(view_of(file)));
  CHECK(write(d) == file);   // (deterministic)
  Document back(a);
  CHECK(read_doc(view_of(file), &back) == Status::Ok);
  check_document(back);
  CHECK(same_documents(d, back));
  CHECK(write(back) == file);
  CHECK(back.paragraph(4).style().list == ListKind::Bullet && back.paragraph(5).style().left_indent == 720 && back.paragraph(8).style().list == ListKind::Number);

  // The FIB: Word 97's, the table stream 1Table, a template only when asked.
  media::MemoryZipSource source(view_of(file));
  media::CompoundFile compound(a, source);
  CHECK(compound.open());
  const std::vector<uint16_t> name = units_of("WordDocument");
  const media::CompoundEntry* entry = compound.find(ArrayView<const uint16_t>(name.data(), name.size()));
  ByteBuffer word(a);
  CHECK(entry && compound.read_stream(*entry, 1u << 24, &word));
  const std::string fib = str(word.view());
  CHECK(get16(fib, 0) == 0xA5EC && get16(fib, 2) == 0xC1 && (get16(fib, 10) & 0x1301) == 0x1200 && get16(fib, 32) == 14 && get16(fib, 62) == 22 &&
        get16(fib, 152) == 93 && get16(fib, 898) == 0 && get32(fib, 64) == fib.size());
  CHECK(get32(fib, 154 + 8 * 31 + 4) == 500);   // lcbDop: Dop97
  const std::vector<uint16_t> comp_obj = units_of("\x01" "CompObj"), table = units_of("1Table");
  CHECK(compound.find(ArrayView<const uint16_t>(comp_obj.data(), comp_obj.size())) && compound.find(ArrayView<const uint16_t>(table.data(), table.size())));
  const std::string dot = write(d, true);
  CHECK(dot != file && dot.size() == file.size());
  Document from_dot(a);
  CHECK(read_doc(view_of(dot), &from_dot) == Status::Ok && same_documents(d, from_dot));

  // An empty document, and one whose text needs several formatting pages.
  Document empty(a);
  CHECK(empty.reset() == Status::Ok);
  Document empty_back(a);
  CHECK(read_doc(view_of(write(empty)), &empty_back) == Status::Ok && same_documents(empty, empty_back));
  Document many(a);
  CHECK(many.reset() == Status::Ok);
  for (uint32_t i = 0; i < 600; ++i) {
    if (i) CHECK(many.append_paragraph(TextStyle(), ParagraphStyle()) == Status::Ok);
    for (uint32_t k = 0; k < 4; ++k) CHECK(many.append_text("word ", style(static_cast<FontFamily>((i + k) % 3), static_cast<uint16_t>(12 + (i * 4 + k) % 100), static_cast<uint8_t>(k), 0xFF000000u | (i * 977u))) == Status::Ok);
    many.set_last_paragraph_style(paragraph(static_cast<Alignment>(i % 4), static_cast<uint16_t>((i % 9) * 720), 0, static_cast<uint16_t>(50 + i % 350),
                                            static_cast<uint16_t>(i % 1441), static_cast<ListKind>(i % 3), i % 50 == 0));
  }
  const std::string many_file = write(many);
  Document many_back(a);
  CHECK(read_doc(view_of(many_file), &many_back) == Status::Ok && same_documents(many, many_back) && write(many_back) == many_file);
}

// --- files built byte by byte ---------------------------------------------------------------------------------------------------------

std::string sprm8(uint16_t sprm, uint8_t v) {
  std::string s;
  put16(s, sprm);
  s += static_cast<char>(v);
  return s;
}
std::string sprm16(uint16_t sprm, uint32_t v) {
  std::string s;
  put16(s, sprm);
  put16(s, v);
  return s;
}
std::string sprm32(uint16_t sprm, uint32_t v) {
  std::string s;
  put16(s, sprm);
  put32(s, v);
  return s;
}
std::string istd(uint32_t v) {
  std::string s;
  put16(s, v);
  return s;
}

struct PieceSpec {
  std::u16string text;
  bool compressed;
};
struct PropSpec {
  uint32_t cp_start, cp_end;
  std::string grpprl;   // a PAPX's begins with its istd
};
struct StyleSpec {
  uint32_t istd, sti, stk, base;
  std::string papx, chpx;   // grpprls (the papx without its istd)
};

// A Word 97 file put together from its parts: pieces of text (placed in WordDocument in reverse order if asked), CHPX and PAPX runs by
// character positions (each in a page of its own), styles, fonts, raw list tables, a Data stream.
struct DocBuilder {
  std::vector<PieceSpec> pieces;
  bool reversed = false;
  std::vector<PropSpec> chpx, papx;
  std::vector<StyleSpec> styles;
  std::vector<std::string> fonts = {"Times New Roman", "Arial", "Courier New"};
  std::string lists, list_levels, overrides, data;
  uint16_t nfib = 0xC1, flags = 0x1200;
  bool with_clx = true;

  std::string build(TestAllocator& a) const {
    std::string word(0x800, '\0');
    struct Placed {
      uint32_t cp_start, cp_end, position;
      bool compressed;
    };
    std::vector<Placed> placed(pieces.size());
    uint32_t cp = 0;
    for (size_t i = 0; i < pieces.size(); ++i) {
      placed[i].cp_start = cp;
      cp += static_cast<uint32_t>(pieces[i].text.size());
      placed[i].cp_end = cp;
      placed[i].compressed = pieces[i].compressed;
    }
    const uint32_t ccp = cp;
    for (size_t k = 0; k < pieces.size(); ++k) {
      const size_t i = reversed ? pieces.size() - 1 - k : k;
      placed[i].position = static_cast<uint32_t>(word.size());
      for (char16_t c : pieces[i].text) {
        if (pieces[i].compressed) word += static_cast<char>(c);
        else put16(word, c);
      }
    }
    const uint32_t text_end = static_cast<uint32_t>(word.size());
    auto fc_of = [&](const Placed& p, uint32_t at) { return p.position + (at - p.cp_start) * (p.compressed ? 1 : 2); };
    std::string table;
    auto bins = [&](const std::vector<PropSpec>& runs, bool paragraphs) {
      std::vector<std::pair<uint32_t, uint32_t>> pages;   // first fc, pn
      for (const PropSpec& run : runs) {
        for (const Placed& p : placed) {
          const uint32_t from = run.cp_start > p.cp_start ? run.cp_start : p.cp_start, to = run.cp_end < p.cp_end ? run.cp_end : p.cp_end;
          if (from >= to) continue;
          while (word.size() % 512) word += '\0';
          std::string page(512, '\0');
          set32(page, 0, fc_of(p, from));
          set32(page, 4, fc_of(p, to - 1) + (p.compressed ? 1 : 2));
          std::string stored;
          if (!paragraphs) {
            stored += static_cast<char>(run.grpprl.size());
          } else if (run.grpprl.size() & 1) {
            stored += static_cast<char>((run.grpprl.size() + 1) / 2);
          } else {
            stored += '\0';
            stored += static_cast<char>(run.grpprl.size() / 2);
          }
          stored += run.grpprl;
          page.replace(256, stored.size(), stored);
          page[8] = static_cast<char>(128);
          page[511] = 1;
          pages.push_back({fc_of(p, from), static_cast<uint32_t>(word.size() / 512)});
          word += page;
        }
      }
      std::string plc;
      for (auto& page : pages) put32(plc, page.first);
      put32(plc, text_end);
      for (auto& page : pages) put32(plc, page.second);
      return plc;
    };
    const std::string chpx_plc = bins(chpx, false), papx_plc = bins(papx, true);

    uint32_t pairs[93][2] = {};
    auto add = [&](uint32_t index, const std::string& part) {
      pairs[index][0] = static_cast<uint32_t>(table.size());
      pairs[index][1] = static_cast<uint32_t>(part.size());
      table += part;
    };
    // The style sheet: an STSHI of 18 bytes (the default font is font 0), then the STDs.
    std::string stsh;
    uint32_t count = 0;
    for (const StyleSpec& s : styles) count = s.istd + 1 > count ? s.istd + 1 : count;
    put16(stsh, 18);
    put16(stsh, count);
    put16(stsh, 10);
    put16(stsh, 1);
    put16(stsh, 0x9B);
    put16(stsh, 15);
    put16(stsh, 0);
    put16(stsh, 0);
    put16(stsh, 0);
    put16(stsh, 0);
    for (uint32_t i = 0; i < count; ++i) {
      const StyleSpec* spec = nullptr;
      for (const StyleSpec& s : styles)
        if (s.istd == i) spec = &s;
      if (!spec) {
        put16(stsh, 0);
        continue;
      }
      std::string std;
      std::vector<std::string> upx;
      if (spec->stk == 1) upx = {istd(i) + spec->papx, spec->chpx};
      else if (spec->stk == 2) upx = {spec->chpx};
      put16(std, spec->sti);
      put16(std, spec->stk | (spec->base << 4));
      put16(std, static_cast<uint32_t>(upx.size()) | (i << 4));
      put16(std, 0);
      put16(std, 0);
      put16(std, 1);   // the name: "S"
      put16(std, 'S');
      put16(std, 0);
      for (const std::string& u : upx) {
        put16(std, static_cast<uint32_t>(u.size()));
        std += u;
        if (u.size() & 1) std += '\0';
      }
      put16(stsh, static_cast<uint32_t>(std.size()));
      stsh += std;
    }
    add(1, stsh);
    pairs[0][0] = pairs[1][0];
    pairs[0][1] = pairs[1][1];
    std::string ffn;
    put16(ffn, static_cast<uint32_t>(fonts.size()));
    put16(ffn, 0);
    for (const std::string& name : fonts) {
      ffn += static_cast<char>(39 + 2 * (name.size() + 1));
      ffn += std::string(1, '\x26') + std::string(38, '\0');
      for (char c : name) put16(ffn, static_cast<uint8_t>(c));
      put16(ffn, 0);
    }
    add(15, ffn);
    add(12, chpx_plc);
    add(13, papx_plc);
    if (with_clx) {
      std::string clx;
      clx += '\x01';   // a Prc first, which the reader passes over
      put16(clx, 3);
      clx += sprm8(0x0835, 1);
      clx += '\x02';
      put32(clx, static_cast<uint32_t>(4 * (placed.size() + 1) + 8 * placed.size()));
      for (const Placed& p : placed) put32(clx, p.cp_start);
      put32(clx, ccp);
      for (const Placed& p : placed) {
        put16(clx, 0);
        put32(clx, p.compressed ? (p.position * 2) | 0x40000000u : p.position);
        put16(clx, 0);
      }
      add(33, clx);
    }
    if (!lists.empty()) {
      add(73, lists);
      table += list_levels;
    }
    if (!overrides.empty()) add(74, overrides);

    std::string fib;
    put16(fib, 0xA5EC);
    put16(fib, nfib);
    put16(fib, 0);
    put16(fib, 0x0409);
    put16(fib, 0);
    put16(fib, flags);
    put16(fib, 0xBF);
    put32(fib, 0);
    fib += std::string(6, '\0');
    put32(fib, 0x800);
    put32(fib, text_end);
    put16(fib, 14);
    fib += std::string(28, '\0');
    put16(fib, 22);
    put32(fib, static_cast<uint32_t>(word.size()));
    put32(fib, 0);
    put32(fib, 0);
    put32(fib, ccp);
    fib += std::string(18 * 4, '\0');
    put16(fib, 93);
    for (auto& pair : pairs) {
      put32(fib, pair[0]);
      put32(fib, pair[1]);
    }
    put16(fib, 0);
    word.replace(0, fib.size(), fib);

    media::CompoundFileWriter writer(a);
    CHECK(writer.add_stream("WordDocument", view_of(word)) == media::CompoundWriteStatus::Ok);
    CHECK(writer.add_stream((flags & 0x200) ? "1Table" : "0Table", view_of(table)) == media::CompoundWriteStatus::Ok);
    if (!data.empty()) CHECK(writer.add_stream("Data", view_of(data)) == media::CompoundWriteStatus::Ok);
    ByteBuffer out(a);
    CHECK(writer.finish(&out) == media::CompoundWriteStatus::Ok);
    return str(out.view());
  }
};

std::string paragraphs_of(const Document& d) {
  std::string out;
  for (uint32_t p = 0; p < d.paragraph_count(); ++p) {
    if (p) out += "|";
    out += str(d.paragraph(p).text());
  }
  return out;
}

// An LVL: start at 1, the format, the paragraph grpprl, no character grpprl, a one-character text.
std::string level(uint8_t nfc, const std::string& papx) {
  std::string s;
  put32(s, 1);
  s += static_cast<char>(nfc);
  s += std::string(1 + 9 + 1 + 4 + 4, '\0');
  s += '\0';                                  // cbGrpprlChpx
  s += static_cast<char>(papx.size());        // cbGrpprlPapx
  s += std::string(2, '\0');
  s += papx;
  put16(s, 1);
  put16(s, nfc == 23 ? 0x2022 : 0);
  return s;
}

std::string lstf(uint32_t lsid, bool simple) {
  std::string s;
  put32(s, lsid);
  put32(s, 0);
  for (int i = 0; i < 9; ++i) put16(s, 0x0FFF);
  s += simple ? '\x01' : '\0';
  s += '\0';
  return s;
}

void test_built(TestAllocator& a) {
  Document d(a);

  // Pieces: compressed (cp1252) and Unicode, stored out of order, with a surrogate pair; a Prc before the piece table.
  {
    DocBuilder b;
    b.pieces = {{u"Hello \x93quoted\x94 ", true}, {u"wörld € \U0001F600\r", false}, {u"Second\x0Bline\tend\r", true}};
    b.reversed = true;
    b.chpx = {{0, 7, sprm8(0x0835, 1)}, {20, 26, sprm8(0x0836, 1) + sprm16(0x4A43, 40) + sprm16(0x4A4F, 0)}};
    Document out(a);
    CHECK(read_doc(view_of(b.build(a)), &out) == Status::Ok);
    check_document(out);
    CHECK(paragraphs_of(out) == "Hello \xE2\x80\x9Cquoted\xE2\x80\x9D w\xC3\xB6rld \xE2\x82\xAC \xF0\x9F\x98\x80|Second\xE2\x80\xA8line\tend");
    CHECK(runs_of(out.paragraph(0)) == "0-9:Bs20f1 9-25:s20f1 25-34:Is40f1");
  }
  // Fields keep their results (nested ones in instructions are dropped with them); hidden text, pictures and drawn objects are passed over;
  // a symbol is its character; the special hyphens and spaces; a page break in the middle of a paragraph starts the next on a new page.
  {
    DocBuilder b;
    b.pieces = {{u"A\x13 HYPERLINK \"x\" \x14link\x15 B\x13 PAGE \x13nested\x15\x14 1\x15!\r"
                 u"vis hid\x01\x08(non\x1E" u"break\x1Fsoft\x0Cnext page\r", false}};
    const uint32_t second = static_cast<uint32_t>(b.pieces[0].text.find(u'\r')) + 1;
    b.chpx = {{second + 4, second + 7, sprm8(0x083C, 1)},
              {second + 7, second + 9, sprm8(0x0855, 1)},
              {second + 9, second + 10, sprm8(0x0855, 1) + sprm32(0x6A09, 0x03A90002)}};
    Document out(a);
    CHECK(read_doc(view_of(b.build(a)), &out) == Status::Ok);
    CHECK(paragraphs_of(out) == "Alink B 1!|vis\xC2\xA0\xCE\xA9non\xE2\x80\x91" "break\xC2\xAD" "soft|next page");
    CHECK(out.paragraph_count() == 3 && !out.paragraph(1).style().page_break_before && out.paragraph(2).style().page_break_before);
  }
  // Tables: each cell's mark ends a paragraph; the row's end mark (sprmPFTtp) has nothing of its own. A PAPX whose sprms have operands of
  // the variable kinds (sprmTDefTable, sprmPChgTabs in both forms) is read past them.
  {
    DocBuilder b;
    b.pieces = {{u"cell1\x07" u"cell2\x07\x07" u"after\r", false}};
    std::string def_table;
    put16(def_table, 0xD608);
    put16(def_table, 5);
    def_table += std::string(4, '\x07');
    std::string tabs;
    put16(tabs, 0xC615);
    tabs += '\xFF';
    tabs += '\x01';
    put16(tabs, 100);
    put16(tabs, 10);
    tabs += '\x01';
    put16(tabs, 200);
    tabs += '\x00';
    std::string tabs_short;
    put16(tabs_short, 0xC615);
    tabs_short += '\x02';
    tabs_short += std::string(2, '\0');
    b.papx = {{0, 6, istd(0) + sprm8(0x2416, 1) + def_table + tabs + sprm8(0x2403, 1)},
              {6, 12, istd(0) + sprm8(0x2416, 1) + tabs_short + sprm8(0x2403, 2)},
              {12, 13, istd(0) + sprm8(0x2416, 1) + sprm8(0x2417, 1) + def_table},
              {13, 19, istd(0)}};
    Document out(a);
    CHECK(read_doc(view_of(b.build(a)), &out) == Status::Ok);
    CHECK(paragraphs_of(out) == "cell1|cell2|after");
    CHECK(out.paragraph(0).style().alignment == Alignment::Center && out.paragraph(1).style().alignment == Alignment::Right);
  }
  // Styles: a chain of paragraph styles (istdBase), toggles relative to the style (0x80 and 0x81), a character style, sprmCPlain, the 16
  // colours by index and COLORREFs ("auto" is black), double strikethrough, underline kinds, fonts by index.
  {
    DocBuilder b;
    b.pieces = {{u"abcdefghijklmn\r", false}};
    b.styles = {{0, 0, 1, 0x0FFF, sprm16(0x6412, 0) /* (a broken LSPD: exact 0) */, sprm16(0x4A43, 24) + sprm16(0x4A4F, 1)},
                {1, 1, 1, 0, sprm8(0x2403, 1) + sprm16(0xA414, 100), sprm8(0x0836, 1)},
                {5, 4094, 1, 1, sprm16(0x840F, 1000), sprm16(0x4A43, 40) + sprm8(0x0835, 1)},
                {10, 65, 2, 0x0FFF, "", ""},
                {15, 4094, 2, 0x0FFF, "", sprm8(0x083A, 1) + sprm8(0x0837, 1)},
                {16, 4094, 2, 15, "", sprm8(0x2A42, 2)}};
    b.papx = {{0, 15, istd(5) + sprm32(0x6412, 360 | (1u << 16))}};
    b.chpx = {{1, 2, sprm8(0x0836, 0x81)},                                  // italic off (the style's is on)
              {2, 3, sprm8(0x0835, 0x81) + sprm8(0x0836, 0x80)},            // bold off, italic as the style
              {3, 4, sprm8(0x2A42, 6)},                                     // red by index
              {4, 5, sprm32(0x6870, 0x00563412)},                           // COLORREF 12 34 56
              {5, 6, sprm32(0x6870, 0xFF000000) + sprm8(0x2A3E, 3)},        // auto, double underline
              {6, 7, sprm16(0x4A30, 15)},                                   // character style: strike
              {7, 8, sprm16(0x4A30, 16) + sprm8(0x0837, 0x81)},             // its child (blue): strike toggled off
              {8, 9, sprm8(0x2A33, 0)},                                     // plain: the paragraph style's
              {9, 10, sprm8(0x2A53, 1) + sprm16(0x4A4F, 2)},                // double strike, Courier New
              {10, 11, sprm16(0x4A4F, 7)},                                  // a font the table does not have
              {11, 12, sprm16(0x4A43, 1000)},                               // too large a size
              {12, 13, sprm8(0x2A42, 200)}};                                // no such colour
    Document out(a);
    CHECK(read_doc(view_of(b.build(a)), &out) == Status::Ok);
    CHECK(paragraphs_of(out) == "abcdefghijklmn");
    CHECK(runs_of(out.paragraph(0)) ==
          "0-1:BIs40 1-2:Bs40 2-3:Is40 3-4:BIs40cFF0000 4-5:BIs40c123456 5-6:BIUs40 6-7:BISs40 7-8:BIs40c0000FF 8-9:BIs40 9-10:BISs40f2 "
          "10-11:BIs40 11-12:BIs192 12-14:BIs40");
    const ParagraphStyle& s = out.paragraph(0).style();
    CHECK(s.alignment == Alignment::Center && s.space_after == 100 && s.left_indent == 1000 && s.line_spacing == 150);
  }
  // Lists: a simple bulleted list, a numbered one of nine levels whose levels bring their indents, an override whose level is a bullet,
  // a level that shows nothing, an ilfo that names no override.
  {
    DocBuilder b;
    b.pieces = {{u"bullet\rnumber\rlevel two\roverridden\rnothing\rnone\r", false}};
    b.lists = std::string("\x02\x00", 2) + lstf(100, true) + lstf(200, false);
    b.list_levels = level(23, sprm16(0x845E, 720) + sprm16(0x8460, 0xFFFF - 359));
    for (uint32_t l = 0; l < 9; ++l) b.list_levels += level(l == 4 ? 255 : 0, sprm16(0x845E, 720 * (l + 1)) + sprm16(0x8460, 0xFFFF - 359));
    std::string lfo;
    put32(lfo, 3);
    put32(lfo, 100);
    lfo += std::string(12, '\0');
    put32(lfo, 200);
    lfo += std::string(12, '\0');
    put32(lfo, 200);
    lfo += std::string(8, '\0') + std::string("\x01\x00\x00\x00", 4);
    put32(lfo, 0xFFFFFFFF);
    put32(lfo, 0xFFFFFFFF);
    put32(lfo, 0xFFFFFFFF);   // the third's LFOData: one LFOLVL for level 0 with a level of its own (fFormatting)
    put32(lfo, 1);
    put32(lfo, 0x30);
    lfo += level(23, "");
    b.overrides = lfo;
    b.papx = {{0, 7, istd(0) + sprm16(0x460B, 1)},
              {7, 14, istd(0) + sprm16(0x460B, 2)},
              {14, 24, istd(0) + sprm16(0x460B, 2) + sprm8(0x260A, 1)},
              {24, 35, istd(0) + sprm16(0x460B, 3) + sprm16(0x845E, 2000)},
              {35, 43, istd(0) + sprm16(0x460B, 2) + sprm8(0x260A, 4)},
              {43, 48, istd(0) + sprm16(0x460B, 9)}};
    Document out(a);
    CHECK(read_doc(view_of(b.build(a)), &out) == Status::Ok);
    CHECK(paragraphs_of(out) == "bullet|number|level two|overridden|nothing|none");
    CHECK(style_of(out.paragraph(0)) == "L360 *" && style_of(out.paragraph(1)) == "L360 #" && style_of(out.paragraph(2)) == "L1080 #" &&
          style_of(out.paragraph(3)) == "L2000 *" && style_of(out.paragraph(4)) == "L3600 F-360" && style_of(out.paragraph(5)).empty());
  }
  // A PAPX too large for its page, in the Data stream.
  {
    DocBuilder b;
    b.pieces = {{u"huge\r", false}};
    std::string grpprl = sprm8(0x2403, 2) + sprm16(0xA414, 200) + sprm16(0x6646, 0);   // (one there pointing on is not followed)
    b.data = std::string(4, 'x');
    put16(b.data, static_cast<uint32_t>(grpprl.size()));
    b.data += grpprl;
    b.papx = {{0, 5, istd(0) + sprm32(0x6646, 4)}};
    Document out(a);
    CHECK(read_doc(view_of(b.build(a)), &out) == Status::Ok && paragraphs_of(out) == "huge" && style_of(out.paragraph(0)) == "A2 P200");
  }
  // The table stream named 0Table; no piece table (the text from fcMin); a Word 6 file, an encrypted one, and what is not a Word file.
  {
    DocBuilder b;
    b.pieces = {{u"zero table\r", false}};
    b.flags = 0x1000;
    CHECK(read_doc(view_of(b.build(a)), &d) == Status::Ok && paragraphs_of(d) == "zero table");
    b.with_clx = false;
    CHECK(read_doc(view_of(b.build(a)), &d) == Status::Ok && paragraphs_of(d) == "zero table");
    b.pieces = {{u"compressed\r", true}};
    CHECK(read_doc(view_of(b.build(a)), &d) == Status::Ok && paragraphs_of(d) == "compressed");
    b.with_clx = true;
    b.nfib = 0x65;
    CHECK(read_doc(view_of(b.build(a)), &d) == Status::InvalidData && d.paragraph_count() == 1 && d.byte_count() == 0);
    b.nfib = 0xC1;
    b.flags = 0x1300;
    CHECK(read_doc(view_of(b.build(a)), &d) == Status::InvalidData && d.byte_count() == 0);
    b.flags = 0x1200;
    std::string file = b.build(a);
    CHECK(read_doc(view_of(file), &d) == Status::Ok);
    CHECK(!looks_like_doc(view_of(std::string("{\\rtf1 hello}"))) && read_doc(view_of(std::string("{\\rtf1 hello}")), &d) == Status::InvalidData);
    media::CompoundFileWriter other(a);
    CHECK(other.add_stream("Workbook", view_of(std::string(100, 'x'))) == media::CompoundWriteStatus::Ok);
    ByteBuffer workbook(a);
    CHECK(other.finish(&workbook) == media::CompoundWriteStatus::Ok);
    CHECK(!looks_like_doc(workbook.view()) && read_doc(workbook.view(), &d) == Status::InvalidData);
  }
}

// --- damaged files and failing memory -------------------------------------------------------------------------------------------------

void test_damage(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  DocBuilder b;
  b.pieces = {{u"A\x13 x \x14r\x15 cell\x07\x07" u"end\r", false}, {u"more\r", true}};
  b.chpx = {{0, 4, sprm8(0x0835, 1)}};
  b.papx = {{0, 13, istd(0) + sprm16(0x460B, 1)}, {13, 18, istd(1) + sprm8(0x2417, 1)}};
  b.styles = {{0, 0, 1, 0x0FFF, "", sprm16(0x4A43, 24)}, {1, 1, 1, 0, sprm8(0x2403, 1), ""}};
  b.lists = std::string("\x01\x00", 2) + lstf(7, true);
  b.list_levels = level(0, sprm16(0x845E, 720));
  std::string lfo;
  put32(lfo, 1);
  put32(lfo, 7);
  lfo += std::string(12, '\0');
  put32(lfo, 0xFFFFFFFF);
  b.overrides = lfo;
  const std::string inputs[2] = {write(sample), b.build(a)};
  for (const std::string& input : inputs) {
    Document out(a);
    CHECK(read_doc(view_of(input), &out) == Status::Ok);
    // Cut short at every length, and one bit changed in every byte: never a crash; a file that reads is a valid document.
    for (size_t length = 0; length <= input.size(); length += (length < 4096 ? 1 : 7)) {
      const Status status = read_doc(view_of(input.substr(0, length)), &out);
      CHECK(status == Status::Ok || status == Status::InvalidData);
      check_document(out);
      if (status != Status::Ok) CHECK(out.byte_count() == 0 && out.paragraph_count() == 1);
    }
    for (size_t at = 0; at < input.size(); ++at) {
      std::string damaged = input;
      damaged[at] = static_cast<char>(damaged[at] ^ (1 << (at % 8)));
      const Status status = read_doc(view_of(damaged), &out);
      CHECK(status == Status::Ok || status == Status::InvalidData);
      check_document(out);
    }
  }
}

template <class Work>
void starve(TestAllocator& a, const char* what, Work&& work) {
  bool finished = false, refused = false;
  for (int64_t n = 0; n < 100000 && !finished; ++n) {
    const int64_t live = a.live;
    a.left = n;
    const Status status = work();
    a.left = -1;
    if (status != Status::Ok && status != Status::OutOfMemory) printf("  %s: status %d with %lld allocations\n", what, static_cast<int>(status), static_cast<long long>(n));
    CHECK(status == Status::Ok || status == Status::OutOfMemory);
    CHECK(a.live == live);
    finished = status == Status::Ok;
    refused |= status == Status::OutOfMemory;
  }
  CHECK(finished && refused);
}

void test_out_of_memory(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  const std::string file = write(sample);
  starve(a, "write", [&] {
    ByteBuffer out(a);
    const Status status = write_doc(sample, false, &out);
    if (status == Status::Ok) CHECK(str(out.view()) == file);
    else CHECK(out.size() == 0);
    return status;
  });
  starve(a, "read", [&] {
    Status status;
    {
      Document out(a);
      status = read_doc(view_of(file), &out);
      const bool reset_failed = out.paragraph_count() == 0;   // (the reset after a failure ran out of memory too)
      if (status == Status::Ok) CHECK(same_documents(sample, out));
      else CHECK(reset_failed || (out.byte_count() == 0 && out.paragraph_count() == 1));
    }
    return status;
  });
}

}  // namespace
namespace {
void print(const Document& d) {
  for (uint32_t p = 0; p < d.paragraph_count(); ++p)
    printf("[%s] {%s} %s\n", str(d.paragraph(p).text()).c_str(), style_of(d.paragraph(p)).c_str(), runs_of(d.paragraph(p)).c_str());
}

}  // namespace

int main(int argc, char** argv) {
  TestAllocator a;
  if (argc == 3) {
    const std::string command = argv[1];
    if (command == "write") {
      Document d(a);
      build_sample(&d);
      const std::string file = write(d);
      FILE* f = fopen(argv[2], "wb");
      if (!f || fwrite(file.data(), 1, file.size(), f) != file.size()) return 1;
      fclose(f);
      return 0;
    }
    if (command == "read") {
      FILE* f = fopen(argv[2], "rb");
      if (!f) return 1;
      std::string file;
      char buffer[65536];
      for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) file.append(buffer, n);
      fclose(f);
      Document d(a);
      const Status status = read_doc(view_of(file), &d);
      printf("status %d\n", static_cast<int>(status));
      print(d);
      return status == Status::Ok ? 0 : 1;
    }
  }
  test_compound_writer(a);
  test_round_trip(a);
  test_built(a);
  test_damage(a);
  test_out_of_memory(a);
  CHECK(a.live == 0);
  if (g_failed) {
    printf("DocTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("DocTest: all checks passed\n");
  return 0;
}
