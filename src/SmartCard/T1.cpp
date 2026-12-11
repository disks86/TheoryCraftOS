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
#include "SmartCard/T1.hpp"
#include "SmartCard/SmartCardTypes.hpp"

namespace smartcard {

namespace {
constexpr uint32_t kMaxBlock = 3 + 254 + 2;
constexpr uint8_t kRBlock = 0x80, kSBlock = 0xC0, kSResponse = 0x20;
constexpr uint8_t kResynch = 0, kIfs = 1, kAbort = 2, kWtx = 3;
}  // namespace

void T1Protocol::edc(ConstByteView bytes, bool crc, uint8_t out[2]) {
  if (!crc) {
    uint8_t lrc = 0;
    for (uint8_t b : bytes) lrc ^= b;
    out[0] = lrc;
    return;
  }
  // CRC of ISO/IEC 13239 (x^16 + x^12 + x^5 + 1, bits taken least significant first, initial value all ones), sent high byte first.
  uint16_t v = 0xFFFF;
  for (uint8_t b : bytes) {
    v ^= b;
    for (int i = 0; i < 8; ++i) v = static_cast<uint16_t>((v >> 1) ^ (0x8408 & (0u - (v & 1u))));
  }
  out[0] = static_cast<uint8_t>(v >> 8);
  out[1] = static_cast<uint8_t>(v);
}

uint32_t T1Protocol::make_block(uint8_t pcb, ConstByteView inf, bool crc, ByteView out) {
  const uint32_t edc_bytes = crc ? 2 : 1;
  if (inf.size() > 254 || out.size() < 3 + inf.size() + edc_bytes) [[unlikely]] return 0;
  out[0] = 0;   // NAD: no addressing
  out[1] = pcb;
  out[2] = static_cast<uint8_t>(inf.size());
  (void)out.subview(3).copy_from(inf);
  const uint32_t n = static_cast<uint32_t>(3 + inf.size());
  uint8_t check[2];
  edc(out.first(n), crc, check);
  out[n] = check[0];
  if (crc) out[n + 1] = check[1];
  return n + edc_bytes;
}

void T1Protocol::reset(uint8_t ifsc, uint8_t ifsd, bool crc) {
  ifsc_ = ifsc ? ifsc : 32;
  ifsd_ = ifsd ? ifsd : 32;
  crc_ = crc;
  ns_ = nr_ = 0;
}

T1Protocol::Block T1Protocol::parse(ConstByteView block, LinkResult result) const {
  Block b;
  if (result != LinkResult::Ok) {
    b.error = 1;
    return b;
  }
  const uint32_t edc_bytes = crc_ ? 2 : 1;
  if (block.size() < 3 + edc_bytes) [[unlikely]] return b;
  const uint8_t length = block[2];
  if (length == 0xFF || block.size() != 3u + length + edc_bytes) [[unlikely]] return b;
  uint8_t check[2];
  edc(block.first(3 + length), crc_, check);
  if (check[0] != block[3 + length] || (crc_ && check[1] != block[4 + length])) [[unlikely]] {
    b.error = 1;
    return b;
  }
  if (block[0] != 0) [[unlikely]] return b;   // (this end sent NAD 0: the card answers with 0)
  const uint8_t pcb = block[1];
  b.pcb = pcb;
  b.inf = block.subview(3, length);
  if ((pcb & 0x80) == 0) {
    if ((pcb & 0x1F) != 0 || length > ifsd_) [[unlikely]] return b;
    b.kind = Kind::I;
  } else if ((pcb & 0xC0) == kRBlock) {
    if ((pcb & 0x20) != 0 || (pcb & 0x0F) > 2 || length != 0) [[unlikely]] return b;
    b.kind = Kind::R;
  } else {
    const uint8_t type = pcb & 0x1F;
    if (type > kWtx) [[unlikely]] return b;
    if ((type == kIfs || type == kWtx) && length != 1) [[unlikely]] return b;
    if (type == kResynch && length != 0) [[unlikely]] return b;
    if (type == kIfs && (b.inf[0] == 0 || b.inf[0] == 0xFF)) [[unlikely]] return b;
    b.kind = Kind::S;
  }
  return b;
}

uint32_t T1Protocol::build_i(ConstByteView command, uint64_t offset, ByteView out, bool* more) const {
  const uint64_t left = command.size() - offset;
  const uint64_t n = left > ifsc_ ? ifsc_ : left;
  *more = left > ifsc_;
  const uint8_t pcb = static_cast<uint8_t>((ns_ << 6) | (*more ? 0x20 : 0));
  return make_block(pcb, command.subview(offset, n), crc_, out);
}

uint32_t T1Protocol::negotiate_ifsd(IBlockLink& link) {
  uint8_t out[kMaxBlock], in[kMaxBlock];
  const uint8_t value = ifsd_;
  const uint32_t n = make_block(kSBlock | kIfs, ConstByteView(&value, 1), crc_, ByteView(out));
  uint8_t wtx = 1;
  ConstByteView send(out, n);
  uint8_t reply_block[kMaxBlock];
  for (uint32_t attempt = 0; attempt < kMaxRetries; ++attempt) {
    uint32_t length = 0;
    const LinkResult result = link.exchange(send, ByteView(in), &length, wtx);
    wtx = 1;
    if (result == LinkResult::Failed) [[unlikely]] return scard::kCommError;
    const Block b = parse(ConstByteView(in, length), result);
    if (b.kind == Kind::S && b.pcb == (kSBlock | kSResponse | kIfs) && b.inf[0] == value) return scard::kSuccess;
    if (b.kind == Kind::S && b.pcb == (kSBlock | kWtx)) {
      // The card needs time first: grant it, then the answer to the IFS request follows.
      wtx = b.inf[0];
      const uint32_t m = make_block(kSBlock | kSResponse | kWtx, b.inf, crc_, ByteView(reply_block));
      send = ConstByteView(reply_block, m);
      --attempt;
      continue;
    }
    send = ConstByteView(out, n);   // (anything else: the request again)
  }
  return scard::kCommError;
}

uint32_t T1Protocol::resynchronise(IBlockLink& link) {
  uint8_t out[kMaxBlock], in[kMaxBlock];
  const uint32_t n = make_block(kSBlock | kResynch, ConstByteView(), crc_, ByteView(out));
  for (uint32_t attempt = 0; attempt < kMaxRetries; ++attempt) {
    uint32_t length = 0;
    const LinkResult result = link.exchange(ConstByteView(out, n), ByteView(in), &length, 1);
    if (result == LinkResult::Failed) [[unlikely]] return scard::kCommError;
    const Block b = parse(ConstByteView(in, length), result);
    if (b.kind == Kind::S && b.pcb == (kSBlock | kSResponse | kResynch)) {
      ns_ = nr_ = 0;
      return scard::kSuccess;
    }
  }
  return scard::kCommError;
}

uint32_t T1Protocol::transceive(IBlockLink& link, ConstByteView command, ByteBuffer* response) {
  response->clear();
  if (command.empty()) [[unlikely]] return scard::kInvalidParameter;
  uint8_t out[kMaxBlock], in[kMaxBlock];
  for (uint32_t round = 0; round < 2; ++round) {
    response->clear();
    uint64_t offset = 0;
    bool more = false;
    bool sending = true;      // our chain has not been answered with an I-block yet
    uint32_t n = build_i(command, offset, ByteView(out), &more);
    ConstByteView last(out, n);
    uint8_t other[kMaxBlock];  // R- and S-blocks this end sends
    uint32_t errors = 0;
    uint8_t wtx = 1;
    bool lost = false;
    for (;;) {
      uint32_t length = 0;
      const LinkResult result = link.exchange(last, ByteView(in), &length, wtx);
      wtx = 1;
      if (result == LinkResult::Failed) [[unlikely]] return scard::kCommError;
      const Block b = parse(ConstByteView(in, length), result);
      auto resend_i = [&]() {
        n = build_i(command, offset, ByteView(out), &more);
        last = ConstByteView(out, n);
      };
      auto send_r = [&](uint8_t error) {
        const uint32_t m = make_block(static_cast<uint8_t>(kRBlock | (nr_ << 4) | error), ConstByteView(), crc_, ByteView(other));
        last = ConstByteView(other, m);
      };
      auto invalid = [&](uint8_t error) {
        if (++errors > kMaxRetries) return false;
        // 11.6.3.2 rule 7: an invalid block is answered with R(N(R), error); while our own chain is unanswered, an R-block naming the
        // block we sent last has the card send its answer again or ask for ours.
        send_r(error);
        return true;
      };
      if (b.kind == Kind::Invalid) {
        if (!invalid(b.error)) {
          lost = true;
          break;
        }
        continue;
      }
      if (b.kind == Kind::I) {
        const uint8_t seq = (b.pcb >> 6) & 1;
        if ((sending && more) || seq != nr_) [[unlikely]] {
          // (an I-block before our chain is complete, or one out of turn)
          if (!invalid(2)) {
            lost = true;
            break;
          }
          continue;
        }
        if (sending) ns_ ^= 1, sending = false;   // (the card's answer acknowledges our last block)
        if (response->size() + b.inf.size() > kMaxResponse) [[unlikely]] return scard::kInsufficientBuffer;
        if (!response->append(b.inf)) [[unlikely]] return scard::kNoMemory;
        nr_ ^= 1;
        errors = 0;
        if (b.pcb & 0x20) {
          send_r(0);   // more is coming: acknowledge this part
          continue;
        }
        return scard::kSuccess;
      }
      if (b.kind == Kind::R) {
        const uint8_t seq = (b.pcb >> 4) & 1;
        if (sending) {
          if (seq != ns_ && more) {
            // The card took our chained block and wants the next.
            ns_ ^= 1;
            offset += ifsc_;
            errors = 0;
            resend_i();
            continue;
          }
          // The card asks for our block again (N(R) names it), or acknowledged a last block it should have answered: send it again.
          if (++errors > kMaxRetries) {
            lost = true;
            break;
          }
          resend_i();
          continue;
        }
        // We are receiving: the card did not get our R-block; it goes again.
        if (++errors > kMaxRetries) {
          lost = true;
          break;
        }
        continue;
      }
      // S-blocks
      const uint8_t type = b.pcb & 0x1F;
      if (b.pcb & kSResponse) {
        if (!invalid(2)) {   // (no S request is outstanding in a transfer)
          lost = true;
          break;
        }
        continue;
      }
      if (type == kWtx) {
        wtx = b.inf[0] ? b.inf[0] : 1;
        const uint32_t m = make_block(kSBlock | kSResponse | kWtx, b.inf, crc_, ByteView(other));
        last = ConstByteView(other, m);
        continue;
      }
      if (type == kIfs) {
        ifsc_ = b.inf[0];
        const uint32_t m = make_block(kSBlock | kSResponse | kIfs, b.inf, crc_, ByteView(other));
        last = ConstByteView(other, m);
        continue;
      }
      if (type == kAbort) {
        // The card gives up the chain: confirm, and report the command as lost.
        const uint32_t m = make_block(kSBlock | kSResponse | kAbort, ConstByteView(), crc_, ByteView(other));
        uint32_t length2 = 0;
        if (link.exchange(ConstByteView(other, m), ByteView(in), &length2, 1) == LinkResult::Failed) [[unlikely]] return scard::kCommError;
        return scard::kCommDataLost;
      }
      // (RESYNCH requests come only from the interface device)
      if (!invalid(2)) {
        lost = true;
        break;
      }
    }
    if (!lost) break;
    if (resynchronise(link) != scard::kSuccess) [[unlikely]] return scard::kCommError;
  }
  return scard::kCommError;
}

}  // namespace smartcard
