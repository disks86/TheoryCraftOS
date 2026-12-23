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

// Subsystem restart on QAIC_SSR, channels 6/7 (docs/Hardware/Qualcomm/CloudAi100.md 15.4): the device reports the shutdown and power-up of the NSP
// workload behind one DBC (the DBC's state follows, and BEFORE_SHUTDOWN releases it and puts it under SSR), and may offer a crash dump of it, which
// the host reads with MEMORY_READ requests (the table first, then every region it lists) into a dump sink, in the file layout 15.4 gives:
// a 32-byte header {magic 0x1234567890abcdef, version 1, size of the whole file, tbl_len}, the table as received, the regions in table order.
//
// Receive buffers: one of 32 bytes outside a dump; one of kDumpBufferBytes while a dump is read (each message is parsed from whichever buffer it
// landed in, so a message that was already on its way into the small buffer when the dump began is still handled). Transmit: kTransmitSlots
// buffers of 32 bytes; a message with no free slot is counted as dropped.
//
// A dump failure (a response that breaks a rule, a table entry of length 0, the sink refusing the size, a request that cannot be queued) abandons
// the dump and resets the SoC (15.6); from then on the channel is left alone until close().
//
// Threads. Every entry point takes mutex_; lock order mutex_, then the MHI's ring lock, then the data path's locks (set_ssr_state).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicChannel.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicDataPath.hpp"
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicMhi.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_aic {

namespace ssr {
inline constexpr uint32_t kHeaderBytes = 12;
inline constexpr uint32_t kMessageBytes = 32;   // the small receive buffer; every message but MEMORY_READ_RSP fits it
inline constexpr uint32_t kReadResponsePrefix = 16;
inline constexpr uint32_t kTableEntryBytes = 64;
enum Command : uint32_t {
  kDebugTransferInfo = 0x001,
  kDebugTransferInfoRsp = 0x002,
  kMemoryRead = 0x004,
  kMemoryReadRsp = 0x008,
  kDebugTransferDone = 0x010,
  kDebugTransferDoneRsp = 0x020,
  kSsrEvent = 0x100,
  kSsrEventRsp = 0x200,
};
enum Event : uint32_t { kNack = 0x01, kBeforeShutdown = 0x02, kAfterShutdown = 0x04, kBeforePowerUp = 0x08, kAfterPowerUp = 0x10 };
inline constexpr uint32_t kAck = 0, kNackAnswer = 1;   // DEBUG_TRANSFER_INFO_RSP `ret`
inline constexpr uint64_t kDumpMagic = 0x1234567890abcdefull;
inline constexpr uint64_t kDumpVersion = 1;
inline constexpr uint32_t kDumpHeaderBytes = 32;

struct Header {
  uint32_t command = 0, length = 0, dbc_id = 0;
};
// The 12-byte header of a received message; false when shorter.
[[nodiscard]] bool decode_header(ConstByteView message, Header* out);
struct TableEntry {
  uint64_t save_perf = 0, base = 0, bytes = 0;
  char description[21] = {}, file_name[21] = {};
};
// One 64-byte table entry; false when shorter.
[[nodiscard]] bool decode_table_entry(ConstByteView bytes, TableEntry* out);
}  // namespace ssr

class QcomAicSsr final : public IQcomAicChannelClient {
 public:
  // 64 KiB less a line: an MHI transfer element carries at most 0xffff bytes (8.2), and Linux, too, keeps it below 64 KiB (15.4).
  static constexpr uint32_t kDumpBufferBytes = 64 * 1024 - kCacheLineBytes;
  static constexpr uint32_t kReadChunkBytes = kDumpBufferBytes - ssr::kReadResponsePrefix;
  static constexpr uint32_t kTransmitSlots = 4;
  static constexpr uint64_t kMaxTableBytes = 1024 * ssr::kTableEntryBytes;   // a bound on the table kept in memory while the dump is read

  struct Counters {
    uint32_t events = 0, dropped = 0, nacks = 0;
    uint32_t dumps_offered = 0, dumps_refused = 0, dumps_published = 0, dumps_discarded = 0, dumps_failed = 0, dumps_abandoned = 0;
    uint32_t soc_resets = 0;
  };

  // `sink` may be null: every dump offer is then refused.
  QcomAicSsr(QcomAicMhi& mhi, QcomAicDataPath& data, allocators::IAllocator& allocator, IQcomAicDumpSink* sink);
  QcomAicSsr(const QcomAicSsr&) = delete;
  QcomAicSsr& operator=(const QcomAicSsr&) = delete;
  ~QcomAicSsr() { close(); }

  [[nodiscard]] MhiStatus open();   // after start_pair(kChannelSsr)
  // 15.3 step 1: the SSR state is torn down (a dump in progress is abandoned); the channel's buffers are freed.
  void close();

  void on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) override;

  Counters counters();
  bool dumping();
  // The DBC whose dump is being read, or -1.
  int32_t dump_dbc();

 private:
  enum class Phase : uint8_t { Idle, Table, Regions, Done };
  static constexpr uint64_t kCookieSmall = 0x60, kCookieLarge = 0x61, kCookieTransmit = 0x70;   // + slot

  void handle(ConstByteView message, bool large);
  void on_event(const ssr::Header& h, uint32_t event);
  void on_transfer_info(const ssr::Header& h, ConstByteView message);
  void on_read_response(const ssr::Header& h, ConstByteView message);
  void on_done_response(const ssr::Header& h, ConstByteView message);
  [[nodiscard]] bool send(uint32_t command, uint32_t dbc_id, ArrayView<const uint64_t> words64, uint32_t word32);
  [[nodiscard]] bool request_next();          // the next MEMORY_READ, or DEBUG_TRANSFER_DONE when everything is read
  void fail_dump();                           // abandon, SoC reset
  void abandon_dump();                        // end(false) on the sink, buffers freed, back to the small buffer
  void repost();                              // the receive buffer the phase needs, if it is not posted

  QcomAicMhi& mhi_;
  QcomAicDataPath& data_;
  allocators::IAllocator& allocator_;
  IQcomAicDumpSink* const sink_;
  kernel::Mutex mutex_;
  bool open_ = false;
  bool halted_ = false;   // the SoC reset was requested: nothing more is posted or sent until close() (the device object re-boots the card)
  driver::DmaBuffer small_, large_, transmit_;
  bool small_posted_ = false, large_posted_ = false;
  bool slot_busy_[kTransmitSlots] = {};
  Counters counters_;

  // The dump in progress.
  Phase phase_ = Phase::Idle;
  uint32_t dump_dbc_ = 0;
  uint64_t table_address_ = 0, table_bytes_ = 0;
  Optional<ByteBuffer> table_;
  bool sink_begun_ = false;
  uint64_t entry_ = 0;          // the region being read
  uint64_t offset_ = 0;         // bytes of the table or of the region read so far
  uint64_t requested_ = 0;      // bytes the MEMORY_READ in flight asked for
};

}  // namespace hardware::qcom_aic
