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

// Host test of the engines reached through the registry (Tegra.md 1.2, 7.5, 13, 17.2): the host1x instance claims the engine nodes of the bus
// (enabled ones, of its SoC, one per class, "nvidia,host1x-class", the Tegra234 boot-ROM offsets), names them in its status, offers them to its
// DRM device, and CHANNEL_OPEN on a DRM file powers and boots an engine through its own aperture; CHANNEL_CLOSE powers it down; suspend and resume
// of the instance take a used engine down and boot it again. No threads (tests/KernelStubs.cpp).
//
// Run: tests/run_host_tests.sh NvTegraEngineRegistrationTest
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeNvTegraEngine.hpp"
#include "FakeNvTegraFirmware.hpp"
#include "FakeNvTegraHost1x.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDrm.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraJpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraNvenc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRegistration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVic.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraVideo.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
using RefKind = driver::PlatformReferenceKind;

class NoUser final : public INvTegraUserMemory {
 public:
  bool read(uint64_t, ByteView) override { return false; }
};

bool ends_with(const std::string& text, const std::string& tail) { return text.size() >= tail.size() && text.compare(text.size() - tail.size(), tail.size(), tail) == 0; }

std::vector<uint8_t> be32(uint32_t v) { return {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; }

driver::PlatformDevice engine_node(const char* name, const char* compatible, uint64_t base, const char* clock, const char* reset, uint32_t sid) {
  driver::PlatformDevice d = FakePlatformBus::make(name, compatible);
  FakePlatformBus::add_range(d, "", base, 0x40000);
  FakePlatformBus::add_reference(d, RefKind::Clock, clock, 1, {1});
  if (reset) FakePlatformBus::add_reference(d, RefKind::Reset, reset, 1, {1});
  if (sid) FakePlatformBus::add_reference(d, RefKind::Iommu, "", 9, {sid});
  return d;
}

int channel_open(NvTegraDrmFile& file, uint32_t cls, uint32_t* context, uint32_t* version) {
  std::vector<uint8_t> a(channel_open::kSize);
  ByteView view(a.data(), a.size());
  uapi_put32(view, channel_open::kHost1xClass, cls);
  const int e = file.ioctl(ioctl_nr::kChannelOpen, view);
  *context = uapi_get32(view, channel_open::kContext);
  *version = uapi_get32(view, channel_open::kVersion);
  return e;
}

int channel_close(NvTegraDrmFile& file, uint32_t context) {
  std::vector<uint8_t> a(channel_close::kSize);
  ByteView view(a.data(), a.size());
  uapi_put32(view, channel_close::kContext, context);
  return file.ioctl(ioctl_nr::kChannelClose, view);
}

void test_tegra210() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra210);
  FakeNvTegraEngine vic(board.arena, &board.log), nvdec(board.arena, &board.log), second_vic(board.arena, &board.log);
  board.extra_spaces[0x54340000] = &vic;
  board.extra_spaces[0x54480000] = &nvdec;
  board.extra_spaces[0x54600000] = &second_vic;
  CountingFirmware firmware;
  FalconImageLayout plain;
  plain.vic = false;
  firmware.images["nvidia/tegra210/vic04_ucode.bin"] = make_falcon_image();
  firmware.images["nvidia/tegra210/nvdec.bin"] = make_falcon_image(plain);
  board.firmware = &firmware;

  FakePlatformBus bus;
  (void)bus.add(board.device);
  const driver::PlatformDevice vic_node = engine_node("vic@54340000", "nvidia,tegra210-vic", 0x54340000, "vic", "vic", 0);
  (void)bus.add(vic_node);
  const driver::PlatformDevice nvdec_node = engine_node("nvdec@54480000", "nvidia,tegra210-nvdec", 0x54480000, "nvdec", "nvdec", 0);
  (void)bus.add(nvdec_node);
  driver::PlatformDevice jpg = engine_node("nvjpg@54380000", "nvidia,tegra210-nvjpg", 0x54380000, "nvjpg", nullptr, 0);
  jpg.enabled = false;                                   // disabled: never touched
  (void)bus.add(jpg);
  (void)bus.add(engine_node("gr2d@54140000", "nvidia,tegra20-gr2d", 0x54140000, "", "2d", 0));   // not an engine of Tegra210
  (void)bus.add(engine_node("vic@54600000", "nvidia,tegra210-vic", 0x54600000, "vic", "vic", 0));   // a second VIC: the class is taken

  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  {
    driver::DriverHost host(registry, board.services());
    const driver::DriverHost::Started started = host.start_platform_devices(bus);
    CHECK(started.started == 1);   // the engine nodes are claimed by host1x, not bound by themselves
    driver::IDriverInstance* instance = host.instance(0);
    CHECK(instance != nullptr);
    if (!instance) return;
    const std::string status = instance->status();
    CHECK(status.rfind("running: tegra210 host1x HW05, 14 channels, 192 syncpoints", 0) == 0);
    CHECK(ends_with(status, ", engines: vic nvdec; video: NVDEC on tegra210: MPEG-1/2, VC-1, VP9, HEVC decode; VIC 4.0 composition"));
    if (status.find(", engines: vic nvdec") == std::string::npos) printf("  status: %s\n", status.c_str());
    // The NVDEC engine is the instance's video codec device; opening a session powers it like a channel does.
    IVideoCodecDevice* video = instance->video_codec();
    CHECK(video != nullptr && video == nv_tegra_video_device(*instance) && video->can_decode(VideoCodec::Mpeg2));
    if (video) {
      DecoderConfig dc;
      dc.codec = VideoCodec::Mpeg2;
      UniquePointer<IVideoDecoder> session = video->create_decoder(dc);
      NvTegraEngine* dec = nv_tegra_engine(*instance, host1x_class::kNvDec);
      CHECK(session.get() != nullptr && dec && dec->powered() && nvdec.falcon_started);
    }
    CHECK(!nv_tegra_engine(*instance, host1x_class::kNvDec)->powered());
    NvTegraDrmDevice* drm = nv_tegra_drm_device(*instance);
    NvTegraEngine* vic_engine = nv_tegra_engine(*instance, host1x_class::kVic);
    NvTegraEngine* nvdec_engine = nv_tegra_engine(*instance, host1x_class::kNvDec);
    CHECK(drm && vic_engine && nvdec_engine && !nv_tegra_engine(*instance, host1x_class::kNvJpg));
    CHECK(nv_tegra_jpeg_device(*instance) == nullptr);   // (the NVJPG node is disabled)
    if (!drm || !vic_engine || !nvdec_engine) return;
    CHECK(!vic_engine->powered() && board.resources.enable_count(vic_node, "vic") == 0);   // nothing is powered until a channel is opened

    NoUser user;
    {
      NvTegraDrmFile file(*drm, user);
      uint32_t context = 0, version = 0;
      CHECK(channel_open(file, host1x_class::kVic, &context, &version) == 0);
      CHECK(context != 0 && version == 0x21);
      CHECK(vic_engine->powered() && vic.falcon_started && vic.violations.empty() && vic.methods.size() == 2);
      CHECK(board.resources.enable_count(vic_node, "vic") == 1 && second_vic.starts == 0);
      CHECK(std::string(vic_engine->status()) == "running");
      // A second context shares the power.
      uint32_t context2 = 0;
      CHECK(channel_open(file, host1x_class::kVic, &context2, &version) == 0 && vic_engine->users() == 2 && vic_engine->boots() == 1);
      CHECK(channel_close(file, context2) == 0 && vic_engine->powered());
      // Suspend: host1x drains and goes down, the used engine is powered down; resume boots it again.
      CHECK(host.suspend_all() == 1);
      CHECK(!vic_engine->powered() && board.resources.enable_count(vic_node, "vic") == 0);
      CHECK(host.resume_all() == 1);
      CHECK(vic_engine->powered() && vic_engine->boots() == 2 && vic.violations.empty());
      CHECK(std::string(instance->status()).rfind("running (resumed): ", 0) == 0);
      CHECK(channel_close(file, context) == 0);
      CHECK(!vic_engine->powered() && board.resources.enable_count(vic_node, "vic") == 0);
      // NVDEC: its own aperture and firmware.
      CHECK(channel_open(file, host1x_class::kNvDec, &context, &version) == 0 && version == 0x21 && nvdec.falcon_started);
      CHECK(firmware.reads["nvidia/tegra210/nvdec.bin"] == 1);
      // An engine that is not there.
      CHECK(channel_open(file, host1x_class::kNvJpg, &context2, &version) == E::kEnodev);
      file.close();
      CHECK(!nvdec_engine->powered());
    }
    // The VIC engine is the instance's compositor; a session powers it too.
    NvTegraVic* compositor = nv_tegra_vic(*instance);
    CHECK(compositor != nullptr && compositor->running() && compositor->version() == NvTegraVicVersion::Vic40);
    if (compositor) {
      NvTegraVicSession session(*compositor);
      CHECK(session.open() == NvTegraVicSession::Error::None && nv_tegra_engine(*instance, host1x_class::kVic)->powered());
    }
    CHECK(!nv_tegra_engine(*instance, host1x_class::kVic)->powered());
  }
  CHECK(board.resources.all_off());
  CHECK(board.violations().empty());
}

void test_tegra234() {
  FakeNvTegraBoard board(NvTegraSoc::Tegra234);
  FakeNvTegraEngine jpg0(board.arena, &board.log), jpg1(board.arena, &board.log), nvdec(board.arena, &board.log), nvenc(board.arena, &board.log);
  board.extra_spaces[0x154c0000] = &nvenc;
  board.extra_spaces[0x15380000] = &jpg0;
  board.extra_spaces[0x15540000] = &jpg1;
  board.extra_spaces[0x15480000] = &nvdec;
  CountingFirmware firmware;
  FalconImageLayout plain;
  plain.vic = false;
  firmware.images["nvidia/tegra234/nvjpg.bin"] = make_falcon_image(plain);
  firmware.images["nvidia/tegra234/nvenc.bin"] = make_falcon_image(plain);
  board.firmware = &firmware;
  FakePlatformBus bus;
  (void)bus.add(board.device);
  (void)bus.add(engine_node("nvjpg@15380000", "nvidia,tegra234-nvjpg", 0x15380000, "nvjpg", nullptr, 0x6a));
  const uint32_t second = bus.add(engine_node("nvjpg@15540000", "nvidia,tegra234-nvjpg", 0x15540000, "nvjpg1", nullptr, 0x6b));
  bus.set_property(second, "nvidia,host1x-class", be32(0x07));
  driver::PlatformDevice dec = engine_node("nvdec@15480000", "nvidia,tegra234-nvdec", 0x15480000, "nvdec", "nvdec", 0x29);
  FakePlatformBus::add_reference(dec, RefKind::Clock, "fuse", 1, {2});
  FakePlatformBus::add_reference(dec, RefKind::Clock, "tsec_pka", 1, {3});
  const uint32_t dec_index = bus.add(dec);
  (void)bus.add(engine_node("nvenc@154c0000", "nvidia,tegra234-nvenc", 0x154c0000, "nvenc", "nvenc", 0x2a));
  bus.set_property(dec_index, "nvidia,bl-manifest-offset", be32(0x1000));
  bus.set_property(dec_index, "nvidia,os-code-offset", {0, 0, 0, 0, 0, 0x02, 0, 0});   // a two-cell value
  // A class property that does not belong to the engine: the node is left alone.
  const uint32_t odd = bus.add(engine_node("nvjpg@15600000", "nvidia,tegra234-nvjpg", 0x15600000, "nvjpg", nullptr, 0));
  bus.set_property(odd, "nvidia,host1x-class", be32(0x5d));

  driver::DriverRegistry registry;
  register_nv_tegra(registry);
  {
    driver::DriverHost host(registry, board.services());
    CHECK(host.start_platform_devices(bus).started == 1);
    driver::IDriverInstance* instance = host.instance(0);
    if (!instance) {
      CHECK(false);
      return;
    }
    const std::string status = instance->status();
    CHECK(status.find(", engines: nvjpg nvjpg1 nvdec nvenc") != std::string::npos);
    if (status.find(", engines: nvjpg nvjpg1 nvdec nvenc") == std::string::npos) printf("  status: %s\n", status.c_str());
    // The first NVJPG engine is the instance's JPEG decoding device; a session powers and boots it.
    CHECK(ends_with(status, "; NVJPG on tegra234: JPEG decode; NVENC on tegra234: H.264 and HEVC encode"));
    if (!ends_with(status, "; NVJPG on tegra234: JPEG decode; NVENC on tegra234: H.264 and HEVC encode")) printf("  status: %s\n", status.c_str());
    // The NVENC engine is the instance's H.264 encoding device, reached through the video codec device too; an encoder powers and boots it (no
    // engine model here: the probe takes the first interface revision, and the pictures fall back to the CPU).
    NvTegraNvencDevice* nvenc_device = nv_tegra_nvenc_device(*instance);
    CHECK(nvenc_device != nullptr && nvenc_device->can_encode(VideoCodec::H264) && instance->video_codec() != nullptr);
    if (nvenc_device && instance->video_codec()) {
      IVideoCodecDevice* codec = instance->video_codec();
      CHECK(codec->can_encode(VideoCodec::H264) && codec->can_decode(VideoCodec::Mpeg2) && codec->can_encode(VideoCodec::Hevc) && !codec->can_encode(VideoCodec::Av1));
      EncoderConfig ec;
      ec.codec = VideoCodec::H264;
      ec.width = ec.height = 32;
      ec.input = PixelFormat::I420;
      UniquePointer<IVideoEncoder> encoder = codec->create_encoder(ec);
      NvTegraEngine* enc_engine = nv_tegra_engine(*instance, host1x_class::kNvEnc);
      CHECK(encoder.get() != nullptr && enc_engine && enc_engine->powered() && nvenc.falcon_started && nvenc.violations.empty());
      ec.codec = VideoCodec::Hevc;
      UniquePointer<IVideoEncoder> hevc = codec->create_encoder(ec);
      CHECK(hevc.get() != nullptr && hevc->codec() == VideoCodec::Hevc);
      ec.codec = VideoCodec::Av1;
      CHECK(!codec->create_encoder(ec));
    }
    NvTegraJpegDevice* jpeg = nv_tegra_jpeg_device(*instance);
    CHECK(jpeg != nullptr && jpeg->can_decode(VideoCodec::Mjpeg) && !jpeg->can_decode(VideoCodec::Mpeg2));
    if (jpeg) {
      DecoderConfig dc;
      dc.codec = VideoCodec::Mjpeg;
      UniquePointer<IVideoDecoder> session = jpeg->create_decoder(dc);
      NvTegraEngine* jpg_engine = nv_tegra_engine(*instance, host1x_class::kNvJpg);
      CHECK(session.get() != nullptr && jpg_engine && jpg_engine->powered() && jpg0.falcon_started);
    }
    CHECK(!nv_tegra_engine(*instance, host1x_class::kNvJpg)->powered());
    NvTegraDrmDevice* drm = nv_tegra_drm_device(*instance);
    CHECK(drm != nullptr);
    if (!drm) return;
    NoUser user;
    NvTegraDrmFile file(*drm, user);
    uint32_t context = 0, version = 0;
    CHECK(channel_open(file, host1x_class::kNvJpg1, &context, &version) == 0 && version == 0x23);
    CHECK(jpg1.falcon_started && jpg1.reg(0x30) == 0x6b && jpg1.violations.empty() && jpg0.violations.empty());   // (jpg0 was booted by the JPEG session above)
    // NVDEC: no memory-controller service lends carveout 1 here.
    CHECK(channel_open(file, host1x_class::kNvDec, &context, &version) == E::kEnodev);
    NvTegraEngine* dec_engine = nv_tegra_engine(*instance, host1x_class::kNvDec);
    CHECK(dec_engine && std::string(dec_engine->status()) == "nvdec: carveout 1 unknown (memory controller)");
    if (dec_engine) {
      CHECK(dec_engine->config().boot_rom.bl_manifest == 0x1000 && dec_engine->config().boot_rom.os_code == 0x20000);
      CHECK(dec_engine->config().boot_rom.bl_code == 0 && dec_engine->config().stream_id == 0x29);
    }
    file.close();
  }
  CHECK(board.resources.all_off());
}

}  // namespace

int main() {
  test_tegra210();
  test_tegra234();
  if (g_failed) {
    printf("NvTegraEngineRegistrationTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("NvTegraEngineRegistrationTest: all passed\n");
  return 0;
}
