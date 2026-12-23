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

// Host test of AmdAtomInterpreter (docs/Hardware/AMD/AtomBios.md 6.1, 8.5, 8.6): every opcode with synthetic tables, the alignment merge for
// all 32 (source alignment, selector) pairs worked out from the document's tables, the native-driver rules of 8.5.6, IIO programs, the PCI
// and system-I/O port modes, bounds, nesting, the watchdog, allocation failure at every index, and bit flips of a table's code.
// Single-threaded: links tests/KernelStubs.cpp and src/Kernel/Sync.cpp.
#include <stdio.h>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"

using namespace hardware::amd_atom;
using namespace amdatomtest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// The document's tables (8.5.2), written out again here so the test does not share them with the code.
constexpr uint32_t kDocMask[8] = {0xFFFFFFFF, 0x0000FFFF, 0x00FFFF00, 0xFFFF0000, 0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000};
constexpr uint32_t kDocShift[8] = {0, 0, 8, 16, 0, 8, 16, 24};
constexpr uint32_t kDstAlignDoc[8][4] = {{0, 0, 0, 0}, {1, 2, 3, 0}, {1, 2, 3, 0}, {1, 2, 3, 0}, {4, 5, 6, 7}, {4, 5, 6, 7}, {4, 5, 6, 7}, {4, 5, 6, 7}};

std::vector<uint8_t> le32(uint32_t v) { return {lo(v), hi(v), static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)}; }
std::vector<uint8_t> cat(std::initializer_list<std::vector<uint8_t>> parts) {
  std::vector<uint8_t> out;
  for (const auto& p : parts) out.insert(out.end(), p.begin(), p.end());
  return out;
}
// MOVE PS[idx] <- dword immediate
std::vector<uint8_t> move_ps_imm(uint8_t idx, uint32_t v) { return cat({{kMove + kDPs, attr(kSImm), idx}, le32(v)}); }

struct Rig {
  ImageBuilder builder;
  FakeAtomHost host;
  drivertest::FakeDriverTime time;
  drivertest::DmaArena arena{1u << 20};
  std::vector<uint8_t> image;
  AmdAtomImage atom;
  std::unique_ptr<AmdAtomInterpreter> interp;
  AmdAtomInterpreter::Config config;

  bool open() {
    image = builder.build();
    if (atom.open(ConstByteView(image.data(), image.size())) != AtomError::None) return false;
    interp = std::make_unique<AmdAtomInterpreter>(atom, host, time, arena);
    return interp->initialize(config) == AtomError::None;
  }
  AtomRun run(uint32_t table, std::vector<uint32_t>& ps) { return interp->execute(table, ArrayView<uint32_t>(ps.data(), ps.size())); }
};

// Runs one table (index 1) with `code` and a PS of `ps`; returns the result.
AtomRun run_code(const std::vector<uint8_t>& code, std::vector<uint32_t>& ps, uint8_t ws = 0, Rig* out = nullptr) {
  Rig local;
  Rig& rig = out ? *out : local;
  rig.builder.command(1, code, ws, static_cast<uint8_t>(ps.size() * 4));
  if (!rig.open()) return AtomRun{AtomError::NotOpen};
  return rig.run(1, ps);
}

void test_move_and_alignment() {
  // A full-dword immediate.
  std::vector<uint32_t> ps(2, 0);
  CHECK(run_code(cat({move_ps_imm(1, 0xDEADBEEF), {kEot}}), ps).ok());
  CHECK(ps[1] == 0xDEADBEEF);
  // Every (source alignment, selector) pair: PS[0] = 0x11223344 receives PS[1] = 0xA1B2C3D4.
  for (uint8_t a = 0; a < 8; ++a) {
    for (uint8_t sel = 0; sel < 4; ++sel) {
      std::vector<uint32_t> p = {0x11223344, 0xA1B2C3D4};
      CHECK(run_code({kMove + kDPs, attr(kSPs, a, sel), 0, 1, kEot}, p).ok());
      const uint32_t src = (0xA1B2C3D4 & kDocMask[a]) >> kDocShift[a];
      const uint32_t d = kDstAlignDoc[a][sel];
      const uint32_t expected = a == 0 ? src : (((src << kDocShift[d]) & kDocMask[d]) | (0x11223344 & ~kDocMask[d]));
      CHECK(p[0] == expected);
      CHECK(p[1] == 0xA1B2C3D4);
    }
  }
  // Immediates are sized by the source alignment and not masked: a word immediate moved into [31:16].
  ps = {0x11223344};
  CHECK(run_code({kMove + kDPs, attr(kSImm, 3, 2), 0, 0xCD, 0xAB, kEot}, ps).ok());
  CHECK(ps[0] == 0xABCD3344);
  ps = {0x11223344};
  CHECK(run_code({kMove + kDPs, attr(kSImm, 7, 3), 0, 0x99, kEot}, ps).ok());   // byte immediate into [31:24]
  CHECK(ps[0] == 0x99223344);
}

void test_register_destination() {
  // A dword MOVE into a register does not read it; a word MOVE reads it first and merges.
  Rig rig;
  rig.host.regs[0x1234] = 0xAAAA5555;
  std::vector<uint32_t> ps(1, 0);
  CHECK(run_code({kMove + kDReg, attr(kSImm), 0x34, 0x12, 1, 2, 3, 4,           // REG[0x1234] = 0x04030201
                  kMove + kDReg, attr(kSImm, 2, 1), 0x34, 0x12, 0xEF, 0xBE,      // [23:8] = 0xBEEF
                  kEot},
                 ps, 0, &rig)
            .ok());
  const std::vector<FakeAtomHost::Access> expected = {{'w', 0x1234, 0x04030201, 4}, {'r', 0x1234, 0x04030201, 4}, {'w', 0x1234, 0x04BEEF01, 4}};
  CHECK(rig.host.log == expected);
  // Index 0 (MM_INDEX) is written shifted left by 2; CLEAR of index 0 clears the whole register; SET_REG_BLOCK offsets every index.
  Rig r2;
  r2.host.regs[0] = 0xFFFFFFFF;
  CHECK(run_code({kMove + kDReg, attr(kSImm), 0, 0, 5, 0, 0, 0,               // REG[0] = 5 -> 20
                  kClear + kDReg, attr(0, 4, 0), 0, 0,                        // CLEAR REG[0] byte [7:0] -> whole register 0
                  kSetRegBlock, 0x00, 0x01, kMove + kDReg, attr(kSImm), 0x10, 0, 7, 0, 0, 0, kEot},
                 ps, 0, &r2)
            .ok());
  std::vector<FakeAtomHost::Access> w = r2.host.writes();
  CHECK(w.size() == 3 && w[0].index == 0 && w[0].value == 20 && w[1].index == 0 && w[1].value == 0 && w[2].index == 0x110 && w[2].value == 7);
}

void test_arithmetic() {
  std::vector<uint32_t> ps(2, 0);
  // AND, OR, ADD, SUB, XOR on WS[0], then copied out.
  CHECK(run_code({kMove + kDWs, attr(kSImm), 0, 0xF0, 0xF0, 0, 0, kAnd + kDWs, attr(kSImm), 0, 0x00, 0xFF, 0, 0,
                  kOr + kDWs, attr(kSImm), 0, 0x0F, 0, 0, 0, kAdd + kDWs, attr(kSImm), 0, 1, 0, 0, 0, kSub + kDWs, attr(kSImm), 0, 0x10, 0, 0, 0,
                  kXor + kDWs, attr(kSImm), 0, 0xFF, 0xFF, 0, 0, kMove + kDPs, attr(kSWs), 0, 0, kEot},
                 ps, 4)
            .ok());
  CHECK(ps[0] == 0x0FFF);
  // ADD wraps modulo 2^32, then the word alignment keeps only [15:0].
  ps = {0xFFFFFFFF, 0x1234FFFF};
  CHECK(run_code({kAdd + kDPs, attr(kSImm), 0, 2, 0, 0, 0, kAdd + kDPs, attr(kSImm, 1, 0), 1, 1, 0, kEot}, ps).ok());
  CHECK(ps[0] == 1 && ps[1] == 0x12340000);
  // MASK: dst = (dst & mask) | src, the mask an immediate of the source size.
  ps = {0x12345678, 0};
  CHECK(run_code(cat({{kMask + kDPs, attr(kSImm), 0}, le32(0xFFFF0000), le32(0x0000ABCD), {kEot}}), ps).ok());
  CHECK(ps[0] == 0x1234ABCD);
}

void test_shifts_and_clear() {
  // SHIFT_LEFT on [15:8] with a garbage selector: the destination slot is forced to the source slot.
  std::vector<uint32_t> ps = {0x11223344, 0x80000000, 0x12345678, 0xFFFFFFFF};
  CHECK(run_code({kShiftLeft + kDPs, attr(0, 5, 3), 0, 1, kShiftRight + kDPs, attr(0, 0, 2), 1, 31, kShiftLeft + kDPs, attr(0, 0, 0), 2, 40,
                  kClear + kDPs, attr(0, 6, 0), 3, kEot},
                 ps)
            .ok());
  CHECK(ps[0] == 0x11226644);
  CHECK(ps[1] == 1);
  CHECK(ps[2] == 0);           // a shift of 32 or more gives 0
  CHECK(ps[3] == 0xFF00FFFF);  // CLEAR of [23:16]
  // SHL/SHR (109-120) shift the full saved destination, then reduce: they differ from SHIFT_LEFT on a sub-dword slot.
  ps = {0x0000F0F0, 0x0000F0F0, 0xF0000000};
  CHECK(run_code({kShl + kDPs, attr(kSImm, 5, 1), 0, 4, kShiftLeft + kDPs, attr(0, 5, 1), 1, 4, kShr + kDPs, attr(kSImm, 0, 0), 2, 28, 0, 0, 0,
                  kEot},
                 ps)
            .ok());
  CHECK(ps[0] == 0x00000FF0);
  CHECK(ps[1] == 0x000000F0);
  CHECK(ps[2] == 0x0000000F);
}

void test_mul_div() {
  std::vector<uint32_t> ps(6, 0);
  ps[0] = 7;
  ps[1] = 43;
  CHECK(run_code({kMul + kDPs, attr(kSImm, 4), 0, 6, kMove + kDPs, attr(kSWs), 2, 0x40,            // 42
                  kDiv + kDPs, attr(kSImm, 4), 1, 5, kMove + kDPs, attr(kSWs), 3, 0x40, kMove + kDPs, attr(kSWs), 4, 0x41,   // 8, 3
                  kDiv + kDPs, attr(kSImm, 4), 1, 0, kMove + kDPs, attr(kSWs), 5, 0x40, kEot},      // by 0: 0
                 ps)
            .ok());
  CHECK(ps[0] == 7 && ps[1] == 43);   // the destination is never written
  CHECK(ps[2] == 42 && ps[3] == 8 && ps[4] == 3 && ps[5] == 0);
  ps = {0xFFFFFFFF, 0, 0, 0, 0, 0};
  CHECK(run_code(cat({{kMul32Ps, attr(kSImm), 0}, le32(0xFFFFFFFF),
                      {kMove + kDPs, attr(kSWs), 1, 0x40, kMove + kDPs, attr(kSWs), 2, 0x41,
                       kMove + kDWs, attr(kSImm), 0x41, 1, 0, 0, 0,                         // divmul[1] = 1
                       kDiv32Ps, attr(kSImm, 4), 3, 2,                                      // (1 << 32 | 0) / 2 with PS[3] = 0
                       kMove + kDPs, attr(kSWs), 4, 0x40, kMove + kDPs, attr(kSWs), 5, 0x41, kEot}}),
                 ps)
            .ok());
  CHECK(ps[1] == 1 && ps[2] == 0xFFFFFFFE);
  CHECK(ps[4] == 0x80000000 && ps[5] == 0);
  ps = {5, 0, 0};
  CHECK(run_code({kMove + kDWs, attr(kSImm, 4), 0x40, 9, kMul32Ws, attr(kSImm, 4), 0, 3, kDiv32Ws, attr(kSImm, 4), 0, 0,
                  kMove + kDPs, attr(kSWs), 1, 0x40, kMove + kDPs, attr(kSWs), 2, 0x41, kEot},
                 ps, 4)
            .ok());
  CHECK(ps[1] == 0 && ps[2] == 0);   // DIV32 by 0: both 0
}

// Builds: <prefix> Jcc T; MOVE PS1 <- 1; EOT; T: MOVE PS1 <- 2; EOT. Returns PS[1].
uint32_t branch(const std::vector<uint8_t>& prefix, uint8_t jump, std::vector<uint32_t> ps) {
  std::vector<uint8_t> code = prefix;
  const uint32_t target = 6 + static_cast<uint32_t>(code.size()) + 3 + 7 + 1;
  code.insert(code.end(), {jump, lo(target), hi(target)});
  const std::vector<uint8_t> tail = cat({move_ps_imm(1, 1), {kEot}, move_ps_imm(1, 2), {kEot}});
  code.insert(code.end(), tail.begin(), tail.end());
  ps.resize(2);
  const AtomRun run = run_code(code, ps);
  return run.ok() ? ps[1] : 0xBAD;
}

void test_compare_and_jumps() {
  const uint8_t jumps[7] = {kJump, kJumpEqual, kJumpBelow, kJumpAbove, kJumpBelowOrEqual, kJumpAboveOrEqual, kJumpNotEqual};
  // Taken (2) or not (1) for states Below (1 vs 2), Equal (2 vs 2), Above (3 vs 2), from 8.5.6's four-valued state.
  const uint32_t below[7] = {2, 1, 2, 1, 2, 1, 2}, equal[7] = {2, 2, 1, 1, 2, 2, 1}, above[7] = {2, 1, 1, 2, 1, 2, 2};
  for (int j = 0; j < 7; ++j) {
    const std::vector<uint8_t> cmp = {kCompare + kDPs, attr(kSImm, 4), 0, 2};
    CHECK(branch(cmp, jumps[j], {1}) == below[j]);
    CHECK(branch(cmp, jumps[j], {2}) == equal[j]);
    CHECK(branch(cmp, jumps[j], {3}) == above[j]);
  }
  // After TEST the state is Equal ((dst & src) == 0) or NotEqual: ordered jumps see neither Below nor Above.
  const uint32_t test_nonzero[7] = {2, 1, 1, 1, 1, 1, 2}, test_zero[7] = {2, 2, 1, 1, 2, 2, 1};
  for (int j = 0; j < 7; ++j) {
    const std::vector<uint8_t> above_then_test = {kCompare + kDPs, attr(kSImm, 4), 0, 0, kTest + kDPs, attr(kSImm, 4), 0, 1};
    CHECK(branch(above_then_test, jumps[j], {3}) == test_nonzero[j]);   // COMPARE said Above; TEST (3 & 1 != 0) replaces it with NotEqual
    CHECK(branch(above_then_test, jumps[j], {2}) == test_zero[j]);
  }
}

void test_switch() {
  // SWITCH PS0: case 1 -> T1, case 2 -> T2, default falls through.
  auto code_for = [](uint8_t align_bytes_attr, bool byte_cases) {
    std::vector<uint8_t> c = {kSwitch, align_bytes_attr, 0};
    const uint32_t list = 6 + 3 + 2 * (1 + (byte_cases ? 1 : 4) + 2) + 2;   // where the fall-through code starts
    const uint32_t t1 = list + 7 + 1, t2 = t1 + 7 + 1;
    for (uint32_t v = 1; v <= 2; ++v) {
      c.push_back(0x63);
      if (byte_cases) c.push_back(static_cast<uint8_t>(v));
      else c = cat({c, le32(v)});
      const uint32_t t = v == 1 ? t1 : t2;
      c.insert(c.end(), {lo(t), hi(t)});
    }
    c.insert(c.end(), {0x5A, 0x5A});
    return cat({c, move_ps_imm(1, 9), {kEot}, move_ps_imm(1, 11), {kEot}, move_ps_imm(1, 22), {kEot}});
  };
  for (uint32_t v = 1; v <= 3; ++v) {
    std::vector<uint32_t> ps = {v, 0};
    CHECK(run_code(code_for(attr(kSPs, 0), false), ps).ok());
    CHECK(ps[1] == (v == 1 ? 11u : v == 2 ? 22u : 9u));
    ps = {0x00000200 | v, 0};   // byte cases compare the [7:0] slot
    CHECK(run_code(code_for(attr(kSPs, 4), true), ps).ok());
    CHECK(ps[1] == (v == 1 ? 11u : v == 2 ? 22u : 9u));
  }
  std::vector<uint32_t> ps = {5, 0};
  const AtomRun bad = run_code({kSwitch, attr(kSPs, 4), 0, 0x63, 1, 0x10, 0x00, 0x00, kEot}, ps);
  CHECK(bad.error == AtomError::BadSwitchCase);
}

void test_data_block_and_id() {
  Rig rig;
  const uint32_t table = rig.builder.data(4, {0x11, 0x22, 0x33, 0x44, 0x55, 0x66});
  std::vector<uint32_t> ps(3, 0);
  const std::vector<uint8_t> code = {kSetDataBlock, 4, kMove + kDPs, attr(kSId), 0, 4, 0,          // u32 at table + 4
                                     kSetDataBlock, 255, kMove + kDPs, attr(kSId), 1, 6, 0,        // u32 at this command table + 6: the code
                                     kSetDataBlock, 0, kMove + kDPs, attr(kSId), 2, lo(table), hi(table), kEot};
  rig.builder.command(1, code, 0, 12);
  CHECK(rig.open());
  CHECK(rig.run(1, ps).ok());
  CHECK(ps[0] == 0x44332211);
  CHECK(ps[1] == (uint32_t{kSetDataBlock} | 4u << 8 | uint32_t{kMove + kDPs} << 16 | uint32_t{attr(kSId)} << 24));
  CHECK(ps[2] == (0x0Au | 1u << 16 | 1u << 24));   // the table header: size 10, frev 1, crev 1
  // An ID operand outside the image fails the table.
  Rig r2;
  std::vector<uint32_t> p2(1, 0);
  r2.builder.command(1, {kMove + kDPs, attr(kSId), 0, 0xFE, 0xFF, kEot}, 0, 4);
  CHECK(r2.open());
  CHECK(r2.run(1, p2).error == AtomError::BadRead);
}

void test_fb_and_ws() {
  Rig rig;
  rig.config.scratch_bytes = 16;
  std::vector<uint32_t> ps(2, 0);
  rig.builder.command(1, cat({{kSetFbBase, attr(kSImm, 4), 8}, {kMove + kDFb, attr(kSImm), 1}, le32(0xAABBCCDD),
                              {kMove + kDPs, attr(kSWs), 0, 0x46, kMove + kDPs, attr(kSFb), 1, 1, kEot}}),
                      0, 8);
  rig.builder.command(2, {kSetFbBase, attr(kSImm, 4), 8, kMove + kDPs, attr(kSFb), 0, 2, kEot}, 0, 8);   // dword at 16: one past the end
  rig.builder.command(3, cat({{kSetFbBase, attr(kSImm)}, le32(0xFFFFFFFC), {kMove + kDPs, attr(kSFb), 0, 1, kEot}}), 0, 8);   // no wrap
  CHECK(rig.open());
  CHECK(rig.run(1, ps).ok());
  CHECK(ps[0] == 8 && ps[1] == 0xAABBCCDD);
  {
    AmdAtomInterpreter::Session session(*rig.interp);
    ByteView s = session.scratch();
    CHECK(s.size() == 16 && s[12] == 0xDD && s[15] == 0xAA);
  }
  CHECK(rig.run(2, ps).error == AtomError::FbOutOfRange);
  CHECK(rig.run(3, ps).error == AtomError::FbOutOfRange);

  // WS specials (8.5.3).
  ps.assign(6, 0);
  CHECK(run_code({kMove + kDWs, attr(kSImm, 4), 0x43, 5, kMove + kDPs, attr(kSWs), 0, 0x44, kMove + kDPs, attr(kSWs), 1, 0x45,
                  kMove + kDWs, attr(kSImm, 4), 0x44, 9,                                     // read-only: ignored
                  kMove + kDPs, attr(kSWs), 2, 0x44, kMove + kDWs, attr(kSImm, 1), 0x47, 0x34, 0x12, kMove + kDPs, attr(kSWs), 3, 0x47,
                  kSetDataBlock, 255, kMove + kDPs, attr(kSWs), 4, 0x42, kMove + kDWs, attr(kSImm, 4), 0x48, 0x20, kMove + kDPs, attr(kSWs), 5, 0x48,
                  kEot},
                 ps)
            .ok());
  CHECK(ps[0] == 32 && ps[1] == ~32u && ps[2] == 32 && ps[3] == 0x1234 && ps[4] == ImageBuilder::kFirstTable && ps[5] == 0x20);

  // Workspace bounds: declared 5 bytes -> 2 dwords (bytes rule), or 5 dwords (Linux rule).
  ps.assign(1, 0);
  CHECK(run_code({kMove + kDWs, attr(kSImm, 4), 1, 1, kEot}, ps, 5).ok());
  CHECK(run_code({kMove + kDWs, attr(kSImm, 4), 2, 1, kEot}, ps, 5).error == AtomError::WsOutOfRange);
  Rig dw;
  dw.config.workspace_in_dwords = true;
  CHECK(run_code({kMove + kDWs, attr(kSImm, 4), 4, 1, kEot}, ps, 5, &dw).ok());
  Rig dw2;
  dw2.config.workspace_in_dwords = true;
  CHECK(run_code({kMove + kDWs, attr(kSImm, 4), 5, 1, kEot}, ps, 5, &dw2).error == AtomError::WsOutOfRange);
  // The workspace is zeroed on every entry.
  Rig z;
  z.builder.command(1, {kMove + kDPs, attr(kSWs), 0, 0, kMove + kDWs, attr(kSImm, 4), 0, 0x77, kEot}, 4, 4);
  CHECK(z.open());
  CHECK(z.run(1, ps).ok() && ps[0] == 0);
  CHECK(z.run(1, ps).ok() && ps[0] == 0);
  // PS bounds are in dwords.
  ps.assign(2, 0);
  CHECK(run_code({kMove + kDPs, attr(kSImm, 4), 2, 1, kEot}, ps).error == AtomError::PsOutOfRange);
  CHECK(run_code({kMove + kDPs, attr(kSPs), 0, 7, kEot}, ps).error == AtomError::PsOutOfRange);
}

void test_call_table() {
  Rig rig;
  // Table 1 (PS 8 bytes: shift 2) calls 2, whose PS[0] is the caller's PS[2]; table 3 is absent and skipped; table 4 fails.
  rig.builder.command(1, {kCallTable, 2, kCallTable, 3, kMove + kDPs, attr(kSImm, 4), 0, 1, kEot}, 0, 8);
  rig.builder.command(2, cat({move_ps_imm(0, 0x77), {kEot}}), 0, 4);
  rig.builder.command(5, {kCallTable, 4, kEot}, 0, 0);
  rig.builder.command(4, {kNop, 0}, 0, 0);
  rig.builder.command(6, {kCallTable, 6, kEot}, 4, 0);   // calls itself
  CHECK(rig.open());
  std::vector<uint32_t> ps(4, 0);
  CHECK(rig.run(1, ps).ok());
  CHECK(ps[0] == 1 && ps[2] == 0x77);
  const AtomRun failed = rig.run(5, ps);
  CHECK(failed.error == AtomError::InvalidOpcode && failed.table == 4);
  CHECK(failed.offset == rig.atom.command_table(4).offset + 7);
  const AtomRun deep = rig.run(6, ps);
  CHECK(deep.error == AtomError::TooDeep && deep.table == 6);
  // A PS window that starts past the caller's PS is empty: the callee's PS access fails.
  Rig r2;
  r2.builder.command(1, {kCallTable, 2, kEot}, 0, 16);
  r2.builder.command(2, cat({move_ps_imm(0, 1), {kEot}}), 0, 4);
  CHECK(r2.open());
  std::vector<uint32_t> small(2, 0);
  CHECK(r2.run(1, small).error == AtomError::PsOutOfRange);
  CHECK(r2.run(7, small).error == AtomError::TableMissing);
}

void test_iio() {
  Rig rig;
  // Read program for port 1 (id 1): CLEAR 32/0, MOVE_INDEX 16/0/0, WRITE 0x10, READ 0x11, END.
  // Write program (id 0x81): CLEAR 32/0, MOVE_INDEX 16/0/0, WRITE 0x10, MOVE_DATA 32/0/0, MOVE_ATTR 4/0/28, WRITE 0x11, END.
  rig.builder.data(data::kIndirectIOAccess, {1, 0x01, 4, 32, 0, 6, 16, 0, 0, 3, 0x10, 0, 2, 0x11, 0, 9, 0, 0,
                                             1, 0x81, 4, 32, 0, 6, 16, 0, 0, 3, 0x10, 0, 8, 32, 0, 0, 7, 4, 0, 28, 3, 0x11, 0, 9, 0, 0,
                                             1, 0x03, 1, 0x55, 9, 0, 0});   // read program for port 3 with a START inside its body: indexed, cannot run
  rig.host.reg_values[0x11] = {0xBEEF};
  rig.builder.command(1, {kSetAtiPort, 1, 0, kMove + kDPs, attr(kSReg), 0, 0x55, 0x00,                       // read REG 0x55 through port 1
                          kMove + kDWs, attr(kSImm, 4), 0x47, 0x0A,                                          // io_attr = 0xA
                          kMove + kDReg, attr(kSImm, 1), 0x66, 0x00, 0x34, 0x12,                             // a word write reads first
                          kSetAtiPort, 2, 0, kMove + kDReg, attr(kSImm), 0x01, 0, 1, 0, 0, 0,                // port 2 has no write program
                          kMove + kDPs, attr(kSReg), 1, 0x01, 0,                                             // ... nor a read program
                          kSetAtiPort, 0, 0, kMove + kDReg, attr(kSImm), 0x05, 0, 1, 0, 0, 0, kEot},
                      0, 8);
  rig.builder.command(2, {kSetAtiPort, 3, 0, kMove + kDPs, attr(kSReg), 0, 1, 0, kEot}, 0, 8);
  CHECK(rig.open());
  std::vector<uint32_t> ps(2, 0);
  CHECK(rig.run(1, ps).ok());
  CHECK(ps[0] == 0xBEEF);
  // The word write read REG 0x66 (index 0x10 <- 0x66, read 0x11 = 0xBEEF) and wrote the merged value with io_attr in bits 31:28.
  const std::vector<FakeAtomHost::Access> expected = {
      {'w', 0x10, 0x55, 4},   {'r', 0x11, 0xBEEF, 4}, {'w', 0x10, 0x66, 4}, {'r', 0x11, 0xBEEF, 4},
      {'w', 0x10, 0x66, 4},   {'w', 0x11, 0xA0001234 | (0xBEEF & 0xFFFF0000), 4}, {'w', 0x05, 1, 4}};
  CHECK(rig.host.log == expected);
  AtomEvents e = rig.interp->events();
  CHECK(e.iio_write_missing == 1 && e.iio_read_missing == 1 && e.iio_bad_program == 0);
  CHECK(rig.run(2, ps).ok());
  CHECK(ps[0] == 0);
  e = rig.interp->events();
  CHECK(e.iio_bad_program == 1);
}

void test_pci_and_sysio() {
  Rig rig;
  rig.host.config_present = true;
  for (uint32_t i = 0; i < 256; ++i) rig.host.config[i] = static_cast<uint8_t>(i);
  std::vector<uint32_t> ps(3, 0);
  // SET_PCI_PORT is one byte: the MOVE follows it directly. REG 4 -> config offset 16, width from the source alignment.
  CHECK(run_code({kSetPciPort, kMove + kDPs, attr(kSReg), 0, 4, 0,                       // 4 bytes at 16
                  kMove + kDPs, attr(kSReg, 4), 1, 4, 0,                                  // 1 byte at 16
                  kMove + kDReg, attr(kSImm, 1), 5, 0, 0xEF, 0xBE,                        // word write at 20: read 2, write 2
                  kSetSysioPort, kMove + kDPs, attr(kSReg), 2, 1, 0, kMove + kDReg, attr(kSImm), 1, 0, 5, 0, 0, 0, kEot},
                 ps, 0, &rig)
            .ok());
  CHECK(ps[0] == 0x13121110 && ps[1] == 0x10 && ps[2] == 0);
  CHECK(rig.host.config[20] == 0xEF && rig.host.config[21] == 0xBE && rig.host.config[22] == 22);
  const std::vector<FakeAtomHost::Access> expected = {{'c', 16, 0x13121110, 4}, {'c', 16, 0x10, 1}, {'c', 20, 0x1514, 2}, {'C', 20, 0xBEEF, 2}};
  CHECK(rig.host.log == expected);
  const AtomEvents e = rig.interp->events();
  CHECK(e.pci_port_selects == 1 && e.pci_accesses == 4 && e.sysio_port_selects == 1 && e.sysio_refused == 2 && e.pci_unavailable == 0);
  // No configuration space: reads 0, counted.
  Rig r2;
  CHECK(run_code({kSetPciPort, kMove + kDPs, attr(kSReg), 0, 4, 0, kEot}, ps, 0, &r2).ok());
  CHECK(ps[0] == 0 && r2.interp->events().pci_unavailable == 1);
}

void test_pll_mc() {
  Rig rig;
  std::vector<uint32_t> ps(2, 7);
  CHECK(run_code({kMove + kDPs, attr(kSPll), 0, 3, kMove + kDMc, attr(kSImm, 4), 2, 9, kEot}, ps, 0, &rig).ok());
  CHECK(ps[0] == 0);
  AtomEvents e = rig.interp->events();
  CHECK(e.pll_accesses == 1 && e.pll_unavailable == 1 && e.mc_accesses == 2 && e.mc_unavailable == 2);   // the byte MOVE read MC first
  Rig r2;
  r2.host.pll_present = r2.host.mc_present = true;
  r2.host.pll[3] = 0x55;
  r2.host.mc[2] = 0xAABBCCDD;
  CHECK(run_code({kMove + kDPs, attr(kSPll), 0, 3, kMove + kDMc, attr(kSImm, 4), 2, 9, kMove + kDPll, attr(kSMc), 4, 2, kEot}, ps, 0, &r2).ok());
  CHECK(ps[0] == 0x55 && r2.host.mc[2] == 0xAABBCC09 && r2.host.pll[4] == 0xAABBCC09);
  CHECK(r2.interp->events().pll_unavailable == 0);
}

void test_errors_and_misc() {
  std::vector<uint32_t> ps(1, 0);
  for (uint8_t op : {uint8_t{0}, uint8_t{127}, uint8_t{128}, uint8_t{200}, uint8_t{255}}) CHECK(run_code({op}, ps).error == AtomError::InvalidOpcode);
  for (uint8_t op : {uint8_t{kRepeat}, uint8_t{kBeep}, uint8_t{kSaveReg}, uint8_t{kRestoreReg}}) CHECK(run_code({op, kEot}, ps).error == AtomError::NotImplemented);
  CHECK(run_code({kNop, kNop}, ps).error == AtomError::BadRead);   // runs off the end of the image
  // CTB_DS skips its data; POST_CARD and DEBUG consume a byte each.
  Rig rig;
  CHECK(run_code(cat({{kCtbDs, 3, 0, 0xFF, 0xFF, 0xFF, kPostCard, 0x42, kDebug, 0x01}, move_ps_imm(0, 5), {kEot}}), ps, 0, &rig).ok());
  CHECK(ps[0] == 5);
  const AtomEvents e = rig.interp->events();
  CHECK(e.post_codes == 1 && e.last_post_code == 0x42 && e.debug_ops == 1);
  // Delays go through the time source.
  Rig d;
  CHECK(run_code({kDelayMs, 5, kDelayUs, 7, kEot}, ps, 0, &d).ok());
  CHECK(d.time.total_delay_us() == 5007);
  // Not set up.
  Rig n;
  n.builder.command(1, {kEot});
  n.image = n.builder.build();
  CHECK(n.atom.open(ConstByteView(n.image.data(), n.image.size())) == AtomError::None);
  AmdAtomInterpreter early(n.atom, n.host, n.time, n.arena);
  CHECK(early.execute(1, ArrayView<uint32_t>()).error == AtomError::NotOpen);
  AmdAtomInterpreter::Config bad;
  bad.scratch_bytes = 0;
  CHECK(early.initialize(bad) == AtomError::BadArgument);
  CHECK(early.initialize(AmdAtomInterpreter::Config()) == AtomError::None);
  CHECK(early.initialize(AmdAtomInterpreter::Config()) == AtomError::NotOpen);   // once only
  CHECK(early.execute(256, ArrayView<uint32_t>()).error == AtomError::BadArgument);
  AmdAtomImage closed;
  AmdAtomInterpreter none(closed, n.host, n.time, n.arena);
  CHECK(none.initialize(AmdAtomInterpreter::Config()) == AtomError::NotOpen);
}

void test_watchdog_and_budget() {
  // L: DELAY_MS 255; JUMP L. The same target for more than 20 s: Stuck.
  Rig rig;
  std::vector<uint32_t> ps(1, 0);
  const AtomRun run = run_code({kDelayMs, 255, kJump, 6, 0}, ps, 0, &rig);
  CHECK(run.error == AtomError::Stuck);
  CHECK(rig.time.total_delay_us() > 20'000'000 && rig.time.total_delay_us() < 20'600'000);
  // Two alternating targets defeat the watchdog; the operation budget ends the run.
  Rig b;
  b.config.max_operations = 1000;
  const AtomRun loop = run_code({kJump, 9, 0, kJump, 6, 0}, ps, 0, &b);
  CHECK(loop.error == AtomError::TooManyOperations);
  CHECK(loop.operations > 1000);
}

void test_allocation_failure() {
  for (uint32_t n = 0;; ++n) {
    Rig rig;
    rig.builder.command(1, {kEot});
    rig.image = rig.builder.build();
    CHECK(rig.atom.open(ConstByteView(rig.image.data(), rig.image.size())) == AtomError::None);
    const uint64_t before = rig.arena.live_heap_allocations();
    {
      AmdAtomInterpreter interp(rig.atom, rig.host, rig.time, rig.arena);
      rig.arena.fail_after(n);
      const AtomError e = interp.initialize(AmdAtomInterpreter::Config());
      rig.arena.clear_failures();
      if (e == AtomError::None) {
        CHECK(interp.execute(1, ArrayView<uint32_t>()).ok());
        CHECK(n >= 2);
        break;
      }
      CHECK(e == AtomError::OutOfMemory);
      CHECK(interp.execute(1, ArrayView<uint32_t>()).error == AtomError::NotOpen);
    }
    CHECK(rig.arena.live_heap_allocations() == before);
    if (n > 8) {
      CHECK(false);
      break;
    }
  }
}

// Every single-bit flip of a table's code: the interpreter never reads outside the image, PS, WS or scratch (ASan) and always ends.
void test_code_bit_flips() {
  ImageBuilder base;
  base.data(data::kIndirectIOAccess, {1, 0x01, 2, 0x11, 0, 9, 0, 0, 1, 0x81, 3, 0x11, 0, 9, 0, 0});
  const std::vector<uint8_t> code = {kSetAtiPort, 1, 0, kMove + kDPs, attr(kSReg), 0, 5, 0, kSetAtiPort, 0, 0, kSetFbBase, attr(kSImm, 4), 4,
                                     kMove + kDFb, attr(kSPs), 1, 0, kCompare + kDWs, attr(kSImm, 4), 0, 3, kJumpEqual, 40, 0,
                                     kSwitch, attr(kSPs, 4), 1, 0x63, 2, 40, 0, 0x5A, 0x5A, kCallTable, 2, kMul32Ws, attr(kSFb), 0, 1,
                                     kEot, kNop, kEot};
  const uint32_t at = base.command(1, code, 8, 8);
  base.command(2, cat({move_ps_imm(0, 1), {kEot}}), 0, 4);
  const std::vector<uint8_t> image = base.build();
  for (uint32_t bit = 0; bit < (6 + code.size()) * 8; ++bit) {
    std::vector<uint8_t> flipped = image;
    flipped[at + bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    AmdAtomImage atom;
    if (atom.open(ConstByteView(flipped.data(), flipped.size())) != AtomError::None) continue;
    FakeAtomHost host;
    drivertest::FakeDriverTime time;
    drivertest::DmaArena arena{1u << 20};
    AmdAtomInterpreter interp(atom, host, time, arena);
    AmdAtomInterpreter::Config config;
    config.scratch_bytes = 64;
    config.max_operations = 20000;
    CHECK(interp.initialize(config) == AtomError::None);
    std::vector<uint32_t> ps(2, 1);
    const AtomRun run = interp.execute(1, ArrayView<uint32_t>(ps.data(), ps.size()));
    CHECK(run.operations <= config.max_operations + 1);
  }
}

}  // namespace

int main() {
  test_move_and_alignment();
  test_register_destination();
  test_arithmetic();
  test_shifts_and_clear();
  test_mul_div();
  test_compare_and_jumps();
  test_switch();
  test_data_block_and_id();
  test_fb_and_ws();
  test_call_table();
  test_iio();
  test_pci_and_sysio();
  test_pll_mc();
  test_errors_and_misc();
  test_watchdog_and_budget();
  test_allocation_failure();
  test_code_bit_flips();
  if (g_failed) {
    printf("AmdAtomInterpreterTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdAtomInterpreterTest: all passed\n");
  return 0;
}
