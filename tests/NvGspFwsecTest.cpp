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

// FWSEC out of the VBIOS (GspRm.md 8.2.1 to 8.2.3, VideoBios.md 8): synthetic FWSEC sections built from the document's layouts, with v2
// and v3 descriptors; the FRTS and SB patches byte by byte; the signature choice for every fuse value; every malformed field; every
// truncation and every single-bit flip (no read outside the section, no crash, status consistent); out of memory.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspFwsec.hpp"
#include "DmaArena.hpp"

using namespace hardware::nv_gsp;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using F = NvGspFwsecStatus;

void w8(std::vector<uint8_t>& b, size_t at, uint8_t v) { b.at(at) = v; }
void w16(std::vector<uint8_t>& b, size_t at, uint16_t v) { for (int i = 0; i < 2; ++i) b.at(at + i) = uint8_t(v >> (8 * i)); }
void w32(std::vector<uint8_t>& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b.at(at + i) = uint8_t(v >> (8 * i)); }
uint32_t r32(ConstByteView b, size_t at) { uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= uint32_t{b[at + i]} << (8 * i); return v; }
uint64_t r64(ConstByteView b, size_t at) { return r32(b, at) | uint64_t{r32(b, at + 4)} << 32; }

constexpr uint32_t kPcat = 0x9800;      // PC-AT image length
constexpr uint32_t kTable = 0x40;       // in the section
constexpr uint32_t kDesc = 0x100;
constexpr uint32_t kImem = 0x600;
constexpr uint32_t kDmem = 0x300;
constexpr uint32_t kIfTable = 0x20;     // DMEM offsets
constexpr uint32_t kMapper = 0x60;
constexpr uint32_t kCmdIn = 0x100;
constexpr uint32_t kPkc = 0x160;

struct Built {
  std::vector<uint8_t> section;
  uint32_t image = 0;
};

// A section with the application table at kTable (entries 0x04 then 0x85), the descriptor at kDesc, the image after it.
Built build(int version, uint16_t sig_versions = 0x0016, uint8_t sig_count = 3) {
  Built built;
  const uint32_t desc_size = version == 2 ? 0x3c : 0x2c + sig_count * 384u;
  built.image = kDesc + desc_size;
  auto& s = built.section;
  s.assign(built.image + kImem + kDmem + 0x40, 0xee);
  // Application table: version 2, header 4, entry 6, 2 entries.
  w8(s, kTable, 2); w8(s, kTable + 1, 4); w8(s, kTable + 2, 6); w8(s, kTable + 3, 2);
  w8(s, kTable + 4, 0x04); w8(s, kTable + 5, 0); w32(s, kTable + 6, kPcat + 0x80);
  w8(s, kTable + 10, 0x85); w8(s, kTable + 11, 0); w32(s, kTable + 12, kPcat + kDesc);
  const uint32_t d = kDesc;
  w32(s, d, 1u | (uint32_t(version) << 8) | (desc_size << 16));
  w32(s, d + 4, kImem + kDmem);
  if (version == 2) {
    w32(s, d + 0x10, kIfTable);
    w32(s, d + 0x14, 0x0);
    w32(s, d + 0x18, kImem);
    w32(s, d + 0x20, 0x400);
    w32(s, d + 0x24, 0x200);
    w32(s, d + 0x28, kImem);
    w32(s, d + 0x2c, 0x0);
    w32(s, d + 0x30, kDmem);
  } else {
    w32(s, d + 0x08, kPkc);
    w32(s, d + 0x0c, kIfTable);
    w32(s, d + 0x10, 0x0);
    w32(s, d + 0x14, kImem);
    w32(s, d + 0x1c, 0x0);
    w32(s, d + 0x20, kDmem - 0x10);   // not a multiple of 256: the load pads
    w16(s, d + 0x24, 0x400);
    w8(s, d + 0x26, 2);
    w8(s, d + 0x27, sig_count);
    w16(s, d + 0x28, sig_versions);
    for (uint32_t i = 0; i < sig_count; ++i) {
      for (uint32_t b = 0; b < 384; ++b) w8(s, d + 0x2c + i * 384 + b, uint8_t(0x10 * (i + 1) + (b & 0xf)));
    }
  }
  for (uint32_t i = 0; i < kImem; ++i) w8(s, built.image + i, uint8_t(i * 7));
  const uint32_t dm = built.image + kImem;
  for (uint32_t i = 0; i < kDmem; ++i) w8(s, dm + i, 0);
  // Interface table: version 1, header 4, entry 8, two entries (id 1, then DMEMMAPPER).
  w8(s, dm + kIfTable, 1); w8(s, dm + kIfTable + 1, 4); w8(s, dm + kIfTable + 2, 8); w8(s, dm + kIfTable + 3, 2);
  w32(s, dm + kIfTable + 4, 1); w32(s, dm + kIfTable + 8, 0x200);
  w32(s, dm + kIfTable + 12, 4); w32(s, dm + kIfTable + 16, kMapper);
  w32(s, dm + kMapper, 0x50414d44);   // signature
  w16(s, dm + kMapper + 4, 3);
  w16(s, dm + kMapper + 6, 0x40);
  w32(s, dm + kMapper + 8, kCmdIn);
  w32(s, dm + kMapper + 0xc, 0x40);
  return built;
}

ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void test_find_v2() {
  Built b = build(2);
  NvGspFwsecDescriptor d;
  CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &d) == F::Ok);
  CHECK_EQ(d.version, 2);
  CHECK_EQ(d.descriptor_offset, kDesc);
  CHECK_EQ(d.descriptor_size, 0x3c);
  CHECK_EQ(d.image_offset, b.image);
  CHECK_EQ(d.image_bytes, kImem + kDmem);
  CHECK_EQ(d.imem_sec_base, 0x400);
  CHECK_EQ(d.imem_sec_size, 0x200);
  CHECK_EQ(d.dmem_offset, kImem);
  CHECK_EQ(d.interface_offset, kIfTable);
  CHECK_EQ(d.stored_size, kImem + kDmem);
}

void test_find_v3() {
  Built b = build(3);
  NvGspFwsecDescriptor d;
  CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &d) == F::Ok);
  CHECK_EQ(d.version, 3);
  CHECK_EQ(d.pkc_data_offset, kPkc);
  CHECK_EQ(d.engine_id_mask, 0x400);
  CHECK_EQ(d.ucode_id, 2);
  CHECK_EQ(d.signature_count, 3);
  CHECK_EQ(d.signature_versions, 0x16);
  CHECK_EQ(d.signatures_offset, kDesc + 0x2c);
  CHECK_EQ(d.dmem_offset, kImem);
  CHECK_EQ(d.dmem_load_size, kDmem - 0x10);
}

void test_signature_index() {
  uint32_t index = 99;
  // versions 0b10110: bits 1, 2, 4.
  CHECK(!nv_gsp_fwsec_signature_index(0x16, 3, 0, &index));         // f = 0, bit 0 clear
  CHECK(nv_gsp_fwsec_signature_index(0x16, 3, 1, &index));          // f = 1
  CHECK_EQ(index, 0);
  CHECK(nv_gsp_fwsec_signature_index(0x16, 3, 2, &index));          // f = 2
  CHECK_EQ(index, 1);
  CHECK(nv_gsp_fwsec_signature_index(0x16, 3, 3, &index));          // f = 2 (highest bit 1)
  CHECK_EQ(index, 1);
  CHECK(!nv_gsp_fwsec_signature_index(0x16, 3, 4, &index));         // f = 3
  CHECK(nv_gsp_fwsec_signature_index(0x16, 3, 0xf, &index));        // f = 4
  CHECK_EQ(index, 2);
  CHECK(!nv_gsp_fwsec_signature_index(0x16, 2, 0xf, &index));       // index 2 not below count 2
  CHECK(!nv_gsp_fwsec_signature_index(0xffff, 16, 0x8000, &index)); // f = 16: past the bitmap
  CHECK(!nv_gsp_fwsec_signature_index(0xffff, 16, 0x80000000, &index));
  CHECK(nv_gsp_fwsec_signature_index(0x1, 1, 0, &index));
  CHECK_EQ(index, 0);
}

void check_read_vbios(ConstByteView cmd) {
  CHECK_EQ(r32(cmd, 0x00), 1);
  CHECK_EQ(r32(cmd, 0x04), 24);
  CHECK_EQ(r64(cmd, 0x08), 0);
  CHECK_EQ(r32(cmd, 0x10), 0);
  CHECK_EQ(r32(cmd, 0x14), 2);
}

void test_prepare_v2_frts(allocators::IAllocator& allocator) {
  Built b = build(2);
  NvGspFwsecDescriptor d;
  CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &d) == F::Ok);
  NvGspFwsecImage image(allocator);
  CHECK(image.prepare(view(b.section), d, kFwsecCommandFrts, 0x2ff00000ull * 16, 0x100000, 0) == F::Ok);
  CHECK_EQ(image.image().size(), kImem + kDmem);
  CHECK_EQ(image.imem().size(), kImem);
  CHECK_EQ(image.dmem().size(), kDmem);
  CHECK(memcmp(image.imem().data(), b.section.data() + b.image, kImem) == 0);
  const ConstByteView dmem = image.dmem();
  CHECK_EQ(r32(dmem, kMapper + 0x2c), 0x15);
  const ConstByteView cmd = dmem.subview(kCmdIn, 0x2c);
  check_read_vbios(cmd);
  CHECK_EQ(r32(cmd, 0x18), 1);
  CHECK_EQ(r32(cmd, 0x1c), 20);
  CHECK_EQ(r32(cmd, 0x20), 0x2ff00000ull * 16 >> 12);
  CHECK_EQ(r32(cmd, 0x24), 0x100);
  CHECK_EQ(r32(cmd, 0x28), 2);
  CHECK_EQ(image.command_offset(), kCmdIn);
  // Everything else in DMEM unchanged.
  std::vector<uint8_t> expected(b.section.begin() + b.image + kImem, b.section.begin() + b.image + kImem + kDmem);
  w32(expected, kMapper + 0x2c, 0x15);
  CHECK(memcmp(dmem.data(), expected.data(), kCmdIn) == 0);
  CHECK(memcmp(dmem.data() + kCmdIn + 0x2c, expected.data() + kCmdIn + 0x2c, kDmem - kCmdIn - 0x2c) == 0);
  // The ROM copy is not touched.
  CHECK_EQ(r32(view(b.section), b.image + kImem + kMapper + 0x2c), 0);
}

void test_prepare_v3_sb(allocators::IAllocator& allocator) {
  Built b = build(3);
  NvGspFwsecDescriptor d;
  CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &d) == F::Ok);
  NvGspFwsecImage image(allocator);
  // Fuse 0b11: f = 2, the second signature.
  b.section[b.image + kImem + kCmdIn + 0x18] = 0x77;   // past the SB command: must stay
  CHECK(image.prepare(view(b.section), d, kFwsecCommandSb, 0, 0, 3) == F::Ok);
  CHECK_EQ(image.signature_index(), 1);
  CHECK_EQ(image.dmem().size(), 0x300);                // ALIGN(0x2f0, 256)
  CHECK_EQ(image.image().size(), kImem + 0x300);
  const ConstByteView dmem = image.dmem();
  CHECK(memcmp(dmem.data() + kPkc, b.section.data() + kDesc + 0x2c + 384, 384) == 0);
  CHECK_EQ(r32(dmem, kMapper + 0x2c), 0x19);
  check_read_vbios(dmem.subview(kCmdIn, 0x18));
  CHECK_EQ(dmem[kCmdIn + 0x18], 0x77);
  for (uint32_t i = kDmem - 0x10; i < 0x300; ++i) CHECK_EQ(dmem[i], 0);   // padding
  // No signature for this fuse.
  CHECK(image.prepare(view(b.section), d, kFwsecCommandSb, 0, 0, 4) == F::NoSignature);
  CHECK(image.image().empty());
  // A bad command and a misaligned FRTS region.
  CHECK(image.prepare(view(b.section), d, 0x16, 0, 0, 3) == F::BadDescriptor);
  CHECK(image.prepare(view(b.section), d, kFwsecCommandFrts, 0x1800, 0x1000, 3) == F::BadDescriptor);
  CHECK(image.prepare(view(b.section), d, kFwsecCommandFrts, 0x1000, 0x1000, 3) == F::Ok);
  // The PKC offset past DMEM.
  NvGspFwsecDescriptor bad = d;
  bad.pkc_data_offset = kDmem - 0x10 - 383;
  CHECK(image.prepare(view(b.section), bad, kFwsecCommandSb, 0, 0, 3) == F::BadDescriptor);
}

void test_malformed(allocators::IAllocator& allocator) {
  NvGspFwsecDescriptor d;
  {
    Built b = build(2);
    CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat - 1, &d) == F::NoTable);
    CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + uint32_t(b.section.size()) - 3, &d) == F::NoTable);
    w8(b.section, kTable + 2, 255);   // entries past the section
    w8(b.section, kTable + 3, 255);
    CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &d) == F::NoTable);
  }
  {
    Built b = build(2);
    w8(b.section, kTable + 10, 0x45);   // only debug-signed
    CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &d) == F::NoEntry);
  }
  auto with = [&](int version, auto&& edit, F expected) {
    Built b = build(version);
    edit(b);
    NvGspFwsecDescriptor out;
    CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &out) == expected);
  };
  with(2, [](Built& b) { w32(b.section, kTable + 12, kPcat - 4); }, F::BadDescriptor);
  with(2, [](Built& b) { w32(b.section, kTable + 12, kPcat + uint32_t(b.section.size())); }, F::BadDescriptor);
  with(2, [](Built& b) { b.section[kDesc] &= ~1; }, F::BadDescriptor);
  with(2, [](Built& b) { b.section[kDesc] |= 4; }, F::Encrypted);
  with(2, [](Built& b) { b.section[kDesc + 1] = 4; }, F::BadDescriptor);
  with(2, [](Built& b) { b.section[kDesc + 1] = 1; }, F::BadDescriptor);
  with(2, [](Built& b) { w16(b.section, kDesc + 2, 0x38); }, F::BadDescriptor);       // smaller than v2's fields
  with(2, [](Built& b) { w32(b.section, kDesc + 0x24, kImem + 1); }, F::BadDescriptor);
  with(2, [](Built& b) { w32(b.section, kDesc + 0x18, 0xfffff000); }, F::BadDescriptor);
  with(2, [](Built& b) { w32(b.section, kDesc + 0x28, kImem + 0x10); }, F::BadDescriptor);  // DMEM past the image
  with(3, [](Built& b) { b.section[kDesc + 0x26] = 0; }, F::BadDescriptor);
  with(3, [](Built& b) { b.section[kDesc + 0x26] = 17; }, F::BadDescriptor);
  with(3, [](Built& b) { b.section[kDesc + 0x27] = 4; }, F::BadDescriptor);             // signatures past the descriptor
  with(3, [](Built& b) { w32(b.section, kDesc + 0x20, 0xfffffff0); }, F::BadDescriptor);

  auto prepared = [&](int version, auto&& edit, F expected) {
    Built b = build(version);
    NvGspFwsecDescriptor out;
    CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &out) == F::Ok);
    edit(b, b.image + kImem);
    NvGspFwsecImage image(allocator);
    CHECK(image.prepare(view(b.section), out, kFwsecCommandFrts, 0x100000, 0x100000, 2) == expected);
    if (expected != F::Ok) CHECK(image.image().empty());
  };
  prepared(2, [](Built& b, uint32_t dm) { b.section[dm + kIfTable] = 2; }, F::BadInterface);
  prepared(2, [](Built& b, uint32_t dm) { b.section[dm + kIfTable + 2] = 4; }, F::BadInterface);
  prepared(2, [](Built& b, uint32_t dm) { b.section[dm + kIfTable + 3] = 200; }, F::BadInterface);
  prepared(2, [](Built& b, uint32_t dm) { w32(b.section, dm + kIfTable + 12, 5); }, F::NoDmemMapper);
  prepared(2, [](Built& b, uint32_t dm) { w32(b.section, dm + kIfTable + 16, kDmem - 0x10); }, F::BadMapper);
  prepared(2, [](Built& b, uint32_t dm) { w16(b.section, dm + kMapper + 4, 2); }, F::BadMapper);
  prepared(2, [](Built& b, uint32_t dm) { w32(b.section, dm + kMapper + 0xc, 0x2b); }, F::BadMapper);   // FRTS needs 0x2c
  prepared(2, [](Built& b, uint32_t dm) { w32(b.section, dm + kMapper + 8, kDmem - 0x20); }, F::BadMapper);
  prepared(3, [](Built& b, uint32_t dm) { w32(b.section, dm + kMapper + 8, kDmem - 0x10 - 0x2c); }, F::Ok);   // exactly fits
  // The interface table at the very end of DMEM.
  {
    Built b = build(2);
    NvGspFwsecDescriptor out;
    CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &out) == F::Ok);
    out.interface_offset = kDmem - 2;
    NvGspFwsecImage image(allocator);
    CHECK(image.prepare(view(b.section), out, kFwsecCommandSb, 0, 0, 0) == F::BadInterface);
    // A descriptor pointing outside the section it is used with.
    CHECK(image.prepare(ConstByteView(b.section.data(), 0x200), out, kFwsecCommandSb, 0, 0, 0) == F::BadDescriptor);
  }
  for (uint32_t s = 0; s <= static_cast<uint32_t>(F::OutOfMemory); ++s) CHECK(strcmp(nv_gsp_fwsec_status_name(static_cast<F>(s)), "unknown") != 0);
}

// Every truncation and every single-bit flip of the descriptor, the table and the DMEM structures: a consistent status and, on success, an
// image whose bytes all came from inside the section. ASan catches any read outside it.
void test_fuzz(allocators::IAllocator& allocator) {
  for (int version = 2; version <= 3; ++version) {
    const Built b = build(version, 0x16, 3);
    const size_t image_end = b.image + kImem + (version == 2 ? kDmem : kDmem - 0x10);
    for (size_t length = 0; length < image_end; length += (length < kDesc + 0x60 || length + 64 > image_end ? 1 : 61)) {
      std::vector<uint8_t> cut(b.section.begin(), b.section.begin() + static_cast<long>(length));
      NvGspFwsecDescriptor d;
      const F status = nv_gsp_fwsec_find(view(cut), kPcat, kPcat + kTable, &d);
      CHECK(status != F::Ok);
    }
    // Flip bits in the table, the descriptor's fixed fields, and the DMEM's interface table and mapper.
    std::vector<size_t> bytes;
    for (size_t i = kTable; i < kTable + 16; ++i) bytes.push_back(i);
    for (size_t i = kDesc; i < kDesc + (version == 2 ? 0x3c : 0x2c); ++i) bytes.push_back(i);
    for (size_t i = 0; i < 0x14; ++i) bytes.push_back(b.image + kImem + kIfTable + i);
    for (size_t i = 0; i < 0x30; ++i) bytes.push_back(b.image + kImem + kMapper + i);
    uint32_t ok = 0, rejected = 0;
    for (size_t at : bytes) {
      for (int bit = 0; bit < 8; ++bit) {
        std::vector<uint8_t> flipped = b.section;
        flipped[at] ^= uint8_t(1u << bit);
        NvGspFwsecDescriptor d;
        F status = nv_gsp_fwsec_find(view(flipped), kPcat, kPcat + kTable, &d);
        if (status == F::Ok) {
          CHECK(uint64_t{d.image_offset} + d.image_bytes <= flipped.size());
          NvGspFwsecImage image(allocator);
          status = image.prepare(view(flipped), d, kFwsecCommandFrts, 0x200000, 0x100000, 7);
          if (status == F::Ok) CHECK(image.dmem().size() >= d.dmem_load_size);
        }
        (status == F::Ok ? ok : rejected) += 1;
      }
    }
    CHECK(ok > 0 && rejected > 0);
  }
}

// Out of memory at the image copy.
void test_out_of_memory() {
  Built b = build(3);
  NvGspFwsecDescriptor d;
  CHECK(nv_gsp_fwsec_find(view(b.section), kPcat, kPcat + kTable, &d) == F::Ok);
  drivertest::DmaArena arena;
  NvGspFwsecImage image(arena);
  arena.fail_after(0);
  CHECK(image.prepare(view(b.section), d, kFwsecCommandSb, 0, 0, 3) == F::OutOfMemory);
  CHECK(image.image().empty());
  arena.clear_failures();
  CHECK(image.prepare(view(b.section), d, kFwsecCommandSb, 0, 0, 3) == F::Ok);
}

}  // namespace

int main() {
  drivertest::DmaArena arena;
  allocators::IAllocator& allocator = arena;
  test_find_v2();
  test_find_v3();
  test_signature_index();
  test_prepare_v2_frts(allocator);
  test_prepare_v3_sb(allocator);
  test_malformed(allocator);
  test_fuzz(allocator);
  test_out_of_memory();
  if (g_failed) {
    printf("NvGspFwsecTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvGspFwsecTest: all passed\n");
  return 0;
}
