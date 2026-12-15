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

// Host-side tests for the spreadsheet's file formats: one workbook with every kind of cell written and read back in each format, files written by Gnumeric
// (tests/data/spreadsheet), telling the formats apart, what a format of one sheet leaves out, and damaged files: cut short, with bits flipped, and with the
// memory running out at every point.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <initializer_list>
#include "Spreadsheet/Formats.hpp"

using namespace spreadsheet;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  int64_t left = -1;   // allocations until they fail (-1: never)
  void* allocate(uint64_t size) override {
    if (left == 0) return nullptr;
    if (left > 0) --left;
    void* p = malloc(size);
    live += p != nullptr;
    return p;
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override {
    if (p) --live;
    free(p);
  }
};

static TestAllocator g_pool;   // for what the helpers build

// A file of tests/data/spreadsheet.
struct TestFile {
  explicit TestFile(const char* name) : data(g_pool) {
    char path[256];
    snprintf(path, sizeof path, "tests/data/spreadsheet/%s", name);
    FILE* f = fopen(path, "rb");
    CHECK(f != nullptr);
    if (!f) return;
    uint8_t part[4096];
    for (size_t n; (n = fread(part, 1, sizeof part, f)) > 0;) CHECK(data.append(ConstByteView(part, n)));
    fclose(f);
  }
  ConstByteView view() const { return data.view(); }
  ByteBuffer data;
};

static StringView shown(Sheet& sheet, uint32_t c, uint32_t r) {
  static String out(g_pool);
  CHECK(sheet.display(c, r, &out));
  return out.view();
}

// What the workbook holds, as text to compare: each sheet's name and for each cell what was typed, how it shows and its number format.
static void describe(Workbook& book, String* out) {
  out->clear();
  String name(g_pool);
  for (uint32_t i = 0; i < book.sheet_count(); ++i) {
    Sheet& sheet = book.sheet(i);
    CHECK(out->append("== ") && out->append(book.sheet_name(i)) && out->push_back('\n'));
    for (uint32_t c = 0, r = 0; sheet.next_cell(&c, &r); ++c) {
      Sheet::column_name(c, &name);
      CHECK(out->append(name.view()) && out->append_uint(r + 1) && out->append(" | ") && out->append(sheet.text(c, r)) && out->append(" | ") && out->append(shown(sheet, c, r)) &&
            out->append(" | ") && out->append(book.format(sheet.format(c, r))) && out->push_back('\n'));
    }
  }
}

static bool same(const char* what, StringView got, StringView want) {
  if (got.equals(want)) return true;
  uint64_t at = 0, line = 0;
  while (at < got.size() && at < want.size() && got[at] == want[at]) {
    if (got[at] == '\n') line = at + 1;
    ++at;
  }
  const StringView g = got.substr(line), w = want.substr(line);
  printf("   %s: got  %.*s\n   %s: want %.*s\n", what, static_cast<int>(g.first(g.find('\n') < g.size() ? g.find('\n') : g.size()).size()), g.data(), what,
         static_cast<int>(w.first(w.find('\n') < w.size() ? w.find('\n') : w.size()).size()), w.data());
  return false;
}

static void load_reference(Workbook* book) {
  const TestFile file("reference.xml");
  CHECK(read_workbook(file.view(), FileFormat::ExcelXml, book) == Status::Ok);
}

static const FileFormat kAll[] = {FileFormat::Xlsx, FileFormat::Xlsm, FileFormat::Xltx, FileFormat::Xltm,     FileFormat::Xlsb, FileFormat::Xls, FileFormat::Xlt,  FileFormat::Ods,  FileFormat::Ots,
                                  FileFormat::Fods, FileFormat::ExcelXml, FileFormat::Csv, FileFormat::Tsv, FileFormat::Sylk, FileFormat::Dif, FileFormat::Html, FileFormat::Dbf, FileFormat::Lotus};

static void test_reference() {
  TestAllocator a;
  {
    Workbook book(a);
    load_reference(&book);
    CHECK(book.sheet_count() == 2 && book.sheet_name(0).equals("Data") && book.sheet_name(1).equals("My sheet") && !book.modified());
    Sheet& s = book.sheet(0);
    CHECK(shown(s, 1, 0).equals("Gr\xC3\xBC\xC3\x9F" "e \xE2\x82\xAC") && shown(s, 1, 1).equals("-1,234.50") && shown(s, 2, 1).equals("2024-05-01") && shown(s, 3, 1).equals("12.5%"));
    CHECK(s.text(2, 2).equals("'007") && shown(s, 2, 2).equals("007") && shown(s, 3, 2).equals("#N/A"));
    CHECK(s.text(0, 3).equals("=SUM(A2:A3)") && shown(s, 0, 3).equals("3.5") && s.text(3, 3).equals("='My sheet'!A4&\"-\"&Data!$A$1") && shown(s, 3, 3).equals("x-Name"));
    CHECK(shown(s, 4, 4).equals("ab"));
    // The results follow a change.
    CHECK(s.set_text(0, 1, "10") && shown(s, 0, 3).equals("12"));
    CHECK(book.sheet(1).set_text(0, 3, "y") && shown(s, 3, 3).equals("y-Name"));
  }
  CHECK(a.live == 0);
}

// The formats of whole workbooks bring everything back.
static void test_round_trips() {
  TestAllocator a;
  {
    Workbook book(a);
    load_reference(&book);
    book.set_active(1);
    String want(g_pool), got(g_pool);
    describe(book, &want);
    for (const FileFormat format : kAll) {
      const FormatInfo& info = format_info(format);
      if (!info.many_sheets || !info.keeps_formulas) continue;
      ByteBuffer file(a);
      FileReport report;
      CHECK(write_workbook(book, format, &file, &report) == Status::Ok && file.size() > 0 && report.dropped == 0);
      CHECK(detect_format(a, file.view(), format) == format);
      const FileFormat plain = detect_format(a, file.view(), FileFormat::Csv);   // (whatever it is called; a template is a kind of workbook then)
      CHECK(plain == format || format_info(plain).name.equals("Excel Workbook") || plain == FileFormat::Xls || plain == FileFormat::Ods);
      Workbook back(a);
      CHECK(read_workbook(file.view(), format, &back, &report) == Status::Ok && report.dropped == 0 && !report.extras && !back.modified() && back.active() == 1);
      describe(back, &got);
      const bool equal = same(info.name.data(), got.view(), want.view());
      CHECK(equal);
      CHECK(back.sheet(0).column_width(0) == 160);
    }
  }
  CHECK(a.live == 0);
}

// The formats of one sheet write the active one, with what each can hold.
static void test_single_sheets() {
  TestAllocator a;
  {
    Workbook book(a);
    load_reference(&book);
    for (const FileFormat format : kAll) {
      const FormatInfo& info = format_info(format);
      if (info.many_sheets && info.keeps_formulas) continue;
      ByteBuffer file(a);
      FileReport report;
      CHECK(write_workbook(book, format, &file, &report) == Status::Ok && file.size() > 0);
      CHECK(detect_format(a, file.view(), format) == format);
      Workbook back(a);
      CHECK(read_workbook(file.view(), format, &back) == Status::Ok);
      CHECK(back.sheet_count() == (info.many_sheets ? 2u : 1u));
      Sheet& s = back.sheet(0);
      const uint32_t top = format == FileFormat::Dbf ? 1 : 0;   // (below the names of the fields)
      CHECK(shown(s, 0, top).equals("Name") && shown(s, 2, top).equals("a <b> \"q\"; x") && shown(s, 0, top + 1).equals("1.5") && shown(s, 0, top + 3).equals("3.5") && shown(s, 1, top + 3).equals("big"));
      CHECK(shown(s, 3, top + 3).equals("x-Name"));   // (the other sheet is not there: the result)
      CHECK(s.is_formula(0, top + 3) == info.keeps_formulas);
      if (info.keeps_formulas) CHECK(s.text(0, 3).equals("=SUM(A2:A3)"));
      if (format != FileFormat::Lotus) CHECK(shown(s, 1, top).equals("Gr\xC3\xBC\xC3\x9F" "e \xE2\x82\xAC") && shown(s, 2, top + 1).equals("2024-05-01"));
      CHECK((report.dropped != 0) == (format == FileFormat::Dbf || format == FileFormat::Lotus));   // (errors in the one, the euro sign in the other)
    }
  }
  CHECK(a.live == 0);
}

// Files another program wrote from the same workbook.
static void test_other_writer() {
  TestAllocator a;
  {
    Workbook book(a);
    load_reference(&book);
    String want(g_pool), got(g_pool);
    describe(book, &want);
    static const char* const kWhole[] = {"gnumeric.xlsx", "gnumeric.ods"};
    for (const char* name : kWhole) {
      const TestFile file(name);
      FileFormat format = FileFormat::Csv;
      CHECK(format_for_name(StringView(name), &format) && detect_format(a, file.view(), FileFormat::Csv) == format);
      Workbook other(a);
      FileReport report;
      CHECK(read_workbook(file.view(), format, &other, &report) == Status::Ok && report.dropped == 0 && !report.extras);
      describe(other, &got);
      CHECK(same(name, got.view(), want.view()));
    }
    static const char* const kRest[] = {"gnumeric97.xls", "gnumeric95.xls", "gnumeric.slk", "gnumeric.dif", "gnumeric.html"};
    for (const char* name : kRest) {
      const TestFile file(name);
      FileFormat format = FileFormat::Csv;
      CHECK(format_for_name(StringView(name), &format) && detect_format(a, file.view(), FileFormat::Csv) == format);
      Workbook other(a);
      CHECK(read_workbook(file.view(), format, &other) == Status::Ok);
      Sheet& s = other.sheet(0);
      CHECK(shown(s, 0, 0).equals("Name") && shown(s, 2, 0).equals("a <b> \"q\"; x") && shown(s, 0, 1).equals("1.5") && shown(s, 0, 3).equals("3.5") && shown(s, 2, 3).equals("-0.455"));
      CHECK(shown(s, 3, 3).equals("x-Name") && shown(s, 5, 3).equals("TRUE") && shown(s, 0, 4).equals("6.25") && shown(s, 4, 4).equals("ab") && shown(s, 3, 2).equals("#N/A"));
      if (format == FileFormat::Xls) CHECK(other.sheet_count() == 2 && s.text(2, 3).equals("=$A$2*(1+$A3)%-2^-1") && shown(s, 2, 1).equals("2024-05-01"));
    }
  }
  CHECK(a.live == 0);
}

static void test_names() {
  FileFormat format = FileFormat::Count;
  CHECK(format_for_name("/a/b.XLSX", &format) && format == FileFormat::Xlsx);
  CHECK(format_for_name("x.htm", &format) && format == FileFormat::Html && format_for_name("x.tab", &format) && format == FileFormat::Tsv && format_for_name("x.xlr", &format) && format == FileFormat::Xls);
  CHECK(!format_for_name("/a.xls/b", &format) && !format_for_name("x.docx", &format) && !format_for_name("xlsx", &format) && !format_for_name("x.", &format) && !format_for_name("", &format) && format == FileFormat::Xls);
  TestAllocator a;
  {
    // Text and web pages that are called .xls, as many programs make them.
    CHECK(detect_format(a, StringView("a\tb\n1\t2\n").bytes(), FileFormat::Xls) == FileFormat::Tsv);
    CHECK(detect_format(a, StringView("<html><body><table><tr><td>1</td></tr></table></body></html>").bytes(), FileFormat::Xls) == FileFormat::Html);
    CHECK(detect_format(a, StringView("a,b\n").bytes(), FileFormat::Csv) == FileFormat::Csv && detect_format(a, ConstByteView(), FileFormat::Csv) == FileFormat::Csv);
    // Something else entirely is not shown as text.
    CHECK(detect_format(a, StringView("PK\x03\x04zzzzzzzzzzzzzz").bytes(), FileFormat::Csv) == FileFormat::Xlsx);
    Workbook book(a);
    CHECK(read_workbook(StringView("PK\x03\x04zzzzzzzzzzzzzz").bytes(), FileFormat::Xlsx, &book) == Status::InvalidData && book.sheet_count() == 1);
    for (const FileFormat f : kAll)
      if (f != FileFormat::Csv && f != FileFormat::Tsv && f != FileFormat::Html) CHECK(read_workbook(ConstByteView(), f, &book) == Status::InvalidData && book.sheet_count() == 1 && !book.modified());
    ByteBuffer out(a);
    CHECK(write_workbook(book, FileFormat::Sxc, &out) != Status::Ok && out.size() == 0);
  }
  CHECK(a.live == 0);
}

// An empty workbook, and one whose cells are awkward.
static void test_odd_contents() {
  TestAllocator a;
  {
    for (const FileFormat format : kAll) {
      Workbook empty(a);
      CHECK(empty.add_sheet("") != nullptr);
      ByteBuffer file(a);
      CHECK(write_workbook(empty, format, &file) == Status::Ok);
      Workbook back(a);
      CHECK(read_workbook(file.view(), format, &back) == Status::Ok && back.sheet_count() == 1);
      uint32_t c = 0, r = format == FileFormat::Dbf ? 1 : 0;
      CHECK(!back.sheet(0).next_cell(&c, &r));

      Workbook odd(a);
      CHECK(odd.add_sheet("It's <1> & \"2\"") && odd.add_sheet("\xE6\x97\xA5\xE6\x9C\xAC"));
      Sheet& s = odd.sheet(0);
      CHECK(s.set_text(0, 0, "line\nbreak") && s.set_text(1, 0, " spaces ") && s.set_text(2, 0, "'=not a formula") && s.set_text(3, 0, "]]>&amp;<") && s.set_text(0, 1, "1e300") && s.set_text(1, 1, "-0.1") && s.set_text(2, 1, "123456789.125"));
      CHECK(s.set_text(3, 1, "='\xE6\x97\xA5\xE6\x9C\xAC'!B2+1") && odd.sheet(1).set_text(1, 1, "41"));
      CHECK(write_workbook(odd, format, &file) == Status::Ok && read_workbook(file.view(), format, &back) == Status::Ok);
      Sheet& t = back.sheet(0);
      const uint32_t top = format == FileFormat::Dbf && !shown(t, 0, 0).equals("line\nbreak") ? 1 : 0;
      const FormatInfo& info = format_info(format);
      if (info.many_sheets) CHECK(same(info.name.data(), back.sheet_name(1), odd.sheet_name(1)) && same(info.name.data(), back.sheet_name(0), odd.sheet_name(0)));
      if (format == FileFormat::Dbf) continue;   // (fields of one kind, in fixed widths)
      CHECK(same(info.name.data(), shown(t, 1, top), format == FileFormat::Html ? "spaces" : " spaces ") && same(info.name.data(), shown(t, 3, top), "]]>&amp;<") && same(info.name.data(), shown(t, 3, top + 1), "42"));
      if (format != FileFormat::Lotus) CHECK(same(info.name.data(), shown(t, 0, top), "line\nbreak"));
      if (format != FileFormat::Csv && format != FileFormat::Tsv) CHECK(same(info.name.data(), shown(t, 2, top), "=not a formula") && !t.is_formula(2, top));
      double n = 0;
      CHECK(t.number(0, top + 1, &n) && n > 0.999999999999999e300 && n < 1.000000000000001e300);   // (script::parse_decimal is not exact for exponents like this one)
      CHECK(t.number(1, top + 1, &n) && n == -0.1 && t.number(2, top + 1, &n) && n == 123456789.125);
    }
  }
  CHECK(a.live == 0);
}

// Array formulas that fill several cells: their cells, formulas and values, after a change too.
static void fill_arrays(Sheet& s) {
  for (uint32_t i = 0; i < 6; ++i) CHECK(s.set_text(i % 2, i / 2, i == 0 ? "1" : i == 1 ? "2" : i == 2 ? "3" : i == 3 ? "4" : i == 4 ? "5" : "6"));
  static const struct {
    CellRange cells;
    const char* formula;
  } kArrays[] = {{{3, 0, 5, 3}, "=A1:B3*2"}, {{7, 0, 7, 2}, "=ROW()"}, {{8, 0, 9, 2}, "=COLUMN()"}, {{10, 0, 11, 2}, "=A1:A2"}, {{12, 0, 13, 1}, "=A1:B1&\"x\""}, {{0, 5, 2, 6}, "=TRANSPOSE(A1:B3)"},
                 {{4, 5, 5, 6}, "=RAND()>2"}, {{7, 5, 8, 6}, "=A1:B3"}, {{10, 5, 11, 6}, "=7"}, {{13, 5, 14, 6}, "=Z1:Z2"}};
  for (const auto& entry : kArrays) CHECK(s.set_array(entry.cells, entry.formula));
}

static void describe_arrays(Workbook& book, String* out) {
  describe(book, out);
  Sheet& s = book.sheet(0);
  for (uint32_t c = 0, r = 0; s.next_cell(&c, &r); ++c) {
    CellRange range;
    if (!s.array_at(c, r, &range)) continue;
    CHECK(out->append_uint(c) && out->push_back(',') && out->append_uint(r) && out->push_back(':'));
    for (const uint32_t v : {range.c0, range.r0, range.c1, range.r1}) CHECK(out->push_back(' ') && out->append_uint(v));
    CHECK(out->push_back('\n'));
  }
}

static void test_arrays() {
  TestAllocator a;
  {
    Workbook book(a);
    Sheet& s = *book.add_sheet("Sheet1");
    fill_arrays(s);
    String want(g_pool), got(g_pool), changed(g_pool);
    describe_arrays(book, &want);
    Workbook other(a);
    fill_arrays(*other.add_sheet("Sheet1"));
    CHECK(other.sheet(0).set_text(0, 0, "100"));
    describe_arrays(other, &changed);
    auto equal = [&](const char* what, const String& expected) { return (StringView(what).equals("arrays.slk") && got.view().equals_ignore_case(expected.view())) || same(what, got.view(), expected.view()); };   // (Gnumeric writes "row()" there)
    auto check = [&](const char* what, ConstByteView file, FileFormat format) {
      Workbook back(a);
      FileReport report;
      CHECK(read_workbook(file, format, &back, &report) == Status::Ok && report.dropped == 0 && !back.modified());
      describe_arrays(back, &got);
      CHECK(equal(what, want));
      CHECK(back.sheet(0).set_text(0, 0, "100"));
      describe_arrays(back, &got);
      CHECK(equal(what, changed));
    };
    for (const FileFormat format : {FileFormat::Xlsx, FileFormat::Xlsm, FileFormat::Xlsb, FileFormat::Xls, FileFormat::ExcelXml, FileFormat::Ods, FileFormat::Fods, FileFormat::Sylk}) {
      ByteBuffer file(a);
      FileReport report;
      CHECK(write_workbook(book, format, &file, &report) == Status::Ok && report.dropped == 0);
      check(format_info(format).name.data(), file.view(), format);
    }
    static const char* const kFiles[] = {"arrays.xlsx", "arrays.ods", "arrays97.xls", "arrays95.xls", "arrays.slk"};
    for (const char* name : kFiles) {
      FileFormat format = FileFormat::Csv;
      CHECK(format_for_name(StringView(name), &format));
      check(name, TestFile(name).view(), format);
    }
    // Where there is no place for an array formula, its values are.
    for (const FileFormat format : {FileFormat::Csv, FileFormat::Dif, FileFormat::Html, FileFormat::Lotus}) {
      ByteBuffer file(a);
      Workbook back(a);
      CHECK(write_workbook(book, format, &file) == Status::Ok && read_workbook(file.view(), format, &back) == Status::Ok);
      Sheet& t = back.sheet(0);
      CHECK(shown(t, 4, 2).equals("12") && shown(t, 0, 6).equals("2") && shown(t, 13, 1).equals("2x") && !t.is_formula(3, 0) && !t.is_formula(4, 2));
    }
    // Excel's web pages.
    Workbook page(a);
    CHECK(read_workbook(StringView("<html><body><table><tr><td>4</td><td x:num x:arrayrange=\"B1:B2\" x:fmla=\"{=A1*{1;2}}\">4</td></tr><tr><td></td><td x:num>8</td></tr></table></body></html>").bytes(), FileFormat::Html, &page) == Status::Ok);
    CHECK(page.sheet(0).set_text(0, 0, "5") && shown(page.sheet(0), 1, 1).equals("10") && page.sheet(0).text(1, 1).equals("{=A1*{1;2}}"));

    // An array that goes over the edge of the older format is cut there, and one whose formula the format cannot say leaves its values.
    Workbook far(a);
    Sheet& f = *far.add_sheet("Far");
    CHECK(f.set_array({254, 0, 257, 1}, "=COLUMN()") && f.set_array({0, kRows - 2, 0, kRows - 1}, "=1") && f.set_array({0, 2, 1, 2}, "=[9]Gone!A1") && f.set_array({3, 2, 4, 2}, "=IFERROR(CUBEVALUE(1),2)"));
    ByteBuffer file(a);
    FileReport report;
    Workbook back(a);
    CellRange range;
    CHECK(write_workbook(far, FileFormat::Xls, &file, &report) == Status::Ok && report.dropped == 6 && read_workbook(file.view(), FileFormat::Xls, &back) == Status::Ok);
    CHECK(back.sheet(0).array_at(255, 1, &range) && range == CellRange{254, 0, 255, 1} && shown(back.sheet(0), 255, 1).equals("256") && !back.sheet(0).array_at(1, 2, &range));
    for (const FileFormat format : {FileFormat::Xlsx, FileFormat::Xlsb, FileFormat::ExcelXml, FileFormat::Ods}) {
      CHECK(write_workbook(far, format, &file) == Status::Ok && read_workbook(file.view(), format, &back) == Status::Ok);
      CHECK(back.sheet(0).array_at(0, kRows - 1, &range) && range == CellRange{0, kRows - 2, 0, kRows - 1} && !back.sheet(0).array_at(1, 2, &range) && back.sheet(0).text(4, 2).equals("{=IFERROR(CUBEVALUE(1),2)}"));
    }
    // A name in an array formula stands for what it means to the first cell.
    CHECK(read_workbook(StringView("<?xml version=\"1.0\"?><Workbook xmlns=\"urn:schemas-microsoft-com:office:spreadsheet\" xmlns:ss=\"urn:schemas-microsoft-com:office:spreadsheet\">"
                                   "<Names><NamedRange ss:Name=\"Rates\" ss:RefersTo=\"=S!R1C1:R2C1\"/></Names><Worksheet ss:Name=\"S\"><Table><Row><Cell><Data ss:Type=\"Number\">3</Data></Cell>"
                                   "<Cell ss:ArrayRange=\"RC:R[1]C\" ss:Formula=\"=Rates*RC[-1]\"><Data ss:Type=\"Number\">9</Data></Cell></Row><Row><Cell><Data ss:Type=\"Number\">4</Data></Cell>"
                                   "<Cell><Data ss:Type=\"Number\">12</Data></Cell></Row></Table></Worksheet></Workbook>").bytes(), FileFormat::ExcelXml, &back) == Status::Ok);
    CHECK(back.sheet(0).text(1, 1).equals("{=S!$A$1:$A$2*A1}") && shown(back.sheet(0), 1, 1).equals("12") && back.sheet(0).set_text(0, 0, "5") && shown(back.sheet(0), 1, 1).equals("20"));
  }
  CHECK(a.live == 0);
}

// A file that is cut short or has wrong bits is refused or read as far as it goes: never a crash, a leak or a read outside it (the sanitizers watch).
static void test_damage() {
  TestAllocator a;
  {
    Workbook book(a);
    load_reference(&book);
    uint32_t seed = 12345;
    auto random = [&]() { return seed = seed * 1103515245u + 12345u, (seed >> 8) & 0xFFFFFF; };
    auto damage = [&](ConstByteView file, FileFormat format) {
      for (uint32_t i = 0; i < 60; ++i) {
        ByteBuffer cut(a);   // (a copy of just that size, so that a read past the end shows)
        CHECK(cut.append(file.first(file.size() * i / 60)));
        Workbook back(a);
        (void)read_workbook(cut.view(), detect_format(a, cut.view(), format), &back);
        CHECK(back.sheet_count() >= 1);
      }
      for (uint32_t i = 0; i < 250; ++i) {
        ByteBuffer bad(a);
        CHECK(bad.append(file));
        for (uint32_t k = 0; k <= i % 4; ++k) bad.writable_view()[random() % bad.size()] ^= static_cast<uint8_t>(1u << (random() % 8));
        Workbook back(a);
        if (read_workbook(bad.view(), format, &back) == Status::Ok && i % 8 == 0) {
          String text(g_pool);
          describe(back, &text);
        }
        CHECK(back.sheet_count() >= 1);
      }
    };
    for (const FileFormat format : kAll) {
      ByteBuffer file(a);
      CHECK(write_workbook(book, format, &file) == Status::Ok);
      damage(file.view(), format);
    }
    Workbook arrays(a);
    fill_arrays(*arrays.add_sheet("Sheet1"));
    for (const FileFormat format : {FileFormat::Xls, FileFormat::Fods, FileFormat::ExcelXml, FileFormat::Sylk}) {   // (those that are not packed: damage gets to the cells)
      ByteBuffer file(a);
      CHECK(write_workbook(arrays, format, &file) == Status::Ok);
      damage(file.view(), format);
    }
    damage(TestFile("gnumeric95.xls").view(), FileFormat::Xls);
    damage(TestFile("gnumeric97.xls").view(), FileFormat::Xls);
    damage(TestFile("gnumeric.ods").view(), FileFormat::Ods);
    damage(TestFile("gnumeric.xlsx").view(), FileFormat::Xlsx);
  }
  CHECK(a.live == 0);
}

// Memory that runs out at any point is reported, and nothing is lost or left behind.
static void test_no_memory() {
  for (const FileFormat format : kAll) {
    TestAllocator a;
    {
      Workbook book(a);
      load_reference(&book);
      CHECK(book.sheet(0).set_array({6, 0, 7, 2}, "=A2:A3*{1,2}"));
      ByteBuffer file(a);
      CHECK(write_workbook(book, format, &file) == Status::Ok);
      uint32_t wrong = 0;
      for (int64_t n = 0;; n += 1 + n / 12) {
        ByteBuffer out(a);
        a.left = n;
        const Status status = write_workbook(book, format, &out);
        const bool ran_out = a.left == 0;
        a.left = -1;
        wrong += status == Status::Ok && !same("write", StringView(out.view()).first(64), StringView(file.view()).first(64));
        wrong += status != Status::Ok && out.size() != 0;
        if (!ran_out) break;
      }
      CHECK(wrong == 0);
      for (int64_t n = 0;; n += 1 + n / 12) {
        Workbook back(a);
        a.left = n;
        (void)read_workbook(file.view(), format, &back);
        const bool ran_out = a.left == 0;
        a.left = -1;
        if (!ran_out) break;
      }
    }
    CHECK(a.live == 0);
  }
}

// A result that this program cannot work out any more is not written as an error: the next program works it out.
static void test_unknown_results() {
  TestAllocator a;
  {
    Workbook book(a);
    load_reference(&book);
    Sheet& s = book.sheet(0);
    // A function that is not worked out here, with the result its file has.
    CellContent content;
    content.kind = ValueKind::Number;
    content.number = 4321;
    content.formula = "SUM(CUBEVALUE(A2),1)";
    CHECK(s.load(6, 0, content) && book.finish_loading() && shown(s, 6, 0).equals("4321"));
    CHECK(s.set_text(0, 1, "10") && shown(s, 6, 0).equals("#NAME?") && shown(s, 0, 4).equals("104"));   // (the other is an array formula: it follows)
    ByteBuffer file(a), part(a);
    CHECK(write_workbook(book, FileFormat::Xlsx, &file) == Status::Ok);
    media::MemoryZipSource source(file.view());
    media::ZipReader zip(a, source);
    CHECK(zip.open() && read_part(zip, "xl/worksheets/sheet1.xml", &part));
    const StringView xml(part.view());
    CHECK(!xml.contains("#NAME?") && !xml.contains("4321") && xml.contains("CUBEVALUE") && xml.contains("<v>#DIV/0!</v>") && xml.contains("<v>#N/A</v>") && xml.contains("<v>ab</v>"));
    Workbook back(a);
    CHECK(read_workbook(file.view(), FileFormat::Xlsx, &back) == Status::Ok && back.sheet(0).text(0, 4).equals(book.sheet(0).text(0, 4)));
  }
  CHECK(a.live == 0);
}

int main(int argc, char** argv) {
  if (argc == 3 && strcmp(argv[1], "--write-arrays") == 0) {   // writes the arrays in every format into a folder, for other programs to read
    Workbook book(g_pool);
    fill_arrays(*book.add_sheet("Sheet1"));
    for (const FileFormat format : {FileFormat::Xlsx, FileFormat::Xlsb, FileFormat::Xls, FileFormat::ExcelXml, FileFormat::Ods, FileFormat::Fods, FileFormat::Sylk, FileFormat::Csv}) {
      ByteBuffer file(g_pool);
      CHECK(write_workbook(book, format, &file) == Status::Ok);
      char path[512];
      const StringView extension = format_info(format).extension;
      snprintf(path, sizeof path, "%s/arrays.%.*s", argv[2], static_cast<int>(extension.size()), extension.data());
      FILE* f = fopen(path, "wb");
      CHECK(f != nullptr);
      if (!f) continue;
      CHECK(fwrite(file.view().data(), 1, file.size(), f) == file.size());
      fclose(f);
    }
    return g_failed != 0;
  }
  test_reference();
  test_round_trips();
  test_single_sheets();
  test_other_writer();
  test_arrays();
  test_names();
  test_unknown_results();
  test_odd_contents();
  test_damage();
  test_no_memory();
  if (g_failed) {
    printf("%d checks FAILED\n", g_failed);
    return 1;
  }
  printf("all spreadsheet format tests passed\n");
  return 0;
}
