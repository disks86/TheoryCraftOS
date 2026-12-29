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

// The Pascal replayable fault buffer of the Maxwell/Pascal unit against section 5.7 (and the client lists of 14.3) of
// docs/Hardware/Nvidia/MaxwellPascal.md: sizing from 0x002a78, the enable and disable order with PMC bit 9, the Pascal entry layout,
// the consumer loop (wrap, valid bits cleared, GET written once, an entry not written yet), the names, and every failure path; plus
// truncation and bit-flip runs of the entry decoder.
#include <string.h>
#include <random>
#include <vector>
#include "FakeNvMaxwellCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellFaultBuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellRegisters.hpp"

using namespace hardware::nv_maxwell;
using nvmaxtest::chip;

namespace {

constexpr uint32_t kPascalIntrEnSet = 0x000160, kPascalIntrEnClear = 0x000180;

void put32(std::vector<uint8_t>& memory, uint64_t at, uint32_t value) {
  for (uint32_t i = 0; i < 4; ++i) memory.at(at + i) = static_cast<uint8_t>(value >> (8 * i));
}
uint32_t get32(const std::vector<uint8_t>& memory, uint64_t at) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) v |= uint32_t{memory.at(at + i)} << (8 * i);
  return v;
}

// One entry as the GPU writes it (5.7).
void write_entry(std::vector<uint8_t>& memory, uint32_t index, uint64_t instance, uint8_t aperture, uint64_t va, uint64_t timestamp,
                 uint32_t type, uint32_t client, uint32_t access, bool hub, uint32_t gpc, bool valid = true) {
  const uint64_t at = uint64_t{index} * kFaultEntryBytes;
  put32(memory, at + 0, static_cast<uint32_t>(instance & 0xfffff000u) | (uint32_t{aperture} << 8));
  put32(memory, at + 4, static_cast<uint32_t>(instance >> 32));
  put32(memory, at + 8, static_cast<uint32_t>(va));
  put32(memory, at + 12, static_cast<uint32_t>(va >> 32));
  put32(memory, at + 16, static_cast<uint32_t>(timestamp));
  put32(memory, at + 20, static_cast<uint32_t>(timestamp >> 32));
  put32(memory, at + 24, 0);
  put32(memory, at + 28, type | (client << 8) | (access << 16) | (uint32_t{hub} << 20) | (gpc << 24) | (valid ? kFaultEntryValid : 0));
}

struct Sink final : INvMaxwellFaultSink {
  void fault(const NvMaxwellReplayableFault& f) override { seen.push_back(f); }
  std::vector<NvMaxwellReplayableFault> seen;
};

void test_decode_and_names() {
  std::vector<uint8_t> memory(kFaultEntryBytes, 0);
  write_entry(memory, 0, 0x123456789000ull, 2, 0x1fedcba987654ull, 0x0123456789abcdefull, 0x2, 0x0d, 1, false, 5);
  NvMaxwellReplayableFault f;
  CHECK(nvmaxwell_decode_fault_entry(ConstByteView(memory.data(), memory.size()), &f) == NvMaxwellStatus::Ok);
  CHECK_EQ(f.instance, 0x123456789000ull);
  CHECK_EQ(f.instance_aperture, 2u);
  CHECK_EQ(f.address, 0x1fedcba987654ull);
  CHECK_EQ(f.timestamp, 0x0123456789abcdefull);
  CHECK_EQ(f.type, 2u);
  CHECK_EQ(f.client, 0x0du);
  CHECK_EQ(f.access, 1u);
  CHECK(!f.hub);
  CHECK_EQ(f.gpc, 5u);
  CHECK(f.valid);
  CHECK(strcmp(nvmaxwell_fault_type_name(f.type), "PTE") == 0);
  CHECK(strcmp(nvmaxwell_fault_access_name(f.access), "WRITE") == 0);
  CHECK(strcmp(nvmaxwell_fault_client_name(f), "GCC") == 0);
  f.hub = true;
  f.client = 0x05;
  CHECK(strcmp(nvmaxwell_fault_client_name(f), "FECS") == 0);
  // The ends of every list, and the values the document leaves undefined.
  CHECK(nvmaxwell_fault_type_name(7) == nullptr);
  CHECK(strcmp(nvmaxwell_fault_type_name(0xf), "ATOMIC_VIOLATION") == 0);
  CHECK(nvmaxwell_fault_type_name(0x10) == nullptr);
  CHECK(nvmaxwell_fault_access_name(4) == nullptr);
  CHECK(strcmp(nvmaxwell_hub_client_name(0x1f), "AFALCON") == 0);
  CHECK(nvmaxwell_hub_client_name(0x20) == nullptr);
  CHECK(strcmp(nvmaxwell_gpc_client_name(0x24), "GPC_RGG_UTLB") == 0);
  CHECK(nvmaxwell_gpc_client_name(0x25) == nullptr);
  // Short views and a null output.
  CHECK(nvmaxwell_decode_fault_entry(ConstByteView(memory.data(), 31), &f) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_decode_fault_entry(ConstByteView(), &f) == NvMaxwellStatus::BadArgument);
  CHECK(nvmaxwell_decode_fault_entry(ConstByteView(memory.data(), memory.size()), nullptr) == NvMaxwellStatus::BadArgument);
  // Every single-bit flip decodes to a value whose fields stay inside their widths.
  for (uint32_t bit = 0; bit < kFaultEntryBytes * 8; ++bit) {
    std::vector<uint8_t> flipped = memory;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    NvMaxwellReplayableFault g;
    CHECK(nvmaxwell_decode_fault_entry(ConstByteView(flipped.data(), flipped.size()), &g) == NvMaxwellStatus::Ok);
    CHECK(g.type < 32 && g.client < 128 && g.access < 8 && g.gpc < 32 && g.instance_aperture < 4);
    (void)nvmaxwell_fault_type_name(g.type);
    (void)nvmaxwell_fault_client_name(g);
  }
}

void test_size() {
  nvmaxtest::Bar0 bar0;
  uint32_t entries = 0;
  uint64_t bytes = 0;
  bar0.poke(kFaultBufferEntries, 0x100);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x130), bar0, &entries, &bytes) == NvMaxwellStatus::Ok);
  CHECK_EQ(entries, 0x100u);
  CHECK_EQ(bytes, 0x2000u);
  bar0.poke(kFaultBufferEntries, 0x81);   // 0x1020 bytes: rounded to 8 KiB
  CHECK(nvmaxwell_fault_buffer_size(chip(0x13b), bar0, &entries, &bytes) == NvMaxwellStatus::Ok);
  CHECK_EQ(bytes, 0x2000u);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x124), bar0, &entries, &bytes) == NvMaxwellStatus::Unsupported);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x12b), bar0, &entries, &bytes) == NvMaxwellStatus::Unsupported);
  bar0.poke(kFaultBufferEntries, 0);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x134), bar0, &entries, &bytes) == NvMaxwellStatus::BadArgument);
  bar0.poke(kFaultBufferEntries, kFaultBufferMaxEntries + 1);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x134), bar0, &entries, &bytes) == NvMaxwellStatus::BadArgument);
  bar0.poke(kFaultBufferEntries, 0xbadf1200);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x134), bar0, &entries, &bytes) == NvMaxwellStatus::PrivError);
  bar0.set_dead(true);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x134), bar0, &entries, &bytes) == NvMaxwellStatus::DeviceLost);
  CHECK(nvmaxwell_fault_buffer_size(chip(0x134), bar0, nullptr, &bytes) == NvMaxwellStatus::BadArgument);
  CHECK(bar0.writes().empty());
}

void test_enable_disable() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellInterrupts irq(chip(0x134), bar0);
  std::vector<uint8_t> memory(0x2000, 0);
  NvMaxwellReplayableFaultBuffer buffer;
  bar0.poke(kFaultBufferPut, 7);
  CHECK(buffer.enable(chip(0x134), bar0, irq, ByteView(memory.data(), memory.size()), 0x1234567000ull, 0x100) == NvMaxwellStatus::Ok);
  CHECK(buffer.enabled());
  CHECK_EQ(buffer.entries(), 0x100u);
  // GET at PUT, the high half, the low half with the enable bit, then the interrupt.
  CHECK(bar0.wrote_exactly({{kFaultBufferGet, 7}, {kFaultBufferHi, 0x12}, {kFaultBufferLo, 0x34567001}, {kPascalIntrEnSet, reg::kIntrReplayableFault}}));
  CHECK_EQ(irq.allowed(0), reg::kIntrReplayableFault);
  bar0.clear_log();
  CHECK(buffer.disable(bar0, irq) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{kPascalIntrEnClear, reg::kIntrReplayableFault}, {kFaultBufferLo, 0x34567000}}));
  CHECK(!buffer.enabled());
  CHECK_EQ(irq.allowed(0), 0u);
  CHECK(buffer.disable(bar0, irq) == NvMaxwellStatus::BadArgument);

  // A PRI error on the read of 0x002a70 during the disable: the interrupt is blocked, the bit stays as it is in hardware and the buffer
  // still reports itself enabled, so a later disable clears it.
  bar0.poke(kFaultBufferPut, 7);
  CHECK(buffer.enable(chip(0x134), bar0, irq, ByteView(memory.data(), memory.size()), 0x1234567000ull, 0x100) == NvMaxwellStatus::Ok);
  bar0.poke(kFaultBufferLo, 0xbadf1300);
  bar0.clear_log();
  CHECK(buffer.disable(bar0, irq) == NvMaxwellStatus::PrivError);
  CHECK(bar0.wrote_exactly({{kPascalIntrEnClear, reg::kIntrReplayableFault}}));
  CHECK(buffer.enabled());
  CHECK_EQ(irq.allowed(0), 0u);
  bar0.poke(kFaultBufferLo, 0x34567001);
  bar0.clear_log();
  CHECK(buffer.disable(bar0, irq) == NvMaxwellStatus::Ok);
  CHECK(bar0.wrote_exactly({{kPascalIntrEnClear, reg::kIntrReplayableFault}, {kFaultBufferLo, 0x34567000}}));
  CHECK(!buffer.enabled());

  // Refusals, before any write.
  bar0.clear_log();
  CHECK(buffer.enable(chip(0x124), bar0, irq, ByteView(memory.data(), memory.size()), 0x1000, 0x100) == NvMaxwellStatus::Unsupported);
  CHECK(buffer.enable(chip(0x134), bar0, irq, ByteView(memory.data(), memory.size()), 0x1800, 0x100) == NvMaxwellStatus::BadArgument);
  CHECK(buffer.enable(chip(0x134), bar0, irq, ByteView(memory.data(), memory.size()), 0x1000, 0) == NvMaxwellStatus::BadArgument);
  CHECK(buffer.enable(chip(0x134), bar0, irq, ByteView(memory.data(), memory.size()), 0x1000, 0x101) == NvMaxwellStatus::BadArgument);
  CHECK(bar0.writes().empty());
  bar0.poke(kFaultBufferPut, 0xbadf0100);
  CHECK(buffer.enable(chip(0x134), bar0, irq, ByteView(memory.data(), memory.size()), 0x1000, 0x100) == NvMaxwellStatus::PrivError);
  CHECK(bar0.writes().empty());
  CHECK(!buffer.enabled());
  // A PUT past the buffer starts GET at 0.
  bar0.poke(kFaultBufferPut, 0x500);
  CHECK(buffer.enable(chip(0x13b), bar0, irq, ByteView(memory.data(), memory.size()), 0x80000000ull, 0x100) == NvMaxwellStatus::Ok);
  CHECK_EQ(bar0.peek(kFaultBufferGet), 0u);
  CHECK_EQ(bar0.peek(kFaultBufferHi), 0u);
  CHECK_EQ(bar0.peek(kFaultBufferLo), 0x80000001u);
}

void test_process() {
  nvmaxtest::Bar0 bar0;
  NvMaxwellInterrupts irq(chip(0x130), bar0);
  constexpr uint32_t kEntries = 8;
  std::vector<uint8_t> memory(kEntries * kFaultEntryBytes, 0);
  NvMaxwellReplayableFaultBuffer buffer;
  bar0.poke(kFaultBufferPut, 6);
  CHECK(buffer.enable(chip(0x130), bar0, irq, ByteView(memory.data(), memory.size()), 0x10000, kEntries) == NvMaxwellStatus::Ok);
  // Three faults, wrapping at the end: 6, 7, 0.
  write_entry(memory, 6, 0x1000, 0, 0x100000, 1, 0x2, 0x01, 0, false, 0);
  write_entry(memory, 7, 0x2000, 0, 0x200000, 2, 0x6, 0x05, 1, true, 0);
  write_entry(memory, 0, 0x3000, 0, 0x300000, 3, 0x0, 0x0d, 0, false, 2);
  bar0.poke(kFaultBufferPut, 1);
  bar0.clear_log();
  Sink sink;
  NvMaxwellFaultBufferReport report;
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::Ok);
  CHECK_EQ(report.processed, 3u);
  CHECK(!report.waiting && !report.bad_put && !report.bad_get);
  CHECK_EQ(sink.seen.size(), 3u);
  CHECK_EQ(sink.seen.at(0).address, 0x100000u);
  CHECK_EQ(sink.seen.at(1).address, 0x200000u);
  CHECK(sink.seen.at(1).hub);
  CHECK_EQ(sink.seen.at(2).gpc, 2u);
  CHECK(bar0.wrote_exactly({{kFaultBufferGet, 1}}));   // GET written once
  for (uint32_t i : {6u, 7u, 0u}) CHECK_EQ(get32(memory, i * kFaultEntryBytes + 28) & kFaultEntryValid, 0u);
  // Nothing new: no write.
  bar0.clear_log();
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::Ok);
  CHECK_EQ(report.processed, 0u);
  CHECK(bar0.writes().empty());
  // PUT moved past an entry the GPU has not finished: stop there, take it next time.
  write_entry(memory, 1, 0x4000, 0, 0x400000, 4, 0x2, 0x01, 0, false, 0);
  write_entry(memory, 2, 0x5000, 0, 0x500000, 5, 0x2, 0x01, 0, false, 0, false);
  bar0.poke(kFaultBufferPut, 3);
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::Ok);
  CHECK_EQ(report.processed, 1u);
  CHECK(report.waiting);
  CHECK_EQ(bar0.peek(kFaultBufferGet), 2u);
  write_entry(memory, 2, 0x5000, 0, 0x500000, 5, 0x2, 0x01, 0, false, 0);
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::Ok);
  CHECK_EQ(report.processed, 1u);
  CHECK_EQ(bar0.peek(kFaultBufferGet), 3u);
  CHECK_EQ(sink.seen.size(), 5u);
  // Bad indices from the hardware.
  bar0.poke(kFaultBufferPut, kEntries);
  bar0.clear_log();
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::Ok);
  CHECK(report.bad_put);
  CHECK(bar0.writes().empty());
  bar0.poke(kFaultBufferPut, 4);
  bar0.poke(kFaultBufferGet, 99);
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::Ok);
  CHECK(report.bad_get);
  CHECK_EQ(bar0.peek(kFaultBufferGet), 4u);
  CHECK_EQ(sink.seen.size(), 5u);
  // Dead and PRI-error reads, a null report, a buffer not enabled.
  bar0.poke(kFaultBufferPut, 0xbadf0100);
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::PrivError);
  bar0.set_dead(true);
  CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::DeviceLost);
  bar0.set_dead(false);
  CHECK(buffer.process(bar0, sink, nullptr) == NvMaxwellStatus::BadArgument);
  NvMaxwellReplayableFaultBuffer idle;
  CHECK(idle.process(bar0, sink, &report) == NvMaxwellStatus::BadArgument);
}

void test_process_random() {
  // Random contents and indices: never outside the buffer, never more entries than the ring holds, GET always inside afterwards.
  std::mt19937 rng(1234);
  for (int round = 0; round < 500; ++round) {
    nvmaxtest::Bar0 bar0;
    NvMaxwellInterrupts irq(chip(0x134), bar0);
    const uint32_t entries = 1 + rng() % 16;
    std::vector<uint8_t> memory(entries * kFaultEntryBytes);
    for (uint8_t& b : memory) b = static_cast<uint8_t>(rng());
    NvMaxwellReplayableFaultBuffer buffer;
    bar0.poke(kFaultBufferPut, rng() % (entries + 2));
    CHECK(buffer.enable(chip(0x134), bar0, irq, ByteView(memory.data(), memory.size()), 0x1000, entries) == NvMaxwellStatus::Ok);
    bar0.poke(kFaultBufferGet, rng() % (entries + 2));
    bar0.poke(kFaultBufferPut, rng() % (entries + 2));
    Sink sink;
    NvMaxwellFaultBufferReport report;
    CHECK(buffer.process(bar0, sink, &report) == NvMaxwellStatus::Ok);
    CHECK(report.processed < entries);
    CHECK_EQ(sink.seen.size(), report.processed);
    CHECK(report.bad_put || bar0.peek(kFaultBufferGet) < entries);
    CHECK(bar0.violations().empty());
  }
}

}  // namespace

int main() {
  test_decode_and_names();
  test_size();
  test_enable_disable();
  test_process();
  test_process_random();
  return nvmaxtest::report("NvMaxwellFaultBufferTest");
}
