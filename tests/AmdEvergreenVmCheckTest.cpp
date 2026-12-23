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

// The VM-mode command checker of docs/Hardware/AMD/EvergreenNorthernIslands.md 10.7: the 107-register whitelist (92 config registers
// listed, the 15 item-size context registers passing as context registers), every opcode rule of the GFX checker, the DMA packet
// table with the Cayman-only forms, truncation at every length and random bit flips (under ASan/UBSan nothing may be read outside
// the IB).
#include <stdint.h>
#include <stdio.h>
#include <random>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenCp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenVmCheck.hpp"

using namespace hardware::amd_evergreen;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using Words = std::vector<uint32_t>;
ArrayView<const uint32_t> view(const Words& w) { return ArrayView<const uint32_t>(w.data(), w.size()); }
VmCheckResult gfx(const Words& w) { return vm_check_gfx_ib(view(w)); }
uint32_t t3(uint32_t op, uint32_t body) { return pm4::type3(op, body); }

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// The document's list, written out again from 10.7 (in its own order).
const uint32_t kDocumentList[] = {
    0x8040, 0x802C, 0x84FC, 0x85F0, 0x85F4, 0x88B0, 0x88C4, 0x88D4, 0x8958, 0x895C, 0x8970, 0x8974, 0x8988, 0x8990, 0x8994, 0x8998,
    0x899C, 0x89A0, 0x89A4, 0x89A8, 0x89AC, 0x89B0, 0x89B4, 0x8A14, 0x8A60, 0x8B10, 0x8BF0, 0x8C00, 0x8C04, 0x8C10, 0x8C14, 0x8C40,
    0x8C44, 0x8C48, 0x8C4C, 0x8C50, 0x8C54, 0x8C58, 0x8C5C, 0x8C60, 0x8C64, 0x8C68, 0x8C6C, 0x8D8C, 0x8D94, 0x8DF8, 0x8E10, 0x8E14,
    0x8E18, 0x8E1C, 0x8E20, 0x8E24, 0x8E28, 0x8E48, 0x9100, 0x913C, 0x9508, 0x9830, 0x9834, 0x9838, 0x983C, 0x9854,
};
// The item-size registers of the list (context registers, 0x28830 - 0x28934).
const uint32_t kItemSize[] = {0x28830, 0x28834, 0x28838, 0x2883C, 0x28840, 0x28844, 0x28848, 0x2884C, 0x28900, 0x28904,
                              0x28908, 0x2890C, 0x28910, 0x28914, 0x28934};

void whitelist() {
  std::vector<bool> listed(0xAC00 / 4, false);
  uint32_t n = 0;
  for (uint32_t reg : kDocumentList) {
    CHECK(vm_register_valid(reg));
    listed[reg / 4] = true;
    ++n;
  }
  for (uint32_t stage = 0; stage < 6; ++stage) {
    for (uint32_t r = 0; r < 5; ++r) {
      const uint32_t reg = 0xA400 + stage * 0x14 + r * 4;
      CHECK(vm_register_valid(reg));
      listed[reg / 4] = true;
      ++n;
    }
  }
  CHECK(vm_register_valid(0xA474) && !vm_register_valid(0xA478));
  for (uint32_t reg : kItemSize) {
    CHECK(vm_register_valid(reg));
    ++n;
  }
  CHECK(n == 107);
  CHECK(vm_config_whitelist().size() == 92);
  // Nothing else below 0x28000 passes, misaligned offsets neither.
  uint32_t extra = 0;
  for (uint32_t reg = 0; reg < 0x28000; reg += 4) extra += vm_register_valid(reg) && !(reg < 0xAC00 && listed[reg / 4]);
  CHECK(extra == 0);
  CHECK(!vm_register_valid(0x8041) && !vm_register_valid(0x802E));
  CHECK(vm_register_valid(0x28000) && vm_register_valid(0x3FFFC) && vm_register_valid(0xFFFFFFFC));
  CHECK(!vm_register_valid(0) && !vm_register_valid(0x7FFC) && !vm_register_valid(0x8000) && !vm_register_valid(0x86D8));
}

void packet_types() {
  CHECK(gfx({}).ok());
  CHECK(gfx({0x80000000, 0x80000000}).ok());   // type-2 fillers
  VmCheckResult r = gfx({0x80000000, 0x00000000 | (0x8040 >> 2), 0});
  CHECK(!r.ok() && r.reason == VmCheckReason::Type0 && r.word == 1 && r.error == hardware::amd_radeon::CsError::Invalid);
  r = gfx({0x40000000});
  CHECK(r.reason == VmCheckReason::Type1);
  r = gfx({t3(0x10, 4), 0, 0});   // runs past the end
  CHECK(r.reason == VmCheckReason::Truncated && r.word == 0);
}

void opcodes() {
  const uint32_t accepted[] = {0x10, 0x12, 0x13, 0x14, 0x15, 0x16, 0x18, 0x20, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29,
                               0x2A, 0x2B, 0x2D, 0x2E, 0x2F, 0x30, 0x34, 0x35, 0x36, 0x3A, 0x3C, 0x3D, 0x42, 0x43, 0x46, 0x47,
                               0x48, 0x69, 0x6B, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x73, 0x74};
  CHECK(sizeof(accepted) / sizeof(accepted[0]) == 42);
  std::vector<bool> ok(256, false);
  for (uint32_t op : accepted) ok[op] = true;
  const uint32_t inspected[] = {0x11, 0x3B, 0x41, 0x45, 0x68, 0x75};
  for (uint32_t op : inspected) ok[op] = true;
  for (uint32_t op = 0; op < 256; ++op) {
    if (ok[op]) continue;
    const VmCheckResult r = gfx({t3(op, 2), 0x8040 >> 2, 0});
    CHECK(r.reason == VmCheckReason::Opcode);
  }
  for (uint32_t op : accepted) {
    // Arbitrary contents: nothing is inspected (a SET_CONTEXT_REG to anything passes).
    CHECK(gfx({t3(op, 3), 0xFFFFFFFF, 0x12345678, 0}).ok());
  }
  // INDIRECT_BUFFER, ME_INITIALIZE, MEM_SEMAPHORE, REG_RMW, SET_ALU_CONST, ONE_REG_WRITE are refused.
  for (uint32_t op : {0x32u, 0x44u, 0x39u, 0x21u, 0x6Au, 0x57u, 0x37u, 0x7Au, 0x17u}) CHECK(gfx({t3(op, 1), 0}).reason == VmCheckReason::Opcode);
  // The compute and predicate bits do not change the opcode.
  CHECK(gfx({t3(0x10, 1) | 3, 0}).ok());
  // A refusal after accepted packets names the right packet.
  const VmCheckResult r = gfx({0x80000000, t3(0x10, 1), 0, t3(0x32, 2), 0, 0});
  CHECK(r.reason == VmCheckReason::Opcode && r.word == 3);
}

void set_base() {
  CHECK(gfx({t3(0x11, 3), 1, 0, 0}).ok());
  CHECK(gfx({t3(0x11, 3), 0, 0, 0}).reason == VmCheckReason::SetBase);
  CHECK(gfx({t3(0x11, 3), 2, 0, 0}).reason == VmCheckReason::SetBase);
}

void cond_write() {
  const uint32_t good = 0x8040 >> 2, bad = 0x86D8 >> 2;   // WAIT_UNTIL, CP_ME_CNTL
  // [1] control, [2] poll low, [3] poll high, [4] reference, [5] mask, [6] write low, [7] write high, [8] data
  auto packet = [](uint32_t control, uint32_t poll, uint32_t write) { return Words{t3(0x45, 8), control, poll, 0, 0, 0, write, 0, 0}; };
  CHECK(gfx(packet(0, good, good)).ok());
  VmCheckResult r = gfx(packet(0, bad, good));
  CHECK(r.reason == VmCheckReason::Register && r.reg == 0x86D8);
  CHECK(gfx(packet(0, good, bad)).reason == VmCheckReason::Register);
  CHECK(gfx(packet(1u << 4, bad, good)).ok());           // poll from memory
  CHECK(gfx(packet(1u << 8, good, bad)).ok());           // write to memory
  CHECK(gfx(packet((1u << 4) | (1u << 8), bad, bad)).ok());
  CHECK(gfx(packet(0, 0x28000 >> 2, 0x3A000 >> 2)).ok());   // context and above pass
  // Too short for the dwords the rule reads.
  CHECK(gfx({t3(0x45, 3), 0, good, 0}).reason == VmCheckReason::Truncated);
  CHECK(gfx({t3(0x45, 3), 1u << 8, good, 0}).ok());
}

void copy_dw() {
  // [1] control (bit 0 source register, bit 1 destination register), [2]/[3] source, [4]/[5] destination
  CHECK(gfx({t3(0x3B, 5), 2, 0, 0, 0x8040 >> 2, 0}).ok());
  CHECK(gfx({t3(0x3B, 5), 2, 0, 0, 0x86D8 >> 2, 0}).reason == VmCheckReason::Register);
  CHECK(gfx({t3(0x3B, 5), 1, 0x86D8 >> 2, 0, 0x1000, 0}).ok());   // only the destination is checked
  CHECK(gfx({t3(0x3B, 2), 2, 0}).reason == VmCheckReason::Truncated);
}

void set_config_reg() {
  // WAIT_UNTIL then 0x8044 (not listed).
  CHECK(gfx({t3(0x68, 2), (0x8040 - 0x8000) >> 2, 0}).ok());
  VmCheckResult r = gfx({t3(0x68, 3), (0x8040 - 0x8000) >> 2, 0, 0});
  CHECK(r.reason == VmCheckReason::Register && r.reg == 0x8044);
  // The 12 SQ ring registers in one packet.
  Words w{t3(0x68, 13), (0x8C40 - 0x8000) >> 2};
  for (int i = 0; i < 12; ++i) w.push_back(0);
  CHECK(gfx(w).ok());
  // The last border-colour register and one past the end of the range.
  CHECK(gfx({t3(0x68, 2), (0xA474 - 0x8000) >> 2, 0}).ok());
  CHECK(gfx({t3(0x68, 2), (0xAC00 - 0x8000) >> 2, 0}).reason == VmCheckReason::ConfigRange);
  CHECK(gfx({t3(0x68, 3), (0xABFC - 0x8000) >> 2, 0, 0}).reason == VmCheckReason::ConfigRange);
  CHECK(gfx({t3(0x68, 2), 0xFFFFFFFF, 0}).reason == VmCheckReason::ConfigRange);
  CHECK(gfx({t3(0x68, 1), 0}).reason == VmCheckReason::ConfigRange);   // no register at all
}

void cp_dma() {
  using namespace pm4::cp_dma;
  auto packet = [](uint32_t src, uint32_t info, uint32_t dst, uint32_t command) { return Words{t3(0x41, 5), src, info, dst, 0, command}; };
  CHECK(gfx(packet(0x1000, 0, 0x2000, 13)).ok());   // memory to memory: any byte count
  CHECK(gfx(packet(0x1000, kSrcSelData, 0x2000, 13)).reason == VmCheckReason::ByteCount);
  CHECK(gfx(packet(0x1000, kSrcSelGds, 0x2000, 6)).reason == VmCheckReason::ByteCount);
  CHECK(gfx(packet(0x1000, kDstSelGds, 0x2000, 2)).reason == VmCheckReason::ByteCount);
  CHECK(gfx(packet(0x1000, kSrcSelData, 0x2000, 16)).ok());
  // A register source with SAIC: one register (body dword 1 x 4).
  CHECK(gfx(packet(0x8040 >> 2, 0, 0x2000, kSas | kSaic | 16)).ok());
  CHECK(gfx(packet(0x86D8 >> 2, 0, 0x2000, kSas | kSaic | 16)).reason == VmCheckReason::Register);
  // Without SAIC one register per unit of the byte count: 8 bytes from SQ_ESGS_RING_BASE checks 8 registers, all listed.
  CHECK(gfx(packet(0x8C40 >> 2, 0, 0x2000, kSas | 8)).ok());
  // 16 bytes from 0x8C60 checks 0x8C60 - 0x8C9C: 0x8C70 is not listed.
  VmCheckResult r = gfx(packet(0x8C60 >> 2, 0, 0x2000, kSas | 16));
  CHECK(r.reason == VmCheckReason::Register && r.reg == 0x8C70);
  // A GDS source with SAS is not a register source.
  CHECK(gfx(packet(0x86D8 >> 2, kSrcSelGds, 0x2000, kSas | 4)).ok());
  // A register destination is body dword 3 as a byte address.
  CHECK(gfx(packet(0x1000, 0, 0x8040, kDas | kDaic | 4)).ok());
  CHECK(gfx(packet(0x1000, 0, 0x8040 >> 2, kDas | kDaic | 4)).reason == VmCheckReason::Register);
  CHECK(gfx(packet(0x1000, 0, 0x28000, kDas | 0x1FFFFC)).ok());   // all context registers
  // A register range that wraps past 4 GiB is refused.
  r = gfx(packet(0x1000, 0, 0xFFFFFFF0, kDas | 8));
  CHECK(r.reason == VmCheckReason::Register && r.reg == 0);
  // The GDS counter load of 11.13 (DST_SEL GDS with DAS).
  CHECK(gfx(packet(0x1000, kCpSync | kDstSelGds, 0, kDas | 12)).ok());
  CHECK(gfx({t3(0x41, 4), 0, 0, 0, 0}).reason == VmCheckReason::Truncated);
}

void set_append_cnt() {
  for (uint32_t k = 0; k < 12; ++k) CHECK(gfx({t3(0x75, 3), ((0x2872C - 0x28000) / 4 + k) << 16 | 3, 0, 0}).ok());
  CHECK(gfx({t3(0x75, 3), ((0x2872C - 0x28000) / 4 + 12) << 16, 0, 0}).reason == VmCheckReason::AppendCount);
  CHECK(gfx({t3(0x75, 3), ((0x2872C - 0x28000) / 4 - 1) << 16, 0, 0}).reason == VmCheckReason::AppendCount);
  CHECK(gfx({t3(0x75, 2), ((0x2872C - 0x28000) / 4) << 16, 0}).reason == VmCheckReason::AppendCount);
  CHECK(gfx({t3(0x75, 4), ((0x2872C - 0x28000) / 4) << 16, 0, 0, 0}).reason == VmCheckReason::AppendCount);
}

uint32_t dma_header(uint32_t cmd, uint32_t sub, uint32_t count) { return (cmd << 28) | (sub << 20) | count; }

void dma() {
  const AmdEvergreenChip cayman = chip(0x6718), cypress = chip(0x6898);
  struct Row { uint32_t cmd, sub, count, words; bool cayman_only; };
  const Row rows[] = {
      {2, 0x00, 5, 8, false}, {2, 0x08, 5, 12, false}, {3, 0x00, 7, 5, false}, {3, 0x08, 7, 9, false}, {3, 0x40, 7, 5, false},
      {3, 0x41, 7, 9, true}, {3, 0x44, 7, 7, false}, {3, 0x48, 7, 10, false}, {3, 0x49, 7, 12, true}, {3, 0x4B, 7, 10, false},
      {3, 0x4C, 7, 9, false}, {3, 0x4D, 7, 13, true}, {3, 0x4F, 7, 10, false}, {0xD, 0, 100, 4, false}, {0xF, 0, 0, 1, false},
  };
  for (const Row& row : rows) {
    const uint32_t h = dma_header(row.cmd, row.sub, row.count);
    CHECK(vm_dma_packet_words(cayman, h) == row.words);
    CHECK(vm_dma_packet_words(cypress, h) == (row.cayman_only ? 0 : row.words));
    Words ib(row.words, 0);
    ib[0] = h;
    ib.push_back(dma_header(0xF, 0, 0));
    CHECK(vm_check_dma_ib(cayman, view(ib)).ok());
    // Every shorter IB is truncated.
    for (uint32_t cut = 1; cut < row.words; ++cut) {
      const VmCheckResult r = vm_check_dma_ib(cayman, ArrayView<const uint32_t>(ib.data(), cut));
      CHECK(r.reason == VmCheckReason::Truncated && r.word == 0);
    }
  }
  // Commands outside the table: IB, semaphore, fence, trap, SRBM write, PTE_PDE, WRITE/COPY sub-commands not listed.
  for (uint32_t h : {dma_header(4, 0, 0), dma_header(5, 0, 0), dma_header(6, 0, 0), dma_header(7, 0, 0), dma_header(9, 0, 0),
                     (2u << 28) | (1u << 26) | (1u << 21), dma_header(2, 0x01, 0), dma_header(3, 0x45, 0), dma_header(0, 0, 0),
                     dma_header(1, 0, 0), dma_header(0xE, 0, 0)}) {
    const VmCheckResult r = vm_check_dma_ib(cayman, ArrayView<const uint32_t>(&h, 1));
    CHECK(r.reason == VmCheckReason::DmaPacket);
  }
  const Words two{dma_header(0xF, 0, 0), dma_header(2, 0x00, 0xFFFFF)};
  CHECK(vm_check_dma_ib(cayman, view(two)).reason == VmCheckReason::Truncated);
  CHECK(vm_check_dma_ib(cayman, view(two)).word == 1);
}

// Random IBs and bit flips of valid ones: the checkers end, and never read outside the IB (ASan).
void fuzz() {
  std::mt19937 rng(1234);
  const AmdEvergreenChip cayman = chip(0x6718);
  const Words valid{t3(0x68, 2), (0x8040 - 0x8000) >> 2, 0, t3(0x45, 8), 0, 0x8040 >> 2, 0, 0, 0, 0x8040 >> 2, 0, 0,
                    t3(0x41, 5), 0x8C40 >> 2, 0, 0x2000, 0, pm4::cp_dma::kSas | 8, t3(0x75, 3), (0x1CB << 16), 0, 0};
  CHECK(gfx(valid).ok());
  uint32_t refused = 0;
  for (int round = 0; round < 20000; ++round) {
    Words w = valid;
    const int flips = 1 + static_cast<int>(rng() % 3);
    for (int f = 0; f < flips; ++f) w[rng() % w.size()] ^= 1u << (rng() % 32);
    const size_t cut = rng() % (w.size() + 1);
    w.resize(cut);
    refused += !gfx(w).ok();
    (void)vm_check_dma_ib(cayman, view(w));
  }
  CHECK(refused > 0);
  for (int round = 0; round < 5000; ++round) {
    Words w(rng() % 40);
    for (uint32_t& x : w) x = rng();
    (void)gfx(w);
    (void)vm_check_dma_ib(cayman, view(w));
  }
}

}  // namespace

int main() {
  whitelist();
  packet_types();
  opcodes();
  set_base();
  cond_write();
  copy_dw();
  set_config_reg();
  cp_dma();
  set_append_cnt();
  dma();
  fuzz();
  if (g_failed) {
    printf("AmdEvergreenVmCheckTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenVmCheckTest: all passed\n");
  return 0;
}
