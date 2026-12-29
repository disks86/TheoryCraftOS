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

// What the DPAUX block (NvTegraDpaux, docs/Hardware/Nvidia/Tegra.md 12.12) is to the rest of a DisplayPort connector: the SOR's AUX channel
// (`INvTegraSorAux`: the DPCD, and the pad in AUX mode while the link is up) and the sink's DDC as I2C over AUX (`II2cBus`, for the EDID).
//
// I2C over AUX follows the DisplayPort specification (1.4, 2.7.7): each I2C message goes out in pieces of at most 16 bytes, every piece with
// Middle-Of-Transaction set, and the transaction ends with an address-only request without MOT to the last address (the stop). A DEFER or I2C_DEFER
// reply, or a read acknowledged with fewer bytes (-EBUSY from the block), retries the piece up to kAuxBridgeRetries times kAuxBridgeRetryUs apart; a NACK
// or I2C_NACK ends the transfer with the stop and false. The pad is switched to AUX mode first when it is not (the block starts in I2C mode).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDpaux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"

namespace hardware::nv_tegra {

inline constexpr uint32_t kAuxBridgeRetries = 32;
inline constexpr uint32_t kAuxBridgeRetryUs = 500;

class NvTegraDpauxDdc final : public II2cBus {
 public:
  NvTegraDpauxDdc(NvTegraDpaux& aux, driver::ITimeSource& time) : aux_(aux), time_(time) {}
  bool transfer(ArrayView<Message> messages) override;
  uint32_t retries() const { return retries_; }

 private:
  // One piece; false on a NACK or an error that retrying does not cure.
  [[nodiscard]] bool piece(uint8_t request, uint8_t address, ByteView data);
  void stop(uint8_t address, bool read);

  NvTegraDpaux& aux_;
  driver::ITimeSource& time_;
  uint32_t retries_ = 0;
};

class NvTegraSorAuxChannel final : public INvTegraSorAux {
 public:
  explicit NvTegraSorAuxChannel(NvTegraDpaux& aux) : aux_(aux) {}
  int aux_enable() override { return aux_.set_pad_mode(NvTegraDpauxPadMode::Aux); }
  void aux_disable() override { (void)aux_.power_down_pad(); }
  bool dpcd_read(uint32_t address, ByteView out) override { return aux_.dpcd_read(address, out); }
  bool dpcd_write(uint32_t address, ConstByteView data) override { return aux_.dpcd_write(address, data); }

 private:
  NvTegraDpaux& aux_;
};

}  // namespace hardware::nv_tegra
