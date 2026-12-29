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

// NvFermiEngines against a BAR0 register model: the engine facts of NVC0Fermi.md 8, 13.1, 13.3 and 15.1, presence by chip and fuse, the
// generic Falcon bring-up of 8.1 by PIO (the port writes, block tags, the zero fill, the start sequence) and by self-bootstrap DMA (the
// five transfer registers), the engine-specific step of 8.5 (CE instance index, the video interrupt enables), the shutdown, the copy
// engine's error decode, NVIDIA's video firmware names, and the failures: images above the limits, a secret falcon whose boot ROM never
// finishes, a falcon that reads all-ones, one blocked on the priv bus, a second start, bad DMA addresses.
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "FakeNvFermiCheck.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiEngines.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_fermi;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
namespace drv = hardware::driver;
namespace nvfal = hardware::nv_falcon;

namespace {

constexpr uint64_t kBar0 = 16u << 20;
// Version 3, no security; 16 KiB code (0x40 blocks), 4 KiB data (0x10 blocks).
constexpr uint32_t kHwcfg1 = 0x3;
constexpr uint32_t kHwcfg = 0x40 | (0x10u << 9);

std::vector<uint8_t> bytes(uint32_t n, uint8_t seed) {
  std::vector<uint8_t> v(n);
  for (uint32_t i = 0; i < n; ++i) v[i] = static_cast<uint8_t>(seed + i * 3);
  return v;
}
ConstByteView view(const std::vector<uint8_t>& v) { return ConstByteView(v.data(), v.size()); }

void attach(RegisterModel& b, uint32_t base, uint32_t hwcfg1 = kHwcfg1) {
  b.poke(base + 0x12c, hwcfg1);
  b.poke(base + 0x108, kHwcfg);
}

void facts() {
  const NvFermiFalconInfo& ce0 = nvf_falcon_info(NvFermiFalconId::Ce0);
  CHECK(ce0.base == 0x104000 && ce0.pmc_enable == 0x40 && ce0.pmc_interrupt == 0x20 && ce0.class_id == 0x90b5 && ce0.ramfc_context == 0x230);
  const NvFermiFalconInfo& ce1 = nvf_falcon_info(NvFermiFalconId::Ce1);
  CHECK(ce1.base == 0x105000 && ce1.pmc_enable == 0x80 && ce1.pmc_interrupt == 0x40 && ce1.class_id == 0x90b8 && ce1.instance == 1);
  const NvFermiFalconInfo& vld = nvf_falcon_info(NvFermiFalconId::Msvld);
  CHECK(vld.base == 0x084000 && vld.pmc_enable == 1u << 15 && vld.class_id == 0x90b1 && vld.ramfc_context == 0x270 && vld.runlist == 3);
  const NvFermiFalconInfo& pdec = nvf_falcon_info(NvFermiFalconId::Mspdec);
  CHECK(pdec.base == 0x085000 && pdec.pmc_enable == 1u << 17 && pdec.class_id == 0x90b2 && pdec.ramfc_context == 0x250 && pdec.runlist == 1);
  const NvFermiFalconInfo& ppp = nvf_falcon_info(NvFermiFalconId::Msppp);
  CHECK(ppp.base == 0x086000 && ppp.pmc_enable == 0x2 && ppp.pmc_interrupt == 0x1 && ppp.class_id == 0x90b3 && ppp.ramfc_context == 0x260);
  CHECK(!nvf_falcon_is_video(NvFermiFalconId::Ce1) && nvf_falcon_is_video(NvFermiFalconId::Msppp));
  const nvfal::NvFalconConfig c = nvf_falcon_config(NvFermiFalconId::Ce1);
  CHECK(c.base == 0x105000 && c.engine == nvfal::NvFalconEngine::Ce && c.instance == 1 && c.scrub == nvfal::NvFalconScrub::None);
  CHECK(nvf_falcon_chip(nvfermitest::chip(0xd7)).generation == nvfal::NvFalconGeneration::Unsecured);

  // Presence: CE1 on GF100, not on GF108; fuses take engines away; GF117 keeps its video engines (1.4).
  const NvFermiChip gf100 = nvfermitest::chip(0xc0), gf108 = nvfermitest::chip(0xc1), gf117 = nvfermitest::chip(0xd7);
  NvFermiEngineFuses none;
  CHECK(nvf_falcon_present(gf100, none, NvFermiFalconId::Ce0) && nvf_falcon_present(gf100, none, NvFermiFalconId::Ce1));
  CHECK(nvf_falcon_present(gf108, none, NvFermiFalconId::Ce0) && !nvf_falcon_present(gf108, none, NvFermiFalconId::Ce1));
  for (uint32_t i = 2; i < kNvfEngineFalcons; ++i) CHECK(nvf_falcon_present(gf117, none, static_cast<NvFermiFalconId>(i)));
  NvFermiEngineFuses fused;
  fused.ce0 = true;
  fused.msvld = true;
  CHECK(!nvf_falcon_present(gf100, fused, NvFermiFalconId::Ce0) && nvf_falcon_present(gf100, fused, NvFermiFalconId::Ce1));
  CHECK(!nvf_falcon_present(gf100, fused, NvFermiFalconId::Msvld) && nvf_falcon_present(gf100, fused, NvFermiFalconId::Mspdec));
  fused.mspdec_msppp = true;
  CHECK(!nvf_falcon_present(gf100, fused, NvFermiFalconId::Mspdec) && !nvf_falcon_present(gf100, fused, NvFermiFalconId::Msppp));
}

void pio() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  for (NvFermiFalconId id : {NvFermiFalconId::Ce0, NvFermiFalconId::Ce1, NvFermiFalconId::Msvld}) {
    const uint32_t base = nvf_falcon_info(id).base;
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    attach(bar0, base);
    NvFermiEngineFalcon falcon(bar0, time, chip, id);
    const std::vector<uint8_t> code = bytes(0x104, 1), data = bytes(0x20, 9);   // 65 code words: tags 0 and 1
    CHECK(falcon.start(view(code), view(data)) == NvFermiStatus::Ok && falcon.started());
    CHECK(bar0.wrote_in_order({{base + 0x014, 0xffffffffu}, {base + 0x180, 0x01000000}, {base + 0x188, 0}, {base + 0x184, 0x0a070401},
                               {base + 0x188, 1}, {base + 0x1c0, 0x01000000}, {base + 0x10c, 1}, {base + 0x104, 0}, {base + 0x100, 2},
                               {base + 0x048, 3}}));
    CHECK(bar0.writes_to(base + 0x184).size() == 65);
    // Data words, then zeros up to the 4 KiB limit.
    const auto dmem = bar0.writes_to(base + 0x1c4);
    CHECK(dmem.size() == 0x1000 / 4 && dmem[0] == 0x120f0c09u && dmem[8] == 0 && dmem.back() == 0);
    if (id == NvFermiFalconId::Msvld) {
      CHECK(bar0.writes_to(base + 0x010) == (std::vector<uint64_t>{0xfff2}) && bar0.writes_to(base + 0x01c) == (std::vector<uint64_t>{0xfff2}));
      CHECK(bar0.writes_to(base + 0x084).empty());
    } else {
      CHECK(bar0.writes_to(base + 0x084) == (std::vector<uint64_t>{id == NvFermiFalconId::Ce1 ? 1u : 0u}));
      CHECK(bar0.writes_to(base + 0x010).empty());
    }
    // A second start is refused; the shutdown of 8.1; started again afterwards.
    bar0.clear_log();
    CHECK(falcon.start(view(code), view(data)) == NvFermiStatus::BadArgument && bar0.write_count() == 0);
    bar0.poke(base + 0x048, 3);
    falcon.stop();
    CHECK(!falcon.started() && (bar0.peek(base + 0x048) & 3) == 0 && bar0.writes_to(base + 0x014) == (std::vector<uint64_t>{0xffffffffu}));
    CHECK(falcon.start(view(code), view(data)) == NvFermiStatus::Ok);
  }
}

void self_bootstrap_dma() {
  const NvFermiChip chip = nvfermitest::chip(0xc1);
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  attach(bar0, 0x085000);
  NvFermiEngineFalcon falcon(bar0, time, chip, NvFermiFalconId::Mspdec);
  CHECK(falcon.start_self_bootstrap(0x12345680) == NvFermiStatus::BadArgument);
  CHECK(falcon.start_self_bootstrap(uint64_t{1} << 40) == NvFermiStatus::BadArgument);
  CHECK(bar0.write_count() == 0);
  CHECK(falcon.start_self_bootstrap(0x1234500) == NvFermiStatus::Ok);
  CHECK(bar0.wrote_in_order({{0x085014, 0xffffffffu}, {0x085618, 0x114}, {0x08511c, 0}, {0x085110, 0x12345}, {0x085114, 0},
                             {0x085118, 0x6610}, {0x08510c, 1}, {0x085104, 0}, {0x085100, 2}, {0x085048, 3}, {0x085010, 0xfff2},
                             {0x08501c, 0xfff2}}));
  CHECK(bar0.writes_to(0x085184).empty());
}

void failures() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  const std::vector<uint8_t> code = bytes(64, 1), data = bytes(16, 2);
  // Images above the limits: nothing loaded, nothing started.
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    attach(bar0, 0x104000);
    NvFermiEngineFalcon falcon(bar0, time, chip, NvFermiFalconId::Ce0);
    const std::vector<uint8_t> big_code = bytes(0x4001, 1), big_data = bytes(0x1001, 1);
    CHECK(falcon.start(view(big_code), view(data)) == NvFermiStatus::NoSpace);
    CHECK(falcon.start(view(code), view(big_data)) == NvFermiStatus::NoSpace);
    CHECK(falcon.start(ConstByteView(), view(data)) == NvFermiStatus::BadArgument);
    CHECK(bar0.writes_to(0x104184).empty() && bar0.writes_to(0x104100).empty() && !falcon.started());
  }
  // A secret falcon (security model 1, version 3) whose boot ROM never finishes: 2 s, then Timeout; once it finishes, IRQSCLR = 0x10.
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    attach(bar0, 0x104000, 0x13);
    bar0.poke(0x104180, 0x80000000u);
    NvFermiEngineFalcon falcon(bar0, time, chip, NvFermiFalconId::Ce0);
    CHECK(falcon.start(view(code), view(data)) == NvFermiStatus::Timeout && time.total_delay_us() >= 2'000'000);
    CHECK(bar0.writes_to(0x104184).empty());
    bar0.poke(0x104180, 0);
    CHECK(falcon.start(view(code), view(data)) == NvFermiStatus::Ok);
    CHECK(bar0.wrote_in_order({{0x104004, 0x10}, {0x104014, 0xffffffffu}, {0x104180, 0x01000000}}));
  }
  // A falcon that reads all-ones (the GPU is gone) and one blocked on the priv bus.
  {
    RegisterModel bar0("bar0", kBar0);
    FakeDriverTime time;
    attach(bar0, 0x104000, 0xffffffffu);
    NvFermiEngineFalcon falcon(bar0, time, chip, NvFermiFalconId::Ce0);
    CHECK(falcon.start(view(code), view(data)) == NvFermiStatus::NoDevice && bar0.write_count() == 0);
    bar0.poke(0x10412c, 0xbadf1100u);
    CHECK(falcon.start(view(code), view(data)) == NvFermiStatus::DeviceError && bar0.write_count() == 0);
  }
}

void dispatch_error() {
  const NvFermiChip chip = nvfermitest::chip(0xc0);
  RegisterModel bar0("bar0", kBar0);
  FakeDriverTime time;
  attach(bar0, 0x105000);
  NvFermiEngineFalcon falcon(bar0, time, chip, NvFermiFalconId::Ce1);
  nvfal::NvFalconDispatchError e;
  CHECK(!falcon.take_dispatch_error(&e));   // nothing pending
  // ILLEGAL_MTHD (1) on method 0x300 of subchannel 4, data 0x1234.
  bar0.poke(0x105008, 0x40);
  bar0.poke(0x105040, (4u << 11 | (0x300 >> 2)) << 16 | 1);
  bar0.poke(0x105044, 0x1234);
  bar0.poke(0x105050, 0x00000123);
  CHECK(falcon.take_dispatch_error(&e));
  CHECK(e.status == nvfal::NvFalconDispatchStatus::IllegalMethod && e.method == 0x300 && e.subchannel == 4 && e.data == 0x1234);
  CHECK(e.instance == 0x123000 && bar0.writes_to(0x105004) == (std::vector<uint64_t>{0x40}));
  // A video engine has no dispatch error.
  attach(bar0, 0x084000);
  NvFermiEngineFalcon video(bar0, time, chip, NvFermiFalconId::Msvld);
  bar0.poke(0x084008, 0x40);
  CHECK(!video.take_dispatch_error(&e));
}

void firmware() {
  drivertest::DmaArena arena;
  const NvFermiChip gf100 = nvfermitest::chip(0xc0), gf119 = nvfermitest::chip(0xd9);
  const uint8_t one[] = {1, 2, 3, 4}, two[] = {5, 6, 7, 8, 9, 10, 11, 12};
  const drv::MemoryFirmwareSource::Image files[] = {{"nouveau/nvc0_fuc084", two}, {"nouveau/nvd9_fuc085d", one}, {"nouveau/nvd9_fuc085c", two},
                                                    {"nouveau/nvd9_fuc086d", one}};
  drv::MemoryFirmwareSource source(files);
  ByteBuffer code(arena), data(arena);
  bool self = false;
  FixedString<64> missing;
  CHECK(nvf_video_read_firmware(&source, gf100, NvFermiFalconId::Msvld, code, data, &self, &missing) == NvFermiStatus::Ok);
  CHECK(self && code.size() == 8 && data.size() == 0);
  CHECK(nvf_video_read_firmware(&source, gf119, NvFermiFalconId::Mspdec, code, data, &self, &missing) == NvFermiStatus::Ok);
  CHECK(!self && code.size() == 8 && data.size() == 4);
  // The data half without its code; nothing at all; no source; a copy engine.
  CHECK(nvf_video_read_firmware(&source, gf119, NvFermiFalconId::Msppp, code, data, &self, &missing) == NvFermiStatus::NoFirmware);
  CHECK(missing.view().equals("nouveau/nvd9_fuc086c"));
  CHECK(nvf_video_read_firmware(&source, gf100, NvFermiFalconId::Mspdec, code, data, &self, &missing) == NvFermiStatus::NoFirmware);
  CHECK(missing.view().equals("nouveau/nvc0_fuc085d"));
  CHECK(nvf_video_read_firmware(nullptr, gf100, NvFermiFalconId::Msvld, code, data, &self) == NvFermiStatus::NoFirmware);
  CHECK(nvf_video_read_firmware(&source, gf100, NvFermiFalconId::Ce0, code, data, &self) == NvFermiStatus::BadArgument);
  CHECK(nvf_video_read_firmware(&source, gf100, NvFermiFalconId::Msvld, code, data, nullptr) == NvFermiStatus::BadArgument);
}

}  // namespace

int main() {
  facts();
  pio();
  self_bootstrap_dma();
  failures();
  dispatch_error();
  firmware();
  return nvfermitest::report("NvFermiEnginesTest");
}
