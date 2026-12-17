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

#include "Knowledge/DrugLabels.hpp"
#include "Knowledge/ArchivePages.hpp"
#include "Media/Zstd.hpp"
#include "ObjectContainer/List.hpp"
#include "Proofing/Sort.hpp"

namespace knowledge {

using ai::Value;

namespace {

bool is_digit(char c) { return static_cast<uint8_t>(c - '0') < 10; }
bool is_upper(char c) { return static_cast<uint8_t>(c - 'A') < 26; }
bool is_lower(char c) { return static_cast<uint8_t>(c - 'a') < 26; }
char lower(char c) { return static_cast<char>(c + (is_upper(c) << 5)); }
char upper(char c) { return static_cast<char>(c - (is_lower(c) << 5)); }

}  // namespace

// ---- the file -------------------------------------------------------------------------------------------------------------------------------------------------

LabelFileReader::Result LabelFileReader::object(StringView text) {
  if (keeping_ == Keeping::Record) {
    if (!informed_) return Result::NotLabels;
    ++records_;
    if (only_count_) return Result::Ok;
  }
  const Value value = ai::parse_json(allocator_, text);
  if (!value.is_object()) return Result::NotLabels;
  if (keeping_ == Keeping::Record) {
    return sink_.on_record(value);
  }
  LabelFileInfo info(allocator_);
  const Value& counts = value.get("results");
  const int64_t first = counts.get("skip").as_int(-1), limit = counts.get("limit").as_int(-1), total = counts.get("total").as_int(-1);
  if (first < 0 || limit < 0 || total < 0 || !value.get("last_updated").is_text()) return Result::NotLabels;
  if (!info.date.assign(value.get("last_updated").as_text())) [[unlikely]] return Result::OutOfMemory;
  info.first = static_cast<uint64_t>(first), info.limit = static_cast<uint64_t>(limit), info.total = static_cast<uint64_t>(total);
  informed_ = true;
  return sink_.on_info(info);
}

LabelFileReader::Result LabelFileReader::feed(ConstByteView bytes) {
  const StringView text(bytes);
  uint64_t start = 0;                    // where what is kept begins in this piece
  uint64_t text_start = 0;               // and the text on the first level
  for (uint64_t i = 0; i < text.size() && result_ == Result::Ok; ++i) {
    const char c = text[i];
    if (in_text_) {
      if (escaped_) escaped_ = false;
      else if (c == '\\') escaped_ = true;
      else if (c == '"') {
        in_text_ = false;
        if (depth_ == 1 && (key_.size() > 64 || !key_.append(text.substr(text_start, i - text_start)))) result_ = Result::NotLabels;
      }
      continue;
    }
    switch (c) {
      case '"':
        in_text_ = true;
        if (depth_ == 1) key_.clear(), text_start = i + 1;
        break;
      case '{':
      case '[':
        if (ended_ || (depth_ == 0 && c != '{')) result_ = Result::NotLabels;
        ++depth_;
        if (depth_ == 2 && key_ == "results" && c == '[') in_records_ = true;
        else if (c == '{' && (depth_ == 2 ? key_ == "meta" : depth_ == 3 && in_records_)) keeping_ = depth_ == 2 ? Keeping::Info : Keeping::Record, start = i, kept_.clear();
        break;
      case '}':
      case ']':
        if (depth_ == 0) {
          result_ = Result::NotLabels;
          break;
        }
        --depth_;
        if (keeping_ != Keeping::Nothing && depth_ == (keeping_ == Keeping::Info ? 1u : 2u)) {
          const StringView rest = text.substr(start, i + 1 - start);
          if (kept_.empty()) result_ = object(rest);
          else result_ = kept_.append(rest) ? object(kept_) : Result::OutOfMemory;
          keeping_ = Keeping::Nothing;
          kept_.clear();
        } else if (depth_ == 1 && in_records_) {
          in_records_ = false;
        }
        ended_ = ended_ || depth_ == 0;
        break;
      default:
        break;
    }
  }
  if (result_ != Result::Ok) return result_;
  if (in_text_ && depth_ == 1 && (key_.size() > 64 || !key_.append(text.substr(text_start)))) return result_ = Result::NotLabels;
  if (keeping_ != Keeping::Nothing) {
    if (kept_.size() + text.size() > kMaxRecord) return result_ = Result::NotLabels;
    if (!kept_.append(text.substr(start))) [[unlikely]] return result_ = Result::OutOfMemory;
  }
  return Result::Ok;
}

// ---- the page --------------------------------------------------------------------------------------------------------------------------------------------------

namespace {

// Where a part of a label can be inside of another one.
enum Parents : uint16_t {
  kWarnings = 1,
  kPrecautions = 2,
  kPopulations = 4,
  kPharmacology = 8,
  kNonclinical = 16,
  kAbuse = 32,
  kSupply = 64,
  kPregnancy = 128,
  kWarningsAndCautions = 256,
  kPatients = 512,
};
struct Kind {
  StringView field, title;
  StringView begins[3];        // how its text begins, if not with the title
  uint16_t inside = 0;         // Parents
  uint16_t as_parent = 0;      // which of those it is
  bool sentence = false;       // the beginning is part of what it says: "Do not use if ..."
};

// In the order in which they are shown: what someone has to know first is first.
constexpr Kind kKinds[] = {
    {"boxed_warning", "Boxed warning", {"warning", "warnings"}},
    {"active_ingredient", "Active ingredient", {"active ingredients", "drug facts"}},
    {"purpose", "Purpose", {"purposes"}},
    {"indications_and_usage", "What it is used for", {"indications and usage", "indications & usage", "uses"}},
    {"contraindications", "Who must not use it", {"contraindications"}},
    {"warnings", "Warnings", {"warning"}, 0, kWarnings},
    {"warnings_and_cautions", "Warnings and precautions", {}, 0, kWarningsAndCautions},
    {"do_not_use", "Do not use", {"do not use if you"}, kWarnings, 0, true},
    {"ask_doctor", "Ask a doctor before use", {"ask a doctor before use if", "ask a doctor before use if you have"}, kWarnings, 0, true},
    {"ask_doctor_or_pharmacist", "Ask a doctor or pharmacist before use", {"ask a doctor or pharmacist before use if", "ask a doctor or pharmacist before use if you are"}, kWarnings, 0, true},
    {"when_using", "When using this product", {}, kWarnings, 0, true},
    {"stop_use", "Stop use and ask a doctor", {"stop use and ask a doctor if"}, kWarnings, 0, true},
    {"pregnancy_or_breast_feeding", "If pregnant or breast-feeding", {"if pregnant or breastfeeding"}, kWarnings, 0, true},
    {"keep_out_of_reach_of_children", "Keep out of reach of children", {"keep out of the reach of children"}, kWarnings, 0, true},
    {"user_safety_warnings", "Safety warnings", {}, kWarnings},
    {"dosage_and_administration", "How to use it", {"dosage and administration", "dosage & administration", "directions"}},
    {"dosage_forms_and_strengths", "Forms and strengths", {"dosage forms and strengths", "dosage forms & strengths"}},
    {"precautions", "Precautions", {}, 0, kPrecautions},
    {"general_precautions", "General precautions", {"general"}, kPrecautions},
    {"adverse_reactions", "Side effects", {"adverse reactions"}},
    {"drug_interactions", "Interactions with other medicines", {"drug interactions"}, kPrecautions},
    {"drug_and_or_laboratory_test_interactions", "Interactions with laboratory tests", {"drug/laboratory test interactions", "drug & or laboratory test interactions", "drug-laboratory test interactions"}, kPrecautions},
    {"laboratory_tests", "Laboratory tests", {}, kPrecautions},
    {"use_in_specific_populations", "Use in specific groups of people", {"use in specific populations"}, 0, kPopulations},
    {"pregnancy", "Pregnancy", {}, kPopulations | kPrecautions | kWarnings | kWarningsAndCautions, kPregnancy},
    {"teratogenic_effects", "Effects on the unborn child", {"teratogenic effects"}, kPregnancy | kPopulations | kPrecautions},
    {"nonteratogenic_effects", "Other effects on the unborn child", {"nonteratogenic effects", "non-teratogenic effects"}, kPregnancy | kPopulations | kPrecautions},
    {"risks", "Risks", {"risk summary"}, kPregnancy | kPopulations},
    {"labor_and_delivery", "Birth and breast-feeding", {"labor and delivery", "lactation"}, kPopulations | kPrecautions},
    {"nursing_mothers", "Nursing mothers", {"lactation"}, kPopulations | kPrecautions},
    {"pediatric_use", "Children", {"pediatric use"}, kPopulations | kPrecautions},
    {"geriatric_use", "Older people", {"geriatric use"}, kPopulations | kPrecautions},
    {"drug_abuse_and_dependence", "Abuse and dependence", {"drug abuse and dependence"}, 0, kAbuse},
    {"controlled_substance", "Controlled substance", {}, kAbuse},
    {"abuse", "Abuse", {}, kAbuse},
    {"dependence", "Dependence", {}, kAbuse},
    {"overdosage", "Overdose", {"overdosage"}},
    {"information_for_patients", "Advice for patients", {"patient counseling information", "information for patients"}, kPrecautions, kPatients},
    {"spl_patient_package_insert", "Leaflet for patients", {"patient information"}, kPatients},
    {"patient_medication_information", "Information for patients", {"patient information"}, kPatients},
    {"spl_medguide", "Medication guide", {"spl medguide"}, kPatients},
    {"instructions_for_use", "Instructions for use", {}, kPatients},
    {"description", "Description", {}},
    {"clinical_pharmacology", "Clinical pharmacology", {}, 0, kPharmacology},
    {"mechanism_of_action", "How it works", {"mechanism of action"}, kPharmacology},
    {"pharmacodynamics", "Pharmacodynamics", {}, kPharmacology},
    {"pharmacokinetics", "Pharmacokinetics", {}, kPharmacology},
    {"microbiology", "Microbiology", {}, kPharmacology},
    {"pharmacogenomics", "Pharmacogenomics", {}, kPharmacology},
    {"nonclinical_toxicology", "Nonclinical toxicology", {"non-clinical toxicology"}, 0, kNonclinical},
    {"carcinogenesis_and_mutagenesis_and_impairment_of_fertility", "Carcinogenesis, mutagenesis, impairment of fertility", {"carcinogenesis & mutagenesis & impairment of fertility", "carcinogenesis and mutagenesis and impairment of fertility"}, kNonclinical | kPrecautions},
    {"animal_pharmacology_and_or_toxicology", "Animal toxicology and pharmacology", {"animal toxicology and/or pharmacology", "animal pharmacology & or toxicology", "animal pharmacology and toxicology"}, kNonclinical},
    {"clinical_studies", "Clinical studies", {}},
    {"how_supplied", "How it is supplied", {"how supplied/storage and handling", "how supplied / storage and handling", "how supplied"}, 0, kSupply},
    {"storage_and_handling", "Storage", {"storage and handling", "other information"}, kSupply},
    {"safe_handling_warning", "Safe handling", {}, kWarnings | kSupply},
    {"disposal_and_waste_handling", "Disposal", {}, kSupply},
    {"inactive_ingredient", "Inactive ingredients", {"inactive ingredient"}},
    {"other_safety_information", "Other information", {}},
    {"questions", "Questions", {"questions or comments?", "questions?"}},
    {"references", "References", {}},
    {"recent_major_changes", "Recent major changes", {}},
    {"spl_unclassified_section", "More from the label", {}},
    {"package_label_principal_display_panel", "On the package", {"package label.principal display panel", "package label. principal display panel", "principal display panel"}},
    {"spl_product_data_elements", "Product data", {}},
};
constexpr uint32_t kKindCount = sizeof(kKinds) / sizeof(kKinds[0]);

// Like StringView::find, for long texts.
uint64_t find_text(StringView text, StringView needle, uint64_t from) {
  constexpr uint64_t kOnes = 0x0101010101010101;
  if (needle.empty() || needle.size() > text.size()) return StringView::npos;
  const uint64_t last = text.size() - needle.size();
  while (from <= last) {
    // (the kernel has no memchr) Eight bytes at a time: the highest bit of a byte of `zero` is set where the first letter is. Only the lowest such bit is exact.
    if (last - from >= 8) {
      uint64_t eight;
      __builtin_memcpy(&eight, text.data() + from, sizeof(eight));
      eight ^= kOnes * static_cast<uint8_t>(needle[0]);
      const uint64_t zero = (eight - kOnes) & ~eight & (kOnes << 7);
      if (!zero) {
        from += 8;
        continue;
      }
      from += static_cast<uint64_t>(__builtin_ctzll(zero)) / 8;
    } else if (text[from] != needle[0]) {
      ++from;
      continue;
    }
    if (__builtin_memcmp(text.data() + from, needle.data(), needle.size()) == 0) return from;
    ++from;
  }
  return StringView::npos;
}

bool begins(StringView text, StringView with) {
  return text.size() >= with.size() && text.first(with.size()).equals_ignore_case(with) && (text.size() == with.size() || !(is_lower(lower(text[with.size()])) || is_digit(text[with.size()])));
}
// How long the heading is a text begins with, and the number in front of it ("5.1").
uint64_t heading_of(StringView text, const Kind& kind, StringView* number) {
  *number = {};
  uint64_t at = 0;
  while (at < text.size() && at < 8 && (is_digit(text[at]) || (at > 0 && text[at] == '.'))) ++at;
  if (at > 0 && at < text.size() && text[at] == ' ') *number = text.first(at).ends_with('.') ? text.first(at - 1) : text.first(at), ++at;
  else at = 0;
  const StringView rest = text.substr(at);
  uint64_t longest = begins(rest, kind.title) ? kind.title.size() : 0;
  for (const StringView begin : kind.begins)
    if (!begin.empty() && begins(rest, begin) && begin.size() > longest) longest = begin.size();
  if (longest == 0) return *number = {}, 0;
  at += longest;
  while (at < text.size() && (text[at] == ' ' || text[at] == ':' || (text[at] == '.' && !kind.sentence))) ++at;
  return at;
}

// A bullet at this place: how many bytes it has.
uint32_t bullet_at(StringView text, uint64_t at) {
  static constexpr StringView kBullets[] = {"•", "■", "▪", "●", "◦", "□", "\xEF\x82\xB7"};
  if (static_cast<uint8_t>(text[at]) < 0xE2 || text.size() - at < 3) return 0;
  const StringView here = text.substr(at, 3);
  for (const StringView b : kBullets)
    if (here == b) return 3;
  return 0;
}

// Writes text as paragraphs and lists.
class TextWriter {
 public:
  TextWriter(String* html, String* words) : html_(*html), words_(*words) {}
  bool ok() const { return ok_; }
  void raw(StringView markup) { ok_ = ok_ && html_.append(markup); }
  void text(StringView t) {
    started_ = true;
    ok_ = ok_ && append_escaped(t, &html_) && words_.append(t) && words_.push_back(' ');
  }
  void close() {
    if (in_item_) raw("</li></ul>\n");
    else if (in_paragraph_) raw("</p>\n");
    in_item_ = in_paragraph_ = false;
  }
  // `section`: the number of the section the text is in ("5"): what begins with "5.1" gets a paragraph.
  void paragraphs(StringView t, StringView section, uint32_t* subsection) {
    constexpr uint64_t kLong = 600;
    if (const uint64_t dot = section.find('.'); dot != StringView::npos) section = section.first(dot);
    uint64_t start = 0;
    for (uint64_t i = 0; i < t.size(); ++i) {
      if (const uint32_t bullet = bullet_at(t, i)) {
        piece(t.substr(start, i - start));
        if (in_paragraph_) raw("</p>\n"), in_paragraph_ = false;
        raw(in_item_ ? "</li>\n<li>" : "<ul>\n<li>");
        in_item_ = true, started_ = false;
        i += bullet - 1;
        start = i + 1;
        continue;
      }
      if (t[i] != ' ') continue;
      const StringView next = t.substr(i + 1);
      if (!section.empty() && is_subsection(next, section, *subsection + 1)) {
        piece(t.substr(start, i - start));
        close();
        ++*subsection;
        start = i + 1 + next.find(' ');
        begin_paragraph();
        raw("<strong>");
        raw(t.substr(i + 1, start - i - 1));
        raw("</strong>");
        started_ = true;
      } else if (i - start > kLong && !in_item_ && i >= 2 && t[i - 1] == '.' && is_lower(t[i - 2]) && !next.empty() && is_upper(next[0])) {
        piece(t.substr(start, i - start));
        close();
        start = i + 1;
      }
    }
    piece(t.substr(start));
  }
  // Text that belongs to what is open, or to a new paragraph.
  void piece(StringView t) {
    t = t.trimmed();
    if (t.empty()) return;
    begin_paragraph();
    text(t);
  }
  void begin_paragraph() {
    if (in_item_ || in_paragraph_) return raw(started_ ? " " : "");
    raw("<p>");
    in_paragraph_ = true, started_ = false;
  }

 private:
  static bool is_subsection(StringView t, StringView section, uint32_t number) {
    if (!t.starts_with(section)) return false;
    t = t.without_prefix(section.size());
    if (!t.starts_with('.')) return false;
    uint64_t at = 1;
    uint32_t n = 0;
    while (at < t.size() && at < 4 && is_digit(t[at])) n = n * 10 + static_cast<uint32_t>(t[at++] - '0');
    return n == number && at + 1 < t.size() && t[at] == ' ' && is_upper(t[at + 1]);
  }
  String& html_;
  String& words_;
  bool in_paragraph_ = false, in_item_ = false, started_ = false, ok_ = true;      // (started: there is something in the paragraph or item)
};

// ---- tables

// What the tags of a label's table become; the others are left out, and what is between them stays.
struct TableTag {
  StringView name, html;
};
constexpr TableTag kTableTags[] = {{"table", "table"}, {"caption", "caption"}, {"thead", "thead"}, {"tbody", "tbody"}, {"tfoot", "tfoot"}, {"tr", "tr"}, {"td", "td"},
                                   {"th", "th"},       {"paragraph", "p"},     {"list", "ul"},     {"item", "li"},     {"sup", "sup"},     {"sub", "sub"}};

StringView attribute(StringView tag, StringView name) {
  for (uint64_t at = 0; (at = tag.find(name, at)) != StringView::npos; at += name.size()) {
    if (at == 0 || tag[at - 1] != ' ') continue;
    const StringView rest = tag.substr(at + name.size());
    if (!rest.starts_with("=\"")) continue;
    const uint64_t end = rest.find('"', 2);
    if (end != StringView::npos) return rest.substr(2, end - 2);
  }
  return {};
}
bool append_span(StringView tag, StringView name, String* html) {
  const StringView value = attribute(tag, name);
  if (value.empty() || value.size() > 3 || value == "1") return true;
  for (const char c : value)
    if (!is_digit(c)) return true;
  return html->push_back(' ') && html->append(name) && html->append("=\"") && html->append(value) && html->push_back('"');
}

bool append_table(StringView xml, String* html) {
  constexpr uint32_t kMaxOpen = 48;
  uint8_t open[kMaxOpen];
  uint32_t depth = 0;
  bool good = html->append("<div class=\"table\">");
  const auto close_to = [&](uint32_t wanted) {
    while (depth > wanted) --depth, good = good && html->append("</") && html->append(kTableTags[open[depth]].html) && html->push_back('>');
  };
  for (uint64_t at = 0; at < xml.size() && good;) {
    const uint64_t tag_at = xml.find('<', at);
    if (tag_at == StringView::npos) {
      good = html->append(xml.substr(at));      // (its references are HTML's as well)
      break;
    }
    good = html->append(xml.substr(at, tag_at - at));
    const uint64_t end = xml.find('>', tag_at);
    if (end == StringView::npos) break;
    at = end + 1;
    StringView tag = xml.substr(tag_at + 1, end - tag_at - 1);
    const bool closing = tag.starts_with('/'), alone = tag.ends_with('/');
    tag = tag.without_prefix(closing).without_suffix(alone && !closing);
    uint64_t length = 0;
    while (length < tag.size() && (is_lower(lower(tag[length])) || is_digit(tag[length]))) ++length;
    const StringView name = tag.first(length);
    if (name == "br") good = good && html->append("<br>");
    for (uint8_t k = 0; k < sizeof(kTableTags) / sizeof(kTableTags[0]); ++k) {
      if (name != kTableTags[k].name) continue;
      if (closing) {
        uint32_t d = depth;
        while (d > 0 && open[d - 1] != k) --d;
        if (d > 0) close_to(d - 1);
      } else if (depth < kMaxOpen) {
        good = good && html->push_back('<') && html->append(kTableTags[k].html) && append_span(tag, "colspan", html) && append_span(tag, "rowspan", html) && html->push_back('>');
        open[depth++] = k;
        if (alone) close_to(depth - 1);
      }
      break;
    }
  }
  close_to(0);
  return good && html->append("</div>\n");
}

// ---- names

// "IBUPROFEN TABLETS" as "Ibuprofen tablets", or "Ibuprofen Tablets"; a name with small letters in it stays.
bool append_name(StringView name, bool every_word, String* out) {
  bool shouted = name.size() > 3;
  for (const char c : name) shouted = shouted && !is_lower(c);
  bool start = true, first = true;
  for (const char c : name) {
    const char shown = !shouted ? c : start && (first || every_word) ? upper(c) : lower(c);
    if (!out->push_back(shown)) [[unlikely]] return false;
    start = c == ' ' || c == '-' || c == '/' || c == '(';
    first = first && !(is_upper(c) || is_lower(c));
  }
  return true;
}
// At most so many bytes, cut between words.
StringView cut(StringView text, uint64_t most) {
  if (text.size() <= most) return text;
  while (most > 0 && text[most] != ' ') --most;
  return text.first(most).trimmed();
}
// The product's name at the beginning of its data: "Aurum Metallicum Aurum Metallicum SUCROSE GOLD". It is there twice, or it ends where the capital letters of the ingredients begin.
StringView name_in_data(StringView data) {
  constexpr uint32_t kMaxWords = 12;
  data = data.trimmed();
  uint64_t ends[kMaxWords * 2];
  uint32_t words = 0;
  for (uint64_t at = 0; at < data.size() && words < kMaxWords * 2; ++words) {
    const uint64_t blank = data.find(' ', at);
    ends[words] = blank == StringView::npos ? data.size() : blank;
    at = ends[words] + 1;
  }
  for (uint32_t n = 1; n * 2 <= words; ++n)
    if (data.first(ends[n - 1]).equals_ignore_case(data.substr(ends[n - 1] + 1, ends[n * 2 - 1] - ends[n - 1] - 1))) return data.first(ends[n - 1]);
  const auto is_shouted = [&](uint32_t word) {
    const uint64_t start = word ? ends[word - 1] + 1 : 0;
    bool letters = false;
    for (uint64_t i = start; i < ends[word]; ++i) {
      if (is_lower(data[i])) return false;
      letters = letters || is_upper(data[i]);
    }
    return letters;
  };
  uint32_t n = words > kMaxWords ? kMaxWords : words;
  for (uint32_t w = 1; w < n; ++w)
    if (is_shouted(w) && !is_shouted(w - 1)) n = w;
  return n ? data.first(ends[n - 1]) : data;
}

StringView first_text(const Value& object, StringView field) {
  const Value& v = object.get(field);
  return (v.is_array() ? v.at(0) : v).as_text().trimmed();
}

// A row of the facts: the texts of an array, each once.
bool append_fact(StringView title, const Value& values, bool as_names, String* html, String* words) {
  constexpr uint64_t kMost = 24;
  if (first_text(values, "").empty() && values.at(0).as_text().trimmed().empty()) return true;
  bool good = html->append("<tr><th>") && html->append(title) && html->append("</th><td>");
  uint64_t shown = 0;
  for (uint64_t i = 0; i < values.size() && good; ++i) {
    const StringView text = values.at(i).as_text().trimmed();
    bool again = text.empty();
    for (uint64_t k = 0; k < i && !again && i < 200; ++k) again = values.at(k).as_text().trimmed() == text;
    if (again) continue;
    if (shown == kMost) {
      good = html->append(", …");
      break;
    }
    String name(html->allocator());
    good = (!as_names || append_name(text, true, &name)) && (shown++ == 0 || html->append(", ")) && append_escaped(as_names ? name.view() : text, html) && words->append(text) && words->push_back(' ');
  }
  return good && html->append("</td></tr>\n");
}

bool append_kind(StringView type, String* html) {
  if (type.empty()) return true;
  return html->append("<tr><th>Kind</th><td>") && (type == "HUMAN OTC DRUG" ? html->append("Sold without a prescription (OTC)") : type == "HUMAN PRESCRIPTION DRUG" ? html->append("Needs a prescription") : append_name(type, true, html)) &&
         html->append("</td></tr>\n");
}

bool append_date(StringView digits, String* out) {      // "20250815" as "2025-08-15"
  bool good = digits.size() == 8;
  for (const char c : digits) good = good && is_digit(c);
  return good ? out->append(digits.first(4)) && out->push_back('-') && out->append(digits.substr(4, 2)) && out->push_back('-') && out->append(digits.substr(6)) : append_escaped(digits, out);
}

// Writes the sections of a label.
class Sections {
 public:
  Sections(const Value& record, LabelPage& page) : record_(record), page_(page), texts_(page.html.allocator()), tables_(page.html.allocator()), writer_(&page.html, &page.words) {}

  bool write() {
    if (!collect() || !find_nested()) [[unlikely]] return false;
    // What is on the page, to go there.
    bool good = page_.html.append("<ul class=\"parts\">\n");
    for (uint32_t k = 0; k <= kKindCount && good; ++k)
      if (is_shown(k)) good = page_.html.append("<li><a href=\"#s") && page_.html.append_uint(k) && page_.html.append("\">") && page_.html.append(k < kKindCount ? kKinds[k].title : StringView("Other")) && page_.html.append("</a></li>\n");
    good = good && page_.html.append("</ul>\n");
    for (uint32_t k = 0; k <= kKindCount && good; ++k)
      if (is_shown(k)) good = section(k);
    return good && writer_.ok();
  }

 private:
  static constexpr uint32_t kNowhere = 0xFFFFFFFFu;
  struct Text {
    StringView text, field;
    uint32_t kind = 0;                 // kKindCount: one this does not know
    uint32_t parent = kNowhere;        // the text it is part of
    uint64_t at = 0;                   // where in it
    bool begun = false;                // shown there
  };
  bool collect() {
    for (uint32_t k = 0; k <= kKindCount; ++k) {
      const uint64_t members = k < kKindCount ? 1 : record_.size();
      for (uint64_t m = 0; m < members; ++m) {
        const StringView field = k < kKindCount ? kKinds[k].field : record_.key_at(m);
        if (k == kKindCount && (field == "openfda" || field.ends_with("_table") || is_known(field))) continue;
        const Value& values = record_.get(field);
        if (!values.is_array()) continue;
        for (uint64_t i = 0; i < values.size(); ++i) {
          Text t;
          t.text = values.at(i).as_text().trimmed(), t.field = field, t.kind = k;
          if (!t.text.empty() && !texts_.push_back(t)) [[unlikely]] return false;
        }
      }
    }
    return true;
  }
  static bool is_known(StringView field) {
    for (const Kind& k : kKinds)
      if (k.field == field) return true;
    return false;
  }
  // Most parts are in the file twice: by themselves, and in the larger one they are a part of. They are shown there.
  bool find_nested() {
    for (uint32_t i = 0; i < texts_.count(); ++i) {
      Text& t = texts_[i];
      if (t.kind == kKindCount || kKinds[t.kind].inside == 0) continue;
      for (uint32_t p = 0; p < texts_.count() && t.parent == kNowhere; ++p) {
        const Text& parent = texts_[p];
        if (p == i || parent.kind == kKindCount || !(kKinds[parent.kind].as_parent & kKinds[t.kind].inside) || parent.text.size() <= t.text.size()) continue;
        for (uint64_t at = 0; (at = find_text(parent.text, t.text, at)) != StringView::npos; ++at) {
          bool taken = false;
          for (uint32_t other = 0; other < i; ++other) taken = taken || (texts_[other].parent == p && texts_[other].at == at);
          if (taken) continue;
          t.parent = p, t.at = at;
          break;
        }
      }
    }
    return true;
  }
  bool is_shown(uint32_t kind) const {
    for (const Text& t : texts_)
      if (t.kind == kind && t.parent == kNowhere) return true;
    return false;
  }
  bool section(uint32_t kind) {
    const bool known = kind < kKindCount;
    StringView before;
    bool good = true, first = true;
    for (uint32_t i = 0; i < texts_.count() && good; ++i) {
      const Text& t = texts_[i];
      if (t.kind != kind || t.parent != kNowhere) continue;
      StringView number;
      const uint64_t skip = known ? heading_of(t.text, kKinds[kind], &number) : 0;
      if (first) good = page_.html.append("<h2 id=\"s") && page_.html.append_uint(kind) && page_.html.append("\">") && (number.empty() || (page_.html.append(number) && page_.html.push_back(' '))) && page_.html.append(known ? kKinds[kind].title : StringView("Other")) && page_.html.append("</h2>\n");
      first = false;
      body(i, known && kKinds[kind].sentence ? 0 : skip, number);
      writer_.close();
      good = good && tables_of(t.field);
      for (const Text& c : texts_)
        if (good && is_inside(c, i)) good = tables_of(c.field);
    }
    return good;
  }
  bool is_inside(const Text& t, uint32_t parent) const {
    uint32_t p = t.parent;
    for (uint32_t steps = 0; p != kNowhere && p != parent && steps < 8; ++steps) p = texts_[p].parent;
    return p == parent;
  }
  // A text with the parts of it that have names.
  void body(uint32_t which, uint64_t from, StringView number) {
    const StringView text = texts_[which].text;
    uint32_t subsection = 0;
    for (uint64_t at = from;;) {
      // the next part
      uint32_t next = kNowhere;
      uint64_t next_at = text.size();
      for (uint32_t i = 0; i < texts_.count(); ++i) {
        const Text& t = texts_[i];
        if (t.parent == which && !t.begun && t.at >= at && (next == kNowhere || t.at < next_at || (t.at == next_at && t.text.size() > texts_[next].text.size()))) next = i, next_at = t.at;
      }
      writer_.paragraphs(text.substr(at, next_at - at), number, &subsection);
      if (next == kNowhere) return;
      texts_[next].begun = true;
      at = next_at + part(next);
      StringView own;
      if (const Text& t = texts_[next]; heading_of(t.text, kKinds[t.kind], &own) && own.find('.') != StringView::npos && !number.empty()) {
        // (the ones after it go on counting from there)
        uint32_t n = 0;
        for (const char c : own.substr(own.find('.') + 1)) n = is_digit(c) ? n * 10 + static_cast<uint32_t>(c - '0') : n;
        subsection = n;
      }
    }
  }
  // Shows the beginning of a part inside of another one; gives back how much of its text that was.
  uint64_t part(uint32_t which) {
    const Text& t = texts_[which];
    const Kind& kind = kKinds[t.kind];
    StringView number;
    uint64_t skip = heading_of(t.text, kind, &number);
    writer_.close();
    if (kind.sentence) {
      StringView again;
      if (skip == 0) return 0;
      uint64_t repeated = heading_of(t.text.substr(skip), kind, &again);      // ("Stop use Stop use if ...")
      repeated = repeated >= skip ? skip : 0;
      writer_.begin_paragraph();
      writer_.raw("<strong>");
      writer_.text(t.text.first(skip).trimmed());
      writer_.raw("</strong>");
      return skip + repeated;
    }
    writer_.raw("<h3>");
    if (!number.empty()) writer_.raw(number), writer_.raw(" ");
    writer_.raw(kind.title);
    writer_.raw("</h3>\n");
    return skip;
  }
  // The tables of a field, the ones that were not shown yet.
  bool tables_of(StringView field) {
    String name(page_.html.allocator());
    if (!name.assign(field) || !name.append("_table")) [[unlikely]] return false;
    const Value& values = record_.get(name);
    for (uint64_t i = 0; i < values.size() && values.is_array(); ++i) {
      const StringView xml = values.at(i).as_text();
      const uint64_t hash = media::xxh64(xml.bytes());
      bool shown = xml.empty();
      for (const uint64_t h : tables_) shown = shown || h == hash;
      if (shown) continue;
      if (!tables_.push_back(hash) || !append_table(xml, &page_.html)) [[unlikely]] return false;
    }
    return true;
  }

  const Value& record_;
  LabelPage& page_;
  List<Text> texts_;
  List<uint64_t> tables_;
  TextWriter writer_;
};

}  // namespace

StringView label_styles() {
  return "body{font-family:sans-serif;line-height:1.5;margin:1em auto;padding:0 1em;max-width:60em;color:#222;background:#fff}\n"
         "h1{font-size:1.6em;margin:.4em 0 .2em}\nh2{font-size:1.25em;margin:1.4em 0 .4em;padding-top:.3em;border-top:1px solid #ccc}\nh3{font-size:1.05em;margin:1em 0 .3em}\n"
         "a{color:#0b57a4}\n.maker{margin:0 0 1em;color:#555}\n.notice{background:#fff4d6;border:1px solid #e0c060;padding:.6em 1em;margin:1em 0}\n"
         "table{border-collapse:collapse;margin:.6em 0}\nth,td{border:1px solid #bbb;padding:.25em .6em;text-align:left;vertical-align:top}\n.facts th{width:12em;background:#f2f4f7}\n"
         ".table{overflow-x:auto}\n.table p{margin:0}\n.parts{columns:2;font-size:.95em}\n.letters a{display:inline-block;min-width:1.4em;padding:.3em .5em;margin:.15em;border:1px solid #bbb;text-align:center;text-decoration:none}\n"
         "@media (prefers-color-scheme:dark){body{color:#ddd;background:#1c1d1f}a{color:#8ab8f0}h2{border-color:#444}.maker{color:#aaa}.notice{background:#3a3216;border-color:#7a6a2a}"
         "th,td{border-color:#555}.facts th{background:#282a2e}.letters a{border-color:#555}}\n";
}

bool begin_label_page(StringView title, StringView up, String* html) {
  return html->append("<!DOCTYPE html>\n<html lang=\"en\"><head><meta charset=\"utf-8\"><title>") && append_escaped(title, html) && html->append("</title><link rel=\"stylesheet\" href=\"") && html->append(up) &&
         html->append("style.css\"></head><body>\n<p><a href=\"") && html->append(up) && html->append("index\">Drug labels</a></p>\n");
}
bool end_label_page(String* html) { return html->append("</body></html>\n"); }

bool append_label_notice(String* html) {
  return html->append("<p class=\"notice\">This is what the manufacturer filed with the U.S. Food and Drug Administration (FDA). It does not replace the advice of a doctor or pharmacist, and the label may have changed since. "
                      "In an emergency, call your local emergency number.</p>\n");
}

LabelResult make_label_page(const Value& record, StringView date, LabelPage* out) {
  String* const all[] = {&out->id, &out->name, &out->substance, &out->title, &out->html, &out->words};
  for (String* s : all) s->clear();
  const StringView id = record.get("set_id").as_text();
  if (id.empty() || id.size() > 64) return LabelResult::NoLabel;
  for (const char c : id) {
    if (!is_digit(c) && !is_lower(lower(c)) && c != '-') return LabelResult::NoLabel;
    if (!out->id.push_back(lower(c))) [[unlikely]] return LabelResult::OutOfMemory;
  }
  const Value& known = record.get("openfda");
  StringView name = first_text(known, "brand_name");
  const StringView substance = first_text(known, "generic_name"), maker = first_text(known, "manufacturer_name");
  if (name.empty()) name = substance;
  if (name.empty()) name = name_in_data(first_text(record, "spl_product_data_elements"));
  if (name.empty()) return LabelResult::NoLabel;
  bool good = append_name(cut(name, 120), true, &out->name) && append_name(cut(substance, 200), false, &out->substance) && out->title.append(out->name);
  if (good && !out->substance.empty() && out->substance.size() <= 80 && !out->substance.view().equals_ignore_case(out->name)) good = out->title.append(" (") && out->title.append(out->substance) && out->title.push_back(')');
  if (good && !maker.empty()) good = out->title.append(" – ") && out->title.append(cut(maker, 80));

  String& html = out->html;
  good = good && begin_label_page(out->title, "../", &html) && html.append("<h1>") && append_escaped(out->name, &html) && html.append("</h1>\n<p class=\"maker\">") && append_escaped(out->substance, &html) &&
         (out->substance.empty() || maker.empty() || html.append(" – ")) && append_escaped(maker, &html) && html.append("</p>\n") && append_label_notice(&html) && html.append("<table class=\"facts\">\n");
  String& words = out->words;
  good = good && append_fact("Names", known.get("brand_name"), true, &html, &words) && append_fact("Substances", known.get("substance_name"), true, &html, &words) &&
         append_fact("Manufacturer", known.get("manufacturer_name"), false, &html, &words) && append_kind(first_text(known, "product_type"), &html) && append_fact("Taken", known.get("route"), true, &html, &words) &&
         append_fact("Class", known.get("pharm_class_epc"), false, &html, &words) && append_fact("Product codes (NDC)", known.get("product_ndc"), false, &html, &words) &&
         append_fact("Application", known.get("application_number"), false, &html, &words);
  good = good && html.append("<tr><th>This label</th><td>Version ") && append_escaped(record.get("version").as_text(), &html) && html.append(" of ") && append_date(record.get("effective_time").as_text(), &html) && html.append("</td></tr>\n</table>\n");
  good = good && Sections(record, *out).write();
  good = good && html.append("<hr>\n<p>Source: openFDA, as of ") && append_escaped(date, &html) && html.append(". <a href=\"https://dailymed.nlm.nih.gov/dailymed/drugInfo.cfm?setid=") && html.append(out->id) &&
         html.append("\">The current label on the Internet (DailyMed)</a></p>\n") && end_label_page(&html);
  return good ? LabelResult::Ok : LabelResult::OutOfMemory;
}

}  // namespace knowledge
