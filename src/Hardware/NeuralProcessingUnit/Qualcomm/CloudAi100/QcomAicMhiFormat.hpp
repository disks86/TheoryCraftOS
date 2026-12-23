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

// The MHI formats in host memory (docs/Hardware/Qualcomm/CloudAi100.md 8.2): the 44-byte channel, event and command contexts, the 16-byte ring
// elements and the rules of a ring, plus the register fields the generated table leaves out (5.2 BHI status, 5.3 BHIe status, the doorbell arrays).
//
// All of this memory is shared with the device, which writes some of it (the read pointers, the event elements) while the host runs. Every access goes
// through SharedWords: 32-bit relaxed atomic loads and stores on 4-byte aligned words, so the compiler neither tears nor caches them. A 64-bit field is
// two such words, low first; the device's 64-bit pointer updates cannot tear in a way that matters, because a ring is aligned to its own length (below
// 4 GiB), so the high word of a pointer into it never changes.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_aic {

// --- 5.1, 5.2, 5.3: what the generated register table does not carry
inline constexpr uint32_t kMhiRegisterBytes = 4096;          // the mapped size of the MHI space (a controller constant, not MHIREGLEN)
inline constexpr uint32_t kMaxChannels = 128;
inline constexpr uint32_t kWakeDoorbellChannel = 127;        // the device-wake doorbell sits in channel 127's slot (CHDBOFF + 0x3f8)
inline constexpr uint32_t kEventRings = 1;
inline constexpr uint32_t kHardwareEventRings = 0;
inline constexpr uint32_t kBhiBlockBytes = 0xc8;             // BHI_BHIVERSION_MINOR .. BHI_RSVD5
inline constexpr uint32_t kBhieBlockBytes = 0x7c;            // BHIE_MSMSOCID .. BHIE_RXVECSTATUS
inline constexpr uint32_t kBhiStatusShift = 30;              // BHI_STATUS 31:30, BHIE_TX/RXVECSTATUS 31:30
inline constexpr uint32_t kBhiStatusSuccess = 2;
inline constexpr uint32_t kBhiStatusError = 3;
inline constexpr uint32_t kBhieStatusComplete = 2;
inline constexpr uint32_t kSessionMask = 0x3fffffff;         // BHI_IMGTXDB, BHIE_TXVECDB/RXVECDB 29:0
inline constexpr uint32_t kBhiMsmHwIdFirst = 0x4c, kBhiMsmHwIdCount = 6;
inline constexpr uint32_t kBhiOemPkHashFirst = 0x64, kBhiOemPkHashCount = 16;
inline constexpr uint32_t kSocResetRequest = 1u << 0;
inline constexpr uint32_t kLinkDown = 0xffffffffu;

constexpr uint32_t channel_doorbell(uint32_t chdboff, uint32_t channel) { return chdboff + 8 * channel; }
constexpr uint32_t event_doorbell(uint32_t erdboff, uint32_t ring) { return erdboff + 8 * ring; }
// 5.1: CHDBOFF must leave room for channel 127's slot, ERDBOFF for the event rings' doorbells, inside the 4 KiB space.
constexpr bool chdboff_valid(uint32_t chdboff) { return chdboff < kMhiRegisterBytes - 8 * kWakeDoorbellChannel; }
constexpr bool erdboff_valid(uint32_t erdboff) { return erdboff < kMhiRegisterBytes - 8 * kEventRings; }
constexpr bool block_offset_valid(uint32_t offset, uint32_t block_bytes) { return offset <= kMhiRegisterBytes - block_bytes; }

// --- 8.2 contexts
inline constexpr uint32_t kContextBytes = 44;
inline constexpr uint32_t kContextChcfg = 0, kContextType = 4, kContextIndex = 8, kContextRbase = 12, kContextRlen = 20, kContextRp = 28,
                          kContextWp = 36;
// The event context uses the same offsets: 0 intmod, 4 ertype, 8 msivec.
enum class ChannelState : uint8_t { Disabled = 0, Enabled = 1, Running = 2, Suspended = 3, Stop = 4, Error = 5 };
inline constexpr uint32_t kBurstDisabled = 2, kBurstEnabled = 3;
inline constexpr uint32_t kChannelTypeOutbound = 1;   // host to device
inline constexpr uint32_t kChannelTypeInbound = 2;    // device to host
inline constexpr uint32_t kEventRingTypeValid = 1;
constexpr uint32_t channel_config(ChannelState state, uint32_t burst, uint32_t pollcfg) {
  return uint32_t{static_cast<uint8_t>(state)} | ((burst & 3) << 8) | ((pollcfg & 0x3f) << 10);
}

// --- 8.2 ring elements
inline constexpr uint32_t kElementBytes = 16;
enum class ElementType : uint8_t {
  Nop = 1,
  Transfer = 2,
  ResetChannel = 16,
  StopChannel = 17,
  StartChannel = 18,
  TransferEvent = 0x02,   // (the same number as Transfer: events and TREs live on different rings)
  Coalescing = 0x08,
  StateChange = 0x20,
  CommandCompletion = 0x21,
  TxEvent = 0x22,
  RscTx = 0x28,
  ExecEnvChange = 0x40,
  Tsync = 0x48,
  BandwidthRequest = 0x50,
};
enum class CompletionCode : uint8_t {
  Invalid = 0,
  Success = 0x1,
  Eot = 0x2,
  Overflow = 0x3,
  Eob = 0x4,
  Oob = 0x5,
  DbMode = 0x6,
  Undefined = 0x10,
  BadTre = 0x11,
};
inline constexpr uint32_t kTreChain = 1u << 0, kTreIeob = 1u << 8, kTreIeot = 1u << 9, kTreBei = 1u << 10;
inline constexpr uint32_t kTreMaxLength = 0xffff;   // dword0 15:0

struct RingElement {
  uint64_t ptr = 0;
  uint32_t dword0 = 0;
  uint32_t dword1 = 0;

  uint8_t type() const { return static_cast<uint8_t>(dword1 >> 16); }
  uint8_t channel() const { return static_cast<uint8_t>(dword1 >> 24); }
  uint8_t code() const { return static_cast<uint8_t>(dword0 >> 24); }   // completion code, new MHI state or new environment
  uint16_t length() const { return static_cast<uint16_t>(dword0); }
};

constexpr RingElement transfer_element(uint64_t buffer, uint16_t length, uint32_t flags) {
  return {buffer, length, (uint32_t{static_cast<uint8_t>(ElementType::Transfer)} << 16) | (flags & (kTreChain | kTreIeob | kTreIeot | kTreBei))};
}
constexpr RingElement command_element(ElementType type, uint32_t channel) {
  return {0, 0, (type == ElementType::Nop ? 0u : (channel & 0xff) << 24) | (uint32_t{static_cast<uint8_t>(type)} << 16)};
}

// --- shared memory access (see the file comment)
struct SharedWords {
  // The one place a shared-memory view becomes a word pointer. `offset` + 4 must lie inside `memory` and be 4-byte aligned relative to an address that is
  // itself 4-byte aligned (every DMA buffer is at least cache-line aligned); an access that breaks this stops the OS through the view's bounds check.
  static uint32_t* word(ByteView memory, uint64_t offset) {
    ByteView four = memory.subview(offset, 4);
    return reinterpret_cast<uint32_t*>(four.data());
  }
  static uint32_t load32(ByteView memory, uint64_t offset) { return __atomic_load_n(word(memory, offset), __ATOMIC_ACQUIRE); }
  static void store32(ByteView memory, uint64_t offset, uint32_t value) { __atomic_store_n(word(memory, offset), value, __ATOMIC_RELEASE); }
  static uint64_t load64(ByteView memory, uint64_t offset) {
    const uint64_t low = load32(memory, offset);
    return low | (uint64_t{load32(memory, offset + 4)} << 32);
  }
  static void store64(ByteView memory, uint64_t offset, uint64_t value) {
    store32(memory, offset, static_cast<uint32_t>(value));
    store32(memory, offset + 4, static_cast<uint32_t>(value >> 32));
  }
  static RingElement load_element(ByteView memory, uint64_t offset) {
    RingElement e;
    e.ptr = load64(memory, offset);
    e.dword0 = load32(memory, offset + 8);
    e.dword1 = load32(memory, offset + 12);
    return e;
  }
  static void store_element(ByteView memory, uint64_t offset, const RingElement& e) {
    store64(memory, offset, e.ptr);
    store32(memory, offset + 8, e.dword0);
    store32(memory, offset + 12, e.dword1);
  }
};

// The fields of one context in the context memory, at `offset` (index * 44).
struct ContextFields {
  uint32_t word0 = 0, word1 = 0, word2 = 0;   // chcfg/intmod, chtype/ertype, erindex/msivec
  uint64_t rbase = 0, rlen = 0, rp = 0, wp = 0;
};
void write_context(ByteView memory, uint64_t offset, const ContextFields& fields);
ContextFields read_context(ByteView memory, uint64_t offset);

// One MHI ring in host memory: a DMA buffer aligned to its own length (7.2 step 4), the host's local pointers, and the rules of 8.2. Not synchronized:
// the owner serializes (the controller's ring lock).
class MhiRing {
 public:
  MhiRing() = default;
  MhiRing(const MhiRing&) = delete;
  MhiRing& operator=(const MhiRing&) = delete;

  // `elements` must be a power of two (every ring of this card is: 32 or 128), so that DmaBuffer's alignment gives "aligned to its own length".
  [[nodiscard]] bool allocate(allocators::IAllocator& allocator, uint32_t elements);
  void release();
  bool allocated() const { return elements_ != 0; }

  uint32_t elements() const { return elements_; }
  uint64_t base() const { return memory_.bus(); }
  uint64_t length() const { return uint64_t{elements_} * kElementBytes; }
  uint64_t last() const { return base() + length() - kElementBytes; }
  ByteView memory() { return memory_.view(); }

  // Host-side pointers (bus addresses of elements). For a transfer or command ring the host writes at wp and the device reads at rp; for the event ring
  // the device writes from its own pointer and the host reads at rp and gives elements back by moving wp.
  uint64_t wp() const { return wp_; }
  uint64_t rp() const { return rp_; }
  void set_wp(uint64_t wp) { wp_ = wp; }
  void set_rp(uint64_t rp) { rp_ = rp; }
  void reset_pointers() { wp_ = rp_ = base(); }

  uint64_t next(uint64_t pointer) const { return pointer + kElementBytes == base() + length() ? base() : pointer + kElementBytes; }
  // 8.2: a pointer the device reports is valid only inside the ring and 16-byte aligned.
  bool contains(uint64_t pointer) const { return pointer >= base() && pointer - base() < length() && ((pointer - base()) & (kElementBytes - 1)) == 0; }
  uint32_t index_of(uint64_t pointer) const { return static_cast<uint32_t>((pointer - base()) / kElementBytes); }
  uint64_t pointer_at(uint32_t index) const { return base() + uint64_t{index % elements_} * kElementBytes; }
  // Elements the host may still add before the ring is full (one always stays empty: full is "advancing wp would equal rp").
  uint32_t free_elements() const;
  bool full() const { return next(wp_) == rp_; }

  // Writes `e` at wp and advances wp; false (nothing written) when full.
  [[nodiscard]] bool push(const RingElement& e);
  RingElement at(uint64_t pointer) { return SharedWords::load_element(memory(), pointer - base()); }
  void clean() { memory_.clean(); }
  void invalidate() { memory_.invalidate(); }

 private:
  driver::DmaBuffer memory_;
  uint32_t elements_ = 0;
  uint64_t wp_ = 0, rp_ = 0;
};

}  // namespace hardware::qcom_aic
