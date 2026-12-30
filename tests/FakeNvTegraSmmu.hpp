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

// A model of the platform's IOMMUs as the Tegra unit sees them (integration request R5; Tegra.md 9.1): domains with an aperture and a page size, a
// mapping table per domain, and the masters (stream IDs or swgroups) attached to each. It records what a real SMMU would get wrong silently:
//
// - a map that overlaps a live mapping, is not page-aligned, or has no access bit; an unmap of a range that is not exactly one live mapping;
// - a master attached to two domains at once, a detach of a master that is not attached, a domain destroyed with mappings or masters left in it.
//
// Every call takes one (recursive) mutex, so threads may drive several domains at once.
//
// translate() resolves an IOVA of the domain a master is attached to, as the master's DMA would (so a test can follow an engine's fetch).
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraIommu.hpp"

namespace drivertest {

class FakeNvTegraSmmu final : public hardware::nv_tegra::INvTegraIommu {
 public:
  struct Mapping {
    uint64_t physical = 0, bytes = 0;
    uint32_t access = 0;
  };
  class Domain final : public hardware::nv_tegra::INvTegraIommuDomain {
   public:
    Domain(FakeNvTegraSmmu& owner, uint32_t provider_phandle) : provider(provider_phandle), owner_(owner) {}
    uint32_t page_bytes() const override { return owner_.page_bytes; }
    uint64_t aperture_start() const override { return owner_.aperture_start; }
    uint64_t aperture_last() const override { return owner_.aperture_last; }
    bool map(uint64_t iova, uint64_t physical, uint64_t bytes, uint32_t access) override {
      std::lock_guard<std::recursive_mutex> guard(owner_.mutex_);
      ++owner_.map_calls;
      if (owner_.refuse_maps) return false;
      const uint64_t mask = owner_.page_bytes - 1;
      if (((iova | physical | bytes) & mask) != 0 || bytes == 0) owner_.violations.push_back("unaligned map at " + hex(iova));
      if ((access & hardware::nv_tegra::kIommuReadWrite) == 0) owner_.violations.push_back("map without access at " + hex(iova));
      if (iova < owner_.aperture_start || iova + bytes - 1 > owner_.aperture_last) owner_.violations.push_back("map outside the aperture at " + hex(iova));
      for (const auto& [at, m] : maps) {
        if (iova < at + m.bytes && at < iova + bytes) owner_.violations.push_back("overlapping map at " + hex(iova));
      }
      maps[iova] = Mapping{physical, bytes, access};
      return true;
    }
    void unmap(uint64_t iova, uint64_t bytes) override {
      std::lock_guard<std::recursive_mutex> guard(owner_.mutex_);
      auto it = maps.find(iova);
      if (it == maps.end() || it->second.bytes != bytes) {
        owner_.violations.push_back("unmap of what is not mapped at " + hex(iova));
        return;
      }
      maps.erase(it);
      ++owner_.tlb_flushes;
    }
    bool attach(const hardware::driver::PlatformReference& iommu) override {
      std::lock_guard<std::recursive_mutex> guard(owner_.mutex_);
      if (owner_.refuse_attach) return false;
      if (iommu.provider != provider) owner_.violations.push_back("attach of a master of another IOMMU");
      const uint32_t master = iommu.cells[0];
      if (owner_.attached_to_.count(master)) owner_.violations.push_back("master " + hex(master) + " attached twice");
      owner_.attached_to_[master] = this;
      masters.push_back(master);
      return true;
    }
    void detach(const hardware::driver::PlatformReference& iommu) override {
      std::lock_guard<std::recursive_mutex> guard(owner_.mutex_);
      const uint32_t master = iommu.cells[0];
      auto it = owner_.attached_to_.find(master);
      if (it == owner_.attached_to_.end() || it->second != this) {
        owner_.violations.push_back("detach of master " + hex(master) + " that is not attached here");
        return;
      }
      owner_.attached_to_.erase(it);
      for (size_t i = 0; i < masters.size(); ++i) {
        if (masters[i] == master) {
          masters.erase(masters.begin() + static_cast<long>(i));
          break;
        }
      }
    }
    // The bus address of `iova`, if mapped.
    bool resolve(uint64_t iova, uint64_t* bus, uint32_t* access = nullptr) const {
      std::lock_guard<std::recursive_mutex> guard(owner_.mutex_);
      for (const auto& [at, m] : maps) {
        if (iova >= at && iova - at < m.bytes) {
          *bus = m.physical + (iova - at);
          if (access) *access = m.access;
          return true;
        }
      }
      return false;
    }

    std::map<uint64_t, Mapping> maps;
    std::vector<uint32_t> masters;
    uint32_t provider;

   private:
    FakeNvTegraSmmu& owner_;
  };

  // Switches.
  uint32_t page_bytes = 4096;
  uint64_t aperture_start = 0;
  uint64_t aperture_last = (1ull << 40) - 1;
  bool refuse_create = false;
  bool refuse_maps = false;
  bool refuse_attach = false;
  uint32_t known_provider = 0;   // non-zero: create_domain refuses every other provider

  // What happened.
  std::vector<std::string> violations;
  uint32_t created = 0, destroyed = 0, map_calls = 0, tlb_flushes = 0;

  hardware::nv_tegra::INvTegraIommuDomain* create_domain(uint32_t provider) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    if (refuse_create || (known_provider != 0 && provider != known_provider)) return nullptr;
    ++created;
    domains_.push_back(std::make_unique<Domain>(*this, provider));
    return domains_.back().get();
  }
  void destroy_domain(hardware::nv_tegra::INvTegraIommuDomain* domain) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (size_t i = 0; i < domains_.size(); ++i) {
      if (domains_[i].get() != domain) continue;
      if (!domains_[i]->maps.empty()) violations.push_back("domain destroyed with " + std::to_string(domains_[i]->maps.size()) + " mappings");
      if (!domains_[i]->masters.empty()) violations.push_back("domain destroyed with masters attached");
      domains_.erase(domains_.begin() + static_cast<long>(i));
      ++destroyed;
      return;
    }
    violations.push_back("destroy of an unknown domain");
  }

  uint32_t live_domains() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return static_cast<uint32_t>(domains_.size());
  }
  Domain* domain(uint32_t index) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return index < domains_.size() ? domains_[index].get() : nullptr;
  }
  // The domain master `master` (stream ID or swgroup) is attached to (null: none).
  Domain* domain_of(uint32_t master) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    auto it = attached_to_.find(master);
    return it == attached_to_.end() ? nullptr : it->second;
  }
  // What the DMA of `master` at `iova` reaches.
  bool translate(uint32_t master, uint64_t iova, uint64_t* bus, uint32_t* access = nullptr) const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const Domain* d = domain_of(master);
    return d && d->resolve(iova, bus, access);
  }
  uint64_t mapping_count() const {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    uint64_t n = 0;
    for (const auto& d : domains_) n += d->maps.size();
    return n;
  }

 private:
  mutable std::recursive_mutex mutex_;
  std::vector<std::unique_ptr<Domain>> domains_;
  std::map<uint32_t, Domain*> attached_to_;
};

// An `iommus` reference to master `master` of IOMMU `provider`.
inline hardware::driver::PlatformReference nv_tegra_smmu_reference(uint32_t provider, uint32_t master) {
  hardware::driver::PlatformReference r;
  r.kind = hardware::driver::PlatformReferenceKind::Iommu;
  r.provider = provider;
  r.cells[0] = master;
  r.cell_count = 1;
  return r;
}

}  // namespace drivertest
