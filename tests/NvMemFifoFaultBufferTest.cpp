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

// Fault buffers against docs/Hardware/Nvidia/MemoryAndFifo.md 14.5 and the section 5 register table: register placement on GV100 and
// TU102, sizing through SET_DEFAULT, the enable order and disable as exact write sequences, the TU102 vectors, the processing loop
// (wrap, invalid entries, overflow and GETPTR_CORRUPTED clears, a bad PUT, a dead GPU), the GP100 buffer, and the replay and cancel
// invalidates.
#include <string.h>
#include <vector>
#include "FakeNvMemFifoCheck.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFaultBuffer.hpp"

using namespace hardware::nv_memfifo;
using drivertest::RegisterModel;

namespace {

struct Sink final : INvMemFifoFaultSink {
  std::vector<NvMemFifoMmuFault> faults;
  std::vector<uint32_t> buffers;
  void fault(uint32_t buffer, const NvMemFifoMmuFault& f) override {
    buffers.push_back(buffer);
    faults.push_back(f);
  }
};

void put_entry(std::vector<uint8_t>& mem, uint32_t index, uint32_t address_lo, bool valid) {
  const uint32_t w[8] = {0x1000, 0, address_lo, 0, 0, 0, 0x40, valid ? 0x80000102u : 0x00000102u};
  for (uint32_t i = 0; i < 8; ++i)
    for (uint32_t j = 0; j < 4; ++j) mem[32 * index + 4 * i + j] = static_cast<uint8_t>(w[i] >> (8 * j));
}

uint32_t info1(const std::vector<uint8_t>& mem, uint32_t index) {
  uint32_t v = 0;
  for (uint32_t j = 0; j < 4; ++j) v |= uint32_t{mem[32 * index + 0x1c + j]} << (8 * j);
  return v;
}

void registers() {
  const auto gv = nvmf_fault_buffer_registers(nvmftest::chip(0x140), 1);
  CHECK(gv.has_value() && gv.value().lo == 0x100e38 && gv.value().get == 0x100e40 && gv.value().size == 0x100e48);
  const auto tu = nvmf_fault_buffer_registers(nvmftest::chip(0x162), 1);
  CHECK(tu.has_value() && tu.value().lo == 0xb83020 && tu.value().hi == 0xb83024 && tu.value().put == 0xb8302c && tu.value().size == 0xb83030);
  CHECK(!nvmf_fault_buffer_registers(nvmftest::chip(0x140), 2).has_value());
  CHECK(!nvmf_fault_buffer_registers(nvmftest::chip(0x130), 0).has_value());
  CHECK(nvmf_fault_buffer_count(nvmftest::chip(0x140)) == 2 && nvmf_fault_buffer_count(nvmftest::chip(0x130)) == 1 &&
        nvmf_fault_buffer_count(nvmftest::chip(0x117)) == 0);
  CHECK(nvmf_fault_buffer_bytes(64).value() == 2048 && !nvmf_fault_buffer_bytes(0).has_value() && !nvmf_fault_buffer_bytes(0x100000).has_value());
}

void sizing_and_enable() {
  RegisterModel bar0("gv100", 0x1000000);
  bar0.define(0x100e34).on_write([&](uint64_t v) { bar0.poke(0x100e34, (v & 0xe0000000u) | ((v & 0x40000000u) ? 0x400 : (v & 0xfffff))); });
  const NvMemFifoChip gv = nvmftest::chip(0x140);
  CHECK(nvmf_fault_buffer_default_entries(gv, bar0, 0).value() == 0x400);
  bar0.poke(0x100e34, 0x80000400u);
  NvMemFifoFaultBufferPlacement p;
  p.address = 0x1'2345'6000ull;
  CHECK(nvmf_fault_buffer_enable(gv, bar0, 0, p));
  CHECK(bar0.writes_to(0x100e28) == std::vector<uint64_t>{1});
  CHECK(bar0.writes_to(0x100e24) == std::vector<uint64_t>{0x23456000});
  CHECK(bar0.wrote_in_order({{0x100e28, 1}, {0x100e24, 0x23456000}}));
  const std::vector<uint64_t> sizes = bar0.writes_to(0x100e34);
  CHECK(sizes.size() == 3 && sizes[1] == 0x40000400u && (sizes[2] & 0x80000000u) != 0);
  CHECK(nvmf_fault_buffer_disable(gv, bar0, 0) && (bar0.writes_to(0x100e34).back() & 0x80000000u) == 0);
  // Physical, system coherent, volatile, on TU102 buffer 1.
  RegisterModel tu("tu102", 0x1000000);
  p.address = 0x8000;
  p.physical = true;
  p.aperture = NvMemFifoAperture::SystemCoherent;
  p.volatile_ = true;
  CHECK(nvmf_fault_buffer_enable(nvmftest::chip(0x162), tu, 1, p));
  CHECK(tu.wrote_exactly({{0xb83030, 0x40000000u}, {0xb83024, 0}, {0xb83020, 0x800d}, {0xb83030, 0x80000000u}}));
  // Refusals.
  p.aperture = NvMemFifoAperture::Peer;
  CHECK(!nvmf_fault_buffer_enable(nvmftest::chip(0x162), tu, 1, p));
  p.aperture = NvMemFifoAperture::Vram;
  p.address = 0x8100;
  CHECK(!nvmf_fault_buffer_enable(nvmftest::chip(0x162), tu, 1, p));
  CHECK(!nvmf_fault_buffer_enable(nvmftest::chip(0x130), tu, 0, p));
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(!nvmf_fault_buffer_default_entries(gv, dead, 0).has_value());
  // TU102 vectors; none on GV100.
  tu.poke(0x100ee0, 0xabcd0081u);
  tu.poke(0x100ee4, 0x00850000u);
  tu.poke(0x100ee8, 0x00860000u);
  const auto v = nvmf_tu102_fault_vectors(nvmftest::chip(0x162), tu);
  CHECK(v.has_value() && v.value().info == 0x81 && v.value().buffer[0] == 0x85 && v.value().buffer[1] == 0x86);
  CHECK(!nvmf_tu102_fault_vectors(gv, tu).has_value());
}

void processing() {
  std::vector<uint8_t> mem(4 * 32);
  const NvMemFifoChip gv = nvmftest::chip(0x140);
  NvMemFifoFaultBuffer buffer;
  CHECK(!buffer.initialize(gv, 0, ByteView(mem.data(), 64), 4));
  CHECK(!buffer.initialize(gv, 2, ByteView(mem.data(), mem.size()), 4));
  RegisterModel bar0("gv100", 0x1000000);
  Sink sink;
  NvMemFifoFaultBufferReport r;
  CHECK(!buffer.process(bar0, sink, &r));
  CHECK(buffer.initialize(gv, 0, ByteView(mem.data(), mem.size()), 4));
  // GET 2, PUT 1: entries 2, 3 (invalid), 0, wrapping.
  put_entry(mem, 2, 0x2000, true);
  put_entry(mem, 3, 0x3000, false);
  put_entry(mem, 0, 0x4000, true);
  bar0.poke(0x100e2c, 2);
  bar0.poke(0x100e30, 1);
  CHECK(buffer.process(bar0, sink, &r));
  CHECK(r.processed == 2 && r.skipped == 1 && !r.overflow && !r.corrupted && !r.bad_put);
  CHECK(sink.faults.size() == 2 && sink.faults[0].address == 0x2000 && sink.faults[1].address == 0x4000 && sink.buffers[0] == 0);
  CHECK(bar0.wrote_exactly({{0x100e2c, 3}, {0x100e2c, 0}, {0x100e2c, 1}}));
  CHECK((info1(mem, 2) & 0x80000000u) == 0 && (info1(mem, 0) & 0x80000000u) == 0);
  // Overflow (in GET) is cleared after consuming.
  RegisterModel ov("overflow", 0x1000000);
  put_entry(mem, 1, 0x5000, true);
  ov.poke(0x100e2c, 0x80000001u);
  ov.poke(0x100e30, 2);
  Sink s2;
  CHECK(buffer.process(ov, s2, &r) && r.overflow && r.processed == 1);
  CHECK(ov.wrote_exactly({{0x100e2c, 2}, {0x100e2c, 0x80000002u}}));
  // GETPTR_CORRUPTED: nothing handed over, GET restarted at PUT with the bit cleared.
  RegisterModel bad("corrupt", 0x1000000);
  put_entry(mem, 3, 0x6000, true);
  bad.poke(0x100e2c, 3);
  bad.poke(0x100e30, 0x40000000u);
  Sink s3;
  CHECK(buffer.process(bad, s3, &r) && r.corrupted && s3.faults.empty());
  CHECK(bad.wrote_exactly({{0x100e2c, 0x40000000u}}));
  // GET outside the buffer: restarted at PUT. PUT outside: nothing done.
  RegisterModel far("far", 0x1000000);
  far.poke(0x100e2c, 9);
  far.poke(0x100e30, 2);
  CHECK(buffer.process(far, s3, &r) && r.corrupted && s3.faults.empty() && far.wrote_exactly({{0x100e2c, 2}}));
  RegisterModel past("past", 0x1000000);
  past.poke(0x100e30, 4);
  CHECK(buffer.process(past, s3, &r) && r.bad_put && past.write_count() == 0);
  RegisterModel dead("dead", 0x1000000);
  dead.set_dead(true);
  CHECK(buffer.process(dead, s3, &r) && r.device_gone && dead.write_count() == 0);
  // Every value of PUT and GET either processes within bounds or is refused (no out-of-range entry read: ASan checks).
  for (uint32_t get = 0; get < 6; ++get) {
    for (uint32_t put = 0; put < 6; ++put) {
      RegisterModel m("sweep", 0x1000000);
      m.poke(0x100e2c, get);
      m.poke(0x100e30, put);
      Sink s;
      CHECK(buffer.process(m, s, &r));
      CHECK(r.processed + r.skipped <= 4);
    }
  }
}

void gp100() {
  const NvMemFifoChip gp = nvmftest::chip(0x130);
  RegisterModel bar0("gp100", 0x1000000);
  CHECK(nvmf_gp100_fault_buffer_enable(gp, bar0, 0x2'0000'3000ull, 64));
  CHECK(bar0.wrote_exactly({{0x002a74, 2}, {0x002a78, 64}, {0x002a70, 0x3001}}));
  CHECK(!nvmf_gp100_fault_buffer_enable(gp, bar0, 0x3800, 64));
  CHECK(!nvmf_gp100_fault_buffer_enable(gp, bar0, 0x3000, 0));
  CHECK(!nvmf_gp100_fault_buffer_enable(nvmftest::chip(0x140), bar0, 0x3000, 64));
  bar0.poke(0x002a70, 0x3001);
  CHECK(nvmf_gp100_fault_buffer_disable(gp, bar0) && bar0.writes_to(0x002a70).back() == 0x3000);
  std::vector<uint8_t> mem(2 * 32);
  NvMemFifoFaultBuffer buffer;
  CHECK(!buffer.initialize(gp, 0, ByteView(mem.data(), mem.size()), 2));
  CHECK(buffer.initialize(gp, 1, ByteView(mem.data(), mem.size()), 2));
  put_entry(mem, 1, 0x7000, true);
  RegisterModel m("gp100", 0x1000000);
  m.poke(0x002a7c, 1);
  m.poke(0x002a80, 0);
  Sink s;
  NvMemFifoFaultBufferReport r;
  CHECK(buffer.process(m, s, &r) && r.processed == 1 && s.buffers[0] == 1 && m.wrote_exactly({{0x002a7c, 0}}));
}

void replay() {
  const NvMemFifoChip gv = nvmftest::chip(0x140);
  CHECK(nvmf_invalidate_type(gv, nvmf_fault_replay_invalidate()).value() == 0x0b);
  NvMemFifoMmuFault f;
  f.client = 0x12;
  f.gpc = 3;
  f.hub = false;
  CHECK(nvmf_invalidate_type(gv, nvmf_fault_cancel_invalidate(f).value()).value() == (0x1bu | (3u << 15) | (0x12u << 9)));
  f.hub = true;
  f.gpc = 0;
  CHECK(nvmf_invalidate_type(gv, nvmf_fault_cancel_invalidate(f).value()).value() == (0x1bu | (1u << 20) | (0x12u << 9)));
  f.client = 0x40;
  CHECK(!nvmf_fault_cancel_invalidate(f).has_value());
  CHECK(nvmf_gp100_fecs_context(0x12345000ull, 2) == (0x12345u | (2u << 28) | 0x80000000u));
}

}  // namespace

int main() {
  registers();
  sizing_and_enable();
  processing();
  gp100();
  replay();
  return nvmftest::report("NvMemFifoFaultBufferTest");
}
