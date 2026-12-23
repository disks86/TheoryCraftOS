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

// The pre-secure-boot falcons of the NvFalcon unit against the falcon model (tests/FakeNvFalcon.hpp) and the fuc PMU firmware model
// (tests/FakeNvFalconPmu.hpp): legacy engine bring-up by PIO and by self-bootstrap DMA, the boot-ROM waits, the SEC/CE dispatch-error decode,
// the VUC microcode preparation, the legacy firmware names, and the legacy PMU: bring-up, the FIFO with its mutex, the process messages,
// the interrupts and memx scripts. Every timeout and failure path is walked.
#include <stdio.h>
#include <string.h>
#include <memory>
#include <string>
#include <vector>
#include "FakeNvFalcon.hpp"
#include "FakeNvFalconPmu.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconLegacyPmu.hpp"

using namespace hardware::nv_falcon;
using drivertest::FakeNvFalcon;
using drivertest::FakeNvFalconPmuFuc;
using drivertest::FakeNvGpu;
using W = drivertest::RegisterModel::Write;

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
  for (size_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
  return out;
}
ConstByteView view(const std::vector<uint8_t>& bytes) { return ConstByteView(bytes.data(), bytes.size()); }

bool no_violations(const FakeNvFalcon& falcon) {
  const auto list = falcon.violations();
  for (const auto& v : list) printf("  violation: %s\n", v.c_str());
  return list.empty();
}
bool no_violations(const FakeNvFalconPmuFuc& pmu) {
  const auto list = pmu.violations();
  for (const auto& v : list) printf("  pmu violation: %s\n", v.c_str());
  return list.empty();
}

NvFalconChip chip_of(uint32_t chipset) {
  NvFalconChip chip;
  (void)nv_falcon_chip(chipset, &chip);
  return chip;
}
NvFalconConfig config_for(uint32_t chipset, NvFalconEngine engine, NvFalconEngineSpec spec = {}) {
  NvFalconConfig config;
  if (nv_falcon_config(chip_of(chipset), engine, spec, &config) != NvFalconStatus::Ok) return NvFalconConfig{};
  return config;
}

// A legacy engine falcon on its chip, powered through its PMC bits.
struct Engine {
  FakeNvGpu gpu;
  NvFalconChip chip;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<NvFalcon> falcon;
  Engine(uint32_t chipset, NvFalconEngine engine, FakeNvFalcon::Options o, NvFalconEngineSpec spec = {}) : gpu(chipset << 20) {
    chip = chip_of(chipset);
    config = config_for(chipset, engine, spec);
    o.base = config.base;
    o.pmc_mask = config.pmc_enable;
    o.scrub = FakeNvFalcon::Scrub::None;
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
    falcon->pmc_enable(true);
  }
};

FakeNvFalcon::Options v0_options() {
  FakeNvFalcon::Options o;
  o.no_hwcfg1 = true;
  o.version = 0;
  o.imem_bytes = 0x800;
  o.dmem_bytes = 0x400;
  return o;
}

// --- Names (8.1, 13.1) and F4

void test_names() {
  FixedString<64> name;
  CHECK(nv_falcon_legacy_firmware_name(0x98, 0x084000, 0, &name) && name == "nouveau/nv98_fuc084");
  CHECK(nv_falcon_legacy_firmware_name(0xa3, 0x104000, 'c', &name) && name == "nouveau/nva3_fuc104c");
  CHECK(nv_falcon_legacy_firmware_name(0xc0, 0x085000, 'd', &name) && name == "nouveau/nvc0_fuc085d");
  CHECK(nv_falcon_legacy_firmware_name(0x108, 0x086000, 0, &name) && name == "nouveau/nv108_fuc086");
  CHECK(!nv_falcon_legacy_firmware_name(0x98, 0x084100, 0, &name));   // not a 4 KiB window
  CHECK(!nv_falcon_legacy_firmware_name(0x98, 0x084000, 'x', &name));
  CHECK(!nv_falcon_legacy_firmware_name(0x98, 0x084000, 0, nullptr));
  CHECK(nv_falcon_vuc_name(0x98, NvFalconVucCodec::H264, &name) && name == "nouveau/vuc-vp3-h264-0");
  CHECK(nv_falcon_vuc_name(0xaa, NvFalconVucCodec::Mpeg12, &name) && name == "nouveau/vuc-vp3-mpeg12-0");
  CHECK(nv_falcon_vuc_name(0xa3, NvFalconVucCodec::Vc1, &name) && name == "nouveau/vuc-vc1-0");
  CHECK(nv_falcon_vuc_name(0xe4, NvFalconVucCodec::H264, &name) && name == "nouveau/vuc-h264-0");
  // F4: the GT215-class copy engine is disabled on MCP89; it exists on GT215 and GF100 (two there).
  NvFalconConfig config;
  CHECK(nv_falcon_config(chip_of(0xaf), NvFalconEngine::Ce, {}, &config) == NvFalconStatus::Unsupported);
  CHECK(nv_falcon_config(chip_of(0xa3), NvFalconEngine::Ce, {}, &config) == NvFalconStatus::Ok && config.base == 0x104000);
  NvFalconEngineSpec ce1;
  ce1.instance = 1;
  CHECK(nv_falcon_config(chip_of(0xc0), NvFalconEngine::Ce, ce1, &config) == NvFalconStatus::Ok && config.base == 0x105000 && config.instance == 1);
}

void test_legacy_firmware_lookup() {
  const auto single = pattern(0x300, 1), data = pattern(0x40, 2), code = pattern(0x200, 3);
  drivertest::DmaArena arena;
  ByteBuffer out_code(arena), out_data(arena);
  NvFalconLegacyImages images;
  FixedString<64> missing;
  {
    const hardware::driver::MemoryFirmwareSource::Image files[] = {{"nouveau/nv98_fuc084", view(single)}, {"nouveau/nv98_fuc084d", view(data)}};
    hardware::driver::MemoryFirmwareSource source(files);
    CHECK(nv_falcon_legacy_read_firmware(&source, 0x98, 0x084000, out_code, out_data, &images) == NvFalconStatus::Ok);
    CHECK(images.self_bootstrap && out_code.size() == single.size() && out_data.size() == 0);
  }
  {
    const hardware::driver::MemoryFirmwareSource::Image files[] = {{"nouveau/nva3_fuc085d", view(data)}, {"nouveau/nva3_fuc085c", view(code)}};
    hardware::driver::MemoryFirmwareSource source(files);
    CHECK(nv_falcon_legacy_read_firmware(&source, 0xa3, 0x085000, out_code, out_data, &images) == NvFalconStatus::Ok);
    CHECK(!images.self_bootstrap && out_code.size() == code.size() && out_data.size() == data.size());
  }
  {
    // Data without code: nothing usable, and the code's name is the one reported.
    const hardware::driver::MemoryFirmwareSource::Image files[] = {{"nouveau/nva3_fuc085d", view(data)}};
    hardware::driver::MemoryFirmwareSource source(files);
    CHECK(nv_falcon_legacy_read_firmware(&source, 0xa3, 0x085000, out_code, out_data, &images, &missing) == NvFalconStatus::NoFirmware);
    CHECK(missing == "nouveau/nva3_fuc085c" && out_data.size() == 0);
  }
  CHECK(nv_falcon_legacy_read_firmware(nullptr, 0xa3, 0x085000, out_code, out_data, &images, &missing) == NvFalconStatus::NoFirmware);
  CHECK(missing == "nouveau/nva3_fuc085");
  CHECK(nv_falcon_legacy_read_firmware(nullptr, 0xa3, 0x085000, out_code, out_data, nullptr) == NvFalconStatus::BadArgument);
}

// --- Legacy engine bring-up (7.6)

void test_engine_pio_v0() {
  Engine e(0x98, NvFalconEngine::Msvld, v0_options());
  NvFalconLegacyEngine engine(*e.falcon, e.chip);
  CHECK(engine.start() == NvFalconStatus::BadArgument);   // nothing loaded
  CHECK(engine.init() == NvFalconStatus::Ok);
  const auto code = pattern(0x234, 5), data = pattern(0x42, 9);
  CHECK(engine.load(view(code), view(data)) == NvFalconStatus::Ok);
  CHECK(e.model->imem(0, 0x234) == code && e.model->dmem(0, 0x42) == data);
  // Code through the upload window, then data and zeros up to the end of DMEM.
  CHECK(e.gpu.bar.writes_to(e.config.base + 0xff8) == (std::vector<uint64_t>{0x00100000, 0}));
  CHECK(e.gpu.bar.writes_to(e.config.base + 0xff4).size() == 0x234 / 4 + 0x400 / 4);
  e.gpu.bar.clear_log();
  CHECK(engine.start() == NvFalconStatus::Ok && engine.started() && e.model->starts() == 1);
  const uint32_t b = e.config.base;
  CHECK(e.gpu.bar.wrote_exactly({W{b + 0x10c, 1}, W{b + 0x104, 0}, W{b + 0x100, 2}, W{b + 0x048, 3}, W{b + 0x010, 0xffd2}, W{b + 0x01c, 0xfff2}}));
  CHECK(engine.start() == NvFalconStatus::BadArgument);   // already running
  engine.stop();
  CHECK(!engine.started() && (e.gpu.bar.peek(b + 0x048) & 3) == 0 && e.gpu.bar.writes_to(b + 0x014).back() == 0xffffffffu);
  CHECK(engine.load(view(code), {}) == NvFalconStatus::Ok);
  CHECK(engine.load({}, view(data)) == NvFalconStatus::BadImage);
  CHECK(engine.load(view(pattern(0x801, 0)), {}) == NvFalconStatus::OutOfRange);
  CHECK(no_violations(*e.model));
  // Not a legacy engine: the GM200 PMU, a GP102 SEC2.
  NvFalconLegacyEngine wrong(*e.falcon, chip_of(0x120));
  CHECK(wrong.init() == NvFalconStatus::Unsupported);
}

void test_engine_pio_v3_secret() {
  // GT215 MSPDEC, version 3 with a secret key: the boot ROM holds IMEMC(0) bit 31 until it halts.
  FakeNvFalcon::Options o;
  o.version = 3;
  o.security = 2;
  o.imem_bytes = 0x1000;
  o.dmem_bytes = 0x800;
  o.boot_rom_us = 300;
  Engine e(0xa3, NvFalconEngine::Mspdec, o);
  NvFalconLegacyEngine engine(*e.falcon, e.chip);
  CHECK(engine.load(view(pattern(4, 0)), {}) == NvFalconStatus::BadArgument);   // not initialised
  CHECK(engine.init() == NvFalconStatus::Ok);
  CHECK(e.gpu.time.now_us() >= 300);
  CHECK(e.gpu.bar.writes_to(e.config.base + 0x004) == (std::vector<uint64_t>{0x10}));
  CHECK(e.gpu.bar.writes_to(e.config.base + 0x014) == (std::vector<uint64_t>{0xffffffffu}));
  const auto code = pattern(0x480, 1), data = pattern(0x83, 2);
  CHECK(engine.load(view(code), view(data)) == NvFalconStatus::Ok);
  CHECK(e.model->imem(0, 0x480) == code && e.model->imem_tag(0) == 0 && e.model->imem_tag(4) == 4 && !e.model->imem_secure(0));
  CHECK(e.gpu.bar.writes_to(e.config.base + 0x184).size() == 0x480 / 4);   // no padding of the last block (7.6)
  CHECK(e.gpu.bar.writes_to(e.config.base + 0x188) == (std::vector<uint64_t>{0, 1, 2, 3, 4}));
  CHECK(e.model->dmem(0, 0x83) == data);
  CHECK(e.model->dmem(0x84, 4) == (std::vector<uint8_t>{0, 0, 0, 0}));
  CHECK(e.gpu.bar.writes_to(e.config.base + 0x1c4).size() == 0x84 / 4 + (0x800 - 0x84) / 4);
  CHECK(engine.start() == NvFalconStatus::Ok);
  CHECK(e.gpu.bar.writes_to(e.config.base + 0x010) == (std::vector<uint64_t>{0xffd2}));
  CHECK(no_violations(*e.model));
}

void test_engine_boot_rom_waits() {
  {
    // G98 SEC, version 0 with the secret key: IRQSTAT bit 4.
    NvFalconEngineSpec spec;
    spec.enable_mask = 1u << 14;
    FakeNvFalcon::Options o = v0_options();
    o.boot_rom_us = 1000;
    Engine e(0x98, NvFalconEngine::Sec, o, spec);
    NvFalconLegacyEngine engine(*e.falcon, e.chip);
    CHECK(engine.init() == NvFalconStatus::Ok && e.gpu.time.now_us() >= 1000);
    CHECK(e.gpu.bar.read_count(e.config.base + 0x180) == 0);   // version 0 waits on IRQSTAT, not IMEMC
    CHECK(e.gpu.bar.writes_to(e.config.base + 0x004) == (std::vector<uint64_t>{0x10}));
  }
  {
    // The boot ROM never halts: 2 s, Timeout, nothing loaded or cleared.
    NvFalconEngineSpec spec;
    spec.enable_mask = 1u << 14;
    FakeNvFalcon::Options o = v0_options();
    o.boot_rom_us = 5'000'000;
    Engine e(0x98, NvFalconEngine::Sec, o, spec);
    NvFalconLegacyEngine engine(*e.falcon, e.chip);
    CHECK(engine.init() == NvFalconStatus::Timeout);
    CHECK(e.gpu.bar.writes_to(e.config.base + 0x004).empty() && e.gpu.bar.writes_to(e.config.base + 0x014).empty());
    CHECK(engine.load(view(pattern(4, 0)), {}) == NvFalconStatus::BadArgument);
  }
  {
    // Version 3 secret falcon that never leaves its boot ROM; then the GPU falls off the bus.
    FakeNvFalcon::Options o;
    o.version = 3;
    o.security = 3;
    o.boot_rom_us = 5'000'000;
    Engine e(0xa3, NvFalconEngine::Msvld, o);
    NvFalconLegacyEngine engine(*e.falcon, e.chip);
    CHECK(engine.init() == NvFalconStatus::Timeout);
    e.gpu.bar.set_dead(true);
    CHECK(engine.init() == NvFalconStatus::DeviceLost);
  }
}

void test_engine_self_bootstrap() {
  // GF100 CE1 from the self-bootstrapping image in video memory (here: device memory of the arena, as the model reads it).
  NvFalconEngineSpec spec;
  spec.instance = 1;
  FakeNvFalcon::Options o;
  o.version = 3;
  o.legacy_dma_config = kLegacyDmaConfigFermi;
  Engine e(0xc0, NvFalconEngine::Ce, o, spec);
  hardware::driver::DmaBuffer image;
  CHECK(image.allocate(e.gpu.arena, 0x400, 256, hardware::driver::DmaZone::Below4G));
  const auto bytes = pattern(0x400, 0x31);
  (void)image.view().copy_from(view(bytes));
  NvFalconLegacyEngine engine(*e.falcon, e.chip);
  CHECK(engine.load_self_bootstrap(image.bus()) == NvFalconStatus::BadArgument);   // before init
  CHECK(engine.init() == NvFalconStatus::Ok);
  CHECK(engine.load_self_bootstrap(image.bus() + 0x10) == NvFalconStatus::BadArgument);
  CHECK(engine.load_self_bootstrap(uint64_t{1} << 40) == NvFalconStatus::BadArgument);
  e.gpu.bar.clear_log();
  CHECK(engine.load_self_bootstrap(image.bus()) == NvFalconStatus::Ok);
  const uint32_t b = e.config.base;
  CHECK(e.gpu.bar.wrote_exactly({W{b + 0x618, 0x114}, W{b + 0x11c, 0}, W{b + 0x110, static_cast<uint32_t>(image.bus() >> 8)}, W{b + 0x114, 0},
                                 W{b + 0x118, 0x6610}}));
  CHECK(e.model->imem(0, 256) == std::vector<uint8_t>(bytes.begin(), bytes.begin() + 256));
  CHECK(engine.start() == NvFalconStatus::Ok);
  CHECK(e.gpu.bar.writes_to(b + 0x084) == (std::vector<uint64_t>{1}));     // the CE instance (13.3)
  CHECK(e.gpu.bar.writes_to(b + 0x010).empty());                           // no video interrupt set-up on CE
  CHECK(no_violations(*e.model));
  // Before Fermi the 0x618 value is 0x04000000.
  FakeNvFalcon::Options t;
  t.version = 3;
  t.legacy_dma_config = kLegacyDmaConfigTesla;
  Engine g(0xa3, NvFalconEngine::Msppp, t);
  hardware::driver::DmaBuffer tesla_image;
  CHECK(tesla_image.allocate(g.gpu.arena, 0x100, 256, hardware::driver::DmaZone::Below4G));
  NvFalconLegacyEngine tesla(*g.falcon, g.chip);
  CHECK(tesla.init() == NvFalconStatus::Ok && tesla.load_self_bootstrap(tesla_image.bus()) == NvFalconStatus::Ok);
  CHECK(g.gpu.bar.writes_to(g.config.base + 0x618) == (std::vector<uint64_t>{0x04000000}) && no_violations(*g.model));
}

void test_dispatch_errors() {
  // Decoding alone.
  NvFalconDispatchError d = nv_falcon_decode_dispatch(NvFalconEngine::Sec, (0x1a5du << 16) | 2, 0xcafe, 0x40012345);
  CHECK(d.status == NvFalconDispatchStatus::InvalidEnum && d.raw_status == 2 && d.address == 0x1a5d);
  CHECK(d.method == ((0x1a5du & 0x7ff) << 2) && d.subchannel == ((0x1a5du & 0x3800) >> 11) && d.data == 0xcafe);
  CHECK(d.instance == (uint64_t{0x00012345} << 12));
  CHECK(nv_falcon_decode_dispatch(NvFalconEngine::Sec, 0, 0, 0).status == NvFalconDispatchStatus::IllegalMethod);
  CHECK(nv_falcon_decode_dispatch(NvFalconEngine::Sec, 3, 0, 0).status == NvFalconDispatchStatus::Query);
  CHECK(nv_falcon_decode_dispatch(NvFalconEngine::Ce, 0, 0, 0).status == NvFalconDispatchStatus::Unknown);
  CHECK(nv_falcon_decode_dispatch(NvFalconEngine::Ce, 1, 0, 0).status == NvFalconDispatchStatus::IllegalMethod);
  CHECK(nv_falcon_decode_dispatch(NvFalconEngine::Ce, 3, 0, 0).status == NvFalconDispatchStatus::InvalidBitfield);
  CHECK(nv_falcon_decode_dispatch(NvFalconEngine::Ce, 7, 0, 0).status == NvFalconDispatchStatus::Unknown);
  CHECK(nv_falcon_decode_dispatch(NvFalconEngine::Msvld, 1, 0, 0).status == NvFalconDispatchStatus::Unknown);
  CHECK(strcmp(nv_falcon_dispatch_status_name(NvFalconDispatchStatus::InvalidBitfield), "INVALID_BITFIELD") == 0);

  // Through the engine: SWGEN0 pending on the GT215 copy engine.
  FakeNvFalcon::Options o;
  o.version = 3;
  Engine e(0xa3, NvFalconEngine::Ce, o);
  NvFalconLegacyEngine engine(*e.falcon, e.chip);
  NvFalconDispatchError error;
  CHECK(!engine.take_dispatch_error(&error));   // nothing pending
  e.gpu.bar.poke(e.config.base + 0x040, (0x0844u << 16) | 1);
  e.gpu.bar.poke(e.config.base + 0x044, 0x77);
  e.gpu.bar.poke(e.config.base + 0x050, 0x00000abc);
  e.model->raise(0x40);
  CHECK(engine.take_dispatch_error(&error));
  CHECK(error.status == NvFalconDispatchStatus::IllegalMethod && error.method == (0x044u << 2) && error.subchannel == 1 && error.data == 0x77);
  CHECK(error.instance == 0xabc000 && (e.model->irqstat() & 0x40) == 0);
  CHECK(!engine.take_dispatch_error(nullptr));
  Engine v(0xa3, NvFalconEngine::Msvld, o);
  NvFalconLegacyEngine video(*v.falcon, v.chip);
  v.model->raise(0x40);
  CHECK(!video.take_dispatch_error(&error));   // only SEC and CE report dispatch errors
}

// --- VUC (13.1)

std::vector<uint8_t> vuc_file(uint32_t file_bytes, uint32_t used_bytes, uint32_t filler) {
  std::vector<uint8_t> out(file_bytes);
  for (uint32_t i = 0; i < file_bytes / 4; ++i) {
    const uint32_t w = i * 4 < used_bytes ? 0x10000000u + i : filler;
    for (uint32_t j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<uint8_t>(w >> (8 * j));
  }
  return out;
}

void test_vuc() {
  std::vector<uint8_t> buffer(kVucBufferBytes, 0xee);
  ByteView target(buffer.data(), buffer.size());
  NvFalconVuc vuc;
  const auto mpeg = vuc_file(0x400, 0x3e0, 0);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(mpeg), target, &vuc) == NvFalconStatus::Ok);
  CHECK(vuc.used_size == 0x3e0 && vuc.size_word == ((0x2e0u << 16) | 0x100));
  CHECK(std::vector<uint8_t>(buffer.begin(), buffer.begin() + 0x400) == mpeg && buffer[0x400] == 0 && buffer.back() == 0);
  const auto h264 = vuc_file(0x3f00, 0x3e70, 0xffffffffu);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::H264, view(h264), target, &vuc) == NvFalconStatus::Ok);
  CHECK(vuc.used_size == 0x3e70 && vuc.size_word == ((0x370u << 16) | (0x3e70 - 0x370)));
  const auto vc1 = vuc_file(0x500, 0x4ac, 7);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Vc1, view(vc1), target, &vuc) == NvFalconStatus::Ok && vuc.used_size == 0x4ac);
  // Rules: the ending byte, the prefix, the file size, the buffer.
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Vc1, view(mpeg), target, &vuc) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(vuc_file(0x100, 0xe0, 0)), target, &vuc) == NvFalconStatus::BadImage);   // < prefix
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(vuc_file(0x4000, 0x3e0, 0)), target, &vuc) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(std::vector<uint8_t>(0x3e4, 1)), target, &vuc) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, ConstByteView(), target, &vuc) == NvFalconStatus::BadImage);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(mpeg), target.first(0x3fff), &vuc) == NvFalconStatus::BadArgument);
  CHECK(nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(mpeg), target, nullptr) == NvFalconStatus::BadArgument);
  // Every truncated prefix and every single-bit flip: never out of bounds, and a result always obeys the rules it checks.
  for (size_t n = 0; n < mpeg.size(); ++n) {
    std::vector<uint8_t> cut(mpeg.begin(), mpeg.begin() + n);
    const NvFalconStatus s = nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(cut), target, &vuc);
    CHECK(s == NvFalconStatus::BadImage || (n % 256 == 0 && (vuc.used_size & 0xff) == 0xe0));
  }
  for (size_t bit = 0; bit < mpeg.size() * 8; ++bit) {
    std::vector<uint8_t> flipped = mpeg;
    flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const NvFalconStatus s = nv_falcon_vuc_prepare(NvFalconVucCodec::Mpeg12, view(flipped), target, &vuc);
    CHECK(s == NvFalconStatus::BadImage || ((vuc.used_size & 0xff) == 0xe0 && vuc.used_size >= 0x2e0 && vuc.used_size <= 0x400));
  }
}

// --- Legacy PMU (7.7, 8.9, 8.10)

struct Pmu {
  FakeNvGpu gpu;
  NvFalconChip chip;
  NvFalconConfig config;
  std::unique_ptr<FakeNvFalcon> model;
  std::unique_ptr<FakeNvFalconPmuFuc> fuc;
  std::unique_ptr<NvFalcon> falcon;
  std::unique_ptr<NvFalconLegacyPmu> pmu;
  explicit Pmu(uint32_t chipset = 0xc0) : gpu(chipset << 20) {
    chip = chip_of(chipset);
    config = config_for(chipset, NvFalconEngine::Pmu);
    FakeNvFalcon::Options o;
    o.base = config.base;
    o.fbif = 0xe00;
    o.version = 4;
    o.imem_bytes = 0x6000;
    o.dmem_bytes = 0x4000;
    o.scrub_us = 300;
    if (config.reset_register) o.reset_register = config.reset_register;
    else o.pmc_mask = config.pmc_enable;
    model = std::make_unique<FakeNvFalcon>(gpu, o);
    fuc = std::make_unique<FakeNvFalconPmuFuc>(*model);
    falcon = std::make_unique<NvFalcon>(gpu.bar, gpu.time, config);
    pmu = std::make_unique<NvFalconLegacyPmu>(*falcon, chip);
  }
  NvFalconStatus start() { return pmu->start(view(code), view(data)); }
  std::vector<uint8_t> code = pattern(0x520, 0x11), data = pattern(0x90, 0x22);
};

struct Listener final : INvFalconPmuListener {
  std::vector<NvFalconPmuMessage> messages;
  uint32_t fault_status = 0, fault_address = 0, trap_address = 0, trap_data = 0, other = 0;
  void on_message(const NvFalconPmuMessage& m) override { messages.push_back(m); }
  void on_uas_fault(uint32_t status, uint32_t address) override { fault_status = status, fault_address = address; }
  void on_mmio_trap(uint32_t address, uint32_t data) override { trap_address = address, trap_data = data; }
  void on_other(uint32_t bits) override { other |= bits; }
};

void test_pmu_start() {
  {
    Pmu p;
    p.falcon->pmc_enable(true);   // the PMU runs already (VBIOS, an earlier driver)
    p.gpu.time.advance(1000);
    p.gpu.bar.clear_log();
    CHECK(p.start() == NvFalconStatus::Ok && p.pmu->started());
    const uint32_t b = 0x10a000;
    // Interrupts off, the PMC toggle, scrubbing, data, code, start, queues, interrupts on.
    CHECK(p.gpu.bar.wrote_in_order({W{b + 0x014, 0xffff}, W{0x200, 0}, W{0x200, 0x2000}, W{b + 0x1c0, 0x01000000}, W{b + 0x180, 0x01000000},
                                    W{b + 0x10c, 0}, W{b + 0x104, 0}, W{b + 0x100, 2}, W{b + 0x010, 0xe0}}));
    CHECK(p.gpu.bar.read_count(b + 0x04c) >= 1);
    CHECK(p.model->dmem(0, 0x90) == p.data && p.model->imem(0, 0x520) == p.code);
    CHECK(p.gpu.bar.writes_to(b + 0x184).size() == 0x520 / 4);
    CHECK(p.gpu.bar.writes_to(b + 0x188) == (std::vector<uint64_t>{0, 1, 2, 3, 4, 5}));
    CHECK(p.pmu->send_base() == 0x400 && p.pmu->send_size() == 0x80 && p.pmu->receive_base() == 0x500 && p.pmu->receive_size() == 0x80);
    p.pmu->stop();
    CHECK(p.gpu.bar.writes_to(b + 0x014).back() == 0x60 && !p.pmu->started());
    CHECK(no_violations(*p.model));
  }
  {
    // GT215: the reset register, not PMC; not running before (no 0x014 write first).
    Pmu p(0xa3);
    CHECK(p.start() == NvFalconStatus::Ok);
    CHECK(p.gpu.bar.writes_to(0x022210) == (std::vector<uint64_t>{0, 1}) && p.gpu.bar.writes_to(0x200).empty());
    CHECK(p.gpu.bar.writes_to(0x10a014).empty());
    CHECK(no_violations(*p.model));
  }
  {
    // The firmware never publishes its queues: 2 s, Timeout, interrupts left masked.
    Pmu p;
    p.fuc->publish_queues = false;
    CHECK(p.start() == NvFalconStatus::Timeout && !p.pmu->started());
    CHECK(p.gpu.bar.writes_to(0x10a014).back() == 0x60 && p.gpu.bar.writes_to(0x10a010).empty());
    NvFalconPmuMessage m;
    CHECK(p.pmu->send(m) == NvFalconStatus::BadArgument);
  }
  {
    // Queues that do not fit in DMEM.
    Pmu p;
    p.fuc->send_base = 0x3fc0;
    CHECK(p.start() == NvFalconStatus::Protocol && !p.pmu->started());
  }
  {
    // A running PMU that never goes idle.
    Pmu p;
    p.falcon->pmc_enable(true);
    p.gpu.bar.poke(0x10a04c, 1);
    CHECK(p.start() == NvFalconStatus::Timeout);
    CHECK(p.gpu.bar.writes_to(0x10a100).empty());
  }
  {
    // Chips that do not run nouveau's fuc PMU, and an empty image.
    Pmu p;
    NvFalconLegacyPmu gp102(*p.falcon, chip_of(0x132));
    CHECK(gp102.start(view(p.code), view(p.data)) == NvFalconStatus::Unsupported);
    CHECK(p.pmu->start({}, view(p.data)) == NvFalconStatus::BadImage);
    Pmu gm204(0x124);
    CHECK(gm204.start() == NvFalconStatus::Ok);   // GM20x without secure boot (7.7)
  }
}

void test_pmu_fifo() {
  Pmu p;
  CHECK(p.start() == NvFalconStatus::Ok);
  uint32_t base = 0, size = 0;
  CHECK(p.pmu->memx_info(kPmuMemxInfoData, &base, &size) == NvFalconStatus::Ok && base == 0x1000 && size == 0x800);
  CHECK(p.pmu->memx_info(kPmuMemxInfoTrain, &base, &size) == NvFalconStatus::Ok && base == 0x1800 && size == 0x100);
  CHECK(p.pmu->memx_info(2, &base, &size) == NvFalconStatus::BadArgument);
  const auto commands = p.fuc->commands();
  CHECK(commands.size() == 2 && commands[0].process == kPmuProcessMemx && commands[1].data0 == 1);
  CHECK(p.fuc->mutex_owner() == 0 && p.fuc->mutex_takes() == 4);   // send and receive, twice
  // The DMEM addresses of the slots: send base + (put & 7) * 16.
  CHECK(p.gpu.bar.writes_to(0x10a1c0)[1] == (0x01000000u | 0x400) && p.gpu.bar.writes_to(0x10a1c0)[2] == (0x02000000u | 0x500));
  CHECK(p.gpu.bar.writes_to(0x10a1c0)[3] == (0x01000000u | 0x410) && p.gpu.bar.writes_to(0x10a1c0)[4] == (0x02000000u | 0x510));
  CHECK(p.gpu.bar.writes_to(0x10a4a0) == (std::vector<uint64_t>{1, 2}));
  CHECK(p.gpu.bar.writes_to(0x10a4cc) == (std::vector<uint64_t>{1, 2}));
  // Sixteen more calls wrap the 4-bit indices.
  for (int i = 0; i < 16; ++i) CHECK(p.pmu->memx_info(kPmuMemxInfoData, &base, &size) == NvFalconStatus::Ok);
  CHECK(p.gpu.bar.peek(0x10a4a0) == 2 && p.gpu.bar.peek(0x10a4cc) == 2);
  // A reply buffer outside DMEM is a protocol error.
  p.fuc->script_base = 0x3f00;
  CHECK(p.pmu->memx_info(kPmuMemxInfoData, &base, &size) == NvFalconStatus::Protocol);
  CHECK(no_violations(*p.fuc) && no_violations(*p.model));
}

void test_pmu_fifo_failures() {
  {
    // The PMU stops consuming: eight slots fit, the ninth send waits 2 s and reports QueueFull.
    Pmu p;
    CHECK(p.start() == NvFalconStatus::Ok);
    p.fuc->consume = false;
    for (uint32_t i = 0; i < 8; ++i) CHECK(p.pmu->send({kPmuProcessHost, i, 0, 0}) == NvFalconStatus::Ok);
    const uint64_t before = p.gpu.time.now_us();
    CHECK(p.pmu->send({kPmuProcessHost, 8, 0, 0}) == NvFalconStatus::QueueFull);
    CHECK(p.gpu.time.now_us() - before >= kPmuQueueTimeoutUs);
    p.fuc->consume = true;
    p.fuc->hold_mutex(1);
    p.fuc->drain();
    p.fuc->hold_mutex(0);
    CHECK(p.fuc->commands().size() == 8 && p.fuc->commands()[7].message == 7);
    CHECK(p.pmu->send({kPmuProcessHost, 9, 0, 0}) == NvFalconStatus::Ok);
  }
  {
    // Someone else holds the mutex: Timeout, nothing written to the queue.
    Pmu p;
    CHECK(p.start() == NvFalconStatus::Ok);
    p.fuc->hold_mutex(7);
    CHECK(p.pmu->send({kPmuProcessHost, 0, 0, 0}) == NvFalconStatus::Timeout);
    CHECK(p.gpu.bar.writes_to(0x10a4a0).empty());
    CHECK(p.pmu->acquire_mutex(0) == NvFalconStatus::BadArgument);
  }
  {
    // No answer: the call times out after its limit; a late unsolicited message reaches the listener, others are counted.
    Pmu p;
    CHECK(p.start() == NvFalconStatus::Ok);
    p.fuc->answer = false;
    NvFalconPmuMessage reply;
    CHECK(p.pmu->call({kPmuProcessMemx, 0, 0, 0}, &reply, 5000) == NvFalconStatus::Timeout);
    p.fuc->answer = true;
    p.fuc->post({kPmuProcessPerf, 3, 4, 5});
    CHECK(p.pmu->call({kPmuProcessMemx, 0, 0, 0}, &reply) == NvFalconStatus::Ok && reply.data0 == 0x1000);
    CHECK(p.pmu->dropped_messages() == 1);
    Listener listener;
    p.pmu->set_listener(&listener);
    p.fuc->post({kPmuProcessPerf, 6, 7, 8});
    CHECK(p.pmu->call({kPmuProcessMemx, 0, 0, 0}, &reply) == NvFalconStatus::Ok);
    CHECK(listener.messages.size() == 1 && listener.messages[0].message == 6);
    CHECK(p.pmu->call({kPmuProcessMemx, 0, 0, 0}, nullptr) == NvFalconStatus::BadArgument);
  }
  {
    // The GPU falls off the bus.
    Pmu p;
    CHECK(p.start() == NvFalconStatus::Ok);
    p.gpu.bar.set_dead(true);
    CHECK(p.pmu->send({kPmuProcessHost, 0, 0, 0}) == NvFalconStatus::DeviceLost);
    NvFalconPmuMessage m;
    bool got = true;
    CHECK(p.pmu->receive(&m, &got) == NvFalconStatus::DeviceLost && !got);
    Listener listener;
    CHECK(p.pmu->service_interrupts(listener) == 0);
  }
}

void test_pmu_interrupts() {
  Pmu p;
  CHECK(p.start() == NvFalconStatus::Ok);
  Listener listener;
  // A message.
  p.fuc->post({kPmuProcessPerf, 1, 2, 3});
  CHECK(p.pmu->service_interrupts(listener) == 0x40);
  CHECK(listener.messages.size() == 1 && listener.messages[0].data1 == 3 && (p.model->irqstat() & 0x40) == 0);
  // An unaligned-access fault with its address; the status register is cleared.
  p.gpu.bar.poke(0x10a16c, 0x80000123);
  p.gpu.bar.poke(0x10a168, 0xdead0);
  p.model->raise(0x20);
  CHECK(p.pmu->service_interrupts(listener) == 0x20);
  CHECK(listener.fault_status == 0x80000123 && listener.fault_address == 0xdead0 && p.gpu.bar.peek(0x10a16c) == 0);
  CHECK(p.gpu.bar.writes_to(0x10a004).back() == 0x40);   // the fault itself is not acknowledged through IRQSCLR (8.9)
  // Bit 5 without a recorded fault is reported as "other" and acknowledged.
  CHECK(p.pmu->service_interrupts(listener) == 0x20 && listener.other == 0x20 && (p.model->irqstat() & 0x20) == 0);
  // An MMIO trap.
  p.gpu.bar.poke(0x10a7a0, 0x00123456);
  p.gpu.bar.poke(0x10a7a4, 0x99);
  p.model->raise(0x80);
  CHECK(p.pmu->service_interrupts(listener) == 0x80 && listener.trap_address == 0x123456 && listener.trap_data == 0x99);
  // Bits the host did not enable are not this routine's.
  p.model->raise(0x01);
  CHECK(p.pmu->service_interrupts(listener) == 0);
}

void test_pmu_i2c() {
  Pmu p;
  CHECK(p.start() == NvFalconStatus::Ok);
  const uint32_t key = (2u << 24) | (0x50u << 14) | 0x1f;
  p.fuc->i2c_registers[key] = 0xa7;
  uint8_t value = 0;
  CHECK(p.pmu->i2c_read8(2, 0x50, 0x1f, &value) == NvFalconStatus::Ok && value == 0xa7);
  CHECK(p.fuc->commands().back().data0 == key && p.fuc->commands().back().message == kPmuI2cRd08);
  CHECK(p.pmu->i2c_write8(2, 0x50, 0x1f, 0x3c, true) == NvFalconStatus::Ok && p.fuc->i2c_registers[key] == 0x3c);
  CHECK(p.fuc->commands().back().data0 == (key | 0x100) && p.fuc->commands().back().data1 == 0x3c);
  CHECK(p.pmu->i2c_write8(2, 0x50, 0x1e, 0x01, false) == NvFalconStatus::Ok);   // no reply wanted
  CHECK(p.fuc->commands().back().data0 == ((2u << 24) | (0x50u << 14) | 0x1e));
  CHECK(p.pmu->i2c_read8(2, 0x400, 0, &value) == NvFalconStatus::BadArgument);
  CHECK(p.pmu->i2c_read8(2, 0x50, 0, nullptr) == NvFalconStatus::BadArgument);
  p.fuc->i2c_status = 5;
  CHECK(p.pmu->i2c_read8(2, 0x50, 0x1f, &value) == NvFalconStatus::FirmwareError);
  CHECK(p.pmu->i2c_write8(2, 0x50, 0x1f, 1, true) == NvFalconStatus::FirmwareError);
  CHECK(no_violations(*p.fuc));
}

void test_memx() {
  Pmu p(0xa3);   // GT215: VBLANK and TRAIN available
  CHECK(p.start() == NvFalconStatus::Ok);
  // Two active heads; head 1 has more pixels.
  p.gpu.bar.poke(0x610050, 0x00000202);
  p.gpu.bar.poke(0x610b40, (600u << 16) | 800);
  p.gpu.bar.poke(0x610b40 + 0x540, (1080u << 16) | 1920);
  {
    NvFalconMemx memx(*p.pmu);
    CHECK(memx.begin() == NvFalconStatus::Ok && p.fuc->mutex_owner() == 3);
    memx.enter();
    for (uint32_t i = 0; i < 40; ++i) memx.wr32(0x100000 + 4 * i, i);
    memx.wait(0x100560, 0x80000000, 0x80000000, 2000);
    memx.delay(10000);
    memx.wr32(0x1, 0x2);
    memx.vblank();
    memx.train();
    memx.leave();
    NvFalconMemxResult result;
    CHECK(memx.finish(&result) == NvFalconStatus::Ok);
    CHECK(p.fuc->mutex_owner() == 0);
    CHECK(result.start == 0x1000 && result.elapsed_ns == 1234 && result.input == 0x55);
    const auto script = p.fuc->script();
    // ENTER, WR32 x31, WR32 x9 (the 64-word batching rule), WAIT, DELAY, WR32, VBLANK(head 1), TRAIN, LEAVE.
    CHECK(script.size() == 9);
    if (script.size() == 9) {
      CHECK(script[0].opcode == 1 && script[0].args.empty());
      CHECK(script[1].opcode == 3 && script[1].args.size() == 62 && script[1].args[0] == 0x100000 && script[1].args[61] == 30);
      CHECK(script[2].opcode == 3 && script[2].args.size() == 18 && script[2].args[17] == 39);
      CHECK(script[3].opcode == 4 && script[3].args == (std::vector<uint32_t>{0x100560, 0x80000000, 0x80000000, 2000}));
      CHECK(script[4].opcode == 5 && script[4].args == (std::vector<uint32_t>{10000}));
      CHECK(script[5].opcode == 3 && script[5].args.size() == 2);
      CHECK(script[6].opcode == 6 && script[6].args == (std::vector<uint32_t>{1}));
      CHECK(script[7].opcode == 7 && script[8].opcode == 2);
    }
    // The end offset read from DMEMC.
    uint32_t words = 0;
    for (const auto& packet : script) words += 1 + static_cast<uint32_t>(packet.args.size());
    CHECK(result.end == 0x1000 + words * 4);
  }
  {
    // No active head: VBLANK is not emitted.
    p.gpu.bar.poke(0x610050, 0);
    NvFalconMemx memx(*p.pmu);
    CHECK(memx.begin() == NvFalconStatus::Ok);
    memx.vblank();
    memx.wr32(4, 5);
    CHECK(memx.finish(nullptr) == NvFalconStatus::Ok && p.fuc->script().size() == 1);
  }
  {
    // The script buffer overflows: the error is kept, the mutex released, nothing executed.
    p.fuc->script_size = 0x20;
    const size_t before = p.fuc->commands().size();
    NvFalconMemx memx(*p.pmu);
    CHECK(memx.begin() == NvFalconStatus::Ok);
    for (uint32_t i = 0; i < 4; ++i) memx.delay(i);   // 2 words each: 4 fit
    memx.delay(9);
    CHECK(memx.status() == NvFalconStatus::OutOfRange);
    CHECK(memx.finish(nullptr) == NvFalconStatus::OutOfRange && p.fuc->mutex_owner() == 0);
    CHECK(p.fuc->commands().size() == before + 1);   // INFO only, no EXEC
    p.fuc->script_size = 0x800;
  }
  {
    // Dropped half-way: the destructor releases the mutex.
    {
      NvFalconMemx memx(*p.pmu);
      CHECK(memx.begin() == NvFalconStatus::Ok);
      memx.wr32(1, 2);
    }
    CHECK(p.fuc->mutex_owner() == 0);
    NvFalconMemx idle(*p.pmu);
    idle.wr32(1, 2);
    CHECK(idle.finish(nullptr) == NvFalconStatus::BadArgument);
  }
  {
    // The training result (GT215 firmware).
    std::vector<uint32_t> train(64);
    for (uint32_t i = 0; i < 64; ++i) train[i] = 0x8300ff00u | i;
    p.fuc->set_train_result(train);
    uint32_t out[80] = {};
    uint32_t words = 0;
    CHECK(p.pmu->read_train_result(ArrayView<uint32_t>(out, 80), &words) == NvFalconStatus::Ok && words == 64);
    CHECK(out[0] == train[0] && out[63] == train[63] && p.fuc->mutex_owner() == 0);
    CHECK(p.pmu->read_train_result(ArrayView<uint32_t>(out, 10), &words) == NvFalconStatus::Ok && words == 10);
  }
  CHECK(no_violations(*p.fuc) && no_violations(*p.model));

  // GF100: TRAIN is refused; GF119: no VBLANK at all.
  Pmu gf100;
  CHECK(gf100.start() == NvFalconStatus::Ok);
  {
    NvFalconMemx memx(*gf100.pmu);
    CHECK(memx.begin() == NvFalconStatus::Ok);
    memx.train();
    CHECK(memx.finish(nullptr) == NvFalconStatus::Unsupported && gf100.fuc->mutex_owner() == 0);
    uint32_t out[4];
    uint32_t words = 0;
    CHECK(gf100.pmu->read_train_result(ArrayView<uint32_t>(out, 4), &words) == NvFalconStatus::Unsupported);
  }
  Pmu gf119(0xd9);
  CHECK(gf119.start() == NvFalconStatus::Ok);
  gf119.gpu.bar.poke(0x610050, 0x2);
  gf119.gpu.bar.poke(0x610b40, (600u << 16) | 800);
  {
    NvFalconMemx memx(*gf119.pmu);
    CHECK(memx.begin() == NvFalconStatus::Ok);
    memx.vblank();
    memx.leave();
    CHECK(memx.finish(nullptr) == NvFalconStatus::Ok);
    CHECK(gf119.fuc->script().size() == 1 && gf119.fuc->script()[0].opcode == 2);
    CHECK(gf119.gpu.bar.read_count(0x610050) == 0);
  }
  // The mutex is held by someone else: begin fails (its INFO cannot be sent) and holds nothing.
  gf119.fuc->hold_mutex(5);
  NvFalconMemx blocked(*gf119.pmu);
  CHECK(blocked.begin() == NvFalconStatus::Timeout && blocked.status() == NvFalconStatus::Timeout);
  blocked.abort();
  CHECK(gf119.fuc->mutex_owner() == 5);
}

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  test_names();
  test_legacy_firmware_lookup();
  test_engine_pio_v0();
  test_engine_pio_v3_secret();
  test_engine_boot_rom_waits();
  test_engine_self_bootstrap();
  test_dispatch_errors();
  test_vuc();
  test_pmu_start();
  test_pmu_fifo();
  test_pmu_fifo_failures();
  test_pmu_interrupts();
  test_pmu_i2c();
  test_memx();
  if (g_failed) {
    printf("NvFalconLegacyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvFalconLegacyTest: all passed\n");
  return 0;
}
