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

// Host test of the word processor's document (src/WordProcessor): editing with undo and redo against a plain model, character and
// paragraph styles, searching and moving, the RTF and plain text files (with files cut short and with single bits wrong), the layout on
// pages with a fixed-pitch measurer and with the system's fonts, and every allocation failing in turn. Run with
// tests/run_host_tests.sh WordProcessorTest (ASan and UBSan).

#include <stdio.h>
#include <stdlib.h>

#include <algorithm>
#include <string>
#include <vector>

#include "Font/FontSet.hpp"
#include "Proofing/TextScanner.hpp"
#include "WordProcessor/Bidi.hpp"
#include "WordProcessor/Document.hpp"
#include "WordProcessor/DocumentLayout.hpp"
#include "WordProcessor/FontMeasurer.hpp"
#include "WordProcessor/PagePainter.hpp"
#include "WordProcessor/Rtf.hpp"

using namespace wordprocessor;

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); ++g_failed; } } while (0)

namespace {

struct TestAllocator final : allocators::IAllocator {
  int64_t left = -1;   // allocations that still succeed; -1: all of them
  bool take() {
    if (left < 0) return true;
    if (left == 0) return false;
    --left;
    return true;
  }
  void* allocate(uint64_t n) override { return n && take() ? malloc(n) : nullptr; }
  void* allocate_aligned(uint64_t n, uint64_t a) override {
    const uint64_t align = a < 16 ? 16 : a;
    return n && take() ? aligned_alloc(align, (n + align - 1) / align * align) : nullptr;
  }
  void deallocate(void* p) override { free(p); }
};

StringView sv(const std::string& s) { return StringView(s.data(), s.size()); }
std::string str(StringView v) { return std::string(v.data(), v.size()); }
ConstByteView bytes_of(const std::string& s) { return ConstByteView(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }

std::string text_of(const Document& document) {
  String out(document.allocator());
  CHECK(document.text(&out));
  return str(out.view());
}

// "0-5:B 5-9:" - the runs of a paragraph with the letters of what is set (Bold, Italic, Underline, Strike, s<size>, f<family>, c<colour>).
std::string runs_of(const Paragraph& paragraph) {
  std::string out;
  uint32_t start = 0;
  for (const Run& run : paragraph.runs()) {
    if (!out.empty()) out += ' ';
    out += std::to_string(start) + "-" + std::to_string(run.end) + ":";
    if (run.style.bold()) out += 'B';
    if (run.style.italic()) out += 'I';
    if (run.style.underline()) out += 'U';
    if (run.style.strike()) out += 'S';
    if (run.style.size != TextStyle::kDefaultSize) out += "s" + std::to_string(run.style.size);
    if (run.style.family != FontFamily::Sans) out += "f" + std::to_string(static_cast<int>(run.style.family));
    if (run.style.color != 0xFF000000u) out += "c" + std::to_string(run.style.color & 0xFFFFFF);
    start = run.end;
  }
  return out;
}

// What must hold of every document, whatever was done to it.
void check_document(const Document& document) {
  CHECK(document.paragraph_count() >= 1);
  uint64_t bytes = 0;
  for (uint32_t p = 0; p < document.paragraph_count(); ++p) {
    const Paragraph& paragraph = document.paragraph(p);
    const StringView text = paragraph.text();
    bytes += text.size();
    const ArrayView<const Run> runs = paragraph.runs();
    CHECK(runs.size() >= 1 && runs[runs.size() - 1].end == text.size());
    uint32_t start = 0;
    for (uint64_t r = 0; r < runs.size(); ++r) {
      CHECK(text.empty() ? (runs.size() == 1 && runs[r].end == 0) : runs[r].end > start);
      if (r != 0) CHECK(!(runs[r].style == runs[r - 1].style));
      CHECK(runs[r].style.size >= TextStyle::kMinSize && runs[r].style.size <= TextStyle::kMaxSize && runs[r].style.family < FontFamily::Count);
      // (a run starts and ends between characters)
      if (runs[r].end < text.size()) CHECK((static_cast<uint8_t>(text[runs[r].end]) & 0xC0) != 0x80);
      start = runs[r].end;
    }
    for (uint64_t at = 0; at < text.size();) {
      const proofing::CodePoint c = proofing::decode_utf8(text, at);
      CHECK(c.valid && (c.value >= 0x20 || c.value == '\t') && c.value != 0x7F);
      at += c.length;
    }
    const ParagraphStyle& style = paragraph.style();
    CHECK(style.left_indent <= ParagraphStyle::kMaxIndent && style.line_spacing >= ParagraphStyle::kMinLineSpacing && style.line_spacing <= ParagraphStyle::kMaxLineSpacing);
  }
  CHECK(bytes == document.byte_count());
}

Position at(uint32_t paragraph, uint32_t offset) { return Position{paragraph, offset}; }
Range range(uint32_t p0, uint32_t o0, uint32_t p1, uint32_t o1) { return Range{Position{p0, o0}, Position{p1, o1}}; }

TextStyle with(uint8_t flags) {
  TextStyle style;
  style.flags = flags;
  return style;
}

// --- editing -------------------------------------------------------------------------------------------------------------------------

void test_editing(TestAllocator& a) {
  Document d(a);
  CHECK(d.paragraph_count() == 1 && d.paragraph(0).size() == 0 && !d.modified() && !d.can_undo() && !d.can_redo() && d.byte_count() == 0);
  CHECK(d.end() == at(0, 0) && runs_of(d.paragraph(0)) == "0-0:");
  check_document(d);

  Position end;
  CHECK(d.replace(Range(), "Hello world", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(text_of(d) == "Hello world" && end == at(0, 11) && d.modified() && d.can_undo() && d.byte_count() == 11);
  Range selection;
  CHECK(d.undo(&selection) && text_of(d).empty() && !d.modified() && d.can_redo() && !d.can_undo() && selection.start == at(0, 0));
  CHECK(d.redo(&selection) && text_of(d) == "Hello world" && d.modified() && selection.end == at(0, 11));
  CHECK(!d.redo(nullptr));

  // A run of typing is one step; moving the caret (break_typing) starts another.
  for (const char* letter : {"!", "!", "?"}) {
    CHECK(d.replace(Range{end, end}, letter, nullptr, EditKind::Typing, &end) == Status::Ok);
  }
  CHECK(text_of(d) == "Hello world!!?" && end == at(0, 14));
  d.break_typing();
  CHECK(d.replace(Range{end, end}, "x", nullptr, EditKind::Typing, &end) == Status::Ok);
  CHECK(d.replace(Range{end, end}, "y", nullptr, EditKind::Typing, &end) == Status::Ok);
  CHECK(d.undo(&selection) && text_of(d) == "Hello world!!?" && selection.start == at(0, 14));
  CHECK(d.undo(&selection) && text_of(d) == "Hello world");
  CHECK(d.redo(nullptr) && d.redo(&selection) && text_of(d) == "Hello world!!?xy" && selection.end == at(0, 16));
  // Erasing backwards and forwards joins too; typing after erasing does not.
  end = at(0, 16);
  for (int i = 0; i < 3; ++i) {
    const Position before = d.previous_character(end);
    CHECK(d.replace(Range{before, end}, "", nullptr, EditKind::Erasing, &end) == Status::Ok);
  }
  CHECK(text_of(d) == "Hello world!!" && end == at(0, 13));
  CHECK(d.replace(Range{end, end}, "Z", nullptr, EditKind::Typing, &end) == Status::Ok);
  CHECK(d.undo(nullptr) && text_of(d) == "Hello world!!" && d.undo(nullptr) && text_of(d) == "Hello world!!?xy");
  CHECK(d.redo(nullptr) && text_of(d) == "Hello world!!");
  for (int i = 0; i < 2; ++i) CHECK(d.replace(range(0, 0, 0, 1), "", nullptr, EditKind::Erasing, &end) == Status::Ok);
  CHECK(text_of(d) == "llo world!!" && d.undo(nullptr) && text_of(d) == "Hello world!!");
  check_document(d);

  // Lines become paragraphs; the selection is replaced; one undo takes it all back.
  CHECK(d.replace(range(0, 6, 0, 11), "there\nsecond line\n\nfourth", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(text_of(d) == "Hello there\nsecond line\n\nfourth!!" && d.paragraph_count() == 4 && end == at(3, 6));
  CHECK(d.undo(&selection) && text_of(d) == "Hello world!!" && d.paragraph_count() == 1 && selection.start == at(0, 6) && selection.end == at(0, 11));
  CHECK(d.redo(nullptr) && d.paragraph_count() == 4);
  // Erasing across paragraphs joins the first and the last.
  CHECK(d.replace(range(0, 5, 3, 6), "", nullptr, EditKind::Other, &end) == Status::Ok && text_of(d) == "Hello!!" && end == at(0, 5));
  CHECK(d.undo(nullptr) && text_of(d) == "Hello there\nsecond line\n\nfourth!!");
  // A range given backwards, or past the end, is put right.
  CHECK(d.replace(Range{at(9, 99), at(1, 7)}, "", nullptr, EditKind::Other, &end) == Status::Ok && text_of(d) == "Hello there\nsecond " && end == at(1, 7));
  CHECK(d.undo(nullptr));
  check_document(d);

  // What is not text is not let in: line ends are normalized, control characters go, bad UTF-8 becomes U+FFFD.
  Document clean(a);
  CHECK(clean.replace(Range(), "a\r\nb\x01\x7F\tc\xFF" "d\xC3", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(text_of(clean) == "a\nb\tc\xEF\xBF\xBD" "d\xEF\xBF\xBD" && clean.paragraph_count() == 2);
  check_document(clean);
  // Positions are kept between characters.
  Document accents(a);
  CHECK(accents.replace(Range(), "caf\xC3\xA9 \xF0\x9F\x98\x80!", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(accents.clamp(at(0, 4)) == at(0, 3) && accents.clamp(at(0, 8)) == at(0, 6) && accents.clamp(at(0, 99)) == at(0, 11) && accents.clamp(at(5, 0)) == at(0, 0));
  CHECK(accents.next_character(at(0, 3)) == at(0, 5) && accents.next_character(at(0, 6)) == at(0, 10) && accents.previous_character(at(0, 10)) == at(0, 6));
  CHECK(accents.next_character(at(0, 11)) == at(0, 11) && accents.previous_character(at(0, 0)) == at(0, 0));
  CHECK(accents.replace(range(0, 4, 0, 4), "", nullptr, EditKind::Other, &end) == Status::Ok);   // (an empty range inside a character: nothing)
  CHECK(accents.replace(range(0, 3, 0, 4), "e", nullptr, EditKind::Other, &end) == Status::Ok && text_of(accents) == "cafe\xC3\xA9 \xF0\x9F\x98\x80!");   // (the end inside a character is its start)
  check_document(accents);

  uint64_t words = 0, characters = 0;
  accents.count(&words, &characters);
  CHECK(words == 1 && characters == 8);
  d.count(&words, &characters);
  CHECK(words == 5 && characters == 30);

  // The file state: saved, changed, undone back to saved.
  d.mark_saved();
  CHECK(!d.modified());
  CHECK(d.replace(Range(), "X", nullptr, EditKind::Other, &end) == Status::Ok && d.modified());
  CHECK(d.undo(nullptr) && !d.modified() && d.redo(nullptr) && d.modified());

  // Limits: nothing changes when one is passed.
  Document big(a);
  const std::string huge(Document::kMaxParagraphBytes, 'x');
  CHECK(big.replace(Range(), sv(huge), nullptr, EditKind::Other, &end) == Status::Ok && big.byte_count() == huge.size());
  CHECK(big.replace(Range{end, end}, "y", nullptr, EditKind::Other, &end) == Status::TooLarge && big.byte_count() == huge.size());
  CHECK(big.replace(Range{end, end}, "y", nullptr, EditKind::Typing, &end) == Status::TooLarge);
  CHECK(big.replace(Range{end, end}, "\ny", nullptr, EditKind::Other, &end) == Status::Ok && big.paragraph_count() == 2);
  CHECK(big.replace(range(0, 5, 1, 0), "", nullptr, EditKind::Other, &end) == Status::Ok && big.paragraph_count() == 1 && big.byte_count() == 6);
  CHECK(big.undo(nullptr) && big.paragraph_count() == 2 && big.byte_count() == huge.size() + 1);
  check_document(big);

  // The history is bounded: the oldest steps are forgotten.
  Document many(a);
  for (uint32_t i = 0; i < Document::kMaxUndoSteps + 50; ++i) CHECK(many.replace(many.ordered(Range{many.end(), many.end()}), "ab ", nullptr, EditKind::Other, &end) == Status::Ok);
  uint32_t undone = 0;
  while (many.undo(nullptr)) ++undone;
  CHECK(undone == Document::kMaxUndoSteps && many.byte_count() == 50 * 3);
}

// --- styles --------------------------------------------------------------------------------------------------------------------------

void test_styles(TestAllocator& a) {
  Document d(a);
  Position end;
  CHECK(d.replace(Range(), "plain bold italic\nsecond", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(runs_of(d.paragraph(0)) == "0-17:");
  CHECK(d.set_text_style(range(0, 6, 0, 10), text_mask::kBold, with(TextStyle::kBold)) == Status::Ok);
  CHECK(d.set_text_style(range(0, 11, 0, 17), text_mask::kItalic, with(TextStyle::kItalic)) == Status::Ok);
  CHECK(runs_of(d.paragraph(0)) == "0-6: 6-10:B 10-11: 11-17:I");
  // A mask sets only its own parts.
  TextStyle big = with(0);
  big.size = 48;
  big.color = 0xFFCC0000;
  CHECK(d.set_text_style(range(0, 8, 0, 13), text_mask::kSize | text_mask::kColor, big) == Status::Ok);
  CHECK(runs_of(d.paragraph(0)) == "0-6: 6-8:B 8-10:Bs48c13369344 10-11:s48c13369344 11-13:Is48c13369344 13-17:I");
  uint32_t same = 0;
  TextStyle common = d.common_style(range(0, 6, 0, 10), &same);
  CHECK(common.bold() && (same & text_mask::kBold) && !(same & text_mask::kSize) && !(same & text_mask::kColor) && (same & text_mask::kItalic) && (same & text_mask::kFamily));
  common = d.common_style(range(0, 0, 1, 6), &same);
  CHECK(!common.bold() && !(same & (text_mask::kBold | text_mask::kItalic | text_mask::kSize | text_mask::kColor)) && (same & text_mask::kUnderline));
  common = d.common_style(range(0, 9, 0, 9), &same);
  CHECK(same == text_mask::kAll && common.bold() && common.size == 48);
  CHECK(d.undo(nullptr) && runs_of(d.paragraph(0)) == "0-6: 6-10:B 10-11: 11-17:I" && d.redo(nullptr));
  CHECK(d.undo(nullptr));

  // Typing carries on in the style before the caret; a style handed in wins.
  CHECK(d.typing_style(at(0, 10)).bold() && !d.typing_style(at(0, 6)).bold() && !d.typing_style(at(0, 0)).bold());
  CHECK(d.replace(range(0, 10, 0, 10), "er", nullptr, EditKind::Typing, &end) == Status::Ok && runs_of(d.paragraph(0)) == "0-6: 6-12:B 12-13: 13-19:I");
  const TextStyle underlined = with(TextStyle::kUnderline);
  CHECK(d.replace(range(0, 0, 0, 0), "> ", &underlined, EditKind::Other, &end) == Status::Ok && runs_of(d.paragraph(0)) == "0-2:U 2-8: 8-14:B 14-15: 15-21:I");
  // Setting what is already set joins runs; clearing leaves one.
  CHECK(d.set_text_style(range(0, 0, 0, 21), text_mask::kBold | text_mask::kItalic | text_mask::kUnderline, with(0)) == Status::Ok && runs_of(d.paragraph(0)) == "0-21:");
  CHECK(d.undo(nullptr));
  // Over several paragraphs, and Enter keeps the style for the new line.
  CHECK(d.set_text_style(range(0, 15, 1, 3), text_mask::kStrike, with(TextStyle::kStrike)) == Status::Ok);
  CHECK(runs_of(d.paragraph(0)) == "0-2:U 2-8: 8-14:B 14-15: 15-21:IS" && runs_of(d.paragraph(1)) == "0-3:S 3-6:");
  CHECK(d.replace(range(0, 21, 0, 21), "\n", nullptr, EditKind::Typing, &end) == Status::Ok && end == at(1, 0) && runs_of(d.paragraph(1)) == "0-0:IS");
  CHECK(d.replace(Range{end, end}, "more", nullptr, EditKind::Typing, &end) == Status::Ok && runs_of(d.paragraph(1)) == "0-4:IS");
  // Splitting a paragraph in the middle keeps both halves' styles.
  CHECK(d.replace(range(0, 10, 0, 10), "\n", nullptr, EditKind::Typing, &end) == Status::Ok);
  CHECK(runs_of(d.paragraph(0)) == "0-2:U 2-8: 8-10:B" && runs_of(d.paragraph(1)) == "0-4:B 4-5: 5-11:IS");
  check_document(d);

  // Paragraph styles.
  ParagraphStyle centered;
  centered.alignment = Alignment::Center;
  centered.left_indent = 60000;   // (clamped)
  centered.line_spacing = 10;
  CHECK(d.set_paragraph_style(range(1, 2, 2, 0), paragraph_mask::kAlignment | paragraph_mask::kLeftIndent | paragraph_mask::kLineSpacing, centered) == Status::Ok);
  CHECK(d.paragraph(0).style().alignment == Alignment::Left && d.paragraph(1).style().alignment == Alignment::Center && d.paragraph(2).style().alignment == Alignment::Center);
  CHECK(d.paragraph(1).style().left_indent == ParagraphStyle::kMaxIndent && d.paragraph(1).style().line_spacing == ParagraphStyle::kMinLineSpacing);
  ParagraphStyle found = d.common_paragraph_style(range(0, 0, 2, 0), &same);
  CHECK(found.alignment == Alignment::Left && !(same & paragraph_mask::kAlignment) && (same & paragraph_mask::kList));
  found = d.common_paragraph_style(range(1, 0, 2, 0), &same);
  CHECK(found.alignment == Alignment::Center && same == paragraph_mask::kAll);
  ParagraphStyle bullets;
  bullets.list = ListKind::Bullet;
  CHECK(d.set_paragraph_style(range(1, 0, 1, 0), paragraph_mask::kList, bullets) == Status::Ok && d.paragraph(1).style().list == ListKind::Bullet);
  // A new paragraph takes the style of the one it was split from, but not its page break.
  ParagraphStyle breaks;
  breaks.page_break_before = true;
  CHECK(d.set_paragraph_style(range(1, 0, 1, 0), paragraph_mask::kPageBreak, breaks) == Status::Ok);
  CHECK(d.replace(range(1, 4, 1, 4), "\n", nullptr, EditKind::Typing, &end) == Status::Ok);
  CHECK(d.paragraph(1).style().page_break_before && !d.paragraph(2).style().page_break_before && d.paragraph(2).style().list == ListKind::Bullet &&
        d.paragraph(2).style().alignment == Alignment::Center);
  CHECK(d.undo(nullptr) && d.undo(nullptr) && d.undo(nullptr) && d.undo(nullptr) && d.paragraph(1).style() == ParagraphStyle());
  check_document(d);

  // A copy keeps its styles, and goes into another place with them.
  Document clip(a);
  CHECK(d.copy_range(range(0, 6, 1, 7), &clip) == Status::Ok && text_of(clip) == "n bo\nlder it" && runs_of(clip.paragraph(0)) == "0-2: 2-4:B" &&
        runs_of(clip.paragraph(1)) == "0-4:B 4-5: 5-7:IS");
  check_document(clip);
  Document target(a);
  CHECK(target.replace(Range(), "[]", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(target.replace_with(range(0, 1, 0, 1), clip, &end) == Status::Ok && text_of(target) == "[n bo\nlder it]" && end == at(1, 7));
  CHECK(runs_of(target.paragraph(1)) == "0-4:B 4-5: 5-7:IS 7-8:");
  CHECK(target.undo(nullptr) && text_of(target) == "[]" && target.redo(nullptr));
  Document word(a);
  CHECK(d.copy_range(range(1, 0, 1, 4), &word) == Status::Ok);
  CHECK(target.replace_with(range(0, 0, 1, 8), word, &end) == Status::Ok && text_of(target) == "lder" && runs_of(target.paragraph(0)) == "0-4:B" && end == at(0, 4));
  check_document(target);
}

// --- moving and searching ------------------------------------------------------------------------------------------------------------

void test_moving(TestAllocator& a) {
  Document d(a);
  Position end;
  CHECK(d.replace(Range(), "The quick, brown fox.\n\ndon't stop  now\nThe END", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(d.next_word(at(0, 0)) == at(0, 4) && d.next_word(at(0, 5)) == at(0, 11) && d.next_word(at(0, 17)) == at(0, 21) && d.next_word(at(0, 21)) == at(1, 0));
  CHECK(d.next_word(at(1, 0)) == at(2, 0) && d.next_word(at(2, 0)) == at(2, 6) && d.next_word(at(3, 7)) == at(3, 7));
  CHECK(d.previous_word(at(0, 4)) == at(0, 0) && d.previous_word(at(0, 11)) == at(0, 4) && d.previous_word(at(0, 7)) == at(0, 4) && d.previous_word(at(0, 0)) == at(0, 0));
  CHECK(d.previous_word(at(1, 0)) == at(0, 21) && d.previous_word(at(2, 12)) == at(2, 6) && d.previous_word(at(2, 0)) == at(1, 0));
  Range word = d.word_at(at(0, 6));
  CHECK(word.start == at(0, 4) && word.end == at(0, 9));
  word = d.word_at(at(0, 9));   // (at the end of a word: that word)
  CHECK(word.start == at(0, 4) && word.end == at(0, 9));
  word = d.word_at(at(2, 2));   // (an apostrophe is part of its word)
  CHECK(word.start == at(2, 0) && word.end == at(2, 5));
  CHECK(d.word_at(at(2, 11)).empty() && d.word_at(at(1, 0)).empty());

  Range found;
  CHECK(d.find("the", at(0, 0), true, false, &found) && found.start == at(0, 0) && found.end == at(0, 3));
  CHECK(d.find("the", at(0, 1), true, false, &found) && found.start == at(3, 0));
  CHECK(d.find("the", at(3, 1), true, false, &found) && found.start == at(0, 0));   // (around the end)
  CHECK(!d.find("the", at(0, 0), true, true, &found) && d.find("The", at(0, 1), true, true, &found) && found.start == at(3, 0));
  CHECK(d.find("END", at(0, 0), true, true, &found) && found.start == at(3, 4) && found.end == at(3, 7));
  CHECK(d.find("the", at(3, 7), false, false, &found) && found.start == at(3, 0));
  CHECK(d.find("the", at(3, 2), false, false, &found) && found.start == at(0, 0));   // (a match must end before the caret)
  CHECK(d.find("the", at(0, 0), false, false, &found) && found.start == at(3, 0));   // (around the start)
  CHECK(d.find("o", at(2, 9), false, false, &found) && found.start == at(2, 8) && d.find("o", at(2, 8), false, false, &found) && found.start == at(2, 1));
  CHECK(!d.find("", at(0, 0), true, false, &found) && !d.find("absent", at(0, 0), true, false, &found) && !d.find("absent", at(2, 3), false, false, &found));
  CHECK(!d.find("fox.\n", at(0, 0), true, false, &found));   // (a needle does not span paragraphs)
  // Every occurrence is reached by asking again from the end of the last, forwards and backwards.
  Position from = at(0, 0);
  std::vector<uint32_t> hits;
  for (int i = 0; i < 6 && d.find("o", from, true, false, &found); ++i) {
    hits.push_back(found.start.paragraph * 100 + found.start.offset);
    from = found.end;
  }
  CHECK(hits == std::vector<uint32_t>({13, 18, 201, 208, 213, 13}));
  hits.clear();
  from = at(3, 7);
  for (int i = 0; i < 6 && d.find("o", from, false, false, &found); ++i) {
    hits.push_back(found.start.paragraph * 100 + found.start.offset);
    from = found.start;
  }
  CHECK(hits == std::vector<uint32_t>({213, 208, 201, 18, 13, 213}));
}

void test_replace_all(TestAllocator& a) {
  Document d(a);
  Position end;
  uint32_t count = 99;
  CHECK(d.replace(Range(), "The cat sat.\nNo match here\ncat, Cat and CAT; concat\n\ncat", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(d.set_text_style(range(2, 5, 2, 8), text_mask::kBold, with(TextStyle::kBold)) == Status::Ok);
  d.mark_saved();
  CHECK(d.replace_all("cat", "tiger", false, &count, &end) == Status::Ok && count == 6 && end == at(4, 5));
  CHECK(text_of(d) == "The tiger sat.\nNo match here\ntiger, tiger and tiger; contiger\n\ntiger" && d.modified());
  CHECK(runs_of(d.paragraph(2)) == "0-7: 7-12:B 12-32:");   // (each in the style of what it replaced)
  check_document(d);
  Range selection;
  CHECK(d.undo(&selection) && text_of(d) == "The cat sat.\nNo match here\ncat, Cat and CAT; concat\n\ncat" && !d.modified());   // (one step)
  CHECK(runs_of(d.paragraph(2)) == "0-5: 5-8:B 8-24:");
  CHECK(d.redo(nullptr) && d.undo(nullptr));
  CHECK(d.replace_all("cat", "", true, &count, &end) == Status::Ok && count == 4 && text_of(d) == "The  sat.\nNo match here\n, Cat and CAT; con\n\n");
  check_document(d);
  CHECK(d.undo(nullptr));
  // What is put in is not searched again; nothing found is no step; a line break is refused.
  CHECK(d.replace_all("a", "aa", true, &count, &end) == Status::Ok && count == 8 && text_of(d) == "The caat saat.\nNo maatch here\ncaat, Caat aand CAT; concaat\n\ncaat");
  CHECK(d.undo(nullptr) && !d.modified());
  CHECK(d.replace_all("dog", "x", false, &count, &end) == Status::Ok && count == 0 && !d.modified() && !d.can_undo() == false);
  CHECK(d.replace_all("", "x", false, &count, &end) == Status::Ok && count == 0);
  CHECK(d.replace_all("cat", "a\nb", false, &count, &end) == Status::InvalidData && count == 0 && !d.modified());
  // Past a paragraph's limit nothing changes.
  Document big(a);
  CHECK(big.replace(Range(), sv(std::string(Document::kMaxParagraphBytes / 2, 'x')), nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(big.replace_all("x", "yyy", true, &count, &end) == Status::TooLarge && count == 0 && big.byte_count() == Document::kMaxParagraphBytes / 2);
  CHECK(big.paragraph(0).text()[0] == 'x' && big.paragraph(0).text()[big.paragraph(0).size() - 1] == 'x');
  check_document(big);
}

// --- against a plain model -----------------------------------------------------------------------------------------------------------

// Random edits checked against std::string, then all undone and all made again.
void test_random_edits(TestAllocator& a) {
  uint32_t seed = 20261208;
  auto next = [&](uint32_t limit) {
    seed = seed * 1664525u + 1013904223u;
    return limit ? (seed >> 8) % limit : 0;
  };
  for (int round = 0; round < 30; ++round) {
    Document d(a);
    std::string model;
    std::vector<std::string> states{model};
    // (a position in the model's text is a position in the document: paragraphs are its lines)
    auto position_at = [&](size_t offset) {
      Position p;
      for (size_t i = 0; i < offset; ++i) {
        if (model[i] == '\n') {
          ++p.paragraph;
          p.offset = 0;
        } else {
          ++p.offset;
        }
      }
      return p;
    };
    const char* const pieces[] = {"a", "word ", "two\nlines", "\n", "\n\n", "x", "The quick brown fox ", "caf\xC3\xA9", "\t", "end.\n"};
    for (int step = 0; step < 60; ++step) {
      const size_t from = next(static_cast<uint32_t>(model.size() + 1));
      size_t to = from + next(8) * next(4);
      to = to > model.size() ? model.size() : to;
      // (not into the middle of the two bytes of an accented letter)
      auto on_boundary = [&](size_t i) { return i >= model.size() || (static_cast<uint8_t>(model[i]) & 0xC0) != 0x80; };
      if (!on_boundary(from) || !on_boundary(to)) continue;
      const Range r{position_at(from), position_at(to)};
      const uint32_t what = next(10);
      Position end;
      if (what < 6) {
        const std::string piece = pieces[next(10)];
        CHECK(d.replace(r, sv(piece), nullptr, EditKind::Other, &end) == Status::Ok);
        model.replace(from, to - from, piece);
        CHECK(end == position_at(from + piece.size()));
      } else if (what < 8) {
        CHECK(d.set_text_style(r, text_mask::kBold | text_mask::kSize, with(static_cast<uint8_t>(next(2)))) == Status::Ok);
        if (r.empty()) continue;   // (no step)
      } else {
        ParagraphStyle style;
        style.alignment = static_cast<Alignment>(next(4));
        CHECK(d.set_paragraph_style(r, paragraph_mask::kAlignment, style) == Status::Ok);
      }
      CHECK(text_of(d) == model);
      states.push_back(model);
    }
    check_document(d);
    for (size_t i = states.size() - 1; i > 0; --i) {
      CHECK(d.undo(nullptr));
      CHECK(text_of(d) == states[i - 1]);
    }
    CHECK(!d.undo(nullptr) && !d.modified());
    check_document(d);
    for (size_t i = 1; i < states.size(); ++i) {
      CHECK(d.redo(nullptr));
      CHECK(text_of(d) == states[i]);
    }
    CHECK(!d.redo(nullptr));
    check_document(d);
  }
}

// --- files ---------------------------------------------------------------------------------------------------------------------------

bool same_documents(const Document& x, const Document& y) {
  if (x.paragraph_count() != y.paragraph_count()) return false;
  for (uint32_t p = 0; p < x.paragraph_count(); ++p) {
    const Paragraph &px = x.paragraph(p), &py = y.paragraph(p);
    if (px.text() != py.text() || !(px.style() == py.style()) || runs_of(px) != runs_of(py)) {
      printf("  paragraph %u: '%s' [%s] / '%s' [%s]\n", p, str(px.text()).c_str(), runs_of(px).c_str(), str(py.text()).c_str(), runs_of(py).c_str());
      return false;
    }
  }
  return true;
}

void build_sample(Document* d) {
  Position end;
  CHECK(d->replace(Range(), "Title of the Document\nA paragraph with bold, italic, underlined and struck text in three fonts. Braces {like these} and a back\\slash.\n"
                            "caf\xC3\xA9 \xE2\x82\xAC 100 \xE2\x80\x9Cquoted\xE2\x80\x9D \xF0\x9F\x98\x80 \xE6\x97\xA5\xE6\x9C\xAC\n"
                            "first item\nsecond item\none\ntwo\n\ntab\there, and a soft\xE2\x80\xA8line break\nlast",
                   nullptr, EditKind::Other, &end) == Status::Ok);
  TextStyle title = with(TextStyle::kBold);
  title.size = 48;
  title.family = FontFamily::Serif;
  title.color = 0xFF1F4E79;
  CHECK(d->set_text_style(range(0, 0, 0, 21), text_mask::kAll, title) == Status::Ok);
  CHECK(d->set_text_style(range(1, 17, 1, 21), text_mask::kBold, with(TextStyle::kBold)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 23, 1, 29), text_mask::kItalic, with(TextStyle::kItalic)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 31, 1, 41), text_mask::kUnderline, with(TextStyle::kUnderline)) == Status::Ok);
  CHECK(d->set_text_style(range(1, 46, 1, 52), text_mask::kStrike, with(TextStyle::kStrike)) == Status::Ok);
  TextStyle mono;
  mono.family = FontFamily::Mono;
  mono.size = 18;
  CHECK(d->set_text_style(range(1, 76, 1, 88), text_mask::kFamily | text_mask::kSize, mono) == Status::Ok);
  ParagraphStyle style;
  style.alignment = Alignment::Center;
  style.space_after = 240;
  CHECK(d->set_paragraph_style(range(0, 0, 0, 0), paragraph_mask::kAlignment | paragraph_mask::kSpaceAfter, style) == Status::Ok);
  style = ParagraphStyle();
  style.alignment = Alignment::Justify;
  style.first_indent = 360;
  style.line_spacing = 150;
  CHECK(d->set_paragraph_style(range(1, 0, 1, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.alignment = Alignment::Right;
  CHECK(d->set_paragraph_style(range(2, 0, 2, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.list = ListKind::Bullet;
  style.left_indent = 720;
  CHECK(d->set_paragraph_style(range(3, 0, 4, 0), paragraph_mask::kAll, style) == Status::Ok);
  style.list = ListKind::Number;
  style.left_indent = 0;
  CHECK(d->set_paragraph_style(range(5, 0, 6, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.page_break_before = true;
  style.left_indent = 1440;
  style.first_indent = -720;
  CHECK(d->set_paragraph_style(range(9, 0, 9, 0), paragraph_mask::kAll, style) == Status::Ok);
  // (an empty paragraph has a style too: what is typed there gets it)
  CHECK(d->set_text_style(range(6, 3, 8, 0), text_mask::kItalic, with(TextStyle::kItalic)) == Status::Ok);
}

void test_rtf(TestAllocator& a) {
  Document sample(a);
  build_sample(&sample);
  check_document(sample);
  String rtf(a);
  CHECK(write_rtf(sample, &rtf) == Status::Ok);
  const std::string written = str(rtf.view());
  CHECK(looks_like_rtf(bytes_of(written)) && written.find("\\fonttbl") != std::string::npos && written.find("\\qj") != std::string::npos);
  CHECK(written.find("\\u233?") != std::string::npos && written.find("\\u-10179?\\u-8704?") != std::string::npos && written.find("\\{like") != std::string::npos && written.find("hese\\}") != std::string::npos &&
        written.find("back\\\\slash") != std::string::npos && written.find("\\line ") != std::string::npos && written.find("\\tab ") != std::string::npos);
  for (char c : written) CHECK(static_cast<uint8_t>(c) < 0x80);   // (7-bit, as the format asks)
  Document back(a);
  CHECK(read_rtf(bytes_of(written), &back) == Status::Ok);
  CHECK(same_documents(sample, back));
  CHECK(!back.modified() && !back.can_undo());
  check_document(back);
  // Written again it is the same file.
  String again(a);
  CHECK(write_rtf(back, &again) == Status::Ok && again.view() == rtf.view());

  // A file as other word processors write them.
  const std::string foreign =
      "{\\rtf1\\ansi\\ansicpg1252\\deff0\\deflang1033{\\fonttbl{\\f0\\fnil\\fcharset0 Calibri;}{\\f1\\froman\\fprq2{\\*\\panose 02020603050405020304}Times New Roman;}"
      "{\\f2\\fmodern Courier New;}{\\f3\\fnil Georgia;}{\\f4 Consolas;}}\r\n"
      "{\\colortbl ;\\red255\\green0\\blue0;\\red0\\green112\\blue192;}\r\n"
      "{\\stylesheet{\\s0 Normal;}{\\s1 heading 1;}}{\\info{\\title Not in the text}{\\author Nobody}}\r\n"
      "{\\*\\generator Riched20 10.0.19041}{\\*\\unknowndestination skipped {nested} text}\\viewkind4\\uc1 \r\n"
      "\\pard\\sa200\\sl276\\slmult1\\qc\\b\\f0\\fs44 Heading\\b0\\par\r\n"
      "\\pard\\qj\\fi720\\f1\\fs24 Caf\\'e9 costs \\'80 5 \\u8364? \\u-10179?\\u-8704? and {\\i italic {\\b both}} then \\ul under\\ulnone  \\strike gone\\strike0  "
      "{\\cf1 red} {\\cf2\\f2 blue mono} \\f3 serif\\f4  fixed\\par\r\n"
      "\\pard{\\pntext\\f0\\'B7\\tab}{\\*\\pn\\pnlvlblt\\pnf1\\pnindent0{\\pntxtb\\'B7}}\\fi-360\\li720 one\\par\r\n"
      "{\\pntext\\f0\\'B7\\tab}two\\par\r\n"
      "\\pard{\\pntext 1.\\tab}{\\*\\pn\\pnlvlbody\\pndec{\\pntxta.}}\\fi-360\\li360 first\\par\r\n"
      "\\pard\\plain a{\\pict\\wmetafile8\\picw100 0100090000037800}b{\\v hidden}c\\~d\\_e\\-f\\emdash g\\endash h\\lquote i\\rquote j\\ldblquote k\\rdblquote l\\bullet\\tab m\\line n\\par\r\n"
      "{\\field{\\*\\fldinst HYPERLINK \"http://example.com\"}{\\fldrslt link text}}\\par\r\n"
      "\\trowd\\cellx1000\\cellx2000\\intbl cell one\\cell cell two\\cell\\row\r\n"
      "\\pard\\page after the break\\par\r\n"
      "\\pard\\pagebb\\qr also\\par\r\n"
      "{\\bin5 }{\\}x}\\par not text\r\nlast\\\r\n}\r\ntrailing junk";
  Document read(a);
  CHECK(read_rtf(bytes_of(foreign), &read) == Status::Ok);
  check_document(read);
  const std::string expected =
      "Heading\n"
      "Caf\xC3\xA9 costs \xE2\x82\xAC 5 \xE2\x82\xAC \xF0\x9F\x98\x80 and italic both then under gone red blue mono serif fixed\n"
      "one\ntwo\nfirst\n"
      "abc\xC2\xA0" "d\xE2\x80\x91" "ef\xE2\x80\x94g\xE2\x80\x93h\xE2\x80\x98i\xE2\x80\x99j\xE2\x80\x9Ck\xE2\x80\x9Dl\xE2\x80\xA2\tm\xE2\x80\xA8n\n"
      "link text\n"
      "cell one\tcell two\t\n"
      "after the break\n"
      "also\n"
      "\nnot textlast";
  if (text_of(read) != expected) printf("  read: %s\n", text_of(read).c_str());
  CHECK(text_of(read) == expected);
  CHECK(runs_of(read.paragraph(0)) == "0-7:Bs44" && read.paragraph(0).style().alignment == Alignment::Center && read.paragraph(0).style().space_after == 200 &&
        read.paragraph(0).style().line_spacing == 115);
  CHECK(read.paragraph(1).style().alignment == Alignment::Justify && read.paragraph(1).style().first_indent == 720 && read.paragraph(1).style().line_spacing == 100);
  CHECK(runs_of(read.paragraph(1)) == "0-31:s24f1 31-38:Is24f1 38-42:BIs24f1 42-48:s24f1 48-53:Us24f1 53-54:s24f1 54-58:Ss24f1 58-59:s24f1 59-62:s24f1c16711680 62-63:s24f1 "
                                      "63-72:s24f2c28864 72-78:s24f1 78-84:s24f2");
  CHECK(read.paragraph(2).style().list == ListKind::Bullet && read.paragraph(2).style().left_indent == 360 && read.paragraph(2).style().first_indent == 0);
  CHECK(read.paragraph(3).style().list == ListKind::Bullet && read.paragraph(4).style().list == ListKind::Number && read.paragraph(4).style().left_indent == 0);
  CHECK(read.paragraph(5).style().list == ListKind::None && runs_of(read.paragraph(5)).find("s24") != std::string::npos);
  CHECK(read.paragraph(8).style().page_break_before && !read.paragraph(7).style().page_break_before && read.paragraph(9).style().page_break_before &&
        read.paragraph(9).style().alignment == Alignment::Right);

  // Lists as Word writes them: a table of lists and \ls.
  const std::string word_lists =
      "{\\rtf1{\\*\\listtable{\\list\\listtemplateid1{\\listlevel\\levelnfc23\\leveljc0{\\leveltext\\'01\\u-3913 ?;}{\\levelnumbers;}\\fi-360\\li720}{\\listname ;}\\listid10}"
      "{\\list{\\listlevel\\levelnfc0{\\leveltext\\'02\\'00.;}{\\levelnumbers\\'01;}}\\listid20}}"
      "{\\*\\listoverridetable{\\listoverride\\listid10\\listoverridecount0\\ls1}{\\listoverride\\listid20\\ls2}}"
      "\\pard\\ls1{\\listtext\\'b7\\tab}bullet\\par\\pard\\ls2{\\listtext 1.\\tab}number\\par\\pard\\ls9 unknown\\par\\pard plain}";
  CHECK(read_rtf(bytes_of(word_lists), &read) == Status::Ok && text_of(read) == "bullet\nnumber\nunknown\nplain");
  CHECK(read.paragraph(0).style().list == ListKind::Bullet && read.paragraph(1).style().list == ListKind::Number && read.paragraph(2).style().list == ListKind::Bullet &&
        read.paragraph(3).style().list == ListKind::None);

  // Not RTF at all.
  for (const char* other : {"", "plain text", "{\\rt", "{\\RTF1 x}", " {\\rtf1 x}", "PK\x03\x04"}) {
    CHECK(read_rtf(bytes_of(other), &read) == Status::InvalidData && read.paragraph_count() == 1 && read.byte_count() == 0);
    CHECK(!looks_like_rtf(bytes_of(other)));
  }
  // The smallest files, and odd ones.
  CHECK(read_rtf(bytes_of("{\\rtf1}"), &read) == Status::Ok && text_of(read).empty());
  CHECK(read_rtf(bytes_of("{\\rtf1 a"), &read) == Status::Ok && text_of(read) == "a");
  CHECK(read_rtf(bytes_of("{\\rtf1 a\\par}"), &read) == Status::Ok && text_of(read) == "a" && read.paragraph_count() == 1);
  CHECK(read_rtf(bytes_of("{\\rtf1 a\\par\\par}"), &read) == Status::Ok && text_of(read) == "a\n" && read.paragraph_count() == 2);
  CHECK(read_rtf(bytes_of("{\\rtf1\\par}"), &read) == Status::Ok && text_of(read).empty() && read.paragraph_count() == 1);
  CHECK(read_rtf(bytes_of("{\\rtf1 a}}}}}x{\\b y}"), &read) == Status::Ok && text_of(read) == "a");   // (the file ends where its group does)
  CHECK(read_rtf(bytes_of("{\\rtf1\\fs99999999999999999999\\li-5\\u99999999 a\\'zz\\'4\\"), &read) == Status::Ok);
  check_document(read);
  CHECK(read_rtf(bytes_of("{\\rtf1\\uc2 \\u233 ??x\\uc0 \\u233 y\\uc1{\\u233\\'3f}z\\bin99999 abc"), &read) == Status::Ok && text_of(read) == "\xC3\xA9x\xC3\xA9y\xC3\xA9z");
  std::string deep = "{\\rtf1 ";
  for (int i = 0; i < 20000; ++i) deep += "{\\b ";
  deep += "deep";
  for (int i = 0; i < 20000; ++i) deep += "}";
  deep += " after}";
  CHECK(read_rtf(bytes_of(deep), &read) == Status::Ok && text_of(read) == " after");   // (what is too deep to follow is passed over)
  check_document(read);

  // Cut short at every length, and with every bit wrong in turn: read as far as it goes, or refused, and always a sound document.
  for (size_t length = 0; length <= foreign.size(); ++length) {
    const Status status = read_rtf(bytes_of(foreign.substr(0, length)), &read);
    CHECK(status == (length < 5 ? Status::InvalidData : Status::Ok));
    if ((length & 15) == 0 || status != Status::Ok) check_document(read);
  }
  for (const std::string* file : {&foreign, &word_lists}) {
    for (size_t index = 0; index < file->size(); ++index) {
      for (int bit = 0; bit < 8; ++bit) {
        std::string flipped = *file;
        flipped[index] = static_cast<char>(flipped[index] ^ (1 << bit));
        const Status status = read_rtf(bytes_of(flipped), &read);
        CHECK(status == Status::Ok || (status == Status::InvalidData && index < 5));
        if (bit == 0) check_document(read);
      }
    }
  }
  uint32_t seed = 5;
  for (int round = 0; round < 300; ++round) {
    std::string noise = "{\\rtf1";
    const char* const parts[] = {"{", "}", "\\", "\\par ", "\\'", "\\u", "-", "9", " ", "a", "\\*", "\\fonttbl", "\\colortbl", ";", "\\pn", "\\bin", "\xFF", "\\f1", "\\cf2", "\\red9", "\\pard", "\\page ", "\\ls1"};
    for (int i = 0; i < 80; ++i) {
      seed = seed * 1664525u + 1013904223u;
      noise += parts[(seed >> 8) % (sizeof(parts) / sizeof(parts[0]))];
    }
    CHECK(read_rtf(bytes_of(noise), &read) == Status::Ok);
    check_document(read);
  }

  // Plain text.
  CHECK(read_plain_text(bytes_of("\xEF\xBB\xBF" "one\r\ntwo\n\nfour\n"), &read) == Status::Ok && text_of(read) == "one\ntwo\n\nfour" && read.paragraph_count() == 4 && !read.modified());
  String plain(a);
  CHECK(write_plain_text(read, &plain) == Status::Ok && plain.view() == "one\ntwo\n\nfour\n");
  CHECK(read_plain_text(bytes_of(""), &read) == Status::Ok && text_of(read).empty() && read.paragraph_count() == 1);
  CHECK(read_plain_text(bytes_of("no line end"), &read) == Status::Ok && text_of(read) == "no line end");
  CHECK(read_plain_text(bytes_of("bad \xFF\xFE bytes\x00!"), &read) == Status::Ok);
  check_document(read);
  CHECK(write_plain_text(sample, &plain) == Status::Ok && read_plain_text(plain.view().bytes(), &read) == Status::Ok && text_of(read) == text_of(sample));
}

// --- layout --------------------------------------------------------------------------------------------------------------------------

// Every character ten pixels wide (bold ones twelve), in a 12 + 4 pixel line at 100 % and size 22; all of it in proportion to size and zoom.
struct FixedMeasurer final : ITextMeasurer {
  uint32_t calls = 0;
  static int32_t scaled(int32_t pixels, const TextStyle& style, uint32_t zoom) { return static_cast<int32_t>(int64_t{pixels} * 64 * style.size * zoom / (22 * 100)); }
  FontMetrics metrics(const TextStyle& style, uint32_t zoom) override { return FontMetrics{scaled(12, style, zoom), scaled(4, style, zoom), 0}; }
  bool measure(const TextStyle& style, uint32_t zoom, StringView text, ArrayView<int32_t> advances) override {
    ++calls;
    for (uint64_t i = 0; i < text.size(); ++i) advances[i] = (static_cast<uint8_t>(text[i]) & 0xC0) != 0x80 ? scaled(style.bold() ? 12 : 10, style, zoom) : 0;
    return true;
  }
};

// The lines of the layout cover the text of every paragraph exactly, in order, on pages that follow each other.
void check_layout(const DocumentLayout& layout, const Document& document) {
  uint32_t paragraph = 0, offset = 0, page = 0;
  int32_t y = 0;
  CHECK(layout.line_count() >= document.paragraph_count() && layout.page_count() >= 1 && layout.first_line_of_page(0) == 0);
  for (uint32_t i = 0; i < layout.line_count(); ++i) {
    const PlacedLine& placed = layout.placed(i);
    const Line& line = layout.line(placed);
    if (placed.paragraph != paragraph) {
      CHECK(offset == document.paragraph(paragraph).size() && placed.paragraph == paragraph + 1 && placed.line == 0);
      paragraph = placed.paragraph;
      offset = 0;
    }
    CHECK(line.start == offset && line.end >= line.start && line.end <= document.paragraph(paragraph).size());
    CHECK(line.height >= 1 && line.baseline >= 0 && line.baseline <= line.height && line.x >= 0 && line.width >= 0);
    offset = line.end;
    if (placed.page != page) {
      CHECK(placed.page == page + 1 && placed.y == 0 && layout.first_line_of_page(placed.page) == i);
      page = placed.page;
      y = 0;
    }
    CHECK(placed.y >= y && placed.y + line.height <= layout.content_height() + (placed.y == 0 ? line.height : 0));
    y = placed.y + line.height;
    if (line.space_extra == 0) CHECK(line.x + line.width <= layout.content_width() * 64 || line.end - line.start <= 4);
  }
  CHECK(paragraph + 1 == document.paragraph_count() && offset == document.paragraph(paragraph).size() && page + 1 == layout.page_count());
}

bool same_layouts(const DocumentLayout& x, const DocumentLayout& y) {
  if (x.line_count() != y.line_count() || x.page_count() != y.page_count()) return false;
  for (uint32_t i = 0; i < x.line_count(); ++i) {
    const PlacedLine &px = x.placed(i), &py = y.placed(i);
    const Line &lx = x.line(px), &ly = y.line(py);
    if (px.paragraph != py.paragraph || px.line != py.line || px.page != py.page || px.y != py.y || lx.start != ly.start || lx.end != ly.end || lx.x != ly.x ||
        lx.width != ly.width || lx.height != ly.height || lx.space_extra != ly.space_extra)
      return false;
  }
  return true;
}

void test_layout(TestAllocator& a) {
  FixedMeasurer fixed;
  Document d(a);
  DocumentLayout layout(a);
  // US Letter at 96 to the inch: 816 x 1056 pixels, 624 x 864 for the text: 62 characters and 54 lines.
  CHECK(layout.update(d, fixed));
  CHECK(layout.page_width() == 816 && layout.page_height() == 1056 && layout.content_left() == 96 && layout.content_top() == 96 && layout.content_width() == 624 &&
        layout.content_height() == 864);
  CHECK(layout.page_count() == 1 && layout.line_count() == 1 && layout.line(layout.placed(0)).height == 16 && layout.line(layout.placed(0)).baseline == 12);
  DocumentLayout::Caret caret = layout.caret(at(0, 0));
  CHECK(caret.page == 0 && caret.x == 96 && caret.y == 96 && caret.height == 16);
  CHECK(layout.hit(0, 0, 0) == at(0, 0) && layout.hit(0, 5000, 5000) == at(0, 0) && layout.hit(7, -50, -50) == at(0, 0));

  Position end;
  std::string words;
  for (int i = 0; i < 40; ++i) words += "word" + std::to_string(i % 10) + " ";   // 6 characters each: 10 to a line, with 2 over
  CHECK(d.replace(Range(), sv(words), nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(layout.update(d, fixed));
  check_layout(layout, d);
  CHECK(layout.line_count() == 4);
  for (uint32_t i = 0; i < 4; ++i) {
    const Line& line = layout.line(layout.placed(i));
    CHECK(line.start == i * 60 && line.end == (i + 1) * 60 && line.width == 59 * 640 && line.x == 0 && layout.placed(i).y == static_cast<int32_t>(i) * 16);
  }
  // The caret: at the end of a line that goes on it shows at the start of the next; a click finds what it shows.
  caret = layout.caret(at(0, 59));
  CHECK(caret.x == 96 + 590 && caret.y == 96);
  caret = layout.caret(at(0, 60));
  CHECK(caret.x == 96 && caret.y == 96 + 16);
  CHECK(layout.line_of(at(0, 59)) == 0 && layout.line_of(at(0, 60)) == 1 && layout.line_of(at(0, 240)) == 3 && layout.line_of(at(9, 9)) == 3);
  CHECK(layout.hit(0, 96 + 24, 96 + 3) == at(0, 2) && layout.hit(0, 96 + 26, 96 + 3) == at(0, 3) && layout.hit(0, 0, 96 + 20) == at(0, 60));
  CHECK(layout.hit(0, 800, 96 + 3) == at(0, 59) && layout.hit(0, 800, 96 + 60) == at(0, 240) && layout.hit(0, 96 + 12, 900) == at(0, 181));
  for (uint32_t offset = 0; offset <= 240; ++offset) {
    caret = layout.caret(at(0, offset));
    const Position back = layout.hit(caret.page, caret.x, caret.y + 1);
    CHECK(back == at(0, offset));
  }

  // A word longer than a line is broken where the line ends; a hyphen is a place to break.
  Document longword(a);
  CHECK(longword.replace(Range(), sv(std::string(150, 'x') + " well-known-and-rather-long-compound-word-that-does-not-fit-at-all-here"), nullptr, EditKind::Other, &end) == Status::Ok);
  DocumentLayout second(a);
  CHECK(second.update(longword, fixed));
  check_layout(second, longword);
  // (two lines of x; the rest of them with the words up to a hyphen that still fit; the rest)
  CHECK(second.line_count() == 4 && second.line(second.placed(0)).end == 62 && second.line(second.placed(1)).end == 124 && second.line(second.placed(2)).end == 178 &&
        second.line(second.placed(3)).end == 221);

  // Alignment, indents, soft breaks, tabs.
  Document styled(a);
  CHECK(styled.replace(Range(), "centered\nright\njustified text that goes on over more than one line so that the first is spread out wide\nindented first line and "
                                "then the rest of it, long enough to wrap around\nsoft\xE2\x80\xA8" "break\na\tb\tc\n\none\ntwo\nthree\nbullet",
                       nullptr, EditKind::Other, &end) == Status::Ok);
  ParagraphStyle style;
  style.alignment = Alignment::Center;
  CHECK(styled.set_paragraph_style(range(0, 0, 0, 0), paragraph_mask::kAlignment, style) == Status::Ok);
  style.alignment = Alignment::Right;
  CHECK(styled.set_paragraph_style(range(1, 0, 1, 0), paragraph_mask::kAlignment, style) == Status::Ok);
  style.alignment = Alignment::Justify;
  CHECK(styled.set_paragraph_style(range(2, 0, 2, 0), paragraph_mask::kAlignment, style) == Status::Ok);
  style = ParagraphStyle();
  style.left_indent = 1440;
  style.first_indent = -720;
  style.line_spacing = 200;
  style.space_after = 300;
  CHECK(styled.set_paragraph_style(range(3, 0, 3, 0), paragraph_mask::kAll, style) == Status::Ok);
  style = ParagraphStyle();
  style.list = ListKind::Number;
  CHECK(styled.set_paragraph_style(range(7, 0, 9, 0), paragraph_mask::kList, style) == Status::Ok);
  style.list = ListKind::Bullet;
  style.left_indent = 720;
  CHECK(styled.set_paragraph_style(range(10, 0, 10, 0), paragraph_mask::kList | paragraph_mask::kLeftIndent, style) == Status::Ok);
  DocumentLayout third(a);
  CHECK(third.update(styled, fixed));
  check_layout(third, styled);
  auto line_at = [&](uint32_t paragraph, uint32_t line) -> const Line& { return third.line(third.placed(third.line_of(at(paragraph, 0)) + line)); };
  CHECK(line_at(0, 0).x == (624 - 80) / 2 * 64 && line_at(1, 0).x == (624 - 50) * 64);
  // justified: 10 words of the first line, 61 characters and 9... the blanks share what is left; the last line is not spread
  const Line& spread = line_at(2, 0);
  CHECK(spread.space_extra > 0 && spread.x == 0 && third.x_of(third.placed(third.line_of(at(2, 0))), spread.end - 1) == 624 * 64 - spread.space_extra % 64 * 0 - (624 * 64 - spread.width) % spread.space_extra);
  CHECK(line_at(2, 1).space_extra == 0);
  CHECK(line_at(3, 0).x == 48 * 64 && line_at(3, 1).x == 96 * 64 && line_at(3, 0).height == 32 && line_at(3, 0).baseline == 20);
  const uint32_t after_indented = third.line_of(at(4, 0));
  CHECK(third.placed(after_indented).y == third.placed(after_indented - 1).y + 32 + 20);   // (the space after: 300 twips are 20 pixels)
  // the soft break ends a line; the caret goes to both sides of it
  CHECK(line_at(4, 0).end == 7 && line_at(4, 1).start == 7 && line_at(4, 1).end == 12 && line_at(4, 0).width == 40 * 64);
  CHECK(third.line_of(at(4, 4)) == after_indented && third.line_of(at(4, 7)) == after_indented + 1);
  CHECK(third.hit(0, 700, 96 + third.placed(after_indented).y + 2) == at(4, 4));
  // tabs go to the next half inch (48 pixels)
  const PlacedLine& tabbed = third.placed(third.line_of(at(5, 0)));
  CHECK(third.x_of(tabbed, 1) == 10 * 64 && third.x_of(tabbed, 2) == 48 * 64 && third.x_of(tabbed, 3) == 58 * 64 && third.x_of(tabbed, 4) == 96 * 64);
  // an empty paragraph is a line; lists stand in by their bullet and count themselves
  CHECK(line_at(6, 0).start == 0 && line_at(6, 0).end == 0 && line_at(6, 0).height == 16);
  CHECK(line_at(7, 0).x == 24 * 64 && line_at(10, 0).x == (48 + 24) * 64);
  CHECK(third.number_of(6) == 0 && third.number_of(7) == 1 && third.number_of(8) == 2 && third.number_of(9) == 3 && third.number_of(10) == 0 && third.number_of(99) == 0);
  // every position has a caret, and a click on a caret gives the position back
  for (uint32_t p = 0; p < styled.paragraph_count(); ++p) {
    for (Position position = at(p, 0);; position = styled.next_character(position)) {
      if (position.paragraph != p) break;
      caret = third.caret(position);
      // (but for the blank a line was broken at, where the caret shows at the start of the next line, and a justified line's fractions)
      const Position back = third.hit(caret.page, caret.x, caret.y + 1);
      const uint32_t line = third.line_of(position);
      const bool justified = third.line(third.placed(line)).space_extra != 0;
      if (!(back == position) && !justified) printf("  %u:%u came back as %u:%u\n", position.paragraph, position.offset, back.paragraph, back.offset);
      CHECK(back == position || justified);
      if (position == at(p, styled.paragraph(p).size())) break;
    }
  }

  // Pages: 54 lines to a page; a page break starts one; a larger font is a taller line.
  Document pages(a);
  std::string lines;
  for (int i = 0; i < 130; ++i) lines += "line\n";
  CHECK(pages.replace(Range(), sv(lines), nullptr, EditKind::Other, &end) == Status::Ok);
  DocumentLayout paged(a);
  CHECK(paged.update(pages, fixed));
  check_layout(paged, pages);
  CHECK(paged.page_count() == 3 && paged.first_line_of_page(1) == 54 && paged.first_line_of_page(2) == 108 && paged.first_line_of_page(3) == 131);
  caret = paged.caret(at(54, 2));
  CHECK(caret.page == 1 && caret.y == 96 && caret.x == 96 + 20);
  CHECK(paged.hit(2, 96, 96 + 16 * 3 + 1) == at(111, 0) && paged.hit(1, 96 + 31, 2000) == at(107, 3));
  ParagraphStyle breaks;
  breaks.page_break_before = true;
  CHECK(pages.set_paragraph_style(range(10, 0, 10, 0), paragraph_mask::kPageBreak, breaks) == Status::Ok);
  CHECK(pages.set_paragraph_style(range(0, 0, 0, 0), paragraph_mask::kPageBreak, breaks) == Status::Ok);   // (at the very top: no empty page)
  TextStyle large;
  large.size = 44;
  CHECK(pages.set_text_style(range(11, 1, 11, 2), text_mask::kSize, large) == Status::Ok);
  const uint32_t calls = fixed.calls;
  CHECK(paged.update(pages, fixed));
  CHECK(fixed.calls == calls + 3 + 1 + 1);   // (only the paragraphs that changed were set again: the first two each once, the third as its three runs)
  check_layout(paged, pages);
  CHECK(paged.page_count() == 4 && paged.first_line_of_page(1) == 10 && paged.placed(11).y == 16 && paged.line(paged.placed(11)).height == 32 &&
        paged.line(paged.placed(11)).baseline == 24 && paged.placed(12).y == 48);
  DocumentLayout fresh(a);
  CHECK(fresh.update(pages, fixed) && same_layouts(paged, fresh));
  const uint32_t unchanged = fixed.calls;
  CHECK(paged.update(pages, fixed) && fixed.calls == unchanged);
  // Paragraphs come and go: what is before and after keeps its lines.
  CHECK(pages.replace(range(40, 2, 40, 2), "A\nB\nC", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(paged.update(pages, fixed) && fixed.calls == unchanged + 3 && fresh.update(pages, fixed) && same_layouts(paged, fresh));
  CHECK(pages.replace(range(5, 1, 100, 3), "", nullptr, EditKind::Other, &end) == Status::Ok);
  CHECK(paged.update(pages, fixed) && fresh.update(pages, fixed) && same_layouts(paged, fresh));
  CHECK(pages.undo(nullptr) && pages.undo(nullptr) && paged.update(pages, fixed) && fresh.update(pages, fixed) && same_layouts(paged, fresh));
  check_layout(paged, pages);

  // Zoom and paper.
  paged.set_zoom(200);
  CHECK(paged.update(pages, fixed) && paged.page_width() == 1632 && paged.content_width() == 1248 && paged.line(paged.placed(0)).height == 32 && paged.page_count() == 4);
  check_layout(paged, pages);
  paged.set_zoom(5);
  CHECK(paged.zoom() == DocumentLayout::kMinZoom);
  paged.set_zoom(9999);
  CHECK(paged.zoom() == DocumentLayout::kMaxZoom && paged.update(pages, fixed));
  check_layout(paged, pages);
  paged.set_zoom(100);
  PageSetup a4;
  a4.width = 11906;
  a4.height = 16838;
  paged.set_page(a4);
  CHECK(paged.update(pages, fixed) && paged.page_width() == 793 && paged.page_height() == 1122);
  check_layout(paged, pages);
  PageSetup silly;
  silly.width = 10;
  silly.height = 4000000000u;
  silly.margin_left = silly.margin_top = 4000000000u;
  paged.set_page(silly);
  CHECK(paged.update(pages, fixed) && paged.content_width() >= 90 && paged.content_height() >= 90);
  check_layout(paged, pages);

  // Random documents: the layout always covers the text.
  uint32_t seed = 31337;
  for (int round = 0; round < 60; ++round) {
    Document random(a);
    std::string text;
    for (int i = 0; i < 300; ++i) {
      seed = seed * 1664525u + 1013904223u;
      text += "aaaa bb  -\t\n\xC3\xA9x.,"[(seed >> 8) % 15] == '\xC3' ? std::string("\xC3\xA9") : std::string(1, "aaaa bb  -\t\nzzx.,"[(seed >> 8) % 15]);
      if ((seed >> 20) % 40 == 0) text += kLineBreak;
    }
    CHECK(random.replace(Range(), sv(text), nullptr, EditKind::Other, &end) == Status::Ok);
    for (uint32_t p = 0; p < random.paragraph_count(); ++p) {
      seed = seed * 1664525u + 1013904223u;
      ParagraphStyle s;
      s.alignment = static_cast<Alignment>((seed >> 8) & 3);
      s.list = static_cast<ListKind>((seed >> 10) % 3);
      s.left_indent = static_cast<uint16_t>(((seed >> 12) % 6) * 720);
      s.first_indent = static_cast<int16_t>(static_cast<int32_t>((seed >> 16) % 5) * 360 - 720);
      s.line_spacing = static_cast<uint16_t>(50 + (seed >> 20) % 300);
      CHECK(random.set_paragraph_style(range(p, 0, p, 0), paragraph_mask::kAll, s) == Status::Ok);
      TextStyle t;
      t.size = static_cast<uint16_t>(12 + (seed >> 9) % 180);
      t.flags = static_cast<uint8_t>((seed >> 5) & 1);
      const uint32_t size = random.paragraph(p).size();
      CHECK(random.set_text_style(random.ordered(range(p, size / 3, p, size)), text_mask::kSize | text_mask::kBold, t) == Status::Ok);
    }
    DocumentLayout any(a);
    any.set_zoom(50 + (seed >> 7) % 200);
    CHECK(any.update(random, fixed));
    check_layout(any, random);
    for (Position position = random.start();; position = random.next_character(position)) {
      const DocumentLayout::Caret c = any.caret(position);
      CHECK(c.page < any.page_count() && c.height >= 1 && c.x >= 0 && c.y >= 0);
      const Position back = any.hit(c.page, c.x, c.y);
      CHECK(back.paragraph < random.paragraph_count() && back.offset <= random.paragraph(back.paragraph).size());
      if (position == random.end()) break;
    }
  }
}

// The system's fonts measure it: proportional, bold wider than regular, larger taller.
void test_fonts(TestAllocator& a) {
  font::FontSet fonts(a);
  CHECK(fonts.add_bundled_fonts());
  FontMeasurer measurer(a, fonts);
  TextStyle plain, bold = with(TextStyle::kBold), serif, mono, large;
  serif.family = FontFamily::Serif;
  mono.family = FontFamily::Mono;
  large.size = 44;
  const std::string text = "Wide MMM and thin iii";
  auto width = [&](const TextStyle& style, uint32_t zoom) {
    std::vector<int32_t> advances(text.size(), -1);
    CHECK(measurer.measure(style, zoom, sv(text), ArrayView<int32_t>(advances.data(), advances.size())));
    int64_t sum = 0;
    for (int32_t advance : advances) {
      CHECK(advance > 0);
      sum += advance;
    }
    return sum;
  };
  const int64_t regular = width(plain, 100);
  CHECK(regular > 64 * 80 && regular < 64 * 220);
  CHECK(width(bold, 100) > regular && width(large, 100) > regular * 19 / 10 && width(large, 100) < regular * 21 / 10 && width(plain, 200) > regular * 19 / 10);
  CHECK(width(serif, 100) != regular && width(mono, 100) != regular);
  {
    std::vector<int32_t> advances(text.size());
    CHECK(measurer.measure(plain, 100, sv(text), ArrayView<int32_t>(advances.data(), advances.size())) && advances[5] > advances[17] * 2);   // M and i
    CHECK(measurer.measure(mono, 100, sv(text), ArrayView<int32_t>(advances.data(), advances.size())) && advances[5] == advances[17]);
    const std::string accented = "\xC3\xA9\xE2\x82\xAC";
    advances.assign(accented.size(), -1);
    CHECK(measurer.measure(plain, 100, sv(accented), ArrayView<int32_t>(advances.data(), advances.size())));
    CHECK(advances[0] > 0 && advances[1] == 0 && advances[2] > 0 && advances[3] == 0 && advances[4] == 0);
  }
  const FontMetrics small = measurer.metrics(plain, 100), tall = measurer.metrics(large, 100);
  CHECK(small.ascent > 64 * 8 && small.descent > 64 && small.ascent < 64 * 20 && tall.ascent > small.ascent * 19 / 10);

  Document d(a);
  build_sample(&d);
  DocumentLayout layout(a);
  CHECK(layout.update(d, measurer));
  check_layout(layout, d);
  CHECK(layout.page_count() == 2 && layout.line_count() > d.paragraph_count());   // (the page break before the last paragraph; the long paragraph wraps)
  for (Position position = d.start();; position = d.next_character(position)) {
    const DocumentLayout::Caret c = layout.caret(position);
    const Position back = layout.hit(c.page, c.x, c.y + 1);
    CHECK(back.paragraph == position.paragraph);
    if (position == d.end()) break;
  }
}

// --- running out of memory -----------------------------------------------------------------------------------------------------------

template <class Work>
void starve(TestAllocator& a, const char* what, Work&& work) {
  bool finished = false, refused = false;
  for (int64_t n = 0; n < 20000 && !finished; ++n) {
    a.left = n;
    const Status status = work();
    a.left = -1;
    if (status != Status::Ok && status != Status::OutOfMemory) printf("  %s: status %d with %lld allocations\n", what, static_cast<int>(status), static_cast<long long>(n));
    CHECK(status == Status::Ok || status == Status::OutOfMemory);
    finished = status == Status::Ok;
    refused |= status == Status::OutOfMemory;
  }
  CHECK(finished && refused);
}

void test_out_of_memory(TestAllocator& a) {
  Document d(a);
  build_sample(&d);
  const std::string before = text_of(d);
  String rtf(a);
  CHECK(write_rtf(d, &rtf) == Status::Ok);
  const std::string file = str(rtf.view());
  auto unchanged = [&] {
    a.left = -1;
    String now(a);
    return write_rtf(d, &now) == Status::Ok && str(now.view()) == file;
  };

  // A change that fails changes nothing; one that works can be undone (and the undo may fail and be tried again).
  starve(a, "replace", [&] {
    Position end;
    const Status status = d.replace(range(1, 20, 4, 3), "new\ntext\nover three lines", nullptr, EditKind::Other, &end);
    if (status != Status::Ok) CHECK(unchanged());
    return status;
  });
  check_document(d);
  starve(a, "undo", [&] { return d.undo(nullptr) ? Status::Ok : Status::OutOfMemory; });
  CHECK(unchanged());
  starve(a, "style", [&] {
    const Status status = d.set_text_style(range(0, 3, 9, 2), text_mask::kBold | text_mask::kSize, with(TextStyle::kBold));
    if (status != Status::Ok) CHECK(unchanged());
    return status;
  });
  CHECK(d.undo(nullptr) && unchanged());
  starve(a, "paragraph style", [&] {
    ParagraphStyle style;
    style.alignment = Alignment::Right;
    const Status status = d.set_paragraph_style(range(0, 0, 9, 0), paragraph_mask::kAlignment, style);
    if (status != Status::Ok) CHECK(unchanged());
    return status;
  });
  CHECK(d.undo(nullptr) && unchanged());
  starve(a, "replace all", [&] {
    uint32_t count = 0;
    Position end;
    const Status status = d.replace_all("i", "III", false, &count, &end);
    if (status != Status::Ok) CHECK(unchanged());
    return status;
  });
  check_document(d);
  CHECK(d.undo(nullptr) && unchanged());
  Document clip(a);
  starve(a, "copy", [&] { return d.copy_range(range(0, 3, 6, 1), &clip); });
  starve(a, "paste", [&] {
    Position end;
    const Status status = d.replace_with(range(2, 1, 3, 4), clip, &end);
    if (status != Status::Ok) CHECK(unchanged());
    return status;
  });
  check_document(d);
  CHECK(d.undo(nullptr) && unchanged());
  starve(a, "typing", [&] {
    Position end;
    return d.replace(range(1, 5, 1, 5), "q", nullptr, EditKind::Typing, &end);
  });
  CHECK(d.undo(nullptr) && unchanged() && text_of(d) == before);

  starve(a, "write rtf", [&] {
    String out(a);
    return write_rtf(d, &out);
  });
  starve(a, "read rtf", [&] {
    Document read(a);
    if (read.paragraph_count() == 0) return Status::OutOfMemory;   // (not even the empty document could be made)
    const Status status = read_rtf(bytes_of(file), &read);
    if (status == Status::Ok) CHECK(same_documents(d, read));
    return status;
  });
  starve(a, "read text", [&] {
    Document read(a);
    if (read.paragraph_count() == 0) return Status::OutOfMemory;
    return read_plain_text(bytes_of(before), &read);
  });
  FixedMeasurer fixed;
  starve(a, "layout", [&] {
    DocumentLayout layout(a);
    if (!layout.update(d, fixed)) return Status::OutOfMemory;
    check_layout(layout, d);
    return Status::Ok;
  });
  // A layout that failed halfway through a change is whole again at the next update.
  DocumentLayout layout(a);
  CHECK(layout.update(d, fixed));
  Position end;
  CHECK(d.replace(range(1, 5, 1, 5), "some more words\nand a line", nullptr, EditKind::Other, &end) == Status::Ok);
  starve(a, "layout again", [&] { return layout.update(d, fixed) ? Status::Ok : Status::OutOfMemory; });
  check_layout(layout, d);
  DocumentLayout fresh(a);
  CHECK(fresh.update(d, fixed) && same_layouts(layout, fresh));
}

// --- Right-to-left text

// The level of every character, as digits.
std::string levels_of(TestAllocator& a, const std::string& text, uint8_t* base) {
  std::vector<uint8_t> levels(text.size());
  CHECK(resolve_levels(a, sv(text), ArrayView<uint8_t>(levels.data(), levels.size()), base));
  std::string out;
  for (size_t i = 0; i < text.size(); ++i)
    if ((static_cast<uint8_t>(text[i]) & 0xC0) != 0x80) out += static_cast<char>('0' + levels[i]);
  return out;
}

// What a line shows from left to right, with the marks left out.
std::string seen(const DocumentLayout& layout, const Document& document, uint32_t line_index) {
  const PlacedLine& placed = layout.placed(line_index);
  const Line& line = layout.line(placed);
  const std::string text = str(document.paragraph(placed.paragraph).text());
  std::vector<std::pair<int32_t, std::string>> parts;
  for (uint32_t i = line.start; i < line.end;) {
    uint32_t next = i + 1;
    while (next < line.end && (static_cast<uint8_t>(text[next]) & 0xC0) == 0x80) ++next;
    if (layout.advance_of(placed, i) > 0) parts.push_back({layout.visual_x_of(placed, i), text.substr(i, next - i)});
    i = next;
  }
  std::sort(parts.begin(), parts.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
  std::string out;
  for (const auto& part : parts) out += part.second;
  return out;
}

// Like FixedMeasurer, with the marks of Hebrew taking no room.
struct MarkMeasurer final : ITextMeasurer {
  FixedMeasurer fixed;
  FontMetrics metrics(const TextStyle& style, uint32_t zoom) override { return fixed.metrics(style, zoom); }
  bool measure(const TextStyle& style, uint32_t zoom, StringView text, ArrayView<int32_t> advances) override {
    if (!fixed.measure(style, zoom, text, advances)) return false;
    for (uint64_t at = 0; at < text.size();) {
      const uint64_t start = at;
      if (hebrew_mark_place(font::decode_utf8(text, &at)) != MarkPlace::None) advances[start] = 0;
    }
    return true;
  }
};

void test_right_to_left(TestAllocator& a) {
  const std::string alef = "\xD7\x90", bet = "\xD7\x91", gimel = "\xD7\x92", dagesh = "\xD6\xBC", qamats = "\xD6\xB8", shin_dot = "\xD7\x81";
  uint8_t base = 9;
  CHECK(!has_right_to_left("plain text \xC3\xA9 \xE2\x80\x9Cquoted\xE2\x80\x9D") && has_right_to_left(sv("x" + alef)) && !has_right_to_left(""));
  CHECK(levels_of(a, "ab 12", &base) == "00000" && base == 0);
  CHECK(levels_of(a, "a " + alef + " " + bet + " c", &base) == "0011100" && base == 0);
  CHECK(levels_of(a, alef + " 12, b" , &base) == "1122112" && base == 1);
  CHECK(levels_of(a, "1 " + alef + "(b)" + gimel, &base) == "2111211" && base == 1);
  CHECK(levels_of(a, "a (" + alef + ") b", &base) == "0001000" && base == 0);
  CHECK(levels_of(a, alef + dagesh + "1.5%", &base) == "112222" && base == 1);
  CHECK(levels_of(a, "", &base).empty() && base == 0);
  CHECK(mirrored('(') == ')' && mirrored('x') == 'x' && mirrored(0xAB) == 0xBB);
  CHECK(hebrew_mark_place(0x05BC) == MarkPlace::Centre && hebrew_mark_place(0x05B8) == MarkPlace::Below && hebrew_mark_place(0x05D0) == MarkPlace::None);

  MarkMeasurer measurer;
  {
    // A verse number, a pointed word, and a word.
    Document d(a);
    const std::string text = "7 " + bet + dagesh + qamats + alef + " " + gimel;
    CHECK(d.append_text(sv(text), TextStyle()) == Status::Ok);
    DocumentLayout layout(a);
    CHECK(layout.update(d, measurer) && layout.is_bidirectional(0) && layout.is_right_to_left(0));
    const PlacedLine& placed = layout.placed(0);
    CHECK(seen(layout, d, 0) == gimel + " " + alef + bet + " 7");
    // It ends at the right edge, and starts there for the caret.
    const int32_t width = layout.content_width() * 64, one = layout.advance_of(placed, 0);
    CHECK(layout.x_of(placed, 0) == width || layout.x_of(placed, 0) == width - one);   // (a number reads from left to right)
    CHECK(layout.x_of(placed, 2) == layout.visual_x_of(placed, 2) + one);
    // The dagesh stands in the letter, the vowel under its middle.
    CHECK(layout.visual_x_of(placed, 4) == layout.visual_x_of(placed, 2) + one / 2 && layout.visual_x_of(placed, 6) == layout.visual_x_of(placed, 2) + one / 2);
    // Every place on the line gives the character that is there.
    for (uint32_t at : {2u, 8u, 10u, 11u}) {
      const int32_t left = layout.visual_x_of(placed, at);
      CHECK((layout.position_on_line(0, left + one - 1) == Position{0, at}));
    }
    CHECK((layout.position_on_line(0, layout.visual_x_of(placed, 2) + 1) == Position{0, 8}));   // (the left half: after the letter and its marks)
    CHECK((layout.position_on_line(0, 0) == Position{0, static_cast<uint32_t>(text.size())}));
    CHECK(layout.x_of(placed, static_cast<uint32_t>(text.size())) == layout.visual_x_of(placed, 11));
  }
  {
    // Text that wraps: each line is turned round on its own, and the words keep their order from line to line.
    Document d(a);
    std::string text;
    for (int i = 0; i < 60; ++i) text += alef + bet + gimel + " ";
    text += "end";
    CHECK(d.append_text(sv(text), TextStyle()) == Status::Ok);
    DocumentLayout layout(a);
    CHECK(layout.update(d, measurer) && layout.line_count() > 2);
    uint32_t end = 0;
    for (uint32_t i = 0; i < layout.line_count(); ++i) {
      const Line& line = layout.line(layout.placed(i));
      CHECK(line.start == end);
      end = line.end;
      if (i + 1 < layout.line_count()) CHECK(layout.x_of(layout.placed(i), line.start) == layout.content_width() * 64);
    }
    CHECK(end == text.size());
    CHECK(seen(layout, d, layout.line_count() - 1).substr(0, 3) == "end");
  }
  {
    // Left-to-right text around a Hebrew word, with selection drawn in the stretches it is seen in, and every allocation failing.
    Document d(a);
    const std::string text = "word " + alef + bet + " (" + shin_dot + ") more";
    CHECK(d.append_text(sv(text), TextStyle()) == Status::Ok);
    starve(a, "bidirectional layout", [&] {
      DocumentLayout layout(a);
      return layout.update(d, measurer) ? Status::Ok : Status::OutOfMemory;
    });
    DocumentLayout layout(a);
    CHECK(layout.update(d, measurer) && !layout.is_right_to_left(0));
    CHECK(seen(layout, d, 0).find(bet + alef) == 5);
    font::FontSet fonts(a);
    FontMeasurer real(a, fonts);
    DocumentLayout drawn(a);
    CHECK(drawn.update(d, real));
    struct Sink final : IPageSink {
      std::vector<graphics::Rect2D> rects;
      std::vector<std::pair<int64_t, std::string>> glyphs;
      void glyph(const PageGlyph& g) override { glyphs.push_back({g.x, str(g.text)}); }
      void fill_rect(const graphics::Rect2D& rect, uint32_t) override { rects.push_back(rect); }
    } sink;
    PagePainter painter(a, real);
    PagePainter::Selection selection;
    selection.range = Range{Position{0, 2}, Position{0, 7}};   // "rd " and the alef: two stretches, since the bet is seen between them
    painter.paint(sink, d, drawn, 0, 0, 0, 0, 10000, selection);
    CHECK(sink.rects.size() == 2 && sink.rects[0].x + int32_t(sink.rects[0].width) < sink.rects[1].x);
    int64_t alef_x = -1, bet_x = -1;
    for (const auto& g : sink.glyphs) {
      if (g.second == alef) alef_x = g.first;
      if (g.second == bet) bet_x = g.first;
    }
    CHECK(bet_x >= 0 && alef_x > bet_x);
  }
  // Any bytes at all: nothing is read or written outside, and every place on a line gives a position on it.
  uint32_t seed = 99;
  const std::string pieces[] = {alef, bet, dagesh, qamats, shin_dot, " ", "(", ")", "a", "1", ".", "\t", "\xE2\x80\xA8", "\xD8\xA7", "\xD9\xA1", "\xE1\xBC\x84", "-", "[", "]"};
  for (int round = 0; round < 300; ++round) {
    std::string text;
    for (uint32_t n = (seed = seed * 1664525u + 1013904223u) >> 24; n != 0; --n) text += pieces[((seed = seed * 1664525u + 1013904223u) >> 8) % (sizeof(pieces) / sizeof(pieces[0]))];
    Document d(a);
    CHECK(d.append_text(sv(text), TextStyle()) == Status::Ok);
    DocumentLayout layout(a);
    CHECK(layout.update(d, measurer));
    check_layout(layout, d);
    for (uint32_t i = 0; i < layout.line_count(); ++i) {
      const Line& line = layout.line(layout.placed(i));
      for (int32_t x = -64; x < layout.content_width() * 64 + 640; x += 333) {
        const Position p = layout.position_on_line(i, x);
        CHECK(p.paragraph == layout.placed(i).paragraph && p.offset >= line.start && p.offset <= line.end);
      }
    }
  }
}

}  // namespace

int main() {
  TestAllocator a;
  test_editing(a);
  test_styles(a);
  test_moving(a);
  test_replace_all(a);
  test_random_edits(a);
  test_rtf(a);
  test_layout(a);
  test_fonts(a);
  test_right_to_left(a);
  test_out_of_memory(a);
  if (g_failed) {
    printf("WordProcessorTest: %d checks FAILED\n", g_failed);
    return 1;
  }
  printf("WordProcessorTest: all checks passed\n");
  return 0;
}
