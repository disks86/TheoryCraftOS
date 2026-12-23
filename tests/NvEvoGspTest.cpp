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

// The GSP-RM side of the NvEvo unit (DisplayEvo.md 3.3; GspRm.md 12): user channel IDs and areas, the push buffer description for every
// channel kind, memory and RM version, the channel objects, the PUT kept over a free, the display RAMHT context word, NVIDIA's hash (and
// its agreement with nouveau's fold when the client is 0 and the channel below 16), insertion with probing, holes, a full table; the
// bring-up order against a recording RM double and its failure paths; the displays as outputs and EDIDs, and the display device on top of
// them (connectors and EDID come from RM; nothing is lit for the host to take over).
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvEvoDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGsp.hpp"

using namespace hardware::nv_evo;
using drivertest::RegisterModel;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

struct FakeRm final : INvEvoRmDisplay {
  std::vector<std::string> calls;
  std::string fail_at;
  NvEvoStatus fail_with = NvEvoStatus::BusError;
  NvEvoStatus backlight = NvEvoStatus::Unsupported;
  uint32_t displays = 0x0101, heads_count = 4, heads_mask = 0xf, windows = 0xffff, connected_mask = 0x100;
  std::vector<NvEvoRmPushBuffer> pushes;
  std::vector<NvEvoRmChannelAlloc> allocs;
  std::vector<uint8_t> edid_bytes = std::vector<uint8_t>(256, 0x77);

  NvEvoStatus call(const std::string& c) {
    calls.push_back(c);
    return c == fail_at ? fail_with : NvEvoStatus::Ok;
  }
  NvEvoStatus write_instance_memory(uint64_t address, uint64_t bytes) override {
    char b[64];
    snprintf(b, sizeof(b), "inst %llx %llx", static_cast<unsigned long long>(address), static_cast<unsigned long long>(bytes));
    return call(b);
  }
  NvEvoStatus alloc_object(uint32_t handle, uint32_t cls) override {
    char b[64];
    snprintf(b, sizeof(b), "alloc %08x %x", handle, cls);
    return call(b);
  }
  NvEvoStatus free_object(uint32_t handle) override {
    char b[64];
    snprintf(b, sizeof(b), "free %08x", handle);
    return call(b);
  }
  NvEvoStatus static_info(uint32_t& mask) override {
    mask = windows;
    return call("static");
  }
  NvEvoStatus load_backlight() override {
    calls.push_back("backlight");
    return backlight;
  }
  NvEvoStatus set_manual_displayport() override { return call("manual dp"); }
  NvEvoStatus heads(uint32_t& count, uint32_t& mask) override {
    count = heads_count, mask = heads_mask;
    return call("heads");
  }
  NvEvoStatus supported_displays(uint32_t& mask) override {
    mask = displays;
    return call("supported");
  }
  NvEvoStatus or_info(uint32_t display, NvEvoRmOrInfo& out) override {
    out = NvEvoRmOrInfo{};
    if (display == 0x1) out = NvEvoRmOrInfo{rm_or_type::kSor, 0, sor_protocol::kDpA, 0};
    if (display == 0x100) out = NvEvoRmOrInfo{rm_or_type::kDac, 0, 0, 0};
    if (display == 0x2) out = NvEvoRmOrInfo{rm_or_type::kSor, 1, 0x10, 0};   // DSI
    char b[64];
    snprintf(b, sizeof(b), "or %x", display);
    return call(b);
  }
  NvEvoStatus connector(uint32_t display, NvEvoRmConnector& out) override {
    out = NvEvoRmConnector{0x40, display == 0x100 ? 1u : 0u};
    char b[64];
    snprintf(b, sizeof(b), "connector %x", display);
    return call(b);
  }
  NvEvoStatus enable_events() override { return call("events"); }
  NvEvoStatus register_push_buffer(const NvEvoRmPushBuffer& p) override {
    pushes.push_back(p);
    return call("push");
  }
  NvEvoStatus alloc_channel(const NvEvoRmChannelAlloc& a) override {
    allocs.push_back(a);
    return call("channel");
  }
  NvEvoStatus connect_state(uint32_t mask, uint32_t& connected) override {
    connected = mask & connected_mask;
    return call("connect");
  }
  uint32_t edid(uint32_t display, ByteView out) override {
    if (display != 0x1) return 0;
    const size_t n = edid_bytes.size() < out.size() ? edid_bytes.size() : out.size();
    out.first(n).copy_from(ConstByteView(edid_bytes.data(), n));
    return static_cast<uint32_t>(edid_bytes.size());
  }
  // Output control is exercised by NvEvoRmOutputTest; here every call is only recorded.
  NvEvoStatus dfp_assign_sor(uint32_t display, uint32_t exclude, bool audio, uint32_t& sor) override {
    sor = 0;
    char b[64];
    snprintf(b, sizeof(b), "assign %x %x %d", display, exclude, audio);
    return call(b);
  }
  NvEvoStatus dp_aux(uint32_t, uint32_t, uint32_t, ByteView, uint32_t&, uint32_t&) override { return call("aux"); }
  NvEvoStatus dp_ctrl(uint32_t, NvEvoRmDpCtrl&) override { return call("dp ctrl"); }
  NvEvoStatus dp_caps(uint32_t, bool& increased) override {
    increased = false;
    return call("dp caps");
  }
  NvEvoStatus dp_config_stream(const NvEvoRmDpStream&) override { return call("stream"); }
  NvEvoStatus hdmi_enable(uint32_t, bool) override { return call("hdmi"); }
  NvEvoStatus eld_audio_caps(uint32_t, ConstByteView, bool) override { return call("eld"); }
  NvEvoStatus audio_enable(uint32_t, bool) override { return call("audio"); }
};

void channels() {
  uint32_t id = 0;
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Core, 0, id) == NvEvoStatus::Ok && id == 0 && nv_evo_rm_user_area(id) == 0x680000);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Window, 0, id) == NvEvoStatus::Ok && id == 1 && nv_evo_rm_user_area(id) == 0x690000);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Window, 31, id) == NvEvoStatus::Ok && id == 32 && nv_evo_rm_user_area(id) == 0x6af000);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::WindowImm, 0, id) == NvEvoStatus::Ok && id == 33 && nv_evo_rm_user_area(id) == 0x6b0000);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::WindowImm, 5, id) == NvEvoStatus::Ok && nv_evo_rm_user_area(id) == 0x6b5000);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Cursor, 0, id) == NvEvoStatus::Ok && id == 73 && nv_evo_rm_user_area(id) == 0x6d8000);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Cursor, 7, id) == NvEvoStatus::Ok && id == 80 && nv_evo_rm_user_area(id) == 0x6df000);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Core, 1, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Window, 32, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Cursor, 8, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_user_channel(NvEvoChannelKind::Base, 0, id) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_object_handle(0xc57e, 3) == 0xc57e0003u && nv_evo_rm_object_handle(0xc570, 0) == 0xc5700000u);

  NvEvoRmPushBuffer p;
  // TU102 core in VRAM, 535: FBMEM, no snoop, no 570 fields.
  CHECK(nv_evo_rm_push_buffer(chip(0x162), NvEvoRmVersion::R535, NvEvoChannelKind::Core, 0, NvEvoMemory::Vram, 0x12340000, 0x1000, p) == NvEvoStatus::Ok);
  CHECK(p.address_space == 2 && !p.cache_snoop && p.physical == 0x12340000 && p.limit == 0xfff && p.hclass == 0xc57d && p.valid);
  CHECK(p.channel_instance == 0 && !p.has_r570_fields && p.target_aperture == 0 && p.subdevice_id == 0);
  // 570: coherent and non-coherent system memory with the aperture and subdevice.
  CHECK(nv_evo_rm_push_buffer(chip(0x172), NvEvoRmVersion::R570, NvEvoChannelKind::Window, 5, NvEvoMemory::SysCoherent, 0x8000, 0x2000, p) == NvEvoStatus::Ok);
  CHECK(p.address_space == 1 && p.cache_snoop && p.target_aperture == 3 && p.subdevice_id == 1 && p.hclass == 0xc67e && p.channel_instance == 5);
  CHECK(nv_evo_rm_push_buffer(chip(0x172), NvEvoRmVersion::R570, NvEvoChannelKind::WindowImm, 5, NvEvoMemory::SysNonCoherent, 0x8000, 0x1000, p) == NvEvoStatus::Ok);
  CHECK(p.address_space == 1 && !p.cache_snoop && p.target_aperture == 2 && p.hclass == 0xc67b);
  CHECK(nv_evo_rm_push_buffer(chip(0x192), NvEvoRmVersion::R570, NvEvoChannelKind::Core, 0, NvEvoMemory::Vram, 0, 0x1000, p) == NvEvoStatus::Ok);
  CHECK(p.hclass == 0xc77d && p.target_aperture == 1);
  CHECK(nv_evo_rm_push_buffer(chip(0x192), NvEvoRmVersion::R570, NvEvoChannelKind::Window, 0, NvEvoMemory::Vram, 0, 0x1000, p) == NvEvoStatus::Ok);
  CHECK(p.hclass == 0xc67e);   // AD10x uses the GA102 window classes (12.1)
  // The cursor has no push buffer.
  CHECK(nv_evo_rm_push_buffer(chip(0x162), NvEvoRmVersion::R570, NvEvoChannelKind::Cursor, 2, NvEvoMemory::Vm, 0x9999, 0, p) == NvEvoStatus::Ok);
  CHECK(!p.valid && p.physical == 0 && p.limit == 0 && p.hclass == 0xc57a && p.channel_instance == 2 && p.subdevice_id == 1);
  // Refusals.
  CHECK(nv_evo_rm_push_buffer(chip(0x162), NvEvoRmVersion::R535, NvEvoChannelKind::Core, 0, NvEvoMemory::Vm, 0, 0x1000, p) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_rm_push_buffer(chip(0x162), NvEvoRmVersion::R535, NvEvoChannelKind::Core, 0, NvEvoMemory::Vram, 0, 0, p) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_push_buffer(chip(0x162), NvEvoRmVersion::R535, NvEvoChannelKind::Core, 0, NvEvoMemory::Vram, 0, (uint64_t{1} << 32) + 1, p) ==
        NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_push_buffer(chip(0x140), NvEvoRmVersion::R535, NvEvoChannelKind::Core, 0, NvEvoMemory::Vram, 0, 0x1000, p) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_rm_push_buffer(chip(0xe4), NvEvoRmVersion::R535, NvEvoChannelKind::Core, 0, NvEvoMemory::Vram, 0, 0x1000, p) == NvEvoStatus::Unsupported);
  CHECK(nv_evo_rm_push_buffer(chip(0x162), NvEvoRmVersion::R535, NvEvoChannelKind::Base, 0, NvEvoMemory::Vram, 0, 0x1000, p) == NvEvoStatus::BadArgument);

  NvEvoRmChannelAlloc a;
  CHECK(nv_evo_rm_channel_alloc(chip(0x162), NvEvoRmVersion::R535, NvEvoChannelKind::Window, 3, 0x40, a) == NvEvoStatus::Ok);
  CHECK(a.handle == 0xc57e0003u && a.hclass == 0xc57e && !a.pio && a.offset == 0x40 && a.channel_instance == 3 && !a.has_subdevice);
  CHECK(nv_evo_rm_channel_alloc(chip(0x1a2), NvEvoRmVersion::R570, NvEvoChannelKind::Core, 0, 0, a) == NvEvoStatus::Ok);
  CHECK(a.handle == 0xca7d0000u && a.has_subdevice && a.subdevice_id == 1);
  CHECK(nv_evo_rm_channel_alloc(chip(0x162), NvEvoRmVersion::R570, NvEvoChannelKind::Cursor, 1, 0x40, a) == NvEvoStatus::Ok);
  CHECK(a.pio && a.offset == 0 && !a.has_subdevice && a.handle == 0xc57a0001u);
  CHECK(nv_evo_rm_channel_alloc(chip(0x140), NvEvoRmVersion::R570, NvEvoChannelKind::Core, 0, 0, a) == NvEvoStatus::Unsupported);

  RegisterModel bar("bar0", 0x1000000);
  uint32_t put = 0;
  bar.poke(0x692000, 0x1c0);   // window 2: user channel 3
  CHECK(nv_evo_rm_read_put(bar, NvEvoChannelKind::Window, 2, put) == NvEvoStatus::Ok && put == 0x1c0);
  bar.poke(0x680000, 0x80);
  CHECK(nv_evo_rm_read_put(bar, NvEvoChannelKind::Core, 0, put) == NvEvoStatus::Ok && put == 0x80);
  bar.poke(0x6b1000, 0x20);
  CHECK(nv_evo_rm_read_put(bar, NvEvoChannelKind::WindowImm, 1, put) == NvEvoStatus::Ok && put == 0x20);
  CHECK(nv_evo_rm_read_put(bar, NvEvoChannelKind::Cursor, 0, put) == NvEvoStatus::Unsupported);
  bar.poke(0x692000, 0xffffffffu);
  CHECK(nv_evo_rm_read_put(bar, NvEvoChannelKind::Window, 2, put) == NvEvoStatus::DeviceLost);
}

void ramht() {
  uint32_t ctx = 0;
  CHECK(nv_evo_rm_ramht_context(0x12345, 0x2020, 1, ctx) == NvEvoStatus::Ok && ctx == (1u << 25 | 0x101u << 14 | 0x2345u));
  CHECK(nv_evo_rm_ramht_context(0, 0xffe0, 127, ctx) == NvEvoStatus::Ok && ctx == (127u << 25 | 0x7ffu << 14));
  CHECK(nv_evo_rm_ramht_context(0, 0x2010, 0, ctx) == NvEvoStatus::BadArgument && ctx == 0);
  CHECK(nv_evo_rm_ramht_context(0, 0x1fe0, 0, ctx) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_ramht_context(0, 0x10000, 0, ctx) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_rm_ramht_context(0, 0x2000, 128, ctx) == NvEvoStatus::BadArgument);
  // NVIDIA's hash by hand, and its agreement with nouveau's fold for client 0 and channels below 16.
  CHECK(nv_evo_rm_ramht_hash(0xf0000000u, 0, 0) == 0x303);
  CHECK(nv_evo_rm_ramht_hash(0, 0x3fff, 0) == ((0xffu << 2) ^ 0x3fu));
  CHECK(nv_evo_rm_ramht_hash(0, 0, 0x7f) == ((0xfu << 6) ^ 0x7u));
  const uint32_t handles[] = {0xf0000000u, 0xf0000001u, 0xfb0000feu, 0xfc000003u, 0x12345678u, 0xffffffffu};
  for (uint32_t h : handles) {
    for (uint32_t ch = 0; ch < 16; ++ch) CHECK(nv_evo_rm_ramht_hash(h, 0, ch) == nv_evo_ramht_hash(h, ch, 10));
  }
  CHECK(nv_evo_rm_ramht_hash(0xf0000000u, 0, 33) != nv_evo_ramht_hash(0xf0000000u, 33, 10));   // the two differ from channel 16 on

  std::vector<uint32_t> table(kNvEvoRmRamhtEntries * 2, 0);
  NvEvoRmRamht t(ArrayView<uint32_t>(table.data(), table.size()));
  const uint32_t slot = nv_evo_rm_ramht_hash(0xf0000000u, 7, 1);
  CHECK(t.insert(0xf0000000u, 7, 1, 0x2000) == NvEvoStatus::Ok && t.find(0xf0000000u, 7, 1) == slot);
  CHECK(table[slot * 2] == 0xf0000000u && table[slot * 2 + 1] == (1u << 25 | 0x100u << 14 | 7u));
  CHECK(t.insert(0xf0000000u, 7, 1, 0x2020) == NvEvoStatus::BadArgument);   // bound already
  CHECK(t.find(0xf0000000u, 7, 2) == ~0u && t.find(0xf0000000u, 8, 1) == ~0u);
  // A handle with the same first slot goes to the next one; a hole left by a removal is stepped over.
  uint32_t other = 0;
  for (uint32_t h = 1; h < 0x100000 && other == 0; ++h) {
    if (h != 0xf0000000u && nv_evo_rm_ramht_hash(h, 7, 1) == slot) other = h;
  }
  CHECK(other != 0);
  CHECK(t.insert(other, 7, 1, 0x2040) == NvEvoStatus::Ok && t.find(other, 7, 1) == ((slot + 1) & 0x3ff));
  CHECK(t.remove(0xf0000000u, 7, 1) == NvEvoStatus::Ok && table[slot * 2] == 0 && table[slot * 2 + 1] == 0);
  CHECK(t.find(other, 7, 1) == ((slot + 1) & 0x3ff));
  CHECK(t.remove(0xf0000000u, 7, 1) == NvEvoStatus::NotFound);
  CHECK(t.insert(0, 7, 1, 0x2000) == NvEvoStatus::BadArgument && t.insert(5, 7, 1, 0x2001) == NvEvoStatus::BadArgument);
  // A full table.
  std::fill(table.begin(), table.end(), 0u);
  for (uint32_t h = 1; h <= kNvEvoRmRamhtEntries; ++h) CHECK(t.insert(h, 0, 0, 0x2000) == NvEvoStatus::Ok);
  CHECK(t.insert(kNvEvoRmRamhtEntries + 1, 0, 0, 0x2000) == NvEvoStatus::NoSpace);
  CHECK(t.find(kNvEvoRmRamhtEntries, 0, 0) != ~0u);
  // A table shorter than 1024 entries.
  NvEvoRmRamht shorter(ArrayView<uint32_t>(table.data(), 100));
  CHECK(shorter.insert(1, 0, 0, 0x2000) == NvEvoStatus::BadArgument && shorter.find(1, 0, 0) == ~0u);
}

void bring_up() {
  FakeRm rm;
  NvEvoRmDisplay d(rm, chip(0x172), NvEvoRmVersion::R570);
  CHECK(d.bring_up(NvEvoRmBringUp{0x7ff0000}) == NvEvoStatus::Ok);
  const std::vector<std::string> want = {"inst 7ff0000 10000", "alloc 00730000 73", "static", "backlight", "manual dp", "heads", "supported",
                                         "or 1", "connector 1", "or 100", "connector 100", "events", "alloc c6700000 c670"};
  CHECK(rm.calls == want);
  CHECK(d.head_mask() == 0xf && d.window_mask() == 0xffff && d.sor_mask() == 0xf && !d.rm_backlight() && d.display_count() == 2);
  CHECK(d.display(0) && d.display(0)->id == 1 && d.display(1)->id == 0x100 && d.display(2) == nullptr && d.root_handle() == 0xc6700000u);
  // The displays as outputs.
  NvEvoDcbOutput o;
  CHECK(d.output_count() == 2 && d.output(0, o) && o.type == dcb_type::kDp && o.connector == 0 && o.link == 1 && o.i2c_index == 0xf);
  CHECK(d.output(1, o) && o.type == dcb_type::kCrt && o.connector == 1 && !d.output(2, o));
  uint8_t buf[128];
  CHECK(d.read_edid(0, o, ByteView(buf, sizeof(buf))) == 128 && buf[0] == 0x77 && d.read_edid(1, o, ByteView(buf, sizeof(buf))) == 0);
  CHECK(d.read_edid(5, o, ByteView(buf, sizeof(buf))) == 0);
  uint32_t connected = 0;
  CHECK(d.connected(connected) == NvEvoStatus::Ok && connected == 0x100 && rm.calls.back() == "connect");

  // Channels: the push buffer description first, then the object.
  rm.calls.clear();
  CHECK(d.create_channel(NvEvoChannelKind::Window, 4, NvEvoMemory::Vram, 0x100000, 0x1000, 0x30) == NvEvoStatus::Ok);
  CHECK(rm.calls == std::vector<std::string>({"push", "channel"}));
  CHECK(rm.pushes.back().hclass == 0xc67e && rm.pushes.back().channel_instance == 4 && rm.allocs.back().offset == 0x30);
  CHECK(rm.allocs.back().handle == 0xc67e0004u);
  CHECK(d.create_channel(NvEvoChannelKind::Window, 4, NvEvoMemory::Vm, 0, 0x1000, 0) == NvEvoStatus::Unsupported && rm.calls.size() == 2);
  RegisterModel bar("bar0", 0x1000000);
  bar.poke(0x690000 + 4 * 0x1000, 0x2c0);
  uint32_t put = 0;
  CHECK(d.destroy_channel(bar, NvEvoChannelKind::Window, 4, put) == NvEvoStatus::Ok && put == 0x2c0 && rm.calls.back() == "free c67e0004");
  CHECK(d.destroy_channel(bar, NvEvoChannelKind::Cursor, 1, put) == NvEvoStatus::Ok && put == 0 && rm.calls.back() == "free c67a0001");
  rm.fail_at = "push";
  CHECK(d.create_channel(NvEvoChannelKind::Core, 0, NvEvoMemory::Vram, 0, 0x1000, 0) == NvEvoStatus::BusError && rm.calls.back() == "push");

  // An RM backlight, a DSI display (no output this device shows).
  FakeRm rm2;
  rm2.backlight = NvEvoStatus::Ok;
  rm2.displays = 0x3;
  NvEvoRmDisplay d2(rm2, chip(0x162), NvEvoRmVersion::R535);
  CHECK(d2.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::Ok && d2.rm_backlight() && d2.output(1, o) && o.type == dcb_type::kUnused);
  // Failures stop the sequence.
  FakeRm rm3;
  rm3.fail_at = "static";
  NvEvoRmDisplay d3(rm3, chip(0x162), NvEvoRmVersion::R535);
  CHECK(d3.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::BusError && rm3.calls.back() == "free 00730000" && d3.display_count() == 0);
  CHECK(rm3.calls.size() >= 2 && rm3.calls[rm3.calls.size() - 2] == "static");
  FakeRm rm4;
  rm4.backlight = NvEvoStatus::Timeout;
  NvEvoRmDisplay d4(rm4, chip(0x162), NvEvoRmVersion::R535);
  CHECK(d4.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::Timeout && rm4.calls.back() == "free 00730000");
  CHECK(rm4.calls.size() >= 2 && rm4.calls[rm4.calls.size() - 2] == "backlight");
  FakeRm rm5;
  rm5.heads_count = 9;
  NvEvoRmDisplay d5(rm5, chip(0x162), NvEvoRmVersion::R535);
  CHECK(d5.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::BadArgument && rm5.calls.back() == "free 00730000");
  CHECK(rm5.calls.size() >= 2 && rm5.calls[rm5.calls.size() - 2] == "heads" && d5.head_mask() == 0);
  FakeRm rm6;
  NvEvoRmDisplay d6(rm6, chip(0x140), NvEvoRmVersion::R535);
  CHECK(d6.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::Unsupported && rm6.calls.empty());
  FakeRm rm7;
  rm7.fail_at = "connector 100";
  NvEvoRmDisplay d7(rm7, chip(0x162), NvEvoRmVersion::R535);
  CHECK(d7.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::BusError && rm7.calls.back() == "free 00730000");
  // The display found before the failure is not left in the list.
  CHECK(rm7.calls.size() >= 2 && rm7.calls[rm7.calls.size() - 2] == "connector 100" && d7.display_count() == 0 && d7.output_count() == 0);
  // A failed common-object allocation has nothing to free.
  FakeRm rm8;
  rm8.fail_at = "alloc 00730000 73";
  NvEvoRmDisplay d8(rm8, chip(0x162), NvEvoRmVersion::R535);
  CHECK(d8.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::BusError && rm8.calls.back() == "alloc 00730000 73");
}

void device_on_rm() {
  // AD102: the display device takes its connectors and EDIDs from RM; the host has no boot state to take over (RM owns the heads).
  const NvEvoChip c = chip(0x192);
  drivertest::FakeNvEvoDisplay fake(c);
  FakeRm rm;
  NvEvoRmDisplay d(rm, c, NvEvoRmVersion::R570);
  CHECK(d.bring_up(NvEvoRmBringUp{}) == NvEvoStatus::Ok);
  std::vector<uint32_t> ring(1024, 0), sync(0x400, 0);
  NvEvoChannelId id;
  CHECK(nv_evo_channel(c, NvEvoChannelKind::Core, 0, id) == NvEvoStatus::Ok);
  NvEvoPushBuffer core(c, fake.bar, fake.time, nv_evo_user_area(c, id), ArrayView<uint32_t>(ring.data(), ring.size()), NvEvoMemory::Vram);
  std::vector<uint8_t> vram(0x1000);
  NvEvoScanoutMemory memory;
  memory.cpu = ByteView(vram.data(), vram.size());
  NvEvoBootState boot;
  NvEvoDisplayDevice dev(fake.time, c, d, d, core, {}, ArrayView<uint32_t>(sync.data(), sync.size()), memory, boot, "NVIDIA AD102");
  CHECK(!dev.initialize() && dev.last_error() == NvEvoDisplayError::NoLitHead);
  CHECK(dev.connector_count() == 2);
  hardware::ConnectorInfo info;
  CHECK(dev.connector_info(0, &info) && info.connected && strcmp(info.name, "DP-1") == 0 && info.type == hardware::ConnectorType::DisplayPort);
  CHECK(dev.connector_info(1, &info) && !info.connected && strcmp(info.name, "VGA-1") == 0);
  uint8_t buf[512];
  CHECK(dev.read_edid(0, ByteView(buf, sizeof(buf))) == 256 && buf[255] == 0x77);
}

}  // namespace

int main() {
  channels();
  ramht();
  bring_up();
  device_on_rm();
  if (g_failed) {
    printf("NvEvoGspTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoGspTest: all passed\n");
  return 0;
}
