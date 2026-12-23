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

// Host test of docs/Hardware/Intel/XeHPG.md section 14 (IntelXeHpgInterrupts.cpp) against the interrupt model of
// tests/FakeIntelXeHpgIrq.hpp: the reset and enable sequences of 14.1 (tile master first and last, the split GuC mask, GU_MISC GSE),
// the handler of 14.2 (tile bits, GFX_MSTR_IRQ write-back, both banks, identities that never become valid, all-ones), the hardware errors
// of 14.3 (each severity, blank registers, the CSC failure, errors latched before load), Meteor Lake's two GuCs and media engines, and
// several threads using the object at once.
#include <stdio.h>
#include <atomic>
#include <memory>
#include <thread>
#include <vector>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "FakeIntelXeHpgIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgInterrupts.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::EngineClass;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl(xehpgtest::FakeXeHpgBar0& bar0) {
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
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

// The index of the first write of `offset` with `value` at or after `from`, or SIZE_MAX.
size_t find_write(const drivertest::RegisterModel& regs, uint64_t offset, uint64_t value, size_t from = 0) {
  const auto w = regs.writes();
  for (size_t i = from; i < w.size(); ++i) {
    if (w[i].offset == offset && w[i].value == value) return i;
  }
  return SIZE_MAX;
}

struct Dg2Rig {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0{time};
  xehpgtest::FakeXeHpgIrq irq{bar0.regs};
  XeHpgIdentity id = dg2();
  XeHpgTopology t;
  XeHpgEngineList engines;
  std::unique_ptr<xehpgtest::GtRig> gt;
  Dg2Rig() {
    bar0.configure_dg2_g10();
    t = topo(id, GtKind::Primary, 0xFFFFFFFF);
    if (list_engines(t, nullptr, &engines) != XeHpgStatus::Ok) printf("list failed\n");
    gt = std::make_unique<xehpgtest::GtRig>(bar0, time, id, false, steer_topology(t, true));
  }
};

struct Display final : IXeHpgDisplayInterrupt {
  uint32_t calls = 0;
  void handle_display_interrupt() override { ++calls; }
};

void test_engine_set() {
  Dg2Rig r;
  const hardware::intel_mem::EngineSet s = IntelXeHpgInterrupts::engine_set(r.engines, nullptr);
  CHECK(s.render == 1 && s.copy == 1 && s.compute == 0xF && s.video == 0x5 && s.video_enhance == 0x3 && !s.gsc);
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  const XeHpgIdentity m = mtl(bar0);
  XeHpgEngineList primary, media;
  CHECK(list_engines(topo(m, GtKind::Primary, 0xFF), nullptr, &primary) == XeHpgStatus::Ok);
  CHECK(list_engines(topo(m, GtKind::Media, 0), nullptr, &media) == XeHpgStatus::Ok);
  const hardware::intel_mem::EngineSet ms = IntelXeHpgInterrupts::engine_set(primary, &media);
  CHECK(ms.render == 1 && ms.compute == 1 && ms.video == 0x5 && ms.video_enhance == 0x1 && ms.gsc);
}

void test_reset_and_enable_dg2() {
  Dg2Rig r;
  // A non-fatal GT error latched before the driver loaded.
  r.irq.raise_error(1, irq::kErrorGt);
  XeHpgInterruptOptions o;
  o.guc = true;
  o.opregion = true;
  IntelXeHpgInterrupts ints(r.id, r.engines, nullptr, r.gt->uncore, nullptr, o);
  CHECK(ints.enable() == XeHpgStatus::NotReady);
  r.bar0.regs.clear_log();
  XeHpgHardwareErrors latched;
  CHECK(ints.reset(&latched) == XeHpgStatus::Ok);
  // 14.1 step 1: the tile master off first, every enable 0 and mask all-ones, GFX_MSTR_IRQ written back last.
  CHECK(r.bar0.regs.writes()[0].offset == irq::kTileMaster && r.bar0.regs.writes()[0].value == 0);
  for (uint32_t e : {0x190030u, 0x190034u, 0x190038u, 0x190040u, 0x190044u, 0x190048u}) CHECK(r.bar0.regs.peek(e) == 0);
  for (uint32_t m : {0x190090u, 0x1900a0u, 0x1900a8u, 0x1900acu, 0x1900b0u, 0x1900b4u, 0x1900d0u, 0x1900d4u, 0x1900e4u, 0x1900e8u, 0x1900f0u,
                     0x1900f4u, 0x190100u, 0x190104u}) {
    CHECK(r.bar0.regs.peek(m) == 0xFFFFFFFFu);
  }
  for (uint32_t base : {irq::kPcuIrq, irq::kGuMiscIrq}) {
    CHECK(r.bar0.regs.peek(base + irq::kImr) == 0xFFFFFFFFu && r.bar0.regs.peek(base + irq::kIer) == 0);
    CHECK(r.bar0.regs.writes_to(base + irq::kIir).size() == 2);
  }
  CHECK(r.bar0.regs.writes().back().offset == irq::kMasterControl);
  CHECK(latched.reported == 2 && latched.source[1] == irq::kErrorGt && latched.blank == 0 && !latched.csc_failed);
  CHECK(r.bar0.regs.peek(0x100178) == 0);   // cleared by writing the value back
  CHECK(ints.error_count(ErrorSeverity::NonFatal) == 1 && ints.error_count(ErrorSeverity::Fatal) == 0);

  r.bar0.regs.clear_log();
  CHECK(ints.enable() == XeHpgStatus::Ok);
  // 14.1 step 2 with the GuC submitting: event bit 0 in both halves of the enables, the complement in the masks of existing engines.
  CHECK(r.bar0.regs.peek(0x190030) == ((1u << 16) | 1u));
  CHECK(r.bar0.regs.peek(0x190034) == ((1u << 16) | 1u));
  CHECK(r.bar0.regs.peek(0x190048) == (1u << 16));
  CHECK(r.bar0.regs.peek(0x190090) == 0xFFFEFFFFu);                 // RCS0: bits 31:16
  CHECK(r.bar0.regs.peek(0x1900a0) == 0xFFFEFFFFu);                 // BCS0
  CHECK(r.bar0.regs.peek(0x1900a8) == 0xFFFEFFFFu);                 // VCS0 (upper), VCS1 absent
  CHECK(r.bar0.regs.peek(0x1900ac) == 0xFFFEFFFFu);                 // VCS2
  CHECK(r.bar0.regs.peek(0x1900d0) == 0xFFFEFFFEu);                 // VECS0 and VECS1
  CHECK(r.bar0.regs.peek(0x190100) == 0xFFFEFFFEu && r.bar0.regs.peek(0x190104) == 0xFFFEFFFEu);   // CCS0-3
  // Step 3: the shared GuC enable field, the primary GuC's half of the mask.
  CHECK(r.bar0.regs.peek(0x190038) == (uint32_t{irq::kGucToHost} << 16));
  CHECK(r.bar0.regs.peek(0x1900e8) == 0x7FFFFFFFu);
  // Step 4: GSE.
  CHECK(r.bar0.regs.peek(irq::kGuMiscIrq + irq::kImr) == ~irq::kGuMiscGse);
  CHECK(r.bar0.regs.peek(irq::kGuMiscIrq + irq::kIer) == irq::kGuMiscGse);
  // Step 5: the tile master last.
  CHECK(r.bar0.regs.writes().back().offset == irq::kTileMaster && r.bar0.regs.writes().back().value == irq::kTileMasterEnable);
  CHECK(r.irq.master_enabled());
  // RING_IMR of every engine: all masked (GuC mode, nobody waits), HWSTAM all-ones from the reset.
  CHECK(r.bar0.regs.peek(0x2000 + 0xa8) == 0xFFFFFFFFu && r.bar0.regs.peek(0x2000 + 0x98) == 0xFFFFFFFFu);
  CHECK(ints.add_waiter(EngineClass::Render, 0) == XeHpgStatus::Ok);
  CHECK(r.bar0.regs.peek(0x2000 + 0xa8) == 0xFFFFFFFEu);
  CHECK(ints.remove_waiter(EngineClass::Render, 0) == XeHpgStatus::Ok);
  CHECK(ints.add_waiter(EngineClass::Compute, 9) == XeHpgStatus::BadArgument);
  // The media GuC does not exist on DG2.
  CHECK(ints.set_guc_events(GtKind::Media, irq::kGucToHost) == XeHpgStatus::Unsupported);
  CHECK(ints.set_guc_events(GtKind::Primary, 0) == XeHpgStatus::Ok);
  CHECK(r.bar0.regs.peek(0x190038) == 0 && r.bar0.regs.peek(0x1900e8) == 0xFFFFFFFFu);

  // Execlist mode: events 0, 3, 8 and 11.
  Dg2Rig e;
  XeHpgInterruptOptions eo;
  eo.execlists = true;
  IntelXeHpgInterrupts ex(e.id, e.engines, nullptr, e.gt->uncore, nullptr, eo);
  CHECK(ex.reset() == XeHpgStatus::Ok && ex.enable() == XeHpgStatus::Ok);
  CHECK(e.bar0.regs.peek(0x190030) == ((0x0909u << 16) | 0x0909u));
  CHECK(e.bar0.regs.peek(0x190090) == ((uint32_t{static_cast<uint16_t>(~0x0909u)} << 16) | 0xFFFFu));
  CHECK(e.bar0.regs.peek(0x190038) == 0 && e.bar0.regs.peek(0x1900e8) == 0xFFFFFFFFu);   // no GuC
  CHECK(e.bar0.regs.peek(irq::kGuMiscIrq + irq::kImr) == 0xFFFFFFFFu);                   // no opregion: GSE stays masked
  CHECK(e.bar0.regs.peek(0x2000 + 0xa8) == ~uint32_t{(1u << 8) | (1u << 3)});            // context switch and error unmasked
}

void test_handler_dg2() {
  Dg2Rig r;
  Display display;
  XeHpgInterruptOptions o;
  o.guc = true;
  o.display = &display;
  IntelXeHpgInterrupts ints(r.id, r.engines, nullptr, r.gt->uncore, nullptr, o);
  CHECK(ints.reset() == XeHpgStatus::Ok && ints.enable() == XeHpgStatus::Ok);

  // Nothing pending: not ours, the master is enabled again at once.
  uint32_t master = 0;
  r.bar0.regs.clear_log();
  CHECK(ints.top_half(&master) == IrqClaim::NotOurs);
  CHECK(r.bar0.regs.wrote_exactly({{irq::kTileMaster, 0}, {irq::kTileMaster, irq::kTileMasterEnable}}));
  CHECK(r.irq.master_enabled());

  // RCS0 user interrupt (DW0 bit 0), VCS2 (DW1 bit 2), the GuC (DW0 bit 25, class 4 instance 0), CCS3 (DW0 bit 7).
  r.irq.raise_engine(0, 0, 0, 0, 1);
  r.irq.raise_engine(1, 2, 1, 2, 1);
  r.irq.raise_engine(0, 25, 4, 0, irq::kGucToHost);
  r.irq.raise_engine(0, 7, 5, 3, 1);
  r.irq.raise_display();
  CHECK(r.irq.line_asserted());
  r.bar0.regs.clear_log();
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  CHECK((master & 3u) == 3u && (master & irq::kMasterDisplay));
  // 14.2 steps 1 and 2: disable, read, tile bits back, GFX_MSTR_IRQ read and written back.
  CHECK(r.bar0.regs.wrote_exactly({{irq::kTileMaster, 0}, {irq::kTileMaster, 1}, {irq::kMasterControl, master}}));
  CHECK(!r.irq.master_enabled());
  XeHpgInterruptReport report;
  r.bar0.regs.clear_log();
  CHECK(ints.service(master, &report) == XeHpgStatus::Ok);
  CHECK(report.gt.events_of(EngineClass::Render, 0) == 1);
  CHECK(report.gt.events_of(EngineClass::Video, 2) == 1);
  CHECK(report.gt.events_of(EngineClass::Compute, 3) == 1);
  CHECK(report.gt.other_count == 1 && report.gt.others[0].source == 0 && report.gt.others[0].events == irq::kGucToHost);
  CHECK(report.gt.lost_identities == 0);
  CHECK(display.calls == 1 && report.display_handled && !report.display);
  // Step 3: selector, identity written back, then the DW value written back; bank 0 before bank 1.
  const size_t sel = find_write(r.bar0.regs, 0x190070, 1);
  const size_t dw0 = find_write(r.bar0.regs, 0x190018, (1u << 0) | (1u << 7) | (1u << 25));
  const size_t sel1 = find_write(r.bar0.regs, 0x190074, 1u << 2);
  CHECK(sel != SIZE_MAX && dw0 != SIZE_MAX && sel1 != SIZE_MAX && sel < dw0 && dw0 < sel1);
  CHECK(r.bar0.regs.peek(0x190018) == 0 && r.bar0.regs.peek(0x19001c) == 0);
  CHECK(r.bar0.regs.peek(0x190060) == 0 && r.bar0.regs.peek(0x190064) == 0);
  CHECK(r.irq.pending_identities() == 0 && r.irq.bad_selector_writes() == 0);
  // Step 7: the master enabled again, last.
  CHECK(r.bar0.regs.writes().back().offset == irq::kTileMaster && r.bar0.regs.writes().back().value == irq::kTileMasterEnable);
  CHECK(!r.irq.line_asserted());

  // An identity that takes a few reads to become valid, then one that never does (100 us, the event is lost, the DW still cleared).
  r.irq.identity_delay_reads = 5;
  r.irq.raise_engine(0, 15, 3, 0, 1);
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  CHECK(ints.service(master, &report) == XeHpgStatus::Ok);
  CHECK(report.gt.events_of(EngineClass::Copy, 0) == 1 && report.gt.lost_identities == 0);
  r.irq.identity_delay_reads = 0;
  r.irq.never_valid = true;
  r.irq.raise_engine(0, 0, 0, 0, 1);
  const uint64_t before = r.time.now_us();
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  CHECK(ints.service(master, &report) == XeHpgStatus::Ok);
  CHECK(report.gt.lost_identities == 1 && r.time.now_us() - before >= IntelXeHpgInterrupts::kIdentityTimeoutUs);
  CHECK(r.bar0.regs.peek(0x190018) == 0 && r.irq.master_enabled());
  r.irq.never_valid = false;

  // GU_MISC: the IIR read and written back.
  r.irq.raise_gu_misc(irq::kGuMiscGse);
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  CHECK(ints.service(master, &report) == XeHpgStatus::Ok);
  CHECK(report.gu_misc == irq::kGuMiscGse && r.bar0.regs.peek(irq::kGuMiscIrq + irq::kIir) == 0);

  // PCIe containment: GFX_MSTR_IRQ all-ones. Handled, nothing written back, the master stays disabled.
  r.irq.raise_engine(0, 0, 0, 0, 1);
  r.irq.master_all_ones = true;
  r.bar0.regs.clear_log();
  CHECK(ints.top_half(&master) == IrqClaim::Unreachable && master == 0xFFFFFFFFu);
  CHECK(r.bar0.regs.writes_to(irq::kMasterControl).empty() && !r.irq.master_enabled());
  CHECK(ints.service(master, &report) == XeHpgStatus::Dead);
  r.irq.master_all_ones = false;
  // A dead device in the top half.
  r.bar0.regs.set_dead(true);
  CHECK(ints.top_half(&master) == IrqClaim::Unreachable);
  CHECK(ints.reset() == XeHpgStatus::Dead);
  CHECK(ints.enable() == XeHpgStatus::NotReady);   // the failed reset leaves nothing to enable
}

void test_display_without_handler() {
  Dg2Rig r;
  IntelXeHpgInterrupts ints(r.id, r.engines, nullptr, r.gt->uncore, nullptr, XeHpgInterruptOptions{});
  CHECK(ints.reset() == XeHpgStatus::Ok && ints.enable() == XeHpgStatus::Ok);
  r.irq.raise_display();
  uint32_t master = 0;
  XeHpgInterruptReport report;
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  CHECK(ints.service(master, &report) == XeHpgStatus::Ok);
  CHECK(report.display && !report.display_handled && r.irq.master_enabled());
}

void test_hardware_errors() {
  Dg2Rig r;
  IntelXeHpgInterrupts ints(r.id, r.engines, nullptr, r.gt->uncore, nullptr, XeHpgInterruptOptions{});
  CHECK(ints.reset() == XeHpgStatus::Ok && ints.enable() == XeHpgStatus::Ok);
  // A correctable GT and SoC error, and a fatal bit whose register is blank.
  r.irq.raise_error(0, irq::kErrorGt | irq::kErrorSoc);
  r.irq.raise_blank_error(2);
  uint32_t master = 0;
  XeHpgInterruptReport report;
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  r.bar0.regs.clear_log();
  CHECK(ints.service(master, &report) == XeHpgStatus::Ok);
  CHECK(report.errors.reported == 0b101 && report.errors.blank == 0b100);
  CHECK(report.errors.source[0] == (irq::kErrorGt | irq::kErrorSoc) && report.errors.source[2] == 0 && !report.errors.csc_failed);
  CHECK(r.bar0.regs.writes_to(0x10017c).size() == 1 && r.bar0.regs.writes_to(0x10017c).back() == (irq::kErrorGt | irq::kErrorSoc));
  CHECK(r.bar0.regs.writes_to(0x100174).empty());   // a blank register is not written
  CHECK(r.bar0.regs.peek(0x10017c) == 0);
  CHECK(ints.error_count(ErrorSeverity::Correctable) == 1 && ints.error_count(ErrorSeverity::Fatal) == 1);
  CHECK(r.irq.master_enabled());
  // The CSC firmware failed: the register is cleared, the master stays off, the device is not used again.
  r.irq.raise_error(2, irq::kErrorCsc);
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  CHECK(ints.service(master, &report) == XeHpgStatus::FirmwareFailed);
  CHECK(report.errors.csc_failed && r.bar0.regs.peek(0x100174) == 0);
  CHECK(!r.irq.master_enabled() && ints.firmware_failed());
  CHECK(ints.enable() == XeHpgStatus::FirmwareFailed);
  // At probe: a latched CSC failure makes reset() report it.
  Dg2Rig p;
  p.irq.raise_error(1, irq::kErrorCsc | irq::kErrorSoc);
  IntelXeHpgInterrupts probe(p.id, p.engines, nullptr, p.gt->uncore, nullptr, XeHpgInterruptOptions{});
  XeHpgHardwareErrors latched;
  CHECK(probe.reset(&latched) == XeHpgStatus::FirmwareFailed);
  CHECK(latched.csc_failed && latched.source[1] == (irq::kErrorCsc | irq::kErrorSoc));
  CHECK(p.bar0.regs.writes().back().offset == irq::kMasterControl);   // GFX_MSTR_IRQ still written back
  CHECK(probe.enable() == XeHpgStatus::FirmwareFailed);
  // The function alone: a source register that reads all-ones.
  Dg2Rig d;
  d.bar0.regs.poke(0x100178, 0xFFFFFFFFu);
  XeHpgHardwareErrors e;
  CHECK(handle_hardware_errors(d.id, d.bar0.regs, 1u << 27, &e) == XeHpgStatus::Dead);
  CHECK(handle_hardware_errors(XeHpgIdentity{}, d.bar0.regs, 1u << 27, &e) == XeHpgStatus::BadArgument);
  CHECK(handle_hardware_errors(d.id, d.bar0.regs, 0, &e) == XeHpgStatus::Ok && !e.any());
}

void test_meteor_lake() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  xehpgtest::FakeXeHpgIrq irqm(bar0.regs);
  const XeHpgIdentity m = mtl(bar0);
  const XeHpgTopology pt = topo(m, GtKind::Primary, 0xFF), mt = topo(m, GtKind::Media, 0);
  XeHpgEngineList primary, media;
  CHECK(list_engines(pt, nullptr, &primary) == XeHpgStatus::Ok);
  CHECK(list_engines(mt, nullptr, &media) == XeHpgStatus::Ok);
  xehpgtest::GtRig pg(bar0, time, m, false, steer_topology(pt, true));
  xehpgtest::GtRig mg(bar0, time, m, true, {}, {0x05, 0x01});
  XeHpgInterruptOptions o;
  o.guc = true;
  o.media_guc = true;
  // A media engine list without its uncore is refused.
  IntelXeHpgInterrupts bad(m, primary, &media, pg.uncore, nullptr, o);
  CHECK(bad.reset() == XeHpgStatus::BadArgument);
  IntelXeHpgInterrupts ints(m, primary, &media, pg.uncore, &mg.uncore, o);
  CHECK(ints.set_guc_events(GtKind::Primary, 1) == XeHpgStatus::NotReady);
  // A hardware error bit on an integrated part: nothing read (14.3: not used there).
  irqm.raise_blank_error(1);
  XeHpgHardwareErrors latched;
  CHECK(ints.reset(&latched) == XeHpgStatus::Ok && !latched.any());
  CHECK(bar0.regs.read_count(0x100178) == 0);
  CHECK(ints.enable() == XeHpgStatus::Ok);
  // Both GuCs: one enable field, each its own half of the mask.
  CHECK(bar0.regs.peek(0x190038) == (uint32_t{irq::kGucToHost} << 16));
  CHECK(bar0.regs.peek(0x1900e8) == 0x7FFF7FFFu);
  // The media GuC alone switched off: the primary's half and the shared field stay.
  CHECK(ints.set_guc_events(GtKind::Media, 0) == XeHpgStatus::Ok);
  CHECK(bar0.regs.peek(0x1900e8) == 0x7FFFFFFFu && bar0.regs.peek(0x190038) == (uint32_t{irq::kGucToHost} << 16));
  CHECK(ints.set_guc_events(GtKind::Media, irq::kGucToHost) == XeHpgStatus::Ok);
  // The GSC engine's enable and mask (class 4 instance 6 in the identity), the media engines' masks.
  CHECK(bar0.regs.peek(0x190044) == (1u << 16) && bar0.regs.peek(0x1900f4) == 0xFFFEFFFFu);
  CHECK(bar0.regs.peek(0x1900a8) == 0xFFFEFFFFu && bar0.regs.peek(0x1900ac) == 0xFFFEFFFFu && bar0.regs.peek(0x1900d0) == 0xFFFEFFFFu);
  // RING_IMR of a media engine is written at its plain engine offset (engine offsets are not moved on the media GT).
  CHECK(ints.add_waiter(EngineClass::Video, 2) == XeHpgStatus::Ok);
  CHECK(bar0.regs.peek(0x1d0000 + 0xa8) == 0xFFFFFFFEu);
  // The media GuC (DW0 bit 24, class 4 instance 16), VCS0 of the media GT, the GSC engine.
  irqm.raise_engine(0, 24, 4, 16, irq::kGucToHost);
  irqm.raise_engine(1, 0, 1, 0, 1);
  irqm.raise_engine(0, 31, 4, 6, 1);
  uint32_t master = 0;
  XeHpgInterruptReport report;
  CHECK(ints.top_half(&master) == IrqClaim::Pending);
  CHECK(ints.service(master, &report) == XeHpgStatus::Ok);
  CHECK(report.gt.events_of(EngineClass::Video, 0) == 1 && report.gt.events_of(EngineClass::Other, 0) == 1);
  CHECK(report.gt.other_count == 1 && report.gt.others[0].source == 16);
  CHECK(irqm.master_enabled() && !irqm.line_asserted());
}

void test_threads() {
  Dg2Rig r;
  IntelXeHpgInterrupts ints(r.id, r.engines, nullptr, r.gt->uncore, nullptr, XeHpgInterruptOptions{});
  CHECK(ints.reset() == XeHpgStatus::Ok && ints.enable() == XeHpgStatus::Ok);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> render_events{0}, failures{0};
  constexpr uint32_t kRounds = 300;
  std::thread handler([&] {
    while (!stop.load()) {
      uint32_t master = 0;
      if (ints.top_half(&master) != IrqClaim::Pending) continue;
      XeHpgInterruptReport report;
      if (ints.service(master, &report) != XeHpgStatus::Ok) failures.fetch_add(1);
      render_events.fetch_add(report.gt.events_of(EngineClass::Render, 0) ? 1 : 0);
    }
  });
  std::vector<std::thread> waiters;
  for (uint32_t t = 0; t < 3; ++t) {
    waiters.emplace_back([&, t] {
      const EngineClass c = t == 0 ? EngineClass::Copy : EngineClass::Compute;
      for (uint32_t i = 0; i < kRounds; ++i) {
        if (ints.add_waiter(c, t) != XeHpgStatus::Ok || ints.remove_waiter(c, t) != XeHpgStatus::Ok) failures.fetch_add(1);
        if (ints.set_guc_events(GtKind::Primary, (i & 1) ? irq::kGucToHost : 0) != XeHpgStatus::Ok) failures.fetch_add(1);
      }
    });
  }
  for (uint32_t i = 0; i < kRounds; ++i) {
    r.irq.raise_engine(0, 0, 0, 0, 1);
    while (r.bar0.regs.peek(0x190018) != 0 && !stop.load()) std::this_thread::yield();
  }
  for (auto& w : waiters) w.join();
  stop.store(true);
  handler.join();
  CHECK(failures.load() == 0);
  CHECK(render_events.load() >= 1 && render_events.load() <= kRounds);
  CHECK(r.irq.pending_identities() == 0);
  for (EngineClass c : {EngineClass::Copy, EngineClass::Compute}) CHECK(ints.engines().waiters(c, 0) == 0);
}

}  // namespace

int main() {
  test_engine_set();
  test_reset_and_enable_dg2();
  test_handler_dg2();
  test_display_without_handler();
  test_hardware_errors();
  test_meteor_lake();
  test_threads();
  if (g_failed) {
    printf("IntelXeHpgInterruptsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgInterruptsTest: all passed\n");
  return 0;
}
