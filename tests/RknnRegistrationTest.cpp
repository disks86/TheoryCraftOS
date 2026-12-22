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

// The RKNN unit through the driver registry on its own power (Rknn/RknnRegistration with DriverServices::resources null): the unit builds its
// Rk3588NpuPower over the CRU, the PMU and the QoS blocks, here models of them (tests/FakeRk3588Pmu.hpp), and the core and IOMMU models of
// tests/FakeRknnBoard.hpp get their power, their clocks and their resets from what the unit writes into those models, not from a resource control.
// Also the scheme of three devicetree nodes run as one device: which node is the device, the order of starts and stops, and a second bus.
//
// Run: tests/run_host_tests.sh RknnRegistrationTest
#include <stdint.h>
#include <stdio.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "FakeFirmwareCall.hpp"
#include "FakeRk3588Pmu.hpp"
#include "FakeRknnBoard.hpp"
#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/Rk3588Power.hpp"

using namespace hardware;
using namespace hardware::rknn;
using namespace drivertest;
using W = RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const char* const kRunning3 = "running: 3 of 3 cores, version 0x00010311, interrupts, npu clock left to the firmware";

bool eventually(const std::function<bool()>& condition, uint32_t milliseconds = 5000) {
  for (uint32_t i = 0; i < milliseconds * 4; ++i) {
    if (condition()) return true;
    std::this_thread::sleep_for(std::chrono::microseconds(250));
  }
  return condition();
}

// Where the document puts each core: its power domain's bit and bus-idle request bit in the PMU, its gate and reset register in the CRU with the bits of
// aclk / srst_a and hclk / srst_h.
struct CorePlace {
  uint32_t power_bit, request_bit, gate_register, reset_register, a_bit, h_bit;
};
constexpr CorePlace kPlace[3] = {{3, 1, 0x878, 0xA78, 6, 8}, {4, 2, 0x86C, 0xA6C, 0, 2}, {5, 3, 0x870, 0xA70, 0, 2}};

// The board of FakeRknnBoard.hpp with nothing lent for clocks, resets and power: the unit's own Rk3588NpuPower drives the CRU and PMU models here, and
// wire() carries what those models say to the core and IOMMU models.
struct Rig {
  explicit Rig(uint32_t enabled_cores = 7) : board(enabled_cores), source_(*this) {
    inner_ = board.services().register_spaces;
    cru.changed = [this] { wire(); };
    pmu.changed = [this] { wire(); };
  }

  FakeRknnBoard board;
  EventLog log;   // the CRU, PMU and QoS accesses and the firmware calls, in order
  FakeRk3588Cru cru{&log};
  FakeRk3588Pmu pmu{&log};
  RegisterModel qos[5] = {{"qos-npu1", 0x20, &log}, {"qos-npu2", 0x20, &log}, {"qos-npu0-write", 0x20, &log}, {"qos-npu0-read", 0x20, &log}, {"qos-npu-mcu", 0x20, &log}};
  FakeFirmwareCall firmware{&log};
  uint32_t missing = 0;          // bit i: range i of Rk3588NpuPower::ranges() is not there
  bool with_firmware = true;

  driver::DriverServices services() {
    driver::DriverServices s = board.services();
    s.resources = nullptr;
    s.register_spaces = &source_;
    s.firmware_call = with_firmware ? &firmware : nullptr;
    return s;
  }
  // Nothing of the NPU is on: every domain off with its bus idle, every gate gated, no reset asserted.
  bool quiet() { return pmu.all_off() && cru.all_gated(); }
  // The models saw nothing they object to.
  bool clean() {
    bool ok = board.violations() == 0 && cru.unmasked_writes == 0 && cru.model.violations().empty() && pmu.model.violations().empty();
    for (RegisterModel& q : qos) ok &= q.violations().empty();
    for (const W& w : pmu.model.writes()) ok &= (w.value >> 16) != 0 && ((w.value & 0xFFFF) & ~(w.value >> 16)) == 0;
    if (!ok) board.dump_violations();
    return ok;
  }
  uint64_t power_accesses() const {
    uint64_t n = cru.model.accesses().size() + pmu.model.accesses().size();
    for (const RegisterModel& q : qos) n += q.accesses().size();
    return n;
  }
  bool cores_untouched() const { return board.core[0]->accesses().empty() && board.core[1]->accesses().empty() && board.core[2]->accesses().empty(); }
  void clear_logs() {
    log.clear();
    cru.model.clear_log();
    pmu.model.clear_log();
    for (RegisterModel& q : qos) q.clear_log();
  }
  uint32_t firmware_calls(uint64_t domain_bit, uint64_t on) const {
    uint32_t n = 0;
    for (const FakeFirmwareCall::Call& call : firmware.calls())
      n += call.function == 0x82000003 && call.a1 == 0xFF && call.a2 == 0x14C && call.a3 == domain_bit && call.a4 == on;
    return n;
  }
  bool core_on(uint32_t c) {
    const CorePlace& p = kPlace[c];
    return pmu.on(1) && pmu.on(3) && pmu.on(p.power_bit) && !pmu.idle_requested(1) && !pmu.idle_requested(p.request_bit);
  }
  bool core_clocked(uint32_t c) {
    const CorePlace& p = kPlace[c];
    return core_on(c) && cru.gate_open(0x874, 0) && cru.gate_open(0x874, 1) && cru.gate_open(0x874, 4) && cru.gate_open(p.gate_register, p.a_bit) && cru.gate_open(p.gate_register, p.h_bit);
  }

 private:
  class Source final : public driver::IRegisterSpaceSource {
   public:
    explicit Source(Rig& rig) : rig_(rig) {}
    driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      const ArrayView<const Rk3588NpuPower::Range> ranges = Rk3588NpuPower::ranges();
      for (uint32_t i = 0; i < ranges.size(); ++i) {
        if (ranges[i].base != physical) continue;
        if ((rig_.missing >> i) & 1) return nullptr;
        if (i == 0) return &rig_.cru.model;
        if (i == 1) return &rig_.pmu.model;
        return &rig_.qos[i - 2];
      }
      return rig_.inner_->open(physical, bytes);
    }

   private:
    Rig& rig_;
  };

  // A core has power when its domain and the domains above it are on and their buses are out of idle; it has its clocks when its two gates and the three
  // root gates are open; both resets asserted together and then released are one reset pulse.
  void wire() {
    std::lock_guard<std::mutex> guard(wire_mutex_);
    for (uint32_t c = 0; c < 3; ++c) {
      const bool on = core_on(c), clocks = core_clocked(c);
      board.core[c]->set_powered(on);
      board.core[c]->set_clocks(clocks);
      board.iommu[c]->dead = !clocks;
      const bool a = cru.in_reset(kPlace[c].reset_register, kPlace[c].a_bit), h = cru.in_reset(kPlace[c].reset_register, kPlace[c].h_bit);
      if (a && h) in_pulse_[c] = true;
      if (!a && !h && in_pulse_[c]) {
        in_pulse_[c] = false;
        board.core[c]->pulse_reset();
      }
    }
  }

  Source source_;
  driver::IRegisterSpaceSource* inner_ = nullptr;
  std::mutex wire_mutex_;
  bool in_pulse_[3] = {};
};

// The PMU writes that bring core c's domain up from everything off, and take it down again (RknnNpu.md 4.4: NPU, NPUTOP, then the core's own domain).
std::vector<W> pmu_on(uint32_t c) {
  std::vector<W> writes = {{0x14C, 0x00020000}, {0x14C, 0x00080000}, {0x10C, 0x00020000}};
  if (c == 1) writes.insert(writes.end(), {{0x14C, 0x00100000}, {0x10C, 0x00040000}});
  if (c == 2) writes.insert(writes.end(), {{0x14C, 0x00200000}, {0x10C, 0x00080000}});
  return writes;
}
std::vector<W> pmu_off(uint32_t c) {
  std::vector<W> writes;
  if (c == 1) writes.insert(writes.end(), {{0x10C, 0x00040004}, {0x14C, 0x00100010}});
  if (c == 2) writes.insert(writes.end(), {{0x10C, 0x00080008}, {0x14C, 0x00200020}});
  writes.insert(writes.end(), {{0x10C, 0x00020002}, {0x14C, 0x00080008}, {0x14C, 0x00020002}});
  return writes;
}
std::vector<W> joined(std::initializer_list<std::vector<W>> lists) {
  std::vector<W> all;
  for (const std::vector<W>& list : lists) all.insert(all.end(), list.begin(), list.end());
  return all;
}

uint32_t tasks_started(FakeRknnBoard& board) { return board.core[0]->tasks_started() + board.core[1]->tasks_started() + board.core[2]->tasks_started(); }

// Keeps, runs and drops one convolution; the largest difference from the CPU's result (256: it did not run).
uint32_t run_case(INeuralProcessingUnit& npu, const RknnCase& test) {
  if (!test.valid) return 256;
  const INeuralProcessingUnit::ConvolutionId id = npu.keep_convolution(test.c);
  if (id == 0) return 256;
  std::vector<uint8_t> result(test.expected.size(), 0xEE);
  const bool ran = npu.run_convolution(id, test.input_view(), ArrayView<uint8_t>(result.data(), result.size()));
  npu.drop_convolution(id);
  return ran ? rknn_difference(result, test.expected) : 256;
}
RknnCase small_case(uint32_t seed) { return make_rknn_case("1x1", NpuConvolutionKind::Standard, 8, 8, 16, 32, 1, 1, 1, 1, 0, 0, 0, 0, seed); }
// Six jobs, one after the other: the device gives equal cores their turn, so every working core gets some. True if all results were right.
bool run_on_every_core(INeuralProcessingUnit& npu, uint32_t seed) {
  bool ok = true;
  for (uint32_t i = 0; i < 6; ++i) ok &= run_case(npu, small_case(seed * 16 + i)) <= 1;
  return ok;
}

// The unit's instance for one node of the bus, as DriverHost makes it (not started).
UniquePointer<driver::IDriverInstance> make_instance(const driver::DriverRegistry& registry, Rig& rig, const driver::PlatformDevice* node) {
  if (!node) return UniquePointer<driver::IDriverInstance>();
  const driver::DriverRegistry::Match match = registry.match_platform(*node, 0);
  if (!match) return UniquePointer<driver::IDriverInstance>();
  driver::DriverBindContext context;
  context.services = rig.services();
  context.services.platform = &rig.board.bus;
  context.platform_device = node;
  context.match_index = match.match_index;
  return match.description->create(context);
}

bool until_quiet(Rig& rig) {
  return eventually([&] {
    rig.board.time.advance(kAutosuspendUs);
    return rig.quiet();
  });
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Start, first use, idle power-down, the next use, stop: what reaches the CRU, the PMU, the QoS blocks and the firmware.
void test_own_power() {
  Rig rig;
  CHECK(rig.board.built && rig.quiet());
  const uint64_t heap_before = rig.board.arena.live_heap_allocations();
  driver::DriverRegistry registry;
  register_rknn(registry);
  {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
    CHECK(started.matched == 3 && started.started == 3 && host.count() == 3);
    driver::IDriverInstance* device = host.instance(0);
    CHECK(device && std::string(device->name()) == "Rockchip RKNN NPU");
    // The firmware's "npu" clock cannot be switched (Unsupported): the unit goes on and says so.
    CHECK(device && std::string(device->status()) == kRunning3);
    if (device) printf("  status: %s\n", device->status());
    // start() had each core up for its version and down again, one after the other; nothing is on afterwards.
    CHECK(rig.pmu.model.wrote_exactly(joined({pmu_on(0), pmu_off(0), pmu_on(1), pmu_off(1), pmu_on(2), pmu_off(2)})));
    // Core 0, in the document's order: the NPU domain and the firmware told; NPUTOP between its clocks, the firmware told, its bus out of idle; then
    // the core's aclk (parent first), hclk, pclk, and its resets released; back down: pclk, hclk, aclk, the bus idled, NPUTOP off, NPU off.
    CHECK(rig.log.in_order({"pmu w 0x14c 0x20000", "smc 0x82000003 0xff 0x14c 0x2 0x1", "cru w 0x874 0x10000", "cru w 0x878 0x20000", "pmu w 0x14c 0x80000",
                            "smc 0x82000003 0xff 0x14c 0x8 0x1", "pmu w 0x10c 0x20000", "cru w 0x874 0x10001", "cru w 0x878 0x20002",
                            "cru w 0x874 0x20000", "cru w 0x878 0x400000", "cru w 0x874 0x10000", "cru w 0x878 0x1000000", "cru w 0x874 0x100000",
                            "cru w 0xa78 0x400000", "cru w 0xa78 0x1000000",
                            "cru w 0x874 0x100010", "cru w 0x878 0x1000100", "cru w 0x874 0x10001", "cru w 0x878 0x400040", "cru w 0x874 0x20002",
                            "pmu w 0x10c 0x20002", "pmu w 0x14c 0x80008", "smc 0x82000003 0xff 0x14c 0x8 0x0", "pmu w 0x14c 0x20002", "smc 0x82000003 0xff 0x14c 0x2 0x0",
                            "pmu w 0x14c 0x20000"}));
    CHECK(rig.quiet() && rig.clean() && rig.board.resources.all_off());
    CHECK(rig.firmware_calls(0x2, 1) == 3 && rig.firmware_calls(0x2, 0) == 3 && rig.firmware_calls(0x8, 1) == 3 && rig.firmware_calls(0x10, 1) == 1 && rig.firmware_calls(0x20, 0) == 1);
    for (uint32_t c = 0; c < 3; ++c) CHECK(rig.board.core[c]->tasks_started() == 0 && rig.board.core[c]->resets() == 0);

    INeuralProcessingUnit* npu = host.neural_processing_unit();
    CHECK(npu && npu->quantized_in_hardware() && npu->compute_units() == 3);
    if (npu) {
      // --- First use: one job. The core it lands on gets its domains, its clocks and its resets; the others stay off.
      rig.clear_logs();
      CHECK(run_case(*npu, small_case(1)) <= 1 && tasks_started(rig.board) == 1);
      const uint32_t c = rig.board.core[0]->tasks_started() ? 0 : rig.board.core[1]->tasks_started() ? 1 : 2;
      const CorePlace& place = kPlace[c];
      CHECK(rig.pmu.model.wrote_exactly(pmu_on(c)));
      CHECK(rig.core_clocked(c) && !rig.cru.in_reset(place.reset_register, place.a_bit) && !rig.cru.in_reset(place.reset_register, place.h_bit));
      for (uint32_t other = 0; other < 3; ++other)
        if (other != c) CHECK(!rig.core_clocked(other) && (c == 0 ? !rig.pmu.on(kPlace[other].power_bit) : other == 0 || !rig.pmu.on(kPlace[other].power_bit)));
      // What it leaves in the QoS registers is kept over the power-down.
      for (uint32_t block = 0; block < 5; ++block) rig.qos[block].poke(0x08, 0x100 + block);
      // --- Idle for 50 ms: the clocks, then the domains, go; the firmware is told of each domain.
      CHECK(until_quiet(rig));
      CHECK(rig.pmu.model.wrote_exactly(joined({pmu_on(c), pmu_off(c)})));
      CHECK(rig.log.in_order({"pmu w 0x10c 0x20002", "pmu w 0x14c 0x80008", "smc 0x82000003 0xff 0x14c 0x8 0x0", "pmu w 0x14c 0x20002", "smc 0x82000003 0xff 0x14c 0x2 0x0"}));
      CHECK(!rig.core_on(0) && !rig.core_on(1) && !rig.core_on(2) && rig.clean());
      // --- The next use brings it back, QoS registers included (NPUTOP's three blocks; NPU1's or NPU2's with core 1 or 2).
      for (uint32_t block = 0; block < 5; ++block) rig.qos[block].poke(0x08, 0);
      rig.clear_logs();
      CHECK(run_on_every_core(*npu, 2));
      for (uint32_t core = 0; core < 3; ++core) CHECK(rig.board.core[core]->tasks_started() != 0 && rig.core_clocked(core));
      for (uint32_t block = 2; block < 5; ++block) CHECK(rig.qos[block].writes_to(0x08) == std::vector<uint64_t>{0x100 + block});
      if (c != 0) CHECK(rig.qos[c - 1].writes_to(0x08) == std::vector<uint64_t>{0x100 + (c - 1)});
      CHECK(rig.clean());
      // --- System sleep and wake.
      CHECK(host.suspend_all() == 3 && rig.quiet() && host.resume_all() == 3);
      CHECK(run_case(*npu, small_case(3)) <= 1 && !rig.quiet());
    }
  }   // (the host stops its instances while a core is still on)
  CHECK(rig.quiet() && rig.clean());
  for (const uint64_t bit : {0x2u, 0x8u, 0x10u, 0x20u}) CHECK(rig.firmware_calls(bit, 1) == rig.firmware_calls(bit, 0) && rig.firmware_calls(bit, 1) != 0);
  CHECK(rig.board.lines.total_attached() == 0 && rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap_before);
  CHECK(rig.board.resources.all_off() && rig.board.resources.unbalanced == 0);   // (the board's resource control was never asked)
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Power that does not come, and registers that are not there.
void test_power_failures() {
  driver::DriverRegistry registry;
  register_rknn(registry);
  // --- The PMU never reports the NPU domain on: no core comes up; start() says at which step, and everything it switched is off again.
  {
    Rig rig;
    const uint64_t heap_before = rig.board.arena.live_heap_allocations();
    rig.pmu.never_on = 0x02;
    {
      driver::DriverHost host(registry, rig.services());
      const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
      CHECK(started.matched == 3 && started.started == 0 && host.count() == 0 && host.neural_processing_unit() == nullptr);
    }
    CHECK(rig.quiet() && rig.cores_untouched() && rig.clean());
    CHECK(rig.board.lines.total_attached() == 0 && rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap_before);
    {
      UniquePointer<driver::IDriverInstance> device = make_instance(registry, rig, rig.board.node[0]);
      CHECK(device && !device->start());
      CHECK(device && std::string(device->status()) == "no core answers: no power (power domain: timed out)");
      if (device) printf("  status: %s\n", device->status());
      CHECK(device && device->neural_processing_unit() == nullptr);
      CHECK(rig.quiet() && rig.cores_untouched() && rig.clean() && rig.board.lines.total_attached() == 0 && rig.board.arena.live_device_allocations() == 0);
      // The PMU answers again: the same instance starts.
      rig.pmu.clear_switches();
      CHECK(device && device->start() && std::string(device->status()) == kRunning3);
      INeuralProcessingUnit* npu = device ? device->neural_processing_unit() : nullptr;
      CHECK(npu && run_case(*npu, small_case(10)) <= 1 && tasks_started(rig.board) == 1);
      if (device) device->stop();
      CHECK(device && std::string(device->status()) == "stopped" && rig.quiet() && rig.clean());
    }
    CHECK(rig.board.arena.live_heap_allocations() == heap_before);
  }
  // --- ... NPUTOP's bus never leaves idle: the same, one step further in.
  {
    Rig rig;
    rig.pmu.idle_stuck = 0x02;
    UniquePointer<driver::IDriverInstance> device = make_instance(registry, rig, rig.board.node[0]);
    CHECK(device && !device->start() && std::string(device->status()) == "no core answers: no power (power domain: timed out)");
    CHECK(rig.pmu.all_off() && rig.cru.all_gated() && rig.cores_untouched() && rig.clean());
  }
  // --- Only core 1's domain does not come on: the device runs on the other two.
  {
    Rig rig;
    rig.pmu.never_on = 0x10;
    {
      driver::DriverHost host(registry, rig.services());
      const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
      CHECK(started.matched == 3 && started.started == 3);
      CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: 2 of 3 cores, version 0x00010311, interrupts, npu clock left to the firmware");
      CHECK(rig.quiet() && rig.board.core[1]->accesses().empty());
      INeuralProcessingUnit* npu = host.neural_processing_unit();
      CHECK(npu && npu->compute_units() == 2 && run_on_every_core(*npu, 11));
      CHECK(rig.board.core[0]->tasks_started() != 0 && rig.board.core[2]->tasks_started() != 0 && rig.board.core[1]->tasks_started() == 0 && !rig.pmu.on(4));
    }
    CHECK(rig.quiet() && rig.clean());
  }
  // --- Memory runs out at the n-th allocation of start(), for every n until none fails: start() refuses with everything off again, or runs without
  // something it can do without (a thread); either way the instance then starts, works, and stops leaving nothing.
  {
    Rig rig;
    UniquePointer<driver::IDriverInstance> device = make_instance(registry, rig, rig.board.node[0]);
    CHECK(device);
    const uint64_t heap_before = rig.board.arena.live_heap_allocations();
    uint32_t refused = 0;
    bool reached = false;
    for (uint32_t n = 0; device && n < 400 && !reached; ++n) {
      rig.board.arena.fail_after(n);
      const bool started = device->start();
      void* const probe = rig.board.arena.allocate(16);   // (still allowed: no allocation of start() failed)
      rig.board.arena.clear_failures();
      reached = probe != nullptr;
      if (probe) rig.board.arena.deallocate(probe);
      if (!started) {
        ++refused;
        CHECK(!reached && device->neural_processing_unit() == nullptr && std::string(device->status()) == "out of memory");
        CHECK(rig.quiet() && rig.clean() && rig.board.lines.total_attached() == 0);
        CHECK(rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap_before);
        CHECK(device->start());
      }
      INeuralProcessingUnit* npu = device->neural_processing_unit();
      CHECK(npu && run_case(*npu, small_case(50 + n)) <= 1);
      device->stop();
      CHECK(rig.quiet() && rig.clean() && rig.board.lines.total_attached() == 0);
      CHECK(rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap_before);
    }
    printf("  start() on the unit's own power: %u attempts refused for memory\n", refused);
    CHECK(reached && refused >= 2);
  }
  // --- The CRU or the PMU is not there (no window lent, and no mapper): nothing is touched.
  for (const uint32_t range : {0u, 1u}) {
    Rig rig;
    const uint64_t heap_before = rig.board.arena.live_heap_allocations();
    rig.missing = 1u << range;
    {
      UniquePointer<driver::IDriverInstance> device = make_instance(registry, rig, rig.board.node[0]);
      CHECK(device && !device->start());
      CHECK(device && std::string(device->status()) == "no power: the clock and power controller registers could not be mapped");
      CHECK(device && device->neural_processing_unit() == nullptr);
      if (device) device->stop();
      // The light instances of the other nodes do not start without their device.
      UniquePointer<driver::IDriverInstance> light = make_instance(registry, rig, rig.board.node[1]);
      CHECK(light && !light->start());
    }
    CHECK(rig.power_accesses() == 0 && rig.cores_untouched() && rig.firmware.call_count() == 0);
    CHECK(rig.board.lines.total_attached() == 0 && rig.board.arena.live_device_allocations() == 0 && rig.board.arena.live_heap_allocations() == heap_before);
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
    CHECK(started.matched == 3 && started.started == 0 && host.count() == 0);
  }
  // --- A QoS block that is not there is neither saved nor restored; no firmware conduit: no call. Both run.
  {
    Rig rig;
    rig.missing = 1u << 2;   // NPU1's block
    rig.with_firmware = false;
    {
      driver::DriverHost host(registry, rig.services());
      const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
      CHECK(started.started == 3 && host.instance(0) && std::string(host.instance(0)->status()) == kRunning3);
      INeuralProcessingUnit* npu = host.neural_processing_unit();
      CHECK(npu && run_on_every_core(*npu, 12) && rig.board.core[1]->tasks_started() != 0);
      CHECK(until_quiet(rig));
      CHECK(npu && run_on_every_core(*npu, 13));
    }
    CHECK(rig.quiet() && rig.clean() && rig.firmware.call_count() == 0 && rig.qos[0].accesses().empty() && !rig.qos[1].accesses().empty());
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------------------------
// Three nodes, one device.
void test_nodes() {
  driver::DriverRegistry registry;
  register_rknn(registry);
  // --- Only cores 1 and 2 are enabled in the tree: core 1's node is the device, and the hardware indices stay 1 and 2 (NPU1, NPU2, their registers).
  {
    Rig rig(6);
    CHECK(rig.board.built && rig.board.node[0] && !rig.board.node[0]->enabled && rig.board.node[1] && rig.board.node[1]->enabled);
    {
      driver::DriverHost host(registry, rig.services());
      const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
      CHECK(started.matched == 2 && started.started == 2 && host.count() == 2);
      CHECK(host.instance(0) && std::string(host.instance(0)->name()) == "Rockchip RKNN NPU");
      CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: 2 of 2 cores, version 0x00010311, interrupts, npu clock left to the firmware");
      CHECK(host.instance(1) && std::string(host.instance(1)->name()) == "RKNN NPU core 2" && std::string(host.instance(1)->status()) == "core 2 of rknn");
      CHECK(host.instance(1) && host.instance(1)->neural_processing_unit() == nullptr);
      CHECK(rig.pmu.model.wrote_exactly(joined({pmu_on(1), pmu_off(1), pmu_on(2), pmu_off(2)})));
      INeuralProcessingUnit* npu = host.neural_processing_unit();
      CHECK(npu && npu->compute_units() == 2 && run_on_every_core(*npu, 20));
      CHECK(rig.board.core[1]->tasks_started() != 0 && rig.board.core[2]->tasks_started() != 0 && rig.core_clocked(1) && rig.core_clocked(2));
      // Core 0 has no driver: none of its registers, gates or resets was touched.
      CHECK(rig.board.core[0]->accesses().empty() && !rig.cru.gate_open(0x878, 6) && !rig.cru.gate_open(0x878, 8));
      for (const uint64_t write : rig.cru.model.writes_to(0x878)) CHECK(((write >> 16) & 0x140) == 0);   // (only NPUTOP's own clock is in that register besides)
      CHECK(rig.cru.model.writes_to(0xA78).empty());
    }
    CHECK(rig.quiet() && rig.clean() && rig.board.lines.total_attached() == 0 && rig.board.arena.live_device_allocations() == 0);
  }
  // --- Only core 2.
  {
    Rig rig(4);
    {
      driver::DriverHost host(registry, rig.services());
      const driver::DriverHost::Started started = host.start_platform_devices(rig.board.bus);
      CHECK(started.matched == 1 && started.started == 1);
      CHECK(host.instance(0) && std::string(host.instance(0)->status()) == "running: 1 of 1 cores, version 0x00010311, interrupts, npu clock left to the firmware");
      INeuralProcessingUnit* npu = host.neural_processing_unit();
      CHECK(npu && run_on_every_core(*npu, 21) && rig.board.core[2]->tasks_started() == 6 && rig.board.core[0]->accesses().empty() && rig.board.core[1]->accesses().empty());
    }
    CHECK(rig.quiet() && rig.clean());
  }
  // --- The order of starts and stops, by hand: a core node's instance starts only while its device runs, and has nothing to stop.
  {
    Rig rig;
    const uint64_t heap_before = rig.board.arena.live_heap_allocations();
    {
      UniquePointer<driver::IDriverInstance> light1 = make_instance(registry, rig, rig.board.node[1]);
      UniquePointer<driver::IDriverInstance> device = make_instance(registry, rig, rig.board.node[0]);
      UniquePointer<driver::IDriverInstance> light2 = make_instance(registry, rig, rig.board.node[2]);
      CHECK(device && light1 && light2);
      if (device && light1 && light2) {
        CHECK(std::string(light1->name()) == "RKNN NPU core 1" && std::string(light2->name()) == "RKNN NPU core 2" && std::string(device->name()) == "Rockchip RKNN NPU");
        CHECK(!light1->start() && rig.power_accesses() == 0 && rig.cores_untouched());   // before its device
        CHECK(device->start() && std::string(device->status()) == kRunning3);
        const uint64_t accesses = rig.power_accesses();
        CHECK(device->start() && rig.power_accesses() == accesses);                       // a second start changes nothing
        CHECK(light1->start() && light2->start());
        CHECK(light1->neural_processing_unit() == nullptr && light1->resource_control() == nullptr);
        INeuralProcessingUnit* npu = device->neural_processing_unit();
        CHECK(npu && run_on_every_core(*npu, 30) && !rig.quiet());
        // The device stops while the core nodes' instances are still there: all three cores go down with it.
        device->stop();
        CHECK(std::string(device->status()) == "stopped" && device->neural_processing_unit() == nullptr && rig.quiet() && rig.clean());
        CHECK(rig.board.lines.total_attached() == 0 && rig.board.arena.live_device_allocations() == 0);
        const uint64_t after_stop = rig.power_accesses();
        light1->stop();
        light2->stop();
        device->stop();
        CHECK(rig.power_accesses() == after_stop && std::string(light1->status()) == "core 1 of rknn");
        CHECK(!light1->start());   // its device is gone
        // And again.
        CHECK(device->start() && light1->start() && light2->start());
        npu = device->neural_processing_unit();
        CHECK(npu && run_case(*npu, small_case(31)) <= 1);
        light2->stop();
        light1->stop();
        CHECK(npu && run_case(*npu, small_case(32)) <= 1);   // (the core nodes' stops take nothing from the device)
      }
    }   // (dropped while running: the instance stops itself)
    CHECK(rig.quiet() && rig.clean() && rig.board.lines.total_attached() == 0 && rig.board.arena.live_device_allocations() == 0);
    CHECK(rig.board.arena.live_heap_allocations() == heap_before);
  }
  // --- A second bus: there is one RKNN device per machine, so its device does not start while the first runs, and touches nothing.
  {
    Rig first, second;
    UniquePointer<driver::IDriverInstance> device1 = make_instance(registry, first, first.board.node[0]);
    UniquePointer<driver::IDriverInstance> light1 = make_instance(registry, first, first.board.node[1]);
    UniquePointer<driver::IDriverInstance> device2 = make_instance(registry, second, second.board.node[0]);
    UniquePointer<driver::IDriverInstance> light2 = make_instance(registry, second, second.board.node[1]);
    CHECK(device1 && light1 && device2 && light2);
    if (device1 && light1 && device2 && light2) {
      CHECK(device1->start() && light1->start());
      CHECK(!device2->start() && std::string(device2->status()) == "another RKNN device is running" && device2->neural_processing_unit() == nullptr);
      CHECK(!light2->start() && second.power_accesses() == 0 && second.cores_untouched());
      {
        driver::DriverHost host(registry, second.services());
        const driver::DriverHost::Started started = host.start_platform_devices(second.board.bus);
        CHECK(started.matched == 3 && started.started == 0 && second.power_accesses() == 0);
      }
      INeuralProcessingUnit* npu = device1->neural_processing_unit();
      CHECK(npu && run_case(*npu, small_case(40)) <= 1);   // (the refused start took nothing from the first)
      device2->stop();                                     // (nor does the stop of an instance that never ran)
      CHECK(light1->start() && npu && run_case(*npu, small_case(41)) <= 1);
      device1->stop();
      CHECK(first.quiet() && first.clean());
      // Now the second bus's.
      CHECK(device2->start() && std::string(device2->status()) == kRunning3 && light2->start());
      CHECK(!light1->start() && !device1->start() && std::string(device1->status()) == "another RKNN device is running" && first.quiet());
      npu = device2->neural_processing_unit();
      CHECK(npu && run_case(*npu, small_case(42)) <= 1 && tasks_started(second.board) == 1);
      device2->stop();
      CHECK(second.quiet() && second.clean());
      CHECK(device1->start() && light1->start() && !light2->start());
      device1->stop();
      CHECK(first.quiet() && first.clean() && first.board.arena.live_device_allocations() == 0 && second.board.arena.live_device_allocations() == 0);
    }
  }
}

}  // namespace

int main() {
  const struct {
    const char* name;
    void (*run)();
  } tests[] = {{"own power", test_own_power}, {"power failures", test_power_failures}, {"nodes", test_nodes}};
  for (const auto& test : tests) {
    printf("%s\n", test.name);
    fflush(stdout);
    test.run();
  }
  if (g_failed) {
    printf("RknnRegistrationTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("RknnRegistrationTest: all passed\n");
  return 0;
}
