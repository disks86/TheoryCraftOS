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

// Host test of the A5xx unit through the driver registry (docs/Hardware/Qualcomm/AdrenoA5xx.md 1, 4, 7 "Probe", 9, 17): the node description
// (chip ID from the compatible or `qcom,chipid`, other generations left to the next unit, the register region, the SMMU and its kind, the highest
// bank bit from the machine), the SMMU context-bank layout from SMMU_IDR1, the life cycle through DriverHost on a board whose CP reaches memory only
// through the SMMU model walking the unit's page tables (start, submit and wait, the probe, the parameters of 17 with SYSPROF holding off runtime
// suspend, suspend and resume with the bank programmed again, stop with nothing left), and start() failing at each step with everything undone:
// no firmware, the zap shader without a secure monitor, no core clock rate, no context bank, a TLB sync that never ends, a failing SMMU clock,
// an unsupported IOMMU, and memory running out at every allocation.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeAdrenoA5xxBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegistration.hpp"

using namespace hardware;
using namespace hardware::adreno_a5xx;
using drivertest::FakeAdrenoA5xxBoard;
using drivertest::FakePlatformBus;
namespace uapi = hardware::adreno_cs::uapi;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)
#define CHECK_STR(a, b) do { const std::string sa = (a), sb = (b); if (sa != sb) { printf("FAILED line %d: %s = \"%s\", expected \"%s\"\n", __LINE__, #a, sa.c_str(), sb.c_str()); ++g_failed; } } while (0)

namespace {

const char* kRunning = "running: chip 0x05000500, 4 rings, interrupts, core clock as the firmware left it";

// The unit's instance for the GPU node, as DriverHost makes it (not started); null when the unit does not take the node.
UniquePointer<driver::IDriverInstance> make_instance(const driver::DriverRegistry& registry, FakeAdrenoA5xxBoard& board) {
  const driver::DriverRegistry::Match match = registry.match_platform(board.gpu_node(), 0);
  if (!match) return UniquePointer<driver::IDriverInstance>();
  driver::DriverBindContext context;
  context.services = board.services();
  context.platform_device = &board.gpu_node();
  context.match_index = match.match_index;
  return match.description->create(context);
}

// Nothing on, attached or allocated.
void expect_quiet(FakeAdrenoA5xxBoard& board, uint64_t device_allocations, uint64_t heap_allocations, int line) {
  if (!board.resources.all_off()) printf("FAILED line %d: a resource is still on\n", line), ++g_failed;
  if (board.lines.total_attached() != 0) printf("FAILED line %d: an interrupt routine is attached\n", line), ++g_failed;
  if (board.arena.live_device_allocations() != device_allocations) printf("FAILED line %d: %llu device allocations live\n", line, (unsigned long long)board.arena.live_device_allocations()), ++g_failed;
  if (board.arena.live_heap_allocations() != heap_allocations) printf("FAILED line %d: %llu heap allocations live\n", line, (unsigned long long)board.arena.live_heap_allocations()), ++g_failed;
}

void test_bank_layout() {
  SmmuLayout l;
  CHECK(smmu_bank_layout((1u << 28) | 8, 0x10000, 0, &l));
  CHECK_EQ(l.page_bytes, 0x1000);
  CHECK_EQ(l.global1, 0x1000);
  CHECK_EQ(l.bank, 0x4000);   // 2^(1 + 1) global pages
  CHECK_EQ(l.banks, 8);
  CHECK(smmu_bank_layout((1u << 28) | 8, 0x10000, 7, &l) && l.bank == 0xB000);
  CHECK(!smmu_bank_layout((1u << 28) | 8, 0x10000, 8, &l));   // no such bank
  CHECK(!smmu_bank_layout((1u << 28) | 8, 0x4FFF, 0, &l));    // the bank does not fit the window
  CHECK(smmu_bank_layout((1u << 31) | 2, 0x40000, 1, &l) && l.page_bytes == 0x10000 && l.bank == 0x30000);   // 64 KiB pages, NUMPAGENDXB 0
  CHECK(!smmu_bank_layout((7u << 28) | 255, 0x10000, 0, &l));  // 256 global pages lie beyond the window
  CHECK(!smmu_bank_layout(0, 0x10000, 0, &l));                 // no banks at all
  CHECK(!smmu_bank_layout(8, 0x1000, 0, &l));                  // a window of one page has no global space 1
}

void test_describe() {
  {
    FakeAdrenoA5xxBoard board;
    GpuNodeDescription d;
    CHECK(describe_gpu_node(board.bus, board.gpu_node(), &d) == NodeError::None);
    CHECK_EQ(d.chip_id, 0x05000500);
    CHECK(d.chip && d.chip->kind == ChipKind::A505);
    CHECK(d.registers && d.registers->base == FakeAdrenoA5xxBoard::kGpuBase);
    CHECK(d.interrupt && d.interrupt->number == FakeAdrenoA5xxBoard::kIrq);
    CHECK(d.smmu == &board.smmu_node() && d.smmu_kind == SmmuKind::SmmuV2);
    CHECK(d.machine.equals("qcom,msm8937"));   // the SoC compatible, after the board's
    CHECK_EQ(d.soc_hbb, 14);
    CHECK_EQ(d.highest_bank_bit, 14);
    CHECK(!d.zap_expected);
  }
  {
    // MSM8996 (A530.2): hbb 15, a zap-shader node in the SoC file.
    FakeAdrenoA5xxBoard::Options o;
    o.soc = "qcom,msm8996";
    o.gpu = "qcom,adreno-530.2";
    FakeAdrenoA5xxBoard board(o);
    GpuNodeDescription d;
    CHECK(describe_gpu_node(board.bus, board.gpu_node(), &d) == NodeError::None);
    CHECK(d.chip_id == 0x05030002 && d.chip->kind == ChipKind::A530 && d.highest_bank_bit == 15 && d.zap_expected);
  }
  {
    // The old `qcom,chipid` property on a node with only `qcom,adreno`.
    FakeAdrenoA5xxBoard board;
    board.bus.at(board.gpu_index).compatible[0].assign("qcom,adreno");
    board.bus.at(board.gpu_index).compatible_count = 1;
    board.bus.set_property(board.gpu_index, "qcom,chipid", {0x05, 0x01, 0x02, 0x00});
    GpuNodeDescription d;
    CHECK(describe_gpu_node(board.bus, board.gpu_node(), &d) == NodeError::None);
    CHECK(d.chip && d.chip->kind == ChipKind::A512);
    board.bus.set_property(board.gpu_index, "qcom,chipid", {0x05, 0x01, 0x02});   // truncated cell
    CHECK(describe_gpu_node(board.bus, board.gpu_node(), &d) == NodeError::NotA5xx);
  }
  struct Case {
    const char* soc;
    const char* gpu;
    const char* smmu;
    NodeError error;
  };
  const Case cases[] = {
      {"qcom,sdm845", "qcom,adreno-630.2", "qcom,sdm845-smmu-v2", NodeError::NotA5xx},
      {"qcom,msm8937", "qcom,adreno-507.0", "qcom,msm8937-smmu-v2", NodeError::UnknownChip},
      {"qcom,msm8953", "qcom,adreno-506.0", "qcom,msm-iommu-v2", NodeError::SmmuNotSupported},
      {"qcom,msm8937", "qcom,adreno-505.0", "qcom,something-else", NodeError::SmmuNotSupported},
      {"qcom,msm8976", "qcom,adreno-510.0", "qcom,msm-iommu-v2", NodeError::SmmuNotSupported},
      {"qcom,msm8976", "qcom,adreno-510.0", "qcom,msm8976-smmu-v2", NodeError::NoBankBit},
      {"qcom,unknown-soc", "qcom,adreno-505.0", "qcom,smmu-v2", NodeError::NoBankBit},
  };
  for (const Case& c : cases) {
    FakeAdrenoA5xxBoard::Options o;
    o.soc = c.soc;
    o.gpu = c.gpu;
    o.smmu = c.smmu;
    FakeAdrenoA5xxBoard board(o);
    GpuNodeDescription d;
    const NodeError e = describe_gpu_node(board.bus, board.gpu_node(), &d);
    if (e != c.error) printf("FAILED case %s %s %s: %s\n", c.soc, c.gpu, c.smmu, node_error_name(e)), ++g_failed;
  }
  {
    FakeAdrenoA5xxBoard::Options o;
    o.iommus = false;
    FakeAdrenoA5xxBoard board(o);
    GpuNodeDescription d;
    CHECK(describe_gpu_node(board.bus, board.gpu_node(), &d) == NodeError::NoSmmu);
  }
  {
    FakeAdrenoA5xxBoard board;
    board.bus.at(board.gpu_index).ranges[0].bytes = 0x3e000;   // below section 4's smallest region
    GpuNodeDescription d;
    CHECK(describe_gpu_node(board.bus, board.gpu_node(), &d) == NodeError::NoRegisters);
    board.bus.at(board.gpu_index).ranges[0].bytes = 0x40000;
    board.bus.at(board.gpu_index).ranges[0].name.clear();   // no reg-names: the first region
    CHECK(describe_gpu_node(board.bus, board.gpu_node(), &d) == NodeError::None);
  }
}

void test_registry_matching() {
  driver::DriverRegistry registry;
  register_adreno_a5xx(registry);
  CHECK_EQ(registry.count(), 1);
  CHECK(registry.by_name("adreno-a5xx") != nullptr);
  {
    // Another generation's node is not taken (the next unit with `qcom,adreno` gets it).
    FakeAdrenoA5xxBoard::Options o;
    o.gpu = "qcom,adreno-630.2";
    FakeAdrenoA5xxBoard board(o);
    CHECK(registry.match_platform(board.gpu_node(), 0));
    CHECK(!make_instance(registry, board));
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started s = host.start_platform_devices(board.bus);
    CHECK(s.matched == 1 && s.started == 0);
  }
  {
    // A factory without the services it needs builds nothing.
    FakeAdrenoA5xxBoard board;
    driver::DriverServices services = board.services();
    services.resources = nullptr;
    driver::DriverBindContext context;
    context.services = services;
    context.platform_device = &board.gpu_node();
    CHECK(!registry.match_platform(board.gpu_node(), 0).description->create(context));
  }
}

uint64_t param(AdrenoA5xxParams& params, uapi::Param which, const uapi::FileState& file, uapi::Err* error = nullptr) {
  uapi::ParamArgs args;
  args.pipe = uapi::kPipe3d0;
  args.param = static_cast<uint32_t>(which);
  uint64_t value = ~uint64_t{0};
  const uapi::Err e = params.get(args, file, &value);
  if (error) *error = e;
  return value;
}

uapi::Err set_param(AdrenoA5xxParams& params, uapi::Param which, uint64_t value, uapi::FileState& file) {
  uapi::ParamArgs args;
  args.pipe = uapi::kPipe3d0;
  args.param = static_cast<uint32_t>(which);
  args.value = value;
  uapi::SetAction action;
  return params.set(args, file, &action);
}

void test_life_cycle() {
  driver::DriverRegistry registry;
  register_adreno_a5xx(registry);
  FakeAdrenoA5xxBoard board;
  const uint64_t device0 = board.arena.live_device_allocations(), heap0 = board.arena.live_heap_allocations();
  {
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(board.bus);
    CHECK(started.matched == 1 && started.started == 1);
    driver::IDriverInstance* base = host.instance(0);
    CHECK(base != nullptr);
    if (!base) return;
    AdrenoA5xxInstance& instance = *static_cast<AdrenoA5xxInstance*>(base);
    CHECK_STR(instance.name(), "Qualcomm Adreno 505");
    CHECK_STR(instance.status(), kRunning);
    // The SMMU is powered and context bank 0 translates through the unit's table; the CP fetched the init through it without a fault.
    CHECK(board.resources.powered(board.smmu_node()));
    CHECK(board.resources.enable_count(board.smmu_node(), "iface") == 1 && board.resources.enable_count(board.smmu_node(), "bus") == 1);
    CHECK(board.smmu.enabled());
    CHECK(instance.address_space() && board.smmu.ttbr0() == instance.address_space()->root());
    CHECK_EQ(board.smmu.faults, 0);
    CHECK(!board.cp.find(0x48).empty());   // CP_ME_INIT
    CHECK_EQ(board.cp.faults, 0);
    // The probe.
    IGpuProbe* probe = instance.probe();
    CHECK(probe && std::string(probe->name()) == "Qualcomm Adreno 505" && probe->start() && probe->resume());
    CHECK(probe && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1 && std::string(probe->status()) == kRunning);
#if defined(ADRENO_A5XX_GRAPHICS_DEVICE)
    // The 3D device (J8): offered once started, with the device facts of a GPU.
    graphics::IGraphicsDevice* gd = instance.graphics_device();
    CHECK(gd != nullptr);
    if (gd) CHECK(gd->info().accelerated && gd->info().limits.color_targets == 8);
#endif
    // A submit completes through the fence interrupt.
    AdrenoA5xxDevice* device = instance.device();
    CHECK(device != nullptr);
    if (!device) return;
    A5xxCommand cmd;
    cmd.address = 0x2000'0000;
    cmd.dwords = 16;
    cmd.type = adreno_cs::CmdType::Buffer;
    A5xxSubmission submission;
    submission.ring = 0;
    submission.context = 1;
    submission.commands = ArrayView<const A5xxCommand>(&cmd, 1);
    uint64_t fence = 0;
    CHECK(device->submit(submission, &fence) == SubmitStatus::Ok);
    board.deliver();
    CHECK(device->wait(0, fence, 0) == driver::FenceStatus::Done);
    CHECK_EQ(board.cp.faults, 0);
    CHECK_EQ(board.smmu.faults, 0);

    // 17: the parameters.
    AdrenoA5xxParams* params = instance.params();
    CHECK(params != nullptr);
    if (!params) return;
    uapi::FileState file;
    file.perfmon_capable = true;
    CHECK_EQ(param(*params, uapi::Param::GpuId, file), 505);
    CHECK_EQ(param(*params, uapi::Param::ChipId, file), 0x05000500);
    CHECK_EQ(param(*params, uapi::Param::GmemSize, file), 136 * 1024);
    CHECK_EQ(param(*params, uapi::Param::GmemBase, file), 0x100000);
    CHECK_EQ(param(*params, uapi::Param::MaxFreq, file), 450'000'000);
    CHECK_EQ(param(*params, uapi::Param::Priorities, file), 12);
    CHECK_EQ(param(*params, uapi::Param::PpPgtable, file), 0);
    CHECK_EQ(param(*params, uapi::Param::HighestBankBit, file), 14);
    CHECK_EQ(param(*params, uapi::Param::UbwcSwizzle, file), 7);
    CHECK_EQ(param(*params, uapi::Param::MacrotileMode, file), 0);
    CHECK_EQ(param(*params, uapi::Param::UcheTrapBase, file), 0x0001ffffffff0000ull);
    CHECK_EQ(param(*params, uapi::Param::HasPrr, file), 0);
    CHECK_EQ(param(*params, uapi::Param::Faults, file), 0);
    uapi::Err e = uapi::Err::Ok;
    (void)param(*params, uapi::Param::VaStart, file, &e);
    CHECK(e == uapi::Err::Inval);   // no per-process tables
    // TIMESTAMP: the always-on counter, read high-low-high (the low half wraps between the reads here).
    board.gpu.poke(reg::byte(reg::kRbbmAlwaysonCounterLo), 0xFFFFFFF0);
    int high_reads = 0;
    board.gpu.define(reg::byte(reg::kRbbmAlwaysonCounterHi)).on_read([&](uint64_t) {
      if (++high_reads == 2) board.gpu.poke(reg::byte(reg::kRbbmAlwaysonCounterLo), 0x10);
      return uint64_t(high_reads == 1 ? 0x12 : 0x13);
    });
    CHECK_EQ(param(*params, uapi::Param::Timestamp, file), 0x0000001300000010ull);
    // EN_VM_BIND is refused, SYSPROF needs perfmon capability.
    CHECK(set_param(*params, uapi::Param::EnVmBind, 1, file) == uapi::Err::Inval);
    CHECK(set_param(*params, uapi::Param::EnVmBind, 0, file) == uapi::Err::Ok);
    uapi::FileState plain;
    CHECK(set_param(*params, uapi::Param::Sysprof, 2, plain) == uapi::Err::Perm);
    CHECK(set_param(*params, uapi::Param::Sysprof, 3, file) == uapi::Err::Inval);
    // SYSPROF 2 holds off runtime suspend (66 ms on A505) for as long as one file asks for it.
    uapi::FileState second = file;
    CHECK(set_param(*params, uapi::Param::Sysprof, 2, file) == uapi::Err::Ok);
    CHECK(set_param(*params, uapi::Param::Sysprof, 2, second) == uapi::Err::Ok);
    CHECK_EQ(params->sysprof_holders(), 2);
    const uint32_t suspends0 = device->runtime_suspends();
    board.time.advance(200'000);
    device->poll();
    CHECK(device->powered() && device->runtime_suspends() == suspends0);
    CHECK(set_param(*params, uapi::Param::Sysprof, 1, file) == uapi::Err::Ok);   // 2 -> 1: one hold left
    board.time.advance(200'000);
    device->poll();
    CHECK(device->powered());
    params->close(second);
    CHECK_EQ(params->sysprof_holders(), 0);
    board.time.advance(200'000);
    device->poll();
    CHECK(!device->powered() && device->runtime_suspends() == suspends0 + 1);
    CHECK_EQ(param(*params, uapi::Param::Suspends, file), suspends0 + 1);
    // SYSPROF 2 while off powers the GPU up at once (and the SMMU's clocks were never touched by runtime suspend).
    CHECK(board.resources.powered(board.smmu_node()));
    CHECK(set_param(*params, uapi::Param::Sysprof, 2, second) == uapi::Err::Ok && device->powered());
    params->close(second);

    // System suspend and resume: the SMMU off and on, its bank programmed again.
    const size_t sctlr_writes = board.smmu.sctlr_writes();
    CHECK_EQ(host.suspend_all(), 1);
    CHECK_STR(instance.status(), "suspended");
    CHECK(!board.resources.powered(board.smmu_node()) && board.resources.enable_count(board.smmu_node(), "iface") == 0);
    CHECK(!board.resources.powered(board.gpu_node()));
    CHECK_EQ(host.resume_all(), 1);
    CHECK_STR(instance.status(), "running: resumed");
    CHECK(board.resources.powered(board.smmu_node()) && board.smmu.sctlr_writes() > sctlr_writes);
    CHECK(device->submit(submission, &fence) == SubmitStatus::Ok);
    board.deliver();
    CHECK(device->wait(0, fence, 0) == driver::FenceStatus::Done);
    CHECK_EQ(board.cp.faults, 0);
    instance.stop();   // (stop_all() would destroy it)
    CHECK(!instance.running() && instance.probe() == nullptr && instance.device() == nullptr);
    CHECK_STR(instance.status(), "stopped");
#if defined(ADRENO_A5XX_GRAPHICS_DEVICE)
    CHECK(instance.graphics_device() == nullptr);
#endif
  }
  expect_quiet(board, device0, heap0, __LINE__);
  CHECK(board.gpu.violations().empty());
  CHECK(board.smmu.window.violations().empty());
}

// One start that must fail with `status`, leaving nothing behind.
void expect_start_fails(FakeAdrenoA5xxBoard& board, const char* status, int line) {
  driver::DriverRegistry registry;
  register_adreno_a5xx(registry);
  const uint64_t device0 = board.arena.live_device_allocations(), heap0 = board.arena.live_heap_allocations();
  {
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board);
    if (!instance) {
      printf("FAILED line %d: no instance\n", line);
      ++g_failed;
      return;
    }
    if (instance->start()) printf("FAILED line %d: started\n", line), ++g_failed;
    if (std::string(instance->status()) != status) printf("FAILED line %d: status \"%s\", expected \"%s\"\n", line, instance->status(), status), ++g_failed;
    if (instance->probe() != nullptr) printf("FAILED line %d: a probe after a failed start\n", line), ++g_failed;
  }
  expect_quiet(board, device0, heap0, line);
}

void test_start_failures() {
  {
    FakeAdrenoA5xxBoard::Options o;
    o.firmware = false;   // no firmware source (the AArch64 kernel has no file system)
    FakeAdrenoA5xxBoard board(o);
    expect_start_fails(board, "no firmware: qcom/a530_pm4.fw", __LINE__);
  }
  {
    // SDM660 (A512): its SoC file has a zap-shader node, and this OS has no PAS service yet.
    FakeAdrenoA5xxBoard::Options o;
    o.soc = "qcom,sdm660";
    o.gpu = "qcom,adreno-512.0";
    o.smmu = "qcom,sdm630-smmu-v2";
    FakeAdrenoA5xxBoard board(o);
    expect_start_fails(board, "zap shader: secure monitor not ready (no PAS service)", __LINE__);
  }
  {
    FakeAdrenoA5xxBoard::Options o;
    o.core_rate = 0;
    FakeAdrenoA5xxBoard board(o);
    expect_start_fails(board, "no GPU frequency: the OPP table is not readable and the core clock rate is unknown", __LINE__);
  }
  {
    FakeAdrenoA5xxBoard::Options o;
    o.idr1 = 1u << 28;   // no context banks
    FakeAdrenoA5xxBoard board(o);
    expect_start_fails(board, "SMMU: no context bank 0 in its window", __LINE__);
  }
  {
    FakeAdrenoA5xxBoard board;
    board.smmu.tlb_stuck = true;
    expect_start_fails(board, "SMMU TLB flush timed out", __LINE__);
    CHECK(board.time.total_delay_us() >= 1'000'000);
  }
  {
    FakeAdrenoA5xxBoard board;
    board.resources.fail("clock_enable", "bus", driver::ResourceStatus::Failed);
    expect_start_fails(board, "SMMU: power domain or clock failed", __LINE__);
  }
  {
    FakeAdrenoA5xxBoard board;
    board.resources.fail("clock_enable", "mem", driver::ResourceStatus::Failed);
    expect_start_fails(board, "power-on failed", __LINE__);
  }
  {
    FakeAdrenoA5xxBoard::Options o;
    o.soc = "qcom,msm8953";
    o.gpu = "qcom,adreno-506.0";
    o.smmu = "qcom,msm-iommu-v2";
    FakeAdrenoA5xxBoard board(o);
    expect_start_fails(board, "IOMMU not supported (qcom,msm-iommu-v2 or unknown)", __LINE__);
  }
  {
    FakeAdrenoA5xxBoard::Options o;
    o.soc = "qcom,msm8976";
    o.gpu = "qcom,adreno-510.0";
    o.smmu = "qcom,msm8976-smmu-v2";
    FakeAdrenoA5xxBoard board(o);
    expect_start_fails(board, "no highest bank bit for this SoC (no SMEM)", __LINE__);
  }
}

void test_polled() {
  driver::DriverRegistry registry;
  register_adreno_a5xx(registry);
  {
    FakeAdrenoA5xxBoard::Options o;
    o.interrupt = false;
    FakeAdrenoA5xxBoard board(o);
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board);
    CHECK(instance && instance->start());
    if (instance) CHECK_STR(instance->status(), "running: chip 0x05000500, 4 rings, polled, core clock as the firmware left it");
  }
  {
    FakeAdrenoA5xxBoard board;
    board.lines.refuse_attach = true;
    UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board);
    CHECK(instance && instance->start());
    if (instance) CHECK_STR(instance->status(), "running: chip 0x05000500, 4 rings, polled, core clock as the firmware left it");
    // A restart keeps the fast rate it read first (the clock is parked at 27 MHz while stopped).
    if (instance) {
      instance->stop();
      CHECK_EQ(board.resources.rate(board.gpu_node(), "core"), kParkingRateHz);
      CHECK(!board.log.contains("set_operating_point gpu@b00000 27000000 0"));
      CHECK(instance->start());
      CHECK(!board.log.contains("set_operating_point gpu@b00000 27000000 0"));
      CHECK(board.log.contains("set_operating_point gpu@b00000 450000000 0"));
    }
  }
}

void test_out_of_memory() {
  driver::DriverRegistry registry;
  register_adreno_a5xx(registry);
  bool started = false;
  for (uint32_t n = 0; n < 200 && !started; ++n) {
    FakeAdrenoA5xxBoard board;
    const uint64_t device0 = board.arena.live_device_allocations(), heap0 = board.arena.live_heap_allocations();
    {
      UniquePointer<driver::IDriverInstance> instance = make_instance(registry, board);
      if (!instance) {
        printf("FAILED: no instance at %u\n", n);
        ++g_failed;
        break;
      }
      board.arena.fail_after(n);
      started = instance->start();
      board.arena.clear_failures();
      if (!started && instance->probe() != nullptr) printf("FAILED: probe after failure at %u\n", n), ++g_failed;
    }
    expect_quiet(board, device0, heap0, __LINE__);
  }
  CHECK(started);
}

}  // namespace

int main() {
  test_bank_layout();
  test_describe();
  test_registry_matching();
  test_life_cycle();
  test_start_failures();
  test_polled();
  test_out_of_memory();
  if (g_failed) {
    printf("AdrenoA5xxRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA5xxRegistrationTest: all passed\n");
  return 0;
}
