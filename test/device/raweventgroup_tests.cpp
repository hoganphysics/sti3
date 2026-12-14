#include <catch2/catch_test_macros.hpp>

#include <sti/engine/RawEventTarget.h>
#include <sti/engine/RawEventGroup.h>
#include "StackTrace.h"

using STI::Engine::RawEventGroup;

TEST_CASE("RawEventGroup binds overrides to the destination group", "[raweventgroup]")
{
    RawEventGroup source;
    auto original = source.group("A/B");
    REQUIRE(original->bindVar("load", 250).success);

    RawEventGroup shot;
    auto owner = shot.group("A/B");
    REQUIRE(shot.bindVars(original->getOverwrittenVars()).success);
    REQUIRE(shot.getOverwrittenVars().empty());
    REQUIRE(owner->getOverwrittenVars().size() == 1);

    SECTION("the stored override follows the destination parent")
    {
        auto stored = *owner->getOverwrittenVars().begin();
        owner->setName("renamed");
        stored.refreshGroupName();
        REQUIRE(stored.getGroupName() == "A/renamed");
    }

    SECTION("rebinding on the owner replaces the value without nesting again")
    {
        REQUIRE(original->bindVar("load", 300).success);
        REQUIRE(owner->bindVars(original->getOverwrittenVars()).success);
        REQUIRE(owner->getSubgroups().empty());
        REQUIRE(owner->addvar("load", 700, {}).success);
        REQUIRE(owner->var("load", {}).value == 300);
        REQUIRE_FALSE(owner->addvar("load", 800, {}).success);
        auto result = shot.bindVars(original->getOverwrittenVars());
        REQUIRE_FALSE(result.success);
        REQUIRE(result.errorMessage.find("already bound") != std::string::npos);
        REQUIRE(owner->var("load", {}).value == 300);
    }
}
