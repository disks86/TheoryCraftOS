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

// What can be downloaded: the public channels of Kolibri's content library, as Kolibri Studio lists them. The list is kept on disk, without its pictures, so that it
// can be looked through without a network.
#pragma once
#include <stdint.h>
#include "Education/Channel.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace education {

inline constexpr StringView kChannelListUrl = "https://studio.learningequality.org/api/public/v1/channels";
inline constexpr uint64_t kMaxChannelListBytes = 64u << 20;

struct ChannelOffer {
  explicit ChannelOffer(allocators::IAllocator& a) : name(a), description(a), language(a), languages(a) {}
  Id id;
  String name, description;
  String language;               // "en", "pt-BR"; "mul": several
  String languages;              // the others that are in it: "af ar en"
  uint32_t version = 0;
  uint64_t bytes = 0;            // of everything in it
  uint32_t things = 0;           // without the topics
  uint32_t counts[9] = {};       // by Kind
};
using ChannelOffers = List<UniquePointer<ChannelOffer>>;

// Replaces *out with what the answer of Kolibri Studio says, or what write_channels() made of it, sorted by name. False if it is neither or memory ran out; *out
// is then as it was. Entries that make no sense are left out.
[[nodiscard]] bool parse_channels(allocators::IAllocator& allocator, StringView json, ChannelOffers* out);
[[nodiscard]] bool write_channels(allocators::IAllocator& allocator, ArrayView<const UniquePointer<ChannelOffer>> offers, String* json);

// "Spanish" for "es", "Spanish (Mexico)" for "es-MX"; the code itself if it is not a known one.
[[nodiscard]] bool append_language(StringView code, String* out);

}  // namespace education
