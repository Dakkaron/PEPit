/*
 * PEPitCompat — Unit tests: programmatic menu selection (src/autoSelection.cpp)
 *
 * The selection pages resolve a name against the entry names they already built
 * for the page, so these tests drive that resolution directly.
 */

#include "catch_amalgamated.hpp"

#include <vector>
#include <string>

#include "autoSelection.h"
#include "hardware/sdHandler.h"
#include "test_helpers.h"

using namespace pepit_test;

namespace {

std::vector<char*> nameArray(const std::vector<std::string>& names) {
    std::vector<char*> pointers;
    for (const auto& name : names) pointers.push_back((char*)name.c_str());
    return pointers;
}

}  // namespace

TEST_CASE("autoSelection: resolves the first entry matching the name, case-insensitively", "[autoselect]") {
    resetAutoSelection();
    std::vector<std::string> names{"PEP S", "Other profile", "PEP S again"};
    auto namesPtr = nameArray(names);
    setAutoSelectionTarget(AUTO_STAGE_PROFILE, "pep s");
    REQUIRE(checkAutoSelection(AUTO_STAGE_PROFILE, namesPtr.data(), (uint32_t)names.size()) == 0);
    REQUIRE(consumeAutoSelectionMatch(AUTO_STAGE_PROFILE) == true);
    REQUIRE(consumeAutoSelectionMatch(AUTO_STAGE_PROFILE) == false);
}

TEST_CASE("autoSelection: a digits-only spec is a slot index, including past the first page", "[autoselect]") {
    resetAutoSelection();
    std::vector<std::string> names(12, "game");
    auto namesPtr = nameArray(names);
    setAutoSelectionTarget(AUTO_STAGE_GAME, "10");
    REQUIRE(checkAutoSelection(AUTO_STAGE_GAME, namesPtr.data(), (uint32_t)names.size()) == 10);
    REQUIRE(consumeAutoSelectionMatch(AUTO_STAGE_GAME) == true);
}

TEST_CASE("autoSelection: an out-of-range slot index resolves to nothing", "[autoselect]") {
    resetAutoSelection();
    std::vector<std::string> names{"a", "b"};
    auto namesPtr = nameArray(names);
    setAutoSelectionTarget(AUTO_STAGE_GAME, "2");
    REQUIRE(checkAutoSelection(AUTO_STAGE_GAME, namesPtr.data(), (uint32_t)names.size()) == -1);
    REQUIRE(consumeAutoSelectionMatch(AUTO_STAGE_GAME) == false);
}

TEST_CASE("autoSelection: a stage that cannot be resolved is disarmed, so the page stays interactive", "[autoselect]") {
    resetAutoSelection();
    std::vector<std::string> names{"Known game"};
    auto namesPtr = nameArray(names);
    setAutoSelectionTarget(AUTO_STAGE_GAME, "Unknown game");
    REQUIRE(checkAutoSelection(AUTO_STAGE_GAME, namesPtr.data(), (uint32_t)names.size()) == -1);
    // The same name would match now that it is in the page — but the stage was
    // disarmed by the failed attempt, so nothing is selected.
    std::vector<std::string> names2{"Unknown game"};
    auto namesPtr2 = nameArray(names2);
    REQUIRE(checkAutoSelection(AUTO_STAGE_GAME, namesPtr2.data(), (uint32_t)names2.size()) == -1);
}

TEST_CASE("autoSelection: '-' or an empty spec leaves the stage interactive", "[autoselect]") {
    resetAutoSelection();
    std::vector<std::string> names{"Some profile"};
    auto namesPtr = nameArray(names);
    setAutoSelectionTarget(AUTO_STAGE_PROFILE, "-");
    REQUIRE(checkAutoSelection(AUTO_STAGE_PROFILE, namesPtr.data(), (uint32_t)names.size()) == -1);
    REQUIRE(consumeAutoSelectionMatch(AUTO_STAGE_PROFILE) == false);
}

TEST_CASE("armFromSelectionLine: a quoted profile keeps its space, the rest of the line is the game", "[autoselect]") {
    resetAutoSelection();
    std::vector<std::string> profiles{"First profile", "PEP S"};
    std::vector<std::string> games{"Other game", "Monster Catcher"};
    auto profilesPtr = nameArray(profiles);
    auto gamesPtr = nameArray(games);
    armFromSelectionLine("\"PEP S\" Monster Catcher");
    REQUIRE(checkAutoSelection(AUTO_STAGE_PROFILE, profilesPtr.data(), (uint32_t)profiles.size()) == 1);
    REQUIRE(checkAutoSelection(AUTO_STAGE_GAME, gamesPtr.data(), (uint32_t)games.size()) == 1);
}

TEST_CASE("armFromSelectionLine: an unquoted profile is only the first token", "[autoselect]") {
    resetAutoSelection();
    std::vector<std::string> profiles{"PEP"};
    auto profilesPtr = nameArray(profiles);
    armFromSelectionLine("PEP S Monster Catcher");
    REQUIRE(checkAutoSelection(AUTO_STAGE_PROFILE, profilesPtr.data(), (uint32_t)profiles.size()) == 0);
    // "S Monster Catcher" is left as the game spec, which matches no entry
    REQUIRE(checkAutoSelection(AUTO_STAGE_GAME, nullptr, 0) == -1);
}

TEST_CASE("autoSelection: profile names come from profiles.ini as the selection page reads them", "[autoselect]") {
    auto root = makeSdRoot("autoselect_profiles");
    // Complete task fields: an incomplete profile makes readProfileData() call
    // checkFailWithMessage(), which never returns on the device.
    writeSdFile(root, "profiles.ini",
                "[profile_0]\nname=First profile\nimagePath=/gfx/a.bmp\ncycles=1\n"
                "task_0_type=pepShort\ntask_0_minStrength=100\ntask_0_targetStrength=200\ntask_0_repetitions=1\ntask_0_time=1000\n"
                "[profile_1]\nname=PEP S\nimagePath=/gfx/b.bmp\ncycles=1\n"
                "task_0_type=pepLong\ntask_0_minStrength=110\ntask_0_targetStrength=200\ntask_0_repetitions=10\ntask_0_time=5000\n");
    resetAutoSelection();
    String err;
    uint32_t count = getNumberOfProfiles(&err);
    REQUIRE(err.isEmpty());
    std::vector<std::string> names;
    for (uint32_t i = 0; i < count; i++) {
        ProfileData pd = ProfileData();
        readProfileData(i, &pd, &err);
        names.push_back(std::string(pd.name.c_str()));
    }
    auto namesPtr = nameArray(names);
    setAutoSelectionTarget(AUTO_STAGE_PROFILE, "pep s");
    REQUIRE(checkAutoSelection(AUTO_STAGE_PROFILE, namesPtr.data(), count) == 1);
}
