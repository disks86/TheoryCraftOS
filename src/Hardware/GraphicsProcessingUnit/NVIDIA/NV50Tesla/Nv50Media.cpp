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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Media.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoBits.hpp"

namespace hardware::nv_nv50 {

namespace {
constexpr uint32_t kAllOnes = 0xffffffffu;
constexpr uint64_t kPollUs = 10;
}  // namespace

const char* nv50_media_status_name(Nv50MediaStatus status) {
  switch (status) {
    case Nv50MediaStatus::Ok: return "ok";
    case Nv50MediaStatus::Timeout: return "PMPEG: still busy 2 s after init";
    case Nv50MediaStatus::NoDevice: return "media engine: device does not answer";
    case Nv50MediaStatus::BadArgument: return "media engine: bad context image";
  }
  return "?";
}

// ---- PMPEG ----

Nv50MediaStatus nv50_mpeg_init(driver::IRegisterSpace& bar0, driver::ITimeSource& time) {
  bar0.write32(kMpegEnable, 0);
  bar0.write32(kMpegUnk314, 0x100);
  bar0.write32(kMpegCtxswAck, 0x1a);
  bar0.write32(kMpegUnk220, 0x44);
  bar0.write32(kMpegConfig, kMpegConfigValue);
  bar0.write32(kMpegUnk390, 0);
  bar0.write32(kMpegUnk394, 0);
  bar0.write32(kMpegUnk398, 0);
  const uint32_t enable = bar0.read32(kMpegEnable);
  if (enable == kAllOnes) [[unlikely]] return Nv50MediaStatus::NoDevice;
  bar0.write32(kMpegEnable, enable | 1u);
  bar0.write32(kMpegIntr, kAllOnes);
  bar0.write32(kMpegIntrEn, kAllOnes);
  uint32_t last = 0;
  if (!bar0.poll32(kMpegStatus, 1u, 0, time, kMediaIdleTimeoutUs, kPollUs, &last)) [[unlikely]] {
    return last == kAllOnes ? Nv50MediaStatus::NoDevice : Nv50MediaStatus::Timeout;
  }
  return Nv50MediaStatus::Ok;
}

void nv50_mpeg_fini(driver::IRegisterSpace& bar0) { bar0.write32(kMpegIntrEn, 0); }

Nv50MediaStatus nv50_mpeg_context_fill(ByteView image) {
  if (image.size() < kMpegContextBytes) [[unlikely]] return Nv50MediaStatus::BadArgument;
  if (!nv_memfifo::nvmf_store32(image, 0x70, kMpegContextWord70) || !nv_memfifo::nvmf_store32(image, 0x7c, kMpegContextWord7c)) [[unlikely]] {
    return Nv50MediaStatus::BadArgument;
  }
  return Nv50MediaStatus::Ok;
}

bool nv50_mpeg_intr(driver::IRegisterSpace& bar0, Nv50MpegInterrupt* out) {
  Nv50MpegInterrupt r;
  r.status = bar0.read32(kMpegIntr);
  if (r.status == 0 || r.status == kAllOnes) {
    if (out) *out = r;
    return false;
  }
  r.type = bar0.read32(kMpegType);
  r.method = bar0.read32(kMpegMethod);
  r.data = bar0.read32(kMpegData);
  r.unhandled = r.status;
  if ((r.status & kMpegIntrBind) && r.type == kMpegTypeBind && r.method == 0) {
    // The first bind of an object: answered, and not an error.
    bar0.write32(kMpegBindAck, 0x100);
    r.bind = true;
    r.unhandled &= ~kMpegIntrBind;
  }
  bar0.write32(kMpegIntr, r.status);
  bar0.write32(kMpegType, 1);
  if (out) *out = r;
  return true;
}

// ---- PCRYPT ----

void nv50_crypt_init(driver::IRegisterSpace& bar0) {
  bar0.write32(kCryptIntr, kAllOnes);
  bar0.write32(kCryptIntrEn, kCryptIntrEnValue);
  bar0.write32(kCryptUnk00c, kCryptUnk00cValue);
}

void nv50_crypt_fini(driver::IRegisterSpace& bar0) { bar0.write32(kCryptIntrEn, 0); }

const char* nv50_crypt_error_name(uint32_t errors) {
  if (errors & kCryptInvalidState) return "INVALID_STATE";
  if (errors & kCryptIllegalMethod) return "ILLEGAL_MTHD";
  if (errors & kCryptIllegalClass) return "ILLEGAL_CLASS";
  if (errors & kCryptFault) return "FAULT";
  if (errors & kCryptQuery) return "QUERY";
  return errors != 0 ? "unknown" : "none";
}

bool nv50_crypt_intr(driver::IRegisterSpace& bar0, Nv50CryptInterrupt* out) {
  Nv50CryptInterrupt r;
  r.status = bar0.read32(kCryptIntr);
  if (r.status == 0 || r.status == kAllOnes) {
    if (out) *out = r;
    return false;
  }
  r.method = bar0.read32(kCryptMethod);
  r.data = bar0.read32(kCryptData);
  r.instance = uint64_t{bar0.read32(kCryptChannel) & 0x7fffffffu} << 12;
  r.query = (r.status & kCryptQuery) != 0;
  r.errors = r.status & ~kCryptQuery;
  bar0.write32(kCryptIntr, r.status);
  bar0.write32(kCryptUnk00c, kCryptUnk00cValue);
  if (out) *out = r;
  return true;
}

}  // namespace hardware::nv_nv50
