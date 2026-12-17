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

#include "Font/OpenTypeLayout.hpp"

namespace font {

using namespace ot;

namespace {

constexpr uint32_t kMaxNesting = 64;          // lookups within lookups
constexpr uint32_t kMaxContext = 64;          // glyphs a rule can look at
constexpr uint32_t kMostWorkPerGlyph = 1024;  // rules that may apply, for each glyph of a piece of text
constexpr uint32_t kLeastWork = 16384;
constexpr uint32_t kMostGrowth = 64;          // how many times as long the glyphs may become as the text

constexpr uint16_t kIgnoreBase = 2, kIgnoreLigatures = 4, kIgnoreMarks = 8, kUseMarkSet = 16, kRightToLeft = 1, kIgnoreAny = kIgnoreBase | kIgnoreLigatures | kIgnoreMarks;

struct Skips {
  bool nonjoiners, joiners;
};

}  // namespace

// ---- which lookups --------------------------------------------------------------------------------------------------------------

struct OpenTypeLayout::Features {
  struct Entry {
    uint32_t tag, mask, value;
    uint16_t stage;
    bool skips_nonjoiners, skips_joiners;
  };
  explicit Features(allocators::IAllocator& allocator) : entries(allocator) {}
  List<Entry> entries;
  bool ok = true;
  void add(uint32_t tag, uint16_t stage, uint32_t mask = kMaskAll, bool skips_joiners = true) { ok = entries.push_back({tag, mask, 1, stage, true, skips_joiners}) && ok; }
};

void OpenTypeLayout::parse(ConstByteView gsub, ConstByteView gpos, ConstByteView gdef, uint32_t glyph_count) {
  gsub_ = u16_at(gsub, 0) == 1 ? gsub : ConstByteView();
  gpos_ = u16_at(gpos, 0) == 1 ? gpos : ConstByteView();
  glyph_count_ = glyph_count;
  classes_ = mark_classes_ = mark_sets_ = ConstByteView();
  variations_ = ItemVariationStore();
  if (u16_at(gdef, 0) != 1) return;
  const uint32_t minor = u16_at(gdef, 2);
  classes_ = table_at(gdef, 4);
  mark_classes_ = table_at(gdef, 10);
  if (minor >= 2 && minor != kMissing) mark_sets_ = table_at(gdef, 12);
  if (minor >= 3 && minor != kMissing) variations_ = ItemVariationStore(table32_at(gdef, 14));
}

ConstByteView OpenTypeLayout::language_system(ConstByteView table, ArrayView<const uint32_t> scripts) const {
  const ConstByteView list = table_at(table, 4);
  const uint32_t count = count_at(list, 0);
  const auto find = [&](uint32_t wanted) {
    for (uint32_t i = 0; i < count; ++i)
      if (u32_at(list, 2 + uint64_t{i} * 6) == wanted) return table_at(list, 6 + uint64_t{i} * 6);
    return ConstByteView();
  };
  ConstByteView script;
  for (const uint32_t wanted : scripts)
    if (script.empty()) script = find(wanted);
  constexpr uint32_t kElse[] = {tag('D', 'F', 'L', 'T'), tag('d', 'f', 'l', 't'), tag('l', 'a', 't', 'n')};
  for (const uint32_t wanted : kElse)   // (as HarfBuzz: some fonts spell it in lower case)
    if (script.empty()) script = find(wanted);
  return table_at(script, 0);
}

// A feature's own table, or the one that stands in for it where in its design space the font is.
ConstByteView OpenTypeLayout::feature_table(ConstByteView table, uint32_t index) const {
  const ConstByteView features = table_at(table, 6);
  if (index >= count_at(features, 0)) return ConstByteView();
  if (count_at(table, 2) >= 1 && !at_.empty()) {
    const ConstByteView variations = table32_at(table, 10);
    const uint32_t records = u32_at(variations, 4) == kMissing ? 0 : u32_at(variations, 4);
    for (uint32_t r = 0; r < records && uint64_t{r} * 8 < variations.size(); ++r) {
      const ConstByteView conditions = table32_at(variations, 8 + uint64_t{r} * 8);
      const uint32_t count = count_at(conditions, 0);
      bool met = true;   // (a set that is not there is met)
      for (uint32_t i = 0; i < count && met; ++i) {
        const ConstByteView condition = table32_at(conditions, 2 + uint64_t{i} * 4);
        const uint32_t axis = u16_at(condition, 2);
        const int32_t v = axis < at_.size() ? at_[axis] : 0;
        met = u16_at(condition, 0) == 1 && u16_at(condition, 6) != kMissing && v >= s16_at(condition, 4) && v <= s16_at(condition, 6);
      }
      if (!met) continue;
      const ConstByteView substitutions = table32_at(variations, 12 + uint64_t{r} * 8);
      const uint32_t swaps = count_at(substitutions, 4);
      for (uint32_t i = 0; i < swaps; ++i)
        if (u16_at(substitutions, 6 + uint64_t{i} * 6) == index) return table32_at(substitutions, 8 + uint64_t{i} * 6);
      break;   // (only the first set that is met counts)
    }
  }
  return table_at(features, 6 + uint64_t{index} * 6);
}

uint32_t OpenTypeLayout::find_feature(ConstByteView table, ConstByteView language, uint32_t wanted) const {
  const ConstByteView features = table_at(table, 6);
  const uint32_t used = count_at(language, 4), count = count_at(features, 0);
  for (uint32_t i = 0; i < used; ++i) {
    const uint32_t index = u16_at(language, 6 + uint64_t{i} * 2);
    if (index < count && u32_at(features, 2 + uint64_t{index} * 6) == wanted) return index;
  }
  return kMissing;
}

void OpenTypeLayout::add_feature(ConstByteView table, uint32_t feature_index, uint32_t mask, uint32_t value, uint16_t stage, bool skips_nonjoiners, bool skips_joiners, List<Lookup>* out,
                                 bool* ok) const {
  const ConstByteView feature = feature_table(table, feature_index);
  const uint32_t count = count_at(feature, 2), lookups = count_at(table_at(table, 8), 0);
  for (uint32_t i = 0; i < count; ++i) {
    Lookup lookup;
    lookup.index = u16_at(feature, 4 + uint64_t{i} * 2);
    if (lookup.index >= lookups) continue;
    lookup.mask = mask;
    lookup.value = value;
    lookup.stage = stage;
    lookup.skips_nonjoiners = skips_nonjoiners;
    lookup.skips_joiners = skips_joiners;
    // Within a stage lookups go by their number; one that several features name is applied once, where any of them is on.
    uint64_t place = out->count();
    while (place > 0 && ((*out)[place - 1].stage > stage || ((*out)[place - 1].stage == stage && (*out)[place - 1].index > lookup.index))) --place;
    if (place > 0 && (*out)[place - 1].stage == stage && (*out)[place - 1].index == lookup.index) {
      Lookup& same = (*out)[place - 1];
      same.mask |= mask;
      same.value = same.value > value ? same.value : value;
      same.skips_nonjoiners = same.skips_nonjoiners && skips_nonjoiners;
      same.skips_joiners = same.skips_joiners && skips_joiners;
      continue;
    }
    if (!out->insert(place, lookup)) [[unlikely]] *ok = false;
  }
}

bool OpenTypeLayout::collect(ConstByteView table, bool positions, ArrayView<const uint32_t> scripts, const Features& features, List<Lookup>* out) const {
  const ConstByteView language = language_system(table, scripts);
  if (language.empty()) return true;
  bool ok = true;
  const uint32_t required = u16_at(language, 2);
  if (required != kMissing && required != 0xFFFF) {
    // (it is applied with the others of its name, or at the start)
    const uint32_t name = u32_at(table_at(table, 6), 2 + uint64_t{required} * 6);
    uint16_t stage = 0;
    for (const Features::Entry& e : features.entries.view())
      if (e.tag == name) stage = e.stage;
    add_feature(table, required, kMaskAll, 1, stage, true, true, out, &ok);
  }
  for (const Features::Entry& e : features.entries.view()) {
    if (e.value == 0) continue;
    const uint32_t index = find_feature(table, language, e.tag);
    if (index != kMissing) add_feature(table, index, e.mask, e.value, e.stage, e.skips_nonjoiners, e.skips_joiners, out, &ok);
  }
  for (Lookup& lookup : out->view()) make_digest(table, positions, &lookup);
  return ok;
}

bool OpenTypeLayout::make_plan(ArrayView<const uint32_t> scripts, bool right_to_left, ArrayView<const FontFeature> wanted, Plan* plan) const {
  plan->substitutions.clear();
  plan->positions.clear();
  plan->right_to_left = right_to_left;
  Features f(allocator_);
  const bool arabic = !scripts.empty() && (scripts[0] == tag('a', 'r', 'a', 'b') || scripts[0] == tag('s', 'y', 'r', 'c') || scripts[0] == tag('n', 'k', 'o', ' ') || scripts[0] == tag('m', 'o', 'n', 'g'));
  // The order of stages, and what is on by default, is HarfBuzz's.
  f.add(tag('r', 'v', 'r', 'n'), 0);
  f.add(right_to_left ? tag('r', 't', 'l', 'a') : tag('l', 't', 'r', 'a'), 1);
  f.add(right_to_left ? tag('r', 't', 'l', 'm') : tag('l', 't', 'r', 'm'), 1);
  f.add(tag('f', 'r', 'a', 'c'), 1, kMaskFraction);
  f.add(tag('n', 'u', 'm', 'r'), 1, kMaskNumerator);
  f.add(tag('d', 'n', 'o', 'm'), 1, kMaskDenominator);
  uint16_t stage = 1;
  if (arabic) {
    f.add(tag('c', 'c', 'm', 'p'), 1, kMaskAll, false);
    f.add(tag('l', 'o', 'c', 'l'), 1, kMaskAll, false);
    f.add(tag('i', 's', 'o', 'l'), 2, kMaskIsolated, false);
    f.add(tag('f', 'i', 'n', 'a'), 3, kMaskFinal, false);
    f.add(tag('m', 'e', 'd', 'i'), 4, kMaskMedial, false);
    f.add(tag('i', 'n', 'i', 't'), 5, kMaskInitial, false);
    f.add(tag('r', 'l', 'i', 'g'), 6, kMaskAll, false);
    f.add(tag('c', 'a', 'l', 't'), 7, kMaskAll, false);
    f.add(tag('r', 'c', 'l', 't'), 7, kMaskAll, false);
    f.add(tag('m', 's', 'e', 't'), 8);
    stage = 8;
  }
  constexpr uint32_t kDefault[] = {tag('a', 'b', 'v', 'm'), tag('b', 'l', 'w', 'm'), tag('c', 'c', 'm', 'p'), tag('l', 'o', 'c', 'l'), tag('m', 'a', 'r', 'k'), tag('m', 'k', 'm', 'k'),
                                   tag('r', 'l', 'i', 'g'), tag('c', 'a', 'l', 't'), tag('c', 'l', 'i', 'g'), tag('c', 'u', 'r', 's'), tag('d', 'i', 's', 't'), tag('k', 'e', 'r', 'n'),
                                   tag('l', 'i', 'g', 'a'), tag('r', 'c', 'l', 't')};
  for (const uint32_t t : kDefault) {
    bool there = false;
    for (const Features::Entry& e : f.entries.view()) there = there || e.tag == t;
    if (!there) f.add(t, stage);
  }
  for (const FontFeature& w : wanted) {
    Features::Entry* known = nullptr;
    for (Features::Entry& e : f.entries.view())
      if (e.tag == w.tag) known = &e;
    if (!known) {
      f.add(w.tag, stage);
      if (!f.ok) [[unlikely]] return false;
      known = &f.entries[f.entries.count() - 1];
    }
    known->value = w.value;
    if (w.value != 0) known->mask |= kMaskAll;
  }
  if (!f.ok || !collect(gsub_, false, scripts, f, &plan->substitutions) || !collect(gpos_, true, scripts, f, &plan->positions)) [[unlikely]] return false;
  const auto has = [&](ConstByteView table, uint32_t wanted_tag) { return find_feature(table, language_system(table, scripts), wanted_tag) != kMissing; };
  plan->kerns = has(gpos_, tag('k', 'e', 'r', 'n'));
  for (const Features::Entry& e : f.entries.view()) plan->kerns = plan->kerns || (e.tag == tag('k', 'e', 'r', 'n') && e.value == 0);
  plan->places_marks = has(gpos_, tag('m', 'a', 'r', 'k'));
  plan->joins = arabic && (has(gsub_, tag('i', 'n', 'i', 't')) || has(gsub_, tag('m', 'e', 'd', 'i')) || has(gsub_, tag('f', 'i', 'n', 'a')));
  plan->fractions = has(gsub_, tag('f', 'r', 'a', 'c')) || (has(gsub_, tag('n', 'u', 'm', 'r')) && has(gsub_, tag('d', 'n', 'o', 'm')));
  return true;
}

namespace {

void add_to_digest(uint64_t digest[3], uint32_t from, uint32_t to) {
  constexpr uint32_t kShift[3] = {0, 4, 9};
  for (uint32_t k = 0; k < 3; ++k) {
    const uint32_t a = from >> kShift[k], b = to >> kShift[k];
    if (b - a >= 63) {
      digest[k] = ~uint64_t{0};
      continue;
    }
    for (uint32_t v = a; v <= b; ++v) digest[k] |= uint64_t{1} << (v & 63);
  }
}
bool may_have(const uint64_t digest[3], uint32_t glyph) { return (digest[0] >> (glyph & 63) & digest[1] >> (glyph >> 4 & 63) & digest[2] >> (glyph >> 9 & 63) & 1) != 0; }

// The type and the table of a subtable, taken out of the extension (7 in GSUB, 9 in GPOS) it may be behind.
ConstByteView subtable_of(ConstByteView lookup, uint32_t index, uint32_t extension, uint32_t* type) {
  ConstByteView data = table_at(lookup, 6 + uint64_t{index} * 2);
  *type = u16_at(lookup, 0);
  if (*type == extension) {
    *type = u16_at(data, 2);
    data = *type == extension || u16_at(data, 0) != 1 ? ConstByteView() : table32_at(data, 4);
  }
  return data;
}

}  // namespace

void OpenTypeLayout::make_digest(ConstByteView table, bool positions, Lookup* lookup) const {
  const ConstByteView data = table_at(table_at(table, 8), 2 + uint64_t{lookup->index} * 2);
  const uint32_t subtables = count_at(data, 4);
  for (uint32_t i = 0; i < subtables; ++i) {
    uint32_t type;
    const ConstByteView sub = subtable_of(data, i, positions ? 9 : 7, &type);
    // (the coverage of the first glyph is in the same place in all of them but the context rules made of coverages)
    const bool context = type == (positions ? 7u : 5u), chain = type == (positions ? 8u : 6u), coverages = u16_at(sub, 0) == 3;
    const uint32_t backtrack = count_at(sub, 2);
    const ConstByteView coverage = table_at(sub, context && coverages ? 6 : chain && coverages ? 2 + (uint64_t{backtrack} + 2) * 2 : 2);
    const uint32_t format = u16_at(coverage, 0), count = count_at(coverage, 2);
    for (uint32_t k = 0; k < count; ++k) {
      const uint64_t at = 4 + uint64_t{k} * (format == 1 ? 2 : 6);
      const uint32_t first = u16_at(coverage, at), last = format == 1 ? first : u16_at(coverage, at + 2);
      if (first == kMissing || last == kMissing) break;
      if (last >= first) add_to_digest(lookup->digest, first, last);
    }
  }
}

// ---- applying them ----------------------------------------------------------------------------------------------------------------

void OpenTypeLayout::classify(LayoutGlyph* g, bool mark) const {
  if (classes_.empty()) {
    g->properties = mark ? LayoutGlyph::kMark : LayoutGlyph::kBase;
    return;
  }
  constexpr uint16_t kClasses[5] = {0, LayoutGlyph::kBase, LayoutGlyph::kLigature, LayoutGlyph::kMark, 0};
  const uint32_t c = class_of(classes_, g->glyph);
  g->properties = c < 5 ? kClasses[c] : 0;
  if (c == 3) g->properties = static_cast<uint16_t>(g->properties | (class_of(mark_classes_, g->glyph) & 0xFF) << 8);
}

struct OpenTypeLayout::Apply {
  const OpenTypeLayout& font;
  GlyphBuffer& buffer;
  const bool positions, right_to_left;
  int64_t work;
  uint64_t longest;
  uint32_t next_ligature = 1;
  bool ok = true;

  // Of the lookup that is being applied:
  uint32_t lookup_index = 0, mask = 0, value = 1, nesting = 0;
  uint16_t flags = 0;
  uint32_t mark_set = kMissing;
  Skips skips{true, true};
  uint32_t at = 0;   // the glyph it is at

  Apply(const OpenTypeLayout& f, GlyphBuffer& b, bool p, bool rtl) : font(f), buffer(b), positions(p), right_to_left(rtl) {
    const uint64_t count = b.count();
    work = static_cast<int64_t>(count * kMostWorkPerGlyph > kLeastWork ? count * kMostWorkPerGlyph : kLeastWork);
    longest = count * kMostGrowth > kLeastWork ? count * kMostGrowth : kLeastWork;
  }

  LayoutGlyph& here() { return buffer[at]; }
  uint32_t length() const { return static_cast<uint32_t>(buffer.count()); }

  // ---- which glyphs a lookup sees ----

  bool sees(const LayoutGlyph& g, uint16_t lookup_flags) const {
    if (g.properties & lookup_flags & kIgnoreAny) return false;
    if (!(g.properties & LayoutGlyph::kMark)) return true;
    if (lookup_flags & kUseMarkSet) {
      const ConstByteView sets = font.mark_sets_;
      return u16_at(sets, 0) == 1 && mark_set < count_at(sets, 2) && coverage_index(table32_at(sets, 4 + uint64_t{mark_set} * 4), g.glyph) != kMissing;
    }
    return (lookup_flags & 0xFF00) == 0 || (lookup_flags & 0xFF00) == (g.properties & 0xFF00);
  }
  bool sees(const LayoutGlyph& g) const { return sees(g, flags); }

  struct Whatever {   // any glyph will do, so one that may be passed over is
    constexpr bool operator()(const LayoutGlyph&) const { return true; }
  };
  static constexpr Whatever kWhatever{};
  // Looking along the text for the next glyph that counts. `context`: around what is replaced, where joiners never matter.
  enum class Found : uint8_t { No, Yes, Skip };
  template <class Fits>
  Found look(const LayoutGlyph& g, uint16_t lookup_flags, bool context, Fits&& fits) const {
    if (!sees(g, lookup_flags)) return Found::Skip;
    const bool may_skip = (g.ignorable == LayoutGlyph::kNonJoiner && (positions || (context && skips.nonjoiners))) ||
                          (g.ignorable == LayoutGlyph::kJoiner && (positions || context || skips.joiners));
    const bool passes = may_skip && !(g.marks & LayoutGlyph::kSubstituted);
    constexpr bool kAnything = __is_same(__remove_cvref(Fits), Whatever);
    if ((context || (g.mask & mask)) && fits(g) && !(kAnything && passes)) return Found::Yes;
    return passes ? Found::Skip : Found::No;
  }
  template <class Fits>
  bool next(uint32_t* index, bool context, Fits&& fits) const {
    for (uint32_t i = *index + 1; i < length(); ++i) {
      const Found found = look(buffer[i], flags, context, fits);
      if (found == Found::Skip) continue;
      *index = i;
      return found == Found::Yes;
    }
    return false;
  }
  template <class Fits>
  bool previous(uint32_t* index, uint16_t lookup_flags, bool context, Fits&& fits) const {
    for (uint32_t i = *index; i > 0; --i) {
      const Found found = look(buffer[i - 1], lookup_flags, context, fits);
      if (found == Found::Skip) continue;
      *index = i - 1;
      return found == Found::Yes;
    }
    return false;
  }

  // ---- changing glyphs ----

  void replace(LayoutGlyph& g, uint32_t glyph, uint16_t guess = 0) {
    g.glyph = glyph & 0xFFFF;
    g.marks |= LayoutGlyph::kSubstituted;
    if (font.has_classes()) font.classify(&g, false);
    else if (guess) g.properties = guess;
  }

  void merge_clusters(uint32_t from, uint32_t to) {   // [from, to)
    uint32_t cluster = UINT32_MAX;
    for (uint32_t i = from; i < to; ++i) cluster = buffer[i].cluster < cluster ? buffer[i].cluster : cluster;
    const uint32_t first = buffer[from].cluster, last = buffer[to - 1].cluster;
    for (; from > 0 && buffer[from - 1].cluster == first; --from) {}
    for (; to < length() && buffer[to].cluster == last; ++to) {}
    for (uint32_t i = from; i < to; ++i) buffer[i].cluster = cluster;
  }

  void erase(uint32_t index) {
    // (its characters belong to the glyph before it now, or to the one behind it)
    const uint32_t cluster = buffer[index].cluster;
    const bool alone = (index == 0 || buffer[index - 1].cluster != cluster) && (index + 1 >= length() || buffer[index + 1].cluster != cluster);
    if (alone && index == 0 && length() > 1) merge_clusters(0, 2);
    (void)buffer.remove_at(index);
  }

  // ---- matching ----

  struct Match {
    uint32_t positions[kMaxContext];
    uint32_t count = 0, components = 0;
    uint32_t end() const { return positions[count - 1] + 1; }
  };
  // Are the `count` glyphs from here on, the first of which is known to fit, the ones `fits(i, glyph)` says they are?
  template <class Fits>
  bool match_input(uint32_t count, Fits&& fits, Match* m) {
    if (count == 0 || count > kMaxContext) return false;
    const LayoutGlyph& first = here();
    m->count = count;
    m->positions[0] = at;
    m->components = components_of(first);
    enum class Base : uint8_t { Unknown, Passed, Seen } base = Base::Unknown;
    for (uint32_t i = 1, index = at; i < count; ++i) {
      if (!next(&index, false, [&](const LayoutGlyph& g) { return fits(i, g.glyph); })) return false;
      m->positions[i] = index;
      const LayoutGlyph& g = buffer[index];
      // Marks on different parts of a ligature do not go together, unless the ligature itself is one that is passed over.
      if (first.ligature && first.component) {
        if (first.ligature != g.ligature || first.component != g.component) {
          if (base == Base::Unknown) {
            uint32_t j = at;
            while (j > 0 && buffer[j - 1].ligature == first.ligature && buffer[j - 1].component != 0) --j;
            base = j > 0 && buffer[j - 1].ligature == first.ligature && !sees(buffer[j - 1]) ? Base::Passed : Base::Seen;
          }
          if (base == Base::Seen) return false;
        }
      } else if (g.ligature && g.component && g.ligature != first.ligature) {
        return false;
      }
      m->components += components_of(g);
    }
    return true;
  }
  template <class Fits>
  bool match_before(uint32_t count, Fits&& fits) const {
    uint32_t index = at;
    for (uint32_t i = 0; i < count; ++i)
      if (!previous(&index, flags, true, [&](const LayoutGlyph& g) { return fits(i, g.glyph); })) return false;
    return true;
  }
  template <class Fits>
  bool match_after(uint32_t end, uint32_t count, Fits&& fits) const {
    uint32_t index = end - 1;
    for (uint32_t i = 0; i < count; ++i)
      if (!next(&index, true, [&](const LayoutGlyph& g) { return fits(i, g.glyph); })) return false;
    return true;
  }

  static uint32_t components_of(const LayoutGlyph& g) { return (g.properties & LayoutGlyph::kLigature) && g.component == 0 && g.ligature != 0 ? g.components : 1; }

  // ---- the lookups ----

  ConstByteView table() const { return positions ? font.gpos_ : font.gsub_; }

  // Applies a lookup to the glyph at `at`, and moves on behind what it has dealt with. False if it has nothing to say.
  bool apply(uint32_t index) {
    const ConstByteView lookup = table_at(table_at(table(), 8), 2 + uint64_t{index} * 2);
    const uint32_t subtables = count_at(lookup, 4);
    for (uint32_t i = 0; i < subtables && ok; ++i) {
      uint32_t type;
      const ConstByteView sub = subtable_of(lookup, i, positions ? 9 : 7, &type);
      if (sub.empty()) continue;
      if (positions ? apply_position(type, sub) : apply_substitution(type, sub)) return true;
    }
    return false;
  }
  void load(uint32_t index) {
    const ConstByteView lookup = table_at(table_at(table(), 8), 2 + uint64_t{index} * 2);
    lookup_index = index;
    flags = static_cast<uint16_t>(count_at(lookup, 2));
    mark_set = flags & kUseMarkSet ? u16_at(lookup, 6 + uint64_t{count_at(lookup, 4)} * 2) : kMissing;
  }
  bool recurse(uint32_t index) {
    if (nesting >= kMaxNesting || index >= count_at(table_at(table(), 8), 0) || --work < 0) return false;
    const uint32_t was = lookup_index;
    ++nesting;
    load(index);
    const bool done = sees(here()) && apply(index);
    --nesting;
    load(was);
    return done;
  }

  bool apply_substitution(uint32_t type, ConstByteView t) {
    switch (type) {
      case 1: return single(t);
      case 2: return multiple(t);
      case 3: return alternate(t);
      case 4: return ligate(t);
      case 5: return context(t, false);
      case 6: return context(t, true);
      case 8: return nesting == 0 && reverse(t);   // (it goes through the text the other way, so it cannot be part of a rule)
      default: return false;
    }
  }

  bool single(ConstByteView t) {
    LayoutGlyph& g = here();
    const uint32_t index = coverage_index(table_at(t, 2), g.glyph);
    if (index == kMissing) return false;
    const uint32_t format = u16_at(t, 0);
    if (format == 1) {
      replace(g, g.glyph + count_at(t, 4));
    } else {
      const uint32_t to = index < count_at(t, 4) ? u16_at(t, 6 + uint64_t{index} * 2) : kMissing;
      if (format != 2 || to == kMissing) return false;
      replace(g, to);
    }
    ++at;
    return true;
  }

  bool multiple(ConstByteView t) {
    const uint32_t index = coverage_index(table_at(t, 2), here().glyph);
    if (u16_at(t, 0) != 1 || index >= count_at(t, 4)) return false;
    const ConstByteView sequence = table_at(t, 6 + uint64_t{index} * 2);
    const uint32_t count = u16_at(sequence, 0);
    if (count == kMissing || (count != 0 && u16_at(sequence, uint64_t{count} * 2) == kMissing)) return false;
    if (count == 0) {
      erase(at);
      return true;
    }
    if (count == 1) {
      replace(here(), count_at(sequence, 2));
      ++at;
      return true;
    }
    if (buffer.count() + count > longest) [[unlikely]] return false;
    const LayoutGlyph whole = here();
    const uint32_t id = whole.ligature ? whole.ligature : next_ligature++;
    for (uint32_t i = 0; i < count; ++i) {
      LayoutGlyph part = whole;
      if (!whole.ligature) {   // (what stands on a ligature stays there)
        part.ligature = id;
        part.component = static_cast<uint8_t>(i < 255 ? i : 255);
        part.components = 1;
      }
      part.marks = static_cast<uint8_t>((part.marks & ~LayoutGlyph::kLigated) | LayoutGlyph::kMultiplied);
      replace(part, count_at(sequence, 2 + uint64_t{i} * 2), whole.properties & LayoutGlyph::kLigature ? LayoutGlyph::kBase : uint16_t{0});
      if (i == 0) here() = part;
      else if (!buffer.insert(at + i, part)) [[unlikely]] return ok = false;
    }
    at += count;
    return true;
  }

  bool alternate(ConstByteView t) {
    const uint32_t index = coverage_index(table_at(t, 2), here().glyph);
    if (u16_at(t, 0) != 1 || index >= count_at(t, 4)) return false;
    const ConstByteView set = table_at(t, 6 + uint64_t{index} * 2);
    const uint32_t to = value == 0 || value > count_at(set, 0) ? kMissing : u16_at(set, uint64_t{value} * 2);
    if (to == kMissing) return false;
    replace(here(), to);
    ++at;
    return true;
  }

  bool ligate(ConstByteView t) {
    const uint32_t index = coverage_index(table_at(t, 2), here().glyph);
    if (u16_at(t, 0) != 1 || index >= count_at(t, 4)) return false;
    const ConstByteView set = table_at(t, 6 + uint64_t{index} * 2);
    const uint32_t ligatures = count_at(set, 0);
    for (uint32_t i = 0; i < ligatures; ++i) {
      const ConstByteView l = table_at(set, 2 + uint64_t{i} * 2);
      const uint32_t to = u16_at(l, 0), count = count_at(l, 2);
      if (to == kMissing || count == 0) continue;
      if (count == 1) {
        replace(here(), to);
        ++at;
        return true;
      }
      Match m;
      if (!match_input(count, [&](uint32_t k, uint32_t glyph) { return u16_at(l, 2 + uint64_t{k} * 2) == glyph; }, &m)) continue;
      join(m, to);
      return true;
    }
    return false;
  }

  void join(const Match& m, uint32_t to) {
    merge_clusters(at, m.end());
    // Marks that become one mark, and a base that only takes marks in, are no ligatures: other marks stand on them as before.
    bool base = (buffer[m.positions[0]].properties & LayoutGlyph::kBase) != 0, marks = buffer[m.positions[0]].is_mark();
    for (uint32_t i = 1; i < m.count; ++i) {
      if (buffer[m.positions[i]].is_mark()) continue;
      base = marks = false;
      break;
    }
    const bool ligature = !base && !marks;
    const uint32_t id = ligature ? next_ligature++ : 0;
    uint32_t last_id = here().ligature, last_components = components_of(here()), so_far = last_components;
    LayoutGlyph& first = here();
    if (ligature) {
      first.ligature = id;
      first.component = 0;
      first.components = static_cast<uint8_t>(m.components < 255 ? m.components : 255);
    }
    first.marks = static_cast<uint8_t>((first.marks & ~LayoutGlyph::kMultiplied) | LayoutGlyph::kLigated);
    replace(first, to, ligature ? LayoutGlyph::kLigature : uint16_t{0});
    const auto part_of = [&](const LayoutGlyph& g, uint32_t unknown) {
      const uint32_t part = g.component ? g.component : unknown;
      const uint32_t now = so_far - last_components + (part < last_components ? part : last_components);
      return static_cast<uint8_t>(now < 255 ? now : 255);
    };
    uint32_t i = at + 1, gone = 0;
    for (uint32_t k = 1; k < m.count; ++k) {
      for (; i < m.positions[k] - gone; ++i) {   // what was passed over stands on the part before it now
        LayoutGlyph& g = buffer[i];
        if (!ligature) continue;
        g.component = part_of(g, last_components);
        g.ligature = id;
      }
      last_id = buffer[i].ligature;
      last_components = components_of(buffer[i]);
      so_far += last_components;
      (void)buffer.remove_at(i);
      ++gone;
    }
    if (!marks && last_id) {
      for (uint32_t k = i; k < length() && buffer[k].ligature == last_id && buffer[k].component; ++k) {
        buffer[k].component = part_of(buffer[k], 0);
        buffer[k].ligature = id;
      }
    }
    at = i;
  }

  bool reverse(ConstByteView t) {
    LayoutGlyph& g = here();
    const uint32_t index = coverage_index(table_at(t, 2), g.glyph);
    if (u16_at(t, 0) != 1 || index == kMissing) return false;
    const uint32_t before = count_at(t, 4), after = count_at(t, 6 + uint64_t{before} * 2);
    const uint64_t to = 8 + (uint64_t{before} + after) * 2;
    if (index >= count_at(t, to)) return false;
    const auto covers = [&](uint64_t first) { return [&, first](uint32_t i, uint32_t glyph) { return coverage_index(table_at(t, first + uint64_t{i} * 2), glyph) != kMissing; }; };
    if (!match_before(before, covers(6)) || !match_after(at + 1, after, covers(8 + uint64_t{before} * 2))) return false;
    const uint32_t glyph = u16_at(t, to + 2 + uint64_t{index} * 2);
    if (glyph == kMissing) return false;
    replace(g, glyph);
    return true;   // (stays: the text is gone through from the end)
  }

  // A rule of a context: glyphs before (chains only), the ones it is about, and the ones after; by number, by class or by coverage.
  bool context(ConstByteView t, bool chain) {
    const uint32_t format = u16_at(t, 0), glyph = here().glyph;
    if (format == 3) {
      uint64_t pos = 2;
      const uint32_t before = chain ? count_at(t, pos) : 0;
      const uint64_t before_at = pos + 2;
      if (chain) pos += 2 + uint64_t{before} * 2;
      const uint32_t count = count_at(t, pos);
      const uint64_t input_at = chain ? pos + 2 : pos + 4;
      const auto covers = [&](uint64_t first) { return [&, first](uint32_t i, uint32_t g) { return coverage_index(table_at(t, first + uint64_t{i} * 2), g) != kMissing; }; };
      if (count == 0 || !covers(input_at)(0, glyph)) return false;
      Match m;
      if (!match_input(count, covers(input_at), &m)) return false;
      uint32_t records;
      uint64_t records_at;
      if (chain) {
        pos = input_at + uint64_t{count} * 2;
        const uint32_t after = count_at(t, pos);
        if (!match_before(before, covers(before_at)) || !match_after(m.end(), after, covers(pos + 2))) return false;
        pos += 2 + uint64_t{after} * 2;
        records = count_at(t, pos);
        records_at = pos + 2;
      } else {
        records = count_at(t, 4);
        records_at = input_at + uint64_t{count} * 2;
      }
      run_rule(t, records_at, records, &m);
      return true;
    }
    if (format != 1 && format != 2) return false;
    const uint32_t covered = coverage_index(table_at(t, 2), glyph);
    if (covered == kMissing) return false;
    const bool classes = format == 2;
    const ConstByteView before_classes = classes && chain ? table_at(t, 4) : ConstByteView(), input_classes = classes ? table_at(t, chain ? 6 : 4) : ConstByteView(),
                        after_classes = classes && chain ? table_at(t, 8) : ConstByteView();
    const uint64_t sets_at = !classes ? 4 : chain ? 10 : 6;
    const uint32_t set_index = classes ? class_of(input_classes, glyph) : covered;
    if (set_index >= count_at(t, sets_at)) return false;
    const ConstByteView set = table_at(t, sets_at + 2 + uint64_t{set_index} * 2);
    const uint32_t rules = count_at(set, 0);
    for (uint32_t r = 0; r < rules; ++r) {
      const ConstByteView rule = table_at(set, 2 + uint64_t{r} * 2);
      const auto is = [&](ConstByteView kinds, uint64_t first) {
        return [&, kinds, first](uint32_t i, uint32_t g) { return u16_at(rule, first + uint64_t{i} * 2) == (classes ? class_of(kinds, g) : g); };
      };
      uint64_t pos = 0;
      const uint32_t before = chain ? count_at(rule, 0) : 0;
      if (chain) pos = 2 + uint64_t{before} * 2;
      const uint32_t count = count_at(rule, pos);
      uint32_t records = chain ? 0 : count_at(rule, 2);
      const uint64_t input_at = pos + (chain ? 2 : 4);   // (the first glyph is not written down)
      if (count == 0) continue;
      Match m;
      if (!match_input(count, [&](uint32_t i, uint32_t g) { return is(input_classes, input_at)(i - 1, g); }, &m)) continue;
      pos = input_at + (uint64_t{count} - 1) * 2;
      if (chain) {
        const uint32_t after = count_at(rule, pos);
        if (!match_before(before, is(before_classes, 2)) || !match_after(m.end(), after, is(after_classes, pos + 2))) continue;
        pos += 2 + uint64_t{after} * 2;
        records = count_at(rule, pos);
        pos += 2;
      }
      run_rule(rule, pos, records, &m);
      return true;
    }
    return false;
  }

  // Applies the lookups of a rule to the glyphs it was found to fit, which move when glyphs are joined or split on the way.
  void run_rule(ConstByteView t, uint64_t records_at, uint32_t records, Match* m) {
    int64_t end = m->end();
    for (uint32_t r = 0; r < records && ok; ++r) {
      const uint32_t which = u16_at(t, records_at + uint64_t{r} * 4), lookup = u16_at(t, records_at + uint64_t{r} * 4 + 2);
      if (lookup == kMissing) break;
      if (which >= m->count || m->positions[which] >= length()) continue;
      const int64_t before = length();
      at = m->positions[which];
      if (work <= 0) break;
      if (!recurse(lookup)) continue;
      int64_t delta = int64_t{length()} - before;
      if (delta == 0) continue;
      end += delta;
      if (end < int64_t{m->positions[which]}) {
        delta += int64_t{m->positions[which]} - end;
        end = m->positions[which];
      }
      int64_t follows = int64_t{which} + 1;
      if (delta > 0) {
        if (delta + m->count > int64_t{kMaxContext}) break;
        for (int64_t i = int64_t{m->count} - 1; i >= follows; --i) m->positions[i + delta] = m->positions[i];
      } else {
        delta = delta > follows - int64_t{m->count} ? delta : follows - int64_t{m->count};
        follows -= delta;
        for (int64_t i = follows; i < int64_t{m->count}; ++i) m->positions[i + delta] = m->positions[i];
      }
      follows += delta;
      m->count = static_cast<uint32_t>(int64_t{m->count} + delta);
      for (int64_t i = int64_t{which} + 1; i < follows; ++i) m->positions[i] = m->positions[i - 1] + 1;
      for (int64_t i = follows; i < int64_t{m->count}; ++i) m->positions[i] = static_cast<uint32_t>(int64_t{m->positions[i]} + delta);
    }
    at = static_cast<uint32_t>(end < int64_t{length()} ? end : int64_t{length()});
  }

  // ---- positions ----

  // The number in a font that varies: what a device table of the variation kind adds. (The other kinds are corrections for screens of few pixels, which are not used.)
  int32_t variation(ConstByteView device) const {
    if (u16_at(device, 4) != 0x8000 || font.variations_.empty()) return 0;
    const float delta = font.variations_.delta(count_at(device, 0), count_at(device, 2), font.at_);
    return static_cast<int32_t>(delta + (delta < 0 ? -0.5f : 0.5f));
  }
  static uint32_t value_size(uint32_t format) { return static_cast<uint32_t>(__builtin_popcount(format & 0xFF)) * 2; }
  // Adds a value record (its devices are counted from `base`) to a glyph.
  void add_value(ConstByteView base, uint64_t pos, uint32_t format, LayoutGlyph& g) const {
    if (format == 0 || u16_at(base, pos + value_size(format) - 2) == kMissing) return;
    int32_t numbers[4] = {};
    for (uint32_t i = 0; i < 4; ++i)
      if (format & (1u << i)) numbers[i] = s16_at(base, pos), pos += 2;
    for (uint32_t i = 0; i < 4; ++i)
      if (format & (16u << i)) numbers[i] += variation(table_at(base, pos)), pos += 2;
    g.x += numbers[0];
    g.y += numbers[1];
    g.advance += numbers[2];   // (text does not run from top to bottom: the fourth is not used)
  }
  struct Anchor {
    int32_t x = 0, y = 0;
  };
  Anchor anchor(ConstByteView t) const {
    Anchor a{s16_at(t, 2), s16_at(t, 4)};
    if (u16_at(t, 0) == 3) {
      a.x += variation(table_at(t, 6));
      a.y += variation(table_at(t, 8));
    }
    return a;
  }

  bool apply_position(uint32_t type, ConstByteView t) {
    switch (type) {
      case 1: return adjust(t);
      case 2: return kern(t);
      case 3: return connect(t);
      case 4: return mark_to_base(t);
      case 5: return mark_to_ligature(t);
      case 6: return mark_to_mark(t);
      case 7: return context(t, false);
      case 8: return context(t, true);
      default: return false;
    }
  }

  bool adjust(ConstByteView t) {
    const uint32_t index = coverage_index(table_at(t, 2), here().glyph), form = u16_at(t, 0), format = count_at(t, 4);
    if (index == kMissing || (form != 1 && form != 2) || (form == 2 && index >= count_at(t, 6))) return false;
    add_value(t, form == 1 ? 6 : 8 + uint64_t{index} * value_size(format), format, here());
    ++at;
    return true;
  }

  bool kern(ConstByteView t) {
    const uint32_t index = coverage_index(table_at(t, 2), here().glyph), form = u16_at(t, 0);
    if (index == kMissing) return false;
    uint32_t second = at;
    if (!next(&second, false, kWhatever)) return false;
    const uint32_t format1 = count_at(t, 4), format2 = count_at(t, 6), size1 = value_size(format1), size2 = value_size(format2), glyph = buffer[second].glyph;
    ConstByteView base;
    uint64_t values = 0;
    if (form == 1) {
      if (index >= count_at(t, 8)) return false;
      base = table_at(t, 10 + uint64_t{index} * 2);
      const uint64_t stride = 2 + size1 + size2;
      uint32_t low = 0, high = count_at(base, 0);
      const uint32_t count = high;
      while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        const bool before = u16_at(base, 2 + middle * stride) < glyph;
        low = before ? middle + 1 : low;
        high = before ? high : middle;
      }
      if (low == count || u16_at(base, 2 + low * stride) != glyph) return false;
      values = 4 + low * stride;
    } else if (form == 2) {
      const uint32_t class1 = class_of(table_at(t, 8), here().glyph), class2 = class_of(table_at(t, 10), glyph), classes2 = count_at(t, 14);
      if (class1 >= count_at(t, 12) || class2 >= classes2) return false;
      base = t;
      values = 16 + (uint64_t{class1} * classes2 + class2) * (size1 + size2);
    } else {
      return false;
    }
    add_value(base, values, format1, here());
    add_value(base, values + size1, format2, buffer[second]);
    at = second + (format2 != 0);
    return true;
  }

  // Letters written in one stroke: each begins where the one before it ends.
  bool connect(ConstByteView t) {
    const ConstByteView coverage = table_at(t, 2);
    const uint32_t count = count_at(t, 4), index = coverage_index(coverage, here().glyph);
    if (u16_at(t, 0) != 1 || index >= count) return false;
    const ConstByteView entry = table_at(t, 6 + uint64_t{index} * 4);
    uint32_t before = at;
    if (entry.empty() || !previous(&before, flags, false, kWhatever)) return false;
    const uint32_t before_index = coverage_index(coverage, buffer[before].glyph);
    const ConstByteView exit = before_index < count ? table_at(t, 8 + uint64_t{before_index} * 4) : ConstByteView();
    if (exit.empty()) return false;
    const Anchor out = anchor(exit), in = anchor(entry);
    LayoutGlyph &first = buffer[before], &second = here();
    if (right_to_left) {
      const int32_t d = out.x + first.x;
      first.advance -= d;
      first.x -= d;
      second.advance = in.x + second.x;
    } else {
      first.advance = out.x + first.x;
      const int32_t d = in.x + second.x;
      second.advance -= d;
      second.x -= d;
    }
    // Which of the two keeps its height is up to the lookup.
    const bool last_stays = (flags & kRightToLeft) != 0;
    const uint32_t child = last_stays ? before : at, parent = last_stays ? at : before;
    const int32_t rise = last_stays ? in.y - out.y : out.y - in.y;
    turn_chain(child, parent);
    LayoutGlyph& c = buffer[child];
    c.attachment = LayoutGlyph::kAttachedCursive;
    c.parent = static_cast<int32_t>(parent) - static_cast<int32_t>(child);
    c.y = rise;
    if (buffer[parent].parent == -c.parent) {
      buffer[parent].parent = 0;
      buffer[parent].y = 0;
    }
    ++at;
    return true;
  }
  // `index` is to hang on another glyph: what it hung on until now hangs on it instead.
  void turn_chain(uint32_t index, uint32_t new_parent) {
    LayoutGlyph carried = buffer[index];
    uint32_t child = index;
    for (uint32_t steps = 0; steps < length(); ++steps) {
      if (carried.parent == 0 || carried.attachment != LayoutGlyph::kAttachedCursive) return;
      if (child == index) buffer[child].parent = 0;
      const uint32_t parent = child + static_cast<uint32_t>(carried.parent);
      if (parent == new_parent || parent >= length()) return;
      const LayoutGlyph next_one = buffer[parent];
      buffer[parent].y = -carried.y;
      buffer[parent].parent = -carried.parent;
      buffer[parent].attachment = LayoutGlyph::kAttachedCursive;
      child = parent;
      carried = next_one;
    }
  }

  bool attach(ConstByteView marks, uint32_t mark_index, ConstByteView bases, uint32_t base_index, uint32_t classes, uint32_t base) {
    const uint32_t kind = u16_at(marks, 2 + uint64_t{mark_index} * 4);
    const ConstByteView mark_anchor = table_at(marks, 4 + uint64_t{mark_index} * 4);
    if (mark_index >= count_at(marks, 0) || base_index >= count_at(bases, 0) || kind >= classes) return false;
    const ConstByteView base_anchor = table_at(bases, 2 + (uint64_t{base_index} * classes + kind) * 2);
    if (base_anchor.empty() || mark_anchor.empty()) return false;   // (nothing for this kind of mark: another subtable may have it)
    const Anchor m = anchor(mark_anchor), b = anchor(base_anchor);
    LayoutGlyph& g = here();
    g.x = b.x - m.x;
    g.y = b.y - m.y;
    g.attachment = LayoutGlyph::kAttachedMark;
    g.parent = static_cast<int32_t>(base) - static_cast<int32_t>(at);
    ++at;
    return true;
  }

  bool mark_to_base(ConstByteView t) {
    const uint32_t mark_index = coverage_index(table_at(t, 2), here().glyph);
    if (u16_at(t, 0) != 1 || mark_index == kMissing) return false;
    const ConstByteView covered = table_at(t, 4);
    // Of a character that was split into several glyphs the marks stand on the first one, unless the font places them on another.
    const auto is_part = [&](uint32_t i) {
      const LayoutGlyph& g = buffer[i];
      if (!(g.marks & LayoutGlyph::kMultiplied) || g.component == 0 || i == 0) return false;
      const LayoutGlyph& p = buffer[i - 1];
      return !(p.is_mark() || !(p.marks & LayoutGlyph::kMultiplied) || p.ligature != g.ligature || g.component != p.component + 1);
    };
    uint32_t base = at;
    while (true) {
      if (!previous(&base, kIgnoreMarks, false, kWhatever)) return false;
      if (!is_part(base) || coverage_index(covered, buffer[base].glyph) != kMissing) break;
    }
    const uint32_t base_index = coverage_index(covered, buffer[base].glyph);
    return base_index != kMissing && attach(table_at(t, 8), mark_index, table_at(t, 10), base_index, count_at(t, 6), base);
  }

  bool mark_to_ligature(ConstByteView t) {
    const uint32_t mark_index = coverage_index(table_at(t, 2), here().glyph);
    if (u16_at(t, 0) != 1 || mark_index == kMissing) return false;
    uint32_t base = at;
    if (!previous(&base, kIgnoreMarks, false, kWhatever)) return false;
    const uint32_t index = coverage_index(table_at(t, 4), buffer[base].glyph);
    const ConstByteView all = table_at(t, 10);
    if (index >= count_at(all, 0)) return false;
    const ConstByteView ligature = table_at(all, 2 + uint64_t{index} * 2);
    const uint32_t parts = count_at(ligature, 0);
    if (parts == 0) return false;
    const LayoutGlyph &b = buffer[base], &g = here();
    const bool known = b.ligature && b.ligature == g.ligature && g.component;
    const uint32_t part = known && g.component < parts ? g.component - 1u : parts - 1;
    return attach(table_at(t, 8), mark_index, ligature, part, count_at(t, 6), base);
  }

  bool mark_to_mark(ConstByteView t) {
    const uint32_t mark_index = coverage_index(table_at(t, 2), here().glyph);
    if (u16_at(t, 0) != 1 || mark_index == kMissing) return false;
    uint32_t base = at;
    if (!previous(&base, static_cast<uint16_t>(flags & ~kIgnoreAny), false, kWhatever)) return false;
    const LayoutGlyph &b = buffer[base], &g = here();
    if (!b.is_mark()) return false;
    // Both on the same letter (or part of a ligature), or one of them a ligature of marks itself.
    const bool together = g.ligature == b.ligature ? g.ligature == 0 || g.component == b.component : (g.ligature != 0 && g.component == 0) || (b.ligature != 0 && b.component == 0);
    const uint32_t index = together ? coverage_index(table_at(t, 4), b.glyph) : kMissing;
    return index != kMissing && attach(table_at(t, 8), mark_index, table_at(t, 10), index, count_at(t, 6), base);
  }

  // ---- all of them ----

  void run(const Lookup& lookup) {
    load(lookup.index);
    mask = lookup.mask;
    value = lookup.value;
    skips = {lookup.skips_nonjoiners, lookup.skips_joiners};
    uint32_t type;
    const ConstByteView data = table_at(table_at(table(), 8), 2 + uint64_t{lookup.index} * 2);
    (void)subtable_of(data, 0, positions ? 9 : 7, &type);
    const auto starts = [&](const LayoutGlyph& g) { return (g.mask & mask) && may_have(lookup.digest, g.glyph) && sees(g); };
    if (!positions && type == 8) {
      for (uint32_t i = length(); i > 0 && ok && work > 0; --i) {
        at = i - 1;
        if (starts(buffer[at]) && apply(lookup.index)) --work;
      }
      return;
    }
    at = 0;
    while (at < length() && ok && work > 0) {
      const uint32_t was = at;
      if (starts(buffer[at]) && apply(lookup.index)) --work;
      else at = was + 1;
    }
  }
};

bool OpenTypeLayout::substitute(const Plan& plan, GlyphBuffer* buffer) const {
  Apply a(*this, *buffer, false, plan.right_to_left);
  for (const Lookup& lookup : plan.substitutions.view()) {
    if (buffer->empty()) break;
    a.run(lookup);
  }
  return a.ok;
}

bool OpenTypeLayout::position(const Plan& plan, GlyphBuffer* buffer) const {
  Apply a(*this, *buffer, true, plan.right_to_left);
  for (const Lookup& lookup : plan.positions.view()) {
    if (buffer->empty()) break;
    a.run(lookup);
  }
  return a.ok;
}

// ---- scripts ----------------------------------------------------------------------------------------------------------------------

namespace {

struct ScriptRange {
  uint32_t first, last;
  uint8_t script;
};
constexpr uint32_t kScripts[][3] = {
    {},   // all scripts use it
    {tag('l', 'a', 't', 'n')}, {tag('g', 'r', 'e', 'k')}, {tag('c', 'y', 'r', 'l')}, {tag('a', 'r', 'm', 'n')}, {tag('h', 'e', 'b', 'r')}, {tag('a', 'r', 'a', 'b')},
    {tag('s', 'y', 'r', 'c')}, {tag('t', 'h', 'a', 'a')}, {tag('n', 'k', 'o', ' ')},
    {tag('d', 'e', 'v', '3'), tag('d', 'e', 'v', '2'), tag('d', 'e', 'v', 'a')}, {tag('b', 'n', 'g', '3'), tag('b', 'n', 'g', '2'), tag('b', 'e', 'n', 'g')},
    {tag('g', 'u', 'r', '3'), tag('g', 'u', 'r', '2'), tag('g', 'u', 'r', 'u')}, {tag('g', 'j', 'r', '3'), tag('g', 'j', 'r', '2'), tag('g', 'u', 'j', 'r')},
    {tag('o', 'r', 'y', '3'), tag('o', 'r', 'y', '2'), tag('o', 'r', 'y', 'a')}, {tag('t', 'm', 'l', '3'), tag('t', 'm', 'l', '2'), tag('t', 'a', 'm', 'l')},
    {tag('t', 'e', 'l', '3'), tag('t', 'e', 'l', '2'), tag('t', 'e', 'l', 'u')}, {tag('k', 'n', 'd', '3'), tag('k', 'n', 'd', '2'), tag('k', 'n', 'd', 'a')},
    {tag('m', 'l', 'm', '3'), tag('m', 'l', 'm', '2'), tag('m', 'l', 'y', 'm')}, {tag('s', 'i', 'n', 'h')}, {tag('t', 'h', 'a', 'i')}, {tag('l', 'a', 'o', ' ')}, {tag('t', 'i', 'b', 't')},
    {tag('m', 'y', 'm', '2'), tag('m', 'y', 'm', 'r')}, {tag('g', 'e', 'o', 'r')}, {tag('h', 'a', 'n', 'g')}, {tag('e', 't', 'h', 'i')}, {tag('c', 'h', 'e', 'r')}, {tag('c', 'a', 'n', 's')},
    {tag('k', 'h', 'm', 'r')}, {tag('m', 'o', 'n', 'g')}, {tag('k', 'a', 'n', 'a')}, {tag('b', 'o', 'p', 'o')}, {tag('h', 'a', 'n', 'i')},
};
constexpr ScriptRange kRanges[] = {
    {0x41, 0x5A, 1}, {0x61, 0x7A, 1}, {0xAA, 0xAA, 1}, {0xBA, 0xBA, 1}, {0xC0, 0xD6, 1}, {0xD8, 0xF6, 1}, {0xF8, 0x2B8, 1}, {0x2E0, 0x2E4, 1}, {0x370, 0x373, 2}, {0x375, 0x377, 2},
    {0x37A, 0x37D, 2}, {0x37F, 0x37F, 2}, {0x384, 0x384, 2}, {0x386, 0x386, 2}, {0x388, 0x3E1, 2}, {0x3F0, 0x3FF, 2}, {0x400, 0x484, 3}, {0x487, 0x52F, 3}, {0x531, 0x58F, 4},
    {0x591, 0x5F4, 5}, {0x600, 0x604, 6}, {0x606, 0x60B, 6}, {0x60D, 0x61A, 6}, {0x61C, 0x61E, 6}, {0x620, 0x63F, 6}, {0x641, 0x64A, 6}, {0x656, 0x66F, 6}, {0x671, 0x6DC, 6},
    {0x6DE, 0x6FF, 6}, {0x700, 0x74F, 7}, {0x750, 0x77F, 6}, {0x780, 0x7B1, 8}, {0x7C0, 0x7FF, 9}, {0x860, 0x86A, 7}, {0x870, 0x8E1, 6}, {0x8E3, 0x8FF, 6}, {0x900, 0x950, 10},
    {0x955, 0x963, 10}, {0x966, 0x97F, 10}, {0x980, 0x9FE, 11}, {0xA01, 0xA76, 12}, {0xA81, 0xAFF, 13}, {0xB01, 0xB77, 14}, {0xB82, 0xBFA, 15}, {0xC00, 0xC7F, 16}, {0xC80, 0xCF3, 17},
    {0xD00, 0xD7F, 18}, {0xD81, 0xDF4, 19}, {0xE01, 0xE3A, 20}, {0xE40, 0xE5B, 20}, {0xE81, 0xEDF, 21}, {0xF00, 0xFD4, 22}, {0x1000, 0x109F, 23}, {0x10A0, 0x10FA, 24}, {0x10FC, 0x10FF, 24},
    {0x1100, 0x11FF, 25}, {0x1200, 0x139F, 26}, {0x13A0, 0x13FD, 27}, {0x1400, 0x167F, 28}, {0x1780, 0x17F9, 29}, {0x1800, 0x1801, 30}, {0x1804, 0x1804, 30}, {0x1806, 0x18AA, 30},
    {0x1C80, 0x1C8A, 3}, {0x1C90, 0x1CBF, 24}, {0x1D00, 0x1D25, 1}, {0x1D26, 0x1D2A, 2}, {0x1D2B, 0x1D2B, 3}, {0x1D2C, 0x1D5C, 1}, {0x1D62, 0x1D65, 1}, {0x1D6B, 0x1D77, 1},
    {0x1D79, 0x1DBE, 1}, {0x1E00, 0x1EFF, 1}, {0x1F00, 0x1FFE, 2}, {0x2071, 0x2071, 1}, {0x207F, 0x207F, 1}, {0x2090, 0x209C, 1}, {0x2126, 0x2126, 2}, {0x212A, 0x212B, 1},
    {0x2160, 0x2188, 1}, {0x2C60, 0x2C7F, 1}, {0x2D00, 0x2D2D, 24}, {0x2D80, 0x2DDE, 26}, {0x2DE0, 0x2DFF, 3}, {0x2E80, 0x2FD5, 33}, {0x3005, 0x3005, 33}, {0x3007, 0x3007, 33},
    {0x3021, 0x3029, 33}, {0x3038, 0x303B, 33}, {0x3041, 0x3096, 31}, {0x309D, 0x309F, 31}, {0x30A1, 0x30FA, 31}, {0x30FD, 0x30FF, 31}, {0x3105, 0x312F, 32}, {0x3131, 0x318E, 25},
    {0x31A0, 0x31BF, 32}, {0x31F0, 0x31FF, 31}, {0x3400, 0x4DBF, 33}, {0x4E00, 0x9FFF, 33}, {0xA640, 0xA69F, 3}, {0xA722, 0xA787, 1}, {0xA78B, 0xA7FF, 1}, {0xA8E0, 0xA8FF, 10},
    {0xA960, 0xA97C, 25}, {0xA9E0, 0xA9FE, 23}, {0xAA60, 0xAA7F, 23}, {0xAB01, 0xAB2E, 26}, {0xAB30, 0xAB5A, 1}, {0xAB5C, 0xAB64, 1}, {0xAB70, 0xABBF, 27}, {0xAC00, 0xD7FB, 25},
    {0xF900, 0xFAD9, 33}, {0xFB00, 0xFB06, 1}, {0xFB13, 0xFB17, 4}, {0xFB1D, 0xFB4F, 5}, {0xFB50, 0xFD3D, 6}, {0xFD50, 0xFDFF, 6}, {0xFE2E, 0xFE2F, 3}, {0xFE70, 0xFEFC, 6},
    {0xFF21, 0xFF3A, 1}, {0xFF41, 0xFF5A, 1}, {0xFF66, 0xFF6F, 31}, {0xFF71, 0xFF9D, 31}, {0xFFA0, 0xFFDC, 25}, {0x1B000, 0x1B16F, 31}, {0x1EE00, 0x1EEF1, 6}, {0x20000, 0x323AF, 33},
};

}  // namespace

ArrayView<const uint32_t> script_tags_of(uint32_t cp) {
  uint32_t low = 0, high = sizeof(kRanges) / sizeof(kRanges[0]);
  const uint32_t count = high;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const bool before = kRanges[middle].last < cp;
    low = before ? middle + 1 : low;
    high = before ? high : middle;
  }
  const uint32_t script = low < count && kRanges[low].first <= cp ? kRanges[low].script : 0;
  const ArrayView<const uint32_t> tags(kScripts[script]);
  uint32_t used = 0;
  while (used < 3 && tags[used] != 0) ++used;
  return tags.first(used);
}

}  // namespace font
