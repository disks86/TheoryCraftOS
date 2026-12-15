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

// Host-side tests for the spreadsheet model: reading and showing numbers, formulas (operators, references, ranges, arrays, every function, errors, cycles,
// long chains of cells, functions that are not known, damaged formulas, limits, no memory), CSV in and out, and moving the references of a copied formula.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "Spreadsheet/Sheet.hpp"
#include "Spreadsheet/Workbook.hpp"

using namespace spreadsheet;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  int64_t left = -1;   // how many allocations still work (-1: all)
  void* allocate(uint64_t size) override {
    if (left == 0) return nullptr;
    if (left > 0) --left;
    ++live;
    return malloc(size);
  }
  void* allocate_aligned(uint64_t size, uint64_t) override { return allocate(size); }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static TestAllocator g_pool;   // for the strings the helpers build

// How a cell shows, compared with `expected`.
static bool shows(Sheet& s, uint32_t c, uint32_t r, const char* expected) {
  String out(g_pool);
  s.display(c, r, &out);
  const bool same = out.view().size() == strlen(expected) && memcmp(out.c_str(), expected, strlen(expected)) == 0;
  if (!same) printf("   cell %u,%u shows \"%s\", expected \"%s\"\n", c, r, out.c_str(), expected);
  return same;
}

// Types `typed` into A1 and checks how it shows.
static bool formula_shows(const char* typed, const char* expected) {
  TestAllocator a;
  bool ok;
  {
    Sheet s(a);
    s.set_text(0, 0, typed);
    ok = shows(s, 0, 0, expected);
    if (!ok) printf("   (typed %s)\n", typed);
  }
  return ok && a.live == 0;
}

static void test_numbers() {
  CHECK(formula_shows("12", "12"));
  CHECK(formula_shows("-2.5", "-2.5"));
  CHECK(formula_shows(" 7 ", "7"));
  CHECK(formula_shows("1e3", "1000"));
  CHECK(formula_shows("1.50", "1.5"));
  CHECK(formula_shows("abc", "abc"));
  CHECK(formula_shows("12abc", "12abc"));
  CHECK(formula_shows("", ""));
  CHECK(formula_shows("=0.1+0.2", "0.3"));
  CHECK(formula_shows("=1/3", "0.3333333333"));
  CHECK(formula_shows("=2/3", "0.6666666667"));
  CHECK(formula_shows("=1234567.891", "1234567.891"));
  CHECK(formula_shows("=1e20", "1E+20"));
  CHECK(formula_shows("=0.00001", "0.00001"));
  CHECK(formula_shows("=1e-7", "1E-7"));
  CHECK(formula_shows("=123456789012", "123456789012"));
  CHECK(formula_shows("=-0.5", "-0.5"));
  CHECK(formula_shows("=100", "100"));
  CHECK(formula_shows("=0", "0"));
  CHECK(formula_shows("=9.99999999999", "10"));
  double d = 0;
  CHECK(Sheet::parse_number("3.25", &d) && d == 3.25);
  CHECK(!Sheet::parse_number("3.2.5", &d) && !Sheet::parse_number("", &d) && !Sheet::parse_number("-", &d) && !Sheet::parse_number("1e", &d));
}

static void test_operators() {
  CHECK(formula_shows("=1+2*3", "7"));
  CHECK(formula_shows("=(1+2)*3", "9"));
  CHECK(formula_shows("=2^10", "1024"));
  CHECK(formula_shows("=2^-1", "0.5"));
  CHECK(formula_shows("=-2^2", "4"));
  CHECK(formula_shows("=2*3^2", "18"));
  CHECK(formula_shows("=10-4-3", "3"));
  CHECK(formula_shows("=100/10/5", "2"));
  CHECK(formula_shows("= 1 + 2", "3"));
  CHECK(formula_shows("=1/0", "#DIV/0!"));
  CHECK(formula_shows("=\"a\"&\"b\"", "ab"));
  CHECK(formula_shows("=\"x\"&1+2", "x3"));
  CHECK(formula_shows("=\"a\"\"b\"", "a\"b"));
  CHECK(formula_shows("=\"abc\"+1", "#VALUE!"));
  CHECK(formula_shows("=\"4\"+1", "5"));
  CHECK(formula_shows("=1=1", "TRUE"));
  CHECK(formula_shows("=1<>1", "FALSE"));
  CHECK(formula_shows("=2>1", "TRUE"));
  CHECK(formula_shows("=2<=1", "FALSE"));
  CHECK(formula_shows("=\"a\"=\"A\"", "TRUE"));
  CHECK(formula_shows("=\"a\"<\"b\"", "TRUE"));
  CHECK(formula_shows("=1<\"a\"", "TRUE"));
  CHECK(formula_shows("=0.1+0.2=0.3", "TRUE"));
  CHECK(formula_shows("=1+", "#ERR!"));
  CHECK(formula_shows("=(1", "#ERR!"));
  CHECK(formula_shows("=1 2", "#ERR!"));
  CHECK(formula_shows("=\"abc", "#ERR!"));
  CHECK(formula_shows("=FOO(1)", "#NAME?"));
  CHECK(formula_shows("=xyz", "#NAME?"));
  CHECK(formula_shows("=TRUE+TRUE", "2"));
  CHECK(formula_shows("=", "="));   // (a lone equals sign is text)
}

static void test_functions() {
  CHECK(formula_shows("=ABS(-3)", "3"));
  CHECK(formula_shows("=INT(-1.5)", "-2"));
  CHECK(formula_shows("=INT(2.9)", "2"));
  CHECK(formula_shows("=SQRT(16)", "4"));
  CHECK(formula_shows("=SQRT(-1)", "#NUM!"));
  CHECK(formula_shows("=ROUND(2.567,2)", "2.57"));
  CHECK(formula_shows("=ROUND(-2.5,0)", "-3"));
  CHECK(formula_shows("=ROUND(1234,-2)", "1200"));
  CHECK(formula_shows("=MOD(10,3)", "1"));
  CHECK(formula_shows("=MOD(-1,3)", "2"));
  CHECK(formula_shows("=MOD(5,0)", "#DIV/0!"));
  CHECK(formula_shows("=POWER(2,10)", "1024"));
  CHECK(formula_shows("=POWER(2,0.5)", "1.414213562"));
  CHECK(formula_shows("=POWER(-8,3)", "-512"));
  CHECK(formula_shows("=AND(1,1,1)", "TRUE"));
  CHECK(formula_shows("=AND(1,0)", "FALSE"));
  CHECK(formula_shows("=OR(0,0,1)", "TRUE"));
  CHECK(formula_shows("=OR(0,0)", "FALSE"));
  CHECK(formula_shows("=NOT(0)", "TRUE"));
  CHECK(formula_shows("=LEN(\"hello\")", "5"));
  CHECK(formula_shows("=LEN(12345)", "5"));
  CHECK(formula_shows("=IF(1>0,\"yes\",\"no\")", "yes"));
  CHECK(formula_shows("=IF(1<0,\"yes\",\"no\")", "no"));
  CHECK(formula_shows("=IF(1<0,5)", "FALSE"));
  CHECK(formula_shows("=IF(1,5,1/0)", "5"));      // the branch not taken is not worked out
  CHECK(formula_shows("=IF(0,1/0,6)", "6"));
  CHECK(formula_shows("=IF(1/0,1,2)", "#DIV/0!"));
  CHECK(formula_shows("=SUM(1,2,3)", "6"));
  CHECK(formula_shows("=SUM()", "0"));
  CHECK(formula_shows("=MAX(3,9,4)", "9"));
  CHECK(formula_shows("=MIN(3,9,4)", "3"));
  CHECK(formula_shows("=AVERAGE(2,4)", "3"));
  CHECK(formula_shows("=AVERAGE()", "#DIV/0!"));
  CHECK(formula_shows("=COUNT(1,2,\"x\")", "2"));
  CHECK(formula_shows("=sum(1,2)", "3"));        // (names are not case sensitive)
}

static void test_cells() {
  TestAllocator a;
  {
    Sheet s(a);
    s.set_text(0, 0, "5");
    s.set_text(1, 0, "=A1*2");
    CHECK(shows(s, 1, 0, "10"));
    s.set_text(0, 0, "7");                       // a change reaches the cells that read it
    CHECK(shows(s, 1, 0, "14"));
    s.set_text(2, 0, "=B1+A1");                  // and those that read those
    CHECK(shows(s, 2, 0, "21"));
    s.set_text(0, 0, "x");
    CHECK(shows(s, 1, 0, "#VALUE!") && shows(s, 2, 0, "#VALUE!"));
    s.set_text(0, 0, "");
    CHECK(shows(s, 1, 0, "0"));
    double d = 0;
    CHECK(s.number(1, 0, &d) && d == 0);
    CHECK(!s.number(5, 5, &d));

    // Ranges.
    for (uint32_t r = 0; r < 5; ++r) {
      char t[8];
      snprintf(t, sizeof t, "%u", r + 1);
      s.set_text(4, r, t);                       // E1:E5 = 1..5
    }
    s.set_text(4, 5, "text");
    s.set_text(5, 0, "=SUM(E1:E6)");
    s.set_text(5, 1, "=AVERAGE(E1:E5)");
    s.set_text(5, 2, "=MAX(E1:E6)");
    s.set_text(5, 3, "=MIN(E2:E6)");
    s.set_text(5, 4, "=COUNT(E1:E6)");
    s.set_text(5, 5, "=SUM(E5:E1)");           // (corners in any order)
    CHECK(shows(s, 5, 0, "15") && shows(s, 5, 1, "3") && shows(s, 5, 2, "5") && shows(s, 5, 3, "2") && shows(s, 5, 4, "5") && shows(s, 5, 5, "15"));
    s.set_text(4, 2, "=1/0");                    // an error in the range is the result
    CHECK(shows(s, 5, 0, "#DIV/0!"));
    s.set_text(6, 0, "=E1:E2");                  // a range alone is its cell in the formula's row
    CHECK(shows(s, 6, 0, "1"));
    s.set_text(6, 1, "=SUM(F1:F1)");             // sums of sums
    CHECK(shows(s, 6, 1, "#DIV/0!"));

    // Cells that lead back to themselves.
    s.clear();
    s.set_text(0, 0, "=B1");
    s.set_text(1, 0, "=A1+1");
    CHECK(shows(s, 0, 0, "#CYCLE!") && shows(s, 1, 0, "#CYCLE!"));
    s.set_text(2, 0, "=C1");
    CHECK(shows(s, 2, 0, "#CYCLE!"));
    s.set_text(3, 0, "=A1");                     // reads a cycle
    CHECK(shows(s, 3, 0, "#CYCLE!"));
    s.set_text(1, 0, "5");                       // the cycle is broken
    CHECK(shows(s, 0, 0, "5") && shows(s, 1, 0, "5") && shows(s, 3, 0, "5"));

    // The other way round too, and nothing hides it. Cells that read the same cells, in whatever order, are no cycle.
    s.set_text(0, 0, "=IFERROR(B1,1)");
    s.set_text(1, 0, "=A1");
    CHECK(shows(s, 1, 0, "#CYCLE!") && shows(s, 0, 0, "#CYCLE!"));
    s.clear();
    s.set_text(0, 0, "2");
    s.set_text(1, 0, "=A1*2");
    s.set_text(2, 0, "=B1+A1");
    s.set_text(3, 0, "=A1+B1+C1");
    CHECK(shows(s, 3, 0, "12"));
    s.set_text(0, 0, "3");
    s.set_text(4, 0, "=C1+B1+A1");
    CHECK(shows(s, 4, 0, "18"));

    // Each cell sums all those above it, or all those below: neither order makes the work list grow with the square of the cells.
    constexpr uint32_t kSums = 1500;
    s.clear();
    for (uint32_t r = 1; r < kSums; ++r) {
      char t[32];
      snprintf(t, sizeof t, "=MOD(SUM(A$1:A%u),7)", r);
      s.set_text(0, r, t);
      snprintf(t, sizeof t, "=MOD(SUM(B%u:B$%u),7)", r + 1, kSums);
      s.set_text(1, r - 1, t);
    }
    s.set_text(0, 0, "1");
    s.set_text(1, kSums - 1, "1");
    String down(g_pool);
    s.display(0, kSums - 1, &down);
    CHECK(shows(s, 1, 0, down.c_str()) && shows(s, 0, 4, "1") && shows(s, 1, kSums - 5, "1"));

    // A chain of many cells: no recursion, so no stack trouble.
    constexpr uint32_t kChain = 100000;
    s.clear();
    for (uint32_t r = 0; r + 1 < kChain; ++r) {
      char t[16];
      snprintf(t, sizeof t, "=A%u+1", r + 2);
      s.set_text(0, r, t);
    }
    s.set_text(0, kChain - 1, "0");
    CHECK(shows(s, 0, 0, "99999"));
    CHECK(shows(s, 0, 500, "99499"));

    // Outside the sheet.
    CHECK(!s.set_text(kColumns, 0, "x") && !s.set_text(0, kRows, "x"));
    s.clear();
    s.set_text(0, 0, "=XFE1");
    CHECK(shows(s, 0, 0, "#NAME?"));
    s.set_text(0, 0, "=$B$2+B$2+$B2");
    CHECK(shows(s, 0, 0, "0"));
    CHECK(s.modified());
  }
  CHECK(a.live == 0);
}

// A sheet, and the formulas that go into its column Z from the first row on with what they show. The results agree with Gnumeric 1.12 (ssconvert
// --recalc), or with what Excel documents where Gnumeric does not have the function or differs from Excel.
struct Entry {
  const char* first;
  const char* second;
};
static const Entry kData[] = {
    {"A1", "3"}, {"B1", "10"}, {"A2", "1"}, {"B2", "20"}, {"A3", "4"}, {"B3", "30"}, {"A4", "1"}, {"B4", "40"}, {"A5", "5"}, {"B5", "50"}, {"A6", "9"}, {"B6", "60"},
    {"A7", "2"}, {"B7", "70"}, {"A8", "6"}, {"B8", "80"}, {"A9", "5"}, {"B9", "90"}, {"A10", "3"}, {"B10", "100"}, {"C1", "apple"}, {"C2", "banana"},
    {"C3", "cherry"}, {"C4", "Apple pie"}, {"C5", "apricot"}, {"C6", "fig"}, {"C7", "grape"}, {"C9", "date"}, {"C10", "elder"}, {"D1", "45000"}, {"D2", "45037"},
    {"D3", "45074"}, {"D4", "45111"}, {"D5", "45148"}, {"D6", "45185"}, {"D7", "45222"}, {"D8", "45259"}, {"D9", "45296"}, {"D10", "45333"}, {"E1", "TRUE"},
    {"E2", "5"}, {"E3", "'7"}, {"E4", "#N/A"}, {"E5", "#DIV/0!"}, {"E7", "x*y"}, {"F1", "-1000"}, {"F2", "300"}, {"F3", "420"}, {"F4", "680"}, {"F5", "=\"\""},
    {"F6", "=A1*2"}, {"F7", "=1/3"}, {"G1", "45292"}, {"G2", "45350"}, {"G3", "45595"}, {"G4", "45689"}, {"G5", "0.75"}, {"H1", "1"}, {"H2", "2"}, {"H3", "3"},
    {"H4", "4"}, {"I1", "2"}, {"I2", "5"}, {"I3", "7"}, {"I4", "10"}, {"J1", "10"}, {"J2", "20"}, {"J3", "30"}, {"J4", "40"}, {"K1", "a"}, {"L1", "b"}, {"M1", "c"},
    {"K2", "1"}, {"L2", "2"}, {"M2", "3"},
};
static const Entry kResults[] = {
    {"=SUM(A1:A10)", "39"}, {"=COUNT(A1:E10)", "31"}, {"=COUNTA(A1:E10)", "45"}, {"=COUNTA(F5)", "1"}, {"=COUNTBLANK(A1:F10)", "9"},
    {"=COUNTIF(C1:C10,\"a*\")", "3"}, {"=COUNTIF(C1:C10,\"?\??\??\")", "3"}, {"=COUNTIF(C1:C10,\"<>apple\")", "9"}, {"=COUNTIF(C1:C10,\"\")", "1"},
    {"=COUNTIF(C1:C10,\"=\")", "1"}, {"=COUNTIF(C1:C10,\"<>\")", "9"}, {"=COUNTIF(F1:F10,\"\")", "4"}, {"=COUNTIF(F1:F10,\"=\")", "3"},
    {"=COUNTIF(F1:F10,\"<>\")", "7"}, {"=COUNTIF(A1:A10,\">3\")", "5"}, {"=COUNTIF(A1:A10,5)", "2"}, {"=COUNTIF(A1:A10,\"=5\")", "2"},
    {"=COUNTIF(A1:A10,\"<>5\")", "8"}, {"=COUNTIF(E1:E8,TRUE)", "1"}, {"=COUNTIF(E1:E8,7)", "1"}, {"=COUNTIF(E1:E8,\"#N/A\")", "1"},
    {"=COUNTIF(E1:E8,\"x~*y\")", "1"}, {"=COUNTIF(C1:C10,\">b\")", "6"}, {"=COUNTIF(C1:C10,\"<=cherry\")", "5"}, {"=COUNTIFS(A1:A10,\">2\",B1:B10,\"<70\")", "4"},
    {"=COUNTIFS(A:A,\">2\",B:B,\"<70\")", "4"}, {"=COUNTIFS(A:A,\"\",B:B,\"\")", "1048566"}, {"=SUMIF(A1:A10,\">3\")", "29"},
    {"=SUMIF(A1:A10,\">3\",B1:B10)", "310"}, {"=SUMIF(A1:A10,\">3\",B1)", "310"}, {"=SUMIF(C:C,\"a*\",B:B)", "100"},
    {"=SUMIFS(B1:B10,A1:A10,\">2\",C1:C10,\"a*\")", "60"}, {"=SUMIFS(B1:B10,A1:A9,\">2\")", "#VALUE!"}, {"=AVERAGEIF(A1:A10,\">3\")", "5.8"},
    {"=AVERAGEIF(A1:A10,\">30\")", "#DIV/0!"}, {"=AVERAGEIFS(B1:B10,A1:A10,\">2\",B1:B10,\"<90\")", "46"}, {"=MAXIFS(B1:B10,A1:A10,\"<4\")", "100"},
    {"=MINIFS(B1:B10,A1:A10,\">4\")", "50"}, {"=VLOOKUP(50,B1:D10,3)", "45148"}, {"=VLOOKUP(55,B1:D10,3)", "45148"}, {"=VLOOKUP(55,B1:D10,3,FALSE)", "#N/A"},
    {"=VLOOKUP(5,B1:D10,3)", "#N/A"}, {"=VLOOKUP(50,B1:D10,4)", "#REF!"}, {"=VLOOKUP(50,B1:D10,0)", "#VALUE!"}, {"=VLOOKUP(\"CHERRY\",C1:D10,2,FALSE)", "45074"},
    {"=VLOOKUP(\"gr*\",C1:D10,2,FALSE)", "45222"}, {"=VLOOKUP(\"gr*\",C1:D10,2,)", "45222"}, {"=HLOOKUP(\"b\",K1:M2,2,FALSE)", "2"},
    {"=HLOOKUP(\"b\",K1:M2,2)", "2"}, {"=HLOOKUP(\"z\",K1:M2,2,0)", "#N/A"}, {"=LOOKUP(35,B1:B10,D1:D10)", "45074"}, {"=LOOKUP(35,J1:J4)", "30"},
    {"=LOOKUP(\"b\",K1:M2)", "2"}, {"=LOOKUP(2,1/(A1:A10=5),B1:B10)", "90"}, {"=XLOOKUP(5,A1:A10,B1:B10)", "50"}, {"=XLOOKUP(5,A1:A10,B1:B10,,0,-1)", "90"},
    {"=XLOOKUP(7,A1:A10,B1:B10,\"none\")", "none"}, {"=XLOOKUP(7,A1:A10,B1:B10,\"none\",-1)", "80"}, {"=XLOOKUP(7,A1:A10,B1:B10,\"none\",1)", "60"},
    {"=SUM(XLOOKUP(5,A1:A10,B1:D10))", "45198"}, {"=XLOOKUP(\"gr*\",C1:C10,B1:B10,\"no\",2)", "70"}, {"=XMATCH(5,A1:A10)", "5"}, {"=MATCH(5,A1:A10,0)", "5"},
    {"=MATCH(35,B1:B10)", "3"}, {"=MATCH(35,B1:B10,1)", "3"}, {"=MATCH(5,B1:B10,1)", "#N/A"}, {"=MATCH(\"c*\",C1:C10,0)", "3"}, {"=MATCH(3,{9,7,5,3,1},-1)", "4"},
    {"=MATCH(4,{9,7,5,3,1},-1)", "3"}, {"=MATCH(4,A1:B10,0)", "#N/A"}, {"=INDEX(A1:D10,2,3)", "banana"}, {"=INDEX(A1:A10,3)", "4"}, {"=INDEX(K1:M2,2,3)", "3"},
    {"=INDEX(K2:M2,3)", "3"}, {"=SUM(INDEX(A1:B10,0,2))", "550"}, {"=SUM(INDEX(A1:B10,2,0))", "21"}, {"=INDEX(A1:D10,11,1)", "#REF!"},
    {"=SUM(A1:INDEX(A1:A10,3))", "8"}, {"=INDEX({1,2;3,4},2,1)", "3"}, {"=INDEX((A1:A3,B1:B3),2,1,2)", "20"}, {"=CHOOSE(2,\"a\",\"b\",\"c\")", "b"},
    {"=CHOOSE(4,\"a\",\"b\",\"c\")", "#VALUE!"}, {"=SUM(CHOOSE(2,A1:A3,B1:B3))", "60"}, {"=VLOOKUP(\"fig\",CHOOSE({1,2},C1:C10,A1:A10),2,FALSE)", "9"},
    {"=SUM(OFFSET(A1,1,0,3,1))", "6"}, {"=OFFSET(A1,2,1)", "30"}, {"=OFFSET(A1,-1,0)", "#REF!"}, {"=SUM(OFFSET(A5,0,0,-3,2))", "130"},
    {"=IFERROR(1/0,\"oops\")", "oops"}, {"=IFERROR(5,\"oops\")", "5"}, {"=IFERROR(NA(),\"oops\")", "oops"}, {"=IFNA(NA(),\"oops\")", "oops"},
    {"=IFNA(1/0,\"oops\")", "#DIV/0!"}, {"=IFS(A1>5,\"big\",A1>2,\"mid\",TRUE,\"small\")", "mid"}, {"=IFS(FALSE,1)", "#N/A"},
    {"=SWITCH(3,1,\"one\",3,\"three\",\"other\")", "three"}, {"=SWITCH(4,1,\"one\",3,\"three\",\"other\")", "other"}, {"=SWITCH(4,1,\"one\",3,\"three\")", "#N/A"},
    {"=SUMPRODUCT(A1:A10,B1:B10)", "2370"}, {"=SUMPRODUCT((A1:A10>3)*B1:B10)", "310"}, {"=SUMPRODUCT((C1:C10=\"fig\")*(A1:A10))", "9"},
    {"=SUMPRODUCT(A1:A10,B1:B9)", "#VALUE!"}, {"=SUMPRODUCT(--(A1:A10>3))", "5"}, {"=SUMPRODUCT(A:A,B:B)", "2370"}, {"=CONCATENATE(\"a\",1,TRUE)", "a1TRUE"},
    {"=CONCAT(K1:M2)", "abc123"}, {"=CONCAT(\"a\",B1:B3)", "a102030"},
    {"=TEXTJOIN(\",\",TRUE,C1:C10)", "apple,banana,cherry,Apple pie,apricot,fig,grape,date,elder"},
    {"=TEXTJOIN(\",\",FALSE,C1:C10)", "apple,banana,cherry,Apple pie,apricot,fig,grape,,date,elder"}, {"=TEXTJOIN(\"-\",TRUE,\"a\",\"\",\"b\")", "a-b"},
    {"=LEFT(\"hello\")", "h"}, {"=LEFT(\"hello\",3)", "hel"}, {"=LEFT(\"hello\",0)", ""}, {"=LEFT(\"hello\",-1)", "#VALUE!"}, {"=LEFT(\"héllo\",2)", "hé"},
    {"=RIGHT(\"hello\",3)", "llo"}, {"=RIGHT(\"hello\",9)", "hello"}, {"=MID(\"hello\",2,3)", "ell"}, {"=MID(\"hello\",9,3)", ""},
    {"=MID(\"hello\",0,3)", "#VALUE!"}, {"=MID(\"hello\",2,-1)", "#VALUE!"}, {"=FIND(\"l\",\"hello\")", "3"}, {"=FIND(\"l\",\"hello\",4)", "4"},
    {"=FIND(\"z\",\"hello\")", "#VALUE!"}, {"=FIND(\"\",\"hello\")", "1"}, {"=FIND(\"L\",\"hello\")", "#VALUE!"}, {"=FIND(\"o\",\"hello\",6)", "#VALUE!"},
    {"=FIND(\"o\",\"hello\",7)", "#VALUE!"}, {"=SEARCH(\"L\",\"hello\")", "3"}, {"=SEARCH(\"l?o\",\"hello\")", "3"}, {"=SEARCH(\"h*o\",\"hello\")", "1"},
    {"=SEARCH(\"~?\",\"what?\")", "5"}, {"=SUBSTITUTE(\"banana\",\"a\",\"o\")", "bonono"}, {"=SUBSTITUTE(\"banana\",\"a\",\"o\",2)", "banona"},
    {"=SUBSTITUTE(\"banana\",\"a\",\"o\",0)", "#VALUE!"}, {"=SUBSTITUTE(\"banana\",\"\",\"o\")", "banana"}, {"=TRIM(\"  a   b  \")", "a b"},
    {"=UPPER(\"straße é\")", "STRAßE É"}, {"=LOWER(\"ÀB\")", "àb"}, {"=PROPER(\"hello wORLD o'neil 2nd\")", "Hello World O'Neil 2Nd"},
    {"=TEXT(1234.567,\"#,##0.00\")", "1,234.57"}, {"=TEXT(0.256,\"0.0%\")", "25.6%"}, {"=TEXT(45000,\"yyyy-mm-dd\")", "2023-03-15"},
    {"=TEXT(45000.5,\"dddd, mmmm d, yyyy h:mm AM/PM\")", "Wednesday, March 15, 2023 12:00 PM"}, {"=TEXT(\"abc\",\"0.00\")", "abc"}, {"=TEXT(5,\"\")", ""},
    {"=TEXT(-5,\"0;(0)\")", "(5)"}, {"=TEXT(1234567,\"0.00E+00\")", "1.23E+06"}, {"=TEXT(1/3,\"General\")", "0.333333333333333"}, {"=VALUE(\"12.5\")", "12.5"},
    {"=VALUE(\"1,234.5\")", "1234.5"}, {"=VALUE(\"$12\")", "12"}, {"=VALUE(\"12%\")", "0.12"}, {"=VALUE(\"abc\")", "#VALUE!"}, {"=VALUE(\"2024-05-01\")", "45413"},
    {"=VALUE(\"5/1/2024\")", "45413"}, {"=VALUE(\"12:30\")", "0.5208333333"}, {"=VALUE(\"1-May-2024\")", "45413"}, {"=VALUE(\"\")", "#VALUE!"}, {"=\"5\"+1", "6"},
    {"=\"12%\"+1", "1.12"}, {"=1/3&\"\"", "0.333333333333333"}, {"=1e20&\"\"", "1E+20"}, {"=0.1+0.2&\"\"", "0.3"}, {"=123456789012&\"\"", "123456789012"},
    {"=0.0001&\"\"", "0.0001"}, {"=0.00001&\"\"", "0.00001"}, {"=LEN(1/3)", "17"}, {"=EXACT(\"a\",\"A\")", "FALSE"}, {"=REPT(\"ab\",3)", "ababab"},
    {"=REPT(\"ab\",-1)", "#VALUE!"}, {"=REPLACE(\"hello\",2,3,\"XY\")", "hXYo"}, {"=CHAR(65)", "A"}, {"=CODE(\"A\")", "65"}, {"=CODE(\"é\")", "233"},
    {"=FIXED(1234.567)", "1,234.57"}, {"=FIXED(1234.567,1,TRUE)", "1234.6"}, {"=FIXED(-1234.567,-2)", "-1,200"}, {"=DOLLAR(-1234.567)", "($1,234.57)"},
    {"=T(\"x\")&T(5)", "x"}, {"=N(\"x\")+N(5)+N(TRUE)", "6"}, {"=CLEAN(\"a\"&CHAR(7)&\"b\")", "ab"}, {"=UNICHAR(8364)", "€"}, {"=UNICODE(\"€\")", "8364"},
    {"=NUMBERVALUE(\"1.234,5\",\",\",\".\")", "1234.5"}, {"=NUMBERVALUE(\"5 %\")", "0.05"}, {"=DATE(2024,2,30)", "45352"}, {"=DATE(2024,14,1)", "45689"},
    {"=DATE(2024,0,1)", "45261"}, {"=DATE(24,1,1)", "8767"}, {"=DATE(2024,1,-5)", "45286"}, {"=DATE(-1,1,1)", "#NUM!"}, {"=YEAR(45000)", "2023"},
    {"=MONTH(45000)", "3"}, {"=DAY(45000)", "15"}, {"=YEAR(-1)", "#NUM!"}, {"=YEAR(\"2024-05-01\")", "2024"}, {"=WEEKDAY(45000)", "4"}, {"=WEEKDAY(45000,2)", "3"},
    {"=WEEKDAY(45000,3)", "2"}, {"=WEEKDAY(45000,14)", "7"}, {"=WEEKDAY(45000,9)", "#NUM!"}, {"=EDATE(45322,1)", "45351"}, {"=EDATE(45322,-11)", "44985"},
    {"=EOMONTH(45322,1)", "45351"}, {"=EOMONTH(45000,0)", "45016"}, {"=DATEDIF(45000,45689,\"Y\")", "1"}, {"=DATEDIF(45000,45689,\"M\")", "22"},
    {"=DATEDIF(45000,45689,\"D\")", "689"}, {"=DATEDIF(45000,45689,\"MD\")", "17"}, {"=DATEDIF(45000,45689,\"YM\")", "10"}, {"=DATEDIF(45000,45689,\"YD\")", "323"},
    {"=DATEDIF(45689,45000,\"D\")", "#NUM!"}, {"=DATEDIF(45322,45351,\"MD\")", "29"}, {"=NETWORKDAYS(G1,G2)", "43"}, {"=NETWORKDAYS(G2,G1)", "-43"},
    {"=NETWORKDAYS(G1,G2,G1:G2)", "41"}, {"=NETWORKDAYS.INTL(G1,G2,11)", "51"}, {"=NETWORKDAYS.INTL(G1,G2,\"0000011\")", "43"}, {"=WORKDAY(G1,10)", "45306"},
    {"=WORKDAY(G1,-10)", "45278"}, {"=WORKDAY(G1,10,45293)", "45307"}, {"=TIME(12,30,45)", "0.5213541667"}, {"=TIME(25,0,0)", "0.04166666667"},
    {"=HOUR(0.75)", "18"}, {"=MINUTE(0.7512)", "1"}, {"=SECOND(0.7512345)", "47"}, {"=DATEVALUE(\"2024-05-01\")", "45413"},
    {"=TIMEVALUE(\"12:30 PM\")", "0.5208333333"}, {"=DAYS(45100,45000)", "100"}, {"=DAYS360(45000,45400)", "393"}, {"=DAYS360(45322,45382,TRUE)", "60"},
    {"=WEEKNUM(45000)", "11"}, {"=WEEKNUM(45000,2)", "12"}, {"=WEEKNUM(45292,21)", "1"}, {"=ISOWEEKNUM(44562)", "52"}, {"=YEARFRAC(G1,G4)", "1.083333333"},
    {"=YEARFRAC(G1,G4,1)", "1.086183311"}, {"=YEARFRAC(G1,G2,1)", "0.1584699454"}, {"=YEARFRAC(G1,G4,2)", "1.102777778"}, {"=YEARFRAC(G1,G4,3)", "1.087671233"},
    {"=YEARFRAC(G1,G4,4)", "1.083333333"}, {"=ROUND(2.675,2)", "2.68"}, {"=ROUND(1.005,2)", "1.01"}, {"=ROUND(-2.5,0)", "-3"}, {"=ROUND(1250,-2)", "1300"},
    {"=ROUND(1234.5678,20)", "1234.5678"}, {"=ROUNDUP(3.2,0)", "4"}, {"=ROUNDUP(-3.2,0)", "-4"}, {"=ROUNDUP(31415.92654,-2)", "31500"}, {"=ROUNDUP(3.2,1)", "3.2"},
    {"=ROUNDDOWN(3.99,0)", "3"}, {"=ROUNDDOWN(-3.99,1)", "-3.9"}, {"=TRUNC(8.9)", "8"}, {"=TRUNC(-8.9)", "-8"}, {"=TRUNC(0.29,2)", "0.29"}, {"=MROUND(10,3)", "9"},
    {"=MROUND(-10,-3)", "-9"}, {"=MROUND(5,-2)", "#NUM!"}, {"=MROUND(1.3,0.2)", "1.4"}, {"=CEILING(2.5,1)", "3"}, {"=CEILING(-2.5,-2)", "-4"},
    {"=CEILING(-2.5,2)", "-2"}, {"=CEILING(0.234,0.01)", "0.24"}, {"=CEILING(6.31,0.01)", "6.31"}, {"=FLOOR(3.7,2)", "2"}, {"=FLOOR(-2.5,-2)", "-2"},
    {"=FLOOR(1.58,0.1)", "1.5"}, {"=CEILING.MATH(6.3,5)", "10"}, {"=CEILING.MATH(-8.1,2)", "-8"}, {"=CEILING.MATH(-5.5,2,-1)", "-6"}, {"=FLOOR.MATH(-8.1,2)", "-10"},
    {"=FLOOR.MATH(-5.5,2,-1)", "-4"}, {"=EVEN(1.5)", "2"}, {"=EVEN(-1)", "-2"}, {"=ODD(1.5)", "3"}, {"=ODD(0)", "1"}, {"=ODD(-2)", "-3"}, {"=INT(-8.9)", "-9"},
    {"=MOD(-3,2)", "1"}, {"=MOD(3,-2)", "-1"}, {"=MOD(5.5,1.5)", "1"}, {"=QUOTIENT(-10,3)", "-3"}, {"=2^0.5", "1.414213562"}, {"=8^(1/3)", "2"}, {"=0^0", "#NUM!"},
    {"=(-8)^(1/3)", "#NUM!"}, {"=2^-3", "0.125"}, {"=POWER(5,3)", "125"}, {"=10^308*10", "#NUM!"}, {"=SQRT(2)", "1.414213562"}, {"=SQRTPI(2)", "2.506628275"},
    {"=EXP(1)", "2.718281828"}, {"=EXP(-30)", "9.357622969E-14"}, {"=EXP(700)", "1.014232055E+304"}, {"=EXP(710)", "#NUM!"}, {"=LN(86)", "4.454347296"},
    {"=LN(0)", "#NUM!"}, {"=LOG(8,2)", "3"}, {"=LOG(100)", "2"}, {"=LOG10(86)", "1.934498451"}, {"=LOG10(1000)", "3"}, {"=LOG(5,1)", "#DIV/0!"},
    {"=PI()", "3.141592654"}, {"=FACT(5)", "120"}, {"=FACT(170)", "7.257415615E+306"}, {"=FACT(-1)", "#NUM!"}, {"=FACTDOUBLE(7)", "105"}, {"=COMBIN(8,2)", "28"},
    {"=COMBIN(50,25)", "126410606437752"}, {"=COMBINA(4,3)", "20"}, {"=PERMUT(100,3)", "970200"}, {"=GCD(24,36,60)", "12"}, {"=LCM(5,2,8)", "40"},
    {"=LCM(0,4)", "0"}, {"=SIN(1)", "0.8414709848"}, {"=COS(1)", "0.5403023059"}, {"=TAN(1)", "1.557407725"}, {"=ASIN(0.5)", "0.5235987756"},
    {"=ACOS(0.5)", "1.047197551"}, {"=ACOS(-1)", "3.141592654"}, {"=ATAN(1)", "0.7853981634"}, {"=ATAN(5)", "1.373400767"}, {"=ATAN2(1,1)", "0.7853981634"},
    {"=ATAN2(-1,-1)", "-2.35619449"}, {"=ATAN2(0,0)", "#DIV/0!"}, {"=SINH(1)", "1.175201194"}, {"=COSH(4)", "27.30823284"}, {"=TANH(0.5)", "0.4621171573"},
    {"=ASINH(1)", "0.881373587"}, {"=ASINH(-10)", "-2.99822295"}, {"=ACOSH(10)", "2.993222846"}, {"=ACOSH(1.0001)", "0.01414201778"},
    {"=ATANH(0.76159416)", "1.00000001"}, {"=SINH(0.001)", "0.001000000167"}, {"=RADIANS(270)", "4.71238898"}, {"=DEGREES(PI())", "180"}, {"=SIGN(-3)", "-1"},
    {"=ISEVEN(2.9)", "TRUE"}, {"=ISODD(-1)", "TRUE"}, {"=PRODUCT(A1:A5)", "60"}, {"=PRODUCT(C1:C2)", "0"}, {"=SUMSQ(3,4)", "25"},
    {"=SUMX2MY2(A1:A5,B1:B5)", "-5448"}, {"=SUMX2PY2(A1:A5,B1:B5)", "5552"}, {"=SUMXMY2(A1:A5,B1:B5)", "4632"},
    {"=MDETERM({1,3,8,5;1,3,6,1;1,1,1,0;7,3,10,2})", "88"}, {"=SUM(MINVERSE({4,-1;2,0}))", "1.5"}, {"=INDEX(MMULT({1,3;7,2},{2,0;0,2}),2,1)", "14"},
    {"=SUM(TRANSPOSE(A1:B10))", "589"}, {"=STDEV(A1:A10)", "2.469817807"}, {"=STDEVP(A1:A10)", "2.343074903"}, {"=VAR(A1:A10)", "6.1"}, {"=VAR.P(A1:A10)", "5.49"},
    {"=STDEV(5)", "#DIV/0!"}, {"=AVERAGEA(A1:C3)", "7.555555556"}, {"=MAXA(E1:E3)", "5"}, {"=STDEVA(E1:E3)", "2.645751311"}, {"=MEDIAN(A1:A10)", "3.5"},
    {"=MEDIAN(A1:A9)", "4"}, {"=MODE(A1:A10)", "3"}, {"=MODE(1,2,3)", "#N/A"}, {"=LARGE(A1:A10,2)", "6"}, {"=SMALL(A1:A10,3)", "2"}, {"=LARGE(A1:A10,11)", "#NUM!"},
    {"=SUM(LARGE(A1:A10,{1,2,3}))", "20"}, {"=RANK(5,A1:A10)", "3"}, {"=RANK(5,A1:A10,1)", "7"}, {"=RANK.AVG(5,A1:A10)", "3.5"}, {"=RANK(8,A1:A10)", "#N/A"},
    {"=PERCENTILE(A1:A10,0.3)", "2.7"}, {"=PERCENTILE.EXC(A1:A10,0.3)", "2.3"}, {"=QUARTILE(A1:A10,1)", "2.25"}, {"=QUARTILE.EXC(A1:A10,3)", "5.25"},
    {"=PERCENTRANK(A1:A10,4)", "0.555"}, {"=PERCENTRANK(A1:A10,4.5)", "0.611"}, {"=TRIMMEAN(A1:A10,0.2)", "3.625"}, {"=GEOMEAN(A1:A10)", "3.153309698"},
    {"=HARMEAN(A1:A10)", "2.442333786"}, {"=AVEDEV(A1:A10)", "1.9"}, {"=DEVSQ(A1:A10)", "54.9"}, {"=SKEW(A1:A10)", "0.8064575747"},
    {"=KURT(A1:A10)", "0.6739099832"}, {"=SKEW.P(A1:A10)", "0.6800647393"}, {"=CORREL(H1:H4,I1:I4)", "0.9970544855"}, {"=RSQ(H1:H4,I1:I4)", "0.9941176471"},
    {"=COVAR(H1:H4,I1:I4)", "3.25"}, {"=COVARIANCE.S(H1:H4,I1:I4)", "4.333333333"}, {"=SLOPE(I1:I4,H1:H4)", "2.6"}, {"=INTERCEPT(I1:I4,H1:H4)", "-0.5"},
    {"=STEYX(I1:I4,H1:H4)", "0.316227766"}, {"=FORECAST(5,I1:I4,H1:H4)", "12.5"}, {"=SUM(FREQUENCY(A1:A10,{2,5})*{1;10;100})", "253"},
    {"=INDEX(FREQUENCY(A1:A10,{2,5}),2)", "5"}, {"=STANDARDIZE(42,40,1.5)", "1.333333333"}, {"=SUBTOTAL(9,A1:A10)", "39"}, {"=SUBTOTAL(1,A1:A10)", "3.9"},
    {"=SUBTOTAL(103,A1:C10)", "29"}, {"=SUBTOTAL(7,A1:A10)", "2.469817807"}, {"=PMT(0.08/12,10,10000)", "-1037.032089"},
    {"=PMT(0.08/12,10,10000,0,1)", "-1030.164327"}, {"=PMT(0,10,1000)", "-100"}, {"=PMT(0.06/12,216,0,50000)", "-129.0811609"},
    {"=PV(0.08/12,240,500)", "-59777.14585"}, {"=PV(0.05,10,0,-1000)", "613.9132535"}, {"=FV(0.06/12,10,-200,-500,1)", "2581.403374"}, {"=FV(0,10,-200)", "2000"},
    {"=NPER(0.12/12,-100,-1000,10000,1)", "59.67386567"}, {"=NPER(0.01,-100,-1000)", "-9.57859404"}, {"=RATE(48,-200,8000)", "0.007701472488"},
    {"=RATE(10,-100,1000)", "0"}, {"=RATE(360,-1000,200000)", "0.003655927952"}, {"=NPV(0.1,-10000,3000,4200,6800)", "1188.443412"},
    {"=NPV(0.08,F2:F4)+F1", "177.6660062"}, {"=IRR(F1:F4)", "0.1634056007"}, {"=IRR(F1:F4,-0.1)", "0.1634056007"}, {"=IRR(F2:F4)", "#NUM!"},
    {"=IRR({-70000,12000,15000,18000,21000})", "-0.02124484827"}, {"=MIRR({-120000,39000,30000,21000,37000,46000},0.1,0.12)", "0.1260941304"},
    {"=IPMT(0.1/12,1,36,8000)", "-66.66666667"}, {"=IPMT(0.1,3,3,8000)", "-292.4471299"}, {"=PPMT(0.1/12,1,24,2000)", "-75.62318601"},
    {"=PPMT(0.08,10,10,200000)", "-27598.05346"}, {"=IPMT(0.1/12,2,36,8000,0,1)", "-64.53329892"}, {"=CUMIPMT(0.09/12,360,125000,13,24,0)", "-11135.23213"},
    {"=CUMPRINC(0.09/12,360,125000,13,24,0)", "-934.1071234"}, {"=XNPV(0.09,F1:F4,G1:G4)", "306.080447"}, {"=XIRR(F1:F4,G1:G4)", "0.5374278478"},
    {"=SLN(30000,7500,10)", "2250"}, {"=SYD(30000,7500,10,1)", "4090.909091"}, {"=DB(1000000,100000,6,1,7)", "186083.3333"},
    {"=DB(1000000,100000,6,7,7)", "15845.09847"}, {"=DDB(2400,300,10,1)", "480"}, {"=DDB(2400,300,10,10)", "22.1225472"}, {"=DDB(2400,300,10,2,1.5)", "306"},
    {"=EFFECT(0.0525,4)", "0.05354266737"}, {"=NOMINAL(0.053543,4)", "0.05250031987"}, {"=RRI(96,10000,11000)", "0.0009933073763"},
    {"=PDURATION(0.025,2000,2200)", "3.859866163"}, {"=ISPMT(0.1/12,1,36,8000000)", "-64814.81481"}, {"=FVSCHEDULE(1,{0.09,0.11,0.1})", "1.33089"},
    {"=SUM({1,2;3,4})", "10"}, {"=SUM({1,2;3,4}*2)", "20"}, {"=SUM((A1:A3,C1:C3,B2))", "28"}, {"=SUM((A1:A5 A3:B4))", "5"}, {"=SUM(A1:A2 B1:B2)", "#NULL!"},
    {"=AREAS((A1:A3,C1:C3))", "2"}, {"{=SUM(A1:A3*B1:B3)}", "170"}, {"{=SUM(IF(A1:A10>3,B1:B10))}", "310"}, {"{=SUM(IF(A1:A10>3,B1:B10,1))}", "315"},
    {"{=MAX(LEN(C1:C10))}", "9"}, {"{=SUM(1/COUNTIF(A1:A10,A1:A10))}", "7"}, {"{=INDEX(C1:C10,MATCH(1,(A1:A10=5)*(B1:B10>60),0))}", "date"},
    {"{=SUM((A1:A10>2)*(A1:A10<6))}", "5"}, {"{=AVERAGE(IF(ISNUMBER(E1:E8),E1:E8))}", "5"}, {"{=SUM({1,2,3}+{10;20})}", "102"}, {"{=SUM(ROW(A1:A5))}", "15"},
    {"{=SUM(A1:A3*{1,2})}", "24"}, {"{=SUM({1,2,3}*{1,2})}", "#N/A"}, {"{=IFERROR(INDEX(B1:B10,SMALL(IF(A1:A10=5,ROW(A1:A10)),2)),\"-\")}", "90"},
    {"{=SUM(IFERROR(E1:E8,0)*1)}", "#VALUE!"}, {"{=TEXTJOIN(\",\",TRUE,IF(A1:A10>3,C1:C10,\"\"))}", "cherry,apricot,fig,date"}, {"=ROW()", "463"},
    {"=COLUMN()", "26"}, {"=ROW(C5)", "5"}, {"=COLUMN(C5:E9)", "3"}, {"=ROWS(A1:C7)", "7"}, {"=COLUMNS(A1:C7)", "3"}, {"=ADDRESS(2,3)", "$C$2"},
    {"=ADDRESS(2,3,4)", "C2"}, {"=ADDRESS(2,3,2,FALSE)", "R2C[3]"}, {"=ADDRESS(2,3,1,TRUE,\"My Sheet\")", "'My Sheet'!$C$2"}, {"=INDIRECT(\"A\"&3)", "4"},
    {"=SUM(INDIRECT(\"A1:A3\"))", "8"}, {"=INDIRECT(\"\")", "#REF!"}, {"=ISBLANK(C8)", "TRUE"}, {"=ISBLANK(F5)", "FALSE"}, {"=ISERROR(E4)", "TRUE"},
    {"=ISERR(E4)", "FALSE"}, {"=ISNA(E4)", "TRUE"}, {"=ISNUMBER(A1)", "TRUE"}, {"=ISTEXT(C1)", "TRUE"}, {"=ISNONTEXT(C8)", "TRUE"}, {"=ISLOGICAL(E1)", "TRUE"},
    {"=ISREF(A1)", "TRUE"}, {"=ISREF(5)", "FALSE"}, {"=ERROR.TYPE(E4)", "7"}, {"=ERROR.TYPE(1)", "#N/A"}, {"=TYPE({1,2})", "64"}, {"=TYPE(\"a\")", "2"},
    {"=AND(TRUE,\"x\")", "#VALUE!"}, {"=AND(C1:C3)", "#VALUE!"}, {"=AND(A1:C3)", "TRUE"}, {"=OR(E1,FALSE)", "TRUE"}, {"=XOR(TRUE,TRUE,TRUE)", "TRUE"},
    {"=NOT(\"TRUE\")", "FALSE"}, {"=IF(\"x\",1,2)", "#VALUE!"}, {"=IF(\"TRUE\",1,2)", "1"}, {"=IF(1,,5)", "0"}, {"=SUM(1,,2)", "3"}, {"=AVERAGE(1,,2)", "1"},
    {"=COUNT(1,,2)", "3"}, {"=SUM(\"5\",TRUE)", "6"}, {"=SUM(E1:E3)", "5"}, {"=SUM(E3,E1)", "0"}, {"=MAX(C1:C3)", "0"}, {"=SUM(\"x\")", "#VALUE!"},
    {"=1=\"1\"", "FALSE"}, {"=TRUE>\"z\"", "TRUE"}, {"=\"a\"<1", "FALSE"}, {"=C8=0", "TRUE"}, {"=C8=\"\"", "TRUE"}, {"=C8=FALSE", "TRUE"}, {"=\"É\"=\"é\"", "TRUE"},
    {"=HYPERLINK(\"http://x\",\"go\")", "go"}, {"=A1:A400", "#VALUE!"}, {"=SUM(A1:A10*2)", "#VALUE!"},
};


static void test_function_results() {
  TestAllocator a;
  {
    Sheet s(a);
    for (const Entry& entry : kData) {
      uint32_t c = 0, r = 0;
      CHECK(Sheet::parse_reference(entry.first, &c, &r) && s.set_text(c, r, entry.second));
    }
    uint32_t row = 0;
    for (const Entry& entry : kResults) CHECK(s.set_text(25, row++, entry.first));
    row = 0;
    for (const Entry& entry : kResults) {
      const bool same = shows(s, 25, row++, entry.second);
      if (!same) printf("   (%s)\n", entry.first);
      CHECK(same);
      CellContent content;
      CHECK(s.content(25, row - 1, &content) && !content.unknown);
    }
  }
  CHECK(a.live == 0);
}

// What is told apart in arguments: a wrong number of them, errors among them, empty ones.
static void test_arguments() {
  CHECK(formula_shows("=VLOOKUP(1,2)", "#ERR!") && formula_shows("=PI(1)", "#ERR!") && formula_shows("=DATE(1,2,3,4)", "#ERR!") && formula_shows("=IFERROR(LEFT(),1)", "#ERR!"));
  CHECK(formula_shows("=LEFT(1/0)", "#DIV/0!") && formula_shows("=CONCATENATE(\"a\",NA())", "#N/A") && formula_shows("=DATE(2024,\"x\",1)", "#VALUE!"));
  CHECK(formula_shows("=CHOOSE(1,5,1/0)", "5") && formula_shows("=IFS(TRUE,1,1/0,2)", "1") && formula_shows("=SWITCH(1,1,7,1/0)", "7") && formula_shows("=IFERROR(3,1/0)", "3"));
  CHECK(formula_shows("=CONCAT(\"a\",,\"b\")", "ab") && formula_shows("=LEFT(\"abc\",)", "") && formula_shows("=ROUND(2.5,)", "3"));
  CHECK(formula_shows("=sumproduct({1,2},{3,4})", "11") && formula_shows("=_xlfn.CONCAT(\"a\",\"b\")", "ab"));
  // Arrays: rows and columns that do not match, errors inside, a single row or column that repeats.
  CHECK(formula_shows("=SUM({1,2;3,4})", "10") && formula_shows("={1,2;3,4}", "1") && formula_shows("=SUM({1,\"x\",TRUE})", "1") && formula_shows("=SUM({1,#N/A})", "#N/A"));
  CHECK(formula_shows("={1,2;3}", "#ERR!") && formula_shows("={}", "#ERR!"));
  CHECK(formula_shows("{=SUM({1,2}*{1;2;3})}", "18") && formula_shows("{=SUM({1,2,3}+{1,2})}", "#N/A") && formula_shows("{=COUNT({1,2,3}+{1,2})}", "2"));
  CHECK(formula_shows("=SUMPRODUCT({1,2,3},{1,2})", "#VALUE!"));
}

static void test_dates() {
  // Today is the host's day here; what has to hold is how the functions fit together.
  CHECK(formula_shows("=AND(TODAY()=INT(NOW()),TODAY()=DATE(YEAR(TODAY()),MONTH(TODAY()),DAY(TODAY())))", "TRUE"));
  CHECK(formula_shows("=DATE(1900,3,1)", "61") && formula_shows("=DATE(9999,12,31)", "2958465") && formula_shows("=DATE(10000,1,1)", "#NUM!") && formula_shows("=DATE(9999,12,31)+1-1", "2958465"));
  CHECK(formula_shows("=DAY(DATE(2100,2,29))", "1") && formula_shows("=DAY(DATE(2000,2,29))", "29") && formula_shows("=MONTH(EDATE(DATE(2024,1,31),1))", "2"));
  CHECK(formula_shows("=DATEDIF(1,2,\"Q\")", "#NUM!") && formula_shows("=EDATE(1,-99)", "#NUM!") && formula_shows("=DATEVALUE(\"2023-02-29\")", "#VALUE!"));
  CHECK(formula_shows("=NETWORKDAYS.INTL(1,9,\"1111111\")", "0") && formula_shows("=WORKDAY.INTL(1,9,\"1111111\")", "#VALUE!") && formula_shows("=NETWORKDAYS.INTL(1,9,\"11\")", "#VALUE!"));
}

// A plain formula takes the cell of a range that is in its own row or column; an array formula takes them all.
static void test_references() {
  TestAllocator a;
  {
    Sheet s(a);
    for (uint32_t r = 0; r < 5; ++r) {
      char t[8];
      snprintf(t, sizeof t, "%u", r + 1);
      s.set_text(0, r, t);
      snprintf(t, sizeof t, "%u0", r + 1);
      s.set_text(1, r, t);
    }
    s.set_text(3, 1, "=A1:A5*10");
    CHECK(shows(s, 3, 1, "20"));
    s.set_text(3, 9, "=A1:A5");                      // no row in common
    CHECK(shows(s, 3, 9, "#VALUE!"));
    s.set_text(3, 2, "=A:A+1");
    CHECK(shows(s, 3, 2, "4"));
    s.set_text(4, 0, "{=SUM(A1:A3*B1:B3)}");
    s.set_text(4, 1, "=SUM(A1:A3*B1:B3)");         // (takes row 2 of both)
    s.set_text(4, 2, "=SUMPRODUCT(A1:A3*B1:B3)");
    CHECK(shows(s, 4, 0, "140") && shows(s, 4, 1, "40") && shows(s, 4, 2, "140"));
    // Unions and intersections, and references that functions give.
    s.set_text(5, 0, "=SUM((A1:A2,B1:B2,A1))");
    s.set_text(5, 1, "=SUM(A2:B4 A1:A5)");
    s.set_text(5, 2, "=SUM(A1:A2 B1:B2)");
    s.set_text(5, 3, "=SUM(INDEX(A:A,2):INDEX(B:B,3))");
    s.set_text(5, 4, "=(A1,A2)+1");
    CHECK(shows(s, 5, 0, "34") && shows(s, 5, 1, "9") && shows(s, 5, 2, "#NULL!") && shows(s, 5, 3, "55") && shows(s, 5, 4, "#VALUE!"));
    // References that are worked out follow the cells they lead to.
    s.set_text(6, 0, "=SUM(OFFSET(A1,0,0,B8,1))");
    s.set_text(6, 1, "=INDIRECT(\"A\"&B8)");
    s.set_text(1, 7, "3");
    CHECK(shows(s, 6, 0, "6") && shows(s, 6, 1, "3"));
    s.set_text(1, 7, "4");
    s.set_text(0, 3, "=A1*100");
    CHECK(shows(s, 6, 0, "106") && shows(s, 6, 1, "100"));
    s.set_text(1, 7, "=1/0");
    CHECK(shows(s, 6, 0, "#DIV/0!") && shows(s, 6, 1, "#DIV/0!"));
    s.set_text(1, 7, "");
    // Whole columns with few cells in use, against each other.
    s.set_text(7, 0, "=SUMPRODUCT((A:A>1)*(B:B<50)*1)");
    s.set_text(7, 1, "=COUNTBLANK(J:J)");
    s.set_text(7, 2, "=MATCH(1E9,A:A)");
    CHECK(shows(s, 7, 0, "3") && shows(s, 7, 1, "1048576") && shows(s, 7, 2, "5"));
    // Only a cell that is really read makes a cycle.
    s.set_text(8, 0, "=IF(A1=1,5,I1)");
    s.set_text(8, 1, "=CHOOSE(2,I2,7)");
    s.set_text(8, 2, "=SUM(I1:I3)");
    s.set_text(8, 3, "=IFERROR(I4,1)");
    CHECK(shows(s, 8, 0, "5") && shows(s, 8, 1, "7") && shows(s, 8, 2, "#CYCLE!") && shows(s, 8, 3, "#CYCLE!"));
    // Cells not worked out yet, read by functions that look at only some arguments.
    s.set_text(10, 0, "=IFERROR(K2,K3)");
    s.set_text(10, 1, "=K4/0");
    s.set_text(10, 2, "=K4+1");
    s.set_text(10, 3, "=LEN(\"abc\")");
    CHECK(shows(s, 10, 0, "4"));
  }
  CHECK(a.live == 0);
}

// Functions and names that are not worked out here.
static void test_unknown() {
  // Nothing hides that: the result would be wrong.
  CHECK(formula_shows("=IFERROR(CUBEVALUE(1),5)", "#NAME?") && formula_shows("=COUNT(CUBEVALUE(1),5)", "#NAME?") && formula_shows("=ISERROR(nowhere)", "#NAME?"));
  CHECK(formula_shows("=IF(TRUE,5,CUBEVALUE(1))", "5"));   // (not needed)
  TestAllocator a;
  {
    Workbook book(a);
    Sheet& s = *book.add_sheet("Sheet1");
    s.set_text(0, 0, "1");
    CellContent content;
    content.kind = ValueKind::Text;
    content.text = "from the file";
    content.formula = "IFERROR(CUBEVALUE(A1),B1)";
    CHECK(s.load(2, 0, content) && book.finish_loading() && shows(s, 2, 0, "from the file"));
    s.set_text(3, 0, "=C1&\"!\"");
    CHECK(shows(s, 3, 0, "from the file!"));
    s.set_text(9, 9, "other");                       // nothing the formula reads
    CHECK(shows(s, 2, 0, "from the file") && s.content(2, 0, &content) && content.from_file && !content.unknown);
    s.set_text(0, 0, "2");
    CHECK(shows(s, 2, 0, "#NAME?") && shows(s, 3, 0, "#NAME?") && s.content(2, 0, &content) && content.unknown && !content.from_file);
    s.set_text(4, 0, "=IFERROR(C1,5)");
    CHECK(s.content(3, 0, &content) && content.unknown && shows(s, 4, 0, "5") && s.content(4, 0, &content) && content.unknown);   // (what reads it is in doubt too)
    s.set_text(2, 0, "");
    CHECK(shows(s, 4, 0, "0") && s.content(4, 0, &content) && !content.unknown);
    s.set_text(2, 0, "8");
    CHECK(shows(s, 4, 0, "8") && s.content(4, 0, &content) && !content.unknown);
  }
  CHECK(a.live == 0);
}

// Formulas that would take too long or too much memory end with an error, and running out of memory anywhere is survived.
static void test_limits() {
  CHECK(formula_shows("=LEN(REPT(\"ab\",20000))", "#VALUE!") && formula_shows("=LEN(REPT(\"a\",32767))", "32767"));
  CHECK(formula_shows("=SUM(MMULT(ROW(1:3000),COLUMN(A:XFD)))", "#NUM!"));
  CHECK(formula_shows("=SUMPRODUCT(ROW(A:A)*COLUMN(1:1))", "#NUM!"));
  CHECK(formula_shows("=FACT(171)", "#NUM!") && formula_shows("=COMBIN(1E9,5E8)", "#NUM!") && formula_shows("=1E200*1E200", "#NUM!") && formula_shows("=RATE(1E9,1,1)", "#NUM!"));
  static const char* const kFormulas[] = {"=SUMPRODUCT((A1:A3>1)*B1:B3)", "=TEXTJOIN(\",\",TRUE,C1:C3)&UPPER(C1)", "{=SUM(LARGE(A1:A3,{1,2}))}", "=XLOOKUP(\"b*\",C1:C3,A1:A3,,2)", "=SUM(MINVERSE({1,2;3,5}),FREQUENCY(A1:A3,B1:B3))",
                                        "=COUNTIFS(C:C,\"?*\",A:A,\">1\")", "=SUM((A1:A2,B1:B2))&TEXT(A1,\"0.00\")", "=SUBSTITUTE(C2,\"b\",\"cd\")"};
  for (const char* typed : kFormulas) {
    TestAllocator a;
    String want(g_pool);
    for (int64_t n = -1;;) {
      a.left = -1;
      Sheet s(a);
      for (uint32_t r = 0; r < 3; ++r) {
        s.set_text(0, r, r == 0 ? "1" : r == 1 ? "2" : "3");
        s.set_text(1, r, r == 0 ? "10" : r == 1 ? "20" : "30");
        s.set_text(2, r, r == 0 ? "a" : r == 1 ? "bb" : "ccc");
      }
      s.set_text(3, 0, typed);
      String out(g_pool);
      a.left = n;
      const bool ok = s.display(3, 0, &out);
      const bool ran_out = a.left == 0;
      a.left = -1;
      if (n < 0) {
        CHECK(ok && !out.empty() && out.c_str()[0] != '#' && want.assign(out.view()));
      } else if (!ran_out) {
        CHECK(ok && out.view().equals(want.view()));
        break;
      }
      // With memory again, the result is the right one.
      s.set_text(9, 9, "x");
      CHECK(s.display(3, 0, &out) && out.view().equals(want.view()));
      ++n;
    }
    CHECK(a.live == 0);
  }
}

// Formulas cut short or with characters changed are refused or give something, under the sanitizers.
static void test_damage() {
  TestAllocator a;
  {
    Sheet s(a);
    for (const Entry& entry : kData) {
      uint32_t c = 0, r = 0;
      if (Sheet::parse_reference(entry.first, &c, &r)) s.set_text(c, r, entry.second);
    }
    uint32_t seed = 12345;
    String out(g_pool);
    for (const Entry& entry : kResults) {
      const StringView whole(entry.first);
      for (uint32_t n = 0; n < 12; ++n) {
        char damaged[256];
        CHECK(whole.size() < sizeof damaged);
        for (uint64_t i = 0; i < whole.size(); ++i) damaged[i] = whole[i];
        seed = seed * 1103515245 + 12345;
        const uint64_t at = 1 + (seed >> 8) % (whole.size() - 1);
        uint64_t size = whole.size();
        if (n & 1) size = at;
        else damaged[at] = n & 2 ? static_cast<char>(damaged[at] ^ (1 << ((seed >> 4) & 7))) : "(),:;{}\"0A$ %-9"[(seed >> 4) % 15];
        s.set_text(25, 0, StringView(damaged, size));
        (void)s.display(25, 0, &out);
      }
    }
  }
  CHECK(a.live == 0);
}

static void test_csv() {
  TestAllocator a;
  {
    Sheet s(a);
    s.set_text(0, 0, "name");
    s.set_text(1, 0, "a,b");
    s.set_text(2, 0, "say \"hi\"");
    s.set_text(0, 1, "1");
    s.set_text(1, 1, "=A2*2");
    s.set_text(0, 2, " padded ");
    s.set_text(2, 2, "line\nbreak");
    String csv(a);
    CHECK(s.save_csv(&csv));
    CHECK(strcmp(csv.c_str(), "name,\"a,b\",\"say \"\"hi\"\"\"\n1,=A2*2,\n\" padded \",,\"line\nbreak\"\n") == 0);
    Sheet t(a);
    uint32_t dropped = 99;
    CHECK(t.load_csv(csv.view(), &dropped) && dropped == 0 && !t.modified());
    CHECK(t.text(1, 0).size() == 3 && memcmp(t.text(1, 0).data(), "a,b", 3) == 0);
    CHECK(strcmp(String(a).c_str(), "") == 0);
    CHECK(shows(t, 1, 1, "2") && shows(t, 2, 0, "say \"hi\"") && shows(t, 0, 2, " padded ") && shows(t, 2, 2, "line\nbreak"));
    String again(a);
    CHECK(t.save_csv(&again) && strcmp(again.c_str(), csv.c_str()) == 0);

    // Other writers: CRLF, a missing final line break, empty lines, rows of different lengths, text that goes beyond the sheet.
    Sheet u(a);
    CHECK(u.load_csv("a,b,c\r\n1,2\r\n\r\n,,z", &dropped) && dropped == 0);
    CHECK(shows(u, 0, 0, "a") && shows(u, 2, 0, "c") && shows(u, 1, 1, "2") && shows(u, 2, 3, "z") && shows(u, 0, 3, "") && shows(u, 0, 2, ""));
    String wide(a);
    for (uint32_t i = 0; i < kColumns + 3; ++i) wide.append("x,");
    wide.append("end");
    CHECK(u.load_csv(wide.view(), &dropped) && dropped == 4);   // 3 extra "x" and "end"
    CHECK(u.load_csv("\"unterminated,field", &dropped));
    CHECK(shows(u, 0, 0, "unterminated,field"));
    CHECK(u.load_csv("", &dropped) && u.text(0, 0).empty());
  }
  CHECK(a.live == 0);
}

static void test_helpers() {
  TestAllocator a;
  String name(a);
  Sheet::column_name(0, &name);
  CHECK(strcmp(name.c_str(), "A") == 0);
  Sheet::column_name(25, &name);
  CHECK(strcmp(name.c_str(), "Z") == 0);
  Sheet::column_name(26, &name);
  CHECK(strcmp(name.c_str(), "AA") == 0);
  Sheet::column_name(51, &name);
  CHECK(strcmp(name.c_str(), "AZ") == 0);
  uint32_t c, r;
  CHECK(Sheet::parse_reference("A1", &c, &r) && c == 0 && r == 0);
  CHECK(Sheet::parse_reference("$XFD$1048576", &c, &r) && c == 16383 && r == 1048575);
  CHECK(Sheet::parse_reference("b7", &c, &r) && c == 1 && r == 6);
  CHECK(!Sheet::parse_reference("XFE1", &c, &r) && !Sheet::parse_reference("A1048577", &c, &r) && !Sheet::parse_reference("A0", &c, &r) && !Sheet::parse_reference("A", &c, &r) &&
        !Sheet::parse_reference("1A", &c, &r) && !Sheet::parse_reference("A1B", &c, &r) && !Sheet::parse_reference("", &c, &r));

  String out(a);
  CHECK(Sheet::shift_references("=A1+$B$2+C$3+$D4", 1, 1, &out) && strcmp(out.c_str(), "=B2+$B$2+D$3+$D5") == 0);
  CHECK(Sheet::shift_references("=SUM(A1:B2)*2", 0, 2, &out) && strcmp(out.c_str(), "=SUM(A3:B4)*2") == 0);
  CHECK(Sheet::shift_references("=A1+1", -1, 0, &out) && strcmp(out.c_str(), "=#REF!+1") == 0);
  CHECK(Sheet::shift_references("=\"A1\"&A1", 1, 0, &out) && strcmp(out.c_str(), "=\"A1\"&B1") == 0);
  CHECK(Sheet::shift_references("=LOG10(A1)", 0, 1, &out) && strcmp(out.c_str(), "=LOG10(A2)") == 0);
  CHECK(Sheet::shift_references("=XFD1", 1, 0, &out) && strcmp(out.c_str(), "=#REF!") == 0);
  CHECK(Sheet::shift_references("=Y1", 1, 0, &out) && strcmp(out.c_str(), "=Z1") == 0);
  CHECK(Sheet::shift_references("=Z1", 1, 0, &out) && strcmp(out.c_str(), "=AA1") == 0);
  Sheet s(a);
  s.set_text(0, 0, "1");
  s.set_text(3, 3, "=A1");
  uint32_t columns, rows;
  s.used_extent(&columns, &rows);
  CHECK(columns == 4 && rows == 4);
  s.clear_range(0, 0, 0, 0);
  s.used_extent(&columns, &rows);
  CHECK(columns == 4 && rows == 4 && s.text(0, 0).empty());
  s.clear();
  s.used_extent(&columns, &rows);
  CHECK(columns == 0 && rows == 0);
}

// Array formulas that fill several cells.
static void test_filled_arrays() {
  TestAllocator a;
  {
    Workbook book(a);
    Sheet& s = *book.add_sheet("Sheet1");
    for (uint32_t i = 0; i < 6; ++i) {
      char t[2] = {static_cast<char>('1' + i), 0};
      CHECK(s.set_text(i % 2, i / 2, t));
    }
    // (cells, formula, what they show in the order of the rows: as Gnumeric 1.12.57 works them out)
    static const struct {
      CellRange cells;
      const char* formula;
      const char* shown;
    } kArrays[] = {
        {{3, 0, 5, 3}, "=A1:B3*2", "2 4 #N/A 6 8 #N/A 10 12 #N/A #N/A #N/A #N/A "}, {{7, 0, 7, 2}, "=ROW()", "1 2 3 "}, {{8, 0, 9, 2}, "{=COLUMN()}", "9 10 9 10 9 10 "},
        {{10, 0, 11, 2}, "=A1:A2", "1 1 3 3 #N/A #N/A "}, {{12, 0, 13, 1}, "=A1:B1&\"x\"", "1x 2x 1x 2x "}, {{0, 5, 2, 6}, "=TRANSPOSE(A1:B3)", "1 3 5 2 4 6 "},
        {{4, 5, 5, 6}, "=RAND()>2", "FALSE FALSE FALSE FALSE "}, {{7, 5, 8, 6}, "=A1:B3", "1 2 3 4 "}, {{10, 5, 11, 6}, "=7", "7 7 7 7 "}, {{13, 5, 14, 6}, "=Z1:Z2", "0 0 0 0 "},
        {{3, 8, 4, 9}, "=MMULT(A1:B2,A1:B2)", "7 10 15 22 "}, {{6, 8, 7, 9}, "=1/0", "#DIV/0! #DIV/0! #DIV/0! #DIV/0! "}, {{9, 8, 11, 8}, "={1,2}", "1 2 #N/A "},
        {{13, 8, 13, 9}, "=(A1:A2,B1:B2)", "#VALUE! #VALUE! "}, {{15, 8, 16, 9}, "=SUM(A1:A3*B1:B3)", "44 44 44 44 "}};
    for (const auto& entry : kArrays) CHECK(s.set_array(entry.cells, entry.formula));
    String shown(a), cell(a);
    for (const auto& entry : kArrays) {
      shown.clear();
      for (uint32_t r = entry.cells.r0; r <= entry.cells.r1; ++r)
        for (uint32_t c = entry.cells.c0; c <= entry.cells.c1; ++c) CHECK(s.display(c, r, &cell) && shown.append(cell.view()) && shown.push_back(' ') && s.is_formula(c, r));
      if (!shown.view().equals(entry.shown)) printf("   %s: got %s, expected %s\n", entry.formula, shown.c_str(), entry.shown);
      CHECK(shown.view().equals(entry.shown));
    }
    CHECK(s.text(5, 3).equals("{=A1:B3*2}") && s.text(3, 0).equals("{=A1:B3*2}"));
    // They follow what they read, and what reads them follows.
    CHECK(s.set_text(17, 0, "=SUM(D1:E3)") && shows(s, 17, 0, "42") && s.set_text(1, 2, "60") && shows(s, 4, 2, "120") && shows(s, 17, 0, "150") && shows(s, 2, 6, "60"));
    // One cell of them cannot be changed, all can; the format is each cell's own.
    CellRange range;
    CHECK(s.array_at(4, 1, &range) && range == CellRange{3, 0, 5, 3} && !s.array_at(0, 0, &range) && !s.array_at(17, 0, &range));
    const uint32_t before = s.generation();
    CHECK(!s.set_text(4, 1, "5") && !s.set_text(3, 0, "") && s.set_text(4, 1, "{=A1:B3*2}") && s.generation() == before);
    CHECK(!s.set_array({4, 0, 6, 0}, "=1") && s.cuts_array({4, 0, 6, 0}) && !s.cuts_array({2, 0, 6, 4}) && !s.cuts_array({0, 0, 1, 2}) && s.generation() == before);
    CHECK(!s.set_array({0, 0, 1, 1}, "no formula") && !s.set_array({0, 0, kColumns, 1}, "=1") && !s.set_array({1, 0, 0, 0}, "=1") && !s.set_array({0, 0, 99, kRows - 1}, "=1"));
    CHECK(s.set_format(4, 1, 1) && s.format(4, 1) == 1 && s.format(3, 1) == 0);
    s.clear_range(0, 0, 4, 3);                       // (the array goes on to column F: it stays)
    CHECK(s.text(0, 0).empty() && shows(s, 4, 1, "0") && shows(s, 3, 3, "#N/A"));
    s.clear_range(3, 0, 5, 3);
    CHECK(s.text(3, 0).empty() && s.text(5, 3).empty() && shows(s, 4, 1, "") && shows(s, 17, 0, "0") && s.set_text(4, 1, "9") && shows(s, 17, 0, "9"));
    s.remove_array(0, 0);
    s.remove_array(14, 6);
    CHECK(s.text(13, 5).empty() && !s.array_at(13, 5, &range));
    // Another takes the place of those wholly inside it; over one cell it is like any formula.
    CHECK(s.set_array({7, 0, 9, 2}, "=5") && shows(s, 9, 2, "5") && s.text(7, 0).equals("{=5}") && s.set_array({19, 0, 19, 0}, "=5") && s.text(19, 0).equals("{=5}") && !s.array_at(19, 0, &range) && s.set_text(19, 0, "x"));
    // The cells in use go as far as the array.
    uint32_t columns, rows;
    s.clear();
    CHECK(s.set_array({1, 1, 2, 4}, "=A1") && (s.used_extent(&columns, &rows), columns == 3 && rows == 5));
    // In a circle: an array that reads its own cells, and two that read each other.
    CHECK(s.set_array({0, 0, 0, 2}, "=A2:A4") && shows(s, 0, 0, "#CYCLE!") && shows(s, 0, 2, "#CYCLE!") && shows(s, 2, 4, "#CYCLE!"));
    CHECK(s.set_array({0, 0, 0, 2}, "=E1:E3+1") && s.set_array({4, 0, 4, 2}, "=IFERROR(A1:A3,1)") && shows(s, 4, 1, "#CYCLE!") && shows(s, 0, 1, "#CYCLE!"));
    s.remove_array(0, 1);
    CHECK(s.set_text(0, 1, "8") && shows(s, 4, 0, "0") && shows(s, 4, 1, "8"));
    // A chain of arrays, each reading the one before, is followed without recursion.
    s.clear();
    CHECK(s.set_text(0, 0, "1") && s.set_text(0, 1, "2"));
    for (uint32_t i = 0; i < 4000; ++i) {
      const CellRange from{i % 100, i / 100 * 2, i % 100, i / 100 * 2 + 1}, to{(i + 1) % 100, (i + 1) / 100 * 2, (i + 1) % 100, (i + 1) / 100 * 2 + 1};
      String f(a);
      Reference ref;
      ref.c0 = ref.c1 = from.c0;
      ref.r0 = from.r0, ref.r1 = from.r1, ref.area = true;
      CHECK(f.push_back('=') && append_reference(&f, ref) && f.append("+1") && s.set_array(to, f.view()));
    }
    CHECK(shows(s, 0, 80, "4001") && shows(s, 0, 81, "4002"));
    // In text files the results stand.
    s.clear();
    CHECK(s.set_text(0, 0, "3") && s.set_array({1, 0, 1, 1}, "=A1*{1;2}") && s.save_csv(&shown) && shown.view().equals("3,3\n,6\n"));
    // The same formula written another way; a name in it is read once, for the first cell.
    CHECK(s.replace_formula(1, 1, "nothing") && s.text(1, 1).equals("{=A1*{1;2}}") && s.replace_formula(1, 0, "A1*{2;3}") && shows(s, 1, 1, "9"));

    // From a file: the cells' values come one by one, and count while the formula is not understood.
    Workbook loaded(a);
    Sheet& t = *loaded.add_sheet("Sheet1");
    CellContent content;
    content.kind = ValueKind::Number;
    content.number = 11;
    content.formula = "CUBEVALUE(A9)";
    content.array = true;
    content.range = {1, 1, 2, 2};
    CHECK(t.load(1, 1, content));
    content.formula = StringView();
    content.array = false;
    content.number = 12;
    CHECK(t.load(2, 1, content));
    content.kind = ValueKind::Text;
    content.text = "t";
    CHECK(t.load(1, 2, content) && loaded.finish_loading());
    CHECK(shows(t, 1, 1, "11") && shows(t, 2, 1, "12") && shows(t, 1, 2, "t") && shows(t, 2, 2, "") && t.set_text(4, 4, "=SUM(B2:C3)") && shows(t, 4, 4, "23"));
    CHECK(t.content(2, 1, &content) && content.array && content.formula.empty() && content.from_file && content.range == CellRange{1, 1, 2, 2} && content.number == 12);
    CHECK(t.set_text(0, 8, "1") && shows(t, 2, 1, "#NAME?") && shows(t, 2, 2, "#NAME?") && t.content(2, 2, &content) && content.unknown && !content.from_file);
    // Cells that cannot be right: the formula keeps to its own.
    content = CellContent();
    content.formula = "1+1";
    content.array = true;
    content.range = {2, 2, 6, 6};                    // (into the one above)
    CHECK(t.load(6, 6, content) && !t.array_at(6, 6, &range) && shows(t, 6, 6, "2"));
    content.range = {7, 7, 1, 1};
    CHECK(t.load(7, 7, content) && !t.array_at(7, 7, &range));
    content.range = {8, 8, kColumns, 9};
    CHECK(t.load(8, 8, content) && !t.array_at(8, 8, &range));
    content.range = {9, 9, 10, 9};
    CHECK(t.load(9, 9, content) && t.array_at(10, 9, &range) && t.load(9, 9, content) && t.array_at(10, 9, &range) && shows(t, 10, 9, "2"));
  }
  CHECK(a.live == 0);
  // Out of memory anywhere: the array is entered or nothing has changed.
  for (int64_t n = 0;; ++n) {
    TestAllocator b;
    bool done = false;
    {
      Sheet s(b);
      s.set_text(0, 0, "ab");
      s.set_array({1, 0, 2, 0}, "=A1");
      b.left = n;
      done = s.set_array({1, 0, 2, 2}, "=A1&{1;2;3}");
      String out(b);
      const bool worked_out = s.display(2, 2, &out);
      b.left = -1;
      CHECK(s.text(1, 0).equals(done ? "{=A1&{1;2;3}}" : "{=A1}") && (worked_out || done));
      CHECK(shows(s, 2, 0, done ? "ab1" : "ab") && shows(s, 2, 2, done ? "ab3" : ""));
      done = done && worked_out;
    }
    CHECK(b.live == 0);
    if (done) break;
  }
}

int main() {
  test_numbers();
  test_operators();
  test_functions();
  test_cells();
  test_function_results();
  test_arguments();
  test_dates();
  test_references();
  test_filled_arrays();
  test_unknown();
  test_limits();
  test_damage();
  test_csv();
  test_helpers();
  if (g_failed) {
    printf("%d check(s) failed\n", g_failed);
    return 1;
  }
  printf("spreadsheet tests passed\n");
  return 0;
}
