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

// The bring-up of docs/Hardware/AMD/EvergreenNorthernIslands.md 7.1 and 7.2, the ring and IB tests after it, suspend and resume (15.8),
// and the values of 15.6 and 17, against the board of FakeAmdEvergreenBoard.hpp: every engine reaches its rings only through the GART
// the driver set up. Five chips (Cypress, Barts with MC firmware, Sumo and Aruba as IGPs with RLC buffers, Cayman with two DMA engines);
// the order of the 7.2 steps; failure at every step and at every allocation, each leaving the board as it was; polling without an
// interrupt line; several threads polling while work is submitted; UVD (13.1) on every path: its firmware buffer, windows and chip id,
// the clocks of either kind, the ring and IB tests through the scheduler, suspend and resume, and each way it can stay off while the
// rest of the GPU runs.
#include <stdint.h>
#include <stdio.h>
#include <thread>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "FakeAmdEvergreenBoard.hpp"
#include "FakeAmdEvergreenPowerPlay.hpp"
#include "FakeAmdRadeonAtom.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomMasterTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenRegisters.hpp"

using namespace hardware::amd_evergreen;
using hardware::amd_radeon::RingIndex;
namespace amd_radeon = hardware::amd_radeon;
using drivertest::FakeAmdEvergreenBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

// User memory for the INFO queries: the value pointer is kValue.
constexpr uint64_t kValue = 0x10000;
class UserMemory final : public amd_radeon::IAmdRadeonUserMemory {
 public:
  uint8_t bytes[64] = {};
  bool copy_from_user(uint64_t address, ByteView out) override {
    if (address < kValue || address - kValue > sizeof(bytes) - out.size()) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = bytes[address - kValue + i];
    return true;
  }
  bool copy_to_user(uint64_t address, ConstByteView in) override {
    if (address < kValue || address - kValue > sizeof(bytes) - in.size()) return false;
    for (uint64_t i = 0; i < in.size(); ++i) bytes[address - kValue + i] = in[i];
    return true;
  }
  uint32_t word() const { return uint32_t{bytes[0]} | (uint32_t{bytes[1]} << 8) | (uint32_t{bytes[2]} << 16) | (uint32_t{bytes[3]} << 24); }
};

amd_radeon::CsError ask(amd_radeon::AmdRadeonInfo& info, UserMemory& memory, uint32_t request) {
  for (uint8_t& b : memory.bytes) b = 0;
  uint8_t q[16] = {};
  for (int i = 0; i < 4; ++i) q[i] = static_cast<uint8_t>(request >> (8 * i));
  for (int i = 0; i < 8; ++i) q[8 + i] = static_cast<uint8_t>(kValue >> (8 * i));
  return info.query(ConstByteView(q, sizeof(q)), memory, 1);
}

constexpr uint16_t kCypress = 0x6898, kBarts = 0x6738, kSumo = 0x9640, kCayman = 0x6718, kAruba = 0x9900;

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// The index of the first write to `offset` (with `bit` set, if given) in the register log; SIZE_MAX if none.
size_t last_write(const drivertest::RegisterModel& mmio, uint64_t offset) {
  const auto writes = mmio.writes();
  for (size_t i = writes.size(); i > 0; --i) {
    if (writes[i - 1].offset == offset) return i - 1;
  }
  return SIZE_MAX;
}

size_t first_write(const drivertest::RegisterModel& mmio, uint64_t offset, uint64_t bit = 0) {
  const auto writes = mmio.writes();
  for (size_t i = 0; i < writes.size(); ++i) {
    if (writes[i].offset == offset && (bit == 0 || (writes[i].value & bit) != 0)) return i;
  }
  return SIZE_MAX;
}

// What a stopped (or never started) device must have left: engines halted or never started, interrupts and the GART off, bus
// mastering off, nothing attached, every DMA buffer given back.
void expect_quiet(FakeAmdEvergreenBoard& b, uint64_t device_before) {
  CHECK((b.gpu.mmio.peek(0x1410) & 1) == 0);                    // VM_CONTEXT0_CNTL
  CHECK((b.gpu.mmio.peek(0x3E00) & 1) == 0);                    // IH_RB_CNTL enable
  CHECK((b.gpu.mmio.peek(0xD000) & 1) == 0);                    // DMA_RB_CNTL
  CHECK(!b.platform.bus_master);
  CHECK(b.lines.attached(FakeAmdEvergreenBoard::kLine) == 0);
  CHECK(b.arena.live_device_allocations() == device_before);
}

void start_and_stop(uint16_t device) {
  FakeAmdEvergreenBoard b(chip(device));
  const uint64_t before = b.arena.live_device_allocations();
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(dev.start());
  CHECK(dev.running() && dev.failed_step() == StartStep::Done && StringView(dev.status()).equals(StringView("running")));
  const AmdEvergreenChip& c = b.gpu.chip;
  drivertest::RegisterModel& mmio = b.gpu.mmio;

  // 7.1 step 6, 9.1: VRAM and GTT placement.
  const AmdEvergreenLayout& layout = dev.layout();
  CHECK(dev.vram_bytes() == FakeAmdEvergreenBoard::vram_bytes(c));
  CHECK(layout.address.vram_start == b.vram_start);
  CHECK(layout.address.gtt_size == (64ull << 20));
  CHECK(layout.address.gtt_start > layout.address.vram_end || layout.address.gtt_end < layout.address.vram_start);
  CHECK(layout.gart_table == b.vram_start + FakeAmdEvergreenBoard::kWindowOffset);
  // 9.2 / 9.3 programmed with that layout.
  CHECK(mmio.peek(0x2024) == ((((layout.address.vram_end >> 24) & 0xFFFF) << 16) | ((layout.address.vram_start >> 24) & 0xFFFF)));
  CHECK(mmio.peek(0x155C) == (layout.address.gtt_start >> 12) && mmio.peek(0x153C) == (layout.gart_table >> 12));
  CHECK((mmio.peek(0x1410) & 1) == 1);

  // The 7.2 order: MC programming, GART, gpu_init, RLC, IH, CP, DMA (the ring tests write nothing to these registers).
  const size_t mc = first_write(mmio, 0x2024), gart = first_write(mmio, 0x1410, 1), gpu = last_write(mmio, 0x98F8);   // gpu_init's (the golden tables write it too)
  const size_t rlc = first_write(mmio, 0x3F00, 1), ih = first_write(mmio, 0x3E00, 1), cp = first_write(mmio, 0xC104);
  const size_t dma = first_write(mmio, 0xD000, 1);
  CHECK(mc < gart && gart < gpu && gpu < rlc && rlc < ih && ih < cp && cp < dma && dma != SIZE_MAX);
  // Golden registers before all of it (7.1 step 4).
  const AmdEvergreenChip::GoldenTables golden = c.golden_tables();
  if (golden.count > 0 && !golden.table[0].empty()) CHECK(first_write(mmio, golden.table[0][0].offset) < mc);

  // The engines ran from GTT addresses only, through the GART: ring and IB tests on every ring.
  CHECK(b.translations.load() > 0);
  CHECK(b.cp.bad_addresses() == 0 && b.dma0.bad_addresses() == 0 && b.dma1.bad_addresses() == 0);
  CHECK(b.cp.ibs() == 1 && b.dma0.ibs() == 1 && b.dma1.ibs() == (c.cayman_path() ? 1u : 0u));
  CHECK(mmio.peek(0x8500) == amd_radeon::ring_test::kWritten);
  CHECK(dev.ring_ready(RingIndex::Gfx) && dev.ring_ready(RingIndex::Dma0) && dev.ring_ready(RingIndex::Dma1) == c.cayman_path());
  CHECK(!dev.ring_ready(RingIndex::Uvd));
  CHECK(b.platform.bus_master && b.lines.attached(FakeAmdEvergreenBoard::kLine) == 1 && dev.interrupts_attached());
  CHECK(dev.gart_table()->flush_failures() == 0 && dev.gart_table()->refused_writes() == 0);
  // IGPs: the RLC buffers are bound in the GTT and their addresses programmed (8.3).
  if (c.igp()) {
    const uint32_t sr = c.is(amd_radeon::Family::Aruba) ? 0x3F10 : 0x3F10;
    CHECK(mmio.peek(sr) != 0);
  }

  // 17: INFO values.
  const amd_radeon::AmdRadeonInfoFacts facts = dev.info_facts();
  CHECK(facts.tile_config == dev.topology().tile_config && facts.backend_map == dev.topology().backend_map);
  CHECK(facts.active_cus == dev.topology().active_simds && facts.active_cus > 0);
  CHECK(facts.reference_clock_10khz == 2700 && facts.max_sclk_10khz == 72500);
  if (c.cayman_path()) CHECK(facts.max_shader_engines == c.config().shader_engines && facts.max_backends == 0);
  else CHECK(facts.max_backends == c.config().backends && facts.max_shader_engines == 0);
  CHECK(dev.info() != nullptr);
  if (dev.info()) {
    UserMemory memory;
    namespace info = amd_radeon::info;
    CHECK(ask(*dev.info(), memory, info::kTilingConfig) == amd_radeon::CsError::Ok && memory.word() == dev.topology().tile_config);
    CHECK(ask(*dev.info(), memory, info::kBackendMap) == amd_radeon::CsError::Ok && memory.word() == dev.topology().backend_map);
    CHECK(ask(*dev.info(), memory, info::kActiveCuCount) == amd_radeon::CsError::Ok && memory.word() == dev.topology().active_simds);
    CHECK(ask(*dev.info(), memory, info::kAccelWorking2) == amd_radeon::CsError::Ok && memory.word() == 1);
    CHECK(ask(*dev.info(), memory, info::kRingWorking) != amd_radeon::CsError::Fault);
    // 17: per-process VM sizes exist only on the Cayman path.
    const bool va = ask(*dev.info(), memory, info::kVaStart) == amd_radeon::CsError::Ok;
    CHECK(va == c.cayman_path());
    CHECK((ask(*dev.info(), memory, info::kIbVmMaxSize) == amd_radeon::CsError::Ok) == c.cayman_path());
  }
  // The GPU clock counter (capture, then the two halves).
  mmio.poke(0x3F38, 0x89ABCDEF);
  mmio.poke(0x3F3C, 0x01234567);
  CHECK(dev.gpu_clock_counter() == 0x0123456789ABCDEFull && mmio.writes_to(0x3F40).back() == 1);
  // READ_REG obeys the 6.4 whitelist.
  mmio.poke(0x8010, 0x1234);   // GRBM_STATUS
  CHECK(dev.read_register(0x8010) == 0x1234 && dev.read_register(0x5428) == 0);
  CHECK(!dev.crtc_from_object(1, nullptr));
  int32_t mc_temp = 0;
  CHECK(dev.temperature(&mc_temp));

  // A VM update on the Cayman path goes through the DMA ring (9.4).
  if (c.cayman_path()) {
    amd_radeon::AmdRadeonVm vm(b.arena, c.radeon(), dev.vram_pool());
    CHECK(vm.init(amd_radeon::vm_geometry(1, 9), 0) == amd_radeon::VmStatus::Ok);
    amd_radeon::AmdRadeonVmUpdate update(b.arena);
    amd_radeon::VmPlacement placement;
    placement.domain = amd_radeon::VmDomain::Gtt;
    placement.offset = AmdEvergreenDevice::kGttIbPool;
    CHECK(vm.map(amd_radeon::vm::kReservedBytes, 8192, placement, amd_radeon::vm::kPageReadable, false, dev.gart_table(), update) ==
          amd_radeon::VmStatus::Ok);
    amd_radeon::RingFence fence;
    CHECK(submit_vm_update(*dev.scheduler(), *dev.ib_pool(), RingIndex::Dma1, update, &fence) == VmUpdateStatus::Ok);
    CHECK(dev.scheduler()->wait(fence, 1'000'000) == amd_radeon::ScheduleStatus::Ok);
    CHECK(b.dma1.ibs() == 2 && b.dma1.unknown() == 0 && b.dma1.bad_addresses() == 0);
    vm.shutdown();
  }

  dev.stop();
  b.device = nullptr;
  CHECK(!dev.running());
  // 15.8: CP halted, scratch write-back masked, the RLC stopped.
  CHECK(mmio.peek(0x86D8) == ((1u << 28) | (1u << 26)) && mmio.peek(0x8540) == 0 && mmio.peek(0x3F00) == 0);
  expect_quiet(b, before);
  if (c.cayman_path()) CHECK((mmio.peek(0xD800) & 1) == 0);
  // Started again from scratch.
  b.device = &dev;
  CHECK(dev.start() && dev.running());
  CHECK(b.cp.ibs() == 2);
  dev.stop();
  b.device = nullptr;
  expect_quiet(b, before);
}

void suspend_resume(uint16_t device) {
  FakeAmdEvergreenBoard b(chip(device));
  const uint64_t before = b.arena.live_device_allocations();
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(!dev.suspend() && !dev.resume());   // not running
  drivertest::RegisterModel& mmio = b.gpu.mmio;
  const uint32_t pin_bits = (1u << 31) | (0xFu << 24);
  mmio.poke(0x5E78, pin_bits);                // the firmware left the audio pin on (the golden registers rewrite it)
  CHECK(dev.audio() == nullptr);
  CHECK(dev.start());
  // 7.2 step 13: audio set up with its pin off (Aruba: RadeonKmsCore's DCE6 set, through the endpoint pair).
  CHECK(dev.audio() != nullptr);
  const bool dce4_audio = !b.gpu.chip.dce6();
  if (dce4_audio) {
    // The golden value (0x001000F0: jack detection, codec hot-plug) stays; the pin-enable bits are off, then follow the sink.
    CHECK(mmio.peek(0x5E78) == 0x001000F0u);
    CHECK(dev.audio()->detect(0, true) == AudioStatus::Ok && mmio.peek(0x5E78) == (0x001000F0u | pin_bits));
  }
  const uint32_t posts = b.platform.asic_inits;
  CHECK(dev.suspend() && dev.suspended() && StringView(dev.status()).equals(StringView("suspended")));
  CHECK(!dev.suspend());
  // 15.8 step 1: the audio teardown turns the pin off.
  if (dce4_audio) CHECK(mmio.peek(0x5E78) == 0x001000F0u && !dev.audio()->pin_enabled_for(0));
  // 15.8: the GART off with its L2 values, the IH stopped (pointers 0), the engines halted.
  CHECK(mmio.peek(0x1410) == 0 && mmio.peek(0x1414) == 0);
  CHECK((mmio.peek(0x3E00) & 1) == 0 && mmio.peek(0x3E08) == 0 && mmio.peek(0x3E0C) == 0);
  CHECK(mmio.peek(0x86D8) == ((1u << 28) | (1u << 26)) && (mmio.peek(0xD000) & 1) == 0 && mmio.peek(0x3F00) == 0);
  CHECK(!dev.ring_ready(RingIndex::Gfx));
  // The VBIOS lost the scratch value; VRAM lost the GART table.
  mmio.poke(0x8500, 0);
  for (uint32_t& w : b.window) w = 0;
  CHECK(dev.resume() && dev.running() && !dev.suspended());
  CHECK(b.platform.asic_inits == posts + 1);   // ASIC_Init runs unconditionally on resume
  CHECK(mmio.peek(0x8500) == amd_radeon::ring_test::kWritten && dev.ring_ready(RingIndex::Gfx));
  CHECK(b.cp.ibs() == 2 && b.cp.bad_addresses() == 0 && b.dma0.bad_addresses() == 0);
  // The table came back from the shadow.
  CHECK(dev.gart_table()->entry(AmdEvergreenDevice::kGttGfxRing / 4096) != 0);
  // A failing resume leaves the device stopped and quiet.
  CHECK(dev.suspend());
  b.platform.asic_init_ok = false;
  CHECK(!dev.resume() && !dev.running() && dev.failed_step() == StartStep::Post);
  expect_quiet(b, before);
  b.device = nullptr;
}

void cayman_saves_contexts() {
  FakeAmdEvergreenBoard b(chip(kCayman));
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(dev.start());
  b.gpu.mmio.poke(0x1540, 0x4567);   // VM_CONTEXT1_PAGE_TABLE_BASE_ADDR, as a VM would have set it
  CHECK(dev.suspend());
  CHECK(dev.resume());
  CHECK(b.gpu.mmio.peek(0x1540) == 0x4567);   // restored by the GART enable (9.3 step 4, 15.8)
  dev.stop();
  b.device = nullptr;
}

void not_posted_and_bios() {
  {
    // Not posted: ASIC_Init before the golden registers.
    FakeAmdEvergreenBoard b(chip(kCypress));
    b.gpu.mmio.poke(0x5428, 0);
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && b.platform.asic_inits == 1);
    dev.stop();
    b.device = nullptr;
  }
  {
    // Posted: no ASIC_Init at load.
    FakeAmdEvergreenBoard b(chip(kCypress));
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && b.platform.asic_inits == 0);
    dev.stop();
    b.device = nullptr;
  }
  {
    FakeAmdEvergreenBoard b(chip(kCypress));
    b.platform.has_bios = false;
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    CHECK(!dev.start() && dev.failed_step() == StartStep::Bios);
    CHECK(b.gpu.mmio.write_count() == 0);   // nothing touched
    expect_quiet(b, before);
  }
  {
    FakeAmdEvergreenBoard b(chip(kCypress));
    b.gpu.mmio.poke(0x5428, 0);
    b.platform.asic_init_ok = false;
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    CHECK(!dev.start() && dev.failed_step() == StartStep::Post);
  }
}

void failures() {
  {
    // 7.1 step 7: a DCE5 discrete chip without its MC firmware does not start.
    FakeAmdEvergreenBoard b(chip(kBarts));
    b.files.drop(b.gpu.chip.firmware_name(FirmwareImage::Mc));
    b.reload_firmware();
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    CHECK(!dev.start() && dev.failed_step() == StartStep::Firmware);
    expect_quiet(b, before);
  }
  {
    // A CP that never fetches: the ring test runs out, everything is undone.
    FakeAmdEvergreenBoard b(chip(kCypress));
    b.cp.stalled = true;
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(!dev.start() && dev.failed_step() == StartStep::RingTests);
    CHECK(b.gpu.mmio.peek(0x86D8) == ((1u << 28) | (1u << 26)));
    expect_quiet(b, before);
    b.device = nullptr;
  }
  {
    // A DMA engine that never fetches.
    FakeAmdEvergreenBoard b(chip(kCayman));
    b.dma1.stalled = true;
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(!dev.start() && dev.failed_step() == StartStep::RingTests);
    expect_quiet(b, before);
    b.device = nullptr;
  }
  {
    // The TLB flush fails: the GART enable fails.
    FakeAmdEvergreenBoard b(chip(kCypress));
    b.flush_response = 2;
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    CHECK(!dev.start() && dev.failed_step() == StartStep::GartEnable);
    expect_quiet(b, before);
  }
  {
    // Bus mastering refused.
    FakeAmdEvergreenBoard b(chip(kCypress));
    b.platform.bus_master_ok = false;
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    CHECK(!dev.start() && dev.failed_step() == StartStep::Interrupts);
    CHECK(b.gpu.mmio.peek(0x3F00) == 0);   // the RLC was stopped again
    expect_quiet(b, before);
  }
  {
    // A window outside the visible VRAM, and no window at all.
    FakeAmdEvergreenBoard b(chip(kCypress));
    AmdEvergreenDeviceSetup s = b.setup();
    s.vram_window_offset = FakeAmdEvergreenBoard::kVisibleBytes;
    AmdEvergreenDevice dev(b.gpu.chip, s);
    CHECK(!dev.start() && dev.failed_step() == StartStep::Vram);
    s = b.setup();
    s.vram_window = ByteView();
    AmdEvergreenDevice none(b.gpu.chip, s);
    CHECK(!none.start() && none.failed_step() == StartStep::Vram);
    // A window too small for the GART table.
    s = b.setup();
    s.vram_window = s.vram_window.first(64u << 10);
    AmdEvergreenDevice small(b.gpu.chip, s);
    CHECK(!small.start() && small.failed_step() == StartStep::GartTable);
  }
  {
    // No CPU-visible VRAM (no BAR0 length).
    FakeAmdEvergreenBoard b(chip(kCypress));
    AmdEvergreenDeviceSetup s = b.setup();
    s.visible_vram_bytes = 0;
    AmdEvergreenDevice dev(b.gpu.chip, s);
    CHECK(!dev.start() && dev.failed_step() == StartStep::Vram);
  }
}

// Memory runs out at every allocation of start(): each failure leaves nothing behind; the first n that is enough starts.
void allocation_failures(uint16_t device) {
  bool started = false;
  for (uint32_t n = 0; n < 400 && !started; ++n) {
    FakeAmdEvergreenBoard b(chip(device));
    const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
    {
      AmdEvergreenDevice dev(b.gpu.chip, b.setup());
      b.device = &dev;
      b.arena.fail_after(n);
      started = dev.start();
      b.arena.fail_after(~0u);
      if (!started) {
        CHECK(dev.failed_step() == StartStep::Memory || dev.failed_step() == StartStep::Firmware ||
              dev.failed_step() == StartStep::RlcBuffers || dev.failed_step() == StartStep::RingTests ||
              dev.failed_step() == StartStep::GartTable);
        expect_quiet(b, device_before);
      }
      dev.stop();
      b.device = nullptr;
    }
    CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  }
  CHECK(started);
}

// --- 13.1 UVD.

constexpr uint32_t kUvdFirmwareBytes = 200 * 1024 + 12;   // not a multiple of 8: the fence word is rounded up

void add_uvd_firmware(FakeAmdEvergreenBoard& b) {
  b.files.add_file(amd_radeon::uvd_firmware_files(b.gpu.chip.family()).legacy, kUvdFirmwareBytes);
  b.reload_firmware();
}

uint32_t expected_chip_id(uint16_t device) {
  switch (device) {
    case kCypress: return 0x01000008;
    case kBarts: return 0x01000010;
    case kSumo: return 0x0100000C;
    case kCayman: return 0x0100000F;
    case kAruba: return 0x01000017;
  }
  return 0;
}

void uvd_bring_up(uint16_t device) {
  FakeAmdEvergreenBoard b(chip(device));
  add_uvd_firmware(b);
  const uint64_t before = b.arena.live_device_allocations();
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(dev.start());
  CHECK(dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::Ok && dev.uvd() != nullptr);
  CHECK(dev.ring_ready(RingIndex::Uvd));
  drivertest::RegisterModel& mmio = b.gpu.mmio;
  const uint64_t buffer = dev.uvd_buffer_address();
  // The buffer lies in the driver's VRAM window, page aligned; the firmware was copied to its start.
  const uint64_t window = b.vram_start + b.window_offset;
  CHECK(buffer >= window && buffer + 4096 <= window + b.window_size && (buffer & 0xFFF) == 0);
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(b.window.data()) + (buffer - window);
  bool copied = true;
  for (uint32_t i = 0; i < kUvdFirmwareBytes; ++i) copied = copied && bytes[i] == static_cast<uint8_t>((i * 13 + 5) & 0xFF);
  CHECK(copied);
  // Windows (rv770d.h range), the address extensions and the chip id of 13.1.
  CHECK(mmio.peek(0xF4D8) == static_cast<uint32_t>(buffer >> 3));
  CHECK(mmio.peek(0xF4DC) == ((kUvdFirmwareBytes + 4 + 4095) & ~4095u) >> 3);
  const uint32_t segment = static_cast<uint32_t>((buffer >> 28) & 0xF);
  CHECK(mmio.peek(0xF594) == ((segment << 12) | segment));
  // UVD_LMI_EXT40_ADDR: the resume value of 13.1 first; the start sequence (RadeonKmsCore.md 13.1) then writes the ring's form.
  const std::vector<uint64_t> ext40 = mmio.writes_to(0xF498);
  CHECK(ext40.size() >= 2 && ext40[0] == (((buffer >> 32) & 0xFF) | (0x9u << 16) | (1u << 31)));
  CHECK(ext40.back() == (((dev.gtt_address(AmdEvergreenDevice::kGttUvdRing) >> 32) & 0xFF) | (0x7u << 16) | (1u << 31)));
  CHECK(mmio.peek(0xF4D4) == expected_chip_id(device) && b.gpu.chip.uvd_chip_id() == expected_chip_id(device));
  // The IB test: a create then a destroy message, each fenced; the fence word sits after the firmware, rounded up to 8 bytes.
  CHECK(b.uvd.message_types() == (std::vector<uint32_t>{0, 2}));
  CHECK(b.uvd.messages().size() == 2 && b.uvd.messages()[0] == buffer + dev.uvd()->buffer_bytes() - 4096);
  CHECK(b.uvd.fences() == 2 && b.uvd.traps() >= 2 && b.uvd.bad_addresses() == 0);
  const uint64_t fence_offset = (kUvdFirmwareBytes + 7) & ~7u;
  CHECK(b.window[(buffer - window + fence_offset) / 4] == 2);
  // Clocks: off again after the bring-up and after the IB test.
  if (b.gpu.chip.igp()) {
    const std::vector<uint32_t>& asked = b.platform.pll.clocks;
    CHECK(asked.size() >= 8 && asked[0] == 53300 && asked[1] == 40000 && asked[2] == 0 && asked[3] == 0);
    CHECK(mmio.peek(0x820) == 0);   // CG_SCRATCH1: both clocks 0 MHz at the end
  } else {
    CHECK((mmio.peek(0x718) & 0x6) == 0x6);   // UPLL bypassed and asleep
    CHECK(mmio.writes_to(0x720).size() == 2);  // the feedback divider of the bring-up and of the IB test
  }
  // Suspend stops it (ring held, VCPU in reset); resume brings it back with a new IB test.
  CHECK(dev.suspend());
  CHECK(!dev.uvd_ready() && !dev.ring_ready(RingIndex::Uvd) && mmio.peek(0xF6A4) == 0x11010101u);
  CHECK(dev.resume() && dev.uvd_ready());
  CHECK(b.uvd.message_types() == (std::vector<uint32_t>{0, 2, 0, 2}));
  dev.stop();
  CHECK(!dev.uvd_ready());
  expect_quiet(b, before);
  b.device = nullptr;
}

// UVD that cannot come up stays off; the GPU runs.
void uvd_stays_off() {
  {
    FakeAmdEvergreenBoard b(chip(kCypress));   // no UVD file
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && !dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::Unsupported && !dev.ring_ready(RingIndex::Uvd));
    CHECK(b.gpu.mmio.writes_to(0xF4D4).empty());
    dev.stop();
    b.device = nullptr;
  }
  {
    // The VCPU never reports running: NotResponding after ten attempts, left stopped.
    FakeAmdEvergreenBoard b(chip(kBarts));
    add_uvd_firmware(b);
    b.uvd.responding = false;
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && dev.ring_ready(RingIndex::Gfx));
    CHECK(!dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::NotResponding && b.uvd.messages().empty());
    CHECK(b.gpu.mmio.peek(0xF6A4) == 0x11010101u);
    // A resume does not retry it (as the radeon driver keeps a failed UVD off).
    CHECK(dev.suspend() && dev.resume() && !dev.uvd_ready());
    dev.stop();
    b.device = nullptr;
  }
  {
    // Fences never land: the IB test times out, UVD is detached and stopped, its waiters woken.
    FakeAmdEvergreenBoard b(chip(kCayman));
    add_uvd_firmware(b);
    b.uvd.drop_fences = true;
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && dev.ring_ready(RingIndex::Gfx));
    CHECK(!dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::TimedOut && !dev.ring_ready(RingIndex::Uvd));
    dev.stop();
    b.device = nullptr;
  }
  {
    // The UPLL never acknowledges: ClockFailed.
    FakeAmdEvergreenBoard b(chip(kCypress));
    add_uvd_firmware(b);
    b.uvd.upll_acknowledges = false;
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && !dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::ClockFailed);
    dev.stop();
    b.device = nullptr;
  }
  {
    // An IGP whose BIOS cannot compute dividers, and one whose divider computation fails.
    FakeAmdEvergreenBoard b(chip(kSumo));
    add_uvd_firmware(b);
    b.platform.has_engine_pll = false;
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && !dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::ClockFailed);
    dev.stop();
    b.platform.has_engine_pll = true;
    b.platform.pll.fail = true;
    CHECK(dev.start() && !dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::ClockFailed);
    dev.stop();
    b.device = nullptr;
  }
  {
    // A VRAM window too small for the firmware buffer: BadBuffer, nothing of UVD written.
    FakeAmdEvergreenBoard b(chip(kAruba), 1ull << 20);
    add_uvd_firmware(b);
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && !dev.uvd_ready() && dev.uvd_status() == amd_radeon::UvdStatus::BadBuffer);
    CHECK(b.gpu.mmio.writes_to(0xF4D4).empty() && b.gpu.mmio.writes_to(0xF68C).empty());
    dev.stop();
    expect_quiet(b, before);
    b.device = nullptr;
  }
}

// An allocation failure anywhere: the device either fails quietly or starts (with UVD off when one of its allocations failed), and
// nothing leaks; some count lets UVD up.
void uvd_allocation_failures() {
  bool uvd_up = false;
  for (uint32_t n = 0; n < 600 && !uvd_up; ++n) {
    FakeAmdEvergreenBoard b(chip(kBarts));
    add_uvd_firmware(b);
    const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
    {
      AmdEvergreenDevice dev(b.gpu.chip, b.setup());
      b.device = &dev;
      b.arena.fail_after(n);
      const bool started = dev.start();
      b.arena.fail_after(~0u);
      if (!started) expect_quiet(b, device_before);
      if (started) {
        CHECK(dev.uvd_ready() || dev.uvd_status() != amd_radeon::UvdStatus::Ok);
        uvd_up = dev.uvd_ready();
      }
      dev.stop();
      b.device = nullptr;
    }
    CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  }
  CHECK(uvd_up);
}

void polling_without_line() {
  FakeAmdEvergreenBoard b(chip(kCypress));
  b.lines.refuse_attach = true;
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(dev.start() && !dev.interrupts_attached());
  dev.stop();
  b.device = nullptr;
  AmdEvergreenDeviceSetup s = b.setup();
  s.interrupts = nullptr;
  AmdEvergreenDevice no_lines(b.gpu.chip, s);
  b.device = &no_lines;
  CHECK(no_lines.start() && !no_lines.interrupts_attached());
  no_lines.stop();
  b.device = nullptr;
}

void threads_poll_while_submitting() {
  FakeAmdEvergreenBoard b(chip(kCayman));
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(dev.start());
  std::atomic<bool> done{false};
  std::vector<std::thread> pollers;
  for (int i = 0; i < 3; ++i) {
    pollers.emplace_back([&] {
      while (!done.load()) {
        dev.poll();
        (void)b.lines.raise(FakeAmdEvergreenBoard::kLine);
      }
    });
  }
  AmdEvergreenGfxScratch scratch(b.gpu.mmio, 0x8504);   // SCRATCH_REG1: nothing else uses it
  for (int i = 0; i < 50; ++i) {
    CHECK(amd_radeon::run_ib_test(*dev.scheduler(), *dev.ib_pool(), RingIndex::Gfx, scratch) == amd_radeon::RingTestStatus::Passed);
    (void)dev.ib_pool()->reclaim(*dev.scheduler());
  }
  CHECK(b.cp.bad_addresses() == 0);
  done = true;
  for (std::thread& t : pollers) t.join();
  dev.stop();
  b.device = nullptr;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------------------------
// VCE on Aruba (13.2).

constexpr uint32_t kVceCodeBytes = 1000;

// A VCE 1.0 image (RadeonKmsCore.md 13.2): a 332-byte signature block (marker, code size, entry count, entries of chip id, key
// selector, nonce, signature) with an entry for each of `ids` (key 0x100 + i), then the code.
void add_vce_firmware(FakeAmdEvergreenBoard& b, const std::vector<uint32_t>& ids) {
  const char* name = amd_radeon::vce_firmware_file(amd_radeon::Family::Aruba);   // Cayman has none: Aruba's name
  CHECK(name != nullptr);
  if (name == nullptr) return;
  b.files.add_file(name, 332 + kVceCodeBytes);
  std::vector<uint8_t>& file = *b.files.file(name);
  auto put = [&file](uint64_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) file[at + i] = static_cast<uint8_t>(v >> (8 * i));
  };
  for (uint32_t i = 0; i < 332; ++i) file[i] = 0;
  put(0, 0xFFFFFFFFu);
  put(4, kVceCodeBytes);
  put(8, static_cast<uint32_t>(ids.size()));
  for (uint32_t i = 0; i < ids.size(); ++i) {
    put(12 + 40 * i, ids[i]);
    put(16 + 40 * i, 0x100 + i);
  }
  b.reload_firmware();
}

void vce_bring_up() {
  FakeAmdEvergreenBoard b(chip(kAruba));
  add_vce_firmware(b, {0x01000014, 0x01000017});
  b.vce.expected_key = 0x101;   // Aruba's entry is the second
  const uint64_t before = b.arena.live_device_allocations();
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(dev.start());
  CHECK(dev.vce_ready() && dev.vce_status() == VceState::Ok && dev.vce() != nullptr && dev.vce()->key_select() == 0x101);
  CHECK(dev.ring_ready(RingIndex::Vce1) && dev.ring_ready(RingIndex::Vce2));
  drivertest::RegisterModel& mmio = b.gpu.mmio;
  // The firmware buffer in the VRAM window, page aligned.
  const uint64_t buffer = dev.vce_buffer_address();
  const uint64_t window = b.vram_start + b.window_offset;
  CHECK(buffer >= window && buffer + 462848 <= window + b.window_size && (buffer & 0xFFF) == 0);
  // The rings in the GTT after the UVD ring, sizes in words (4 KiB each).
  CHECK(mmio.peek(0x20180) == static_cast<uint32_t>(dev.gtt_address(AmdEvergreenDevice::kGttVce1Ring)));
  CHECK(mmio.peek(0x2016C) == static_cast<uint32_t>(dev.gtt_address(AmdEvergreenDevice::kGttVce2Ring)));
  CHECK(mmio.peek(0x20188) == 1024 && mmio.peek(0x20174) == 1024);
  CHECK(AmdEvergreenDevice::kGttVce1Ring == AmdEvergreenDevice::kGttUvdRing + AmdEvergreenDevice::kUvdRingBytes);
  // The key selector of the signature check; ECCLK programmed through the engine PLL (40000 asked).
  CHECK(mmio.peek(0x20E18) == 0x101 && b.vce.fw_reads() >= 1);
  bool asked = false;
  for (const uint32_t clock : b.platform.pll.clocks) asked = asked || clock == 40000;
  CHECK(asked && !mmio.writes_to(0x620).empty());   // CG_ECLK_CNTL
  // Ring tests (an END on each ring), then the IB test on each ring: a session create and a destroy, each fenced into the ring's
  // write-back slot (3072 + 4 x ring).
  CHECK(b.vce.ends(0) >= 1 && b.vce.ends(1) >= 1);
  CHECK(b.vce.ibs() == 4 && b.vce.fences(0) == 2 && b.vce.fences(1) == 2 && b.vce.bad_addresses() == 0);
  const uint64_t wb = dev.gtt_address(AmdEvergreenDevice::kGttWriteback);
  CHECK(b.vce.fence_addresses().size() == 4 && b.vce.fence_addresses()[0] == wb + 3072 + 4 * 6 &&
        b.vce.fence_addresses()[3] == wb + 3072 + 4 * 7);
  // Suspend: the rings leave the scheduler; resume brings VCE back with new tests.
  CHECK(dev.suspend());
  CHECK(!dev.vce_ready() && !dev.ring_ready(RingIndex::Vce1) && !dev.ring_ready(RingIndex::Vce2));
  CHECK(dev.resume() && dev.vce_ready() && dev.ring_ready(RingIndex::Vce2));
  CHECK(b.vce.ibs() == 8 && b.vce.fences(0) == 4 && b.vce.fences(1) == 4 && b.vce.bad_addresses() == 0);
  dev.stop();
  CHECK(!dev.vce_ready() && dev.vce() == nullptr);
  expect_quiet(b, before);
  b.device = nullptr;
}

// VCE that cannot come up stays off; the GPU (and UVD) run.
void vce_stays_off() {
  {
    FakeAmdEvergreenBoard b(chip(kCayman));   // no VCE on Cayman, even with the file present
    add_vce_firmware(b, {0x01000017});
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && !dev.vce_ready() && dev.vce_status() == VceState::Unsupported && !dev.ring_ready(RingIndex::Vce1));
    CHECK(b.gpu.mmio.writes_to(0x20E18).empty());
    dev.stop();
    b.device = nullptr;
  }
  {
    FakeAmdEvergreenBoard b(chip(kAruba));   // no file
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && dev.vce_status() == VceState::Unsupported && !dev.vce_ready());
    dev.stop();
    b.device = nullptr;
  }
  struct Case {
    std::vector<uint32_t> ids;
    uint32_t key;
    bool loads, runs, fences, pll, small_window;
    VceState want;
  };
  const Case cases[] = {
      {{0x01000014}, 0x100, true, true, true, true, false, VceState::NoSignature},
      {{0x01000017}, 0x155, true, true, true, true, false, VceState::SignatureRejected},
      {{0x01000017}, 0x100, false, true, true, true, false, VceState::NotResponding},
      {{0x01000017}, 0x100, true, false, true, true, false, VceState::RingTestFailed},
      {{0x01000017}, 0x100, true, true, false, true, false, VceState::TimedOut},
      {{0x01000017}, 0x100, true, true, true, false, false, VceState::Failed},
      {{0x01000017}, 0x100, true, true, true, true, true, VceState::BadBuffer},
  };
  for (const Case& c : cases) {
    FakeAmdEvergreenBoard b(chip(kAruba), c.small_window ? (512ull << 10) : FakeAmdEvergreenBoard::kWindowBytes);
    add_vce_firmware(b, c.ids);
    b.vce.expected_key = c.key;
    b.vce.vcpu_loads = c.loads;
    b.vce.rings_run = c.runs;
    b.vce.drop_fences = !c.fences;
    b.platform.has_engine_pll = c.pll;
    const uint64_t before = b.arena.live_device_allocations();
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start());
    CHECK(!dev.vce_ready() && dev.vce() == nullptr && !dev.ring_ready(RingIndex::Vce1) && !dev.ring_ready(RingIndex::Vce2));
    if (dev.vce_status() != c.want) printf("vce case %s: got %s\n", vce_state_name(c.want), vce_state_name(dev.vce_status()));
    CHECK(dev.vce_status() == c.want);
    CHECK(dev.ring_ready(RingIndex::Gfx));
    // The other rings still work after VCE failed.
    CHECK(dev.suspend() && dev.resume() && !dev.vce_ready() && dev.ring_ready(RingIndex::Gfx));
    dev.stop();
    expect_quiet(b, before);
    b.device = nullptr;
  }
}

// Every allocation failure while VCE comes up leaves VCE off or the device not started, never a leak.
void vce_allocation_failures() {
  bool vce_up = false;
  for (uint32_t n = 0; n < 800 && !vce_up; ++n) {
    FakeAmdEvergreenBoard b(chip(kAruba));
    add_vce_firmware(b, {0x01000017});
    const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
    {
      AmdEvergreenDevice dev(b.gpu.chip, b.setup());
      b.device = &dev;
      b.arena.fail_after(n);
      const bool started = dev.start();
      b.arena.fail_after(~0u);
      if (!started) expect_quiet(b, device_before);
      if (started) {
        CHECK(dev.vce_ready() || dev.vce_status() != VceState::Ok);
        vce_up = dev.vce_ready();
      }
      dev.stop();
      b.device = nullptr;
    }
    CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  }
  CHECK(vce_up);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// 7.1 step 8 and 15.7: the power states read from the BIOS image, the profile method set up and applied once the rings run.

namespace pp = drivertest::evergreen_powerplay;
using hardware::amd_radeon::PmChangeStatus;

struct PmBoard {
  explicit PmBoard(uint16_t device, const std::vector<uint8_t>* bios = nullptr, bool with_table = true) : b(chip(device)) {
    atom.table(10, 1, 1);   // SetEngineClock
    atom.table(11, 1, 1);   // SetMemoryClock
    atom.table(67, 1, 3);   // SetVoltage
    atom.answer = [](uint32_t index, hardware::amd_radeon::AtomArgs& args, std::vector<uint8_t>&) {
      if (index == 67 && args.get8(1) == 6) args.put16(2, args.get16(2) == 0xFF01 ? 1175 : 0);   // GET_VOLTAGE_LEVEL
    };
    if (bios) {
      b.platform.bios = *bios;
    } else {
      amdatomtest::ImageBuilder builder;
      const std::vector<uint8_t> table = pp::pplib(pp::kStates, pp::kClocks, pp::kNonClocks);
      if (with_table) (void)builder.data(hardware::amd_atom::data::kPowerPlayInfo, table, 4, 1);
      b.platform.bios = builder.build();
    }
    b.platform.runner = &atom;
  }
  FakeAmdEvergreenBoard b;
  drivertest::FakeAmdRadeonAtom atom;
};

void pm_bring_up(uint16_t device) {
  PmBoard p(device);
  FakeAmdEvergreenBoard& b = p.b;
  AmdEvergreenDevice dev(b.gpu.chip, b.setup());
  b.device = &dev;
  CHECK(dev.start());
  CHECK(dev.pm() != nullptr && dev.pm()->ready());
  CHECK(dev.power_table_source() == PowerTableSource::PowerPlay && dev.pm_init_status() == PmInitStatus::Ok);
  CHECK(!dev.pm_deferred());
  // The clocks INFO reports are the controller's.
  CHECK(dev.current_sclk_10khz() == dev.pm()->current().engine && dev.current_mclk_10khz() == dev.pm()->current().memory);
  CHECK(dev.pm_last_change() == PmChangeStatus::Ok || dev.pm_last_change() == PmChangeStatus::Unchanged);
  // Applying the same profile again changes nothing and runs no command table.
  const size_t runs = p.atom.runs.size();
  CHECK(dev.pm_apply() == PmChangeStatus::Unchanged && p.atom.runs.size() == runs);

  // A CRTC the firmware lit (CRTC_MASTER_EN): the change waits, nothing runs.
  b.gpu.mmio.poke(0x6E70, 1);
  CHECK(dev.pm()->set_profile(hardware::amd_radeon::PmProfileChoice::Low) != PmChangeStatus::RingsBusy);
  const size_t after_profile = p.atom.runs.size();
  b.gpu.mmio.poke(0x6E70 + 0xC00, 0);
  CHECK(dev.pm_apply() == PmChangeStatus::Unchanged && dev.pm_deferred() && p.atom.runs.size() == after_profile);
  // Resume: mc_stop's EFI workaround (12.4 step 4) turns the firmware's CRTC off, so the deferred change is made then.
  CHECK(dev.suspend() && dev.resume());
  CHECK((b.gpu.mmio.peek(0x6E70) & 1) == 0 && !dev.pm_deferred());
  CHECK(dev.pm() != nullptr && dev.current_sclk_10khz() == dev.pm()->current().engine);
  CHECK(dev.pm_apply() == PmChangeStatus::Unchanged);
  // Suspended: no change.
  CHECK(dev.suspend());
  const size_t suspended_runs = p.atom.runs.size();
  CHECK(dev.pm_apply() == PmChangeStatus::Unchanged && p.atom.runs.size() == suspended_runs);
  CHECK(dev.resume());
  dev.stop();
  b.device = nullptr;
}

// Without a runner, without a BIOS image, with a broken image or without a PowerPlay table the device still runs; the clocks are
// the posted ones whenever no controller exists.
void pm_absent_or_bad() {
  {
    FakeAmdEvergreenBoard b(chip(kCypress));   // the default fake platform: no image, no runner
    AmdEvergreenDevice dev(b.gpu.chip, b.setup());
    b.device = &dev;
    CHECK(dev.start() && dev.pm() == nullptr && dev.pm_init_status() == PmInitStatus::NoProfiles);
    const ClockInfo posted = b.platform.clock_info();
    CHECK(dev.current_sclk_10khz() == posted.default_sclk_10khz && dev.current_mclk_10khz() == posted.default_mclk_10khz);
    CHECK(dev.pm_apply() == PmChangeStatus::Unchanged);
    dev.stop();
    b.device = nullptr;
  }
  {
    PmBoard p(kCypress);
    p.b.platform.runner = nullptr;   // an image but no interpreter (R1)
    AmdEvergreenDevice dev(p.b.gpu.chip, p.b.setup());
    p.b.device = &dev;
    CHECK(dev.start() && dev.pm() == nullptr && p.atom.runs.empty());
    dev.stop();
    p.b.device = nullptr;
  }
  {
    const std::vector<uint8_t> garbage(512, 0x5A);   // no ATOM header
    PmBoard p(kBarts, &garbage);
    AmdEvergreenDevice dev(p.b.gpu.chip, p.b.setup());
    p.b.device = &dev;
    CHECK(dev.start() && dev.pm() == nullptr && p.atom.runs.empty() && dev.ring_ready(RingIndex::Gfx));
    dev.stop();
    p.b.device = nullptr;
  }
  {
    // Truncations and bit flips of a good image: never a crash, and the device always runs.
    PmBoard good(kCypress);
    const std::vector<uint8_t> image = good.b.platform.bios;
    for (size_t cut = 0; cut < image.size(); cut += 97) {
      std::vector<uint8_t> bytes(image.begin(), image.begin() + static_cast<long>(cut));
      PmBoard p(kCypress, &bytes);
      AmdEvergreenDevice dev(p.b.gpu.chip, p.b.setup());
      p.b.device = &dev;
      CHECK(dev.start() && dev.running());
      dev.stop();
      p.b.device = nullptr;
    }
    for (size_t at = 0; at < image.size(); at += 53) {
      std::vector<uint8_t> bytes = image;
      bytes[at] ^= static_cast<uint8_t>(1u << (at % 8));
      PmBoard p(kCypress, &bytes);
      AmdEvergreenDevice dev(p.b.gpu.chip, p.b.setup());
      p.b.device = &dev;
      CHECK(dev.start() && dev.running());
      if (dev.pm()) CHECK(dev.current_sclk_10khz() == dev.pm()->current().engine);
      dev.stop();
      p.b.device = nullptr;
    }
  }
  {
    PmBoard p(kCypress, nullptr, false);   // an ATOM image without a PowerPlay table: the single default state
    AmdEvergreenDevice dev(p.b.gpu.chip, p.b.setup());
    p.b.device = &dev;
    CHECK(dev.start() && dev.power_table_source() == PowerTableSource::FirmwareDefault);
    dev.stop();
    p.b.device = nullptr;
  }
}

// Every allocation failure while the power management is set up leaves it off or the device not started, never a leak.
void pm_allocation_failures() {
  bool pm_up = false;
  for (uint32_t n = 0; n < 400 && !pm_up; ++n) {
    PmBoard p(kBarts);
    FakeAmdEvergreenBoard& b = p.b;
    const uint64_t device_before = b.arena.live_device_allocations(), heap_before = b.arena.live_heap_allocations();
    {
      AmdEvergreenDevice dev(b.gpu.chip, b.setup());
      b.device = &dev;
      b.arena.fail_after(n);
      const bool started = dev.start();
      b.arena.fail_after(~0u);
      if (!started) expect_quiet(b, device_before);
      if (started) pm_up = dev.pm() != nullptr;
      dev.stop();
      b.device = nullptr;
    }
    CHECK(b.arena.live_device_allocations() == device_before && b.arena.live_heap_allocations() == heap_before);
  }
  CHECK(pm_up);
}

int main() {
  for (const uint16_t d : {kCypress, kBarts, kSumo, kCayman, kAruba}) start_and_stop(d);
  suspend_resume(kCypress);
  suspend_resume(kCayman);
  suspend_resume(kAruba);
  cayman_saves_contexts();
  not_posted_and_bios();
  failures();
  allocation_failures(kCypress);
  allocation_failures(kSumo);
  polling_without_line();
  threads_poll_while_submitting();
  for (const uint16_t d : {kCypress, kBarts, kSumo, kCayman, kAruba}) uvd_bring_up(d);
  uvd_stays_off();
  uvd_allocation_failures();
  vce_bring_up();
  vce_stays_off();
  vce_allocation_failures();
  for (const uint16_t d : {kCypress, kBarts, kSumo, kCayman, kAruba}) pm_bring_up(d);
  pm_absent_or_bad();
  pm_allocation_failures();
  if (g_failed != 0) {
    printf("AmdEvergreenDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenDeviceTest: all passed\n");
  return 0;
}
