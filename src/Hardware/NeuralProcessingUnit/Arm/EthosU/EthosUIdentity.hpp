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

// Which Ethos-U this is (docs/Hardware/Arm/EthosU.md 1.3, 11.8, 11.9 and EthosU.U55.md 1): the ID and CONFIG registers decoded, the product decided
// from CONFIG.product (never from ID.arch_major alone: the U55 is architecture 1 like the U65, section 16) and checked against the ID fields, and the
// configuration (MACs, internal RAM, ports) matched against the documented ones. Pure functions: no registers are touched here.
#pragma once
#include <stdint.h>
#include "Utility/FixedString.hpp"

namespace hardware::ethos_u {

enum class Product : uint8_t {
  U55,
  U65,
  U85,
};
const char* product_name(Product product);

enum class IdentifyError : uint8_t {
  None,
  NoAnswer,               // ID reads all-ones or zero: nothing (powered) on the bus
  UnknownProduct,         // CONFIG.product is not 0, 1 or 2
  Inconsistent,           // ID.arch_major or ID.product_major does not belong to CONFIG.product
  UnknownConfiguration,   // a MAC count (or a U55 MAC/SHRAM pair) the documents do not describe
};
const char* identify_error_name(IdentifyError error);

struct Identity {
  uint32_t id = 0;
  uint32_t config = 0;
  Product product = Product::U65;
  // ID (1.3)
  uint8_t arch_major = 0, arch_minor = 0, arch_patch = 0;
  uint8_t product_major = 0;                  // "ML00X": 4, 6, 7
  uint8_t revision_major = 0, revision_minor = 0, version_status = 0;   // rNpM; version_status is implementation defined
  // CONFIG (1.3)
  uint8_t macs_log2 = 0;                      // MACs per clock = 1 << macs_log2
  uint8_t cmd_stream_version = 0;
  uint16_t shram_kib = 0;                     // U55, U65: SHRAM in KiB (U65-512: 96, two cores of 48); U85: 0
  uint8_t axi_sram_ports = 0;                 // U85: 1 << num_axi_sram; U55/U65: 0 (two fixed ports M0, M1)
  uint8_t axi_ext_ports = 0;                  // U85: 1 << num_axi_ext
  uint8_t weight_decoders = 0;                // U85: 1 << num_wd; U55/U65: 1
  uint8_t cores = 1;                          // U65-512: 2; U85: as in 11.8
  bool custom_dma = false;
  bool functional_safety = false;             // U55/U65 only

  uint32_t macs() const { return 1u << macs_log2; }
  // 40-bit addresses on U65 and U85; 32-bit on the U55 (11.9: QBASE_HI and BASEP_HI reserved).
  uint8_t address_bits() const { return product == Product::U55 ? 32 : 40; }
  // Where the PMU block starts (5.3): the register base on U55/U65, +0x1000 on U85.
  uint32_t pmu_base() const { return product == Product::U85 ? 0x1000u : 0u; }
};

// The register block's size (4): 4 KiB on U55/U65, 0x1400 on the U85 (its PMU block at +0x1000).
constexpr uint64_t register_block_bytes(Product product) { return product == Product::U85 ? 0x1400 : 0x1000; }

// Decodes and checks. False with `error` set when the pair is not a documented device; `out` is filled as far as the fields go either way.
[[nodiscard]] bool identify(uint32_t id, uint32_t config, Identity* out, IdentifyError* error);

// The probe line Linux prints (1.3): "Ethos-U65 arch v1.0.6, rev r0p0, cmd stream ver0, 256 MACs, 48 KB SRAM, 4 PMU cntrs". `sram_bytes` is the bound
// SoC SRAM (0 without one), `pmu_counters` PMCR.NUM_EVENT_CNT.
void describe(const Identity& identity, uint64_t sram_bytes, uint32_t pmu_counters, FixedString<128>& out);

}  // namespace hardware::ethos_u
