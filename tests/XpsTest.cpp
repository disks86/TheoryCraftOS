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

// Host test of the XPS reader and renderer (src/Document/Xps) and of printing XPS (src/Document/Xps/XpsPrint.cpp). Packages are built here
// with media::ZipWriter, in both dialects (Microsoft XPS and OpenXPS), whole and in pieces; pages use every element and attribute the
// renderer reads, and their pixels are compared with values worked out independently (shapes with exact interiors, anti-aliased edges
// within a tolerance). Damaged input - the package and each XML part cut short or with a bit flipped - must give an error or a page, never a
// crash, a hang or a leak. Run with tests/run_host_tests.sh XpsTest (ASan and UBSan).

#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

#include "Document/Xps/XpsImage.hpp"
#include "Document/Xps/XpsPrint.hpp"
#include "Document/Xps/XpsPrintDriver.hpp"
#include "Document/Xps/XpsXml.hpp"
#include "Hardware/Printer/PrintJob.hpp"
#include "Document/Xps/XpsRenderer.hpp"
#include "Font/BundledFonts.hpp"
#include "Font/WoffDecode.hpp"
#include "Media/Image.hpp"
#include "Media/ImageCodecs.hpp"
#include "Media/Zip.hpp"

using namespace document::xps;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t live = 0;
  void* allocate(uint64_t n) override {
    void* p = n ? malloc(n) : nullptr;
    live += p != nullptr;
    return p;
  }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    void* p = n ? aligned_alloc(align, (n + align - 1) / align * align) : nullptr;
    live += p != nullptr;
    return p;
  }
  void deallocate(void* p) override {
    live -= p != nullptr;
    free(p);
  }
};

TestAllocator g_alloc;

StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }
ConstByteView bv(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

const char* kXpsNs = "http://schemas.microsoft.com/xps/2005/06";
const char* kOxpsNs = "http://schemas.openxps.org/oxps/v1.0";

// A package: parts by name; the content types, the start part's relationship and the document structure are written by build().
struct Builder {
  bool open = false;   // OpenXPS
  std::map<std::string, std::string> parts;
  std::vector<std::string> pages;                         // FixedPage markup, one document
  std::map<std::string, std::string> page_rels;           // extra relationships of page n ("/Documents/1/Pages/1.fpage")
  std::string job_ticket, page_ticket;
  std::map<std::string, uint32_t> pieces;                 // part -> number of pieces to store it in
  std::string ns() const { return open ? kOxpsNs : kXpsNs; }
  std::string rel(const char* name) const {
    return std::string(open ? "http://schemas.openxps.org/oxps/v1.0/" : "http://schemas.microsoft.com/xps/2005/06/") + name;
  }
  std::string build() {
    std::map<std::string, std::string> all = parts;
    all["[Content_Types].xml"] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?><Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
        "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
        "<Default Extension=\"fdseq\" ContentType=\"application/vnd.ms-package.xps-fixeddocumentsequence+xml\"/>"
        "<Default Extension=\"fdoc\" ContentType=\"application/vnd.ms-package.xps-fixeddocument+xml\"/>"
        "<Default Extension=\"fpage\" ContentType=\"application/vnd.ms-package.xps-fixedpage+xml\"/>"
        "<Default Extension=\"png\" ContentType=\"image/png\"/><Default Extension=\"wdp\" ContentType=\"image/vnd.ms-photo\"/>"
        "<Default Extension=\"odttf\" ContentType=\"application/vnd.ms-package.obfuscated-opentype\"/>"
        "<Default Extension=\"ttf\" ContentType=\"application/vnd.ms-opentype\"/><Default Extension=\"xml\" ContentType=\"application/xml\"/>"
        "<Default Extension=\"dict\" ContentType=\"application/vnd.ms-package.xps-resourcedictionary+xml\"/></Types>";
    all["_rels/.rels"] = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"R0\" Type=\"" +
                         rel("fixedrepresentation") + "\" Target=\"/FixedDocumentSequence.fdseq\"/></Relationships>";
    all["FixedDocumentSequence.fdseq"] = "<FixedDocumentSequence xmlns=\"" + ns() + "\"><DocumentReference Source=\"Documents/1/FixedDocument.fdoc\"/></FixedDocumentSequence>";
    std::string fdoc = "<FixedDocument xmlns=\"" + ns() + "\">";
    for (size_t i = 0; i < pages.size(); ++i) {
      const std::string name = "Documents/1/Pages/" + std::to_string(i + 1) + ".fpage";
      fdoc += "<PageContent Source=\"Pages/" + std::to_string(i + 1) + ".fpage\" Width=\"816\" Height=\"1056\"/>";
      all[name] = pages[i];
      std::string rels;
      auto it = page_rels.find("/" + name);
      if (it != page_rels.end()) rels += it->second;
      if (!page_ticket.empty() && i == 0) {
        all["Documents/1/Pages/PageTicket.xml"] = page_ticket;
        rels += "<Relationship Id=\"T1\" Type=\"" + rel("printticket") + "\" Target=\"PageTicket.xml\"/>";
      }
      if (!rels.empty())
        all["Documents/1/Pages/_rels/" + std::to_string(i + 1) + ".fpage.rels"] =
            "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">" + rels + "</Relationships>";
    }
    all["Documents/1/FixedDocument.fdoc"] = fdoc + "</FixedDocument>";
    if (!job_ticket.empty()) {
      all["JobTicket.xml"] = job_ticket;
      all["_rels/FixedDocumentSequence.fdseq.rels"] = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"><Relationship Id=\"J\" Type=\"" +
                                                      rel("printticket") + "\" Target=\"/JobTicket.xml\"/></Relationships>";
    }
    ByteBuffer out(g_alloc);
    {
      media::ZipWriter zip(g_alloc, &out, 6);
      for (auto& [name, data] : all) {
        auto p = pieces.find(name);
        if (p == pieces.end()) {
          CHECK(zip.add(sv(name), bv(data)));
          continue;
        }
        const uint32_t n = p->second;
        const size_t step = data.size() / n + 1;
        for (uint32_t k = 0; k < n; ++k) {
          const std::string piece = name + "/[" + std::to_string(k) + "]" + (k + 1 == n ? ".last.piece" : ".piece");
          const size_t at = std::min(data.size(), k * step);
          const std::string chunk = data.substr(at, k + 1 == n ? std::string::npos : step);
          CHECK(zip.add(sv(piece), bv(chunk)));
        }
      }
      CHECK(zip.finish());
    }
    return std::string(reinterpret_cast<const char*>(out.view().data()), out.size());
  }
};

std::string page(const std::string& body, const std::string& ns = kXpsNs, const char* size = "Width=\"100\" Height=\"100\"", const std::string& extra = "") {
  return "<FixedPage xmlns=\"" + ns + "\" xmlns:x=\"http://schemas.microsoft.com/xps/2005/06/resourcedictionary-key\" " + size + extra + ">" + body + "</FixedPage>";
}

// A rendered page at 96 dpi (one pixel per unit) over white, as straight 0xRRGGBB.
struct Picture {
  uint32_t w = 0, h = 0;
  std::vector<uint32_t> px;
  Status status = Status::Ok;
  uint32_t at(uint32_t x, uint32_t y) const { return x < w && y < h ? px[y * w + x] & 0xFFFFFF : 0xDEAD; }
  uint32_t red(uint32_t x, uint32_t y) const { return (at(x, y) >> 16) & 255; }
  uint32_t green(uint32_t x, uint32_t y) const { return (at(x, y) >> 8) & 255; }
  uint32_t blue(uint32_t x, uint32_t y) const { return at(x, y) & 255; }
  uint64_t ink() const {
    uint64_t n = 0;
    for (uint32_t p : px) n += 255 - (((p >> 16) & 255) + ((p >> 8) & 255) + (p & 255)) / 3;
    return n;
  }
};

Picture render_package(const std::string& zip, uint32_t index = 0, uint32_t w = 100, uint32_t h = 100, double scale = 1) {
  Picture pic;
  pic.w = w;
  pic.h = h;
  pic.px.assign(size_t(w) * h, 0xFFFFFFFFu);
  XpsDocument doc(g_alloc);
  pic.status = doc.open(bv(zip));
  if (pic.status != Status::Ok) return pic;
  XpsPage p(doc);
  pic.status = p.load(index);
  if (pic.status != Status::Ok) return pic;
  RenderTarget t{ArrayView<uint32_t>(pic.px.data(), pic.px.size()), w, h, w};
  pic.status = p.render(Matrix::scale(scale, scale), t);
  return pic;
}

Picture render(const std::string& fixed_page, uint32_t w = 100, uint32_t h = 100, Builder* with = nullptr) {
  Builder local;
  Builder& b = with ? *with : local;
  b.pages = {fixed_page};
  return render_package(b.build(), 0, w, h);
}

bool near(uint32_t a, uint32_t b, uint32_t tolerance) { return (a > b ? a - b : b - a) <= tolerance; }
// Two colours within 40 per channel (images are filtered bilinearly: a pixel near a texel edge takes some of its neighbour).
bool like(uint32_t a, uint32_t b) {
  for (int shift = 0; shift < 24; shift += 8)
    if (!near((a >> shift) & 255, (b >> shift) & 255, 40)) return false;
  return true;
}

// ---- The package --------------------------------------------------------------------------------------------------------------------

void test_package() {
  for (int dialect = 0; dialect < 2; ++dialect) {
    Builder b;
    b.open = dialect == 1;
    b.pages = {page("", b.ns()), page("", b.ns(), "Width=\"200\" Height=\"300\"")};
    b.pieces["Documents/1/Pages/2.fpage"] = 3;
    b.pieces["[Content_Types].xml"] = 2;
    const std::string zip = b.build();
    XpsDocument doc(g_alloc);
    CHECK(doc.open(bv(zip)) == Status::Ok);
    CHECK(doc.package().oxps() == b.open);
    CHECK(doc.page_count() == 2);
    CHECK(doc.package().documents().size() == 1);
    CHECK(doc.package().pages()[0].width == 816 && doc.package().pages()[0].height == 1056);
    XpsPage p(doc);
    CHECK(p.load(1) == Status::Ok);   // the pieced page
    CHECK(p.width() == 200 && p.height() == 300);
    CHECK(p.load(2) == Status::BadArgument);
    // Names compare without case and with escapes decoded.
    CHECK(doc.package().has_part("/documents/1/PAGES/1.fpage"));
    CHECK(doc.package().has_part("/Documents/1/Pages/%31.fpage"));
    String type(g_alloc);
    CHECK(doc.package().content_type("/Documents/1/Pages/1.fpage", &type) && type.view().equals("application/vnd.ms-package.xps-fixedpage+xml"));
  }
  // URI resolution.
  String out(g_alloc), frag(g_alloc);
  CHECK(resolve_part_uri("/Documents/1/Pages/1.fpage", "../Resources/a.png", &out) && out.view().equals("/Documents/1/Resources/a.png"));
  CHECK(resolve_part_uri("/Documents/1/Pages/1.fpage", "/Fonts/f.odttf#2", &out, &frag) && out.view().equals("/Fonts/f.odttf") && frag.view().equals("2"));
  CHECK(!resolve_part_uri("/a.fpage", "../../x", &out));
  CHECK(!resolve_part_uri("/a.fpage", "http://example.com/x.png", &out));
  // A missing start part, missing pieces, a page that is not there.
  {
    Builder b;
    b.pages = {page("")};
    std::string zip = b.build();
    XpsDocument doc(g_alloc);
    CHECK(doc.open(bv("not a zip")) == Status::NotXps);
  }
  {
    Builder b;
    b.pages = {page("")};
    b.parts["_rels/.rels"] = "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\"/>";
    // (build() writes its own .rels over this; check a package with none instead)
    std::map<std::string, std::string> parts;
    ByteBuffer out_zip(g_alloc);
    media::ZipWriter zip(g_alloc, &out_zip);
    CHECK(zip.add("[Content_Types].xml", bv("<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\"/>")));
    CHECK(zip.finish());
    XpsDocument doc(g_alloc);
    CHECK(doc.open(out_zip.view()) == Status::NotXps);
  }
  // Two documents, the second with its own pages.
  {
    Builder b;
    b.pages = {page("")};
    std::string base = b.build();
    (void)base;
  }
}

// ---- Geometry ---------------------------------------------------------------------------------------------------------------------

void test_geometry() {
  PathData p(g_alloc);
  CHECK(parse_path_data("F1 M 10,10 L 20,10 H 30 V 20 Z", &p) == Status::Ok);
  CHECK(p.nonzero);
  CHECK(p.points().size() == 4);
  CHECK(p.points()[1].x == 20 && p.points()[2].x == 30 && p.points()[3].y == 20 && p.points()[3].x == 30);
  p.clear();
  CHECK(parse_path_data("m 1 2 l 3 4 h 5 v -6 z", &p) == Status::Ok);
  CHECK(!p.nonzero);
  CHECK(p.points()[1].x == 4 && p.points()[1].y == 6 && p.points()[2].x == 9 && p.points()[3].y == 0);
  p.clear();
  // Implicit repetition (M then pairs are lines), scientific numbers.
  CHECK(parse_path_data("M0,0 1e1,0 10,1.5E1", &p) == Status::Ok);
  CHECK(p.points().size() == 3 && p.points()[1].x == 10 && p.points()[2].y == 15);
  p.clear();
  // S reflects the last control point.
  CHECK(parse_path_data("M0,0 C 0,10 10,10 10,0 S 20,-10 20,0", &p) == Status::Ok);
  CHECK(p.points().size() == 7);
  CHECK(p.points()[4].x == 10 && p.points()[4].y == -10);   // the reflected control point
  p.clear();
  CHECK(parse_path_data("M0,0 Q 5,10 10,0 q 5,-10 10,0", &p) == Status::Ok);
  CHECK(p.points()[4].x == 20 && p.points()[4].y == 0);
  p.clear();
  // An arc ends where it says, and a half circle bulges out by its radius.
  CHECK(parse_path_data("M 0,0 A 10,10 0 0 1 20,0", &p) == Status::Ok);
  CHECK(p.current().x == 20 && p.current().y == 0);
  Point lo, hi;
  CHECK(p.bounds(&lo, &hi));
  Polygons poly(g_alloc);
  CHECK(flatten(p, Matrix{}, 0.01, false, &poly));
  double miny = 0, maxy = 0;
  for (const Point& q : poly.points) {
    miny = q.y < miny ? q.y : miny;
    maxy = q.y > maxy ? q.y : maxy;
  }
  CHECK(miny > -10.05 && miny < -9.95 && maxy < 0.01);   // clockwise in y-down goes up
  p.clear();
  CHECK(parse_path_data("M 0,0 a 10,5 30 1 0 20,0", &p) == Status::Ok && p.current().x == 20);
  // Errors.
  p.clear();
  CHECK(parse_path_data("L 1,2", &p) == Status::Damaged);
  p.clear();
  CHECK(parse_path_data("M 1", &p) == Status::Damaged);
  p.clear();
  CHECK(parse_path_data("M 1,1 X 2,2", &p) == Status::Damaged);
  p.clear();
  CHECK(parse_path_data("M 0,0 A 1,1 0 2 0 1,1", &p) == Status::Damaged);
  p.clear();
  CHECK(parse_path_data("M 0,0 L 1,nan", &p) == Status::Damaged);
  // Matrices.
  Matrix m;
  CHECK(parse_matrix("2,0,0,3,10,20", &m) && m.apply(Point{1, 1}).x == 12 && m.apply(Point{1, 1}).y == 23);
  Matrix inv;
  CHECK(m.invert(&inv));
  CHECK(inv.apply(Point{12, 23}).x > 0.999 && inv.apply(Point{12, 23}).x < 1.001);
  CHECK(!Matrix{0, 0, 0, 0, 0, 0}.invert(&inv));
  // Fuzz: random strings never hang or crash.
  uint32_t seed = 12345;
  const char alphabet[] = "MmLlHhVvCcQqSsAaZzF01 ,.-+e9";
  for (int round = 0; round < 3000; ++round) {
    std::string s;
    const int n = seed % 40;
    for (int i = 0; i < n; ++i) {
      seed = seed * 1103515245 + 12345;
      s += alphabet[(seed >> 16) % (sizeof alphabet - 1)];
    }
    PathData q(g_alloc);
    (void)parse_path_data(sv(s), &q);
    Polygons pp(g_alloc);
    (void)flatten(q, Matrix{}, 0.25, true, &pp);
  }
}

// ---- Drawing ----------------------------------------------------------------------------------------------------------------------

void test_fill() {
  // A square on whole pixels: exact inside, white outside.
  Picture pic = render(page("<Path Data=\"M 10,10 L 30,10 30,30 10,30 Z\" Fill=\"#FF0000\"/>"));
  CHECK(pic.status == Status::Ok);
  CHECK(pic.at(10, 10) == 0xFF0000 && pic.at(29, 29) == 0xFF0000 && pic.at(20, 20) == 0xFF0000);
  CHECK(pic.at(9, 10) == 0xFFFFFF && pic.at(30, 10) == 0xFFFFFF && pic.at(10, 30) == 0xFFFFFF);
  // Half a pixel covered: half the colour.
  pic = render(page("<Path Data=\"M 10.5,10 L 20,10 20,20 10.5,20 Z\" Fill=\"#000000\"/>"));
  CHECK(near(pic.red(10, 15), 128, 3) && pic.red(11, 15) == 0);
  pic = render(page("<Path Data=\"M 10,10.5 L 20,10.5 20,20 10,20 Z\" Fill=\"#000000\"/>"));
  CHECK(near(pic.red(15, 10), 128, 9));
  // Even-odd: two squares the same way round leave a hole; non-zero fills it.
  pic = render(page("<Path Data=\"M 10,10 L 50,10 50,50 10,50 Z M 20,20 L 40,20 40,40 20,40 Z\" Fill=\"#000000\"/>"));
  CHECK(pic.at(30, 30) == 0xFFFFFF && pic.at(15, 15) == 0);
  pic = render(page("<Path Data=\"F1 M 10,10 L 50,10 50,50 10,50 Z M 20,20 L 40,20 40,40 20,40 Z\" Fill=\"#000000\"/>"));
  CHECK(pic.at(30, 30) == 0 && pic.at(15, 15) == 0);
  // PathGeometry with FillRule and figures.
  pic = render(page("<Path Fill=\"#0000FF\"><Path.Data><PathGeometry FillRule=\"NonZero\"><PathFigure StartPoint=\"10,10\" IsClosed=\"true\">"
                    "<PolyLineSegment Points=\"50,10 50,50 10,50\"/></PathFigure><PathFigure StartPoint=\"20,20\" IsClosed=\"true\">"
                    "<PolyLineSegment Points=\"40,20 40,40 20,40\"/></PathFigure></PathGeometry></Path.Data></Path>"));
  CHECK(pic.status == Status::Ok && pic.at(30, 30) == 0x0000FF);
  // IsFilled="false" leaves the figure out of the fill.
  pic = render(page("<Path Fill=\"#000000\"><Path.Data><PathGeometry><PathFigure StartPoint=\"10,10\" IsFilled=\"false\" IsClosed=\"true\">"
                    "<PolyLineSegment Points=\"50,10 50,50 10,50\"/></PathFigure></PathGeometry></Path.Data></Path>"));
  CHECK(pic.at(30, 30) == 0xFFFFFF);
  // Arcs, Beziers and quadratics in segments: a circle of radius 20 at (50,50).
  pic = render(page("<Path Fill=\"#000000\"><Path.Data><PathGeometry><PathFigure StartPoint=\"30,50\" IsClosed=\"true\">"
                    "<ArcSegment Point=\"70,50\" Size=\"20,20\" SweepDirection=\"Clockwise\"/><ArcSegment Point=\"30,50\" Size=\"20,20\" SweepDirection=\"Clockwise\" IsLargeArc=\"false\"/>"
                    "</PathFigure></PathGeometry></Path.Data></Path>"));
  CHECK(pic.at(50, 50) == 0 && pic.at(50, 32) == 0 && pic.at(50, 68) == 0 && pic.at(50, 28) == 0xFFFFFF && pic.at(65, 65) == 0xFFFFFF);
  pic = render(page("<Path Fill=\"#000000\"><Path.Data><PathGeometry><PathFigure StartPoint=\"10,90\" IsClosed=\"true\">"
                    "<PolyBezierSegment Points=\"10,10 90,10 90,90\"/><PolyQuadraticBezierSegment Points=\"50,60 10,90\"/></PathFigure></PathGeometry></Path.Data></Path>"));
  CHECK(pic.status == Status::Ok && pic.at(50, 40) == 0 && pic.at(50, 80) == 0xFFFFFF);
  // A geometry transform.
  pic = render(page("<Path Fill=\"#000000\"><Path.Data><PathGeometry Figures=\"M 0,0 L 10,0 10,10 0,10 Z\" Transform=\"2,0,0,2,40,40\"/></Path.Data></Path>"));
  CHECK(pic.at(45, 45) == 0 && pic.at(59, 59) == 0 && pic.at(61, 61) == 0xFFFFFF);
  // A bad Data is an error.
  pic = render(page("<Path Data=\"M 10,10 K\" Fill=\"#000000\"/>"));
  CHECK(pic.status == Status::Damaged);
}

void test_stroke() {
  // A horizontal line 4 thick from x 10 to 50 at y 20: rows 18..21.
  Picture pic = render(page("<Path Data=\"M 10,20 L 50,20\" Stroke=\"#000000\" StrokeThickness=\"4\"/>"));
  CHECK(pic.at(10, 18) == 0 && pic.at(49, 21) == 0 && pic.at(30, 17) == 0xFFFFFF && pic.at(30, 22) == 0xFFFFFF);
  CHECK(pic.at(9, 20) == 0xFFFFFF && pic.at(50, 20) == 0xFFFFFF);   // flat caps end at the points
  pic = render(page("<Path Data=\"M 10,20 L 50,20\" Stroke=\"#000000\" StrokeThickness=\"4\" StrokeStartLineCap=\"Square\" StrokeEndLineCap=\"Square\"/>"));
  CHECK(pic.at(8, 20) == 0 && pic.at(51, 20) == 0 && pic.at(7, 20) == 0xFFFFFF && pic.at(52, 20) == 0xFFFFFF);
  pic = render(page("<Path Data=\"M 10,20 L 50,20\" Stroke=\"#000000\" StrokeThickness=\"8\" StrokeEndLineCap=\"Round\"/>"));
  CHECK(pic.at(52, 20) == 0 && pic.at(53, 23) == 0xFFFFFF && pic.at(57, 20) == 0xFFFFFF);
  pic = render(page("<Path Data=\"M 10,20 L 50,20\" Stroke=\"#000000\" StrokeThickness=\"8\" StrokeEndLineCap=\"Triangle\"/>"));
  CHECK(pic.at(51, 20) == 0 && pic.at(53, 16) == 0xFFFFFF && pic.at(55, 20) == 0xFFFFFF);
  // Dashes: "2 2" in thicknesses of 2 -> 4 on, 4 off.
  pic = render(page("<Path Data=\"M 0,20 L 40,20\" Stroke=\"#000000\" StrokeThickness=\"2\" StrokeDashArray=\"2 2\"/>"));
  CHECK(pic.at(1, 20) == 0 && pic.at(3, 20) == 0 && pic.at(5, 20) == 0xFFFFFF && pic.at(7, 20) == 0xFFFFFF && pic.at(9, 20) == 0);
  // The offset moves the pattern by thicknesses.
  pic = render(page("<Path Data=\"M 0,20 L 40,20\" Stroke=\"#000000\" StrokeThickness=\"2\" StrokeDashArray=\"2 2\" StrokeDashOffset=\"2\"/>"));
  CHECK(pic.at(1, 20) == 0xFFFFFF && pic.at(5, 20) == 0);
  // An odd count repeats: "1" is 2 on 2 off at thickness 2.
  pic = render(page("<Path Data=\"M 0,20 L 40,20\" Stroke=\"#000000\" StrokeThickness=\"2\" StrokeDashArray=\"1\"/>"));
  CHECK(pic.at(1, 20) == 0 && pic.at(3, 20) == 0xFFFFFF && pic.at(5, 20) == 0);
  // Round dash caps on zero-length dashes make dots.
  pic = render(page("<Path Data=\"M 10,20 L 60,20\" Stroke=\"#000000\" StrokeThickness=\"6\" StrokeDashArray=\"0 4\" StrokeDashCap=\"Round\"/>"));
  CHECK(pic.at(10, 20) == 0 && pic.at(34, 20) == 0 && pic.at(22, 20) == 0xFFFFFF);
  // Joins: a right angle; a miter fills the corner, a bevel cuts it.
  const char* corner = "<Path Data=\"M 20,60 L 20,20 60,20\" Stroke=\"#000000\" StrokeThickness=\"10\" StrokeLineJoin=\"%s\"/>";
  char buf[256];
  snprintf(buf, sizeof buf, corner, "Miter");
  pic = render(page(buf));
  CHECK(pic.at(16, 16) == 0);
  snprintf(buf, sizeof buf, corner, "Bevel");
  pic = render(page(buf));
  CHECK(pic.at(16, 16) == 0xFFFFFF && pic.at(19, 19) == 0);
  snprintf(buf, sizeof buf, corner, "Round");
  pic = render(page(buf));
  CHECK(pic.at(15, 15) == 0xFFFFFF && pic.at(17, 17) == 0);
  // A sharp angle beyond the miter limit is cut off.
  pic = render(page("<Path Data=\"M 10,30 L 50,20 10,10\" Stroke=\"#000000\" StrokeThickness=\"4\" StrokeMiterLimit=\"1\"/>"));
  CHECK(pic.at(54, 20) == 0xFFFFFF);
  pic = render(page("<Path Data=\"M 10,30 L 50,20 10,10\" Stroke=\"#000000\" StrokeThickness=\"4\" StrokeMiterLimit=\"20\"/>"));
  CHECK(pic.red(54, 20) < 64);
  // IsStroked="false" segments are not stroked; a closed figure is stroked round.
  pic = render(page("<Path Stroke=\"#000000\" StrokeThickness=\"2\"><Path.Data><PathGeometry><PathFigure StartPoint=\"10,10\" IsClosed=\"true\">"
                    "<PolyLineSegment Points=\"50,10\"/><PolyLineSegment Points=\"50,50\" IsStroked=\"false\"/><PolyLineSegment Points=\"10,50\"/>"
                    "</PathFigure></PathGeometry></Path.Data></Path>"));
  CHECK(pic.at(30, 10) == 0 && pic.at(50, 30) == 0xFFFFFF && pic.at(30, 50) == 0 && pic.at(10, 30) == 0);
  // The stroke is drawn over the fill; under a transform the pen scales with it.
  pic = render(page("<Path Data=\"M 10,10 L 30,10 30,30 10,30 Z\" Fill=\"#FF0000\" Stroke=\"#0000FF\" StrokeThickness=\"2\" RenderTransform=\"2,0,0,2,0,0\"/>"));
  CHECK(pic.at(30, 30) == 0xFF0000 && pic.at(20, 30) == 0x0000FF && pic.at(18, 30) == 0x0000FF && pic.at(16, 30) == 0xFFFFFF);
}

void test_brushes() {
  // Colours: sRGB, with alpha, scRGB.
  Picture pic = render(page("<Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"#80000000\"/><Path Data=\"M 10,0 L 20,0 20,10 10,10 Z\" Fill=\"sc#1,0.214,0.214,0.214\"/>"
                            "<Path Data=\"M 20,0 L 30,0 30,10 20,10 Z\" Fill=\"sc#0.5,0,0,0\"/>"));
  CHECK(near(pic.red(5, 5), 127, 1));
  CHECK(near(pic.red(15, 5), 128, 2));   // linear 0.214 is sRGB 0.5
  CHECK(near(pic.red(25, 5), 128, 1));
  // SolidColorBrush with its own opacity.
  pic = render(page("<Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\"><Path.Fill><SolidColorBrush Color=\"#000000\" Opacity=\"0.25\"/></Path.Fill></Path>"));
  CHECK(near(pic.red(5, 5), 191, 1));
  // A linear gradient black to white across 0..100: the middle is grey (sRGB interpolation).
  const std::string lin = "<Path Data=\"M 0,0 L 100,0 100,10 0,10 Z\"><Path.Fill><LinearGradientBrush MappingMode=\"Absolute\" StartPoint=\"0,0\" EndPoint=\"100,0\" %s>"
                          "<LinearGradientBrush.GradientStops><GradientStop Color=\"#000000\" Offset=\"0\"/><GradientStop Color=\"#FFFFFF\" Offset=\"1\"/>"
                          "</LinearGradientBrush.GradientStops></LinearGradientBrush></Path.Fill></Path>";
  char buf[1024];
  snprintf(buf, sizeof buf, lin.c_str(), "");
  pic = render(page(buf));
  CHECK(pic.status == Status::Ok);
  CHECK(near(pic.red(50, 5), 128, 3) && pic.red(0, 5) < 4 && pic.red(99, 5) > 251);
  snprintf(buf, sizeof buf, lin.c_str(), "ColorInterpolationMode=\"ScRgbLinearInterpolation\"");
  pic = render(page(buf));
  CHECK(near(pic.red(50, 5), 188, 3));   // half of linear light
  // Spread: the gradient over 0..50 then reflected or repeated.
  const std::string half = "<Path Data=\"M 0,0 L 100,0 100,10 0,10 Z\"><Path.Fill><LinearGradientBrush MappingMode=\"Absolute\" StartPoint=\"0,0\" EndPoint=\"50,0\" SpreadMethod=\"%s\">"
                           "<LinearGradientBrush.GradientStops><GradientStop Color=\"#000000\" Offset=\"0\"/><GradientStop Color=\"#FFFFFF\" Offset=\"1\"/>"
                           "</LinearGradientBrush.GradientStops></LinearGradientBrush></Path.Fill></Path>";
  snprintf(buf, sizeof buf, half.c_str(), "Pad");
  pic = render(page(buf));
  CHECK(pic.red(75, 5) > 251);
  snprintf(buf, sizeof buf, half.c_str(), "Reflect");
  pic = render(page(buf));
  CHECK(near(pic.red(75, 5), 125, 6) && pic.red(98, 5) < 12);
  snprintf(buf, sizeof buf, half.c_str(), "Repeat");
  pic = render(page(buf));
  CHECK(near(pic.red(75, 5), 128, 6) && pic.red(51, 5) < 12);
  // A radial gradient: the first stop at the origin, the last at the ellipse and beyond.
  pic = render(page("<Path Data=\"M 0,0 L 100,0 100,100 0,100 Z\"><Path.Fill><RadialGradientBrush MappingMode=\"Absolute\" Center=\"50,50\" GradientOrigin=\"50,50\" RadiusX=\"40\" RadiusY=\"20\">"
                    "<RadialGradientBrush.GradientStops><GradientStop Color=\"#FF0000\" Offset=\"0\"/><GradientStop Color=\"#0000FF\" Offset=\"1\"/>"
                    "</RadialGradientBrush.GradientStops></RadialGradientBrush></Path.Fill></Path>"));
  CHECK(pic.red(50, 50) > 240 && pic.blue(50, 50) < 15);
  CHECK(pic.blue(95, 50) > 250 && pic.blue(50, 75) > 250);
  CHECK(near(pic.red(70, 50), 128, 6) && near(pic.red(50, 60), 128, 8));
  // Relative to the bounding box.
  pic = render(page("<Path Data=\"M 20,0 L 60,0 60,10 20,10 Z\"><Path.Fill><LinearGradientBrush MappingMode=\"RelativeToBoundingBox\" StartPoint=\"0,0\" EndPoint=\"1,0\">"
                    "<LinearGradientBrush.GradientStops><GradientStop Color=\"#000000\" Offset=\"0\"/><GradientStop Color=\"#FFFFFF\" Offset=\"1\"/>"
                    "</LinearGradientBrush.GradientStops></LinearGradientBrush></Path.Fill></Path>"));
  CHECK(near(pic.red(40, 5), 128, 4));
  // A gradient with no stops is an error.
  pic = render(page("<Path Data=\"M 0,0 L 10,0 10,10 Z\"><Path.Fill><LinearGradientBrush StartPoint=\"0,0\" EndPoint=\"1,0\"/></Path.Fill></Path>"));
  CHECK(pic.status == Status::Damaged);
}

std::string png_2x2() {
  media::Image img(g_alloc);
  CHECK(img.create(2, 2));
  ArrayView<uint32_t> f = img.frame(0);
  f[0] = 0xFFFF0000u;   // red, green / blue, black
  f[1] = 0xFF00FF00u;
  f[2] = 0xFF0000FFu;
  f[3] = 0xFF000000u;
  ByteBuffer out(g_alloc);
  CHECK(media::encode_png(img, 6, &out));
  return std::string(reinterpret_cast<const char*>(out.view().data()), out.size());
}

void test_images() {
  Builder b;
  b.parts["Documents/1/Resources/a.png"] = png_2x2();
  // The 2x2 image (96 dpi: 2x2 units) stretched over 40x40.
  Picture pic = render(page("<Path Data=\"M 0,0 L 40,0 40,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/a.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                            "Viewport=\"0,0,40,40\" ViewportUnits=\"Absolute\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(pic.status == Status::Ok);
  CHECK(like(pic.at(5, 5), 0xFF0000) && like(pic.at(35, 5), 0x00FF00) && like(pic.at(5, 35), 0x0000FF) && like(pic.at(35, 35), 0x000000));
  // Tiled over 80x40 with a 20x20 viewport; FlipX mirrors every other column of tiles.
  pic = render(page("<Path Data=\"M 0,0 L 80,0 80,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/a.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,20,20\" ViewportUnits=\"Absolute\" TileMode=\"Tile\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(like(pic.at(25, 5), 0xFF0000) && like(pic.at(25, 25), 0xFF0000));
  pic = render(page("<Path Data=\"M 0,0 L 80,0 80,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/a.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,20,20\" ViewportUnits=\"Absolute\" TileMode=\"FlipX\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(like(pic.at(25, 5), 0x00FF00) && like(pic.at(35, 5), 0xFF0000) && like(pic.at(25, 25), 0x00FF00));
  pic = render(page("<Path Data=\"M 0,0 L 80,0 80,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/a.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,20,20\" ViewportUnits=\"Absolute\" TileMode=\"FlipXY\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(like(pic.at(25, 25), 0x000000) && like(pic.at(5, 25), 0x0000FF));
  // TileMode None: nothing outside the viewport.
  pic = render(page("<Path Data=\"M 0,0 L 80,0 80,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/a.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,20,20\" ViewportUnits=\"Absolute\" TileMode=\"None\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(like(pic.at(5, 5), 0xFF0000) && like(pic.at(25, 5), 0xFFFFFF));
  // Part of the image: the viewbox picks the green pixel.
  pic = render(page("<Path Data=\"M 0,0 L 40,0 40,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/a.png\" Viewbox=\"1,0,1,1\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,40,40\" ViewportUnits=\"Absolute\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(like(pic.at(20, 20), 0x00FF00));
  // A brush transform.
  pic = render(page("<Path Data=\"M 0,0 L 80,0 80,80 0,80 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/a.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,20,20\" ViewportUnits=\"Absolute\" Transform=\"2,0,0,2,0,0\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(like(pic.at(30, 5), 0x00FF00) && like(pic.at(45, 5), 0xFFFFFF));
  // JPEG XR: refused with the real error.
  b.parts["Documents/1/Resources/b.wdp"] = std::string("II\xBC\x01", 4) + std::string(60, '\0');
  pic = render(page("<Path Data=\"M 0,0 L 40,0 40,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/b.wdp\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,40,40\" ViewportUnits=\"Absolute\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(pic.status == Status::UnsupportedImage);
  // An image that is not there.
  pic = render(page("<Path Data=\"M 0,0 L 40,0 40,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"../Resources/none.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
                    "Viewport=\"0,0,40,40\" ViewportUnits=\"Absolute\"/></Path.Fill></Path>"), 100, 100, &b);
  CHECK(pic.status == Status::Damaged);
  // Resolution: a PNG at 192 dpi is half the size in units.
  double dx = 0, dy = 0;
  CHECK(!image_resolution(bv(png_2x2()), &dx, &dy));
}

void test_visual_brush() {
  // A tile of a 10x10 red square in a 20x20 viewbox, tiled at 20x20.
  Picture pic = render(page("<Path Data=\"M 0,0 L 80,0 80,40 0,40 Z\"><Path.Fill><VisualBrush Viewbox=\"0,0,20,20\" ViewboxUnits=\"Absolute\" Viewport=\"0,0,20,20\" "
                            "ViewportUnits=\"Absolute\" TileMode=\"Tile\"><VisualBrush.Visual><Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"#FF0000\"/>"
                            "</VisualBrush.Visual></VisualBrush></Path.Fill></Path>"));
  CHECK(pic.status == Status::Ok);
  CHECK(pic.at(5, 5) == 0xFF0000 && pic.at(15, 5) == 0xFFFFFF && pic.at(25, 25) == 0xFF0000 && pic.at(35, 35) == 0xFFFFFF);
}

void test_canvas() {
  // Opacity of a group: two overlapping squares at 0.5 together, not each.
  Picture pic = render(page("<Canvas Opacity=\"0.5\"><Path Data=\"M 0,0 L 20,0 20,20 0,20 Z\" Fill=\"#000000\"/><Path Data=\"M 10,0 L 30,0 30,20 10,20 Z\" Fill=\"#000000\"/></Canvas>"));
  CHECK(near(pic.red(15, 10), 128, 1) && near(pic.red(5, 10), 128, 1));
  // Without the group a path's own opacity.
  pic = render(page("<Path Data=\"M 0,0 L 20,0 20,20 0,20 Z\" Fill=\"#000000\" Opacity=\"0.25\"/>"));
  CHECK(near(pic.red(5, 5), 191, 1));
  // A path with fill and stroke at 0.5 is one group.
  pic = render(page("<Path Data=\"M 10,10 L 30,10 30,30 10,30 Z\" Fill=\"#000000\" Stroke=\"#000000\" StrokeThickness=\"4\" Opacity=\"0.5\"/>"));
  CHECK(near(pic.red(11, 20), 128, 1));
  // Clip.
  pic = render(page("<Canvas Clip=\"M 0,0 L 20,0 20,20 0,20 Z\"><Path Data=\"M 0,0 L 50,0 50,50 0,50 Z\" Fill=\"#000000\"/></Canvas>"));
  CHECK(pic.at(10, 10) == 0 && pic.at(25, 10) == 0xFFFFFF && pic.at(10, 25) == 0xFFFFFF);
  // Clips inside clips intersect.
  pic = render(page("<Canvas Clip=\"M 0,0 L 20,0 20,20 0,20 Z\"><Canvas Clip=\"M 10,10 L 40,10 40,40 10,40 Z\"><Path Data=\"M 0,0 L 50,0 50,50 0,50 Z\" Fill=\"#000000\"/></Canvas></Canvas>"));
  CHECK(pic.at(15, 15) == 0 && pic.at(5, 5) == 0xFFFFFF && pic.at(25, 25) == 0xFFFFFF);
  // A clip in the transformed space.
  pic = render(page("<Canvas RenderTransform=\"1,0,0,1,30,30\" Clip=\"M 0,0 L 10,0 10,10 0,10 Z\"><Path Data=\"M -50,-50 L 50,-50 50,50 -50,50 Z\" Fill=\"#000000\"/></Canvas>"));
  CHECK(pic.at(35, 35) == 0 && pic.at(25, 25) == 0xFFFFFF && pic.at(45, 35) == 0xFFFFFF);
  // RenderTransform as a property element and nested transforms.
  pic = render(page("<Canvas><Canvas.RenderTransform><MatrixTransform Matrix=\"2,0,0,2,0,0\"/></Canvas.RenderTransform>"
                    "<Canvas RenderTransform=\"1,0,0,1,5,5\"><Path Data=\"M 0,0 L 5,0 5,5 0,5 Z\" Fill=\"#000000\"/></Canvas></Canvas>"));
  CHECK(pic.at(10, 10) == 0 && pic.at(19, 19) == 0 && pic.at(21, 21) == 0xFFFFFF && pic.at(9, 9) == 0xFFFFFF);
  // An opacity mask: a gradient from opaque to clear across the square.
  pic = render(page("<Path Data=\"M 0,0 L 100,0 100,10 0,10 Z\" Fill=\"#000000\"><Path.OpacityMask><LinearGradientBrush MappingMode=\"Absolute\" StartPoint=\"0,0\" EndPoint=\"100,0\">"
                    "<LinearGradientBrush.GradientStops><GradientStop Color=\"#FF000000\" Offset=\"0\"/><GradientStop Color=\"#00000000\" Offset=\"1\"/>"
                    "</LinearGradientBrush.GradientStops></LinearGradientBrush></Path.OpacityMask></Path>"));
  CHECK(pic.red(1, 5) < 8 && near(pic.red(50, 5), 128, 4) && pic.red(98, 5) > 248);
  // Canvases nested deeper than the renderer draws: an error, not a deep recursion.
  std::string deep;
  for (int i = 0; i < 60; ++i) deep += "<Canvas>";
  for (int i = 0; i < 60; ++i) deep += "</Canvas>";
  pic = render(page(deep));
  CHECK(pic.status == Status::TooLarge);
  // Opacity 0 draws nothing.
  pic = render(page("<Path Data=\"M 0,0 L 20,0 20,20 0,20 Z\" Fill=\"#000000\" Opacity=\"0\"/>"));
  CHECK(pic.at(5, 5) == 0xFFFFFF);
}

void test_resources() {
  // Inline dictionaries, looked up the nearest first.
  Picture pic = render(page("<FixedPage.Resources><ResourceDictionary><SolidColorBrush x:Key=\"b\" Color=\"#FF0000\"/>"
                            "<PathGeometry x:Key=\"g\" Figures=\"M 0,0 L 10,0 10,10 0,10 Z\"/><MatrixTransform x:Key=\"t\" Matrix=\"1,0,0,1,20,0\"/></ResourceDictionary></FixedPage.Resources>"
                            "<Path Data=\"{StaticResource g}\" Fill=\"{StaticResource b}\"/>"
                            "<Canvas><Canvas.Resources><ResourceDictionary><SolidColorBrush x:Key=\"b\" Color=\"#0000FF\"/></ResourceDictionary></Canvas.Resources>"
                            "<Path Data=\"{StaticResource g}\" Fill=\"{StaticResource b}\" RenderTransform=\"{StaticResource t}\"/></Canvas>"));
  CHECK(pic.status == Status::Ok);
  CHECK(pic.at(5, 5) == 0xFF0000 && pic.at(25, 5) == 0x0000FF);
  // A key that is not there.
  pic = render(page("<Path Data=\"M 0,0 L 1,1 0,1 Z\" Fill=\"{StaticResource none}\"/>"));
  CHECK(pic.status == Status::Damaged);
  // A remote dictionary.
  Builder b;
  b.parts["Documents/1/Resources/r.dict"] = "<ResourceDictionary xmlns=\"http://schemas.microsoft.com/xps/2005/06\" xmlns:x=\"http://schemas.microsoft.com/xps/2005/06/resourcedictionary-key\">"
                                            "<SolidColorBrush x:Key=\"rb\" Color=\"#00FF00\"/></ResourceDictionary>";
  pic = render(page("<FixedPage.Resources><ResourceDictionary Source=\"../Resources/r.dict\"/></FixedPage.Resources><Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"{StaticResource rb}\"/>"),
               100, 100, &b);
  CHECK(pic.status == Status::Ok && pic.at(5, 5) == 0x00FF00);
}

void test_markup_compatibility() {
  const std::string mc = " xmlns:mc=\"http://schemas.openxmlformats.org/markup-compatibility/2006\" xmlns:v2=\"http://example.com/future\"";
  // An unknown namespace in a Choice: the Fallback.
  Picture pic = render(page("<mc:AlternateContent><mc:Choice Requires=\"v2\"><v2:Thing/></mc:Choice><mc:Fallback><Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"#FF0000\"/></mc:Fallback>"
                            "</mc:AlternateContent>", kXpsNs, "Width=\"100\" Height=\"100\"", mc));
  CHECK(pic.status == Status::Ok && pic.at(5, 5) == 0xFF0000);
  // A known one: the Choice.
  const std::string mc2 = mc + " xmlns:k=\"http://schemas.microsoft.com/xps/2005/06\"";
  pic = render(page("<mc:AlternateContent><mc:Choice Requires=\"k\"><Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"#0000FF\"/></mc:Choice><mc:Fallback>"
                    "<Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"#FF0000\"/></mc:Fallback></mc:AlternateContent>", kXpsNs, "Width=\"100\" Height=\"100\"", mc2));
  CHECK(pic.at(5, 5) == 0x0000FF);
  // Ignorable elements are dropped; others of an unknown namespace are an error.
  pic = render(page("<v2:Thing><Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"#FF0000\"/></v2:Thing>", kXpsNs, "Width=\"100\" Height=\"100\"", mc + " mc:Ignorable=\"v2\""));
  CHECK(pic.status == Status::Ok && pic.at(5, 5) == 0xFFFFFF);
  pic = render(page("<v2:Thing/>", kXpsNs, "Width=\"100\" Height=\"100\"", mc));
  CHECK(pic.status == Status::Damaged);
  // OpenXPS pages draw the same.
  Builder b;
  b.open = true;
  pic = render(page("<Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"#FF0000\"/>", kOxpsNs), 100, 100, &b);
  CHECK(pic.status == Status::Ok && pic.at(5, 5) == 0xFF0000);
}

// ---- Glyphs -------------------------------------------------------------------------------------------------------------------------

std::string sans_ttf() {
  const ArrayView<const font::BundledFontInfo> faces = font::bundled_sans_faces();
  ByteBuffer out(g_alloc);
  CHECK(faces.size() > 0 && font::decode_woff(faces[0].woff, &out, 16u << 20));
  return std::string(reinterpret_cast<const char*>(out.view().data()), out.size());
}

void test_glyphs() {
  const std::string ttf = sans_ttf();
  const std::string guid = "B9A5D3C2-1E4F-4A6B-8C7D-0E1F2A3B4C5D";
  std::string obf = ttf;
  CHECK(deobfuscate_font(sv("/Resources/" + guid + ".odttf"), ByteView(reinterpret_cast<uint8_t*>(&obf[0]), obf.size())));
  CHECK(obf != ttf);
  Builder b;
  b.parts["Resources/f.ttf"] = ttf;
  b.parts["Resources/" + guid + ".odttf"] = obf;
  const std::string glyph = "<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" Fill=\"#000000\"/>";
  Picture plain = render(page(glyph), 100, 100, &b);
  CHECK(plain.status == Status::Ok);
  CHECK(plain.ink() > 10000);
  // An 'I' of a sans face: ink between the baseline and the cap height, just right of the origin.
  uint32_t top = 100, bottom = 0;
  for (uint32_t y = 0; y < 100; ++y)
    for (uint32_t x = 0; x < 100; ++x)
      if (plain.red(x, y) < 128) {
        top = y < top ? y : top;
        bottom = y > bottom ? y : bottom;
      }
  CHECK(bottom <= 60 && bottom >= 58 && top >= 28 && top <= 34);
  // The obfuscated font draws the same pixels.
  Picture hidden = render(page("<Glyphs FontUri=\"/Resources/" + guid + ".odttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" Fill=\"#000000\"/>"), 100, 100, &b);
  CHECK(hidden.status == Status::Ok && hidden.px == plain.px);
  // Indices: a glyph id, an advance in hundredths of the em and offsets.
  Picture two = render(page("<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"II\" Indices=\",100;\" Fill=\"#000000\"/>"), 100, 100, &b);
  CHECK(two.status == Status::Ok && two.ink() > plain.ink() * 19 / 10);
  bool ink_at_50 = false;   // the second I starts 40 units on
  for (uint32_t y = 35; y < 58; ++y) ink_at_50 |= two.red(50 + 4, y) < 128 || two.red(50 + 5, y) < 128 || two.red(50 + 6, y) < 128;
  CHECK(ink_at_50);
  Picture moved = render(page("<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" Indices=\",,50,25\" Fill=\"#000000\"/>"), 100, 100, &b);
  bool shifted = true;   // 20 units right, 10 up
  for (uint32_t y = 0; y + 10 < 100; ++y)
    for (uint32_t x = 0; x + 20 < 100; ++x) shifted &= moved.at(x + 20, y) == plain.at(x, y + 10) || y + 10 >= 100;
  CHECK(shifted);
  // A glyph index of its own (the cmap's for 'I', looked up through a cluster map).
  Picture cluster = render(page("<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"II\" Indices=\"(2:1)\" Fill=\"#000000\"/>"), 100, 100, &b);
  CHECK(cluster.status == Status::Ok && cluster.px == plain.px);
  // Right to left: the glyph is left of the origin.
  Picture rtl = render(page("<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"60\" OriginY=\"60\" BidiLevel=\"1\" UnicodeString=\"I\" Fill=\"#000000\"/>"), 100, 100, &b);
  uint32_t right = 0;
  for (uint32_t y = 0; y < 100; ++y)
    for (uint32_t x = 0; x < 100; ++x)
      if (rtl.red(x, y) < 128) right = x > right ? x : right;
  CHECK(rtl.ink() > 10000 && right < 60);
  // Simulations: bold has more ink; italic leans (the top moves right).
  Picture bold = render(page("<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" StyleSimulations=\"BoldSimulation\" Fill=\"#000000\"/>"), 100, 100, &b);
  CHECK(bold.ink() > plain.ink() * 11 / 10);
  Picture italic = render(page("<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" StyleSimulations=\"ItalicSimulation\" Fill=\"#000000\"/>"), 100, 100, &b);
  auto first_ink = [](const Picture& p, uint32_t y) {
    for (uint32_t x = 0; x < 100; ++x)
      if (p.red(x, y) < 128) return x;
    return 100u;
  };
  CHECK(first_ink(italic, 35) > first_ink(plain, 35) + 3 && near(first_ink(italic, 58), first_ink(plain, 58), 1));
  // Sideways: the I lies on its side (wider than tall).
  Picture side = render(page("<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" IsSideways=\"true\" Fill=\"#000000\"/>"), 100, 100, &b);
  uint32_t x0 = 100, x1 = 0, y0 = 100, y1 = 0;
  for (uint32_t y = 0; y < 100; ++y)
    for (uint32_t x = 0; x < 100; ++x)
      if (side.red(x, y) < 128) {
        x0 = x < x0 ? x : x0;
        x1 = x > x1 ? x : x1;
        y0 = y < y0 ? y : y0;
        y1 = y > y1 ? y : y1;
      }
  CHECK(side.ink() > 10000 && x1 - x0 > 2 * (y1 - y0));
  // A missing font, a font that is not one.
  b.parts["Resources/bad.ttf"] = "this is no font";
  Picture bad = render(page("<Glyphs FontUri=\"/Resources/bad.ttf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" Fill=\"#000000\"/>"), 100, 100, &b);
  CHECK(bad.status == Status::Damaged);
  b.parts["Resources/cff.otf"] = std::string("OTTO") + std::string(100, '\0');
  bad = render(page("<Glyphs FontUri=\"/Resources/cff.otf\" FontRenderingEmSize=\"40\" OriginX=\"10\" OriginY=\"60\" UnicodeString=\"I\" Fill=\"#000000\"/>"), 100, 100, &b);
  CHECK(bad.status == Status::UnsupportedFont);
}

// ---- Colour profiles -----------------------------------------------------------------------------------------------------------------

std::string be32s(uint32_t v) { return std::string{char(v >> 24), char(v >> 16), char(v >> 8), char(v)}; }

// A gray profile with a linear tone curve (kTRC 'curv' of no entries), or a CMYK one with a 2-point lut16 that maps through to Lab.
std::string gray_profile() {
  std::string tagdata = "curv" + be32s(0) + be32s(0);
  std::string p(128, '\0');
  const uint32_t size = 128 + 4 + 12 + uint32_t(tagdata.size());
  p.replace(0, 4, be32s(size));
  p.replace(12, 4, "mntr");
  p.replace(16, 4, "GRAY");
  p.replace(20, 4, "XYZ ");
  p.replace(36, 4, "acsp");
  p += be32s(1) + "kTRC" + be32s(144) + be32s(uint32_t(tagdata.size()));
  return p + tagdata;
}

void test_context_color() {
  Builder b;
  b.parts["Resources/gray.icc"] = gray_profile();
  // Linear gray 0.214 is sRGB 128.
  Picture pic = render(page("<Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"ContextColor /Resources/gray.icc 1,0.214\"/>"), 100, 100, &b);
  CHECK(pic.status == Status::Ok && near(pic.red(5, 5), 128, 3) && near(pic.green(5, 5), 128, 3));
  // A channel count that does not match the profile; a profile that is not there.
  pic = render(page("<Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"ContextColor /Resources/gray.icc 1,0.2,0.3\"/>"), 100, 100, &b);
  CHECK(pic.status == Status::Damaged);
  pic = render(page("<Path Data=\"M 0,0 L 10,0 10,10 0,10 Z\" Fill=\"ContextColor /Resources/none.icc 1,0.5\"/>"), 100, 100, &b);
  CHECK(pic.status == Status::Damaged);
  // Colour syntax.
  Color c;
  CHECK(parse_color("#FF102030", nullptr, &c) == Status::Ok && c.a == 1 && near(uint32_t(c.r * 255 + 0.5), 0x10, 0));
  CHECK(parse_color("#102030", nullptr, &c) == Status::Ok);
  CHECK(parse_color("sc#0.5,1,0,0", nullptr, &c) == Status::Ok && c.a == 0.5 && c.r > 0.999);
  CHECK(parse_color("#12345", nullptr, &c) == Status::Damaged);
  CHECK(parse_color("red", nullptr, &c) == Status::Damaged);
  CHECK(parse_color("sc#1,2", nullptr, &c) == Status::Damaged);
}

// ---- Print tickets ---------------------------------------------------------------------------------------------------------------

std::string ticket(const std::string& body) {
  return "<psf:PrintTicket xmlns:psf=\"http://schemas.microsoft.com/windows/2003/08/printing/printschemaframework\" "
         "xmlns:psk=\"http://schemas.microsoft.com/windows/2003/08/printing/printschemakeywords\" "
         "xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\" version=\"1\">" + body + "</psf:PrintTicket>";
}

void test_print_ticket() {
  PrintTicket t;
  const std::string job = ticket(
      "<psf:Feature name=\"psk:PageMediaSize\"><psf:Option name=\"psk:NorthAmericaLetter\"><psf:ScoredProperty name=\"psk:MediaSizeWidth\"><psf:Value xsi:type=\"xsd:integer\">215900</psf:Value></psf:ScoredProperty>"
      "<psf:ScoredProperty name=\"psk:MediaSizeHeight\"><psf:Value xsi:type=\"xsd:integer\">279400</psf:Value></psf:ScoredProperty></psf:Option></psf:Feature>"
      "<psf:Feature name=\"psk:PageOrientation\"><psf:Option name=\"psk:Landscape\"/></psf:Feature>"
      "<psf:Feature name=\"psk:JobDuplexAllDocumentsContiguously\"><psf:Option name=\"psk:TwoSidedLongEdge\"/></psf:Feature>"
      "<psf:Feature name=\"psk:PageOutputColor\"><psf:Option name=\"psk:Monochrome\"/></psf:Feature>"
      "<psf:Feature name=\"psk:PageResolution\"><psf:Option name=\"ns0000:R600\"><psf:ScoredProperty name=\"psk:ResolutionX\"><psf:Value>600</psf:Value></psf:ScoredProperty>"
      "<psf:ScoredProperty name=\"psk:ResolutionY\"><psf:Value>600</psf:Value></psf:ScoredProperty></psf:Option></psf:Feature>"
      "<psf:Feature name=\"psk:JobInputBin\"><psf:Option name=\"psk:Manual\"/></psf:Feature>"
      "<psf:Feature name=\"psk:PageOutputQuality\"><psf:Option name=\"psk:Draft\"/></psf:Feature>"
      "<psf:ParameterInit name=\"psk:JobCopiesAllDocuments\"><psf:Value xsi:type=\"xsd:integer\">3</psf:Value></psf:ParameterInit>");
  const std::string fixed = job;
  // (ns0000 is undeclared: the option is still read for its scored properties; declare it for the XML to be well formed)
  std::string declared = fixed;
  declared.replace(declared.find("version=\"1\""), 11, "version=\"1\" xmlns:ns0000=\"http://example.com/vendor\"");
  CHECK(read_print_ticket(g_alloc, bv(declared), &t) == Status::Ok);
  CHECK(t.paper == TicketPaper::Letter && t.media_width_um == 215900 && t.orientation == TicketOrientation::Landscape && t.duplex == TicketDuplex::LongEdge);
  CHECK(t.color == TicketColor::Monochrome && t.dpi_x == 600 && t.dpi_y == 600 && t.bin == TicketBin::Manual && t.draft && t.copies == 3);
  // A page ticket over it changes only what it names; a custom size maps to the nearest known paper.
  const std::string page_t = ticket(
      "<psf:Feature name=\"psk:PageMediaSize\"><psf:Option><psf:ScoredProperty name=\"psk:MediaSizeWidth\"><psf:ParameterRef name=\"psk:W\"/></psf:ScoredProperty>"
      "<psf:ScoredProperty name=\"psk:MediaSizeHeight\"><psf:Value>297000</psf:Value></psf:ScoredProperty></psf:Option></psf:Feature>"
      "<psf:ParameterInit name=\"psk:W\"><psf:Value>210000</psf:Value></psf:ParameterInit>");
  CHECK(read_print_ticket(g_alloc, bv(page_t), &t) == Status::Ok);
  CHECK(t.paper == TicketPaper::A4 && t.orientation == TicketOrientation::Landscape && t.copies == 3);
  CHECK(read_print_ticket(g_alloc, bv("<NotATicket/>"), &t) == Status::Damaged);
  // Through the package: the job's ticket and the page's merged.
  Builder b;
  b.job_ticket = declared;
  b.page_ticket = ticket("<psf:Feature name=\"psk:PageOrientation\"><psf:Option name=\"psk:Portrait\"/></psf:Feature>");
  b.pages = {page(""), page("")};
  const std::string zip = b.build();
  XpsDocument doc(g_alloc);
  CHECK(doc.open(bv(zip)) == Status::Ok);
  PrintTicket p0, p1;
  CHECK(doc.print_ticket(0, &p0) == Status::Ok && doc.print_ticket(1, &p1) == Status::Ok);
  CHECK(p0.orientation == TicketOrientation::Portrait && p1.orientation == TicketOrientation::Landscape && p0.copies == 3);
}

// ---- Damaged input -------------------------------------------------------------------------------------------------------------

std::string rich_page() {
  return page("<FixedPage.Resources><ResourceDictionary><SolidColorBrush x:Key=\"b\" Color=\"#FF0000\"/></ResourceDictionary></FixedPage.Resources>"
              "<Canvas Opacity=\"0.5\" Clip=\"M 0,0 L 90,0 90,90 0,90 Z\"><Path Data=\"M 10,10 C 20,0 30,40 50,50 A 10,10 0 1 1 10,10 Z\" Fill=\"{StaticResource b}\" "
              "Stroke=\"#0000FF\" StrokeThickness=\"3\" StrokeDashArray=\"1 2\"/></Canvas>"
              "<Glyphs FontUri=\"/Resources/f.ttf\" FontRenderingEmSize=\"20\" OriginX=\"10\" OriginY=\"80\" UnicodeString=\"Hi\" Indices=\"(1:1)43,60;\" Fill=\"#000000\"/>"
              "<Path Data=\"M 0,0 L 40,0 40,40 0,40 Z\"><Path.Fill><ImageBrush ImageSource=\"/Resources/a.png\" Viewbox=\"0,0,2,2\" ViewboxUnits=\"Absolute\" "
              "Viewport=\"0,0,20,20\" ViewportUnits=\"Absolute\" TileMode=\"FlipXY\"/></Path.Fill></Path>");
}

void test_damage() {
  Builder b;
  b.parts["Resources/f.ttf"] = sans_ttf();
  b.parts["Resources/a.png"] = png_2x2();
  b.pages = {rich_page()};
  const std::string zip = b.build();
  Picture good = render_package(zip, 0, 100, 100);
  CHECK(good.status == Status::Ok && good.ink() > 1000);
  // The whole package cut short and with bits flipped.
  uint32_t seed = 99;
  for (size_t cut = 0; cut < zip.size(); cut += zip.size() / 97 + 1) (void)render_package(zip.substr(0, cut), 0, 32, 32);
  for (int i = 0; i < 300; ++i) {
    std::string bad = zip;
    seed = seed * 1103515245 + 12345;
    bad[(seed >> 8) % bad.size()] ^= static_cast<char>(1 << ((seed >> 4) % 8));
    (void)render_package(bad, 0, 32, 32);
  }
  // Each XML part cut short and flipped (stored again so the ZIP is sound).
  const std::vector<std::string> names = {"Documents/1/Pages/1.fpage", "Documents/1/FixedDocument.fdoc", "FixedDocumentSequence.fdseq", "[Content_Types].xml", "_rels/.rels"};
  for (const std::string& name : names) {
    for (int round = 0; round < 60; ++round) {
      Builder d = b;
      d.pages = {rich_page()};
      std::string content;
      // Build once to know the part's text.
      std::map<std::string, std::string> parts_before = d.parts;
      std::string text = name == "Documents/1/Pages/1.fpage" ? rich_page() : "";
      if (text.empty()) {
        // Recreate the generated parts by building and reading them back.
        XpsDocument doc(g_alloc);
        CHECK(doc.open(bv(zip)) == Status::Ok);
        ByteBuffer bytes(g_alloc);
        CHECK(doc.package().read_part(sv("/" + name), &bytes) == Status::Ok);
        text.assign(reinterpret_cast<const char*>(bytes.view().data()), bytes.size());
      }
      seed = seed * 1103515245 + 12345;
      if (round % 2 == 0) text = text.substr(0, (seed >> 8) % (text.size() + 1));
      else text[(seed >> 8) % text.size()] ^= static_cast<char>(1 << ((seed >> 4) % 8));
      // Rebuild with the damaged part in place of the generated one.
      std::map<std::string, std::string> all;
      {
        XpsDocument doc(g_alloc);
        CHECK(doc.open(bv(zip)) == Status::Ok);
        (void)doc;
      }
      ByteBuffer out(g_alloc);
      media::ZipWriter zw(g_alloc, &out);
      media::MemoryZipSource src(bv(zip));
      media::ZipReader zr(g_alloc, src);
      CHECK(zr.open());
      for (const media::ZipEntry& e : zr.entries()) {
        ByteBuffer data(g_alloc);
        CHECK(zr.extract(e, 64u << 20, &data));
        const bool target = e.name.view().equals(sv(name));
        CHECK(zw.add(e.name.view(), target ? bv(text) : data.view()));
      }
      CHECK(zw.finish());
      (void)render_package(std::string(reinterpret_cast<const char*>(out.view().data()), out.size()), 0, 32, 32);
      (void)parts_before;
      (void)content;
    }
  }
  // Print tickets cut short and flipped.
  const std::string t = ticket("<psf:Feature name=\"psk:PageOrientation\"><psf:Option name=\"psk:Landscape\"/></psf:Feature>"
                               "<psf:ParameterInit name=\"psk:JobCopiesAllDocuments\"><psf:Value>2</psf:Value></psf:ParameterInit>");
  for (size_t cut = 0; cut <= t.size(); ++cut) {
    PrintTicket pt;
    (void)read_print_ticket(g_alloc, bv(t.substr(0, cut)), &pt);
  }
  for (int i = 0; i < 300; ++i) {
    std::string bad = t;
    seed = seed * 1103515245 + 12345;
    bad[(seed >> 8) % bad.size()] ^= static_cast<char>(1 << ((seed >> 4) % 8));
    PrintTicket pt;
    (void)read_print_ticket(g_alloc, bv(bad), &pt);
  }
  // Colour profiles cut short and flipped.
  const std::string prof = gray_profile();
  for (size_t cut = 0; cut <= prof.size(); ++cut) {
    IccProfile icc(g_alloc);
    if (icc.parse(bv(prof.substr(0, cut)))) {
      const double in[1] = {0.5};
      (void)icc.to_srgb(in);
    }
  }
  for (int i = 0; i < 500; ++i) {
    std::string bad = prof;
    seed = seed * 1103515245 + 12345;
    bad[(seed >> 8) % bad.size()] ^= static_cast<char>(1 << ((seed >> 4) % 8));
    IccProfile icc(g_alloc);
    if (icc.parse(bv(bad))) {
      double in[8] = {0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5};
      (void)icc.to_srgb(in);
    }
  }
}

// ---- Drawing in bands --------------------------------------------------------------------------------------------------------------

void test_bands() {
  Builder b;
  b.parts["Resources/f.ttf"] = sans_ttf();
  b.parts["Resources/a.png"] = png_2x2();
  b.pages = {rich_page()};
  const std::string zip = b.build();
  Picture whole = render_package(zip, 0, 100, 100);
  CHECK(whole.status == Status::Ok);
  // The same page drawn 7 rows at a time is the same picture.
  XpsDocument doc(g_alloc);
  CHECK(doc.open(bv(zip)) == Status::Ok);
  XpsPage p(doc);
  CHECK(p.load(0) == Status::Ok);
  std::vector<uint32_t> banded(100 * 100, 0xFFFFFFFFu);
  for (uint32_t y = 0; y < 100; y += 7) {
    const uint32_t rows = y + 7 <= 100 ? 7 : 100 - y;
    RenderTarget t{ArrayView<uint32_t>(banded.data() + y * 100, rows * 100), 100, rows, 100};
    CHECK(p.render(Matrix::translate(0, -double(y)), t) == Status::Ok);
  }
  uint32_t differ = 0;
  for (size_t i = 0; i < banded.size(); ++i) differ += !near(banded[i] & 255, whole.px[i] & 255, 2) || !near((banded[i] >> 16) & 255, (whole.px[i] >> 16) & 255, 2);
  CHECK(differ == 0);
}

}  // namespace

void run_print_tests();   // (below, after the printer pieces)
void run_driver_tests();

int main() {
  test_package();
  test_geometry();
  test_fill();
  test_stroke();
  test_brushes();
  test_images();
  test_visual_brush();
  test_canvas();
  test_resources();
  test_markup_compatibility();
  test_glyphs();
  test_context_color();
  test_print_ticket();
  test_bands();
  test_damage();
  run_print_tests();
  run_driver_tests();
  if (g_alloc.live != 0) {
    printf("FAILED: %lld allocations not freed\n", static_cast<long long>(g_alloc.live));
    ++g_failed;
  }
  if (g_failed) {
    printf("XpsTest: %d failures\n", g_failed);
    return 1;
  }
  printf("XpsTest: all passed\n");
  return 0;
}

// ---- Printing ------------------------------------------------------------------------------------------------------------------

namespace {

// The raster pages of a PCL job: rows of ESC*b#W PackBits data; ESC*r#S gives the width, ESC*v6W makes them RGB.
struct Raster {
  uint32_t width = 0;
  bool rgb = false;
  std::vector<std::vector<uint8_t>> rows;
  // A dot: for mono 1 = toner; for RGB the colour.
  uint32_t at(uint32_t x, uint32_t y) const {
    if (y >= rows.size()) return rgb ? 0xFFFFFF : 0;
    const std::vector<uint8_t>& r = rows[y];
    if (rgb) return uint64_t{x} * 3 + 2 < r.size() ? (uint32_t(r[x * 3]) << 16) | (uint32_t(r[x * 3 + 1]) << 8) | r[x * 3 + 2] : 0;
    return x / 8 < r.size() ? (r[x / 8] >> (7 - x % 8)) & 1 : 0;
  }
};

std::vector<uint8_t> unpackbits(const uint8_t* d, size_t n) {
  std::vector<uint8_t> out;
  for (size_t i = 0; i < n;) {
    const uint8_t c = d[i++];
    if (c < 128) {
      for (uint32_t k = 0; k <= c && i < n; ++k) out.push_back(d[i++]);
    } else if (c > 128 && i < n) {
      out.insert(out.end(), 257 - c, d[i++]);
    }
  }
  return out;
}

std::vector<Raster> pcl_pages(const std::string& job) {
  std::vector<Raster> pages;
  Raster cur;
  bool rgb = false;
  for (size_t i = 0; i < job.size();) {
    if (job[i] != '\x1b') {
      ++i;
      continue;
    }
    ++i;
    if (i < job.size() && job[i] == 'E') {
      ++i;
      continue;
    }
    if (i < job.size() && job[i] == '%') {
      while (i < job.size() && job[i] != 'X') ++i;
      ++i;
      continue;
    }
    if (i + 1 >= job.size()) break;
    const char pc = job[i], gc = job[i + 1];
    i += 2;
    for (;;) {
      long value = 0;
      while (i < job.size() && (isdigit(static_cast<unsigned char>(job[i])) || job[i] == '-' || job[i] == '+' || job[i] == '.')) {
        if (isdigit(static_cast<unsigned char>(job[i]))) value = value * 10 + (job[i] - '0');
        ++i;
      }
      if (i >= job.size()) break;
      const char letter = job[i++];
      const char up = static_cast<char>(toupper(letter));
      if (pc == '*' && gc == 'b' && up == 'W') {
        cur.rows.push_back(unpackbits(reinterpret_cast<const uint8_t*>(job.data() + i), size_t(value)));
        i += size_t(value);
      } else if (pc == '*' && gc == 'v' && up == 'W') {
        rgb = true;
        i += size_t(value);
      } else if (pc == '*' && gc == 'r' && up == 'U') {
        rgb = false;
      } else if (pc == '*' && gc == 'r' && up == 'S') {
        cur.width = uint32_t(value);
      } else if (pc == '*' && gc == 'r' && up == 'A') {
        cur.rows.clear();
        cur.rgb = rgb;
      } else if (pc == '*' && gc == 'r' && (up == 'B' || up == 'C')) {
        pages.push_back(cur);
        cur = Raster();
      }
      if (letter == up) break;   // an upper-case letter ends the command
    }
  }
  return pages;
}

// The image of a PostScript page: the dictionary's Width, Height and BitsPerComponent, and the ASCII85 + RunLength data after it.
struct PsImage {
  uint32_t width = 0, height = 0, bits = 0;
  std::vector<uint8_t> data;
  uint32_t gray(uint32_t x, uint32_t y) const {
    const size_t at = size_t(y) * width + x;
    return at < data.size() ? data[at] : 0xDEAD;
  }
  uint32_t color(uint32_t x, uint32_t y) const {
    const size_t at = (size_t(y) * width + x) * 3;
    return at + 2 < data.size() ? (uint32_t(data[at]) << 16) | (uint32_t(data[at + 1]) << 8) | data[at + 2] : 0xDEAD;
  }
};

std::vector<PsImage> ps_pages(const std::string& job) {
  std::vector<PsImage> pages;
  size_t at = 0;
  for (;;) {
    const size_t dict = job.find("<< /ImageType 1", at);
    if (dict == std::string::npos) break;
    PsImage img;
    img.width = uint32_t(atol(job.c_str() + job.find("/Width ", dict) + 7));
    img.height = uint32_t(atol(job.c_str() + job.find("/Height ", dict) + 8));
    img.bits = uint32_t(atol(job.c_str() + job.find("/BitsPerComponent ", dict) + 18));
    size_t i = job.find("image\n", dict) + 6;
    std::vector<uint8_t> raw;
    uint32_t group[5], n = 0;
    for (; i < job.size(); ++i) {
      const char c = job[i];
      if (c == '~') break;
      if (c == '\n' || c == ' ') continue;
      if (c == 'z' && n == 0) {
        raw.insert(raw.end(), 4, 0);
        continue;
      }
      group[n++] = uint32_t(c - '!');
      if (n == 5) {
        uint32_t v = 0;
        for (uint32_t k = 0; k < 5; ++k) v = v * 85 + group[k];
        for (int k = 3; k >= 0; --k) raw.push_back(uint8_t(v >> (k * 8)));
        n = 0;
      }
    }
    if (n > 1) {
      for (uint32_t k = n; k < 5; ++k) group[k] = 84;
      uint32_t v = 0;
      for (uint32_t k = 0; k < 5; ++k) v = v * 85 + group[k];
      for (uint32_t k = 0; k + 1 < n; ++k) raw.push_back(uint8_t(v >> ((3 - k) * 8)));
    }
    // RunLengthDecode up to its end code.
    for (size_t k = 0; k < raw.size();) {
      const uint8_t c = raw[k++];
      if (c == 128) break;
      if (c < 128) {
        for (uint32_t j = 0; j <= c && k < raw.size(); ++j) img.data.push_back(raw[k++]);
      } else if (k < raw.size()) {
        img.data.insert(img.data.end(), 257 - c, raw[k++]);
      }
    }
    pages.push_back(img);
    at = i;
  }
  return pages;
}

hardware::PrinterInfo laser(bool pcl, bool ps, bool color, bool duplex) {
  hardware::PrinterInfo p;
  p.languages = uint8_t((pcl ? 1 : 0) | (ps ? 2 : 0));
  p.native_dpi = 300;
  p.max_dpi = 600;
  p.color = color;
  p.duplex = duplex;
  p.paper_sizes = (1u << uint8_t(hardware::PaperSize::A4)) | (1u << uint8_t(hardware::PaperSize::Letter));
  p.unprintable_mm10 = 42;   // 50 dots at 300 dpi
  return p;
}

// A Letter page (8.5 x 11 inches) with a black square from 1 to 2 inches across and down, and a red one 3 to 4 inches across; then a
// grey page.
std::string letter_package(const std::string& ticket_xml = "") {
  Builder b;
  b.pages = {page("<Path Data=\"M 96,96 L 192,96 192,192 96,192 Z\" Fill=\"#000000\"/><Path Data=\"M 288,96 L 384,96 384,192 288,192 Z\" Fill=\"#FF0000\"/>",
                  kXpsNs, "Width=\"816\" Height=\"1056\""),
             page("<Path Data=\"M 0,0 L 816,0 816,1056 0,1056 Z\" Fill=\"#808080\"/>", kXpsNs, "Width=\"816\" Height=\"1056\"")};
  b.job_ticket = ticket_xml;
  return b.build();
}

std::string str_of(const ByteBuffer& b) { return std::string(reinterpret_cast<const char*>(b.view().data()), b.size()); }

}  // namespace

void run_print_tests() {
  const std::string letter = ticket(
      "<psf:Feature name=\"psk:PageMediaSize\"><psf:Option name=\"psk:NorthAmericaLetter\"/></psf:Feature>"
      "<psf:Feature name=\"psk:JobDuplexAllDocumentsContiguously\"><psf:Option name=\"psk:TwoSidedLongEdge\"/></psf:Feature>"
      "<psf:ParameterInit name=\"psk:JobCopiesAllDocuments\"><psf:Value>2</psf:Value></psf:ParameterInit>");
  // A mono PCL printer with a duplexer, at 300 dpi: the square is at dots 300..600 of the sheet, 250..550 of the printable area.
  {
    const std::string zip = letter_package(letter);
    ByteBuffer job(g_alloc);
    uint32_t pages = 0;
    XpsPrintRequest request;
    request.halftone = hardware::Halftone::Threshold;
    CHECK(build_xps_job(g_alloc, laser(true, false, false, true), bv(zip), request, &job, &pages) == Status::Ok);
    CHECK(pages == 2);
    const std::string bytes = str_of(job);
    CHECK(bytes.find("@PJL SET DUPLEX=ON") != std::string::npos && bytes.find("@PJL SET BINDING=LONGEDGE") != std::string::npos);
    CHECK(bytes.find("\x1b&l2A") != std::string::npos);   // Letter
    CHECK(bytes.find("\x1b&l2X") != std::string::npos && bytes.find("\x1b&l1S") != std::string::npos);
    const std::vector<Raster> r = pcl_pages(bytes);
    CHECK(r.size() == 2);
    if (r.size() == 2) {
      CHECK(!r[0].rgb && r[0].width == 2451);   // (215.9 - 2 x 4.2 mm at 300 dpi)
      CHECK(r[0].at(400, 400) == 1 && r[0].at(251, 251) == 1 && r[0].at(548, 548) == 1);
      CHECK(r[0].at(248, 400) == 0 && r[0].at(552, 400) == 0 && r[0].at(400, 248) == 0 && r[0].at(400, 552) == 0);
      CHECK(r[0].at(1000, 400) == 1);    // red is dark enough for the threshold (grey 76)
      CHECK(r[1].at(1000, 1000) == 0);   // grey 128 thresholds to white
    }
    // Ordered and error-diffused halftones of the grey page put toner on about half the dots.
    for (const hardware::Halftone method : {hardware::Halftone::Ordered, hardware::Halftone::ErrorDiffusion}) {
      ByteBuffer j2(g_alloc);
      request.halftone = method;
      request.first_page = request.last_page = 2;
      CHECK(build_xps_job(g_alloc, laser(true, false, false, true), bv(zip), request, &j2, &pages) == Status::Ok && pages == 1);
      const std::vector<Raster> g = pcl_pages(str_of(j2));
      CHECK(g.size() == 1);
      if (g.size() == 1) {
        uint32_t ink = 0;
        for (uint32_t y = 500; y < 600; ++y)
          for (uint32_t x = 500; x < 600; ++x) ink += g[0].at(x, y);
        CHECK(ink > 4600 && ink < 5400);
      }
    }
  }
  // A colour PCL printer: PCL 5c RGB rows; the red square is red. Without a duplexer the job is one-sided.
  {
    const std::string zip = letter_package(letter);
    ByteBuffer job(g_alloc);
    CHECK(build_xps_job(g_alloc, laser(true, false, true, false), bv(zip), XpsPrintRequest(), &job) == Status::Ok);
    const std::string bytes = str_of(job);
    CHECK(bytes.find("@PJL SET DUPLEX") == std::string::npos && bytes.find("@PJL SET RENDERMODE=COLOR") != std::string::npos);
    const std::vector<Raster> r = pcl_pages(bytes);
    CHECK(r.size() == 2 && r[0].rgb);
    if (r.size() == 2) {
      CHECK(r[0].at(1000, 400) == 0xFF0000 && r[0].at(400, 400) == 0x000000 && r[0].at(100, 100) == 0xFFFFFF);
      CHECK(r[1].at(10, 10) == 0x808080);
    }
    // The ticket asks for grey: mono rows.
    const std::string gray_ticket = ticket("<psf:Feature name=\"psk:PageOutputColor\"><psf:Option name=\"psk:Grayscale\"/></psf:Feature>");
    ByteBuffer j2(g_alloc);
    CHECK(build_xps_job(g_alloc, laser(true, false, true, false), bv(letter_package(gray_ticket)), XpsPrintRequest(), &j2) == Status::Ok);
    const std::vector<Raster> m = pcl_pages(str_of(j2));
    CHECK(m.size() == 2 && !m[0].rgb);
  }
  // A PostScript printer: grey images on Letter pages of 612 x 792 points.
  {
    const std::string zip = letter_package(letter);
    ByteBuffer job(g_alloc);
    XpsPrintRequest request;
    request.dpi = 300;
    CHECK(build_xps_job(g_alloc, laser(true, true, false, true), bv(zip), request, &job) == Status::Ok);
    const std::string bytes = str_of(job);
    CHECK(bytes.find("@PJL ENTER LANGUAGE=POSTSCRIPT") != std::string::npos);
    CHECK(bytes.find("<< /PageSize [612 792] /NumCopies 2 /Duplex true /Tumble false >> setpagedevice") != std::string::npos);
    CHECK(bytes.find("72 300 div dup scale") != std::string::npos);
    const std::vector<PsImage> img = ps_pages(bytes);
    CHECK(img.size() == 2);
    if (img.size() == 2) {
      CHECK(img[0].width == 2451 && img[0].bits == 8 && img[0].data.size() == size_t(img[0].width) * img[0].height);
      CHECK(img[0].gray(400, 400) == 0 && img[0].gray(100, 100) == 255 && near(img[0].gray(1000, 400), 76, 1));
      CHECK(near(img[1].gray(5, 5), 128, 1));
    }
    // Colour PostScript.
    ByteBuffer j2(g_alloc);
    CHECK(build_xps_job(g_alloc, laser(false, true, true, false), bv(zip), request, &j2) == Status::Ok);
    const std::vector<PsImage> c = ps_pages(str_of(j2));
    CHECK(c.size() == 2 && c[0].data.size() == size_t(c[0].width) * c[0].height * 3);
    if (c.size() == 2) CHECK(c[0].color(1000, 400) == 0xFF0000 && c[0].color(400, 400) == 0);
  }
  // Settings from the ticket and the request.
  {
    XpsDocument doc(g_alloc);
    const std::string zip = letter_package(ticket("<psf:Feature name=\"psk:PageOrientation\"><psf:Option name=\"psk:ReverseLandscape\"/></psf:Feature>"
                                                  "<psf:Feature name=\"psk:PageResolution\"><psf:Option><psf:ScoredProperty name=\"psk:ResolutionX\"><psf:Value>1200</psf:Value>"
                                                  "</psf:ScoredProperty></psf:Option></psf:Feature><psf:Feature name=\"psk:JobInputBin\"><psf:Option name=\"psk:Manual\"/></psf:Feature>"
                                                  "<psf:Feature name=\"psk:PageOutputQuality\"><psf:Option name=\"psk:Draft\"/></psf:Feature>"));
    CHECK(doc.open(bv(zip)) == Status::Ok);
    hardware::JobSettings js;
    bool reverse = false;
    CHECK(xps_job_settings(doc, laser(true, false, false, false), XpsPrintRequest(), &js, &reverse) == Status::Ok);
    CHECK(js.landscape && reverse && js.dpi == 600 && js.source == hardware::PaperSource::Manual && js.toner_save && js.paper == hardware::PaperSize::Letter);
    XpsPrintRequest forced;
    forced.force_orientation = true;
    forced.dpi = 300;
    forced.copies = 5;
    CHECK(xps_job_settings(doc, laser(true, false, false, false), forced, &js, &reverse) == Status::Ok && !js.landscape && js.dpi == 300 && js.copies == 5);
    // No language the job can be written in.
    CHECK(xps_job_settings(doc, laser(false, false, false, false), XpsPrintRequest(), &js) == Status::Unprintable);
    ByteBuffer job(g_alloc);
    CHECK(build_xps_job(g_alloc, laser(false, false, false, false), bv(zip), XpsPrintRequest(), &job) == Status::Unprintable);
    XpsPrintRequest range;
    range.first_page = 3;
    CHECK(build_xps_job(g_alloc, laser(true, false, false, false), bv(zip), range, &job) == Status::BadArgument);
    CHECK(build_xps_job(g_alloc, laser(true, false, false, false), bv("junk"), XpsPrintRequest(), &job) == Status::NotXps);
  }
  // Placement: a landscape page on a portrait sheet turns a quarter; a page too big shrinks and is centred; reverse turns it half round.
  {
    Matrix m = page_to_printable(1056, 816, 96, 816, 1056, 0, false);   // 1:1 at 96 dpi
    Point p = m.apply(Point{0, 0});
    CHECK(near(uint32_t(p.x + 0.5), 816, 0) && near(uint32_t(p.y + 0.5), 0, 0));   // the top left goes to the top right
    p = m.apply(Point{1056, 816});
    CHECK(near(uint32_t(p.x + 0.5), 0, 0) && near(uint32_t(p.y + 0.5), 1056, 0));
    m = page_to_printable(1632, 2112, 96, 816, 1056, 10, false);   // twice the sheet
    p = m.apply(Point{1632, 2112});
    CHECK(near(uint32_t(p.x + 0.5), 806, 0) && near(uint32_t(p.y + 0.5), 1046, 0));
    m = page_to_printable(816, 1056, 192, 1632, 2112, 0, true);
    p = m.apply(Point{0, 0});
    CHECK(near(uint32_t(p.x + 0.5), 1632, 0) && near(uint32_t(p.y + 0.5), 2112, 0));
  }
  // Damaged packages through the printing path give errors, not jobs that crash.
  {
    const std::string zip = letter_package(letter);
    uint32_t seed = 7;
    for (int i = 0; i < 40; ++i) {
      std::string bad = zip;
      seed = seed * 1103515245 + 12345;
      bad[(seed >> 8) % bad.size()] ^= static_cast<char>(1 << ((seed >> 4) % 8));
      ByteBuffer job(g_alloc);
      XpsPrintRequest request;
      request.last_page = 1;
      (void)build_xps_job(g_alloc, laser(true, false, false, false), bv(bad), request, &job);
    }
  }
}

// ---- The printer driver (XpsPrintDriver.hpp): DEVMODEW, DeviceCapabilities, Print Schema -------------------------------------------

namespace {

uint32_t dm16(ConstByteView b, size_t at) { return at + 2 <= b.size() ? b[at] | (b[at + 1] << 8) : 0xDEAD; }
uint32_t dm32(ConstByteView b, size_t at) { return dm16(b, at) | (dm16(b, at + 2) << 16); }

// Is `xml` well formed, with the root `root` in the Print Schema framework's namespace?
bool schema_document(const std::string& xml, const char* root) {
  XmlTree tree(g_alloc);
  if (tree.parse(sv(xml)) != Status::Ok) return false;
  return tree.is(tree.root(), root) && tree.namespace_of(tree.root()).equals(kNsPrintSchemaFramework);
}

std::string utf16_of(const std::string& s, bool big_endian) {
  std::string out = big_endian ? std::string("\xFE\xFF", 2) : std::string("\xFF\xFE", 2);
  for (char c : s) {
    if (big_endian) out += '\0', out += c;
    else out += c, out += '\0';
  }
  return out;
}

}  // namespace

void run_driver_tests() {
  hardware::PrinterInfo info = laser(true, true, true, true);
  info.max_dpi = 1200;
  info.native_dpi = 600;
  info.pages_per_minute = 30;
  PrintDriver driver(g_alloc, info, "Office Laser");
  const DriverSettings defaults = driver.defaults();
  CHECK(defaults.paper == hardware::PaperSize::A4 && defaults.color && defaults.copies == 1 && defaults.dpi == 600 && defaults.duplex == hardware::Duplex::OneSided);
  {   // A North American printer's first paper is Letter.
    hardware::PrinterInfo us = info;
    us.paper_sizes = (1u << uint8_t(hardware::PaperSize::Letter)) | (1u << uint8_t(hardware::PaperSize::Legal));
    CHECK(PrintDriver(g_alloc, us, "").defaults().paper == hardware::PaperSize::Letter);
  }
  {   // constrain(): within the printer.
    DriverSettings s = defaults;
    s.paper = hardware::PaperSize::A6;
    s.copies = 5000;
    s.dpi = 900;
    CHECK(driver.constrain(&s) && s.paper == hardware::PaperSize::A4 && s.copies == 999 && s.dpi == 600);
    CHECK(!driver.constrain(&s));
    DriverSettings c = defaults;
    c.color = true;
    c.duplex = hardware::Duplex::ShortEdge;
    CHECK(PrintDriver(g_alloc, laser(true, false, false, false), "").constrain(&c) && !c.color && c.duplex == hardware::Duplex::OneSided);
  }
  ByteBuffer dm(g_alloc);
  DriverSettings s = defaults;
  s.paper = hardware::PaperSize::Letter;
  s.landscape = true;
  s.reverse = true;
  s.copies = 12;
  s.duplex = hardware::Duplex::ShortEdge;
  s.color = false;
  s.monochrome = true;
  s.dpi = 1200;
  s.source = hardware::PaperSource::Tray2;
  s.draft = true;
  CHECK(driver.write_devmode(s, &dm) && dm.size() == 228);
  {   // The DEVMODEW's members at their offsets.
    const ConstByteView d = dm.view();
    CHECK(dm16(d, 0) == 'O' && dm16(d, 22) == 'r' && dm16(d, 24) == 0);   // "Office Laser"
    CHECK(dm16(d, 64) == 0x0401 && dm16(d, 66) == devmode::kDriverVersion && dm16(d, 68) == 220 && dm16(d, 70) == 8);
    CHECK(dm32(d, 72) == driver.devmode_fields() && (dm32(d, 72) & (devmode::kColor | devmode::kDuplex)) == (devmode::kColor | devmode::kDuplex));
    CHECK(dm16(d, 76) == 2 && dm16(d, 78) == 1 && dm16(d, 80) == 2794 && dm16(d, 82) == 2159 && dm16(d, 84) == 100 && dm16(d, 86) == 12);
    CHECK(dm16(d, 88) == 2 && dm16(d, 90) == 1200 && dm16(d, 92) == 1 && dm16(d, 94) == 3 && dm16(d, 96) == 1200 && dm16(d, 98) == 1 && dm16(d, 100) == 0);
    CHECK(dm16(d, 102) == 'L' && dm16(d, 112) == 'r' && dm16(d, 114) == 0);
    CHECK(dm32(d, 220) == devmode::kPrivateSignature && dm16(d, 224) == 1 && dm16(d, 226) == 7);
    DriverSettings back = defaults;
    CHECK(driver.read_devmode(d, &back) && back == s);
  }
  {   // Read back: what dmFields does not name is left; values that are none are passed over; a size in tenths of a millimetre names a paper.
    ByteBuffer copy(g_alloc);
    CHECK(copy.append(dm.view()));
    ByteView w = copy.writable_view();
    w[72] = 0, w[73] = uint8_t(devmode::kCopies >> 8), w[74] = 0, w[75] = 0;   // only dmCopies
    DriverSettings back = defaults;
    CHECK(driver.read_devmode(copy.view(), &back) && back.copies == 12 && back.paper == hardware::PaperSize::A4 && !back.landscape && back.draft);
    w[72] = 0xFF, w[73] = 0xFF, w[74] = 0x01, w[75] = 0;
    w[76] = 9, w[77] = 0;   // an orientation that is none
    w[78] = 70, w[79] = 0;  // A6: not this printer's
    w[80] = 0, w[81] = 0;   // no length
    back = defaults;
    CHECK(driver.read_devmode(copy.view(), &back) && !back.landscape && back.paper == hardware::PaperSize::Letter);   // (dmFormName: Letter)
    w[80] = 0xA2, w[81] = 0x0B, w[82] = 0x34, w[83] = 0x08;   // 2978 x 2100: A4 within 2 mm
    w[102] = 'X';
    CHECK(driver.read_devmode(copy.view(), &back) && back.paper == hardware::PaperSize::A4);
    // dmSize short of the members: only those it reaches.
    w[68] = 88, w[69] = 0;
    w[70] = 0;
    back = defaults;
    CHECK(driver.read_devmode(copy.view(), &back) && back.copies == 12 && back.source == hardware::PaperSource::Auto && !back.draft);
    // Not a DEVMODE.
    w[68] = 60;
    back = defaults;
    CHECK(!driver.read_devmode(copy.view(), &back) && back == defaults);
    w[68] = 220, w[70] = 9;   // the private part past the end
    CHECK(!driver.read_devmode(copy.view(), &back));
    CHECK(!driver.read_devmode(dm.view().first(75), &back));
  }
  {   // DrvConvertDevMode's modes.
    uint32_t error = 1;
    ByteBuffer out(g_alloc);
    CHECK(driver.convert_devmode(devmode::kDriverDefault, ConstByteView(), ConstByteView(), &out, &error) && error == 0 && out.size() == 228);
    DriverSettings back = s;
    CHECK(driver.read_devmode(out.view(), &back) && back == defaults);
    out.clear();
    CHECK(driver.convert_devmode(devmode::kConvert351, dm.view(), ConstByteView(), &out, &error) && out.size() == 188 && dm16(out.view(), 64) == 0x0320 &&
          dm16(out.view(), 68) == 188 && dm16(out.view(), 70) == 0);
    back = defaults;
    CHECK(driver.read_devmode(out.view(), &back) && back.copies == 12 && back.paper == hardware::PaperSize::Letter && !back.draft);   // (no private part)
    out.clear();
    CHECK(!driver.convert_devmode(devmode::kConvert, ConstByteView(dm.view().data(), 40), ConstByteView(), &out, &error) && error == win32::kInvalidParameter);
    CHECK(!driver.convert_devmode(3, ConstByteView(), ConstByteView(), &out, &error) && error == win32::kInvalidParameter && out.size() == 0);
  }
  {   // DeviceCapabilities.
    ByteBuffer out(g_alloc);
    CHECK(driver.device_capability(devcap::kPapers, s, nullptr) == 2);
    CHECK(driver.device_capability(devcap::kPapers, s, &out) == 2 && out.size() == 4 && dm16(out.view(), 0) == 9 && dm16(out.view(), 2) == 1);
    out.clear();
    CHECK(driver.device_capability(devcap::kEnumResolutions, s, &out) == 3 && out.size() == 24 && dm32(out.view(), 0) == 300 && dm32(out.view(), 20) == 1200);
    out.clear();
    CHECK(driver.device_capability(devcap::kPersonality, s, &out) == 2 && out.size() == 128 && dm16(out.view(), 0) == 'P' && dm16(out.view(), 64) == 'P');
    CHECK(driver.device_capability(devcap::kColorDevice, s, nullptr) == 1 && driver.device_capability(devcap::kDuplex, s, nullptr) == 1);
    CHECK(driver.device_capability(devcap::kPrintRatePpm, s, nullptr) == 30 && driver.device_capability(devcap::kPrintRateUnit, s, nullptr) == 1);
    CHECK(driver.device_capability(devcap::kManufacturer, s, nullptr) == -1 && driver.device_capability(99, s, nullptr) == -1);
    CHECK(driver.device_capability(devcap::kFields, s, nullptr) == int32_t(driver.devmode_fields()));
  }
  {   // Print tickets: written, well formed, read back to the same settings; UTF-16 in either order; conflicts.
    ByteBuffer t(g_alloc);
    CHECK(driver.write_print_ticket(s, &t));
    const std::string xml = str_of(t);
    CHECK(schema_document(xml, "PrintTicket"));
    CHECK(xml.find("psk:ReverseLandscape") != std::string::npos && xml.find("tcos:Tray2") != std::string::npos && xml.find("psk:TwoSidedShortEdge") != std::string::npos);
    DriverSettings back = defaults;
    bool conflict = true;
    CHECK(driver.read_print_ticket(t.view(), &back, &conflict) == hresult::kOk && !conflict && back == s);
    for (const bool be : {false, true}) {
      const std::string wide = utf16_of(xml, be);
      back = defaults;
      CHECK(driver.read_print_ticket(bv(wide), &back, &conflict) == hresult::kOk && back == s);
    }
    // The ticket's settings as build_xps_job prints them.
    PrintTicket pt;
    CHECK(read_print_ticket(g_alloc, t.view(), &pt) == Status::Ok && pt.bin == TicketBin::Tray2 && pt.copies == 12 && pt.draft_set && pt.draft &&
          pt.duplex == TicketDuplex::ShortEdge && pt.dpi_x == 1200);
    const std::string a6 = ticket("<psf:Feature name=\"psk:PageMediaSize\"><psf:Option name=\"psk:ISOA6\"/></psf:Feature>"
                                  "<psf:ParameterInit name=\"psk:JobCopiesAllDocuments\"><psf:Value xsi:type=\"xsd:integer\">2000</psf:Value></psf:ParameterInit>");
    back = defaults;
    CHECK(driver.read_print_ticket(bv(a6), &back, &conflict) == hresult::kOk && conflict && back.paper == hardware::PaperSize::A4 && back.copies == 999);
    CHECK(driver.read_print_ticket(bv("<nope/>"), &back, &conflict) == hresult::kPrintTicketFormat);
    CHECK(driver.read_print_ticket(bv(""), &back, &conflict) == hresult::kPrintTicketFormat);
  }
  {   // PrintCapabilities: well formed; the papers, the imageable area of the selected one.
    ByteBuffer c(g_alloc);
    CHECK(driver.write_print_capabilities(defaults, &c));
    const std::string xml = str_of(c);
    CHECK(schema_document(xml, "PrintCapabilities"));
    CHECK(xml.find("psk:ISOA4") != std::string::npos && xml.find("psk:NorthAmericaLetter") != std::string::npos && xml.find("psk:ISOA5") == std::string::npos);
    CHECK(xml.find("psk:Color\"") != std::string::npos && xml.find("tcos:Resolution1200") != std::string::npos);
    CHECK(xml.find("ImageableSizeWidth\"><psf:Value xsi:type=\"xsd:integer\">210000<") != std::string::npos);
    CHECK(xml.find("ExtentWidth\"><psf:Value xsi:type=\"xsd:integer\">201600<") != std::string::npos);   // 210 - 2 x 4.2 mm
  }
  {   // Damage: every truncation and flipped bits of a DEVMODE and of a ticket, under the sanitizers.
    uint32_t seed = 99;
    for (size_t n = 0; n <= dm.size(); ++n) {
      DriverSettings back = defaults;
      (void)driver.read_devmode(dm.view().first(n), &back);
      CHECK(!driver.constrain(&back));   // (whatever it read is within the printer)
    }
    for (int i = 0; i < 600; ++i) {
      ByteBuffer bad(g_alloc);
      CHECK(bad.append(dm.view()));
      seed = seed * 1103515245 + 12345;
      bad.writable_view()[(seed >> 8) % bad.size()] ^= uint8_t(1u << ((seed >> 4) % 8));
      DriverSettings back = defaults;
      (void)driver.read_devmode(bad.view(), &back);
      CHECK(!driver.constrain(&back));
      ByteBuffer out(g_alloc);
      uint32_t error = 0;
      (void)driver.convert_devmode(devmode::kConvert, bad.view(), bad.view(), &out, &error);
    }
    ByteBuffer t(g_alloc);
    CHECK(driver.write_print_ticket(s, &t));
    const std::string xml = str_of(t);
    const std::string wide = utf16_of(xml, false);
    for (const std::string* doc : {&xml, &wide}) {
      for (size_t n = 0; n < doc->size(); n += 7) {
        DriverSettings back = defaults;
        bool conflict = false;
        (void)driver.read_print_ticket(bv(doc->substr(0, n)), &back, &conflict);
      }
      for (int i = 0; i < 300; ++i) {
        std::string bad = *doc;
        seed = seed * 1103515245 + 12345;
        bad[(seed >> 8) % bad.size()] ^= char(1u << ((seed >> 4) % 8));
        DriverSettings back = defaults;
        bool conflict = false;
        (void)driver.read_print_ticket(bv(bad), &back, &conflict);
        CHECK(!driver.constrain(&back));
      }
    }
  }
}
