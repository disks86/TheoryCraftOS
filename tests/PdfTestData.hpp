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

// PDF files made of text, for the tests of the reader and the viewer (PdfReaderTest, PdfPagesThreadTest, UiGuideTest).
#pragma once
#include <cstdio>
#include <string>
#include <vector>

namespace pdf_test {

// Objects by number (the first is 1), put together with a cross-reference table.
struct File {
  std::vector<std::string> objects;
  std::string trailer;      // more entries

  size_t add(const std::string& body) {
    objects.push_back(body);
    return objects.size();
  }
  size_t stream(const std::string& data, const std::string& entries = "") { return add("<</Length " + std::to_string(data.size()) + entries + ">>stream\n" + data + "\nendstream"); }
  // The first object is the catalog.
  std::string bytes(bool table = true) const {
    std::string out = "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n", rows;
    char row[32];
    for (size_t i = 0; i < objects.size(); ++i) {
      snprintf(row, sizeof(row), "%010zu 00000 n \n", out.size());
      rows += row;
      out += std::to_string(i + 1) + " 0 obj\n" + objects[i] + "\nendobj\n";
    }
    const size_t start = out.size();
    if (table) out += "xref\n0 " + std::to_string(objects.size() + 1) + "\n0000000000 65535 f \n" + rows;
    out += "trailer\n<</Size " + std::to_string(objects.size() + 1) + "/Root 1 0 R" + trailer + ">>\n";
    if (table) out += "startxref\n" + std::to_string(start) + "\n%%EOF\n";
    return out;
  }
};

inline std::string ref(size_t object) { return std::to_string(object) + " 0 R"; }

// A page with these operators: a file of one page.
inline std::string page(const std::string& content, const std::string& resources = "/Font<</F 4 0 R>>", const std::string& entries = "/MediaBox[0 0 200 100]") {
  File f;
  f.add("<</Type/Catalog/Pages 2 0 R>>");
  f.add("<</Type/Pages/Count 1/Kids[3 0 R]>>");
  f.add("<</Type/Page/Parent 2 0 R" + entries + "/Resources<<" + resources + ">>/Contents 5 0 R>>");
  f.add("<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>");
  f.stream(content);
  return f.bytes();
}

// Twelve pages, 612 by 792 points, called i, ii, 1, 2 ... 10. Each has a heading, "Chapter 1" to "Chapter 12" (its baseline 720 up, 24 points high), and ten lines
// of text. "zebra" is on the third page and the ninth. The first page has links (at the left edge, 72 to 300 across): to the fifth page (its top 100 down), to
// the web, to other.pdf (its third page) and to the next page. The outline has two parts with the chapters in them; the second part is closed.
inline std::string book(const std::string& entries = "") {
  constexpr size_t kPages = 12;
  File f;
  f.trailer = entries;
  // 1 catalog, 2 pages, 3 font, 4 outline, 5 info, then for each page itself and its content
  const auto page_object = [](size_t i) { return 6 + 2 * i; };
  std::string kids;
  for (size_t i = 0; i < kPages; ++i) kids += ref(page_object(i)) + " ";
  const size_t parts = page_object(kPages);      // two parts, the chapters after them
  f.add("<</Type/Catalog/Pages 2 0 R/Outlines 4 0 R/PageLabels<</Nums[0<</S/r>>2<</S/D>>]>>>>");
  f.add("<</Type/Pages/Count 12/MediaBox[0 0 612 792]/Resources<</Font<</F 3 0 R>>>>/Kids[" + kids + "]>>");
  f.add("<</Type/Font/Subtype/Type1/BaseFont/Helvetica/Encoding/WinAnsiEncoding>>");
  f.add("<</Type/Outlines/First " + ref(parts) + "/Last " + ref(parts + 1) + "/Count 8>>");
  f.add("<</Title(The Book of Knots)>>");
  f.trailer += "/Info 5 0 R";
  for (size_t i = 0; i < kPages; ++i) {
    std::string links, text = "BT /F 24 Tf 72 720 Td (Chapter " + std::to_string(i + 1) + ") Tj /F 12 Tf 0 -40 Td 20 TL\n";
    if (i == 0) {
      const char* const actions[] = {"/Dest[14 0 R/XYZ 0 692 0]", "/A<</S/URI/URI(http://example.com/knots)>>", "/A<</S/GoToR/F(other.pdf)/D[2/Fit]>>", "/A<</S/Named/N/NextPage>>"};
      const char* const words[] = {"Go to chapter five", "On the web", "In another file", "Next page"};
      links = "/Annots[";
      for (int n = 0; n < 4; ++n) {
        const int y = 676 - 20 * n;
        links += "<</Type/Annot/Subtype/Link/Border[0 0 0]/Rect[72 " + std::to_string(y) + " 300 " + std::to_string(y + 14) + "]" + actions[n] + ">>";
        text += "(" + std::string(words[n]) + ") Tj T*\n";
      }
      links += "]";
    }
    for (int line = 1; line <= 10; ++line) text += "(Line " + std::to_string(line) + " of page " + std::to_string(i + 1) + " is about water and knots.) Tj T*\n";
    if (i == 2 || i == 8) text += "(A zebra ties no knots.) Tj T*\n";
    text += "ET";
    f.add("<</Type/Page/Parent 2 0 R/Contents " + ref(page_object(i) + 1) + links + ">>");
    f.stream(text);
  }
  for (size_t part = 0; part < 2; ++part) {
    const size_t first = parts + 2 + 6 * part;
    f.add("<</Title(Part " + std::string(part ? "Two" : "One") + ")/Parent 4 0 R/Dest[" + ref(page_object(6 * part)) + "/Fit]/First " + ref(first) + "/Last " + ref(first + 5) + "/Count " + (part ? "-6" : "6") +
          (part ? "/Prev " + ref(parts) : "/Next " + ref(parts + 1)) + ">>");
  }
  for (size_t i = 0; i < kPages; ++i)
    f.add("<</Title(Chapter " + std::to_string(i + 1) + ")/Parent " + ref(parts + i / 6) + "/Dest[" + ref(page_object(i)) + "/XYZ null 792 null]" + (i % 6 != 5 ? "/Next " + ref(parts + 3 + i) : "") + ">>");
  return f.bytes();
}

}  // namespace pdf_test
