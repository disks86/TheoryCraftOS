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

// The ring sequences of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10, dword by dword, as the document writes them.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::BatchMode;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kScratch = 0x00010000;     // GT scratch page
constexpr uint32_t kStatus = 0x00020000;      // a status page

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device\n");
  return v;
}

struct Buffer {
  uint32_t space[512] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  std::vector<uint32_t> words() const { return std::vector<uint32_t>(space, space + w.count()); }
};

// Render "flush" bits of section 10: CS stall | write immediate | GGTT | RT flush | depth flush | DC flush | flush enable.
constexpr uint32_t kFlush = (1u << 20) | (1u << 14) | (1u << 24) | (1u << 12) | (1u << 0) | (1u << 5) | (1u << 7);
// Render "invalidate" bits: CS stall | write immediate | GGTT | TLB | instruction, texture, VF, constant, state | media state clear.
constexpr uint32_t kInvalidate = (1u << 20) | (1u << 14) | (1u << 24) | (1u << 18) | (1u << 11) | (1u << 10) | (1u << 4) | (1u << 3) |
                                 (1u << 2) | (1u << 16);

void test_render_flushes() {
  IntelGen7Commands c(variant(0x0166), kScratch);
  Buffer f;
  CHECK(c.flush(f.w, Engine::Render) == MemStatus::Ok);
  CHECK(f.words() == (std::vector<uint32_t>{0x7a000002, kFlush, kScratch + 128, 0}));
  Buffer i;
  CHECK(c.invalidate(i.w, Engine::Render) == MemStatus::Ok);
  CHECK(i.words() == (std::vector<uint32_t>{0x7a000002, (1u << 20) | (1u << 1), 0, 0, 0x7a000002, kInvalidate, kScratch + 128, 0}));
  Buffer b;
  CHECK(c.flush_and_invalidate(b.w, Engine::Render) == MemStatus::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7a000002, (1u << 20) | (1u << 1), 0, 0, 0x7a000002, kFlush | kInvalidate, kScratch + 128, 0}));
}

void test_other_flushes() {
  IntelGen7Commands c(variant(0x0412), kScratch);
  const uint32_t base = 0x13000001 | (1u << 21) | (1u << 14);
  for (Engine e : {Engine::Video, Engine::Blitter, Engine::VideoEnhance}) {
    Buffer f;
    CHECK(c.flush(f.w, e) == MemStatus::Ok);
    CHECK(f.words() == (std::vector<uint32_t>{base, 0x200 | 4, 0, 0}));
    Buffer i;
    CHECK(c.invalidate(i.w, e) == MemStatus::Ok);
    const uint32_t dw0 = base | (1u << 18) | (e == Engine::Video ? (1u << 7) : 0u);
    CHECK(i.words() == (std::vector<uint32_t>{dw0, 0x200 | 4, 0, 0}));
  }
  // Ivy Bridge and Bay Trail have no video enhancement engine.
  IntelGen7Commands ivb(variant(0x0166), kScratch);
  Buffer x;
  CHECK(ivb.flush(x.w, Engine::VideoEnhance) == MemStatus::BadArgument && x.w.count() == 0);
  CHECK(ivb.breadcrumb(x.w, Engine::VideoEnhance, kStatus, 1) == MemStatus::BadArgument);
  CHECK(ivb.switch_address_space(x.w, Engine::VideoEnhance, 0) == MemStatus::BadArgument);
  CHECK(!has_engine(variant(0x0f31), Engine::VideoEnhance) && has_engine(variant(0x0a16), Engine::VideoEnhance));
  CHECK(engine_base(Engine::Video) == 0x12000 && engine_base(Engine::Blitter) == 0x22000 && engine_base(Engine::VideoEnhance) == 0x1a000);
}

void test_breadcrumbs() {
  IntelGen7Commands c(variant(0x0166), kScratch);
  Buffer r;
  CHECK(c.breadcrumb(r.w, Engine::Render, kStatus, 0x1234) == MemStatus::Ok);
  CHECK(r.words() == (std::vector<uint32_t>{0x7a000002, kFlush, kStatus + 0x100, 0x1234, 0x01000000, 0}));
  CHECK(r.w.count() == IntelGen7Commands::breadcrumb_dwords(Engine::Render));

  Buffer v;
  CHECK(c.breadcrumb(v.w, Engine::Blitter, kStatus, 77) == MemStatus::Ok);
  std::vector<uint32_t> want = {0x13000001 | (1u << 18) | (1u << 14) | (1u << 21), 0x100 | 4, 77};
  for (uint32_t i = 0; i < 32; ++i) {
    want.push_back(0x10800001);
    want.push_back(0x100);
    want.push_back(77);
  }
  for (uint32_t d : {0x13000001u, 0u, 0u, 0x01000000u, 0u}) want.push_back(d);
  CHECK(v.words() == want);
  CHECK(v.w.count() == IntelGen7Commands::breadcrumb_dwords(Engine::Blitter) && v.w.count() % 2 == 0);

  Buffer bad;
  CHECK(c.breadcrumb(bad.w, Engine::Render, kStatus + 4, 1) == MemStatus::BadArgument && bad.w.count() == 0);
  // No room: nothing written.
  uint32_t small[100] = {};
  IntelMemCommandWriter sw{ArrayView<uint32_t>(small)};
  CHECK(c.breadcrumb(sw, Engine::Video, kStatus, 1) == MemStatus::NoSpace && sw.count() == 0 && sw.ok());
}

void test_batches() {
  IntelGen7Commands ivb(variant(0x0166), kScratch), byt(variant(0x0f31), kScratch), hsw(variant(0x0412), kScratch);
  Buffer a;
  CHECK(ivb.batch_start(a.w, 0x40000, BatchMode::User) == MemStatus::Ok);
  CHECK(byt.batch_start(a.w, 0x40000, BatchMode::User) == MemStatus::Ok);
  CHECK(hsw.batch_start(a.w, 0x40000, BatchMode::User) == MemStatus::Ok);
  CHECK(ivb.batch_start(a.w, 0x8000, BatchMode::Privileged) == MemStatus::Ok);
  CHECK(hsw.batch_start(a.w, 0x8000, BatchMode::Privileged) == MemStatus::Ok);
  CHECK(a.words() == (std::vector<uint32_t>{0x18800100, 0x40000, 0x18800100, 0x40000, 0x18802100, 0x40000, 0x18800000, 0x8000, 0x18800000,
                                            0x8000}));
  CHECK(ivb.batch_start(a.w, 0x8002, BatchMode::User) == MemStatus::BadArgument);

  Buffer e;
  CHECK(ivb.batch_end(e.w) == MemStatus::Ok && e.words() == (std::vector<uint32_t>{0x05000000, 0}));
  Buffer o;
  CHECK(o.w.emit(0x12345678));
  CHECK(ivb.batch_end(o.w) == MemStatus::Ok && o.words() == (std::vector<uint32_t>{0x12345678, 0x05000000}));
  uint32_t one[1] = {};
  IntelMemCommandWriter ow{ArrayView<uint32_t>(one)};
  CHECK(ivb.batch_end(ow) == MemStatus::NoSpace && ow.count() == 0);
}

void test_address_space_switch() {
  IntelGen7Commands c(variant(0x0166), kScratch);
  CHECK(pp_dir_for_slot(0x1000) == (0x4000u << 10) && (pp_dir_for_slot(16) & 0xffff) == 0);
  const uint32_t dir = pp_dir_for_slot(0x7fe00);
  Buffer r;
  CHECK(c.switch_address_space(r.w, Engine::Render, dir) == MemStatus::Ok);
  std::vector<uint32_t> want = {0x7a000002, kFlush, kScratch + 128, 0,
                                0x11000001, 0x2220, 0xffffffff,
                                0x11000001, 0x2228, dir,
                                0x12400001, 0x2228, kScratch,
                                0x11000001, 0x20c0, 0x02000200,
                                0x7a000002, kFlush, kScratch + 128, 0,
                                0x7a000002, (1u << 20) | (1u << 1), 0, 0, 0x7a000002, kInvalidate, kScratch + 128, 0};
  CHECK(r.words() == want);

  Buffer v;
  CHECK(c.switch_address_space(v.w, Engine::Video, dir) == MemStatus::Ok);
  const uint32_t fl = 0x13000001 | (1u << 21) | (1u << 14);
  std::vector<uint32_t> vwant = {fl, 0x204, 0, 0,
                                 0x11000001, 0x12220, 0xffffffff,
                                 0x11000001, 0x12228, dir,
                                 0x12400001, 0x12228, kScratch,
                                 0x11000001, 0x120c0, 0x02000200,
                                 fl, 0x204, 0, 0,
                                 fl | (1u << 18) | (1u << 7), 0x204, 0, 0};
  CHECK(v.words() == vwant);
  Buffer bad;
  CHECK(c.switch_address_space(bad.w, Engine::Render, dir | 0x40) == MemStatus::BadArgument && bad.w.count() == 0);
}

void test_context_switch() {
  // Ivy Bridge: no PSMI bracket.
  IntelGen7Commands ivb(variant(0x0166), kScratch);
  Buffer a;
  ContextSwitch cs;
  cs.image = 0x00300000;
  cs.image_valid = true;
  CHECK(ivb.switch_context(a.w, cs) == MemStatus::Ok);
  CHECK(a.words() == (std::vector<uint32_t>{0x04000000, 0, 0x0c000001, 0x00300000 | 0x100 | 0x8 | 0x4, 0, 0x04000001}));
  // A never-used image: restore inhibit instead of restore extended; with the forced reload first.
  Buffer b;
  cs.image_valid = false;
  cs.force_reload = true;
  cs.default_image = 0x00200000;
  CHECK(ivb.switch_context(b.w, cs) == MemStatus::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x04000000, 0x0c000001, 0x00200000 | 0x101, 0, 0x0c000001, 0x00300000 | 0x100 | 0x8 | 0x1, 0,
                                            0x04000001}));

  // Haswell: the PSMI bracket and the serializing store.
  IntelGen7Commands hsw(variant(0x0416), kScratch);
  Buffer h;
  ContextSwitch hc;
  hc.image = 0x00400000;
  hc.image_valid = true;
  CHECK(hsw.switch_context(h.w, hc) == MemStatus::Ok);
  CHECK(h.words() == (std::vector<uint32_t>{0x04000000, 0x11000005, 0x12050, 0x00010001, 0x22050, 0x00010001, 0x1a050, 0x00010001, 0,
                                            0x0c000001, 0x00400000 | 0x10c, 0, 0x11000005, 0x12050, 0x00010000, 0x22050, 0x00010000,
                                            0x1a050, 0x00010000, 0x12400001, 0x1a050, kScratch, 0, 0x04000001}));

  // L3 remap: one LRI of 32 pairs per slice, then MI_NOOP.
  L3RemapSlice slices[2];
  slices[0].slice = 0;
  slices[1].slice = 1;
  for (uint32_t i = 0; i < 32; ++i) {
    slices[0].log[i] = 0x100 + i;
    slices[1].log[i] = 0x200 + i;
  }
  IntelGen7Commands gt3(variant(0x0426), kScratch);
  Buffer l;
  hc.l3_remap = ArrayView<const L3RemapSlice>(slices);
  CHECK(gt3.switch_context(l.w, hc) == MemStatus::Ok);
  const std::vector<uint32_t> words = l.words();
  CHECK(words.size() == 24 + 2 * 66);
  CHECK(words[24] == 0x1100003f && words[25] == 0xb070 && words[26] == 0x100 && words[24 + 63] == 0xb070 + 31 * 4 && words[24 + 64] == 0x11f);
  CHECK(words[24 + 65] == 0 && words[90] == 0x1100003f && words[91] == 0xb270 && words[92] == 0x200);
  // GT2 has one slice: two are refused, slice 1 is refused; Bay Trail has no L3 parity at all.
  Buffer x;
  CHECK(hsw.switch_context(x.w, hc) == MemStatus::BadArgument);
  hc.l3_remap = ArrayView<const L3RemapSlice>(slices + 1, 1);
  CHECK(hsw.switch_context(x.w, hc) == MemStatus::BadArgument);
  hc.l3_remap = ArrayView<const L3RemapSlice>(slices, 1);
  CHECK(hsw.switch_context(x.w, hc) == MemStatus::Ok);
  IntelGen7Commands byt(variant(0x0f31), kScratch);
  Buffer y;
  CHECK(byt.switch_context(y.w, hc) == MemStatus::BadArgument && y.w.count() == 0);
  // Bad images.
  ContextSwitch z;
  CHECK(ivb.switch_context(y.w, z) == MemStatus::BadArgument);
  z.image = 0x1000 + 0x40;
  CHECK(ivb.switch_context(y.w, z) == MemStatus::BadArgument);
  z.image = 0x1000;
  z.force_reload = true;
  CHECK(ivb.switch_context(y.w, z) == MemStatus::BadArgument);
  CHECK(y.w.count() == 0);
}

void test_sol_reset() {
  IntelGen7Commands c(variant(0x0166), kScratch);
  Buffer s;
  CHECK(c.sol_reset(s.w, Engine::Render) == MemStatus::Ok);
  CHECK(s.words() == (std::vector<uint32_t>{0x11000007, 0x5280, 0, 0x5284, 0, 0x5288, 0, 0x528c, 0, 0}));
  CHECK(c.sol_reset(s.w, Engine::Blitter) == MemStatus::BadArgument);
}

void test_stream_tracking() {
  IntelGen7PipeControl stream(variant(0x0166), kScratch);
  IntelGen7Commands c(variant(0x0166), kScratch, &stream);
  Buffer b;
  CHECK(stream.emit(b.w, {pc::kDcFlush}) == MemStatus::Ok && stream.since_cs_stall() == 1);
  CHECK(c.flush(b.w, Engine::Render) == MemStatus::Ok && stream.since_cs_stall() == 0);
  CHECK(stream.emit(b.w, {pc::kDcFlush}) == MemStatus::Ok && stream.since_cs_stall() == 1);
  CHECK(c.breadcrumb(b.w, Engine::Render, kStatus, 1) == MemStatus::Ok && stream.since_cs_stall() == 0);
  // Other engines do not touch the render stream.
  CHECK(stream.emit(b.w, {pc::kDcFlush}) == MemStatus::Ok);
  CHECK(c.flush(b.w, Engine::Blitter) == MemStatus::Ok && stream.since_cs_stall() == 1);
}

}  // namespace

int main() {
  test_render_flushes();
  test_other_flushes();
  test_breadcrumbs();
  test_batches();
  test_address_space_switch();
  test_context_switch();
  test_sol_reset();
  test_stream_tracking();
  if (g_failed) {
    printf("IntelGen7CommandsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen7CommandsTest: all passed\n");
  return 0;
}
