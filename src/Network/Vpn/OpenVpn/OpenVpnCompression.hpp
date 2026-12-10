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

// The data channel's compression as OpenVPN 2.6 does it (comp.c, comp-lz4.c, lzo.c, and the compression options of options.c):
//   - the options: --compress [stub|stub-v2|lz4|lz4-v2|lzo|migrate], --comp-lzo [yes|no|adaptive], --allow-compression [no|asym|yes], each
//     setting and clearing the same flags OpenVPN's do, and OpenVPN 2.6's default when allow-compression is not given (only the stub
//     framings are allowed unless the profile itself compresses);
//   - what a client tells the server it can do (IV_LZ4, IV_LZ4v2, IV_LZO, IV_LZO_STUB, IV_COMP_STUB, IV_COMP_STUBv2);
//   - packets on the way out: framed, and compressed only with allow-compression yes, only when they are COMPRESS_THRESHOLD (100) bytes or
//     more and the result is smaller; LZO's adaptive mode stops trying for AC_OFF_SEC (60) seconds after a sample of AC_SAMP_SEC (2)
//     seconds and more than AC_MIN_BYTES (1000) bytes saved less than AC_SAVE_PCT (5) percent.
// Packets on the way in are unframed (and decompressed) by unframe_incoming() (OpenVpnProtocol.hpp) for the framing() of the options.
#pragma once
#include "Media/Lz4.hpp"
#include "Media/Lzo.hpp"
#include "Network/Vpn/OpenVpn/OpenVpnPush.hpp"
#include "Utility/String.hpp"

namespace network::vpn::openvpn {

// comp.h's COMP_ALG_* and COMP_ALGV2_*.
enum class CompressAlgorithm : uint8_t { Undefined, Stub, Lzo, Lz4, V2Uncompressed, V2Lz4 };

// comp.h's COMP_F_* flags.
enum CompressFlag : uint32_t {
  kCompAdaptive = 1u << 0,
  kCompAllowCompress = 1u << 1,
  kCompSwap = 1u << 2,
  kCompAdvertiseStubsOnly = 1u << 3,
  kCompAllowStubOnly = 1u << 4,
  kCompMigrate = 1u << 5,
  kCompAllowAsym = 1u << 6,
};

constexpr uint32_t kCompressThreshold = 100;

struct CompressOptions {
  CompressAlgorithm algorithm = CompressAlgorithm::Undefined;
  uint32_t flags = 0;
};

// Applies one option to *options as OpenVPN 2.6's add_option() does: `name` is "compress", "comp-lzo" or "allow-compression", `value` its
// argument ("" when it has none). False, with the reason in *why, for a value OpenVPN refuses (also allow-compression yes or asym after
// allow-compression no).
[[nodiscard]] bool apply_compress_option(StringView name, StringView value, CompressOptions* options, const char** why);
// options_set_backwards_compatible_options(): with no compression option that set a flag, and no real compression, only the stub
// framings are allowed and advertised.
void apply_compress_defaults(CompressOptions* options);
// check_compression_settings_valid(): false (with the reason) for real compression while allow-compression is no.
[[nodiscard]] bool compress_options_valid(const CompressOptions& options, const char** why);
// comp_non_stub_enabled(): the options compress for real (LZO or LZ4).
bool compress_non_stub(const CompressOptions& options);
// The framing of the data channel for these options.
CompressFraming compress_framing(const CompressOptions& options);
// The bytes the framing adds to every packet (frame_calculate_payload_overhead(): 1 for the v1 framings, 0 for none and v2).
uint32_t compress_overhead(const CompressOptions& options);
// comp_generate_peer_info_string().
[[nodiscard]] bool append_compress_peer_info(const CompressOptions& options, String* out);
// The settings value (OpenVpnSettings.hpp's openvpn_compress) for the algorithm and the flags that tell its options apart; and back:
// the options a profile's openvpn_compress and openvpn_allow_compression stand for (allow-compression first, as the importer writes
// them). False for a value that is not one of them.
const char* compress_setting(const CompressOptions& options);
const char* allow_compression_setting(const CompressOptions& options);
[[nodiscard]] bool compress_options_from_settings(StringView compress, StringView allow, CompressOptions* out, const char** why);

// The compressor of one session's outgoing packets. Holds the LZ4 and LZO hash tables (32 KiB together): keep it in a heap object.
class Compressor {
 public:
  explicit Compressor(allocators::IAllocator& allocator) : work_(allocator) {}
  void configure(const CompressOptions& options);
  const CompressOptions& options() const { return options_; }
  // Frames `packet` (compressing it when the options and the packet allow) into `out` (cleared first). `now_seconds` is the time the
  // adaptive LZO test samples with. False if memory ran out, or `packet` is larger than a compressor takes (64 KiB).
  [[nodiscard]] bool compress(ConstByteView packet, uint64_t now_seconds, ByteBuffer* out);
  // Bytes handed to the compressors and what came out (comp.h's pre_compress / post_compress).
  uint64_t bytes_in() const { return pre_compress_; }
  uint64_t bytes_out() const { return post_compress_; }
  // Packets sent compressed.
  uint64_t packets_compressed() const { return compressed_packets_; }
  // Whether the adaptive test has compression off now.
  bool adaptive_off() const { return adaptive_.off; }

 private:
  struct Adaptive {
    bool off = false;           // lzo_adaptive_compress's compress_state (true: compression is off)
    uint64_t next = 0;          // when the state is looked at again
    uint64_t total = 0, compressed = 0;
  };
  bool lzo_enabled(uint64_t now_seconds);

  CompressOptions options_;
  Adaptive adaptive_;
  uint64_t pre_compress_ = 0, post_compress_ = 0, compressed_packets_ = 0;
  media::Lz4Compressor lz4_;
  media::Lzo1xCompressor lzo_;
  ByteBuffer work_;
};

}  // namespace network::vpn::openvpn
