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

#include "Maps/MapStyle.hpp"

namespace maps {

namespace {

// In the order they are painted.
enum PassIndex : uint8_t {
  kEarth, kBarren, kGrassland, kScrub, kFarmland, kForestCover, kUrban, kGlacier,
  kResidential, kCommercial, kIndustrial, kSchool, kHospital, kMilitary, kAirport, kGrass, kPark, kForest, kPitch, kWetland, kSand, kPedestrian, kRunwayArea,
  kWater, kStream, kRiver, kPier,
  kBuildings,
  kRunway, kFerry,
  kTunnel, kServiceEdge, kMinorEdge, kMediumEdge, kMajorEdge, kHighwayLinkEdge, kHighwayEdge,
  kPath, kService, kMinor, kMedium, kMajor, kHighwayLink, kHighway,
  kRail,
  kRegionBorder, kCountryBorder,
  kPassCount
};

constexpr Pass area(uint32_t color, uint8_t from = 0) {
  Pass p;
  p.color = color, p.from_zoom = from;
  return p;
}
struct Stop {
  uint8_t zoom;
  float width;
};
constexpr Pass line(uint32_t color, uint8_t from, Stop a, Stop b, Stop c, Stop d, uint8_t dash = 0, uint8_t gap = 0) {
  Pass p;
  p.color = color, p.from_zoom = from, p.dash = dash, p.gap = gap;
  const Stop stops[] = {a, b, c, d};
  for (uint32_t i = 0; i < Pass::kStops; ++i) p.zooms[i] = stops[i].zoom, p.widths[i] = stops[i].width;
  return p;
}
// A road's edge: a unit and a half wider than its inside.
constexpr Pass edge_of(Pass inside, uint32_t color, uint8_t from) {
  inside.color = color, inside.from_zoom = from;
  for (float& w : inside.widths) w += 1.5f;
  return inside;
}

struct PassTable {
  Pass passes[kPassCount];
  constexpr PassTable() {
    passes[kEarth] = area(0xFFF3F0EA);
    passes[kBarren] = area(0xFFE9E3D8), passes[kGrassland] = area(0xFFE3EBD3), passes[kScrub] = area(0xFFDCE6CB), passes[kFarmland] = area(0xFFEDEEDC);
    passes[kForestCover] = area(0xFFCFE1C2), passes[kUrban] = area(0xFFE7E2DD), passes[kGlacier] = area(0xFFF4FAFD);
    passes[kResidential] = area(0xFFEBE7E1), passes[kCommercial] = area(0xFFF1E6DF), passes[kIndustrial] = area(0xFFE7E2E9), passes[kSchool] = area(0xFFF2ECD3);
    passes[kHospital] = area(0xFFF8E0E0), passes[kMilitary] = area(0xFFEDE0DA), passes[kAirport] = area(0xFFE2E5ED), passes[kGrass] = area(0xFFDBEAC9);
    passes[kPark] = area(0xFFC9E5B6), passes[kForest] = area(0xFFC3DCB4), passes[kPitch] = area(0xFFB5DBA0, 13), passes[kWetland] = area(0xFFD2E6DC);
    passes[kSand] = area(0xFFF6EBC6), passes[kPedestrian] = area(0xFFF0EEEC, 13), passes[kRunwayArea] = area(0xFFCBD0DC, 10);
    passes[kWater] = area(0xFFA9CCE9);
    passes[kStream] = line(0xFFA9CCE9, 12, {12, 0.6f}, {15, 1.5f}, {17, 3}, {19, 6});
    passes[kRiver] = line(0xFFA9CCE9, 7, {7, 0.7f}, {12, 1.8f}, {15, 3.5f}, {19, 12});
    passes[kPier] = line(0xFFF3F0EA, 13, {13, 1}, {15, 2}, {17, 5}, {19, 14});
    passes[kBuildings] = area(0xFFDAD1C8, 14);
    passes[kRunway] = line(0xFFCBD0DC, 10, {10, 1}, {13, 3}, {15, 10}, {19, 60});
    passes[kFerry] = line(0xFF7CA6CC, 7, {7, 0.8f}, {12, 1}, {15, 1.4f}, {19, 2}, 6, 4);
    passes[kPath] = line(0xFFB59F86, 14, {14, 0.8f}, {16, 1.2f}, {18, 2}, {19, 3}, 4, 3);
    passes[kService] = line(0xFFFFFFFF, 14, {14, 0.8f}, {15, 1.6f}, {17, 5}, {19, 12});
    passes[kMinor] = line(0xFFFFFFFF, 11, {11, 0.5f}, {13, 1.4f}, {15, 3.6f}, {19, 22});
    passes[kMedium] = line(0xFFFFFFFF, 8, {8, 0.7f}, {12, 1.8f}, {15, 5.5f}, {19, 27});
    passes[kMajor] = line(0xFFFCE9A8, 6, {6, 0.7f}, {11, 2}, {15, 7}, {19, 31});
    passes[kHighwayLink] = line(0xFFF7C377, 10, {10, 0.8f}, {13, 2}, {15, 4.5f}, {19, 22});
    passes[kHighway] = line(0xFFF5B45F, 3, {3, 0.6f}, {8, 1.8f}, {13, 4.5f}, {19, 36});
    passes[kTunnel] = line(0xFFD9D3CB, 12, {12, 1.5f}, {15, 5}, {17, 12}, {19, 26}, 6, 3);
    passes[kServiceEdge] = edge_of(passes[kService], 0xFFD3CCC2, 15), passes[kMinorEdge] = edge_of(passes[kMinor], 0xFFD0C9BF, 13);
    passes[kMediumEdge] = edge_of(passes[kMedium], 0xFFC9C1B5, 11), passes[kMajorEdge] = edge_of(passes[kMajor], 0xFFD9BC62, 9);
    passes[kHighwayLinkEdge] = edge_of(passes[kHighwayLink], 0xFFD08F3B, 12), passes[kHighwayEdge] = edge_of(passes[kHighway], 0xFFCC8A36, 7);
    passes[kRail] = line(0xFF9A979C, 10, {10, 0.7f}, {13, 1}, {16, 1.8f}, {19, 3}, 7, 3);
    passes[kRegionBorder] = line(0xFFA79BB5, 4, {4, 0.7f}, {8, 1.1f}, {14, 1.6f}, {19, 2}, 6, 3);
    passes[kCountryBorder] = line(0xFF85769A, 0, {0, 0.6f}, {5, 1.2f}, {10, 2}, {19, 3});
  }
};
constexpr PassTable kPasses;

struct KindPass {
  StringView kind;
  uint8_t pass;
};
constexpr KindPass kLandCover[] = {{"grassland", kGrassland}, {"forest", kForestCover}, {"barren", kBarren}, {"urban_area", kUrban}, {"glacier", kGlacier}, {"farmland", kFarmland}, {"scrub", kScrub}};
constexpr KindPass kLandUse[] = {
    {"residential", kResidential}, {"farmland", kFarmland}, {"wood", kForest}, {"forest", kForest}, {"grass", kGrass}, {"grassland", kGrass}, {"meadow", kGrass}, {"scrub", kScrub},
    {"park", kPark}, {"nature_reserve", kPark}, {"national_park", kPark}, {"protected_area", kPark}, {"garden", kPark}, {"golf_course", kPark}, {"village_green", kPark}, {"recreation_ground", kPark},
    {"dog_park", kPark}, {"zoo", kPark}, {"allotments", kGrass}, {"cemetery", kGrass}, {"orchard", kGrass}, {"pitch", kPitch}, {"playground", kPitch}, {"stadium", kPitch}, {"beach", kSand}, {"sand", kSand},
    {"school", kSchool}, {"university", kSchool}, {"college", kSchool}, {"kindergarten", kSchool}, {"hospital", kHospital}, {"industrial", kIndustrial}, {"railway", kIndustrial}, {"commercial", kCommercial},
    {"retail", kCommercial}, {"military", kMilitary}, {"naval_base", kMilitary}, {"airfield", kAirport}, {"aerodrome", kAirport}, {"bare_rock", kBarren}, {"quarry", kBarren}, {"wetland", kWetland},
    {"glacier", kGlacier}, {"pedestrian", kPedestrian}, {"platform", kPedestrian}, {"pier", kPedestrian}, {"dam", kPedestrian}, {"runway", kRunwayArea}, {"taxiway", kRunwayArea}};

uint8_t pass_for(ArrayView<const KindPass> table, StringView kind) {
  for (const KindPass& k : table)
    if (k.kind == kind) return k.pass;
  return FeaturePasses::kNone;
}

constexpr uint32_t kPlaceColor = 0xFF33302B, kAreaColor = 0xFF6B6475, kWaterText = 0xFF31618C, kRoadText = 0xFF4A443C;
constexpr uint32_t kGreenDot = 0xFF4C8A3A, kFoodDot = 0xFFC2702A, kHealthDot = 0xFFC43C3C, kTravelDot = 0xFF3F6FB5, kShopDot = 0xFF8A5AA5, kOtherDot = 0xFF7A756D;

struct PoiRule {
  StringView kind, label;      // label: for one without a name that is worth showing all the same; "": it is not
  uint32_t dot;
  uint8_t from_zoom;
  int8_t rank;                 // 0: before all others
};
constexpr PoiRule kPois[] = {
    {"hospital", "Hospital", kHealthDot, 13, 0}, {"clinic", "Clinic", kHealthDot, 15, 2}, {"doctors", "Doctor", kHealthDot, 16, 3}, {"pharmacy", "Pharmacy", kHealthDot, 16, 2}, {"police", "Police", kTravelDot, 15, 1},
    {"fire_station", "Fire station", kHealthDot, 15, 1}, {"drinking_water", "Drinking water", kTravelDot, 16, 2}, {"shelter", "Shelter", kOtherDot, 16, 3}, {"toilets", "Toilets", kOtherDot, 17, 4},
    {"water_well", "Well", kTravelDot, 15, 2}, {"spring", "Spring", kTravelDot, 15, 2}, {"fuel", "Fuel", kTravelDot, 15, 2}, {"charging_station", "Charging station", kTravelDot, 17, 4}, {"parking", "Parking", kTravelDot, 17, 5},
    {"aerodrome", "Airfield", kTravelDot, 10, 0}, {"ferry_terminal", "Ferry", kTravelDot, 13, 1}, {"station", "Station", kTravelDot, 13, 1}, {"train_station", "Station", kTravelDot, 13, 1}, {"bus_station", "Bus station", kTravelDot, 14, 2},
    {"bus_stop", "", kTravelDot, 18, 6}, {"marina", "", kTravelDot, 14, 2}, {"harbour", "", kTravelDot, 13, 1}, {"park", "", kGreenDot, 12, 2}, {"national_park", "", kGreenDot, 8, 0}, {"nature_reserve", "", kGreenDot, 11, 2},
    {"protected_area", "", kGreenDot, 12, 3}, {"forest", "", kGreenDot, 11, 2}, {"beach", "", kGreenDot, 13, 2}, {"garden", "", kGreenDot, 15, 3}, {"golf_course", "", kGreenDot, 14, 3}, {"camp_site", "Camp site", kGreenDot, 14, 1},
    {"picnic_site", "", kGreenDot, 16, 4}, {"viewpoint", "Viewpoint", kGreenDot, 15, 3}, {"zoo", "", kGreenDot, 13, 1}, {"cemetery", "", kGreenDot, 14, 3}, {"peak", "", kOtherDot, 11, 1}, {"school", "", kOtherDot, 15, 3},
    {"university", "", kOtherDot, 13, 1}, {"college", "", kOtherDot, 14, 2}, {"library", "", kOtherDot, 15, 2}, {"townhall", "", kOtherDot, 15, 2}, {"post_office", "", kOtherDot, 16, 3}, {"place_of_worship", "", kOtherDot, 16, 4},
    {"museum", "", kOtherDot, 14, 1}, {"attraction", "", kOtherDot, 15, 2}, {"stadium", "", kOtherDot, 14, 1}, {"theatre", "", kOtherDot, 16, 3}, {"cinema", "", kOtherDot, 16, 3}, {"military", "", kOtherDot, 12, 2},
    {"hotel", "", kShopDot, 16, 3}, {"supermarket", "", kShopDot, 15, 2}, {"convenience", "", kShopDot, 17, 4}, {"mall", "", kShopDot, 14, 2}, {"hardware", "", kShopDot, 16, 3}, {"doityourself", "", kShopDot, 16, 3},
    {"restaurant", "", kFoodDot, 17, 4}, {"cafe", "", kFoodDot, 17, 4}, {"fast_food", "", kFoodDot, 17, 4}, {"bar", "", kFoodDot, 17, 5}, {"pub", "", kFoodDot, 17, 4}};

}  // namespace

float Pass::width_at(float zoom) const {
  if (zoom <= zooms[0]) return widths[0];
  for (uint32_t i = 1; i < kStops; ++i)
    if (zoom < zooms[i]) return widths[i - 1] + (widths[i] - widths[i - 1]) * (zoom - zooms[i - 1]) / static_cast<float>(zooms[i] - zooms[i - 1]);
  return widths[kStops - 1];
}

ArrayView<const Pass> passes() { return ArrayView<const Pass>(kPasses.passes); }

bool known_layer(StringView name) {
  static constexpr StringView kLayers[] = {"earth", "water", "roads", "places", "landuse"};
  for (const StringView& known : kLayers)
    if (name == known) return true;
  return false;
}

bool LayerStyle::begin(const TileLayer& layer) {
  static constexpr struct {
    StringView name;
    Layer layer;
  } kLayers[] = {{"earth", Layer::Earth}, {"landcover", Layer::LandCover}, {"landuse", Layer::LandUse}, {"natural", Layer::LandUse}, {"water", Layer::Water}, {"physical_line", Layer::Water},
                 {"buildings", Layer::Buildings}, {"roads", Layer::Roads}, {"transit", Layer::Roads}, {"boundaries", Layer::Boundaries}};
  layer_ = nullptr;
  for (const auto& l : kLayers)
    if (layer.name == l.name) layer_ = &layer, kind_ = l.layer;
  if (!layer_) return false;
  kind_key_ = layer.key("kind"), detail_key_ = layer.key("kind_detail");
  link_key_ = layer.key("is_link"), tunnel_key_ = layer.key("is_tunnel");
  return true;
}

FeaturePasses LayerStyle::of(const TileFeature& f) const {
  const bool polygons = f.type == ShapeType::Polygons, lines = f.type == ShapeType::Lines;
  if (!polygons && !lines) return {};
  const StringView kind = layer_->value(f, kind_key_).text;
  switch (kind_) {
    case Layer::Earth: return {polygons ? uint8_t{kEarth} : FeaturePasses::kNone};
    case Layer::LandCover: return {polygons ? pass_for(kLandCover, kind) : FeaturePasses::kNone};
    case Layer::LandUse: return {polygons ? pass_for(kLandUse, kind) : FeaturePasses::kNone};
    case Layer::Buildings: return {polygons && kind != "address" ? uint8_t{kBuildings} : FeaturePasses::kNone};
    case Layer::Water:
      if (polygons) return {kind == "reef" ? FeaturePasses::kNone : uint8_t{kWater}};
      if (kind == "river" || kind == "canal") return {kRiver};
      return {kind == "stream" || kind == "ditch" || kind == "drain" ? uint8_t{kStream} : FeaturePasses::kNone};
    case Layer::Boundaries: {
      if (!lines) return {};
      const TileValue level = layer_->value(f, detail_key_);      // (the administrative level; version 3 has it in the kind only)
      if (kind == "country" || (level.kind == TileValue::Kind::Number && level.number <= 2)) return {kCountryBorder};
      return {kind == "region" ? uint8_t{kRegionBorder} : FeaturePasses::kNone};
    }
    case Layer::Roads: break;
  }
  if (!lines) return {};
  const StringView detail = layer_->value(f, detail_key_).text;
  if (kind == "rail") return {detail == "disused" || detail == "abandoned" || detail == "station" ? FeaturePasses::kNone : uint8_t{kRail}};
  if (kind == "ferry") return {kFerry};
  if (kind == "aeroway") return {kRunway};
  if (kind == "path") return {detail == "pier" ? uint8_t{kPier} : uint8_t{kPath}};
  if (layer_->value(f, tunnel_key_).number != 0) return {kTunnel};
  const bool link = layer_->value(f, link_key_).number != 0 || detail.ends_with("_link");
  if (kind == "highway") return link ? FeaturePasses{kHighwayLinkEdge, kHighwayLink} : FeaturePasses{kHighwayEdge, kHighway};
  if (kind == "major_road" || kind == "medium_road") {
    const bool top = detail == "trunk" || detail == "primary";
    return link ? FeaturePasses{kMinorEdge, kMinor} : top ? FeaturePasses{kMajorEdge, kMajor} : FeaturePasses{kMediumEdge, kMedium};
  }
  if (detail == "service" || detail == "driveway" || detail == "alley" || detail == "raceway") return {kServiceEdge, kService};
  if (kind == "minor_road" || detail == "living_street" || detail == "unclassified" || detail == "residential") return {kMinorEdge, kMinor};
  return {};
}

// ---- what is written ----------------------------------------------------------------------------------------------------------------------------------

bool LayerLabels::begin(const TileLayer& layer) {
  static constexpr struct {
    StringView name;
    Layer layer;
  } kLayers[] = {{"places", Layer::Places}, {"water", Layer::Water}, {"physical_point", Layer::Water}, {"roads", Layer::Roads}, {"pois", Layer::Pois}, {"earth", Layer::Earth}};
  layer_ = nullptr;
  for (const auto& l : kLayers)
    if (layer.name == l.name) layer_ = &layer, kind_ = l.layer;
  if (!layer_) return false;
  kind_key_ = layer.key("kind"), name_key_ = layer.key("name"), english_key_ = layer.key("name:en"), zoom_key_ = layer.key("min_zoom"), rank_key_ = layer.key("population_rank");
  shield_key_ = layer.key("shield_text");
  return true;
}

StringView LayerLabels::name(const TileFeature& f) const {
  const StringView english = layer_->value(f, english_key_).text;
  return english.empty() ? layer_->value(f, name_key_).text : english;
}

StringView LayerLabels::shield(const TileFeature& f) const { return layer_->value(f, shield_key_).text; }

uint32_t LayerLabels::population_rank(const TileFeature& f) const {
  const double rank = layer_->value(f, rank_key_).number;
  return rank < 0 ? 0 : rank > 17 ? 17 : static_cast<uint32_t>(rank);
}

bool LayerLabels::of(const TileFeature& f, float zoom, LabelRule* rule) const {
  *rule = LabelRule();
  const StringView kind = layer_->value(f, kind_key_).text;
  const TileValue from = layer_->value(f, zoom_key_);      // (the zoom the map's maker thinks it should be shown from)
  const float shown_from = from.kind == TileValue::Kind::Number ? static_cast<float>(from.number) : 0;
  switch (kind_) {
    case Layer::Places: {
      if (f.type != ShapeType::Points || shown_from > zoom + 1) return false;
      const uint32_t rank = population_rank(f);
      const int32_t less = static_cast<int32_t>(17 - rank);
      if (kind == "country") {
        if (zoom >= 8) return false;
        rule->text = {14, 700, false, kAreaColor};
        rule->priority = 0 + less;
      } else if (kind == "region") {
        if (zoom < 4 || zoom >= 10) return false;
        rule->text = {12, 400, true, kAreaColor};
        rule->priority = 200;
      } else if (kind == "locality") {
        // (a village's name takes as much room as a city's: the smaller come when there is room for them)
        if (static_cast<float>(less) > 5 + zoom) return false;
        const float larger = static_cast<float>(rank) * 0.45f + (zoom < 7 ? 0 : zoom > 12 ? 3 : (zoom - 7) * 0.6f);
        rule->text = {9.5f + (larger > 9 ? 9 : larger), static_cast<uint16_t>(rank >= 10 ? 700 : 400), false, kPlaceColor};
        rule->priority = 20 + less * 10;
        rule->dot = zoom < 9 ? kPlaceColor : 0;
      } else if (kind == "neighbourhood" || kind == "macrohood") {
        if (zoom < 12) return false;
        rule->text = {11, 400, true, kAreaColor};
        rule->priority = 320;
      } else {
        return false;
      }
      return true;
    }
    case Layer::Water:
      if (shown_from > zoom + 1) return false;
      if (f.type == ShapeType::Lines) {
        if (zoom < 11 || (kind != "river" && zoom < 14)) return false;
        rule->text = {11, 400, true, kWaterText};
        rule->along = true;
        rule->priority = 420;
        return true;
      }
      if (f.type != ShapeType::Points || kind == "swimming_pool" || kind == "fountain") return false;
      rule->text = {kind == "ocean" ? 15.0f : kind == "sea" ? 13.0f : 11.0f, 400, true, kWaterText};
      rule->priority = kind == "ocean" ? 10 : kind == "sea" ? 150 : 300;
      return true;
    case Layer::Earth:      // islands
      if (f.type != ShapeType::Points || shown_from > zoom + 1) return false;
      rule->text = {11, 400, true, kAreaColor};
      rule->priority = 260;
      return true;
    case Layer::Roads: {
      if (f.type != ShapeType::Lines || kind == "ferry") return false;
      const bool highway = kind == "highway", major = kind == "major_road" || kind == "medium_road";
      rule->text = {highway || major ? 11.5f : 10.5f, 400, false, kRoadText};
      rule->along = true;
      rule->priority = highway ? 350 : major ? 360 : 440;
      const float named_from = highway || major ? 12.5f : kind == "path" ? 15.5f : 14.5f;
      rule->shield = !shield(f).empty() && (highway ? zoom >= 7 : zoom >= 10);
      return zoom >= named_from || rule->shield;
    }
    case Layer::Pois: {
      if (f.type != ShapeType::Points) return false;
      const PoiRule* known = nullptr;
      for (const PoiRule& p : kPois)
        if (p.kind == kind) known = &p;
      // (what has no rule of its own has to have a name, which the painter sees to)
      if (zoom < (known ? static_cast<float>(known->from_zoom) : 17.5f) || (shown_from > zoom + 2 && zoom < 17)) return false;
      rule->text = {10.5f, 400, false, known && known->dot == kGreenDot ? 0xFF2F6321 : kRoadText};
      rule->dot = known ? known->dot : kOtherDot;
      rule->priority = 370 + 20 * (known ? known->rank : 7);
      if (known) rule->fallback = known->label;
      return true;
    }
  }
  return false;
}

}  // namespace maps
