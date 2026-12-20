#include "McpToolsInternal.h"

#include "Buildables/FGBuildableFactory.h"
#include "Engine/World.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "GameFramework/PlayerController.h"

namespace McpFactory
{
	struct FTarget
	{
		FVector At = FVector::ZeroVector;
		double RadiusCm = 300.0;

		bool Read(const TSharedPtr<FJsonObject>& Args)
		{
			if (!Args->TryGetNumberField(TEXT("x"), At.X)
				|| !Args->TryGetNumberField(TEXT("y"), At.Y)
				|| !Args->TryGetNumberField(TEXT("z"), At.Z)) return false;
			double RadiusMeters = 3.0;
			Args->TryGetNumberField(TEXT("radius_m"), RadiusMeters);
			At *= 100.0;
			RadiusCm = RadiusMeters * 100.0;
			return !At.ContainsNaN() && FMath::IsFinite(RadiusCm) && RadiusCm >= 0.0;
		}
	};

	const TCHAR* InventoryField(const FString& Slot)
	{
		if (Slot == TEXT("input")) return TEXT("mInputInventory");
		if (Slot == TEXT("output")) return TEXT("mOutputInventory");
		if (Slot == TEXT("potential")) return TEXT("mInventoryPotential");
		if (Slot == TEXT("fuel")) return TEXT("mFuelInventory");
		if (Slot == TEXT("storage")) return TEXT("mStorageInventory");
		return nullptr;
	}
}

FMcpToolResult ToolTransferMachineItem(const TSharedPtr<FJsonObject>& Args)
{
	McpFactory::FTarget Target;
	if (!Target.Read(Args)) return {true, TEXT("{\"error\":\"valid x,y,z and radius_m required\"}")};
	FString Slot, Query;
	Args->TryGetStringField(TEXT("slot"), Slot);
	const TCHAR* Field = McpFactory::InventoryField(Slot);
	if (!Field || !Args->TryGetStringField(TEXT("item"), Query) || Query.IsEmpty())
	{
		return {true, TEXT("{\"error\":\"slot (input, output, potential, fuel or storage) and item required\"}")};
	}
	int32 Count = 1;
	Args->TryGetNumberField(TEXT("count"), Count);
	if (Count < 1 || Count > 10000) return {true, TEXT("{\"error\":\"count must be between 1 and 10000\"}")};
	bool bToMachine = true;
	Args->TryGetBoolField(TEXT("to_machine"), bToMachine);
	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		AFGBuildableFactory* Factory = McpInternal::FindFactoryNear(World, Target.At, Target.RadiusCm);
		UFGInventoryComponent* Machine = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Factory, Field));
		APlayerController* Controller = World->GetFirstPlayerController();
		AFGCharacterPlayer* Character = Controller ? Cast<AFGCharacterPlayer>(Controller->GetPawn()) : nullptr;
		UFGInventoryComponent* Player = Character ? Character->GetInventory() : nullptr;
		if (!Machine || !Player)
		{
			Result = {true, TEXT("{\"error\":\"machine or player inventory unavailable\"}")};
			return;
		}
		TArray<FString> Near;
		const TSubclassOf<UFGItemDescriptor> Item = McpInternal::FindItemDescriptor(Query, Near);
		if (!Item)
		{
			Result = {true, TEXT("{\"error\":\"item not found\"}")};
			return;
		}

		UFGInventoryComponent* Source = bToMachine ? Player : Machine;
		UFGInventoryComponent* Destination = bToMachine ? Machine : Player;
		const int32 Available = FMath::Min(Count, Source->GetNumItems(Item));
		const int32 Moved = Available > 0 ? Destination->AddStack(FInventoryStack(Available, Item), true) : 0;
		if (Moved > 0) Source->Remove(Item, Moved);

		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("machine"), Factory->GetClass()->GetName());
		Reply->SetStringField(TEXT("item"), McpInternal::ItemName(Item));
		Reply->SetNumberField(TEXT("requested"), Count);
		Reply->SetNumberField(TEXT("moved"), Moved);
		Reply->SetNumberField(TEXT("playerCount"), Player->GetNumItems(Item));
		Reply->SetNumberField(TEXT("machineCount"), Machine->GetNumItems(Item));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolConfigureMachine(const TSharedPtr<FJsonObject>& Args)
{
	McpFactory::FTarget Target;
	if (!Target.Read(Args)) return {true, TEXT("{\"error\":\"valid x,y,z and radius_m required\"}")};
	double ClockPercent = 100.0, Boost = 1.0;
	bool bStandby = false;
	const bool bClock = Args->TryGetNumberField(TEXT("clock_percent"), ClockPercent);
	const bool bBoost = Args->TryGetNumberField(TEXT("production_multiplier"), Boost);
	const bool bPause = Args->TryGetBoolField(TEXT("standby"), bStandby);
	if (!bClock && !bBoost && !bPause) return {true, TEXT("{\"error\":\"at least one setting required\"}")};
	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		AFGBuildableFactory* Factory = McpInternal::FindFactoryNear(World, Target.At, Target.RadiusCm);
		if (!Factory)
		{
			Result = {true, TEXT("{\"error\":\"no factory within radius\"}")};
			return;
		}
		const float Potential = static_cast<float>(ClockPercent / 100.0);
		const float MaxPotential = Factory->GetCurrentMaxPotential();
		const float MaxBoost = Factory->GetCurrentMaxProductionBoost();
		const float MinBoost = McpInternal::ReflectFloatField(Factory, TEXT("mBaseProductionBoost"), 1.f);
		if ((bClock && (!FMath::IsFinite(Potential) || Potential < Factory->GetCurrentMinPotential() || Potential > MaxPotential))
			|| (bBoost && (!FMath::IsFinite(Boost) || Boost < MinBoost || Boost > MaxBoost)))
		{
			TSharedRef<FJsonObject> Error = MakeShared<FJsonObject>();
			Error->SetStringField(TEXT("error"), TEXT("settings exceed machine limits with installed shards or somersloops"));
			Error->SetNumberField(TEXT("minClockPercent"), Factory->GetCurrentMinPotential() * 100.f);
			Error->SetNumberField(TEXT("maxClockPercent"), MaxPotential * 100.f);
			Error->SetNumberField(TEXT("minProductionMultiplier"), MinBoost);
			Error->SetNumberField(TEXT("maxProductionMultiplier"), MaxBoost);
			Result = {true, McpInternal::FinishJson(Error)};
			return;
		}
		if (bClock) Factory->SetPendingPotential(Potential);
		if (bBoost) Factory->SetPendingProductionBoost(static_cast<float>(Boost));
		if (bPause) Factory->SetIsProductionPaused(bStandby);

		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("machine"), Factory->GetClass()->GetName());
		Reply->SetBoolField(TEXT("standby"), McpInternal::ReflectBoolField(Factory, TEXT("mIsProductionPaused")));
		Reply->SetNumberField(TEXT("pendingClockPercent"), 100.f * McpInternal::ReflectFloatField(Factory, TEXT("mPendingPotential"), 1.f));
		Reply->SetNumberField(TEXT("pendingProductionMultiplier"), McpInternal::ReflectFloatField(Factory, TEXT("mPendingProductionBoost"), 1.f));
		Reply->SetNumberField(TEXT("maxClockPercent"), 100.f * MaxPotential);
		Reply->SetNumberField(TEXT("maxProductionMultiplier"), MaxBoost);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
