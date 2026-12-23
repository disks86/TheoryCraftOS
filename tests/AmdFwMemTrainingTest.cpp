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

// Host test of the GDDR6 memory training (AmdFwMemTraining, AmdFwPsp::memory_training_command) against docs/Hardware/AMD/FirmwarePspSmu.md
// section 8.11: the operation rules, the command registers and the 3 s budget, the BIST save and restore of the lowest 32 MiB, the cache copies,
// and every failure path giving its buffer back. A small PSP model on C2PMSG_35 plays the bootloader and the BIST.
#include <stdio.h>
#include <vector>
#include "FakeAmdFwGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwMemTraining.hpp"

using namespace hardware::amd_fw;
using amd_fw_test::FakeAmdFwGpu;
using drivertest::FakeDriverTime;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kMp0Seg0 = 0x16000;
constexpr uint64_t kVramBytes = 48ull << 20;
constexpr uint64_t kArea = 40ull << 20;   // the training data area, 1 MiB aligned

struct Vram final : IAmdFwVramAccess {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(kVramBytes, 0);
  bool fail_reads = false, fail_writes = false;
  int reads = 0, writes = 0;
  bool read_vram(uint64_t offset, ByteView out) override {
    ++reads;
    if (fail_reads || offset > bytes.size() || bytes.size() - offset < out.size()) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = bytes[offset + i];
    return true;
  }
  bool write_vram(uint64_t offset, ConstByteView in) override {
    ++writes;
    if (fail_writes || offset > bytes.size() || bytes.size() - offset < in.size()) return false;
    for (uint64_t i = 0; i < in.size(); ++i) bytes[offset + i] = in[i];
    return true;
  }
};

// The PSP side of 8.11: a command on C2PMSG_35 runs the training (a long one first runs the BIST over the lowest 32 MiB), writes the
// training data at offset 0x8000 of the area C2PMSG_36 names, and answers bit 31 with `status` in bits 15:0.
struct Psp {
  Psp(FakeAmdFwGpu& gpu, AmdFwPsp& psp, Vram& vram) : gpu_(gpu), psp_(psp), vram_(vram) {
    gpu.mmio.poke(c2p35(), 0x80000000u);
    gpu.mmio.define(c2p35()).on_write([this](uint64_t value) { command(static_cast<uint32_t>(value)); });
  }
  uint64_t c2p35() const { return psp_.regs()[PspReg::C2p35]; }
  uint64_t c2p36() const { return psp_.regs()[PspReg::C2p36]; }
  void command(uint32_t value) {
    commands.push_back(value);
    areas.push_back(uint64_t{static_cast<uint32_t>(gpu_.mmio.peek(c2p36()))} << 20);
    // The BIST ran: the saved range must come back after the training.
    if (value == 0x100000u) for (uint64_t i = 0; i < kTrainingBistBytes; i += 4096) vram_.bytes[i] = 0xEE;
    const uint64_t data = areas.back() + kGddr6TrainingDataOffset;
    if (data + kGddr6TrainingDataBytes <= vram_.bytes.size())
      for (uint64_t i = 0; i < kGddr6TrainingDataBytes; ++i) vram_.bytes[data + i] = static_cast<uint8_t>(0x40 + i + value);
    if (hangs) {
      gpu_.mmio.poke(c2p35(), value);
      return;
    }
    gpu_.mmio.poke(c2p35(), 0x80000000u | (status & 0xFFFFu));
  }
  std::vector<uint32_t> commands;
  std::vector<uint64_t> areas;
  uint32_t status = 0;
  bool hangs = false;

 private:
  FakeAmdFwGpu& gpu_;
  AmdFwPsp& psp_;
  Vram& vram_;
};

struct Gpu : FakeAmdFwGpu {
  Gpu() {
    set_segment(Ip::Mp0, 0, kMp0Seg0);
    vram = kVramBytes;
  }
};

void test_operation_rules() {
  TrainingCacheState none;
  // Cold boot: LONG sets SAVE.
  CHECK_EQ(memory_training_operations(kTrainLong, none), kTrainLong | kTrainSave);
  // SHORT implies RESTORE; no cache signature makes it SAVE; no valid header then LONG; LONG clears SHORT.
  CHECK_EQ(memory_training_operations(kTrainShort, none), kTrainLong | kTrainSave | kTrainRestore);
  TrainingCacheState good{true, true, true};
  CHECK_EQ(memory_training_operations(kTrainShort, good), kTrainShort | kTrainRestore);
  CHECK_EQ(memory_training_operations(kTrainRestore, good), kTrainRestore);
  // A valid header whose cache does not match: SAVE (and no LONG, since the header is valid).
  TrainingCacheState stale{true, true, false};
  CHECK_EQ(memory_training_operations(kTrainShort, stale), kTrainShort | kTrainRestore | kTrainSave);
  CHECK_EQ(memory_training_operations(0, stale), kTrainSave);
  // RESTORE without a signature but with a valid header: SAVE only.
  TrainingCacheState no_signature{false, true, true};
  CHECK_EQ(memory_training_operations(kTrainRestore, no_signature), kTrainRestore | kTrainSave);
  // SAVE without a valid header: LONG.
  CHECK_EQ(memory_training_operations(kTrainSave, TrainingCacheState{true, false, false}), kTrainSave | kTrainLong);
  // SHORT still implies RESTORE first; LONG then drops SHORT (run() ignores RESTORE with LONG).
  CHECK_EQ(memory_training_operations(kTrainLong | kTrainShort, good), kTrainLong | kTrainSave | kTrainRestore);
  // Unknown bits are dropped; nothing requested and nothing stale: nothing.
  CHECK_EQ(memory_training_operations(0xF0u, good), 0u);
  CHECK_EQ(memory_training_operations(0, none), 0u);
  // Every request and every state: the result never holds SHORT with LONG, LONG always comes with SAVE, SAVE without a header always LONG.
  for (uint32_t req = 0; req < 16; ++req) {
    for (uint32_t s = 0; s < 8; ++s) {
      const TrainingCacheState st{(s & 1) != 0, (s & 2) != 0, (s & 4) != 0};
      const uint32_t ops = memory_training_operations(req, st);
      CHECK(!((ops & kTrainLong) && (ops & kTrainShort)));
      CHECK(!(ops & kTrainLong) || (ops & kTrainSave));
      CHECK(!(ops & kTrainSave) || st.p2c_header_valid || (ops & kTrainLong));
    }
  }
}

void test_command() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 7), false) == PspStatus::Ok);
  Vram vram;
  Psp model(gpu, psp, vram);
  CHECK(psp.memory_training_command(kArea, false) == PspStatus::Ok);
  CHECK(model.commands.size() == 1 && model.commands[0] == 0x200000u && model.areas[0] == kArea);
  CHECK(gpu.mmio.wrote_in_order({{psp.regs()[PspReg::C2p36], kArea >> 20}, {psp.regs()[PspReg::C2p35], 0x200000u}}));
  CHECK(psp.memory_training_command(kArea, true) == PspStatus::Ok && model.commands.back() == 0x100000u);
  // Status bits 15:0 non-zero fail; an unaligned area is refused before any write.
  model.status = 3;
  CHECK(psp.memory_training_command(kArea, false) == PspStatus::CommandFailed);
  model.status = 0;
  const size_t before = model.commands.size();
  CHECK(psp.memory_training_command(kArea + 0x1000, false) == PspStatus::BadArgument);
  CHECK(model.commands.size() == before);
  // The PSP never answers: Timeout within the 3 s budget (plus one poll interval).
  model.hangs = true;
  const uint64_t start = time.total_delay_us();
  CHECK(psp.memory_training_command(kArea, true) == PspStatus::Timeout);
  CHECK(time.total_delay_us() - start >= kMemoryTrainingWaitUs && time.total_delay_us() - start <= kMemoryTrainingWaitUs + kMemoryTrainingPollUs);
  // The bootloader never ready: no command written, Timeout after the same budget.
  model.hangs = false;
  gpu.mmio.poke(psp.regs()[PspReg::C2p35], 0);
  const size_t sent = model.commands.size();
  CHECK(psp.memory_training_command(kArea, true) == PspStatus::Timeout);
  CHECK(model.commands.size() == sent);
  // Variants without the service (6.2 table): v3.1, v12, v10, 15.0.8.
  for (const IpVersion v : {ip(9, 0, 0), ip(12, 0, 1), ip(10, 0, 0), ip(15, 0, 8)}) {
    Gpu other_gpu;
    other_gpu.set_segment(Ip::Mp0, 1, 0x20000);
    AmdFwPsp other(other_gpu, time);
    CHECK(other.init(v, false) == PspStatus::Ok);
    CHECK(other.memory_training_command(kArea, true) == PspStatus::NotSupported);
  }
  // Before init.
  AmdFwPsp cold(gpu, time);
  CHECK(cold.memory_training_command(kArea, true) == PspStatus::NoRing);
}

void test_long_training() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(13, 0, 0), false) == PspStatus::Ok);
  Vram vram;
  for (uint64_t i = 0; i < kTrainingBistBytes; i += 4096) vram.bytes[i] = static_cast<uint8_t>(i >> 12);
  Psp model(gpu, psp, vram);
  const int live = gpu.live_buffers();
  std::vector<uint8_t> cache(kGddr6TrainingDataBytes, 0);
  AmdFwMemoryTraining training(psp, gpu, vram);
  const uint32_t ops = memory_training_operations(kTrainLong, TrainingCacheState{});
  CHECK(training.run(kArea, ops, ByteView(cache.data(), cache.size())) == PspStatus::Ok);
  CHECK(model.commands.size() == 1 && model.commands[0] == 0x100000u && model.areas[0] == kArea);
  // The BIST range is back as it was; the 32 MiB GTT buffer is given back; SAVE copied the training data into the cache.
  bool intact = true;
  for (uint64_t i = 0; i < kTrainingBistBytes; i += 4096) intact &= vram.bytes[i] == static_cast<uint8_t>(i >> 12);
  CHECK(intact);
  CHECK(gpu.live_buffers() == live);
  CHECK(gpu.allocations.back().bytes == kTrainingBistBytes && gpu.allocations.back().placement == Placement::Gtt);
  CHECK(cache[0] == static_cast<uint8_t>(0x40 + 0x100000u) && cache[0xFFF] == static_cast<uint8_t>(0x40 + 0xFFF + 0x100000u));
  CHECK(gpu.hdp_invalidates > 0);

  // A failed training still restores the BIST range and frees the buffer; the cache is left alone.
  model.status = 0x22;
  std::vector<uint8_t> untouched(kGddr6TrainingDataBytes, 0x5A);
  CHECK(training.run(kArea, ops, ByteView(untouched.data(), untouched.size())) == PspStatus::CommandFailed);
  CHECK(training.failed_step() == TrainingStep::Command);
  intact = true;
  for (uint64_t i = 0; i < kTrainingBistBytes; i += 4096) intact &= vram.bytes[i] == static_cast<uint8_t>(i >> 12);
  CHECK(intact);
  CHECK(gpu.live_buffers() == live);
  CHECK(untouched[0] == 0x5A);
  model.status = 0;

  // No memory for the save buffer: nothing sent.
  const size_t sent = model.commands.size();
  gpu.fail_allocations_after = 0;
  CHECK(training.run(kArea, ops, ByteView(cache.data(), cache.size())) == PspStatus::NoMemory);
  CHECK(training.failed_step() == TrainingStep::BistSave && model.commands.size() == sent);
  // VRAM not readable: the buffer is given back, nothing sent.
  vram.fail_reads = true;
  CHECK(training.run(kArea, ops, ByteView(cache.data(), cache.size())) == PspStatus::BadArgument);
  CHECK(training.failed_step() == TrainingStep::BistSave && model.commands.size() == sent && gpu.live_buffers() == live);
  vram.fail_reads = false;
  // VRAM not writable after the training: reported as the restore step, buffer given back.
  vram.fail_writes = true;
  CHECK(training.run(kArea, ops, ByteView(cache.data(), cache.size())) == PspStatus::BadArgument);
  CHECK(training.failed_step() == TrainingStep::BistRestore && gpu.live_buffers() == live);
  vram.fail_writes = false;
}

void test_short_training() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 7), false) == PspStatus::Ok);
  Vram vram;
  Psp model(gpu, psp, vram);
  AmdFwMemoryTraining training(psp, gpu, vram);
  std::vector<uint8_t> cache(kGddr6TrainingDataBytes);
  for (size_t i = 0; i < cache.size(); ++i) cache[i] = static_cast<uint8_t>(i * 7);
  // RESTORE writes the cache to the area before the short training; no BIST save, no allocation.
  const size_t allocations = gpu.allocations.size();
  gpu.mmio.define(psp.regs()[PspReg::C2p35]).on_write([&](uint64_t value) {
    // The cache was in place when the command came.
    bool restored = true;
    for (size_t i = 0; i < cache.size(); ++i) restored &= vram.bytes[kArea + kGddr6TrainingDataOffset + i] == static_cast<uint8_t>(i * 7);
    CHECK(restored);
    model.command(static_cast<uint32_t>(value));
  });
  const uint32_t ops = memory_training_operations(kTrainShort, TrainingCacheState{true, true, true});
  CHECK(training.run(kArea, ops, ByteView(cache.data(), cache.size())) == PspStatus::Ok);
  CHECK(model.commands.size() == 1 && model.commands[0] == 0x200000u);
  CHECK(gpu.allocations.size() == allocations);
  CHECK(cache[1] == 7);   // no SAVE: the cache keeps its bytes
  // SHORT with a stale cache: RESTORE, the training, then SAVE.
  const uint32_t stale = memory_training_operations(kTrainShort, TrainingCacheState{true, true, false});
  CHECK(training.run(kArea, stale, ByteView(cache.data(), cache.size())) == PspStatus::Ok);
  CHECK(cache[0] == static_cast<uint8_t>(0x40 + 0x200000u));
}

void test_arguments() {
  Gpu gpu;
  FakeDriverTime time;
  AmdFwPsp psp(gpu, time);
  CHECK(psp.init(ip(11, 0, 7), false) == PspStatus::Ok);
  Vram vram;
  Psp model(gpu, psp, vram);
  AmdFwMemoryTraining training(psp, gpu, vram);
  std::vector<uint8_t> cache(kGddr6TrainingDataBytes);
  std::vector<uint8_t> small(kGddr6TrainingDataBytes - 1);
  const ByteView c(cache.data(), cache.size());
  // Nothing to do.
  CHECK(training.run(kArea, 0, c) == PspStatus::Ok && model.commands.empty());
  // Unaligned, past the end of VRAM, an area whose training data would leave VRAM, a cache too small, wrapping offsets.
  CHECK(training.run(kArea + 0x800, kTrainShort, c) == PspStatus::BadArgument);
  CHECK(training.run(kVramBytes, kTrainShort, c) == PspStatus::BadArgument);
  CHECK(training.run(kVramBytes + (1ull << 20), kTrainShort, c) == PspStatus::BadArgument);
  CHECK(training.run(0xFFFFFFFFFFF00000ull, kTrainShort, c) == PspStatus::BadArgument);
  CHECK(training.run(kArea, kTrainShort | kTrainRestore, ByteView(small.data(), small.size())) == PspStatus::BadArgument);
  CHECK(training.run(kArea, kTrainSave, ByteView()) == PspStatus::BadArgument);
  CHECK(training.failed_step() == TrainingStep::Arguments);
  // SHORT alone needs no cache.
  CHECK(training.run(kArea, kTrainShort, ByteView()) == PspStatus::Ok);
  // A long training on a VRAM smaller than the BIST range.
  gpu.vram = 16ull << 20;
  CHECK(training.run(8ull << 20, kTrainLong, ByteView()) == PspStatus::BadArgument);
  CHECK(model.commands.size() == 1);
}

}  // namespace

int main() {
  test_operation_rules();
  test_command();
  test_long_training();
  test_short_training();
  test_arguments();
  if (g_failed) {
    printf("AmdFwMemTrainingTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdFwMemTrainingTest: all passed\n");
  return 0;
}
