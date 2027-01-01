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
}
