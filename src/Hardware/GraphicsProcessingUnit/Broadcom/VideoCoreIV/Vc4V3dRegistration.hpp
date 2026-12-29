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

// The unit's entry in the driver registry (docs/Hardware/DriverArchitecture.md 3.14): "vc4-v3d" for the V3D nodes `brcm,bcm2835-v3d` (V3D 2.1 on
// BCM2835/6/7) and `brcm,cygnus-v3d` (V3D 2.6), and the instance that drives one of them.
//
// start() follows the bind of docs/Hardware/Broadcom/VideoCoreIV.md section 7:
//   1. the 4 KiB register block (the node's first `reg`), mapped through driver_register_space();
//   2. the SoC's DMA window (section 4): BCM2835 or BCM2836/7 from the root node's compatible (vc4_display::chip_from_soc_compatible; an AArch64
//      kernel runs on a BCM2837, which is the default), Cygnus from the node;
//   3. power, clock and reset by the node's `power-domains`, `clocks` and `resets`: the platform's resource control when the system lends one;
//      otherwise the unit's own (Vc4V3dPower, section 15) over the firmware mailbox (`brcm,bcm2835-mbox`, through the Vc4Display unit's
//      RegisterMailboxPort and DmaMessageMemory) and the PM block (the node the `resets` entry points at: its PM and ASB windows, checked by BRDG_ID);
//      on a Cygnus without a lent resource control nothing is switched and the block is taken as the platform left it;
//   4. Vc4V3dDevice::start (line, power, IDENT0 and the version the compatible implies, BPOA = BPOS = 0, autosuspend).
// Every step is undone when a later one fails; status() names the step. stop(), suspend() and resume() are the device's.
// graphics_device() is the unit's IGraphicsDevice (Vc4V3dGraphicsDevice) on the started device, where that header compiles (not in the AArch64
// kernel: integration request R2); null when it could not be initialised (memory) or before start().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DriverRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dGraphicsDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreIV/Vc4V3dPower.hpp"
#include "Hardware/Platform/RaspberryPi/VcMailbox.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::vc4_v3d {

inline constexpr StringView kMailboxCompatible = "brcm,bcm2835-mbox";
inline constexpr uint64_t kMailboxWindowBytes = 0x40;   // section 4, "Related blocks"

void register_vc4_v3d(driver::DriverRegistry& registry);

class Vc4V3dInstance final : public driver::IDriverInstance {
 public:
  // What switches the block's power, clock and reset.
  enum class PowerPath : uint8_t {
    None,       // not started
    Platform,   // DriverServices::resources (a Support unit's)
    Unit,       // Vc4V3dPower: the firmware mailbox and/or the PM block
    Untouched,  // nothing to switch with: the block is as the firmware or the platform left it
  };

  explicit Vc4V3dInstance(const driver::DriverBindContext& context);
  ~Vc4V3dInstance() { stop(); }
  Vc4V3dInstance(const Vc4V3dInstance&) = delete;
  Vc4V3dInstance& operator=(const Vc4V3dInstance&) = delete;

  const char* name() const override { return "Broadcom VideoCore IV 3D (V3D 2.x)"; }
  const char* status() const override { return status_.c_str(); }
  [[nodiscard]] bool start() override;
  void stop() override;
  [[nodiscard]] bool suspend() override;
  [[nodiscard]] bool resume() override;
#if defined(VC4_V3D_GRAPHICS_DEVICE)
  graphics::IGraphicsDevice* graphics_device() override { return started_ && graphics_ ? graphics_.get() : nullptr; }
#endif

  // The device below the upper interfaces (valid from a successful start() until stop()).
  Vc4V3dDevice& device() { return device_; }
  PowerPath power_path() const { return path_; }
  bool has_mailbox() const { return mailbox_.get() != nullptr; }
  bool has_pm_block() const { return pm_.get() != nullptr; }
  const DmaWindow& window() const { return window_; }

 private:
  [[nodiscard]] bool bring_up();
  [[nodiscard]] bool fail(const char* why, const char* detail = nullptr);
  // The unit's own power path (step 3 without a lent resource control). Leaves what it could build; what it could not is null.
  void open_mailbox(vc4_display::Chip chip);
  void open_pm_block(const driver::PlatformDevice& node);
  void release_power();

  driver::DriverServices services_;
  const driver::PlatformDevice* node_;
  driver::MmioRegisterSpace v3d_storage_, mailbox_storage_, pm_storage_, asb_storage_;
  // (Declared before the device, which uses them until it has stopped.)
  vc4_display::DmaMessageMemory message_;
  UniquePointer<vc4_display::RegisterMailboxPort> port_;
  UniquePointer<VcMailbox> mailbox_;
  UniquePointer<Vc4V3dFirmware> firmware_;
  UniquePointer<Vc4V3dPmBlock> pm_;
  UniquePointer<Vc4V3dPower> power_;
  Vc4V3dDevice device_;
#if defined(VC4_V3D_GRAPHICS_DEVICE)
  UniquePointer<Vc4V3dGraphicsDevice> graphics_;   // (declared after the device it uses: destroyed first)
#endif
  DmaWindow window_;
  PowerPath path_ = PowerPath::None;
  FixedString<192> status_;
  bool started_ = false;
};

}  // namespace hardware::vc4_v3d
