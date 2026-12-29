#pragma once

#include <algorithm>
#include <cmath>

namespace McpSpectatorCameraMath
{
	constexpr double DefaultIdleSeconds = 120.0;
	constexpr double DefaultLerpSeconds = 3.0;

	class FIdleGate
	{
	public:
		void Reset(double Now)
		{
			LastActivity = Now;
		}

		double IdleSeconds(double Now, bool bInputHeld) const
		{
			return bInputHeld ? 0.0 : std::max(0.0, Now - LastActivity);
		}

	private:
		double LastActivity = 0.0;
	};

	inline double ShotAlpha(double Elapsed, double Duration)
	{
		const double T = Duration > 0.0 ? std::clamp(Elapsed / Duration, 0.0, 1.0) : 1.0;
		return T * T * (3.0 - 2.0 * T);
	}

	inline double FollowAlpha(double Delta, double Duration)
	{
		return Duration > 0.0 ? -std::expm1(-4.0 * std::max(0.0, Delta) / Duration) : 1.0;
	}
}
