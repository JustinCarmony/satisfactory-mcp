#include "McpToolsInternal.h"

#include "Buildables/FGBuildableDroneStation.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGDroneStationInfo.h"
#include "FGInventoryComponent.h"
#include "GameFramework/PlayerController.h"

namespace McpDrones
{
	bool ReadPosition(const TSharedPtr<FJsonObject>& Args, const TCHAR* Prefix, FVector& Out)
	{
		const FString Base(Prefix);
		return Args->TryGetNumberField(Base + TEXT("x"), Out.X)
			&& Args->TryGetNumberField(Base + TEXT("y"), Out.Y)
			&& Args->TryGetNumberField(Base + TEXT("z"), Out.Z)
			&& !Out.ContainsNaN();
	}

	AFGBuildableDroneStation* FindPort(UWorld* World, const FVector& Meters)
	{
		AFGBuildableDroneStation* Best = nullptr;
		double Closest = FMath::Square(400.0);
		for (TActorIterator<AFGBuildableDroneStation> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double Distance = FVector::DistSquared(Meters * 100.0, It->GetActorLocation());
			if (Distance >= Closest) continue;
			Closest = Distance;
			Best = *It;
		}
		return Best;
	}

	TArray<TSharedPtr<FJsonValue>> ReadInventory(AFGBuildableDroneStation* Station, const TCHAR* Field)
	{
		TArray<FInventoryStack> Stacks;
		if (const UFGInventoryComponent* Inv = Cast<UFGInventoryComponent>(
			McpInternal::ReflectObjectField(Station, Field)))
		{
			Inv->GetInventoryStacks(Stacks);
		}
		return McpInternal::StacksToJson(Stacks);
	}

	AFGDroneStationInfo* PortInfo(AFGBuildableDroneStation* Station)
	{
		return Cast<AFGDroneStationInfo>(McpInternal::ReflectObjectField(Station, TEXT("mInfo")));
	}

	TSharedRef<FJsonObject> DescribePort(AFGBuildableDroneStation* Station)
	{
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		AFGDroneStationInfo* Info = PortInfo(Station);
		AActor* Drone = Cast<AActor>(McpInternal::ReflectObjectField(Station, TEXT("mStationDrone")));
		const FVector Dock = Station->GetDroneDockingLocation() / 100.0;
		TSharedRef<FJsonObject> Pad = MakeShared<FJsonObject>();
		Pad->SetNumberField(TEXT("x"), Dock.X);
		Pad->SetNumberField(TEXT("y"), Dock.Y);
		Pad->SetNumberField(TEXT("z"), Dock.Z);
		Reply->SetObjectField(TEXT("pad"), Pad);
		Reply->SetStringField(TEXT("id"), Info ? Info->GetPathName() : FString());
		const UObject* Destination = McpInternal::ReflectObjectField(Info, TEXT("mPairedStation"));
		Reply->SetStringField(TEXT("destinationId"), Destination ? Destination->GetPathName() : FString());
		Reply->SetBoolField(TEXT("hasDrone"), Drone != nullptr);
		static const TCHAR* Status[] = {TEXT("No Drone"), TEXT("Docked"), TEXT("Loading"), TEXT("Takeoff"),
			TEXT("En Route"), TEXT("Docking"), TEXT("Unloading"), TEXT("Not Enough Fuel"), TEXT("Cannot Unload")};
		const uint8 Id = McpInternal::ReflectByteField(Info, TEXT("mDroneStatus"), MAX_uint8);
		Reply->SetStringField(TEXT("droneStatus"), Id < UE_ARRAY_COUNT(Status) ? Status[Id] : TEXT("Unknown"));
		if (Drone)
		{
			const FVector Location = Drone->GetActorLocation() / 100.0;
			TSharedRef<FJsonObject> At = MakeShared<FJsonObject>();
			At->SetNumberField(TEXT("x"), Location.X);
			At->SetNumberField(TEXT("y"), Location.Y);
			At->SetNumberField(TEXT("z"), Location.Z);
			Reply->SetObjectField(TEXT("droneLocation"), At);
		}
		Reply->SetArrayField(TEXT("outgoing"), ReadInventory(Station, TEXT("mInputInventory")));
		Reply->SetArrayField(TEXT("incoming"), ReadInventory(Station, TEXT("mOutputInventory")));
		Reply->SetArrayField(TEXT("fuel"), ReadInventory(Station, TEXT("mFuelInventory")));
		return Reply;
	}
}

FMcpToolResult ToolDronePortStatus(const TSharedPtr<FJsonObject>& Args)
{
	FVector Port;
	if (!McpDrones::ReadPosition(Args, TEXT(""), Port))
	{
		return {true, TEXT("{\"error\":\"drone port x,y,z (meters) are required\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"no drone port within four meters\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		if (AFGBuildableDroneStation* Station = McpDrones::FindPort(World, Port))
		{
			Result = {false, McpInternal::FinishJson(McpDrones::DescribePort(Station))};
		}
	});
	return Result;
}

FMcpToolResult ToolPairDronePorts(const TSharedPtr<FJsonObject>& Args)
{
	FVector From, To;
	if (!McpDrones::ReadPosition(Args, TEXT("from_"), From) ||
		!McpDrones::ReadPosition(Args, TEXT("to_"), To))
	{
		return {true, TEXT("{\"error\":\"from_x,y,z and to_x,y,z (meters) are required\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"two distinct valid drone ports are required\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		AFGBuildableDroneStation* Station = McpDrones::FindPort(World, From);
		AFGDroneStationInfo* Source = McpDrones::PortInfo(Station);
		AFGDroneStationInfo* Destination = McpDrones::PortInfo(McpDrones::FindPort(World, To));
		if (!Source || !Destination || Source == Destination) return;
		Source->PairStation(Destination);
		Result = {false, McpInternal::FinishJson(McpDrones::DescribePort(Station))};
	});
	return Result;
}

FMcpToolResult ToolStockDronePort(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	FString Slot, Query;
	int32 Count = 0;
	if (!McpDrones::ReadPosition(Args, TEXT(""), At) ||
		!Args->TryGetStringField(TEXT("slot"), Slot) || (Slot != TEXT("fuel") && Slot != TEXT("cargo")) ||
		!Args->TryGetStringField(TEXT("item"), Query) || Query.IsEmpty() ||
		!Args->TryGetNumberField(TEXT("count"), Count) || Count < 1 || Count > 10000)
	{
		return {true, TEXT("{\"error\":\"port x,y,z, slot fuel or cargo, item, and positive count are required\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"drone port, player inventory, or item unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		APlayerController* PC = World ? World->GetFirstPlayerController() : nullptr;
		AFGCharacterPlayer* Player = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		if (!Player) return;
		AFGBuildableDroneStation* Station = McpDrones::FindPort(World, At);
		const TCHAR* Field = Slot == TEXT("fuel") ? TEXT("mFuelInventory") : TEXT("mInputInventory");
		UFGInventoryComponent* From = Player->GetInventory();
		UFGInventoryComponent* To = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Station, Field));
		TArray<FString> Near;
		const TSubclassOf<UFGItemDescriptor> Item = McpInternal::FindItemDescriptor(Query, Near);
		if (!From || !To || !Item) return;
		const int32 Available = FMath::Min(Count, From->GetNumItems(Item));
		const int32 Moved = Available > 0 ? To->AddStack(FInventoryStack(Available, Item), true) : 0;
		if (Moved > 0) From->Remove(Item, Moved);
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("moved"), Moved);
		Reply->SetNumberField(TEXT("portCount"), To->GetNumItems(Item));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
