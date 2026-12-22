#include "../Source/SatisfactoryMCP/Private/McpPowerMath.h"

#include <cassert>
#include <cmath>
#include <limits>

int main()
{
	using namespace McpPowerMath;

	const double NaN = std::numeric_limits<double>::quiet_NaN();
	const double Inf = std::numeric_limits<double>::infinity();

	// Rounding and -0.0 normalization
	assert(Round1(12.34) == 12.3);
	assert(Round1(12.36) == 12.4);
	assert(Round1(-0.01) == 0.0 && !std::signbit(Round1(-0.01)));
	assert(Round1(-850.34) == -850.3);
	assert(Round1(NaN) == 0.0);
	assert(Round1(Inf) == 0.0);
	assert(Round2(-0.001) == 0.0 && !std::signbit(Round2(-0.001)));
	assert(Round2(2499.996) == 2500.0);

	// ClampLimit table
	struct FLimitCase
	{
		double Raw;
		int Expected;
	};
	const FLimitCase Limits[] = {
		{NaN, 50},
		{Inf, 50},
		{-Inf, 50},
		{-10.0, 1},
		{0.0, 1},
		{1.0, 1},
		{16.0, 16},
		{50.0, 50},
		{200.0, 200},
		{201.0, 200},
		{1e18, 200},
		{12.9, 12},
	};
	for (const auto& Case : Limits)
		assert(ClampLimit(Case.Raw) == Case.Expected);

	// ClampOffset table
	struct FOffsetCase
	{
		double Raw;
		int Expected;
	};
	const FOffsetCase Offsets[] = {
		{NaN, 0},
		{Inf, 0},
		{-Inf, 0},
		{-5.0, 0},
		{0.0, 0},
		{1.0, 1},
		{16.0, 16},
		{1e18, INT_MAX},
	};
	for (const auto& Case : Offsets)
		assert(ClampOffset(Case.Raw) == Case.Expected);

	// ComputePage table
	struct FPageCase
	{
		int Total, Offset, Limit;
		int ExpStart, ExpCount;
		bool ExpTruncated;
	};
	const FPageCase Pages[] = {
		{0, 0, 50, 0, 0, false},
		{0, 5, 50, 0, 0, false},
		{16, 0, 50, 0, 16, false},
		{16, 0, 16, 0, 16, false},
		{16, 0, 6, 0, 6, true},
		{16, 6, 6, 6, 6, true},
		{16, 12, 6, 12, 4, false},
		{16, 16, 6, 16, 0, false},
		{16, 100, 6, 16, 0, false},
		{16, -3, 6, 0, 6, true},
		{8, 0, 1, 0, 1, true},
		{8, 7, 1, 7, 1, false},
	};
	for (const auto& Case : Pages)
	{
		const FPageSlice S = ComputePage(Case.Total, Case.Offset, Case.Limit);
		assert(S.Start == Case.ExpStart);
		assert(S.Count == Case.ExpCount);
		assert(S.bTruncated == Case.ExpTruncated);
	}

	// AccumulateGeneratorSubtotal
	FGeneratorTypeSubtotal FuelSub;
	for (int i = 0; i < 14; ++i) AccumulateGeneratorSubtotal(FuelSub, true, 250.0, 250.0);
	for (int i = 0; i < 2; ++i) AccumulateGeneratorSubtotal(FuelSub, false, 250.0, 0.0);
	assert(FuelSub.Count == 16);
	assert(FuelSub.Fueled == 14);
	assert(FuelSub.Running == 14);
	assert(Round1(FuelSub.CapacityMW) == 4000.0);
	assert(Round1(FuelSub.ProducedMW) == 3500.0);

	// Biomass burner: fueled but idling (0 MW demand) + unknown capacity sentinel (-1)
	FGeneratorTypeSubtotal BioSub;
	AccumulateGeneratorSubtotal(BioSub, true, 30.0, 0.0);
	AccumulateGeneratorSubtotal(BioSub, true, 30.0, 15.5);
	AccumulateGeneratorSubtotal(BioSub, false, -1.0, 0.0);
	assert(BioSub.Count == 3);
	assert(BioSub.Fueled == 2);
	assert(BioSub.Running == 1);
	assert(Round1(BioSub.CapacityMW) == 60.0);
	assert(Round1(BioSub.ProducedMW) == 15.5);

	// ComputePowerStorage table
	struct FStorageCase
	{
		bool CircuitHas;
		double CStored, CCap, CNet;
		int DirectUnits;
		double DStored, DCap, DNet;
		bool ExpHas;
		int ExpUnits;
		double ExpStored, ExpCap, ExpNet, ExpPct;
	};
	const FStorageCase Storages[] = {
		// No storage anywhere -> omitted
		{false, 0.0, 0.0, 0.0, 0, 0.0, 0.0, 0.0, false, 0, 0.0, 0.0, 0.0, 0.0},
		// Full idle bank of 140 units
		{true, 14000.0, 14000.0, 0.0, 140, 14000.0, 14000.0, 0.0, true, 140, 14000.0, 14000.0, 0.0, 100.0},
		// Discharging (negative netChargeMW)
		{true, 12345.64, 14000.0, -850.34, 140, 12345.64, 14000.0, -850.34, true, 140, 12345.6, 14000.0, -850.3, 88.2},
		// Charging (positive netChargeMW)
		{true, 150.0, 400.0, 320.46, 4, 150.0, 400.0, 320.46, true, 4, 150.0, 400.0, 320.5, 37.5},
		// Across closed power switch (0 direct on this sub-circuit, 4000 MWh in group)
		{true, 2000.0, 4000.0, -500.0, 0, 0.0, 0.0, 0.0, true, 40, 2000.0, 4000.0, -500.0, 50.0},
		// Mixed: 2 direct + 3 across closed switch = 500 MWh total
		{true, 250.0, 500.0, 100.0, 2, 100.0, 200.0, 40.0, true, 5, 250.0, 500.0, 100.0, 50.0},
		// Pre-tick fallback: direct actor present before circuit ticks
		{false, 0.0, 0.0, 0.0, 1, 0.0, 100.0, 0.0, true, 1, 0.0, 100.0, 0.0, 0.0},
		// Clamp percent above 100 and sanitize negative-zero
		{true, 100.5, 100.0, -0.001, 1, 100.5, 100.0, -0.001, true, 1, 100.5, 100.0, 0.0, 100.0},
		// NaN safety
		{true, NaN, 100.0, NaN, 1, 0.0, 100.0, 0.0, true, 1, 0.0, 100.0, 0.0, 0.0},
	};
	for (const auto& Case : Storages)
	{
		const FPowerStorageSummary S = ComputePowerStorage(
			Case.CircuitHas, Case.CStored, Case.CCap, Case.CNet,
			Case.DirectUnits, Case.DStored, Case.DCap, Case.DNet);
		assert(S.bHasStorage == Case.ExpHas);
		if (Case.ExpHas)
		{
			assert(S.Units == Case.ExpUnits);
			assert(S.StoredMWh == Case.ExpStored);
			assert(S.CapacityMWh == Case.ExpCap);
			assert(S.NetChargeMW == Case.ExpNet);
			assert(!std::signbit(S.NetChargeMW) || S.NetChargeMW < 0.0);
			assert(S.PercentFull == Case.ExpPct);
		}
	}
}
