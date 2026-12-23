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

// Address spaces and descriptors (GcnShaderIsa.md section 9, 5.9.1, 5.9.3, 5.9.7, 6.5): the FLAT apertures and SH_MEM_BASES /
// SH_MEM_CONFIG per level and owner, the GFX12.5/GFX13 private address conversion, the MUBUF scratch descriptor and the GFX12.5 / GFX13
// buffer descriptors. Expected values come from the document's tables and worked examples (SH_MEM_BASES 0x2000_1000 on GFX12.1).
#include <initializer_list>
#include "FakeAmdIsaHost.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaApertures.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDescriptors.hpp"

using namespace hardware::amd_isa;
using amdisatest::level;

namespace {

void test_va_bits() {
  CHECK(gpu_va_bits(level(GfxLevel::Gfx6)) == Optional<uint32_t>(40u) && gpu_va_bits(level(GfxLevel::Gfx8)) == Optional<uint32_t>(40u));
  CHECK(gpu_va_bits(level(GfxLevel::Gfx9)) == Optional<uint32_t>(48u) && gpu_va_bits(level(GfxLevel::Gfx12)) == Optional<uint32_t>(48u));
  CHECK(gpu_va_bits(level(GfxLevel::Gfx12_5)) == Optional<uint32_t>(57u) && !gpu_va_bits(level(GfxLevel::Gfx13)));
}

void test_apertures() {
  CHECK(!flat_apertures(level(GfxLevel::Gfx6), ApertureOwner::Amdgpu) && !flat_apertures(level(GfxLevel::Gfx13), ApertureOwner::Amdkfd));
  for (const GfxLevel l : {GfxLevel::Gfx7, GfxLevel::Gfx8}) {
    for (const ApertureOwner o : {ApertureOwner::Amdgpu, ApertureOwner::Amdkfd}) {
      const Optional<FlatApertures> a = flat_apertures(level(l), o);
      CHECK(a && a->shared_base == 0x2000'0000'0000'0000ull && a->private_base == 0x2000'0001'0000'0000ull &&
            a->shared_size == kApertureSize && a->private_size == kApertureSize);
      CHECK(sh_mem_bases(level(l), *a) == Optional<uint32_t>(0x2000'2000u));
    }
    CHECK(sh_mem_bases_register(level(l)) == Optional<GcRegister>(GcRegister{0x230A, 0}));
    CHECK(sh_mem_config_register(level(l)) == Optional<GcRegister>(GcRegister{0x230D, 0}));
    CHECK(!sh_mem_config(level(l), ApertureOwner::Amdgpu, false));
  }
  for (const GfxLevel l : {GfxLevel::Gfx9, GfxLevel::Gfx10, GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx11_7,
                           GfxLevel::Gfx12}) {
    const Optional<FlatApertures> g = flat_apertures(level(l), ApertureOwner::Amdgpu);
    CHECK(g && g->private_base == 0x1000'0000'0000'0000ull && g->shared_base == 0x2000'0000'0000'0000ull);
    CHECK(sh_mem_bases(level(l), *g) == Optional<uint32_t>(0x2000'1000u));
    const Optional<FlatApertures> k = flat_apertures(level(l), ApertureOwner::Amdkfd);
    CHECK(k && k->shared_base == 1ull << 48 && k->private_base == 2ull << 48 && k->private_size == kApertureSize);
    CHECK(sh_mem_bases(level(l), *k) == Optional<uint32_t>(0x0001'0002u));
  }
  CHECK(flat_apertures(cdna_target(Cdna::Gfx942), ApertureOwner::Amdkfd).has_value());
  // GFX12.1: the 2^57-byte private aperture and the 6-bit PRIVATE_BASE; the worked example of section 9 reads 0x2000_1000.
  for (const ApertureOwner o : {ApertureOwner::Amdgpu, ApertureOwner::Amdkfd}) {
    const Optional<FlatApertures> a = flat_apertures(level(GfxLevel::Gfx12_5), o);
    CHECK(a && a->private_base == 0x1000'0000'0000'0000ull && a->private_size == 1ull << 57 && a->shared_size == kApertureSize);
    CHECK(sh_mem_bases(level(GfxLevel::Gfx12_5), *a) == Optional<uint32_t>(0x2000'1000u));
  }
  // Bases with bits below the field are refused.
  FlatApertures bad{0x2000'0000'0001'0000ull, kApertureSize, 0x1000'0000'0000'0000ull, kApertureSize};
  CHECK(!sh_mem_bases(level(GfxLevel::Gfx10), bad));
  bad = FlatApertures{0x2000'0000'0000'0000ull, kApertureSize, 0x1001'0000'0000'0000ull, kApertureSize};
  CHECK(sh_mem_bases(level(GfxLevel::Gfx10), bad) == Optional<uint32_t>(0x2000'1001u));
  CHECK(!sh_mem_bases(level(GfxLevel::Gfx12_5), bad));          // 0x1001... is not 2^58 aligned
  bad = FlatApertures{0x2000'0000'0000'0000ull, kApertureSize, 0x2000'0002'0000'0000ull, kApertureSize};
  CHECK(!sh_mem_bases(level(GfxLevel::Gfx8), bad));             // GFX7/8: private must sit 4 GiB above shared
  CHECK(!sh_mem_bases(level(GfxLevel::Gfx6), bad) && !sh_mem_bases(level(GfxLevel::Gfx13), bad));

  CHECK(sh_mem_bases_kfd_init(level(GfxLevel::Gfx8)) == Optional<uint32_t>(0x6000'6000u));
  CHECK(sh_mem_bases_kfd_init(level(GfxLevel::Gfx9)) == Optional<uint32_t>(0x6000'6000u));
  CHECK(sh_mem_bases_kfd_init(level(GfxLevel::Gfx10_3)) == Optional<uint32_t>(0x6000'6000u));
  CHECK(!sh_mem_bases_kfd_init(level(GfxLevel::Gfx7)) && !sh_mem_bases_kfd_init(level(GfxLevel::Gfx11)));
}

void test_flat_segments() {
  const FlatApertures k = *flat_apertures(level(GfxLevel::Gfx9), ApertureOwner::Amdkfd);
  CHECK(classify_flat_address(k, 1ull << 48) == FlatSegment::Shared);
  CHECK(classify_flat_address(k, (1ull << 48) + 0xFFFF'FFFFull) == FlatSegment::Shared);
  CHECK(classify_flat_address(k, (1ull << 48) + 0x1'0000'0000ull) == FlatSegment::Global);
  CHECK(classify_flat_address(k, (2ull << 48) + 16) == FlatSegment::Private);
  CHECK(classify_flat_address(k, (1ull << 48) - 1) == FlatSegment::Global);
  CHECK(classify_flat_address(k, 0x7FFF'0000'0000ull) == FlatSegment::Global);
  const FlatApertures g = *flat_apertures(level(GfxLevel::Gfx12_5), ApertureOwner::Amdgpu);
  CHECK(classify_flat_address(g, 0x11FF'FFFF'FFFF'FFFFull) == FlatSegment::Private);
  CHECK(classify_flat_address(g, 0x1200'0000'0000'0000ull) == FlatSegment::Global);
  CHECK(classify_flat_address(g, 0x2000'0000'FFFF'FFFFull) == FlatSegment::Shared);
}

void test_sh_mem_config() {
  CHECK(sh_mem_config(level(GfxLevel::Gfx9), ApertureOwner::Amdgpu, false) == Optional<uint32_t>(0x18u));
  CHECK(sh_mem_config(level(GfxLevel::Gfx9), ApertureOwner::Amdkfd, true) == Optional<uint32_t>(0x1018u));
  CHECK(sh_mem_config(cdna_target(Cdna::Gfx90a), ApertureOwner::Amdkfd, true) == Optional<uint32_t>(0x1018u));
  for (const GfxLevel l : {GfxLevel::Gfx10, GfxLevel::Gfx10_3, GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx12}) {
    CHECK(sh_mem_config(level(l), ApertureOwner::Amdgpu, true) == Optional<uint32_t>(0xC00Cu));   // Navi1x's 0x0000C00C
    CHECK(sh_mem_config(level(l), ApertureOwner::Amdkfd, false) == Optional<uint32_t>(0xC00Cu));
  }
  CHECK(sh_mem_config(level(GfxLevel::Gfx12_5), ApertureOwner::Amdgpu, false) == Optional<uint32_t>(0x0008'C004u));
  CHECK(sh_mem_config(level(GfxLevel::Gfx12_5), ApertureOwner::Amdkfd, false) == Optional<uint32_t>(0x0008'C104u));
  CHECK(!sh_mem_config(level(GfxLevel::Gfx11_7), ApertureOwner::Amdgpu, false) && !sh_mem_config(level(GfxLevel::Gfx13), ApertureOwner::Amdgpu, false));

  CHECK(sh_mem_bases_register(level(GfxLevel::Gfx9)) == Optional<GcRegister>(GcRegister{0x030A, 0}));
  CHECK(sh_mem_config_register(level(GfxLevel::Gfx9)) == Optional<GcRegister>(GcRegister{0x030D, 0}));
  CHECK(sh_mem_bases_register(level(GfxLevel::Gfx10_3)) == Optional<GcRegister>(GcRegister{0x10AA, 0}));
  CHECK(sh_mem_config_register(level(GfxLevel::Gfx10)) == Optional<GcRegister>(GcRegister{0x10AD, 0}));
  for (const GfxLevel l : {GfxLevel::Gfx11, GfxLevel::Gfx11_5, GfxLevel::Gfx12, GfxLevel::Gfx12_5}) {
    CHECK(sh_mem_bases_register(level(l)) == Optional<GcRegister>(GcRegister{0x09E3, 1}));
    CHECK(sh_mem_config_register(level(l)) == Optional<GcRegister>(GcRegister{0x09E4, 1}));
  }
  CHECK(!sh_mem_bases_register(level(GfxLevel::Gfx6)) && !sh_mem_config_register(level(GfxLevel::Gfx11_7)) &&
        !sh_mem_bases_register(level(GfxLevel::Gfx13)));
}

void test_private_addresses() {
  const uint64_t base = 0x0000'7F00'1234'0000ull;
  // Wave32: lane at [56:52].
  CHECK(private_to_generic(level(GfxLevel::Gfx12_5), base, 0, true, 0x40) == Optional<uint64_t>(base + 0x40));
  CHECK(private_to_generic(level(GfxLevel::Gfx12_5), base, 31, true, 0x40) == Optional<uint64_t>((31ull << 52) + base + 0x40));
  CHECK(!private_to_generic(level(GfxLevel::Gfx12_5), base, 32, true, 0));
  CHECK(!private_to_generic(level(GfxLevel::Gfx12_5), base, 0, false, 0));   // GFX12.5 is wave32 only
  // GFX13 wave64: lane at [56:51].
  CHECK(private_to_generic(level(GfxLevel::Gfx13), base, 63, false, 8) == Optional<uint64_t>((63ull << 51) + base + 8));
  CHECK(!private_to_generic(level(GfxLevel::Gfx13), base, 64, false, 0));
  CHECK(!private_to_generic(level(GfxLevel::Gfx12), base, 0, true, 0) && !private_to_generic(level(GfxLevel::Gfx11), base, 0, true, 0));
  // A sum that leaves 57 bits is refused.
  CHECK(!private_to_generic(level(GfxLevel::Gfx12_5), (1ull << 52) - 16, 31, true, 16));
  CHECK(private_to_generic(level(GfxLevel::Gfx12_5), (1ull << 52) - 16, 31, true, 15).has_value());
  CHECK(!private_to_generic(level(GfxLevel::Gfx12_5), 1ull << 57, 0, true, 0));
  // Back to the private offset: the low word minus the base's low word, whatever the lane.
  for (const uint32_t lane : {0u, 7u, 31u}) {
    const Optional<uint64_t> g = private_to_generic(level(GfxLevel::Gfx12_5), base, lane, true, 0x1230);
    CHECK(g && generic_to_private(level(GfxLevel::Gfx12_5), base, *g) == Optional<uint32_t>(0x1230u));
  }
  CHECK(!generic_to_private(level(GfxLevel::Gfx12), base, base));
}

void test_scratch_descriptor() {
  const uint64_t base = 0x0000'8765'4321'0000ull;
  BufferDescriptor d;
  // GFX8: swizzle bit 31, ELEMENT_SIZE 1, INDEX_STRIDE 3, ADD_TID.
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx8), base, false, &d) == DescriptorStatus::Ok);
  CHECK(d.words[0] == 0x4321'0000u && d.words[1] == 0x8000'8765u && d.words[2] == 0xFFFF'FFFFu && d.words[3] == 0x00E8'0000u && d.dword_count == 4);
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx6), base, false, &d) == DescriptorStatus::Ok && d.words[3] == 0x00E8'0000u);
  // GFX9: no ELEMENT_SIZE.
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx9), base, false, &d) == DescriptorStatus::Ok && d.words[3] == 0x00E0'0000u &&
        d.words[1] == 0x8000'8765u);
  // GFX10/10.3: RESOURCE_LEVEL and OOB_SELECT raw; wave32 index stride 32.
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx10), base, false, &d) == DescriptorStatus::Ok && d.words[3] == 0x31E0'0000u);
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx10_3), base, true, &d) == DescriptorStatus::Ok && d.words[3] == 0x31C0'0000u);
  // GFX11/12: two-bit SWIZZLE_ENABLE = 1, no RESOURCE_LEVEL.
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx11), base, true, &d) == DescriptorStatus::Ok && d.words[1] == 0x4000'8765u &&
        d.words[3] == 0x30C0'0000u);
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx12), base, false, &d) == DescriptorStatus::Ok && d.words[3] == 0x30E0'0000u);
  // Failures.
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx9), base, true, &d) == DescriptorStatus::NotAllowed);
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx10), 1ull << 48, false, &d) == DescriptorStatus::OutOfRange);
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx12_5), base, true, &d) == DescriptorStatus::NotOnLevel);
  CHECK(scratch_buffer_descriptor(level(GfxLevel::Gfx13), base, true, &d) == DescriptorStatus::NotOnLevel);
  CHECK(descriptor_status_name(DescriptorStatus::NotAllowed)[0] != '?');
}

void test_gfx125_descriptor() {
  const IsaTarget t = level(GfxLevel::Gfx12_5);
  Gfx125BufferArgs a;
  a.base = 0x01AB'CDEF'0123'4567ull;   // 57 bits
  a.num_records = 0x1F'FFFF'FFFF'FFull; // 45 bits, all set
  a.stride_field = 0xBEEF;
  a.flags = 0xA;
  BufferDescriptor d;
  CHECK(gfx125_buffer_descriptor(t, a, &d) == DescriptorStatus::Ok && d.dword_count == 4);
  CHECK(d.words[0] == 0x0123'4567u && d.words[1] == (0xFE00'0000u | 0x01AB'CDEFu));   // NumRecords [6:0] at 63:57 over base 56:32
  CHECK(d.words[2] == 0xFFFF'FFFFu && d.words[3] == (0x3Fu | 0xBEEFu << 12 | 0xAu << 28));
  CHECK(buffer_num_records_45(t, d) == Optional<uint64_t>(a.num_records));
  // A NumRecords with distinct parts lands in the right places.
  a.num_records = (0x15ull << 39) | (0x8765'4321ull << 7) | 0x5Bu;
  a.base = 0;
  a.stride_field = 0;
  a.flags = 0;
  CHECK(gfx125_buffer_descriptor(t, a, &d) == DescriptorStatus::Ok);
  CHECK(d.words[1] == 0x5Bu << 25 && d.words[2] == 0x8765'4321u && d.words[3] == 0x15u);
  CHECK(buffer_num_records_45(t, d) == Optional<uint64_t>(a.num_records));
  a.num_records = 1ull << 45;
  CHECK(gfx125_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.num_records = 0;
  a.base = 1ull << 57;
  CHECK(gfx125_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.base = 0;
  a.flags = 16;
  CHECK(gfx125_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.flags = 0;
  CHECK(gfx125_buffer_descriptor(level(GfxLevel::Gfx12), a, &d) == DescriptorStatus::NotOnLevel);
  CHECK(gfx125_buffer_descriptor(level(GfxLevel::Gfx13), a, &d) == DescriptorStatus::NotOnLevel);
  CHECK(!buffer_num_records_45(level(GfxLevel::Gfx12), d));
}

void test_gfx13_descriptor() {
  const IsaTarget t = level(GfxLevel::Gfx13);
  Gfx13BufferArgs a;
  a.base = 0x8765'4321'0000ull;
  a.num_records = (0x2Aull << 39) | (0x1234'5678ull << 7) | 0x11u;
  a.write_compress_enable = true;
  a.compression_access_mode = 2;
  a.stride = 0x3FFF;
  a.stride_scale = 1;
  a.oob_select = true;
  BufferDescriptor d;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::Ok && d.dword_count == 4 && d.words[4] == 0);
  CHECK(d.words[0] == 0x4321'0000u && d.words[1] == (0x8765u | 0x11u << 25) && d.words[2] == 0x1234'5678u);
  CHECK(d.words[3] == (0x2Au | 1u << 6 | 2u << 8 | 0x3FFFu << 12 | 1u << 26 | 1u << 29));
  CHECK(buffer_num_records_45(t, d) == Optional<uint64_t>(a.num_records));
  // A formatted access: the format dword with the identity swizzle (X Y Z W = 4 5 6 7) and FORMAT 0x4D.
  a.formatted = true;
  a.format = 0x4D;
  a.swizzle_enable = true;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::Ok && d.dword_count == 5);
  CHECK(d.words[4] == (0xFACu | 0x4Du << 12) && (d.words[3] & (1u << 28)) != 0 && (d.words[3] >> 30) == 0);
  // Every field at its limit, and one past it.
  a.format = 0x80;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.format = 0;
  a.dst_sel[2] = 8;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.dst_sel[2] = 6;
  a.stride = 0x4000;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.stride = 0;
  a.stride_scale = 4;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.stride_scale = 0;
  a.compression_access_mode = 4;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.compression_access_mode = 0;
  a.base = 1ull << 48;                  // bits [56:48] are not named on GFX13
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.base = 0;
  a.num_records = 1ull << 45;
  CHECK(gfx13_buffer_descriptor(t, a, &d) == DescriptorStatus::OutOfRange);
  a.num_records = 0;
  CHECK(gfx13_buffer_descriptor(level(GfxLevel::Gfx12_5), a, &d) == DescriptorStatus::NotOnLevel);
}

}  // namespace

int main() {
  test_va_bits();
  test_apertures();
  test_flat_segments();
  test_sh_mem_config();
  test_private_addresses();
  test_scratch_descriptor();
  test_gfx125_descriptor();
  test_gfx13_descriptor();
  if (amdisatest::g_failed != 0) {
    printf("AmdIsaAddressTest: %d failed\n", amdisatest::g_failed);
    return 1;
  }
  printf("AmdIsaAddressTest: all passed\n");
  return 0;
}
