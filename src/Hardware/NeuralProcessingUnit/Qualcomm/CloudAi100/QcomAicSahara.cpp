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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicSahara.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

namespace {

constexpr uint32_t kChannelUp = reg::kChannelSahara;        // host to device
constexpr uint32_t kChannelDown = reg::kChannelSahara + 1;  // device to host

constexpr uint32_t cmd_value(reg::SaharaCmd cmd) { return static_cast<uint32_t>(cmd); }

}  // namespace

QcomAicSahara::QcomAicSahara(QcomAicMhi& mhi, allocators::IAllocator& allocator, const FamilyConfig& config, driver::IFirmwareSource* firmware,
                             IQcomAicDumpSink* dumps)
    : mhi_(mhi), allocator_(allocator), config_(config), firmware_(firmware), dumps_(dumps), dump_table_(allocator) {}

MhiStatus QcomAicSahara::open() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ != State::Closed) [[unlikely]] return MhiStatus::BadArgument;
  const uint64_t data_bytes = config_.sahara_streaming ? kSaharaPacketMax : kSaharaReadMaxNonStreaming;
  if (!receive_.allocate(allocator_, kSaharaPacketMax) || !packets_.allocate(allocator_, kPacketSlots * kPacketSlotBytes, kPacketSlotBytes) ||
      !data_.allocate(allocator_, data_bytes)) [[unlikely]] {
    receive_.release();
    packets_.release();
    data_.release();
    return MhiStatus::NoMemory;
  }
  for (bool& busy : slot_busy_) busy = false;
  data_elements_ = 0;
  has_held_ = false;
  stats_ = Stats{};
  state_ = State::Image;
  const MhiStatus status = mhi_.post_receive(kChannelDown, QcomAicMhi::Buffer{receive_.bus(), kSaharaPacketMax, kCookieReceive});
  if (status != MhiStatus::Ok) [[unlikely]] {
    state_ = State::Closed;
    receive_.release();
    packets_.release();
    data_.release();
    return status;
  }
  receive_posted_ = true;
  return MhiStatus::Ok;
}

void QcomAicSahara::close() {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Closed) return;
  if (dump_begun_ && dumps_) {
    dumps_->end(false);
    ++stats_.dumps_abandoned;
  }
  dump_begun_ = false;
  dump_table_.clear();
  close_image();
  state_ = State::Closed;
  receive_posted_ = false;
  data_elements_ = 0;
  stream_left_ = 0;
  has_held_ = false;
  receive_.release();
  packets_.release();
  data_.release();
}

QcomAicSahara::State QcomAicSahara::state() {
  kernel::ScopedMutex lock(mutex_);
  return state_;
}

QcomAicSahara::Stats QcomAicSahara::stats() {
  kernel::ScopedMutex lock(mutex_);
  return stats_;
}

uint32_t QcomAicSahara::open_image() {
  kernel::ScopedMutex lock(mutex_);
  return image_id_;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Transfers

void QcomAicSahara::on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) {
  kernel::ScopedMutex lock(mutex_);
  if (state_ == State::Closed) return;
  if (channel == kChannelDown) {
    if (cookie == kCookieReceive) received(bytes, code);
    return;
  }
  if (channel != kChannelUp) return;
  if ((cookie & ~uint64_t{0xff}) == kCookiePacket) {
    const uint64_t slot = cookie & 0xff;
    if (slot < kPacketSlots) slot_busy_[slot] = false;
    return;
  }
  if ((cookie & ~uint64_t{0xff}) == kCookieData && data_elements_ > 0) {
    if (code != CompletionCode::Eot && code != CompletionCode::Success) [[unlikely]] {
      // Dropped by a reset (Invalid) or refused by the device: the reply is lost; the device repeats or gives up on the image.
      if (code != CompletionCode::Invalid) ++stats_.send_failures;
      data_elements_ = 0;
      stream_left_ = 0;
      return;
    }
    if (--data_elements_ == 0) data_completed();
  }
}

void QcomAicSahara::received(uint32_t bytes, CompletionCode code) {
  receive_posted_ = false;
  if (code == CompletionCode::Invalid) return;   // the channel was reset: never post again
  const bool delivered = code == CompletionCode::Eot || code == CompletionCode::Success || code == CompletionCode::Overflow;
  receive_.invalidate();
  if (state_ == State::DumpTable || state_ == State::DumpData) {
    // 8.5: raw data, told from packets only by this side's state. Consumed before the buffer goes back to the device.
    if (!delivered || code == CompletionCode::Overflow) [[unlikely]] {
      repost();
      finish_dump(false);
      return;
    }
    const ConstByteView reply = ConstByteView(receive_.view()).first(bytes);
    handle_dump_reply(reply);
    return;
  }
  if (!delivered || code == CompletionCode::Overflow) [[unlikely]] {
    // A transfer error, or a packet larger than any Sahara packet: dropped.
    ++stats_.ignored_packets;
    repost();
    return;
  }
  Held packet;
  packet.length = bytes;
  const uint32_t copy = bytes < sizeof(packet.bytes) ? bytes : static_cast<uint32_t>(sizeof(packet.bytes));
  ByteView(packet.bytes).first(copy).copy_from(ConstByteView(receive_.view()).first(copy));
  repost();
  if (data_elements_ > 0) {
    // Image data is still in flight: answer when it has completed (the device sends one request at a time, so one is enough).
    if (has_held_) [[unlikely]] {
      ++stats_.ignored_packets;
      return;
    }
    held_ = packet;
    has_held_ = true;
    return;
  }
  if (packet.length > sizeof(packet.bytes)) [[unlikely]] {
    ++stats_.ignored_packets;   // no Sahara packet is longer than HELLO
    return;
  }
  handle_packet(ConstByteView(packet.bytes).first(packet.length));
}

void QcomAicSahara::repost() {
  if (receive_posted_ || state_ == State::Closed) return;
  if (mhi_.post_receive(kChannelDown, QcomAicMhi::Buffer{receive_.bus(), kSaharaPacketMax, kCookieReceive}) == MhiStatus::Ok) {
    receive_posted_ = true;
    return;
  }
  ++stats_.send_failures;   // the channel is going away; nothing more arrives
}

void QcomAicSahara::data_completed() {
  if (stream_left_ > 0) {
    // AIC200 (8.4): the previous packet completed; the next one.
    const uint32_t sent = stream_left_ < kSaharaPacketMax ? static_cast<uint32_t>(stream_left_) : kSaharaPacketMax;
    stream_offset_ += sent;
    stream_left_ -= sent;
    if (stream_left_ > 0) {
      if (!send_data_chunk()) [[unlikely]] {
        stream_left_ = 0;
        send_reset();
      }
      return;
    }
  }
  if (has_held_) {
    has_held_ = false;
    if (held_.length > sizeof(held_.bytes)) [[unlikely]] {
      ++stats_.ignored_packets;
      return;
    }
    const Held packet = held_;
    handle_packet(ConstByteView(packet.bytes).first(packet.length));
  }
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Packets (8.4)

void QcomAicSahara::handle_packet(ConstByteView packet) {
  ByteReader header(packet);
  const uint32_t cmd = header.le32();
  const uint32_t length = header.le32();
  if (!header.ok() || length != packet.size()) [[unlikely]] {
    ++stats_.ignored_packets;
    return;
  }
  switch (static_cast<reg::SaharaCmd>(cmd)) {
    case reg::SaharaCmd::Hello:
      handle_hello(packet);
      return;
    case reg::SaharaCmd::ReadData:
      handle_read_data(packet);
      return;
    case reg::SaharaCmd::EndOfImage:
      handle_end_of_image(packet);
      return;
    case reg::SaharaCmd::MemDebug64:
      handle_mem_debug64(packet);
      return;
    case reg::SaharaCmd::DoneResp:
    case reg::SaharaCmd::ResetResp:
      return;   // ignored by the host (8.4)
    default:
      ++stats_.ignored_packets;   // MEM_DEBUG (32-bit), READ_DATA64 and the rest: not handled (8.4 step 5)
      return;
  }
}

void QcomAicSahara::handle_hello(ConstByteView packet) {
  ByteReader r(packet);
  (void)r.skip(8);
  const uint32_t version = r.le32();
  (void)r.le32();   // version_compatible
  (void)r.le32();   // max_length
  const uint32_t mode = r.le32();
  if (packet.size() != kSaharaHelloLength || !r.ok() || version != kSaharaVersion || mode > static_cast<uint32_t>(SaharaMode::MemoryDebug))
      [[unlikely]] {
    ++stats_.ignored_packets;
    return;
  }
  ++stats_.hellos;
  uint8_t reply[kSaharaHelloLength] = {};
  ByteWriter w{ByteView(reply)};
  w.le32(cmd_value(reg::SaharaCmd::HelloResp));
  w.le32(kSaharaHelloLength);
  w.le32(kSaharaVersion);   // version
  w.le32(kSaharaVersion);   // version_compatible
  w.le32(0);                // status
  w.le32(mode);             // the HELLO's mode, echoed
  (void)send_packet(ConstByteView(reply));
}

void QcomAicSahara::handle_read_data(ConstByteView packet) {
  ByteReader r(packet);
  (void)r.skip(8);
  const uint32_t id = r.le32();
  const uint32_t offset = r.le32();
  const uint32_t length = r.le32();
  if (packet.size() != kSaharaReadDataLength || !r.ok()) [[unlikely]] {
    ++stats_.ignored_packets;
    return;
  }
  if (image_.has_value() && image_id_ != id) [[unlikely]] {
    send_reset();   // a different image is open
    return;
  }
  if (!image_.has_value() && !load_image(id)) {
    ++stats_.missing_images;
    stats_.last_missing_image = id;
    send_reset();   // no such image in the family's table, no file, or it could not be read: the device decides (8.3)
    return;
  }
  const uint64_t size = image_.value().size();
  // Zero bytes cannot be sent as an MHI transfer: answered like any range the host cannot serve.
  if (length == 0 || (!config_.sahara_streaming && length > kSaharaReadMaxNonStreaming) || offset >= size || length > size - offset) [[unlikely]] {
    send_reset();
    return;
  }
  const ConstByteView image = image_.value().view();
  if (config_.sahara_streaming) {
    stream_offset_ = offset;
    stream_left_ = length;
    if (!send_data_chunk()) [[unlikely]] {
      stream_left_ = 0;
      send_reset();
      return;
    }
  } else {
    // AIC100 (8.4, 16.6): the whole reply as one transfer, chained 0xffff-byte elements.
    data_.view().first(length).copy_from(image.subview(offset, length));
    data_.clean();
    QcomAicMhi::Buffer chain[kSaharaChainElements];
    uint32_t elements = 0;
    for (uint32_t at = 0; at < length; at += kSaharaPacketMax) {
      const uint32_t bytes = length - at < kSaharaPacketMax ? length - at : kSaharaPacketMax;
      chain[elements] = QcomAicMhi::Buffer{data_.bus() + at, bytes, kCookieData | elements};
      ++elements;
    }
    if (mhi_.queue(kChannelUp, ArrayView<const QcomAicMhi::Buffer>(chain, elements)) != MhiStatus::Ok) [[unlikely]] {
      ++stats_.send_failures;
      send_reset();
      return;
    }
    data_elements_ = elements;
  }
  ++stats_.reads_served;
  stats_.bytes_served += length;
}

bool QcomAicSahara::send_data_chunk() {
  const uint32_t bytes = stream_left_ < kSaharaPacketMax ? static_cast<uint32_t>(stream_left_) : kSaharaPacketMax;
  ConstByteView part;
  if (!image_.has_value() || !image_.value().view().try_subview(stream_offset_, bytes, &part)) [[unlikely]] return false;
  data_.view().first(bytes).copy_from(part);
  data_.clean();
  const QcomAicMhi::Buffer one{data_.bus(), bytes, kCookieData};
  if (mhi_.queue(kChannelUp, ArrayView<const QcomAicMhi::Buffer>(&one, 1)) != MhiStatus::Ok) [[unlikely]] {
    ++stats_.send_failures;
    return false;
  }
  data_elements_ = 1;
  return true;
}

void QcomAicSahara::handle_end_of_image(ConstByteView packet) {
  ByteReader r(packet);
  (void)r.skip(8);
  const uint32_t id = r.le32();
  const uint32_t status = r.le32();
  if (packet.size() != kSaharaEndOfImageLength || !r.ok()) [[unlikely]] {
    ++stats_.ignored_packets;
    return;
  }
  if (image_.has_value() && image_id_ != id) [[unlikely]] {
    ++stats_.ignored_packets;   // the end of an image that is not the open one
    return;
  }
  close_image();
  if (status != 0) {
    ++stats_.images_failed;   // nothing is sent for a nonzero status (8.4 step 3)
    return;
  }
  ++stats_.images_done;
  send_simple(reg::SaharaCmd::Done, kSaharaDoneLength);
}

bool QcomAicSahara::load_image(uint32_t id) {
  const StringView file = sahara_image_file(config_, id);
  if (file.empty() || !firmware_) return false;
  ByteBuffer& image = image_.emplace(allocator_);
  if (!firmware_->read(file, image) || image.size() == 0) {
    image_.reset();
    return false;
  }
  image_id_ = id;
  return true;
}

void QcomAicSahara::close_image() {
  image_.reset();
  image_id_ = kNoImage;
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Memory dump (8.5)

void QcomAicSahara::handle_mem_debug64(ConstByteView packet) {
  ByteReader r(packet);
  (void)r.skip(8);
  const uint64_t table_address = r.le64();
  const uint64_t table_length = r.le64();
  if (packet.size() != kSaharaMemDebug64Length || !r.ok() || table_length == 0 || table_length % kSaharaDumpTableEntryBytes != 0) [[unlikely]] {
    ++stats_.ignored_packets;
    return;
  }
  if (table_length > kSaharaPacketMax || !dumps_) [[unlikely]] {
    // Larger than one receive buffer, or nowhere to keep a dump: discarded.
    ++stats_.dumps_abandoned;
    send_reset();
    return;
  }
  uint8_t request[kSaharaMemRead64Length] = {};
  ByteWriter w{ByteView(request)};
  w.le32(cmd_value(reg::SaharaCmd::MemRead64));
  w.le32(kSaharaMemRead64Length);
  w.le64(table_address);
  w.le64(table_length);
  dump_table_.clear();
  dump_requested_ = static_cast<uint32_t>(table_length);
  state_ = State::DumpTable;
  if (!send_packet(ConstByteView(request))) [[unlikely]] {
    state_ = State::Image;
    ++stats_.dumps_abandoned;
    send_reset();
  }
}

void QcomAicSahara::handle_dump_reply(ConstByteView reply) {
  // Every reply must be exactly the length asked for; a 0x10-byte one is the device's END_OF_IMAGE error packet (or malformed): either way the dump
  // is abandoned (8.5 step 2).
  if (reply.size() != dump_requested_) [[unlikely]] {
    repost();
    finish_dump(false);
    return;
  }
  if (state_ == State::DumpTable) {
    const bool kept = dump_table_.append(reply);
    repost();
    if (!kept || !parse_dump_table(dump_table_.view())) [[unlikely]] {
      finish_dump(false);
      return;
    }
    request_dump_chunk();
    return;
  }
  const bool kept = dumps_->append(reply);
  repost();
  if (!kept) [[unlikely]] {
    finish_dump(false);
    return;
  }
  dump_entry_left_ -= reply.size();
  dump_entry_address_ += reply.size();
  request_dump_chunk();
}

bool QcomAicSahara::parse_dump_table(ConstByteView table) {
  const uint32_t entries = static_cast<uint32_t>(table.size() / kSaharaDumpTableEntryBytes);
  // 8.5 step 3: the whole size with overflow checks (header, table, every entry's data).
  uint64_t total = kSaharaDumpHeaderBytes + table.size();
  for (uint32_t i = 0; i < entries; ++i) {
    ByteReader r(table.subview(uint64_t{i} * kSaharaDumpTableEntryBytes, kSaharaDumpTableEntryBytes));
    (void)r.le64();
    (void)r.le64();
    const uint64_t length = r.le64();
    if (__builtin_add_overflow(total, length, &total)) [[unlikely]] return false;
  }
  if (!dumps_->begin(total)) [[unlikely]] return false;
  dump_begun_ = true;
  // The dump file (a host convention): magic, version, the whole size, the table size; then the entries with their strings NUL-terminated.
  uint8_t header[kSaharaDumpHeaderBytes] = {};
  ByteWriter w{ByteView(header)};
  w.le64(kSaharaDumpMagic);
  w.le64(kSaharaDumpVersion);
  w.le64(total);
  w.le64(table.size());
  if (!dumps_->append(ConstByteView(header))) [[unlikely]] return false;
  for (uint32_t i = 0; i < entries; ++i) {
    uint8_t entry[kSaharaDumpTableEntryBytes];
    ByteView(entry).copy_from(table.subview(uint64_t{i} * kSaharaDumpTableEntryBytes, kSaharaDumpTableEntryBytes));
    entry[24 + 19] = 0;   // description[20] at 24
    entry[44 + 19] = 0;   // filename[20] at 44
    if (!dumps_->append(ConstByteView(entry))) [[unlikely]] return false;
  }
  dump_entries_ = entries;
  dump_entry_ = 0;
  ByteReader first(table.first(kSaharaDumpTableEntryBytes));
  (void)first.le64();
  dump_entry_address_ = first.le64();
  dump_entry_left_ = first.le64();
  state_ = State::DumpData;
  return true;
}

void QcomAicSahara::request_dump_chunk() {
  // Skip finished (and empty) entries; when none is left the dump is complete.
  while (dump_entry_left_ == 0) {
    if (++dump_entry_ >= dump_entries_) {
      finish_dump(true);
      return;
    }
    ByteReader r(dump_table_.view().subview(uint64_t{dump_entry_} * kSaharaDumpTableEntryBytes, kSaharaDumpTableEntryBytes));
    (void)r.le64();
    dump_entry_address_ = r.le64();
    dump_entry_left_ = r.le64();
  }
  dump_requested_ = sahara_dump_chunk(dump_entry_left_);
  uint8_t request[kSaharaMemRead64Length] = {};
  ByteWriter w{ByteView(request)};
  w.le32(cmd_value(reg::SaharaCmd::MemRead64));
  w.le32(kSaharaMemRead64Length);
  w.le64(dump_entry_address_);
  w.le64(dump_requested_);
  if (!send_packet(ConstByteView(request))) [[unlikely]] finish_dump(false);
}

void QcomAicSahara::finish_dump(bool complete) {
  // 8.5 step 5 (and every abandoned dump): RESET leaves dump mode; then the result is published or dropped.
  state_ = State::Image;
  send_reset();
  if (dump_begun_) dumps_->end(complete);
  dump_begun_ = false;
  dump_table_.clear();
  if (complete) {
    ++stats_.dumps_complete;
  } else {
    ++stats_.dumps_abandoned;
  }
}

// --------------------------------------------------------------------------------------------------------------------------------------------------
// Sending

bool QcomAicSahara::send_packet(ConstByteView packet) {
  uint32_t slot = kPacketSlots;
  for (uint32_t i = 0; i < kPacketSlots; ++i) {
    if (!slot_busy_[i]) {
      slot = i;
      break;
    }
  }
  if (slot == kPacketSlots || packet.empty() || packet.size() > kPacketSlotBytes) [[unlikely]] {
    ++stats_.send_failures;
    return false;
  }
  ByteView area = packets_.view().subview(uint64_t{slot} * kPacketSlotBytes, kPacketSlotBytes);
  area.first(packet.size()).copy_from(packet);
  driver::dma_clean(area);
  slot_busy_[slot] = true;
  const QcomAicMhi::Buffer one{packets_.bus() + uint64_t{slot} * kPacketSlotBytes, static_cast<uint32_t>(packet.size()), kCookiePacket | slot};
  if (mhi_.queue(kChannelUp, ArrayView<const QcomAicMhi::Buffer>(&one, 1)) != MhiStatus::Ok) [[unlikely]] {
    slot_busy_[slot] = false;
    ++stats_.send_failures;
    return false;
  }
  return true;
}

void QcomAicSahara::send_simple(reg::SaharaCmd cmd, uint32_t length) {
  uint8_t packet[8];
  ByteWriter w{ByteView(packet)};
  w.le32(cmd_value(cmd));
  w.le32(length);
  (void)send_packet(ConstByteView(packet));
}

void QcomAicSahara::send_reset() {
  ++stats_.resets_sent;
  send_simple(reg::SaharaCmd::Reset, kSaharaResetLength);
}

}  // namespace hardware::qcom_aic
