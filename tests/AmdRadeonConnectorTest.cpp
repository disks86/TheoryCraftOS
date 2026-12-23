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

// Connector detection (RadeonKmsCore/AmdRadeonConnector) against docs/Hardware/AMD/RadeonKmsCore.Platform.md section 5: the EDID sink
// facts (header fix-up, checksums, CTA revision, HDMI and HDMI Forum blocks, audio, colour depth of EDID 1.3 and 1.4) with truncation
// and bit-flip cases, the HPD trust rule, every connector type's decision, shared DDC lines, the 1 s re-probe, the RS690 floating bus,
// load detection and its defaults, the analogue conflict with and without priority, the BIOS EDID fallback, polling, audio, the
// maximum bits per colour, and threads detecting at once.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonConnector.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

void fix_checksum(std::vector<uint8_t>& e, uint32_t block) {
  uint8_t sum = 0;
  for (uint32_t i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[block * 128 + i]);
  e[block * 128 + 127] = static_cast<uint8_t>(0x100 - sum);
}

// A base block: version 1.revision, digital or analogue input byte.
std::vector<uint8_t> base_edid(uint8_t revision, uint8_t input, uint8_t extensions = 0) {
  std::vector<uint8_t> e(128);
  const uint8_t header[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};
  memcpy(e.data(), header, 8);
  e[8] = 0x10, e[9] = 0xac;   // manufacturer
  e[18] = 1, e[19] = revision, e[20] = input;
  e[126] = extensions;
  fix_checksum(e, 0);
  return e;
}

// A CTA extension of revision rev with the given data blocks and the byte-3 flags.
void add_cta(std::vector<uint8_t>& e, uint8_t rev, uint8_t flags, const std::vector<std::vector<uint8_t>>& blocks) {
  const uint32_t at = static_cast<uint32_t>(e.size());
  e.resize(at + 128);
  e[at] = 0x02, e[at + 1] = rev, e[at + 3] = flags;
  uint32_t p = at + 4;
  for (const auto& b : blocks) {
    for (uint8_t v : b) e[p++] = v;
  }
  e[at + 2] = static_cast<uint8_t>(p - at);
  fix_checksum(e, at / 128);
}

std::vector<uint8_t> hdmi_vsdb(uint8_t flags, uint8_t max_tmds_5mhz) {
  return {static_cast<uint8_t>(3 << 5 | 7), 0x03, 0x0c, 0x00, 0x10, 0x00, flags, max_tmds_5mhz};
}

std::vector<uint8_t> hdmi_sink(uint8_t dc_flags, uint8_t tmds, bool audio) {
  std::vector<uint8_t> e = base_edid(3, 0x80, 1);
  std::vector<std::vector<uint8_t>> blocks = {hdmi_vsdb(dc_flags, tmds)};
  if (audio) blocks.push_back({static_cast<uint8_t>(1 << 5 | 3), 0x09, 0x07, 0x07});
  add_cta(e, 3, 0, blocks);
  fix_checksum(e, 0);
  return e;
}

void edid_parser() {
  ConnectorSink s;
  // Analogue 1.3: present, nothing else read.
  std::vector<uint8_t> e = base_edid(3, 0x0e);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.present && !s.digital && s.bpc == 0);
  // Digital 1.3 DFP: 8 bits.
  e = base_edid(3, 0x81);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.digital && s.bpc == 8 && !s.hdmi);
  // Digital 1.4: the depth field, undefined clears it.
  for (uint8_t depth = 0; depth < 8; ++depth) {
    e = base_edid(4, static_cast<uint8_t>(0x80 | depth << 4));
    const uint8_t want[8] = {0, 6, 8, 10, 12, 14, 16, 0};
    CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.bpc == want[depth]);
  }
  // HDMI with DC 30 and 36, 300 MHz, audio block.
  e = hdmi_sink(0x30, 60, true);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid);
  CHECK(s.hdmi && s.audio && s.deep_color_30 && s.bpc == 12 && s.max_tmds_khz == 300000);
  // HDMI without DC: 8 bits; basic-audio flag alone counts.
  e = base_edid(3, 0x80, 1);
  add_cta(e, 3, 0x40, {hdmi_vsdb(0, 0)});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.hdmi && s.audio && s.bpc == 8 &&
        !s.deep_color_30 && s.max_tmds_khz == 0);
  // DC 48 wins; EDID 1.4 depth then overrides the HDMI value.
  e = base_edid(4, 0x80 | 3 << 4, 1);
  add_cta(e, 3, 0, {hdmi_vsdb(0x70, 68)});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.bpc == 10 && s.deep_color_30);
  // A short VSDB (payload 5): HDMI, no deep colour, no clock.
  e = base_edid(3, 0x80, 1);
  add_cta(e, 3, 0, {{static_cast<uint8_t>(3 << 5 | 5), 0x03, 0x0c, 0x00, 0x10, 0x00}});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.hdmi && s.bpc == 8 && s.max_tmds_khz == 0);
  // HDMI Forum VSDB and SCDB raise the clock only above 340 MHz.
  e = base_edid(3, 0x80, 1);
  add_cta(e, 3, 0, {hdmi_vsdb(0x10, 68), {static_cast<uint8_t>(3 << 5 | 7), 0xd8, 0x5d, 0xc4, 1, 120, 0, 0}});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.max_tmds_khz == 600000);
  e = base_edid(3, 0x80, 1);
  add_cta(e, 3, 0, {hdmi_vsdb(0x10, 68), {static_cast<uint8_t>(7 << 5 | 7), 0x79, 0, 0, 1, 60, 0, 0}});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.max_tmds_khz == 340000);
  e = base_edid(3, 0x80, 1);
  add_cta(e, 3, 0, {hdmi_vsdb(0x10, 68), {static_cast<uint8_t>(7 << 5 | 7), 0x79, 0, 0, 1, 100, 0, 0}});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.max_tmds_khz == 500000);
  // CTA revision 2: no data blocks read, the basic-audio flag still is.
  e = base_edid(3, 0x80, 1);
  add_cta(e, 2, 0x40, {hdmi_vsdb(0x30, 60)});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && !s.hdmi && s.audio);
  // An analogue or revision-2 EDID: no capabilities from the extension.
  e = base_edid(3, 0x0e, 1);
  add_cta(e, 3, 0x40, {hdmi_vsdb(0x30, 60)});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && !s.hdmi && !s.audio);
  e = base_edid(2, 0x80, 1);
  add_cta(e, 3, 0x40, {hdmi_vsdb(0x30, 60)});
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && !s.hdmi && !s.audio);
  // An extension with a bad checksum is skipped; one the blob does not hold is not read.
  e = hdmi_sink(0x30, 60, true);
  e[128 + 127] ^= 1;
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && !s.hdmi && s.present);
  e = hdmi_sink(0x30, 60, true);
  CHECK(parse_connector_edid(ConstByteView(e.data(), 128), s) == EdidRead::Valid && !s.hdmi);
  // Header fix-up: 6 of 8 right is fine, 5 is not.
  e = base_edid(3, 0x81);
  e[1] = 0, e[2] = 0;
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid);
  e[3] = 0;
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Invalid && !s.present);
  // Version 2, a bad checksum, all zero, short.
  e = base_edid(3, 0x81);
  e[18] = 2;
  fix_checksum(e, 0);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Invalid);
  e = base_edid(3, 0x81);
  e[50] ^= 4;
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Invalid);
  std::vector<uint8_t> zero(256);
  CHECK(parse_connector_edid(ConstByteView(zero.data(), zero.size()), s) == EdidRead::Zero && !s.present);
  CHECK(parse_connector_edid(ConstByteView(zero.data(), 127), s) == EdidRead::Invalid);
  // A data block running past the data area ends the walk (the earlier blocks count).
  e = base_edid(3, 0x80, 1);
  add_cta(e, 3, 0, {{static_cast<uint8_t>(1 << 5 | 3), 0x09, 0x07, 0x07}, hdmi_vsdb(0x30, 60)});
  e[128 + 2] = static_cast<uint8_t>(e[128 + 2] - 2);
  fix_checksum(e, 1);
  CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && s.audio && !s.hdmi);
  // A data-block offset outside the block or below 4.
  for (uint8_t d : {uint8_t{0}, uint8_t{2}, uint8_t{128}, uint8_t{255}}) {
    e = hdmi_sink(0x30, 60, true);
    e[128 + 2] = d;
    fix_checksum(e, 1);
    CHECK(parse_connector_edid(ConstByteView(e.data(), e.size()), s) == EdidRead::Valid && !s.hdmi && !s.audio);
  }
  // Every truncation and every single-bit flip of a full HDMI EDID: no crash, and a flip in the base block is never Valid unless the
  // checksum still holds (it cannot, for one bit).
  const std::vector<uint8_t> good = hdmi_sink(0x30, 60, true);
  for (uint32_t n = 0; n <= good.size(); ++n) (void)parse_connector_edid(ConstByteView(good.data(), n), s);
  for (uint32_t bit = 0; bit < good.size() * 8; ++bit) {
    std::vector<uint8_t> f = good;
    f[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const EdidRead r = parse_connector_edid(ConstByteView(f.data(), f.size()), s);
    if (bit < 128 * 8) CHECK(r == EdidRead::Invalid);
  }
  // Random extension contents with fixed checksums.
  uint32_t seed = 12345;
  for (int round = 0; round < 2000; ++round) {
    std::vector<uint8_t> f = good;
    for (uint32_t i = 129; i < 255; ++i) {
      seed = seed * 1103515245u + 12345u;
      f[i] = static_cast<uint8_t>(seed >> 16);
    }
    fix_checksum(f, 1);
    (void)parse_connector_edid(ConstByteView(f.data(), f.size()), s);
  }
}

// The hardware side, scripted per connector.
struct FakeProbe : IAmdRadeonConnectorProbe {
  std::mutex mutex;
  std::string log;
  bool hpd[8] = {};
  bool ddc[16] = {}, aux_ddc[16] = {};
  std::vector<uint8_t> edid[16];
  EdidBus last_bus[16] = {};
  ConnectorStatus load[16] = {};
  bool dpcd[16] = {};
  DpSinkType sink[16] = {};
  std::vector<uint32_t> reprobes;
  ConnectorStatus reported[16] = {};
  int reports[16] = {};

  void add(const std::string& s) {
    std::lock_guard<std::mutex> guard(mutex);
    log += s;
    log += ';';
  }
  bool hpd_sense(uint8_t pin) override {
    add("hpd" + std::to_string(pin));
    return hpd[pin];
  }
  bool ddc_probe(uint32_t c, bool aux) override {
    add((aux ? "auxprobe" : "ddc") + std::to_string(c));
    return aux ? aux_ddc[c] : ddc[c];
  }
  uint32_t read_edid(uint32_t c, EdidBus bus, ByteView out) override {
    add((bus == EdidBus::Aux ? "auxedid" : "edid") + std::to_string(c));
    last_bus[c] = bus;
    const uint32_t n = edid[c].size() < out.size() ? static_cast<uint32_t>(edid[c].size()) : static_cast<uint32_t>(out.size());
    for (uint32_t i = 0; i < n; ++i) out[i] = edid[c][i];
    return n;
  }
  ConnectorStatus load_detect(uint32_t c, uint8_t encoder) override {
    add("load" + std::to_string(c) + "/" + std::to_string(encoder));
    return load[c];
  }
  bool read_dpcd(uint32_t c) override {
    add("dpcd" + std::to_string(c));
    return dpcd[c];
  }
  DpSinkType dp_sink_type(uint32_t c) override {
    add("sink" + std::to_string(c));
    return sink[c];
  }
  void edp_panel_power(uint32_t c, bool on) override { add((on ? "edpon" : "edpoff") + std::to_string(c)); }
  void bridge_ddc_setup(uint32_t c) override { add("bridge" + std::to_string(c)); }
  void schedule_reprobe(uint32_t ms) override {
    add("reprobe" + std::to_string(ms));
    reprobes.push_back(ms);
  }
  void report_status(uint32_t c, ConnectorStatus s, bool) override {
    std::lock_guard<std::mutex> guard(mutex);
    reported[c] = s;
    ++reports[c];
  }
  std::string take() {
    std::lock_guard<std::mutex> guard(mutex);
    std::string s = log;
    log.clear();
    return s;
  }
};

ConnectorDescription describe(const AmdRadeonChip& chip, ConnectorKind kind, uint8_t hpd, uint8_t ddc, uint8_t encoder) {
  ConnectorDescription d;
  d.kind = kind;
  d.hpd = hpd;
  d.ddc = ddc;
  d.analog_encoder = encoder;
  d.load_detect = connector_default_load_detect(chip, kind);
  d.tmds_encoder = kind != ConnectorKind::Vga && kind != ConnectorKind::DviA && !connector_is_tv(kind);
  return d;
}

constexpr uint8_t kN = ConnectorDescription::kNoHpd;

void defaults() {
  const AmdRadeonChip r300(Family::R300, flag::kAgp, 0), rs480(Family::RS480, flag::kIgp, 0), rv620(Family::RV620, flag::kPcie, 0);
  CHECK(connector_default_load_detect(r300, ConnectorKind::Vga) && connector_default_load_detect(r300, ConnectorKind::DviA) &&
        connector_default_load_detect(r300, ConnectorKind::DviI) && connector_default_load_detect(r300, ConnectorKind::Svideo));
  CHECK(!connector_default_load_detect(r300, ConnectorKind::DviD) && !connector_default_load_detect(r300, ConnectorKind::HdmiA) &&
        !connector_default_load_detect(r300, ConnectorKind::DisplayPort) && !connector_default_load_detect(r300, ConnectorKind::Lvds));
  CHECK(!connector_default_load_detect(rs480, ConnectorKind::Composite) && connector_default_load_detect(rs480, ConnectorKind::Vga));
  CHECK(!connector_default_load_detect(AmdRadeonChip(Family::RS400, flag::kIgp, 0), ConnectorKind::NinePinDin));
  CHECK(connector_default_load_detect(rv620, ConnectorKind::Component));
  CHECK(strcmp(connector_kind_name(ConnectorKind::HdmiA), "HDMI-A") == 0 && strcmp(connector_status_name(ConnectorStatus::Unknown), "unknown") == 0);

  FakeProbe p;
  AmdRadeonConnectors set(rv620, ConnectorPlatform{}, p);
  uint32_t i = 99;
  CHECK(set.add(describe(rv620, ConnectorKind::Vga, kN, 0, 0), &i) == ConnectorError::Ok && i == 0);
  CHECK(set.add(describe(rv620, ConnectorKind::HdmiA, 1, 1, kN), &i) == ConnectorError::Ok && i == 1);
  CHECK(set.add(describe(rv620, ConnectorKind::Svideo, kN, kN, 1), &i) == ConnectorError::Ok && i == 2);
  CHECK(set.poll_mode(0) == PollMode::ConnectDisconnect && set.poll_mode(1) == PollMode::Hpd && set.poll_mode(2) == PollMode::None);
  CHECK(set.poll_mode(3) == PollMode::None && set.status(9) == ConnectorStatus::Disconnected && set.detect(9, true) == ConnectorStatus::Disconnected);
  ConnectorDescription bad = describe(rv620, ConnectorKind::Svideo, kN, 3, 1);
  CHECK(set.add(bad, &i) == ConnectorError::BadDescription);
  bad = describe(rv620, ConnectorKind::HdmiA, 1, 1, kN);
  bad.bridge = DpBridge::Travis;
  CHECK(set.add(bad, &i) == ConnectorError::BadDescription);
  for (uint32_t k = 3; k < AmdRadeonConnectors::kMaxConnectors; ++k) CHECK(set.add(describe(rv620, ConnectorKind::Vga, kN, 0, 0), nullptr) == ConnectorError::Ok);
  CHECK(set.add(describe(rv620, ConnectorKind::Vga, kN, 0, 0), &i) == ConnectorError::Full && set.count() == 16);
}

void vga() {
  const AmdRadeonChip chip(Family::RV620, flag::kPcie, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  uint32_t vga = 0, dvia = 0;
  CHECK(set.add(describe(chip, ConnectorKind::Vga, kN, 0, 0), &vga) == ConnectorError::Ok);
  CHECK(set.add(describe(chip, ConnectorKind::DviA, kN, 1, 0), &dvia) == ConnectorError::Ok);   // shares DAC 0
  // DDC answers with an analogue EDID: connected, analogue.
  p.ddc[vga] = true;
  p.edid[vga] = base_edid(3, 0x0e);
  CHECK(set.detect(vga, false) == ConnectorStatus::Connected && !set.use_digital(vga) && set.sink(vga).present);
  CHECK(p.take() == "ddc0;edid0;" && p.reported[vga] == ConnectorStatus::Connected);
  // An answer without a readable EDID still means connected.
  p.edid[vga] = {1, 2, 3};
  CHECK(set.detect(vga, false) == ConnectorStatus::Connected && !set.sink(vga).present);
  // No answer, not forced: no load detection, disconnected (and no report).
  p.ddc[vga] = false;
  const int reports = p.reports[vga];
  CHECK(set.detect(vga, false) == ConnectorStatus::Disconnected && p.take() == "ddc0;edid0;ddc0;" && p.reports[vga] == reports);
  // Forced: load detection finds the monitor; a later unforced probe keeps that.
  p.load[vga] = ConnectorStatus::Connected;
  CHECK(set.detect(vga, true) == ConnectorStatus::Connected && set.detected_by_load(vga) && p.take() == "ddc0;load0/0;");
  CHECK(set.detect(vga, false) == ConnectorStatus::Connected && p.take() == "ddc0;");
  // Load detection answering "unknown" still counts as found by load.
  p.load[vga] = ConnectorStatus::Unknown;
  CHECK(set.detect(vga, true) == ConnectorStatus::Unknown && set.detected_by_load(vga));
  // DDC answering clears the load flag.
  p.ddc[vga] = true;
  p.edid[vga] = base_edid(3, 0x0e);
  CHECK(set.detect(vga, false) == ConnectorStatus::Connected && !set.detected_by_load(vga));
  // The analogue conflict: DVI-A on the same DAC detects with priority and switches VGA off.
  p.ddc[dvia] = true;
  p.edid[dvia] = base_edid(3, 0x0e);
  CHECK(set.detect(dvia, false) == ConnectorStatus::Connected && set.status(vga) == ConnectorStatus::Disconnected &&
        p.reported[vga] == ConnectorStatus::Disconnected);
  // Without load detection enabled nothing is tried.
  FakeProbe q;
  AmdRadeonConnectors other(chip, ConnectorPlatform{}, q);
  ConnectorDescription d = describe(chip, ConnectorKind::Vga, kN, 0, 0);
  d.load_detect = false;
  CHECK(other.add(d, nullptr) == ConnectorError::Ok);
  q.load[0] = ConnectorStatus::Connected;
  CHECK(other.detect(0, true) == ConnectorStatus::Disconnected && q.take() == "ddc0;");
  // No DDC line at all: straight to load detection on a forced probe.
  d = describe(chip, ConnectorKind::Vga, kN, ConnectorDescription::kNoDdc, 2);
  CHECK(other.add(d, nullptr) == ConnectorError::Ok);
  q.load[1] = ConnectorStatus::Connected;
  CHECK(other.detect(1, true) == ConnectorStatus::Connected && q.take() == "load1/2;");
  // A digital EDID on a shared VGA line belongs to the digital connector.
  d = describe(chip, ConnectorKind::Vga, kN, 4, 3);
  d.shared_ddc = true;
  CHECK(other.add(d, nullptr) == ConnectorError::Ok);
  q.ddc[2] = true;
  q.edid[2] = base_edid(3, 0x81);
  CHECK(other.detect(2, true) == ConnectorStatus::Disconnected && !other.sink(2).present && q.take() == "ddc2;edid2;");
}

void dvi() {
  const AmdRadeonChip chip(Family::RV730, flag::kPcie, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  uint32_t dvii = 0, hdmi = 0;
  ConnectorDescription d = describe(chip, ConnectorKind::DviI, 0, 0, 1);
  CHECK(set.add(d, &dvii) == ConnectorError::Ok);
  CHECK(set.add(describe(chip, ConnectorKind::HdmiA, 1, 1, kN), &hdmi) == ConnectorError::Ok);
  // HPD agrees with the cached status (disconnected): nothing else touched.
  CHECK(set.detect(hdmi, false) == ConnectorStatus::Disconnected && p.take() == "hpd1;");
  // HPD high but DDC silent: a re-probe in 1 s, disconnected for now.
  p.hpd[1] = true;
  CHECK(set.detect(hdmi, false) == ConnectorStatus::Disconnected && p.take() == "hpd1;ddc1;reprobe1000;" && p.reprobes.size() == 1);
  // The re-probe is forced (HPD not consulted) and finds the HDMI sink with audio.
  p.ddc[hdmi] = true;
  p.edid[hdmi] = hdmi_sink(0x30, 60, true);
  CHECK(set.detect(hdmi, false) == ConnectorStatus::Connected && p.take() == "ddc1;edid1;");
  CHECK(set.use_digital(hdmi) && set.sink(hdmi).hdmi && set.audio_sink(hdmi) && !set.audio_over_dp(hdmi));
  // Now HPD and the cached status agree: unchanged.
  CHECK(set.detect(hdmi, false) == ConnectorStatus::Connected && p.take() == "hpd1;");
  // Connected already and DDC silent on a non-forced probe with HPD changed? HPD low -> full run, DDC silent, no re-probe because
  // the connector is connected: an HDMI port stops (digital only) and reports disconnected.
  p.hpd[1] = false;
  p.ddc[hdmi] = false;
  CHECK(set.detect(hdmi, false) == ConnectorStatus::Disconnected && p.take() == "hpd1;ddc1;" && p.reprobes.size() == 1);
  CHECK(!set.audio_sink(hdmi));
  // Older chips do not trust HPD: always the full detection.
  {
    const AmdRadeonChip old(Family::RV380, flag::kPcie, 0);
    FakeProbe q;
    AmdRadeonConnectors s(old, ConnectorPlatform{}, q);
    CHECK(s.add(describe(old, ConnectorKind::DviD, 0, 0, kN), nullptr) == ConnectorError::Ok);
    q.ddc[0] = true;
    q.edid[0] = base_edid(3, 0x81);
    CHECK(s.detect(0, false) == ConnectorStatus::Connected && q.take() == "ddc0;edid0;");
    CHECK(s.detect(0, false) == ConnectorStatus::Connected && q.take() == "ddc0;edid0;");
  }
  // DVI-I: forced with no digital sink, load detection on its DAC.
  p.load[dvii] = ConnectorStatus::Connected;
  CHECK(set.detect(dvii, true) == ConnectorStatus::Connected && !set.use_digital(dvii) && set.detected_by_load(dvii));
  CHECK(p.take() == "ddc0;load0/1;");
  // An analogue EDID on DVI-I: connected analogue, no load detection needed.
  p.ddc[dvii] = true;
  p.edid[dvii] = base_edid(3, 0x0e);
  CHECK(set.detect(dvii, true) == ConnectorStatus::Connected && !set.use_digital(dvii) && p.take() == "ddc0;edid0;");
  // A broken EDID: digital unless load is found (here it is: analogue).
  p.edid[dvii] = {9, 9};
  CHECK(set.detect(dvii, true) == ConnectorStatus::Connected && !set.use_digital(dvii) && p.take() == "ddc0;edid0;load0/1;");
  p.load[dvii] = ConnectorStatus::Disconnected;
  CHECK(set.detect(dvii, true) == ConnectorStatus::Connected && set.use_digital(dvii) && p.take() == "ddc0;edid0;load0/1;");
  // As in the reference, the digital flag of the last detection stays: a broken EDID on a sink last seen as digital ends the
  // detection before load detection.
  p.load[dvii] = ConnectorStatus::Connected;
  CHECK(set.detect(dvii, true) == ConnectorStatus::Connected && set.use_digital(dvii) && p.take() == "ddc0;edid0;");
  // A broken EDID without forcing: connected, digital-ness kept, no load detection.
  CHECK(set.detect(dvii, false) == ConnectorStatus::Connected && p.take() == "hpd0;ddc0;edid0;");
  // A DVI-I digital sink is not given TV audio unless HDMI audio: digital DVI sink without audio.
  p.edid[dvii] = base_edid(3, 0x81);
  CHECK(set.detect(dvii, true) == ConnectorStatus::Connected && set.use_digital(dvii) && !set.audio_sink(dvii));
}

void shared_ddc() {
  const AmdRadeonChip chip(Family::Cedar, flag::kPcie, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  ConnectorDescription vga = describe(chip, ConnectorKind::Vga, kN, 2, 0);
  vga.shared_ddc = true;
  ConnectorDescription hdmi = describe(chip, ConnectorKind::HdmiA, 0, 2, kN);
  hdmi.shared_ddc = true;
  ConnectorDescription dvid = describe(chip, ConnectorKind::DviD, 1, 2, kN);
  dvid.shared_ddc = true;
  CHECK(set.add(vga, nullptr) == ConnectorError::Ok && set.add(hdmi, nullptr) == ConnectorError::Ok && set.add(dvid, nullptr) == ConnectorError::Ok);
  for (uint32_t c = 0; c < 3; ++c) p.ddc[c] = true;
  // An analogue monitor: VGA connected, the digital ports drop the EDID.
  for (uint32_t c = 0; c < 3; ++c) p.edid[c] = base_edid(3, 0x0e);
  CHECK(set.detect(0, true) == ConnectorStatus::Connected);
  CHECK(set.detect(1, true) == ConnectorStatus::Disconnected && !set.sink(1).present);
  // A digital monitor: VGA empty, HPD decides between HDMI and DVI-D.
  for (uint32_t c = 0; c < 3; ++c) p.edid[c] = base_edid(3, 0x81);
  p.hpd[0] = false, p.hpd[1] = true;
  CHECK(set.detect(0, true) == ConnectorStatus::Disconnected);
  CHECK(set.detect(1, true) == ConnectorStatus::Disconnected && !set.sink(1).present);
  CHECK(set.detect(2, true) == ConnectorStatus::Connected && set.sink(2).present);
}

void floating_bus() {
  for (Family f : {Family::RS690, Family::RS740, Family::RS600}) {
    const AmdRadeonChip chip(f, flag::kIgp, 0);
    FakeProbe p;
    AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
    CHECK(set.add(describe(chip, ConnectorKind::DviD, kN, 0, kN), nullptr) == ConnectorError::Ok);
    p.ddc[0] = true;
    p.edid[0] = std::vector<uint8_t>(128);
    const ConnectorStatus s = set.detect(0, true);
    if (f == Family::RS600) {
      CHECK(s == ConnectorStatus::Connected && !set.ddc_ignored(0));   // a broken EDID, connected
    } else {
      CHECK(s == ConnectorStatus::Disconnected && set.ddc_ignored(0));
      p.take();
      CHECK(set.detect(0, true) == ConnectorStatus::Disconnected && p.take() == "");   // the DDC line is no longer used
    }
  }
}

void bios_edid() {
  // COMBIOS with a hard-coded EDID: an empty VGA port is reported connected, an empty DVI port connected and digital, and a silent
  // DDC read uses that EDID.
  const AmdRadeonChip chip(Family::RV100, flag::kPci, 0);
  const std::vector<uint8_t> kvm = base_edid(3, 0x81);
  ConnectorPlatform platform;
  platform.atom = false;
  platform.bios_edid = ConstByteView(kvm.data(), kvm.size());
  FakeProbe p;
  AmdRadeonConnectors set(chip, platform, p);
  CHECK(set.add(describe(chip, ConnectorKind::Vga, kN, 0, 0), nullptr) == ConnectorError::Ok);
  CHECK(set.add(describe(chip, ConnectorKind::DviI, kN, 1, 1), nullptr) == ConnectorError::Ok);
  CHECK(set.detect(0, true) == ConnectorStatus::Connected);
  CHECK(set.detect(1, true) == ConnectorStatus::Connected && set.use_digital(1));
  p.ddc[1] = true;   // answers, but no EDID: the BIOS one
  CHECK(set.detect(1, true) == ConnectorStatus::Connected && set.sink(1).present && set.sink(1).digital && set.use_digital(1));
  // ATOM: only panels use it, and the empty-port rule does not apply.
  platform.atom = true;
  FakeProbe q;
  AmdRadeonConnectors atom(chip, platform, q);
  CHECK(atom.add(describe(chip, ConnectorKind::Vga, kN, 0, 0), nullptr) == ConnectorError::Ok);
  ConnectorDescription lvds = describe(chip, ConnectorKind::Lvds, kN, 1, kN);
  CHECK(atom.add(lvds, nullptr) == ConnectorError::Ok);
  q.ddc[0] = true;
  CHECK(atom.detect(0, true) == ConnectorStatus::Connected && !atom.sink(0).present);
  CHECK(atom.detect(1, true) == ConnectorStatus::Connected && atom.sink(1).present);
  // PowerXpress with runtime PM: no BIOS EDID, the panel reports disconnected.
  platform.px_runtime_pm = true;
  FakeProbe r;
  AmdRadeonConnectors px(chip, platform, r);
  lvds.native_width = 1920, lvds.native_height = 1080;
  CHECK(px.add(lvds, nullptr) == ConnectorError::Ok);
  CHECK(px.detect(0, true) == ConnectorStatus::Disconnected);
}

void panels() {
  const AmdRadeonChip chip(Family::Palm, flag::kIgp, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  ConnectorDescription lvds = describe(chip, ConnectorKind::Lvds, kN, 0, kN);
  lvds.native_width = 1366, lvds.native_height = 768;
  lvds.lcd_6bit = true;
  CHECK(set.add(lvds, nullptr) == ConnectorError::Ok);
  CHECK(set.detect(0, false) == ConnectorStatus::Connected && p.take() == "edid0;");
  // The EDID is read once and kept.
  CHECK(set.detect(0, false) == ConnectorStatus::Connected && p.take() == "edid0;");
  p.edid[0] = base_edid(3, 0x80);
  CHECK(set.detect(0, false) == ConnectorStatus::Connected && p.take() == "edid0;");
  CHECK(set.detect(0, false) == ConnectorStatus::Connected && p.take() == "");
  // Too small a native mode and no EDID: disconnected.
  ConnectorDescription tiny = describe(chip, ConnectorKind::Lvds, kN, kN, kN);
  tiny.native_width = 319, tiny.native_height = 240;
  CHECK(set.add(tiny, nullptr) == ConnectorError::Ok);
  CHECK(set.detect(1, true) == ConnectorStatus::Disconnected && p.take() == "");
  CHECK(set.monitor_bpc(0, 70000) == 6);    // EDID 1.3 digital without DFP: no depth, so the LCD info's 6-bit flag (DCE4.1)
}

void dp() {
  const AmdRadeonChip chip(Family::Tahiti, flag::kPcie, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  ConnectorDescription d = describe(chip, ConnectorKind::DisplayPort, 0, 0, kN);
  d.aux = true;
  CHECK(set.add(d, nullptr) == ConnectorError::Ok);
  ConnectorDescription edp = describe(chip, ConnectorKind::Edp, 1, 1, kN);
  edp.aux = true;
  edp.native_width = 1920, edp.native_height = 1080;
  CHECK(set.add(edp, nullptr) == ConnectorError::Ok);
  ConnectorDescription bridge = describe(chip, ConnectorKind::DisplayPort, 2, 2, 4);
  bridge.bridge = DpBridge::Nutmeg;
  bridge.aux = true;
  bridge.load_detect = true;
  CHECK(set.add(bridge, nullptr) == ConnectorError::Ok);
  // Unchanged HPD: cached.
  CHECK(set.detect(0, false) == ConnectorStatus::Disconnected && p.take() == "hpd0;");
  // A native DP sink with HPD: DPCD read, EDID over AUX.
  p.hpd[0] = true;
  p.sink[0] = DpSinkType::DisplayPort;
  p.edid[0] = hdmi_sink(0, 0, true);
  CHECK(set.detect(0, false) == ConnectorStatus::Connected && p.take() == "hpd0;sink0;hpd0;dpcd0;auxedid0;");
  CHECK(set.audio_sink(0) && set.audio_over_dp(0) && set.dp_sink(0) == DpSinkType::DisplayPort);
  // HPD low: a DP sink by its DPCD, a passive adapter by a DDC probe (EDID over DDC).
  p.hpd[0] = false;
  p.dpcd[0] = true;
  CHECK(set.detect(0, true) == ConnectorStatus::Connected && p.take() == "sink0;hpd0;dpcd0;auxedid0;");
  p.sink[0] = DpSinkType::Passive;
  p.ddc[0] = true;
  CHECK(set.detect(0, true) == ConnectorStatus::Connected && p.take() == "sink0;hpd0;ddc0;edid0;" && p.last_bus[0] == EdidBus::Ddc);
  CHECK(set.audio_sink(0) && !set.audio_over_dp(0));
  p.ddc[0] = false;
  CHECK(set.detect(0, true) == ConnectorStatus::Disconnected && !set.audio_sink(0));
  // eDP: the panel is powered around the DPCD read when it is off, not when it is on.
  p.take();
  CHECK(set.detect(1, true) == ConnectorStatus::Connected && p.take() == "edpon1;dpcd1;edpoff1;auxedid1;");
  set.set_edp_powered(1, true);
  CHECK(set.detect(1, true) == ConnectorStatus::Connected && p.take() == "dpcd1;auxedid1;");
  // Bridge: DPCD, DDC set-up, AUX probe, else load detection on the bridge's encoder.
  p.aux_ddc[2] = true;
  CHECK(set.detect(2, true) == ConnectorStatus::Connected && p.take() == "dpcd2;bridge2;auxprobe2;auxedid2;");
  p.aux_ddc[2] = false;
  p.load[2] = ConnectorStatus::Connected;
  CHECK(set.detect(2, true) == ConnectorStatus::Connected && p.take() == "dpcd2;bridge2;auxprobe2;load2/4;auxedid2;");
  // An LVDS connector behind a bridge is detected like eDP.
  ConnectorDescription travis = describe(chip, ConnectorKind::Lvds, kN, 3, kN);
  travis.bridge = DpBridge::Travis;
  travis.aux = true;
  CHECK(set.add(travis, nullptr) == ConnectorError::Ok);
  p.dpcd[3] = true;
  CHECK(set.detect(3, true) == ConnectorStatus::Connected && p.take() == "edpon3;dpcd3;edpoff3;auxedid3;");
}

void tv() {
  const AmdRadeonChip chip(Family::RV380, flag::kPcie, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  CHECK(set.add(describe(chip, ConnectorKind::Vga, kN, 0, 1), nullptr) == ConnectorError::Ok);
  CHECK(set.add(describe(chip, ConnectorKind::Svideo, kN, kN, 1), nullptr) == ConnectorError::Ok);
  p.ddc[0] = true;
  p.edid[0] = base_edid(3, 0x0e);
  CHECK(set.detect(0, false) == ConnectorStatus::Connected);
  // TV on the same (TV) DAC without priority: the TV reports disconnected, VGA stays.
  p.load[1] = ConnectorStatus::Connected;
  CHECK(set.detect(1, true) == ConnectorStatus::Disconnected && set.status(0) == ConnectorStatus::Connected);
  p.ddc[0] = false;
  CHECK(set.detect(0, false) == ConnectorStatus::Disconnected);
  CHECK(set.detect(1, false) == ConnectorStatus::Connected);   // TV detection is always load detection
  // RS480: TV load detection is off, so the TV is never detected.
  const AmdRadeonChip rs480(Family::RS480, flag::kIgp, 0);
  FakeProbe q;
  AmdRadeonConnectors igp(rs480, ConnectorPlatform{}, q);
  CHECK(igp.add(describe(rs480, ConnectorKind::Composite, kN, kN, 1), nullptr) == ConnectorError::Ok);
  q.load[0] = ConnectorStatus::Connected;
  CHECK(igp.detect(0, true) == ConnectorStatus::Disconnected && q.take() == "");
}

void bpc() {
  struct Case {
    Family family;
    uint8_t dc;
    uint8_t tmds;
    uint32_t clock;
    bool deep_color;
    uint32_t want;
  };
  const Case cases[] = {
      {Family::Cedar, 0x30, 60, 148500, true, 12},    // 148.5 * 1.5 = 222.75 <= 300
      {Family::Cedar, 0x30, 60, 297000, true, 8},     // 445.5 > 300, 371.25 > 300
      {Family::Cedar, 0x30, 68, 270000, true, 10},    // 405 > 340, 337.5 <= 340
      {Family::Cedar, 0x20, 68, 270000, true, 8},     // no 30-bit
      {Family::Cedar, 0x10, 60, 250000, true, 8},     // 10: 312.5 > 300
      {Family::Cedar, 0x10, 60, 148500, true, 10},
      {Family::Cedar, 0x70, 120, 148500, true, 12},   // 16 is capped at 12
      {Family::Cedar, 0x30, 0, 148500, true, 8},      // no max TMDS clock
      {Family::RV730, 0x30, 60, 148500, true, 8},     // before DCE4
      {Family::Cedar, 0x30, 60, 148500, false, 8},    // deep colour option off
  };
  for (const Case& c : cases) {
    const AmdRadeonChip chip(c.family, flag::kPcie, 0);
    FakeProbe p;
    ConnectorPlatform platform;
    platform.deep_color = c.deep_color;
    AmdRadeonConnectors set(chip, platform, p);
    CHECK(set.add(describe(chip, ConnectorKind::HdmiA, 0, 0, kN), nullptr) == ConnectorError::Ok);
    p.ddc[0] = true;
    p.edid[0] = hdmi_sink(c.dc, c.tmds, false);
    CHECK(set.detect(0, true) == ConnectorStatus::Connected);
    CHECK(set.monitor_bpc(0, c.clock) == c.want);
  }
  // DVI-I counts the EDID only for a digital sink; DP for DP sinks or HDMI EDIDs; non-HDMI EDIDs give 8 on HDMI connectors.
  const AmdRadeonChip chip(Family::Cedar, flag::kPcie, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  CHECK(set.add(describe(chip, ConnectorKind::DviI, 0, 0, 1), nullptr) == ConnectorError::Ok);
  CHECK(set.add(describe(chip, ConnectorKind::DisplayPort, 1, 1, kN), nullptr) == ConnectorError::Ok);
  CHECK(set.add(describe(chip, ConnectorKind::DviD, 2, 2, kN), nullptr) == ConnectorError::Ok);
  p.ddc[0] = true, p.ddc[2] = true;
  p.edid[0] = hdmi_sink(0x30, 60, false);
  CHECK(set.detect(0, true) == ConnectorStatus::Connected && set.monitor_bpc(0, 148500) == 12);
  p.edid[2] = base_edid(4, 0x80 | 3 << 4);   // EDID 1.4 10-bit, not HDMI
  CHECK(set.detect(2, true) == ConnectorStatus::Connected && set.monitor_bpc(2, 148500) == 8);
  p.hpd[1] = true;
  p.sink[1] = DpSinkType::DisplayPort;
  p.edid[1] = base_edid(4, 0x80 | 3 << 4);
  CHECK(set.detect(1, true) == ConnectorStatus::Connected && set.monitor_bpc(1, 148500) == 10);   // DP: no HDMI clamp
  p.sink[1] = DpSinkType::Passive;
  CHECK(set.detect(1, true) == ConnectorStatus::Connected && set.monitor_bpc(1, 148500) == 8);
  CHECK(set.monitor_bpc(7, 1) == 8);
  // Panels: the EDID's depth, else the LCD flags on DCE4.1 and DCE5 only.
  for (Family f : {Family::Palm, Family::Barts, Family::Cedar}) {
    const AmdRadeonChip c(f, f == Family::Palm ? flag::kIgp : flag::kPcie, 0);
    FakeProbe q;
    AmdRadeonConnectors s(c, ConnectorPlatform{}, q);
    ConnectorDescription lvds = describe(c, ConnectorKind::Lvds, kN, 0, kN);
    lvds.native_width = 1280, lvds.native_height = 800;
    lvds.lcd_6bit = true;
    CHECK(s.add(lvds, nullptr) == ConnectorError::Ok);
    CHECK(s.detect(0, true) == ConnectorStatus::Connected);
    CHECK(s.monitor_bpc(0, 70000) == (f == Family::Cedar ? 8u : 6u));
    q.edid[0] = base_edid(4, 0x80 | 2 << 4);
    ConnectorDescription with_edid = lvds;
    with_edid.ddc = 1;
    CHECK(s.add(with_edid, nullptr) == ConnectorError::Ok);
    q.edid[1] = base_edid(4, 0x80 | 3 << 4);
    CHECK(s.detect(1, true) == ConnectorStatus::Connected && s.monitor_bpc(1, 70000) == 10);
  }
}

void threads() {
  const AmdRadeonChip chip(Family::Hawaii, flag::kPcie, 0);
  FakeProbe p;
  AmdRadeonConnectors set(chip, ConnectorPlatform{}, p);
  for (uint32_t c = 0; c < 6; ++c) {
    ConnectorDescription d = describe(chip, c % 2 ? ConnectorKind::HdmiA : ConnectorKind::DisplayPort, static_cast<uint8_t>(c),
                                      static_cast<uint8_t>(c), kN);
    d.aux = true;
    CHECK(set.add(d, nullptr) == ConnectorError::Ok);
    p.ddc[c] = true;
    p.hpd[c] = true;
    p.sink[c] = DpSinkType::DisplayPort;
    p.edid[c] = hdmi_sink(0x30, 60, true);
  }
  std::atomic<int> connected{0};
  std::vector<std::thread> workers;
  for (uint32_t t = 0; t < 4; ++t) {
    workers.emplace_back([&set, &connected, t] {
      for (int i = 0; i < 200; ++i) {
        const uint32_t c = (t + static_cast<uint32_t>(i)) % 6;
        connected += set.detect(c, (i & 3) == 0) == ConnectorStatus::Connected;
        (void)set.monitor_bpc(c, 148500);
        (void)set.audio_sink(c);
      }
    });
  }
  for (std::thread& w : workers) w.join();
  CHECK(connected.load() == 800);
  for (uint32_t c = 0; c < 6; ++c) CHECK(set.status(c) == ConnectorStatus::Connected && set.audio_sink(c));
}

}  // namespace

int main() {
  edid_parser();
  defaults();
  vga();
  dvi();
  shared_ddc();
  floating_bus();
  bios_edid();
  panels();
  dp();
  tv();
  bpc();
  threads();
  if (g_failed != 0) {
    printf("AmdRadeonConnectorTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonConnectorTest: all passed\n");
  return 0;
}
