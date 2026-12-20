#include "McpToolsInternal.h"

#include "Buildables/FGBuildableDockingStation.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGVehiclePathSegmentHologram.h"
#include "UObject/UnrealType.h"
#include "WheeledVehicles/FGDockingStationIdentifier.h"
#include "WheeledVehicles/FGVehiclePathNode.h"
#include "WheeledVehicles/FGVehicleSubsystem.h"
#include "WheeledVehicles/FGWheeledVehicle.h"
#include "WheeledVehicles/FGWheeledVehicleIdentifier.h"

namespace McpTrucks
{
	bool ReadPoint(const TSharedPtr<FJsonObject>& Args, const FString& Prefix, FVector& Point)
	{
		if (!Args->TryGetNumberField(Prefix + TEXT("x"), Point.X) ||
			!Args->TryGetNumberField(Prefix + TEXT("y"), Point.Y) ||
			!Args->TryGetNumberField(Prefix + TEXT("z"), Point.Z) || Point.ContainsNaN()) return false;
		Point *= 100.0;
		return true;
	}

	template <class ActorType>
	ActorType* Find(UWorld* World, const FVector& At, double Radius = 400.0)
	{
		ActorType* Found = nullptr;
		double Best = Radius * Radius;
		for (TActorIterator<ActorType> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double Distance = FVector::DistSquared(It->GetActorLocation(), At);
			if (Distance >= Best) continue;
			Found = *It;
			Best = Distance;
		}
		return Found;
	}

	FGuid ReadGuid(UObject* Object, const TCHAR* Field)
	{
		const FStructProperty* Property = Object ? FindFProperty<FStructProperty>(Object->GetClass(), Field) : nullptr;
		return Property && Property->Struct == TBaseStructure<FGuid>::Get()
			? *Property->ContainerPtrToValuePtr<FGuid>(Object) : FGuid();
	}

	TSharedRef<FJsonObject> Point(const FVector& WorldPosition)
	{
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("x"), WorldPosition.X / 100.0);
		Reply->SetNumberField(TEXT("y"), WorldPosition.Y / 100.0);
		Reply->SetNumberField(TEXT("z"), WorldPosition.Z / 100.0);
		return Reply;
	}

	UFGInventoryComponent* Inventory(AActor* Actor, const TCHAR* Field)
	{
		return Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Actor, Field));
	}

	TArray<TSharedPtr<FJsonValue>> Contents(AActor* Actor, const TCHAR* Field)
	{
		TArray<FInventoryStack> Stacks;
		if (UFGInventoryComponent* Inventory = McpTrucks::Inventory(Actor, Field)) Inventory->GetInventoryStacks(Stacks);
		return McpInternal::StacksToJson(Stacks);
	}

	FHitResult PathHit(UWorld* World, const FVector& At)
	{
		if (AFGVehiclePathNode* Node = Find<AFGVehiclePathNode>(World, At, 150.0))
		{
			return McpInternal::MakePointHit(Node->GetActorLocation(), Node, FVector::UpVector);
		}
		FHitResult Hit;
		const FCollisionQueryParams Params(SCENE_QUERY_STAT(McpVehiclePathGround), false);
		if (World->LineTraceSingleByChannel(Hit, At + FVector(0, 0, 80), At - FVector(0, 0, 400),
			ECC_WorldStatic, Params)) return Hit;
		return McpInternal::MakePointHit(At, nullptr, FVector::UpVector);
	}
}

FMcpToolResult ToolTruckStation(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	bool bLoad = true;
	const bool bSetMode = Args->TryGetBoolField(TEXT("load"), bLoad);
	if (!McpTrucks::ReadPoint(Args, TEXT(""), At))
		return {true, TEXT("{\"error\":\"station x,y,z coordinates are required\"}")};

	FMcpToolResult Result{true, TEXT("{\"error\":\"no truck station was found within four meters\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		AFGBuildableDockingStation* Station = McpTrucks::Find<AFGBuildableDockingStation>(World, At);
		if (!Station) return;
		if (bSetMode) Station->SetIsInLoadMode(bLoad);
		AFGDockingStationIdentifier* Identifier = Cast<AFGDockingStationIdentifier>(
			McpInternal::ReflectObjectField(Station, TEXT("mStationIdentifier")));
		const FGuid NodeId = McpTrucks::ReadGuid(Identifier, TEXT("mPathNodeGUID"));
		AFGVehicleSubsystem* Subsystem = AFGVehicleSubsystem::Get(World);
		AFGVehiclePathNode* Node = Subsystem && NodeId.IsValid() ? Subsystem->FindReplicatedPathNodeByGuid(NodeId) : nullptr;

		TSharedRef<FJsonObject> Reply = McpTrucks::Point(Station->GetActorLocation());
		Reply->SetBoolField(TEXT("load"), Station->GetIsInLoadMode());
		Reply->SetBoolField(TEXT("transferring"), Station->IsLoadUnloading());
		Reply->SetArrayField(TEXT("cargo"), McpTrucks::Contents(Station, TEXT("mInventory")));
		Reply->SetArrayField(TEXT("fuel"), McpTrucks::Contents(Station, TEXT("mFuelInventory")));
		if (Node)
		{
			Reply->SetObjectField(TEXT("pathNode"), McpTrucks::Point(Node->GetActorLocation()));
			Reply->SetStringField(TEXT("waypoint"), NodeId.ToString());
		}
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolStockTruckTransport(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	FString Target, Slot, Query;
	int32 Count = 0;
	if (!McpTrucks::ReadPoint(Args, TEXT(""), At) ||
		!Args->TryGetStringField(TEXT("target"), Target) || (Target != TEXT("station") && Target != TEXT("truck")) ||
		!Args->TryGetStringField(TEXT("slot"), Slot) || (Slot != TEXT("cargo") && Slot != TEXT("fuel")) ||
		(Target == TEXT("truck") && Slot != TEXT("fuel")) ||
		!Args->TryGetStringField(TEXT("item"), Query) || Query.IsEmpty() ||
		!Args->TryGetNumberField(TEXT("count"), Count) || Count < 1 || Count > 10000)
		return {true, TEXT("{\"error\":\"station cargo or fuel, or truck fuel, needs x,y,z, item and positive count\"}")};

	FMcpToolResult Result{true, TEXT("{\"error\":\"truck, station, player inventory, or item was unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
		AFGCharacterPlayer* Player = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		if (!Player) return;
		AActor* Actor = (Target == TEXT("station"))
			? static_cast<AActor*>(McpTrucks::Find<AFGBuildableDockingStation>(World, At))
			: static_cast<AActor*>(McpTrucks::Find<AFGWheeledVehicle>(World, At));
		UFGInventoryComponent* To = McpTrucks::Inventory(Actor, Slot == TEXT("fuel") ? TEXT("mFuelInventory") : TEXT("mInventory"));
		UFGInventoryComponent* From = Player->GetInventory();
		TArray<FString> Near;
		const TSubclassOf<UFGItemDescriptor> Item = McpInternal::FindItemDescriptor(Query, Near);
		if (!From || !To || !Item) return;
		const int32 Available = FMath::Min(Count, From->GetNumItems(Item));
		const int32 Moved = Available > 0 ? To->AddStack(FInventoryStack(Available, Item), true) : 0;
		if (Moved > 0) From->Remove(Item, Moved);
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("moved"), Moved);
		Reply->SetNumberField(TEXT("targetCount"), To->GetNumItems(Item));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolSetTruckRoute(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	FString Id;
	Args->TryGetStringField(TEXT("id"), Id);
	const bool bHasPosition = McpTrucks::ReadPoint(Args, TEXT(""), At);
	if (!bHasPosition && Id.IsEmpty())
		return {true, TEXT("{\"error\":\"vehicle id or x,y,z are required\"}")};

	const TArray<TSharedPtr<FJsonValue>>* Waypoints = nullptr;
	const bool bSetRoute = Args->TryGetArrayField(TEXT("waypoints"), Waypoints);
	TArray<FGuid> Nodes;
	if (bSetRoute)
	{
		if (Waypoints->Num() < 2 || Waypoints->Num() > 100)
			return {true, TEXT("{\"error\":\"a route requires 2–100 waypoint IDs\"}")};
		for (const TSharedPtr<FJsonValue>& Value : *Waypoints)
		{
			FString Text;
			FGuid Guid;
			if (!Value || !Value->TryGetString(Text) || !FGuid::Parse(Text, Guid) || !Guid.IsValid())
				return {true, TEXT("{\"error\":\"invalid waypoint ID\"}")};
			Nodes.Add(Guid);
		}
	}
	bool bEnabled = false;
	const bool bSetEnabled = Args->TryGetBoolField(TEXT("enabled"), bEnabled);
	FMcpToolResult Result{true, TEXT("{\"error\":\"vehicle identifier was not found\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		AFGWheeledVehicle* Vehicle = nullptr;
		if (Id.IsEmpty()) Vehicle = McpTrucks::Find<AFGWheeledVehicle>(World, At);
		else
		{
			for (TActorIterator<AFGWheeledVehicle> It(World); It; ++It)
			{
				if (IsValid(*It) && It->GetPathName() == Id) { Vehicle = *It; break; }
			}
		}
		AFGWheeledVehicleIdentifier* Identifier = Cast<AFGWheeledVehicleIdentifier>(
			McpInternal::ReflectObjectField(Vehicle, TEXT("mVehicleIdentifier")));
		if (!Identifier) return;
		if (bSetRoute)
		{
			AFGVehicleSubsystem* Subsystem = AFGVehicleSubsystem::Get(World);
			for (const FGuid& Node : Nodes)
			{
				if (!Subsystem || !Subsystem->FindReplicatedPathNodeByGuid(Node))
				{
					Result = {true, TEXT("{\"error\":\"a waypoint is unavailable in the current world\"}")};
					return;
				}
			}
			Identifier->SetVehicleRoute(Nodes);
		}
		if (bSetEnabled && (!bEnabled || Identifier->CanEnableAutopilot()))
			Identifier->SetAutopilotEnabled(bEnabled);

		TSharedRef<FJsonObject> Reply = McpTrucks::Point(Vehicle->GetActorLocation());
		Reply->SetStringField(TEXT("id"), Vehicle->GetPathName());
		Reply->SetBoolField(TEXT("enabled"), McpInternal::ReflectBoolField(Identifier, TEXT("mIsAutopilotEnabled")));
		Reply->SetBoolField(TEXT("canEnable"), Identifier->CanEnableAutopilot());
		Reply->SetNumberField(TEXT("statusIndex"), McpInternal::ReflectByteField(Identifier, TEXT("mCurrentAutopilotErrorStatus")));
		Reply->SetNumberField(TEXT("waypointIndex"), McpInternal::ReflectIntField(Identifier, TEXT("mCurrentTargetWaypointIndex")));
		Reply->SetArrayField(TEXT("fuel"), McpTrucks::Contents(Vehicle, TEXT("mFuelInventory")));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolBuildVehiclePath(const TSharedPtr<FJsonObject>& Args)
{
	FVector From, To;
	if (!McpTrucks::ReadPoint(Args, TEXT("from_"), From) || !McpTrucks::ReadPoint(Args, TEXT("to_"), To))
		return {true, TEXT("{\"error\":\"both vehicle path endpoint coordinates are required\"}")};

	FString Query = TEXT("Tractor Vehicle Path");
	Args->TryGetStringField(TEXT("query"), Query);
	FMcpToolResult Result{true, TEXT("{\"error\":\"could not load the vehicle path recipe or player\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
		AFGCharacterPlayer* Player = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		TSubclassOf<UFGRecipe> Recipe;
		FString Product;
		TArray<FString> Near;
		if (!Player || !McpInternal::ResolveBuildRecipe(Query, Recipe, Product, Near)) return;
		AFGHologram* Raw = AFGHologram::SpawnHologramFromRecipe(Recipe, Player, From, Player);
		AFGVehiclePathSegmentHologram* Hologram = Cast<AFGVehiclePathSegmentHologram>(Raw);
		if (!Hologram)
		{
			if (Raw) Raw->Destroy();
			return;
		}
		if (!Hologram->HasActorBegunPlay()) Hologram->DispatchBeginPlay();
		const FHitResult Start = McpTrucks::PathHit(World, From);
		const FHitResult End = McpTrucks::PathHit(World, To);
		Hologram->PreHologramPlacement(Start, false);
		Hologram->UpdateHologramPlacement(Start);
		Hologram->DoMultiStepPlacement(true);
		Hologram->PreHologramPlacement(End, false);
		Hologram->UpdateHologramPlacement(End);
		const FString Reply = McpInternal::FinishHoloBuild(Hologram, World, TEXT("build vehicle path"), false);
		Result = {!Reply.StartsWith(TEXT("{\"built\"")), Reply};
	});
	return Result;
}
