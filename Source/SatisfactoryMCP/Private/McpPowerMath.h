#pragma once

#include <climits>
#include <cmath>

// Engine-free helpers for power_check pagination/subtotals and factory_overview Power Storage summaries.
// Unit-tested offline in harness/test_power_math.cpp.
namespace McpPowerMath
{
	inline constexpr int DefaultPowerCheckLimit = 50;
	inline constexpr int MaxPowerCheckLimit = 200;
	inline constexpr double RunningProductionThresholdMW = 1e-3;
	inline constexpr double DefaultStorageUnitCapacityMWh = 100.0;

	inline double Round1(double Value)
	{
		if (!std::isfinite(Value)) return 0.0;
		const double Rounded = std::round(Value * 10.0) / 10.0;
		return std::fabs(Rounded) < 0.05 ? 0.0 : Rounded;
	}

	inline double Round2(double Value)
	{
		if (!std::isfinite(Value)) return 0.0;
		const double Rounded = std::round(Value * 100.0) / 100.0;
		return std::fabs(Rounded) < 0.005 ? 0.0 : Rounded;
	}

	inline int ClampLimit(double Raw, int Default = DefaultPowerCheckLimit, int Min = 1, int Max = MaxPowerCheckLimit)
	{
		if (!std::isfinite(Raw)) return Default;
		if (Raw < static_cast<double>(Min)) return Min;
		if (Raw > static_cast<double>(Max)) return Max;
		return static_cast<int>(Raw);
	}

	inline int ClampOffset(double Raw)
	{
		if (!std::isfinite(Raw) || Raw <= 0.0) return 0;
		if (Raw >= static_cast<double>(INT_MAX)) return INT_MAX;
		return static_cast<int>(Raw);
	}

	struct FPageSlice
	{
		int Start = 0;
		int Count = 0;
		bool bTruncated = false;
	};

	inline FPageSlice ComputePage(int Total, int Offset, int Limit)
	{
		if (Total <= 0 || Limit <= 0) return {0, 0, false};
		if (Offset < 0) Offset = 0;
		if (Offset >= Total) return {Total, 0, false};
		const int Remaining = Total - Offset;
		const int Count = Remaining < Limit ? Remaining : Limit;
		return {Offset, Count, (Offset + Count) < Total};
	}

	struct FGeneratorTypeSubtotal
	{
		int Count = 0;
		int Fueled = 0;
		int Running = 0;
		double CapacityMW = 0.0;
		double ProducedMW = 0.0;
	};

	inline void AccumulateGeneratorSubtotal(FGeneratorTypeSubtotal& Sub, bool bHasFuel, double CapacityMW, double ActiveProductionMW)
	{
		++Sub.Count;
		if (bHasFuel) ++Sub.Fueled;
		if (std::isfinite(ActiveProductionMW) && ActiveProductionMW > RunningProductionThresholdMW)
		{
			++Sub.Running;
			Sub.ProducedMW += ActiveProductionMW;
		}
		if (std::isfinite(CapacityMW) && CapacityMW > 0.0)
		{
			Sub.CapacityMW += CapacityMW;
		}
	}

	struct FPowerStorageSummary
	{
		bool bHasStorage = false;
		int Units = 0;
		double StoredMWh = 0.0;
		double CapacityMWh = 0.0;
		double NetChargeMW = 0.0;
		double PercentFull = 0.0;
	};

	// Combine circuit-level battery telemetry with direct AFGBuildablePowerStorage counts on that circuit.
	// NetChargeMW > 0 means charging into storage; NetChargeMW < 0 means discharging to the grid.
	inline FPowerStorageSummary ComputePowerStorage(
		bool bCircuitHasBatteries,
		double CircuitStoredMWh,
		double CircuitCapacityMWh,
		double CircuitNetChargeMW,
		int DirectUnits,
		double DirectStoredMWh,
		double DirectCapacityMWh,
		double DirectNetChargeMW)
	{
		auto Clean = [](double V) -> double { return std::isfinite(V) ? V : 0.0; };
		CircuitStoredMWh = Clean(CircuitStoredMWh);
		CircuitCapacityMWh = Clean(CircuitCapacityMWh);
		CircuitNetChargeMW = Clean(CircuitNetChargeMW);
		DirectStoredMWh = Clean(DirectStoredMWh);
		DirectCapacityMWh = Clean(DirectCapacityMWh);
		DirectNetChargeMW = Clean(DirectNetChargeMW);
		if (DirectUnits < 0) DirectUnits = 0;

		const bool bCircuitHasStorage = bCircuitHasBatteries || CircuitCapacityMWh > 0.0;
		if (!bCircuitHasStorage && DirectUnits <= 0) return {};

		int Units = 0;
		double Stored = 0.0;
		double Capacity = 0.0;
		double NetCharge = 0.0;

		if (CircuitCapacityMWh > 0.0)
		{
			Stored = CircuitStoredMWh > 0.0 ? CircuitStoredMWh : 0.0;
			Capacity = CircuitCapacityMWh;
			NetCharge = CircuitNetChargeMW;
			if (DirectUnits > 0)
			{
				if (DirectCapacityMWh > 0.0 && Capacity > DirectCapacityMWh + 1.0)
				{
					const int Extra = static_cast<int>(std::llround((Capacity - DirectCapacityMWh) / DefaultStorageUnitCapacityMWh));
					Units = DirectUnits + (Extra > 0 ? Extra : 0);
				}
				else
				{
					Units = DirectUnits;
				}
			}
			else
			{
				const int Estimated = static_cast<int>(std::llround(Capacity / DefaultStorageUnitCapacityMWh));
				Units = Estimated > 0 ? Estimated : 1;
			}
		}
		else
		{
			Units = DirectUnits;
			Stored = DirectStoredMWh > 0.0 ? DirectStoredMWh : 0.0;
			Capacity = DirectCapacityMWh > 0.0 ? DirectCapacityMWh : 0.0;
			NetCharge = DirectNetChargeMW;
		}

		double Percent = Capacity > 0.0 ? (100.0 * Stored / Capacity) : 0.0;
		if (Percent < 0.0) Percent = 0.0;
		if (Percent > 100.0) Percent = 100.0;

		return {
			true,
			Units,
			Round1(Stored),
			Round1(Capacity),
			Round1(NetCharge),
			Round1(Percent)
		};
	}
}
