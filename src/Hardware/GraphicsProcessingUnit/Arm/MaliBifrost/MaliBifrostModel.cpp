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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostModel.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

namespace hardware::mali_bifrost {

GpuIdFields decode_gpu_id(uint32_t raw) {
  GpuIdFields id;
  id.raw = raw;
  id.arch_major = static_cast<uint8_t>(reg::kGpuIdArchMajor.take(raw));
  id.arch_minor = static_cast<uint8_t>(reg::kGpuIdArchMinor.take(raw));
  id.arch_revision = static_cast<uint8_t>(reg::kGpuIdArchRev.take(raw));
  id.product_major = static_cast<uint8_t>(reg::kGpuIdProductMajor.take(raw));
  id.version_major = static_cast<uint8_t>(reg::kGpuIdVersionMajor.take(raw));
  id.version_minor = static_cast<uint8_t>(reg::kGpuIdVersionMinor.take(raw));
  id.version_status = static_cast<uint8_t>(reg::kGpuIdVersionStatus.take(raw));
  id.product_id = static_cast<uint16_t>(raw >> 16);
  id.revision = static_cast<uint16_t>(raw);
  return id;
}

namespace {

constexpr uint32_t f(Feature x) { return feature_bit(x); }
constexpr uint32_t i(Issue x) { return issue_bit(x); }

// Every Bifrost part has these (the "yes" rows of the feature table).
constexpr uint32_t kCommonFeatures = f(Feature::JobchainDisambiguation) | f(Feature::PwronDuringPwroffTrans) | f(Feature::Xaffinity) |
                                     f(Feature::ThreadGroupSplit) | f(Feature::FlushReduction) | f(Feature::ProtectedMode) | f(Feature::Aarch64Mmu) |
                                     f(Feature::CoherencyReg);
constexpr uint32_t kDebug = f(Feature::ProtectedDebugMode);
constexpr uint32_t kIdvs = f(Feature::IdvsGroupSize);
constexpr uint32_t kTlsAndL2 = f(Feature::TlsHashing) | f(Feature::ThreeBitExtRwL2MmuConfig);

constexpr Model kModels[kProductCount] = {
    {Product::G71, "Mali-G71", "g71", "TMIX", 0x6000, 0x060000, kCommonFeatures, kCommonFeatures, {4096, 4096, 1, 1, 12, Anisotropy::None, 0}},
    {Product::G72, "Mali-G72", "g72", "THEX", 0x6001, 0x060201, kCommonFeatures | kDebug, kCommonFeatures | kDebug,
     {8192, 4096, 1, 1, 12, Anisotropy::FromRevision, revision_of(0, 3)}},
    {Product::G51, "Mali-G51", "g51", "TSIX", 0x7000, 0x070000, kCommonFeatures | kDebug, kCommonFeatures | kDebug,
     {8192, 8192, 2, 2, 12, Anisotropy::FromRevision, revision_of(1, 1)}},
    {Product::G76, "Mali-G76", "g76", "TNOX", 0x7001, 0x070201, kCommonFeatures | kDebug | kIdvs | kTlsAndL2, kCommonFeatures | kDebug | kIdvs | kTlsAndL2,
     {16384, 8192, 2, 2, 24, Anisotropy::All, 0}},
    // G52: Linux has no TLS hashing and the 2-bit L2_MMU_CONFIG; kbase (TGOX, product 7.2) has both.
    {Product::G52, "Mali-G52", "g52", "TGOX", 0x7002, 0x070202, kCommonFeatures | kDebug | kIdvs, kCommonFeatures | kDebug | kIdvs | kTlsAndL2,
     {16384, 8192, 2, 2, 24, Anisotropy::All, 0}},
    {Product::G52R1, "Mali-G52 r1", "g52", "TGOX", 0x7002, 0x070402, kCommonFeatures | kDebug | kIdvs, kCommonFeatures | kDebug | kIdvs | kTlsAndL2,
     {8192, 8192, 2, 2, 24, Anisotropy::All, 0}},
    // G31: Linux gives it TLS hashing and the 3-bit layout; kbase (TDVX, product 7.3) neither.
    {Product::G31, "Mali-G31", "g31", "TDVX", 0x7003, 0x070003, kCommonFeatures | kDebug | kTlsAndL2, kCommonFeatures | kDebug,
     {8192, 8192, 2, 2, 8, Anisotropy::All, 0}},
};

// --- The errata lists (section 16), shared pieces first.
constexpr uint32_t kG71Base = i(Issue::I9435) | i(Issue::I10682) | i(Issue::I11054) | i(Issue::Tmix7891) | i(Issue::Tmix8042) | i(Issue::Tmix8133) |
                              i(Issue::Tmix8138) | i(Issue::Tmix8206) | i(Issue::Tmix8343) | i(Issue::Tmix8463) | i(Issue::Tmix8456) | i(Issue::Tmix8438) |
                              i(Issue::Tsix2033) | i(Issue::Ttrx921) | i(Issue::Gpu2017_1336) | i(Issue::Titanhw2710) | i(Issue::Gpu2022Pro148) |
                              i(Issue::Titanhw2938);
constexpr uint32_t kG72Base = i(Issue::I9435) | i(Issue::I10682) | i(Issue::I11054) | i(Issue::Tmix7891) | i(Issue::Tmix8042) | i(Issue::Tmix8133) |
                              i(Issue::Tsix2033) | i(Issue::Ttrx921) | i(Issue::Gpu2017_1336) | i(Issue::Titanhw2710) | i(Issue::Gpu2022Pro148) |
                              i(Issue::Titanhw2938);
constexpr uint32_t kG51Base = i(Issue::I9435) | i(Issue::I11054) | i(Issue::Tmix8133) | i(Issue::Tsix1116) | i(Issue::Tsix2033) | i(Issue::Tsix1792) |
                              i(Issue::Ttrx921) | i(Issue::Gpu2017_1336) | i(Issue::Ttrx3464) | i(Issue::Titanhw2710) | i(Issue::Gpu2022Pro148) |
                              i(Issue::Titanhw2938);
constexpr uint32_t kG31Base = i(Issue::I9435) | i(Issue::Tmix8133) | i(Issue::Tsix1116) | i(Issue::Tsix2033) | i(Issue::Ttrx921) | i(Issue::Gpu2017_1336) |
                              i(Issue::Ttrx3464) | i(Issue::Titanhw2710) | i(Issue::Gpu2022Pro148) | i(Issue::Titanhw2938);

struct ErrataRow {
  Product product;     // G52 r1 uses the G52 rows (kbase lists errata by the TGOX revision)
  uint16_t revision;   // GPU_ID[15:0]
  uint32_t issues;
  uint8_t readings;    // bit 0: Reading::Linux, bit 1: Reading::Kbase
};
constexpr uint8_t kBoth = 3, kLinuxOnly = 1, kKbaseOnly = 2;

// In ascending revision order per product (the fallback for an unlisted revision takes the newest row not newer than the part).
constexpr ErrataRow kErrata[] = {
    {Product::G71, revision_of(0, 0, 1), kG71Base | i(Issue::T76x3953), kBoth},
    {Product::G71, revision_of(0, 0, 2), kG71Base | i(Issue::Tmix7940), kBoth},
    {Product::G71, revision_of(0, 1), kG71Base | i(Issue::Tmix7940), kBoth},
    {Product::G72, revision_of(0, 0), kG72Base, kBoth},
    {Product::G72, revision_of(0, 1), kG72Base, kBoth},
    {Product::G72, revision_of(0, 2), kG72Base, kBoth},
    {Product::G72, revision_of(0, 3), kG72Base & ~i(Issue::I11054), kBoth},
    {Product::G51, revision_of(0, 0), kG51Base, kBoth},
    {Product::G51, revision_of(0, 1), kG51Base, kBoth},
    {Product::G51, revision_of(1, 0), kG51Base & ~i(Issue::Tsix1792), kBoth},
    {Product::G51, revision_of(1, 1), kG51Base & ~i(Issue::Tsix1792) & ~i(Issue::I11054), kBoth},
    {Product::G31, revision_of(0, 0), kG31Base, kBoth},
    // Linux attaches TGOX_R1_1234 to G31 r1p0; kbase to TGOX (G52) r1p0.
    {Product::G31, revision_of(1, 0), kG31Base | i(Issue::TgoxR1_1234), kLinuxOnly},
    {Product::G76, revision_of(0, 0), kG31Base | i(Issue::Tnox1194) | i(Issue::Krakehw2321), kBoth},
    {Product::G52, revision_of(0, 0), kG31Base | i(Issue::Tnox1194) | i(Issue::Krakehw2321), kBoth},
    {Product::G52, revision_of(1, 0), kG31Base | i(Issue::TgoxR1_1234) | i(Issue::Krakehw2321), kKbaseOnly},
    {Product::G52, revision_of(1, 0), kG31Base | i(Issue::Krakehw2321), kLinuxOnly},
};

constexpr const char* kIssueNames[] = {"9435",          "10682",        "11054",       "T76X_3953",   "TMIX_7891",    "TMIX_7940",    "TMIX_8042",
                                       "TMIX_8133",     "TMIX_8138",    "TMIX_8206",   "TMIX_8343",   "TMIX_8463",    "TMIX_8456",    "TMIX_8438",
                                       "TSIX_2033",     "TTRX_921",     "GPU2017_1336", "TITANHW_2710", "GPU2022PRO_148", "TITANHW_2938", "TSIX_1116",
                                       "TSIX_1792",     "TTRX_3464",    "TNOX_1194",   "KRAKEHW_2321", "TGOX_R1_1234"};
static_assert(sizeof(kIssueNames) / sizeof(kIssueNames[0]) == static_cast<uint32_t>(Issue::Count));

}  // namespace

const char* issue_name(Issue issue) {
  const uint32_t index = static_cast<uint32_t>(issue);
  return index < static_cast<uint32_t>(Issue::Count) ? kIssueNames[index] : "unknown";
}

const Model& model(Product product) {
  const uint32_t index = static_cast<uint32_t>(product);
  return kModels[index < kProductCount ? index : 0];
}

Identification identify(const GpuIdFields& id, Reading reading) {
  Identification out;
  const uint16_t linux_id = id.linux_product_id();
  // The Linux product decides features and errata; the first table entry with that id is the base model (G52 before G52 r1).
  const Model* base = nullptr;
  for (const Model& m : kModels) {
    if (m.linux_product_id == linux_id) {
      base = &m;
      break;
    }
  }
  if (!base) [[unlikely]] return out;
  // The Mesa key picks the model data (G52 versus G52 r1, which differ in tile-buffer size).
  out.model = base;
  for (const Model& m : kModels) {
    if (m.linux_product_id == linux_id && m.mesa_key == id.mesa_key()) {
      out.model = &m;
      out.mesa_exact = true;
      break;
    }
  }
  out.arch_major = id.arch_major;
  out.features = reading == Reading::Kbase ? out.model->features_kbase : out.model->features_linux;
  // Errata: the rows of the base product (G52 r1 is a TGOX for kbase's tables).
  const uint8_t want = reading == Reading::Kbase ? kKbaseOnly : kLinuxOnly;
  const ErrataRow* exact = nullptr;
  const ErrataRow* cleared = nullptr;
  const ErrataRow* older = nullptr;   // the newest row not newer than the part
  const ErrataRow* oldest = nullptr;
  for (const ErrataRow& row : kErrata) {
    if (row.product != base->product || (row.readings & want) == 0) continue;
    if (!oldest) oldest = &row;
    if (row.revision == id.revision) exact = &row;
    if ((id.revision & 0xFFF0u) == row.revision) cleared = &row;
    if (row.revision <= id.revision) older = &row;
  }
  const ErrataRow* chosen = exact ? exact : cleared;
  out.revision_listed = chosen != nullptr;
  if (!chosen) chosen = older ? older : oldest;
  if (chosen) {
    out.issues = chosen->issues;
    out.errata_revision = chosen->revision;
  }
  switch (out.model->data.anisotropy) {
    case Anisotropy::None: out.anisotropic_filtering = false; break;
    case Anisotropy::All: out.anisotropic_filtering = true; break;
    case Anisotropy::FromRevision: out.anisotropic_filtering = (id.revision & 0xFFF0u) >= out.model->data.anisotropy_from; break;
  }
  return out;
}

}  // namespace hardware::mali_bifrost
