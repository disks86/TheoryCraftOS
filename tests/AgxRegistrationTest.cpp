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

// The AGX unit through the driver registry (DriverArchitecture.md 3.14): register_agx's description and patterns, the factory's checks, and
// a whole board as the kernel sees one. The devicetree is a real blob published through a UEFI configuration table, read by FdtPlatformBus;
// the reserved-memory regions sit at the addresses of test buffers (DmaMemory's one-to-one convention holds on the host too); the `asc` and
// `sgx` windows are the coprocessor model and a register model lent through IRegisterSpaceSource; the firmware model answers the RTKit boot
// and INIT. Checked: start() runs the bring-up of 7.2 and attaches the render node, status() names each failed step and a failed start
// leaves nothing (no allocation, power domain off, no interrupt attached), stop() runs the RTKit stop sequence, suspend is refused, probe().
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAgxAsc.hpp"
#include "FakeAgxFirmware.hpp"
#include "FakeAgxPowerTree.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeResourceControl.hpp"
#include "RegisterModel.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FdtPlatformBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxRegistration.hpp"
#include "uefi.hpp"

using namespace hardware;
using namespace hardware::agx;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct RecordingTlb final : IAgxTlb {
  uint32_t calls = 0;
  void invalidate_all() override { ++calls; }
  void invalidate_asid(uint64_t) override { ++calls; }
  void invalidate_page(uint64_t) override { ++calls; }
  void invalidate_range(uint64_t) override { ++calls; }
  void sync() override { ++calls; }
};
struct Counter final : IAgxCounter {
  uint64_t ticks() const override { return 24000000; }
};
RecordingTlb g_tlb;
Counter g_counter;
bool g_cpu_missing = false;

}  // namespace

// The host's CPU (AgxCpu.cpp is the AArch64 kernel's).
AgxCpu hardware::agx::agx_cpu() { return g_cpu_missing ? AgxCpu{} : AgxCpu{&g_tlb, &g_counter}; }

namespace {

constexpr uint64_t kAscBase = 0x206400000ull, kSgxBase = 0x204000000ull, kMailboxBase = kAscBase + reg::kMailboxBase;
constexpr uint32_t kMailboxPhandle = 30, kRegionPhandle0 = 20, kPmgrPhandle = 40, kAicPhandle = 50;
constexpr const char* kRegionNodes[kRegionCount] = {"uat-ttbs", "uat-pagetables", "uat-handoff", "hw-cal-a", "hw-cal-b", "globals"};

struct Spaces final : driver::IRegisterSpaceSource {
  driver::IRegisterSpace* asc = nullptr;
  driver::IRegisterSpace* sgx = nullptr;
  std::vector<std::pair<uint64_t, uint64_t>> opened;
  driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    opened.push_back({physical, bytes});
    if (physical == kAscBase && bytes <= 0x40000) return asc;
    if (physical == kSgxBase && bytes <= reg::kSgxBytes) return sgx;
    return nullptr;
  }
};

uint64_t sign_extend44(uint64_t address) { return (address & (uint64_t{1} << 43)) ? address | ~((uint64_t{1} << 44) - 1) : address; }

// What a board is built with, and what to break.
struct BoardOptions {
  Soc soc = Soc::T8103;
  FirmwareLayout layout{GpuLayout::G13, FirmwareVersion::V13_5};
  uint32_t compat[3] = {13, 5, 0};
  const char* compatible = "apple,agx-t8103";
  const char* generation = "apple,agx-g13g";
  uint64_t mailbox_offset = reg::kMailboxBase;
  bool disable_globals = false;
  bool hw_cal_size = true;      // debug,hw-cal-a-size and -b-size
  bool omit_power = false;      // apple,power-sample-period left out
  bool power_domain = true;
  bool publish_tree = true;
  bool second_gpu_node = false;  // two nodes with the same name and compatible: the blob is not the bus's
};

// One machine: the tree, the memory the bootloader placed, the device models, the platform services.
struct Board {
  BoardOptions o;
  DmaArena arena{256ull << 20};   // (MAP_32BIT space is 2 GB: tests keep one board at a time)
  FakeDriverTime time;
  FakeAgxAsc asc;
  RegisterModel sgx{"sgx", reg::kSgxBytes, nullptr, true};
  driver::DmaBuffer regions[kRegionCount];
  std::vector<uint8_t> blob;
  efi::ConfigurationTable table[1] = {};
  efi::SystemTable system_table = {};
  driver::FdtPlatformBus bus{arena};
  Spaces spaces;
  EventLog events;
  FakeResourceControl resources{events};
  FakeInterruptLines lines{&events};
  FakeAgxFirmware firmware;
  driver::DriverRegistry registry;
  driver::DriverServices services;
  AgxInstance* instance = nullptr;
  uint64_t base_device = 0, base_heap = 0;

  explicit Board(BoardOptions options = {})
      : o(options), firmware(asc, o.layout.version >= FirmwareVersion::V13_0B4, device_control_message_bytes(o.layout)) {
    identity_registers();
    const uint64_t sizes[kRegionCount] = {0x4000, 0x8000, 0x4000, 0x4000, 0x8000, 0x4000};
    for (uint32_t r = 0; r < kRegionCount; ++r)
      if (!regions[r].allocate(arena, sizes[r], 0x4000)) abort();
    memcpy(regions[2].view().data() + 0x8, &AgxHandoff::kMagic, 8);
    blob = make_tree(tree_options());
    table[0].vendor_guid = {0xb1b621d5, 0xf19c, 0x41a5, {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};
    table[0].vendor_table = blob.data();
    system_table.configuration_table = table;
    system_table.number_of_table_entries = o.publish_tree ? 1 : 0;
    if (!bus.build(ConstByteView(blob.data(), blob.size()))) abort();
    spaces.asc = &asc;
    spaces.sgx = &sgx;
    firmware.translate = [this](uint64_t va, uint64_t bytes) { return translate(va, bytes); };
    firmware.handoff = regions[2].view().data();
    asc.resolve = [this](uint64_t iova, uint64_t bytes) { return translate(sign_extend44(iova), bytes); };
    register_agx(registry);
    services.allocator = &arena;
    services.register_spaces = &spaces;
    services.time = &time;
    services.resources = &resources;
    services.platform = &bus;
    services.system_table = &system_table;
    base_device = arena.live_device_allocations();
    base_heap = arena.live_heap_allocations();
  }

  void identity_registers() {
    const ChipConfig& chip = chip_config(o.soc);
    for (uint64_t offset : {reg::kIdVersion, reg::kIdUnk08, reg::kIdCounts1, reg::kIdCounts2, reg::kIdUnk18, reg::kIdClusters}) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG13) sgx.define(offset).read_only();
    for (uint64_t offset : reg::kCoreMaskG14X) sgx.define(offset).read_only();
    for (uint64_t offset : {reg::kFaultInfo, reg::kFaultInfoG14X, reg::kFaultAddrG14X}) sgx.define(offset);
    const uint32_t generation = o.layout.gpu == GpuLayout::G13 ? 4 : 5;
    sgx.poke(reg::kIdVersion, (generation << 24) | (2u << 16) | (0x11u << 8));
    sgx.poke(reg::kIdClusters, uint32_t{chip.max_num_clusters} << 12);
    sgx.poke(reg::kIdCounts1, chip.max_num_cores);
    sgx.poke(reg::kIdCounts2, uint32_t{chip.max_num_gps} << 16);
    sgx.poke(reg::kCoreMaskG13[0], (1u << chip.max_num_cores) - 1);
  }

  TreeOptions tree_options() {
    TreeOptions t = options_for(o.soc);
    t.gpu_name = "gpu@206400000";
    if (o.omit_power) t.omit = "apple,power-sample-period";
    t.root_nodes = [this](FdtBuilder& b) {
      b.begin_node("reserved-memory");
      b.prop_u32("#address-cells", 2).prop_u32("#size-cells", 2).prop_empty("ranges");
      for (uint32_t r = 0; r < kRegionCount; ++r) {
        const uint64_t base = regions[r].bus(), bytes = regions[r].view().size();
        b.begin_node(std::string(kRegionNodes[r]) + "@0");
        b.prop_u32("phandle", kRegionPhandle0 + r);
        b.prop_cells("reg", {uint32_t(base >> 32), uint32_t(base), uint32_t(bytes >> 32), uint32_t(bytes)});
        b.prop_string("status", r == 5 && o.disable_globals ? "disabled" : "okay");
        b.end_node();
      }
      b.end_node();
      b.begin_node("power-controller@23b7003f8");
      b.prop_string("compatible", "apple,t8103-pmgr-pwrstate").prop_u32("phandle", kPmgrPhandle).prop_u32("#power-domain-cells", 0);
      b.prop_cells("reg", {0x2, 0x3b7003f8, 0, 8});
      b.end_node();
      b.begin_node("interrupt-controller@23b100000");
      b.prop_string("compatible", "apple,aic").prop_empty("interrupt-controller").prop_u32("#interrupt-cells", 3).prop_u32("phandle", kAicPhandle);
      b.prop_cells("reg", {0x2, 0x3b100000, 0, 0x8000});
      b.end_node();
      const uint64_t mailbox = kAscBase + o.mailbox_offset;
      b.begin_node("mbox@" + hex(mailbox));
      b.prop_strings("compatible", {"apple,t8103-asc-mailbox", "apple,asc-mailbox-v4"}).prop_u32("phandle", kMailboxPhandle);
      b.prop_cells("reg", {uint32_t(mailbox >> 32), uint32_t(mailbox), 0, 0x4000});
      b.prop_u32("interrupt-parent", kAicPhandle);
      b.prop_cells("interrupts", {0, 575, 4, 0, 576, 4, 0, 577, 4, 0, 578, 4});
      b.prop_strings("interrupt-names", {"send-empty", "send-not-empty", "recv-empty", "recv-not-empty"});
      b.end_node();
      if (o.second_gpu_node) {
        b.begin_node("gpu@206400000");
        b.prop_strings("compatible", {o.compatible, o.generation});
        b.end_node();
      }
    };
    t.gpu_properties = [this](FdtBuilder& b) {
      b.prop_strings("compatible", {o.compatible, o.generation});
      b.prop_cells("reg", {0x2, 0x06400000, 0, 0x40000, 0x2, 0x04000000, 0, 0x1000000}).prop_strings("reg-names", {"asc", "sgx"});
      b.prop_cells("mboxes", {kMailboxPhandle});
      if (o.power_domain) b.prop_cells("power-domains", {kPmgrPhandle});
      std::vector<uint32_t> phandles;
      for (uint32_t r = 0; r < kRegionCount; ++r) phandles.push_back(kRegionPhandle0 + r);
      b.prop_cells("memory-region", phandles).prop_strings("memory-region-names", {"ttbs", "pagetables", "handoff", "hw-cal-a", "hw-cal-b", "globals"});
      b.prop_cells("apple,firmware-compat", {o.compat[0], o.compat[1], o.compat[2]});
      b.prop_cells("apple,firmware-abi", {o.compat[0], o.compat[1], o.compat[2]});
      if (o.hw_cal_size) {
        b.prop_u32("debug,hw-cal-a-size", 0x100);
        b.prop_u32("debug,hw-cal-b-size", 0x100);
      }
    };
    return t;
  }
  static std::string hex(uint64_t value) {
    char text[24];
    snprintf(text, sizeof(text), "%llx", static_cast<unsigned long long>(value));
    return text;
  }

  uint8_t* translate(uint64_t va, uint64_t bytes) {
    if (bytes == 0 || !instance || !instance->gpu().has_space()) return nullptr;
    AgxFirmwareSpace& space = instance->gpu().space();
    const Optional<uint64_t> first = space.translate(va), last = space.translate(va + bytes - 1);
    if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) return nullptr;
    return driver::dma_pointer(first.value());
  }

  const driver::PlatformDevice* gpu_device() const { return bus.find_compatible(o.compatible); }

  // The factory the registry hands the GPU node to.
  UniquePointer<driver::IDriverInstance> create() {
    const driver::PlatformDevice* device = gpu_device();
    if (!device) return UniquePointer<driver::IDriverInstance>();
    const driver::DriverRegistry::Match match = registry.match_platform(*device);
    if (!match) return UniquePointer<driver::IDriverInstance>();
    driver::DriverBindContext context;
    context.services = services;
    context.platform_device = device;
    context.match_index = match.match_index;
    UniquePointer<driver::IDriverInstance> made = match.description->create(context);
    // Every instance the factory makes is an AgxInstance.
    instance = static_cast<AgxInstance*>(made.get());
    return made;
  }

  bool nothing_left() const { return arena.live_device_allocations() == base_device && arena.live_heap_allocations() == base_heap; }
  bool powered() const { return gpu_device() && resources.powered(*gpu_device()); }
};

bool contains(const char* text, const char* part) { return text && strstr(text, part) != nullptr; }

void test_description() {
  driver::DriverRegistry registry;
  register_agx(registry);
  CHECK(registry.count() == 1);
  const driver::DriverDescription* description = registry.by_name("agx");
  CHECK(description && description->kind == driver::DriverKind::Gpu && description->create != nullptr);
  CHECK(agx_compatibles().size() == 2 * kSocCount);
  // Every chip of 1.1, by either spelling, and nothing else.
  for (const ChipInfo& chip : kChips) {
    bool asahi = false, mainline = false;
    for (const StringView& name : agx_compatibles()) {
      asahi |= name.equals(chip.asahi_compatible);
      mainline |= name.equals(chip.mainline_compatible);
    }
    CHECK(asahi && mainline);
  }
  for (const StringView& name : agx_compatibles()) {
    Soc soc;
    CHECK(chip_for_compatible(name, &soc));
  }
  driver::PlatformDevice node;
  node.compatible[0].assign("apple,agx-g14g");
  node.compatible_count = 1;
  CHECK(registry.match_platform(node).description == description);
  node.compatible[0].assign("apple,agx-g15g");
  CHECK(!registry.match_platform(node));
  node.compatible[0].assign("apple,t8103-asc-mailbox");
  CHECK(!registry.match_platform(node));
}

void test_factory_checks() {
  {
    Board board;
    CHECK(board.create());
    board.instance = nullptr;
  }
  // Each service the unit cannot do without.
  for (int missing = 0; missing < 4; ++missing) {
    Board b;
    if (missing == 0) b.services.allocator = nullptr;
    if (missing == 1) b.services.time = nullptr;
    if (missing == 2) b.services.platform = nullptr;
    if (missing == 3) g_cpu_missing = true;
    CHECK(!b.create());
    g_cpu_missing = false;
  }
  // A PCI function or no device at all.
  Board board;
  const driver::DriverDescription* description = board.registry.by_name("agx");
  driver::DriverBindContext context;
  context.services = board.services;
  CHECK(description && !description->create(context));
}

void test_start_and_stop() {
  Board board;
  UniquePointer<driver::IDriverInstance> made = board.create();
  CHECK(made);
  if (!made) return;
  AgxInstance& agx = *board.instance;
  CHECK(strcmp(agx.status(), "not started") == 0 && agx.probe() == nullptr && agx.device() == nullptr);
  CHECK(agx.start());
  printf("status: %s\n", agx.status());
  CHECK(agx.running() && agx.gpu().running());
  CHECK(contains(agx.status(), "running: Apple M1 (G13G") && contains(agx.status(), "T8103") && contains(agx.status(), "firmware 13.5.0") && contains(agx.status(), "polled"));
  // m1n1's blobs are not what the unit built (they are zero here): the first mismatch is logged and reported.
  CHECK(contains(agx.status(), "calibration differs"));
  CHECK(agx.binding().soc == Soc::T8103 && agx.binding().layout.version == FirmwareVersion::V13_5);
  CHECK(agx.binding().region(AgxRegion::Handoff).base == board.regions[2].bus());
  CHECK(agx.power().power_sample_period == 8);
  // The windows: asc (with the mailbox at +0x8000) and sgx, through the lent register models.
  bool asc = false, sgx = false;
  for (const auto& [physical, bytes] : board.spaces.opened) {
    asc |= physical == kAscBase && bytes == 0x40000;
    sgx |= physical == kSgxBase && bytes == reg::kSgxBytes;
  }
  CHECK(asc && sgx);
  CHECK(board.asc.running_bit());
  CHECK(board.firmware.init_seen() && board.firmware.violations().empty());
  CHECK(board.powered());
  CHECK(g_tlb.calls != 0);
  // The render node.
  AgxDevice* device = agx.device();
  CHECK(device && device->attached() && device->params().gpu_generation == 13);
  // The probe.
  IGpuProbe* probe = agx.probe();
  CHECK(probe && strcmp(probe->name(), agx.product().data()) == 0 && contains(probe->name(), "G13G"));
  CHECK(probe && probe->start() && probe->resume() && probe->vram_bytes() == 0 && probe->temperature_millicelsius() == -1);
  CHECK(probe && probe->status() == agx.status());
  CHECK(agx.start());   // twice: nothing happens
  CHECK(board.firmware.init_count() == 1);

  // Suspend is refused (15.3: no restart is known) and the GPU stays as it was.
  CHECK(!agx.suspend());
  CHECK(contains(agx.status(), "suspend refused") && agx.running() && agx.gpu().running());
  CHECK(agx.resume());

  agx.stop();
  CHECK(strcmp(agx.status(), "stopped") == 0 && !agx.running() && agx.probe() == nullptr && agx.device() == nullptr);
  // 15.3: the AP and IOP quiesced, the GPU endpoints stopped.
  CHECK(board.asc.ap_state() == 0x10 && board.asc.iop_state() == 0x10);
  CHECK(board.asc.stopped(0x20) && board.asc.stopped(0x21));
  CHECK(!board.powered() && board.resources.unbalanced == 0);
  // Only the instance itself (allocated by the factory) is left.
  CHECK(board.arena.live_device_allocations() == board.base_device && board.arena.live_heap_allocations() == board.base_heap + 1);
  CHECK(agx.suspend() && agx.resume());   // stopped: nothing to do
  agx.stop();                             // twice: nothing happens
  board.instance = nullptr;
}

// A G14 board, no size properties (no comparison) and no power domain.
void test_other_board() {
  BoardOptions o;
  o.soc = Soc::T8112;
  o.layout = {GpuLayout::G14, FirmwareVersion::V13_5};
  o.compatible = "apple,agx-t8112";
  o.generation = "apple,agx-g14g";
  o.hw_cal_size = false;
  o.power_domain = false;
  Board board(o);
  UniquePointer<driver::IDriverInstance> made = board.create();
  CHECK(made && board.instance->start());
  if (!made) return;
  printf("status: %s\n", board.instance->status());
  CHECK(contains(board.instance->status(), "G14G") && contains(board.instance->status(), "firmware 13.5.0"));
  CHECK(!contains(board.instance->status(), "calibration"));
  CHECK(board.instance->gpu().calibration_mismatch(0) == AgxGpu::kNoMismatch);
  CHECK(board.resources.power_count(*board.gpu_device()) == 0);
  made = UniquePointer<driver::IDriverInstance>();   // destroyed while running: it stops
  board.instance = nullptr;
  CHECK(board.nothing_left() && board.asc.ap_state() == 0x10);
}

void test_interrupts() {
  Board board;
  board.services.interrupts = &board.lines;
  UniquePointer<driver::IDriverInstance> made = board.create();
  CHECK(made && board.instance->start());
  if (!made) return;
  CHECK(contains(board.instance->status(), "interrupts"));
  // FdtReader decodes the AIC's three cells as a GIC's (575 + 32 for `recv-not-empty`): see the status file's integration request R4.
  CHECK(board.events.contains("irq attach 610 agx-mailbox"));
  board.instance->stop();
  CHECK(board.lines.total_attached() == 0);
  board.instance = nullptr;
  made = UniquePointer<driver::IDriverInstance>();

  // A platform that refuses the line: the unit polls.
  Board refused;
  refused.lines.refuse_attach = true;
  refused.services.interrupts = &refused.lines;
  made = refused.create();
  CHECK(made && refused.instance->start());
  refused.instance->stop();
  refused.instance = nullptr;
  made = UniquePointer<driver::IDriverInstance>();   // (before the board it was lent)
  CHECK(refused.nothing_left());
}

// Each step's failure: start() false, status() naming it, nothing left on.
void expect_failure(BoardOptions o, const char* wanted, void (*breaks)(Board&) = nullptr) {
  Board board(o);
  if (breaks) breaks(board);
  UniquePointer<driver::IDriverInstance> made = board.create();
  CHECK(made);
  if (!made) return;
  const bool started = board.instance->start();
  const char* status = board.instance->status();
  if (started || !contains(status, wanted)) printf("wanted \"%s\", got %s: %s\n", wanted, started ? "started" : "failed", status);
  CHECK(!started && contains(status, wanted));
  CHECK(!board.instance->running() && board.instance->probe() == nullptr && board.instance->device() == nullptr);
  CHECK(!board.powered() && board.resources.unbalanced == 0);
  CHECK(board.lines.total_attached() == 0);
  made = UniquePointer<driver::IDriverInstance>();
  board.instance = nullptr;
  CHECK(board.nothing_left());
}

void test_failures() {
  BoardOptions o;
  o.publish_tree = false;
  expect_failure(o, "no devicetree");
  o = BoardOptions();
  o.second_gpu_node = true;
  expect_failure(o, "not the bus's");
  o = BoardOptions();
  o.disable_globals = true;
  expect_failure(o, "not prepared by the bootloader: globals");
  o = BoardOptions();
  o.compat[0] = 14, o.compat[1] = 0, o.compat[2] = 0;   // no layout accepts it (8.1)
  expect_failure(o, "not prepared by the bootloader");
  o = BoardOptions();
  o.omit_power = true;
  expect_failure(o, "bad power properties: apple,power-sample-period");
  o = BoardOptions();
  o.mailbox_offset = 0x10000;
  expect_failure(o, "the mailbox is not at asc + 0x8000");
  expect_failure(BoardOptions(), "power domain ps_gfx: i/o error", [](Board& b) { b.resources.fail("power_on", "", FakeResourceControl::Status::Failed); });
  expect_failure(BoardOptions(), "asc window: could not be mapped", [](Board& b) { b.spaces.asc = nullptr; });
  expect_failure(BoardOptions(), "sgx window: could not be mapped", [](Board& b) { b.spaces.sgx = nullptr; });
  // The bring-up itself: identity registers that contradict the chip table, a handoff the firmware never answers.
  expect_failure(BoardOptions(), "firmware bring-up failed: identity", [](Board& b) { b.sgx.poke(reg::kIdCounts1, 3); });
  expect_failure(BoardOptions(), "firmware bring-up failed: handoff", [](Board& b) { memset(b.regions[2].view().data() + 0x8, 0, 8); });
  // An instance that failed can try again once the cause is gone.
  Board board;
  board.spaces.sgx = nullptr;
  UniquePointer<driver::IDriverInstance> made = board.create();
  CHECK(made && !board.instance->start());
  board.spaces.sgx = &board.sgx;
  CHECK(board.instance->start() && board.instance->running());
  board.instance->stop();
  board.instance = nullptr;
  made = UniquePointer<driver::IDriverInstance>();
  CHECK(board.nothing_left());
}

// The status after a firmware crash (14.3).
void test_crash() {
  Board board;
  UniquePointer<driver::IDriverInstance> made = board.create();
  CHECK(made && board.instance->start());
  if (!made) return;
  board.asc.crash("GPU firmware panic");
  // The dispatcher is a deferred-work thread here: wait for it (2 s at most).
  for (int i = 0; i < 2000 && !board.instance->gpu().has_crashed(); ++i) {
    board.instance->gpu().service();
    usleep(1000);
  }
  CHECK(board.instance->gpu().has_crashed());
  CHECK(contains(board.instance->status(), "crashed") && board.instance->probe() && !board.instance->probe()->start());
  CHECK(!board.instance->resume());
  board.instance->stop();
  board.instance = nullptr;
  made = UniquePointer<driver::IDriverInstance>();
  CHECK(board.nothing_left());
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_description();
  test_factory_checks();
  test_start_and_stop();
  test_other_board();
  test_interrupts();
  test_failures();
  test_crash();
  if (g_failed) {
    printf("AgxRegistrationTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AgxRegistrationTest: all passed\n");
  return 0;
}
