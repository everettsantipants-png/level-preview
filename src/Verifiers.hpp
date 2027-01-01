#pragma once

#include "Icons.hpp"

#include <Geode/binding/GJGameLevel.hpp>
#include <Geode/utils/web.hpp>
#include <optional>
#include <string>

// Finds out who verified a level and what they look like.
namespace verifiers {

struct Verifier {
    std::string name;
    // Nobody keeps a list of who verified easier levels. It's nearly always
    // whoever made them.
    bool isCreator = false;
    // Empty if they have no account with that name.
    std::optional<IconSet> icons;
};

// What's needed to know about a level.
struct Query {
    int level = 0;
    int original = 0;
    std::string levelName;
    bool listed = false;  // whether it could be on the list of extreme demons
    std::string creator;
    int creatorAccount = 0;

    static Query of(GJGameLevel* level);
};

arc::Future<Verifier> find(Query query);

// The built-in list. Empty if the level isn't on it.
std::string fromList(int level);

}
