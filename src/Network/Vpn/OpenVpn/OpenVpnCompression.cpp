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

#include "Network/Vpn/OpenVpn/OpenVpnCompression.hpp"

namespace network::vpn::openvpn {

namespace {
constexpr uint8_t kLzoCompressByte = 0x66, kLz4CompressByte = 0x69, kNoCompressByte = 0xFA, kNoCompressByteSwap = 0xFB;
constexpr uint8_t kV2Indicator = 0x50, kV2Uncompressed = 0, kV2Lz4 = 1;
// lzo.h's adaptive compression constants
constexpr uint64_t kAcSampleSeconds = 2, kAcMinBytes = 1000, kAcSavePercent = 5, kAcOffSeconds = 60;

bool fail(const char** why, const char* reason) {
  if (why) *why = reason;
  return false;
}

// compv2_escape_data_ifneeded(): a packet that starts with the v2 indicator gets the "uncompressed" prefix.
bool escape_v2(ConstByteView packet, ByteBuffer* out) {
  if (!packet.empty() && packet[0] == kV2Indicator) return out->put8(kV2Indicator) && out->put8(kV2Uncompressed) && out->append(packet);
  return out->append(packet);
}

// The swap framing: the head byte, then the data without its first byte, then that byte (moved to the tail to keep the payload aligned).
bool swap_frame(uint8_t head, ConstByteView data, ByteBuffer* out) {
  return out->put8(head) && out->append(data.subview(1)) && out->put8(data[0]);
}
}  // namespace

bool apply_compress_option(StringView name, StringView value, CompressOptions* o, const char** why) {
  if (name == "allow-compression") {
    if (value == "no") {
      o->flags = kCompAllowStubOnly | kCompAdvertiseStubsOnly;
      if (compress_non_stub(*o)) [[unlikely]] return fail(why, "allow-compression no conflicts with enabling compression");
      return true;
    }
    if (o->flags & kCompAllowStubOnly) [[unlikely]] return fail(why, "allow-compression cannot be set after it was set to no");
    if (value == "asym") {
      o->flags &= ~static_cast<uint32_t>(kCompAllowCompress);
      o->flags |= kCompAllowAsym;
      return true;
    }
    if (value == "yes") {
      o->flags |= kCompAllowCompress;
      return true;
    }
    return fail(why, "allow-compression must be yes, no or asym");
  }
  if (name == "comp-lzo") {
    o->flags &= ~static_cast<uint32_t>(kCompSwap);   // (no LZO variant swaps)
    if (value == "no") {
      o->algorithm = CompressAlgorithm::Stub;
      o->flags &= ~static_cast<uint32_t>(kCompAdaptive);
    } else if (value == "yes") {
      o->algorithm = CompressAlgorithm::Lzo;
      o->flags &= ~static_cast<uint32_t>(kCompAdaptive);
    } else if (value.empty() || value == "adaptive") {
      o->algorithm = CompressAlgorithm::Lzo;
      o->flags |= kCompAdaptive;
    } else {
      return fail(why, "comp-lzo must be yes, no or adaptive");
    }
    return true;
  }
  if (name == "comp-noadapt") {
    o->flags &= ~static_cast<uint32_t>(kCompAdaptive);
    return true;
  }
  if (name == "compress") {
    const StringView algorithm = value.empty() ? StringView("stub") : value;
    if (algorithm == "stub") {
      o->algorithm = CompressAlgorithm::Stub;
      o->flags |= kCompSwap | kCompAdvertiseStubsOnly;
    } else if (algorithm == "stub-v2") {
      o->algorithm = CompressAlgorithm::V2Uncompressed;
      o->flags |= kCompAdvertiseStubsOnly;
    } else if (algorithm == "migrate") {
      o->algorithm = CompressAlgorithm::Undefined;
      o->flags = kCompMigrate;
    } else if (algorithm == "lzo") {
      o->algorithm = CompressAlgorithm::Lzo;
      o->flags &= ~static_cast<uint32_t>(kCompAdaptive | kCompSwap);
    } else if (algorithm == "lz4") {
      o->algorithm = CompressAlgorithm::Lz4;
      o->flags |= kCompSwap;
    } else if (algorithm == "lz4-v2") {
      o->algorithm = CompressAlgorithm::V2Lz4;
    } else {
      return fail(why, "compress must be stub, stub-v2, lz4, lz4-v2, lzo or migrate");
    }
    return true;
  }
  return fail(why, "not a compression option");
}

bool compress_non_stub(const CompressOptions& o) {
  return o.algorithm != CompressAlgorithm::V2Uncompressed && o.algorithm != CompressAlgorithm::Stub && o.algorithm != CompressAlgorithm::Undefined;
}

void apply_compress_defaults(CompressOptions* o) {
  if (o->flags == 0 && !compress_non_stub(*o)) o->flags = kCompAllowStubOnly | kCompAdvertiseStubsOnly;
}

bool compress_options_valid(const CompressOptions& o, const char** why) {
  if ((o.flags & kCompAllowStubOnly) && compress_non_stub(o)) [[unlikely]]
    return fail(why, "compression is not allowed since allow-compression is no (see allow-compression)");
  return true;
}

CompressFraming compress_framing(const CompressOptions& o) {
  switch (o.algorithm) {
    case CompressAlgorithm::Undefined: return CompressFraming::None;
    case CompressAlgorithm::Stub: return (o.flags & kCompSwap) ? CompressFraming::SwapV1 : CompressFraming::LzoV1;
    case CompressAlgorithm::Lzo: return CompressFraming::LzoV1;
    case CompressAlgorithm::Lz4: return CompressFraming::SwapV1;
    case CompressAlgorithm::V2Uncompressed:
    case CompressAlgorithm::V2Lz4: return CompressFraming::V2;
  }
  return CompressFraming::None;
}

uint32_t compress_overhead(const CompressOptions& o) {
  return o.algorithm == CompressAlgorithm::Lz4 || o.algorithm == CompressAlgorithm::Stub || o.algorithm == CompressAlgorithm::Lzo ? 1 : 0;
}

bool append_compress_peer_info(const CompressOptions& o, String* out) {
  bool ok = true;
  if (!(o.flags & kCompAdvertiseStubsOnly)) ok = out->append("IV_LZ4=1\nIV_LZ4v2=1\nIV_LZO=1\n");
  else ok = out->append("IV_LZO_STUB=1\n");
  return ok && out->append("IV_COMP_STUB=1\nIV_COMP_STUBv2=1\n");
}

const char* compress_setting(const CompressOptions& o) {
  switch (o.algorithm) {
    case CompressAlgorithm::Undefined: return (o.flags & kCompMigrate) ? "migrate" : "";
    case CompressAlgorithm::Stub: return (o.flags & kCompSwap) ? "stub" : "lzo-no";
    case CompressAlgorithm::Lzo: return (o.flags & kCompAdaptive) ? "lzo-adaptive" : "lzo";
    case CompressAlgorithm::Lz4: return "lz4";
    case CompressAlgorithm::V2Uncompressed: return "stub-v2";
    case CompressAlgorithm::V2Lz4: return "lz4-v2";
  }
  return "";
}

const char* allow_compression_setting(const CompressOptions& o) {
  if (o.flags & kCompAllowStubOnly) return "no";
  if (o.flags & kCompAllowCompress) return "yes";
  if (o.flags & kCompAllowAsym) return "asym";
  return "";
}

bool compress_options_from_settings(StringView compress, StringView allow, CompressOptions* out, const char** why) {
  *out = CompressOptions();
  StringView name = "compress", value = compress;
  if (compress == "lzo-no") {
    name = "comp-lzo";
    value = "no";
  } else if (compress == "lzo-adaptive") {
    name = "comp-lzo";
    value = "adaptive";
  } else if (compress == "yes" || compress == "no" || compress == "adaptive") {   // (comp-lzo's own words, as a hand-written setting)
    name = "comp-lzo";
  }
  // "migrate" replaces the flags: it comes first so that allow-compression keeps its say (any other order gives the same options)
  const bool compress_first = compress == "migrate";
  if (compress_first && !apply_compress_option(name, value, out, why)) [[unlikely]] return false;
  if (!allow.empty() && !apply_compress_option("allow-compression", allow, out, why)) [[unlikely]] return false;
  if (!compress_first && !compress.empty() && !apply_compress_option(name, value, out, why)) [[unlikely]] return false;
  return true;
}

// ------------------------------------------------------------------------------------------------ the compressor

void Compressor::configure(const CompressOptions& options) {
  options_ = options;
  adaptive_ = Adaptive();
}

bool Compressor::lzo_enabled(uint64_t now) {
  if (!(options_.flags & kCompAllowCompress)) return false;
  if (!(options_.flags & kCompAdaptive)) return true;
  // lzo_adaptive_compress_test()
  Adaptive& ac = adaptive_;
  if (!ac.off) {
    if (now >= ac.next) {
      // (n_total - n_comp < n_total / 20 in OpenVPN's signed ints: true too when the packets grew, which unsigned subtraction would miss)
      if (ac.total > kAcMinBytes && ac.total < ac.compressed + ac.total / (100 / kAcSavePercent)) {
        ac.off = true;
        ac.next = now + kAcOffSeconds;
      } else {
        ac.next = now + kAcSampleSeconds;
      }
      ac.total = ac.compressed = 0;
    }
  } else if (now >= ac.next) {
    ac.next = now + kAcSampleSeconds;
    ac.total = ac.compressed = 0;
    ac.off = false;
  }
  return !ac.off;
}

bool Compressor::compress(ConstByteView packet, uint64_t now_seconds, ByteBuffer* out) {
  out->clear();
  if (packet.empty()) return true;   // (every algorithm leaves an empty packet alone)
  const uint32_t flags = options_.flags;
  switch (options_.algorithm) {
    case CompressAlgorithm::Undefined:
      return out->append(packet);
    case CompressAlgorithm::Stub:
      if (flags & kCompSwap) return swap_frame(kNoCompressByteSwap, packet, out);
      return out->put8(kNoCompressByte) && out->append(packet);
    case CompressAlgorithm::V2Uncompressed:
      return escape_v2(packet, out);
    case CompressAlgorithm::Lz4:
    case CompressAlgorithm::V2Lz4: {
      // do_lz4_compress(): only with allow-compression yes, and only packets of COMPRESS_THRESHOLD bytes or more
      bool compressed = false;
      if (packet.size() >= kCompressThreshold && (flags & kCompAllowCompress)) {
        if (!lz4_.compress(packet, &work_)) [[unlikely]] return false;
        compressed = true;
        pre_compress_ += packet.size();
        post_compress_ += work_.size();
      }
      if (options_.algorithm == CompressAlgorithm::Lz4) {
        const bool smaller = compressed && work_.size() < packet.size();
        compressed_packets_ += smaller;
        return smaller ? swap_frame(kLz4CompressByte, work_.view(), out) : swap_frame(kNoCompressByteSwap, packet, out);
      }
      // (v2: the two prefix bytes count against what was saved)
      if (compressed && work_.size() + 2 < packet.size()) {
        ++compressed_packets_;
        return out->put8(kV2Indicator) && out->put8(kV2Lz4) && out->append(work_.view());
      }
      return escape_v2(packet, out);
    }
    case CompressAlgorithm::Lzo: {
      bool compressed = false;
      if (packet.size() >= kCompressThreshold && lzo_enabled(now_seconds)) {
        if (!lzo_.compress(packet, &work_)) [[unlikely]] return false;
        compressed = true;
        pre_compress_ += packet.size();
        post_compress_ += work_.size();
        if (flags & kCompAdaptive) {   // lzo_adaptive_compress_data(): what this packet saved, or did not
          adaptive_.total += packet.size();
          adaptive_.compressed += work_.size();
        }
      }
      if (compressed && work_.size() < packet.size()) {
        ++compressed_packets_;
        return out->put8(kLzoCompressByte) && out->append(work_.view());
      }
      return out->put8(kNoCompressByte) && out->append(packet);
    }
  }
  return false;
}

}  // namespace network::vpn::openvpn
