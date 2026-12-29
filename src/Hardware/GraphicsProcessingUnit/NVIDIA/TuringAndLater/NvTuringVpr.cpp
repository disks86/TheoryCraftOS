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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringVpr.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Falcon/NvFalconVpr.hpp"

namespace hardware::nv_turing {

namespace {

using S = NvTuringVprStatus;
namespace fa = nv_falcon;

S from_falcon(fa::NvFalconStatus status) {
  switch (status) {
    case fa::NvFalconStatus::Ok: return S::Ok;
    case fa::NvFalconStatus::Timeout: return S::Timeout;
    case fa::NvFalconStatus::BadImage:
    case fa::NvFalconStatus::NoSignature: return S::BadImage;
    case fa::NvFalconStatus::FirmwareError: return S::IoError;
    case fa::NvFalconStatus::Unsupported: return S::Unsupported;
    case fa::NvFalconStatus::PrivBlocked: return S::Blocked;
    case fa::NvFalconStatus::DeviceLost: return S::Dead;
    case fa::NvFalconStatus::OutOfMemory: return S::OutOfMemory;
    default: return S::Failed;
  }
}

constexpr uint64_t kDmaUnit = 256;   // the GA102 DMA load moves 256-byte blocks (Falcon.md 7.4)

}  // namespace

const char* nv_turing_vpr_status_name(NvTuringVprStatus status) {
  switch (status) {
    case S::Ok: return "ok";
    case S::Unsupported: return "not on this chip";
    case S::Dead: return "device does not answer";
    case S::Blocked: return "VPR register blocked";
    case S::NoEngine: return "no NVDEC0";
    case S::BadImage: return "bad scrubber image";
    case S::OutOfMemory: return "out of memory";
    case S::IoError: return "VPR scrub failed";
    case S::Timeout: return "scrubber did not finish";
    case S::Failed: return "failed";
  }
  return "?";
}

NvTuringVprStatus nv_turing_vpr_scrub(const NvTuringChip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                      allocators::IAllocator& allocator, const NvTuringEngines& engines, ConstByteView scrubber,
                                      NvTuringVprResult* out) {
  *out = NvTuringVprResult{};
  if (chip.gsp_only()) [[unlikely]] return S::Unsupported;
  fa::NvFalconChip fchip;
  if (!fa::nv_falcon_chip(chip.chipset, &fchip)) [[unlikely]] return S::Unsupported;
  bool needed = false;
  if (const fa::NvFalconStatus s = fa::nv_falcon_vpr_scrub_needed(bar0, fchip, &needed); s != fa::NvFalconStatus::Ok) [[unlikely]] {
    return from_falcon(s);
  }
  if (!needed) return S::Ok;
  out->locked = true;
  if (scrubber.empty()) {
    out->image_missing = true;   // 7.2 step 2: nouveau only warns
    return S::Ok;
  }

  // NVDEC0: its PTOP base (Turing) and reset bit.
  const nv_memfifo::NvMemFifoEngine* nvdec = engines.find(chip, NvTuringEngineKind::Nvdec, 0);
  if (nvdec == nullptr) [[unlikely]] return S::NoEngine;
  fa::NvFalconEngineSpec spec;
  spec.ptop_base = nvdec->mmio_base;
  spec.enable_mask = nvdec->has_reset && nvdec->reset < 32 ? 1u << nvdec->reset : 0u;
  fa::NvFalconConfig config;
  if (const fa::NvFalconStatus s = fa::nv_falcon_config(fchip, fa::NvFalconEngine::Nvdec, spec, &config); s != fa::NvFalconStatus::Ok) [[unlikely]] {
    return s == fa::NvFalconStatus::BadArgument ? S::NoEngine : from_falcon(s);
  }

  const bool v2 = fchip.ga102_or_later;
  fa::NvFalconHsImage image;
  const fa::NvFalconStatus parsed = v2 ? fa::nv_falcon_parse_hs_v2(scrubber, &image) : fa::nv_falcon_parse_hs_v1(scrubber, &image);
  if (parsed != fa::NvFalconStatus::Ok) [[unlikely]] return S::BadImage;

  // The copy the falcon loads from: the signature is patched into it, so never the caller's file.
  const uint64_t bytes = (image.image.size() + kDmaUnit - 1) & ~(kDmaUnit - 1);
  driver::DmaBuffer copy;
  if (bytes == 0 || !copy.allocate(allocator, bytes, 4096, v2 ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere)) [[unlikely]] {
    return bytes == 0 ? S::BadImage : S::OutOfMemory;
  }
  if (!copy.view().first(image.image.size()).copy_from(image.image)) [[unlikely]] return S::Failed;

  fa::NvFalconVprScrub scrub;
  if (v2) {
    scrub.v2.image = &image;
    scrub.v2.image_bytes = copy.view();
    scrub.v2.boot.has_mailbox0 = true;   // mailbox 0 = 0 (7.2 step 2)
    scrub.v2.boot.mailbox0 = 0;
  } else {
    scrub.v1.image = &image;
    scrub.v1.image_bytes = copy.view().first(image.image.size());
    scrub.v1.boot.has_mailbox0 = true;
    scrub.v1.boot.mailbox0 = 0;
  }
  fa::NvFalcon falcon(bar0, time, config);
  fa::NvFalconBootResult boot;
  bool ran = false;
  const fa::NvFalconStatus status = fa::nv_falcon_vpr_scrub(falcon, fchip, scrub, &ran, &boot);
  out->ran = ran;
  out->mailbox0 = boot.mailbox0;
  return from_falcon(status);
}

}  // namespace hardware::nv_turing
