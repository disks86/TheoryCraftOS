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
// Small modules of every kind that e-Sword has, as the statements that make their databases: for BibleTest (the reader) and UiGuideTest (the window).
// `w.make(name, statements)` makes one. The texts are a few words each, made up or from the King James Version.
#pragma once
#include <string>
#include <vector>

namespace bible_test {

template <typename World>
void make_modules(World& w) {
  w.make("KJV.bblx", {"CREATE TABLE Details (Description NVARCHAR(255), Abbreviation NVARCHAR(50), Comments TEXT, Version TEXT, Font TEXT, RightToLeft BOOL, OT BOOL, NT BOOL, Apocrypha BOOL, Strong BOOL)",
                      "INSERT INTO Details VALUES ('King James Version', 'KJV', '\\b About', '3', 'Arial', 0, 1, 1, 0, 1)",
                      "CREATE TABLE Bible (Book INT, Chapter INT, Verse INT, Scripture TEXT)", "CREATE INDEX BookChapterVerseIndex ON Bible (Book, Chapter, Verse)",
                      "INSERT INTO Bible VALUES (1, 1, 2, 'And the earth{\\super H776} \\cf15\\i was\\cf0\\i0  without form'), (1, 1, 1, 'In the beginning{\\super H7225} God{\\super H430} created'),"
                      "(1, 2, 1, 'Thus the heavens'), (43, 3, 16, 'For God{\\super G2316} so loved{\\super G25} the world'), (43, 11, 35, '\\cf6 Jesus wept.\\cf0 '), (43, 3, 17, NULL), (0, 1, 1, 'no book'),"
                      "(99, 1, 1, 'no book'), (1, 1, 3, '')"});
  w.make("New.bbli", {"CREATE TABLE Details (Title TEXT, Abbreviation TEXT, Information TEXT, Version INT, RightToLeft BOOL, OldTestament BOOL, NewTestament BOOL, Strongs BOOL)",
                      "INSERT INTO Details VALUES ('A New Bible', 'NEW', '<p>About</p>', 4, 1, 0, 1, 0)", "CREATE TABLE Bible (Book INT, Chapter INT, Verse INT, Scripture TEXT)",
                      "INSERT INTO Bible VALUES (43, 1, 1, 'In the beginning was the Word<not>N1</not>')", "CREATE TABLE Notes (Book INT, Chapter INT, Verse INT, ID TEXT, Note TEXT)",
                      "INSERT INTO Notes VALUES (43, 1, 1, 'N1', 'Or <i>Logos</i>')"});
  w.make("Henry.cmtx", {"CREATE TABLE Details (Description NVARCHAR(255), Abbreviation NVARCHAR(50), Comments TEXT, Version INT)", "INSERT INTO Details VALUES ('Henry', 'MHC', '', 3)",
                        "CREATE TABLE Books (Book INT, Comments TEXT)", "INSERT INTO Books VALUES (1, 'On Genesis')", "CREATE TABLE Chapters (Book INT, Chapter INT, Comments TEXT)",
                        "INSERT INTO Chapters VALUES (1, 1, 'On chapter one')", "CREATE TABLE Verses (Book INT, ChapterBegin INT, ChapterEnd INT, VerseBegin INT, VerseEnd INT, Comments TEXT)",
                        "INSERT INTO Verses VALUES (1, 1, 1, 1, 2, 'On the first verses'), (1, 1, 2, 31, 3, 'Over the end'), (1, 1, NULL, 2, 0, 'On one verse'), (1, 1, 1, 0, 0, 'Also the chapter')"});
  w.make("New.cmti", {"CREATE TABLE Details (Title TEXT, Abbreviation TEXT, Information TEXT, Version INT)", "INSERT INTO Details VALUES ('New Notes', 'NN', '', 4)",
                      "CREATE TABLE BookCommentary (Book INT, Comments TEXT)", "CREATE TABLE ChapterCommentary (Book INT, Chapter INT, Comments TEXT)", "INSERT INTO ChapterCommentary VALUES (43, 3, '<p>Chapter</p>')",
                      "CREATE TABLE VerseCommentary (Book INT, ChapterBegin INT, ChapterEnd INT, VerseBegin INT, VerseEnd INT, Comments TEXT)", "INSERT INTO VerseCommentary VALUES (43, 3, 3, 16, 16, '<p>Verse</p>')"});
  w.make("Strong.dctx", {"CREATE TABLE Details (Description TEXT, Abbreviation TEXT, Comments TEXT, Version INT, Strong BOOL)", "INSERT INTO Details VALUES ('Strong''s', 'Strong', '', 3, 1)",
                         "CREATE TABLE Dictionary (Topic TEXT, Definition TEXT)", "CREATE INDEX TopicIndex ON Dictionary (Topic)",
                         "INSERT INTO Dictionary VALUES ('G0025', 'agapao'), ('G2316', 'theos'), ('H430', 'elohim'), ('Aaron', 'a priest'), ('100%_sure', 'odd')"});
  w.make("Book.topi", {"CREATE TABLE Details (Title TEXT, Abbreviation TEXT, Information TEXT, Version INT)", "CREATE TABLE Topics (Title TEXT, Notes TEXT)",
                       "INSERT INTO Topics VALUES ('Second', '<p>two</p>'), ('First', '<p>one</p>')"});
  w.make("Odd.refi", {"CREATE TABLE Details (Title TEXT)", "CREATE TABLE Reference (ID INT, Heading TEXT, Body TEXT)", "INSERT INTO Reference VALUES (1, 'Preface', '<p>p</p>')"});
  w.make("Daily.devx", {"CREATE TABLE Details (Description TEXT, Abbreviation TEXT)", "CREATE TABLE Devotions (Month INT, Day INT, Devotion TEXT)",
                        "INSERT INTO Devotions VALUES (12, 25, 'Glad tidings'), (2, 29, 'Morning'), (2, 29, 'Evening')"});
}

}  // namespace bible_test
