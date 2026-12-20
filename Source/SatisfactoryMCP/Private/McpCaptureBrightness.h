#pragma once

#include <algorithm>
#include <cmath>

namespace McpCaptureBrightness
{
	constexpr bool IsDark(int Median, int UpperQuartile)
	{
		return Median <= 56 && UpperQuartile <= 94;
	}

	inline int LiftShadow(int Channel, int Median)
	{
		const double Level = std::max(Median, 8) / 255.0;
		const double Gamma = std::clamp(std::log(0.38) / std::log(Level), 0.35, 0.75);
		const double Input = Channel / 255.0;
		// Keep a black point, then blend back to the original highlights.
		const double Black = std::pow(0.015 / 1.015, Gamma);
		const double Lift = (std::pow((Input + 0.015) / 1.015, Gamma) - Black) / (1.0 - Black);
		const double Weight = std::clamp((224.0 - Channel) / 96.0, 0.0, 1.0);
		return static_cast<int>(std::lround(Channel + Weight * (255.0 * Lift - Channel)));
	}
}
