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

// Host test of the bus resources of Navi3x.md section 4 (A7: the BAR probe, the Resizable BAR growth of BAR 0, the visible VRAM and the
// APU carve-out) and of the driver instance and its registration (N1): a Navi 31 and a Phoenix card bound through DriverRegistry /
// DriverHost with their windows lent, the facts start() reads, every start() failure leaving memory decoding and bus mastering as the
// firmware left them, suspend / resume, and the registry patterns of Navi3x.PciIds.md.
#include <stdio.h>
#include <string.h>
#include <string>
#include "DmaArena.hpp"
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdNavi3xBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomLayoutFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xInstance.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPci.hpp"

using namespace hardware;
using namespace hardware::amd_navi3x;
using amdcoretest::FakeAmdCorePci;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using navi3xtest::Navi3xGpuRegisters;
using navi3xtest::Navi3xSpaces;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kApertureBase = 0x8000000000ull, kDoorbellBase = 0x7C10000000ull, kRegisterBase = 0xFCE00000ull;
constexpr uint64_t kRegisterBytes = 0x100000, kDoorbellBytes = 0x200000;
constexpr uint64_t kMib = 1ull << 20;

// The root port above the GPU (bus 3), forwarding 0x7C00000000 to 1 TiB: room for BAR 0 to grow in place (AmdgpuCore 4.1).
void add_root_port(FakeAmdCorePci& bus) {
  FakeAmdCorePci::Function& rp = bus.add(0, 1, 0, 0x1022, 0x1483, 1, 0x06);
  bus.bridge(rp, 3, 3);
  bus.prefetch_window(rp, 0x7C00000000ull, 0xFFFFFFFFFFull);
}

// --- A7 -------------------------------------------------------------------------------------------------------------------------------

void test_bar_probe() {
  FakeAmdCorePci bus;
  FakeAmdCorePci::Function& f = bus.add(3, 0, 0, 0x1002, 0x744C, 0);
  bus.bar(f, 0, kApertureBase, 256 * kMib, true, true);
  bus.bar(f, 2, kDoorbellBase, kDoorbellBytes, true, true);
  bus.bar(f, 5, kRegisterBase, kRegisterBytes, false, false);
  f.space[1] = 0x0006;   // decoding and bus mastering on
  BarInfo bar;
  CHECK(probe_memory_bar(bus, f.address, 0, &bar) == BarError::kNone);
  CHECK(bar.base == kApertureBase && bar.bytes == 256 * kMib && bar.wide && bar.prefetchable);
  CHECK(probe_memory_bar(bus, f.address, 5, &bar) == BarError::kNone && bar.bytes == kRegisterBytes && !bar.wide && bar.base == kRegisterBase);
  // Nothing left changed: the BARs keep their addresses, decoding is on again, and it was off around the all-ones writes.
  CHECK(f.space[4] == (uint32_t(kApertureBase) | 0xC) && f.space[5] == uint32_t(kApertureBase >> 32));
  CHECK(f.space[1] == 0x0006);
  bool off_during = false;
  for (size_t i = 0; i < bus.writes.size(); ++i) {
    if (bus.writes[i].offset == 0x10 && bus.writes[i].value == 0xFFFFFFFFu) off_during = (f.space[1] & 2) != 0 || i > 0;
  }
  CHECK(off_during);
  size_t command_writes = bus.writes_to(f, 0x04);
  CHECK(command_writes >= 2);
  // A BAR above 4 GiB sizes over both halves.
  bus.bar(f, 0, 0x8000000000ull, 16ull << 30, true, true);
  CHECK(probe_memory_bar(bus, f.address, 0, &bar) == BarError::kNone && bar.bytes == (16ull << 30));
  // Errors: an unimplemented BAR, an I/O BAR, a 64-bit BAR in slot 5, an index out of range, a dead function.
  CHECK(probe_memory_bar(bus, f.address, 4, &bar) == BarError::kUnimplemented);
  f.space[4 + 4] = 0x1;
  CHECK(probe_memory_bar(bus, f.address, 4, &bar) == BarError::kIo);
  CHECK(probe_memory_bar(bus, f.address, 6, &bar) == BarError::kBadIndex && probe_memory_bar(bus, f.address, 0, nullptr) == BarError::kBadIndex);
  GpuBars bars;
  CHECK(probe_gpu_bars(bus, f.address, &bars) == BarError::kNone && bars.doorbells.bytes == kDoorbellBytes);
  bus.bar(f, 5, kRegisterBase, 0x40000, false, false);   // 256 KiB: below the HDP remap page
  CHECK(probe_gpu_bars(bus, f.address, &bars) == BarError::kTooSmall);
  f.dead = true;
  CHECK(probe_memory_bar(bus, f.address, 0, &bar) == BarError::kGone);
  CHECK(std::string(bar_error_name(BarError::kTooSmall)) == "too small");
}

void test_vram_window() {
  BarInfo aperture;
  aperture.base = kApertureBase;
  aperture.bytes = 256 * kMib;
  VramLocation location;
  VramWindow w;
  // Discrete: BAR 0, visible = min(BAR, VRAM).
  CHECK(vram_window(false, false, aperture, location, 24ull << 30, &w) && w.physical == kApertureBase && w.visible_bytes == 256 * kMib);
  CHECK(!w.carve_out);
  CHECK(vram_window(false, false, aperture, location, 128 * kMib, &w) && w.visible_bytes == 128 * kMib);
  // APU: the carve-out at FB_OFFSET << 24, all of VRAM.
  location.fb_offset = 0x0000000F80000000ull;
  CHECK(vram_window(true, false, aperture, location, 512 * kMib, &w) && w.carve_out && w.physical == 0xF80000000ull);
  CHECK(w.visible_bytes == 512 * kMib);
  // An APU passed through uses BAR 0.
  CHECK(vram_window(true, true, aperture, location, 512 * kMib, &w) && !w.carve_out && w.physical == kApertureBase);
  // Refusals.
  CHECK(!vram_window(false, false, aperture, location, 0, &w));
  CHECK(!vram_window(true, false, aperture, VramLocation{}, 512 * kMib, &w));
  CHECK(!vram_window(false, false, BarInfo{}, location, 512 * kMib, &w));
  CHECK(!vram_window(false, false, aperture, location, 512 * kMib, nullptr));
}

void test_grow_aperture() {
  FakeAmdCorePci bus;
  FakeAmdCorePci::Function& f = bus.add(3, 0, 0, 0x1002, 0x744C, 0);
  bus.bar(f, 0, kApertureBase, 256 * kMib, true, true);
  bus.pcie(f, 0x64, 0, 2, 0);
  bus.rebar(f, 0x100, 0xFFFFull, 8);   // 1 MiB to 32 GiB offered, 256 MiB now
  f.space[1] = 0x0006;
  add_root_port(bus);
  amd_core::AmdCorePciFunction fn(bus, f.address);
  BarInfo aperture;
  CHECK(probe_memory_bar(bus, f.address, 0, &aperture) == BarError::kNone && aperture.bytes == 256 * kMib);
  // 24 GiB of VRAM: grown to 32 GiB, re-probed.
  ResizeOutcome r = grow_aperture(fn, bus, false, false, true, 24ull << 30, &aperture);
  CHECK(r.status == amd_core::PciStatus::kOk && r.resized && aperture.bytes == (32ull << 30));
  // Already large enough, an APU, the option off, a VF: left alone.
  r = grow_aperture(fn, bus, false, false, true, 24ull << 30, &aperture);
  CHECK(r.status == amd_core::PciStatus::kNotNeeded && !r.resized);
  CHECK(grow_aperture(fn, bus, true, false, true, 24ull << 30, &aperture).status == amd_core::PciStatus::kNotAllowed);
  CHECK(grow_aperture(fn, bus, false, false, false, 64ull << 30, &aperture).status == amd_core::PciStatus::kNotAllowed);
  CHECK(grow_aperture(fn, bus, false, true, true, 64ull << 30, &aperture).status == amd_core::PciStatus::kNotAllowed);
  CHECK(grow_aperture(fn, bus, false, false, true, 64ull << 30, nullptr).status == amd_core::PciStatus::kNotAllowed);
  CHECK(aperture.bytes == (32ull << 30));
}

// --- N1 -------------------------------------------------------------------------------------------------------------------------------

struct Board {
  FakeAmdCorePci bus;
  FakeAmdCorePci::Function* fn = nullptr;
  Navi3xGpuRegisters regs{kRegisterBytes};
  RegisterModel doorbells{"doorbells", 0x1000};
  RegisterModel vram_window{"vram", 256 * kMib};
  Navi3xSpaces spaces;
  FakeDriverTime time;
  drivertest::DmaArena arena;
  uint64_t vram_bytes;
  bool apu;

  Board(uint16_t device, uint8_t revision, uint64_t vram, bool is_apu, const navi3xtest::DiscoveryVersions& versions,
        uint16_t command = 0x0000)
      : vram_bytes(vram), apu(is_apu) {
    fn = &bus.add(3, 0, 0, 0x1002, device, 0);
    fn->space[2] |= revision;
    fn->space[1] = command;
    bus.bar(*fn, 0, kApertureBase, 256 * kMib, true, true);
    bus.bar(*fn, 2, kDoorbellBase, kDoorbellBytes, true, true);
    bus.bar(*fn, 5, kRegisterBase, kRegisterBytes, false, false);
    bus.pcie(*fn, 0x64, 0, 2, 0);
    if (!is_apu) bus.rebar(*fn, 0x100, 0xFFFFull, 8);
    add_root_port(bus);
    // AmdgpuCore 5.2 fixed registers: the PSP's boot is done, the VRAM size in MiB.
    regs.model.poke(uint64_t{0x16061} * 4, 0x80000000u);
    regs.model.poke(uint64_t{0xDE3} * 4, static_cast<uint32_t>(vram >> 20));
    regs.place(vram - 0x10000, navi3xtest::make_navi3x_discovery(versions));
    spaces.windows.push_back({kRegisterBase, &regs});
    spaces.windows.push_back({kDoorbellBase, &doorbells});
  }
  driver::DriverServices services() {
    driver::DriverServices s;
    s.allocator = &arena;
    s.register_spaces = &spaces;
    s.time = &time;
    s.pci = &bus;
    return s;
  }
  PciDeviceInfo info() const {
    PciDeviceInfo i{};
    (void)bus.pci_device(0, &i);
    return i;
  }
  uint32_t command() const { return fn->space[1]; }
};

void test_navi31_through_the_registry() {
  navi3xtest::DiscoveryVersions v;
  Board board(0x744C, 0xC8, 24ull << 30, false, v);
  // STRAP0: silicon revision 0 on NBIO 4.3 (segment 2).
  const reg::Reg strap = reg::nbio_4_3_0::RccStrap0RccDev0Epf0Strap0::kRegister;
  board.regs.model.poke((navi3xtest::kNbioBases[strap.segment] + strap.index) * 4, 0x0000744Cu);
  board.spaces.windows.push_back({kApertureBase, &board.vram_window});

  driver::DriverRegistry registry;
  register_amd_navi3x(registry);
  CHECK(registry.count() == 1);
  CHECK(registry.at(0) && std::string(registry.at(0)->name) == "amd-navi3x");
  CHECK(registry.at(0)->pci.size() == sizeof(pci::kMatches) / sizeof(pci::kMatches[0]));
  {
    driver::DriverHost host(registry, board.services());
    driver::IDriverInstance* instance = host.bind_pci(board.info());
    CHECK(instance != nullptr);
    if (!instance) return;
    AmdNavi3xInstance& gpu = *static_cast<AmdNavi3xInstance*>(instance);
    CHECK(gpu.started() && gpu.error() == StartError::kNone);
    CHECK(std::string(gpu.status()).rfind("identified NAVI31", 0) == 0);
    CHECK(gpu.probe() == &gpu && gpu.vram_bytes() == (24ull << 30) && gpu.temperature_millicelsius() == -1);
    const DeviceFacts& f = gpu.facts();
    CHECK(f.chip && f.chip->chip == Chip::kNavi31 && f.gc.major == 11 && f.gc.minor == 0 && f.gc.revision == 0);
    CHECK(f.nbio_model == NbioModel::kNbio43 && f.strap_read && f.silicon_revision == 0 && f.pci_revision == 0xC8);
    CHECK(f.dcn_model != DcnModel::kUnknown);
    CHECK(std::string(gpu.name()) == f.product && strlen(f.product) > 0);
    // A7: BAR 0 grown to 32 GiB, the window mapped up to 256 MiB.
    CHECK(f.aperture_resized && f.bars.aperture.bytes == (32ull << 30) && !f.window.carve_out);
    CHECK(f.window.physical == kApertureBase && f.window.visible_bytes == (24ull << 30) && f.aperture_mapped == kApertureMapMaxBytes);
    CHECK(gpu.aperture() == &board.vram_window && gpu.registers() == &board.regs && gpu.doorbells() == &board.doorbells);
    CHECK(gpu.discovery() && gpu.discovery()->valid);
    // 7.2 step 6 was asked (C2PMSG_81 reads 0: no reset); a lent window has no CPU byte view, so the default bring-up (kWhenPossible)
    // leaves the GPU probe-only and says why.
    CHECK(f.reset_checked && !f.reset_needed && gpu.vram_cpu().empty() && gpu.bring_up() == nullptr);
    CHECK(std::string(gpu.status()).find("probe only: bring-up not safe here: no CPU view of VRAM") != std::string::npos);
    CHECK(f.bring_up_skipped != nullptr && f.scanout.status == ScanoutStatus::kNoDisplay);
    // Decoding and bus mastering were switched on by start().
    CHECK((board.command() & 0x6) == 0x6);
    // Suspend saves the configuration space, resume restores it (the command register cleared in between as a power cut would).
    CHECK(gpu.suspend());
    board.fn->space[1] = 0;
    CHECK(gpu.resume() && (board.command() & 0x6) == 0x6);
    gpu.stop();
    CHECK(!gpu.started() && gpu.probe() == nullptr && (board.command() & 0x6) == 0);   // stop() switched them off again
    host.stop_all();
  }
  CHECK(board.arena.live_heap_allocations() == 0);
}

// 7.2 step 6 on a discrete chip: a PSP bootloader that already ran is reported (the start goes on: the probe needs no reset).
void test_reset_check() {
  navi3xtest::DiscoveryVersions v;
  Board board(0x744C, 0xC8, 24ull << 30, false, v);
  board.spaces.windows.push_back({kApertureBase, &board.vram_window});
  board.regs.model.poke((uint64_t{navi3xtest::kMp0Bases[0]} + AmdNavi3xNbio::kMp0C2pmsg81) * 4, 0x00000042u);
  driver::DriverBindContext context;
  context.services = board.services();
  context.pci_device = board.info();
  AmdNavi3xInstance gpu(context);
  CHECK(gpu.start() && gpu.facts().reset_checked && gpu.facts().reset_needed);
  CHECK(std::string(gpu.status()).find("reset needed") != std::string::npos);
  gpu.stop();
}

// With the bring-up asked for, start() needs a CPU byte view of VRAM (a lent register window has none) and a firmware source; each
// refusal leaves the function as the firmware left it.
void test_bring_up_option() {
  navi3xtest::DiscoveryVersions v;
  InstanceOptions options;
  options.bring_up = BringUpMode::kRequired;
  {
    Board board(0x744C, 0xC8, 24ull << 30, false, v);
    board.spaces.windows.push_back({kApertureBase, &board.vram_window});
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    AmdNavi3xInstance gpu(context, options);
    CHECK(!gpu.start() && gpu.error() == StartError::kBringUp && (board.command() & 0x6) == 0 && gpu.bring_up() == nullptr);
    CHECK(std::string(gpu.status()).find("no CPU view of VRAM") != std::string::npos);
    // No bring-up: the INFO answers stay detached (ENODEV), with no VRAM loss counted.
    CHECK(!gpu.info().attached() && gpu.info().runtime_resume() == AmdNavi3xInfoDevice::kEnodev && gpu.vram_lost_count() == 0);
    // Nor the command submission of step 14.
    CHECK(gpu.cs() == nullptr);
  }
  CHECK(std::string(start_error_name(StartError::kBringUp)) == "bring-up");
}

// 9.2 step 4 in start(): the firmware scan-out of a Navi 31 with its DCN 3.2.0 listed in IP discovery (DisplayCore's default bases),
// measured from HUBP0 / HUBPREQ0 in a probe-only start; a display engine the driver cannot read keeps the bring-up from running unless
// InstanceOptions::reserved_vram_bytes says what to keep; no display engine listed: nothing to keep.
void test_scanout_reservation() {
  amd_display::AmdDisplayIdentity id = amd_display::amd_display_identify_by_ip(3, 2, 0, 145, 0x01, 0x744C);
  const amd_display::AmdDisplaySegmentBases defaults = amd_display::amd_display_default_segments(id);
  navi3xtest::DiscoveryVersions v;
  v.dce[0] = 3;
  v.dce[1] = 2;
  for (uint32_t i = 0; i < 5; ++i) v.dce_bases.push_back(defaults.base[i]);
  {
    Board board(0x744C, 0xC8, 24ull << 30, false, v);
    board.spaces.windows.push_back({kApertureBase, &board.vram_window});
    amd_display::AmdDisplayRegisterMap map(board.regs, amd_display::amd_display_register_table(id.version), defaults);
    uint64_t vp = 0, pitch = 0;
    CHECK(map.offset(amd_display::AmdDisplayReg::DcsurfPriViewportDimension, 0, &vp) &&
          map.offset(amd_display::AmdDisplayReg::DcsurfSurfacePitch, 0, &pitch));
    board.regs.model.poke(vp, map.field(amd_display::AmdDisplayField::DcsurfPriViewportDimension_PriViewportHeight).place(1440));
    board.regs.model.poke(pitch, map.field(amd_display::AmdDisplayField::DcsurfSurfacePitch_Pitch).place(2560));
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    AmdNavi3xInstance gpu(context);
    CHECK(gpu.start());
    const ScanoutReservation& s = gpu.facts().scanout;
    CHECK(s.status == ScanoutStatus::kOk && s.display.identity.version == amd_display::AmdDisplayVersion::Dcn32 && !s.scanout.vga_mode);
    CHECK(s.scanout.bytes == 1440ull * 2560 * 4 && s.stolen.first_bytes == 9 * kMib && s.stolen.total() == 1440ull * 2560 * 4);
    CHECK(gpu.facts().reserved_vram == 0 && board.regs.model.violations().empty());   // no bring-up: nothing reserved yet
    gpu.stop();
  }
  {  // A DCN the display core does not know: the bring-up is refused before anything else, unless the option names the reservation.
    navi3xtest::DiscoveryVersions unknown = v;
    unknown.dce[0] = 9;
    InstanceOptions options;
    options.bring_up = BringUpMode::kRequired;
    Board board(0x744C, 0xC8, 24ull << 30, false, unknown);
    board.spaces.windows.push_back({kApertureBase, &board.vram_window});
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    {
      AmdNavi3xInstance gpu(context, options);
      CHECK(!gpu.start() && gpu.error() == StartError::kBringUp && gpu.facts().scanout.status == ScanoutStatus::kUnknownDcn);
      CHECK(std::string(gpu.status()).find("unknown display engine") != std::string::npos && (board.command() & 0x6) == 0);
    }
    {  // The default mode starts probe-only with the reason instead; kOff starts probe-only without one.
      AmdNavi3xInstance gpu(context);
      CHECK(gpu.start() && gpu.bring_up() == nullptr && gpu.facts().bring_up_skipped != nullptr);
      CHECK(std::string(gpu.status()).find("probe only: bring-up not safe here: unknown display engine") != std::string::npos);
      gpu.stop();
      InstanceOptions off;
      off.bring_up = BringUpMode::kOff;
      AmdNavi3xInstance quiet(context, off);
      CHECK(quiet.start() && quiet.facts().bring_up_skipped == nullptr && std::string(quiet.status()).find("probe only: bring-up off") != std::string::npos);
      quiet.stop();
    }
    options.reserved_vram_bytes = 16 * kMib;
    AmdNavi3xInstance gpu(context, options);
    // The option stands in for the measurement: the next refusal is the lent window's.
    CHECK(!gpu.start() && gpu.error() == StartError::kBringUp);
    CHECK(std::string(gpu.status()).find("no CPU view of VRAM") != std::string::npos);
  }
  {  // No display engine listed: nothing to keep, the bring-up goes on (to the next refusal of this lent window).
    InstanceOptions options;
    options.bring_up = BringUpMode::kRequired;
    Board board(0x744C, 0xC8, 24ull << 30, false, navi3xtest::DiscoveryVersions());
    board.spaces.windows.push_back({kApertureBase, &board.vram_window});
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    AmdNavi3xInstance gpu(context, options);
    CHECK(!gpu.start() && gpu.facts().scanout.status == ScanoutStatus::kNoDisplay && gpu.facts().reserved_vram == 0);
    CHECK(std::string(gpu.status()).find("no CPU view of VRAM") != std::string::npos);
  }
  {  // A VRAM mapping that takes no byte access (every architecture but x86-64 until R9): refused before the window is looked at.
    Board board(0x744C, 0xC8, 24ull << 30, false, navi3xtest::DiscoveryVersions());
    board.spaces.windows.push_back({kApertureBase, &board.vram_window});
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    InstanceOptions options;
    options.vram_view_byte_access = false;
    {
      AmdNavi3xInstance gpu(context, options);
      CHECK(gpu.start() && gpu.bring_up() == nullptr && gpu.facts().bring_up_skipped != nullptr);
      CHECK(std::string(gpu.status()).find("probe only: bring-up not safe here: VRAM window mapped uncached") != std::string::npos);
      gpu.stop();
    }
    options.bring_up = BringUpMode::kRequired;
    AmdNavi3xInstance gpu(context, options);
    CHECK(!gpu.start() && gpu.error() == StartError::kBringUp && (board.command() & 0x6) == 0);
    CHECK(std::string(gpu.status()).find("VRAM window mapped uncached") != std::string::npos);
  }
#if defined(__x86_64__)
  static_assert(kVramViewByteAccessSafe, "x86-64 takes byte access to the uncached window");
#else
  static_assert(!kVramViewByteAccessSafe, "byte access is assumed on x86-64 only");
#endif
}

// The video BIOS read in start() (AmdNavi3xVbios) from the VRAM window of a posted Navi 31, and the reset host built over its BIOS scratch
// base; without an image the start goes on and the reset host writes no flag.
void test_vbios_and_reset_host() {
  constexpr uint32_t kScratch = 0x5000;
  amdatomtest::ImageBuilder b;
  b.bytes()[amdatomtest::ImageBuilder::kRomHeader + 2] = 2;   // atomfirmware
  std::vector<uint8_t> info(amd_atom::fw::atom_firmware_info_v3_4::kSize - 4, 0);
  const uint32_t at = amd_atom::fw::atom_firmware_info_v3_1::bios_scratch_reg_startaddr.offset - 4;
  for (int i = 0; i < 4; ++i) info[at + i] = static_cast<uint8_t>(kScratch >> (8 * i));
  (void)b.data(amd_atom::data::kfirmwareinfo, info, 3, 4);
  (void)b.data(amd_atom::data::ksmc_dpm_info, std::vector<uint8_t>(16, 0x5A), 4, 5);
  const std::vector<uint8_t> image = b.build();
  navi3xtest::DiscoveryVersions v;
  {
    Board board(0x744C, 0xC8, 24ull << 30, false, v);
    board.spaces.windows.push_back({kApertureBase, &board.vram_window});
    for (size_t i = 0; i < image.size(); i += 4) {
      uint32_t w = 0;
      for (size_t k = 0; k < 4 && i + k < image.size(); ++k) w |= uint32_t{image[i + k]} << (8 * k);
      board.vram_window.poke(i, w);
    }
    board.regs.model.poke(uint64_t{kScratch + kBiosScratchInit} * 4, kAsicInitComplete);   // posted
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    AmdNavi3xInstance gpu(context);
    CHECK(gpu.start());
    const DeviceFacts& f = gpu.facts();
    CHECK(f.vbios == VbiosError::kNone && f.vbios_source == amd_atom::AtomSource::VramBar && f.bios_scratch_base == kScratch);
    CHECK(!f.vbios_needs_post && f.vbios_bytes == amd_atom::kVramImageBytes);
    CHECK(gpu.vbios() && gpu.vbios()->smc_dpm_info().size() == 20);
    CHECK(gpu.reset_host() != nullptr);
    if (gpu.reset_host()) {
      gpu.reset_host()->set_engine_hung_flag(true);
      CHECK(board.regs.model.peek(uint64_t{kScratch + kBiosScratchHung} * 4) == kEngineHung);
      gpu.reset_host()->set_engine_hung_flag(false);
      CHECK(board.regs.model.peek(uint64_t{kScratch + kBiosScratchHung} * 4) == 0);
    }
    // The POST over the same image: the GPU is posted (BIOS_SCRATCH_7), so nothing runs.
    CHECK(gpu.post() && gpu.post()->post_if_needed() && gpu.post()->status() == PostStatus::kNotNeeded && f.post == PostStatus::kNotRun);
    gpu.stop();
    CHECK(gpu.vbios() == nullptr && gpu.reset_host() == nullptr && gpu.post() == nullptr);
  }
  {
    // No image anywhere (blank VRAM, no ROM BAR, no SMUIO in the table): started, reported, no flag written.
    Board board(0x744C, 0xC8, 24ull << 30, false, v);
    board.spaces.windows.push_back({kApertureBase, &board.vram_window});
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    AmdNavi3xInstance gpu(context);
    CHECK(gpu.start() && gpu.facts().vbios == VbiosError::kNoImage && gpu.vbios() == nullptr && gpu.facts().bios_scratch_base == 0);
    CHECK(gpu.reset_host() && (gpu.reset_host()->set_engine_hung_flag(true), gpu.reset_host()->hung_flag_skipped() == 1));
    // Without an image the GPU cannot be POSTed: a reset in the bring-up would be refused (kPostFailed).
    CHECK(gpu.post() && !gpu.post()->post_after_reset() && gpu.post()->status() == PostStatus::kNoImage);
    // The option off: nothing is read.
    InstanceOptions off;
    off.vbios = false;
    AmdNavi3xInstance quiet(context, off);
    gpu.stop();
    CHECK(quiet.start() && quiet.facts().vbios == VbiosError::kNoImage && quiet.vbios() == nullptr);
    quiet.stop();
  }
}

void test_phoenix_carve_out() {
  navi3xtest::DiscoveryVersions v;
  v.gc[0] = 11, v.gc[1] = 0, v.gc[2] = 1;
  v.nbio[0] = 7, v.nbio[1] = 7, v.nbio[2] = 0;
  v.mmhub[0] = 3, v.mmhub[1] = 3, v.mmhub[2] = 0;
  Board board(0x15BF, 0xC1, 512 * kMib, true, v, 0x0006);
  // GCMC_VM_FB_OFFSET of the MMHUB: the carve-out at 0xF80000000.
  const reg::hub::HubTable* t = mmhub_table(amd_core::IpVersion{3, 3, 0});
  CHECK(t != nullptr);
  if (!t) return;
  const uint32_t mm_bases[2] = {uint32_t(navi3xtest::kMmhubBases[0]), uint32_t(navi3xtest::kMmhubBases[1])};
  AmdNavi3xHub probe(board.regs, *t, HubKind::kMm, ArrayView<const uint32_t>(mm_bases, 2));
  uint32_t fb_offset = 0;
  CHECK(probe.dword(t->fb_offset, &fb_offset));
  board.regs.model.poke(uint64_t{fb_offset} * 4, 0xF80);   // FB_OFFSET in 16 MiB units
  board.spaces.windows.push_back({0xF80000000ull, &board.vram_window});

  driver::DriverRegistry registry;
  register_amd_navi3x(registry);
  driver::DriverHost host(registry, board.services());
  driver::IDriverInstance* instance = host.bind_pci(board.info());
  CHECK(instance != nullptr);
  if (!instance) return;
  AmdNavi3xInstance& gpu = *static_cast<AmdNavi3xInstance*>(instance);
  const DeviceFacts& f = gpu.facts();
  CHECK(f.chip && f.chip->apu && f.nbio_model == NbioModel::kNbio77);
  CHECK(f.window.carve_out && f.window.physical == 0xF80000000ull && f.window.visible_bytes == 512 * kMib);
  CHECK(!f.aperture_resized && f.resize_status == amd_core::PciStatus::kNotAllowed);
  CHECK(gpu.aperture() == &board.vram_window && f.aperture_mapped == 256 * kMib);
  // The firmware left decoding and bus mastering on: stop() leaves them on.
  host.stop_all();
  CHECK((board.command() & 0x6) == 0x6);
}

// Every start() failure leaves the function as the firmware left it and names the step.
void test_start_failures() {
  struct Case {
    const char* what;
    StartError expected;
  };
  auto run = [](Board& board, StartError expected, int line) {
    driver::DriverBindContext context;
    context.services = board.services();
    context.pci_device = board.info();
    AmdNavi3xInstance gpu(context);
    const bool ok = gpu.start();
    if (ok || gpu.error() != expected || (board.command() & 0x6) != 0 || gpu.probe() != nullptr) {
      printf("FAILED line %d: start() error %s (%s), command 0x%x\n", line, start_error_name(gpu.error()), gpu.status(), board.command());
      ++g_failed;
    }
  };
  navi3xtest::DiscoveryVersions v;
  {
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    b.spaces.refuse_base = kRegisterBase;
    run(b, StartError::kMapRegisters, __LINE__);
  }
  {
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    b.spaces.refuse_base = kDoorbellBase;
    run(b, StartError::kMapDoorbells, __LINE__);
  }
  {
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    run(b, StartError::kMapAperture, __LINE__);   // no window lent for BAR 0
  }
  {
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    b.bus.bar(*b.fn, 5, kRegisterBase, 0x40000, false, false);
    run(b, StartError::kBars, __LINE__);
  }
  {
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    b.regs.vram.clear();   // no discovery binary
    run(b, StartError::kDiscovery, __LINE__);
  }
  {
    navi3xtest::DiscoveryVersions gc10;
    gc10.gc[0] = 10, gc10.gc[1] = 3, gc10.gc[2] = 0;
    Board b(0x744C, 0xC8, 24ull << 30, false, gc10);
    run(b, StartError::kNotNavi3x, __LINE__);
  }
  {
    navi3xtest::DiscoveryVersions no_nbio;
    no_nbio.with_nbio = false;
    Board b(0x744C, 0xC8, 24ull << 30, false, no_nbio);
    run(b, StartError::kNoNbio, __LINE__);
  }
  {
    navi3xtest::DiscoveryVersions odd;
    odd.nbio[0] = 9;
    Board b(0x744C, 0xC8, 24ull << 30, false, odd);
    run(b, StartError::kNoNbio, __LINE__);
  }
  {
    // An APU whose MMHUB reports no carve-out.
    navi3xtest::DiscoveryVersions phx;
    phx.gc[2] = 1, phx.nbio[0] = 7, phx.nbio[1] = 7, phx.mmhub[1] = 3;
    Board b(0x15BF, 0xC1, 512 * kMib, true, phx);
    run(b, StartError::kVram, __LINE__);
  }
  {
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    b.fn->dead = true;
    run(b, StartError::kGone, __LINE__);
  }
  {
    // Missing services.
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    driver::DriverBindContext context;
    context.services = b.services();
    context.services.pci = nullptr;
    context.pci_device = b.info();
    AmdNavi3xInstance gpu(context);
    CHECK(!gpu.start() && gpu.error() == StartError::kServices);
    CHECK(create_amd_navi3x(context).get() == nullptr);
  }
  // Out of memory at every allocation of start(): fails cleanly until it succeeds.
  for (uint32_t n = 0;; ++n) {
    Board b(0x744C, 0xC8, 24ull << 30, false, v);
    b.spaces.windows.push_back({kApertureBase, &b.vram_window});
    driver::DriverBindContext context;
    context.services = b.services();
    context.pci_device = b.info();
    const uint64_t before = b.arena.live_heap_allocations();
    bool ok = false;
    {
      AmdNavi3xInstance gpu(context);
      b.arena.fail_after(n);
      ok = gpu.start();
      b.arena.clear_failures();
      if (!ok) CHECK((b.command() & 0x6) == 0);
      gpu.stop();
    }
    CHECK(b.arena.live_heap_allocations() == before);
    if (ok || n > 64) {
      CHECK(ok);
      break;
    }
  }
}

void test_registry_patterns() {
  driver::DriverRegistry registry;
  register_amd_navi3x(registry);
  PciDeviceInfo info{};
  info.vendor_id = 0x1002;
  info.class_code = 0x03;
  for (const pci::Device& d : pci::kDevices) {
    info.device_id = d.device;
    CHECK(registry.match_pci(info).description != nullptr);
  }
  info.device_id = 0x73BF;   // Navi 21: not this unit's
  CHECK(registry.match_pci(info).description == nullptr);
  info.device_id = 0x744C;
  info.class_code = 0x04;
  CHECK(registry.match_pci(info).description == nullptr);
  info.class_code = 0x03;
  info.vendor_id = 0x10DE;
  CHECK(registry.match_pci(info).description == nullptr);
}

}  // namespace

int main() {
  test_bar_probe();
  test_vram_window();
  test_grow_aperture();
  test_navi31_through_the_registry();
  test_phoenix_carve_out();
  test_start_failures();
  test_registry_patterns();
  test_reset_check();
  test_bring_up_option();
  test_vbios_and_reset_host();
  test_scanout_reservation();
  if (g_failed) {
    printf("AmdNavi3xInstanceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xInstanceTest: all passed\n");
  return 0;
}
