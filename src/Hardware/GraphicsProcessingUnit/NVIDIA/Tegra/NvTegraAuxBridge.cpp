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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraAuxBridge.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

namespace hardware::nv_tegra {

namespace E = uapi_err;

bool NvTegraDpauxDdc::piece(uint8_t request, uint8_t address, ByteView data) {
  const bool read = (request & kAuxI2cRead) != 0;
  for (uint32_t attempt = 0; attempt < kAuxBridgeRetries; ++attempt) {
    NvTegraAuxMessage m;
    m.request = request;
    m.address = address;
    m.size = static_cast<uint32_t>(data.size());
    if (!read) {
      for (uint32_t i = 0; i < m.size; ++i) m.buffer[i] = data[i];
    }
    const int result = aux_.transfer(m);
    const bool deferred = result == E::kEbusy || (result >= 0 && (m.reply == NvTegraAuxReply::Defer || m.reply == NvTegraAuxReply::I2cDefer));
    if (deferred) {
      ++retries_;
      time_.delay_us(kAuxBridgeRetryUs);
      continue;
    }
    if (result < 0 || m.reply != NvTegraAuxReply::Ack) [[unlikely]] return false;
    if (read) {
      for (uint32_t i = 0; i < m.size; ++i) data[i] = m.buffer[i];
    }
    return true;
  }
  return false;
}

void NvTegraDpauxDdc::stop(uint8_t address, bool read) {
  NvTegraAuxMessage m;
  m.request = read ? kAuxI2cRead : kAuxI2cWrite;
  m.address = address;
  m.size = 0;
  (void)aux_.transfer(m);
}

bool NvTegraDpauxDdc::transfer(ArrayView<Message> messages) {
  if (messages.empty()) [[unlikely]] return false;
  if ((aux_.pad_mode() != NvTegraDpauxPadMode::Aux || !aux_.pad_powered()) && aux_.set_pad_mode(NvTegraDpauxPadMode::Aux) != 0) [[unlikely]] return false;
  for (const Message& message : messages) {
    const uint8_t request = static_cast<uint8_t>((message.read ? kAuxI2cRead : kAuxI2cWrite) | kAuxI2cMot);
    const uint8_t address = message.address & 0x7F;
    bool ok = true;
    if (message.data.empty()) {
      ok = piece(request, address, ByteView());   // an address-only start
    }
    for (uint64_t offset = 0; ok && offset < message.data.size(); offset += kAuxMaxBytes) {
      const uint64_t left = message.data.size() - offset;
      ok = piece(request, address, message.data.subview(offset, left < kAuxMaxBytes ? left : kAuxMaxBytes));
    }
    if (!ok) [[unlikely]] {
      stop(address, message.read);
      return false;
    }
  }
  const Message& last = messages[messages.size() - 1];
  stop(last.address & 0x7F, last.read);
  return true;
}

}  // namespace hardware::nv_tegra
