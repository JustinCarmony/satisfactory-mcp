#pragma once

// Engine-free helpers for the logistics tools, unit-tested in harness/test_logistics_math.cpp.
namespace McpLogisticsMath
{
	inline constexpr int MaxGroundPoints = 100;
	inline constexpr int MaxBeltPoints = 8;
	inline constexpr int MaxRoutePoints = 10;

	// Number of points a grid sample produces, or -1 when the request is invalid or exceeds Max.
	// Both corners are inclusive; Step must be positive.
	constexpr int GridPointCount(double X0, double Y0, double X1, double Y1, double Step, int Max = MaxGroundPoints)
	{
		if (!(Step > 0.0) || Max <= 0) return -1;
		const double SpanX = X1 >= X0 ? X1 - X0 : X0 - X1;
		const double SpanY = Y1 >= Y0 ? Y1 - Y0 : Y0 - Y1;
		if (SpanX / Step > Max || SpanY / Step > Max) return -1;
		const int Nx = static_cast<int>(SpanX / Step + 1e-9) + 1;
		const int Ny = static_cast<int>(SpanY / Step + 1e-9) + 1;
		return Nx * Ny <= Max ? Nx * Ny : -1;
	}

	// Calls Emit(x, y) for each grid point, row by row from (X0, Y0) toward (X1, Y1).
	template <typename F>
	int ForEachGridPoint(double X0, double Y0, double X1, double Y1, double Step, int Max, F&& Emit)
	{
		const int Count = GridPointCount(X0, Y0, X1, Y1, Step, Max);
		if (Count < 0) return Count;
		const double Dx = X1 >= X0 ? Step : -Step;
		const double Dy = Y1 >= Y0 ? Step : -Step;
		const double SpanX = X1 >= X0 ? X1 - X0 : X0 - X1;
		const double SpanY = Y1 >= Y0 ? Y1 - Y0 : Y0 - Y1;
		const int Nx = static_cast<int>(SpanX / Step + 1e-9) + 1;
		const int Ny = static_cast<int>(SpanY / Step + 1e-9) + 1;
		for (int Row = 0; Row < Ny; ++Row)
			for (int Col = 0; Col < Nx; ++Col)
				Emit(X0 + Dx * Col, Y0 + Dy * Row);
		return Count;
	}

	// Belt state from two samples taken a short time apart.
	//   empty: no items. unconnected_outlet: items but nothing downstream.
	//   moving: items changed between samples. stalled: items present and unchanged.
	enum class EBeltState { Empty, Moving, Stalled, UnconnectedOutlet };

	constexpr EBeltState ClassifyBelt(int Items, bool bOutletConnected, bool bChangedBetweenSamples)
	{
		if (Items <= 0) return EBeltState::Empty;
		if (!bOutletConnected) return EBeltState::UnconnectedOutlet;
		return bChangedBetweenSamples ? EBeltState::Moving : EBeltState::Stalled;
	}

	constexpr const char* BeltStateName(EBeltState State)
	{
		switch (State)
		{
		case EBeltState::Empty: return "empty";
		case EBeltState::Moving: return "moving";
		case EBeltState::Stalled: return "stalled";
		case EBeltState::UnconnectedOutlet: return "unconnected_outlet";
		}
		return "unknown";
	}

	// Belt tier from a class name such as Build_ConveyorBeltMk3_C or Build_ConveyorLiftMk6_C; 0 when unknown.
	inline int TierFromClassName(const char* Name)
	{
		for (const char* P = Name; P && P[0] && P[1]; ++P)
		{
			if (P[0] == 'M' && P[1] == 'k' && P[2] >= '1' && P[2] <= '9') return P[2] - '0';
		}
		return 0;
	}

	// Which route spans may start or end loose. Only intermediate waypoints are loose;
	// the first start and the last end must snap unless the caller allows a loose final end.
	struct FSpanEnds
	{
		bool bLooseStart;
		bool bLooseEnd;
	};

	constexpr FSpanEnds RouteSpanEnds(int Span, int SpanCount, bool bAllowLooseFinalEnd)
	{
		return {Span > 0, Span < SpanCount - 1 || bAllowLooseFinalEnd};
	}
}
