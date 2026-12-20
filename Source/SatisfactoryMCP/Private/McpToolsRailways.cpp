#include "McpToolsInternal.h"

#include "Buildables/FGBuildableRailroadTrack.h"
#include "Buildables/FGBuildableTrainPlatform.h"
#include "Buildables/FGBuildableTrainPlatformCargo.h"
#include "Engine/World.h"
#include "Components/PrimitiveComponent.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "FGRailroadTrackConnectionComponent.h"
#include "FGTrainPlatformConnection.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGRailroadTrackHologram.h"

namespace McpRailways
{
	bool ParsePosition(const TSharedPtr<FJsonObject>& Args, const FString& Prefix, FVector& At)
	{
		if (!Args->TryGetNumberField(Prefix + TEXT("x"), At.X) ||
			!Args->TryGetNumberField(Prefix + TEXT("y"), At.Y) ||
			!Args->TryGetNumberField(Prefix + TEXT("z"), At.Z) || At.ContainsNaN()) return false;
		At *= 100.0;
		return true;
	}

	TSharedRef<FJsonObject> Location(const FVector& At)
	{
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("x"), At.X / 100.0);
		Reply->SetNumberField(TEXT("y"), At.Y / 100.0);
		Reply->SetNumberField(TEXT("z"), At.Z / 100.0);
		return Reply;
	}

	AFGBuildableTrainPlatform* FindPlatform(UWorld* World, const FVector& At)
	{
		AFGBuildableTrainPlatform* Best = nullptr;
		double MinDistance = FMath::Square(450.0);
		for (TActorIterator<AFGBuildableTrainPlatform> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double Distance = FVector::DistSquared(At, It->GetActorLocation());
			if (Distance >= MinDistance) continue;
			MinDistance = Distance;
			Best = *It;
		}
		return Best;
	}

	FHitResult TrackHit(UWorld* World, const FVector& Search)
	{
		UFGRailroadTrackConnectionComponent* Best = nullptr;
		double MinDistance = FMath::Square(175.0);
		for (TActorIterator<AFGBuildableRailroadTrack> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			for (UFGConnectionComponent* Connection : {It->GetSplineConnection0(), It->GetSplineConnection1()})
			{
				UFGRailroadTrackConnectionComponent* End = Cast<UFGRailroadTrackConnectionComponent>(Connection);
				if (!End) continue;
				const double Distance = FVector::DistSquared(Search, End->GetComponentLocation());
				if (Distance >= MinDistance) continue;
				Best = End;
				MinDistance = Distance;
			}
		}
		if (Best)
		{
			FHitResult Hit = McpInternal::MakePointHit(Best->GetComponentLocation(), Best->GetOwner(), FVector::UpVector);
			Hit.Component = Best->GetOwner()->FindComponentByClass<UPrimitiveComponent>();
			return Hit;
		}
		FHitResult Hit;
		const FCollisionQueryParams Params(SCENE_QUERY_STAT(McpRailwayGround), false);
		if (World->LineTraceSingleByChannel(Hit, Search + FVector(0, 0, 80), Search - FVector(0, 0, 400),
			ECC_WorldStatic, Params)) return Hit;
		return McpInternal::MakePointHit(Search, nullptr, FVector::UpVector);
	}
}

FMcpToolResult ToolBuildRailway(const TSharedPtr<FJsonObject>& Args)
{
	FVector Start, End;
	if (!McpRailways::ParsePosition(Args, TEXT("from_"), Start) ||
		!McpRailways::ParsePosition(Args, TEXT("to_"), End))
		return {true, TEXT("{\"error\":\"both endpoints in meters are required\"}")};

	FMcpToolResult Result{true, TEXT("{\"error\":\"Railway hologram or player was unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
		AFGCharacterPlayer* Player = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		TSubclassOf<UFGRecipe> Recipe;
		FString Product;
		TArray<FString> Near;
		if (!Player || !McpInternal::ResolveBuildRecipe(TEXT("Railway"), Recipe, Product, Near)) return;
		AFGHologram* Raw = AFGHologram::SpawnHologramFromRecipe(Recipe, Player, Start, Player);
		AFGRailroadTrackHologram* H = Cast<AFGRailroadTrackHologram>(Raw);
		if (!H)
		{
			if (Raw) Raw->Destroy();
			return;
		}
		if (!H->HasActorBegunPlay()) H->DispatchBeginPlay();
		const FHitResult From = McpRailways::TrackHit(World, Start);
		const FHitResult To = McpRailways::TrackHit(World, End);
		H->UpdateHologramPlacement(From);
		H->DoMultiStepPlacement(true);
		H->UpdateHologramPlacement(To);
		const FString Reply = McpInternal::FinishHoloBuild(H, World, TEXT("build railway"), false);
		Result = {!Reply.StartsWith(TEXT("{\"built\"")), Reply};
	});
	return Result;
}

FMcpToolResult ToolRailPlatform(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	if (!McpRailways::ParsePosition(Args, TEXT(""), At))
		return {true, TEXT("{\"error\":\"platform x,y,z coordinates are required\"}")};
	bool bLoad = true;
	const bool bSetMode = Args->TryGetBoolField(TEXT("load"), bLoad);
	FString ItemName;
	const bool bStock = Args->TryGetStringField(TEXT("item"), ItemName) && !ItemName.IsEmpty();
	int32 Count = 0;
	if (bStock && (!Args->TryGetNumberField(TEXT("count"), Count) || Count < 1 || Count > 10000))
		return {true, TEXT("{\"error\":\"a positive item count is required\"}")};

	FMcpToolResult Result{true, TEXT("{\"error\":\"no train platform was found within 4.5 meters\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGBuildableTrainPlatform* Platform = World ? McpRailways::FindPlatform(World, At) : nullptr;
		if (!Platform) return;
		TSharedRef<FJsonObject> Reply = McpRailways::Location(Platform->GetActorLocation());
		Reply->SetStringField(TEXT("class"), Platform->GetClass()->GetName());
		Reply->SetNumberField(TEXT("trackGraph"), Platform->GetTrackGraphID());
		TArray<TSharedPtr<FJsonValue>> Ends;
		TInlineComponentArray<UFGTrainPlatformConnection*> Connections(Platform);
		for (UFGTrainPlatformConnection* Connection : Connections)
		{
			if (!IsValid(Connection)) continue;
			const auto* TrackEnd = Cast<UFGRailroadTrackConnectionComponent>(
				McpInternal::ReflectObjectField(Connection, TEXT("mRailroadTrackConnection")));
			TSharedRef<FJsonObject> Node = McpRailways::Location(Connection->GetComponentLocation());
			Node->SetNumberField(TEXT("typeIndex"), McpInternal::ReflectByteField(Connection, TEXT("mPlatformConnectionStatus")));
			Node->SetBoolField(TEXT("platformConnected"), Connection->IsConnected());
			if (TrackEnd)
			{
				Node->SetObjectField(TEXT("rail"), McpRailways::Location(TrackEnd->GetComponentLocation()));
			}
			Ends.Add(MakeShared<FJsonValueObject>(Node));
		}
		Reply->SetArrayField(TEXT("ends"), Ends);

		if (AFGBuildableTrainPlatformCargo* Cargo = Cast<AFGBuildableTrainPlatformCargo>(Platform))
		{
			UFGInventoryComponent* Inventory = Cast<UFGInventoryComponent>(
				McpInternal::ReflectObjectField(Cargo, TEXT("mInventory")));
			if (bStock)
			{
				APlayerController* PC = World->GetFirstPlayerController();
				AFGCharacterPlayer* Player = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
				UFGInventoryComponent* PlayerInventory = Player ? Player->GetInventory() : nullptr;
				TArray<FString> Near;
				const TSubclassOf<UFGItemDescriptor> Item = McpInternal::FindItemDescriptor(ItemName, Near);
				if (!PlayerInventory || !Inventory || !Item)
				{
					Result = {true, TEXT("{\"error\":\"platform inventory, player inventory, or item was unavailable\"}")};
					return;
				}
				const int32 Available = FMath::Min(Count, PlayerInventory->GetNumItems(Item));
				const int32 Moved = Available > 0 ? Inventory->AddStack(FInventoryStack(Available, Item), true) : 0;
				if (Moved > 0) PlayerInventory->Remove(Item, Moved);
				Reply->SetNumberField(TEXT("moved"), Moved);
			}
			if (bSetMode) Cargo->SetIsInLoadMode(bLoad);
			Reply->SetBoolField(TEXT("load"), Cargo->GetIsInLoadMode());
			Reply->SetBoolField(TEXT("transferring"), Cargo->IsLoadUnloading());
			TArray<FInventoryStack> Stacks;
			if (Inventory) Inventory->GetInventoryStacks(Stacks);
			Reply->SetArrayField(TEXT("cargo"), McpInternal::StacksToJson(Stacks));
		}
		else if (bStock || bSetMode)
		{
			Result = {true, TEXT("{\"error\":\"cargo changes require a Freight Platform\"}")};
			return;
		}
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
