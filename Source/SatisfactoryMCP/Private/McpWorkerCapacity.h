#pragma once

namespace McpWorkerCapacity
{
	inline constexpr int BaseLimit = 5;
	inline constexpr int WorkersPerPhase = 2;

	constexpr int LimitForPhase(int PhaseIndex)
	{
		return BaseLimit + WorkersPerPhase * (PhaseIndex > 0 ? PhaseIndex : 0);
	}
}
