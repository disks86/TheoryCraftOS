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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"

namespace hardware::intel_display_skl {
namespace {

using P = Platform;
using S = Subplatform;

// One row of the 1.2 tables. Flags: ULT, ULX, no port F (Ice Lake).
enum : uint8_t { kUlt = 1, kUlx = 2, kNoPortF = 4 };
struct IdRow {
  uint16_t id;
  Platform platform;
  Subplatform subplatform;
  uint8_t flags;
};

// Section 1.2, in its order. An ID listed in a subset row carries that subset's flag here.
constexpr IdRow kIds[] = {
    // Skylake (ULT subset 0x1906, 0x1913, 0x1916, 0x1921, 0x1923, 0x1926, 0x1927; ULX 0x190E, 0x1915, 0x191E)
    {0x1906, P::Skylake, S::None, kUlt}, {0x1913, P::Skylake, S::None, kUlt}, {0x190E, P::Skylake, S::None, kUlx}, {0x1915, P::Skylake, S::None, kUlx},
    {0x1902, P::Skylake, S::None, 0}, {0x190A, P::Skylake, S::None, 0}, {0x190B, P::Skylake, S::None, 0}, {0x1917, P::Skylake, S::None, 0},
    {0x1916, P::Skylake, S::None, kUlt}, {0x1921, P::Skylake, S::None, kUlt}, {0x191E, P::Skylake, S::None, kUlx}, {0x1912, P::Skylake, S::None, 0},
    {0x191A, P::Skylake, S::None, 0}, {0x191B, P::Skylake, S::None, 0}, {0x191D, P::Skylake, S::None, 0}, {0x1923, P::Skylake, S::None, kUlt},
    {0x1926, P::Skylake, S::None, kUlt}, {0x1927, P::Skylake, S::None, kUlt}, {0x192A, P::Skylake, S::None, 0}, {0x192B, P::Skylake, S::None, 0},
    {0x192D, P::Skylake, S::None, 0}, {0x1932, P::Skylake, S::None, 0}, {0x193A, P::Skylake, S::None, 0}, {0x193B, P::Skylake, S::None, 0},
    {0x193D, P::Skylake, S::None, 0},
    // Kaby Lake (ULT 0x5906, 0x5913, 0x5916, 0x5921, 0x5926; ULX incl. Amber Lake 0x590E, 0x5915, 0x591E, 0x591C, 0x87C0)
    {0x5906, P::KabyLake, S::None, kUlt}, {0x5913, P::KabyLake, S::None, kUlt}, {0x590E, P::KabyLake, S::None, kUlx}, {0x5915, P::KabyLake, S::None, kUlx},
    {0x5902, P::KabyLake, S::None, 0}, {0x5908, P::KabyLake, S::None, 0}, {0x590A, P::KabyLake, S::None, 0}, {0x590B, P::KabyLake, S::None, 0},
    {0x5916, P::KabyLake, S::None, kUlt}, {0x5921, P::KabyLake, S::None, kUlt}, {0x591E, P::KabyLake, S::None, kUlx}, {0x5912, P::KabyLake, S::None, 0},
    {0x5917, P::KabyLake, S::None, 0}, {0x591A, P::KabyLake, S::None, 0}, {0x591B, P::KabyLake, S::None, 0}, {0x591D, P::KabyLake, S::None, 0},
    {0x5926, P::KabyLake, S::None, kUlt}, {0x5923, P::KabyLake, S::None, 0}, {0x5927, P::KabyLake, S::None, 0}, {0x593B, P::KabyLake, S::None, 0},
    {0x591C, P::KabyLake, S::None, kUlx}, {0x87C0, P::KabyLake, S::None, kUlx},
    // Coffee Lake (ULT 0x3EA9, 0x3EA5-0x3EA8 and the Whiskey Lake IDs; ULX 0x87CA)
    {0x3E90, P::CoffeeLake, S::None, 0}, {0x3E93, P::CoffeeLake, S::None, 0}, {0x3E99, P::CoffeeLake, S::None, 0}, {0x3E91, P::CoffeeLake, S::None, 0},
    {0x3E92, P::CoffeeLake, S::None, 0}, {0x3E96, P::CoffeeLake, S::None, 0}, {0x3E98, P::CoffeeLake, S::None, 0}, {0x3E9A, P::CoffeeLake, S::None, 0},
    {0x3E9C, P::CoffeeLake, S::None, 0}, {0x3E94, P::CoffeeLake, S::None, 0}, {0x3E9B, P::CoffeeLake, S::None, 0}, {0x3EA9, P::CoffeeLake, S::None, kUlt},
    {0x3EA5, P::CoffeeLake, S::None, kUlt}, {0x3EA6, P::CoffeeLake, S::None, kUlt}, {0x3EA7, P::CoffeeLake, S::None, kUlt}, {0x3EA8, P::CoffeeLake, S::None, kUlt},
    {0x87CA, P::CoffeeLake, S::None, kUlx},
    {0x3EA1, P::CoffeeLake, S::WhiskeyLake, kUlt}, {0x3EA4, P::CoffeeLake, S::WhiskeyLake, kUlt}, {0x3EA0, P::CoffeeLake, S::WhiskeyLake, kUlt},
    {0x3EA3, P::CoffeeLake, S::WhiskeyLake, kUlt}, {0x3EA2, P::CoffeeLake, S::WhiskeyLake, kUlt},
    // Comet Lake (ULT 0x9B21, 0x9BAA, 0x9BAC, 0x9B41, 0x9BCA, 0x9BCC)
    {0x9BA2, P::CometLake, S::None, 0}, {0x9BA4, P::CometLake, S::None, 0}, {0x9BA5, P::CometLake, S::None, 0}, {0x9BA8, P::CometLake, S::None, 0},
    {0x9BC2, P::CometLake, S::None, 0}, {0x9BC4, P::CometLake, S::None, 0}, {0x9BC5, P::CometLake, S::None, 0}, {0x9BC6, P::CometLake, S::None, 0},
    {0x9BC8, P::CometLake, S::None, 0}, {0x9BE6, P::CometLake, S::None, 0}, {0x9BF6, P::CometLake, S::None, 0}, {0x9B21, P::CometLake, S::None, kUlt},
    {0x9BAA, P::CometLake, S::None, kUlt}, {0x9BAC, P::CometLake, S::None, kUlt}, {0x9B41, P::CometLake, S::None, kUlt}, {0x9BCA, P::CometLake, S::None, kUlt},
    {0x9BCC, P::CometLake, S::None, kUlt},
    // Broxton, Gemini Lake
    {0x0A84, P::Broxton, S::None, 0}, {0x1A84, P::Broxton, S::None, 0}, {0x1A85, P::Broxton, S::None, 0}, {0x5A84, P::Broxton, S::None, 0},
    {0x5A85, P::Broxton, S::None, 0}, {0x3184, P::GeminiLake, S::None, 0}, {0x3185, P::GeminiLake, S::None, 0},
    // Ice Lake (port F on all but 0x8A51 and 0x8A5D)
    {0x8A50, P::IceLake, S::None, 0}, {0x8A52, P::IceLake, S::None, 0}, {0x8A53, P::IceLake, S::None, 0}, {0x8A54, P::IceLake, S::None, 0},
    {0x8A56, P::IceLake, S::None, 0}, {0x8A57, P::IceLake, S::None, 0}, {0x8A58, P::IceLake, S::None, 0}, {0x8A59, P::IceLake, S::None, 0},
    {0x8A5A, P::IceLake, S::None, 0}, {0x8A5B, P::IceLake, S::None, 0}, {0x8A5C, P::IceLake, S::None, 0}, {0x8A70, P::IceLake, S::None, 0},
    {0x8A71, P::IceLake, S::None, 0}, {0x8A51, P::IceLake, S::None, kNoPortF}, {0x8A5D, P::IceLake, S::None, kNoPortF},
    // Elkhart Lake, Jasper Lake
    {0x4541, P::ElkhartLake, S::None, 0}, {0x4551, P::ElkhartLake, S::None, 0}, {0x4555, P::ElkhartLake, S::None, 0}, {0x4557, P::ElkhartLake, S::None, 0},
    {0x4570, P::ElkhartLake, S::None, 0}, {0x4571, P::ElkhartLake, S::None, 0},
    {0x4E51, P::JasperLake, S::None, 0}, {0x4E55, P::JasperLake, S::None, 0}, {0x4E57, P::JasperLake, S::None, 0}, {0x4E61, P::JasperLake, S::None, 0},
    {0x4E71, P::JasperLake, S::None, 0},
    // Tiger Lake (UY subset 0x9A40, 0x9A49, 0x9A59, 0x9A78, 0x9AC0, 0x9AC9, 0x9AD9, 0x9AF8)
    {0x9A60, P::TigerLake, S::None, 0}, {0x9A68, P::TigerLake, S::None, 0}, {0x9A70, P::TigerLake, S::None, 0},
    {0x9A40, P::TigerLake, S::TigerLakeUy, 0}, {0x9A49, P::TigerLake, S::TigerLakeUy, 0}, {0x9A59, P::TigerLake, S::TigerLakeUy, 0},
    {0x9A78, P::TigerLake, S::TigerLakeUy, 0}, {0x9AC0, P::TigerLake, S::TigerLakeUy, 0}, {0x9AC9, P::TigerLake, S::TigerLakeUy, 0},
    {0x9AD9, P::TigerLake, S::TigerLakeUy, 0}, {0x9AF8, P::TigerLake, S::TigerLakeUy, 0},
    // Rocket Lake, DG1
    {0x4C80, P::RocketLake, S::None, 0}, {0x4C8A, P::RocketLake, S::None, 0}, {0x4C8B, P::RocketLake, S::None, 0}, {0x4C8C, P::RocketLake, S::None, 0},
    {0x4C90, P::RocketLake, S::None, 0}, {0x4C9A, P::RocketLake, S::None, 0},
    {0x4905, P::Dg1, S::None, 0}, {0x4906, P::Dg1, S::None, 0}, {0x4907, P::Dg1, S::None, 0}, {0x4908, P::Dg1, S::None, 0}, {0x4909, P::Dg1, S::None, 0},
    // Alder Lake-S, Raptor Lake-S
    {0x4680, P::AlderLakeS, S::None, 0}, {0x4682, P::AlderLakeS, S::None, 0}, {0x4688, P::AlderLakeS, S::None, 0}, {0x468A, P::AlderLakeS, S::None, 0},
    {0x468B, P::AlderLakeS, S::None, 0}, {0x4690, P::AlderLakeS, S::None, 0}, {0x4692, P::AlderLakeS, S::None, 0}, {0x4693, P::AlderLakeS, S::None, 0},
    {0xA780, P::AlderLakeS, S::RaptorLakeS, 0}, {0xA781, P::AlderLakeS, S::RaptorLakeS, 0}, {0xA782, P::AlderLakeS, S::RaptorLakeS, 0},
    {0xA783, P::AlderLakeS, S::RaptorLakeS, 0}, {0xA788, P::AlderLakeS, S::RaptorLakeS, 0}, {0xA789, P::AlderLakeS, S::RaptorLakeS, 0},
    {0xA78A, P::AlderLakeS, S::RaptorLakeS, 0}, {0xA78B, P::AlderLakeS, S::RaptorLakeS, 0},
    // Alder Lake-P and its subplatforms
    {0x46A0, P::AlderLakeP, S::None, 0}, {0x46A1, P::AlderLakeP, S::None, 0}, {0x46A2, P::AlderLakeP, S::None, 0}, {0x46A3, P::AlderLakeP, S::None, 0},
    {0x46A6, P::AlderLakeP, S::None, 0}, {0x46A8, P::AlderLakeP, S::None, 0}, {0x46AA, P::AlderLakeP, S::None, 0}, {0x462A, P::AlderLakeP, S::None, 0},
    {0x4626, P::AlderLakeP, S::None, 0}, {0x4628, P::AlderLakeP, S::None, 0}, {0x46B0, P::AlderLakeP, S::None, 0}, {0x46B1, P::AlderLakeP, S::None, 0},
    {0x46B2, P::AlderLakeP, S::None, 0}, {0x46B3, P::AlderLakeP, S::None, 0}, {0x46C0, P::AlderLakeP, S::None, 0}, {0x46C1, P::AlderLakeP, S::None, 0},
    {0x46C2, P::AlderLakeP, S::None, 0}, {0x46C3, P::AlderLakeP, S::None, 0},
    {0x46D0, P::AlderLakeP, S::AlderLakeN, 0}, {0x46D1, P::AlderLakeP, S::AlderLakeN, 0}, {0x46D2, P::AlderLakeP, S::AlderLakeN, 0},
    {0x46D3, P::AlderLakeP, S::AlderLakeN, 0}, {0x46D4, P::AlderLakeP, S::AlderLakeN, 0},
    {0xA721, P::AlderLakeP, S::RaptorLakeU, 0}, {0xA7A1, P::AlderLakeP, S::RaptorLakeU, 0}, {0xA7A9, P::AlderLakeP, S::RaptorLakeU, 0},
    {0xA7AC, P::AlderLakeP, S::RaptorLakeU, 0}, {0xA7AD, P::AlderLakeP, S::RaptorLakeU, 0},
    {0xA720, P::AlderLakeP, S::RaptorLakeP, 0}, {0xA7A0, P::AlderLakeP, S::RaptorLakeP, 0}, {0xA7A8, P::AlderLakeP, S::RaptorLakeP, 0},
    {0xA7AA, P::AlderLakeP, S::RaptorLakeP, 0}, {0xA7AB, P::AlderLakeP, S::RaptorLakeP, 0},
    // DG2
    {0x56A0, P::Dg2, S::Dg2G10, 0}, {0x56A1, P::Dg2, S::Dg2G10, 0}, {0x56A2, P::Dg2, S::Dg2G10, 0}, {0x56BE, P::Dg2, S::Dg2G10, 0},
    {0x56BF, P::Dg2, S::Dg2G10, 0}, {0x5690, P::Dg2, S::Dg2G10, 0}, {0x5691, P::Dg2, S::Dg2G10, 0}, {0x5692, P::Dg2, S::Dg2G10, 0},
    {0x56A5, P::Dg2, S::Dg2G11, 0}, {0x56A6, P::Dg2, S::Dg2G11, 0}, {0x56B0, P::Dg2, S::Dg2G11, 0}, {0x56B1, P::Dg2, S::Dg2G11, 0},
    {0x56BA, P::Dg2, S::Dg2G11, 0}, {0x56BB, P::Dg2, S::Dg2G11, 0}, {0x56BC, P::Dg2, S::Dg2G11, 0}, {0x56BD, P::Dg2, S::Dg2G11, 0},
    {0x5693, P::Dg2, S::Dg2G11, 0}, {0x5694, P::Dg2, S::Dg2G11, 0}, {0x5695, P::Dg2, S::Dg2G11, 0},
    {0x56A3, P::Dg2, S::Dg2G12, 0}, {0x56A4, P::Dg2, S::Dg2G12, 0}, {0x56B2, P::Dg2, S::Dg2G12, 0}, {0x56B3, P::Dg2, S::Dg2G12, 0},
    {0x5696, P::Dg2, S::Dg2G12, 0}, {0x5697, P::Dg2, S::Dg2G12, 0},
    // Meteor Lake (U subset 0x7D40, 0x7D45), Arrow Lake (U 0x7D41)
    {0x7D40, P::MeteorLake, S::None, kUlt}, {0x7D45, P::MeteorLake, S::None, kUlt}, {0x7D55, P::MeteorLake, S::None, 0}, {0x7D60, P::MeteorLake, S::None, 0},
    {0x7DD5, P::MeteorLake, S::None, 0},
    {0x7D51, P::MeteorLake, S::ArrowLake, 0}, {0x7DD1, P::MeteorLake, S::ArrowLake, 0}, {0x7D41, P::MeteorLake, S::ArrowLake, kUlt},
    {0x7D67, P::MeteorLake, S::ArrowLake, 0}, {0xB640, P::MeteorLake, S::ArrowLake, 0},
    // Lunar Lake, Battlemage
    {0x6420, P::LunarLake, S::None, 0}, {0x64A0, P::LunarLake, S::None, 0}, {0x64B0, P::LunarLake, S::None, 0},
    {0xE202, P::Battlemage, S::None, 0}, {0xE209, P::Battlemage, S::None, 0}, {0xE20B, P::Battlemage, S::None, 0}, {0xE20C, P::Battlemage, S::None, 0},
    {0xE20D, P::Battlemage, S::None, 0}, {0xE210, P::Battlemage, S::None, 0}, {0xE211, P::Battlemage, S::None, 0}, {0xE212, P::Battlemage, S::None, 0},
    {0xE216, P::Battlemage, S::None, 0}, {0xE220, P::Battlemage, S::None, 0}, {0xE221, P::Battlemage, S::None, 0}, {0xE222, P::Battlemage, S::None, 0},
    {0xE223, P::Battlemage, S::None, 0},
    // Panther Lake, Wildcat Lake
    {0xB080, P::PantherLake, S::None, 0}, {0xB081, P::PantherLake, S::None, 0}, {0xB082, P::PantherLake, S::None, 0}, {0xB083, P::PantherLake, S::None, 0},
    {0xB084, P::PantherLake, S::None, 0}, {0xB085, P::PantherLake, S::None, 0}, {0xB086, P::PantherLake, S::None, 0}, {0xB087, P::PantherLake, S::None, 0},
    {0xB08F, P::PantherLake, S::None, 0}, {0xB090, P::PantherLake, S::None, 0}, {0xB0A0, P::PantherLake, S::None, 0}, {0xB0A1, P::PantherLake, S::None, 0},
    {0xB0B0, P::PantherLake, S::None, 0}, {0xFD80, P::PantherLake, S::WildcatLake, 0}, {0xFD81, P::PantherLake, S::WildcatLake, 0},
    // Nova Lake-S, Nova Lake-P
    {0xD740, P::NovaLake, S::NovaLakeS, 0}, {0xD741, P::NovaLake, S::NovaLakeS, 0}, {0xD742, P::NovaLake, S::NovaLakeS, 0}, {0xD743, P::NovaLake, S::NovaLakeS, 0},
    {0xD745, P::NovaLake, S::NovaLakeS, 0}, {0xD74A, P::NovaLake, S::NovaLakeS, 0}, {0xD74B, P::NovaLake, S::NovaLakeS, 0},
    {0xD750, P::NovaLake, S::NovaLakeP, 0}, {0xD751, P::NovaLake, S::NovaLakeP, 0}, {0xD752, P::NovaLake, S::NovaLakeP, 0}, {0xD753, P::NovaLake, S::NovaLakeP, 0},
    {0xD75F, P::NovaLake, S::NovaLakeP, 0},
};

constexpr bool is_discrete(Platform platform) { return platform == P::Dg1 || platform == P::Dg2 || platform == P::Battlemage; }
constexpr bool uses_gmd_id(Platform platform) {
  return platform == P::MeteorLake || platform == P::Battlemage || platform == P::LunarLake || platform == P::PantherLake || platform == P::NovaLake;
}

// The display version of a platform before GMD_ID (1.1).
constexpr uint8_t version_of(Platform platform) {
  switch (platform) {
    case P::Skylake: case P::KabyLake: case P::CoffeeLake: case P::CometLake: case P::Broxton: return 9;
    case P::GeminiLake: return 10;
    case P::IceLake: case P::JasperLake: case P::ElkhartLake: return 11;
    case P::TigerLake: case P::RocketLake: case P::Dg1: case P::AlderLakeS: return 12;
    case P::AlderLakeP: case P::Dg2: return 13;
    default: return 0;
  }
}

// One revision -> stepping entry of 1.3.
struct RevisionStep {
  uint8_t revision;
  Stepping stepping;
};
constexpr RevisionStep kSkylakeSteps[] = {{6, step('G', 0)}, {7, step('H', 0)}, {9, step('J', 0)}, {0xA, step('I', 1)}};
constexpr RevisionStep kKabyLakeSteps[] = {{1, step('B', 0)}, {2, step('B', 0)}, {3, step('B', 0)}, {4, step('C', 0)},
                                           {5, step('B', 1)}, {6, step('B', 1)}, {7, step('C', 0)}};
constexpr RevisionStep kBroxtonSteps[] = {{0xA, step('C', 0)}, {0xB, step('C', 0)}, {0xC, step('D', 0)}, {0xD, step('E', 0)}};
constexpr RevisionStep kGeminiLakeSteps[] = {{3, step('B', 0)}};
constexpr RevisionStep kIceLakeSteps[] = {{7, step('D', 0)}};
constexpr RevisionStep kJasperLakeSteps[] = {{0, step('A', 0)}, {1, step('B', 0)}};
constexpr RevisionStep kTigerLakeSteps[] = {{0, step('B', 0)}, {1, step('D', 0)}};
constexpr RevisionStep kTigerLakeUySteps[] = {{0, step('A', 0)}, {1, step('C', 0)}, {2, step('C', 0)}, {3, step('D', 0)}};
constexpr RevisionStep kDg1Steps[] = {{0, step('A', 0)}, {1, step('B', 0)}};
constexpr RevisionStep kRocketLakeSteps[] = {{0, step('A', 0)}, {1, step('B', 0)}, {4, step('C', 0)}};
constexpr RevisionStep kAlderLakeSSteps[] = {{0, step('A', 0)}, {1, step('A', 2)}, {4, step('B', 0)}, {8, step('B', 0)}, {0xC, step('C', 0)}};
constexpr RevisionStep kRaptorLakeSSteps[] = {{4, step('D', 0)}, {0xC, step('C', 0)}};
constexpr RevisionStep kAlderLakePSteps[] = {{0, step('A', 0)}, {4, step('B', 0)}, {8, step('C', 0)}, {0xC, step('D', 0)}};
constexpr RevisionStep kAlderLakeNSteps[] = {{0, step('D', 0)}};
constexpr RevisionStep kRaptorLakePSteps[] = {{4, step('E', 0)}};
constexpr RevisionStep kDg2G10Steps[] = {{0, step('A', 0)}, {1, step('A', 0)}, {4, step('B', 0)}, {8, step('C', 0)}};
constexpr RevisionStep kDg2G11Steps[] = {{0, step('B', 0)}, {4, step('C', 0)}, {5, step('C', 0)}};
constexpr RevisionStep kDg2G12Steps[] = {{0, step('C', 0)}, {1, step('C', 0)}};

template <uint32_t N>
Stepping look_up(const RevisionStep (&table)[N], uint8_t revision) {
  for (const RevisionStep& entry : table) {
    if (entry.revision >= revision) return entry.stepping;   // exact, or the next known entry
  }
  return Stepping{0, 0, true};
}

constexpr uint8_t bits(uint32_t first, uint32_t count) { return uint8_t(((1u << count) - 1u) << first); }
template <class... Ports>
constexpr uint16_t port_bits(Ports... ports) {
  return uint16_t(((1u << uint32_t(ports)) | ... | 0u));
}

bool dead(uint32_t value) { return value == 0xFFFFFFFFu; }

}  // namespace

const char* platform_name(Platform platform) {
  switch (platform) {
    case P::Skylake: return "Skylake";
    case P::KabyLake: return "Kaby Lake";
    case P::CoffeeLake: return "Coffee Lake";
    case P::CometLake: return "Comet Lake";
    case P::Broxton: return "Broxton";
    case P::GeminiLake: return "Gemini Lake";
    case P::IceLake: return "Ice Lake";
    case P::JasperLake: return "Jasper Lake";
    case P::ElkhartLake: return "Elkhart Lake";
    case P::TigerLake: return "Tiger Lake";
    case P::RocketLake: return "Rocket Lake";
    case P::Dg1: return "DG1";
    case P::AlderLakeS: return "Alder Lake-S";
    case P::AlderLakeP: return "Alder Lake-P";
    case P::Dg2: return "DG2";
    case P::MeteorLake: return "Meteor Lake";
    case P::Battlemage: return "Battlemage";
    case P::LunarLake: return "Lunar Lake";
    case P::PantherLake: return "Panther Lake";
    case P::NovaLake: return "Nova Lake";
    case P::Unknown: break;
  }
  return "unknown";
}

const char* identify_status_name(IdentifyStatus status) {
  switch (status) {
    case IdentifyStatus::Ok: return "ok";
    case IdentifyStatus::UnknownDevice: return "unknown device";
    case IdentifyStatus::UnknownDisplayVersion: return "unknown display version";
    case IdentifyStatus::NoDisplay: return "no display";
    case IdentifyStatus::DeviceNotAnswering: return "device not answering";
  }
  return "?";
}

PciIdentity identify_pci(uint16_t device_id) {
  PciIdentity out;
  for (const IdRow& row : kIds) {
    if (row.id != device_id) continue;
    out.platform = row.platform;
    out.subplatform = row.subplatform;
    out.ult = (row.flags & kUlt) != 0;
    out.ulx = (row.flags & kUlx) != 0;
    out.has_port_f = row.platform == P::IceLake && (row.flags & kNoPortF) == 0;
    out.discrete = is_discrete(row.platform);
    out.gmd_id = uses_gmd_id(row.platform);
    return out;
  }
  return out;
}

Stepping stepping_from_revision(Platform platform, Subplatform subplatform, uint8_t revision) {
  switch (platform) {
    case P::Skylake: return look_up(kSkylakeSteps, revision);
    case P::KabyLake: return look_up(kKabyLakeSteps, revision);
    case P::Broxton: return look_up(kBroxtonSteps, revision);
    case P::GeminiLake: return look_up(kGeminiLakeSteps, revision);
    case P::IceLake: return look_up(kIceLakeSteps, revision);
    case P::JasperLake: case P::ElkhartLake: return look_up(kJasperLakeSteps, revision);
    case P::TigerLake: return subplatform == S::TigerLakeUy ? look_up(kTigerLakeUySteps, revision) : look_up(kTigerLakeSteps, revision);
    case P::Dg1: return look_up(kDg1Steps, revision);
    case P::RocketLake: return look_up(kRocketLakeSteps, revision);
    case P::AlderLakeS: return subplatform == S::RaptorLakeS ? look_up(kRaptorLakeSSteps, revision) : look_up(kAlderLakeSSteps, revision);
    case P::AlderLakeP:
      if (subplatform == S::AlderLakeN) return look_up(kAlderLakeNSteps, revision);
      if (subplatform == S::RaptorLakeP || subplatform == S::RaptorLakeU) return look_up(kRaptorLakePSteps, revision);
      return look_up(kAlderLakePSteps, revision);
    case P::Dg2:
      if (subplatform == S::Dg2G10) return look_up(kDg2G10Steps, revision);
      if (subplatform == S::Dg2G11) return look_up(kDg2G11Steps, revision);
      return look_up(kDg2G12Steps, revision);
    default: return Stepping{};   // Coffee Lake, Comet Lake: 1.3 gives no table
  }
}

bool base_capabilities(const PciIdentity& pci, uint8_t version, uint8_t release, Stepping stepping, DisplayInfo* out) {
  DisplayInfo info;
  info.platform = pci.platform;
  info.subplatform = pci.subplatform;
  info.version = version;
  info.release = release;
  info.stepping = stepping;
  info.ult = pci.ult;
  info.ulx = pci.ulx;
  info.discrete = pci.discrete;
  info.has_hdcp = true;
  info.has_dmc = true;
  info.has_dsc = version >= 11;
  const Platform p = pci.platform;
  // Pipes, transcoders, ports, DBUF (the table of 1.1).
  switch (version) {
    case 9:
      info.pipe_mask = bits(0, 3);
      if (p == P::Broxton) {
        info.transcoder_mask = uint8_t(bits(0, 3) | (1u << kTranscoderEdp) | (1u << kTranscoderDsi0) | (1u << kTranscoderDsi1));
        info.port_mask = port_bits(kPortA, kPortB, kPortC);
        info.dbuf_blocks = 508;
      } else {
        info.transcoder_mask = uint8_t(bits(0, 3) | (1u << kTranscoderEdp));
        info.port_mask = port_bits(kPortA, kPortB, kPortC, kPortD, kPortE);
        info.dbuf_blocks = 892;
      }
      info.dbuf_slices = 1;
      break;
    case 10:
      info.pipe_mask = bits(0, 3);
      info.transcoder_mask = uint8_t(bits(0, 3) | (1u << kTranscoderEdp) | (1u << kTranscoderDsi0) | (1u << kTranscoderDsi1));
      info.port_mask = port_bits(kPortA, kPortB, kPortC);
      info.dbuf_blocks = 1020;
      info.dbuf_slices = 1;
      break;
    case 11:
      info.pipe_mask = bits(0, 3);
      info.transcoder_mask = uint8_t(bits(0, 3) | (1u << kTranscoderEdp) | (1u << kTranscoderDsi0) | (1u << kTranscoderDsi1));
      if (p == P::IceLake) {
        info.port_mask = port_bits(kPortA, kPortB, kPortC, kPortD, kPortE);
        if (pci.has_port_f) info.port_mask = uint16_t(info.port_mask | (1u << kPortF));
      } else {
        info.port_mask = port_bits(kPortA, kPortB, kPortC, kPortD);
      }
      info.dbuf_blocks = 2048;
      info.dbuf_slices = 2;
      break;
    case 12:
      if (p == P::RocketLake) {
        info.pipe_mask = bits(0, 3);
        info.transcoder_mask = bits(0, 3);
      } else {
        info.pipe_mask = bits(0, 4);
        info.transcoder_mask = uint8_t(bits(0, 4) | (1u << kTranscoderDsi0) | (1u << kTranscoderDsi1));
      }
      if (p == P::TigerLake) info.port_mask = port_bits(kPortA, kPortB, 3, 4, 5, 6, 7, 8);
      else if (p == P::AlderLakeS) info.port_mask = port_bits(kPortA, 3, 4, 5, 6);
      else info.port_mask = port_bits(kPortA, kPortB, 3, 4);   // Rocket Lake, DG1
      info.dbuf_blocks = 2048;
      info.dbuf_slices = 2;
      break;
    case 13:
      info.pipe_mask = bits(0, 4);
      if (p == P::Dg2) {
        info.transcoder_mask = bits(0, 4);
        info.port_mask = port_bits(kPortA, kPortB, kPortC, kPortDXelpd, kPortTc1);
      } else {
        info.transcoder_mask = uint8_t(bits(0, 4) | (1u << kTranscoderDsi0) | (1u << kTranscoderDsi1));
        info.port_mask = port_bits(kPortA, kPortB, 3, 4, 5, 6);
      }
      info.dbuf_blocks = 4096;
      info.dbuf_slices = 4;
      break;
    case 14: case 20: case 30: case 35: {
      const bool wildcat = version == 30 && release == 2;
      info.pipe_mask = wildcat ? bits(0, 3) : bits(0, 4);
      info.transcoder_mask = wildcat ? bits(0, 3) : bits(0, 4);
      if (version == 14 && release == 1) info.port_mask = port_bits(kPortA, 3, 4, 5, 6);   // Battlemage
      else if (wildcat) info.port_mask = port_bits(kPortA, kPortB, 3, 4);
      else info.port_mask = port_bits(kPortA, kPortB, 3, 4, 5, 6);
      info.has_cmtg = version >= 20 && !wildcat;
      info.dbuf_blocks = 4096;
      info.dbuf_slices = 4;
      break;
    }
    default:
      return false;
  }
  // Universal planes per pipe (cursor excluded).
  for (uint32_t pipe = 0; pipe < 4; ++pipe) {
    uint8_t planes = 0;
    if (version == 9) planes = pipe == kPipeC ? 2 : 3;
    else if (version == 10) planes = 4;
    else if ((version == 11 || version == 12) && p != P::RocketLake) planes = 7;
    else planes = 5;   // version 13+ and Rocket Lake (plane minimisation)
    info.planes_per_pipe[pipe] = info.has_pipe(pipe) ? planes : 0;
    uint8_t scalers = 0;
    if (version <= 10) scalers = pipe == kPipeC ? 1 : 2;
    else if (version == 30 && release == 2) scalers = 1;
    else scalers = 2;
    // Wa_14011765242: Alder Lake-S A0/A1 have no usable scalers.
    if (p == P::AlderLakeS && pci.subplatform != S::RaptorLakeS && stepping.letter == 'A' && stepping.digit <= 1 && !stepping.future) scalers = 0;
    info.scalers_per_pipe[pipe] = info.has_pipe(pipe) ? scalers : 0;
  }
  // Colour LUT sizes.
  if (version == 9) info.degamma_lut_size = 1024, info.gamma_lut_size = 1024;
  else if (version == 10) info.degamma_lut_size = 33, info.gamma_lut_size = 1024;
  else if (version <= 12) info.degamma_lut_size = 33, info.gamma_lut_size = 262145;
  else info.degamma_lut_size = 129, info.gamma_lut_size = 1024;
  // FBC instances.
  if (version <= 13) info.fbc_mask = 1u << kPipeA;
  else if (version == 14) info.fbc_mask = bits(0, 2);
  else if (version == 30 && release == 2) info.fbc_mask = bits(0, 3);
  else info.fbc_mask = bits(0, 4);
  // Reference clock (sections 3.1 and 4): fixed parts; the strap of 11-13 is read in identify().
  if (version == 9 && p != P::Broxton) info.reference_khz = 24000;
  else if (p == P::Broxton || p == P::GeminiLake) info.reference_khz = 19200;
  else if (p == P::Dg2 || version >= 14) info.reference_khz = 38400;
  *out = info;
  return true;
}

IdentifyStatus identify(driver::IRegisterSpace& registers, uint16_t device_id, uint8_t revision, DisplayInfo* out) {
  const PciIdentity pci = identify_pci(device_id);
  if (pci.platform == P::Unknown) [[unlikely]] return IdentifyStatus::UnknownDevice;
  uint8_t version = version_of(pci.platform), release = 0;
  Stepping stepping;
  if (pci.gmd_id) {
    // 1.3: read before anything else is set up. 0: no display; only the known (version, release) pairs are driven.
    const uint32_t gmd = registers.read32(reg::kGmdIdDisplay);
    if (dead(gmd)) [[unlikely]] return IdentifyStatus::DeviceNotAnswering;
    if (gmd == 0) return IdentifyStatus::NoDisplay;
    const uint32_t architecture = reg::kGmdIdDisplayArchMask.take(gmd), rel = reg::kGmdIdDisplayReleaseMask.take(gmd);
    const bool known = (architecture == 14 && rel <= 1) || (architecture == 20 && rel == 0) || (architecture == 30 && (rel == 0 || rel == 2)) ||
                       (architecture == 35 && rel == 0);
    if (!known) [[unlikely]] return IdentifyStatus::UnknownDisplayVersion;
    // The PCI ID names the platform; GMD_ID must agree with it (a mismatch is a part this table does not know).
    const bool agrees = (pci.platform == P::MeteorLake && architecture == 14 && rel == 0) || (pci.platform == P::Battlemage && architecture == 14 && rel == 1) ||
                        (pci.platform == P::LunarLake && architecture == 20) ||
                        (pci.platform == P::PantherLake && architecture == 30 && (rel == 2) == (pci.subplatform == S::WildcatLake)) ||
                        (pci.platform == P::NovaLake && architecture == 35);
    if (!agrees) [[unlikely]] return IdentifyStatus::UnknownDisplayVersion;
    version = uint8_t(architecture);
    release = uint8_t(rel);
    stepping = stepping_from_gmd(reg::kGmdIdDisplayStep.take(gmd));
  } else {
    stepping = stepping_from_revision(pci.platform, pci.subplatform, revision);
  }
  DisplayInfo info;
  if (!base_capabilities(pci, version, release, stepping, &info)) [[unlikely]] return IdentifyStatus::UnknownDisplayVersion;

  // 1.4 step 1: discrete parts and every version 14+ part.
  if (pci.discrete || version >= 14) {
    const uint32_t gu = registers.read32(reg::kGuCntlProtected);
    if (dead(gu)) [[unlikely]] return IdentifyStatus::DeviceNotAnswering;
    if (reg::kDepresent.take(gu) == 0) return IdentifyStatus::NoDisplay;
  }
  // 1.4 step 2: SKL_DFSM.
  const uint32_t dfsm = registers.read32(reg::kSklDfsm);
  if (dead(dfsm)) [[unlikely]] return IdentifyStatus::DeviceNotAnswering;
  if (reg::kSklDfsmPipeADisable.take(dfsm)) info.pipe_mask = uint8_t(info.pipe_mask & ~(1u << kPipeA));
  if (reg::kSklDfsmPipeBDisable.take(dfsm)) info.pipe_mask = uint8_t(info.pipe_mask & ~(1u << kPipeB));
  if (reg::kSklDfsmPipeCDisable.take(dfsm)) info.pipe_mask = uint8_t(info.pipe_mask & ~(1u << kPipeC));
  if (version >= 12 && reg::kTglDfsmPipeDDisable.take(dfsm)) info.pipe_mask = uint8_t(info.pipe_mask & ~(1u << kPipeD));
  // A fused pipe takes its transcoder and its FBC with it.
  for (uint32_t pipe = 0; pipe < 4; ++pipe) {
    if (info.has_pipe(pipe)) continue;
    info.transcoder_mask = uint8_t(info.transcoder_mask & ~(1u << pipe));
    info.fbc_mask = uint8_t(info.fbc_mask & ~(1u << pipe));
    info.planes_per_pipe[pipe] = 0;
    info.scalers_per_pipe[pipe] = 0;
  }
  if (info.pipe_mask == 0) return IdentifyStatus::NoDisplay;
  if (reg::kSklDfsmDisplayHdcpDisable.take(dfsm)) info.has_hdcp = false;
  if ((pci.platform == P::Dg2 || version < 13) && reg::kSklDfsmDisplayPmDisable.take(dfsm)) info.fbc_mask = 0;
  if (version >= 11 && reg::kIclDfsmDmcDisable.take(dfsm)) info.has_dmc = false;
  if (version >= 10 && version <= 12 && reg::kGlkDfsmDisplayDscDisable.take(dfsm)) info.has_dsc = false;
  if (version >= 20) info.dbuf_overlap_detection = reg::kXe2lpdDfsmDbufOverlapDisable.take(dfsm) == 0;
  if (version == 9) info.cdclk_limit_code = uint8_t(reg::kSklDfsmCdclkLimitMask.take(dfsm));
  // 1.4 step 3: XE2LPD_DE_CAP.
  if (version >= 20) {
    const uint32_t cap = registers.read32(reg::kXe2lpdDeCap);
    if (dead(cap)) [[unlikely]] return IdentifyStatus::DeviceNotAnswering;
    if (reg::kXe2lpdDeCapDscMask.take(cap) == reg::kXe2lpdDeCapDscRemoved) info.has_dsc = false;
    if (reg::kXe2lpdDeCapScalerMask.take(cap) == reg::kXe2lpdDeCapScalerSingle) {
      for (uint8_t& scalers : info.scalers_per_pipe) scalers = scalers ? 1 : 0;
    }
    info.lut_3d_capability = uint8_t(reg::kXe2lpdDeCap3dlutMask.take(cap));
  }
  // 1.4 step 4: eDP on the Type-C PHY of port B.
  if (version >= 30) {
    const uint32_t pica = registers.read32(phy::kPicaPhyConfigControl);
    if (dead(pica)) [[unlikely]] return IdentifyStatus::DeviceNotAnswering;
    info.edp_on_type_c = phy::kEdpOnTypec.take(pica) != 0;
  }
  // The reference clock strap (version 11-13 except DG2): SKL_DSSM [31:29]: 0 = 24 MHz, 1 = 19.2 MHz, 2 = 38.4 MHz.
  if (version >= 11 && version <= 13 && pci.platform != P::Dg2) {
    const uint32_t dssm = registers.read32(reg::kSklDssm);
    if (dead(dssm)) [[unlikely]] return IdentifyStatus::DeviceNotAnswering;
    static constexpr uint32_t kStrap[8] = {24000, 19200, 38400, 0, 0, 0, 0, 0};
    info.reference_khz = kStrap[reg::kIclDssmCdclkPllRefclkMask.take(dssm)];
    if (info.reference_khz == 0) [[unlikely]] return IdentifyStatus::UnknownDisplayVersion;   // a strap 12.8.4 does not define
  }
  *out = info;
  return IdentifyStatus::Ok;
}

// ------------------------------------------------------------------ ports and PHYs (3.2)
uint8_t port_to_phy(const DisplayInfo& info, uint8_t port) {
  if (port >= kPortCount) [[unlikely]] return kPhyNone;
  if (info.version >= 13 && port >= kPortDXelpd) return uint8_t(kPhyD + (port - kPortDXelpd));
  if (info.version >= 13 && port >= kPortTc1) return uint8_t(kPhyF + (port - kPortTc1));
  if (info.platform == P::AlderLakeS && port >= kPortTc1) return uint8_t(kPhyB + (port - kPortTc1));
  if ((info.platform == P::Dg1 || info.platform == P::RocketLake) && port >= kPortTc1) return uint8_t(kPhyC + (port - kPortTc1));
  if ((info.platform == P::JasperLake || info.platform == P::ElkhartLake) && port == kPortD) return kPhyA;
  return port;
}

bool phy_is_combo(const DisplayInfo& info, uint8_t phy) {
  if (phy == kPhyNone) return false;
  if (info.platform == P::AlderLakeS) return phy <= kPhyE;
  if (info.platform == P::Dg1 || info.platform == P::RocketLake) return phy <= kPhyD;
  if (info.platform == P::JasperLake || info.platform == P::ElkhartLake) return phy <= kPhyC;
  if (info.platform == P::Dg2 || info.version >= 14) return false;
  if (info.version >= 11) return phy <= kPhyB;   // Ice Lake, Tiger Lake, Alder Lake-P
  return false;
}

bool phy_is_type_c(const DisplayInfo& info, uint8_t phy) {
  if (phy == kPhyNone || info.discrete) return false;
  if (info.version >= 30 && phy == kPhyB && info.edp_on_type_c) return true;
  if (info.version >= 13) return phy >= kPhyF && phy <= kPhyI;
  if (info.platform == P::TigerLake) return phy >= kPhyD && phy <= kPhyI;
  if (info.platform == P::IceLake) return phy >= kPhyC && phy <= kPhyF;
  return false;
}

bool phy_is_synopsys(const DisplayInfo& info, uint8_t phy) {
  // 3.2: DG2 treats every PHY up to E as Synopsys (its TC1 port maps to PHY F by the rule; see the status file's open gaps).
  return info.platform == P::Dg2 && phy <= kPhyE;
}

uint8_t port_to_tc(const DisplayInfo& info, uint8_t port) {
  const uint8_t phy = port_to_phy(info, port);
  if (!phy_is_type_c(info, phy)) return 0xFF;
  if (info.version >= 30 && phy == kPhyB && info.edp_on_type_c) return 0xFF;   // eDP on a Type-C PHY: not a Type-C port
  // TC1 is the first Type-C PHY: C on Ice Lake, D on Tiger Lake, F on version 13+.
  const uint8_t first = info.version >= 13 ? kPhyF : info.platform == P::TigerLake ? kPhyD : kPhyC;
  return uint8_t(phy - first);
}

PhyKind port_phy_kind(const DisplayInfo& info, uint8_t port) {
  if (!info.has_port(port)) return PhyKind::None;
  const uint8_t phy = port_to_phy(info, port);
  if (info.platform == P::Broxton || info.platform == P::GeminiLake) return PhyKind::BroxtonDpio;
  if (info.version == 9) return PhyKind::SkylakeDdi;
  if (info.platform == P::Dg2) return PhyKind::Synopsys;
  if (info.version >= 35) return PhyKind::Lt;   // 12.6.6: the LT PHY on all DDI ports
  // 12.6.5: Battlemage has C20 PHYs on every port, port A included.
  if (info.version >= 14) return port >= kPortTc1 || phy_is_type_c(info, phy) || info.platform == P::Battlemage ? PhyKind::C20 : PhyKind::C10;
  if (phy_is_combo(info, phy)) return PhyKind::Combo;
  if (phy_is_type_c(info, phy)) return info.version == 11 ? PhyKind::Mg : PhyKind::Dekel;
  return PhyKind::None;
}

// ------------------------------------------------------------------ the PCH (1.5)
const char* pch_name(PchType type) {
  switch (type) {
    case PchType::None: return "none";
    case PchType::Spt: return "Sunrise Point";
    case PchType::Cnp: return "Cannon Point";
    case PchType::Icp: return "Ice Point";
    case PchType::Mcc: return "Mule Creek Canyon";
    case PchType::Tgp: return "Tiger Point";
    case PchType::Adp: return "Alder Point";
    case PchType::Dg1: return "DG1";
    case PchType::Dg2: return "DG2";
    case PchType::Mtl: return "MTL";
    case PchType::Lnl: return "LNL";
  }
  return "?";
}

PchType platform_pch(const DisplayInfo& info) {
  switch (info.platform) {
    case P::Broxton: case P::GeminiLake: return PchType::None;
    case P::Skylake: case P::KabyLake: return PchType::Spt;
    case P::CoffeeLake: case P::CometLake: return PchType::Cnp;
    case P::IceLake: return PchType::Icp;
    case P::JasperLake: case P::ElkhartLake: return PchType::Mcc;
    case P::TigerLake: case P::RocketLake: return PchType::Tgp;
    case P::AlderLakeS: case P::AlderLakeP: return PchType::Adp;
    case P::Dg1: return PchType::Dg1;
    case P::Dg2: return PchType::Dg2;
    case P::MeteorLake: case P::Battlemage: return PchType::Mtl;
    case P::LunarLake: case P::PantherLake: case P::NovaLake: return PchType::Lnl;
    case P::Unknown: break;
  }
  return PchType::None;
}

PchType detect_pch(const DisplayInfo& info, ArrayView<const IsaBridge> bridges, bool virtual_machine) {
  // No south display (Broxton, Gemini Lake), or the "south" functions on the GPU itself (DG1, DG2, Meteor Lake, Battlemage, 20+).
  if (info.platform == P::Broxton || info.platform == P::GeminiLake) return PchType::None;
  if (info.platform == P::Dg1 || info.platform == P::Dg2 || info.version >= 14) return platform_pch(info);
  for (const IsaBridge& bridge : bridges) {
    if (bridge.vendor != 0x8086) continue;
    const uint16_t id = uint16_t(bridge.device & 0xFF80);
    switch (id) {
      case 0xA100: case 0x9D00: case 0xA280: case 0xA380: return PchType::Spt;
      case 0xA300: case 0x9D80: case 0x0280: case 0x0680: return PchType::Cnp;
      case 0x3480: case 0x3880: case 0x4D80: return PchType::Icp;
      case 0x4B00: return PchType::Mcc;
      case 0xA080: case 0x4380: return PchType::Tgp;
      case 0x7A80: case 0x5180: case 0x7A00: case 0x5480: return PchType::Adp;
      default: break;
    }
    // Emulated bridges of virtual machines: PIIX/PIIX3, and QEMU's Q35 bridge with its subsystem IDs.
    const bool piix = id == 0x7100 || id == 0x7000;
    const bool q35 = id == 0x2900 && bridge.subsystem_vendor == 0x1AF4 && bridge.subsystem_device == 0x1100;
    if (piix || q35) return platform_pch(info);
    // An Intel ISA bridge with an unknown ID: skipped, the scan goes on.
  }
  return virtual_machine ? platform_pch(info) : PchType::None;
}

// ------------------------------------------------------------------ the DMC firmware file (8.2)
DmcFile dmc_file(const DisplayInfo& info) {
  switch (info.platform) {
    case P::NovaLake: return {"i915/xe3p_lpd_dmc.bin", {}, 0x8000};
    case P::PantherLake:
      return info.release == 2 ? DmcFile{"i915/xe3lpd_3002_dmc.bin", {}, 0x8000} : DmcFile{"i915/xe3lpd_dmc.bin", {}, 0x8000};
    case P::LunarLake: return {"i915/xe2lpd_dmc.bin", {}, 0x8000};
    case P::Battlemage: return {"i915/bmg_dmc.bin", {}, 0x7000};
    case P::MeteorLake: return {"i915/mtl_dmc.bin", {}, 0x7000};
    case P::Dg2: return {"i915/dg2_dmc_ver2_08.bin", {}, 0x20000};
    case P::AlderLakeP: return {"i915/adlp_dmc.bin", "i915/adlp_dmc_ver2_16.bin", 0x20000};
    case P::AlderLakeS: return {"i915/adls_dmc_ver2_01.bin", {}, 0x6000};
    case P::Dg1: return {"i915/dg1_dmc_ver2_02.bin", {}, 0x6000};
    case P::RocketLake: return {"i915/rkl_dmc_ver2_03.bin", {}, 0x6000};
    case P::TigerLake: return {"i915/tgl_dmc_ver2_12.bin", {}, 0x6000};
    case P::IceLake: case P::JasperLake: case P::ElkhartLake: return {"i915/icl_dmc_ver1_09.bin", {}, 0x6000};
    case P::GeminiLake: return {"i915/glk_dmc_ver1_04.bin", {}, 0x4000};
    case P::KabyLake: case P::CoffeeLake: case P::CometLake: return {"i915/kbl_dmc_ver1_04.bin", {}, 0x3000};
    case P::Skylake: return {"i915/skl_dmc_ver1_27.bin", {}, 0x3000};
    case P::Broxton: return {"i915/bxt_dmc_ver1_07.bin", {}, 0x3000};
    case P::Unknown: break;
  }
  return {};
}

}  // namespace hardware::intel_display_skl
