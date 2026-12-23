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

// Host test of the GC 11 PCI identification (Navi3x.md 1.1, Navi3x.PciIds.md): the generated table against facts read from the
// companion by hand, the product lookup per revision, the registry patterns, and the match through AmdgpuCore's identification.
#include <stdio.h>
#include <string.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xPci.hpp"

using namespace hardware::amd_navi3x;
using hardware::amd_core::PciIdentity;
using hardware::amd_core::ip_version;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

bool same(const char* a, const char* b) { return a && b && strcmp(a, b) == 0; }

void test_table() {
  CHECK(sizeof(pci::kDevices) / sizeof(pci::kDevices[0]) == 23 && sizeof(pci::kProducts) / sizeof(pci::kProducts[0]) == 207);
  for (size_t i = 1; i < sizeof(pci::kDevices) / sizeof(pci::kDevices[0]); ++i) CHECK(pci::kDevices[i - 1].device < pci::kDevices[i].device);
  const pci::Device* navi31 = pci_device(0x744C);
  CHECK(navi31 && same(navi31->chip, "Navi 31") && navi31->gc == ip_version(11, 0, 0) && !navi31->gc_expected);
  const pci::Device* hawk = pci_device(0x1900);
  CHECK(hawk && hawk->gc == ip_version(11, 0, 1) && hawk->gc_expected && same(hawk->name, "HawkPoint1 [Radeon 760M / 780M Graphics]"));
  const pci::Device* krackan2 = pci_device(0x1902);
  CHECK(krackan2 && krackan2->gc == 0 && !krackan2->gc_expected);
  CHECK(pci_device(0x7499) && pci_device(0x7499)->gc == ip_version(11, 0, 2) && pci_device(0x1114) == &pci::kDevices[0]);
  // Not GPU functions of this family: the audio and USB functions, a pci.ids-only id, ids around the table.
  CHECK(!pci_device(0xAB30) && !pci_device(0x7446) && !pci_device(0x73F0) && !pci_device(0x0000) && !pci_device(0xFFFF) && !pci_device(0x7448 + 0x10));
  CHECK(same(product_name(0x7480, 0xC0), "AMD Radeon RX 7600 XT") && same(product_name(0x7499, 0xC1), "AMD Radeon RX 7300"));
  CHECK(same(product_name(0x1114, 0xC2), "AMD Radeon 860M Graphics") && same(product_name(0x7481, 0xC7), "AMD Steam Machine"));
  CHECK(product_name(0x7480, 0xC4) == nullptr && product_name(0x1902, 0x00) == nullptr && product_name(0xFFFF, 0xFF) == nullptr);
}

void test_matches() {
  hardware::PciDeviceInfo info{};
  info.vendor_id = 0x1002, info.device_id = 0x747E, info.class_code = 0x03, info.subclass = 0x00;
  uint32_t hits = 0;
  for (const auto& m : pci::kMatches) hits += m.matches(info);
  CHECK(hits == 1);
  info.subclass = 0x80;
  hits = 0;
  for (const auto& m : pci::kMatches) hits += m.matches(info);
  CHECK(hits == 1);
  info.class_code = 0x04;   // the HDMI audio function's class
  hits = 0;
  for (const auto& m : pci::kMatches) hits += m.matches(info);
  CHECK(hits == 0);
  for (size_t i = 0; i < sizeof(pci::kDevices) / sizeof(pci::kDevices[0]); ++i) CHECK(pci::kMatches[i].device == pci::kDevices[i].device);
}

void test_identify() {
  PciIdentification id;
  CHECK(identify_pci(PciIdentity{0x1002, 0x744C, 0xC8, 0x03, 0x00}, &id) && id.device && same(id.device->chip, "Navi 31") && same(id.product, "AMD Radeon RX 7900 XTX"));
  CHECK(identify_pci(PciIdentity{0x1002, 0x744C, 0xC0, 0x03, 0x00}, &id) && id.product == nullptr);   // no libdrm line for revision 0xC0
  CHECK(identify_pci(PciIdentity{0x1002, 0x747E, 0xC8, 0x03, 0x80}, &id) && same(id.product, "AMD Radeon RX 7800 XT") && id.core.accepted());
  CHECK(!identify_pci(PciIdentity{0x1002, 0x747E, 0xC8, 0x12, 0x00}, &id));   // a processing accelerator is not this family's GPU function
  CHECK(!identify_pci(PciIdentity{0x1022, 0x747E, 0xC8, 0x03, 0x00}, &id));
  CHECK(!identify_pci(PciIdentity{0x1002, 0x73F0, 0xC0, 0x03, 0x00}, &id));
  CHECK(!identify_pci(PciIdentity{0x1002, 0x744C, 0xC8, 0x03, 0x02}, &id));   // a display subclass AmdgpuCore does not accept
}

}  // namespace

int main() {
  test_table();
  test_matches();
  test_identify();
  if (g_failed) {
    printf("AmdNavi3xPciTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("AmdNavi3xPciTest: all passed\n");
  return 0;
}
