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

// The DPAUX block of Tegra124-194 (`nvidia,tegra{124,132,210,186,194}-dpaux`; docs/Hardware/Nvidia/Tegra.md 4.2, 12.12, 14.2, 15.1, 15.6): the
// DisplayPort AUX channel of a SOR, whose pads double as the DDC (I2C) pins of an HDMI connector. It owns the block's power, the pad mode, AUX and
// I2C-over-AUX transfers of up to 16 bytes, and the hot-plug interrupts; it offers the DPCD to the link-training code as `IDpcdAux` (`AMD/Dpcd.hpp`).
//
//   NvTegraDpaux aux;
//   if (!aux.initialize(config) || aux.start() != 0) ...    // probe: reset, 270 MHz parent, "vdd", I2C mode, interrupts
//   aux.set_pad_mode(NvTegraDpauxPadMode::Aux);              // when the SOR drives DP
//   NvTegraAuxMessage m; m.request = kAuxNativeRead; m.address = 0; m.size = 16;
//   int bytes = aux.transfer(m);                             // >= 0, the reply in m.reply
//
// Thread safety: one mutex serialises the calls; the fast interrupt routine reads and clears DPAUX_INTR_AUX and updates atomics only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_tegra {

// Request codes of an AUX message (the DisplayPort AUX command field, as DRM's DP_AUX_* numbers them).
inline constexpr uint8_t kAuxI2cWrite = 0x0, kAuxI2cRead = 0x1, kAuxI2cWriteStatusUpdate = 0x2, kAuxI2cMot = 0x4, kAuxNativeWrite = 0x8, kAuxNativeRead = 0x9;
// Reply codes (AUXSTAT REPLY_TYPE, 12.12 step 8).
enum class NvTegraAuxReply : uint8_t { Ack, Nack, Defer, I2cNack, I2cDefer };

inline constexpr uint32_t kAuxMaxBytes = 16;

struct NvTegraAuxMessage {
  uint8_t request = kAuxNativeRead;   // one of the codes above (kAuxI2cMot ORed into an I2C request)
  uint32_t address = 0;               // 20 bits for native, 7 for I2C
  uint8_t buffer[kAuxMaxBytes] = {};  // data to write, or the bytes read
  uint32_t size = 0;
  NvTegraAuxReply reply = NvTegraAuxReply::Ack;
};

enum class NvTegraDpauxPadMode : uint8_t { Aux, I2c };

// The pad drive current DRVI of a SoC (12.12); 0 for a SoC without DPAUX.
uint32_t dpaux_drvi(NvTegraSoc soc);
// DPAUX_HYBRID_PADCTL for a mode on a SoC (12.12).
uint32_t dpaux_padctl(NvTegraSoc soc, NvTegraDpauxPadMode mode);

class NvTegraDpaux final : public IDpcdAux {
 public:
  struct Config {
    const driver::PlatformDevice* device = nullptr;
    const NvTegraSocInfo* soc = nullptr;
    driver::IRegisterSpace* registers = nullptr;
    driver::IResourceControl* resources = nullptr;   // null: the power is the firmware's
    driver::ITimeSource* time = nullptr;
    driver::IInterruptLines* interrupts = nullptr;   // null or a line that cannot be attached: AUX_DONE and the plug events are polled
    uint32_t interrupt_number = 0;
    bool has_interrupt = false, interrupt_level = true, interrupt_active_high = true;
  };

  NvTegraDpaux() = default;
  ~NvTegraDpaux();
  NvTegraDpaux(const NvTegraDpaux&) = delete;
  NvTegraDpaux& operator=(const NvTegraDpaux&) = delete;

  [[nodiscard]] bool initialize(const Config& config);

  // Probe (12.12): power up (clocks on, 1-2 ms, reset released, 1-2 ms), the parent clock at 270 MHz, "vdd" if present, the pad in I2C mode, the four
  // interrupts enabled and cleared. -EIO when a clock, reset or supply refused (undone).
  [[nodiscard]] int start();
  void stop();
  bool started() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }

  // 12.12 pad mode: HYBRID_PADCTL, then PAD_POWER_DOWN cleared. power_down_pad() sets it.
  [[nodiscard]] int set_pad_mode(NvTegraDpauxPadMode mode);
  [[nodiscard]] int power_down_pad();
  NvTegraDpauxPadMode pad_mode() const { return mode_; }
  bool pad_powered() const { return pad_powered_; }

  // 12.12 transfer: the number of bytes transferred (0 for an address-only I2C message), with the sink's reply in `message.reply`; -EINVAL for a size
  // above 16, a zero-byte native message or an unknown request; -ETIMEDOUT when AUX_DONE did not come within 250 ms or AUXSTAT reports a timeout;
  // -EIO for a receive, sink-status or stop error or an unknown reply type; -EBUSY when an acknowledged read returned another number of bytes (retry);
  // -ENODEV before start().
  [[nodiscard]] int transfer(NvTegraAuxMessage& message);

  // IDpcdAux: native reads and writes in 16-byte pieces, each retried up to 32 times on DEFER or -EBUSY (DisplayPort 1.4 2.11.3.4 allows a sink 7
  // defers; the reference's DP helper retries 32 times) with 500 us between tries; false on a NACK or any error.
  bool dpcd_read(uint32_t address, ByteView out) override;
  bool dpcd_write(uint32_t address, ConstByteView data) override;

  // Hot plug: the HPD pin's state from AUXSTAT, and the plug, unplug and sink IRQ events counted (12.12; the IRQ event is not acted on).
  [[nodiscard]] bool hot_plug_detected();
  uint64_t plug_events() const { return __atomic_load_n(&plugs_, __ATOMIC_ACQUIRE); }
  uint64_t unplug_events() const { return __atomic_load_n(&unplugs_, __ATOMIC_ACQUIRE); }
  uint64_t irq_events() const { return __atomic_load_n(&irqs_, __ATOMIC_ACQUIRE); }
  // Without an attached line: reads and clears DPAUX_INTR_AUX (harmless with one).
  void poll();
  bool interrupt_driven() const { return attached_; }

  // System sleep (15.1).
  void suspend();
  [[nodiscard]] int resume();

  const char* status() const { return status_.c_str(); }

 private:
  static bool interrupt_routine(void* context);
  bool acknowledge();
  // (mutex_ held)
  [[nodiscard]] int power_up();
  void power_down();
  [[nodiscard]] int resource_error(const char* what, StringView name, driver::ResourceStatus status);
  void write_padctl(NvTegraDpauxPadMode mode);
  [[nodiscard]] int dpcd_transfer(uint8_t request, uint32_t address, uint8_t* data, uint32_t size);
  uint32_t read(uint32_t word);
  void write(uint32_t word, uint32_t value);

  Config config_;
  bool initialized_ = false;
  kernel::Mutex mutex_;
  bool powered_ = false;     // read by the fast routine
  bool started_ = false;
  bool sleeping_ = false;
  bool resume_started_ = false;
  bool attached_ = false;
  bool vdd_on_ = false;
  bool pad_powered_ = false;
  bool done_ = false;        // AUX_DONE seen (set by the fast routine or poll)
  NvTegraDpauxPadMode mode_ = NvTegraDpauxPadMode::I2c;
  uint64_t plugs_ = 0, unplugs_ = 0, irqs_ = 0;
  FixedString<64> status_;
};

}  // namespace hardware::nv_tegra
