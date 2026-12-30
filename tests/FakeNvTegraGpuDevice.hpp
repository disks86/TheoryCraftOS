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

// Host tests only: a board around the whole Tegra K1/X1/X2 integrated GPU (docs/Hardware/Nvidia/Tegra.md 4.4, 7.7, 7.8, 8.5, 9.4, 11.4, 14.3),
// assembled from the part models the other GPU tests use, each written from the documents:
//
// - BAR0 is one window over two models: the power and clock registers of FakeNvTegraGpu.hpp (PMC_BOOT_0, the GPCPLL block 0x137000-0x137fff,
//   0x132800-0x1328ff, the PMU idle counters 0x10a504-0x10a5ff, 0x10a8a0-0x10a8bf, 0x10a9e8-0x10a9ef, 0x10aa34, 0x020160, 0x021944/8), and the
//   register model of FakeNvFalcon.hpp's FakeNvGpu for everything else, which FakeNvTegraGr.hpp (GR, FECS and GPCCS with their firmware) and, on
//   GM20B and GP10B, a PMU falcon with its RTOS (FakeNvFalcon.hpp, FakeNvFalconRtos.hpp) and a played HS ACR run on.
// - The devicetree node of 4.4 with the "stall" line, the resource control, a PMC holding the 3D partition clamped, the SoC fuses; the clock model
//   answers only while "gpu" runs, its reset is released and the partition is unclamped (or the power domain is on), as FakeNvTegraGpuBoard.hpp.
// - The firmware: the gr netlist files (two nonctx registers, one ctx register, three bundles, two methods) and the falcon images the boot mode
//   loads; on GM20B and GP10B the ACR files of NvTegraAcrTest (Falcon.md 8.1 to 8.3), made up.
//
// Assumptions of this board (besides those of the part models):
//   B1. The priv ring command register 0x12004c reads 0 one read after a command (the ring answers at once).
//   B2. The MMU's invalidate queue always has room and is empty (0x100c80 bits 23:16 and 15 read set).
//   B3. The L2 invalidate and flush (0x070004, 0x070010) finish one read after they are started (bits 1:0 clear).
//   B4. The HS ACR succeeds unless `hs_result` is set; it does not move the WPR.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeInterruptLines.hpp"
#include "FakeNvFalcon.hpp"
#include "FakeNvFalconRtos.hpp"
#include "FakeNvTegraGpu.hpp"
#include "FakeNvTegraGpuBoard.hpp"
#include "FakeNvTegraGr.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraGrNetlist.hpp"

namespace drivertest {

namespace tegra_gpu {

using Bytes = std::vector<uint8_t>;
using Chip = hardware::nv_tegra::NvTegraGpuChip;

inline uint32_t le32(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
inline void put32(Bytes& b, size_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4, 0);
  for (uint32_t i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}
inline void push32(Bytes& b, uint32_t v) { put32(b, b.size(), v); }

// --- The ACR's files (Falcon.md 8.1 to 8.3), as NvTegraAcrTest makes them.
inline Bytes bootloader_file(uint32_t start_tag, uint32_t code_bytes, uint8_t seed) {
  Bytes f(0x40 + code_bytes, 0);
  put32(f, 0x00, hardware::nv_falcon::kBinMagicIndirect);
  put32(f, 0x04, 1);
  put32(f, 0x08, static_cast<uint32_t>(f.size()));
  put32(f, 0x0c, 0x20);
  put32(f, 0x10, 0x40);
  put32(f, 0x14, code_bytes);
  put32(f, 0x20, start_tag);
  put32(f, 0x2c, code_bytes);
  for (uint32_t i = 0; i < code_bytes; ++i) f[0x40 + i] = static_cast<uint8_t>(seed + i);
  return f;
}
inline Bytes hs_file() {
  Bytes f(0x900, 0);
  put32(f, 0x00, hardware::nv_falcon::kBinMagicIndirect);
  put32(f, 0x04, 1);
  put32(f, 0x08, 0x900);
  put32(f, 0x0c, 0x20);
  put32(f, 0x10, 0x100);
  put32(f, 0x14, 0x800);
  put32(f, 0x20, 0x80), put32(f, 0x24, 0x10);
  put32(f, 0x28, 0x90), put32(f, 0x2c, 0x10);
  put32(f, 0x30, 0xa0), put32(f, 0x34, 0xa4);
  put32(f, 0x38, 0x40), put32(f, 0x3c, 0x24);
  put32(f, 0x40, 0), put32(f, 0x44, 0x100), put32(f, 0x48, 0x400), put32(f, 0x4c, 0x300), put32(f, 0x50, 2);
  put32(f, 0x54, 0x100), put32(f, 0x58, 0x700), put32(f, 0x5c, 0x200), put32(f, 0x60, 0x100);
  for (uint32_t i = 0; i < 0x10; ++i) f[0x80 + i] = 0xd0, f[0x90 + i] = 0xa0;
  put32(f, 0xa0, 0x410), put32(f, 0xa4, 0);
  for (uint32_t i = 0x100; i < 0x900; ++i) f[i] = 0x01;
  return f;
}
inline Bytes signature_file(uint32_t falcon_id, uint8_t seed) {
  Bytes s(76, 0);
  for (uint32_t i = 0; i < 0x20; ++i) s[i] = static_cast<uint8_t>(seed + i);
  s[0x40] = 1;
  s[0x48] = static_cast<uint8_t>(falcon_id);
  return s;
}
inline Bytes pmu_desc() {
  Bytes d(652, 0);
  put32(d, 0x00, 652);
  put32(d, 0x04, 0x1100);
  put32(d, 0x50, 0), put32(d, 0x54, 0xe0), put32(d, 0x58, 0xfd00), put32(d, 0x5c, 0xfd00);
  put32(d, 0x60, 0x100), put32(d, 0x64, 0x1000), put32(d, 0x68, 0), put32(d, 0x6c, 0x40), put32(d, 0x70, 0);
  put32(d, 0x74, 0), put32(d, 0x78, 0x7f0), put32(d, 0x7c, 0x800), put32(d, 0x80, 0x3f8);
  return d;
}
inline Bytes pattern(size_t n, uint8_t seed) {
  Bytes b(n);
  for (size_t i = 0; i < n; ++i) b[i] = static_cast<uint8_t>(seed + i * 3);
  return b;
}

// Every file a GPU of `chip` reads with this boot mode.
class Files final : public hardware::driver::IFirmwareSource {
 public:
  Files(Chip chip, bool secure) {
    using hardware::nv_tegra::NvTegraGrFile;
    const auto add = [&](NvTegraGrFile file, Bytes bytes) {
      FixedString<64> name;
      if (hardware::nv_tegra::nv_tegra_gr_file_name(chip, file, &name)) map[name.c_str()] = std::move(bytes);
    };
    Bytes nonctx, ctx, bundles, methods;
    push32(nonctx, 0x400500), push32(nonctx, 0x0), push32(nonctx, 0x405900), push32(nonctx, 0xabc);
    push32(ctx, 0x418800), push32(ctx, 0), push32(ctx, 0x1234);
    push32(bundles, 0x1000), push32(bundles, 0x7);
    push32(bundles, 0xe100), push32(bundles, 0x7);
    push32(bundles, 0x1004), push32(bundles, 0x9);
    const uint32_t cls = chip == Chip::Gk20a ? 0xa297 : chip == Chip::Gm20b ? 0xb197 : 0xc097;
    push32(methods, 0x02040000 | cls), push32(methods, 0x5);
    push32(methods, 0x00010000 | cls), push32(methods, 0x5);
    add(NvTegraGrFile::SwNonctx, nonctx);
    add(NvTegraGrFile::SwCtx, ctx);
    add(NvTegraGrFile::SwBundleInit, bundles);
    add(NvTegraGrFile::SwMethodInit, methods);
    if (!secure) {
      add(NvTegraGrFile::FecsInst, Bytes(0x200, 0x11));
      add(NvTegraGrFile::FecsData, Bytes(0x100, 0x22));
    }
    if (chip != Chip::Gp10b) {
      add(NvTegraGrFile::GpccsInst, Bytes(0x100, 0x33));
      add(NvTegraGrFile::GpccsData, Bytes(0x100, 0x44));
    }
    if (secure) {
      using namespace hardware::nv_falcon;
      const std::string d = chip == Chip::Gm20b ? "nvidia/gm20b/" : "nvidia/gp10b/";
      map[d + "acr/bl.bin"] = bootloader_file(0xfd, 0x100, 0x5a);
      map[d + "acr/ucode_load.bin"] = hs_file();
      map[d + "pmu/desc.bin"] = pmu_desc();
      map[d + "pmu/image.bin"] = pattern(0x1100, 0x30);
      map[d + "pmu/sig.bin"] = signature_file(kLsfPmu, 0x10);
      map[d + "gr/fecs_bl.bin"] = bootloader_file(0x7e, 0xe0, 0x40);
      map[d + "gr/fecs_inst.bin"] = pattern(0x1800, 0x41);
      map[d + "gr/fecs_data.bin"] = pattern(0x400, 0x42);
      map[d + "gr/fecs_sig.bin"] = signature_file(kLsfFecs, 0x20);
      if (chip == Chip::Gp10b) {
        map[d + "gr/gpccs_bl.bin"] = bootloader_file(0x3e, 0xe0, 0x50);
        map[d + "gr/gpccs_inst.bin"] = pattern(0x800, 0x51);
        map[d + "gr/gpccs_data.bin"] = pattern(0x200, 0x52);
        map[d + "gr/gpccs_sig.bin"] = signature_file(kLsfGpccs, 0x30);
      }
    }
  }
  bool read(StringView name, ByteBuffer& out) override {
    ++reads;
    const auto found = map.find(std::string(name.data(), name.size()));
    if (found == map.end()) return false;
    out.clear();
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
  std::map<std::string, Bytes> map;
  uint32_t reads = 0;
};

// BAR0: the power and clock registers to FakeNvTegraGpu, the rest to FakeNvGpu's register model.
class RoutedBar final : public hardware::driver::IRegisterSpace {
 public:
  RoutedBar(FakeNvTegraGpu& clocks, RegisterModel& rest) : clocks_(clocks), rest_(rest) {}
  uint64_t length() const override { return 0x1000000; }
  uint64_t read(uint64_t offset, uint8_t bytes) override { return clocked(offset) ? clocks_.read(offset, bytes) : rest_.read(offset, bytes); }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    if (clocked(offset)) clocks_.write(offset, bytes, value);
    else rest_.write(offset, bytes, value);
  }
  static bool clocked(uint64_t o) {
    return o == 0 || (o >= 0x137000 && o < 0x138000) || (o >= 0x132800 && o < 0x132900) || (o >= 0x10a504 && o < 0x10a600) ||
           (o >= 0x10a8a0 && o < 0x10a8c0) || (o >= 0x10a9e8 && o < 0x10a9f0) || o == 0x10aa34 || o == 0x020160 || o == 0x021944 || o == 0x021948;
  }

 private:
  FakeNvTegraGpu& clocks_;
  RegisterModel& rest_;
};

class Spaces final : public hardware::driver::IRegisterSpaceSource {
 public:
  Spaces(uint64_t base, hardware::driver::IRegisterSpace& bar) : base_(base), bar_(bar) {}
  hardware::driver::IRegisterSpace* open(uint64_t physical, uint64_t bytes) override {
    ++opens;
    return physical == base_ && bytes <= bar_.length() ? &bar_ : nullptr;
  }
  uint32_t opens = 0;

 private:
  uint64_t base_;
  hardware::driver::IRegisterSpace& bar_;
};

inline uint32_t chipset_of(Chip chip) { return chip == Chip::Gk20a ? 0xea : chip == Chip::Gm20b ? 0x12b : 0x13b; }

inline FakeNvTegraGr::Topology two_tpcs() {
  FakeNvTegraGr::Topology t;
  t.tpcs[0] = 2;
  t.ppc_masks[0] = 3;
  return t;
}

}  // namespace tegra_gpu

struct NvTegraGpuDeviceBoard {
  using Chip = tegra_gpu::Chip;
  using Kind = hardware::driver::PlatformReferenceKind;
  static constexpr uint64_t kBar0 = 0x57000000;
  static constexpr uint32_t kStallLine = 0x9d;

  NvTegraGpuDeviceBoard(Chip c, bool secure_boot = true)
      : chip(c),
        secure(c == Chip::Gp10b || (c == Chip::Gm20b && secure_boot)),
        gpu(tegra_gpu::chipset_of(c) << 20, &log),
        clocks(&log, NvTegraGpuBoard::boot0_of(c), c == Chip::Gm20b),
        gr(gpu, c == Chip::Gk20a, tegra_gpu::two_tpcs()),
        bar(clocks, gpu.bar),
        spaces(kBar0, bar),
        files(c, secure) {
    const hardware::nv_tegra::NvTegraGpuChipInfo& info = hardware::nv_tegra::gpu_chip(c);
    node = FakePlatformBus::make("gpu@57000000", info.compatible);
    FakePlatformBus::add_range(node, "", kBar0, 0x1000000);
    FakePlatformBus::add_range(node, "", 0x58000000, 0x1000000);
    FakePlatformBus::add_interrupt(node, "stall", kStallLine);
    FakePlatformBus::add_interrupt(node, "nonstall", kStallLine + 1);
    FakePlatformBus::add_reference(node, Kind::Clock, "gpu", 1, {184});
    FakePlatformBus::add_reference(node, Kind::Clock, "pwr", 1, {263});
    if (info.has_ref_clock) FakePlatformBus::add_reference(node, Kind::Clock, "ref", 1, {300});
    FakePlatformBus::add_reference(node, Kind::Reset, "gpu", 1, {184});
    if (info.has_vdd) FakePlatformBus::add_reference(node, Kind::Supply, "vdd", 2);
    if (c == Chip::Gp10b) FakePlatformBus::add_reference(node, Kind::PowerDomain, "", 3, {1});
    resources.set_rate(node, "gpu", c == Chip::Gp10b ? 1300500000 : 38400000);
    resources.observer = [this](const char*, const hardware::driver::PlatformDevice&, const std::string&) { update(); };
    pmc.observer = [this] { update(); };

    // B1: the ring answers at once; B2: the invalidate queue is always ready; B3: the L2 operations end at once.
    gpu.bar.define(0x12004c).self_clearing(0x3f, 1);
    gpu.bar.define(0x100c80).on_read([](uint64_t v) -> uint64_t { return v | 0x00ff8000u; });
    gpu.bar.define(0x070004).self_clearing(0x3, 1);   // B3
    gpu.bar.define(0x070010).self_clearing(0x3, 1);
    if (secure) set_up_pmu();
  }

  // Called under the resource control's lock: reads its state directly.
  void update() {
    const bool unclamped = node.reference_count_of(Kind::PowerDomain) ? resources.powered(node) : !pmc.clamped;
    clocks.set_powered(resources.enable_count(node, "gpu") > 0 && !resources.in_reset(node, "gpu") && unclamped);
  }

  hardware::nv_tegra::NvTegraGpuDevice::Config config() {
    hardware::nv_tegra::NvTegraGpuDevice::Config c;
    c.device = &node;
    c.bar0 = &bar;
    c.resources = &resources;
    c.time = &gpu.time;
    c.interrupts = &lines;
    c.firmware = &files;
    c.fuses = &fuses;
    c.pmc = &pmc;
    c.secure_boot = secure;
    c.scaling_thread = false;
    return c;
  }

  hardware::driver::DriverServices services() {
    hardware::driver::DriverServices s;
    s.allocator = &gpu.arena;
    s.register_spaces = &spaces;
    s.time = &gpu.time;
    s.interrupts = &lines;
    s.resources = &resources;
    s.firmware = &files;
    return s;
  }

  std::vector<std::string> violations() const {
    std::vector<std::string> all = gr.violations();
    all.insert(all.end(), clocks.violations.begin(), clocks.violations.end());
    for (const std::string& v : gpu.bar.violations()) all.push_back(v);
    return all;
  }
  bool clean() const {
    const std::vector<std::string> list = violations();
    for (const std::string& v : list) printf("  violation: %s\n", v.c_str());
    return list.empty();
  }
  uint32_t reg(uint32_t offset) const { return static_cast<uint32_t>(gpu.bar.peek(offset)); }

  // The PMU of GM20B and GP10B, its RTOS and the HS ACR's run (as NvTegraAcrTest).
  void set_up_pmu() {
    using namespace hardware::nv_falcon;
    NvFalconChip fc;
    (void)nv_falcon_chip(tegra_gpu::chipset_of(chip), &fc);
    NvFalconConfig config;
    (void)nv_falcon_config(fc, NvFalconEngine::Pmu, {}, &config);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.pmc_mask = config.pmc_enable;
    o.engine_reset = config.engine_reset;
    o.pmu_bind = config.pmu_bind;
    o.fbif = config.fbif;
    o.imem_bytes = 0x10000;
    o.dmem_bytes = 0x4000;
    pmu = std::make_unique<FakeNvFalcon>(gpu, o);
    FakeNvFalconRtos::Options f;
    f.kind = FakeNvFalconRtos::Kind::Pmu;
    f.base = config.base;
    f.command_head = 0x4a0, f.command_tail = 0x4b0, f.command_stride = 4, f.message_head = 0x4c8, f.message_tail = 0x4cc;
    f.command = {0x1000, 0x100, 0};
    f.command_low = {0x1100, 0x80, 1};
    f.message = {0x1800, 0x100, 0};
    rtos = std::make_unique<FakeNvFalconRtos>(gpu, *pmu, f);
    rtos_start = pmu->on_start;
    pmu->on_start = [this](FakeNvFalcon& m) {
      // Each boot starts the PMU twice: first the HS ACR, then the LS RTOS.
      if (hs_next) {
        hs_next = false;
        ++hs_runs;
        m.halt(hs_result);
        return;
      }
      hs_next = true;
      ++rtos_starts;
      rtos_start(m);
    };
    rtos->on_command = [this](const tegra_gpu::Bytes& cmd) {
      ++acr_commands;
      tegra_gpu::Bytes r(12, 0);
      r[0] = 0x0a;
      r[4] = cmd[4];
      if (cmd[4] == 0x01 || cmd[4] == 0x03) tegra_gpu::put32(r, 8, cmd.size() >= 0x10 ? tegra_gpu::le32(cmd.data() + 0x0c) : 0);
      return r;
    };
    gpu.bar.define(reg::kWprQuery).on_write([this](uint64_t v) {
      if (v == 2) gpu.bar.poke(reg::kWprQuery, static_cast<uint32_t>(wpr_start >> 8) | 0x2);
      if (v == 3) gpu.bar.poke(reg::kWprQuery, static_cast<uint32_t>((wpr_end - 0x20000) >> 8) | 0x3);
    });
  }

  Chip chip;
  bool secure;
  EventLog log;
  FakeNvGpu gpu;
  FakeNvTegraGpu clocks;
  FakeNvTegraGr gr;
  tegra_gpu::RoutedBar bar;
  tegra_gpu::Spaces spaces;
  tegra_gpu::Files files;
  FakeResourceControl resources{log};
  FakeNvTegraPmc pmc{&log};
  FakeNvTegraFuses fuses;
  FakeInterruptLines lines;
  hardware::driver::PlatformDevice node;
  std::unique_ptr<FakeNvFalcon> pmu;
  std::unique_ptr<FakeNvFalconRtos> rtos;
  std::function<void(FakeNvFalcon&)> rtos_start;
  bool hs_next = true;
  uint32_t hs_result = 0, hs_runs = 0, rtos_starts = 0, acr_commands = 0;
  uint64_t wpr_start = 0x80000000ull, wpr_end = 0x80100000ull;
};

}  // namespace drivertest
