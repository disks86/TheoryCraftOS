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

// Host test of docs/Hardware/Intel/XeHPG.md 13.3 (IntelXeHpgOa.cpp): the format and unit tables, the buffer size codes, the probe
// quiesce, an OAG stream on DG2 from open to close with the exact register order (Wa_1508761755, OA_DEBUG, the timer, SQCNT1, the metric
// set in batches and the 500 us, the buffer in head / buffer / tail order, OACONTROL), reading (status bits, partial and unlanded
// reports, the wrap of a 192-byte format in a 128 KiB buffer, a full output view, a tail outside the buffer), per-context compute
// counters with the CCS select first, the OAM units of the Meteor Lake media GT, the close sequence with the OA TLB (12.55 / 12.70 but not
// 12.71) and a unit that does not stop, every refused argument, failures half-way through open that leave nothing on, and several
// threads reading one stream.
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgOa.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgTopology.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::RegisterWrite;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMedia = xehpgtest::kMedia;

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl(xehpgtest::FakeXeHpgBar0& bar0, uint32_t release = 70) {
  bar0.configure_mtl(release);
  XeHpgIdentity id;
  if (identify(release == 74 ? 0x7D51 : 0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgTopology topo(const XeHpgIdentity& id, GtKind gt, uint32_t dss) {
  FuseRegisters f;
  f.vebox_vdbox = gt == GtKind::Media ? 0x00010005 : 0x00030005;
  f.geometry_dss = dss;
  f.compute_dss = dss;
  f.eu_enable = 0xFF;
  f.mirror_fuse3 = id.dg2_class() ? 0xF : 1;
  f.fuse4 = 1u << 4;
  XeHpgTopology t;
  if (decode_topology(id, gt, f, true, &t) != XeHpgStatus::Ok) printf("decode failed\n");
  return t;
}

void put32(std::vector<uint8_t>& b, uint32_t at, uint32_t v) {
  for (uint32_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t get32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }

// The OA unit's behaviour in the register model: OA_DEBUG (and the ROW_CHICKEN pair) as masked registers, OACONTROL's enable bit that
// can be made to stay on, OA_TLB_INV_CR that clears at once or never.
struct OaModel {
  OaModel(xehpgtest::FakeXeHpgBar0& bar0, uint32_t gt_base, const OaUnitRegisters& r) : bar0(bar0) {
    masked(gt_base + r.debug, &debug);
    masked(gt_base + 0xe4f0, &row_chicken);
    masked(gt_base + 0xe4f4, &row_chicken2);
    bar0.regs.define(gt_base + r.control).on_read([this](uint64_t v) -> uint64_t { return control_stuck ? (v | 1u) : v; });
    bar0.regs.define(gt_base + 0xceec).on_read([this](uint64_t v) -> uint64_t { return tlb_stuck ? v : 0; });
  }
  void masked(uint32_t offset, uint32_t* state) {
    bar0.regs.define(offset).on_write([state](uint64_t v) {
      const uint32_t mask = static_cast<uint32_t>(v >> 16), bits = static_cast<uint32_t>(v & 0xFFFF);
      *state = (*state & ~mask) | (bits & mask);
    }).on_read([state](uint64_t) -> uint64_t { return *state; });
  }
  xehpgtest::FakeXeHpgBar0& bar0;
  uint32_t debug = 0, row_chicken = 0, row_chicken2 = 0;
  bool control_stuck = false, tlb_stuck = false;
};

// Runs MI_LOAD_REGISTER_IMM batches into the register model (GT offsets of `gt_base`'s GT), records each batch and its context.
struct FakeRunner final : IXeHpgOaBatchRunner {
  FakeRunner(xehpgtest::FakeXeHpgBar0& bar0, uint32_t gt_base) : bar0(bar0), gt_base(gt_base) {}
  XeHpgStatus run(uint64_t context, ArrayView<const uint32_t> batch) override {
    if (fail_on != 0 && ++runs >= fail_on) return fail_with;
    std::vector<uint32_t> copy(batch.begin(), batch.end());
    batches.push_back(copy);
    contexts.push_back(context);
    bool ended = false;
    for (uint64_t i = 0; i < batch.size();) {
      const uint32_t d = batch[i];
      if (d == 0) { ++i; continue; }
      if (d == 0x05000000u) { ended = true; break; }
      if (((d >> 23) & 0x3F) != 0x22) { ++bad; return XeHpgStatus::Invalid; }
      const uint32_t len = (d & 0xFF) + 2;
      for (uint32_t k = 1; k + 1 < len; k += 2) {
        const uint32_t offset = batch[i + k], value = batch[i + k + 1];
        loaded.push_back({offset, value});
        if (context == 0) bar0.regs.poke(offset < 0x40000 ? gt_base + offset : offset, value);
      }
      i += len;
    }
    if (!ended) ++bad;
    return XeHpgStatus::Ok;
  }
  xehpgtest::FakeXeHpgBar0& bar0;
  uint32_t gt_base;
  std::vector<std::vector<uint32_t>> batches;
  std::vector<uint64_t> contexts;
  std::vector<RegisterWrite> loaded;
  uint32_t bad = 0, runs = 0, fail_on = 0;
  XeHpgStatus fail_with = XeHpgStatus::Timeout;
};

struct Dg2 {
  Dg2() : bar0(time), id(dg2()), rig(bar0, time, id, false, steer_topology(topo(id, GtKind::Primary, 0xFFFFFFFF), true)),
          model(bar0, 0, regs_of(OaUnit::Oag)), runner(bar0, 0) {
    bar0.configure_dg2_g10();
  }
  static OaUnitRegisters regs_of(OaUnit u) {
    OaUnitRegisters r{};
    (void)oa_unit_registers(u, &r);
    return r;
  }
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0;
  XeHpgIdentity id;
  xehpgtest::GtRig rig;
  OaModel model;
  FakeRunner runner;
};

void test_tables() {
  const OaFormatInfo* f = oa_format_info(OaFormat::A24u40_A14u32_B8_C8);
  CHECK(f && f->type == OaFormatType::Oag && f->counter_select == 5 && f->size == 256 && !f->header64);
  f = oa_format_info(OaFormat::A32u40_A4u32_B8_C8);
  CHECK(f && f->type == OaFormatType::Oar && f->counter_select == 5 && f->size == 256 && !f->header64);
  f = oa_format_info(OaFormat::A24u64_B8_C8);
  CHECK(f && f->type == OaFormatType::Oac && f->counter_select == 1 && f->size == 320 && f->header64);
  f = oa_format_info(OaFormat::A22u32_R2u32_B8_C8);
  CHECK(f && f->type == OaFormatType::Oac && f->counter_select == 2 && f->size == 192 && f->header64);
  f = oa_format_info(OaFormat::Mpec8u64_B8_C8);
  CHECK(f && f->type == OaFormatType::OamMpec && f->counter_select == 1 && f->size == 192 && f->header64);
  f = oa_format_info(OaFormat::Mpec8u32_B8_C8);
  CHECK(f && f->type == OaFormatType::OamMpec && f->counter_select == 2 && f->size == 128 && f->header64);
  for (uint32_t i = 0; i < kOaFormatCount; ++i) {
    const OaFormatInfo* e = oa_format_info(static_cast<OaFormat>(i));
    CHECK(e && static_cast<uint32_t>(e->format) == i && e->size % 64 == 0 && !e->counter_size && !e->report_bc);
  }
  CHECK(oa_format_info(static_cast<OaFormat>(kOaFormatCount)) == nullptr);

  OaUnitRegisters r{};
  CHECK(oa_unit_registers(OaUnit::Oag, &r) && r.control == 0xdaf4 && r.debug == 0xdaf8 && r.status == 0xdafc && r.head == 0xdb00 &&
        r.tail == 0xdb04 && r.buffer == 0xdb08 && r.context_control == 0x2b28 && r.mmio_trigger == 0xdb1c &&
        r.counter_select_shift == 2 && !r.media_gt);
  CHECK(oa_unit_registers(OaUnit::OamSag, &r) && r.control == 0x13194 && r.debug == 0x13198 && r.status == 0x1319c &&
        r.head == 0x131a0 && r.tail == 0x131a4 && r.buffer == 0x131a8 && r.context_control == 0x131bc && r.mmio_trigger == 0x131d0 &&
        r.counter_select_shift == 1 && r.media_gt);
  CHECK(oa_unit_registers(OaUnit::OamScmi0, &r) && r.control == 0x14194 && r.mmio_trigger == 0x141d0);
  CHECK(oa_unit_registers(OaUnit::OamScmi1, &r) && r.control == 0x14994 && r.tail == 0x149a4);
  CHECK(!oa_unit_registers(static_cast<OaUnit>(4), &r));

  uint32_t code = 0;
  bool large = true;
  CHECK(oa_buffer_size_code(128u << 10, &code, &large) && code == 0 && !large);
  CHECK(oa_buffer_size_code(16u << 20, &code, &large) && code == 7 && !large);
  CHECK(oa_buffer_size_code(32u << 20, &code, &large) && code == 5 && large);
  CHECK(oa_buffer_size_code(128u << 20, &code, &large) && code == 7 && large);
  CHECK(!oa_buffer_size_code(64u << 10, &code, &large));
  CHECK(!oa_buffer_size_code(256u << 20, &code, &large));
  CHECK(!oa_buffer_size_code((128u << 10) + 4096, &code, &large));
  CHECK(!oa_buffer_size_code(0, &code, &large));

  const XeHpgIdentity d = dg2();
  drivertest::FakeDriverTime t;
  xehpgtest::FakeXeHpgBar0 mb(t), ab(t);
  const XeHpgIdentity m = mtl(mb), a = mtl(ab, 74);
  CHECK(oa_unit_present(d, OaUnit::Oag) && !oa_unit_present(d, OaUnit::OamSag) && !oa_unit_present(XeHpgIdentity{}, OaUnit::Oag));
  CHECK(oa_unit_present(m, OaUnit::OamScmi1) && oa_unit_present(a, OaUnit::OamSag));
  CHECK(oa_format_allowed(d, OaUnit::Oag, OaFormat::A24u64_B8_C8) && !oa_format_allowed(d, OaUnit::Oag, OaFormat::Mpec8u32_B8_C8));
  CHECK(oa_format_allowed(m, OaUnit::OamSag, OaFormat::Mpec8u32_B8_C8) && !oa_format_allowed(m, OaUnit::OamSag, OaFormat::A24u40_A14u32_B8_C8));
  CHECK(oa_needs_dop_gating_workaround(d) && !oa_needs_dop_gating_workaround(m));
  CHECK(oa_needs_tlb_invalidate(d) && oa_needs_tlb_invalidate(m) && !oa_needs_tlb_invalidate(a));
}

void test_quiesce() {
  Dg2 g;
  g.bar0.regs.poke(0xdaf4, 0x15);
  CHECK(oa_unit_quiesce(g.rig.uncore, OaUnit::Oag) == XeHpgStatus::Ok);
  CHECK(g.bar0.regs.peek(0xdaf4) == 0 && g.model.debug == (1u << 14));
  CHECK(oa_unit_quiesce(g.rig.uncore, OaUnit::OamSag) == XeHpgStatus::BadArgument);   // not on this GT
}

void test_context_batch() {
  const XeHpgIdentity d = dg2();
  uint32_t dw[16] = {};
  hardware::intel_mem::IntelMemCommandWriter w{ArrayView<uint32_t>(dw)};
  CHECK(build_oa_context_batch(d, *oa_format_info(OaFormat::A24u64_B8_C8), 0x1a000, true, w) == XeHpgStatus::Ok);
  CHECK(w.count() == 9);
  CHECK(((dw[0] >> 23) & 0x3F) == 0x22 && dw[1] == 0x1a360 && dw[2] == 1);
  CHECK(dw[4] == 0x15114 && dw[5] == ((1u << 1) | 1u));
  CHECK(dw[7] == 0x1a244 && dw[8] == ((0x180u << 16) | 0x180u));
  hardware::intel_mem::IntelMemCommandWriter w2{ArrayView<uint32_t>(dw)};
  CHECK(build_oa_context_batch(d, *oa_format_info(OaFormat::A32u40_A4u32_B8_C8), 0x2000, false, w2) == XeHpgStatus::Ok);
  CHECK(dw[1] == 0x2360 && dw[2] == 0 && dw[4] == 0x2960 && dw[5] == 0 && dw[7] == 0x2244 && dw[8] == (0x100u << 16));
  hardware::intel_mem::IntelMemCommandWriter w3{ArrayView<uint32_t>(dw)};
  CHECK(build_oa_context_batch(d, *oa_format_info(OaFormat::A24u40_A14u32_B8_C8), 0x2000, true, w3) == XeHpgStatus::BadArgument);
  uint32_t small[5] = {};
  hardware::intel_mem::IntelMemCommandWriter w4{ArrayView<uint32_t>(small)};
  CHECK(build_oa_context_batch(d, *oa_format_info(OaFormat::A32u40_A4u32_B8_C8), 0x2000, true, w4) == XeHpgStatus::NoSpace && !w4.ok());
}

// An OAG stream on DG2 with periodic sampling and a 32 MiB buffer (the size select), from open to close.
void test_dg2_open_close() {
  Dg2 g;
  std::vector<uint8_t> buffer(32u << 20, 0xAB);
  std::vector<RegisterWrite> metrics;
  for (uint32_t i = 0; i < 40; ++i) metrics.push_back({0x9888, 0x1000 + i});   // 40 writes: two batches of 32 and 8
  metrics.push_back({0xd04, 1u << 9});
  g.bar0.regs.poke(0x8718, 1u << 3);
  g.bar0.regs.poke(0xdaf4, 0);
  XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
  OaStreamConfig c;
  c.buffer = ByteView(buffer.data(), buffer.size());
  c.buffer_ggtt = 0x40000000;
  c.periodic = true;
  c.period_exponent = 17;
  c.metric_set = ArrayView<const RegisterWrite>(metrics.data(), metrics.size());
  g.bar0.regs.clear_log();
  const uint64_t delay0 = g.time.total_delay_us();
  CHECK(stream.open(c) == XeHpgStatus::Ok && stream.is_open());
  CHECK(g.model.row_chicken == (1u << 5) && g.model.row_chicken2 == 1u);
  CHECK(g.model.debug == ((1u << 6) | (1u << 5) | (1u << 12)));   // clock ratio, size select; MMIO trigger and ctx switch on
  CHECK(g.bar0.regs.wrote_in_order({{0xe4f0, (0x20u << 16) | 0x20u}, {0xe4f4, 0x10001u},
                                    {0xdaf8, (0x5062u << 16) | 0x1060u},
                                    {0x2b28, 1u | 2u | (17u << 2)},
                                    {0x8718, (1u << 3) | (1u << 30) | (1u << 29)},
                                    {0xdafc, 0}, {0xdb00, 0x40000000}, {0xdb08, 0x40000000u | (5u << 3) | 1u}, {0xdb04, 0x40000000},
                                    {0xdaf4, (5u << 2) | 1u}}));
  CHECK(g.runner.batches.size() == 2 && g.runner.contexts[0] == 0 && g.runner.contexts[1] == 0 && g.runner.bad == 0);
  CHECK(g.runner.loaded.size() == 41 && g.runner.loaded[40].offset == 0xd04);
  CHECK(g.time.total_delay_us() - delay0 >= 500);
  bool zero = true;
  for (uint8_t b : buffer) zero &= b == 0;
  CHECK(zero);
  CHECK(stream.open(c) == XeHpgStatus::Busy);
  CHECK(stream.trigger() == XeHpgStatus::Ok && g.bar0.regs.writes_to(0xdb1c).size() == 1);

  g.bar0.regs.clear_log();
  CHECK(stream.close() == XeHpgStatus::Ok && !stream.is_open());
  CHECK(g.bar0.regs.peek(0xdaf4) == 0);
  CHECK(g.bar0.regs.wrote_in_order({{0xdaf4, 0}, {0xceec, 1}}));
  CHECK(g.model.row_chicken == 0 && g.model.row_chicken2 == 0);
  CHECK(g.model.debug == (1u << 14));
  CHECK((g.bar0.regs.peek(0x8718) & ((1u << 30) | (1u << 29))) == 0 && (g.bar0.regs.peek(0x8718) & (1u << 3)) != 0);
  CHECK((g.bar0.regs.peek(0xd04) & (1u << 9)) == 0);
  CHECK(g.bar0.regs.peek(0x2b28) == 0);
  CHECK(stream.close() == XeHpgStatus::Ok);
  OaReadResult r;
  uint8_t out[256];
  CHECK(stream.read(ByteView(out, sizeof(out)), &r) == XeHpgStatus::NotReady);
  CHECK(stream.trigger() == XeHpgStatus::NotReady);
}

void test_dg2_small_buffer_debug() {
  // 16 MiB without sampling: no size select, MMIO trigger and context-switch reports disabled; no timer.
  Dg2 g;
  std::vector<uint8_t> buffer(16u << 20);
  XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
  OaStreamConfig c;
  c.buffer = ByteView(buffer.data(), buffer.size());
  c.buffer_ggtt = 0x01000000;
  c.sample = false;
  CHECK(stream.open(c) == XeHpgStatus::Ok);
  CHECK(g.model.debug == ((1u << 14) | (1u << 6) | (1u << 5) | (1u << 1)));
  CHECK(g.bar0.regs.peek(0x2b28) == 1u && g.bar0.regs.peek(0xdb08) == (0x01000000u | (7u << 3) | 1u));
  CHECK(g.runner.batches.empty());
  CHECK(stream.trigger() == XeHpgStatus::NotReady);
  CHECK(stream.close() == XeHpgStatus::Ok);
}

void test_bad_arguments() {
  Dg2 g;
  std::vector<uint8_t> buffer(256u << 10);
  XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
  OaStreamConfig good;
  good.buffer = ByteView(buffer.data(), buffer.size());
  good.buffer_ggtt = 0x00040000;
  OaStreamConfig c = good;
  c.buffer = ByteView(buffer.data(), 100u << 10);
  CHECK(stream.open(c) == XeHpgStatus::BadArgument);
  c = good;
  c.buffer_ggtt = 0x00020000;   // not aligned to 256 KiB
  CHECK(stream.open(c) == XeHpgStatus::BadArgument);
  c.buffer_ggtt = 0;
  CHECK(stream.open(c) == XeHpgStatus::BadArgument);
  c = good;
  c.periodic = true;
  c.period_exponent = 64;
  CHECK(stream.open(c) == XeHpgStatus::BadArgument);
  c = good;
  c.compute_engine = 8;
  CHECK(stream.open(c) == XeHpgStatus::BadArgument);
  c = good;
  c.target_context = 7;   // an OAG format has no per-context form
  CHECK(stream.open(c) == XeHpgStatus::BadArgument);
  c = good;
  c.format = OaFormat::Mpec8u64_B8_C8;
  CHECK(stream.open(c) == XeHpgStatus::BadArgument);
  c = good;
  c.unit = OaUnit::OamSag;
  CHECK(stream.open(c) == XeHpgStatus::Unsupported);
  c.unit = static_cast<OaUnit>(9);
  CHECK(stream.open(c) == XeHpgStatus::Unsupported);
  CHECK(!stream.is_open() && g.bar0.regs.write_count() == 0);
}

// A report of `size` bytes at `offset` with a nonzero header and a fill pattern.
void land(std::vector<uint8_t>& b, uint32_t offset, uint32_t size, uint32_t id, bool header64) {
  const uint32_t n = static_cast<uint32_t>(b.size());
  for (uint32_t i = 0; i < size; ++i) b[(offset + i) % n] = static_cast<uint8_t>(id + i);
  put32(b, offset, id);
  put32(b, offset + 4, header64 ? 0 : id * 10);
  if (header64) {
    put32(b, offset + 8, id * 10);
    put32(b, offset + 12, 0);
  }
}

void test_read() {
  Dg2 g;
  std::vector<uint8_t> buffer(128u << 10);
  XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
  OaStreamConfig c;
  c.buffer = ByteView(buffer.data(), buffer.size());
  c.buffer_ggtt = 0x00100000;
  CHECK(stream.open(c) == XeHpgStatus::Ok);
  // Three reports landed, the tail 64 bytes into a fourth (partial), and the third's header not yet written.
  land(buffer, 0, 256, 1, false);
  land(buffer, 256, 256, 2, false);
  g.bar0.regs.poke(0xdb04, 0x00100000 + 3 * 256 + 64);
  uint32_t avail = 0;
  CHECK(stream.available(&avail) == XeHpgStatus::Ok && avail == 512);
  std::vector<uint8_t> out(1024, 0xEE);
  OaReadResult r;
  g.bar0.regs.clear_log();
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Ok);
  CHECK(r.bytes == 512 && r.reports == 2 && r.status == 0);
  CHECK(get32(&out[0]) == 1 && get32(&out[4]) == 10 && out[8] == static_cast<uint8_t>(1 + 8) && get32(&out[256]) == 2);
  CHECK(get32(&buffer[0]) == 0 && get32(&buffer[4]) == 0 && buffer[8] == static_cast<uint8_t>(9));   // header zeroed only
  CHECK(g.bar0.regs.writes_to(0xdb00) == std::vector<uint64_t>{0x00100000 + 512});
  // The third lands: one more; a view too small for a whole report copies nothing.
  land(buffer, 512, 256, 3, false);
  uint8_t tiny[100];
  CHECK(stream.read(ByteView(tiny, sizeof(tiny)), &r) == XeHpgStatus::Ok && r.bytes == 0);
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Ok && r.reports == 1 && get32(&out[0]) == 3);
  // Nothing new.
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Ok && r.bytes == 0);
  // Status bits: reported instead of data and cleared, other bits left alone.
  g.bar0.regs.poke(0xdafc, 0x47u | 0x100u);
  land(buffer, 768, 256, 4, false);
  g.bar0.regs.poke(0xdb04, 0x00100000 + 4 * 256 + 64);
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Ok && r.status == 0x47 && r.bytes == 0);
  CHECK(g.bar0.regs.peek(0xdafc) == 0x100u);
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Ok && r.status == 0 && r.reports == 1);
  // A tail outside the buffer, and a dead device.
  g.bar0.regs.poke(0xdb04, 0x00200000);
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Dead);
  CHECK(stream.available(&avail) == XeHpgStatus::Dead);
  g.bar0.regs.poke(0xdb04, 0x000C0000);
  CHECK(stream.available(&avail) == XeHpgStatus::Dead);
  CHECK(stream.close() == XeHpgStatus::Ok);
}

// A 192-byte OAC format in 128 KiB: the buffer is not a multiple of the report, so reports cross the end and are zeroed whole.
void test_wrap_and_compute_context() {
  Dg2 g;
  std::vector<uint8_t> buffer(128u << 10);
  XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
  OaStreamConfig c;
  c.format = OaFormat::A22u32_R2u32_B8_C8;
  c.buffer = ByteView(buffer.data(), buffer.size());
  c.buffer_ggtt = 0x00080000;
  c.compute_engine = 2;
  c.target_context = 0x1234;
  c.target_engine_base = 0x1a000;
  g.bar0.regs.poke(0xdaf4, 0);
  g.bar0.regs.clear_log();
  CHECK(stream.open(c) == XeHpgStatus::Ok);
  // The CCS select goes into OAG OACONTROL before the context batch; then the full OACONTROL.
  const std::vector<uint64_t> controls = g.bar0.regs.writes_to(0xdaf4);
  CHECK(controls.size() == 2 && controls[0] == (2u << 16) && controls[1] == ((2u << 16) | (2u << 2) | 1u));
  CHECK(g.runner.batches.size() == 1 && g.runner.contexts[0] == 0x1234);
  CHECK(g.runner.loaded.size() == 3 && g.runner.loaded[0].offset == 0x1a360 && g.runner.loaded[1].offset == 0x15114 &&
        g.runner.loaded[1].value == ((2u << 1) | 1u) && g.runner.loaded[2].offset == 0x1a244 &&
        g.runner.loaded[2].value == ((0x180u << 16) | 0x180u));

  // Walk the head close to the end: 682 whole reports fit before 131072 - 192 * 682 = 128 bytes are left.
  const uint32_t size = 128u << 10, report = 192;
  std::vector<uint8_t> out(report * 700);
  OaReadResult r;
  for (uint32_t i = 0; i < 682; ++i) land(buffer, i * report, report, 100 + i, true);
  g.bar0.regs.poke(0xdb04, 0x00080000 + 682 * report);
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Ok && r.reports == 682);
  // Report 682 starts 128 bytes before the end and runs on at the start; report 683 follows at 64.
  land(buffer, 682 * report, report, 7, true);
  land(buffer, (682 * report + report) % size, report, 8, true);
  g.bar0.regs.poke(0xdb04, 0x00080000 + (682 * report + 2 * report) % size);
  uint32_t avail = 0;
  CHECK(stream.available(&avail) == XeHpgStatus::Ok && avail == 2 * report);
  CHECK(stream.read(ByteView(out.data(), out.size()), &r) == XeHpgStatus::Ok && r.reports == 2);
  CHECK(get32(&out[0]) == 7 && get32(&out[8]) == 70 && out[150] == static_cast<uint8_t>(7 + 150));
  CHECK(get32(&out[report]) == 8);
  bool zeroed = true;
  for (uint32_t i = 0; i < 2 * report; ++i) zeroed &= buffer[(682 * report + i) % size] == 0;
  CHECK(zeroed);
  CHECK(g.bar0.regs.writes_to(0xdb00).back() == 0x00080000 + (682 * report + 2 * report) % size);

  g.runner.loaded.clear();
  CHECK(stream.close() == XeHpgStatus::Ok);
  CHECK(g.runner.contexts.back() == 0x1234 && g.runner.loaded.size() == 3 && g.runner.loaded[0].value == 0 &&
        g.runner.loaded[1].value == 0 && g.runner.loaded[2].value == (0x180u << 16));
  CHECK((g.bar0.regs.peek(0xdaf4) & ((7u << 16) | (7u << 2) | 1u)) == 0);
}

void test_close_failures() {
  Dg2 g;
  std::vector<uint8_t> buffer(128u << 10);
  XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
  OaStreamConfig c;
  c.buffer = ByteView(buffer.data(), buffer.size());
  c.buffer_ggtt = 0x00100000;
  CHECK(stream.open(c) == XeHpgStatus::Ok);
  g.model.control_stuck = true;
  g.model.tlb_stuck = true;
  const uint64_t t0 = g.time.now_us();
  CHECK(stream.close() == XeHpgStatus::Timeout && !stream.is_open());
  CHECK(g.time.now_us() - t0 >= 100'000);   // both 50 ms waits ran
  // Every other step still ran.
  CHECK(g.model.row_chicken == 0 && g.model.debug == (1u << 14));
  CHECK((g.bar0.regs.peek(0x8718) & (3u << 29)) == 0);
}

void test_open_failures() {
  // The metric set fails: the runner's status, and what open did is undone.
  {
    Dg2 g;
    std::vector<uint8_t> buffer(128u << 10);
    std::vector<RegisterWrite> metrics = {{0x9888, 1}};
    XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
    OaStreamConfig c;
    c.buffer = ByteView(buffer.data(), buffer.size());
    c.buffer_ggtt = 0x00100000;
    c.metric_set = ArrayView<const RegisterWrite>(metrics.data(), metrics.size());
    g.runner.fail_on = 1;
    g.bar0.regs.clear_log();
    CHECK(stream.open(c) == XeHpgStatus::Timeout && !stream.is_open());
    CHECK(g.model.row_chicken == 0 && g.model.row_chicken2 == 0 && g.model.debug == (1u << 14));
    CHECK((g.bar0.regs.peek(0x8718) & (3u << 29)) == 0 && g.bar0.regs.peek(0x2b28) == 0);
    CHECK(g.bar0.regs.writes_to(0xdb08).empty() && g.bar0.regs.writes_to(0xdaf4).empty());
    g.runner.fail_on = 0;
    CHECK(stream.open(c) == XeHpgStatus::Ok);   // and it can be opened again
    CHECK(stream.close() == XeHpgStatus::Ok);
  }
  // The context batch fails after the CCS select: OACONTROL is put back.
  {
    Dg2 g;
    std::vector<uint8_t> buffer(128u << 10);
    XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
    OaStreamConfig c;
    c.format = OaFormat::A24u64_B8_C8;
    c.buffer = ByteView(buffer.data(), buffer.size());
    c.buffer_ggtt = 0x00100000;
    c.compute_engine = 3;
    c.target_context = 5;
    c.target_engine_base = 0x1a000;
    g.bar0.regs.poke(0xdaf4, 0);
    g.runner.fail_on = 1;
    g.runner.fail_with = XeHpgStatus::Invalid;
    CHECK(stream.open(c) == XeHpgStatus::Invalid);
    CHECK((g.bar0.regs.peek(0xdaf4) & (7u << 16)) == 0);
  }
  // A dead device: the SQCNT1 read reads all-ones.
  {
    Dg2 g;
    std::vector<uint8_t> buffer(128u << 10);
    XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
    OaStreamConfig c;
    c.buffer = ByteView(buffer.data(), buffer.size());
    c.buffer_ggtt = 0x00100000;
    g.bar0.regs.poke(0x8718, 0xFFFFFFFFu);
    CHECK(stream.open(c) == XeHpgStatus::Dead && !stream.is_open());
    CHECK(g.bar0.regs.writes_to(0xdb08).empty());
  }
}

// Meteor Lake: an OAM stream on the media GT (registers at 0x380000 + 0x13000 + ...), counter select in bits 3:1; no DOP workaround;
// the OA TLB on 12.70; on 12.74 (Arrow Lake) not.
void test_mtl_oam() {
  for (uint32_t release : {70u, 74u}) {
    drivertest::FakeDriverTime time;
    xehpgtest::FakeXeHpgBar0 bar0(time);
    const XeHpgIdentity m = mtl(bar0, release);
    xehpgtest::GtRig primary(bar0, time, m, false, steer_topology(topo(m, GtKind::Primary, 0xFF), true));
    xehpgtest::GtRig media(bar0, time, m, true, {}, {0x05, 0x01});
    OaUnitRegisters r{};
    CHECK(oa_unit_registers(OaUnit::OamScmi0, &r));
    OaModel model(bar0, kMedia, r);
    FakeRunner runner(bar0, kMedia);
    std::vector<uint8_t> buffer(128u << 10);
    OaStreamConfig c;
    c.unit = OaUnit::OamScmi0;
    c.format = OaFormat::Mpec8u32_B8_C8;
    c.buffer = ByteView(buffer.data(), buffer.size());
    c.buffer_ggtt = 0x00200000;
    {
      XeHpgOaStream wrong(m, primary.uncore, primary.mcr, runner);
      CHECK(wrong.open(c) == XeHpgStatus::Unsupported);
    }
    XeHpgOaStream stream(m, media.uncore, media.mcr, runner);
    bar0.regs.poke(kMedia + 0x14194, 0);
    bar0.regs.clear_log();
    CHECK(stream.open(c) == XeHpgStatus::Ok);
    CHECK(bar0.regs.writes_to(0xe4f0).empty() && bar0.regs.writes_to(kMedia + 0xe4f0).empty());
    CHECK(bar0.regs.wrote_in_order({{kMedia + 0x14198, (0x5062u << 16) | 0x0060u}, {kMedia + 0x141bc, 1},
                                    {kMedia + 0x8718, (1u << 30) | (1u << 29)}, {kMedia + 0x1419c, 0},
                                    {kMedia + 0x141a0, 0x00200000}, {kMedia + 0x141a8, 0x00200000u | 1u},
                                    {kMedia + 0x141a4, 0x00200000}, {kMedia + 0x14194, (2u << 1) | 1u}}));
    CHECK(bar0.regs.writes_to(0xdaf4).empty());
    // A 128-byte report with a 64-bit header.
    land(buffer, 0, 128, 9, true);
    bar0.regs.poke(kMedia + 0x141a4, 0x00200000 + 128);
    std::vector<uint8_t> out(512);
    OaReadResult rr;
    CHECK(stream.read(ByteView(out.data(), out.size()), &rr) == XeHpgStatus::Ok && rr.reports == 1 && get32(&out[8]) == 90);
    CHECK(bar0.regs.writes_to(kMedia + 0x141a0).back() == 0x00200000 + 128);
    CHECK(stream.trigger() == XeHpgStatus::Ok && bar0.regs.writes_to(kMedia + 0x141d0).size() == 1);
    bar0.regs.clear_log();
    CHECK(stream.close() == XeHpgStatus::Ok);
    CHECK(bar0.regs.peek(kMedia + 0x14194) == 0);
    CHECK(bar0.regs.writes_to(kMedia + 0xceec).size() == (release == 70 ? 1u : 0u));
    CHECK(model.debug == (1u << 14));
  }
}

// Several threads read one stream at once: every report comes out exactly once.
void test_threads() {
  Dg2 g;
  std::vector<uint8_t> buffer(1u << 20);
  XeHpgOaStream stream(g.id, g.rig.uncore, g.rig.mcr, g.runner);
  OaStreamConfig c;
  c.buffer = ByteView(buffer.data(), buffer.size());
  c.buffer_ggtt = 0x00100000;
  CHECK(stream.open(c) == XeHpgStatus::Ok);
  constexpr uint32_t kReports = 2000;
  for (uint32_t i = 0; i < kReports; ++i) land(buffer, i * 256, 256, i + 1, false);
  g.bar0.regs.poke(0xdb04, 0x00100000 + kReports * 256);
  std::atomic<uint32_t> seen{0};
  std::vector<std::atomic<uint32_t>> count(kReports + 1);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&] {
      std::vector<uint8_t> out(256 * 7);
      for (uint32_t round = 0; round < 400; ++round) {
        OaReadResult r;
        if (stream.read(ByteView(out.data(), out.size()), &r) != XeHpgStatus::Ok) break;
        for (uint32_t k = 0; k < r.reports; ++k) {
          const uint32_t id = get32(&out[k * 256]);
          if (id <= kReports) ++count[id];
        }
        seen += r.reports;
        uint32_t avail = 0;
        (void)stream.available(&avail);
      }
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK(seen.load() == kReports);
  bool once = true;
  for (uint32_t i = 1; i <= kReports; ++i) once &= count[i].load() == 1;
  CHECK(once);
  CHECK(stream.close() == XeHpgStatus::Ok);
}

}  // namespace

int main() {
  test_tables();
  test_quiesce();
  test_context_batch();
  test_dg2_open_close();
  test_dg2_small_buffer_debug();
  test_bad_arguments();
  test_read();
  test_wrap_and_compute_context();
  test_close_failures();
  test_open_failures();
  test_mtl_oam();
  test_threads();
  if (g_failed) {
    printf("IntelXeHpgOaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgOaTest: all passed\n");
  return 0;
}
