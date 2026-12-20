#include "../Source/SatisfactoryMCP/Private/McpWorkerCapacity.h"

#include <cassert>

int main()
{
	struct FCase
	{
		int Phase;
		int Limit;
	};

	const FCase Cases[] = {
		{-1, 5}, {0, 5}, {1, 7}, {2, 9}, {3, 11},
		{4, 13}, {5, 15}, {6, 17}, {7, 19}, {8, 21},
	};

	for (const auto& Case : Cases)
		assert(McpWorkerCapacity::LimitForPhase(Case.Phase) == Case.Limit);
}
