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

// Host test of the Adreno CP initialisation pieces (AdrenoCsInit) against docs/Hardware/Qualcomm/AdrenoCommandStream.md 5.5 and 7.1: the
// CP_ME_INIT payload of every generation dword for dword, the protect entry encodings with the worked examples of 5.5, the programming order of
// each generation on a register model, and the CP_APRIV_CNTL values.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_cs;
using drivertest::DmaArena;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

std::vector<uint32_t> me_init(DmaArena& arena, Generation generation, const MeInitParams& params) {
  List<uint32_t> list(arena);
  StreamWriter writer(generation, list);
  write_me_init(writer, params);
  std::vector<uint32_t> out;
  if (!writer.ok()) return out;
  for (uint64_t i = 0; i < list.count(); ++i) out.push_back(list[i]);
  return out;
}

void test_me_init(DmaArena& arena) {
  MeInitParams params;
  for (uint32_t i = 0; i < 8; ++i) params.a2xx_context_shadow[i] = 0x100 + i;
  std::vector<uint32_t> s = me_init(arena, Generation::A2xx, params);
  std::vector<uint32_t> expected = {pkt3(op::kCpMeInit, 18), 0x3ff, 0, 0, 0x100, 0x101, 0x102, 0x103, 0x104, 0x105, 0x106, 0x107, 0x80000180, 1, 0, 0,
                                    0x200001f2, 0, 0, pkt3(op::kCpSetProtectedMode, 1), 1};
  CHECK(s == expected);
  params.a2xx_a225 = true;
  params.a2xx_protection = false;
  s = me_init(arena, Generation::A2xx, params);
  CHECK(s.size() == 19 && s[12] == 0x80000300 && s[16] == 0);
  // A3xx and A4xx: Linux's values; the vendor dword 14 on request.
  MeInitParams plain;
  expected = {pkt3(op::kCpMeInit, 17), 0x3f7, 0, 0, 0, 0x80, 0x100, 0x180, 0x6600, 0x150, 0x14e, 0x154, 1, 0, 0, 0, 0, 0};
  CHECK(me_init(arena, Generation::A3xx, plain) == expected && me_init(arena, Generation::A4xx, plain) == expected);
  plain.a3xx_error_checking = true;
  CHECK(me_init(arena, Generation::A3xx, plain)[15] == 0x20000000);
  // A5xx workaround dword by chip.
  const struct {
    uint32_t chip;
    uint32_t workaround;
  } a5[] = {{0x05000500, 0x0b}, {0x05000600, 0x0b}, {0x05030002, 0x0b}, {0x05010000, 0x01}, {0x05040000, 0}, {0x05000800, 0}, {0x05010100, 0}};
  for (const auto& c : a5) {
    MeInitParams p;
    p.chip_id = c.chip;
    s = me_init(arena, Generation::A5xx, p);
    expected = {pkt7(op::kCpMeInit, 8), 0x2f, 3, 0x20000000, 0, 0, c.workaround, 0, 0};
    CHECK(s == expected);
    CHECK(a5xx_ucode_workarounds(c.chip) == c.workaround);
  }
  MeInitParams a6;
  a6.chip_id = 0x05000500;   // ignored on A6xx
  expected = {pkt7(op::kCpMeInit, 8), 0x2f, 3, 0x20000000, 0, 0, 0, 0, 0};
  CHECK(me_init(arena, Generation::A6xx, a6) == expected);
  // A7xx/A8xx: thread control first, then 7 dwords.
  MeInitParams a7;
  a7.power_up_list = 0x1'2345'6780ull;
  expected = {pkt7(op::kCpThreadControl, 1), 0x08000000, pkt7(op::kCpMeInit, 7), 0x14b, 3, 0x20000000, 2, 0x23456780, 1, 0x80000000};
  CHECK(me_init(arena, Generation::A7xx, a7) == expected && me_init(arena, Generation::A8xx, a7) == expected);
  a7.no_dms = true;
  CHECK(me_init(arena, Generation::A7xx, a7)[3] == 0x94b);
}

void test_protect_entries() {
  // The A3xx examples of 5.5.
  CHECK(*protect_entry_old(0x10, 8) == 0x63000040);
  CHECK(*protect_entry_old(0x1c0, 32) == 0x65000700);
  CHECK(*protect_entry_old(0x45e, 2) == 0x61001178);
  CHECK(*protect_entry_old(0x3000, 2048) == 0x6b00c000);
  // The A5xx SMMU window as Linux encodes it: registers 0x10000..0x17fff, byte 0x40000.
  CHECK(*protect_entry_old(0x10000, 0x8000) == (0x60000000u | (15u << 24) | 0x40000u));
  CHECK(!protect_entry_old(0x11, 8) && !protect_entry_old(0x10, 6) && !protect_entry_old(0x10, 0) && !protect_entry_old(0x40000, 1));
  CHECK(*protect_entry_old(0x3ffff, 1) == 0x600ffffc);
  // New format.
  CHECK(*protect_entry_new(0x0, 0x4f1, true) == ((0x4f0u << 18) | 0x80000000u));
  CHECK(*protect_entry_new(0x8e01, 1, false) == 0x8e01);
  CHECK(*protect_entry_new(0x3ffff, 0x2000, false) == (0x3ffffu | (0x1fffu << 18)));
  CHECK(!protect_entry_new(0x40000, 1, false) && !protect_entry_new(0, 0, false) && !protect_entry_new(0, 0x2001, false));
}

struct PipeLog final : IPipeAperture {
  RegisterModel* regs;
  std::vector<CpPipe> selected;
  void select(CpPipe pipe) override {
    selected.push_back(pipe);
    regs->write32(0xFFF0, static_cast<uint32_t>(pipe));   // marks the selection in the write log
  }
};

void test_protect_programming() {
  const uint32_t table[3] = {0x63000040, 0, 0x65000700};
  {
    RegisterModel regs("cp", 0x10000);
    CHECK(program_protect(regs, Generation::A3xx, ArrayView<const uint32_t>(table, 3)) == InitError::None);
    CHECK(regs.wrote_exactly({{0x45e * 4, 7}, {0x460 * 4, 0x63000040}, {0x461 * 4, 0}, {0x462 * 4, 0x65000700}}));
  }
  {
    RegisterModel regs("cp", 0x10000);
    CHECK(program_protect(regs, Generation::A4xx, ArrayView<const uint32_t>(table, 1)) == InitError::None);
    CHECK(regs.wrote_exactly({{0x250 * 4, 7}, {0x240 * 4, 0x63000040}}));
    RegisterModel a5("cp", 0x10000);
    CHECK(program_protect(a5, Generation::A5xx, ArrayView<const uint32_t>(table, 1)) == InitError::None);
    CHECK(a5.wrote_exactly({{0x8a0 * 4, 7}, {0x880 * 4, 0x63000040}}));
  }
  {
    // A6xx: control, non-zero entries 0..n-2 in their slots, the last in slot 31.
    const uint32_t a6[4] = {0x11, 0, 0x33, 0x44};
    RegisterModel regs("cp", 0x10000);
    CHECK(program_protect(regs, Generation::A6xx, ArrayView<const uint32_t>(a6, 4)) == InitError::None);
    CHECK(regs.wrote_exactly({{0x84f * 4, 0xb}, {0x850 * 4, 0x11}, {0x852 * 4, 0x33}, {0x86f * 4, 0x44}}));
    RegisterModel a7("cp", 0x10000);
    CHECK(program_protect(a7, Generation::A7xx, ArrayView<const uint32_t>()) == InitError::None && a7.wrote_exactly({{0x84f * 4, 0xb}}));
    std::vector<uint32_t> big(33, 1);
    CHECK(program_protect(a7, Generation::A7xx, ArrayView<const uint32_t>(big.data(), big.size())) == InitError::TooManyEntries);
    CHECK(program_protect(a7, Generation::A2xx, ArrayView<const uint32_t>(a6, 1)) == InitError::NotInGeneration);
    std::vector<uint32_t> a3_big(17, 1);
    CHECK(program_protect(a7, Generation::A3xx, ArrayView<const uint32_t>(a3_big.data(), 17)) == InitError::TooManyEntries);
  }
  {
    // A8xx: globals, then BR and BV pipe control and slot 15 with the last non-zero entry.
    const uint32_t a8[4] = {0x11, 0x22, 0x33, 0};
    RegisterModel regs("cp", 0x10000);
    PipeLog pipes;
    pipes.regs = &regs;
    CHECK(program_protect(regs, Generation::A8xx, ArrayView<const uint32_t>(a8, 4), &pipes) == InitError::None);
    CHECK(regs.wrote_exactly({{0x850 * 4, 0x11},
                              {0x851 * 4, 0x22},
                              {0x852 * 4, 0x33},
                              {0xFFF0, 0},
                              {0x84e * 4, 0xffff000b},
                              {0x8af * 4, 0x33},
                              {0xFFF0, 1},
                              {0x84e * 4, 0xffff000b},
                              {0x8af * 4, 0x33}}));
    CHECK(program_protect(regs, Generation::A8xx, ArrayView<const uint32_t>(a8, 4)) == InitError::NoPipeAperture);
  }
}

void test_apriv() {
  RegisterModel a6("cp", 0x10000);
  CHECK(program_apriv(a6, Generation::A6xx, true) == InitError::None && a6.wrote_exactly({{0x844 * 4, 0x6e}}));
  RegisterModel none("cp", 0x10000);
  CHECK(program_apriv(none, Generation::A6xx, false) == InitError::None && none.write_count() == 0);
  CHECK(program_apriv(none, Generation::A5xx, true) == InitError::NotInGeneration);
  RegisterModel a7("cp", 0x10000);
  CHECK(program_apriv(a7, Generation::A7xx, true) == InitError::None && a7.wrote_exactly({{0x844 * 4, 0x6f}, {0xad0 * 4, 0x0f}, {0xb31 * 4, 0x0f}}));
  RegisterModel a8("cp", 0x10000);
  PipeLog pipes;
  pipes.regs = &a8;
  const CpPipe others[4] = {CpPipe::Bv, CpPipe::Lpac, CpPipe::Aqe0, CpPipe::Dde1};
  CHECK(program_apriv(a8, Generation::A8xx, true, &pipes, ArrayView<const CpPipe>(others, 4)) == InitError::None);
  CHECK(a8.wrote_exactly({{0xFFF0, 0}, {0x84d * 4, 0x6f}, {0xFFF0, 1}, {0x84d * 4, 0x0f}, {0xFFF0, 3}, {0x84d * 4, 0x0f}, {0xFFF0, 6}, {0x84d * 4, 0x0f}}));
  CHECK(program_apriv(a8, Generation::A8xx, true) == InitError::NoPipeAperture);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_me_init(arena);
  test_protect_entries();
  test_protect_programming();
  test_apriv();
  CHECK(arena.live_heap_allocations() == heap);
  if (g_failed) {
    printf("AdrenoCsInitTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoCsInitTest: all passed\n");
  return 0;
}
