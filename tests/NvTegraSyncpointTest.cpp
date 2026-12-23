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

// Host test of the Tegra unit's building blocks: the SoC table (Tegra.md 4.1), the register layout against literal offsets of 5.1/5.2, the generated
// stream-ID tables, the command-word encoders (10.1), the push buffer (10.2) and the syncpoints (6.4, 7.1, 14.1) against the host1x model of
// tests/FakeNvTegraHost1x.hpp.
//
// Run: tests/run_host_tests.sh NvTegraSyncpointTest
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraPushBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSyncpoints.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraTables.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

const NvTegraSocInfo& soc(NvTegraSoc s) { return *soc_info(s); }

void expect_clean_at(FakeNvTegraHost1x& model, int line) {
  const std::vector<std::string> v = model.violations();
  if (v.empty()) return;
  printf("FAILED line %d: the host1x model reports violations:\n", line);
  for (const std::string& s : v) printf("  %s\n", s.c_str());
  ++g_failed;
  model.clear_violations();
}
#define expect_clean(model) expect_clean_at(model, __LINE__)

void test_soc_table() {
  CHECK(tegra_socs().size() == 10);
  const NvTegraSocInfo& t20 = soc(NvTegraSoc::Tegra20);
  CHECK(t20.revision == NvTegraHost1xRevision::Hw01 && t20.channels == 8 && t20.syncpoints == 32 && t20.mlocks == 16 && t20.syncpoint_bases == 8);
  CHECK(t20.sync_offset == 0x3000 && t20.dma_bits == 32 && t20.reserves_vblank_syncpoints && !t20.wide() && !t20.has_wait32());
  const NvTegraSocInfo& t114 = soc(NvTegraSoc::Tegra114);
  CHECK(t114.revision == NvTegraHost1xRevision::Hw02 && t114.channels == 9 && t114.has_wait32() && t114.reserves_vblank_syncpoints);
  const NvTegraSocInfo& t124 = soc(NvTegraSoc::Tegra124);
  CHECK(t124.revision == NvTegraHost1xRevision::Hw04 && t124.channels == 12 && t124.syncpoints == 192 && t124.syncpoint_bases == 64);
  CHECK(t124.sync_offset == 0x2100 && t124.dma_bits == 34 && !t124.reserves_vblank_syncpoints);
  const NvTegraSocInfo& t210 = soc(NvTegraSoc::Tegra210);
  CHECK(t210.revision == NvTegraHost1xRevision::Hw05 && t210.channels == 14 && t210.syncpoints == 192);
  const NvTegraSocInfo& t186 = soc(NvTegraSoc::Tegra186);
  CHECK(t186.revision == NvTegraHost1xRevision::Hw06 && t186.channels == 63 && t186.syncpoints == 576 && t186.mlocks == 24 && t186.syncpoint_bases == 16);
  CHECK(t186.dma_bits == 40 && t186.skip_reset_assert && t186.wide() && !t186.has_common() && t186.stream_ids.size() == 23);
  const NvTegraSocInfo& t194 = soc(NvTegraSoc::Tegra194);
  CHECK(t194.revision == NvTegraHost1xRevision::Hw07 && t194.syncpoints == 704 && t194.mlocks == 32 && t194.syncpoint_bases == 0 && !t194.skip_reset_assert);
  CHECK(t194.stream_ids.size() == 20);
  const NvTegraSocInfo& t234 = soc(NvTegraSoc::Tegra234);
  CHECK(t234.revision == NvTegraHost1xRevision::Hw08 && t234.syncpoints == 1024 && t234.has_common() && t234.stream_ids.size() == 29);
  const NvTegraSocInfo& t264 = soc(NvTegraSoc::Tegra264);
  CHECK(t264.revision == NvTegraHost1xRevision::Hw10 && t264.has_common() && t264.stream_ids.size() == 17);
  CHECK(std::string(host1x_revision_name(NvTegraHost1xRevision::Hw05)) == "HW05" && std::string(host1x_revision_name(NvTegraHost1xRevision::Hw10)) == "HW10");

  // By compatible string, any of the node's entries; an unknown or empty node is not a host1x.
  driver::PlatformDevice d = FakePlatformBus::make("host1x", "nvidia,tegra-foo");
  CHECK(soc_for_host1x(d) == nullptr);
  d.compatible[1].assign("nvidia,tegra210-host1x");
  d.compatible_count = 2;
  CHECK(soc_for_host1x(d) == &t210);
  d.compatible_count = 1;
  CHECK(soc_for_host1x(d) == nullptr);
  for (const NvTegraSocInfo& info : tegra_socs()) {
    const driver::PlatformDevice e = FakePlatformBus::make("host1x", info.host1x_compatible);
    CHECK(soc_for_host1x(e) == &info);
  }
  driver::PlatformDevice none;
  CHECK(soc_for_host1x(none) == nullptr);
}

void test_tables() {
  // Spot checks of the generated tables against Tegra.Tables.md: first and last rows of each SoC.
  CHECK(tables::kTegra186StreamIds[0].base == 0x1ac8 && tables::kTegra186StreamIds[0].offset == 0x90 && tables::kTegra186StreamIds[0].limit == 0x90);
  CHECK(std::string(tables::kTegra186StreamIds[0].engine) == "SE1" && std::string(tables::kTegra186StreamIds[3].engine) == "SE4");
  for (const NvTegraSocInfo& info : tegra_socs()) {
    for (const tables::StreamIdOverride& e : info.stream_ids) {
      CHECK(e.base % 8 == 0 && e.base < 0x10000 && e.engine != nullptr);
      CHECK(e.offset % 4 == 0);
    }
  }
}

void test_layout() {
  // Literal offsets of 5.1/5.2 (not computed): the model of FakeNvTegraHost1x.hpp decodes registers through host1x_layout(), so these are the check.
  const NvTegraHost1xLayout t20 = host1x_layout(soc(NvTegraSoc::Tegra20));
  CHECK(t20.channel_stride == 0x4000 && t20.ch_dmastart == 0x14 && t20.ch_dmaput == 0x18 && t20.ch_dmaget == 0x1c && t20.ch_dmaend == 0x20 && t20.ch_dmactrl == 0x24);
  CHECK(t20.syncpt(0) == 0x3400 && t20.int_thresh(1) == 0x3504 && t20.cpu_incr(0) == 0x3700 && t20.int_status(0) == 0x3040);
  CHECK(t20.int_disable(0) == 0x3060 && t20.int_enable(0) == 0x3068 && t20.syncpt_base_register(2) == 0x3608);
  CHECK(t20.sync_cmdproc_stop == 0x30ac && t20.sync_ch_teardown == 0x30b0 && t20.usec_clk == 0x31a4 && t20.ctxsw_timeout_cfg == 0x31a8 && t20.ip_busy_timeout == 0x31bc);
  CHECK(t20.ch_channelctrl == kNoRegister && t20.ch_cmdproc_stop == kNoRegister && t20.incr_cond_shift == 8 && t20.ch_fifo_empty == 1u << 10);
  const NvTegraHost1xLayout t210 = host1x_layout(soc(NvTegraSoc::Tegra210));
  CHECK(t210.syncpt(0) == 0x2100 + 0xf80 && t210.int_thresh(0) == 0x2100 + 0x1380 && t210.int_status(1) == 0x2100 + 0xe84 && t210.int_enable(0) == 0x2100 + 0xf20);
  CHECK(t210.int_disable(0) == 0x2100 + 0xf00 && t210.cpu_incr(0) == 0x2100 + 0xf60 && t210.ch_channelctrl == 0x98 && t210.ch_fifo_empty == 1u << 11);
  const NvTegraHost1xLayout t186 = host1x_layout(soc(NvTegraSoc::Tegra186));
  CHECK(t186.channel_stride == 0x100 && t186.ch_dmastart == 0 && t186.ch_dmaput == 8 && t186.ch_dmaget == 0x10 && t186.ch_dmaend == 0x18 && t186.ch_dmactrl == 0x20);
  CHECK(t186.ch_cmdproc_stop == 0x48 && t186.ch_teardown == 0x4c && t186.ch_smmu_streamid == 0x84 && t186.ch_high_halves);
  CHECK(t186.cpu_incr(0) == 0x6400 && t186.syncpt(0) == 0x8080 && t186.int_status(0) == 0x6464 && t186.int_enable(0) == 0x652c && t186.int_disable(0) == 0x6590);
  CHECK(t186.int_thresh(0) == 0x8a00 && t186.ch_app(0) == 0x9384 && t186.base_registers == 0x8000 && t186.syncpt_prot_en == 0x1ac4 && t186.kernel_filter_gbuffer == 0x2020);
  CHECK(t186.incr_cond_shift == 10 && t186.incr_index_mask == 0x3ff);
  const NvTegraHost1xLayout t194 = host1x_layout(soc(NvTegraSoc::Tegra194));
  CHECK(t194.int_thresh(0) == 0x9980 && t194.ch_app(0) == 0xa604 && t194.base_registers == kNoRegister);
  const NvTegraHost1xLayout t234 = host1x_layout(soc(NvTegraSoc::Tegra234));
  CHECK(t234.int_status(0) == 0x6600 && t234.intr_dest(0) == 0x6684 && t234.int_enable(0) == 0x770c && t234.int_disable(0) == 0x7790);
  CHECK(t234.int_thresh(0) == 0xa088 && t234.ch_app(0) == 0xb090 && t234.syncpt_prot_en == 0x1724 && t234.kernel_filter_gbuffer == 0x1710);
  CHECK(t234.filter_word(33) == 0x1714);
  const NvTegraHost1xLayout t264 = host1x_layout(soc(NvTegraSoc::Tegra264));
  CHECK(t264.syncpt_prot_en == 0x172c && t264.kernel_filter_gbuffer == 0x1718);
  CHECK(common_mlock_register(NvTegraHost1xRevision::Hw08, host1x_class::kVic) == 0x4078 && common_mlock_register(NvTegraHost1xRevision::Hw08, host1x_class::kNvDec) == 0x4080);
  CHECK(common_mlock_register(NvTegraHost1xRevision::Hw08, host1x_class::kOfa) == 0x4050 && common_mlock_register(NvTegraHost1xRevision::Hw08, host1x_class::kNvJpg) == 0x4084);
  CHECK(common_mlock_register(NvTegraHost1xRevision::Hw10, host1x_class::kVic) == 0x4060 && common_mlock_register(NvTegraHost1xRevision::Hw10, host1x_class::kNvDec) == kNoRegister);
  CHECK(common_mlock_register(NvTegraHost1xRevision::Hw06, host1x_class::kVic) == kNoRegister && common_mlock_register(NvTegraHost1xRevision::Hw08, host1x_class::kGr2d) == kNoRegister);
  // The windows: every register of every syncpoint lies inside the aperture the node must describe.
  for (const NvTegraSocInfo& info : tegra_socs()) {
    const NvTegraHost1xLayout l = host1x_layout(info);
    CHECK(l.int_thresh(info.syncpoints - 1) < host1x_main_bytes(info));
    CHECK(l.syncpt(info.syncpoints - 1) < host1x_main_bytes(info));
    if (l.ch_app_base != kNoRegister) CHECK(l.ch_app(info.syncpoints - 1) < host1x_main_bytes(info));
  }
}

void test_opcodes() {
  CHECK(op::setclass(0x4e, 0x01, 0b101) == 0x004e0045);
  CHECK(op::setclass(0, host1x_class::kVic, 0) == (0x5Du << 6));
  CHECK(op::incr(0x12, 3) == 0x10120003 && op::nonincr(0, 1) == 0x20000001 && op::mask(0x20, 0x5) == 0x30200005 && op::imm(0x2b, 0xffff) == 0x402bffff);
  CHECK(op::restart(0) == 0x50000000 && op::restart(0x1230) == 0x50000123);
  CHECK(op::gather(16383) == 0x60003fff && op::gather(16384) == 0x60000000 && op::gather(4, 0x10, true, true) == 0x6010c004);
  CHECK(op::setstreamid(0x1fffff) == 0x701fffff && op::setpayload(0x12345) == 0x90002345 && op::setappid(0x1ff) == 0x800000ff);
  CHECK(op::incr_wide(0x3fffff) == 0xa03fffff && op::nonincr_wide(5) == 0xb0000005 && op::gather_wide(7) == 0xc0000007 && op::restart_wide(0x3fc) == 0xd00003fc);
  CHECK(op::acquire_mlock(0x5d) == 0xe000005d && op::release_mlock(1) == 0xe1000001);
  CHECK(op::incr_syncpt(5, 1, 8, 0xff) == 0x105 && op::incr_syncpt(1023, 4, 10, 0x3ff) == 0x13ff && op::incr_syncpt(1024, 4, 10, 0x3ff) == 0x1000);
  CHECK(op::wait_syncpt(3, 0x1234567) == 0x03234567 && op::load_syncpt_base(2, 0x10) == 0x02000010);
  CHECK(op::wait_syncpt_base(3, 1, 0x20) == 0x03010020 && op::incr_syncpt_base(1, 5) == 0x01000005);
  CHECK(op::opcode_of(op::gather_wide(1)) == opcode::kGatherWide && op::setclass_class(op::setclass(0, 0x3ff, 0)) == 0x3ff);
  CHECK(op::extend_subop(op::release_mlock(9)) == 1 && op::extend_value(op::release_mlock(9)) == 9 && op::wide_offset(op::setstreamid(0x30)) == 0x30);
}

void test_push_buffer() {
  DmaArena arena;
  {
    NvTegraPushBuffer pb;
    CHECK(pb.initialize(arena, true));
    CHECK(pb.valid() && pb.bus() < (uint64_t{1} << 32) && (pb.bus() & 0xFFF) == 0);
    CHECK(pb.word(1022) == 0x50000000);   // RESTART(0) after the 511 slots
    CHECK(pb.slot() == 0 && pb.position() == 0 && pb.free_slots() == 510);
    pb.push(1, 2);
    CHECK(pb.word(0) == 1 && pb.word(1) == 2 && pb.position() == 8 && pb.used_slots() == 1);
    // Fill to slot 510, then a wide push needs the padding slot.
    while (pb.slot() != 510) pb.push(3, 4);
    CHECK(pb.free_slots() == 0);
    pb.release_slots(510);
    CHECK(pb.free_slots() == 510);
    NvTegraPushCounter counter(pb.slot());
    counter.push_wide(5, 6, 7, 8);
    CHECK(counter.slots() == 3);
    pb.push_wide(5, 6, 7, 8);
    CHECK(pb.word(1020) == op::kPadRestart && pb.word(1021) == op::kPadData);
    CHECK(pb.word(0) == 5 && pb.word(1) == 6 && pb.word(2) == 7 && pb.word(3) == 8 && pb.slot() == 2 && pb.used_slots() == 3);
    NvTegraPushCounter mid(5);
    mid.push(0, 0);
    mid.push_wide(0, 0, 0, 0);
    CHECK(mid.slots() == 3);
    pb.rewrite_slot(0, op::kCancelledSlotWord, op::kCancelledSlotWord);
    CHECK(pb.word(0) == op::kCancelledSlotWord && pb.word(1) == op::kCancelledSlotWord);
    pb.reset();
    CHECK(pb.slot() == 0 && pb.used_slots() == 0 && pb.word(1022) == 0x50000000);
    pb.release();
    CHECK(!pb.valid());
  }
  CHECK(arena.live_device_allocations() == 0);
  // Out of memory: initialize() fails, nothing is left allocated.
  arena.fail_after(0);
  {
    NvTegraPushBuffer pb;
    CHECK(!pb.initialize(arena, false));
    CHECK(!pb.valid());
  }
  arena.fail_after(-1);
  CHECK(arena.live_device_allocations() == 0);
}

void test_compare() {
  CHECK(syncpoint_reached(5, 5) && syncpoint_reached(6, 5) && !syncpoint_reached(4, 5));
  CHECK(syncpoint_reached(2, 0xFFFFFFFEu) && !syncpoint_reached(0xFFFFFFFEu, 2));
  CHECK(syncpoint_reached(0x80000000u, 1) && !syncpoint_reached(0x80000001u, 1));
}

NvTegraSyncpoints::Config sync_config(FakeNvTegraHost1x& model, uint32_t first = 0, uint32_t count = 0, uint32_t lines = 1, bool hypervisor = true) {
  NvTegraSyncpoints::Config c;
  c.soc = &model.info();
  c.sync = &model;
  c.hypervisor = hypervisor && model.info().wide() ? &model.hypervisor : nullptr;
  c.first = first;
  c.count = count ? count : model.info().syncpoints;
  c.lines = lines;
  return c;
}

void test_configure() {
  DmaArena arena;
  FakeNvTegraHost1x model(NvTegraSoc::Tegra210, arena);
  NvTegraSyncpoints s;
  CHECK(!s.configure(sync_config(model, 0, 193)));
  CHECK(!s.configure(sync_config(model, 190, 3)));
  CHECK(!s.configure(sync_config(model, 0, 0, 0)));
  CHECK(!s.configure(sync_config(model, 0, 0, 9)));
  NvTegraSyncpoints::Config none;
  CHECK(!s.configure(none));
  CHECK(s.configure(sync_config(model, 10, 20)));
  CHECK(s.first() == 10 && s.count() == 20 && s.owns(10) && s.owns(29) && !s.owns(30) && !s.owns(9));
  CHECK(model.writes().empty());   // configure touches no register
}

void test_initialize_hw05() {
  DmaArena arena;
  FakeNvTegraHost1x model(NvTegraSoc::Tegra210, arena);
  const NvTegraHost1xLayout& l = model.layout();
  model.poke_syncpoint(3, 77);    // left by the firmware
  NvTegraSyncpoints s;
  CHECK(s.configure(sync_config(model)));
  s.initialize_hardware();
  // Every owned threshold interrupt disabled and its status cleared, per word; the values written back (77 stays 77).
  for (uint32_t w = 0; w < 6; ++w) CHECK(model.wrote(l.int_disable(w), 0xFFFFFFFF) && model.wrote(l.int_status(w), 0xFFFFFFFF));
  CHECK(model.wrote(l.syncpt(3), 77) && model.syncpoint(3) == 77);
  CHECK(model.write_count(l.syncpt(0)) == 1);
  // Bases restored (64 on HW05).
  CHECK(model.write_count(l.syncpt_base_register(63)) == 1);
  // Allocation: 0 is never handed out; then in order.
  Optional<uint32_t> a = s.allocate();
  CHECK(a.has_value() && *a == 1);
  Optional<uint32_t> b = s.allocate();
  CHECK(b.has_value() && *b == 2);
  s.free(1);
  Optional<uint32_t> c = s.allocate();
  CHECK(c.has_value() && *c == 1);
  CHECK(s.max(3) == 77);
  // CPU increments move value and max.
  Optional<uint32_t> d = s.allocate();
  CHECK(d.has_value() && *d == 3);
  s.cpu_increment(3);
  CHECK(model.syncpoint(3) == 78 && s.max(3) == 78 && s.read(3) == 78 && s.idle(3));
  CHECK(s.add_to_max(3, 5) == 83 && !s.idle(3));
  s.cpu_increment_counted(3);
  CHECK(model.syncpoint(3) == 79 && s.max(3) == 83);
  // Thresholds: arm writes THRESH then ENABLE; reached already: returns true and leaves it disarmed.
  model.clear_writes();
  CHECK(!s.arm(3, 81));
  CHECK(model.threshold(3) == 81 && model.enabled(3));
  const auto w = model.writes();
  CHECK(w.size() == 2 && w[0].offset == l.int_thresh(3) && w[0].value == 81 && w[1].offset == l.int_enable(0) && w[1].value == 1u << 3);
  CHECK(!s.service_all());
  s.cpu_increment_counted(3);
  s.cpu_increment_counted(3);
  CHECK(model.status(3));
  CHECK(s.service_line(0));
  CHECK(!model.enabled(3) && !model.status(3));
  CHECK(s.take_pending(0) == 1u << 3 && s.take_pending(0) == 0);
  CHECK(s.arm(3, 80));   // 81 >= 80
  CHECK(!model.enabled(3) && !model.status(3));
  // Lock and free.
  s.lock(3);
  CHECK(s.locked(3));
  s.free(3);
  CHECK(!s.locked(3) && !s.allocated(3) && s.max(3) == model.syncpoint(3));
  // Exhaustion: 191 syncpoints (0 is never given).
  NvTegraSyncpoints t;
  CHECK(t.configure(sync_config(model)));
  uint32_t got = 0;
  while (t.allocate().has_value()) ++got;
  CHECK(got == 191);
  // Bases.
  Optional<uint32_t> base = t.allocate_base();
  CHECK(base.has_value() && *base == 0);
  t.free_base(0);
  CHECK(t.base_count() == 64);
  expect_clean(model);
}

void test_vblank_reservation() {
  DmaArena arena;
  FakeNvTegraHost1x model(NvTegraSoc::Tegra20, arena);
  NvTegraSyncpoints s;
  CHECK(s.configure(sync_config(model)));
  s.initialize_hardware();
  CHECK(s.reserved(26) && s.reserved(27));
  uint32_t got = 0;
  bool saw_vblank = false;
  while (true) {
    Optional<uint32_t> id = s.allocate();
    if (!id.has_value()) break;
    saw_vblank |= *id == 26 || *id == 27;
    ++got;
  }
  CHECK(got == 29 && !saw_vblank);   // 32 minus 0, 26 and 27
  s.release_vblank_reservation(1);
  Optional<uint32_t> id = s.allocate();
  CHECK(id.has_value() && *id == 27);
  // Tegra124 reserves none.
  FakeNvTegraHost1x model124(NvTegraSoc::Tegra124, arena);
  NvTegraSyncpoints u;
  CHECK(u.configure(sync_config(model124)));
  CHECK(!u.reserved(26));
  expect_clean(model);
}

void test_initialize_hw06_and_hw08() {
  DmaArena arena;
  {
    FakeNvTegraHost1x model(NvTegraSoc::Tegra186, arena);
    const NvTegraHost1xLayout& l = model.layout();
    NvTegraSyncpoints s;
    CHECK(s.configure(sync_config(model, 32, 64)));
    s.initialize_hardware();
    // Only the owned words: 1 and 2; CH_APP "none" before the value; PROT_EN on.
    CHECK(model.wrote(l.int_disable(1), 0xFFFFFFFF) && model.wrote(l.int_disable(2), 0xFFFFFFFF) && model.write_count(l.int_disable(0)) == 0);
    CHECK(model.write_count(l.int_disable(3)) == 0);
    CHECK(model.ch_app(32) == kChAppNone && model.write_count(l.ch_app(31)) == 0 && model.write_count(l.syncpt(31)) == 0);
    CHECK(model.hypervisor.peek(l.syncpt_prot_en) == kSyncptProtEnChEn);
    const auto w = model.writes();
    int app = -1, value = -1;
    for (int i = 0; i < static_cast<int>(w.size()); ++i) {
      if (w[i].offset == l.ch_app(40) && app < 0) app = i;
      if (w[i].offset == l.syncpt(40) && value < 0) value = i;
    }
    CHECK(app >= 0 && value > app);
    // One line: every word on it (14.1, Tegra186/194).
    CHECK(s.line_serves(0, 0) && s.line_serves(0, 17) && !s.line_serves(1, 0));
    // A partial word: bits of word 1 owned = all (32..63), word 0 none. Status of a foreign syncpoint is not touched.
    model.poke_syncpoint(5, 0);
    model.clear_writes();
    CHECK(s.arm(5, 1) && model.writes().empty());   // not owned: "reached", no register touched
    expect_clean(model);
  }
  {
    FakeNvTegraHost1x model(NvTegraSoc::Tegra234, arena);
    const NvTegraHost1xLayout& l = model.layout();
    NvTegraSyncpoints s;
    CHECK(s.configure(sync_config(model, 0, 0, 8)));
    s.initialize_hardware();
    CHECK(model.intr_dest(0) == 0 && model.intr_dest(63) == 0 && model.intr_dest(64) == 1 && model.intr_dest(511) == 7 && model.intr_dest(512) == 0);
    CHECK(model.intr_dest(1023) == 7);
    // Line k serves the word pairs (2m, 2m+1), m = k mod 8 (14.1).
    CHECK(s.line_serves(0, 0) && s.line_serves(0, 1) && s.line_serves(1, 2) && s.line_serves(1, 3) && s.line_serves(7, 15) && s.line_serves(0, 16));
    CHECK(!s.line_serves(0, 2) && !s.line_serves(8, 0) && !s.line_serves(0, 32));
    // A threshold on syncpoint 70 (word 2, INTR_DEST 1) is served by line 1, not line 0.
    Optional<uint32_t> id;
    for (uint32_t i = 0; i < 70; ++i) id = s.allocate();
    CHECK(id.has_value() && *id == 70);
    CHECK(!s.arm(70, model.syncpoint(70) + 1));
    s.cpu_increment(70);
    CHECK(model.status(70));
    CHECK(!s.service_line(0));
    CHECK(model.status(70));
    CHECK(s.service_line(1));
    CHECK(!model.status(70) && s.take_pending(2) == 1u << (70 % 32));
    CHECK(model.hypervisor.peek(l.syncpt_prot_en) == kSyncptProtEnChEn);
    // Without the hypervisor aperture (a guest), PROT_EN is not written.
    FakeNvTegraHost1x guest(NvTegraSoc::Tegra234, arena);
    NvTegraSyncpoints g;
    CHECK(g.configure(sync_config(guest, 256, 256, 1, false)));
    g.initialize_hardware();
    CHECK(guest.hypervisor.writes().empty());
    CHECK(guest.write_count(l.syncpt(255)) == 0 && guest.write_count(l.syncpt(256)) == 1 && guest.write_count(l.syncpt(512)) == 0);
    expect_clean(model);
    expect_clean(guest);
  }
}

void test_save_restore() {
  DmaArena arena;
  FakeNvTegraHost1x model(NvTegraSoc::Tegra124, arena);
  const NvTegraHost1xLayout& l = model.layout();
  NvTegraSyncpoints s;
  CHECK(s.configure(sync_config(model)));
  s.initialize_hardware();
  Optional<uint32_t> id = s.allocate();
  CHECK(id.has_value());
  for (int i = 0; i < 5; ++i) s.cpu_increment(*id);
  CHECK(!s.arm(*id, 100));
  s.save();
  CHECK(!model.enabled(*id));
  // The power went: the registers read 0.
  for (uint32_t i = 0; i < 192; ++i) model.poke_syncpoint(i, 0);
  model.clear_writes();
  s.restore();
  CHECK(model.syncpoint(*id) == 5 && model.wrote(l.syncpt(*id), 5));
  expect_clean(model);
}

void test_dead_device() {
  DmaArena arena;
  FakeNvTegraHost1x model(NvTegraSoc::Tegra210, arena);
  NvTegraSyncpoints s;
  CHECK(s.configure(sync_config(model)));
  s.initialize_hardware();
  Optional<uint32_t> id = s.allocate();
  CHECK(id.has_value());
  model.set_dead(true);
  // All-ones status: only owned bits are taken, and the routine claims them (the driver then finds nothing reached on update).
  CHECK(s.read(*id) == 0xFFFFFFFFu);
  (void)s.service_line(0);
  model.set_dead(false);
  expect_clean(model);
}

}  // namespace

int main() {
  test_soc_table();
  test_tables();
  test_layout();
  test_opcodes();
  test_push_buffer();
  test_compare();
  test_configure();
  test_initialize_hw05();
  test_vblank_reservation();
  test_initialize_hw06_and_hw08();
  test_save_restore();
  test_dead_device();
  if (g_failed) {
    printf("NvTegraSyncpointTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvTegraSyncpointTest: all passed\n");
  return 0;
}
