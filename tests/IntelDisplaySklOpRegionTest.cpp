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

// The ACPI OpRegion and the search for the VBT (IntelDisplaySklOpRegion, document 8.6.1 and 8.6.5) against FakeIntelDisplaySklOpRegion:
// header and mailboxes, the raw VBT (physical on 2.0, relative on 2.1+) and mailbox 4, the SPI flash of discrete parts and the option
// ROM, mailbox 1 device lists, ASLE requests, the mailbox 5 EDID, SWSCI calls with their discovery, every failure path, and bit
// flips of the header and the ASLE VBT pointer.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelDisplaySklOpRegion.hpp"
#include "FakeIntelDisplaySklVbt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOpRegion.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVbt.hpp"
#include "FakeDriverTime.hpp"

using namespace hardware::intel_display_skl;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklOpRegion;
using drivertest::FakeMemorySpace;
using drivertest::FakeVbt;
using Op = IntelDisplaySklOpRegion;
using Kind = OpRegionVbtLocation::Kind;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo tgl() {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(0x9A49), 12, 0, Stepping{}, &info);
  CHECK(ok);
  return info;
}

std::vector<uint8_t> vbt_bytes(uint16_t bdb_version = 240) {
  FakeVbt fake;
  fake.bdb_version = bdb_version;
  return fake.build();
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

void test_header() {
  FakeDriverTime time;
  {
    FakeIntelDisplaySklOpRegion fw(0x2000, 2, 3, 0x37);
    Op op(fw.memory, time, &fw.config);
    CHECK(op.parse() == OpRegionStatus::Ok);
    CHECK(op.valid() && op.major() == 2 && op.minor() == 3 && op.mailboxes() == 0x37);
    CHECK(op.has_acpi() && op.has_swsci() && op.has_asle() && op.has_asle_ext());
    CHECK(!op.headless());
    fw.memory.put32(0x60, 1u << 13);
    CHECK(op.headless());
    fw.set_version(2, 2);
    CHECK(op.parse() == OpRegionStatus::Ok && !op.headless());   // pcon bit 13 only from 2.3
    fw.set_version(3, 0);
    CHECK(op.parse() == OpRegionStatus::Ok && !op.has_swsci());   // mailbox 2 is the backlight mailbox from 3.0
  }
  {
    FakeIntelDisplaySklOpRegion fw;
    fw.memory.put8(3, 'X');
    Op op(fw.memory, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::BadSignature && !op.valid());
    CHECK(op.vbt_location().kind == Kind::None);
    CHECK(op.acpi_setup() == OpRegionStatus::NoMailbox);
  }
  {
    FakeMemorySpace small(0x1FFF);
    Op op(small, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::NoOpRegion);
  }
  FakeMemorySpace config(0x100);
  config.put32(0xFC, 0x7A0C0018);
  CHECK(Op::asls(config) == 0x7A0C0018);
}

void test_vbt_location() {
  FakeDriverTime time;
  {
    FakeIntelDisplaySklOpRegion fw(0x2000, 2, 1, 0x07);   // no mailbox 5: mailbox 4 runs to the end
    Op op(fw.memory, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::Ok);
    const OpRegionVbtLocation l = op.vbt_location();
    CHECK(l.kind == Kind::Mailbox4 && l.address == 0x400 && l.size == 7 * 1024);
  }
  {
    FakeIntelDisplaySklOpRegion fw(0x2000, 2, 1, 0x17);   // mailbox 5: mailbox 4 ends at 0x1C00
    Op op(fw.memory, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::Ok && op.vbt_location().size == 6 * 1024);
    // 2.1: rvda relative and beyond 8 KiB.
    fw.memory.put64(0x3BA, 0x2000);
    fw.memory.put32(0x3C2, 0x1800);
    OpRegionVbtLocation l = op.vbt_location();
    CHECK(l.kind == Kind::RawRelative && l.address == 0x2000 && l.size == 0x1800);
    // Inside the OpRegion on 2.1: not a raw VBT.
    fw.memory.put64(0x3BA, 0x400);
    CHECK(op.vbt_location().kind == Kind::Mailbox4);
    // 2.0: physical.
    fw.set_version(2, 0);
    fw.memory.put64(0x3BA, 0x1'2345'6000ull);
    CHECK(op.parse() == OpRegionStatus::Ok);
    l = op.vbt_location();
    CHECK(l.kind == Kind::RawPhysical && l.address == 0x1'2345'6000ull && l.size == 0x1800);
    // rvds 0: mailbox 4.
    fw.memory.put32(0x3C2, 0);
    CHECK(op.vbt_location().kind == Kind::Mailbox4);
    // Before 2.0: never a raw VBT.
    fw.memory.put32(0x3C2, 0x1800);
    fw.set_version(1, 0);
    CHECK(op.parse() == OpRegionStatus::Ok && op.vbt_location().kind == Kind::Mailbox4);
  }
  {
    FakeIntelDisplaySklOpRegion fw(0x2000, 2, 1, 0x01);   // no ASLE: mailbox 4
    fw.memory.put64(0x3BA, 0x2000);
    fw.memory.put32(0x3C2, 0x100);
    Op op(fw.memory, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::Ok && op.vbt_location().kind == Kind::Mailbox4);
  }
}

// A discrete GPU's SPI flash: REGIONID, OROM_OFFSET, then ADDRESS/TRIGGER per dword.
struct FakeSpi {
  FakeMemorySpace gpu{0x102100};
  std::vector<uint8_t> flash;
  uint32_t region_written = 0xFFFFFFFF;
  uint32_t dword_reads = 0;
  FakeSpi(uint32_t region, uint32_t orom_offset_register, size_t flash_bytes) : flash(flash_bytes, 0xFF) {
    gpu.put32(0x102090, 0xAB00 | region);
    gpu.put32(0x1020C0, orom_offset_register);
    gpu.on_write = [this](uint64_t offset, uint8_t, uint64_t value) {
      if (offset == 0x102084) region_written = uint32_t(value);
      if (offset == 0x102080) {
        ++dword_reads;
        uint32_t v = 0xFFFFFFFF;
        if (value + 4 <= flash.size()) {
          v = 0;
          for (int i = 0; i < 4; ++i) v |= uint32_t(flash[size_t(value) + size_t(i)]) << (8 * i);
        }
        gpu.put32(0x102040, v);
      }
    };
  }
};

void test_find_vbt() {
  DmaArena arena;
  FakeDriverTime time;
  const DisplayInfo info = tgl();
  const std::vector<uint8_t> good = vbt_bytes(240);
  // Override first.
  {
    IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
    VbtSources s;
    s.override_file = view(good);
    CHECK(find_vbt(s, arena, vbt) == VbtSource::Override && vbt.present());
  }
  // A bad override, then OpRegion mailbox 4.
  {
    FakeIntelDisplaySklOpRegion fw(0x2000, 2, 1, 0x07);
    fw.memory.put_bytes(0x400, vbt_bytes(230));
    Op op(fw.memory, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::Ok);
    std::vector<uint8_t> bad = good;
    bad[0] = 0;
    IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
    VbtSources s;
    s.override_file = view(bad);
    s.opregion = &op;
    s.opregion_space = &fw.memory;
    CHECK(find_vbt(s, arena, vbt) == VbtSource::OpRegionMailbox4 && vbt.bdb_version() == 230);
  }
  // 2.1 raw VBT beyond the OpRegion (the caller mapped 16 KiB).
  {
    FakeIntelDisplaySklOpRegion fw(0x4000, 2, 1, 0x17);
    fw.memory.put_bytes(0x400, vbt_bytes(230));
    fw.memory.put_bytes(0x2000, good);
    fw.memory.put64(0x3BA, 0x2000);
    fw.memory.put32(0x3C2, uint32_t(good.size()));
    Op op(fw.memory, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::Ok);
    IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
    VbtSources s;
    s.opregion = &op;
    s.opregion_space = &fw.memory;
    CHECK(find_vbt(s, arena, vbt) == VbtSource::OpRegionRaw && vbt.bdb_version() == 240);
    // rvds beyond the mapping: mailbox 4 instead.
    fw.memory.put32(0x3C2, 0x3000);
    CHECK(find_vbt(s, arena, vbt) == VbtSource::OpRegionMailbox4 && vbt.bdb_version() == 230);
  }
  // 2.0 physical raw VBT through the caller's mapping; without the mapping, mailbox 4.
  {
    FakeIntelDisplaySklOpRegion fw(0x2000, 2, 0, 0x07);
    fw.memory.put_bytes(0x400, vbt_bytes(230));
    fw.memory.put64(0x3BA, 0xFEDC0000);
    fw.memory.put32(0x3C2, uint32_t(good.size()));
    FakeMemorySpace raw(good.size());
    raw.put_bytes(0, good);
    Op op(fw.memory, time, nullptr);
    CHECK(op.parse() == OpRegionStatus::Ok);
    IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
    VbtSources s;
    s.opregion = &op;
    s.opregion_space = &fw.memory;
    s.raw_physical = &raw;
    CHECK(find_vbt(s, arena, vbt) == VbtSource::OpRegionRaw && vbt.bdb_version() == 240);
    s.raw_physical = nullptr;
    CHECK(find_vbt(s, arena, vbt) == VbtSource::OpRegionMailbox4);
  }
  // SPI flash: region id written, OROM_OFFSET [20:16] unshifted, the VBT at a dword offset inside the option ROM.
  {
    FakeSpi spi(5, 0xFFF3FFFF, 0x400000);   // [20:16] = 0x13 -> start 0x130000
    const size_t at = 0x130000 + 0x9A4;
    for (size_t i = 0; i < good.size(); ++i) spi.flash[at + i] = good[i];
    IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
    VbtSources s;
    s.gpu = &spi.gpu;
    s.discrete = true;
    CHECK(find_vbt(s, arena, vbt) == VbtSource::SpiFlash && vbt.bdb_version() == 240);
    CHECK(spi.region_written == 5);
    s.discrete = false;   // integrated parts have no SPI path
    CHECK(find_vbt(s, arena, vbt) == VbtSource::None);
  }
  // Option ROM: found; a header that does not fit; a vbt_size past the end; none at all.
  {
    FakeMemorySpace rom(0x10000);
    for (size_t i = 0; i < rom.length(); ++i) rom.put8(i, 0x55);
    rom.put_bytes(0x8000, good);
    IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
    VbtSources s;
    s.option_rom = &rom;
    CHECK(find_vbt(s, arena, vbt) == VbtSource::OptionRom && vbt.bdb_version() == 240);
    ByteBuffer out(arena);
    CHECK(vbt_from_option_rom(rom, out) && out.size() == good.size());
    FakeMemorySpace tail(0x40);
    tail.put32(0x20, 0x54425624);
    CHECK(!vbt_from_option_rom(tail, out));
    FakeMemorySpace big(0x100);
    big.put32(0x0, 0x54425624);
    big.put16(0x18, 0x200);
    CHECK(!vbt_from_option_rom(big, out));
    FakeMemorySpace none(0x100);
    CHECK(!vbt_from_option_rom(none, out));
    // Truncated ROMs: never a read past the end, and a VBT that does not fit is not found.
    for (size_t size = 0x8000; size < 0x8000 + good.size() + 8; size += 4) {
      FakeMemorySpace cut(size);
      for (size_t i = 0; i < good.size() && 0x8000 + i < size; ++i) cut.put8(0x8000 + i, good[i]);
      const bool found = vbt_from_option_rom(cut, out);
      CHECK(found == (size >= 0x8000 + good.size()));
    }
  }
  // Nothing anywhere.
  {
    IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
    VbtSources s;
    CHECK(find_vbt(s, arena, vbt) == VbtSource::None);
  }
  CHECK(arena.live_heap_allocations() == 0);
}

void test_mailbox1() {
  FakeDriverTime time;
  FakeIntelDisplaySklOpRegion fw;
  Op op(fw.memory, time, nullptr);
  CHECK(op.parse() == OpRegionStatus::Ok);
  CHECK(Op::acpi_device_id(AcpiOutputType::InternalDigital, 0) == 0x80000400u);
  CHECK(Op::acpi_device_id(AcpiOutputType::ExternalDigital, 2) == 0x80000302u);
  CHECK(op.acpi_setup() == OpRegionStatus::Ok && fw.memory.get32(0x1A8) == 1);
  for (uint32_t i = 0; i < 16; ++i) fw.memory.put32(0x120 + 4 * i, 0xEEEEEEEE);   // didl, cpdl garbage
  const uint32_t three[3] = {0x80000400, 0x80000300, 0x80000301};
  fw.memory.put32(0x104, 5);
  CHECK(op.acpi_ready(ArrayView<const uint32_t>(three, 3)) == OpRegionStatus::Ok);
  CHECK(fw.memory.get32(0x120) == three[0] && fw.memory.get32(0x128) == three[2] && fw.memory.get32(0x12C) == 0);
  CHECK(fw.memory.get32(0x160) == three[0] && fw.memory.get32(0x168) == three[2] && fw.memory.get32(0x16C) == 0);
  CHECK(fw.memory.get32(0x104) == 0 && fw.memory.get32(0x100) == 1);
  uint32_t many[16];
  for (uint32_t i = 0; i < 16; ++i) many[i] = 0x80000300 | i;
  CHECK(op.acpi_ready(ArrayView<const uint32_t>(many, 10)) == OpRegionStatus::Ok);
  CHECK(fw.memory.get32(0x13C) == many[7] && fw.memory.get32(0x1C4) == many[8] && fw.memory.get32(0x1C8) == many[9]);
  CHECK(fw.memory.get32(0x1CC) == 0);
  CHECK(fw.memory.get32(0x17C) == many[7]);   // cadl: 8 entries, no room for the terminator
  CHECK(op.acpi_ready(ArrayView<const uint32_t>(many, 16)) == OpRegionStatus::BadArgument);
  CHECK(fw.memory.get32(0x1DC) == many[14]);   // did2[6]: the 15th
  CHECK(fw.memory.get32(0x1E0) != many[15]);   // cpd2 untouched by the 16th
  CHECK(op.acpi_suspend() == OpRegionStatus::Ok && fw.memory.get32(0x100) == 0);
}

struct Backlight final : IAsleBacklight {
  uint32_t level = 0, max = 0, calls = 0;
  bool ok = true;
  bool set_backlight(uint32_t l, uint32_t m) override {
    level = l, max = m, ++calls;
    return ok;
  }
};

void test_asle() {
  FakeDriverTime time;
  FakeIntelDisplaySklOpRegion fw;
  Op op(fw.memory, time, nullptr);
  CHECK(op.parse() == OpRegionStatus::Ok);
  fw.memory.put32(0x300, 7);
  CHECK(op.asle_setup() == OpRegionStatus::Ok && fw.memory.get32(0x300) == 0);
  CHECK(op.asle_ready() == OpRegionStatus::Ok && fw.memory.get32(0x308) == 2 && fw.memory.get32(0x300) == 1);
  CHECK(op.asle_suspend() == OpRegionStatus::Ok && fw.memory.get32(0x300) == 0);
  Backlight light;
  // No request bits: ignored, aslc left alone.
  fw.memory.put32(0x304, 0xFFFFFE00);
  CHECK(op.handle_asle(&light) == 0 && fw.memory.get32(0x304) == 0xFFFFFE00);
  // Backlight 128/255 -> cblv 51 with the valid bit.
  fw.memory.put32(0x304, 1u << 1);
  fw.memory.put32(0x310, (1u << 31) | 128);
  CHECK(op.handle_asle(&light) == 0);
  CHECK(light.calls == 1 && light.level == 128 && light.max == 255);
  CHECK(fw.memory.get32(0x318) == ((1u << 31) | 51) && fw.memory.get32(0x304) == 0);
  fw.memory.put32(0x304, 1u << 1);
  fw.memory.put32(0x310, (1u << 31) | 255);
  CHECK(op.handle_asle(&light) == 0 && fw.memory.get32(0x318) == ((1u << 31) | 100));
  // Failures: no valid bit, above 255, the sink failing.
  fw.memory.put32(0x304, 1u << 1);
  fw.memory.put32(0x310, 128);
  CHECK(op.handle_asle(&light) == (1u << 12) && fw.memory.get32(0x304) == (1u << 12));
  fw.memory.put32(0x304, 1u << 1);
  fw.memory.put32(0x310, (1u << 31) | 256);
  CHECK(op.handle_asle(&light) == (1u << 12));
  light.ok = false;
  fw.memory.put32(0x304, 1u << 1);
  fw.memory.put32(0x310, (1u << 31) | 10);
  CHECK(op.handle_asle(&light) == (1u << 12));
  // Native backlight (no sink): ignored, not failed; cblv untouched.
  fw.memory.put32(0x318, 0);
  fw.memory.put32(0x304, 1u << 1);
  CHECK(op.handle_asle(nullptr) == 0 && fw.memory.get32(0x318) == 0);
  // Every other request is accepted.
  fw.memory.put32(0x304, 0x1FD);
  CHECK(op.handle_asle(&light) == 0 && fw.memory.get32(0x304) == 0);
}

void test_mailbox5() {
  DmaArena arena;
  FakeDriverTime time;
  FakeIntelDisplaySklOpRegion fw;
  Op op(fw.memory, time, nullptr);
  CHECK(op.parse() == OpRegionStatus::Ok);
  for (uint32_t i = 0; i < 256; ++i) fw.memory.put8(0x1C04 + i, uint8_t(i));
  ByteBuffer edid(arena);
  CHECK(!op.panel_edid(edid) && edid.size() == 0);   // phed 0
  fw.memory.put32(0x1C00, 1);
  CHECK(op.panel_edid(edid) && edid.size() == 128 && edid.view()[127] == 127);
  fw.memory.put32(0x1C00, 2);
  CHECK(op.panel_edid(edid) && edid.size() == 256 && edid.view()[255] == 255);
  fw.memory.put32(0x1C00, 3);
  CHECK(!op.panel_edid(edid));
  FakeIntelDisplaySklOpRegion no_ext(0x2000, 2, 1, 0x07);
  no_ext.memory.put32(0x1C00, 1);
  Op op2(no_ext.memory, time, nullptr);
  CHECK(op2.parse() == OpRegionStatus::Ok && !op2.panel_edid(edid));
}

void test_swsci() {
  FakeDriverTime time;
  FakeIntelDisplaySklOpRegion fw(0x2000, 2, 0, 0x07);
  Op op(fw.memory, time, &fw.config);
  CHECK(op.parse() == OpRegionStatus::Ok);
  fw.answer = [](uint32_t function, uint32_t parm) -> uint32_t {
    if (function == swsci::function(swsci::kGbda, 0)) return 0x10;            // GBDA sub 5 -> mask bit 5 after << 1 | 1
    if (function == swsci::function(swsci::kSbcb, 0)) return 0x3000 | 0xC0;   // bits 6, 7 -> subs 7, 8; bits 12, 13 -> 16, 17...
    if (function == swsci::function(swsci::kGbda, swsci::kGbdaPanelDetails)) return 0x0300;
    return parm;
  };
  // Not discovered: only the discovery calls are allowed.
  CHECK(op.notify_adapter_power(0) == OpRegionStatus::NotSupported);
  CHECK(fw.calls.empty());
  // GBDA 1 fails (exit status 2): the supported callbacks are used.
  fw.answer = [prev = fw.answer, &fw](uint32_t function, uint32_t parm) -> uint32_t {
    fw.swsci_exit = function == swsci::function(swsci::kGbda, 1) ? 2 : 1;
    return prev(function, parm);
  };
  CHECK(op.swsci_discover() == OpRegionStatus::Ok);
  CHECK(fw.calls.size() == 3);
  CHECK(fw.calls[0] == 0x08 && fw.calls[1] == 0x108 && fw.calls[2] == 0x0C);
  CHECK(op.gbda_mask() == 0x21);
  CHECK(op.sbcb_mask() == ((0x3000u << 4) | (0xC0u << 1) | 1u));
  // The SMI edge: SCISEL set and GSSCIE cleared first, then GSSCIE set.
  CHECK(fw.swsci_writes.size() >= 2 && fw.swsci_writes[0] == 0x8000 && fw.swsci_writes[1] == 0x8001);
  fw.swsci_writes.clear();
  fw.calls.clear();
  fw.parms.clear();
  CHECK(op.notify_adapter_power(3) == OpRegionStatus::Ok);
  CHECK(fw.calls.back() == ((swsci::kSbcb << 1) | (7u << 8)) && fw.parms.back() == 4);
  CHECK(fw.swsci_writes.size() == 2 && fw.swsci_writes[0] == 0x8000 && fw.swsci_writes[1] == 0x8001);
  CHECK(op.notify_adapter_power(4) == OpRegionStatus::BadArgument);
  // Display power: port B enable external; port E internal (p = 0, no port bit); port D (p = 4); port F refused.
  CHECK(op.notify_display_power(1, false, false, true) == OpRegionStatus::Ok);
  CHECK(fw.parms.back() == ((1u << 1) | (2u << (16 + 6))));
  uint32_t parm = 0;
  CHECK(Op::display_power_parm(4, false, true, false, &parm) && parm == ((4u << 8) | (3u << 16)));
  CHECK(Op::display_power_parm(0, true, true, true, &parm) && parm == (3u << 16));
  CHECK(Op::display_power_parm(3, false, false, true, &parm) && parm == ((1u << 3) | (2u << 28)));
  CHECK(!Op::display_power_parm(5, false, false, true, &parm));
  CHECK(op.notify_display_power(5, false, false, true) == OpRegionStatus::BadArgument);
  // Panel details: GBDA 5 is in the mask.
  uint8_t panel = 0xFF;
  CHECK(op.panel_details(&panel) == OpRegionStatus::Ok && panel == 2);
  fw.answer = [](uint32_t, uint32_t) -> uint32_t { return 0; };
  CHECK(op.panel_details(&panel) == OpRegionStatus::NotSupported);
  fw.answer = [](uint32_t, uint32_t) -> uint32_t { return 0x1100; };
  CHECK(op.panel_details(&panel) == OpRegionStatus::BadArgument);
  // Exit status other than 1.
  fw.swsci_exit = 4;
  CHECK(op.notify_adapter_power(0) == OpRegionStatus::Failed);
  fw.swsci_exit = 1;
  // Busy.
  fw.memory.put32(0x200, 1);
  CHECK(op.notify_adapter_power(0) == OpRegionStatus::Busy);
  fw.memory.put32(0x200, 0);
  // A firmware that never answers: dslp 0 means 50 ms; a large dslp is capped at 1500 ms.
  fw.swsci_hangs = true;
  uint64_t before = time.total_delay_us();
  CHECK(op.notify_adapter_power(0) == OpRegionStatus::TimedOut);
  CHECK(time.total_delay_us() - before >= 50'000 && time.total_delay_us() - before < 52'000);
  fw.memory.put32(0x200, 0);
  fw.memory.put32(0x208, 5000);
  before = time.total_delay_us();
  CHECK(op.notify_adapter_power(0) == OpRegionStatus::TimedOut);
  CHECK(time.total_delay_us() - before >= 1'500'000 && time.total_delay_us() - before < 1'502'000);
  // GSSCIE already set: cleared first.
  fw.swsci_hangs = false;
  fw.memory.put32(0x200, 0);
  fw.memory.put32(0x208, 0);
  fw.set_swsci(0x8001);
  fw.swsci_writes.clear();
  CHECK(op.notify_adapter_power(0) == OpRegionStatus::Ok);
  CHECK(fw.swsci_writes.size() == 2 && fw.swsci_writes[0] == 0x8000 && fw.swsci_writes[1] == 0x8001);
  // SCISEL already set and GSSCIE clear: only the edge.
  fw.set_swsci(0x8000);
  fw.swsci_writes.clear();
  CHECK(op.notify_adapter_power(0) == OpRegionStatus::Ok);
  CHECK(fw.swsci_writes.size() == 1 && fw.swsci_writes[0] == 0x8001);
  // No PCI config; OpRegion 3.0; no SWSCI mailbox.
  Op no_pci(fw.memory, time, nullptr);
  CHECK(no_pci.parse() == OpRegionStatus::Ok && no_pci.swsci_discover() == OpRegionStatus::NoPciConfig);
  fw.set_version(3, 0);
  Op v3(fw.memory, time, &fw.config);
  CHECK(v3.parse() == OpRegionStatus::Ok && v3.swsci_discover() == OpRegionStatus::NoMailbox);
  FakeIntelDisplaySklOpRegion no_box(0x2000, 2, 0, 0x05);
  Op op3(no_box.memory, time, &no_box.config);
  CHECK(op3.parse() == OpRegionStatus::Ok && op3.notify_adapter_power(0) == OpRegionStatus::NoMailbox);
  // Requested callbacks win over the supported ones.
  FakeIntelDisplaySklOpRegion fw2(0x2000, 2, 0, 0x07);
  fw2.answer = [](uint32_t function, uint32_t) -> uint32_t { return function == swsci::function(swsci::kGbda, 1) ? 0x80u : 0x7FFu; };
  Op op4(fw2.memory, time, &fw2.config);
  CHECK(op4.parse() == OpRegionStatus::Ok && op4.swsci_discover() == OpRegionStatus::Ok);
  CHECK(op4.sbcb_mask() == 0x80u);
  CHECK(op4.notify_adapter_power(0) == OpRegionStatus::Ok);   // sub 7
  CHECK(op4.notify_display_power(1, false, false, true) == OpRegionStatus::NotSupported);   // sub 8 not requested
}

// Every single-bit flip of the header and of the ASLE VBT pointer: no crash, no access outside the mapping, the location always within
// what the OpRegion's version allows.
void test_bit_flips() {
  DmaArena arena;
  FakeDriverTime time;
  const DisplayInfo info = tgl();
  const std::vector<uint8_t> good = vbt_bytes(240);
  FakeIntelDisplaySklOpRegion fw(0x4000, 2, 1, 0x17);
  fw.memory.put_bytes(0x400, vbt_bytes(230));
  fw.memory.put_bytes(0x2000, good);
  fw.memory.put64(0x3BA, 0x2000);
  fw.memory.put32(0x3C2, uint32_t(good.size()));
  const std::vector<uint8_t> original = fw.memory.raw();
  std::vector<uint32_t> bytes_to_flip;
  for (uint32_t i = 0; i < 0x64; ++i) bytes_to_flip.push_back(i);
  for (uint32_t i = 0x3BA; i < 0x3C6; ++i) bytes_to_flip.push_back(i);
  for (uint32_t at : bytes_to_flip) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      fw.memory.raw() = original;
      fw.memory.raw()[at] ^= uint8_t(1u << bit);
      Op op(fw.memory, time, nullptr);
      const OpRegionStatus status = op.parse();
      IntelDisplaySklVbt vbt(arena, info, PchType::Tgp);
      VbtSources s;
      s.opregion = &op;
      s.opregion_space = &fw.memory;
      const VbtSource source = find_vbt(s, arena, vbt);
      if (at < 16) {
        CHECK(status == OpRegionStatus::BadSignature && source == VbtSource::None);
      } else {
        CHECK(status == OpRegionStatus::Ok);
        CHECK(source == VbtSource::OpRegionRaw || source == VbtSource::OpRegionMailbox4);
      }
    }
  }
  CHECK(arena.live_heap_allocations() == 0);
}

struct FakePciBus final : hardware::IPciBus {
  uint32_t space[64] = {};
  uint32_t writes = 0;
  const char* name() const override { return "fake-pci"; }
  bool initialize() override { return true; }
  void shutdown() override {}
  uint32_t device_count() const override { return 1; }
  bool pci_device(uint32_t, hardware::PciDeviceInfo*) const override { return false; }
  uint32_t read32(hardware::PciAddress, uint16_t offset) const override { return offset < 256 ? space[offset / 4] : 0xFFFFFFFFu; }
  void write32(hardware::PciAddress, uint16_t offset, uint32_t value) const override {
    auto* self = const_cast<FakePciBus*>(this);   // (a test double: the interface's writes are const)
    ++self->writes;
    if (offset < 256) self->space[offset / 4] = value;
  }
  uint64_t memory_bar(hardware::PciAddress, uint8_t) const override { return 0; }
  uint16_t find_capability(hardware::PciAddress, uint8_t) const override { return 0; }
};

void test_pci_config() {
  FakePciBus bus;
  bus.space[0xE8 / 4] = 0xABCD0001;
  bus.space[0xFC / 4] = 0x7A0C0018;
  IntelDisplaySklPciConfig config(bus, hardware::PciAddress{0, 2, 0});
  CHECK(config.read16(0xE8) == 0x0001 && config.read16(0xEA) == 0xABCD && config.read8(0xEB) == 0xAB);
  config.write16(0xE8, 0x8001);
  CHECK(bus.space[0xE8 / 4] == 0xABCD8001);   // the other half kept
  config.write8(0xEB, 0x12);
  CHECK(bus.space[0xE8 / 4] == 0x12CD8001);
  CHECK(Op::asls(config) == 0x7A0C0018);
  // Unaligned or out-of-range accesses do nothing and read all-ones.
  const uint32_t before = bus.writes;
  config.write16(0xE9, 0);
  config.write32(0x1000, 0);
  CHECK(bus.writes == before);
  CHECK(config.read16(0xE9) == 0xFFFF && config.read32(0x1000) == 0xFFFFFFFFu);
  CHECK(config.length() == 0x1000);
}

}  // namespace

int main() {
  test_pci_config();
  test_header();
  test_vbt_location();
  test_find_vbt();
  test_mailbox1();
  test_asle();
  test_mailbox5();
  test_swsci();
  test_bit_flips();
  if (g_failed) {
    printf("IntelDisplaySklOpRegionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklOpRegionTest: all passed\n");
  return 0;
}
