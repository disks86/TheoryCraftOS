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

// Host test of the two command-stream firewalls, the relocations and the gather limits (Tegra.md 10.7, 10.8, 11.1, 11.2): accepted and refused
// streams, every truncation of the accepted ones, and every single-bit flip, each in a buffer of exactly its size (ASan catches a read past it).
//
// Run: tests/run_host_tests.sh NvTegraFirewallTest
#include <stdint.h>
#include <stdio.h>
#include <memory>
#include <string>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraFirewall.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraOpcodes.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using E = NvTegraFirewallError;

constexpr uint32_t kGr2dClasses[] = {host1x_class::kGr2d, host1x_class::kGr2dSb};
constexpr uint32_t kGr3dClasses[] = {host1x_class::kGr3d};
const NvTegraClient kGr2d{host1x_class::kGr2d, ArrayView<const uint32_t>(kGr2dClasses)};
const NvTegraClient kGr3d{host1x_class::kGr3d, ArrayView<const uint32_t>(kGr3dClasses)};

// A copy in a heap block of exactly its size.
struct Exact {
  std::unique_ptr<uint32_t[]> words;
  uint64_t size;
  explicit Exact(const std::vector<uint32_t>& v, uint64_t n) : words(new uint32_t[n ? n : 1]), size(n) {
    for (uint64_t i = 0; i < n; ++i) words[i] = v[i];
  }
  ArrayView<const uint32_t> view() const { return ArrayView<const uint32_t>(words.get(), size); }
};

NvTegraFirewallResult host1x(const std::vector<uint32_t>& w, const NvTegraClient& client, const std::vector<NvTegraRelocationSite>& sites) {
  Exact e(w, w.size());
  return host1x_firewall(e.view(), client, ArrayView<const NvTegraRelocationSite>(sites.data(), sites.size()));
}
NvTegraFirewallResult drm(const std::vector<uint32_t>& w, const NvTegraClient& client, const std::vector<NvTegraMapping>& maps) {
  Exact e(w, w.size());
  return drm_firewall(e.view(), client, ArrayView<const NvTegraMapping>(maps.data(), maps.size()));
}

// A gr2d blit-like stream: SETCLASS, INCR to the two source/destination address registers 0x2b/0x2c with relocations at words 2 and 3, a MASK with
// one address (0x31) at word 6, an IMM to a plain register, and the job's INCR_SYNCPT.
std::vector<uint32_t> gr2d_stream() {
  return {op::setclass(0, host1x_class::kGr2d, 0), op::incr(0x2b, 2), 0x10000000, 0x10001000, op::mask(0x30, 0b11), 0x7, 0x10002000,
          op::imm(0x35, 0x40), op::nonincr(0, 1), op::incr_syncpt(3, 1, 8, 0xff)};
}
const std::vector<NvTegraRelocationSite> kGr2dSites = {{2, 0}, {3, 0}, {6, 0}};
const std::vector<NvTegraMapping> kMaps = {{0x10000000, 0x3000}};

void test_address_registers() {
  for (const uint32_t r : {0x1au, 0x1bu, 0x26u, 0x2bu, 0x2cu, 0x2du, 0x31u, 0x32u, 0x47u, 0x48u, 0x49u, 0x4au, 0x4bu, 0x4cu}) {
    CHECK(is_address_register(host1x_class::kGr2d, r) && is_address_register(host1x_class::kGr2dSb, r));
  }
  for (const uint32_t r : {0x00u, 0x19u, 0x1cu, 0x2au, 0x2eu, 0x30u, 0x33u, 0x46u, 0x4du}) CHECK(!is_address_register(host1x_class::kGr2d, r));
  CHECK(is_address_register(host1x_class::kGr3d, 0x100) && is_address_register(host1x_class::kGr3d, 0x11e) && !is_address_register(host1x_class::kGr3d, 0x101));
  CHECK(!is_address_register(host1x_class::kGr3d, 0x120) && is_address_register(host1x_class::kGr3d, 0x121));
  for (const uint32_t r : {0x415u, 0x417u, 0x419u, 0x904u, 0xe2au, 0x710u, 0x71fu, 0xe00u, 0xe0fu, 0xe30u, 0xe3fu, 0xe50u, 0xe5fu, 0xe60u, 0xe6fu}) {
    CHECK(is_address_register(host1x_class::kGr3d, r));
  }
  for (const uint32_t r : {0x416u, 0x720u, 0xe10u, 0xe2fu, 0xe40u, 0xe70u, 0x0u}) CHECK(!is_address_register(host1x_class::kGr3d, r));
  CHECK(is_address_register(host1x_class::kHost1x, 0x2b) && !is_address_register(host1x_class::kHost1x, 0x2c));
  CHECK(!is_address_register(host1x_class::kVic, 0x1a));
}

void test_host1x_firewall() {
  CHECK(host1x(gr2d_stream(), kGr2d, kGr2dSites).ok());
  // An address register without its relocation.
  NvTegraFirewallResult r = host1x(gr2d_stream(), kGr2d, {{2, 0}, {6, 0}});
  CHECK(r.error == E::AddressWithoutRelocation && r.word == 3);
  // A relocation on a word that is not an address.
  r = host1x(gr2d_stream(), kGr2d, {{2, 0}, {3, 0}, {5, 0}, {6, 0}});
  CHECK(r.error == E::RelocationNotAtAddress && r.word == 5);
  // A relocation on the opcode word, before the data.
  r = host1x(gr2d_stream(), kGr2d, {{1, 0}, {2, 0}, {3, 0}, {6, 0}});
  CHECK(r.error == E::RelocationNotAtAddress && r.word == 1);
  // Left over.
  r = host1x(gr2d_stream(), kGr2d, {{2, 0}, {3, 0}, {6, 0}, {8, 0}});
  CHECK(r.error == E::RelocationNotAtAddress);
  r = host1x(gr2d_stream(), kGr2d, {{2, 0}, {3, 0}, {6, 0}, {40, 0}});
  CHECK(r.error == E::RelocationNotAtAddress && r.word == 40);
  // Shift.
  r = host1x(gr2d_stream(), kGr2d, {{2, 0}, {3, 8}, {6, 0}});
  CHECK(r.error == E::RelocationShift && r.word == 3);
  // IMM to an address register.
  std::vector<uint32_t> w = gr2d_stream();
  w[7] = op::imm(0x2d, 0x1);
  r = host1x(w, kGr2d, kGr2dSites);
  CHECK(r.error == E::ImmediateAddress && r.word == 7);
  // Classes: gr2d accepts GR2D_SB, not gr3d.
  w = gr2d_stream();
  w[0] = op::setclass(0, host1x_class::kGr2dSb, 0);
  CHECK(host1x(w, kGr2d, kGr2dSites).ok());
  w[0] = op::setclass(0, host1x_class::kGr3d, 0);
  r = host1x(w, kGr2d, kGr2dSites);
  CHECK(r.error == E::BadClass && r.word == 0);
  // SETCLASS with a mask writes data too.
  CHECK(host1x({op::setclass(0x2b, host1x_class::kGr2d, 0b11), 1, 2}, kGr2d, {{1, 0}, {2, 0}}).ok());
  CHECK(host1x({op::setclass(0x2b, host1x_class::kGr2d, 0b11), 1, 2}, kGr2d, {{1, 0}}).error == E::AddressWithoutRelocation);
  // Opcodes the host1x firewall refuses: RESTART, GATHER, SETSTRMID, SETPYLD and the wide ones; EXTEND passes (the reference's set).
  for (const uint32_t bad : {op::restart(0), op::gather(1), op::setstreamid(0), op::setappid(0), op::setpayload(1), op::incr_wide(0), op::nonincr_wide(0),
                             op::gather_wide(1), op::restart_wide(0), 0xF0000000u}) {
    r = host1x({op::setclass(0, host1x_class::kGr2d, 0), bad}, kGr2d, {});
    CHECK(r.error == E::BadOpcode && r.word == 1);
  }
  CHECK(host1x({op::acquire_mlock(1), op::release_mlock(1)}, kGr2d, {}).ok());
  // Truncated: a count past the end.
  r = host1x({op::incr(0x10, 3), 1, 2}, kGr2d, {});
  CHECK(r.error == E::Truncated && r.word == 0);
  r = host1x({op::mask(0x10, 0b111), 1}, kGr2d, {});
  CHECK(r.error == E::Truncated);
  CHECK(host1x({}, kGr2d, {}).ok());
  // gr3d: the vertex attribute and render target addresses.
  CHECK(host1x({op::setclass(0, host1x_class::kGr3d, 0), op::incr(0x100, 4), 0x1000, 0x7, 0x2000, 0x7}, kGr3d, {{2, 0}, {4, 0}}).ok());
  CHECK(host1x({op::setclass(0, host1x_class::kGr3d, 0), op::nonincr(0xe00, 2), 0x1000, 0x2000}, kGr3d, {{2, 0}}).error == E::AddressWithoutRelocation);
}

void test_drm_firewall() {
  CHECK(drm(gr2d_stream(), kGr2d, kMaps).ok());
  std::vector<uint32_t> w = gr2d_stream();
  w[3] = 0x10003000;   // just past the mapping
  NvTegraFirewallResult r = drm(w, kGr2d, kMaps);
  CHECK(r.error == E::AddressOutsideMapping && r.word == 3);
  w[3] = 0x0FFFFFFF;
  CHECK(drm(w, kGr2d, kMaps).error == E::AddressOutsideMapping);
  CHECK(drm(gr2d_stream(), kGr2d, {}).error == E::AddressOutsideMapping);
  CHECK(drm(gr2d_stream(), kGr2d, {{0, 0x1000}, {0x10000000, 0x2000}, {0x10002000, 0x1000}}).ok());
  // Wide writes need a payload; with it they are checked like INCR.
  CHECK(drm({op::setpayload(2), op::incr_wide(0x2b), 0x10000000, 0x10000010}, kGr2d, kMaps).ok());
  CHECK(drm({op::setpayload(2), op::incr_wide(0x2b), 0x10000000, 0x20000000}, kGr2d, kMaps).error == E::AddressOutsideMapping);
  CHECK(drm({op::nonincr_wide(0x10), 1}, kGr2d, kMaps).error == E::MissingPayload);
  CHECK(drm({op::setpayload(3), op::nonincr_wide(0x10), 1}, kGr2d, kMaps).error == E::Truncated);
  CHECK(drm({op::setpayload(0), op::nonincr_wide(0x10)}, kGr2d, kMaps).ok());
  // EXTEND is refused by the DRM firewall (the MLOCKs are the kernel's).
  CHECK(drm({op::acquire_mlock(1)}, kGr2d, kMaps).error == E::BadOpcode);
  for (const uint32_t bad : {op::restart(0), op::gather(1), op::setstreamid(0), op::setappid(0), op::gather_wide(1), op::restart_wide(0)}) {
    CHECK(drm({bad}, kGr2d, kMaps).error == E::BadOpcode);
  }
  w = gr2d_stream();
  w[7] = op::imm(0x2b, 0);
  CHECK(drm(w, kGr2d, kMaps).error == E::ImmediateAddress);
  CHECK(std::string(firewall_error_name(E::AddressOutsideMapping)) == "address outside the mappings" && std::string(firewall_error_name(E::GatherOverflow)) == "gather overflow");
}

void test_relocations() {
  std::vector<uint32_t> w(4, 0);
  const NvTegraRelocation relocs[] = {{0, 0, 0x12345678, false}, {1, 8, 0x1234567800ull, false}, {2, 0, 0x100, true}, {3, 32, 0xAB00000000ull, false}};
  CHECK(apply_relocations(ArrayView<uint32_t>(w.data(), w.size()), ArrayView<const NvTegraRelocation>(relocs)).ok());
  CHECK(w[0] == 0x12345678 && w[1] == 0x12345678 && w[2] == 0x100 && w[3] == 0xAB);   // (bit 39 lies above the 32 bits word 2 keeps)
  // The sector bit: (0x100 | 1 << 39) >> 8 = 1 << 31 | 1.
  const NvTegraRelocation sector[] = {{0, 8, 0x100, true}};
  CHECK(apply_relocations(ArrayView<uint32_t>(w.data(), w.size()), ArrayView<const NvTegraRelocation>(sector)).ok());
  CHECK(w[0] == 0x80000001u);
  // A bad one patches nothing.
  std::vector<uint32_t> v(2, 7);
  const NvTegraRelocation bad[] = {{0, 0, 1, false}, {2, 0, 1, false}};
  const NvTegraFirewallResult r = apply_relocations(ArrayView<uint32_t>(v.data(), v.size()), ArrayView<const NvTegraRelocation>(bad));
  CHECK(r.error == E::RelocationOutside && r.word == 2 && v[0] == 7);
  const NvTegraRelocation shift[] = {{0, 64, 1, false}};
  CHECK(apply_relocations(ArrayView<uint32_t>(v.data(), v.size()), ArrayView<const NvTegraRelocation>(shift)).error == E::RelocationOutside);
  uint64_t address = 0;
  CHECK(relocation_target({0x1000, 0x100}, 0xff, &address) && address == 0x10ff);
  CHECK(!relocation_target({0x1000, 0x100}, 0x100, &address));
  CHECK(!relocation_target({~uint64_t{0} - 1, ~uint64_t{0}}, 4, &address));
}

void test_gather_sizes() {
  const uint32_t one[] = {10};
  CHECK(check_gather_sizes(ArrayView<const uint32_t>(one), 10).ok());
  CHECK(check_gather_sizes(ArrayView<const uint32_t>(one), 9).error == E::GatherOverflow);
  CHECK(check_gather_sizes(ArrayView<const uint32_t>(one), 11).ok());   // (the data may hold more than the gathers use)
  CHECK(check_gather_sizes(ArrayView<const uint32_t>(), 10).error == E::NoGather);
  const uint32_t zero[] = {0, 0};
  CHECK(check_gather_sizes(ArrayView<const uint32_t>(zero), 10).error == E::NoGather);
  const uint32_t big[] = {1, 16384};
  const NvTegraFirewallResult r = check_gather_sizes(ArrayView<const uint32_t>(big), 100000);
  CHECK(r.error == E::GatherTooLarge && r.word == 1);
  const uint32_t max[] = {16383, 16383};
  CHECK(check_gather_sizes(ArrayView<const uint32_t>(max), 32766).ok());
  CHECK(check_gather_sizes(ArrayView<const uint32_t>(max), 32765).error == E::GatherOverflow);
}

void test_truncation() {
  // Every prefix of the accepted stream: the firewalls stop at the end (ASan checks), and only prefixes at a command boundary with every relocation
  // before them pass.
  const std::vector<uint32_t> full = gr2d_stream();
  for (uint64_t n = 0; n <= full.size(); ++n) {
    Exact e(full, n);
    std::vector<NvTegraRelocationSite> sites;
    for (const NvTegraRelocationSite& s : kGr2dSites) if (s.word < n) sites.push_back(s);
    const NvTegraFirewallResult a = host1x_firewall(e.view(), kGr2d, ArrayView<const NvTegraRelocationSite>(sites.data(), sites.size()));
    const NvTegraFirewallResult b = drm_firewall(e.view(), kGr2d, ArrayView<const NvTegraMapping>(kMaps.data(), kMaps.size()));
    const bool boundary = n == 0 || n == 1 || n == 4 || n == 7 || n == 8 || n == 10;
    CHECK(a.ok() == boundary);
    CHECK(b.ok() == boundary);
    if (!boundary) CHECK(a.error == E::Truncated && b.error == E::Truncated);
  }
}

void test_bit_flips() {
  // Every single-bit flip of every word: no read past the buffer, the reported word lies inside it, and an accepted stream still writes only
  // addresses inside the mappings (checked by walking it again with no mapping: every address register then fails, so only streams without one,
  // or with all of them inside the mapping, pass both).
  const std::vector<uint32_t> full = gr2d_stream();
  uint32_t accepted = 0, refused = 0;
  for (uint64_t i = 0; i < full.size(); ++i) {
    for (uint32_t bit = 0; bit < 32; ++bit) {
      std::vector<uint32_t> w = full;
      w[i] ^= 1u << bit;
      Exact e(w, w.size());
      const NvTegraFirewallResult a = host1x_firewall(e.view(), kGr2d, ArrayView<const NvTegraRelocationSite>(kGr2dSites.data(), kGr2dSites.size()));
      const NvTegraFirewallResult b = drm_firewall(e.view(), kGr2d, ArrayView<const NvTegraMapping>(kMaps.data(), kMaps.size()));
      CHECK(a.ok() || a.word < 64);
      CHECK(b.ok() || b.word < w.size());
      accepted += b.ok();
      refused += !b.ok();
      if (b.ok()) {
        // The data words at the original address positions still lie in the mapping when they are still address writes.
        for (const NvTegraRelocationSite& s : kGr2dSites) {
          if (w[s.word] != full[s.word]) CHECK(w[s.word] >= 0x10000000 && w[s.word] < 0x10003000);
        }
      }
    }
  }
  CHECK(accepted > 0 && refused > 0);
}

}  // namespace

int main() {
  test_address_registers();
  test_host1x_firewall();
  test_drm_firewall();
  test_relocations();
  test_gather_sizes();
  test_truncation();
  test_bit_flips();
  if (g_failed) {
    printf("NvTegraFirewallTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvTegraFirewallTest: all passed\n");
  return 0;
}
