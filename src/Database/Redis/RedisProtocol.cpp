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

#include "Database/Redis/RedisProtocol.hpp"
#include "Database/NumberText.hpp"

namespace database::redis {

namespace {
bool put_text(ByteBuffer* out, StringView text) { return out->append(text.bytes()); }

bool put_size(ByteBuffer* out, char type, uint64_t n) {
  char digits[24];
  uint32_t at = sizeof digits;
  digits[--at] = '\n';
  digits[--at] = '\r';
  do digits[--at] = static_cast<char>('0' + n % 10); while (n /= 10);
  digits[--at] = type;
  return put_text(out, StringView(digits + at, sizeof digits - at));
}

bool is_big_number(StringView text) {
  uint64_t i = !text.empty() && (text[0] == '-' || text[0] == '+') ? 1 : 0;
  if (i >= text.size()) return false;
  for (; i < text.size(); ++i)
    if (static_cast<uint32_t>(text[i] - '0') >= 10) return false;
  return true;
}
}  // namespace

bool append_command(ByteBuffer* out, ArrayView<const StringView> words) {
  if (!put_size(out, '*', words.size())) [[unlikely]] return false;
  for (const StringView& word : words)
    if (!put_size(out, '$', word.size()) || !put_text(out, word) || !put_text(out, "\r\n")) [[unlikely]] return false;
  return true;
}

void ReplyParser::start() {
  reply_.clear();
  line_.clear();
  depth_ = 0;
  state_ = State::Line;
  chunked_ = too_large_ = false;
  problem_ = "";
}

void ReplyParser::check_limit() {
  if (too_large_ || (reply_.bytes_used() <= limit_ && reply_.nodes_.count() < 0xFFFFFFF0u)) return;
  too_large_ = true;   // keep reading (to stay in step with the server) and keep nothing
  reply_.clear();
}

bool ReplyParser::add_node(ReplyType type) {
  if (too_large_) return true;
  Reply::Node node;
  node.type = type;
  node.offset = reply_.text_.size();
  node.end = static_cast<uint32_t>(reply_.nodes_.count() + 1);
  return reply_.nodes_.push_back(node);
}

bool ReplyParser::keep(ConstByteView text) {
  if (too_large_) return true;
  if (!reply_.text_.append(text)) [[unlikely]] return false;
  reply_.nodes_[reply_.nodes_.count() - 1].length += text.size();
  check_limit();
  return true;
}

ReplyParser::Result ReplyParser::leaf(ReplyType type, StringView text) {
  if (!add_node(type) || !keep(text.bytes())) [[unlikely]] return Result::NoMemory;
  return value_done();
}

ReplyParser::Result ReplyParser::value_done() {
  while (depth_) {
    Frame& frame = frames_[depth_ - 1];
    ++frame.count;
    if (frame.streamed || --frame.left) return Result::More;
    --depth_;
    if (frame.attribute) {   // it only comes before a value: forget it and go on with that value
      if (!too_large_) {
        (void)reply_.nodes_.resize(frame.node);   // (it only gets shorter)
        reply_.text_.truncate(frame.text_start);
      }
      return Result::More;
    }
    if (!too_large_) {
      reply_.nodes_[frame.node].end = static_cast<uint32_t>(reply_.nodes_.count());
      reply_.nodes_[frame.node].count = frame.count;
    }
  }
  return Result::Done;
}

ReplyParser::Result ReplyParser::open(ReplyType type, uint64_t values, bool streamed, bool attribute) {
  if (values == 0 && !streamed) {
    if (attribute) return Result::More;
    return leaf(type, StringView());
  }
  if (depth_ >= kMaxDepth) [[unlikely]] return bad("the server's answer is nested too deeply");
  Frame& frame = frames_[depth_++];
  frame = Frame();
  frame.left = values;
  frame.streamed = streamed;
  frame.attribute = attribute;
  frame.node = static_cast<uint32_t>(reply_.nodes_.count());
  frame.text_start = reply_.text_.size();
  if (!add_node(type)) [[unlikely]] return Result::NoMemory;
  check_limit();
  return Result::More;
}

ReplyParser::Result ReplyParser::finish_bytes() {
  if (bytes_type_ == ReplyType::Verbatim && !too_large_) {   // "txt:" comes before the text
    Reply::Node& node = reply_.nodes_[reply_.nodes_.count() - 1];
    if (node.length < 4) [[unlikely]] return bad("the server sent a text without its format");
    node.offset += 4;
    node.length -= 4;
  }
  return value_done();
}

ReplyParser::Result ReplyParser::take_line() {
  const StringView line = line_.view();
  if (line.empty()) [[unlikely]] return bad("the server sent an empty line");
  const char type = line[0];
  const StringView rest = line.substr(1);
  int64_t n = 0;

  if (chunked_) {   // the next piece of a string whose size was not known: ";5", and ";0" at its end
    if (type != ';' || !parse_int64(rest, &n) || n < 0 || n > kMaxBulk) [[unlikely]] return bad("the server broke off a string");
    if (n == 0) {
      chunked_ = false;
      return value_done();
    }
    bytes_left_ = static_cast<uint64_t>(n);
    state_ = State::Bytes;
    return Result::More;
  }

  const bool streamed = rest == StringView("?");
  switch (type) {
    case '+': return leaf(ReplyType::Status, rest);
    case '-': return leaf(ReplyType::Error, rest);
    case ':':
      if (!parse_int64(rest, &n)) [[unlikely]] return bad("the server sent a bad integer");
      return leaf(ReplyType::Integer, rest);
    case ',': {
      double value;
      if (!parse_double(rest, &value)) [[unlikely]] return bad("the server sent a bad number");
      return leaf(ReplyType::Double, rest);
    }
    case '#':
      if (rest != StringView("t") && rest != StringView("f")) [[unlikely]] return bad("the server sent a bad boolean");
      return leaf(ReplyType::Boolean, rest[0] == 't' ? "true" : "false");
    case '(':
      if (!is_big_number(rest)) [[unlikely]] return bad("the server sent a bad number");
      return leaf(ReplyType::BigNumber, rest);
    case '_':
      if (!rest.empty()) [[unlikely]] return bad("the server sent a bad null");
      return leaf(ReplyType::Null, StringView());
    case '$': case '!': case '=': {
      bytes_type_ = type == '$' ? ReplyType::Bulk : type == '!' ? ReplyType::Error : ReplyType::Verbatim;
      if (type == '$' && streamed) {
        chunked_ = true;
        return add_node(ReplyType::Bulk) ? Result::More : Result::NoMemory;
      }
      if (!parse_int64(rest, &n) || n < -1 || n > kMaxBulk) [[unlikely]] return bad("the server sent a string of an impossible length");
      if (n == -1) return leaf(ReplyType::Null, StringView());
      if (!add_node(bytes_type_)) [[unlikely]] return Result::NoMemory;
      bytes_left_ = static_cast<uint64_t>(n);
      state_ = n ? State::Bytes : State::BytesEnd;
      return Result::More;
    }
    case '*': case '~': case '>': case '%': case '|': {
      const bool pairs = type == '%' || type == '|';
      const ReplyType kind = type == '*' ? ReplyType::Array : type == '~' ? ReplyType::Set : type == '>' ? ReplyType::Push : ReplyType::Map;
      if (streamed && type != '>' && type != '|') return open(kind, 0, true, false);
      if (!parse_int64(rest, &n) || n < -1 || n > 0x7FFFFFFF) [[unlikely]] return bad("the server sent a list of an impossible length");
      if (n == -1) return leaf(ReplyType::Null, StringView());
      return open(kind, static_cast<uint64_t>(n) * (pairs ? 2 : 1), false, type == '|');
    }
    case '.': {
      if (!rest.empty() || depth_ == 0 || !frames_[depth_ - 1].streamed) [[unlikely]] return bad("the server ended a list that was not open");
      const Frame frame = frames_[--depth_];
      if (!too_large_) {
        Reply::Node& node = reply_.nodes_[frame.node];
        if (node.type == ReplyType::Map && frame.count % 2) [[unlikely]] return bad("the server sent a field without its value");
        node.end = static_cast<uint32_t>(reply_.nodes_.count());
        node.count = frame.count;
      }
      return value_done();
    }
    default: return bad("the server sent something that is not the Redis protocol");
  }
}

ReplyParser::Result ReplyParser::feed(ConstByteView data, uint64_t* used) {
  uint64_t at = 0;
  Result result = Result::More;
  while (result == Result::More && at < data.size()) {
    if (state_ == State::Bytes) {
      const ConstByteView piece = data.subview(at).at_most(bytes_left_);
      if (!keep(piece)) [[unlikely]] {
        result = Result::NoMemory;
        break;
      }
      at += piece.size();
      bytes_left_ -= piece.size();
      if (bytes_left_ == 0) state_ = State::BytesEnd;
      continue;
    }
    const char c = static_cast<char>(data[at++]);
    if (c != '\n') {
      if (line_.size() >= kMaxLine) [[unlikely]] result = bad("the server sent a line that does not end");
      else if (!line_.push_back(c)) [[unlikely]] result = Result::NoMemory;
      continue;
    }
    if (!line_.view().ends_with('\r')) [[unlikely]] {
      result = bad("the server sent a line that does not end properly");
      break;
    }
    line_.truncate(line_.size() - 1);
    if (state_ == State::BytesEnd) {
      state_ = State::Line;
      if (!line_.empty()) [[unlikely]] result = bad("the server sent a string longer than it said");
      else if (!chunked_) result = finish_bytes();
    } else {
      result = take_line();
    }
    line_.clear();
  }
  *used = at;
  return result;
}

}  // namespace database::redis
