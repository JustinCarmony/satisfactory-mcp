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
	// Higher score wins. Exact class names always outrank display-name matches;
	// among display-name or partial matches, unlocked recipes strictly outrank
	// locked ones, and standard recipes outrank alternates/integrated variants.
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
		if (C.bExactClass) Score += 100000;
		else if (C.bExactName) Score += 10000;
		else if (C.bPartial) Score += 1000;
		else return -1;

		if (C.bUnlocked) Score += 50000;
		// Exact class match should still beat any non-exact match even if locked,
		// so explicit class names never silently resolve to a different recipe.
		if (C.bExactClass) Score += 100000;

		if (C.bStandard) Score += 500;
		if (C.bCanProduce) Score += 100;
		// Shorter names break ties toward simpler base recipes.
		const int LenPenalty = C.NameLength > 99 ? 99 : (C.NameLength < 0 ? 0 : C.NameLength);
		Score += (99 - LenPenalty);
		return Score;
	}

	// Pure state decision for the world-transition guard.
	struct FTransitionSnapshot
	{
		bool bMapLoading = false;
		bool bWorldTearingDown = false;
		bool bTransitionActive = false;
		uint64_t PostLoadCount = 0;
		uint64_t StartPostLoadCount = 0;
		bool bWorldReady = false; // non-null, valid, HasBegunPlay, !bIsTearingDown
		bool bInMainMenu = false;
		bool bHasPawn = false;
		double ElapsedSec = 0.0;
		double SafetyTimeoutSec = 120.0;
	};

	// Returns true if the world transition is complete and bTransitionActive should be cleared.
	inline bool IsWorldTransitionComplete(const FTransitionSnapshot& S)
	{
		if (!S.bTransitionActive) return true;
		if (S.bMapLoading || S.bWorldTearingDown) return false;
		if (S.PostLoadCount > S.StartPostLoadCount && S.bWorldReady && !S.bInMainMenu && S.bHasPawn)
			return true;
		if (S.ElapsedSec >= S.SafetyTimeoutSec)
			return true;
		return false;
	}

	// Returns true if mutating/world-touching tool calls must be rejected right now.
	inline bool ShouldRejectDuringTransition(const FTransitionSnapshot& S)
	{
		if (S.bMapLoading || S.bWorldTearingDown) return true;
		if (!S.bTransitionActive) return false;
		return !IsWorldTransitionComplete(S);
	}
}
