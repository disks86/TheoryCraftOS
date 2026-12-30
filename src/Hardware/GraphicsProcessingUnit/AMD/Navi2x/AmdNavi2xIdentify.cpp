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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"

namespace hardware::amd_navi2x {
namespace {

using amd_core::DiscoveryTable;
using amd_core::Ip;
using amd_core::IpEntry;

constexpr uint32_t kSdmaInstanceStride = 0x600;      // 5.2: instance 1 at instance 0 + 0x600 dwords
constexpr uint32_t kSdmaUpperInstanceStride = 0x400; // instance 3 at instance 2 + 0x400 in GC segment 2
constexpr uint32_t kSdmaHypStride = 0x20;
constexpr uint32_t kSdmaHypFirst = 0x5880, kSdmaHypLast = 0x5893;

constexpr Ip kSdmaSlots[] = {Ip::kSdma0, Ip::kSdma1, Ip::kSdma2, Ip::kSdma3};

}  // namespace

const char* identify_status_name(IdentifyStatus status) {
  switch (status) {
    case IdentifyStatus::kOk: return "ok";
    case IdentifyStatus::kNoTable: return "no IP discovery table";
    case IdentifyStatus::kNotGfx103: return "not a GC 10.3 chip";
    case IdentifyStatus::kMissingBlock: return "a required block is not listed";
    case IdentifyStatus::kUnsupportedBlock: return "a block version is not supported";
    case IdentifyStatus::kBadBases: return "missing segment bases";
  }
  return "unknown";
}

IdentifyStatus identify_from_discovery(const DiscoveryTable& table, const amd_core::PciIdentity& pci, Navi2xIdentity* out) {
  *out = Navi2xIdentity{};
  if (!table.valid) [[unlikely]] return IdentifyStatus::kNoTable;
  const IpEntry* gc = table.find(Ip::kGc);
  if (!gc) [[unlikely]] return IdentifyStatus::kNotGfx103;
  Navi2xIdentity id;
  id.chip = chip_from_gc(gc->version);
  id.info = chip_info(id.chip);
  if (!id.info) [[unlikely]] return IdentifyStatus::kNotGfx103;
  id.gc = gc->version;

  const IpEntry* hdp = table.find(Ip::kHdp);
  const IpEntry* mmhub = table.find(Ip::kMmhub);
  const IpEntry* nbio = table.find(Ip::kNbio);
  const IpEntry* oss = table.find(Ip::kOsssys);
  const IpEntry* smuio = table.find(Ip::kSmuio);
  const IpEntry* mp1 = table.find(Ip::kMp1);
  const IpEntry* sdma0 = table.find(Ip::kSdma0);
  if (!hdp || !mmhub || !nbio || !oss || !smuio || !mp1 || !sdma0) [[unlikely]] return IdentifyStatus::kMissingBlock;
  id.hdp = hdp->version;
  id.mmhub = mmhub->version;
  id.nbio = nbio->version;
  id.oss = oss->version;
  id.smuio = smuio->version;
  id.mp1 = mp1->version;
  id.sdma = sdma0->version;
  id.hdp_sequences = hdp_sequences(id.hdp);
  id.mmhub_sequences = mmhub_sequences(id.mmhub);
  id.mmhub_clients = mmhub_clients(id.mmhub);
  id.nbio_sequences = nbio_sequences(id.nbio);
  id.smuio_sequences = smuio_sequences(id.smuio);
  id.reset = reset_method(id.mp1);
  const bool sdma52 = id.sdma.major == 5 && id.sdma.minor == 2;
  if (id.hdp_sequences == HdpSequences::kUnknown || id.mmhub_clients == MmhubClients::kUnknown ||
      id.nbio_sequences == NbioSequences::kUnknown || id.smuio_sequences == SmuioSequences::kUnknown || !osssys_supported(id.oss) ||
      !sdma52) [[unlikely]] {
    return IdentifyStatus::kUnsupportedBlock;
  }

  // GC segment bases (4.2): 0 and 1 always, 2 where the table lists it (Navi 21's SDMA 2 and 3 need it).
  if (gc->base_count < 2) [[unlikely]] return IdentifyStatus::kBadBases;
  id.gc_bases.segment[0] = gc->base[0];
  id.gc_bases.segment[1] = gc->base[1];
  id.gc_bases.segment[2] = gc->base_count >= 3 ? gc->base[2] : 0;
  if (smuio->base_count < 2) [[unlikely]] return IdentifyStatus::kBadBases;
  id.smuio_segment0 = smuio->base[0];
  id.smuio_segment1 = smuio->base[1];
  id.nbio_segment5 = nbio->base_count >= 6 ? nbio->base[5] : 0;
  clock_counter_words(*id.info, id.smuio_segment1, &id.clock_upper_word, &id.clock_lower_word);
  if (mmhub->base_count < 1 || hdp->base_count < 1) [[unlikely]] return IdentifyStatus::kBadBases;
  for (uint32_t i = 0; i < 3 && i < mmhub->base_count; ++i) id.mmhub_bases[i] = mmhub->base[i];
  id.hdp_base = hdp->base[0];
  // OSSSYS segment bases (14.2: the IH registers are in segment 0).
  if (oss->base_count < 1) [[unlikely]] return IdentifyStatus::kBadBases;
  for (uint32_t i = 0; i < 2 && i < oss->base_count; ++i) id.oss_bases[i] = oss->base[i];
  if (const IpEntry* mp0 = table.find(Ip::kMp0)) id.mp0 = mp0->version;
  if (const IpEntry* thm = table.find(Ip::kThm)) id.thm = thm->version;
  const IpEntry* athub = table.find(Ip::kAthub);
  if (athub && athub->base_count >= 1) id.athub_base = athub->base[0];
  // MMHUB 2.3 programs its hub through segment 1, MMHUB 2.1 through segment 0 (KernelRegisters 3, 4).
  if (id.mmhub_sequences == MmhubSequences::kMmhub23 && id.mmhub_bases[1] == 0) [[unlikely]] return IdentifyStatus::kBadBases;

  // SDMA instances: the listed ones, in order, up to the chip's count of 1.3.
  for (const Ip slot : kSdmaSlots) {
    if (!table.find(slot)) break;
    ++id.sdma_instances;
  }
  if (id.sdma_instances > id.info->sdma_instances) id.sdma_instances = id.info->sdma_instances;
  if (id.sdma_instances > 2 && id.gc_bases.segment[2] == 0) [[unlikely]] return IdentifyStatus::kBadBases;

  // VCN: instances listed, minus harvested ones; Navi 22's wrong harvest table (1.2).
  const IpEntry* vcn0 = table.find(Ip::kVcn, 0);
  if (vcn0) id.vcn = vcn0->version;
  const amd_core::HarvestState harvest = amd_core::discovery_harvest(table, pci);
  id.vcn_harvest_mask = harvest.vcn;
  const IpEntry* vcn1 = table.find(Ip::kVcn, 1);
  if (vcn1 && vcn1_harvest_quirk(id.chip, pci.revision, vcn1->version)) {
    id.vcn_harvest_mask |= 2u;
    id.vcn1_quirk_applied = true;
  }
  for (uint8_t instance = 0; instance < 4; ++instance) {
    const IpEntry* entry = table.find(Ip::kVcn, instance);
    const bool present = entry != nullptr && ((id.vcn_harvest_mask >> instance) & 1u) == 0;
    id.vcn_instances += present;
    if (instance >= 2 || entry == nullptr) continue;   // VCN 3.x has at most two instances (1.3)
    id.vcn_present_mask |= static_cast<uint32_t>(present) << instance;
    for (uint32_t segment = 0; segment < 2 && segment < entry->base_count; ++segment) id.vcn_bases[instance][segment] = entry->base[segment];
  }
  for (uint32_t i = 0; i < table.vcn.instances && i < 4; ++i) {
    const uint32_t number = table.vcn.instance[i].number;
    if (number < 2) id.vcn_codec_disable[number] = table.vcn.instance[i].fuse;
  }
  if (harvest.vcn_jpeg_disabled) {
    id.vcn_instances = 0;
    id.vcn_present_mask = 0;
  }

  const IpEntry* dcn = table.find(Ip::kDce);
  if (dcn && (harvest.dmu & 1u) == 0) {
    id.dcn = dcn->version;
    id.display_pipes = display_pipes(id.dcn);
    for (uint32_t i = 0; i < 3 && i < dcn->base_count; ++i) id.dcn_bases[i] = dcn->base[i];
    id.dcn_base_count = dcn->base_count < 3 ? dcn->base_count : 3;
  }
  *out = id;
  return IdentifyStatus::kOk;
}

bool sdma_register_word(const Navi2xIdentity& id, uint32_t instance, uint32_t segment0_index, uint32_t* word) {
  if (instance >= id.sdma_instances) [[unlikely]] return false;
  if (instance < 2) {
    *word = id.gc_bases.segment[0] + segment0_index + instance * kSdmaInstanceStride;
  } else {
    *word = id.gc_bases.segment[2] + segment0_index + (instance - 2) * kSdmaUpperInstanceStride;
  }
  return true;
}

bool sdma_hyp_register_word(const Navi2xIdentity& id, uint32_t instance, uint32_t segment1_index, uint32_t* word) {
  if (instance >= id.sdma_instances || segment1_index < kSdmaHypFirst || segment1_index > kSdmaHypLast) [[unlikely]] return false;
  *word = id.gc_bases.segment[1] + segment1_index + instance * kSdmaHypStride;
  return true;
}

}  // namespace hardware::amd_navi2x
