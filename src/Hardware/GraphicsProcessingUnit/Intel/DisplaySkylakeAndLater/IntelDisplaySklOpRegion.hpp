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

// The ACPI OpRegion (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.5) and finding the VBT (8.6.1).
//
// The OpRegion is 8 KiB of system memory shared with the firmware (PCI config ASLS, 0xFC). The firmware writes it at any time, so it is
// reached through an IRegisterSpace (an uncached mapping in the kernel, a register model in a test), never through a plain pointer, and
// every value read from it is untrusted:
//
//   0x000 header: "IntelGraphicsMem", size, version (byte 3 major, 2 minor, 1 revision), mboxes (0x58), pcon (0x60)
//   0x100 mailbox 1 (ACPI): drdy, csts, cevt, didl[8] (+0x20), cpdl[8], cadl[8] (+0x60), nadl[8], aslp, tidx, chpd (+0xA8), ...,
//         did2[7] (+0xC4), cpd2[7]
//   0x200 mailbox 2: SWSCI (scic, parm, dslp; below OpRegion 3.0) or backlight (3.0+)
//   0x300 mailbox 3 (ASLE): ardy, aslc, tche, alsi, bclp (+0x10), pfit, cblv (+0x18), bclm[20] u16, cpfm, epfm, plut[74], pfmb, cddv,
//         pcft, srot, iuer (+0xA6), fdss u64, fdsp, stat, rvda u64 (+0xBA), rvds (+0xC2)
//   0x400 mailbox 4: the VBT, up to 0x1C00 (mailbox 5 present) or 0x2000
//   0x1C00 mailbox 5 (ASLE extension): phed [1:0] EDID block count, bddc[256] (+0x04)
//
// SWSCI raises an SMI through PCI config SWSCI (0xE8, 16 bits); it is given as an IRegisterSpace over the GPU's config space
// (IntelDisplaySklPciConfig adapts an IPciBus). Calls may sleep (1 ms polls up to dslp ms): never under a spin lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::intel_display_skl {

class IntelDisplaySklVbt;

// PCI config space of one function as an IRegisterSpace (widths 1, 2 and 4; narrower accesses are read-modify-writes of the dword).
class IntelDisplaySklPciConfig final : public driver::IRegisterSpace {
 public:
  IntelDisplaySklPciConfig(const IPciBus& bus, PciAddress address) : bus_(bus), address_(address) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 0x1000; }

 private:
  const IPciBus& bus_;
  PciAddress address_;
};

enum class [[nodiscard]] OpRegionStatus : uint8_t {
  Ok,
  NoOpRegion,        // ASLS 0, or the space is smaller than 8 KiB
  BadSignature,
  NoMailbox,         // the mailbox the call needs is not present (or SWSCI on OpRegion 3.0+)
  NotSupported,      // SWSCI: the sub-function is not in the discovered masks
  Busy,              // SWSCI: scic bit 0 already set
  TimedOut,          // SWSCI: scic bit 0 did not clear within dslp
  Failed,            // SWSCI: exit status other than 1
  BadArgument,
  OutOfMemory,
  NoPciConfig,       // SWSCI without a config space
};
const char* opregion_status_name(OpRegionStatus status);

// Where the VBT is (8.6.1, source 2).
struct OpRegionVbtLocation {
  enum class Kind : uint8_t { None, Mailbox4, RawPhysical, RawRelative } kind = Kind::None;
  uint64_t address = 0;   // Mailbox4 / RawRelative: offset from the OpRegion's start; RawPhysical: physical address
  uint32_t size = 0;      // bytes to validate (mailbox 4: the space up to mailbox 5 or the end)
};

// ACPI device ID types (mailbox 1).
enum class AcpiOutputType : uint8_t { Other = 0, Vga = 1, Tv = 2, ExternalDigital = 3, InternalDigital = 4 };

// What the ASLE backlight request asks for (8.6.5): the level as a fraction `level` / 255. The display code implements it (12.16.5);
// return false if the panel backlight could not be set.
class IAsleBacklight {
 public:
  virtual bool set_backlight(uint32_t level, uint32_t max_level) = 0;

 protected:
  constexpr IAsleBacklight() = default;
  ~IAsleBacklight() = default;
};

// SWSCI functions (main << 1 | sub << 8).
namespace swsci {
inline constexpr uint32_t kGbda = 4, kSbcb = 6;
constexpr uint32_t function(uint32_t main, uint32_t sub) { return (main << 1) | (sub << 8); }
inline constexpr uint32_t kGbdaSupportedCalls = 0, kGbdaRequestedCallbacks = 1, kGbdaPanelDetails = 5;
inline constexpr uint32_t kSbcbSupportedCallbacks = 0, kSbcbAdapterPowerState = 7, kSbcbDisplayPowerState = 8;
}  // namespace swsci

class IntelDisplaySklOpRegion {
 public:
  static constexpr uint32_t kBytes = 0x2000;
  static constexpr uint32_t kHeader = 0x000, kMailbox1 = 0x100, kMailbox2 = 0x200, kMailbox3 = 0x300, kMailbox4 = 0x400, kMailbox5 = 0x1C00;
  static constexpr uint32_t kMboxAcpi = 1u << 0, kMboxSwsci = 1u << 1, kMboxAsle = 1u << 2, kMboxAsleExt = 1u << 4, kMboxBacklight = 1u << 5;
  // Mailbox 1
  static constexpr uint32_t kDrdy = kMailbox1 + 0x00, kCsts = kMailbox1 + 0x04, kDidl = kMailbox1 + 0x20, kCadl = kMailbox1 + 0x60,
                            kChpd = kMailbox1 + 0xA8, kDid2 = kMailbox1 + 0xC4;
  // Mailbox 2 (SWSCI)
  static constexpr uint32_t kScic = kMailbox2 + 0x00, kParm = kMailbox2 + 0x04, kDslp = kMailbox2 + 0x08;
  // Mailbox 3 (ASLE)
  static constexpr uint32_t kArdy = kMailbox3 + 0x00, kAslc = kMailbox3 + 0x04, kTche = kMailbox3 + 0x08, kBclp = kMailbox3 + 0x10,
                            kCblv = kMailbox3 + 0x18, kRvda = kMailbox3 + 0xBA, kRvds = kMailbox3 + 0xC2;
  // Mailbox 5
  static constexpr uint32_t kPhed = kMailbox5 + 0x00, kBddc = kMailbox5 + 0x04;
  static constexpr uint32_t kPconHeadless = 1u << 13;
  static constexpr uint32_t kPciAsls = 0xFC, kPciSwsci = 0xE8;
  static constexpr uint16_t kSwsciSciSel = 1u << 15, kSwsciGssciE = 1u << 0;

  // `opregion` is the mapping of ASLS (at least 8 KiB; larger if the caller wants a relative raw VBT beyond it). `pci_config`
  // (nullable) is the GPU's config space, for SWSCI.
  IntelDisplaySklOpRegion(driver::IRegisterSpace& opregion, driver::ITimeSource& time, driver::IRegisterSpace* pci_config)
      : r_(opregion), time_(time), pci_(pci_config) {}

  // The OpRegion's physical address from PCI config ASLS; 0 = none.
  static uint32_t asls(driver::IRegisterSpace& pci_config) { return pci_config.read32(kPciAsls); }

  // Signature, version, mailboxes. Everything else requires Ok.
  [[nodiscard]] OpRegionStatus parse();
  bool valid() const { return valid_; }
  uint8_t major() const { return major_; }
  uint8_t minor() const { return minor_; }
  uint32_t mailboxes() const { return mboxes_; }
  bool at_least(uint8_t major, uint8_t minor) const { return major_ > major || (major_ == major && minor_ >= minor); }
  bool has_acpi() const { return valid_ && (mboxes_ & kMboxAcpi); }
  bool has_swsci() const { return valid_ && (mboxes_ & kMboxSwsci) && !at_least(3, 0); }
  bool has_asle() const { return valid_ && (mboxes_ & kMboxAsle); }
  bool has_asle_ext() const { return valid_ && (mboxes_ & kMboxAsleExt); }
  // pcon bit 13 on OpRegion 2.3+: a headless SKU, the display must not be driven.
  bool headless() const;

  // --- 8.6.1: the VBT
  OpRegionVbtLocation vbt_location() const;
  // Copies `size` bytes at `offset` of `space` (dword reads, the tail bytewise) into `out` (replaced).
  [[nodiscard]] static bool copy(driver::IRegisterSpace& space, uint64_t offset, uint32_t size, ByteBuffer& out);

  // --- mailbox 1
  // ACPI device ID: bit 31 (ACPI device ID scheme) | type [11:8] | index [3:0].
  static constexpr uint32_t acpi_device_id(AcpiOutputType type, uint32_t index) { return (1u << 31) | (uint32_t(type) << 8) | (index & 0xFu); }
  // chpd = 1: the driver handles hot-plug.
  [[nodiscard]] OpRegionStatus acpi_setup();
  // didl (8) then did2 (7) with the IDs and a 0 terminator if room; cadl the first 8 and a 0 terminator; csts = 0; drdy = 1. More than
  // 15 IDs: the first 15 are kept, BadArgument returned after the rest is written.
  [[nodiscard]] OpRegionStatus acpi_ready(ArrayView<const uint32_t> device_ids);
  // drdy = 0 (suspend).
  [[nodiscard]] OpRegionStatus acpi_suspend();

  // --- mailbox 3
  [[nodiscard]] OpRegionStatus asle_setup();      // ardy = 0
  [[nodiscard]] OpRegionStatus asle_ready();      // tche = bit 1 (backlight), ardy = 1
  [[nodiscard]] OpRegionStatus asle_suspend();    // ardy = 0
  // The GSE interrupt's work: reads aslc, acts on bits [8:0], writes back the failure bits. `backlight` null means the OS uses native
  // backlight control (the request is ignored, not failed). Returns the status bits written (0 when there was no request).
  uint32_t handle_asle(IAsleBacklight* backlight);

  // --- mailbox 5: the panel EDID the firmware provides (phed [1:0] blocks of 128 bytes); false (out empty) without one.
  [[nodiscard]] bool panel_edid(ByteBuffer& out) const;

  // --- SWSCI
  [[nodiscard]] OpRegionStatus swsci_call(uint32_t function, uint32_t parm, uint32_t* result);
  // GBDA 0, GBDA 1, SBCB 0 (8.6.5 "Discovery").
  [[nodiscard]] OpRegionStatus swsci_discover();
  uint32_t gbda_mask() const { return gbda_mask_; }
  uint32_t sbcb_mask() const { return sbcb_mask_; }
  // SBCB 7: d_state 0-3 (D3 = 3, hot or cold) -> parm 0, 1, 2, 4.
  [[nodiscard]] OpRegionStatus notify_adapter_power(uint32_t d_state);
  // SBCB 8: `port` in Port numbering; `dsi` for a DSI encoder; `internal` for eDP/DSI.
  [[nodiscard]] OpRegionStatus notify_display_power(uint8_t port, bool dsi, bool internal, bool enable);
  // SBCB 8 parameter (BadArgument from the call when p > 4); exposed for tests.
  [[nodiscard]] static bool display_power_parm(uint8_t port, bool dsi, bool internal, bool enable, uint32_t* parm);
  // GBDA 5: the panel type 0-15, or NotSupported / Failed (0 = not given, above 0x10 invalid: BadArgument).
  [[nodiscard]] OpRegionStatus panel_details(uint8_t* panel_type);

 private:
  bool sub_allowed(uint32_t function) const;

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  driver::IRegisterSpace* pci_;
  kernel::Mutex swsci_mutex_;
  bool valid_ = false;
  uint8_t major_ = 0, minor_ = 0;
  uint32_t mboxes_ = 0;
  bool discovered_ = false;
  uint32_t gbda_mask_ = 0, sbcb_mask_ = 0;
};

// --- 8.6.1 sources 3 and 4: the VBT in a ROM.
// Discrete GPUs: the option ROM region of the SPI flash through the GPU's registers. Finds the first "$VBT" whose header and vbt_size
// fit in the 2 MiB region and copies vbt_size bytes (rounded up to dwords) into `out`. False when there is none.
[[nodiscard]] bool vbt_from_spi_flash(driver::IRegisterSpace& gpu, ByteBuffer& out);
// The PCI expansion ROM (mapped by the caller): the same scan over the mapping.
[[nodiscard]] bool vbt_from_option_rom(driver::IRegisterSpace& rom, ByteBuffer& out);

// The order of 8.6.1: override, OpRegion (raw VBT, then mailbox 4), SPI flash (discrete only), option ROM. Each candidate is validated
// with IntelDisplaySklVbt::take; the first that passes is kept in `vbt`. Null members are skipped.
enum class VbtSource : uint8_t { None, Override, OpRegionRaw, OpRegionMailbox4, SpiFlash, OptionRom, OutOfMemory };
const char* vbt_source_name(VbtSource source);
struct VbtSources {
  ConstByteView override_file;
  IntelDisplaySklOpRegion* opregion = nullptr;      // parsed
  driver::IRegisterSpace* opregion_space = nullptr; // the mapping the OpRegion uses (for mailbox 4 and a relative raw VBT)
  driver::IRegisterSpace* raw_physical = nullptr;   // OpRegion 2.0: the mapping of vbt_location().address, vbt_location().size bytes
  driver::IRegisterSpace* gpu = nullptr;            // discrete parts: BAR 0 for the SPI flash
  bool discrete = false;
  driver::IRegisterSpace* option_rom = nullptr;
};
[[nodiscard]] VbtSource find_vbt(const VbtSources& sources, allocators::IAllocator& allocator, IntelDisplaySklVbt& vbt);

}  // namespace hardware::intel_display_skl
