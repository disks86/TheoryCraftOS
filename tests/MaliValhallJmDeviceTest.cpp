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

// Host test of the Mali Valhall JM unit as a whole (MaliValhallJmPlatform.*, MaliValhallJmDevice.*, MaliValhallJmRegistration.cpp;
// docs/Hardware/Arm/MaliValhallJm.md sections 1, 4, 7.1, 7.6, 8, 14, 15.2, 15.5 and 16) on the board of tests/FakeMaliValhallJmBoard.hpp: the
// devicetree table, the probe order of the platform resources with every step failing and everything undone, the life cycle through the registry
// and the IGpuProbe, the MediaTek variants (named domains, AArch64 page tables, clocks off in system suspend), the lines by name, by order and
// polled, the register-window rules, the TTRX_3485 refusal without the blob, the full device reset of 7.6 in its exact order, a reset that fails,
// runtime suspend and resume with the 50 ms autosuspend, the performance-counter session (sample layout, clean, timeout, a reset during a sample),
// the 9435 timeout rule, allocation failure at every index of start(), and several threads at once.
//
// Built twice: with tests/HostThreads.cpp (real deferred-work and housekeeping threads), and with tests/KernelStubs.cpp plus src/Kernel/Sync.cpp and
// -DMALI_JM_NO_THREADS (no thread can start: everything runs from wait() and poll()).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <memory>
#include <string>
#include <vector>
#ifndef MALI_JM_NO_THREADS
#include <thread>
#endif
#include "FakeMaliValhallJmBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Multi/GpuProbe.hpp"
#include "Kernel/Thread.hpp"

using namespace hardware::mali_valhall_jm;
using drivertest::FakeMaliValhallJmBoard;
using drivertest::FakeMaliValhallJmGpu;
using hardware::driver::DmaBuffer;
using hardware::driver::FenceStatus;
using hardware::driver::ResourceStatus;

static std::atomic<int> g_failed{0};
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t MiB = uint64_t{1} << 20;
using Board = FakeMaliValhallJmBoard;

uint32_t le32(ConstByteView v, uint64_t offset) {
  return uint32_t{v[offset]} | uint32_t{v[offset + 1]} << 8 | uint32_t{v[offset + 2]} << 16 | uint32_t{v[offset + 3]} << 24;
}
bool contains(const char* text, const char* part) { return text && strstr(text, part) != nullptr; }
std::vector<uint8_t> be32(uint32_t v) { return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; }

// The device built directly on the board, with the platform switched on by hand (or through the registry in the tests that need it).
DeviceSetup setup_for(Board& board, bool lines = true) {
  DeviceSetup setup;
  setup.registers = &board.gpu.registers();
  setup.time = &board.time;
  setup.window_bytes = board.gpu.registers().length();
  setup.interrupts = &board.lines;
  if (lines) {
    GpuLines l;
    l.job.number = Board::kJobLine;
    l.mmu.number = Board::kMmuLine;
    l.gpu.number = Board::kGpuLine;
    setup.lines = l;
  }
  setup.start_housekeeping = false;
  return setup;
}

// One GPU context with a job buffer and a data buffer.
struct Context {
  MaliValhallJmVm vm;
  DmaBuffer job_memory, data;
  uint64_t jobs_va = 0, data_va = 0;
  Context(Board& board, MaliValhallJmDevice& device) : vm(board.arena, device.mmu()) {
    if (!vm.initialize()) abort();
    if (!job_memory.allocate(board.arena, 64 * 1024) || !data.allocate(board.arena, 4096)) abort();
    if (vm.map(job_memory.bus(), job_memory.size(), kMapRead | kMapWrite, &jobs_va) != MapError::None) abort();
    if (vm.map(data.bus(), data.size(), kMapRead | kMapWrite, &data_va) != MapError::None) abort();
  }
  // `count` write value jobs at `offset`: job i writes base + i to data word i.
  ChainSubmission writes(uint64_t offset, uint32_t count, uint32_t base, uint64_t* first = nullptr) {
    MaliValhallJmChainBuilder chain(job_memory.view().subview(offset), jobs_va + offset);
    for (uint32_t i = 0; i < count; ++i) {
      if (chain.add_write_value(data_va + 4 * i, desc::WriteValueType::kImmediate32, base + i) != ChainError::None) abort();
    }
    job_memory.clean();
    ChainSubmission s;
    s.slot = 1;
    s.first_job = chain.first();
    s.vm = &vm;
    s.memory = ConstByteView(job_memory.view());
    s.memory_gpu_address = jobs_va;
    if (first) *first = chain.first();
    return s;
  }
  uint32_t word(uint32_t i) {
    data.invalidate();
    return le32(ConstByteView(data.view()), 4 * i);
  }
};

bool run_chain(Board& board, MaliValhallJmDevice& device, Context& context, uint32_t base) {
  uint64_t fence = 0;
  if (device.submit(context.writes(0, 4, base), &fence) != SubmitError::None) return false;
  if (device.wait(1, fence, 1'000'000) != FenceStatus::Done) return false;
  (void)board;
  return context.word(0) == base && context.word(3) == base + 3;
}

// --- The devicetree table and the node's description

void test_table() {
  CHECK(platform_variants().size() == 4);
  Board board;
  const PlatformVariant* generic = variant_for(board.node());
  CHECK(generic && generic->compatible.equals(kGenericCompatible) && generic->power_domain_count == 0 && !generic->force_aarch64_page_tables);
  Board::Options mt;
  mt.compatible = {"mediatek,mt8188-mali", "arm,mali-valhall-jm"};
  Board mediatek(mt);
  const PlatformVariant* v = variant_for(mediatek.node());
  CHECK(v && v->compatible.equals("mediatek,mt8188-mali") && v->power_domain_count == 3 && v->power_domains[2].equals("core2"));
  CHECK(v->force_aarch64_page_tables && v->system_suspend_clocks_off && v->supply.equals("mali"));
  const PlatformVariant* mt8192 = nullptr;
  const PlatformVariant* mt8370 = nullptr;
  for (const PlatformVariant& entry : platform_variants()) {
    if (entry.compatible.equals("mediatek,mt8192-mali")) mt8192 = &entry;
    if (entry.compatible.equals("mediatek,mt8370-mali")) mt8370 = &entry;
  }
  CHECK(mt8192 && mt8192->power_domain_count == 5 && mt8192->power_domains[4].equals("core4"));
  CHECK(mt8370 && mt8370->power_domain_count == 2 && mt8370->power_domains[1].equals("core1"));
  // A Bifrost node is not this unit's.
  Board::Options bifrost;
  bifrost.compatible = {"allwinner,sun50i-h616-mali", "arm,mali-bifrost"};
  Board other(bifrost);
  CHECK(variant_for(other.node()) == nullptr);

  // The window and the lines.
  CHECK(register_window(board.node()) && register_window(board.node())->bytes == 0x4000);
  Board::Options small;
  small.window_bytes = 0x2000;
  Board tiny(small);
  CHECK(register_window(tiny.node()) == nullptr);
  GpuLines lines;
  CHECK(find_lines(board.node(), &lines) && lines.job.number == Board::kJobLine && lines.mmu.number == Board::kMmuLine && lines.gpu.number == Board::kGpuLine);
  Board::Options unnamed;
  unnamed.named_lines = false;
  Board ordered(unnamed);
  GpuLines by_order;
  CHECK(find_lines(ordered.node(), &by_order) && by_order.job.number == Board::kJobLine && by_order.gpu.number == Board::kGpuLine);
  Board::Options none;
  none.lines = false;
  Board silent(none);
  CHECK(!find_lines(silent.node(), &by_order));

  // Properties.
  Board::Options props;
  props.properties = {{"dma-coherent", {}}, {"system-coherency", be32(0)}, {"idvs-group-size", be32(0x20)}, {"quirks-gpu", be32(0x123)},
                      {"quirks-sc", {1, 2}}, {"operating-points-v2", be32(7)}};
  Board with(props);
  const DeviceTreeOptions o = read_options(&with.bus, with.node());
  CHECK(o.dma_coherent && o.system_coherency.has_value() && *o.system_coherency == 0 && *o.idvs_group_size == 0x20 && *o.quirks_gpu == 0x123);
  CHECK(!o.quirks_sc.has_value() && !o.quirks_tiler.has_value() && o.has_opp_table);   // a property of the wrong size is ignored
  const DeviceTreeOptions d = read_options(nullptr, with.node());
  CHECK(!d.dma_coherent && !d.system_coherency.has_value() && !d.has_opp_table);
}

// --- The probe order of 7.1 and its failures

void test_platform_power() {
  Board board;
  const PlatformVariant& variant = *variant_for(board.node());
  {
    MaliValhallJmPlatformPower power(&board.resources, board.node(), variant);
    CHECK(power.power_up() == ResourceStatus::Ok && power.powered() && power.firmware_owned() == 0);
    CHECK(board.log.in_order({"power_on gpu@13000000 ", "reset_release gpu@13000000 ", "clock_enable gpu@13000000 core",
                              "clock_enable gpu@13000000 bus", "supply_enable gpu@13000000 mali"}));
    CHECK(board.alive());
    // System suspend changes nothing on the generic variant.
    CHECK(power.suspend() == ResourceStatus::Ok && board.alive() && board.resources.enable_count(board.node(), "core") == 1);
    board.log.clear();
    power.power_down();
    CHECK(board.log.in_order({"supply_disable gpu@13000000 mali", "clock_disable gpu@13000000 bus", "clock_disable gpu@13000000 core",
                              "reset_assert gpu@13000000 ", "power_off gpu@13000000 "}));
    CHECK(board.resources.all_off() && !board.alive() && board.resources.unbalanced == 0);
  }
  // Every step failing: the status names it, and everything already on is off again.
  struct Case {
    const char* call;
    const char* resource;
    PlatformStep step;
  };
  const Case cases[] = {{"power_on", "", PlatformStep::PowerDomain}, {"reset_release", "", PlatformStep::Reset},
                        {"clock_enable", "core", PlatformStep::CoreClock}, {"clock_enable", "bus", PlatformStep::BusClock},
                        {"supply_enable", "mali", PlatformStep::Supply}};
  for (const Case& c : cases) {
    for (const ResourceStatus status : {ResourceStatus::Failed, ResourceStatus::Timeout, ResourceStatus::NotFound}) {
      Board b;
      b.resources.fail(c.call, c.resource, status);
      MaliValhallJmPlatformPower power(&b.resources, b.node(), *variant_for(b.node()));
      CHECK(power.power_up() == status);
      CHECK(power.failed_step() == c.step && power.failed_status() == status && !power.powered());
      CHECK(b.resources.all_off() && b.resources.unbalanced == 0 && !b.alive());
      CHECK(b.gpu.registers().write_count() == 0);
    }
  }
  // Unsupported: left to the firmware, and the rest goes on.
  {
    Board b;
    b.resources.fail("clock_enable", "bus", ResourceStatus::Unsupported);
    MaliValhallJmPlatformPower power(&b.resources, b.node(), *variant_for(b.node()));
    CHECK(power.power_up() == ResourceStatus::Ok && power.firmware_owned() == platform_step_bit(PlatformStep::BusClock));
    CHECK(b.log.contains("supply_enable gpu@13000000 mali"));
    power.power_down();
    CHECK(b.resources.all_off() && b.resources.unbalanced == 0);
  }
  // No resource control: every step left to the firmware, nothing switched.
  {
    Board b;
    MaliValhallJmPlatformPower power(nullptr, b.node(), *variant_for(b.node()));
    CHECK(power.power_up() == ResourceStatus::Ok && power.firmware_owned() != 0 && b.log.size() == 0);
  }
  // A bus_ace clock, two resets with names, no domain.
  {
    Board::Options o;
    o.clocks = {"core", "bus", "bus_ace"};
    o.resets = {"a", "b"};
    o.domains = {};
    Board b(o);
    MaliValhallJmPlatformPower power(&b.resources, b.node(), *variant_for(b.node()));
    CHECK(power.power_up() == ResourceStatus::Ok);
    CHECK(b.log.in_order({"reset_release gpu@13000000 a", "reset_release gpu@13000000 b", "clock_enable gpu@13000000 core",
                          "clock_enable gpu@13000000 bus", "clock_enable gpu@13000000 bus_ace"}));
    CHECK(!b.log.contains("power_on gpu@13000000 "));
  }
}

void test_mediatek_power() {
  Board::Options o;
  o.compatible = {"mediatek,mt8192-mali", "arm,mali-valhall-jm"};
  o.domains = {"core0", "core1", "core2", "core3", "core4"};
  o.clocks = {""};
  o.resets = {};
  Board board(o);
  MaliValhallJmPlatformPower power(&board.resources, board.node(), *variant_for(board.node()));
  CHECK(power.power_up() == ResourceStatus::Ok && board.alive());
  CHECK(board.log.in_order({"power_on gpu@13000000 core0", "power_on gpu@13000000 core1", "power_on gpu@13000000 core2",
                            "power_on gpu@13000000 core3", "power_on gpu@13000000 core4", "clock_enable gpu@13000000 ",
                            "supply_enable gpu@13000000 mali"}));
  // System suspend: clocks and the regulator off (the supply first back on at resume).
  board.log.clear();
  CHECK(power.suspend() == ResourceStatus::Ok && !board.alive());
  CHECK(board.log.in_order({"supply_disable gpu@13000000 mali", "clock_disable gpu@13000000 "}));
  CHECK(board.resources.supply_count(board.node(), "mali") == 0 && board.resources.powered(board.node(), "core4"));
  board.log.clear();
  CHECK(power.resume() == ResourceStatus::Ok && board.alive());
  CHECK(board.log.in_order({"supply_enable gpu@13000000 mali", "clock_enable gpu@13000000 "}));
  // A resume whose clock fails: the supply goes off again, the device stays suspended.
  CHECK(power.suspend() == ResourceStatus::Ok);
  board.resources.fail("clock_enable", "", ResourceStatus::Failed);
  CHECK(power.resume() == ResourceStatus::Failed && power.failed_step() == PlatformStep::CoreClock);
  CHECK(board.resources.supply_count(board.node(), "mali") == 0);
  power.power_down();
  CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
  // A domain that fails half-way: the ones before it go off again.
  Board second(o);
  second.resources.fail("power_on", "core3", ResourceStatus::Timeout);
  MaliValhallJmPlatformPower failing(&second.resources, second.node(), *variant_for(second.node()));
  CHECK(failing.power_up() == ResourceStatus::Timeout && failing.failed_step() == PlatformStep::PowerDomain);
  CHECK(second.resources.all_off() && second.resources.unbalanced == 0);
}

// --- Through the registry

struct Host {
  hardware::driver::DriverRegistry registry;
  std::unique_ptr<hardware::driver::DriverHost> host;
  Host(Board& board, bool resources = true) {
    register_mali_valhall_jm(registry);
    host = std::make_unique<hardware::driver::DriverHost>(registry, board.services(resources));
  }
};

void test_registry() {
  {
    Board board;
    Host h(board);
    CHECK(h.registry.count() == 1 && h.registry.by_name("mali-valhall-jm") != nullptr);
    const auto started = h.host->start_platform_devices(board.bus);
    CHECK(started.matched == 1 && started.started == 1);
    hardware::driver::IDriverInstance* instance = h.host->instance(0);
    CHECK(instance && contains(instance->status(), "running: Mali-G57, 5 cores, interrupts"));
    hardware::IGpuProbe* probe = instance ? instance->probe() : nullptr;
    CHECK(probe && strcmp(probe->name(), "Arm Mali-G57 r0p1") == 0 && strcmp(probe->status(), "identified") == 0);
    CHECK(probe && probe->start() && probe->resume() && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
    CHECK(board.lines.attached(Board::kJobLine) == 1 && board.lines.attached(Board::kMmuLine) == 1 && board.lines.attached(Board::kGpuLine) == 1);
    // The probe order: resources before the first register access.
    CHECK(board.log.in_order({"power_on gpu@13000000 ", "reset_release gpu@13000000 ", "clock_enable gpu@13000000 core", "supply_enable gpu@13000000 mali"}));
    CHECK(board.gpu.soft_resets() == 1 && board.gpu.violations().empty());
    // System suspend and resume through the host.
    CHECK(h.host->suspend_all() == 1 && contains(instance->status(), "suspended"));
    CHECK(board.gpu.registers().peek(reg::kShaderReady) == 0 && board.gpu.registers().peek(reg::kL2Ready) == 0);
    CHECK(board.gpu.registers().peek(reg::kJobIrqMask) == 0 && board.gpu.registers().peek(reg::kMmuIrqMask) == 0 &&
          board.gpu.registers().peek(reg::kGpuIrqMask) == 0);
    CHECK(h.host->resume_all() == 1 && contains(instance->status(), "running: resumed"));
    CHECK(board.gpu.soft_resets() == 2 && board.gpu.registers().peek(reg::kShaderReady) == 0x1F);
    h.host->stop_all();
    CHECK(board.resources.all_off() && board.resources.unbalanced == 0 && board.lines.total_attached() == 0);
    CHECK(board.arena.live_device_allocations() == 0);
  }
  // Every probe step failing through the registry: start() fails, nothing left on, the GPU never touched.
  for (const char* call : {"power_on", "reset_release", "clock_enable", "supply_enable"}) {
    Board board;
    board.resources.fail(call, "", ResourceStatus::Failed);
    Host h(board);
    const auto started = h.host->start_platform_devices(board.bus);
    CHECK(started.matched == 1 && started.started == 0);
    CHECK(board.resources.all_off() && board.gpu.registers().write_count() == 0 && board.lines.total_attached() == 0);
  }
  // No platform resource control: left to the firmware (here the board is on already).
  {
    Board board;
    board.power_on_by_hand();
    Host h(board, false);
    CHECK(h.host->start_platform_devices(board.bus).started == 1);
    CHECK(contains(h.host->instance(0)->status(), "left to the firmware"));
    h.host->stop_all();
  }
  // No resource control and the firmware left the GPU off: it does not answer, start() fails cleanly.
  {
    Board board;
    Host h(board, false);
    CHECK(h.host->start_platform_devices(board.bus).started == 0);
    CHECK(board.arena.live_device_allocations() == 0 && board.lines.total_attached() == 0);
  }
  // A window that is too small, and G78AE in a 16 KiB window.
  {
    Board::Options o;
    o.window_bytes = 0x1000;
    Board board(o);
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 0 && board.resources.all_off());
  }
  {
    Board::Options o;
    o.gpu.gpu_id = 0x9E450010;   // G78AE (kbase's software model ID)
    Board board(o);
    MaliValhallJmDevice device(board.arena);
    board.power_on_by_hand();
    CHECK(device.start(setup_for(board)) == StartError::WindowTooSmall);
    DeviceSetup big = setup_for(board);
    big.window_bytes = kG78AeWindowBytes;
    CHECK(device.start(big) == StartError::None && device.identity().model->product == Product::G78Ae);
    device.stop();
  }
  // Not a v9 part: refused, powered down again.
  {
    Board::Options o;
    o.gpu.gpu_id = 0x72120000;   // a Bifrost G52
    Board board(o);
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 0 && board.resources.all_off());
  }
  // Unnamed lines in binding order; no lines at all (polled); lines that cannot be attached (polled).
  {
    Board::Options o;
    o.named_lines = false;
    Board board(o);
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 1 && contains(h.host->instance(0)->status(), ", interrupts"));
    h.host->stop_all();
  }
  {
    Board::Options o;
    o.lines = false;
    Board board(o);
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 1 && contains(h.host->instance(0)->status(), ", polled"));
    h.host->stop_all();
  }
  // The MediaTek variant: named domains, AArch64 page tables.
  {
    Board::Options o;
    o.compatible = {"mediatek,mt8188-mali", "arm,mali-valhall-jm"};
    o.domains = {"core0", "core1", "core2"};
    o.gpu.gpu_id = 0x90930010;   // MT8188: product 0x9093, matched as 0x9003
    Board board(o);
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 1);
    CHECK(board.log.in_order({"power_on gpu@13000000 core0", "power_on gpu@13000000 core1", "power_on gpu@13000000 core2"}));
    // AS_TRANSCFG of an enabled AS would say ADRMODE 6; the probe's name says what was identified.
    CHECK(h.host->instance(0)->probe() && contains(h.host->instance(0)->probe()->name(), "Mali-G57"));
    CHECK(h.host->suspend_all() == 1 && !board.alive() && h.host->resume_all() == 1 && board.alive());
    h.host->stop_all();
    CHECK(board.resources.all_off() && board.resources.unbalanced == 0);
  }
}

// --- TTRX_3485 (section 8 and 16): the probe refusal without the blob

void put16(std::vector<uint8_t>& b, size_t at, uint16_t v) { b[at] = uint8_t(v); b[at + 1] = uint8_t(v >> 8); }
void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) { for (int i = 0; i < 4; ++i) b[at + i] = uint8_t(v >> (8 * i)); }
void put64(std::vector<uint8_t>& b, size_t at, uint64_t v) { for (int i = 0; i < 8; ++i) b[at + i] = uint8_t(v >> (8 * i)); }

// A blob with one chain payload (a null job) at 16 MiB, flags WAIT_POWERUP | LOGICAL_SHADER_POWER.
std::vector<uint8_t> make_blob() {
  constexpr uint64_t kChainVa = 0x01000000;
  std::vector<uint8_t> b(32 + 24 + 256, 0);
  put16(b, 0, kBlobSignature);
  put16(b, 2, kBlobVersion);
  put32(b, 4, 8);
  put64(b, 8, kChainVa);
  put32(b, 16, 1);
  put32(b, 20, 32);
  put64(b, 24, kBlobWaitPowerup | kBlobLogicalShaderPower);
  put64(b, 32, kChainVa);
  put32(b, 40, 256);
  put32(b, 44, 0x0F);
  put32(b, 48, 56);
  put32(b, 52, 0);
  MaliValhallJmChainBuilder chain(ByteView(b.data() + 56, 256), kChainVa);
  if (chain.add_null() != ChainError::None) abort();
  return b;
}

void test_workaround() {
  Board::Options o;
  o.gpu.gpu_id = 0x90010000;   // G57 r0p0: TTRX_3485
  {
    Board board(o);
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 0);
    CHECK(board.firmware_reads() == 1 && board.resources.all_off() && board.lines.total_attached() == 0);
    CHECK(board.arena.live_device_allocations() == 0);
  }
  {
    Board board(o);
    board.add_firmware("valhall-1691526.wa", {1, 2, 3});   // malformed
    MaliValhallJmDevice device(board.arena);
    board.power_on_by_hand();
    DeviceSetup setup = setup_for(board);
    setup.firmware = board.services().firmware;
    CHECK(device.start(setup) == StartError::BadWorkaround && device.workaround_error() == BlobError::Truncated);
    CHECK(board.arena.live_device_allocations() == 0 && board.lines.total_attached() == 0);
  }
  {
    Board board(o);
    board.add_firmware("valhall-1691526.wa", make_blob());
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 1);
    CHECK(contains(h.host->instance(0)->status(), "TTRX_3485 workaround"));
    CHECK(board.gpu.jobs_of_type(desc::JobType::kNull) == 1);   // the dummy job ran once after the reset (LOGICAL_SHADER_POWER)
    CHECK(board.gpu.violations().empty());
    h.host->stop_all();
    CHECK(board.resources.all_off() && board.arena.live_device_allocations() == 0);
  }
  // A part without the erratum never asks for the file.
  {
    Board board;
    Host h(board);
    CHECK(h.host->start_platform_devices(board.bus).started == 1 && board.firmware_reads() == 0);
  }
}

// --- 7.6 full device reset

void test_full_reset() {
  Board board;
  board.power_on_by_hand();
  MaliValhallJmDevice device(board.arena);
  CHECK(device.start(setup_for(board)) == StartError::None);
  CHECK(device.coherency().protocol == kCoherencyNone && device.page_tables() == PageTableKind::MaliLpae);
  CHECK(device.line_attached(0) && device.line_attached(1) && device.line_attached(2));
  {
    Context context(board, device);
    CHECK(run_chain(board, device, context, 100));
    // A chain that hangs: the timeout (2 s: one compute context, the 9435 rule), soft stop, the full reset of 7.6, and the GPU works again.
    uint64_t first = 0;
    ChainSubmission hang = context.writes(4096, 2, 7, &first);
    board.gpu.hang_at.push_back(first);
    board.gpu.reset_clears_hangs = true;
    board.gpu.registers().clear_log();
    uint64_t fence = 0;
    CHECK(device.submit(hang, &fence) == SubmitError::None);
    const FenceStatus status = device.wait(1, fence, 5'000'000);
    CHECK(status == FenceStatus::Done || status == FenceStatus::Failed);
    CHECK(device.full_resets() == 1 && device.jobs().timeouts() >= 1);
    using W = drivertest::RegisterModel::Write;
    CHECK(board.gpu.registers().wrote_in_order({W{reg::kGpuIrqMask, 0}, W{reg::kGpuCommand, reg::kGpuCommandSoftReset},
                                                W{reg::kGpuIrqClear, 0xFFFFFFFFu}, W{reg::kGpuIrqMask, kGpuIrqNormalMask},
                                                W{reg::kShaderConfig, kShaderConfigVarAlgorithm}, W{reg::kMmuIrqClear, 0xFFFFFFFFu},
                                                W{reg::kMmuIrqMask, 0xFFFFFFFFu}, W{reg::kL2Pwron, 1}, W{reg::kShaderPwron, 0x1F},
                                                W{reg::kTilerPwron, 1}, W{reg::kJobIrqClear, 0x00070007}, W{reg::kJobIrqMask, 0x00070007}}));
    CHECK(board.gpu.registers().peek(reg::kCoherencyEnable) == kCoherencyNone);
    CHECK(run_chain(board, device, context, 200));
    // A chain with the cycle counter across a reset: the counter runs again afterwards.
    ChainSubmission counted = context.writes(8192, 1, 9, &first);
    counted.cycle_counter = true;
    board.gpu.hang_at.push_back(first);
    CHECK(device.submit(counted, &fence) == SubmitError::None && board.gpu.cycle_counter_running());
    (void)device.wait(1, fence, 5'000'000);
    CHECK(device.full_resets() == 2 && !board.gpu.cycle_counter_running());   // (the chain ended: the counter's last user let go)
    uint32_t starts = 0;
    for (const uint64_t command : board.gpu.registers().writes_to(reg::kGpuCommand)) starts += command == reg::kGpuCommandCycleCountStart;
    CHECK(starts == 2);   // at submission, and again after the reset stopped it
    // The reset itself failing: the device is lost, its chains fail, nothing more is taken.
    board.gpu.hang_at.push_back(first);
    board.gpu.soft_reset_works = false;
    board.gpu.hard_reset_works = false;
    CHECK(device.submit(context.writes(8192, 1, 9), &fence) == SubmitError::None);
    CHECK(device.wait(1, fence, 5'000'000) == FenceStatus::Failed);
    CHECK(device.device_lost() && device.submit(context.writes(0, 1, 1), &fence) == SubmitError::DeviceLost);
  }
  device.stop();
  CHECK(board.lines.total_attached() == 0 && board.arena.live_device_allocations() == 0);
}

// --- The `mmu` line and its deferred part (9.5), through the device

// Polls until `done` (the deferred part may run in its own thread: real time is given to it, at most a second).
template <class Done>
void settle(MaliValhallJmDevice& device, Done&& done) {
  for (int i = 0; i < 10000 && !done(); ++i) {
    device.poll();
    kernel::sleep_us(100);
  }
}

void test_mmu_faults(bool lines) {
  Board board;
  board.power_on_by_hand();
  MaliValhallJmDevice device(board.arena);
  CHECK(device.start(setup_for(board, lines)) == StartError::None);
  {
    Context context(board, device);
    // A write to an address nothing is mapped at: the job fails, the MMU reports the translation fault and disables the AS.
    MaliValhallJmChainBuilder chain(context.job_memory.view(), context.jobs_va);
    CHECK(chain.add_write_value(context.data_va + 64 * MiB, desc::WriteValueType::kImmediate32, 1) == ChainError::None);
    context.job_memory.clean();
    ChainSubmission bad;
    bad.first_job = chain.first();
    bad.vm = &context.vm;
    bad.memory = ConstByteView(context.job_memory.view());
    bad.memory_gpu_address = context.jobs_va;
    uint64_t fence = 0;
    CHECK(device.submit(bad, &fence) == SubmitError::None);
    CHECK(device.wait(1, fence, 1'000'000) == FenceStatus::Failed);
    settle(device, [&] { return device.mmu().fault_count() != 0; });
    const MmuFault fault = device.mmu().last_fault();
    CHECK(device.mmu().fault_count() == 1 && fault.valid && exception_is_translation_fault(fault.status));
    CHECK(fault.address == context.data_va + 64 * MiB && device.mmu().faulty(fault.as));
    CHECK((board.gpu.registers().peek(reg::kMmuIrqMask) & (1u << fault.as)) == 0);   // the faulty AS stays masked
    // The context is given its AS afresh, and works again.
    CHECK(run_chain(board, device, context, 70));
    // A heap grows on its fault instead (9.5 step 3).
    uint64_t heap = 0;
    CHECK(context.vm.map_heap(4 * MiB, &heap) == MapError::None);
    MaliValhallJmChainBuilder grow(context.job_memory.view().subview(8192), context.jobs_va + 8192);
    CHECK(grow.add_write_value(heap + 4096, desc::WriteValueType::kImmediate32, 1) == ChainError::None);
    context.job_memory.clean();
    ChainSubmission into_heap = bad;
    into_heap.first_job = grow.first();
    CHECK(device.submit(into_heap, &fence) == SubmitError::None);
    (void)device.wait(1, fence, 1'000'000);   // (the model fails the job on the first fault; real hardware retries it after the growth)
    settle(device, [&] { return device.mmu().heap_growths() != 0; });
    CHECK(device.mmu().heap_growths() == 1 && context.vm.heap_bytes_backed() == 2 * MiB && device.mmu().fault_count() == 1);
    CHECK(board.gpu.violations().empty());
  }
  device.stop();
}

// --- 15.2 runtime suspend and resume

void test_runtime_pm(bool lines) {
  Board board;
  board.power_on_by_hand();
  MaliValhallJmDevice device(board.arena);
  CHECK(device.start(setup_for(board, lines)) == StartError::None);
  {
    Context context(board, device);
    CHECK(run_chain(board, device, context, 1));
    // The autosuspend: nothing before 50 ms, the power-down after.
    board.time.advance(kAutosuspendUs / 2);
    device.poll();
    CHECK(!device.runtime_suspended());
    board.time.advance(kAutosuspendUs);
    device.poll();
    CHECK(device.runtime_suspended() && device.runtime_suspends() == 1);
    CHECK(board.gpu.registers().peek(reg::kShaderReady) == 0 && board.gpu.registers().peek(reg::kTilerReady) == 0 &&
          board.gpu.registers().peek(reg::kL2Ready) == 0);
    CHECK(board.gpu.registers().peek(reg::kJobIrqMask) == 0 && board.gpu.registers().peek(reg::kMmuIrqMask) == 0 &&
          board.gpu.registers().peek(reg::kGpuIrqMask) == 0);
    // A line that fires while suspended is not this device's.
    if (lines) {
      board.gpu.registers().poke(reg::kJobIrqRawstat, 2);
      CHECK(!board.lines.raise(Board::kJobLine));
      board.gpu.registers().poke(reg::kJobIrqRawstat, 0);
    }
    // A submission wakes it: full reset (7.6) and the chain runs.
    const uint32_t resets = board.gpu.soft_resets();
    CHECK(run_chain(board, device, context, 50));
    CHECK(!device.runtime_suspended() && board.gpu.soft_resets() == resets + 1 && device.full_resets() == 1);
    CHECK(board.gpu.registers().peek(reg::kJobIrqMask) == 0x00070007 && board.gpu.registers().peek(reg::kMmuIrqMask) == 0xFFFFFFFFu);
    // Busy: refused.
    board.gpu.hold_jobs = true;
    uint64_t fence = 0;
    CHECK(device.submit(context.writes(0, 1, 5), &fence) == SubmitError::None);
    CHECK(!device.runtime_suspend() && !device.runtime_suspended());
    board.time.advance(kAutosuspendUs * 2);
    device.poll();
    CHECK(!device.runtime_suspended());
    board.gpu.hold_jobs = false;
    board.gpu.run_slot(1);
    CHECK(device.wait(1, fence, 1'000'000) == FenceStatus::Done);
    // By hand, then a resume whose reset fails: lost.
    CHECK(device.runtime_suspend() && device.runtime_suspended());
    board.gpu.soft_reset_works = false;
    board.gpu.hard_reset_works = false;
    CHECK(!device.runtime_resume() && device.device_lost());
    CHECK(device.submit(context.writes(0, 1, 5), &fence) == SubmitError::DeviceLost);
  }
  device.stop();
  CHECK(board.lines.total_attached() == 0 && board.arena.live_device_allocations() == 0);
}

// --- 15.5 performance counters

void test_counters() {
  Board::Options o;
  o.gpu.shader_present = 0x5;   // cores 0 and 2: core 1's block stays zero
  o.gpu.mem_features = 0x100;   // two L2 slices
  Board board(o);
  board.power_on_by_hand();
  MaliValhallJmDevice device(board.arena);
  CHECK(device.start(setup_for(board)) == StartError::None);
  const uint64_t bytes = device.sample_bytes();
  CHECK(bytes == (2 + 3 + 2) * 256u);
  std::vector<uint8_t> out(bytes, 0xAA);
  CHECK(device.counters_dump(ByteView(out.data(), out.size())) == CounterDump::NoSession);
  CHECK(device.counters_start(4) == CounterStart::BadSet);
  CHECK(device.counters_start(1) == CounterStart::Ok && device.counters_active() && device.counters_start(0) == CounterStart::Busy);
  const uint32_t config = static_cast<uint32_t>(board.gpu.registers().peek(reg::kPrfcntConfig));
  CHECK((config & 0xF) == kPrfcntModeManual && ((config >> 8) & 3) == 1);
  const uint32_t as = (config >> 4) & 0xF;
  CHECK(board.gpu.registers().peek(reg::kPrfcntJmEn) == 0xFFFFFFFFu && board.gpu.registers().peek(reg::kPrfcntShaderEn) == 0xFFFFFFFFu &&
        board.gpu.registers().peek(reg::kPrfcntTilerEn) == 0xFFFFFFFFu && board.gpu.registers().peek(reg::kPrfcntMmuL2En) == 0xFFFFFFFFu);
  CHECK(board.gpu.cycle_counter_running() && device.mmu().users(as) == 1);
  CHECK(device.counters_dump(ByteView(out.data(), 100)) == CounterDump::ShortBuffer);
  const uint32_t cleans = board.gpu.cleans();
  CHECK(device.counters_dump(ByteView(out.data(), out.size())) == CounterDump::Ok);
  CHECK(board.gpu.cleans() == cleans + 1);   // not ACE: a clean before the CPU reads
  const ConstByteView sample(out.data(), out.size());
  for (uint32_t block = 0; block < 7; ++block) {
    const bool absent = block == 5;   // jm, tiler, L2 0, L2 1, core 0, core 1 (absent), core 2
    CHECK(le32(sample, block * 256 + 8) == (absent ? 0u : 0xFFFFFFFFu));
    CHECK(le32(sample, block * 256 + 16) == (absent ? 0u : ((1u << 20) | (block << 8) | 4u)));
    CHECK(le32(sample, block * 256 + 252) == (absent ? 0u : ((1u << 20) | (block << 8) | 63u)));
  }
  CHECK(board.gpu.registers().writes_to(reg::kPrfcntBase).size() == 1);
  // A session keeps the GPU awake.
  board.time.advance(kAutosuspendUs * 2);
  device.poll();
  CHECK(!device.runtime_suspended() && !device.runtime_suspend());
  // Timeout: the sample never completes (1 s).
  board.gpu.sample_completes = false;
  const uint64_t before = board.time.now_us();
  CHECK(device.counters_dump(ByteView(out.data(), out.size())) == CounterDump::Timeout);
  CHECK(board.time.now_us() - before >= kCounterDumpTimeoutUs);
  // A reset during the sample: interrupted, and the counters are enabled again afterwards.
  board.time.at(100, [&] { (void)device.full_reset(); });
  CHECK(device.counters_dump(ByteView(out.data(), out.size())) == CounterDump::Interrupted);
  CHECK((board.gpu.registers().peek(reg::kPrfcntConfig) & 0xF) == kPrfcntModeManual && board.gpu.cycle_counter_running());
  board.gpu.sample_completes = true;
  CHECK(device.counters_dump(ByteView(out.data(), out.size())) == CounterDump::Ok);
  CHECK(le32(ConstByteView(out.data(), out.size()), 8) == 0xFFFFFFFFu);
  // Stop: mode off, enables 0, the cycle counter and the AS given back.
  device.counters_stop();
  CHECK(!device.counters_active() && board.gpu.registers().peek(reg::kPrfcntConfig) == 0 && board.gpu.registers().peek(reg::kPrfcntJmEn) == 0);
  CHECK(!board.gpu.cycle_counter_running());
  CHECK(board.gpu.violations().empty());
  // Allocation failure at every step of a session start.
  bool started = false;
  for (uint32_t n = 0; n < 32 && !started; ++n) {
    const uint64_t heap = board.arena.live_heap_allocations(), dma = board.arena.live_device_allocations();
    board.arena.fail_after(n);
    const CounterStart result = device.counters_start(0);
    board.arena.clear_failures();
    if (result == CounterStart::Ok) {
      device.counters_stop();
      CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == dma);
      CHECK(n >= 2);   // (the VM, its root table and the buffer come first)
      started = true;
      continue;
    }
    CHECK(result == CounterStart::OutOfMemory);
    CHECK(board.arena.live_heap_allocations() == heap && board.arena.live_device_allocations() == dma);
  }
  CHECK(started);
  device.stop();
  CHECK(board.arena.live_device_allocations() == 0);
}

// --- HW_ISSUE_9435: one compute context gets the longer timeout

void test_9435() {
  Board board;
  board.power_on_by_hand();
  MaliValhallJmDevice device(board.arena);
  CHECK(device.start(setup_for(board)) == StartError::None);
  {
    Context one(board, device), two(board, device);
    board.gpu.reset_clears_hangs = true;
    uint64_t first = 0, fence = 0;
    ChainSubmission hang = one.writes(0, 1, 3, &first);
    board.gpu.hang_at.push_back(first);
    CHECK(device.submit(hang, &fence) == SubmitError::None);
    CHECK(device.jobs().job_timeout_us() == kJobTimeoutUs * k9435TimeoutFactor);
    CHECK(device.wait(1, fence, kJobTimeoutUs + 100'000) == FenceStatus::TimedOut && device.full_resets() == 0);
    CHECK(device.wait(1, fence, 4 * kJobTimeoutUs) != FenceStatus::TimedOut && device.full_resets() == 1);
    // Two contexts: the plain 500 ms.
    ChainSubmission a = one.writes(4096, 1, 3, &first);
    board.gpu.hang_at.push_back(first);
    uint64_t fence_a = 0, fence_b = 0;
    board.gpu.hold_jobs = true;
    CHECK(device.submit(a, &fence_a) == SubmitError::None);
    CHECK(device.submit(two.writes(0, 1, 4), &fence_b) == SubmitError::None);
    CHECK(device.jobs().job_timeout_us() == kJobTimeoutUs);
    board.gpu.hold_jobs = false;
    board.gpu.run_slot(1);
    (void)device.wait(1, fence_b, 4 * kJobTimeoutUs);
    CHECK(device.full_resets() == 2);
  }
  device.stop();
}

// --- TTRX_3076: a JOB_BUS_FAULT resets the GPU on the parts with the erratum, and only there

void test_bus_fault_reset() {
  for (const uint32_t gpu_id : {0x90010010u /* G57 r0p1: TTRX_3076 */, 0x92041010u /* G68 r1p1: not */}) {
    Board::Options o;
    o.gpu.gpu_id = gpu_id;
    Board board(o);
    board.power_on_by_hand();
    MaliValhallJmDevice device(board.arena);
    CHECK(device.start(setup_for(board)) == StartError::None);
    CHECK(device.identity().has(Erratum::Ttrx3076) == (gpu_id == 0x90010010u));
    {
      Context context(board, device);
      uint64_t first = 0, fence = 0;
      ChainSubmission faulting = context.writes(0, 1, 1, &first);
      board.gpu.fail_at.push_back({first, kJsStatusJobBusFault});
      CHECK(device.submit(faulting, &fence) == SubmitError::None);
      CHECK(device.wait(1, fence, 1'000'000) == FenceStatus::Failed);
      device.poll();
      CHECK(device.full_resets() == (gpu_id == 0x90010010u ? 1u : 0u));
      board.gpu.fail_at.clear();
      CHECK(run_chain(board, device, context, 30));
    }
    device.stop();
  }
}

// --- start() with memory running out at every allocation

void test_start_allocation_failures() {
  bool reached = false;
  uint32_t failures = 0;
  for (uint32_t n = 0; n < 200 && !reached; ++n) {
    Board board;
    board.power_on_by_hand();
    MaliValhallJmDevice device(board.arena);
    board.arena.fail_after(n);
    const StartError error = device.start(setup_for(board));
    board.arena.clear_failures();
    if (error == StartError::None) {
      Context context(board, device);
      CHECK(run_chain(board, device, context, 11));
      reached = true;
      continue;
    }
    ++failures;
    CHECK(error == StartError::OutOfMemory || error == StartError::PowerOnFailed);
    CHECK(board.arena.live_device_allocations() == 0 && board.arena.live_heap_allocations() == 0 && board.lines.total_attached() == 0);
    CHECK(board.gpu.registers().peek(reg::kShaderReady) == 0);
  }
  CHECK(reached && failures == 3);   // GPU control, the MMU, the job manager (no device memory until a context maps something)
}

#ifndef MALI_JM_NO_THREADS
// --- Several threads, the housekeeping thread running.
void test_threads() {
  Board board;
  board.power_on_by_hand();
  MaliValhallJmDevice device(board.arena);
  DeviceSetup setup = setup_for(board);
  setup.start_housekeeping = true;
  CHECK(device.start(setup) == StartError::None && device.threaded());
  {
    std::vector<std::unique_ptr<Context>> contexts;
    for (int t = 0; t < 4; ++t) contexts.push_back(std::make_unique<Context>(board, device));
    std::atomic<uint32_t> failures{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
      workers.emplace_back([&, t] {
        for (uint32_t i = 0; i < 40; ++i) {
          uint64_t fence = 0;
          if (device.submit(contexts[t]->writes(0, 4, 1000 * t + i), &fence) != SubmitError::None ||
              device.wait(1, fence, 5'000'000) != FenceStatus::Done) {
            ++failures;
          }
          if ((i % 10) == 0) board.time.advance(kAutosuspendUs);   // let the housekeeping suspend between bursts
        }
      });
    }
    for (std::thread& w : workers) w.join();
    CHECK(failures.load() == 0);
    CHECK(board.gpu.violations().empty());
  }
  device.stop();
  CHECK(board.lines.total_attached() == 0);
}
#endif

}  // namespace

// --- Protected mode (15.7): counters off, power down, ACE dropped, the command, and the reset that leaves

void test_protected_mode() {
  {
    Board board;
    board.power_on_by_hand();
    MaliValhallJmDevice device(board.arena);
    CHECK(device.start(setup_for(board)) == StartError::None);
    Context context(board, device);
    CHECK(device.counters_start(0) == CounterStart::Ok);
    std::vector<uint8_t> out(device.sample_bytes(), 0);
    const uint32_t resets = device.full_resets();
    uint64_t fence = 0, first = 0;
    ChainSubmission chain = context.writes(0, 2, 70, &first);
    chain.protected_mode = true;
    CHECK(device.submit(chain, &fence) == SubmitError::None);
    CHECK(device.wait(1, fence, 1'000'000) == FenceStatus::Done);
    CHECK(context.word(0) == 70 && context.word(1) == 71);
    CHECK(device.last_protected_result() == ProtectedResult::Ok && board.gpu.protected_entries() == 1 && board.gpu.in_protected_mode());
    CHECK(device.jobs().protected_mode());
    // The counters are off while protected; a dump says so.
    CHECK((board.gpu.registers().peek(reg::kPrfcntConfig) & 0xF) == 0);
    CHECK(device.counters_dump(ByteView(out.data(), out.size())) == CounterDump::ProtectedMode);
    // The cores came back up through the normal sequence for the protected chain.
    CHECK(board.gpu.registers().peek(reg::kShaderReady) == board.gpu.config().shader_present);
    // A normal chain: the reset takes the GPU out, the counters and the configuration come back.
    CHECK(run_chain(board, device, context, 300));
    CHECK(!board.gpu.in_protected_mode() && !device.jobs().protected_mode() && device.full_resets() == resets + 1);
    CHECK(device.protected_exit_warnings() == 0);
    CHECK((board.gpu.registers().peek(reg::kPrfcntConfig) & 0xF) == kPrfcntModeManual);
    CHECK(device.counters_dump(ByteView(out.data(), out.size())) == CounterDump::Ok);
    device.counters_stop();
    CHECK(board.gpu.violations().empty());
  }
  {
    // GPU_STATUS never reports protected mode: the GPU is reset back, the protected chain fails, normal work goes on.
    Board board;
    board.power_on_by_hand();
    board.gpu.protected_mode_works = false;
    MaliValhallJmDevice device(board.arena);
    CHECK(device.start(setup_for(board)) == StartError::None);
    Context context(board, device);
    const uint32_t resets = device.full_resets();
    uint64_t fence = 0;
    ChainSubmission chain = context.writes(0, 1, 5);
    chain.protected_mode = true;
    CHECK(device.submit(chain, &fence) == SubmitError::None);
    CHECK(device.wait(1, fence, 1'000'000) == FenceStatus::Failed);
    CHECK(device.last_protected_result() == ProtectedResult::NoAck && device.full_resets() == resets + 1);
    CHECK(device.jobs().protected_refusals() == 1 && !device.jobs().protected_mode());
    CHECK(run_chain(board, device, context, 40));
    CHECK(board.gpu.violations().empty());
  }
  for (bool g68 : {false, true}) {
    // ACE coherency: G57 has GPU2017_1336, which rules protected mode out; G68 drops to ACE-Lite for it and gets ACE back with the exit's reset.
    Board::Options o;
    o.gpu = g68 ? FakeMaliValhallJmGpu::g68_r1p1() : FakeMaliValhallJmGpu::g57_r0p1();
    o.gpu.coherency_features = 0x3;
    Board board(o);
    board.power_on_by_hand();
    MaliValhallJmDevice device(board.arena);
    DeviceSetup setup = setup_for(board);
    setup.options.system_coherency = 1u;
    CHECK(device.start(setup) == StartError::None);
    CHECK(device.coherency().protocol == kCoherencyAce);
    Context context(board, device);
    uint64_t fence = 0;
    ChainSubmission chain = context.writes(0, 1, 8);
    chain.protected_mode = true;
    CHECK(device.submit(chain, &fence) == SubmitError::None);
    if (!g68) {
      CHECK(device.wait(1, fence, 1'000'000) == FenceStatus::Failed);
      CHECK(device.last_protected_result() == ProtectedResult::Unsupported && board.gpu.protected_entries() == 0);
      CHECK(board.gpu.registers().peek(reg::kCoherencyEnable) == kCoherencyAce);
    } else {
      CHECK(device.wait(1, fence, 1'000'000) == FenceStatus::Done);
      CHECK(device.last_protected_result() == ProtectedResult::Ok && board.gpu.in_protected_mode());
      CHECK(board.gpu.registers().peek(reg::kCoherencyEnable) == kCoherencyAceLite);
      CHECK(run_chain(board, device, context, 90));
      CHECK(board.gpu.registers().peek(reg::kCoherencyEnable) == kCoherencyAce && !board.gpu.in_protected_mode());
    }
    CHECK(board.gpu.violations().empty());
  }
}

// --- PROTECTED_DEBUG_MODE: a GPU fault in protected mode has a usable address only with debug enabled

void test_protected_fault_address() {
  Board board;
  board.power_on_by_hand();
  MaliValhallJmDevice device(board.arena);
  CHECK(device.start(setup_for(board)) == StartError::None);
  for (uint32_t debug : {0u, 1u, 2u}) {
    CHECK(device.full_reset());   // the mask the previous fault cleared comes back
    // debug 2: not in protected mode at all.
    board.gpu.registers().poke_bits(reg::kGpuStatus, (debug < 2 ? 1u << 7 : 0u) | (debug == 1 ? 1u << 8 : 0u));
    const uint32_t before = device.gpu().fault_count();
    board.gpu.raise_gpu_fault(0x88, 0x1000, false);
    (void)device.gpu().handle_interrupt();
    const GpuFault fault = device.gpu().last_fault();
    CHECK(device.gpu().fault_count() == before + 1);
    CHECK(fault.valid && fault.in_protected_mode == (debug < 2) && fault.address_valid == (debug != 0) && fault.address == 0x1000);
  }
  device.stop();
}

int main() {
  test_table();
  test_platform_power();
  test_mediatek_power();
  test_registry();
  test_workaround();
  test_full_reset();
  test_mmu_faults(true);
  test_mmu_faults(false);
  test_runtime_pm(true);
  test_runtime_pm(false);
  test_counters();
  test_9435();
  test_protected_mode();
  test_protected_fault_address();
  test_bus_fault_reset();
  test_start_allocation_failures();
#ifndef MALI_JM_NO_THREADS
  test_threads();
#endif
  if (g_failed.load() != 0) {
    printf("MaliValhallJmDeviceTest: %d failures\n", g_failed.load());
    return 1;
  }
  printf("MaliValhallJmDeviceTest: all passed\n");
  return 0;
}
