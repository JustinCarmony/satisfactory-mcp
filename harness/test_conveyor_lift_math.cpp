#include "../Source/SatisfactoryMCP/Private/McpConveyorLiftMath.h"

#include <cassert>
#include <limits>

int main()
{
	const struct
	{
		double RequestedCm;
		double NativeCm;
		bool bMatches;
	} Cases[] = {
		{1200.0, 1200.0, true},
		{-1200.0, -1200.0, true},
		{-400.0, 400.0, false},
		{400.0, -400.0, false},
		{-1200.0, -400.0, false},
		{4900.0, 4800.0, false},
		{-1205.0, -1200.0, true},
		{-1206.0, -1200.0, false},
		{0.0, 400.0, false},
		{0.0, 0.0, false},
		{1.0, 0.0, false},
		{std::numeric_limits<double>::infinity(), 400.0, false},
		{-400.0, std::numeric_limits<double>::quiet_NaN(), false},
	};
	for (const auto& Case : Cases)
	{
		assert(McpConveyorLiftMath::MatchesHeight(Case.RequestedCm, Case.NativeCm) == Case.bMatches);
	}

	const struct
	{
		double RequestedCm;
		double MinCm;
		double MaxCm;
		double StepCm;
		double ExpectedCm;
	} GridCases[] = {
		{-1200, 400, 4800, 100, -1200},
		{800, 400, 4800, 100, 800},
		{-400, 400, 4800, 100, -400},
		{-1205, 400, 4800, 100, -1200},
		{1250, 400, 4800, 100, 1300},
		{-4800, 400, 4800, 100, -4800},
		{-4900, 400, 4800, 100, -4800},
		{-200, 400, 4800, 100, -400},
		{-200, 200, 4800, 100, -200},
		{1200, 400, 4800, 0, 0},
		{1200, 4800, 400, 100, 0},
		{0, 400, 4800, 100, 0},
	};
	for (const auto& Case : GridCases)
	{
		assert(McpConveyorLiftMath::ResolveHeight(Case.RequestedCm, Case.MinCm, Case.MaxCm, Case.StepCm) == Case.ExpectedCm);
	}
}
