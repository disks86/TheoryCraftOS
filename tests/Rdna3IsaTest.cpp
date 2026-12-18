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

// The RDNA 3 assembler against LLVM's: every fixture (tests/Rdna3IsaFixtures.inc, made by scripts/gen_rdna3_fixtures.py with llvm-mc for gfx1151)
// is built with rdna3::Code and the words compared; then the operand helpers, the branches, the range checks and instruction_length over all of the
// fixtures, and truncated input.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Isa.hpp"

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

struct TestAllocator final : allocators::IAllocator {
  void* allocate(uint64_t size) override { return malloc(size); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    const uint64_t al = alignment < 16 ? 16 : alignment;
    return aligned_alloc(al, (size + al - 1) / al * al);
  }
  void deallocate(void* p) override { if (p) free(p); }
};

struct Fixture {
  const char* assembly;
  std::vector<uint32_t> words;
  void (*build)(rdna3::Code&);
};
static const Fixture kFixtures[] = {
#include "Rdna3IsaFixtures.inc"
};

static void test_fixtures() {
  TestAllocator alloc;
  for (const Fixture& f : kFixtures) {
    rdna3::Code c(alloc);
    f.build(c);
    bool same = c.ok() && c.size() == f.words.size();
    for (uint32_t i = 0; same && i < c.size(); ++i) same = c.word(i) == f.words[i];
    if (!same) {
      printf("FAILED %s: got", f.assembly);
      for (uint32_t i = 0; i < c.size(); ++i) printf(" %08X", c.word(i));
      printf(", want");
      for (uint32_t w : f.words) printf(" %08X", w);
      printf("%s\n", c.ok() ? "" : " (refused)");
      ++g_failed;
    }
    // The length of what was made, read back; and cut short by one dword, no length at all.
    CHECK(rdna3::instruction_length(c.words()) == f.words.size());
    CHECK(rdna3::instruction_length(c.words().first(c.size() - 1)) == 0);
  }
}

static void test_operands() {
  CHECK(rdna3::imm_int(0).code == 128 && !rdna3::imm_int(0).literal && rdna3::imm_int(64).code == 192 && rdna3::imm_int(-1).code == 193 &&
        rdna3::imm_int(-16).code == 208);
  CHECK(rdna3::imm_int(65).literal && rdna3::imm_int(65).code == 255 && rdna3::imm_int(65).value == 65 && rdna3::imm_int(-17).value == 0xFFFFFFEFu);
  CHECK(rdna3::imm_float(0.5f).code == 240 && rdna3::imm_float(-4.0f).code == 247 && rdna3::imm_bits(0x3E22F983u).code == 248);
  CHECK(rdna3::imm_float(0.0f).code == 128 && rdna3::imm_float(3.0f).literal && rdna3::imm_float(3.0f).value == 0x40400000u);
  CHECK(rdna3::sgpr(5).code == 5 && rdna3::vgpr(5).code == 261 && rdna3::vcc().code == 106 && rdna3::exec().code == 126 && rdna3::m0().code == 125 &&
        rdna3::null().code == 124 && rdna3::scc().code == 253);
}

static void test_branches() {
  TestAllocator alloc;
  rdna3::Code c(alloc);
  c.sopp(rdna3::Sopp::s_nop, 0);                                       // 0
  const uint32_t skip = c.branch(rdna3::Sopp::s_cbranch_execz);        // 1
  c.sop1(rdna3::Sop1::s_mov_b32, 0, rdna3::imm_bits(0x12345678u));     // 2, 3
  c.sopp(rdna3::Sopp::s_nop, 0);                                       // 4
  c.patch_branch(skip, c.size());                                      // to 5: offset 3
  CHECK(c.word(1) == (0xBF800000u | uint32_t{static_cast<uint16_t>(rdna3::Sopp::s_cbranch_execz)} << 16 | 3));
  const uint32_t back = c.branch(rdna3::Sopp::s_branch);               // 5
  c.patch_branch(back, 0);                                             // offset -6
  CHECK((c.word(5) & 0xFFFF) == 0xFFFAu);
  CHECK(c.ok());
  c.patch_branch(99, 0);
  CHECK(!c.ok());
}

static void test_range_checks() {
  TestAllocator alloc;
  struct Case { const char* what; void (*run)(rdna3::Code&); };
  const Case cases[] = {
      {"sdst 128", [](rdna3::Code& c) { c.sop1(rdna3::Sop1::s_mov_b32, 128, rdna3::sgpr(0)); }},
      {"two different literals", [](rdna3::Code& c) { c.sop2(rdna3::Sop2::s_add_u32, 0, rdna3::imm_int(1000), rdna3::imm_int(2000)); }},
      {"two different vop3 literals", [](rdna3::Code& c) { c.vop3(rdna3::Vop3::v_fma_f32, 0, rdna3::imm_int(1000), rdna3::vgpr(1), rdna3::imm_int(2000)); }},
      {"simm16 too big", [](rdna3::Code& c) { c.sopk(rdna3::Sopk::s_movk_i32, 0, 70000); }},
      {"waitcnt vm", [](rdna3::Code& c) { c.waitcnt(64, 0, 0); }},
      {"waitcnt exp", [](rdna3::Code& c) { c.waitcnt(0, 8, 0); }},
      {"odd sbase", [](rdna3::Code& c) { c.smem(rdna3::Smem::s_load_b128, 0, 3, 0); }},
      {"smem offset", [](rdna3::Code& c) { c.smem(rdna3::Smem::s_load_b32, 0, 2, 1 << 20); }},
      {"vdst 256", [](rdna3::Code& c) { c.vop1(rdna3::Vop1::v_mov_b32, 256, rdna3::vgpr(0)); }},
      {"vsrc1 256", [](rdna3::Code& c) { c.vop2(rdna3::Vop2::v_add_f32, 0, rdna3::vgpr(0), 256); }},
      {"vop3 mods", [](rdna3::Code& c) { c.vop3(rdna3::Vop3::v_fma_f32, 0, rdna3::vgpr(0), rdna3::vgpr(1), rdna3::vgpr(2), rdna3::Mods{8, 0, false, 0}); }},
      {"vop3 omod", [](rdna3::Code& c) { c.vop3(rdna3::Vop3::v_fma_f32, 0, rdna3::vgpr(0), rdna3::vgpr(1), rdna3::vgpr(2), rdna3::Mods{0, 0, false, 4}); }},
      {"attr 64", [](rdna3::Code& c) { c.lds_param_load(0, 64, 0); }},
      {"vinterp scalar", [](rdna3::Code& c) { c.vinterp(rdna3::Vinterp::v_interp_p10_f32, 0, rdna3::sgpr(0), rdna3::vgpr(1), rdna3::vgpr(0)); }},
      {"vinterp abs", [](rdna3::Code& c) { c.vinterp(rdna3::Vinterp::v_interp_p2_f32, 0, rdna3::vgpr(0), rdna3::vgpr(1), rdna3::vgpr(0), rdna3::Mods{0, 1, false, 0}); }},
      {"export target", [](rdna3::Code& c) { c.exp(64, 15, 0, 0, 0, 0, false); }},
      {"buffer offset", [](rdna3::Code& c) { c.mubuf(rdna3::Mubuf::buffer_load_b32, 0, 0, 8, rdna3::imm_int(0), rdna3::Code::BufferMode{false, false, false, false, 4096}); }},
      {"unaligned srsrc", [](rdna3::Code& c) { c.mubuf(rdna3::Mubuf::buffer_load_b32, 0, 0, 9, rdna3::imm_int(0), rdna3::Code::BufferMode()); }},
      {"buffer soffset literal", [](rdna3::Code& c) { c.mubuf(rdna3::Mubuf::buffer_load_b32, 0, 0, 8, rdna3::imm_int(1000), rdna3::Code::BufferMode()); }},
      {"global offset", [](rdna3::Code& c) { c.global(rdna3::Global::global_load_b32, 0, 2, rdna3::null(), 4096); }},
      {"global odd saddr", [](rdna3::Code& c) { c.global(rdna3::Global::global_load_b32, 0, 2, rdna3::sgpr(3), 0); }},
      {"image dmask", [](rdna3::Code& c) { c.mimg(rdna3::Mimg::image_sample, 0, 0, 8, 12, 16, rdna3::Dim::D2); }},
      {"unaligned sampler", [](rdna3::Code& c) { c.mimg(rdna3::Mimg::image_sample, 0, 0, 8, 13, 15, rdna3::Dim::D2); }},
  };
  for (const Case& k : cases) {
    rdna3::Code c(alloc);
    k.run(c);
    if (c.ok()) {
      printf("FAILED: %s was accepted\n", k.what);
      ++g_failed;
    }
  }
  // The same literal twice is fine.
  rdna3::Code c(alloc);
  c.sop2(rdna3::Sop2::s_add_u32, 0, rdna3::imm_int(1000), rdna3::imm_int(1000));
  CHECK(c.ok() && c.size() == 2);
  // An empty or unknown word has no length.
  CHECK(rdna3::instruction_length(ArrayView<const uint32_t>()) == 0);
  const uint32_t unknown[] = {0xFC000000u};
  CHECK(rdna3::instruction_length(ArrayView<const uint32_t>(unknown, 1)) == 0);
}

int main() {
  test_fixtures();
  test_operands();
  test_branches();
  test_range_checks();
  printf(g_failed ? "Rdna3IsaTest: %d FAILED\n" : "Rdna3IsaTest: all passed (%d fixtures)\n",
         g_failed ? g_failed : static_cast<int>(sizeof kFixtures / sizeof kFixtures[0]));
  return g_failed ? 1 : 0;
}
