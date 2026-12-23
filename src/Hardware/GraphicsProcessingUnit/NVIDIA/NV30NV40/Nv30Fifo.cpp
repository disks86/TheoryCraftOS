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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Fifo.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoChannel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoFifoInit.hpp"

namespace hardware::nv_nv30 {

namespace mf = nv_memfifo;

namespace {
constexpr uint32_t kRamht = 0x002210;
constexpr uint32_t kCaches = 0x002500;
constexpr uint32_t kCache1Push1 = 0x003204;
constexpr uint32_t kNv40GrContext = 0x0032e0;
constexpr uint32_t kNv40MpegContext = 0x00330c;
constexpr uint32_t kRamfcGr = 0x38;
constexpr uint32_t kRamfcMpeg = 0x54;

inline uint32_t load(const uint32_t* p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
inline void store(uint32_t* p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
}  // namespace

// ---- Software objects ----

Nv30SoftwareObjects::Nv30SoftwareObjects() {
  for (Channel& c : channels_) {
    for (uint32_t& h : c.handles) store(&h, 0);
    store(&c.software_subchannels, 0);
    store(&c.page_flips, 0);
    store(&c.page_flip_data, 0);
  }
}

bool Nv30SoftwareObjects::add(uint32_t channel, uint32_t handle) {
  if (channel >= kNv30Channels || handle == 0) [[unlikely]] return false;
  for (uint32_t& h : channels_[channel].handles) {
    if (load(&h) == handle) return true;
  }
  for (uint32_t& h : channels_[channel].handles) {
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&h, &expected, handle, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return true;
  }
  return false;
}

void Nv30SoftwareObjects::remove(uint32_t channel, uint32_t handle) {
  if (channel >= kNv30Channels || handle == 0) [[unlikely]] return;
  for (uint32_t& h : channels_[channel].handles) {
    uint32_t expected = handle;
    (void)__atomic_compare_exchange_n(&h, &expected, 0, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
  }
}

void Nv30SoftwareObjects::clear_channel(uint32_t channel) {
  if (channel >= kNv30Channels) [[unlikely]] return;
  Channel& c = channels_[channel];
  for (uint32_t& h : c.handles) store(&h, 0);
  store(&c.software_subchannels, 0);
  store(&c.page_flips, 0);
}

uint32_t Nv30SoftwareObjects::take_page_flips(uint32_t channel, uint32_t* data) {
  if (channel >= kNv30Channels) [[unlikely]] return 0;
  Channel& c = channels_[channel];
  const uint32_t count = __atomic_exchange_n(&c.page_flips, 0, __ATOMIC_ACQ_REL);
  if (data) *data = load(&c.page_flip_data);
  return count;
}

bool Nv30SoftwareObjects::bind_object(uint32_t channel, uint32_t subchannel, uint32_t handle) {
  if (channel >= kNv30Channels || subchannel > 7) [[unlikely]] return false;
  Channel& c = channels_[channel];
  bool ours = false;
  for (uint32_t& h : c.handles) ours |= handle != 0 && load(&h) == handle;
  if (ours) {
    __atomic_fetch_or(&c.software_subchannels, 1u << subchannel, __ATOMIC_ACQ_REL);
  } else {
    // SET_OBJECT of something else on this subchannel: it is no longer the software object's.
    __atomic_fetch_and(&c.software_subchannels, ~(1u << subchannel), __ATOMIC_ACQ_REL);
  }
  return ours;
}

bool Nv30SoftwareObjects::method(uint32_t channel, uint32_t subchannel, uint32_t method, uint32_t data) {
  if (channel >= kNv30Channels || subchannel > 7) [[unlikely]] return false;
  Channel& c = channels_[channel];
  if ((load(&c.software_subchannels) & (1u << subchannel)) == 0) return false;   // the ENGINE-nibble rule
  if (method != kNv30MethodPageFlip) return false;                               // the NV10 software class has no other method
  store(&c.page_flip_data, data);
  __atomic_fetch_add(&c.page_flips, 1, __ATOMIC_ACQ_REL);
  return true;
}

// ---- PFIFO ----

Nv30Status Nv30Fifo::initialize(const Nv30Chip& chip, driver::IRegisterSpace& bar0, Nv30Instmem& instmem, const Nv30Objects& objects) {
  instmem_ = nullptr;
  if (!instmem.ready()) [[unlikely]] return Nv30Status::Unsupported;
  const Optional<uint32_t> ramht = objects.ramht_config();
  if (!ramht.has_value()) [[unlikely]] return Nv30Status::BadArgument;
  fifo_chip_ = instmem.fifo_chip();
  const mf::NvMemFifoWait wait = mf::nvmf_nv04_fifo_init(fifo_chip_, bar0, instmem.layout(), instmem.vram_bytes());
  if (wait != mf::NvMemFifoWait::Ok) [[unlikely]] return wait == mf::NvMemFifoWait::Unsupported ? Nv30Status::Unsupported : Nv30Status::BadArgument;
  // The two units compute the RAMHT word from the same layout; a difference is a bug in one of them.
  if (bar0.read32(kRamht) != ramht.value()) [[unlikely]] return Nv30Status::BadArgument;
  bar0_ = &bar0;
  chip_ = chip;
  instmem_ = &instmem;
  return Nv30Status::Ok;
}

Optional<uint32_t> Nv30Fifo::userd(uint32_t channel) const {
  if (!ready() || !channel_usable(channel)) [[unlikely]] return {};
  return chip_.rankine ? 0x800000u + channel * 0x10000u : 0xc00000u + channel * 0x1000u;
}

Optional<uint32_t> Nv30Fifo::ramfc_entry(uint32_t channel) const {
  if (!ready() || !channel_usable(channel)) [[unlikely]] return {};
  return instmem_->layout().ramfc_offset + channel * fifo_chip_.ramfc_bytes;
}

Nv30Status Nv30Fifo::start_channel(uint32_t channel, uint32_t pushbuf_object, uint32_t push_offset, bool big_endian) {
  const Optional<uint32_t> entry = ramfc_entry(channel);
  if (!entry.has_value()) [[unlikely]] return Nv30Status::BadArgument;
  const mf::NvMemFifoPraminLayout& layout = instmem_->layout();
  const ByteView ramfc = instmem_->shadow(layout.ramfc_offset, layout.ramfc_bytes);
  mf::NvMemFifoDmaChannel dma;
  dma.pushbuf_object = pushbuf_object;
  dma.pushbuf_offset = push_offset;
  dma.big_endian = big_endian;
  if (ramfc.empty() || !mf::nvmf_nv04_ramfc(fifo_chip_, ramfc, channel, dma)) [[unlikely]] return Nv30Status::BadArgument;
  if (!instmem_->commit(entry.value(), fifo_chip_.ramfc_bytes)) [[unlikely]] return Nv30Status::BadArgument;
  mf::NvMemFifoChannelRef ref;
  ref.id = channel;
  if (mf::nvmf_channel_enable(fifo_chip_, *bar0_, ref) != mf::NvMemFifoWait::Ok) [[unlikely]] return Nv30Status::BadArgument;
  return Nv30Status::Ok;
}

Nv30Status Nv30Fifo::stop_channel(uint32_t channel, bool free) {
  const Optional<uint32_t> entry = ramfc_entry(channel);
  if (!entry.has_value()) [[unlikely]] return Nv30Status::BadArgument;
  const mf::NvMemFifoPraminLayout& layout = instmem_->layout();
  const ByteView ramfc = instmem_->shadow(layout.ramfc_offset, layout.ramfc_bytes);
  // With CACHES = 0 no switch can save the channel's state under us: read the entry PFIFO last saved, so that the commit below writes it
  // back unchanged when the channel is not the loaded one.
  bar0_->write32(kCaches, 0);
  if (ramfc.empty() || !instmem_->refresh(entry.value(), fifo_chip_.ramfc_bytes)) [[unlikely]] {
    bar0_->write32(kCaches, 1);
    return Nv30Status::BadArgument;
  }
  if (mf::nvmf_nv04_channel_stop(fifo_chip_, *bar0_, ramfc, channel) != mf::NvMemFifoWait::Ok) [[unlikely]] return Nv30Status::BadArgument;
  if (free) instmem_->shadow(entry.value(), fifo_chip_.ramfc_bytes).fill(0);
  if (!instmem_->commit(entry.value(), fifo_chip_.ramfc_bytes)) [[unlikely]] return Nv30Status::BadArgument;
  return Nv30Status::Ok;
}

Nv30Status Nv30Fifo::bind_context(uint32_t channel, mf::NvMemFifoNv40Context engine, uint32_t instance) {
  if (!ready() || !chip_.curie) [[unlikely]] return Nv30Status::Unsupported;
  const Optional<uint32_t> entry = ramfc_entry(channel);
  if (!entry.has_value() || (instance & 0xf) != 0) [[unlikely]] return Nv30Status::BadArgument;
  if (engine == mf::NvMemFifoNv40Context::Mpeg && chip_.row.mpeg != Nv30MpegKind::Nv44) [[unlikely]] return Nv30Status::Unsupported;
  const bool graphics = engine == mf::NvMemFifoNv40Context::Graphics;
  const uint32_t value = instance >> 4;
  const uint32_t caches = bar0_->read32(kCaches);
  bar0_->write32(kCaches, 0);
  if ((bar0_->read32(kCache1Push1) & 31u) == channel) bar0_->write32(graphics ? kNv40GrContext : kNv40MpegContext, value);
  const bool ok = instmem_->write32(entry.value() + (graphics ? kRamfcGr : kRamfcMpeg), value);
  uint32_t check = 0;
  const bool flushed = ok && instmem_->read32(entry.value() + (graphics ? kRamfcGr : kRamfcMpeg), &check);
  bar0_->write32(kCaches, caches);
  return flushed ? Nv30Status::Ok : Nv30Status::BadArgument;
}

Nv30Status Nv30Fifo::pause(driver::ITimeSource& time) {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  switch (mf::nvmf_nv04_fifo_pause(fifo_chip_, *bar0_, time)) {
    case mf::NvMemFifoWait::Ok: return Nv30Status::Ok;
    case mf::NvMemFifoWait::Timeout: return Nv30Status::Timeout;
    case mf::NvMemFifoWait::NoDevice: return Nv30Status::NoDevice;
    default: return Nv30Status::BadArgument;
  }
}

Nv30Status Nv30Fifo::resume() {
  if (!ready()) [[unlikely]] return Nv30Status::Unsupported;
  return mf::nvmf_nv04_fifo_resume(fifo_chip_, *bar0_) ? Nv30Status::Ok : Nv30Status::BadArgument;
}

bool Nv30Fifo::interrupt(Nv30SoftwareObjects* software, Nv30FifoReport* report) {
  Nv30FifoReport r;
  if (!ready()) [[unlikely]] {
    *report = r;
    return false;
  }
  const uint32_t intr = bar0_->read32(mf::kNvmfPfifoIntr);
  if (intr == 0xffffffffu) [[unlikely]] {
    r.fifo.device_gone = true;
    *report = r;
    return false;
  }
  // Section 14: RUNOUT is logged and cleared, RUNOUT_OVERFLOW cleared; neither is disabled.
  const uint32_t runout = intr & bar0_->read32(mf::kNvmfPfifoIntrEnable) & (kNv30PfifoRunout | kNv30PfifoRunoutOverflow);
  if (runout != 0) {
    r.runout = runout;
    r.runout_channel = bar0_->read32(kCache1Push1) & 31u;
    bar0_->write32(mf::kNvmfPfifoIntr, runout);
  }
  if (!mf::nvmf_nv04_pfifo_intr(fifo_chip_, *bar0_, software, &r.fifo)) [[unlikely]] {
    *report = r;
    return false;
  }
  *report = r;
  return r.runout != 0 || r.fifo.status != 0;
}

}  // namespace hardware::nv_nv30
