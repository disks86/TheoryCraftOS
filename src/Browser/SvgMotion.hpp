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

// The animation elements of a drawing (SMIL in SVG): <animate>, <set>, <animateTransform> and <animateMotion>.
//
//   timing        begin and end (offsets, id.begin, id.end, id.repeat(n), events, indefinite; lists of them), dur, repeatCount, repeatDur, min, max, restart, fill
//   values        from, to, by, values, keyTimes, keySplines, calcMode (discrete, linear, paced, spline), additive, accumulate
//   motion        path, <mpath>, values, from, to and by, keyPoints, rotate (auto, auto-reverse, an angle)
//
// The time of a drawing starts when it is first shown. advance() moves it along and works out which animations run: every start is one of the times in a list, those that depend on
// another animation are added when that one starts, ends or repeats. sample() then says what they do to the elements. SvgMoment writes that into the document while the drawing
// is drawn and takes it out again: no script, style or layout sees it. It belongs to the thread of the page.
#pragma once
#include "Browser/Svg.hpp"
#include "Dom/Dom.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/String.hpp"

namespace browser {

class SvgMotion {
 public:
  static constexpr double kNever = 1e300;

  explicit SvgMotion(allocators::IAllocator& allocator) : allocator_(allocator), animations_(allocator), calls_(allocator), results_(allocator), news_(allocator) {}

  // Finds the animations in the drawing. When they are those that are known, they go on; else the time so far is gone through again with the new ones. The nodes are
  // remembered: call this again when the document has changed. False if memory ran out.
  [[nodiscard]] bool read(dom::Node* svg);
  bool empty() const { return animations_.empty(); }
  // Does one of them wait for an event of the page (begin="click")?
  bool hears() const { return hears_; }

  // Goes on to this time, in seconds since the drawing was first shown. (Not while it is paused.)
  void advance(double now);
  double time() const { return now_; }
  // Goes to a time, also an earlier one (setCurrentTime).
  void seek(double to);
  void pause(bool on) { paused_ = on; }
  bool paused() const { return paused_; }
  // When something changes next: now, while a value moves; kNever if nothing does by itself.
  double next_change() const;

  // begin and end from outside: beginElement() and endElement(), and the events elements wait for.
  bool begin_at(uint32_t serial, double time) { return call(serial, true, time); }
  bool end_at(uint32_t serial, double time) { return call(serial, false, time); }
  void heard(const dom::Node* target, StringView event, bool bubbles);
  struct State {
    bool known = false, active = false;
    double begin = 0;                 // of the interval it is in, or of the next one (kNever: none)
    double simple_duration = kNever;
    const dom::Node* target = nullptr;
  };
  State state_of(uint32_t serial) const;

  // What the animations do at this time.
  enum class Place : uint8_t { Attribute, Property, Transform, Motion };
  struct Result {
    explicit Result(allocators::IAllocator& a) : name(a), value(a) {}
    dom::Node* node = nullptr;
    Place place = Place::Attribute;
    String name, value;
    double begun = 0;
  };
  // Works it out (`styles`: for what the elements are without it, where a style sheet says so).
  const List<Result>& sample(ISvgStyles* styles);

  // What happened since the last call: beginEvent, endEvent and repeatEvent of which element. False: nothing more.
  struct News {
    uint32_t serial = 0;
    const char* type = "";
  };
  bool take_news(News* out);

 private:
  enum class Kind : uint8_t { Animate, Set, Transform, Motion };
  enum class Mode : uint8_t { Discrete, Linear, Paced, Spline };
  enum class When : uint8_t { Offset, Begin, End, Repeat, Event, Never };
  struct Condition {
    explicit Condition(allocators::IAllocator& a) : id(a), event(a) {}
    bool begins = true;
    When when = When::Offset;
    String id, event;
    double offset = 0;
    uint32_t repeat = 0;
  };
  // A time in the lists of an animation.
  struct Instance {
    double time = 0;
    uint32_t from = 0, interval = 0;   // the animation (its place + 1) and which of its intervals this came from, when it is an end that may still move
  };
  struct Animation {
    explicit Animation(allocators::IAllocator& a)
        : name(a), type(a), conditions(a), texts(a), key_times(a), key_splines(a), key_points(a), begins(a), ends(a), track(a), reached(a), corners(a) {}
    dom::Node* element = nullptr;
    dom::Node* target = nullptr;
    uint64_t signature = 0;
    uint32_t serial = 0;
    Kind kind = Kind::Animate;
    Mode mode = Mode::Linear;
    String name, type;                // attributeName (lowercase) and, of a transform, its function
    bool property = false, color = false;
    List<UniquePointer<Condition>> conditions;
    bool ends_given = false, end_waits = false;
    double duration = kNever, repeat_count = -1, repeat_duration = -1, least = 0, most = kNever;
    uint8_t restart = 0;              // 0 always, 1 whenNotActive, 2 never
    bool freeze = false, additive = false, accumulate = false;
    bool by = false, to_only = false;
    List<StringView> texts;           // the values, views of the attributes (they are read again with the document)
    List<double> key_times, key_splines, key_points;
    // motion
    List<CanvasPoint> track;
    List<double> reached;             // how far along the track each of its points is
    List<uint32_t> corners;           // the points where the parts of the path end
    uint8_t turn = 0;                 // rotate: 0 an angle, 1 auto, 2 auto-reverse
    double angle = 0;
    // where it is in time
    List<Instance> begins, ends;
    bool active = false, ran = false, shown = false;
    double begin = 0, end = 0, after = -kNever;
    uint32_t interval = 0, repeats = 0;
  };

  bool read_one(dom::Node* element, dom::Node* svg, Animation* out);
  bool read_conditions(StringView text, bool begins, Animation* out);
  bool read_track(Animation* a);
  static void read_numbers(StringView text, List<double>* out);
  bool call(uint32_t serial, bool begins, double time);
  void restart_all();
  void run_to(double now, bool quiet);
  double next_start(const Animation& a) const;
  double active_duration(const Animation& a) const;
  bool start(uint32_t index, double time, bool quiet);
  void finish(uint32_t index, double time, bool quiet);
  void tell(uint32_t index, When what, double time, uint32_t interval);
  bool progress(const Animation& a, double* fraction, uint32_t* iteration) const;
  void segment(const Animation& a, double fraction, uint32_t count, const List<double>* distances, uint32_t* at, double* part) const;
  void sample_one(const Animation& a, ISvgStyles* styles);
  bool base_value(const Animation& a, ISvgStyles* styles, String* out) const;
  bool motion_value(const Animation& a, double fraction, uint32_t iteration, String* out) const;
  void place_on_track(const Animation& a, double distance, double* x, double* y, double* angle) const;

  allocators::IAllocator& allocator_;
  List<UniquePointer<Animation>> animations_;
  struct Call {
    uint32_t serial = 0;
    bool begins = true;
    double time = 0;
  };
  List<Call> calls_;                  // all from outside, for when the time is gone through again
  List<Result> results_;
  List<News> news_;
  double now_ = 0, ran_to_ = -kNever;
  bool paused_ = false, hears_ = false, failed_ = false;
};

// While it lives the elements are as the animations have them.
class SvgMoment {
 public:
  SvgMoment(allocators::IAllocator& allocator, SvgMotion* motion, ISvgStyles* styles);
  ~SvgMoment();
  SvgMoment(const SvgMoment&) = delete;
  SvgMoment& operator=(const SvgMoment&) = delete;

 private:
  struct Kept {
    explicit Kept(allocators::IAllocator& a) : name(a), value(a) {}
    dom::Node* node = nullptr;
    bool property = false, was_there = false;
    String name, value;
  };
  List<Kept> kept_;
};

}  // namespace browser
