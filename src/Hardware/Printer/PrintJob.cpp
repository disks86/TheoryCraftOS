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

#include "Hardware/Printer/PrintJob.hpp"

namespace hardware {

namespace {
const char kEsc = '\x1b';
}

bool PrintJob::put(const char* text) {
  uint64_t n = 0;
  while (text[n]) ++n;
  return out_.append(ConstByteView(reinterpret_cast<const uint8_t*>(text), n));
}

bool PrintJob::put_number(const char* before, uint32_t value, const char* after) {
  char digits[12];
  int n = 0;
  do {
    digits[n++] = static_cast<char>('0' + value % 10);
    value /= 10;
  } while (value);
  if (!put(before)) [[unlikely]] return false;
  while (n) {
    const char c = digits[--n];
    if (!out_.put8(static_cast<uint8_t>(c))) return false;
  }
  return put(after);
}

bool PrintJob::put_uel() { return put("\x1b%-12345X"); }

uint32_t PrintJob::page_width() const {
  const PaperInfo& p = paper_info(settings_.paper);
  const uint32_t w = settings_.landscape ? p.height_mm10 : p.width_mm10;
  return mm10_to_pixels(w - 2 * printer_.unprintable_mm10, settings_.dpi);
}

uint32_t PrintJob::page_height() const {
  const PaperInfo& p = paper_info(settings_.paper);
  const uint32_t h = settings_.landscape ? p.width_mm10 : p.height_mm10;
  return mm10_to_pixels(h - 2 * printer_.unprintable_mm10, settings_.dpi);
}

bool PrintJob::begin() {
  if (begun_ || failed_) return false;
  if (!printer_.supports(settings_.language) || !printer_.supports(settings_.paper)) [[unlikely]] return fail();
  if (settings_.dpi != 300 && settings_.dpi != 600 && settings_.dpi != 1200) [[unlikely]] return fail();
  if (settings_.dpi > printer_.max_dpi || settings_.copies == 0 || settings_.copies > 999) [[unlikely]] return fail();
  if (settings_.duplex != Duplex::OneSided && !printer_.duplex) [[unlikely]] return fail();
  if (settings_.color && !printer_.color) [[unlikely]] return fail();
  begun_ = true;
  // The job name goes in quotes inside a PJL line: keep it printable and drop the quotes.
  char name[64];
  uint32_t n = 0;
  for (const char* c = settings_.name; c && *c && n < 63; ++c)
    if (*c >= 0x20 && *c < 0x7f && *c != '"') name[n++] = *c;
  name[n] = 0;
  bool ok = put_uel() && put("@PJL JOB NAME=\"") && put(name) && put("\"\r\n");
  ok = ok && put_number("@PJL SET RESOLUTION=", settings_.dpi, "\r\n");
  ok = ok && put(settings_.toner_save ? "@PJL SET ECONOMODE=ON\r\n" : "@PJL SET ECONOMODE=OFF\r\n");
  if (settings_.duplex != Duplex::OneSided)
    ok = ok && put("@PJL SET DUPLEX=ON\r\n") && put(settings_.duplex == Duplex::LongEdge ? "@PJL SET BINDING=LONGEDGE\r\n" : "@PJL SET BINDING=SHORTEDGE\r\n");
  if (settings_.color) ok = ok && put("@PJL SET RENDERMODE=COLOR\r\n");
  if (settings_.language == PrinterLanguage::Pcl) {
    ok = ok && put("@PJL ENTER LANGUAGE=PCL\r\n");
    ok = ok && out_.put8(kEsc) && put("E");                                   // reset
    ok = ok && out_.put8(kEsc) && put_number("&u", settings_.dpi, "D");       // units of measure: dots
  } else {
    ok = ok && put("@PJL ENTER LANGUAGE=POSTSCRIPT\r\n");
  }
  return ok ? true : fail();
}

// The commands that open a page: paper size, orientation, tray and number of copies.
bool PrintJob::page_header() {
  static const uint8_t kSource[] = {7, 1, 2, 4};  // Auto, Tray1, Manual, Tray2
  bool ok = out_.put8(kEsc) && put_number("&l", paper_info(settings_.paper).pcl_code, "A");
  ok = ok && out_.put8(kEsc) && put(settings_.landscape ? "&l1O" : "&l0O");
  ok = ok && out_.put8(kEsc) && put_number("&l", kSource[static_cast<uint8_t>(settings_.source) & 3], "H");
  ok = ok && out_.put8(kEsc) && put_number("&l", settings_.copies, "X");
  if (settings_.duplex != Duplex::OneSided) ok = ok && out_.put8(kEsc) && put(settings_.duplex == Duplex::LongEdge ? "&l1S" : "&l2S");
  return ok;
}

bool PrintJob::add_page(const PageBitmap& page) {
  if (!begun_ || finished_ || failed_ || in_raster_) return false;
  if (settings_.language != PrinterLanguage::Pcl) [[unlikely]] return fail();
  if (page.width() == 0 || page.width() > page_width() || page.height() > page_height()) [[unlikely]] return fail();
  if (!page_header()) [[unlikely]] return fail();
  bool ok = out_.put8(kEsc) && put_number("*t", settings_.dpi, "R");
  ok = ok && out_.put8(kEsc) && put("*p0X") && out_.put8(kEsc) && put("*p0Y");  // top left of the printable area
  ok = ok && out_.put8(kEsc) && put("*r1A") && out_.put8(kEsc) && put("*b2M");  // start raster graphics, PackBits rows
  if (!ok) [[unlikely]] return fail();
  const uint32_t stride = page.stride();
  ArrayView<uint8_t> packed = allocate_view<uint8_t>(allocator_, uint64_t{stride} + stride / 128 + 2);
  if (packed.empty()) [[unlikely]] return fail();
  for (uint32_t y = 0; y < page.height() && ok; ++y) {
    const uint8_t* row = page.row(y);
    uint32_t used = stride;
    while (used > 0 && row[used - 1] == 0) --used;  // the rest of the line is white anyway
    if (used == 0) {
      ok = out_.put8(kEsc) && put("*b0W");  // a blank row
      continue;
    }
    const uint32_t n = packbits(row, used, packed.data());
    ok = out_.put8(kEsc) && put_number("*b", n, "W") && out_.append(ConstByteView(packed.data(), n));
  }
  release_view(allocator_, packed);
  ok = ok && out_.put8(kEsc) && put("*rB") && put("\f");  // end raster graphics, eject the page
  if (!ok) [[unlikely]] return fail();
  ++pages_;
  return true;
}

// Text is laid out by TextLayout (the same layout the print preview shows) and printed in a fixed-pitch font so the layout is what the
// printer prints. Only the pages from `first_page` to `last_page` (counted from 1; 0 for the last means to the end) are printed.
bool PrintJob::add_text(StringView text, uint32_t first_page, uint32_t last_page) {
  if (!begun_ || finished_ || failed_ || in_raster_) return false;
  if (settings_.language != PrinterLanguage::Pcl) [[unlikely]] return fail();
  const TextGeometry geometry = text_geometry(settings_.paper, settings_.landscape, printer_.unprintable_mm10);
  if (!geometry.valid()) [[unlikely]] return fail();
  TextLayout layout(allocator_);
  if (!layout.layout(text, geometry.columns, geometry.lines)) [[unlikely]] return fail();
  if (first_page == 0) first_page = 1;
  if (last_page == 0 || last_page > layout.page_count()) last_page = layout.page_count();
  for (uint32_t page = first_page - 1; page < last_page; ++page) {
    if (!page_header()) [[unlikely]] return fail();
    // Latin-1 (Windows 19U), Courier-like fixed pitch at 10 cpi, 6 lpi, no top margin, LF as CR+LF.
    bool ok = out_.put8(kEsc) && put("(19U") && out_.put8(kEsc) && put("(s0p10h12v0s0b3T") && out_.put8(kEsc) && put("&l6D") && out_.put8(kEsc) &&
              put("&l0E") && out_.put8(kEsc) && put_number("&l", geometry.lines, "F") && out_.put8(kEsc) && put("&k2G") && out_.put8(kEsc) &&
              put("&a0L") && out_.put8(kEsc) && put("*p0X") && out_.put8(kEsc) && put("*p0Y");
    for (uint32_t line = 0; ok && line < layout.line_count(page); ++line) {
      if (line > 0) ok = put("\r\n");
      ok = ok && out_.append(layout.line(page, line));
    }
    ok = ok && put("\f");
    if (!ok) [[unlikely]] return fail();
    ++pages_;
  }
  return true;
}

bool PrintJob::add_postscript(ConstByteView program) {
  if (!begun_ || finished_ || failed_ || in_raster_) return false;
  if (settings_.language != PrinterLanguage::PostScript) [[unlikely]] return fail();
  if (!out_.append(program)) [[unlikely]] return fail();
  ++pages_;  // (the program decides how many pages it prints; this counts programs)
  return true;
}

// ---- Streamed raster pages -----------------------------------------------------------------------------------------------

// ASCII85 (PostScript's ASCII85Decode): four bytes become five characters from '!', a group of zeros 'z'; lines are kept short.
bool PrintJob::put_ascii85(ConstByteView data) {
  for (const uint8_t b : data) {
    a85_[a85_count_++] = b;
    if (a85_count_ < 4) continue;
    a85_count_ = 0;
    uint32_t v = (uint32_t(a85_[0]) << 24) | (uint32_t(a85_[1]) << 16) | (uint32_t(a85_[2]) << 8) | a85_[3];
    uint8_t chars[6];
    uint32_t n = 5;
    if (v == 0) {
      chars[0] = 'z';
      n = 1;
    } else {
      for (int i = 4; i >= 0; --i) {
        chars[i] = static_cast<uint8_t>('!' + v % 85);
        v /= 85;
      }
    }
    if (!out_.append(ConstByteView(chars, n))) [[unlikely]] return false;
    a85_column_ += n;
    if (a85_column_ >= 75) {
      if (!out_.put8('\n')) [[unlikely]] return false;
      a85_column_ = 0;
    }
  }
  return true;
}

bool PrintJob::flush_ascii85() {
  if (a85_count_) {
    const uint32_t n = a85_count_;
    for (uint32_t i = n; i < 4; ++i) a85_[i] = 0;
    uint32_t v = (uint32_t(a85_[0]) << 24) | (uint32_t(a85_[1]) << 16) | (uint32_t(a85_[2]) << 8) | a85_[3];
    uint8_t chars[5];
    for (int i = 4; i >= 0; --i) {
      chars[i] = static_cast<uint8_t>('!' + v % 85);
      v /= 85;
    }
    if (!out_.append(ConstByteView(chars, n + 1))) [[unlikely]] return false;   // a partial group: one more character than bytes
  }
  a85_count_ = 0;
  a85_column_ = 0;
  return put("~>\n");
}

// The page device of a PostScript job, set once before its first raster page.
bool PrintJob::postscript_setup() {
  if (postscript_ready_) return true;
  postscript_ready_ = true;
  const PaperInfo& p = paper_info(settings_.paper);
  // Points (1/72 inch) from tenths of a millimetre (254 to the inch), rounded.
  const uint32_t w = ((settings_.landscape ? p.height_mm10 : p.width_mm10) * 72 + 127) / 254, h = ((settings_.landscape ? p.width_mm10 : p.height_mm10) * 72 + 127) / 254;
  bool ok = put("%!PS-Adobe-3.0\n%%Creator: TheoryCraftOS\n%%EndComments\n");
  ok = ok && put_number("<< /PageSize [", w, "") && put_number(" ", h, "] ") && put_number("/NumCopies ", settings_.copies, " ");
  ok = ok && put(settings_.duplex == Duplex::OneSided ? "/Duplex false " : settings_.duplex == Duplex::LongEdge ? "/Duplex true /Tumble false " : "/Duplex true /Tumble true ");
  if (settings_.source == PaperSource::Manual) ok = ok && put("/ManualFeed true ");
  return ok && put(">> setpagedevice\n");
}

bool PrintJob::begin_raster(uint32_t width, uint32_t height, RasterFormat format) {
  if (!begun_ || finished_ || failed_ || in_raster_) return false;
  if (width == 0 || height == 0 || width > page_width() || height > page_height()) [[unlikely]] return fail();
  if (format == RasterFormat::Rgb && !settings_.color) [[unlikely]] return fail();
  const bool pcl = settings_.language == PrinterLanguage::Pcl;
  if (pcl && format == RasterFormat::Gray) [[unlikely]] return fail();
  const uint64_t row = raster_row_bytes(width, format);
  release_view(allocator_, packed_);
  packed_ = allocate_view<uint8_t>(allocator_, row + row / 128 + 2);
  if (packed_.empty()) [[unlikely]] return fail();
  raster_width_ = width;
  raster_height_ = height;
  raster_rows_ = 0;
  raster_format_ = format;
  in_raster_ = true;
  bool ok = true;
  if (pcl) {
    ok = page_header() && out_.put8(kEsc) && put_number("*t", settings_.dpi, "R");
    if (format == RasterFormat::Rgb) {
      static const uint8_t kRgbDirect[6] = {0, 3, 8, 8, 8, 8};   // RGB colour space, direct by pixel, 8 bits an index and a primary
      ok = ok && out_.put8(kEsc) && put("*v6W") && out_.append(ConstByteView(kRgbDirect, 6));
      pcl_color_used_ = true;
    } else if (pcl_color_used_) {
      ok = ok && out_.put8(kEsc) && put("*r1U");   // one plane, black and white again after a colour page
    }
    ok = ok && out_.put8(kEsc) && put_number("*r", width, "S") && out_.put8(kEsc) && put_number("*r", height, "T");
    ok = ok && out_.put8(kEsc) && put("*p0X") && out_.put8(kEsc) && put("*p0Y");
    ok = ok && out_.put8(kEsc) && put("*r1A") && out_.put8(kEsc) && put("*b2M");
  } else {
    // Dots as the unit, the image at the top left of the printable area (PostScript's origin is the bottom left of the sheet).
    const PaperInfo& p = paper_info(settings_.paper);
    const uint32_t sheet_h = mm10_to_pixels(settings_.landscape ? p.width_mm10 : p.height_mm10, settings_.dpi);
    const uint32_t margin = mm10_to_pixels(printer_.unprintable_mm10, settings_.dpi);
    const uint32_t bottom = sheet_h > margin + height ? sheet_h - margin - height : 0;
    ok = postscript_setup() && put("gsave\n") && put_number("72 ", settings_.dpi, " div dup scale\n");
    ok = ok && put_number("", margin, " ") && put_number("", bottom, " translate\n") && put_number("", width, " ") && put_number("", height, " scale\n");
    ok = ok && put(format == RasterFormat::Rgb ? "/DeviceRGB setcolorspace\n" : "/DeviceGray setcolorspace\n");
    ok = ok && put_number("<< /ImageType 1 /Width ", width, "") && put_number(" /Height ", height, "");
    ok = ok && put(format == RasterFormat::Mono ? " /BitsPerComponent 1 /Decode [1 0]" : format == RasterFormat::Gray ? " /BitsPerComponent 8 /Decode [0 1]" : " /BitsPerComponent 8 /Decode [0 1 0 1 0 1]");
    ok = ok && put_number(" /ImageMatrix [", width, " 0 0 ") && put_number("-", height, " 0 ") && put_number("", height, "]");
    ok = ok && put(" /DataSource currentfile /ASCII85Decode filter /RunLengthDecode filter >> image\n");
    a85_count_ = a85_column_ = 0;
  }
  return ok ? true : fail();
}

bool PrintJob::add_raster_row(ConstByteView row) {
  if (!in_raster_ || failed_) return false;
  const uint64_t bytes = raster_row_bytes(raster_width_, raster_format_);
  if (row.size() != bytes || raster_rows_ >= raster_height_) [[unlikely]] return fail();
  ++raster_rows_;
  bool ok = true;
  if (settings_.language == PrinterLanguage::Pcl) {
    uint64_t used = bytes;
    if (raster_format_ == RasterFormat::Mono)
      while (used > 0 && row[used - 1] == 0) --used;   // the rest of a mono line is white anyway (a colour line pads with black)
    if (used == 0) {
      ok = out_.put8(kEsc) && put("*b0W");
    } else {
      const uint32_t n = packbits(row.data(), static_cast<uint32_t>(used), packed_.data());
      ok = out_.put8(kEsc) && put_number("*b", n, "W") && out_.append(ConstByteView(packed_.data(), n));
    }
  } else {
    // PackBits never writes 128, the RunLengthDecode end-of-data code, so each row's runs can follow the last.
    const uint32_t n = packbits(row.data(), static_cast<uint32_t>(bytes), packed_.data());
    ok = put_ascii85(ConstByteView(packed_.data(), n));
  }
  return ok ? true : fail();
}

bool PrintJob::end_raster() {
  if (!in_raster_ || failed_) return false;
  bool ok = true;
  if (settings_.language == PrinterLanguage::Pcl) {
    ok = out_.put8(kEsc) && put(raster_format_ == RasterFormat::Rgb ? "*rC" : "*rB") && put("\f");
  } else {
    // PostScript reads exactly Height rows: the ones not given are white.
    const uint64_t bytes = raster_row_bytes(raster_width_, raster_format_);
    const uint8_t white = raster_format_ == RasterFormat::Mono ? 0x00 : 0xFF;
    while (ok && raster_rows_ < raster_height_) {
      ++raster_rows_;
      // A row of one value: runs of 128.
      for (uint64_t left = bytes; ok && left > 0;) {
        const uint32_t run = left < 128 ? static_cast<uint32_t>(left) : 128;
        uint8_t code[2] = {static_cast<uint8_t>(run == 1 ? 0 : 257 - run), white};
        ok = put_ascii85(ConstByteView(code, 2));
        left -= run;
      }
    }
    const uint8_t eod = 128;
    ok = ok && put_ascii85(ConstByteView(&eod, 1)) && flush_ascii85() && put("grestore\nshowpage\n");
  }
  in_raster_ = false;
  release_view(allocator_, packed_);
  packed_ = ArrayView<uint8_t>();
  if (!ok) [[unlikely]] return fail();
  ++pages_;
  return true;
}

bool PrintJob::finish() {
  if (!begun_ || finished_ || failed_ || in_raster_) return false;
  finished_ = true;
  bool ok = true;
  if (settings_.language == PrinterLanguage::Pcl) ok = out_.put8(kEsc) && put("E");  // reset
  else ok = (!postscript_ready_ || put("%%EOF\n")) && out_.put8(0x04);                 // end of PostScript job
  ok = ok && put_uel() && put("@PJL EOJ\r\n") && put_uel();
  return ok ? true : fail();
}

}  // namespace hardware
