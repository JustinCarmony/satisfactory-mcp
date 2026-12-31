#include "../Source/SatisfactoryMCP/Private/McpSpectatorCameraMath.h"

#include <cassert>
#include <cmath>

int main()
{
	using namespace McpSpectatorCameraMath;

	FIdleGate Idle;
	Idle.Reset(100.0);
	assert(Idle.IdleSeconds(219.9, false) < DefaultIdleSeconds);
	assert(Idle.IdleSeconds(220.0, false) == DefaultIdleSeconds);
	assert(Idle.IdleSeconds(250.0, true) == 0.0);
	Idle.Reset(250.0); // Input or a new local pawn starts a fresh interval.
	assert(Idle.IdleSeconds(250.0, false) == 0.0);
	assert(Idle.IdleSeconds(249.0, false) == 0.0);
	assert(Idle.IdleSeconds(370.0, false) == DefaultIdleSeconds);

	struct FShotCase { double Elapsed; double Duration; double Alpha; };
	const FShotCase Cases[] = {
		{-1.0, 4.0, 0.0}, {0.0, 4.0, 0.0}, {1.0, 4.0, 0.15625},
		{2.0, 4.0, 0.5}, {3.0, 4.0, 0.84375}, {4.0, 4.0, 1.0},
		{5.0, 4.0, 1.0}, {0.0, 0.0, 1.0},
	};
	for (const auto& Test : Cases)
		assert(ShotAlpha(Test.Elapsed, Test.Duration) == Test.Alpha);

	assert(FollowAlpha(-1.0, DefaultLerpSeconds) == 0.0);
	assert(FollowAlpha(0.0, 0.0) == 1.0);
	const double Half = FollowAlpha(0.5, DefaultLerpSeconds);
	const double Whole = FollowAlpha(1.0, DefaultLerpSeconds);
	assert(Half > 0.0 && Half < Whole && Whole < 1.0);
	assert(std::abs(Whole - (Half + (1.0 - Half) * Half)) < 1e-12);

	struct FOrbitCase { double Radius; double Height; double Degrees; double X; double Y; double Z; };
	const FOrbitCase Orbits[] = {
		{10.0, 5.0, 0.0, 10.0, 0.0, 5.0},
		{10.0, 5.0, 90.0, 0.0, 10.0, 5.0},
		{10.0, -2.0, 180.0, -10.0, 0.0, -2.0},
		{10.0, 0.0, -90.0, 0.0, -10.0, 0.0},
		{20.0, 8.0, 450.0, 0.0, 20.0, 8.0},
	};
	for (const auto& Test : Orbits)
	{
		const FOrbitOffset Offset = OrbitOffset(Test.Radius, Test.Height, Test.Degrees);
		assert(std::abs(Offset.X - Test.X) < 1e-9);
		assert(std::abs(Offset.Y - Test.Y) < 1e-9);
		assert(Offset.Z == Test.Z);
	}
}
