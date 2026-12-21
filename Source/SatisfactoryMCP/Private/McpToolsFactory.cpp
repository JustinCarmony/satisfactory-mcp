#include "McpToolsInternal.h"
#include "McpWorker.h"

#include "Buildables/FGBuildableFactory.h"
#include "Buildables/FGBuildableResourceSinkShop.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCrate.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "GameFramework/PlayerController.h"
#include "UObject/UnrealType.h"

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

	int32 MoveActualStacks(UFGInventoryComponent* Source, UFGInventoryComponent* Destination,
		TSubclassOf<UFGItemDescriptor> Item, int32 Count)
	{
		if (Source == Destination) return 0;
		const FArrayProperty* Stacks = FindFProperty<FArrayProperty>(Source->GetClass(), TEXT("mInventoryStacks"));
		if (!Stacks) return 0;
		const int32 Size = FScriptArrayHelper_InContainer(Stacks, Source).Num();
		int32 Remaining = Source->GetNumItems(Item);
		int32 Moved = 0;
		for (int32 Index = 0; Index < Size && Moved < Count && Remaining > 0; ++Index)
		{
			FInventoryStack Stack;
			if (!Source->GetStackFromIndex(Index, Stack) || Stack.Item.GetItemClass() != Item) continue;
			Stack.NumItems = FMath::Min(Count - Moved, Stack.NumItems);
			const int32 Added = Destination->AddStack(Stack, true);
			if (Added <= 0) continue;
			Source->RemoveFromIndex(Index, Added, Destination);

			// World crates can destroy themselves immediately when emptied.
			const int32 After = IsValid(Source) ? Source->GetNumItems(Item) : 0;
			const int32 Removed = FMath::Clamp(Remaining - After, 0, Added);
			if (Removed < Added) Destination->Remove(Item, Added - Removed);
			Moved += Removed;
			Remaining = After;
		}
		return Moved;
	}
}

FMcpToolResult ToolTransferMachineItem(const TSharedPtr<FJsonObject>& Args)
{
	McpFactory::FTarget Target;
	if (!Target.Read(Args)) return {true, TEXT("{\"error\":\"valid x,y,z and radius_m required\"}")};
	FString Slot, Query;
	// The item comes from (or returns to) a real wallet inventory: player, storage or worker.
	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args) || Wallet.Mode == TEXT("depot"))
		return {true, TEXT("{\"error\":\"charge_from must be player, storage (with storage_x,y,z) or worker\"}")};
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
		UFGInventoryComponent* Player = Wallet.Resolve(World) ? Wallet.Inventory : nullptr;
		if (!Machine || !Player)
		{
			Result = {true, TEXT("{\"error\":\"machine or wallet inventory unavailable\"}")};
			return;
		}
		TArray<FString> Near;
		const TSubclassOf<UFGItemDescriptor> Item = McpInternal::FindItemDescriptor(Query, Near);
		if (!Item)
		{
			Result = {true, TEXT("{\"error\":\"item not found\"}")};
			return;
		}

		// The potential inventory holds both Power Shards and Somersloops in typed slots;
		// the native filter decides (and requires the matching research).
		if (bToMachine && Slot == TEXT("potential") && !Machine->IsItemAllowed(Item))
		{
			Result = {true, TEXT("{\"error\":\"this machine's shard slots do not accept that item now; the unlocking research may be missing\"}")};
			return;
		}
		UFGInventoryComponent* Source = bToMachine ? Player : Machine;
		UFGInventoryComponent* Destination = bToMachine ? Machine : Player;
		const int32 Moved = McpFactory::MoveActualStacks(Source, Destination, Item, Count);

		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("machine"), Factory->GetClass()->GetName());
		Reply->SetStringField(TEXT("item"), McpInternal::ItemName(Item));
		Reply->SetNumberField(TEXT("requested"), Count);
		Reply->SetNumberField(TEXT("moved"), Moved);
		Reply->SetNumberField(Wallet.Mode == TEXT("worker") ? TEXT("workerCount") : Wallet.Mode == TEXT("storage") ? TEXT("storageCount") : TEXT("playerCount"), Player->GetNumItems(Item));
		Reply->SetNumberField(TEXT("machineCount"), Machine->GetNumItems(Item));
		if (Slot == TEXT("potential"))
		{
			Reply->SetNumberField(TEXT("maxClockPercent"), 100.f * Factory->GetCurrentMaxPotential());
			Reply->SetNumberField(TEXT("maxProductionMultiplier"), Factory->GetCurrentMaxProductionBoost());
		}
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

		// Read the machine back and only report success when it holds what was requested.
		const bool bStandbyNow = McpInternal::ReflectBoolField(Factory, TEXT("mIsProductionPaused"));
		const float PendingPotential = McpInternal::ReflectFloatField(Factory, TEXT("mPendingPotential"), 1.f);
		const float PendingBoost = McpInternal::ReflectFloatField(Factory, TEXT("mPendingProductionBoost"), 1.f);
		const bool bApplied = (!bClock || FMath::IsNearlyEqual(PendingPotential, Potential, 1e-3f))
			&& (!bBoost || FMath::IsNearlyEqual(PendingBoost, static_cast<float>(Boost), 1e-3f))
			&& (!bPause || bStandbyNow == bStandby);
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("applied"), bApplied);
		if (!bApplied) Reply->SetStringField(TEXT("error"), TEXT("machine readback does not match the requested settings"));
		Reply->SetStringField(TEXT("machine"), Factory->GetClass()->GetName());
		const UClass* Recipe = Cast<UClass>(McpInternal::ReflectObjectField(Factory, TEXT("mCurrentRecipe")));
		Reply->SetStringField(TEXT("activeRecipe"), Recipe ? Recipe->GetName() : TEXT("none"));
		Reply->SetBoolField(TEXT("standby"), bStandbyNow);
		Reply->SetNumberField(TEXT("clockPercent"), 100.f * McpInternal::ReflectFloatField(Factory, TEXT("mCurrentPotential"), 1.f));
		Reply->SetNumberField(TEXT("pendingClockPercent"), 100.f * PendingPotential);
		Reply->SetNumberField(TEXT("pendingProductionMultiplier"), PendingBoost);
		Reply->SetNumberField(TEXT("maxClockPercent"), 100.f * MaxPotential);
		Reply->SetNumberField(TEXT("maxProductionMultiplier"), MaxBoost);
		Result = {!bApplied, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolTransferItems(const TSharedPtr<FJsonObject>& Args, AMcpWorker* ReachingWorker)
{
	const TSharedPtr<FJsonObject>* FromArgs = nullptr;
	const TSharedPtr<FJsonObject>* ToArgs = nullptr;
	McpFactory::FTarget From, To;
	FString FromSlot, ToSlot, FromWorker, ToWorker, Query;
	const auto ReadEndpoint = [](const TSharedPtr<FJsonObject>& Endpoint, McpFactory::FTarget& Target,
		FString& Slot, FString& Worker)
	{
		if (!Endpoint->TryGetStringField(TEXT("slot"), Slot) || !McpInternal::ReadWorkerName(Endpoint, Worker))
			return false;
		return Slot == TEXT("worker") ? !Worker.IsEmpty() : Worker.IsEmpty() && Target.Read(Endpoint);
	};
	int32 Count = 1;
	if (!Args->TryGetObjectField(TEXT("from"), FromArgs) || !Args->TryGetObjectField(TEXT("to"), ToArgs)
		|| !ReadEndpoint(*FromArgs, From, FromSlot, FromWorker) || !ReadEndpoint(*ToArgs, To, ToSlot, ToWorker)
		|| !Args->TryGetStringField(TEXT("item"), Query) || Query.IsEmpty()
		|| (Args->HasField(TEXT("count")) && !Args->TryGetNumberField(TEXT("count"), Count))
		|| Count < 1 || Count > 10000)
		return {true, TEXT("{\"error\":\"item, positive count and two endpoints required; use x,y,z,slot or slot=worker and worker name\"}")};

	const bool bFromWorker = FromSlot == TEXT("worker");
	const bool bToWorker = ToSlot == TEXT("worker");
	const bool bFromStorage = FromSlot == TEXT("storage") || FromSlot == TEXT("crate") || FromSlot == TEXT("shop");
	const bool bToStorage = ToSlot == TEXT("storage");
	if (!(bFromStorage || bFromWorker || FromSlot == TEXT("output"))
		|| !(bToStorage || bToWorker || ToSlot == TEXT("input") || ToSlot == TEXT("fuel"))
		|| ((FromSlot == TEXT("output") || FromSlot == TEXT("shop")) && !bToStorage && !bToWorker))
		return {true, TEXT("{\"error\":\"transfer from storage, crate or worker to storage, worker, input or fuel; output and shop go to storage or worker\"}")};

	FMcpToolResult Result{true, TEXT("{\"error\":\"two distinct inventories within radius required\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		const auto Resolve = [&](const McpFactory::FTarget& Target, const FString& Slot, const FString& WorkerName) -> UFGInventoryComponent*
		{
			if (Slot == TEXT("worker"))
			{
				AMcpWorker* Worker = McpInternal::FindWorker(World, WorkerName);
				return Worker ? Worker->GetItems() : nullptr;
			}
			if (Slot == TEXT("storage"))
			{
				McpInternal::FWallet Wallet;
				Wallet.Mode = TEXT("storage");
				Wallet.StorageAt = Target.At;
				Wallet.RadiusCm = Target.RadiusCm;
				return Wallet.Resolve(World) ? Wallet.Inventory : nullptr;
			}
			if (Slot == TEXT("shop"))
			{
				// AWESOME Shop part bundles wait in the shop's own inventory after purchase.
				AFGBuildableResourceSinkShop* Shop = nullptr;
				double Best = FMath::Square(Target.RadiusCm);
				for (TActorIterator<AFGBuildableResourceSinkShop> It(World); It; ++It)
				{
					const double Distance = FVector::DistSquared(It->GetActorLocation(), Target.At);
					if (Distance > Best) continue;
					Best = Distance;
					Shop = *It;
				}
				return Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Shop, TEXT("mShopInventory")));
			}
			if (Slot == TEXT("crate"))
			{
				AFGCrate* Crate = nullptr;
				double Best = FMath::Square(Target.RadiusCm);
				for (TActorIterator<AFGCrate> It(World); It; ++It)
				{
					const double Distance = FVector::DistSquared(It->GetActorLocation(), Target.At);
					if (Distance > Best) continue;
					Best = Distance;
					Crate = *It;
				}
				return Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Crate, TEXT("mInventory")));
			}
			return Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(
				McpInternal::FindFactoryNear(World, Target.At, Target.RadiusCm), McpFactory::InventoryField(Slot)));
		};
		UFGInventoryComponent* Source = Resolve(From, FromSlot, FromWorker);
		UFGInventoryComponent* Destination = Resolve(To, ToSlot, ToWorker);
		if (!Source || !Destination || Source == Destination) return;
		if (ReachingWorker && (!ReachingWorker->CanReachActor(Source->GetOwner())
			|| !ReachingWorker->CanReachActor(Destination->GetOwner())))
		{
			Result = {true, TEXT("{\"error\":\"queued transfer endpoint is outside worker reach\"}")};
			return;
		}

		TArray<FString> Near;
		const auto Item = McpInternal::FindItemDescriptor(Query, Near);
		if (!Item)
		{
			Result = {true, TEXT("{\"error\":\"item not found\"}")};
			return;
		}

		const int32 Before = Source->GetNumItems(Item);
		const int32 Moved = McpFactory::MoveActualStacks(Source, Destination, Item, Count);
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("item"), McpInternal::ItemName(Item));
		Reply->SetNumberField(TEXT("moved"), Moved);
		Reply->SetNumberField(TEXT("sourceCount"), Before - Moved);
		Reply->SetNumberField(TEXT("destinationCount"), Destination->GetNumItems(Item));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
