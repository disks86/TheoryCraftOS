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

// The Ethos-U core (EthosUIdentity, EthosUCore, EthosUPmu) against the register-level model of tests/FakeEthosUNpu.hpp: identification of every
// documented configuration and the refusals, the exact reset and configuration writes of U55, U65 and U85, the reset timeout and the protection
// check, a stream start and its refusals, the minimal stream of the checklist (18 item 4), every error that fails a job, NPU_OP_IRQ, the progress test
// of 15.2, the PMU sequences of 15.3 and the power-down flow of 7.3; the interrupt routine raced against disarm() on threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "FakeEthosUNpu.hpp"
#include "FakeInterruptLines.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCommands.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUCore.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosURegisters.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace drivertest;
using W = RegisterModel::Write;
using Kind = FakeEthosUNpu::Kind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kLine = 178;   // GIC SPI 178 on the i.MX93 (4)

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  DmaArena arena;
  FakeEthosUNpu npu;
  FakeInterruptLines lines{&log};
  EthosUCore core;

  explicit Rig(Kind kind, uint32_t id = 0, uint32_t config = 0, CoreSettings settings = CoreSettings())
      : npu(kind, &log, id, config), core(npu.registers(), time, settings) {
    npu.memory_ok = [this](uint64_t address, uint64_t bytes) { return arena.device_range_ok(address, bytes); };
    npu.raise = [this] { (void)lines.raise(kLine); };
  }
  bool attach() { return lines.attach(kLine, true, true, &EthosUCore::interrupt_routine, &core, "ethosu"); }

  // A stream in device memory.
  driver::DmaBuffer stream(std::vector<uint32_t> words) {
    driver::DmaBuffer buffer;
    if (!buffer.allocate(arena, words.size() * 4, 4096, driver::DmaZone::Below4G)) abort();
    for (size_t i = 0; i < words.size(); ++i) {
      for (uint32_t b = 0; b < 4; ++b) buffer.view()[4 * i + b] = static_cast<uint8_t>(words[i] >> (8 * b));
    }
    buffer.clean();
    return buffer;
  }
  StreamStart job(const driver::DmaBuffer& buffer, uint32_t bytes) {
    StreamStart start;
    start.stream = buffer.bus();
    start.bytes = bytes;
    return start;
  }
};

constexpr uint32_t kStop = 0xFFFF0000;   // NPU_OP_STOP 0xffff (18 item 4)

void test_identity() {
  Identity id;
  IdentifyError error;
  // 18 item 1: the i.MX93 U65.
  CHECK(identify(0x10066001, 0x10003008, &id, &error));
  CHECK(error == IdentifyError::None && id.product == Product::U65 && id.arch_major == 1 && id.arch_minor == 0 && id.arch_patch == 6);
  CHECK(id.product_major == 6 && id.revision_major == 0 && id.revision_minor == 0 && id.version_status == 1);
  CHECK(id.macs() == 256 && id.shram_kib == 48 && id.cores == 1 && id.address_bits() == 40 && id.pmu_base() == 0);
  FixedString<128> text;
  describe(id, 96 * 1024, 4, text);
  CHECK(text.view().equals("Ethos-U65 arch v1.0.6, rev r0p0, cmd stream ver0, 256 MACs, 96 KB SRAM, 4 PMU cntrs"));
  // U65-512, two cores of 48 KiB.
  CHECK(identify(0x10066001, 0x10006009, &id, &error) && id.cores == 2 && id.shram_kib == 96 && id.macs() == 512);
  // The Corstone-1000 U85: arch 2.0.0, product 2.
  CHECK(identify(0x20007001, 0x20000108, &id, &error));
  CHECK(id.product == Product::U85 && id.arch_major == 2 && id.macs() == 256 && id.axi_sram_ports == 2 && id.axi_ext_ports == 1 && id.pmu_base() == 0x1000);
  for (uint32_t log2 = 7; log2 <= 11; ++log2) CHECK(identify(0x20007001, 0x20000000 | log2, &id, &error));
  CHECK(identify(0x20007001, 0x2000000Bu | (3u << 12), &id, &error) && id.cores == 4 && id.weight_decoders == 8);
  CHECK(!identify(0x20007001, 0x2000000C, &id, &error) && error == IdentifyError::UnknownConfiguration);
  CHECK(!identify(0x20007001, 0x20000006, &id, &error) && error == IdentifyError::UnknownConfiguration);
  // U55: the four configurations (U55.md 1); the U55 is architecture 1 like the U65 and is told apart by CONFIG.product (16).
  static constexpr uint32_t kU55[4] = {0x00001005, 0x00001006, 0x00001807, 0x00003008};
  for (uint32_t config : kU55) CHECK(identify(0x10104201, config, &id, &error) && id.product == Product::U55 && id.address_bits() == 32);
  CHECK(id.shram_kib == 48 && id.macs() == 256);
  CHECK(!identify(0x10104201, 0x00001808, &id, &error) && error == IdentifyError::UnknownConfiguration);   // 256 MACs with 24 KiB
  CHECK(!identify(0x10104201, 0x00001004, &id, &error) && error == IdentifyError::UnknownConfiguration);   // 16 MACs
  CHECK(!identify(0x10066001, 0x10003007, &id, &error) && error == IdentifyError::UnknownConfiguration);   // U65 with 128 MACs
  CHECK(!identify(0x10066001, 0x10006008, &id, &error) && error == IdentifyError::UnknownConfiguration);   // U65-256 with 96 KiB
  // Refusals.
  CHECK(!identify(0xFFFFFFFF, 0xFFFFFFFF, &id, &error) && error == IdentifyError::NoAnswer);
  CHECK(!identify(0, 0, &id, &error) && error == IdentifyError::NoAnswer);
  CHECK(!identify(0x10066001, 0x30003008, &id, &error) && error == IdentifyError::UnknownProduct);
  CHECK(!identify(0x10104201, 0x10003008, &id, &error) && error == IdentifyError::Inconsistent);   // a U55 ID with a U65 CONFIG
  CHECK(!identify(0x10066001, 0x20000008, &id, &error) && error == IdentifyError::Inconsistent);   // architecture 1 claiming a U85
  // The ID fields of every reset value in the generated maps decode to their own product.
  CHECK(identify(reg::u55::kIdReset, 0x00003008, &id, &error) && id.product == Product::U55);
  CHECK(identify(reg::u65::kIdReset, 0x10003008, &id, &error) && id.product == Product::U65);
  CHECK(identify(reg::u85::kIdReset, 0x20000008, &id, &error) && id.product == Product::U85);
  CHECK(identify_error_name(IdentifyError::Inconsistent)[0] != '?');
}

void test_generated_tables() {
  // Spot checks of the generated headers against the document's text (5.1, 5.3, 10.3).
  CHECK(reg::u65::kStatusReset == 0x8 && reg::u65::kCmdReset == 0xC && reg::u85::kPmcr == 0x1180 && reg::u85::kPmcrReset == 0x4000);
  CHECK(reg::u65::kPmcrReset == 0x2000 && reg::u55::kPmcrReset == 0x2000 && reg::u65::kBasepCount == 8 && reg::u85::kMemAttrCount == 4);
  CHECK(reg::u65::kPmevcntrCount == 4 && reg::u85::kPmevcntrCount == 8);
  CHECK(reg::kU65EventLast == 433 && reg::kU85EventLast == 671 && reg::kU65EventCount == 74 && reg::kU85EventCount == 171);
  CHECK(cmd::kNpuOpStop == 0 && cmd::kNpuOpBranch == 0x4100 && cmd::kNpuSetOpaScale == cmd::kNpuSetIfmScale && cmd::kNpuSetDma0Skip0 == 0x4033);
  CHECK(cmd::kNpuSetAbStart == 0x012D && cmd::kNpuSetResizeYOffset == 0x012D && cmd::kNpuSetUserDefined7 == 0x40A7);
  bool has_resize65 = false, has_resize85 = false, has_user55 = false, has_parallel55 = false;
  for (const auto& c : cmd::u65::kCommands) has_resize65 |= c.code == cmd::kNpuOpResize;
  for (const auto& c : cmd::u85::kCommands) has_resize85 |= c.code == cmd::kNpuOpResize;
  for (const auto& c : cmd::u55::kCommands) has_user55 |= c.code == cmd::kNpuSetUserDefined0, has_parallel55 |= c.code == cmd::kNpuSetParallelMode;
  CHECK(!has_resize65 && has_resize85 && has_user55 && !has_parallel55);
  CHECK(cmd::u85::kNpuSetOfmScale_Scale.bits == 31 && cmd::u65::kNpuSetIfmPadTop_Pad.bits == 7 && cmd::u85::kNpuSetBlockdep_Blockdep.bits == 3);
}

// The writes of a reset after identification, for each device (7.2-7.4).
void test_reset_sequences() {
  {
    Rig rig(Kind::U65);
    CHECK(rig.core.identify() == CoreError::None);
    rig.npu.registers().clear_log();
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.core.reset() == CoreError::None);
    CHECK(rig.npu.registers().wrote_exactly({{0x008, 0x4}, {0x00C, 0x3}, {0x008, 0x4}, {0x01C, 2}, {0x03C, 0xAA8A}, {0x040, 0x1F3F00B0}, {0x048, 0x1F3F0002}}));
    CHECK(rig.time.total_delay_us() - before == 3 * kResetPollUs);   // three reads saw reset_status, 1 ms apart
    CHECK(rig.npu.status() == 0 && rig.npu.registers().peek(0x008) == 0x4 && rig.npu.prot() == 3);
    CHECK(rig.core.ready() && rig.core.pmu_counters() == 4 && rig.npu.violations().empty());
  }
  {
    Rig rig(Kind::U85);
    CHECK(rig.core.identify() == CoreError::None);
    rig.npu.registers().clear_log();
    CHECK(rig.core.reset() == CoreError::None);
    CHECK(rig.npu.registers().wrote_exactly({{0x008, 0x4}, {0x00C, 0x3}, {0x008, 0x4}, {0x01C, 2}, {0x03C, 0xAA8A}, {0x050, 0x21F3F}, {0x054, 0x21F3F},
                                              {0x040, 0}, {0x048, 0xB7}, {0x038, 0}}));
    CHECK(rig.core.pmu_counters() == 8 && rig.npu.violations().empty());
  }
  {
    Rig rig(Kind::U55);
    CHECK(rig.core.reset() == CoreError::None);   // identifies first
    CHECK(rig.core.identity().product == Product::U55);
    CHECK(rig.npu.registers().wrote_in_order({{0x008, 0x4}, {0x00C, 0x3}, {0x008, 0x4}, {0x01C, 2}, {0x03C, 0x5553}, {0x040, 0x0F1F0000},
                                               {0x044, 0x0F1F0000}, {0x048, 0x0F1F0000}, {0x04C, 0x0F1F0000}}));
    CHECK(rig.npu.violations().empty());
  }
  {
    // Without clock gating while idle, and into user level (Linux mainline's RESET = 2).
    CoreSettings settings;
    settings.clock_gating_when_idle = false;
    settings.privileged = false;
    Rig rig(Kind::U65, 0, 0, settings);
    CHECK(rig.core.reset() == CoreError::None);
    CHECK(rig.npu.registers().wrote_in_order({{0x008, 0x0}, {0x00C, 0x2}, {0x008, 0x0}}) && rig.npu.prot() == 2);
  }
}

void test_reset_failures() {
  {
    Rig rig(Kind::U65);
    CHECK(rig.core.identify() == CoreError::None);
    rig.npu.reset_never_completes = true;
    const uint64_t before = rig.time.total_delay_us();
    CHECK(rig.core.reset() == CoreError::ResetTimeout);
    CHECK(rig.time.total_delay_us() - before >= kResetTimeoutUs && !rig.core.ready());
    CHECK(rig.npu.violations().empty());   // only STATUS was read during the whole second
  }
  {
    // A host that is not privileged: the NPU comes out at user level, PROT disagrees with the request (16).
    Rig rig(Kind::U65);
    rig.npu.host_privileged = false;
    CHECK(rig.core.reset() == CoreError::Protection && !rig.core.ready());
  }
  {
    // An NPU that came out of its hard reset secure, reset by a non-secure host: the write is refused (5.1), PROT still says secure.
    Rig rig(Kind::U85);
    rig.npu.por_non_secure = false;
    rig.npu.power_on();
    CHECK(rig.core.reset() == CoreError::Protection);
    CHECK(rig.npu.resets() == 1);   // only the hard reset
  }
  {
    // A secure host may reset it into non-secure.
    Rig rig(Kind::U85);
    rig.npu.por_non_secure = false;
    rig.npu.host_secure = true;
    rig.npu.power_on();
    CHECK(rig.core.reset() == CoreError::None && rig.npu.prot() == 3);
  }
  {
    Rig rig(Kind::U65);
    rig.npu.set_dead(true);
    CHECK(rig.core.identify() == CoreError::NoAnswer && rig.core.reset() == CoreError::NoAnswer);
  }
  {
    Rig rig(Kind::U65, 0x10066001, 0x30003008);
    CHECK(rig.core.reset() == CoreError::Unidentified && rig.core.identify_error() == IdentifyError::UnknownProduct);
    CHECK(rig.npu.registers().writes().empty());   // nothing is touched on a device that is not one
  }
  {
    // A hard reset still clearing the RAMs at the first look: identify() waits for it and reads ID afterwards.
    Rig rig(Kind::U65);
    rig.npu.reset_reads = 5;
    rig.npu.power_on();
    CHECK(rig.core.identify() == CoreError::None && rig.npu.violations().empty());
    rig.npu.reset_never_completes = true;
    rig.npu.power_on();
    EthosUCore again(rig.npu.registers(), rig.time);
    CHECK(again.identify() == CoreError::ResetTimeout);
  }
  {
    // An error bit that survives the reset (an ECC fault reported again at once) fails it; so does a stream that is still running.
    Rig rig(Kind::U65);
    CHECK(rig.core.reset() == CoreError::None);
    rig.npu.status_after_reset = status::kEccFault;
    CHECK(rig.core.reset() == CoreError::ResetFailed && !rig.core.ready());
    rig.npu.status_after_reset = status::kRunning;
    CHECK(rig.core.reset() == CoreError::ResetFailed);
    rig.npu.status_after_reset = 0;
    CHECK(rig.core.reset() == CoreError::None && rig.core.reset_count() == 4);
    CHECK(core_error_name(CoreError::ResetFailed)[0] != '?');
  }
}

void test_start() {
  Rig rig(Kind::U65);
  driver::DmaBuffer stream = rig.stream({kStop});
  StreamStart job = rig.job(stream, 4);
  CHECK(rig.core.start(job) == CoreError::NotReady);
  CHECK(rig.core.reset() == CoreError::None);
  rig.core.arm();
  job.regions = 0x03;
  job.region_base[0] = 0x12'3456'7000ull;
  job.region_base[1] = 0x8000'0000ull;
  rig.npu.registers().clear_log();
  CHECK(rig.core.start(job) == CoreError::None);
  const uint64_t bus = stream.bus();
  CHECK(rig.npu.registers().wrote_exactly({{0x080, 0x34567000}, {0x084, 0x12}, {0x088, 0x80000000}, {0x08C, 0}, {0x010, static_cast<uint32_t>(bus)},
                                            {0x014, static_cast<uint32_t>(bus >> 32)}, {0x020, 4}, {0x008, 0x1}}));
  CHECK(rig.npu.starts() == 1 && rig.core.q_bits() == 0);
  // A second start while it runs: Busy, nothing written.
  rig.npu.registers().clear_log();
  CHECK(rig.core.start(job) == CoreError::Busy && rig.npu.registers().writes().empty());
  CHECK(rig.npu.run());
  CHECK(rig.core.handle_interrupt());

  // Refusals, with nothing written.
  rig.npu.registers().clear_log();
  StreamStart bad = rig.job(stream, 4);
  bad.stream += 2;
  CHECK(rig.core.start(bad) == CoreError::BadStream);
  bad = rig.job(stream, 0);
  CHECK(rig.core.start(bad) == CoreError::BadStream);
  bad = rig.job(stream, 6);
  CHECK(rig.core.start(bad) == CoreError::BadStream);
  bad = rig.job(stream, kMaxStreamBytes + 4);
  CHECK(rig.core.start(bad) == CoreError::BadStream);
  bad = rig.job(stream, 4);
  bad.regions = 0x80;
  bad.region_base[7] = uint64_t{1} << 40;
  CHECK(rig.core.start(bad) == CoreError::BadAddress);
  bad = rig.job(stream, 4);
  bad.stream = (uint64_t{1} << 40) - 4;
  bad.bytes = 8;
  CHECK(rig.core.start(bad) == CoreError::BadAddress);
  CHECK(rig.npu.registers().writes().empty());

  // U85: QSIZE = 0 before the length (10.1 step 4).
  Rig u85(Kind::U85);
  CHECK(u85.core.reset() == CoreError::None);
  u85.core.arm();
  driver::DmaBuffer s85 = u85.stream({kStop});
  u85.npu.registers().clear_log();
  CHECK(u85.core.start(u85.job(s85, 4)) == CoreError::None);
  CHECK(u85.npu.registers().wrote_exactly({{0x010, static_cast<uint32_t>(s85.bus())}, {0x014, 0}, {0x020, 0}, {0x020, 4}, {0x008, 0x1}}));

  // U55: low words only, 32-bit addresses.
  Rig u55(Kind::U55);
  CHECK(u55.core.reset() == CoreError::None);
  u55.core.arm();
  driver::DmaBuffer s55 = u55.stream({kStop});
  StreamStart j55 = u55.job(s55, 4);
  j55.regions = 0x02;
  j55.region_base[1] = 0x4000'0000;
  u55.npu.registers().clear_log();
  CHECK(u55.core.start(j55) == CoreError::None);
  CHECK(u55.npu.registers().wrote_exactly({{0x088, 0x40000000}, {0x010, static_cast<uint32_t>(s55.bus())}, {0x020, 4}, {0x008, 0x1}}));
  CHECK(u55.npu.run() && u55.core.handle_interrupt());
  j55.region_base[1] = uint64_t{1} << 32;
  CHECK(u55.core.start(j55) == CoreError::BadAddress);
}

// 18 item 4: the stream of one NPU_OP_STOP, through the interrupt line.
void test_minimal_stream() {
  Rig rig(Kind::U65);
  CHECK(rig.attach());
  CHECK(rig.core.reset() == CoreError::None);
  rig.core.arm();
  driver::DmaBuffer stream = rig.stream({kStop});
  CHECK(rig.core.start(rig.job(stream, 4)) == CoreError::None);
  InterruptEvent event;
  CHECK(!rig.core.take_event(&event));
  rig.npu.registers().clear_log();
  CHECK(rig.npu.run());   // raises the line
  CHECK(rig.lines.raised(kLine) == 1 && rig.lines.unhandled(kLine) == 0 && rig.core.interrupts_taken() == 1);
  uint32_t history = 0;
  CHECK(rig.core.take_event(&event, &history));
  CHECK((event.first & status::kIrqRaised) && (event.first & status::kEndReached) && (event.first >> 16) == 0xFFFF);
  CHECK((event.first & error_bits(Product::U65)) == 0 && (event.first & status::kRunning) == 0 && history == 0xFFFF);
  CHECK((event.after & status::kIrqRaised) == 0 && (event.after >> 16) == 0 && (event.after & status::kEndReached));
  CHECK(judge_status(Product::U65, event.after) == JobOutcome::Done);
  // The acknowledge: clock gating back on (idle), clear_irq, the history bits seen.
  CHECK(rig.npu.registers().writes_to(0x008) == std::vector<uint64_t>{0xFFFF0006});
  CHECK(rig.npu.status() == status::kEndReached && rig.core.q_bits() == command::kClockQ);
  CHECK(!rig.core.take_event(&event));
  // A second interrupt on the line that is not the NPU's.
  CHECK(!rig.lines.raise(kLine) && rig.lines.unhandled(kLine) == 1);
  // A new start clears cmd_end_reached (QBASE write).
  CHECK(rig.core.start(rig.job(stream, 4)) == CoreError::None && (rig.npu.status() & status::kEndReached) == 0);
  CHECK(rig.npu.run() && rig.core.take_event(&event) && judge_status(Product::U65, event.after) == JobOutcome::Done);
  CHECK(rig.npu.violations().empty());
  rig.lines.detach(kLine, &EthosUCore::interrupt_routine, &rig.core);
}

// Every way a job fails (14), and polling without a line (J4).
void test_failures() {
  struct Case {
    Kind kind;
    std::vector<uint32_t> words;
    uint32_t fault_bits;
    bool bus_error;
    uint32_t expect_bit;
  };
  const Case cases[] = {
      {Kind::U65, {0x00000004}, 0, false, status::kParseError},              // an opcode no device has
      {Kind::U65, {0x00000400 | 0x0000}, 0, false, status::kParseError},     // reserved header bits 13:10
      {Kind::U65, {0x00008000}, 0, false, status::kParseError},              // control 2
      {Kind::U65, {0x00004000}, 0, false, status::kParseError},              // a CMD1 (NPU_SET_IFM_BASE0) cut off by the end
      {Kind::U65, {0x00000007, kStop}, 0, false, status::kParseError},       // NPU_OP_RESIZE does not exist on a U65
      {Kind::U65, {kStop}, 0, true, status::kBusError},
      {Kind::U65, {kStop}, status::kEccFault, false, status::kEccFault},
      {Kind::U65, {kStop}, status::kWeightDecoderFault, false, status::kWeightDecoderFault},
      {Kind::U85, {kStop}, status::kBranchFault, false, status::kBranchFault},
      {Kind::U55, {kStop}, status::kEccFault, false, status::kEccFault},
      {Kind::U65, {kStop, 0x00000000}, 0, false, 0},                          // a stop that is not the last word: no cmd_end_reached
      {Kind::U65, {0x01000105}, 0, false, status::kParseError},              // a parameter command, then the words run out
  };
  for (const Case& c : cases) {
    Rig rig(c.kind);
    CHECK(rig.core.reset() == CoreError::None);
    rig.core.arm();
    rig.npu.fault_bits = c.fault_bits;
    rig.npu.bus_error = c.bus_error;
    rig.npu.raise = nullptr;   // no line: J4, the wait loop calls the routine itself
    driver::DmaBuffer stream = rig.stream(c.words);
    CHECK(rig.core.start(rig.job(stream, static_cast<uint32_t>(c.words.size() * 4))) == CoreError::None);
    CHECK(rig.npu.run());
    CHECK(rig.core.handle_interrupt());
    InterruptEvent event;
    CHECK(rig.core.take_event(&event));
    CHECK(judge_status(rig.core.identity().product, event.after) == JobOutcome::Failed);
    if (c.expect_bit) CHECK((event.after & c.expect_bit) != 0);
    if (c.bus_error) CHECK((event.after & status::kFaultingInterface) != 0 && ((event.after >> status::kFaultingChannelShift) & 0xF) == 0);
    // The failed job is followed by a soft reset, which clears the sticky error bits.
    CHECK(rig.core.reset() == CoreError::None && rig.npu.status() == 0);
    CHECK(rig.npu.violations().empty());
  }
  // The pure judgement: a U85 never fails on bit 7, a U65 never on bit 9 (each is reserved on the other).
  CHECK(judge_status(Product::U85, status::kEndReached | status::kWeightDecoderFault) == JobOutcome::Done);
  CHECK(judge_status(Product::U65, status::kEndReached | status::kBranchFault) == JobOutcome::Done);
  CHECK(judge_status(Product::U65, status::kRunning | status::kEndReached) == JobOutcome::Running);
  CHECK(judge_status(Product::U65, status::kRunning | status::kBusError) == JobOutcome::Failed);
  CHECK(judge_status(Product::U65, 0) == JobOutcome::Failed);
}

// NPU_OP_IRQ raises the interrupt and the stream goes on (10.3).
void test_irq_command() {
  Rig rig(Kind::U85);
  CHECK(rig.attach());
  CHECK(rig.core.reset() == CoreError::None);
  rig.core.arm();
  driver::DmaBuffer stream = rig.stream({0x00050001, 0x00000005 | (1u << 16), kStop});   // IRQ 5, POOL AVERAGE, STOP 0xffff
  CHECK(rig.core.start(rig.job(stream, 12)) == CoreError::None);
  CHECK(rig.npu.run());
  InterruptEvent event;
  uint32_t history = 0;
  CHECK(rig.core.take_event(&event, &history) && judge_status(Product::U85, event.after) == JobOutcome::Running && history == 5);
  CHECK(rig.npu.registers().writes_to(0x008).back() == ((5u << 16) | 0x2));   // running: both Q-channel enables stay clear
  CHECK(rig.npu.run());
  CHECK(rig.core.take_event(&event, &history) && judge_status(Product::U85, event.after) == JobOutcome::Done && history == 0xFFFF);
  CHECK(rig.npu.executed() == (std::vector<uint32_t>{0x0001, 0x0005, 0x0000}));
  rig.lines.detach(kLine, &EthosUCore::interrupt_routine, &rig.core);
}

void test_disarmed() {
  Rig rig(Kind::U65);
  CHECK(rig.core.reset() == CoreError::None);
  driver::DmaBuffer stream = rig.stream({kStop});
  rig.core.arm();
  CHECK(rig.core.start(rig.job(stream, 4)) == CoreError::None);
  rig.npu.raise = nullptr;
  CHECK(rig.npu.run());
  rig.core.disarm();
  rig.npu.registers().clear_log();
  CHECK(!rig.core.handle_interrupt() && rig.npu.registers().accesses().empty());   // disarmed: no register touched
  rig.core.arm();
  CHECK(rig.core.handle_interrupt());
}

// 15.2: the progress test.
void test_progress() {
  Rig rig(Kind::U65);
  CHECK(rig.core.reset() == CoreError::None);
  rig.core.arm();
  driver::DmaBuffer stream = rig.stream({0x00000005, kStop});
  CHECK(rig.core.progress() == Progress::Stopped);
  rig.npu.hang = true;
  CHECK(rig.core.start(rig.job(stream, 8)) == CoreError::None);
  CHECK(rig.npu.run() && rig.npu.status() == status::kRunning);   // the model hangs: no interrupt, still running
  uint64_t before = rig.time.total_delay_us();
  uint32_t seen = 1;
  CHECK(rig.core.progress(&seen) == Progress::Stuck && seen == 0);
  CHECK(rig.time.total_delay_us() - before >= kProgressWindowUs && rig.time.total_delay_us() - before < kProgressWindowUs + 2 * kProgressPollUs);
  rig.npu.hang_moving = true;
  before = rig.time.total_delay_us();
  CHECK(rig.core.progress() == Progress::Moving && rig.time.total_delay_us() - before <= kProgressPollUs);
}

void test_pmu() {
  Rig rig(Kind::U65);
  CHECK(rig.core.reset() == CoreError::None);
  EthosUPmu& pmu = rig.core.pmu();
  CHECK(pmu.counters() == 4);
  PmuCounterSet set;
  set.count = 5;
  CHECK(pmu.configure(set) == PmuError::TooManyCounters);
  set.count = 3;
  set.events[0] = 0x11;
  set.events[1] = 0x20;
  set.events[2] = 434;   // above U65's last event
  CHECK(pmu.configure(set) == PmuError::UnknownEvent);
  set.events[2] = 0x22;  // CC_STALLED_ON_SHRAM_RECONFIG: U65 only
  CHECK(pmu.configure(set) == PmuError::None);
  CHECK(pmu.event_defined(0x23) && !pmu.event_defined(0x24) && pmu.event_defined(433) && !pmu.event_defined(0x1FF));
  rig.npu.registers().clear_log();
  pmu.start();
  CHECK(rig.npu.registers().wrote_exactly({{0x180, 1}, {0x1A8, 0x11}, {0x380, 0x11}, {0x384, 0x20}, {0x388, 0x22}, {0x184, 0x80000007},
                                           {0x190, 0x80000007}, {0x194, 0x80000007}, {0x180, 7}}));
  rig.npu.tick(1000, 10);
  pmu.collect();
  CHECK(pmu.cycle_total() == 1000 && pmu.event_total(0) == 10 && pmu.event_total(2) == 10 && pmu.event_total(3) == 0);
  rig.npu.tick(500, 3);
  pmu.collect();
  CHECK(pmu.cycle_total() == 1500 && pmu.event_total(1) == 13);
  // The 48-bit cycle counter, read across a carry from the low half.
  rig.npu.set_cycle_counter(0x0001'FFFF'FFF0ull);
  rig.npu.carry_after_next_high_read();
  CHECK(pmu.read_cycles() == 0x0002'0000'0000ull);
  rig.npu.set_cycle_counter(0xFFFF'0000'0005ull);
  CHECK(pmu.read_cycles() == 0xFFFF'0000'0005ull);
  rig.npu.set_cycle_counter(0);
  // A reset clears the PMU (15.2); reset() programs the running set again (16).
  rig.npu.registers().clear_log();
  CHECK(rig.core.reset() == CoreError::None);
  CHECK(rig.npu.registers().wrote_in_order({{0x00C, 3}, {0x180, 1}, {0x1A8, 0x11}, {0x380, 0x11}, {0x384, 0x20}, {0x388, 0x22}, {0x184, 0x80000007},
                                            {0x190, 0x80000007}, {0x194, 0x80000007}, {0x180, 7}}));
  rig.npu.tick(100, 1);
  rig.npu.registers().clear_log();
  pmu.stop();
  CHECK(pmu.cycle_total() == 1600 && pmu.event_total(0) == 14 && !pmu.active());
  CHECK(rig.npu.registers().wrote_in_order({{0x180, 7}, {0x188, 0x80000007}, {0x198, 0x80000007}, {0x180, 0}}));
  CHECK(rig.npu.overflow_interrupts() == 0);
  rig.npu.registers().clear_log();
  CHECK(rig.core.reset() == CoreError::None);
  for (const W& w : rig.npu.registers().writes()) CHECK(w.offset < 0x180 || w.offset >= 0x400);   // a stopped set is not restored

  // U85: the block at +0x1000, 8 counters, its own event list.
  Rig u85(Kind::U85);
  CHECK(u85.core.reset() == CoreError::None);
  EthosUPmu& p85 = u85.core.pmu();
  set.count = 8;
  for (uint32_t i = 0; i < 8; ++i) set.events[i] = 0x23;
  set.events[7] = 671;
  CHECK(p85.configure(set) == PmuError::None);
  set.events[7] = 0x22;   // U65 only
  CHECK(p85.configure(set) == PmuError::UnknownEvent);
  set.count = 1;
  set.events[0] = 0x11;
  CHECK(p85.configure(set) == PmuError::None);
  u85.npu.registers().clear_log();
  p85.start();
  CHECK(u85.npu.registers().wrote_exactly({{0x1180, 1}, {0x11A8, 0x11}, {0x1380, 0x11}, {0x1184, 0x80000001}, {0x1190, 0x80000001}, {0x1194, 0x80000001},
                                           {0x1180, 7}}));
  u85.npu.tick(77, 2);
  p85.collect();
  CHECK(p85.cycle_total() == 77 && p85.event_total(0) == 2);
  CHECK(u85.npu.violations().empty() && rig.npu.violations().empty());

  EthosUPmu loose;
  CHECK(loose.configure(set) == PmuError::NotAttached);
}

// P3: a 32-bit event counter (or the 48-bit cycle counter) that wraps between two collects is folded into the totals; the overflow interrupt
// (PMINTSET) reaches the routine as STATUS.pmu_irq_raised, which is not a job's end.
void test_pmu_overflow() {
  Rig rig(Kind::U65);
  CHECK(rig.attach());
  CHECK(rig.core.reset() == CoreError::None);
  rig.core.arm();
  EthosUPmu& pmu = rig.core.pmu();
  PmuCounterSet set;
  set.count = 2;
  set.events[0] = 0x11;
  set.events[1] = 0x20;
  CHECK(pmu.configure(set) == PmuError::None);
  pmu.start();
  CHECK(rig.npu.overflow_interrupts() == 0x80000003);
  // Counter 0 wraps: 0xFFFFFFF0 + 0x20 = 2^32 + 0x10.
  rig.npu.set_event_counter(0, 0xFFFFFFF0);
  rig.npu.set_event_counter(1, 5);
  rig.npu.tick(100, 0x20);
  CHECK(rig.npu.overflow_flags() == 0x1 && (rig.npu.status() & 0x42) == 0);   // raised, then acknowledged by the routine
  CHECK(rig.core.interrupts_taken() == 1);
  InterruptEvent event;
  CHECK(rig.core.take_event(&event) && (event.first & (status::kPmuIrq | status::kIrqRaised)) == (status::kPmuIrq | status::kIrqRaised) && judge_status(Product::U65, event.after) == JobOutcome::Failed);
  CHECK(judge_status(Product::U65, event.first | status::kRunning) == JobOutcome::Running);   // mid-stream it is not an end
  rig.npu.registers().clear_log();
  pmu.collect();
  CHECK(pmu.event_total(0) == 0x1'0000'0010ull && pmu.event_total(1) == 0x25 && pmu.cycle_total() == 100 && pmu.overflows() == 1);
  CHECK(rig.npu.overflow_flags() == 0 && rig.npu.registers().wrote_in_order({{0x180, 7}, {0x190, 0x1}}));
  // A wrap between the read of the value and the second look at the flags: the counter reached 2^32.
  rig.npu.set_event_counter(1, 0xFFFFFFFE);
  rig.npu.wrap_after_next_read(1, 3);
  pmu.collect();
  CHECK(pmu.event_total(1) == 0x25 + 0x1'0000'0000ull && pmu.overflows() == 2);
  // The cycle counter at 48 bits.
  rig.npu.set_cycle_counter(0xFFFF'FFFF'FFF0ull);
  rig.npu.tick(0x20, 0);
  CHECK(rig.npu.overflow_flags() == 0x80000000);
  pmu.collect();
  CHECK(pmu.cycle_total() == 100 + 0xFFFF'FFFF'FFF0ull + 0x20 && pmu.overflows() == 3);
  // Without an enabled interrupt a wrap only sets the flag.
  pmu.stop();
  CHECK(rig.npu.overflow_interrupts() == 0);
  CHECK(rig.npu.violations().empty());
}

// 7.3 power down: pending interrupts acknowledged, then power_q_enable.
void test_power_down() {
  Rig rig(Kind::U65);
  CHECK(rig.core.reset() == CoreError::None);
  rig.core.arm();
  driver::DmaBuffer stream = rig.stream({kStop});
  CHECK(rig.core.start(rig.job(stream, 4)) == CoreError::None);
  rig.npu.raise = nullptr;
  CHECK(rig.npu.run());   // the interrupt is pending, not taken
  rig.npu.registers().clear_log();
  rig.core.prepare_power_down();
  CHECK(rig.npu.registers().wrote_exactly({{0x008, 0xFFFF0006}, {0x008, 0x000C}}));
  CHECK(!rig.core.ready() && !rig.core.handle_interrupt() && rig.npu.registers().peek(0x008) == 0xC);
  CHECK(rig.core.start(rig.job(stream, 4)) == CoreError::NotReady);
  // Without anything pending only the Q-channel write.
  CHECK(rig.core.reset() == CoreError::None);
  rig.npu.registers().clear_log();
  rig.core.prepare_power_down();
  CHECK(rig.npu.registers().wrote_exactly({{0x008, 0x000C}}));
}

// The routine on another thread while the owner disarms: once disarm() has returned the routine never touches a register.
void test_routine_against_disarm() {
  Rig rig(Kind::U65);
  CHECK(rig.core.reset() == CoreError::None);
  std::atomic<bool> stop{false};
  std::atomic<uint32_t> violations{0};
  // `epoch` is odd while the core is disarmed. A call counts as "after disarm()" only when the epoch was odd before it and had not moved after it: a
  // re-arm in between makes register accesses legitimate again.
  std::atomic<uint32_t> epoch{1};   // reset() left the core disarmed
  std::thread interrupts([&] {
    while (!stop.load()) {
      const uint32_t first = epoch.load();
      const size_t before = rig.npu.registers().accesses().size();
      (void)rig.core.handle_interrupt();
      const size_t after = rig.npu.registers().accesses().size();
      if ((first & 1) && epoch.load() == first && after != before) violations.fetch_add(1);
    }
  });
  for (int round = 0; round < 200; ++round) {
    epoch.fetch_add(1);   // even: about to arm
    rig.core.arm();
    std::this_thread::yield();
    rig.core.disarm();
    epoch.fetch_add(1);   // odd: disarm() has returned
    std::this_thread::yield();
  }
  stop.store(true);
  interrupts.join();
  CHECK(violations.load() == 0);
}

}  // namespace

int main() {
  test_identity();
  test_generated_tables();
  test_reset_sequences();
  test_reset_failures();
  test_start();
  test_minimal_stream();
  test_failures();
  test_irq_command();
  test_disarmed();
  test_progress();
  test_pmu();
  test_pmu_overflow();
  test_power_down();
  test_routine_against_disarm();
  if (g_failed) {
    printf("EthosUCoreTest: %d failed\n", g_failed);
    return 1;
  }
  printf("EthosUCoreTest: all passed\n");
  return 0;
}
