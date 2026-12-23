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

// The binary layout and upload rules of GcnShaderIsa.md 10.2 and the statistics of 10.3: loop alignment and s_inst_prefetch, s_code_end
// markers, constant data reached through s_getpc_b64 (the patched offset is followed by hand), relocations, the prefetch padding,
// INST_PREF_SIZE, the statistics header (round trip, every truncation, every bit flip) and the LLVM config-register decoding.
#include <initializer_list>

#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaBinary.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;
using amdisatest::TestAllocator;

namespace {

void test_loop_alignment() {
  TestAllocator alloc;
  {
    const IsaTarget t = level(GfxLevel::Gfx10_3);
    AmdIsaAssembler a(alloc, t);
    for (uint32_t i = 0; i < 3; ++i) a.sopp(Sopp::s_nop, 0);
    // 30 dwords: two lines aligned, three where it would start (dword 4): prefetch mode 2, then padding to dword 16.
    const LoopAlignment l = emit_loop_alignment(a, 30);
    CHECK(l.prefetch && a.size() == 16);
    CHECK((a.words()[3] & 0xFFFF) == 2);
    DecodedInstruction d;
    CHECK(decode_instruction(t, a.words().subview(3), &d) == DecodeStatus::Ok && d.index == static_cast<uint16_t>(Sopp::s_inst_prefetch));
    for (uint32_t i = 4; i < 16; ++i) CHECK(a.words()[i] == 0xBF800000u);
    emit_loop_exit(a, l);
    CHECK(a.size() == 17 && (a.words()[16] & 0xFFFF) == 3);
    // 20 dwords from dword 17 (position 1): two lines either way: prefetch, no padding.
    const LoopAlignment m = emit_loop_alignment(a, 20);
    CHECK(m.prefetch && a.size() == 18);
    // 40 dwords: three lines aligned: mode 1.
    const LoopAlignment n = emit_loop_alignment(a, 40);
    CHECK(n.prefetch && (a.words()[18] & 0xFFFF) == 1);
    // 70 dwords: five lines: no prefetch hint.
    const uint32_t before = a.size();
    const LoopAlignment o = emit_loop_alignment(a, 70);
    CHECK(!o.prefetch && a.size() >= before);
    CHECK(a.finish() == EncodeStatus::Ok);
  }
  // GFX10 (may hang) and GFX9: padding only.
  for (const GfxLevel lv : {GfxLevel::Gfx10, GfxLevel::Gfx9, GfxLevel::Gfx12}) {
    AmdIsaAssembler a(alloc, level(lv));
    for (uint32_t i = 0; i < 3; ++i) a.sopp(Sopp::s_nop, 0);
    const LoopAlignment l = emit_loop_alignment(a, 30);
    CHECK(!l.prefetch && a.size() == 16 && a.finish() == EncodeStatus::Ok);
    emit_loop_exit(a, l);
    CHECK(a.size() == 16);
  }
  CHECK(alloc.live == 0);
}

void test_code_end_and_data() {
  TestAllocator alloc;
  {
    AmdIsaAssembler a(alloc, level(GfxLevel::Gfx9));
    emit_code_end(a);
    CHECK(a.finish() == EncodeStatus::NotOnTarget);
    AmdIsaAssembler b(alloc, level(GfxLevel::Gfx10));
    emit_code_end(b);
    CHECK(b.finish() == EncodeStatus::Ok && b.size() == 5);
    for (const uint32_t w : b.words()) CHECK(w == 0xBF9F0000u);
  }
  const IsaTarget t = level(GfxLevel::Gfx10);
  {
    AmdIsaAssembler a(alloc, t);
    List<PcFixup> fixups(alloc);
    List<Relocation> relocs(alloc);
    emit_data_address(a, 4, 8, fixups);                         // dwords 0 (getpc), 1-2 (add + literal), 3 (addc)
    emit_relocated_constant(a, 6, RelocKind::ScratchLo, relocs);  // dwords 4-5
    emit_relocated_constant(a, 7, RelocKind::ConstDataHi, relocs);
    a.sopp(Sopp::s_endpgm);                                     // dword 8
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 9);
    CHECK(fixups.count() == 1 && fixups[0].pc_dword == 1 && fixups[0].literal_dword == 2);
    CHECK(relocs.count() == 2 && relocs[0].dword == 5 && relocs[1].dword == 7);
    const uint32_t data[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};
    ShaderBinary bin(alloc);
    CHECK(build_binary(t, a.words(), fixups.view(), ArrayView<const uint32_t>(data, 4), relocs.view(), true, bin) == BinaryStatus::Ok);
    CHECK(bin.words.count() == 9 + 5 + 4);
    CHECK(bin.code_bytes == 56 && bin.data_offset == 56);
    // s_getpc_b64 returns the address of dword 1 (byte 4); adding the literal must give byte 56 + 8 of the binary.
    CHECK(4 + bin.words[2] == 56 + 8);
    CHECK(bin.words[9] == 0xBF9F0000u && bin.words[14] == 0x11111111u);
    CHECK(bin.upload_bytes == upload_size(t, 72) && bin.upload_bytes == 320);
    CHECK(validate_code(t, bin.words.view().first(14)).status == DecodeStatus::Ok);
    // Relocations at upload.
    uint32_t mapped[18];
    for (uint32_t i = 0; i < 18; ++i) mapped[i] = bin.words[i];
    RelocValues v;
    v.scratch_address = 0x0000'1234'5678'9A00ull;
    CHECK(apply_relocations(bin, 0x0000'00AB'0000'0100ull, v, ArrayView<uint32_t>(mapped, 18)));
    CHECK(mapped[5] == 0x56789A00u && mapped[7] == 0xABu);
    CHECK(!apply_relocations(bin, 0x0000'00AB'0000'0180ull, v, ArrayView<uint32_t>(mapped, 18)));   // not 256-byte aligned
    CHECK(!apply_relocations(bin, 0x100, v, ArrayView<uint32_t>(mapped, 17)));
    // Without markers the data follows the code directly.
    ShaderBinary plain(alloc);
    CHECK(build_binary(t, a.words(), fixups.view(), ArrayView<const uint32_t>(data, 4), relocs.view(), false, plain) == BinaryStatus::Ok);
    CHECK(plain.data_offset == 36 && 4 + plain.words[2] == 36 + 8);
    // Refusals.
    PcFixup bad = fixups[0];
    bad.data_offset = 16;
    CHECK(build_binary(t, a.words(), ArrayView<const PcFixup>(&bad, 1), ArrayView<const uint32_t>(data, 4), relocs.view(), true, bin) ==
          BinaryStatus::BadFixup);
    CHECK(bin.words.count() == 0);
    bad = fixups[0];
    bad.literal_dword = 9;
    CHECK(build_binary(t, a.words(), ArrayView<const PcFixup>(&bad, 1), ArrayView<const uint32_t>(data, 4), relocs.view(), true, bin) ==
          BinaryStatus::BadFixup);
    const Relocation far{9, RelocKind::ScratchHi};
    CHECK(build_binary(t, a.words(), fixups.view(), ArrayView<const uint32_t>(data, 4), ArrayView<const Relocation>(&far, 1), true, bin) ==
          BinaryStatus::BadFixup);
    CHECK(build_binary(level(GfxLevel::Gfx9), a.words(), fixups.view(), ArrayView<const uint32_t>(data, 4), relocs.view(), true, bin) !=
          BinaryStatus::Ok);
    const uint32_t garbage[1] = {0xFFFFFFFFu};
    CHECK(build_binary(t, ArrayView<const uint32_t>(garbage, 1), ArrayView<const PcFixup>(), ArrayView<const uint32_t>(), ArrayView<const Relocation>(),
                       false, bin) == BinaryStatus::BadCode);
    CHECK(build_binary(t, ArrayView<const uint32_t>(), ArrayView<const PcFixup>(), ArrayView<const uint32_t>(), ArrayView<const Relocation>(),
                       false, bin) == BinaryStatus::BadCode);
    // Allocation failure at every index.
    for (int64_t n = 0;; ++n) {
      TestAllocator fail;
      fail.fail_after = n;
      ShaderBinary b(fail);
      const BinaryStatus st = build_binary(t, a.words(), fixups.view(), ArrayView<const uint32_t>(data, 4), relocs.view(), true, b);
      if (st == BinaryStatus::Ok) break;
      CHECK(st == BinaryStatus::OutOfMemory && b.words.count() == 0);
      if (n > 8) {
        CHECK(false);
        break;
      }
    }
  }
  // The data address sequence assembles on every level that has s_getpc_b64.
  for (const GfxLevel lv : amdisatest::kAllLevels) {
    AmdIsaAssembler a(alloc, level(lv));
    List<PcFixup> fixups(alloc);
    emit_data_address(a, 2, 0, fixups);
    CHECK(a.finish() == EncodeStatus::Ok && a.size() == 4 && fixups.count() == 1);
    CHECK(validate_code(level(lv), a.words()).status == DecodeStatus::Ok);
    AmdIsaAssembler b(alloc, level(lv));
    emit_data_address(b, 3, 0, fixups);
    CHECK(b.finish() == EncodeStatus::BadOperand);
  }
  CHECK(alloc.live == 0);
}

void test_upload_rules() {
  CHECK(upload_size(level(GfxLevel::Gfx9), 100) == 128);
  CHECK(upload_size(level(GfxLevel::Gfx9), 128) == 128);
  CHECK(upload_size(level(GfxLevel::Gfx10), 100) == 320);   // 100 + 3 * 64 = 292 -> 320
  CHECK(upload_size(level(GfxLevel::Gfx11), 100) == 512);   // 100 + 3 * 128 = 484 -> 512
  CHECK(!inst_pref_size(level(GfxLevel::Gfx10_3), 100).has_value());
  CHECK(inst_pref_size(level(GfxLevel::Gfx11), 129).value() == 2);
  CHECK(inst_pref_size(level(GfxLevel::Gfx11_5), 100000).value() == 63);
  CHECK(inst_pref_size(level(GfxLevel::Gfx12), 100000).value() == 128);
  CHECK(inst_pref_size(level(GfxLevel::Gfx12), 128 * 100).value() == 100);
  CHECK(scratch_bytes_rounded(level(GfxLevel::Gfx10_3), 1) == 1024);
  CHECK(scratch_bytes_rounded(level(GfxLevel::Gfx11), 1) == 256);
  CHECK(scratch_bytes_rounded(level(GfxLevel::Gfx11), 0) == 0);
  CHECK(scratch_bytes_rounded(level(GfxLevel::Gfx8), 2048) == 2048);
  CHECK(scratch_bytes_rounded(level(GfxLevel::Gfx8), UINT32_MAX) % 1024 == 0);
}

ShaderStats sample_stats() {
  ShaderStats s;
  s.level = GfxLevel::Gfx10_3;
  s.wave32 = true;
  s.float_mode = 0xC0;
  s.num_sgprs = 64;
  s.num_vgprs = 48;
  s.num_shared_vgprs = 8;
  s.scratch_bytes_per_wave = 2048;
  s.lds_bytes = 4096;
  s.rsrc1 = 0x002C0045;
  s.rsrc2 = 0x0000008C;
  s.rsrc3 = 0x00000002;
  s.code_bytes = 400;
  s.upload_bytes = 640;
  return s;
}

void test_stats() {
  uint8_t bytes[kStatsBytes];
  const ShaderStats s = sample_stats();
  CHECK(write_stats(s, ArrayView<uint8_t>(bytes, kStatsBytes)));
  CHECK(!write_stats(s, ArrayView<uint8_t>(bytes, kStatsBytes - 1)));
  CHECK(bytes[0] == 'A' && bytes[1] == 'I' && bytes[2] == 'S' && bytes[3] == 'A');
  ShaderStats p;
  CHECK(parse_stats(ArrayView<const uint8_t>(bytes, kStatsBytes), &p));
  CHECK(p.level == s.level && p.wave32 && p.float_mode == 0xC0 && p.num_sgprs == 64 && p.num_vgprs == 48 && p.num_shared_vgprs == 8);
  CHECK(p.scratch_bytes_per_wave == 2048 && p.lds_bytes == 4096 && p.rsrc1 == s.rsrc1 && p.rsrc2 == s.rsrc2 && p.rsrc3 == s.rsrc3);
  CHECK(p.code_bytes == 400 && p.upload_bytes == 640);
  // Every truncation is refused.
  for (uint32_t n = 0; n < kStatsBytes; ++n) CHECK(!parse_stats(ArrayView<const uint8_t>(bytes, n), &p));
  // Every single-bit flip either is refused or gives a header that passes the same checks again (never a read out of bounds).
  uint32_t refused = 0;
  for (uint32_t bit = 0; bit < kStatsBytes * 8; ++bit) {
    uint8_t flipped[kStatsBytes];
    for (uint32_t i = 0; i < kStatsBytes; ++i) flipped[i] = bytes[i];
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    ShaderStats q;
    if (!parse_stats(ArrayView<const uint8_t>(flipped, kStatsBytes), &q)) {
      ++refused;
      continue;
    }
    uint8_t again[kStatsBytes];
    CHECK(write_stats(q, ArrayView<uint8_t>(again, kStatsBytes)));
    for (uint32_t i = 0; i < kStatsBytes; ++i) CHECK(again[i] == flipped[i]);
    CHECK(bit >= 64);   // magic, version, size: always refused
  }
  CHECK(refused >= 64);
  // Specific refusals.
  const auto refuses = [&](ShaderStats bad) {
    uint8_t b[kStatsBytes];
    ShaderStats q;
    return write_stats(bad, ArrayView<uint8_t>(b, kStatsBytes)) && !parse_stats(ArrayView<const uint8_t>(b, kStatsBytes), &q);
  };
  ShaderStats bad = s;
  bad.level = GfxLevel::Gfx9;   // wave32 on GFX9
  CHECK(refuses(bad));
  bad = s;
  bad.cdna = Cdna::Gfx90a;      // CDNA with a GFX10.3 level
  CHECK(refuses(bad));
  bad = s;
  bad.num_vgprs = 300;
  CHECK(refuses(bad));
  bad = s;
  bad.scratch_bytes_per_wave = 1000;
  CHECK(refuses(bad));
  bad = s;
  bad.code_bytes = 1000;
  CHECK(refuses(bad));
  bad = s;
  bad.num_sgprs = 200;
  CHECK(refuses(bad));
  ShaderStats cdna = s;
  cdna.level = GfxLevel::Gfx9;
  cdna.cdna = Cdna::Gfx90a;
  cdna.wave32 = false;
  cdna.num_vgprs = 512;
  cdna.num_sgprs = 100;
  CHECK(write_stats(cdna, ArrayView<uint8_t>(bytes, kStatsBytes)) && parse_stats(ArrayView<const uint8_t>(bytes, kStatsBytes), &p));
}

void test_config_registers() {
  ConfigRegisters c;
  // RSRC1_PS: VGPRS 3, SGPRS 2, FLOAT_MODE 0xC0; RSRC2_PS with SCRATCH_EN; SPI_TMPRING_SIZE WAVESIZE 2; an unknown register.
  const uint32_t pairs[] = {0xB028, 3u | 2u << 6 | 0xC0u << 12, 0xB02C, 1, 0x286E8, 2u << 12 | 7, 0xB000, 5};
  CHECK(decode_config_registers(level(GfxLevel::Gfx9), false, ArrayView<const uint32_t>(pairs, 8), &c));
  CHECK(c.num_vgprs == 16 && c.num_sgprs == 24 && c.float_mode == 0xC0 && c.scratch_enabled && c.scratch_bytes_per_wave == 2048);
  CHECK(c.unknown == 1);
  // GFX10 wave32: the VGPR unit doubles; GFX11 scratch granule 256 and a 15-bit WAVESIZE.
  CHECK(decode_config_registers(level(GfxLevel::Gfx10), true, ArrayView<const uint32_t>(pairs, 8), &c) && c.num_vgprs == 32);
  const uint32_t tmpring[] = {0xB860, 0x7FFFu << 12};
  CHECK(decode_config_registers(level(GfxLevel::Gfx11), false, ArrayView<const uint32_t>(tmpring, 2), &c));
  CHECK(c.scratch_bytes_per_wave == 0x7FFFu * 256);
  CHECK(decode_config_registers(level(GfxLevel::Gfx10_3), false, ArrayView<const uint32_t>(tmpring, 2), &c));
  CHECK(c.scratch_bytes_per_wave == 0x1FFFu * 1024);
  // Compute: RSRC1 and the LDS size of RSRC2 (512-byte units on GFX7+).
  const uint32_t compute[] = {0xB848, 0x3F, 0xB84C, 4u << 15};
  CHECK(decode_config_registers(level(GfxLevel::Gfx9), false, ArrayView<const uint32_t>(compute, 4), &c));
  CHECK(c.num_vgprs == 256 && c.lds_bytes == 2048 && !c.scratch_enabled);
  // Refusals: an odd count, wave32 on GFX9.
  CHECK(!decode_config_registers(level(GfxLevel::Gfx9), false, ArrayView<const uint32_t>(pairs, 7), &c));
  CHECK(!decode_config_registers(level(GfxLevel::Gfx9), true, ArrayView<const uint32_t>(pairs, 8), &c));
}

}  // namespace

int main() {
  test_loop_alignment();
  test_code_end_and_data();
  test_upload_rules();
  test_stats();
  test_config_registers();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaBinaryTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaBinaryTest: all passed\n");
  return 0;
}
