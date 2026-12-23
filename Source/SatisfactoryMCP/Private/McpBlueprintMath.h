#pragma once

#include <cmath>
#include <cstddef>

// Engine-free helpers for the blueprint tools, unit-tested in harness/test_blueprint_math.cpp.
namespace McpBlueprintMath
{
	inline constexpr int MaxBlueprintPieces = 256;
	inline constexpr int MaxBlueprintLinks = 512;
	inline constexpr int MaxRepeatCount = 32;
	inline constexpr int MaxTotalPreviewPieces = 1024;
	inline constexpr double MaxCaptureRadiusM = 200.0;
	inline constexpr int MaxPreviewReasons = 32;
	inline constexpr int MaxNameLength = 64;

	// Safe filename-friendly blueprint name: starts with [A-Za-z0-9], then [A-Za-z0-9_-], 1..64 chars.
	inline bool IsValidBlueprintName(const char* Name)
	{
		if (!Name || !Name[0]) return false;
		auto IsAlnum = [](char C)
		{
			return (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9');
		};
		if (!IsAlnum(Name[0])) return false;
		int Len = 0;
		for (const char* P = Name; *P; ++P)
		{
			if (++Len > MaxNameLength) return false;
			const char C = *P;
			if (!IsAlnum(C) && C != '_' && C != '-') return false;
		}
		return Len >= 1;
	}

	// Normalize angle in degrees to (-180, 180].
	inline double NormalizeYawDeg(double YawDeg)
	{
		if (!std::isfinite(YawDeg)) return 0.0;
		double A = std::fmod(YawDeg, 360.0);
		if (A <= -180.0) A += 360.0;
		if (A > 180.0) A -= 360.0;
		if (std::fabs(A) < 1e-6) return 0.0;
		if (std::fabs(A + 180.0) < 1e-6) return 180.0;
		return A;
	}

	// Validate yaw is a multiple of 90 degrees (within 1e-3 deg). OutQuarterTurns is in {0, 1, 2, 3}.
	inline bool ParseQuarterTurnYaw(double YawDeg, int& OutQuarterTurns)
	{
		if (!std::isfinite(YawDeg)) return false;
		const double Turns = YawDeg / 90.0;
		const double Rounded = std::round(Turns);
		if (std::fabs(Turns - Rounded) > 1e-5) return false;
		int Q = static_cast<int>(static_cast<long long>(Rounded) % 4);
		if (Q < 0) Q += 4;
		OutQuarterTurns = Q;
		return true;
	}

	// Rotate a relative offset around +Z by QuarterTurns * 90 deg (UE left-handed Z-up: +X -> +Y at +90 deg).
	inline void RotateOffset(double Dx, double Dy, double Dz, int QuarterTurns, double& OutX, double& OutY, double& OutZ)
	{
		const int Q = ((QuarterTurns % 4) + 4) % 4;
		switch (Q)
		{
		case 0: OutX = Dx; OutY = Dy; break;
		case 1: OutX = -Dy; OutY = Dx; break;
		case 2: OutX = -Dx; OutY = -Dy; break;
		case 3: OutX = Dy; OutY = -Dx; break;
		}
		OutZ = Dz;
	}

	inline double RotateYawDeg(double PieceYawDeg, int QuarterTurns)
	{
		return NormalizeYawDeg(PieceYawDeg + static_cast<double>(((QuarterTurns % 4) + 4) % 4) * 90.0);
	}

	// Safe placement ordering rank: foundations first, then machines/storages, splitters/mergers, poles, other.
	enum class EPieceKind
	{
		Foundation = 0,
		Machine = 1,
		Storage = 2,
		Splitter = 3,
		Pole = 4,
		Other = 5,
	};

	constexpr int PlacementOrderRank(EPieceKind Kind)
	{
		switch (Kind)
		{
		case EPieceKind::Foundation: return 0;
		case EPieceKind::Machine: return 1;
		case EPieceKind::Storage: return 1;
		case EPieceKind::Splitter: return 2;
		case EPieceKind::Pole: return 3;
		case EPieceKind::Other: return 4;
		}
		return 4;
	}

	constexpr const char* PieceKindName(EPieceKind Kind)
	{
		switch (Kind)
		{
		case EPieceKind::Foundation: return "foundation";
		case EPieceKind::Machine: return "machine";
		case EPieceKind::Storage: return "storage";
		case EPieceKind::Splitter: return "splitter";
		case EPieceKind::Pole: return "pole";
		case EPieceKind::Other: return "other";
		}
		return "other";
	}

	// Validate repeat request: count in [1, MaxRepeatCount], finite step, total pieces <= MaxTotalPreviewPieces.
	// When count > 1, step must be non-zero so copies do not stack on top of each other.
	inline bool ValidateRepeat(int PieceCount, int RepeatCount, double StepX, double StepY, double StepZ)
	{
		if (PieceCount <= 0 || PieceCount > MaxBlueprintPieces) return false;
		if (RepeatCount < 1 || RepeatCount > MaxRepeatCount) return false;
		if (PieceCount * RepeatCount > MaxTotalPreviewPieces) return false;
		if (!std::isfinite(StepX) || !std::isfinite(StepY) || !std::isfinite(StepZ)) return false;
		if (RepeatCount > 1 && (StepX * StepX + StepY * StepY + StepZ * StepZ) < 1e-6) return false;
		return true;
	}

	inline void CopyOrigin(double AnchorX, double AnchorY, double AnchorZ, int CopyIndex,
		double StepX, double StepY, double StepZ, double& OutX, double& OutY, double& OutZ)
	{
		OutX = AnchorX + StepX * CopyIndex;
		OutY = AnchorY + StepY * CopyIndex;
		OutZ = AnchorZ + StepZ * CopyIndex;
	}

	// Native Satisfactory segment cost multiplier: ceil(length / lengthPerCost), minimum 1.
	inline int CostMultiplierForLength(double LengthCm, double LengthPerCostCm)
	{
		if (!(LengthCm > 0.0) || !(LengthPerCostCm > 0.0)) return 1;
		const int Mult = static_cast<int>(std::ceil((LengthCm - 1e-4) / LengthPerCostCm));
		return Mult > 1 ? Mult : 1;
	}

	// Axis-aligned bounding box overlap check with optional inset (positive inset shrinks boxes to allow touching).
	struct FBox3
	{
		double MinX, MinY, MinZ;
		double MaxX, MaxY, MaxZ;
	};

	// 2D yaw-oriented bounding box with vertical [MinZ, MaxZ] span (UE Z-up left-handed yaw in degrees).
	struct FOrientedBox2D
	{
		double CenterX, CenterY;
		double HalfX, HalfY;
		double YawDeg;
		double MinZ, MaxZ;
	};

	inline constexpr double Pi = 3.14159265358979323846;

	inline bool BoxesOverlap(const FBox3& A, const FBox3& B, double Inset = 0.0)
	{
		return (A.MinX + Inset < B.MaxX - Inset) && (A.MaxX - Inset > B.MinX + Inset)
			&& (A.MinY + Inset < B.MaxY - Inset) && (A.MaxY - Inset > B.MinY + Inset)
			&& (A.MinZ + Inset < B.MaxZ - Inset) && (A.MaxZ - Inset > B.MinZ + Inset);
	}

	// Separating Axis Theorem (SAT) overlap test for two yaw-oriented 3D boxes with vertical Z span.
	inline bool OrientedBoxesOverlap(const FOrientedBox2D& A, const FOrientedBox2D& B, double Inset = 0.0)
	{
		if (!(A.MinZ + Inset < B.MaxZ - Inset && A.MaxZ - Inset > B.MinZ + Inset)) return false;
		const double AHx = A.HalfX - Inset;
		const double AHy = A.HalfY - Inset;
		const double BHx = B.HalfX - Inset;
		const double BHy = B.HalfY - Inset;
		if (AHx <= 0.0 || AHy <= 0.0 || BHx <= 0.0 || BHy <= 0.0) return false;

		const double RadA = A.YawDeg * (Pi / 180.0);
		const double RadB = B.YawDeg * (Pi / 180.0);
		const double AxX = std::cos(RadA), AxY = std::sin(RadA);
		const double AyX = -AxY, AyY = AxX;
		const double BxX = std::cos(RadB), BxY = std::sin(RadB);
		const double ByX = -BxY, ByY = BxX;

		const double Dx = B.CenterX - A.CenterX;
		const double Dy = B.CenterY - A.CenterY;

		const double Axes[4][2] = {{AxX, AxY}, {AyX, AyY}, {BxX, BxY}, {ByX, ByY}};
		for (int i = 0; i < 4; ++i)
		{
			const double Nx = Axes[i][0];
			const double Ny = Axes[i][1];
			const double Dist = std::fabs(Dx * Nx + Dy * Ny);
			const double ProjA = AHx * std::fabs(AxX * Nx + AxY * Ny) + AHy * std::fabs(AyX * Nx + AyY * Ny);
			const double ProjB = BHx * std::fabs(BxX * Nx + BxY * Ny) + BHy * std::fabs(ByX * Nx + ByY * Ny);
			if (Dist >= ProjA + ProjB) return false;
		}
		return true;
	}

	// Check whether a single world XY point at SupportZ is supported by any yaw-oriented foundation box.
	inline bool PointCoveredByOrientedFoundations(double X, double Y, double SupportZ,
		const FOrientedBox2D* Foundations, size_t FoundationCount,
		double XYToleranceCm = 10.0, double ZBelowTolCm = 60.0, double ZAboveTolCm = 160.0)
	{
		if (!Foundations || FoundationCount == 0) return false;
		for (size_t i = 0; i < FoundationCount; ++i)
		{
			const FOrientedBox2D& F = Foundations[i];
			if (SupportZ < F.MinZ - ZBelowTolCm || SupportZ > F.MaxZ + ZAboveTolCm) continue;
			const double Dx = X - F.CenterX;
			const double Dy = Y - F.CenterY;
			const double Rad = F.YawDeg * (Pi / 180.0);
			const double C = std::cos(Rad);
			const double S = std::sin(Rad);
			// Inverse rotation into foundation's local frame.
			const double LocalX = Dx * C + Dy * S;
			const double LocalY = -Dx * S + Dy * C;
			if (std::fabs(LocalX) <= F.HalfX + XYToleranceCm
				&& std::fabs(LocalY) <= F.HalfY + XYToleranceCm)
			{
				return true;
			}
		}
		return false;
	}

	// Verify that a piece's ROTATED horizontal footprint (sampled across its rotated local corners,
	// edges, and interior grid) is covered by the union of blueprint foundation boxes.
	// Using the rotated footprint instead of an inflated AABB prevents false rejections for
	// diagonally rotated (e.g. 45-degree) pieces while still catching overhanging footprints.
	inline bool IsOrientedFootprintCoveredByFoundations(const FOrientedBox2D& Piece,
		const FOrientedBox2D* Foundations, size_t FoundationCount,
		double EdgeInsetCm = 25.0, double SampleStepCm = 200.0,
		double XYToleranceCm = 10.0, double ZBelowTolCm = 60.0, double ZAboveTolCm = 160.0)
	{
		if (!Foundations || FoundationCount == 0) return false;
		const double Hx = Piece.HalfX > EdgeInsetCm ? (Piece.HalfX - EdgeInsetCm) : 0.0;
		const double Hy = Piece.HalfY > EdgeInsetCm ? (Piece.HalfY - EdgeInsetCm) : 0.0;

		const int StepsX = (Hx > 0.0 && SampleStepCm > 0.0) ? static_cast<int>(std::ceil((2.0 * Hx) / SampleStepCm)) : 0;
		const int StepsY = (Hy > 0.0 && SampleStepCm > 0.0) ? static_cast<int>(std::ceil((2.0 * Hy) / SampleStepCm)) : 0;

		const double Rad = Piece.YawDeg * (Pi / 180.0);
		const double C = std::cos(Rad);
		const double S = std::sin(Rad);
		const double SupportZ = Piece.MinZ;

		for (int ix = 0; ix <= StepsX; ++ix)
		{
			const double Lx = (StepsX > 0) ? (-Hx + (2.0 * Hx) * static_cast<double>(ix) / static_cast<double>(StepsX)) : 0.0;
			for (int iy = 0; iy <= StepsY; ++iy)
			{
				const double Ly = (StepsY > 0) ? (-Hy + (2.0 * Hy) * static_cast<double>(iy) / static_cast<double>(StepsY)) : 0.0;
				const double Wx = Piece.CenterX + Lx * C - Ly * S;
				const double Wy = Piece.CenterY + Lx * S + Ly * C;
				if (!PointCoveredByOrientedFoundations(Wx, Wy, SupportZ, Foundations, FoundationCount, XYToleranceCm, ZBelowTolCm, ZAboveTolCm))
				{
					return false;
				}
			}
		}
		return true;
	}

	// Check whether a single XY point at SupportZ is supported by any axis-aligned foundation box.
	inline bool PointCoveredByFoundations(double X, double Y, double SupportZ,
		const FBox3* Foundations, size_t FoundationCount,
		double XYToleranceCm = 10.0, double ZBelowTolCm = 60.0, double ZAboveTolCm = 160.0)
	{
		if (!Foundations || FoundationCount == 0) return false;
		for (size_t i = 0; i < FoundationCount; ++i)
		{
			const FBox3& F = Foundations[i];
			if (X >= F.MinX - XYToleranceCm && X <= F.MaxX + XYToleranceCm
				&& Y >= F.MinY - XYToleranceCm && Y <= F.MaxY + XYToleranceCm
				&& SupportZ >= F.MinZ - ZBelowTolCm && SupportZ <= F.MaxZ + ZAboveTolCm)
			{
				return true;
			}
		}
		return false;
	}

	// Axis-aligned wrapper kept for existing callers/tests.
	inline bool IsFootprintCoveredByFoundations(const FBox3& PieceBox,
		const FBox3* Foundations, size_t FoundationCount,
		double EdgeInsetCm = 25.0, double SampleStepCm = 200.0,
		double XYToleranceCm = 10.0, double ZBelowTolCm = 60.0, double ZAboveTolCm = 160.0)
	{
		if (!Foundations || FoundationCount == 0) return false;
		double X0 = PieceBox.MinX + EdgeInsetCm;
		double X1 = PieceBox.MaxX - EdgeInsetCm;
		if (X0 > X1) { X0 = X1 = 0.5 * (PieceBox.MinX + PieceBox.MaxX); }
		double Y0 = PieceBox.MinY + EdgeInsetCm;
		double Y1 = PieceBox.MaxY - EdgeInsetCm;
		if (Y0 > Y1) { Y0 = Y1 = 0.5 * (PieceBox.MinY + PieceBox.MaxY); }

		const int StepsX = (X1 > X0 && SampleStepCm > 0.0) ? static_cast<int>(std::ceil((X1 - X0) / SampleStepCm)) : 0;
		const int StepsY = (Y1 > Y0 && SampleStepCm > 0.0) ? static_cast<int>(std::ceil((Y1 - Y0) / SampleStepCm)) : 0;
		const double SupportZ = PieceBox.MinZ;

		for (int ix = 0; ix <= StepsX; ++ix)
		{
			const double X = (StepsX > 0) ? (X0 + (X1 - X0) * static_cast<double>(ix) / static_cast<double>(StepsX)) : X0;
			for (int iy = 0; iy <= StepsY; ++iy)
			{
				const double Y = (StepsY > 0) ? (Y0 + (Y1 - Y0) * static_cast<double>(iy) / static_cast<double>(StepsY)) : Y0;
				if (!PointCoveredByFoundations(X, Y, SupportZ, Foundations, FoundationCount, XYToleranceCm, ZBelowTolCm, ZAboveTolCm))
				{
					return false;
				}
			}
		}
		return true;
	}
}
