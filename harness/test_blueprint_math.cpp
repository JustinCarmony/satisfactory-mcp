#include "../Source/SatisfactoryMCP/Private/McpBlueprintMath.h"

#include <cassert>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>

static bool Near(double A, double B, double Eps = 1e-6)
{
	return std::fabs(A - B) <= Eps;
}

int main()
{
	using namespace McpBlueprintMath;

	// Blueprint name validation (table-driven)
	struct FNameCase { const char* Name; bool Valid; };
	const FNameCase Names[] = {
		{"smelter_row", true},
		{"Pasta-Cell-1", true},
		{"a", true},
		{"0_test", true},
		{"", false},
		{nullptr, false},
		{"-leading-dash", false},
		{"_leading_under", false},
		{"../escape", false},
		{"dir/name", false},
		{"dir\\name", false},
		{"has space", false},
		{"has.dot", false},
		{"c:drive", false},
	};
	for (const auto& Case : Names)
		assert(IsValidBlueprintName(Case.Name) == Case.Valid);

	const std::string MaxName(MaxNameLength, 'a');
	const std::string TooLong(MaxNameLength + 1, 'a');
	assert(IsValidBlueprintName(MaxName.c_str()));
	assert(!IsValidBlueprintName(TooLong.c_str()));

	// Quarter-turn yaw parsing (table-driven)
	struct FYawCase { double Deg; bool Valid; int ExpectedQ; };
	const FYawCase Yaws[] = {
		{0.0, true, 0},
		{90.0, true, 1},
		{180.0, true, 2},
		{270.0, true, 3},
		{360.0, true, 0},
		{-90.0, true, 3},
		{-180.0, true, 2},
		{-270.0, true, 1},
		{450.0, true, 1},
		{45.0, false, 0},
		{1.0, false, 0},
		{89.5, false, 0},
		{std::numeric_limits<double>::quiet_NaN(), false, 0},
		{std::numeric_limits<double>::infinity(), false, 0},
	};
	for (const auto& Case : Yaws)
	{
		int Q = -1;
		assert(ParseQuarterTurnYaw(Case.Deg, Q) == Case.Valid);
		if (Case.Valid) assert(Q == Case.ExpectedQ);
	}

	// Offset rotation (UE Z-up left-handed: +90 deg rotates +X -> +Y, +Y -> -X)
	struct FRotCase { double Dx, Dy, Dz; int Q; double Ex, Ey, Ez; };
	const FRotCase Rots[] = {
		{10, 2, 3, 0, 10, 2, 3},
		{10, 2, 3, 1, -2, 10, 3},
		{10, 2, 3, 2, -10, -2, 3},
		{10, 2, 3, 3, 2, -10, 3},
		{10, 2, 3, -1, 2, -10, 3},
		{10, 2, 3, 4, 10, 2, 3},
	};
	for (const auto& Case : Rots)
	{
		double Ox = 0, Oy = 0, Oz = 0;
		RotateOffset(Case.Dx, Case.Dy, Case.Dz, Case.Q, Ox, Oy, Oz);
		assert(Near(Ox, Case.Ex) && Near(Oy, Case.Ey) && Near(Oz, Case.Ez));
	}

	// Piece yaw rotation
	assert(Near(RotateYawDeg(0, 0), 0));
	assert(Near(RotateYawDeg(0, 1), 90));
	assert(Near(RotateYawDeg(90, 1), 180));
	assert(Near(RotateYawDeg(180, 1), -90));
	assert(Near(RotateYawDeg(-90, 1), 0));
	assert(Near(RotateYawDeg(45, 2), -135));

	// Safe build order ranks
	assert(PlacementOrderRank(EPieceKind::Foundation) < PlacementOrderRank(EPieceKind::Machine));
	assert(PlacementOrderRank(EPieceKind::Machine) < PlacementOrderRank(EPieceKind::Splitter));
	assert(PlacementOrderRank(EPieceKind::Splitter) < PlacementOrderRank(EPieceKind::Pole));
	assert(PlacementOrderRank(EPieceKind::Pole) < PlacementOrderRank(EPieceKind::Other));

	// Repeat validation (limits raised: 256 pieces/BP, 32 copies, 1024 total pieces)
	assert(ValidateRepeat(10, 1, 0, 0, 0));
	assert(ValidateRepeat(10, 3, 15, 0, 0));
	assert(!ValidateRepeat(10, 3, 0, 0, 0)); // zero step with count > 1
	assert(!ValidateRepeat(10, 0, 15, 0, 0));
	assert(!ValidateRepeat(10, MaxRepeatCount + 1, 15, 0, 0));
	assert(!ValidateRepeat(100, 11, 20, 0, 0)); // 1100 > 1024
	assert(ValidateRepeat(32, 32, 20, 0, 0)); // 1024 <= 1024
	assert(ValidateRepeat(256, 4, 20, 0, 0)); // 1024 <= 1024
	assert(!ValidateRepeat(257, 1, 0, 0, 0)); // > MaxBlueprintPieces
	assert(!ValidateRepeat(0, 1, 0, 0, 0));

	double Ox = 0, Oy = 0, Oz = 0;
	CopyOrigin(100, 200, 10, 2, 15, -5, 1, Ox, Oy, Oz);
	assert(Near(Ox, 130) && Near(Oy, 190) && Near(Oz, 12));

	// Cost multiplier
	assert(CostMultiplierForLength(0.0, 200.0) == 1);
	assert(CostMultiplierForLength(150.0, 200.0) == 1);
	assert(CostMultiplierForLength(200.0, 200.0) == 1);
	assert(CostMultiplierForLength(201.0, 200.0) == 2);
	assert(CostMultiplierForLength(1200.0, 200.0) == 6);
	assert(CostMultiplierForLength(10000.0, 10000.0) == 1);

	// Box overlap with inset (touching 8m foundations do not overlap; shifted 4m do)
	const FBox3 F0{0, 0, 0, 800, 800, 100};
	const FBox3 FAdjacent{800, 0, 0, 1600, 800, 100};
	const FBox3 FOverlap{400, 0, 0, 1200, 800, 100};
	assert(!BoxesOverlap(F0, FAdjacent, 15.0));
	assert(BoxesOverlap(F0, FOverlap, 15.0));
	assert(!BoxesOverlap(F0, F0, 500.0));

	// Foundation footprint coverage (table-driven, prevents undersized-foundation preview false positives)
	const FBox3 OneTile{-400, -400, 0, 400, 400, 200};
	const FBox3 TwoTiles[2] = {
		{-800, -400, 0, 0, 400, 200},
		{0, -400, 0, 800, 400, 200},
	};
	const FBox3 TwoTilesWithGap[2] = {
		{-1000, -400, 0, -200, 400, 200},
		{200, -400, 0, 1000, 400, 200},
	};
	struct FFootprintCase { const char* Label; FBox3 Piece; const FBox3* Found; size_t Count; bool Expected; };
	const FFootprintCase FootprintCases[] = {
		// 10m x 5m Industrial Storage Container centered on 1x 8m x 8m tile -> FAILS (corners hang off by 1m)
		{"10m container on 1 tile", {-500, -250, 200, 500, 250, 1000}, &OneTile, 1, false},
		// 10m x 5m container rotated 90 deg on 1 tile -> FAILS
		{"rotated 10m container on 1 tile", {-250, -500, 200, 250, 500, 1000}, &OneTile, 1, false},
		// 10m x 5m container centered across seam of 2x 8m tiles (16m x 8m) -> PASSES
		{"10m container across 2 tiles", {-500, -250, 200, 500, 250, 1000}, TwoTiles, 2, true},
		// 6m x 6m Smelter centered on 1x 8m tile -> PASSES
		{"6m smelter on 1 tile", {-300, -300, 200, 300, 300, 900}, &OneTile, 1, true},
		// Exact flush 8m x 8m footprint on 1x 8m tile -> PASSES (with 25cm edge inset)
		{"exact 8m piece on 1 tile", {-400, -400, 200, 400, 400, 900}, &OneTile, 1, true},
		// Piece bridging a 4m empty gap between two tiles -> FAILS (center/interior unsupported)
		{"piece spanning 4m gap", {-500, -250, 200, 500, 250, 900}, TwoTilesWithGap, 2, false},
		// Piece floating 5m above foundation -> FAILS (Z mismatch)
		{"floating piece Z mismatch", {-300, -300, 700, 300, 300, 1200}, &OneTile, 1, false},
		// Small 2m x 2m splitter centered on 1 tile -> PASSES
		{"small splitter on 1 tile", {-100, -100, 200, 100, 100, 400}, &OneTile, 1, true},
		// No foundations -> FAILS
		{"no foundations", {-100, -100, 200, 100, 100, 400}, nullptr, 0, false},
	};
	for (const auto& Case : FootprintCases)
	{
		assert(IsFootprintCoveredByFoundations(Case.Piece, Case.Found, Case.Count) == Case.Expected);
	}

	// Rotated (oriented) footprint coverage (table-driven)
	// Crucial case: a 45-degree rotated machine whose axis-aligned bounding box extends into an empty
	// quadrant, while its actual rotated corners stay inside adequate foundations.
	const FOrientedBox2D OneTileO{0, 0, 400, 400, 0.0, 0, 200};
	const FOrientedBox2D OneTile45{0, 0, 400, 400, 45.0, 0, 200};
	// 3-tile L-shape: (0,0), (800,0), (800,800) -> missing quadrant X in [-400,400], Y in [400,1200]
	const FOrientedBox2D LShape3[3] = {
		{0, 0, 400, 400, 0.0, 0, 200},
		{800, 0, 400, 400, 0.0, 0, 200},
		{800, 800, 400, 400, 0.0, 0, 200},
	};
	const FOrientedBox2D Grid2x2[4] = {
		{0, 0, 400, 400, 0.0, 0, 200},
		{800, 0, 400, 400, 0.0, 0, 200},
		{0, 800, 400, 400, 0.0, 0, 200},
		{800, 800, 400, 400, 0.0, 0, 200},
	};
	struct FOrientedFootprintCase { const char* Label; FOrientedBox2D Piece; const FOrientedBox2D* Found; size_t Count; bool Expected; };
	const FOrientedFootprintCase OrientedCases[] = {
		// 5m x 11m Mk2 container at 0 deg on 1 tile -> FAILS
		{"undersized 5x11m container on 1 tile", {0, 0, 250, 550, 0.0, 200, 1000}, &OneTileO, 1, false},
		// 5m x 5m piece rotated 45 deg on 1x 8m tile: corners at +-353cm <= 410cm -> PASSES
		{"5x5m piece @ 45 deg on 1 tile", {0, 0, 250, 250, 45.0, 200, 900}, &OneTileO, 1, true},
		// 6m x 6m piece rotated 45 deg on 1x 8m tile: rotated corners (inset 25cm) at 275*sqrt(2)=389cm <= 410cm -> PASSES
		// (note: un-inset AABB would be +-424cm, which fails on 1 tile; rotated check gets it right!)
		{"6x6m piece @ 45 deg on 1 tile", {0, 0, 300, 300, 45.0, 200, 900}, &OneTileO, 1, true},
		// 6m x 9m Smelter rotated 45 deg aligned along the diagonal of 3-tile L-shape (missing (-400..400, 400..1200)):
		// Centered at (650, 150) with HalfX=450, HalfY=250, Yaw=45: AABB top-left is (155, 645) (in missing tile!),
		// while all 4 rotated corners stay strictly inside LShape3!
		{"9x5m piece @ 45 deg on L-shape (AABB would fail, rotated passes)", {650, 150, 450, 250, 45.0, 200, 900}, LShape3, 3, true},
		// 6m x 9m Smelter rotated 45 deg on 2x2 deck -> PASSES
		{"6x9m smelter @ 45 deg on 2x2 deck", {400, 400, 300, 450, 45.0, 200, 900}, Grid2x2, 4, true},
		// 6m x 9m Smelter rotated 45 deg on 1 tile -> FAILS (corners at ~5.3m hang off 4m tile)
		{"6x9m smelter @ 45 deg on 1 tile", {0, 0, 300, 450, 45.0, 200, 900}, &OneTileO, 1, false},
		// 7m x 7m piece rotated 45 deg on a 45-deg rotated 8m x 8m foundation -> PASSES
		{"7x7m piece @ 45 deg on 45-deg rotated 8m tile", {0, 0, 350, 350, 45.0, 200, 900}, &OneTile45, 1, true},
		// 10m x 5m piece rotated 45 deg on a 45-deg rotated 8m x 8m foundation -> FAILS
		{"10x5m piece @ 45 deg on 45-deg rotated 8m tile", {0, 0, 500, 250, 45.0, 200, 900}, &OneTile45, 1, false},
	};
	for (const auto& Case : OrientedCases)
	{
		assert(IsOrientedFootprintCoveredByFoundations(Case.Piece, Case.Found, Case.Count) == Case.Expected);
	}

	// Oriented SAT overlap tests (two 45-deg pieces side-by-side without colliding vs colliding)
	const FOrientedBox2D DiagA{0, 0, 400, 200, 45.0, 0, 500};
	// Shifted perpendicular to 45 deg by 500cm: (-354, +354) -> separation = 500 > 200 + 200 = 400 -> NO overlap!
	// (Note: AABBs of both boxes would overlap strongly!)
	const FOrientedBox2D DiagSide{-354, 354, 400, 200, 45.0, 0, 500};
	const FOrientedBox2D DiagCollide{-150, 150, 400, 200, 45.0, 0, 500};
	assert(!OrientedBoxesOverlap(DiagA, DiagSide, 20.0));
	assert(OrientedBoxesOverlap(DiagA, DiagCollide, 20.0));
}
