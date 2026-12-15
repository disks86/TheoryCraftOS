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

#include "Hardware/NeuralProcessingUnit/AMD/Compiler/AieConfiguration.hpp"

namespace hardware::aie {

namespace {
constexpr uint32_t kShimBd = 0x1D000, kShimBdSize = 0x20, kShimReceive = 0x1D200, kShimSend = 0x1D210, kChannelSize = 8;

uint32_t word_at(ConstByteView bytes, uint64_t offset) {
  return uint32_t{bytes[offset]} | uint32_t{bytes[offset + 1]} << 8 | uint32_t{bytes[offset + 2]} << 16 | uint32_t{bytes[offset + 3]} << 24;
}
// The formats' checksum: the complement of the sum of the words from `from` to `to` (byte offsets).
uint32_t checksum(ConstByteView bytes, uint64_t from, uint64_t to) {
  uint32_t sum = 0;
  for (uint64_t at = from; at < to; at += 4) sum += word_at(bytes, at);
  return ~sum;
}
}  // namespace

void ConfigurationWriter::write(uint32_t address, uint32_t value) { put(0x00020103), put(address), put(value); }

void ConfigurationWriter::write_masked(uint32_t address, uint32_t mask, uint32_t value) { put(0x00030102), put(address), put(mask), put(value); }

void ConfigurationWriter::mark() { put(0x00000111); }

void ConfigurationWriter::write_block(uint32_t address, ConstByteView data) {
  const uint64_t words = data.size() / 4;
  if (data.size() % 4 != 0 || words > 0xFFFF) [[unlikely]] {
    ok_ = false;
    return;
  }
  // The firmware copies the data with a DMA engine, so it must start at a multiple of 16 bytes: empty commands go in front. The payload length has 8 bits;
  // 255 says that the next word has it.
  constexpr uint32_t kFileHeader = 5 * 4;
  const bool is_long = words + 2 >= 0xFF;
  const uint64_t data_at = kFileHeader + commands_.size() + (is_long ? 16 : 12);
  for (uint64_t pad = (16 - data_at % 16) % 16; pad != 0; pad -= 4) mark();
  if (is_long) put(0x00FF0105), put(static_cast<uint32_t>(words + 2));
  else put(static_cast<uint32_t>(words + 2) << 16 | 0x0105);
  put(0), put(address);
  ok_ = ok_ && commands_.append(data);
}

bool ConfigurationWriter::finish(ByteBuffer& out) const {
  constexpr uint32_t kDataStart = 0x150, kTable = 0x10, kImage = 0x90, kPartition = 0xD0, kData = kDataStart;
  const uint64_t commands = commands_.size() / 4, padded = (commands + 5 + 3) & ~uint64_t{3};
  if (!ok_ || out.size() % 4 != 0 || padded > 0xFFFFFF || !out.reserve_more(kDataStart + padded * 4)) [[unlikely]] return false;
  const uint64_t start = out.size();
  bool ok = out.put_zeros(kDataStart);
  const auto set = [&](uint32_t offset, uint32_t value) { ok = ok && out.patch32(start + offset, value); };
  const auto close = [&](uint32_t from, uint32_t at) { set(at, checksum(out.view(), start + from, start + at)); };
  // The pattern that tells how wide the bus is that loads the file.
  set(0x00, 0x000000DD), set(0x04, 0x11223344), set(0x08, 0x55667788), set(0x0C, 0x99AABBCC);
  // The table of contents: version, one image (at word 0x24) with one partition (at word 0x34), the device's id code.
  set(0x10, 0x00040000), set(0x14, 1), set(0x18, 0x24), set(0x1C, 1), set(0x20, 0x34), set(0x28, 0x14CA8093);
  set(0x38, 0x50504449), set(0x3C, 0x00201020), set(0x40, 0x30), set(0x54, 1);
  close(kTable, 0x8C);
  // The image: its first partition, one of them, its name ("aie_image") and id.
  set(0x90, 0x34), set(0x94, 1), set(0xA0, 0x5F656961), set(0xA4, 0x67616D69), set(0xA8, 0x00000065), set(0xB0, 0x1C000000), set(0xC8, 0xFFFFFFFF);
  close(kImage, 0xCC);
  // The partition: its length in words (encrypted, without the padding, in all), no load address, where it starts, and that it holds configuration commands.
  const uint32_t length = static_cast<uint32_t>(padded), used = static_cast<uint32_t>(commands + 5);
  set(0xD0, length), set(0xD4, used), set(0xD8, length), set(0xE8, 0xFFFFFFFF), set(0xEC, 0xFFFFFFFF), set(0xF0, kDataStart / 4);
  set(0xF4, 0x02000006), set(0xF8, 1);
  close(kPartition, 0x14C);
  // The commands, after a header of their own: its length, "CDO", the version, the number of words, the checksum.
  ok = ok && out.put32(4) && out.put32(0x004F4443) && out.put32(0x200) && out.put32(used - 5) && out.put32(0);
  if (!ok) [[unlikely]] return false;
  close(kData, kData + 16);
  ok = ok && out.append(commands_.view());
  for (uint64_t i = commands + 5; i < padded; ++i) ok = ok && out.put32(0);
  return ok;
}

void TransactionWriter::write(uint32_t address, uint32_t value) {
  put(0), put(0), put(address), put(0), put(value), put(0x18);
  ++count_;
}

void TransactionWriter::describe(uint32_t column, uint32_t bd, const ShimTransfer& transfer, uint32_t next) {
  if (column >= columns_ || bd >= 16 || transfer.bytes == 0 || transfer.bytes % 4 != 0 || transfer.times == 0 || transfer.times > kMostTimes ||
      (transfer.times > 1 && (transfer.step == 0 || transfer.step > kMostStep || transfer.step % 4 != 0))) [[unlikely]] {
    ok_ = false;
    return;
  }
  const uint32_t address = tile_address(column, kShimRow, kShimBd + bd * kShimBdSize);
  put(1), put(0), put(address), put(0x30);
  put(transfer.bytes / 4);                // the length in words
  put(0), put(0);                         // the address: written by the next operation
  put(0);
  put(0xC0000000);                        // the longest bursts
  put(0x02000000);                        // memory attributes: normal, not cached
  put(transfer.times > 1 ? (transfer.times - 1) << 20 | (transfer.step / 4 - 1) : 0);
  put(0x02000000 | (next < 16 ? next << 27 | 1u << 26 : 0));  // valid, and what follows
  ++count_;
  // The firmware adds the argument's address to the offset and writes the sum into the descriptor.
  put(0x81), put(0x30), put(0), put(0), put(0), put(0), put(address + 4), put(0), put(transfer.argument), put(0);
  put(static_cast<uint32_t>(transfer.offset)), put(static_cast<uint32_t>(transfer.offset >> 32));
  ++count_;
}

void TransactionWriter::send(uint32_t column, uint32_t channel, uint32_t bd, uint32_t times) {
  if (column >= columns_ || channel > 1 || bd >= 16 || times == 0 || times > 256) [[unlikely]] {
    ok_ = false;
    return;
  }
  write(tile_address(column, kShimRow, kShimSend + channel * kChannelSize + 4), (times - 1) << 16 | bd);
}

void TransactionWriter::receive(uint32_t column, uint32_t channel, uint32_t bd) {
  if (column >= columns_ || channel > 1 || bd >= 16) [[unlikely]] {
    ok_ = false;
    return;
  }
  // Who gets the channel's "done" token: controller 15, the one the shim's control route leads to.
  const uint32_t control = tile_address(column, kShimRow, kShimReceive + channel * kChannelSize);
  put(3), put(0), put(control), put(0), put(0x0F00), put(0x1F00), put(0x1C);
  ++count_;
  write(control + 4, 0x80000000 | bd);
}

void TransactionWriter::wait(uint32_t column, uint32_t channel) {
  put(0x80), put(0x10), put(column << 16 | kShimRow << 8), put(channel << 24 | 1u << 16 | 1u << 8);
  ++count_;
}

bool TransactionWriter::finish(ByteBuffer& out) const {
  constexpr uint32_t kHeader = 16, kMemoryRows = 1, kGeneration = 4;
  return ok_ && operations_.size() <= 0xFFFFFFF && out.reserve_more(kHeader + operations_.size()) && out.put32(kRows << 24 | kGeneration << 16 | 0x0100) &&
         out.put32(kMemoryRows << 8 | columns_) && out.put32(count_) && out.put32(static_cast<uint32_t>(kHeader + operations_.size())) && out.append(operations_.view());
}

}  // namespace hardware::aie
