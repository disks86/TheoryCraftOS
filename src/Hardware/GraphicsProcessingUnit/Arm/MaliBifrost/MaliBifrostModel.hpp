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

// Which Bifrost GPU a GPU_ID names, what it can do and which errata it has (docs/Hardware/Arm/MaliBifrost.md sections 1 and 16).
//
//   const GpuIdFields id = decode_gpu_id(registers.read32(reg::kGpuId));
//   const Identification found = identify(id, Reading::Linux);
//   if (!found.model) -> not a Bifrost part this unit drives (the probe fails)
//   if (has(found.features, Feature::TlsHashing)) ...
//   if (has(found.issues, Issue::Tmix8463)) ...
//
// Two readings of the per-product tables exist (section 1): Linux (mainline panfrost, and Mesa) gives TLS hashing, the 3-bit L2_MMU_CONFIG layout and
// TGOX_R1_1234 to G31 and G76; Arm's kbase gives them to G52 and G76 (by its product codes). Reading::Linux is what mainline runs and is the default;
// Reading::Kbase is kept so that a board can be switched once a hardware test settles it (an open gap in the status file).
#pragma once
#include <stdint.h>

namespace hardware::mali_bifrost {

// The GPU_ID fields (MaliBifrost.Registers.md "GPU_ID").
struct GpuIdFields {
  uint32_t raw = 0;
  uint8_t arch_major = 0, arch_minor = 0, arch_revision = 0, product_major = 0;
  uint8_t version_major = 0;    // the N of rNpM
  uint8_t version_minor = 0;    // the M of rNpM (8 bits)
  uint8_t version_status = 0;   // engineering status, 0 on production silicon
  uint16_t product_id = 0;      // bits 31:16
  uint16_t revision = 0;        // bits 15:0: N << 12 | M << 4 | status
  // Linux's product id: bits 31:16 masked with 0xF00F for Bifrost and later (architecture major and product major only).
  uint16_t linux_product_id() const { return (product_id & 0xF000) != 0 ? static_cast<uint16_t>(product_id & 0xF00F) : product_id; }
  // Mesa's product key: arch major << 16 | arch minor << 8 | product major.
  uint32_t mesa_key() const { return uint32_t{arch_major} << 16 | uint32_t{arch_minor} << 8 | product_major; }
};
[[nodiscard]] GpuIdFields decode_gpu_id(uint32_t raw);
// rNpM with status s, as GPU_ID[15:0] holds it.
constexpr uint16_t revision_of(uint32_t n, uint32_t m, uint32_t status = 0) { return static_cast<uint16_t>((n & 0xF) << 12 | (m & 0xFF) << 4 | (status & 0xF)); }

enum class Product : uint8_t { G71, G72, G51, G76, G52, G52R1, G31 };
inline constexpr uint32_t kProductCount = 7;

// Features (section 1, "Feature table"). A bit set per model.
enum class Feature : uint8_t {
  JobchainDisambiguation,   // JS_CONFIG bit 11 and the conditional stops work: two chains may be queued per slot
  PwronDuringPwroffTrans,
  Xaffinity,
  ThreadGroupSplit,
  FlushReduction,           // LATEST_FLUSH_ID / JS_FLUSH_ID_NEXT / JS_CONFIG bit 14
  ProtectedMode,
  ProtectedDebugMode,
  Aarch64Mmu,               // AS_TRANSCFG accepts the AArch64 4K format
  CoherencyReg,             // COHERENCY_FEATURES / COHERENCY_ENABLE exist
  IdvsGroupSize,            // JM_CONFIG[21:16] is programmed
  TlsHashing,               // SHADER_CONFIG bit 17 must be set
  ThreeBitExtRwL2MmuConfig, // L2_MMU_CONFIG has 3-bit limit fields
  Count,
};
constexpr uint32_t feature_bit(Feature f) { return 1u << static_cast<uint32_t>(f); }
constexpr bool has(uint32_t features, Feature f) { return (features & feature_bit(f)) != 0; }

// Errata (section 16, "kbase errata lists per revision"). The ones the driver acts on are named in section 16; the others are recorded so that the
// status and a crash report can name them.
enum class Issue : uint8_t {
  I9435, I10682, I11054, T76x3953, Tmix7891, Tmix7940, Tmix8042, Tmix8133, Tmix8138, Tmix8206, Tmix8343, Tmix8463, Tmix8456, Tmix8438, Tsix2033,
  Ttrx921, Gpu2017_1336, Titanhw2710, Gpu2022Pro148, Titanhw2938, Tsix1116, Tsix1792, Ttrx3464, Tnox1194, Krakehw2321, TgoxR1_1234, Count,
};
constexpr uint32_t issue_bit(Issue i) { return 1u << static_cast<uint32_t>(i); }
constexpr bool has(uint32_t issues, Issue i) { return (issues & issue_bit(i)) != 0; }
static_assert(static_cast<uint32_t>(Issue::Count) <= 32);
const char* issue_name(Issue issue);

enum class Reading : uint8_t { Linux, Kbase };

// Where anisotropic filtering is available (section 1, "Per-chip model data").
enum class Anisotropy : uint8_t { None, FromRevision, All };

// Per-model figures the user-mode driver works with (Mesa's model data; section 1).
struct ModelData {
  uint32_t color_tile_buffer_bytes = 0;
  uint32_t depth_tile_buffer_bytes = 0;
  uint8_t pixels_per_clock = 0, texels_per_clock = 0, fma_per_clock = 0;
  Anisotropy anisotropy = Anisotropy::None;
  uint16_t anisotropy_from = 0;   // the first revision (rNpM, status 0) with it, for FromRevision
};

struct Model {
  Product product;
  const char* name;           // "Mali-G71"
  const char* linux_name;     // "g71"
  const char* codename;       // kbase's: "TMIX"
  uint16_t linux_product_id;  // GPU_ID[31:16] & 0xF00F
  uint32_t mesa_key;          // arch major << 16 | minor << 8 | product major
  uint32_t features_linux;    // the feature set under Reading::Linux
  uint32_t features_kbase;    // and under Reading::Kbase (differs for G31 and G52)
  ModelData data;
};

// Every model of section 1, in the order of its table.
const Model& model(Product product);

struct Identification {
  const Model* model = nullptr;   // null: not a Bifrost part (the probe fails)
  bool mesa_exact = false;        // the Mesa product key matched exactly (else the model data is the Linux product's: G52 for an unlisted 7.x.2)
  uint32_t features = 0;
  uint32_t issues = 0;
  bool revision_listed = false;   // the revision is in the errata table (exactly, or with the status nibble cleared); else the
                                  // newest listed revision not newer than the part is used (the oldest for one older than all)
  uint16_t errata_revision = 0;   // the revision whose errata list was taken
  uint8_t arch_major = 0;         // 6 or 7
  bool anisotropic_filtering = false;
};
// Looks the id up: Linux product id first (features, errata), then the Mesa key (model data: G52 or G52 r1).
[[nodiscard]] Identification identify(const GpuIdFields& id, Reading reading = Reading::Linux);

}  // namespace hardware::mali_bifrost
