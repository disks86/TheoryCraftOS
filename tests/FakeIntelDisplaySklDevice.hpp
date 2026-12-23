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


// Host tests only: the machine IntelDisplaySklDisplayDevice runs on (docs/Hardware/Intel/DisplaySkylakeAndLater.md 7.1-7.3, 12, 15.3,
// on the core model of FakeIntelDisplaySklCore.hpp), written from the document:
//   - the host of IntelDisplaySklDeviceHost.hpp: a scan-out buffer (CPU bytes, a GGTT address), stolen memory for FBC (a bump
//     allocator), an interrupt line that can be refused;
//   - combo PLLs (DPLL0/1, TBT PLL) whose power state and lock follow the requests;
//   - DDI_BUF_CTL(port): idle [7] while the buffer is off (or `buffer_stuck`);
//   - TRANSCONF(t): the state [30] follows the enable [31];
//   - PIPE_FRMCNT / PIPEDSL: move on every read (a running pipe), unless `pipe_frozen`;
//   - PP_STATUS: the panel power sequencer finishes at once (on, in the on-idle state, or off);
//   - GMBUS with one monitor per pin (FakeGmbus of FakeIntelDisplaySklDdc.hpp);
//   - AUX A with an eDP panel behind it (FakeAuxSink): its DPCD, the EDID over I2C-over-AUX, and link training that completes at once
//     (clock recovery on pattern 1, equalisation, symbol lock and inter-lane alignment on patterns 2-4), unless `never_trains`;
//   - AUX B with an external DisplayPort 1.4 monitor (HBR3 x4), trained the same way.
// Plus EDIDs with real detailed timings: 1080p60 (and 720p60 in a CTA block with an HDMI vendor block), and DisplayID sections
// (add_displayid, did_timing) for the timings a DTD cannot carry.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeIntelDisplaySklCore.hpp"
#include "FakeIntelDisplaySklDdc.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDeviceHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace drivertest {

using hardware::intel_display_skl::IFbcStolenMemory;
using hardware::intel_display_skl::IGtInterrupts;
using hardware::intel_display_skl::IIntelDisplaySklHost;
using hardware::intel_display_skl::IIntelDisplaySklInterruptRoutine;
using hardware::intel_display_skl::IntelDisplaySklScanout;

class FakeIntelDisplaySklStolen final : public IFbcStolenMemory {
 public:
  uint64_t size = 64ull << 20, next = 1ull << 20;
  uint32_t live = 0;
  bool refuse = false;
  uint64_t stolen_size() const override { return size; }
  bool allocate(uint64_t bytes, uint64_t alignment, uint64_t end, uint64_t* offset) override {
    if (live == 0) next = 1ull << 20;   // everything was released: start over (a bump allocator would run out after many mode sets)
    const uint64_t at = (next + alignment - 1) & ~(alignment - 1);
    if (refuse || at + bytes > end || at + bytes > size) return false;
    *offset = at;
    next = at + bytes;
    ++live;
    return true;
  }
  void release(uint64_t) override { --live; }
};

class FakeIntelDisplaySklHost final : public IIntelDisplaySklHost {
 public:
  std::vector<uint8_t> memory = std::vector<uint8_t>(16u << 20, 0xAB);
  uint64_t ggtt = 0x01000000;
  bool scanout_ok = true, line_ok = true, stolen = true;
  FakeIntelDisplaySklStolen fbc;
  IIntelDisplaySklInterruptRoutine* routine = nullptr;
  uint32_t service_requests = 0, detaches = 0, scanout_calls = 0;

  bool scanout(IntelDisplaySklScanout* out) override {
    ++scanout_calls;
    if (!scanout_ok) return false;
    out->cpu = ByteView(memory.data(), memory.size());
    out->ggtt = ggtt;
    return true;
  }
  IFbcStolenMemory* fbc_stolen_memory() override { return stolen ? &fbc : nullptr; }
  IGtInterrupts* gt_interrupts() override { return nullptr; }
  bool attach_interrupt(IIntelDisplaySklInterruptRoutine& r) override {
    if (!line_ok) return false;
    routine = &r;
    return true;
  }
  void detach_interrupt() override {
    routine = nullptr;
    ++detaches;
  }
  void request_service() override { ++service_requests; }
  // The interrupt line fires: true when the display claimed it.
  bool fire() { return routine != nullptr && routine->display_interrupt(); }
};

// 1080p60 CEA-861 timing (148.5 MHz, +hsync +vsync) and 720p60 (74.25 MHz).
inline const uint8_t kDtd1080p[18] = {0x02, 0x3A, 0x80, 0x18, 0x71, 0x38, 0x2D, 0x40, 0x58, 0x2C, 0x45, 0x00, 0xC4, 0x8E, 0x21, 0x00, 0x00, 0x1E};
inline const uint8_t kDtd720p[18] = {0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20, 0x6E, 0x28, 0x55, 0x00, 0xC4, 0x8E, 0x21, 0x00, 0x00, 0x1E};

inline void edid_checksum(std::vector<uint8_t>& e, size_t block) {
  uint8_t sum = 0;
  for (size_t i = 0; i < 127; ++i) sum = uint8_t(sum + e[block * 128 + i]);
  e[block * 128 + 127] = uint8_t(0 - sum);
}

// An EDID 1.4 with 1080p60 as its preferred timing; `hdmi`: a CTA-861 block with an HDMI vendor block (OUI 00-0C-03) and 720p60.
inline std::vector<uint8_t> monitor_edid(bool hdmi) {
  std::vector<uint8_t> e(hdmi ? 256 : 128, 0);
  const uint8_t header[8] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
  for (size_t i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10, e[9] = 0xAC;          // manufacturer
  e[18] = 1, e[19] = 4;              // EDID 1.4
  e[20] = 0x80;                      // digital input
  e[24] = 0x0A;                      // preferred timing mode
  for (size_t i = 0; i < 18; ++i) e[54 + i] = kDtd1080p[i];
  for (size_t d = 1; d < 4; ++d) e[54 + 18 * d + 3] = 0x10;   // dummy display descriptors
  e[126] = hdmi ? 1 : 0;
  edid_checksum(e, 0);
  if (hdmi) {
    uint8_t* x = &e[128];
    x[0] = 0x02, x[1] = 0x03;
    const uint8_t vsdb[] = {0x65, 0x03, 0x0C, 0x00, 0x10, 0x00};   // vendor block (tag 3, 5 bytes): HDMI, physical address 1.0.0.0
    for (size_t i = 0; i < sizeof(vsdb); ++i) x[4 + i] = vsdb[i];
    x[2] = uint8_t(4 + sizeof(vsdb));   // the first detailed timing
    for (size_t i = 0; i < 18; ++i) x[x[2] + i] = kDtd720p[i];
    edid_checksum(e, 1);
  }
  return e;
}

// A DisplayID detailed timing (type I: clock in 10 kHz, type VII: kHz); every field minus one, polarity in bit 15.
inline std::vector<uint8_t> did_timing(uint32_t clock, uint8_t flags, uint32_t ha, uint32_t hb, uint32_t hf, uint32_t hs, uint32_t va,
                                       uint32_t vb, uint32_t vf, uint32_t vs, bool hpos = true, bool vpos = false) {
  std::vector<uint8_t> d;
  const uint32_t c = clock - 1;
  d.push_back(uint8_t(c)), d.push_back(uint8_t(c >> 8)), d.push_back(uint8_t(c >> 16)), d.push_back(flags);
  auto put = [&](uint32_t v) { d.push_back(uint8_t(v)), d.push_back(uint8_t(v >> 8)); };
  put(ha - 1), put(hb - 1), put((hf - 1) | (hpos ? 0x8000u : 0u)), put(hs - 1);
  put(va - 1), put(vb - 1), put((vf - 1) | (vpos ? 0x8000u : 0u)), put(vs - 1);
  return d;
}

// One data block of a DisplayID section: tag, revision, payload.
struct DidBlock {
  uint8_t tag, revision;
  std::vector<uint8_t> payload;
};
// Appends an EDID extension block (tag 0x70) holding one DisplayID section of structure `version` with these data blocks, with the
// section checksum; the base block's extension count and both EDID checksums are updated.
inline void add_displayid(std::vector<uint8_t>& e, uint8_t version, const std::vector<DidBlock>& blocks) {
  const size_t at = e.size();
  e.resize(at + 128, 0);
  uint8_t* x = &e[at];
  x[0] = 0x70, x[1] = version, x[3] = 0, x[4] = 0;
  size_t n = 5;
  for (const DidBlock& b : blocks) {
    x[n] = b.tag, x[n + 1] = b.revision, x[n + 2] = uint8_t(b.payload.size());
    for (size_t i = 0; i < b.payload.size(); ++i) x[n + 3 + i] = b.payload[i];
    n += 3 + b.payload.size();
  }
  x[2] = uint8_t(n - 5);
  uint8_t sum = 0;
  for (size_t i = 1; i < n; ++i) sum = uint8_t(sum + x[i]);
  x[n] = uint8_t(0 - sum);
  e[126] = uint8_t(e[126] + 1);
  edid_checksum(e, 0);
  edid_checksum(e, at / 128);
}

// The register side of an Ice Lake/Tiger Lake class display around the core model.
struct FakeIntelDisplaySklDevice {
  static constexpr uint32_t kEnable = 1u << 31, kLock = 1u << 30, kPowerEnable = 1u << 27, kPowerState = 1u << 26, kIdle = 1u << 7;
  FakeIntelDisplaySklCore core;
  RegisterModel& r = core.r;
  ddcfake::FakeGmbus gmbus{r};
  ddcfake::FakeAuxSink aux_a{r, 0x64010};
  ddcfake::FakeAuxSink aux_b{r, 0x64110};
  bool buffer_stuck = false, pipe_frozen = false, never_trains = false;
  uint32_t frame[4] = {};

  FakeIntelDisplaySklDevice() {
    // Combo DPLL0/1 and the TBT PLL (12.4: power enable -> power state, enable -> lock).
    for (const uint32_t e : {0x46010u, 0x46014u, 0x46020u, 0x46018u}) pll_follows(e);
    for (uint8_t port = 0; port < 9; ++port) {
      const uint32_t offset = hardware::intel_display_skl::reg::DdiBufCtl(port);
      r.define(offset).reset_value(kIdle).on_write([this, offset](uint64_t v) {
        const bool idle = !(v & kEnable) || buffer_stuck;
        r.poke(offset, (v & ~uint64_t(kIdle)) | (idle ? kIdle : 0u));
      });
    }
    for (uint8_t t = 0; t < 4; ++t) transconf_follows(hardware::intel_display_skl::reg::Transconf(t));
    transconf_follows(0x7F008);   // transcoder EDP
    for (uint8_t pipe = 0; pipe < 4; ++pipe) {
      const uint32_t base = 0x70000 + 0x1000 * pipe;
      r.define(base + 0x40).on_read([this, pipe](uint64_t v) -> uint64_t { return pipe_frozen ? v : (++frame[pipe]); });          // PIPE_FRMCNT
      r.define(base + 0x00).on_read([this, pipe](uint64_t v) -> uint64_t { return pipe_frozen ? v : (++frame[pipe] * 37u) % 1125u; }); // PIPEDSL
    }
    // PP_STATUS of both sequencers: on/off as PP_CONTROL asks, no cycle in progress.
    for (const uint32_t base : {0xC7200u, 0xC7300u}) {
      r.define(base + 4).on_write([this, base](uint64_t v) { r.poke(base, (v & 1u) ? (1u << 31) | 0x8u : 0u); });   // on: power-on idle state
    }
  }
  // An eDP 1.4 panel on AUX A: HBR2 x4, enhanced framing, the EDID.
  void edp_panel(std::vector<uint8_t> edid) {
    aux_a.dpcd[0x000] = 0x14, aux_a.dpcd[0x001] = 0x14, aux_a.dpcd[0x002] = 0x84, aux_a.dpcd[0x003] = 0x01;
    aux_a.dpcd[0x00D] = 0x01;   // eDP configuration: alternate scrambler reset
    aux_a.dpcd[0x700] = 0x03;   // eDP 1.4 DPCD revision
    aux_a.i2c.add_edid(std::move(edid));
    aux_a.on_transfer = [this] {
      const uint8_t pattern = aux_a.dpcd[0x102] & 0x0F;
      const uint8_t lane = never_trains || pattern == 0 ? 0 : pattern == 1 ? 0x1 : 0x7;
      aux_a.dpcd[0x202] = aux_a.dpcd[0x203] = uint8_t(lane | lane << 4);
      aux_a.dpcd[0x204] = !never_trains && pattern > 1 ? 0x01 : 0x00;
    };
  }
  // An external DisplayPort 1.4 monitor on AUX B: HBR3 x4 with enhanced framing, TPS3 and TPS4, the EDID over I2C-over-AUX.
  void dp_monitor(std::vector<uint8_t> edid) {
    auto& d = aux_b.dpcd;
    d[0x000] = 0x14, d[0x001] = 0x1E, d[0x002] = 0x84 | 0x40, d[0x003] = 0x81;
    aux_b.i2c.add_edid(std::move(edid));
    aux_b.on_transfer = [this] {
      auto& c = aux_b.dpcd;
      const uint8_t pattern = c[0x102] & 0x0F;
      const uint8_t lane = never_trains || pattern == 0 ? 0 : pattern == 1 ? 0x1 : 0x7;
      c[0x202] = c[0x203] = uint8_t(lane | lane << 4);
      c[0x204] = !never_trains && pattern > 1 ? 0x01 : 0x00;
    };
  }
  void pll_follows(uint32_t offset) {
    r.define(offset).on_write([this, offset](uint64_t v) {
      uint64_t s = v & ~uint64_t(kPowerState | kLock);
      if (v & kPowerEnable) s |= kPowerState;
      if (v & kEnable) s |= kLock;
      r.poke(offset, s);
    });
  }
  void transconf_follows(uint32_t offset) {
    r.define(offset).on_write([this, offset](uint64_t v) { r.poke(offset, (v & kEnable) ? (v | kLock) : (v & ~uint64_t(kLock))); });
  }
  // A monitor on GMBUS pin `pin`.
  void plug(uint8_t pin, std::vector<uint8_t> edid) { gmbus.pins[pin].add_edid(std::move(edid)); }
  void unplug(uint8_t pin) { gmbus.pins.erase(pin); }
};

}  // namespace drivertest
