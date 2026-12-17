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
#include "Education/Catalog.hpp"
#include "Ai/Value.hpp"
#include "Utility/Move.hpp"

namespace education {

namespace {

constexpr uint32_t kMaxOffers = 10000;
// As Kolibri writes them, in the order of Kind.
constexpr StringView kKindIds[] = {"topic", "video", "audio", "document", "exercise", "html5", "slideshow", "h5p", "other"};
static_assert(sizeof(kKindIds) / sizeof(kKindIds[0]) == sizeof(ChannelOffer::counts) / sizeof(uint32_t));

struct Named {
  StringView code, name;
};
constexpr Named kLanguages[] = {
    {"af", "Afrikaans"}, {"am", "Amharic"}, {"ar", "Arabic"}, {"as", "Assamese"}, {"awa", "Awadhi"}, {"az", "Azerbaijani"}, {"be", "Belarusian"}, {"bg", "Bulgarian"}, {"bn", "Bengali"},
    {"bs", "Bosnian"}, {"ca", "Catalan"}, {"cs", "Czech"}, {"cy", "Welsh"}, {"da", "Danish"}, {"de", "German"}, {"el", "Greek"}, {"en", "English"}, {"es", "Spanish"}, {"et", "Estonian"},
    {"eu", "Basque"}, {"fa", "Persian"}, {"ff", "Fula"}, {"fi", "Finnish"}, {"fil", "Filipino"}, {"fr", "French"}, {"fuv", "Fulfulde"}, {"ga", "Irish"}, {"gl", "Galician"}, {"gu", "Gujarati"},
    {"ha", "Hausa"}, {"he", "Hebrew"}, {"hi", "Hindi"}, {"hr", "Croatian"}, {"ht", "Haitian Creole"}, {"hu", "Hungarian"}, {"hy", "Armenian"}, {"id", "Indonesian"}, {"ig", "Igbo"}, {"is", "Icelandic"},
    {"it", "Italian"}, {"ja", "Japanese"}, {"ka", "Georgian"}, {"kk", "Kazakh"}, {"km", "Khmer"}, {"kn", "Kannada"}, {"ko", "Korean"}, {"ku", "Kurdish"}, {"ky", "Kyrgyz"}, {"lg", "Ganda"}, {"lo", "Lao"},
    {"lt", "Lithuanian"}, {"lv", "Latvian"}, {"mg", "Malagasy"}, {"mk", "Macedonian"}, {"ml", "Malayalam"}, {"mn", "Mongolian"}, {"mr", "Marathi"}, {"ms", "Malay"}, {"mul", "Several languages"},
    {"my", "Burmese"}, {"nb", "Norwegian"}, {"ne", "Nepali"}, {"nl", "Dutch"}, {"no", "Norwegian"}, {"ny", "Chichewa"}, {"om", "Oromo"}, {"or", "Odia"}, {"pa", "Punjabi"}, {"pl", "Polish"}, {"ps", "Pashto"},
    {"pt", "Portuguese"}, {"ro", "Romanian"}, {"ru", "Russian"}, {"rw", "Kinyarwanda"}, {"si", "Sinhala"}, {"sk", "Slovak"}, {"sl", "Slovenian"}, {"sn", "Shona"}, {"so", "Somali"}, {"sq", "Albanian"},
    {"sr", "Serbian"}, {"sv", "Swedish"}, {"sw", "Swahili"}, {"ta", "Tamil"}, {"te", "Telugu"}, {"tg", "Tajik"}, {"th", "Thai"}, {"tl", "Tagalog"}, {"tr", "Turkish"}, {"tum", "Tumbuka"}, {"uk", "Ukrainian"},
    {"ur", "Urdu"}, {"uz", "Uzbek"}, {"vi", "Vietnamese"}, {"wo", "Wolof"}, {"xh", "Xhosa"}, {"yo", "Yoruba"}, {"zh", "Chinese"}, {"zu", "Zulu"}, {"zul", "Zulu"},
};
constexpr Named kPlaces[] = {{"BR", "Brazil"}, {"CN", "simplified"}, {"ES", "Spain"}, {"GB", "United Kingdom"}, {"MX", "Mexico"}, {"PT", "Portugal"}, {"TW", "traditional"}, {"US", "United States"}};

template <uint64_t N>
StringView name_in(const Named (&table)[N], StringView code) {
  for (const Named& n : table)
    if (n.code.equals_ignore_case(code)) return n.name;
  return {};
}

// One line, not longer than `most` bytes and not cut in the middle of a letter.
bool assign_line(StringView text, uint64_t most, String* out) {
  text = text.trimmed();
  uint64_t end = text.size() < most ? text.size() : most;
  while (end > 0 && end < text.size() && (static_cast<uint8_t>(text[end]) & 0xC0) == 0x80) --end;
  out->clear();
  for (const char c : text.first(end))
    if (!out->push_back(static_cast<uint8_t>(c) < 0x20 ? ' ' : c)) [[unlikely]] return false;
  return true;
}

uint64_t amount(const ai::Value& v) {
  const double d = v.as_number();
  return d >= 1 && d < 1e15 ? static_cast<uint64_t>(d) : 0;
}

bool before(StringView a, StringView b) {
  const uint64_t n = a.size() < b.size() ? a.size() : b.size();
  for (uint64_t i = 0; i < n; ++i) {
    const auto small = [](char c) { return static_cast<uint8_t>(static_cast<uint8_t>(c - 'A') < 26 ? c | 0x20 : c); };
    if (small(a[i]) != small(b[i])) return small(a[i]) < small(b[i]);
  }
  return a.size() < b.size();
}

}  // namespace

bool append_language(StringView code, String* out) {
  const uint64_t dash = code.find('-');
  const StringView name = name_in(kLanguages, dash == StringView::npos ? code : code.first(dash));
  if (name.empty()) return out->append(code);
  if (!out->append(name)) [[unlikely]] return false;
  if (dash == StringView::npos) return true;
  const StringView place = name_in(kPlaces, code.without_prefix(dash + 1));
  return out->append(" (") && out->append(place.empty() ? code.without_prefix(dash + 1) : place) && out->push_back(')');
}

bool parse_channels(allocators::IAllocator& a, StringView json, ChannelOffers* out) {
  const ai::Value list = ai::parse_json(a, json);
  if (!list.is_array()) return false;
  ChannelOffers all(a);
  const uint64_t count = list.size() < kMaxOffers ? list.size() : kMaxOffers;
  for (uint64_t i = 0; i < count; ++i) {
    const ai::Value& c = list.at(i);
    UniquePointer<ChannelOffer> o = UniquePointer<ChannelOffer>::make(a, a);
    if (!o) [[unlikely]] return false;
    if (!parse_id(c.get("id").as_text(), &o->id) || c.get("name").as_text().trimmed().empty()) continue;
    if (!assign_line(c.get("name").as_text(), 200, &o->name) || !assign_line(c.get("description").as_text(), 1000, &o->description) || !assign_line(c.get("language").as_text(), 20, &o->language)) [[unlikely]] return false;
    const ai::Value& languages = c.get("included_languages");
    for (uint64_t l = 0; l < languages.size() && l < 200; ++l) {
      const StringView code = languages.at(l).as_text();
      if (code.empty() || code.size() > 20 || code.contains(' ')) continue;
      if ((!o->languages.empty() && !o->languages.push_back(' ')) || !o->languages.append(code)) [[unlikely]] return false;
    }
    o->version = static_cast<uint32_t>(amount(c.get("version")) & 0xFFFFFFFFu);
    o->bytes = amount(c.get("published_size"));
    const ai::Value& kinds = c.get("kind_count");
    for (uint64_t k = 0; k < kinds.size(); ++k) {
      const StringView id = kinds.at(k).get("kind_id").as_text();
      const uint64_t n = amount(kinds.at(k).get("count"));
      uint32_t kind = static_cast<uint32_t>(Kind::Other);
      for (uint32_t j = 0; j < static_cast<uint32_t>(Kind::Other); ++j)
        if (kKindIds[j] == id) kind = j;
      if (n > 0xFFFFFF) continue;
      o->counts[kind] += static_cast<uint32_t>(n);
      if (kind != static_cast<uint32_t>(Kind::Topic)) o->things += static_cast<uint32_t>(n);
    }
    if (o->things == 0 && kinds.size() == 0) o->things = static_cast<uint32_t>(amount(c.get("total_resource_count")) & 0xFFFFFF);
    // In its place by name (there are a few hundred).
    uint64_t at = all.count();
    while (at > 0 && before(o->name, all[at - 1]->name)) --at;
    if (!all.insert(at, util::move(o))) [[unlikely]] return false;
  }
  if (all.empty() && count) return false;
  if (!out->reserve(all.count())) [[unlikely]] return false;
  out->clear();
  for (UniquePointer<ChannelOffer>& o : all) (void)out->push_back(util::move(o));      // (there is room)
  return true;
}

bool write_channels(allocators::IAllocator& a, ArrayView<const UniquePointer<ChannelOffer>> offers, String* json) {
  ai::Value list = ai::Value::array(a);
  for (const UniquePointer<ChannelOffer>& o : offers) {
    ai::Value c = ai::Value::object(a), languages = ai::Value::array(a), kinds = ai::Value::array(a);
    String id(a);
    StringView rest = o->languages.view(), code;
    while (rest.next_token(' ', &code))
      if (!languages.push(ai::Value::text(a, code))) [[unlikely]] return false;
    for (uint32_t k = 0; k <= static_cast<uint32_t>(Kind::Other); ++k) {
      if (!o->counts[k]) continue;
      ai::Value kind = ai::Value::object(a);
      if (!kind.set_text("kind_id", kKindIds[k]) || !kind.set("count", ai::Value::integer(o->counts[k])) || !kinds.push(kind)) [[unlikely]] return false;
    }
    if (!append_id(o->id, &id) || !c.set_text("id", id) || !c.set_text("name", o->name) || !c.set_text("description", o->description) || !c.set_text("language", o->language) || !c.set("included_languages", languages) ||
        !c.set("version", ai::Value::integer(o->version)) || !c.set("published_size", ai::Value::integer(static_cast<int64_t>(o->bytes))) || !c.set("total_resource_count", ai::Value::integer(o->things)) ||
        !c.set("kind_count", kinds) || !list.push(c)) [[unlikely]] return false;
  }
  return ai::write_json(list, ai::JsonStyle{}, json);
}

}  // namespace education
