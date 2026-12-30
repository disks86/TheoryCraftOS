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
#include <algorithm>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdNavi4xBoard.hpp"
#include "FakeAmdNavi4xEngines.hpp"
#include "FakeAmdNavi4xVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xVideoCodec.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xNbif.hpp"

using namespace hardware::amd_navi4x;
using drivertest::FakeNavi4xBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr const char* kProbeOnly = "identified (no firmware source: engines not started)";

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
    CHECK(device.error() == StartError::kNone && strcmp(device.status(), kProbeOnly) == 0);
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
    CHECK(board.gpu.time.total_delay_us() - before >= 100'000 && strcmp(device.status(), kProbeOnly) == 0);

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
  CHECK(device.resume() && !device.facts().reset_needed && strcmp(device.status(), kProbeOnly) == 0);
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
    CHECK(instance && host.count() == 1 && instance->probe() != nullptr && strcmp(instance->status(), kProbeOnly) == 0);
    CHECK(instance && instance->video_codec() == nullptr);   // identification only: no bring-up, no video interface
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

#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
// H7c-4: graphics_device() on the running engines: a target cleared in one render pass, the IB run on graphics ring 0 through the CP
// model (the frame of 10.2 on the ring, the 3D packets inside the IB), its fence back, and every object given back again.
bool graphics_through_ring(AmdNavi4xDevice& device, drivertest::FakeNavi4xMachine& machine, uint64_t runs_expected) {
  namespace g = graphics;
  g::IGraphicsDevice* gd = device.graphics_device();
  AmdNavi4xGdRingQueue* queue = device.graphics_queue();
  if (!gd || !queue || machine.cp.empty()) return false;
  const uint32_t blocks = queue->blocks();
  bool ok = gd->info().kind == g::DeviceKind::Gpu && strcmp(gd->info().name, device.facts().product) == 0;
  g::ImageDesc desc;
  desc.extent = {32, 8};
  desc.usage = g::kImageColorAttachment;
  g::IImage* target = gd->create_image(desc);
  g::ICommandBuffer* cb = gd->create_command_buffer();
  ok = ok && target && cb;
  const uint64_t draws = machine.cp[0]->draws;
  if (ok) {
    g::RenderPassBegin pass;
    pass.color = target;
    pass.clear_color_value = g::Vec4{1.0f, 0.0f, 0.0f, 1.0f};
    cb->begin();
    cb->begin_render_pass(pass);
    cb->end_render_pass();
    ok = cb->end() && gd->submit(cb);
    if (!ok) printf("  graphics submit: line %u, queue %s\n", gd->last_submit_failure(), gd_queue_status_name(queue->last_status()));
  }
  ok = ok && queue->runs() == runs_expected && machine.cp[0]->draws == draws + 1 && machine.cp[0]->state_packets > 0;
  if (cb) gd->destroy_command_buffer(cb);
  if (target) gd->destroy_image(target);
  return ok && queue->blocks() == blocks && machine.all_errors().empty();
}
#endif

// 7.2-7.5 through the device: start() brings every engine up with the files of the firmware source; stop gives everything back.
void test_bringup() {
  FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);   // 64 MiB of CPU-visible video memory: the 32 MiB the kernel reserves fit
  board.put_discovery(drivertest::make_navi4x_discovery());
  board.put_vram(0, drivertest::make_navi4x_vbios());   // section 18 step 2: the VBIOS copy at the start of video memory
  drivertest::arm_navi4x_bringup(board.gpu);
  drivertest::FakeNavi4xFirmwareSource firmware;
  drivertest::put_navi4x_firmware(firmware);
  drivertest::DmaArena arena(192ull << 20);
  const uint64_t heap = arena.live_heap_allocations(), device_memory = arena.live_device_allocations();
  {
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(board.aperture);
    CHECK(device.start());
    if (device.error() != StartError::kNone) printf("  bring-up: %s\n", device.status());
    // The host has no local APIC: the IH is polled.
    CHECK(device.error() == StartError::kNone && strcmp(device.status(), "running (interrupts polled)") == 0 && !device.interrupt_line());
    CHECK(device.engines() && device.engines()->running() && device.engines()->gfx_ring() && device.engines()->compute_rings() == 4);
    CHECK(machine.all_errors().empty() && machine.psp->ring_alive);
    CHECK(device.probe() != nullptr && device.temperature_millicelsius() == 45000);   // the SMU metrics table (15.7)
    // A video BIOS without umc_info: no memory ECC, so no RAS coverage (15.8); the BIOS scratch base makes runtime PM possible.
    CHECK(!device.board().memory_ecc_capable && !device.engines()->config().ras && !device.engines()->config().ras_df);
    CHECK(device.board().boot_mhz[0] == 2500 && device.runtime_pm_available());
    CHECK(drivertest::navi4x_set_metric(*machine.smu, "SmuMetrics.AvgTemperature[0]", 61));
    board.gpu.time.advance(2000);   // past the 1 ms the metrics table is kept
    CHECK(device.temperature_millicelsius() == 61000);
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
    // H7c-4: the 3D device on the kernel graphics ring, one clear pass through the CP model.
    CHECK(device.graphics_status() == GdDeviceStatus::kOk && graphics_through_ring(device, machine, 1));
#endif

    // 15.5 through the device.
    CHECK(device.suspend() && strcmp(device.status(), "suspended") == 0 && device.engines()->suspended());
    CHECK(device.temperature_millicelsius() == -1);   // the engines are down
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
    CHECK(device.graphics_device() == nullptr && device.graphics_queue() == nullptr);   // gone before the engines went down
#endif
    machine.restart_mes();
    CHECK(device.resume() && strcmp(device.status(), "running (interrupts polled)") == 0 && device.engines()->running());
    CHECK(machine.all_errors().empty());
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
    CHECK(graphics_through_ring(device, machine, 1));   // a new device (and queue) on the resumed engines
#endif
    CHECK(device.vbios() && device.vbios()->valid() && device.vbios()->fetch().source == hardware::amd_atom::AtomSource::VramBar);
    CHECK(device.vbios()->scratch_base() == drivertest::kNavi4xScratchBase && device.facts().resets == 0);
    // A security OS that kept running across the sleep (7.1): resume resets the chip (15.4) and brings it up from the start. Without
    // the PSP bootloader coming back the reset fails, and resume says which step.
    CHECK(device.suspend());
    board.gpu.regs.define(board.gpu.at(reg::kMpaspSmnC2pmsg81)).script({1, 2});
    const uint64_t c2p35 = board.gpu.at(reg::kMpaspSmnC2pmsg35);
    const uint64_t saved35 = board.gpu.regs.peek(c2p35);
    board.gpu.regs.poke(c2p35, 0);
    CHECK(!device.resume() && device.error() == StartError::kReset);
    CHECK(strcmp(device.status(), "reset failed: PSP bootloader not ready after reset") == 0 && device.engines() == nullptr);
    board.gpu.regs.poke(c2p35, saved35);

    device.stop();
    CHECK(strcmp(device.status(), "stopped") == 0 && device.engines() == nullptr && device.probe() == nullptr);
  }
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device_memory);
}

// H6b through the device: the registration's factory makes the upper video interface with the first bring-up; it is the instance's
// video_codec() from then on, its sessions run on the CPU while the card has no video engines running (no vcn_5_0_0.bin here), and
// everything it holds goes back with the device. Without a factory (an instance built directly) there is none, nor for a probe.
void test_video_codec() {
  FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
  board.put_discovery(drivertest::make_navi4x_discovery());
  board.put_vram(0, drivertest::make_navi4x_vbios());
  drivertest::arm_navi4x_bringup(board.gpu);
  drivertest::FakeNavi4xFirmwareSource firmware;
  drivertest::put_navi4x_firmware(firmware);
  drivertest::DmaArena arena(192ull << 20);
  const uint64_t heap = arena.live_heap_allocations(), device_memory = arena.live_device_allocations();
  {
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context, &create_amd_navi4x_video_codec);
    CHECK(device.video_codec() == nullptr);   // not before the bring-up
    drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(board.aperture);
    CHECK(device.start() && device.error() == StartError::kNone);
    hardware::IVideoCodecDevice* video = device.video_codec();
    CHECK(video != nullptr);
    if (video != nullptr) {
      CHECK(strcmp(video->name(), "AMD Navi 4x video (VCN 5.0)") == 0 && video->initialize());
      hardware::PciAddress where;
      CHECK(video->gpu_location(&where) && where.bus == board.pci.info.address.bus && where.device == board.pci.info.address.device);
      CHECK(video->gpu_memory_bytes() == device.facts().vram_bytes);
      CHECK(video->info().hardware_engine && video->info().accelerated_decode_codecs == 0);
      auto* codec = static_cast<AmdNavi4xVideoCodec*>(device.video_client());
      CHECK(codec->state() == VideoCodecState::kDown);   // the engines run without video (no file): never brought up
      hardware::DecoderConfig c;
      c.codec = hardware::VideoCodec::H264;
      c.output = hardware::PixelFormat::I420;
      UniquePointer<hardware::IVideoDecoder> session = video->create_decoder(c);
      CHECK(static_cast<bool>(session) && codec->sessions() == 1);
      // Across a sleep the interface stays the same object.
      CHECK(device.suspend());
      machine.restart_mes();
      CHECK(device.resume() && device.video_codec() == video);
      session.reset();
      CHECK(codec->sessions() == 0);
    }
    device.stop();
    CHECK(device.video_codec() == video);   // kept for the life of the instance
  }
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device_memory);
  {
    FakeNavi4xBoard fresh(0x7550, 0xC0, 64ull << 20);
    fresh.put_discovery(drivertest::make_navi4x_discovery());
    fresh.put_vram(0, drivertest::make_navi4x_vbios());
    drivertest::arm_navi4x_bringup(fresh.gpu);
    hardware::driver::DriverBindContext context = fresh.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    drivertest::FakeNavi4xMachine machine(fresh.gpu, fresh.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(fresh.aperture);
    CHECK(device.start() && device.video_codec() == nullptr);
    device.stop();
  }
}

// 15.4 / 15.8 through the device: the video BIOS board facts (ECC, boot clocks) decide the RAS coverage and the SMU's boot clocks; BACO
// runtime suspend and resume, and a system resume taken while in BACO.
void test_board_and_runtime_pm() {
  using Message = hardware::amd_fw::swsmu::Message;
  FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
  board.put_discovery(drivertest::make_navi4x_discovery());
  board.put_vram(0, drivertest::make_navi4x_board_vbios(drivertest::kNavi4xFwCapDynamicBootCfg, true, true));
  drivertest::arm_navi4x_bringup(board.gpu);
  drivertest::FakeNavi4xFirmwareSource firmware;
  drivertest::put_navi4x_firmware(firmware);
  drivertest::DmaArena arena(192ull << 20);
  const uint64_t heap = arena.live_heap_allocations(), device_memory = arena.live_device_allocations();
  {
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(board.aperture);
    CHECK(!device.runtime_pm_available() && !device.runtime_suspend(false) && !device.runtime_resume());   // not started
    CHECK(device.start());
    if (device.error() != StartError::kNone) printf("  bring-up: %s\n", device.status());
    const VbiosBoardFacts& f = device.board();
    CHECK(f.memory_ecc_capable && f.memory_ecc_default_on && f.dynamic_boot_config && f.gddr6 && !f.sram_ecc);
    CHECK(f.boot_mhz[1] == 1200 && f.boot_mhz[3] == 1800 && f.boot_mhz[6] == 900);
    // FirmwarePspSmu 8.12: no runtime database (video memory reads 0 there), so training is wanted on this GDDR6 board, but the
    // discovery binary has no reserved-memory table: no area, no training; SCPM stays off.
    const MemoryTrainingPlan& training = device.memory_training();
    CHECK(training.status == TrainingPlanStatus::kNoArea && training.area_status == TrainingAreaStatus::kNoTable);
    CHECK(training.database.source == RuntimeDbSource::kRead && training.database.offset == (16384ull << 20) - 0x100000);
    CHECK(training.database.decision.memory_training && !training.database.decision.scpm_enabled && !device.engines()->config().scpm);
    CHECK(machine.psp->trainings.empty() && board.mm_reads >= 0x10000 / 4);
    // Memory ECC: RAS covers UMC and DF.
    CHECK(device.engines()->config().ras && device.engines()->config().ras_df);
    CHECK(device.runtime_pm_available());
    const uint32_t lost = device.facts().vram_lost;
    CHECK(device.runtime_suspend(false) && strcmp(device.status(), "runtime suspended (BACO)") == 0);
    CHECK(device.engines()->runtime_suspended() && device.temperature_millicelsius() == -1 && !device.runtime_pm_available());
    CHECK(machine.smu->arguments_of(Message::EnterBaco) == std::vector<uint32_t>({2}));
    CHECK(!device.runtime_suspend(false));
    machine.restart_mes();
    CHECK(device.runtime_resume() && strcmp(device.status(), "running (interrupts polled)") == 0 && device.engines()->running());
    CHECK(machine.all_errors().empty() && machine.smu->count(Message::ExitBaco) == 1 && device.facts().vram_lost == lost + 1);
    CHECK(!device.runtime_resume());
    // With audio, then a system sleep while in BACO: suspend() has nothing left to do, resume() leaves BACO.
    CHECK(device.runtime_suspend(true) && strcmp(device.status(), "runtime suspended (BACO armed for D3)") == 0);
    CHECK(device.suspend());
    machine.restart_mes();
    CHECK(device.resume() && device.engines()->running() && !device.engines()->runtime_suspended());
    CHECK(machine.smu->arguments_of(Message::ArmD3) == std::vector<uint32_t>({2, 3}) && machine.all_errors().empty());
    device.stop();
  }
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device_memory);
}

// FirmwarePspSmu 8.11 / 8.12 through the device: the runtime database at video memory size - 1 MiB (SCPM, the two-stage training bit),
// the training area from the discovery reserved-memory table, the long training of the cold start and the short one of a resume (the
// cached data written back through MM_DATA first), and a database that asks for no training.
void test_memory_training() {
  const uint64_t vram = 16384ull << 20;
  const uint64_t area = vram - (32ull << 20);
  const uint64_t bist = hardware::amd_fw::kTrainingBistBytes;
  // The database: cookie, version, two entries (boot configuration, SCPM status), their bodies at 0x100 and 0x108.
  const auto database = [](uint32_t boot_config, uint32_t scpm) {
    std::vector<uint8_t> db(0x110, 0);
    const auto put16 = [&](size_t at, uint32_t v) { db[at] = static_cast<uint8_t>(v), db[at + 1] = static_cast<uint8_t>(v >> 8); };
    const auto put32 = [&](size_t at, uint32_t v) { put16(at, v & 0xFFFF), put16(at + 2, v >> 16); };
    put16(0, 0x0ED5), put16(2, 0x0100), put16(4, 2);
    put32(8, 5), put16(12, 0x100), put16(14, 8);
    put32(16, 6), put16(20, 0x108), put16(22, 4);
    put32(0x100, boot_config), put32(0x108, scpm);
    return db;
  };
  std::vector<uint8_t> trained(0x1000);
  for (size_t i = 0; i < trained.size(); ++i) trained[i] = static_cast<uint8_t>(i * 3 + 1);
  for (int run = 0; run < 2; ++run) {
    const bool wanted = run == 0;
    FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
    board.put_discovery(drivertest::make_navi4x_discovery(1, 12, true, drivertest::make_navi4x_reserved({{3, 0x100000, vram - (8ull << 20)},
                                                                                                         {8, 0x100000, area}})));
    board.put_vram(0, drivertest::make_navi4x_board_vbios(drivertest::kNavi4xFwCapDynamicBootCfg, true, true));
    // Two-stage DRAM training asked for (run 0) or not (run 1); SCPM status 1 (enabled) in both.
    board.put_vram(vram - 0x100000, database(wanted ? hardware::amd_fw::kBootCfgTwoStageDramTraining : 0, 1));
    drivertest::arm_navi4x_bringup(board.gpu);
    drivertest::FakeNavi4xFirmwareSource firmware;
    drivertest::put_navi4x_firmware(firmware);
    drivertest::DmaArena arena(192ull << 20);
    const uint64_t heap = arena.live_heap_allocations(), device_memory = arena.live_device_allocations();
    {
      hardware::driver::DriverBindContext context = board.context(arena);
      context.services.firmware = &firmware;
      AmdNavi4xDevice device(context);
      drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
      machine.attach_smu(board.aperture);
      std::vector<uint8_t> at_short;
      machine.psp->on_training = [&](const drivertest::FakeNavi4xPsp::Training& t) {
        if (t.long_train) {
          board.aperture.fill(0, bist, 0xEE);   // the BIST
          board.put_vram(t.offset + 0x8000, trained);
        } else {
          for (uint64_t i = 0; i < 0x1000; i += 4) {
            const uint32_t w = board.peek_vram_word(t.offset + 0x8000 + i);
            for (int k = 0; k < 4; ++k) at_short.push_back(static_cast<uint8_t>(w >> (8 * k)));
          }
        }
      };
      board.aperture.fill(0x100000, bist - 0x100000, 0x11);   // below the VBIOS copy's first MiB: a pattern the BIST destroys
      CHECK(device.start());
      if (device.error() != StartError::kNone) printf("  bring-up: %s\n", device.status());
      const MemoryTrainingPlan& plan = device.memory_training();
      CHECK(plan.database.source == RuntimeDbSource::kRead && plan.database.decision.scpm_enabled && plan.database.decision.scpm_status == 1);
      CHECK(plan.database.decision.boot_config_valid && plan.area_status == TrainingAreaStatus::kFound && plan.area.offset == area);
      CHECK(device.engines() && device.engines()->config().scpm);   // SCPM: the PSP delivers the power-play table
      CHECK(machine.all_errors().empty());
      if (wanted) {
        CHECK(plan.run() && machine.psp->trainings.size() == 1 && machine.psp->trainings[0].long_train && machine.psp->trainings[0].offset == area);
        const std::vector<uint8_t> low = board.aperture.snapshot(0x100000, bist - 0x100000);
        CHECK(!low.empty() && std::all_of(low.begin(), low.end(), [](uint8_t v) { return v == 0x11; }));   // written back
        CHECK(device.engines()->psp()->training_cache_valid());
        // Resume: the cache back to the area through MM_DATA, then a short training.
        board.put_vram(area + 0x8000, std::vector<uint8_t>(0x1000, 0));
        const uint64_t mm_writes = board.mm_writes;
        CHECK(device.suspend());
        machine.restart_mes();
        CHECK(device.resume() && device.engines()->running());
        CHECK(machine.psp->trainings.size() == 2 && !machine.psp->trainings[1].long_train && at_short == trained);
        CHECK(board.mm_writes - mm_writes == 0x1000 / 4);
      } else {
        CHECK(plan.status == TrainingPlanStatus::kOff && machine.psp->trainings.empty() && !device.engines()->psp()->training_cache_valid());
      }
      device.stop();
    }
    CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device_memory);
  }
}

// 7.1 / 15.4 at start: a card whose security OS is alive is reset through the SMU (debug message 2), posted by ASIC_Init from its video
// BIOS, then brought up; each failure of that path fails start() naming the step, with nothing left behind.
void test_reset_at_start() {
  drivertest::DmaArena arena(192ull << 20);
  const uint64_t heap = arena.live_heap_allocations();
  {
    FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.put_vram(0, drivertest::make_navi4x_vbios());
    drivertest::arm_navi4x_bringup(board.gpu);
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg81), 0x5);
    drivertest::FakeNavi4xFirmwareSource firmware;
    drivertest::put_navi4x_firmware(firmware);
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(board.aperture);
    CHECK(drivertest::arm_navi4x_mode1(board.gpu));   // after the SMU model, which defines the MP1 registers
    const uint64_t before = board.gpu.time.total_delay_us();
    CHECK(device.start());
    if (device.error() != StartError::kNone) printf("  reset at start: %s\n", device.status());
    CHECK(device.error() == StartError::kNone && device.facts().resets == 1 && !device.facts().reset_needed && !device.facts().sos_alive);
    CHECK(board.gpu.time.total_delay_us() - before >= kSmuMode1WaitUs);
    // ASIC_Init ran (BIOS_SCRATCH_7 ASIC_INIT_COMPLETE) and the hung flag is clear again.
    CHECK((board.gpu.regs.peek((drivertest::kNavi4xScratchBase + 7) * 4) & 0x200) != 0);
    CHECK((board.gpu.regs.peek((drivertest::kNavi4xScratchBase + 3) * 4) & 0x20000000u) == 0);
    CHECK(device.engines() && device.engines()->running());
    device.stop();
  }
  // No video BIOS anywhere: start() fails before anything is reset.
  {
    FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg81), 0x5);
    drivertest::FakeNavi4xFirmwareSource firmware;
    drivertest::put_navi4x_firmware(firmware);
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    CHECK(!device.start() && device.error() == StartError::kNoVbios && strcmp(device.status(), "no video BIOS: no video BIOS image") == 0);
    CHECK(device.vbios() == nullptr && device.probe() == nullptr && board.pci.command() == 0x0006);
  }
  // The security OS survives the reset (the message did nothing): refused.
  {
    FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.put_vram(0, drivertest::make_navi4x_vbios());
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg35), 0x80000000u);
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg81), 0x5);
    drivertest::FakeNavi4xFirmwareSource firmware;
    drivertest::put_navi4x_firmware(firmware);
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    CHECK(!device.start() && device.error() == StartError::kReset);
    CHECK(strcmp(device.status(), "reset failed: security OS still alive after reset") == 0);
  }
  // A video BIOS without ASIC_Init: the reset is done, the post fails.
  {
    FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.put_vram(0, drivertest::make_navi4x_vbios(true, true, false));
    CHECK(drivertest::arm_navi4x_mode1(board.gpu));
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg81), 0x5);
    drivertest::FakeNavi4xFirmwareSource firmware;
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    CHECK(!device.start() && device.error() == StartError::kReset && strcmp(device.status(), "reset failed: ASIC_Init failed") == 0);
  }
  CHECK(arena.live_heap_allocations() == heap);
}

// Contract 12: a firmware source without the files fails start() cleanly, naming the first file missing.
void test_bringup_missing_firmware() {
  FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
  board.put_discovery(drivertest::make_navi4x_discovery());
  board.put_vram(0, drivertest::make_navi4x_vbios());   // section 18 step 2: the VBIOS copy at the start of video memory
  drivertest::arm_navi4x_bringup(board.gpu);
  drivertest::FakeNavi4xFirmwareSource firmware;
  drivertest::DmaArena arena(192ull << 20);
  const uint64_t heap = arena.live_heap_allocations();
  {
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    CHECK(!device.start());
    CHECK(device.error() == StartError::kNoFirmware && strstr(device.status(), "amdgpu/psp_14_0_3_sos.bin") != nullptr);
    CHECK(device.probe() == nullptr && device.engines() == nullptr);
    // The files arrive (the pool offers the device again): the same instance starts.
    drivertest::put_navi4x_firmware(firmware);
    drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(board.aperture);
    CHECK(device.start() && device.error() == StartError::kNone);
    device.stop();
  }
  CHECK(arena.live_heap_allocations() == heap);
}

// 15.9: RCC_IOV_FUNC_IDENTIFIER (NBIO 2:0xC5). A virtual function is identified only, with or without a firmware source: no video BIOS
// read, no 7.1 reset although its security OS is alive (the host owns it), no engines, and no S3 check on resume. IOV enabled on a
// physical function changes nothing; an all-ones register reads as bare metal.
void test_virtual_function() {
  constexpr const char* kVfStatus = "identified (SR-IOV virtual function: engines not started)";
  drivertest::DmaArena arena(192ull << 20);
  const uint64_t heap = arena.live_heap_allocations();
  {
    FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.put_vram(0, drivertest::make_navi4x_vbios());
    board.gpu.regs.poke(board.gpu.at(kRccIovFuncIdentifier), 0x80000001u);
    board.gpu.regs.poke(board.gpu.at(reg::kMpaspSmnC2pmsg81), 0x5);
    drivertest::FakeNavi4xFirmwareSource firmware;
    drivertest::put_navi4x_firmware(firmware);
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    CHECK(device.start());
    CHECK(device.error() == StartError::kNone && strcmp(device.status(), kVfStatus) == 0 && device.virtual_function());
    namespace cap = hardware::amd_core::sriov_cap;
    CHECK(device.facts().virtualization == (cap::kIovEnabled | cap::kIsVf | cap::kRuntime));
    CHECK(device.facts().sos_alive && !device.facts().reset_needed && device.facts().resets == 0);
    CHECK(device.engines() == nullptr && device.vbios() == nullptr && device.probe() != nullptr);
    hardware::amd_core::AmdInfoDeviceState state;
    device.info().device_state(state);
    CHECK(state.sriov_vf && !state.passthrough && state.device_id == 0x7550);
    CHECK(device.suspend());
    const uint64_t before = board.gpu.time.total_delay_us();
    CHECK(device.resume() && strcmp(device.status(), kVfStatus) == 0);
    CHECK(board.gpu.time.total_delay_us() == before);   // no 100 ms double read
    device.stop();
    CHECK(board.gpu.regs.violations().empty());
  }
  {
    FakeNavi4xBoard board;
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.gpu.regs.poke(board.gpu.at(kRccIovFuncIdentifier), 0x80000000u);   // IOV enabled, this is the physical function
    AmdNavi4xDevice device(board.context(arena));
    CHECK(device.start() && strcmp(device.status(), kProbeOnly) == 0 && !device.virtual_function());
    CHECK(device.facts().virtualization == hardware::amd_core::sriov_cap::kIovEnabled);
    hardware::amd_core::AmdInfoDeviceState state;
    device.info().device_state(state);
    CHECK(!state.sriov_vf);
    device.stop();
  }
  {
    FakeNavi4xBoard board;
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.gpu.regs.poke(board.gpu.at(kRccIovFuncIdentifier), 0xFFFFFFFFu);
    AmdNavi4xDevice device(board.context(arena));
    CHECK(device.start() && device.facts().virtualization == 0 && !device.virtual_function());
    device.stop();
  }
  CHECK(arena.live_heap_allocations() == heap);
}

// 15.4: the full reset the engines ask for (a hung ring the queue and pipe resets did not recover, or the ATHUB fatal event): the engines
// torn down, mode 1 with ASIC_Init, the bring-up again; GPU_RESET_COUNTER and VRAM_LOST_COUNTER move and outlive the engines.
void test_reset_gpu() {
  drivertest::DmaArena arena(192ull << 20);
  const uint64_t heap = arena.live_heap_allocations();
  {
    FakeNavi4xBoard board(0x7550, 0xC0, 64ull << 20);
    board.put_discovery(drivertest::make_navi4x_discovery());
    board.put_vram(0, drivertest::make_navi4x_vbios());
    drivertest::arm_navi4x_bringup(board.gpu);
    drivertest::FakeNavi4xFirmwareSource firmware;
    drivertest::put_navi4x_firmware(firmware);
    hardware::driver::DriverBindContext context = board.context(arena);
    context.services.firmware = &firmware;
    AmdNavi4xDevice device(context);
    CHECK(!device.reset_gpu() && !device.reset_requested());   // not started: nothing to reset
    drivertest::FakeNavi4xMachine machine(board.gpu, board.doorbells, [&device] { return device.engines(); });
    machine.attach_smu(board.aperture);
    CHECK(drivertest::arm_navi4x_mode1(board.gpu));
    // The mode-1 reset (the PMFW's debug message 2) also starts the models of the MES pipes and kernel queues over, as the chip does.
    hardware::amd_fw::ResolvedMailbox debug;
    CHECK(drivertest::navi4x_debug_mailbox(board.gpu.mmio, &debug));
    const uint64_t c2p81 = board.gpu.at(reg::kMpaspSmnC2pmsg81);
    board.gpu.regs.define(debug.message).on_write([&board, &machine, c2p81](uint64_t value) {
      if (value != hardware::amd_fw::kDebugMessageMode1Reset) return;
      board.gpu.regs.poke(c2p81, 0);
      machine.restart_mes();
      for (auto& engine : machine.cp) engine->restart();
    });
    CHECK(device.start() && device.engines() && device.engines()->running());
    CHECK(device.facts().resets == 0 && !device.reset_requested());
    // A ring recovery of these engines (15.4 queue level) counts once.
    device.engines()->note_gpu_reset();
    const uint32_t lost = device.facts().vram_lost;
    const uint64_t delay = board.gpu.time.total_delay_us();
    CHECK(device.reset_gpu());
    if (device.error() != StartError::kNone) printf("  reset_gpu: %s\n", device.status());
    CHECK(board.gpu.time.total_delay_us() - delay >= kSmuMode1WaitUs);
    CHECK(device.facts().resets == 1 && device.facts().vram_lost == lost + 1 && device.facts().gpu_resets == 2);
    CHECK(device.engines() && device.engines()->running() && device.engines()->gpu_resets() == 2);
    CHECK(device.engines() && device.engines()->cs_device() != nullptr && !device.reset_requested());
#if defined(AMD_NAVI4X_GRAPHICS_DEVICE)
    CHECK(graphics_through_ring(device, machine, 1));   // H7c-4: made again on the engines of the new bring-up
#endif
    CHECK((board.gpu.regs.peek((drivertest::kNavi4xScratchBase + 7) * 4) & 0x200) != 0);   // ASIC_Init ran again
    // The counters outlive a stop and a new start.
    if (device.engines()) device.engines()->note_gpu_reset();
    device.stop();
    CHECK(device.facts().gpu_resets == 3);
    machine.restart_mes();
    for (auto& engine : machine.cp) engine->restart();
    CHECK(device.start() && device.engines() && device.engines()->gpu_resets() == 3 && device.facts().vram_lost == lost + 1);
    // A reset that does not stop the security OS: the device is released and says why.
    board.gpu.regs.define(board.gpu.at(reg::kMpaspSmnC2pmsg81)).on_read([](uint64_t) -> uint64_t { return 5; });
    CHECK(!device.reset_gpu() && device.error() == StartError::kReset && !device.started() && device.engines() == nullptr);
    CHECK(strcmp(device.status(), "reset failed: security OS still alive after reset") == 0);
    CHECK(!device.reset_gpu());
  }
  CHECK(arena.live_heap_allocations() == heap);
}

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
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
  test_bringup();
  test_video_codec();
  test_board_and_runtime_pm();
  test_memory_training();
  test_bringup_missing_firmware();
  test_reset_at_start();
  test_reset_gpu();
  test_virtual_function();
  if (g_failed) {
    printf("AmdNavi4xDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi4xDeviceTest: all passed\n");
  return 0;
}
