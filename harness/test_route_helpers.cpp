#include "../Source/SatisfactoryMCP/Private/McpRouteHelpers.h"

#include <cassert>
#include <cstring>

int main()
{
	using namespace McpRouteHelpers;

	// Creature hostility mode parsing (table-driven)
	struct FHostilityCase { const char* Input; bool Valid; int ExpectedVal; const char* ExpectedCanon; };
	const FHostilityCase HostilityCases[] = {
		{"default", true, HostilityDefault, "default"},
		{"Default", true, HostilityDefault, "default"},
		{"DEFAULT", true, HostilityDefault, "default"},
		{"passive", true, HostilityPassive, "passive"},
		{"Passive", true, HostilityPassive, "passive"},
		{"retaliate", true, HostilityRetaliate, "retaliate"},
		{"RETALIATE", true, HostilityRetaliate, "retaliate"},
		{"", false, -1, nullptr},
		{nullptr, false, -1, nullptr},
		{"aggressive", false, -1, nullptr},
		{"peaceful", false, -1, nullptr},
		{"godmode", false, -1, nullptr},
		{"0", false, -1, nullptr},
	};
	for (const auto& Case : HostilityCases)
	{
		int Val = -1;
		const char* Canon = nullptr;
		const bool Ok = ParseCreatureHostilityMode(Case.Input, Val, Canon);
		assert(Ok == Case.Valid);
		if (Case.Valid)
		{
			assert(Val == Case.ExpectedVal);
			assert(std::strcmp(Canon, Case.ExpectedCanon) == 0);
			assert(std::strcmp(CreatureHostilityNameFromValue(Val), Case.ExpectedCanon) == 0);
		}
	}
	assert(std::strcmp(CreatureHostilityNameFromValue(99), "unknown") == 0);

	// Recipe resolution ranking (table-driven)
	// 1. Unlocked exact display name MUST beat locked exact display name
	//    (e.g. Biomass Burner: Recipe_GeneratorBiomass_Automated_C vs locked Recipe_GeneratorIntegratedBiomass_C).
	const FRecipeCandidate LockedIntegrated{false, true, false, false, false, false, 36};
	const FRecipeCandidate UnlockedStandalone{false, true, false, true, true, false, 35};
	assert(ScoreRecipeCandidate(UnlockedStandalone) > ScoreRecipeCandidate(LockedIntegrated));

	// 2. Unlocked standard display name MUST beat unlocked alternate display name
	//    (e.g. hand_craft "Iron Plate": Recipe_IronPlate_C vs Recipe_Alternate_IronPlate_C).
	const FRecipeCandidate UnlockedStandard{false, true, false, true, true, true, 18};
	const FRecipeCandidate UnlockedAlternate{false, true, false, true, false, true, 28};
	assert(ScoreRecipeCandidate(UnlockedStandard) > ScoreRecipeCandidate(UnlockedAlternate));

	// 3. Explicit exact recipe class name MUST beat display-name match even if locked,
	//    so callers requesting a specific class never silently get a different recipe.
	const FRecipeCandidate ExplicitLockedClass{true, false, false, false, false, false, 36};
	assert(ScoreRecipeCandidate(ExplicitLockedClass) > ScoreRecipeCandidate(UnlockedStandalone));

	// 4. Unlocked partial match beats locked partial match.
	const FRecipeCandidate UnlockedPartial{false, false, true, true, true, false, 20};
	const FRecipeCandidate LockedPartial{false, false, true, false, true, false, 15};
	assert(ScoreRecipeCandidate(UnlockedPartial) > ScoreRecipeCandidate(LockedPartial));

	// 5. Craftable recipe breaks tie over uncraftable when otherwise equal.
	const FRecipeCandidate CanProduce{false, true, false, true, true, true, 20};
	const FRecipeCandidate CannotProduce{false, true, false, true, true, false, 20};
	assert(ScoreRecipeCandidate(CanProduce) > ScoreRecipeCandidate(CannotProduce));

	// 6. Non-matching candidate returns -1.
	const FRecipeCandidate NoMatch{};
	assert(ScoreRecipeCandidate(NoMatch) == -1);

	// World transition guard state machine (table-driven)
	struct FTransitionCase { const char* Label; FTransitionSnapshot Snap; bool ExpectedComplete; bool ExpectedReject; };
	const FTransitionCase TransitionCases[] = {
		{"idle steady state", {false, false, false, 5, 5, true, false, true, 0.0, 120.0}, true, false},
		{"just started load_game (old world still mounted)", {false, false, true, 5, 5, true, false, true, 0.5, 120.0}, false, true},
		{"mid PreLoadMap/LoadMap", {true, false, true, 5, 5, false, false, false, 3.0, 120.0}, false, true},
		{"old world tearing down", {false, true, true, 5, 5, false, false, false, 2.0, 120.0}, false, true},
		{"new map loaded, pawn not yet spawned", {false, false, true, 6, 5, true, false, false, 5.0, 120.0}, false, true},
		{"new map loaded, still in main menu", {false, false, true, 6, 5, true, true, false, 5.0, 120.0}, false, true},
		{"new map loaded with active pawn -> complete!", {false, false, true, 6, 5, true, false, true, 8.0, 120.0}, true, false},
		{"engine-initiated map load without MCP flag -> reject", {true, false, false, 5, 5, false, false, false, 0.0, 120.0}, true, true},
		{"stuck transition past safety timeout -> auto-clear", {false, false, true, 5, 5, true, false, true, 125.0, 120.0}, true, false},
	};
	for (const auto& Case : TransitionCases)
	{
		assert(IsWorldTransitionComplete(Case.Snap) == Case.ExpectedComplete);
		assert(ShouldRejectDuringTransition(Case.Snap) == Case.ExpectedReject);
	}
	return 0;
}
