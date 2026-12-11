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

#pragma once
#include "Hardware/Printer/Halftone.hpp"
#include "Hardware/Printer/TextLayout.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace hardware {

// Builds the bytes of one print job for a printer that speaks PJL with PCL 5e (the language of nearly every laser printer) or
// PostScript: a PJL header that names the job and sets the resolution and toner saving, the page description, and the PJL
// trailer. The result goes to IPrinter::submit().
//
//   PrintJob job(allocator, printer.info(), settings);
//   job.begin();
//   job.add_page(bitmap);  or  job.add_text("Hello\n");   (PCL jobs)
//   job.finish();
//   printer.submit(job.bytes(), settings.name);
//
// A PCL job is made of pages: add_page() prints a bitmap (rows are run-length compressed with PackBits and blank rows are
// skipped, so a mostly white page is small) and add_text() prints text in a fixed-pitch font (10 characters per inch,
// 6 lines per inch, UTF-8 in, Latin-1 out, long lines wrapped, new pages as needed) starting on a fresh page. A PostScript job
// is one program given to add_postscript().
//
// Raster pages can also be streamed a row at a time, so that a page at 600 or 1200 dpi never has to be held whole (the XPS printing path
// draws a page in bands):
//
//   job.begin_raster(job.page_width(), job.page_height(), RasterFormat::Rgb);
//   for each row: job.add_raster_row(row);
//   job.end_raster();
//
// In PCL a Mono page is PCL 5e raster graphics and an Rgb page PCL 5c direct-by-pixel colour (ESC*v6W); Gray is not a PCL raster format.
// In PostScript every format is an image operator (1-bit, 8-bit grey or 24-bit RGB colorimage) fed by RunLengthDecode inside
// ASCII85Decode, on a page set up with setpagedevice (paper size, copies, duplex) and placed on the printable area. Duplex is sent as PJL
// (DUPLEX, BINDING) and, in PCL, with ESC&l#S on each page.
enum class RasterFormat : uint8_t {
  Mono,   // (width + 7) / 8 bytes a row, 1 = toner, most significant bit first
  Gray,   // width bytes, 0 = black, 255 = white (PostScript only)
  Rgb,    // width * 3 bytes R, G, B (needs JobSettings::color)
};

class PrintJob {
 public:
  PrintJob(allocators::IAllocator& allocator, const PrinterInfo& printer, const JobSettings& settings)
      : allocator_(allocator), printer_(printer), settings_(settings), out_(allocator) {}

  // Checks the settings against the printer (language, paper size, resolution) and writes the job header. False if the
  // printer cannot do what was asked or memory ran out.
  bool begin();
  bool add_page(const PageBitmap& page);
  // Prints only the pages first_page .. last_page of the layout (counted from 1; 0 for the last means to the end). Pages beyond the text
  // are not printed, so a range past the end prints nothing (pages() stays as it was).
  bool add_text(StringView utf8, uint32_t first_page = 1, uint32_t last_page = 0);
  bool add_postscript(ConstByteView program);
  // A streamed raster page of width x height dots (at most page_width() x page_height()), placed at the top left of the printable area.
  [[nodiscard]] bool begin_raster(uint32_t width, uint32_t height, RasterFormat format);
  [[nodiscard]] bool add_raster_row(ConstByteView row);
  // Ends the page (rows not given are white).
  [[nodiscard]] bool end_raster();
  static uint64_t raster_row_bytes(uint32_t width, RasterFormat format) {
    return format == RasterFormat::Mono ? (uint64_t{width} + 7) / 8 : format == RasterFormat::Gray ? width : uint64_t{width} * 3;
  }

  // Writes the trailer. After this bytes() is the whole job.
  bool finish();

  ConstByteView bytes() const { return out_.view(); }
  uint32_t pages() const { return pages_; }
  bool failed() const { return failed_; }

  // The size of a page of this job's bitmaps: the printable area of the paper at the job's resolution.
  uint32_t page_width() const;
  uint32_t page_height() const;

 private:
  bool put(const char* text);
  bool put_number(const char* before, uint32_t value, const char* after);
  bool page_header();
  bool fail() {
    failed_ = true;
    return false;
  }
  bool put_uel();
  bool put_ascii85(ConstByteView data);
  bool flush_ascii85();
  bool postscript_setup();

  allocators::IAllocator& allocator_;
  const PrinterInfo& printer_;
  JobSettings settings_;
  ByteBuffer out_;
  uint32_t pages_ = 0;
  bool begun_ = false, finished_ = false, failed_ = false;
  // The raster page being streamed.
  ArrayView<uint8_t> packed_;
  uint32_t raster_width_ = 0, raster_height_ = 0, raster_rows_ = 0;
  RasterFormat raster_format_ = RasterFormat::Mono;
  bool in_raster_ = false, postscript_ready_ = false, pcl_color_used_ = false;
  uint8_t a85_[4] = {};
  uint32_t a85_count_ = 0, a85_column_ = 0;

 public:
  ~PrintJob() { release_view(allocator_, packed_); }
  PrintJob(const PrintJob&) = delete;
  PrintJob& operator=(const PrintJob&) = delete;
};

}  // namespace hardware
