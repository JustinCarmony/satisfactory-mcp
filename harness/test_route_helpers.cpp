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
	// Tier strictly dominates unlock state: ExactClass > ExactName > Partial.
	// Within the same tier: Unlocked > Locked, Standard > Alternate/Integrated, CanProduce > CannotProduce, shorter name.
	struct FRankPair { const char* Label; FRecipeCandidate Winner; FRecipeCandidate Loser; };
	const FRankPair RankPairs[] = {
		{
			"unlocked exact name beats locked exact name (Biomass Burner standalone vs integrated)",
			{false, true, false, true, true, false, 35},
			{false, true, false, false, false, false, 36},
		},
		{
			"locked exact name MUST beat unlocked partial match",
			{false, true, false, false, true, false, 24},
			{false, false, true, true, true, true, 12},
		},
		{
			"locked exact name (even alternate) MUST beat unlocked partial match",
			{false, true, false, false, false, false, 60},
			{false, false, true, true, true, true, 8},
		},
		{
			"locked exact class MUST beat unlocked exact display name",
			{true, false, false, false, false, false, 45},
			{false, true, false, true, true, true, 15},
		},
		{
			"unlocked exact class beats locked exact class",
			{true, false, false, true, true, false, 20},
			{true, false, false, false, true, false, 20},
		},
		{
			"unlocked standard exact name beats unlocked alternate exact name",
			{false, true, false, true, true, true, 18},
			{false, true, false, true, false, true, 28},
		},
		{
			"unlocked partial beats locked partial",
			{false, false, true, true, true, false, 20},
			{false, false, true, false, true, false, 15},
		},
		{
			"craftable breaks tie over uncraftable in same tier",
			{false, true, false, true, true, true, 20},
			{false, true, false, true, true, false, 20},
		},
		{
			"shorter name breaks tie when everything else is equal",
			{false, true, false, true, true, false, 16},
			{false, true, false, true, true, false, 30},
		},
	};
	for (const auto& Pair : RankPairs)
	{
		assert(ScoreRecipeCandidate(Pair.Winner) > ScoreRecipeCandidate(Pair.Loser));
	}

	// Non-matching candidate returns -1.
	const FRecipeCandidate NoMatch{};
	assert(ScoreRecipeCandidate(NoMatch) == -1);

	// World transition guard state machine (table-driven, including 120 s timeout on map loading and teardown)
	struct FTransitionCase { const char* Label; FTransitionSnapshot Snap; bool ExpectedComplete; bool ExpectedReject; bool ExpectedTimedOut; };
	const FTransitionCase TransitionCases[] = {
		{"idle steady state", {false, 0.0, false, 0.0, false, 5, 5, true, false, true, 0.0, 120.0}, true, false, false},
		{"just started load_game (old world still mounted)", {false, 0.0, false, 0.0, true, 5, 5, true, false, true, 0.5, 120.0}, false, true, false},
		{"mid PreLoadMap/LoadMap", {true, 3.0, false, 0.0, true, 5, 5, false, false, false, 3.0, 120.0}, false, true, false},
		{"old world tearing down", {false, 0.0, true, 2.0, true, 5, 5, false, false, false, 2.0, 120.0}, false, true, false},
		{"new map loaded, pawn not yet spawned", {false, 0.0, false, 0.0, true, 6, 5, true, false, false, 5.0, 120.0}, false, true, false},
		{"new map loaded, still in main menu", {false, 0.0, false, 0.0, true, 6, 5, true, true, false, 5.0, 120.0}, false, true, false},
		{"new map loaded with active pawn -> complete!", {false, 0.0, false, 0.0, true, 6, 5, true, false, true, 8.0, 120.0}, true, false, false},
		{"engine-initiated map load without MCP flag -> reject", {true, 1.0, false, 0.0, false, 5, 5, false, false, false, 0.0, 120.0}, false, true, false},
		{"stuck transition past 120s timeout -> auto-clear", {false, 0.0, false, 0.0, true, 5, 5, true, false, true, 125.0, 120.0}, true, false, true},
		{"stuck PreLoadMap past 120s timeout -> auto-clear", {true, 121.0, false, 0.0, false, 5, 5, false, false, false, 0.0, 120.0}, true, false, true},
		{"stuck WorldTearDown past 120s timeout -> auto-clear", {false, 0.0, true, 121.0, false, 5, 5, false, false, false, 0.0, 120.0}, true, false, true},
		{"all three flags stuck past 120s timeout -> auto-clear", {true, 125.0, true, 124.0, true, 5, 5, false, false, false, 126.0, 120.0}, true, false, true},
	};
	for (const auto& Case : TransitionCases)
	{
		assert(IsWorldTransitionComplete(Case.Snap) == Case.ExpectedComplete);
		assert(ShouldRejectDuringTransition(Case.Snap) == Case.ExpectedReject);
		assert(IsWorldTransitionTimedOut(Case.Snap) == Case.ExpectedTimedOut);
	}

	// Recovery tools allowed once a stuck transition expires
	assert(IsTransitionRecoveryTool("get_game_info"));
	assert(IsTransitionRecoveryTool("list_saves"));
	assert(IsTransitionRecoveryTool("load_game"));
	assert(IsTransitionRecoveryTool("new_game"));
	assert(IsTransitionRecoveryTool("quit_game"));
	assert(!IsTransitionRecoveryTool("build"));
	assert(!IsTransitionRecoveryTool("dismantle"));
	return 0;
}
