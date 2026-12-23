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

// The Sahara protocol on channels 2/3 while the card runs its SBL (docs/Hardware/Qualcomm/CloudAi100.md 8.3, 8.4, 8.5, 9.4, 16.6): the device asks
// for its runtime images piece by piece and the host serves them from the firmware source; after a crash the device may instead offer a memory dump,
// which the host reads into a dump sink.
//
// Buffers (9.4). One receive buffer of 0xffff bytes stays posted on channel 3. Requests are answered from a few small packet slots (HELLO_RESP, DONE,
// RESET, MEM_READ64) and image data from one data buffer: 0x80000 bytes on AIC100 (one READ_DATA reply of up to 0x80000 bytes is one chained transfer of
// at most 9 elements of 0xffff bytes), 0xffff bytes on AIC200 (a stream of complete transfers, the next sent when the previous one completes).
//
// Order. A received packet is copied out of the receive buffer (dump data goes straight to the sink), the buffer is posted again, and only then is the
// packet answered, so that the device always finds a buffer for its next packet. A request that arrives while image data is still in flight is held
// (one at most) and answered when the data has completed, so the data buffer is never overwritten under the device.
//
// Threads. Every entry point takes mutex_. on_transfer() comes from the MHI event pass (IQcomAicChannelClient); open() and close() from the device's
// thread, close() after both channels were reset (their pending elements came back as CompletionCode::Invalid). Lock order: mutex_, then the MHI's
// ring lock (inside queue/post_receive).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicFamily.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"

namespace hardware::qcom_aic {

// --- 8.4 packet sizes and limits
inline constexpr uint32_t kSaharaHelloLength = 0x30;
inline constexpr uint32_t kSaharaReadDataLength = 0x14;
inline constexpr uint32_t kSaharaEndOfImageLength = 0x10;
inline constexpr uint32_t kSaharaDoneLength = 0x08;
inline constexpr uint32_t kSaharaResetLength = 0x08;
inline constexpr uint32_t kSaharaMemDebug64Length = 0x18;
inline constexpr uint32_t kSaharaMemRead64Length = 0x18;
inline constexpr uint32_t kSaharaVersion = 2;
inline constexpr uint32_t kSaharaPacketMax = 0xffff;            // one MHI buffer: the receive buffer and every transmit element
inline constexpr uint32_t kSaharaReadMaxNonStreaming = 0x80000;  // AIC100: the largest READ_DATA served (one chained transfer)
inline constexpr uint32_t kSaharaChainElements = 9;              // 0x80000 bytes in 0xffff-byte elements
inline constexpr uint32_t kSaharaDumpTableEntryBytes = 64;
inline constexpr uint32_t kSaharaDumpReadMax = 0xfff0;           // 8.5 step 4
inline constexpr uint64_t kSaharaDumpMagic = 0x1234567890abcdefull;
inline constexpr uint64_t kSaharaDumpVersion = 1;
inline constexpr uint32_t kSaharaDumpHeaderBytes = 32;

enum class SaharaMode : uint32_t { ImageTxPending = 0, ImageTxComplete = 1, MemoryDebug = 2, Command = 3 };

// The next MEM_READ64 length for a dump entry with `left` bytes still to read (8.5 step 4): at most 0xfff0, and never exactly 0x10 (a 0x10-byte reply
// cannot be told from an END_OF_IMAGE error packet), in which case 8 bytes are asked for and the other 8 in the next request.
constexpr uint32_t sahara_dump_chunk(uint64_t left) {
  const uint32_t chunk = left < kSaharaDumpReadMax ? static_cast<uint32_t>(left) : kSaharaDumpReadMax;
  return chunk == kSaharaEndOfImageLength ? kSaharaEndOfImageLength / 2 : chunk;
}

class QcomAicSahara final : public IQcomAicChannelClient {
 public:
  enum class State : uint8_t {
    Closed,       // no buffers, nothing posted
    Image,        // serving images (and waiting for the next packet)
    DumpTable,    // a MEM_READ64 for the dump table is outstanding
    DumpData,     // a MEM_READ64 for dump data is outstanding
  };
  struct Stats {
    uint32_t hellos = 0;
    uint32_t reads_served = 0;      // READ_DATA requests answered with data
    uint64_t bytes_served = 0;
    uint32_t images_done = 0;       // END_OF_IMAGE with status 0 (answered with DONE)
    uint32_t images_failed = 0;     // END_OF_IMAGE with a nonzero status
    uint32_t resets_sent = 0;       // RESET answers (an image or range it could not serve, a dump it could not take)
    uint32_t missing_images = 0;    // READ_DATA for an image with no file (8.3: not an error by itself)
    uint32_t last_missing_image = 0;
    uint32_t ignored_packets = 0;   // malformed or unexpected packets, logged and ignored (8.4 step 5)
    uint32_t dumps_complete = 0;
    uint32_t dumps_abandoned = 0;
    uint32_t send_failures = 0;     // a reply that could not be queued (no free slot or ring space)
  };

  QcomAicSahara(QcomAicMhi& mhi, allocators::IAllocator& allocator, const FamilyConfig& config, driver::IFirmwareSource* firmware,
                IQcomAicDumpSink* dumps);
  QcomAicSahara(const QcomAicSahara&) = delete;
  QcomAicSahara& operator=(const QcomAicSahara&) = delete;
  ~QcomAicSahara() { close(); }

  // After start_pair(kChannelSahara): the buffers, and the receive buffer posted. NoMemory, or the MHI status of the post. Opening twice is BadArgument.
  [[nodiscard]] MhiStatus open();
  // After both channels were reset: the open image dropped, an unfinished dump abandoned, the buffers freed.
  void close();

  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;

  State state();
  Stats stats();
  // The image the device is reading (READ_DATA since the last END_OF_IMAGE), or 0xffffffff.
  uint32_t open_image();

 private:
  static constexpr uint32_t kPacketSlots = 4;
  static constexpr uint32_t kPacketSlotBytes = 64;
  static constexpr uint64_t kCookieReceive = 1;
  static constexpr uint64_t kCookiePacket = 0x100;   // | slot
  static constexpr uint64_t kCookieData = 0x200;     // | element
  static constexpr uint32_t kNoImage = 0xffffffffu;

  struct Held {
    uint8_t bytes[kSaharaHelloLength];
    uint32_t length = 0;
  };

  void received(uint32_t bytes, CompletionCode code);
  void handle_packet(ConstByteView packet);
  void handle_hello(ConstByteView packet);
  void handle_read_data(ConstByteView packet);
  void handle_end_of_image(ConstByteView packet);
  void handle_mem_debug64(ConstByteView packet);
  void handle_dump_reply(ConstByteView reply);
  [[nodiscard]] bool parse_dump_table(ConstByteView table);
  void request_dump_chunk();
  void finish_dump(bool complete);
  [[nodiscard]] bool load_image(uint32_t id);
  void close_image();
  [[nodiscard]] bool send_data_chunk();
  void data_completed();
  void repost();
  // A small packet: `fill` writes `length` bytes into the slot.
  bool send_packet(ConstByteView packet);
  void send_reset();
  void send_simple(reg::SaharaCmd cmd, uint32_t length);

  QcomAicMhi& mhi_;
  allocators::IAllocator& allocator_;
  const FamilyConfig& config_;
  driver::IFirmwareSource* firmware_;
  IQcomAicDumpSink* dumps_;
  kernel::Mutex mutex_;

  driver::DmaBuffer receive_;
  driver::DmaBuffer packets_;
  driver::DmaBuffer data_;
  bool slot_busy_[kPacketSlots] = {};
  bool receive_posted_ = false;
  State state_ = State::Closed;

  // The open image (8.4: kept open across READ_DATA requests).
  Optional<ByteBuffer> image_;
  uint32_t image_id_ = kNoImage;

  // Image data in flight.
  uint32_t data_elements_ = 0;    // elements queued and not completed
  uint64_t stream_offset_ = 0;    // AIC200: the next byte of the image to send
  uint64_t stream_left_ = 0;      // AIC200: bytes of the current READ_DATA still to send
  Held held_;
  bool has_held_ = false;

  // The memory dump (8.5).
  ByteBuffer dump_table_;         // the device's table as read
  uint32_t dump_entries_ = 0;
  uint32_t dump_entry_ = 0;       // the entry being read
  uint64_t dump_entry_left_ = 0;  // its bytes still to read
  uint64_t dump_entry_address_ = 0;
  uint32_t dump_requested_ = 0;   // the length of the outstanding MEM_READ64
  bool dump_begun_ = false;

  Stats stats_;
};

}  // namespace hardware::qcom_aic
