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
#include "Hardware/VirtualReality/Valve/LighthouseProtocol.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware {
namespace lighthouse {

namespace {
constexpr float kPi = 3.14159265358979f;
constexpr float kGravity = 9.80665f;
}  // namespace

// --- The IMU ---------------------------------------------------------------------------------------------------------------------------
bool decode_imu_report(ConstByteView report, ArrayView<ImuSample> out) {
  if (report.size() != kImuReportSize || report[0] != kReportImu || out.size() < kImuSamplesPerReport) [[unlikely]] return false;
  ByteReader in(report.dropped(1));
  for (uint32_t i = 0; i < kImuSamplesPerReport; ++i) {
    ImuSample& s = out[i];
    for (int16_t& a : s.accel) a = static_cast<int16_t>(in.le16());
    for (int16_t& g : s.gyro) g = static_cast<int16_t>(in.le16());
    s.ticks = in.le32();
    s.sequence = in.u8();
  }
  return in.ok();
}

uint32_t ImuSequencer::take(ArrayView<const ImuSample> slots, ArrayView<ImuSample> out) {
  if (slots.size() != kImuSamplesPerReport) [[unlikely]] return 0;
  const uint8_t a = slots[0].sequence, b = slots[1].sequence, c = slots[2].sequence;
  // (the slot after the newest one holds the oldest sample: Monado's oldest_sequence_index)
  uint32_t i = a == static_cast<uint8_t>(b + 2) ? 1 : b == static_cast<uint8_t>(c + 2) ? 2 : 0;
  uint32_t taken = 0;
  for (uint32_t n = 0; n < kImuSamplesPerReport; ++n, i = (i + 1) % kImuSamplesPerReport) {
    const uint8_t seq = slots[i].sequence;
    const bool seen = started_ && (seq == last_ || seq == static_cast<uint8_t>(last_ - 1) || seq == static_cast<uint8_t>(last_ - 2));
    if (seen || taken == out.size()) continue;
    out[taken++] = slots[i];
    last_ = seq;
    started_ = true;
  }
  return taken;
}

bool decode_imu_range(ConstByteView feature, ImuRange* out) {
  if (feature.size() < 3 || feature[0] != kReportImuRange) [[unlikely]] return false;
  const uint8_t gyro = feature[1], accel = feature[2];
  if (gyro == 0 || accel == 0 || gyro > 4 || accel > 4) [[unlikely]] return false;   // (0: not ready yet; above 4: no such range)
  out->gyro_rad_s = kPi / 180.0f * static_cast<float>(250u << gyro);
  out->accel_m_s2 = kGravity * static_cast<float>(2u << accel);
  return true;
}

vr::ImuReading to_reading(const ImuSample& s, const ImuRange& range, const ImuCalibration& c) {
  const float accel = range.accel_m_s2 / 32768.0f, gyro = range.gyro_rad_s / 32768.0f;
  vr::ImuReading r;
  r.accel.x = accel * c.accel_scale[0] * s.accel[0] - c.accel_bias[0];
  r.accel.y = accel * c.accel_scale[1] * s.accel[1] - c.accel_bias[1];
  r.accel.z = accel * c.accel_scale[2] * s.accel[2] - c.accel_bias[2];
  r.gyro.x = gyro * c.gyro_scale[0] * s.gyro[0] - c.gyro_bias[0];
  r.gyro.y = gyro * c.gyro_scale[1] * s.gyro[1] - c.gyro_bias[1];
  r.gyro.z = gyro * c.gyro_scale[2] * s.gyro[2] - c.gyro_bias[2];
  r.ticks = s.ticks;
  return r;
}

// --- Versions and configuration ----------------------------------------------------------------------------------------------------
namespace {
void copy_text(ConstByteView from, ArrayView<char> to) {
  uint64_t n = 0;
  for (; n + 1 < to.size() && n < from.size() && from[n] != 0; ++n) {
    const uint8_t ch = from[n];
    to[n] = ch >= 0x20 && ch < 0x7F ? static_cast<char>(ch) : '?';
  }
  if (!to.empty()) to[n] = 0;
}
}  // namespace

bool decode_firmware_version(ConstByteView f, FirmwareVersion* out) {
  if (f.size() < 51 || f[0] != kReportFirmware) [[unlikely]] return false;
  FirmwareVersion v;
  ByteReader in(f.dropped(1));
  v.firmware = in.le32();
  copy_text(f.subview(9, 16), ArrayView<char>(v.build));
  copy_text(f.subview(25, 16), ArrayView<char>(v.builder));
  v.hardware_micro = f[41];
  v.hardware_minor = f[42];
  v.hardware_major = f[43];
  v.hardware_revision = f[44];
  v.fpga_minor = f[49];
  v.fpga_major = f[50];
  *out = v;
  return true;
}

bool ConfigAssembler::add(ConstByteView f) {
  if (done_ || f.size() < 2 || f[0] != kReportConfigRead) [[unlikely]] return false;
  const uint32_t part = f[1];
  if (part > kMaxPart || f.size() < 2u + part) [[unlikely]] return false;
  if (part == 0) {
    done_ = true;
    return true;
  }
  if (part > kMaxCompressed - length_) [[unlikely]] return false;
  ByteView(data_).subview(length_, part).copy_from(f.subview(2, part));
  length_ += part;
  return true;
}

namespace {
// A strict JSON reader that calls the visitor for every scalar with the path of keys to it (array elements add their index). Only what the
// configuration needs is kept by the visitor; everything is checked.
constexpr uint32_t kMaxDepth = 32;
struct PathEntry {
  StringView key;      // empty inside an array
  uint32_t index = 0;
};
struct JsonPath {
  PathEntry entries[kMaxDepth];
  uint32_t depth = 0;
};

class JsonReader {
 public:
  explicit JsonReader(StringView text) : text_(text) {}
  template <class Visit>
  bool document(Visit&& visit) {
    JsonPath path;
    if (!value(path, visit)) return false;
    skip_space();
    return at_ == text_.size();
  }

  // A string's text without its quotes (escapes still in), `at_` past the closing quote.
  bool string(StringView* out) {
    if (!peek('"')) return false;
    const uint64_t start = ++at_;
    while (at_ < text_.size()) {
      const char c = text_[at_];
      if (c == '"') {
        *out = text_.substr(start, at_ - start);
        ++at_;
        return true;
      }
      if (static_cast<uint8_t>(c) < 0x20) return false;
      if (c == '\\') {
        if (++at_ >= text_.size()) return false;
        const char e = text_[at_];
        if (e == 'u') {
          for (int i = 0; i < 4; ++i) {
            if (++at_ >= text_.size()) return false;
            const char h = text_[at_];
            if (!(uint32_t(h - '0') < 10 || uint32_t((h | 0x20) - 'a') < 6)) return false;
          }
        } else if (!(e == '"' || e == '\\' || e == '/' || e == 'b' || e == 'f' || e == 'n' || e == 'r' || e == 't')) {
          return false;
        }
      }
      ++at_;
    }
    return false;
  }

 private:
  void skip_space() {
    while (at_ < text_.size()) {
      const char c = text_[at_];
      if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
      ++at_;
    }
  }
  bool peek(char c) {
    skip_space();
    return at_ < text_.size() && text_[at_] == c;
  }
  bool literal(const char* word) {
    for (const char* w = word; *w; ++w, ++at_)
      if (at_ >= text_.size() || text_[at_] != *w) return false;
    return true;
  }
  bool number(double* out) {
    double value = 0;
    bool negative = false;
    if (at_ < text_.size() && text_[at_] == '-') {
      negative = true;
      ++at_;
    }
    uint32_t digits = 0;
    while (at_ < text_.size() && uint32_t(text_[at_] - '0') < 10) {
      value = value * 10 + (text_[at_] - '0');
      ++at_;
      ++digits;
    }
    if (digits == 0) return false;
    if (at_ < text_.size() && text_[at_] == '.') {
      ++at_;
      double scale = 0.1;
      uint32_t fraction = 0;
      while (at_ < text_.size() && uint32_t(text_[at_] - '0') < 10) {
        value += (text_[at_] - '0') * scale;
        scale *= 0.1;
        ++at_;
        ++fraction;
      }
      if (fraction == 0) return false;
    }
    if (at_ < text_.size() && (text_[at_] == 'e' || text_[at_] == 'E')) {
      ++at_;
      bool down = false;
      if (at_ < text_.size() && (text_[at_] == '+' || text_[at_] == '-')) down = text_[at_++] == '-';
      uint32_t exponent = 0, exponent_digits = 0;
      while (at_ < text_.size() && uint32_t(text_[at_] - '0') < 10) {
        if (exponent < 400) exponent = exponent * 10 + uint32_t(text_[at_] - '0');
        ++at_;
        ++exponent_digits;
      }
      if (exponent_digits == 0) return false;
      for (uint32_t i = 0; i < exponent && value != 0; ++i) value = down ? value / 10 : value * 10;
    }
    *out = negative ? -value : value;
    return true;
  }

  template <class Visit>
  bool value(JsonPath& path, Visit& visit) {
    skip_space();
    if (at_ >= text_.size()) return false;
    const char c = text_[at_];
    if (c == '{' || c == '[') {
      if (path.depth == kMaxDepth) return false;
      const bool object = c == '{';
      ++at_;
      PathEntry& entry = path.entries[path.depth++];
      entry = PathEntry{};
      if (peek(object ? '}' : ']')) {
        ++at_;
        --path.depth;
        return true;
      }
      for (;;) {
        if (object) {
          if (!string(&entry.key) || !peek(':')) return false;
          ++at_;
        }
        if (!value(path, visit)) return false;
        if (peek(',')) {
          ++at_;
          ++entry.index;
          continue;
        }
        if (!peek(object ? '}' : ']')) return false;
        ++at_;
        --path.depth;
        return true;
      }
    }
    if (c == '"') {
      StringView s;
      if (!string(&s)) return false;
      visit(path, &s, nullptr);
      return true;
    }
    if (c == 't') return literal("true");
    if (c == 'f') return literal("false");
    if (c == 'n') return literal("null");
    double d = 0;
    if (!number(&d)) return false;
    visit(path, nullptr, &d);
    return true;
  }

  StringView text_;
  uint64_t at_ = 0;
};

bool key_is(const PathEntry& e, const char* key) { return e.key.equals(StringView(key)); }

// A string's text into `out` with its simple escapes undone (\uXXXX becomes '?'); cut to fit.
void unescape(StringView s, ArrayView<char> out) {
  uint64_t n = 0;
  for (uint64_t i = 0; i < s.size() && n + 1 < out.size(); ++i) {
    char c = s[i];
    if (c == '\\' && i + 1 < s.size()) {
      const char e = s[++i];
      c = e == 'n' ? '\n' : e == 't' ? '\t' : e == 'r' ? '\r' : e == 'b' ? '\b' : e == 'f' ? '\f' : e;
      if (e == 'u') {
        c = '?';
        i += 4;
      }
    }
    out[n++] = static_cast<uint8_t>(c) >= 0x20 && static_cast<uint8_t>(c) < 0x7F ? c : '?';
  }
  if (!out.empty()) out[n] = 0;
}

constexpr struct { const char* number; Model model; } kModels[] = {
    {"Utah MP", Model::Index}, {"Index", Model::Index},
    {"Vive MV", Model::Vive}, {"Vive MV.", Model::Vive}, {"Vive. MV", Model::Vive},
    {"Vive_Pro MV", Model::VivePro}, {"VIVE_Pro MV", Model::VivePro},
    {"Vive_Pro 2 MV", Model::VivePro2}, {"VIVE_Pro 2 MV", Model::VivePro2}, {"VIVE_Pro 2 PV", Model::VivePro2}, {"Vive_Pro 2 PV", Model::VivePro2},
    {"Vive. Controller MV", Model::ViveWand}, {"VIVE Controller Pro MV", Model::ViveWand}, {"Vive Controller MV", Model::ViveWand},
    {"Knuckles Right", Model::IndexRight}, {"Knuckles EV3.0 Right", Model::IndexRight},
    {"Knuckles Left", Model::IndexLeft}, {"Knuckles EV3.0 Left", Model::IndexLeft},
    {"Vive Tracker PVT", Model::ViveTracker1}, {"Vive. Tracker MV", Model::ViveTracker1}, {"Vive Tracker MV", Model::ViveTracker1},
    {"VIVE Tracker Pro MV", Model::ViveTracker2}, {"VIVE Tracker 3.0 MV", Model::ViveTracker3}, {"Tundra Tracker", Model::TundraTracker},
};
}  // namespace

Model model_of(StringView number) {
  for (const auto& m : kModels)
    if (number.equals(StringView(m.number))) return m.model;
  return Model::Unknown;
}

vr::DeviceKind kind_of(Model model) {
  switch (model) {
    case Model::Vive: case Model::VivePro: case Model::VivePro2: case Model::Index: return vr::DeviceKind::HeadMounted;
    case Model::ViveWand: case Model::IndexLeft: case Model::IndexRight: return vr::DeviceKind::Controller;
    case Model::ViveTracker1: case Model::ViveTracker2: case Model::ViveTracker3: case Model::TundraTracker: return vr::DeviceKind::Tracker;
    case Model::Unknown: break;
  }
  return vr::DeviceKind::Unknown;
}

vr::Hand hand_of(Model model) {
  return model == Model::IndexLeft ? vr::Hand::Left : model == Model::IndexRight ? vr::Hand::Right : vr::Hand::None;
}

const char* model_name(Model model) {
  switch (model) {
    case Model::Vive: return "HTC Vive";
    case Model::VivePro: return "HTC Vive Pro";
    case Model::VivePro2: return "HTC Vive Pro 2";
    case Model::Index: return "Valve Index";
    case Model::ViveWand: return "Vive Controller";
    case Model::IndexLeft: return "Valve Index Controller (left)";
    case Model::IndexRight: return "Valve Index Controller (right)";
    case Model::ViveTracker1: return "Vive Tracker";
    case Model::ViveTracker2: return "Vive Tracker (2018)";
    case Model::ViveTracker3: return "Vive Tracker 3.0";
    case Model::TundraTracker: return "Tundra Tracker";
    case Model::Unknown: break;
  }
  return "Lighthouse device";
}

bool parse_config(StringView json, DeviceConfig* out) {
  DeviceConfig c;
  uint32_t calibration_values = 0;
  JsonReader reader(json);
  const bool ok = reader.document([&](const JsonPath& path, const StringView* text, const double* number) {
    if (text && path.depth == 1) {
      if (key_is(path.entries[0], "model_number")) unescape(*text, ArrayView<char>(c.model_number));
      else if (key_is(path.entries[0], "device_serial_number")) unescape(*text, ArrayView<char>(c.serial));
      return;
    }
    if (!number) return;
    // The calibration: in "imu" (newer devices) or at the top (the first Vive): name: [x, y, z].
    const uint32_t base = path.depth == 3 && key_is(path.entries[0], "imu") ? 1 : path.depth == 2 ? 0 : 2;
    if (base > 1 || path.entries[base + 1].index > 2) return;
    const PathEntry& field = path.entries[base];
    const uint32_t i = path.entries[base + 1].index;
    float* target = key_is(field, "acc_bias") ? c.imu.accel_bias : key_is(field, "acc_scale") ? c.imu.accel_scale
                    : key_is(field, "gyro_bias") ? c.imu.gyro_bias : key_is(field, "gyro_scale") ? c.imu.gyro_scale : nullptr;
    if (!target || !path.entries[base + 1].key.empty()) return;
    target[i] = static_cast<float>(*number);
    ++calibration_values;
  });
  if (!ok) [[unlikely]] return false;
  c.model = model_of(StringView(c.model_number));
  c.has_imu_calibration = calibration_values == 12;
  if (!c.has_imu_calibration) c.imu = ImuCalibration{};   // (a partial set is not a calibration)
  *out = c;
  return true;
}

// --- Headset ----------------------------------------------------------------------------------------------------------------------------
namespace {
uint32_t five(ByteView out, uint8_t id, uint8_t value) {
  if (out.size() < 5) [[unlikely]] return 0;
  out.first(5).fill(0);
  out[0] = id;
  out[1] = value;
  return 5;
}
}  // namespace

uint32_t encode_sensors_on(ByteView out) { return five(out, kReportMode, 0x00); }
uint32_t encode_receiver_reset(ByteView out) { return five(out, kReportReceiver, 0x02); }

uint32_t encode_mainboard_power(bool on, ByteView out) {
  if (out.size() < kFeatureSize) [[unlikely]] return 0;
  ByteView r = out.first(kFeatureSize);
  r.fill(0);
  r[0] = kReportMode;
  r[1] = 0x78;      // type 0x2978
  r[2] = 0x29;
  r[3] = 0x38;      // 56 bytes follow
  r[4] = on ? 1 : 0;
  r[10] = 0x02;
  r[12] = on ? 1 : 0;
  r[45] = on ? 0x7A : 0x7C;
  return kFeatureSize;
}

bool decode_mainboard_status(ConstByteView r, MainboardStatus* out) {
  if (r.size() != kFeatureSize || r[0] != kReportMainboardStatus) [[unlikely]] return false;
  MainboardStatus s;
  s.lens_separation_10um = static_cast<uint16_t>(r[4] | (r[5] << 8));
  s.button = r[8] != 0;
  s.audio_buttons = r[9];
  s.proximity = static_cast<uint16_t>(r[14] | (r[15] << 8));
  s.ipd_10um = static_cast<uint16_t>(r[16] | (r[17] << 8));
  *out = s;
  return true;
}

bool decode_pulses(ConstByteView report, ArrayView<Pulse> out, uint32_t* count) {
  *count = 0;
  if (report.empty()) [[unlikely]] return false;
  const bool v1 = report[0] == kReportPulsesV1 && report.size() == 64;
  const bool v2 = report[0] == kReportPulsesV2 && report.size() == 59;
  if (!v1 && !v2) [[unlikely]] return false;
  const uint32_t size = v1 ? 7 : 13, slots = v1 ? 9 : 4;
  for (uint32_t i = 0; i < slots; ++i) {
    ByteReader in(report.subview(1 + i * size, size));
    const uint8_t id = in.u8();
    if (id == kPulseEmpty) continue;
    Pulse p;
    if (v1) {
      if (id >= kMaxSensors && id != kPulseVsync && id != kPulseCameraFrame && id != kPulseCamera) [[unlikely]] return false;
      p.sensor = id;
      p.duration = in.le16();
      p.ticks = in.le32();
    } else {
      p.sensor = id & 0x7F;
      p.flag = (id & 0x80) != 0;
      if (p.sensor >= kMaxSensors) [[unlikely]] return false;
      p.ticks = in.le32();
      p.data = in.le32();
      p.mask = in.le32();
    }
    if (*count < out.size()) out[(*count)++] = p;
  }
  return true;
}

// --- Watchman ---------------------------------------------------------------------------------------------------------------------------
namespace {
constexpr uint8_t kFlagsBattery = 0xE1, kFlagsTouchForce = 0xF0, kFlagsImu = 0xE8, kTouchForceType = 0xA1;
constexpr uint32_t kTouchForceSize = 8, kWatchmanImuSize = 13, kPositionSize = 4;
}  // namespace

bool WatchmanDecoder::decode(ConstByteView report, vr::ControllerState* state, WatchmanUpdate* update) {
  *update = WatchmanUpdate{};
  if (report.empty()) [[unlikely]] return false;
  switch (report[0]) {
    case kReportWatchmanOff:
      update->disconnected = true;
      return true;
    case kReportWatchman1:
      if (report.size() < 1 + kWatchmanMessageSize) [[unlikely]] return false;
      return message(report.subview(1, kWatchmanMessageSize), state, update);
    case kReportWatchman2:
      if (report.size() < 1 + 2 * kWatchmanMessageSize) [[unlikely]] return false;
      return message(report.subview(1, kWatchmanMessageSize), state, update) &&
             message(report.subview(1 + kWatchmanMessageSize, kWatchmanMessageSize), state, update);
    default:
      return false;
  }
}

bool WatchmanDecoder::message(ConstByteView m, vr::ControllerState* state, WatchmanUpdate* update) {
  const uint32_t length = m[1];                  // (timestamp_lo and the payload)
  if (length == 0) return true;                  // (nothing in it)
  if (length - 1 > kWatchmanMessageSize - 3) [[unlikely]] return false;
  const uint32_t base_ticks = (uint32_t{m[0]} << 24) | (uint32_t{m[2]} << 16);
  const ConstByteView payload = m.subview(3, length - 1);
  if (payload.empty()) return true;
  return generation_ == Generation::One ? decode_v1(payload, base_ticks, state, update) : decode_v2(payload, base_ticks, state, update);
}

void WatchmanDecoder::buttons(uint8_t bits, vr::ControllerState* s) {
  // bit 0 trigger, 1 trackpad touch, 3 system on both; the wand: 2 trackpad click, 4 grip, 5 menu; the Index: 2 stick click, 4 A, 5 B.
  const bool index = model_ == Model::IndexLeft || model_ == Model::IndexRight || (model_ == Model::Unknown && generation_ == Generation::Two);
  uint32_t b = 0;
  b |= (bits & 0x01) ? vr::kButtonTrigger : 0;
  b |= (bits & 0x08) ? vr::kButtonSystem : 0;
  if (index) {
    b |= (bits & 0x04) ? vr::kButtonStick : 0;
    b |= (bits & 0x10) ? vr::kButtonA : 0;
    b |= (bits & 0x20) ? vr::kButtonB : 0;
  } else {
    b |= (bits & 0x04) ? vr::kButtonTrackpad : 0;
    b |= (bits & 0x10) ? vr::kButtonGrip : 0;
    b |= (bits & 0x20) ? vr::kButtonMenu : 0;
  }
  s->buttons = b;
  s->touches = (s->touches & ~vr::kTouchTrackpad) | ((bits & 0x02) ? vr::kTouchTrackpad : 0);
}

void WatchmanDecoder::position(int16_t x, int16_t y, vr::ControllerState* s) {
  // The Index's stick and trackpad share the sample: the trackpad's while (or just after) it is touched, else the stick's.
  const bool index = model_ == Model::IndexLeft || model_ == Model::IndexRight || (model_ == Model::Unknown && generation_ == Generation::Two);
  const bool touched = (s->touches & vr::kTouchTrackpad) != 0;
  if (!index || touched || trackpad_was_touched_) {
    s->trackpad_x = x;
    s->trackpad_y = y;
  } else {
    s->stick_x = x;
    s->stick_y = y;
  }
  trackpad_was_touched_ = touched;
}

void WatchmanDecoder::touch_force(ConstByteView f, vr::ControllerState* s) {
  const uint8_t touch = f[1];
  s->touches = (s->touches & vr::kTouchTrackpad) | ((touch & 0x08) ? vr::kTouchSystem : 0) | ((touch & 0x10) ? vr::kTouchA : 0) |
               ((touch & 0x20) ? vr::kTouchB : 0) | ((touch & 0x40) ? vr::kTouchStick : 0);
  s->curl_middle = f[2];
  s->curl_ring = f[3];
  s->curl_pinky = f[4];
  s->curl_index = f[5];
  s->squeeze = f[6];
  s->trackpad_force = f[7];
}

void WatchmanDecoder::imu(ConstByteView sample, uint32_t base_ticks, WatchmanUpdate* update) {
  if (update->imu_count >= 2) [[unlikely]] return;
  ImuSample& s = update->imu[update->imu_count++];
  ByteReader in(sample);
  s.ticks = base_ticks | (uint32_t{in.u8()} << 8);
  for (int16_t& a : s.accel) a = static_cast<int16_t>(in.le16());
  for (int16_t& g : s.gyro) g = static_cast<int16_t>(in.le16());
  s.sequence = 0;
}

bool WatchmanDecoder::decode_v1(ConstByteView p, uint32_t base_ticks, vr::ControllerState* s, WatchmanUpdate* update) {
  const uint8_t f = p[0];
  if ((f & 0xE0) != 0xE0) return true;   // (only Lighthouse data: the tracking solver's, not decoded here)
  const bool button_group = (f & 0x10) != 0;
  const bool has_battery = !button_group && (f & 0x01);
  const bool has_trigger = button_group && (f & 0x04);
  const bool has_trackpad = button_group && (f & 0x02);
  const bool has_buttons = button_group && (f & 0x01);
  const bool has_imu = (f & 0x08) != 0;
  const uint32_t need = 1 + has_battery + has_buttons + has_trigger + (has_trackpad ? kPositionSize : 0) + (has_imu ? kWatchmanImuSize : 0);
  if (p.size() < need) [[unlikely]] return false;
  ByteReader in(p.dropped(1));
  if (has_battery) {
    const uint8_t b = in.u8();
    s->battery_percent = b & 0x7F;
    s->charging = (b & 0x80) != 0;
    s->battery_known = true;
    update->battery = true;
  }
  if (has_buttons) buttons(in.u8(), s);
  if (has_trigger) s->trigger = in.u8();
  if (has_trackpad) {
    const int16_t x = static_cast<int16_t>(in.le16());
    const int16_t y = static_cast<int16_t>(in.le16());
    position(x, y, s);
  }
  if (has_imu) imu(in.take(kWatchmanImuSize), base_ticks, update);
  update->input = update->input || has_buttons || has_trigger || has_trackpad;
  return in.ok();
}

bool WatchmanDecoder::decode_v2(ConstByteView p, uint32_t base_ticks, vr::ControllerState* s, WatchmanUpdate* update) {
  ByteReader in(p);
  auto next_is = [&](uint8_t v) { return in.remaining() > 0 && p[in.position()] == v; };
  if (next_is(kFlagsBattery)) {
    (void)in.u8();
    const uint8_t b = in.u8();
    s->battery_percent = b & 0x7F;
    s->charging = (b & 0x80) != 0;
    s->battery_known = true;
    update->battery = true;
  }
  if (next_is(kFlagsTouchForce)) {
    (void)in.u8();
    if (in.remaining() < kTouchForceSize) [[unlikely]] return false;
    touch_force(in.take(kTouchForceSize), s);   // (the struct starts at the byte after the flag, as Monado reads it)
    update->input = true;
  }
  if (next_is(kFlagsImu)) {
    (void)in.u8();
    if (in.remaining() < kWatchmanImuSize) [[unlikely]] return false;
    imu(in.take(kWatchmanImuSize), base_ticks, update);
  }
  if (in.remaining() >= 2 && (p[in.position()] & 0xF0) == 0xF0) {   // (Monado: buf < end - 1)
    const uint8_t f = in.u8();
    const uint32_t need = ((f & 0x01) ? 1 : 0) + ((f & 0x04) ? 1 : 0) + ((f & 0x02) ? kPositionSize : 0);
    if (in.remaining() < need) [[unlikely]] return false;
    if (f & 0x01) buttons(in.u8(), s);
    if (f & 0x04) s->trigger = in.u8();
    if (f & 0x02) {
      const int16_t x = static_cast<int16_t>(in.le16());
      const int16_t y = static_cast<int16_t>(in.le16());
      position(x, y, s);
    }
    if ((f & 0x08) && in.remaining() >= kTouchForceSize && p[in.position()] == kTouchForceType) touch_force(in.take(kTouchForceSize), s);
    if (in.remaining() >= kWatchmanImuSize) imu(in.take(kWatchmanImuSize), base_ticks, update);   // (Monado: what follows is the IMU's)
    update->input = true;
  }
  return in.ok();
}

uint32_t encode_haptic(uint32_t frequency_hz, uint16_t amplitude, uint32_t duration_ms, ByteView out) {
  constexpr uint32_t kSize = 10, kMinDurationMs = 50;
  if (frequency_hz == 0 || frequency_hz > 1000 || amplitude == 0 || out.size() < kSize) [[unlikely]] return 0;
  const uint32_t period_us = 1000000 / frequency_hz;   // high + low
  uint32_t low = static_cast<uint32_t>(uint64_t{amplitude} * period_us / (2 * 65535u));
  low = low == 0 ? 1 : low;
  const uint32_t high = period_us - low;
  const uint32_t ms = duration_ms < kMinDurationMs ? kMinDurationMs : duration_ms;
  uint64_t repeat = uint64_t{ms} * frequency_hz / 1000;
  repeat = repeat > 0xFFFF ? 0xFFFF : repeat;
  ByteView r = out.first(kSize);
  r[0] = kReportCommand;
  r[1] = 0x8F;
  r[2] = 7;
  r[3] = 0;
  r[4] = static_cast<uint8_t>(high);
  r[5] = static_cast<uint8_t>(high >> 8);
  r[6] = static_cast<uint8_t>(low);
  r[7] = static_cast<uint8_t>(low >> 8);
  r[8] = static_cast<uint8_t>(repeat);
  r[9] = static_cast<uint8_t>(repeat >> 8);
  return kSize;
}

// --- Base stations ----------------------------------------------------------------------------------------------------------------------
// (xxxxxxxx-1212-efde-1523-785feabcd124, bytes reversed)
const uint8_t kBaseStationService[16] = {0x24, 0xD1, 0xBC, 0xEA, 0x5F, 0x78, 0x23, 0x15, 0xDE, 0xEF, 0x12, 0x12, 0x23, 0x15, 0x00, 0x00};
const uint8_t kBaseStationPower[16] = {0x24, 0xD1, 0xBC, 0xEA, 0x5F, 0x78, 0x23, 0x15, 0xDE, 0xEF, 0x12, 0x12, 0x25, 0x15, 0x00, 0x00};
const uint8_t kBaseStationChannel[16] = {0x24, 0xD1, 0xBC, 0xEA, 0x5F, 0x78, 0x23, 0x15, 0xDE, 0xEF, 0x12, 0x12, 0x24, 0x15, 0x00, 0x00};
const uint8_t kBaseStationIdentify[16] = {0x24, 0xD1, 0xBC, 0xEA, 0x5F, 0x78, 0x23, 0x15, 0xDE, 0xEF, 0x12, 0x12, 0x21, 0x84, 0x00, 0x00};

uint8_t encode_base_station_power(BaseStationPower state) {
  switch (state) {
    case BaseStationPower::Sleep: return 0x00;
    case BaseStationPower::Standby: return 0x02;
    case BaseStationPower::On: return 0x01;
    case BaseStationPower::Booting:
    case BaseStationPower::Unknown: break;
  }
  return 0xFF;
}

BaseStationPower decode_base_station_power(ConstByteView v) {
  if (v.empty()) [[unlikely]] return BaseStationPower::Unknown;
  switch (v[0]) {
    case 0x00: return BaseStationPower::Sleep;
    case 0x02: return BaseStationPower::Standby;
    case 0x0B: return BaseStationPower::On;
    case 0x01: case 0x08: case 0x09: return BaseStationPower::Booting;
    default: return BaseStationPower::Unknown;
  }
}

bool is_base_station_name(StringView name) { return name.starts_with(StringView("LHB-")); }

}  // namespace lighthouse
}  // namespace hardware
