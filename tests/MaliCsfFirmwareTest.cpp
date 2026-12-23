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

// The Mali CSF firmware container parser (MaliValhallCsf/MaliCsfFirmware) against docs/Hardware/Arm/MaliValhallCsf.md section 8.2: an image built
// here with the section layout of the shipped v0.3 images (the table in 8.2) and one of every entry type, each rule of the header, the entry walk
// and IFACE checks, every truncation and every single-bit flip of the image (no out-of-bounds access, and a parsed result always lies inside the
// file), and, when the host has them, the real images from linux-firmware (/lib/firmware/arm/mali).
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFirmware.hpp"

using namespace hardware;
using namespace hardware::mali_csf;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Builder {
  std::vector<uint8_t> bytes;
  uint8_t major = 0, minor = 3;

  void u32(uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<uint8_t>(v >> (8 * i)));
  }
  void put32(uint64_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) bytes[at + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void header() {
    u32(kFirmwareMagic);
    bytes.push_back(minor);
    bytes.push_back(major);
    bytes.push_back(0);
    bytes.push_back(0);
    u32(0x030D0000);
    u32(0);
    u32(0);   // size, patched by finish()
  }
  // An entry: the header word, then `body` padded to a multiple of 4.
  void entry(uint32_t type, std::vector<uint8_t> body, uint32_t extra_bits = 0) {
    while (body.size() % 4) body.push_back(0);
    u32(type | static_cast<uint32_t>(body.size() + 4) << 8 | extra_bits);
    bytes.insert(bytes.end(), body.begin(), body.end());
  }
  static std::vector<uint8_t> words(std::initializer_list<uint32_t> list) {
    std::vector<uint8_t> out;
    for (uint32_t v : list)
      for (int i = 0; i < 4; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    return out;
  }
  static std::vector<uint8_t> with_name(std::vector<uint8_t> body, const char* name) {
    for (const char* c = name; *c; ++c) body.push_back(static_cast<uint8_t>(*c));
    body.push_back(0);
    return body;
  }
  // A shipped-style IFACE entry: 20 bytes, a NUL, the unaligned execution address, padding (32 bytes in all).
  void iface(uint32_t flags, uint32_t va_start, uint32_t va_end, uint32_t data_start, uint32_t data_end, uint32_t exec) {
    std::vector<uint8_t> body = words({flags, va_start, va_end, data_start, data_end});
    body.push_back(0);
    for (int i = 0; i < 4; ++i) body.push_back(static_cast<uint8_t>(exec >> (8 * i)));
    entry(0, body);
  }
  void finish() { put32(0x10, static_cast<uint32_t>(bytes.size())); }
  ConstByteView view() const { return ConstByteView(bytes.data(), bytes.size()); }
};

// The image: the section table of 8.2 with data ranges at the end of the file, CONFIG x2, TRACE_BUFFER x2, TIMELINE, type 5, BUILD_INFO,
// FUNC_CALL_LIST, PAGE_FAULT_CNT, CORE_DUMP. Data lives after the `size` the header gives (the entries end there; data may lie past it).
Builder shipped_like(uint32_t data_base = 0x1000) {
  Builder b;
  b.header();
  const uint32_t d = data_base;
  b.iface(0x9, 0x0040'0000, 0x0041'0000, d, d + 0x100, 0x0040'0000);
  b.iface(0x9, 0x0041'0000, 0x0042'0000, d + 0x100, d + 0x200, 0x0041'0000);
  b.iface(0x9, 0x0042'0000, 0x0042'0000, d + 0x200, d + 0x200, 0x0042'0000);   // empty: skipped
  b.iface(0x9, 0x0000'0000, 0x0001'0000, d, d + 0x100, 0);
  b.iface(0xD, 0x0080'0000, 0x0082'0000, d + 0x200, d + 0x300, 0x0080'0000);
  b.iface(0x8000'000B, 0x0200'0000, 0x0204'0000, d + 0x300, d + 0x380, 0x0200'0000);
  b.iface(0x8000'0009, 0x0100'0000, 0x0104'0000, d + 0x300, d + 0x380, 0x0100'0000);
  b.iface(0x2B, 0x0300'0000, 0x0304'0000, d + 0x380, d + 0x380, 0x0300'0000);
  b.iface(0x9, 0x00C0'0000, 0x00C1'0000, d + 0x380, d + 0x400, 0);
  b.iface(0xC000'001B, 0x0400'0000, 0x0401'0000, d + 0x400, d + 0x500, 0x0400'0000);
  b.entry(1, Builder::with_name(Builder::words({0x0041'0010, 0, 3}), "Log verbosity"), kEntryUpdate);
  b.entry(1, Builder::with_name(Builder::words({0x0041'0014, 0, 0xFFFF'FFFF}), "WA_CFG0"));
  b.entry(3, Builder::with_name(Builder::words({1, 0x0041'0020, 0x0041'0024, 0x0041'0028, 0x0041'002C, 0x0041'0030, 33}), "fwlog"), kEntryUpdate);
  b.entry(3, Builder::with_name(Builder::words({2, 0x0041'0040, 0x0041'0044, 0x0041'0048, 0x0041'004C, 0x0041'0050, 0}), "timeline"));
  b.entry(4, Builder::with_name(Builder::words({d + 0x500, 0x40}), "timeline_header"));
  b.entry(5, Builder::words({0x34C, 0x28, 1, 0x100}), kEntryOptional);
  b.entry(6, Builder::words({d + 0x540, 50}), kEntryOptional);
  b.entry(7, Builder::with_name(Builder::words({0x0080'0100, 0x0080'0140}), "log"));
  b.entry(8, Builder::words({0x0041'0060}));
  b.entry(9, Builder::words({0x0001, 0x0041'0100}));
  b.finish();
  b.bytes.resize(d + 0x600, 0);
  for (uint32_t i = 0; i < 0x500; ++i) b.bytes[d + i] = static_cast<uint8_t>(i * 7 + 1);
  for (uint32_t i = 0; i < 0x100; ++i) b.bytes[d + 0x400 + i] = 0;          // the interface section's data is all zero
  b.put32(d + 0x100 + 0x10, 2);                                              // Log verbosity starts at 2
  b.put32(d + 0x100 + 0x14, 0xA5A5'0001);
  const char* info = "git_sha: 0123456789abcdef0123456789abcdef01234567";
  memcpy(&b.bytes[d + 0x540], info, strlen(info) + 1);
  return b;
}

void test_shipped_layout() {
  const Builder b = shipped_like();
  FirmwareImage image;
  CHECK(parse_firmware(b.view(), &image) == FirmwareError::None);
  CHECK(image.major == 0 && image.minor == 3 && image.version_hash == 0x030D0000 && image.size < 0x1000);
  CHECK(image.section_count == 9 && image.empty_sections == 1 && image.skipped_entries == 1 && image.ignored_entries == 0);
  const FirmwareSection* code = image.section_at(0x0080'0000);
  CHECK(code && code->map_flags() == kMapReadOnly && code->data.size() == 0x100 && code->data[0] == static_cast<uint8_t>(0x200 * 7 + 1));
  CHECK(code && code->exec_address && *code->exec_address == 0x0080'0000 && code->name.size() == 8);
  const FirmwareSection* alias = image.section_at(0x00C0'0000);
  CHECK(alias && alias->exec_address && *alias->exec_address == 0);
  const FirmwareSection* bss = image.section_at(0x0200'0000);
  CHECK(bss && bss->zero_fill() && bss->map_flags() == kMapNoExec && bss->bytes() == 0x40000);
  const FirmwareSection* ro = image.section_at(0x0100'0000);
  CHECK(ro && ro->map_flags() == (kMapReadOnly | kMapNoExec));
  const FirmwareSection* prot = image.section_at(0x0300'0000);
  CHECK(prot && prot->protected_mode() && prot->data.size() == 0);
  const FirmwareSection* shared = image.shared_section();
  CHECK(shared && shared->shared() && shared->cache_mode() == iface::kCacheCachedCoherent && shared->map_flags() == (kMapNoExec | kMapUncached));
  CHECK(image.section_containing(0x0081'FFFC, 4) == code && image.section_containing(0x0081'FFFE, 4) == nullptr && image.section_containing(0x0500'0000, 4) == nullptr);
  // CONFIG and its initial values.
  const FirmwareConfig* log = image.config("Log verbosity");
  CHECK(log && log->update && log->min == 0 && log->max == 3 && image.initial_word(log->address) && *image.initial_word(log->address) == 2);
  const FirmwareConfig* wa = image.config("WA_CFG0");
  CHECK(wa && !wa->update && wa->max == 0xFFFF'FFFF && *image.initial_word(wa->address) == 0xA5A5'0001);
  CHECK(image.config("nope") == nullptr && *image.initial_word(0x0203'0000) == 0 && !image.initial_word(0x0041'0200) && !image.initial_word(0x0500'0000));
  // TRACE_BUFFER.
  const FirmwareTraceBuffer* fwlog = image.trace_buffer("fwlog");
  CHECK(fwlog && fwlog->update && fwlog->type == 1 && fwlog->data_address == 0x0041'0028 + 4 && fwlog->enable_bit_count == 33 && fwlog->enable_words() == 2);
  CHECK(fwlog && fwlog->size_address == 0x0041'0020 && fwlog->insert_address == 0x0041'0024 && fwlog->extract_address == 0x0041'0028 && fwlog->enable_address == 0x0041'0030);
  CHECK(image.trace_buffer("timeline") && image.trace_buffer("timeline")->enable_words() == 0);
  // The rest.
  CHECK(image.has_timeline && image.timeline_data.size() == 0x40 && image.timeline_name.size() == 15);
  CHECK(image.build_info.size() == 49 && image.build_info[0] == 'g' && image.build_info[48] == '7');
  CHECK(image.has_func_call_list && image.func_call_list_start == 0x0080'0100 && image.func_call_list_end == 0x0080'0140);
  CHECK(image.page_fault_count_address && *image.page_fault_count_address == 0x0041'0060);
  CHECK(image.has_core_dump && image.core_dump_version == 1 && image.core_dump_address == 0x0041'0100);
  // v0.4 (arch14.8) loads the same way; any minor is accepted.
  Builder v04 = shipped_like();
  v04.bytes[4] = 4;
  CHECK(parse_firmware(v04.view(), &image) == FirmwareError::None && image.minor == 4);
}

Builder minimal() {
  Builder b;
  b.header();
  b.iface(0xC000'001B, 0x0400'0000, 0x0401'0000, 0, 0, 0x0400'0000);
  b.finish();
  return b;
}

void test_rules() {
  FirmwareImage image;
  CHECK(parse_firmware(minimal().view(), &image) == FirmwareError::None && image.section_count == 1);
  {
    Builder b = minimal();
    b.put32(0, 0xC3F13A6F);
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::BadMagic);
    b = minimal();
    b.bytes[5] = 1;   // v1.0 (arch15.x)
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::UnsupportedVersion);
    b = minimal();
    b.put32(0x10, static_cast<uint32_t>(b.bytes.size() + 1));
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::BadImageSize);
    b.put32(0x10, 19);
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::BadImageSize);
    b.put32(0x10, 20);   // no entries: no shared section
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::NoSharedSection);
    CHECK(parse_firmware(ConstByteView(b.bytes.data(), 19), &image) == FirmwareError::Truncated);
    CHECK(parse_firmware(ConstByteView(b.bytes.data(), 2), &image) == FirmwareError::Truncated);
    CHECK(parse_firmware(ConstByteView(), &image) == FirmwareError::Truncated);
  }
  auto with_entry = [](uint32_t word, std::vector<uint8_t> body) {
    Builder b = minimal();
    b.u32(word);
    b.bytes.insert(b.bytes.end(), body.begin(), body.end());
    b.finish();
    return b;
  };
  CHECK(parse_firmware(with_entry(0x00000201, {}).view(), &image) == FirmwareError::BadEntry);        // size 2
  CHECK(parse_firmware(with_entry(0x00000501, {0}).view(), &image) == FirmwareError::BadEntry);       // size 5
  CHECK(parse_firmware(with_entry(0x00000001, {}).view(), &image) == FirmwareError::BadEntry);        // size 0
  CHECK(parse_firmware(with_entry(0x00000C01, {0, 0, 0, 0}).view(), &image) == FirmwareError::EntryPastEnd);
  CHECK(parse_firmware(with_entry(0x0000040A, {}).view(), &image) == FirmwareError::UnknownEntry);
  CHECK(parse_firmware(with_entry(0x0000040A | kEntryOptional, {}).view(), &image) == FirmwareError::None && image.skipped_entries == 1);
  CHECK(parse_firmware(with_entry(0x00000405, {}).view(), &image) == FirmwareError::UnknownEntry);   // type 5 without OPTIONAL
  CHECK(parse_firmware(with_entry(0x00000402, {}).view(), &image) == FirmwareError::None && image.skipped_entries == 1);   // FUTF_TEST
  {
    Builder b = minimal();
    b.bytes.push_back(0);
    b.bytes.push_back(0);
    b.finish();   // two bytes left after the last entry
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::EntryPastEnd);
  }
  // IFACE checks.
  auto with_iface = [](uint32_t flags, uint32_t va_start, uint32_t va_end, uint32_t data_start, uint32_t data_end) {
    Builder b = minimal();
    b.iface(flags, va_start, va_end, data_start, data_end, 0);
    b.finish();
    return b;
  };
  CHECK(parse_firmware(with_iface(0x40, 0x1000, 0x2000, 0, 0).view(), &image) == FirmwareError::BadSectionFlags);
  CHECK(parse_firmware(with_iface(0x1000'0000, 0x1000, 0x2000, 0, 0).view(), &image) == FirmwareError::BadSectionFlags);   // a v1.0 bit
  CHECK(parse_firmware(with_iface(1, 0x2000, 0x1000, 0, 0).view(), &image) == FirmwareError::BadSectionRange);
  CHECK(parse_firmware(with_iface(1, 0x1001, 0x2000, 0, 0).view(), &image) == FirmwareError::BadSectionRange);
  CHECK(parse_firmware(with_iface(1, 0x1000, 0x2800, 0, 0).view(), &image) == FirmwareError::BadSectionRange);
  CHECK(parse_firmware(with_iface(1, 0x1000, 0x2000, 8, 4).view(), &image) == FirmwareError::BadSectionRange);
  CHECK(parse_firmware(with_iface(1, 0x1000, 0x2000, 0, 0x1001).view(), &image) == FirmwareError::BadSectionRange);
  CHECK(parse_firmware(with_iface(1, 0x1000, 0x3000, 0, 0x1001).view(), &image) == FirmwareError::SectionDataPastFile);
  CHECK(parse_firmware(with_iface(1, 0x0400'8000, 0x0401'8000, 0, 0).view(), &image) == FirmwareError::OverlappingSections);
  CHECK(parse_firmware(with_iface(1, 0x1000, 0x1000, 0, 0).view(), &image) == FirmwareError::None && image.empty_sections == 1);
  CHECK(parse_firmware(with_entry(0x00000800, {1, 0, 0, 0}).view(), &image) == FirmwareError::BadIfaceEntry);
  {
    // The shared section must have SHARED.
    Builder b;
    b.header();
    b.iface(0x8000'001B, 0x0400'0000, 0x0401'0000, 0, 0, 0);
    b.finish();
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::NoSharedSection);
    // Too many sections.
    Builder many = minimal();
    for (uint32_t i = 0; i < FirmwareImage::kMaxSections; ++i) many.iface(1, 0x1000'0000 + i * 0x1000, 0x1000'1000 + i * 0x1000, 0, 0, 0);
    many.finish();
    CHECK(parse_firmware(many.view(), &image) == FirmwareError::TooManyEntries);
  }
  // A panthor-style IFACE with no name at all (20-byte body): no execution address.
  CHECK(parse_firmware(with_entry(0x00001800, Builder::words({1, 0x1000, 0x2000, 0, 0})).view(), &image) == FirmwareError::None);
  CHECK(image.section_at(0x1000) && !image.section_at(0x1000)->exec_address && image.section_at(0x1000)->name.size() == 0);
  // Malformed informational entries are ignored.
  CHECK(parse_firmware(with_entry(0x00001001, Builder::words({0x10, 0, 3})).view(), &image) == FirmwareError::None && image.ignored_entries == 1);   // no NUL
  CHECK(parse_firmware(with_entry(0x00001401, Builder::with_name(Builder::words({0x10, 4, 3}), "xyz")).view(), &image) == FirmwareError::None && image.ignored_entries == 1);   // min > max
  CHECK(parse_firmware(with_entry(0x00000C03, Builder::words({1, 2})).view(), &image) == FirmwareError::None && image.ignored_entries == 1 && image.trace_count == 0);
  CHECK(parse_firmware(with_entry(0x00001004, Builder::words({0xFFFF'FFF0, 0x20, 0x74})).view(), &image) == FirmwareError::None && !image.has_timeline);
  CHECK(parse_firmware(with_entry(0x00000C06, Builder::words({0, 9})).view(), &image) == FirmwareError::None && image.build_info.empty() && image.ignored_entries == 1);
  CHECK(parse_firmware(with_entry(0x00000C06, Builder::words({0, 0x30})).view(), &image) == FirmwareError::None && image.build_info.empty());   // wrong prefix
  {
    Builder b = minimal();
    const uint32_t at = static_cast<uint32_t>(b.bytes.size() + 12);
    b.entry(6, Builder::words({at, 12}));
    b.finish();
    const char* text = "git_sha: abc";   // no NUL within the range
    b.bytes.insert(b.bytes.end(), text, text + 12);
    CHECK(parse_firmware(b.view(), &image) == FirmwareError::None && image.build_info.empty() && image.ignored_entries == 1);
  }
  CHECK(parse_firmware(with_entry(0x00000C07, Builder::words({0x200, 0x100})).view(), &image) == FirmwareError::None && !image.has_func_call_list);
  CHECK(parse_firmware(with_entry(0x00000408, {}).view(), &image) == FirmwareError::None && !image.page_fault_count_address);
  CHECK(parse_firmware(with_entry(0x00000809, Builder::words({1})).view(), &image) == FirmwareError::None && !image.has_core_dump);
  CHECK(std::string(firmware_error_name(FirmwareError::NoSharedSection)) == "no shared section at 0x04000000");
  CHECK(std::string(firmware_error_name(static_cast<FirmwareError>(200))) == "unknown");
}

// Whatever the parser accepts lies inside the file.
bool consistent(const FirmwareImage& image, ConstByteView file) {
  const uint8_t* begin = file.data();
  const uint8_t* end = begin + file.size();
  auto inside = [&](ConstByteView v) { return v.size() == 0 || (v.data() >= begin && v.data() + v.size() <= end); };
  auto text_inside = [&](StringView v) { return v.size() == 0 || (reinterpret_cast<const uint8_t*>(v.data()) >= begin && reinterpret_cast<const uint8_t*>(v.data()) + v.size() <= end); };
  bool ok = image.size <= file.size() && image.section_count <= FirmwareImage::kMaxSections && image.shared_section() != nullptr;
  for (const FirmwareSection& s : image.section_list()) ok &= inside(s.data) && inside(s.name) && s.data.size() <= s.bytes() && s.va_end > s.va_start;
  for (uint32_t i = 0; i < image.config_count; ++i) ok &= text_inside(image.configs[i].name);
  for (uint32_t i = 0; i < image.trace_count; ++i) ok &= text_inside(image.traces[i].name);
  ok &= inside(image.timeline_data) && text_inside(image.timeline_name) && text_inside(image.build_info);
  return ok;
}

void test_truncation_and_bit_flips() {
  const Builder original = shipped_like(0x400);
  FirmwareImage image;
  CHECK(parse_firmware(original.view(), &image) == FirmwareError::None);
  const uint32_t image_size = image.size;
  // Every truncation: as a short file, and with the header's size cut to match (the entry walk then ends early).
  uint32_t accepted = 0;
  for (uint64_t length = 0; length < original.bytes.size(); ++length) {
    std::vector<uint8_t> cut(original.bytes.begin(), original.bytes.begin() + static_cast<int64_t>(length));
    const FirmwareError e = parse_firmware(ConstByteView(cut.data(), cut.size()), &image);
    if (e == FirmwareError::None) {
      ++accepted;
      CHECK(consistent(image, ConstByteView(cut.data(), cut.size())));
    }
    if (length < image_size) CHECK(e != FirmwareError::None);
    if (length < 0x900) CHECK(e != FirmwareError::None);   // (the shared section's data ends at 0x900)
  }
  for (uint32_t size = 20; size < original.bytes.size() && size < 0x400; ++size) {
    Builder b = original;
    b.put32(0x10, size);
    const FirmwareError e = parse_firmware(b.view(), &image);
    if (e == FirmwareError::None) CHECK(consistent(image, b.view()));
  }
  // Every single-bit flip of the header and entries, and of a sample of the data.
  uint32_t flips = 0, survived = 0;
  for (uint64_t byte = 0; byte < original.bytes.size(); byte += byte < 0x400 ? 1 : 61) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flipped = original.bytes;
      flipped[byte] ^= static_cast<uint8_t>(1u << bit);
      const ConstByteView view(flipped.data(), flipped.size());
      ++flips;
      if (parse_firmware(view, &image) == FirmwareError::None) {
        ++survived;
        CHECK(consistent(image, view));
      }
    }
  }
  CHECK(flips > 8000 && survived > 0 && survived < flips);
  CHECK(accepted == original.bytes.size() - 0x900);
}

// The linux-firmware images, when the host has them: the section table of 8.2 and the header hashes.
void test_host_images() {
  struct Known {
    const char* arch;
    uint32_t hash;
    uint8_t minor;
    uint32_t sections;
  };
  const Known known[] = {{"10.8", 0x01050000, 3, 8}, {"10.10", 0x01050000, 3, 8}, {"10.12", 0x01050000, 3, 8},
                         {"11.8", 0x02080000, 3, 8}, {"12.8", 0x030D0000, 3, 9}, {"13.8", 0x030D0000, 3, 9}, {"14.8", 0x04060000, 4, 9}};
  uint32_t found = 0;
  for (const Known& k : known) {
    const std::string path = std::string("/lib/firmware/arm/mali/arch") + k.arch + "/mali_csffw.bin";
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) continue;
    std::vector<uint8_t> file;
    uint8_t chunk[65536];
    size_t got;
    while ((got = fread(chunk, 1, sizeof(chunk), f)) > 0) file.insert(file.end(), chunk, chunk + got);
    fclose(f);
    ++found;
    FirmwareImage image;
    const FirmwareError e = parse_firmware(ConstByteView(file.data(), file.size()), &image);
    CHECK(e == FirmwareError::None);
    if (e != FirmwareError::None) {
      printf("  %s: %s\n", path.c_str(), firmware_error_name(e));
      continue;
    }
    CHECK(image.version_hash == k.hash && image.minor == k.minor && image.section_count == k.sections && consistent(image, ConstByteView(file.data(), file.size())));
    const FirmwareSection* shared = image.shared_section();
    CHECK(shared && shared->flags == 0xC000'001B && shared->bytes() == 0x10000);
    const FirmwareSection* code = image.section_at(0x0080'0000);
    CHECK(code && code->flags == 0xD && code->map_flags() == kMapReadOnly);
    const FirmwareSection* prot = image.section_at(0x0300'0000);
    CHECK(prot && prot->protected_mode());
    for (const FirmwareSection& s : image.section_list()) CHECK(s.exec_address && (*s.exec_address == s.va_start || s.va_start == 0x00C0'0000));
    CHECK(image.config("Log verbosity") && image.config("Log verbosity")->update && image.config("WA_CFG0") && !image.config("WA_CFG0")->update);
    CHECK(image.trace_buffer("fwlog") != nullptr && image.has_timeline && image.timeline_name.size() == 15);
    CHECK(image.build_info.size() >= 49 && image.build_info[0] == 'g' && image.build_info[8] == ' ');
    CHECK(image.initial_word(image.config("Log verbosity")->address).has_value());
    printf("  %s: %u sections, %u configs, %u trace buffers, %u skipped\n", k.arch, image.section_count, image.config_count, image.trace_count, image.skipped_entries);
  }
  if (found == 0) printf("  (no linux-firmware Mali CSF images on this host: skipped)\n");
}

}  // namespace

int main() {
  test_shipped_layout();
  test_rules();
  test_truncation_and_bit_flips();
  test_host_images();
  if (g_failed) {
    printf("MaliCsfFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfFirmwareTest: all passed\n");
  return 0;
}
