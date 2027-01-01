#pragma once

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
}
