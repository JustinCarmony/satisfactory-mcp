#include "McpToolsInternal.h"
#include "McpHypertubePorts.h"
#include "FGRecipeManager.h"

#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildablePipeHyper.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SplineComponent.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGFluidIntegrantInterface.h"
#include "FGPipeConnectionComponent.h"
#include "FGPipeConnectionComponentHyper.h"
#include "FGRecipe.h"
#include "FGWaterVolume.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGPipelineHologram.h"
#include "Hologram/FGPipePartHologram.h"
#include "UObject/UnrealType.h"

namespace McpPipes
{
	bool ReadPoint(const TSharedPtr<FJsonObject>& Args, const TCHAR* Prefix, FVector& Point)
	{
		return Args->TryGetNumberField(FString(Prefix) + TEXT("x"), Point.X)
			&& Args->TryGetNumberField(FString(Prefix) + TEXT("y"), Point.Y)
			&& Args->TryGetNumberField(FString(Prefix) + TEXT("z"), Point.Z)
			&& !Point.ContainsNaN();
	}

	using McpHypertubePorts::EPortKind;

	EPortKind HyperPortKind(const UFGPipeConnectionComponentBase* Port)
	{
		const FString Class = Port->GetOwner()->GetClass()->GetName();
		const bool bHyperSupport = Class.StartsWith(TEXT("Build_PipeHyperSupport"))
			|| Class.StartsWith(TEXT("Build_HyperTubeWallSupport"));
		return McpHypertubePorts::PortKind(Port->IsA<UFGPipeConnectionComponentHyper>(), bHyperSupport,
			Port->GetPipeConnectionType() == EPipeConnectionType::PCT_SNAP_ONLY);
	}

	UFGPipeConnectionComponentBase* FindHyperPort(UWorld* World, const FVector& At, double RadiusCm,
		const FString& ActorName = FString())
	{
		TArray<UFGPipeConnectionComponentBase*> NearbyPorts;
		UFGPipeConnectionComponentBase* Best = nullptr;
		double BestDist = FMath::Square(RadiusCm);
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			TInlineComponentArray<UFGPipeConnectionComponentBase*> Ports(*It);
			for (UFGPipeConnectionComponentBase* Port : Ports)
			{
				if (!IsValid(Port) || Port->IsSnappingToDisallowed() || HyperPortKind(Port) == EPortKind::Other) continue;
				const double Dist = FVector::DistSquared(At, Port->GetConnectorLocation());
				if (Dist > FMath::Square(RadiusCm + 5.0)) continue;
				NearbyPorts.Add(Port);
				if (!ActorName.IsEmpty() && It->GetName() != ActorName) continue;
				if (Dist > BestDist) continue;
				if (Best && Dist == BestDist && Port->GetPathName().Compare(Best->GetPathName()) >= 0) continue;
				Best = Port;
				BestDist = Dist;
			}
		}
		if (!Best || HyperPortKind(Best) != EPortKind::Support) return Best;

		// A support is snap-only. When a tube already ends here, continue from its
		// travel connector, even when the caller identified the support by name.
		UFGPipeConnectionComponentBase* TubeEnd = nullptr;
		double TubeDist = 0.0;
		for (UFGPipeConnectionComponentBase* Port : NearbyPorts)
		{
			if (!Port->GetOwner()->IsA<AFGBuildablePipeHyper>() || HyperPortKind(Port) != EPortKind::Travel) continue;
			const double Dist = FVector::DistSquared(Best->GetConnectorLocation(), Port->GetConnectorLocation());
			if (!McpHypertubePorts::IsSameSocket(Dist)) continue;
			if (TubeEnd && (Dist > TubeDist || (Dist == TubeDist && Port->GetPathName().Compare(TubeEnd->GetPathName()) >= 0))) continue;
			TubeEnd = Port;
			TubeDist = Dist;
		}
		return TubeEnd ? TubeEnd : Best;
	}

	FHitResult HyperPortHit(UFGPipeConnectionComponentBase* Port)
	{
		FHitResult Hit = McpInternal::MakePointHit(Port->GetConnectorLocation(), Port->GetOwner(), Port->GetConnectorNormal());
		// Carry real geometry when available. The snap still uses the socket's location and normal.
		Hit.Component = Port->GetOwner()->FindComponentByClass<UPrimitiveComponent>();
		return Hit;
	}

	bool MatchesEndpoint(UFGPipeConnectionComponentBase* Selected, UFGPipeConnectionComponentBase* Built)
	{
		if (!IsValid(Built)) return false;
		if (HyperPortKind(Selected) == EPortKind::Support)
		{
			return McpHypertubePorts::IsSameSocket(FVector::DistSquared(
				Selected->GetConnectorLocation(), Built->GetConnectorLocation()));
		}
		return Selected->GetConnection() == Built && Built->GetConnection() == Selected;
	}

	EPipeConnectionType PipeType(UFGPipeConnectionComponent* Port)
	{
		return static_cast<EPipeConnectionType>(McpInternal::ReflectByteField(Port, TEXT("mPipeConnectionType")));
	}

	UFGPipeConnectionComponent* FindPort(UWorld* World, const FVector& At, double RadiusCm, bool bSupply)
	{
		UFGPipeConnectionComponent* Best = nullptr;
		double BestDist = FMath::Square(RadiusCm);
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			TInlineComponentArray<UFGPipeConnectionComponent*> Ports(*It);
			for (UFGPipeConnectionComponent* Port : Ports)
			{
				if (!IsValid(Port)) continue;
				const EPipeConnectionType Type = PipeType(Port);
				if (Type != EPipeConnectionType::PCT_ANY
					&& Type != (bSupply ? EPipeConnectionType::PCT_PRODUCER : EPipeConnectionType::PCT_CONSUMER)) continue;
				const double Dist = FVector::DistSquared(Port->GetConnectorLocation(), At);
				if (Dist > BestDist || (Best && Dist == BestDist)) continue;
				Best = Port;
				BestDist = Dist;
			}
		}
		return Best;
	}

	TSharedRef<FJsonObject> DescribePort(UFGPipeConnectionComponent* Port)
	{
		const FVector At = Port->GetConnectorLocation() / 100.0;
		const EPipeConnectionType Type = PipeType(Port);
		TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
		Row->SetStringField(TEXT("name"), Port->GetName());
		Row->SetStringField(TEXT("type"), Type == EPipeConnectionType::PCT_PRODUCER ? TEXT("out")
			: Type == EPipeConnectionType::PCT_CONSUMER ? TEXT("in")
			: Type == EPipeConnectionType::PCT_SNAP_ONLY ? TEXT("snap_only") : TEXT("any"));
		Row->SetBoolField(TEXT("connected"), Port->IsConnected());
		Row->SetNumberField(TEXT("x"), At.X);
		Row->SetNumberField(TEXT("y"), At.Y);
		Row->SetNumberField(TEXT("z"), At.Z);
		Row->SetNumberField(TEXT("networkId"), McpInternal::ReflectIntField(Port, TEXT("mPipeNetworkID"), INDEX_NONE));
		if (const TSubclassOf<UFGItemDescriptor> Fluid = Port->GetFluidDescriptor())
		{
			Row->SetStringField(TEXT("fluid"), McpInternal::ItemName(Fluid));
		}
		if (const UFGPipeConnectionComponent* Other = Port->GetPipeConnection(); Other && Other->GetOwner())
		{
			Row->SetStringField(TEXT("connectedClass"), Other->GetOwner()->GetClass()->GetName());
		}
		return Row;
	}
}

AFGWaterVolume* McpInternal::FindWaterVolume(UWorld* World, const FVector& At)
{
	AFGWaterVolume* Best = nullptr;
	double BestDist = TNumericLimits<double>::Max();
	for (TActorIterator<AFGWaterVolume> It(World); It; ++It)
	{
		AFGWaterVolume* Water = *It;
		if (!IsValid(Water) || !Water->CanPlaceResourceExtractor()) continue;
		const FBox Bounds = Water->GetComponentsBoundingBox(true);
		if (!Bounds.IsInsideXY(At)) continue;
		const FVector Interior(At.X, At.Y, Bounds.GetCenter().Z);
		if (!Water->EncompassesPoint(Interior)) continue;
		const double Delta = FMath::Abs(Water->GetPlacementLocation(Interior).Z - At.Z);
		if (Delta < BestDist)
		{
			BestDist = Delta;
			Best = Water;
		}
	}
	return Best;
}

FMcpToolResult ToolGetWaterSites(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	if (!McpPipes::ReadPoint(Args, TEXT("near_"), At))
	{
		return {true, TEXT("{\"error\":\"near_x,near_y,near_z required\"}")};
	}
	int32 Limit = 20;
	Args->TryGetNumberField(TEXT("limit"), Limit);
	Limit = FMath::Clamp(Limit, 1, 100);
	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		struct FWaterSite
		{
			FVector Surface;
			FBox Bounds;
			double DistanceSq;
		};
		TArray<FWaterSite> Sites;
		for (TActorIterator<AFGWaterVolume> It(World); It; ++It)
		{
			AFGWaterVolume* Water = *It;
			if (!IsValid(Water) || !Water->CanPlaceResourceExtractor()) continue;
			const FBox Bounds = Water->GetComponentsBoundingBox(true);
			const FVector Center = Bounds.GetCenter();
			const FVector Extent = Bounds.GetExtent();
			const double MarginX = FMath::Min(1000.0, Extent.X * 0.5);
			const double MarginY = FMath::Min(1000.0, Extent.Y * 0.5);
			const FVector Closest(
				FMath::Clamp(At.X * 100.0, Bounds.Min.X + MarginX, Bounds.Max.X - MarginX),
				FMath::Clamp(At.Y * 100.0, Bounds.Min.Y + MarginY, Bounds.Max.Y - MarginY), Center.Z);
			for (double Blend : {0.0, 0.25, 0.5, 1.0})
			{
				const FVector Sample = FMath::Lerp(Closest, Center, Blend);
				if (!Water->EncompassesPoint(Sample)) continue;
				const FVector Surface = Water->GetPlacementLocation(Sample) / 100.0;
				Sites.Add({Surface, Bounds, FVector::DistSquared2D(At, Surface)});
				break;
			}
		}
		Sites.Sort([](const FWaterSite& A, const FWaterSite& B) { return A.DistanceSq < B.DistanceSq; });
		TArray<TSharedPtr<FJsonValue>> Out;
		for (int32 i = 0; i < FMath::Min(Limit, Sites.Num()); ++i)
		{
			const FWaterSite& Site = Sites[i];
			TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			Row->SetNumberField(TEXT("x"), Site.Surface.X);
			Row->SetNumberField(TEXT("y"), Site.Surface.Y);
			Row->SetNumberField(TEXT("z"), Site.Surface.Z);
			Row->SetNumberField(TEXT("distance_m"), FMath::Sqrt(Site.DistanceSq));
			Row->SetNumberField(TEXT("min_x"), Site.Bounds.Min.X / 100.0);
			Row->SetNumberField(TEXT("max_x"), Site.Bounds.Max.X / 100.0);
			Row->SetNumberField(TEXT("min_y"), Site.Bounds.Min.Y / 100.0);
			Row->SetNumberField(TEXT("max_y"), Site.Bounds.Max.Y / 100.0);
			Out.Add(MakeShared<FJsonValueObject>(Row));
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetArrayField(TEXT("sites"), Out);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolGetPipeStatus(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	if (!McpPipes::ReadPoint(Args, TEXT("near_"), At))
	{
		return {true, TEXT("{\"error\":\"near_x,near_y,near_z required\"}")};
	}
	double Radius = 60.0;
	Args->TryGetNumberField(TEXT("radius_m"), Radius);
	if (!FMath::IsFinite(Radius) || Radius <= 0.0) return {true, TEXT("{\"error\":\"radius_m must be positive\"}")};
	int32 Limit = 30;
	Args->TryGetNumberField(TEXT("limit"), Limit);
	Limit = FMath::Clamp(Limit, 1, 100);
	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		TArray<TSharedPtr<FJsonValue>> Actors;
		for (TActorIterator<AFGBuildable> It(World); It && Actors.Num() < Limit; ++It)
		{
			AFGBuildable* Actor = *It;
			if (!IsValid(Actor) || FVector::DistSquared(Actor->GetActorLocation(), At * 100.0) > FMath::Square(Radius * 100.0)) continue;
			TInlineComponentArray<UFGPipeConnectionComponent*> PipePorts(Actor);
			if (PipePorts.IsEmpty()) continue;
			TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
			const FVector Center = Actor->GetActorLocation() / 100.0;
			Row->SetStringField(TEXT("class"), Actor->GetClass()->GetName());
			Row->SetNumberField(TEXT("x"), Center.X);
			Row->SetNumberField(TEXT("y"), Center.Y);
			Row->SetNumberField(TEXT("z"), Center.Z);
			TArray<TSharedPtr<FJsonValue>> Ports;
			for (UFGPipeConnectionComponent* Port : PipePorts)
			{
				if (IsValid(Port)) Ports.Add(MakeShared<FJsonValueObject>(McpPipes::DescribePort(Port)));
			}
			Row->SetArrayField(TEXT("ports"), Ports);
			if (IFGFluidIntegrantInterface* Integrant = Cast<IFGFluidIntegrantInterface>(Actor))
			{
				if (FFluidBox* Box = Integrant->GetFluidBox())
				{
					Row->SetNumberField(TEXT("contentM3"), Box->Content);
					Row->SetNumberField(TEXT("capacityM3"), Box->MaxContent);
					Row->SetNumberField(TEXT("flowM3PerMinute"), Box->FlowThrough * 60.f);
					Row->SetNumberField(TEXT("headLiftM"), Box->GetCurrentAddedPressure());
				}
			}
			Actors.Add(MakeShared<FJsonValueObject>(Row));
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetArrayField(TEXT("buildables"), Actors);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult McpInternal::BuildPipeInternal(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* OutCost)
{
	FVector From, To;
	if (!McpPipes::ReadPoint(Args, TEXT("from_"), From) || !McpPipes::ReadPoint(Args, TEXT("to_"), To))
	{
		return {true, TEXT("{\"error\":\"from_x/y/z and to_x/y/z required\"}")};
	}
	double Radius = 3.0;
	Args->TryGetNumberField(TEXT("radius_m"), Radius);
	if (!FMath::IsFinite(Radius) || Radius <= 0.0) return {true, TEXT("{\"error\":\"radius_m must be positive\"}")};
	FString Query = TEXT("Pipeline Mk.1");
	Args->TryGetStringField(TEXT("query"), Query);
	bool bDryRun = false;
	Args->TryGetBoolField(TEXT("dry_run"), bDryRun);
	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args)) return {true, TEXT("{\"error\":\"invalid charge_from or storage coordinates\"}")};
	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		UFGPipeConnectionComponent* Start = McpPipes::FindPort(World, From * 100.0, Radius * 100.0, true);
		UFGPipeConnectionComponent* End = McpPipes::FindPort(World, To * 100.0, Radius * 100.0, false);
		if (!Start || !End || Start == End || Start->GetOwner() == End->GetOwner())
		{
			Result = {true, TEXT("{\"error\":\"two ports on different buildables required\"}")};
			return;
		}
		if (Start->IsConnected() || End->IsConnected())
		{
			const UFGPipeConnectionComponent* First = Start->GetPipeConnection();
			const UFGPipeConnectionComponent* Last = End->GetPipeConnection();
			if (First && Last && First != Last && First->GetOwner() == Last->GetOwner())
			{
				Result = {false, TEXT("{\"alreadyConnected\":true}")};
			}
			else
			{
				Result = {true, TEXT("{\"error\":\"a selected pipe port is already occupied\"}")};
			}
			return;
		}
		TSubclassOf<UFGRecipe> Recipe;
		FString Product;
		TArray<FString> Near;
		if (!McpInternal::ResolveBuildRecipe(Query, Recipe, Product, Near))
		{
			Result = {true, TEXT("{\"error\":\"pipeline recipe not found\"}")};
			return;
		}
		AFGRecipeManager* Recipes = AFGRecipeManager::Get(World);
		if (!Recipes || !Recipes->IsRecipeAvailable(Recipe))
		{
			Result = {true, FString::Printf(
				TEXT("{\"error\":\"pipeline recipe is locked: %s (%s)\",\"recipe\":\"%s\",\"product\":\"%s\"}"),
				*McpInternal::McpJsonEscape(Product), *McpInternal::McpJsonEscape(Recipe->GetName()),
				*McpInternal::McpJsonEscape(Recipe->GetName()), *McpInternal::McpJsonEscape(Product))};
			return;
		}
		if (!Wallet.Resolve(World))
		{
			Result = {true, TEXT("{\"error\":\"payment source unavailable\"}")};
			return;
		}
		APlayerController* Controller = World->GetFirstPlayerController();
		AFGCharacterPlayer* Character = Controller ? Cast<AFGCharacterPlayer>(Controller->GetPawn()) : nullptr;
		if (!Character)
		{
			Result = {true, TEXT("{\"error\":\"no active player character\"}")};
			return;
		}
		AFGHologram* Spawned = AFGHologram::SpawnHologramFromRecipe(Recipe, Character, Start->GetConnectorLocation(), Character);
		AFGPipelineHologram* Pipe = Cast<AFGPipelineHologram>(Spawned);
		if (!Pipe)
		{
			if (Spawned) Spawned->Destroy();
			Result = {true, TEXT("{\"error\":\"selected recipe does not construct a pipeline\"}")};
			return;
		}
		if (!Pipe->HasActorBegunPlay()) Pipe->DispatchBeginPlay();
		const FHitResult StartHit = McpInternal::MakePointHit(Start->GetConnectorLocation(), Start->GetOwner(), Start->GetConnectorNormal());
		const FHitResult EndHit = McpInternal::MakePointHit(End->GetConnectorLocation(), End->GetOwner(), End->GetConnectorNormal());
		Pipe->UpdateHologramPlacement(StartHit);
		Pipe->DoMultiStepPlacement(true);
		bool bFinished = false;
		for (int32 Step = 0; Step < 20 && !bFinished; ++Step)
		{
			Pipe->UpdateHologramPlacement(EndHit);
			Pipe->Tick(0.05f);
			bFinished = Pipe->DoMultiStepPlacement(true);
		}
		const FObjectPropertyBase* Snapped = FindFProperty<FObjectPropertyBase>(Pipe->GetClass(), TEXT("mSnappedConnectionComponents"));
		const bool bMatched = Snapped && Snapped->ArrayDim == 2
			&& Snapped->GetObjectPropertyValue_InContainer(Pipe, 0) == Start
			&& Snapped->GetObjectPropertyValue_InContainer(Pipe, 1) == End;
		if (!bFinished || !bMatched)
		{
			TSharedRef<FJsonObject> Error = MakeShared<FJsonObject>();
			Error->SetStringField(TEXT("error"), TEXT("pipeline could not snap and route between both selected ports"));
			Error->SetBoolField(TEXT("finished"), bFinished);
			Error->SetBoolField(TEXT("matchedPorts"), bMatched);
			Error->SetStringField(TEXT("reasons"), McpInternal::HoloDisqualifierText(Pipe));
			Pipe->Destroy();
			Result = {true, McpInternal::FinishJson(Error)};
			return;
		}
		const FString Reply = McpInternal::FinishHoloBuild(Pipe, World, TEXT("build_pipe"), bDryRun, Wallet, OutCost);
		const UFGPipeConnectionComponent* First = Start->GetPipeConnection();
		const UFGPipeConnectionComponent* Last = End->GetPipeConnection();
		if (Reply.StartsWith(TEXT("{\"built\"")) && !(First && Last && First->GetOwner() == Last->GetOwner()))
		{
			Result = {true, FString::Printf(TEXT("{\"error\":\"built pipeline did not connect both ports\",\"construction\":%s}"), *Reply)};
			return;
		}
		Result = {Reply.StartsWith(TEXT("{\"error\"")), Reply};
	});
	return Result;
}

bool McpInternal::SnapHypertubeEntrance(AFGHologram* Hologram, UWorld* World, const FVector& At)
{
	AFGPipePartHologram* Entrance = Cast<AFGPipePartHologram>(Hologram);
	UFGPipeConnectionComponentBase* Port = McpPipes::FindHyperPort(World, At, 300.0);
	if (!Entrance || !Port || Port->GetConnection()) return false;

	if (!Entrance->HasActorBegunPlay()) Entrance->DispatchBeginPlay();
	const FHitResult Hit = McpPipes::HyperPortHit(Port);
	Entrance->UpdateHologramPlacement(Hit);
	return McpInternal::ReflectObjectField(Entrance, TEXT("mSnappedConnectionComponent")) == Port;
}

namespace McpPipes
{
	FMcpToolResult BuildHypertube(const TSharedPtr<FJsonObject>& Args)
	{
		FVector From, To;
		if (!ReadPoint(Args, TEXT("from_"), From) || !ReadPoint(Args, TEXT("to_"), To))
			return {true, TEXT("{\"error\":\"from_x/y/z and to_x/y/z required\"}")};
		if (From.GetAbsMax() > 100000.0 || To.GetAbsMax() > 100000.0)
			return {true, TEXT("{\"error\":\"valid world coordinates required\"}")};

		double Radius = 3.0;
		if ((Args->HasField(TEXT("radius_m")) && !Args->TryGetNumberField(TEXT("radius_m"), Radius))
			|| !FMath::IsFinite(Radius) || Radius <= 0.0)
			return {true, TEXT("{\"error\":\"radius_m must be positive\"}")};

		FString FromActor, ToActor;
		if ((Args->HasField(TEXT("from_actor")) && (!Args->TryGetStringField(TEXT("from_actor"), FromActor) || FromActor.IsEmpty()))
			|| (Args->HasField(TEXT("to_actor")) && (!Args->TryGetStringField(TEXT("to_actor"), ToActor) || ToActor.IsEmpty())))
			return {true, TEXT("{\"error\":\"from_actor and to_actor must be nonempty actor names when supplied\"}")};

		McpInternal::FWallet Wallet;
		if (!Wallet.Read(Args)) return {true, TEXT("{\"error\":\"invalid charge_from or storage coordinates\"}")};
		bool bDryRun = false;
		if (Args->HasField(TEXT("dry_run")) && !Args->TryGetBoolField(TEXT("dry_run"), bDryRun))
			return {true, TEXT("{\"error\":\"dry_run must be a boolean\"}")};

		FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
		McpInternal::RunOnGameThread([&]()
		{
			UWorld* World = McpInternal::GetGameWorld();
			if (!World) return;
			auto Place = [&]() -> FMcpToolResult
			{
				auto* Start = FindHyperPort(World, From * 100.0, Radius * 100.0, FromActor);
				auto* End = FindHyperPort(World, To * 100.0, Radius * 100.0, ToActor);
				if (!Start || !End || Start == End)
					return {true, TEXT("{\"error\":\"two distinct Hypertube ports required within radius_m\"}")};

				const auto* StartConnection = Start->GetConnection();
				const auto* EndConnection = End->GetConnection();
				AFGBuildablePipeHyper* Existing = Cast<AFGBuildablePipeHyper>(Start->GetOwner());
				const bool bSameExistingTube = Existing && Start->GetOwner() == End->GetOwner();
				if (!bSameExistingTube && StartConnection && EndConnection && StartConnection != EndConnection
					&& StartConnection->GetOwner() == EndConnection->GetOwner())
				{
					Existing = Cast<AFGBuildablePipeHyper>(StartConnection->GetOwner());
				}
				else if (!bSameExistingTube)
				{
					Existing = nullptr;
				}
				if (Existing)
				{
					TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
					Reply->SetBoolField(TEXT("alreadyConnected"), true);
					Reply->SetStringField(TEXT("id"), Existing->GetName());
					Reply->SetBoolField(TEXT("from"), true);
					Reply->SetBoolField(TEXT("to"), true);
					return {false, McpInternal::FinishJson(Reply)};
				}

				if (Start->GetOwner() == End->GetOwner())
					return {true, TEXT("{\"error\":\"Hypertube endpoints must be on different buildables\"}")};
				if (StartConnection || EndConnection)
					return {true, TEXT("{\"error\":\"selected Hypertube port is occupied\"}")};

				TSubclassOf<UFGRecipe> Recipe;
				FString Product;
				TArray<FString> Near;
				if (!McpInternal::ResolveBuildRecipe(TEXT("Recipe_PipeHyper_C"), Recipe, Product, Near))
					return {true, TEXT("{\"error\":\"Hypertube recipe not found\"}")};
				AFGRecipeManager* Recipes = AFGRecipeManager::Get(World);
				if (!Recipes || !Recipes->IsRecipeAvailable(Recipe))
					return {true, TEXT("{\"error\":\"Hypertube recipe is locked\"}")};
				if (!Wallet.Resolve(World))
					return {true, TEXT("{\"error\":\"payment source unavailable\"}")};
				AFGCharacterPlayer* Character = McpInternal::LocalCharacter(World);
				if (!Character) return {true, TEXT("{\"error\":\"no active player character\"}")};

				AFGHologram* Spawned = AFGHologram::SpawnHologramFromRecipe(Recipe, Character, Start->GetConnectorLocation(), Character);
				AFGPipelineHologram* Tube = Cast<AFGPipelineHologram>(Spawned);
				if (!Tube)
				{
					if (Spawned) Spawned->Destroy();
					return {true, TEXT("{\"error\":\"Hypertube recipe did not spawn a pipeline hologram\"}")};
				}

				const double MaxLength = McpInternal::ReflectFloatField(Tube, TEXT("mMaxSplineLength"));
				const double Distance = FVector::Dist(Start->GetConnectorLocation(), End->GetConnectorLocation());
				auto TooLong = [&](double Length)
				{
					Tube->Destroy();
					return FMcpToolResult{true, FString::Printf(TEXT("{\"error\":\"Hypertube segment exceeds maximum length\",\"length_m\":%.2f,\"max_length_m\":%.2f}"),
						Length / 100.0, MaxLength / 100.0)};
				};
				if (MaxLength > 0.0 && Distance > MaxLength) return TooLong(Distance);

				if (!Tube->HasActorBegunPlay()) Tube->DispatchBeginPlay();
				Tube->UpdateHologramPlacement(HyperPortHit(Start));
				Tube->DoMultiStepPlacement(true);
				const FHitResult EndHit = HyperPortHit(End);
				bool bFinished = false;
				for (int32 Step = 0; Step < 20 && !bFinished; ++Step)
				{
					Tube->UpdateHologramPlacement(EndHit);
					Tube->Tick(0.05f);
					bFinished = Tube->DoMultiStepPlacement(true);
				}

				const USplineComponent* Spline = Cast<USplineComponent>(McpInternal::ReflectObjectField(Tube, TEXT("mSplineComponent")));
				const double Length = Spline ? Spline->GetSplineLength() : 0.0;
				if (MaxLength > 0.0 && Length > MaxLength) return TooLong(Length);

				const FObjectPropertyBase* Snapped = FindFProperty<FObjectPropertyBase>(Tube->GetClass(), TEXT("mSnappedConnectionComponents"));
				const bool bMatched = Snapped && Snapped->ArrayDim == 2
					&& Snapped->GetObjectPropertyValue_InContainer(Tube, 0) == Start
					&& Snapped->GetObjectPropertyValue_InContainer(Tube, 1) == End;
				if (!bFinished || !bMatched || Length <= 0.0)
				{
					TSharedRef<FJsonObject> Error = MakeShared<FJsonObject>();
					Error->SetStringField(TEXT("error"), TEXT("Hypertube could not snap and route between both selected ports"));
					Error->SetBoolField(TEXT("finished"), bFinished);
					Error->SetBoolField(TEXT("matchedPorts"), bMatched);
					Error->SetStringField(TEXT("reasons"), McpInternal::HoloDisqualifierText(Tube));
					Tube->Destroy();
					return {true, McpInternal::FinishJson(Error)};
				}

				McpInternal::FBuildOutcome Outcome;
				const FString Reply = McpInternal::FinishHoloBuild(Tube, World, TEXT("build_pipe"), bDryRun, Wallet, nullptr, &Outcome);
				if (Reply.StartsWith(TEXT("{\"error\""))) return {true, Reply};
				TSharedPtr<FJsonObject> Details = McpInternal::ParseArgs(Reply);
				Details->SetNumberField(TEXT("length_m"), Length / 100.0);
				Details->SetStringField(TEXT("fromActor"), Start->GetOwner()->GetName());
				Details->SetStringField(TEXT("toActor"), End->GetOwner()->GetName());
				Details->SetArrayField(TEXT("cost"), McpInternal::AmountsToJson(Outcome.Cost));
				if (bDryRun) return {false, McpInternal::FinishJson(Details.ToSharedRef())};

				AFGBuildablePipeHyper* Built = Cast<AFGBuildablePipeHyper>(Outcome.BuiltActor);
				auto* BuiltStart = Built ? Built->GetConnection0() : nullptr;
				auto* BuiltEnd = Built ? Built->GetConnection1() : nullptr;
				// A snap-only saddle normally uses the matching port's position, not a travel link.
				if (MatchesEndpoint(Start, BuiltEnd) && MatchesEndpoint(End, BuiltStart)) Swap(BuiltStart, BuiltEnd);
				const bool bFrom = MatchesEndpoint(Start, BuiltStart);
				const bool bTo = MatchesEndpoint(End, BuiltEnd);
				if (Built) Details->SetStringField(TEXT("id"), Built->GetName());
				Details->SetBoolField(TEXT("from"), bFrom);
				Details->SetBoolField(TEXT("to"), bTo);
				Details->SetBoolField(TEXT("fromTravelConnected"), bFrom && HyperPortKind(Start) == EPortKind::Travel);
				Details->SetBoolField(TEXT("toTravelConnected"), bTo && HyperPortKind(End) == EPortKind::Travel);
				if (!bFrom || !bTo)
					Details->SetStringField(TEXT("error"), TEXT("Hypertube was built and paid for but did not attach at both ends"));
				return {!bFrom || !bTo, McpInternal::FinishJson(Details.ToSharedRef())};
			};
			Result = Place();
		});
		return Result;
	}
}

FMcpToolResult ToolBuildPipe(const TSharedPtr<FJsonObject>& Args)
{
	FString Kind = TEXT("fluid");
	if (Args->HasField(TEXT("kind")) && !Args->TryGetStringField(TEXT("kind"), Kind))
		return {true, TEXT("{\"error\":\"kind must be fluid or hypertube\"}")};
	if (Kind == TEXT("hypertube")) return McpPipes::BuildHypertube(Args);
	if (Kind == TEXT("fluid")) return McpInternal::BuildPipeInternal(Args, nullptr);
	return {true, TEXT("{\"error\":\"kind must be fluid or hypertube\"}")};
}
