#include "../Source/SatisfactoryMCP/Private/McpLogisticsMath.h"

#include <cassert>
#include <cstring>
#include <vector>

int main()
{
	using namespace McpLogisticsMath;

	struct FGridCase
	{
		double X0, Y0, X1, Y1, Step;
		int Max;
		int Expected;
	};
	const FGridCase Grids[] = {
		{0, 0, 0, 0, 1, 100, 1},
		{0, 0, 10, 0, 5, 100, 3},
		{0, 0, 10, 10, 5, 100, 9},
		{10, 10, 0, 0, 5, 100, 9},
		{0, 0, 9.9, 0, 5, 100, 2},
		{0, 0, 99, 0, 1, 100, 100},
		{0, 0, 100, 0, 1, 100, -1},
		{0, 0, 10, 10, 1, 100, -1},
		{0, 0, 10, 10, 0, 100, -1},
		{0, 0, 10, 10, -1, 100, -1},
		{0, 0, 1e12, 0, 1, 100, -1},
	};
	for (const auto& Case : Grids)
		assert(GridPointCount(Case.X0, Case.Y0, Case.X1, Case.Y1, Case.Step, Case.Max) == Case.Expected);

	std::vector<double> Xs, Ys;
	assert(ForEachGridPoint(10, 0, 0, 5, 5, 100, [&](double X, double Y) { Xs.push_back(X); Ys.push_back(Y); }) == 6);
	assert((Xs == std::vector<double>{10, 5, 0, 10, 5, 0}));
	assert((Ys == std::vector<double>{0, 0, 0, 5, 5, 5}));

	struct FBeltCase
	{
		int Items;
		bool Outlet, Changed;
		const char* Expected;
	};
	const FBeltCase Belts[] = {
		{0, true, false, "empty"},
		{0, false, true, "empty"},
		{3, false, true, "unconnected_outlet"},
		{3, true, true, "moving"},
		{3, true, false, "stalled"},
	};
	for (const auto& Case : Belts)
		assert(std::strcmp(BeltStateName(ClassifyBelt(Case.Items, Case.Outlet, Case.Changed)), Case.Expected) == 0);

	assert(TierFromClassName("Build_ConveyorBeltMk1_C") == 1);
	assert(TierFromClassName("Build_ConveyorLiftMk6_C") == 6);
	assert(TierFromClassName("Build_ConveyorPole_C") == 0);
	assert(TierFromClassName("") == 0);
}
