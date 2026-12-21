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
		TArray<TSubclassOf<UFGSchematic>> Purchase;
		for (const TSubclassOf<UFGSchematic>& Candidate : Known)
		{
			if (!Candidate) continue;
			if (Candidate->GetName().Equals(Schematic, ESearchCase::IgnoreCase)
				|| UFGSchematic::GetSchematicDisplayName(Candidate).ToString().Equals(Schematic, ESearchCase::IgnoreCase))
			{
				Purchase.Add(Candidate);
				break;
			}
		}
		if (Purchase.IsEmpty())
		{
			Result = {true, TEXT("{\"error\":\"exact shop schematic not found\"}")};
			return;
		}
		const int32 Cost = Sink->GetCostOfSchematics(Purchase);
		const bool bAlreadyPurchased = Manager->IsSchematicPurchased(Purchase[0]);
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
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("schematic"), Purchase[0]->GetName());
		Reply->SetBoolField(TEXT("purchased"), bPurchased);
		Reply->SetBoolField(TEXT("alreadyPurchased"), bAlreadyPurchased);
		Reply->SetNumberField(TEXT("cost"), Cost);
		Reply->SetNumberField(TEXT("spent"), Before - Wallet.Count(Coupon));
		Reply->SetNumberField(Wallet.Mode == TEXT("worker") ? TEXT("workerCoupons") : TEXT("playerCoupons"), Wallet.Count(Coupon));
		// Item rewards (part bundles) land in the shop's own inventory, not the wallet.
		if (UFGInventoryComponent* ShopItems = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Shop, TEXT("mShopInventory"))))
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
