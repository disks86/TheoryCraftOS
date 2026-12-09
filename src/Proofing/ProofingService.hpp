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

// The system's spelling and grammar checking: one instance for every kernel-mode application (docs/Proofing.md). It owns the built-in
// word lists and the checkers of each language the OS has (US English), and the user's dictionary, which it keeps in the "Proofing"
// application's folder of the AppStore so that a word taught in one application is known in all of them.
//
//   proofing::ProofingService* proofing = proofing::service();          // nullptr before the kernel has set it up
//   const proofing::Proofreader* english = proofing ? proofing->proofreader("en-US") : nullptr;
//
// Checking is safe from any number of threads at once. Changing the user's dictionary is too (UserDictionary); saving it is for one
// thread at a time, which the callers arrange (the desktop saves from its own thread).
#pragma once
#include "Allocators/IAllocator.hpp"
#include "FileSystem/IFileSystem.hpp"
#include "Proofing/English/EnglishGrammarChecker.hpp"
#include "Proofing/English/EnglishSpellChecker.hpp"
#include "Proofing/Proofreader.hpp"
#include "Proofing/UserDictionary.hpp"
#include "Proofing/WordGraph.hpp"

namespace proofing {

class ProofingService {
 public:
  // The largest user dictionary file that is read.
  static constexpr uint64_t kMaxUserDictionaryBytes = 4 * 1024 * 1024;

  explicit ProofingService(allocators::IAllocator& allocator);
  ProofingService(const ProofingService&) = delete;
  ProofingService& operator=(const ProofingService&) = delete;

  // Opens the built-in word lists. InvalidData if one is damaged: no language is offered then.
  [[nodiscard]] Status start();
  bool started() const { return english_words_.is_open(); }

  // The proofreader for a language tag ("en-US", "en"), or nullptr if the OS does not have that language.
  const Proofreader* proofreader(StringView language) const;
  // The proofreader of the system's language.
  const Proofreader* default_proofreader() const { return started() ? &english_ : nullptr; }
  // How many languages there are, and the tag of each.
  uint32_t language_count() const { return started() ? 1 : 0; }
  StringView language(uint32_t index) const { return started() && index == 0 ? english_.language() : StringView(); }
  // The size of a language's word list (0 for a language the OS does not have).
  uint32_t word_count(StringView language) const;

  // The words the user added: shared by every application.
  UserDictionary& user_dictionary() { return user_; }
  const UserDictionary& user_dictionary() const { return user_; }

  // Reads the user's dictionary from the system's file system (filesystem::layout::kUserDictionary). NotFound if there is none
  // yet, which leaves the dictionary as it is.
  [[nodiscard]] Status load_user_dictionary(filesystem::IFileSystem& files);
  // Writes it back.
  [[nodiscard]] Status save_user_dictionary(filesystem::IFileSystem& files) const;
  // Adds a word to the user's dictionary / takes one out, and saves the dictionary if a file system is given. Ok if the word was
  // there already; the status of the save if that failed (the word is in the dictionary all the same, until the system restarts).
  [[nodiscard]] Status add_word(StringView word, filesystem::IFileSystem* files);
  [[nodiscard]] Status remove_word(StringView word, filesystem::IFileSystem* files);

 private:
  allocators::IAllocator& allocator_;
  UserDictionary user_;
  WordGraph english_words_;
  english::EnglishSpellChecker english_speller_;
  english::EnglishGrammarChecker english_grammar_;
  Proofreader english_;
};

// The system's proofing service; nullptr until the kernel has made one (and in programs that have none).
ProofingService* service();
void set_service(ProofingService* service);

}  // namespace proofing
