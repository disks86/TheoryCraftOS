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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFirmware.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_csf {

namespace {

constexpr const char* kErrorNames[] = {
    "none", "truncated", "bad magic", "unsupported container version", "bad image size", "bad entry size", "entry past the image", "unknown entry",
    "short IFACE entry", "bad section flags", "bad section range", "section data past the file", "too many entries", "no shared section at 0x04000000",
    "overlapping sections",
};
static_assert(sizeof(kErrorNames) / sizeof(kErrorNames[0]) == static_cast<uint32_t>(FirmwareError::OverlappingSections) + 1);

// The NUL-terminated name at the start of `bytes` (empty Optional when there is no NUL).
Optional<StringView> c_name(ConstByteView bytes) {
  for (uint64_t i = 0; i < bytes.size(); ++i)
    if (bytes[i] == 0) return StringView(bytes.first(i));
  return {};
}

constexpr char kPrefix[] = "git_sha: ";
constexpr uint32_t kPrefixBytes = sizeof(kPrefix) - 1;

bool text_equal(StringView a, StringView b) {
  if (a.size() != b.size()) return false;
  for (uint64_t i = 0; i < a.size(); ++i)
    if (a[i] != b[i]) return false;
  return true;
}

FirmwareError parse_iface(ConstByteView file, ConstByteView body, FirmwareImage* out) {
  ByteReader r(body);
  FirmwareSection s;
  s.flags = r.le32();
  s.va_start = r.le32();
  s.va_end = r.le32();
  s.data_start = r.le32();
  s.data_end = r.le32();
  if (!r.ok()) [[unlikely]] return FirmwareError::BadIfaceEntry;
  if (s.flags & ~iface::kKnown) [[unlikely]] return FirmwareError::BadSectionFlags;
  const bool aligned = ((s.va_start | s.va_end) & (kPageBytes - 1)) == 0;
  if (s.va_end < s.va_start || !aligned || s.data_end < s.data_start || s.data_end - s.data_start > s.va_end - s.va_start) [[unlikely]]
    return FirmwareError::BadSectionRange;
  if (s.data_end > file.size()) [[unlikely]] return FirmwareError::SectionDataPastFile;
  if (s.va_end == s.va_start) {
    ++out->empty_sections;   // (skipped, 8.2)
    return FirmwareError::None;
  }
  s.data = file.subview(s.data_start, s.data_end - s.data_start);
  s.name = r.rest();
  // kbase's reading of the name field: a NUL-terminated name, then an unaligned u32 execution address (8.2).
  for (uint64_t i = 0; i < s.name.size(); ++i) {
    if (s.name[i] != 0) continue;
    ByteReader exec(s.name.subview(i + 1));
    const uint32_t address = exec.le32();
    if (exec.ok()) s.exec_address = address;
    break;
  }
  for (const FirmwareSection& other : out->section_list())
    if (s.va_start < other.va_end && other.va_start < s.va_end) [[unlikely]] return FirmwareError::OverlappingSections;
  if (out->section_count >= FirmwareImage::kMaxSections) [[unlikely]] return FirmwareError::TooManyEntries;
  out->sections[out->section_count++] = s;
  return FirmwareError::None;
}

FirmwareError parse_config(ConstByteView body, bool update, FirmwareImage* out) {
  ByteReader r(body);
  FirmwareConfig c;
  c.address = r.le32();
  c.min = r.le32();
  c.max = r.le32();
  const Optional<StringView> name = r.ok() ? c_name(r.rest()) : Optional<StringView>();
  if (!name || c.min > c.max) [[unlikely]] {
    ++out->ignored_entries;
    return FirmwareError::None;
  }
  c.name = *name;
  c.update = update;
  if (out->config_count >= FirmwareImage::kMaxConfigs) [[unlikely]] return FirmwareError::TooManyEntries;
  out->configs[out->config_count++] = c;
  return FirmwareError::None;
}

FirmwareError parse_trace(ConstByteView body, bool update, FirmwareImage* out) {
  ByteReader r(body);
  FirmwareTraceBuffer t;
  t.type = r.le32();
  t.size_address = r.le32();
  t.insert_address = r.le32();
  t.extract_address = r.le32();
  t.data_address = r.le32();
  t.enable_address = r.le32();
  t.enable_bit_count = r.le32();
  const Optional<StringView> name = r.ok() ? c_name(r.rest()) : Optional<StringView>();
  if (!name) [[unlikely]] {
    ++out->ignored_entries;
    return FirmwareError::None;
  }
  t.name = *name;
  t.update = update;
  if (out->trace_count >= FirmwareImage::kMaxTraceBuffers) [[unlikely]] return FirmwareError::TooManyEntries;
  out->traces[out->trace_count++] = t;
  return FirmwareError::None;
}

void parse_timeline(ConstByteView file, ConstByteView body, FirmwareImage* out) {
  ByteReader r(body);
  const uint32_t start = r.le32(), size = r.le32();
  const Optional<StringView> name = r.ok() ? c_name(r.rest()) : Optional<StringView>();
  if (!name || start > file.size() || size > file.size() - start) [[unlikely]] {
    ++out->ignored_entries;
    return;
  }
  out->has_timeline = true;
  out->timeline_data_start = start;
  out->timeline_data_size = size;
  out->timeline_data = file.subview(start, size);
  out->timeline_name = *name;
}

void parse_build_info(ConstByteView file, ConstByteView body, FirmwareImage* out) {
  // Malformed build info is ignored (8.2): range outside the file, not longer than the prefix, wrong prefix, no NUL.
  ByteReader r(body);
  const uint32_t start = r.le32(), size = r.le32();
  if (!r.ok() || start > file.size() || size > file.size() - start || size <= kPrefixBytes) [[unlikely]] {
    ++out->ignored_entries;
    return;
  }
  const ConstByteView text = file.subview(start, size);
  for (uint32_t i = 0; i < kPrefixBytes; ++i)
    if (text[i] != static_cast<uint8_t>(kPrefix[i])) [[unlikely]] {
      ++out->ignored_entries;
      return;
    }
  const Optional<StringView> line = c_name(text);
  if (!line) [[unlikely]] {
    ++out->ignored_entries;
    return;
  }
  out->build_info = *line;
}

void parse_func_call_list(ConstByteView body, FirmwareImage* out) {
  ByteReader r(body);
  const uint32_t start = r.le32(), end = r.le32();
  if (!r.ok() || end < start) [[unlikely]] {
    ++out->ignored_entries;
    return;
  }
  out->has_func_call_list = true;
  out->func_call_list_start = start;
  out->func_call_list_end = end;
}

void parse_page_fault_count(ConstByteView body, FirmwareImage* out) {
  ByteReader r(body);
  const uint32_t address = r.le32();
  if (!r.ok()) [[unlikely]] {
    ++out->ignored_entries;
    return;
  }
  out->page_fault_count_address = address;
}

void parse_core_dump(ConstByteView body, FirmwareImage* out) {
  ByteReader r(body);
  const uint32_t version = r.le32(), address = r.le32();
  if (!r.ok()) [[unlikely]] {
    ++out->ignored_entries;
    return;
  }
  out->has_core_dump = true;
  out->core_dump_version = version;
  out->core_dump_address = address;
}

}  // namespace

const char* firmware_error_name(FirmwareError error) {
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kErrorNames) / sizeof(kErrorNames[0]) ? kErrorNames[index] : "unknown";
}

FirmwareError parse_firmware(ConstByteView file, FirmwareImage* out) {
  *out = FirmwareImage{};
  ByteReader header(file);
  const uint32_t magic = header.le32();
  out->minor = header.u8();
  out->major = header.u8();
  header.skip(2);
  out->version_hash = header.le32();
  header.skip(4);
  out->size = header.le32();
  if (file.size() >= 4 && magic != kFirmwareMagic) [[unlikely]] return FirmwareError::BadMagic;
  if (file.size() >= 6 && magic == kFirmwareMagic && out->major != 0) [[unlikely]] return FirmwareError::UnsupportedVersion;
  if (!header.ok()) [[unlikely]] return FirmwareError::Truncated;
  if (out->size < kFirmwareHeaderBytes || out->size > file.size()) [[unlikely]] return FirmwareError::BadImageSize;

  const ConstByteView image = file.first(out->size);
  uint64_t offset = kFirmwareHeaderBytes;
  while (offset < image.size()) {
    // (offset stays 4-byte aligned: the header is 20 bytes and every entry size a multiple of 4)
    if (image.size() - offset < 4) [[unlikely]] return FirmwareError::EntryPastEnd;
    ByteReader r(image.subview(offset, 4));
    const uint32_t word = r.le32();
    const uint32_t type = word & 0xFF, size = (word >> 8) & 0xFF;
    if (size < 4 || (size & 3) != 0) [[unlikely]] return FirmwareError::BadEntry;
    if (size > image.size() - offset) [[unlikely]] return FirmwareError::EntryPastEnd;
    const ConstByteView body = image.subview(offset + 4, size - 4);
    const bool update = (word & kEntryUpdate) != 0, optional = (word & kEntryOptional) != 0;
    FirmwareError error = FirmwareError::None;
    switch (static_cast<FirmwareEntryType>(type)) {
      case FirmwareEntryType::Iface: error = parse_iface(file, body, out); break;
      case FirmwareEntryType::Config: error = parse_config(body, update, out); break;
      case FirmwareEntryType::TraceBuffer: error = parse_trace(body, update, out); break;
      case FirmwareEntryType::TimelineMetadata: parse_timeline(file, body, out); break;
      case FirmwareEntryType::BuildInfoMetadata: parse_build_info(file, body, out); break;
      case FirmwareEntryType::FuncCallList: parse_func_call_list(body, out); break;
      case FirmwareEntryType::PageFaultCount: parse_page_fault_count(body, out); break;
      case FirmwareEntryType::CoreDump: parse_core_dump(body, out); break;
      case FirmwareEntryType::FutfTest:   // (Arm's test builds only)
        ++out->skipped_entries;
        break;
      default:
        // Type 5 and the types neither driver knows: skipped when OPTIONAL, an error otherwise (8.2).
        if (!optional) [[unlikely]] return FirmwareError::UnknownEntry;
        ++out->skipped_entries;
        break;
    }
    if (error != FirmwareError::None) [[unlikely]] return error;
    offset += size;
  }
  const FirmwareSection* shared = out->shared_section();
  if (shared == nullptr || !shared->shared()) [[unlikely]] return FirmwareError::NoSharedSection;
  return FirmwareError::None;
}

const FirmwareSection* FirmwareImage::section_at(uint32_t va_start) const {
  for (const FirmwareSection& s : section_list())
    if (s.va_start == va_start) return &s;
  return nullptr;
}

const FirmwareSection* FirmwareImage::section_containing(uint32_t va, uint32_t length) const {
  for (const FirmwareSection& s : section_list())
    if (s.contains(va, length)) return &s;
  return nullptr;
}

const FirmwareConfig* FirmwareImage::config(StringView name) const {
  for (uint32_t i = 0; i < config_count; ++i)
    if (text_equal(configs[i].name, name)) return &configs[i];
  return nullptr;
}

const FirmwareTraceBuffer* FirmwareImage::trace_buffer(StringView name) const {
  for (uint32_t i = 0; i < trace_count; ++i)
    if (text_equal(traces[i].name, name)) return &traces[i];
  return nullptr;
}

Optional<uint32_t> FirmwareImage::initial_word(uint32_t va) const {
  const FirmwareSection* s = section_containing(va, 4);
  if (s == nullptr) return {};
  const uint64_t offset = va - s->va_start;
  if (offset <= s->data.size() && s->data.size() - offset >= 4) {
    ByteReader r(s->data.subview(offset, 4));
    return r.le32();
  }
  if (offset >= s->data.size() && s->zero_fill()) return uint32_t{0};
  return {};   // (straddles the end of the data, or lies past it without ZERO: "left as allocated")
}

}  // namespace hardware::mali_csf
