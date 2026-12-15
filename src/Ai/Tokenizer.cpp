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

#include "Ai/Tokenizer.hpp"
#include <initializer_list>
#include "ObjectContainer/PriorityQueue.hpp"
#include "Regex/UnicodeProperties.hpp"

namespace ai {

namespace {

constexpr StringView kBlank = "\xE2\x96\x81";      // the lower block SentencePiece writes a space as

// One character of UTF-8; bytes that are none count as one character each (U+FFFD).
uint32_t next_character(StringView text, uint64_t at, uint32_t* length) {
  const uint8_t first = static_cast<uint8_t>(text[at]);
  *length = 1;
  if (first < 0x80) return first;
  const uint32_t n = first >= 0xF0 ? 4 : first >= 0xE0 ? 3 : 2;
  if (first < 0xC2 || first > 0xF4 || text.size() - at < n) return 0xFFFD;
  uint32_t c = first & (0x7Fu >> n);
  for (uint32_t i = 1; i < n; ++i) {
    const uint8_t b = static_cast<uint8_t>(text[at + i]);
    if ((b & 0xC0) != 0x80) return 0xFFFD;
    c = c << 6 | (b & 63u);
  }
  *length = n;
  return c;
}

bool in_ranges(ArrayView<const regex::Range> ranges, uint32_t c) {
  uint64_t low = 0, high = ranges.size();
  while (low < high) {
    const uint64_t middle = (low + high) / 2;
    if (c > ranges[middle].hi) low = middle + 1;
    else high = middle;
  }
  return low < ranges.size() && c >= ranges[low].lo;
}

enum class Class : uint8_t { Letter, Digit, Blank, Other };
Class class_of(uint32_t c) {
  if (c < 0x80) {
    if ((c | 0x20) - 'a' < 26) return Class::Letter;
    if (c - '0' < 10) return Class::Digit;
    return c == ' ' || c - 9 < 5 ? Class::Blank : Class::Other;
  }
  if (in_ranges(regex::unicode::k_L, c)) return Class::Letter;
  if (in_ranges(regex::unicode::k_N, c)) return Class::Digit;
  return in_ranges(regex::unicode::k_White_Space, c) ? Class::Blank : Class::Other;
}

// The byte-level tokenizers write each byte as a printable character: itself where it is one, else the next of those from U+0100 on.
bool stands_for_itself(uint32_t b) { return (b >= 0x21 && b <= 0x7E) || (b >= 0xA1 && b <= 0xAC) || (b >= 0xAE && b <= 0xFF); }

struct ByteCharacters {
  uint8_t byte_of[0x144] = {};
  constexpr ByteCharacters() {
    uint32_t next = 0x100;
    for (uint32_t b = 0; b < 256; ++b) {
      const bool itself = (b >= 0x21 && b <= 0x7E) || (b >= 0xA1 && b <= 0xAC) || (b >= 0xAE && b <= 0xFF);
      byte_of[itself ? b : next++] = static_cast<uint8_t>(b);
    }
  }
};
constexpr ByteCharacters kByteCharacters;

// The bytes a token's text stands for.
bool to_raw_bytes(StringView text, String* out) {
  out->clear();
  for (uint64_t at = 0; at < text.size();) {
    uint32_t length;
    const uint32_t c = next_character(text, at, &length);
    const bool known = c < 0x144 && (c >= 0x100 || stands_for_itself(c));
    if (!(known ? out->push_back(static_cast<char>(kByteCharacters.byte_of[c])) : out->append(text.substr(at, length)))) [[unlikely]] return false;
    at += length;
  }
  return true;
}

constexpr uint64_t pair_key(TokenId left, TokenId right) { return uint64_t{left} << 32 | right; }

}  // namespace

// A piece of the text while it is merged; a length of 0: it became part of the one before it.
struct Tokenizer::Symbol {
  uint64_t start = 0;
  uint32_t length = 0;
  TokenId token = kNoToken;
  uint32_t previous = ~0u, next = ~0u;
};
struct Tokenizer::Pair {
  double priority = 0;      // the lowest first, of equals the leftmost (the queue hands out its largest)
  uint32_t left = 0, right = 0, length = 0;
  TokenId merged = kNoToken;
  bool operator<(const Pair& o) const { return priority != o.priority ? priority > o.priority : left > o.left; }
};

Tokenizer::Tokenizer(allocators::IAllocator& allocator)
    : allocator_(allocator), bytes_(allocator), starts_(allocator), types_(allocator), scores_(allocator), by_bytes_(allocator), merges_(allocator), specials_(allocator), ends_(allocator) {
  for (TokenId& t : byte_token_) t = kNoToken;
}

Tokenizer::WordPattern Tokenizer::pattern_for(StringView name) {
  WordPattern p;
  const auto any_of = [&](std::initializer_list<const char*> names) {
    for (const char* n : names)
      if (name == n) return true;
    return false;
  };
  if (any_of({"llama-bpe", "llama3", "llama-v3", "falcon3", "dbrx", "smaug-bpe"})) {
    p.digits = 3, p.letters_take_any = p.lines = p.any_case_endings = true;
  } else if (any_of({"tekken", "gpt-4o", "llama4"})) {
    p.digits = name == "tekken" ? 1 : 3, p.letters_take_any = p.lines = p.break_at_capitals = true;
  } else if (any_of({"smollm", "refact", "starcoder", "command-r", "codeshell", "exaone", "minerva-7b"})) {
    p.split_digits_first = true;
  } else if (!any_of({"gpt-2", "gpt2", "default", "olmo", "phi-2", "mpt", "jina-es", "jina-de", "gigachat", "roberta-bpe"})) {
    p.digits = 1, p.letters_take_any = p.lines = p.any_case_endings = true;      // (Qwen 2's, which most newer models share)
  }
  return p;
}

StringView Tokenizer::bytes(TokenId token) const { return token < size() ? bytes_.view().substr(starts_[token], starts_[token + 1] - starts_[token]) : StringView(); }

TokenId Tokenizer::find(StringView text) const {
  const TokenId* t = by_bytes_.find(hash_text(text));
  return t && bytes(*t) == text ? *t : kNoToken;
}

bool Tokenizer::add_token(StringView raw, uint8_t type) {
  const TokenId id = size();
  if (bytes_.size() + raw.size() > 0xFFFFFFFFu || !bytes_.append(raw) || !types_.push_back(type) || !starts_.push_back(static_cast<uint32_t>(bytes_.size()))) [[unlikely]] return false;
  const uint64_t key = hash_text(raw);
  return by_bytes_.contains(key) || by_bytes_.put(key, id);
}

bool Tokenizer::load_merges(GgufArray merges) {
  String left(allocator_), right(allocator_), whole(allocator_);
  StringView line;
  for (uint32_t rank = 0; merges.next_text(&line); ++rank) {
    const uint64_t cut = line.size() > 1 ? line.find(' ', 1) : StringView::npos;
    if (cut == StringView::npos) continue;
    if (!to_raw_bytes(line.first(cut), &left) || !to_raw_bytes(line.substr(cut + 1), &right) || !whole.assign(left) || !whole.append(right)) [[unlikely]] return false;
    const TokenId a = find(left), b = find(right), c = find(whole);
    if (a == kNoToken || b == kNoToken || c == kNoToken || merges_.contains(pair_key(a, b))) continue;
    if (!merges_.put(pair_key(a, b), Merge{rank, c})) [[unlikely]] return false;
  }
  return true;
}

bool Tokenizer::load(const GgufFile& file, String* error) {
  const StringView model = file.text("tokenizer.ggml.model");
  GgufArray tokens = file.array("tokenizer.ggml.tokens"), types = file.array("tokenizer.ggml.token_type"), scores = file.array("tokenizer.ggml.scores");
  if (model != "gpt2" && model != "llama") {
    (void)(error->assign("This model's tokenizer (") && error->append(model) && error->append(") is not supported."));
    return false;
  }
  sentence_ = model == "llama";
  bool ok = starts_.push_back(0);
  StringView text;
  String raw(allocator_);
  while (ok && tokens.next_text(&text)) {
    double type = kNormal, score = 0;
    (void)types.next_number(&type);
    if (sentence_) ok = scores.next_number(&score) ? scores_.push_back(static_cast<float>(score)) : scores_.push_back(0);
    const bool special = type == kControl || type == kUserDefined;
    if (sentence_ && type == kByte && text.size() == 6) {      // "<0xAB>"
      const auto digit = [](char c) { return static_cast<uint32_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10) & 15; };
      byte_token_[digit(text[3]) << 4 | digit(text[4])] = size();
      ok = ok && add_token(text, kByte);
      continue;
    }
    if (sentence_ || special) ok = ok && add_token(text, static_cast<uint8_t>(type));
    else ok = ok && to_raw_bytes(text, &raw) && add_token(raw, static_cast<uint8_t>(type));
    if (special && !text.empty()) {
      uint64_t at = 0;
      while (at < specials_.count() && bytes(specials_[at]).size() >= text.size()) ++at;
      ok = ok && specials_.insert(at, size() - 1);
      special_start_[static_cast<uint8_t>(text[0])] = true;
    }
  }
  if (ok && size() == 0) {
    (void)error->assign("The model file has no vocabulary.");
    return false;
  }
  if (ok && !sentence_) {
    for (uint32_t b = 0; b < 256; ++b) {
      const char c = static_cast<char>(b);
      byte_token_[b] = find(StringView(&c, 1));
    }
    pattern_ = pattern_for(file.text("tokenizer.ggml.pre"));
    ok = load_merges(file.array("tokenizer.ggml.merges"));
  }
  const auto token_at = [&](StringView key) {
    const uint64_t id = file.integer(key, kNoToken);
    return id < size() ? static_cast<TokenId>(id) : kNoToken;
  };
  begin_ = token_at("tokenizer.ggml.bos_token_id");
  end_ = token_at("tokenizer.ggml.eos_token_id");
  end_of_turn_ = token_at("tokenizer.ggml.eot_token_id");
  unknown_ = token_at("tokenizer.ggml.unknown_token_id");
  add_space_ = file.boolean("tokenizer.ggml.add_space_prefix", sentence_);
  add_begin_ = begin_ != kNoToken && file.boolean("tokenizer.ggml.add_bos_token", sentence_ || file.text("tokenizer.ggml.pre") == "llama-bpe");
  // What models end a turn with, whatever their file says is the end (files are often wrong about it).
  for (const char* name : {"<|im_end|>", "<|eot_id|>", "<|eom_id|>", "<|end_of_text|>", "<|endoftext|>", "<end_of_turn>", "<|end|>", "</s>", "<|return|>", "<|call|>", "<|end_of_turn|>"}) {
    const TokenId t = find(name);
    if (ok && t != kNoToken && types_[t] != kNormal) ok = ends_.push_back(t);
  }
  if (!ok) (void)error->assign("There is not enough memory for the model's vocabulary.");
  return ok;
}

bool Tokenizer::ends_answer(TokenId token) const {
  if (token == end_ || token == end_of_turn_) return true;
  for (const TokenId t : ends_.view())
    if (t == token) return true;
  return false;
}

// The length of the word at the start of `text`, by the pattern. The patterns are regular expressions whose alternatives are tried in order; this is the same by hand.
uint64_t Tokenizer::word_length(StringView text) const {
  struct Character {
    uint32_t code;
    uint32_t length;
    Class kind;
  };
  const auto peek = [&](uint64_t at) {
    Character c{0, 0, Class::Other};
    if (at < text.size()) {
      c.code = next_character(text, at, &c.length);
      c.kind = class_of(c.code);
    }
    return c;
  };
  const auto run = [&](uint64_t at, Class kind) {
    for (Character c = peek(at); c.length && c.kind == kind; c = peek(at)) at += c.length;
    return at;
  };
  const Character first = peek(0);
  if (first.code == '\'' && !pattern_.break_at_capitals) {      // 's 't 're 've 'm 'll 'd
    for (const StringView ending : {StringView("'s"), StringView("'t"), StringView("'re"), StringView("'ve"), StringView("'m"), StringView("'ll"), StringView("'d")}) {
      StringView here;
      if (text.try_substr(0, ending.size(), &here) && (here == ending || (pattern_.any_case_endings && here.equals_ignore_case(ending)))) return ending.size();
    }
  }
  const bool space = first.code == ' ', line_break = first.code == '\n' || first.code == '\r';
  // Letters, with one character before them.
  const bool may_lead = pattern_.letters_take_any ? first.kind == Class::Other || (first.kind == Class::Blank && !line_break) : space;
  const uint64_t letters = first.kind == Class::Letter ? 0 : may_lead ? first.length : text.size();
  if (letters < text.size() && peek(letters).kind == Class::Letter) {
    if (!pattern_.break_at_capitals) return run(letters, Class::Letter);
    // (not a-z)* (not A-Z)+, or failing that (not a-z)+: capitals, then the letters that are none
    const auto small = [](const Character& c) { return c.code - 'a' < 26; };
    const auto capital = [](const Character& c) { return c.code - 'A' < 26; };
    uint64_t at = letters, last_uncased = 0;
    for (Character c = peek(at); c.length && c.kind == Class::Letter && !small(c); c = peek(at)) {
      at += c.length;
      last_uncased = capital(c) ? last_uncased : at;
    }
    const uint64_t capitals = at;
    for (Character c = peek(at); c.length && c.kind == Class::Letter && !capital(c); c = peek(at)) at += c.length;
    return at > capitals ? at : last_uncased ? last_uncased : capitals;
  }
  if (first.kind == Class::Digit && pattern_.digits) {
    uint64_t at = 0;
    for (uint32_t n = 0; n < pattern_.digits && peek(at).length && peek(at).kind == Class::Digit; ++n) at += peek(at).length;
    return at;
  }
  if (!pattern_.digits) {
    const uint64_t digits = space ? 1 : 0;
    if (peek(digits).kind == Class::Digit && peek(digits).length) return run(digits, Class::Digit);
  }
  // Anything else that is no blank, with a space before it.
  const uint64_t other = space ? 1 : 0;
  if (peek(other).length && peek(other).kind == Class::Other) {
    uint64_t at = run(other, Class::Other);
    if (pattern_.lines)
      while (at < text.size() && (text[at] == '\n' || text[at] == '\r' || (pattern_.break_at_capitals && text[at] == '/'))) ++at;
    return at;
  }
  // Blanks: up to the last line break among them; or all but the last one, which goes with what follows; or all of them at the end of the text.
  const uint64_t end = run(0, Class::Blank);
  if (pattern_.lines) {
    uint64_t after_break = 0;
    for (uint64_t i = 0; i < end; ++i)
      if (text[i] == '\n' || text[i] == '\r') after_break = i + 1;
    if (after_break) return after_break;
  }
  if (end == text.size()) return end;
  uint64_t last = 0;
  for (uint64_t at = 0; at < end; at += peek(at).length) last = at;
  return last ? last : end;
}

bool Tokenizer::find_merge(const Symbol& left, const Symbol& right, StringView text, double* priority, TokenId* merged) const {
  if (sentence_) {
    *merged = find(text.substr(left.start, uint64_t{left.length} + right.length));
    if (*merged == kNoToken || types_[*merged] == kControl) return false;
    *priority = -static_cast<double>(scores_[*merged]);
    return true;
  }
  const Merge* m = left.token == kNoToken || right.token == kNoToken ? nullptr : merges_.find(pair_key(left.token, right.token));
  if (!m) return false;
  *priority = m->rank;
  *merged = m->merged;
  return true;
}

// Merges neighbours, the best pair first, until none can be merged, and appends what is left.
bool Tokenizer::merge_symbols(StringView text, List<Symbol>* symbols, List<TokenId>* out) const {
  PriorityQueue<Pair> queue(allocator_);
  List<Symbol>& s = *symbols;
  const auto consider = [&](uint32_t left, uint32_t right) {
    if (left == ~0u || right == ~0u) return true;
    Pair p;
    p.left = left, p.right = right, p.length = s[left].length + s[right].length;
    return !find_merge(s[left], s[right], text, &p.priority, &p.merged) || queue.push(p);
  };
  for (uint32_t i = 0; i < s.count(); ++i) {
    s[i].previous = i ? i - 1 : ~0u;
    s[i].next = i + 1 < s.count() ? i + 1 : ~0u;
    if (i && !consider(i - 1, i)) [[unlikely]] return false;
  }
  Pair p;
  while (queue.pop(&p)) {
    Symbol &left = s[p.left], &right = s[p.right];
    if (!left.length || !right.length || left.next != p.right || left.length + right.length != p.length) continue;      // (one of them was merged meanwhile)
    left.length = p.length;
    left.token = p.merged;
    left.next = right.next;
    right.length = 0;
    if (left.next != ~0u) s[left.next].previous = p.left;
    if (!consider(left.previous, p.left) || !consider(p.left, left.next)) [[unlikely]] return false;
  }
  for (const Symbol& symbol : s.view()) {
    if (!symbol.length) continue;
    if (symbol.token != kNoToken) {
      if (!out->push_back(symbol.token)) [[unlikely]] return false;
      continue;
    }
    for (const char c : text.substr(symbol.start, symbol.length)) {      // (a character the vocabulary lacks: its bytes)
      const TokenId byte = byte_token_[static_cast<uint8_t>(c)], token = byte != kNoToken ? byte : unknown_;
      if (token != kNoToken && !out->push_back(token)) [[unlikely]] return false;
    }
  }
  return true;
}

bool Tokenizer::encode_words(StringView text, List<TokenId>* out) const {
  List<Symbol> symbols(allocator_);
  while (!text.empty()) {
    StringView region = text;      // the stretch the pattern sees: all of the text, or that up to the next digit
    if (pattern_.split_digits_first) {
      uint64_t at = 0;
      uint32_t length = 0;
      while (at < text.size() && class_of(next_character(text, at, &length)) != Class::Digit) at += length;
      region = text.first(at ? at : length);
    }
    text = text.substr(region.size());
    while (!region.empty()) {
      const StringView word = region.first(word_length(region));
      region = region.substr(word.size());
      symbols.clear();
      for (uint64_t i = 0; i < word.size(); ++i) {
        Symbol s;
        s.start = i, s.length = 1, s.token = byte_token_[static_cast<uint8_t>(word[i])];
        if (!symbols.push_back(s)) [[unlikely]] return false;
      }
      if (!merge_symbols(word, &symbols, out)) [[unlikely]] return false;
    }
  }
  return true;
}

bool Tokenizer::encode_sentence(StringView text, List<TokenId>* out) const {
  String spelled(allocator_);
  for (const char c : text)
    if (!(c == ' ' ? spelled.append(kBlank) : spelled.push_back(c))) [[unlikely]] return false;
  List<Symbol> symbols(allocator_);
  for (uint64_t at = 0; at < spelled.size();) {
    Symbol s;
    (void)next_character(spelled, at, &s.length);
    s.start = at;
    s.token = find(spelled.view().substr(at, s.length));
    if (!symbols.push_back(s)) [[unlikely]] return false;
    at += s.length;
  }
  return merge_symbols(spelled, &symbols, out);
}

bool Tokenizer::encode_plain(StringView text, List<TokenId>* out) const {
  if (text.empty()) return true;
  return sentence_ ? encode_sentence(text, out) : encode_words(text, out);
}

bool Tokenizer::encode(StringView text, bool control, List<TokenId>* out) const {
  String spaced(allocator_);
  if (add_space_ && !text.empty() && text[0] != ' ' && !(control && special_start_[static_cast<uint8_t>(text[0])])) {
    if (!spaced.assign(" ") || !spaced.append(text)) [[unlikely]] return false;
    text = spaced;
  }
  uint64_t plain = 0;      // where the text not yet encoded starts
  for (uint64_t at = 0; at < text.size();) {
    TokenId found = kNoToken;
    if (special_start_[static_cast<uint8_t>(text[at])])
      for (const TokenId t : specials_.view()) {
        if ((control || types_[t] == kUserDefined) && text.without_prefix(at).starts_with(bytes(t))) {
          found = t;
          break;
        }
      }
    if (found == kNoToken) {
      ++at;
      continue;
    }
    if (!encode_plain(text.substr(plain, at - plain), out) || !out->push_back(found)) [[unlikely]] return false;
    at += bytes(found).size();
    plain = at;
  }
  return encode_plain(text.substr(plain), out);
}

uint64_t Tokenizer::special_length(StringView text) const {
  if (text.empty() || !special_start_[static_cast<uint8_t>(text[0])]) return 0;
  for (const TokenId t : specials_.view())
    if (text.starts_with(bytes(t))) return bytes(t).size();
  return 0;
}

bool Tokenizer::decode(TokenId token, bool control, String* out) const {
  if (token >= size()) return true;
  const StringView text = bytes(token);
  const uint8_t type = types_[token];
  if (type == kControl || type == kUnknown || type == kUnused) return !control || out->append(text);
  if (type == kByte) {
    for (uint32_t b = 0; b < 256; ++b)
      if (byte_token_[b] == token) return out->push_back(static_cast<char>(b));
    return true;
  }
  if (!sentence_) return out->append(text);
  for (uint64_t at = 0; at < text.size();) {
    const bool blank = text.without_prefix(at).starts_with(kBlank);
    if (!(blank ? out->push_back(' ') : out->push_back(text[at]))) [[unlikely]] return false;
    at += blank ? kBlank.size() : 1;
  }
  return true;
}

}  // namespace ai
