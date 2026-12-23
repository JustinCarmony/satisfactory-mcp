#include "McpToolsInternal.h"
#include "FGRecipeManager.h"

#include "Buildables/FGBuildable.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGFluidIntegrantInterface.h"
#include "FGPipeConnectionComponent.h"
#include "FGRecipe.h"
#include "FGWaterVolume.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGPipelineHologram.h"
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

FMcpToolResult ToolBuildPipe(const TSharedPtr<FJsonObject>& Args)
{
	return McpInternal::BuildPipeInternal(Args, nullptr);
}
