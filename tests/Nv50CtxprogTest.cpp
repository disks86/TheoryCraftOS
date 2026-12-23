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

// The context program and context image of docs/Hardware/Nvidia/NV50Tesla.md 8.1 and NV50Tesla.Context.md:
// - the skeleton of the generate block, word by word as worked out by hand from the encoding table (flags, states, branch targets);
// - a small reader of the uploaded program written from the 8.1 table alone (LOAD_SR, SET_CONTEXT_POINTER, CTX), which finds where the
//   hardware would put each saved register, so that the initial values are checked at the position the program really uses;
// - the transfer areas: SET_XFER_POINTER / SEEK operands against the image size, 64-word alignment, the strand interleave;
// - per-chip and per-unit-mask differences (TPs, ROPs, MPs, GDDR5, NVA3F register bases);
// - every chip with several unit masks: valid, at most 512 words, no placeholder;
// - the failure paths of the builder (too long, unresolved branch, bad operands, a value outside its run, a short image).
#include <map>
#include <vector>
#include "FakeNv50Check.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Ctxprog.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Gr.hpp"

using namespace hardware::nv_nv50;
using E = Nv50CtxError;

namespace {

// Typical unit masks: TPs 15:0, ROPs 23:16, MPs 27:24.
constexpr uint32_t kG80Full = 0x033f00ff;    // 8 TPs, 6 ROPs, 2 MPs
constexpr uint32_t kGt200Full = 0x070f03ff;  // 10 TPs, 4 ROP groups, 3 MPs

struct Program {
  Nv50Ctxprog words;
  std::vector<uint32_t> image;
  uint32_t image_words = 0;
};

Program build(uint16_t chipset, uint32_t units, bool gddr5 = false) {
  Program p;
  const Nv50Chip c = nv50test::chip(chipset);
  CHECK(nv50_ctxprog_generate(c, units, gddr5, &p.words) == E::None);
  p.image.assign(p.words.image_words, 0xdeadbeef);
  CHECK(nv50_ctxvals_fill(c, units, gddr5, ArrayView<uint32_t>(p.image.data(), p.image.size()), &p.image_words) == E::None);
  CHECK(p.image_words == p.words.image_words);
  return p;
}

// Reads the program as the hardware would (8.1): LOAD_SR loads the scratch register, SET_CONTEXT_POINTER moves the position to it, CTX
// transfers n registers (n = 0: the scratch register's count) at the position and advances it. Returns register -> image word.
std::map<uint32_t, uint32_t> saved_registers(const Nv50Ctxprog& p) {
  std::map<uint32_t, uint32_t> where;
  uint32_t sr = 0, position = 0;
  for (uint32_t i = 0; i < p.count; ++i) {
    const uint32_t w = p.words[i];
    if ((w & 0x00f00000) == 0x00200000) {
      sr = w & 0xfffff;
    } else if (w == 0x00600006) {
      position = sr;
    } else if ((w & 0x00f00000) == 0x00100000) {
      uint32_t n = (w >> 16) & 0xf;
      if (n == 0) n = sr;
      const uint32_t reg = 0x400000 + ((w & 0xffff) << 2);
      for (uint32_t k = 0; k < n; ++k) where[reg + 4 * k] = position + k;
      position += n;
    }
  }
  return where;
}

uint32_t saved_value(const Program& p, uint32_t reg) {
  const auto where = saved_registers(p.words);
  const auto it = where.find(reg);
  if (it == where.end()) {
    printf("register 0x%x not saved by the program\n", reg);
    ++nv50test::g_failed;
    return 0xffffffff;
  }
  return p.image[it->second];
}

bool saved(const Program& p, uint32_t reg) { return saved_registers(p.words).count(reg) != 0; }

struct Area {
  uint32_t offset = 0, size = 0;
};
// The two transfer areas: LOAD_SR offset, SET_XFER_POINTER, LOAD_SR size, SEEK_n, XFER_n.
bool areas(const Nv50Ctxprog& p, Area* one, Area* two, uint32_t* trailing_base) {
  int found = 0;
  for (uint32_t i = 0; i + 4 < p.count; ++i) {
    if (p.words[i + 1] != 0x00600007 || (p.words[i] & 0x00f00000) != 0x00200000) continue;
    const uint32_t seek = p.words[i + 3];
    if (seek == 0x00c000ff && p.words[i + 4] == 0x008000ff && (p.words[i + 2] & 0x00f00000) == 0x00200000) {
      if (found == 0) {
        one->offset = p.words[i] & 0xfffff;
        one->size = p.words[i + 2] & 0xfffff;
      } else {
        *trailing_base = p.words[i] & 0xfffff;   // the save of area 1 after a load, seek point 4
        if ((p.words[i + 2] & 0xfffff) != 4) return false;
      }
      ++found;
    } else if (seek == 0x00c800ff && p.words[i + 4] == 0x008800ff) {
      two->offset = p.words[i] & 0xfffff;
      two->size = p.words[i + 2] & 0xfffff;
      ++found;
    }
  }
  return found == 3;
}

void skeleton() {
  const Program p = build(0x50, kG80Full);
  const uint32_t* w = p.words.words;
  // generate, as encoded by hand from the 8.1 table: labels cp_check_load = 4, cp_setup_auto_load = 7, cp_setup_load = 12,
  // cp_setup_save = 18, cp_swap_state = 24.
  const uint32_t head[] = {
      0x0070009c,               // set STATE (0x1c), RUNNING (1)
      0x0070008e,               // set XFER_SWITCH (0x0e), ENABLE
      0x00400044 | (18u << 8),  // bra AUTO_SAVE, PENDING, cp_setup_save
      0x00400005 | (18u << 8),  // bra USER_SAVE, PENDING, cp_setup_save
      0x00400045 | (7u << 8),   // cp_check_load: bra AUTO_LOAD, PENDING, cp_setup_auto_load
      0x00400006 | (12u << 8),  // bra USER_LOAD, PENDING, cp_setup_load
      0,                        // bra ALWAYS, TRUE, cp_prepare_exit (checked below)
      0x0090ffff, 0x0091ffff, 0x00600009, 0x00600005,   // DISABLE1, DISABLE2, ENABLE, NEXT_TO_SWAP
      0x00700081,               // set UNK01, SET
      0x00600004,               // cp_setup_load: NEWCTX
      0x0050004a,               // wait NEWCTX, BUSY (0: no bit 7)
      0x0070001d,               // set UNK1D, CLEAR
      0x00700000,               // set SWAP_DIRECTION, LOAD
      0,                        // bra UNK0B, SET, cp_prepare_exit (below)
      0x0040004d | (24u << 8),  // bra ALWAYS, TRUE, cp_swap_state
      0x0070009d,               // cp_setup_save: set UNK1D, SET
      0x00500040,               // wait STATUS, BUSY (0)
      0x005000cf,               // wait INTR, PENDING (1: bit 7)
      0x004000c0 | (18u << 8),  // bra STATUS, BUSY, cp_setup_save: branch on clear
      0x00700081,               // set UNK01, SET
      0x00700080,               // set SWAP_DIRECTION, SAVE
      0x00700083,               // cp_swap_state: set UNK03, SET
      0x00200001, 0x00600006,   // pos 1
      0x0011020a,               // CTX 0x400828, 1 word
      0x00200040, 0x00600006,   // pos 0x40
      0x00170202,               // CTX 0x400808, 7 words
      0x00200032, 0x0010020d,   // 0x32 words from 0x400834: LOAD_SR then CTX with n = 0
  };
  for (uint32_t i = 0; i < sizeof(head) / sizeof(head[0]); ++i)
    if (head[i] != 0) CHECK(w[i] == head[i]);
  // The exit: cp_prepare_exit clears UNK01, UNK03, UNK1D, branches over NEXT_TO_CURRENT on a user save, then cp_exit.
  const uint32_t n = p.words.count;
  CHECK(w[n - 1] == 0x0060000c);   // END
  CHECK(w[n - 2] == 0x0070001c);   // set STATE, STOPPED
  CHECK(w[n - 3] == 0x0070000e);   // set XFER_SWITCH, DISABLE
  CHECK(w[n - 4] == 0x00700006);   // set USER_LOAD, NOT_PENDING
  CHECK(w[n - 5] == 0x00700005);   // cp_exit: set USER_SAVE, NOT_PENDING
  CHECK(w[n - 6] == 0x0060000d);   // NEXT_TO_CURRENT
  CHECK(w[n - 7] == (0x00400005 | ((n - 5) << 8)));   // bra USER_SAVE, PENDING, cp_exit
  CHECK(w[n - 8] == 0x0070001d && w[n - 9] == 0x00700003 && w[n - 10] == 0x00700001);
  const uint32_t prepare_exit = n - 10;
  CHECK(w[6] == (0x0040004d | (prepare_exit << 8)));
  CHECK(w[16] == (0x0040000b | (prepare_exit << 8)));   // bra UNK0B, SET: no clear bit
  // Before it: the trailing save of area 1 (UNK20, direction save, area base, seek 4, XFER_1, wait XFER busy) after the branch back.
  CHECK(w[prepare_exit - 1] == 0x005000cb);   // wait XFER, BUSY (1)
  CHECK(w[prepare_exit - 2] == 0x008000ff && w[prepare_exit - 3] == 0x00c000ff && w[prepare_exit - 4] == 0x00200004);
  CHECK(w[prepare_exit - 5] == 0x00600007);
  CHECK(w[prepare_exit - 7] == 0x00700080 && w[prepare_exit - 8] == 0x007000a0);   // set SWAP_DIRECTION SAVE; set UNK20, SET
  CHECK(w[prepare_exit - 9] == (0x00400000 | (4u << 8)));   // bra SWAP_DIRECTION, SAVE, cp_check_load (flag 0, state 1)
  CHECK(nv50_ctxprog_valid(ArrayView<const uint32_t>(w, n)));
}

void mmio_values() {
  {   // G80: DISPATCH defaults, chip-specific 0x400834.. values, the word-1 copy of 0x400828.
    const Program p = build(0x50, kG80Full);
    CHECK(saved_registers(p.words).at(0x400828) == 1);
    CHECK(saved_registers(p.words).at(0x400808) == 0x40);
    CHECK(saved_value(p, 0x400814) == 0x30);
    CHECK(saved_value(p, 0x400834) == 0xff400040);
    CHECK(saved_value(p, 0x400840) == 0xffe806a8);
    CHECK(saved_value(p, 0x400844) == 2);
    CHECK(saved_value(p, 0x400810) == 0);
    CHECK(saved_value(p, 0x401c00) == 0x0001005f);
    CHECK(saved_value(p, 0x40142c) == 0x0001fd87);
    CHECK(saved_value(p, 0x402800) == 6);
    CHECK(!saved(p, 0x400b00));     // GT200 and later only
    CHECK(saved(p, 0x400908 + 4 * 10) && !saved(p, 0x400908 + 4 * 11));   // 0xb words on G80
    // ddata at 0x405400: UNK0F90, UNK135C, SRC_TILE_MODE_Z, SRC_TILE_MODE_Y = 2, SRC_LINEAR = 1.
    CHECK(saved_value(p, 0x40540c) == 2);
    CHECK(saved_value(p, 0x405410) == 1);
    CHECK(!saved(p, 0x404800));
    // Per-ROP groups 0-5 (0x407000 + i << 8), per-TP state at 0x408000 + (i << 12) + 0xc00 for TPs 0-7.
    for (uint32_t i = 0; i < 6; ++i) CHECK(saved_value(p, 0x407000 + (i << 8)) == 0x1b74f820);
    CHECK(!saved(p, 0x407600));
    for (uint32_t i = 0; i < 8; ++i) CHECK(saved_value(p, 0x408c00 + (i << 12)) == 0x0000ff0a);
    CHECK(saved_value(p, 0x408200 + 0x1c) == 0x00080000);   // TP0 MP0 +0x1c on G80
    CHECK(saved_value(p, 0x408280 + 0x48) == 0x40);         // TP0 MP1 +0x48
  }
  {   // Unit mask: TP 1 and ROP 2 and MP 1 absent.
    const Program p = build(0x84, 0x013b00fd);
    CHECK(!saved(p, 0x409c00));
    CHECK(saved(p, 0x408c00) && saved(p, 0x40ac00));
    CHECK(!saved(p, 0x407200));
    CHECK(saved_value(p, 0x407300) == 0x3b74f821);
    CHECK(saved(p, 0x408200) && !saved(p, 0x408280));   // MP 1 of TP 0
    CHECK(saved_value(p, 0x408200 + 0x1c) == 0x00880000);
    CHECK(saved_value(p, 0x407014) == 0x1f);
  }
  {   // GT215 (NVA3F): ddata at 0x404800, 0x400894, 0x400b10 values, GDDR5 choice of 0x407d08, TP stride 0x800.
    const Program p = build(0xa3, kGt200Full, false);
    CHECK(saved_value(p, 0x400894) == 0x1000);
    CHECK(saved_value(p, 0x400b10) == 0x0001629d);
    CHECK(saved_value(p, 0x40480c) == 2);
    CHECK(!saved(p, 0x405400));
    CHECK(saved_value(p, 0x407d08) == 0x003d0040);
    CHECK(saved_value(p, 0x401c00) == 0x142500df);
    for (uint32_t i = 0; i < 10; ++i) CHECK(saved_value(p, 0x408080 + (i << 11)) == 0x0000ff0a);
    CHECK(saved(p, 0x408100 + (2u << 7)) && !saved(p, 0x408100 + (3u << 7)));   // MPs 0-2 of TP 0
    CHECK(saved(p, 0x40836c));   // GT215 only
    CHECK(saved_value(p, 0x408304) == 0x05127070);
    const Program g5 = build(0xa3, kGt200Full, true);
    CHECK(saved_value(g5, 0x407d08) == 0x003c0040);
    CHECK(g5.words.image_words == p.words.image_words);
  }
  {   // GT218 0xa5 quirks, G98 0x407d08.
    const Program p = build(0xa5, 0x01030003);
    CHECK(saved_value(p, 0x407000) == 0x7b74f821);
    CHECK(saved_value(p, 0x407014) == 0x1ff);
    CHECK(saved_value(p, 0x408700) == 0x6cf7f007);
    const Program g98 = build(0x98, 0x01010001);
    CHECK(saved_value(g98, 0x407d08) == 0x00380040);
    CHECK(saved_value(g98, 0x406818) == 0x00000f80);
  }
}

void transfer_areas() {
  for (const uint16_t chipset : nv50test::kChipsets) {
    const uint32_t units = chipset >= 0xa0 ? kGt200Full : kG80Full;
    const Program p = build(chipset, units);
    Area one, two;
    uint32_t trailing = 0;
    CHECK(areas(p.words, &one, &two, &trailing));
    CHECK(one.offset % 0x40 == 0 && two.offset % 0x40 == 0);
    CHECK(trailing == one.offset);
    const uint32_t end_one = (one.offset + one.size * 8 + 0x3f) & ~0x3fu;
    CHECK(two.offset == end_one);
    CHECK(p.words.image_words == ((two.offset + two.size * 8 + 0x3f) & ~0x3fu) + 0x400);
    // The MMIO area lies below area 1.
    uint32_t mmio_end = 0;
    for (const auto& [reg, word] : saved_registers(p.words)) mmio_end = word + 1 > mmio_end ? word + 1 : mmio_end;
    CHECK(mmio_end <= one.offset && one.offset - mmio_end < 0x40);
    // Area 2 strand 0 begins with FP_INTERPOLANT_CTRL; TP 0's MPC state follows in the same strand (second X: 0x80 at row 2).
    CHECK(p.image[two.offset] == 0x08100c12);
    CHECK(p.image[two.offset + 8 * 2] == 0x80);
    CHECK(p.image[two.offset + 8 * 3] == 0x80007004);
    // The pad is zero.
    bool pad_zero = true;
    for (uint32_t i = p.image_words - 0x400; i < p.image_words; ++i) pad_zero &= p.image[i] == 0;
    CHECK(pad_zero);
  }
  {   // G80: area 2 strand i holds TP i; strand 1 starts with TP 1's first word (0), then 0x80 at row 1.
    const Program p = build(0x50, kG80Full);
    Area one, two;
    uint32_t trailing = 0;
    CHECK(areas(p.words, &one, &two, &trailing));
    CHECK(p.image[two.offset + 1 + 8 * 1] == 0x80);
    CHECK(p.image[two.offset + 1] == 0);
    // Without TPs 1-7 strands 1-7 of area 2 are empty: the area is as long as strand 0 alone.
    const Program one_tp = build(0x50, 0x03010001);
    Area a1, a2;
    CHECK(areas(one_tp.words, &a1, &a2, &trailing));
    CHECK(a2.size == two.size);
    CHECK(one_tp.image[a2.offset + 1 + 8] == 0);
    CHECK(one_tp.words.image_words < p.words.image_words);
  }
}

void every_chip() {
  const uint32_t masks[] = {0x033f00ff, 0x01010001, 0x070f03ff, 0x0f0f0303, 0x01ff0201, 0x00000000};
  for (const uint16_t chipset : nv50test::kChipsets) {
    const Nv50Chip c = nv50test::chip(chipset);
    for (const uint32_t units : masks) {
      for (const bool gddr5 : {false, true}) {
        Nv50Ctxprog p;
        CHECK(nv50_ctxprog_generate(c, units, gddr5, &p) == E::None);
        CHECK(p.count > 60 && p.count <= 512);
        CHECK(nv50_ctxprog_valid(ArrayView<const uint32_t>(p.words, p.count)));
        CHECK(p.image_words % 0x40 == 0);
        bool no_placeholder = true;
        for (uint32_t i = 0; i < p.count; ++i) no_placeholder &= (p.words[i] >> 24) == 0;
        CHECK(no_placeholder);
        std::vector<uint32_t> image(p.image_words);
        uint32_t used = 0;
        CHECK(nv50_ctxvals_fill(c, units, gddr5, ArrayView<uint32_t>(image.data(), image.size()), &used) == E::None);
        CHECK(used == p.image_words);
      }
    }
  }
}

void failures() {
  const Nv50Chip g80 = nv50test::chip(0x50);
  {   // Image one word short, and an empty one.
    Nv50Ctxprog p;
    CHECK(nv50_ctxprog_generate(g80, kG80Full, false, &p) == E::None);
    std::vector<uint32_t> image(p.image_words - 1);
    CHECK(nv50_ctxvals_fill(g80, kG80Full, false, ArrayView<uint32_t>(image.data(), image.size()), nullptr) == E::ImageTooSmall);
    CHECK(nv50_ctxvals_fill(g80, kG80Full, false, ArrayView<uint32_t>(), nullptr) == E::ImageTooSmall);
  }
  {   // Not a described chip.
    Nv50Chip none;
    Nv50Ctxprog p;
    CHECK(nv50_ctxprog_generate(none, kG80Full, false, &p) == E::Unsupported);
    uint32_t image[4];
    CHECK(nv50_ctxvals_fill(none, kG80Full, false, ArrayView<uint32_t>(image), nullptr) == E::Unsupported);
  }
  uint32_t words[kCpMaxWords + 8] = {};
  const ArrayView<uint32_t> out(words);
  {   // More than 512 words.
    Nv50CtxBuilder b(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    for (uint32_t i = 0; i < 513; ++i) b.prog_out(0x0060000c);
    CHECK(b.finish() == E::ProgramTooLong);
    CHECK(b.words() == 512);
  }
  {   // A forward branch whose label never comes; then one that is patched.
    Nv50CtxBuilder b(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    b.prog_bra(0x4d, 1, 3);
    CHECK(words[0] == (0xff000000 | 0x0040004d));
    CHECK(b.finish() == E::UnresolvedBranch);
    Nv50CtxBuilder c(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    c.prog_bra(0x40, 0, 2);
    c.prog_bra(0x4d, 1, 2);
    c.prog_out(0x0060000c);
    c.prog_label(2);
    c.prog_bra(0x4d, 1, 2);   // backward
    CHECK(c.finish() == E::None);
    CHECK(words[0] == (0x004000c0 | (3u << 8)) && words[1] == (0x0040004d | (3u << 8)) && words[3] == (0x0040004d | (3u << 8)));
  }
  {   // Operands: 21-bit LOAD_SR, register outside PGRAPH, a bad label, a long MMIO run.
    Nv50CtxBuilder b(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    b.prog_lsr(1u << 20);
    CHECK(b.finish() == E::BadOperand);
    Nv50CtxBuilder c(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    c.mmio(0x3ffffc, 1);
    CHECK(c.finish() == E::BadOperand);
    Nv50CtxBuilder d(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    d.mmio(0x400002, 1);
    CHECK(d.finish() == E::BadOperand);
    Nv50CtxBuilder e(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    e.prog_bra(0x4d, 1, Nv50CtxBuilder::kMaxLabels);
    CHECK(e.finish() == E::BadOperand);
    Nv50CtxBuilder f(Nv50CtxBuilder::Mode::Program, 0x50, 0, false, out);
    f.mmio(0x400100, 16);
    CHECK(words[0] == 0x00200010 && words[1] == 0x00100040);
    f.mmio(0x400200, 15);
    CHECK(words[2] == (0x00100000 | (15u << 16) | 0x80));
    CHECK(f.finish() == E::None && f.pos == 31);
  }
  {   // A DEF outside the run declared last, before and after it, and unaligned.
    uint32_t image[64] = {};
    for (const uint32_t reg : {0x4007fcu, 0x40080cu, 0x400801u}) {
      Nv50CtxBuilder b(Nv50CtxBuilder::Mode::Values, 0x50, 0, false, ArrayView<uint32_t>(image));
      b.mmio(0x400800, 3);
      b.def(reg, 1);
      CHECK(b.finish() == E::BadDefine);
    }
    Nv50CtxBuilder ok(Nv50CtxBuilder::Mode::Values, 0x50, 0, false, ArrayView<uint32_t>(image));
    ok.pos = 5;
    ok.mmio(0x400800, 3);
    ok.def(0x400808, 7);
    ok.ddata(2, 9);
    ok.begin_area(0x10);
    ok.strand(3);
    ok.xfer(2, 4);
    CHECK(ok.finish() == E::None);
    CHECK(image[7] == 7 && image[8] == 9 && image[9] == 9 && image[0x13] == 4 && image[0x1b] == 4 && ok.area_size == 2);
  }
}

}  // namespace

int main() {
  skeleton();
  mmio_values();
  transfer_areas();
  every_chip();
  failures();
  return nv50test::report("Nv50CtxprogTest");
}
