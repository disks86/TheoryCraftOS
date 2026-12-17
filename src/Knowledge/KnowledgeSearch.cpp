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

#include "Knowledge/KnowledgeSearch.hpp"
#include "Dom/Entities.hpp"
#include "Knowledge/SearchText.hpp"
#include "Math/FloatMath.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/Move.hpp"

namespace knowledge {

namespace {

using Postings = XapianIndex::Postings;
constexpr uint32_t kMaxTerms = 64;             // that one unfinished word may stand for
constexpr uint32_t kMaxScannedTitles = 200000;  // in an archive without an index of its titles
constexpr uint32_t kPollEvery = 1024;

constexpr bool blank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }

// The documents with one word of the query, whichever of its terms they have it as.
class WordDocuments {
 public:
  explicit WordDocuments(allocators::IAllocator& allocator) : allocator_(allocator), lists_(allocator) {}

  [[nodiscard]] bool add(XapianIndex& index, StringView term) {
    UniquePointer<Postings> list = UniquePointer<Postings>::make(allocator_, allocator_);
    if (!list) [[unlikely]] return false;
    if (!list->open(index, term)) return true;      // nobody has it
    frequency_ += list->frequency();
    return lists_.push_back(util::move(list));
  }
  // How many documents have the word (at most: one that has two of its terms is counted twice).
  uint64_t frequency() const { return frequency_; }
  bool empty() const { return lists_.count() == 0; }
  // The first document that is not before `wanted`; 0 if there is none.
  uint32_t from(uint32_t wanted) {
    uint32_t first = UINT32_MAX;
    for (const UniquePointer<Postings>& list : lists_) {
      list->skip_to(wanted);
      if (!list->at_end() && list->document() < first) first = list->document();
    }
    return first == UINT32_MAX ? 0 : first;
  }
  // How often the word is in the document that from() gave.
  uint32_t count_in(uint32_t document) const {
    uint32_t count = 0;
    for (const UniquePointer<Postings>& list : lists_)
      if (!list->at_end() && list->document() == document) count += list->count();
    return count;
  }

 private:
  allocators::IAllocator& allocator_;
  List<UniquePointer<Postings>> lists_;
  uint64_t frequency_ = 0;
};

// How much a word tells: rare ones more (the weight BM25 gives a term, as Xapian computes it).
double word_weight(double documents, double with_it, double k1) {
  const double n = with_it < documents ? with_it : documents;
  double weight = (documents - n + 0.5) / (n + 0.5);
  if (weight < 2) weight = weight * 0.5 + 1;
  return fmath::ln(weight) * (k1 + 1);
}

struct Found {
  uint32_t document = 0;
  double score = 0;
};

// The best so far: a heap with the worst on top.
class BestFound {
 public:
  BestFound(allocators::IAllocator& allocator, uint32_t limit) : items_(allocator), limit_(limit) {}

  [[nodiscard]] bool add(const Found& found) {
    if (items_.count() < limit_) {
      if (!items_.push_back(found)) [[unlikely]] return false;
      for (uint64_t i = items_.count() - 1; i > 0 && worse(items_[i], items_[(i - 1) / 2]); i = (i - 1) / 2) exchange(i, (i - 1) / 2);
      return true;
    }
    if (limit_ == 0 || !worse(items_[0], found)) return true;
    items_[0] = found;
    for (uint64_t i = 0;;) {
      uint64_t smallest = i;
      for (uint64_t child = 2 * i + 1; child <= 2 * i + 2 && child < items_.count(); ++child) smallest = worse(items_[child], items_[smallest]) ? child : smallest;
      if (smallest == i) return true;
      exchange(i, smallest);
      i = smallest;
    }
  }
  ArrayView<const Found> items() const { return items_.view(); }
  // The best first. Nothing can be added any more.
  void sort() {
    proofing::sort_in_place(items_.view(), [](const Found& a, const Found& b) { return worse(b, a); });
  }

 private:
  static bool worse(const Found& a, const Found& b) { return a.score != b.score ? a.score < b.score : a.document > b.document; }
  void exchange(uint64_t a, uint64_t b) {
    const Found kept = items_[a];
    items_[a] = items_[b];
    items_[b] = kept;
  }
  List<Found> items_;
  const uint32_t limit_;
};

struct Ranking {
  double k1 = 1, length_share = 0.5;      // how much repeats of a word count, and how much the length of a text
  double average_length = 1;
};

enum class Match : uint8_t { Every, Any };
constexpr Match kMatches[] = {Match::Every, Match::Any};

using QueryWords = List<UniquePointer<WordDocuments>>;

// Goes through the documents with every (or any) word and keeps the best. False if it was stopped or memory ran out.
bool rank(XapianIndex& index, allocators::IAllocator& allocator, ArrayView<const UniquePointer<WordDocuments>> words, ArrayView<const double> weights, const Ranking& ranking, Match match, Stop stop,
          BestFound* best, uint64_t* matches) {
  Postings lengths(allocator);
  const bool has_lengths = lengths.open_lengths(index);
  uint32_t polled = 0;
  for (uint32_t wanted = 1; wanted != 0;) {
    if (++polled % kPollEvery == 0 && stop()) return false;
    uint32_t at = 0;
    if (match == Match::Every) {
      at = wanted;
      for (const UniquePointer<WordDocuments>& word : words) {
        const uint32_t next = word->from(at);
        if (next == 0) return true;
        at = next;
      }
      if (at != wanted) {      // some words are further on: look at the first ones again from there
        wanted = at;
        bool all = true;
        for (const UniquePointer<WordDocuments>& word : words) all = all && word->from(at) == at;
        if (!all) continue;
      }
    } else {
      at = UINT32_MAX;
      for (const UniquePointer<WordDocuments>& word : words) {
        const uint32_t next = word->from(wanted);
        if (next != 0 && next < at) at = next;
      }
      if (at == UINT32_MAX) return true;
    }
    double length = ranking.average_length;
    if (has_lengths) {
      lengths.skip_to(at);
      if (!lengths.at_end() && lengths.document() == at) length = lengths.count();
    }
    const double relative = length / ranking.average_length, normal = relative > 0.5 ? relative : 0.5;
    const double share = ranking.k1 * (normal * ranking.length_share + (1 - ranking.length_share));
    double score = 0;
    for (uint64_t i = 0; i < words.size(); ++i) {
      const double count = words[i]->count_in(at);
      if (count > 0) score += weights[i] * count / (share + count);
    }
    ++*matches;
    if (!best->add({at, score})) [[unlikely]] return false;
    wanted = at == UINT32_MAX ? 0 : at + 1;
  }
  return true;
}

// One search: the query cut up, and what it finds.
class Search {
 public:
  Search(ArrayView<const SharedPointer<Book>> books, allocators::IAllocator& allocator, uint32_t limit, Stop stop, List<Hit>* hits)
      : books_(books), allocator_(allocator), folded_(allocator), words_(allocator), phrases_(allocator), limit_(limit), stop_(stop), hits_(hits) {}

  [[nodiscard]] bool prepare(StringView query) {
    String plain(allocator_);
    if (!take_phrases(query, allocator_, &phrases_, &plain)) [[unlikely]] return false;
    if (!fold_text(plain.view().trimmed(), &folded_) || !split_words(folded_, allocator_, &words_)) [[unlikely]] return false;
    while (words_.count() > kMaxQueryWords) (void)words_.remove_at(words_.count() - 1);
    // (a blank behind the last word says that it is complete)
    open_end_ = !plain.empty() && plain.view().back() != ' ';
    return true;
  }
  [[nodiscard]] bool titles();
  [[nodiscard]] bool texts(SearchOutcome* outcome);
  void sort() {
    proofing::sort_in_place(hits_->view(), [](const Hit& a, const Hit& b) {
      if (a.kind != b.kind) return a.kind < b.kind;
      if (a.score != b.score) return a.score > b.score;
      if (a.title.size() != b.title.size()) return a.title.size() < b.title.size();
      const int order = a.title.view().compare(b.title);
      return order != 0 ? order < 0 : (a.book != b.book ? a.book < b.book : a.page < b.page);
    });
  }

 private:
  // A page is listed once, under the better of its titles. `from_text`: the page has the words, whatever its title says.
  [[nodiscard]] bool add(uint32_t book, ZimEntry* entry, double score, bool from_text);
  [[nodiscard]] bool title_words(XapianIndex& index, StringView word, bool unfinished, WordDocuments* out);
  [[nodiscard]] bool indexed_titles(uint32_t book, XapianIndex& index);
  [[nodiscard]] bool listed_titles(uint32_t book, StringView start);
  [[nodiscard]] bool scanned_titles(uint32_t book);
  [[nodiscard]] bool text_word(Book& book, StringView word, WordDocuments* out);
  // Whether the words in quotation marks are in the title or the text of a page.
  [[nodiscard]] bool has_phrases(Book& book, const ZimEntry& entry, StringView folded_title, bool* has);
  // The entry of a document of an index. False for one the archive does not have.
  bool entry_of(uint32_t book, XapianIndex& index, uint32_t document, ZimEntry* out);

  ArrayView<const SharedPointer<Book>> books_;
  allocators::IAllocator& allocator_;
  String folded_;
  List<String> words_;
  List<String> phrases_;
  uint64_t checked_ = 0;         // pages that add() listed, or found listed
  bool open_end_ = false;
  const uint32_t limit_;
  Stop stop_;
  List<Hit>* hits_;
};

bool Search::add(uint32_t book, ZimEntry* entry, double score, bool from_text) {
  Hit hit(allocator_);
  hit.book = book, hit.score = score;
  // (some titles have line ends in them)
  for (const char c : entry->title.view().trimmed()) {
    const bool gap = blank(c);
    if ((!gap || !hit.title.view().ends_with(' ')) && !hit.title.push_back(gap ? ' ' : c)) [[unlikely]] return false;
  }
  if (books_[book]->archive().resolve(entry) != ZimResult::Ok) return true;      // (a damaged entry is not shown)
  hit.page = entry->index;
  if (!hit.path.assign(entry->path)) [[unlikely]] return false;
  String folded(allocator_);
  if (!fold_text(hit.title.view().trimmed(), &folded)) [[unlikely]] return false;
  if (from_text) hit.kind = HitKind::Text;
  else if (folded == folded_) hit.kind = HitKind::ExactTitle;
  else hit.kind = folded.view().starts_with(folded_) ? HitKind::TitleStart : HitKind::TitleWords;
  if (hit.kind != HitKind::Text) hit.score = 0;      // (the shortest titles first: they are the closest)
  for (Hit& known : *hits_)
    if (known.book == book && known.page == hit.page) {
      ++checked_;
      if (hit.kind < known.kind || (hit.kind == known.kind && hit.kind != HitKind::Text && hit.title.size() < known.title.size())) known = util::move(hit);
      return true;
    }
  if (phrases_.count() > 0) {
    bool has = false;
    if (!has_phrases(*books_[book], *entry, folded, &has)) [[unlikely]] return false;
    if (!has) return true;
  }
  ++checked_;
  return hits_->push_back(util::move(hit));
}

bool Search::has_phrases(Book& book, const ZimEntry& entry, StringView folded_title, bool* has) {
  constexpr uint64_t kMaxPageBytes = 8u << 20;
  ZimArchive& archive = book.archive();
  // The words with a blank between them, whatever is between them in the text.
  const auto spell_out = [this](StringView folded, String* line) {
    List<String> words(allocator_);
    if (!split_words(folded, allocator_, &words) || !line->assign(" ")) [[unlikely]] return false;
    for (const String& word : words)
      if (!line->append(word) || !line->push_back(' ')) [[unlikely]] return false;
    return true;
  };
  String title(allocator_), line(allocator_);
  bool read = false;
  if (!spell_out(folded_title, &title)) [[unlikely]] return false;
  *has = false;
  for (const String& phrase : phrases_) {
    if (title.view().contains(phrase.view())) continue;
    if (!read) {
      read = true;
      const StringView type = archive.mime_type(entry);
      const bool html = type.starts_with("text/html") || type.starts_with("application/xhtml");
      ByteBuffer bytes(allocator_);
      String text(allocator_), folded(allocator_);
      if ((!html && !type.starts_with("text/plain")) || archive.read(entry, kMaxPageBytes, &bytes) != ZimResult::Ok) return true;      // (not a page that can be looked into)
      const StringView all(bytes.view());
      if ((html && !page_text(all, kMaxPageBytes, &text)) || !fold_text(html ? text.view() : all, &folded) || !spell_out(folded, &line)) [[unlikely]] return false;
    }
    if (!line.view().contains(phrase.view())) return true;
  }
  *has = true;
  return true;
}

bool Search::entry_of(uint32_t book, XapianIndex& index, uint32_t document, ZimEntry* out) {
  String path(allocator_);
  if (!index.document(document, &path)) return false;
  ZimArchive& archive = books_[book]->archive();
  // "C/Aspirin"; old archives have "/A/Aspirin" too.
  StringView p = path;
  if (p.starts_with('/')) p = p.without_prefix(1);
  return p.size() > 2 && p[1] == '/' && archive.find(p[0], p.without_prefix(2), out) == ZimResult::Ok;
}

// ---- titles ---

bool Search::title_words(XapianIndex& index, StringView word, bool unfinished, WordDocuments* out) {
  if (!unfinished) {
    if (!out->add(index, word)) [[unlikely]] return false;
    if (!out->empty()) return true;
    String stem(allocator_), term(allocator_);      // another form of the word
    return stem_english(word, &stem) && term.push_back('Z') && term.append(stem) && out->add(index, term);
  }
  // The terms that begin with it, the most frequent ones.
  struct Term {
    explicit Term(allocators::IAllocator& a) : text(a) {}
    String text;
    uint32_t frequency = 0;
  };
  List<Term> terms(allocator_);
  bool memory = true;
  uint32_t seen = 0;
  const bool sound = index.each_term(word, [&](StringView text, uint32_t frequency) {
    if (!text.starts_with(word) || (++seen % kPollEvery == 0 && stop_())) return false;
    uint64_t place = terms.count();
    while (place > 0 && terms[place - 1].frequency < frequency) --place;
    if (place >= kMaxTerms) return true;
    Term term(allocator_);
    term.frequency = frequency;
    memory = term.text.assign(text) && terms.insert(place, util::move(term));
    if (terms.count() > kMaxTerms) (void)terms.remove_at(kMaxTerms);
    return memory;
  });
  (void)sound;      // (a damaged index gives what it can)
  for (const Term& term : terms)
    if (!out->add(index, term.text)) [[unlikely]] return false;
  return memory;
}

bool Search::indexed_titles(uint32_t book, XapianIndex& index) {
  QueryWords words(allocator_);
  List<double> weights(allocator_);
  for (const String& word : words_) {
    UniquePointer<WordDocuments> documents = UniquePointer<WordDocuments>::make(allocator_, allocator_);
    if (!documents || !title_words(index, word, open_end_ && &word == &words_[words_.count() - 1], documents.get())) [[unlikely]] return false;
    if (documents->empty()) return true;
    if (!weights.push_back(word_weight(index.documents(), static_cast<double>(documents->frequency()), 0.001)) || !words.push_back(util::move(documents))) [[unlikely]] return false;
  }
  Ranking ranking;
  ranking.k1 = 0.001, ranking.length_share = 1;      // a word that is twice in a title means nothing; a short title does
  if (index.average_length() > 0) ranking.average_length = index.average_length();
  BestFound best(allocator_, kMaxTitleHits);
  uint64_t matches = 0;
  if (words.count() == 0) return true;
  if (!rank(index, allocator_, words.view(), weights.view(), ranking, Match::Every, stop_, &best, &matches)) return false;
  ZimEntry entry(allocator_);
  for (const Found& found : best.items())
    if (entry_of(book, index, found.document, &entry) && !add(book, &entry, found.score, false)) [[unlikely]] return false;
  return true;
}

// The titles that begin with a text, from the archive's own list.
bool Search::listed_titles(uint32_t book, StringView start) {
  ZimArchive& archive = books_[book]->archive();
  uint32_t place = 0;
  if (start.empty() || archive.title_place(start, &place) != ZimResult::Ok) return true;
  ZimEntry entry(allocator_);
  constexpr uint32_t kMost = 20;
  for (uint32_t i = 0; i < kMost && place + i < archive.title_count(); ++i) {
    if (archive.by_title(place + i, &entry) != ZimResult::Ok || !entry.title.view().starts_with(start)) break;
    if (!add(book, &entry, 0, false)) [[unlikely]] return false;
  }
  return true;
}

// An archive without an index of its titles: all of them, one after the other.
bool Search::scanned_titles(uint32_t book) {
  ZimArchive& archive = books_[book]->archive();
  ZimEntry entry(allocator_);
  String folded(allocator_);
  uint32_t found = 0;
  for (uint32_t i = 0; i < archive.title_count() && i < kMaxScannedTitles && found < kMaxTitleHits; ++i) {
    if (i % 64 == 63 && stop_()) return false;
    if (archive.by_title(i, &entry) != ZimResult::Ok) continue;
    if (!fold_text(entry.title, &folded)) [[unlikely]] return false;
    bool all = words_.count() > 0;
    for (const String& word : words_) all = all && folded.view().contains(word.view());
    if (!all) continue;
    ++found;
    if (!add(book, &entry, 0, false)) [[unlikely]] return false;
  }
  return true;
}

bool Search::titles() {
  for (uint32_t i = 0; i < books_.size(); ++i) {
    if (stop_()) return false;
    Book& book = *books_[i];
    // The list is in the order of the bytes: try the ways a title may be written ("water cycle", "Water cycle", "Water Cycle").
    String first(allocator_), each(allocator_);
    bool start = true;
    const auto capital = [](char c) { return static_cast<uint8_t>(c - 'a') < 26 ? static_cast<char>(c - 32) : c; };
    for (const char c : folded_.view()) {
      if (!first.push_back(first.empty() ? capital(c) : c) || !each.push_back(start ? capital(c) : c)) [[unlikely]] return false;
      start = c == ' ' || c == '-';
    }
    if (!listed_titles(i, folded_) || !listed_titles(i, first) || (each != first.view() && !listed_titles(i, each))) return false;
    if (!(book.title_index() ? indexed_titles(i, *book.title_index()) : scanned_titles(i))) return false;
  }
  // (several libraries together may have more than are wanted: the best stay)
  sort();
  while (hits_->count() > kMaxTitleHits) (void)hits_->remove_at(hits_->count() - 1);
  return true;
}

// ---- texts ---

bool Search::text_word(Book& book, StringView word, WordDocuments* out) {
  XapianIndex& index = *book.text_index();
  if (book.stemming() != Stemming::None) {
    String stem(allocator_);
    if (!stem_word(book.stemming(), word, &stem) || !out->add(index, stem)) [[unlikely]] return false;
    // (English has been the same since indexes were first made. Where another one's writer had other rules, the word is looked for as below.)
    if (book.stemming() == Stemming::English || !out->empty()) return true;
  }
  // The index has the stems of a language whose rules are not known here. Most stems are what is left when an ending is cut off: every beginning of the
  // word that is in the index and has more than half of it counts.
  if (!out->add(index, word)) [[unlikely]] return false;
  const uint64_t shortest = word.size() / 2 + 1 > 3 ? word.size() / 2 + 1 : 3;
  for (uint64_t length = word.size() - 1; length >= shortest && length < word.size(); --length)
    if ((static_cast<uint8_t>(word[length]) & 0xC0) != 0x80 && !out->add(index, word.first(length))) [[unlikely]] return false;
  return true;
}

bool Search::texts(SearchOutcome* outcome) {
  struct Part {
    uint32_t book = 0;
    uint32_t present = 0;      // a bit for each word it has
    bool every = true;         // it has all of them somewhere
  };
  static_assert(kMaxQueryWords <= 32, "one bit each");
  List<Part> parts(allocator_);
  List<double> with_word(allocator_), weights(allocator_);
  if (!with_word.resize(words_.count())) [[unlikely]] return false;
  double documents = 0, lengths = 0;
  for (uint32_t b = 0; b < books_.size(); ++b) {
    Book& book = *books_[b];
    if (!book.text_index()) continue;
    Part part;
    part.book = b;
    bool all_stopped = true;
    for (const String& word : words_) all_stopped = all_stopped && book.is_stop_word(word);
    for (uint64_t w = 0; w < words_.count(); ++w) {
      WordDocuments found(allocator_);
      const bool left_out = !all_stopped && book.is_stop_word(words_[w]);
      if (!left_out && !text_word(book, words_[w], &found)) [[unlikely]] return false;
      part.every = part.every && (left_out || !found.empty());
      with_word[w] += static_cast<double>(found.frequency());
      part.present |= uint32_t{!found.empty()} << w;
    }
    documents += book.text_index()->documents();
    lengths += book.text_index()->average_length() * book.text_index()->documents();
    if (!parts.push_back(part)) [[unlikely]] return false;
  }
  if (documents == 0 || words_.count() == 0) return true;
  for (const double n : with_word)
    if (!weights.push_back(word_weight(documents, n, 1))) [[unlikely]] return false;
  Ranking ranking;
  if (lengths > 0) ranking.average_length = lengths / documents;

  for (const Match match : kMatches) {
    if (match == Match::Any) {
      if (words_.count() < 2 || phrases_.count() > 0 || outcome->text_matches > 0 || hits_->count() > 0) break;
      outcome->some_words = true;
    }
    for (const Part& part : parts) {
      if (stop_()) return false;
      if (match == Match::Every && !part.every) continue;
      QueryWords words(allocator_);
      List<double> part_weights(allocator_);
      for (uint64_t w = 0; w < words_.count(); ++w) {
        if (!(part.present >> w & 1)) continue;      // (a stop word, or one this library does not have)
        UniquePointer<WordDocuments> found = UniquePointer<WordDocuments>::make(allocator_, allocator_);
        if (!found || !text_word(*books_[part.book], words_[w], found.get()) || !words.push_back(util::move(found)) || !part_weights.push_back(weights[w])) [[unlikely]] return false;
      }
      if (words.count() == 0) continue;
      const bool reading = phrases_.count() > 0;
      BestFound best(allocator_, reading ? kMaxPhrasePages : limit_);
      uint64_t matches = 0, listed = 0;
      XapianIndex& index = *books_[part.book]->text_index();
      if (!rank(index, allocator_, words.view(), part_weights.view(), ranking, match, stop_, &best, &matches)) return false;
      if (reading) {
        best.sort();
        outcome->more_unread |= matches > best.items().size();
      }
      ZimEntry entry(allocator_);
      for (const Found& found : best.items()) {
        if (reading) {
          if (stop_()) return false;
          if (listed == limit_) {
            outcome->more_unread = true;
            break;
          }
        }
        const uint64_t before = checked_;
        if (entry_of(part.book, index, found.document, &entry) && !add(part.book, &entry, found.score, true)) [[unlikely]] return false;
        listed += checked_ - before;
      }
      outcome->text_matches += reading ? listed : matches;
    }
  }
  if (outcome->text_matches == 0) outcome->some_words = false;
  return true;
}

}  // namespace

SearchOutcome search(ArrayView<const SharedPointer<Book>> books, allocators::IAllocator& allocator, StringView query, uint32_t limit, bool titles_only, Stop stop, List<Hit>* hits) {
  hits->clear();
  SearchOutcome outcome;
  Search search(books, allocator, limit, stop, hits);
  outcome.ended = search.prepare(query) && search.titles() && (titles_only || search.texts(&outcome));
  search.sort();
  while (hits->count() > limit) (void)hits->remove_at(hits->count() - 1);
  return outcome;
}

bool take_phrases(StringView query, allocators::IAllocator& allocator, List<String>* phrases, String* plain) {
  static constexpr StringView kMarks[] = {"\"", "\xE2\x80\x9C", "\xE2\x80\x9D", "\xE2\x80\x9E", "\xC2\xAB", "\xC2\xBB"};      // " “ ” „ « »
  plain->clear();
  String folded(allocator);
  List<String> words(allocator);
  uint64_t start = StringView::npos;      // in *plain, of the quotation
  const auto take = [&](bool open) {
    words.clear();
    if (!fold_text(plain->view().substr(start), &folded) || !split_words(folded, allocator, &words)) [[unlikely]] return false;
    if (words.count() == 0) return true;
    String phrase(allocator);
    for (const String& word : words)
      if (!phrase.push_back(' ') || !phrase.append(word)) [[unlikely]] return false;
    return (open || phrase.push_back(' ')) && phrases->push_back(util::move(phrase));
  };
  for (uint64_t at = 0; at < query.size();) {
    uint64_t mark = 0;
    for (const StringView m : kMarks) mark = query.substr(at).starts_with(m) ? m.size() : mark;
    if (mark == 0) {
      if (!plain->push_back(query[at++])) [[unlikely]] return false;
      continue;
    }
    at += mark;
    if (start != StringView::npos && !take(/*open=*/false)) [[unlikely]] return false;
    if (!plain->empty() && !plain->view().ends_with(' ') && !plain->push_back(' ')) [[unlikely]] return false;
    start = start == StringView::npos ? plain->size() : StringView::npos;
  }
  return start == StringView::npos || take(/*open=*/plain->view().empty() || plain->view().back() != ' ');
}

// ---- excerpts ---------------------------------------------------------------------------------------------------------------------------------------

namespace {

constexpr char lower(char c) { return static_cast<uint8_t>(c - 'A') < 26 ? static_cast<char>(c + 32) : c; }

uint64_t find_ignoring_case(StringView text, StringView wanted, uint64_t from) {
  for (uint64_t i = from; i + wanted.size() <= text.size(); ++i)
    if (lower(text[i]) == wanted[0] && text.substr(i, wanted.size()).equals_ignore_case(wanted)) return i;
  return StringView::npos;
}

// Tags inside a line of text: none of them separates words.
bool is_inline(StringView name) {
  static constexpr StringView kNames[] = {"a", "abbr", "b", "bdi", "cite", "code", "em", "font", "i", "mark", "q", "s", "small", "span", "strong", "sub", "sup", "tt", "u", "var", "wbr"};
  for (const StringView n : kNames)
    if (name.equals_ignore_case(n)) return true;
  return false;
}

}  // namespace

bool page_text(StringView html, uint64_t limit, String* out) {
  out->clear();
  // The part that is the article, when the page marks it: not the menus around it.
  uint64_t at = 0;
  static constexpr StringView kMarks[] = {"<main", "<article", "<body"};
  for (const StringView mark : kMarks) {
    const uint64_t place = find_ignoring_case(html, mark, 0);
    if (place == StringView::npos) continue;
    at = place;
    break;
  }
  bool gap = false;
  String character(out->allocator());
  while (at < html.size() && out->size() < limit) {
    const char c = html[at];
    if (c == '<') {
      if (html.substr(at).starts_with("<!--")) {
        const uint64_t end = html.find("-->", at + 4);
        at = end == StringView::npos ? html.size() : end + 3;
        continue;
      }
      uint64_t name = at + 1;
      const bool closing = name < html.size() && html[name] == '/';
      name += closing;
      uint64_t end = name;
      while (end < html.size() && static_cast<uint8_t>(lower(html[end]) - 'a') < 26) ++end;
      if (end > name || (name < html.size() && html[name] == '!')) {
        const StringView tag = html.substr(name, end - name);
        gap = gap || !is_inline(tag);
        uint64_t behind = html.find('>', end);
        behind = behind == StringView::npos ? html.size() : behind + 1;
        static constexpr StringView kLeftOut[] = {"script", "style", "template", "noscript", "svg", "nav", "select"};
        for (const StringView skipped : kLeftOut) {
          if (closing || !tag.equals_ignore_case(skipped)) continue;
          String closer(out->allocator());
          if (!closer.append("</") || !closer.append(skipped)) [[unlikely]] return false;
          const uint64_t there = find_ignoring_case(html, closer, behind);
          const uint64_t over = there == StringView::npos ? StringView::npos : html.find('>', there);
          behind = over == StringView::npos ? html.size() : over + 1;
        }
        at = behind;
        continue;
      }
    }
    if (blank(c)) {
      gap = true;
      ++at;
      continue;
    }
    character.clear();
    if (c == '&') {
      at += dom::decode_reference(html, at, false, &character);
      if (character == "\xC2\xA0") {      // a blank that does not break the line
        gap = true;
        continue;
      }
    } else {
      if (!character.push_back(c)) [[unlikely]] return false;
      ++at;
    }
    if (gap && !out->empty() && !out->push_back(' ')) [[unlikely]] return false;
    gap = false;
    if (!out->append(character)) [[unlikely]] return false;
  }
  return true;
}

bool make_excerpt(Book& book, uint32_t page, StringView query, uint32_t max_characters, String* out) {
  constexpr uint64_t kMaxPageBytes = 4u << 20, kMaxTextBytes = 256u << 10;
  constexpr uint32_t kMaxPlaces = 256;
  out->clear();
  allocators::IAllocator& allocator = out->allocator();
  ZimArchive& archive = book.archive();
  ZimEntry entry(allocator);
  ByteBuffer html(allocator);
  if (archive.entry(page, &entry) != ZimResult::Ok || archive.resolve(&entry) != ZimResult::Ok) return true;
  const StringView type = archive.mime_type(entry);
  if (!type.starts_with("text/html") && !type.starts_with("application/xhtml")) return true;
  if (archive.read(entry, kMaxPageBytes, &html) != ZimResult::Ok) return true;
  String text(allocator), folded(allocator), stem(allocator), plain(allocator);
  List<String> wanted(allocator), phrases(allocator);
  if (!take_phrases(query, allocator, &phrases, &plain)) [[unlikely]] return false;
  const Stemming stemming = book.stemming();
  if (!page_text(StringView(html.view()), kMaxTextBytes, &text) || !fold_text(query, &folded) || !split_words(folded, allocator, &wanted)) [[unlikely]] return false;
  for (String& word : wanted)
    if (!stem_word(stemming, word, &stem) || !word.assign(stem)) [[unlikely]] return false;
  // Where words of the query are, and then the stretch that has the most different ones.
  struct Place {
    uint64_t at = 0;
    uint64_t word = 0;
    uint64_t number = 0;      // which word of the page it is
  };
  List<Place> places(allocator);
  List<String> parts(allocator);
  const StringView t = text;
  uint64_t number = 0;
  for (uint64_t start = 0; start < t.size() && places.count() < kMaxPlaces;) {
    const uint64_t blank_at = t.find(' ', start), end = blank_at == StringView::npos ? t.size() : blank_at;
    parts.clear();
    if (!fold_text(t.substr(start, end - start), &folded) || !split_words(folded, allocator, &parts)) [[unlikely]] return false;
    for (const String& part : parts) {
      if (!stem_word(stemming, part, &stem)) [[unlikely]] return false;
      ++number;
      for (uint64_t w = 0; w < wanted.count(); ++w) {
        const bool same = stemming != Stemming::None ? stem == wanted[w] : stem.view().starts_with(wanted[w].view());
        if (same && !places.push_back({start, w, number})) [[unlikely]] return false;
      }
    }
    start = end + 1;
  }
  uint64_t best = 0, most = 0;
  for (uint64_t i = 0; i < places.count(); ++i) {
    uint64_t seen = 0;
    for (uint64_t k = i; k < places.count() && places[k].at < places[i].at + max_characters * 3 / 4; ++k) seen |= uint64_t{1} << (places[k].word & 63);
    uint64_t different = static_cast<uint64_t>(__builtin_popcountll(seen));
    if (phrases.count() > 0) {      // where the words are one behind the other counts most
      uint64_t run = 1;
      while (i + run < places.count() && places[i + run].number == places[i].number + run && places[i + run].word == places[i].word + run) ++run;
      different += run * kMaxQueryWords;
    }
    if (different > most) most = different, best = places[i].at;
  }
  // Some words before it, then as much as fits; cut between words.
  uint64_t from = best > max_characters / 4 ? best - max_characters / 4 : 0;
  while (from > 0 && from < best && t[from - 1] != ' ') ++from;
  uint64_t to = t.size() - from > max_characters ? from + max_characters : t.size();
  if (to < t.size()) {
    const uint64_t whole = to;
    while (to > from && t[to] != ' ') --to;
    if (to == from) {      // one long word: at least between characters
      to = whole;
      while (to > from && (static_cast<uint8_t>(t[to]) & 0xC0) == 0x80) --to;
    }
  }
  constexpr StringView kMore = "\xE2\x80\xA6";
  return (from == 0 || out->append(kMore)) && out->append(t.substr(from, to - from)) && (to == t.size() || out->append(kMore));
}

}  // namespace knowledge
