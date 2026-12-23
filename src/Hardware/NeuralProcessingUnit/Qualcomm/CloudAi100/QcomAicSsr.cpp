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

#include "Hardware/NeuralProcessingUnit/Qualcomm/CloudAi100/QcomAicSsr.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::qcom_aic {

namespace {
constexpr uint32_t kUp = reg::kChannelSsr, kDown = reg::kChannelSsr + 1;
template <uint64_t N>
void text(ConstByteView field, char (&out)[N]) {
  uint64_t i = 0;
  for (; i + 1 < N && i < field.size() && field[i] != 0; ++i) out[i] = static_cast<char>(field[i]);
  for (; i < N; ++i) out[i] = '\0';
}
}  // namespace

namespace ssr {
bool decode_header(ConstByteView message, Header* out) {
  ByteReader r(message);
  out->command = r.le32();
  out->length = r.le32();
  out->dbc_id = r.le32();
  return r.ok();
}

bool decode_table_entry(ConstByteView bytes, TableEntry* out) {
  ByteReader r(bytes);
  out->save_perf = r.le64();
  out->base = r.le64();
  out->bytes = r.le64();
  const ConstByteView description = r.take(20), file_name = r.take(20);
  if (!r.ok()) [[unlikely]] return false;
  text(description, out->description);
  text(file_name, out->file_name);
  return true;
}
}  // namespace ssr

QcomAicSsr::QcomAicSsr(QcomAicMhi& mhi, QcomAicDataPath& data, allocators::IAllocator& allocator, IQcomAicDumpSink* sink)
    : mhi_(mhi), data_(data), allocator_(allocator), sink_(sink) {}

MhiStatus QcomAicSsr::open() {
  kernel::ScopedMutex lock(mutex_);
  if (open_) [[unlikely]] return MhiStatus::BadArgument;
  if (!small_.allocate(allocator_, ssr::kMessageBytes, kCacheLineBytes) ||
      !transmit_.allocate(allocator_, uint64_t{ssr::kMessageBytes} * kTransmitSlots, kCacheLineBytes)) [[unlikely]] {
    small_.release();
    transmit_.release();
    return MhiStatus::NoMemory;
  }
  const MhiStatus status = mhi_.post_receive(kDown, QcomAicMhi::Buffer{small_.bus(), ssr::kMessageBytes, kCookieSmall});
  if (status != MhiStatus::Ok) [[unlikely]] {
    small_.release();
    transmit_.release();
    return status;
  }
  small_posted_ = true;
  open_ = true;
  return MhiStatus::Ok;
}

void QcomAicSsr::close() {
  // Called once the channel was reset or the card was reset (15.3): the device no longer writes into these buffers.
  kernel::ScopedMutex lock(mutex_);
  if (phase_ != Phase::Idle) {
    abandon_dump();
    ++counters_.dumps_abandoned;
  }
  open_ = false;
  halted_ = false;
  small_posted_ = large_posted_ = false;
  for (bool& busy : slot_busy_) busy = false;
  small_.release();
  large_.release();
  transmit_.release();
}

QcomAicSsr::Counters QcomAicSsr::counters() {
  kernel::ScopedMutex lock(mutex_);
  return counters_;
}

bool QcomAicSsr::dumping() {
  kernel::ScopedMutex lock(mutex_);
  return phase_ != Phase::Idle;
}

int32_t QcomAicSsr::dump_dbc() {
  kernel::ScopedMutex lock(mutex_);
  return phase_ != Phase::Idle ? static_cast<int32_t>(dump_dbc_) : -1;
}

void QcomAicSsr::on_transfer(uint32_t channel, uint64_t cookie, uint32_t bytes, CompletionCode code) {
  kernel::ScopedMutex lock(mutex_);
  if (!open_) return;
  if (channel == kUp) {
    if (cookie >= kCookieTransmit && cookie < kCookieTransmit + kTransmitSlots) slot_busy_[cookie - kCookieTransmit] = false;
    return;
  }
  if (channel != kDown) return;
  const bool large = cookie == kCookieLarge;
  if (!large && cookie != kCookieSmall) return;
  (large ? large_posted_ : small_posted_) = false;
  if (code == CompletionCode::Invalid) return;   // the channel was reset: nothing is posted again
  driver::DmaBuffer& buffer = large ? large_ : small_;
  const bool delivered = code == CompletionCode::Eot || code == CompletionCode::Success;
  if (delivered && buffer.valid() && bytes <= buffer.size()) {
    buffer.invalidate();
    handle(ConstByteView(buffer.view()).first(bytes), large);
  } else {
    ++counters_.dropped;
  }
  // The large buffer is freed once the device has given it back and no dump needs it.
  if (large && !large_posted_ && phase_ != Phase::Table && phase_ != Phase::Regions) large_.release();
  repost();
}

void QcomAicSsr::repost() {
  if (halted_) return;
  if (phase_ == Phase::Table || phase_ == Phase::Regions) {
    if (!large_posted_ && large_.valid()) {
      if (mhi_.post_receive(kDown, QcomAicMhi::Buffer{large_.bus(), kDumpBufferBytes, kCookieLarge}) == MhiStatus::Ok) large_posted_ = true;
      else [[unlikely]] fail_dump();
    }
    return;
  }
  if (!small_posted_) {
    if (mhi_.post_receive(kDown, QcomAicMhi::Buffer{small_.bus(), ssr::kMessageBytes, kCookieSmall}) == MhiStatus::Ok) small_posted_ = true;
    else [[unlikely]] ++counters_.dropped;
  }
}

void QcomAicSsr::handle(ConstByteView message, bool) {
  ssr::Header h;
  // 15.4 step 1: messages with a DBC of 16 or more are dropped, and so is one whose header does not fit what arrived.
  if (!ssr::decode_header(message, &h) || h.dbc_id >= dbc::kCount) [[unlikely]] {
    ++counters_.dropped;
    return;
  }
  if (h.command == ssr::kMemoryReadRsp) {
    on_read_response(h, message);   // its length is checked there: a bad one fails the dump
    return;
  }
  if (h.length < ssr::kHeaderBytes || h.length > message.size()) [[unlikely]] {
    ++counters_.dropped;
    return;
  }
  const ConstByteView body = message.first(h.length);
  if (h.length > ssr::kMessageBytes) [[unlikely]] {   // step 1: len above 32
    ++counters_.dropped;
    return;
  }
  switch (h.command) {
    case ssr::kSsrEvent:
      if (h.length < ssr::kHeaderBytes + 4) [[unlikely]] break;
      on_event(h, ByteReader(body.subview(ssr::kHeaderBytes)).le32());
      return;
    case ssr::kDebugTransferInfo:
      if (h.length < 32) [[unlikely]] break;
      on_transfer_info(h, body);
      return;
    case ssr::kDebugTransferDoneRsp:
      if (h.length < ssr::kHeaderBytes + 4) [[unlikely]] break;
      on_done_response(h, body);
      return;
    default: break;
  }
  ++counters_.dropped;
}

bool QcomAicSsr::send(uint32_t command, uint32_t dbc_id, ArrayView<const uint64_t> words64, uint32_t word32) {
  if (halted_) [[unlikely]] return false;
  uint32_t slot = kTransmitSlots;
  for (uint32_t i = 0; i < kTransmitSlots && slot == kTransmitSlots; ++i)
    if (!slot_busy_[i]) slot = i;
  if (slot == kTransmitSlots || !transmit_.valid()) [[unlikely]] return false;
  const uint32_t length = ssr::kHeaderBytes + 4 + 8 * static_cast<uint32_t>(words64.size());
  if (length > ssr::kMessageBytes) [[unlikely]] return false;
  ByteView out = transmit_.view().subview(uint64_t{slot} * ssr::kMessageBytes, ssr::kMessageBytes);
  ByteWriter w(out);
  w.le32(command);
  w.le32(length);   // the whole message, header included (MEMORY_READ 32, the others 16: 15.4)
  w.le32(dbc_id);
  w.le32(word32);
  for (uint64_t v : words64) w.le64(v);
  if (!w.ok()) [[unlikely]] return false;
  driver::dma_clean(out);
  slot_busy_[slot] = true;
  const QcomAicMhi::Buffer b{transmit_.bus() + uint64_t{slot} * ssr::kMessageBytes, length, kCookieTransmit + slot};
  if (mhi_.queue(kUp, ArrayView<const QcomAicMhi::Buffer>(&b, 1)) != MhiStatus::Ok) [[unlikely]] {
    slot_busy_[slot] = false;
    return false;
  }
  return true;
}

void QcomAicSsr::on_event(const ssr::Header& h, uint32_t event) {
  ++counters_.events;
  uint32_t answer = event;
  bool power_up = false;
  switch (event) {
    case ssr::kBeforeShutdown: data_.set_ssr_state(h.dbc_id, DbcState::BeforeShutdown); break;   // under SSR, released
    case ssr::kAfterShutdown: data_.set_ssr_state(h.dbc_id, DbcState::AfterShutdown); break;
    case ssr::kBeforePowerUp: data_.set_ssr_state(h.dbc_id, DbcState::BeforePowerUp); break;
    case ssr::kAfterPowerUp:
      if (phase_ != Phase::Idle && dump_dbc_ == h.dbc_id) {
        abandon_dump();   // a dump of this DBC is still downloading: abandoned, and the event refused
        ++counters_.dumps_abandoned;
        answer = ssr::kNack;
      } else {
        power_up = true;
      }
      break;
    default: answer = ssr::kNack; break;   // NACK or an unknown event
  }
  counters_.nacks += answer == ssr::kNack;
  if (!send(ssr::kSsrEventRsp, h.dbc_id, ArrayView<const uint64_t>(), answer)) [[unlikely]] ++counters_.dropped;
  // After a non-NACK AFTER_POWER_UP the DBC leaves SSR and is IDLE again.
  if (power_up) data_.set_ssr_state(h.dbc_id, DbcState::AfterPowerUp);
}

void QcomAicSsr::on_transfer_info(const ssr::Header& h, ConstByteView message) {
  ++counters_.dumps_offered;
  ByteReader r(message.subview(ssr::kHeaderBytes));
  (void)r.le32();   // resv
  const uint64_t address = r.le64(), bytes = r.le64();
  // 15.4 step 3: NACK unless the DBC is in BEFORE_POWER_UP, the table is a nonzero multiple of 64 bytes, and the buffers could be had.
  bool ack = r.ok() && phase_ == Phase::Idle && sink_ && data_.state(h.dbc_id) == DbcState::BeforePowerUp && bytes != 0 &&
             bytes % ssr::kTableEntryBytes == 0 && bytes <= kMaxTableBytes;
  if (ack) {
    table_.emplace(allocator_);
    ack = table_.value().reserve_more(bytes) && (large_.valid() || large_.allocate(allocator_, kDumpBufferBytes, kCacheLineBytes));
  }
  if (ack && !large_posted_) {
    // The large buffer is posted before the ACK so that no answer of the device can find no buffer.
    ack = mhi_.post_receive(kDown, QcomAicMhi::Buffer{large_.bus(), kDumpBufferBytes, kCookieLarge}) == MhiStatus::Ok;
    large_posted_ = ack;
  }
  if (!ack) {
    table_.reset();
    ++counters_.dumps_refused;
    if (!send(ssr::kDebugTransferInfoRsp, h.dbc_id, ArrayView<const uint64_t>(), ssr::kNackAnswer)) [[unlikely]] ++counters_.dropped;
    return;
  }
  phase_ = Phase::Table;
  dump_dbc_ = h.dbc_id;
  table_address_ = address;
  table_bytes_ = bytes;
  entry_ = offset_ = requested_ = 0;
  sink_begun_ = false;
  if (!send(ssr::kDebugTransferInfoRsp, h.dbc_id, ArrayView<const uint64_t>(), ssr::kAck) || !request_next()) [[unlikely]] fail_dump();
}

bool QcomAicSsr::request_next() {
  if (phase_ == Phase::Table) {
    if (offset_ < table_bytes_) {
      const uint64_t left = table_bytes_ - offset_;
      requested_ = left < kReadChunkBytes ? left : kReadChunkBytes;
      const uint64_t words[] = {table_address_ + offset_, requested_};
      return send(ssr::kMemoryRead, dump_dbc_, ArrayView<const uint64_t>(words, 2), 0);
    }
    // The table is in: every entry needs a nonzero length; the file is the header, the table, then the regions.
    const ConstByteView table = table_.value().view();
    uint64_t total = ssr::kDumpHeaderBytes + table_bytes_;
    for (uint64_t at = 0; at < table.size(); at += ssr::kTableEntryBytes) {
      ssr::TableEntry e;
      if (!ssr::decode_table_entry(table.subview(at, ssr::kTableEntryBytes), &e) || e.bytes == 0) [[unlikely]] return false;
      if (__builtin_add_overflow(total, e.bytes, &total)) [[unlikely]] return false;
    }
    if (!sink_->begin(total)) [[unlikely]] return false;
    sink_begun_ = true;
    uint8_t header[ssr::kDumpHeaderBytes];
    ByteWriter w{ByteView(header)};
    w.le64(ssr::kDumpMagic);
    w.le64(ssr::kDumpVersion);
    w.le64(total);
    w.le64(table_bytes_);
    if (!sink_->append(ConstByteView(header)) || !sink_->append(table)) [[unlikely]] return false;
    phase_ = Phase::Regions;
    entry_ = 0;
    offset_ = 0;
  }
  if (phase_ != Phase::Regions) [[unlikely]] return false;
  const ConstByteView table = table_.value().view();
  const uint64_t entries = table.size() / ssr::kTableEntryBytes;
  while (entry_ < entries) {
    ssr::TableEntry e;
    if (!ssr::decode_table_entry(table.subview(entry_ * ssr::kTableEntryBytes, ssr::kTableEntryBytes), &e)) [[unlikely]] return false;
    if (offset_ < e.bytes) {
      const uint64_t left = e.bytes - offset_;
      requested_ = left < kReadChunkBytes ? left : kReadChunkBytes;
      uint64_t address = 0;
      if (__builtin_add_overflow(e.base, offset_, &address)) [[unlikely]] return false;
      const uint64_t words[] = {address, requested_};
      return send(ssr::kMemoryRead, dump_dbc_, ArrayView<const uint64_t>(words, 2), 0);
    }
    ++entry_;
    offset_ = 0;
  }
  // 15.4 step 4: everything read: DEBUG_TRANSFER_DONE, and the small buffer posted again.
  phase_ = Phase::Done;
  requested_ = 0;
  return send(ssr::kDebugTransferDone, dump_dbc_, ArrayView<const uint64_t>(), 0);
}

void QcomAicSsr::on_read_response(const ssr::Header& h, ConstByteView message) {
  if (phase_ != Phase::Table && phase_ != Phase::Regions) [[unlikely]] {
    ++counters_.dropped;   // no read in flight
    return;
  }
  // 15.4 step 3: the DBC under SSR, a length within the buffer, data no more than what was asked for (and some).
  const uint64_t data = h.length >= ssr::kReadResponsePrefix ? h.length - ssr::kReadResponsePrefix : 0;
  if (h.dbc_id != dump_dbc_ || h.length > kDumpBufferBytes || h.length > message.size() || data == 0 || data > requested_) [[unlikely]] {
    fail_dump();
    return;
  }
  const ConstByteView bytes = message.subview(ssr::kReadResponsePrefix, data);
  bool ok = true;
  if (phase_ == Phase::Table) ok = table_.value().append(bytes);
  else ok = sink_->append(bytes);
  offset_ += data;
  if (!ok || !request_next()) [[unlikely]] fail_dump();
}

void QcomAicSsr::on_done_response(const ssr::Header& h, ConstByteView message) {
  if (phase_ != Phase::Done || h.dbc_id != dump_dbc_) [[unlikely]] {
    ++counters_.dropped;
    return;
  }
  const uint32_t ret = ByteReader(message.subview(ssr::kHeaderBytes)).le32();
  // Published with ret 0, discarded otherwise.
  sink_->end(ret == 0);
  sink_begun_ = false;
  ++(ret == 0 ? counters_.dumps_published : counters_.dumps_discarded);
  phase_ = Phase::Idle;
  table_.reset();
}

void QcomAicSsr::abandon_dump() {
  if (sink_begun_) sink_->end(false);
  sink_begun_ = false;
  phase_ = Phase::Idle;
  table_.reset();
  if (!large_posted_) large_.release();   // a posted buffer stays until the device gives it back
}

void QcomAicSsr::fail_dump() {
  abandon_dump();
  ++counters_.dumps_failed;
  ++counters_.soc_resets;
  halted_ = true;
  mhi_.soc_reset();   // 15.6: an SSR dump failure resets the SoC
}

}  // namespace hardware::qcom_aic
