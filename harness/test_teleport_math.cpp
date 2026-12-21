#include "../Source/SatisfactoryMCP/Private/McpTeleportMath.h"

#include <cassert>
#include <cmath>
#include <string>

int main()
{
	using namespace McpTeleportMath;

	// 1. Worker rings always exceed the 3.0 m minimum separation.
	const auto WorkerRings = WorkerRingsCm();
	assert(!WorkerRings.empty());
	for (double R : WorkerRings)
		assert(R >= SafeMinWorkerDistanceCm && R >= MinWorkerDistanceCm);

	// 2. Ring offsets match expected count, symmetric angle sweep, and exact radii.
	const auto Offsets = GenerateRingOffsets({350.0, 600.0}, 90.0, 16);
	assert(Offsets.size() == 32);
	assert(std::fabs(Offsets[0].Dx - 0.0) < 1e-6);
	assert(std::fabs(Offsets[0].Dy - 350.0) < 1e-6);
	assert(std::fabs(Offsets[0].AngleOffsetDeg - 0.0) < 1e-6);
	assert(std::fabs(Offsets[1].AngleOffsetDeg - 22.5) < 1e-6);
	assert(std::fabs(Offsets[2].AngleOffsetDeg + 22.5) < 1e-6);
	for (const auto& Off : Offsets)
	{
		const double Len = std::hypot(Off.Dx, Off.Dy);
		assert(std::fabs(Len - Off.RadiusCm) < 1e-6);
	}

	// 3. HUB rings stay strictly increasing and outside min extent.
	const auto HubRings = HubRingsCm(700.0, 1300.0);
	assert(HubRings.size() >= 5);
	assert(HubRings[0] >= 900.0);
	for (size_t i = 1; i < HubRings.size(); ++i)
		assert(HubRings[i] > HubRings[i - 1]);

	// 4. Minimum distance checks (table-driven).
	struct FDistCase { FVec3 A; FVec3 B; double MinCm; bool Expected; };
	const FDistCase DistCases[] = {
		{{0, 0, 0}, {300, 0, 0}, 300.0, true},
		{{0, 0, 0}, {299.9, 0, 0}, 300.0, false},
		{{0, 0, 0}, {250, 250, 0}, 310.0, true},   // ~353.6 cm
		{{0, 0, 0}, {100, 100, 500}, 300.0, false}, // horizontal < 300 cm even if vertical differs
	};
	for (const auto& C : DistCases)
		assert(IsFarEnoughFromTarget(C.A, C.B, C.MinCm) == C.Expected);

	// 5. Facing rotation points accurately at the target and clamps steep pitch.
	struct FFacingCase { FVec3 From; FVec3 To; double ExpectYaw; double ExpectPitch; };
	const FFacingCase FacingCases[] = {
		{{0, 0, 100}, {400, 0, 100}, 0.0, 0.0},
		{{0, 0, 100}, {0, 400, 100}, 90.0, 0.0},
		{{0, 0, 100}, {-400, 0, 100}, 180.0, 0.0},
		{{0, 0, 100}, {0, -400, 100}, -90.0, 0.0},
		{{0, 0, 100}, {400, 0, 500}, 0.0, 45.0},
		{{0, 0, 100}, {100, 0, 900}, 0.0, 45.0},   // clamped
		{{0, 0, 900}, {100, 0, 100}, 0.0, -45.0},  // clamped
	};
	for (const auto& C : FacingCases)
	{
		const FRot2 Rot = FacingRotation(C.From, C.To);
		assert(std::fabs(Rot.YawDeg - C.ExpectYaw) < 1e-4);
		assert(std::fabs(Rot.PitchDeg - C.ExpectPitch) < 1e-4);
	}

	// 6. Distance formatting (table-driven).
	struct FFormatCase { double Cm; const char* Expected; };
	const FFormatCase FormatCases[] = {
		{-10.0, "0 m"},
		{0.0, "0 m"},
		{349.0, "3 m"},
		{351.0, "4 m"},
		{99900.0, "999 m"},
		{99960.0, "1.0 km"},
		{100000.0, "1.0 km"},
		{144000.0, "1.4 km"},
		{146000.0, "1.5 km"},
		{234000.0, "2.3 km"},
	};
	for (const auto& C : FormatCases)
		assert(FormatDistanceMeters(C.Cm) == C.Expected);

	// 7. HUB target name matching (table-driven).
	struct FHubNameCase { const char* Name; bool Expected; };
	const FHubNameCase HubCases[] = {
		{"HUB", true},
		{"hub", true},
		{"Hub", true},
		{"  hUb \t", true},
		{"HUB1", false},
		{"MyHub", false},
		{"", false},
		{"Iron", false},
	};
	for (const auto& C : HubCases)
		assert(IsHubTargetName(C.Name) == C.Expected);

	return 0;
}
