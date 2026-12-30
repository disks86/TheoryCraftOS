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

// Host test of the whole bring-up of a GFX6 / GFX7 GPU (docs/Hardware/AMD/SouthernSeaIslands.md sections 7.1, 14, 15.7, 18) on the board
// model of tests/FakeAmdSiBoard.hpp: AmdSiDevice::start() from identification to the indirect-buffer tests, which wait for their fences
// through the IH and the MSI; the SRBM read-error self-test of 18.6; polling when there is no line; VM faults and many entries from several
// threads through the deferred work; suspend and resume (15.7); and a start failing at every allocation and at each hardware step, with
// everything undone (memory, line, MSI, bus mastering, engines off).
//
// Built twice: with host threads (the deferred work has its thread; waits block on the fence timelines) and, with AMDSI_DEVICE_PUMP, with
// the kernel stubs (no thread: every wait processes the IH itself).
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <vector>
#include "FakeAmdSiBoard.hpp"
#include "FakeAmdSiVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmcLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiBoard;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)
#define CHECK_STATUS(device, text) do { if (strcmp((device).status(), (text)) != 0) { printf("FAILED line %d: status \"%s\", expected \"%s\"\n", __LINE__, (device).status(), (text)); ++g_failed; } } while (0)

namespace {

#if defined(AMDSI_DEVICE_PUMP)
constexpr bool kThreaded = false;
#else
constexpr bool kThreaded = true;
#endif

struct Card {
  Chip chip;
  uint16_t device;
  const char* name;
};
constexpr Card kHainan{Chip::Hainan, 0x6660, "Hainan"};     // GFX6, no display engine, two copy engines, three CP rings
constexpr Card kBonaire{Chip::Bonaire, 0x6650, "Bonaire"};  // GFX7 discrete, DCE 8.2, MEC and doorbells
constexpr Card kKaveri{Chip::Kaveri, 0x1304, "Kaveri"};     // GFX7 APU: video memory in system memory, no MC microcode

DeviceOptions options_for(FakeAmdSiBoard& board) {
  DeviceOptions o;
  o.msi_destination = Optional<uint64_t>(0);
  if (has_display(board.info)) o.display = &board.display;
  o.engine.ih_ring_bytes = 16 * 1024;
  o.engine.gfx_ring_bytes = 64 * 1024;
  o.engine.aux_ring_bytes = 16 * 1024;
  o.engine.dma_ring_bytes = 16 * 1024;
  o.engine.compute_ring_bytes = 16 * 1024;
  o.engine.gart_bytes = 64ull << 20;
  o.engine.reserved_vram_bytes = 4ull << 20;
  return o;
}

void prepare(FakeAmdSiBoard& board) {
  board.use_firmware(true);
  if (board.info.apu) board.gpu.bar.poke(0x2068, amdsitest::kBoardVramBase >> 22);   // MC_VM_FB_OFFSET: the carve-out (9.7)
}

// Everything the device took is back and the card is as quiet as the firmware left it.
void check_released(FakeAmdSiBoard& board, int line) {
  const int before = g_failed;
  CHECK_EQ(board.arena.live_device_allocations(), 0);
  CHECK_EQ(board.arena.live_heap_allocations(), 0);
  CHECK_EQ(board.lines.total_attached(), 0);
  CHECK(!board.pci.msi_enabled());
  CHECK_EQ(board.pci.command() & 0x7, 0x3);   // bus mastering off again, decoding as it was
  CHECK(!board.ih_enabled());
  if (g_failed != before) printf("  (released check from line %d)\n", line);
}

void wait_until(const std::function<bool()>& done, AmdSiDevice& device) {
  for (int i = 0; i < 2000 && !done(); ++i) {
    if (!kThreaded && device.engines()) (void)device.engines()->process_interrupts();
    std::this_thread::sleep_for(std::chrono::microseconds(500));
  }
}

void test_bring_up(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  {
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    const bool started = device.start();
    CHECK(started);
    if (!started) printf("  %s: %s\n", card.name, device.status());
    CHECK_STATUS(device, "running");
    CHECK(device.probe() != nullptr);
    AmdSiEngines* engines = device.engines();
    CHECK(engines != nullptr);
    if (engines) {
      const EngineReport& r = engines->report();
      CHECK(engines->interrupts_threaded() == kThreaded);   // threaded: the waits block on the timelines the work thread signals
      CHECK(r.interrupt_test_run);
      CHECK(r.interrupt_test_passed);
      CHECK(r.cp_rings.ok);
      CHECK(r.dma.ok);
      const uint32_t cp_rings = board.gfx7 ? 1 : 3;
      for (uint32_t i = 0; i < cp_rings; ++i) CHECK(r.ib_test[i] == RingTestStatus::Passed);
      for (const RingTestStatus s : r.dma_ib_test) CHECK(s == RingTestStatus::Passed);
      if (board.gfx7) for (const RingTestStatus s : r.compute_ring_test) CHECK(s == RingTestStatus::Passed);
      if (!board.info.apu) CHECK(r.mc.status == McLoadStatus::AlreadyRunning);
      CHECK(r.gart_bytes == 64ull << 20);
      CHECK(engines->srbm_read_errors() >= 1);
      // The fences of every IB test arrived through the IH: one CP EOP interrupt and one DMA trap at least per ring.
      CHECK(board.eop_interrupts.load() >= static_cast<int>(cp_rings));
      CHECK(board.dma.traps[0] >= 1);
      CHECK(board.dma.traps[1] >= 1);
      CHECK(engines->interrupt_entries() >= cp_rings + 2 + 1);
      // 15.1 / 15.2: the radeon flags, gated in the RLC's step with no time-out; HDP light sleep on, its clock gating not disabled.
      CHECK_EQ(r.gating.clock, gating_features(card.chip, GatingDriver::Radeon).clock);
      CHECK_EQ(r.gating.power, gating_features(card.chip, GatingDriver::Radeon).power);
      CHECK(engines->gating().report().clock_gating_on);
      CHECK_EQ(engines->gating().report().gui_idle_timeouts, 0);
      CHECK_EQ(engines->gating().report().serdes_timeouts, 0);
      CHECK_EQ(board.gpu.bar.peek(0x2F50) & 1, 1);
      CHECK_EQ(board.gpu.bar.peek(0x2C00) & (1u << 23), 0);
      CHECK_EQ(board.gpu.bar.peek(0xC1E4) & 1, 1);   // CP light sleep
    }
    // The line: an MSI to APIC 0 with the vector the platform handed out, attached.
    CHECK(device.interrupt_attached());
    CHECK(board.pci.msi_enabled());
    CHECK_EQ(board.pci.msi_address(), 0xFEE00000ull);
    CHECK_EQ(board.pci.msi_data(), 0x40);
    CHECK_EQ(board.lines.attached(1000), 1);
    CHECK(board.messages.load() > 0);
    CHECK(board.bus_master());
    CHECK(board.ih_enabled());
    CHECK(board.vm_enabled());
    CHECK(!board.cp_halted());
    if (has_display(board.info)) {
      CHECK_EQ(board.display.stops, 1);
      CHECK_EQ(board.display.resumes, 1);
      CHECK_EQ(board.display.vga_off, 1);
      CHECK(board.display.masks >= 1);
    }
    CHECK(board.cp_faults.load() == 0);
    CHECK(board.mec_faults.load() == 0);
    CHECK_EQ(board.dma.faults, 0);
    CHECK_EQ(board.vram.violations, 0);
    CHECK(strstr(device.name(), board.gfx7 ? "(Sea Islands)" : "(Southern Islands)") != nullptr);
    device.stop();
    CHECK_STATUS(device, "stopped");
    CHECK(board.cp_halted());
    CHECK(!board.vm_enabled());
    CHECK_EQ(board.gpu.bar.peek(0xC300), 0);   // RLC_CNTL: stopped
    // Gating torn down after the RLC stop.
    CHECK_EQ(board.gpu.bar.peek(0x2F50) & 1, 0);
    CHECK_EQ(board.gpu.bar.peek(0x2C00) & (1u << 23), 1u << 23);
    CHECK_EQ(board.gpu.bar.peek(0xC1E4) & 1, 0);
    check_released(board, __LINE__);
  }
  check_released(board, __LINE__);
}

// No line (the platform refuses, or the card has no MSI): the same bring-up, every wait processing the IH itself.
void test_polling(bool refuse_line) {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  prepare(board);
  if (refuse_line) board.lines.refuse_attach = true;
  else board.pci.msi = false;
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  CHECK(!device.interrupt_attached());
  CHECK(!board.pci.msi_enabled());
  CHECK_EQ(board.messages.load(), 0);
  AmdSiEngines* engines = device.engines();
  CHECK(engines && engines->report().interrupt_test_passed);
  CHECK(engines && engines->report().ib_test[2] == RingTestStatus::Passed);
  device.stop();
  check_released(board, __LINE__);
}

// options.interrupts off: polled even where a line exists.
void test_interrupts_off() {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  prepare(board);
  AmdSiDevice device(board.context);
  DeviceOptions o = options_for(board);
  o.interrupts = false;
  device.set_options(o);
  CHECK(device.start());
  CHECK(!device.interrupt_attached());
  CHECK_EQ(board.lines.total_attached(), 0);
  device.stop();
  check_released(board, __LINE__);
}

// What does not start the engines: no firmware source, engines off, a display engine without its stop. Nothing is written.
void test_probe_only() {
  {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    AmdSiDevice device(board.context);   // no firmware source
    CHECK(device.start());
    CHECK_STATUS(device, "identified");
    CHECK(device.engines() == nullptr);
    CHECK(device.probe() != nullptr);
    CHECK_EQ(device.vram_bytes(), 64ull << 20);
    CHECK_EQ(board.gpu.bar.write_count(), 0);
    WatermarkClocks wm;
    wm.high.sclk_khz = 7;
    CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::ZeroClock);   // a probe knows no clocks; nothing is written
    CHECK_EQ(wm.high.sclk_khz, 7u);
    CHECK(device.suspend());
    CHECK(device.resume());
    CHECK_STATUS(device, "identified");
    device.stop();
    check_released(board, __LINE__);
  }
  {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    AmdSiDevice device(board.context);
    DeviceOptions o = options_for(board);
    o.engines = false;
    device.set_options(o);
    CHECK(device.start());
    CHECK_STATUS(device, "identified");
    CHECK_EQ(board.gpu.bar.write_count(), 0);
  }
  {
    FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
    prepare(board);
    AmdSiDevice device(board.context);
    DeviceOptions o = options_for(board);
    // No stop from the caller: the device's own AmdSiDisplay (DCE 8.2 over the DisplayCore map) takes the display half of 7.4 step 3.
    o.display = nullptr;
    device.set_options(o);
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(device.engines() != nullptr);
    CHECK(device.display_engine() != nullptr);
    CHECK(device.display_engine() && device.display_engine()->ready());
    CHECK(device.display_engine() && device.display_engine()->version() == amd_display::AmdDisplayVersion::Dce80);
    CHECK(device.display_engine() && !device.display_engine()->stopped());   // the MC programming resumed it
    // 12.2: the audio endpoints come with the display engine, every one written off at start; suspend and resume clear the holders.
    CHECK(device.audio() != nullptr);
    CHECK(device.audio() && device.audio()->endpoint_count() == 7);
    CHECK(!board.gpu.bar.writes_to(0x5E00).empty());
    CHECK(device.audio() && device.audio()->attach(0) == AudioStatus::Ok);
    CHECK(device.audio() && device.audio()->endpoint_of(0) == 0);
    CHECK(device.suspend());
    CHECK(device.audio() && device.audio()->endpoint_of(0) == AmdSiAudio::kNone);
    CHECK(device.resume());
    CHECK_STATUS(device, "running");
    CHECK(device.audio() && device.audio()->attach(2) == AudioStatus::Ok);
    device.stop();
    CHECK(device.display_engine() == nullptr);
    CHECK(device.audio() == nullptr);
    check_released(board, __LINE__);
  }
  {
    // A caller's stop: the device builds none.
    FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK(device.display_engine() == nullptr);
    CHECK(device.audio() == nullptr);
    device.stop();
  }
}

// Refusals before anything is written: missing firmware (the first offer, before the file system is mounted), a card that is not posted.
void test_refusals() {
  {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    board.files = amdsitest::FirmwareFiles();
    board.firmware_source = board.files.source();
    board.use_firmware(true);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "not found: amdgpu/hainan_pfp.bin");
    CHECK_EQ(board.gpu.bar.write_count(), 0);
    check_released(board, __LINE__);
    // The files appear (the file system was mounted): the next offer starts.
    FakeAmdSiBoard full(Chip::Hainan, 0x6660);
    board.files = full.files;
    board.firmware_source = board.files.source();
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    device.stop();
    check_released(board, __LINE__);
  }
  {
    // No source gives a video BIOS: refused (amdgpu: "Unable to locate a BIOS ROM"), posted or not.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.rom.clear();
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "no video BIOS image");
    CHECK(device.vbios() == nullptr);
    check_released(board, __LINE__);
  }
  {
    // The image has no FirmwareInfo: no reference clock, refused.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    amdsitest::VbiosSpec spec;
    spec.firmware_info = false;
    board.gpu.rom = amdsitest::build_vbios(spec);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "video BIOS has no usable FirmwareInfo");
    check_released(board, __LINE__);
  }
  {
    // A card that is not posted and whose ASIC_Init fails (the table is missing): refused with the run's error.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.bar.poke(0x5428, 0);
    amdsitest::VbiosSpec spec;
    spec.asic_init = false;
    board.gpu.rom = amdsitest::build_vbios(spec);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "ASIC_Init failed: table not present");
    check_released(board, __LINE__);
  }
  {
    // ASIC_Init runs but leaves CONFIG_MEMSIZE at 0: still not posted.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.bar.poke(0x5428, 0);
    amdsitest::VbiosSpec spec;   // memsize_mib 0: the table does not set it
    board.gpu.rom = amdsitest::build_vbios(spec);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "not posted after ASIC_Init");
    check_released(board, __LINE__);
  }
  {
    // The register window reads all ones: the card fell off the bus.
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    board.gpu.bar.set_dead(true);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "not answering");
    check_released(board, __LINE__);
  }
}

// Every allocation of the start failing in turn: the start fails, and everything is undone; then it starts.
// 7.1 steps 1-2 on a card the system firmware did not post: the video BIOS from the ROM port (discrete) or the carve-out (APU), ASIC_Init
// with the boot clocks of FirmwareInfo, the facts read again, then section 7.
void test_post_at_start(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  board.gpu.bar.poke(0x5428, 0);   // CONFIG_MEMSIZE 0 and no CRTC: ASIC_Init never ran (7.1 step 2)
  {
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    const bool started = device.start();
    CHECK(started);
    if (!started) printf("  %s: %s\n", card.name, device.status());
    CHECK_STATUS(device, "running");
    CHECK(device.facts().post == PostAction::Post);
    CHECK(device.facts().posted_by_driver);
    CHECK_EQ(board.gpu.bar.peek(0x5428), board.vram_bytes >> 20);
    CHECK_EQ(device.facts().vram_bytes, board.vram_bytes);
    CHECK_EQ(board.gpu.bar.peek(amdsitest::kVbiosSclkEcho * 4), 80000);    // PS[0]: the boot engine clock
    CHECK_EQ(board.gpu.bar.peek(amdsitest::kVbiosMclkEcho * 4), 120000);   // PS[1]: the boot memory clock
    AmdSiVbios* vbios = device.vbios();
    CHECK(vbios != nullptr);
    if (vbios) {
      CHECK(vbios->facts().source == (board.info.apu ? amd_atom::AtomSource::VramBar : amd_atom::AtomSource::RomPort));
      CHECK_EQ(vbios->facts().reference_10khz, 2700);
      CHECK_EQ(vbios->facts().reference_khz(), 27000);
      CHECK_EQ(vbios->facts().firmware_revision, 0x0F0012AB);
      CHECK(vbios->interpreter() != nullptr);
    }
    device.stop();
    CHECK(device.vbios() == nullptr);
  }
  check_released(board, __LINE__);
  // A posted card: the video BIOS is read all the same (the VRAM copy is tried first and refused: garbage there), no ASIC_Init.
  FakeAmdSiBoard posted(card.chip, card.device);
  prepare(posted);
  {
    AmdSiDevice device(posted.context);
    device.set_options(options_for(posted));
    CHECK(device.start());
    CHECK(device.facts().post == PostAction::None);
    CHECK(!device.facts().posted_by_driver);
    CHECK_EQ(posted.gpu.bar.peek(amdsitest::kVbiosSclkEcho * 4), 0);
    CHECK(device.vbios() != nullptr);
    if (device.vbios() && !posted.info.apu) CHECK(device.vbios()->fetch_result().rejected >= 1);
  }
  check_released(posted, __LINE__);
}

// 15.6 step 4: a discrete GFX7 card whose SMC a previous driver left running is reset before init (the configuration reset: PowerPlay is not
// active this early, so BACO is not "supported"), then posted.
void test_reset_before_init() {
  FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
  prepare(board);
  board.gpu.smc_poke(0x80000370, 0x20100);   // SMC_PC_C at the firmware entry, SMC clock on
  {
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    const bool started = device.start();
    CHECK(started);
    if (!started) printf("  reset before init: %s\n", device.status());
    CHECK(device.facts().post == PostAction::ResetAndPost);
    CHECK(device.facts().boot_reset == FullResetMethod::PciConfig);
    CHECK(device.facts().posted_by_driver);
    CHECK_EQ(board.pci.read32({}, 0x7C), 0x39D5E86B);   // the configuration reset was written
  }
  check_released(board, __LINE__);
}

void test_allocation_failures(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  bool started = false;
  uint32_t n = 0;
  for (; n < 400 && !started; ++n) {
    board.arena.fail_after(n);
    started = device.start();
    board.arena.clear_failures();
    if (!started) {
      // (The firmware source cannot tell a file it could not read into memory from a missing one: "not found"; nor can a video BIOS source
      // whose copy could not be allocated: "no video BIOS image".)
      const bool memory = strncmp(device.status(), "out of memory", 13) == 0 || strncmp(device.status(), "not found: ", 11) == 0 ||
                          strcmp(device.status(), "no video BIOS image") == 0 || strcmp(device.status(), "CP ring test failed") == 0 ||
                          strcmp(device.status(), "DMA ring test failed") == 0 || strcmp(device.status(), "CP IB test failed") == 0 ||
                          strcmp(device.status(), "DMA IB test failed") == 0 || strcmp(device.status(), "compute queue test failed") == 0 ||
                          strcmp(device.status(), "RLC start failed") == 0;
      if (!memory) printf("  %s allocation %u: status \"%s\"\n", card.name, n, device.status());
      CHECK(memory);
      check_released(board, __LINE__);
      if (g_failed > 20) return;
    }
  }
  CHECK(started);
  CHECK(n > 10);
  if (started) {
    AmdSiEngines* engines = device.engines();
    CHECK(engines && engines->report().interrupt_test_passed);
  }
  device.stop();
  check_released(board, __LINE__);
}

// One hardware step failing at a time.
void test_step_failures(const Card& card) {
  struct Case {
    const char* status;
    void (*arm)(FakeAmdSiBoard&);
    bool gfx7_only;
  };
  const Case cases[] = {
      {"memory controller busy", [](FakeAmdSiBoard& b) { b.gpu.bar.poke(0xE50, 0x1F00); }, false},
      {"CP ring test failed", [](FakeAmdSiBoard& b) { b.cp_stalled = true; }, false},
      {"CP ring test failed", [](FakeAmdSiBoard& b) { b.cp_drop_scratch = true; }, false},
      {"CP IB test failed", [](FakeAmdSiBoard& b) { b.cp_drop_fence = true; }, false},
      {"DMA ring test failed", [](FakeAmdSiBoard& b) { b.dma.stalled = true; }, false},
      {"compute queue test failed", [](FakeAmdSiBoard& b) { b.mec_stalled = true; }, true},
      // The IH delivers nothing: the fences of the IB tests never arrive (a test passes only through its interrupt).
      {"CP IB test failed", [](FakeAmdSiBoard& b) { b.drop_interrupts = true; }, false},
      {"memory controller not answering", [](FakeAmdSiBoard& b) { b.gpu.bar.define(0x28C8).script({1, 0xFFFFFFFF}); }, false},
  };
  for (const Case& c : cases) {
    if (c.gfx7_only && chip_info(card.chip).generation != Generation::Gfx7) continue;
    if (strcmp(c.status, "memory controller not answering") == 0 && chip_info(card.chip).apu) continue;
    FakeAmdSiBoard board(card.chip, card.device);
    prepare(board);
    c.arm(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    if (strcmp(device.status(), c.status) != 0) printf("FAILED %s: status \"%s\", expected \"%s\"\n", card.name, device.status(), c.status), ++g_failed;
    CHECK(board.cp_halted());
    check_released(board, __LINE__);
  }
  // A display engine that will not stop: nothing of the MC is touched and the start fails.
  if (has_display(chip_info(card.chip))) {
    FakeAmdSiBoard board(card.chip, card.device);
    prepare(board);
    board.display.refuse = true;
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(!device.start());
    CHECK_STATUS(device, "display could not be stopped");
    check_released(board, __LINE__);
  }
}

// 15.7: suspend stops every engine and gives the memory back; resume runs the bring-up again (the IB tests pass again).
void test_suspend_resume(const Card& card) {
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  const int eops = board.eop_interrupts.load();
  CHECK(device.suspend());
  CHECK_STATUS(device, "suspended");
  CHECK(device.engines() == nullptr);
  CHECK(!board.ih_enabled());
  CHECK(board.cp_halted());
  CHECK(!board.vm_enabled());
  CHECK(!board.bus_master());
  CHECK_EQ(board.arena.live_device_allocations(), 0);
  CHECK_EQ(board.lines.attached(1000), 1);   // the line stays (the message goes nowhere while the IH is off)
  CHECK(device.resume());
  CHECK_STATUS(device, "running");
  CHECK(device.engines() != nullptr);
  CHECK(board.eop_interrupts.load() > eops);
  CHECK(device.engines() && device.engines()->report().interrupt_test_passed);
  CHECK(!device.facts().posted_by_driver);
  // The card lost its post while suspended: ASIC_Init runs again (15.7) and sets CONFIG_MEMSIZE, then section 7.
  CHECK(device.suspend());
  board.gpu.bar.poke(0x5428, 0);
  CHECK(device.resume());
  CHECK_STATUS(device, "running");
  CHECK(device.facts().posted_by_driver);
  CHECK_EQ(board.gpu.bar.peek(0x5428), board.vram_bytes >> 20);
  // An ASIC_Init that does not post: the resume is refused, and a working one later recovers.
  CHECK(device.suspend());
  board.gpu.bar.poke(0x5428, 0);
  // The image the device fetched at start still runs; CONFIG_MEMSIZE ignoring the write stands for a post that did not take.
  board.gpu.bar.define(0x5428).read_only();
  CHECK(!device.resume());
  CHECK_STATUS(device, "not posted after resume (ASIC_Init failed)");
  board.gpu.bar.define(0x5428).read_only(0);
  CHECK(device.resume());
  CHECK_STATUS(device, "running");
  device.stop();
  check_released(board, __LINE__);
}

// 9.5 / 14.3: a VM fault entry is decoded, counted and acknowledged by the deferred work.
void test_vm_fault() {
  FakeAmdSiBoard board(Chip::Hainan, 0x6660);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  AmdSiEngines* engines = device.engines();
  if (!engines) return;
  board.gpu.bar.poke(0x14DC, (3u << 12) | (1u << 24) | 4);   // VM_CONTEXT1_PROTECTION_FAULT_STATUS: client, VMID 3 (on GFX6 bits 28:25)
  board.gpu.bar.poke(0x14FC, 0x12345);                       // the page
  const uint64_t acks = board.gpu.bar.writes_to(0x1434).size();
  CHECK(board.post(146, 0x12345, 0));
  wait_until([&] { return engines->vm_faults() == 1; }, device);
  CHECK_EQ(engines->vm_faults(), 1);
  CHECK(board.gpu.bar.writes_to(0x1434).size() > acks);   // VM_CONTEXT1_CNTL2 bit 0: the fault cleared
  device.stop();
  check_released(board, __LINE__);
}

// 14.2: the privileged-access (184 / 185), SDMA illegal-instruction (241 / 247, GFX7 only) and thermal (230 / 231) sources are counted
// with the offending engine kept; on GFX6 241 is no source and is not counted.
void test_error_sources() {
  {
    FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    AmdSiEngines* engines = device.engines();
    if (!engines) return;
    CHECK_EQ(engines->privileged_faults(), 0);
    // 7.1 step 5 ran on this discrete card (the board has no upstream bridge: the GPU counts as on the root bus).
    CHECK(engines->report().pcie_speed.status != PcieSpeedStatus::SkippedOption);
    CHECK(engines->report().pcie_speed.status != PcieSpeedStatus::SkippedApu);
    CHECK(board.post(184, 0, 0x20));   // engine 1
    wait_until([&] { return engines->privileged_faults() == 1; }, device);
    CHECK_EQ(engines->privileged_faults(), 1);
    CHECK(engines->last_error_event().source == IhSource::PrivilegedRegister);
    CHECK_EQ(engines->last_error_event().engine, 1);
    CHECK(board.post(185, 0, 0x40));   // engine 2
    wait_until([&] { return engines->privileged_faults() == 2; }, device);
    CHECK(engines->last_error_event().source == IhSource::PrivilegedInstruction);
    CHECK_EQ(engines->last_error_event().engine, 2);
    CHECK(board.post(247, 0, 0x5));    // SDMA engine 1, queue 1
    wait_until([&] { return engines->sdma_illegal_faults() == 1; }, device);
    CHECK_EQ(engines->sdma_illegal_faults(), 1);
    CHECK(engines->last_error_event().source == IhSource::SdmaIllegal);
    CHECK_EQ(engines->last_error_event().engine, 1);
    CHECK_EQ(engines->last_error_event().queue, 1);
    CHECK(board.post(230, 0, 0));
    CHECK(board.post(231, 0, 0));
    wait_until([&] { return engines->thermal_events() == 2; }, device);
    CHECK_EQ(engines->thermal_events(), 2);
    CHECK(engines->last_error_event().source == IhSource::ThermalHighToLow);
    CHECK_EQ(engines->privileged_faults(), 2);
    CHECK_EQ(engines->sdma_illegal_faults(), 1);
    device.stop();
    check_released(board, __LINE__);
  }
  {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    AmdSiEngines* engines = device.engines();
    if (!engines) return;
    const uint64_t entries = engines->interrupt_entries();
    CHECK(board.post(241, 0, 0));      // not a GFX6 source
    CHECK(board.post(184, 0, 0x60));   // GFX6 (amdgpu): no engine field
    wait_until([&] { return engines->privileged_faults() == 1; }, device);
    CHECK_EQ(engines->privileged_faults(), 1);
    CHECK_EQ(engines->last_error_event().engine, 0);
    CHECK(engines->interrupt_entries() >= entries + 2);
    CHECK_EQ(engines->sdma_illegal_faults(), 0);
    device.stop();
    check_released(board, __LINE__);
  }
}

// 15.6 recovery: nothing to do on a healthy board; a CP hang that the soft reset clears; one that only the configuration reset clears; one
// that nothing clears (the device stops); nothing while suspended. The engines run again after each successful recovery, their IB tests
// passed through the fences.
void test_recover() {
  constexpr uint32_t kCpBusy = 1u << 29;   // GRBM_STATUS.CP_BUSY (5.2)
  enum class Clears { SoftReset, ConfigReset, Never };
  for (const Clears clears : {Clears::SoftReset, Clears::ConfigReset, Clears::Never}) {
    FakeAmdSiBoard board(Chip::Hainan, 0x6660);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    if (!device.engines()) return;
    CHECK(device.recover().status == RecoveryStatus::NotHung);
    CHECK_EQ(device.recoveries(), 0);
    board.pci.write32({}, kPciConfigResetOffset, 0);
    std::atomic<bool> stuck{true};
    board.gpu.bar.define(0x8010).on_read([&](uint64_t value) -> uint64_t {
      if (clears == Clears::ConfigReset && board.pci.read32({}, kPciConfigResetOffset) == kPciConfigResetMagic) stuck = false;
      return stuck ? (value | kCpBusy) : (value & ~uint64_t{kCpBusy});
    });
    board.gpu.bar.define(0x8020).on_write([&](uint64_t value) {
      if (clears == Clears::SoftReset && value != 0) stuck = false;
    });
    const uint64_t soft_writes = board.gpu.bar.writes_to(0x8020).size();
    const RecoveryResult r = device.recover();
    CHECK((r.hangs & kHangCp) != 0);
    CHECK(r.soft.reset_done);
    CHECK(board.gpu.bar.writes_to(0x8020).size() >= soft_writes + 2);   // GRBM_SOFT_RESET set, then cleared (15.6 step 4)
    CHECK_EQ(device.recoveries(), 1);
    switch (clears) {
      case Clears::SoftReset:
        CHECK(r.status == RecoveryStatus::SoftReset);
        CHECK(!r.full_reset);
        CHECK_EQ(board.pci.read32({}, kPciConfigResetOffset), 0);
        break;
      case Clears::ConfigReset:
        CHECK(r.status == RecoveryStatus::FullReset);
        CHECK(r.full_reset);
        CHECK(r.full == FullResetMethod::PciConfig);
        CHECK_EQ(board.pci.read32({}, kPciConfigResetOffset), kPciConfigResetMagic);
        break;
      case Clears::Never:
        CHECK(r.status == RecoveryStatus::Failed);
        CHECK(r.full_reset);
        CHECK(device.engines() == nullptr);
        CHECK(device.recover().status == RecoveryStatus::NotRunning);
        break;
    }
    if (clears != Clears::Never) {
      CHECK_EQ(r.hangs_after, 0);
      CHECK(device.engines() != nullptr);
      CHECK_STATUS(device, "running");
      CHECK(device.info() != nullptr);
      CHECK(device.suspend());
      CHECK(device.recover().status == RecoveryStatus::NotRunning);
      CHECK(device.resume());
      CHECK_STATUS(device, "running");
    }
    device.stop();
    CHECK_EQ(device.recoveries(), 0);
    check_released(board, __LINE__);
  }
  // An APU (15.6 step 1: no full reset there): a hang the soft reset leaves is initialised again once more, then the device stops. A
  // GFX7 SDMA engine that is not idle is a hang of its own.
  {
    FakeAmdSiBoard board(Chip::Kaveri, 0x1304);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    if (!device.engines()) return;
    CHECK(device.recover().status == RecoveryStatus::NotHung);
    board.gpu.bar.define(0xD834).on_read([](uint64_t value) -> uint64_t { return value & ~uint64_t{1}; });
    const RecoveryResult r = device.recover();
    CHECK((r.hangs & kHangDma1) != 0);
    CHECK(r.full_reset);
    CHECK(r.full == FullResetMethod::None);
    CHECK(r.status == RecoveryStatus::Failed);
    CHECK(device.engines() == nullptr);
    CHECK_EQ(board.pci.read32({}, kPciConfigResetOffset), 0);
    device.stop();
    check_released(board, __LINE__);
  }
}

// Entries posted by several threads at once (devices answering from several engines) all reach the handler exactly once.
void test_many_entries() {
  FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
  prepare(board);
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  AmdSiEngines* engines = device.engines();
  if (!engines) return;
  const uint64_t before = engines->srbm_read_errors();
  constexpr int kThreads = 4, kEach = 150;   // 600 entries: within the 16 KiB ring (1024 entries) even if nobody reads meanwhile
  std::atomic<int> posted{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < kEach; ++i) posted += board.post(96, 0, 0) ? 1 : 0;
    });
  }
  for (std::thread& t : threads) t.join();
  CHECK_EQ(posted.load(), kThreads * kEach);
  wait_until([&] { return engines->srbm_read_errors() == before + kThreads * kEach; }, device);
  CHECK_EQ(engines->srbm_read_errors(), before + kThreads * kEach);
  device.stop();
  check_released(board, __LINE__);
}

// 15.4 on an APU: DPM through the SMU from the video BIOS tables (Dpm.md 6), stopped with the device; without the tables the device runs at
// the firmware's clocks and says why; a discrete card never starts it.
size_t count_message(FakeAmdSiBoard& board, uint32_t message) {
  size_t n = 0;
  for (uint32_t m : board.gpu.messages) n += (m & 0xFFFF) == message;
  return n;
}

// Section 17 (H4b1): the INFO device the bring-up hands over, its facts from the running engines, the VBIOS image and the state across
// suspend and resume; for a probe there is none.
void test_info(const Card& card) {
  namespace core = hardware::amd_core;
  FakeAmdSiBoard board(card.chip, card.device);
  prepare(board);
  AmdSiDevice device(board.context);
  DeviceOptions o = options_for(board);
  o.dpm = false;
  device.set_options(o);
  CHECK(device.info() == nullptr);
  CHECK(device.start());
  CHECK_STATUS(device, "running");
  AmdSiInfo* info = device.info();
  CHECK(info != nullptr);
  if (!info || !device.engines()) {
    device.stop();
    return;
  }
  AmdSiEngines& engines = *device.engines();
  const InfoFacts f = info->facts();
  CHECK(f.identity.chip == card.chip);
  CHECK_EQ(f.identity.device, card.device);
  CHECK_EQ(f.internal_revision, device.facts().internal_revision);
  CHECK_EQ(f.external_revision, device.facts().external_revision);
  CHECK_EQ(f.vram_bytes, board.vram_bytes);
  CHECK(f.engines_running);
  CHECK(f.gfx_ring_ready);
  CHECK_EQ(f.compute_rings_ready, 2);
  CHECK_EQ(f.dma_rings_ready, kDmaEngineCount);
  CHECK_EQ(f.mc_arb_ramcfg, engines.report().mc_arb_ramcfg);
  CHECK_EQ(f.mc_shared_chmap, engines.report().mc_shared_chmap);
  CHECK_EQ(f.gfx.gb_addr_config, engines.gfx_config().gb_addr_config);
  CHECK_EQ(f.gfx.rbs.enabled_mask, engines.gfx_config().rbs.enabled_mask);
  CHECK_EQ(f.gfx.active_cu_count, engines.gfx_config().active_cu_count);
  CHECK_EQ(f.vm.pages, (uint64_t{kDefaultVmSizeGib} << 30) >> 12);
  // The GART range of the options; the rings, write-back page, IH and RLC buffers live in it.
  CHECK_EQ(f.gtt_bytes, 64ull << 20);
  CHECK(f.gtt_pinned > 0 && f.gtt_pinned < f.gtt_bytes);
  CHECK_EQ(f.gtt_pinned, f.gtt_bytes - engines.gart().free_bytes());
  // Video memory: the window, of which the firmware reservation (4 MiB) and the GART table at least are held.
  CHECK_EQ(f.visible_vram_bytes, engines.vram().visible_bytes());
  CHECK(f.vram_pinned >= (4ull << 20) && f.vram_pinned <= f.visible_vram_bytes);
  CHECK_EQ(f.visible_pinned, f.vram_pinned);
  CHECK_EQ(f.vram_lost, 0);
  // The 15.5 inputs and the default clocks are the video BIOS's.
  CHECK(device.vbios() != nullptr);
  if (device.vbios()) {
    const VbiosFacts& v = device.vbios()->facts();
    CHECK_EQ(f.reference_khz, v.reference_khz());
    CHECK_EQ(f.default_sclk_10khz, v.default_sclk_10khz);
    CHECK_EQ(f.default_mclk_10khz, v.default_mclk_10khz);
    CHECK_EQ(info->vbios().size(), device.vbios()->image().size());
    CHECK(info->vbios().size() > 0 && info->vbios().data() == device.vbios()->image().data());
  }
  CHECK(info->accel_working());
  CHECK_EQ(info->user_rings(0), 1);   // AMDGPU_HW_IP_GFX
  // No DPM: no sensors (SENSOR answers ENOENT through the query, the sensor read refuses).
  CHECK(!info->dpm_enabled());
  uint32_t value = 0;
  CHECK(info->read_sensor(core::InfoSensor::kGfxSclk, &value) == core::info_err::kEinval);
  const core::AmdInfoMemory m = info->memory();
  CHECK_EQ(m.gtt_size, f.gtt_bytes);
  CHECK_EQ(m.gart_pinned, f.gtt_pinned);
  // Suspended: no acceleration, no rings; resumed: the facts again with one loss of video memory counted.
  CHECK(device.suspend());
  CHECK(device.info() == info);
  CHECK(!info->accel_working());
  CHECK_EQ(info->user_rings(0), 0);
  CHECK_EQ(info->facts().vram_bytes, board.vram_bytes);
  CHECK(device.resume());
  CHECK(info->accel_working());
  CHECK_EQ(info->facts().vram_lost, 1);
  CHECK_EQ(info->counters().vram_lost, 1);
  CHECK(device.suspend());
  CHECK(device.resume());
  CHECK_EQ(info->facts().vram_lost, 2);
  device.stop();
  CHECK(device.info() == nullptr);
  check_released(board, __LINE__);
  {
    // A probe (no firmware source): no INFO device.
    FakeAmdSiBoard probe(card.chip, card.device);
    probe.use_firmware(false);
    AmdSiDevice p(probe.context);
    p.set_options(options_for(probe));
    CHECK(p.start());
    CHECK_STATUS(p, "identified");
    CHECK(p.info() == nullptr);
    p.stop();
  }
}

// 15.4 / Dpm.md 5.9 (J5e2) through the device with a full PowerPlay table: a Bonaire whose video BIOS has the PowerPlay, PLL, memory-clock
// and memory-settings tables and whose SMC image covers the tables' addresses. The SMC starts, DPM runs in the performance state, the INFO
// device reads its sensors, the watermark clocks are the state's levels, and suspend, resume and stop take DPM down and up again.
void test_ci_dpm() {
  namespace msg = smc::msg;
  namespace core = hardware::amd_core;
  namespace g7 = hardware::amd_si::reg::gfx7;
  constexpr uint32_t kSoft = 0x20800, kDpm = 0x21000, kArb = 0x22000, kFuses = 0x22400, kMcTable = 0x23000;
  FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
  // The SMC image: the board's container with a payload reaching past the tables (8.4: SMC RAM writes stay below the image's end).
  // Its SMU7_Firmware_Header (at the load address, big-endian words as the SMC sees them) names the tables.
  amdsitest::FirmwareBytes smc_file = amdsitest::firmware_container({0x20000}, 0x1FDEC / 4, 1, 0x600);
  const auto header = [&smc_file](uint32_t offset, uint32_t value) {
    for (uint32_t i = 0; i < 4; ++i) smc_file[0x100 + offset + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
  };
  header(0x30, kSoft);
  header(0x34, kDpm);
  header(0x44, kMcTable);
  header(0x48, kArb);
  header(0x4C, kFuses);
  bool replaced = false;
  for (size_t i = 0; i < board.files.names.size(); ++i) {
    if (board.files.names[i] == "amdgpu/bonaire_smc.bin") {
      board.files.data[i] = smc_file;
      replaced = true;
    }
  }
  CHECK(replaced);
  board.firmware_source = board.files.source();
  prepare(board);
  amdsitest::VbiosSpec spec;
  spec.memsize_mib = static_cast<uint32_t>(board.vram_bytes >> 20);
  spec.ci_dpm = true;
  board.gpu.rom = amdsitest::build_vbios(spec);
  for (size_t i = 0; i < board.gpu.rom.size(); ++i) board.vram.write(i, 1, board.gpu.rom[i]);
  // The SMC: the boot sequence done; releasing the reset starts the firmware (SMC_PC_C in it, interrupts enabled); asserting it stops it.
  board.gpu.smc_poke(0xC0000004, 1u << 7);
  board.gpu.on_smc_write(g7::kSmcSysconResetCntl, [&board](uint32_t v) {
    if ((v & 1) == 0) {
      board.gpu.smc_poke(g7::kSmcPcC, 0x20100);
      board.gpu.smc_poke(g7::kFirmwareFlags, 1);
    } else {
      board.gpu.smc_poke(g7::kSmcPcC, 0);
    }
  });
  AmdSiDevice device(board.context);
  device.set_options(options_for(board));
  CHECK(device.start());
  CHECK_STATUS(device, "running");
  CHECK(strcmp(device.dpm_status(), "running") == 0);
  if (strcmp(device.dpm_status(), "running") != 0) printf("  dpm: %s\n", device.dpm_status());
  AmdSiCiPower* power = device.ci_power();
  CHECK(power != nullptr);
  CHECK_EQ(count_message(board, msg::kDPM_Enable), 1u);
  if (power) {
    CiPowerState state;
    CHECK(power->snapshot(&state));
    CHECK(state.level_count >= 1);
    // 12.1: the watermarks from the running state's first and last level.
    WatermarkClocks wm;
    CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::Ok);
    if (state.level_count >= 1) {
      CHECK_EQ(wm.low.sclk_khz, state.levels[0].sclk_10khz * 10u);
      CHECK_EQ(wm.high.sclk_khz, state.levels[state.level_count - 1].sclk_10khz * 10u);
      CHECK_EQ(wm.low.mclk_khz, state.levels[0].mclk_10khz * 10u);
      CHECK_EQ(wm.high.mclk_khz, state.levels[state.level_count - 1].mclk_10khz * 10u);
    }
    // The INFO device's SENSOR: the levels TARGET_AND_CURRENT_PROFILE_INDEX names in the DPM table the SMC runs (FakeAmdSiCiTables'
    // levels: engine clocks 30000 / 60000 / 100000, memory clocks 15000 / 125000, the top ones replaced by the running state's top clocks
    // when they are not levels: the overdrive rule of Dpm.md 5.9).
    namespace dt = smc::ci::SMU7_Discrete_DpmTable;
    namespace gl = smc::ci::SMU7_Discrete_GraphicsLevel;
    namespace ml = smc::ci::SMU7_Discrete_MemoryLevel;
    const uint32_t counts = board.gpu.smc_peek(kDpm + dt::kGraphicsDpmLevelCount);
    const uint32_t graphics = counts >> 24, memory = (counts >> 16) & 0xFF;
    CHECK_EQ(graphics, 3);
    CHECK_EQ(memory, 2);
    const auto table_sclk = [&board](uint32_t i) { return board.gpu.smc_peek(kDpm + dt::kGraphicsLevel + i * gl::kSize + gl::kSclkFrequency); };
    const auto table_mclk = [&board](uint32_t i) { return board.gpu.smc_peek(kDpm + dt::kMemoryLevel + i * ml::kSize + ml::kMclkFrequency); };
    CHECK_EQ(table_sclk(0), 30000);
    CHECK_EQ(table_sclk(1), 60000);
    CHECK_EQ(table_mclk(0), 15000);
    if (state.level_count >= 1) {
      CHECK_EQ(table_sclk(2), state.levels[state.level_count - 1].sclk_10khz);
      CHECK_EQ(table_mclk(1), state.levels[state.level_count - 1].mclk_10khz);
    }
    AmdSiInfo* info = device.info();
    CHECK(info != nullptr);
    if (info) {
      CHECK(info->dpm_enabled());
      uint32_t v = 0;
      for (uint32_t i = 0; i < graphics; ++i) {
        const uint32_t m = i < memory ? i : memory - 1;
        board.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, i << 16 | m << 8);
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxSclk, &v), 0);
        CHECK_EQ(v, table_sclk(i));
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxMclk, &v), 0);
        CHECK_EQ(v, table_mclk(m));
      }
      board.gpu.smc_poke(g7::kTargetAndCurrentProfileIndex, 0);
      CHECK_EQ(info->read_sensor(core::InfoSensor::kGpuTemp, &v), 0);
    }
  }
  CHECK(device.suspend());
  CHECK(device.ci_power() == nullptr);
  CHECK_EQ(count_message(board, msg::kDPM_Disable), 1u);
  CHECK(device.info() && !device.info()->dpm_enabled());
  CHECK(device.resume());
  CHECK(strcmp(device.dpm_status(), "running") == 0);
  CHECK(device.ci_power() != nullptr);
  CHECK_EQ(count_message(board, msg::kDPM_Enable), 2u);
  CHECK(device.info() && device.info()->dpm_enabled());
  device.stop();
  CHECK_EQ(count_message(board, msg::kDPM_Disable), 2u);
  CHECK(device.ci_power() == nullptr);
  check_released(board, __LINE__);
}

// 15.4 / Dpm.md 4.8 (J5d2b) through the device with a full PowerPlay table: a Tahiti whose video BIOS has the GFX6 PowerPlay states and the
// PLL, memory-clock and memory-settings tables, and whose SMC image (load address 0x10000) has the SISLANDS firmware header. DPM runs in
// the performance state, the INFO device reads the level CURRENT_STATE_INDEX names, and suspend, resume and stop take DPM down and up again.
void test_si_dpm() {
  namespace msg = smc::msg;
  namespace core = hardware::amd_core;
  namespace g6 = hardware::amd_si::reg::gfx6;
  FakeAmdSiBoard board(Chip::Tahiti, 0x6798);
  amdsitest::FirmwareBytes smc_file = amdsitest::firmware_container({0x10000}, 0xF458 / 4, 1, 0x600);
  const auto header = [&smc_file](uint32_t offset, uint32_t value) {
    for (uint32_t i = 0; i < 4; ++i) smc_file[0x100 + offset + i] = static_cast<uint8_t>(value >> (24 - 8 * i));
  };
  // SISLANDS_SMC_FIRMWARE_HEADER: soft registers, state table, CAC, MC registers, arbiter, SPLL, DTE and PAPM tables.
  header(0x0C, 0x1E000);
  header(0x10, 0x18000);
  header(0x18, 0x19000);
  header(0x24, 0x1D000);
  header(0x30, 0x1B000);
  header(0x38, 0x1C000);
  header(0x40, 0x1A000);
  header(0x48, 0x1A800);
  bool replaced = false;
  for (size_t i = 0; i < board.files.names.size(); ++i) {
    if (board.files.names[i] == "amdgpu/tahiti_smc.bin") {
      board.files.data[i] = smc_file;
      replaced = true;
    }
  }
  CHECK(replaced);
  board.firmware_source = board.files.source();
  prepare(board);
  amdsitest::VbiosSpec spec;
  spec.memsize_mib = static_cast<uint32_t>(board.vram_bytes >> 20);
  spec.si_dpm = true;
  board.gpu.rom = amdsitest::build_vbios(spec);
  // The SMC held in reset with its clock off, as the firmware leaves it.
  board.gpu.smc_poke(0x80000000, 1);
  board.gpu.smc_poke(0x80000004, 1);
  AmdSiDevice device(board.context);
  DeviceOptions o = options_for(board);
  o.video = false;
  device.set_options(o);
  CHECK(device.start());
  CHECK_STATUS(device, "running");
  CHECK(strcmp(device.dpm_status(), "running") == 0);
  if (strcmp(device.dpm_status(), "running") != 0) printf("  dpm: %s\n", device.dpm_status());
  AmdSiSiPower* power = device.si_power();
  CHECK(power != nullptr);
  CHECK(count_message(board, msg::kNoDisplay) >= 1u);
  if (power) {
    SiPowerState state;
    CHECK(power->snapshot(&state));
    CHECK(state.level_count >= 1);
    WatermarkClocks wm;
    CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::Ok);
    if (state.level_count >= 1) {
      CHECK_EQ(wm.low.sclk_khz, state.levels[0].sclk_10khz * 10u);
      CHECK_EQ(wm.high.sclk_khz, state.levels[state.level_count - 1].sclk_10khz * 10u);
    }
    // SENSOR: TARGET_AND_CURRENT_PROFILE_INDEX (0x798) CURRENT_STATE_INDEX (bits 7:4) into the running state's levels; 0 past them.
    AmdSiInfo* info = device.info();
    CHECK(info != nullptr);
    if (info) {
      CHECK(info->dpm_enabled());
      uint32_t v = 0;
      for (uint32_t i = 0; i < state.level_count; ++i) {
        board.gpu.bar.poke(g6::kTargetAndCurrentProfileIndex, i << 4);
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxSclk, &v), 0);
        CHECK_EQ(v, state.levels[i].sclk_10khz);
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxMclk, &v), 0);
        CHECK_EQ(v, state.levels[i].mclk_10khz);
      }
      board.gpu.bar.poke(g6::kTargetAndCurrentProfileIndex, 15u << 4);
      CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxSclk, &v), 0);
      CHECK_EQ(v, 0);
      board.gpu.bar.poke(g6::kTargetAndCurrentProfileIndex, 0);
    }
  }
  CHECK(device.suspend());
  CHECK(device.si_power() == nullptr);
  CHECK(device.info() && !device.info()->dpm_enabled());
  CHECK(device.resume());
  CHECK(strcmp(device.dpm_status(), "running") == 0);
  CHECK(device.si_power() != nullptr);
  CHECK(device.info() && device.info()->dpm_enabled());
  device.stop();
  CHECK(device.si_power() == nullptr);
  check_released(board, __LINE__);
}

void test_kv_dpm() {
  namespace msg = smc::msg;
  {
    FakeAmdSiBoard board(Chip::Kaveri, 0x1304);
    prepare(board);
    amdsitest::VbiosSpec spec;
    spec.memsize_mib = static_cast<uint32_t>(board.vram_bytes >> 20);
    spec.kv_dpm = true;
    board.gpu.rom = amdsitest::build_vbios(spec);
    for (size_t i = 0; i < board.gpu.rom.size(); ++i) board.vram.write(i, 1, board.gpu.rom[i]);
    board.gpu.smc_poke(0x20034, 0x30000);   // the firmware header: DpmTable and SoftRegisters
    board.gpu.smc_poke(0x20030, 0x31000);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(strcmp(device.dpm_status(), "running") == 0);
    if (strcmp(device.dpm_status(), "running") != 0) printf("  dpm: %s\n", device.dpm_status());
    AmdSiKvDpm* dpm = device.kv_dpm();
    CHECK(dpm != nullptr);
    if (dpm) {
      CHECK_EQ(dpm->dpm_table_start(), 0x30000u);
      CHECK(dpm->graphics_level_count() >= 1);
      // 12.1: the watermark clocks from the adjusted state's first and last level, the boot UMA clock (53300) for both, in kHz.
      const KvAdjustedState& st = dpm->current_state();
      WatermarkClocks wm;
      CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::Ok);
      CHECK(st.level_count >= 1);
      if (st.level_count >= 1) {
        CHECK_EQ(wm.low.sclk_khz, st.levels[0].sclk_10khz * 10u);
        CHECK_EQ(wm.high.sclk_khz, st.levels[st.level_count - 1].sclk_10khz * 10u);
      }
      CHECK_EQ(wm.low.mclk_khz, 533000u);
      CHECK_EQ(wm.high.mclk_khz, 533000u);
      // Section 17 SENSOR through the INFO device: the graphics level CURR_SCLK_INDEX (SMC 0xC0200014 bits 20:16) names, the boot UMA
      // clock, the APU temperature (15.5: value / 8 - 49 degrees).
      namespace core = hardware::amd_core;
      AmdSiInfo* info = device.info();
      CHECK(info != nullptr);
      if (info) {
        CHECK(info->dpm_enabled());
        uint32_t v = 0;
        const uint32_t last = dpm->graphics_level_count() - 1;
        board.gpu.smc_poke(0xC0200014, last << 16 | 0x0000FF0F);   // the other fields set
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxSclk, &v), 0);
        CHECK_EQ(v, dpm->graphics_level(last).sclk_10khz);
        board.gpu.smc_poke(0xC0200014, 0);
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxSclk, &v), 0);
        CHECK_EQ(v, dpm->graphics_level(0).sclk_10khz);
        board.gpu.smc_poke(0xC0200014, 31u << 16);   // past the levels: 0
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxSclk, &v), 0);
        CHECK_EQ(v, 0);
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGfxMclk, &v), 0);
        CHECK_EQ(v, 53300);
        board.gpu.smc_poke(0xC0300E0C, (49 + 57) * 8);
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGpuTemp, &v), 0);
        CHECK_EQ(v, 57000);
        board.gpu.smc_poke(0xC0300E0C, 8 * 40);   // -9 degrees: reported as 0
        CHECK_EQ(info->read_sensor(core::InfoSensor::kGpuTemp, &v), 0);
        CHECK_EQ(v, 0);
        CHECK(info->read_sensor(core::InfoSensor::kVddgfx, &v) == core::info_err::kEinval);
      }
    }
    CHECK_EQ(count_message(board, msg::kDPM_Enable), 1u);
    CHECK_EQ(count_message(board, msg::kDPM_Disable), 0u);
    // Suspend stops DPM; resume starts it again.
    CHECK(device.suspend());
    CHECK(device.kv_dpm() == nullptr);
    CHECK_EQ(count_message(board, msg::kDPM_Disable), 1u);
    CHECK(device.info() && !device.info()->dpm_enabled());
    {
      // While suspended (DPM stopped): the video BIOS's default clocks (80000 / 120000 in 10 kHz) for both watermarks.
      WatermarkClocks wm;
      CHECK(device.watermark_clocks(&wm) == BandwidthClockStatus::Ok);
      CHECK_EQ(wm.high.sclk_khz, 800000u);
      CHECK_EQ(wm.low.sclk_khz, 800000u);
      CHECK_EQ(wm.high.mclk_khz, 1200000u);
      CHECK_EQ(wm.low.mclk_khz, 1200000u);
    }
    CHECK(device.resume());
    CHECK(strcmp(device.dpm_status(), "running") == 0);
    CHECK_EQ(count_message(board, msg::kDPM_Enable), 2u);
    CHECK(device.info() && device.info()->dpm_enabled());
    device.stop();
    CHECK_EQ(count_message(board, msg::kDPM_Disable), 2u);
    CHECK(device.kv_dpm() == nullptr);
    check_released(board, __LINE__);
  }
  {
    // The SMU refuses DPM_Enable: DPM is disabled again, the device runs at the firmware's clocks.
    FakeAmdSiBoard board(Chip::Kaveri, 0x1304);
    prepare(board);
    amdsitest::VbiosSpec spec;
    spec.memsize_mib = static_cast<uint32_t>(board.vram_bytes >> 20);
    spec.kv_dpm = true;
    board.gpu.rom = amdsitest::build_vbios(spec);
    for (size_t i = 0; i < board.gpu.rom.size(); ++i) board.vram.write(i, 1, board.gpu.rom[i]);
    board.gpu.smc_poke(0x20034, 0x30000);
    board.gpu.smc_poke(0x20030, 0x31000);
    board.gpu.smc_reply = 0xFF;
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(strcmp(device.dpm_status(), kv_dpm_status_name(KvDpmStatus::SmcFailed)) == 0);
    CHECK(device.kv_dpm() == nullptr);
    device.stop();
    check_released(board, __LINE__);
  }
  {
    // The board's own video BIOS has no IntegratedSystemInfo: no DPM, the device runs.
    FakeAmdSiBoard board(Chip::Kaveri, 0x1304);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(strcmp(device.dpm_status(), "no IntegratedSystemInfo") == 0);
    CHECK(device.kv_dpm() == nullptr);
    CHECK_EQ(count_message(board, msg::kDPM_Enable), 0u);
    device.stop();
    check_released(board, __LINE__);
  }
  {
    // A discrete card and an APU with options.dpm false: never started.
    FakeAmdSiBoard board(Chip::Bonaire, 0x6650);
    prepare(board);
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    // The GFX7 discrete DPM start-up runs (J5e2); the board's video BIOS has no PowerPlay table, so it stops there and the card stays
    // at the firmware's clocks with the SMC never started.
    CHECK(strcmp(device.dpm_status(), "no PowerPlay table") == 0);
    CHECK(device.ci_power() == nullptr);
    CHECK_EQ(count_message(board, msg::kDPM_Enable), 0u);
    {
      // No DPM: both watermarks at the current clocks, the video BIOS's defaults.
      const VbiosFacts facts = device.vbios() ? device.vbios()->facts() : VbiosFacts();
      WatermarkClocks wm;
      const BandwidthClockStatus s = device.watermark_clocks(&wm);
      if (facts.default_sclk_10khz != 0 && facts.default_mclk_10khz != 0) {
        CHECK(s == BandwidthClockStatus::Ok);
        CHECK_EQ(wm.high.sclk_khz, facts.default_sclk_10khz * 10u);
        CHECK_EQ(wm.low.sclk_khz, facts.default_sclk_10khz * 10u);
        CHECK_EQ(wm.high.mclk_khz, facts.default_mclk_10khz * 10u);
        CHECK_EQ(wm.low.mclk_khz, facts.default_mclk_10khz * 10u);
      } else {
        CHECK(s == BandwidthClockStatus::ZeroClock);
      }
    }
    device.stop();
    {
      // The GFX6 discrete DPM start-up runs (J5d2b); the board's video BIOS has no PowerPlay table, so it stops there with the SMC never
      // started.
      FakeAmdSiBoard gfx6(Chip::Hainan, 0x6660);
      prepare(gfx6);
      AmdSiDevice si(gfx6.context);
      si.set_options(options_for(gfx6));
      CHECK(si.start());
      CHECK(strcmp(si.dpm_status(), "no PowerPlay table") == 0);
      if (strcmp(si.dpm_status(), "no PowerPlay table") != 0) printf("  dpm: %s\n", si.dpm_status());
      CHECK(si.si_power() == nullptr);
      CHECK_EQ(count_message(gfx6, msg::kNoDisplay), 0u);
      si.stop();
      check_released(gfx6, __LINE__);
    }
    FakeAmdSiBoard apu(Chip::Kaveri, 0x1304);
    prepare(apu);
    AmdSiDevice off(apu.context);
    DeviceOptions o = options_for(apu);
    o.dpm = false;
    off.set_options(o);
    CHECK(off.start());
    CHECK(strcmp(off.dpm_status(), "off") == 0);
    CHECK_EQ(count_message(apu, msg::kDPM_Enable), 0u);
    off.stop();
    check_released(apu, __LINE__);
  }
}

}  // namespace

// 13.1 (I2b): UVD 3.1 and VCE 1.0 of a Tahiti come up after the engines, their traps arriving through the IH (source 124; GFX6 has no 167),
// go down at suspend and stop and come back at resume; without the files the device runs all the same.
void test_video() {
  namespace g6r = hardware::amd_si::reg::gfx6;
  FakeAmdSiBoard board(Chip::Tahiti, 0x6798);
  prepare(board);
  amdsitest::FakeAmdSiVideo model(board.gpu, board.vram, false);
  model.on_interrupt = [&board](uint32_t source, uint32_t data) { (void)board.post(source, data, 0); };
  // 13.2: the UPLL and the VCEPLL acknowledge a control request at once.
  board.gpu.bar.define(g6r::kCgUpllFuncCntl).on_write([&board](uint64_t v) {
    uint32_t s = static_cast<uint32_t>(v) & ~0xC0000000u;
    if (v & 0x8) s |= 0xC0000000u;
    board.gpu.bar.poke(g6r::kCgUpllFuncCntl, s);
  });
  board.gpu.on_smc_write(g6r::kCgVcepllFuncCntl, [&board](uint32_t v) {
    uint32_t s = v & ~0xC0000000u;
    if (v & 0x8) s |= 0xC0000000u;
    board.gpu.smc_poke(g6r::kCgVcepllFuncCntl, s);
  });
  {
    // No video files: the device runs, both engines report the missing file.
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    CHECK(device.video() != nullptr);
    if (device.video()) {
      CHECK(device.video()->uvd().status == VideoStatus::NoFirmware);
      CHECK(device.video()->vce().status == VideoStatus::NoFirmware);
    }
    device.stop();
    check_released(board, __LINE__);
  }
  amdsitest::FirmwareBytes uvd = amdsitest::firmware_container({}, 512, 1u << 24, 0x11000000);
  amdsitest::firmware_put32(uvd, 0x100 + 208, 16);
  amdsitest::firmware_put32(uvd, 0x100 + 208 + 16, 0x77);
  board.files.add("amdgpu/tahiti_uvd.bin", uvd);
  std::vector<uint32_t> vce(332 / 4 + 64, 0x44444444u);
  vce[0] = 0;
  vce[1] = 64;
  vce[2] = 1;
  vce[3] = 0x01000014u;   // Tahiti's signature entry
  vce[4] = 0x9;
  board.files.add("amdgpu/vce_1_0_0.bin", amdsitest::firmware_container({}, static_cast<uint32_t>(vce.size()), 40u << 24, 0));
  for (uint32_t i = 0; i < vce.size(); ++i) amdsitest::firmware_put32(board.files.data.back(), 0x100 + 4ull * i, vce[i]);
  board.firmware_source = board.files.source();
  {
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    AmdSiVideo* video = device.video();
    CHECK(video != nullptr);
    if (video) {
      CHECK(video->uvd_running());
      CHECK(video->vce_running());
      if (!video->uvd_running()) printf("  UVD: %s\n", video_status_name(video->uvd().status));
      if (!video->vce_running()) printf("  VCE: %s\n", video_status_name(video->vce().status));
      // The UVD traps of the IB tests came through the IH to the video sink.
      CHECK_EQ(video->uvd_interrupts(), 2);
      CHECK_EQ(model.uvd_traps.load(), 2);
      CHECK_EQ(model.uvd_faults.load() + model.vce_faults.load(), 0);
      CHECK(video->uvd().block_gpu >= 64ull << 20);   // in the GART, not the frame buffer
    }
    CHECK(device.suspend());
    if (video) CHECK(!video->uvd_running() && !video->vce_running());
    CHECK(device.resume());
    CHECK_STATUS(device, "running");
    if (video) {
      CHECK(video->uvd_running());
      CHECK(video->vce_running());
      CHECK_EQ(video->uvd_interrupts(), 4);
    }
    CHECK_EQ(board.gpu.bar.writes_to(amdsitest::FakeAmdSiVideo::kUvdFwStart).size(), 1);   // the key is checked once (quirk 1)
    device.stop();
    check_released(board, __LINE__);
  }
  {
    // A VCPU that never boots: UVD fails, the device and VCE run.
    model.uvd_no_boot = true;
    AmdSiDevice device(board.context);
    device.set_options(options_for(board));
    CHECK(device.start());
    CHECK_STATUS(device, "running");
    if (device.video()) {
      CHECK(device.video()->uvd().status == VideoStatus::EngineFailed);
      CHECK(device.video()->vce_running());
    }
    device.stop();
    check_released(board, __LINE__);
    model.uvd_no_boot = false;
  }
  {
    // DeviceOptions::video off: nothing made.
    AmdSiDevice device(board.context);
    DeviceOptions o = options_for(board);
    o.video = false;
    device.set_options(o);
    CHECK(device.start());
    CHECK(device.video() == nullptr);
    device.stop();
  }
}

int main() {
  for (const Card& card : {kHainan, kBonaire, kKaveri}) test_bring_up(card);
  test_polling(true);
  test_polling(false);
  test_interrupts_off();
  test_probe_only();
  test_refusals();
  for (const Card& card : {kHainan, kBonaire, kKaveri}) test_post_at_start(card);
  test_reset_before_init();
  for (const Card& card : {kHainan, kBonaire}) test_allocation_failures(card);
  for (const Card& card : {kHainan, kBonaire, kKaveri}) test_step_failures(card);
  test_suspend_resume(kHainan);
  test_suspend_resume(kBonaire);
  test_vm_fault();
  test_error_sources();
  test_recover();
  test_many_entries();
  test_info(kBonaire);
  test_info(kHainan);
  test_info(kKaveri);
  test_kv_dpm();
  test_ci_dpm();
  test_si_dpm();
  test_video();
  if (g_failed) {
    printf("AmdSiDeviceTest%s: %d failed\n", kThreaded ? "" : " (pump)", g_failed);
    return 1;
  }
  printf("AmdSiDeviceTest%s: all passed\n", kThreaded ? "" : " (pump)");
  return 0;
}
