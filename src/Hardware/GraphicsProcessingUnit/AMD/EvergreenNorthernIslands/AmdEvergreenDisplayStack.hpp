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

// The display of a running Evergreen, Northern Islands or Trinity device (docs/Hardware/AMD/EvergreenNorthernIslands.md 12, 18 step 15;
// H5, L3): the BIOS's outputs and display facts read, the links to the sinks built, AmdEvergreenKms and AmdEvergreenScreen made over
// them, and the display registered with the device (its CRTCs get their watermarks at clock changes).
//
// The links: each connector's DDC line is RadeonKmsCore's GPIO bit-bang I2C over the line's GPIO_I2C_Info registers (RadeonKmsCore 12.4;
// the hardware I2C engines are not used, as in the reference driver's default). The DisplayPort AUX channel is RadeonKmsCore's native
// AUX engine on DCE5 and later (12.12); on DCE4 and DCE4.1 it is the ATOM ProcessAuxChannelTransaction table through hardware::AmdAux,
// which needs the x86-64 interpreter (integration request R1): elsewhere a DCE4 DP connector has no AUX and its DP sinks are not
// driven (a passive adapter still works through DDC). Mode setting itself needs the ATOM runner, which exists on x86-64 only (R1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenKms.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonDp.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonI2c.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_evergreen {

// The production links (see the header).
class AmdEvergreenDisplayLinks final : public IAmdEvergreenDisplayLinks {
 public:
  // `atom`/`host`: the interpreter for the DCE4 ATOM AUX path (null: none).
  AmdEvergreenDisplayLinks(allocators::IAllocator& allocator, amd_radeon::AmdRadeonRegisterAccess& access, const AmdEvergreenOutputs& outputs,
                           AtomBios* atom, IAtomHost* host);
  AmdEvergreenDisplayLinks(const AmdEvergreenDisplayLinks&) = delete;
  AmdEvergreenDisplayLinks& operator=(const AmdEvergreenDisplayLinks&) = delete;
  // False when a channel's memory could not be had.
  [[nodiscard]] bool build();

  II2cBus* ddc(uint32_t output) override;
  IDpcdAux* aux(uint32_t output) override;
  II2cBus* aux_i2c(uint32_t output) override;
  II2cBus* router(uint32_t output) override;

 private:
  // One DDC line: each transfer runs RadeonKmsCore's bit-bang code over the line's registers.
  class Ddc final : public II2cBus {
   public:
    Ddc() = default;
    void bind(amd_radeon::AmdRadeonI2cDevice* device, const amd_radeon::RadeonI2cLines& lines) { device_ = device, lines_ = lines; }
    bool transfer(ArrayView<Message> messages) override;

   private:
    amd_radeon::AmdRadeonI2cDevice* device_ = nullptr;
    amd_radeon::RadeonI2cLines lines_;
  };

  allocators::IAllocator& allocator_;
  amd_radeon::AmdRadeonRegisterAccess& access_;
  const AmdEvergreenOutputs& outputs_;
  [[maybe_unused]] AtomBios* atom_;
  [[maybe_unused]] IAtomHost* host_;
  amd_radeon::AmdRadeonI2cDevice device_;
  Ddc ddc_[kMaxOutputs];
  Ddc router_[kMaxOutputs];   // the router's I2C line of an output behind a usable DDC router
  UniquePointer<amd_radeon::AmdRadeonNativeAux> native_[kMaxOutputs];
#if defined(__x86_64__)
  UniquePointer<AmdAux> atom_aux_[kMaxOutputs];
#endif
};

enum class DisplayStatus : uint8_t {
  Ok,
  NoRunner,       // no ATOM interpreter on this architecture (R1)
  NoBios,         // the image does not open, or has no FirmwareInfo
  NoOutputs,      // the object table is missing or malformed, or lists no connector
  NoMemory,
  NoMonitor,      // nothing connected, or no mode could be set (the stack stays, for a later hot-plug)
};
const char* display_status_name(DisplayStatus status);

struct AmdEvergreenDisplayInputs {
  AmdEvergreenDevice* device = nullptr;                 // running
  amd_radeon::IAmdRadeonAtomRunner* runner = nullptr;
  ConstByteView bios;                                   // the ATOM image (outlives the stack)
  AtomBios* atom = nullptr;                             // the interpreter and its host, for the DCE4 AUX path (may be null)
  IAtomHost* atom_host = nullptr;
  BoardIds board;
  AmdEvergreenScreenMemory memory;
  const char* name = "AMD Radeon";
};

class AmdEvergreenDisplayStack {
 public:
  AmdEvergreenDisplayStack() = default;
  AmdEvergreenDisplayStack(const AmdEvergreenDisplayStack&) = delete;
  AmdEvergreenDisplayStack& operator=(const AmdEvergreenDisplayStack&) = delete;
  ~AmdEvergreenDisplayStack() { stop(); }

  // Builds the stack and lights the primary output. NoMonitor keeps the stack (screen() valid, nothing shown); every other failure
  // leaves nothing.
  [[nodiscard]] DisplayStatus start(const AmdEvergreenDisplayInputs& in);
  // Every CRTC off and the stack released (before the device stops).
  void stop();
  // Around the device's suspend and resume: the CRTCs off before it, set again after it.
  void suspend();
  [[nodiscard]] bool resume();

  AmdEvergreenScreen* screen() { return screen_.get(); }
  AmdEvergreenKms* kms() { return kms_.get(); }
  const AmdEvergreenOutputs* outputs() const { return outputs_.get(); }

 private:
  AmdEvergreenDevice* device_ = nullptr;
  amd_atom::AmdAtomImage image_;
  UniquePointer<AmdEvergreenOutputs> outputs_;
  UniquePointer<AmdEvergreenDisplayLinks> links_;
  UniquePointer<AmdEvergreenKms> kms_;
  UniquePointer<AmdEvergreenScreen> screen_;
};

}  // namespace hardware::amd_evergreen
