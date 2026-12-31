#include "../Source/SatisfactoryMCP/Private/McpHypertubePorts.h"

#include <cassert>

int main()
{
	using namespace McpHypertubePorts;
	struct FPortCase
	{
		bool bHyperConnector;
		bool bHyperSupport;
		bool bSnapOnly;
		EPortKind Expected;
	};
	const FPortCase Cases[] = {
		{true, false, false, EPortKind::Travel},
		{false, true, true, EPortKind::Support},
		{false, false, true, EPortKind::Other},
		{false, false, false, EPortKind::Other},
		{false, true, false, EPortKind::Other},
		{true, true, true, EPortKind::Support},
	};
	for (const FPortCase& Case : Cases)
	{
		assert(PortKind(Case.bHyperConnector, Case.bHyperSupport, Case.bSnapOnly) == Case.Expected);
	}

	const double DistancesCm[] = {0.0, 5.0, 5.01, 20.0};
	const bool Matches[] = {true, true, false, false};
	for (int i = 0; i < 4; ++i)
	{
		assert(IsSameSocket(DistancesCm[i] * DistancesCm[i]) == Matches[i]);
	}
}
