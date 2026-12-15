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

// What a video BIOS's init scripts need of the board besides registers and PLLs, for NvDevinit::post and NvInitScript: the I2C buses (voltage regulators and other chips
// are set up over them), the DisplayPort AUX channels and the GPIO resets (INIT_GPIO: fan, voltage and power lines to their default state). Use it as the inner hooks
// of NvPllInitHooks. Everything it gives comes from the board's own tables (parse_board). Used by one thread: the one that runs the scripts.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvAux.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Nvkm/NvInitScript.hpp"
#include "Utility/Optional.hpp"

namespace hardware {
namespace nv {

class NvBoardInitHooks final : public INvInitHooks {
 public:
  NvBoardInitHooks(INvRegisters& registers, const Chip& chip, const BoardInfo& board) : registers_(registers), chip_(chip), board_(board), gpio_(registers, chip, board) {}

  // nvkm_i2c_bus_find. The bus stays valid until the next call.
  II2cBus* i2c_bus(uint8_t index) override;
  // nvkm_i2c_aux_find. The channel stays valid until the next call.
  IDpcdAux* aux_channel(uint8_t i2c_index) override;
  [[nodiscard]] bool gpio_reset(uint8_t function) override { return gpio_.reset(function); }

 private:
  INvRegisters& registers_;
  Chip chip_;
  const BoardInfo& board_;
  NvGpio gpio_;
  Optional<NvI2cBus> bus_;
  Optional<NvAuxChannel> aux_;
};

}  // namespace nv
}  // namespace hardware
