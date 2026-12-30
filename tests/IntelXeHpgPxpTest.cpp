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

// Host test of docs/Hardware/Intel/XeHPG.md 13.2 (IntelXeHpgPxp.cpp, item K2a): the KCR register values, the event decoding, every
// dword of the session-selection and termination commands worked out by hand from the steps and the command tables, the refusals, a
// writer too short at every length (nothing written), the GSC PXP messages byte by byte, and the reply parser with every truncation
// and every single-bit flip of a valid reply.
#include <stdio.h>
#include <string.h>
#define XEHPG_TEST_RIG
#include "FakeIntelXeHpgGt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPxp.hpp"

using namespace hardware::intel_xehpg;
using hardware::intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

XeHpgIdentity dg2() {
  XeHpgIdentity id;
  if (identify(0x56A0, 8, nullptr, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

XeHpgIdentity mtl() {
  drivertest::FakeDriverTime time;
  xehpgtest::FakeXeHpgBar0 bar0(time);
  bar0.configure_mtl();
  XeHpgIdentity id;
  if (identify(0x7D55, 0, &bar0.regs, &id) != XeHpgStatus::Ok) printf("identify failed\n");
  return id;
}

uint32_t le32_at(const uint8_t* p) { return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24); }
void put_le32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

void test_registers() {
  CHECK(kPxpKcrInit == 0x3860f0 && kPxpKcrSip == 0x386260 && kPxpKcrGlobalTerminate == 0x3860f8);
  CHECK(kPxpCryptoIntrEnable == 0x190040 && kPxpCryptoIntrMask == 0x1900f0);
  CHECK(pxp_kcr_init_value(true) == 0x40004000u);
  CHECK(pxp_kcr_init_value(false) == 0x40000000u);
  // (0xe) << 16 into the enable's upper half, the complement into the mask; the lower halves kept.
  CHECK(pxp_interrupt_enable_value(0x12345678u, true) == 0x000e5678u);
  CHECK(pxp_interrupt_enable_value(0xffff5678u, false) == 0x00005678u);
  CHECK(pxp_interrupt_mask_value(0x00001234u, true) == 0xfff11234u);
  CHECK(pxp_interrupt_mask_value(0x00001234u, false) == 0xffff1234u);
  CHECK(pxp_session_in_play(1u << 15, 15) && !pxp_session_in_play(1u << 15, 14) && !pxp_session_in_play(0xffffffffu, 32));

  PxpEvents e = decode_pxp_events(0x0002);
  CHECK(e.terminated && !e.app_terminated && !e.reset_complete && e.unknown == 0);
  e = decode_pxp_events(0x000c);
  CHECK(!e.terminated && e.app_terminated && e.reset_complete && e.unknown == 0);
  e = decode_pxp_events(0x8011);
  CHECK(!e.terminated && !e.app_terminated && !e.reset_complete && e.unknown == 0x8011);
}

// Steps 1 to 7 by hand: MFX_WAIT = 0x68000000 (type 3, subtype 1) | bit 9 | bit 8; MI_FLUSH_DW opcode 0x26 << 23 with DWord Length 2;
// MI_SET_APPID opcode 0x0e << 23; CRYPTO_KEY_EXCHANGE type 3, subtype 2, opcode 6, sub-opcode 9.
constexpr uint32_t kWait = 0x68000300u;
constexpr uint32_t kFlush = 0x13000002u;
constexpr uint32_t kExpected[] = {
    kWait, 0,
    kFlush, 0, 0, 0,
    0x07000000u | 15u, 0,
    kWait, 0,
    kFlush | (1u << 22) | (1u << 21) | (1u << 14), 0x104u, 0, 0,
    kWait, 0,
    0x76090000u, 0,
    kWait, 0,
};
static_assert(sizeof(kExpected) / 4 == kPxpTerminationDwords, "termination length");

void test_commands() {
  const XeHpgIdentity m = mtl();
  uint32_t space[256] = {};
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    CHECK(emit_pxp_session_selection(m, w, 15, false) == XeHpgStatus::Ok);
    CHECK(w.ok());
    CHECK(memcmp(space, kExpected, kPxpSelectionDwords * 4) == 0);
    CHECK(space[kPxpSelectionDwords] == 0);
  }
  memset(space, 0, sizeof(space));
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    CHECK(emit_pxp_session_selection(m, w, 15, true) == XeHpgStatus::Ok);
    CHECK(memcmp(space, kExpected, sizeof(kExpected)) == 0);
  }
  // Refusals: DG2 has no PXP, a session KCR_SIP has no bit for.
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    CHECK(emit_pxp_session_selection(dg2(), w, 15, true) == XeHpgStatus::Unsupported);
    CHECK(emit_pxp_session_selection(XeHpgIdentity{}, w, 15, true) == XeHpgStatus::Unsupported);
    CHECK(emit_pxp_session_selection(m, w, 32, true) == XeHpgStatus::BadArgument);
    CHECK(w.ok());
  }
  // A writer too short at every length: nothing written, NoSpace.
  for (uint32_t room = 0; room < kPxpTerminationDwords; ++room) {
    uint32_t small[kPxpTerminationDwords] = {};
    for (uint32_t& d : small) d = 0xdeadbeefu;
    IntelMemCommandWriter w(ArrayView<uint32_t>(small, room));
    CHECK(emit_pxp_session_selection(m, w, 3, true) == XeHpgStatus::NoSpace);
    bool untouched = true;
    for (uint32_t d : small) untouched = untouched && d == 0xdeadbeefu;
    CHECK(untouched);
  }

  // A batch of two sessions, then MI_BATCH_BUFFER_END.
  memset(space, 0, sizeof(space));
  const uint32_t two[2] = {15, 2};
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    CHECK(emit_pxp_termination_batch(m, w, ArrayView<const uint32_t>(two, 2)) == XeHpgStatus::Ok);
    CHECK(memcmp(space, kExpected, sizeof(kExpected)) == 0);
    uint32_t second[kPxpTerminationDwords];
    memcpy(second, kExpected, sizeof(second));
    second[6] = 0x07000002u;
    CHECK(memcmp(space + kPxpTerminationDwords, second, sizeof(second)) == 0);
    CHECK(space[2 * kPxpTerminationDwords] == 0x05000000u);
    CHECK(pxp_termination_batch_dwords(2) == 2 * kPxpTerminationDwords + 1);
  }
  {
    IntelMemCommandWriter w(ArrayView<uint32_t>(space, 256));
    const uint32_t dup[2] = {4, 4}, high[1] = {40};
    CHECK(emit_pxp_termination_batch(m, w, ArrayView<const uint32_t>()) == XeHpgStatus::BadArgument);
    CHECK(emit_pxp_termination_batch(m, w, ArrayView<const uint32_t>(dup, 2)) == XeHpgStatus::BadArgument);
    CHECK(emit_pxp_termination_batch(m, w, ArrayView<const uint32_t>(high, 1)) == XeHpgStatus::BadArgument);
    CHECK(emit_pxp_termination_batch(dg2(), w, ArrayView<const uint32_t>(two, 2)) == XeHpgStatus::Unsupported);
  }
  for (uint32_t room = 0; room <= 2 * kPxpTerminationDwords; ++room) {
    uint32_t small[2 * kPxpTerminationDwords + 1];
    for (uint32_t& d : small) d = 0xdeadbeefu;
    IntelMemCommandWriter w(ArrayView<uint32_t>(small, room));
    CHECK(emit_pxp_termination_batch(m, w, ArrayView<const uint32_t>(two, 2)) == XeHpgStatus::NoSpace);
    bool untouched = true;
    for (uint32_t d : small) untouched = untouched && d == 0xdeadbeefu;
    CHECK(untouched);
  }
}

void test_messages() {
  uint8_t buffer[128];
  memset(buffer, 0xaa, sizeof(buffer));
  uint32_t bytes = 0;
  PxpInitSession init;
  CHECK(build_pxp_init_session(init, ByteView(buffer, sizeof(buffer)), &bytes) == XeHpgStatus::Ok);
  CHECK(bytes == 76);
  CHECK(le32_at(buffer) == 0x00040003u);            // API 4.3
  CHECK(le32_at(buffer + 4) == 0x36u);              // INIT_SESSION
  CHECK(le32_at(buffer + 8) == (1u | (15u << 2)));  // valid, hardware DRM, session 15
  CHECK(le32_at(buffer + 12) == 60u);               // payload without the header
  CHECK(le32_at(buffer + 16) == 2u);                // arbitrary-session mode
  CHECK(le32_at(buffer + 20) == 0u && le32_at(buffer + 24) == 0u);
  bool zero = true;
  for (uint32_t i = 28; i < 76; ++i) zero = zero && buffer[i] == 0;
  CHECK(zero);
  CHECK(buffer[76] == 0xaa);

  init.session = 3;
  init.type = PxpAppType::Arbitrary;
  init.sub_session = 7;
  init.init_flags = 0x11;
  CHECK(build_pxp_init_session(init, ByteView(buffer, sizeof(buffer)), &bytes) == XeHpgStatus::Ok);
  CHECK(le32_at(buffer + 8) == (1u | 2u | (3u << 2)) && le32_at(buffer + 20) == 7u && le32_at(buffer + 24) == 0x11u);
  init.session = 32;
  CHECK(build_pxp_init_session(init, ByteView(buffer, sizeof(buffer)), &bytes) == XeHpgStatus::BadArgument);
  init.session = 3;
  init.protection_mode = 1;
  CHECK(build_pxp_init_session(init, ByteView(buffer, sizeof(buffer)), &bytes) == XeHpgStatus::BadArgument);
  init.protection_mode = 2;
  memset(buffer, 0xaa, sizeof(buffer));
  CHECK(build_pxp_init_session(init, ByteView(buffer, 75), &bytes) == XeHpgStatus::NoSpace);
  CHECK(buffer[0] == 0xaa);

  CHECK(build_pxp_invalidate_stream_key(15, PxpAppType::HardwareDrm, ByteView(buffer, sizeof(buffer)), &bytes) == XeHpgStatus::Ok);
  CHECK(bytes == 28 && le32_at(buffer) == 0x00040003u && le32_at(buffer + 4) == 0x07u && le32_at(buffer + 8) == (1u | (15u << 2)) &&
        le32_at(buffer + 12) == 12u && le32_at(buffer + 16) == 0 && le32_at(buffer + 20) == 0 && le32_at(buffer + 24) == 0);
  CHECK(build_pxp_invalidate_stream_key(15, PxpAppType::HardwareDrm, ByteView(buffer, 27), &bytes) == XeHpgStatus::NoSpace);
  CHECK(build_pxp_invalidate_stream_key(99, PxpAppType::HardwareDrm, ByteView(buffer, sizeof(buffer)), &bytes) == XeHpgStatus::BadArgument);

  CHECK(pxp_gsc_status(0) == PxpGscStatus::Success && pxp_gsc_status(0x1002) == PxpGscStatus::ApiVersion &&
        pxp_gsc_status(0x100e) == PxpGscStatus::NotReady && pxp_gsc_status(0x101a) == PxpGscStatus::PlatformConfig &&
        pxp_gsc_status(0x101f) == PxpGscStatus::PlatformConfig && pxp_gsc_status(0x1037) == PxpGscStatus::PlatformConfig &&
        pxp_gsc_status(0x4013) == PxpGscStatus::NotPermitted && pxp_gsc_status(0x1) == PxpGscStatus::Other);
}

void test_reply() {
  // An INIT_SESSION reply: the header with the status in the stream ID's place, 8 reserved dwords.
  uint8_t reply[kPxpInitSessionReplyBytes] = {};
  put_le32(reply, 0x00040003u);
  put_le32(reply + 4, 0x36u);
  put_le32(reply + 8, 0);
  put_le32(reply + 12, 32);
  PxpReply r;
  CHECK(parse_pxp_reply(ConstByteView(reply, sizeof(reply)), kPxpCmdInitSession, &r) == XeHpgStatus::Ok);
  CHECK(r.command == 0x36 && r.status == PxpGscStatus::Success && r.payload_bytes == 32);
  CHECK(parse_pxp_reply(ConstByteView(reply, sizeof(reply)), kPxpCmdInvalidateStreamKey, &r) == XeHpgStatus::Invalid);

  put_le32(reply + 8, 0x101f);
  CHECK(parse_pxp_reply(ConstByteView(reply, sizeof(reply)), kPxpCmdInitSession, &r) == XeHpgStatus::Ok);
  CHECK(r.status == PxpGscStatus::PlatformConfig && r.status_code == 0x101f);
  // Another API version is accepted only with the API version error.
  put_le32(reply, 0x00040002u);
  CHECK(parse_pxp_reply(ConstByteView(reply, sizeof(reply)), kPxpCmdInitSession, &r) == XeHpgStatus::Invalid);
  put_le32(reply + 8, 0x1002);
  CHECK(parse_pxp_reply(ConstByteView(reply, sizeof(reply)), kPxpCmdInitSession, &r) == XeHpgStatus::Ok);
  CHECK(r.status == PxpGscStatus::ApiVersion);
  put_le32(reply, 0x00040003u);
  put_le32(reply + 8, 0);

  // Every truncation: the length field no longer matches (or the header is cut).
  for (uint32_t n = 0; n < sizeof(reply); ++n) {
    PxpReply t;
    t.command = 0x1234;
    CHECK(parse_pxp_reply(ConstByteView(reply, n), kPxpCmdInitSession, &t) == XeHpgStatus::Invalid);
    CHECK(t.command == 0x1234);   // nothing written on failure
  }
  // Longer than a message may be.
  {
    static uint8_t big[kPxpMaxMessageBytes + 4] = {};
    memcpy(big, reply, 16);
    put_le32(big + 12, kPxpMaxMessageBytes + 4 - 16);
    CHECK(parse_pxp_reply(ConstByteView(big, sizeof(big)), kPxpCmdInitSession, &r) == XeHpgStatus::Invalid);
  }
  // Every single-bit flip: a flip in the version, command or length is refused; one in the status or the reserved dwords parses.
  for (uint32_t bit = 0; bit < sizeof(reply) * 8; ++bit) {
    uint8_t copy[sizeof(reply)];
    memcpy(copy, reply, sizeof(copy));
    copy[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    PxpReply f;
    const XeHpgStatus s = parse_pxp_reply(ConstByteView(copy, sizeof(copy)), kPxpCmdInitSession, &f);
    const uint32_t byte = bit / 8;
    if (byte < 8 || (byte >= 12 && byte < 16)) {
      CHECK(s == XeHpgStatus::Invalid);
    } else if (byte < 12) {
      CHECK(s == XeHpgStatus::Ok && f.status_code == (1u << (bit - 64)) && f.status == pxp_gsc_status(1u << (bit - 64)));
    } else {
      CHECK(s == XeHpgStatus::Ok && f.status == PxpGscStatus::Success);
    }
  }
}

}  // namespace

int main() {
  test_registers();
  test_commands();
  test_messages();
  test_reply();
  if (g_failed != 0) {
    printf("IntelXeHpgPxpTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelXeHpgPxpTest: passed\n");
  return 0;
}
