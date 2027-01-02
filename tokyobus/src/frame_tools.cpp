// The run's scripting switches (frame_tools.hpp).
#include "frame_tools.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

namespace tokyobus::frame_tools {
namespace {

std::string_view split(std::string_view& text, char separator) {
    const size_t at = text.find(separator);
    const auto value = text.substr(0, at);
    text = at == text.npos ? std::string_view{} : text.substr(at + 1);
    return value;
}

bool range(std::string_view text, uint64_t& first, uint64_t& last) {
    if (text.find('-') == text.npos) return false;
    const auto begin = split(text, '-');
    return number(begin, first) && number(text, last) && first <= last;
}

struct ButtonName {
    std::string_view name;
    uint16_t bit;
    int pressure;  // Ps2Pressure, or -1
};
constexpr ButtonName kButtons[] = {
    {"cross", kPs2Cross, kPressCross},       {"circle", kPs2Circle, kPressCircle}, {"square", kPs2Square, kPressSquare},
    {"triangle", kPs2Triangle, kPressTriangle}, {"l1", kPs2L1, kPressL1},       {"r1", kPs2R1, kPressR1},
    {"l2", kPs2L2, kPressL2},                {"r2", kPs2R2, kPressR2},             {"l3", kPs2L3, -1},
    {"r3", kPs2R3, -1},                      {"start", kPs2Start, -1},             {"select", kPs2Select, -1},
    {"up", kPs2Up, kPressUp},                {"down", kPs2Down, kPressDown},       {"left", kPs2Left, kPressLeft},
    {"right", kPs2Right, kPressRight},
};
const ButtonName* button_named(std::string_view name) {
    const auto* it = std::find_if(std::begin(kButtons), std::end(kButtons), [name](const ButtonName& b) { return b.name == name; });
    return it == std::end(kButtons) ? nullptr : it;
}

}  // namespace

namespace {
template<class Integer>
bool whole_number(std::string_view text, Integer& value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    Integer parsed{};
    const auto result = std::from_chars(text.data(), end, parsed);
    if (result.ec != std::errc{} || result.ptr != end) return false;
    value = parsed;
    return true;
}
}  // namespace

bool number(std::string_view text, uint64_t& value) { return whole_number(text, value); }
bool signed_number(std::string_view text, int64_t& value) { return whole_number(text, value); }

bool seconds(std::string_view text, double& value) {
    // (Checked by hand first: strtod also takes white space, signs, exponents, hexadecimal, "inf" and "nan".)
    bool digit = false, point = false;
    for (const char c : text) {
        if (c >= '0' && c <= '9') digit = true;
        else if (c == '.' && !point) point = true;
        else return false;
    }
    if (!digit || text.size() > 32) return false;
    const std::string copy(text);
    const double parsed = std::strtod(copy.c_str(), nullptr);
    if (!std::isfinite(parsed)) return false;
    value = parsed;
    return true;
}

uint64_t picture_ticks(uint64_t flips, double idle_seconds) {
    if (!(idle_seconds > 0)) return flips;
    const double idle_ticks = idle_seconds * 60.0;
    if (idle_ticks >= static_cast<double>(UINT64_MAX)) return UINT64_MAX;
    const auto extra = static_cast<uint64_t>(idle_ticks);
    return flips + std::min(extra, UINT64_MAX - flips);
}

std::string InputScript::load(std::string_view text) {
    std::vector<Press> parsed;
    bool wheel = false;
    while (!text.empty()) {
        const bool more = text.find(',') != text.npos;
        auto item = split(text, ',');
        const auto invalid = [item] { return "TOKYOBUS_PRESS: invalid input event \"" + std::string(item) + "\""; };
        auto name = split(item, '@');
        const bool has_value = name.find('=') != name.npos;
        const auto control = split(name, '=');
        int64_t value = 0;
        if (has_value && !signed_number(name, value)) return invalid();
        Press press;
        const auto in = [&](int64_t low, int64_t high) { return value >= low && value <= high; };
        if (const ButtonName* b = button_named(control)) {
            press.target = Target::button, press.bits = b->bit, press.pressure = b->pressure;
            if (has_value && (b->pressure < 0 || !in(0, 255))) return invalid();
            press.value = has_value ? static_cast<int32_t>(value) : 255;
        } else if (control == "lx" || control == "ly" || control == "rx" || control == "ry") {
            if (!has_value || !in(0, 255)) return invalid();
            press.target = control == "lx" ? Target::left_x : control == "ly" ? Target::left_y : control == "rx" ? Target::right_x : Target::right_y;
            press.value = static_cast<int32_t>(value);
        } else if (control == "steer") {
            if (!has_value || !in(-100, 100)) return invalid();
            press.target = Target::steer, press.value = static_cast<int32_t>(value);
        } else if (control == "accel" || control == "brake") {
            if (has_value && !in(0, 100)) return invalid();
            press.target = control == "accel" ? Target::accel : Target::brake;
            press.value = has_value ? static_cast<int32_t>(value) : 100;
        } else if (control == "wheel-extra1" || control == "wheel-extra2") {
            if (has_value) return invalid();
            press.target = Target::wheel_extra, press.bits = control == "wheel-extra1" ? 1 : 2;
        } else if (control.starts_with("wheel-") && button_named(control.substr(6))) {
            if (has_value) return invalid();
            press.target = Target::wheel_button, press.bits = button_named(control.substr(6))->bit;
        } else {
            return invalid();
        }
        wheel = wheel || press.target == Target::steer || press.target == Target::accel || press.target == Target::brake ||
                press.target == Target::wheel_button || press.target == Target::wheel_extra;

        if (item.find('/') != item.npos) {
            const auto limits = split(item, '/');
            const bool held = item.find('+') != item.npos;
            const auto every = split(item, '+');
            if (!range(limits, press.first, press.last) || !number(every, press.interval) || press.interval < 20 ||
                (held && (!number(item, press.length) || press.length == 0)))
                return invalid();
        } else if (item.find('+') != item.npos) {
            const auto start = split(item, '+');
            if (!number(start, press.first) || !number(item, press.length) || press.length == 0) return invalid();
            press.last = press.first;
        } else {
            if (!number(item, press.first)) return invalid();
            press.last = press.first;
        }
        parsed.push_back(press);
        if (!more) break;
        if (text.empty()) return "TOKYOBUS_PRESS: an empty event after the last ','";
    }
    presses_ = std::move(parsed);
    wheel_ = wheel;
    return {};
}

bool InputScript::active(const Press& p, uint64_t picture) const {
    if (picture < p.first) return false;
    const uint64_t elapsed = picture - p.first;
    const uint64_t start = p.interval ? std::min(elapsed / p.interval, (p.last - p.first) / p.interval) * p.interval : 0;
    return elapsed - start < p.length;
}

void InputScript::apply(uint64_t picture, PadState& pad) const {
    uint16_t pressed = 0;
    for (const Press& p : presses_) {
        if (!active(p, picture)) continue;
        const auto byte = static_cast<uint8_t>(p.value);
        switch (p.target) {
        case Target::button:
            if (byte) pressed |= p.bits;
            else pressed &= static_cast<uint16_t>(~p.bits);
            if (p.pressure >= 0) pad.pressure[static_cast<size_t>(p.pressure)] = byte;
            break;
        case Target::left_x: pad.left_x = byte; break;
        case Target::left_y: pad.left_y = byte; break;
        case Target::right_x: pad.right_x = byte; break;
        case Target::right_y: pad.right_y = byte; break;
        default: break;
        }
    }
    pad.buttons |= pressed;
}

void InputScript::apply(uint64_t picture, WheelState& wheel) const {
    if (!wheel_) return;
    wheel.connected = true;
    for (const Press& p : presses_) {
        if (!active(p, picture)) continue;
        switch (p.target) {
        case Target::steer: wheel.steering = static_cast<float>(p.value) / 100.0f; break;
        case Target::accel: wheel.accelerator = static_cast<float>(p.value) / 100.0f; break;
        case Target::brake: wheel.brake = static_cast<float>(p.value) / 100.0f; break;
        case Target::wheel_button: wheel.buttons |= p.bits; break;
        case Target::wheel_extra: wheel.extra = static_cast<uint8_t>(wheel.extra | p.bits); break;
        default: break;
        }
    }
}

std::string parse_timed_presses(std::string_view text, std::vector<TimedPress>& out) {
    if (text.find('\0') != std::string_view::npos) return "TOKYOBUS_PRESS: unexpected null byte";
    std::vector<TimedPress> parsed;
    const std::string all(text);
    const char* list = all.c_str();
    while (*list) {
        TimedPress pr;
        int used = 0;
        if (std::sscanf(list, "%lf-%lf:%n", &pr.from, &pr.to, &used) != 2 || !used ||
            !std::isfinite(pr.from) || !std::isfinite(pr.to) || pr.from > pr.to)
            return "TOKYOBUS_PRESS: expected finite, ordered times in <from>-<to>:<buttons hex>";
        list += used;
        while (std::isspace(static_cast<unsigned char>(*list))) ++list;
        if (*list == '-') return "TOKYOBUS_PRESS: expected a 16-bit hexadecimal button mask";
        char* end = nullptr;
        const unsigned long buttons = std::strtoul(list, &end, 16);
        if (end == list || buttons > 0xFFFFu) return "TOKYOBUS_PRESS: expected a 16-bit hexadecimal button mask";
        pr.buttons = static_cast<uint16_t>(buttons);
        list = end;
        if (*list == '/') {
            pr.period = std::strtod(list + 1, &end);
            if (end == list + 1 || !std::isfinite(pr.period) || pr.period < 0.5)
                return "TOKYOBUS_PRESS: expected a finite period of at least 0.5 s after '/'";
            list = end;
        }
        if (*list && *list != ',') return "TOKYOBUS_PRESS: can't read \"" + std::string(list) + "\"";
        parsed.push_back(pr);
        if (*list == ',') {
            ++list;
            if (!*list) return "TOKYOBUS_PRESS: expected a timed press after ','";
        }
    }
    out = std::move(parsed);
    return {};
}

void apply_timed_presses(const std::vector<TimedPress>& presses, double seconds, PadState& pad) {
    uint16_t held = 0;
    for (const TimedPress& pr : presses) {
        if (!(seconds >= pr.from && seconds < pr.to)) continue;
        if (pr.period > 0 && std::fmod(seconds - pr.from, pr.period) >= 0.25) continue;
        held |= pr.buttons;
    }
    pad.buttons |= held;
    for (const ButtonName& b : kButtons)  // pressure-sensitive ones pressed all the way
        if ((held & b.bit) && b.pressure >= 0) pad.pressure[static_cast<size_t>(b.pressure)] = 255;
}

bool parse_pictures(std::string_view text, std::vector<uint64_t>& out) {
    std::vector<uint64_t> parsed;
    for (;;) {
        const bool more = text.find(',') != text.npos;
        uint64_t picture = 0;
        if (!number(split(text, ','), picture)) return false;
        parsed.push_back(picture);
        if (!more) break;
    }
    std::sort(parsed.begin(), parsed.end());
    parsed.erase(std::unique(parsed.begin(), parsed.end()), parsed.end());
    out = std::move(parsed);
    return true;
}

bool ShotSchedule::set_exact(std::string_view text) {
    if (!parse_pictures(text, exact_)) return false;
    next_.store(0, std::memory_order_relaxed);
    return true;
}

std::optional<uint64_t> ShotSchedule::due(uint64_t picture_clock, uint64_t periodic_picture, uint64_t every) const {
    if (!exact_.empty()) {
        const size_t next = next_.load(std::memory_order_relaxed);
        if (next < exact_.size() && picture_clock >= exact_[next]) return exact_[next];
        return std::nullopt;
    }
    if (!every) return std::nullopt;
    const uint64_t key = periodic_picture - periodic_picture % every;
    return key > last_periodic_ ? std::optional(key) : std::nullopt;
}

void ShotSchedule::saved(uint64_t key) {
    if (exact_.empty()) {
        last_periodic_ = std::max(last_periodic_, key);
        return;
    }
    const size_t next = next_.load(std::memory_order_relaxed);
    if (next < exact_.size() && key == exact_[next]) next_.store(next + 1, std::memory_order_release);
}

bool ShotSchedule::pending() const { return next_.load(std::memory_order_acquire) < exact_.size(); }

std::string encode_bmp(std::span<const uint8_t> rgba, uint32_t width, uint32_t height) {
    constexpr uint32_t header_size = 54;
    const uint64_t pixels = uint64_t(width) * height;
    if (!pixels || rgba.size() % 4 != 0 || rgba.size() / 4 != pixels) return {};
    const uint64_t stride = (uint64_t{width} * 3 + 3) & ~uint64_t{3};
    if (height > (std::numeric_limits<uint32_t>::max() - header_size) / stride) return {};
    const size_t file_size = static_cast<size_t>(header_size + stride * height);
    std::string bmp(file_size, '\0');
    auto* encoded = reinterpret_cast<uint8_t*>(bmp.data());
    const auto put32 = [encoded](size_t at, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) encoded[at + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    encoded[0] = 'B';
    encoded[1] = 'M';
    put32(2, static_cast<uint32_t>(file_size));
    put32(10, header_size);
    put32(14, 40);
    put32(18, width);
    put32(22, height);
    encoded[26] = 1;
    encoded[28] = 24;

    uint8_t* row = encoded + header_size;
    for (uint32_t y = height; y-- > 0;) {
        const uint8_t* source = rgba.data() + size_t{y} * width * 4;
        for (uint32_t x = 0; x < width; ++x) {
            row[size_t{x} * 3] = source[size_t{x} * 4 + 2];
            row[size_t{x} * 3 + 1] = source[size_t{x} * 4 + 1];
            row[size_t{x} * 3 + 2] = source[size_t{x} * 4];
        }
        row += stride;
    }
    return bmp;
}

std::optional<std::array<uint8_t, 44>> wav_header(uint64_t frames) {
    if (frames > kMaxWavFrames) return std::nullopt;
    std::array<uint8_t, 44> header = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ',
                                      16, 0, 0, 0, 1, 0, 2, 0, 0x80, 0xBB, 0, 0, 0x00, 0xEE, 0x02, 0, 4, 0, 16, 0,
                                      'd', 'a', 't', 'a', 0, 0, 0, 0};
    const auto put32 = [&header](size_t at, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i) header[at + i] = static_cast<uint8_t>(value >> (8 * i));
    };
    const uint32_t data_bytes = static_cast<uint32_t>(frames * 4);
    put32(4, data_bytes + 36);
    put32(40, data_bytes);
    return header;
}

std::string Hitches::look(double now, uint64_t drawn, bool paused, const Spent& spent) {
    // (Paused, or this loop itself was away for long, the window dragged: begun again.)
    if (paused || now - last_ > 0.5) steady_from_ = since_ = now, drawn_ = drawn, then_ = spent;
    last_ = now;
    if (drawn == drawn_) return {};
    const double stood = now - since_, steady = since_ - steady_from_;
    const Spent before = then_;
    drawn_ = drawn, since_ = now, then_ = spent;
    if (stood < kLeast) return {};
    steady_from_ = now;
    // Only after a second without one: a film's or a menu's few pictures a second aren't stops.
    if (stood > kMost || steady < 1.0) return {};
    ++count_, longest_ = std::max(longest_, stood);
    const double ms = stood * 1000.0, shaders = spent.shaders_ms - before.shaders_ms, disc = spent.disc_ms - before.disc_ms, card = spent.card_ms - before.card_ms;
    const char* why = "nothing of the program's own explains it: the game itself, or the system was busy";
    if (shaders >= ms / 3) why = "shaders being made", ++shaders_;
    else if (disc >= ms / 3) why = "the disc image", ++disc_;
    else if (card >= ms / 3) why = "the graphics card", ++card_;
    if (count_ > kTold) return {};
    char text[240];
    std::snprintf(text, sizeof text, "the picture stood still for %.0f ms in play (shaders %.0f ms, disc image %.0f ms, graphics card %.0f ms): %s", ms, shaders, disc, card, why);
    return text;
}

std::string Hitches::summary() const {
    if (count_ == 0) return {};
    char text[240];
    std::snprintf(text, sizeof text, "the picture stood still for 0.1 to 2 seconds in play %u times, %.0f ms at most: %u by shaders, %u by the disc image, %u by the graphics card",
                  count_, longest_ * 1000.0, shaders_, disc_, card_);
    return text;
}

}  // namespace tokyobus::frame_tools
