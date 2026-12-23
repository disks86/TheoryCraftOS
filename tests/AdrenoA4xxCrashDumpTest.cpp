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

// Host test of the A4xx crash dump (AdrenoA4xxCrashDump) against docs/Hardware/Qualcomm/AdrenoA4xx.md 15 and AdrenoA4xx.VendorKernel.md: the generated
// range tables, the sections and their order for every part, the indexed reads (an index write before each read), the VPC select encoding, the debug-bus
// preparation and select values, the VBIF test bus, shader memory per bank, the CP/HLSQ block reset and the HLSQ timeout value, ranges the window does
// not reach, running out of memory at every allocation, and the device capturing a dump at a hang.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxCrashDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t b(uint32_t dword) { return reg::byte(dword); }

template <typename T, uint64_t N>
uint64_t count_of(const T (&)[N]) {
  return N;
}

// A register model whose ordinary registers read back a value made from their offset, and whose index/data pairs answer from the last index.
struct DumpModel {
  explicit DumpModel(uint64_t length = 0x40000) : regs("a4xx", length) {
    for (uint32_t d = 0; d < 0x7000 && b(d) < length; ++d) regs.poke(b(d), 0xA4000000u | d);
    // CP_STATE_DEBUG and CP_ME_CNTL/CP_ME_STATUS: the data register answers index x 3 + 1 / index + 0x500.
    regs.define(b(reg::kCpStateDebugIndex)).on_write([this](uint64_t v) { state_index = static_cast<uint32_t>(v); });
    regs.define(b(reg::kCpStateDebugData)).on_read([this](uint64_t) -> uint64_t { return state_index * 3 + 1; });
    regs.define(b(reg::kCpMeCntl)).on_write([this](uint64_t v) { me_index = static_cast<uint32_t>(v); });
    regs.define(b(reg::kCpMeStatus)).on_read([this](uint64_t) -> uint64_t { return me_index + 0x500; });
    regs.define(b(reg::kVpcDebugRamSel)).on_write([this](uint64_t v) { vpc_select = static_cast<uint32_t>(v); });
    regs.define(b(reg::kVpcDebugRamRead)).on_read([this](uint64_t) -> uint64_t { return vpc_select ^ 0x5000000u; });
    // MEQ / ROQ / MERCIU: an address register and a data register that counts up.
    regs.define(b(reg::kCpMeqAddr)).on_write([this](uint64_t v) { meq = static_cast<uint32_t>(v); });
    regs.define(b(reg::kCpMeqData)).on_read([this](uint64_t) -> uint64_t { return 0x6E000000u | meq++; });
    regs.define(b(reg::kCpRoqAddr)).on_write([this](uint64_t v) { roq = static_cast<uint32_t>(v); });
    regs.define(b(reg::kCpRoqData)).on_read([this](uint64_t) -> uint64_t { return 0x70000000u | roq++; });
    regs.define(b(reg::kCpMerciuAddr)).on_write([this](uint64_t v) { merciu = static_cast<uint32_t>(v); });
    regs.define(b(reg::kCpMerciuData)).on_read([this](uint64_t) -> uint64_t { return 0x30000000u | merciu; });
    regs.define(b(reg::kCpMerciuData2)).on_read([this](uint64_t) -> uint64_t { return 0x31000000u | merciu++; });
    // The debug bus: TRACE_BUF4 answers the select of SEL_A and which half DEBBUS_IDX asked for.
    regs.define(b(reg::kRbbmCfgDebbusSelA)).on_write([this](uint64_t v) { select = static_cast<uint32_t>(v); });
    regs.define(b(reg::kRbbmCfgDebbusIdx)).on_write([this](uint64_t v) { half = v == kDebugBusIndexSecond ? 1 : v == kDebugBusIndexFirst ? 0 : 7; });
    regs.define(b(reg::kRbbmCfgDebbusTraceBuf4)).on_read([this](uint64_t) -> uint64_t { return (half << 28) | select; });
    // VBIF test bus: TEST_BUS_OUT answers (bus 2 select, bus 2 data select, bus 1 select, bus 1 data select).
    regs.define(b(reg::kVbifTestBusOut)).on_read([this](uint64_t) -> uint64_t {
      return (regs.peek(b(reg::kVbifTestBus2Ctrl0)) << 12) ^ (regs.peek(b(reg::kVbifTestBus2Ctrl1)) << 8) ^ (regs.peek(b(reg::kVbifTestBus1Ctrl0)) << 4) ^
             regs.peek(b(reg::kVbifTestBus1Ctrl1));
    });
    for (uint32_t r : {reg::kVbifTestBus1Ctrl0, reg::kVbifTestBus1Ctrl1, reg::kVbifTestBus2Ctrl0, reg::kVbifTestBus2Ctrl1}) regs.poke(b(r), 0);
    regs.poke(b(reg::kVbifClkon), 0x40);
    regs.poke(b(reg::kHlsqTimeoutThreshold), 0x05000123);
  }
  RegisterModel regs;
  uint32_t state_index = 0, me_index = 0, vpc_select = 0, meq = 0, roq = 0, merciu = 0, select = 0, half = 0;
};

uint64_t registers_in(ArrayView<const dump::DumpRange> ranges) {
  uint64_t n = 0;
  for (const dump::DumpRange& r : ranges) n += uint64_t{r.last} - r.first + 1;
  return n;
}

void test_tables() {
  // The generated tables (the generator checked order and coverage; here the totals and a few known entries).
  CHECK(count_of(dump::kRangesA4x0) == 215 && count_of(dump::kRangesA405) == 82);
  CHECK(dump::kRangesA4x0[0].first == 0x0000 && dump::kRangesA4x0[0].last == 0x0002);
  CHECK(dump::kRangesA405[count_of(dump::kRangesA405) - 1].first == 0x3410);
  CHECK(dump::kRangesA4x0[count_of(dump::kRangesA4x0) - 1].first == 0x6bee);
  CHECK(count_of(dump::kRangesSpTpl1) == 22 && dump::kRangesSpTpl1[0].first == 0x0ec0 && dump::kRangesSpTpl1[0].last == 0x0ecf);
  CHECK(count_of(dump::kRangesPpd) == 2 && dump::kRangesPpd[0].first == 0x01b2 && dump::kRangesPpd[1].last == 0x01be);
  CHECK(dump::kDebugBusBlockCount == 35 && dump::kDebugBusBlocks[2].vbif && dump::kDebugBusBlocks[34].id == 0x33 && dump::kDebugBusBlocks[34].ccu);
  uint32_t instances = 0;
  for (const dump::DebugBusBlock& block : dump::kDebugBusBlocks) instances += block.instance >= 0;
  CHECK(instances == 20);
}

void test_capture_every_part(DmaArena& arena) {
  for (const ChipInfo& chip : chip_catalog()) {
    DumpModel model;
    RegisterModel shader("shader", kShaderMemoryBytes);
    for (uint32_t i = 0; i < kShaderBankDwords; ++i) shader.poke(uint64_t{i} * 4, 0x5A000000u | i);
    CrashDump crash(arena);
    CHECK(crash.capture(model.regs, chip, &shader));
    CHECK(crash.complete() && crash.skipped_ranges() == 0 && !crash.empty());
    // Scratch.
    const ArrayView<const uint32_t> scratch = crash.section(DumpKind::Scratch, 0);
    CHECK(scratch.size() == 8 && scratch[2] == (0xA4000000u | reg::kCpScratch(2)));
    // The register ranges of the part.
    const ArrayView<const dump::DumpRange> ranges =
        chip.dump_a405_ranges ? ArrayView<const dump::DumpRange>(dump::kRangesA405, count_of(dump::kRangesA405))
                              : ArrayView<const dump::DumpRange>(dump::kRangesA4x0, count_of(dump::kRangesA4x0));
    uint64_t register_dwords = 0, register_sections = 0;
    for (const DumpSection& s : crash.sections()) {
      if (s.kind == DumpKind::Registers) {
        register_dwords += s.count;
        ++register_sections;
      }
    }
    const uint64_t extra = registers_in(ArrayView<const dump::DumpRange>(dump::kRangesSpTpl1, count_of(dump::kRangesSpTpl1))) +
                           (chip.peak_power_detection ? registers_in(ArrayView<const dump::DumpRange>(dump::kRangesPpd, 2)) : 0);
    CHECK(register_dwords == registers_in(ranges) + extra);
    CHECK(register_sections == ranges.size() + 22 + (chip.peak_power_detection ? 2 : 0));
    CHECK(crash.register_value(reg::kRbbmStatus).value_or(0) == (0xA4000000u | reg::kRbbmStatus));
    CHECK(!crash.register_value(0x0003));   // not in any range
    // VMIDMT and XPU only on the A420/A430 list.
    CHECK(static_cast<bool>(crash.register_value(0x1000)) == !chip.dump_a405_ranges);
    CHECK(static_cast<bool>(crash.register_value(0x2c00)) == !chip.dump_a405_ranges);
    CHECK(static_cast<bool>(crash.register_value(0x01b2)) == chip.peak_power_detection);
    // Indexed: CP_STATE_DEBUG from 0, CP_ME_STATUS 44 from 64, each with its own index write.
    const ArrayView<const uint32_t> state = crash.section(DumpKind::CpStateDebug, 0);
    CHECK(state.size() == chip.cp_state_debug_entries && state[5] == 16);
    CHECK(model.regs.writes_to(b(reg::kCpStateDebugIndex)).size() == chip.cp_state_debug_entries);
    const ArrayView<const uint32_t> me = crash.section(DumpKind::CpMeStatus, 64);
    CHECK(me.size() == 44 && me[0] == 0x500 + 64 && me[43] == 0x500 + 107);
    std::vector<uint64_t> me_writes = model.regs.writes_to(b(reg::kCpMeCntl));
    CHECK(me_writes.size() == 44 && me_writes.front() == 64 && me_writes.back() == 107);
    // VPC: 4 banks of 2048, select bank | address << 4.
    for (uint32_t bank = 0; bank < 4; ++bank) {
      const ArrayView<const uint32_t> vpc = crash.section(DumpKind::VpcMemory, bank);
      CHECK(vpc.size() == 2048 && vpc[0] == (bank ^ 0x5000000u) && vpc[2047] == ((bank | (2047u << 4)) ^ 0x5000000u));
    }
    CHECK(crash.section(DumpKind::CpMeq, 0).size() == 64 && crash.section(DumpKind::CpMeq, 0)[63] == 0x6E00003Fu);
    CHECK(crash.section(DumpKind::CpRoq, 0).size() == 512 && crash.section(DumpKind::CpRoq, 0)[511] == 0x700001FFu);
    const ArrayView<const uint32_t> merciu = crash.section(DumpKind::CpMerciu, 0);
    CHECK(merciu.size() == 128 && merciu[0] == 0x30000000u && merciu[1] == 0x31000000u && merciu[126] == 0x3000003Fu && merciu[127] == 0x3100003Fu);
    // Debug bus: clock gating off first, the enable, then every block the part has, 0x100 entries of two dwords.
    CHECK(model.regs.writes_to(b(reg::kRbbmClockCtl)) == std::vector<uint64_t>{0});
    CHECK(model.regs.writes_to(b(reg::kRbbmClockCtl2)) == std::vector<uint64_t>{0});
    CHECK(model.regs.writes_to(b(reg::kRbbmClockCtlSp(2))).size() == (chip.dump_sp_gating_off ? 1u : 0u));
    CHECK(model.regs.writes_to(b(reg::kRbbmClockCtl2Sp(3))).size() == (chip.dump_sp_gating_off ? 1u : 0u));
    CHECK(model.regs.wrote_in_order({{b(reg::kRbbmClockCtl2), 0}, {b(reg::kRbbmCfgDebbusCtlm), 0x0F000000}, {b(reg::kRbbmCfgDebbusSelA), 0x0100}}));
    uint32_t blocks = 0;
    for (const DumpSection& s : crash.sections()) blocks += s.kind == DumpKind::DebugBus;
    CHECK(blocks == (chip.sp_count == 1 ? 18u : 34u));
    const ArrayView<const uint32_t> cp_bus = crash.section(DumpKind::DebugBus, 0x01);
    CHECK(cp_bus.size() == 512 && cp_bus[0] == 0x0100 && cp_bus[1] == 0x10000100u && cp_bus[511] == 0x100001FFu);
    CHECK(crash.section(DumpKind::DebugBus, 0x11).empty() == (chip.sp_count == 1));   // SP_1
    CHECK(crash.section(DumpKind::DebugBus, 0x30).empty() == !chip.has_ccu);          // CCU_0
    CHECK(!crash.section(DumpKind::DebugBus, 0x20).empty());                           // RB_0 on every part
    CHECK(model.regs.writes_to(b(reg::kRbbmCfgDebbusSelD)).size() == uint64_t{blocks} * 0x100);
    // VBIF test bus: the clock forced on and given back, the output on, the selects in order.
    const ArrayView<const uint32_t> vbif = crash.section(DumpKind::VbifTestBus, 0x03);
    CHECK(vbif.size() == 77);
    CHECK(model.regs.writes_to(b(reg::kVbifClkon)) == (std::vector<uint64_t>{0x41, 0x40}));
    CHECK(model.regs.writes_to(b(reg::kVbifTestBusOutCtrl)) == std::vector<uint64_t>{1});
    CHECK(vbif[0] == (0x10000u << 12) && vbif[15] == ((0x10000u << 12) ^ (15u << 8)) && vbif[16] == (0x20000u << 12));
    CHECK(vbif[32] == (1u << 12) && vbif[51] == ((16u << 12) ^ (3u << 8)));                 // AXI side: client 0 .. client 4
    CHECK(vbif[52] == ((16u << 12) ^ (3u << 8) ^ (1u << 4)) && vbif[76] == ((16u << 12) ^ (3u << 8) ^ (16u << 4) ^ 4u));   // core side
    // Shader memory: one bank per SP/TP, selected through HLSQ_SPTP_RDSEL.
    std::vector<uint64_t> banks;
    for (uint64_t v : model.regs.writes_to(b(reg::kHlsqSptpRdsel))) banks.push_back(v);
    CHECK(banks.size() == chip.sp_count && banks.back() == chip.sp_count - 1u);
    const ArrayView<const uint32_t> sm = crash.section(DumpKind::ShaderMemory, 0);
    CHECK(sm.size() == 0x4000 && sm[0x3fff] == 0x5A003FFFu);
    // The SP/TPL1 ranges: with the others on A430; after the CP and HLSQ block resets elsewhere, with the timeout written as KGSL does.
    const std::vector<uint64_t> resets = model.regs.writes_to(b(reg::kRbbmBlockSwResetCmd));
    if (chip.dump_sp_after_reset) {
      CHECK(resets == (std::vector<uint64_t>{1u << 20, 1u << 25, 0}));
      CHECK(model.regs.read_count(b(reg::kRbbmBlockSwResetCmd)) == 3);
      CHECK(model.regs.writes_to(b(reg::kHlsqTimeoutThreshold)) == std::vector<uint64_t>{0x1F000000});
      CHECK(model.regs.wrote_in_order({{b(reg::kRbbmBlockSwResetCmd), 0}, {b(reg::kHlsqTimeoutThreshold), 0x1F000000}}));
      // (the SP section comes last)
      CHECK(crash.sections()[crash.sections().size() - 1].kind == DumpKind::Registers && crash.sections()[crash.sections().size() - 1].id == 0x27a0);
    } else {
      CHECK(resets.empty() && model.regs.writes_to(b(reg::kHlsqTimeoutThreshold)).empty());
    }
    CHECK(crash.register_value(0x2300).value_or(0) == 0xA4002300u);
    CHECK(StringView(dump_kind_name(DumpKind::VbifTestBus)) == StringView("VBIF test bus") &&
          StringView(dump_kind_name(static_cast<DumpKind>(99))) == StringView("unknown"));
  }
}

void test_window_and_shader_memory(DmaArena& arena) {
  {
    // A 64 KiB register window on an A420: the ranges past dword 0x3fff are left out, nothing is read out of bounds.
    DumpModel model(0x10000);
    CrashDump crash(arena);
    CHECK(crash.capture(model.regs, *find_chip(0x04020000), nullptr));
    CHECK(crash.complete() && crash.skipped_ranges() > 0 && model.regs.violations().empty());
    CHECK(crash.register_value(0x3000) && !crash.register_value(0x4000) && !crash.register_value(0x6bee));
    CHECK(crash.section(DumpKind::ShaderMemory, 0).empty());   // no window given
  }
  {
    // A405 fits in 64 KiB: nothing skipped. A shader window smaller than 64 KiB is not used.
    DumpModel model(0x10000);
    RegisterModel small("shader", 0x8000);
    CrashDump crash(arena);
    CHECK(crash.capture(model.regs, *find_chip(0x04000500), &small));
    CHECK(crash.complete() && crash.skipped_ranges() == 0 && crash.section(DumpKind::ShaderMemory, 0).empty());
    CHECK(model.regs.violations().empty() && small.violations().empty());
  }
  {
    // A430: the shader memory inside the register window (RegisterWindow at +0x20000), four banks.
    DumpModel model(0x40000);
    driver::RegisterWindow window(model.regs, kShaderMemoryOffset, kShaderMemoryBytes);
    CrashDump crash(arena);
    CHECK(crash.capture(model.regs, *find_chip(0x04030002), &window));
    for (uint32_t bank = 0; bank < 4; ++bank) CHECK(crash.section(DumpKind::ShaderMemory, bank).size() == 0x4000);
    // A second capture replaces the first.
    CHECK(crash.capture(model.regs, *find_chip(0x04030002), nullptr));
    CHECK(crash.section(DumpKind::ShaderMemory, 0).empty());
  }
}

void test_out_of_memory(DmaArena& arena) {
  const uint64_t heap = arena.live_heap_allocations();
  DumpModel model;
  bool succeeded = false;
  for (uint32_t n = 0; n < 400 && !succeeded; ++n) {
    CrashDump crash(arena);
    arena.fail_after(n);
    const bool ok = crash.capture(model.regs, *find_chip(0x04020000), nullptr);
    arena.clear_failures();
    CHECK(ok == crash.complete());
    if (ok) {
      succeeded = true;
      CHECK(crash.section(DumpKind::VbifTestBus, 3).size() == 77);
    } else {
      // What was read is consistent: every section lies inside the data.
      for (const DumpSection& s : crash.sections()) CHECK(uint64_t{s.offset} + s.count <= crash.data().size());
    }
  }
  CHECK(succeeded);
  CHECK(arena.live_heap_allocations() == heap);
}

// --- The device: a dump at the hang ---

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 1; i < dwords; ++i)
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>((seed + i * 0x01010101u) >> (8 * k));
  return out;
}

void test_device_dump() {
  for (bool enabled : {true, false}) {
    DmaArena arena;
    FakeDriverTime time;
    EventLog log;
    FakeResourceControl res(log);
    FakeInterruptLines lines;
    lines.refuse_attach = true;
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    driver::PlatformDevice device = FakePlatformBus::make("qcom,kgsl-3d0@fdb00000", "qcom,kgsl-3d0");
    FakePlatformBus::add_range(device, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
    FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Clock, "core_clk", 1);
    const std::vector<uint8_t> pm4 = firmware_file(64, 0x1000), pfp = firmware_file(48, 0x2000);
    driver::MemoryFirmwareSource::Image images[2] = {{StringView("qcom/a420_pm4.fw"), ConstByteView(pm4.data(), pm4.size())},
                                                     {StringView("qcom/a420_pfp.fw"), ConstByteView(pfp.data(), pfp.size())}};
    driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
    driver::RegisterWindow shader(regs, kShaderMemoryOffset, kShaderMemoryBytes);
    AdrenoA4xxGpu::Config config;
    config.allocator = &arena;
    config.time = &time;
    config.registers = &regs;
    config.resources = &res;
    config.firmware = &firmware;
    config.interrupts = &lines;
    config.device = &device;
    config.chip = find_chip(0x04030002);
    config.threads = false;
    config.crash_dumps = enabled;
    config.shader_memory = &shader;
    AdrenoA4xxGpu dev;
    CHECK(dev.start(config) == GpuStartError::None);
    CHECK(!dev.take_crash_dump());
    GpuBuffer buffer;
    CHECK(dev.create_buffer(64, &buffer));
    for (uint32_t i = 0; i < 16; ++i) for (uint32_t k = 0; k < 4; ++k) buffer.view()[i * 4 + k] = k == 3 ? 0x80 : 0;
    buffer.clean();
    GpuSubmit s;
    s.buffers[0] = {buffer.gpu, 16, CommandBufferType::Buffer};
    s.count = 1;
    gpu.drop_fences = 1;
    uint64_t f = 0;
    CHECK(dev.submit(s, &f) == GpuSubmitError::None && dev.wait(f, 2'000'000) == driver::FenceStatus::Failed);
    UniquePointer<CrashDump> crash = dev.take_crash_dump();
    const GpuStatistics st = dev.statistics();
    if (enabled) {
      CHECK(crash && crash->complete() && st.crash_dumps == 1 && st.crash_dump_failures == 0);
      // The dump saw the hung submission's sequence number in scratch 2, and the GPU recovered after it.
      CHECK(crash->section(DumpKind::Scratch, 0)[2] == 1);
      CHECK(crash->section(DumpKind::ShaderMemory, 3).size() == 0x4000);
      CHECK(!dev.take_crash_dump());
      CHECK(dev.submit(s, &f) == GpuSubmitError::None && dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
    } else {
      CHECK(!crash && st.crash_dumps == 0);
    }
    crash = UniquePointer<CrashDump>();
    dev.destroy_buffer(&buffer);
    dev.stop();
    CHECK(res.all_off() && arena.live_device_allocations() == 0);
  }
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_tables();
  test_capture_every_part(arena);
  test_window_and_shader_memory(arena);
  test_out_of_memory(arena);
  test_device_dump();
  CHECK(arena.live_heap_allocations() == heap);
  if (g_failed) {
    printf("AdrenoA4xxCrashDumpTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxCrashDumpTest: all passed\n");
  return 0;
}
