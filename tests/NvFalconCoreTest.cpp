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

// The falcon core of the NvFalcon unit against the falcon model of tests/FakeNvFalcon.hpp: the chip table and engine configurations, capabilities,
// reset in all its variants, IMEM/DMEM/EMEM PIO and the upload window, DMA, boot, instance binding, the PC trace and the interrupt causes, with
// every timeout and failure path.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalcon.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvGpu;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

std::vector<uint8_t> pattern(size_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (size_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(seed + i * 7);
  return out;
}

ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

bool no_violations(const FakeNvFalcon& falcon) {
  const auto list = falcon.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}

NvFalconConfig config_for(uint32_t chipset, NvFalconEngine engine, NvFalconEngineSpec spec = {}) {
  NvFalconChip chip;
  NvFalconConfig config;
  if (!nv_falcon_chip(chipset, &chip)) return config;
  if (nv_falcon_config(chip, engine, spec, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}

// A GA102 SEC2: engine reset with preparation, PMC bit, core select, HWCFG2 scrubbing, EMEM.
struct Ga102Sec2 {
  FakeNvGpu gpu{0x17200000};
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> falcon;
  Ga102Sec2(FakeNvFalcon::Options extra = {}, bool use_extra = false) {
    NvFalconEngineSpec spec;
    spec.enable_mask = 1u << 22;
    config = config_for(0x172, NvFalconEngine::Sec2, spec);
    FakeNvFalcon::Options o = use_extra ? extra : FakeNvFalcon::Options{};
    o.base = config.base;
    o.falcon2 = config.falcon2;
    o.pmc_mask = spec.enable_mask;
    o.engine_reset = true;
    o.scrub = FakeNvFalcon::Scrub::Hwcfg2;
    o.ga102 = true;
    o.riscv = true;
    o.emem_bytes = 0x2000;
    o.security = 2;
    falcon = std::make_unique<FakeNvFalcon>(gpu, o);
  }
};

// A simple pre-GA102 falcon for the PIO/DMA/boot tests: a GP102 SEC2 configuration at a PTOP base, out of reset.
struct Simple {
  FakeNvGpu gpu;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> falcon;
  explicit Simple(FakeNvFalcon::Options o = {}) {
    NvFalconEngineSpec spec;
    spec.ptop_base = 0x087000;
    config = config_for(0x132, NvFalconEngine::Sec2, spec);
    o.base = config.base;
    o.emem_bytes = o.emem_bytes ? o.emem_bytes : 0x1000;
    falcon = std::make_unique<FakeNvFalcon>(gpu, o);
  }
};

void test_chip_table() {
  NvFalconChip chip;
  CHECK(nv_chipset_from_boot0(0x17200000) == 0x172);
  CHECK(!nv_falcon_chip(0x050, &chip));
  CHECK(!nv_falcon_chip(0x132, nullptr));
  CHECK(nv_falcon_chip(0x098, &chip) && chip.version0 && chip.generation == NvFalconGeneration::Unsecured && !chip.has_pmu);
  CHECK(nv_falcon_chip(0x0a3, &chip) && chip.gt215_pmu && chip.has_pmu && chip.pmu_ticks_per_us == 203);
  CHECK(nv_falcon_chip(0x0d7, &chip) && !chip.has_pmu);
  CHECK(nv_falcon_chip(0x0e4, &chip) && chip.pmu_ticks_per_us == 324);
  CHECK(nv_falcon_chip(0x120, &chip) && chip.generation == NvFalconGeneration::SecureBootPmu);
  CHECK(nv_falcon_chip(0x12b, &chip) && chip.tegra);
  CHECK(nv_falcon_chip(0x136, &chip) && chip.generation == NvFalconGeneration::SecureBootSec2);
  CHECK(nv_falcon_chip(0x164, &chip) && chip.generation == NvFalconGeneration::TuringAcr && !chip.ga100_or_later);
  CHECK(nv_falcon_chip(0x170, &chip) && chip.generation == NvFalconGeneration::GspRmOnly && chip.ga100_or_later && !chip.ga102_or_later);
  CHECK(nv_falcon_chip(0x177, &chip) && chip.generation == NvFalconGeneration::AmperePkc && chip.ga102_or_later);
  CHECK(nv_falcon_chip(0x194, &chip) && chip.generation == NvFalconGeneration::GspRmOnly);
  CHECK(nv_falcon_chip(0x1b2, &chip) && chip.generation == NvFalconGeneration::Fsp);
}

void test_engine_configs() {
  NvFalconChip chip;
  NvFalconConfig c;
  CHECK(nv_falcon_config(NvFalconChip{}, NvFalconEngine::Pmu, {}, &c) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_chip(0x172, &chip));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Pmu, {}, &c) == NvFalconStatus::Unsupported);   // behind GSP-RM
  CHECK(nv_falcon_config(chip, NvFalconEngine::Pmu, {}, nullptr) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Sec2, {}, &c) == NvFalconStatus::Ok);
  CHECK(c.base == 0x840000 && c.falcon2 == 0x1000 && c.engine_reset && c.reset_prep && c.core_select && c.scrub == NvFalconScrub::Hwcfg2 &&
        c.riscv && c.riscv_ga102_layout && c.emem && c.retrigger && c.bind_interrupt && c.debug_register == 0x840408);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Gsp, {}, &c) == NvFalconStatus::Ok && c.base == 0x110000 && c.pmc_enable == 0);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Nvdec, {}, &c) == NvFalconStatus::Ok && c.base == 0x848000 && c.falcon2 == 0x1c00 &&
        !c.engine_reset && c.reset_prep);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Fsp, {}, &c) == NvFalconStatus::Unsupported);

  CHECK(nv_falcon_chip(0x132, &chip));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Sec2, {}, &c) == NvFalconStatus::BadArgument);   // GP102 SEC2 needs the PTOP base
  NvFalconEngineSpec ptop;
  ptop.ptop_base = 0x087000;
  CHECK(nv_falcon_config(chip, NvFalconEngine::Sec2, ptop, &c) == NvFalconStatus::Ok && c.base == 0x087000 && !c.riscv && !c.retrigger);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Pmu, {}, &c) == NvFalconStatus::Ok && c.engine_reset && c.pmu_bind &&
        c.bind_state == NvFalconBindState::Register && c.debug_register == 0x10ac08);

  CHECK(nv_falcon_chip(0x124, &chip));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Pmu, {}, &c) == NvFalconStatus::Ok && !c.engine_reset && c.pmc_enable == 0x2000 &&
        c.bind_state == NvFalconBindState::Icd);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Sec2, ptop, &c) == NvFalconStatus::Unsupported);

  CHECK(nv_falcon_chip(0x0a3, &chip));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Pmu, {}, &c) == NvFalconStatus::Ok && c.reset_register == 0x22210 && c.pmc_enable == 0 &&
        c.scrub == NvFalconScrub::Legacy);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Ce, {}, &c) == NvFalconStatus::Ok && c.base == 0x104000 && c.pmc_enable == 0x00802000);
  NvFalconEngineSpec second;
  second.instance = 1;
  CHECK(nv_falcon_config(chip, NvFalconEngine::Ce, second, &c) == NvFalconStatus::BadArgument);   // GT215 has one copy engine
  CHECK(nv_falcon_config(chip, NvFalconEngine::Msvld, {}, &c) == NvFalconStatus::Ok && c.pmc_enable == 0x04008000 && c.base == 0x084000);

  CHECK(nv_falcon_chip(0x0c0, &chip));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Ce, second, &c) == NvFalconStatus::Ok && c.base == 0x105000 && c.pmc_enable == (1u << 7));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Mspdec, {}, &c) == NvFalconStatus::Ok && c.pmc_enable == (1u << 17));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Fecs, {}, &c) == NvFalconStatus::Ok && c.base == 0x409000);

  CHECK(nv_falcon_chip(0x098, &chip));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Sec, {}, &c) == NvFalconStatus::Ok && c.secret_v0 && c.version0 && c.base == 0x087000);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Pmu, {}, &c) == NvFalconStatus::Unsupported);

  CHECK(nv_falcon_chip(0x180, &chip));
  CHECK(nv_falcon_config(chip, NvFalconEngine::Fsp, {}, &c) == NvFalconStatus::Ok && c.base == 0x8f2000 && c.emem);
  CHECK(nv_falcon_config(chip, NvFalconEngine::Gsp, {}, &c) == NvFalconStatus::Unsupported);
}

void test_probe() {
  FakeNvFalcon::Options o;
  o.version = 6;
  o.security = 3;
  o.subversion = 1;
  o.imem_ports = 2;
  o.dmem_ports = 4;
  o.imem_bytes = 0x8000;
  o.dmem_bytes = 0x4000;
  Simple s(o);
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  CHECK(!falcon.probed());
  CHECK(falcon.imem_write(0, view(pattern(4, 0)), 0, false) == NvFalconStatus::NotProbed);
  CHECK(falcon.dma_load(NvFalconDmaLoad{}) == NvFalconStatus::NotProbed);
  CHECK(falcon.probe() == NvFalconStatus::Ok);
  const NvFalconCapabilities& caps = falcon.capabilities();
  CHECK(caps.version == 6 && caps.security_model == 3 && caps.subversion == 1 && caps.imem_ports == 2 && caps.dmem_ports == 4);
  CHECK(caps.imem_bytes == 0x8000 && caps.dmem_bytes == 0x4000 && caps.secret);

  // A falcon that fell off the bus, and one whose registers are priv-blocked.
  Simple dead;
  dead.gpu.bar.set_dead(true);
  NvFalcon lost(dead.gpu.bar, dead.gpu.time, dead.config);
  CHECK(lost.probe() == NvFalconStatus::DeviceLost && !lost.probed());
  Simple blocked;
  blocked.gpu.bar.define(blocked.config.base + 0x12c).on_read([](uint64_t) -> uint64_t { return 0xbadf5040; });
  NvFalcon priv(blocked.gpu.bar, blocked.gpu.time, blocked.config);
  CHECK(priv.probe() == NvFalconStatus::PrivBlocked);
  Simple blocked2;
  blocked2.gpu.bar.define(blocked2.config.base + 0x108).on_read([](uint64_t) -> uint64_t { return 0xbadf1201; });
  NvFalcon priv2(blocked2.gpu.bar, blocked2.gpu.time, blocked2.config);
  CHECK(priv2.probe() == NvFalconStatus::PrivBlocked);

  // Version 0: no HWCFG1; the SEC falcon has the secret.
  FakeNvGpu gpu(0x09800000);
  const NvFalconConfig sec = config_for(0x098, NvFalconEngine::Sec);
  FakeNvFalcon::Options v0;
  v0.base = sec.base;
  v0.no_hwcfg1 = true;
  v0.version = 0;
  v0.imem_bytes = 0x1000;
  v0.dmem_bytes = 0x800;
  FakeNvFalcon model(gpu, v0);
  NvFalcon falcon0(gpu.bar, gpu.time, sec);
  CHECK(falcon0.probe() == NvFalconStatus::Ok);
  CHECK(falcon0.capabilities().version == 0 && falcon0.capabilities().secret && falcon0.capabilities().imem_bytes == 0x1000);
  CHECK(gpu.bar.read_count(sec.base + 0x12c) == 0);   // HWCFG1 is not read on a version-0 chip
}

void test_reset_ga102() {
  Ga102Sec2 s;
  CHECK(s.falcon->in_reset());
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  const uint32_t base = s.config.base;
  CHECK(falcon.reset() == NvFalconStatus::Ok);
  CHECK(!s.falcon->in_reset() && !s.falcon->scrubbing());
  CHECK(no_violations(*s.falcon));
  CHECK(!s.falcon->riscv_selected());                     // the falcon core was selected
  CHECK(s.gpu.bar.peek(base + 0x084) == 0x17200000);      // RM = PMC_BOOT_0
  CHECK((s.gpu.bar.peek(0x200) & (1u << 22)) != 0);
  // The order of 7.1: core select, ITFEN, IRQMCLR, PMC off, engine reset pulse, then core select, PMC on, the MAILBOX0 dummy RMW, RM.
  using W = drivertest::RegisterModel::Write;
  CHECK(s.gpu.bar.wrote_in_order({W{base + 0x1000 + 0x668, 0}, W{base + 0x014, 0xffffffff}, W{base + 0x3c0, 1}, W{base + 0x3c0, 0},
                                  W{base + 0x040, 0}, W{base + 0x084, 0x17200000}}));
  CHECK(s.gpu.bar.read_count(base + 0x0f4) > 0);         // HWCFG2 read for reset_ready and scrubbing

  // The engine reset holds the core for 10 us.
  const uint64_t delayed = s.gpu.time.total_delay_us();
  CHECK(falcon.engine_reset() == NvFalconStatus::Ok);
  CHECK(s.gpu.time.total_delay_us() - delayed >= kEngineResetDelayUs);

  // reset_into_riscv: engine reset, then BCR_CTRL = 0x111.
  CHECK(falcon.reset_into_riscv() == NvFalconStatus::Ok);
  CHECK(s.gpu.bar.writes_to(base + 0x1000 + 0x668).back() == 0x111 && s.falcon->riscv_selected());
}

void test_reset_failures() {
  {
    // Scrubbing never ends: Timeout after 20 ms of HWCFG2 polling.
    FakeNvFalcon::Options o;
    o.scrub_us = 1'000'000;
    Ga102Sec2 s(o, true);
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    const uint64_t start = s.gpu.time.now_us();
    CHECK(falcon.reset() == NvFalconStatus::Timeout);
    CHECK(s.gpu.time.now_us() - start >= kScrubHwcfg2TimeoutUs);
  }
  {
    // reset_ready never sets: the wait gives up after 150 us and the reset goes on.
    FakeNvFalcon::Options o;
    o.reset_ready = false;
    Ga102Sec2 s(o, true);
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    CHECK(falcon.reset() == NvFalconStatus::Ok && !s.falcon->in_reset());
  }
  {
    // A locked BCR_CTRL: the falcon core cannot be selected.
    FakeNvFalcon::Options o;
    o.bcr_locked = true;
    Ga102Sec2 s(o, true);
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    CHECK(falcon.reset() == NvFalconStatus::PrivBlocked);
    CHECK(s.gpu.bar.writes_to(s.config.base + 0x014).empty());   // nothing after the failed select
  }
  {
    // BCR_CTRL never reports VALID.
    FakeNvFalcon::Options o;
    o.bcr_delay_us = 1'000'000;
    Ga102Sec2 s(o, true);
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    CHECK(falcon.select_falcon_core() == NvFalconStatus::Timeout);
  }
  {
    // The device is gone.
    Ga102Sec2 s;
    s.gpu.bar.set_dead(true);
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    CHECK(falcon.reset() == NvFalconStatus::DeviceLost);
  }
  {
    // reset_into_riscv on a falcon without the GA102 RISC-V layout.
    Simple s;
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    CHECK(falcon.reset_into_riscv() == NvFalconStatus::Unsupported);
  }
}

void test_reset_legacy_and_pmc() {
  {
    // GT215 PMU: the reset register 0x022210 bit 0, DMACTL scrubbing with the 2 s limit.
    FakeNvGpu gpu(0x0a300000);
    const NvFalconConfig pmu = config_for(0x0a3, NvFalconEngine::Pmu);
    FakeNvFalcon::Options o;
    o.base = pmu.base;
    o.reset_register = 0x022210;
    o.version = 3;
    FakeNvFalcon model(gpu, o);
    CHECK(model.in_reset());
    NvFalcon falcon(gpu.bar, gpu.time, pmu);
    CHECK(falcon.reset() == NvFalconStatus::Ok);
    CHECK(!model.in_reset() && no_violations(model));
    CHECK(gpu.bar.writes_to(0x022210) == (std::vector<uint64_t>{0, 1}));
    CHECK(gpu.bar.peek(pmu.base + 0x084) == 0x0a300000);
  }
  {
    // GM204 PMU: PMC_ENABLE bit 13 only.
    FakeNvGpu gpu(0x12400000);
    const NvFalconConfig pmu = config_for(0x124, NvFalconEngine::Pmu);
    FakeNvFalcon::Options o;
    o.base = pmu.base;
    o.pmc_mask = 0x2000;
    FakeNvFalcon model(gpu, o);
    NvFalcon falcon(gpu.bar, gpu.time, pmu);
    CHECK(falcon.reset() == NvFalconStatus::Ok && !model.in_reset() && model.resets() == 1);
    CHECK(gpu.bar.writes_to(pmu.base + 0x3c0).empty());   // no engine reset on GM20x
    CHECK(falcon.disable() == NvFalconStatus::Ok && model.in_reset());
    CHECK(falcon.enable() == NvFalconStatus::Ok && !model.in_reset() && model.resets() == 2);
    CHECK(no_violations(model));
  }
  {
    // A falcon without scrubbing (the version-0 SEC) is reset through its PMC bits.
    FakeNvGpu gpu(0x09800000);
    NvFalconEngineSpec spec;
    spec.enable_mask = 1u << 14;
    NvFalconChip chip;
    NvFalconConfig sec;
    CHECK(nv_falcon_chip(0x098, &chip) && nv_falcon_config(chip, NvFalconEngine::Sec, spec, &sec) == NvFalconStatus::Ok);
    FakeNvFalcon::Options o;
    o.base = sec.base;
    o.pmc_mask = spec.enable_mask;
    o.scrub = FakeNvFalcon::Scrub::None;
    o.no_hwcfg1 = true;
    o.version = 0;
    FakeNvFalcon model(gpu, o);
    NvFalcon falcon(gpu.bar, gpu.time, sec);
    CHECK(falcon.reset() == NvFalconStatus::Ok && !model.in_reset());
    CHECK(gpu.bar.read_count(sec.base + 0x10c) == 0);   // no scrubbing to wait for
  }
}

void test_imem_pio() {
  Simple s;
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  CHECK(falcon.probe() == NvFalconStatus::Ok);
  const auto code = pattern(300, 3);
  CHECK(falcon.imem_write(0x100, view(code), 0x41, true) == NvFalconStatus::Ok);
  CHECK(s.falcon->imem(0x100, 300) == code);
  const auto pad = s.falcon->imem(0x100 + 300, 512 - 300);
  bool zero = true;
  for (uint8_t b : pad) zero &= b == 0;
  CHECK(zero);
  CHECK(s.falcon->imem_tag(1) == 0x41 && s.falcon->imem_tag(2) == 0x42 && s.falcon->imem_tag(3) == -1);
  CHECK(s.falcon->imem_secure(1) && s.falcon->imem_secure(2));
  CHECK(s.gpu.bar.writes_to(s.config.base + 0x180).back() == (0x01000000u | 0x10000000u | 0x100));
  CHECK(s.gpu.bar.writes_to(s.config.base + 0x184).size() == 128);   // two whole blocks

  // A non-secure upload through port 0 of the second region, an empty upload, then the failures.
  CHECK(falcon.imem_write(0x400, view(pattern(4, 9)), 7, false) == NvFalconStatus::Ok && !s.falcon->imem_secure(4));
  CHECK(falcon.imem_write(0x400, ConstByteView(), 7, false) == NvFalconStatus::Ok);
  CHECK(falcon.imem_write(0x104, view(code), 0, false) == NvFalconStatus::BadArgument);
  CHECK(falcon.imem_write(0xff00, view(code), 0, false) == NvFalconStatus::OutOfRange);
  CHECK(falcon.imem_write(0x0, view(code), 0, false, 1) == NvFalconStatus::BadArgument);   // one IMEM port
  CHECK(falcon.imem_write(0x0, view(code), 0xffff, false) == NvFalconStatus::BadArgument);  // the second block's tag overflows
  CHECK(falcon.imem_write(0xffffff00u, view(code), 0, false) == NvFalconStatus::OutOfRange);
  CHECK(no_violations(*s.falcon));
}

void test_dmem_emem_pio() {
  Simple s;
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  CHECK(falcon.probe() == NvFalconStatus::Ok);
  // A trailing partial word is written zero-filled.
  const auto data = pattern(10, 0x20);
  s.falcon->fill_dmem(0x200, pattern(12, 0xee));
  CHECK(falcon.dmem_write(0x200, view(data)) == NvFalconStatus::Ok);
  auto stored = s.falcon->dmem(0x200, 12);
  CHECK(std::vector<uint8_t>(stored.begin(), stored.begin() + 10) == data && stored[10] == 0 && stored[11] == 0);
  // Read back a partial length: only the bytes asked for are stored.
  std::vector<uint8_t> back(10, 0x55);
  std::vector<uint8_t> guard(16, 0x55);
  CHECK(falcon.dmem_read(0x200, ByteView(back.data(), back.size())) == NvFalconStatus::Ok && back == data);
  CHECK(s.gpu.bar.writes_to(s.config.base + 0x1c0).back() == (0x02000000u | 0x200));
  CHECK(falcon.dmem_write(0x202, view(data)) == NvFalconStatus::BadArgument);
  CHECK(falcon.dmem_write(0xfffc, view(data)) == NvFalconStatus::OutOfRange);
  CHECK(falcon.dmem_write(0xfff8, view(pattern(8, 1))) == NvFalconStatus::Ok);    // exactly to the end
  CHECK(falcon.dmem_read(0xfffc, ByteView(guard.data(), 8)) == NvFalconStatus::OutOfRange);
  CHECK(falcon.dmem_write(0x0, view(data), 1) == NvFalconStatus::BadArgument);    // one DMEM port

  // EMEM through the DMEM address space.
  const auto message = pattern(22, 0x70);
  CHECK(falcon.dmem_write(kEmemAddress + 0x40, view(message)) == NvFalconStatus::Ok);
  stored = s.falcon->emem(0x40, 22);
  CHECK(stored == message);
  std::vector<uint8_t> emem_back(22, 0);
  CHECK(falcon.dmem_read(kEmemAddress + 0x40, ByteView(emem_back.data(), emem_back.size())) == NvFalconStatus::Ok && emem_back == message);
  CHECK(s.gpu.bar.writes_to(s.config.base + 0xac0).front() == (0x01000000u | 0x40));
  CHECK(falcon.dmem_write(kEmemAddress + 0xfffc, view(message)) == NvFalconStatus::OutOfRange);

  // Zero DMEM from an address to the end.
  CHECK(falcon.dmem_zero_from(0xff00) == NvFalconStatus::Ok);
  stored = s.falcon->dmem(0xff00, 0x100);
  bool zero = true;
  for (uint8_t b : stored) zero &= b == 0;
  CHECK(zero);
  CHECK(falcon.dmem_zero_from(0x10000) == NvFalconStatus::Ok);
  CHECK(falcon.dmem_zero_from(0x10004) == NvFalconStatus::OutOfRange);
  CHECK(falcon.dmem_zero_from(0x2) == NvFalconStatus::BadArgument);
  CHECK(no_violations(*s.falcon));

  // EMEM on a falcon that has none (a GT215 PMU).
  FakeNvGpu gpu(0x0a300000);
  const NvFalconConfig pmu = config_for(0x0a3, NvFalconEngine::Pmu);
  FakeNvFalcon::Options o;
  o.base = pmu.base;
  o.version = 3;
  FakeNvFalcon model(gpu, o);
  NvFalcon plain(gpu.bar, gpu.time, pmu);
  CHECK(plain.probe() == NvFalconStatus::Ok);
  CHECK(plain.dmem_write(kEmemAddress, view(message)) == NvFalconStatus::Unsupported);
  CHECK(plain.legacy_upload(true, view(message)) == NvFalconStatus::Unsupported);   // version 3 has the ports
}

void test_legacy_upload() {
  FakeNvGpu gpu(0x09800000);
  const NvFalconConfig sec = config_for(0x098, NvFalconEngine::Sec);
  FakeNvFalcon::Options o;
  o.base = sec.base;
  o.no_hwcfg1 = true;
  o.version = 0;
  o.imem_bytes = 0x800;
  o.dmem_bytes = 0x400;
  FakeNvFalcon model(gpu, o);
  NvFalcon falcon(gpu.bar, gpu.time, sec);
  CHECK(falcon.probe() == NvFalconStatus::Ok);
  const auto code = pattern(0x206, 1), data = pattern(0x40, 2);
  CHECK(falcon.legacy_upload(true, view(code)) == NvFalconStatus::Ok);
  CHECK(falcon.legacy_upload(false, view(data)) == NvFalconStatus::Ok);
  CHECK(model.imem(0, 0x206) == code && model.dmem(0, 0x40) == data);
  CHECK(gpu.bar.writes_to(sec.base + 0xff8) == (std::vector<uint64_t>{0x00100000, 0}));
  CHECK(falcon.legacy_upload(false, view(pattern(0x401, 0))) == NvFalconStatus::OutOfRange);
  CHECK(falcon.imem_write(0, view(code), 0, false) == NvFalconStatus::Unsupported);
  CHECK(no_violations(model));
}

void test_dma() {
  Simple s;
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  CHECK(falcon.probe() == NvFalconStatus::Ok);
  uint8_t* memory = static_cast<uint8_t*>(s.gpu.arena.allocate_dma(0x1000, 0x100));
  CHECK(memory != nullptr);
  if (!memory) return;
  const auto image = pattern(0x1000, 0x11);
  memcpy(memory, image.data(), image.size());
  const ConstByteView source(memory, 0x1000);
  falcon.enable_physical_dma(0, NvFalconDmaTarget::CoherentSystem);
  CHECK((s.gpu.bar.peek(s.config.base + 0x624) & 0x80) != 0 && s.gpu.bar.peek(s.config.base + 0x10c) == 0);
  CHECK((s.gpu.bar.peek(s.config.base + 0x600) & 0x10007) == 5);

  // 0x180 bytes of IMEM from source offset 0x300 to falcon address 0x200 with tag 0x100: two chunks.
  NvFalconDmaLoad load;
  load.source = source;
  load.source_offset = 0x300;
  load.bytes = 0x180;
  load.falcon_address = 0x200;
  load.tag = 0x100;
  load.imem = true;
  load.secure = true;
  CHECK(falcon.dma_load(load) == NvFalconStatus::Ok);
  CHECK(s.falcon->dma_chunks() == 2);
  CHECK(s.falcon->imem(0x200, 0x200) == std::vector<uint8_t>(image.begin() + 0x300, image.begin() + 0x500));
  CHECK(s.falcon->imem_tag(2) == 1 && s.falcon->imem_tag(3) == 2 && s.falcon->imem_secure(2));
  CHECK(s.gpu.bar.writes_to(s.config.base + 0x110).back() == ((reinterpret_cast<uint64_t>(memory) + 0x200) >> 8));
  CHECK(s.gpu.bar.writes_to(s.config.base + 0x118).back() == ((6u << 8) | 0x10 | 0x4));
  CHECK(!s.gpu.bar.writes_to(s.config.base + 0x128).empty());   // version 5: DMATRFBASE1

  // DMEM with the tag set.
  NvFalconDmaLoad data;
  data.source = source;
  data.bytes = 0x100;
  data.falcon_address = 0x800;
  data.set_dmtag = true;
  CHECK(falcon.dma_load(data) == NvFalconStatus::Ok);
  CHECK(s.falcon->dmem(0x800, 0x100) == std::vector<uint8_t>(image.begin(), image.begin() + 0x100) && s.falcon->dmem_tag(8) == 0);
  CHECK(s.gpu.bar.writes_to(s.config.base + 0x118).back() == ((6u << 8) | (1u << 16)));

  // The failures.
  NvFalconDmaLoad bad = load;
  bad.source_offset = 0xf00;   // 0x180 rounds to 0x200: past the source
  CHECK(falcon.dma_load(bad) == NvFalconStatus::BadArgument);
  bad = load;
  bad.falcon_address = 0x210;
  CHECK(falcon.dma_load(bad) == NvFalconStatus::BadArgument);
  bad = load;
  bad.falcon_address = 0xff00;
  CHECK(falcon.dma_load(bad) == NvFalconStatus::OutOfRange);
  bad = load;
  bad.tag = 0x80;
  CHECK(falcon.dma_load(bad) == NvFalconStatus::BadArgument);
  bad = load;
  bad.imem = false;            // a secure DMEM load
  CHECK(falcon.dma_load(bad) == NvFalconStatus::BadArgument);
  bad = load;
  bad.dma_index = 8;
  CHECK(falcon.dma_load(bad) == NvFalconStatus::BadArgument);
  bad = load;
  bad.bytes = 0;
  CHECK(falcon.dma_load(bad) == NvFalconStatus::Ok);
  CHECK(no_violations(*s.falcon));
  s.gpu.arena.deallocate(memory);
}

void test_dma_waits() {
  FakeNvFalcon::Options o;
  o.dma_full_reads = 3;
  o.version = 3;
  Simple s(o);
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  CHECK(falcon.probe() == NvFalconStatus::Ok);
  uint8_t* memory = static_cast<uint8_t*>(s.gpu.arena.allocate_dma(0x200, 0x100));
  if (!memory) {
    CHECK(false);
    return;
  }
  memset(memory, 0x5a, 0x200);
  falcon.enable_physical_dma();
  NvFalconDmaLoad load;
  load.source = ConstByteView(memory, 0x200);
  load.bytes = 0x200;
  load.imem = true;
  CHECK(falcon.dma_load(load) == NvFalconStatus::Ok && s.falcon->dma_chunks() == 2);
  CHECK(s.gpu.bar.writes_to(s.config.base + 0x128).empty());   // version 3: no DMATRFBASE1 (0x128 is UC_STATUS)
  s.gpu.arena.deallocate(memory);

  FakeNvFalcon::Options stuck;
  stuck.dma_stuck = true;
  Simple t(stuck);
  NvFalcon hung(t.gpu.bar, t.gpu.time, t.config);
  CHECK(hung.probe() == NvFalconStatus::Ok);
  memory = static_cast<uint8_t*>(t.gpu.arena.allocate_dma(0x100, 0x100));
  if (!memory) {
    CHECK(false);
    return;
  }
  hung.enable_physical_dma();
  NvFalconDmaLoad one;
  one.source = ConstByteView(memory, 0x100);
  one.bytes = 0x100;
  one.imem = true;
  const uint64_t start = t.gpu.time.now_us();
  CHECK(hung.dma_load(one) == NvFalconStatus::Timeout);
  CHECK(t.gpu.time.now_us() - start >= kDmaChunkTimeoutUs);
  t.gpu.arena.deallocate(memory);
}

void test_boot() {
  Simple s;
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  s.falcon->on_start = [](FakeNvFalcon& f) {
    f.gpu().time.at(500, [&f] { f.halt(0x00000000, 0x77); });
  };
  NvFalconBoot boot;
  boot.boot_vector = 0x1000;
  boot.irqsclr = 0x10;
  boot.check_mailbox0 = true;
  boot.expected_mailbox0 = 0;
  NvFalconBootResult result;
  CHECK(falcon.boot(boot, &result) == NvFalconStatus::Ok);
  CHECK(result.mailbox0 == 0 && result.mailbox1 == 0x77);
  CHECK(s.falcon->boot_vector_at_start() == 0x1000 && s.falcon->mailbox0_at_start() == kMailboxSentinel);
  CHECK(!s.falcon->started_through_alias());
  CHECK((s.falcon->irqstat() & 0x10) == 0);   // cleared by IRQSCLR

  // Explicit mailboxes, the alias register, and a mailbox that says the firmware failed.
  s.falcon->set_alias_locked(true);
  s.falcon->on_start = [](FakeNvFalcon& f) { f.halt(0xdead0001); };
  boot.has_mailbox0 = true;
  boot.mailbox0 = 0x1234;
  boot.has_mailbox1 = true;
  boot.mailbox1 = 0x5678;
  CHECK(falcon.boot(boot, &result) == NvFalconStatus::FirmwareError && result.mailbox0 == 0xdead0001);
  CHECK(s.falcon->started_through_alias() && s.falcon->mailbox0_at_start() == 0x1234 && s.falcon->mailbox1_at_start() == 0x5678);

  // nouveau's HS boot writes CPUCTL even with alias_en: the model counts that as a violation (assumption A5).
  boot.force_cpuctl = true;
  const uint32_t starts = s.falcon->starts();
  (void)falcon.boot(boot);   // (CPUCTL still says halted from the last run, so the wait itself ends at once)
  CHECK(s.falcon->starts() == starts);
  CHECK(s.falcon->violations().size() == 1);

  // An RTOS image: start and return.
  Simple r;
  NvFalcon rtos(r.gpu.bar, r.gpu.time, r.config);
  NvFalconBoot start;
  start.wait = false;
  const uint64_t before = r.gpu.time.now_us();
  CHECK(rtos.boot(start) == NvFalconStatus::Ok && r.falcon->starts() == 1 && r.gpu.time.now_us() == before);

  // Never halts: Timeout after the 2 s limit; and a dead device.
  Simple h;
  NvFalcon never(h.gpu.bar, h.gpu.time, h.config);
  NvFalconBoot wait;
  const uint64_t t0 = h.gpu.time.now_us();
  CHECK(never.boot(wait) == NvFalconStatus::Timeout && h.gpu.time.now_us() - t0 >= kHaltTimeoutUs);
  h.gpu.bar.set_dead(true);
  CHECK(never.boot(wait) == NvFalconStatus::DeviceLost);
}

void test_bind() {
  {
    // The generic sequence with the interrupt condition (SEC2/GSP).
    Simple s;
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    CHECK(falcon.bind_instance(NvFalconInstanceTarget::CoherentSystem, 0x12345000) == NvFalconStatus::Ok);
    CHECK(s.falcon->bound_instance() == ((1u << 30) | (2u << 28) | 0x12345));
    CHECK(s.falcon->bind_state() == 0 && no_violations(*s.falcon));
    CHECK((s.falcon->irqstat() & 0x8) == 0);
    CHECK(falcon.bind_instance(NvFalconInstanceTarget::Vram, 0x1001) == NvFalconStatus::BadArgument);
    CHECK(falcon.bind_instance(NvFalconInstanceTarget::Vram, uint64_t{1} << 41) == NvFalconStatus::BadArgument);
  }
  {
    // GM200 PMU: PMU_NEW_INSTBLK and the ICD state read.
    FakeNvGpu gpu(0x12400000);
    const NvFalconConfig pmu = config_for(0x124, NvFalconEngine::Pmu);
    FakeNvFalcon::Options o;
    o.base = pmu.base;
    o.fbif = pmu.fbif;
    o.pmu_bind = true;
    FakeNvFalcon model(gpu, o);
    NvFalcon falcon(gpu.bar, gpu.time, pmu);
    CHECK(falcon.bind_instance(NvFalconInstanceTarget::Vram, 0x40000) == NvFalconStatus::Ok);
    CHECK(model.bound_instance() == ((1u << 30) | 0x40));
    CHECK(gpu.bar.writes_to(pmu.base + 0x200).size() >= 2);   // ICD reads of the state
    CHECK(no_violations(model));
  }
  {
    // The bind never reaches state 5.
    FakeNvFalcon::Options o;
    o.bind_hangs = true;
    Simple s(o);
    NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
    CHECK(falcon.bind_instance(NvFalconInstanceTarget::Vram, 0x1000) == NvFalconStatus::Timeout);
    CHECK(s.gpu.bar.writes_to(s.config.base + 0x058).empty());   // no acknowledge
    s.gpu.bar.set_dead(true);
    CHECK(falcon.bind_instance(NvFalconInstanceTarget::Vram, 0x1000) == NvFalconStatus::DeviceLost);
  }
}

struct Recorder final : INvFalconInterruptHandler {
  int messages = 0, halts = 0;
  uint32_t other = 0, trace_count = 0, first_pc = 0;
  void on_message() override { ++messages; }
  void on_halt(const NvFalconTrace& trace) override {
    ++halts;
    trace_count = trace.count;
    first_pc = trace.count ? trace.pc[0] : 0;
  }
  void on_other(uint32_t bits) override { other |= bits; }
};

void test_interrupts() {
  Ga102Sec2 s;
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  CHECK(falcon.reset() == NvFalconStatus::Ok);
  falcon.set_interrupt_routing(0x50 | 0x20 | (0x20 << 16));   // SWGEN0, HALT to the host; EXTERR to the host's non-stall line
  falcon.enable_interrupts(0x70);
  CHECK(s.falcon->irqmask() == 0x70);
  CHECK(falcon.interrupt_pending() == 0);
  s.falcon->raise(0x40 | 0x10 | 0x20 | 0x01);
  CHECK(falcon.interrupt_pending() == 0x50);
  s.falcon->set_trace({0x1234, 0x1238, 0x1240});
  Recorder recorder;
  CHECK(falcon.service_interrupts(recorder) == 0x50);
  CHECK(recorder.messages == 1 && recorder.halts == 1 && recorder.other == 0 && recorder.trace_count == 3 && recorder.first_pc == 0x1234);
  CHECK((s.falcon->irqstat() & 0x50) == 0 && (s.falcon->irqstat() & 0x21) == 0x21);
  CHECK(s.falcon->retriggers() == 1);
  CHECK(falcon.service_interrupts(recorder) == 0 && s.falcon->retriggers() == 1);

  // A cause other than SWGEN0/HALT routed to the host.
  falcon.set_interrupt_routing(0x01);
  CHECK(falcon.service_interrupts(recorder) == 0x01 && recorder.other == 0x01 && (s.falcon->irqstat() & 0x01) == 0);

  // RISC-V active: RISCV_IRQMASK & RISCV_IRQDEST (GA102 layout) decide.
  s.falcon->set_riscv_active(true);
  CHECK(falcon.riscv_active());
  s.falcon->raise(0x40);
  s.gpu.bar.poke(s.config.base + 0x1000 + 0x528, 0x40);
  s.gpu.bar.poke(s.config.base + 0x1000 + 0x52c, 0x00);
  CHECK(falcon.interrupt_pending() == 0);
  s.gpu.bar.poke(s.config.base + 0x1000 + 0x52c, 0x40);
  CHECK(falcon.interrupt_pending() == 0x40);
  s.falcon->set_riscv_active(false);

  // The GA102 SEC2 vector: the low byte of falcon + 0x3e0.
  uint8_t vector = 0;
  s.gpu.bar.poke(s.config.base + 0x3e0, 0x1a5);
  CHECK(falcon.interrupt_vector(&vector) == NvFalconStatus::Ok && vector == 0xa5);
  CHECK(falcon.interrupt_vector(nullptr) == NvFalconStatus::BadArgument);
  s.gpu.bar.poke(s.config.base + 0x3e0, 0xbadf4100);
  CHECK(falcon.interrupt_vector(&vector) == NvFalconStatus::PrivBlocked);

  // A dead device is no interrupt of ours.
  s.gpu.bar.set_dead(true);
  CHECK(falcon.interrupt_pending() == 0 && falcon.service_interrupts(recorder) == 0);

  // Before GA100 no retrigger.
  Simple t;
  NvFalcon old(t.gpu.bar, t.gpu.time, t.config);
  old.set_interrupt_routing(0x40);
  t.falcon->raise(0x40);
  Recorder r2;
  CHECK(old.service_interrupts(r2) == 0x40 && r2.messages == 1 && t.falcon->retriggers() == 0);
  CHECK(old.interrupt_vector(&vector) == NvFalconStatus::Unsupported);
  // A GSP whose registers are still priv-blocked (0xbadf41xx) reports nothing.
  t.gpu.bar.define(t.config.base + 0x008).on_read([](uint64_t) -> uint64_t { return 0xbadf4100; });
  CHECK(old.interrupt_pending() == 0);

  // TU102 layout of the RISC-V registers.
  FakeNvGpu gpu(0x16200000);
  const NvFalconConfig gsp = config_for(0x162, NvFalconEngine::Gsp);
  FakeNvFalcon::Options o;
  o.base = gsp.base;
  o.falcon2 = gsp.falcon2;
  FakeNvFalcon model(gpu, o);
  NvFalcon tu(gpu.bar, gpu.time, gsp);
  model.set_riscv_active(true);
  model.raise(0x10);
  gpu.bar.poke(gsp.base + gsp.falcon2 + 0x2b4, 0x10);
  gpu.bar.poke(gsp.base + gsp.falcon2 + 0x2b8, 0x10);
  CHECK(tu.riscv_active() && tu.interrupt_pending() == 0x10);
}

void test_debug_registers() {
  Ga102Sec2 s;
  NvFalcon falcon(s.gpu.bar, s.gpu.time, s.config);
  CHECK(!falcon.debug_mode());
  s.gpu.bar.poke(s.config.debug_register, 1u << 20);
  CHECK(falcon.debug_mode());
  s.gpu.bar.poke(s.config.debug_register, 0xbadf1100);
  CHECK(!falcon.debug_mode());

  // EXCI: pc 0x1abcd, cause 0x15 (BROM_CALL_INS), pc high 2; the field positions come from the generated table.
  const uint32_t exci = reg::kExci_Expc.place(0x1abcd) | reg::kExci_Excause.place(0x15) | reg::kExci_ExpcHigh.place(2);
  s.gpu.bar.poke(s.config.base + reg::kExci, exci);
  const NvFalconException e = falcon.read_exception();
  CHECK(e.pc == (0x1abcdu | (2u << 20)) && e.cause == 0x15);
  CHECK(strcmp(nv_falcon_exception_name(e.cause), "BROM_CALL_INS") == 0 && strcmp(nv_falcon_exception_name(0x7f), "unknown") == 0);

  CHECK(!falcon.read_external_error(false).valid);
  s.gpu.bar.poke(s.config.base + reg::kExterraddr, 0x00840000);
  s.gpu.bar.poke(s.config.base + reg::kExterrstat, reg::kExterrstat_Valid.mask() | reg::kExterrstat_Stat.place(1) | 0x2040);
  const NvFalconExternalError x = falcon.read_external_error(true);
  CHECK(x.valid && x.address == 0x00840000 && x.status == 1 && x.pc == 0x2040);
  CHECK(s.gpu.bar.peek(s.config.base + reg::kExterrstat) == 0);

  // The trace with no entries, and on a dead device.
  NvFalconTrace trace;
  falcon.read_trace(&trace);
  CHECK(trace.count == 0);
  s.falcon->set_trace({1, 2});
  falcon.read_trace(&trace);
  CHECK(trace.count == 2 && trace.pc[1] == 2);
  falcon.read_trace(nullptr);
  s.gpu.bar.set_dead(true);
  falcon.read_trace(&trace);
  CHECK(trace.count == 0);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_chip_table();
  test_engine_configs();
  test_probe();
  test_reset_ga102();
  test_reset_failures();
  test_reset_legacy_and_pmc();
  test_imem_pio();
  test_dmem_emem_pio();
  test_legacy_upload();
  test_dma();
  test_dma_waits();
  test_boot();
  test_bind();
  test_interrupts();
  test_debug_registers();
  if (g_failed) {
    printf("NvFalconCoreTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconCoreTest: all passed\n");
  return 0;
}
