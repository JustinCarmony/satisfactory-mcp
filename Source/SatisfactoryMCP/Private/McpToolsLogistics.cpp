#include "McpToolsInternal.h"
#include "McpLogisticsMath.h"

#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableConveyorBase.h"
#include "Buildables/FGBuildableDroneStation.h"
#include "Buildables/FGBuildableSplitterSmart.h"
#include "Components/SplineComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGConveyorChainActor.h"
#include "FGDroneStationInfo.h"
#include "FGFactoryConnectionComponent.h"
#include "HAL/PlatformProcess.h"
#include "Resources/FGAnyUndefinedDescriptor.h"
#include "Resources/FGNoneDescriptor.h"
#include "Resources/FGOverflowDescriptor.h"
#include "Resources/FGWildCardDescriptor.h"

namespace McpLogistics
{
	bool ReadPoint(const TSharedPtr<FJsonObject>& Object, FVector& Out)
	{
		if (!Object->TryGetNumberField(TEXT("x"), Out.X) || !Object->TryGetNumberField(TEXT("y"), Out.Y)
			|| !Object->TryGetNumberField(TEXT("z"), Out.Z)) return false;
		Out *= 100.0;
		return !Out.ContainsNaN();
	}

	TSharedPtr<FJsonObject> PointJson(const FVector& Cm)
	{
		auto At = MakeShared<FJsonObject>();
		At->SetNumberField(TEXT("x"), FMath::RoundToDouble(Cm.X) / 100.0);
		At->SetNumberField(TEXT("y"), FMath::RoundToDouble(Cm.Y) / 100.0);
		At->SetNumberField(TEXT("z"), FMath::RoundToDouble(Cm.Z) / 100.0);
		return At;
	}

	// Port description: owning actor, port component name and its world position.
	TSharedPtr<FJsonValue> PortJson(const UFGFactoryConnectionComponent* Port)
	{
		if (!Port) return MakeShared<FJsonValueNull>();
		auto Json = MakeShared<FJsonObject>();
		const AFGBuildable* Owner = Port->GetOuterBuildable();
		Json->SetStringField(TEXT("actor"), Owner ? Owner->GetName() : TEXT("?"));
		Json->SetStringField(TEXT("class"), Owner ? Owner->GetClass()->GetName() : TEXT("?"));
		Json->SetStringField(TEXT("port"), Port->GetName());
		Json->SetObjectField(TEXT("at"), PointJson(Port->GetComponentLocation()));
		return MakeShared<FJsonValueObject>(Json);
	}

	template <typename T>
	T* FindNearest(UWorld* World, const FVector& At, double RadiusCm)
	{
		T* Best = nullptr;
		double BestDistance = FMath::Square(RadiusCm);
		for (TActorIterator<T> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double Distance = FVector::DistSquared(It->GetActorLocation(), At);
			if (Distance > BestDistance) continue;
			BestDistance = Distance;
			Best = *It;
		}
		return Best;
	}

	// Nearest belt or lift by distance to its path, not its actor origin.
	AFGBuildableConveyorBase* FindBeltNear(UWorld* World, const FVector& At, double RadiusCm, double& OutDistanceCm)
	{
		AFGBuildableConveyorBase* Best = nullptr;
		double BestDistance = RadiusCm;
		for (TActorIterator<AFGBuildableConveyorBase> It(World); It; ++It)
		{
			AFGBuildableConveyorBase* Belt = *It;
			if (!IsValid(Belt) || FVector::Dist(Belt->GetActorLocation(), At) > RadiusCm + 6000.0) continue;
			FVector Location, Direction;
			Belt->GetLocationAndDirectionAtOffset(Belt->FindOffsetClosestToLocation(At), Location, Direction);
			const double Distance = FVector::Dist(Location, At);
			if (Distance > BestDistance) continue;
			BestDistance = Distance;
			Best = Belt;
		}
		OutDistanceCm = BestDistance;
		return Best;
	}

	struct FBeltSample
	{
		bool bKnown = false;
		int32 Items = 0;
		double Signature = 0.0;
		TMap<FString, int32> Counts;
	};

	FBeltSample SampleItems(AFGBuildableConveyorBase* Belt)
	{
		FBeltSample Sample;
		auto* Chain = Cast<AFGConveyorChainActor>(McpInternal::ReflectObjectField(Belt, TEXT("mConveyorChainActor")));
		if (!Chain) return Sample;
		TArray<FConveyorBeltItem*> Items;
		Chain->GetItemsForSegment(Belt, Items);
		Sample.bKnown = true;
		for (const FConveyorBeltItem* Item : Items)
		{
			if (!Item) continue;
			++Sample.Items;
			Sample.Signature += Item->Offset + 0.5 * Item->LocalOffset;
			++Sample.Counts.FindOrAdd(McpInternal::ItemName(Item->Item.GetItemClass()));
		}
		return Sample;
	}

	UFGFactoryConnectionComponent* BeltEnd(AFGBuildableConveyorBase* Belt, EFactoryConnectionDirection Direction)
	{
		for (const TCHAR* Field : {TEXT("mConnection0"), TEXT("mConnection1")})
		{
			auto* Port = Cast<UFGFactoryConnectionComponent>(McpInternal::ReflectObjectField(Belt, Field));
			if (Port && Port->GetDirection() == Direction) return Port;
		}
		return nullptr;
	}

	TSubclassOf<UFGItemDescriptor> SortRuleItem(const FString& Name)
	{
		const FString Key = Name.ToLower();
		if (Key == TEXT("any")) return UFGWildCardDescriptor::StaticClass();
		if (Key == TEXT("none")) return UFGNoneDescriptor::StaticClass();
		if (Key == TEXT("overflow")) return UFGOverflowDescriptor::StaticClass();
		if (Key == TEXT("any_undefined")) return UFGAnyUndefinedDescriptor::StaticClass();
		TArray<FString> Near;
		return McpInternal::FindItemDescriptor(Name, Near);
	}

	FString SortRuleName(TSubclassOf<UFGItemDescriptor> Item)
	{
		if (!Item) return TEXT("none");
		if (Item->IsChildOf(UFGWildCardDescriptor::StaticClass())) return TEXT("any");
		if (Item->IsChildOf(UFGNoneDescriptor::StaticClass())) return TEXT("none");
		if (Item->IsChildOf(UFGOverflowDescriptor::StaticClass())) return TEXT("overflow");
		if (Item->IsChildOf(UFGAnyUndefinedDescriptor::StaticClass())) return TEXT("any_undefined");
		return McpInternal::ItemName(Item);
	}

	AFGBuildableDroneStation* StationForInfo(UWorld* World, const UObject* Info)
	{
		if (!Info) return nullptr;
		for (TActorIterator<AFGBuildableDroneStation> It(World); It; ++It)
		{
			if (IsValid(*It) && McpInternal::ReflectObjectField(*It, TEXT("mInfo")) == Info) return *It;
		}
		return nullptr;
	}
}

FMcpToolResult ToolGetBeltStatus(const TSharedPtr<FJsonObject>& Args)
{
	TArray<FVector> Points;
	FVector Single;
	const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
	if (Args->TryGetArrayField(TEXT("points"), List))
	{
		for (const TSharedPtr<FJsonValue>& Value : *List)
		{
			const TSharedPtr<FJsonObject>* Point = nullptr;
			if (!Value->TryGetObject(Point) || !McpLogistics::ReadPoint(*Point, Single))
				return {true, TEXT("{\"error\":\"each point needs x,y,z (meters)\"}")};
			Points.Add(Single);
		}
	}
	else if (McpLogistics::ReadPoint(Args, Single)) Points.Add(Single);
	if (Points.Num() < 1 || Points.Num() > McpLogisticsMath::MaxBeltPoints)
		return {true, TEXT("{\"error\":\"x,y,z or points with 1 to 8 {x,y,z} (meters) required\"}")};
	double RadiusM = 3.0, SampleS = 0.5;
	Args->TryGetNumberField(TEXT("radius_m"), RadiusM);
	Args->TryGetNumberField(TEXT("sample_s"), SampleS);
	RadiusM = FMath::Clamp(RadiusM, 0.1, 20.0);
	SampleS = FMath::Clamp(SampleS, 0.1, 2.0);

	TArray<TWeakObjectPtr<AFGBuildableConveyorBase>> Belts;
	TArray<McpLogistics::FBeltSample> First;
	TArray<double> Distances;
	TArray<TSharedPtr<FJsonValue>> Rows;
	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	bool bWorld = false;
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		bWorld = true;
		for (const FVector& Point : Points)
		{
			double Distance = 0;
			AFGBuildableConveyorBase* Belt = McpLogistics::FindBeltNear(World, Point, RadiusM * 100.0, Distance);
			Belts.Add(Belt);
			Distances.Add(Distance);
			First.Add(Belt ? McpLogistics::SampleItems(Belt) : McpLogistics::FBeltSample());
		}
	});
	if (!bWorld) return Result;
	// A second sample a moment later tells moving items from stuck ones.
	if (!IsInGameThread()) FPlatformProcess::Sleep(static_cast<float>(SampleS));
	McpInternal::RunOnGameThread([&]()
	{
		for (int32 Index = 0; Index < Points.Num(); ++Index)
		{
			auto Row = MakeShared<FJsonObject>();
			Row->SetObjectField(TEXT("query"), McpLogistics::PointJson(Points[Index]));
			AFGBuildableConveyorBase* Belt = Belts[Index].Get();
			if (!Belt)
			{
				Row->SetStringField(TEXT("error"), TEXT("no belt or lift within radius_m"));
				Rows.Add(MakeShared<FJsonValueObject>(Row));
				continue;
			}
			const FString Class = Belt->GetClass()->GetName();
			const bool bLift = Class.Contains(TEXT("Lift"));
			UFGFactoryConnectionComponent* Inlet = McpLogistics::BeltEnd(Belt, EFactoryConnectionDirection::FCD_INPUT);
			UFGFactoryConnectionComponent* Outlet = McpLogistics::BeltEnd(Belt, EFactoryConnectionDirection::FCD_OUTPUT);
			double Length = 0.0;
			if (const USplineComponent* Spline = bLift ? nullptr : Belt->FindComponentByClass<USplineComponent>()) Length = Spline->GetSplineLength();
			else if (Inlet && Outlet) Length = FVector::Dist(Inlet->GetComponentLocation(), Outlet->GetComponentLocation());
			const McpLogistics::FBeltSample Second = McpLogistics::SampleItems(Belt);
			const bool bOutletConnected = Outlet && Outlet->IsConnected();
			const bool bChanged = First[Index].Items != Second.Items || !FMath::IsNearlyEqual(First[Index].Signature, Second.Signature, 0.5);

			Row->SetStringField(TEXT("belt"), Belt->GetName());
			Row->SetStringField(TEXT("class"), Class);
			Row->SetNumberField(TEXT("tier"), McpLogisticsMath::TierFromClassName(TCHAR_TO_ANSI(*Class)));
			Row->SetBoolField(TEXT("lift"), bLift);
			Row->SetNumberField(TEXT("distance_m"), FMath::RoundToDouble(Distances[Index]) / 100.0);
			Row->SetNumberField(TEXT("length_m"), FMath::RoundToDouble(Length) / 100.0);
			Row->SetNumberField(TEXT("capacity"), FMath::FloorToInt(Length / AFGBuildableConveyorBase::ITEM_SPACING));
			Row->SetObjectField(TEXT("inletPort"), McpLogistics::PointJson(Inlet ? Inlet->GetComponentLocation() : Belt->GetActorLocation()));
			Row->SetObjectField(TEXT("outletPort"), McpLogistics::PointJson(Outlet ? Outlet->GetComponentLocation() : Belt->GetActorLocation()));
			Row->SetField(TEXT("source"), McpLogistics::PortJson(Inlet ? Inlet->GetConnection() : nullptr));
			Row->SetField(TEXT("destination"), McpLogistics::PortJson(Outlet ? Outlet->GetConnection() : nullptr));
			if (Second.bKnown)
			{
				Row->SetNumberField(TEXT("items"), Second.Items);
				TArray<TPair<FString, int32>> Sorted = Second.Counts.Array();
				Sorted.Sort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B) { return A.Value > B.Value; });
				TArray<TSharedPtr<FJsonValue>> Counts;
				for (int32 Item = 0; Item < Sorted.Num() && Item < 5; ++Item)
				{
					auto Line = MakeShared<FJsonObject>();
					Line->SetStringField(TEXT("item"), Sorted[Item].Key);
					Line->SetNumberField(TEXT("count"), Sorted[Item].Value);
					Counts.Add(MakeShared<FJsonValueObject>(Line));
				}
				Row->SetArrayField(TEXT("itemCounts"), Counts);
				Row->SetStringField(TEXT("state"), ANSI_TO_TCHAR(McpLogisticsMath::BeltStateName(
					McpLogisticsMath::ClassifyBelt(Second.Items, bOutletConnected, bChanged))));
			}
			else Row->SetStringField(TEXT("state"), TEXT("unknown"));
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
	});
	auto Reply = MakeShared<FJsonObject>();
	Reply->SetNumberField(TEXT("sample_s"), SampleS);
	Reply->SetArrayField(TEXT("belts"), Rows);
	return {false, McpInternal::FinishJson(Reply)};
}

FMcpToolResult ToolConfigureSmartSplitter(const TSharedPtr<FJsonObject>& Args)
{
	FVector At;
	const TArray<TSharedPtr<FJsonValue>>* Outputs = nullptr;
	if (!McpLogistics::ReadPoint(Args, At) || !Args->TryGetArrayField(TEXT("outputs"), Outputs) || Outputs->Num() != 3)
		return {true, TEXT("{\"error\":\"x,y,z and outputs (three entries, one per output; each an item name or list) required\"}")};
	TArray<TArray<FString>> Names;
	for (const TSharedPtr<FJsonValue>& Entry : *Outputs)
	{
		TArray<FString>& Output = Names.AddDefaulted_GetRef();
		FString One;
		const TArray<TSharedPtr<FJsonValue>>* Many = nullptr;
		if (Entry->TryGetString(One)) Output.Add(One);
		else if (Entry->TryGetArray(Many))
		{
			for (const TSharedPtr<FJsonValue>& Item : *Many)
			{
				if (!Item->TryGetString(One)) return {true, TEXT("{\"error\":\"output entries hold item names\"}")};
				Output.Add(One);
			}
		}
		else return {true, TEXT("{\"error\":\"each output is an item name or a list of names\"}")};
		if (Output.IsEmpty()) Output.Add(TEXT("none"));
	}
	double RadiusM = 3.0;
	Args->TryGetNumberField(TEXT("radius_m"), RadiusM);
	FMcpToolResult Result{true, TEXT("{\"error\":\"no smart or programmable splitter within radius_m\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGBuildableSplitterSmart* Splitter = World ? McpLogistics::FindNearest<AFGBuildableSplitterSmart>(World, At, RadiusM * 100.0) : nullptr;
		if (!Splitter) return;
		// Smart Splitters take one rule per output in game; Programmable Splitters take several.
		const bool bProgrammable = Splitter->GetClass()->GetName().Contains(TEXT("Programmable"));
		TArray<FSplitterSortRule> Rules;
		for (int32 Output = 0; Output < Names.Num(); ++Output)
		{
			if (!bProgrammable && Names[Output].Num() > 1)
			{
				Result = {true, TEXT("{\"error\":\"a Smart Splitter output takes one item; use a Programmable Splitter for lists\"}")};
				return;
			}
			for (const FString& Name : Names[Output])
			{
				const TSubclassOf<UFGItemDescriptor> Item = McpLogistics::SortRuleItem(Name);
				if (!Item)
				{
					Result = {true, FString::Printf(TEXT("{\"error\":\"unknown item: %s\"}"), *McpInternal::McpJsonEscape(Name))};
					return;
				}
				Rules.Add(FSplitterSortRule(Item, Output));
			}
		}
		Splitter->SetSortRules(Rules);

		const TArray<FSplitterSortRule> Applied = Splitter->GetSortRules();
		bool bMatches = Applied.Num() == Rules.Num();
		for (int32 Index = 0; bMatches && Index < Rules.Num(); ++Index)
			bMatches = Applied[Index].ItemClass == Rules[Index].ItemClass && Applied[Index].OutputIndex == Rules[Index].OutputIndex;
		TArray<UFGFactoryConnectionComponent*> Ports;
		Splitter->GetComponents<UFGFactoryConnectionComponent>(Ports);
		Ports.RemoveAll([](const UFGFactoryConnectionComponent* Port) { return !Port || Port->GetDirection() != EFactoryConnectionDirection::FCD_OUTPUT; });
		Ports.Sort([](const UFGFactoryConnectionComponent& A, const UFGFactoryConnectionComponent& B) { return A.GetName() < B.GetName(); });
		TArray<TSharedPtr<FJsonValue>> Rows;
		for (int32 Output = 0; Output < 3; ++Output)
		{
			auto Row = MakeShared<FJsonObject>();
			Row->SetNumberField(TEXT("index"), Output);
			TArray<TSharedPtr<FJsonValue>> Items;
			for (const FSplitterSortRule& Rule : Applied)
			{
				if (Rule.OutputIndex == Output) Items.Add(MakeShared<FJsonValueString>(McpLogistics::SortRuleName(Rule.ItemClass)));
			}
			Row->SetArrayField(TEXT("items"), Items);
			if (Ports.IsValidIndex(Output))
			{
				Row->SetField(TEXT("port"), McpLogistics::PortJson(Ports[Output]));
				Row->SetField(TEXT("feeds"), McpLogistics::PortJson(Ports[Output]->GetConnection()));
			}
			Rows.Add(MakeShared<FJsonValueObject>(Row));
		}
		auto Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("applied"), bMatches);
		if (!bMatches) Reply->SetStringField(TEXT("error"), TEXT("splitter readback does not match the requested rules"));
		Reply->SetStringField(TEXT("splitter"), Splitter->GetName());
		Reply->SetStringField(TEXT("class"), Splitter->GetClass()->GetName());
		Reply->SetArrayField(TEXT("outputs"), Rows);
		Result = {!bMatches, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolConfigureDronePort(const TSharedPtr<FJsonObject>& Args)
{
	FVector At, PairAt;
	if (!McpLogistics::ReadPoint(Args, At) || !Args->TryGetNumberField(TEXT("pair_x"), PairAt.X)
		|| !Args->TryGetNumberField(TEXT("pair_y"), PairAt.Y) || !Args->TryGetNumberField(TEXT("pair_z"), PairAt.Z))
		return {true, TEXT("{\"error\":\"x,y,z and pair_x,pair_y,pair_z (meters) required\"}")};
	PairAt *= 100.0;
	double RadiusM = 5.0;
	Args->TryGetNumberField(TEXT("radius_m"), RadiusM);
	FMcpToolResult Result{true, TEXT("{\"error\":\"no drone port within radius_m\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGBuildableDroneStation* Station = World ? McpLogistics::FindNearest<AFGBuildableDroneStation>(World, At, RadiusM * 100.0) : nullptr;
		auto* Info = Cast<AFGDroneStationInfo>(McpInternal::ReflectObjectField(Station, TEXT("mInfo")));
		if (!Station || !Info) return;
		AFGBuildableDroneStation* Other = McpLogistics::FindNearest<AFGBuildableDroneStation>(World, PairAt, RadiusM * 100.0);
		auto* Target = Cast<AFGDroneStationInfo>(McpInternal::ReflectObjectField(Other, TEXT("mInfo")));
		if (!Target || Other == Station)
		{
			Result = {true, TEXT("{\"error\":\"no other drone port within radius_m of pair_*\"}")};
			return;
		}
		Info->PairStation(Target);
		auto* Paired = Cast<AFGDroneStationInfo>(McpInternal::ReflectObjectField(Info, TEXT("mPairedStation")));
		const bool bApplied = Paired == Target;
		auto Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("applied"), bApplied);
		if (!bApplied) Reply->SetStringField(TEXT("error"), TEXT("drone port readback does not show the requested pairing"));
		Reply->SetStringField(TEXT("port"), Station->GetName());
		Reply->SetObjectField(TEXT("at"), McpLogistics::PointJson(Station->GetActorLocation()));
		AFGBuildableDroneStation* PairedStation = McpLogistics::StationForInfo(World, Paired);
		if (PairedStation)
		{
			auto Destination = MakeShared<FJsonObject>();
			Destination->SetStringField(TEXT("port"), PairedStation->GetName());
			Destination->SetObjectField(TEXT("at"), McpLogistics::PointJson(PairedStation->GetActorLocation()));
			Reply->SetObjectField(TEXT("pairedWith"), Destination);
		}
		else Reply->SetField(TEXT("pairedWith"), MakeShared<FJsonValueNull>());
		Reply->SetStringField(TEXT("itemFilter"), TEXT("not a native drone port setting; a drone carries whatever the port's output inventory holds"));
		Result = {!bApplied, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
