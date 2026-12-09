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

#include "Proofing/English/EnglishLexicon.hpp"
#include "Proofing/TextScanner.hpp"

namespace proofing::english {

namespace {

template <uint64_t N>
bool in_list(StringView word, const StringView (&list)[N]) {
  for (StringView item : list)
    if (item == word) return true;
  return false;
}
template <uint64_t N>
bool starts_with_any(StringView word, const StringView (&list)[N]) {
  for (StringView item : list)
    if (word.starts_with(item)) return true;
  return false;
}

constexpr StringView kClauseOpeners[] = {"and",   "but",   "or",     "so",     "if",    "when",    "because", "while", "since", "although",
                                         "though", "unless", "until", "whether", "after", "before", "once",    "then",  "yet",   "nor"};

constexpr StringView kAbbreviations[] = {
    "mr",   "mrs",  "ms",   "dr",   "prof", "sr",   "jr",   "st",   "vs",   "etc",  "inc",  "ltd",  "co",   "corp", "fig",  "eq",
    "approx", "dept", "est", "vol",  "jan",  "feb",  "mar",  "apr",  "jun",  "jul",  "aug",  "sep",  "sept", "oct",  "nov",  "dec",
    "mon",  "tue",  "tues", "wed",  "thu",  "thur", "thurs", "fri", "sat",  "sun",  "ave",  "blvd", "rd",   "gen",  "col",  "lt",
    "sgt",  "capt", "cmdr", "rev",  "hon",  "pres", "gov",  "sen",  "rep",  "al",   "ca",   "cf",   "incl", "excl", "pp",   "ed",
    "eds",  "viz",  "resp", "esp",  "misc", "tel",  "ext",  "univ", "assn", "bros", "mt",   "ft",   "ph",   "no",   "nos",  "op",
    "min",  "max",  "tbsp", "tsp",  "oz",   "lb",   "lbs",  "hr",   "hrs",  "sec",  "secs", "mins", "yr",   "yrs",  "wk",   "wks",
};

constexpr StringView kMidAdverbs[] = {"not",      "never",   "always",    "also",       "just",    "already", "ever",     "still",   "even",
                                      "only",     "really",  "probably",  "recently",   "finally", "often",   "sometimes", "usually", "actually",
                                      "certainly", "definitely", "clearly", "simply",   "now",     "easily"};

constexpr StringView kModals[] = {"could",   "would",   "should",   "must",    "shall",  "can't",   "cannot", "couldn't", "won't",
                                  "wouldn't", "shouldn't", "mustn't", "shan't",  "i'll",   "you'll",  "he'll",  "she'll",   "it'll",
                                  "we'll",   "they'll", "that'll",  "who'll"};
constexpr StringView kAmbiguousModals[] = {"can", "will", "may", "might"};
constexpr StringView kHaveForms[] = {"have",   "has",     "had",      "having",   "haven't",  "hasn't",  "hadn't", "i've",
                                     "you've", "we've",   "they've",  "could've", "would've", "should've", "might've", "must've", "who've"};
constexpr StringView kNegatedDo[] = {"don't", "doesn't", "didn't"};
constexpr StringView kDoForms[] = {"do", "does", "did"};
constexpr StringView kBeForms[] = {"is",   "are",   "was",    "were",   "be",    "been",    "am",      "it's",   "that's", "he's",
                                   "she's", "isn't", "aren't", "wasn't", "weren't", "i'm",  "you're",  "we're",  "they're", "what's",
                                   "way",  "far"};
constexpr StringView kLabelNouns[] = {"vitamin", "plan",    "grade",   "type",   "class", "option",   "part",   "section", "point",  "hepatitis",
                                      "appendix", "exhibit", "figure",  "table",  "step",  "level",    "group",  "version", "model",  "series",
                                      "category", "side",    "team",    "player", "item",  "case",     "schedule", "phase", "route",  "gate",
                                      "zone",    "column",  "row",     "block",  "panel", "terminal", "building", "wing",  "unit",   "vector",
                                      "matrix",  "set",     "variable", "letter", "note",  "key",      "from",   "to",    "or",     "and"};

// base, past, past participle. Only verbs whose past or participle can be told from the base form by its spelling.
constexpr IrregularVerb kVerbs[] = {
    {"arise", "arose", "arisen"},
    {"awake", "awoke", "awoken"},
    {"become", "became", "become"},
    {"begin", "began", "begun"},
    {"bend", "bent", "bent"},
    {"bite", "bit", "bitten", kNotAfterModal | kNotAfterDo | kNotAfterHave},   // ("a bit", and "have bit" is accepted)
    {"bleed", "bled", "bled"},
    {"blow", "blew", "blown"},
    {"break", "broke", "broken"},
    {"breed", "bred", "bred"},
    {"bring", "brought", "brought"},
    {"build", "built", "built"},
    {"buy", "bought", "bought"},
    {"catch", "caught", "caught"},
    {"choose", "chose", "chosen"},
    {"cling", "clung", "clung"},
    {"come", "came", "come"},
    {"creep", "crept", "crept"},
    {"deal", "dealt", "dealt"},
    {"dig", "dug", "dug"},
    {"do", "did", "done"},
    {"draw", "drew", "drawn"},
    {"drink", "drank", "drunk"},
    {"drive", "drove", "driven"},
    {"eat", "ate", "eaten"},
    {"fall", "fell", "fallen", kNotAfterModal},   // (to fell a tree)
    {"feed", "fed", "fed"},
    {"feel", "felt", "felt"},
    {"fight", "fought", "fought"},
    {"find", "found", "found", kNotAfterModal | kNotAfterDo},   // (to found a company)
    {"flee", "fled", "fled"},
    {"fling", "flung", "flung"},
    {"fly", "flew", "flown"},
    {"forbid", "forbade", "forbidden"},
    {"foresee", "foresaw", "foreseen"},
    {"forget", "forgot", "forgotten", kNotAfterHave},   // ("have forgot" is accepted)
    {"forgive", "forgave", "forgiven"},
    {"freeze", "froze", "frozen"},
    {"get", "got", "gotten", kNotAfterHave},   // ("have got")
    {"give", "gave", "given"},
    {"go", "went", "gone"},
    {"grind", "ground", "ground", kNotAfterModal | kNotAfterDo},   // (to ground a plane)
    {"grow", "grew", "grown"},
    {"have", "had", "had"},
    {"hear", "heard", "heard"},
    {"hide", "hid", "hidden", kNotAfterHave},
    {"hold", "held", "held"},
    {"keep", "kept", "kept"},
    {"kneel", "knelt", "knelt"},
    {"know", "knew", "known"},
    {"lay", "laid", "laid"},
    {"lead", "led", "led"},
    {"leave", "left", "left", kNotAfterModal | kNotAfterDo},   // ("will left-align", "the left")
    {"lend", "lent", "lent"},
    {"lose", "lost", "lost"},
    {"make", "made", "made"},
    {"mean", "meant", "meant"},
    {"meet", "met", "met"},
    {"mistake", "mistook", "mistaken", kNotAfterModal},   // (mistaken is an adjective: only "mistook" is used)
    {"outdo", "outdid", "outdone"},
    {"outgrow", "outgrew", "outgrown"},
    {"overcome", "overcame", "overcome"},
    {"oversee", "oversaw", "overseen"},
    {"overtake", "overtook", "overtaken"},
    {"overthrow", "overthrew", "overthrown"},
    {"partake", "partook", "partaken"},
    {"pay", "paid", "paid"},
    {"redo", "redid", "redone"},
    {"retake", "retook", "retaken"},
    {"rewrite", "rewrote", "rewritten"},
    {"ride", "rode", "ridden"},
    {"ring", "rang", "rung"},
    {"rise", "rose", "risen", kNotAfterModal | kNotAfterDo | kNotAfterHave},   // (a rose)
    {"run", "ran", "run"},
    {"say", "said", "said"},
    {"see", "saw", "seen", kNotAfterModal},   // (to saw wood)
    {"seek", "sought", "sought"},
    {"sell", "sold", "sold"},
    {"send", "sent", "sent"},
    {"shake", "shook", "shaken"},
    {"shoot", "shot", "shot"},
    {"shrink", "shrank", "shrunk"},
    {"sing", "sang", "sung"},
    {"sink", "sank", "sunk"},
    {"sit", "sat", "sat"},
    {"sleep", "slept", "slept"},
    {"slide", "slid", "slid"},
    {"speak", "spoke", "spoken"},
    {"spend", "spent", "spent"},
    {"spin", "spun", "spun"},
    {"spring", "sprang", "sprung"},
    {"stand", "stood", "stood"},
    {"steal", "stole", "stolen"},
    {"stick", "stuck", "stuck"},
    {"sting", "stung", "stung"},
    {"stink", "stank", "stunk"},
    {"strike", "struck", "struck"},
    {"swear", "swore", "sworn"},
    {"sweep", "swept", "swept"},
    {"swim", "swam", "swum"},
    {"swing", "swung", "swung"},
    {"take", "took", "taken"},
    {"teach", "taught", "taught"},
    {"tear", "tore", "torn"},
    {"tell", "told", "told"},
    {"think", "thought", "thought"},
    {"throw", "threw", "thrown"},
    {"undergo", "underwent", "undergone"},
    {"understand", "understood", "understood"},
    {"undertake", "undertook", "undertaken"},
    {"undo", "undid", "undone"},
    {"wake", "woke", "woken"},
    {"wear", "wore", "worn"},
    {"weave", "wove", "woven"},
    {"weep", "wept", "wept"},
    {"win", "won", "won"},
    {"withdraw", "withdrew", "withdrawn"},
    {"write", "wrote", "written"},
};

struct Pair {
  StringView from, to;
};
constexpr Pair kAuxiliaryBases[] = {{"is", "be"}, {"are", "be"}, {"am", "be"}, {"was", "be"}, {"were", "be"}, {"has", "have"}, {"does", "do"}, {"goes", "go"}};

// What each kind of subject turns a wrong form into.
constexpr Pair kAgreeI[] = {{"is", "am"}, {"are", "am"}, {"has", "have"}, {"does", "do"}, {"doesn't", "don't"}, {"isn't", "am not"}, {"hasn't", "haven't"}};
constexpr Pair kAgreeThird[] = {{"are", "is"},        {"have", "has"},     {"do", "does"}, {"don't", "doesn't"},
                                {"aren't", "isn't"}, {"haven't", "hasn't"}, {"am", "is"}};
constexpr Pair kAgreePlural[] = {{"is", "are"},        {"was", "were"},       {"has", "have"},     {"does", "do"}, {"doesn't", "don't"},
                                 {"isn't", "aren't"}, {"wasn't", "weren't"}, {"hasn't", "haven't"}, {"am", "are"}};

template <uint64_t N>
StringView look_up(StringView word, const Pair (&pairs)[N]) {
  for (const Pair& pair : pairs)
    if (pair.from == word) return pair.to;
  return StringView();
}

constexpr StringView kComparatives[] = {"better",   "worse",     "easier",  "simpler", "happier", "nicer",  "prettier", "funnier",
                                        "healthier", "friendlier", "busier", "angrier", "luckier", "uglier", "sillier",  "lazier"};
constexpr StringView kSuperlatives[] = {"best",      "worst",      "easiest", "simplest", "happiest", "nicest", "prettiest", "funniest",
                                        "healthiest", "friendliest", "busiest", "angriest", "luckiest", "ugliest", "silliest", "laziest",
                                        "biggest",   "smallest",   "largest", "fastest",  "slowest",  "oldest", "youngest",  "tallest",
                                        "strongest", "weakest",    "cheapest", "smartest", "quickest", "greatest", "hardest", "highest", "lowest"};
// Comparatives that may rightly follow "more" as a number word ("we need more smaller files"): only a slip where no noun follows.
constexpr StringView kMeasureComparatives[] = {"bigger", "smaller", "larger",  "faster",  "slower",  "older",   "younger", "taller", "stronger",
                                               "weaker", "cheaper", "smarter", "quicker", "greater", "harder",  "higher",  "lower"};
constexpr StringView kTakesThan[] = {"more",   "less",   "better",  "worse",   "rather",  "greater", "fewer",  "bigger", "smaller",
                                     "larger", "higher", "lower",   "faster",  "slower",  "older",   "younger", "taller", "stronger",
                                     "weaker", "cheaper", "easier", "harder",  "longer",  "shorter", "other",  "different"};
constexpr StringView kTakesToo[] = {"much", "many", "late", "early", "big", "small", "hard", "easy", "high", "old", "young", "far",
                                    "soon", "expensive", "difficult", "hot", "cold", "bad", "good", "tired"};
constexpr StringView kMayRepeat[] = {"had",  "that", "ha",   "bye",  "no",    "so",   "very", "really", "blah", "yada", "knock", "there",
                                     "now",  "hear", "win",  "tut",  "bora",  "pom",  "cha",  "can",    "chop", "night", "boo",  "ta",
                                     "go",   "hip",  "la",   "yo",   "tsk",   "mm",   "ho",   "aye",    "never", "long", "far",   "many",
                                     "much", "wait", "yes",  "oh",   "ok",    "okay", "please", "sorry", "hey",  "well",
                                     "na",   "da",   "wow",  "tick", "choo"};

// --- sounds

// Initialisms that begin with a consonant letter whose name begins with a vowel sound ("an FBI agent", "an MRI").
constexpr StringView kVowelInitialisms[] = {
    "fbi", "mri", "html", "http", "https", "mp3", "mp4", "sms", "suv",  "mba", "nba",  "nfl", "nhl", "ngo", "hiv", "xml",  "rss", "hr",
    "mvp", "lcd", "led",  "ssd",  "ssh",   "ssl", "sd",  "npc", "fm",   "fps", "rpg",  "mmo", "hdmi", "hd", "hdd", "lgbt", "lgbtq", "md",
    "mc",  "mit", "nsa",  "nypd", "nyc",   "rv",  "rn",  "rsvp", "sos", "std", "sdk",  "sla", "smtp", "snmp", "ftp", "fyi", "fda", "fcc",
    "hp",  "hvac", "lp",  "lsd",  "mlb",   "mma", "ncaa", "nda", "npr", "nra", "rc",   "rgb", "rfc", "rna", "rpm", "seo",  "xl",  "xp",
    "xss", "nsfw", "nft", "nlp",  "ml",    "llm", "sso", "svg", "hsa",  "x86", "x64",  "h264", "h265", "rtx", "ssn", "mrna", "sat", "ssid",
};
// Words that begin with a vowel letter but a consonant sound ("a user", "a European", "a one-off").
constexpr StringView kConsonantStarts[] = {"eu",  "ew",  "use", "usa", "usu", "usi", "uti", "uto", "ute", "ura", "ure",
                                           "uri", "uro", "uru", "uku", "ubi", "uga", "ukr", "ufo", "uvu", "unanim"};
constexpr StringView kConsonantWords[] = {"one", "ones", "once", "oneself", "oneness", "onetime"};
// Words whose h is silent ("an hour").
constexpr StringView kSilentH[] = {"hour", "honest", "honor", "honour", "heir"};
// Words both articles are accepted before.
constexpr StringView kEitherStarts[] = {"historic", "historian", "habitual", "heroic", "hotel", "homage", "hallucinat", "hereditary", "hysteric"};
constexpr StringView kEitherWords[] = {"herb", "herbs", "herbal"};

// Letters whose names begin with a vowel sound: A E F H I L M N O R S X.
bool letter_name_starts_with_vowel(char upper) {
  constexpr StringView kLetters = "AEFHILMNORSX";
  return kLetters.contains(upper);
}

// "uni" is "you-nee" (a unit, a university) unless it is "un" before an i (an uninstalled, an unimportant, an unidentified).
Sound uni_sound(StringView word) {
  const StringView rest = word.without_prefix(3);
  if (rest.starts_with('n') || rest.starts_with('m') || rest.starts_with("ll") || rest.starts_with("ro") || rest.starts_with("diom")) return Sound::Vowel;
  if (rest.starts_with('d') && !rest.starts_with("di")) return Sound::Vowel;
  return Sound::Consonant;
}

Sound number_sound(StringView word) {
  uint32_t digits = 0;
  while (digits < word.size() && is_ascii_digit(word[digits])) ++digits;
  if (word[0] == '8') return Sound::Vowel;   // eight, eighty, eight hundred
  if (word[0] != '1') return Sound::Consonant;
  // 11 and 18 (eleven, eighteen); 1 and 10..19 otherwise begin with a consonant; a longer number may be read several ways
  // ("1800": eighteen hundred, one thousand eight hundred).
  if (digits > 2 || (digits < word.size() && word[digits] == ',')) return Sound::Unknown;
  return digits == 2 && (word[1] == '1' || word[1] == '8') ? Sound::Vowel : Sound::Consonant;
}

// --- expressions

constexpr Phrase kPhrases[] = {
    // it's / its
    {"its a", "it's a"},
    {"its an", "it's an"},
    {"its the", "it's the"},
    {"its not", "it's not"},
    {"its been", "it's been"},
    {"its gonna", "it's gonna"},
    {"its going to", "it's going to"},
    {"its okay", "it's okay"},
    {"its ok", "it's ok"},
    {"its too", "it's too"},
    {"its also", "it's also"},
    {"its really", "it's really"},
    {"its always", "it's always"},
    {"its never", "it's never"},
    {"its probably", "it's probably"},
    {"it's own", "its own"},
    // you're / your
    {"your welcome", "you're welcome", "", When::NotBeforeWord},
    {"your a", "you're a"},
    {"your an", "you're an"},
    {"your the", "you're the"},
    {"your not", "you're not"},
    {"your gonna", "you're gonna"},
    {"your going to", "you're going to"},
    {"your kidding", "you're kidding"},
    {"your joking", "you're joking"},
    {"your too", "you're too"},
    {"your also", "you're also"},
    {"your probably", "you're probably"},
    {"your always", "you're always"},
    {"your never", "you're never"},
    {"you're own", "your own"},
    // there / their / they're
    {"their is", "there is"},
    {"their are", "there are"},
    {"their was", "there was"},
    {"their were", "there were"},
    {"their isn't", "there isn't"},
    {"their aren't", "there aren't"},
    {"their wasn't", "there wasn't"},
    {"their weren't", "there weren't"},
    {"their not", "they're not"},
    {"their gonna", "they're gonna"},
    {"their going to", "they're going to"},
    {"there own", "their own"},
    {"they're own", "their own"},
    // verb forms
    {"use to", "used to", "", When::AfterClauseSubject},
    {"suppose to", "supposed to", "", When::AfterBe},
    // number
    {"a women", "a woman"},
    {"this women", "this woman"},
    {"these kind of", "this kind of", "these kinds of"},
    {"those kind of", "that kind of", "those kinds of"},
    {"these type of", "this type of", "these types of"},
    {"those type of", "that type of", "those types of"},
    {"these sort of", "this sort of", "these sorts of"},
    {"those sort of", "that sort of", "those sorts of"},
    // words that sound alike
    {"loose weight", "lose weight"},
    {"loosing weight", "losing weight"},
    {"loose my", "lose my"},
    {"for all intensive purposes", "for all intents and purposes"},
    {"peak my interest", "pique my interest"},
    {"peaked my interest", "piqued my interest"},
    {"sneak peak", "sneak peek"},
    {"per say", "per se"},
    {"wreck havoc", "wreak havoc"},
    {"tow the line", "toe the line"},
    {"nip it in the butt", "nip it in the bud"},
    {"one in the same", "one and the same"},
    {"case and point", "case in point"},
    {"by in large", "by and large"},
    {"baited breath", "bated breath"},
    {"free reign", "free rein"},
    {"mute point", "moot point"},
    {"piece of mind", "peace of mind"},
    {"slight of hand", "sleight of hand"},
    {"all of the sudden", "all of a sudden"},
    {"extract revenge", "exact revenge"},
    {"do diligence", "due diligence"},
    {"deep seeded", "deep-seated"},
    {"beckon call", "beck and call"},
    {"escape goat", "scapegoat"},
    {"statue of limitations", "statute of limitations"},
    {"make due", "make do"},
    {"bare with me", "bear with me"},
    {"on tender hooks", "on tenterhooks"},
    {"wet your appetite", "whet your appetite"},
    {"chalk full", "chock-full"},
    {"hunger pains", "hunger pangs"},
    {"worse comes to worse", "worst comes to worst"},
    {"doggy dog world", "dog-eat-dog world"},
    {"damp squid", "damp squib"},
    {"mind bottling", "mind-boggling"},
    {"pass mustard", "pass muster"},
    {"scott free", "scot-free"},
    {"irregardless", "regardless"},
};

}  // namespace

Person person_of(StringView word) {
  if (word == "i") return Person::I;
  if (word == "you") return Person::You;
  if (word == "he" || word == "she" || word == "it") return Person::ThirdSingular;
  if (word == "we" || word == "they") return Person::Plural;
  if (word == "these" || word == "those") return Person::Demonstrative;
  return Person::None;
}

StringView agreeing_verb(Person subject, StringView verb) {
  switch (subject) {
    case Person::I: return look_up(verb, kAgreeI);
    case Person::ThirdSingular: return look_up(verb, kAgreeThird);
    case Person::You:
    case Person::Plural:
    case Person::Demonstrative: return look_up(verb, kAgreePlural);
    case Person::None: break;
  }
  return StringView();
}

bool is_clause_opener(StringView word) { return in_list(word, kClauseOpeners); }
bool is_abbreviation(StringView word) { return in_list(word, kAbbreviations); }
bool is_mid_adverb(StringView word) { return in_list(word, kMidAdverbs); }
bool is_modal(StringView word) { return in_list(word, kModals); }
bool is_ambiguous_modal(StringView word) { return in_list(word, kAmbiguousModals); }
bool is_have_form(StringView word) { return in_list(word, kHaveForms); }
bool is_negated_do(StringView word) { return in_list(word, kNegatedDo); }
bool is_do_form(StringView word) { return in_list(word, kDoForms); }
bool is_be_form(StringView word) { return in_list(word, kBeForms); }
bool is_label_noun(StringView word) { return in_list(word, kLabelNouns); }
bool is_plain_comparative(StringView word) { return in_list(word, kComparatives); }
bool is_plain_superlative(StringView word) { return in_list(word, kSuperlatives); }
bool is_measure_comparative(StringView word) { return in_list(word, kMeasureComparatives); }
bool takes_than(StringView word) { return in_list(word, kTakesThan); }
bool takes_too(StringView word) { return in_list(word, kTakesToo); }
bool may_repeat(StringView word) { return in_list(word, kMayRepeat); }

const IrregularVerb* verb_with_past(StringView word) {
  for (const IrregularVerb& verb : kVerbs)
    if (verb.past == word && verb.past != verb.base) return &verb;
  return nullptr;
}

const IrregularVerb* verb_with_participle(StringView word) {
  for (const IrregularVerb& verb : kVerbs)
    if (verb.participle == word && verb.participle != verb.base && verb.participle != verb.past) return &verb;
  return nullptr;
}

StringView auxiliary_base(StringView word) { return look_up(word, kAuxiliaryBases); }

Sound first_sound(StringView word) {
  if (word.empty()) return Sound::Unknown;
  const char first = word[0];
  if (is_ascii_digit(first)) return number_sound(word);
  if (!is_ascii_letter(first)) return Sound::Unknown;

  char buffer[kMaxWordBytes + 1];
  if (word.size() > kMaxWordBytes) return Sound::Unknown;
  for (uint64_t i = 0; i < word.size(); ++i) buffer[i] = to_ascii_lower(word[i]);
  const StringView lower(buffer, word.size());

  // A name with digits in it ("x86", "h264", "3D" is handled above) is read letter by letter too, whatever its capitals.
  bool has_digit = false;
  for (char c : lower) has_digit |= is_ascii_digit(c);
  if (has_digit) return in_list(lower, kVowelInitialisms) ? Sound::Vowel : Sound::Unknown;

  // Capitals: a single letter or an initialism, read letter by letter.
  if (is_ascii_upper(first) && (word.size() == 1 || casing_of(word) == Casing::Upper)) {
    if (word.size() == 1) return letter_name_starts_with_vowel(first) ? Sound::Vowel : Sound::Consonant;
    if (in_list(lower, kVowelInitialisms)) return Sound::Vowel;
    // "an API", "an EU"; "a UFO" or "an UMBRELLA", "an FAQ" or "a NASA": the reading decides, and the spelling does not show it.
    if (first == 'U' || letter_name_starts_with_vowel(first)) return is_ascii_vowel(first) && first != 'U' ? Sound::Vowel : Sound::Unknown;
    return Sound::Consonant;
  }
  if (word.size() == 1) return Sound::Unknown;   // a letter named in small type ("a b")
  // An initialism in small type ("an ssh key", "an html page") is as often a word of its own ("ssh!", "he led"): the writer knows.
  if (in_list(lower, kVowelInitialisms)) return Sound::Unknown;

  if (in_list(lower, kEitherWords) || starts_with_any(lower, kEitherStarts)) return Sound::Either;
  if (starts_with_any(lower, kSilentH)) return Sound::Vowel;
  if (in_list(lower, kConsonantWords) || starts_with_any(lower, kConsonantStarts)) return Sound::Consonant;
  if (lower.starts_with("uni")) return uni_sound(lower);
  return is_ascii_vowel(first) ? Sound::Vowel : Sound::Consonant;
}

ArrayView<const Phrase> confused_phrases() { return ArrayView<const Phrase>(kPhrases); }

}  // namespace proofing::english
