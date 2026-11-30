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

#include "Hardware/AudioDevice/Intel/IntelHdaAudioDevice.hpp"
#include "Hardware/Bus/Pci/FirmwareDriverDetach.hpp"
#include "Kernel/Delay.hpp"
#include "console.hpp"

namespace hardware {

namespace {
constexpr uint32_t kPciCommand = 0x04;

// Controller registers.
constexpr uint32_t kGcap = 0x00, kGctl = 0x08, kStatests = 0x0E, kIntctl = 0x20;
constexpr uint32_t kDpLower = 0x70, kDpUpper = 0x74, kDpEnable = 1;      // the DMA position buffer
constexpr uint32_t kPositionWords = 64;      // (two words for each of the 30 streams a controller may have, rounded up)
constexpr uint32_t kCorbLower = 0x40, kCorbUpper = 0x44, kCorbWrite = 0x48, kCorbRead = 0x4A, kCorbControl = 0x4C,
                   kCorbSize = 0x4E;
constexpr uint32_t kRirbLower = 0x50, kRirbUpper = 0x54, kRirbWrite = 0x58, kRirbCount = 0x5A, kRirbControl = 0x5C,
                   kRirbStatus = 0x5D, kRirbSize = 0x5E;
constexpr uint32_t kGctlReset = 1u << 0;  // 0 = held in reset
constexpr uint16_t kPointerReset = 1u << 15;
constexpr uint8_t kRingDmaRun = 1u << 1;
// RIRBCTL bit 0: raise the response-interrupt flag (RIRBSTS bit 0) when RINTCNT responses are in. QEMU counts responses until that flag is set and
// cleared and then stops taking commands, so without it only the first verb is ever answered (the interrupt itself stays off: see INTCTL).
constexpr uint8_t kRirbResponseInterrupt = 1u << 0;

// Stream descriptor registers (relative to the descriptor).
constexpr uint32_t kSdControl = 0x00, kSdTag = 0x02, kSdPosition = 0x04, kSdBufferLength = 0x08, kSdLastIndex = 0x0C,
                   kSdFormat = 0x12, kSdListLower = 0x18, kSdListUpper = 0x1C;
constexpr uint8_t kSdReset = 1u << 0, kSdRun = 1u << 1;
constexpr uint16_t kFormat48k16bitStereo = 0x0011;

// Codec verbs. A 12-bit verb carries an 8-bit payload, a 4-bit verb a 16-bit one.
constexpr uint32_t kGetParameter = 0xF00, kGetConnectionList = 0xF02, kGetConfigDefault = 0xF1C;
constexpr uint32_t kSetConnectionSelect = 0x701, kSetPower = 0x705, kSetChannelStream = 0x706, kSetPinControl = 0x707,
                   kSetEapd = 0x70C;
constexpr uint32_t kSetFormat = 0x2, kSetAmplifier = 0x3;
// Digital outputs (HDMI and DisplayPort): the pin's sense, the converter's digital output and channel count, and the codec's buffer for the audio InfoFrame (the DIP buffer)
constexpr uint32_t kGetPinSense = 0xF09, kSetDigiConvert1 = 0x70D, kSetChannelCount = 0x72D, kSetDipIndex = 0x730, kSetDipData = 0x731, kSetDipXmit = 0x732;
constexpr uint32_t kSensePresence = 1u << 31, kSenseEldValid = 1u << 30;
constexpr uint32_t kDigiEnable = 0x01;
constexpr uint32_t kDipXmitDisable = 0x00, kDipXmitBest = 0xC0;           // not sent / sent every frame
constexpr uint8_t kAudioInfoframeType = 0x84, kAudioInfoframeVersion = 1, kAudioInfoframeLength = 10;
constexpr uint32_t kAudioInfoframeBytes = 4 + kAudioInfoframeLength;      // the header, the checksum and the ten data bytes

// Parameters.
constexpr uint8_t kParamNodeCount = 0x04, kParamFunctionGroupType = 0x05, kParamWidgetCaps = 0x09, kParamPcmRates = 0x0A,
                  kParamPinCaps = 0x0C, kParamInputAmpCaps = 0x0D, kParamConnectionLength = 0x0E, kParamOutputAmpCaps = 0x12;
constexpr uint32_t kWidgetOutput = 0, kWidgetInput = 1, kWidgetMixer = 2, kWidgetSelector = 3, kWidgetPin = 4;
constexpr uint32_t kCapsOutputAmp = 1u << 2, kCapsAmpOverride = 1u << 3, kCapsFormatOverride = 1u << 4, kCapsInputAmp = 1u << 1;
constexpr uint32_t kPinCapsInput = 1u << 5, kPinCapsOutput = 1u << 4, kPinCapsEapd = 1u << 16, kPinCapsHdmi = 1u << 7, kPinCapsDisplayPort = 1u << 24;
constexpr uint32_t kPcm48k = 1u << 6, kPcm16bit = 1u << 17;

constexpr uint32_t kRingTimeoutUs = 50000;
constexpr uint8_t kWantDigital = 0xFE;      // pick_pin's "a digital pin with a display" (the device types are four bits)

uint32_t widget_type(uint32_t caps) { return (caps >> 20) & 0xF; }
}  // namespace

// The only volatile accesses: the controller's registers are memory-mapped at an address that is valid as it is (the BAR is identity mapped).
uint8_t PhysicalHdaRegisters::read8(uint32_t r) { return *reinterpret_cast<volatile uint8_t*>(base_ + r); }
uint16_t PhysicalHdaRegisters::read16(uint32_t r) { return *reinterpret_cast<volatile uint16_t*>(base_ + r); }
uint32_t PhysicalHdaRegisters::read32(uint32_t r) { return *reinterpret_cast<volatile uint32_t*>(base_ + r); }
void PhysicalHdaRegisters::write8(uint32_t r, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(base_ + r) = v; }
void PhysicalHdaRegisters::write16(uint32_t r, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(base_ + r) = v; }
void PhysicalHdaRegisters::write32(uint32_t r, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(base_ + r) = v; }

// Waits until (register & mask) == value, for up to timeout_us.
bool IntelHdaAudioDevice::wait_register(uint32_t reg, uint32_t mask, uint32_t value, uint32_t timeout_us) const {
  for (uint32_t waited = 0; waited <= timeout_us; waited += 50) {
    uint32_t current;
    switch (mask > 0xFFFF ? 4 : mask > 0xFF ? 2 : 1) {
      case 4: current = read32(reg); break;
      case 2: current = read16(reg); break;
      default: current = read8(reg); break;
    }
    if ((current & mask) == value) return true;
    hardware::delay_us(50);
  }
  return false;
}

bool IntelHdaAudioDevice::dma_reachable(uint64_t address, uint64_t bytes) const {
  return dma64_ || address + bytes <= 0x100000000ull;
}

bool IntelHdaAudioDevice::reset_controller() {
  write32(kGctl, 0);
  if (!wait_register(kGctl, kGctlReset, 0, 100000)) return false;
  hardware::delay_us(200);
  write32(kGctl, kGctlReset);
  if (!wait_register(kGctl, kGctlReset, kGctlReset, 100000)) return false;
  // A codec needs a little time to announce itself after the link comes up.
  hardware::delay_us(1000);
  for (int i = 0; i < 100 && !(read16(kStatests) & 0x7FFF); ++i) hardware::delay_us(1000);
  const uint16_t codecs = read16(kStatests) & 0x7FFF;
  if (!codecs) return false;
  codec_ = 0;
  while (!(codecs & (1u << codec_))) ++codec_;
  return true;
}

bool IntelHdaAudioDevice::start_command_rings() {
  write8(kCorbControl, 0);
  write8(kRirbControl, 0);
  // Largest ring each side supports: 256, 16 or 2 entries (size register bits 6, 5, 4).
  const uint8_t corb_caps = read8(kCorbSize) >> 4, rirb_caps = read8(kRirbSize) >> 4;
  const uint32_t corb_code = (corb_caps & 4) ? 2 : (corb_caps & 2) ? 1 : 0;
  const uint32_t rirb_code = (rirb_caps & 4) ? 2 : (rirb_caps & 2) ? 1 : 0;
  static constexpr uint32_t kEntryCounts[3] = {2, 16, 256};
  corb_entries_ = kEntryCounts[corb_code];
  rirb_entries_ = kEntryCounts[rirb_code];
  write8(kCorbSize, static_cast<uint8_t>(corb_code));
  write8(kRirbSize, static_cast<uint8_t>(rirb_code));

  // (a resume keeps the rings of the first start: the sizes the controller supports do not change)
  if (corb_.size() != uint64_t{corb_entries_} * 4) {
    release_view(allocator_, corb_);
    corb_ = allocate_dma_view<uint8_t>(allocator_, uint64_t{corb_entries_} * 4, 128);
  }
  if (rirb_.size() != uint64_t{rirb_entries_} * 8) {
    release_view(allocator_, rirb_);
    rirb_ = allocate_dma_view<uint8_t>(allocator_, uint64_t{rirb_entries_} * 8, 128);
  }
  if (corb_.empty() || rirb_.empty() || !dma_reachable(reinterpret_cast<uint64_t>(corb_.data()), corb_.size()) ||
      !dma_reachable(reinterpret_cast<uint64_t>(rirb_.data()), rirb_.size()))
    return false;
  corb_.fill(0);
  rirb_.fill(0);
  const uint64_t corb_address = reinterpret_cast<uint64_t>(corb_.data());
  const uint64_t rirb_address = reinterpret_cast<uint64_t>(rirb_.data());
  write32(kCorbLower, static_cast<uint32_t>(corb_address));
  write32(kCorbUpper, static_cast<uint32_t>(corb_address >> 32));
  write32(kRirbLower, static_cast<uint32_t>(rirb_address));
  write32(kRirbUpper, static_cast<uint32_t>(rirb_address >> 32));

  // The DMA position buffer: the controller writes the streams' positions there from now on (a controller without it ignores the registers; refresh() finds
  // out which by comparing). Without memory for it the positions are read from the registers.
  if (positions_.empty()) positions_ = allocate_dma_view<uint32_t>(allocator_, kPositionWords, 128);
  if (!positions_.empty() && !dma_reachable(reinterpret_cast<uint64_t>(positions_.data()), positions_.size() * 4)) release_view(allocator_, positions_);
  if (!positions_.empty()) {
    positions_.fill(0);
    const uint64_t positions_address = reinterpret_cast<uint64_t>(positions_.data());
    write32(kDpUpper, static_cast<uint32_t>(positions_address >> 32));
    write32(kDpLower, static_cast<uint32_t>(positions_address) | kDpEnable);
  }
  {
    kernel::ScopedMutex guard(mutex_);      // (refresh() keeps these, under the same lock: a resume runs beside the callers that ask for the position)
    position_agreed_ = position_disagreed_ = 0;
    set_position_buffer_trusted(false);      // (a controller just reset: its buffer is to be believed anew)
    position_read_us_ = position_checked_us_ = 0;
  }

  // Reset the read pointer of the CORB (set the bit, see it stick, clear it, see that stick) and the write pointer of the RIRB.
  write16(kCorbRead, kPointerReset);
  if (!wait_register(kCorbRead, kPointerReset, kPointerReset, 10000)) return false;
  write16(kCorbRead, 0);
  if (!wait_register(kCorbRead, kPointerReset, 0, 10000)) return false;
  write16(kCorbWrite, 0);
  corb_write_ = 0;
  write16(kRirbWrite, kPointerReset);
  rirb_read_ = 0;
  write16(kRirbCount, 1);
  write8(kRirbStatus, 0x05);
  write8(kCorbControl, kRingDmaRun);
  write8(kRirbControl, kRingDmaRun | kRirbResponseInterrupt);
  return true;
}

// Sends one command (everything below the codec address) and waits for the answer.
bool IntelHdaAudioDevice::verb(uint8_t nid, uint32_t command, uint32_t* response) {
  kernel::ScopedMutex guard(codec_mutex_);
  const uint32_t entry = (uint32_t{codec_} << 28) | (uint32_t{nid} << 20) | (command & 0xFFFFF);
  corb_write_ = (corb_write_ + 1) % corb_entries_;
  const ByteView slot = corb_.subview(uint64_t{corb_write_} * 4, 4);
  for (uint32_t i = 0; i < 4; ++i) slot[i] = static_cast<uint8_t>(entry >> (8 * i));
  __atomic_thread_fence(__ATOMIC_RELEASE);
  write16(kCorbWrite, static_cast<uint16_t>(corb_write_));

  for (uint32_t waited = 0; waited < kRingTimeoutUs; waited += 20) {
    if ((read16(kRirbWrite) & 0xFF) != rirb_read_) {
      rirb_read_ = (rirb_read_ + 1) % rirb_entries_;
      __atomic_thread_fence(__ATOMIC_ACQUIRE);
      const ConstByteView answer = ConstByteView(rirb_).subview(uint64_t{rirb_read_} * 8, 4);
      if (response) *response = answer[0] | (answer[1] << 8) | (answer[2] << 16) | (uint32_t{answer[3]} << 24);
      write8(kRirbStatus, 0x05);
      return true;
    }
    hardware::delay_us(20);
  }
  return false;
}

bool IntelHdaAudioDevice::get_parameter(uint8_t nid, uint8_t parameter, uint32_t* response) {
  return verb(nid, (kGetParameter << 8) | parameter, response);
}

// The connection list of a node: the ids of the nodes it can take its input from.
uint32_t IntelHdaAudioDevice::connections(uint8_t nid, uint8_t* out, uint32_t capacity) {
  uint32_t length_word = 0;
  if (!get_parameter(nid, kParamConnectionLength, &length_word)) return 0;
  const uint32_t length = length_word & 0x7F;
  const bool long_form = length_word & 0x80;  // 16-bit entries
  const uint32_t per_word = long_form ? 2 : 4;
  uint32_t count = 0;
  uint32_t previous = 0;
  for (uint32_t index = 0; index < length && count < capacity; index += per_word) {
    uint32_t word = 0;
    if (!verb(nid, (kGetConnectionList << 8) | index, &word)) return count;
    for (uint32_t i = 0; i < per_word && index + i < length && count < capacity; ++i) {
      const uint32_t raw = long_form ? (word >> (16 * i)) & 0xFFFF : (word >> (8 * i)) & 0xFF;
      const bool range = raw & (long_form ? 0x8000u : 0x80u);
      const uint32_t value = raw & (long_form ? 0x7FFFu : 0x7Fu);
      if (range && count > 0) {  // every node from the previous entry up to this one
        for (uint32_t n = previous + 1; n <= value && count < capacity; ++n) out[count++] = static_cast<uint8_t>(n);
      } else {
        out[count++] = static_cast<uint8_t>(value);
      }
      previous = value;
    }
  }
  return count;
}

IntelHdaAudioDevice::Amplifier IntelHdaAudioDevice::amplifier(uint8_t nid, uint8_t parameter) {
  Amplifier amp;
  uint32_t caps = 0;
  const uint32_t widget = widget_caps_[nid];
  // A widget with the override bit describes its own amplifier; otherwise the function group's applies.
  if (!get_parameter((widget & kCapsAmpOverride) ? nid : function_group_, parameter, &caps)) return amp;
  amp.present = true;
  amp.offset = caps & 0x7F;
  amp.steps = (caps >> 8) & 0x7F;
  amp.can_mute = caps & 0x80000000u;
  return amp;
}

// Depth-first from a pin towards a converter: pins and mixers/selectors pass through, a converter ends it.
bool IntelHdaAudioDevice::search_converter(uint8_t nid, uint32_t depth) {
  if (depth >= kMaxPath || !widget_caps_[nid]) return false;
  const uint32_t type = widget_type(widget_caps_[nid]);
  path_[depth].nid = nid;
  if (type == kWidgetOutput) {
    path_length_ = depth + 1;
    return true;
  }
  if (type != kWidgetMixer && type != kWidgetSelector && !(type == kWidgetPin && depth == 0)) return false;
  uint8_t list[32];
  const uint32_t count = connections(nid, list, sizeof(list));
  path_[depth].connections = static_cast<uint8_t>(count);
  for (uint32_t i = 0; i < count; ++i) {
    path_[depth].select = static_cast<uint8_t>(i);
    if (search_converter(list[i], depth + 1)) return true;
  }
  return false;
}

// Reads the node tree and picks the output pin to use and the converter behind it.
bool IntelHdaAudioDevice::find_output_path() {
  uint32_t groups = 0;
  if (!get_parameter(0, kParamNodeCount, &groups)) return false;
  const uint32_t first_group = (groups >> 16) & 0xFF, group_count = groups & 0xFF;
  for (uint32_t g = first_group; g < first_group + group_count && g < 256; ++g) {
    uint32_t type = 0;
    if (get_parameter(static_cast<uint8_t>(g), kParamFunctionGroupType, &type) && (type & 0xFF) == 1) {  // audio function group
      function_group_ = static_cast<uint8_t>(g);
      break;
    }
  }
  if (!function_group_) return false;
  verb(function_group_, (kSetPower << 8) | 0, nullptr);  // D0: fully on
  hardware::delay_us(10000);

  uint32_t widgets = 0;
  if (!get_parameter(function_group_, kParamNodeCount, &widgets)) return false;
  const uint32_t first = (widgets >> 16) & 0xFF, count = widgets & 0xFF;
  first_widget_ = first;
  widget_count_ = count;
  for (uint32_t n = first; n < first + count && n < 256; ++n) {
    uint32_t caps = 0;
    if (get_parameter(static_cast<uint8_t>(n), kParamWidgetCaps, &caps)) widget_caps_[n] = caps ? caps : 1;  // never 0 for a widget that exists
  }

  // Candidate pins in order of preference: line out, speaker, headphones; then a digital (HDMI or DisplayPort) pin with a display and a valid ELD behind it, then one with a display; then
  // any other output pin (a digital one without a display: it carries sound when one is connected, see retarget()).
  static constexpr uint8_t kPreference[] = {0, 1, 2};
  for (uint8_t wanted : kPreference)
    if (pick_pin(wanted, 0)) return true;
  for (int level = 2; level >= 1; --level)
    if (pick_pin(kWantDigital, level)) return true;
  return pick_pin(0xFF, 0);
}

bool IntelHdaAudioDevice::pin_is_digital(uint8_t, uint32_t pin_caps) const { return (pin_caps & (kPinCapsHdmi | kPinCapsDisplayPort)) != 0; }

uint32_t IntelHdaAudioDevice::pin_sense(uint8_t nid) {
  uint32_t sense = 0;
  return verb(nid, kGetPinSense << 8, &sense) ? sense : 0;
}

// One pass over the pins for find_output_path: output pins of the device type `wanted` (kWantDigital: digital pins whose sense has the bits `sense_level` asks for, 0xFF: any), the
// first that has a converter behind it becomes the path.
bool IntelHdaAudioDevice::pick_pin(uint8_t wanted, int sense_level) {
  for (uint32_t n = first_widget_; n < first_widget_ + widget_count_ && n < 256; ++n) {
    if (widget_type(widget_caps_[n]) != kWidgetPin) continue;
    uint32_t pin_caps = 0, config = 0;
    if (!get_parameter(static_cast<uint8_t>(n), kParamPinCaps, &pin_caps) || !(pin_caps & kPinCapsOutput)) continue;
    if (!verb(static_cast<uint8_t>(n), (kGetConfigDefault << 8), &config)) continue;
    if (((config >> 30) & 3) == 1) continue;  // no physical connection
    const bool digital = pin_is_digital(static_cast<uint8_t>(n), pin_caps);
    uint32_t sense = 0;
    if (digital) sense = pin_sense(static_cast<uint8_t>(n));
    if (wanted == kWantDigital) {
      const uint32_t needed = sense_level >= 2 ? (kSensePresence | kSenseEldValid) : kSensePresence;
      if (!digital || (sense & needed) != needed) continue;
    } else if (wanted != 0xFF && ((config >> 20) & 0xF) != wanted) {
      continue;
    }
    path_length_ = 0;
    if (!search_converter(static_cast<uint8_t>(n), 0)) continue;
    pin_has_eapd_ = pin_caps & kPinCapsEapd;
    pin_control_ = ((config >> 20) & 0xF) == 2 ? 0xC0 : 0x40;  // headphones also need their amplifier enabled
    digital_ = digital;
    display_present_ = digital && (sense & (kSensePresence | kSenseEldValid)) == (kSensePresence | kSenseEldValid);
    return true;
  }
  return false;
}

// Powers up and unmutes every node on the path and sets the converter's format and stream.
bool IntelHdaAudioDevice::configure_path() {
  const uint8_t pin = path_[0].nid, dac = path_[path_length_ - 1].nid;

  // The converter must be able to play what we send.
  uint32_t rates = 0;
  const bool own_formats = widget_caps_[dac] & kCapsFormatOverride;
  if (!get_parameter(own_formats ? dac : function_group_, kParamPcmRates, &rates) || !(rates & kPcm48k) ||
      !(rates & kPcm16bit))
    return false;

  for (uint32_t i = 0; i < path_length_; ++i) {
    const Hop& hop = path_[i];
    verb(hop.nid, (kSetPower << 8) | 0, nullptr);
    if (i + 1 < path_length_ && hop.connections > 1) verb(hop.nid, (kSetConnectionSelect << 8) | hop.select, nullptr);
    const uint32_t caps = widget_caps_[hop.nid], type = widget_type(caps);
    if (caps & kCapsOutputAmp) {
      const Amplifier amp = amplifier(hop.nid, kParamOutputAmpCaps);
      const uint32_t gain = amp.offset ? amp.offset : amp.steps;
      verb(hop.nid, (kSetAmplifier << 16) | (1u << 15) | (1u << 13) | (1u << 12) | gain, nullptr);
    }
    // A mixer or selector has an input amplifier per connection; open the one the path comes in on.
    if (i > 0 && i + 1 < path_length_ && (type == kWidgetMixer || type == kWidgetSelector) && (caps & kCapsInputAmp)) {
      const Amplifier amp = amplifier(hop.nid, kParamInputAmpCaps);
      const uint32_t gain = amp.offset ? amp.offset : amp.steps;
      verb(hop.nid, (kSetAmplifier << 16) | (1u << 14) | (1u << 13) | (1u << 12) | (uint32_t{hop.select} << 8) | gain, nullptr);
    }
  }

  verb(pin, (kSetPinControl << 8) | pin_control_, nullptr);
  if (pin_has_eapd_) verb(pin, (kSetEapd << 8) | 0x02, nullptr);
  if (digital_) {
    verb(dac, (kSetDigiConvert1 << 8) | kDigiEnable, nullptr);        // the converter's digital output on
    verb(dac, (kSetChannelCount << 8) | 1, nullptr);                  // two channels (the count minus one)
    send_audio_infoframe(pin);
  }
  verb(dac, (kSetChannelStream << 8) | (kStreamTag << 4), nullptr);
  verb(dac, (kSetFormat << 16) | kFormat48k16bitStereo, nullptr);

  // The volume control: the converter's amplifier if it has gain steps, else the pin's.
  uint8_t volume_nid = 0;
  Amplifier volume_amp;
  const uint8_t candidates[2] = {dac, pin};
  for (uint8_t nid : candidates) {
    if (!(widget_caps_[nid] & kCapsOutputAmp)) continue;
    const Amplifier amp = amplifier(nid, kParamOutputAmpCaps);
    if (amp.steps > 0 || amp.can_mute) {
      volume_nid = nid;
      volume_amp = amp;
      break;
    }
  }
  kernel::ScopedMutex guard(mutex_);   // (set_volume() reads them under it)
  volume_nid_ = volume_nid;
  volume_amp_ = volume_amp;
  return true;
}

// The audio InfoFrame of two channel PCM (CTA-861: type 0x84, version 1, ten data bytes of which only the channel count - 1 in the first is not zero; everything else "refer to stream
// header") through the pin's DIP buffer, packet 0, sent every frame.
void IntelHdaAudioDevice::send_audio_infoframe(uint8_t pin) {
  uint8_t frame[kAudioInfoframeBytes] = {kAudioInfoframeType, kAudioInfoframeVersion, kAudioInfoframeLength, 0, 0x01};
  uint8_t sum = 0;
  for (uint8_t b : frame) sum = static_cast<uint8_t>(sum + b);
  frame[3] = static_cast<uint8_t>(0 - sum);
  verb(pin, (kSetDipXmit << 8) | kDipXmitDisable, nullptr);     // not while it is being written
  verb(pin, (kSetDipIndex << 8) | 0, nullptr);                  // packet 0 (the audio InfoFrame), byte 0; the data verb counts on
  for (uint8_t b : frame) verb(pin, (kSetDipData << 8) | b, nullptr);
  verb(pin, (kSetDipXmit << 8) | kDipXmitBest, nullptr);
}

// The current path switched off: nothing is driven out of the pin and the converter takes no stream (a digital pin also stops sending its InfoFrame and the digital output goes off).
void IntelHdaAudioDevice::silence_path() {
  if (path_length_ == 0) return;
  const uint8_t pin = path_[0].nid, dac = path_[path_length_ - 1].nid;
  if (digital_) {
    verb(pin, (kSetDipXmit << 8) | kDipXmitDisable, nullptr);
    verb(dac, (kSetDigiConvert1 << 8) | 0, nullptr);
  }
  verb(pin, (kSetPinControl << 8) | 0, nullptr);
  verb(dac, (kSetChannelStream << 8) | 0, nullptr);
}

bool IntelHdaAudioDevice::retarget() {
  kernel::ScopedMutex power(power_mutex_);
  return retarget_locked();
}

bool IntelHdaAudioDevice::connections_changed() {
  kernel::ScopedMutex power(power_mutex_);
  bool ok = false;
  if (power_state() == PowerState::Suspended) ok = resume_locked();   // (the resume reads the pins again: nothing more to do)
  else if (power_state() == PowerState::Active) ok = retarget_locked();
  if (ok) __atomic_add_fetch(&connection_changes_, 1, __ATOMIC_RELAXED);
  return ok;
}

bool IntelHdaAudioDevice::retarget_locked() {
  if (!running_ || !regs_ || power_state() != PowerState::Active) return false;   // (a resume finds the pin again by itself)
  silence_path();
  path_length_ = 0;
  digital_ = false;
  display_present_ = false;
  if (!find_output_path() || !configure_path()) return false;
  kernel::ScopedMutex guard(mutex_);
  apply_volume();
  return true;
}

// Programs one stream descriptor to run through a cyclic buffer, described by `descriptors`
// (allocated and filled here), and starts it.
bool IntelHdaAudioDevice::run_stream(uint32_t stream, ArrayView<BufferDescriptor>& descriptors, uint64_t ring_address,
                                     uint8_t tag) {
  if (descriptors.empty()) descriptors = allocate_dma_view<BufferDescriptor>(allocator_, kEntries, 128);   // (kept across a resume)
  if (descriptors.empty() ||
      !dma_reachable(reinterpret_cast<uint64_t>(descriptors.data()), descriptors.size() * sizeof(BufferDescriptor)) ||
      !dma_reachable(ring_address, kRingBytes))
    return false;
  for (uint32_t i = 0; i < kEntries; ++i) {
    descriptors[i].address = ring_address + uint64_t{i} * kEntryBytes;
    descriptors[i].length = kEntryBytes;
    descriptors[i].flags = 0;  // no interrupt on completion
  }

  // Reset the stream descriptor, then program it.
  write8(stream + kSdControl, kSdReset);
  if (!wait_register(stream + kSdControl, kSdReset, kSdReset, 10000)) return false;
  write8(stream + kSdControl, 0);
  if (!wait_register(stream + kSdControl, kSdReset, 0, 10000)) return false;

  const uint64_t list = reinterpret_cast<uint64_t>(descriptors.data());
  write32(stream + kSdListLower, static_cast<uint32_t>(list));
  write32(stream + kSdListUpper, static_cast<uint32_t>(list >> 32));
  write32(stream + kSdBufferLength, kRingBytes);
  write16(stream + kSdLastIndex, kEntries - 1);
  write16(stream + kSdFormat, kFormat48k16bitStereo);
  write8(stream + kSdTag, static_cast<uint8_t>(tag << 4));
  __atomic_thread_fence(__ATOMIC_RELEASE);
  write8(stream + kSdControl, kSdRun);
  return true;
}

bool IntelHdaAudioDevice::initialize() {
  if (external_) {
    regs_ = external_;
  } else {
    if (device_.class_code != 0x04 || device_.subclass != 0x03) return false;
    registers_ = pci_->memory_bar(device_.address, 0);
    if (!registers_) return false;
    physical_.set_base(registers_);
    regs_ = &physical_;

    detach_firmware_drivers(st_, device_.address);
    owns_device_ = true;
    const uint32_t command = pci_->read32(device_.address, kPciCommand) & 0xFFFF;
    pci_->write32(device_.address, kPciCommand, command | (1u << 1) | (1u << 2));  // memory space, bus master
  }
  controller_owned_ = true;

  const uint16_t capabilities = read16(kGcap);
  const uint32_t input_streams = (capabilities >> 8) & 0xF, output_streams = (capabilities >> 12) & 0xF;
  dma64_ = capabilities & 1;
  if (output_streams == 0) {
    shutdown();
    return false;
  }
  input_streams_ = input_streams;
  stream_ = 0x80 + 0x20 * input_streams;  // the output descriptors follow the input ones

  // Each step names itself on the debug console when it fails: a controller that is silently skipped looks like a machine without sound.
  const char* failed = nullptr;
  if (!reset_controller()) failed = "no codec answered after the controller reset";
  else if (!start_command_rings()) failed = "could not start the command rings";
  else if (!find_output_path()) failed = "no output pin with a converter behind it";
  else if (!configure_path()) failed = "the converter cannot play 48 kHz 16-bit";
  else if (!ring_.allocate(allocator_, kRingBytes)) failed = "could not allocate the playback buffer";
  else if (!run_stream(stream_, descriptors_, ring_.address(), kStreamTag)) failed = "could not start the output stream";
  if (failed) {
    console::debug_puts("hda: ");
    console::debug_puts(failed);
    console::debug_puts("\n");
    shutdown();
    return false;
  }
  write32(kIntctl, 0);  // polled
  running_ = true;
  position_read_us_ = 0;
  apply_volume();
  capture_.start();  // the input is optional
  return true;
}

void IntelHdaAudioDevice::shutdown() {
  kernel::ScopedMutex power(power_mutex_);
  if (power_state() != PowerState::Active) {
    wake_function();   // (the function back in D0 for the firmware, and the observer told before the registers below are written)
    set_power_state(PowerState::Active);
  }
  capture_.stop();
  {
    kernel::ScopedMutex guard(mutex_);
    running_ = false;
    set_hardware_usable(true);
  }
  if (regs_ && controller_owned_) {
    write8(stream_ + kSdControl, 0);
    write8(kCorbControl, 0);
    write8(kRirbControl, 0);
    write32(kGctl, 0);  // the controller stops DMA into our memory
    wait_register(kGctl, kGctlReset, 0, 100000);
  }
  controller_owned_ = false;
  ring_.release(allocator_);
  release_view(allocator_, descriptors_);
  release_view(allocator_, corb_);
  release_view(allocator_, rirb_);
  release_view(allocator_, positions_);
  if (owns_device_) {
    owns_device_ = false;
    reattach_firmware_drivers(st_, device_.address);
  }
}

void IntelHdaAudioDevice::apply_volume() {
  if (!running_ || !volume_nid_ || !hardware_usable()) return;   // (suspended: the resume applies it)
  const bool silent = muted_ || volume_ == 0;
  const uint32_t top = volume_amp_.offset ? volume_amp_.offset : volume_amp_.steps;  // gain value for 0 dB
  uint32_t gain = volume_ * top / kAudioMaxVolume;
  uint32_t flags = (1u << 15) | (1u << 13) | (1u << 12);  // output amplifier, both channels
  if (silent) {
    if (volume_amp_.can_mute) flags |= 1u << 7;
    else gain = 0;
  }
  verb(volume_nid_, (kSetAmplifier << 16) | flags | gain, nullptr);
}

uint32_t IntelHdaAudioDevice::hardware_position() { return read32(stream_ + kSdPosition) % kRingBytes; }

// --- Runtime power

void IntelHdaAudioDevice::refresh() {
  if (!running_ || !hardware_usable()) {      // (suspended: nothing plays, the ring is empty)
    position_read_us_ = 0;
    return;
  }
  const uint64_t now = hardware::uptime_us();
  if (position_read_us_ == 0 || now == 0 || now - position_read_us_ >= kPositionAgeUs) {
    const bool buffer = !positions_.empty() && !position_buffer_refused_ && now != 0;
    if (buffer && position_buffer_trusted() && position_checked_us_ != 0 && now - position_checked_us_ < kPositionCheckUs) {
      position_ = buffer_position();
    } else {
      position_ = hardware_position();
      if (buffer) {
        // (how far the register is from the buffer, either way round the ring)
        const uint32_t ahead = (position_ + kRingBytes - buffer_position()) % kRingBytes;
        const bool agree = ahead <= kPositionSlackBytes || kRingBytes - ahead <= kPositionSlackBytes;
        position_checked_us_ = now;
        if (agree) {
          position_disagreed_ = 0;
          // (a buffer of zeros agrees with a stream that has not moved: only positions past the slack say that the controller writes it)
          if (!position_buffer_trusted() && position_ > kPositionSlackBytes && ++position_agreed_ >= kPositionAgreements) set_position_buffer_trusted(true);
        } else {
          position_agreed_ = 0;
          if (++position_disagreed_ >= kPositionAgreements) {
            position_buffer_refused_ = true;
            set_position_buffer_trusted(false);
          }
        }
      }
    }
    position_read_us_ = now;
  }
  ring_.advance(position_);
}

// The output stream's position as the controller last wrote it into the position buffer (its first word of the stream's two). The controller writes the word
// while this reads it: an aligned 32-bit load is whole either way.
uint32_t IntelHdaAudioDevice::buffer_position() const { return buffer_position_of(stream_); }

// (`stream`: the register offset of a stream's descriptor)
uint32_t IntelHdaAudioDevice::buffer_position_of(uint32_t stream) const {
  const uint64_t index = uint64_t{(stream - 0x80) / 0x20} * 2;      // (the descriptors start at 0x80, 0x20 apart: those of the input streams first)
  if (index >= positions_.size()) return 0;
  return __atomic_load_n(&positions_[index], __ATOMIC_RELAXED) % kRingBytes;
}

uint32_t IntelHdaAudioDevice::write(ConstByteView pcm) {
  if (pcm.empty()) {
    kernel::ScopedMutex guard(mutex_);
    refresh();
    return 0;
  }
  __atomic_add_fetch(&activity_, 1, __ATOMIC_RELAXED);
  // A suspend may slip in between the resume and the lock (it needs an empty ring and an idle period, so hardly ever): then round again.
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (!hardware_usable() && !resume()) break;
    kernel::ScopedMutex guard(mutex_);
    if (!running_) break;
    if (!hardware_usable()) continue;
    refresh();
    const uint32_t taken = ring_.write(pcm);
    if (taken == 0) ++write_failures_;
    return taken;
  }
  kernel::ScopedMutex guard(mutex_);
  ++write_failures_;
  return 0;
}

bool IntelHdaAudioDevice::suspend() {
  kernel::ScopedMutex power(power_mutex_);
  return suspend_locked();
}

bool IntelHdaAudioDevice::resume() {
  kernel::ScopedMutex power(power_mutex_);
  return resume_locked();
}

void IntelHdaAudioDevice::set_idle_suspend_ms(uint32_t milliseconds) {
  kernel::ScopedMutex power(power_mutex_);
  __atomic_store_n(&idle_ms_, milliseconds, __ATOMIC_RELAXED);
  idle_ms_set_ = true;
  timer_started_ = false;
}

void IntelHdaAudioDevice::set_power_observer(IPciFunctionPowerObserver* observer, uint32_t idle_ms) {
  kernel::ScopedMutex power(power_mutex_);
  observer_ = observer;
  if (observer && !idle_ms_set_) {
    __atomic_store_n(&idle_ms_, idle_ms, __ATOMIC_RELAXED);
    timer_started_ = false;
  }
  if (observer && power_state() == PowerState::Suspended) observer->function_idle(device_.address);
}

void IntelHdaAudioDevice::service(uint64_t now_ms) {
  kernel::ScopedMutex power(power_mutex_);
  const uint64_t activity = __atomic_load_n(&activity_, __ATOMIC_RELAXED);
  if (!timer_started_ || activity != seen_activity_ || now_ms < last_active_ms_) {   // (a clock that went back: start again)
    seen_activity_ = activity;
    last_active_ms_ = now_ms;
    timer_started_ = true;
    return;
  }
  const uint32_t idle = idle_suspend_ms();
  if (idle == 0 || power_state() != PowerState::Active || now_ms - last_active_ms_ < idle) return;
  (void)suspend_locked();   // (refused while audio is queued: tried again on the next call)
}

bool IntelHdaAudioDevice::suspend_locked() {
  if (power_state() == PowerState::Suspended) return true;
  if (power_state() != PowerState::Active || !regs_ || !controller_owned_ || capture_.active()) return false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!running_) return false;
    refresh();
    if (ring_.queued() > 0) return false;   // still playing
    set_hardware_usable(false);             // from here on the playback path leaves the registers alone
  }
  // The output stream, the codec's function group (D3), the command rings and the link; then the function itself (D3hot, the header saved).
  write8(stream_ + kSdControl, 0);
  (void)wait_register(stream_ + kSdControl, kSdRun, 0, 10000);
  if (function_group_) verb(function_group_, (kSetPower << 8) | 3, nullptr);
  write8(kCorbControl, 0);
  write8(kRirbControl, 0);
  write32(kGctl, 0);
  (void)wait_register(kGctl, kGctlReset, 0, 100000);
  if (pci_) {
    saved_header_ = pci_save_header(*pci_, device_.address);
    (void)pci_set_function_power(*pci_, device_.address, PciFunctionPowerState::D3Hot);   // (no PM capability: the link reset is all there is)
  }
  set_power_state(PowerState::Suspended);
  __atomic_add_fetch(&suspends_, 1, __ATOMIC_RELAXED);
  if (observer_) observer_->function_idle(device_.address);   // (not before: the registers were still being written)
  return true;
}

void IntelHdaAudioDevice::wake_function() {
  if (observer_) observer_->function_busy(device_.address);   // (first: it may have to power the GPU up for the function to answer at all)
  if (!pci_) return;
  if (pci_set_function_power(*pci_, device_.address, PciFunctionPowerState::D0)) hardware::delay_us(kPciD3hotToD0Us);
  pci_restore_header(*pci_, device_.address, saved_header_);
}

bool IntelHdaAudioDevice::resume_locked() {
  if (power_state() == PowerState::Active) return true;
  if (power_state() == PowerState::Failed) return false;
  wake_function();
  // As initialize(): the codec is found again (it lost everything with the link reset, and a display may have come or gone meanwhile).
  path_length_ = 0;
  digital_ = false;
  display_present_ = false;
  function_group_ = 0;
  const char* failed = nullptr;
  if (!reset_controller()) failed = "no codec answered after the resume";
  else if (!start_command_rings()) failed = "could not start the command rings after the resume";
  else if (!find_output_path()) failed = "no output pin after the resume";
  else if (!configure_path()) failed = "the converter cannot play 48 kHz 16-bit after the resume";
  if (!failed) {
    {
      kernel::ScopedMutex guard(mutex_);
      ring_.reset(0);   // (empty when it was suspended; the stream starts at the beginning again)
      position_read_us_ = 0;
    }
    if (!run_stream(stream_, descriptors_, ring_.address(), kStreamTag)) failed = "could not start the output stream after the resume";
  }
  if (failed) {
    console::debug_puts("hda: ");
    console::debug_puts(failed);
    console::debug_puts("\n");
    {
      kernel::ScopedMutex guard(mutex_);
      running_ = false;
    }
    // Left as a suspend leaves it (link in reset, function in D3hot): nothing will use it, and the GPU need not stay up for it.
    write8(stream_ + kSdControl, 0);
    write8(kCorbControl, 0);
    write8(kRirbControl, 0);
    write32(kGctl, 0);
    (void)wait_register(kGctl, kGctlReset, 0, 100000);
    if (pci_) (void)pci_set_function_power(*pci_, device_.address, PciFunctionPowerState::D3Hot);
    set_power_state(PowerState::Failed);
    if (observer_) observer_->function_idle(device_.address);
    return false;
  }
  write32(kIntctl, 0);
  {
    kernel::ScopedMutex guard(mutex_);
    set_hardware_usable(true);
    apply_volume();
  }
  set_power_state(PowerState::Active);
  __atomic_add_fetch(&resumes_, 1, __ATOMIC_RELAXED);
  timer_started_ = false;   // (the idle period starts again)
  return true;
}


// Depth-first from a converter towards an input pin (of the kind `wanted_device`, or any if 0xFF).
bool IntelHdaAudioDevice::search_pin(uint8_t nid, uint32_t depth, uint8_t wanted_device, Hop* path, uint32_t* length,
                                     uint8_t* device) {
  if (depth >= kMaxPath || !widget_caps_[nid]) return false;
  const uint32_t type = widget_type(widget_caps_[nid]);
  path[depth].nid = nid;
  if (type == kWidgetPin) {
    uint32_t pin_caps = 0, config = 0;
    if (depth == 0 || !get_parameter(nid, kParamPinCaps, &pin_caps) || !(pin_caps & kPinCapsInput)) return false;
    if (!verb(nid, kGetConfigDefault << 8, &config) || ((config >> 30) & 3) == 1) return false;
    const uint8_t kind = (config >> 20) & 0xF;
    if (wanted_device != 0xFF && kind != wanted_device) return false;
    *length = depth + 1;
    *device = kind;
    return true;
  }
  if (type != kWidgetInput && type != kWidgetMixer && type != kWidgetSelector) return false;
  if (type == kWidgetInput && depth != 0) return false;
  uint8_t list[32];
  const uint32_t count = connections(nid, list, sizeof(list));
  path[depth].connections = static_cast<uint8_t>(count);
  for (uint32_t i = 0; i < count; ++i) {
    path[depth].select = static_cast<uint8_t>(i);
    if (search_pin(list[i], depth + 1, wanted_device, path, length, device)) return true;
  }
  return false;
}

bool IntelHdaAudioDevice::Capture::start() {
  IntelHdaAudioDevice& d = owner_;
  if (!d.input_streams_) return false;
  stream_ = 0x80;  // the first input descriptor

  // Find an input pin and the converter that can listen to it: microphone first, then line in, then any input.
  static constexpr uint8_t kPreference[] = {0xA, 0x8, 0xFF};
  uint8_t kind = 0xFF;
  bool found = false;
  for (uint8_t wanted : kPreference) {
    for (uint32_t n = d.first_widget_; n < d.first_widget_ + d.widget_count_ && n < 256 && !found; ++n)
      if (widget_type(d.widget_caps_[n]) == kWidgetInput) found = d.search_pin(static_cast<uint8_t>(n), 0, wanted, path_, &path_length_, &kind);
    if (found) break;
  }
  if (!found) return false;
  pin_control_ = kind == 0xA ? 0x24 : 0x20;  // input enable (a microphone also gets its bias voltage)

  const uint8_t adc = path_[0].nid, pin = path_[path_length_ - 1].nid;
  uint32_t rates = 0;
  const bool own_formats = d.widget_caps_[adc] & kCapsFormatOverride;
  if (!d.get_parameter(own_formats ? adc : d.function_group_, kParamPcmRates, &rates) || !(rates & kPcm48k) || !(rates & kPcm16bit))
    return false;

  amp_nid_ = 0;
  for (uint32_t i = 0; i < path_length_; ++i) {
    const Hop& hop = path_[i];
    d.verb(hop.nid, (kSetPower << 8) | 0, nullptr);
    if (i + 1 < path_length_ && hop.connections > 1) d.verb(hop.nid, (kSetConnectionSelect << 8) | hop.select, nullptr);
    if (!(d.widget_caps_[hop.nid] & kCapsInputAmp)) continue;
    // Open the input amplifier of the connection the path uses (a pin has only one).
    const uint32_t index = i + 1 < path_length_ ? hop.select : 0;
    const Amplifier amp = d.amplifier(hop.nid, kParamInputAmpCaps);
    const uint32_t top = amp.offset ? amp.offset : amp.steps;
    d.verb(hop.nid, (kSetAmplifier << 16) | (1u << 14) | (1u << 13) | (1u << 12) | (index << 8) | top, nullptr);
    if (i == 0 && amp.present) {  // the converter's amplifier is the level control
      amp_nid_ = hop.nid;
      amp_index_ = static_cast<uint8_t>(index);
      amp_ = amp;
    }
  }
  d.verb(pin, (kSetPinControl << 8) | pin_control_, nullptr);
  d.verb(adc, (kSetChannelStream << 8) | (kCaptureStreamTag << 4), nullptr);
  d.verb(adc, (kSetFormat << 16) | kFormat48k16bitStereo, nullptr);

  if (!ring_.allocate(d.allocator_, kRingBytes) || !d.run_stream(stream_, descriptors_, ring_.address(), kCaptureStreamTag)) {
    stop();
    return false;
  }
  owns_stream_ = true;
  running_ = true;
  return true;
}

void IntelHdaAudioDevice::Capture::stop() {
  IntelHdaAudioDevice& d = owner_;
  if (owns_stream_ && d.regs_) d.write8(stream_ + kSdControl, 0);
  owns_stream_ = false;
  running_ = false;
  ring_.release(d.allocator_);
  release_view(d.allocator_, descriptors_);
}

// (from the position buffer once the output stream has found the controller to keep it - refresh() -: the capture hub asks every few milliseconds, with or
// without a listener, and each read of the register is an exit to the hypervisor)
uint32_t IntelHdaAudioDevice::Capture::hardware_position() {
  if (owner_.position_buffer_trusted()) return owner_.buffer_position_of(stream_);
  return owner_.read32(stream_ + kSdPosition) % kRingBytes;
}

bool IntelHdaAudioDevice::Capture::hardware_gain() const { return amp_nid_ && amp_.offset > 0; }

void IntelHdaAudioDevice::Capture::apply_gain() {
  if (!running_ || !hardware_gain()) return;
  const bool silent = muted_ || gain_ == 0;
  uint32_t value = gain_ * amp_.offset / kAudioMaxVolume;  // attenuation from the 0 dB point
  uint32_t flags = (1u << 14) | (1u << 13) | (1u << 12) | (uint32_t{amp_index_} << 8);  // input amplifier, both channels
  if (silent) {
    if (amp_.can_mute) flags |= 1u << 7;
    else value = 0;
  }
  owner_.verb(amp_nid_, (kSetAmplifier << 16) | flags | value, nullptr);
}

}  // namespace hardware
