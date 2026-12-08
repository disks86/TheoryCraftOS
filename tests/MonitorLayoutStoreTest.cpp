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

// Host-side tests for the monitor layout kept across a restart (MonitorLayoutStore): a layout changed in every way (resolution, scale, rotation,
// places, primary) written and put back on a fresh start, the text cut at every length and every bit of it flipped (refused, nothing changed),
// well-formed texts with values that are not a layout, the same set of monitors versus another one (partial, no match), identical monitors told
// apart by their ports, monitors without EDID, a mode no longer offered, and the Steam Deck's panel turned back by the user.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeMonitors.hpp"
#include "Hardware/Monitor/MonitorLayoutStore.hpp"
#include "Utility/Crc32.hpp"

using namespace hardware;
using namespace fakemon;

[[noreturn]] void bounds_violation(const char* what, uint64_t index, uint64_t size) {
  printf("BOUNDS VIOLATION: %s (index %llu, size %llu)\n", what, (unsigned long long)index, (unsigned long long)size);
  abort();
}

struct TestAllocator final : allocators::IAllocator {
  int live = 0;
  void* allocate(uint64_t size) override { if (!size) return nullptr; ++live; return aligned_alloc(64, (size + 63) / 64 * 64); }
  void* allocate_aligned(uint64_t size, uint64_t alignment) override {
    if (!size) return nullptr;
    ++live;
    if (alignment < 64) alignment = 64;
    return aligned_alloc(alignment, (size + alignment - 1) / alignment * alignment);
  }
  void deallocate(void* p) override { if (p) { --live; free(p); } }
};

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

static bool same_slots(const MonitorLayout& a, const MonitorLayout& b) {
  if (a.count() != b.count()) return false;
  for (uint32_t i = 0; i < a.count(); ++i) {
    const MonitorSlot& x = a.at(i);
    const int32_t k = b.find(x.id);
    if (k < 0) return false;
    const MonitorSlot& y = b.at(static_cast<uint32_t>(k));
    if (!(x.rect == y.rect) || x.primary != y.primary || x.enabled != y.enabled || x.physical_width != y.physical_width ||
        x.physical_height != y.physical_height || x.scale_percent != y.scale_percent || x.rotation != y.rotation)
      return false;
  }
  return true;
}

// A text with a correct checksum around these monitor lines (for values that only the parser's own checks can refuse).
static std::string with_crc(const std::string& lines) {
  std::string body = std::string(kMonitorLayoutHeader) + "\n" + lines;
  const uint32_t crc = crc32(ConstByteView(reinterpret_cast<const uint8_t*>(body.data()), body.size()));
  char tail[16];
  snprintf(tail, sizeof tail, "crc=%08X\n", crc);
  return body + tail;
}

static StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }

static void test_round_trip() {
  TestAllocator a;
  {
    FakeSource src;
    src.add("DP-1", dell_edid());
    src.add("HDMI-1", small_edid(), true, ConnectorType::Hdmi);
    FakeGpu gpu;
    gpu.source = &src;
    SystemMonitors m(&gpu, a);
    m.initialize();
    CHECK(m.layout().count() == 2 && m.apply());
    // Before anything is saved: nothing to restore.
    CHECK(restore_monitor_layout(m, StringView()).status == LayoutRestore::Status::NoMatch);
    // The Dell at 1920x1080 and 125 %, the Samsung turned to portrait at 150 % above-left of it, the Samsung primary.
    CHECK(m.set_resolution(0, 1920, 1080) && m.set_scale(0, 125));
    CHECK(m.set_rotation(1, MonitorRotation::Rotate270) && m.set_scale(1, 150));
    CHECK(m.move_monitor(1, -720, -300) && m.layout().set_primary(1));
    m.layout().normalize();
    CHECK(m.apply());
    String text(a);
    CHECK(encode_monitor_layout(m, &text));
    CHECK(text.view().starts_with(kMonitorLayoutHeader) && text.view().contains(StringView("rot=270")) && text.view().contains(StringView("port=HDMI-1")));
    CHECK(text.view().contains(StringView("id=DEL.A0C7.12345678.")));
    SavedLayout saved;
    CHECK(parse_monitor_layout(text.view(), &saved) == LayoutParse::Ok && saved.count == 2);
    CHECK(saved.monitors[0].width == 1920 && saved.monitors[0].scale_percent == 125 && !saved.monitors[0].primary);
    CHECK(saved.monitors[1].rotation == MonitorRotation::Rotate270 && saved.monitors[1].primary);

    // A fresh start: the default row, then the saved layout back exactly.
    SystemMonitors fresh(&gpu, a);
    fresh.initialize();
    CHECK(!same_slots(fresh.layout(), m.layout()));
    const LayoutRestore r = restore_monitor_layout(fresh, text.view());
    CHECK(r.status == LayoutRestore::Status::Restored && r.matched == 2 && r.refused == 0);
    CHECK(same_slots(fresh.layout(), m.layout()));
    CHECK(fresh.find(0)->current_mode().width == 1920 && fresh.apply() && fresh.desktop_width() == m.desktop_width() && fresh.desktop_height() == m.desktop_height());
    // written again, the same text
    String again(a);
    CHECK(encode_monitor_layout(fresh, &again) && again.view() == text.view());

    // Cut at every length: refused (or nothing there), the layout unchanged. Only the trailing newline may go.
    const std::string whole(text.view().data(), text.view().size());
    bool cut_ok = true;
    for (size_t n = 0; n + 1 < whole.size(); ++n) {
      SystemMonitors probe(&gpu, a);
      probe.initialize();
      MonitorLayout before(a);
      CHECK(before.assign(&probe.layout().at(0), probe.layout().count()));
      const LayoutRestore cut = restore_monitor_layout(probe, StringView(whole.data(), n));
      cut_ok = cut_ok && (cut.status == LayoutRestore::Status::Damaged || (n == 0 && cut.status == LayoutRestore::Status::NoMatch)) &&
               same_slots(probe.layout(), before);
    }
    CHECK(cut_ok);
    SavedLayout trailing;
    CHECK(parse_monitor_layout(StringView(whole.data(), whole.size() - 1), &trailing) == LayoutParse::Ok);
    // Every bit of every byte flipped: refused, nothing changed.
    bool flips_ok = true;
    SystemMonitors probe(&gpu, a);
    probe.initialize();
    MonitorLayout untouched(a);
    CHECK(untouched.assign(&probe.layout().at(0), probe.layout().count()));
    for (size_t i = 0; i < whole.size(); ++i)
      for (int bit = 0; bit < 8; ++bit) {
        std::string bad = whole;
        bad[i] = static_cast<char>(bad[i] ^ (1 << bit));
        SavedLayout out;
        const LayoutParse p = parse_monitor_layout(sv(bad), &out);
        const LayoutRestore br = restore_monitor_layout(probe, sv(bad));
        flips_ok = flips_ok && p == LayoutParse::Damaged && out.count == 0 && br.status == LayoutRestore::Status::Damaged && same_slots(probe.layout(), untouched);
      }
    CHECK(flips_ok);
  }
  CHECK(a.live == 0);
}

static void test_forged() {
  const std::string good = "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n";
  SavedLayout out;
  CHECK(parse_monitor_layout(sv(with_crc(good)), &out) == LayoutParse::Ok && out.count == 1 && out.monitors[0].x == 0);
  CHECK(parse_monitor_layout(sv(with_crc("")), &out) == LayoutParse::Ok && out.count == 0);
  CHECK(parse_monitor_layout(StringView("  \n "), &out) == LayoutParse::Empty);
  const char* bad[] = {
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=500 rot=0 primary=1\n",   // scale out of range
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=45 primary=1\n",   // not a quarter turn
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=360 primary=1\n",
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=0 h=1440 hz=59951 scale=100 rot=0 primary=1\n",       // no width
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=99999 h=1440 hz=59951 scale=100 rot=0 primary=1\n",
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0\n",               // a field missing
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n", // a field twice
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1 z=3\n", // a field unknown
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=-9999999 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n",
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=99999999999999999999 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n",   // overflow
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=2\n",
      "m id= port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n",                                 // no identity
      "m id=DEL/A0C7 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n",                       // a character not allowed
      "m id=AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n",   // too long
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1\n"
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=2560 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=0\n",   // the same monitor twice
      "x id=DEL.A0C7.12345678.00000000\n",                                                                        // not a monitor line
      "m id=DEL.A0C7.12345678.00000000 port=DP-1 x=0 y=0 w=2560 h=1440 hz=59951 scale=100 rot=0 primary=1 \n",  // an empty field
  };
  for (const char* lines : bad) {
    const LayoutParse p = parse_monitor_layout(sv(with_crc(lines)), &out);
    CHECK(p == LayoutParse::Damaged && out.count == 0);
    if (p != LayoutParse::Damaged) printf("  accepted: %s", lines);
  }
  // too many monitors
  std::string many;
  for (uint32_t i = 0; i <= MonitorLayout::kMaxMonitors; ++i)
    many += "m id=DEL.A0C7.000000" + std::to_string(10 + i) + ".00000000 port=DP-1 x=0 y=0 w=640 h=480 hz=0 scale=100 rot=0 primary=0\n";
  CHECK(parse_monitor_layout(sv(with_crc(many)), &out) == LayoutParse::Damaged);
  // the wrong header, the checksum in lower case, no checksum
  std::string header = with_crc(good);
  header.replace(0, strlen(kMonitorLayoutHeader), "tcos-monitor-layout 2");
  CHECK(parse_monitor_layout(sv(header), &out) == LayoutParse::Damaged);
  std::string lower = with_crc(good);
  for (size_t i = lower.rfind("crc=") + 4; i < lower.size(); ++i) lower[i] = static_cast<char>(tolower(lower[i]));
  CHECK(lower == with_crc(good) || parse_monitor_layout(sv(lower), &out) == LayoutParse::Damaged);
  CHECK(parse_monitor_layout(sv(std::string(kMonitorLayoutHeader) + "\n" + good), &out) == LayoutParse::Damaged);
}

static void test_other_monitors() {
  TestAllocator a;
  {
    FakeSource src;
    src.add("DP-1", dell_edid());
    src.add("HDMI-1", small_edid(), true, ConnectorType::Hdmi);
    FakeGpu gpu;
    gpu.source = &src;
    SystemMonitors m(&gpu, a);
    m.initialize();
    CHECK(m.set_scale(0, 150) && m.set_rotation(1, MonitorRotation::Rotate90) && m.apply());
    String text(a);
    CHECK(encode_monitor_layout(m, &text));

    // Only the Dell is there now (with another monitor beside it): its settings come back, the places are the default row.
    FakeSource other;
    other.add("DP-1", dell_edid());
    Bytes stranger = small_edid();
    stranger[12] = 0x77;      // another serial number: another monitor of the same model
    fix_checksum(stranger.data());
    other.add("HDMI-1", stranger, true, ConnectorType::Hdmi);
    FakeGpu gpu2;
    gpu2.source = &other;
    SystemMonitors m2(&gpu2, a);
    m2.initialize();
    const LayoutRestore r = restore_monitor_layout(m2, text.view());
    CHECK(r.status == LayoutRestore::Status::Partial && r.matched == 1);
    CHECK(m2.scale_of(0) == 150 && m2.rotation_of(1) == MonitorRotation::Rotate0);
    CHECK(m2.layout().connected() && m2.layout().at(0).rect.x == 0);

    // None of them: nothing changes.
    FakeSource none;
    none.add("DP-1", stranger);
    FakeGpu gpu3;
    gpu3.source = &none;
    SystemMonitors m3(&gpu3, a);
    m3.initialize();
    MonitorLayout before(a);
    CHECK(before.assign(&m3.layout().at(0), m3.layout().count()));
    CHECK(restore_monitor_layout(m3, text.view()).status == LayoutRestore::Status::NoMatch && same_slots(m3.layout(), before));

    // A resolution the device no longer offers: refused and counted, the rest restored, the places the default row.
    CHECK(m.set_resolution(0, 1920, 1080) && m.apply() && encode_monitor_layout(m, &text));
    FakeSource limited;
    limited.add("DP-1", dell_edid());
    limited.add("HDMI-1", small_edid(), true, ConnectorType::Hdmi);
    limited.unavailable.push_back({1920, 1080});
    FakeGpu gpu4;
    gpu4.source = &limited;
    SystemMonitors m4(&gpu4, a);
    m4.initialize();
    const LayoutRestore lr = restore_monitor_layout(m4, text.view());
    CHECK(lr.status == LayoutRestore::Status::Partial && lr.matched == 2 && lr.refused >= 1);
    CHECK(m4.find(0)->current_mode().width == 2560 && m4.rotation_of(1) == MonitorRotation::Rotate90 && m4.layout().connected());
  }
  CHECK(a.live == 0);
}

static void test_identical_and_unnamed() {
  TestAllocator a;
  {
    // Two identical monitors without serial numbers, and one without EDID: each is itself again, by its port.
    Bytes twin = small_edid();
    twin[12] = twin[13] = twin[14] = twin[15] = 0;
    fix_checksum(twin.data());
    FakeSource src;
    src.add("DP-1", twin);
    src.add("DP-2", twin);
    src.add("VGA-1", Bytes(), true, ConnectorType::Vga);
    src.offered.push_back({1024, 768, 60000, false, true});
    FakeGpu gpu;
    gpu.source = &src;
    SystemMonitors m(&gpu, a);
    m.initialize();
    CHECK(m.layout().count() == 3);
    char identity[48];
    CHECK(monitor_identity(*m.find(2), ArrayView<char>(identity)) && strcmp(identity, "port.VGA-1") == 0);
    CHECK(monitor_identity(*m.find(0), ArrayView<char>(identity)) && strncmp(identity, "SAM.", 4) == 0);
    char tiny[8];
    CHECK(!monitor_identity(*m.find(0), ArrayView<char>(tiny)));
    // DP-2 turned and primary, DP-1 at 125 %
    CHECK(m.set_rotation(1, MonitorRotation::Rotate180) && m.layout().set_primary(1) && m.set_scale(0, 125));
    m.layout().pack_row();      // (the smaller Dell keeps its corner and leaves a gap: closed, so that the places are a layout)
    CHECK(m.layout().connected() && m.apply());
    String text(a);
    CHECK(encode_monitor_layout(m, &text));
    SystemMonitors fresh(&gpu, a);
    fresh.initialize();
    const LayoutRestore r = restore_monitor_layout(fresh, text.view());
    CHECK(r.status == LayoutRestore::Status::Restored && r.matched == 3 && same_slots(fresh.layout(), m.layout()));
    CHECK(fresh.rotation_of(1) == MonitorRotation::Rotate180 && fresh.rotation_of(0) == MonitorRotation::Rotate0 && fresh.scale_of(0) == 125);
    CHECK(fresh.layout().primary()->id == 1);
  }
  CHECK(a.live == 0);
}

static void test_deck_panel() {
  TestAllocator a;
  {
    // The Deck at its native 800x1280: turned by the quirk; the user turns it back; at the next start the user's choice wins over the quirk.
    FakeGpu native;
    native.w = 800;
    native.h = 1280;
    SystemMonitors deck(&native, a);
    deck.initialize();
    deck.set_panel_orientation(MonitorRotation::Rotate90, 800, 1280);
    const uint32_t id = deck.layout().at(0).id;
    CHECK(deck.rotation_of(id) == MonitorRotation::Rotate90 && deck.set_rotation(id, MonitorRotation::Rotate0) && deck.apply());
    String text(a);
    CHECK(encode_monitor_layout(deck, &text) && text.view().contains(StringView("rot=0")) && text.view().contains(StringView("w=800 h=1280")));
    SystemMonitors next(&native, a);
    next.initialize();
    next.set_panel_orientation(MonitorRotation::Rotate90, 800, 1280);
    CHECK(next.rotation_of(id) == MonitorRotation::Rotate90);
    CHECK(restore_monitor_layout(next, text.view()).status == LayoutRestore::Status::Restored && next.rotation_of(id) == MonitorRotation::Rotate0);
    CHECK(next.apply() && next.desktop_width() == 800 && next.desktop_height() == 1280);
  }
  CHECK(a.live == 0);
}

int main() {
  test_round_trip();
  test_forged();
  test_other_monitors();
  test_identical_and_unnamed();
  test_deck_panel();
  if (g_failed) { printf("%d check(s) failed\n", g_failed); return 1; }
  printf("monitor layout store tests passed\n");
  return 0;
}
