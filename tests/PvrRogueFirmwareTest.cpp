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

// The PowerVR Rogue firmware file and its loaders (PowerVrRogue/PvrRogueFirmware) against files built by tests/FakePvrRogueFirmware.hpp: every header
// and layout rule of section 8, address translation through the layout, the ELF loader (MIPS, RISC-V), the META LDR stream and its boot-configuration
// list worked out by hand, the RISC-V and MIPS boot data, and every truncated prefix and bit flip of the parsed parts.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakePvrRogueFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmware.hpp"

using namespace hardware;
using namespace hardware::pvr_rogue;
using pvrtest::get32;
using pvrtest::get64;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Bvnc kBxs{36, 53, 104, 796};
constexpr Bvnc kAxe{33, 15, 11, 3};
constexpr Bvnc kMeta{4, 40, 2, 51};

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }
ByteView writable(std::vector<uint8_t>& bytes) { return ByteView(bytes.data(), bytes.size()); }

std::vector<uint8_t> info_with(std::vector<std::pair<uint32_t, uint64_t>> features) {
  pvrtest::DeviceInfoBlock block;
  block.features = std::move(features);
  return block.build(pvrtest::valued_features());
}

// A RISC-V firmware file: uncached code at 0xC0000000, cached code at 0x40000000 (both in the code object), private data at 0x50000000.
pvrtest::FirmwareFile riscv_file(std::vector<uint8_t> image) {
  pvrtest::FirmwareFile file;
  file.bvnc = kBxs.packed();
  file.processor_image = std::move(image);
  file.device_info = info_with({{37, 0}, {36, 40}});
  file.layout = {{10, 1, 0xC0000000u, 0x2000, 0x2000, 0}, {11, 1, 0x40000000u, 0x8000, 0x3000, 0x2000}, {12, 2, 0x50000000u, 0x4000, 0x2000, 0}};
  return file;
}

std::vector<uint8_t> riscv_elf() {
  std::vector<uint8_t> boot(16), cached(0x20), data(8);
  for (size_t i = 0; i < boot.size(); ++i) boot[i] = uint8_t(0xB0 + i);
  for (size_t i = 0; i < cached.size(); ++i) cached[i] = uint8_t(0xC0 + i);
  for (size_t i = 0; i < data.size(); ++i) data[i] = uint8_t(0xD0 + i);
  return pvrtest::build_elf({{1, 0xC0000000u, 0x100, boot}, {2, 0x40000000u, 0x10, {1, 2, 3}}, {1, 0x40001000u, 0x40, cached}, {1, 0x50000100u, 8, data}});
}

struct Objects {
  std::vector<uint8_t> code, data, coremem_code, coremem_data;
  explicit Objects(const PvrRogueFirmwareFile& file, uint8_t fill = 0x5A)
      : code(file.object_size(SectionType::Code), fill), data(file.object_size(SectionType::Data), fill),
        coremem_code(file.object_size(SectionType::CorememCode), fill), coremem_data(file.object_size(SectionType::CorememData), fill) {}
  FirmwareObjects views() { return {writable(code), writable(data), writable(coremem_code), writable(coremem_data)}; }
};

void test_header() {
  const std::vector<uint8_t> good = riscv_file(riscv_elf()).build_file();
  PvrRogueFirmwareFile file;
  CHECK(file.open(view(good), kBxs) == FirmwareError::None);
  CHECK(file.processor() == FirmwareProcessor::RiscV && file.header().version_minor == 1 && file.header().version_build == 6976702);
  CHECK(file.layout().size() == 3 && file.object_size(SectionType::Code) == 0x5000 && file.object_size(SectionType::Data) == 0x2000);
  CHECK(file.object_size(SectionType::CorememCode) == 0 && file.object_size(SectionType::None) == 0);
  CHECK(file.device_info().value(Feature::PhysBusWidth) == 40);
  CHECK(file.processor_image().size() + 4096 + file.header().device_info_size == good.size());
  CHECK(file.entry(SectionId::RiscvPrivateData) && !file.entry(SectionId::MetaCode));

  auto expect = [](pvrtest::FirmwareFile f, FirmwareError wanted, Bvnc core = kBxs) {
    const std::vector<uint8_t> bytes = f.build_file();
    PvrRogueFirmwareFile out;
    return out.open(view(bytes), core) == wanted;
  };
  pvrtest::FirmwareFile f = riscv_file(riscv_elf());
  CHECK(expect(f, FirmwareError::WrongBvnc, kAxe));
  { auto g = f; g.info_version = 2; CHECK(expect(g, FirmwareError::BadHeader)); }
  { auto g = f; g.header_len = 40; CHECK(expect(g, FirmwareError::BadHeader)); }
  { auto g = f; g.entry_size = 28; CHECK(expect(g, FirmwareError::BadHeader)); }
  { auto g = f; g.layout_count_override = 9; CHECK(expect(g, FirmwareError::BadHeader)); }
  { auto g = f; g.flags = 0; CHECK(expect(g, FirmwareError::NotOpenSource)); }
  { auto g = f; g.flags = 3; CHECK(expect(g, FirmwareError::None)); }
  { auto g = f; g.major = 2; CHECK(expect(g, FirmwareError::BadVersion)); }
  { auto g = f; g.major = 0; CHECK(expect(g, FirmwareError::BadVersion)); }
  { auto g = f; g.device_info = info_with({{36, 40}}); CHECK(expect(g, FirmwareError::NoProcessor)); }
  { auto g = f; g.layout[2].id = 7; CHECK(expect(g, FirmwareError::NoPrivateData)); }          // MIPS private data on a RISC-V core
  { auto g = f; g.layout[0].type = 5; CHECK(expect(g, FirmwareError::BadLayout)); }
  { auto g = f; g.layout[0].id = 15; CHECK(expect(g, FirmwareError::BadLayout)); }
  { auto g = f; g.layout[0].alloc_size = 0; CHECK(expect(g, FirmwareError::BadLayout)); }
  { auto g = f; g.layout[0].base = 0xFFFFF000u; g.layout[0].alloc_size = 0x2000; CHECK(expect(g, FirmwareError::BadLayout)); }   // wraps
  { auto g = f; g.layout[1].alloc_offset = 0x2001; CHECK(expect(g, FirmwareError::BadLayout)); }                                   // past its object
  { auto g = f; g.layout.push_back({1, 0, 0x10000000u, 0, 0x1000, 0}); CHECK(expect(g, FirmwareError::None)); }                  // type none: no object
  { auto g = f; g.layout_count_override = 0; CHECK(expect(g, FirmwareError::NoPrivateData)); }

  // Size rules and a device-information size larger than the file.
  PvrRogueFirmwareFile out;
  std::vector<uint8_t> odd = good;
  odd.push_back(0);
  CHECK(out.open(view(odd), kBxs) == FirmwareError::BadSize);
  CHECK(out.open(ConstByteView(), kBxs) == FirmwareError::BadSize);
  std::vector<uint8_t> big_info = good;
  pvrtest::put32(big_info, good.size() - 4096 + 0x28, uint32_t(good.size()));
  CHECK(out.open(view(big_info), kBxs) == FirmwareError::BadDeviceInfo);
  std::vector<uint8_t> bad_info = good;
  pvrtest::put32(bad_info, good.size() - 4096 + 0x28, 8);   // too short for the device-information header
  CHECK(out.open(view(bad_info), kBxs) == FirmwareError::BadDeviceInfo);
  for (FirmwareError e : {FirmwareError::None, FirmwareError::BadImage, FirmwareError::ObjectTooSmall}) CHECK(firmware_error_name(e)[0] != '?');

  // Every bit of the information header, the layout table and the device-information block flipped: opens or fails, never reads outside.
  const size_t last = good.size() - 4096;
  const size_t info_at = last - file.header().device_info_size;
  for (size_t at = info_at; at < last + 48 + 3 * 24; ++at) {
    for (int bit = 0; bit < 8; ++bit) {
      std::vector<uint8_t> flip = good;
      flip[at] ^= uint8_t(1u << bit);
      PvrRogueFirmwareFile flipped;
      if (flipped.open(view(flip), kBxs) != FirmwareError::None) continue;
      Objects objects(flipped);
      (void)load_elf_image(flipped, objects.views());
    }
  }
}

void test_locate() {
  const std::vector<uint8_t> bytes = riscv_file(riscv_elf()).build_file();
  PvrRogueFirmwareFile file;
  CHECK(file.open(view(bytes), kBxs) == FirmwareError::None);
  SectionType type;
  uint64_t offset;
  CHECK(file.locate(0xC0000000u, 0x2000, &type, &offset) && type == SectionType::Code && offset == 0);
  CHECK(file.locate(0x40000010u, 16, &type, &offset) && type == SectionType::Code && offset == 0x2010);
  CHECK(file.locate(0x50001FFFu, 1, &type, &offset) && type == SectionType::Data && offset == 0x1FFF);
  CHECK(file.locate(0x50000000u, 0, &type, &offset) && offset == 0);
  CHECK(!file.locate(0x50001FFFu, 2, &type, &offset));     // crosses the end
  CHECK(!file.locate(0x50002000u, 1, &type, &offset));     // past the allocation (inside max_size)
  CHECK(!file.locate(0x3FFFFFFFu, 2, &type, &offset));     // starts before the entry
  CHECK(!file.locate(0xFFFFFFF0u, 0x20, &type, &offset));  // wraps
}

void test_elf() {
  const std::vector<uint8_t> bytes = riscv_file(riscv_elf()).build_file();
  PvrRogueFirmwareFile file;
  CHECK(file.open(view(bytes), kBxs) == FirmwareError::None);
  Objects objects(file);
  CHECK(load_elf_image(file, objects.views()) == FirmwareError::None);
  for (int i = 0; i < 16; ++i) CHECK(objects.code[i] == uint8_t(0xB0 + i));
  for (int i = 16; i < 0x100; ++i) CHECK(objects.code[i] == 0);              // up to p_memsz zeroed
  CHECK(objects.code[0x100] == 0x5A);                                          // beyond it untouched
  CHECK(objects.code[0x2000] == 0x5A);                                         // the PT_DYNAMIC-like segment was not loaded
  for (int i = 0; i < 0x20; ++i) CHECK(objects.code[0x3000 + i] == uint8_t(0xC0 + i));
  for (int i = 0x20; i < 0x40; ++i) CHECK(objects.code[0x3000 + i] == 0);
  for (int i = 0; i < 8; ++i) CHECK(objects.data[0x100 + i] == uint8_t(0xD0 + i));

  auto load = [](std::vector<uint8_t> image) {
    const std::vector<uint8_t> b = riscv_file(std::move(image)).build_file();
    PvrRogueFirmwareFile f;
    if (f.open(view(b), kBxs) != FirmwareError::None) return FirmwareError::BadHeader;
    Objects o(f);
    return load_elf_image(f, o.views());
  };
  std::vector<uint8_t> bad = riscv_elf();
  bad[0] = 0x7E;
  CHECK(load(bad) == FirmwareError::BadImage);
  bad = riscv_elf();
  bad[4] = 2;   // ELFCLASS64
  CHECK(load(bad) == FirmwareError::BadImage);
  CHECK(load(pvrtest::build_elf({{1, 0x50000000u, 4, {1, 2, 3, 4, 5}}})) == FirmwareError::BadImage);          // filesz > memsz
  CHECK(load(pvrtest::build_elf({{1, 0x60000000u, 4, {1, 2, 3, 4}}})) == FirmwareError::AddressOutside);       // in no entry
  CHECK(load(pvrtest::build_elf({{1, 0x50001FFCu, 8, {1, 2, 3, 4}}})) == FirmwareError::AddressOutside);       // crosses the entry's end
  CHECK(load(pvrtest::build_elf({{1, 0x50000000u, 0, {}}})) == FirmwareError::None);                           // empty segment
  bad = pvrtest::build_elf({{1, 0x50000000u, 4, {1, 2, 3, 4}}});
  pvrtest::put32(bad, 52 + 4, 0xFFFFFFF0u);   // p_offset outside the image
  CHECK(load(bad) == FirmwareError::BadImage);
  bad = riscv_elf();
  pvrtest::put16(bad, 42, 16);   // program headers too small
  CHECK(load(bad) == FirmwareError::BadImage);

  // Every truncated prefix of the image and every bit flip of its headers: loads or fails, never touches memory outside the objects.
  const std::vector<uint8_t> elf = riscv_elf();
  for (size_t n = 0; n < elf.size(); ++n) (void)load(std::vector<uint8_t>(elf.begin(), elf.begin() + n));
  bad = riscv_elf();
  pvrtest::put32(bad, 28, 0xFFFFFF00u);   // program headers beyond the image (the file pads the image to 4 KiB, so a short image reads zeros)
  CHECK(load(bad) == FirmwareError::BadImage);
  for (size_t bit = 0; bit < (52 + 4 * 32) * 8; ++bit) {
    std::vector<uint8_t> flip = elf;
    flip[bit / 8] ^= uint8_t(1u << (bit % 8));
    (void)load(flip);
  }
}

// A META file: code at META 0x40000000, private data at 0x10000000, 4 KiB of coremem code and data.
pvrtest::FirmwareFile meta_file(std::vector<uint8_t> ldr, uint32_t code_bytes = 0x4000) {
  pvrtest::FirmwareFile file;
  file.bvnc = kMeta.packed();
  file.processor_image = std::move(ldr);
  file.device_info = info_with({{25, 3}, {26, 32}});
  file.layout = {{0, 1, 0x40000000u, 0x8000, code_bytes, 0}, {1, 2, 0x10000000u, 0x4000, 0x2000, 0}, {2, 3, 0x80000000u, 0x8000, 0x1000, 0},
                 {3, 4, 0x82000000u, 0x8000, 0x1000, 0}};
  return file;
}

constexpr MetaBootInputs kMetaInputs{0xE1'C000'4000ull, 0xF0001000u, 0x1000, 32 * 1024};

pvrtest::LdrBuilder meta_stream() {
  pvrtest::LdrBuilder ldr;
  ldr.load_mem(0xC0001000u, {1, 2, 3, 4, 5, 6, 7, 8});   // global-range bit cleared: code + 0x1000
  ldr.load_mem(0x10000010u, {9, 10, 11});                 // data + 0x10
  ldr.load_mem(0x80000020u, {12, 13});                    // coremem code + 0x20 (bit 31 kept)
  ldr.zero_mem(0x90000100u, 16);                          // data + 0x100
  ldr.zero_mem(0x82000000u, 64);                          // coremem data: skipped
  ldr.command(0x12);                                      // a comment (LOADMMREG would be rejected)
  ldr.command(3);                                         // START_THREADS: ignored
  ldr.config({{2, 0x04820000u, 0x11}, {2, 0x04820008u, 0x22}});
  ldr.config({{2, 0x04830100u, 0x33}});
  return ldr;
}

void test_meta() {
  const std::vector<uint8_t> bytes = meta_file(meta_stream().build()).build_file();
  PvrRogueFirmwareFile file;
  CHECK(file.open(view(bytes), kMeta) == FirmwareError::None);
  CHECK(file.processor() == FirmwareProcessor::Meta && file.device_info().value(Feature::MetaCorememSize) == 32);
  Objects objects(file);
  uint32_t writes = 0;
  CHECK(load_meta_image(file, objects.views(), kMetaInputs, &writes) == FirmwareError::None);
  CHECK(writes == 3);
  for (int i = 0; i < 8; ++i) CHECK(objects.code[0x1000 + i] == i + 1);
  CHECK(objects.data[0x10] == 9 && objects.data[0x11] == 10 && objects.data[0x12] == 11 && objects.data[0x13] == 0x5A);
  CHECK(objects.coremem_code[0x20] == 12 && objects.coremem_code[0x21] == 13);
  for (int i = 0; i < 16; ++i) CHECK(objects.data[0x100 + i] == 0);
  CHECK(objects.data[0x110] == 0x5A);
  for (int i = 0; i < 64; ++i) CHECK(objects.coremem_data[i] == 0x5A);

  // The boot-configuration list, worked out from section 8 (data object at GPU 0xE1C0004000; segment out | data master 7 << 40).
  const uint32_t expected[][2] = {
      {0x04830030u, 0x4},
      {0x04850010u, 0x10000000u | 0xF00 | 0x2}, {0x04850014u, 0x1FFF}, {0x04850018u, 0xC0004000u}, {0x0485001Cu, 0x7E1},
      {0x04820000u, 0x11}, {0x04820008u, 0x22}, {0x04830100u, 0x33},
      {0x04830600u, 0xC0C0},
      {0x04830200u, 0x8000000Fu}, {0x04830208u, 0x80000000u}, {0x04830210u, 0x80000000u}, {0x04830218u, 0x80000000u},
      {0x04830018u, 1},
      {0x04830220u, 0xF}, {0x04830228u, 0}, {0x04830230u, 0}, {0x04830238u, 0},
      {0x04830020u, 1},
      {0x040000C0u, 0},
      {0, 0},
      {0xF0001000u, 0x1000},
      {0, 0},
  };
  size_t at = 512;
  for (const auto& pair : expected) {
    CHECK(get32(&objects.code[at]) == pair[0] && get32(&objects.code[at + 4]) == pair[1]);
    if (get32(&objects.code[at]) != pair[0] || get32(&objects.code[at + 4]) != pair[1]) printf("  pair at %zu: %08x %08x\n", at, get32(&objects.code[at]), get32(&objects.code[at + 4]));
    at += 8;
  }
  CHECK(objects.code[at] == 0x5A);   // nothing written after the list

  // No coremem code: the pair is (0, 0).
  Objects plain(file);
  MetaBootInputs no_coremem = kMetaInputs;
  no_coremem.coremem_code_fw_address = 0;
  CHECK(load_meta_image(file, plain.views(), no_coremem) == FirmwareError::None);
  CHECK(get64(&plain.code[512 + 21 * 8]) == 0);
  // A small data entry: the segment limit is at least 0x1000 - 1.
  {
    pvrtest::FirmwareFile f = meta_file(meta_stream().build());
    f.layout[1].alloc_size = 0x800;
    const std::vector<uint8_t> b = f.build_file();
    PvrRogueFirmwareFile small;
    CHECK(small.open(view(b), kMeta) == FirmwareError::None);
    Objects o(small);
    CHECK(load_meta_image(small, o.views(), kMetaInputs) == FirmwareError::None);
    CHECK(get32(&o.code[512 + 2 * 8]) == 0x04850014u && get32(&o.code[512 + 2 * 8 + 4]) == 0xFFF);
  }

  auto load = [](pvrtest::LdrBuilder ldr, uint32_t code_bytes = 0x4000) {
    const std::vector<uint8_t> b = meta_file(ldr.build(), code_bytes).build_file();
    PvrRogueFirmwareFile f;
    if (f.open(view(b), kMeta) != FirmwareError::None) return FirmwareError::BadHeader;
    Objects o(f);
    return load_meta_image(f, o.views(), kMetaInputs);
  };
  { pvrtest::LdrBuilder l; l.command(1); CHECK(load(l) == FirmwareError::BadImage); }                       // LOADCORE
  { pvrtest::LdrBuilder l; l.command(2); CHECK(load(l) == FirmwareError::BadImage); }                       // LOADMMREG
  { pvrtest::LdrBuilder l; l.command(6); CHECK(load(l) == FirmwareError::BadImage); }                       // unknown
  { pvrtest::LdrBuilder l; l.config({{1, 0, 0}}); CHECK(load(l) == FirmwareError::BadImage); }             // READ
  { pvrtest::LdrBuilder l; l.config({{0, 0, 0}}); CHECK(load(l) == FirmwareError::BadImage); }             // PAUSE
  { pvrtest::LdrBuilder l; l.config({{3, 0, 0}}); CHECK(load(l) == FirmwareError::BadImage); }             // MEMSET
  { pvrtest::LdrBuilder l; l.config({{4, 0, 0}}); CHECK(load(l) == FirmwareError::BadImage); }             // MEMCHECK
  { pvrtest::LdrBuilder l = meta_stream(); l.loop = true; CHECK(load(l) == FirmwareError::BadImage); }     // a chain that loops
  { pvrtest::LdrBuilder l; l.load_mem(0x20000000u, {1}); CHECK(load(l) == FirmwareError::AddressOutside); }
  { pvrtest::LdrBuilder l; l.zero_mem(0x10001FF0u, 0x20); CHECK(load(l) == FirmwareError::AddressOutside); }
  { pvrtest::LdrBuilder l; l.command(3); CHECK(load(l) == FirmwareError::None); }                           // a stream that only starts threads
  CHECK(load(meta_stream(), 0x200) == FirmwareError::AddressOutside);   // the LOADMEM at code + 0x1000 no longer fits
  {
    pvrtest::LdrBuilder l;
    l.config({{2, 1, 1}});
    CHECK(load(l, 0x280) == FirmwareError::ObjectTooSmall);              // 512 + the list does not fit 0x280 bytes
  }
  {
    // CONFIG data whose length is not a whole number of entries.
    pvrtest::LdrBuilder l;
    l.blocks.push_back({5, {0, 0, 0, 0}, std::vector<uint8_t>(13, 0)});
    CHECK(load(l) == FirmwareError::BadImage);
  }
  {
    // More CONFIG writes than the list keeps.
    pvrtest::LdrBuilder l;
    std::vector<std::array<uint32_t, 3>> many(kMetaMaxConfigWrites + 1, {2, 0x04800000u, 0});
    l.config(many);
    CHECK(load(l, 0x8000) == FirmwareError::BadImage);
  }
  // A level-2 length below 6.
  {
    std::vector<uint8_t> ldr = meta_stream().build();
    const uint32_t level2 = get32(&ldr[16 + 8 + 4]);   // first block's cmd_data[1]
    pvrtest::put16(ldr, level2 + 2, 5);
    const std::vector<uint8_t> b = meta_file(ldr).build_file();
    PvrRogueFirmwareFile f;
    CHECK(f.open(view(b), kMeta) == FirmwareError::None);
    Objects o(f);
    CHECK(load_meta_image(f, o.views(), kMetaInputs) == FirmwareError::BadImage);
  }
  // Every truncated prefix and every bit flip of the stream.
  const std::vector<uint8_t> stream = meta_stream().build();
  for (size_t n = 0; n < stream.size(); ++n) {
    const std::vector<uint8_t> b = meta_file(std::vector<uint8_t>(stream.begin(), stream.begin() + n)).build_file();
    PvrRogueFirmwareFile f;
    if (f.open(view(b), kMeta) != FirmwareError::None) continue;
    Objects o(f);
    (void)load_meta_image(f, o.views(), kMetaInputs);
  }
  for (size_t bit = 0; bit < stream.size() * 8; ++bit) {
    std::vector<uint8_t> flip = stream;
    flip[bit / 8] ^= uint8_t(1u << (bit % 8));
    const std::vector<uint8_t> b = meta_file(flip).build_file();
    PvrRogueFirmwareFile f;
    if (f.open(view(b), kMeta) != FirmwareError::None) continue;
    Objects o(f);
    (void)load_meta_image(f, o.views(), kMetaInputs);
  }
  // A META file without a data entry cannot build segment 1.
  {
    pvrtest::FirmwareFile f = meta_file(meta_stream().build());
    f.layout[1].type = 0;
    const std::vector<uint8_t> b = f.build_file();
    PvrRogueFirmwareFile nf;
    CHECK(nf.open(view(b), kMeta) == FirmwareError::None);
    Objects o(nf);
    CHECK(load_meta_image(nf, o.views(), kMetaInputs) == FirmwareError::BadLayout);
  }
}

void test_boot_data() {
  // RISC-V: at the start of the private data.
  {
    const std::vector<uint8_t> bytes = riscv_file(riscv_elf()).build_file();
    PvrRogueFirmwareFile file;
    CHECK(file.open(view(bytes), kBxs) == FirmwareError::None);
    Objects objects(file);
    const RiscvBootInputs in{0xE1'C001'0000ull, 0xE1'C002'0000ull, 0xD0010000u, 0xD0020000u, 0x3000, 0x4000};
    CHECK(write_riscv_boot_data(file, objects.views(), in) == FirmwareError::None);
    CHECK(get64(&objects.data[0]) == 0xE1'C001'0000ull && get64(&objects.data[8]) == 0xE1'C002'0000ull);
    CHECK(get32(&objects.data[0x10]) == 0xD0010000u && get32(&objects.data[0x14]) == 0xD0020000u);
    CHECK(get32(&objects.data[0x18]) == 0x3000 && get32(&objects.data[0x1C]) == 0x4000);
    CHECK(get32(&objects.data[0x20]) == 0 && get32(&objects.data[0x24]) == 0 && objects.data[0x28] == 0x5A);
    Objects tiny(file);
    tiny.data.resize(0x20);
    CHECK(write_riscv_boot_data(file, tiny.views(), in) == FirmwareError::ObjectTooSmall);
  }
  // MIPS: boot data and stack in the data object.
  {
    pvrtest::FirmwareFile f;
    f.bvnc = kAxe.packed();
    f.processor_image = pvrtest::build_elf({});
    f.device_info = info_with({{27, 0}, {36, 36}});
    f.layout = {{4, 1, 0xC0000000u, 0x10000, 0x8000, 0}, {7, 2, 0xC0010000u, 0x2000, 0x1000, 0}, {8, 2, 0xC0011000u, 0x1000, 0x1000, 0x1000},
                {9, 2, 0xC0012000u, 0x1000, 0x1000, 0x2000}};
    const std::vector<uint8_t> bytes = f.build_file();
    PvrRogueFirmwareFile file;
    CHECK(file.open(view(bytes), kAxe) == FirmwareError::None);
    CHECK(file.processor() == FirmwareProcessor::Mips);
    Objects objects(file);
    CHECK(load_elf_image(file, objects.views()) == FirmwareError::None);
    const MipsBootInputs in{0x8'0010'0000ull, 0x4'E200'0000ull, {0x8'0200'0000ull, 0x8'0200'1000ull, 0x8'0200'2000ull, 0x8'0200'3000ull}};
    CHECK(write_mips_boot_data(file, objects.views(), in) == FirmwareError::None);
    const uint8_t* boot = &objects.data[0x1000];
    CHECK(get64(boot) == 0x8'0010'2000ull && get64(boot + 8) == 0x4'E200'0000ull);
    for (int i = 0; i < 4; ++i) CHECK(get64(boot + 16 + 8 * i) == 0x8'0200'0000ull + 0x1000ull * i);
    CHECK(get32(boot + 48) == 12 && get32(boot + 52) == 4 && get32(boot + 56) == 0 && get32(boot + 60) == 0 && boot[64] == 0x5A);
    // Without a stack entry, or with the stack in the code object, the boot data cannot be written.
    pvrtest::FirmwareFile g = f;
    g.layout[3].type = 1;
    const std::vector<uint8_t> gb = g.build_file();
    PvrRogueFirmwareFile gf;
    CHECK(gf.open(view(gb), kAxe) == FirmwareError::None);
    Objects go(gf);
    CHECK(write_mips_boot_data(gf, go.views(), in) == FirmwareError::BadLayout);
    CHECK(write_riscv_boot_data(file, objects.views(), {}) == FirmwareError::NoPrivateData);
  }
}

}  // namespace

int main() {
  test_header();
  test_locate();
  test_elf();
  test_meta();
  test_boot_data();
  if (g_failed) {
    printf("PvrRogueFirmwareTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("PvrRogueFirmwareTest: all passed\n");
  return 0;
}
