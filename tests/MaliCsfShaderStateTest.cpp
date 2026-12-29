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

// The shader-state descriptors of the Mali CSF GPUs (MaliValhallCsf/MaliCsfShaderState) read back word by word at the positions of
// docs/Hardware/Arm/MaliValhallCsf.Descriptors.md, with the enum values typed from the companion (not from the unit's generated tables): Shader
// Program, Local Storage, Resource tables, Buffer, Attribute (with the POT and NPOT divisors of MaliValhallJm.md 11.4 worked out here), Sampler,
// Texture and Generic Plane, on v10..v14; every refused argument and every arena size below the needed one.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfShaderState.hpp"

using namespace hardware;
using namespace hardware::mali_csf;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Descriptor Type values (companion enum).
constexpr uint32_t kTypeSampler = 1, kTypeTexture = 2, kTypeAttribute = 5, kTypeShader = 8, kTypeBuffer = 9, kTypePlane = 10;

uint32_t word(const std::vector<uint8_t>& m, uint32_t w) {
  const uint32_t at = w * 4;
  return uint32_t{m[at]} | uint32_t{m[at + 1]} << 8 | uint32_t{m[at + 2]} << 16 | uint32_t{m[at + 3]} << 24;
}
uint32_t bits(const std::vector<uint8_t>& m, uint32_t w, uint32_t high, uint32_t low) {
  const uint32_t v = word(m, w), width = high - low + 1;
  return width >= 32 ? v : (v >> low) & ((1u << width) - 1);
}
uint64_t word64(const std::vector<uint8_t>& m, uint32_t w) { return uint64_t{word(m, w)} | uint64_t{word(m, w + 1)} << 32; }
ByteView view(std::vector<uint8_t>& m) { return ByteView(m.data(), m.size()); }

void test_shader_program(uint32_t arch) {
  std::vector<uint8_t> m(32, 0xEE);
  ShaderProgramDesc p;
  p.stage = ShaderStage::Fragment;
  p.binary = 0x0000'0012'3456'7890ull;
  p.register_allocation = 2;
  p.preload_mask = 0x1C80;   // r55, r58, r59, r60
  p.helper_threads = true;
  CHECK(encode_shader_program(arch, p, view(m)) == Status::Ok);
  CHECK(bits(m, 0, 3, 0) == kTypeShader && bits(m, 0, 7, 4) == 2 && bits(m, 0, 8, 8) == 1);   // Fragment, GL coverage
  CHECK(bits(m, 0, 28, 28) == 1 && bits(m, 0, 31, 30) == 2 && bits(m, 1, 15, 0) == 0x1C80 && word64(m, 2) == p.binary);
  CHECK(word(m, 4) == 0 && word(m, 7) == 0);
  // A vertex shader: the warp limit on v10/v11 (bits 9:8, Half 1), gone from v12 (bit 8 is then the fragment coverage bit, left 0).
  p.stage = ShaderStage::Vertex;
  p.helper_threads = false;
  p.warp_limit = WarpLimit::Half;
  CHECK(encode_shader_program(arch, p, view(m)) == Status::Ok);
  CHECK(bits(m, 0, 7, 4) == 3 && bits(m, 0, 9, 8) == (arch < 12 ? 1u : 0u) && bits(m, 0, 28, 28) == 0);
  p.warp_limit = WarpLimit::Full;
  CHECK(encode_shader_program(arch, p, view(m)) == Status::Ok && bits(m, 0, 9, 8) == 0);
  p.stage = ShaderStage::Compute;
  CHECK(encode_shader_program(arch, p, view(m)) == Status::Ok && bits(m, 0, 7, 4) == 1);
  // Refused.
  ShaderProgramDesc bad = p;
  bad.binary = 0;
  CHECK(encode_shader_program(arch, bad, view(m)) == Status::InvalidArgument);
  bad.binary = 0x1008;
  CHECK(encode_shader_program(arch, bad, view(m)) == Status::InvalidArgument);
  bad = p;
  bad.register_allocation = 1;
  CHECK(encode_shader_program(arch, bad, view(m)) == Status::InvalidArgument);
  bad = p;
  bad.preload_mask = 0x10000;
  CHECK(encode_shader_program(arch, bad, view(m)) == Status::InvalidArgument);
  std::vector<uint8_t> small(31);
  CHECK(encode_shader_program(arch, p, view(small)) == Status::InvalidArgument);
  CHECK(encode_shader_program(9, p, view(m)) == Status::Unsupported);
}

void test_local_storage(uint32_t arch) {
  std::vector<uint8_t> m(32, 0xEE);
  CHECK(encode_local_storage(arch, view(m)) == Status::Ok);
  // No TLS (size 0, base 0); WLS instances "no workgroup memory" = log2(0x80000000) = 31.
  CHECK(bits(m, 0, 4, 0) == 0 && bits(m, 1, 4, 0) == 31 && word64(m, 2) == 0 && word64(m, 4) == 0);
  std::vector<uint8_t> small(16);
  CHECK(encode_local_storage(arch, view(small)) == Status::InvalidArgument);
}

void test_resource_table(uint32_t arch) {
  constexpr uint64_t kVa = 0x0000'0040'0000'0000ull;
  std::vector<uint8_t> memory(4096, 0xEE);
  DescriptorArena arena(view(memory), kVa);
  ByteView pad;
  uint64_t pad_va = 0;
  CHECK(arena.allocate(8, 1, &pad, &pad_va));   // the table must still come out 64-byte aligned
  const ResourceEntry entries[5] = {{0, 0}, {kVa + 0x800, 3}, {kVa + 0x900, 8}, {0, 0}, {kVa + 0xA00, 1}};
  uint64_t srt = 0;
  CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(entries, 5), arena, &srt) == Status::Ok);
  const uint64_t table = srt & ~uint64_t{63};
  CHECK((srt & 63) == 8 && table == kVa + 64);   // five entries padded to eight
  std::vector<uint8_t> t(memory.begin() + 64, memory.begin() + 64 + 128);
  for (uint32_t i = 0; i < 8; ++i) {
    const uint32_t w = i * 4;
    const uint64_t address = word64(t, w) & ((uint64_t{1} << 56) - 1);
    const bool contains = bits(t, w + 1, 24, 24) != 0;
    const uint64_t size = word64(t, w + 2);
    const uint64_t want_va = i < 5 ? entries[i].va : 0, want_size = i < 5 ? uint64_t{entries[i].count} * 32 : 0;
    CHECK(address == want_va && size == want_size && contains == (want_size != 0));
  }
  // Refused: nothing, too many, an array without an address, a misaligned array, an address past 56 bits, an address without a count.
  CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(), arena, &srt) == Status::InvalidArgument && srt == 0);
  std::vector<ResourceEntry> many(61);
  CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(many.data(), many.size()), arena, &srt) == Status::InvalidArgument);
  const ResourceEntry no_va[1] = {{0, 2}}, odd[1] = {{kVa + 16, 1}}, high[1] = {{uint64_t{1} << 56, 1}}, no_count[1] = {{kVa, 0}};
  CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(no_va, 1), arena, &srt) == Status::InvalidArgument);
  CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(odd, 1), arena, &srt) == Status::InvalidArgument);
  CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(high, 1), arena, &srt) == Status::InvalidArgument);
  CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(no_count, 1), arena, &srt) == Status::InvalidArgument);
  // Every arena size below the 64 bytes one table of four entries needs.
  for (uint32_t size = 0; size < 64; ++size) {
    std::vector<uint8_t> m(size ? size : 1, 0xEE);
    DescriptorArena a(ByteView(m.data(), size), kVa);
    CHECK(encode_resource_table(arch, ArrayView<const ResourceEntry>(entries, 2), a, &srt) == Status::OutOfMemory && srt == 0);
  }
}

void test_buffer_and_null(uint32_t arch) {
  std::vector<uint8_t> m(32, 0xEE);
  CHECK(encode_buffer(arch, 0x0000'0012'0000'0100ull, 0x1234, view(m)) == Status::Ok);
  CHECK(bits(m, 0, 3, 0) == kTypeBuffer && bits(m, 0, 7, 4) == 1 && word(m, 1) == 0x1234 && word64(m, 2) == 0x0000'0012'0000'0100ull);
  CHECK(word(m, 4) == 0 && word(m, 5) == 0 && word(m, 7) == 0);
  // A buffer past 4 GiB: Size hi from v11, refused on v10.
  const uint64_t big = (uint64_t{3} << 32) | 0x10;
  if (arch == 10) {
    CHECK(encode_buffer(arch, 0x1000, big, view(m)) == Status::InvalidArgument);
  } else {
    CHECK(encode_buffer(arch, 0x1000, big, view(m)) == Status::Ok && word(m, 1) == 0x10 && word(m, 5) == 3);
  }
  CHECK(encode_buffer(arch, 0, 16, view(m)) == Status::InvalidArgument && encode_buffer(arch, 0x1000, 0, view(m)) == Status::InvalidArgument);
  std::vector<uint8_t> small(31);
  CHECK(encode_buffer(arch, 0x1000, 16, view(small)) == Status::InvalidArgument);
  std::vector<uint8_t> n(32, 0xEE);
  CHECK(encode_null_descriptor(arch, view(n)) == Status::Ok);
  for (uint32_t i = 0; i < 8; ++i) CHECK(word(n, i) == 0);
  CHECK(encode_null_descriptor(arch, view(small)) == Status::InvalidArgument);
}

// The NPOT divisor worked out with the formula of MaliValhallJm.md 11.4, here in 128-bit arithmetic.
void test_npot() {
  for (uint32_t d : {3u, 5u, 6u, 7u, 9u, 10u, 11u, 12u, 100u, 255u, 1000u, 65535u, 0x7FFF'FFFFu, 0xFFFF'FFFFu, 0x8000'0001u}) {
    NpotDivisor n;
    CHECK(npot_divisor(d, &n));
    uint32_t r = 0;
    while ((uint64_t{1} << (r + 1)) <= d) ++r;
    const unsigned __int128 f0 = (static_cast<unsigned __int128>(1) << (32 + r)) + d / 2;
    const unsigned __int128 fi = f0 / d, ff = f0 - fi * d;
    CHECK(n.r == r && uint64_t{n.d} == static_cast<uint64_t>(fi - (uint64_t{1} << 31)) && n.e == (ff > d / 2));
    // With E clear the multiplier is a round-up reciprocal: element = (n x fi) >> (32 + r) = n / d.
    if (!n.e) {
      for (uint64_t k : {uint64_t{0}, uint64_t{1}, uint64_t{d} - 1, uint64_t{d}, uint64_t{d} + 1, uint64_t{5} * d + 3, uint64_t{65535}}) {
        const uint64_t element = static_cast<uint64_t>((static_cast<unsigned __int128>(k) * fi) >> (32 + r));
        CHECK(element == k / d);
      }
    }
  }
  NpotDivisor n;
  CHECK(!npot_divisor(0, &n) && !npot_divisor(1, &n) && !npot_divisor(2, &n) && !npot_divisor(64, &n) && !npot_divisor(0x8000'0000u, &n));
  // d = 3: r = 1, f0 = 2^33 + 1, fi = 2863311531, ff = 0: D = 715827883, E clear.
  CHECK(npot_divisor(3, &n) && n.r == 1 && n.d == 715827883u && !n.e);
}

void test_attribute(uint32_t arch) {
  std::vector<uint8_t> m(32, 0xEE);
  AttributeDesc a;
  a.format = VertexFormat::Float3;
  a.buffer_index = 5;
  a.offset = 12;
  a.stride = 28;
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok);
  // 1D (1), offset enable, RGB32F (183) << 12 | RGB1 (16), table 2, frequency Vertex.
  CHECK(bits(m, 0, 3, 0) == kTypeAttribute && bits(m, 0, 7, 4) == 1 && bits(m, 0, 8, 8) == 1 && bits(m, 0, 31, 10) == (183u << 12 | 16u));
  CHECK(bits(m, 1, 5, 0) == 2 && bits(m, 1, 7, 6) == 0 && bits(m, 1, 28, 24) == 0 && bits(m, 1, 29, 29) == 0);
  CHECK(word(m, 2) == 12 && word(m, 3) == 5 && word(m, 4) == 28 && word(m, 5) == 0);
  a.format = VertexFormat::Float1;
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok && bits(m, 0, 31, 10) == (167u << 12 | 16u));
  a.format = VertexFormat::Float2;
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok && bits(m, 0, 31, 10) == (175u << 12 | 16u));
  a.format = VertexFormat::Float4;
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok && bits(m, 0, 31, 10) == (191u << 12 | 0u));
  // Per instance: POT divisor 8 (type 2, shift 3), NPOT 6 (type 3), step rate 0 (POT shift 0, stride 0).
  a.per_instance = true;
  a.divisor = 8;
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok && bits(m, 0, 7, 4) == 2 && bits(m, 1, 7, 6) == 1 && bits(m, 1, 28, 24) == 3 && word(m, 4) == 28);
  a.divisor = 1;
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok && bits(m, 0, 7, 4) == 2 && bits(m, 1, 28, 24) == 0);
  a.divisor = 6;
  NpotDivisor six;
  CHECK(npot_divisor(6, &six));
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok && bits(m, 0, 7, 4) == 3 && bits(m, 1, 28, 24) == six.r && bits(m, 1, 29, 29) == (six.e ? 1u : 0u) &&
        word(m, 5) == six.d);
  a.divisor = 0;
  CHECK(encode_attribute(arch, a, view(m)) == Status::Ok && bits(m, 0, 7, 4) == 2 && bits(m, 1, 28, 24) == 0 && word(m, 4) == 0);
  // Refused.
  a.offset = 0x8000'0000u;
  CHECK(encode_attribute(arch, a, view(m)) == Status::InvalidArgument);
  a.offset = 0;
  std::vector<uint8_t> small(31);
  CHECK(encode_attribute(arch, a, view(small)) == Status::InvalidArgument);
}

void test_sampler(uint32_t arch) {
  std::vector<uint8_t> m(32, 0xEE);
  SamplerState s;
  s.linear_min = s.linear_mag = true;
  s.wrap_s = WrapMode::Repeat;
  s.wrap_t = WrapMode::MirroredRepeat;
  s.wrap_r = WrapMode::ClampToBorder;
  s.border[0] = 0x3F80'0000u;
  s.border[3] = 0x3F00'0000u;
  CHECK(encode_sampler(arch, s, view(m)) == Status::Ok);
  // Wrap R [11:8] = 11, T [15:12] = 12, S [19:16] = 8; round to nearest even; seamless (default); normalized; not nearest; mipmap None (1).
  CHECK(bits(m, 0, 3, 0) == kTypeSampler && bits(m, 0, 5, 4) == 0 && bits(m, 0, 11, 8) == 11 && bits(m, 0, 15, 12) == 12 && bits(m, 0, 19, 16) == 8);
  CHECK(bits(m, 0, 21, 21) == 1 && bits(m, 0, 23, 23) == 1 && bits(m, 0, 25, 25) == 1 && bits(m, 0, 27, 27) == 0 && bits(m, 0, 28, 28) == 0);
  CHECK(bits(m, 0, 31, 30) == 1 && bits(m, 1, 15, 13) == 0 && bits(m, 2, 20, 16) == 0);
  CHECK(word(m, 4) == 0x3F80'0000u && word(m, 5) == 0 && word(m, 6) == 0 && word(m, 7) == 0x3F00'0000u);
  // Nearest with unnormalized coordinates (the pre-frame load): both nearest bits, round to nearest even cleared.
  SamplerState n;
  n.normalized = false;
  n.wrap_s = WrapMode::ClampToEdge;
  n.wrap_t = WrapMode::MirroredClampToEdge;
  CHECK(encode_sampler(arch, n, view(m)) == Status::Ok);
  CHECK(bits(m, 0, 27, 27) == 1 && bits(m, 0, 28, 28) == 1 && bits(m, 0, 21, 21) == 0 && bits(m, 0, 25, 25) == 0);
  CHECK(bits(m, 0, 19, 16) == 9 && bits(m, 0, 15, 12) == 13);
  std::vector<uint8_t> small(31);
  CHECK(encode_sampler(arch, n, view(small)) == Status::InvalidArgument);
}

void test_texture(uint32_t arch) {
  std::vector<uint8_t> tex(32, 0xEE), plane(32, 0xEE);
  TextureDesc t;
  t.format = ColorFormat::B8G8R8A8Unorm;
  t.width = 100;
  t.height = 30;
  t.va = 0x0000'0010'0002'0000ull;
  t.row_stride = 512;
  const uint64_t plane_va = 0x0000'0010'0001'0040ull;
  CHECK(encode_texture(arch, t, view(tex), view(plane), plane_va) == Status::Ok);
  // Texture: 2D (2), RGBA8 UNORM (187) << 12 | BGRA (4), 99 x 29, identity swizzle, one level, one sample, the plane address.
  CHECK(bits(tex, 0, 3, 0) == kTypeTexture && bits(tex, 0, 6, 4) == 2 && bits(tex, 0, 31, 10) == (187u << 12 | 4u));
  CHECK(bits(tex, 1, 15, 0) == 99 && bits(tex, 1, 31, 16) == 29 && bits(tex, 2, 11, 0) == 0x688 && bits(tex, 2, 12, 12) == 0);
  CHECK(bits(tex, 2, 20, 16) == 0 && bits(tex, 3, 15, 13) == 0 && word64(tex, 4) == plane_va && bits(tex, 6, 15, 0) == 0 && bits(tex, 7, 15, 0) == 0);
  // Plane: Generic (1), Linear (2), RAW32 (2), size and slice stride 512 x 30, pointer, row stride, 99 x 29.
  CHECK(bits(plane, 0, 3, 0) == kTypePlane && bits(plane, 0, 7, 4) == 1 && bits(plane, 0, 11, 8) == 2 && bits(plane, 0, 31, 24) == 2);
  CHECK(word(plane, 1) == 512 * 30 && word(plane, 6) == 512 * 30 && bits(plane, 7, 15, 0) == 99 && bits(plane, 7, 31, 16) == 29);
  if (arch == 10) {
    CHECK(word64(plane, 2) == t.va && word(plane, 4) == 512);
  } else {
    CHECK((word64(plane, 2) & ((uint64_t{1} << 48) - 1)) == t.va && bits(plane, 3, 31, 16) == 0 && bits(plane, 4, 26, 0) == 512 && bits(plane, 4, 31, 27) == 0);
  }
  t.format = ColorFormat::R8G8B8A8Unorm;
  CHECK(encode_texture(arch, t, view(tex), view(plane), plane_va) == Status::Ok && bits(tex, 0, 31, 10) == (187u << 12));
  // Refused.
  auto refused = [&](TextureDesc d, uint64_t pva) { return encode_texture(arch, d, view(tex), view(plane), pva) == Status::InvalidArgument; };
  TextureDesc b = t;
  b.width = 0;
  CHECK(refused(b, plane_va));
  b = t;
  b.height = 65537;
  CHECK(refused(b, plane_va));
  b = t;
  b.va = t.va + 32;
  CHECK(refused(b, plane_va));
  b = t;
  b.row_stride = 396;   // below 100 x 4
  CHECK(refused(b, plane_va));
  b = t;
  b.row_stride = 520;   // not a multiple of 16
  CHECK(refused(b, plane_va));
  CHECK(refused(t, 0) && refused(t, plane_va + 8));
  std::vector<uint8_t> small(31);
  CHECK(encode_texture(arch, t, view(small), view(plane), plane_va) == Status::InvalidArgument);
  CHECK(encode_texture(arch, t, view(tex), view(small), plane_va) == Status::InvalidArgument);
}

}  // namespace

int main() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    test_shader_program(arch);
    test_local_storage(arch);
    test_resource_table(arch);
    test_buffer_and_null(arch);
    test_attribute(arch);
    test_sampler(arch);
    test_texture(arch);
  }
  test_npot();
  if (g_failed) {
    printf("MaliCsfShaderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfShaderStateTest: all passed\n");
  return 0;
}
