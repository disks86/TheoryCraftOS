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

// Host test of the VCN fw_shared mailbox and the firmware log reader (AmdVideoShared) against docs/Hardware/AMD/VideoCodecs.SharedMemory.md:
// the bytes each generation's initialisation writes at the companion's offsets, the queue-mode handshakes, the SR-IOV ring setup, and the
// log ring read across its wrap, with every truncated header and every single-bit flip of a header.
#include <stdio.h>
#include <string.h>
#include "Hardware/VideoCodec/AMD/VideoCodecs/AmdVideoShared.hpp"

using namespace hardware::amd_video;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The NC0 window: the structure, then a 32 KiB log at 4096. uint32_t storage keeps it 4-byte aligned, as DMA memory is.
alignas(4096) uint32_t g_window[(4096 + 32768) / 4];
ByteView window() { return ByteView(reinterpret_cast<uint8_t*>(g_window), sizeof(g_window)); }
uint8_t byte(uint32_t at) { return reinterpret_cast<const uint8_t*>(g_window)[at]; }
uint32_t word(uint32_t at) { uint32_t v; memcpy(&v, reinterpret_cast<const uint8_t*>(g_window) + at, 4); return v; }
void set_word(uint32_t at, uint32_t v) { memcpy(reinterpret_cast<uint8_t*>(g_window) + at, &v, 4); }

uint32_t init_flags(IpVersion vcn, bool apu = false, bool sriov = false) {
  FwShared fs;
  if (!FwShared::bind(window(), fw_shared_kind(vcn), &fs)) return 0xDEAD;
  memset(g_window, 0xA5, sizeof(g_window));
  FwSharedInit init;
  init.vcn = vcn, init.apu = apu, init.sriov = sriov;
  if (!fs.initialize(init)) return 0xBAD;
  return fs.present_flags();
}

void test_kinds() {
  CHECK(fw_shared_kind({1, 0, 0}) == FwSharedKind::Vcn1To3 && fw_shared_kind({3, 1, 2}) == FwSharedKind::Vcn1To3);
  CHECK(fw_shared_kind({4, 0, 3}) == FwSharedKind::Vcn4 && fw_shared_kind({5, 0, 1}) == FwSharedKind::Vcn5);
  CHECK_EQ(fw_shared_bytes(FwSharedKind::Vcn1To3), 92);
  CHECK_EQ(fw_shared_bytes(FwSharedKind::Vcn4), 148);
  CHECK_EQ(fw_shared_bytes(FwSharedKind::Vcn5), 532);
  CHECK_EQ(fw_shared_log_offset(FwSharedKind::Vcn1To3), 0x48);
  CHECK_EQ(fw_shared_log_offset(FwSharedKind::Vcn4), 0x20);
  FwShared fs;
  CHECK(!FwShared::bind(window().first(91), FwSharedKind::Vcn1To3, &fs));
  CHECK(FwShared::bind(window().first(92), FwSharedKind::Vcn1To3, &fs));
  CHECK(!FwShared::bind(window().first(531), FwSharedKind::Vcn5, &fs));
  CHECK(!FwShared::bind(window().subview(1, 600), FwSharedKind::Vcn1To3, &fs));   // not dword aligned
}

void test_initialize() {
  // The structure is cleared: the 0xA5 fill is gone everywhere in it and kept past it.
  CHECK_EQ(init_flags({1, 0, 0}), 0);
  for (uint32_t i = 4; i < 92; ++i) CHECK_EQ(byte(i), 0);
  CHECK_EQ(byte(92), 0xA5);
  CHECK_EQ(init_flags({2, 0, 0}), fwshared::kMultiQueue);
  CHECK_EQ(init_flags({2, 5, 0}), 0x100);
  // VCN 3.1.2: SW_RING | MULTI_QUEUE | RB | SMU_VERSION_INFO, smu_interface_type 2 at 0x58; 3.1.1: type 1; 3.0.0: 0.
  CHECK_EQ(init_flags({3, 1, 2}), 0xB40);
  CHECK_EQ(byte(0x58), 2);
  CHECK_EQ(byte(0x41), 0);   // sw_ring stays disabled
  CHECK_EQ(init_flags({3, 1, 1}), 0xB40);
  CHECK_EQ(byte(0x58), 1);
  CHECK_EQ(init_flags({3, 0, 0}), 0xB40);
  CHECK_EQ(byte(0x58), 0);
  // VCN 4.0.2 on an APU: UNIFIED_QUEUE | SMU_DPM_INTERFACE | DRM_KEY_INJECT; sq.is_enabled, interface type APU, key method 2.
  CHECK_EQ(init_flags({4, 0, 2}, true), 0x814);
  CHECK_EQ(byte(0x10), 1);
  CHECK_EQ(byte(0x78), 1);
  CHECK_EQ(byte(0x7C), 2);
  CHECK_EQ(init_flags({4, 0, 0}), 0x804);
  CHECK_EQ(byte(0x78), 0);
  CHECK_EQ(byte(0x7C), 0);
  // VCN 4.0.5: key workaround always; VF_RB_SETUP under SR-IOV.
  CHECK_EQ(init_flags({4, 0, 5}), 0x814);
  CHECK_EQ(init_flags({4, 0, 5}, false, true), 0x4814);
  CHECK_EQ(init_flags({4, 0, 3}), 0x4);
  CHECK_EQ(byte(0x10), 1);
  CHECK_EQ(init_flags({5, 0, 0}, true), 0x804);
  CHECK_EQ(byte(0x78), 1);
  CHECK_EQ(init_flags({5, 0, 1}), 0x4);
  CHECK_EQ(init_flags({5, 0, 2}), 0x4);
  CHECK_EQ(init_flags({5, 3, 0}), 0x804);
  for (uint32_t i = 0x80; i < 532; ++i) CHECK_EQ(byte(i), 0);   // the VCN 5 structure is cleared to its end

  // A version the catalog does not know, or a structure of the wrong generation: refused, nothing written.
  FwShared fs;
  CHECK(FwShared::bind(window(), FwSharedKind::Vcn4, &fs));
  memset(g_window, 0xA5, 8);
  FwSharedInit init;
  init.vcn = {3, 0, 0};
  CHECK(!fs.initialize(init));
  init.vcn = {9, 9, 9};
  CHECK(!fs.initialize(init));
  CHECK_EQ(byte(0), 0xA5);
}

void test_log_setup() {
  FwShared fs;
  CHECK(FwShared::bind(window(), FwSharedKind::Vcn1To3, &fs));
  FwSharedInit init;
  init.vcn = {3, 0, 0}, init.log = true, init.log_bus = 0x100001000ull, init.log_bytes = kFwLogDefaultBytes;
  CHECK(fs.initialize(init));
  CHECK_EQ(fs.present_flags(), 0xB40 | fwshared::kFwLogging);
  CHECK_EQ(byte(0x48), 1);
  CHECK_EQ(word(0x4C), 0x00001000);
  CHECK_EQ(word(0x50), 1);
  CHECK_EQ(word(0x54), 32768);
  const FwShared::LogInfo info = fs.log_info();
  CHECK(info.enabled && info.address == 0x100001000ull && info.bytes == 32768);
  // The header at 4096: rptr = wptr = header size 20, buffer size, not wrapped.
  CHECK_EQ(word(4096 + 0), 20);
  CHECK_EQ(word(4096 + 4), 20);
  CHECK_EQ(word(4096 + 8), 32768);
  CHECK_EQ(word(4096 + 12), 20);
  CHECK_EQ(byte(4096 + 16), 0);
  // VCN 4 places fw_log at 0x20.
  CHECK(FwShared::bind(window(), FwSharedKind::Vcn4, &fs));
  init.vcn = {4, 0, 0};
  CHECK(fs.initialize(init));
  CHECK_EQ(byte(0x20), 1);
  CHECK_EQ(word(0x24), 0x1000);
  // A log that does not fit the window, one with no room for text, or a misaligned address: refused.
  init.log_bytes = 32768 + 4;
  CHECK(!fs.initialize(init));
  init.log_bytes = kFwLogHeaderBytes;
  CHECK(!fs.initialize(init));
  init.log_bytes = 4096, init.log_bus = 0x1002;
  CHECK(!fs.initialize(init));
}

void test_queues_and_rings() {
  FwShared fs;
  CHECK(FwShared::bind(window(), FwSharedKind::Vcn1To3, &fs));
  FwSharedInit init;
  init.vcn = {2, 0, 0};
  CHECK(fs.initialize(init));
  uint8_t mode = 0xFF;
  CHECK(fs.set_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset));
  CHECK_EQ(byte(0x39), 1);
  CHECK(fs.set_queue_mode(SharedQueue::EncodeGeneral, fwshared::kQueueRingReset));
  CHECK(fs.set_queue_mode(SharedQueue::EncodeLowLatency, fwshared::kQueueDpgHoldOff));
  CHECK_EQ(byte(0x3A), 1);
  CHECK_EQ(byte(0x3B), 2);
  CHECK(fs.queue_mode(SharedQueue::EncodeLowLatency, &mode) && mode == 2);
  CHECK(fs.clear_queue_mode(SharedQueue::Decode, fwshared::kQueueRingReset));
  CHECK_EQ(byte(0x39), 0);
  CHECK(!fs.set_queue_mode(SharedQueue::Unified, 1));
  CHECK(!fs.unified_queue_enabled());
  CHECK(!fs.set_ring(0x1000, 1024));   // no rb_setup before VCN 4

  CHECK(FwShared::bind(window(), FwSharedKind::Vcn4, &fs));
  init.vcn = {4, 0, 0};
  CHECK(fs.initialize(init));
  CHECK(fs.unified_queue_enabled());
  CHECK(fs.set_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset | fwshared::kQueueDpgHoldOff));
  CHECK_EQ(byte(0x11), 3);
  CHECK(fs.clear_queue_mode(SharedQueue::Unified, fwshared::kQueueRingReset | fwshared::kQueueDpgHoldOff));
  CHECK_EQ(byte(0x11), 0);
  CHECK(!fs.set_queue_mode(SharedQueue::Decode, 1));
  // SR-IOV ring setup: rb_addr_lo/hi at 0x48/0x4C, rb_size at 0x50, RB_ENABLED at 0x44, VF_RB_SETUP in the flags.
  CHECK(fs.set_ring(0x0000001234567000ull, 2048));
  CHECK_EQ(word(0x44), 1);
  CHECK_EQ(word(0x48), 0x34567000);
  CHECK_EQ(word(0x4C), 0x12);
  CHECK_EQ(word(0x50), 2048);
  CHECK_EQ(fs.present_flags() & fwshared::kVfRbSetup, fwshared::kVfRbSetup);
  CHECK(!fs.set_ring(0x1000, 0));
  // Decouple: rb_info[2] at 0x48 + 24, decouple.is_enabled at 0x89, VF_RB_DECOUPLE.
  CHECK(fs.set_decoupled_ring(2, 0x2000, 512));
  CHECK_EQ(word(0x60), 0x2000);
  CHECK_EQ(word(0x64), 0);
  CHECK_EQ(word(0x68), 512);
  CHECK_EQ(byte(0x89), 1);
  CHECK_EQ(fs.present_flags() & fwshared::kVfRbDecouple, fwshared::kVfRbDecouple);
  CHECK(!fs.set_decoupled_ring(4, 0x2000, 512));
  CHECK(FwShared::bind(window(), FwSharedKind::Vcn5, &fs));
  CHECK(!fs.set_decoupled_ring(0, 0x2000, 512));   // VCN 4.0 only
  CHECK(fs.set_ring(0x3000, 64));
}

// --- the log reader

ByteView log_area() { return window().subview(4096, 32768); }
void log_text(uint32_t at, const char* text) { memcpy(reinterpret_cast<uint8_t*>(g_window) + 4096 + at, text, strlen(text)); }

void test_log_read() {
  CHECK(fw_log_initialize(log_area(), 32768));
  uint8_t out[64] = {};
  uint64_t copied = 99;
  CHECK(fw_log_read(log_area(), ByteView(out, sizeof(out)), &copied) == FwLogStatus::Empty);
  CHECK_EQ(copied, 0);
  // The firmware writes "hello" and moves wptr.
  log_text(20, "hello");
  set_word(4096 + 4, 25);
  CHECK(fw_log_read(log_area(), ByteView(out, 3), &copied) == FwLogStatus::Ok);
  CHECK(copied == 3 && memcmp(out, "hel", 3) == 0);
  CHECK_EQ(word(4096 + 0), 23);
  CHECK(fw_log_read(log_area(), ByteView(out, sizeof(out)), &copied) == FwLogStatus::Ok);
  CHECK(copied == 2 && memcmp(out, "lo", 2) == 0);
  CHECK(fw_log_read(log_area(), ByteView(out, sizeof(out)), &copied) == FwLogStatus::Empty);
  // Across the wrap: "abc" at the last three bytes, "de" at the start of the text, wptr after it.
  set_word(4096 + 0, 32768 - 3);
  log_text(32768 - 3, "abc");
  log_text(20, "de");
  set_word(4096 + 4, 22);
  CHECK(fw_log_read(log_area(), ByteView(out, sizeof(out)), &copied) == FwLogStatus::Ok);
  CHECK(copied == 5 && memcmp(out, "abcde", 5) == 0);
  CHECK_EQ(word(4096 + 0), 22);
  // A read that stops exactly at the end resumes at the start of the text.
  set_word(4096 + 0, 32768 - 3);
  CHECK(fw_log_read(log_area(), ByteView(out, 3), &copied) == FwLogStatus::Ok && copied == 3);
  CHECK_EQ(word(4096 + 0), 20);
  CHECK(fw_log_read(log_area(), ByteView(out, 8), &copied) == FwLogStatus::Ok && copied == 2 && memcmp(out, "de", 2) == 0);
  // rptr left at the end by another reader is the same as the start.
  set_word(4096 + 0, 32768);
  set_word(4096 + 4, 20);
  CHECK(fw_log_read(log_area(), ByteView(out, 8), &copied) == FwLogStatus::Empty);
  // An empty output buffer copies nothing and moves nothing.
  set_word(4096 + 0, 20);
  set_word(4096 + 4, 25);
  CHECK(fw_log_read(log_area(), ByteView(), &copied) == FwLogStatus::Ok && copied == 0);
  CHECK_EQ(word(4096 + 0), 20);

  // Bad headers.
  CHECK(fw_log_initialize(log_area(), 32768));
  set_word(4096 + 12, 19);
  CHECK(fw_log_read(log_area(), ByteView(out, 8), &copied) == FwLogStatus::BadHeader);
  CHECK(fw_log_initialize(log_area(), 32768));
  set_word(4096 + 8, 32772);   // larger than the area
  CHECK(fw_log_read(log_area(), ByteView(out, 8), &copied) == FwLogStatus::BadHeader);
  CHECK(fw_log_initialize(log_area(), 32768));
  set_word(4096 + 4, 32769);   // wptr past the end
  CHECK(fw_log_read(log_area(), ByteView(out, 8), &copied) == FwLogStatus::BadHeader);
  CHECK(fw_log_initialize(log_area(), 32768));
  set_word(4096 + 0, 4);       // rptr inside the header
  CHECK(fw_log_read(log_area(), ByteView(out, 8), &copied) == FwLogStatus::BadHeader);
  CHECK(!fw_log_initialize(log_area(), 20));
  CHECK(!fw_log_initialize(log_area().first(100), 200));

  // Every truncation of the area below the header and every single-bit flip of a valid header: never out of bounds, never more than
  // asked for, and a header that breaks a rule is refused.
  for (uint64_t n = 0; n < kFwLogHeaderBytes; ++n) {
    CHECK(fw_log_read(log_area().first(n), ByteView(out, 8), &copied) == FwLogStatus::BadHeader);
  }
  uint32_t accepted = 0;
  for (uint32_t bit = 0; bit < kFwLogHeaderBytes * 8; ++bit) {
    CHECK(fw_log_initialize(log_area(), 32768));
    set_word(4096 + 4, 120);   // 100 bytes of text
    uint8_t* header = reinterpret_cast<uint8_t*>(g_window) + 4096;
    header[bit / 8] ^= static_cast<uint8_t>(1u << (bit % 8));
    const FwLogStatus s = fw_log_read(log_area(), ByteView(out, sizeof(out)), &copied);
    CHECK(copied <= sizeof(out));
    if (s == FwLogStatus::Ok) ++accepted;
  }
  CHECK(accepted > 0);
}

}  // namespace

int main() {
  test_kinds();
  test_initialize();
  test_log_setup();
  test_queues_and_rings();
  test_log_read();
  if (g_failed == 0) printf("AmdVideoSharedTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
