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

// Host test of the Navi 4x device instance and its registration (docs/Hardware/AMD/Navi4x.md section 18 step 1, sections 1, 4, 7.1,
// 17): BAR sizing and mapping, the discovery read through the aperture and through MM_INDEX, the GC 12.0.x check, the segment bases,
// the facts of section 1, the DEV_INFO state, every start() failure with nothing left behind, allocation failure at every index, the
// registry's two descriptions and the host life cycle (bind, suspend, resume, a device lost across resume), the doorbell aperture enable
// through the AmdgpuCore NBIF 6.3 layout.
#include <stdio.h>
#include <string.h>
#include <string>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

bool starts_with(const char* text, const char* prefix) { return strncmp(text, prefix, strlen(prefix)) == 0; }

bool opened(const FakeNavi4xBoard& board, uint64_t base, uint64_t bytes) {
  for (const auto& [b, n] : board.spaces.opens)
    if (b == base && n == bytes) return true;
  return false;
}

void test_identify_navi48() {
  FakeNavi4xBoard board;   // 0x7550 rev 0xC0, 16 GiB, 16 MiB aperture: the binary lies beyond it (MM_INDEX)
  board.put_discovery(drivertest::make_navi4x_discovery());
  drivertest::DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  {
    AmdNavi4xDevice device(board.context(arena));
    CHECK(device.probe() == nullptr);
    CHECK(device.start());
    CHECK(device.error() == StartError::kNone && strcmp(device.status(), "identified") == 0);
    CHECK(strcmp(device.name(), "AMD Radeon RX 9070 XT (Navi 48)") == 0);
    const DeviceFacts& f = device.facts();
    CHECK(f.chip == Chip::kNavi48 && f.gc.base() == hardware::amd_core::ip_version(12, 0, 1));
    CHECK(f.pci_revision == 0xC0 && f.silicon_revision == 1 && f.external_revision == 0x51);
    CHECK(f.vram_bytes == (16384ull << 20) && device.vram_bytes() == f.vram_bytes);
    CHECK(f.register_window == (1ull << 20) && f.aperture_bytes == (16ull << 20) && f.aperture_mapped == (16ull << 20));
    CHECK(f.doorbell_bus == FakeNavi4xBoard::kDoorbellBase && f.doorbell_bar_bytes == (2ull << 20));
    CHECK(f.sdma_engines == 2 && f.vcn_instances == 1);
    CHECK(f.mp0.base() == hardware::amd_core::ip_version(14, 0, 3) && f.mp1.base() == hardware::amd_core::ip_version(14, 0, 3));
    CHECK(f.nbio.base() == hardware::amd_core::ip_version(6, 3, 1) && f.dcn.base() == hardware::amd_core::ip_version(4, 0, 1));
    CHECK(f.firmware.chip == Chip::kNavi48 && f.firmware.device == 0x7550 && f.firmware.pci_revision == 0xC0);
    CHECK(f.gc_info.present && f.gc_info.num_se == 4 && f.gc_info.num_sa_per_se == 2 && f.gc_info.max_cu_per_sa == 8);
    CHECK(!f.sos_alive && !f.reset_needed);
    CHECK(board.mm_reads > 0);   // the binary came through MM_INDEX / MM_DATA
    // The three windows: 1 MiB of registers, the 4 KiB kernel doorbell page, the whole (small) aperture.
    CHECK(opened(board, FakeNavi4xBoard::kRegisterBase, 1ull << 20));
    CHECK(opened(board, FakeNavi4xBoard::kDoorbellBase, 0x1000));
    CHECK(opened(board, FakeNavi4xBoard::kApertureBase, 16ull << 20));
    // The sizing probe switched decoding off around every BAR write and restored the BARs and the command register.
    CHECK(board.pci.bar_writes_while_decoding == 0 && board.pci.command() == 0x0006);
    CHECK(board.pci.memory_bar(board.pci.info.address, 0) == FakeNavi4xBoard::kApertureBase);
    CHECK(board.pci.memory_bar(board.pci.info.address, 5) == FakeNavi4xBoard::kRegisterBase);
    CHECK(device.probe() != nullptr && device.temperature_millicelsius() == -1);
    CHECK(device.mmio() && device.mmio()->word(reg::kGbAddrConfig) == 0x98F8 / 4);   // bases from the binary
    CHECK(device.doorbells() == &board.doorbells && device.aperture() == &board.aperture);
    CHECK(device.discovery() && device.discovery()->valid);

    hardware::amd_core::AmdInfoDeviceState state;
    device.device_state(state);
    CHECK(state.family == 0x98 && state.device_id == 0x7550 && state.external_rev == 0x51 && state.chip_rev == 1 && state.pci_rev == 0xC0);
    CHECK(state.max_shader_engines == 4 && state.max_sh_per_se == 2 && state.max_cu_per_sh == 8 && state.max_backends_per_se == 4);
    CHECK(state.max_hw_contexts == 8 && state.va_bits == 48 && state.max_pfn == (1ull << 36) && state.wave_front_size == 32);
    CHECK(state.gl2c_per_gpu == 16 && state.max_texture_channel_caches == 16);

    // Suspend and resume: the 7.1 S3 check reads C2PMSG_81 twice, 100 ms apart.
    CHECK(device.suspend());
    const uint64_t before = board.gpu.time.total_delay_us();
    CHECK(device.resume());
    CHECK(board.gpu.time.total_delay_us() - before >= 100'000 && strcmp(device.status(), "identified") == 0);

    device.stop();
    CHECK(strcmp(device.status(), "stopped") == 0 && device.probe() == nullptr && device.mmio() == nullptr);
    CHECK(board.pci.command() == 0x0006);   // decoding was on before: left on
    CHECK(!device.resume());
  }
  CHECK(arena.live_heap_allocations() == heap);
  CHECK(board.gpu.regs.violations().empty() && board.aperture.violations().empty());
}

void test_identify_navi44_in_aperture() {
  // 16 MiB of video memory, all of it CPU-visible: the binary is read through the aperture.
  FakeNavi4xBoard board(0x7590, 0xC7, 16ull << 20, 16);
  board.put_discovery(drivertest::make_navi4x_discovery(0));
  drivertest::DmaArena arena;
  AmdNavi4xDevice device(board.context(arena));
  CHECK(device.start());
  CHECK(device.facts().chip == Chip::kNavi44 && device.facts().external_revision == 0x41);
  CHECK(strcmp(device.name(), "AMD Radeon RX 9060 (Navi 44)") == 0);
  CHECK(board.mm_reads == 0);
  device.stop();
}

void test_security_os_alive() {
  FakeNavi4xBoard board;
  board.put_discovery(drivertest::make_navi4x_discovery());
  board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg81), 0x5);
  drivertest::DmaArena arena;
  AmdNavi4xDevice device(board.context(arena));
  CHECK(device.start());
  CHECK(device.facts().sos_alive && device.facts().reset_needed && starts_with(device.status(), "identified (security OS alive"));
  // On resume the double read decides: an unchanged value means the security OS was not running across the sleep.
  CHECK(device.resume() && !device.facts().reset_needed && strcmp(device.status(), "identified") == 0);
  board.gpu.regs.define(board.gpu.at(reg::kMpaspSmnC2pmsg81)).script({1, 2});
  CHECK(device.resume() && device.facts().reset_needed);
  device.stop();
}

void test_bars() {
  // Resizable BAR: the size comes from the control (32 MiB here) and BAR 0 is not probed.
  {
    FakeNavi4xBoard board;
    board.pci.add_rebar(5);
    board.put_discovery(drivertest::make_navi4x_discovery());
    drivertest::DmaArena arena;
    AmdNavi4xDevice device(board.context(arena));
    CHECK(device.start() && device.facts().aperture_bytes == (32ull << 20) && opened(board, FakeNavi4xBoard::kApertureBase, 32ull << 20));
    device.stop();
  }
  // A 1 GiB BAR 0: only 256 MiB is mapped.
  {
    FakeNavi4xBoard board;
    board.pci.set_bar(0, {FakeNavi4xBoard::kApertureBase, 1ull << 30, true, true});
    board.put_discovery(drivertest::make_navi4x_discovery());
    drivertest::DmaArena arena;
    AmdNavi4xDevice device(board.context(arena));
    CHECK(device.start() && device.facts().aperture_bytes == (1ull << 30) && device.facts().aperture_mapped == kApertureMapMaxBytes);
    CHECK(opened(board, FakeNavi4xBoard::kApertureBase, kApertureMapMaxBytes));
    device.stop();
  }
  // A 4 MiB register BAR is mapped up to 2 MiB.
  {
    FakeNavi4xBoard board;
    board.pci.set_bar(5, {FakeNavi4xBoard::kRegisterBase, 4ull << 20, false, false});
    board.put_discovery(drivertest::make_navi4x_discovery());
    drivertest::DmaArena arena;
    AmdNavi4xDevice device(board.context(arena));
    CHECK(device.start() && device.facts().register_window == kRegisterWindowMaxBytes);
    device.stop();
  }
  // pci_bar_bytes on its own: 32-bit, 64-bit above 4 GiB, unimplemented, a gone function.
  {
    FakeNavi4xBoard board;
    board.pci.set_bar(0, {0x8000000000ull, 64ull << 30, true, true});
    const hardware::PciAddress a = board.pci.info.address;
    CHECK(pci_bar_bytes(board.pci, a, 5) == (1ull << 20));
    CHECK(pci_bar_bytes(board.pci, a, 0) == (64ull << 30));
    CHECK(board.pci.memory_bar(a, 0) == 0x8000000000ull);   // restored, both halves
    CHECK(pci_bar_bytes(board.pci, a, 4) == 0);              // nothing there
    CHECK(pci_bar_bytes(board.pci, a, 6) == 0);
    CHECK(board.pci.bar_writes_while_decoding == 0 && board.pci.command() == 0x0006);
    board.pci.set_command(0);   // decoding off already: left off
    CHECK(pci_bar_bytes(board.pci, a, 2) == (2ull << 20) && board.pci.command() == 0);
    board.pci.dead = true;
    CHECK(pci_bar_bytes(board.pci, a, 5) == 0);
  }
}

void test_decode_switched_on() {
  FakeNavi4xBoard board;
  board.pci.set_command(0x0000);
  board.put_discovery(drivertest::make_navi4x_discovery());
  drivertest::DmaArena arena;
  {
    AmdNavi4xDevice device(board.context(arena));
    CHECK(device.start() && (board.pci.command() & 2u) != 0);
    device.stop();
    CHECK(board.pci.command() == 0);   // back as the firmware left it
  }
  // A failure after decoding was switched on switches it off again.
  board.gpu.regs.poke(board.gpu.at(reg::kRccDev0Epf0RccConfigMemsize), 0xFFFFFFFFu);
  {
    AmdNavi4xDevice device(board.context(arena));
    CHECK(!device.start() && board.pci.command() == 0);
  }
}

struct FailCase {
  const char* what;
  StartError error;
  const char* status;
};

void expect_failure(FakeNavi4xBoard& board, const FailCase& c, hardware::driver::DriverBindContext context) {
  drivertest::DmaArena arena;
  context.services.allocator = &arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint32_t command = board.pci.command();
  {
    AmdNavi4xDevice device(context);
    const bool started = device.start();
    CHECK(!started);
    if (device.error() != c.error || !starts_with(device.status(), c.status)) {
      printf("  case %s: error %d status '%s'\n", c.what, static_cast<int>(device.error()), device.status());
      CHECK(device.error() == c.error);
    }
    CHECK(device.probe() == nullptr && device.mmio() == nullptr && device.core_mmio() == nullptr && device.discovery() == nullptr);
  }
  CHECK(arena.live_heap_allocations() == heap);
  CHECK(board.pci.dead || board.pci.command() == command);
}

void test_failures() {
  drivertest::DmaArena scratch;
  const std::vector<uint8_t> binary = drivertest::make_navi4x_discovery();
  {
    FakeNavi4xBoard board;
    hardware::driver::DriverBindContext c = board.context(scratch);
    c.services.pci = nullptr;
    expect_failure(board, {"no pci", StartError::kServices, "missing services"}, c);
    c = board.context(scratch);
    c.services.time = nullptr;
    expect_failure(board, {"no time", StartError::kServices, "missing services"}, c);
    c = board.context(scratch);
    c.pci_device.vendor_id = 0x10DE;
    expect_failure(board, {"other vendor", StartError::kNotAmd, "not an AMD"}, c);
  }
  {
    FakeNavi4xBoard board;
    board.pci.dead = true;
    expect_failure(board, {"gone", StartError::kGone, "device gone"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.pci.set_bar(5, {});
    expect_failure(board, {"no BAR 5", StartError::kNoRegisterBar, "no register BAR"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.pci.set_bar(5, {FakeNavi4xBoard::kRegisterBase, 256ull << 10, false, false});
    expect_failure(board, {"small BAR 5", StartError::kRegisterBarSize, "register BAR too small"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.spaces.refuse_base = FakeNavi4xBoard::kRegisterBase;
    expect_failure(board, {"map BAR 5", StartError::kMapRegisters, "cannot map the registers"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.pci.set_bar(2, {});
    expect_failure(board, {"no BAR 2", StartError::kNoDoorbellBar, "no doorbell BAR"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.spaces.refuse_base = FakeNavi4xBoard::kDoorbellBase;
    expect_failure(board, {"map BAR 2", StartError::kMapDoorbells, "cannot map the doorbells"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.pci.set_bar(0, {});
    expect_failure(board, {"no BAR 0", StartError::kNoFrameBufferBar, "no frame-buffer BAR"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.spaces.refuse_base = FakeNavi4xBoard::kApertureBase;
    expect_failure(board, {"map BAR 0", StartError::kMapAperture, "cannot map the frame-buffer"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.put_discovery(binary);
    board.gpu.regs.set_dead(true);
    expect_failure(board, {"all ones", StartError::kAllOnes, "registers read all ones"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;   // no binary anywhere
    expect_failure(board, {"no table", StartError::kDiscovery, "no IP discovery table: not found"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.put_discovery(binary);
    board.gpu.regs.poke(FakeNavi4xBoard::kWordPspBoot * 4, 0);
    expect_failure(board, {"psp", StartError::kDiscovery, "no IP discovery table: PSP boot not done"}, board.context(scratch));
    CHECK(board.gpu.time.total_delay_us() >= 2'000'000);   // 2000 polls 1 ms apart
  }
  {
    FakeNavi4xBoard board;
    std::vector<uint8_t> broken = binary;
    broken[0x60] ^= 0x10;   // a checksum no longer matches
    board.put_discovery(broken);
    expect_failure(board, {"parse", StartError::kDiscovery, "no IP discovery table: "}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.put_discovery(drivertest::make_navi4x_discovery(0, 11));
    expect_failure(board, {"gc 11", StartError::kNotNavi4x, "not GC 12.0.x: 11.0.0"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.put_discovery(drivertest::make_navi4x_discovery(2));   // GC 12.0.2: not a chip of section 1
    expect_failure(board, {"gc 12.0.2", StartError::kNotNavi4x, "not GC 12.0.x: 12.0.2"}, board.context(scratch));
  }
  {
    FakeNavi4xBoard board;
    board.put_discovery(drivertest::make_navi4x_discovery(1, 12, false));
    expect_failure(board, {"no MP1", StartError::kMissingBlock, "no bases for block: MP1"}, board.context(scratch));
  }
  {
    // The firmware's scratch location (AmdgpuCore.md 7.2 step 5) with RCC_CONFIG_MEMSIZE 0: the table is found, the size is not.
    FakeNavi4xBoard board(0x7550, 0xC0, 16ull << 20, 0);
    board.put_vram(0x100000, binary);
    board.gpu.regs.poke(0x96 * 4, static_cast<uint32_t>(binary.size()));
    board.gpu.regs.poke(0x94 * 4, 0x100000);
    board.gpu.regs.poke(0x95 * 4, 0);
    expect_failure(board, {"memsize 0", StartError::kVramNotReady, "video memory not ready"}, board.context(scratch));
  }
}

void test_allocation_failures() {
  FakeNavi4xBoard board;
  board.put_discovery(drivertest::make_navi4x_discovery());
  drivertest::DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  bool done = false;
  for (uint32_t n = 0; n < 64 && !done; ++n) {
    arena.fail_after(n);
    AmdNavi4xDevice device(board.context(arena));
    done = device.start();
    if (!done) CHECK(device.error() == StartError::kOutOfMemory && strcmp(device.status(), "out of memory") == 0);
    if (done) device.stop();
    arena.clear_failures();
    CHECK(arena.live_heap_allocations() == heap);
  }
  CHECK(done);
}

void test_registration() {
  using hardware::driver::DriverHost;
  using hardware::driver::DriverRegistry;
  DriverRegistry registry;
  register_amd_navi4x(registry);
  CHECK(registry.count() == 2);
  CHECK(registry.by_name("amd-navi4x") && registry.by_name("amd-navi4x")->priority == 1 && registry.by_name("amd-navi4x")->pci.size() == 3);
  CHECK(registry.by_name("amd-navi4x-discovery") && registry.by_name("amd-navi4x-discovery")->priority == -1);

  // A named id: the higher-priority description; the class-wide one is the fallback candidate.
  {
    FakeNavi4xBoard board;
    board.put_discovery(drivertest::make_navi4x_discovery());
    drivertest::DmaArena arena;
    const DriverRegistry::Match first = registry.match_pci(board.pci.info);
    CHECK(first && strcmp(first.description->name, "amd-navi4x") == 0 && first.match_index == 0);
    const DriverRegistry::Match second = registry.match_pci(board.pci.info, 1);
    CHECK(second && strcmp(second.description->name, "amd-navi4x-discovery") == 0);
    DriverHost host(registry, board.services(arena));
    hardware::driver::IDriverInstance* instance = host.bind_pci(board.pci.info);
    CHECK(instance && host.count() == 1 && instance->probe() != nullptr && strcmp(instance->status(), "identified") == 0);
    CHECK(host.suspend_all() == 1 && host.resume_all() == 1 && host.count() == 1);
    // The device is lost while asleep: resume fails and the host drops it.
    CHECK(host.suspend_all() == 1);
    board.gpu.regs.set_dead(true);
    CHECK(host.resume_all() == 0 && host.instance(0) == nullptr);
  }
  // An AMD display function the AmdgpuCore table does not know: the class-wide description takes it and start() confirms GC 12.0.x.
  {
    FakeNavi4xBoard board(0x75FF, 0xC0);
    hardware::amd_core::PciIdentity identity{0x1002, 0x75FF, 0xC0, 0x03, 0x00};
    CHECK(hardware::amd_core::match_pci(identity).kind == hardware::amd_core::MatchKind::kClass);
    board.put_discovery(drivertest::make_navi4x_discovery());
    drivertest::DmaArena arena;
    const DriverRegistry::Match match = registry.match_pci(board.pci.info);
    CHECK(match && strcmp(match.description->name, "amd-navi4x-discovery") == 0);
    DriverHost host(registry, board.services(arena));
    hardware::driver::IDriverInstance* instance = host.bind_pci(board.pci.info);
    CHECK(instance && strcmp(instance->name(), "AMD AMD Unknown (Navi 48)") == 0);
    host.stop_all();
  }
  // The same unknown id on a GC 11 card: start() refuses it and nothing stays bound or switched on.
  {
    FakeNavi4xBoard board(0x75FF, 0xC0);
    board.put_discovery(drivertest::make_navi4x_discovery(0, 11));
    drivertest::DmaArena arena;
    const uint64_t heap = arena.live_heap_allocations();
    {
      DriverHost host(registry, board.services(arena));
      CHECK(host.bind_pci(board.pci.info) == nullptr && host.count() == 0);
    }
    CHECK(arena.live_heap_allocations() == heap);
  }
  // A chip of the AmdgpuCore table (Navi 21, 0x73BF): the class-wide factory does not take it.
  {
    FakeNavi4xBoard board(0x73BF, 0xC1);
    drivertest::DmaArena arena;
    hardware::driver::DriverBindContext context = board.context(arena);
    CHECK(create_amd_navi4x_by_class(context).get() == nullptr);
    CHECK(create_amd_navi4x(context).get() != nullptr);   // a named pattern would take it (none names 0x73BF)
    context.pci_device.class_code = 0x12;
    CHECK(create_amd_navi4x(context).get() == nullptr);   // not a display function
    context = board.context(arena);
    context.services.pci = nullptr;
    CHECK(create_amd_navi4x(context).get() == nullptr);
  }
}

void test_doorbell_aperture() {
  drivertest::FakeNavi4xGpu gpu;
  // NBIO segment 2 index 0xC0 (Navi4x.Gc121Registers.md, NBIO 6.3.2), bit 0; the neighbours this unit uses agree with that table.
  CHECK(gpu.word(kDoorbellAperEn) == 0x0D20 + 0xC0);
  CHECK(reg::kRccDev0Epf0RccConfigMemsize.segment == 2 && reg::kRccDev0Epf0RccConfigMemsize.index == 0xC3);
  const uint64_t at = uint64_t{gpu.word(kDoorbellAperEn)} * 4;
  gpu.regs.poke(at, 0xF0);
  CHECK(set_doorbell_aperture(gpu.mmio, true) && gpu.regs.peek(at) == 0xF1);
  CHECK(set_doorbell_aperture(gpu.mmio, false) && gpu.regs.peek(at) == 0xF0);
  CHECK(gpu.regs.writes_to(at).size() == 2);
  // Without NBIO segment 2 nothing is written.
  SegmentBases bases = drivertest::fake_navi4x_bases();
  bases.count[static_cast<uint32_t>(reg::Block::kNbio)] = 2;
  AmdNavi4xMmio short_mmio(gpu.regs, gpu.time, bases);
  const uint64_t writes = gpu.regs.writes().size();
  CHECK(!set_doorbell_aperture(short_mmio, true) && gpu.regs.writes().size() == writes);
}

}  // namespace

// Section 17 / 7.6: the compute-unit bitmap of DEV_INFO from the harvested topology.
void test_cu_info() {
  Topology t;
  t.cu_bitmap[0][0] = 0xFF;          // 4 WGPs
  t.cu_bitmap[0][1] = 0x3F;
  t.cu_bitmap[3][1] = 0xF3;          // a WGP harvested
  t.cu_bitmap[5][0] = 0x3;           // engine 5 (an 8-engine part) goes to row 1, column 2
  t.rb_mask = 0xFEFF;
  hardware::amd_core::AmdInfoDeviceState out;
  out.cu_bitmap[15] = 0xDEAD;        // stale values are cleared
  out.cu_ao_bitmap[0] = 1;
  fill_cu_info(t, 4, 2, out);
  CHECK(out.cu_bitmap[0] == 0xFF && out.cu_bitmap[1] == 0x3F && out.cu_bitmap[3 * 4 + 1] == 0xF3 && out.cu_bitmap[15] == 0);
  CHECK(out.cu_active_number == 8 + 6 + 6 && out.backend_enable_mask == 0xFEFF && out.cu_ao_mask == 0 && out.cu_ao_bitmap[0] == 0);
  CHECK(out.cu_bitmap[1 * 4 + 2] == 0);   // engine 5 not counted with 4 engines
  fill_cu_info(t, 8, 2, out);
  CHECK(out.cu_bitmap[1 * 4 + 2] == 0x3 && out.cu_active_number == 22);
  // More engines or arrays than the topology holds are clipped, not read past the table.
  fill_cu_info(t, 99, 9, out);
  CHECK(out.cu_active_number == 22);
  fill_cu_info(Topology(), 4, 2, out);
  CHECK(out.cu_active_number == 0 && out.cu_bitmap[0] == 0 && out.backend_enable_mask == 0);
}

int main() {
  test_cu_info();
  test_identify_navi48();
  test_identify_navi44_in_aperture();
  test_security_os_alive();
  test_bars();
  test_decode_switched_on();
  test_failures();
  test_allocation_failures();
  test_registration();
  test_doorbell_aperture();
  if (g_failed) {
    printf("AmdNavi4xDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xDeviceTest: all passed\n");
  return 0;
}
