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

// Host test of docs/Hardware/AMD/Navi4x.md section 13.2 (LSDMA 7.0 PIO copy and fill, memory power) and section 15.8 (UMC 8.14 error
// counters through SMN, the ATHUB fatal-error event) against the register model: the register sequences, piece splitting, every refusal
// (nothing written), time-outs and error bits, and several threads sharing the engine and the SMN pair.
#include <stdio.h>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
#include "FakeAmdNavi4xGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xLsdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRas.hpp"

using namespace hardware::amd_navi4x;
using hardware::amd_core::IpVersion;
using drivertest::FakeNavi4xGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kIdle = (1u << 31) | (1u << 28);
constexpr IpVersion kLsdma70{7, 0, 0};

// The PIO engine: a command write records the operation (addresses, pattern, control, command) and leaves PIO_STATUS at `after`.
struct LsdmaModel {
  struct Op {
    uint64_t dst, src;
    uint32_t pattern, control, command;
  };
  explicit LsdmaModel(FakeNavi4xGpu& gpu) : gpu(gpu) {
    gpu.regs.poke(gpu.at(reg::kLsdmaPioStatus), kIdle);
    gpu.regs.define(gpu.at(reg::kLsdmaPioCommand)).on_write([this](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex);
      Op op;
      op.dst = peek(reg::kLsdmaPioDstAddrLo) | uint64_t{peek(reg::kLsdmaPioDstAddrHi)} << 32;
      op.src = peek(reg::kLsdmaPioSrcAddrLo) | uint64_t{peek(reg::kLsdmaPioSrcAddrHi)} << 32;
      op.pattern = peek(reg::kLsdmaPioConstfillData);
      op.control = peek(reg::kLsdmaPioControl);
      op.command = static_cast<uint32_t>(value);
      ops.push_back(op);
      const uint32_t status = ops.size() == fail_at ? fail_status : kIdle;
      this->gpu.regs.poke(this->gpu.at(reg::kLsdmaPioStatus), status);
    });
  }
  uint32_t peek(reg::Reg r) { return static_cast<uint32_t>(gpu.regs.peek(gpu.at(r))); }
  FakeNavi4xGpu& gpu;
  std::mutex mutex;
  std::vector<Op> ops;
  size_t fail_at = 0;          // 1-based operation whose status is fail_status
  uint32_t fail_status = 0;
};

void test_lsdma_copy() {
  FakeNavi4xGpu gpu;
  LsdmaModel model(gpu);
  AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
  CHECK(lsdma.present());
  const LsdmaResult r = lsdma.copy(0x0000'8000'0000'1000ull, 0x0000'0012'3456'7000ull, 0x2000);
  CHECK(r.status == LsdmaStatus::kOk && r.bytes_done == 0x2000);
  CHECK(model.ops.size() == 1);
  CHECK(model.ops[0].dst == 0x0000'8000'0000'1000ull && model.ops[0].src == 0x0000'0012'3456'7000ull);
  CHECK(model.ops[0].control == 0 && model.ops[0].command == 0x2000);   // locations, increments, overlap, fill all 0
  // The command is the last write of the piece (it starts the operation); the control word is written before it.
  const std::vector<uint64_t> control = gpu.regs.writes_to(gpu.at(reg::kLsdmaPioControl));
  CHECK(control.size() == 1 && control[0] == 0);
  CHECK(gpu.regs.writes_to(gpu.at(reg::kLsdmaPioConstfillData)).empty());
}

void test_lsdma_pieces() {
  FakeNavi4xGpu gpu;
  LsdmaModel model(gpu);
  AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
  // 2 full pieces and a tail of 6 bytes.
  const uint64_t bytes = 2 * kLsdmaMaxPiece + 6;
  const LsdmaResult r = lsdma.copy(0x100000000ull, 0x400000000ull, bytes);
  CHECK(r.status == LsdmaStatus::kOk && r.bytes_done == bytes);
  CHECK(model.ops.size() == 3);
  CHECK(model.ops[0].command == kLsdmaMaxPiece && model.ops[1].command == kLsdmaMaxPiece && model.ops[2].command == 6);
  CHECK(model.ops[1].dst == 0x100000000ull + kLsdmaMaxPiece && model.ops[1].src == 0x400000000ull + kLsdmaMaxPiece);
  CHECK(model.ops[2].dst == 0x100000000ull + 2 * kLsdmaMaxPiece && model.ops[2].src == 0x400000000ull + 2 * kLsdmaMaxPiece);
  // The largest piece fits BYTE_COUNT and keeps 4-byte phase.
  CHECK(kLsdmaMaxPiece <= reg::kLsdmaPioCommand_ByteCount.mask() && kLsdmaMaxPiece % 4 == 0);
}

void test_lsdma_fill() {
  FakeNavi4xGpu gpu;
  LsdmaModel model(gpu);
  AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
  const LsdmaResult r = lsdma.fill(0x2000'0000ull, 0xDEADBEEF, kLsdmaMaxPiece + 8);
  CHECK(r.status == LsdmaStatus::kOk && model.ops.size() == 2);
  CHECK(model.ops[0].pattern == 0xDEADBEEF && model.ops[0].command == (static_cast<uint32_t>(kLsdmaMaxPiece) | 1u << 31));
  CHECK(model.ops[1].command == (8u | 1u << 31) && model.ops[1].dst == 0x2000'0000ull + kLsdmaMaxPiece);
  // A fill writes no source address.
  CHECK(gpu.regs.writes_to(gpu.at(reg::kLsdmaPioSrcAddrLo)).empty() && gpu.regs.writes_to(gpu.at(reg::kLsdmaPioSrcAddrHi)).empty());
}

void test_lsdma_refusals() {
  FakeNavi4xGpu gpu;
  LsdmaModel model(gpu);
  AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
  gpu.regs.clear_log();
  CHECK(lsdma.copy(0x1000, 0x2000, 0).status == LsdmaStatus::kBadArgument);
  CHECK(lsdma.copy(kLsdmaAddressLimit - 0x10, 0x2000, 0x20).status == LsdmaStatus::kBadArgument);   // passes 2^48
  CHECK(lsdma.copy(0x1000, ~0ull - 4, 0x20).status == LsdmaStatus::kBadArgument);                   // wraps
  CHECK(lsdma.copy(0x1000, 0x1800, 0x1000).status == LsdmaStatus::kBadArgument);                     // overlap
  CHECK(lsdma.copy(0x1800, 0x1000, 0x1000).status == LsdmaStatus::kBadArgument);
  CHECK(lsdma.copy(0x1000, 0x1000, 4).status == LsdmaStatus::kBadArgument);
  CHECK(lsdma.copy(0x2000, 0x1000, 0x1000).status == LsdmaStatus::kOk);   // touching, not overlapping
  gpu.regs.clear_log();
  CHECK(lsdma.fill(0x1002, 0, 0x100).status == LsdmaStatus::kBadArgument);   // misaligned destination
  CHECK(lsdma.fill(0x1000, 0, 0x102).status == LsdmaStatus::kBadArgument);   // misaligned length
  CHECK(lsdma.fill(0x1000, 0, 0).status == LsdmaStatus::kBadArgument);
  CHECK(gpu.regs.write_count() == 0);

  // Another version (7.1 moved the registers) or no block: absent, nothing written.
  AmdNavi4xLsdma other(gpu.mmio, IpVersion{7, 1, 0});
  CHECK(!other.present() && other.fill(0x1000, 0, 4).status == LsdmaStatus::kAbsent);
  other.set_memory_power(true);
  SegmentBases bases = drivertest::fake_navi4x_bases();
  bases.count[static_cast<uint32_t>(reg::Block::kLsdma)] = 0;
  FakeNavi4xGpu bare(bases);
  AmdNavi4xLsdma none(bare.mmio, kLsdma70);
  CHECK(!none.present() && none.copy(0x1000, 0x8000, 4).status == LsdmaStatus::kAbsent);
  none.set_memory_power(true);
  CHECK(gpu.regs.write_count() == 0 && bare.regs.write_count() == 0);
  CHECK(lsdma_status_name(LsdmaStatus::kTimeout)[0] != '?');
}

void test_lsdma_failures() {
  {
    // Busy before the request: nothing written.
    FakeNavi4xGpu gpu;
    LsdmaModel model(gpu);
    gpu.regs.poke(gpu.at(reg::kLsdmaPioStatus), 1u << 28);   // FIFO empty, not idle
    AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
    gpu.regs.clear_log();
    const LsdmaResult r = lsdma.copy(0x1000, 0x8000, 0x100, 50);
    CHECK(r.status == LsdmaStatus::kBusy && r.pio_status == (1u << 28) && gpu.regs.write_count() == 0);
  }
  {
    // The second piece times out (idle, FIFO not empty): the first counts as done, no third piece.
    FakeNavi4xGpu gpu;
    LsdmaModel model(gpu);
    model.fail_at = 2;
    model.fail_status = 1u << 31;
    AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
    const LsdmaResult r = lsdma.fill(0x1000'0000ull, 0, 3 * kLsdmaMaxPiece, 100);
    CHECK(r.status == LsdmaStatus::kTimeout && r.bytes_done == kLsdmaMaxPiece && model.ops.size() == 2);
  }
  {
    // Every error bit fails the request with the status word.
    const reg::Field errors[] = {reg::kLsdmaPioStatus_ErrorInvalidAddr,     reg::kLsdmaPioStatus_ErrorZeroCount,
                                 reg::kLsdmaPioStatus_ErrorDramEcc,         reg::kLsdmaPioStatus_ErrorSramEcc,
                                 reg::kLsdmaPioStatus_ErrorWrretNackGenErr, reg::kLsdmaPioStatus_ErrorRdretNackGenErr,
                                 reg::kLsdmaPioStatus_ErrorWrretNackPrt,    reg::kLsdmaPioStatus_ErrorRdretNackPrt};
    for (const reg::Field& f : errors) {
      FakeNavi4xGpu gpu;
      LsdmaModel model(gpu);
      model.fail_at = 1;
      model.fail_status = kIdle | f.mask();
      AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
      const LsdmaResult r = lsdma.copy(0x1000, 0x10000, 0x100);
      CHECK(r.status == LsdmaStatus::kHardwareError && r.pio_status == (kIdle | f.mask()) && r.bytes_done == 0);
      CHECK((lsdma_error_mask() & f.mask()) == f.mask());
    }
    // The other status fields (FIFO counts) are not errors.
    CHECK((lsdma_error_mask() & (reg::kLsdmaPioStatus_CmdInFifo.mask() | reg::kLsdmaPioStatus_CmdProcessing.mask() | kIdle)) == 0);
  }
}

void test_lsdma_memory_power() {
  FakeNavi4xGpu gpu;
  AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
  const uint64_t at = gpu.at(reg::kLsdmaMemPowerCtrl);
  gpu.regs.poke(at, 0xF0);
  lsdma.set_memory_power(true);
  CHECK(gpu.regs.peek(at) == 0xF1);
  lsdma.set_memory_power(true);   // unchanged: no second write
  CHECK(gpu.regs.writes_to(at).size() == 1);
  lsdma.set_memory_power(false);
  CHECK(gpu.regs.peek(at) == 0xF0);
}

void test_lsdma_threads() {
  FakeNavi4xGpu gpu;
  LsdmaModel model(gpu);
  AmdNavi4xLsdma lsdma(gpu.mmio, kLsdma70);
  // Every operation's registers are consistent: the PIO set is never mixed between two callers.
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&, t] {
      for (uint32_t i = 0; i < 50; ++i) {
        const uint64_t base = uint64_t{t + 1} << 32;
        CHECK(lsdma.fill(base + i * 0x1000, 0xA0000000u | t, 0x1000).status == LsdmaStatus::kOk);
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(model.ops.size() == 200);
  for (const LsdmaModel::Op& op : model.ops) CHECK((op.dst >> 32) == (op.pattern & 0xF) + 1);
}

// --- 15.8 -------------------------------------------------------------------------------------------------------------------------------------

// The SMN pair (BIF_BX0_PCIE_INDEX / _DATA) over a word store.
struct SmnModel {
  explicit SmnModel(FakeNavi4xGpu& gpu) : gpu(gpu) {
    const uint64_t index = gpu.at(reg::kBifBx0PcieIndex);
    gpu.regs.define(gpu.at(reg::kBifBx0PcieData))
        .on_read([this, index](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex);
          const uint32_t address = static_cast<uint32_t>(this->gpu.regs.peek(index));
          reads.push_back(address);
          order.push_back(false);
          return store[address];
        })
        .on_write([this, index](uint64_t value) {
          std::lock_guard<std::mutex> guard(mutex);
          const uint32_t address = static_cast<uint32_t>(this->gpu.regs.peek(index));
          store[address] = static_cast<uint32_t>(value);
          writes.push_back({address, static_cast<uint32_t>(value)});
          order.push_back(true);
        });
  }
  uint32_t get(uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex);
    return store[address];
  }
  void set(uint32_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex);
    store[address] = value;
  }
  FakeNavi4xGpu& gpu;
  std::mutex mutex;
  std::map<uint32_t, uint32_t> store;
  std::vector<uint32_t> reads;
  std::vector<std::pair<uint32_t, uint32_t>> writes;
  std::vector<bool> order;   // every data access in order: true for a write
};

std::unique_ptr<hardware::amd_core::DiscoveryTable> table_with_umc(uint32_t instances, uint32_t base) {
  auto table = std::make_unique<hardware::amd_core::DiscoveryTable>();
  table->valid = true;
  for (uint32_t i = 0; i < instances; ++i) {
    hardware::amd_core::IpEntry& e = table->entries[table->entry_count++];
    e.hw_id = hardware::amd_core::hwid::kUmc;
    e.instance = static_cast<uint8_t>(i);
    e.version = IpVersion{8, 14, 0};
    e.base_count = 1;
    e.base[0] = base + 0x1000 * i;   // only instance 0's base is used (15.8 strides)
  }
  return table;
}

void test_ras_supported() {
  CHECK(ras_supported(IpVersion{14, 0, 3}, false));
  CHECK(!ras_supported(IpVersion{14, 0, 3}, true));    // never on a virtual function
  CHECK(!ras_supported(IpVersion{14, 0, 2}, false));   // Navi 44
  CHECK(!ras_supported(IpVersion{14, 0, 5}, false));
  CHECK(!ras_supported(IpVersion{13, 0, 3}, false));
}

void test_umc_layout() {
  UmcLayout layout;
  auto table = table_with_umc(8, 0x00054000);
  CHECK(umc_layout(*table, &layout) == UmcStatus::kOk && layout.instances == 8 && layout.channels() == 16);
  CHECK(layout.word(0, umc::kGeccErrCntSel) == 0x00054000 + 0x328);
  CHECK(layout.word(1, umc::kGeccErrCnt) == 0x00054000 + 0x329 + 0x400);
  CHECK(layout.word(5, umc::kGeccErrCnt) == 0x00054000 + 0x329 + 0x400 + 2 * 0x40000);
  CHECK(umc::kCounterInitial == 0);

  auto empty = table_with_umc(0, 0);
  CHECK(umc_layout(*empty, &layout) == UmcStatus::kAbsent && layout.instances == 0);
  auto nobase = table_with_umc(2, 0x1000);
  nobase->entries[0].base_count = 0;
  CHECK(umc_layout(*nobase, &layout) == UmcStatus::kAbsent);
  auto many = table_with_umc(17, 0x1000);
  CHECK(umc_layout(*many, &layout) == UmcStatus::kTooMany);
  // The last channel's byte address must fit the 32-bit SMN index.
  auto high = table_with_umc(2, 0x3FFC0000);
  CHECK(umc_layout(*high, &layout) == UmcStatus::kOutOfRange);
  auto edge = table_with_umc(1, 0x3FFFFFFF - 0x329 - 0x400);
  CHECK(umc_layout(*edge, &layout) == UmcStatus::kOk);
  CHECK(umc_status_name(UmcStatus::kOutOfRange)[0] != '?');
}

void test_umc_init_query() {
  FakeNavi4xGpu gpu;
  SmnModel smn(gpu);
  UmcLayout layout;
  auto table = table_with_umc(2, 0x00054000);
  CHECK(umc_layout(*table, &layout) == UmcStatus::kOk);
  AmdNavi4xUmc counters(gpu.mmio, layout);
  for (uint32_t c = 0; c < 4; ++c) {
    smn.set(layout.word(c, umc::kGeccErrCntSel) * 4, 0x0003'B0FFu);   // GeccErrInt 3 and other bits set
    smn.set(layout.word(c, umc::kGeccErrCnt) * 4, 0x1234'5678u);
  }
  counters.init();
  for (uint32_t c = 0; c < 4; ++c) {
    // GeccErrInt = 1, every other bit kept; the counter at the initial value 0.
    CHECK(smn.get(layout.word(c, umc::kGeccErrCntSel) * 4) == ((0x0003'B0FFu & ~0x3000u) | 0x1000u));
    CHECK(smn.get(layout.word(c, umc::kGeccErrCnt) * 4) == 0);
  }
  // Byte addresses reach the index register (dword address x 4).
  CHECK(smn.writes.size() == 8 && smn.writes[0].first == (0x00054000u + 0x328) * 4 && smn.writes[1].first == (0x00054000u + 0x329) * 4);

  smn.set(layout.word(0, umc::kGeccErrCnt) * 4, 3 | 1u << 16);
  smn.set(layout.word(1, umc::kGeccErrCnt) * 4, 0);
  smn.set(layout.word(2, umc::kGeccErrCnt) * 4, 0xFFFF);
  smn.set(layout.word(3, umc::kGeccErrCnt) * 4, 5u << 16);
  smn.writes.clear();
  smn.reads.clear();
  smn.order.clear();
  const UmcCounts found = counters.query();
  CHECK(found.correctable == 3 + 0xFFFF && found.uncorrectable == 6);
  // Every channel read first, then the initial value written back to every channel (each write is read back to post it).
  CHECK(smn.reads.size() == 8 && smn.writes.size() == 4 && smn.order.size() == 12);
  for (uint32_t i = 0; i < 4; ++i) CHECK(!smn.order[i]);
  for (uint32_t i = 4; i < 12; ++i) CHECK(smn.order[i] == (i % 2 == 0));
  for (uint32_t c = 0; c < 4; ++c) {
    CHECK(smn.reads[c] == layout.word(c, umc::kGeccErrCnt) * 4);
    CHECK(smn.writes[c].first == layout.word(c, umc::kGeccErrCnt) * 4 && smn.writes[c].second == 0);
  }
  const UmcCounts again = counters.query();
  CHECK(again.correctable == 0 && again.uncorrectable == 0);
  CHECK(counters.totals().correctable == 3 + 0xFFFF && counters.totals().uncorrectable == 6);
}

void test_umc_threads() {
  // UMC queries and PSP-style SMN users on several threads: the index/data pair is never interleaved (each read sees its own address).
  FakeNavi4xGpu gpu;
  SmnModel smn(gpu);
  UmcLayout layout;
  auto table = table_with_umc(4, 0x00054000);
  CHECK(umc_layout(*table, &layout) == UmcStatus::kOk);
  AmdNavi4xUmc counters(gpu.mmio, layout);
  counters.init();
  for (uint32_t i = 0; i < 64; ++i) smn.set(0x100000 + i * 4, 0xC0DE0000u | i);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 2; ++t) {
    threads.emplace_back([&] {
      for (uint32_t i = 0; i < 100; ++i) (void)counters.query();
    });
    threads.emplace_back([&] {
      for (uint32_t i = 0; i < 400; ++i) {
        const uint32_t k = i % 64;
        CHECK(gpu.mmio.smn_read32(0x100000 + k * 4) == (0xC0DE0000u | k));
      }
    });
  }
  for (std::thread& th : threads) th.join();
  CHECK(counters.totals().correctable == 0);
}

void test_athub_fatal() {
  FakeNavi4xGpu gpu;
  const uint64_t at = gpu.at(reg::kBifBx0BifDoorbellIntCntl);
  constexpr uint32_t kStatus = 1u << 2, kClear = 1u << 18, kDisable = 1u << 26;
  gpu.regs.poke(at, kDisable | (1u << 24));
  AmdNavi4xAthubFatal athub(gpu.mmio);
  // Not enabled: the status is not even read.
  gpu.regs.poke_bits(at, kStatus);
  CHECK(!athub.check() && gpu.regs.read_count(at) == 0);
  gpu.regs.poke_bits(at, 0, kStatus);
  athub.enable(true);
  CHECK(athub.enabled() && gpu.regs.peek(at) == (1u << 24));   // only the ATHUB disable bit cleared
  CHECK(!athub.check() && gpu.regs.writes_to(at).size() == 1);  // no event: nothing written
  // The status clears through the clear bit (write one to clear in the model).
  gpu.regs.define(at).on_write([&](uint64_t value) {
    if ((value & kClear) != 0) gpu.regs.poke_bits(at, 0, kStatus | kClear);
  });
  gpu.regs.poke_bits(at, kStatus);
  CHECK(athub.check() && athub.fatal() && athub.events() == 1);   // the first event requests the reset
  CHECK((gpu.regs.peek(at) & kStatus) == 0);
  gpu.regs.poke_bits(at, kStatus);
  CHECK(!athub.check() && athub.events() == 2);   // later events are ignored until the reset
  athub.reset_done();
  gpu.regs.poke_bits(at, kStatus);
  CHECK(athub.check() && athub.events() == 3);
  athub.enable(false);
  CHECK(!athub.enabled() && (gpu.regs.peek(at) & kDisable) != 0);
}

}  // namespace

int main() {
  test_lsdma_copy();
  test_lsdma_pieces();
  test_lsdma_fill();
  test_lsdma_refusals();
  test_lsdma_failures();
  test_lsdma_memory_power();
  test_lsdma_threads();
  test_ras_supported();
  test_umc_layout();
  test_umc_init_query();
  test_umc_threads();
  test_athub_fatal();
  if (g_failed != 0) {
    printf("AmdNavi4xRasTest: %d check(s) failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xRasTest: all checks passed\n");
  return 0;
}
