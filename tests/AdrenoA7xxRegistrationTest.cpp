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

// The registration of the Adreno A7xx unit through the registry and the host, on the SM8550 and QCM2290 trees of tests/FakeAdrenoA7xxTree.hpp
// (a real FdtPlatformBus, the blob in a UEFI configuration table, every window lent by an IRegisterSpaceSource): the factory takes A7xx nodes
// only, a refused chip and a broken board fail start() with their reason, and on a machine without the system SMMU's context banks (R1)
// start() fails with that reason after reading the board, leaving every window unwritten and nothing powered.
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <memory>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA7xxTree.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxRegistration.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a7xx;
using drivertest::AdrenoA7xxTree;
using drivertest::AdrenoA7xxTreeOptions;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// Lends a register model for every range the unit opens, and remembers them.
class Windows final : public driver::IRegisterSpaceSource {
 public:
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    auto& slot = models_[physical];
    if (!slot) slot = std::make_unique<drivertest::RegisterModel>("window", bytes);
    return slot.get();
  }
  bool opened(uint64_t physical) const { return models_.count(physical) != 0; }
  bool untouched() const {
    for (const auto& [base, model] : models_)
      if (!model->writes().empty()) return false;
    return true;
  }
  size_t count() const { return models_.size(); }

 private:
  std::map<uint64_t, std::unique_ptr<drivertest::RegisterModel>> models_;
};

struct Machine {
  std::vector<uint8_t> blob;
  drivertest::DmaArena arena;
  driver::FdtPlatformBus bus{arena};
  drivertest::FakeDriverTime time;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  drivertest::FakeInterruptLines lines;
  Windows windows;
  efi::ConfigurationTable entry{};
  efi::SystemTable st{};
  driver::DriverRegistry registry;
  driver::DriverServices services;

  explicit Machine(const AdrenoA7xxTreeOptions& options) : blob(AdrenoA7xxTree::build(options)) {
    if (!bus.build(ConstByteView(blob.data(), blob.size()))) printf("tree does not build\n");
    entry.vendor_guid = {0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};
    entry.vendor_table = blob.data();
    st.configuration_table = &entry;
    st.number_of_table_entries = 1;
    register_adreno_a7xx(registry);
    services.allocator = &arena;
    services.register_spaces = &windows;
    services.time = &time;
    services.interrupts = &lines;
    services.resources = &resources;
    services.platform = &bus;
    services.system_table = &st;
  }
  const driver::PlatformDevice* gpu() const { return bus.find_compatible("qcom,adreno"); }
  UniquePointer<driver::IDriverInstance> create() {
    const driver::DriverDescription* d = registry.by_name("adreno-a7xx");
    driver::DriverBindContext context;
    context.services = services;
    context.platform_device = gpu();
    return d && context.platform_device ? d->create(context) : UniquePointer<driver::IDriverInstance>();
  }
};

AdrenoA7xxTreeOptions a702() {
  AdrenoA7xxTreeOptions o;
  o.a702 = true;
  o.gpu_compatible = "qcom,adreno-07000200";
  return o;
}

void test_registered() {
  Machine m({});
  const driver::DriverDescription* d = m.registry.by_name("adreno-a7xx");
  CHECK(d && d->kind == driver::DriverKind::Gpu && d->create);
  CHECK(d && d->compatible.size() == 1 && d->compatible[0].equals("qcom,adreno"));
  CHECK(m.gpu() && m.registry.match_platform(*m.gpu(), 0).description == d);
}

void test_no_context_bank() {
  for (const bool small : {false, true}) {
    Machine m(small ? a702() : AdrenoA7xxTreeOptions{});
    UniquePointer<driver::IDriverInstance> instance = m.create();
    CHECK(instance);
    if (!instance) continue;
    CHECK(StringView(instance->name()).equals(small ? "A702" : "A740"));
    CHECK(!instance->start());
    CHECK(StringView(instance->status()).equals(device_error_name(DeviceError::NoContextBank)));
    CHECK(instance->graphics_device() == nullptr);   // no 3D device without a running GPU
    // The board was read and the windows opened (gpu, gmu, and on the A740 rscc, pdc, cx_mem, plus the QFPROM), nothing written.
    CHECK(m.windows.opened(small ? 0x05900000 : AdrenoA7xxTree::kGpuBase));
    CHECK(m.windows.opened(small ? 0x0596a000 : AdrenoA7xxTree::kGmuBase));
    if (!small) CHECK(m.windows.opened(AdrenoA7xxTree::kRscc) && m.windows.opened(AdrenoA7xxTree::kCxMem));
    CHECK(m.windows.untouched());
    CHECK(m.resources.all_off() && m.lines.total_attached() == 0);
    CHECK(!instance->probe() && !instance->shader_backend());
    instance->stop();
  }
  // Through the host: matched, not started.
  Machine m({});
  driver::DriverHost host(m.registry, m.services);
  const driver::DriverHost::Started started = host.start_platform_devices(m.bus);
  CHECK(started.matched == 1 && started.started == 0 && host.count() == 0);
  CHECK(m.windows.untouched() && m.lines.total_attached() == 0);
}

void test_other_nodes() {
  {
    // An A6xx chip id: the factory leaves the node to the next unit.
    AdrenoA7xxTreeOptions o;
    o.gpu_compatible = "qcom,adreno-06030001";
    Machine m(o);
    CHECK(!m.create());
  }
  {
    // A refused A7xx-family chip: an instance whose start() names the reason.
    AdrenoA7xxTreeOptions o;
    o.gpu_compatible = "qcom,adreno-43020000";
    Machine m(o);
    UniquePointer<driver::IDriverInstance> instance = m.create();
    CHECK(instance && !instance->start());
    CHECK(instance && StringView(instance->status()).equals(refused_chips()[1].reason));
    CHECK(m.windows.count() == 0);
  }
  {
    // No device tree in the configuration table.
    Machine m({});
    m.st.number_of_table_entries = 0;
    UniquePointer<driver::IDriverInstance> instance = m.create();
    CHECK(instance && !instance->start() && StringView(instance->status()).equals("no device tree"));
  }
  {
    // A board the unit cannot use: read_board()'s reason.
    AdrenoA7xxTreeOptions o;
    o.rscc = false;
    Machine m(o);
    UniquePointer<driver::IDriverInstance> instance = m.create();
    CHECK(instance && !instance->start() && StringView(instance->status()).equals(board_error_name(BoardError::NoRsccWindow)));
    CHECK(m.windows.count() == 0);
  }
  {
    // Services the factory needs.
    Machine m({});
    m.services.platform = nullptr;
    CHECK(!m.create());
    Machine n({});
    n.services.allocator = nullptr;
    CHECK(!n.create());
  }
  {
    // Neither lent nor mappable windows.
    Machine m({});
    m.services.register_spaces = nullptr;
    UniquePointer<driver::IDriverInstance> instance = m.create();
    CHECK(instance && !instance->start() && StringView(instance->status()).equals("GPU or GMU window not mappable"));
  }
}

// The compiler a running instance offers (shader_backend()): one for every chip of the catalog, compiling a program; none for an unknown
// chip or without memory.
class NoMemory final : public allocators::IAllocator {
 public:
  void* allocate(uint64_t) override { return nullptr; }
  void* allocate_aligned(uint64_t, uint64_t) override { return nullptr; }
  void deallocate(void*) override {}
};

void test_shader_backend() {
  drivertest::DmaArena arena;
  const char* kVertex =
      "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL TEMP[0]\n"
      "  0: ADD TEMP[0], IN[0], IN[1]\n  1: MOV OUT[0], TEMP[0]\n  2: MOV OUT[1], IN[1]\n  3: END\n";
  for (const ChipConfig& chip : chip_table()) {
    UniquePointer<adreno_ir3::AdrenoIr3ShaderBackend> backend = make_shader_backend(arena, chip.chip_id);
    CHECK(backend);
    if (!backend) continue;
    const StringView name(backend->name());
    CHECK(name.equals(has_bv_pipe(chip) ? "ir3 a7xx" : "ir3 a6xx"));
    CHECK(backend->supports(gpu::ShaderBackendStage::Vertex) && backend->supports(gpu::ShaderBackendStage::Fragment));
    gpu::ShaderSource source;
    source.stage = gpu::ShaderBackendStage::Vertex;
    source.text = StringView(kVertex);
    gpu::ShaderBinary binary(arena);
    CHECK(backend->compile(source, gpu::ShaderOptions(), binary) == gpu::ShaderError::None);
    CHECK(binary.code.size() >= 8 && binary.code.size() % 8 == 0);
  }
  CHECK(!make_shader_backend(arena, 0x12345678));
  NoMemory none;
  CHECK(!make_shader_backend(none, 0x43050a01));
}

}  // namespace

int main() {
  test_registered();
  test_no_context_bank();
  test_other_nodes();
  test_shader_backend();
  if (g_failed) {
    printf("AdrenoA7xxRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA7xxRegistrationTest: all passed\n");
  return 0;
}
