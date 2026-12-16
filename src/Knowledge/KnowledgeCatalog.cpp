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

#include "Knowledge/KnowledgeCatalog.hpp"
#include "Ai/Value.hpp"
#include "Document/Xps/XpsXml.hpp"
#include "Maps/MapCatalog.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

using maps::plain_name;

namespace {

constexpr StringView kFiles = "https://download.kiwix.org/zim/";
constexpr uint64_t kMaxOffers = 2000, kMegabyte = 1000000;

struct BuiltIn {
  Tier tier;
  StringView folder, id, version, title;
  uint32_t megabytes;
  StringView description;
};
struct BuiltInGroup {
  StringView name;
  ArrayView<const BuiltIn> books;
};

// (the collections with the versions that were current in late 2026; a download looks for the newest one anyway)
constexpr BuiltIn kMedicine[] = {
    {Tier::Essential, "other", "zimgit-medicine_en", "2024-08", "Medical Library", 67, "Field and emergency medicine books and guides"},
    {Tier::Essential, "zimit", "nhs.uk_en_medicines", "2025-12", "NHS Medicines A to Z", 16, "How medicines work, dosages, side effects, and interactions"},
    {Tier::Essential, "zimit", "irp.fas.org_en_military-medicine", "2026-10", "Military Medicine", 62, "Tactical and field medicine manuals"},
    {Tier::Essential, "zimit", "wwwnc.cdc.gov_en_all", "2024-11", "CDC Health Information", 170, "Disease prevention, travel health, and outbreak information"},
    {Tier::Standard, "zimit", "medlineplus.gov_en_all", "2025-01", "MedlinePlus", 1800, "NIH's consumer health encyclopedia - diseases, conditions, drugs, supplements"},
    {Tier::Comprehensive, "wikipedia", "wikipedia_en_medicine_maxi", "2026-10", "Wikipedia Medicine", 1778, "Curated medical articles from Wikipedia with images"},
    {Tier::Comprehensive, "libretexts", "libretexts.org_en_med", "2025-01", "LibreTexts Medicine", 1100, "Open-source medical textbooks and educational content"},
    {Tier::Comprehensive, "other", "librepathology_en_all_maxi", "2026-09", "LibrePathology", 95, "Pathology reference for disease identification"},
};
constexpr BuiltIn kSurvival[] = {
    {Tier::Essential, "other", "zimgit-water_en", "2024-08", "Water Treatment Library", 20, "Collecting, filtering, and purifying drinking water"},
    {Tier::Essential, "other", "zimgit-food-preparation_en", "2025-04", "Food for Preppers", 97, "Recipes and techniques for preparing and preserving food"},
    {Tier::Essential, "other", "zimgit-knots_en", "2024-08", "A Library of Knots", 27, "Illustrated guides to knots, lashings, ladders, and sutures"},
    {Tier::Essential, "videos", "canadian-prepper_en_winterprepping", "2026-08", "Canadian Prepper: Winter Prepping", 1342, "Video guides for winter survival and cold weather emergencies"},
    {Tier::Essential, "videos", "canadian-prepper_en_bugoutroll", "2026-07", "Canadian Prepper: Bug Out Roll", 879, "Essential gear selection for your bug-out bag"},
    {Tier::Standard, "zimit", "www.ready.gov_en", "2024-12", "Ready.gov", 2429, "Official US disaster planning guidance - weather, fire, evacuation plans, and emergency kits"},
    {Tier::Standard, "stack_exchange", "outdoors.stackexchange.com_en_all", "2026-10", "The Great Outdoors Q&A", 135, "Answered questions on hiking, camping, navigation, and wilderness skills"},
    {Tier::Standard, "stack_exchange", "ham.stackexchange.com_en_all", "2026-10", "Amateur Radio Q&A", 74, "Answered questions on radio equipment, antennas, licensing, and emergency communications"},
    {Tier::Standard, "videos", "canadian-prepper_en_bugoutconcepts", "2026-08", "Canadian Prepper: Bug Out Concepts", 2886, "Strategies and planning for emergency evacuation"},
    {Tier::Standard, "videos", "urban-prepper_en_all", "2026-08", "Urban Prepper", 2245, "Comprehensive urban emergency preparedness video series"},
    {Tier::Comprehensive, "videos", "canadian-prepper_en_preppingfood", "2026-07", "Canadian Prepper: Prepping Food", 2160, "Long-term food storage and survival meal preparation"},
    {Tier::Comprehensive, "other", "zimgit-post-disaster_en", "2024-05", "Post Disaster Resource Library", 644, "Shelter, sanitation, salvage, and recovery guidance for the aftermath of a disaster"},
    {Tier::Comprehensive, "zimit", "100r.co_en_all", "2026-11", "Hundred Rabbits", 177, "Field notes on low-tech living - solar power, water, food, and repair from a decade off-grid"},
    {Tier::Comprehensive, "gutenberg", "gutenberg_en_lcc-u", "2026-03", "Project Gutenberg: Military Science", 1200, "Classic military strategy, tactics, and field manuals"},
    {Tier::Comprehensive, "zimit", "cd3wdproject.org_en_all", "2025-11", "CD3WD: Appropriate Technology Library", 581, "Practical guides to food production, water and sanitation, construction, and village-scale manufacturing without industrial supply chains"},
};
constexpr BuiltIn kEducation[] = {
    {Tier::Essential, "wikibooks", "wikibooks_en_all_nopic", "2026-10", "Wikibooks", 3380, "Open-content textbooks covering math, science, computing, and more"},
    {Tier::Standard, "ted", "ted_mul_ted-ed", "2026-09", "TED-Ed", 6381, "Educational video lessons on science, history, literature, and more"},
    {Tier::Standard, "wikiversity", "wikiversity_en_all_maxi", "2026-11", "Wikiversity", 2012, "Tutorials, courses, and learning materials for all levels"},
    {Tier::Standard, "libretexts", "libretexts.org_en_math", "2026-01", "LibreTexts Mathematics", 792, "Open-source math textbooks from algebra to calculus"},
    {Tier::Standard, "libretexts", "libretexts.org_en_phys", "2026-01", "LibreTexts Physics", 534, "Physics courses and textbooks"},
    {Tier::Standard, "libretexts", "libretexts.org_en_chem", "2025-01", "LibreTexts Chemistry", 2180, "Chemistry courses and textbooks"},
    {Tier::Standard, "libretexts", "libretexts.org_en_bio", "2025-01", "LibreTexts Biology", 2240, "Biology courses and textbooks"},
    {Tier::Comprehensive, "wikibooks", "wikibooks_en_all_maxi", "2026-10", "Wikibooks (With Images)", 4520, "Open textbooks with full illustrations and diagrams"},
    {Tier::Comprehensive, "ted", "ted_mul_ted-conference", "2026-09", "TED Conference", 18136, "Main TED conference talks on ideas worth spreading"},
    {Tier::Comprehensive, "libretexts", "libretexts.org_en_human", "2025-01", "LibreTexts Humanities", 3730, "Literature, philosophy, history, and social sciences"},
    {Tier::Comprehensive, "libretexts", "libretexts.org_en_geo", "2026-01", "LibreTexts Geosciences", 1127, "Earth science, geology, and environmental studies"},
    {Tier::Comprehensive, "libretexts", "libretexts.org_en_eng", "2025-01", "LibreTexts Engineering", 678, "Engineering courses and technical references"},
    {Tier::Comprehensive, "libretexts", "libretexts.org_en_biz", "2026-01", "LibreTexts Business", 801, "Business, economics, and management textbooks"},
};
constexpr BuiltIn kDiy[] = {
    {Tier::Essential, "stack_exchange", "woodworking.stackexchange.com_en_all", "2026-10", "Woodworking Q&A", 102, "Stack Exchange Q&A for carpentry, joinery, and woodcraft"},
    {Tier::Essential, "stack_exchange", "mechanics.stackexchange.com_en_all", "2026-10", "Motor Vehicle Maintenance Q&A", 326, "Stack Exchange Q&A for car and motorcycle repair"},
    {Tier::Standard, "stack_exchange", "diy.stackexchange.com_en_all", "2026-10", "DIY & Home Improvement Q&A", 1989, "Stack Exchange Q&A for home repairs, electrical, plumbing, and construction"},
    {Tier::Comprehensive, "ifixit", "ifixit_en_all", "2025-12", "iFixit Repair Guides", 3380, "Step-by-step repair guides for electronics, appliances, and vehicles"},
};
constexpr BuiltIn kAgriculture[] = {
    {Tier::Essential, "zimit", "foss.cooking_en_all", "2026-11", "FOSS Cooking", 29, "Quick and easy cooking guides and recipes"},
    {Tier::Essential, "zimit", "based.cooking_en_all", "2026-08", "Based.Cooking", 16, "Simple, practical recipes from the community"},
    {Tier::Standard, "stack_exchange", "gardening.stackexchange.com_en_all", "2026-10", "Gardening Q&A", 890, "Stack Exchange Q&A for growing your own food, plant care, and landscaping"},
    {Tier::Standard, "stack_exchange", "cooking.stackexchange.com_en_all", "2026-10", "Cooking Q&A", 227, "Stack Exchange Q&A for cooking techniques, food safety, and recipes"},
    {Tier::Standard, "other", "zimgit-food-preparation_en", "2025-04", "Food for Preppers", 98, "Recipes and techniques for food preservation and long-term storage"},
    {Tier::Comprehensive, "videos", "lrnselfreliance_en_all", "2026-06", "Learning Self-Reliance: Homesteading", 3790, "Beekeeping, animal husbandry, and sustainable living practices"},
    {Tier::Comprehensive, "gutenberg", "gutenberg_en_lcc-s", "2026-03", "Project Gutenberg: Agriculture", 4300, "Classic texts on farming, animal husbandry, plant cultivation, and food preservation"},
};
constexpr BuiltIn kComputing[] = {
    {Tier::Essential, "freecodecamp", "freecodecamp_en_all", "2026-08", "freeCodeCamp", 8, "Interactive programming tutorials - JavaScript, algorithms, and data structures"},
    {Tier::Essential, "devdocs", "devdocs_en_python", "2026-08", "Python Documentation", 4, "Complete Python language reference and tutorials"},
    {Tier::Essential, "devdocs", "devdocs_en_javascript", "2026-07", "JavaScript Documentation", 3, "MDN JavaScript reference and guides"},
    {Tier::Essential, "devdocs", "devdocs_en_html", "2026-07", "HTML Documentation", 2, "MDN HTML elements and attributes reference"},
    {Tier::Essential, "devdocs", "devdocs_en_css", "2026-07", "CSS Documentation", 5, "MDN CSS properties and selectors reference"},
    {Tier::Standard, "stack_exchange", "arduino.stackexchange.com_en_all", "2026-10", "Arduino Q&A", 248, "Stack Exchange Q&A for Arduino microcontroller projects"},
    {Tier::Standard, "stack_exchange", "raspberrypi.stackexchange.com_en_all", "2026-10", "Raspberry Pi Q&A", 285, "Stack Exchange Q&A for Raspberry Pi projects and troubleshooting"},
    {Tier::Standard, "devdocs", "devdocs_en_node", "2026-08", "Node.js Documentation", 1, "Node.js API reference and guides"},
    {Tier::Standard, "devdocs", "devdocs_en_react", "2026-11", "React Documentation", 3, "React library reference and tutorials"},
    {Tier::Standard, "devdocs", "devdocs_en_git", "2026-07", "Git Documentation", 2, "Git version control reference"},
    {Tier::Comprehensive, "stack_exchange", "electronics.stackexchange.com_en_all", "2026-10", "Electronics Q&A", 4064, "Stack Exchange Q&A for circuit design, components, and electrical engineering"},
    {Tier::Comprehensive, "stack_exchange", "robotics.stackexchange.com_en_all", "2026-10", "Robotics Q&A", 232, "Stack Exchange Q&A for robotics projects and automation"},
    {Tier::Comprehensive, "devdocs", "devdocs_en_docker", "2026-07", "Docker Documentation", 2, "Docker container reference and guides"},
    {Tier::Comprehensive, "devdocs", "devdocs_en_bash", "2026-10", "Linux Documentation", 1, "Linux command reference and system administration"},
};
constexpr BuiltIn kWikipedia[] = {
    {Tier::None, "wikipedia", "wikipedia_en_top_mini", "2026-06", "Wikipedia: Quick Reference", 331, "The beginnings of the 100,000 articles read most, with few images. Great for quick lookups."},
    {Tier::None, "wikipedia", "wikipedia_en_top_nopic", "2026-06", "Wikipedia: Popular Articles", 2239, "The articles read most, without images. A good balance of content and size."},
    {Tier::None, "wikipedia", "wikipedia_en_all_mini", "2026-06", "Complete Wikipedia (Compact)", 12531, "All of the more than 6 million articles in condensed form."},
    {Tier::None, "wikipedia", "wikipedia_en_all_nopic", "2026-06", "Complete Wikipedia (No Images)", 52690, "All articles in full, without images."},
    {Tier::None, "wikipedia", "wikipedia_en_all_maxi", "2026-02", "Complete Wikipedia (Full)", 123980, "All articles with their images."},
};
constexpr BuiltInGroup kGroups[] = {
    {"Medicine", kMedicine},
    {"Survival & Preparedness", kSurvival},
    {"Education & Reference", kEducation},
    {"DIY & Repair", kDiy},
    {"Agriculture & Food", kAgriculture},
    {"Computing & Technology", kComputing},
    {kWikipediaGroup, kWikipedia},
};

// "wikipedia_en_all_maxi": which of the choices of pictures and length an archive is.
bool without_flavour(StringView* id) {
  static constexpr StringView kFlavours[] = {"_maxi", "_nopic", "_mini"};
  for (const StringView f : kFlavours)
    if (id->ends_with(f)) {
      *id = id->without_suffix(f.size());
      return true;
    }
  return false;
}

bool good_url(StringView url) { return url.starts_with("https://") && url.ends_with(".zim") && url.size() <= 2000; }

StringView last_part(StringView url) {
  const uint64_t slash = url.rfind('/');
  return slash == StringView::npos ? url : url.without_prefix(slash + 1);
}

// A title or description from outside: on one line, no longer than `limit`.
bool assign_line(StringView text, uint64_t limit, String* out) {
  out->clear();
  for (const char c : text.trimmed()) {
    const bool gap = static_cast<uint8_t>(c) <= ' ';
    if (gap && out->view().ends_with(' ')) continue;
    if (out->size() >= limit && (static_cast<uint8_t>(c) & 0xC0) != 0x80) break;
    if (!out->push_back(gap ? ' ' : c)) [[unlikely]] return false;
  }
  return true;
}

// What the two published lists have in common. Null if the entry makes no sense; *memory is false if memory ran out.
UniquePointer<BookOffer> read_offer(allocators::IAllocator& a, const ai::Value& v, StringView title_key, bool* memory) {
  const StringView title = v.get(title_key).as_text(), url = v.get("url").as_text(), file = last_part(url);
  StringView id, version;
  if (title.empty() || !good_url(url) || !split_name(file.without_suffix(4), &id, &version)) return {};
  UniquePointer<BookOffer> o = UniquePointer<BookOffer>::make(a, a);
  if (!o || !o->id.assign(id) || !o->version.assign(version) || !o->url.assign(url) || !assign_line(title, 200, &o->title) || !assign_line(v.get("description").as_text(), 500, &o->description)) [[unlikely]] {
    *memory = false;
    return {};
  }
  const double megabytes = v.get("size_mb").as_number();
  o->bytes = megabytes > 0 && megabytes < 1e8 ? static_cast<uint64_t>(megabytes) * kMegabyte : 0;
  return o;
}

bool append_all(BookOffers* from, BookOffers* to) {
  const uint64_t before = to->count();
  for (UniquePointer<BookOffer>& o : from->view())
    if (!to->push_back(util::move(o))) [[unlikely]] {
      while (to->count() > before) (void)to->remove_at(to->count() - 1);
      return false;
    }
  return true;
}

}  // namespace

StringView tier_name(Tier tier) {
  static constexpr StringView kNames[] = {"", "Essential", "Standard", "Comprehensive"};
  return kNames[static_cast<uint32_t>(tier) & 3];
}

bool copy_offer(const BookOffer& f, BookOffer* t) {
  t->tier = f.tier, t->bytes = f.bytes;
  return t->id.assign(f.id) && t->title.assign(f.title) && t->description.assign(f.description) && t->group.assign(f.group) && t->version.assign(f.version) && t->language.assign(f.language) && t->url.assign(f.url);
}

bool split_name(StringView file, StringView* id, StringView* version) {
  uint64_t line = file.size();
  while (line > 0 && file[line - 1] != '_') --line;
  if (line < 2 || !plain_name(file)) return false;
  // "2025-12", sometimes with a letter behind it, or a whole date
  const StringView v = file.without_prefix(line);
  const bool dated = v.size() == 10 && v[7] == '-' && static_cast<uint8_t>(v[8] - '0') < 10 && static_cast<uint8_t>(v[9] - '0') < 10;
  if (v.size() < 7 || (v.size() > 8 && !dated) || v[4] != '-') return false;
  for (uint64_t i = 0; i < 7; ++i)
    if (i != 4 && static_cast<uint8_t>(v[i] - '0') >= 10) return false;
  *id = file.first(line - 1);
  *version = v;
  return true;
}

bool built_in_catalog(allocators::IAllocator& a, BookOffers* out) {
  out->clear();
  for (const BuiltInGroup& g : kGroups)
    for (const BuiltIn& b : g.books) {
      UniquePointer<BookOffer> o = UniquePointer<BookOffer>::make(a, a);
      if (!o || !o->id.assign(b.id) || !o->title.assign(b.title) || !o->description.assign(b.description) || !o->group.assign(g.name) || !o->version.assign(b.version) || !o->language.assign("eng")) [[unlikely]] return false;
      const StringView parts[] = {kFiles, b.folder, "/", b.id, "_", b.version, ".zim"};
      for (const StringView part : parts)
        if (!o->url.append(part)) [[unlikely]] return false;
      o->tier = b.tier;
      o->bytes = b.megabytes * kMegabyte;
      if (!out->push_back(util::move(o))) [[unlikely]] return false;
    }
  return true;
}

bool parse_collections(allocators::IAllocator& a, StringView json, BookOffers* out) {
  const ai::Value list = ai::parse_json(a, json);
  const ai::Value& groups = list.get("categories");
  BookOffers found(a);
  bool memory = true;
  for (uint64_t g = 0; g < groups.size() && groups.is_array(); ++g) {
    const ai::Value& group = groups.at(g);
    const ai::Value& tiers = group.get("tiers");
    const StringView name = group.get("name").as_text();
    if (name.empty() || name.size() > 100) continue;
    for (uint64_t t = 0; t < tiers.size() && tiers.is_array(); ++t) {
      const ai::Value& books = tiers.at(t).get("resources");
      for (uint64_t i = 0; i < books.size() && books.is_array() && found.count() < kMaxOffers; ++i) {
        // (a "type" says that it is something else than an archive)
        const StringView type = books.at(i).get("type").as_text();
        if (!type.empty() && type != "zim") continue;
        UniquePointer<BookOffer> o = read_offer(a, books.at(i), "title", &memory);
        if (!memory) [[unlikely]] return false;
        if (!o) continue;
        o->tier = static_cast<Tier>(t < 3 ? t + 1 : 3);
        if (!o->group.assign(name) || !o->language.assign(group.get("language").as_text()) || !found.push_back(util::move(o))) [[unlikely]] return false;
      }
    }
  }
  return found.count() > 0 && append_all(&found, out);
}

bool parse_wikipedias(allocators::IAllocator& a, StringView json, BookOffers* out) {
  const ai::Value list = ai::parse_json(a, json);
  const ai::Value& options = list.get("options");
  BookOffers found(a);
  bool memory = true;
  for (uint64_t i = 0; i < options.size() && options.is_array() && found.count() < kMaxOffers; ++i) {
    UniquePointer<BookOffer> o = read_offer(a, options.at(i), "name", &memory);
    if (!memory) [[unlikely]] return false;
    if (!o) continue;      // ("none" has no address)
    if (!o->group.assign(kWikipediaGroup) || !found.push_back(util::move(o))) [[unlikely]] return false;
  }
  return found.count() > 0 && append_all(&found, out);
}

bool parse_library(allocators::IAllocator& a, StringView xml, BookOffers* out) {
  document::xps::XmlTree tree(a);
  if (tree.parse(xml) != document::xps::Status::Ok || !tree.is(tree.root(), "feed")) return false;
  out->clear();
  constexpr uint32_t kNone = document::xps::XmlTree::kNone;
  for (uint32_t entry = tree.first_child(tree.root()); entry != kNone && out->count() < kMaxOffers; entry = tree.next_sibling(entry)) {
    if (!tree.is(entry, "entry")) continue;
    StringView url, length;
    for (uint32_t link = tree.first_child(entry); link != kNone; link = tree.next_sibling(link)) {
      StringView type, address;
      if (!tree.is(link, "link") || !tree.attribute(link, "type", &type) || type != "application/x-zim" || !tree.attribute(link, "href", &address)) continue;
      url = address.ends_with(".meta4") ? address.without_suffix(6) : address;
      if (!tree.attribute(link, "length", &length)) length = {};
    }
    StringView id, version;
    const StringView title = tree.text(tree.child(entry, "title"));
    if (!good_url(url) || title.empty() || !split_name(last_part(url).without_suffix(4), &id, &version)) continue;
    UniquePointer<BookOffer> o = UniquePointer<BookOffer>::make(a, a);
    if (!o || !o->id.assign(id) || !o->version.assign(version) || !o->url.assign(url) || !o->group.assign(kFoundGroup) || !assign_line(title, 200, &o->title) ||
        !assign_line(tree.text(tree.child(entry, "summary")), 500, &o->description) || !assign_line(tree.text(tree.child(entry, "language")), 40, &o->language)) [[unlikely]] return false;
    if (!length.parse_uint(&o->bytes)) o->bytes = 0;
    if (!out->push_back(util::move(o))) [[unlikely]] return false;
  }
  return true;
}

bool library_search_url(StringView words, String* out) {
  if (!out->assign(kLibraryUrl) || !out->append("?count=100&q=")) [[unlikely]] return false;
  for (const uint8_t c : words.trimmed().bytes()) {
    constexpr StringView kDigits = "0123456789ABCDEF";
    const bool plain = maps::plain_letter(static_cast<char>(c));
    if (!(plain ? out->push_back(static_cast<char>(c)) : out->push_back('%') && out->push_back(kDigits[c >> 4]) && out->push_back(kDigits[c & 15]))) [[unlikely]] return false;
  }
  return true;
}

bool library_versions_url(StringView id, String* out) {
  StringView name = id;
  (void)without_flavour(&name);
  return out->assign(kLibraryUrl) && out->append("?count=100&name=") && out->append(name);
}

bool parse_metalink(StringView xml, uint64_t* bytes, String* digest) {
  const auto between = [&xml](StringView before, StringView after) -> StringView {
    const uint64_t at = xml.find(before);
    if (at == StringView::npos) return {};
    const uint64_t start = at + before.size(), end = xml.find(after, start);
    return end == StringView::npos ? StringView() : xml.substr(start, end - start).trimmed();
  };
  const StringView hash = between("<hash type=\"sha-256\">", "</hash>");
  if (!between("<size>", "</size>").parse_uint(bytes) || *bytes == 0 || hash.size() != 64) return false;
  if (!digest->assign("sha256:")) [[unlikely]] return false;
  for (const char c : hash) {
    const char small = c >= 'A' && c <= 'F' ? static_cast<char>(c + 32) : c;
    if (!((small >= '0' && small <= '9') || (small >= 'a' && small <= 'f')) || !digest->push_back(small)) return false;
  }
  return true;
}

}  // namespace knowledge
