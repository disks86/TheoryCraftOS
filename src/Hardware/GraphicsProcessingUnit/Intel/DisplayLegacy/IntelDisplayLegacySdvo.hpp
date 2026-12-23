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

// SDVO (docs/Hardware/Intel/DisplayLegacy.md section 12.13, 12.13.1, 12.13.2; command layouts in DisplayLegacy.Sdvo.md, opcodes in
// DisplayLegacy.Tables.md table 4): the external SDVO transmitter chip behind the SDVOB/SDVOC port registers of Gen3, Gen4 and G4x and
// the PCH_SDVOB port of Ibex Peak and Cougar Point.
//
//   - IntelDisplayLegacySdvoChip: the command protocol over the chip's I2C control bus (arguments to registers 0x07 downward, the
//     opcode to 0x08, the status at 0x09 polled 5 times 15 us apart and 9 more times 15 ms apart, the reply from 0x0A upward), and one
//     typed call per command the sequences use: capabilities, attached displays, pixel clock ranges, the input/output map, targets,
//     timings (DTD), preferred input timings, clock rate multiplier, trained inputs, active outputs, the DDC bus switch, encode,
//     colorimetry, pixel replication, the data island buffers (HBUF), audio state and the TV formats and SDTV resolutions.
//   - IntelDisplayLegacySdvoDdc: the monitor's DDC behind the chip, as an II2cBus (SET_CONTROL_BUS_SWITCH before each transfer), so the
//     EDID is read with i2c_edid::read().
//   - sdvo_dtd_from_mode / sdvo_mode_from_dtd: the detailed timing descriptor of SET/GET_*_TIMINGS.
//   - IntelDisplayLegacySdvoPort: the port register (value, the GMCH SDVOB/SDVOC write interference, the Ibex Peak double write, the
//     Ibex Peak pipe B workaround on disable).
//   - IntelDisplayLegacySdvoEncoder: the output as an IModeSetEncoder for the mode sets of sections 12.1 and 12.3: compute() asks the chip
//     for the pipe timing of a TV or LVDS output, pre_enable() runs the command sequence of 12.13 (with the HDMI infoframe, colorimetry and
//     audio of 12.13.1 and the TV format of 12.13.2), enable() lights the port, waits two vblanks, checks the trained input and activates
//     the output; disable() reverses it.
//
// Concurrency: the chip and the port are used under the family unit's mode-set lock, one thread at a time; the control bus is the
// display's GMBUS, which the same lock serialises.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyByteLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySdvoTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// --- Byte images

// A field of an argument or reply image (DisplayLegacy.Sdvo.md). get: 0 when the field reaches past the image; set: false then.
[[nodiscard]] uint32_t byte_field_get(ConstByteView image, const ByteField& field);
[[nodiscard]] bool byte_field_set(ByteView image, const ByteField& field, uint32_t value);

// --- Values the generated tables do not carry (section 12.13.1)

namespace sdvo {
inline constexpr uint8_t kAddressPortB = 0x70;          // 8-bit I2C address of the chip on port B (the VBT may give another)
inline constexpr uint8_t kAddressPortC = 0x72;
inline constexpr uint8_t kHbufIndexEld = 0;             // SDVO_HBUF_INDEX_ELD
inline constexpr uint8_t kHbufIndexAvi = 1;             // SDVO_HBUF_INDEX_AVI_IF
inline constexpr uint8_t kHbufTxDisabled = 0;           // SDVO_HBUF_TX_DISABLED
inline constexpr uint8_t kHbufTxOnce = 2u << 6;         // SDVO_HBUF_TX_ONCE
inline constexpr uint8_t kHbufTxVsync = 3u << 6;        // SDVO_HBUF_TX_VSYNC
inline constexpr uint8_t kAudioEldValid = 1u << 0;      // SDVO_AUDIO_ELD_VALID
inline constexpr uint8_t kAudioPresenceDetect = 1u << 1;
inline constexpr uint8_t kAudioCpReady = 1u << 2;
inline constexpr uint8_t kEncodeDvi = 0;
inline constexpr uint8_t kEncodeHdmi = 1;
// SDVO_COLORIMETRY_RGB256 / RGB220: bits of GET_COLORIMETRY_CAP and values of SET_COLORIMETRY. The document names them without
// values; these come from the reference driver's intel_sdvo_regs.h (status file, "Facts settled from the reference driver").
inline constexpr uint8_t kColorimetryRgb256 = 1u << 0;
inline constexpr uint8_t kColorimetryRgb220 = 1u << 1;
// The DTD flags byte (part 2 byte 4): digital separate sync, interlace, sync polarities.
inline constexpr uint8_t kDtdFlagSeparateSync = 0x18;
inline constexpr uint8_t kDtdFlagInterlaced = 0x80;
inline constexpr uint8_t kDtdFlagHsyncPositive = 0x02;
inline constexpr uint8_t kDtdFlagVsyncPositive = 0x04;
inline constexpr uint32_t kMaxArgs = 8;                 // argument registers 0x07..0x00
inline constexpr uint32_t kMaxReply = 8;                // return registers 0x0A..0x11
inline constexpr uint32_t kHbufChunk = 8;               // SET/GET_HBUF_DATA carry 8 bytes
inline constexpr uint32_t kHbufMax = 256;               // GET_HBUF_INFO returns size - 1 in one byte
inline constexpr uint32_t kFastPolls = 5;               // status polls 15 us apart
inline constexpr uint32_t kSlowPolls = 9;               // then 15 ms apart
inline constexpr uint64_t kFastPollUs = 15;
inline constexpr uint64_t kSlowPollUs = 15000;
}  // namespace sdvo

// The outcome of one command: the chip's status code, or why it was not reached.
enum class SdvoResult : uint8_t {
  Ok,                    // SDVO_CMD_STATUS_SUCCESS
  NoDevice,              // the I2C transfer failed (no acknowledge): no chip at the address, or it stopped answering
  PowerOn,               // SDVO_CMD_STATUS_POWER_ON: the chip has not run a command since its reset
  NotSupported,          // SDVO_CMD_STATUS_NOTSUPP
  InvalidArgument,       // SDVO_CMD_STATUS_INVALID_ARG
  Pending,               // still pending (or "target not specified") after the 15th status read
  ScalingNotSupported,   // SDVO_CMD_STATUS_SCALING_NOT_SUPP
  UnknownStatus,         // a status code the protocol does not define
  BadRequest,            // more than 8 argument or reply bytes, or a value the command cannot carry (nothing was sent)
  BadReply,              // the reply contradicts the command (a buffer size the data does not fit, ...)
};
[[nodiscard]] const char* sdvo_result_name(SdvoResult result);
// The status the display sequences report for a failed command.
[[nodiscard]] DisplayStatus sdvo_display_status(SdvoResult result);

// GET_DEVICE_CAPS (intel_sdvo_caps).
struct SdvoCaps {
  uint8_t vendor_id = 0;
  uint8_t device_id = 0;
  uint8_t device_rev_id = 0;
  uint8_t version_major = 0;
  uint8_t version_minor = 0;
  uint8_t num_inputs = 0;
  bool smooth_scaling = false;
  bool sharp_scaling = false;
  bool up_scaling = false;
  bool down_scaling = false;
  bool stall_support = false;
  uint16_t output_flags = 0;   // SDVO_OUTPUT_* bits the chip has
};
[[nodiscard]] SdvoCaps sdvo_caps_from_reply(ConstByteView reply);

// GET_INTERRUPT_EVENT_SOURCE (intel_sdvo_get_interrupt_event_source_response, DisplayLegacy.Sdvo.md section 7).
struct SdvoInterruptEvents {
  uint16_t outputs = 0;              // interrupt_status: the SDVO_OUTPUT_* outputs whose attach state changed
  bool ambient_light = false;
  bool hdmi_audio_encrypt_change = false;
};
// Empty for a reply shorter than the layout's 3 bytes.
[[nodiscard]] Optional<SdvoInterruptEvents> sdvo_interrupt_events_from_reply(ConstByteView reply);

// The kind of an SDVO_OUTPUT_* bit.
enum class SdvoOutputKind : uint8_t { None, Tmds, Rgb, Tv, Lvds };
[[nodiscard]] SdvoOutputKind sdvo_output_kind(uint16_t output);

// --- Detailed timing descriptor (section 12.13 tables)

struct SdvoDtd {
  uint8_t part1[8] = {};
  uint8_t part2[8] = {};
  [[nodiscard]] uint8_t sdvo_flags() const { return part2[5]; }
};
// The DTD of a mode (clock rounded down to 10 kHz). Empty when a value does not fit its field (clock above 655350 kHz, active or blank
// above 4095, horizontal sync offset or width above 1023, vertical sync offset above 255, vertical sync width above 63), or the mode is
// out of order.
[[nodiscard]] Optional<SdvoDtd> sdvo_dtd_from_mode(const DisplayMode& mode, uint8_t sdvo_flags = 0);
// The mode a DTD describes (blanking equals the totals' difference: the DTD has no borders).
[[nodiscard]] DisplayMode sdvo_mode_from_dtd(const SdvoDtd& dtd);

// --- TV formats (section 12.13.2)

// The 45 one-hot TV standards in the order of intel_sdvo_tv_format: the 19 SDTV standards (bit 0 upward), then the HDTV standards.
enum class SdvoTvStandard : uint8_t {
  NtscM, NtscJ, Ntsc443, PalB, PalD, PalG, PalH, PalI, PalM, PalN, PalNc, Pal60, SecamB, SecamD, SecamG, SecamK, SecamK1, SecamL,
  Secam60,
  Smpte240m1080i59, Smpte240m1080i60, Smpte260m1080i59, Smpte260m1080i60, Smpte274m1080i50, Smpte274m1080i59, Smpte274m1080i60,
  Smpte274m1080p23, Smpte274m1080p24, Smpte274m1080p25, Smpte274m1080p29, Smpte274m1080p30, Smpte274m1080p50, Smpte274m1080p59,
  Smpte274m1080p60, Smpte295m1080i50, Smpte295m1080p50, Smpte296m720p59, Smpte296m720p60, Smpte296m720p50, Smpte293m480p59,
  Smpte170m480i59, Iturbt601576i50, Iturbt601576p50, Eia7702a480i60, Eia7702a480p60,
};
inline constexpr uint32_t kSdvoTvStandards = 45;
inline constexpr uint32_t kSdvoSdtvStandards = 19;

struct SdvoTvFormat {
  uint8_t bytes[sdvo::layout_tv_format::kSize] = {};
  [[nodiscard]] bool has(SdvoTvStandard standard) const;
  void set(SdvoTvStandard standard, bool on);
  [[nodiscard]] static SdvoTvFormat only(SdvoTvStandard standard);
  [[nodiscard]] bool empty() const;
};

// The SDTV resolutions of GET_SDTV_RESOLUTION_SUPPORT's reply, in bit order.
struct SdvoResolution {
  uint16_t width, height;
};
inline constexpr uint32_t kSdvoSdtvResolutions = 19;
[[nodiscard]] SdvoResolution sdvo_sdtv_resolution(uint32_t index);

// --- The chip

struct SdvoPreferredTimingRequest {
  uint32_t clock_khz = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  bool interlace = false;
  bool scaled = false;
};

class IntelDisplayLegacySdvoChip {
 public:
  // `address8` is the 8-bit I2C address (sdvo::kAddressPortB/C, or the VBT's).
  IntelDisplayLegacySdvoChip(II2cBus& bus, driver::ITimeSource& time, uint8_t address8);
  IntelDisplayLegacySdvoChip(const IntelDisplayLegacySdvoChip&) = delete;
  IntelDisplayLegacySdvoChip& operator=(const IntelDisplayLegacySdvoChip&) = delete;

  // One command: the arguments (at most 8), the opcode, the status polls, then `reply.size()` return bytes (at most 8).
  [[nodiscard]] SdvoResult command(uint8_t opcode, ConstByteView args, ByteView reply);
  // The arguments and the opcode in one I2C transfer, without reading the status (the DDC bus switch, which must come immediately
  // before the forwarded transaction). NoDevice when the transfer fails, BadRequest for more than 8 arguments.
  [[nodiscard]] SdvoResult post_command(uint8_t opcode, ConstByteView args);

  [[nodiscard]] SdvoResult get_caps(SdvoCaps* caps);
  [[nodiscard]] SdvoResult get_attached_displays(uint16_t* outputs);
  [[nodiscard]] SdvoResult get_active_outputs(uint16_t* outputs);
  [[nodiscard]] SdvoResult set_active_outputs(uint16_t outputs);
  // Hotplug (Tables.md table 4, opcodes 0x0C to 0x0F): the outputs whose attach changes the chip can signal on the SDVO interrupt
  // line, the outputs set to signal them (two bytes of SDVO_OUTPUT_* flags each way), and the event source of the last interrupt.
  [[nodiscard]] SdvoResult get_hot_plug_support(uint16_t* outputs);
  [[nodiscard]] SdvoResult set_active_hot_plug(uint16_t outputs);
  [[nodiscard]] SdvoResult get_active_hot_plug(uint16_t* outputs);
  [[nodiscard]] SdvoResult get_interrupt_event_source(SdvoInterruptEvents* events);
  // The input (or output) pixel clock range in kHz.
  [[nodiscard]] SdvoResult get_input_pixel_clock_range(uint32_t* min_khz, uint32_t* max_khz);
  [[nodiscard]] SdvoResult get_output_pixel_clock_range(uint32_t* min_khz, uint32_t* max_khz);
  [[nodiscard]] SdvoResult set_in_out_map(uint16_t input0, uint16_t input1);
  [[nodiscard]] SdvoResult set_target_input(bool input1);
  [[nodiscard]] SdvoResult set_target_output(uint16_t output);
  [[nodiscard]] SdvoResult set_output_timings(const SdvoDtd& dtd);
  [[nodiscard]] SdvoResult set_input_timings(const SdvoDtd& dtd);
  [[nodiscard]] SdvoResult get_input_timings(SdvoDtd* dtd);
  [[nodiscard]] SdvoResult get_output_timings(SdvoDtd* dtd);
  // CREATE_PREFERRED_INPUT_TIMING then GET_PREFERRED_INPUT_TIMING_PART1/2. BadRequest for a clock or size the arguments cannot carry.
  [[nodiscard]] SdvoResult preferred_input_timing(const SdvoPreferredTimingRequest& request, SdvoDtd* dtd);
  [[nodiscard]] SdvoResult get_supported_clock_rate_mults(uint8_t* mults);
  [[nodiscard]] SdvoResult set_clock_rate_mult(uint8_t mult);   // sdvo::kClockRateMult1X/2X/4X
  [[nodiscard]] SdvoResult get_clock_rate_mult(uint8_t* mult);
  [[nodiscard]] SdvoResult get_trained_inputs(bool* input0, bool* input1);
  // SET_CONTROL_BUS_SWITCH: forwards the following I2C transaction to the DDC bus (sdvo::kControlBusDdc1..3 or kControlBusProm).
  [[nodiscard]] SdvoResult set_control_bus_switch(uint8_t bus);
  // GET_SUPP_ENCODE (DVI and HDMI revisions; NotSupported on a chip without HDMI), SET_ENCODE.
  [[nodiscard]] SdvoResult get_supported_encode(uint8_t* dvi_rev, uint8_t* hdmi_rev);
  [[nodiscard]] SdvoResult set_encode(uint8_t mode);
  [[nodiscard]] SdvoResult get_colorimetry_cap(uint8_t* caps);
  [[nodiscard]] SdvoResult set_colorimetry(uint8_t colorimetry);
  [[nodiscard]] SdvoResult set_pixel_replication(uint8_t repeat);
  // Section 12.13.1: SET_HBUF_INDEX [index, 0], GET_HBUF_INFO (size - 1), SET_HBUF_DATA in 8-byte chunks to the buffer's size
  // (zero-padded), SET_HBUF_TXRATE. BadReply when `data` does not fit the buffer.
  [[nodiscard]] SdvoResult write_hbuf(uint8_t index, ConstByteView data, uint8_t tx_rate);
  // Reads a whole buffer (GET_HBUF_DATA 8 bytes at a time) into `out` (at most its size); *size is the buffer's size.
  [[nodiscard]] SdvoResult read_hbuf(uint8_t index, ByteView out, uint32_t* size);
  [[nodiscard]] SdvoResult set_audio_state(uint8_t state);
  [[nodiscard]] SdvoResult get_audio_state(uint8_t* state);
  [[nodiscard]] SdvoResult get_supported_tv_formats(SdvoTvFormat* formats);
  [[nodiscard]] SdvoResult set_tv_format(const SdvoTvFormat& format);
  [[nodiscard]] SdvoResult get_tv_format(SdvoTvFormat* format);
  // The SDTV resolutions (bits of sdvo_sdtv_resolution) the chip offers for one SDTV standard. BadRequest for an HDTV standard.
  [[nodiscard]] SdvoResult get_sdtv_resolutions(SdvoTvStandard standard, uint32_t* resolutions);

  [[nodiscard]] II2cBus& bus() const { return bus_; }
  [[nodiscard]] uint8_t address7() const { return address7_; }

 private:
  [[nodiscard]] bool write_register(uint8_t reg, uint8_t value);
  [[nodiscard]] bool read_register(uint8_t reg, uint8_t* value);
  [[nodiscard]] SdvoResult read_status();
  [[nodiscard]] SdvoResult get_dtd(uint8_t part1_opcode, uint8_t part2_opcode, SdvoDtd* dtd);
  [[nodiscard]] SdvoResult set_dtd(uint8_t part1_opcode, uint8_t part2_opcode, const SdvoDtd& dtd);
  [[nodiscard]] SdvoResult get_clock_range(uint8_t opcode, uint32_t* min_khz, uint32_t* max_khz);
  [[nodiscard]] SdvoResult command_u8(uint8_t opcode, uint8_t value);
  [[nodiscard]] SdvoResult command_u16(uint8_t opcode, uint16_t value);
  [[nodiscard]] SdvoResult query_u8(uint8_t opcode, uint8_t* value);
  [[nodiscard]] SdvoResult query_u16(uint8_t opcode, uint16_t* value);

  II2cBus& bus_;
  driver::ITimeSource& time_;
  uint8_t address7_;
};

// The monitor's DDC behind the chip (section 12.13): each transfer is preceded by SET_CONTROL_BUS_SWITCH with `ddc_bus`, written without
// a status poll so that no other command comes between the switch and the transfer. The EDID is read with i2c_edid::read(ddc, &edid).
class IntelDisplayLegacySdvoDdc final : public II2cBus {
 public:
  IntelDisplayLegacySdvoDdc(IntelDisplayLegacySdvoChip& chip, uint8_t ddc_bus) : chip_(chip), ddc_bus_(ddc_bus) {}
  [[nodiscard]] bool transfer(ArrayView<Message> messages) override;

 private:
  IntelDisplayLegacySdvoChip& chip_;
  uint8_t ddc_bus_;
};

// The clock rate multiplier of section 12.13: 1 when the pixel clock is at least 100 MHz, 2 at least 50 MHz, else 4. The PLL then
// produces the pixel clock times this (GmchPipeRequest::pixel_multiplier).
[[nodiscard]] uint8_t sdvo_pixel_multiplier(uint32_t pixel_clock_khz);
// The SET_CLOCK_RATE_MULT value of a multiplier (1, 2 or 4); 0 for any other.
[[nodiscard]] uint8_t sdvo_clock_rate_mult_code(uint8_t multiplier);

// --- The port register

enum class SdvoPortLayout : uint8_t {
  Gmch,   // GEN3_SDVOB/SDVOC on Gen3, Gen4 and G4x
  Ibx,    // PCH_SDVOB on Ibex Peak: pipe select bit 30
  Cpt,    // PCH_SDVOB on Cougar Point: pipe select 30:29
};
// Ports by number: 1 B, 2 C.
[[nodiscard]] Optional<SdvoPortLayout> sdvo_port_layout(const Chip& chip, uint8_t port);
[[nodiscard]] Optional<reg::Reg> sdvo_port_register(const Chip& chip, uint8_t port);

struct SdvoPortSettings {
  uint8_t pipe = 0;
  bool hsync_high = false;          // sync polarities (Gen4, G4x and the PCH)
  bool vsync_high = false;
  bool stall = false;               // SDVO_STALL_SELECT, before Ironlake (the input timing's SDVO_NEED_TO_STALL)
  uint8_t pixel_multiplier = 1;     // i915G/GM: SDVO_PORT_MULTIPLY (the other platforms carry it in DPLL/DPLL_MD)
  bool audio = false;               // the audio enable (bit 6) with the port enable
};
// The pre-enable value of section 12.13 (without SDVO_ENABLE): pipe select, phase select (9 on Gen3, 0 later), border (GMCH), sync
// polarities (Gen4 on), stall (GMCH), multiplier (i915G/GM), and on GMCH the bits `current` must keep (SDVOB 26, 17, 16, 14; SDVOC 26,
// 17). The PCH ports have no stall bit: `stall` is not written there (the document sets it only before Ironlake). Empty for a pipe the
// layout cannot select or a multiplier outside 1 to 6.
[[nodiscard]] Optional<uint32_t> sdvo_port_value(const Chip& chip, uint8_t port, const SdvoPortSettings& settings, uint32_t current);

class IntelDisplayLegacySdvoPort {
 public:
  IntelDisplayLegacySdvoPort(const DisplayIo& io, uint8_t port);
  IntelDisplayLegacySdvoPort(const IntelDisplayLegacySdvoPort&) = delete;
  IntelDisplayLegacySdvoPort& operator=(const IntelDisplayLegacySdvoPort&) = delete;

  [[nodiscard]] bool exists() const { return exists_; }
  [[nodiscard]] uint8_t port() const { return port_; }
  [[nodiscard]] SdvoPortLayout layout() const { return layout_; }
  [[nodiscard]] bool detected() const;   // SDVO_DETECTED (the strap)
  [[nodiscard]] bool enabled() const;

  // Writes the pre-enable value (without SDVO_ENABLE). InvalidArgument when sdvo_port_value refuses; WrongState with the port enabled.
  [[nodiscard]] DisplayStatus prepare(const SdvoPortSettings& settings);
  // Sets SDVO_ENABLE (and the audio enable). WrongState before prepare().
  [[nodiscard]] DisplayStatus enable();
  // Clears SDVO_ENABLE and the audio enable; on Ibex Peak with the port on pipe B the workaround of section 16 (underrun reporting of
  // pipe A and PCH transcoder A off meanwhile when `irq` is given).
  [[nodiscard]] DisplayStatus disable(DisplayInterrupts* irq = nullptr);

 private:
  // GMCH: the target register, then SDVOB and SDVOC twice, each with its own value. Ibex Peak: twice. Cougar Point: once. Posting reads.
  void write_value(uint32_t value);

  DisplayIo io_;
  uint8_t port_;
  bool exists_ = false;
  SdvoPortLayout layout_ = SdvoPortLayout::Gmch;
  reg::Reg reg_{};
  uint32_t value_ = 0;
  SdvoPortSettings settings_;
  bool prepared_ = false;
};

// --- The output in the mode sets

struct SdvoOutputSettings {
  uint16_t output = 0;              // the one SDVO_OUTPUT_* bit to drive (TMDS, RGB, TV or LVDS)
  // TMDS outputs (section 12.13.1).
  bool hdmi = false;                // HDMI sink: SET_ENCODE HDMI, colorimetry, AVI infoframe (else SET_ENCODE DVI where the chip has it)
  bool limited_range = false;       // RGB 16-235 when the chip offers SDVO_COLORIMETRY_RGB220
  ConstByteView avi;                // the whole AVI infoframe (header, checksum, payload), sent every vsync; empty: none
  bool pixel_replication = false;   // the mode's pixels are sent twice (SET_PIXEL_REPLI 1)
  ConstByteView eld;                // HDMI audio: the sink's ELD (empty: no audio)
  // TV outputs (section 12.13.2).
  SdvoTvFormat tv_format;
  // TV and LVDS: the chip scales the pipe timing to the output (preferred input timing "scaled").
  bool scaled = false;
};

class IntelDisplayLegacySdvoEncoder final : public IModeSetEncoder {
 public:
  IntelDisplayLegacySdvoEncoder(const DisplayIo& io, IntelDisplayLegacySdvoPort& port, IntelDisplayLegacySdvoChip& chip,
                                const SdvoOutputSettings& settings, DisplayInterrupts* interrupts)
      : io_(io), port_(port), chip_(chip), settings_(settings), interrupts_(interrupts) {}

  // Before the plan: the pipe timing for `output_mode` on the output. TMDS and RGB: the same mode. TV and LVDS (section 12.13.2 steps 1
  // and 2): SET_TARGET_OUTPUT, SET_OUTPUT_TIMINGS, the preferred input timing; the returned DTD is the pipe mode, and its SDVO flags
  // go to SET_INPUT_TIMINGS (SDVO_NEED_TO_STALL also sets the port's stall bit before Ironlake). InvalidArgument for an output the
  // settings do not name or a mode no DTD carries; the chip's refusal otherwise.
  [[nodiscard]] DisplayStatus compute(const DisplayMode& output_mode, DisplayMode* pipe_mode);
  [[nodiscard]] SdvoResult last_result() const { return last_; }
  [[nodiscard]] uint8_t pixel_multiplier() const { return multiplier_; }

  [[nodiscard]] uint32_t outputs() const override { return kOutputSdvoB << (port_.port() - 1); }
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Sdvo; }
  [[nodiscard]] bool sdvo_timing() const override { return true; }
  // Section 12.13 pre-enable: the command sequence, then the port register without its enable bit. WrongState before compute() or when
  // the context's mode is not the computed pipe mode.
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  // The port enable, two vblanks, GET_TRAINED_INPUTS (a chip that answers "input 0 not trained" fails the step and the port goes off;
  // a chip without the command is trusted), SET_ACTIVE_OUTPUTS.
  [[nodiscard]] DisplayStatus enable(const EncoderContext& context) override;
  // SET_ACTIVE_OUTPUTS 0, the audio state 0, the port off (with the Ibex Peak workaround).
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;

 private:
  [[nodiscard]] DisplayStatus fail(SdvoResult result);
  [[nodiscard]] DisplayStatus hdmi_steps();

  DisplayIo io_;
  IntelDisplayLegacySdvoPort& port_;
  IntelDisplayLegacySdvoChip& chip_;
  SdvoOutputSettings settings_;
  DisplayInterrupts* interrupts_;
  SdvoDtd output_dtd_{};
  SdvoDtd input_dtd_{};
  DisplayMode pipe_mode_{};
  bool computed_ = false;
  bool audio_on_ = false;
  uint8_t multiplier_ = 1;
  SdvoResult last_ = SdvoResult::Ok;
};

}  // namespace hardware::intel_display_legacy
