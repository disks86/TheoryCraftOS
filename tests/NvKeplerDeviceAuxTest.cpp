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

// The PMU and the video falcons inside the device bring-up (docs/Hardware/Nvidia/NVE0Kepler.md 7.9, 8.3, 8.4, 14.1, 15.8) on the board
// model of NvKeplerDeviceTest with the falcon models of FakeNvKeplerFalcon.hpp: with a PMU program and NVIDIA's video firmware every
// falcon is started after PGRAPH and its PMC bits (24, and PTOP's video bits) are enabled in INTR_MASK; a PMU message and a video
// interrupt are serviced by poll(); MEMX runs on the device's PMU; without a program or firmware the falcons stay off, their bits stay
// masked and the device runs; a PMU that does not boot leaves the device running with pmu_status() saying why; stop() shuts every falcon
// down and clears its bits; suspend stops them and resume boots them again.
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvKeplerCheck.hpp"
#include "FakeNvKeplerFalcon.hpp"
#include "FakeNvKeplerFecs.hpp"
#include "FakeNvKeplerPtop.hpp"
#include "FakeNvKeplerVram.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerDevice.hpp"

using namespace hardware::nv_kepler;
namespace fal = hardware::nv_falcon;
using drivertest::DmaArena;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using hardware::driver::MemoryFirmwareSource;
using nvktest::FakeNvKeplerFalcon;
using nvktest::FakeNvKeplerFecs;
using nvktest::FakeNvKeplerPmuFirmware;
using nvktest::FakeNvKeplerVram;

namespace {

constexpr uint64_t kMiB = 0x100000;
constexpr uint32_t kPmcBefore = 0x0000110f;
constexpr uint32_t kPmu = 0x10a000;
// kepler_board(): MSVLD interrupt bit 15, MSPDEC 17, MSPPP 1.
constexpr uint32_t kVideoBits = (1u << 15) | (1u << 17) | (1u << 1);

std::vector<uint8_t> image(uint32_t bytes, uint8_t seed) {
  std::vector<uint8_t> out(bytes);
  for (uint32_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(i * 5 + seed);
  return out;
}

struct Board {
  explicit Board(uint16_t chipset)
      : chip(nvktest::chip(chipset)), bar0("bar0", nvktest::kBar0Bytes), vram(bar0, 128 * kMiB, 64 * kMiB), fecs(bar0, vram, chip.mc_unk260),
        pmu_falcon(bar0, kPmu, 0x8000, 0x8000, 4, 0, 0x2000), pmu_program(pmu_falcon, bar0),
        msvld(bar0, 0x084000, 0x4000, 0x1000, 4, 0, 0), mspdec(bar0, 0x085000, 0x4000, 0x1000, 4, 0, 0),
        msppp(bar0, 0x086000, 0x4000, 0x1000, 4, 0, 0), code(image(0x800, 1)), data(image(0x200, 2)), video_code(image(0x400, 3)),
        video_data(image(0x100, 4)), pmu_code(image(0x600, 5)), pmu_data(image(0x100, 6)) {
    bar0.poke(0x000000, (uint32_t{chipset} << 20) | 0xa1);
    bar0.poke(0x101000, 0x00400000);
    bar0.poke(0x02240c, 0x2);
    bar0.define(0x6013d4).width(1);
    bar0.define(0x6013d5).width(1);
    bar0.poke(0x000200, kPmcBefore);
    bar0.poke(0x100c80, 0x00ff8000u);
    bar0.define(0x000204).read_only(~uint64_t{0x7});
    nvktest::write_ptop(bar0, nvktest::kepler_board());
    bar0.poke(0x022438, 2);
    bar0.poke(0x02243c, 2);
    bar0.poke(0x022554, 0);
    bar0.poke(0x11020c, 64);
    bar0.poke(0x11120c, 64);
    bar0.poke(0x17e8dc, 0x20000000);
    const bool two = chip.ppc_per_gpc == 2;
    bar0.poke(0x409604, (2u << 16) | 2u);
    for (uint32_t g = 0; g < 2; ++g) {
      bar0.poke(0x500000 + g * 0x8000 + 0x2608, 2);
      bar0.poke(0x500000 + g * 0x8000 + 0x0c30, two ? 0x1 : 0x3);
      if (two) bar0.poke(0x500000 + g * 0x8000 + 0x0c34, 0x2);
    }
    bar0.define(0x404170).on_write([this](uint64_t v) { bar0.poke(0x404170, v & ~uint64_t{0x10}); });
    bar0.poke(0x021100 + 0x1a8, 1);
    bar0.poke(0x020400, 47);
    bar0.poke(kPmu + 0x01c, 0x001000f8);   // the program's routing: bits 3, 5-7 to the host
    vram.bar2_bytes = 16 * kMiB;
    prefixed = std::string("nouveau/") + chip.firmware_prefix + "_fuc409c";
    const std::string nv = std::string("nouveau/") + chip.firmware_prefix;
    names = {nv + "_fuc084c", nv + "_fuc084d", nv + "_fuc085c", nv + "_fuc085d", nv + "_fuc086c", nv + "_fuc086d"};
    images.push_back({::StringView(prefixed.c_str()), ConstByteView(code.data(), code.size())});
    images.push_back({"nouveau/fuc409d", ConstByteView(data.data(), data.size())});
    images.push_back({"nouveau/fuc41ac", ConstByteView(code.data(), code.size())});
    images.push_back({"nouveau/fuc41ad", ConstByteView(data.data(), data.size())});
    for (uint32_t i = 0; i < names.size(); ++i) {
      const std::vector<uint8_t>& v = (i & 1) ? video_data : video_code;
      images.push_back({::StringView(names[i].c_str()), ConstByteView(v.data(), v.size())});
    }
  }
  NvKeplerDeviceConfig config(hardware::driver::IFirmwareSource* source, bool with_pmu) {
    NvKeplerDeviceConfig c;
    c.allocator = &arena;
    c.bar0 = &bar0;
    c.time = &time;
    c.windows = &vram;
    c.firmware = source;
    c.bar1_bytes = 64 * kMiB;
    c.bar2_bytes = 16 * kMiB;
    c.pci_device = 0x1180;
    if (with_pmu) {
      c.pmu_code = ConstByteView(pmu_code.data(), pmu_code.size());
      c.pmu_data = ConstByteView(pmu_data.data(), pmu_data.size());
    }
    return c;
  }
  DmaArena arena;
  NvKeplerChip chip;
  RegisterModel bar0;
  FakeDriverTime time;
  FakeNvKeplerVram vram;
  FakeNvKeplerFecs fecs;
  FakeNvKeplerFalcon pmu_falcon;
  FakeNvKeplerPmuFirmware pmu_program;
  FakeNvKeplerFalcon msvld, mspdec, msppp;
  std::vector<uint8_t> code, data, video_code, video_data, pmu_code, pmu_data;
  std::string prefixed;
  std::vector<std::string> names;
  std::vector<MemoryFirmwareSource::Image> images;
};

struct Sink final : INvKeplerPmuSink {
  std::vector<fal::NvFalconPmuMessage> got;
  void pmu_message(const fal::NvFalconPmuMessage& m) override { got.push_back(m); }
};

void everything(uint16_t chipset) {
  Board b(chipset);
  const uint64_t heap = b.arena.live_heap_allocations();
  MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images.data(), b.images.size()));
  NvKeplerDevice dev(b.config(&source, true));
  const NvKeplerStatus s = dev.start();
  if (s != NvKeplerStatus::Ok) printf("  start: %s (%s)\n", nv_kepler_status_name(s), dev.status());
  CHECK(s == NvKeplerStatus::Ok && dev.graphics_contexts() && std::string(dev.status()) == "running");
  CHECK(dev.pmu() != nullptr && dev.pmu_status() == NvKeplerStatus::Ok);
  for (const NvKeplerVideoEngine e : {NvKeplerVideoEngine::Msvld, NvKeplerVideoEngine::Mspdec, NvKeplerVideoEngine::Msppp}) {
    CHECK(dev.video(e) != nullptr && dev.video_status(e) == NvKeplerStatus::Ok && std::string(dev.video_missing(e)).empty());
  }
  CHECK(b.pmu_falcon.starts == 1 && b.msvld.starts == 1 && b.mspdec.starts == 1 && b.msppp.starts == 1);
  CHECK(b.pmu_falcon.violations.empty() && b.msvld.violations.empty());
  // 14.1: the sources with a running handler are enabled.
  const uint32_t mask = static_cast<uint32_t>(b.bar0.peek(0x000640));
  CHECK((mask & 0x01000000u) != 0 && (mask & kVideoBits) == kVideoBits);
  // After PGRAPH's firmware: the PMU boots after FECS was started.
  {
    const auto all = b.bar0.writes();
    uint64_t fecs = all.size(), pmu = all.size();
    for (uint64_t i = 0; i < all.size(); ++i) {
      if (fecs == all.size() && all[i].offset == 0x409100) fecs = i;
      if (all[i].offset == kPmu + 0x100 && all[i].value == 2) pmu = i;
    }
    CHECK(fecs < pmu && pmu < all.size());
  }

  // A PMU message through poll().
  Sink sink;
  dev.pmu()->set_sink(&sink);
  b.pmu_program.post({0x46524550, 1, 2, 3});
  b.bar0.poke(0x000100, 0x01000000);
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  CHECK(sink.got.size() == 1 && sink.got[0].data1 == 3 && dev.counters().by_unit[static_cast<uint8_t>(NvKeplerPmcUnit::Pmu)] == 1);
  // A video interrupt (MSPDEC, PMC bit 17) with the halt bit.
  b.bar0.poke(0x000100, 1u << 17);
  b.bar0.poke(0x085050, 0x00045678);
  b.mspdec.raise(0x10);
  CHECK(dev.poll() == NvKeplerStatus::Ok);
  CHECK(dev.counters().video_interrupts[1] == 1 && dev.counters().video_halts == 1 && b.bar0.writes_to(0x085004).back() == 0x10);
  b.bar0.poke(0x000100, 0);
  CHECK((b.bar0.peek(0x000640) & (0x01000000u | kVideoBits)) == (0x01000000u | kVideoBits));   // still enabled: handled
  // MEMX on the device's PMU.
  const NvKeplerMemxOp script[] = {{NvKeplerMemxOpcode::Enter}, {NvKeplerMemxOpcode::Wr32, 0x10f000, 7}, {NvKeplerMemxOpcode::Leave}};
  fal::NvFalconMemxResult result;
  CHECK(dev.pmu()->memx_run(ArrayView<const NvKeplerMemxOp>(script, 3), &result) == NvKeplerStatus::Ok && result.elapsed_ns == 4321);
  CHECK(b.pmu_program.script.size() == 3 && b.pmu_program.script[1].args == (std::vector<uint32_t>{0x10f000, 7}));

  // Suspend stops every falcon, resume boots them again.
  CHECK(dev.suspend() == NvKeplerStatus::Ok);
  CHECK(dev.pmu() == nullptr && dev.video(NvKeplerVideoEngine::Msvld) == nullptr);
  CHECK(b.bar0.writes_to(0x084048).back() == 0 && b.bar0.writes_to(0x084014).back() == 0xffffffffu);
  CHECK(b.bar0.writes_to(kPmu + 0x014).back() == 0x60);
  const NvKeplerStatus r = dev.resume();
  if (r != NvKeplerStatus::Ok) printf("  resume: %s\n", dev.status());
  CHECK(r == NvKeplerStatus::Ok && dev.pmu() != nullptr && dev.video(NvKeplerVideoEngine::Msppp) != nullptr);
  CHECK(b.pmu_falcon.starts == 2 && b.msvld.starts == 2 && b.msppp.starts == 2);
  CHECK((b.bar0.peek(0x000640) & (0x01000000u | kVideoBits)) == (0x01000000u | kVideoBits));

  // stop(): every falcon shut down, nothing left.
  b.bar0.clear_log();
  dev.stop();
  CHECK(b.bar0.writes_to(kPmu + 0x014).back() == 0x60);
  for (const uint32_t base : {0x084000u, 0x085000u, 0x086000u}) {
    CHECK(b.bar0.wrote_in_order({{base + 0x048, 0}, {base + 0x014, 0xffffffffu}}));
  }
  CHECK(b.bar0.peek(0x000200) == kPmcBefore && b.arena.live_heap_allocations() == heap);
}

void without_firmware() {
  {
    // No PMU program and no video firmware: the falcons stay off and masked, the device runs.
    Board b(0x0e4);
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images.data(), 4));
    NvKeplerDevice dev(b.config(&source, false));
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.running() && std::string(dev.status()) == "running");
    CHECK(dev.pmu() == nullptr && dev.pmu_status() == NvKeplerStatus::NoFirmware);
    CHECK(dev.video(NvKeplerVideoEngine::Msvld) == nullptr && dev.video_status(NvKeplerVideoEngine::Msvld) == NvKeplerStatus::NoFirmware);
    CHECK(std::string(dev.video_missing(NvKeplerVideoEngine::Mspdec)) == "nouveau/nve4_fuc085d");
    CHECK((b.bar0.peek(0x000640) & (0x01000000u | kVideoBits)) == 0);
    CHECK(b.pmu_falcon.starts == 0 && b.msvld.starts == 0 && b.bar0.writes_to(0x084100).empty() && b.bar0.writes_to(kPmu + 0x100).empty());
    // A PMU bit nobody handles is masked by the dispatch.
    b.bar0.poke(0x000100, 0x01000000);
    b.bar0.poke(0x000640, b.bar0.peek(0x000640) | 0x01000000);
    CHECK(dev.poll() == NvKeplerStatus::Ok && (b.bar0.peek(0x000640) & 0x01000000u) == 0);
    b.bar0.poke(0x000100, 0);
    CHECK(dev.video_status(static_cast<NvKeplerVideoEngine>(5)) == NvKeplerStatus::BadArgument);
  }
  {
    // A PMU program that never publishes its queues: the device runs without the PMU and says why.
    Board b(0x0f0);
    b.pmu_program.publish = false;
    MemoryFirmwareSource source(ArrayView<const MemoryFirmwareSource::Image>(b.images.data(), b.images.size()));
    NvKeplerDevice dev(b.config(&source, true));
    CHECK(dev.start() == NvKeplerStatus::Ok && dev.running());
    CHECK(dev.pmu() == nullptr && dev.pmu_status() == NvKeplerStatus::Timeout);
    CHECK((b.bar0.peek(0x000640) & 0x01000000u) == 0 && (b.bar0.peek(0x000640) & kVideoBits) == kVideoBits);
    CHECK(b.bar0.writes_to(kPmu + 0x014).back() == 0x60);
  }
}

}  // namespace

int main() {
  everything(0x0e4);
  everything(0x0f0);
  everything(0x108);
  without_firmware();
  return nvktest::report("NvKeplerDeviceAuxTest");
}
