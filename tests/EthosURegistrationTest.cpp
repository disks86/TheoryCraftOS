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

// The Ethos-U unit through the driver registry (EthosURegistration, U2): the i.MX93 node ("fsl,imx93-npu", "arm,ethos-u65", reg, interrupt 178,
// clocks core/apb, power domain, an `sram` phandle to an mmio-sram node) and the Corstone-1000 node ("arm,corstone1000-ethos-u85", "arm,ethos-u85",
// reg 0x1400, no domain) started by a DriverHost on the boards of tests/FakeEthosUBoard.hpp, whose registers and SRAM window are lent through
// IRegisterSpaceSource; the status texts; the NPU offered and computing; suspend, resume and stop with nothing left on. Then every way start() fails
// (no reg, a short reg, a U85 behind a U65 compatible with a 4 KiB window, no window, no power, no device, a domain that will not come on), each
// leaving nothing on or attached; the SRAM problems that are not fatal; no resource control; no interrupt service; and the factory's refusals.
//
// Run: scripts/driver-unit-check.sh src/Hardware/NeuralProcessingUnit/Arm/EthosU --test EthosURegistrationTest
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeEthosUBoard.hpp"
#include "FakeEthosUCompute.hpp"
#include "FakeEthosUCpuUnit.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUNpu.hpp"
#include "Hardware/NeuralProcessingUnit/QuantizedOps.hpp"

using namespace hardware;
using namespace hardware::ethos_u;
using namespace drivertest;
using Kind = FakeEthosUNpu::Kind;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint32_t kSramPhandle = 0x41;

uint32_t bits_of(float f) {
  uint32_t b;
  memcpy(&b, &f, 4);
  return b;
}

std::vector<uint8_t> be32(uint32_t value) {
  return {static_cast<uint8_t>(value >> 24), static_cast<uint8_t>(value >> 16), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(value)};
}

bool starts_with(const char* text, const char* prefix) { return text && strncmp(text, prefix, strlen(prefix)) == 0; }
bool contains(const char* text, const char* part) { return text && strstr(text, part) != nullptr; }

// A board, its devicetree, and what a DriverHost is given.
struct Rig {
  struct Options {
    Kind kind = Kind::U65;
    bool sram = true;
    bool domain = true;
    uint64_t reg_bytes = 0;            // 0: the document's (4)
    bool soc_compatible = true;        // the SoC compatible first, the generic one second (1.2)
    uint32_t sram_property = kSramPhandle;
    bool sram_window = true;           // the SRAM's window is lent
    bool npu_window = true;            // the NPU's window is lent
    bool resources = true;
    bool interrupts = true;
  };

  explicit Rig(const Options& o) : options(o), board(o.kind, o.domain), source_(*this) {
    board.npu.compute = &model;
    const bool u85 = o.kind == Kind::U85;
    npu_base = u85 ? 0x1a050000 : 0x4a900000;
    FakePlatformBus::Device node = board.device;   // (name, reg, interrupt, clocks and domain as the board describes them)
    node.compatible_count = 0;
    const char* soc = u85 ? "arm,corstone1000-ethos-u85" : "fsl,imx93-npu";
    const char* generic = u85 ? "arm,ethos-u85" : "arm,ethos-u65";
    if (o.soc_compatible) (void)node.compatible[node.compatible_count++].assign(soc);
    (void)node.compatible[node.compatible_count++].assign(generic);
    if (o.reg_bytes) node.ranges[0].bytes = o.reg_bytes;
    npu_index = bus.add(node);
    if (o.sram) {
      FakePlatformBus::Device sram = FakePlatformBus::make("sram@20480000", "mmio-sram");
      sram.phandle = kSramPhandle;
      FakePlatformBus::add_range(sram, "", FakeEthosUBoard::kSramBase, FakeEthosUBoard::kSramBytes);
      (void)bus.add(sram);
      bus.set_property(npu_index, "sram", be32(o.sram_property));
    }
  }
  ~Rig() { board.npu.compute = nullptr; }

  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &board.arena;
    s.register_spaces = &source_;
    s.time = &board.time;
    s.interrupts = options.interrupts ? &board.lines : nullptr;
    s.resources = options.resources ? &board.resources : nullptr;
    return s;
  }
  // After the device has been switched off: nothing on, nothing left attached, the calls balanced, no rule of the model broken.
  bool quiet() {
    const bool ok = outside == 0 && board.resources.all_off() && board.resources.unbalanced == 0 && board.lines.total_attached() == 0 && board.npu.violations().empty();
    if (!ok) {
      for (const std::string& v : board.npu.violations()) printf("  npu: %s\n", v.c_str());
    }
    return ok;
  }

  Options options;
  FakeEthosUBoard board;
  FakeEthosUCompute model;
  FakePlatformBus bus;
  uint32_t npu_index = 0;
  uint64_t npu_base = 0;
  uint32_t outside = 0;   // accesses past the end of the NPU's window

 private:
  // The NPU's window as long as `reg` says (a real mapping ends there): an access past it is counted, not passed on.
  class Window final : public driver::IRegisterSpace {
   public:
    explicit Window(Rig& rig) : rig_(rig) {}
    uint64_t read(uint64_t offset, uint8_t bytes) override {
      if (offset + bytes > bytes_) return ++rig_.outside, ~uint64_t{0};
      return rig_.board.npu.registers().read(offset, bytes);
    }
    void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
      if (offset + bytes > bytes_) {
        ++rig_.outside;
        return;
      }
      rig_.board.npu.registers().write(offset, bytes, value);
    }
    uint64_t length() const override { return bytes_; }
    uint64_t bytes_ = 0;

   private:
    Rig& rig_;
  };
  class Source final : public driver::IRegisterSpaceSource {
   public:
    explicit Source(Rig& rig) : rig_(rig), window_(rig) {}
    driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
      if (physical == rig_.npu_base && rig_.options.npu_window && bytes <= rig_.board.npu.registers().length()) {
        window_.bytes_ = bytes;
        return &window_;
      }
      if (physical == FakeEthosUBoard::kSramBase && rig_.options.sram_window && bytes <= FakeEthosUBoard::kSramBytes) return &rig_.board.sram_window;
      return nullptr;
    }

   private:
    Rig& rig_;
    Window window_;
  };
  Source source_;
};

// An addition through the offered NPU, checked against the reference.
bool add_works(INeuralProcessingUnit& npu) {
  const uint32_t n = 500;
  std::vector<uint8_t> a(n), b(n), want(n), got(n);
  for (uint32_t i = 0; i < n; ++i) {
    a[i] = uint8_t(i * 7);
    b[i] = uint8_t(i * 13 + 5);
  }
  const NpuQuantization qa{bits_of(0.02f), 128}, qb{bits_of(0.05f), 100}, qo{bits_of(0.06f), 120};
  if (!quantized::add(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(want.data(), n), qo)) return false;
  if (!npu.add_quantized(ArrayView<const uint8_t>(a.data(), n), qa, ArrayView<const uint8_t>(b.data(), n), qb, ArrayView<uint8_t>(got.data(), n), qo)) return false;
  for (uint32_t i = 0; i < n; ++i) {
    const int d = int(got[i]) - int(want[i]);
    if (d > 1 || d < -1) return false;
  }
  return true;
}

// A start through the registry's factory, without a host, so that a failing instance's status can be read: the status, or "" if no unit matched or
// the factory refused.
std::string start_alone(const driver::DriverRegistry& registry, Rig& rig, driver::DriverServices services, bool* started) {
  *started = false;
  const driver::PlatformDevice* node = rig.bus.device(rig.npu_index);
  const driver::DriverRegistry::Match match = registry.match_platform(*node, 0);
  if (!match.description) return "";
  driver::DriverBindContext context;
  context.services = services;
  context.services.platform = &rig.bus;
  context.platform_device = node;
  context.match_index = match.match_index;
  UniquePointer<driver::IDriverInstance> instance = match.description->create(context);
  if (!instance) return "";
  *started = instance->start();
  const std::string status = instance->status();
  instance->stop();
  return status;
}

void test_imx93() {
  driver::DriverRegistry registry;
  register_ethos_u(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* description = registry.by_name("ethos-u");
  CHECK(description && description->kind == driver::DriverKind::NeuralProcessingUnit && description->compatible.size() == 4);
  Rig rig(Rig::Options{});
  FakeEthosUCpuUnit cpu;
  {
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started started = host.start_platform_devices(rig.bus);
    CHECK(started.matched == 1 && started.started == 1 && host.count() == 1);
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance && strcmp(instance->name(), "Arm Ethos-U NPU") == 0);
    const char* status = instance ? instance->status() : "";
    printf("  i.MX93: %s\n", status);
    CHECK(starts_with(status, "running: Ethos-U65 arch v1.0.6, rev r0p0, cmd stream ver0, 256 MACs, 96 KB SRAM, "));
    CHECK(contains(status, ", interrupts") && !contains(status, "firmware") && !contains(status, "no sram"));
    CHECK(rig.board.log.contains("sram zeroed"));   // 7.2 step 6: the pool was bound before the reset
    INeuralProcessingUnit* npu = host.neural_processing_unit();
    CHECK(npu && npu == instance->neural_processing_unit() && host.neural_processing_unit(1) == nullptr);
    if (npu) {
      rig.board.npu.compute_macs = 256;
      rig.board.npu.compute_shram_bytes = 48 * 1024;
      CHECK(npu->quantized_in_hardware() && !npu->computes_in_hardware() && npu->memory_bytes() == FakeEthosUBoard::kSramBytes);
      npu->set_fallback(&cpu);
      const uint32_t computed = rig.board.npu.computed();
      CHECK(add_works(*npu));
      CHECK(rig.board.npu.computed() == computed + 1 && cpu.additions == 0);
      // System sleep: suspended (powered down), resumed, and it computes again.
      CHECK(host.suspend_all() == 1);
      CHECK(strcmp(instance->status(), "suspended") == 0 && rig.board.resources.all_off());
      CHECK(host.resume_all() == 1 && strcmp(instance->status(), "running: resumed") == 0);
      CHECK(add_works(*npu) && rig.board.npu.computed() == computed + 2);
    }
    host.stop_all();
    CHECK(host.count() == 0 || host.instance(0) == nullptr || host.instance(0)->neural_processing_unit() == nullptr);
  }
  CHECK(rig.quiet());
  CHECK(rig.model.notes.empty());
}

void test_corstone() {
  driver::DriverRegistry registry;
  register_ethos_u(registry);
  Rig::Options o;
  o.kind = Kind::U85;
  o.domain = false;
  Rig rig(o);
  driver::DriverHost host(registry, rig.services());
  CHECK(host.start_platform_devices(rig.bus).started == 1);
  driver::IDriverInstance* instance = host.instance(0);
  const char* status = instance ? instance->status() : "";
  printf("  Corstone-1000: %s\n", status);
  CHECK(starts_with(status, "running: Ethos-U85 arch v2.0.0, rev r0p0, ") && contains(status, " 256 MACs, 96 KB SRAM, ") && contains(status, ", interrupts"));
  INeuralProcessingUnit* npu = host.neural_processing_unit();
  CHECK(npu != nullptr);
  if (npu) {
    rig.board.npu.compute_macs = 256;
    CHECK(add_works(*npu));
  }
  host.stop_all();
  CHECK(rig.quiet());
}

// Only the generic compatible, as a tree for a board without a SoC compatible may have it.
void test_generic_only() {
  driver::DriverRegistry registry;
  register_ethos_u(registry);
  Rig::Options o;
  o.soc_compatible = false;
  o.sram = false;
  Rig rig(o);
  driver::DriverHost host(registry, rig.services());
  CHECK(host.start_platform_devices(rig.bus).started == 1);
  const char* status = host.instance(0) ? host.instance(0)->status() : "";
  CHECK(contains(status, " 256 MACs, 0 KB SRAM, ") && !contains(status, "no sram"));   // no property: no SRAM, and nothing to say about it
  CHECK(host.neural_processing_unit() && host.neural_processing_unit()->memory_bytes() == 0);
  host.stop_all();
  CHECK(rig.quiet());
}

void test_failures() {
  driver::DriverRegistry registry;
  register_ethos_u(registry);
  bool started = false;
  {
    Rig::Options o;
    o.reg_bytes = 0x800;
    Rig rig(o);
    CHECK(start_alone(registry, rig, rig.services(), &started) == "no registers: reg is shorter than the register block" && !started);
    CHECK(rig.quiet() && rig.board.npu.registers().accesses().empty());
  }
  {
    // The Corstone node with the i.MX93's 4 KiB reg: refused before the NPU is touched.
    Rig::Options o;
    o.kind = Kind::U85;
    o.domain = false;
    o.reg_bytes = 0x1000;
    Rig rig(o);
    CHECK(start_alone(registry, rig, rig.services(), &started) == "no registers: reg is shorter than the register block" && !started);
    CHECK(rig.quiet() && rig.board.npu.registers().accesses().empty());
  }
  {
    // A U85 behind a U65 compatible with a 4 KiB window: found out from ID/CONFIG, refused before the PMU (at +0x1000) is read.
    Rig::Options o;
    o.kind = Kind::U85;
    o.domain = false;
    o.reg_bytes = 0x1000;
    Rig rig(o);
    FakePlatformBus::Device& node = rig.bus.at(rig.npu_index);
    node.compatible_count = 0;
    (void)node.compatible[node.compatible_count++].assign("arm,ethos-u65");
    CHECK(start_alone(registry, rig, rig.services(), &started) == "no device: register window shorter than the register block" && !started);
    CHECK(rig.quiet());
    CHECK(rig.outside == 0);
  }
  {
    Rig::Options o;
    o.npu_window = false;
    Rig rig(o);
    CHECK(start_alone(registry, rig, rig.services(), &started) == "no registers: the window could not be mapped" && !started);
    CHECK(rig.quiet());
  }
  {
    Rig::Options o;
    o.sram = false;
    Rig rig(o);
    rig.bus.at(rig.npu_index).range_count = 0;
    CHECK(start_alone(registry, rig, rig.services(), &started) == "no registers: the node has no reg" && !started);
  }
  {
    // The power domain refuses.
    Rig rig(Rig::Options{});
    rig.board.resources.fail("power_on", "", driver::ResourceStatus::Failed);
    const std::string status = start_alone(registry, rig, rig.services(), &started);
    CHECK(!started && status == "no power: power domain: failed");
    CHECK(rig.quiet());
  }
  {
    // A clock refuses.
    Rig rig(Rig::Options{});
    rig.board.resources.fail("clock_enable", "apb", driver::ResourceStatus::Timeout);
    const std::string status = start_alone(registry, rig, rig.services(), &started);
    CHECK(!started && status == "no power: apb clock: timed out");
    CHECK(rig.quiet());
  }
  {
    // Powered, but nothing answers.
    Rig rig(Rig::Options{});
    rig.board.set_absent(true);
    CHECK(start_alone(registry, rig, rig.services(), &started) == "no device: no answer" && !started);
    CHECK(rig.quiet());
  }
  {
    // Through a host: the failed instance is dropped, nothing is offered.
    Rig rig(Rig::Options{});
    rig.board.set_absent(true);
    driver::DriverHost host(registry, rig.services());
    const driver::DriverHost::Started s = host.start_platform_devices(rig.bus);
    CHECK(s.matched == 1 && s.started == 0 && host.count() == 0 && host.neural_processing_unit() == nullptr);
    CHECK(rig.quiet());
  }
  {
    // A disabled node is not touched.
    Rig rig(Rig::Options{});
    rig.bus.at(rig.npu_index).enabled = false;
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 0 && rig.board.npu.registers().accesses().empty());
  }
  {
    // The factory: what the unit cannot do without.
    Rig rig(Rig::Options{});
    driver::DriverServices s = rig.services();
    s.allocator = nullptr;
    CHECK(start_alone(registry, rig, s, &started).empty());
    s = rig.services();
    s.time = nullptr;
    CHECK(start_alone(registry, rig, s, &started).empty());
    s = rig.services();
    s.register_spaces = nullptr;
    s.registers = nullptr;
    CHECK(start_alone(registry, rig, s, &started).empty());
    CHECK(rig.quiet());
  }
}

void test_sram_problems() {
  driver::DriverRegistry registry;
  register_ethos_u(registry);
  bool started = false;
  {
    // The phandle names no node: the NPU runs without SRAM, and says why.
    Rig::Options o;
    o.sram_property = 0x99;
    Rig rig(o);
    const std::string status = start_alone(registry, rig, rig.services(), &started);
    CHECK(started && contains(status.c_str(), " 0 KB SRAM, ") && contains(status.c_str(), ", no sram: ") && contains(status.c_str(), memory_error_name(MemoryError::NoNode)));
    CHECK(rig.quiet());
  }
  {
    // The pool's window is not there.
    Rig::Options o;
    o.sram_window = false;
    Rig rig(o);
    const std::string status = start_alone(registry, rig, rig.services(), &started);
    CHECK(started && contains(status.c_str(), " 0 KB SRAM, ") && contains(status.c_str(), ", no sram: its window could not be mapped"));
    CHECK(!rig.board.log.contains("sram zeroed"));
    CHECK(rig.quiet());
  }
}

void test_without_services() {
  driver::DriverRegistry registry;
  register_ethos_u(registry);
  {
    // No resource control: the clocks and the domain as the firmware left them (on).
    Rig::Options o;
    o.resources = false;
    Rig rig(o);
    rig.board.npu.set_dead(false);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 1);
    const char* status = host.instance(0) ? host.instance(0)->status() : "";
    CHECK(contains(status, ", interrupts, clocks left to the firmware"));
    CHECK(host.neural_processing_unit() && add_works(*host.neural_processing_unit()));
    host.stop_all();
    CHECK(!rig.board.log.contains("clock_enable"));
  }
  {
    // No interrupt service: polled.
    Rig::Options o;
    o.interrupts = false;
    Rig rig(o);
    driver::DriverHost host(registry, rig.services());
    CHECK(host.start_platform_devices(rig.bus).started == 1);
    const char* status = host.instance(0) ? host.instance(0)->status() : "";
    CHECK(contains(status, ", polled") && !contains(status, ", interrupts"));
    CHECK(host.neural_processing_unit() && add_works(*host.neural_processing_unit()));
    host.stop_all();
    CHECK(rig.quiet());
  }
}

}  // namespace

int main() {
  test_imx93();
  test_corstone();
  test_generic_only();
  test_failures();
  test_sram_problems();
  test_without_services();
  if (g_failed) {
    printf("EthosURegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("EthosURegistrationTest: all passed\n");
  return 0;
}
