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

// The command-stream checker of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 17.2-17.4): every type-0 register against the
// family's generated whitelist and the specific checks and tracking of 17.3; relocations (the NOP after a packet names a relocation
// record; the buffer's GPU address is added and, without the keep-tiling flag, its tiling bits are put in); the vertical-line wait
// (rewritten for the CRTC the NOP names, or turned into fillers when that CRTC is off); the type-3 packets of 17.3; and, at each draw,
// the validation that every enabled colour buffer, the depth buffer, the resolve target, every enabled texture and every vertex array
// holds what the draw can touch. HyperZ and CMASK use is granted to one client at a time (17.4, AmdR300HyperZOwnership).
//
// The IB is the kernel's own copy (RadeonKmsCore AmdRadeonCsRequest::writable_ib) and is patched in place. The relocation records are
// resolved by the caller (placement through RadeonKmsCore cs_place_relocation) into one CsBuffer per record. Nothing outside the IB,
// the records and the buffer list is read; every index that comes from the stream is checked first.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonCs.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

// 17.1 tiling flags of a buffer (GEM_SET_TILING).
namespace gem_tiling {
inline constexpr uint32_t kMacro = 0x1, kMicro = 0x2, kSwap16 = 0x4, kSwap32 = 0x8, kSurface = 0x10, kMicroSquare = 0x20;
}

// A buffer behind relocation record n, as the caller placed it.
struct CsBuffer {
  bool present = false;
  uint64_t gpu_address = 0;
  uint64_t size = 0;          // bytes
  uint32_t tiling = 0;        // gem_tiling flags
};

// The display, for vertical-line waits: the CRTC index (0 or 1) of a mode-setting CRTC id, and whether it scans out.
class IAmdR300CsDisplay {
 public:
  [[nodiscard]] virtual bool crtc_by_id(uint32_t id, uint32_t* crtc, bool* enabled) = 0;

 protected:
  IAmdR300CsDisplay() = default;
  ~IAmdR300CsDisplay() = default;
};

struct CsCheckOptions {
  bool keep_tiling = false;        // FLAGS chunk bit 0
  bool hyperz_owner = false;       // this client owns ZMASK/HiZ (17.4)
  bool cmask_owner = false;        // this client owns CMASK
  IAmdR300CsDisplay* display = nullptr;
};

enum class CsCheckError : uint8_t {
  Ok,
  BadPacket,           // a header that does not parse, or a packet past the end
  RegisterAboveLimit,  // a type-0 register above the whitelist's limit
  ForbiddenRegister,   // neither safe nor specifically checked, or not on this family
  MissingRelocation,   // a register or packet that needs a relocation is not followed by one
  NoBuffer,            // the relocation names a record without a buffer
  AddressOverflow,     // the relocated value does not fit the register
  BadValue,            // a field value the checker rejects (format, count)
  NotOwner,            // HyperZ or CMASK use by a client that does not own it
  BadOpcode,           // a type-3 opcode the checker does not accept
  BadDraw,             // a draw packet that breaks a rule (walk, sizes), or state that is not bound
  BufferTooSmall,      // a buffer that cannot hold what the draw touches
  BadVline,            // a vertical-line wait in the wrong form, or for an unknown CRTC
};
const char* cs_check_error_name(CsCheckError error);
// The RadeonKmsCore error the ioctl reports: NotFound for NoBuffer, Invalid for the rest.
amd_radeon::CsError cs_check_errno_class(CsCheckError error);

struct CsCheckResult {
  CsCheckError error = CsCheckError::Ok;
  uint32_t word = 0;   // IB word where the problem was found
  uint32_t reg = 0;    // register, for register errors
  bool ok() const { return error == CsCheckError::Ok; }
};

// What the checker remembers between packets (17.3); public for the tests and for a caller that reports it.
struct CsTrack {
  static constexpr int32_t kNone = -1;
  struct Color {
    int32_t buffer = kNone;
    uint32_t offset = 0;      // the value the user wrote (offset inside the buffer)
    uint32_t pitch = 0;       // pixels
    uint32_t cpp = 0;         // bytes per pixel; 0 until the pitch register is seen
  };
  struct Texture {
    int32_t buffer = kNone;
    uint32_t offset = 0;
    uint32_t width_field = 0, height_field = 0, log_depth = 0, levels_field = 0;   // TX_FORMAT0
    bool use_pitch = false;
    uint32_t pitch = 0;                 // TX_FORMAT2 pitch (texels)
    bool width_bit11 = false, height_bit11 = false, second_table = false;
    uint32_t format = 0;                // TX_FORMAT1 code
    uint32_t coord_type = 0;            // 0 2D, 1 3D, 2 cube
    bool compressed = false;
    uint32_t mip_filter = 0, max_level = 0;   // TX_FILTER0
  };
  struct Array {
    int32_t buffer = kNone;
    uint32_t offset = 0;
    uint32_t stride = 0;      // dwords
    uint32_t size = 0;        // dwords
  };
  uint32_t vf_cntl = 0, vtx_size = 0, max_index = 0, alt_num_vertices = 0;
  uint32_t max_y = 4096;
  uint32_t color_count = 4;
  Color color[4];
  bool z_enabled = false;
  uint32_t z_cpp = 4;
  Color depth;
  uint32_t tx_enable = 0;
  Texture texture[16];
  uint32_t array_count = 0;
  Array arrays[16];
  uint32_t color_channel_mask = 0, blend_cntl = 0;
  bool zb_clear_whole_lines = false;  // ZB_BW_CNTL bit 5
  uint32_t resolve_pitch = 0, resolve_ctl = 0;
  Color resolve;
};

class AmdR300CsChecker {
 public:
  explicit AmdR300CsChecker(const AmdR300Chip& chip) : chip_(chip) {}

  // Checks and patches `ib`. `relocs` is the RELOCS chunk (4 words per record), `buffers` one entry per record.
  [[nodiscard]] CsCheckResult check(ArrayView<uint32_t> ib, ArrayView<const uint32_t> relocs, ArrayView<const CsBuffer> buffers,
                                    const CsCheckOptions& options);
  const CsTrack& track() const { return track_; }

  // The register offsets the checker handles itself (none of them may be in a whitelist); for the tests.
  static ArrayView<const uint32_t> handled_registers();

 private:
  struct Context;
  [[nodiscard]] CsCheckResult register_write(Context& context, uint32_t reg, uint32_t word);
  [[nodiscard]] CsCheckResult packet3(Context& context, const amd_radeon::CsPacket& packet);
  [[nodiscard]] CsCheckResult relocate(Context& context, uint32_t word, int32_t* buffer, const CsBuffer** out);
  [[nodiscard]] CsCheckResult vline(Context& context, const amd_radeon::CsPacket& range);
  [[nodiscard]] CsCheckResult validate_draw(Context& context, uint32_t word, uint32_t walk, uint32_t count);

  const AmdR300Chip& chip_;
  CsTrack track_;
};

// 17.4: the ZMASK/HiZ RAMs and the CMASK RAM each have at most one owner. Clients are non-zero ids. Lock-free; any thread.
class AmdR300HyperZOwnership {
 public:
  // INFO WANT_HYPERZ / WANT_CMASK: `want` true asks, false releases. Returns whether `client` owns the resource afterwards.
  bool want_hyperz(uint32_t client, bool want) { return request(hyperz_, client, want); }
  bool want_cmask(uint32_t client, bool want) { return request(cmask_, client, want); }
  // The client closed the device: whatever it owned is free again.
  void release_all(uint32_t client);
  bool owns_hyperz(uint32_t client) const { return client != 0 && __atomic_load_n(&hyperz_, __ATOMIC_ACQUIRE) == client; }
  bool owns_cmask(uint32_t client) const { return client != 0 && __atomic_load_n(&cmask_, __ATOMIC_ACQUIRE) == client; }

 private:
  static bool request(uint32_t& owner, uint32_t client, bool want);
  // Written only when a client asks or releases (rare): no padding between them.
  uint32_t hyperz_ = 0;
  uint32_t cmask_ = 0;
};

}  // namespace hardware::amd_r300
