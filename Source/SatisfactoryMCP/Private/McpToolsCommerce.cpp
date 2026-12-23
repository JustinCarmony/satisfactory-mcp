#include "McpToolsInternal.h"
#include "McpWorker.h"

#include "Buildables/FGCentralStorageContainer.h"
#include "Buildables/FGBuildableResourceSink.h"
#include "Buildables/FGBuildableResourceSinkShop.h"
#include "EngineUtils.h"
#include "FGCentralStorageSubsystem.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "FGResourceSinkSubsystem.h"
#include "FGSchematic.h"
#include "FGSchematicManager.h"
#include "Unlocks/FGUnlockGiveItem.h"
#include "GameFramework/PlayerController.h"

namespace McpCommerce
{
	bool ReadLocation(const TSharedPtr<FJsonObject>& Args, FVector& At)
	{
		if (!Args->TryGetNumberField(TEXT("x"), At.X)
			|| !Args->TryGetNumberField(TEXT("y"), At.Y)
			|| !Args->TryGetNumberField(TEXT("z"), At.Z) || At.ContainsNaN()) return false;
		At *= 100.0;
		return true;
	}

	template<typename T>
	T* FindNearby(UWorld* World, const FVector& At)
	{
		T* Closest = nullptr;
		double Best = FMath::Square(300.0);
		for (TActorIterator<T> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double Distance = FVector::DistSquared(At, It->GetActorLocation());
			if (Distance >= Best) continue;
			Best = Distance;
			Closest = *It;
		}
		return Closest;
	}

	UFGInventoryComponent* ReceivingInventory(UWorld* World, const FString& WorkerName = {})
	{
		if (WorkerName.IsEmpty())
			return Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(McpInternal::LocalCharacter(World), TEXT("mInventory")));
		AMcpWorker* Worker = McpInternal::FindWorker(World, WorkerName);
		return Worker ? Worker->GetItems() : nullptr;
	}

	TSubclassOf<UFGItemDescriptor> CouponClass(AFGResourceSinkSubsystem* Sink)
	{
		return Cast<UClass>(McpInternal::ReflectObjectField(Sink, TEXT("mCouponClass")));
	}
}

FMcpToolResult ToolGetSinkStatus()
{
	FMcpToolResult Result{true, TEXT("{\"error\":\"resource sink subsystem unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGResourceSinkSubsystem* Sink = World ? AFGResourceSinkSubsystem::Get(World) : nullptr;
		if (!Sink) return;
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("points"), static_cast<double>(Sink->GetNumTotalPoints(EResourceSinkTrack::RST_Default)));
		Reply->SetNumberField(TEXT("explorationPoints"), static_cast<double>(Sink->GetNumTotalPoints(EResourceSinkTrack::RST_Exploration)));
		Reply->SetNumberField(TEXT("pointsToNextCoupon"), static_cast<double>(Sink->GetNumPointsToNextCoupon(EResourceSinkTrack::RST_Default)));
		Reply->SetNumberField(TEXT("couponsAvailable"), McpInternal::ReflectIntField(Sink, TEXT("mNumResourceSinkCoupons")));
		if (UFGInventoryComponent* Inv = McpCommerce::ReceivingInventory(World))
		{
			if (const auto Coupon = McpCommerce::CouponClass(Sink))
			{
				Reply->SetNumberField(TEXT("playerCoupons"), Inv->GetNumItems(Coupon));
			}
		}
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolClaimSinkCoupons(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	FString WorkerName;
	if (!McpInternal::ReadWorkerName(Args, WorkerName)) return {true, TEXT("{\"error\":\"invalid worker name\"}")};
	int32 Count = 1;
	Args->TryGetNumberField(TEXT("count"), Count);
	if (!McpCommerce::ReadLocation(Args, At) || Count < 1 || Count > 10000)
	{
		return {true, TEXT("{\"error\":\"valid sink x,y,z and a positive count required\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"resource sink or player inventory unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGResourceSinkSubsystem* System = World ? AFGResourceSinkSubsystem::Get(World) : nullptr;
		if (!System) return;
		AFGBuildableResourceSink* Sink = McpCommerce::FindNearby<AFGBuildableResourceSink>(World, At);
		UFGInventoryComponent* Printed = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Sink, TEXT("mCouponInventory")));
		UFGInventoryComponent* Destination = McpCommerce::ReceivingInventory(World, WorkerName);
		const auto Coupon = McpCommerce::CouponClass(System);
		if (!Printed || !Destination || !Coupon) return;
		const int32 Needed = FMath::Max(0, Count - Printed->GetNumItems(Coupon));
		const int32 Claimed = Needed > 0 ? Sink->ClaimCoupons(Needed) : 0;
		const int32 Available = FMath::Min(Count, Printed->GetNumItems(Coupon));
		const int32 Moved = Available > 0 ? Destination->AddStack(FInventoryStack(Available, Coupon), true) : 0;
		if (Moved > 0) Printed->Remove(Coupon, Moved);
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("printed"), Claimed);
		Reply->SetNumberField(TEXT("moved"), Moved);
		Reply->SetNumberField(WorkerName.IsEmpty() ? TEXT("playerCoupons") : TEXT("workerCoupons"), Destination->GetNumItems(Coupon));
		Reply->SetNumberField(TEXT("unclaimedInSink"), Printed->GetNumItems(Coupon));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolBuySinkSchematic(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	FString Schematic;
	if (!McpCommerce::ReadLocation(Args, At) || !Args->TryGetStringField(TEXT("schematic"), Schematic) || Schematic.IsEmpty())
	{
		return {true, TEXT("{\"error\":\"valid shop x,y,z and an exact schematic name or class required\"}")};
	}
	int32 Count = 1;
	if (Args->HasField(TEXT("count")))
	{
		double CountD = 0.0;
		if (!Args->TryGetNumberField(TEXT("count"), CountD) || !FMath::IsFinite(CountD)
			|| FMath::Abs(CountD - FMath::RoundToDouble(CountD)) > 1e-6)
		{
			return {true, TEXT("{\"error\":\"count must be an integer from 1 to 100\"}")};
		}
		Count = FMath::RoundToInt(CountD);
		if (Count < 1 || Count > 100)
		{
			return {true, TEXT("{\"error\":\"count must be an integer from 1 to 100\"}")};
		}
	}
	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args)) return {true, TEXT("{\"error\":\"invalid charge_from or storage coordinates\"}")};
	FMcpToolResult Result{true, TEXT("{\"error\":\"shop, schematic manager, or player inventory unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGResourceSinkSubsystem* Sink = World ? AFGResourceSinkSubsystem::Get(World) : nullptr;
		if (!Sink) return;
		AFGBuildableResourceSinkShop* Shop = McpCommerce::FindNearby<AFGBuildableResourceSinkShop>(World, At);
		AFGSchematicManager* Manager = AFGSchematicManager::Get(World);
		const auto Coupon = McpCommerce::CouponClass(Sink);
		if (!Shop || !Manager || !Coupon || !Wallet.Resolve(World)) return;
		TArray<TSubclassOf<UFGSchematic>> Known;
		Manager->GetAllSchematicsOfType(ESchematicType::EST_ResourceSink, Known);
		TSubclassOf<UFGSchematic> Matched = nullptr;
		for (const TSubclassOf<UFGSchematic>& Candidate : Known)
		{
			if (!Candidate) continue;
			if (Candidate->GetName().Equals(Schematic, ESearchCase::IgnoreCase)
				|| UFGSchematic::GetSchematicDisplayName(Candidate).ToString().Equals(Schematic, ESearchCase::IgnoreCase))
			{
				Matched = Candidate;
				break;
			}
		}
		if (!Matched)
		{
			Result = {true, TEXT("{\"error\":\"exact shop schematic not found\"}")};
			return;
		}

		// Inspect whether this schematic grants items into mShopInventory (repeatable part bundles).
		TArray<FItemAmount> PerBundleItems;
		for (UFGUnlock* Unlock : UFGSchematic::GetUnlocks(Matched))
		{
			if (!IsValid(Unlock) || !Unlock->IsA(UFGUnlockGiveItem::StaticClass())) continue;
			PerBundleItems.Append(McpInternal::ReflectItemAmountArray(Unlock, TEXT("mItemsToGive")));
		}
		PerBundleItems = McpInternal::MergeAmounts(PerBundleItems);
		const bool bGivesItems = !PerBundleItems.IsEmpty();

		if (Count > 1 && !bGivesItems)
		{
			Result = {true, TEXT("{\"error\":\"count > 1 is only valid for repeatable item-bundle shop schematics\"}")};
			return;
		}

		TArray<TSubclassOf<UFGSchematic>> Purchase;
		Purchase.Reserve(Count);
		for (int32 i = 0; i < Count; ++i) Purchase.Add(Matched);

		const int32 Cost = Sink->GetCostOfSchematics(Purchase);
		const bool bAlreadyPurchased = Manager->IsSchematicPurchased(Matched);
		UFGInventoryComponent* ShopItems = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Shop, TEXT("mShopInventory")));

		auto CountShopSlots = [&](int32& OutUsed, int32& OutTotal)
		{
			OutUsed = 0;
			OutTotal = 0;
			if (!ShopItems) return;
			if (const FArrayProperty* StacksProp = FindFProperty<FArrayProperty>(ShopItems->GetClass(), TEXT("mInventoryStacks")))
			{
				OutTotal = FScriptArrayHelper_InContainer(StacksProp, ShopItems).Num();
			}
			TArray<FInventoryStack> CurStacks;
			ShopItems->GetInventoryStacks(CurStacks, false);
			OutUsed = CurStacks.Num();
		};

		// Refuse before spending any coupons if the 30-slot shop inventory cannot fit the planned purchase.
		if (!bAlreadyPurchased && bGivesItems)
		{
			TArray<FInventoryStack> PlannedStacks;
			for (int32 i = 0; i < Count; ++i)
			{
				for (const FItemAmount& Line : PerBundleItems)
				{
					if (Line.ItemClass && Line.Amount > 0) PlannedStacks.Emplace(Line.Amount, Line.ItemClass);
				}
			}
			const bool bNativeFits = Shop->CanInventoryFitPlannedPurchase(Purchase);
			const bool bInvFits = !ShopItems || ShopItems->HasEnoughSpaceForStacks(PlannedStacks);
			if (!bNativeFits || !bInvFits)
			{
				int32 UsedSlots = 0, TotalSlots = 0;
				CountShopSlots(UsedSlots, TotalSlots);
				TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
				Err->SetStringField(TEXT("error"), TEXT("shop_inventory_full"));
				Err->SetStringField(TEXT("message"), TEXT("AWESOME Shop inventory cannot fit this purchase without overflowing; withdraw items from slot 'shop' first"));
				Err->SetStringField(TEXT("schematic"), Matched->GetName());
				Err->SetNumberField(TEXT("count"), Count);
				Err->SetNumberField(TEXT("cost"), Cost);
				Err->SetNumberField(TEXT("spent"), 0);
				Err->SetNumberField(TEXT("shopUsedSlots"), UsedSlots);
				Err->SetNumberField(TEXT("shopTotalSlots"), TotalSlots);
				if (ShopItems)
				{
					TArray<FInventoryStack> Stacks;
					ShopItems->GetInventoryStacks(Stacks);
					Err->SetArrayField(TEXT("shopInventory"), McpInternal::StacksToJson(Stacks));
				}
				Result = {true, McpInternal::FinishJson(Err)};
				return;
			}
		}

		const int32 Before = Wallet.Count(Coupon);
		bool bPurchased = false;
		// Native checkout needs a player-owned component. Its payment
		// argument can refer to the temporary component without rebinding the pawn.
		if (!bAlreadyPurchased)
		{
			AFGCharacterPlayer* Pioneer = McpInternal::LocalCharacter(World);
			const auto Checkout = [&](UFGInventoryComponent* Payment)
			{
				bPurchased = Shop->PurchaseResourceSinkSchematics(Payment, Purchase);
			};
			const TArray<FItemAmount> CouponCost{FItemAmount(Coupon, Cost)};
			const bool bPaymentAvailable = Pioneer && (Wallet.WorkerName.IsEmpty()
				? McpInternal::WithPlayerWallet(World, Pioneer, Wallet, CouponCost, Checkout, true)
				: McpInternal::WithWalletInventory(World, Wallet, CouponCost, Checkout, Pioneer));
			if (!bPaymentAvailable)
			{
				Result = {true, TEXT("{\"error\":\"selected wallet cannot cover the full coupon cost\"}")};
				return;
			}
		}
		int32 UsedSlots = 0, TotalSlots = 0;
		CountShopSlots(UsedSlots, TotalSlots);

		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("schematic"), Matched->GetName());
		Reply->SetNumberField(TEXT("count"), Count);
		Reply->SetBoolField(TEXT("purchased"), bPurchased);
		Reply->SetBoolField(TEXT("alreadyPurchased"), bAlreadyPurchased);
		Reply->SetNumberField(TEXT("cost"), Cost);
		Reply->SetNumberField(TEXT("spent"), Before - Wallet.Count(Coupon));
		Reply->SetNumberField(Wallet.Mode == TEXT("worker") ? TEXT("workerCoupons") : TEXT("playerCoupons"), Wallet.Count(Coupon));
		Reply->SetNumberField(TEXT("shopUsedSlots"), UsedSlots);
		Reply->SetNumberField(TEXT("shopTotalSlots"), TotalSlots);
		// Item rewards (part bundles) land in the shop's own inventory, not the wallet.
		if (ShopItems)
		{
			TArray<FInventoryStack> Stacks;
			ShopItems->GetInventoryStacks(Stacks);
			Reply->SetArrayField(TEXT("shopInventory"), McpInternal::StacksToJson(Stacks));
		}
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolGetDepotStatus()
{
	FMcpToolResult Result{true, TEXT("{\"error\":\"dimensional depot unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCentralStorageSubsystem* Depot = World ? AFGCentralStorageSubsystem::Get(World) : nullptr;
		if (!Depot) return;
		TArray<FItemAmount> Items;
		Depot->GetAllItemsFromCentralStorage(Items);
		int32 Uploaders = 0;
		for (TActorIterator<AFGCentralStorageContainer> It(World); It; ++It)
		{
			if (IsValid(*It)) ++Uploaders;
		}
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetArrayField(TEXT("items"), McpInternal::AmountsToJson(Items));
		Reply->SetNumberField(TEXT("uploaders"), Uploaders);
		Reply->SetNumberField(TEXT("uploadSecondsPerItem"), Depot->GetCentralStorageTimeToUpload());
		Reply->SetNumberField(TEXT("stackLimitPerItem"), McpInternal::ReflectIntField(Depot, TEXT("mItemStackLimit")));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolWithdrawDepot(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	FString WorkerName;
	if (!McpInternal::ReadWorkerName(Args, WorkerName)) return {true, TEXT("{\"error\":\"invalid worker name\"}")};
	int32 Count = 1;
	Args->TryGetNumberField(TEXT("count"), Count);
	if (!Args->TryGetStringField(TEXT("item"), Query) || Query.IsEmpty() || Count < 1 || Count > 10000)
	{
		return {true, TEXT("{\"error\":\"item and a positive count required\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"dimensional depot or player inventory unavailable\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCentralStorageSubsystem* Depot = World ? AFGCentralStorageSubsystem::Get(World) : nullptr;
		UFGInventoryComponent* Destination = World ? McpCommerce::ReceivingInventory(World, WorkerName) : nullptr;
		if (!Depot || !Destination) return;
		TArray<FString> Near;
		const auto Item = McpInternal::FindItemDescriptor(Query, Near);
		if (!Item)
		{
			Result = {true, TEXT("{\"error\":\"item not found\"}")};
			return;
		}
		const int32 Available = FMath::Min(Count, Depot->GetNumItemsFromCentralStorage(Item));
		const int32 Added = Available > 0 ? Destination->AddStack(FInventoryStack(Available, Item), true) : 0;
		const int32 Removed = Added > 0 ? Depot->TryRemoveItemsFromCentralStorage(Item, Added) : 0;
		if (Removed < Added) Destination->Remove(Item, Added - Removed);
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("item"), McpInternal::ItemName(Item));
		Reply->SetNumberField(TEXT("moved"), Removed);
		Reply->SetNumberField(WorkerName.IsEmpty() ? TEXT("playerCount") : TEXT("workerCount"), Destination->GetNumItems(Item));
		Reply->SetNumberField(TEXT("depotCount"), Depot->GetNumItemsFromCentralStorage(Item));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
