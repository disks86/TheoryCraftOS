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

// The stems of words in ten languages besides English, as the algorithms of the Snowball project (https://snowballstem.org/algorithms/) define them.
//
// The texts of an index had their accents taken away before the stems were made, so the words here have none either: the rules for letters with accents can never
// apply and are left out (and a Russian "й" is an "и"). What remains beyond ASCII is ß, æ, ø and the Cyrillic letters.
#include "Knowledge/SearchText.hpp"
#include "Utility/FixedString.hpp"

namespace knowledge {

namespace {

// Endings that are treated alike, with blanks between them. The numbers are for the caller; 0 is none.
struct Group {
  uint8_t number;
  StringView endings;
};
struct Match {
  uint8_t number = 0;
  uint64_t size = 0;
  explicit operator bool() const { return number != 0; }
};

constexpr bool has(StringView letters, StringView letter) { return !letter.empty() && letters.contains(letter); }

// A word while it is worked on. Places are in bytes, always between two letters.
class Stem {
 public:
  Stem(StringView word, StringView vowels) : vowels_(vowels) { (void)text_.append(word); }

  StringView view() const { return text_.view(); }
  uint64_t size() const { return text_.size(); }
  uint64_t in_rv = 0, in_r1 = 0, in_r2 = 0;      // where the regions RV, R1 and R2 begin

  StringView letter(uint64_t at) const {
    if (at >= size()) return {};
    uint64_t end = at + 1;
    while (end < size() && (static_cast<uint8_t>(view()[end]) & 0xC0) == 0x80) ++end;
    return view().substr(at, end - at);
  }
  StringView letter_before(uint64_t end) const {
    uint64_t at = end;
    while (at > 0 && (static_cast<uint8_t>(view()[--at]) & 0xC0) == 0x80) {}
    return view().substr(at, end - at);
  }
  bool vowel(StringView letter) const { return has(vowels_, letter); }
  bool vowel_at(uint64_t at) const { return vowel(letter(at)); }
  // Behind the next letter that is (no) vowel; the end if there is none.
  uint64_t past(bool wanted, uint64_t from) const {
    while (from < size()) {
      const StringView l = letter(from);
      from += l.size();
      if (vowel(l) == wanted) return from;
    }
    return size();
  }
  // Behind the first consonant that follows a vowel.
  uint64_t region_from(uint64_t from) const { return past(false, past(true, from)); }
  void mark_r1_r2() { in_r1 = region_from(0), in_r2 = region_from(in_r1); }
  // With at least three letters before R1.
  void mark_r1_behind_three() {
    uint64_t three = 0;
    for (int i = 0; i < 3 && three < size(); ++i) three += letter(three).size();
    const uint64_t r1 = region_from(0);
    in_r2 = region_from(r1);
    in_r1 = r1 < three ? three : r1;
  }
  // RV as Spanish, Portuguese and Italian have it.
  void mark_rv_romance() {
    const uint64_t second = letter(0).size(), third = second + letter(second).size();
    in_rv = !vowel_at(second) ? past(true, third) : vowel_at(0) ? past(false, third) : third + letter(third).size();
  }

  bool ends(StringView ending) const { return view().ends_with(ending); }
  // The longest of the endings the word has that begins at `limit` or behind it.
  Match longest(ArrayView<const Group> groups, uint64_t limit = 0) const {
    Match best;
    for (const Group& g : groups) {
      StringView rest = g.endings, ending;
      while (rest.next_token(' ', &ending))
        if (ending.size() > best.size && ending.size() + limit <= size() && ends(ending)) best = {g.number, ending.size()};
    }
    return best;
  }
  bool fits(uint64_t ending, uint64_t region) const { return size() - ending >= region; }
  void cut(uint64_t bytes) { text_.truncate(size() - bytes); }
  void replace(uint64_t bytes, StringView with) {
    cut(bytes);
    (void)text_.append(with);
  }
  // Takes an ending away if the word has it and it is in the region.
  bool drop(StringView ending, uint64_t region) {
    if (!ends(ending) || !fits(ending.size(), region)) return false;
    cut(ending.size());
    return true;
  }
  void set(uint64_t at, char c) { text_.set(at, c); }
  // Replaces a letter everywhere.
  void exchange(StringView from, StringView to) {
    const FixedString<kBytes> given = text_;
    text_.truncate(0);
    const StringView g = given.view();
    for (uint64_t at = 0; at < g.size();) {
      const bool same = g.substr(at).starts_with(from);
      (void)text_.append(same ? to : g.substr(at, 1));
      at += same ? from.size() : 1;
    }
  }

 private:
  static constexpr uint64_t kBytes = kMaxWordBytes * 2;      // (a ß becomes two letters, an ending may become a longer one)
  FixedString<kBytes> text_;
  StringView vowels_;
};

// ---- French ---

void french_marks(Stem& w) {      // capital letters are vowels that count as consonants
  for (uint64_t i = 0; i < w.size(); ++i) {
    const char here = w.view()[i], next = i + 1 < w.size() ? w.view()[i + 1] : '\0';
    if (w.vowel_at(i) && (next == 'u' || next == 'i') && w.vowel_at(i + 2)) w.set(i + 1, next == 'u' ? 'U' : 'I');
    else if (w.vowel_at(i) && next == 'y') w.set(i + 1, 'Y');
    else if (here == 'y' && w.vowel_at(i + 1)) w.set(i, 'Y');
    else if (here == 'q' && next == 'u') w.set(i + 1, 'U');
  }
}

bool french_standard(Stem& w) {
  static constexpr Group kEndings[] = {{1, "ance iqUe isme able iste eux ances iqUes ismes ables istes"}, {2, "atrice ateur ation atrices ateurs ations"}, {3, "logie logies"}, {4, "usion ution usions utions"}, {5, "ence ences"},
                                       {6, "ement ements"}, {7, "if ive ifs ives"}, {8, "eaux"}, {9, "aux"}, {10, "euse euses"}, {11, "issement issements"}, {12, "amment"}, {13, "emment"}, {14, "ment ments"}};
  const Match m = w.longest(kEndings);
  const bool r1 = w.fits(m.size, w.in_r1), r2 = w.fits(m.size, w.in_r2), rv = w.fits(m.size, w.in_rv);
  const auto drop_ic = [&w] {
    if (w.ends("ic") && !w.drop("ic", w.in_r2)) w.replace(2, "iqU");
  };
  switch (m.number) {
    case 1: return r2 && (w.cut(m.size), true);
    case 2:
      if (!r2) return false;
      w.cut(m.size);
      drop_ic();
      return true;
    case 3: return r2 && (w.replace(m.size, "log"), true);
    case 4: return r2 && (w.replace(m.size, "u"), true);
    case 5: return r2 && (w.replace(m.size, "ent"), true);
    case 6: {
      if (!rv) return false;
      w.cut(m.size);
      static constexpr Group kBefore[] = {{1, "iv"}, {2, "eus"}, {3, "abl iqU"}};
      const Match b = w.longest(kBefore);
      if (b.number == 1 && w.drop("iv", w.in_r2)) (void)w.drop("at", w.in_r2);
      if (b.number == 2 && !w.drop("eus", w.in_r2) && w.fits(3, w.in_r1)) w.replace(3, "eux");
      if (b.number == 3 && w.fits(3, w.in_r2)) w.cut(3);
      return true;
    }
    case 7:
      if (!r2) return false;
      w.cut(m.size);
      if (w.drop("at", w.in_r2)) drop_ic();
      return true;
    case 8: return w.replace(m.size, "eau"), true;
    case 9: return r1 && (w.replace(m.size, "al"), true);
    case 10: return r2 ? (w.cut(m.size), true) : r1 && (w.replace(m.size, "eux"), true);
    case 11: return r1 && w.size() > m.size && !w.vowel(w.letter_before(w.size() - m.size)) && (w.cut(m.size), true);
    // (these three are adverbs, whose verbs' endings are looked for next)
    case 12: return rv && (w.replace(m.size, "ant"), false);
    case 13: return rv && (w.replace(m.size, "ent"), false);
    case 14: {
      const StringView before = w.letter_before(w.size() - m.size);
      if (w.vowel(before) && w.fits(m.size + before.size(), w.in_rv)) w.cut(m.size);
      return false;
    }
    default: return false;
  }
}

bool french_verb(Stem& w) {
  static constexpr Group kWithI[] = {{1, "i ie ies ir ira irai iraIent irais irait iras irent irez iriez irions irons iront is issaIent issais issait issant issante issantes issants isse issent isses issez issiez issions issons it"}};
  const Match i = w.longest(kWithI, w.in_rv);
  if (i) {
    const StringView before = w.letter_before(w.size() - i.size);
    if (w.fits(i.size + before.size(), w.in_rv) && !before.empty() && !w.vowel(before)) return w.cut(i.size), true;
  }
  static constexpr Group kOthers[] = {{1, "ions"}, {2, "er era erai eraIent erais erait eras erez eriez erions erons eront ez iez"}, {3, "a ai aIent ais ait ant ante antes ants as asse assent asses assiez assions"}};
  const Match m = w.longest(kOthers, w.in_rv);
  if (!m || (m.number == 1 && !w.fits(m.size, w.in_r2))) return false;
  w.cut(m.size);
  if (m.number == 3) (void)w.drop("e", w.in_rv);
  return true;
}

void french(Stem& w) {
  french_marks(w);
  w.mark_r1_r2();
  const uint64_t third = w.letter(0).size() + w.letter(w.letter(0).size()).size();
  if (w.vowel_at(0) && w.vowel_at(w.letter(0).size()) && third < w.size()) w.in_rv = third + w.letter(third).size();
  else if (w.view().starts_with("par") || w.view().starts_with("col") || w.view().starts_with("tap")) w.in_rv = 3;
  else w.in_rv = w.past(true, w.letter(0).size());
  if (french_standard(w) || french_verb(w)) {
    if (w.ends("Y")) w.replace(1, "i");
  } else {
    if (w.ends("s") && w.size() > 1 && !has("aious", w.letter_before(w.size() - 1))) w.cut(1);
    static constexpr Group kEndings[] = {{1, "ion"}, {2, "ier Ier"}, {3, "e"}};
    const Match m = w.longest(kEndings, w.in_rv);
    if (m.number == 1) {
      const StringView before = w.letter_before(w.size() - 3);
      if (w.fits(3, w.in_r2) && w.fits(4, w.in_rv) && (before == "s" || before == "t")) w.cut(3);
    } else if (m.number == 2) {
      w.replace(3, "i");
    } else if (m.number == 3) {
      w.cut(1);
    }
  }
  static constexpr Group kDoubles[] = {{1, "enn onn ett ell eill"}};
  if (w.longest(kDoubles)) w.cut(1);
}

// ---- Spanish, Portuguese, Italian ---

// "-amente", "-mente", "-idad" and what may stand before them. `ending` is the one the word has.
void drop_before_amente(Stem& w, StringView fourth) {
  static constexpr StringView kBefore[] = {"os", "ic"};
  if (w.drop("iv", w.in_r2)) {
    (void)w.drop("at", w.in_r2);
    return;
  }
  for (const StringView b : kBefore)
    if (w.drop(b, w.in_r2)) return;
  (void)w.drop(fourth, w.in_r2);
}
bool drop_any(Stem& w, StringView endings, uint64_t region) {
  const Group group[] = {{1, endings}};
  const Match m = w.longest(group);
  if (!m || !w.fits(m.size, region)) return false;
  w.cut(m.size);
  return true;
}

bool spanish_standard(Stem& w) {
  static constexpr Group kEndings[] = {{1, "anza anzas ico ica icos icas ismo ismos able ables ible ibles ista istas oso osa osos osas amiento amientos imiento imientos"},
                                       {2, "adora ador adoras adores aciones ante antes ancia ancias"}, {3, "uciones"}, {4, "encia encias"}, {5, "amente"}, {6, "mente"}, {7, "idad idades"}, {8, "iva ivo ivas ivos"}};
  const Match m = w.longest(kEndings);
  if (!m || !w.fits(m.size, m.number == 5 ? w.in_r1 : w.in_r2)) return false;
  w.cut(m.size);
  switch (m.number) {
    case 2: (void)w.drop("ic", w.in_r2); break;
    case 3: w.replace(0, "u"); break;
    case 4: w.replace(0, "ente"); break;
    case 5: drop_before_amente(w, "ad"); break;
    case 6: (void)drop_any(w, "ante able ible", w.in_r2); break;
    case 7: (void)drop_any(w, "abil ic iv", w.in_r2); break;
    case 8: (void)w.drop("at", w.in_r2); break;
    default: break;
  }
  return true;
}

void spanish(Stem& w) {
  w.mark_rv_romance();
  w.mark_r1_r2();
  static constexpr Group kPronouns[] = {{1, "me se sela selo selas selos la le lo las les los nos"}};
  if (const Match p = w.longest(kPronouns)) {
    Stem verb = w;
    verb.cut(p.size);
    static constexpr Group kForms[] = {{1, "ando iendo ar er ir"}, {2, "yendo"}};
    const Match f = verb.longest(kForms);
    if (f && verb.fits(f.size, w.in_rv) && (f.number == 1 || verb.letter_before(verb.size() - f.size) == "u")) w.cut(p.size);
  }
  const auto verbs = [&w] {
    static constexpr Group kWithY[] = {{1, "ya ye yan yen yeron yendo yo yas yes yais yamos"}};
    if (const Match y = w.longest(kWithY, w.in_rv); y && w.letter_before(w.size() - y.size) == "u") return w.cut(y.size);
    static constexpr Group kOthers[] = {{1, "en es emos"},
                                        {2, "aremos eremos iremos ara iera ad ed id ase iese aste iste an aban aran ieran asen iesen aron ieron ado ido ando iendo ar er ir as abas aras ieras ases ieses abais arais ierais aseis ieseis "
                                            "asteis isteis ados idos amos imos aba ada ida adas idas"}};
    const Match m = w.longest(kOthers, w.in_rv);
    if (!m) return;
    w.cut(m.size);
    if (m.number == 1 && w.ends("gu")) w.cut(1);
  };
  if (!spanish_standard(w)) verbs();
  static constexpr Group kLast[] = {{1, "os a o"}, {2, "e"}};
  const Match m = w.longest(kLast);
  if (!m || !w.fits(m.size, w.in_rv)) return;
  w.cut(m.size);
  if (m.number == 2 && w.ends("gu") && w.fits(1, w.in_rv)) w.cut(1);
}

bool portuguese_standard(Stem& w) {
  static constexpr Group kEndings[] = {{1, "eza ezas ico ica icos icas ismo ismos ista istas oso osa osos osas amento amentos imento imentos adora ador adoras adores ante antes"},
                                       {2, "logia logias"}, {3, "amente"}, {4, "mente"}, {5, "idade idades"}, {6, "iva ivo ivas ivos"}, {7, "ira iras"}};
  const Match m = w.longest(kEndings);
  if (m.number == 7) {
    if (!w.fits(m.size, w.in_rv) || w.letter_before(w.size() - m.size) != "e") return false;
    w.replace(m.size, "ir");
    return true;
  }
  if (!m || !w.fits(m.size, m.number == 3 ? w.in_r1 : w.in_r2)) return false;
  w.cut(m.size);
  switch (m.number) {
    case 2: w.replace(0, "log"); break;
    case 3: drop_before_amente(w, "ad"); break;
    case 4: (void)drop_any(w, "ante avel", w.in_r2); break;
    case 5: (void)drop_any(w, "abil ic iv", w.in_r2); break;
    case 6: (void)w.drop("at", w.in_r2); break;
    default: break;
  }
  return true;
}

void portuguese(Stem& w) {
  w.mark_rv_romance();
  w.mark_r1_r2();
  const auto verbs = [&w] {
    static constexpr Group kEndings[] = {{1, "ada ida ia aria eria iria ara era ira ava asse esse isse aste este iste ei arei erei irei am iam ariam eriam iriam aram eram iram avam em arem erem irem assem essem issem ado ido ando endo indo "
                                             "ar er ir as adas idas ias arias erias irias aras eras iras avas es ardes erdes irdes ares eres ires asses esses isses astes estes istes is ais eis areis ereis ireis ados idos amos emos aremos eremos "
                                             "iremos imos armos ermos irmos eu iu ou"}};
    const Match m = w.longest(kEndings, w.in_rv);
    if (m) w.cut(m.size);
    return static_cast<bool>(m);
  };
  if (portuguese_standard(w) || verbs()) {
    if (w.ends("ci") && w.fits(1, w.in_rv)) w.cut(1);
  } else {
    (void)drop_any(w, "os a i o", w.in_rv);
  }
  if (w.drop("e", w.in_rv) && (w.ends("gu") || w.ends("ci")) && w.fits(1, w.in_rv)) w.cut(1);
}

bool italian_standard(Stem& w) {
  static constexpr Group kEndings[] = {{1, "anza anze ico ici ica ice iche ichi ismo ismi abile abili ibile ibili ista iste isti oso osi osa ose mente atrice atrici ante anti"}, {2, "azione azioni atore atori"}, {3, "logia logie"},
                                       {4, "uzione uzioni usione usioni"}, {5, "enza enze"}, {6, "amento amenti imento imenti"}, {7, "amente"}, {8, "ivo ivi iva ive"}};
  const Match m = w.longest(kEndings);
  if (!m || !w.fits(m.size, m.number == 6 ? w.in_rv : m.number == 7 ? w.in_r1 : w.in_r2)) return false;
  w.cut(m.size);
  switch (m.number) {
    case 2: (void)w.drop("ic", w.in_r2); break;
    case 3: w.replace(0, "log"); break;
    case 4: w.replace(0, "u"); break;
    case 5: w.replace(0, "ente"); break;
    case 7: drop_before_amente(w, "abil"); break;
    case 8:
      if (w.drop("at", w.in_r2)) (void)w.drop("ic", w.in_r2);
      break;
    default: break;
  }
  return true;
}

void italian(Stem& w) {
  for (uint64_t i = 0; i + 1 < w.size(); ++i)
    if (w.view()[i] == 'q' && w.view()[i + 1] == 'u') w.set(i + 1, 'U');
  for (uint64_t i = 0; i + 2 < w.size(); ++i) {
    const char next = w.view()[i + 1];
    if (!w.vowel_at(i) || !(next == 'u' || next == 'i') || !w.vowel_at(i + 2)) continue;
    w.set(i + 1, next == 'u' ? 'U' : 'I');
  }
  w.mark_rv_romance();
  w.mark_r1_r2();
  static constexpr Group kPronouns[] = {{1, "ci gli la le li lo mi ne si ti vi sene gliela gliele glieli glielo gliene mela mele meli melo mene tela tele teli telo tene cela cele celi celo cene vela vele veli velo vene"}};
  if (const Match p = w.longest(kPronouns)) {
    Stem verb = w;
    verb.cut(p.size);
    static constexpr Group kForms[] = {{1, "ando endo"}, {2, "ar er ir"}};
    const Match f = verb.longest(kForms);
    if (f && verb.fits(f.size, w.in_rv)) w.replace(p.size, f.number == 1 ? "" : "e");
  }
  if (!italian_standard(w)) {
    static constexpr Group kVerbs[] = {{1, "ammo ando ano are arono asse assero assi assimo ata ate ati ato ava avamo avano avate avi avo emmo enda ende endi endo erai eranno ere erebbe erebbero erei eremmo eremo ereste eresti erete erono "
                                           "essero ete eva evamo evano evate evi evo Yamo iamo immo irai iranno ire irebbe irebbero irei iremmo iremo ireste iresti irete irono isca iscano isce isci isco iscono issero ita ite iti ito iva ivamo "
                                           "ivano ivate ivi ivo ono uta ute uti uto ar ir"}};
    if (const Match m = w.longest(kVerbs, w.in_rv)) w.cut(m.size);
  }
  if (has("aeio", w.letter_before(w.size())) && w.fits(1, w.in_rv)) {
    w.cut(1);
    (void)w.drop("i", w.in_rv);
  }
  if ((w.ends("ch") || w.ends("gh")) && w.fits(2, w.in_rv)) w.cut(1);
}

// ---- German, Dutch ---

void german(Stem& w) {
  w.exchange("ß", "ss");
  for (uint64_t i = 0; i + 2 < w.size(); ++i) {
    const char next = w.view()[i + 1];
    if (!w.vowel_at(i) || !(next == 'u' || next == 'y') || !w.vowel_at(i + 2)) continue;
    w.set(i + 1, next == 'u' ? 'U' : 'Y');
  }
  w.mark_r1_behind_three();
  {
    static constexpr Group kEndings[] = {{1, "em ern er"}, {2, "e en es"}, {3, "s"}};
    const Match m = w.longest(kEndings);
    if (m && w.fits(m.size, w.in_r1) && (m.number != 3 || has("bdfghklmnrt", w.letter_before(w.size() - 1)))) {
      w.cut(m.size);
      if (m.number == 2 && w.ends("niss")) w.cut(1);
    }
  }
  {
    static constexpr Group kEndings[] = {{1, "en er est"}, {2, "st"}};
    const Match m = w.longest(kEndings);
    if (m && w.fits(m.size, w.in_r1)) {
      uint64_t letters = 0;
      for (uint64_t at = 0; at < w.size() - m.size; ++letters) at += w.letter(at).size();
      if (m.number == 1 || (letters >= 4 && has("bdfghklmnt", w.letter_before(w.size() - 2)))) w.cut(m.size);
    }
  }
  static constexpr Group kEndings[] = {{1, "end ung"}, {2, "ig ik isch"}, {3, "lich heit"}, {4, "keit"}};
  const Match m = w.longest(kEndings);
  if (!m || !w.fits(m.size, w.in_r2)) return;
  const auto after_e = [&w](uint64_t ending) { return w.letter_before(w.size() - ending) == "e"; };
  if (m.number == 2 && after_e(m.size)) return;
  w.cut(m.size);
  if (m.number == 1 && w.ends("ig") && !after_e(2)) (void)w.drop("ig", w.in_r2);
  if (m.number == 3) (void)(w.drop("er", w.in_r1) || w.drop("en", w.in_r1));
  if (m.number == 4) (void)drop_any(w, "lich ig", w.in_r2);
}

void dutch(Stem& w) {
  if (w.view().starts_with('y')) w.set(0, 'Y');
  for (uint64_t i = 0; i + 1 < w.size(); ++i) {
    const char next = w.view()[i + 1];
    if (w.vowel_at(i) && next == 'i' && w.vowel_at(i + 2)) w.set(i + 1, 'I');
    else if (w.vowel_at(i) && next == 'y') w.set(i + 1, 'Y');
  }
  w.mark_r1_behind_three();
  const auto undouble = [&w] {
    if (w.ends("kk") || w.ends("dd") || w.ends("tt")) w.cut(1);
  };
  const auto consonant_before = [&w](uint64_t ending) { return w.size() > ending && !w.vowel(w.letter_before(w.size() - ending)); };
  bool e_found = false;
  const auto drop_e = [&] {
    e_found = w.ends("e") && w.fits(1, w.in_r1) && consonant_before(1);
    if (!e_found) return;
    w.cut(1);
    undouble();
  };
  const auto drop_en = [&](uint64_t size) {
    if (!w.fits(size, w.in_r1) || !consonant_before(size) || w.view().first(w.size() - size).ends_with("gem")) return;
    w.cut(size);
    undouble();
  };
  static constexpr Group kFirst[] = {{1, "heden"}, {2, "en ene"}, {3, "s se"}};
  const Match m = w.longest(kFirst);
  if (m.number == 1 && w.fits(m.size, w.in_r1)) w.replace(m.size, "heid");
  if (m.number == 2) drop_en(m.size);
  if (m.number == 3 && w.fits(m.size, w.in_r1) && consonant_before(m.size) && w.letter_before(w.size() - m.size) != "j") w.cut(m.size);
  drop_e();
  if (w.ends("heid") && w.fits(4, w.in_r2) && w.letter_before(w.size() - 4) != "c") {
    w.cut(4);
    if (w.ends("en")) drop_en(2);
  }
  static constexpr Group kLast[] = {{1, "end ing"}, {2, "ig"}, {3, "lijk"}, {4, "baar"}, {5, "bar"}};
  const Match l = w.longest(kLast);
  if (l && w.fits(l.size, w.in_r2)) {
    const auto drop_ig = [&w] {
      if (!w.ends("ig") || !w.fits(2, w.in_r2) || w.letter_before(w.size() - 2) == "e") return false;
      w.cut(2);
      return true;
    };
    if (l.number == 1) {
      w.cut(l.size);
      if (!drop_ig()) undouble();
    } else if (l.number == 2) {
      (void)drop_ig();
    } else if (l.number != 5 || e_found) {
      w.cut(l.size);
      if (l.number == 3) drop_e();
    }
  }
  // "maan" is "man"
  const uint64_t n = w.size();
  if (n >= 4) {
    const StringView t = w.view();
    const char last = t[n - 1], twice = t[n - 2];
    if (last != 'I' && !w.vowel(w.letter_before(n)) && static_cast<uint8_t>(last) < 0x80 && twice == t[n - 3] && (twice == 'a' || twice == 'e' || twice == 'o' || twice == 'u') && !w.vowel(w.letter_before(n - 3))) {
      w.cut(2);
      const char kept[] = {last};
      w.replace(0, StringView(kept, 1));
    }
  }
}

// ---- Swedish, Norwegian, Danish ---

void swedish(Stem& w) {
  w.mark_r1_behind_three();
  static constexpr Group kEndings[] = {{1, "a arna erna heterna orna ad e ade ande arne are aste en anden aren heten ern ar er heter or as arnas ernas ornas es ades andes ens arens hetens erns at andet het ast"}, {2, "s"}};
  const Match m = w.longest(kEndings, w.in_r1);
  if (m.number == 1 || (m.number == 2 && has("bcdfghjklmnoprtvy", w.letter_before(w.size() - 1)))) w.cut(m.size);
  static constexpr Group kPairs[] = {{1, "dd gd nn dt gt kt tt"}};
  if (w.longest(kPairs, w.in_r1)) w.cut(1);
  static constexpr Group kLast[] = {{1, "lig ig els"}, {2, "fullt"}};
  const Match l = w.longest(kLast, w.in_r1);
  if (l) w.cut(l.number == 1 ? l.size : 1);
}

void norwegian(Stem& w) {
  w.mark_r1_behind_three();
  static constexpr Group kEndings[] = {{1, "a e ede ande ende ane ene hetene en heten ar er heter as es edes endes enes hetenes ens hetens ers ets et het ast"}, {2, "s"}, {3, "erte ert"}};
  const Match m = w.longest(kEndings, w.in_r1);
  if (m.number == 1) w.cut(m.size);
  if (m.number == 2) {
    const StringView before = w.letter_before(w.size() - 1), earlier = w.letter_before(w.size() - 1 - before.size());
    if (has("bcdfghjlmnoprtvyz", before) || (before == "k" && !earlier.empty() && !w.vowel(earlier))) w.cut(1);
  }
  if (m.number == 3) w.replace(m.size, "er");
  static constexpr Group kPairs[] = {{1, "dt vt"}};
  if (w.longest(kPairs, w.in_r1)) w.cut(1);
  static constexpr Group kLast[] = {{1, "leg eleg ig eig lig elig els lov elov slov hetslov"}};
  if (const Match l = w.longest(kLast, w.in_r1)) w.cut(l.size);
}

void danish(Stem& w) {
  w.mark_r1_behind_three();
  static constexpr Group kEndings[] = {{1, "hed ethed ered e erede ende erende ene erne ere en heden eren er heder erer heds es endes erendes enes ernes eres ens hedens erens ers ets erets et eret"}, {2, "s"}};
  const Match m = w.longest(kEndings, w.in_r1);
  if (m.number == 1 || (m.number == 2 && has("abcdfghjklmnoprtvyz", w.letter_before(w.size() - 1)))) w.cut(m.size);
  const auto drop_pair = [&w] {
    static constexpr Group kPairs[] = {{1, "gd dt gt kt"}};
    if (w.longest(kPairs, w.in_r1)) w.cut(1);
  };
  drop_pair();
  if (w.ends("igst")) w.cut(2);
  static constexpr Group kLast[] = {{1, "ig lig elig els"}, {2, "løst"}};
  const Match l = w.longest(kLast, w.in_r1);
  if (l.number == 1) {
    w.cut(l.size);
    drop_pair();
  } else if (l.number == 2) {
    w.cut(1);
  }
  const StringView last = w.letter_before(w.size());
  if (w.fits(last.size(), w.in_r1) && has("bcdfghjklmnpqrstvwxz", last) && w.view().first(w.size() - last.size()).ends_with(last)) w.cut(last.size());
}

// ---- Russian ---

void russian(Stem& w) {
  w.in_rv = w.past(true, 0);
  w.mark_r1_r2();
  const uint64_t rv = w.in_rv;
  // Some endings count only behind an "а" or a "я".
  const auto behind_a = [&w, rv](uint64_t ending) {
    const StringView before = w.letter_before(w.size() - ending);
    return (before == "а" || before == "я") && w.fits(ending + before.size(), rv);
  };
  const auto cut_one = [&](ArrayView<const Group> groups) {      // the second group is the one that needs it
    const Match m = w.longest(groups, rv);
    if (!m || (m.number == 2 && !behind_a(m.size))) return false;
    w.cut(m.size);
    return true;
  };
  static constexpr Group kGerunds[] = {{1, "ив ивши ившись ыв ывши ывшись"}, {2, "в вши вшись"}};
  if (!cut_one(kGerunds)) {
    static constexpr Group kReflexive[] = {{1, "ся сь"}}, kAdjectives[] = {{1, "ее ие ые ое ими ыми ем им ым ом его ого ему ому их ых ую юю ая яя ою ею"}}, kParticiples[] = {{1, "ивш ывш ующ"}, {2, "ем нн вш ющ щ"}},
                           kVerbs[] = {{1, "ила ыла ена ите или ыли ил ыл им ым ен ило ыло ено ят ует уют ит ыт ены ить ыть ишь ую ю"}, {2, "ла на ете ли л ем н ло но ет ют ны ть ешь нно"}},
                           kNouns[] = {{1, "а ев ов ие ье е иями ями ами еи ии и иям ям ием ем ам ом о у ах иях ях ы ь ию ью ю ия ья я"}};
    (void)cut_one(kReflexive);
    if (cut_one(kAdjectives)) (void)cut_one(kParticiples);
    else if (!cut_one(kVerbs)) (void)cut_one(kNouns);
  }
  (void)w.drop("и", rv);
  static constexpr Group kDerived[] = {{1, "ост ость"}};
  if (const Match m = w.longest(kDerived, rv); m && w.fits(m.size, w.in_r2)) w.cut(m.size);
  if (w.ends("нн") && w.fits(StringView("нн").size(), rv)) w.cut(StringView("н").size());
  else (void)w.drop("ь", rv);
}

}  // namespace

Stemming stemming_of(StringView language) {
  const uint64_t end = language.find(',');
  StringView first = (end == StringView::npos ? language : language.first(end)).trimmed();
  for (uint64_t i = 0; i < first.size(); ++i)
    if (first[i] == '-' || first[i] == '_') {
      first = first.first(i);
      break;
    }
  struct Name {
    StringView name;
    Stemming stemming;
  };
  static constexpr Name kNames[] = {{"en", Stemming::English},    {"eng", Stemming::English},   {"english", Stemming::English},   {"fr", Stemming::French},      {"fra", Stemming::French},    {"fre", Stemming::French},
                                    {"de", Stemming::German},     {"deu", Stemming::German},    {"ger", Stemming::German},        {"es", Stemming::Spanish},     {"spa", Stemming::Spanish},   {"pt", Stemming::Portuguese},
                                    {"por", Stemming::Portuguese}, {"it", Stemming::Italian},   {"ita", Stemming::Italian},       {"nl", Stemming::Dutch},       {"nld", Stemming::Dutch},     {"dut", Stemming::Dutch},
                                    {"sv", Stemming::Swedish},    {"swe", Stemming::Swedish},   {"no", Stemming::Norwegian},      {"nor", Stemming::Norwegian},  {"nb", Stemming::Norwegian},  {"nob", Stemming::Norwegian},
                                    {"nn", Stemming::Norwegian},  {"nno", Stemming::Norwegian}, {"da", Stemming::Danish},         {"dan", Stemming::Danish},     {"ru", Stemming::Russian},    {"rus", Stemming::Russian}};
  for (const Name& n : kNames)
    if (first.equals_ignore_case(n.name)) return n.stemming;
  return Stemming::None;
}

bool stem_word(Stemming language, StringView word, String* out) {
  if (language == Stemming::English) return stem_english(word, out);
  if (language == Stemming::None || word.empty() || word.size() > kMaxWordBytes) return out->assign(word);
  struct Rules {
    void (*run)(Stem& word) = nullptr;
    StringView vowels;
  };
  static constexpr Rules kRules[] = {{},          {},                  {french, "aeiouy"},    {german, "aeiouy"},     {spanish, "aeiou"}, {portuguese, "aeiou"},
                                     {italian, "aeiou"}, {dutch, "aeiouy"}, {swedish, "aeiouy"}, {norwegian, "aeiouyæø"}, {danish, "aeiouyæø"}, {russian, "аеиоуыэюя"}};
  static_assert(sizeof(kRules) / sizeof(kRules[0]) == static_cast<uint64_t>(Stemming::Russian) + 1, "one for each language");
  const Rules& rules = kRules[static_cast<uint8_t>(language)];
  Stem work(word, rules.vowels);
  rules.run(work);
  if (!out->assign(work.view())) [[unlikely]] return false;
  for (uint64_t i = 0; i < out->size(); ++i)      // (the marks; the words themselves are in small letters)
    if (static_cast<uint8_t>((*out)[i] - 'A') < 26) out->set(i, static_cast<char>((*out)[i] + 32));
  return true;
}

}  // namespace knowledge
