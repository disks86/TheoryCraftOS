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

// Host tests only: monitors and connectors for the platform display (D15). make_edid() builds an EDID from the VESA E-EDID 1.4 and CTA-861 layouts
// (written from those specifications, not from the unit's parser): block 0 with detailed timings, a monitor name and the colour depth, and a CTA block
// (revision 3) with an audio data block (one LPCM SAD), a speaker allocation block, the HDMI vendor block, the HDMI Forum block and more detailed timings.
// FakeNvTegraOutput is an INvTegraDisplayOutput whose sink, EDID and enable result a test sets, and which logs every call.
#pragma once
#include <stdint.h>
#include <set>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayOutput.hpp"

namespace drivertest {

struct EdidTiming {
  uint32_t clock_khz, hact, hfp, hsw, hbp, vact, vfp, vsw, vbp;
  bool hpos = true, vpos = true, interlaced = false;
};

inline EdidTiming timing_1080p() { return {148500, 1920, 88, 44, 148, 1080, 4, 5, 36}; }
inline EdidTiming timing_720p() { return {74250, 1280, 110, 40, 220, 720, 5, 5, 20}; }
inline EdidTiming timing_576p() { return {27000, 720, 12, 64, 68, 576, 5, 5, 39, false, false}; }
inline EdidTiming timing_4k60() { return {594000, 3840, 176, 88, 296, 2160, 8, 10, 72}; }

inline void put_dtd(uint8_t* d, const EdidTiming& t) {
  const uint32_t pclk = t.clock_khz / 10, hblank = t.hfp + t.hsw + t.hbp, vblank = t.vfp + t.vsw + t.vbp;
  d[0] = pclk & 0xFF;
  d[1] = pclk >> 8 & 0xFF;
  d[2] = t.hact & 0xFF;
  d[3] = hblank & 0xFF;
  d[4] = static_cast<uint8_t>((t.hact >> 8 & 0xF) << 4 | (hblank >> 8 & 0xF));
  d[5] = t.vact & 0xFF;
  d[6] = vblank & 0xFF;
  d[7] = static_cast<uint8_t>((t.vact >> 8 & 0xF) << 4 | (vblank >> 8 & 0xF));
  d[8] = t.hfp & 0xFF;
  d[9] = t.hsw & 0xFF;
  d[10] = static_cast<uint8_t>((t.vfp & 0xF) << 4 | (t.vsw & 0xF));
  d[11] = static_cast<uint8_t>((t.hfp >> 8 & 3) << 6 | (t.hsw >> 8 & 3) << 4 | (t.vfp >> 4 & 3) << 2 | (t.vsw >> 4 & 3));
  d[17] = static_cast<uint8_t>(0x18 | (t.vpos ? 4 : 0) | (t.hpos ? 2 : 0) | (t.interlaced ? 0x80 : 0));
}

struct EdidSpec {
  std::vector<EdidTiming> base;        // at most 3 (the fourth descriptor is the name)
  std::string name = "TEGRA TEST";
  uint32_t bpc = 8;                    // EDID 1.4 colour depth: 6 or 8
  bool cta = false;
  bool hdmi = false, hf = false, scdc = false, audio = false, basic_audio = false;
  uint8_t max_tmds_5mhz = 0;
  std::vector<EdidTiming> cta_timings;
};

inline void checksum(uint8_t* block) {
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + block[i]);
  block[127] = static_cast<uint8_t>(0x100 - sum);
}

inline std::vector<uint8_t> make_edid(const EdidSpec& spec) {
  std::vector<uint8_t> e(spec.cta ? 256 : 128, 0);
  const uint8_t header[8] = {0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10;   // "DEL"
  e[9] = 0xAC;
  e[10] = 0x34;
  e[11] = 0x12;
  e[18] = 1;
  e[19] = 4;
  e[20] = static_cast<uint8_t>(0x80 | (spec.bpc == 6 ? 1 : 2) << 4);
  uint32_t slot = 0;
  for (const EdidTiming& t : spec.base) put_dtd(&e[54 + 18 * slot++], t);
  // The name descriptor, then dummy descriptors.
  uint8_t* n = &e[54 + 18 * slot++];
  n[3] = 0xFC;
  uint32_t i = 0;
  for (; i < spec.name.size() && i < 13; ++i) n[5 + i] = static_cast<uint8_t>(spec.name[i]);
  if (i < 13) n[5 + i++] = 0x0A;
  for (; i < 13; ++i) n[5 + i] = 0x20;
  for (; slot < 4; ++slot) e[54 + 18 * slot + 3] = 0x10;
  e[126] = spec.cta ? 1 : 0;
  checksum(&e[0]);
  if (!spec.cta) return e;
  uint8_t* c = &e[128];
  c[0] = 0x02;
  c[1] = 3;
  c[3] = spec.basic_audio ? 0x40 : 0;
  uint32_t at = 4;
  if (spec.audio) {
    const uint8_t audio[] = {1 << 5 | 3, 0x09, 0x07, 0x07, 4 << 5 | 3, 0x01, 0x00, 0x00};
    for (uint8_t b : audio) c[at++] = b;
  }
  if (spec.hdmi) {
    const uint8_t vsdb[] = {3 << 5 | 5, 0x03, 0x0C, 0x00, 0x10, 0x00};
    for (uint8_t b : vsdb) c[at++] = b;
  }
  if (spec.hf) {
    const uint8_t hf[] = {3 << 5 | 7, 0xD8, 0x5D, 0xC4, 0x01, spec.max_tmds_5mhz, static_cast<uint8_t>(spec.scdc ? 0x80 : 0), 0x00};
    for (uint8_t b : hf) c[at++] = b;
  }
  c[2] = static_cast<uint8_t>(at);
  for (const EdidTiming& t : spec.cta_timings) {
    put_dtd(&c[at], t);
    at += 18;
  }
  checksum(c);
  return e;
}

class FakeNvTegraOutput final : public hardware::nv_tegra::INvTegraDisplayOutput {
 public:
  explicit FakeNvTegraOutput(const char* name = "DP-1", hardware::ConnectorType kind = hardware::ConnectorType::DisplayPort) : type(kind), name_(name) {}

  hardware::ConnectorType type;
  hardware::nv_tegra::NvTegraDcOutput dc = hardware::nv_tegra::NvTegraDcOutput::Sor;
  bool connected = true, edid_ok = true, failsafe = true;
  std::vector<uint8_t> edid;
  int enable_result = 0;
  std::set<uint32_t> fail_widths;      // enable fails for modes of these widths
  uint32_t max_clock_khz = 0;          // supports() refuses above it (0: no limit)
  std::vector<std::string> calls;
  hardware::nv_tegra::NvTegraMode last_mode;
  hardware::nv_tegra::NvTegraSinkInfo last_sink;
  uint64_t last_lut = 0;
  bool enabled = false;
  int polls = 0, edid_reads = 0;

  hardware::ConnectorType connector_type() const override { return type; }
  const char* connector_name() const override { return name_; }
  hardware::nv_tegra::NvTegraDcOutput dc_output() const override { return dc; }
  bool offers_failsafe() const override { return failsafe; }
  bool detect() override { return connected; }
  bool read_edid(ByteBuffer* out) override {
    ++edid_reads;
    out->clear();
    return edid_ok && out->append(ConstByteView(edid.data(), edid.size()));
  }
  bool supports(const hardware::nv_tegra::NvTegraMode& mode, const hardware::nv_tegra::NvTegraSinkInfo&) const override {
    return max_clock_khz == 0 || mode.clock_khz <= max_clock_khz;
  }
  hardware::nv_tegra::NvTegraDcClock dc_clock(const hardware::nv_tegra::NvTegraMode& mode) const override {
    return hardware::nv_tegra::sor_dc_clock(uint64_t{mode.clock_khz} * 1000);
  }
  int enable(hardware::nv_tegra::NvTegraDc& dc_head, const hardware::nv_tegra::NvTegraMode& mode, const hardware::nv_tegra::NvTegraSinkInfo& sink,
             uint64_t lut) override {
    calls.push_back("enable " + std::to_string(mode.hdisplay) + "x" + std::to_string(mode.vdisplay) + (dc_head.enabled() ? " head-on" : " head-off"));
    if (enabled) return -16;
    if (enable_result != 0 || fail_widths.count(mode.hdisplay)) return enable_result ? enable_result : -5;
    last_mode = mode;
    last_sink = sink;
    last_lut = lut;
    enabled = true;
    return 0;
  }
  int disable() override {
    calls.push_back("disable");
    enabled = false;
    return 0;
  }
  void poll() override { ++polls; }
  const char* status() const override { return "fake"; }

 private:
  const char* name_;
};

}  // namespace drivertest
