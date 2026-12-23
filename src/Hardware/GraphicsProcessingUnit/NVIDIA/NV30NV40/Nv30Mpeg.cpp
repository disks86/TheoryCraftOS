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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Mpeg.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

namespace hardware::nv_nv30 {

namespace {
// PMPEG (section 5).
constexpr uint32_t kUnknownE0 = 0x00b0e0;
constexpr uint32_t kUnknownE8 = 0x00b0e8;
constexpr uint32_t kIntr = 0x00b100;
constexpr uint32_t kIntrEn = 0x00b140;
constexpr uint32_t kStatus = 0x00b200;
constexpr uint32_t kErrorStatus = 0x00b210;
constexpr uint32_t kErrorCmd = 0x00b214;
constexpr uint32_t kErrorMmio = 0x00b218;
constexpr uint32_t kErrorMemory = 0x00b21c;
constexpr uint32_t kCompatMode = 0x00b220;
constexpr uint32_t kTrapType = 0x00b230;
constexpr uint32_t kTrapMethod = 0x00b234;
constexpr uint32_t kTrapData = 0x00b238;
constexpr uint32_t kConfig = 0x00b300;
constexpr uint32_t kInstance = 0x00b308;
constexpr uint32_t kUnknown314 = 0x00b314;
constexpr uint32_t kContextCurrent = 0x00b318;
constexpr uint32_t kCmdLimit = 0x00b324;
constexpr uint32_t kEnable = 0x00b32c;
constexpr uint32_t kCmdBase = 0x00b334;
constexpr uint32_t kDataBase = 0x00b360;
constexpr uint32_t kDataLimit = 0x00b364;
constexpr uint32_t kImageBase = 0x00b370;
constexpr uint32_t kImageLimit = 0x00b374;

constexpr uint32_t kCompatNv31 = 0x31;
constexpr uint32_t kContextValid = 0x80000000u;
constexpr uint64_t kPollUs = 10;
}  // namespace

Optional<Nv30MpegDma> nv30_mpeg_decode_dma(uint32_t word0, uint32_t word1, uint32_t word2) {
  const uint32_t target = (word0 >> 16) & 3u;
  if ((word0 & (1u << 13)) == 0 || target == 1) [[unlikely]] return {};
  Nv30MpegDma dma;
  dma.base = (word2 & 0xfffff000u) | word0 >> 20;
  dma.size = uint64_t{word1} + 1;
  dma.target = target;
  return dma;
}

Nv30Status Nv30Mpeg::initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Instmem& instmem, driver::ITimeSource& time) {
  if (!chip.has_mpeg) [[unlikely]] return Nv30Status::Unsupported;
  if (!instmem.ready()) [[unlikely]] return Nv30Status::BadArgument;
  chip_ = chip;
  bar0_ = &bar0;
  owner_ = kNv30Channels;
  const Nv30Status status = run_init(time);
  if (status != Nv30Status::Ok) [[unlikely]] {
    bar0_ = nullptr;
    return status;
  }
  instmem_ = &instmem;
  return Nv30Status::Ok;
}

Nv30Status Nv30Mpeg::run_init(driver::ITimeSource& time) {
  driver::IRegisterSpace& r = *bar0_;
  r.write32(kUnknownE0, 0x20);
  r.write32(kUnknownE8, 0x20);
  r.write32(kEnable, 0);
  r.write32(kUnknown314, 0x100);
  // "0xb220 = 0x31 (Rankine/NV40 MPEG)": the NV44 engine is not given the compatibility mode (status file).
  if (chip_.row.mpeg != Nv30MpegKind::Nv44) r.write32(kCompatMode, kCompatNv31);
  r.write32(kConfig, kNv30MpegConfigInit);
  r.set_bits32(kEnable, 1u);
  r.write32(kIntr, 0xffffffffu);
  r.write32(kIntrEn, 0xffffffffu);
  if (!r.poll32(kStatus, 1u, 0, time, kNv30WaitUs, kPollUs)) [[unlikely]] {
    r.write32(kIntrEn, 0);
    r.write32(kEnable, 0);
    return Nv30Status::Timeout;
  }
  return Nv30Status::Ok;
}

void Nv30Mpeg::shutdown() {
  if (!ready()) return;
  bar0_->write32(kIntrEn, 0);
  bar0_->clear_bits32(kEnable, 1u);
  owner_ = kNv30Channels;
  instmem_ = nullptr;
  bar0_ = nullptr;
}

Nv30Status Nv30Mpeg::reset(driver::ITimeSource& time) {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  bar0_->clear_bits32(reg::kPmcEnable, reg::kEnablePmpeg);
  (void)bar0_->read32(reg::kPmcEnable);   // posted: the engine sees the 0 before the 1
  bar0_->set_bits32(reg::kPmcEnable, reg::kEnablePmpeg);
  return run_init(time);
}

Nv30Status Nv30Mpeg::claim(uint32_t channel) {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  if (chip_.row.mpeg == Nv30MpegKind::Nv44) [[unlikely]] return Nv30Status::Unsupported;
  if (channel >= kNv30Channels - 1) [[unlikely]] return Nv30Status::BadArgument;
  if (owner_ != kNv30Channels && owner_ != channel) return Nv30Status::Busy;
  owner_ = channel;
  return Nv30Status::Ok;
}

void Nv30Mpeg::release(uint32_t channel) {
  if (owner_ == channel) owner_ = kNv30Channels;
}

Nv30Status Nv30Mpeg::create_context(uint32_t channel, Nv30Fifo& fifo, uint32_t* instance) {
  if (!ready() || chip_.row.mpeg != Nv30MpegKind::Nv44) [[unlikely]] return Nv30Status::Unsupported;
  if (channel >= kNv30Channels - 1 || !instance) [[unlikely]] return Nv30Status::BadArgument;
  const Optional<uint32_t> at = instmem_->allocate(Nv30InstRegion::Contexts, kNv30MpegContextBytes, 16);
  if (!at.has_value()) [[unlikely]] return Nv30Status::OutOfMemory;
  const uint32_t base = at.value();
  bool ok = instmem_->fill(base, kNv30MpegContextBytes, 0);
  ok = ok && instmem_->write32(base + kNv30MpegContextConfigOffset, kNv30MpegConfigInit);
  uint32_t check = 0;
  ok = ok && instmem_->read32(base + kNv30MpegContextConfigOffset, &check);
  ok = ok && fifo.bind_context(channel, nv_memfifo::NvMemFifoNv40Context::Mpeg, base) == Nv30Status::Ok;
  if (!ok) [[unlikely]] {
    (void)instmem_->release(base);
    return Nv30Status::BadArgument;
  }
  *instance = base;
  return Nv30Status::Ok;
}

Nv30Status Nv30Mpeg::destroy_context(uint32_t channel, uint32_t instance, Nv30Fifo& fifo) {
  if (!ready() || chip_.row.mpeg != Nv30MpegKind::Nv44) [[unlikely]] return Nv30Status::Unsupported;
  if (channel >= kNv30Channels - 1 || (instance & 0xf) != 0) [[unlikely]] return Nv30Status::BadArgument;
  driver::IRegisterSpace& r = *bar0_;
  r.clear_bits32(kEnable, 1u);
  if (r.read32(kContextCurrent) == (kContextValid | instance >> 4)) r.clear_bits32(kContextCurrent, kContextValid);
  r.set_bits32(kEnable, 1u);
  if (fifo.bind_context(channel, nv_memfifo::NvMemFifoNv40Context::Mpeg, 0) != Nv30Status::Ok) [[unlikely]] return Nv30Status::BadArgument;
  return instmem_->release(instance) ? Nv30Status::Ok : Nv30Status::BadArgument;
}

bool Nv30Mpeg::handle_dma_method(uint32_t method, uint32_t data, Nv30MpegReport* out) {
  if (method != kNv30MpegDmaCmd && method != kNv30MpegDmaData && method != kNv30MpegDmaImage) [[unlikely]] {
    out->fault = Nv30MpegTrapFault::UnknownMethod;
    return false;
  }
  // The data is the object's instance address >> 4.
  uint32_t words[3] = {};
  const bool fits = data < (1u << 28);
  for (uint32_t i = 0; i < 3 && fits; ++i) {
    if (!instmem_->read32((data << 4) + 4 * i, &words[i])) [[unlikely]] {
      out->fault = Nv30MpegTrapFault::BadObject;
      return false;
    }
  }
  const Optional<Nv30MpegDma> dma = fits ? nv30_mpeg_decode_dma(words[0], words[1], words[2]) : Optional<Nv30MpegDma>{};
  if (!dma.has_value()) [[unlikely]] {
    out->fault = Nv30MpegTrapFault::BadObject;
    return false;
  }
  const Nv30MpegDma& d = dma.value();
  // The size register takes size - 1 limits up to 32 bits; a 4 GiB object is written as 0 (size word1 + 1 wraps): keep word1's value.
  const uint32_t size = static_cast<uint32_t>(d.size);
  driver::IRegisterSpace& r = *bar0_;
  const bool rankine = chip_.rankine;
  // The target into CONFIG: Rankine has one bit per buffer (set for a GART target), Curie the two-bit target itself.
  switch (method) {
    case kNv30MpegDmaCmd:
      if (rankine) {
        (void)r.update32(kConfig, 1u << 16, d.target != 0 ? 1u << 16 : 0);
      } else {
        (void)r.update32(kConfig, 3u << 16, d.target << 16);
      }
      r.write32(kCmdBase, d.base);
      r.write32(kCmdLimit, size);
      break;
    case kNv30MpegDmaData:
      if (rankine) {
        (void)r.update32(kConfig, 1u << 17, d.target != 0 ? 1u << 17 : 0);
      } else {
        (void)r.update32(kConfig, 3u << 18, d.target << 18);
      }
      r.write32(kDataBase, d.base);
      r.write32(kDataLimit, size);
      break;
    default:   // DMA_IMAGE
      if (d.target != 0) [[unlikely]] {
        out->fault = Nv30MpegTrapFault::ImageNotVram;
        return false;
      }
      r.write32(kImageBase, d.base);
      r.write32(kImageLimit, size);
      break;
  }
  out->dma = d;
  return true;
}

bool Nv30Mpeg::interrupt(Nv30MpegReport* report) {
  Nv30MpegReport out;
  if (!ready()) [[unlikely]] {
    *report = out;
    return false;
  }
  driver::IRegisterSpace& r = *bar0_;
  const uint32_t raw = r.read32(kIntr);
  if (raw == 0xffffffffu) [[unlikely]] {
    out.device_gone = true;
    *report = out;
    return false;
  }
  const uint32_t intr = raw & r.read32(kIntrEn);
  if (intr == 0) {
    *report = out;
    return false;
  }
  out.intr = intr;
  out.trap_type = r.read32(kTrapType);
  out.trap_method = r.read32(kTrapMethod);
  out.trap_data = r.read32(kTrapData);
  uint32_t unhandled = intr & ~(kNv30MpegIntrSync | kNv30MpegIntrFetchDone | kNv30MpegIntrError | kNv30MpegIntrFifoErr);
  out.sync = (intr & kNv30MpegIntrSync) != 0;
  out.fetch_done = (intr & kNv30MpegIntrFetchDone) != 0;
  if ((intr & kNv30MpegIntrError) != 0) {
    out.error = true;
    out.error_status = r.read32(kErrorStatus);
    out.error_cmd = r.read32(kErrorCmd);
    out.error_mmio_address = r.read32(kErrorMmio);
    out.error_memory_address = r.read32(kErrorMemory);
  }
  if ((intr & kNv30MpegIntrFifoErr) != 0) {
    const uint32_t type = out.trap_type & 0x30u;
    if (type == kNv30MpegTrapBind && out.trap_method == 0) {
      // The object bind: INSTANCE is mask-written with an empty mask (read and written back unchanged, status file).
      r.write32(kInstance, r.read32(kInstance));
      out.trap_handled = true;
    } else if (type == kNv30MpegTrapMethod) {
      out.trap_handled = handle_dma_method(out.trap_method, out.trap_data, &out);
    } else {
      out.fault = Nv30MpegTrapFault::UnknownType;
    }
    if (!out.trap_handled) unhandled |= kNv30MpegIntrFifoErr;
  }
  out.unhandled = unhandled;
  r.write32(kIntr, intr);
  r.write32(kTrapType, 1);   // release the engine
  *report = out;
  return true;
}

Nv30Status Nv30Mpeg::wait_idle(driver::ITimeSource& time) {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  return bar0_->poll32(kStatus, 1u, 0, time, kNv30WaitUs, kPollUs) ? Nv30Status::Ok : Nv30Status::Timeout;
}

Nv30Status Nv30Mpeg::suspend(driver::ITimeSource& time) {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  bar0_->clear_bits32(kEnable, 1u);
  const Nv30Status idle = wait_idle(time);
  bar0_->write32(kIntrEn, 0);
  return idle;
}

}  // namespace hardware::nv_nv30
