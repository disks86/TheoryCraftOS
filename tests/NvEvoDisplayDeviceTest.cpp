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

// The display object of the NvEvo unit (DriverArchitecture.md 4.2; DisplayEvo.md 7.5, 9.1, 10.3, 12.3.6) against FakeNvEvoDisplay with a
// model of the engine's core notifier: the connectors from the DCB (one per connector index, names and types, EDID, connected), the
// takeover commit on GF119 (the OR's SET_CONTROL equal to the armed word, the core surface on the lit head, the viewport scaled to the
// raster, the UPDATE with NOTIFY), mode changes as surface and viewport commits (no second SET_CONTROL), drawing into the VRAM view,
// layouts, refresh of the connectors, the NVDisplay window path on GV100 (window owner, window flip interlocked with the core), the EDID
// reader over GF119 DDC pins, and the failure paths (no lit head, small memory, a notifier that never answers, a missing window, GSP-RM).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeNvEvoBios.hpp"
#include "FakeNvEvoDisplay.hpp"
#include "FakeNvEvoI2c.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoCommit.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDisplayDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHeadMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoPlane.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeNvEvoDisplay;
using hardware::ConnectorInfo;
using hardware::ConnectorType;
using hardware::DisplayMode;
using hardware::MonitorMode;
using hardware::ScanoutPlacement;
using nvevotest::FakeNvEvoBios;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

// A 1920x1080 monitor: EDID 1.3 with 640x480 established and one detailed timing (148.5 MHz).
std::vector<uint8_t> edid_1080p() {
  std::vector<uint8_t> e(128, 0);
  const uint8_t header[8] = {0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00};
  for (int i = 0; i < 8; ++i) e[i] = header[i];
  e[8] = 0x10, e[9] = 0xac;   // "DEL"
  e[18] = 1, e[19] = 3, e[20] = 0x80;
  e[0x23] = 0x20;   // 640x480 at 60
  for (int i = 0x26; i < 0x36; ++i) e[i] = 0x01;
  const uint8_t dtd[18] = {0x02, 0x3a, 0x80, 0x18, 0x71, 0x38, 0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0, 0, 0, 0, 0, 0x1e};
  for (int i = 0; i < 18; ++i) e[0x36 + i] = dtd[i];
  uint8_t sum = 0;
  for (int i = 0; i < 127; ++i) sum = static_cast<uint8_t>(sum + e[i]);
  e[127] = static_cast<uint8_t>(0x100 - sum);
  return e;
}

// An EDID source that hands out what the test put there, per DCB entry.
struct FakeEdid final : INvEvoEdidSource {
  std::vector<std::vector<uint8_t>> by_dcb = std::vector<std::vector<uint8_t>>(8);
  uint32_t reads = 0;
  uint32_t read_edid(uint32_t dcb_index, const NvEvoDcbOutput&, ByteView out) override {
    ++reads;
    if (dcb_index >= by_dcb.size()) return 0;
    const std::vector<uint8_t>& d = by_dcb[dcb_index];
    const size_t n = d.size() < out.size() ? d.size() : out.size();
    out.first(n).copy_from(ConstByteView(d.data(), n));
    return static_cast<uint32_t>(n);
  }
};

NvEvoDcbOutput dcb(uint8_t type, uint8_t or_mask, uint8_t connector, uint8_t i2c, bool hdmi = false) {
  NvEvoDcbOutput o;
  o.type = type;
  o.or_mask = or_mask;
  o.link = type == dcb_type::kCrt ? 0 : 1;
  o.heads = 0xf;
  o.connector = connector;
  o.i2c_index = i2c;
  o.hdmi_allowed = hdmi;
  return o;
}

struct Channel {
  Channel(const NvEvoChip& c, FakeNvEvoDisplay& fake, NvEvoChannelKind kind, uint32_t index) : ring(1024, 0xcccccccc) {
    NvEvoChannelId id;
    ok = nv_evo_channel(c, kind, index, id) == NvEvoStatus::Ok;
    user = nv_evo_user_area(c, id);
    push.emplace_back(c, fake.bar, fake.time, user, ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::SysCoherent);
    fake.attach_ring(user.offset, ArrayView<const uint32_t>(ring.data(), ring.size()));
  }
  bool ok = false;
  std::vector<uint32_t> ring;
  NvEvoUserArea user;
  std::vector<NvEvoPushBuffer> push;
};

constexpr uint32_t kBlankEnd = 40u << 16 | 191u, kBlankStart = 1120u << 16 | 2111u, kTotal = 1125u << 16 | 2200u, kSyncEnd = 4u << 16 | 43u;

// A GF119 (or GV100) with head `head` lit by the VBIOS on SOR 0 TMDS A at 1920x1080, three connectors: HDMI (lit), VGA, DP.
struct Rig {
  explicit Rig(uint32_t chipset, uint32_t lit_head = 0, bool light = true)
      : c(*nv_evo_identify_chipset(chipset)), fake(c), core(c, fake, NvEvoChannelKind::Core, 0), sync(0x400, 0), vram(16u << 20, 0x5a) {
    nvd = c.family == NvEvoFamily::NvDisplay;
    head = lit_head;
    bios.dcb_ = {dcb(dcb_type::kTmds, 1, 0, 0, true), dcb(dcb_type::kCrt, 1, 1, 1), dcb(dcb_type::kDp, 2, 2, 2)};
    if (light) {
      if (nvd) {
        fake.bar.poke(0x680300 + 0x8000, (1u << lit_head) | 0x0100u);
        const uint32_t b = 0x682000 + lit_head * 0x400 + 0x8000;
        fake.bar.poke(b + 0x004, 4u << 4);
        fake.bar.poke(b + 0x00c, 148500000);
        fake.bar.poke(b + 0x064, kTotal);
        fake.bar.poke(b + 0x068, kSyncEnd);
        fake.bar.poke(b + 0x06c, kBlankEnd);
        fake.bar.poke(b + 0x070, kBlankStart);
        fake.bar.poke(0x612308, 0x1);   // GM200+ routing (12.4.3): pad 0 link A fed by SOR 0
      } else {
        fake.bar.poke(0x640200, (1u << lit_head) | 0x0100u);
        const uint32_t b = 0x640000 + lit_head * 0x300;
        fake.bar.poke(b + 0x404, 5u << 6);
        fake.bar.poke(b + 0x414, kTotal);
        fake.bar.poke(b + 0x418, kSyncEnd);
        fake.bar.poke(b + 0x41c, kBlankEnd);
        fake.bar.poke(b + 0x420, kBlankStart);
        fake.bar.poke(b + 0x450, 148500000);
      }
    }
    NvEvoResources r;
    r.head_mask = nvd ? 0xf : 0xf;
    r.sor_mask = 0xf;
    r.dac_mask = nvd ? 0 : 0x7;
    NvEvoOutputs outputs(fake.bar, fake.time, c);
    NvEvoSuperStage stage(fake.bar, c, r, outputs, bios);
    boot_ok = nv_evo_read_boot_state(fake.bar, c, stage, r.head_mask, false, boot) == NvEvoStatus::Ok;
    edid.by_dcb[0] = edid_1080p();
    edid.by_dcb[2] = edid_1080p();
    memory.cpu = ByteView(vram.data(), vram.size());
    memory.image = NvEvoSurfaceRef{0xfb000000u, 0x100000, surface_target::kVram};
    // The engine: a core UPDATE with NOTIFY on marks the core notifier done 300 us later.
    fake.on_method = [this](uint32_t user, uint32_t method, uint32_t data) {
      if (user != core.user.offset) return;
      if (method == (nvd ? 0x20cu : 0x84u)) notify = nvd ? (data >> 12 & 1u) != 0 : (data >> 31) != 0;
      if (method == (nvd ? 0x200u : 0x80u)) {
        ++updates;
        if (notify && answer) fake.time.at(300, [this] { sync[0] = nvd ? 2u << 30 : 1u; });
      }
    };
  }
  uint32_t count_core(uint32_t method) {
    uint32_t n = 0;
    for (const FakeNvEvoDisplay::Method& m : fake.methods(core.user.offset)) n += m.method == method;
    return n;
  }
  // Every method of `ref` was sent to the core with the same data (the last write of each).
  bool core_has(const NvEvoMethodList& ref) {
    for (uint32_t i = 0; i < ref.size(); ++i) {
      bool found = false;
      const uint32_t v = fake.method_value(core.user.offset, ref.offsets()[i], &found);
      uint32_t want = 0;
      (void)ref.find(ref.offsets()[i], want);   // the last write of the offset in the reference (NOTIFIER_CONTROL is on, then off)
      if (!found || v != want) {
        printf("  method 0x%x: %s 0x%x, want 0x%x\n", ref.offsets()[i], found ? "got" : "missing", v, want);
        return false;
      }
    }
    return true;
  }
  ArrayView<uint32_t> sync_view() { return ArrayView<uint32_t>(sync.data(), sync.size()); }

  NvEvoChip c;
  FakeNvEvoDisplay fake;
  FakeNvEvoBios bios;
  NvEvoBiosOutputList outputs{bios};
  FakeEdid edid;
  Channel core;
  std::vector<uint32_t> sync;
  std::vector<uint8_t> vram;
  NvEvoScanoutMemory memory;
  NvEvoBootState boot;
  bool boot_ok = false, nvd = false, notify = false, answer = true;
  uint32_t head = 0, updates = 0;
};

void evo_takeover_and_modes() {
  Rig rig(0xd9);
  CHECK(rig.boot_ok && rig.boot.count == 1 && rig.boot.lit_heads == 1);
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "NVIDIA GF119");
  CHECK(dev.initialize());
  CHECK(dev.last_error() == NvEvoDisplayError::None && dev.taken_over());
  // Connectors: HDMI lit, VGA without a monitor, DP with one.
  CHECK(dev.connector_count() == 3 && dev.primary_connector() == 0 && dev.head_connector(0) == 0 && dev.head_connector(1) == ~0u);
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.connected && info.type == ConnectorType::Hdmi && strcmp(info.name, "HDMI-1") == 0);
  CHECK(info.preferred_width == 1920 && info.preferred_height == 1080);
  CHECK(dev.connector_info(1, &info) && !info.connected && info.type == ConnectorType::Vga && strcmp(info.name, "VGA-1") == 0);
  CHECK(dev.connector_info(2, &info) && info.connected && info.type == ConnectorType::DisplayPort && strcmp(info.name, "DP-1") == 0);
  CHECK(!dev.connector_info(3, &info) && !dev.connector_info(0, nullptr));
  uint8_t buf[512];
  CHECK(dev.read_edid(2, ByteView(buf, sizeof(buf))) == 128 && buf[1] == 0xff && dev.read_edid(1, ByteView(buf, sizeof(buf))) == 0);
  CHECK(dev.read_edid(0, ByteView(buf, 16)) == 16 && dev.read_edid(7, ByteView(buf, sizeof(buf))) == 0);
  // Modes: the raster's size first, then what fits inside it (EDID 640x480 and the common sizes), nothing larger.
  DisplayMode m;
  CHECK(dev.mode_count() > 4 && dev.mode_info(0, &m) && m.width == 1920 && m.height == 1080 && dev.current_mode() == 0);
  for (uint32_t i = 0; i < dev.mode_count(); ++i) CHECK(dev.mode_info(i, &m) && m.width <= 1920 && m.height <= 1080);
  CHECK(!dev.mode_info(dev.mode_count(), &m));
  CHECK(dev.width() == 1920 && dev.height() == 1080);
  CHECK(dev.mode_available(0, 800, 600) && !dev.mode_available(0, 2560, 1440) && !dev.mode_available(1, 800, 600) && !dev.mode_available(0, 0, 10));
  MonitorMode mm[2];
  CHECK(dev.device_modes(0, mm, 2) == 1 && mm[0].width == 1920 && mm[0].refresh_millihz == 60000 && mm[0].preferred);
  CHECK(dev.device_modes(1, mm, 2) == 0);

  // The takeover commit: the armed configuration restated, the core surface on head 0, the viewport 1:1, the UPDATE with NOTIFY.
  NvEvoMethodList ref;
  CHECK(nv_evo_takeover_methods(rig.c, *rig.boot.find(0), ref) == NvEvoStatus::Ok);
  CHECK(rig.core_has(ref));
  CHECK(rig.fake.method_value(rig.core.user.offset, nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, 0)) == 0x0101u);
  ref.clear();
  NvEvoCoreSurface cs;
  cs.enable = true, cs.ctxdma = 0xfb000000u, cs.offset = 0x100000, cs.width = 1920, cs.height = 1080, cs.pitch = 7680;
  CHECK(nv_evo_head_core_surface(rig.c, 0, cs, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  ref.clear();
  CHECK(nv_evo_head_view(rig.c, 0, NvEvoViewport{1920, 1080, 1920, 1080}, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  ref.clear();
  CHECK(nv_evo_core_update(rig.c, NvEvoCoreInterlock{}, true, 0, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  CHECK(rig.updates == 1 && rig.sync[0] == 1);
  // The picture was cleared, and drawing lands in VRAM (B, G, R, x).
  CHECK(rig.vram[0] == 0 && rig.vram[7680u * 1080u - 1u] == 0 && rig.vram[7680u * 1080u] == 0x5a);
  dev.put_pixel(1, 2, 0x00123456);
  CHECK(rig.vram[2 * 7680 + 4] == 0x56 && rig.vram[2 * 7680 + 5] == 0x34 && rig.vram[2 * 7680 + 6] == 0x12);

  // A smaller mode: the surface and viewport change, the OR is not touched again (no supervisor, no blank).
  const uint32_t or_writes = rig.count_core(nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, 0));
  uint32_t index = ~0u;
  for (uint32_t i = 0; i < dev.mode_count(); ++i) {
    if (dev.mode_info(i, &m) && m.width == 1280 && m.height == 720) index = i;
  }
  CHECK(index != ~0u);
  CHECK(dev.set_mode(index) && dev.current_mode() == index && dev.width() == 1280 && dev.height() == 720);
  CHECK(rig.count_core(nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, 0)) == or_writes && rig.updates == 2);
  ref.clear();
  CHECK(nv_evo_head_view(rig.c, 0, NvEvoViewport{1280, 720, 1920, 1080}, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  ref.clear();
  cs.width = 1280, cs.height = 720, cs.pitch = 5120;
  CHECK(nv_evo_head_core_surface(rig.c, 0, cs, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  CHECK(!dev.set_mode(dev.mode_count()) && dev.last_error() == NvEvoDisplayError::NoMode && dev.width() == 1280);
  // A 4:3 size keeps its aspect on the 16:9 raster.
  CHECK(dev.set_display_mode(0, 1024, 768) && dev.width() == 1024);
  ref.clear();
  CHECK(nv_evo_head_view(rig.c, 0, NvEvoViewport{1024, 768, 1440, 1080}, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  CHECK(!dev.set_display_mode(1, 800, 600) && dev.last_error() == NvEvoDisplayError::NoMode);
  CHECK(!dev.set_display_mode(0, 2560, 1440));

  // A layout: the monitor shows its rectangle of a larger picture.
  const ScanoutPlacement p{0, 100, 50, 1280, 720};
  CHECK(dev.apply_layout(&p, 1, 1920, 1080) && dev.width() == 1920);
  ref.clear();
  cs.width = 1920, cs.height = 1080, cs.pitch = 7680, cs.x = 100, cs.y = 50;
  CHECK(nv_evo_head_core_surface(rig.c, 0, cs, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  const ScanoutPlacement outside{0, 1000, 0, 1280, 720};
  CHECK(!dev.apply_layout(&outside, 1, 1920, 1080) && dev.last_error() == NvEvoDisplayError::BadLayout);
  const ScanoutPlacement dark{1, 0, 0, 800, 600};
  CHECK(!dev.apply_layout(&dark, 1, 1920, 1080) && dev.last_error() == NvEvoDisplayError::BadLayout);
  const ScanoutPlacement twice[2] = {{0, 0, 0, 800, 600}, {0, 800, 0, 800, 600}};
  CHECK(!dev.apply_layout(twice, 2, 1920, 1080) && dev.last_error() == NvEvoDisplayError::BadLayout);
  CHECK(!dev.apply_layout(nullptr, 1, 1920, 1080) && !dev.supports_multiple_displays());
  CHECK(dev.width() == 1920);   // a refused layout leaves the picture

  // Connectors looked at again: a monitor on VGA appears, then nothing changes.
  rig.edid.by_dcb[1] = edid_1080p();
  CHECK(dev.refresh_connectors());
  CHECK(dev.connector_info(1, &info) && info.connected);
  CHECK(!dev.refresh_connectors());
  rig.edid.by_dcb[2].clear();
  CHECK(dev.refresh_connectors() && dev.connector_info(2, &info) && !info.connected);

  // The engine stops answering: the commit times out after 2 s and the picture stays as it was.
  rig.answer = false;
  rig.sync[0] = 0;
  CHECK(!dev.set_mode(0) && dev.last_error() == NvEvoDisplayError::CommitFailed && dev.last_status() == NvEvoStatus::Timeout);
}

void evo_failures() {
  {
    Rig rig(0xd9, 0, false);   // nothing lit
    CHECK(rig.boot_ok && rig.boot.count == 0);
    NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "n");
    CHECK(!dev.initialize() && dev.last_error() == NvEvoDisplayError::NoLitHead && dev.mode_count() == 0);
    CHECK(dev.connector_count() == 3 && rig.updates == 0);
    ConnectorInfo info;
    CHECK(dev.connector_info(0, &info) && info.connected && info.preferred_width == 0);   // the monitor is there, but dark
  }
  {
    Rig rig(0xd9);
    NvEvoScanoutMemory small = rig.memory;
    small.cpu = small.cpu.first(7680u * 1000u);
    NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], {}, rig.sync_view(), small, rig.boot, "n");
    CHECK(!dev.initialize() && dev.last_error() == NvEvoDisplayError::NoMemory && rig.updates == 0 && !dev.taken_over());
    CHECK(dev.width() == 0);
  }
  {
    // A head lit on head 1 with the DCB entry for its OR: the connector follows the head.
    Rig rig(0xd9, 1);
    NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "n");
    CHECK(dev.initialize() && dev.head_connector(1) == 0 && dev.head_connector(0) == ~0u);
  }
}

// Two heads lit: 1920x1080 on HDMI (head 0) and 1280x1024 on DP (head 1, SOR 1). The smaller raster cannot show the 1080p picture and
// keeps the VBIOS's; a layout puts each monitor on its own rectangle.
void two_heads() {
  Rig rig(0xd9);
  rig.fake.bar.poke(0x640220, 0x0802u);   // SOR 1: head 1, DP A
  const uint32_t b = 0x640000 + 0x300;
  rig.fake.bar.poke(b + 0x404, 5u << 6);
  rig.fake.bar.poke(b + 0x414, 1066u << 16 | 1688u);
  rig.fake.bar.poke(b + 0x418, 2u << 16 | 111u);
  rig.fake.bar.poke(b + 0x41c, 40u << 16 | 359u);
  rig.fake.bar.poke(b + 0x420, 1064u << 16 | 1639u);
  rig.fake.bar.poke(b + 0x450, 108000000);
  NvEvoResources r;
  r.head_mask = 0xf, r.sor_mask = 0xf, r.dac_mask = 0x7;
  NvEvoOutputs outputs(rig.fake.bar, rig.fake.time, rig.c);
  NvEvoSuperStage stage(rig.fake.bar, rig.c, r, outputs, rig.bios);
  CHECK(nv_evo_read_boot_state(rig.fake.bar, rig.c, stage, 0xf, false, rig.boot) == NvEvoStatus::Ok && rig.boot.count == 2);
  CHECK(rig.boot.find(1) && rig.boot.find(1)->mode.hdisplay == 1280 && rig.boot.find(1)->mode.vdisplay == 1024);
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "n");
  CHECK(dev.initialize() && dev.supports_multiple_displays() && dev.head_connector(1) == 2);
  // Head 1 keeps the VBIOS's picture, but its configuration is restated in the takeover commit like head 0's, and nothing shows on it.
  bool found = false;
  CHECK(rig.fake.method_value(rig.core.user.offset, nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, 1), &found) == 0x0802u && found);
  NvEvoMethodList takeover;
  CHECK(nv_evo_takeover_methods(rig.c, *rig.boot.find(1), takeover) == NvEvoStatus::Ok && rig.core_has(takeover));
  uint32_t surface_writes = 0;
  for (const FakeNvEvoDisplay::Method& m : rig.fake.methods(rig.core.user.offset)) surface_writes += m.method == 0x760u;
  CHECK(surface_writes == 0);   // 0x760: a core surface method of head 1 (see the layout below): not touched
  // Side by side: 1920x1080 at (0, 0) on HDMI, 1280x1024 at (1920, 0) on DP, in one 3200x1080 picture.
  const ScanoutPlacement both[2] = {{0, 0, 0, 1920, 1080}, {2, 1920, 0, 1280, 1024}};
  CHECK(dev.apply_layout(both, 2, 3200, 1080) && dev.width() == 3200 && dev.height() == 1080);
  CHECK(rig.count_core(nv_evo_or_control_offset(rig.c, NvEvoOrType::Sor, 1)) == 1);   // restated once, at the takeover
  NvEvoMethodList ref;
  NvEvoCoreSurface cs;
  cs.enable = true, cs.ctxdma = 0xfb000000u, cs.offset = 0x100000, cs.width = 3200, cs.height = 1080, cs.pitch = 12800, cs.x = 1920;
  CHECK(nv_evo_head_core_surface(rig.c, 1, cs, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  ref.clear();
  CHECK(nv_evo_head_view(rig.c, 1, NvEvoViewport{1280, 1024, 1280, 1024}, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  // The DP monitor cannot show 1920x1080.
  const ScanoutPlacement big{2, 0, 0, 1920, 1080};
  CHECK(!dev.apply_layout(&big, 1, 1920, 1080) && dev.last_error() == NvEvoDisplayError::BadLayout);
}

void nvd_window() {
  Rig rig(0x140, 1);
  CHECK(rig.boot_ok && rig.boot.count == 1 && rig.boot.lit_heads == 2);
  Channel w2(rig.c, rig.fake, NvEvoChannelKind::Window, 2);
  CHECK(w2.ok);
  NvEvoPushBuffer* windows[8] = {nullptr, nullptr, &w2.push[0], nullptr, nullptr, nullptr, nullptr, nullptr};
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], ArrayView<NvEvoPushBuffer* const>(windows, 8),
                         rig.sync_view(), rig.memory, rig.boot, "NVIDIA GV100");
  CHECK(dev.initialize());
  CHECK(rig.updates == 1 && rig.sync[0] == 2u << 30);
  // The core: takeover, window 2 owned by head 1, the head's usage bounds, the viewport, an UPDATE interlocked with window 2.
  NvEvoMethodList ref;
  CHECK(nv_evo_takeover_methods(rig.c, *rig.boot.find(1), ref) == NvEvoStatus::Ok && rig.core_has(ref));
  ref.clear();
  CHECK(nv_evo_window_owner(rig.c, 2, 1, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  ref.clear();
  CHECK(nv_evo_head_usage_bounds(rig.c, 1, NvEvoHeadUsage{}, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  ref.clear();
  NvEvoCoreInterlock il;
  il.windows = 1u << 2;
  CHECK(nv_evo_core_update(rig.c, il, true, 0, ref) == NvEvoStatus::Ok && rig.core_has(ref));
  // The window: the flip of the whole picture and its UPDATE interlocked with the core.
  NvEvoWindowFlip flip;
  flip.surface.image = rig.memory.image;
  flip.surface.width = 1920, flip.surface.height = 1080, flip.surface.pitch = 7680;
  flip.src_width = 1920, flip.src_height = 1080;
  ref.clear();
  CHECK(nv_evo_window_flip(rig.c, flip, ref) == NvEvoStatus::Ok && nv_evo_window_update(rig.c, true, 0, 0, false, ref) == NvEvoStatus::Ok);
  for (uint32_t i = 0; i < ref.size(); ++i) {
    bool found = false;
    CHECK(rig.fake.method_value(w2.user.offset, ref.offsets()[i], &found) == ref.data()[i] && found);
  }
  // A layout on the window: POINT_IN moves.
  const ScanoutPlacement p{0, 64, 32, 1280, 720};
  CHECK(dev.apply_layout(&p, 1, 1920, 1080));
  flip.src_x = 64, flip.src_y = 32, flip.src_width = 1280, flip.src_height = 720;
  ref.clear();
  CHECK(nv_evo_window_flip(rig.c, flip, ref) == NvEvoStatus::Ok);
  for (uint32_t i = 0; i < ref.size(); ++i) CHECK(rig.fake.method_value(w2.user.offset, ref.offsets()[i]) == ref.data()[i]);

  // Without window 2's channel the commit cannot be built.
  Rig bare(0x140, 1);
  NvEvoDisplayDevice none(bare.fake.time, bare.c, bare.outputs, bare.edid, bare.core.push[0], {}, bare.sync_view(), bare.memory, bare.boot, "n");
  CHECK(!none.initialize() && none.last_error() == NvEvoDisplayError::CommitFailed && none.last_status() == NvEvoStatus::BadArgument);
  CHECK(bare.updates == 0);
}

void gsp_required() {
  // AD102 runs GSP-RM: the host never commits the OR state, and has no boot state to take over.
  Rig rig(0x192, 0, false);
  CHECK(!rig.boot_ok);
  NvEvoBootState lit;
  lit.count = 1;
  lit.lit_heads = 1;
  lit.heads[0].head = 0;
  lit.heads[0].output.found = true;
  lit.heads[0].output.has_output = true;
  lit.heads[0].mode.hdisplay = 1920, lit.heads[0].mode.vdisplay = 1080;
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, lit, "n");
  CHECK(!dev.initialize() && dev.last_status() == NvEvoStatus::GspOwned && rig.updates == 0);
}

void ddc_source() {
  drivertest::RegisterModel bar("bar0", 0x1000000);
  drivertest::FakeDriverTime time;
  nvevotest::FakeNvEvoI2cDevices devices;
  const std::vector<uint8_t> data = edid_1080p();
  nvevotest::FakeNvEvoEdid eeprom(data);
  devices.add(0x50, &eeprom);
  nvevotest::FakeNvEvoI2cWire wire(devices);
  nvevotest::attach_gf119(bar, 0xd014 + 1 * 0x20, wire);
  FakeNvEvoBios bios;
  NvEvoCcbEntry e;
  e.type = NvEvoCcbType::NvioBitBang;
  e.i2c_port = 1;
  bios.ccb_.push_back(e);
  nvevotest::HostAllocator heap;
  const NvEvoChip c = *nv_evo_identify_chipset(0xd9);
  NvEvoDdcEdidSource src(heap, bar, time, c, bios);
  uint8_t buf[512];
  CHECK(src.read_edid(0, dcb(dcb_type::kTmds, 1, 0, 0), ByteView(buf, sizeof(buf))) == 128 && src.last_status() == NvEvoStatus::Ok);
  CHECK(ConstByteView(buf, 128).equals(ConstByteView(data.data(), 128)));
  CHECK(src.read_edid(0, dcb(dcb_type::kTmds, 1, 0, 0), ByteView(buf, 64)) == 64);
  // No bus, an entry the CCB lacks, and a bus with nothing on it.
  CHECK(src.read_edid(0, dcb(dcb_type::kLvds, 1, 0, 0xf), ByteView(buf, sizeof(buf))) == 0 && src.last_status() == NvEvoStatus::Ok);
  CHECK(src.read_edid(0, dcb(dcb_type::kTmds, 1, 0, 3), ByteView(buf, sizeof(buf))) == 0 && src.last_status() == NvEvoStatus::NotFound);
  devices.add(0x50, nullptr);
  CHECK(src.read_edid(0, dcb(dcb_type::kTmds, 1, 0, 0), ByteView(buf, sizeof(buf))) == 0 && src.last_status() == NvEvoStatus::Ok);
}

void helpers() {
  CHECK(nv_evo_framebuffer_pitch(1920) == 7680 && nv_evo_framebuffer_pitch(1366) == 5632 && nv_evo_framebuffer_pitch(1) == 256);
  CHECK(nv_evo_framebuffer_pitch(0) == 0 && nv_evo_framebuffer_pitch(0x8000) == 0 && nv_evo_framebuffer_pitch(0x7fff) != 0);
  CHECK(nv_evo_connector_type(dcb(dcb_type::kTmds, 1, 0, 0)) == ConnectorType::Dvi);
  CHECK(nv_evo_connector_type(dcb(dcb_type::kLvds, 1, 0, 0)) == ConnectorType::Internal);
  CHECK(nv_evo_connector_type(dcb(dcb_type::kTv, 1, 0, 0)) == ConnectorType::Composite);
  CHECK(nv_evo_connector_type(dcb(dcb_type::kUnused, 1, 0, 0)) == ConnectorType::Unknown);
  CHECK(strcmp(nv_evo_display_error_name(NvEvoDisplayError::NoLitHead), "the VBIOS lit no head") == 0);
  // DVI-I: a CRT and a TMDS entry on one connector are one DVI connector, read through the TMDS entry's bus.
  Rig rig(0xd9);
  rig.bios.dcb_ = {dcb(dcb_type::kCrt, 1, 0, 0), dcb(dcb_type::kTmds, 1, 0, 0), dcb(dcb_type::kTmds, 2, 1, 1), dcb(dcb_type::kTmds, 4, 2, 2)};
  NvEvoDisplayDevice dev(rig.fake.time, rig.c, rig.outputs, rig.edid, rig.core.push[0], {}, rig.sync_view(), rig.memory, rig.boot, "n");
  CHECK(dev.initialize() && dev.connector_count() == 3);
  ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.type == ConnectorType::Dvi && strcmp(info.name, "DVI-1") == 0);
  CHECK(dev.connector_info(1, &info) && strcmp(info.name, "DVI-2") == 0 && dev.connector_info(2, &info) && strcmp(info.name, "DVI-3") == 0);
}

}  // namespace

int main() {
  helpers();
  evo_takeover_and_modes();
  evo_failures();
  two_heads();
  nvd_window();
  gsp_required();
  ddc_source();
  if (g_failed) {
    printf("NvEvoDisplayDeviceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoDisplayDeviceTest: all passed\n");
  return 0;
}
