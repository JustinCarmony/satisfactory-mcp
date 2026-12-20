#include "McpToolsInternal.h"

#include "Buildables/FGBuildablePortal.h"
#include "Buildables/FGBuildablePortalSatellite.h"
#include "Engine/World.h"
#include "EngineUtils.h"

namespace McpPortals
{
	bool ParsePoint(const TSharedPtr<FJsonObject>& Args, const FString& Prefix, FVector& At)
	{
		return Args->TryGetNumberField(Prefix + TEXT("x"), At.X) &&
			Args->TryGetNumberField(Prefix + TEXT("y"), At.Y) &&
			Args->TryGetNumberField(Prefix + TEXT("z"), At.Z) && !At.ContainsNaN();
	}

	template <class PortalType>
	PortalType* Find(UWorld* World, const FVector& At)
	{
		PortalType* Found = nullptr;
		double Closest = FMath::Square(400.0);
		for (TActorIterator<PortalType> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double Distance = FVector::DistSquared(At * 100.0, It->GetActorLocation());
			if (Distance >= Closest) continue;
			Closest = Distance;
			Found = *It;
		}
		return Found;
	}
}

FMcpToolResult ToolLinkPortals(const TSharedPtr<FJsonObject>& Args)
{
	FVector MainLocation, SatelliteLocation;
	if (!McpPortals::ParsePoint(Args, TEXT("main_"), MainLocation) ||
		!McpPortals::ParsePoint(Args, TEXT("satellite_"), SatelliteLocation))
	{
		return {true, TEXT("{\"error\":\"main and satellite coordinates are required\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"a Main Portal and Satellite Portal must be within four meters of their coordinates\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		AFGBuildablePortal* Main = McpPortals::Find<AFGBuildablePortal>(World, MainLocation);
		AFGBuildablePortalSatellite* Satellite = McpPortals::Find<AFGBuildablePortalSatellite>(World, SatelliteLocation);
		if (!Main || !Satellite) return;

		const UObject* MainPeer = McpInternal::ReflectObjectField(Main, TEXT("mLinkedPortal"));
		const UObject* SatellitePeer = McpInternal::ReflectObjectField(Satellite, TEXT("mLinkedPortal"));
		const bool bAlreadyLinked = MainPeer == Satellite && SatellitePeer == Main;
		if (!bAlreadyLinked)
		{
			if (MainPeer || SatellitePeer)
			{
				Result = {true, TEXT("{\"error\":\"a selected portal already has a different link\"}")};
				return;
			}
			TArray<FFGPortalLinkCandidate> Candidates;
			Main->PopulatePortalLinkCandidates(Candidates);
			const FFGPortalLinkCandidate* Candidate = Candidates.FindByPredicate([&](const FFGPortalLinkCandidate& Entry)
			{
				return Entry.Portal == Satellite;
			});
			if (!Candidate || Candidate->State != EFGPortalLinkCandidateState::Available)
			{
				TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
				Reply->SetStringField(TEXT("error"), TEXT("the game reports that the satellite cannot be linked"));
				Reply->SetNumberField(TEXT("candidateState"), Candidate ? static_cast<int32>(Candidate->State) : INDEX_NONE);
				Result = {true, McpInternal::FinishJson(Reply)};
				return;
			}
			Main->MakeLinkToPortal(Satellite);
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("main"), Main->GetPathName());
		Reply->SetStringField(TEXT("satellite"), Satellite->GetPathName());
		Reply->SetBoolField(TEXT("alreadyLinked"), bAlreadyLinked);
		Reply->SetBoolField(TEXT("linked"),
			McpInternal::ReflectObjectField(Main, TEXT("mLinkedPortal")) == Satellite &&
			McpInternal::ReflectObjectField(Satellite, TEXT("mLinkedPortal")) == Main);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
