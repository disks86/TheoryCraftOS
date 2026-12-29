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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVideo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerGrEngine.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::nv_kepler {

namespace fal = nv_falcon;
using S = NvKeplerStatus;

namespace {

constexpr uint32_t kIntrStatus = 0x008, kIntrAck = 0x004, kIntrRoute = 0x01c, kCurrentChannel = 0x050;
constexpr uint32_t kChannelMask = 0x3fffffff;
constexpr uint64_t kBootstrapAlign = 256;     // 8.4 step 4
constexpr uint64_t kContextPage = 0x1000;     // 10.3: engine contexts are mapped in 4 KiB pages

constexpr NvKeplerVideoFacts kFacts[kNvKeplerVideoEngines] = {
    {0x084000, 0x95b1, 0x270, "msvld"},
    {0x085000, 0x95b2, 0x250, "mspdec"},
    {0x086000, 0x90b3, 0x260, "msppp"},
};

constexpr fal::NvFalconEngine falcon_engine(NvKeplerVideoEngine engine) {
  return engine == NvKeplerVideoEngine::Msvld    ? fal::NvFalconEngine::Msvld
         : engine == NvKeplerVideoEngine::Mspdec ? fal::NvFalconEngine::Mspdec
                                                 : fal::NvFalconEngine::Msppp;
}

constexpr NvKeplerContextEngine context_engine(NvKeplerVideoEngine engine) {
  return engine == NvKeplerVideoEngine::Msvld    ? NvKeplerContextEngine::Msvld
         : engine == NvKeplerVideoEngine::Mspdec ? NvKeplerContextEngine::Mspdec
                                                 : NvKeplerContextEngine::Msppp;
}

}  // namespace

const NvKeplerVideoFacts& nvk_video_facts(NvKeplerVideoEngine engine) {
  const uint32_t index = static_cast<uint32_t>(engine);
  return kFacts[index < kNvKeplerVideoEngines ? index : 0];
}

// --- Context (10.3)

NvKeplerStatus NvKeplerVideoContext::bind(NvKeplerVideoEngine engine, NvKeplerInstmem& instmem, NvKeplerVm& vm, NvKeplerChannel& channel) {
  if (bound() || !channel.live()) [[unlikely]] return S::BadState;
  const Optional<NvKeplerObject> object = instmem.allocate(kContextPage, kContextPage);
  if (!object.has_value()) [[unlikely]] return S::OutOfMemory;
  NvKeplerMapRequest request;
  request.bytes = kContextPage;
  request.physical = object.value().address;
  request.aperture = nv_memfifo::NvMemFifoAperture::Vram;
  request.page_shift = 12;
  request.privileged = false;
  NvKeplerMapping mapping;
  S status = vm.map(request, &mapping);
  if (status != S::Ok) [[unlikely]] {
    (void)instmem.release(object.value());
    return status;
  }
  status = instmem.flush();
  if (status == S::Ok) status = channel.bind_context(context_engine(engine), mapping.va);
  if (status != S::Ok) [[unlikely]] {
    (void)vm.unmap(&mapping);
    (void)instmem.release(object.value());
    return status;
  }
  engine_ = engine;
  instmem_ = &instmem;
  vm_ = &vm;
  channel_ = &channel;
  object_ = object.value();
  mapping_ = mapping;
  return S::Ok;
}

NvKeplerStatus NvKeplerVideoContext::unbind() {
  if (!bound()) [[unlikely]] return S::BadState;
  S status = S::Ok;
  if (channel_->live()) status = channel_->bind_context(context_engine(engine_), 0);
  release();
  return status;
}

void NvKeplerVideoContext::release() {
  if (!channel_) return;
  if (mapping_.valid()) (void)vm_->unmap(&mapping_);
  if (object_.valid()) (void)instmem_->release(object_);
  mapping_ = NvKeplerMapping{};
  object_ = NvKeplerObject{};
  channel_ = nullptr;
  vm_ = nullptr;
  instmem_ = nullptr;
}

// --- Bring-up (8.4)

void NvKeplerVideo::release_bootstrap() {
  if (bootstrap_.valid() && instmem_) (void)instmem_->release(bootstrap_);
  bootstrap_ = NvKeplerObject{};
}

NvKeplerStatus NvKeplerVideo::start(driver::IFirmwareSource* firmware, NvKeplerInstmem& instmem, uint32_t reset_bit) {
  stop();
  missing_.clear();
  if (chip_.chipset == 0 || !fal::nv_falcon_chip(chip_.chipset, &falcon_chip_)) [[unlikely]] return S::UnknownChip;
  fal::NvFalconConfig config;
  const fal::NvFalconStatus configured = fal::nv_falcon_config(falcon_chip_, falcon_engine(engine_), fal::NvFalconEngineSpec{}, &config);
  if (configured != fal::NvFalconStatus::Ok) [[unlikely]] return nvk_status_from_falcon(configured);
  if (config.base != nvk_video_facts(engine_).base) [[unlikely]] return S::BadState;   // the Falcon unit and 13.2 must agree
  if (reset_bit != 0) config.pmc_enable = reset_bit;                                     // PTOP's bit (5.3) over the fixed one
  // 7.3 left the engine enabled; a cleared bit means it was not (or it was fused off). (PMC_ENABLE may read all ones legitimately, 7.3
  // writes that value: a lost device shows at the falcon's first read below.)
  const uint32_t enable = bar0_.read32(0x000200);
  if (config.pmc_enable == 0 || (enable & config.pmc_enable) != config.pmc_enable) [[unlikely]] return S::BadState;

  // Step 3 first, so that a board without the firmware leaves the falcon untouched.
  ByteBuffer code(allocator_), data(allocator_);
  fal::NvFalconLegacyImages images;
  fal::NvFalconStatus status = fal::nv_falcon_legacy_read_firmware(firmware, chip_.chipset, config.base, code, data, &images, &missing_);
  if (status != fal::NvFalconStatus::Ok) [[unlikely]] return nvk_status_from_falcon(status);
  if (code.size() == 0 || (!images.self_bootstrap && (code.size() & 3) != 0) || (data.size() & 3) != 0) [[unlikely]] {
    return S::BadFirmware;
  }

  falcon_.emplace(bar0_, time_, config);
  engine_loader_.emplace(falcon_.value(), falcon_chip_);
  instmem_ = &instmem;
  // Steps 1-2.
  status = engine_loader_->init();
  if (status == fal::NvFalconStatus::Ok) {
    if (images.self_bootstrap) {
      // Step 4: the image in VRAM, 256-byte aligned, fetched by the falcon itself.
      const Optional<NvKeplerObject> object = instmem.allocate((code.size() + kBootstrapAlign - 1) & ~(kBootstrapAlign - 1), kBootstrapAlign);
      if (!object.has_value()) [[unlikely]] {
        engine_loader_->stop();
        engine_loader_.reset();
        falcon_.reset();
        return S::OutOfMemory;
      }
      bootstrap_ = object.value();
      (void)bootstrap_.view.first(code.size()).copy_from(code.view());   // (the object is at least code.size() bytes)
      const S flushed = instmem.flush();
      if (flushed != S::Ok) [[unlikely]] {
        engine_loader_->stop();
        release_bootstrap();
        engine_loader_.reset();
        falcon_.reset();
        return flushed;
      }
      status = engine_loader_->load_self_bootstrap(bootstrap_.address);
    } else {
      // Step 5.
      status = engine_loader_->load(code.view(), data.view());
    }
  }
  // Steps 6-7 (the Falcon unit's start writes the 5.6 values on Fermi and later: +0x010 and +0x01c = 0xfff2).
  if (status == fal::NvFalconStatus::Ok) status = engine_loader_->start();
  if (status != fal::NvFalconStatus::Ok) [[unlikely]] {
    engine_loader_->stop();
    release_bootstrap();
    engine_loader_.reset();
    falcon_.reset();
    return nvk_status_from_falcon(status);
  }
  missing_.clear();
  return S::Ok;
}

void NvKeplerVideo::stop() {
  if (engine_loader_.has_value()) {
    engine_loader_->stop();   // +0x048 &= ~3, +0x014 = 0xffffffff
    engine_loader_.reset();
  }
  release_bootstrap();
  falcon_.reset();
}

NvKeplerStatus NvKeplerVideo::intr(NvKeplerVideoIntr* out) {
  if (!out) [[unlikely]] return S::BadArgument;
  *out = NvKeplerVideoIntr{};
  if (!started()) [[unlikely]] return S::BadState;
  const uint32_t base = nvk_video_facts(engine_).base;
  const uint32_t stat = bar0_.read32(base + kIntrStatus);
  const uint32_t route = bar0_.read32(base + kIntrRoute);
  if (stat == 0xffffffffu || route == 0xffffffffu) [[unlikely]] return S::DeviceLost;
  const uint32_t pending = stat & route & ~(route >> 16);
  out->pending = pending;
  if (pending == 0) return S::Ok;
  out->instance = uint64_t{bar0_.read32(base + kCurrentChannel) & kChannelMask} << 12;
  out->halted = (pending & kNvKeplerVideoIntrHalt) != 0;
  out->engine = (pending & kNvKeplerVideoIntrEngine) != 0;
  out->other = pending & ~(kNvKeplerVideoIntrHalt | kNvKeplerVideoIntrEngine);
  bar0_.write32(base + kIntrAck, pending);
  return S::Ok;
}

}  // namespace hardware::nv_kepler
