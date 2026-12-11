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

#include "Document/Xps/XpsPrintDriver.hpp"
#include "Utility/ByteStream.hpp"
#include "Utility/Utf16.hpp"

namespace document::xps {

using hardware::Duplex;
using hardware::PaperSize;
using hardware::PaperSource;
using hardware::PrinterLanguage;

namespace {

constexpr uint8_t kPaperCount = static_cast<uint8_t>(PaperSize::Count);

struct PaperNames {
  int16_t dmpaper;
  const char* form;   // Windows' form name
  const char* psk;    // Print Schema keyword
  const char* display;
};
// In PaperSize order.
constexpr PaperNames kPaperNames[kPaperCount] = {
    {devmode::kPaperA4, "A4", "ISOA4", "A4"},
    {devmode::kPaperLetter, "Letter", "NorthAmericaLetter", "Letter"},
    {devmode::kPaperLegal, "Legal", "NorthAmericaLegal", "Legal"},
    {devmode::kPaperExecutive, "Executive", "NorthAmericaExecutive", "Executive"},
    {devmode::kPaperA5, "A5", "ISOA5", "A5"},
    {devmode::kPaperB5, "B5 (JIS)", "JISB5", "B5 (JIS)"},
    {devmode::kPaperA6, "A6", "ISOA6", "A6"},
    {devmode::kPaperMonarch, "Envelope Monarch", "NorthAmericaMonarchEnvelope", "Envelope Monarch"},
};

// The order a printer's default paper is chosen in (as build_xps_job falls back).
constexpr PaperSize kDefaultOrder[kPaperCount] = {PaperSize::A4, PaperSize::Letter, PaperSize::Legal, PaperSize::A5,
                                                  PaperSize::Executive, PaperSize::B5, PaperSize::A6, PaperSize::Monarch};

struct BinNames {
  int16_t dmbin;
  PaperSource source;
  const char* name;      // DC_BINNAMES (at most 24 characters)
  const char* option;    // the Print Schema option, psk: or the driver's namespace
  bool psk;
};
constexpr BinNames kBins[] = {
    {devmode::kBinAuto, PaperSource::Auto, "Automatically Select", "AutoSelect", true},
    {devmode::kBinManual, PaperSource::Manual, "Manual Feed", "Manual", true},
    {devmode::kBinUpper, PaperSource::Tray1, "Tray 1", "Cassette", true},
    {devmode::kBinLower, PaperSource::Tray2, "Tray 2", "Tray2", false},
};

// DMBIN_CASSETTE (a tray), read as tray 1.
constexpr int16_t kBinCassette = 14;

bool paper_of_mm10(uint32_t width, uint32_t length, PaperSize* out) {
  for (uint8_t i = 0; i < kPaperCount; ++i) {
    const hardware::PaperInfo& p = hardware::paper_info(static_cast<PaperSize>(i));
    auto near = [](uint32_t a, uint32_t b) { return (a > b ? a - b : b - a) <= 20; };   // within 2 mm
    if ((near(width, p.width_mm10) && near(length, p.height_mm10)) || (near(width, p.height_mm10) && near(length, p.width_mm10))) {
      *out = static_cast<PaperSize>(i);
      return true;
    }
  }
  return false;
}

// A UTF-16 name of `chars` WCHARs, cut there or padded with zeros (the fixed-size string buffers of DeviceCapabilitiesW and DEVMODEW).
bool put_wide(ByteBuffer* out, StringView text, uint32_t chars) {
  uint32_t n = 0;
  for (const char c : text) {
    if (n == chars) break;
    if (!out->put16(static_cast<uint8_t>(c))) [[unlikely]] return false;   // (every name here is ASCII)
    ++n;
  }
  return out->put_zeros(uint64_t{chars - n} * 2);
}

// An ASCII copy of a WCHAR name, for comparing a DEVMODE's dmFormName (non-ASCII characters never match a form name here).
uint32_t narrow_name(ConstByteView wide, char* out, uint32_t capacity) {
  uint32_t n = 0;
  for (uint64_t i = 0; i + 1 < wide.size() && n + 1 < capacity; i += 2) {
    const uint32_t c = wide[i] | (wide[i + 1] << 8);
    if (c == 0) break;
    out[n++] = c < 0x80 ? static_cast<char>(c) : '?';
  }
  out[n] = 0;
  return n;
}

// The Print Schema document under construction.
class XmlOut {
 public:
  explicit XmlOut(ByteBuffer* out) : out_(out) {}
  XmlOut& raw(StringView text) {
    ok_ = ok_ && out_->append(text.bytes());
    return *this;
  }
  XmlOut& number(int64_t value) {
    char digits[24];
    uint32_t n = 0;
    const bool negative = value < 0;
    uint64_t v = negative ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value);
    do {
      digits[n++] = static_cast<char>('0' + v % 10);
      v /= 10;
    } while (v);
    if (negative) digits[n++] = '-';
    char text[24];
    for (uint32_t i = 0; i < n; ++i) text[i] = digits[n - 1 - i];
    return raw(StringView(text, n));
  }
  // An option of a feature, with no properties.
  XmlOut& option(StringView qname) { return raw("<psf:Option name=\"").raw(qname).raw("\"/>"); }
  XmlOut& open_option(StringView qname) { return raw("<psf:Option name=\"").raw(qname).raw("\">"); }
  XmlOut& open_feature(StringView name) { return raw("<psf:Feature name=\"psk:").raw(name).raw("\">"); }
  XmlOut& integer_value(int64_t v) { return raw("<psf:Value xsi:type=\"xsd:integer\">").number(v).raw("</psf:Value>"); }
  XmlOut& scored_integer(StringView name, int64_t v) {
    return raw("<psf:ScoredProperty name=\"psk:").raw(name).raw("\">").integer_value(v).raw("</psf:ScoredProperty>");
  }
  XmlOut& scored_qname(StringView name, StringView qname) {
    return raw("<psf:ScoredProperty name=\"psk:").raw(name).raw("\"><psf:Value xsi:type=\"xsd:QName\">").raw(qname).raw("</psf:Value></psf:ScoredProperty>");
  }
  XmlOut& property_integer(StringView qname, int64_t v) { return raw("<psf:Property name=\"").raw(qname).raw("\">").integer_value(v).raw("</psf:Property>"); }
  XmlOut& property_qname(StringView qname, StringView value) {
    return raw("<psf:Property name=\"").raw(qname).raw("\"><psf:Value xsi:type=\"xsd:QName\">").raw(value).raw("</psf:Value></psf:Property>");
  }
  // (display names are this file's own text: no markup to escape)
  XmlOut& property_string(StringView qname, StringView value) {
    return raw("<psf:Property name=\"").raw(qname).raw("\"><psf:Value xsi:type=\"xsd:string\">").raw(value).raw("</psf:Value></psf:Property>");
  }
  XmlOut& display_name(StringView text) { return property_string("psk:DisplayName", text); }
  XmlOut& pick_one() { return property_qname("psf:SelectionType", "psk:PickOne"); }
  bool ok() const { return ok_; }

 private:
  ByteBuffer* out_;
  bool ok_ = true;
};

constexpr StringView kRootNamespaces =
    " xmlns:psf=\"http://schemas.microsoft.com/windows/2003/08/printing/printschemaframework\""
    " xmlns:psk=\"http://schemas.microsoft.com/windows/2003/08/printing/printschemakeywords\""
    " xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\""
    " xmlns:tcos=\"http://schemas.theorycraftos.org/printing/2026/driver\" version=\"1\">";

const char* kResolutionOptions[3] = {"tcos:Resolution300", "tcos:Resolution600", "tcos:Resolution1200"};
uint32_t resolution_slot(uint16_t dpi) { return dpi >= 1200 ? 2 : dpi >= 600 ? 1 : 0; }

void paper_option(XmlOut& x, PaperSize p, bool capabilities) {
  const hardware::PaperInfo& info = hardware::paper_info(p);
  const PaperNames& n = kPaperNames[static_cast<uint8_t>(p)];
  x.raw("<psf:Option name=\"psk:").raw(n.psk).raw("\">");
  if (capabilities) x.display_name(n.display);
  x.scored_integer("MediaSizeWidth", int64_t{info.width_mm10} * 100).scored_integer("MediaSizeHeight", int64_t{info.height_mm10} * 100).raw("</psf:Option>");
}

const char* color_option(const DriverSettings& s) { return s.color ? "psk:Color" : s.monochrome ? "psk:Monochrome" : "psk:Grayscale"; }

void color_option_body(XmlOut& x, StringView name, uint32_t bits, bool capabilities, StringView display) {
  x.open_option(name);
  if (capabilities) x.display_name(display);
  x.scored_integer("DeviceBitsPerPixel", bits).scored_integer("DriverBitsPerPixel", bits).raw("</psf:Option>");
}

void resolution_option(XmlOut& x, uint16_t dpi, bool capabilities) {
  x.open_option(kResolutionOptions[resolution_slot(dpi)]);
  if (capabilities) {
    char text[16];
    uint32_t n = 0;
    uint32_t v = dpi;
    char digits[8];
    uint32_t d = 0;
    do {
      digits[d++] = static_cast<char>('0' + v % 10);
      v /= 10;
    } while (v);
    while (d) text[n++] = digits[--d];
    const char* suffix = " dpi";
    for (const char* c = suffix; *c; ++c) text[n++] = *c;
    x.display_name(StringView(text, n));
  }
  x.scored_integer("ResolutionX", dpi).scored_integer("ResolutionY", dpi).raw("</psf:Option>");
}

const BinNames& bin_of(PaperSource source) {
  for (const BinNames& b : kBins)
    if (b.source == source) return b;
  return kBins[0];
}

void bin_option(XmlOut& x, const BinNames& b, bool capabilities) {
  const StringView prefix = b.psk ? StringView("psk:") : StringView("tcos:");
  x.raw("<psf:Option name=\"").raw(prefix).raw(b.option).raw("\"");
  if (!capabilities) {
    x.raw("/>");
    return;
  }
  x.raw(">").display_name(b.name).raw("</psf:Option>");
}

}  // namespace

int16_t dmpaper_of(PaperSize paper) { return kPaperNames[static_cast<uint8_t>(paper) % kPaperCount].dmpaper; }
const char* form_name_of(PaperSize paper) { return kPaperNames[static_cast<uint8_t>(paper) % kPaperCount].form; }
const char* psk_paper_of(PaperSize paper) { return kPaperNames[static_cast<uint8_t>(paper) % kPaperCount].psk; }

bool xml_as_utf8(ConstByteView bytes, String* out) {
  out->clear();
  uint8_t b0 = 0, b1 = 0;
  const bool two = bytes.try_get(0, &b0) && bytes.try_get(1, &b1);
  bool le = false, be = false;
  uint64_t skip = 0;
  if (two && b0 == 0xFF && b1 == 0xFE) le = true, skip = 2;
  else if (two && b0 == 0xFE && b1 == 0xFF) be = true, skip = 2;
  else if (two && b0 == '<' && b1 == 0) le = true;
  else if (two && b0 == 0 && b1 == '<') be = true;
  if (!le && !be) {
    uint8_t b2 = 0;
    if (two && b0 == 0xEF && b1 == 0xBB && bytes.try_get(2, &b2) && b2 == 0xBF) skip = 3;
    ConstByteView text = bytes.subview(skip);
    // (a terminating zero some senders add is not part of the document)
    uint64_t n = text.size();
    while (n > 0 && text[n - 1] == 0) --n;
    return out->append(StringView(text.first(n)));
  }
  ConstByteView units = bytes.subview(skip);
  uint64_t count = units.size() / 2;
  auto unit = [&](uint64_t i) -> uint32_t { return be ? (units[2 * i] << 8) | units[2 * i + 1] : units[2 * i] | (units[2 * i + 1] << 8); };
  while (count > 0 && unit(count - 1) == 0) --count;
  if (le) return util::append_utf8_from_utf16le(out, units.first(count * 2));
  // Big endian: a code unit at a time through a little-endian pair.
  for (uint64_t i = 0; i < count; ++i) {
    uint8_t pair[4] = {units[2 * i + 1], units[2 * i], 0, 0};
    uint64_t take = 2;
    const uint32_t u = unit(i);
    if (u >= 0xD800 && u < 0xDC00 && i + 1 < count) {
      pair[2] = units[2 * i + 3];
      pair[3] = units[2 * i + 2];
      take = 4;
      ++i;
    }
    if (!util::append_utf8_from_utf16le(out, ConstByteView(pair, take))) [[unlikely]] return false;
  }
  return true;
}

PrintDriver::PrintDriver(allocators::IAllocator& allocator, const hardware::PrinterInfo& printer, StringView printer_name)
    : allocator_(allocator), printer_(printer) {
  uint32_t n = 0;
  for (const char c : printer_name) {
    if (n + 1 == sizeof name_) break;
    name_[n++] = c;
  }
}

uint32_t PrintDriver::papers(PaperSize out[kPaperCount]) const {
  uint32_t n = 0;
  for (uint8_t i = 0; i < kPaperCount; ++i)
    if (printer_.supports(static_cast<PaperSize>(i))) out[n++] = static_cast<PaperSize>(i);
  return n;
}

uint32_t PrintDriver::resolutions(uint16_t out[3]) const {
  uint32_t n = 0;
  out[n++] = 300;
  if (printer_.max_dpi >= 600) out[n++] = 600;
  if (printer_.max_dpi >= 1200) out[n++] = 1200;
  return n;
}

DriverSettings PrintDriver::defaults() const {
  DriverSettings s;
  for (const PaperSize p : kDefaultOrder) {
    if (printer_.supports(p)) {
      s.paper = p;
      break;
    }
  }
  s.color = printer_.color;
  s.dpi = printer_.native_dpi;
  (void)constrain(&s);
  return s;
}

bool PrintDriver::constrain(DriverSettings* s) const {
  const DriverSettings before = *s;
  if (!printer_.supports(s->paper)) {
    for (const PaperSize p : kDefaultOrder) {
      if (printer_.supports(p)) {
        s->paper = p;
        break;
      }
    }
  }
  s->copies = s->copies < 1 ? 1 : s->copies > kMaxCopies ? kMaxCopies : s->copies;
  if (!printer_.duplex) s->duplex = Duplex::OneSided;
  if (!printer_.color) s->color = false;
  if (s->color) s->monochrome = false;
  // The highest resolution offered that is not above the one asked for (else the lowest).
  uint16_t offered[3];
  const uint32_t count = resolutions(offered);
  uint16_t dpi = offered[0];
  for (uint32_t i = 0; i < count; ++i)
    if (offered[i] <= s->dpi) dpi = offered[i];
  s->dpi = dpi;
  if (static_cast<uint8_t>(s->source) > static_cast<uint8_t>(PaperSource::Tray2)) s->source = PaperSource::Auto;
  return !(before == *s);
}

uint32_t PrintDriver::devmode_fields() const {
  return devmode::kOrientation | devmode::kPaperSize | devmode::kPaperLength | devmode::kPaperWidth | devmode::kCopies | devmode::kDefaultSource |
         devmode::kPrintQuality | devmode::kYResolution | devmode::kTTOption | devmode::kFormName | (printer_.color ? devmode::kColor : 0) |
         (printer_.duplex ? devmode::kDuplex : 0);
}

bool PrintDriver::write_devmode(const DriverSettings& in, ByteBuffer* out) const {
  DriverSettings s = in;
  (void)constrain(&s);
  const hardware::PaperInfo& paper = hardware::paper_info(s.paper);
  const int16_t duplex = s.duplex == Duplex::LongEdge ? devmode::kDuplexVertical : s.duplex == Duplex::ShortEdge ? devmode::kDuplexHorizontal : devmode::kDuplexSimplex;
  const uint64_t start = out->size();
  bool ok = out->reserve_more(devmode::kSize);
  ok = ok && put_wide(out, StringView(name_), 32);                              // dmDeviceName
  ok = ok && out->put16(devmode::kSpecVersion) && out->put16(devmode::kDriverVersion) && out->put16(devmode::kPublicSize) && out->put16(devmode::kPrivateSize);
  ok = ok && out->put32(devmode_fields());
  ok = ok && out->put16(static_cast<uint16_t>(s.landscape ? devmode::kOrientLandscape : devmode::kOrientPortrait));   // dmOrientation
  ok = ok && out->put16(static_cast<uint16_t>(dmpaper_of(s.paper)));            // dmPaperSize
  ok = ok && out->put16(paper.height_mm10) && out->put16(paper.width_mm10);     // dmPaperLength, dmPaperWidth (tenths of a millimetre, portrait)
  ok = ok && out->put16(100) && out->put16(s.copies);                           // dmScale, dmCopies
  ok = ok && out->put16(static_cast<uint16_t>(bin_of(s.source).dmbin));         // dmDefaultSource
  ok = ok && out->put16(s.dpi);                                                 // dmPrintQuality
  ok = ok && out->put16(static_cast<uint16_t>(s.color ? devmode::kColorColor : devmode::kColorMonochrome));   // dmColor
  ok = ok && out->put16(static_cast<uint16_t>(duplex)) && out->put16(s.dpi);    // dmDuplex, dmYResolution
  ok = ok && out->put16(devmode::kTTBitmap) && out->put16(devmode::kCollateFalse);   // dmTTOption, dmCollate
  ok = ok && put_wide(out, StringView(form_name_of(s.paper)), 32);              // dmFormName
  // dmLogPixels, dmBitsPerPel, dmPelsWidth, dmPelsHeight (display members), dmNup, dmDisplayFrequency, dmICMMethod, dmICMIntent,
  // dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight: not used by this driver (not in dmFields).
  ok = ok && out->put_zeros(devmode::kPublicSize - 166);
  // The private part.
  const uint16_t flags = static_cast<uint16_t>((s.reverse ? devmode::kPrivateReverse : 0) | (s.draft ? devmode::kPrivateDraft : 0) |
                                               (!s.color && s.monochrome ? devmode::kPrivateMonochrome : 0));
  ok = ok && out->put32(devmode::kPrivateSignature) && out->put16(1) && out->put16(flags);
  if (!ok) [[unlikely]] {
    out->truncate(start);
    return false;
  }
  return true;
}

bool PrintDriver::read_devmode(ConstByteView devmode, DriverSettings* settings) const {
  if (devmode.size() < devmode::kMinimumSize) [[unlikely]] return false;
  ByteReader r(devmode);
  auto at16 = [&](uint32_t offset) {
    r.seek(offset);
    return r.le16();
  };
  const uint16_t driver_version = at16(66);
  const uint32_t size = at16(68);
  const uint32_t extra = at16(70);
  r.seek(72);
  const uint32_t fields = r.le32();
  if (!r.ok() || size < devmode::kMinimumSize || size + extra > devmode.size()) [[unlikely]] return false;
  DriverSettings s = *settings;
  // A member counts when dmFields names it and dmSize reaches it.
  auto has = [&](uint32_t field, uint32_t offset, uint32_t bytes) { return (fields & field) && offset + bytes <= size; };
  auto member = [&](uint32_t offset) { return static_cast<int16_t>(at16(offset)); };
  if (has(devmode::kOrientation, 76, 2)) {
    const int16_t o = member(76);
    if (o == devmode::kOrientPortrait || o == devmode::kOrientLandscape) s.landscape = o == devmode::kOrientLandscape;
  }
  bool paper_set = false;
  if (has(devmode::kPaperSize, 78, 2)) {
    const int16_t code = member(78);
    for (uint8_t i = 0; i < kPaperCount; ++i) {
      if (kPaperNames[i].dmpaper == code && printer_.supports(static_cast<PaperSize>(i))) {
        s.paper = static_cast<PaperSize>(i);
        paper_set = true;
      }
    }
  }
  if (has(devmode::kPaperLength, 80, 2) && has(devmode::kPaperWidth, 82, 2)) {
    // A size given in tenths of a millimetre overrides dmPaperSize (DEVMODE's rule); one of the papers here, or nothing.
    const int16_t length = member(80), width = member(82);
    PaperSize p;
    if (length > 0 && width > 0 && paper_of_mm10(static_cast<uint32_t>(width), static_cast<uint32_t>(length), &p) && printer_.supports(p)) {
      s.paper = p;
      paper_set = true;
    }
  }
  if (!paper_set && has(devmode::kFormName, 102, 64)) {
    char form[33];
    const uint32_t n = narrow_name(devmode.subview(102, 64), form, sizeof form);
    for (uint8_t i = 0; i < kPaperCount; ++i)
      if (StringView(form, n).equals_ignore_case(kPaperNames[i].form) && printer_.supports(static_cast<PaperSize>(i))) s.paper = static_cast<PaperSize>(i);
  }
  if (has(devmode::kCopies, 86, 2)) {
    const int16_t copies = member(86);
    if (copies >= 1) s.copies = static_cast<uint16_t>(copies > kMaxCopies ? kMaxCopies : copies);
  }
  if (has(devmode::kDefaultSource, 88, 2)) {
    const int16_t bin = member(88);
    for (const BinNames& b : kBins)
      if (b.dmbin == bin) s.source = b.source;
    if (bin == kBinCassette) s.source = PaperSource::Tray1;
  }
  if (has(devmode::kPrintQuality, 90, 2)) {
    const int16_t q = member(90);
    if (q > 0) s.dpi = static_cast<uint16_t>(q);
    else if (q == devmode::kResDraft) s.draft = true, s.dpi = 300;
    else if (q == devmode::kResLow) s.dpi = 300;
    else if (q == devmode::kResMedium) s.dpi = 600;
    else if (q == devmode::kResHigh) s.dpi = printer_.max_dpi;
  }
  if (has(devmode::kColor, 92, 2)) {
    const int16_t c = member(92);
    if (c == devmode::kColorMonochrome) s.color = false;
    else if (c == devmode::kColorColor && printer_.color) s.color = true, s.monochrome = false;
  }
  if (has(devmode::kDuplex, 94, 2)) {
    const int16_t d = member(94);
    if (d == devmode::kDuplexSimplex) s.duplex = Duplex::OneSided;
    else if (d == devmode::kDuplexVertical && printer_.duplex) s.duplex = Duplex::LongEdge;
    else if (d == devmode::kDuplexHorizontal && printer_.duplex) s.duplex = Duplex::ShortEdge;
  }
  // This driver's private part: what the public members cannot say.
  if (extra >= devmode::kPrivateSize && driver_version == devmode::kDriverVersion) {
    r.seek(size);
    const uint32_t signature = r.le32();
    const uint16_t version = r.le16();
    const uint16_t flags = r.le16();
    if (r.ok() && signature == devmode::kPrivateSignature && version == 1) {
      s.reverse = (flags & devmode::kPrivateReverse) != 0;
      s.draft = (flags & devmode::kPrivateDraft) != 0;
      s.monochrome = !s.color && (flags & devmode::kPrivateMonochrome) != 0;
    }
  }
  if (!r.ok()) [[unlikely]] return false;
  (void)constrain(&s);
  *settings = s;
  return true;
}

bool PrintDriver::convert_devmode(uint32_t mode, ConstByteView in, ConstByteView out_format, ByteBuffer* out, uint32_t* error) const {
  *error = win32::kSuccess;
  DriverSettings s = defaults();
  uint32_t public_size = devmode::kPublicSize;
  uint16_t spec = devmode::kSpecVersion;
  bool keep_private = true;
  if (mode == devmode::kDriverDefault) {
    // (the defaults, as they are)
  } else if (mode == devmode::kConvert || mode == devmode::kConvert351) {
    if (!read_devmode(in, &s)) [[unlikely]] {
      *error = win32::kInvalidParameter;
      return false;
    }
    if (mode == devmode::kConvert351) {
      public_size = devmode::kPublicSize351;
      spec = devmode::kSpecVersion351;
      keep_private = false;
    } else if (out_format.size() >= devmode::kMinimumSize) {
      // The format of the DEVMODE given as the output: its dmSize and dmSpecVersion, and the private part only if it has this driver's.
      ByteReader f(out_format);
      f.seek(64);
      const uint16_t want_spec = f.le16();
      const uint16_t want_driver = f.le16();
      const uint16_t want_size = f.le16();
      const uint16_t want_extra = f.le16();
      if (f.ok() && want_size >= devmode::kMinimumSize && want_size <= devmode::kPublicSize) {
        public_size = want_size;
        spec = want_spec;
        keep_private = want_extra == devmode::kPrivateSize && want_driver == devmode::kDriverVersion;
      }
    }
  } else [[unlikely]] {
    *error = win32::kInvalidParameter;
    return false;
  }
  ByteBuffer full(allocator_);
  if (!write_devmode(s, &full)) [[unlikely]] {
    *error = 8;   // ERROR_NOT_ENOUGH_MEMORY
    return false;
  }
  const uint64_t start = out->size();
  ConstByteView whole = full.view();
  bool ok = out->append(whole.first(public_size));
  if (ok && keep_private) ok = out->append(whole.subview(devmode::kPublicSize, devmode::kPrivateSize));
  // dmSpecVersion, dmSize and dmDriverExtra of the converted structure.
  if (ok) {
    ByteView written = out->writable_view().subview(start);
    written[64] = static_cast<uint8_t>(spec), written[65] = static_cast<uint8_t>(spec >> 8);
    written[68] = static_cast<uint8_t>(public_size), written[69] = static_cast<uint8_t>(public_size >> 8);
    written[70] = keep_private ? static_cast<uint8_t>(devmode::kPrivateSize) : 0, written[71] = 0;
  }
  if (!ok) [[unlikely]] {
    out->truncate(start);
    *error = 8;
    return false;
  }
  return true;
}

int32_t PrintDriver::device_capability(uint16_t index, const DriverSettings& settings, ByteBuffer* out) const {
  (void)settings;   // (nothing this driver answers depends on the document's settings: every paper and tray is there whatever is chosen)
  PaperSize papers[kPaperCount];
  const uint32_t paper_count = this->papers(papers);
  auto fail_memory = [&]() -> int32_t { return -1; };
  switch (index) {
    case devcap::kFields: return static_cast<int32_t>(devmode_fields());
    case devcap::kPapers:
      if (out)
        for (uint32_t i = 0; i < paper_count; ++i)
          if (!out->put16(static_cast<uint16_t>(dmpaper_of(papers[i])))) [[unlikely]] return fail_memory();
      return static_cast<int32_t>(paper_count);
    case devcap::kPaperSize:
      if (out)
        for (uint32_t i = 0; i < paper_count; ++i) {
          const hardware::PaperInfo& p = hardware::paper_info(papers[i]);
          if (!out->put32(p.width_mm10) || !out->put32(p.height_mm10)) [[unlikely]] return fail_memory();
        }
      return static_cast<int32_t>(paper_count);
    case devcap::kMinExtent:
    case devcap::kMaxExtent: {
      if (paper_count == 0) return -1;
      uint32_t w = hardware::paper_info(papers[0]).width_mm10, h = hardware::paper_info(papers[0]).height_mm10;
      for (uint32_t i = 1; i < paper_count; ++i) {
        const hardware::PaperInfo& p = hardware::paper_info(papers[i]);
        w = index == devcap::kMinExtent ? (p.width_mm10 < w ? p.width_mm10 : w) : (p.width_mm10 > w ? p.width_mm10 : w);
        h = index == devcap::kMinExtent ? (p.height_mm10 < h ? p.height_mm10 : h) : (p.height_mm10 > h ? p.height_mm10 : h);
      }
      return static_cast<int32_t>((h << 16) | (w & 0xFFFF));   // LOWORD dmPaperWidth, HIWORD dmPaperLength
    }
    case devcap::kBins:
      if (out)
        for (const BinNames& b : kBins)
          if (!out->put16(static_cast<uint16_t>(b.dmbin))) [[unlikely]] return fail_memory();
      return static_cast<int32_t>(sizeof kBins / sizeof kBins[0]);
    case devcap::kBinNames:
      if (out)
        for (const BinNames& b : kBins)
          if (!put_wide(out, StringView(b.name), 24)) [[unlikely]] return fail_memory();
      return static_cast<int32_t>(sizeof kBins / sizeof kBins[0]);
    case devcap::kDuplex: return printer_.duplex ? 1 : 0;
    case devcap::kSize: return devmode::kPublicSize;
    case devcap::kExtra: return devmode::kPrivateSize;
    case devcap::kVersion: return devmode::kSpecVersion;
    case devcap::kDriver: return devmode::kDriverVersion;
    case devcap::kEnumResolutions: {
      uint16_t dpis[3];
      const uint32_t n = resolutions(dpis);
      if (out)
        for (uint32_t i = 0; i < n; ++i)
          if (!out->put32(dpis[i]) || !out->put32(dpis[i])) [[unlikely]] return fail_memory();
      return static_cast<int32_t>(n);
    }
    case devcap::kFileDependencies: return 0;   // (the driver is built in: no files)
    case devcap::kTrueType: return devmode::kTTBitmap;   // DCTT_BITMAP: every glyph is drawn into the page's raster
    case devcap::kPaperNames:
    case devcap::kMediaReady:   // (every paper the printer takes is ready: a printer here does not report which trays hold what)
      if (out)
        for (uint32_t i = 0; i < paper_count; ++i)
          if (!put_wide(out, StringView(form_name_of(papers[i])), 64)) [[unlikely]] return fail_memory();
      return static_cast<int32_t>(paper_count);
    case devcap::kOrientation: return 90;
    case devcap::kCopies: return kMaxCopies;
    case devcap::kCollate: return 0;   // (copies repeat each page)
    case devcap::kPersonality: {
      int32_t n = 0;
      if (printer_.supports(PrinterLanguage::PostScript)) {
        if (out && !put_wide(out, "PostScript", 32)) [[unlikely]] return fail_memory();
        ++n;
      }
      if (printer_.supports(PrinterLanguage::Pcl)) {
        if (out && !put_wide(out, "PCL", 32)) [[unlikely]] return fail_memory();
        ++n;
      }
      return n;
    }
    case devcap::kPrintRate:
    case devcap::kPrintRatePpm: return printer_.pages_per_minute ? printer_.pages_per_minute : -1;   // (-1: the printer did not say)
    case devcap::kPrintRateUnit: return printer_.pages_per_minute ? 1 : -1;                         // PRINTRATEUNIT_PPM
    case devcap::kPrinterMem: return -1;   // (a printer here does not report its memory)
    case devcap::kStaple: return 0;
    case devcap::kColorDevice: return printer_.color ? 1 : 0;
    case devcap::kNup:
      if (out && !out->put32(1)) [[unlikely]] return fail_memory();
      return 1;   // one page to a sheet
    case devcap::kMediaTypeNames:
    case devcap::kMediaTypes: return 0;   // (no media type is chosen: plain paper)
    // DC_BINADJUST, DC_EMF_COMPLIANT, DC_DATATYPE_PRODUCED, DC_MANUFACTURER and DC_MODEL are Windows 95's: Windows NT's drivers answer -1.
    default: return -1;
  }
}

bool PrintDriver::write_print_ticket(const DriverSettings& in, ByteBuffer* out) const {
  DriverSettings s = in;
  (void)constrain(&s);
  const uint64_t start = out->size();
  XmlOut x(out);
  x.raw("<?xml version=\"1.0\" encoding=\"UTF-8\"?><psf:PrintTicket").raw(kRootNamespaces);
  x.open_feature("JobInputBin");
  bin_option(x, bin_of(s.source), false);
  x.raw("</psf:Feature>");
  if (printer_.duplex) {
    x.open_feature("JobDuplexAllDocumentsContiguously");
    if (s.duplex == Duplex::OneSided) x.option("psk:OneSided");
    else x.open_option(s.duplex == Duplex::LongEdge ? "psk:TwoSidedLongEdge" : "psk:TwoSidedShortEdge").scored_qname("DuplexMode", "psk:Automatic").raw("</psf:Option>");
    x.raw("</psf:Feature>");
  }
  x.open_feature("PageMediaSize");
  paper_option(x, s.paper, false);
  x.raw("</psf:Feature>");
  x.open_feature("PageOrientation")
      .option(s.landscape ? (s.reverse ? "psk:ReverseLandscape" : "psk:Landscape") : (s.reverse ? "psk:ReversePortrait" : "psk:Portrait"))
      .raw("</psf:Feature>");
  x.open_feature("PageOutputColor");
  color_option_body(x, color_option(s), s.color ? 24 : s.monochrome ? 1 : 8, false, "");
  x.raw("</psf:Feature>");
  x.open_feature("PageResolution");
  resolution_option(x, s.dpi, false);
  x.raw("</psf:Feature>");
  x.open_feature("PageOutputQuality").option(s.draft ? "psk:Draft" : "psk:Normal").raw("</psf:Feature>");
  x.raw("<psf:ParameterInit name=\"psk:JobCopiesAllDocuments\">").integer_value(s.copies).raw("</psf:ParameterInit>");
  x.raw("</psf:PrintTicket>");
  if (!x.ok()) [[unlikely]] {
    out->truncate(start);
    return false;
  }
  return true;
}

uint32_t PrintDriver::read_print_ticket(ConstByteView xml, DriverSettings* settings, bool* conflict) const {
  *conflict = false;
  String text(allocator_);
  if (!xml_as_utf8(xml, &text)) [[unlikely]] return hresult::kOutOfMemory;
  PrintTicket t;
  const Status status = document::xps::read_print_ticket(allocator_, text.view().bytes(), &t);
  if (status == Status::OutOfMemory) [[unlikely]] return hresult::kOutOfMemory;
  if (status != Status::Ok) [[unlikely]] return hresult::kPrintTicketFormat;
  DriverSettings s = *settings;
  bool changed = false;
  if (t.paper != TicketPaper::Unset) {
    PaperSize p = PaperSize::A4;
    bool known = false;
    if (t.paper != TicketPaper::Other) {
      p = static_cast<PaperSize>(static_cast<uint8_t>(t.paper) - 1);
      known = true;
    } else if (t.media_width_um && t.media_height_um) {
      known = paper_of_mm10((t.media_width_um + 50) / 100, (t.media_height_um + 50) / 100, &p);
    }
    if (known && printer_.supports(p)) s.paper = p;
    else changed = true;   // (a paper the printer does not take: the one there was stays)
  }
  if (t.orientation != TicketOrientation::Unset) {
    s.landscape = t.orientation == TicketOrientation::Landscape || t.orientation == TicketOrientation::ReverseLandscape;
    s.reverse = t.orientation == TicketOrientation::ReversePortrait || t.orientation == TicketOrientation::ReverseLandscape;
  }
  if (t.copies) {
    if (t.copies > kMaxCopies) changed = true;
    s.copies = static_cast<uint16_t>(t.copies > kMaxCopies ? kMaxCopies : t.copies);
  }
  if (t.duplex != TicketDuplex::Unset) {
    const Duplex want = t.duplex == TicketDuplex::LongEdge ? Duplex::LongEdge : t.duplex == TicketDuplex::ShortEdge ? Duplex::ShortEdge : Duplex::OneSided;
    if (want != Duplex::OneSided && !printer_.duplex) changed = true;
    s.duplex = printer_.duplex ? want : Duplex::OneSided;
  }
  if (t.color != TicketColor::Unset) {
    if (t.color == TicketColor::Color && !printer_.color) changed = true;
    s.color = t.color == TicketColor::Color && printer_.color;
    s.monochrome = t.color == TicketColor::Monochrome;
  }
  if (t.dpi_x || t.dpi_y) {
    const uint32_t want = t.dpi_x ? t.dpi_x : t.dpi_y;
    uint16_t offered[3];
    const uint32_t count = resolutions(offered);
    bool exact = t.dpi_x == 0 || t.dpi_y == 0 || t.dpi_x == t.dpi_y;
    bool listed = false;
    for (uint32_t i = 0; i < count; ++i) listed |= offered[i] == want;
    if (!exact || !listed) changed = true;
    s.dpi = static_cast<uint16_t>(want > 0xFFFF ? 0xFFFF : want);
  }
  switch (t.bin) {
    case TicketBin::Auto: s.source = PaperSource::Auto; break;
    case TicketBin::Manual: s.source = PaperSource::Manual; break;
    case TicketBin::Tray1: s.source = PaperSource::Tray1; break;
    case TicketBin::Tray2: s.source = PaperSource::Tray2; break;
    case TicketBin::Unset: break;
  }
  if (t.draft_set) s.draft = t.draft;
  changed |= constrain(&s);
  *settings = s;
  *conflict = changed;
  return hresult::kOk;
}

bool PrintDriver::write_print_capabilities(const DriverSettings& in, ByteBuffer* out) const {
  DriverSettings s = in;
  (void)constrain(&s);
  const uint64_t start = out->size();
  XmlOut x(out);
  x.raw("<?xml version=\"1.0\" encoding=\"UTF-8\"?><psf:PrintCapabilities").raw(kRootNamespaces);
  // Paper sources.
  x.open_feature("JobInputBin").pick_one().display_name("Paper Source");
  for (const BinNames& b : kBins) bin_option(x, b, true);
  x.raw("</psf:Feature>");
  if (printer_.duplex) {
    x.open_feature("JobDuplexAllDocumentsContiguously").pick_one().display_name("Two-Sided Printing");
    x.open_option("psk:OneSided").display_name("One-sided").raw("</psf:Option>");
    x.open_option("psk:TwoSidedLongEdge").display_name("Two-sided, flip on long edge").scored_qname("DuplexMode", "psk:Automatic").raw("</psf:Option>");
    x.open_option("psk:TwoSidedShortEdge").display_name("Two-sided, flip on short edge").scored_qname("DuplexMode", "psk:Automatic").raw("</psf:Option>");
    x.raw("</psf:Feature>");
  }
  // Papers.
  x.open_feature("PageMediaSize").pick_one().display_name("Paper Size");
  PaperSize papers[kPaperCount];
  const uint32_t paper_count = this->papers(papers);
  for (uint32_t i = 0; i < paper_count; ++i) paper_option(x, papers[i], true);
  x.raw("</psf:Feature>");
  x.open_feature("PageOrientation").pick_one().display_name("Orientation");
  x.open_option("psk:Portrait").display_name("Portrait").raw("</psf:Option>");
  x.open_option("psk:Landscape").display_name("Landscape").raw("</psf:Option>");
  x.open_option("psk:ReversePortrait").display_name("Rotated Portrait").raw("</psf:Option>");
  x.open_option("psk:ReverseLandscape").display_name("Rotated Landscape").raw("</psf:Option>");
  x.raw("</psf:Feature>");
  x.open_feature("PageOutputColor").pick_one().display_name("Color");
  if (printer_.color) color_option_body(x, "psk:Color", 24, true, "Color");
  color_option_body(x, "psk:Grayscale", 8, true, "Grayscale");
  color_option_body(x, "psk:Monochrome", 1, true, "Black and White");
  x.raw("</psf:Feature>");
  x.open_feature("PageResolution").pick_one().display_name("Resolution");
  uint16_t dpis[3];
  const uint32_t dpi_count = resolutions(dpis);
  for (uint32_t i = 0; i < dpi_count; ++i) resolution_option(x, dpis[i], true);
  x.raw("</psf:Feature>");
  x.open_feature("PageOutputQuality").pick_one().display_name("Quality");
  x.open_option("psk:Draft").display_name("Draft (toner saving)").raw("</psf:Option>");
  x.open_option("psk:Normal").display_name("Normal").raw("</psf:Option>");
  x.raw("</psf:Feature>");
  // Copies.
  x.raw("<psf:ParameterDef name=\"psk:JobCopiesAllDocuments\">").property_qname("psf:DataType", "xsd:integer").property_integer("psf:DefaultValue", 1)
      .property_integer("psf:MaxValue", kMaxCopies).property_integer("psf:MinValue", 1).property_integer("psf:Multiple", 1)
      .property_qname("psf:Mandatory", "psk:Unconditional").property_string("psf:UnitType", "copies").display_name("Copies").raw("</psf:ParameterDef>");
  // The imageable area of the selected paper, in its orientation, in micrometres.
  const hardware::PaperInfo& paper = hardware::paper_info(s.paper);
  const int64_t w = int64_t{s.landscape ? paper.height_mm10 : paper.width_mm10} * 100, h = int64_t{s.landscape ? paper.width_mm10 : paper.height_mm10} * 100;
  const int64_t margin = int64_t{printer_.unprintable_mm10} * 100;
  const int64_t extent_w = w > 2 * margin ? w - 2 * margin : 0, extent_h = h > 2 * margin ? h - 2 * margin : 0;
  x.raw("<psf:Property name=\"psk:PageImageableSize\">").property_integer("psk:ImageableSizeWidth", w).property_integer("psk:ImageableSizeHeight", h);
  x.raw("<psf:Property name=\"psk:ImageableArea\">").property_integer("psk:OriginWidth", margin).property_integer("psk:OriginHeight", margin)
      .property_integer("psk:ExtentWidth", extent_w).property_integer("psk:ExtentHeight", extent_h).raw("</psf:Property></psf:Property>");
  x.raw("</psf:PrintCapabilities>");
  if (!x.ok()) [[unlikely]] {
    out->truncate(start);
    return false;
  }
  return true;
}

}  // namespace document::xps
