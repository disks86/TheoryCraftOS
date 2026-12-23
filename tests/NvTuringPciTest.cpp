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

// NvTuringPci against FakeNvTuringPci: the BAR walk of docs/Hardware/Nvidia/TuringAndLater.md 4.1 in several layouts (sizes by the PCI
// sizing rule with decoding off, everything put back), every refusal, the Resizable BAR entries and their disagreements, decoding and
// bus mastering, the function level reset of 15 (exact write, the 100 ms wait, the header restored, every failure), and MSI.
#include "FakeDriverTime.hpp"
#include "FakeNvTuringCheck.hpp"
#include "FakeNvTuringPci.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringPci.hpp"

using namespace hardware::nv_turing;
using nvturingtest::FakeBar;
using nvturingtest::FakeNvTuringPci;
using S = NvTuringPciStatus;

namespace {

NvTuringPciConfig config_of(FakeNvTuringPci& pci) { return NvTuringPciConfig(pci, pci.info_.address); }

void default_layout() {
  drivertest::FakeDriverTime time;
  FakeNvTuringPci pci(&time);
  NvTuringPciConfig config = config_of(pci);
  config.write16(kNvTuringPciCommand, 0x0006);   // the firmware left decoding on
  NvTuringPciBars bars;
  CHECK(nv_turing_pci_find_bars(config, &bars) == S::Ok);
  CHECK(bars.bar0.index == 0 && !bars.bar0.wide && bars.bar0.base == 0xf0000000u && bars.bar0.bytes == 0x1000000);
  CHECK(bars.bar1.index == 1 && bars.bar1.wide && bars.bar1.prefetchable && bars.bar1.base == 0x4000000000ull && bars.bar1.bytes == 0x10000000);
  CHECK(bars.bar2.index == 3 && bars.bar2.wide && bars.bar2.base == 0x4010000000ull && bars.bar2.bytes == 0x2000000);
  CHECK(!bars.resizable1.present && !bars.resizable2.present);
  CHECK(pci.sized_with_decoding_off());
  CHECK(pci.command() == 0x0006);   // put back
  CHECK(pci.bar_register(0) == 0xf0000000u && pci.bar_register(1) == 0x0000000cu && pci.bar_register(2) == 0x40);
  CHECK(pci.bar_register(3) == 0x1000000cu && pci.bar_register(4) == 0x40);
  CHECK(pci.violations().empty());
}

void other_layouts() {
  {
    // A 32-bit BAR1 at index 1 and BAR2 at index 2, an I/O BAR at 3 and nothing else.
    FakeNvTuringPci pci;
    pci.bars_[1] = FakeBar{0xe0000000u, 0x8000000, false, true, false};
    pci.bars_[3] = FakeBar{0xd0000000u, 0x2000000, false, false, false};
    pci.bars_[2] = pci.bars_[3];
    pci.bars_[3] = FakeBar{0x3000, 0x80, false, false, true};
    pci.reload_bars();
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::Ok);
    CHECK(bars.bar1.index == 1 && !bars.bar1.wide && bars.bar1.bytes == 0x8000000);
    CHECK(bars.bar2.index == 2 && bars.bar2.base == 0xd0000000u && bars.bar2.bytes == 0x2000000);
  }
  {
    // A hole: BAR1 at index 2 (index 1 unimplemented), BAR2 at index 4.
    FakeNvTuringPci pci;
    pci.bars_[1] = FakeBar{};
    pci.bars_[3] = FakeBar{};
    pci.bars_[2] = FakeBar{0x5000000000ull, 0x40000000ull, true, true, false};
    pci.bars_[4] = FakeBar{0xc0000000u, 0x1000000, false, false, false};
    pci.reload_bars();
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::Ok);
    CHECK(bars.bar1.index == 2 && bars.bar1.bytes == 0x40000000ull);
    CHECK(bars.bar2.index == 4 && bars.bar2.bytes == 0x1000000);
  }
  {
    // A 32 GiB BAR1 (resizable BAR enlarged): the size lies in the upper register.
    FakeNvTuringPci pci;
    pci.bars_[1] = FakeBar{0x6000000000ull, 0x800000000ull, true, true, false};
    pci.reload_bars();
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::Ok);
    CHECK(bars.bar1.bytes == 0x800000000ull && bars.bar1.base == 0x6000000000ull);
  }
}

void refusals() {
  struct Case {
    const char* what;
    void (*setup)(FakeNvTuringPci&);
    S expected;
  };
  const Case cases[] = {
      {"dead", [](FakeNvTuringPci& p) { p.dead = true; }, S::NoDevice},
      {"vendor", [](FakeNvTuringPci& p) { p.info_.vendor_id = 0x1002; }, S::NotNvidia},
      {"bar0 small", [](FakeNvTuringPci& p) { p.bars_[0].bytes = 0x800000; }, S::BadBar0},
      {"bar0 wide", [](FakeNvTuringPci& p) { p.bars_[0].wide = true; }, S::BadBar0},
      {"bar0 io", [](FakeNvTuringPci& p) { p.bars_[0].io = true; }, S::BadBar0},
      {"bar0 unassigned", [](FakeNvTuringPci& p) { p.bars_[0].base = 0; }, S::BadBar0},
      {"bar0 missing", [](FakeNvTuringPci& p) { p.bars_[0] = FakeBar{}; }, S::BadBar0},
      {"bar1 missing", [](FakeNvTuringPci& p) { p.bars_[1] = FakeBar{}; p.bars_[3] = FakeBar{}; }, S::BadBar1},
      {"bar1 unassigned", [](FakeNvTuringPci& p) { p.bars_[1].base = 0; }, S::BadBar1},
      {"bar2 missing", [](FakeNvTuringPci& p) { p.bars_[3] = FakeBar{}; }, S::BadBar2},
      {"bar2 unassigned", [](FakeNvTuringPci& p) { p.bars_[3].base = 0; }, S::BadBar2},
  };
  for (const Case& c : cases) {
    FakeNvTuringPci pci;
    c.setup(pci);
    pci.reload_bars();
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    const S got = nv_turing_pci_find_bars(config, &bars);
    if (got != c.expected) printf("  case %s: got %s\n", c.what, nv_turing_pci_status_name(got));
    CHECK(got == c.expected);
    CHECK(nv_turing_pci_status_name(got)[0] != '\0');
  }
  // Out-of-range BAR indices.
  FakeNvTuringPci pci;
  NvTuringPciConfig config = config_of(pci);
  NvTuringPciBar bar;
  CHECK(!nv_turing_pci_read_bar(config, 6, &bar));
  pci.bars_[5] = FakeBar{0xa0000000u, 0x1000, true, false, false};   // a 64-bit BAR cannot start in the last register
  pci.reload_bars();
  CHECK(!nv_turing_pci_read_bar(config, 5, &bar));
}

void resizable() {
  {
    FakeNvTuringPci pci;
    pci.rebar_entries = 2;
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::Ok);
    CHECK(bars.resizable1.present && bars.resizable1.current_bytes == 0x10000000);
    CHECK(bars.resizable1.supported == (0x3ff0u >> 4) && bars.resizable1.largest_bytes() == (uint64_t{1} << (9 + 20)));
    CHECK(bars.resizable2.present && bars.resizable2.current_bytes == 0x2000000);
    CHECK(pci.violations().empty());
  }
  {
    FakeNvTuringPci pci;
    pci.rebar_entries = 1;
    pci.rebar_current_override[0] = 5;   // 32 MiB, but the BAR is 256 MiB
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::BadResizableBar);
  }
  {
    FakeNvTuringPci pci;
    pci.rebar_entries = 1;
    pci.rebar_supported[0] = 0x00f0;      // 1 to 8 MiB only, the current size (256 MiB) is not among them
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::BadResizableBar);
  }
  {
    FakeNvTuringPci pci;
    pci.rebar_entries = 2;
    pci.rebar_index[1] = 1;               // two entries for BAR1
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::BadResizableBar);
  }
  {
    FakeNvTuringPci pci;
    pci.rebar_entries = 1;
    pci.rebar_index[0] = 5;               // a BAR this unit does not use: ignored
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::Ok);
    CHECK(!bars.resizable1.present && !bars.resizable2.present);
  }
  {
    FakeNvTuringPci pci;
    pci.rebar_entries = 7;                // more than the six a function can have
    NvTuringPciConfig config = config_of(pci);
    NvTuringPciBars bars;
    CHECK(nv_turing_pci_find_bars(config, &bars) == S::BadResizableBar);
  }
  NvTuringResizableBar none;
  CHECK(none.largest_bytes() == 0);
}

void capabilities() {
  FakeNvTuringPci pci;
  NvTuringPciConfig config = config_of(pci);
  CHECK(nv_turing_pci_find_capability(config, 0x01) == FakeNvTuringPci::kPm);
  CHECK(nv_turing_pci_find_capability(config, 0x05) == FakeNvTuringPci::kMsi);
  CHECK(nv_turing_pci_find_capability(config, 0x10) == FakeNvTuringPci::kExpress);
  CHECK(nv_turing_pci_find_capability(config, 0x11) == 0);
  CHECK(nv_turing_pci_find_extended(config, kNvTuringPciExtResizableBar) == 0);   // no extended capability
  pci.rebar_entries = 1;
  CHECK(nv_turing_pci_find_extended(config, kNvTuringPciExtResizableBar) == FakeNvTuringPci::kRebar);
  CHECK(nv_turing_pci_find_extended(config, 0x0001) == 0);
  pci.no_express = true;
  CHECK(nv_turing_pci_find_capability(config, 0x10) == 0);
  pci.dead = true;
  CHECK(nv_turing_pci_find_capability(config, 0x01) == 0);
  // Accesses outside the 4 KiB space or misaligned read all-ones and do not reach the bus.
  pci.dead = false;
  pci.clear_log();
  CHECK(config.read(4096, 4) == 0xffffffffu);
  CHECK(config.read(2, 4) == 0xffffffffu);
  CHECK(config.read(1, 2) == 0xffff);
  config.write(4096, 4, 0);
  config.write(3, 2, 0);
  CHECK(pci.accesses().empty());
  NvTuringPciConfig none;
  CHECK(!none.valid() && none.read(0, 4) == 0xffffffffu);
}

void enable_restore() {
  {
    FakeNvTuringPci pci;
    NvTuringPciConfig config = config_of(pci);
    config.write16(kNvTuringPciCommand, 0x0400);   // INTx disabled by the firmware
    uint16_t previous = 0;
    CHECK(nv_turing_pci_enable(config, &previous));
    CHECK(previous == 0x0400 && pci.command() == 0x0406);
    config.write16(kNvTuringPciCommand, 0x0407);   // someone set I/O meanwhile
    nv_turing_pci_restore(config, previous);
    CHECK(pci.command() == 0x0401);                // only the two bits put back
    CHECK(pci.violations().empty());
  }
  {
    FakeNvTuringPci pci;
    pci.command_sticks_off = true;
    NvTuringPciConfig config = config_of(pci);
    uint16_t previous = 0;
    CHECK(!nv_turing_pci_enable(config, &previous));
    CHECK(pci.command() == 0);
  }
  {
    FakeNvTuringPci pci;
    pci.dead = true;
    NvTuringPciConfig config = config_of(pci);
    uint16_t previous = 0x1234;
    CHECK(!nv_turing_pci_enable(config, &previous));
    CHECK(previous == 0x1234);
    nv_turing_pci_restore(config, 0);   // a dead function: nothing written
  }
}

void function_reset() {
  {
    drivertest::FakeDriverTime time;
    FakeNvTuringPci pci(&time);
    NvTuringPciConfig config = config_of(pci);
    uint16_t previous = 0;
    CHECK(nv_turing_pci_enable(config, &previous));
    bool flr_seen = false;
    pci.on_flr = [&] { flr_seen = true; };
    pci.clear_log();
    const uint64_t start = time.now_us();
    CHECK(nv_turing_pci_function_reset(config, time) == S::Ok);
    CHECK(flr_seen && pci.flr_count() == 1);
    CHECK(time.now_us() - start >= kNvTuringFlrWaitUs);
    CHECK(time.now_us() - start < kNvTuringFlrWaitUs + 2 * kNvTuringFlrPollUs);
    // The header is back: BARs and decoding.
    CHECK(pci.bar_register(0) == 0xf0000000u && pci.bar_register(1) == 0x0000000cu && pci.bar_register(2) == 0x40);
    CHECK(pci.command() == 0x0006);
    // The Initiate FLR write: bit 15 of Device Control, the status half written as zeros, and the command register restored last.
    const auto accesses = pci.accesses();
    int flr_write = -1, last_command = -1, last_bar = -1;
    for (size_t i = 0; i < accesses.size(); ++i) {
      const auto& a = accesses[i];
      if (!a.write) continue;
      if (a.offset == FakeNvTuringPci::kExpress + 8 && (a.value & 0x8000)) {
        CHECK((a.value >> 16) == 0);
        flr_write = static_cast<int>(i);
      }
      if (a.offset == 0x04) last_command = static_cast<int>(i);
      if (a.offset >= 0x10 && a.offset < 0x28) last_bar = static_cast<int>(i);
    }
    CHECK(flr_write >= 0 && last_bar > flr_write && last_command > last_bar);
    CHECK(pci.violations().empty());
  }
  {
    // Outstanding transactions: 100 ms of waiting, then the reset all the same.
    drivertest::FakeDriverTime time;
    FakeNvTuringPci pci(&time);
    pci.transactions_pending = true;
    NvTuringPciConfig config = config_of(pci);
    const uint64_t start = time.now_us();
    CHECK(nv_turing_pci_function_reset(config, time) == S::Ok);
    CHECK(pci.flr_count() == 1);
    CHECK(time.now_us() - start >= kNvTuringFlrPendingUs + kNvTuringFlrWaitUs);
  }
  {
    // Not back within 1 s.
    drivertest::FakeDriverTime time;
    FakeNvTuringPci pci(&time);
    pci.flr_never_ready = true;
    NvTuringPciConfig config = config_of(pci);
    const uint64_t start = time.now_us();
    CHECK(nv_turing_pci_function_reset(config, time) == S::ResetTimeout);
    CHECK(time.now_us() - start >= kNvTuringFlrWaitUs + kNvTuringFlrReadyUs);
  }
  {
    // Slow to come back (500 ms after the reset): still fine.
    drivertest::FakeDriverTime time;
    FakeNvTuringPci pci(&time);
    pci.flr_ready_us = 500'000;
    NvTuringPciConfig config = config_of(pci);
    CHECK(nv_turing_pci_function_reset(config, time) == S::Ok);
  }
  {
    drivertest::FakeDriverTime time;
    FakeNvTuringPci pci(&time);
    pci.flr_capable = false;
    NvTuringPciConfig config = config_of(pci);
    pci.clear_log();
    CHECK(nv_turing_pci_function_reset(config, time) == S::NoFlr);
    for (const auto& a : pci.accesses()) CHECK(!a.write);
    CHECK(time.total_delay_us() == 0);
  }
  {
    drivertest::FakeDriverTime time;
    FakeNvTuringPci pci(&time);
    pci.no_express = true;
    NvTuringPciConfig config = config_of(pci);
    CHECK(nv_turing_pci_function_reset(config, time) == S::NoExpress);
    CHECK(pci.flr_count() == 0);
  }
}

void msi() {
#if defined(__x86_64__)
  uint64_t address = 0;
  CHECK(nv_turing_msi_address(0, &address) && address == 0xfee00000u);
  CHECK(nv_turing_msi_address(0x12, &address) && address == 0xfee12000u);
  CHECK(!nv_turing_msi_address(0x100, &address));
  FakeNvTuringPci pci;
  {
    NvTuringPciMsi message(pci, pci.info_.address, 3);
    CHECK(message.program_message(0x41));
    CHECK(message.enabled() && pci.msi_enabled() && pci.msi_data() == 0x41);
    CHECK((pci.command() & (1u << 10)) != 0);   // the legacy pin is off while MSI is on
    message.clear_message();
    CHECK(!pci.msi_enabled());
    CHECK(!message.program_message(0x100));     // not a vector
  }
  {
    NvTuringPciMsi message(pci, pci.info_.address, ~uint64_t{0});   // no message address for that core
    CHECK(!message.program_message(0x41));
    CHECK(!pci.msi_enabled());
  }
  {
    NvTuringPciMsi message(pci, pci.info_.address, 0);
    CHECK(message.program_message(0x42));
  }
  CHECK(!pci.msi_enabled());   // the destructor clears it
  CHECK(pci.violations().empty());
#endif
}

}  // namespace

int main() {
  default_layout();
  other_layouts();
  refusals();
  resizable();
  capabilities();
  enable_restore();
  function_reset();
  msi();
  return nvturingtest::report("NvTuringPciTest");
}
