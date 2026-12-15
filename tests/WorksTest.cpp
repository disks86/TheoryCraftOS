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

// Host test of the Microsoft Works format of the word processor (src/WordProcessor/Works.cpp). A document that uses everything the model
// holds is written as a Works 6 file, read back and written again (the same bytes), and its CONTENTS stream is checked for the chunks
// Works writes. Files built here byte by byte read as libwps reads them (each was checked with libwps's wps2html, which the expectations
// below come from): bare Works 2 files for Windows and for DOS (code pages 1252, 437 and 850), a Works 4 file inside a compound file's MN0
// stream, bullets, several formatting pages, fonts, colours, the special characters and DOS file links, and Works 5-9 files with
// numbering, surrogates, fields and objects, several index blocks, a 2x2 table and a text box (and the same with each of the chunks that
// place them left out). Works spreadsheets, databases and Macintosh files are refused. Files cut short, with a bit wrong (in the file or
// in CONTENTS), or meeting an allocator that fails are read without a crash or a leak. Run with tests/run_host_tests.sh WorksTest (ASan
// and UBSan).
//
//   WorksTest write <file.wps>   writes the sample document (for checking it in another word processor)
//   WorksTest read <file.wps>    prints what the reader makes of a file
//   WorksTest fixtures <dir>     writes the byte-built files of this test (and two written ones) into <dir> (to check with wps2html)
//   WorksTest json <file.wps>    prints the document read as JSON (or "sample" or "long": the documents built here), for comparing

#include <stdio.h>
#include <stdlib.h>

#include <string>
#include <vector>

#include "Media/CompoundFile.hpp"
#include "Media/CompoundFileWriter.hpp"
#include "Media/Zip.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/Works.hpp"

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
void set16(std::string& s, uint64_t at, uint32_t v) {
  for (int i = 0; i < 2; ++i) s[at + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
}
void set32(std::string& s, uint64_t at, uint32_t v) {
  for (int i = 0; i < 4; ++i) s[at + i] = static_cast<char>((v >> (8 * i)) & 0xFF);
}
uint32_t get16(const std::string& s, uint64_t at) { return static_cast<uint8_t>(s[at]) | (static_cast<uint8_t>(s[at + 1]) << 8); }
uint32_t get32(const std::string& s, uint64_t at) { return get16(s, at) | (get16(s, at + 2) << 16); }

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
    out += "s" + std::to_string(run.style.size);
    out += "f" + std::to_string(static_cast<int>(run.style.family));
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

// The whole document as text: "[text] {style} runs" a line for each paragraph.
std::string dump(const Document& d) {
  std::string out;
  for (uint32_t p = 0; p < d.paragraph_count(); ++p)
    out += "[" + str(d.paragraph(p).text()) + "] {" + style_of(d.paragraph(p)) + "} " + runs_of(d.paragraph(p)) + "\n";
  return out;
}

// The document as JSON (for comparing it with what libwps makes of a file, in a script outside this test).
std::string json_of(const Document& d) {
  auto quoted = [](const std::string& text) {
    std::string out = "\"";
    for (unsigned char c : text) {
      if (c == '"' || c == '\\') out += '\\', out += static_cast<char>(c);
      else if (c < 0x20) {
        char hex[8];
        snprintf(hex, sizeof(hex), "\\u%04x", c);
        out += hex;
      } else out += static_cast<char>(c);
    }
    return out + "\"";
  };
  std::string out = "[";
  for (uint32_t p = 0; p < d.paragraph_count(); ++p) {
    const Paragraph& paragraph = d.paragraph(p);
    const ParagraphStyle& s = paragraph.style();
    out += p ? ",\n" : "\n";
    out += "{\"align\":" + std::to_string(static_cast<int>(s.alignment)) + ",\"left\":" + std::to_string(s.left_indent) + ",\"first\":" +
           std::to_string(s.first_indent) + ",\"spacing\":" + std::to_string(s.line_spacing) + ",\"after\":" + std::to_string(s.space_after) +
           ",\"break\":" + (s.page_break_before ? "true" : "false") + ",\"list\":" + std::to_string(static_cast<int>(s.list)) + ",\"runs\":[";
    uint32_t start = 0;
    bool first_run = true;
    for (const Run& run : paragraph.runs()) {
      if (run.end == start && paragraph.size() != 0) continue;
      out += first_run ? "" : ",";
      first_run = false;
      out += "{\"text\":" + quoted(str(paragraph.text()).substr(start, run.end - start)) + ",\"size\":" + std::to_string(run.style.size) +
             ",\"family\":" + std::to_string(static_cast<int>(run.style.family)) + ",\"flags\":" + std::to_string(run.style.flags) +
             ",\"color\":" + std::to_string(run.style.color & 0xFFFFFF) + "}";
      start = run.end;
    }
    out += "]}";
  }
  return out + "\n]\n";
}

bool same_documents(const Document& a, const Document& b) {
  if (a.paragraph_count() != b.paragraph_count()) {
    printf("  %u paragraphs / %u\n", a.paragraph_count(), b.paragraph_count());
    return false;
  }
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
        {" tiny", style(FontFamily::Sans, 12, 0)}, {" huge", style(FontFamily::Sans, 192, 0, 0xFF0000FF)}, {" half", style(FontFamily::Serif, 21, 0)}},
       paragraph(Alignment::Right, 1440, -720, 200)},
      {{{"Tabs\tand a line\xE2\x80\xA8" "break, caf\xC3\xA9 \xE2\x82\xAC \xE4\xB8\xAD\xE6\x96\x87 \xF0\x9F\x98\x80 \xF0\x9D\x84\x9E #1", plain}},
       paragraph(Alignment::Left, 0, 0, 50)},
      {{{"First bullet", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Bullet)},
      {{{"Nested bullet", plain}}, paragraph(Alignment::Left, 720, 0, 100, 0, ListKind::Bullet)},
      {{{"One", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Number)},
      {{{"Two", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Number)},
      {{{"Two point one", plain}}, paragraph(Alignment::Left, 720, 0, 100, 0, ListKind::Number)},
      {{{"Two point two", plain}}, paragraph(Alignment::Left, 720, 0, 100, 0, ListKind::Number)},
      {{{"Three", plain}}, paragraph(Alignment::Left, 0, 0, 100, 0, ListKind::Number)},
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

// A long document: many paragraphs and runs, all formatted differently, so the formats take many pages and the chunk index more than one
// block.
void build_long(Document* d, uint32_t paragraphs) {
  CHECK(d->reset() == Status::Ok);
  for (uint32_t p = 0; p < paragraphs; ++p) {
    if (p) CHECK(d->append_paragraph(style(FontFamily::Sans, 22, 0), ParagraphStyle()) == Status::Ok);
    for (uint32_t r = 0; r < 3; ++r) {
      const std::string text = "Paragraph " + std::to_string(p) + " run " + std::to_string(r) + ". ";
      CHECK(d->append_text(StringView(text.data(), text.size()),
                           style(static_cast<FontFamily>((p + r) % 3), static_cast<uint16_t>(16 + 2 * ((p * 3 + r) % 20)), static_cast<uint8_t>((p + r) & 15),
                                 0xFF000000u | (p * 2654435761u + r * 40503u) % 0xFFFFFF)) == Status::Ok);
    }
    // (a list item's first line is where its bullet or number hangs: the model gives it no indent of its own)
    const ListKind list = p % 6 == 1 ? ListKind::Bullet : p % 6 == 2 ? ListKind::Number : ListKind::None;
    d->set_last_paragraph_style(paragraph(static_cast<Alignment>(p % 4), static_cast<uint16_t>((p % 7) * 360),
                                          list == ListKind::None ? static_cast<int16_t>((p % 5) * 180 - 360) : 0,
                                          static_cast<uint16_t>(100 + (p % 3) * 50), static_cast<uint16_t>((p % 4) * 120), list, p % 50 == 49));
  }
}

std::string write(const Document& d) {
  ByteBuffer out(d.allocator());
  CHECK(write_works(d, &out) == Status::Ok);
  return str(out.view());
}

std::string read_file(const char* path) {
  FILE* f = fopen(path, "rb");
  if (!f) return std::string();
  std::string file;
  char buffer[65536];
  for (size_t n; (n = fread(buffer, 1, sizeof(buffer), f)) > 0;) file.append(buffer, n);
  fclose(f);
  return file;
}

bool write_file(const std::string& path, const std::string& bytes) {
  FILE* f = fopen(path.c_str(), "wb");
  if (!f) return false;
  const bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
  fclose(f);
  return ok;
}


// --- files built byte by byte ---------------------------------------------------------------------------------------------------------

std::string compound(const std::vector<std::pair<std::string, std::string>>& streams) {
  TestAllocator allocator;
  ByteBuffer out(allocator);
  {
    media::CompoundFileWriter file(allocator);
    for (const auto& [name, bytes] : streams) CHECK(file.add_stream(StringView(name.data(), name.size()), view_of(bytes)) == media::CompoundWriteStatus::Ok);
    CHECK(file.finish(&out) == media::CompoundWriteStatus::Ok);
  }
  return str(out.view());
}

// Works 2-4.5: a run of characters or paragraphs ends at `end` (bytes from the start of the text) and has the properties `prop` (none:
// the defaults).
struct Run4 {
  uint32_t end;
  std::string prop;
};

struct Wps4 {
  uint8_t version = 4;
  uint32_t code_page = 0;
  std::string text;
  std::vector<Run4> chars, paras;
  std::vector<std::pair<uint8_t, std::string>> fonts;
  uint32_t per_page = 100;   // runs in a formatting page
  bool bin_tables = true;    // without them, the pages are found where they stand
  std::string links;         // DOS file links (44 bytes each)
};

// Formatting pages of 128 bytes (their starts go to `pages`).
void wps4_pages(std::string& f, const std::vector<Run4>& runs, uint32_t per_page, std::vector<uint32_t>* pages) {
  for (size_t first = 0; first < runs.size(); first += per_page) {
    const size_t count = runs.size() - first < per_page ? runs.size() - first : per_page;
    std::string page(0x80, '\0');
    uint32_t end = 0x7F;
    std::vector<std::pair<std::string, uint32_t>> placed;
    for (size_t k = 0; k <= count; ++k) set32(page, 4 * k, 0x100 + (first + k == 0 ? 0 : runs[first + k - 1].end));
    for (size_t k = 0; k < count; ++k) {
      const std::string& prop = runs[first + k].prop;
      uint32_t offset = 0;
      for (const auto& [bytes, at] : placed) if (bytes == prop) offset = at;
      if (!prop.empty() && offset == 0) {
        end -= 1 + static_cast<uint32_t>(prop.size());
        page[end] = static_cast<char>(prop.size());
        page.replace(end + 1, prop.size(), prop);
        placed.push_back({prop, end});
        offset = end;
      }
      page[4 * (count + 1) + k] = static_cast<char>(offset);
    }
    page[0x7F] = static_cast<char>(count);
    pages->push_back(static_cast<uint32_t>(f.size()));
    f += page;
  }
}

std::string wps4(const Wps4& spec) {
  std::string f(0x100, '\0');
  f[0] = static_cast<char>(spec.version);
  f[1] = static_cast<char>(0xFE);
  set16(f, 0x10, spec.code_page << 4);
  const uint32_t end = 0x100 + static_cast<uint32_t>(spec.text.size());
  set32(f, 0x1A, 0x100);
  set32(f, 0x1E, 0x100);
  set32(f, 0x22, 0x100);
  set32(f, 0x26, end);
  f += spec.text;
  f.resize((f.size() + 0x7F) / 0x80 * 0x80, '\0');
  std::vector<uint32_t> char_pages, para_pages;
  wps4_pages(f, spec.chars, spec.per_page, &char_pages);
  wps4_pages(f, spec.paras, spec.per_page, &para_pages);
  auto place = [&](uint32_t index, uint32_t begin, uint32_t length) {
    set32(f, 0x2E + 6 * index, begin);
    set16(f, 0x2E + 6 * index + 4, length);
  };
  // The bin tables: each page's first position, the end of the text, and the pages' numbers.
  auto bin = [&](uint32_t index, const std::vector<uint32_t>& pages) {
    if (!spec.bin_tables || pages.empty()) return;
    const uint32_t begin = static_cast<uint32_t>(f.size());
    for (uint32_t page : pages) put32(f, get32(f, page) == 0 ? 0x100 : get32(f, page));
    put32(f, end);
    for (uint32_t page : pages) put16(f, page / 0x80);
    place(index, begin, static_cast<uint32_t>(f.size()) - begin);
  };
  bin(0, char_pages);
  bin(1, para_pages);
  if (!spec.links.empty()) {
    place(4, static_cast<uint32_t>(f.size()), static_cast<uint32_t>(spec.links.size()));
    f += spec.links;
  }
  if (!spec.fonts.empty()) {
    const uint32_t begin = static_cast<uint32_t>(f.size());
    for (const auto& [number, name] : spec.fonts) {
      f += static_cast<char>(number);
      f += '\0';
      f += static_cast<char>(name.size());
      f += name;
    }
    place(8, begin, static_cast<uint32_t>(f.size()) - begin);
  }
  set32(f, 0x2A, static_cast<uint32_t>(f.size()));
  return f;
}

// Works 2-4.5 character properties: flags (1 bold, 2 italic, 4 strikethrough), what is set, the font, underline, the size (half points),
// the position, the background and text colours.
std::string char4(uint8_t flags, uint8_t font, uint8_t underline, uint8_t size, uint8_t color = 0) {
  std::string p;
  for (uint8_t b : {flags, uint8_t(color ? 0x80 : 0), font, underline, size, uint8_t(0), uint8_t(0), color}) p += static_cast<char>(b);
  if (!color) p.resize(5);
  return p;
}

// A DOS file link of 44 bytes: its kind (0x01 a chart, 0x40 a spreadsheet range, 0x81 a picture) and name.
std::string dos_link(uint8_t kind, const std::string& name) {
  std::string link(44, '\0');
  set16(link, 4, 1440);
  set16(link, 6, 0xF0);
  set16(link, 8, 0xF0);
  link[10] = static_cast<char>(kind);
  const size_t at = kind == 0x81 ? 20 : 12;
  if (kind == 0x81) {
    set16(link, 12, 2880);
    set16(link, 14, 1440);
    set16(link, 18, 4);
  }
  link.replace(at, name.size(), name);
  return link;
}

// Works 2-4.5 paragraph properties: three bytes, then codes and their values.
std::string para4(const std::vector<std::pair<uint8_t, int32_t>>& codes) {
  std::string p(3, '\0');
  for (const auto& [code, value] : codes) {
    p += static_cast<char>(code);
    if (code == 0x05 || code == 0x0E) p += static_cast<char>(value);
    else put16(p, static_cast<uint32_t>(value) & 0xFFFF);
  }
  return p;
}

// Works 5-9: runs end at `end` (UTF-16 units from the start of the text), with the items of a property list.
struct Run8 {
  uint32_t end;
  std::string items;
};

struct Wps8 {
  std::string magic = "CHNKWKS ";
  std::u16string text;
  std::vector<Run8> chars, paras;
  std::vector<std::string> fonts;
  uint32_t per_page = 100;
  uint32_t bin_size = 4;      // bytes of a page offset in the bin tables
  bool stories = true;        // STRS
  uint32_t per_block = 20;    // entries in a block of the chunk index
  std::vector<std::pair<uint32_t, std::u16string>> notes;   // stories after the main text: their kind (2 footnotes, 5 tables and
                                                            // text boxes) and text
  struct Extra {
    std::string name, type;
    uint32_t id;
    std::string bytes;
  };
  std::vector<Extra> chunks;  // more chunks (EOBJ, TCD, FRAM, MCLD)
};

std::string flag8(uint8_t id) { return std::string{static_cast<char>(id), '\x0A'}; }
std::string short8(uint8_t id, uint16_t value) {
  std::string p{static_cast<char>(id), '\x12'};
  put16(p, value);
  return p;
}
std::string long8(uint8_t id, uint32_t value) {
  std::string p{static_cast<char>(id), '\x22'};
  put32(p, value);
  return p;
}
std::string font8(uint8_t index) {
  std::string p{'\x24', '\x8A'};
  put16(p, 8);
  put16(p, 0);
  put16(p, 0x1800);
  put16(p, index);
  return p;
}

std::string wps8_contents(const Wps8& spec) {
  struct Entry {
    std::string name, type;
    uint32_t id, offset, length;
  };
  std::vector<Entry> entries;
  std::string c(0x200, '\0');
  for (char16_t unit : spec.text) put16(c, unit);
  for (const auto& [kind, note] : spec.notes)
    for (char16_t unit : note) put16(c, unit);
  const uint32_t text_units = static_cast<uint32_t>((c.size() - 0x200) / 2);
  entries.push_back({"TEXT", "TEXT", 0, 0x200, static_cast<uint32_t>(c.size() - 0x200)});
  c.resize((c.size() + 0x1FF) / 0x200 * 0x200, '\0');
  auto pages = [&](const std::vector<Run8>& runs, const char* name, std::vector<uint32_t>* offsets) {
    for (size_t first = 0, number = 0; first < runs.size(); first += spec.per_page, ++number) {
      const size_t count = runs.size() - first < spec.per_page ? runs.size() - first : spec.per_page;
      std::string page(0x200, '\0');
      set16(page, 0, static_cast<uint32_t>(count));
      set16(page, 2, 1);
      for (size_t k = 0; k <= count; ++k) set32(page, 4 + 4 * k, 0x200 + 2 * (first + k == 0 ? 0 : runs[first + k - 1].end));
      uint32_t end = 0x200;
      for (size_t k = 0; k < count; ++k) {
        std::string list;
        put16(list, 4 + static_cast<uint32_t>(runs[first + k].items.size()));
        put16(list, 0);
        list += runs[first + k].items;
        end -= static_cast<uint32_t>(list.size());
        page.replace(end, list.size(), list);
        set16(page, 4 + 4 * (count + 1) + 2 * k, end);
      }
      offsets->push_back(static_cast<uint32_t>(c.size()));
      entries.push_back({name, name, static_cast<uint32_t>(number), static_cast<uint32_t>(c.size()), 0x200});
      c += page;
    }
  };
  std::vector<uint32_t> para_pages, char_pages;
  pages(spec.paras, "FDPP", &para_pages);
  pages(spec.chars, "FDPC", &char_pages);
  auto chunk = [&](const char* name, const char* type, const std::string& bytes) {
    entries.push_back({name, type, 0, static_cast<uint32_t>(c.size()), static_cast<uint32_t>(bytes.size())});
    c += bytes;
  };
  auto bin = [&](const char* name, const std::vector<uint32_t>& offsets) {
    std::string plc;
    put32(plc, static_cast<uint32_t>(offsets.size()));
    put32(plc, spec.bin_size);
    put32(plc, 0);
    for (uint32_t offset : offsets) put32(plc, get32(c, offset + 4));
    put32(plc, 0x200 + 2 * text_units);
    for (uint32_t offset : offsets) {
      if (spec.bin_size == 1) plc += static_cast<char>(offset);
      else if (spec.bin_size == 2) put16(plc, offset);
      else put32(plc, offset);
    }
    chunk(name, "PLC ", plc);
  };
  bin("BTEP", para_pages);
  bin("BTEC", char_pages);
  if (!spec.fonts.empty()) {
    std::string table;
    put32(table, 0);
    put32(table, static_cast<uint32_t>(spec.fonts.size()));
    put32(table, 0x64E7EA33);
    put32(table, 4);
    table += std::string("\0ONT", 4);
    std::string records;
    for (const std::string& name : spec.fonts) {
      put32(table, 4 * static_cast<uint32_t>(spec.fonts.size()) + static_cast<uint32_t>(records.size()));
      put16(records, static_cast<uint32_t>(name.size()));
      for (char ch : name) put16(records, static_cast<uint8_t>(ch));
      records += std::string("\0\0\x01\x02", 4);
    }
    table += records;
    set32(table, 0, static_cast<uint32_t>(table.size()) - 20);
    chunk("FONT", "FONT", table);
  }
  if (spec.stories) {
    const uint32_t count = 1 + static_cast<uint32_t>(spec.notes.size());
    std::string plc;
    put32(plc, count);
    put32(plc, 8);
    put32(plc, 0xFF);
    put32(plc, static_cast<uint32_t>(spec.text.size()));
    for (const auto& [kind, note] : spec.notes) put32(plc, static_cast<uint32_t>(note.size()));
    put32(plc, 0);
    for (uint32_t i = 0; i < count; ++i) {
      put16(plc, 10);
      put16(plc, 0);
      plc += long8(0, i == 0 ? 1 : spec.notes[i - 1].first);
    }
    chunk("STRS", "PLC ", plc);
  }
  for (const Wps8::Extra& extra : spec.chunks) {
    entries.push_back({extra.name, extra.type, extra.id, static_cast<uint32_t>(c.size()), static_cast<uint32_t>(extra.bytes.size())});
    c += extra.bytes;
  }
  // The index: the first block at 0x18, the others after the chunks.
  size_t done = 0;
  uint64_t block = 0x18;
  while (done < entries.size()) {
    const size_t here = entries.size() - done < spec.per_block ? entries.size() - done : spec.per_block;
    const bool more = done + here < entries.size();
    std::string bytes;
    put16(bytes, 0x1F8);
    put16(bytes, static_cast<uint32_t>(here));
    const uint64_t next = more ? (block == 0x18 ? c.size() : block + 8 + 24 * spec.per_block) : 0;
    put32(bytes, more ? static_cast<uint32_t>(next) : 0xFFFFFFFFu);
    for (size_t i = done; i < done + here; ++i) {
      put16(bytes, 0x18);
      bytes += entries[i].name;
      put16(bytes, entries[i].id);
      put16(bytes, 1);
      put16(bytes, 0);
      bytes += entries[i].type;
      put32(bytes, entries[i].offset);
      put32(bytes, entries[i].length);
    }
    bytes.resize(8 + 24 * spec.per_block, '\0');
    if (block + bytes.size() > c.size()) c.resize(block + bytes.size(), '\0');
    c.replace(block, bytes.size(), bytes);
    done += here;
    block = next;
  }
  c.resize((c.size() + 0x1FF) / 0x200 * 0x200, '\0');
  c.replace(0, 8, spec.magic);
  set16(c, 8, 4);
  set16(c, 10, spec.magic == "CHNKINK " ? 7 : 8);
  set16(c, 12, static_cast<uint32_t>(entries.size()));
  set16(c, 14, 0x300);
  set32(c, 16, 0x200);
  set32(c, 20, static_cast<uint32_t>(c.size()));
  return c;
}


// A property list: its size, a zero word and the items.
std::string list8(const std::string& items) {
  std::string list;
  put16(list, 4 + static_cast<uint32_t>(items.size()));
  put16(list, 0);
  return list + items;
}

// An item holding an array of 32-bit values (kind 0x82).
std::string array8(uint8_t id, const std::vector<uint32_t>& values) {
  std::string p{static_cast<char>(id), '\x82'};
  put16(p, 4 + 4 * static_cast<uint32_t>(values.size()));
  put16(p, 0);
  for (uint32_t value : values) put32(p, value);
  return p;
}

// A PLC of Works 5-9: the count, the size of a value (0: property lists follow), four flag bytes, the positions and the data.
std::string plc8(const std::vector<uint32_t>& positions, uint32_t data_size, const std::string& data) {
  std::string plc;
  put32(plc, static_cast<uint32_t>(positions.size()) - 1);
  put32(plc, data_size);
  put32(plc, 0);
  for (uint32_t position : positions) put32(plc, position);
  return plc + data;
}

// A table of `cells` (top, left, bottom, right; in the order of the cells' texts) with the id `table`, as MCLD holds it.
std::string mcld(uint32_t table, const std::vector<std::vector<uint32_t>>& cells) {
  std::string m;
  put32(m, 0);
  put32(m, 1);
  put32(m, table);
  m += list8(std::string());
  put32(m, static_cast<uint32_t>(cells.size()));
  for (const std::vector<uint32_t>& box : cells) {
    std::string items;
    for (uint32_t i = 0; i < 4; ++i) items += long8(static_cast<uint8_t>(i), box[i]);
    // (the cell's size in EMU: 1 inch for 100 units across, 0.2 inch for 20 down)
    items += long8(4, (box[3] - box[1]) * 9144) + long8(5, (box[2] - box[0]) * 9144);
    m += list8(items);
  }
  return m;
}

// Works 6 with a 2x2 table anchored in the main text (its cells listed out of reading order, one of two paragraphs and one empty) and a
// text box on the first page; `leave_out` names a chunk to leave out, to check what libwps then does.
Wps8 table_fixture(const std::string& leave_out) {
  Wps8 w;
  w.fonts = {"Times New Roman", "Arial", "Courier New"};
  w.text = leave_out == "inline" ? u"Before the table \uFFFC and after it\r\fSecond page\r" : u"Before the table\r\uFFFC\rAfter the table\r\fSecond page\r";
  const std::u16string cells = u"A1\rB2\rB1 bold\rA2 two\rparas\r";
  const std::u16string box = u"Box line one\rBox line two\r";
  w.notes = {{5, cells}, {5, box}};
  const uint32_t main = static_cast<uint32_t>(w.text.size()), object = static_cast<uint32_t>(w.text.find(u'\uFFFC'));
  const uint32_t box_start = main + static_cast<uint32_t>(cells.size()), end = box_start + static_cast<uint32_t>(box.size());
  const uint32_t bold = main + static_cast<uint32_t>(cells.find(u"B1 bold"));
  const std::string base = long8(0x0C, 12 * 12700) + font8(0);
  w.chars = {{object, base}, {object + 1, short8(0x00, 2) + base}, {bold, base}, {bold + 7, flag8(0x02) + base}, {box_start, base},
             {end, flag8(0x03) + long8(0x0C, 10 * 12700) + font8(1) + long8(0x2E, 0x0000C0)}};
  w.paras = {{main, std::string()}, {bold, short8(0x04, 2)}, {box_start, short8(0x04, 3)}, {end, long8(0x0D, 720 * 635)}};
  // The ends of the cells (from the start of their story): A1, B2, B1 and A2 (of two paragraphs), then the end of the story.
  const uint32_t a1 = 2, b2 = a1 + 3, b1 = b2 + 8, a2 = static_cast<uint32_t>(cells.size()) - 1;
  const std::vector<uint32_t> ends = {a1, b2, b1, a2, a2 + 1};
  if (leave_out != "EOBJ")
    w.chunks.push_back({"EOBJ", "PLC ", 0, plc8({object, object + 1}, 0, list8(std::string("\x00\x1A\x03\x00", 4) + long8(1, 2 * 914400) + long8(2, 914400 / 2) + long8(3, 7)))});
  if (leave_out != "TCD ") w.chunks.push_back({"TCD ", "PLC ", 1, plc8(ends, 0, std::string())});
  std::string frames;
  put16(frames, 2);
  // (the table's frame: type 12, the object 7, story 1, table 3; the text box's: page 0, type 9, its place and size, story 2)
  frames += list8(short8(0x01, 12) + array8(0x11, {7, 0, 0}) + long8(0x18, 1) + long8(0x2A, 3));
  frames += list8(std::string("\x00\x1A", 2) + std::string(leave_out == "page" ? "\x01\x00" : "\x00\x00", 2) + short8(0x01, 9) + long8(0x04, 914400) + long8(0x05, 914400 * 3) + long8(0x06, 914400 * 2) +
                  long8(0x07, 914400) + long8(0x18, 2));
  if (leave_out != "FRAM") w.chunks.push_back({"FRAM", "FRAM", 0, frames});
  if (leave_out != "MCLD") w.chunks.push_back({"MCLD", "MCLD", 0, mcld(3, {{0, 0, 20, 100}, {20, 100, 40, 200}, {0, 100, 20, 200}, {20, 0, 40, 100}})});
  return w;
}

std::string wps8(const Wps8& spec) { return compound({{"CONTENTS", wps8_contents(spec)}}); }

// The files of this test that libwps's reading of was checked: their names and bytes.
std::vector<std::pair<std::string, std::string>> fixtures() {
  std::vector<std::pair<std::string, std::string>> out;
  {
    // Works 3 for Windows: code page 1252, a font table, every character property, the paragraph properties, a bullet, the special
    // characters, and formatting pages of two runs each.
    Wps4 w;
    w.version = 4;
    w.fonts = {{0, "Times New Roman"}, {1, "Arial"}, {2, "Courier New"}, {5, "Wingdings"}};
    w.text = std::string("Plain bold italic under struck\r\n") + "Red 14 pt Arial \x80 caf\xE9 \x93quoted\x94\r\n" +
             "Tab\there\x0Bline nb\x11hyphen nb\x12space soft\x1Fhyphen\r\n" + "Bullet item\r\n" + "\x0C" "After a page break\r\n" +
             "Mono teal\r\n";
    // (the ends of the paragraphs)
    std::vector<uint32_t> p(1, 0);
    for (size_t at = 0; (at = w.text.find("\r\n", at)) != std::string::npos; at += 2) p.push_back(static_cast<uint32_t>(at + 2));
    const uint32_t p1 = p[1], p2 = p[2], p3 = p[3], p4 = p[4], p5 = p[5], p6 = p[6];
    w.chars = {{6, char4(0, 0, 0, 24)}, {11, char4(1, 0, 0, 24)}, {18, char4(2, 0, 0, 24)}, {24, char4(0, 0, 1, 24)}, {30, char4(4, 0, 0, 24)},
               {p1, char4(0, 0, 0, 24)}, {p2, char4(0, 1, 0, 28, 6)}, {p5, char4(0, 0, 0, 22)}, {p6, char4(3, 2, 0, 20, 11)}};
    (void)p3;
    (void)p4;
    w.paras = {{p1, para4({{0x05, 1}, {0x17, 240}})},
               {p2, para4({{0x05, 3}, {0x12, 720}, {0x14, -360}, {0x15, 360}})},
               {p3, para4({{0x05, 2}, {0x15, 480}})},
               {p4, para4({{0x0E, 1}, {0x12, 1080}, {0x14, -360}})},
               {p5, para4({{0x12, 1440}, {0x14, 720}})},
               {p6, para4({})}};
    w.per_page = 2;
    out.push_back({"wps4-windows.wps", wps4(w)});
    // The same without the bin tables: the pages are found after the text.
    w.bin_tables = false;
    out.push_back({"wps4-pages-by-hand.wps", wps4(w)});
    // Works 4 in a compound file's MN0 stream.
    w.bin_tables = true;
    w.version = 6;
    out.push_back({"wps4-mn0.wps", compound({{"MN0", wps4(w)}})});
  }
  {
    // Works 3 for Windows with DOS file links (a chart, a picture, a spreadsheet range): libwps shows each link's name in a text box.
    Wps4 w;
    w.version = 4;
    w.fonts = {{0, "Times New Roman"}};
    w.text = std::string("A chart \x01 and on\r\n") + "\x0E\r\n" + "Range\x08\r\n" + "Not a link x\x01y\r\n";
    std::string chart = char4(0, 0, 0, 24, 1), picture = chart, range = char4(0, 0, 0, 24);
    chart[1] = picture[1] = range[1] = static_cast<char>(0x82);
    chart += '\0';
    picture += '\x01';
    range[1] = '\x02';
    const uint32_t first = static_cast<uint32_t>(w.text.find('\x01')), second = static_cast<uint32_t>(w.text.find('\x0E'));
    const uint32_t third = static_cast<uint32_t>(w.text.find('\x08'));
    w.chars = {{first, char4(0, 0, 0, 24)}, {first + 1, chart}, {second, char4(0, 0, 0, 24)}, {second + 1, picture}, {third, char4(0, 0, 0, 24)},
               {third + 1, range}, {static_cast<uint32_t>(w.text.size()), char4(0, 0, 0, 24)}};
    w.paras = {{static_cast<uint32_t>(w.text.size()), para4({})}};
    w.links = dos_link(0x01, "CHART.WKS") + dos_link(0x81, "PICTURE.PCX") + dos_link(0x40, "SHEET.WKS A1..B2");
    out.push_back({"wps4-links.wps", wps4(w)});
  }
  {
    // Works 2 for DOS, code page 437: DOS fonts by number (no font table), DOS colours, and the characters of the code page.
    Wps4 w;
    w.version = 1;
    w.code_page = 437;
    w.text = std::string("Caf\x82 Stra\xE1" "e \x9B \x9C \xB0\xB1\xB2 \xE0\xE3 nb\xCAspace \xF8\r\n") + "Courier PC red\r\n";
    w.chars = {{20, char4(0, 1, 0, 24)}, {static_cast<uint32_t>(w.text.size()), char4(1, 1, 0, 24, 1)}};
    w.paras = {{static_cast<uint32_t>(w.text.size()), para4({})}};
    out.push_back({"wps4-dos437.wps", wps4(w)});
    // Code page 850.
    w.code_page = 850;
    out.push_back({"wps4-dos850.wps", wps4(w)});
  }
  {
    // Works 6: numbering (numbers, letters, roman numerals; "." and ")"), bullets (the item, or the numbering's bullet character), a
    // footnote's mark and a field's, an object, a column break, surrogates, the special characters, fonts, a story table with a footnote,
    // bin tables of two-byte offsets, formatting pages of three runs and an index of blocks of four entries.
    Wps8 w;
    w.fonts = {"Times New Roman", "Arial", "Courier New", "Wingdings"};
    w.text = u"Numbered\rLettered\rRoman\rBracket\rBullet\rBullet char\r"
             u"Note#here field#here obj\uFFFC end\r"
             u"nb\u001Ehyphen nb\u001Fspace tab\tline\nbreak \U0001F600 \U0001D11E\r"
             u"\u000CAfter page\u000Ecolumn\r";
    // (the ends of the paragraphs, and where the marks and the formatted words are)
    std::vector<uint32_t> p(1, 0);
    for (size_t at = 0; (at = w.text.find(u'\r', at)) != std::u16string::npos; ++at) p.push_back(static_cast<uint32_t>(at + 1));
    const uint32_t note = static_cast<uint32_t>(w.text.find(u"#here")), field = static_cast<uint32_t>(w.text.find(u"#here", note + 1));
    const uint32_t styled = static_cast<uint32_t>(w.text.find(u"hyphen nb")), page = static_cast<uint32_t>(w.text.find(u'\u000C'));
    const uint32_t a = p[1], b = p[2], cc = p[3], d = p[4], e = p[5], f = p[6], g = p[7], h = p[8], end = p[9];
    w.notes = {{2, u"The note\r"}};
    const std::string base = long8(0x0C, 12 * 12700) + font8(0);
    w.chars = {{note, base}, {note + 1, short8(0x00, 3) + base}, {field, base}, {field + 1, short8(0x00, 5) + base}, {styled, base},
               {styled + 10, flag8(0x02) + flag8(0x03) + long8(0x0C, 9 * 12700) + flag8(0x10) + short8(0x1E, 1) + font8(1) + long8(0x2E, 0x0000FF)},
               {page, base},
               {end, font8(2) + long8(0x2E, 0x804020)},
               {static_cast<uint32_t>(w.text.size()) + 9, base}};
    w.paras = {{a, long8(0x0C, -360 * 635) + long8(0x0D, 720 * 635) + long8(0x14, 0x00020002) + long8(0x15, 1)},
               {b, long8(0x0C, -360 * 635) + long8(0x0D, 720 * 635) + long8(0x14, 0x00020004)},
               {cc, long8(0x0C, -360 * 635) + long8(0x0D, 1440 * 635) + long8(0x14, 0x00000006)},
               {d, long8(0x14, 0x00000003)},
               {e, short8(0x03, 1)},
               {f, long8(0x0C, -360 * 635) + long8(0x0D, 360 * 635) + long8(0x14, 0x9F)},
               {g, short8(0x04, 3) + long8(0x13, 120 * 635) + long8(0x34, 1219200 * 3 / 2)},
               {h, short8(0x04, 1) + long8(0x0D, 2880 * 635)},
               {end, short8(0x04, 2)},
               {static_cast<uint32_t>(w.text.size()) + 9, std::string()}};
    w.per_page = 3;
    w.bin_size = 2;
    w.per_block = 4;
    out.push_back({"wps8-works6.wps", wps8(w)});
    // Works 5's header; no story table (all of TEXT is then the main text), one-byte bin tables.
    w.magic = "CHNKINK ";
    w.stories = false;
    w.bin_size = 1;
    w.per_block = 20;
    w.notes.clear();
    w.chars.pop_back();
    w.paras.pop_back();
    out.push_back({"wps8-works5.wps", wps8(w)});
  }
  // The table and the text box, and the same with a part left out or changed: no objects (the stories that nothing places follow the
  // main text), no cell ends (the first cell holds the story), no frames, no table description (the story is a text box where the
  // table stands), the text box on the second page, the table inside a paragraph's text.
  out.push_back({"wps8-table.wps", wps8(table_fixture(""))});
  for (const char* part : {"EOBJ", "TCD ", "FRAM", "MCLD", "page", "inline"})
    out.push_back({std::string("wps8-table-") + (part[3] == ' ' ? std::string("TCD") : std::string(part)) + ".wps", wps8(table_fixture(part))});
  return out;
}

// --- the tests ------------------------------------------------------------------------------------------------------------------------

// What a stream of a compound file holds ("" if there is none).
std::string stream_of(const std::string& file, const char* name) {
  TestAllocator allocator;
  std::string out;
  {
    media::MemoryZipSource source(view_of(file));
    media::CompoundFile compound(allocator, source);
    if (!compound.open()) return out;
    uint16_t units[32];
    uint64_t count = 0;
    for (const char* c = name; *c; ++c) units[count++] = static_cast<uint8_t>(*c);
    const media::CompoundEntry* entry = compound.find(ArrayView<const uint16_t>(units).first(count));
    ByteBuffer bytes(allocator);
    if (entry && compound.read_stream(*entry, 1 << 30, &bytes)) out = str(bytes.view());
  }
  return out;
}

// The sample is written, read back as it was, and written again to the same bytes; CONTENTS holds the chunks Works writes.
void test_round_trip(TestAllocator& a) {
  Document d(a), back(a);
  build_sample(&d);
  const std::string file = write(d);
  CHECK(looks_like_works(view_of(file)));
  CHECK(read_works(view_of(file), &back) == Status::Ok);
  CHECK(same_documents(d, back));
  CHECK(write(back) == file);
  CHECK(write(d) == file);   // (the same bytes every time)

  const std::string contents = stream_of(file, "CONTENTS");
  CHECK(contents.size() % 0x200 == 0 && contents.compare(0, 8, "CHNKWKS ") == 0 && get32(contents, 0x14) == contents.size());
  CHECK(get32(contents, 0x10) == 0x200 && get16(contents, 0x0E) == 0x300);
  // The index: TEXT at 0x200, then the formatting pages (the sample has two of characters), the style sheets and the other chunks in
  // the order Works writes them.
  std::string names;
  for (uint32_t i = 0; i < get16(contents, 0x0C) && i < 20; ++i) names += contents.substr(0x18 + 8 + 24 * i + 2, 4) + ",";
  if (names != "TEXT,FDPP,FDPC,FDPC,STSH,STSH,SYID,SGP ,INK ,BTEP,BTEC,FONT,STRS,FRAM,TITL,DOP ,") printf("  %s\n", names.c_str());
  CHECK(names == "TEXT,FDPP,FDPC,FDPC,STSH,STSH,SYID,SGP ,INK ,BTEP,BTEC,FONT,STRS,FRAM,TITL,DOP ,");
  CHECK(get32(contents, 0x18 + 8 + 16) == 0x200);
  const std::string compobj = stream_of(file, "\x01" "CompObj");
  CHECK(compobj.size() == 86 && compobj.find("Quill96 Story Group Class") == 32);

  // A long document: many formatting pages, an index of several blocks.
  build_long(&d, 400);
  const std::string long_file = write(d);
  CHECK(read_works(view_of(long_file), &back) == Status::Ok);
  CHECK(same_documents(d, back));
  CHECK(write(back) == long_file);
  const std::string long_contents = stream_of(long_file, "CONTENTS");
  CHECK(get16(long_contents, 0x0C) > 20 && get32(long_contents, 0x18 + 4) != 0xFFFFFFFFu);

  // An empty document.
  CHECK(d.reset() == Status::Ok);
  const std::string empty = write(d);
  CHECK(read_works(view_of(empty), &back) == Status::Ok);
  CHECK(back.paragraph_count() == 1 && back.paragraph(0).size() == 0);
  CHECK(write(back) == empty);
}

// The byte-built files read as libwps reads them (wps2html and wps2raw agreed with each of these, see the top of this file).
void test_fixtures(TestAllocator& a) {
  const std::string wps4_text =
      "[Plain bold italic under struck] {A1 P240} 0-6:s24f1 6-11:Bs24f1 11-18:Is24f1 18-24:Us24f1 24-30:Ss24f1\n"
      "[Red 14 pt Arial \u20AC caf\u00E9 \u201Cquoted\u201D] {L720 F-360 A3 S150} 0-38:s28f0cFF0000\n"
      "[Tab\there\u2028line nb\u2011hyphen nb\u00A0space softhyphen] {A2 S200} 0-48:s22f1\n"
      "[Bullet item] {L720 *} 0-11:s22f1\n"
      "[After a page break] {L1440 F720 B} 0-18:s22f1\n"
      "[Mono teal] {} 0-9:BIs20f2c008080\n";
  const std::string wps8_lists =
      "[Numbered] {L360 #} 0-8:s24f1\n"
      "[Lettered] {L360 #} 0-8:s24f1\n"
      "[Roman] {L1080 #} 0-5:s24f1\n"
      "[Bracket] {#} 0-7:s24f1\n"
      "[Bullet] {} 0-6:s24f1\n"
      "[Bullet char] {L360 F-360} 0-11:s24f1\n"
      "[Notehere fieldhere obj end] {A3 S150 P120} 0-26:s24f1\n"
      "[nb\u2011hyphen nb\u00A0space tab\tline\u2028break \U0001F600 \U0001D11E] {L2880 A2} 0-5:s24f1 5-16:BIUSs18f0cFF0000 16-48:s24f1\n"
      "[After page] {A1 B} 0-10:s20f2c204080\n"
      "[column] {A1 B} 0-6:s20f2c204080\n";
  // (the table's cells in reading order, a paragraph each, and the text box first on its page)
  const std::string box = "[Box line one] {L720} 0-12:Is20f0cC00000\n"
                          "[Box line two] {L720} 0-12:Is20f0cC00000\n";
  const std::string cells = "[A1] {A1} 0-2:s24f1\n"
                            "[B1 bold] {A3} 0-7:Bs24f1\n"
                            "[A2 two] {A3} 0-6:s24f1\n"
                            "[paras] {A3} 0-5:s24f1\n"
                            "[B2] {A1} 0-2:s24f1\n";
  const std::string stored_cells = "[A1] {A1} 0-2:s24f1\n"
                                   "[B2] {A1} 0-2:s24f1\n"
                                   "[B1 bold] {A3} 0-7:Bs24f1\n"
                                   "[A2 two] {A3} 0-6:s24f1\n"
                                   "[paras] {A3} 0-5:s24f1\n";
  const std::string before = "[Before the table] {} 0-16:s24f1\n", after = "[After the table] {} 0-15:s24f1\n";
  const std::string second = "[Second page] {B} 0-11:s24f1\n";
  const std::vector<std::pair<std::string, std::string>> expected = {
      {"wps8-table.wps", box + before + cells + after + second},
      {"wps8-table-EOBJ.wps", box + before + "[] {} 0-0:s24f1\n" + after + second + stored_cells},
      {"wps8-table-FRAM.wps", before + "[] {} 0-0:s24f1\n" + after + second + stored_cells + box},
      {"wps8-table-MCLD.wps", box + before + stored_cells + after + second},
      {"wps8-table-TCD.wps", box + before + stored_cells + "[] {} 0-0:s24f1\n[] {} 0-0:s24f1\n[] {} 0-0:s24f1\n" + after + second},
      {"wps8-table-page.wps", before + cells + after + "[Box line one] {L720 B} 0-12:Is20f0cC00000\n[Box line two] {L720} 0-12:Is20f0cC00000\n" +
                                  "[Second page] {} 0-11:s24f1\n"},
      {"wps8-table-inline.wps", box + "[Before the table ] {} 0-17:s24f1\n" + cells + "[ and after it] {} 0-13:s24f1\n" + second},
      {"wps4-links.wps", "[A chart ] {} 0-8:s24f1\n"
                         "[include \u226ACHART.WKS\u226B] {} 0-23:s24f1\n"
                         "[ and on] {} 0-7:s24f1\n"
                         "[include \u226APICTURE.PCX\u226B] {} 0-25:s24f1\n"
                         "[] {} 0-0:s24f1\n"
                         "[Range] {} 0-5:s24f1\n"
                         "[include \u226ACHART.WKS\u226B] {} 0-23:s24f1\n"
                         "[] {} 0-0:s24f1\n"
                         "[Not a link xy] {} 0-13:s24f1\n"},
      {"wps4-windows.wps", wps4_text},
      {"wps4-pages-by-hand.wps", wps4_text},
      {"wps4-mn0.wps", wps4_text},
      {"wps4-dos437.wps", "[Caf\u00E9 Stra\u00DFe \u00A2 \u00A3 \u2591\u2592\u2593 \u03B1\u03C0 nb\u00A0space \u00B0] {} 0-30:s24f2 30-47:Bs24f2cFF0000\n"
                          "[Courier PC red] {} 0-14:Bs24f2cFF0000\n"},
      {"wps4-dos850.wps", "[Caf\u00E9 Stra\u00DFe \u00F8 \u00A3 \u2591\u2592\u2593 \u00D3\u00D2 nb\u00A0space \u00B0] {} 0-30:s24f2 30-47:Bs24f2cFF0000\n"
                          "[Courier PC red] {} 0-14:Bs24f2cFF0000\n"},
      {"wps8-works6.wps", wps8_lists},
      {"wps8-works5.wps", wps8_lists},
  };
  const auto files = fixtures();
  CHECK(files.size() == expected.size());
  for (const auto& [name, bytes] : files) {
    Document d(a);
    CHECK(looks_like_works(view_of(bytes)));
    CHECK(read_works(view_of(bytes), &d) == Status::Ok);
    check_document(d);
    bool found = false;
    for (const auto& [expected_name, text] : expected) {
      if (expected_name != name) continue;
      found = true;
      if (dump(d) != text) {
        printf("FAILED %s:\n%s", name.c_str(), dump(d).c_str());
        ++g_failed;
      }
    }
    CHECK(found);
    // What was read writes, and reads back the same.
    Document back(a);
    const std::string written = write(d);
    CHECK(read_works(view_of(written), &back) == Status::Ok);
    CHECK(same_documents(d, back));
  }
}

// Works spreadsheets, databases, Macintosh files and other compound files are refused.
void test_refused(TestAllocator& a) {
  Document d(a);
  auto refused = [&](const std::string& bytes) {
    const Status status = read_works(view_of(bytes), &d);
    return status == Status::InvalidData && d.paragraph_count() == 1 && d.paragraph(0).size() == 0;
  };
  // A Works for DOS spreadsheet (a Lotus-style record stream) and database; a Works 3 spreadsheet.
  CHECK(refused(std::string("\x00\x00\x02\x00\x04\x04", 6) + std::string(300, '\0')));
  CHECK(refused(std::string("\xFF\x54", 2) + std::string(300, '\0')));
  CHECK(refused(std::string("\x20\x54", 2) + std::string(300, '\0')));
  CHECK(!looks_like_works(view_of(std::string("\x00\x00\x02\x00\x04\x04", 6) + std::string(300, '\0'))));
  // A Works 4 database (MN0 beginning 0xFF 0x54), and a Works 4 spreadsheet.
  Wps4 w;
  w.text = "Text\r\n";
  std::string database = wps4(w);
  database[0] = '\xFF';
  database[1] = '\x54';
  CHECK(refused(compound({{"MN0", database}})));
  std::string sheet = database;
  sheet[0] = '\x00';
  sheet[1] = '\x00';
  CHECK(refused(compound({{"MN0", sheet}})));
  // Works 4 for the Macintosh.
  CHECK(refused(compound({{"MN0", wps4(w)}, {"MM", std::string("\x44\x4E\x00\x00", 4)}})));
  // Works 5-9 spreadsheets (WksSSWorkBook), databases and other programs' CONTENTS.
  CHECK(refused(compound({{"WksSSWorkBook", std::string(512, '\0')}})));
  CHECK(!looks_like_works(view_of(compound({{"WksSSWorkBook", std::string(512, '\0')}}))));
  CHECK(refused(compound({{"CONTENTS", "CHNKWDB " + std::string(1024, '\0')}})));
  CHECK(refused(compound({{"WordDocument", std::string(1024, '\0')}})));
  // Not a Works file at all.
  CHECK(refused(""));
  CHECK(refused("{\\rtf1 Hello}"));
  CHECK(!looks_like_works(view_of(std::string("{\\rtf1 Hello}"))));
}

// Damaged files: every truncation and many bit flips read without a fault, and what is read is a valid document.
void test_damage(TestAllocator& a) {
  Document d(a);
  build_sample(&d);
  std::vector<std::pair<std::string, std::string>> files = fixtures();
  files.push_back({"written", write(d)});
  for (const auto& [name, bytes] : files) {
    const uint64_t step = bytes.size() > 8192 ? 7 : 1;
    for (uint64_t length = 0; length < bytes.size(); length += step) {
      Document cut(a);
      if (read_works(view_of(bytes.substr(0, length)), &cut) == Status::Ok) check_document(cut);
      else CHECK(cut.paragraph_count() == 1 && cut.paragraph(0).size() == 0);
    }
    uint32_t seed = 12345;
    for (uint32_t round = 0; round < 3000; ++round) {
      std::string flipped = bytes;
      for (uint32_t k = 0; k < 1 + round % 4; ++k) {
        seed = seed * 1103515245u + 12345u;
        // (most flips go to the CONTENTS header, the index and the formats, where they hurt most)
        const uint64_t at = (round & 1) ? (seed >> 8) % flipped.size() : (seed >> 8) % (flipped.size() < 0x1800 ? flipped.size() : 0x1800);
        flipped[at] = static_cast<char>(flipped[at] ^ (1 << ((seed >> 4) & 7)));
      }
      Document damaged(a);
      if (read_works(view_of(flipped), &damaged) == Status::Ok) check_document(damaged);
    }
  }
}

// Damage inside CONTENTS (the compound file around it intact): cut at many lengths, and bits flipped in the chunks of the Works 5-9
// fixtures (the stories, objects, frames, tables and cell ends among them).
void test_damaged_contents(TestAllocator& a) {
  for (const auto& [name, bytes] : fixtures()) {
    if (name.compare(0, 4, "wps8") != 0) continue;
    const std::string contents = stream_of(bytes, "CONTENTS");
    CHECK(contents.size() > 0x200);
    for (uint64_t length = 0; length < contents.size(); length += 5) {
      Document cut(a);
      if (read_works(view_of(compound({{"CONTENTS", contents.substr(0, length)}})), &cut) == Status::Ok) check_document(cut);
    }
    uint32_t seed = 777;
    for (uint32_t round = 0; round < 2000; ++round) {
      std::string flipped = contents;
      for (uint32_t k = 0; k < 1 + round % 3; ++k) {
        seed = seed * 1103515245u + 12345u;
        // (half the flips in the header and index, half anywhere)
        const uint64_t at = (round & 1) ? (seed >> 8) % flipped.size() : (seed >> 8) % 0x200;
        flipped[at] = static_cast<char>(flipped[at] ^ (1 << ((seed >> 4) & 7)));
      }
      Document damaged(a);
      if (read_works(view_of(compound({{"CONTENTS", flipped}})), &damaged) == Status::Ok) check_document(damaged);
    }
  }
}

// Allocations failing at every point: reading reports OutOfMemory and leaves an empty document, writing leaves nothing; nothing leaks.
void test_starved() {
  std::vector<std::pair<std::string, std::string>> files = fixtures();
  {
    TestAllocator plenty;
    Document d(plenty);
    build_sample(&d);
    files.push_back({"written", write(d)});
  }
  for (const auto& [name, bytes] : files) {
    for (int64_t n = 0;; ++n) {
      TestAllocator a;
      Status status;
      {
        Document d(a);
        a.left = n;
        status = read_works(view_of(bytes), &d);
        a.left = -1;
        if (status != Status::Ok) {
          CHECK(status == Status::OutOfMemory);
          CHECK(d.paragraph_count() <= 1 && (d.paragraph_count() == 0 || d.paragraph(0).size() == 0));
        }
      }
      CHECK(a.live == 0);
      if (status == Status::Ok || n > 100000) break;
    }
  }
  for (int64_t n = 0;; ++n) {
    TestAllocator a;
    Status status;
    {
      Document d(a);
      build_sample(&d);
      ByteBuffer out(a);
      a.left = n;
      status = write_works(d, &out);
      a.left = -1;
      if (status != Status::Ok) CHECK(status == Status::OutOfMemory && out.size() == 0);
    }
    CHECK(a.live == 0);
    if (status == Status::Ok || n > 100000) break;
  }
}

}  // namespace

int main(int argc, char** argv) {
  TestAllocator a;
  if (argc == 3) {
    const std::string command = argv[1];
    if (command == "write") {
      Document d(a);
      build_sample(&d);
      return write_file(argv[2], write(d)) ? 0 : 1;
    }
    if (command == "fixtures") {
      for (const auto& [name, bytes] : fixtures()) CHECK(write_file(std::string(argv[2]) + "/" + name, bytes));
      Document d(a);
      build_sample(&d);
      CHECK(write_file(std::string(argv[2]) + "/written-sample.wps", write(d)));
      build_long(&d, 400);
      CHECK(write_file(std::string(argv[2]) + "/written-long.wps", write(d)));
      return g_failed ? 1 : 0;
    }
    if (command == "json") {
      Document d(a);
      if (std::string(argv[2]) == "sample") build_sample(&d);
      else if (std::string(argv[2]) == "long") build_long(&d, 400);
      else if (read_works(view_of(read_file(argv[2])), &d) != Status::Ok) return 1;
      printf("%s", json_of(d).c_str());
      return 0;
    }
    if (command == "read") {
      const std::string file = read_file(argv[2]);
      Document d(a);
      const Status status = read_works(view_of(file), &d);
      printf("status %d\n", static_cast<int>(status));
      printf("%s", dump(d).c_str());
      return status == Status::Ok ? 0 : 1;
    }
  }
  {
    test_round_trip(a);
    test_fixtures(a);
    test_refused(a);
    test_damage(a);
    test_damaged_contents(a);
  }
  test_starved();
  CHECK(a.live == 0);
  if (g_failed) {
    printf("WorksTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("WorksTest: all checks passed\n");
  return 0;
}
