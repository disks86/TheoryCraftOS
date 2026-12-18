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

// Reads HTML into a document tree the way the HTML Standard says (section 13.2, "parsing HTML documents"): the tokenizer with all its states, the insertion
// modes, the list of active formatting elements with the adoption agency algorithm, foster parenting, foreign content (SVG and MathML), templates, quirks
// mode from the doctype, and the fragment case (innerHTML). Scripts are handed to an IScriptRunner as they are met: what they document.write is read in
// their place. Not done: the doctype as a node, and the character references that stand for two code points.
#pragma once
#include "Dom/Dom.hpp"

namespace dom {

// What runs the scripts of a page while it is read.
class IScriptRunner {
 public:
  // The text of the index-th <script src=...> of the page (counting them in the order the page names them; `src` as written); empty if it cannot be had.
  virtual StringView external(uint32_t index, StringView src) = 0;
  // The same, given the element (its crossorigin attribute decides whether the request is a CORS one). The default asks external().
  virtual StringView external_script(Node* script, uint32_t index, StringView src) {
    (void)script;
    return external(index, src);
  }
  // An external script was run, or could not be had: the runner fires load or error at its element (HTML, "execute the script element").
  virtual void external_done(Node* script, uint32_t index) { (void)script; (void)index; }
  // A <script src defer>: true if the runner runs it itself once the whole page is read (external() gives its text then). False: it is run in its place.
  virtual bool defer(Node* script, uint32_t index) { (void)script; (void)index; return false; }
  // Runs one script (`script` is its element, already in the tree). What it wrote with document.write is appended to *written.
  virtual void run(Node* script, StringView source, String* written) = 0;
  // The same for an inline script whose text starts at `line` (from 1) and `column` (from 0, in UTF-16 units) of the document, so that its errors are placed
  // in the document as browsers place them. The default runs it as run() does.
  virtual void run_inline(Node* script, StringView source, String* written, uint32_t line, uint32_t column) {
    (void)line;
    (void)column;
    run(script, source, written);
  }

 protected:
  IScriptRunner() = default;
  ~IScriptRunner() = default;
};

// Builds the page's tree under doc.root() (which should be empty). Scripts run when `scripts` is given. False if memory or the node limit ran out.
bool build_document(Document& doc, StringView html, IScriptRunner* scripts);

}  // namespace dom
