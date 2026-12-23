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

// The crash-dumper helpers and the debug-bus reads of the A7xx unit (docs/Hardware/Qualcomm/AdrenoA7xx.md sections 6.4 and 6.5) against the
// register model, the AdrenoGmu unit's crash-dumper model (which executes the script against the registers) and a cx_dbgc window model:
// the script entries word by word, the aperture and SP_DBG_CNTL written around each read, data read back, every field limit, a full script
// and data area leaving the script usable, the selector layouts of the A7xx and the A702, and the read order of the trace buffers.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAdrenoA7xxCp.hpp"
#include "FakeAdrenoGmuCrashDumper.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDebug.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::FakeAdrenoA7xx;
using Dumper = adreno_gmu::AdrenoGmuCrashDumper;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kA740 = 0x43050a01, kA702 = 0x07000200;
uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }

uint64_t entry_word(FakeAdrenoA7xx& f, const Dumper& d, uint32_t entry, uint32_t word) {
  return f.qword(d.gpu_address() + uint64_t{entry} * 16 + uint64_t{word} * 8);
}
uint64_t write_entry(uint32_t reg) { return uint64_t{reg} << 44 | uint64_t{1} << 21 | 1; }

void test_aperture_values() {
  uint32_t value = 0;
  CHECK(crash_dump_aperture(Pipe::Bv, 5, 1, &value) && value == (2u << 12 | 5u << 8 | 1u << 4));
  CHECK(crash_dump_aperture(Pipe::None, 0, 0, &value) && value == 0);
  CHECK(!crash_dump_aperture(Pipe::Br, 8, 0, &value) && !crash_dump_aperture(Pipe::Br, 0, 4, &value));
  SpReadSelect s;
  s.sptp = 3;
  s.usptp = 2;
  s.state_type = 0x41;
  s.pipe = 1;
  s.location = 4;
  s.slice = 7;
  s.context = 1;
  CHECK(sp_read_select(s, &value) && value == (3u | 2u << 4 | 0x41u << 8 | 1u << 16 | 4u << 18 | 7u << 21 | 1u << 26));
  const SpReadSelect bad[] = {{16, 0, 0, 0, 0, 0, 0}, {0, 16, 0, 0, 0, 0, 0}, {0, 0, 256, 0, 0, 0, 0}, {0, 0, 0, 4, 0, 0, 0},
                              {0, 0, 0, 0, 8, 0, 0},  {0, 0, 0, 0, 0, 32, 0}, {0, 0, 0, 0, 0, 0, 32}};
  for (const SpReadSelect& b : bad) CHECK(!sp_read_select(b, &value));
}

void test_script_and_run() {
  FakeAdrenoA7xx f(kA740);
  drivertest::FakeAdrenoGmuCrashDumper cp(f.gpu, f.memory, false);
  Dumper dumper;
  CHECK(dumper.allocate(f.memory) == Dumper::Status::Ok);
  // Registers behind the aperture: the CP reads them while the aperture names BV cluster 2 context 1.
  for (uint32_t i = 0; i < 4; ++i) f.gpu.poke(W(0x9600 + i), 0xb0000000u + i);
  for (uint32_t i = 0; i < 2; ++i) f.gpu.poke(W(reg::gpu::kSpAhbReadAperture + 0x10 + i), 0x5a000000u + i);
  dumper.begin_script();
  uint32_t banked = 0, sp = 0;
  CHECK(add_banked_read(dumper, Pipe::Bv, 2, 1, 0x9600, 4, &banked) == Dumper::Status::Ok);
  SpReadSelect select;
  select.state_type = 0x2;
  select.usptp = 1;
  CHECK(add_sp_read(dumper, select, 0x10, 2, &sp) == Dumper::Status::Ok);
  CHECK(dumper.end_script() == Dumper::Status::Ok && dumper.entries() == 8);
  // The script word by word.
  CHECK(entry_word(f, dumper, 0, 0) == (2u << 12 | 2u << 8 | 1u << 4) && entry_word(f, dumper, 0, 1) == write_entry(reg::gpu::kCpApertureCntlCd));
  CHECK(entry_word(f, dumper, 1, 1) == (uint64_t{0x9600} << 44 | 4));
  CHECK(entry_word(f, dumper, 2, 0) == 0 && entry_word(f, dumper, 2, 1) == write_entry(reg::gpu::kCpApertureCntlCd));
  CHECK(entry_word(f, dumper, 3, 0) == (2u << 8 | 1u << 4) && entry_word(f, dumper, 3, 1) == write_entry(reg::gpu::kSpReadSel));
  CHECK(entry_word(f, dumper, 4, 0) == 3 && entry_word(f, dumper, 4, 1) == write_entry(reg::gpu::kSpDbgCntl));
  CHECK(entry_word(f, dumper, 5, 1) == (uint64_t{reg::gpu::kSpAhbReadAperture + 0x10} << 44 | 2));
  CHECK(entry_word(f, dumper, 6, 0) == 0 && entry_word(f, dumper, 6, 1) == write_entry(reg::gpu::kSpDbgCntl));
  CHECK(entry_word(f, dumper, 7, 0) == 0 && entry_word(f, dumper, 7, 1) == 0);
  // Run it (GX on, initialized).
  Dumper::RunInput run;
  run.gpu_initialized = true;
  CHECK(dumper.run(f.map, *f.identity.gmu, f.identity.gmu->power, f.time, run) == Dumper::Status::Ok && cp.runs == 1);
  uint32_t values[4] = {};
  CHECK(dumper.data(banked, ArrayView<uint32_t>(values, 4)) && values[0] == 0xb0000000u && values[3] == 0xb0000003u);
  CHECK(dumper.data(sp, ArrayView<uint32_t>(values, 2)) && values[0] == 0x5a000000u && values[1] == 0x5a000001u);
  // The CP executed the five writes and two reads; the aperture and SP_DBG_CNTL end at 0, SP_READ_SEL keeps the selection.
  if (cp.writes_done != 5 || cp.reads_done != 2) printf("writes %u reads %u\n", cp.writes_done, cp.reads_done);
  CHECK(cp.writes_done == 5 && cp.reads_done == 2 && !cp.bad_script);
  CHECK(f.gpu.peek(W(reg::gpu::kCpApertureCntlCd)) == 0 && f.gpu.peek(W(reg::gpu::kSpDbgCntl)) == 0);
  CHECK(f.gpu.peek(W(reg::gpu::kSpReadSel)) == (2u << 8 | 1u << 4));
  dumper.release(f.memory);
}

void test_limits() {
  FakeAdrenoA7xx f(kA740);
  Dumper dumper;
  uint32_t offset = 0;
  // Not allocated.
  CHECK(add_banked_read(dumper, Pipe::Br, 0, 0, 0x100, 1, &offset) == Dumper::Status::NotAllocated);
  CHECK(dumper.allocate(f.memory) == Dumper::Status::Ok);
  dumper.begin_script();
  // Bad fields and counts add nothing.
  CHECK(add_banked_read(dumper, Pipe::Br, 8, 0, 0x100, 1, &offset) == Dumper::Status::BadRegister);
  CHECK(add_banked_read(dumper, Pipe::Br, 0, 0, 0x100, 0, &offset) == Dumper::Status::BadCount);
  CHECK(add_banked_read(dumper, Pipe::Br, 0, 0, Dumper::kMaxRegister, 2, &offset) == Dumper::Status::BadRegister);
  CHECK(add_banked_read(dumper, Pipe::Br, 0, 0, Dumper::kMaxRegister + 1, 1, &offset) == Dumper::Status::BadRegister);
  SpReadSelect select;
  CHECK(add_sp_read(dumper, select, kSpReadApertureDwords - 1, 2, &offset) == Dumper::Status::BadCount);
  CHECK(add_sp_read(dumper, select, kSpReadApertureDwords, 1, &offset) == Dumper::Status::BadCount);
  CHECK(add_sp_read(dumper, select, 0, 0, &offset) == Dumper::Status::BadCount);
  select.slice = 32;
  CHECK(add_sp_read(dumper, select, 0, 1, &offset) == Dumper::Status::BadRegister);
  CHECK(dumper.entries() == 0 && dumper.data_used() == 0);
  // Fill the script: helpers never leave a half-written group.
  Dumper::Status status = Dumper::Status::Ok;
  uint32_t groups = 0;
  while ((status = add_banked_read(dumper, Pipe::Br, 1, 0, 0x100, 1, &offset)) == Dumper::Status::Ok) ++groups;
  CHECK(status == Dumper::Status::ScriptFull && dumper.entries() == groups * 3 && dumper.entries() <= Dumper::kMaxEntries - 1);
  CHECK(dumper.end_script() == Dumper::Status::Ok);
  // The data area: a read larger than what is left is DataFull and adds nothing.
  dumper.begin_script();
  CHECK(add_banked_read(dumper, Pipe::Br, 0, 0, 0x100, Dumper::kDataBytes / 4, &offset) == Dumper::Status::Ok);
  CHECK(add_banked_read(dumper, Pipe::Br, 0, 0, 0x100, 1, &offset) == Dumper::Status::DataFull && dumper.entries() == 3);
  CHECK(add_sp_read(dumper, SpReadSelect{}, 0, 1, &offset) == Dumper::Status::DataFull && dumper.entries() == 3);
  CHECK(dumper.end_script() == Dumper::Status::Ok);
  // After end_script() the helpers refuse.
  dumper.begin_script();
  CHECK(dumper.end_script() == Dumper::Status::Ok);
  const uint32_t ended = dumper.entries();
  CHECK(add_banked_read(dumper, Pipe::Br, 0, 0, 0x100, 1, &offset) == Dumper::Status::NotEnded && dumper.entries() == ended);
  dumper.release(f.memory);
}

void test_debugbus() {
  {
    FakeAdrenoA7xx f(kA740);
    uint32_t selector = 0;
    CHECK(debugbus_selector(f.chip(), 0x1ff, 0x12, &selector) && selector == (0x1ffu << 16 | 0x12));
    CHECK(!debugbus_selector(f.chip(), 0x200, 0, &selector));
    std::vector<uint32_t> order;
    f.gpu.poke(W(reg::gpu::kDbgcCfgDbgbusTraceBuf2), 0x22222222);
    f.gpu.poke(W(reg::gpu::kDbgcCfgDbgbusTraceBuf1), 0x11111111);
    f.gpu.define(W(reg::gpu::kDbgcCfgDbgbusTraceBuf2)).on_read([&order](uint64_t v) -> uint64_t { order.push_back(2); return v; });
    f.gpu.define(W(reg::gpu::kDbgcCfgDbgbusTraceBuf1)).on_read([&order](uint64_t v) -> uint64_t { order.push_back(1); return v; });
    const uint64_t before = f.time.now_us();
    DebugbusSample sample;
    CHECK(read_gx_debugbus(f.map, f.chip(), f.time, 0x45, 3, &sample) && sample.trace_buf2 == 0x22222222 && sample.trace_buf1 == 0x11111111);
    CHECK(order == std::vector<uint32_t>({2, 1}) && f.time.now_us() - before >= kDebugbusSettleUs);
    for (uint32_t r = reg::gpu::kDbgcCfgDbgbusSelA; r <= reg::gpu::kDbgcCfgDbgbusSelD; ++r)
      CHECK(f.gpu.writes_to(W(r)) == std::vector<uint64_t>({0x45u << 16 | 3}));
    CHECK(!read_gx_debugbus(f.map, f.chip(), f.time, 0x400, 0, &sample));
    // The CX bus in its own window.
    drivertest::RegisterModel cx("cx_dbgc", 0x800);
    cx.poke(W(reg::cx_dbgc::kCfgDbgbusTraceBuf2), 0xcccc0002);
    cx.poke(W(reg::cx_dbgc::kCfgDbgbusTraceBuf1), 0xcccc0001);
    CHECK(read_cx_debugbus(cx, f.chip(), f.time, 0x10, 0x7, &sample) && sample.trace_buf2 == 0xcccc0002 && sample.trace_buf1 == 0xcccc0001);
    CHECK(cx.writes_to(W(reg::cx_dbgc::kCfgDbgbusSelD)) == std::vector<uint64_t>({0x10u << 16 | 7}));
    drivertest::RegisterModel tiny("cx_dbgc", 0x40);
    CHECK(!read_cx_debugbus(tiny, f.chip(), f.time, 0x10, 0, &sample) && tiny.writes_to(0).empty());
  }
  {
    // The A702 keeps the A6xx selector: PING_BLK_SEL[15:8].
    FakeAdrenoA7xx f(kA702);
    uint32_t selector = 0;
    CHECK(debugbus_selector(f.chip(), 0xff, 0x01, &selector) && selector == (0xffu << 8 | 1));
    CHECK(!debugbus_selector(f.chip(), 0x100, 0, &selector));
  }
}

}  // namespace

int main() {
  test_aperture_values();
  test_script_and_run();
  test_limits();
  test_debugbus();
  if (g_failed) {
    printf("AdrenoA7xxDebugTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxDebugTest: all passed\n");
  return 0;
}
