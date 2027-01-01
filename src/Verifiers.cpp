#include "Verifiers.hpp"

#include <Geode/Geode.hpp>
#include <algorithm>
#include <array>
#include <cctype>
#include <map>
#include <string_view>
#include <vector>

using namespace geode::prelude;
using verifiers::Query;
using verifiers::Verifier;

namespace {

constexpr int ROBTOP_ACCOUNT = 71;
constexpr int EXTREME_DEMON = 6;
// Anyone can take a famous name that's still free. Whoever verified an extreme
// demon has beaten more than a few demons, though.
constexpr int MIN_DEMONS = 10;

constexpr auto TIMEOUT_SECONDS = 10;
constexpr char const* LIST_URL = "https://api.aredl.net/v2/api/aredl/levels/";
constexpr char const* GAME_URL = "https://www.boomlings.com/database/";
// The same for everyone, the game sends it along with everything.
constexpr char const* GAME_SECRET = "Wmfd2893gb7";

// Levels that aren't verified yet, by who's closest.
struct Upcoming {
    std::string_view level;
    char const* verifier;
};
constexpr std::array UPCOMING{
    Upcoming{"heliopolis", "Zoink"},
};

// Some people go by another name in the game.
struct Alias {
    std::string_view name;
    char const* account;
};
constexpr std::array ALIASES{
    Alias{"zoink", "zZoink"},
    Alias{"doggie", "DoggieDasher"},
    Alias{"smokes", "xSmokes"},
    Alias{"wooshi", "rWooshi"},
    Alias{"meatiusgaming", "Meatius"},
    Alias{"butterfish", "ButterFish1413"},
    Alias{"zest", "llZestll"},
    Alias{"rin", "zymurin"},
    Alias{"ice rod", "IceRodGD"},
    Alias{"eastshark", "EastShark1"},
    Alias{"prototype", "iIPrototypeIi"},
    Alias{"cuatrocientosyt", "Cuatrocientos"},
};

std::string lowercase(std::string_view text) {
    std::string result(text);
    for (auto& c : result) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return result;
}

// People on the lists often have their clan in front, like "[TCD] Doggie".
std::string withoutClan(std::string name) {
    if (name.starts_with('[')) {
        if (auto end = name.find(']'); end != std::string::npos) name.erase(0, end + 1);
    }
    auto first = name.find_first_not_of(' ');
    return first == std::string::npos ? "" : name.substr(first, name.find_last_not_of(' ') - first + 1);
}

std::string encode(std::string_view text) {
    std::string result;
    for (unsigned char c : text) {
        if (std::isalnum(c)) result += static_cast<char>(c);
        else result += fmt::format("%{:02X}", c);
    }
    return result;
}

// The game's servers describe everything as "key:value:key:value".
using Fields = std::map<int, std::string>;

Fields readFields(std::string_view text) {
    Fields fields;
    while (!text.empty()) {
        auto next = [&text] {
            auto end = text.find(':');
            auto part = text.substr(0, end);
            text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
            return part;
        };
        auto key = numFromString<int>(next());
        auto value = next();
        if (key) fields[key.unwrap()] = std::string(value);
    }
    return fields;
}

int numberIn(Fields const& fields, int key, int fallback = 0) {
    auto field = fields.find(key);
    return field == fields.end() ? fallback : numFromString<int>(field->second).unwrapOr(fallback);
}

IconSet readIcons(Fields const& fields) {
    IconSet icons;
    icons.cube = numberIn(fields, 21, 1);
    icons.ship = numberIn(fields, 22, 1);
    icons.ball = numberIn(fields, 23, 1);
    icons.ufo = numberIn(fields, 24, 1);
    icons.wave = numberIn(fields, 25, 1);
    icons.robot = numberIn(fields, 26, 1);
    icons.glow = numberIn(fields, 28) != 0;
    icons.spider = numberIn(fields, 43, 1);
    icons.swing = numberIn(fields, 53, 1);
    icons.jetpack = numberIn(fields, 54, 1);
    icons.color1 = numberIn(fields, 10, 0);
    icons.color2 = numberIn(fields, 11, 3);
    icons.glowColor = numberIn(fields, 51, icons.color2);
    return icons;
}

arc::Future<std::string> askGame(std::string endpoint, std::string parameters) {
    auto response = co_await web::WebRequest()
        .userAgent("")
        .timeout(asp::Duration::fromSecs(TIMEOUT_SECONDS))
        .header("Content-Type", "application/x-www-form-urlencoded")
        .bodyString(fmt::format("{}&secret={}", parameters, GAME_SECRET))
        .post(GAME_URL + endpoint);
    auto text = response.ok() ? response.string().unwrapOr("") : "";
    // Errors are negative numbers.
    co_return text.starts_with('-') ? "" : text;
}

arc::Future<std::optional<IconSet>> iconsOfAccount(int account) {
    auto fields = readFields(co_await askGame("getGJUserInfo20.php", fmt::format("targetAccountID={}", account)));
    if (!fields.contains(21)) co_return std::nullopt;
    co_return readIcons(fields);
}

arc::Future<std::optional<IconSet>> iconsOfName(std::string name) {
    std::vector<std::string> names{name};
    for (auto const& alias : ALIASES) {
        if (alias.name == lowercase(name)) names.push_back(alias.account);
    }

    int account = 0;
    int mostDemons = MIN_DEMONS - 1;
    for (auto const& candidate : names) {
        auto text = co_await askGame("getGJUsers20.php", fmt::format("str={}&total=0&page=0", encode(candidate)));
        std::string_view users = text;
        users = users.substr(0, users.find('#'));
        while (!users.empty()) {
            auto end = users.find('|');
            auto user = readFields(users.substr(0, end));
            users.remove_prefix(end == std::string_view::npos ? users.size() : end + 1);
            if (lowercase(user[1]) != lowercase(candidate) || numberIn(user, 4) <= mostDemons) continue;
            mostDemons = numberIn(user, 4);
            account = numberIn(user, 16);
        }
    }
    if (account <= 0) co_return std::nullopt;
    co_return co_await iconsOfAccount(account);
}

// The list knows about new levels as soon as they're verified.
arc::Future<std::string> askList(int level) {
    auto response = co_await web::WebRequest()
        .userAgent("Level Preview mod for Geometry Dash")
        .timeout(asp::Duration::fromSecs(TIMEOUT_SECONDS))
        .get(LIST_URL + std::to_string(level));
    if (!response.ok()) co_return "";
    auto json = response.json().unwrapOr(matjson::Value());
    auto const& entry = std::as_const(json);
    auto const& person = entry["verifications"][0]["submitted_by"];
    co_return withoutClan(person["global_name"].asString().unwrapOr(""));
}

}

Query Query::of(GJGameLevel* level) {
    bool robtop = level->m_levelType == GJLevelType::Main;
    return {
        .level = level->m_levelID.value(),
        .original = level->m_originalLevel.value(),
        .levelName = level->m_levelName,
        .listed = !robtop && level->m_demon.value() != 0 && level->m_demonDifficulty == EXTREME_DEMON,
        .creator = robtop ? std::string("RobTop") : std::string(level->m_creatorName),
        .creatorAccount = robtop ? ROBTOP_ACCOUNT : level->m_accountID.value(),
    };
}

arc::Future<Verifier> verifiers::find(Query query) {
    std::string name;
    if (query.listed) name = co_await askList(query.level);
    if (name.empty()) name = fromList(query.level);
    if (name.empty() && query.original > 0) name = fromList(query.original);
    if (name.empty()) {
        auto level = lowercase(query.levelName);
        for (auto const& upcoming : UPCOMING) {
            if (level.starts_with(upcoming.level)) name = upcoming.verifier;
        }
    }

    Verifier verifier{.name = name};
    if (!name.empty() && lowercase(name) != lowercase(query.creator)) {
        verifier.icons = co_await iconsOfName(name);
        co_return verifier;
    }
    // Made and verified by the same person, as far as anyone knows.
    verifier.isCreator = name.empty();
    verifier.name = query.creator;
    if (query.creatorAccount > 0) verifier.icons = co_await iconsOfAccount(query.creatorAccount);
    co_return verifier;
}
