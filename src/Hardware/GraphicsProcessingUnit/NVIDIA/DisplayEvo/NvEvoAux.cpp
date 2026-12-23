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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoAux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoRegisters.hpp"

namespace hardware::nv_evo {

namespace {

using I = NvEvoI2cImpl;

constexpr bool has_aux(I impl) { return impl == I::G94 || impl == I::Gf119 || impl == I::Gk104 || impl == I::Gk110 || impl == I::Gm200; }

// Control word fields (12.11.1, 12.11.2).
constexpr uint32_t kCtrlLength = 0x0001f1ffu;      // the bits step 5 replaces: length 3:0 (and 7:4 on GM200), address-only 8, type 15:12, start 16
constexpr uint32_t kCtrlAddressOnly = 0x100u;
constexpr uint32_t kCtrlStart = 0x00010000u;
constexpr uint32_t kCtrlReset = 0x80000000u;
constexpr uint32_t kCtrlRequestRm = 0x00100000u;   // semaphore code 1: the driver
// Status fields.
constexpr uint32_t kStatBytes = 0x1fu;
constexpr uint32_t kStatTimeout = 0x100u;
constexpr uint32_t kStatErrors = 0xe00u;           // bits 11:9: receive, sink status, no-stop errors
constexpr uint32_t kStatSinkPresent = 0x10000000u;
constexpr uint32_t kAutoDpcdEnable = 0x10000u;

struct CtrlMasks {
  uint32_t busy;      // step 1: wait for these to be clear
  uint32_t request;   // the semaphore request field
  uint32_t grant;     // the semaphore grant field
  uint32_t release;   // step 11
};
constexpr CtrlMasks kG94Masks{0x03010000u, 0x00300000u, 0x03000000u, 0x00310000u};
// GM200 widens the request and grant fields to 3 bits (22:20, 26:24); the grant mask is taken from the field width (12.11.1).
constexpr CtrlMasks kGm200Masks{0x07010000u, 0x00700000u, 0x07000000u, 0x00710000u};

}  // namespace

uint32_t nv_evo_aux_channels(const NvEvoChip& chip) {
  if (!has_aux(chip.i2c)) return 0;
  return chip.i2c == I::Gm200 ? 8u : 4u;
}

uint32_t nv_evo_aux_base(const NvEvoChip& chip, uint32_t ch) { return chip.i2c == I::Gm200 ? aux::gm200_base(ch) : aux::g94_base(ch); }

NvEvoStatus nv_evo_pad_mode(driver::IRegisterSpace& bar0, const NvEvoChip& chip, uint32_t pad, NvEvoPadMode mode) {
  if (!has_aux(chip.i2c)) [[unlikely]] return NvEvoStatus::Unsupported;   // GF117 and the chips without AUX have no shared pads
  if (pad >= nv_evo_aux_channels(chip)) [[unlikely]] return NvEvoStatus::BadArgument;
  const uint32_t base = nv_evo_aux_base(chip, pad);
  switch (mode) {
    case NvEvoPadMode::Off:
      bar0.set_bits32(base + aux::kPadEnable, 1u);
      return NvEvoStatus::Ok;
    case NvEvoPadMode::I2c:
      bar0.update32(base + aux::kPadControl, 0xc003u, 0xc001u);
      bar0.clear_bits32(base + aux::kPadEnable, 1u);
      return NvEvoStatus::Ok;
    case NvEvoPadMode::Aux:
      bar0.update32(base + aux::kPadControl, 0xc003u, 0x0002u);
      bar0.clear_bits32(base + aux::kPadEnable, 1u);
      return NvEvoStatus::Ok;
  }
  return NvEvoStatus::BadArgument;
}

NvEvoAux::NvEvoAux(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvEvoChip& chip, uint32_t channel, bool shared_pad, bool gsp_rm)
    : bar0_(bar0),
      time_(time),
      chip_(chip),
      channel_(channel),
      base_(nv_evo_aux_base(chip, channel)),
      shared_pad_(shared_pad),
      gsp_rm_(gsp_rm),
      gm200_(chip.i2c == I::Gm200),
      auto_dpcd_(chip.i2c == I::Gk110 || chip.i2c == I::Gm200) {}

NvEvoStatus NvEvoAux::usable() const {
  if (!has_aux(chip_.i2c)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_rm_ && gm200_) [[unlikely]] return NvEvoStatus::GspOwned;
  if (channel_ >= nv_evo_aux_channels(chip_)) [[unlikely]] return NvEvoStatus::BadArgument;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAux::acquire() {
  const CtrlMasks& m = gm200_ ? kGm200Masks : kG94Masks;
  const uint32_t ctrl = base_ + aux::kControl;
  uint32_t last = 0;
  if (!bar0_.poll32(ctrl, m.busy, 0, time_, kAcquireUs, kPollUs, &last)) [[unlikely]] {
    return last == 0xffffffffu ? NvEvoStatus::DeviceLost : NvEvoStatus::Timeout;
  }
  bar0_.update32(ctrl, m.request, kCtrlRequestRm);
  if (!bar0_.poll32(ctrl, m.grant, 0x01000000u, time_, kAcquireUs, kPollUs, &last)) [[unlikely]] {
    bar0_.update32(ctrl, m.release, 0);   // withdraw the request
    return last == 0xffffffffu ? NvEvoStatus::DeviceLost : NvEvoStatus::Timeout;
  }
  return NvEvoStatus::Ok;
}

void NvEvoAux::release() {
  const CtrlMasks& m = gm200_ ? kGm200Masks : kG94Masks;
  bar0_.update32(base_ + aux::kControl, m.release, 0);
  if (auto_dpcd_ && auto_dpcd_was_on_) bar0_.set_bits32(base_ + aux::kAutoDpcd, kAutoDpcdEnable);
  auto_dpcd_was_on_ = false;
}

NvEvoStatus NvEvoAux::attempt(uint8_t type, uint32_t address, ConstByteView write, ByteView read, NvEvoAuxResult& out) {
  const uint32_t size = static_cast<uint32_t>(write.empty() ? read.size() : write.size());
  // Step 4: the write data, little-endian words.
  for (uint32_t word = 0; word * 4u < write.size(); ++word) {
    uint32_t value = 0;
    for (uint32_t b = 0; b < 4u && word * 4u + b < write.size(); ++b) value |= uint32_t(write[word * 4u + b]) << (b * 8u);
    bar0_.write32(base_ + aux::kWriteData + word * 4u, value);
  }
  // Steps 5 to 7: control word, address, reset pulse.
  const uint32_t ctrl_reg = base_ + aux::kControl;
  uint32_t ctrl = bar0_.read32(ctrl_reg);
  if (ctrl == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  ctrl = (ctrl & ~kCtrlLength) | uint32_t(type & 0xfu) << 12 | (size ? size - 1u : kCtrlAddressOnly);
  bar0_.write32(base_ + aux::kAddress, address);
  bar0_.write32(ctrl_reg, ctrl | kCtrlReset);
  bar0_.write32(ctrl_reg, ctrl);
  // Step 9: start, wait for the busy bit to clear.
  bar0_.write32(ctrl_reg, ctrl | kCtrlStart);
  uint32_t last = 0;
  if (!bar0_.poll32(ctrl_reg, kCtrlStart, 0, time_, kTransferUs, kPollUs, &last)) [[unlikely]] {
    return last == 0xffffffffu ? NvEvoStatus::DeviceLost : NvEvoStatus::BusError;
  }
  // Step 10: status.
  const uint32_t stat = bar0_.read32(base_ + aux::kStatus);
  if (stat == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (stat & (kStatTimeout | kStatErrors)) [[unlikely]] return NvEvoStatus::BusError;
  out.reply = (stat >> 16) & 0xfu;
  const uint32_t got = stat & kStatBytes;
  out.bytes = static_cast<uint8_t>(got < read.size() ? got : read.size());
  for (uint32_t word = 0; word * 4u < out.bytes; ++word) {
    const uint32_t value = bar0_.read32(base_ + aux::kReadData + word * 4u);
    for (uint32_t b = 0; b < 4u && word * 4u + b < out.bytes; ++b) read[word * 4u + b] = static_cast<uint8_t>(value >> (b * 8u));
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAux::transaction(uint8_t type, uint32_t address, ConstByteView write, ByteView read, bool retry, NvEvoAuxResult& out) {
  out = {};
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (!write.empty() && !read.empty()) [[unlikely]] return NvEvoStatus::BadArgument;
  if (write.size() > kMaxBytes || read.size() > kMaxBytes || address > 0xfffffu) [[unlikely]] return NvEvoStatus::BadArgument;
  // Address-only transactions exist from GF119 (12.11.2).
  if (write.empty() && read.empty() && chip_.i2c == I::G94) [[unlikely]] return NvEvoStatus::Unsupported;

  if (shared_pad_) {
    if (const NvEvoStatus s = nv_evo_pad_mode(bar0_, chip_, channel_, NvEvoPadMode::Aux); s != NvEvoStatus::Ok) [[unlikely]] return s;
  }
  if (const NvEvoStatus s = acquire(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  // Step 2: a sink must be plugged.
  const uint32_t stat = bar0_.read32(base_ + aux::kStatus);
  if (stat == 0xffffffffu) [[unlikely]] {
    release();
    return NvEvoStatus::DeviceLost;
  }
  if ((stat & kStatSinkPresent) == 0) [[unlikely]] {
    release();
    return NvEvoStatus::NoDevice;
  }
  // Step 3: auto-DPCD off for a manual transaction (GK110+), remembered for the release.
  if (auto_dpcd_) {
    auto_dpcd_was_on_ = (bar0_.read32(base_ + aux::kAutoDpcd) & kAutoDpcdEnable) != 0;
    bar0_.clear_bits32(base_ + aux::kAutoDpcd, kAutoDpcdEnable);
  }
  const uint32_t tries = retry ? kRetries : 1u;
  NvEvoStatus result = NvEvoStatus::BusError;
  for (uint32_t attempt_index = 0; attempt_index < tries; ++attempt_index) {
    if (attempt_index != 0) time_.delay_us(kRetryDelayUs);   // step 8
    ++out.attempts;
    result = attempt(type, address, write, read, out);
    if (result == NvEvoStatus::DeviceLost) [[unlikely]] break;
    if (result == NvEvoStatus::Ok && out.reply == aux_reply::kAck) break;
  }
  release();
  return result;
}

NvEvoStatus NvEvoAux::read_dpcd(uint32_t address, ByteView out) {
  uint64_t done = 0;
  while (done < out.size()) {
    const uint64_t left = out.size() - done;
    ByteView chunk = out.subview(done, left < kMaxBytes ? left : kMaxBytes);
    if (address > 0xfffffu - done) [[unlikely]] return NvEvoStatus::BadArgument;
    NvEvoAuxResult r;
    const NvEvoStatus s = transaction(aux_request::kNativeRead, address + static_cast<uint32_t>(done), ConstByteView(), chunk, true, r);
    if (s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (r.reply == aux_reply::kNack) [[unlikely]] return NvEvoStatus::Nack;
    if (r.reply != aux_reply::kAck || r.bytes == 0) [[unlikely]] return NvEvoStatus::BusError;
    done += r.bytes;   // a sink may answer with fewer bytes; the rest is asked for again
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAux::write_dpcd(uint32_t address, ConstByteView data) {
  uint64_t done = 0;
  while (done < data.size()) {
    const uint64_t left = data.size() - done;
    ConstByteView chunk = data.subview(done, left < kMaxBytes ? left : kMaxBytes);
    if (address > 0xfffffu - done) [[unlikely]] return NvEvoStatus::BadArgument;
    NvEvoAuxResult r;
    const NvEvoStatus s = transaction(aux_request::kNativeWrite, address + static_cast<uint32_t>(done), chunk, ByteView(), true, r);
    if (s != NvEvoStatus::Ok) [[unlikely]] return s;
    if (r.reply == aux_reply::kNack) [[unlikely]] return NvEvoStatus::Nack;
    if (r.reply != aux_reply::kAck) [[unlikely]] return NvEvoStatus::BusError;
    done += chunk.size();
  }
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAux::i2c_chunk(uint8_t type, uint8_t address, ConstByteView write, ByteView read, uint8_t& got) {
  NvEvoAuxResult r;
  got = 0;
  const NvEvoStatus s = transaction(type, address, write, read, true, r);
  if (s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (r.reply == aux_reply::kNack || r.reply == aux_reply::kI2cNack) [[unlikely]] return NvEvoStatus::Nack;
  if (r.reply != aux_reply::kAck) [[unlikely]] return NvEvoStatus::BusError;
  got = r.bytes;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAux::i2c_xfer(ArrayView<const II2cBus::Message> messages) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const bool address_only = chip_.i2c != I::G94;
  for (const II2cBus::Message& m : messages) {
    if (m.address > 0x7fu) [[unlikely]] return NvEvoStatus::BadArgument;
    if (m.data.empty() && !address_only) [[unlikely]] return NvEvoStatus::Unsupported;
  }
  NvEvoStatus result = NvEvoStatus::Ok;
  bool open = false;   // a chunk with MOT went out: the sink's I2C transaction is still running
  for (uint64_t i = 0; i < messages.size() && result == NvEvoStatus::Ok; ++i) {
    const II2cBus::Message& m = messages[i];
    const bool last_message = i + 1 == messages.size();
    const uint8_t base_type = m.read ? aux_request::kI2cRead : aux_request::kI2cWrite;
    if (m.data.empty()) {
      uint8_t got = 0;
      result = i2c_chunk(static_cast<uint8_t>(base_type | (last_message ? 0u : aux_request::kMot)), m.address, ConstByteView(), ByteView(), got);
      open = result == NvEvoStatus::Ok && !last_message;
      continue;
    }
    uint64_t done = 0;
    while (done < m.data.size()) {
      const uint64_t left = m.data.size() - done;
      const uint64_t n = left < kMaxBytes ? left : kMaxBytes;
      const bool last_chunk = last_message && done + n == m.data.size();
      const uint8_t type = static_cast<uint8_t>(base_type | (last_chunk ? 0u : aux_request::kMot));
      ByteView part = m.data.subview(done, n);
      uint8_t got = 0;
      result = m.read ? i2c_chunk(type, m.address, ConstByteView(), part, got) : i2c_chunk(type, m.address, ConstByteView(part), ByteView(), got);
      if (result != NvEvoStatus::Ok) [[unlikely]] break;
      open = !last_chunk;
      if (m.read) {
        if (got == 0) [[unlikely]] {
          result = NvEvoStatus::BusError;
          break;
        }
        done += got;
      } else {
        done += n;
      }
    }
  }
  if (result != NvEvoStatus::Ok && open && address_only) {
    // Release the sink's I2C bus: an address-only transaction without MOT is the stop.
    NvEvoAuxResult r;
    (void)transaction(aux_request::kI2cWrite, messages[0].address, ConstByteView(), ByteView(), false, r);
  }
  return result;
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// Interrupts (12.11.4)

NvEvoAuxInterrupts::NvEvoAuxInterrupts(driver::IRegisterSpace& bar0, const NvEvoChip& chip, bool gsp_rm) : bar0_(bar0), chip_(chip), gsp_rm_(gsp_rm) {
  const bool gk104 = chip.i2c == I::Gk104 || chip.i2c == I::Gk110 || chip.i2c == I::Gm200;
  status_reg_ = gk104 ? aux::kGk104IntrStatus : aux::kG94IntrStatus;
  enable_reg_ = gk104 ? aux::kGk104IntrEnable : aux::kG94IntrEnable;
}

NvEvoStatus NvEvoAuxInterrupts::usable() const {
  if (!has_aux(chip_.i2c)) [[unlikely]] return NvEvoStatus::Unsupported;
  if (gsp_rm_ && chip_.i2c == I::Gm200) [[unlikely]] return NvEvoStatus::GspOwned;
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAuxInterrupts::init() {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  bar0_.write32(enable_reg_, 0);
  const uint32_t status = bar0_.read32(status_reg_);
  if (status == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (status != 0) bar0_.write32(status_reg_, status);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAuxInterrupts::set(uint32_t ch, uint8_t events, bool enable) {
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  if (ch >= nv_evo_aux_channels(chip_) || (events & ~0xfu) != 0) [[unlikely]] return NvEvoStatus::BadArgument;
  // GK104+ enable registers have no done bit (12.11.1).
  if ((events & aux_event::kDone) && enable_reg_ == aux::kGk104IntrEnable) [[unlikely]] return NvEvoStatus::Unsupported;
  const uint32_t mask = uint32_t(events) << (ch * 4u);
  bar0_.update32(enable_reg_, mask, enable ? mask : 0u);
  return NvEvoStatus::Ok;
}

NvEvoStatus NvEvoAuxInterrupts::service(NvEvoAuxEvents& out) {
  out = {};
  if (const NvEvoStatus s = usable(); s != NvEvoStatus::Ok) [[unlikely]] return s;
  const uint32_t status = bar0_.read32(status_reg_);
  if (status == 0xffffffffu) [[unlikely]] return NvEvoStatus::DeviceLost;
  if (status == 0) return NvEvoStatus::Ok;
  out.nibbles = status & bar0_.read32(enable_reg_);
  bar0_.write32(status_reg_, status);
  return NvEvoStatus::Ok;
}

}  // namespace hardware::nv_evo
