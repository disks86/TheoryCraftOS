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

// How the map looks: which colour an area has, how wide a road is at which zoom, what is written and how large. The names ("kinds") are those of the
// Protomaps basemap (https://docs.protomaps.com/basemaps/layers), version 4, which is made from OpenStreetMap and is what Project NOMAD's regions hold; a few
// of version 3's are known too.
//
// Everything is painted in passes, from the lowest to the topmost; a pass has one colour.
#pragma once
#include <stdint.h>
#include "Maps/VectorTile.hpp"
#include "Utility/StringView.hpp"

namespace maps {

// The zoom of the view in quarter steps: zoom 12 is 48. At a whole zoom a tile of that zoom is 512 units wide.
constexpr int32_t kZoomSteps = 4;

constexpr uint32_t kNoMapColor = 0xFFD5DADD;      // where there is no map
constexpr uint32_t kHaloColor = 0xD0FFFFFF;       // around letters

struct Pass {
  static constexpr uint32_t kStops = 4;
  uint32_t color = 0;
  // Lines: how wide (in units) at which zooms, straight between them. An area has none (widths all 0).
  uint8_t zooms[kStops] = {};
  float widths[kStops] = {};
  uint8_t from_zoom = 0;             // of the view
  uint8_t dash = 0, gap = 0;         // in units; 0: no gaps
  bool area() const { return widths[kStops - 1] == 0; }
  float width_at(float zoom) const;
};
ArrayView<const Pass> passes();

// The passes a feature is painted in: none, one, or for a road its edge and its inside.
struct FeaturePasses {
  static constexpr uint8_t kNone = 0xFF;
  uint8_t first = kNone, second = kNone;
};

// Answers for the features of one layer.
class LayerStyle {
 public:
  // False: nothing of that layer is painted.
  [[nodiscard]] bool begin(const TileLayer& layer);
  FeaturePasses of(const TileFeature& feature) const;

 private:
  enum class Layer : uint8_t { Earth, LandCover, LandUse, Water, Buildings, Roads, Boundaries };
  const TileLayer* layer_ = nullptr;
  Layer kind_ = Layer::Earth;
  int32_t kind_key_ = -1, detail_key_ = -1, link_key_ = -1, tunnel_key_ = -1;
};

// ---- what is written --------------------------------------------------------------------------------------------------------------------------------------

struct TextStyle {
  float size = 12;            // units
  uint16_t weight = 400;
  bool italic = false;
  uint32_t color = 0xFF000000;
};

struct LabelRule {
  TextStyle text;
  int32_t priority = 0;       // the lowest is placed first
  uint32_t dot = 0;           // the colour of the mark at the place (0: none), with the text beneath it
  bool along = false;         // written along the line
  bool shield = false;        // a road's number in a box
  StringView fallback;        // what it is, where it has no name
};

// Answers for the features of one layer. `zoom`: of the view.
class LayerLabels {
 public:
  [[nodiscard]] bool begin(const TileLayer& layer);
  // False: nothing is written for it at that zoom.
  [[nodiscard]] bool of(const TileFeature& feature, float zoom, LabelRule* rule) const;
  // The name to show: the English one, or the one used there.
  StringView name(const TileFeature& feature) const;
  StringView shield(const TileFeature& feature) const;
  StringView kind(const TileFeature& feature) const { return layer_->value(feature, kind_key_).text; }
  // How important a place is: 0 to 17 (a capital with millions of people).
  uint32_t population_rank(const TileFeature& feature) const;
  bool places() const { return kind_ == Layer::Places; }

 private:
  enum class Layer : uint8_t { Places, Water, Roads, Pois, Earth };
  const TileLayer* layer_ = nullptr;
  Layer kind_ = Layer::Places;
  int32_t kind_key_ = -1, name_key_ = -1, english_key_ = -1, zoom_key_ = -1, rank_key_ = -1, shield_key_ = -1;
};

// Whether a map's tiles have layers this style knows; anything else would be an empty picture.
[[nodiscard]] bool known_layer(StringView name);

}  // namespace maps
