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

// The AdrenoA6xx unit through the driver registry (AdrenoA6xxRegistration; docs/Hardware/DriverArchitecture.md 3.14, docs/Hardware/Qualcomm/
// AdrenoA6xx.md 7.1, 9.1, 15.2, 15.7, 17, 18), on a board of an SM6115 (A610 behind a GMU wrapper) built from fakes: the device tree on
// FakePlatformBus (root, the GPU's SMMU, the wrapper node, the GPU node), register models lent through IRegisterSpaceSource (GPU block, wrapper
// window, SMMU with its IDR1), the resource-control fake (the core clock's rate), the interrupt-line fake, the A6xx CP model and DmaArena memory.
// - the description matches "qcom,adreno"; the factory declines another generation and nodes without a chip id, and builds an instance for an A6xx
//   node that is wrong in another way (its start names the reason);
// - start: the SMMU bank located from IDR1 and programmed (TTBR1 = the kernel table), the wrapper power order, hw_init with CP_ME_INIT consumed,
//   the interrupt line attached (or refused: polled), status, probe() (no VRAM, no temperature), the section 17 parameters;
// - a submit runs to its fence, suspend leaves every resource off, resume brings it back, stop leaves nothing on and no memory held;
// - start failures: no firmware, a resource refused, no core clock rate, a GMU part (H2), a missing SMMU, a bad node; and memory running out at
//   every allocation index, each with nothing left on or allocated;
// - the SMMU layout arithmetic (4 KiB and 64 KiB pages, a bank beyond NUMCB, a short window);
// - the DriverHost path: the registry finds the unit, a start that fails is counted and leaves nothing on.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA6xxGpu.hpp"
#include "FdtBuilder.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegistration.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::adreno_a6xx;
using namespace hardware::adreno_a6xx::reg::gpu;
using driver::PlatformReferenceKind;
using driver::ResourceStatus;
using drivertest::FakePlatformBus;
using drivertest::FdtBuilder;
using drivertest::RegisterModel;
namespace op = hardware::adreno_cs::op;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t W(uint32_t reg) { return uint64_t{reg} * 4; }
std::vector<uint8_t> be32(uint32_t v) { return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; }

constexpr uint64_t kGpuBase = 0x05900000, kGmuBase = 0x0596a000, kSmmuBase = 0x059a0000;
constexpr uint64_t kSmmuBytes = 0x20000;
constexpr uint32_t kIdr1 = (3u << 28) | 8;   // 4 KiB pages, NUMPAGE 16 (banks from 0x10000), 8 banks
constexpr uint32_t kLine = 177 + 32;
constexpr uint64_t kCoreHz = 950'000'000;

class Windows final : public driver::IRegisterSpaceSource {
 public:
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    const auto found = spaces.find(physical);
    if (found == spaces.end() || found->second->length() < bytes) return nullptr;
    return found->second;
  }
  std::map<uint64_t, driver::IRegisterSpace*> spaces;
};

struct Board {
  RegisterModel gpu{"gpu", 0x40000};
  RegisterModel gmu{"gmu", 0x30000};
  RegisterModel smmu{"smmu", kSmmuBytes};
  Windows windows;
  drivertest::FakeDriverTime time;
  drivertest::EventLog log;
  drivertest::FakeResourceControl resources{log};
  drivertest::FakeInterruptLines lines;
  drivertest::DmaArena arena;
  drivertest::FakeA6xxFirmwareSource files;
  FakePlatformBus bus;
  uint32_t gpu_index = 0, gmu_index = 0, smmu_index = 0;
  AdrenoA6xxInstance* instance = nullptr;   // the instance the CP model follows
  std::vector<uint8_t> tree;                // handed to the instance by create() when not empty (the `speed_bin` cell, 7.1 step 2)
  std::unique_ptr<drivertest::FakeAdrenoA6xxCp> cp;

  // An SM6115 by default: `gpu_compatible` and the wrapper node can be changed for the other cases.
  explicit Board(const char* soc = "qcom,sm6115", const char* gpu_compatible = "qcom,adreno-610.0",
                 const char* gmu_compatible = "qcom,adreno-gmu-wrapper", bool with_smmu = true) {
    FakePlatformBus::Device root = FakePlatformBus::make("", "vendor,board");
    root.compatible[1].assign(soc);
    root.compatible_count = 2;
    bus.add(root);
    if (with_smmu) {
      FakePlatformBus::Device s = FakePlatformBus::make("iommu@59a0000", "qcom,adreno-smmu");
      s.compatible[1].assign("qcom,smmu-v2");
      s.compatible_count = 2;
      s.phandle = 0x30;
      FakePlatformBus::add_range(s, "", kSmmuBase, kSmmuBytes);
      smmu_index = bus.add(s);
    }
    FakePlatformBus::Device g = FakePlatformBus::make("gmu@596a000", gmu_compatible);
    g.phandle = 0x20;
    FakePlatformBus::add_range(g, "gmu", kGmuBase, 0x30000);
    FakePlatformBus::add_reference(g, PlatformReferenceKind::Clock, "gmu", 0x40);
    FakePlatformBus::add_reference(g, PlatformReferenceKind::PowerDomain, "cx", 0x41);
    FakePlatformBus::add_reference(g, PlatformReferenceKind::PowerDomain, "gx", 0x41);
    gmu_index = bus.add(g);
    FakePlatformBus::Device d = FakePlatformBus::make("gpu@5900000", gpu_compatible);
    d.compatible[1].assign("qcom,adreno");
    d.compatible_count = 2;
    FakePlatformBus::add_range(d, "kgsl_3d0_reg_memory", kGpuBase, 0x40000);
    FakePlatformBus::add_interrupt(d, "", kLine);
    FakePlatformBus::add_reference(d, PlatformReferenceKind::Iommu, "", 0x30, {0});
    for (const char* clock : {"core", "iface", "mem_iface", "alt_mem_iface", "gmu", "xo"})
      FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, clock, 0x40);
    gpu_index = bus.add(d);
    bus.set_property(gpu_index, "qcom,gmu", be32(0x20));
    resources.set_rate(bus.at(gpu_index), "core", kCoreHz);

    windows.spaces[kGpuBase] = &gpu;
    windows.spaces[kGmuBase] = &gmu;
    windows.spaces[kSmmuBase] = &smmu;
    smmu.poke(smmu::kIdr1, kIdr1);
    files.files["qcom/a630_sqe.fw"] = drivertest::sqe_image(0x016ee207);
    // 15.5: the halt acknowledges follow the requests.
    gpu.define(W(kRbbmGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(kRbbmGbifHaltAck), v & 1); });
    gpu.define(W(kGbifHalt)).on_write([this](uint64_t v) { gpu.poke(W(kGbifHaltAck), v & 3); });
    cp = std::make_unique<drivertest::FakeAdrenoA6xxCp>(
        gpu,
        [this]() -> adreno_cs::Ring* {
          AdrenoA6xxGpu* g = instance ? instance->gpu() : nullptr;
          return g && g->ring_memory().ready() ? &g->ring_memory().ring() : nullptr;
        },
        [this]() -> adreno_cs::Memptrs* {
          AdrenoA6xxGpu* g = instance ? instance->gpu() : nullptr;
          return g && g->ring_memory().ready() ? &g->ring_memory().memptrs() : nullptr;
        },
        false);
  }

  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &windows;
    s.time = &time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.firmware = &files;
    s.platform = &bus;
    return s;
  }
  driver::DriverBindContext context() {
    driver::DriverBindContext c;
    c.services = services();
    c.platform_device = &bus.at(gpu_index);
    return c;
  }
  // Builds the instance through the factory and keeps it for the CP model.
  UniquePointer<driver::IDriverInstance> create() {
    UniquePointer<driver::IDriverInstance> made = create_adreno_a6xx(context());
    instance = static_cast<AdrenoA6xxInstance*>(made.get());
    if (instance && !tree.empty()) instance->use_device_tree(ConstByteView(tree.data(), tree.size()));
    return made;
  }
  const driver::PlatformDevice& gpu_node() { return bus.at(gpu_index); }
  const driver::PlatformDevice& gmu_node() { return bus.at(gmu_index); }
};

uint64_t param(AdrenoA6xxInstance& instance, adreno_cs::uapi::Param which, const adreno_cs::uapi::FileState& file = {}) {
  adreno_cs::uapi::ParamArgs args;
  args.pipe = adreno_cs::uapi::kPipe3d0;
  args.param = static_cast<uint32_t>(which);
  uint64_t value = ~uint64_t{0};
  CHECK(instance.get_param(args, file, &value) == adreno_cs::uapi::Err::Ok);
  return value;
}

bool starts_with(const char* text, const char* prefix) { return strncmp(text, prefix, strlen(prefix)) == 0; }

void test_smmu_layout() {
  SmmuLayout l;
  CHECK(smmu_layout(kIdr1, kSmmuBytes, 0, &l) && l.page_bytes == 0x1000 && l.global1 == 0x1000 && l.bank == 0x10000 && l.banks == 8);
  CHECK(smmu_layout(kIdr1, kSmmuBytes, 7, &l) && l.bank == 0x17000);
  CHECK(!smmu_layout(kIdr1, kSmmuBytes, 8, &l));            // NUMCB 8: banks 0-7
  CHECK(!smmu_layout(kIdr1, 0x10800, 0, &l));               // the bank does not fit the window
  CHECK(!smmu_layout(0, kSmmuBytes, 0, &l));                // no bank at all
  // 64 KiB pages, NUMPAGENDXB 0 (two global pages): bank 0 at 128 KiB.
  CHECK(smmu_layout((1u << 31) | 4, 0x80000, 0, &l) && l.page_bytes == 0x10000 && l.bank == 0x20000 && l.global1 == 0x10000);
  CHECK(!smmu_layout((1u << 31) | 4, 0x20000, 0, &l));
}

void test_matching() {
  driver::DriverRegistry registry;
  register_adreno_a6xx(registry);
  CHECK(registry.count() == 1 && registry.by_name("adreno-a6xx") != nullptr);
  Board b;
  CHECK(static_cast<bool>(registry.match_platform(b.gpu_node())));
  CHECK(!registry.match_platform(b.gmu_node()));
  {
    Board other("qcom,sdm660", "qcom,adreno-512.0");   // an A5xx: declined so the A5xx unit gets it
    CHECK(!create_adreno_a6xx(other.context()));
  }
  {
    Board none;
    none.bus.at(none.gpu_index).compatible[0].assign("qcom,adreno-gpu");   // no chip id anywhere
    CHECK(!create_adreno_a6xx(none.context()));
  }
  {
    Board missing;
    driver::DriverBindContext c = missing.context();
    c.services.platform = nullptr;
    CHECK(!create_adreno_a6xx(c));
  }
  {
    // An A6xx node that the unit cannot drive (no UBWC row for the SoC): an instance whose start says why.
    Board holi("qcom,sm4350", "qcom,adreno-619.0");
    UniquePointer<driver::IDriverInstance> made = holi.create();
    CHECK(static_cast<bool>(made));
    if (made) {
      CHECK(StringView(made->name()).equals("Qualcomm Adreno A619"));
      CHECK(!made->start() && StringView(made->status()).equals("bad node: no UBWC configuration for this SoC"));
      CHECK(holi.resources.all_off() && holi.lines.total_attached() == 0);
    }
  }
}

void test_life_cycle(bool refuse_attach) {
  Board b;
  b.lines.refuse_attach = refuse_attach;
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  {
    UniquePointer<driver::IDriverInstance> made = b.create();
    CHECK(static_cast<bool>(made));
    if (!made) return;
    AdrenoA6xxInstance& instance = *b.instance;
    CHECK(StringView(instance.name()).equals("Qualcomm Adreno A610") && StringView(instance.status()).equals("not started"));
    CHECK(instance.probe() == nullptr);
    if (!instance.start()) printf("  start: %s\n", instance.status());
    CHECK(instance.started() && starts_with(instance.status(), "running: A610 chip 0x06010000, sqe 0x016ee207"));
    CHECK(StringView(instance.status()).find(refuse_attach ? StringView("polled") : StringView("interrupts")) != StringView::npos);
    CHECK(instance.interrupt_attached() == !refuse_attach && b.lines.attached(kLine) == (refuse_attach ? 0u : 1u));
    // 9.1: bank 0 at page 16, its TTBR1 the kernel table, the MMU on.
    const uint64_t bank = 0x10000;
    CHECK(!b.smmu.writes_to(bank + adreno_cs::cb::kTtbr1).empty() && b.smmu.peek(bank + adreno_cs::cb::kTtbr1) != 0);
    CHECK((b.smmu.peek(bank + adreno_cs::cb::kSctlr) & adreno_cs::cb::kSctlrM) != 0);
    CHECK((b.smmu.peek(bank + adreno_cs::cb::kTcr) & adreno_cs::cb::kTcrEpd0) != 0);   // TTBR0 off until a per-process table
    // 15.2: the power order, at the core clock's rate.
    CHECK(b.log.in_order({"set_operating_point gpu@5900000 950000000 0", "power_on gmu@596a000 cx", "power_on gmu@596a000 gx",
                          "clock_enable gpu@5900000 core", "clock_enable gpu@5900000 xo", "clock_enable gmu@596a000 gmu"}));
    // hw_init ran to the CP start.
    CHECK(b.cp->started() && b.cp->count(op::kCpMeInit) == 1);
    // probe(): identification only (15.7: no sensor).
    IGpuProbe* probe = instance.probe();
    CHECK(probe && StringView(probe->name()).equals("Qualcomm Adreno A610") && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
    CHECK(probe && probe->start() && probe->resume() && StringView(probe->status()).equals("identified"));
    // Section 17.
    using adreno_cs::uapi::Param;
    CHECK(param(instance, Param::GpuId) == 610 && param(instance, Param::ChipId) == 0x06010000);
    CHECK(param(instance, Param::GmemSize) == 128 * 1024 + 4 * 1024 && param(instance, Param::MaxFreq) == kCoreHz);
    CHECK(param(instance, Param::GmemBase) == 0x100000 && param(instance, Param::Priorities) == 3);
    CHECK(param(instance, Param::HighestBankBit) == 14 && param(instance, Param::UcheTrapBase) == 0x0001fffffffff000ull);
    uint64_t ts = 0;
    adreno_cs::uapi::ParamArgs args;
    args.pipe = adreno_cs::uapi::kPipe3d0;
    args.param = static_cast<uint32_t>(Param::VaSize);
    CHECK(instance.get_param(args, {}, &ts) == adreno_cs::uapi::Err::Inval);   // no per-process table
    adreno_cs::uapi::FileState file;
    CHECK(instance.per_process_range(&file) && param(instance, Param::VaSize, file) == 0x100000000ull);   // A610: 4GB_VA
    // E3 (9.1): a per-process space. The first puts the bank in split mode (EPD0 clear, TTBR0 = its table, ASID 0); a second leaves TTBR0 to the
    // CP; closing the last takes the bank back to the kernel table alone.
    {
      const uint64_t bank = 0x10000;
      adreno_cs::uapi::FileState f1, f2;
      UniquePointer<adreno_cs::AdrenoCsAddressSpace> s1, s2, s3;
      CHECK(instance.open_process_space(f1, &s1) == adreno_cs::VmStatus::Ok && s1 && instance.process_spaces() == 1);
      CHECK(f1.vm_exists && f1.per_process_vm && param(instance, Param::VaStart, f1) == 0x100000000ull &&
            param(instance, Param::VaSize, f1) == 0x100000000ull);
      CHECK(s1->kind() == adreno_cs::SpaceKind::Process && s1->range().start == 0x100000000ull && s1->range().bytes == 0x100000000ull);
      CHECK((b.smmu.peek(bank + adreno_cs::cb::kTcr) & adreno_cs::cb::kTcrEpd0) == 0);
      CHECK((b.smmu.peek(bank + adreno_cs::cb::kTtbr0) | b.smmu.peek(bank + adreno_cs::cb::kTtbr0 + 4) << 32) == s1->ttbr(0));
      CHECK(instance.open_process_space(f1, &s3) == adreno_cs::VmStatus::BadArgument && !s3);   // one VM per file
      f2.vm_bind_mode = true;
      CHECK(instance.open_process_space(f2, &s2) == adreno_cs::VmStatus::Ok && s2->user_managed() && instance.process_spaces() == 2);
      CHECK((b.smmu.peek(bank + adreno_cs::cb::kTtbr0) | b.smmu.peek(bank + adreno_cs::cb::kTtbr0 + 4) << 32) == s1->ttbr(0));
      // A buffer mapped in a process space, unmapped with a TLB flush through the bank.
      uint64_t iova = 0;
      CHECK(s1->map(0x8000'0000ull, 0x2000, 0, &iova) == adreno_cs::VmStatus::Ok && iova >= 0x100000000ull);
      CHECK(s1->translate(iova + 0x1004).value_or(0) == 0x8000'1004ull);
      const size_t flushes = b.smmu.writes_to(bank + adreno_cs::cb::kTlbiAll).size();
      CHECK(s1->unmap(iova) == adreno_cs::VmStatus::Ok && b.smmu.writes_to(bank + adreno_cs::cb::kTlbiAll).size() == flushes + 1);
      // A submit in the space carries its table.
      adreno_cs::SubmitCmd pcmd{0x1'0000'1000ull, 16, adreno_cs::CmdType::Buffer};
      AdrenoA6xxSubmission pjob;
      pjob.cmds = ArrayView<const adreno_cs::SubmitCmd>(&pcmd, 1);
      pjob.context_id = 5;
      pjob.has_pagetable = true;
      pjob.ttbr0 = s2->ttbr(0);
      uint64_t pfence = 0;
      CHECK(instance.gpu()->submit(pjob, &pfence) == GpuStatus::Ok);
      if (!refuse_attach) CHECK(b.lines.raise(kLine));
      CHECK(instance.gpu()->wait(pfence, 1'000'000) == driver::FenceStatus::Done);
      instance.close_process_space(s1);
      CHECK(!s1 && instance.process_spaces() == 1 && (b.smmu.peek(bank + adreno_cs::cb::kTcr) & adreno_cs::cb::kTcrEpd0) == 0);
      instance.close_process_space(s2);
      CHECK(instance.process_spaces() == 0 && (b.smmu.peek(bank + adreno_cs::cb::kTcr) & adreno_cs::cb::kTcrEpd0) != 0);
    }
    CHECK(instance.speed_bin().reported == 0xffff);

    // A submit runs to its fence (the interrupt raised as the line would be, or polled).
    adreno_cs::SubmitCmd cmd{0x1'0000'1000ull, 16, adreno_cs::CmdType::Buffer};
    AdrenoA6xxSubmission job;
    job.cmds = ArrayView<const adreno_cs::SubmitCmd>(&cmd, 1);
    job.context_id = 3;
    uint64_t fence = 0;
    CHECK(instance.gpu()->submit(job, &fence) == GpuStatus::Ok && fence == 2);   // (fence 1: the process-space submit above)
    if (!refuse_attach) CHECK(b.lines.raise(kLine));
    CHECK(instance.gpu()->wait(fence, 1'000'000) == driver::FenceStatus::Done);
    CHECK(param(instance, Param::Suspends) == 0);

    // Suspend: everything off; resume: back, hw_init again.
    CHECK(instance.suspend() && StringView(instance.status()).equals("suspended"));
    CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
    CHECK(param(instance, Param::Suspends) == 1);
    CHECK(instance.resume() && StringView(instance.status()).equals("running: resumed"));
    CHECK(b.cp->count(op::kCpMeInit) == 2 && b.resources.powered(b.gmu_node(), "cx"));
    CHECK(instance.gpu()->submit(job, &fence) == GpuStatus::Ok && fence == 3);
    if (!refuse_attach) CHECK(b.lines.raise(kLine));
    CHECK(instance.gpu()->wait(fence, 1'000'000) == driver::FenceStatus::Done);

    instance.stop();
    CHECK(!instance.started() && StringView(instance.status()).equals("stopped") && instance.probe() == nullptr);
    CHECK(b.resources.all_off() && b.resources.unbalanced == 0 && b.lines.total_attached() == 0);
    CHECK(b.arena.live_device_allocations() == device);
    CHECK(instance.get_param(args, file, &ts) == adreno_cs::uapi::Err::Inval);
    // Started again after a stop.
    CHECK(instance.start() && instance.started());
  }
  // The destructor stops it.
  CHECK(b.resources.all_off() && b.lines.total_attached() == 0);
  CHECK(b.arena.live_device_allocations() == device && b.arena.live_heap_allocations() == heap);
}

void expect_clean_failure(Board& b, const char* prefix, uint64_t heap, uint64_t device) {
  UniquePointer<driver::IDriverInstance> made = b.create();
  CHECK(static_cast<bool>(made));
  if (!made) return;
  CHECK(!made->start());
  if (!starts_with(made->status(), prefix)) printf("  status: %s (wanted %s...)\n", made->status(), prefix);
  CHECK(starts_with(made->status(), prefix));
  CHECK(made->probe() == nullptr);
  CHECK(b.resources.all_off() && b.resources.unbalanced == 0 && b.lines.total_attached() == 0);
  CHECK(b.arena.live_device_allocations() == device);
  made = UniquePointer<driver::IDriverInstance>();
  CHECK(b.arena.live_heap_allocations() == heap);
}

void test_start_failures() {
  {
    Board b;
    b.files.files.clear();
    expect_clean_failure(b, "no firmware: qcom/a630_sqe.fw", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b;
    b.files.files["qcom/a630_sqe.fw"] = drivertest::sqe_image(0x016ee100);   // older than 0x190, no patch level (8.1)
    expect_clean_failure(b, "firmware too old: qcom/a630_sqe.fw", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b;
    b.resources.fail("power_on", "gx", ResourceStatus::Timeout);
    expect_clean_failure(b, "no power: timed out", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b;
    b.resources.set_rate(b.gpu_node(), "core", 0);
    expect_clean_failure(b, "no GPU frequency", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b;
    driver::DriverBindContext c = b.context();
    c.services.resources = nullptr;
    UniquePointer<driver::IDriverInstance> made = create_adreno_a6xx(c);
    CHECK(made && !made->start() && starts_with(made->status(), "no resource control"));
  }
  {
    // A GMU part: the GMU power cycle is not there yet (status file H2); nothing is left on.
    Board b("qcom,sm8250", "qcom,adreno-650.2", "qcom,adreno-gmu-650.2");
    RegisterModel rscc{"rscc", 0x10000};
    FakePlatformBus::add_range(b.bus.at(b.gmu_index), "rscc", 0x03d8a000, 0x10000);
    b.windows.spaces[0x03d8a000] = &rscc;
    expect_clean_failure(b, "GMU power cycle not available", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b("qcom,sm6115", "qcom,adreno-610.0", "qcom,adreno-gmu-wrapper", false);   // the iommus provider is not on the bus
    expect_clean_failure(b, "bad node: no SMMU window", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b;
    b.smmu.poke(smmu::kIdr1, 0);   // an SMMU with no context bank
    expect_clean_failure(b, "SMMU: no context bank 0", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b;
    b.windows.spaces.erase(kGmuBase);   // the wrapper window cannot be reached
    expect_clean_failure(b, "registers could not be mapped", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    Board b;
    b.cp->paused = true;   // the CP never consumes CP_ME_INIT: hw_init's idle wait runs out
    expect_clean_failure(b, "bring-up: hw_init: ", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
}

void test_out_of_memory() {
  Board b;
  const uint64_t heap = b.arena.live_heap_allocations(), device = b.arena.live_device_allocations();
  bool started = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 400 && !started; ++n) {
    UniquePointer<driver::IDriverInstance> made = b.create();
    if (!made) {   // the factory's own allocation
      b.arena.clear_failures();
      continue;
    }
    b.arena.fail_after(n);
    started = made->start();
    failures += !started;
    b.arena.clear_failures();
    if (!started) {
      CHECK(b.resources.all_off() && b.resources.unbalanced == 0 && b.lines.total_attached() == 0);
      CHECK(b.arena.live_device_allocations() == device);
    } else {
      CHECK(starts_with(made->status(), "running: "));
      made->stop();
      CHECK(b.resources.all_off());
    }
    made = UniquePointer<driver::IDriverInstance>();
    b.instance = nullptr;
    CHECK(b.arena.live_heap_allocations() == heap && b.arena.live_device_allocations() == device);
  }
  CHECK(started && failures >= 10);   // (every allocation of start() was refused once before it succeeded)
}

void test_host() {
  driver::DriverRegistry registry;
  register_adreno_a6xx(registry);
  {
    // Without firmware the start fails: the device is matched, nothing started, nothing left on.
    Board b;
    b.files.files.clear();
    driver::DriverHost host(registry, b.services());
    const driver::DriverHost::Started started = host.start_platform_devices(b.bus);
    CHECK(started.matched == 1 && started.started == 0 && host.count() == 0);
    CHECK(b.resources.all_off() && b.lines.total_attached() == 0);
  }
  {
    // No resource control (an AArch64 board without a Support unit): matched, not started.
    Board b;
    driver::DriverServices s = b.services();
    s.resources = nullptr;
    driver::DriverHost host(registry, s);
    const driver::DriverHost::Started started = host.start_platform_devices(b.bus);
    CHECK(started.matched == 1 && started.started == 0);
  }
}

}  // namespace

// A byte window (the QFPROM cell).
class FuseBytes final : public driver::IRegisterSpace {
 public:
  explicit FuseBytes(std::vector<uint8_t> b) : bytes(std::move(b)) {}
  uint64_t read(uint64_t offset, uint8_t width) override {
    uint64_t v = 0;
    for (uint8_t i = 0; i < width; ++i) v |= offset + i < bytes.size() ? uint64_t{bytes[offset + i]} << (8 * i) : 0;
    return v;
  }
  void write(uint64_t, uint8_t, uint64_t) override {}
  uint64_t length() const override { return bytes.size(); }
  std::vector<uint8_t> bytes;
};

constexpr uint64_t kQfpromBase = 0x01b40000, kCellOffset = 0x6006;

// The SM6115 tree around the GPU node: the QFPROM with the GPU's speed-bin cell (2 bytes, bits <5 8>), and the GPU node naming it.
// `cells`: the GPU node's nvmem-cells (empty: none).
std::vector<uint8_t> speed_bin_tree(const std::vector<uint32_t>& cells, uint32_t* gpu_offset) {
  FdtBuilder t;
  t.begin_node("");
  t.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2);
  t.begin_node("efuse@1b40000");
  t.prop_strings("compatible", {"qcom,sm6115-qfprom", "qcom,qfprom"});
  t.prop_cells("reg", {0, uint32_t(kQfpromBase), 0, 0x7000});
  t.prop_u32("#address-cells", 1).prop_u32("#size-cells", 1);
  t.begin_node("gpu-speed-bin@6006");
  t.prop_cells("reg", {uint32_t(kCellOffset), 2});
  t.prop_cells("bits", {5, 8});
  t.prop_u32("phandle", 0x50);
  t.end_node();
  t.end_node();
  t.begin_node("gpu@5900000");
  t.prop_strings("compatible", {"qcom,adreno-610.0", "qcom,adreno"});
  if (!cells.empty()) t.prop_cells("nvmem-cells", cells);
  t.prop_strings("nvmem-cell-names", {"speed_bin"});
  t.end_node();
  t.end_node();
  std::vector<uint8_t> blob = t.finish();
  driver::FdtReader reader;
  *gpu_offset = reader.open(ConstByteView(blob.data(), blob.size())) ? reader.find_compatible("qcom,adreno").offset : 0;
  return blob;
}

// Board b with the cell named on its GPU node and the tree handed over; the QFPROM bytes hold `fuse` << 5.
void name_speed_bin(Board& b, FuseBytes& fuse_window, uint32_t fuse, const std::vector<uint32_t>& cells = {0x50}) {
  uint32_t offset = 0;
  b.tree = speed_bin_tree(cells, &offset);
  CHECK(offset != 0);
  b.bus.set_property(b.gpu_index, "nvmem-cell-names", {'s', 'p', 'e', 'e', 'd', '_', 'b', 'i', 'n', 0});
  const uint32_t raw = fuse << 5;
  fuse_window.bytes = {uint8_t(raw), uint8_t(raw >> 8)};
  b.windows.spaces[kQfpromBase + kCellOffset] = &fuse_window;
}

void test_speed_bin() {
  {
    // Fuse 206: bin 1 of the A610 table, OPP mask 1 << 1, reported as 206 (MSM_PARAM_CHIP_ID bits 47:32 when revn is 0; the A610 has one).
    Board b;
    FuseBytes fuse({});
    name_speed_bin(b, fuse, 206);
    UniquePointer<driver::IDriverInstance> made = b.create();
    CHECK(static_cast<bool>(made));
    if (!made) return;
    if (!made->start()) printf("  start: %s\n", made->status());
    CHECK(b.instance->started());
    const adreno_gmu::SpeedBin& bin = b.instance->speed_bin();
    CHECK(bin.fuse == 206 && bin.known && bin.speed_bin == 1 && bin.supported_hw == 2 && bin.reported == 206);
    CHECK(StringView(made->status()).find("speed bin 0x000000ce") != StringView::npos);
    made->stop();
  }
  {
    // An unknown fuse value falls back to bin 0 (mask 1 << 0).
    Board b;
    FuseBytes fuse({});
    name_speed_bin(b, fuse, 99);
    UniquePointer<driver::IDriverInstance> made = b.create();
    CHECK(made && made->start());
    if (b.instance) CHECK(!b.instance->speed_bin().known && b.instance->speed_bin().supported_hw == 1 && b.instance->speed_bin().reported == 99);
  }
  {
    // The cell is named but no device tree is there to read it: the start fails (7.1 step 2), nothing left on.
    Board b;
    FuseBytes fuse({});
    name_speed_bin(b, fuse, 206);
    b.tree.clear();
    expect_clean_failure(b, "speed_bin cell not readable: no device tree", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    // A tree that is not the bus's: no node of this name and compatible in it.
    Board b;
    FuseBytes fuse({});
    name_speed_bin(b, fuse, 206);
    b.bus.at(b.gpu_index).name.assign("gpu@5a00000");
    expect_clean_failure(b, "speed_bin cell not readable: the device tree is not the bus's", b.arena.live_heap_allocations(),
                         b.arena.live_device_allocations());
  }
  {
    // Named in nvmem-cell-names, but the tree's node has no nvmem-cells.
    Board b;
    FuseBytes fuse({});
    name_speed_bin(b, fuse, 206, {});
    expect_clean_failure(b, "bad node: malformed speed_bin cell", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
  {
    // The QFPROM window cannot be opened.
    Board b;
    FuseBytes fuse({});
    name_speed_bin(b, fuse, 206);
    b.windows.spaces.erase(kQfpromBase + kCellOffset);
    expect_clean_failure(b, "speed_bin cell not readable: QFPROM not mapped", b.arena.live_heap_allocations(), b.arena.live_device_allocations());
  }
}

int main() {
  test_smmu_layout();
  test_speed_bin();
  test_matching();
  test_life_cycle(false);
  test_life_cycle(true);
  test_start_failures();
  test_out_of_memory();
  test_host();
  if (g_failed != 0) {
    printf("AdrenoA6xxRegistrationTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AdrenoA6xxRegistrationTest: all passed\n");
  return 0;
}
