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

// The NV30/NV40-family display (docs/Hardware/Nvidia/NV30NV40.md section 12), on DisplayEvo's NV04-style head code (NvEvoNv04Display:
// the VGA timing encoding, the head state save/load in the order of the mode set, DPMS, the cursor address):
//
//   - Nv30OutputList (I1): the DCB outputs these chips drive (CRT, TV, TMDS, LVDS) grouped into connectors by the DCB connector field, the
//     connector type (VGA, DVI for a TMDS or DVI-I pair, HDMI where the DFP entry allows it, LVDS internal, TV composite or component) and
//     the DDC bus (the CCB index of the first output of the connector that names one).
//   - EDID over the DDC pins (Nv30DdcI2c adapts a bit-banged CCB bus to the shared EDID reader) and the detailed timings of the EDID as
//     modes (nv30_edid_modes); the VESA modes a monitor without EDID is offered (nv30_fallback_modes).
//   - Nv30Display (I2): the mode set of section 12 "Mode-set order": the CRTC timings (flat-panel override for TMDS and LVDS), the FIFO
//     values of "Memory arbitration" (the fixed discrete values, the C51/C61 raw values), the scanout start and pitch, PLL_COEFF_SELECT as
//     "Pixel clock" gives it and the VPLL through the VBIOS limits, the flat-panel timing generator, FP_DEBUG_0, the dither of an 18-bit
//     panel, CR33/CR3B, the DAC and TMDS routing of "Output routing", the output's VBIOS script (TMDS clock table, LVDS panel-on), the
//     TEST_CONTROL write and the SiI 164 programming for an off-chip transmitter; DPMS with the flat-panel timing generator switch; the
//     palette as gamma ramp; the 64x64 ARGB cursor with the premultiplied-alpha upload rule; vblank counting; and page flips from the
//     kernel channel (blit methods 0x012c/0x0134/0x0100/0x0130 and the software PAGE_FLIP method), whose START is written when PAGE_FLIP
//     arrives and which complete at the next vblank of their head.
//
// Locking: the display's mutex serializes every register sequence of a mode set, DPMS, palette and cursor (the VGA ports are index/data
// pairs and CR44 selects the head). Page flips and vblank: the flip queue has a mutex of its own, taken by queue_flip() (its caller holds
// the device lock for the kernel channel) and by the interrupt handler's thread half (page_flips(), vblank()); neither path takes the
// other's lock. A kernel::Mutex rather than Synchronized<T>: this unit has no ICentralProcessingUnit to hand a SpinLock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Mode.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04State.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Channel.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Gpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30I2cDevices.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Status.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Tv.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDcb.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPanel.hpp"
#include "Hardware/Monitor/MonitorTypes.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv30 {

// Section 12 registers this file adds to tvreg (head 0; + 0x2000 for head 1).
namespace dispreg {
inline constexpr uint32_t kHeadStride = 0x2000, kSecondDac = 0x68;
inline constexpr uint32_t kIntr = 0x600100, kStart = 0x600800, kCursorPosition = 0x680300;
inline constexpr uint32_t kPllCoeffSelect = 0x68050c, kDacClk = 0x68052c, kTestControl = 0x680608;
inline constexpr uint32_t kFpDither = 0x68083c, kFpTgControl = 0x680848, kTmdsControl = 0x6808b0, kTmdsData = 0x6808b4;
inline constexpr uint32_t kPextdevBoot0 = 0x101000;
// PEXTDEV_BOOT_0 bit 15 (8 << 12): the board wires the panel for the 12-bit interface. The document names the strap but not its bit; the
// bit is the one Linux tests (nouveau_reg.h NV_PEXTDEV_BOOT_0_STRAP_FP_IFACE_12BIT), recorded as a gap in the status file.
inline constexpr uint32_t kStrapFp12Bit = 8u << 12;
// DACCLK fields.
inline constexpr uint32_t kDacClkEnable = 1u << 0, kDacClkHead = 1u << 8, kDacClkTvMask = 0x1fu << 16;
// FP_TG_CONTROL fields (section 12 PRAMDAC table).
inline constexpr uint32_t kFpTgVsyncPos = 1u << 0, kFpTgVsyncDisabled = 2u << 0, kFpTgHsyncPos = 1u << 4, kFpTgHsyncDisabled = 2u << 4;
inline constexpr uint32_t kFpTgModeScale = 0u << 8, kFpTgModeCenter = 1u << 8, kFpTgModeNative = 2u << 8, kFpTgModeMask = 3u << 8;
inline constexpr uint32_t kFpTgReadProg = 1u << 20, kFpTgWidth12 = 1u << 24, kFpTgOffChipHighClock = 2u << 24, kFpTgDispenPos = 1u << 28,
                          kFpTgDualLink = 8u << 28;
inline constexpr uint32_t kFpTgDisabled = 0x20000022;   // display enable, hsync and vsync all disabled (DPMS)
// FP_DEBUG_0.
inline constexpr uint32_t kFpDebug0Tmds = 1u << 7, kFpDebug0PowerDown = 1u << 28;
// The dither patterns (0x680850-0x680864) and the dither enable.
inline constexpr uint32_t kDitherPatternA = 0xe4e4e4e4, kDitherPatternB = 0x44444444, kFpDitherEnable = 1u << 0;
// TMDS indirect register 0x04: the transmitter's pixel source.
inline constexpr uint8_t kTmdsRouting = 0x04, kTmdsOwnHead = 0x80, kTmdsOtherHead = 0x88, kTmdsLvds = 0x01, kTmdsSecondLink = 0x08;
inline constexpr uint32_t kTmdsReadBit = 0x10000;
// PLL_COEFF_SELECT bits of "Pixel clock" step 1.
inline constexpr uint32_t kSelectUseVpll2True = 1u << 2, kSelectRankine = 0x500, kSelectHead0 = 0x200 | 1u << 28, kSelectHead1 = 0x800 | 1u << 29;
// Section 12 "Mode-set order" step 5.
inline constexpr uint32_t kTestControlEarly = 0xf0000000u, kTestControlLate = 0x00100000u;
}  // namespace dispreg

// Fixed timings of section 12.
inline constexpr uint64_t kNv30PanelOffSettleUs = 50000;          // DPMS: after the timing generator is disabled
inline constexpr uint32_t kNv30SingleLinkMaxKhz = 165000;         // TMDS: above this, dual link (or the off-chip high-clock bit)
inline constexpr uint32_t kNv30MaxPitchBytes = 4095u * 8u;        // CR13/CR19/CR42: 12 bits of 8-byte units
inline constexpr uint32_t kNv30ScanoutPitchAlign = 64;            // the drivers' scanout pitch alignment
inline constexpr uint32_t kNv30CursorSize = 64;                   // 64 x 64 ARGB8888
inline constexpr uint32_t kNv30CursorBytes = kNv30CursorSize * kNv30CursorSize * 4u;
inline constexpr uint32_t kNv30CursorAlign = 2048;
inline constexpr uint32_t kNv30PaletteBytes = nv_evo::NvEvoNv04Vga::kPaletteBytes;

// ---- Outputs and connectors (I1) ----

enum class Nv30OutputKind : uint8_t { Analog, Tv, Tmds, Lvds };
constexpr bool nv30_output_is_panel(Nv30OutputKind kind) { return kind == Nv30OutputKind::Tmds || kind == Nv30OutputKind::Lvds; }

struct Nv30Output {
  nv_vbios::NvVbiosDcbOutput dcb;
  Nv30OutputKind kind = Nv30OutputKind::Analog;
  uint8_t connector = 0;     // index into the connector list
};

struct Nv30Connector {
  static constexpr uint32_t kMaxOutputs = 4;
  static constexpr uint8_t kNoDdc = nv_vbios::kDcbI2cNone;
  uint8_t dcb_connector = 0;           // the DCB connector field the outputs share
  ConnectorType type = ConnectorType::Unknown;
  uint8_t output_count = 0;
  uint8_t outputs[kMaxOutputs] = {};   // indexes into the output list, in DCB order
  uint8_t ddc = kNoDdc;                // CCB index of the EDID bus
  char name[16] = {};                  // "VGA-1", "DVI-1", "LVDS-1", "TV-1"
};

class Nv30OutputList {
 public:
  static constexpr uint32_t kMaxOutputs = 16, kMaxConnectors = 8;

  // Builds the list from the DCB outputs. Entries of a type these chips do not drive (SDI, DP, wireless) and disabled entries are skipped
  // (skipped() counts them). BadArgument when more outputs or connectors than the limits, or more than kMaxOutputs per connector.
  [[nodiscard]] Nv30Status build(ArrayView<const nv_vbios::NvVbiosDcbOutput> dcb);

  uint32_t output_count() const { return output_count_; }
  uint32_t connector_count() const { return connector_count_; }
  uint32_t skipped() const { return skipped_; }
  const Nv30Output* output(uint32_t index) const { return index < output_count_ ? &outputs_[index] : nullptr; }
  const Nv30Connector* connector(uint32_t index) const { return index < connector_count_ ? &connectors_[index] : nullptr; }

 private:
  Nv30Output outputs_[kMaxOutputs];
  Nv30Connector connectors_[kMaxConnectors];
  uint32_t output_count_ = 0, connector_count_ = 0, skipped_ = 0;
};

// The output kind of a DCB type (false for the types this family does not drive).
[[nodiscard]] bool nv30_output_kind(uint8_t dcb_type, Nv30OutputKind* out);

// ---- EDID ----

// A CCB bus as the shared EDID reader wants it (I2cEdid's II2cBus). The bit-banged NV04/NV4E buses do a write, a read, or a write and a
// read with a repeated start to one address; the E-DDC segment pointer (a write to 0x30, then the offset write and read at 0x50 without a
// stop) needs a combined transfer to two addresses, which VideoBios's bit-bang does not offer (integration request R11): such a transfer
// fails, so EDID blocks from 2 on are not read.
class INv30DdcBus {
 public:
  [[nodiscard]] virtual nv_vbios::NvVbiosI2cStatus write(uint8_t address7, ConstByteView data) = 0;
  [[nodiscard]] virtual nv_vbios::NvVbiosI2cStatus write_read(uint8_t address7, ConstByteView data, ByteView out) = 0;

 protected:
  ~INv30DdcBus() = default;
};

class Nv30DdcI2c final : public II2cBus {
 public:
  explicit Nv30DdcI2c(INv30DdcBus& bus) : bus_(bus) {}
  bool transfer(ArrayView<Message> messages) override;

 private:
  INv30DdcBus& bus_;
};

// Nv30I2cBus as an INv30DdcBus.
class Nv30CcbDdcBus final : public INv30DdcBus {
 public:
  explicit Nv30CcbDdcBus(Nv30I2cBus& bus) : bus_(bus) {}
  nv_vbios::NvVbiosI2cStatus write(uint8_t address7, ConstByteView data) override { return bus_.write(address7, data); }
  nv_vbios::NvVbiosI2cStatus write_read(uint8_t address7, ConstByteView data, ByteView out) override { return bus_.write_read(address7, data, out); }

 private:
  Nv30I2cBus& bus_;
};

// One mode of a monitor in the form the head takes, with the refresh rate for the mode list.
struct Nv30Mode {
  nv_evo::NvEvoNv04Mode timing;
  uint32_t refresh_millihz = 0;
  bool preferred = false;
};

// An 18-byte EDID detailed timing descriptor as a mode. False for a display descriptor (pixel clock 0), a timing whose fields do not
// describe a raster (sync outside the blanking, a zero size) or a truncated descriptor. Interlaced timings come in frame lines (each
// vertical value doubled, the total made odd), as the head programs them.
[[nodiscard]] bool nv30_edid_detailed_timing(ConstByteView descriptor, Nv30Mode* out);
// The detailed timings of an EDID: the four descriptors of the base block (the first is the preferred mode when the base block says so,
// EDID 1.3 and later always), then those of each CTA-861 extension block. Blocks that do not check (checksum) are skipped. Returns the
// number of modes written to `out` (duplicates of an earlier timing left out).
uint32_t nv30_edid_modes(ConstByteView edid, ArrayView<Nv30Mode> out);
// The VESA DMT modes offered to a monitor that gives no EDID (640x480, 800x600, 1024x768 at 60 Hz).
uint32_t nv30_fallback_modes(ArrayView<Nv30Mode> out);
// The refresh rate of a timing in millihertz (0 for a zero total).
uint32_t nv30_refresh_millihz(const nv_evo::NvEvoNv04Mode& timing);

// ---- FIFO, routing, flat-panel values ----

// Section 12 "Memory arbitration": CR1B = 0x04, CR20 = 0xc0, CR47 = 0 (512-byte burst, 1536-byte low-water mark), on the C51/C61-class IGPs
// (PCI device & 0xfff0 = 0x0240 or 0x03d0) the raw values 0x80, 0x80, 0x04.
nv_evo::NvEvoNv04Arb nv30_fifo_values(uint16_t pci_device);
// PLL_COEFF_SELECT for a mode on `head` ("Pixel clock" step 1) from its value `now`.
uint32_t nv30_pll_select(const Nv30Chip& chip, uint32_t now, uint32_t head);

// What the flat-panel timing generator gets for a mode (section 12 "Output routing and load detection", flat panel).
struct Nv30PanelRequest {
  nv_evo::NvEvoNv04Mode mode;
  Nv30OutputKind kind = Nv30OutputKind::Tmds;
  bool off_chip = false;            // the transmitter is outside the chip (DCB location != 0)
  bool dual_link = false;           // the output runs both links
  bool width_12bit = false;         // PEXTDEV_BOOT_0 strap
  bool dither = false;              // an 18-bit (6 bits per colour) panel
  uint32_t min_front_porch = 0x4b;  // the VBIOS minimum digital front porch (VideoBios default 0x4b)
};
// The FP registers of `state` (fp_vert, fp_horiz, fp_tg_control, fp_debug, dither, margin colour) for the panel's own timing: the mode is
// shown 1:1 (native). BadArgument for a mode whose totals do not exceed the sync ends.
[[nodiscard]] Nv30Status nv30_panel_state(const Nv30PanelRequest& request, nv_evo::NvEvoNv04HeadState& state);

// ---- Cursor ----

// Converts a straight-alpha ARGB8888 64x64 image to what the cursor scans out with CURSOR_CONFIG bit 28 clear: each colour multiplied by
// its alpha, then every alpha of 1 to 254 increased by one (section 12 "Cursor"). Both views kNv30CursorSize^2 words, else BadArgument.
[[nodiscard]] Nv30Status nv30_cursor_convert(ArrayView<const uint32_t> argb, ArrayView<uint32_t> out);

// ---- The display ----

// The VBIOS scripts an output runs after its mode set (section 12 "Mode-set order" step 5).
class INv30OutputScripts {
 public:
  // The TMDS clock-table script for `pixel_khz` on `head`. `*dual_link`: the script asks for the dual-link binding. Ok when it ran or the
  // VBIOS has none for the output; another status when it failed.
  [[nodiscard]] virtual Nv30Status run_tmds(const nv_vbios::NvVbiosDcbOutput& output, uint32_t head, uint32_t pixel_khz, bool* dual_link) = 0;
  // The LVDS operation `op` (with its prerequisites). Ok when it ran or the panel has no script for it.
  [[nodiscard]] virtual Nv30Status run_lvds(nv_vbios::NvVbiosLvdsOp op, const nv_vbios::NvVbiosDcbOutput& output, uint32_t head, uint32_t pixel_khz) = 0;
  // The LVDS panel facts (dual link, 24-bit); false without LVDS panel data.
  [[nodiscard]] virtual bool lvds_panel(uint32_t pixel_khz, uint8_t or_mask, nv_vbios::NvVbiosLvdsPanel* out) = 0;
  virtual uint32_t min_front_porch() const = 0;

 protected:
  ~INv30OutputScripts() = default;
};

// The buses the display reads EDID from and programs off-chip transmitters through.
class INv30DisplayBuses {
 public:
  // The DDC bus of CCB entry `index`; null when the CCB has no such bit-banged entry.
  virtual INv30DdcBus* ddc(uint8_t index) = 0;
  // The CCB's primary bus (the SiI 164 transmitters sit there, I2cDevices.md); null when it cannot be had.
  virtual INv30I2cBus* primary() = 0;
  // The bus of CCB entry `index` (an external TV encoder sits on its DCB entry's I2C port); null when the CCB has no such entry.
  virtual INv30I2cBus* i2c(uint8_t index) = 0;

 protected:
  ~INv30DisplayBuses() = default;
};

// The TV settings of section 12 the next TV mode set uses: the integrated encoder's standard and its 0-100 settings, the CH7006's norm
// and settings, and the connector to drive (Unknown: the one detection found; nothing found drives composite on both pins).
struct Nv30TvSettings {
  Nv30TvStandard standard = Nv30TvStandard::Pal;   // Linux's default
  uint8_t overscan = 50, flicker = 50, saturation = 50, hue = 0;
  Nv30Ch7006Settings ch7006;
  Nv30TvConnector connector = Nv30TvConnector::Unknown;
};

struct Nv30Surface {
  uint32_t offset = 0;      // VRAM byte offset of the picture (4-byte aligned)
  uint32_t pitch = 0;       // bytes; a multiple of 64, at most kNv30MaxPitchBytes
  uint32_t depth = 24;      // 8, 15, 16 or 24 (24 = 32-bpp XRGB8888)
  uint32_t width = 0, height = 0;
};

struct Nv30DisplaySetup {
  allocators::IAllocator* allocator = nullptr;    // the EDID reader's buffer
  nv_evo::NvEvoNv04Vga* vga = nullptr;
  nv_evo::INvEvoBios* bios = nullptr;             // the VPLL programming and limits of the state load
  INv30OutputScripts* scripts = nullptr;
  INv30DisplayBuses* buses = nullptr;
  INv30GpioFunctions* gpio = nullptr;             // the TV-DAC lines of load detection; may be null
  const Nv30Chip* chip = nullptr;
  uint16_t pci_device = 0;
  uint64_t vram_bytes = 0;
  uint32_t dac_load_value = 0;                    // the VBIOS DAC test value (0: none)
  uint32_t tv_dac_load_value = 0;
  ArrayView<const nv_vbios::NvVbiosDcbOutput> dcb;
};

enum class Nv30Dpms : uint8_t { On, Standby, Suspend, Off };

// The part of the kernel channel page flips use (Nv30KernelChannel's methods of the same names).
class INv30FlipChannel {
 public:
  [[nodiscard]] virtual Nv30Status reserve_words(uint32_t words) = 0;
  [[nodiscard]] virtual Nv30Status method(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) = 0;
  virtual void kick() = 0;

 protected:
  ~INv30FlipChannel() = default;
};

class Nv30KernelFlipChannel final : public INv30FlipChannel {
 public:
  explicit Nv30KernelFlipChannel(Nv30KernelChannel& channel) : channel_(channel) {}
  Nv30Status reserve_words(uint32_t words) override { return channel_.reserve_words(words); }
  Nv30Status method(uint32_t subchannel, uint32_t method, ArrayView<const uint32_t> data) override {
    return channel_.method(subchannel, method, data);
  }
  void kick() override { channel_.kick(); }

 private:
  Nv30KernelChannel& channel_;
};

class Nv30Display {
 public:
  static constexpr uint32_t kMaxHeads = 2, kFlipQueue = 8;

  Nv30Display() = default;
  Nv30Display(const Nv30Display&) = delete;
  Nv30Display& operator=(const Nv30Display&) = delete;
  ~Nv30Display() { fini(); }

  // Builds the output list and saves every head (NvEvoNv04Display::init). BadArgument for a missing service or a bad DCB.
  [[nodiscard]] Nv30Status init(const Nv30DisplaySetup& setup);
  // Hands the display back as the VBIOS left it (every head's saved state loaded). Nothing happens before init().
  void fini();
  bool initialized() const { return __atomic_load_n(&initialized_, __ATOMIC_ACQUIRE); }
  const Nv30OutputList& outputs() const { return outputs_; }
  uint32_t heads() const { return heads_; }

  // ---- Connectors (I1) ----
  // The EDID of a connector's monitor into `out` (base block and the extension blocks that checked); the byte count, 0 for none.
  uint32_t read_edid(uint32_t connector, ByteView out);
  // Whether a monitor is there: an EDID answers, else for an analog output DAC load detection, for TV the TV sense, for an LVDS panel
  // always (a built-in panel often has no EDID). `*output` gets the output index to drive (the TMDS output of a DVI-I connector whose
  // monitor gives a digital EDID, the CRT one for an analog EDID or a load).
  [[nodiscard]] Nv30Status detect(uint32_t connector, bool* connected, uint32_t* output);

  // ---- Mode set (I2) ----
  // Shows `surface` on `head` through output `output` at `mode`, in the order of section 12. BadArgument for a head the output cannot use,
  // a mode the head or output cannot run (for a TV output: outside the standard's mode limits, or not one of the CH7006's modes of the
  // norm), or a surface outside VRAM or with a bad pitch; Busy for an integrated TV output whose DAC drives a VGA monitor on the other head
  // (or a VGA output whose DAC carries the TV); NoDevice when the head reads all-ones, the PTV block is gone or no CH7006 answers; whatever
  // the VPLL, the state load, the encoder or the output's script answers. On failure the head is left blanked.
  //
  // An integrated TV output (DCB location 0) runs the "TV encoder (PTV)" mode-set sequence: the encoder off and the head's flat-panel
  // generator disabled, idle on-chip panels moved off the head for a CTV standard, DACCLK, the head state with CR53/CR54/0x680630/TV_SETUP/
  // 0x6808c0 and the FP registers of the standard at its pixel clock (90 MHz for SD), the PTV or CTV load, TEST_CONTROL and DPMS on. An
  // external one (location 1) is a CH7006: bind the head (CR49, TV_SETUP), the head state with the TV timing registers, the encoder's mode
  // set, then the TV clock selects and the encoder's power.
  [[nodiscard]] Nv30Status set_mode(uint32_t head, uint32_t output, const nv_evo::NvEvoNv04Mode& mode, const Nv30Surface& surface);
  // The settings the next TV mode set takes. BadArgument for a value above 100 or a CH7006 setting out of range.
  [[nodiscard]] Nv30Status set_tv_settings(const Nv30TvSettings& settings);
  Nv30TvSettings tv_settings();
  // The CRTC modes a TV output offers under the current settings: the SD standard's mode list, a CTV standard's own output mode, or the
  // CH7006 modes of the norm and scale. The number written (0 for an output that is not TV, or an external one whose CH7006 does not answer).
  uint32_t tv_modes(uint32_t output, ArrayView<Nv30Mode> out);
  // Blanks the head and powers its output's timing generator or DAC down (DPMS off) and forgets the mode.
  [[nodiscard]] Nv30Status disable(uint32_t head);
  bool head_active(uint32_t head) const { return head < kMaxHeads && heads_state_[head].active; }
  uint32_t head_output(uint32_t head) const { return head < kMaxHeads ? heads_state_[head].output : 0; }
  // Pans or re-points the head at another picture (START, pitch, FIFO).
  [[nodiscard]] Nv30Status set_scanout(uint32_t head, const Nv30Surface& surface, uint32_t x, uint32_t y);

  [[nodiscard]] Nv30Status set_dpms(uint32_t head, Nv30Dpms state);
  // 256 RGB entries (768 bytes); kept and reloaded by later mode sets. In 16- and 32-bpp modes the palette is the gamma ramp.
  [[nodiscard]] Nv30Status set_palette(uint32_t head, ArrayView<const uint8_t> rgb);

  // The cursor image lives at `vram_offset` (2 KiB aligned) and `memory` is the CPU's view of those kNv30CursorBytes bytes.
  [[nodiscard]] Nv30Status set_cursor(uint32_t head, ArrayView<const uint32_t> argb, ArrayView<uint32_t> memory, uint32_t vram_offset);
  [[nodiscard]] Nv30Status show_cursor(uint32_t head, bool visible);
  [[nodiscard]] Nv30Status move_cursor(uint32_t head, int32_t x, int32_t y);

  // ---- Vblank and page flips ----
  // Binds the kernel channel's blit object to flip set-up (blit methods 0x0120 = 0, 0x0124 = 1, 0x0128 = 2), once per channel. The caller
  // holds the device lock.
  [[nodiscard]] Nv30Status attach_channel(INv30FlipChannel* channel);
  void detach_channel();
  // Queues a flip of `head` to the picture at `offset` (same pitch and depth as its mode): the blit methods and PAGE_FLIP on the kernel
  // channel, kicked. `*sequence` gets the flip's number. Busy when kFlipQueue flips are outstanding; BadArgument for an inactive head or
  // an offset outside VRAM. The caller holds the device lock.
  [[nodiscard]] Nv30Status queue_flip(uint32_t head, uint32_t offset, uint32_t* sequence);
  // The number of the last flip that completed on `head` (0 before any).
  uint32_t completed_flips(uint32_t head) const;
  uint64_t vblanks(uint32_t head) const;

  // From the interrupt handler's thread half: `count` PAGE_FLIP methods arrived (Nv30SoftwareObjects::take_page_flips of the kernel
  // channel): START of the oldest queued flips is written (it latches at the next vblank). Then vblank(head) for each head that saw one:
  // flips whose START was written complete.
  void page_flips(uint32_t count);
  void vblank(uint32_t head);

 private:
  struct HeadState {
    bool active = false;
    uint32_t output = 0;
    nv_evo::NvEvoNv04Mode mode;
    Nv30Surface surface;
    uint32_t fp_tg_control = 0;      // the value DPMS on restores
    nv_evo::NvEvoNv04HeadState state;
    uint8_t palette[kNv30PaletteBytes] = {};
    bool palette_set = false;
  };
  struct Flip {
    uint32_t head = 0, start = 0, sequence = 0;
    bool written = false;
  };

  [[nodiscard]] Nv30Status check_mode(const Nv30Output& output, uint32_t head, const nv_evo::NvEvoNv04Mode& mode, bool* dual_link) const;
  [[nodiscard]] Nv30Status check_surface(const Nv30Surface& surface, const nv_evo::NvEvoNv04Mode& mode) const;
  void route_dac(const Nv30Output& output, uint32_t head);
  void route_tmds(const Nv30Output& output, uint32_t head, bool dual_link);
  void write_tmds(uint32_t block, uint8_t reg, uint8_t value);
  [[nodiscard]] Nv30Status finish_output(const Nv30Output& output, uint32_t head, uint32_t pixel_khz, bool dual_link);
  uint32_t output_head_bits(const Nv30Output& output) const;
  [[nodiscard]] Nv30Status detect_output(uint32_t index, const Nv30Output& output, bool* present);
  uint32_t read_edid_locked(uint32_t connector, ByteView out);
  // TV (I2).
  [[nodiscard]] Nv30Status check_tv_mode(const Nv30Output& output, const nv_evo::NvEvoNv04Mode& mode) const;
  [[nodiscard]] Nv30Status dac_conflict(const Nv30Output& output, uint32_t head) const;
  [[nodiscard]] Nv30Status set_tv_mode(uint32_t head, uint32_t output, const Nv30Output& o, const nv_evo::NvEvoNv04Mode& mode, const Nv30Surface& surface);
  [[nodiscard]] Nv30Status set_external_tv_mode(uint32_t head, uint32_t output, const Nv30Output& o, const nv_evo::NvEvoNv04Mode& mode,
                                                const Nv30Surface& surface);
  // The DisplayEvo state of `head` for the mode from `base`, with this family's PLL_COEFF_SELECT and the palette kept for the head.
  [[nodiscard]] Nv30Status compute_head(uint32_t head, nv_evo::NvEvoNv04Output kind, bool off_chip, const nv_evo::NvEvoNv04Mode& mode,
                                        const Nv30Surface& surface, const nv_evo::NvEvoNv04HeadState& base, nv_evo::NvEvoNv04HeadState& next);
  // Records a successful mode set of `head`.
  void head_set(uint32_t head, uint32_t output, const nv_evo::NvEvoNv04Mode& mode, const Nv30Surface& surface, const nv_evo::NvEvoNv04HeadState& next);
  void move_idle_panels(uint32_t head);
  [[nodiscard]] Nv30Status tv_dpms(uint32_t head, const Nv30Output& output, bool on);
  Nv30Ch7006* ch7006(uint32_t index, const Nv30Output& output);
  Nv30TvConnector tv_connector(uint32_t index) const;
  void restore_tv();

  Nv30DisplaySetup setup_{};
  Nv30Chip chip_{};
  Nv30OutputList outputs_;
  Optional<nv_evo::NvEvoNv04Display> display_;
  HeadState heads_state_[kMaxHeads];
  uint32_t heads_ = 0;
  bool initialized_ = false;
  kernel::Mutex lock_;

  // TV state (lock_): the PTV block (when the DCB has an integrated TV output and PTV answers), the CH7006 of each external TV output
  // (probed on first use), the last sense of each TV output and the settings.
  Optional<Nv30TvEncoder> tv_encoder_;
  Optional<Nv30Ch7006> ch7006_[Nv30OutputList::kMaxOutputs];
  Nv30TvSense tv_sense_[Nv30OutputList::kMaxOutputs];
  Nv30TvSettings tv_settings_{};

  // Flip state (flip_lock_).
  kernel::Mutex flip_lock_;
  INv30FlipChannel* channel_ = nullptr;
  Flip flips_[kFlipQueue];
  uint32_t flip_first_ = 0, flip_count_ = 0;
  uint32_t flip_sequence_ = 0;
  uint32_t completed_[kMaxHeads] = {};   // atomic
  uint64_t vblanks_[kMaxHeads] = {};     // atomic
};

}  // namespace hardware::nv_nv30
