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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUIdentity.hpp"
#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosURegisters.hpp"

namespace hardware::ethos_u {

namespace {

// The ID and CONFIG fields are laid out alike on all three devices; the U65 names are used (the U55 and U85 maps give the same positions).
namespace r = reg::u65;
namespace r85 = reg::u85;
static_assert(reg::u55::kConfig_Product.shift == r::kConfig_Product.shift && r85::kConfig_Product.shift == r::kConfig_Product.shift);
static_assert(reg::u55::kId_ArchMajorRev.shift == r::kId_ArchMajorRev.shift && r85::kId_ProductMajor.shift == r::kId_ProductMajor.shift);

struct ProductFacts {
  uint8_t arch_major;
  uint8_t product_major;
};
// 1.3: architecture major 1 = U55 and U65, 2 = U85; product number ML004, ML006, ML007.
constexpr ProductFacts kFacts[3] = {{1, 4}, {1, 6}, {2, 7}};

// EthosU.U55.md section 1: macs_per_cc 5..8 with 16, 16, 24, 48 KiB SHRAM.
constexpr uint16_t kU55Shram[4] = {16, 16, 24, 48};
// 11.8: U85 cores per MAC count 128, 256, 512, 1024, 2048.
constexpr uint8_t kU85Cores[5] = {1, 1, 2, 4, 4};

}  // namespace

const char* product_name(Product product) {
  switch (product) {
    case Product::U55: return "Ethos-U55";
    case Product::U65: return "Ethos-U65";
    case Product::U85: return "Ethos-U85";
  }
  return "Ethos-U";
}

const char* identify_error_name(IdentifyError error) {
  switch (error) {
    case IdentifyError::None: return "ok";
    case IdentifyError::NoAnswer: return "no answer (ID reads all-ones or 0)";
    case IdentifyError::UnknownProduct: return "unknown CONFIG.product";
    case IdentifyError::Inconsistent: return "ID does not match CONFIG.product";
    case IdentifyError::UnknownConfiguration: return "undocumented MAC configuration";
  }
  return "?";
}

bool identify(uint32_t id, uint32_t config, Identity* out, IdentifyError* error) {
  Identity identity;
  identity.id = id;
  identity.config = config;
  identity.arch_major = static_cast<uint8_t>(r::kId_ArchMajorRev.take(id));
  identity.arch_minor = static_cast<uint8_t>(r::kId_ArchMinorRev.take(id));
  identity.arch_patch = static_cast<uint8_t>(r::kId_ArchPatchRev.take(id));
  identity.product_major = static_cast<uint8_t>(r::kId_ProductMajor.take(id));
  identity.revision_major = static_cast<uint8_t>(r::kId_VersionMajor.take(id));
  identity.revision_minor = static_cast<uint8_t>(r::kId_VersionMinor.take(id));   // bits 7:4 (1.3: not the uAPI macro's 11:4)
  identity.version_status = static_cast<uint8_t>(r::kId_VersionStatus.take(id));
  identity.macs_log2 = static_cast<uint8_t>(r::kConfig_MacsPerCc.take(config));
  identity.cmd_stream_version = static_cast<uint8_t>(r::kConfig_CmdStreamVersion.take(config));
  identity.custom_dma = r::kConfig_CustomDma.take(config) != 0;
  const uint32_t product = r::kConfig_Product.take(config);
  *out = identity;

  IdentifyError result = IdentifyError::None;
  if (id == 0 || id == 0xFFFFFFFFu) [[unlikely]] {
    result = IdentifyError::NoAnswer;
  } else if (product > 2) [[unlikely]] {
    result = IdentifyError::UnknownProduct;
  } else if (identity.arch_major != kFacts[product].arch_major || identity.product_major != kFacts[product].product_major) [[unlikely]] {
    result = IdentifyError::Inconsistent;
  }
  if (result != IdentifyError::None) [[unlikely]] {
    *error = result;
    return false;
  }

  identity.product = static_cast<Product>(product);
  switch (identity.product) {
    case Product::U55: {
      identity.shram_kib = static_cast<uint16_t>(reg::u55::kConfig_ShramSize.take(config));
      identity.functional_safety = reg::u55::kConfig_FunctionalSafety.take(config) != 0;
      identity.weight_decoders = 1;
      const uint32_t index = identity.macs_log2 - 5u;   // (wraps for a value below 5: refused by the bound)
      if (index >= 4 || kU55Shram[index] != identity.shram_kib) [[unlikely]] result = IdentifyError::UnknownConfiguration;
      break;
    }
    case Product::U65:
      identity.shram_kib = static_cast<uint16_t>(r::kConfig_ShramSize.take(config));
      identity.functional_safety = r::kConfig_FunctionalSafety.take(config) != 0;
      identity.weight_decoders = 1;
      // 1.3, 11.8: the 256 configuration (48 KiB) and the dual-core 512 configuration (96 KiB, 48 per core).
      if (identity.macs_log2 == 8 && identity.shram_kib == 48) {
        identity.cores = 1;
      } else if (identity.macs_log2 == 9 && identity.shram_kib == 96) {
        identity.cores = 2;
      } else [[unlikely]] {
        result = IdentifyError::UnknownConfiguration;
      }
      break;
    case Product::U85: {
      identity.axi_sram_ports = static_cast<uint8_t>(1u << r85::kConfig_NumAxiSram.take(config));
      identity.axi_ext_ports = static_cast<uint8_t>(1u << r85::kConfig_NumAxiExt.take(config));
      identity.weight_decoders = static_cast<uint8_t>(1u << r85::kConfig_NumWd.take(config));
      const uint32_t index = identity.macs_log2 - 7u;
      if (index >= 5) [[unlikely]] {
        result = IdentifyError::UnknownConfiguration;
      } else {
        identity.cores = kU85Cores[index];
      }
      break;
    }
  }
  *out = identity;
  *error = result;
  return result == IdentifyError::None;
}

void describe(const Identity& identity, uint64_t sram_bytes, uint32_t pmu_counters, FixedString<128>& out) {
  out.clear();
  (void)out.append(product_name(identity.product));
  (void)out.append(" arch v");
  (void)out.append_uint(identity.arch_major);
  (void)out.push_back('.');
  (void)out.append_uint(identity.arch_minor);
  (void)out.push_back('.');
  (void)out.append_uint(identity.arch_patch);
  (void)out.append(", rev r");
  (void)out.append_uint(identity.revision_major);
  (void)out.push_back('p');
  (void)out.append_uint(identity.revision_minor);
  (void)out.append(", cmd stream ver");
  (void)out.append_uint(identity.cmd_stream_version);
  (void)out.append(", ");
  (void)out.append_uint(identity.macs());
  (void)out.append(" MACs, ");
  (void)out.append_uint(sram_bytes / 1024);
  (void)out.append(" KB SRAM, ");
  (void)out.append_uint(pmu_counters);
  (void)out.append(" PMU cntrs");
}

}  // namespace hardware::ethos_u
