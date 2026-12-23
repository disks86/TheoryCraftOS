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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWorkarounds.hpp"

namespace hardware::intel_display_skl {
namespace {

using P = Platform;

constexpr const char* kNames[uint32_t(Workaround::Count)] = {
    "#0390", "#0529", "#0531", "#0562", "#0731", "#1159", "#0828", "#0859", "#0868", "#0870", "#0883", "#0884", "#1105", "#1125",
    "#1135", "#1141", "#1142", "#1153", "#1175", "#1178", "#1179", "#1181", "#1183", "#1184", "Wa_1405510057", "Wa_1408961008",
    "Wa_1409054076", "Wa_1604331009", "Wa_1605353570", "Wa_1606054188", "Wa_2006604312", "Wa_14010480278", "Wa_14010547955",
    "Wa_14010594013", "Wa_14010685332", "Wa_14011050563", "Wa_14013723622", "Wa_14014971492", "Wa_14015401596", "Wa_14015648006",
    "Wa_16013835468", "Wa_14016740474", "Wa_14017248603", "Wa_14024400148", "Wa_15015413771", "Wa_16011181250", "Wa_16011303918",
    "Wa_16012360555", "Wa_16013190616", "Wa_16018781658", "Wa_16023981245", "Wa_16024710867", "Wa_18034343758", "Wa_18037818876",
    "Wa_22010492432", "Wa_22010751166", "Wa_22011091694", "Wa_22012279113", "Wa_22020299601", "Wa_22020432604", "Wa_22021048059",
    "Wa_22021451799", "Wa_14022081154", "Wa_14011294188", "Wa_14011508470", "Wa_14011503030", "Wa_15013987218",
};

constexpr bool one_of(P p, P a) { return p == a; }
template <class... Rest>
constexpr bool one_of(P p, P a, Rest... rest) { return p == a || one_of(p, rest...); }

// The display stepping lies in [from, until) (the "A0-B0" ranges of 16.2 end before their second stepping). An unknown stepping
// matches nothing.
bool stepping_in(const DisplayInfo& info, Stepping from, Stepping until) {
  if (!info.stepping.known()) return false;
  const uint32_t code = info.stepping.code();
  return code >= from.code() && code < until.code();
}

bool version_is(const DisplayInfo& info, uint8_t major, uint8_t minor) { return info.version == major && info.release == minor; }

struct DeviceEntry {
  uint16_t device, subsystem_vendor, subsystem_device;
  uint32_t quirks;
};
constexpr DeviceEntry kDeviceQuirks[] = {
    {0x191B, 0x1179, 0xF840, kQuirkPanelPowerCycle1300Ms},
    {0x3185, 0x8086, 0x2072, kQuirkHdmiDdiDisableDelay},
    {0x3184, 0x8086, 0x2072, kQuirkHdmiDdiDisableDelay},
    {0x3185, 0x1849, 0x2212, kQuirkHdmiDdiDisableDelay},
    {0x3184, 0x1849, 0x2212, kQuirkHdmiDdiDisableDelay},
    {0x3185, 0x1019, 0xA94D, kQuirkHdmiDdiDisableDelay},
    {0x3184, 0x1019, 0xA94D, kQuirkHdmiDdiDisableDelay},
    {0x0F31, 0x103C, 0x220F, kQuirkInvertBrightness},
    {0x8A52, 0x1028, 0x08B0, kQuirkEdpLimitHbr2},
    {0x7D55, 0x103C, 0x8C31, kQuirkEdpLimitHbr2},
    {0xB081, 0x1D72, 0x2424, kQuirkNoPsr2},
    {0xB080, 0x1D72, 0x2424, kQuirkNoPsr2},
    {0x7D67, 0x1043, 0x3B29, kQuirkAllowEdpJoiner},
};

constexpr uint16_t kAnyDevice = 0xFFFF;
struct SinkEntry {
  uint16_t device, subsystem_vendor, subsystem_device;
  uint8_t oui[3];
  uint32_t quirks;
};
constexpr SinkEntry kSinkQuirks[] = {
    {0x7D55, 0x1028, 0x0CC7, {0x38, 0xEC, 0x11}, kQuirkFastWakePrechargePlus2},
    {kAnyDevice, 0x1028, 0x0DB9, {0x00, 0x22, 0xB9}, kQuirkNoEdpPanelReplay},
    {kAnyDevice, 0x1028, 0x0DBA, {0x00, 0x22, 0xB9}, kQuirkNoEdpPanelReplay},
    {0x591B, 0x1558, 0x9501, {0x38, 0xEC, 0x11}, kQuirkDpcdBacklight},
    {0x3E9B, 0x1558, 0x8500, {0x38, 0xEC, 0x11}, kQuirkDpcdBacklight},
};

}  // namespace

const char* workaround_name(Workaround wa) { return uint32_t(wa) < uint32_t(Workaround::Count) ? kNames[uint32_t(wa)] : "?"; }

bool workaround_applies(const DisplayInfo& info, PchType pch, Workaround wa) {
  const P p = info.platform;
  const uint8_t v = info.version;
  const bool skl = is_skylake_class(p);
  switch (wa) {
    case Workaround::Wa0390: return skl;
    case Workaround::Wa0529: return one_of(p, P::Skylake, P::KabyLake, P::Broxton);
    case Workaround::Wa0531: return one_of(p, P::Skylake, P::KabyLake, P::Broxton, P::GeminiLake);
    case Workaround::Wa0562: return skl || p == P::Broxton;
    case Workaround::Wa0731: return p == P::Skylake;
    case Workaround::Wa1159: return p == P::GeminiLake;
    // 16.2 says "version 9"; 15.5, where the change is described, lists Skylake class, Broxton and Gemini Lake.
    case Workaround::Wa0828: return skl || one_of(p, P::Broxton, P::GeminiLake);
    case Workaround::Wa0859: return skl || one_of(p, P::Broxton, P::GeminiLake);
    case Workaround::Wa0868: return skl || one_of(p, P::Broxton, P::GeminiLake);
    case Workaround::Wa0870: return one_of(p, P::Skylake, P::Broxton);
    case Workaround::Wa0883: return one_of(p, P::Skylake, P::Broxton);
    case Workaround::Wa0884: return v >= 9 && v <= 13;
    case Workaround::Wa1105: return skl || one_of(p, P::Broxton, P::GeminiLake);
    case Workaround::Wa1125: return v == 9;
    case Workaround::Wa1135: return one_of(p, P::Broxton, P::GeminiLake);
    case Workaround::Wa1141: return one_of(p, P::KabyLake, P::CoffeeLake, P::CometLake);
    case Workaround::Wa1142: return one_of(p, P::KabyLake, P::CoffeeLake, P::CometLake);
    case Workaround::Wa1153: return v >= 11;
    case Workaround::Wa1175: return p == P::GeminiLake;
    case Workaround::Wa1178: return v == 11;
    case Workaround::Wa1179: return pch == PchType::Cnp;
    case Workaround::Wa1181: return pch == PchType::Cnp;
    case Workaround::Wa1183: return skl;
    case Workaround::Wa1184: return v >= 9 && v <= 11;
    case Workaround::Wa1405510057: return v == 11;
    case Workaround::Wa1408961008: return v == 11 || one_of(p, P::TigerLake, P::AlderLakeS, P::AlderLakeP);
    case Workaround::Wa1409054076: return one_of(p, P::IceLake, P::JasperLake, P::ElkhartLake);
    case Workaround::Wa1604331009: return v == 11;
    case Workaround::Wa1605353570: return v >= 11;
    case Workaround::Wa1606054188: return one_of(p, P::TigerLake, P::AlderLakeS);
    case Workaround::Wa2006604312: return v == 11;
    case Workaround::Wa14010480278: return v >= 10 && v <= 12;
    case Workaround::Wa14010547955: return p == P::Dg2;
    case Workaround::Wa14010594013: return v == 11;
    case Workaround::Wa14010685332: return pch_at_least(pch, PchType::Cnp) && !pch_at_least(pch, PchType::Adp);
    case Workaround::Wa14011050563: return v >= 11;
    case Workaround::Wa14013723622: return v == 12;
    case Workaround::Wa14014971492:
      return (version_is(info, 14, 0) && stepping_in(info, step('A', 0), step('B', 0))) || one_of(p, P::AlderLakeP, P::TigerLake);
    case Workaround::Wa14015401596: return v == 13 || v == 14;
    case Workaround::Wa14015648006: return v >= 11 && v <= 14;
    case Workaround::Wa16013835468: return v == 12;
    case Workaround::Wa14016740474: return version_is(info, 14, 0) && stepping_in(info, step('A', 0), step('C', 0));
    case Workaround::Wa14017248603: return p == P::AlderLakeP;
    case Workaround::Wa14024400148: return v == 20;
    case Workaround::Wa15015413771: return p == P::Battlemage;
    case Workaround::Wa16011181250: return one_of(p, P::RocketLake, P::AlderLakeS, P::Dg2);
    case Workaround::Wa16011303918: return p == P::AlderLakeP && stepping_in(info, step('A', 0), step('B', 0));
    case Workaround::Wa16012360555: return p == P::AlderLakeP;
    case Workaround::Wa16013190616: return p == P::AlderLakeP;
    case Workaround::Wa16018781658: return p == P::LunarLake && stepping_in(info, step('A', 0), step('B', 0));
    case Workaround::Wa16023981245: return version_is(info, 20, 0) || version_is(info, 30, 0) || version_is(info, 30, 2);
    case Workaround::Wa16024710867: return v > 30;
    case Workaround::Wa18034343758: return v == 20 || (version_is(info, 30, 0) && stepping_in(info, step('A', 0), step('B', 0)));
    case Workaround::Wa18037818876: return v == 20;
    case Workaround::Wa22010492432:
      return info.reference_khz == 38400 && ((p == P::ElkhartLake && info.stepping.known() && info.stepping.code() >= step('B', 0).code()) ||
                                             (v >= 12 && v <= 13));
    case Workaround::Wa22010751166: return v >= 9 && v <= 12;
    case Workaround::Wa22011091694: return p == P::AlderLakeP;
    case Workaround::Wa22012279113: return p == P::AlderLakeP;
    case Workaround::Wa22020299601: return v >= 20;
    case Workaround::Wa22020432604: return v >= 20 && v <= 30;
    case Workaround::Wa22021048059: return v >= 14 && v <= 35;
    case Workaround::Wa22021451799: return v == 35;
    case Workaround::Wa14022081154: return v == 30;
    case Workaround::Wa14011294188: return pch_at_least(pch, PchType::Tgp) && !pch_at_least(pch, PchType::Dg1);
    case Workaround::Wa14011508470: return v == 12 || v == 13;
    case Workaround::Wa14011503030: return v == 13;
    case Workaround::Wa15013987218: return v == 20;
    case Workaround::Count: break;
  }
  return false;
}

uint32_t device_quirks(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device) {
  uint32_t quirks = 0;
  for (const DeviceEntry& e : kDeviceQuirks) {
    const bool match = e.device == device && e.subsystem_vendor == subsystem_vendor && e.subsystem_device == subsystem_device;
    quirks |= match ? e.quirks : 0u;
  }
  return quirks;
}

uint32_t dmi_quirks(const DmiStrings& dmi) {
  uint32_t quirks = 0;
  // "NCR Corporation": the system vendor alone (the reference also matches an empty product-name substring, which matches anything).
  if (dmi.sys_vendor == StringView("NCR Corporation")) quirks |= kQuirkInvertBrightness;
  // Thundersoft TST178: its DMI strings are generic firmware defaults, so the BIOS date is part of the match.
  if (dmi.board_vendor == StringView("AMI Corporation") && dmi.board_name == StringView("Aptio CRB") &&
      dmi.product_name == StringView("To be filled by O.E.M.") && dmi.bios_date == StringView("04/15/2014")) {
    quirks |= kQuirkInvertBrightness;
  }
  if (dmi.board_vendor == StringView("Google") && dmi.board_name == StringView("Lindar") &&
      (dmi.product_sku == StringView("sku524294") || dmi.product_sku == StringView("sku524295"))) {
    quirks |= kQuirkNoPpsBacklightHook;
  }
  return quirks;
}

uint32_t sink_quirks(uint16_t device, uint16_t subsystem_vendor, uint16_t subsystem_device, const uint8_t (&oui)[3]) {
  uint32_t quirks = 0;
  for (const SinkEntry& e : kSinkQuirks) {
    const bool match = (e.device == kAnyDevice || e.device == device) & (e.subsystem_vendor == subsystem_vendor) &
                       (e.subsystem_device == subsystem_device) & (e.oui[0] == oui[0]) & (e.oui[1] == oui[1]) & (e.oui[2] == oui[2]);
    quirks |= match ? e.quirks : 0u;
  }
  return quirks;
}

}  // namespace hardware::intel_display_skl
