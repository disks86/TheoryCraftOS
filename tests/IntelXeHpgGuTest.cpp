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

// Host test of docs/Hardware/Intel/XeHPG.md 7.1 steps 3 to 5, 15.4, 15.5 and Wa_22010954014 (IntelXeHpgGu.cpp): the driver FLR in its
// order and with each of its waits running out, the boot-firmware wait through the pcode mailbox (busy mailbox, rejected command, three
// minutes, local memory not initialized), the tile count and the device-level clock-gating workaround.
#include <stdio.h>
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgGu.hpp"

using namespace hardware::intel_xehpg;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x5690, 0, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

void test_flr() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  bar0.regs.poke_bits(0x101018, 1u << 31);   // a stale status bit from an earlier reset
  FlrResult r;
  CHECK(IntelXeHpgGu::driver_flr(bar0.regs, time, &r) == XeHpgStatus::Ok);
  CHECK(!r.skipped && r.failed_step == 0);
  CHECK(bar0.flr_count() == 1);
  // 15.4 order: clear GU_DEBUG, set GU_CNTL bit 31, clear GU_DEBUG again.
  CHECK(bar0.regs.wrote_in_order({{0x101018, 1u << 31}, {0x101010, (1u << 31) | (1u << 7)}, {0x101018, 1u << 31}}));
  CHECK((bar0.regs.peek(0x101018) & (1u << 31)) == 0);
  CHECK((bar0.regs.peek(0x101010) & (1u << 7)) != 0);   // LMEM_INIT survives (read-only in the model)
  // FLR disabled by firmware: nothing written.
  bar0.regs.clear_log();
  bar0.regs.poke(0x10100c, 1u << 31);
  CHECK(IntelXeHpgGu::driver_flr(bar0.regs, time, &r) == XeHpgStatus::Ok);
  CHECK(r.skipped && bar0.regs.write_count() == 0);
  bar0.regs.poke(0x10100c, 0);
  // A previous FLR still running: Busy, nothing written, after 3 s.
  bar0.regs.clear_log();
  bar0.regs.poke_bits(0x101010, 1u << 31);
  uint64_t start = time.now_us();
  CHECK(IntelXeHpgGu::driver_flr(bar0.regs, time, &r) == XeHpgStatus::Busy);
  CHECK(r.failed_step == 2 && bar0.regs.write_count() == 0);
  CHECK(time.now_us() - start >= IntelXeHpgGu::kFlrPhaseTimeoutUs);
  bar0.regs.poke_bits(0x101010, 0, 1u << 31);
  // The FLR never finishes.
  bar0.flr_hangs = true;
  CHECK(IntelXeHpgGu::driver_flr(bar0.regs, time, &r) == XeHpgStatus::Timeout);
  CHECK(r.failed_step == 5);
  bar0.regs.poke_bits(0x101010, 0, 1u << 31);
  bar0.flr_hangs = false;
  // The status bit never comes.
  bar0.flr_never_reports = true;
  CHECK(IntelXeHpgGu::driver_flr(bar0.regs, time, &r) == XeHpgStatus::Timeout);
  CHECK(r.failed_step == 6);
  bar0.flr_never_reports = false;
  // Slow but within the limit (2.5 s per phase).
  bar0.flr_busy_us = 2'500'000;
  bar0.flr_done_us = 2'500'000;
  time.advance(10'000'000);
  CHECK(IntelXeHpgGu::driver_flr(bar0.regs, time, &r) == XeHpgStatus::Ok);
  // Dead.
  bar0.regs.set_dead(true);
  CHECK(IntelXeHpgGu::driver_flr(bar0.regs, time) == XeHpgStatus::Dead);
}

void test_boot_firmware() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity id = dg2();
  hardware::intel_mem::IntelMemPcode pcode(bar0.regs, time, id.mem());
  BootFirmwareStatus s;
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(id, pcode, bar0.regs, time, &s) == XeHpgStatus::Ok);
  CHECK(s.complete && s.local_memory_ready && s.attempts == 1 && !s.link_downgraded);
  // The command word: 0x7e, parameter 0, with the busy bit.
  CHECK(bar0.regs.wrote_in_order({{0x138124, (1u << 31) | 0x7e}}));
  // Ready after the fifth command, with a downgraded link.
  xehpgtest::FakeXeHpgBar0 slow(time);
  slow.configure_dg2_g10();
  slow.pcode_ready_after = 5;
  slow.link_downgraded = true;
  hardware::intel_mem::IntelMemPcode p2(slow.regs, time, id.mem());
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(id, p2, slow.regs, time, &s) == XeHpgStatus::Ok);
  CHECK(s.attempts == 5 && s.link_downgraded && s.waited_us >= 4 * IntelXeHpgGu::kBootFirmwarePollUs);
  // Never ready: three minutes.
  xehpgtest::FakeXeHpgBar0 never(time);
  never.configure_dg2_g10();
  never.pcode_ready_after = ~0u;
  hardware::intel_mem::IntelMemPcode p3(never.regs, time, id.mem());
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(id, p3, never.regs, time, &s) == XeHpgStatus::Timeout);
  CHECK(s.waited_us >= IntelXeHpgGu::kBootFirmwareTimeoutUs && !s.complete);
  // A mailbox that never finishes a command keeps being retried until the three minutes are up.
  xehpgtest::FakeXeHpgBar0 stuck(time);
  stuck.configure_dg2_g10();
  stuck.pcode_never_finishes = true;
  hardware::intel_mem::IntelMemPcode p4(stuck.regs, time, id.mem());
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(id, p4, stuck.regs, time, &s) == XeHpgStatus::Timeout);
  // The firmware rejects the command.
  xehpgtest::FakeXeHpgBar0 rejects(time);
  rejects.configure_dg2_g10();
  rejects.pcode_error = 1;
  hardware::intel_mem::IntelMemPcode p5(rejects.regs, time, id.mem());
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(id, p5, rejects.regs, time, &s) == XeHpgStatus::PcodeError);
  CHECK(s.attempts == 1);
  // Local memory not initialized.
  xehpgtest::FakeXeHpgBar0 nolmem(time);
  nolmem.configure_dg2_g10();
  nolmem.regs.poke(0x101010, 0);
  hardware::intel_mem::IntelMemPcode p6(nolmem.regs, time, id.mem());
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(id, p6, nolmem.regs, time, &s) == XeHpgStatus::LocalMemoryNotReady);
  CHECK(s.complete && !s.local_memory_ready);
  // Dead mailbox.
  xehpgtest::FakeXeHpgBar0 dead(time);
  dead.regs.set_dead(true);
  hardware::intel_mem::IntelMemPcode p7(dead.regs, time, id.mem());
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(id, p7, dead.regs, time, &s) == XeHpgStatus::Dead);
  // Integrated parts have no boot firmware to wait for.
  xehpgtest::FakeXeHpgBar0 mtlbar(time);
  mtlbar.configure_mtl();
  XeHpgIdentity mtl;
  CHECK(identify(0x7D55, 0, &mtlbar.regs, &mtl) == XeHpgStatus::Ok);
  hardware::intel_mem::IntelMemPcode p8(mtlbar.regs, time, mtl.mem());
  CHECK(IntelXeHpgGu::wait_for_boot_firmware(mtl, p8, mtlbar.regs, time, &s) == XeHpgStatus::Unsupported);
}

void test_tiles_and_workarounds() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  uint32_t tiles = 0;
  CHECK(IntelXeHpgGu::tile_count(bar0.regs, &tiles) == XeHpgStatus::Ok && tiles == 1);
  bar0.regs.poke(0x101800, 1u << 8);
  CHECK(IntelXeHpgGu::tile_count(bar0.regs, &tiles) == XeHpgStatus::Unsupported && tiles == 2);
  const XeHpgIdentity id = dg2();
  bar0.regs.poke(0x101014, 0x3);
  CHECK(IntelXeHpgGu::apply_device_workarounds(id, bar0.regs) == XeHpgStatus::Ok);
  CHECK(bar0.regs.peek(0x101014) == (0x3u | (1u << 17)));
  // Already set: no write.
  bar0.regs.clear_log();
  CHECK(IntelXeHpgGu::apply_device_workarounds(id, bar0.regs) == XeHpgStatus::Ok);
  CHECK(bar0.regs.writes_to(0x101014).empty());
  // A bit that does not stick.
  bar0.regs.define(0x101014).read_only(1u << 17);
  bar0.regs.poke(0x101014, 0);
  CHECK(IntelXeHpgGu::apply_device_workarounds(id, bar0.regs) == XeHpgStatus::Invalid);
  // Integrated: nothing to do.
  xehpgtest::FakeXeHpgBar0 m(time);
  m.configure_mtl();
  XeHpgIdentity mtl;
  CHECK(identify(0x7D40, 0, &m.regs, &mtl) == XeHpgStatus::Ok);
  m.regs.clear_log();
  CHECK(IntelXeHpgGu::apply_device_workarounds(mtl, m.regs) == XeHpgStatus::Ok);
  CHECK(m.regs.write_count() == 0);
  CHECK(IntelXeHpgGu::apply_device_workarounds(XeHpgIdentity{}, m.regs) == XeHpgStatus::BadArgument);
  bar0.regs.set_dead(true);
  CHECK(IntelXeHpgGu::apply_device_workarounds(id, bar0.regs) == XeHpgStatus::Dead);
  CHECK(IntelXeHpgGu::tile_count(bar0.regs, &tiles) == XeHpgStatus::Dead);
}

void test_power_setup() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_dg2_g10();
  const XeHpgIdentity id = dg2();
  hardware::intel_mem::IntelMemPcode pcode(bar0.regs, time, id.mem());
  uint32_t v = 0;
  CHECK(IntelXeHpgGu::read_i1_limit(pcode, &v) == XeHpgStatus::Ok && v == 0x1234);
  CHECK(IntelXeHpgGu::write_i1_limit(pcode, (1u << 31) | 0x400) == XeHpgStatus::Ok);
  CHECK(bar0.i1_limit == ((1u << 31) | 0x400));
  CHECK(IntelXeHpgGu::read_i1_limit(pcode, &v) == XeHpgStatus::Ok && v == ((1u << 31) | 0x400));
  bar0.pcode_error = 1;
  CHECK(IntelXeHpgGu::read_i1_limit(pcode, &v) == XeHpgStatus::PcodeError && v == 0);
  CHECK(IntelXeHpgGu::write_i1_limit(pcode, 0) == XeHpgStatus::PcodeError);
}

}  // namespace

int main() {
  test_flr();
  test_boot_firmware();
  test_tiles_and_workarounds();
  test_power_setup();
  if (g_failed) {
    printf("IntelXeHpgGuTest: %d check(s) FAILED\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgGuTest: all passed\n");
  return 0;
}
