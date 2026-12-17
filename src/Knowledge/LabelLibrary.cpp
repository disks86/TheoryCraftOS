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

#include "Knowledge/LabelLibrary.hpp"
#include "Knowledge/ArchivePages.hpp"
#include "Knowledge/SearchText.hpp"
#include "Media/Zstd.hpp"
#include "Proofing/Sort.hpp"

namespace knowledge {

using filesystem::Status;
using Result = LabelLibraryResult;

namespace {

enum Type : uint16_t { kHtml, kStyles, kText, kIndex, kListing };
constexpr StringView kTypes[] = {"text/html", "text/css", "text/plain;charset=utf-8", "application/octet-stream+xapian", "application/octet-stream+zimlisting"};
constexpr uint32_t kItemsPerPage = 200;
constexpr uint32_t kTitleTimes = 5;      // a word of the title counts as much as so many in the text

// Counts what goes through, to know where the second index begins.
class CountingOutput final : public IByteOutput {
 public:
  explicit CountingOutput(IByteOutput& out) : out_(out) {}
  Status append(ConstByteView bytes) override {
    count += bytes.size();
    return out_.append(bytes);
  }
  uint64_t count = 0;

 private:
  IByteOutput& out_;
};
// A part of a file.
class Slice final : public media::IByteSource {
 public:
  Slice(media::IByteSource& source, uint64_t start, uint64_t size) : source_(source), start_(start), size_(size) {}
  uint64_t size() const override { return size_; }
  uint64_t read(uint64_t offset, ByteView out) override { return offset < size_ ? source_.read(start_ + offset, out.at_most(size_ - offset)) : 0; }

 private:
  media::IByteSource& source_;
  uint64_t start_, size_;
};

char lower(char c) { return static_cast<char>(c + ((static_cast<uint8_t>(c - 'A') < 26) << 5)); }
int compare_names(StringView a, StringView b) {
  const uint64_t n = a.size() < b.size() ? a.size() : b.size();
  for (uint64_t i = 0; i < n; ++i) {
    const uint8_t x = static_cast<uint8_t>(lower(a[i])), y = static_cast<uint8_t>(lower(b[i]));
    if (x != y) return x < y ? -1 : 1;
  }
  return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}
// 0 to 25 for a letter, 26 for anything else.
uint32_t letter_of(StringView name) {
  const uint32_t l = name.empty() ? 26 : static_cast<uint8_t>(lower(name[0]) - 'a');
  return l < 26 ? l : 26;
}

}  // namespace

// ---- words ----------------------------------------------------------------------------------------------------------------------------------------------------

StringView WordIndexer::stop_words() {
  return "a\nan\nand\nare\nas\nat\nbe\nbeen\nbut\nby\nfor\nfrom\nhad\nhas\nhave\nif\nin\ninto\nis\nit\nits\nof\non\nor\nso\nsuch\nthan\nthat\nthe\ntheir\nthen\nthere\nthese\nthey\nthis\nthose\nto\nwas\nwere\nwhich\nwill\nwith\n";
}
namespace {
bool is_stop_word(StringView word) {
  for (StringView rest = WordIndexer::stop_words(), one; rest.next_token('\n', &one);)
    if (one == word) return true;
  return false;
}
}  // namespace

bool WordIndexer::learn(StringView word, Form form, uint64_t hash, Slot* slot) {
  Slot s;
  s.hash = hash, s.at = static_cast<uint32_t>(texts_.size()), s.length = static_cast<uint32_t>(word.size());
  words_.clear();
  if (!texts_.append(word.bytes()) || !fold_text(word, &folded_) || !split_words(folded_, allocator_, &words_)) [[unlikely]] return false;
  const auto put = [&](StringView term) {
    ++s.terms;
    return texts_.put8(static_cast<uint8_t>(term.size())) && texts_.append(term.bytes());
  };
  for (const String& w : words_) {
    if (w.size() > kMaxWordBytes || is_stop_word(w)) continue;
    stem_.clear();
    String stem(allocator_);
    if (!stem_english(w, &stem) || (form == Form::Title && (!put(w) || !stem_.push_back('Z'))) || !stem_.append(stem)) [[unlikely]] return false;
    if (stem.size() <= kMaxWordBytes && !put(stem_)) [[unlikely]] return false;
  }
  *slot = s;
  return true;
}

bool WordIndexer::add(StringView text, Form form, uint32_t times, XapianWriter* index) {
  constexpr uint32_t kSlots = 1u << 18, kMostUsed = kSlots / 2;
  if (slots_.count() == 0 && !slots_.resize(kSlots)) [[unlikely]] return false;
  for (StringView rest = text, word; rest.next_token(' ', &word);) {
    if (word.empty()) continue;
    if (used_ >= kMostUsed || texts_.size() > (64u << 20)) {      // (begins anew: the frequent ones are back soon)
      for (Slot& s : slots_) s = Slot();
      used_ = 0;
      texts_.clear();
    }
    const uint64_t hash = media::xxh64(word.bytes(), static_cast<uint64_t>(form)) | 1;
    uint64_t place = (hash >> 20) & (kSlots - 1);
    while (slots_[place].hash != 0 && (slots_[place].hash != hash || StringView(texts_.view().subview(slots_[place].at, slots_[place].length)) != word)) place = (place + 1) & (kSlots - 1);
    Slot& slot = slots_[place];
    if (slot.hash == 0) {
      if (!learn(word, form, hash, &slot)) [[unlikely]] return false;
      ++used_;
    }
    ConstByteView terms = texts_.view().subview(slot.at + slot.length);
    for (uint32_t i = 0; i < slot.terms; ++i) {
      const uint64_t length = terms[0];
      if (!index->add_term(StringView(terms.subview(1, length)), times)) [[unlikely]] return false;
      terms = terms.subview(1 + length);
    }
  }
  return true;
}

// ---- the library ----------------------------------------------------------------------------------------------------------------------------------------------

LabelLibrary::LabelLibrary(allocators::IAllocator& a, IByteOutput& archive, IByteOutput& scratch, IByteOutput& index, Stop stop)
    : allocator_(a), scratch_(scratch), index_(index), stop_(stop), archive_(a, archive), texts_(a, scratch), indexer_(a), page_(a), date_(a), labels_(a), names_(a), identity_(crypto::HashKind::Sha256) {}

Result LabelLibrary::check(Status status) {
  if (status == Status::Ok) return Result::Ok;
  status_ = status;
  return status == Status::OutOfMemory ? Result::OutOfMemory : Result::File;
}

Result LabelLibrary::begin() {
  return check(archive_.begin(kTypes));
}

class LabelLibrary::FileSink final : public media::ZipReader::ISink, public LabelFileReader::ISink {
 public:
  FileSink(LabelLibrary& library, Progress progress, uint64_t total) : library_(library), progress_(progress), total_(total), reader_(library.allocator_, *this) {}
  bool take(ConstByteView bytes) override {
    done_ += bytes.size();
    const bool good = reader_.feed(bytes) == LabelFileReader::Result::Ok;
    if (progress_.function) progress_.function(progress_.context, done_, total_);
    return good;
  }
  LabelFileReader::Result on_info(const LabelFileInfo& info) override {
    expected_ = info.limit < info.total - (info.first < info.total ? info.first : info.total) ? info.limit : info.total - (info.first < info.total ? info.first : info.total);
    return keep(library_.on_info(info));
  }
  LabelFileReader::Result on_record(const ai::Value& record) override { return keep(library_.stop_() ? Result::Stopped : library_.on_record(record)); }
  // `whole`: the archive's member came out with the right checksum.
  Result result(bool whole) const {
    if (result_ != Result::Ok) return result_;
    const LabelFileReader::Result r = reader_.finish();
    if (r == LabelFileReader::Result::OutOfMemory) return Result::OutOfMemory;
    return whole && r == LabelFileReader::Result::Ok && reader_.records() == expected_ ? Result::Ok : Result::Damaged;
  }

 private:
  LabelFileReader::Result keep(Result r) {
    result_ = r;
    return r == Result::Ok ? LabelFileReader::Result::Ok : LabelFileReader::Result::Stopped;
  }
  LabelLibrary& library_;
  Progress progress_;
  uint64_t done_ = 0, total_, expected_ = 0;
  LabelFileReader reader_;
  Result result_ = Result::Ok;
};

Result LabelLibrary::add_file(media::IZipSource& file, Progress progress) {
  media::ZipReader zip(allocator_, file);
  if (!zip.open() || zip.entries().size() != 1) return Result::Damaged;
  const media::ZipEntry& member = zip.entries()[0];
  FileSink sink(*this, progress, member.size);
  const bool whole = zip.extract_to(member, sink);
  return sink.result(whole);
}

Result LabelLibrary::on_info(const LabelFileInfo& info) {
  if (info.total == 0 || info.total > kMostRecords || info.date.empty()) return Result::Damaged;
  if (date_.empty()) {
    total_ = info.total;
    if (!date_.assign(info.date)) [[unlikely]] return Result::OutOfMemory;
  }
  return date_ == info.date.view() && total_ == info.total ? Result::Ok : Result::OtherSet;
}

Result LabelLibrary::add_page(StringView path, StringView title, StringView html, StringView words) {
  if (const Result r = check(archive_.add('C', path, title, kHtml, html.bytes(), ZimWriter::Listed::Yes)); r != Result::Ok) [[unlikely]] return r;
  String place(allocator_);
  if (!place.append("C/") || !place.append(path) || !indexer_.add(title, WordIndexer::Form::Text, kTitleTimes, &texts_) || !indexer_.add(words, WordIndexer::Form::Text, 1, &texts_)) [[unlikely]] return Result::OutOfMemory;
  return check(texts_.end_document(place));
}

Result LabelLibrary::on_record(const ai::Value& record) {
  ++found_;
  const LabelResult made = make_label_page(record, date_, &page_);
  if (made == LabelResult::NoLabel) return Result::Ok;
  Label l;
  l.text = names_.size(), l.title = static_cast<uint16_t>(page_.title.size()), l.substance = static_cast<uint16_t>(page_.substance.size()), l.id = static_cast<uint16_t>(page_.id.size());
  String path(allocator_);
  if (made != LabelResult::Ok || !names_.append(page_.title.view().bytes()) || !names_.append(page_.substance.view().bytes()) || !names_.append(page_.id.view().bytes()) || !labels_.push_back(l) || !path.append("label/") ||
      !path.append(page_.id)) [[unlikely]] return Result::OutOfMemory;
  identity_.update(page_.id.view().bytes());
  identity_.update(page_.html.view().bytes());
  return add_page(path, page_.title, page_.html, page_.words);
}

bool LabelLibrary::substance_path(StringView substance, String* out) const {
  // (readable, and with a number, since different names may look the same without their punctuation)
  String folded(allocator_);
  for (const char c : substance)
    if (!folded.push_back(lower(c))) [[unlikely]] return false;
  bool good = out->append("substance/"), dash = true;
  for (uint64_t i = 0; i < folded.size() && i < 60; ++i) {
    const char c = folded[i];
    const bool plain = static_cast<uint8_t>(c - 'a') < 26 || static_cast<uint8_t>(c - '0') < 10;
    if (plain) good = good && out->push_back(c);
    else if (!dash) good = good && out->push_back('-');
    dash = !plain;
  }
  static constexpr char kDigits[] = "0123456789abcdef";
  const uint32_t number = static_cast<uint32_t>(media::xxh64(folded.view().bytes()));
  good = good && (dash || out->push_back('-'));
  for (uint32_t i = 0; i < 8; ++i) good = good && out->push_back(kDigits[(number >> (28 - 4 * i)) & 15]);
  return good;
}

namespace {

// "Page 2 of 5", with the ways to the others. The first page has the plain path, the others a number behind it.
bool append_pager(StringView name, uint32_t page, uint32_t pages, String* html) {
  if (pages < 2) return true;
  const auto link = [&](uint32_t to, StringView text) {
    return html->append("<a href=\"") && html->append(name) && (to == 0 || (html->push_back('.') && html->append_uint(to + 1))) && html->append("\">") && html->append(text) && html->append("</a> ");
  };
  return html->append("<p>") && (page == 0 || link(page - 1, "Previous")) && html->append("Page ") && html->append_uint(page + 1) && html->append(" of ") && html->append_uint(pages) && html->push_back(' ') &&
         (page + 1 == pages || link(page + 1, "Next")) && html->append("</p>\n");
}
bool append_page_path(StringView path, uint32_t page, String* out) { return out->append(path) && (page == 0 || (out->push_back('.') && out->append_uint(page + 1))); }
StringView last_part(StringView path) {
  const uint64_t slash = path.rfind('/');
  return slash == StringView::npos ? path : path.substr(slash + 1);
}

}  // namespace

template <class Name, class Item>
Result LabelLibrary::add_alphabet(StringView folder, StringView heading, uint32_t count, Name&& name, Item&& item, String* letters) {
  for (uint32_t first = 0, end = 0; first < count; first = end) {
    const uint32_t letter = letter_of(name(first));
    while (end < count && letter_of(name(end)) == letter) ++end;
    const char shown[2] = {static_cast<char>(letter < 26 ? 'A' + letter : '#'), 0};
    String path(allocator_);
    bool good = path.append(folder) && path.push_back('/') && (letter < 26 ? path.push_back(static_cast<char>('a' + letter)) : path.append("other"));
    good = good && letters->append("<a href=\"") && letters->append(path) && letters->append("\">") && letters->append(StringView(shown, 1)) && letters->append("</a>\n");
    const uint32_t pages = (end - first + kItemsPerPage - 1) / kItemsPerPage;
    for (uint32_t page = 0; page < pages && good; ++page) {
      const uint32_t from = first + page * kItemsPerPage, to = end - from > kItemsPerPage ? from + kItemsPerPage : end;
      String title(allocator_), html(allocator_), place(allocator_);
      good = title.append(heading) && title.append(": ") && title.append(StringView(shown, 1)) && (page == 0 || (title.append(", page ") && title.append_uint(page + 1))) && begin_label_page(title, "../", &html) &&
             html.append("<h1>") && append_escaped(title, &html) && html.append("</h1>\n");
      if (page == 0 && pages > 1) {
        // Where the pages begin.
        good = good && html.append("<ul class=\"parts\">\n");
        for (uint32_t p = 0; p < pages && good; ++p)
          good = html.append("<li><a href=\"") && append_page_path(last_part(path), p, &html) && html.append("\">") && append_escaped(name(first + p * kItemsPerPage), &html) && html.append(" …</a></li>\n");
        good = good && html.append("</ul>\n");
      }
      good = good && append_pager(last_part(path), page, pages, &html) && html.append("<ul>\n");
      for (uint32_t i = from; i < to && good; ++i) good = html.append("<li>") && item(i, &html) && html.append("</li>\n");
      good = good && html.append("</ul>\n") && append_pager(last_part(path), page, pages, &html) && end_label_page(&html) && append_page_path(path, page, &place);
      if (!good) [[unlikely]] return Result::OutOfMemory;
      // (not in the index: a list of names is no answer)
      if (const Result r = check(archive_.add('C', place, title, kHtml, html.view().bytes())); r != Result::Ok) [[unlikely]] return r;
    }
    if (!good) [[unlikely]] return Result::OutOfMemory;
  }
  return Result::Ok;
}

Result LabelLibrary::add_lists() {
  proofing::sort_in_place(labels_.view(), [this](const Label& a, const Label& b) {
    int way = compare_names(substance_of(a), substance_of(b));
    if (way == 0) way = compare_names(title_of(a), title_of(b));
    return way != 0 ? way < 0 : id_of(a) < id_of(b);
  });
  const uint32_t count = static_cast<uint32_t>(labels_.count());
  uint32_t unnamed = 0;      // labels without a substance: they are first
  while (unnamed < count && labels_[unnamed].substance == 0) ++unnamed;
  List<Group> groups(allocator_);
  for (uint32_t i = unnamed; i < count; ++i) {
    if (i == unnamed || compare_names(substance_of(labels_[i]), substance_of(labels_[i - 1])) != 0)
      if (!groups.push_back({i, 0})) [[unlikely]] return Result::OutOfMemory;
    ++groups[groups.count() - 1].count;
  }
  const auto label_link = [this](uint32_t i, String* html) {
    const Label& l = labels_[i];
    return html->append("<a href=\"../label/") && html->append(id_of(l)) && html->append("\">") && append_escaped(title_of(l), html) && html->append("</a>");
  };

  for (const Group& g : groups) {
    if (stop_()) return Result::Stopped;
    const StringView substance = substance_of(labels_[g.first]);
    const uint32_t pages = (g.count + kItemsPerPage - 1) / kItemsPerPage;
    String path(allocator_);
    if (!substance_path(substance, &path)) [[unlikely]] return Result::OutOfMemory;
    for (uint32_t page = 0; page < pages; ++page) {
      const uint32_t from = g.first + page * kItemsPerPage, end = g.first + g.count, to = end - from > kItemsPerPage ? from + kItemsPerPage : end;
      String title(allocator_), html(allocator_), place(allocator_);
      bool good = title.append(substance) && (page == 0 || (title.append(", page ") && title.append_uint(page + 1))) && begin_label_page(title, "../", &html) && html.append("<h1>") && append_escaped(title, &html) &&
                  html.append("</h1>\n<p>") && html.append_uint(g.count) && html.append(g.count == 1 ? StringView(" label</p>\n") : StringView(" labels</p>\n")) && append_pager(last_part(path), page, pages, &html) && html.append("<ul>\n");
      for (uint32_t i = from; i < to && good; ++i) good = html.append("<li>") && label_link(i, &html) && html.append("</li>\n");
      good = good && html.append("</ul>\n") && append_pager(last_part(path), page, pages, &html) && end_label_page(&html) && append_page_path(path, page, &place);
      if (!good) [[unlikely]] return Result::OutOfMemory;
      const Result r = page == 0 ? add_page(place, title, html, StringView()) : check(archive_.add('C', place, title, kHtml, html.view().bytes()));
      if (r != Result::Ok) [[unlikely]] return r;
    }
  }

  // The index of the titles: what it gathers goes behind the other one's.
  if (const Result r = check(texts_.flush_run()); r != Result::Ok) return r;
  if (!(titles_ = UniquePointer<XapianWriter>::make(allocator_, allocator_, scratch_, texts_.scratch_end()))) [[unlikely]] return Result::OutOfMemory;
  for (const Group& g : groups) {
    String path(allocator_);
    if (!substance_path(substance_of(labels_[g.first]), &path)) [[unlikely]] return Result::OutOfMemory;
    if (const Result r = add_title(path, substance_of(labels_[g.first])); r != Result::Ok) [[unlikely]] return r;
  }
  for (const Label& l : labels_) {
    String path(allocator_);
    if (!path.append("label/") || !path.append(id_of(l))) [[unlikely]] return Result::OutOfMemory;
    if (const Result r = add_title(path, title_of(l)); r != Result::Ok) [[unlikely]] return r;
  }
  if (const Result r = check(titles_->flush_run()); r != Result::Ok) return r;

  String by_substance(allocator_), by_name(allocator_), html(allocator_);
  Result r = add_alphabet(
      "substances", "Substances", static_cast<uint32_t>(groups.count()), [&](uint32_t i) { return substance_of(labels_[groups[i].first]); },
      [&](uint32_t i, String* out) {
        const StringView substance = substance_of(labels_[groups[i].first]);
        return out->append("<a href=\"../") && substance_path(substance, out) && out->append("\">") && append_escaped(substance, out) && out->append("</a> (") && out->append_uint(groups[i].count) && out->push_back(')');
      },
      &by_substance);
  if (r == Result::Ok) r = add_alphabet("products", "Other products", unnamed, [&](uint32_t i) { return title_of(labels_[i]); }, label_link, &by_name);
  if (r != Result::Ok) return r;

  bool good = begin_label_page("Drug labels", "", &html) && html.append("<h1>Drug labels</h1>\n<p>") && html.append_uint(count) &&
              html.append(" labels of medicines sold in the United States, as of ") && append_escaped(date_, &html) && html.append(".</p>\n") && append_label_notice(&html) &&
              html.append("<h2>By substance</h2>\n<p class=\"letters\">\n") && html.append(by_substance) && html.append("</p>\n");
  if (unnamed > 0) good = good && html.append("<h2>Other products</h2>\n<p>The FDA's directory does not say what is in these. They are in the order of their names.</p>\n<p class=\"letters\">\n") && html.append(by_name) && html.append("</p>\n");
  good = good && html.append("<h2>About</h2>\n<p>The data is from <a href=\"https://open.fda.gov/\">openFDA</a>, a service of the U.S. Food and Drug Administration, which does not endorse this library and says: do not rely on openFDA to make decisions regarding "
                             "medical care. The FDA has not checked all of these labels, and some of the products were not approved by it.</p>\n") && end_label_page(&html);
  if (!good) [[unlikely]] return Result::OutOfMemory;
  return check(archive_.add('C', "index", "Drug labels", kHtml, html.view().bytes(), ZimWriter::Listed::Yes));
}

Result LabelLibrary::end_files() {
  if (const Result r = add_lists(); r != Result::Ok) return r;
  identity_.update(date_.view().bytes());
  uint8_t digest[crypto::kMaxHashSize];
  identity_.finish(digest);
  ByteView(uuid_).copy_from(ConstByteView(digest).first(sizeof(uuid_)));
  return Result::Ok;
}

Result LabelLibrary::add_title(StringView path, StringView title) {
  String place(allocator_);
  if (!place.append("C/") || !place.append(path) || !indexer_.add(title, WordIndexer::Form::Title, 1, titles_.get())) [[unlikely]] return Result::OutOfMemory;
  return check(titles_->end_document(place));
}

Result LabelLibrary::make_index(media::IByteSource& scratch, Progress progress) {
  if (!titles_) [[unlikely]] return Result::Damaged;
  struct Both {
    Progress progress;
    uint64_t total;
  } both{progress, texts_.scratch_end()};
  const auto told = [](void* context, uint64_t done) {
    const Both& b = *static_cast<const Both*>(context);
    if (b.progress.function) b.progress.function(b.progress.context, done, b.total);
  };
  const StringView stop_words = WordIndexer::stop_words();
  if (!texts_.add_note("language", "eng") || !texts_.add_note("stopwords", stop_words) || !titles_->add_note("language", "eng") || !titles_->add_note("stopwords", stop_words)) [[unlikely]] return Result::OutOfMemory;
  CountingOutput texts(index_), titles(index_);
  Status s = texts_.finish(scratch, texts, ConstByteView(uuid_), stop_, {told, &both});
  if (s == Status::Ok) s = titles_->finish(scratch, titles, ConstByteView(uuid_), stop_, {});
  if (stop_()) return Result::Stopped;
  text_index_bytes_ = texts.count, title_index_bytes_ = titles.count;
  return check(s);
}

Result LabelLibrary::add_note(StringView name, StringView value) { return check(archive_.add('M', name, {}, kText, value.bytes())); }

Result LabelLibrary::finish(media::IByteSource& index) {
  if (!titles_) [[unlikely]] return Result::Damaged;
  String counter(allocator_);
  bool good = counter.append("text/css=1;text/html=") && counter.append_uint(archive_.entry_count());
  if (!good) [[unlikely]] return Result::OutOfMemory;
  Result r = check(archive_.add('C', "style.css", {}, kStyles, label_styles().bytes()));
  if (r == Result::Ok) r = add_note("Title", "Drug Labels (openFDA)");
  if (r == Result::Ok) r = add_note("Description", "What manufacturers say about the medicines sold in the United States");
  if (r == Result::Ok) r = add_note("Name", "openfda_en_drug-labels");
  if (r == Result::Ok) r = add_note("Language", "eng");
  if (r == Result::Ok) r = add_note("Creator", "openFDA, U.S. Food and Drug Administration");
  if (r == Result::Ok) r = add_note("Publisher", "Made on this computer");
  if (r == Result::Ok) r = add_note("License", "CC0");
  if (r == Result::Ok) r = add_note("Source", "https://open.fda.gov/apis/drug/label/");
  if (r == Result::Ok) r = add_note("Date", date_);
  if (r == Result::Ok) r = add_note("Counter", counter);
  if (r != Result::Ok) [[unlikely]] return r;
  Slice texts(index, 0, text_index_bytes_), titles(index, text_index_bytes_, title_index_bytes_);
  r = check(archive_.add_whole('X', "fulltext/xapian", kIndex, texts_.header(), texts));
  if (r == Result::Ok) r = check(archive_.add_whole('X', "title/xapian", kIndex, titles_->header(), titles));
  return r != Result::Ok ? r : check(archive_.finish("index", kListing, ConstByteView(uuid_)));
}

}  // namespace knowledge
