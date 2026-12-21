#pragma once

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace McpTeleportMath
{
	struct FVec3
	{
		double X = 0.0;
		double Y = 0.0;
		double Z = 0.0;
	};

	struct FRot2
	{
		double YawDeg = 0.0;
		double PitchDeg = 0.0;
	};

	struct FCandidateOffset
	{
		double Dx = 0.0;
		double Dy = 0.0;
		double RadiusCm = 0.0;
		double AngleOffsetDeg = 0.0;
	};

	constexpr double MinWorkerDistanceCm = 300.0;
	constexpr double SafeMinWorkerDistanceCm = 310.0;
	constexpr double OtherWorkerClearanceCm = 120.0;
	constexpr double MaxFacingPitchDeg = 45.0;
	constexpr double Pi = 3.14159265358979323846;

	inline std::vector<FCandidateOffset> GenerateRingOffsets(
		const std::vector<double>& RadiiCm,
		double PreferredYawDeg,
		int DirectionsPerRing = 16)
	{
		std::vector<FCandidateOffset> Out;
		if (DirectionsPerRing <= 0) return Out;
		const double StepDeg = 360.0 / static_cast<double>(DirectionsPerRing);

		std::vector<double> AngleOffsets;
		AngleOffsets.reserve(DirectionsPerRing);
		AngleOffsets.push_back(0.0);
		for (int i = 1; i * 2 < DirectionsPerRing; ++i)
		{
			AngleOffsets.push_back(i * StepDeg);
			AngleOffsets.push_back(-i * StepDeg);
		}
		if (DirectionsPerRing % 2 == 0)
		{
			AngleOffsets.push_back(180.0);
		}

		for (double Radius : RadiiCm)
		{
			if (Radius <= 0.0) continue;
			for (double OffsetDeg : AngleOffsets)
			{
				const double Rad = (PreferredYawDeg + OffsetDeg) * (Pi / 180.0);
				Out.push_back({std::cos(Rad) * Radius, std::sin(Rad) * Radius, Radius, OffsetDeg});
			}
		}
		return Out;
	}

	inline std::vector<double> WorkerRingsCm()
	{
		return {350.0, 450.0, 600.0, 800.0, 1050.0, 1350.0};
	}

	inline std::vector<double> HubRingsCm(double MinHalfExtentCm, double MaxHalfExtentCm)
	{
		const double Near = std::fmax(550.0, std::fmin(MinHalfExtentCm, 1800.0));
		const double Far = std::fmax(Near + 250.0, std::fmin(MaxHalfExtentCm, 2400.0));
		return {
			Near + 250.0,
			Near + 500.0,
			Far + 250.0,
			Far + 550.0,
			Far + 900.0,
			Far + 1300.0,
			Far + 1800.0
		};
	}

	inline double Distance2DCm(const FVec3& A, const FVec3& B)
	{
		const double Dx = A.X - B.X;
		const double Dy = A.Y - B.Y;
		return std::sqrt(Dx * Dx + Dy * Dy);
	}

	inline double Distance3DCm(const FVec3& A, const FVec3& B)
	{
		const double Dx = A.X - B.X;
		const double Dy = A.Y - B.Y;
		const double Dz = A.Z - B.Z;
		return std::sqrt(Dx * Dx + Dy * Dy + Dz * Dz);
	}

	inline bool IsFarEnoughFromTarget(const FVec3& Candidate, const FVec3& Target, double MinDistanceCm)
	{
		return Distance2DCm(Candidate, Target) >= MinDistanceCm;
	}

	inline FRot2 FacingRotation(const FVec3& FromEyes, const FVec3& TargetPoint)
	{
		const double Dx = TargetPoint.X - FromEyes.X;
		const double Dy = TargetPoint.Y - FromEyes.Y;
		const double Dz = TargetPoint.Z - FromEyes.Z;
		const double Horiz = std::sqrt(Dx * Dx + Dy * Dy);
		const double YawDeg = (Horiz > 1e-6) ? (std::atan2(Dy, Dx) * (180.0 / Pi)) : 0.0;
		double PitchDeg = (Horiz > 1e-6 || std::fabs(Dz) > 1e-6)
			? (std::atan2(Dz, Horiz) * (180.0 / Pi)) : 0.0;
		if (PitchDeg > MaxFacingPitchDeg) PitchDeg = MaxFacingPitchDeg;
		if (PitchDeg < -MaxFacingPitchDeg) PitchDeg = -MaxFacingPitchDeg;
		return {YawDeg, PitchDeg};
	}

	inline std::string FormatDistanceMeters(double DistanceCm)
	{
		if (!std::isfinite(DistanceCm) || DistanceCm < 0.0) return "0 m";
		const double Meters = DistanceCm / 100.0;
		const long long RoundedMeters = std::llround(Meters);
		char Buf[32];
		if (RoundedMeters >= 1000)
		{
			std::snprintf(Buf, sizeof(Buf), "%.1f km", Meters / 1000.0);
		}
		else
		{
			std::snprintf(Buf, sizeof(Buf), "%lld m", RoundedMeters);
		}
		return std::string(Buf);
	}

	inline bool IsHubTargetName(const std::string& Name)
	{
		size_t Start = 0;
		while (Start < Name.size() && (Name[Start] == ' ' || Name[Start] == '\t')) ++Start;
		size_t End = Name.size();
		while (End > Start && (Name[End - 1] == ' ' || Name[End - 1] == '\t')) --End;
		if (End - Start != 3) return false;
		auto Lower = [](char C) -> char { return (C >= 'A' && C <= 'Z') ? static_cast<char>(C - 'A' + 'a') : C; };
		return Lower(Name[Start]) == 'h' && Lower(Name[Start + 1]) == 'u' && Lower(Name[Start + 2]) == 'b';
	}
}
