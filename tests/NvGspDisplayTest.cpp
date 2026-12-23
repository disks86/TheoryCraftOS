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

// The display through GSP-RM (GspRm.md 12): the static-info and DP-caps decoders of both versions with every truncation and bit flips,
// the display vectors, channel numbers, user areas and classes, the push-buffer and channel parameters of both versions byte by byte, the
// RAMHT (NVIDIA's hash worked by hand, the context word, collisions, wrap, removal inside a probe run, full table, object slots), the
// bring-up as an RPC sequence for both versions with a failure at every step and allocation failure at every index (nothing left behind),
// channels with PUT saved and given back, and every output control of 12.4 with its bytes and the retry protocol.
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include "FakeNvGspRmRig.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspBytes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/GspRm/NvGspDisplayControl.hpp"

using namespace hardware::nv_gsp;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using S = NvGspRpcStatus;
using Kind = NvGspDisplayChannelKind;

constexpr uint32_t kWriteInstMem = 0x20800a49, kStaticInfo = 0x20800a01, kBrightc = 0x20800ac6, kManualDp = 0x731365, kNumHeads = 0x730102,
                   kHeadMask = 0x730287, kSupported535 = 0x730120, kSupported570 = 0x730107, kOrInfo = 0x73028b, kConnector = 0x730250,
                   kDpCaps = 0x731369, kSetNotification = 0x20800301, kPushbuffer = 0x20800a58, kAssignSor = 0x731152, kActive535 = 0x730126,
                   kActive570 = 0x73010c, kConnect535 = 0x730122, kConnect570 = 0x730108, kDfpInfo = 0x731140, kAux = 0x731341, kDpCtrl = 0x731343,
                   kLaneData = 0x731346, kIndexedRates = 0x731377, kStream = 0x731362, kAllocId = 0x73135b, kFreeId = 0x73135c, kEld = 0x731144,
                   kAudioEnable = 0x731150, kDpMute = 0x731359, kHdmiMute = 0x730275, kHdmiEnable = 0x730273, kSinkCaps = 0x730293,
                   kOdPacket = 0x730288, kEdid = 0x730245, kGetBacklight = 0x730291, kSetBacklight = 0x730292;
constexpr NvGspInternal kInternal{0xc1e00002, 0x5d1d0002};

struct ClientRig {
  RmRig rig;
  NvGspRmClient client{rig.rpc};
  explicit ClientRig(NvGspVersion v = NvGspVersion::R535) : rig(v) {
    CHECK(rig.up());
    CHECK(client.create(1, StringView("disp")).ok());
    rig.rm.clear_logs();
  }
};

uint32_t supported_cmd(NvGspVersion v) { return v == NvGspVersion::R535 ? kSupported535 : kSupported570; }

// A board with a DP output (display 0x1 on SOR 0) and a TMDS output (display 0x100 on SOR 1), four heads, windows 0..7.
void serve_display(RmObjectModel& rm, NvGspVersion v) {
  rm.controls[kStaticInfo] = [](Bytes& p) {
    wr32(p, 0x00, 0x1234);   // feHwSysCap
    wr32(p, 0x04, 0xff);     // windowPresentMask
    wr32(p, 0x0c, 4);        // numHeads
  };
  rm.controls[kNumHeads] = [](Bytes& p) { wr32(p, 8, 4); };
  rm.controls[kHeadMask] = [](Bytes& p) { wr32(p, 4, 0xf); };
  rm.controls[supported_cmd(v)] = [](Bytes& p) { wr32(p, 4, 0x101); };
  rm.controls[kOrInfo] = [](Bytes& p) {
    const uint32_t id = rd32(p, 4);
    wr32(p, 0x08, id == 1 ? 0 : 1);   // index
    wr32(p, 0x0c, 2);                 // SOR
    wr32(p, 0x10, id == 1 ? 8 : 1);   // DP_A or SINGLE_TMDS_A
    wr32(p, 0x1c, 0);
    wr32(p, 0x24, id == 1 ? 3 : 4);   // dcbIndex
    p[0x30] = 1;
  };
  rm.controls[kConnector] = [](Bytes& p) {
    const uint32_t id = rd32(p, 4);
    wr32(p, 0x10, 1);
    wr32(p, 0x14, id == 1 ? 0 : 1);
    wr32(p, 0x18, id == 1 ? 0x46 : 0x61);
    wr32(p, 0x1c, 0);
    wr32(p, 0x44, 7);
  };
  rm.controls[kDpCaps] = [v](Bytes& p) {
    wr32(p, 0x08, 4);   // MAX_LINK_RATE 8.10
    wr32(p, 0x0c, 3);
    if (v == NvGspVersion::R535) {
      p[0x14] = 1;      // multistream
      p[0x19] = 1;      // FEC
      p[0x1c] = 1;      // DSC supported
      wr32(p, 0x1c + 0x14, 4);
    } else {
      wr32(p, 0x10, 1);
      p[0x18] = 1;
      p[0x1d] = 1;
      p[0x21] = 1;
      p[0x24] = 1;
      wr32(p, 0x24 + 0x14, 4);
    }
  };
}

// --- decoders

void test_static_info() {
  for (NvGspVersion v : {NvGspVersion::R535, NvGspVersion::R570}) {
    const size_t bytes = v == NvGspVersion::R535 ? 0x1c : 0x24;
    Bytes reply(bytes, 0);
    wr32(reply, 0x00, 0x11);
    wr32(reply, 0x04, 0x3f);
    reply[0x08] = 1;
    wr32(reply, 0x0c, 4);
    if (v == NvGspVersion::R535) {
      reply[0x10] = 1;
      wr32(reply, 0x14, 5);
      wr32(reply, 0x18, 0x2);
    } else {
      wr32(reply, 0x10, 5);
      wr32(reply, 0x14, 0x2);
      wr32(reply, 0x18, 0x8);
      reply[0x1c] = 1;
      reply[0x1d] = 1;
      wr32(reply, 0x20, 40);
    }
    NvGspDisplayStaticInfo info;
    CHECK(nv_gsp_parse_display_static_info(v, ConstByteView(reply.data(), reply.size()), &info));
    CHECK(info.fe_hw_sys_cap == 0x11 && info.window_present_mask == 0x3f && info.fb_remapper && info.num_heads == 4 && info.i2c_port == 5 &&
          info.internal_disp_active_mask == 2);
    if (v == NvGspVersion::R535) {
      CHECK(info.primary_vga && info.embedded_dp_mask == 0 && info.num_disp_channels == 0);
    } else {
      CHECK(!info.primary_vga && info.embedded_dp_mask == 8 && info.external_mux && info.internal_mux && info.num_disp_channels == 40);
    }
    for (size_t n = 0; n < bytes; ++n) CHECK(!nv_gsp_parse_display_static_info(v, ConstByteView(reply.data(), n), &info));
    for (size_t bit = 0; bit < bytes * 8; ++bit) {
      Bytes flipped = reply;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CHECK(nv_gsp_parse_display_static_info(v, ConstByteView(flipped.data(), flipped.size()), &info));   // every value is acceptable
    }
  }
}

void test_dp_caps() {
  CHECK_EQ(nv_gsp_dp_link_bw_of_rate(0), 0);
  CHECK_EQ(nv_gsp_dp_link_bw_of_rate(1), 0x06);
  CHECK_EQ(nv_gsp_dp_link_bw_of_rate(2), 0x0a);
  CHECK_EQ(nv_gsp_dp_link_bw_of_rate(3), 0x14);
  CHECK_EQ(nv_gsp_dp_link_bw_of_rate(4), 0x1e);
  CHECK_EQ(nv_gsp_dp_link_bw_of_rate(5), 0);
  CHECK_EQ(nv_gsp_dp_link_bw_of_rate(0xffffffffu), 0);
  for (NvGspVersion v : {NvGspVersion::R535, NvGspVersion::R570}) {
    const size_t bytes = v == NvGspVersion::R535 ? 0x38 : 0x40;
    const size_t dsc = v == NvGspVersion::R535 ? 0x1c : 0x24;
    Bytes reply(bytes, 0);
    wr32(reply, 0x08, 0xfffffff3);   // only bits 2:0 are the rate
    wr32(reply, 0x0c, 2);
    wr32(reply, 0x10, 5);
    if (v == NvGspVersion::R570) wr32(reply, 0x14, 600000);
    reply[v == NvGspVersion::R535 ? 0x14 : 0x18] = 1;   // multistream
    reply[v == NvGspVersion::R535 ? 0x1a : 0x1e] = 1;   // train phy repeater
    if (v == NvGspVersion::R570) reply[0x20] = 1;       // RG flush
    reply[dsc] = 1;
    wr32(reply, dsc + 0x04, 0xf);
    wr32(reply, dsc + 0x08, 0x20);
    wr32(reply, dsc + 0x0c, 0x30);
    wr32(reply, dsc + 0x10, 5);
    wr32(reply, dsc + 0x14, 8);
    wr32(reply, dsc + 0x18, 12);
    NvGspDpCaps caps;
    CHECK(nv_gsp_parse_dp_caps(v, ConstByteView(reply.data(), reply.size()), &caps));
    CHECK(caps.max_link_rate == 3 && caps.max_link_bw == 0x14 && caps.dp_versions == 2 && caps.uhbr == 5 && caps.multistream &&
          caps.train_phy_repeater && !caps.fec);
    CHECK(caps.dsc.supported && caps.dsc.encoder_color_formats == 0xf && caps.dsc.line_buffer_kb == 0x20 && caps.dsc.rate_buffer_kb == 0x30 &&
          caps.dsc.bpp_precision == 5 && caps.dsc.max_slices == 8 && caps.dsc.line_buffer_bit_depth == 12);
    CHECK(v == NvGspVersion::R535 ? (caps.min_pclk_compressed == 0 && !caps.rg_flush) : (caps.min_pclk_compressed == 600000 && caps.rg_flush));
    for (size_t n = 0; n < bytes; ++n) CHECK(!nv_gsp_parse_dp_caps(v, ConstByteView(reply.data(), n), &caps));
    for (size_t bit = 0; bit < bytes * 8; ++bit) {
      Bytes flipped = reply;
      flipped[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
      CHECK(nv_gsp_parse_dp_caps(v, ConstByteView(flipped.data(), flipped.size()), &caps));
      CHECK(caps.max_link_rate < 8 && (caps.max_link_bw == 0 || caps.max_link_rate != 0));
    }
  }
}

void test_vectors() {
  NvGspIntrTable table;
  table.count = 3;
  table.entries[0] = {0x31, 0, 0x99, 0};   // the GSP (535)
  table.entries[1] = {0x02, 0, 0x81, 0x82};
  table.entries[2] = {0xb0, 0, 0x83, 0};
  NvGspDisplayVectors vectors;
  CHECK(nv_gsp_find_display_vectors(NvGspVersion::R535, NvGspFamily::Ad10x, table, &vectors));
  CHECK(vectors.stall == 0x81 && !vectors.low_latency_valid);
  CHECK(nv_gsp_find_display_vectors(NvGspVersion::R570, NvGspFamily::Gb20x, table, &vectors));
  CHECK(vectors.stall == 0x81 && vectors.low_latency_valid && vectors.low_latency == 0x83);
  CHECK(nv_gsp_find_display_vectors(NvGspVersion::R570, NvGspFamily::Ga10x, table, &vectors) && !vectors.low_latency_valid);
  table.entries[1].engine = 0x05;
  CHECK(!nv_gsp_find_display_vectors(NvGspVersion::R570, NvGspFamily::Gb20x, table, &vectors));
  table.count = 1000;   // a count beyond the table is clamped
  CHECK(!nv_gsp_find_display_vectors(NvGspVersion::R535, NvGspFamily::Tu10x, table, &vectors));
}

// --- 12.3 tables and parameters

void test_channel_tables() {
  uint32_t n = 0;
  uint64_t at = 0;
  CHECK(nv_gsp_display_channel_number(Kind::Core, 0, &n) && n == 0);
  CHECK(!nv_gsp_display_channel_number(Kind::Core, 1, &n));
  CHECK(nv_gsp_display_channel_number(Kind::Window, 0, &n) && n == 1);
  CHECK(nv_gsp_display_channel_number(Kind::Window, 31, &n) && n == 32);
  CHECK(!nv_gsp_display_channel_number(Kind::Window, 32, &n));
  CHECK(nv_gsp_display_channel_number(Kind::WindowImmediate, 0, &n) && n == 33);
  CHECK(nv_gsp_display_channel_number(Kind::WindowImmediate, 5, &n) && n == 38);
  CHECK(nv_gsp_display_channel_number(Kind::Cursor, 0, &n) && n == 73);
  CHECK(nv_gsp_display_channel_number(Kind::Cursor, 7, &n) && n == 80);
  CHECK(!nv_gsp_display_channel_number(Kind::Cursor, 8, &n));
  CHECK(nv_gsp_display_user_area(Kind::Core, 0, &at) && at == 0x680000);
  CHECK(nv_gsp_display_user_area(Kind::Window, 3, &at) && at == 0x693000);
  CHECK(nv_gsp_display_user_area(Kind::WindowImmediate, 3, &at) && at == 0x6b3000);
  // 0x690000 + 0x1000 x (user channel ID - 1): the same addresses.
  CHECK(nv_gsp_display_user_area(Kind::WindowImmediate, 0, &at) && at == 0x690000 + 0x1000ull * (33 - 1));
  CHECK(nv_gsp_display_user_area(Kind::Cursor, 2, &at) && at == 0x6da000);
  CHECK(!nv_gsp_display_user_area(Kind::Cursor, 9, &at));
  // 12.1.
  CHECK(nv_gsp_display_channel_class(NvGspFamily::Tu10x, Kind::Core) == 0xc57d && nv_gsp_display_channel_class(NvGspFamily::Tu11x, Kind::Cursor) == 0xc57a);
  CHECK(nv_gsp_display_channel_class(NvGspFamily::Ga10x, Kind::Window) == 0xc67e && nv_gsp_display_channel_class(NvGspFamily::Ga10x, Kind::WindowImmediate) == 0xc67b);
  CHECK(nv_gsp_display_channel_class(NvGspFamily::Ad10x, Kind::Core) == 0xc77d && nv_gsp_display_channel_class(NvGspFamily::Ad10x, Kind::Window) == 0xc67e);
  CHECK(nv_gsp_display_channel_class(NvGspFamily::Gb20x, Kind::Core) == 0xca7d && nv_gsp_display_channel_class(NvGspFamily::Gb20x, Kind::Cursor) == 0xca7a);
  CHECK(nv_gsp_display_channel_class(NvGspFamily::Gh100, Kind::Core) == 0 && nv_gsp_display_channel_class(NvGspFamily::Ga100, Kind::Window) == 0);
  CHECK(nv_gsp_classes(NvGspFamily::Gb20x).disp_root == 0xca70 && nv_gsp_classes(NvGspFamily::Gb20x).disp_caps == 0xca73);
  CHECK(nv_gsp_classes(NvGspFamily::Ad10x).disp_root == 0xc770 && nv_gsp_classes(NvGspFamily::Ad10x).disp_caps == 0xc373);
}

Bytes copy_of(const ByteBuffer& b) { return Bytes(b.view().data(), b.view().data() + b.view().size()); }

void test_channel_params() {
  DmaArena arena;
  ByteBuffer out(arena);
  // Push buffer, 535: VRAM core channel.
  NvGspPushBuffer pb{NvGspPushBufferAperture::Vidmem, 0x30000000, 0x1000};
  CHECK(nv_gsp_display_pushbuffer_params(NvGspVersion::R535, Kind::Core, 0xc57d, 0, pb, &out));
  Bytes p = copy_of(out);
  CHECK(p.size() == 0x28 && rd32(p, 0) == 2 && rd64(p, 8) == 0x30000000 && rd64(p, 0x10) == 0xfff && rd32(p, 0x18) == 0 && rd32(p, 0x1c) == 0xc57d &&
        rd32(p, 0x20) == 0 && p[0x24] == 1);
  // 570: noncoherent and coherent system memory, window 3.
  pb = {NvGspPushBufferAperture::SysmemNoncoherent, 0x80000000, 0x2000};
  CHECK(nv_gsp_display_pushbuffer_params(NvGspVersion::R570, Kind::Window, 0xc67e, 3, pb, &out));
  p = copy_of(out);
  CHECK(p.size() == 0x38 && rd32(p, 0) == 1 && rd32(p, 0x18) == 0 && rd64(p, 0x10) == 0x1fff && rd32(p, 0x20) == 3 && rd32(p, 0x28) == 2 &&
        rd32(p, 0x2c) == 0 && rd32(p, 0x30) == 1);
  pb.aperture = NvGspPushBufferAperture::SysmemCoherent;
  CHECK(nv_gsp_display_pushbuffer_params(NvGspVersion::R570, Kind::Window, 0xc67e, 3, pb, &out));
  p = copy_of(out);
  CHECK(rd32(p, 0) == 1 && rd32(p, 0x18) == 1 && rd32(p, 0x28) == 3);
  pb.aperture = NvGspPushBufferAperture::Vidmem;
  CHECK(nv_gsp_display_pushbuffer_params(NvGspVersion::R570, Kind::Core, 0xc67d, 0, pb, &out) && rd32(copy_of(out), 0x28) == 1);
  // The cursor: no push buffer, valid 0.
  CHECK(nv_gsp_display_pushbuffer_params(NvGspVersion::R535, Kind::Cursor, 0xc57a, 2, NvGspPushBuffer{}, &out));
  p = copy_of(out);
  CHECK(rd64(p, 8) == 0 && rd64(p, 0x10) == 0 && rd32(p, 0x1c) == 0xc57a && rd32(p, 0x20) == 2 && p[0x24] == 0);
  // Invalid push buffers.
  CHECK(!nv_gsp_display_pushbuffer_params(NvGspVersion::R535, Kind::Core, 0xc57d, 0, NvGspPushBuffer{}, &out) && out.size() == 0);
  CHECK(!nv_gsp_display_pushbuffer_params(NvGspVersion::R535, Kind::Core, 0xc57d, 0, {NvGspPushBufferAperture::Vidmem, 0x1000, 6}, &out));
  CHECK(!nv_gsp_display_pushbuffer_params(NvGspVersion::R535, Kind::Core, 0xc57d, 0, {NvGspPushBufferAperture::Vidmem, 0x1002, 8}, &out));
  // Channel allocation parameters.
  CHECK(nv_gsp_display_channel_params(NvGspVersion::R535, Kind::Core, 0, 0x240, &out));
  p = copy_of(out);
  CHECK(p.size() == 0x20 && rd32(p, 0) == 0 && rd32(p, 0x0c) == 0x240 && rd32(p, 0x18) == 0);
  CHECK(nv_gsp_display_channel_params(NvGspVersion::R570, Kind::WindowImmediate, 5, 0x10, &out));
  p = copy_of(out);
  CHECK(p.size() == 0x28 && rd32(p, 0) == 5 && rd32(p, 0x0c) == 0x10 && rd32(p, 0x1c) == 0 && rd32(p, 0x20) == 1);
  CHECK(nv_gsp_display_channel_params(NvGspVersion::R570, Kind::Cursor, 3, 0x99, &out));
  p = copy_of(out);
  CHECK(p.size() == 0x10 && rd32(p, 0) == 3 && rd32(p, 4) == 0 && rd64(p, 8) == 0);
  ByteBuffer fresh(arena);   // `out` already has room; a new buffer must allocate
  arena.fail_after(0);
  CHECK(!nv_gsp_display_channel_params(NvGspVersion::R535, Kind::Core, 0, 0, &fresh));
  CHECK(!nv_gsp_display_pushbuffer_params(NvGspVersion::R535, Kind::Core, 0xc57d, 0, {NvGspPushBufferAperture::Vidmem, 0, 0x100}, &fresh));
  arena.clear_failures();
}

// --- RAMHT

void test_ramht() {
  // NVIDIA's hash, worked by hand.
  CHECK_EQ(nv_gsp_ramht_hash(0x12345678, 0xc1d00001, 1), 0x20a);
  CHECK_EQ(nv_gsp_ramht_hash(0xc0000001, 0x3f2a5, 0x49), 0x0e0);
  CHECK_EQ(nv_gsp_ramht_hash(0, 0, 0), 0);
  uint32_t context = 0;
  CHECK(nv_gsp_ramht_context(0xc1d00001, 1, 0x2040, &context) && context == 0x02408001);
  CHECK(nv_gsp_ramht_context(0xffffffff, 127, 0xffe0, &context) && context == ((127u << 25) | (0x7ffu << 14) | 0x3fff));
  CHECK(!nv_gsp_ramht_context(1, 128, 0x2000, &context));
  CHECK(!nv_gsp_ramht_context(1, 0, 0x1fe0, &context));
  CHECK(!nv_gsp_ramht_context(1, 0, 0x2010, &context));
  CHECK(!nv_gsp_ramht_context(1, 0, 0x10000, &context));

  std::vector<uint8_t> inst(kDisplayInstanceBytes, 0xee);
  NvGspDisplayRamht short_table(ByteView(inst.data(), 0x8000));
  CHECK(!short_table.valid());
  uint32_t slot = 0, object = 0;
  CHECK(short_table.insert(1, 1, 0, 0x2000) == NvGspDisplayRamht::Status::Invalid && !short_table.allocate_object(&object));
  NvGspDisplayRamht ramht(ByteView(inst.data(), inst.size()));
  CHECK(ramht.valid());
  bool cleared = true;
  for (uint32_t i = 0; i < kRamhtBytes; ++i) cleared &= inst[i] == 0;
  CHECK(cleared && inst[kRamhtBytes] == 0xee);   // the object area is left alone
  const uint32_t client = 0xc1d00001;
  CHECK(ramht.insert(0x12345678, client, 1, 0x2040) == NvGspDisplayRamht::Status::Ok);
  CHECK(rd32(inst, 0x20a * 8) == 0x12345678 && rd32(inst, 0x20a * 8 + 4) == 0x02408001);
  CHECK(ramht.find(0x12345678, client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 0x20a);
  CHECK(ramht.find(0x12345678, client, 2, &slot) == NvGspDisplayRamht::Status::NotFound);
  CHECK(ramht.find(0x12345678, client + 1, 1, &slot) == NvGspDisplayRamht::Status::NotFound);
  CHECK(ramht.insert(0x12345678, client, 1, 0x2060) == NvGspDisplayRamht::Status::Exists);
  CHECK(ramht.insert(0, client, 1, 0x2060) == NvGspDisplayRamht::Status::Invalid);
  CHECK(ramht.insert(5, client, 128, 0x2060) == NvGspDisplayRamht::Status::Invalid);
  // Three handles with the same home slot: they take the next slots in turn.
  std::vector<uint32_t> same;
  for (uint32_t h = 1; same.size() < 3; ++h) {
    if (nv_gsp_ramht_hash(h, client, 1) == 0x3ff) same.push_back(h);   // the last slot: the run wraps to 0
  }
  for (uint32_t h : same) CHECK(ramht.insert(h, client, 1, 0x3000) == NvGspDisplayRamht::Status::Ok);
  CHECK(ramht.find(same[0], client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 0x3ff);
  CHECK(ramht.find(same[1], client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 0);
  CHECK(ramht.find(same[2], client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 1);
  CHECK_EQ(ramht.used(), 4);
  // Removing the first moves the others back, so each is still found from its home.
  CHECK(ramht.remove(same[0], client, 1) == NvGspDisplayRamht::Status::Ok);
  CHECK(ramht.find(same[1], client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 0x3ff);
  CHECK(ramht.find(same[2], client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 0);
  CHECK(rd32(inst, 8) == 0 && rd32(inst, 12) == 0);
  CHECK(ramht.remove(same[0], client, 1) == NvGspDisplayRamht::Status::NotFound);
  // An entry whose home is after the hole stays where it is.
  uint32_t other = 0;
  for (uint32_t h = 1; other == 0; ++h) {
    if (nv_gsp_ramht_hash(h, client, 1) == 1) other = h;
  }
  CHECK(ramht.insert(other, client, 1, 0x3020) == NvGspDisplayRamht::Status::Ok);
  CHECK(ramht.find(other, client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 1);
  CHECK(ramht.remove(same[1], client, 1) == NvGspDisplayRamht::Status::Ok);
  CHECK(ramht.find(same[2], client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 0x3ff);
  CHECK(ramht.find(other, client, 1, &slot) == NvGspDisplayRamht::Status::Ok && slot == 1);
  CHECK(ramht.remove(same[2], client, 1) == NvGspDisplayRamht::Status::Ok && ramht.remove(other, client, 1) == NvGspDisplayRamht::Status::Ok);
  CHECK(ramht.remove(0x12345678, client, 1) == NvGspDisplayRamht::Status::Ok && ramht.used() == 0);
  // Fill the table; every entry is found; one more is refused.
  for (uint32_t h = 1; h <= kRamhtEntries; ++h) CHECK(ramht.insert(h, client, 2, 0x2000) == NvGspDisplayRamht::Status::Ok);
  CHECK(ramht.insert(kRamhtEntries + 1, client, 2, 0x2000) == NvGspDisplayRamht::Status::Full);
  bool all = true;
  for (uint32_t h = 1; h <= kRamhtEntries; ++h) all &= ramht.find(h, client, 2, &slot) == NvGspDisplayRamht::Status::Ok;
  CHECK(all);
  for (uint32_t h = 1; h <= kRamhtEntries; h += 2) CHECK(ramht.remove(h, client, 2) == NvGspDisplayRamht::Status::Ok);
  all = true;
  for (uint32_t h = 2; h <= kRamhtEntries; h += 2) all &= ramht.find(h, client, 2, &slot) == NvGspDisplayRamht::Status::Ok;
  CHECK(all && ramht.used() == kRamhtEntries / 2);
  // Object slots.
  CHECK_EQ(kDisplayObjectSlots, 1792);
  CHECK(ramht.allocate_object(&object) && object == 0x2000);
  CHECK(inst[0x2000] == 0 && inst[0x201f] == 0 && inst[0x2020] == 0xee);
  uint32_t second = 0;
  CHECK(ramht.allocate_object(&second) && second == 0x2020);
  CHECK(ramht.free_object(object) && !ramht.free_object(object));
  CHECK(ramht.allocate_object(&object) && object == 0x2000);
  CHECK(!ramht.free_object(0x2010) && !ramht.free_object(0x1000) && !ramht.free_object(0x10000));
  uint32_t count = 2;
  while (ramht.allocate_object(&object)) ++count;
  CHECK_EQ(count, kDisplayObjectSlots);
  CHECK(object == 0xffe0);
}

// --- bring-up

std::vector<std::string> expected_bring_up(NvGspVersion v, uint32_t root, bool backlight, uint32_t first_event = 0x7e0000) {
  std::vector<std::string> e = {RmObjectModel::hex("control", kWriteInstMem), RmObjectModel::hex("alloc", 0x730000),
                                RmObjectModel::hex("control", kStaticInfo)};
  if (backlight) e.push_back(RmObjectModel::hex("control", kBrightc));
  for (uint32_t c : {kManualDp, kNumHeads, kHeadMask, supported_cmd(v), kOrInfo, kConnector, kDpCaps, kOrInfo, kConnector}) {
    e.push_back(RmObjectModel::hex("control", c));
  }
  e.push_back(RmObjectModel::hex("alloc", first_event));
  e.push_back(RmObjectModel::hex("control", kSetNotification));
  e.push_back(RmObjectModel::hex("alloc", first_event + 1));
  e.push_back(RmObjectModel::hex("control", kSetNotification));
  e.push_back(RmObjectModel::hex("alloc", root << 16));
  return e;
}

void test_bring_up(NvGspVersion v) {
  ClientRig r(v);
  serve_display(r.rig.rm, v);
  FakeGpuMemory mem;
  const NvGspFamily family = v == NvGspVersion::R535 ? NvGspFamily::Tu10x : NvGspFamily::Ad10x;
  const uint32_t root = v == NvGspVersion::R535 ? 0xc570 : 0xc770;
  NvGspDisplay disp(r.client, kInternal, family, mem);
  NvGspDisplayConfig config;
  config.hotplug_cookie = 0x1111;
  config.dp_irq_cookie = 0x2222;
  const NvGspDisplayResult res = disp.bring_up(true, config);
  CHECK(res.ok());
  CHECK(r.rig.rm.order == expected_bring_up(v, root, false));
  CHECK(disp.up() && mem.vram.size() == 1 && mem.vram[0].bytes == 0x10000);
  // Step 1 bytes, on RM's internal subdevice.
  const RmControl* k = r.rig.rm.last_control(kWriteInstMem);
  CHECK(k && k->client == kInternal.client && k->object == kInternal.subdevice && k->params.size() == 0x18);
  if (k) CHECK(rd64(k->params, 0) == disp.instance_address() && rd64(k->params, 8) == 0x10000 && rd32(k->params, 0x10) == 2 && rd32(k->params, 0x14) == 2);
  k = r.rig.rm.last_control(kStaticInfo);
  CHECK(k && k->object == kInternal.subdevice && k->params.size() == (v == NvGspVersion::R535 ? 0x1c : 0x24));
  const RmAlloc* a = r.rig.rm.find_alloc(0x730000);
  CHECK(a && a->parent == r.client.device() && a->class_id == 0x73 && a->params.empty());
  k = r.rig.rm.last_control(kManualDp);
  CHECK(k && k->client == r.client.client() && k->object == 0x730000 && k->params.size() == 4);
  k = r.rig.rm.last_control(kDpCaps);
  CHECK(k && rd32(k->params, 4) == 0 && k->params.size() == (v == NvGspVersion::R535 ? 0x38 : 0x40));   // SOR 0
  a = r.rig.rm.find_alloc(root << 16);
  CHECK(a && a->parent == r.client.device() && a->class_id == root && a->params.empty());
  a = r.rig.rm.find_alloc(0x7e0000);
  CHECK(a && rd32(a->params, 0xc) == (0x04000000u | 1) && rd64(a->params, 0x10) == 0x1111);
  a = r.rig.rm.find_alloc(0x7e0001);
  CHECK(a && rd32(a->params, 0xc) == (0x04000000u | 7) && rd64(a->params, 0x10) == 0x2222);
  CHECK(disp.hotplug_event() == 0x7e0000 && disp.dp_irq_event() == 0x7e0001 && disp.root_handle() == root << 16);
  // What it learnt.
  CHECK(disp.static_info().fe_hw_sys_cap == 0x1234 && disp.static_info().window_present_mask == 0xff && disp.num_heads() == 4 &&
        disp.head_mask() == 0xf && disp.sor_mask() == 0xf && disp.supported_mask() == 0x101 && disp.output_count() == 2 && !disp.rm_backlight());
  const NvGspDisplayOutput* dp = disp.output(1);
  const NvGspDisplayOutput* tmds = disp.output(0x100);
  CHECK(dp && tmds && disp.output(2) == nullptr);
  if (dp && tmds) {
    CHECK(dp->or_info.is_dp() && dp->or_info.index == 0 && dp->or_info.dcb_index == 3 && dp->or_info.lit_by_vbios && dp->has_dp_caps);
    CHECK(dp->dp.max_link_rate == 4 && dp->dp.max_link_bw == 0x1e && dp->dp.multistream && dp->dp.fec && dp->dp.dsc.supported && dp->dp.dsc.max_slices == 4);
    CHECK(dp->connector.count == 1 && dp->connector.entries[0].type == 0x46 && dp->connector.platform == 7);
    CHECK(!tmds->or_info.is_dp() && tmds->or_info.index == 1 && !tmds->has_dp_caps && tmds->connector.entries[0].index == 1);
  }
  // A POST_EVENT for the hotplug object is routed to it.
  NvGspPostEvent event;
  event.client = r.client.client();
  event.event = disp.hotplug_event();
  event.notify_index = 1;
  NvGspRoutedEvent routed;
  CHECK(r.client.route_event(event, &routed) && routed.cookie == 0x1111 && routed.notifier == 1);
  CHECK(disp.bring_up(true, config).failed == NvGspDisplayStep::AlreadyUp);
  // Teardown: root, events, common, VRAM.
  r.rig.rm.clear_logs();
  CHECK(disp.tear_down().ok());
  CHECK(r.rig.rm.order == (std::vector<std::string>{RmObjectModel::hex("free", root << 16), RmObjectModel::hex("free", 0x7e0001),
                                                    RmObjectModel::hex("free", 0x7e0000), RmObjectModel::hex("free", 0x730000)}));
  CHECK(!disp.up() && mem.vram.empty() && mem.errors.empty() && r.client.tracked_objects() == 2);
  CHECK(!r.client.route_event(event, &routed));
  // Again, with a backlight table.
  r.rig.rm.clear_logs();
  const uint8_t table[] = {0x10, 0x20, 0x30, 0x40, 0x50};
  config.backlight_table = ConstByteView(table, sizeof(table));
  CHECK(disp.bring_up(true, config).ok() && disp.rm_backlight());
  CHECK(r.rig.rm.order == expected_bring_up(v, root, true, 0x7e0002));   // event handles are not reused
  CHECK(disp.hotplug_event() == 0x7e0002 && disp.dp_irq_event() == 0x7e0003);
  k = r.rig.rm.last_control(kBrightc);
  CHECK(k && k->object == kInternal.subdevice && k->params.size() == 0x1008 && rd32(k->params, 0) == 0 && (rd32(k->params, 4) & 0xffff) == 5 &&
        memcmp(k->params.data() + 6, table, sizeof(table)) == 0);
  CHECK(disp.tear_down().ok());
  // NV_ERR_NOT_SUPPORTED: no RM backlight, not a failure.
  r.rig.rm.control_status[kBrightc] = 0x56;
  CHECK(disp.bring_up(true, config).ok() && !disp.rm_backlight());
  CHECK(disp.tear_down().ok());
  r.rig.rm.control_status[kBrightc] = 0x1f;
  CHECK(disp.bring_up(true, config).failed == NvGspDisplayStep::Backlight);
  r.rig.rm.control_status.clear();
  // A table too large for the control.
  std::vector<uint8_t> big(4096, 1);
  config.backlight_table = ConstByteView(big.data(), big.size());
  CHECK(disp.bring_up(true, config).ok());   // the largest table RM takes
  k = r.rig.rm.last_control(kBrightc);
  CHECK(k && (rd32(k->params, 4) & 0xffff) == 4096 && k->params[0x1005] == 1);
  CHECK(disp.tear_down().ok());
  big.push_back(1);
  config.backlight_table = ConstByteView(big.data(), big.size());
  CHECK(disp.bring_up(true, config).failed == NvGspDisplayStep::Backlight && mem.vram.empty());
  CHECK(mem.vram.empty() && r.client.tracked_objects() == 2);
}

void test_bring_up_failures() {
  // No display: nothing is sent.
  {
    ClientRig r;
    FakeGpuMemory mem;
    NvGspDisplay fused(r.client, kInternal, NvGspFamily::Ga10x, mem);
    CHECK(fused.bring_up(false, NvGspDisplayConfig{}).failed == NvGspDisplayStep::Unsupported);
    NvGspDisplay compute(r.client, kInternal, NvGspFamily::Gh100, mem);
    CHECK(compute.bring_up(true, NvGspDisplayConfig{}).failed == NvGspDisplayStep::Unsupported);
    CHECK(r.rig.rm.order.empty() && mem.vram.empty());
  }
  struct Case {
    NvGspDisplayStep step;
    std::function<void(RmObjectModel&, FakeGpuMemory&)> arm;
  };
  const std::vector<Case> cases = {
      {NvGspDisplayStep::InstanceMemory, [](RmObjectModel&, FakeGpuMemory& m) { m.fail_vram_after = 0; }},
      {NvGspDisplayStep::WriteInstMem, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kWriteInstMem] = 0x1f; }},
      {NvGspDisplayStep::Common, [](RmObjectModel& rm, FakeGpuMemory&) { rm.alloc_status[0x73] = 0x1f; }},
      {NvGspDisplayStep::StaticInfo, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kStaticInfo] = 0x1f; }},
      {NvGspDisplayStep::ManualDp, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kManualDp] = 0x1f; }},
      {NvGspDisplayStep::NumHeads, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kNumHeads] = 0x1f; }},
      {NvGspDisplayStep::NumHeads, [](RmObjectModel& rm, FakeGpuMemory&) { rm.controls[kNumHeads] = [](Bytes& p) { wr32(p, 8, 9); }; }},
      {NvGspDisplayStep::NumHeads, [](RmObjectModel& rm, FakeGpuMemory&) { rm.controls[kNumHeads] = [](Bytes& p) { wr32(p, 8, 0); }; }},
      {NvGspDisplayStep::HeadMask, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kHeadMask] = 0x1f; }},
      {NvGspDisplayStep::HeadMask, [](RmObjectModel& rm, FakeGpuMemory&) { rm.controls[kHeadMask] = [](Bytes& p) { wr32(p, 4, 0x100); }; }},
      {NvGspDisplayStep::Supported, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kSupported535] = 0x1f; }},
      {NvGspDisplayStep::OrInfo, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kOrInfo] = 0x1f; }},
      {NvGspDisplayStep::Connector, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kConnector] = 0x1f; }},
      {NvGspDisplayStep::Connector, [](RmObjectModel& rm, FakeGpuMemory&) { rm.controls[kConnector] = [](Bytes& p) { wr32(p, 0x10, 5); }; }},
      {NvGspDisplayStep::DpCaps, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kDpCaps] = 0x1f; }},
      {NvGspDisplayStep::Events, [](RmObjectModel& rm, FakeGpuMemory&) { rm.alloc_status[0x7e] = 0x1f; }},
      {NvGspDisplayStep::Events, [](RmObjectModel& rm, FakeGpuMemory&) { rm.control_status[kSetNotification] = 0x1f; }},
      {NvGspDisplayStep::Root, [](RmObjectModel& rm, FakeGpuMemory&) { rm.alloc_status[0xc570] = 0x1f; }},
  };
  for (const Case& c : cases) {
    ClientRig r;
    serve_display(r.rig.rm, NvGspVersion::R535);
    FakeGpuMemory mem;
    NvGspDisplay disp(r.client, kInternal, NvGspFamily::Tu10x, mem);
    c.arm(r.rig.rm, mem);
    const NvGspDisplayResult res = disp.bring_up(true, NvGspDisplayConfig{});
    CHECK(res.failed == c.step);
    if (res.failed != c.step) printf("  expected %s, got %s\n", nv_gsp_display_step_name(c.step), nv_gsp_display_step_name(res.failed));
    CHECK(!res.ok() && !disp.up() && mem.vram.empty() && mem.errors.empty() && r.client.tracked_objects() == 2);
    // A failure on the second display names it.
    if (c.step == NvGspDisplayStep::OrInfo) CHECK(res.display_id == 1);
  }
  // The second display failing: named.
  {
    ClientRig r;
    serve_display(r.rig.rm, NvGspVersion::R535);
    auto inner = r.rig.rm.controls[kOrInfo];
    r.rig.rm.controls[kOrInfo] = [&r, inner](Bytes& p) {
      inner(p);
      if (rd32(p, 4) == 0x100) r.rig.rm.control_status[kOrInfo] = 0x1f;
    };
    FakeGpuMemory mem;
    NvGspDisplay disp(r.client, kInternal, NvGspFamily::Tu10x, mem);
    const NvGspDisplayResult res = disp.bring_up(true, NvGspDisplayConfig{});
    CHECK(res.failed == NvGspDisplayStep::OrInfo && res.display_id == 0x100 && res.rm.status == S::RmInvalid && res.rm.rm_status == 0x1f);
    CHECK(mem.vram.empty() && r.client.tracked_objects() == 2);
  }
  // A refused teardown is reported; the rest is undone, the root and the instance memory stay until a retry.
  {
    ClientRig r;
    serve_display(r.rig.rm, NvGspVersion::R535);
    FakeGpuMemory mem;
    NvGspDisplay disp(r.client, kInternal, NvGspFamily::Tu10x, mem);
    CHECK(disp.bring_up(true, NvGspDisplayConfig{}).ok());
    r.rig.rm.free_status[0xc5700000] = 0x1f;
    const NvGspRmResult down = disp.tear_down();
    CHECK(down.status == S::RmInvalid && down.rm_status == 0x1f && !disp.up());
    CHECK(mem.vram.size() == 1 && r.client.tracks(0xc5700000) && !r.client.tracks(0x730000) && r.client.tracked_objects() == 3);
    CHECK(disp.bring_up(true, NvGspDisplayConfig{}).failed == NvGspDisplayStep::AlreadyUp);
    r.rig.rm.free_status.clear();
    r.rig.rm.clear_logs();
    CHECK(disp.tear_down().ok());
    CHECK(r.rig.rm.order == (std::vector<std::string>{RmObjectModel::hex("free", 0xc5700000)}));
    CHECK(mem.vram.empty() && r.client.tracked_objects() == 2);
    CHECK(disp.bring_up(true, NvGspDisplayConfig{}).ok() && disp.tear_down().ok());
  }
  // The common object refused: the instance memory stays with it.
  {
    ClientRig r;
    serve_display(r.rig.rm, NvGspVersion::R535);
    FakeGpuMemory mem;
    NvGspDisplay disp(r.client, kInternal, NvGspFamily::Tu10x, mem);
    CHECK(disp.bring_up(true, NvGspDisplayConfig{}).ok());
    r.rig.rm.free_status[0x730000] = 0x1f;
    CHECK(disp.tear_down().status == S::RmInvalid && mem.vram.size() == 1 && r.client.tracks(0x730000) && !r.client.tracks(0xc5700000));
    r.rig.rm.free_status.clear();
    CHECK(disp.tear_down().ok() && mem.vram.empty() && r.client.tracked_objects() == 2);
  }
}

void test_bring_up_out_of_memory() {
  for (uint32_t n = 0; n < 80; ++n) {
    ClientRig r(n % 2 == 0 ? NvGspVersion::R535 : NvGspVersion::R570);
    serve_display(r.rig.rm, r.rig.version);
    FakeGpuMemory mem;
    NvGspDisplay disp(r.client, kInternal, NvGspFamily::Ga10x, mem);
    const uint64_t device = r.rig.arena.live_device_allocations();
    const uint8_t table[] = {1, 2, 3};
    NvGspDisplayConfig config;
    config.backlight_table = ConstByteView(table, sizeof(table));
    r.rig.arena.fail_after(n / 2);
    const NvGspDisplayResult res = disp.bring_up(true, config);
    r.rig.arena.clear_failures();
    CHECK(res.ok() || res.rm.status == S::OutOfMemory);
    CHECK(res.ok() == disp.up());
    // The undo ran out of memory too: what RM did not free is still held, the instance memory with it, and a retry finishes the job.
    const bool held = r.client.tracked_objects() > 2;
    CHECK(!held || (!res.ok() && mem.vram.size() == 1 && disp.bring_up(true, config).failed == NvGspDisplayStep::AlreadyUp));
    CHECK(disp.tear_down().ok());
    CHECK(mem.vram.empty() && mem.errors.empty());
    CHECK_EQ(r.client.tracked_objects(), 2);
    CHECK_EQ(r.rig.arena.live_device_allocations(), device);
  }
}

// --- channels

void test_channels(NvGspVersion v) {
  ClientRig r(v);
  serve_display(r.rig.rm, v);
  FakeGpuMemory mem;
  const NvGspFamily family = v == NvGspVersion::R535 ? NvGspFamily::Tu10x : NvGspFamily::Gb20x;
  const uint32_t root = v == NvGspVersion::R535 ? 0xc5700000 : 0xca700000;
  const uint32_t core = v == NvGspVersion::R535 ? 0xc57d : 0xca7d;
  const uint32_t window = v == NvGspVersion::R535 ? 0xc57e : 0xca7e;
  const uint32_t immediate = v == NvGspVersion::R535 ? 0xc57b : 0xca7b;
  const uint32_t cursor = v == NvGspVersion::R535 ? 0xc57a : 0xca7a;
  NvGspDisplay disp(r.client, kInternal, family, mem);
  const NvGspPushBuffer pb{NvGspPushBufferAperture::Vidmem, 0x30000000, 0x1000};
  CHECK(disp.alloc_channel(Kind::Core, 0, pb).status == S::InvalidArgument);   // before bring-up
  CHECK(disp.bring_up(true, NvGspDisplayConfig{}).ok());
  r.rig.rm.clear_logs();
  CHECK(disp.alloc_channel(Kind::Core, 0, pb).ok());
  CHECK(r.rig.rm.order == (std::vector<std::string>{RmObjectModel::hex("control", kPushbuffer), RmObjectModel::hex("alloc", core << 16)}));
  const RmControl* k = r.rig.rm.last_control(kPushbuffer);
  CHECK(k && k->object == kInternal.subdevice && rd32(k->params, 0x1c) == core && rd64(k->params, 8) == 0x30000000 && k->params[0x24] == 1);
  const RmAlloc* a = r.rig.rm.find_alloc(core << 16);
  CHECK(a && a->parent == root && a->class_id == core && rd32(a->params, 0) == 0 && rd32(a->params, 0x0c) == 0);
  if (v == NvGspVersion::R570 && a) CHECK(a->params.size() == 0x28 && rd32(a->params, 0x20) == 1);
  CHECK(disp.channel_allocated(Kind::Core, 0) && disp.alloc_channel(Kind::Core, 0, pb).status == S::InvalidArgument);
  // Free: PUT saved from 0x680000, then given back.
  r.rig.bar0.poke(0x680000, 0x240);
  r.rig.rm.clear_logs();
  CHECK(disp.free_channel(Kind::Core, 0, r.rig.bar0).ok());
  CHECK(r.rig.rm.order == (std::vector<std::string>{RmObjectModel::hex("free", core << 16)}));
  CHECK(!disp.channel_allocated(Kind::Core, 0) && disp.saved_put(Kind::Core, 0) == 0x240);
  CHECK(disp.free_channel(Kind::Core, 0, r.rig.bar0).status == S::InvalidArgument);
  CHECK(disp.alloc_channel(Kind::Core, 0, pb).ok());
  a = r.rig.rm.find_alloc(core << 16);
  CHECK(a && rd32(a->params, 0x0c) == 0x240);
  // A smaller push buffer than the saved PUT: start at 0.
  r.rig.bar0.poke(0x680000, 0x800);
  CHECK(disp.free_channel(Kind::Core, 0, r.rig.bar0).ok() && disp.saved_put(Kind::Core, 0) == 0x800);
  CHECK(disp.alloc_channel(Kind::Core, 0, NvGspPushBuffer{NvGspPushBufferAperture::Vidmem, 0x30000000, 0x400}).ok());
  a = r.rig.rm.find_alloc(core << 16);
  CHECK(a && rd32(a->params, 0x0c) == 0);
  // Window 2 in coherent system memory: PUT at 0x692000.
  CHECK(disp.alloc_channel(Kind::Window, 2, NvGspPushBuffer{NvGspPushBufferAperture::SysmemCoherent, 0x90000000, 0x1000}).ok());
  k = r.rig.rm.last_control(kPushbuffer);
  CHECK(k && rd32(k->params, 0) == 1 && rd32(k->params, 0x18) == 1 && rd32(k->params, 0x20) == 2);
  r.rig.bar0.poke(0x692000, 0x10);
  CHECK(disp.free_channel(Kind::Window, 2, r.rig.bar0).ok() && disp.saved_put(Kind::Window, 2) == 0x10);
  // Window-immediate 1: PUT at 0x6b1000; a misaligned PUT is not kept.
  CHECK(disp.alloc_channel(Kind::WindowImmediate, 1, pb).ok());
  CHECK(r.rig.rm.find_alloc((immediate << 16) | 1) != nullptr);
  r.rig.bar0.poke(0x6b1000, 0x13);
  CHECK(disp.free_channel(Kind::WindowImmediate, 1, r.rig.bar0).ok() && disp.saved_put(Kind::WindowImmediate, 1) == 0);
  // The cursor: PIO parameters, no PUT.
  CHECK(disp.alloc_channel(Kind::Cursor, 3, NvGspPushBuffer{}).ok());
  k = r.rig.rm.last_control(kPushbuffer);
  CHECK(k && k->params[0x24] == 0 && rd32(k->params, 0x1c) == cursor && rd32(k->params, 0x20) == 3);
  a = r.rig.rm.find_alloc((cursor << 16) | 3);
  CHECK(a && a->params.size() == 0x10 && rd32(a->params, 0) == 3);
  const uint64_t reads = r.rig.bar0.read_count(0x6db000);
  CHECK(disp.free_channel(Kind::Cursor, 3, r.rig.bar0).ok() && r.rig.bar0.read_count(0x6db000) == reads);
  // What the hardware does not have.
  CHECK(disp.alloc_channel(Kind::Window, 8, pb).status == S::InvalidArgument);    // windowPresentMask 0xff
  CHECK(disp.alloc_channel(Kind::Cursor, 4, NvGspPushBuffer{}).status == S::InvalidArgument);   // head mask 0xf
  CHECK(disp.alloc_channel(Kind::Window, 40, pb).status == S::InvalidArgument);
  CHECK(disp.alloc_channel(Kind::Window, 1, NvGspPushBuffer{}).status == S::InvalidArgument);
  // RM refusing each step.
  r.rig.rm.control_status[kPushbuffer] = 0x1f;
  CHECK(disp.alloc_channel(Kind::Window, 1, pb).status == S::RmInvalid && !disp.channel_allocated(Kind::Window, 1));
  r.rig.rm.control_status.clear();
  r.rig.rm.alloc_status[window] = 0x1f;
  CHECK(disp.alloc_channel(Kind::Window, 1, pb).status == S::RmInvalid && !disp.channel_allocated(Kind::Window, 1));
  r.rig.rm.alloc_status.clear();
  // A dead device: PUT reads all-ones and is not kept.
  CHECK(disp.alloc_channel(Kind::Window, 1, pb).ok());
  r.rig.rm.free_status[window << 16 | 1] = 0x1f;
  r.rig.bar0.poke(0x691000, 0x20);
  CHECK(disp.free_channel(Kind::Window, 1, r.rig.bar0).status == S::RmInvalid && disp.channel_allocated(Kind::Window, 1));
  r.rig.rm.free_status.clear();
  r.rig.bar0.set_dead(true);
  CHECK(disp.free_channel(Kind::Window, 1, r.rig.bar0).ok() && disp.saved_put(Kind::Window, 1) == 0);
  r.rig.bar0.set_dead(false);
  disp.forget_saved_puts();
  CHECK(disp.saved_put(Kind::Window, 2) == 0);
  // Teardown takes the channels with the root.
  CHECK(disp.tear_down().ok() && !disp.channel_allocated(Kind::Core, 0) && mem.vram.empty());
}

// --- 12.4

struct ControlRig : ClientRig {
  explicit ControlRig(NvGspVersion v = NvGspVersion::R535) : ClientRig(v) {}
  const RmControl* last(uint32_t cmd) { return rig.rm.last_control(cmd); }
};

void test_assign_sor_and_queries(NvGspVersion v) {
  ControlRig r(v);
  r.rig.rm.controls[kAssignSor] = [](Bytes& p) {
    wr32(p, 0x28 + 0 * 8, 0x4);
    wr32(p, 0x28 + 2 * 8, 0x102);
    wr32(p, 0x28 + 2 * 8 + 4, 1);
    p[0x48] = 0x8;
  };
  NvGspSorAssignment sor;
  CHECK(nv_gsp_dfp_assign_sor(r.client, 0x100, 0x1, true, &sor).ok());
  CHECK(sor.sor == 2 && sor.display_masks[0] == 4 && sor.sor_types[2] == 1 && sor.reserved_sor_mask == 8);
  const RmControl* k = r.last(kAssignSor);
  CHECK(k && k->object == 0x730000 && k->params.size() == 0x50 && rd32(k->params, 4) == 0x100 && k->params[8] == 1 && rd32(k->params, 0x4c) == 1);
  CHECK(nv_gsp_dfp_assign_sor(r.client, 0x100, 0, false, &sor).ok() && rd32(r.last(kAssignSor)->params, 0x4c) == 0);
  CHECK(nv_gsp_dfp_assign_sor(r.client, 0x8, 0, false, &sor).status == S::BadReply);   // no SOR carries it
  CHECK(nv_gsp_dfp_assign_sor(r.client, 0x3, 0, false, &sor).status == S::InvalidArgument);
  CHECK(nv_gsp_dfp_assign_sor(r.client, 0, 0, false, &sor).status == S::InvalidArgument);

  const uint32_t active = v == NvGspVersion::R535 ? kActive535 : kActive570;
  const uint32_t connect = v == NvGspVersion::R535 ? kConnect535 : kConnect570;
  r.rig.rm.controls[active] = [](Bytes& p) { wr32(p, 0xc, 0x100); };
  uint32_t id = 0;
  CHECK(nv_gsp_display_get_active(r.client, 2, &id).ok() && id == 0x100 && rd32(r.last(active)->params, 4) == 2);
  CHECK(nv_gsp_display_get_active(r.client, 8, &id).status == S::InvalidArgument);
  r.rig.rm.controls[connect] = [](Bytes& p) { wr32(p, 8, 0xffff0001); };
  uint32_t connected = 0;
  CHECK(nv_gsp_display_connect_state(r.client, 0x101, &connected).ok() && connected == 0x1 && rd32(r.last(connect)->params, 8) == 0x101);
  CHECK(nv_gsp_display_connect_state(r.client, 0, &connected).status == S::InvalidArgument);

  // DFP info: DP, quad lanes, 8.10, two repeaters, eDP.
  r.rig.rm.controls[kDfpInfo] = [](Bytes& p) {
    wr32(p, 8, 3 | (3u << 3) | (1u << 8) | (1u << 15) | (4u << 17) | (2u << 26));
    wr32(p, 0xc, 0x7);
  };
  NvGspDfpInfo info;
  CHECK(nv_gsp_dfp_get_info(r.client, 1, &info).ok());
  CHECK(info.signal == 3 && info.lanes == 3 && info.hdmi_capable && info.embedded_dp && info.link_bw == 4 && info.phy_repeaters == 2);
  CHECK(v == NvGspVersion::R535 ? (info.flags2 == 7 && info.uhbr_supported == 0) : (info.uhbr_supported == 7 && info.flags2 == 0));
  r.rig.rm.control_status[kDfpInfo] = 0x1f;
  CHECK(nv_gsp_dfp_get_info(r.client, 1, &info).status == S::RmInvalid);
}

void test_aux() {
  ControlRig r;
  // A native read of 4 bytes.
  r.rig.rm.controls[kAux] = [](Bytes& p) {
    for (int i = 0; i < 4; ++i) p[0x14 + i] = static_cast<uint8_t>(0xa0 + i);
    wr32(p, 0x28, 0);
    wr32(p, 0x24, 4);
  };
  uint8_t data[4] = {};
  NvGspAuxTransfer t;
  t.display_id = 1;
  t.cmd = (1u << 3) | 1;   // AUX read
  t.addr = 0x100;
  t.data = ByteView(data, sizeof(data));
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).ok());
  CHECK(data[0] == 0xa0 && data[3] == 0xa3 && t.reply_type == 0 && t.reply_size == 4 && t.attempts == 1);
  const RmControl* k = r.last(kAux);
  CHECK(k && k->params.size() == 0x30 && rd32(k->params, 4) == 1 && k->params[8] == 0 && rd32(k->params, 0xc) == 9 && rd32(k->params, 0x10) == 0x100 &&
        rd32(k->params, 0x24) == 3);
  // A write carries its data.
  uint8_t out[2] = {0x55, 0x66};
  t.cmd = (1u << 3) | 0;
  t.data = ByteView(out, sizeof(out));
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).ok());
  k = r.last(kAux);
  CHECK(k && k->params[0x14] == 0x55 && k->params[0x15] == 0x66 && rd32(k->params, 0x24) == 1);
  // Address only: a write without MOT, size 0.
  t.cmd = (0u << 3) | (1u << 2) | 1;   // I2C read with MOT
  t.data = ByteView();
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).ok());
  k = r.last(kAux);
  CHECK(k && k->params[8] == 1 && rd32(k->params, 0xc) == 0 && rd32(k->params, 0x24) == 0);
  // Too long, or several displays.
  uint8_t big[17] = {};
  t.data = ByteView(big, sizeof(big));
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).status == S::InvalidArgument);
  t.data = ByteView(data, 1);
  t.display_id = 3;
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).status == S::InvalidArgument);
  t.display_id = 1;
  // RM busy with a retry time twice, then success: three attempts, the waits taken.
  uint32_t calls = 0;
  r.rig.rm.controls[kAux] = [&](Bytes& p) {
    ++calls;
    if (calls < 3) {
      wr32(p, 0x2c, 5);
      r.rig.rm.control_status[kAux] = 0x55;
    } else {
      r.rig.rm.control_status.erase(kAux);
      p[0x14] = 0x42;
    }
  };
  const uint64_t before = r.rig.time.now_us();
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).ok());
  CHECK(t.attempts == 3 && data[0] == 0x42 && r.rig.time.now_us() - before >= 10000);
  // Busy every time: three attempts, then busy is returned.
  calls = 0;
  r.rig.rm.controls[kAux] = [&](Bytes& p) {
    ++calls;
    wr32(p, 0x2c, 1);
    r.rig.rm.control_status[kAux] = 0x55;
  };
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).status == S::Busy && t.attempts == 3 && calls == 3);
  // Busy without a retry time: not retried.
  calls = 0;
  r.rig.rm.controls[kAux] = [&](Bytes&) {
    ++calls;
    r.rig.rm.control_status[kAux] = 0x55;
  };
  CHECK(nv_gsp_dp_aux(r.client, r.rig.time, &t).status == S::Busy && t.attempts == 1 && calls == 1);
}

void test_link_training() {
  NvGspLinkTraining t;
  t.display_id = 1;
  t.lanes = 4;
  t.link_bw = 0x14;
  t.phy_repeaters = 2;
  t.enhanced_framing = true;
  t.post_lt_adjust = true;
  // SET_LANE_COUNT 0, SET_LINK_BW 1, SET_ENHANCED_FRAMING 7, TRAIN_PHY_REPEATER 13; POST_LT_ADJ_REQ_GRANTED 10 on the sink only.
  CHECK_EQ(nv_gsp_dp_train_cmd(t, 2), (1u << 0) | (1u << 1) | (1u << 7) | (1u << 13));
  CHECK_EQ(nv_gsp_dp_train_cmd(t, 0), (1u << 0) | (1u << 1) | (1u << 7) | (1u << 10) | (1u << 13));
  t.mst = true;
  CHECK_EQ(nv_gsp_dp_train_cmd(t, 1), (1u << 0) | (1u << 1) | (1u << 4) | (1u << 7) | (1u << 13));
  // Lane count 4:0, link BW 15:8, enhanced framing 18, target 22:19.
  CHECK_EQ(nv_gsp_dp_train_data(t, 2), 4u | (0x14u << 8) | (1u << 18) | (2u << 19));
  CHECK_EQ(nv_gsp_dp_train_data(t, 0), 4u | (0x14u << 8) | (1u << 18));
  t.mst = false;
  ControlRig r;
  std::vector<uint32_t> targets;
  r.rig.rm.controls[kDpCtrl] = [&](Bytes& p) { targets.push_back((rd32(p, 0xc) >> 19) & 0xf); };
  NvGspLinkTrainingResult res = nv_gsp_dp_train(r.client, r.rig.time, t);
  CHECK(res.ok() && targets == (std::vector<uint32_t>{2, 1, 0}));
  const RmControl* k = r.last(kDpCtrl);
  CHECK(k && k->params.size() == 0x1c && rd32(k->params, 4) == 1 && rd32(k->params, 8) == nv_gsp_dp_train_cmd(t, 0) &&
        rd32(k->params, 0xc) == nv_gsp_dp_train_data(t, 0) && rd32(k->params, 0x14) == 0);
  // The repeater 1 fails with `err`: the sink is not trained.
  targets.clear();
  r.rig.rm.controls[kDpCtrl] = [&](Bytes& p) {
    const uint32_t target = (rd32(p, 0xc) >> 19) & 0xf;
    targets.push_back(target);
    if (target == 1) wr32(p, 0x10, 0x4);
  };
  res = nv_gsp_dp_train(r.client, r.rig.time, t);
  CHECK(!res.ok() && res.rm.ok() && res.err == 4 && res.failed_target == 1 && targets == (std::vector<uint32_t>{2, 1}));
  // Busy with a wait, then fine.
  targets.clear();
  uint32_t calls = 0;
  r.rig.rm.controls[kDpCtrl] = [&](Bytes& p) {
    ++calls;
    if (calls == 1) {
      wr32(p, 0x14, 2);
      r.rig.rm.control_status[kDpCtrl] = 0x55;
    } else {
      r.rig.rm.control_status.erase(kDpCtrl);
    }
  };
  t.phy_repeaters = 0;
  CHECK(nv_gsp_dp_train(r.client, r.rig.time, t).ok() && calls == 2);
  r.rig.rm.controls.erase(kDpCtrl);
  r.rig.rm.control_status[kDpCtrl] = 0x1f;
  res = nv_gsp_dp_train(r.client, r.rig.time, t);
  CHECK(res.rm.status == S::RmInvalid && res.failed_target == 0);
  r.rig.rm.control_status.clear();
  // Bad requests.
  NvGspLinkTraining bad = t;
  bad.lanes = 3;
  CHECK(nv_gsp_dp_train(r.client, r.rig.time, bad).rm.status == S::InvalidArgument);
  bad = t;
  bad.link_bw = 0;
  CHECK(nv_gsp_dp_train(r.client, r.rig.time, bad).rm.status == S::InvalidArgument);
  bad = t;
  bad.phy_repeaters = 9;
  CHECK(nv_gsp_dp_train(r.client, r.rig.time, bad).rm.status == S::InvalidArgument);
}

void test_dp_controls(NvGspVersion v) {
  ControlRig r(v);
  // Lane data.
  const NvGspLaneLevel lanes[] = {{0, 1}, {1, 2}, {2, 3}, {3, 0}};
  CHECK(nv_gsp_dp_set_lane_data(r.client, 4, ArrayView<const NvGspLaneLevel>(lanes, 4)).ok());
  const RmControl* k = r.last(kLaneData);
  CHECK(k && k->params.size() == 0x2c && rd32(k->params, 4) == 4 && rd32(k->params, 8) == 4 && rd32(k->params, 0xc) == (0u | (1u << 2)) &&
        rd32(k->params, 0x10) == (1u | (2u << 2)) && rd32(k->params, 0x14) == (2u | (3u << 2)) && rd32(k->params, 0x18) == 3 && rd32(k->params, 0x1c) == 0);
  const NvGspLaneLevel bad_lane[] = {{4, 0}};
  CHECK(nv_gsp_dp_set_lane_data(r.client, 4, ArrayView<const NvGspLaneLevel>(bad_lane, 1)).status == S::InvalidArgument);
  CHECK(nv_gsp_dp_set_lane_data(r.client, 4, ArrayView<const NvGspLaneLevel>()).status == S::InvalidArgument);
  // Indexed link rates: 2.16 Gbps = 21600 x 10 kHz -> 1080.
  r.rig.rm.controls[kIndexedRates] = [v](Bytes& p) {
    if (v == NvGspVersion::R535) {
      p[0x18] = 0x08;
      p[0x19] = 0x0a;
      p[0x20] = 2;
    } else {
      wr32(p, 0x18, 0x0a0008);
      p[0x28] = 2;
    }
  };
  const uint32_t rates[] = {21600, 27000, 32400};
  uint16_t bw[8] = {};
  uint32_t count = 0;
  CHECK(nv_gsp_dp_indexed_link_rates(r.client, 2, ArrayView<const uint32_t>(rates, 3), bw, &count).ok());
  k = r.last(kIndexedRates);
  CHECK(k && k->params.size() == (v == NvGspVersion::R535 ? 0x24u : 0x2cu) && rd32(k->params, 4) == 2 && (rd32(k->params, 8) & 0xffff) == 1080 &&
        (rd32(k->params, 8) >> 16) == 1350 && (rd32(k->params, 0xc) & 0xffff) == 1620);
  CHECK(count == 2 && bw[0] == 8 && bw[1] == 0x0a);
  r.rig.rm.controls[kIndexedRates] = [v](Bytes& p) { p[v == NvGspVersion::R535 ? 0x20 : 0x28] = 9; };
  CHECK(nv_gsp_dp_indexed_link_rates(r.client, 2, ArrayView<const uint32_t>(rates, 3), bw, &count).status == S::BadReply);
  const uint32_t huge[] = {20000000};
  CHECK(nv_gsp_dp_indexed_link_rates(r.client, 2, ArrayView<const uint32_t>(huge, 1), nullptr, nullptr).status == S::InvalidArgument);
  // Stream configuration, SST then MST.
  NvGspStreamConfig sst;
  sst.head = 1;
  sst.sor = 2;
  sst.dp_link = 0;
  sst.enhanced_framing = true;
  sst.watermark = 0x1a;
  sst.actual_pclk_hz = 148500000;
  sst.link_clk_hz = 270000000;
  CHECK(nv_gsp_dp_config_stream(r.client, sst).ok());
  k = r.last(kStream);
  CHECK(k && k->params.size() == (v == NvGspVersion::R535 ? 0x74u : 0x54u) && rd32(k->params, 4) == 1 && rd32(k->params, 8) == 2 && k->params[0x11] == 0 &&
        k->params[0x44] == 1 && rd32(k->params, 0x48) == 64 && rd32(k->params, 0x4c) == 0x1a);
  if (k && v == NvGspVersion::R535) CHECK(rd32(k->params, 0x50) == 148500000 && rd32(k->params, 0x54) == 270000000);
  NvGspStreamConfig mst;
  mst.mst = true;
  mst.slot_start = 1;
  mst.slot_end = 20;
  mst.pbn = 1234;
  mst.timeslice = 19;
  mst.send_act = true;
  CHECK(nv_gsp_dp_config_stream(r.client, mst).ok());
  k = r.last(kStream);
  CHECK(k && k->params[0x11] == 1 && rd32(k->params, 0x28) == 1 && rd32(k->params, 0x2c) == 20 && rd32(k->params, 0x30) == 1234 &&
        rd32(k->params, 0x34) == 19 && k->params[0x38] == 1 && rd32(k->params, 0x48) == 0);
  mst.slot_end = 0;
  CHECK(nv_gsp_dp_config_stream(r.client, mst).status == S::InvalidArgument);
  sst.sor = 4;
  CHECK(nv_gsp_dp_config_stream(r.client, sst).status == S::InvalidArgument);
  // MST display IDs.
  r.rig.rm.controls[kAllocId] = [](Bytes& p) { wr32(p, 0x10, 0x10000); };
  uint32_t assigned = 0;
  CHECK(nv_gsp_dp_allocate_display_id(r.client, 1, 0, &assigned).ok() && assigned == 0x10000);
  k = r.last(kAllocId);
  CHECK(k && rd32(k->params, 4) == 1 && rd32(k->params, 8) == 0);
  r.rig.rm.controls[kAllocId] = [](Bytes& p) { wr32(p, 0x10, 0x3); };
  CHECK(nv_gsp_dp_allocate_display_id(r.client, 1, 0, &assigned).status == S::BadReply);
  CHECK(nv_gsp_dp_free_display_id(r.client, 0x10000).ok() && rd32(r.last(kFreeId)->params, 4) == 0x10000);
  CHECK(nv_gsp_dp_free_display_id(r.client, 0).status == S::InvalidArgument);
}

void test_audio_hdmi_edid_backlight(NvGspVersion v) {
  ControlRig r(v);
  const uint8_t eld[20] = {0x10, 0, 0x08, 0};
  NvGspEld e;
  e.display_id = 0x100;
  e.eld = ConstByteView(eld, sizeof(eld));
  e.max_freq = 192000;
  e.present = true;
  e.eld_valid = true;
  e.device_entry = 1;
  CHECK(nv_gsp_dfp_set_eld(r.client, e).ok());
  const RmControl* k = r.last(kEld);
  CHECK(k && k->params.size() == 0x78 && rd32(k->params, 4) == 0x100 && rd32(k->params, 8) == 20 && k->params[0xc] == 0x10 && k->params[0xe] == 8 &&
        rd32(k->params, 0x6c) == 192000 && rd32(k->params, 0x70) == 3 && rd32(k->params, 0x74) == 1);
  uint8_t long_eld[97] = {};
  e.eld = ConstByteView(long_eld, sizeof(long_eld));
  CHECK(nv_gsp_dfp_set_eld(r.client, e).status == S::InvalidArgument);
  CHECK(nv_gsp_dfp_set_audio_enable(r.client, 0x100, true).ok() && r.last(kAudioEnable)->params[8] == 1);
  CHECK(nv_gsp_dp_set_audio_mute(r.client, 0x1, true).ok() && rd32(r.last(kDpMute)->params, 8) == 1);
  CHECK(nv_gsp_hdmi_set_audio_mute(r.client, 0x100, false).ok() && r.last(kHdmiMute)->params[8] == 0 && rd32(r.last(kHdmiMute)->params, 4) == 0x100);
  CHECK(nv_gsp_hdmi_enable(r.client, 0x100, true).ok() && r.last(kHdmiEnable)->params[8] == 1);
  CHECK(nv_gsp_hdmi_set_sink_caps(r.client, 0x100, 0x7).ok() && rd32(r.last(kSinkCaps)->params, 8) == 7);
  // The OD packet.
  uint8_t packet[10];
  nv_gsp_hdmi_od_packet(true, ByteView(packet, sizeof(packet)));
  CHECK(packet[0] == 0x03 && packet[1] == 0 && packet[3] == 0x10 && packet[9] == 0);
  nv_gsp_hdmi_od_packet(false, ByteView(packet, sizeof(packet)));
  CHECK(packet[3] == 0x01);
  CHECK(nv_gsp_hdmi_set_od_packet(r.client, 0x100, true).ok());
  k = r.last(kOdPacket);
  CHECK(k && k->params.size() == 0x3c && rd32(k->params, 8) == 1 && rd32(k->params, 0xc) == 10 && k->params[0x15] == 3 && k->params[0x18] == 0x10 &&
        k->params[0x1f] == 0);
  CHECK(nv_gsp_hdmi_set_od_packet(r.client, 0x100, false).ok() && r.last(kOdPacket)->params[0x18] == 0x01);
  // EDID.
  r.rig.rm.controls[kEdid] = [](Bytes& p) {
    wr32(p, 8, 256);
    for (int i = 0; i < 256; ++i) p[0x10 + i] = static_cast<uint8_t>(i);
  };
  ByteBuffer edid(r.rig.arena);
  CHECK(nv_gsp_display_get_edid(r.client, 0x100, &edid).ok() && edid.size() == 256 && edid.view()[255] == 255 && edid.view()[0] == 0);
  k = r.last(kEdid);
  CHECK(k && k->params.size() == 0x810 && rd32(k->params, 4) == 0x100 && rd32(k->params, 8) == 2048);
  r.rig.rm.controls[kEdid] = [](Bytes& p) { wr32(p, 8, 2049); };
  CHECK(nv_gsp_display_get_edid(r.client, 0x100, &edid).status == S::BadReply && edid.size() == 0);
  r.rig.arena.fail_after(0);
  CHECK(nv_gsp_display_get_edid(r.client, 0x100, &edid).status == S::OutOfMemory);
  r.rig.arena.clear_failures();
  // Backlight.
  r.rig.rm.controls[kGetBacklight] = [](Bytes& p) { wr32(p, 8, 77); };
  uint32_t level = 0;
  CHECK(nv_gsp_backlight_get(r.client, 0x1, &level).ok() && level == 77);
  CHECK(r.last(kGetBacklight)->params[0xd] == (v == NvGspVersion::R570 ? 1 : 0));
  CHECK(nv_gsp_backlight_set(r.client, 0x1, 40).ok() && rd32(r.last(kSetBacklight)->params, 8) == 40);
  CHECK(r.last(kSetBacklight)->params[0xd] == (v == NvGspVersion::R570 ? 1 : 0));
  CHECK((nv_gsp_backlight_set(r.client, 0x1, 101).status == S::InvalidArgument) == (v == NvGspVersion::R570));
  r.rig.rm.control_status[kSetBacklight] = 0x56;
  const NvGspRmResult refused = nv_gsp_backlight_set(r.client, 0x1, 50);
  CHECK(refused.status == S::RmInvalid && refused.rm_status == 0x56);
}

void test_controls_out_of_memory() {
  for (uint32_t n = 0; n < 6; ++n) {
    ControlRig r;
    const uint64_t device = r.rig.arena.live_device_allocations();
    r.rig.arena.fail_after(n);
    NvGspDfpInfo info;
    const NvGspRmResult a = nv_gsp_dfp_get_info(r.client, 1, &info);
    ByteBuffer edid(r.rig.arena);
    const NvGspRmResult b = nv_gsp_display_get_edid(r.client, 1, &edid);
    r.rig.arena.clear_failures();
    CHECK(a.ok() || a.status == S::OutOfMemory);
    CHECK(b.ok() || b.status == S::OutOfMemory);
    CHECK_EQ(r.rig.arena.live_device_allocations(), device);
  }
}

}  // namespace

int main() {
  test_static_info();
  test_dp_caps();
  test_vectors();
  test_channel_tables();
  test_channel_params();
  test_ramht();
  test_bring_up(NvGspVersion::R535);
  test_bring_up(NvGspVersion::R570);
  test_bring_up_failures();
  test_bring_up_out_of_memory();
  test_channels(NvGspVersion::R535);
  test_channels(NvGspVersion::R570);
  test_assign_sor_and_queries(NvGspVersion::R535);
  test_assign_sor_and_queries(NvGspVersion::R570);
  test_aux();
  test_link_training();
  test_dp_controls(NvGspVersion::R535);
  test_dp_controls(NvGspVersion::R570);
  test_audio_hdmi_edid_backlight(NvGspVersion::R535);
  test_audio_hdmi_edid_backlight(NvGspVersion::R570);
  test_controls_out_of_memory();
  if (g_failed == 0) printf("NvGspDisplayTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
