#include "LevelData.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace preview {

namespace {

// ---------------------------------------------------------------- parsing

// std::from_chars for floats is still missing on some platforms, and strtof
// depends on the system locale, so numbers are read by hand.
float toFloat(std::string_view text) {
    size_t i = 0;
    bool negative = false;
    if (i < text.size() && (text[i] == '-' || text[i] == '+')) {
        negative = text[i] == '-';
        i++;
    }

    double value = 0.0;
    for (; i < text.size() && text[i] >= '0' && text[i] <= '9'; i++) {
        value = value * 10.0 + (text[i] - '0');
    }
    if (i < text.size() && text[i] == '.') {
        double place = 0.1;
        for (i++; i < text.size() && text[i] >= '0' && text[i] <= '9'; i++) {
            value += (text[i] - '0') * place;
            place *= 0.1;
        }
    }
    if (i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
        auto exponent = std::clamp(toFloat(text.substr(i + 1)), -30.f, 30.f);
        value *= std::pow(10.0, static_cast<double>(exponent));
    }
    return static_cast<float>(negative ? -value : value);
}

int toInt(std::string_view text) {
    // Going through double keeps absurd values from overflowing the int.
    auto value = static_cast<double>(toFloat(text));
    return static_cast<int>(std::clamp(value, -2.0e9, 2.0e9));
}

bool toBool(std::string_view text) {
    return toInt(text) != 0;
}

uint8_t toByte(std::string_view text) {
    return static_cast<uint8_t>(std::clamp(toInt(text), 0, 255));
}

// Cuts the next piece off the front of `text`.
std::string_view next(std::string_view& text, char separator) {
    auto end = text.find(separator);
    auto piece = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
    return piece;
}

// Calls fn(key, value) for strings shaped like "key,value,key,value".
template <typename Fn>
void forEachPair(std::string_view text, char separator, Fn&& fn) {
    while (!text.empty()) {
        auto key = next(text, separator);
        auto value = next(text, separator);
        fn(key, value);
    }
}

HSV parseHSV(std::string_view text) {
    HSV hsv;
    hsv.hue = toFloat(next(text, 'a'));
    hsv.saturation = toFloat(next(text, 'a'));
    hsv.value = toFloat(next(text, 'a'));
    hsv.addSaturation = toBool(next(text, 'a'));
    hsv.addValue = toBool(next(text, 'a'));
    return hsv;
}

// Text objects store their text as URL-safe base64.
std::string decodeBase64(std::string_view text) {
    std::string out;
    uint32_t buffer = 0;
    int bits = 0;
    for (char c : text) {
        int value;
        if (c >= 'A' && c <= 'Z') value = c - 'A';
        else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
        else if (c >= '0' && c <= '9') value = c - '0' + 52;
        else if (c == '-' || c == '+') value = 62;
        else if (c == '_' || c == '/') value = 63;
        else break;

        buffer = (buffer << 6) | static_cast<uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

// ---------------------------------------------------------------- object groups

// Which color channel a color trigger changes. 0 = not a color trigger.
int channelForTrigger(int id) {
    switch (id) {
        case 29: return channel::Background;
        case 30: return channel::Ground;
        case 104: return channel::Line;
        case 105: return channel::Object;
        case 221: return 1;
        case 717: return 2;
        case 718: return 3;
        case 743: return 4;
        case 744: return channel::Line3D;
        case 899: return 1;  // the generic one, key 23 holds the real channel
        case 900: return channel::Ground2;
        case 915: return channel::Line;
        default: return 0;
    }
}

int channelForLegacyColor(int color) {
    switch (color) {
        case 1: return channel::Player1;
        case 2: return channel::Player2;
        case 3: return 1;
        case 4: return 2;
        case 5: return channel::LightBackground;
        case 6: return 3;
        case 7: return 4;
        case 8: return channel::Line3D;
        default: return 0;
    }
}

bool isFlyingPortal(int id) {
    // ship, ball, ufo, wave, spider, swing
    return id == 13 || id == 47 || id == 111 || id == 660 || id == 1331 || id == 1933;
}

bool isWalkingPortal(int id) {
    // cube, robot
    return id == 12 || id == 745;
}

bool isInteractive(int id) {
    switch (id) {
        // orbs
        case 36: case 84: case 141: case 1022: case 1330: case 1333:
        case 1704: case 1751: case 3004: case 3027:
        // pads
        case 35: case 67: case 140: case 1332: case 3005:
        // gravity, size, mirror, dual and speed portals
        case 10: case 11: case 45: case 46: case 99: case 101: case 286: case 287:
        case 200: case 201: case 202: case 203: case 1334:
        // coins
        case 142: case 1329:
            return true;
        default:
            return isFlyingPortal(id) || isWalkingPortal(id);
    }
}

bool isBasicGameplay(int id) {
    // the classic blocks, slabs and spikes
    return (id >= 1 && id <= 9) || id == 39 || id == 40 || id == 61 || id == 83 || id == 103;
}

// Ship segments are ten blocks tall, ball and spider ones slightly less, and
// the floor snaps to the grid. Close enough for every flying mode.
float lockedCenter(float portalY) {
    constexpr float height = 10.f * GRID;
    auto floor = std::floor((portalY - height / 2.f) / GRID) * GRID;
    return std::max(floor, 0.f) + height / 2.f;
}

// ---------------------------------------------------------------- header

ColorState parseColorChannel(std::string_view text, int& channelID) {
    ColorState state;
    forEachPair(text, '_', [&](std::string_view key, std::string_view value) {
        switch (toInt(key)) {
            case 1: state.color.r = toByte(value); break;
            case 2: state.color.g = toByte(value); break;
            case 3: state.color.b = toByte(value); break;
            case 4: state.playerColor = std::clamp(toInt(value), 0, 2); break;
            case 5: state.blending = toBool(value); break;
            case 6: channelID = toInt(value); break;
            case 7: state.opacity = std::clamp(toFloat(value), 0.f, 1.f); break;
            case 9: state.copyChannel = toInt(value); break;
            case 10: state.copyHSV = parseHSV(value); break;
            default: break;
        }
    });
    return state;
}

struct Header {
    float startSpeed = SpeedMap::speedForIndex(0);
    int startMode = 0;
};

Header parseHeader(std::string_view text, LevelData& level) {
    Header header;

    level.colors.setInitial(channel::Background, {.color = {40, 125, 255}});
    level.colors.setInitial(channel::Ground, {.color = {0, 102, 255}});
    level.colors.setInitial(channel::Ground2, {.color = {0, 102, 255}});
    level.colors.setInitial(channel::Black, {.color = {0, 0, 0}});

    // 1.x levels wrote the background and ground as separate numbers.
    Color oldBackground{40, 125, 255};
    Color oldGround{0, 102, 255};
    bool hasOldColors = false;
    bool hasNewColors = false;

    auto setChannel = [&](int fallbackID, std::string_view value) {
        int id = fallbackID;
        auto state = parseColorChannel(value, id);
        if (id > 0) level.colors.setInitial(id, state);
        hasNewColors = true;
    };

    forEachPair(text, ',', [&](std::string_view key, std::string_view value) {
        if (key == "kS38") {
            while (!value.empty()) {
                auto entry = next(value, '|');
                if (!entry.empty()) setChannel(0, entry);
            }
        }
        // 1.9 to 2.0 format, one key per channel
        else if (key == "kS29") setChannel(channel::Background, value);
        else if (key == "kS30") setChannel(channel::Ground, value);
        else if (key == "kS31") setChannel(channel::Line, value);
        else if (key == "kS32") setChannel(channel::Object, value);
        else if (key == "kS33") setChannel(1, value);
        else if (key == "kS34") setChannel(2, value);
        else if (key == "kS35") setChannel(3, value);
        else if (key == "kS36") setChannel(4, value);
        else if (key == "kS37") setChannel(channel::Line3D, value);
        // 1.x format
        else if (key == "kS1") { oldBackground.r = toByte(value); hasOldColors = true; }
        else if (key == "kS2") { oldBackground.g = toByte(value); hasOldColors = true; }
        else if (key == "kS3") { oldBackground.b = toByte(value); hasOldColors = true; }
        else if (key == "kS4") { oldGround.r = toByte(value); hasOldColors = true; }
        else if (key == "kS5") { oldGround.g = toByte(value); hasOldColors = true; }
        else if (key == "kS6") { oldGround.b = toByte(value); hasOldColors = true; }

        else if (key == "kA2") header.startMode = toInt(value);
        else if (key == "kA4") header.startSpeed = SpeedMap::speedForIndex(toInt(value));
        else if (key == "kA6") level.background = std::max(toInt(value), 1);
        else if (key == "kA7") level.ground = std::max(toInt(value), 1);
        else if (key == "kA18") level.font = std::max(toInt(value), 0);
        else if (key == "kA22") level.platformer = toBool(value);
    });

    if (hasOldColors && !hasNewColors) {
        level.colors.setInitial(channel::Background, {.color = oldBackground});
        level.colors.setInitial(channel::Ground, {.color = oldGround});
    }
    return header;
}

// ---------------------------------------------------------------- objects

// The parts of an object that only matter while loading.
struct ObjectExtras {
    ColorState color;
    float duration = 0.f;
    int targetChannel = 0;
    bool tintGround = false;
    bool spawnTriggered = false;
    bool touchTriggered = false;
    bool disabled = false;
    bool freeMode = false;
};

bool parseObject(std::string_view text, LevelData& level, ObjectData& object, ObjectExtras& extras) {
    float scale = 1.f;
    bool hasScaleX = false;
    bool hasScaleY = false;
    bool useMainHSV = false;
    bool useDetailHSV = false;
    HSV mainHSV;
    HSV detailHSV;

    forEachPair(text, ',', [&](std::string_view key, std::string_view value) {
        switch (toInt(key)) {
            case 1: object.id = toInt(value); break;
            case 2: object.x = toFloat(value); break;
            case 3: object.y = toFloat(value); break;
            case 4: object.flipX = toBool(value); break;
            case 5: object.flipY = toBool(value); break;
            case 6: object.rotationX = object.rotationY = toFloat(value); break;
            case 7: extras.color.color.r = toByte(value); break;
            case 8: extras.color.color.g = toByte(value); break;
            case 9: extras.color.color.b = toByte(value); break;
            case 10: extras.duration = std::max(toFloat(value), 0.f); break;
            case 11: extras.touchTriggered = toBool(value); break;
            case 13: extras.disabled = !toBool(value); break;
            case 14: extras.tintGround = toBool(value); break;
            case 15: if (toBool(value)) extras.color.playerColor = 1; break;
            case 16: if (toBool(value)) extras.color.playerColor = 2; break;
            case 17: extras.color.blending = toBool(value); break;
            case 19: object.legacyColor = channelForLegacyColor(toInt(value)); break;
            case 21: object.mainColor = toInt(value); break;
            case 22: object.detailColor = toInt(value); break;
            case 23: extras.targetChannel = toInt(value); break;
            case 24: object.zLayer = toInt(value); break;
            case 25: object.zOrder = toInt(value); break;
            case 31:
                object.text = static_cast<int>(level.texts.size());
                level.texts.push_back(decodeBase64(value));
                break;
            case 32: scale = toFloat(value); break;
            case 35: extras.color.opacity = std::clamp(toFloat(value), 0.f, 1.f); break;
            case 41: useMainHSV = toBool(value); break;
            case 42: useDetailHSV = toBool(value); break;
            case 43: mainHSV = parseHSV(value); break;
            case 44: detailHSV = parseHSV(value); break;
            case 49: extras.color.copyHSV = parseHSV(value); break;
            case 50: extras.color.copyChannel = toInt(value); break;
            case 62: extras.spawnTriggered = toBool(value); break;
            case 111: extras.freeMode = toBool(value); break;
            case 128: object.scaleX = toFloat(value); hasScaleX = true; break;
            case 129: object.scaleY = toFloat(value); hasScaleY = true; break;
            case 131: object.rotationX = toFloat(value); break;
            case 132: object.rotationY = toFloat(value); break;
            case 135: object.hidden = toBool(value); break;
            default: break;
        }
    });

    if (object.id <= 0) return false;
    if (!hasScaleX) object.scaleX = scale;
    if (!hasScaleY) object.scaleY = scale;

    if (useMainHSV) {
        object.mainHSV = static_cast<int>(level.hsvs.size());
        level.hsvs.push_back(mainHSV);
    }
    if (useDetailHSV) {
        object.detailHSV = static_cast<int>(level.hsvs.size());
        level.hsvs.push_back(detailHSV);
    }
    return true;
}

}

// ---------------------------------------------------------------- colors

Color applyHSV(Color color, HSV const& hsv) {
    float r = color.r / 255.f;
    float g = color.g / 255.f;
    float b = color.b / 255.f;

    float high = std::max({r, g, b});
    float low = std::min({r, g, b});
    float range = high - low;

    float hue = 0.f;
    if (range > 0.f) {
        if (high == r) hue = 60.f * std::fmod((g - b) / range, 6.f);
        else if (high == g) hue = 60.f * ((b - r) / range + 2.f);
        else hue = 60.f * ((r - g) / range + 4.f);
    }
    float saturation = high > 0.f ? range / high : 0.f;
    float value = high;

    hue = std::fmod(hue + hsv.hue, 360.f);
    if (hue < 0.f) hue += 360.f;
    saturation = hsv.addSaturation ? saturation + hsv.saturation : saturation * hsv.saturation;
    value = hsv.addValue ? value + hsv.value : value * hsv.value;
    saturation = std::clamp(saturation, 0.f, 1.f);
    value = std::clamp(value, 0.f, 1.f);

    float chroma = value * saturation;
    float second = chroma * (1.f - std::abs(std::fmod(hue / 60.f, 2.f) - 1.f));
    float base = value - chroma;

    std::array<float, 3> rgb{};
    switch (static_cast<int>(hue / 60.f)) {
        case 0: rgb = {chroma, second, 0.f}; break;
        case 1: rgb = {second, chroma, 0.f}; break;
        case 2: rgb = {0.f, chroma, second}; break;
        case 3: rgb = {0.f, second, chroma}; break;
        case 4: rgb = {second, 0.f, chroma}; break;
        default: rgb = {chroma, 0.f, second}; break;
    }

    auto toChannel = [base](float v) {
        return static_cast<uint8_t>(std::lround(std::clamp(v + base, 0.f, 1.f) * 255.f));
    };
    return {toChannel(rgb[0]), toChannel(rgb[1]), toChannel(rgb[2])};
}

Color mix(Color from, Color to, float amount) {
    amount = std::clamp(amount, 0.f, 1.f);
    auto blend = [amount](uint8_t a, uint8_t b) {
        return static_cast<uint8_t>(std::lround(a + (static_cast<float>(b) - a) * amount));
    };
    return {blend(from.r, to.r), blend(from.g, to.g), blend(from.b, to.b)};
}

void ColorTimeline::setInitial(int channel, ColorState state) {
    m_initial[channel] = state;
}

void ColorTimeline::addTrigger(ColorTrigger trigger) {
    m_pending.push_back(trigger);
}

void ColorTimeline::setPlayerColors(Color player1, Color player2) {
    m_player1 = player1;
    m_player2 = player2;
}

void ColorTimeline::build(SpeedMap const& speed) {
    std::stable_sort(m_pending.begin(), m_pending.end(), [](auto const& a, auto const& b) {
        return a.x < b.x;
    });
    for (auto const& trigger : m_pending) {
        auto time = speed.timeAt(trigger.x);
        // A trigger can interrupt an older fade, so start from whatever the
        // channel looks like right now instead of from the older target.
        auto from = this->evaluate(trigger.channel, time);
        m_keys[trigger.channel].push_back({time, trigger.duration, from, trigger.target});
    }
    m_pending.clear();
}

ColorState ColorTimeline::evaluate(int channel, double time) const {
    return this->evaluate(channel, time, 0);
}

ColorState ColorTimeline::resolve(ColorState state, double time, int depth) const {
    if (state.copyChannel > 0) {
        auto source = this->evaluate(state.copyChannel, time, depth + 1);
        state.color = applyHSV(source.color, state.copyHSV);
        state.copyChannel = 0;
    }
    else if (state.playerColor == 1) state.color = m_player1;
    else if (state.playerColor == 2) state.color = m_player2;
    state.playerColor = 0;
    return state;
}

ColorState ColorTimeline::evaluate(int channel, double time, int depth) const {
    // Channels can copy each other in a loop.
    if (depth > 8) return {};

    switch (channel) {
        case channel::Player1: return {.color = m_player1};
        case channel::Player2: return {.color = m_player2};
        case channel::Black: return {.color = {0, 0, 0}};
        case channel::White: return {};
        case channel::LightBackground: {
            // The background with less saturation, leaning towards the player's
            // color the darker it gets. Always additive in the game.
            auto background = this->evaluate(channel::Background, time, depth + 1).color;
            auto light = applyHSV(background, {0.f, -0.2f, 0.f, true, true});
            float brightness = std::max({light.r, light.g, light.b}) / 255.f;
            return {.color = mix(m_player1, light, brightness), .blending = true};
        }
        default: break;
    }

    if (auto found = m_keys.find(channel); found != m_keys.end()) {
        auto const& keys = found->second;
        auto after = std::upper_bound(keys.begin(), keys.end(), time, [](double t, Key const& key) {
            return t < key.time;
        });
        if (after != keys.begin()) {
            auto const& key = *std::prev(after);
            auto to = this->resolve(key.to, time, depth);
            auto elapsed = static_cast<float>(time - key.time);
            if (elapsed >= key.duration) return to;

            float progress = elapsed / key.duration;
            to.color = mix(key.from.color, to.color, progress);
            to.opacity = key.from.opacity + (to.opacity - key.from.opacity) * progress;
            return to;
        }
    }

    if (auto found = m_initial.find(channel); found != m_initial.end()) {
        return this->resolve(found->second, time, depth);
    }
    return {};
}

// ---------------------------------------------------------------- speed

float SpeedMap::speedForIndex(int index) {
    switch (index) {
        case 1: return 251.16f;  // 0.5x
        case 2: return 387.42f;  // 2x
        case 3: return 468.f;    // 3x
        case 4: return 576.f;    // 4x
        default: return 311.58f; // 1x
    }
}

float SpeedMap::speedForObject(int id) {
    switch (id) {
        case 200: return speedForIndex(1);
        case 201: return speedForIndex(0);
        case 202: return speedForIndex(2);
        case 203: return speedForIndex(3);
        case 1334: return speedForIndex(4);
        default: return 0.f;
    }
}

void SpeedMap::build(float startSpeed, std::vector<Portal> portals) {
    std::stable_sort(portals.begin(), portals.end(), [](auto const& a, auto const& b) {
        return a.x < b.x;
    });
    m_segments.assign(1, {0.f, 0.0, startSpeed});
    for (auto const& portal : portals) {
        auto const& last = m_segments.back();
        if (portal.speed <= 0.f || portal.speed == last.speed) continue;
        if (portal.x <= last.x) {
            m_segments.back().speed = portal.speed;
            continue;
        }
        auto time = last.time + (portal.x - last.x) / last.speed;
        m_segments.push_back({portal.x, time, portal.speed});
    }
}

double SpeedMap::timeAt(float x) const {
    auto after = std::upper_bound(m_segments.begin(), m_segments.end(), x, [](float value, Segment const& s) {
        return value < s.x;
    });
    auto const& segment = after == m_segments.begin() ? *after : *std::prev(after);
    return segment.time + (x - segment.x) / segment.speed;
}

float SpeedMap::xAt(double time) const {
    auto after = std::upper_bound(m_segments.begin(), m_segments.end(), time, [](double value, Segment const& s) {
        return value < s.time;
    });
    auto const& segment = after == m_segments.begin() ? *after : *std::prev(after);
    return segment.x + static_cast<float>(time - segment.time) * segment.speed;
}

// ---------------------------------------------------------------- camera

void CameraPath::build(float length, std::vector<Point> points, std::vector<ModeChange> modes) {
    auto byX = [](auto const& a, auto const& b) { return a.x < b.x; };
    std::stable_sort(points.begin(), points.end(), byX);
    std::stable_sort(modes.begin(), modes.end(), byX);

    auto count = static_cast<size_t>(std::max(length, 0.f) / STEP) + 2;
    std::vector<float> targets(count);

    // The view around a sample covers a bit behind the player and more ahead.
    constexpr float behind = 2.f * GRID;
    constexpr float ahead = 10.f * GRID;

    size_t first = 0;
    size_t last = 0;
    size_t mode = 0;
    bool locked = false;
    float current = 5.f * GRID;
    std::vector<float> heights;

    for (size_t i = 0; i < count; i++) {
        float x = static_cast<float>(i) * STEP;

        while (mode < modes.size() && modes[mode].x <= x) {
            locked = modes[mode].locked;
            if (locked) current = modes[mode].centerY;
            mode++;
        }
        while (first < points.size() && points[first].x < x - behind) first++;
        last = std::max(last, first);
        while (last < points.size() && points[last].x <= x + ahead) last++;

        if (!locked) {
            heights.clear();
            for (size_t p = first; p < last; p++) {
                if (points[p].interactive) heights.push_back(points[p].y);
            }
            if (heights.size() < 2) {
                heights.clear();
                for (size_t p = first; p < last; p++) heights.push_back(points[p].y);
            }
            if (!heights.empty()) {
                auto middle = heights.begin() + static_cast<std::ptrdiff_t>(heights.size() / 2);
                std::nth_element(heights.begin(), middle, heights.end());
                current = *middle;
            }
        }
        targets[i] = current;
    }

    // Average neighbouring samples so the camera glides instead of jumping.
    constexpr size_t radius = 6;
    m_samples.resize(count);
    for (size_t i = 0; i < count; i++) {
        size_t from = i >= radius ? i - radius : 0;
        size_t to = std::min(i + radius, count - 1);
        float sum = 0.f;
        for (size_t n = from; n <= to; n++) sum += targets[n];
        m_samples[i] = sum / static_cast<float>(to - from + 1);
    }
}

float CameraPath::centerAt(float x) const {
    if (m_samples.empty()) return 5.f * GRID;
    float position = std::clamp(x / STEP, 0.f, static_cast<float>(m_samples.size() - 1));
    auto index = static_cast<size_t>(position);
    if (index + 1 >= m_samples.size()) return m_samples.back();
    float fraction = position - static_cast<float>(index);
    return m_samples[index] + (m_samples[index + 1] - m_samples[index]) * fraction;
}

// ---------------------------------------------------------------- level

std::shared_ptr<LevelData> parseLevel(std::string_view raw) {
    auto level = std::make_shared<LevelData>();
    auto header = parseHeader(next(raw, ';'), *level);

    std::vector<SpeedMap::Portal> portals;
    std::vector<CameraPath::Point> points;
    std::vector<CameraPath::ModeChange> modes;

    // 0 is the cube and 5 is the robot, everything else flies.
    if (header.startMode != 0 && header.startMode != 5) {
        modes.push_back({0.f, true, lockedCenter(0.f)});
    }

    level->objects.reserve(static_cast<size_t>(std::count(raw.begin(), raw.end(), ';')));
    while (!raw.empty()) {
        auto text = next(raw, ';');
        if (text.empty()) continue;

        ObjectData object;
        ObjectExtras extras;
        if (!parseObject(text, *level, object, extras)) continue;

        level->length = std::max(level->length, object.x);

        if (auto target = channelForTrigger(object.id)) {
            // Triggers that wait for the player or for another trigger can't
            // be placed on a timeline.
            if (!extras.spawnTriggered && !extras.touchTriggered) {
                if (object.id == 899 && extras.targetChannel > 0) target = extras.targetChannel;
                level->colors.addTrigger({object.x, target, extras.duration, extras.color});
                if (object.id == 29 && extras.tintGround) {
                    level->colors.addTrigger({object.x, channel::Ground, extras.duration, extras.color});
                }
            }
            continue;
        }

        if (auto speed = SpeedMap::speedForObject(object.id); speed > 0.f && !extras.disabled) {
            portals.push_back({object.x, speed});
        }
        if (isFlyingPortal(object.id)) {
            modes.push_back({object.x, !extras.freeMode, lockedCenter(object.y)});
        }
        else if (isWalkingPortal(object.id)) {
            modes.push_back({object.x, false, 0.f});
        }
        if (isInteractive(object.id)) points.push_back({object.x, object.y, true});
        else if (isBasicGameplay(object.id)) points.push_back({object.x, object.y, false});

        level->objects.push_back(object);
    }

    if (level->objects.empty()) return nullptr;

    // The level keeps going for a moment after its last object.
    level->length += 340.f;

    std::stable_sort(level->objects.begin(), level->objects.end(), [](auto const& a, auto const& b) {
        return a.x < b.x;
    });
    // Speed portals don't move a platformer along, so it scrolls at one pace.
    if (level->platformer) portals.clear();
    level->speed.build(header.startSpeed, std::move(portals));
    level->colors.build(level->speed);
    level->camera.build(level->length, std::move(points), std::move(modes));
    return level;
}

// ---------------------------------------------------------------- placement

Placement place(ObjectData const& object, Placement const& part) {
    constexpr float toRadians = 3.14159265f / 180.f;

    float scaleX = object.flipX ? -object.scaleX : object.scaleX;
    float scaleY = object.flipY ? -object.scaleY : object.scaleY;

    // Same math as cocos2d: rotations are clockwise, and rotationX/rotationY
    // turn the two axes separately.
    float x = part.x * scaleX;
    float y = part.y * scaleY;
    float cosX = std::cos(-object.rotationX * toRadians);
    float sinX = std::sin(-object.rotationX * toRadians);
    float cosY = std::cos(-object.rotationY * toRadians);
    float sinY = std::sin(-object.rotationY * toRadians);

    // Mirroring one axis reverses the direction the part itself is turned.
    float direction = (scaleX < 0.f) != (scaleY < 0.f) ? -1.f : 1.f;

    return {
        .x = object.x + cosY * x - sinX * y,
        .y = object.y + sinY * x + cosX * y,
        .rotationX = object.rotationX + part.rotationX * direction,
        .rotationY = object.rotationY + part.rotationY * direction,
        .scaleX = scaleX * part.scaleX,
        .scaleY = scaleY * part.scaleY,
    };
}

}
