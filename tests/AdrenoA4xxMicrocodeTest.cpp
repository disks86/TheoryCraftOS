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

// Host test of the A4xx microcode paths (docs/Hardware/Qualcomm/AdrenoA4xx.md 7, 8, 15, 16): which load a part takes, the bootstrap loaders and the
// CP_BOOTSTRAP_UCODE packet word by word, the CP_REG_RMW trailer, the warm start, the CP start with each of them on the GPU model (the model checks
// the rules of section 8 itself), the device bootstrapping at power-up and warm-starting after a soft reset; also the SP/TP hardware power collapse
// and its idle rule, and the busy counter for frequency scaling.
#include <stdio.h>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "DriverEventLog.hpp"
#include "FakeAdrenoA4xxGpu.hpp"
#include "FakeDriverTime.hpp"
#include "FakeInterruptLines.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxMicrocode.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using drivertest::DmaArena;
using drivertest::EventLog;
using drivertest::FakeAdrenoA4xxGpu;
using drivertest::FakeDriverTime;
using drivertest::FakeInterruptLines;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint64_t b(uint32_t dword) { return reg::byte(dword); }

// The linux-firmware sizes (8): a420_pm4.fw 2389 dwords (version 0x004ff065 at dword 1), a420_pfp.fw 1073 dwords (version 0x004ff087 at dword 5).
constexpr uint32_t kPm4Dwords = 2389, kPfpDwords = 1073;

std::vector<uint8_t> firmware_file(uint32_t dwords, uint32_t seed, uint32_t version_index, uint32_t version) {
  std::vector<uint8_t> out(dwords * 4);
  for (uint32_t i = 0; i < dwords; ++i) {
    const uint32_t v = i == 0 ? 0 : i == version_index ? version : seed + i * 0x01010101u;
    for (uint32_t k = 0; k < 4; ++k) out[i * 4 + k] = static_cast<uint8_t>(v >> (8 * k));
  }
  return out;
}

struct Images {
  Images(uint32_t pm4_dwords = kPm4Dwords, uint32_t pfp_dwords = kPfpDwords, uint32_t pfp_version = 0x004ff087)
      : pm4_file(firmware_file(pm4_dwords, 0x1000, 1, 0x004ff065)), pfp_file(firmware_file(pfp_dwords, 0x2000, 5, pfp_version)) {
    ok = pm4.parse(ConstByteView(pm4_file.data(), pm4_file.size())) && pfp.parse(ConstByteView(pfp_file.data(), pfp_file.size()));
  }
  std::vector<uint8_t> pm4_file, pfp_file;
  adreno_cs::FirmwareImage pm4, pfp;
  bool ok = false;
};

// --- Which load (8) ---

void test_choice() {
  const Images real;
  const Images old_pfp(kPm4Dwords, kPfpDwords, 0x004ff082);
  const Images short_pm4(0x901, kPfpDwords);   // no dword at the PM4 jump-table index
  const Images short_pfp(kPm4Dwords, 0x401);
  CHECK(real.ok && old_pfp.ok && short_pm4.ok && short_pfp.ok);
  for (const ChipInfo& chip : chip_catalog()) {
    const bool kgsl = chip.part != Part::A405;
    CHECK(chip.microcode_bootstrap == kgsl && chip.warm_start == kgsl);
    CHECK(bootstrap_usable(chip, real.pm4, real.pfp) == kgsl);
    CHECK(choose_microcode_load(chip, real.pm4, real.pfp, false) == (kgsl ? MicrocodeLoad::Bootstrap : MicrocodeLoad::Registers));
    CHECK(choose_microcode_load(chip, real.pm4, real.pfp, true) == (kgsl ? MicrocodeLoad::Warm : MicrocodeLoad::Registers));
    // A PFP older than 0x004ff083 does not bootstrap, but may still warm-start through the ports.
    CHECK(choose_microcode_load(chip, old_pfp.pm4, old_pfp.pfp, false) == MicrocodeLoad::Registers);
    CHECK(choose_microcode_load(chip, old_pfp.pm4, old_pfp.pfp, true) == (kgsl ? MicrocodeLoad::Warm : MicrocodeLoad::Registers));
    // Images without the jump tables do neither.
    for (const Images* img : {&short_pm4, &short_pfp}) {
      CHECK(!bootstrap_usable(chip, img->pm4, img->pfp) && !warm_start_usable(chip, img->pm4, img->pfp));
      CHECK(choose_microcode_load(chip, img->pm4, img->pfp, true) == MicrocodeLoad::Registers);
    }
  }
  CHECK(StringView(microcode_load_name(MicrocodeLoad::Bootstrap)) == StringView("bootstrap"));
  CHECK(StringView(microcode_load_name(static_cast<MicrocodeLoad>(9))) == StringView("unknown"));
}

// --- The pieces, word by word ---

void test_pieces(DmaArena& arena) {
  const Images img;
  CHECK(img.ok);
  {
    // Loaders: ME 0 + PM4 dwords 1..6, PFP 0 + PFP dwords 1..0x28, then the opcode registration.
    RegisterModel regs("a4xx", 0x40000);
    CHECK(upload_bootstrap_loaders(regs, img.pm4, img.pfp));
    std::vector<RegisterModel::Write> want = {{b(0x225), 0}};
    for (uint32_t i = 1; i <= 6; ++i) want.push_back({b(0x227), *img.pm4.file_dword(i)});
    want.push_back({b(0x223), 0});
    for (uint32_t i = 1; i <= 0x28; ++i) want.push_back({b(0x224), *img.pfp.file_dword(i)});
    want.push_back({b(0x223), 0x400});
    want.push_back({b(0x224), 0x006f0009});
    CHECK(regs.wrote_exactly(want));
    // Images too short for the loaders: nothing written.
    const Images tiny(6, 0x28);   // 5 and 0x27 loaded dwords
    RegisterModel quiet("a4xx", 0x40000);
    CHECK(!upload_bootstrap_loaders(quiet, tiny.pm4, tiny.pfp) && quiet.write_count() == 0);
  }
  {
    // CP_BOOTSTRAP_UCODE: type-3 0x6f, PFP count, 0, PM4 count, 0, the PM4 words, the PFP words.
    List<uint32_t> out(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A4xx, out);
    write_bootstrap_packet(w, arena, img.pm4, img.pfp);
    write_wptr_step(w);
    write_trailer_interrupt(w);
    CHECK(w.ok());
    const ArrayView<const uint32_t> v = out.view();
    const uint32_t pm4n = kPm4Dwords - 1, pfpn = kPfpDwords - 1, count = 4 + pm4n + pfpn;
    CHECK(v.size() == 1 + count + 4 + 2);
    CHECK(v[0] == (0xC0000000u | ((count - 1) << 16) | (0x6f << 8)));
    CHECK(v[1] == pfpn && v[2] == 0 && v[3] == pm4n && v[4] == 0);
    bool words_ok = true;
    for (uint32_t i = 0; i < pm4n; ++i) words_ok &= v[5 + i] == *img.pm4.file_dword(1 + i);
    for (uint32_t i = 0; i < pfpn; ++i) words_ok &= v[5 + pm4n + i] == *img.pfp.file_dword(1 + i);
    CHECK(words_ok);
    // CP_REG_RMW: SRC1_ADD | CP_RB_WPTR, all-ones, 2; then CP_INTERRUPT 0.
    const uint64_t at = 1 + count;
    CHECK(v[at] == (0xC0000000u | (2u << 16) | (0x21 << 8)) && v[at + 1] == 0x20000205u && v[at + 2] == 0xffffffffu && v[at + 3] == 2);
    CHECK(v[at + 4] == (0xC0000000u | (0x40 << 8)) && v[at + 5] == 0);
  }
  {
    // Over the 0x4000-dword type-3 limit, too short, or out of memory: the writer fails, nothing usable comes out.
    const Images huge(0x3000, 0x1100);
    List<uint32_t> out(arena);
    adreno_cs::StreamWriter w(adreno_cs::Generation::A4xx, out);
    write_bootstrap_packet(w, arena, huge.pm4, huge.pfp);
    CHECK(!w.ok() && w.error() == adreno_cs::WriterError::BadArgument);
    const Images tiny(6, 0x28);
    List<uint32_t> out2(arena);
    adreno_cs::StreamWriter w2(adreno_cs::Generation::A4xx, out2);
    write_bootstrap_packet(w2, arena, tiny.pm4, tiny.pfp);
    CHECK(!w2.ok() && w2.error() == adreno_cs::WriterError::BadArgument);
    List<uint32_t> out3(arena);
    adreno_cs::StreamWriter w3(adreno_cs::Generation::A4xx, out3);
    arena.fail_after(0);
    write_bootstrap_packet(w3, arena, img.pm4, img.pfp);
    arena.clear_failures();
    CHECK(!w3.ok() && w3.error() == adreno_cs::WriterError::OutOfMemory);
  }
  {
    // Warm start: PM4 dwords 0x901.. to ME 0x300, PFP dwords 0x401.. to PFP 0x400.
    RegisterModel regs("a4xx", 0x40000);
    CHECK(upload_jump_tables(regs, img.pm4, img.pfp));
    std::vector<RegisterModel::Write> want = {{b(0x225), 0x300}};
    for (uint32_t i = 0x901; i < kPm4Dwords; ++i) want.push_back({b(0x227), *img.pm4.file_dword(i)});
    want.push_back({b(0x223), 0x400});
    for (uint32_t i = 0x401; i < kPfpDwords; ++i) want.push_back({b(0x224), *img.pfp.file_dword(i)});
    CHECK(regs.wrote_exactly(want));
    const Images short_pm4(0x901, kPfpDwords);
    RegisterModel quiet("a4xx", 0x40000);
    CHECK(!upload_jump_tables(quiet, short_pm4.pm4, short_pm4.pfp) && quiet.write_count() == 0);
  }
  {
    // CP_DEBUG (7 step 11): bit 14 only while bootstrapping, and only on the parts that take the chicken bit.
    for (const ChipInfo& chip : chip_catalog()) {
      const uint32_t base = 0x02000000u | (chip.part == Part::A420 ? 0x20000000u : 0);
      CHECK(cp_debug_value(chip, false) == base);
      CHECK(cp_debug_value(chip, true) == (base | (chip.part == Part::A420 ? 0 : 0x4000u)));
    }
  }
}

// --- CP start with each load on the GPU model ---

struct CpBuffers {
  driver::DmaBuffer ring_memory, memptrs_memory;
  adreno_cs::Ring ring;
  adreno_cs::Memptrs memptrs;
  bool make(DmaArena& arena) {
    if (!ring_memory.allocate(arena, kRingBytes) || !memptrs_memory.allocate(arena, 4096)) return false;
    return ring.attach(ring_memory.view().first(kRingBytes), ring_memory.bus()) &&
           memptrs.attach(memptrs_memory.view().first(adreno_cs::kMemptrsBytes), memptrs_memory.bus());
  }
};

void test_start_cp_bootstrap(DmaArena& arena) {
  const Images img;
  CHECK(img.ok);
  FakeDriverTime time;
  for (uint32_t chip_id : {0x04030001u, 0x04020000u, 0x04010800u}) {
    const ChipInfo* chip = find_chip(chip_id);
    CpBuffers bufs;
    CHECK(chip && bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    gpu.chicken_bit_required = chip->bootstrap_chicken_bit;
    // CP_DEBUG as init_hardware leaves it for a bootstrap.
    regs.write32(b(reg::kCpDebug), cp_debug_value(*chip, true));
    regs.clear_log();
    CpStartParams p;
    p.ring = &bufs.ring;
    p.memptrs = &bufs.memptrs;
    p.pm4 = &img.pm4;
    p.pfp = &img.pfp;
    p.load = MicrocodeLoad::Bootstrap;
    p.chip = chip;
    CHECK(start_cp(regs, arena, p, time) == InitError::None);
    CHECK(gpu.bootstraps == 1 && gpu.bootstrap_violations == 0 && !gpu.faulted);
    // Both RAMs hold the whole images (the PFP jump table replaced the registration at 0x400).
    bool ram_ok = gpu.me_ram.size() == kPm4Dwords - 1 && gpu.pfp_ram.size() == kPfpDwords - 1;
    for (uint32_t i = 0; ram_ok && i < kPm4Dwords - 1; ++i) ram_ok = gpu.me_ram[i] == *img.pm4.file_dword(1 + i);
    for (uint32_t i = 0; ram_ok && i < kPfpDwords - 1; ++i) ram_ok = gpu.pfp_ram[i] == *img.pfp.file_dword(1 + i);
    CHECK(ram_ok);
    // Only the loaders went through the ports.
    CHECK(gpu.me_runs == (std::vector<std::pair<uint32_t, uint32_t>>{{0, 6}}));
    CHECK(gpu.pfp_runs == (std::vector<std::pair<uint32_t, uint32_t>>{{0, 0x28}, {0x400, 1}}));
    // The ring: bootstrap, RMW, interrupt, then CP_ME_INIT; WPTR was written twice by the CPU (to the end of the RMW, then past ME_INIT).
    std::vector<FakeAdrenoA4xxGpu::Packet> packets = gpu.packets_copy();
    CHECK(packets.size() == 4 && packets[0].opcode == 0x6f && packets[1].opcode == 0x21 && packets[2].opcode == 0x40 && packets[3].opcode == 0x48);
    CHECK(gpu.cp_interrupts == 1);
    const uint32_t bootstrap_end = 1 + 4 + (kPm4Dwords - 1) + (kPfpDwords - 1) + 4;
    CHECK(regs.writes_to(b(reg::kCpRbWptr)) == (std::vector<uint64_t>{bootstrap_end, bootstrap_end + 2 + 18}));
    CHECK(regs.read32(b(reg::kCpRbRptr)) == bootstrap_end + 2 + 18);
    // CP_ME_CNTL = 0 after the loaders, and bit 14 cleared after the idle wait (A430, A418 only).
    CHECK(regs.wrote_in_order({{b(0x224), 0x006f0009}, {b(reg::kCpMeCntl), 0}, {b(reg::kCpRbWptr), bootstrap_end}}));
    if (chip->bootstrap_chicken_bit) {
      CHECK(regs.wrote_in_order({{b(reg::kCpRbWptr), bootstrap_end}, {b(reg::kCpDebug), cp_debug_value(*chip, false)},
                                 {b(reg::kCpRbWptr), bootstrap_end + 20}}));
    } else {
      CHECK(regs.writes_to(b(reg::kCpDebug)).empty());
    }
  }
  {
    // Without CP_DEBUG bit 14 on A430 the model reports the broken rule (and the driver's init sets it: the init test).
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    gpu.chicken_bit_required = true;
    CpStartParams p;
    p.ring = &bufs.ring;
    p.memptrs = &bufs.memptrs;
    p.pm4 = &img.pm4;
    p.pfp = &img.pfp;
    p.load = MicrocodeLoad::Bootstrap;
    p.chip = find_chip(0x04030000);
    CHECK(start_cp(regs, arena, p, time) == InitError::None && gpu.bootstrap_violations == 1);
  }
  {
    // A CP that takes nothing: the bootstrap's idle wait fails, the CP is halted again, CP_DEBUG keeps bit 14 (the start failed).
    CpBuffers bufs;
    CHECK(bufs.make(arena));
    RegisterModel regs("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu(regs, &arena);
    gpu.hung = true;
    CpStartParams p;
    p.ring = &bufs.ring;
    p.memptrs = &bufs.memptrs;
    p.pm4 = &img.pm4;
    p.pfp = &img.pfp;
    p.load = MicrocodeLoad::Bootstrap;
    p.chip = find_chip(0x04030002);
    CHECK(start_cp(regs, arena, p, time) == InitError::NotIdle);
    CHECK(regs.writes_to(b(reg::kCpMeCntl)).back() == adreno_cs::kMeCntlHalt && regs.writes_to(b(reg::kCpDebug)).empty());
    // A busy GPU: also NotIdle.
    CpBuffers bufs2;
    CHECK(bufs2.make(arena));
    RegisterModel regs2("a4xx", 0x40000);
    FakeAdrenoA4xxGpu gpu2(regs2, &arena);
    gpu2.busy = true;
    p.ring = &bufs2.ring;
    p.memptrs = &bufs2.memptrs;
    CHECK(start_cp(regs2, arena, p, time) == InitError::NotIdle && gpu2.bootstraps == 1);
    // No chip: refused before anything is written.
    CpBuffers bufs3;
    CHECK(bufs3.make(arena));
    RegisterModel regs3("a4xx", 0x40000);
    p.ring = &bufs3.ring;
    p.memptrs = &bufs3.memptrs;
    p.chip = nullptr;
    const uint64_t before = regs3.write_count();
    CHECK(start_cp(regs3, arena, p, time) == InitError::NoChip);
    CHECK(regs3.writes_to(b(reg::kCpMeRamWaddr)).empty() && regs3.write_count() >= before);
    // Images too short for the loaders: Firmware, CP halted.
    const Images tiny(6, 0x28);
    p.chip = find_chip(0x04030002);
    p.pm4 = &tiny.pm4;
    p.pfp = &tiny.pfp;
    CHECK(start_cp(regs3, arena, p, time) == InitError::Firmware);
    // A bootstrap packet that does not fit one type-3 packet.
    const Images huge(0x3000, 0x1100);
    p.pm4 = &huge.pm4;
    p.pfp = &huge.pfp;
    CHECK(start_cp(regs3, arena, p, time) == InitError::Firmware);
    CHECK(regs3.writes_to(b(reg::kCpMeCntl)).back() == adreno_cs::kMeCntlHalt);
  }
  {
    // Every allocation failing in turn: never a success with something missing, nothing leaked.
    const uint64_t heap = arena.live_heap_allocations();
    for (uint32_t n = 0; n < 8; ++n) {
      CpBuffers bufs;
      CHECK(bufs.make(arena));
      RegisterModel regs("a4xx", 0x40000);
      FakeAdrenoA4xxGpu gpu(regs, &arena);
      CpStartParams p;
      p.ring = &bufs.ring;
      p.memptrs = &bufs.memptrs;
      p.pm4 = &img.pm4;
      p.pfp = &img.pfp;
      p.load = MicrocodeLoad::Bootstrap;
      p.chip = find_chip(0x04020000);
      arena.fail_after(n);
      const InitError e = start_cp(regs, arena, p, time);
      arena.clear_failures();
      CHECK(e == InitError::None || e == InitError::OutOfMemory);
      if (e == InitError::None) CHECK(gpu.bootstraps == 1);
    }
    CHECK(arena.live_heap_allocations() == heap);
  }
}

void test_start_cp_warm(DmaArena& arena) {
  const Images img;
  FakeDriverTime time;
  CpBuffers bufs;
  CHECK(bufs.make(arena));
  RegisterModel regs("a4xx", 0x40000);
  FakeAdrenoA4xxGpu gpu(regs, &arena);
  CpStartParams p;
  p.ring = &bufs.ring;
  p.memptrs = &bufs.memptrs;
  p.pm4 = &img.pm4;
  p.pfp = &img.pfp;
  p.load = MicrocodeLoad::Warm;
  p.chip = find_chip(0x04030002);
  CHECK(start_cp(regs, arena, p, time) == InitError::None);
  CHECK(gpu.me_runs == (std::vector<std::pair<uint32_t, uint32_t>>{{0x300, kPm4Dwords - 0x901}}));
  CHECK(gpu.pfp_runs == (std::vector<std::pair<uint32_t, uint32_t>>{{0x400, kPfpDwords - 0x401}}));
  CHECK(gpu.bootstraps == 0);
  const std::vector<FakeAdrenoA4xxGpu::Packet> packets = gpu.packets_copy();
  CHECK(packets.size() == 1 && packets[0].opcode == 0x48);
  CHECK(regs.wrote_in_order({{b(0x223), 0x400}, {b(reg::kCpMeCntl), 0}, {b(reg::kCpRbWptr), 18}}));
  // Images without the jump tables: Firmware before the CP starts.
  const Images short_pm4(0x901, kPfpDwords);
  p.pm4 = &short_pm4.pm4;
  p.pfp = &short_pm4.pfp;
  RegisterModel regs2("a4xx", 0x40000);
  CHECK(start_cp(regs2, arena, p, time) == InitError::Firmware && regs2.writes_to(b(reg::kCpMeCntl)).empty());
}

// --- SP/TP hardware power collapse (15) ---

void test_power_collapse_registers() {
  for (const ChipInfo& chip : chip_catalog()) {
    for (bool on : {false, true}) {
      RegisterModel regs("a4xx", 0x40000);
      InitParams init;
      init.chip = &chip;
      init.sptp_hardware_collapse = on;
      CHECK(init_hardware(regs, init) == InitError::None);
      const std::vector<uint64_t> writes = regs.writes_to(b(reg::kCpPowerCollapseCntl));
      if (on && chip.sptp_power_rail) {
        CHECK(writes == std::vector<uint64_t>{0x00400010});
        // Written last, after the interrupt mask.
        CHECK(regs.writes().back().offset == b(reg::kCpPowerCollapseCntl));
      } else {
        CHECK(writes.empty());
      }
      // The idle rule: no rail, or the feature off, or SP/TP powered down.
      regs.poke(b(reg::kRbbmPowerStatus), 1u << 20);
      CHECK(sptp_idle(regs, chip) == !(on && chip.sptp_power_rail));
      regs.poke(b(reg::kRbbmPowerStatus), 0);
      CHECK(sptp_idle(regs, chip));
    }
  }
}

// --- busy_permille ---

void test_busy_math() {
  GpuBusySample a, c;
  a.time_us = 1'000'000;
  a.busy_cycles = 1000;
  a.core_rate_hz = c.core_rate_hz = 600'000'000;
  c.time_us = 1'100'000;                     // 100 ms: 60 M cycles possible
  c.busy_cycles = 1000 + 30'000'000;         // half
  CHECK(busy_permille(a, c) == 500);
  c.busy_cycles = 1000 + 90'000'000;         // more than possible: clamped
  CHECK(busy_permille(a, c) == 1000);
  CHECK(busy_permille(c, a) == 0);           // reversed
  CHECK(busy_permille(a, a) == 0);           // empty
  GpuBusySample z = c;
  z.core_rate_hz = 0;
  CHECK(busy_permille(a, z) == 0);
  // Very long intervals do not overflow.
  GpuBusySample far = a;
  far.time_us = a.time_us + 40'000'000'000'000ull;   // ~1.3 years
  far.busy_cycles = a.busy_cycles + 600ull * 20'000'000'000'000ull;   // half of it
  CHECK(busy_permille(a, far) == 500);
  far.busy_cycles = ~uint64_t{0};
  CHECK(busy_permille(a, far) == 1000);
}

// --- The device: bootstrap at power-up, warm start after a soft reset ---

constexpr uint32_t kIrq = 65;

struct Rig {
  explicit Rig(uint32_t chip_id) : res(log), regs("a4xx", 0x40000), gpu(regs, &arena, nullptr, kIrq) {
    device = FakePlatformBus::make("qcom,kgsl-3d0@fdb00000", "qcom,kgsl-3d0");
    FakePlatformBus::add_range(device, "kgsl_3d0_reg_memory", 0xfdb00000, 0x40000);
    for (const char* c : {"core_clk", "iface_clk", "rbbmtimer_clk"}) FakePlatformBus::add_reference(device, driver::PlatformReferenceKind::Clock, c, 1);
    images[0] = {StringView("qcom/a420_pm4.fw"), ConstByteView(img.pm4_file.data(), img.pm4_file.size())};
    images[1] = {StringView("qcom/a420_pfp.fw"), ConstByteView(img.pfp_file.data(), img.pfp_file.size())};
    config.allocator = &arena;
    config.time = &time;
    config.registers = &regs;
    config.resources = &res;
    config.firmware = &firmware;
    config.interrupts = &lines;
    config.device = &device;
    config.chip = find_chip(chip_id);
    config.threads = false;
    lines.refuse_attach = true;
    gpu.chicken_bit_required = config.chip && config.chip->bootstrap_chicken_bit;
  }
  bool make_buffer(GpuBuffer* out) {
    if (!dev.create_buffer(64, out)) return false;
    for (uint32_t i = 0; i < 16; ++i) for (uint32_t k = 0; k < 4; ++k) out->view()[i * 4 + k] = k == 3 ? 0x80 : 0;
    out->clean();
    return true;
  }
  GpuSubmit one(const GpuBuffer& buffer) {
    GpuSubmit s;
    s.buffers[0] = {buffer.gpu, 16, CommandBufferType::Buffer};
    s.count = 1;
    return s;
  }

  Images img;
  DmaArena arena;
  FakeDriverTime time;
  EventLog log;
  FakeResourceControl res;
  FakeInterruptLines lines;
  RegisterModel regs;
  FakeAdrenoA4xxGpu gpu;
  driver::PlatformDevice device;
  driver::MemoryFirmwareSource::Image images[2];
  driver::MemoryFirmwareSource firmware{ArrayView<const driver::MemoryFirmwareSource::Image>(images, 2)};
  AdrenoA4xxGpu::Config config;
  AdrenoA4xxGpu dev;
};

void test_device_loads() {
  for (uint32_t chip_id : {0x04030001u, 0x04020000u, 0x04010800u, 0x04000500u}) {
    Rig rig(chip_id);
    const bool kgsl = rig.config.chip->microcode_bootstrap;
    CHECK(rig.dev.start(rig.config) == GpuStartError::None);
    CHECK(rig.dev.last_microcode_load() == (kgsl ? MicrocodeLoad::Bootstrap : MicrocodeLoad::Registers));
    CHECK(rig.gpu.bootstrap_violations == 0 && rig.gpu.bootstraps == (kgsl ? 1u : 0u));
    GpuBuffer buffer;
    CHECK(rig.make_buffer(&buffer));
    uint64_t f1 = 0, f2 = 0;
    CHECK(rig.dev.submit(rig.one(buffer), &f1) == GpuSubmitError::None && rig.dev.wait(f1, 1'000'000) == driver::FenceStatus::Done);
    // A hang with the VBIF draining: soft reset, then only the jump tables (KGSL parts) or both images again (A405).
    rig.gpu.me_runs.clear();
    rig.gpu.pfp_runs.clear();
    rig.gpu.drop_fences = 1;
    CHECK(rig.dev.submit(rig.one(buffer), &f2) == GpuSubmitError::None);
    CHECK(rig.dev.wait(f2, 2'000'000) == driver::FenceStatus::Failed);
    GpuStatistics st = rig.dev.statistics();
    CHECK(st.soft_resets == 1 && st.recoveries == 1);
    if (kgsl) {
      CHECK(rig.dev.last_microcode_load() == MicrocodeLoad::Warm && st.microcode_loads[2] == 1 && st.microcode_loads[1] == 1);
      CHECK(rig.gpu.me_runs == (std::vector<std::pair<uint32_t, uint32_t>>{{0x300, kPm4Dwords - 0x901}}));
      CHECK(rig.gpu.pfp_runs == (std::vector<std::pair<uint32_t, uint32_t>>{{0x400, kPfpDwords - 0x401}}));
    } else {
      CHECK(rig.dev.last_microcode_load() == MicrocodeLoad::Registers && st.microcode_loads[0] == 2);
      CHECK(rig.gpu.me_runs == (std::vector<std::pair<uint32_t, uint32_t>>{{0, kPm4Dwords - 1}}));
    }
    // The ring works after it.
    CHECK(rig.dev.submit(rig.one(buffer), &f1) == GpuSubmitError::None && rig.dev.wait(f1, 1'000'000) == driver::FenceStatus::Done);
    // A hang where the VBIF does not drain: a power cycle, so the RAMs are lost and the KGSL parts bootstrap again.
    rig.gpu.vbif_stuck = true;
    rig.gpu.drop_fences = 1;
    CHECK(rig.dev.submit(rig.one(buffer), &f2) == GpuSubmitError::None && rig.dev.wait(f2, 2'000'000) == driver::FenceStatus::Failed);
    st = rig.dev.statistics();
    CHECK(st.power_cycles == 1 && st.recoveries == 2);
    CHECK(rig.dev.last_microcode_load() == (kgsl ? MicrocodeLoad::Bootstrap : MicrocodeLoad::Registers));
    CHECK(rig.gpu.bootstraps == (kgsl ? 2u : 0u) && rig.gpu.bootstrap_violations == 0);
    // Runtime suspend and the next submission: a cold start again.
    rig.gpu.vbif_stuck = false;
    rig.time.advance(100'000);
    rig.dev.poll();
    CHECK(!rig.dev.powered());
    CHECK(rig.dev.submit(rig.one(buffer), &f1) == GpuSubmitError::None && rig.dev.wait(f1, 1'000'000) == driver::FenceStatus::Done);
    CHECK(rig.dev.last_microcode_load() == (kgsl ? MicrocodeLoad::Bootstrap : MicrocodeLoad::Registers));
    rig.dev.destroy_buffer(&buffer);
    rig.dev.stop();
    CHECK(rig.res.all_off() && rig.arena.live_device_allocations() == 0);
  }
}

void test_device_power_collapse() {
  // A430 with the feature on: idle but SP/TP still powered keeps the GPU up; once the hardware collapsed them, runtime suspend proceeds.
  Rig rig(0x04030002);
  rig.config.sptp_hardware_collapse = true;
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  CHECK(rig.regs.writes_to(b(reg::kCpPowerCollapseCntl)) == std::vector<uint64_t>{0x00400010});
  CHECK((rig.regs.peek(b(reg::kRbbmPowerStatus)) & (1u << 20)) != 0);
  rig.time.advance(100'000);
  rig.dev.poll();
  CHECK(rig.dev.powered());
  rig.regs.poke_bits(b(reg::kRbbmPowerStatus), 0, 1u << 20);   // the hardware powered SP/TP down
  rig.dev.poll();
  CHECK(!rig.dev.powered());
  // System suspend waits for the collapse too: refused while SP/TP stay on, accepted once they are off.
  GpuBuffer buffer;
  CHECK(rig.make_buffer(&buffer));
  uint64_t f = 0;
  CHECK(rig.dev.submit(rig.one(buffer), &f) == GpuSubmitError::None && rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
  CHECK(rig.dev.powered() && (rig.regs.peek(b(reg::kRbbmPowerStatus)) & (1u << 20)) != 0);
  CHECK(!rig.dev.suspend());
  CHECK(rig.dev.powered());
  rig.regs.poke_bits(b(reg::kRbbmPowerStatus), 0, 1u << 20);
  CHECK(rig.dev.suspend() && !rig.dev.powered());
  rig.dev.resume();
  rig.dev.destroy_buffer(&buffer);
  rig.dev.stop();
  // Off (the default): no write, runtime suspend as before.
  Rig plain(0x04030002);
  CHECK(plain.dev.start(plain.config) == GpuStartError::None);
  CHECK(plain.regs.writes_to(b(reg::kCpPowerCollapseCntl)).empty());
  plain.time.advance(100'000);
  plain.dev.poll();
  CHECK(!plain.dev.powered());
  plain.dev.stop();
}

void test_device_busy() {
  Rig rig(0x04020000);
  CHECK(rig.dev.start(rig.config) == GpuStartError::None);
  GpuBusySample s0 = rig.dev.busy_sample();
  CHECK(s0.powered && s0.core_rate_hz == 600'000'000 && s0.busy_cycles == 0);
  // 5 M busy cycles and an always-on value, read HI/LO/HI.
  rig.regs.poke(b(reg::kRbbmPerfctrRbbm1Lo), 5'000'000);
  rig.regs.poke(b(reg::kRbbmPerfctrRbbm1Hi), 0);
  rig.regs.poke(b(reg::kRbbmAlwaysonCounterLo), 0x1234);
  rig.regs.poke(b(reg::kRbbmAlwaysonCounterHi), 1);
  rig.time.advance(10'000);   // 10 ms: 6 M cycles possible
  GpuBusySample s1 = rig.dev.busy_sample();
  CHECK(s1.busy_cycles == 5'000'000 && s1.always_on == 0x100001234ull && busy_permille(s0, s1) == 833);
  // Runtime suspend banks the count; the counter starts from 0 at the next power-up and the sum goes on.
  rig.time.advance(100'000);
  rig.dev.poll();
  CHECK(!rig.dev.powered());
  GpuBusySample s2 = rig.dev.busy_sample();
  CHECK(!s2.powered && s2.busy_cycles == 5'000'000 && s2.always_on == 0x100001234ull);
  GpuBuffer buffer;
  CHECK(rig.make_buffer(&buffer));
  rig.regs.poke(b(reg::kRbbmPerfctrRbbm1Lo), 0);
  uint64_t f = 0;
  CHECK(rig.dev.submit(rig.one(buffer), &f) == GpuSubmitError::None && rig.dev.wait(f, 1'000'000) == driver::FenceStatus::Done);
  rig.regs.poke(b(reg::kRbbmPerfctrRbbm1Lo), 7);
  CHECK(rig.dev.busy_sample().busy_cycles == 5'000'007);
  // A soft reset clears the counter (the model does): banked first.
  rig.gpu.drop_fences = 1;
  CHECK(rig.dev.submit(rig.one(buffer), &f) == GpuSubmitError::None && rig.dev.wait(f, 2'000'000) == driver::FenceStatus::Failed);
  CHECK(rig.dev.statistics().soft_resets == 1 && rig.dev.busy_sample().busy_cycles == 5'000'007);
  rig.dev.destroy_buffer(&buffer);
  rig.dev.stop();
  // A device that was never started reports nothing.
  AdrenoA4xxGpu idle;
  const GpuBusySample none = idle.busy_sample();
  CHECK(!none.powered && none.busy_cycles == 0);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  const uint64_t device = arena.live_device_allocations();
  test_choice();
  test_pieces(arena);
  test_start_cp_bootstrap(arena);
  test_start_cp_warm(arena);
  test_power_collapse_registers();
  test_busy_math();
  test_device_loads();
  test_device_power_collapse();
  test_device_busy();
  CHECK(arena.live_heap_allocations() == heap && arena.live_device_allocations() == device);
  if (g_failed) {
    printf("AdrenoA4xxMicrocodeTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxMicrocodeTest: all passed\n");
  return 0;
}
