#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>

// Engine-free helpers for WR route tools, unit-tested in harness/test_route_helpers.cpp.
namespace McpRouteHelpers
{
	inline constexpr int HostilityDefault = 0;
	inline constexpr int HostilityPassive = 1;
	inline constexpr int HostilityRetaliate = 2;

	inline char ToLowerAscii(char C)
	{
		return (C >= 'A' && C <= 'Z') ? static_cast<char>(C + ('a' - 'A')) : C;
	}

	inline bool EqualsIgnoreCaseAscii(const char* A, const char* B)
	{
		if (!A || !B) return false;
		while (*A && *B)
		{
			if (ToLowerAscii(*A) != ToLowerAscii(*B)) return false;
			++A;
			++B;
		}
		return *A == '\0' && *B == '\0';
	}

	// Parse creature hostility mode ("default", "passive", "retaliate", case-insensitive).
	inline bool ParseCreatureHostilityMode(const char* Input, int& OutEnumValue, const char*& OutCanonical)
	{
		if (!Input || !Input[0]) return false;
		if (EqualsIgnoreCaseAscii(Input, "default"))
		{
			OutEnumValue = HostilityDefault;
			OutCanonical = "default";
			return true;
		}
		if (EqualsIgnoreCaseAscii(Input, "passive"))
		{
			OutEnumValue = HostilityPassive;
			OutCanonical = "passive";
			return true;
		}
		if (EqualsIgnoreCaseAscii(Input, "retaliate"))
		{
			OutEnumValue = HostilityRetaliate;
			OutCanonical = "retaliate";
			return true;
		}
		return false;
	}

	inline const char* CreatureHostilityNameFromValue(int Value)
	{
		switch (Value)
		{
		case HostilityDefault: return "default";
		case HostilityPassive: return "passive";
		case HostilityRetaliate: return "retaliate";
		default: return "unknown";
		}
	}

	// Deterministic candidate ranking for build and hand-craft recipe resolution.
	// Higher score wins. Match tier ALWAYS dominates unlock state:
	//   Exact class > Exact display name > Partial match.
	// Within the same tier, unlocked recipes strictly outrank locked ones,
	// standard recipes outrank alternates/integrated variants, craftable breaks ties,
	// and shorter names break remaining ties.
	struct FRecipeCandidate
	{
		bool bExactClass = false;
		bool bExactName = false;
		bool bPartial = false;
		bool bUnlocked = false;
		bool bStandard = true;
		bool bCanProduce = false;
		int NameLength = 0;
	};

	inline int ScoreRecipeCandidate(const FRecipeCandidate& C)
	{
		int Score = 0;
		if (C.bExactClass) Score = 10000000;
		else if (C.bExactName) Score = 1000000;
		else if (C.bPartial) Score = 100000;
		else return -1;

		// Secondary criteria within a match tier (max sum = 12,699 < 100,000 tier gap).
		if (C.bUnlocked) Score += 10000;
		if (C.bStandard) Score += 2000;
		if (C.bCanProduce) Score += 500;
		// Shorter names break ties toward simpler base recipes.
		const int LenPenalty = C.NameLength > 199 ? 199 : (C.NameLength < 0 ? 0 : C.NameLength);
		Score += (199 - LenPenalty);
		return Score;
	}

	// Pure state decision for the world-transition guard.
	// All three flags (bMapLoading, bWorldTearingDown, bTransitionActive) share SafetyTimeoutSec
	// so a missed engine delegate can never wedge the server permanently.
	struct FTransitionSnapshot
	{
		bool bMapLoading = false;
		double MapLoadingElapsedSec = 0.0;
		bool bWorldTearingDown = false;
		double WorldTearDownElapsedSec = 0.0;
		bool bTransitionActive = false;
		uint64_t PostLoadCount = 0;
		uint64_t StartPostLoadCount = 0;
		bool bWorldReady = false; // non-null, valid, HasBegunPlay, !bIsTearingDown
		bool bInMainMenu = false;
		bool bHasPawn = false;
		double ElapsedSec = 0.0;
		double SafetyTimeoutSec = 120.0;
	};

	inline bool IsMapLoadingActive(const FTransitionSnapshot& S)
	{
		return S.bMapLoading && S.MapLoadingElapsedSec < S.SafetyTimeoutSec;
	}

	inline bool IsWorldTearDownActive(const FTransitionSnapshot& S)
	{
		return S.bWorldTearingDown && S.WorldTearDownElapsedSec < S.SafetyTimeoutSec;
	}

	inline bool IsWorldTransitionTimedOut(const FTransitionSnapshot& S)
	{
		const bool bMapExpired = S.bMapLoading && S.MapLoadingElapsedSec >= S.SafetyTimeoutSec;
		const bool bTearExpired = S.bWorldTearingDown && S.WorldTearDownElapsedSec >= S.SafetyTimeoutSec;
		const bool bTransExpired = S.bTransitionActive && S.ElapsedSec >= S.SafetyTimeoutSec;
		return bMapExpired || bTearExpired || bTransExpired;
	}

	// Returns true if the world transition is complete (or timed out) and bTransitionActive should be cleared.
	inline bool IsWorldTransitionComplete(const FTransitionSnapshot& S)
	{
		if (IsMapLoadingActive(S) || IsWorldTearDownActive(S)) return false;
		if (!S.bTransitionActive) return true;
		if (S.PostLoadCount > S.StartPostLoadCount && S.bWorldReady && !S.bInMainMenu && S.bHasPawn)
			return true;
		if (S.ElapsedSec >= S.SafetyTimeoutSec)
			return true;
		return false;
	}

	// Returns true if mutating/world-touching tool calls must be rejected right now.
	inline bool ShouldRejectDuringTransition(const FTransitionSnapshot& S)
	{
		if (IsMapLoadingActive(S) || IsWorldTearDownActive(S)) return true;
		if (!S.bTransitionActive) return false;
		return !IsWorldTransitionComplete(S);
	}

	// Recovery tools allowed once a stuck transition flag expires past SafetyTimeoutSec.
	inline bool IsTransitionRecoveryTool(const char* ToolName)
	{
		if (!ToolName || !ToolName[0]) return false;
		return EqualsIgnoreCaseAscii(ToolName, "get_game_info")
			|| EqualsIgnoreCaseAscii(ToolName, "list_saves")
			|| EqualsIgnoreCaseAscii(ToolName, "load_game")
			|| EqualsIgnoreCaseAscii(ToolName, "new_game")
			|| EqualsIgnoreCaseAscii(ToolName, "quit_game");
	}
}
