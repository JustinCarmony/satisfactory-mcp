#pragma once

#include <algorithm>
#include <cmath>

namespace McpConveyorLiftMath
{
	// World coordinates from MCP replies are rounded to 0.1 m by default.
	inline constexpr double HeightToleranceCm = 5.01;

	inline bool MatchesHeight(double RequestedCm, double NativeCm)
	{
		return std::isfinite(RequestedCm) && std::isfinite(NativeCm)
			&& ((RequestedCm < 0.0 && NativeCm < 0.0) || (RequestedCm > 0.0 && NativeCm > 0.0))
			&& std::abs(RequestedCm - NativeCm) <= HeightToleranceCm;
	}
	// Resolve the height on the native grid while preserving the input-to-output sign.
	inline double ResolveHeight(double RequestedCm, double MinCm, double MaxCm, double StepCm)
	{
		if (!std::isfinite(RequestedCm) || RequestedCm == 0.0
			|| !std::isfinite(MinCm) || !std::isfinite(MaxCm) || !std::isfinite(StepCm)
			|| MinCm < 0.0 || MaxCm <= 0.0 || MaxCm < MinCm || StepCm <= 0.0)
		{
			return 0.0;
		}
		const double Bounded = std::clamp(std::abs(RequestedCm), MinCm, MaxCm);
		const double Snapped = std::clamp(std::round(Bounded / StepCm) * StepCm, MinCm, MaxCm);
		return std::copysign(Snapped, RequestedCm);
	}
}
