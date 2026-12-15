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

// Text to a model's tokens and back, with the vocabulary in its file. Two kinds of tokenizers are in use: byte-level BPE (GPT-2's: Llama 3, Qwen, Granite, ...),
// which cuts the text into words by a pattern and merges each word's bytes by a list of ranked pairs, and SentencePiece's (Llama 2, Gemma, Mistral's older
// ones), which merges the characters of the whole text by the tokens' scores.
#pragma once
#include "Ai/Gguf.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "Utility/String.hpp"

namespace ai {

using TokenId = uint32_t;
constexpr TokenId kNoToken = ~TokenId{0};

class Tokenizer {
 public:
  explicit Tokenizer(allocators::IAllocator& allocator);

  // Loads the vocabulary. False with *error when the file has none or one of a kind this does not know.
  [[nodiscard]] bool load(const GgufFile& file, String* error);

  // Appends the tokens of `text`. With `control`, the names of control tokens in it ("<|im_end|>") become those tokens: for text a chat template made. What a
  // user or a document says must be given without, or it could pretend to be the system. False if memory ran out.
  [[nodiscard]] bool encode(StringView text, bool control, List<TokenId>* out) const;
  // Appends the bytes of one token (which may be a part of a character). Control tokens have none unless `control`.
  [[nodiscard]] bool decode(TokenId token, bool control, String* out) const;

  uint32_t size() const { return static_cast<uint32_t>(types_.count()); }
  TokenId find(StringView bytes) const;          // the token that is exactly these bytes, or kNoToken
  StringView bytes(TokenId token) const;         // (control tokens: their name)
  // How long the name of a special token is that `text` starts with ("<|im_end|>", "<think>"); 0: none.
  uint64_t special_length(StringView text) const;
  bool is_control(TokenId token) const { return token < size() && types_[token] == kControl; }
  bool ends_answer(TokenId token) const;         // a token the model ends its turn with
  TokenId begin_token() const { return begin_; }
  bool wants_begin_token() const { return add_begin_; }
  TokenId end_token() const { return end_; }

 private:
  // What the words of a byte-level tokenizer look like (tokenizer.ggml.pre).
  struct WordPattern {
    uint8_t digits = 0;             // digits in a token at most; 0: a run of any length, with a space before it
    bool letters_take_any = false;  // a word may start with any one character that is no letter, digit or line break (else only with a space)
    bool break_at_capitals = false; // "HelloWorld" is two words
    bool lines = false;             // line breaks end a run of blanks, and belong to the punctuation before them
    bool split_digits_first = false;   // every digit is cut out before anything else is looked at
    bool any_case_endings = false;  // 'LL as well as 'll
  };
  struct Merge {
    uint32_t rank;
    TokenId merged;
  };
  struct Symbol;
  struct Pair;
  static constexpr uint8_t kNormal = 1, kUnknown = 2, kControl = 3, kUserDefined = 4, kUnused = 5, kByte = 6;

  static WordPattern pattern_for(StringView name);
  bool add_token(StringView raw, uint8_t type);
  bool load_merges(GgufArray merges);
  bool encode_plain(StringView text, List<TokenId>* out) const;
  bool encode_words(StringView text, List<TokenId>* out) const;
  bool encode_sentence(StringView text, List<TokenId>* out) const;
  bool merge_symbols(StringView text, List<Symbol>* symbols, List<TokenId>* out) const;
  bool find_merge(const Symbol& left, const Symbol& right, StringView text, double* priority, TokenId* merged) const;
  uint64_t word_length(StringView text) const;

  allocators::IAllocator& allocator_;
  String bytes_;                  // the bytes of all tokens, one after the other
  List<uint32_t> starts_;         // where each token's begin; one more at the end
  List<uint8_t> types_;
  List<float> scores_;
  Dictionary<uint64_t, TokenId> by_bytes_;
  Dictionary<uint64_t, Merge> merges_;
  List<TokenId> specials_;        // the tokens looked for in the text itself, the longest first
  bool special_start_[256] = {};
  TokenId byte_token_[256];
  WordPattern pattern_;
  bool sentence_ = false, add_space_ = false, add_begin_ = false;
  TokenId begin_ = kNoToken, end_ = kNoToken, end_of_turn_ = kNoToken, unknown_ = kNoToken;
  List<TokenId> ends_;
};

}  // namespace ai
