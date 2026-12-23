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

// The wire format of the NNC control protocol on channels 10/11 (docs/Hardware/Qualcomm/CloudAi100.md 10.2.1, 10.2.3, 10.2.5, 17): the 32-byte
// message header, the CRC, the transactions the host sends (TO_DEV) and the ones the device returns (FROM_DEV), and the rules a user's MANAGE
// message must keep. Pure functions over views: no device, no state. Every decoder takes untrusted bytes and returns false (or an error) on
// anything that breaks a rule; nothing is read outside the view.
#pragma once
#include <stdint.h>
#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicRegisters.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::qcom_aic::control {

inline constexpr uint32_t kMagic = 0x43494151;            // "QAIC" read as little-endian bytes
inline constexpr uint32_t kHeaderBytes = 32;
inline constexpr uint32_t kTransactionHeaderBytes = 8;
inline constexpr uint32_t kMaxRequestBytes = 64 * 1024;   // 10.2.2
inline constexpr uint32_t kMaxResponseBytes = 4096;       // one receive buffer
inline constexpr uint32_t kDmaReserveBytes = 1024;        // kept free for the transactions after a DMA transfer (10.2.5)
inline constexpr uint32_t kUserMaxBytes = 4096;           // 17: MANAGE `len`
inline constexpr uint32_t kUserMaxCount = kUserMaxBytes / kTransactionHeaderBytes;   // 512
inline constexpr int32_t kNoPartition = -1;
inline constexpr uint32_t kMaxDbc = 16;
inline constexpr uint32_t kProtocolMajor = 5;             // 10.2.6: major 5, minor 0 or lower
inline constexpr uint32_t kProtocolMinorMax = 0;
inline constexpr uint64_t kStatusFlagCrc = 1;             // STATUS_FROM_DEV status_flags bit 0

// --- 10.2.5 fixed transaction lengths
inline constexpr uint32_t kActivateToDevBytes = 40;
inline constexpr uint32_t kStatusToDevBytes = 8;
inline constexpr uint32_t kTerminateToDevBytes = 16;
inline constexpr uint32_t kValidatePartitionToDevBytes = 16;
inline constexpr uint32_t kDmaToDevFixedBytes = 24;      // then 16 bytes per {addr, size} pair
inline constexpr uint32_t kDmaPairBytes = 16;
// User transactions (17, 10.2.5)
inline constexpr uint32_t kUserDmaBytes = 32;
inline constexpr uint32_t kUserActivateBytes = 24;
inline constexpr uint32_t kUserDeactivateBytes = 16;
inline constexpr uint32_t kUserStatusBytes = 8;

struct Header {
  uint32_t crc32 = 0;
  uint32_t magic = kMagic;
  uint32_t sequence = 0;
  uint32_t length = 0;   // the whole message, header included
  uint32_t count = 0;    // transactions
  uint32_t handle = 0;
  int32_t partition = kNoPartition;
};
void encode_header(const Header& header, ByteView out);   // `out` holds at least kHeaderBytes
[[nodiscard]] bool decode_header(ConstByteView message, Header* out);

// 10.2.3: the reflected CRC-32 of the whole message with its crc32 field taken as zero.
uint32_t message_crc(ConstByteView message);
// Writes the CRC into the message's first word (0 when CRC is off).
void seal(ByteView message, bool crc_on);
// The CRC field matches the message.
[[nodiscard]] bool crc_matches(ConstByteView message);

struct DmaPair {
  uint64_t address;
  uint64_t bytes;
};

// Builds one request message in a buffer: header first, then transactions, each 8-byte aligned relative to the message start (10.2.1). Every add
// fails (false, the message unchanged) when the message would pass `limit` bytes.
class MessageWriter {
 public:
  MessageWriter(ByteBuffer& out, uint32_t limit = kMaxRequestBytes) : out_(out), limit_(limit) {}
  [[nodiscard]] bool begin(uint32_t handle, int32_t partition);
  // PASSTHROUGH_TO_DEV: the NNC command `payload` (its length + 8 must be a multiple of 8).
  [[nodiscard]] bool add_passthrough(ConstByteView payload);
  // DMA_XFER_TO_DEV with `pairs` (count = pairs.size(), possibly 0 for the abort of 10.2.8).
  [[nodiscard]] bool add_dma(uint32_t tag, uint32_t chunk_id, ArrayView<const DmaPair> pairs);
  // How many DMA pairs still fit before `reserve` bytes would be left in the message (10.2.5 keeps 1 KiB free).
  uint32_t dma_pairs_that_fit(uint32_t reserve) const;
  [[nodiscard]] bool add_activate(uint64_t request_queue, uint64_t response_queue, uint32_t request_elements, uint32_t response_elements,
                                  uint32_t buffer_bytes, uint32_t options);
  [[nodiscard]] bool add_status();
  [[nodiscard]] bool add_terminate(uint32_t handle);
  [[nodiscard]] bool add_validate_partition(uint32_t partition);
  // Fills magic, sequence, length and count, then the CRC. False if begin() was not called.
  [[nodiscard]] bool finish(uint32_t sequence, bool crc_on);
  uint32_t count() const { return count_; }
  uint64_t size() const { return out_.size(); }

 private:
  [[nodiscard]] bool room(uint64_t bytes) const { return out_.size() <= limit_ && bytes <= limit_ - out_.size(); }

  ByteBuffer& out_;
  const uint32_t limit_;
  uint32_t count_ = 0;
  uint32_t handle_ = 0;
  int32_t partition_ = kNoPartition;
  bool begun_ = false;
};

// --- responses
struct Transaction {
  uint32_t type = 0;
  uint32_t length = 0;     // including the 8-byte header
  ConstByteView whole;     // the transaction's bytes
  uint64_t offset = 0;     // from the message start
};

enum class ResponseError : uint8_t {
  None,
  Short,          // fewer bytes than a header, or than the header's length says
  BadMagic,
  TooLong,        // the header's length is above one receive buffer
  BadTransaction, // a transaction shorter than 8 bytes or past the message
  CountMismatch,  // the transactions do not fill the message exactly with `count` of them
};
// A received message: header rules, then the transactions walked (each inside, `count` of them, filling `length` exactly). `bytes` are what the
// MHI transfer reported.
[[nodiscard]] ResponseError check_response(ConstByteView received, Header* header);

// Walks the transactions of a message that passed check_response.
class TransactionReader {
 public:
  explicit TransactionReader(ConstByteView message);
  [[nodiscard]] bool next(Transaction* out);   // false at the end (or on a rule broken, which check_response would have refused)

 private:
  ConstByteView message_;
  uint64_t at_ = kHeaderBytes;
  uint32_t left_ = 0;
};

struct ActivateResponse {
  uint32_t status, dbc_id;
  uint64_t options;
};
struct DeactivateResponse {
  uint32_t status, dbc_id;
};
struct StatusResponse {
  uint16_t major, minor;
  uint32_t status;
  uint64_t flags;
};
struct DmaContinuation {
  uint32_t chunk_id;
  uint64_t transferred;
};
// Each false if the transaction is of another type or shorter than its layout.
[[nodiscard]] bool decode_activate(const Transaction& t, ActivateResponse* out);
[[nodiscard]] bool decode_deactivate(const Transaction& t, DeactivateResponse* out);
[[nodiscard]] bool decode_status(const Transaction& t, StatusResponse* out);
[[nodiscard]] bool decode_terminate(const Transaction& t, uint32_t* status);
[[nodiscard]] bool decode_dma_continuation(const Transaction& t, DmaContinuation* out);
[[nodiscard]] bool decode_validate_partition(const Transaction& t, uint32_t* status);
// 10.2.6.
constexpr bool version_supported(uint16_t major, uint16_t minor) { return major == kProtocolMajor && minor <= kProtocolMinorMax; }

// --- user MANAGE messages (17)
enum class UserError : uint8_t {
  None,
  TooLong,         // `len` above 4096
  BadCount,        // zero, or above 512
  BadLength,       // a transaction shorter than 8 bytes, past the message, or not of its type's size
  LengthMismatch,  // the transactions do not add up to `len` with `count` of them
  UnknownType,     // not 1, 5, 7, 10 or 12
  NotAligned,      // a passthrough whose length is not a multiple of 8
  BadPad,          // a pad field that is not 0
  BadValue,        // a DMA transfer of 0 bytes, an activate of queue size 0, a deactivate of a DBC above 15
};
[[nodiscard]] UserError validate_user_message(ConstByteView transactions, uint32_t count);
const char* user_error_name(UserError error);

struct UserDma {
  uint32_t tag;
  uint32_t word;   // pad in mainline, the pair count in the downstream uAPI (17): passed through unchecked
  uint64_t address, bytes;
};
struct UserActivate {
  uint32_t queue_size, eventfd, options;
};
// From a transaction of a validated user message.
[[nodiscard]] bool decode_user_dma(ConstByteView transaction, UserDma* out);
[[nodiscard]] bool decode_user_activate(ConstByteView transaction, UserActivate* out);
[[nodiscard]] bool decode_user_deactivate(ConstByteView transaction, uint32_t* dbc_id);

}  // namespace hardware::qcom_aic::control
