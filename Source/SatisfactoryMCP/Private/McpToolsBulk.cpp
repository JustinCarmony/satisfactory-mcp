#include "McpToolsInternal.h"
#include "McpWorker.h"

#include "Buildables/FGBuildableGeneratorFuel.h"
#include "EngineUtils.h"
#include "FGInventoryComponent.h"

namespace McpBulk
{
	FMcpToolResult Error(const FString& Text)
	{
		const auto Result = MakeShared<FJsonObject>();
		Result->SetStringField(TEXT("error"), Text);
		return {true, McpInternal::FinishJson(Result)};
	}

	bool Point(const TSharedPtr<FJsonObject>& Args, FVector& At)
	{
		if (!Args->TryGetNumberField(TEXT("x"), At.X) || !Args->TryGetNumberField(TEXT("y"), At.Y)
			|| !Args->TryGetNumberField(TEXT("z"), At.Z)) return false;
		At *= 100.0;
		return !At.ContainsNaN() && At.GetAbsMax() < WORLD_MAX;
	}
}

FMcpToolResult ToolRefuelGenerators(const TSharedPtr<FJsonObject>& Args, AMcpWorker* ReachingWorker)
{
	FVector At;
	double Radius = 3.0;
	int32 Count = 100;
	FString Query;
	McpInternal::FWallet Wallet;
	if (!McpBulk::Point(Args, At) || !Wallet.Read(Args)
		|| (Args->HasField(TEXT("radius_m")) && !Args->TryGetNumberField(TEXT("radius_m"), Radius))
		|| !FMath::IsFinite(Radius) || Radius <= 0.0 || Radius > 1000.0
		|| (Args->HasField(TEXT("count")) && !Args->TryGetNumberField(TEXT("count"), Count))
		|| Count <= 0 || Count > 5000
		|| (Args->HasField(TEXT("item")) && !Args->TryGetStringField(TEXT("item"), Query)))
		return McpBulk::Error(TEXT("valid center x,y,z, radius up to 1000 m, target count and payment wallet required"));
	if (Wallet.Mode == TEXT("depot"))
		return McpBulk::Error(TEXT("withdraw Depot fuel to a worker or storage first"));

	FMcpToolResult Result = McpBulk::Error(TEXT("fuel source unavailable"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World || !Wallet.Resolve(World) || !Wallet.Inventory) return;
		TSubclassOf<UFGItemDescriptor> Item;
		if (!Query.IsEmpty())
		{
			TArray<FString> Near;
			Item = McpInternal::FindItemDescriptor(Query, Near);
			if (!Item)
			{
				Result = McpBulk::Error(TEXT("fuel item not found"));
				return;
			}
		}
		TArray<FInventoryStack> Available;
		Wallet.Inventory->GetInventoryStacks(Available, false);
		TArray<AFGBuildableGeneratorFuel*> Generators;
		for (TActorIterator<AFGBuildableGeneratorFuel> It(World); It; ++It)
		{
			if (FVector::DistSquared(At, It->GetActorLocation()) <= FMath::Square(Radius * 100.0)) Generators.Add(*It);
		}
		Generators.Sort([&](const AFGBuildableGeneratorFuel& A, const AFGBuildableGeneratorFuel& B)
		{
			return FVector::DistSquared(At, A.GetActorLocation()) < FVector::DistSquared(At, B.GetActorLocation());
		});

		TArray<TSharedPtr<FJsonValue>> Rows;
		int32 TotalMoved = 0;
		int32 Unfilled = 0;
		for (AFGBuildableGeneratorFuel* Generator : Generators)
		{
			auto Row = McpInternal::WorkerPosition(Generator->GetActorLocation());
			UFGInventoryComponent* Destination = Cast<UFGInventoryComponent>(
				McpInternal::ReflectObjectField(Generator, TEXT("mFuelInventory")));
			TSubclassOf<UFGItemDescriptor> Fuel = Item;
			if (!Fuel && Destination)
			{
				for (const auto& Candidate : Available)
				{
					const auto CandidateItem = Candidate.Item.GetItemClass();
					if (Generator->IsValidFuel(CandidateItem) && Wallet.Count(CandidateItem) > 0)
					{
						Fuel = CandidateItem;
						break;
					}
				}
			}
			int32 Moved = 0;
			int32 Stocked = 0;
			if (ReachingWorker && (!ReachingWorker->CanReachActor(Generator)
				|| !ReachingWorker->CanReachActor(Wallet.Inventory->GetOwner())))
				Row->SetStringField(TEXT("reason"), TEXT("generator or fuel source is outside worker reach"));
			else if (Destination && Fuel && Generator->IsValidFuel(Fuel))
			{
				const int32 Existing = Destination->GetNumItems(Fuel);
				Moved = McpFactory::MoveActualStacks(Wallet.Inventory, Destination, Fuel, FMath::Max(0, Count - Existing));
				Stocked = Existing + Moved;
				Row->SetStringField(TEXT("item"), McpInternal::ItemName(Fuel));
				Row->SetNumberField(TEXT("count"), Stocked);
				if (Stocked < Count) Row->SetStringField(TEXT("reason"), TEXT("source fuel or generator inventory space is insufficient"));
			}
			else if (Destination && !Item)
			{
				TArray<FInventoryStack> Existing;
				Destination->GetInventoryStacks(Existing, false);
				for (const auto& Stack : Existing)
				{
					if (Generator->IsValidFuel(Stack.Item.GetItemClass())) Stocked += Stack.NumItems;
				}
				if (Stocked < Count) Row->SetStringField(TEXT("reason"), TEXT("no compatible fuel in the source"));
			}
			else Row->SetStringField(TEXT("reason"), TEXT("no compatible fuel or item inventory"));
			if (Stocked < Count) ++Unfilled;
			Row->SetNumberField(TEXT("moved"), Moved);
			TotalMoved += Moved;
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("moved"), TotalMoved);
		Reply->SetNumberField(TEXT("unfilled"), Unfilled);
		Reply->SetNumberField(TEXT("matched"), Generators.Num());
		Reply->SetArrayField(TEXT("generators"), Rows);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
