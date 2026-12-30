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

// The Volcanic firmware file (PvrRogueVolcanicFirmware) against PowerVrRogue.Volcanic.md section 8: the DDK's header checks (size, info version,
// the DDK version pair of the default and the open-source build, the build options both ways with the options that may differ, the driver
// count of a virtualisation host, the build number strict or warned, the BVNC), the layout table with the DDK numbering (read-only data, the
// RISC-V IDs 12..17), entries of size 0 skipped, at most eight non-empty entries, a longer entry stride and a longer header warned about,
// the objects per type and the address lookup; the sub-heap placement (512 KiB code, 192 KiB private data, 128 KiB read-only data, the main
// heap); loading a RISC-V ELF image and a META LDR stream with the boot-configuration list over META_PRIVATE_DATA; the RISC-V boot data in
// both shapes; truncated files and flipped bits. Also the generated interface header (PvrRogueVolcanicFwif.hpp) against sizes typed from the
// companion.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakePvrRogueFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueVolcanicFwif.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::FirmwareFile;
using pvrtest::Layout;

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    ++g_checks;                                                        \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

constexpr Bvnc kRiscvCore{36, 52, 104, 182};   // only the packing matters to the file checks
constexpr Bvnc kMetaCore{35, 3, 408, 101};

// A RISC-V file as the DDK lays it out: uncached code, cached code, private data, read-only data, core-memory code and data.
FirmwareFile riscv_file(std::vector<uint8_t> image = {}) {
  FirmwareFile f;
  f.bvnc = kRiscvCore.packed();
  f.flags = vopt::kRgx;
  f.major = 26;
  f.minor = 1;
  f.build = 0;
  f.processor_image = image.empty() ? std::vector<uint8_t>(64, 0xEE) : image;
  f.device_info = std::vector<uint8_t>(40, 0);
  f.layout = {
      {12, 1, 0x30000000, 0x10000, 0x8000, 0},        // RISCV_UNCACHED_CODE, code
      {13, 1, 0xB0000000, 0x70000, 0x10000, 0x8000},  // RISCV_CACHED_CODE, code
      {14, 2, 0xA0000000, 0x20000, 0x4000, 0},        // RISCV_PRIVATE_DATA, data
      {15, 3, 0xC0000000, 0x10000, 0x2000, 0},        // RISCV_PRIVATE_RODATA, read-only data
      {16, 4, 0x80000000, 0x10000, 0x1000, 0},        // RISCV_COREMEM_CODE
      {17, 5, 0x80100000, 0x10000, 0x800, 0},         // RISCV_COREMEM_DATA
  };
  return f;
}

VolcanicFirmwareError open_file(const std::vector<uint8_t>& bytes, PvrRogueVolcanicFirmwareFile& file, const VolcanicDriverBuild& build = {},
                                const Bvnc& core = kRiscvCore, FirmwareProcessor processor = FirmwareProcessor::RiscV) {
  return file.open(ConstByteView(bytes.data(), bytes.size()), core, processor, build);
}

void test_header_checks() {
  const std::vector<uint8_t> good = riscv_file().build_file();
  PvrRogueVolcanicFirmwareFile file;
  CHECK(open_file(good, file) == VolcanicFirmwareError::None && file.warnings() == 0);
  CHECK(file.header().ddk_major == 26 && file.header().ddk_minor == 1 && file.layout().size() == 6 && file.device_info().size() == 40);
  CHECK(file.processor_image().size() == good.size() - 4096 - 40);
  CHECK(file.object_size(VSectionType::Code) == 0x18000 && file.object_size(VSectionType::Data) == 0x4000 && file.object_size(VSectionType::RoData) == 0x2000 &&
        file.object_size(VSectionType::CorememCode) == 0x1000 && file.object_size(VSectionType::CorememData) == 0x800);
  CHECK(file.private_data() == file.entry(VSectionId::RiscvPrivateData) && file.private_data()->base_addr == 0xA0000000u);

  // Size: exactly 4 KiB is refused (the DDK wants more), a file that is not a multiple of 4 KiB is read from its last 4 KiB.
  CHECK(open_file(std::vector<uint8_t>(4096, 0), file) == VolcanicFirmwareError::BadSize);
  std::vector<uint8_t> odd(100, 0x11);
  odd.insert(odd.end(), good.begin(), good.end());
  CHECK(open_file(odd, file) == VolcanicFirmwareError::None && file.processor_image().size() == odd.size() - 4096 - 40);

  struct Case { void (*edit)(FirmwareFile&); VolcanicFirmwareError want; };
  const Case cases[] = {
      {[](FirmwareFile& f) { f.info_version = 0; }, VolcanicFirmwareError::BadHeader},
      {[](FirmwareFile& f) { f.info_version = 1; }, VolcanicFirmwareError::DdkVersion},
      {[](FirmwareFile& f) { f.header_len = 40; }, VolcanicFirmwareError::BadHeader},
      {[](FirmwareFile& f) { f.minor = 2; }, VolcanicFirmwareError::DdkVersion},
      {[](FirmwareFile& f) { f.major = 25; }, VolcanicFirmwareError::DdkVersion},
      {[](FirmwareFile& f) { f.bvnc = kMetaCore.packed(); }, VolcanicFirmwareError::WrongBvnc},
      {[](FirmwareFile& f) { f.flags = 0; }, VolcanicFirmwareError::BuildOptions},                                     // RGX missing
      {[](FirmwareFile& f) { f.flags |= vopt::kBufferSync; }, VolcanicFirmwareError::BuildOptions},                    // an extra strict option
      {[](FirmwareFile& f) { f.flags |= vopt::kPerContextFreelist; }, VolcanicFirmwareError::BuildOptions},
      {[](FirmwareFile& f) { f.flags |= vopt::kOpenSource; }, VolcanicFirmwareError::BuildOptions},
      {[](FirmwareFile& f) { f.entry_size = 20; }, VolcanicFirmwareError::BadHeader},
      {[](FirmwareFile& f) { f.layout_count_override = 200; }, VolcanicFirmwareError::BadHeader},   // the table leaves the block
      {[](FirmwareFile& f) { f.layout[0].id = 18; }, VolcanicFirmwareError::BadLayout},
      {[](FirmwareFile& f) { f.layout[0].type = 6; }, VolcanicFirmwareError::BadLayout},
      {[](FirmwareFile& f) { f.layout[0].base = 0xFFFFF000u; }, VolcanicFirmwareError::BadLayout},
      {[](FirmwareFile& f) { f.layout[1].alloc_offset = 0x9000; }, VolcanicFirmwareError::BadLayout},
      {[](FirmwareFile& f) { f.layout[2].id = 8; }, VolcanicFirmwareError::NoPrivateData},
      {[](FirmwareFile& f) { f.layout[0].type = 2; f.layout[1].type = 2; f.layout[1].alloc_offset = 0x4000 + 0x8000; f.layout[0].alloc_offset = 0x4000; },
       VolcanicFirmwareError::NoCode},
  };
  for (const Case& c : cases) {
    FirmwareFile f = riscv_file();
    c.edit(f);
    const VolcanicFirmwareError e = open_file(f.build_file(), file);
    if (e != c.want) printf("  got %s, want %s\n", volcanic_firmware_error_name(e), volcanic_firmware_error_name(c.want));
    CHECK(e == c.want);
  }
  // Options that may differ: DEBUG, WORKLOAD_ESTIMATION, PDVFS; and the driver's own options checked the other way.
  {
    FirmwareFile f = riscv_file();
    f.flags |= vopt::kDebug | vopt::kWorkloadEstimation | vopt::kPdvfs;
    CHECK(open_file(f.build_file(), file) == VolcanicFirmwareError::None);
    VolcanicDriverBuild b;
    b.options |= vopt::kValidation;
    CHECK(open_file(riscv_file().build_file(), file, b) == VolcanicFirmwareError::BuildOptions);
  }
  // The open-source build carries its own version pair.
  {
    FirmwareFile f = riscv_file();
    f.flags |= vopt::kOpenSource;
    VolcanicDriverBuild b;
    b.options |= vopt::kOpenSource;
    CHECK(open_file(f.build_file(), file, b) == VolcanicFirmwareError::DdkVersion);   // 26.1 is not the open-source pair
    f.major = 9999;
    f.minor = 9999;
    CHECK(open_file(f.build_file(), file, b) == VolcanicFirmwareError::None);
    b.open_source_major = 3;
    b.open_source_minor = 2;
    CHECK(open_file(f.build_file(), file, b) == VolcanicFirmwareError::DdkVersion);
  }
  // The driver count on a virtualisation host: bits 22:18 + 1 against the driver's, only when bit 17 is set.
  {
    FirmwareFile f = riscv_file();
    f.flags |= vopt::kNumDriversSupportedCheck | (2u << vopt::kNumDriversShift);   // three drivers
    VolcanicDriverBuild host;
    host.virtualisation_host = true;
    host.num_drivers = 3;
    CHECK(open_file(f.build_file(), file, host) == VolcanicFirmwareError::None);
    host.num_drivers = 2;
    CHECK(open_file(f.build_file(), file, host) == VolcanicFirmwareError::DriverCount);
    VolcanicDriverBuild native;   // not a host: the count is not checked
    CHECK(open_file(f.build_file(), file, native) == VolcanicFirmwareError::None);
  }
  // The build number: a warning, or fatal when the driver is strict.
  {
    FirmwareFile f = riscv_file();
    f.build = 7036548;
    CHECK(open_file(f.build_file(), file) == VolcanicFirmwareError::None && (file.warnings() & vfw_warning::kDdkBuild));
    VolcanicDriverBuild strict;
    strict.strict_build = true;
    CHECK(open_file(f.build_file(), file, strict) == VolcanicFirmwareError::DdkBuild);
    strict.ddk_build = 7036548;
    CHECK(open_file(f.build_file(), file, strict) == VolcanicFirmwareError::None && file.warnings() == 0);
  }
  // A newer header (version 4, 56 bytes): read as version 3 with a warning.
  {
    FirmwareFile f = riscv_file();
    f.info_version = 4;
    f.header_len = 56;
    CHECK(open_file(f.build_file(), file) == VolcanicFirmwareError::None && (file.warnings() & vfw_warning::kNewerHeader) && file.layout().size() == 6);
  }
  // A processor that is not META or RISC-V, and a device-information size past the file.
  CHECK(open_file(good, file, {}, kRiscvCore, FirmwareProcessor::Mips) == VolcanicFirmwareError::NoProcessor);
  {
    std::vector<uint8_t> bad = good;
    pvrtest::put32(bad, bad.size() - 4096 + 0x28, 0x7FFFFFFF);
    CHECK(open_file(bad, file) == VolcanicFirmwareError::BadHeader);
  }
}

void test_layout_table() {
  PvrRogueVolcanicFirmwareFile file;
  // Entries of size 0 are skipped; at most eight non-empty entries are kept (the rest dropped with a warning).
  {
    FirmwareFile f = riscv_file();
    f.layout.insert(f.layout.begin(), Layout{0, 1, 0, 0, 0, 0});
    for (uint32_t i = 0; i < 4; ++i) f.layout.push_back(Layout{17, 5, 0x80200000u + 0x1000u * i, 0x1000, 0x100, 0x800u + 0x100u * i});
    CHECK(open_file(f.build_file(), file) == VolcanicFirmwareError::None);
    CHECK(file.layout().size() == 8 && (file.warnings() & vfw_warning::kEntryCount) && file.layout()[0].id == 12);
    CHECK(file.object_size(VSectionType::CorememData) == 0x800 + 2 * 0x100);
  }
  // A longer entry stride: the first 24 bytes of each 32-byte entry, a warning.
  {
    FirmwareFile f = riscv_file();
    std::vector<uint8_t> bytes = f.build_file();
    const size_t last = bytes.size() - 4096;
    pvrtest::put32(bytes, last + 0x0C, 32);
    for (size_t i = 0; i < f.layout.size(); ++i) {
      const Layout& e = f.layout[i];
      const size_t at = last + 48 + 32 * i;
      const uint32_t words[8] = {e.id, e.type, e.base, e.max_size, e.alloc_size, e.alloc_offset, 0xDEADBEEF, 0xDEADBEEF};
      for (uint32_t w = 0; w < 8; ++w) pvrtest::put32(bytes, at + 4 * w, words[w]);
    }
    CHECK(open_file(bytes, file) == VolcanicFirmwareError::None && (file.warnings() & vfw_warning::kEntrySize) && file.layout().size() == 6 &&
          file.layout()[5].alloc_size == 0x800);
  }
  // The lookup: inside an entry, at its end, across two entries, wrapping.
  CHECK(open_file(riscv_file().build_file(), file) == VolcanicFirmwareError::None);
  VSectionType type;
  uint64_t offset;
  CHECK(file.locate(0xB0000010u, 16, &type, &offset) && type == VSectionType::Code && offset == 0x8010);
  CHECK(file.locate(0xC0001FF0u, 16, &type, &offset) && type == VSectionType::RoData && offset == 0x1FF0);
  CHECK(!file.locate(0xC0001FF0u, 17, &type, &offset));
  CHECK(file.locate(0x80100800u, 0, &type, &offset) && type == VSectionType::CorememData && offset == 0x800);
  CHECK(!file.locate(0x80100800u, 1, &type, &offset));
  CHECK(!file.locate(0xFFFFFFF0u, 0x20, &type, &offset));
  CHECK(!file.locate(0x50000000u, 4, &type, &offset));
}

void test_placement() {
  PvrRogueVolcanicFirmwareFile file;
  CHECK(open_file(riscv_file().build_file(), file) == VolcanicFirmwareError::None);
  VolcanicObjectPlacement p;
  CHECK(volcanic_place_objects(file, &p) == VolcanicFirmwareError::None);
  CHECK(p.code == 0xE1C0000000ull && p.data == 0xE1C0080000ull && p.rodata == 0xE1C00B0000ull && p.coremem_code_bytes == 0x1000 && p.coremem_data_bytes == 0x800);
  CHECK(vfwheap::kConfigBase == 0xE1C1FD0000ull && vfwheap::kConfigBase + vfwheap::kSysinitOffset == 0xE1C1FF0000ull);
  // The private data is 192 KiB on Volcanic: 192 KiB fits, one page more does not; code 512 KiB; read-only data 128 KiB.
  struct Size { uint32_t index; uint32_t bytes; bool fits; };
  for (const Size& s : {Size{2, 192u << 10, true}, Size{2, (192u << 10) + 4096, false}, Size{0, (512u << 10) - 0x10000, true}, Size{0, (512u << 10) - 0x8000 + 4096, false},
                        Size{3, 128u << 10, true}, Size{3, (128u << 10) + 1, false}}) {
    FirmwareFile f = riscv_file();
    f.layout[s.index].alloc_size = s.bytes;
    f.layout[s.index].max_size = s.bytes;
    if (s.index == 0) f.layout[1].alloc_offset = s.bytes;
    CHECK(open_file(f.build_file(), file) == VolcanicFirmwareError::None);
    CHECK((volcanic_place_objects(file, &p) == VolcanicFirmwareError::None) == s.fits);
  }
}

void test_riscv_load() {
  // Two PT_LOAD segments (uncached code, read-only data) and a BSS-like segment in the private data.
  std::vector<uint8_t> code(0x100), ro(0x40);
  for (size_t i = 0; i < code.size(); ++i) code[i] = uint8_t(i ^ 0x5A);
  for (size_t i = 0; i < ro.size(); ++i) ro[i] = uint8_t(0xC0 + i);
  const std::vector<uint8_t> elf = pvrtest::build_elf({{1, 0x30000100, 0x100, code}, {1, 0xC0000020, 0x80, ro}, {1, 0xA0000040, 0x20, {}}, {4, 0xA0000000, 0x10, {1, 2}}});
  const std::vector<uint8_t> bytes = riscv_file(elf).build_file();
  PvrRogueVolcanicFirmwareFile file;
  CHECK(open_file(bytes, file) == VolcanicFirmwareError::None);
  std::vector<uint8_t> c(file.object_size(VSectionType::Code), 0xAA), d(file.object_size(VSectionType::Data), 0xAA), r(file.object_size(VSectionType::RoData), 0xAA);
  std::vector<uint8_t> cc(file.object_size(VSectionType::CorememCode), 0xAA), cd(file.object_size(VSectionType::CorememData), 0xAA);
  VolcanicFirmwareObjects objects{ByteView(c.data(), c.size()), ByteView(d.data(), d.size()), ByteView(r.data(), r.size()), ByteView(cc.data(), cc.size()),
                                  ByteView(cd.data(), cd.size())};
  CHECK(load_volcanic_image(file, objects, MetaBootInputs{}) == VolcanicFirmwareError::None);
  CHECK(memcmp(c.data() + 0x100, code.data(), code.size()) == 0 && c[0xFF] == 0xAA);
  CHECK(memcmp(r.data() + 0x20, ro.data(), ro.size()) == 0 && r[0x60] == 0 && r[0x9F] == 0 && r[0xA0] == 0xAA);
  CHECK(d[0x40] == 0 && d[0x5F] == 0 && d[0x60] == 0xAA && d[0] == 0xAA);
  // The boot data at offset 0 of the private data: the 32-byte shape, the reserved word untouched.
  VolcanicRiscvBootInputs boot;
  boot.coremem_code_gpu_address = 0xE1C0100000ull;
  boot.coremem_data_gpu_address = 0xE1C0200000ull;
  boot.coremem_code_size = 0x1000;
  boot.coremem_data_size = 0x800;
  CHECK(write_volcanic_riscv_boot_data(file, objects, boot) == VolcanicFirmwareError::None);
  CHECK(pvrtest::get64(d.data()) == 0xE1C0100000ull && pvrtest::get64(d.data() + 8) == 0xE1C0200000ull && pvrtest::get32(d.data() + 0x10) == 0x1000 &&
        pvrtest::get32(d.data() + 0x14) == 0x800 && pvrtest::get32(d.data() + 0x18) == 0 && pvrtest::get32(d.data() + 0x1C) == 0xAAAAAAAAu);
  // The 40-byte shape: two unused words at 0x10, the sizes and flags at 0x18.
  std::vector<uint8_t> d2(d.size(), 0xAA);
  VolcanicFirmwareObjects o2 = objects;
  o2.data = ByteView(d2.data(), d2.size());
  boot.trusted_premap_layout = true;
  CHECK(write_volcanic_riscv_boot_data(file, o2, boot) == VolcanicFirmwareError::None);
  CHECK(pvrtest::get64(d2.data() + 8) == 0xE1C0200000ull && pvrtest::get32(d2.data() + 0x10) == 0xAAAAAAAAu && pvrtest::get32(d2.data() + 0x14) == 0xAAAAAAAAu &&
        pvrtest::get32(d2.data() + 0x18) == 0x1000 && pvrtest::get32(d2.data() + 0x1C) == 0x800 && pvrtest::get32(d2.data() + 0x20) == 0 &&
        pvrtest::get32(d2.data() + 0x24) == 0xAAAAAAAAu);
  // A short private-data object, a load outside the layout, an object shorter than the layout.
  {
    VolcanicFirmwareObjects small = objects;
    small.data = ByteView(d.data(), 16);
    CHECK(write_volcanic_riscv_boot_data(file, small, boot) == VolcanicFirmwareError::ObjectTooSmall);
    small.rodata = ByteView(r.data(), 0x40);
    CHECK(load_volcanic_image(file, small, MetaBootInputs{}) == VolcanicFirmwareError::ObjectTooSmall);
    const std::vector<uint8_t> outside = pvrtest::build_elf({{1, 0x50000000, 0x10, {1}}});
    PvrRogueVolcanicFirmwareFile f2;
    const std::vector<uint8_t> b2 = riscv_file(outside).build_file();
    CHECK(open_file(b2, f2) == VolcanicFirmwareError::None && load_volcanic_image(f2, objects, MetaBootInputs{}) == VolcanicFirmwareError::AddressOutside);
    const std::vector<uint8_t> not_elf(64, 0x12);
    const std::vector<uint8_t> b3 = riscv_file(not_elf).build_file();
    CHECK(open_file(b3, f2) == VolcanicFirmwareError::None && load_volcanic_image(f2, objects, MetaBootInputs{}) == VolcanicFirmwareError::BadImage);
  }
  // META boot data is not RISC-V boot data.
  CHECK(open_file(bytes, file, {}, kRiscvCore, FirmwareProcessor::Meta) == VolcanicFirmwareError::NoPrivateData);
}

void test_meta_load() {
  // META: code at 0x80000 (META_CODE), private data at 0x82000000 masked to 0x02000000, read-only data, core-memory code.
  pvrtest::LdrBuilder ldr;
  ldr.load_mem(0x00000400, std::vector<uint8_t>(32, 0x77));                     // code, past the boot-configuration list area start
  ldr.load_mem(0x82000010 & 0x7FFFFFFF, {1, 2, 3, 4});                          // private data
  ldr.zero_mem(0x03000000, 0x40);                                               // read-only data zeroed
  ldr.config({{2, 0x04830100, 0x11}, {2, 0x04830104, 0x22}});
  FirmwareFile f;
  f.bvnc = kMetaCore.packed();
  f.flags = vopt::kRgx;
  f.major = 26;
  f.minor = 1;
  f.build = 0;
  f.processor_image = ldr.build();
  f.layout = {
      {0, 1, 0x00000000, 0x80000, 0x10000, 0},    // META_CODE
      {1, 2, 0x02000000, 0x30000, 0x8000, 0},     // META_PRIVATE_DATA
      {2, 3, 0x03000000, 0x20000, 0x1000, 0},     // META_PRIVATE_RODATA
      {3, 4, 0x80000000, 0x10000, 0x2000, 0},     // META_COREMEM_CODE
  };
  const std::vector<uint8_t> bytes = f.build_file();
  PvrRogueVolcanicFirmwareFile file;
  CHECK(open_file(bytes, file, {}, kMetaCore, FirmwareProcessor::Meta) == VolcanicFirmwareError::None);
  CHECK(file.private_data() == file.entry(VSectionId::MetaPrivateData));
  std::vector<uint8_t> c(0x10000, 0xAA), d(0x8000, 0xAA), r(0x1000, 0xAA), cc(0x2000, 0xAA);
  VolcanicFirmwareObjects objects{ByteView(c.data(), c.size()), ByteView(d.data(), d.size()), ByteView(r.data(), r.size()), ByteView(cc.data(), cc.size()), ByteView()};
  MetaBootInputs meta;
  meta.data_gpu_address = 0xE1C0080000ull;
  meta.coremem_bytes = 0x10000;
  uint32_t writes = 0;
  CHECK(load_volcanic_image(file, objects, meta, &writes) == VolcanicFirmwareError::None && writes == 2);
  CHECK(c[0x400] == 0x77 && c[0x41F] == 0x77 && d[0x10] == 1 && d[0x13] == 4 && r[0] == 0 && r[0x3F] == 0 && r[0x40] == 0xAA);
  // The boot-configuration list at byte 512 of the code: JTAG thread, then segment 1 over META_PRIVATE_DATA at the data object's address.
  CHECK(pvrtest::get32(c.data() + 512) == 0x04830030u && pvrtest::get32(c.data() + 516) == 4);
  CHECK(pvrtest::get32(c.data() + 520) == 0x04850010u && pvrtest::get32(c.data() + 524) == (0x02000000u | 0xF00 | 2));
  CHECK(pvrtest::get32(c.data() + 536) == 0x04850018u && pvrtest::get32(c.data() + 540) == 0xC0080000u);
  CHECK(pvrtest::get32(c.data() + 552) == 0x04830100u && pvrtest::get32(c.data() + 556) == 0x11 && pvrtest::get32(c.data() + 564) == 0x22);
  // A RISC-V-only operation on a META file.
  CHECK(write_volcanic_riscv_boot_data(file, objects, VolcanicRiscvBootInputs{}) == VolcanicFirmwareError::NoProcessor);
  // The RISC-V private-data entry does not make a META file.
  CHECK(open_file(bytes, file, {}, kMetaCore, FirmwareProcessor::RiscV) == VolcanicFirmwareError::NoPrivateData);
}

// Truncations and flipped bits of a file: refused or opened, never read outside the buffer (ASan); an opened one loads within bounds.
void test_corruption() {
  std::vector<uint8_t> code(0x40, 0x33);
  const std::vector<uint8_t> elf = pvrtest::build_elf({{1, 0x30000000, 0x40, code}});
  const std::vector<uint8_t> good = riscv_file(elf).build_file();
  uint32_t refused = 0;
  for (size_t cut = 0; cut < good.size(); cut += 509) {
    std::vector<uint8_t> part(good.begin(), good.begin() + static_cast<long>(cut));
    PvrRogueVolcanicFirmwareFile file;
    if (open_file(part, file) != VolcanicFirmwareError::None) ++refused;
  }
  CHECK(refused > 0);
  const size_t last = good.size() - 4096;
  std::vector<uint8_t> c(0x18000), d(0x4000), r(0x2000), cc(0x1000), cd(0x800);
  VolcanicFirmwareObjects objects{ByteView(c.data(), c.size()), ByteView(d.data(), d.size()), ByteView(r.data(), r.size()), ByteView(cc.data(), cc.size()),
                                  ByteView(cd.data(), cd.size())};
  uint32_t opened = 0, flips = 0;
  for (size_t byte = last; byte < last + 48 + 24 * 6; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> bad = good;
      bad[byte] ^= uint8_t(1u << bit);
      ++flips;
      PvrRogueVolcanicFirmwareFile file;
      if (open_file(bad, file) != VolcanicFirmwareError::None) continue;
      ++opened;
      VolcanicObjectPlacement p;
      (void)volcanic_place_objects(file, &p);
      if (file.object_size(VSectionType::Code) <= c.size() && file.object_size(VSectionType::Data) <= d.size() && file.object_size(VSectionType::RoData) <= r.size() &&
          file.object_size(VSectionType::CorememCode) <= cc.size() && file.object_size(VSectionType::CorememData) <= cd.size()) {
        (void)load_volcanic_image(file, objects, MetaBootInputs{});
        (void)write_volcanic_riscv_boot_data(file, objects, VolcanicRiscvBootInputs{});
      }
    }
  }
  CHECK(opened > 0 && opened < flips);
  // The ELF image's own corruption.
  for (size_t byte = 0; byte < elf.size(); ++byte) {
    std::vector<uint8_t> bad = elf;
    bad[byte] ^= 0x80;
    const std::vector<uint8_t> bytes = riscv_file(bad).build_file();
    PvrRogueVolcanicFirmwareFile file;
    if (open_file(bytes, file) == VolcanicFirmwareError::None) (void)load_volcanic_image(file, objects, MetaBootInputs{});
  }
}

// The generated interface header against sizes and values typed from PowerVrRogue.VolcanicFirmwareInterface.md and Volcanic section 8.
void test_generated_interface() {
  CHECK(vfwif::kStructureCount == 113);
  CHECK(vfwif::Sysinit::kSize == 544 && vfwif::SysinitOpenSource::kSize == 576 && vfwif::Osinit::kSize == 128);
  CHECK(vfwif::Sysdata::kSize == 3904 && vfwif::SysdataOneThread::kSize == 3888 && vfwif::Osdata::kSize == 1104 && vfwif::OsdataOneThread::kSize == 1096);
  CHECK(vfwif::KccbCmd::kSize == 112 && vfwif::FwccbCmd::kSize == 112 && vfwif::CcbCtl::kSize == 16 && vfwif::CcbCtlOpenSource::kSize == 136);
  CHECK(vfwif::Sysinit::bFirmwareStarted.offset == 0xB8 && vfwif::Sysinit::ui32MarkerVal.offset == 0x140 && vfwif::Sysinit::sPDSExecBase.offset == 0x8);
  CHECK(vfwif::Osinit::psKernelCCBCtl.offset == 0 && vfwif::Osinit::sFwOsData.offset == 0x24 && vfwif::Osinit::sRGXCompChecks.bytes == 64);
  CHECK(vfwif::CcbCtlOpenSource::ui32ReadOffset.offset == 0x80 && vfwif::Osdata::ui32KCCBCmdsExecuted.offset == 0x238 &&
        vfwif::OsdataOneThread::ui32KCCBCmdsExecuted.offset == 0x234);
  CHECK(vfwif::RGXFWIF_KCCB_CMD_KICK == 0x2ABC0065u && vfwif::RGXFWIF_KCCB_CMD_POW == 0x2ABC00C8u && vfwif::RGXFWIF_KCCB_CMD_PLATFORM_CMD == 0x2ABC0190u &&
        vfwif::RGXFWIF_KCCB_CMD_HWPERF_UPDATE_CONFIG == 0x2ABC012Cu);
  CHECK(vfwif::RGXFWIF_POW_FORCED_IDLE == 2 && vfwif::RGXFWIF_POW_IDLE == 3 && vfwif::FW_BOOT_FW_PRIV_DATA_INIT_STARTED == 8);
  CHECK(vfwif::RGX_FIRMWARE_RAW_HEAP_BASE == vfwheap::kBase && vfwif::RGX_FIRMWARE_CONFIG_HEAP_BASE == vfwheap::kConfigBase &&
        vfwif::RGX_FIRMWARE_CONFIG_HEAP_SIZE == vfwheap::kConfigSize && vfwif::RGX_FIRMWARE_RAW_HEAP_SIZE == vfwheap::kSize);
  CHECK(vfwif::RGXFWIF_CCB_CMD_MAX_UFOS == 64);
}

}  // namespace

int main() {
  test_header_checks();
  test_layout_table();
  test_placement();
  test_riscv_load();
  test_meta_load();
  test_corruption();
  test_generated_interface();
  printf("PvrRogueVolcanicFirmwareTest: %d checks, %d failed\n", g_checks, g_failed);
  return g_failed == 0 ? 0 : 1;
}
