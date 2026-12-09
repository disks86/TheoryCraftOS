# Proofing: spelling and grammar checking

The kernel has one spelling and grammar checker that every kernel-mode application shares: text controls, the editor, the mail and
chat clients, the browser's form fields. It lives in `src/Proofing` (namespace `proofing`) and checks US English (`en-US`), the only
language so far.

It is a library with no dependency on the GUI, the file system (except for the one file of the user's words) or the scheduler:
an application hands it UTF-8 text and gets back a list of issues with byte ranges, a message and replacements.

## Folders

| Path | What is there |
| --- | --- |
| `src/Proofing/ProofingTypes.hpp` | `Status`, `TextRange`, `Rule`, `RuleSet`, `Issue`, `IssueList`, `WordList` |
| `src/Proofing/ISpellChecker.hpp`, `IGrammarChecker.hpp` | The interfaces of one language's checkers, and their options |
| `src/Proofing/Proofreader.hpp` | Both checkers of a language behind one call; `language_matches` |
| `src/Proofing/ProofingService.hpp` | The system's instance: `proofing::service()` |
| `src/Proofing/UserDictionary.hpp` | The words the user taught the checker (shared, read with RCU) |
| `src/Proofing/TextScanner.hpp` | UTF-8 decoding, the tokenizer, case and accent folding |
| `src/Proofing/WordGraph.hpp` | The word list format (a DAWG) and the searches over it |
| `src/Proofing/English/` | US English: the word list (generated), the spelling checker, the lexicon and the grammar rules |
| `scripts/gen_spelling_dictionary.py` | Builds `English/EnglishUsWords.cpp` and `LatinFoldTable.inc` on the host |
| `tests/ProofingTest.cpp`, `tests/ProofingThreadTest.cpp` | Host tests |

## Using it

```cpp
#include "Proofing/ProofingService.hpp"

const proofing::Proofreader* reader = proofing::service() ? proofing::service()->proofreader("en-US") : nullptr;
if (!reader) return;                       // no checker for that language: show the text unmarked

proofing::IssueList issues(allocator);
proofing::ProofOptions options;            // spelling and grammar on, every rule on
options.spell.suggestions = 5;             // replacements for misspelled words (0: none, the fastest)
if (reader->check(text, options, &issues) != proofing::Status::Ok) return;

for (const proofing::Issue& issue : issues) {
  // issue.range: bytes of `text` to underline; issue.kind: Spelling, Grammar, Punctuation or Capitalization (the colour of the line);
  // issue.message: one sentence for a tooltip; issue.rule: which rule (rule_name() gives a stable name for settings).
  for (uint32_t i = 0; i < issue.replacement_count; ++i) {
    StringView replacement = issues.replacement(issue, i);   // replaces exactly issue.range; may be empty (delete)
  }
}
```

- `proofreader(tag)` takes a language tag and matches it loosely (`en`, `en-US`, `en_us`); it returns `nullptr` for a language there
  is no checker for. `default_proofreader()` is the system's language.
- The issues come sorted by where they start. Positions are byte offsets into the UTF-8 text, so they stay valid for the text
  that was checked and for nothing else: check again after an edit (a paragraph at a time is enough; rules do not look across a
  blank line).
- `Proofreader::suggest(word, maximum, &list)` gives replacements for one word, for a context menu opened on a word that was checked
  without suggestions.
- "Add to dictionary" is `proofing::service()->add_word(word, &file_system)`: every application sees the word at once, and it is
  saved. "Ignore in this document" is a `UserDictionary` of the application's own, handed in as `options.spell.also_accept`.
- A rule is switched off with `options.rules.rules.set(Rule::RepeatedWord, false)`; `options.spelling` and `options.grammar` switch
  the two halves.
- Everything is safe to call from several threads at once. The checkers keep no state between calls; the user dictionary is read
  inside an RCU read section, so readers never block and never see half a change. Checking allocates (the token list, the issues)
  from the allocator the service was made with: call it from a thread, not from an interrupt handler.
- No call throws. Each returns a `Status`: `OutOfMemory` (the issue list is then empty), `TooLong` for a text over 1 GiB.

Applications that want only one half can use `reader->speller()` (`ISpellChecker`: `is_correct`, `suggest`, `check`) or
`reader->grammar()` (`IGrammarChecker`: `has_rule`, `check`) directly. Code that needs a checker without the service (a test, a tool)
builds one from the parts: `WordGraph::open(english::us_word_graph())`, `EnglishSpellChecker`, `EnglishGrammarChecker`, `Proofreader`.

## Spelling

A word is correct if it is in the word list, in the user's dictionary or in `also_accept`, in one of the ways it may be written:

- as listed (`kernel`, `Wednesday`, `NASA`, `iPhone`); a lower-case entry also capitalized (`Kernel`) and in capitals (`KERNEL`); a
  capitalized entry also in capitals. A name written small (`wednesday`) is a mistake, and so is odd casing (`hELLO`).
- with a possessive ending (`Linux's`, `dogs'`), as the parts of a hyphenated word (`well-known`), with a typographic apostrophe
  (`don’t`) or with accents the list spells without (`café`, `naïve`).
- Ordinals are checked for their ending (`3rd`, `11th`; `3th` is reported as `Rule::OrdinalSuffix` with the right form).

By default words in capitals, words with digits (`x86`) and internet addresses, file names, `#tags` and `@names` are not checked
(`SpellOptions`). Words of other scripts (Cyrillic, CJK, ...) are never reported: they are not English words spelled wrong.

Suggestions come from a bounded search of the word graph for words within one edit (short words) or two (longer ones), counting a
swap of neighbouring letters as one edit. The candidates are then ranked by how likely the slip is on a keyboard: a swap, a doubled
or missed letter and a neighbouring key cost less than an arbitrary letter; a different first letter costs more; common words win
ties. Words that are written as they sound (`definately`, `recieve`: hunspell's replacement table) and two words run together are
tried as well. A suggestion takes the casing of the word it replaces (`Teh` gives `The`).

### The word list

166,859 words: the SCOWL list as packaged for hunspell (`en_US`, see `src/Proofing/English/LICENSE-SCOWL.txt`), with every affix rule
applied at build time and some computing terms added. It is stored as a DAWG, a trie whose equal sub-trees are shared: 140,170 edges of
32 bits, about 560 KB of constant data in the kernel image, searched in place. The format is described at the top of
`scripts/gen_spelling_dictionary.py` and in `WordGraph.hpp`. `WordGraph::open` validates all of it once (checksum, every edge points
below itself, nodes sorted and inside the array), so the searches need no further checks and cannot loop.

To regenerate it after changing the script (or with a newer hunspell dictionary installed on the host):

```bash
scripts/gen_spelling_dictionary.py
```

It writes `src/Proofing/English/EnglishUsWords.cpp` and `src/Proofing/LatinFoldTable.inc`; commit both.

### The user's words

`UserDictionary` holds up to 65,536 words. The system's instance is saved as plain text, one word a line, in
`/AppStore/Proofing/user-words.txt` (`filesystem::layout::kUserDictionary`); it is read when the system volume is mounted and written
whenever a word is added or removed through the service. Lines that are not words are skipped when it is read, so the file can be
edited by hand.

## Grammar

The grammar checker is a set of rules over the tokens of the text, each looking for one common mistake. It does not parse sentences,
so it is built to stay silent when it is not sure: a missed mistake costs less than a correct sentence underlined.

| Rule (`rule_name`) | Finds | Example |
| --- | --- | --- |
| `repeated-space` | Two blanks between words | `two  spaces` |
| `space-before-punctuation` | A blank before `, . ; : ! ?` | `word ,` |
| `missing-space` | No blank after a comma or a full stop | `end.Next`, `one,two` |
| `repeated-punctuation` | A mark typed twice | `,,` |
| `unpaired-bracket` | `(` or `[` without its partner | `(open.` |
| `sentence-start` | A sentence that begins with a small letter | `Done. the next` |
| `pronoun-i` | The pronoun written small | `i think`, `i'm` |
| `repeated-word` | A word typed twice | `the the` |
| `indefinite-article` | `a` before a vowel sound, `an` before a consonant sound | `a hour`, `an university` |
| `double-article` | Two articles in a row | `a the` |
| `modal-of` | `of` for `have` | `could of` |
| `confused-words` | Words that sound alike, in a context that decides | `your welcome`, `their is`, `bigger then me` |
| `subject-verb-agreement` | A pronoun with the wrong verb form | `he don't`, `they was` |
| `base-verb-form` | A past form after a modal or `do` | `could went`, `didn't saw`, `Did you ate` |
| `past-participle` | A simple past after `have` | `have went` |
| `double-comparative` | `more`/`most` with a comparative or superlative | `more better`, `most fastest` |
| `missing-apostrophe` | `cant`, `wont` used as contractions | `I cant` |

Text that is not prose is left alone: list items and headings need not be sentences, a paragraph that looks like code or a command
is not checked for brackets or capitals, and names of files, programs and addresses are skipped.

## Adding a language

Implement `ISpellChecker` and `IGrammarChecker` for it in a folder of its own beside `English/`, generate its word graph with the
script (the format and `WordGraph` are not specific to English; `fold_word` handles the Latin script), and add it to
`ProofingService` (`proofreader`, `language`, `language_count`, `word_count`).

## Tests

```bash
tests/run_host_tests.sh ProofingTest ProofingThreadTest
```

`ProofingTest` covers the tokenizer (invalid UTF-8, random bytes), the word graph (truncated at every length, every single bit
flipped, with and without a matching checksum, malformed shapes), spelling and suggestions, every grammar rule with sentences it
must flag and sentences it must leave alone, the user dictionary, every allocation failing in turn, and the service with a RAM
file system. `ProofingThreadTest` checks text on four threads while two others change the shared user dictionary, under the address
sanitizer and under ThreadSanitizer.

## Limits

- US English only. British spellings are reported as unknown words.
- The grammar rules are a fixed list; there is no parser, so mistakes that need the structure of the sentence (agreement with a
  noun subject, tense across clauses, missing words) are not found.
- No text control underlines anything yet: the applications still have to call the service.
