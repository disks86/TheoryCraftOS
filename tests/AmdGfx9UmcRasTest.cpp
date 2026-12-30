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

// Host test of the GFX9 memory RAS (docs/Hardware/AMD/Vega.md 9.8 UMC, 9.2 XGMI / WAFL PCS) against an SMN model with per-chip-select
// UMC counters: channel addressing of UMC 6.1.1 / 6.1.2 / 6.7.0, the channel-index tables, the address conversions and the 16 UMC 6.7
// retired pages, the STATUST0 rules, counter init with the RSMU index mode, the query (counts, counter reset, addresses, STATUST0 clear),
// Arcturus' DF C-state messages, the Aldebaran die tables and hashes, the CPU-attached refusal, the SMU ECC table (versions 1 and 2, every
// truncation, bit flips), poison mode, the PCS status registers, a dead device, an unusable SMN pair, and several threads querying.
#include <stdio.h>
#include <optional>
#include <thread>
#include <vector>
#include "FakeAmdGfx9Gpu.hpp"
#include "FakeAmdGfx9Umc.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9UmcRas.hpp"

using namespace hardware::amd_gfx9;
using namespace hardware::amd_gfx9::umc_reg;
using amdgfx9test::FakeAmdGfx9Gpu;
using amdgfx9test::FakeAmdGfx9Umc;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kRsmuByte = 4 * kRsmuUmcIndexDword;

class FakePlatform final : public IUmcPlatform {
 public:
  bool set_df_cstate_allowed(bool allowed) override {
    calls.push_back(allowed);
    return succeed;
  }
  std::vector<bool> calls;
  bool succeed = true;
};

struct Rig {
  explicit Rig(Chip chip, UmcRasParams params = UmcRasParams()) : umc_model(gpu.bar), mmio(gpu.bar, time), chip_(chip) {
    const UmcGeometry g = *umc_geometry(chip);
    for (uint32_t u = 0; u < g.umcs; ++u) {
      for (uint32_t c = 0; c < g.channels; ++c) umc_model.add_channel(*umc_channel_dword(chip, u, c), g.ecc_cnt_sel, g.ecc_cnt);
    }
    ras_object.emplace(mmio, chip, bases(chip), params);
    ras = &*ras_object;
  }
  FakeAmdGfx9Gpu gpu;
  FakeAmdGfx9Umc umc_model;
  drivertest::FakeDriverTime time;
  hardware::amd_core::AmdCoreMmio mmio;
  Chip chip_;
  std::optional<AmdGfx9UmcRas> ras_object;
  AmdGfx9UmcRas* ras = nullptr;

  uint32_t base(uint32_t u, uint32_t c) const { return *umc_channel_dword(chip_, u, c); }
  uint32_t status_byte(uint32_t u, uint32_t c) const { return 4 * (base(u, c) + kStatusT0); }
  uint32_t addr_byte(uint32_t u, uint32_t c) const { return 4 * (base(u, c) + kAddrT0); }
};

void test_geometry() {
  CHECK(AmdGfx9UmcRas::supported(Chip::kVega20));
  CHECK(AmdGfx9UmcRas::supported(Chip::kArcturus));
  CHECK(AmdGfx9UmcRas::supported(Chip::kAldebaran));
  CHECK(!AmdGfx9UmcRas::supported(Chip::kVega10));
  CHECK(!AmdGfx9UmcRas::supported(Chip::kRenoir));
  CHECK_EQ(*umc_channel_dword(Chip::kVega20, 0, 0), 0x14000u);
  CHECK_EQ(*umc_channel_dword(Chip::kVega20, 1, 2), 0x14000u + 0x40000 + 2 * 0x800);
  CHECK_EQ(*umc_channel_dword(Chip::kVega20, 7, 3), 0x14000u + 7 * 0x40000 + 3 * 0x800);
  CHECK_EQ(*umc_channel_dword(Chip::kArcturus, 1, 2), 0x14000u + 0x40000 + 2 * 0x400);
  // Aldebaran: UMC 1 channel 2 is index 10: register UMC 2, register channel 2.
  CHECK_EQ(*umc_channel_dword(Chip::kAldebaran, 1, 2), 0x14000u + 2 * 0x40000 + 2 * 0x400);
  CHECK_EQ(*umc_channel_dword(Chip::kAldebaran, 3, 7), 0x14000u + 7 * 0x40000 + 3 * 0x400);
  CHECK(!umc_channel_dword(Chip::kVega20, 8, 0));
  CHECK(!umc_channel_dword(Chip::kVega20, 0, 4));
  CHECK(!umc_channel_dword(Chip::kAldebaran, 4, 0));
  CHECK(!umc_channel_dword(Chip::kAldebaran, 0, 8));
  CHECK(!umc_channel_dword(Chip::kVega10, 0, 0));
  const UmcGeometry v20 = *umc_geometry(Chip::kVega20), ald = *umc_geometry(Chip::kAldebaran);
  CHECK_EQ(v20.ecc_cnt_sel, 0x360u);
  CHECK_EQ(v20.ecc_cnt, 0x361u);
  CHECK_EQ(ald.ecc_cnt_sel, 0x328u);
  CHECK_EQ(ald.ecc_cnt, 0x329u);
  CHECK(ald.umc67 && !v20.umc67);
  // Every channel position has a distinct register base, and every channel index 0-31 appears exactly once per table.
  for (Chip chip : {Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) {
    for (uint32_t die = 0; die < 2; ++die) {
      uint32_t seen = 0;
      std::vector<uint32_t> bases_seen;
      const UmcGeometry g = *umc_geometry(chip);
      for (uint32_t u = 0; u < g.umcs; ++u) {
        for (uint32_t c = 0; c < g.channels; ++c) {
          seen |= 1u << *umc_channel_index(chip, die, u, c);
          const uint32_t b = *umc_channel_dword(chip, u, c);
          for (uint32_t other : bases_seen) CHECK(other != b);
          bases_seen.push_back(b);
        }
      }
      CHECK_EQ(seen, 0xFFFFFFFFu);
    }
  }
}

void test_channel_index() {
  CHECK_EQ(*umc_channel_index(Chip::kVega20, 0, 0, 0), 2u);
  CHECK_EQ(*umc_channel_index(Chip::kVega20, 0, 0, 3), 27u);
  CHECK_EQ(*umc_channel_index(Chip::kArcturus, 1, 6, 2), 0u);   // the die is ignored on UMC 6.1
  CHECK_EQ(*umc_channel_index(Chip::kVega20, 0, 7, 3), 22u);
  CHECK_EQ(*umc_channel_index(Chip::kAldebaran, 0, 0, 0), 19u);
  CHECK_EQ(*umc_channel_index(Chip::kAldebaran, 0, 3, 7), 10u);
  CHECK_EQ(*umc_channel_index(Chip::kAldebaran, 1, 0, 0), 28u);
  CHECK_EQ(*umc_channel_index(Chip::kAldebaran, 1, 3, 7), 13u);
  CHECK_EQ(*umc_channel_index(Chip::kAldebaran, 3, 1, 3), 26u);   // die ID 3: bit 0 is 1
  CHECK(!umc_channel_index(Chip::kAldebaran, 0, 4, 0));
  CHECK(!umc_channel_index(Chip::kVega12, 0, 0, 0));
}

void test_address_conversion() {
  CHECK_EQ(umc61_physical_address(0x12345, 27), 0x247B45u);
  CHECK_EQ(umc61_physical_address(0x1234567, 2), 0x2468A267u);
  // UMC 6.7: err 0x20008011 at channel index 3 gives PA 0x400100311 with PA[20] = 1, PA[25] = 0, PA[34] = 1.
  const uint64_t err = 0x20008011;
  CHECK_EQ(umc67_physical_address(err, 3, UmcDfHash{}), 0x400100311u);
  CHECK_EQ(umc67_physical_address(err, 19, UmcDfHash{}), 0x400101311u);   // index >> 4 = 1
  CHECK_EQ(umc67_physical_address(err, 3, UmcDfHash{true, false, false}), 0x400101311u);
  CHECK_EQ(umc67_physical_address(err, 19, UmcDfHash{true, false, false}), 0x400100311u);
  CHECK_EQ(umc67_physical_address(err, 3, UmcDfHash{false, true, false}), 0x400100311u);
  CHECK_EQ(umc67_physical_address(err, 3, UmcDfHash{false, false, true}), 0x400101311u);
  CHECK_EQ(umc67_physical_address(err, 3, UmcDfHash{true, false, true}), 0x400100311u);
  CHECK_EQ(umc67_physical_address(err, 3, UmcDfHash{true, true, true}), 0x400100311u);
  // Bit 12 of the plain conversion is replaced, not combined.
  CHECK_EQ(umc67_physical_address(0x80, 0, UmcDfHash{}) & (1u << 12), 0u);
  CHECK((umc61_physical_address(0x8000, 16) & (1u << 12)) != 0);
  CHECK_EQ(umc67_physical_address(0x8000, 16, UmcDfHash{true, false, false}) & (1u << 12), 0u);   // 1 ^ PA[20]

  uint64_t pages[kUmc67RetiredPages];
  umc67_retired_addresses(0x4000E1311, pages);   // bits 19:17 = 7
  for (uint32_t c = 0; c < 8; ++c) {
    CHECK_EQ(pages[2 * c], (0x4000E1311u & ~(uint64_t{7} << 17)) | (uint64_t{c} << 17));
    CHECK_EQ(pages[2 * c + 1], pages[2 * c] ^ (uint64_t{1} << 34));
  }
  CHECK_EQ(pages[14], 0x4000E1311u);   // the error's own page is one of them
}

void test_status_rules() {
  const uint64_t val = kStatusVal;
  CHECK(!umc_status_uncorrectable(0));
  CHECK(!umc_status_uncorrectable(kStatusUecc));   // not valid
  for (uint64_t bit : {kStatusDeferred, kStatusUecc, kStatusPcc, kStatusUc, kStatusTcc}) CHECK(umc_status_uncorrectable(val | bit));
  CHECK(!umc_status_uncorrectable(val | kStatusCecc));
  const uint64_t sram = uint64_t{6} << 16;
  CHECK(umc_status_correctable(val | kStatusCecc | sram, false));
  CHECK(!umc_status_correctable(val | kStatusCecc, false));                   // UMC 6.1 needs ErrorCodeExt 6
  CHECK(!umc_status_correctable(val | kStatusCecc | (uint64_t{7} << 16), false));
  CHECK(umc_status_correctable(val | kStatusCecc, true));
  CHECK(!umc_status_correctable(kStatusCecc | sram, false));                  // not valid
  CHECK(!umc_status_correctable(kStatusCecc, true));
}

void test_init_vega20() {
  Rig rig(Chip::kVega20);
  rig.umc_model.set(kRsmuByte, 0x80000005);   // index mode on
  rig.umc_model.set(4 * (rig.base(2, 1) + kEccErrCntSel61), 0x0000A001);   // EccErrCntEn and a stale chip select kept / replaced
  rig.umc_model.set_counter(rig.base(2, 1), 0, 0x33);
  rig.umc_model.set_counter(rig.base(2, 1), 1, 0x44);
  CHECK(rig.ras->init() == UmcStatus::kOk);
  const auto log = rig.umc_model.log();
  CHECK(log.size() > 2);
  CHECK(log.front().address == kRsmuByte && !log.front().write);
  CHECK(log[1].address == kRsmuByte && log[1].write && log[1].value == 0x00000005);
  // (AmdCoreMmio reads the data register back after each write, so the last write is the last access that changes anything.)
  size_t last_write = 0;
  for (size_t i = 0; i < log.size(); ++i) last_write = log[i].write ? i : last_write;
  CHECK(log[last_write].address == kRsmuByte && log[last_write].value == 0x80000005);
  CHECK_EQ(rig.umc_model.value(kRsmuByte), 0x80000005u);
  CHECK_EQ(rig.umc_model.counter(rig.base(2, 1), 0), 0u);
  CHECK_EQ(rig.umc_model.counter(rig.base(2, 1), 1), 0u);
  // Each channel: select chip select 0 with EccErrInt = 1, counter 0, chip select 1, counter 0.
  const auto sel = rig.umc_model.writes_to(4 * (rig.base(2, 1) + kEccErrCntSel61));
  CHECK(sel.size() == 2);
  if (sel.size() == 2) {
    CHECK_EQ(sel[0], 0x00009000u);   // EccErrCntEn kept, EccErrInt 1, chip select 0 (the old interrupt field replaced)
    CHECK_EQ(sel[1], 0x00009001u);
  }
  CHECK(rig.umc_model.writes_to(4 * (rig.base(2, 1) + kEccErrCnt61)) == (std::vector<uint32_t>{0, 0}));
  for (uint32_t u = 0; u < 8; ++u) {
    for (uint32_t c = 0; c < 4; ++c) CHECK(rig.umc_model.writes_to(4 * (rig.base(u, c) + kEccErrCnt61)).size() == 2);
  }
  // Index mode off: read once, never written.
  Rig off(Chip::kVega20);
  CHECK(off.ras->init() == UmcStatus::kOk);
  CHECK(off.umc_model.writes_to(kRsmuByte).empty());
  CHECK_EQ(off.umc_model.reads_of(kRsmuByte), 1u);
}

void test_query_vega20() {
  Rig rig(Chip::kVega20);
  // Counters: UMC 0 channel 0 three on chip select 0, UMC 5 channel 3 two on chip select 1.
  rig.umc_model.set_counter(rig.base(0, 0), 0, 3);
  rig.umc_model.set_counter(rig.base(5, 3), 1, 2);
  // UMC 1 channel 1: an SRAM correctable error in STATUST0 (+1 correctable).
  rig.umc_model.set64(rig.status_byte(1, 1), kStatusVal | kStatusCecc | (uint64_t{6} << 16));
  // UMC 2 channel 3: an uncorrectable error with an address, LSB = 6 (index 24).
  rig.umc_model.set64(rig.status_byte(2, 3), kStatusVal | kStatusUecc);
  rig.umc_model.set64(rig.addr_byte(2, 3), (uint64_t{6} << 56) | 0x12345);
  // UMC 4 channel 0: deferred only (counted, no address); UMC 6 channel 2: a status without Val (not counted, still cleared).
  rig.umc_model.set64(rig.status_byte(4, 0), kStatusVal | kStatusDeferred);
  rig.umc_model.set64(rig.status_byte(6, 2), kStatusUecc);
  UmcErrorRecord records[4];
  UmcQuery q;
  CHECK(rig.ras->query(&q, records) == UmcStatus::kOk);
  CHECK_EQ(q.correctable, 3u + 2 + 1);
  CHECK_EQ(q.uncorrectable, 2u);
  CHECK_EQ(q.records, 1u);
  CHECK_EQ(records[0].address, umc61_physical_address(0x12345 & ~uint64_t{0x3F}, 24));
  CHECK_EQ(records[0].address, 0x246240u + (24u << 8) - (2u << 8));
  CHECK(records[0].umc == 2 && records[0].channel == 3 && records[0].channel_index == 24 && records[0].uncorrectable);
  // Counters reset, the non-zero statuses cleared, zero statuses never written.
  CHECK_EQ(rig.umc_model.counter(rig.base(0, 0), 0), 0u);
  CHECK_EQ(rig.umc_model.counter(rig.base(5, 3), 1), 0u);
  for (auto [u, c] : {std::pair{1u, 1u}, {2u, 3u}, {4u, 0u}, {6u, 2u}}) {
    CHECK_EQ(rig.umc_model.value64(rig.status_byte(u, c)), 0u);
    CHECK(rig.umc_model.writes_to(rig.status_byte(u, c)) == (std::vector<uint32_t>{0}));
  }
  CHECK(rig.umc_model.writes_to(rig.status_byte(0, 0)).empty());
  CHECK_EQ(rig.umc_model.reads_of(rig.addr_byte(4, 0)), 0u);
  CHECK_EQ(rig.umc_model.reads_of(rig.addr_byte(6, 2)), 0u);
  // The counts come before the reset: both chip selects of channel (0,0) are read (3 and 0) before its counter is first written.
  const auto log = rig.umc_model.log();
  std::vector<uint32_t> reads_before_write;
  for (const auto& a : log) {
    if (a.address != 4 * (rig.base(0, 0) + kEccErrCnt61)) continue;
    if (a.write) break;
    reads_before_write.push_back(a.value);
  }
  CHECK(reads_before_write == (std::vector<uint32_t>{3, 0}));
  // A second query finds nothing.
  CHECK(rig.ras->query(&q, records) == UmcStatus::kOk);
  CHECK(q.correctable == 0 && q.uncorrectable == 0 && q.records == 0);
}

void test_arcturus_platform() {
  {
    Rig rig(Chip::kArcturus);   // no platform: the query is refused before any access, the init (no SMU message) runs
    UmcQuery q;
    CHECK(rig.ras->query(&q, ArrayView<UmcErrorRecord>()) == UmcStatus::kBadArgument);
    CHECK(rig.umc_model.log().empty());
    CHECK(rig.ras->init() == UmcStatus::kOk);
    CHECK(!rig.umc_model.log().empty());
  }
  FakePlatform platform;
  UmcRasParams params;
  params.platform = &platform;
  Rig rig(Chip::kArcturus, params);
  rig.umc_model.set_counter(rig.base(3, 2), 0, 7);
  rig.umc_model.set64(rig.status_byte(7, 1), kStatusVal | kStatusUecc);
  rig.umc_model.set64(rig.addr_byte(7, 1), 0x1234567);
  UmcErrorRecord records[2];
  UmcQuery q;
  CHECK(rig.ras->query(&q, records) == UmcStatus::kOk);
  CHECK(platform.calls == (std::vector<bool>{false, true}));
  CHECK(!q.df_cstate_failed);
  CHECK_EQ(q.correctable, 7u);
  CHECK_EQ(q.uncorrectable, 1u);
  CHECK_EQ(q.records, 1u);
  CHECK_EQ(records[0].address, umc61_physical_address(0x1234567, 31));   // UMC 7 channel 1
  // A refused message is reported and the query still runs.
  platform.succeed = false;
  platform.calls.clear();
  rig.umc_model.set_counter(rig.base(0, 0), 1, 1);
  CHECK(rig.ras->query(&q, records) == UmcStatus::kOk);
  CHECK(q.df_cstate_failed);
  CHECK_EQ(q.correctable, 1u);
  CHECK(platform.calls.size() == 2);
  // init sends no SMU message.
  platform.calls.clear();
  CHECK(rig.ras->init() == UmcStatus::kOk);
  CHECK(platform.calls.empty());
}

void test_aldebaran_registers() {
  UmcRasParams params;
  params.die_id = 1;
  params.hash = UmcDfHash{true, false, true};
  Rig rig(Chip::kAldebaran, params);
  rig.umc_model.set(kRsmuByte, 0x80000000);   // Aldebaran has no RSMU index mode step: never touched
  rig.umc_model.set_counter(rig.base(1, 2), 0, 4);
  rig.umc_model.set_counter(rig.base(1, 2), 1, 5);
  rig.umc_model.set64(rig.status_byte(0, 0), kStatusVal | kStatusCecc);   // +1 correctable without ErrorCodeExt
  rig.umc_model.set64(rig.status_byte(3, 7), kStatusVal | kStatusUecc);
  rig.umc_model.set64(rig.addr_byte(3, 7), (uint64_t{0x3F} << 56) | 0x20008011);   // bits 63:56 ignored on UMC 6.7
  UmcErrorRecord records[kUmc67RetiredPages + 2];
  UmcQuery q;
  CHECK(rig.ras->query(&q, records) == UmcStatus::kOk);
  CHECK_EQ(q.correctable, 4u + 5 + 1);
  CHECK_EQ(q.uncorrectable, 1u);
  CHECK_EQ(q.records, kUmc67RetiredPages);
  const uint32_t index = *umc_channel_index(Chip::kAldebaran, 1, 3, 7);
  CHECK_EQ(index, 13u);
  uint64_t pages[kUmc67RetiredPages];
  umc67_retired_addresses(umc67_physical_address(0x20008011, index, params.hash), pages);
  for (uint32_t i = 0; i < kUmc67RetiredPages; ++i) {
    CHECK_EQ(records[i].address, pages[i]);
    CHECK(records[i].umc == 3 && records[i].channel == 7 && records[i].channel_index == 13 && records[i].uncorrectable);
  }
  CHECK_EQ(rig.umc_model.reads_of(kRsmuByte), 0u);
  // EccErrCntSel on UMC 6.7: only the chip select changes (no EccErrInt).
  for (uint32_t v : rig.umc_model.writes_to(4 * (rig.base(1, 2) + kEccErrCntSel67))) CHECK((v & ~1u) == 0);
  // Fewer record slots than pages: the count is complete, the slots hold the first ones.
  rig.umc_model.set64(rig.status_byte(3, 7), kStatusVal | kStatusUecc);
  UmcErrorRecord few[3];
  CHECK(rig.ras->query(&q, few) == UmcStatus::kOk);
  CHECK_EQ(q.records, kUmc67RetiredPages);
  CHECK_EQ(few[2].address, pages[2]);
  // A CPU-attached part: nothing at all.
  UmcRasParams attached;
  attached.cpu_attached_xgmi = true;
  Rig cpu(Chip::kAldebaran, attached);
  bool poison = true;
  CHECK(cpu.ras->init() == UmcStatus::kAbsent);
  CHECK(cpu.ras->query(&q, records) == UmcStatus::kAbsent);
  CHECK(cpu.ras->poison_mode(&poison) == UmcStatus::kAbsent);
  CHECK(cpu.umc_model.log().empty());
}

void test_poison_mode() {
  Rig rig(Chip::kAldebaran);
  bool poison = false;
  const uint32_t ctrl = 4 * (0x14000 + kEccCtrl67);
  rig.umc_model.set(ctrl, 0x000000FF);
  CHECK(rig.ras->poison_mode(&poison) == UmcStatus::kOk);
  CHECK(poison);
  rig.umc_model.set(ctrl, kEccCtrlUcFatalEn);
  CHECK(rig.ras->poison_mode(&poison) == UmcStatus::kOk);
  CHECK(!poison);
  Rig v20(Chip::kVega20);
  CHECK(v20.ras->poison_mode(&poison) == UmcStatus::kAbsent);
}

// An all-zero SMU ECC table of `version`.
std::vector<uint8_t> ecc_table(uint32_t version) {
  return std::vector<uint8_t>((version == 2 ? kEccTableEntryBytesV2 : kEccTableEntryBytesV1) * kEccTableEntries, 0);
}
ConstByteView view(const std::vector<uint8_t>& t) { return ConstByteView(t.data(), t.size()); }
void put_le(std::vector<uint8_t>& t, size_t at, uint64_t v, uint32_t bytes) {
  for (uint32_t i = 0; i < bytes; ++i) t[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put_entry(std::vector<uint8_t>& t, uint32_t version, uint32_t index, const UmcEccEntry& e) {
  const size_t at = size_t{version == 2 ? kEccTableEntryBytesV2 : kEccTableEntryBytesV1} * index;
  put_le(t, at, e.status, 8);
  put_le(t, at + 8, e.address, 8);
  put_le(t, at + 16, e.ce_count_lo_chip, 2);
  put_le(t, at + 18, e.ce_count_hi_chip, 2);
  put_le(t, at + 20, 0xDEADBEEF, 4);   // padding, ignored
  if (version == 2) put_le(t, at + 24, e.ce_address, 8);
}

void test_ecc_table() {
  CHECK_EQ(umc_ecc_table_version(Chip::kAldebaran, 0x00442900), 0u);
  CHECK_EQ(umc_ecc_table_version(Chip::kAldebaran, 0x00442A00), 1u);
  CHECK_EQ(umc_ecc_table_version(Chip::kAldebaran, 0x004436FF), 1u);
  CHECK_EQ(umc_ecc_table_version(Chip::kAldebaran, 0x00443700), 2u);
  CHECK_EQ(umc_ecc_table_version(Chip::kVega20, 0x00500000), 0u);

  UmcRasParams params;
  params.hash = UmcDfHash{true, false, false};
  Rig rig(Chip::kAldebaran, params);
  for (uint32_t version : {1u, 2u}) {
    std::vector<uint8_t> t = ecc_table(version);
    UmcEccEntry a;   // UMC 0 channel 1 (index 1): counts on both chip selects, a valid correctable status with an address
    a.ce_count_lo_chip = 3;
    a.ce_count_hi_chip = 0x100;
    a.status = kStatusVal | kStatusCecc;
    a.ce_address = 0x20008011;
    put_entry(t, version, 1, a);
    UmcEccEntry b;   // UMC 2 channel 5 (index 21): uncorrectable
    b.status = kStatusVal | kStatusUecc | kStatusPcc;
    b.address = (uint64_t{0xFF} << 56) | 0x1234;
    put_entry(t, version, 21, b);
    UmcEccEntry parsed;
    CHECK(parse_ecc_entry(view(t), version, 21, &parsed) == UmcStatus::kOk);
    CHECK_EQ(parsed.status, b.status);
    CHECK_EQ(parsed.address, b.address);
    CHECK(parse_ecc_entry(view(t), version, 32, &parsed) == UmcStatus::kBadArgument);
    CHECK(parse_ecc_entry(view(t), 3, 0, &parsed) == UmcStatus::kBadArgument);
    UmcErrorRecord records[kUmc67RetiredPages + 2];
    UmcQuery q;
    rig.umc_model.clear_log();
    CHECK(rig.ras->query_ecc_table(view(t), version, &q, records) == UmcStatus::kOk);
    CHECK(rig.umc_model.log().empty());   // no register access
    CHECK_EQ(q.correctable, 3u + 0x100 + 1);
    CHECK_EQ(q.uncorrectable, 1u);
    CHECK_EQ(q.records, kUmc67RetiredPages + (version == 2 ? 1u : 0u));
    uint64_t pages[kUmc67RetiredPages];
    umc67_retired_addresses(umc67_physical_address(0x1234, *umc_channel_index(Chip::kAldebaran, 0, 2, 5), params.hash), pages);
    // The entries are walked in index order: the correctable address of index 1 comes first in version 2.
    const uint32_t first = version == 2 ? 1u : 0u;
    if (version == 2) {
      CHECK(!records[0].uncorrectable);
      CHECK_EQ(records[0].address, umc67_physical_address(0x20008011, *umc_channel_index(Chip::kAldebaran, 0, 0, 1), params.hash));
      CHECK(records[0].umc == 0 && records[0].channel == 1);
    }
    for (uint32_t i = 0; i < kUmc67RetiredPages; ++i) {
      CHECK_EQ(records[first + i].address, pages[i]);
      CHECK(records[first + i].uncorrectable && records[first + i].umc == 2 && records[first + i].channel == 5);
    }
    // Every truncation: refused whole, nothing counted.
    for (size_t size = 0; size < t.size(); ++size) {
      CHECK(rig.ras->query_ecc_table(ConstByteView(t.data(), size), version, &q, records) == UmcStatus::kBadTable);
      CHECK(q.correctable == 0 && q.uncorrectable == 0 && q.records == 0);
    }
    for (uint32_t index = 0; index < kEccTableEntries; ++index) {
      const size_t entry_end = size_t{version == 2 ? kEccTableEntryBytesV2 : kEccTableEntryBytesV1} * (index + 1);
      CHECK(parse_ecc_entry(ConstByteView(t.data(), entry_end - 1), version, index, &parsed) == UmcStatus::kBadTable);
      CHECK(parse_ecc_entry(ConstByteView(t.data(), entry_end), version, index, &parsed) == UmcStatus::kOk);
    }
    // Bit flips: every result stays within the table's possible counts and record slots.
    for (size_t bit = 0; bit < t.size() * 8; bit += 7) {
      std::vector<uint8_t> f = t;
      f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CHECK(rig.ras->query_ecc_table(view(f), version, &q, records) == UmcStatus::kOk);
      CHECK(q.correctable <= uint64_t{kEccTableEntries} * (2 * 0xFFFF + 1));
      CHECK(q.uncorrectable <= kEccTableEntries);
      CHECK(q.records <= kEccTableEntries * (kUmc67RetiredPages + 1));
    }
    CHECK(rig.ras->query_ecc_table(view(t), 0, &q, records) == UmcStatus::kBadArgument);
  }
  Rig v20(Chip::kVega20);
  UmcQuery q;
  std::vector<uint8_t> t = ecc_table(1);
  CHECK(v20.ras->query_ecc_table(view(t), 1, &q, ArrayView<UmcErrorRecord>()) == UmcStatus::kBadArgument);
}

void test_dead_and_unusable() {
  {
    Rig rig(Chip::kVega20);
    rig.umc_model.set_dead(true);
    UmcQuery q;
    CHECK(rig.ras->query(&q, ArrayView<UmcErrorRecord>()) == UmcStatus::kDeviceLost);
    CHECK_EQ(q.uncorrectable, 0u);
    CHECK(rig.umc_model.writes_to(rig.status_byte(0, 0)).empty());
  }
  {
    // A pair outside the register BAR: the SMN cannot be used.
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    Bases far = bases(Chip::kAldebaran);
    far.nbio[0] = 0x01000000;
    AmdGfx9UmcRas ras(mmio, Chip::kAldebaran, far, UmcRasParams());
    UmcQuery q;
    bool poison = false;
    CHECK(ras.init() == UmcStatus::kSmnFailed);
    CHECK(ras.query(&q, ArrayView<UmcErrorRecord>()) == UmcStatus::kSmnFailed);
    CHECK(ras.poison_mode(&poison) == UmcStatus::kSmnFailed);
    AmdGfx9PcsRas pcs(mmio, Chip::kAldebaran, far);
    PcsQuery p;
    CHECK(pcs.query(&p) == UmcStatus::kSmnFailed);
    CHECK(pcs.reset() == UmcStatus::kSmnFailed);
  }
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9UmcRas ras(mmio, Chip::kVega10, bases(Chip::kVega10), UmcRasParams());
    UmcQuery q;
    CHECK(ras.init() == UmcStatus::kAbsent);
    CHECK(ras.query(&q, ArrayView<UmcErrorRecord>()) == UmcStatus::kAbsent);
  }
}

void test_df_hash() {
  // DF_CS_UMC_AON0_DfGlobalCtrl: GlbHashIntlvCtl64K [20], 2M [21], 1G [22] (Vega.KernelRegisters.md, DF 3.6 segment 0 index 0xFE).
  const UmcDfHash none = df_hash_from_global_ctrl(0xFF8FFFFFu);   // every other bit set
  CHECK(!none.hash_64k && !none.hash_2m && !none.hash_1g);
  const UmcDfHash h64 = df_hash_from_global_ctrl(1u << 20);
  CHECK(h64.hash_64k && !h64.hash_2m && !h64.hash_1g);
  const UmcDfHash h2m = df_hash_from_global_ctrl(1u << 21);
  CHECK(!h2m.hash_64k && h2m.hash_2m && !h2m.hash_1g);
  const UmcDfHash h1g = df_hash_from_global_ctrl(1u << 22);
  CHECK(!h1g.hash_64k && !h1g.hash_2m && h1g.hash_1g);
  const uint32_t global_ctrl_byte = 4 * (0x7000 + 0x00FE);
  for (const Chip chip : {Chip::kVega20, Chip::kArcturus, Chip::kAldebaran}) {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    gpu.bar.poke(global_ctrl_byte, (1u << 20) | (1u << 22) | 0x5);
    const Optional<UmcDfHash> read = read_df_hash(mmio, chip, bases(chip));
    CHECK(read.has_value());
    if (read.has_value()) CHECK(read->hash_64k && !read->hash_2m && read->hash_1g);
    gpu.bar.poke(global_ctrl_byte, 0xFFFFFFFFu);   // a lost device
    CHECK(!read_df_hash(mmio, chip, bases(chip)).has_value());
    Bases no_df = bases(chip);
    no_df.df = 0;
    CHECK(!read_df_hash(mmio, chip, no_df).has_value());
  }
  // DF 2.x / 3.0 chips: the register is in no companion, nothing is read.
  for (const Chip chip : {Chip::kVega10, Chip::kVega12, Chip::kRaven, Chip::kRenoir}) {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    gpu.bar.poke(global_ctrl_byte, 7u << 20);
    CHECK(!read_df_hash(mmio, chip, bases(chip)).has_value());
  }
}

void test_pcs() {
  CHECK(pcs_links(Chip::kVega20).size() == 4);
  CHECK(pcs_links(Chip::kArcturus).size() == 8);
  CHECK(pcs_links(Chip::kAldebaran).size() == 10);
  CHECK(pcs_links(Chip::kVega10).size() == 0);
  CHECK_EQ(pcs_links(Chip::kArcturus)[2].status, 0x11AF0210u + 0x500000);
  CHECK_EQ(pcs_links(Chip::kArcturus)[5].status, 0x11AF0210u + 0x800000);
  CHECK_EQ(pcs_links(Chip::kAldebaran)[7].status, 0x11A0020Cu + 7 * 0x100000);
  CHECK_EQ(pcs_links(Chip::kAldebaran)[7].mask, 0x11A00218u + 7 * 0x100000);
  CHECK_EQ(pcs_links(Chip::kAldebaran)[9].status, 0x12300210u);
  {
    FakeAmdGfx9Gpu gpu;
    FakeAmdGfx9Umc smn(gpu.bar);
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9PcsRas pcs(mmio, Chip::kVega20, bases(Chip::kVega20));
    // XGMI link 1: CRCErr, DeskewErr, RecoveryRelockAttemptErr; ClearBERAccum and a BERAccumulator value are not errors; bits 2-4,
    // 14 and 22 are not in the GOPX16 list.
    smn.set(0x11BF0210, (1u << 5) | (1u << 13) | (1u << 21) | (1u << 23) | (0xABu << 24) | (1u << 2) | (1u << 14) | (1u << 22));
    smn.set(0x11DF0210, 1u << 0);   // WAFL link 1: DataLossErr
    PcsQuery q;
    CHECK(pcs.query(&q) == UmcStatus::kOk);
    CHECK_EQ(q.uncorrectable, 4u);
    CHECK_EQ(q.links_in_error, 0b1010u);
    CHECK(pcs.reset() == UmcStatus::kOk);
    for (const PcsLink& link : pcs_links(Chip::kVega20)) {
      CHECK(smn.writes_to(link.status) == (std::vector<uint32_t>{0xFFFFFFFFu, 0}));
      CHECK_EQ(smn.value(link.status), 0u);
    }
    // A status whose bits are all outside the list counts nothing and marks no link.
    smn.set(0x11AF0210, 0xFF800000u | (1u << 14));
    CHECK(pcs.query(&q) == UmcStatus::kOk);
    CHECK(q.uncorrectable == 0 && q.links_in_error == 0);
  }
  {
    FakeAmdGfx9Gpu gpu;
    FakeAmdGfx9Umc smn(gpu.bar);
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9PcsRas pcs(mmio, Chip::kAldebaran, bases(Chip::kAldebaran));
    // XGMI link 3 (XGMI3X16 layout): bits 2, 14, 22 and 28 count there; the mask removes bit 28.
    smn.set(0x11D0020C, (1u << 2) | (1u << 14) | (1u << 22) | (1u << 28) | (1u << 30));
    smn.set(0x11D00218, 1u << 28);
    // WAFL link 0 (GOPX16 layout) with its mask removing DataLossErr.
    smn.set(0x12200210, (1u << 0) | (1u << 1) | (1u << 2));
    smn.set(0x12200218, 1u << 0);
    PcsQuery q;
    CHECK(pcs.query(&q) == UmcStatus::kOk);
    CHECK_EQ(q.uncorrectable, 3u + 1);
    CHECK_EQ(q.links_in_error, (1u << 3) | (1u << 8));
    // Mask registers are read only for links in error.
    CHECK_EQ(smn.reads_of(0x11A00218), 0u);
    CHECK_EQ(smn.reads_of(0x11D00218), 1u);
    CHECK(pcs.reset() == UmcStatus::kOk);
    CHECK(smn.writes_to(0x11D00218).empty());
  }
  {
    FakeAmdGfx9Gpu gpu;
    drivertest::FakeDriverTime time;
    hardware::amd_core::AmdCoreMmio mmio(gpu.bar, time);
    AmdGfx9PcsRas pcs(mmio, Chip::kRaven, bases(Chip::kRaven));
    PcsQuery q;
    CHECK(pcs.query(&q) == UmcStatus::kAbsent);
    CHECK(pcs.reset() == UmcStatus::kAbsent);
  }
}

void test_threads() {
  // 32 correctable errors, one per channel; four threads query at once. Each count is read and reset under the lock, so the errors are
  // counted exactly once in total.
  Rig rig(Chip::kVega20);
  for (uint32_t u = 0; u < 8; ++u) {
    for (uint32_t c = 0; c < 4; ++c) rig.umc_model.set_counter(rig.base(u, c), c & 1, 1);
  }
  uint64_t totals[4] = {};
  bool ok[4] = {};
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([&, i] {
      UmcQuery q;
      ok[i] = rig.ras->query(&q, ArrayView<UmcErrorRecord>()) == UmcStatus::kOk;
      totals[i] = q.correctable;
    });
  }
  for (auto& t : threads) t.join();
  CHECK(ok[0] && ok[1] && ok[2] && ok[3]);
  CHECK_EQ(totals[0] + totals[1] + totals[2] + totals[3], 32u);
}

}  // namespace

int main() {
  test_geometry();
  test_channel_index();
  test_address_conversion();
  test_status_rules();
  test_init_vega20();
  test_query_vega20();
  test_arcturus_platform();
  test_aldebaran_registers();
  test_poison_mode();
  test_ecc_table();
  test_dead_and_unusable();
  test_df_hash();
  test_pcs();
  test_threads();
  if (g_failed) {
    printf("AmdGfx9UmcRasTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdGfx9UmcRasTest: all passed\n");
  return 0;
}
