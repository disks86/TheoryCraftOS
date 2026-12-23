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

// Host test of the GFX8 firmware handling (docs/Hardware/AMD/VolcanicIslandsPolaris.md 7.4.5, 8.1 to 8.3, 8.5): file names, the rlc
// v2.0, sdma v1.x and mc v1.0 parsers with truncation and bit-flip cases, the SMU 7 table of contents and the RLC save/restore lists
// (processing, limits, and the upload against tests/FakeAmdPolarisGpu.hpp).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdPolarisGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisFirmware.hpp"

using namespace hardware::amd_polaris;
using hardware::amd_fw::HeaderError;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

bool name_is(const hardware::amd_fw::FirmwareName& name, const char* text) {
  return name.size() == strlen(text) && memcmp(name.data(), text, name.size()) == 0;
}

Variants variants_of(uint16_t device, uint8_t revision, uint32_t external) {
  Identity id;
  if (!identify(kAmdVendorId, device, revision, 0, 0, &id)) return Variants{};
  return variants(id, external);
}

void test_names() {
  FirmwareCandidates c;
  const Variants none;
  CHECK(firmware_candidates(chip_info(Chip::Polaris10), none, Image::Pfp, 0, &c));
  CHECK_EQ(c.count, 2);
  CHECK(name_is(c.names[0], "amdgpu/polaris10_pfp_2.bin"));
  CHECK(name_is(c.names[1], "amdgpu/polaris10_pfp.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Polaris12), none, Image::Mec2, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris12_mec2_2.bin"));
  // RLC and SDMA have no `_2` form.
  CHECK(firmware_candidates(chip_info(Chip::Polaris11), none, Image::Rlc, 0, &c));
  CHECK_EQ(c.count, 1);
  CHECK(name_is(c.names[0], "amdgpu/polaris11_rlc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Tonga), none, Image::Sdma1, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/tonga_sdma1.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Tonga), none, Image::Ce, 0, &c));
  CHECK_EQ(c.count, 1);
  CHECK(name_is(c.names[0], "amdgpu/tonga_ce.bin"));
  // VegaM: no `_2` names, no MC.
  CHECK(firmware_candidates(chip_info(Chip::VegaM), none, Image::Me, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/vegam_me.bin"));
  CHECK(!firmware_candidates(chip_info(Chip::VegaM), none, Image::Mc, 0, &c));
  CHECK(!firmware_candidates(chip_info(Chip::Fiji), none, Image::Mc, 0, &c));
  CHECK(!firmware_candidates(chip_info(Chip::Carrizo), none, Image::Mc, 0, &c));
  // Stoney and Topaz: no MEC2; Stoney: no SDMA1.
  CHECK(!firmware_candidates(chip_info(Chip::Stoney), none, Image::Mec2, 0, &c));
  CHECK(!firmware_candidates(chip_info(Chip::Topaz), none, Image::Mec2, 0, &c));
  CHECK(!firmware_candidates(chip_info(Chip::Stoney), none, Image::Sdma1, 0, &c));
  CHECK(firmware_candidates(chip_info(Chip::Stoney), none, Image::Sdma0, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/stoney_sdma.bin"));
  CHECK(image_optional(Image::Mec2) && !image_optional(Image::Mec));
  // MC selection.
  CHECK(firmware_candidates(chip_info(Chip::Tonga), none, Image::Mc, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/tonga_mc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Topaz), none, Image::Mc, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/topaz_mc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Polaris10), variants_of(0x67DF, 0xE1, 0x50), Image::Mc, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris10_k_mc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Polaris10), variants_of(0x67DF, 0xC7, 0x50), Image::Mc, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris10_mc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Polaris11), variants_of(0x67EF, 0xE2, 0x5A), Image::Mc, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris11_k_mc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Polaris11), variants_of(0x67FF, 0xCF, 0x5A), Image::Mc, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris11_k_mc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Polaris11), variants_of(0x67E0, 0x00, 0x5A), Image::Mc, 0, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris11_mc.bin"));
  const Variants p23 = variants_of(0x6987, 0xC0, 0x64);
  CHECK(!needs_mc_io_debug_probe(chip_info(Chip::Polaris12), p23));
  CHECK(firmware_candidates(chip_info(Chip::Polaris12), p23, Image::Mc, kPolaris12Mc32Signature, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris12_k_mc.bin"));
  const Variants plain12 = variants_of(0x699F, 0xC7, 0x64);
  CHECK(needs_mc_io_debug_probe(chip_info(Chip::Polaris12), plain12));
  CHECK(firmware_candidates(chip_info(Chip::Polaris12), plain12, Image::Mc, kPolaris12Mc32Signature, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris12_32_mc.bin"));
  CHECK(firmware_candidates(chip_info(Chip::Polaris12), plain12, Image::Mc, 0x05B4DC41, &c));
  CHECK(name_is(c.names[0], "amdgpu/polaris12_mc.bin"));
  CHECK(!needs_mc_io_debug_probe(chip_info(Chip::Polaris10), plain12));
}

// --- container builders

void put32(std::vector<uint8_t>& out, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) out[at + i] = static_cast<uint8_t>(value >> (8 * i));
}
void put16(std::vector<uint8_t>& out, uint64_t at, uint16_t value) {
  out[at] = static_cast<uint8_t>(value);
  out[at + 1] = static_cast<uint8_t>(value >> 8);
}
// The common header; `header_bytes` is where the payload starts.
void common(std::vector<uint8_t>& f, uint16_t major, uint16_t minor, uint32_t header_bytes, uint32_t payload_bytes) {
  f.assign(header_bytes + payload_bytes, 0);
  put32(f, 0, static_cast<uint32_t>(f.size()));
  put32(f, 4, header_bytes);
  put16(f, 8, major);
  put16(f, 10, minor);
  put16(f, 12, 8);
  put32(f, 16, 0x12345);
  put32(f, 20, payload_bytes);
  put32(f, 24, header_bytes);
}

// An rlc v2.0 file: header (104 bytes), format array (16 words), restore array (8 words), payload (64 bytes) with a jump table.
std::vector<uint8_t> rlc_file() {
  std::vector<uint8_t> f;
  const uint32_t header = kRlcV2HeaderBytes, arrays = 24 * 4, payload = 64;
  common(f, 2, 0, header + arrays, payload);
  const uint32_t fields[18] = {/*feature*/ 7, /*jt_offset*/ 2, /*jt_size*/ 4, 0, 0, 0, /*restore size*/ 0x10, /*format start*/ 0x20, 0,
                               /*starting offsets*/ 0x60, /*format bytes*/ 16 * 4, /*format offset*/ header, /*list bytes*/ 8 * 4,
                               /*list offset*/ header + 64, 0, header, 0, header};
  for (uint32_t i = 0; i < 18; ++i) put32(f, 32 + i * 4, fields[i]);
  for (uint32_t i = 0; i < 14; ++i) put32(f, header + i * 4, 0x100 + i);   // direct list
  put32(f, header + 14 * 4, 0xFFFFFFFF);                                       // one empty block
  put32(f, header + 15 * 4, 0xFFFFFFFF);                                       // and another
  for (uint32_t i = 0; i < 8; ++i) put32(f, header + 64 + i * 4, 0x200 + i);
  return f;
}

void test_rlc_v2() {
  std::vector<uint8_t> f = rlc_file();
  RlcV2 rlc;
  CHECK(parse_rlc_v2(ConstByteView(f.data(), f.size()), &rlc) == HeaderError::None);
  CHECK_EQ(rlc.feature_version, 7);
  CHECK_EQ(rlc.reg_list_format_start, 0x20);
  CHECK_EQ(rlc.starting_offsets_start, 0x60);
  CHECK_EQ(word_count(rlc.format), 16);
  CHECK_EQ(word_count(rlc.restore), 8);
  CHECK_EQ(word_at(rlc.restore, 7), 0x207);
  CHECK_EQ(word_at(rlc.restore, 8), 0);   // past the end
  CHECK_EQ(rlc.jump_table.size(), 16);
  CHECK_EQ(rlc.header.ucode_version, 0x12345);
  // Truncation at every length: never None, never a read outside.
  for (uint64_t length = 0; length < f.size(); ++length) {
    std::vector<uint8_t> cut(f.begin(), f.begin() + static_cast<long>(length));
    if (length >= 4) put32(cut, 0, static_cast<uint32_t>(length));   // a consistent size field: the checks behind it are tried too
    RlcV2 out;
    CHECK(parse_rlc_v2(ConstByteView(cut.data(), cut.size()), &out) != HeaderError::None);
  }
  // Bit flips in the header: any result, but a None result keeps every view inside the file.
  for (uint64_t bit = 0; bit < uint64_t{kRlcV2HeaderBytes} * 8; ++bit) {
    std::vector<uint8_t> flipped = f;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    RlcV2 out;
    const ConstByteView file(flipped.data(), flipped.size());
    if (parse_rlc_v2(file, &out) == HeaderError::None) {
      const ConstByteView views[] = {out.format, out.restore, out.format_separate, out.restore_separate, out.payload, out.jump_table};
      for (const ConstByteView& v : views) {
        CHECK(v.empty() || (v.data() >= file.data() && v.data() + v.size() <= file.data() + file.size()));
        CHECK((v.size() & 3) == 0 || &v == &views[4]);
      }
    }
  }
  // Specific failures.
  std::vector<uint8_t> bad = f;
  put16(bad, 8, 1);
  CHECK(parse_rlc_v2(ConstByteView(bad.data(), bad.size()), &rlc) == HeaderError::BadVersion);
  bad = f;
  put32(bad, 32 + 10 * 4, 16 * 4 + 2);   // format size not whole dwords
  CHECK(parse_rlc_v2(ConstByteView(bad.data(), bad.size()), &rlc) == HeaderError::BadOffset);
  bad = f;
  put32(bad, 32 + 13 * 4, 0xFFFFFFF0);   // restore list offset far outside
  CHECK(parse_rlc_v2(ConstByteView(bad.data(), bad.size()), &rlc) == HeaderError::BadOffset);
  bad = f;
  put32(bad, 32 + 2 * 4, 0x40000000);    // jump table size overflowing
  CHECK(parse_rlc_v2(ConstByteView(bad.data(), bad.size()), &rlc) == HeaderError::BadOffset);
  bad = f;
  put32(bad, 0, static_cast<uint32_t>(f.size() + 4));
  CHECK(parse_rlc_v2(ConstByteView(bad.data(), bad.size()), &rlc) == HeaderError::SizeMismatch);
}

void test_sdma_mc() {
  std::vector<uint8_t> f;
  common(f, 1, 1, 52, 32);
  put32(f, 32, 31);
  put32(f, 36, 5);
  put32(f, 40, 1);
  put32(f, 44, 2);
  put32(f, 48, 20);
  SdmaV1 sdma;
  CHECK(parse_sdma_v1(ConstByteView(f.data(), f.size()), &sdma) == HeaderError::None);
  CHECK_EQ(sdma.feature_version, 31);
  CHECK_EQ(sdma.change_version, 5);
  CHECK_EQ(sdma.digest_size, 20);
  CHECK_EQ(sdma.jump_table.size(), 8);
  CHECK(sdma.jump_table.data() == sdma.payload.data() + 4);
  for (uint64_t length = 0; length < 52; ++length) {
    std::vector<uint8_t> cut(f.begin(), f.begin() + static_cast<long>(length));
    if (length >= 4) put32(cut, 0, static_cast<uint32_t>(length));
    CHECK(parse_sdma_v1(ConstByteView(cut.data(), cut.size()), &sdma) != HeaderError::None);
  }
  std::vector<uint8_t> v10;
  common(v10, 1, 0, 48, 16);
  put32(v10, 40, 0);
  put32(v10, 44, 0);
  CHECK(parse_sdma_v1(ConstByteView(v10.data(), v10.size()), &sdma) == HeaderError::None);
  CHECK_EQ(sdma.digest_size, 0);
  CHECK(sdma.jump_table.empty());
  put16(v10, 10, 2);
  CHECK(parse_sdma_v1(ConstByteView(v10.data(), v10.size()), &sdma) == HeaderError::BadVersion);
  for (uint64_t bit = 0; bit < 52 * 8; ++bit) {
    std::vector<uint8_t> flipped = f;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const ConstByteView file(flipped.data(), flipped.size());
    SdmaV1 out;
    if (parse_sdma_v1(file, &out) == HeaderError::None && !out.jump_table.empty()) {
      CHECK(out.jump_table.data() >= out.payload.data() && out.jump_table.data() + out.jump_table.size() <= out.payload.data() + out.payload.size());
    }
  }
  // mc v1.0: two I/O debug pairs before a 16-byte program.
  std::vector<uint8_t> mc;
  common(mc, 1, 0, 40 + 16, 16);
  put32(mc, 32, 16);
  put32(mc, 36, 40);
  put32(mc, 40, 0x9F);
  put32(mc, 44, 0x11);
  put32(mc, 48, 0xA0);
  put32(mc, 52, 0x22);
  McV1 parsed;
  CHECK(parse_mc_v1(ConstByteView(mc.data(), mc.size()), &parsed) == HeaderError::None);
  CHECK_EQ(parsed.io_debug_pairs, 2);
  uint32_t index = 0, data = 0;
  CHECK(parsed.pair(1, &index, &data));
  CHECK_EQ(index, 0xA0);
  CHECK_EQ(data, 0x22);
  CHECK(!parsed.pair(2, &index, &data));
  CHECK_EQ(word_count(parsed.payload), 4);
  std::vector<uint8_t> bad = mc;
  put32(bad, 32, 12);   // not whole pairs
  CHECK(parse_mc_v1(ConstByteView(bad.data(), bad.size()), &parsed) == HeaderError::BadOffset);
  bad = mc;
  put32(bad, 36, 0xFFFFFFFC);
  CHECK(parse_mc_v1(ConstByteView(bad.data(), bad.size()), &parsed) == HeaderError::BadOffset);
  bad = mc;
  put32(bad, 20, 15);   // program not whole dwords
  CHECK(parse_mc_v1(ConstByteView(bad.data(), bad.size()), &parsed) == HeaderError::BadOffset);
  for (uint64_t length = 0; length < 40; ++length) {
    std::vector<uint8_t> cut(mc.begin(), mc.begin() + static_cast<long>(length));
    if (length >= 4) put32(cut, 0, static_cast<uint32_t>(length));
    CHECK(parse_mc_v1(ConstByteView(cut.data(), cut.size()), &parsed) != HeaderError::None);
  }
  for (uint64_t bit = 0; bit < 40 * 8; ++bit) {
    std::vector<uint8_t> flipped = mc;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    McV1 out;
    if (parse_mc_v1(ConstByteView(flipped.data(), flipped.size()), &out) == HeaderError::None) {
      for (uint32_t i = 0; i < out.io_debug_pairs; ++i) CHECK(out.pair(i, &index, &data));
    }
  }
  // Feature gates.
  CHECK(chained_ib_under_sriov(46, 46) && !chained_ib_under_sriov(45, 46) && !chained_ib_under_sriov(46, 45));
  CHECK(load_context_reg_supported(41) && !load_context_reg_supported(40));
  CHECK(pfp_query_path(49) && !pfp_query_path(48));
}

void test_toc() {
  const TocOrder order = toc_order(false);
  CHECK_EQ(order.count, 9);
  CHECK(order.ids[0] == UcodeId::RlcG && order.ids[1] == UcodeId::CpCe && order.ids[6] == UcodeId::CpMecJt2 && order.ids[8] == UcodeId::Sdma1);
  CHECK_EQ(toc_order(true).count, 10);
  CHECK(toc_order(true).ids[9] == UcodeId::MecStorage);
  CHECK_EQ(load_ucode_mask(Chip::Polaris10), 0x47E);
  CHECK_EQ(load_ucode_mask(Chip::Topaz), 0x47E | 0x180);
  CHECK(!sends_smu_dram_address(Chip::Topaz, false));
  CHECK(!sends_smu_dram_address(Chip::Tonga, true));
  CHECK(sends_smu_dram_address(Chip::Fiji, false));
  const TocImage images[] = {{UcodeId::RlcG, 0x12345678, 0x0000001234567000ull, 0x4000},
                             {UcodeId::CpCe, 0xABCD, 0x1000, 0x2000},
                             {UcodeId::CpMec, 1, 0x2000, 0x40}};
  uint8_t out[kTocBytes] = {};
  uint32_t written = 0;
  CHECK(build_smu7_toc(images, false, ByteView(out, sizeof(out)), &written));
  CHECK_EQ(written, 8 + 3 * 28);
  const ConstByteView view(out, sizeof(out));
  CHECK_EQ(word_at(view, 0), 1);
  CHECK_EQ(word_at(view, 1), 3);
  // Entry 0: id 10, version 0x5678, address high 0x12, low 0x34567000, metadata 0, size 0x4000, flags 1.
  CHECK_EQ(word_at(view, 2), 10u | (0x5678u << 16));
  CHECK_EQ(word_at(view, 3), 0x12);
  CHECK_EQ(word_at(view, 4), 0x34567000);
  CHECK_EQ(word_at(view, 5), 0);
  CHECK_EQ(word_at(view, 6), 0);
  CHECK_EQ(word_at(view, 7), 0x4000);
  CHECK_EQ(word_at(view, 8), 1);
  CHECK_EQ(word_at(view, 9), 3u | (0xABCDu << 16));   // CE entry
  CHECK_EQ(word_at(view, 15), 0);              // CE: flags 0
  CHECK_EQ(word_at(view, 22), 1);              // MEC: flags 1
  CHECK(build_smu7_toc(images, true, ByteView(out, sizeof(out)), &written));
  CHECK_EQ(word_at(view, 7), 0x4000 - 20);
  // Failures: too many entries, short output, an SR-IOV image smaller than its digest.
  std::vector<TocImage> many(13, TocImage{UcodeId::CpMe, 0, 0, 64});
  CHECK(!build_smu7_toc(ArrayView<const TocImage>(many.data(), many.size()), false, ByteView(out, sizeof(out)), &written));
  CHECK(!build_smu7_toc(images, false, ByteView(out, 8 + 2 * 28 + 27), &written));
  const TocImage tiny[] = {{UcodeId::CpPfp, 0, 0, 16}};
  CHECK(!build_smu7_toc(tiny, true, ByteView(out, sizeof(out)), &written));
  CHECK(build_smu7_toc(tiny, false, ByteView(out, sizeof(out)), &written));
  CHECK_EQ(cp_jump_table_buffer_bytes(Chip::Carrizo), 2048 + 65536);
  CHECK_EQ(cp_jump_table_buffer_bytes(Chip::Stoney), 2048 + 65536);
  CHECK_EQ(cp_jump_table_buffer_bytes(Chip::Polaris11), 0);
  CHECK_EQ(cp_jump_table_count(Chip::Carrizo), 5);
  CHECK_EQ(cp_jump_table_count(Chip::Stoney), 4);
}

std::vector<uint8_t> words_to_bytes(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out(words.size() * 4);
  for (uint64_t i = 0; i < words.size(); ++i) put32(out, i * 4, words[i]);
  return out;
}

void test_rlc_lists() {
  // 14 direct words, then two blocks: {a, b, S1} {c, d, S2} END, {e, f, S1} END.
  std::vector<uint32_t> words(14, 0x55);
  const uint32_t s1 = (0x3u << 20) | 0x1234, s2 = (0x7u << 20) | 0x20000;
  for (const uint32_t w : {0xA0u, 0xB0u, s1, 0xC0u, 0xD0u, s2, 0xFFFFFFFFu, 0xE0u, 0xF0u, s1, 0xFFFFFFFFu}) words.push_back(w);
  std::vector<uint8_t> bytes = words_to_bytes(words);
  std::vector<uint32_t> out(words.size());
  RlcListLayout layout;
  CHECK(process_register_list_format(ConstByteView(bytes.data(), bytes.size()), ArrayView<uint32_t>(out.data(), out.size()), &layout) ==
        RlcListError::None);
  CHECK_EQ(layout.block_count, 2);
  CHECK_EQ(layout.block_starts[0], 14);
  CHECK_EQ(layout.block_starts[1], 21);
  CHECK_EQ(layout.selector_count, 2);
  CHECK_EQ(layout.selectors[0], s1);
  CHECK_EQ(layout.selectors[1], s2);
  CHECK_EQ(out[16], 0);
  CHECK_EQ(out[19], 1);
  CHECK_EQ(out[23], 0);
  CHECK_EQ(out[0], 0x55);
  CHECK_EQ(out[15], 0xB0);
  // Upload (steps 2 to 6).
  fakepolaris::FakeAmdPolarisGpu gpu;
  drivertest::FakeDriverTime time;
  AmdPolarisAccess access(gpu, time, chip_info(Chip::Polaris11));
  std::vector<uint8_t> f = rlc_file();
  RlcV2 rlc;
  CHECK(parse_rlc_v2(ConstByteView(f.data(), f.size()), &rlc) == HeaderError::None);
  upload_rlc_lists(access, rlc, ArrayView<const uint32_t>(out.data(), out.size()), layout);
  CHECK(gpu.peek(reg::kRlcSrmCntl) & reg::kRlcSrmCntl_AutoIncrAddr.mask());
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(gpu.aram(i), 0x200 + i);
  for (uint32_t i = 0; i < out.size(); ++i) CHECK_EQ(gpu.scratch(0x20 + i), out[i]);
  CHECK_EQ(gpu.scratch(0x10), 4);   // 8 restore words / 2
  CHECK_EQ(gpu.scratch(0x60), 14);
  CHECK_EQ(gpu.scratch(0x61), 21);
  for (uint32_t i = 2; i < kRlcBlockSlots; ++i) CHECK_EQ(gpu.scratch(0x60 + i), 0);
  CHECK_EQ(gpu.peek(reg::kRlcSrmIndexCntlAddr0), 0x1234);
  CHECK_EQ(gpu.peek(reg::kRlcSrmIndexCntlData0), 3);
  CHECK_EQ(gpu.peek(reg::kRlcSrmIndexCntlAddr0 + 1), 0x20000);
  CHECK_EQ(gpu.peek(reg::kRlcSrmIndexCntlData0 + 1), 7);
  // A zero selector is not programmed.
  RlcListLayout zero;
  zero.selectors[0] = 0;
  zero.selector_count = 1;
  gpu.clear_log();
  upload_rlc_lists(access, rlc, ArrayView<const uint32_t>(out.data(), out.size()), zero);
  CHECK(gpu.writes_to(reg::kRlcSrmIndexCntlAddr0).empty());

  // Failures.
  std::vector<uint32_t> small(out.size() - 1);
  CHECK(process_register_list_format(ConstByteView(bytes.data(), bytes.size()), ArrayView<uint32_t>(small.data(), small.size()), &layout) ==
        RlcListError::BadSize);
  std::vector<uint8_t> short_list = words_to_bytes(std::vector<uint32_t>(13, 0));
  std::vector<uint32_t> short_out(13);
  CHECK(process_register_list_format(ConstByteView(short_list.data(), short_list.size()), ArrayView<uint32_t>(short_out.data(), 13), &layout) ==
        RlcListError::BadSize);
  // Truncation inside the indirect part at every length.
  for (uint64_t n = 15; n < words.size(); ++n) {
    if (words[n - 1] == 0xFFFFFFFF) continue;   // ends right after a terminator: complete
    std::vector<uint8_t> cut = words_to_bytes(std::vector<uint32_t>(words.begin(), words.begin() + static_cast<long>(n)));
    std::vector<uint32_t> cut_out(n);
    CHECK(process_register_list_format(ConstByteView(cut.data(), cut.size()), ArrayView<uint32_t>(cut_out.data(), n), &layout) ==
          RlcListError::Truncated);
  }
  // Exactly the direct list: no blocks.
  std::vector<uint8_t> direct = words_to_bytes(std::vector<uint32_t>(14, 1));
  std::vector<uint32_t> direct_out(14);
  CHECK(process_register_list_format(ConstByteView(direct.data(), direct.size()), ArrayView<uint32_t>(direct_out.data(), 14), &layout) ==
        RlcListError::None);
  CHECK_EQ(layout.block_count, 0);
  // Seven selectors pass, an eighth fails; nine blocks pass, a tenth fails.
  for (const uint32_t selectors : {7u, 8u}) {
    std::vector<uint32_t> list(14, 0);
    for (uint32_t i = 0; i < selectors; ++i) {
      list.push_back(1);
      list.push_back(2);
      list.push_back(0x100 + i);
    }
    list.push_back(0xFFFFFFFF);
    std::vector<uint8_t> b = words_to_bytes(list);
    std::vector<uint32_t> o(list.size());
    const RlcListError e = process_register_list_format(ConstByteView(b.data(), b.size()), ArrayView<uint32_t>(o.data(), o.size()), &layout);
    CHECK(e == (selectors == 7 ? RlcListError::None : RlcListError::TooManySelectors));
  }
  for (const uint32_t blocks : {9u, 10u}) {
    std::vector<uint32_t> list(14, 0);
    for (uint32_t i = 0; i < blocks; ++i) list.push_back(0xFFFFFFFF);
    std::vector<uint8_t> b = words_to_bytes(list);
    std::vector<uint32_t> o(list.size());
    const RlcListError e = process_register_list_format(ConstByteView(b.data(), b.size()), ArrayView<uint32_t>(o.data(), o.size()), &layout);
    CHECK(e == (blocks == 9 ? RlcListError::None : RlcListError::TooManyBlocks));
  }
  // Bit flips over the indirect part: any verdict, layout counts within their tables.
  for (uint64_t bit = 14 * 32; bit < bytes.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = bytes;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    RlcListLayout l;
    if (process_register_list_format(ConstByteView(flipped.data(), flipped.size()), ArrayView<uint32_t>(out.data(), out.size()), &l) ==
        RlcListError::None) {
      CHECK(l.selector_count < kRlcSelectorSlots && l.block_count < kRlcBlockSlots);
    }
  }
  CHECK(strcmp(rlc_list_error_name(RlcListError::TooManyBlocks), "too many indirect blocks") == 0);
}

}  // namespace

int main() {
  test_names();
  test_rlc_v2();
  test_sdma_mc();
  test_toc();
  test_rlc_lists();
  if (g_failed) {
    printf("AmdPolarisFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdPolarisFirmwareTest: all passed\n");
  return 0;
}
