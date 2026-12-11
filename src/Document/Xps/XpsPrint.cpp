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

#include "Document/Xps/XpsPrint.hpp"
#include "Hardware/Printer/PrintJob.hpp"
#include "Utility/AllocatedView.hpp"

namespace document::xps {

using hardware::JobSettings;
using hardware::PaperSize;
using hardware::PrinterInfo;
using hardware::PrinterLanguage;

namespace {

constexpr uint64_t kBandBytes = 8u << 20;   // the most a band of a page may take

// The paper whose size (either way round) is within 2 mm of `w` x `h` micrometres.
bool paper_of_size(uint32_t w_um, uint32_t h_um, PaperSize* out) {
  for (uint8_t i = 0; i < static_cast<uint8_t>(PaperSize::Count); ++i) {
    const hardware::PaperInfo& p = hardware::paper_info(static_cast<PaperSize>(i));
    const int64_t pw = int64_t{p.width_mm10} * 100, ph = int64_t{p.height_mm10} * 100;
    auto near = [](int64_t a, int64_t b) { return (a > b ? a - b : b - a) <= 2000; };
    if ((near(pw, w_um) && near(ph, h_um)) || (near(pw, h_um) && near(ph, w_um))) {
      *out = static_cast<PaperSize>(i);
      return true;
    }
  }
  return false;
}

uint16_t snap_dpi(uint32_t want, const PrinterInfo& printer) {
  const uint32_t limit = printer.max_dpi;
  if (want >= 1200 && limit >= 1200) return 1200;
  if (want >= 600 && limit >= 600) return 600;
  return 300;
}

// Grey level of an opaque premultiplied pixel (the band starts white, so every pixel is opaque).
uint8_t gray_of(uint32_t p) { return static_cast<uint8_t>((77 * ((p >> 16) & 255) + 150 * ((p >> 8) & 255) + 29 * (p & 255) + 128) >> 8); }

}  // namespace

Matrix page_to_printable(double width, double height, uint32_t dpi, uint32_t sheet_w, uint32_t sheet_h, uint32_t margin, bool reverse) {
  Matrix m;
  double w = width, h = height;
  const bool page_landscape = width > height, sheet_landscape = sheet_w > sheet_h;
  if (width != height && sheet_w != sheet_h && page_landscape != sheet_landscape) {
    m = Matrix{0, 1, -1, 0, height, 0};   // a quarter turn clockwise
    w = height;
    h = width;
  }
  if (reverse) {
    m = m.then(Matrix{-1, 0, 0, -1, w, h});
  }
  double scale = dpi / 96.0, ox = 0, oy = 0;
  if (w * scale > sheet_w || h * scale > sheet_h) {
    const double sx = sheet_w / w, sy = sheet_h / h;
    scale = sx < sy ? sx : sy;
    ox = (sheet_w - w * scale) / 2;
    oy = (sheet_h - h * scale) / 2;
  }
  return m.then(Matrix::scale(scale, scale)).then(Matrix::translate(ox - margin, oy - margin));
}

Status xps_job_settings(XpsDocument& document, const PrinterInfo& printer, const XpsPrintRequest& request, JobSettings* out, bool* reverse) {
  *out = JobSettings();
  out->name = request.job_name;
  if (printer.supports(PrinterLanguage::PostScript)) out->language = PrinterLanguage::PostScript;
  else if (printer.supports(PrinterLanguage::Pcl)) out->language = PrinterLanguage::Pcl;
  else [[unlikely]] return Status::Unprintable;
  PrintTicket ticket;
  if (document.page_count() > 0) {
    const Status s = document.print_ticket(0, &ticket);
    if (s != Status::Ok) [[unlikely]] return s;
  } else {
    const Status s = document.job_ticket(&ticket);
    if (s != Status::Ok) [[unlikely]] return s;
  }
  const PageInfo* first = document.page_count() > 0 ? &document.package().pages()[0] : nullptr;
  // Paper: what the user chose, else the ticket's, else the size of the first page, else A4 or Letter.
  bool have_paper = false;
  PaperSize paper = PaperSize::A4;
  if (request.force_paper) {
    paper = request.paper;
    have_paper = true;
  } else if (ticket.paper != TicketPaper::Unset && ticket.paper != TicketPaper::Other) {
    paper = static_cast<PaperSize>(static_cast<uint8_t>(ticket.paper) - 1);
    have_paper = true;
  } else if (ticket.media_width_um && ticket.media_height_um) {
    have_paper = paper_of_size(ticket.media_width_um, ticket.media_height_um, &paper);
  }
  if (!have_paper && first && first->width > 0 && first->height > 0)
    have_paper = paper_of_size(static_cast<uint32_t>(first->width * 25400 / 96), static_cast<uint32_t>(first->height * 25400 / 96), &paper);
  if (!have_paper || !printer.supports(paper)) {
    const PaperSize fallback[] = {PaperSize::A4, PaperSize::Letter, PaperSize::Legal, PaperSize::A5, PaperSize::Executive, PaperSize::B5, PaperSize::A6, PaperSize::Monarch};
    bool found = false;
    if (have_paper && !printer.supports(paper) && request.force_paper) [[unlikely]] return Status::Unprintable;   // the user's choice is not there
    for (const PaperSize p : fallback) {
      if (printer.supports(p)) {
        paper = p;
        found = true;
        break;
      }
    }
    if (!found) [[unlikely]] return Status::Unprintable;
  }
  out->paper = paper;
  // Orientation: the user's, the ticket's, else the shape of the first page.
  bool rev = false;
  if (request.force_orientation) {
    out->landscape = request.landscape;
  } else if (ticket.orientation != TicketOrientation::Unset) {
    out->landscape = ticket.orientation == TicketOrientation::Landscape || ticket.orientation == TicketOrientation::ReverseLandscape;
    rev = ticket.orientation == TicketOrientation::ReversePortrait || ticket.orientation == TicketOrientation::ReverseLandscape;
  } else if (first) {
    out->landscape = first->width > first->height;
  }
  if (reverse) *reverse = rev;
  out->dpi = snap_dpi(request.dpi ? request.dpi : ticket.dpi_x ? (ticket.dpi_x > ticket.dpi_y ? ticket.dpi_x : ticket.dpi_y) : printer.native_dpi, printer);
  const uint32_t copies = request.copies ? request.copies : ticket.copies ? ticket.copies : 1;
  out->copies = static_cast<uint16_t>(copies > 999 ? 999 : copies);
  out->toner_save = request.toner_save || (ticket.draft_set && ticket.draft);
  // Two-sided only on a printer that has a duplexer (else one-sided, as a Windows driver without one prints it).
  if (printer.duplex && ticket.duplex == TicketDuplex::LongEdge) out->duplex = hardware::Duplex::LongEdge;
  else if (printer.duplex && ticket.duplex == TicketDuplex::ShortEdge) out->duplex = hardware::Duplex::ShortEdge;
  out->color = printer.color && !request.force_mono && (ticket.color == TicketColor::Unset || ticket.color == TicketColor::Color);
  switch (ticket.bin) {
    case TicketBin::Manual: out->source = hardware::PaperSource::Manual; break;
    case TicketBin::Tray1: out->source = hardware::PaperSource::Tray1; break;
    case TicketBin::Tray2: out->source = hardware::PaperSource::Tray2; break;
    default: out->source = hardware::PaperSource::Auto; break;
  }
  return Status::Ok;
}

Status build_xps_job(allocators::IAllocator& allocator, const PrinterInfo& printer, ConstByteView xps, const XpsPrintRequest& request, ByteBuffer* job_out,
                     uint32_t* pages_out) {
  if (pages_out) *pages_out = 0;
  XpsDocument document(allocator);
  Status s = document.open(xps);
  if (s != Status::Ok) [[unlikely]] return s;
  JobSettings settings;
  bool reverse = false;
  s = xps_job_settings(document, printer, request, &settings, &reverse);
  if (s != Status::Ok) [[unlikely]] return s;
  const uint32_t count = document.page_count();
  const uint32_t first = request.first_page ? request.first_page : 1;
  const uint32_t last = request.last_page && request.last_page < count ? request.last_page : count;
  if (count == 0 || first > last) [[unlikely]] return Status::BadArgument;

  hardware::PrintJob job(allocator, printer, settings);
  if (!job.begin()) [[unlikely]] return Status::Unprintable;
  const uint32_t width = job.page_width(), height = job.page_height();
  const hardware::PaperInfo& paper = hardware::paper_info(settings.paper);
  const uint32_t sheet_w = hardware::mm10_to_pixels(settings.landscape ? paper.height_mm10 : paper.width_mm10, settings.dpi);
  const uint32_t sheet_h = hardware::mm10_to_pixels(settings.landscape ? paper.width_mm10 : paper.height_mm10, settings.dpi);
  const uint32_t margin = hardware::mm10_to_pixels(printer.unprintable_mm10, settings.dpi);
  const hardware::RasterFormat format =
      settings.color ? hardware::RasterFormat::Rgb : settings.language == PrinterLanguage::Pcl ? hardware::RasterFormat::Mono : hardware::RasterFormat::Gray;
  uint32_t band = static_cast<uint32_t>(kBandBytes / (uint64_t{width} * 4));
  band = band < 1 ? 1 : band > height ? height : band;
  ArrayView<uint32_t> pixels = allocate_view<uint32_t>(allocator, uint64_t{width} * band);
  ArrayView<uint8_t> row = allocate_view<uint8_t>(allocator, hardware::PrintJob::raster_row_bytes(width, format));
  ArrayView<uint8_t> gray = allocate_view<uint8_t>(allocator, width);
  hardware::RowHalftoner halftoner(allocator);
  auto done = [&](Status result) {
    release_view(allocator, pixels);
    release_view(allocator, row);
    release_view(allocator, gray);
    return result;
  };
  if (pixels.empty() || row.empty() || gray.empty()) [[unlikely]] return done(Status::OutOfMemory);
  for (uint32_t number = first; number <= last; ++number) {
    XpsPage page(document);
    s = page.load(number - 1);
    if (s != Status::Ok) [[unlikely]] return done(s);
    const Matrix to_device = page_to_printable(page.width(), page.height(), settings.dpi, sheet_w, sheet_h, margin, reverse);
    if (!job.begin_raster(width, height, format)) [[unlikely]] return done(Status::OutOfMemory);
    if (format == hardware::RasterFormat::Mono && !halftoner.init(width, request.halftone)) [[unlikely]] return done(Status::OutOfMemory);
    for (uint32_t y = 0; y < height; y += band) {
      const uint32_t rows = y + band <= height ? band : height - y;
      ArrayView<uint32_t> view = pixels.first(uint64_t{width} * rows);
      view.fill(0xFFFFFFFFu);
      s = page.render(to_device.then(Matrix::translate(0, -static_cast<double>(y))), RenderTarget{view, width, rows, width});
      if (s != Status::Ok) [[unlikely]] return done(s);
      for (uint32_t r = 0; r < rows; ++r) {
        const ArrayView<uint32_t> line = view.subview(uint64_t{r} * width, width);
        bool ok = true;
        if (format == hardware::RasterFormat::Rgb) {
          for (uint32_t x = 0; x < width; ++x) {
            const uint32_t p = line[x];
            row[uint64_t{x} * 3] = static_cast<uint8_t>(p >> 16);
            row[uint64_t{x} * 3 + 1] = static_cast<uint8_t>(p >> 8);
            row[uint64_t{x} * 3 + 2] = static_cast<uint8_t>(p);
          }
        } else if (format == hardware::RasterFormat::Gray) {
          for (uint32_t x = 0; x < width; ++x) row[x] = gray_of(line[x]);
        } else {
          for (uint32_t x = 0; x < width; ++x) gray[x] = gray_of(line[x]);
          ok = halftoner.row(gray, y + r, row);
        }
        if (!ok || !job.add_raster_row(row)) [[unlikely]] return done(Status::OutOfMemory);
      }
    }
    if (!job.end_raster()) [[unlikely]] return done(Status::OutOfMemory);
  }
  if (!job.finish()) [[unlikely]] return done(Status::OutOfMemory);
  if (!job_out->append(job.bytes())) [[unlikely]] return done(Status::OutOfMemory);
  if (pages_out) *pages_out = last - first + 1;
  return done(Status::Ok);
}

}  // namespace document::xps
