#include "McpToolsInternal.h"
#include "McpBlueprintMath.h"
#include "McpWorker.h"

#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableConveyorAttachment.h"
#include "Buildables/FGBuildableConveyorBase.h"
#include "Buildables/FGBuildableConveyorLift.h"
#include "Buildables/FGBuildableFactory.h"
#include "Buildables/FGBuildableFoundation.h"
#include "Buildables/FGBuildableManufacturer.h"
#include "Buildables/FGBuildablePipeline.h"
#include "Buildables/FGBuildablePowerPole.h"
#include "Buildables/FGBuildableResourceExtractorBase.h"
#include "Buildables/FGBuildableSpaceElevator.h"
#include "Buildables/FGBuildableSplitterSmart.h"
#include "Buildables/FGBuildableStorage.h"
#include "Buildables/FGBuildableTradingPost.h"
#include "Buildables/FGBuildableWire.h"
#include "CollisionQueryParams.h"
#include "Components/SplineComponent.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGFactoryConnectionComponent.h"
#include "FGCrate.h"
#include "FGInventoryComponent.h"
#include "FGItemPickup_Spawnable.h"
#include "FGLightweightBuildableSubsystem.h"
#include "FGPipeConnectionComponent.h"
#include "FGPowerConnectionComponent.h"
#include "FGRecipe.h"
#include "FGRecipeManager.h"
#include "FGSchematic.h"
#include "FGSchematicManager.h"
#include "FGUnlockSubsystem.h"
#include "HAL/FileManager.h"
#include "Hologram/FGConveyorBeltHologram.h"
#include "Hologram/FGPipelineHologram.h"
#include "Hologram/FGResourceExtractorHologram.h"
#include "Hologram/FGWaterPumpHologram.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Policies/PrettyJsonPrintPolicy.h"
#include "Resources/FGAnyUndefinedDescriptor.h"
#include "Resources/FGBuildDescriptor.h"
#include "Resources/FGItemDescriptor.h"
#include "Resources/FGNoneDescriptor.h"
#include "Resources/FGOverflowDescriptor.h"
#include "Resources/FGResourceNode.h"
#include "Resources/FGWildCardDescriptor.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

namespace McpBlueprints
{
	using namespace McpBlueprintMath;

	struct FPortDef
	{
		FString Name;
		FString Kind; // "belt" or "pipe"
		FString Dir;  // "in", "out", "any"
		FVector LocalOffsetM = FVector::ZeroVector; // relative to owning piece location at capture time
	};

	struct FSocketDef
	{
		FString Name;
		FVector LocalOffsetM = FVector::ZeroVector; // relative to owning piece location at capture time
		int32 MaxConnections = 1;
	};

	struct FPieceDef
	{
		FString Id;
		EPieceKind Kind = EPieceKind::Other;
		FString ClassName;
		FString RecipeName;
		FString ProductName;
		FVector OffsetM = FVector::ZeroVector;
		double YawDeg = 0.0;
		bool bLightweight = false;
		bool bIsExtractor = false;
		FString CraftRecipe;
		double ClockPercent = 100.0;
		double ProductionMultiplier = 1.0;
		bool bStandby = false;
		int32 Shards = 0;
		int32 Somersloops = 0;
		bool bHasSplitterOutputs = false;
		TArray<TArray<FString>> SplitterOutputs;
		TArray<FPortDef> Ports;
		TArray<FSocketDef> PowerSockets;
	};

	struct FBeltDef
	{
		FString Id;
		FString ClassName;
		FString RecipeName;
		FString ProductName;
		bool bLift = false;
		FString FromPiece;
		FString FromPort;
		FString ToPiece;
		FString ToPort;
		double LengthM = 0.0;
		int32 CostMultiplier = 0;
	};

	struct FPipeDef
	{
		FString Id;
		FString ClassName;
		FString RecipeName;
		FString ProductName;
		FString FromPiece;
		FString FromPort;
		FString ToPiece;
		FString ToPort;
		double LengthM = 0.0;
		int32 CostMultiplier = 0;
	};

	struct FWireDef
	{
		FString Id;
		FString ClassName;
		FString RecipeName;
		FString FromPiece;
		FString FromSocket;
		FString ToPiece;
		FString ToSocket;
		double LengthM = 0.0;
	};

	struct FUncapturedDef
	{
		FString Actor;
		FString ClassName;
		FString Reason;
	};

	struct FBlueprintDoc
	{
		int32 Version = 1;
		FString Name;
		FString CapturedAt;
		FVector AnchorM = FVector::ZeroVector;
		bool bIncludeFoundations = false;
		bool bTruncated = false;
		TArray<FPieceDef> Pieces;
		TArray<FBeltDef> Belts;
		TArray<FPipeDef> Pipes;
		TArray<FWireDef> Wires;
		TArray<FUncapturedDef> Uncaptured;
	};

	double Round3(double Value)
	{
		return FMath::RoundToDouble(Value * 1000.0) / 1000.0;
	}

	double Round2(double Value)
	{
		return FMath::RoundToDouble(Value * 100.0) / 100.0;
	}

	FString BlueprintDirectory()
	{
		return FPaths::Combine(FPaths::ProjectSavedDir(), TEXT("SatisfactoryMCP"), TEXT("Blueprints"));
	}

	FString BlueprintFilePath(const FString& Name)
	{
		return FPaths::Combine(BlueprintDirectory(), Name + TEXT(".json"));
	}

	bool IsValidName(const FString& Name)
	{
		const FTCHARToUTF8 Utf8(*Name);
		return Utf8.Length() == Name.Len() && IsValidBlueprintName(Utf8.Get());
	}

	FMcpToolResult BpError(const FString& Message)
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetStringField(TEXT("error"), Message);
		return {true, McpInternal::FinishJson(Obj)};
	}

	TSharedRef<FJsonObject> PointObj(const FVector& Meters)
	{
		TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
		Obj->SetNumberField(TEXT("x"), Round3(Meters.X));
		Obj->SetNumberField(TEXT("y"), Round3(Meters.Y));
		Obj->SetNumberField(TEXT("z"), Round3(Meters.Z));
		return Obj;
	}

	bool ReadAnchorM(const TSharedPtr<FJsonObject>& Args, FVector& OutAnchorM)
	{
		const TSharedPtr<FJsonObject>* AnchorObj = nullptr;
		if (Args->TryGetObjectField(TEXT("anchor"), AnchorObj) && AnchorObj && AnchorObj->IsValid())
		{
			if (!(*AnchorObj)->TryGetNumberField(TEXT("x"), OutAnchorM.X)
				|| !(*AnchorObj)->TryGetNumberField(TEXT("y"), OutAnchorM.Y)
				|| !(*AnchorObj)->TryGetNumberField(TEXT("z"), OutAnchorM.Z))
				return false;
			return !OutAnchorM.ContainsNaN() && OutAnchorM.GetAbsMax() < WORLD_MAX / 100.0;
		}
		if (Args->TryGetNumberField(TEXT("x"), OutAnchorM.X)
			&& Args->TryGetNumberField(TEXT("y"), OutAnchorM.Y)
			&& Args->TryGetNumberField(TEXT("z"), OutAnchorM.Z))
		{
			return !OutAnchorM.ContainsNaN() && OutAnchorM.GetAbsMax() < WORLD_MAX / 100.0;
		}
		return false;
	}

	bool ReadRepeat(const TSharedPtr<FJsonObject>& Args, int32 PieceCount, int32& OutCount, FVector& OutStepM, FString& OutError)
	{
		OutCount = 1;
		OutStepM = FVector::ZeroVector;
		if (!Args->HasField(TEXT("repeat"))) return true;
		const TSharedPtr<FJsonObject>* RepeatObj = nullptr;
		if (!Args->TryGetObjectField(TEXT("repeat"), RepeatObj) || !RepeatObj || !RepeatObj->IsValid())
		{
			OutError = TEXT("repeat must be an object with count and step");
			return false;
		}
		double CountD = 1.0;
		if ((*RepeatObj)->HasField(TEXT("count")) && !(*RepeatObj)->TryGetNumberField(TEXT("count"), CountD))
		{
			OutError = TEXT("repeat.count must be an integer");
			return false;
		}
		OutCount = FMath::RoundToInt(CountD);
		const TSharedPtr<FJsonObject>* StepObj = nullptr;
		if ((*RepeatObj)->TryGetObjectField(TEXT("step"), StepObj) && StepObj && StepObj->IsValid())
		{
			(*StepObj)->TryGetNumberField(TEXT("x"), OutStepM.X);
			(*StepObj)->TryGetNumberField(TEXT("y"), OutStepM.Y);
			(*StepObj)->TryGetNumberField(TEXT("z"), OutStepM.Z);
		}
		else
		{
			(*RepeatObj)->TryGetNumberField(TEXT("step_x"), OutStepM.X);
			(*RepeatObj)->TryGetNumberField(TEXT("step_y"), OutStepM.Y);
			(*RepeatObj)->TryGetNumberField(TEXT("step_z"), OutStepM.Z);
		}
		if (!ValidateRepeat(PieceCount, OutCount, OutStepM.X, OutStepM.Y, OutStepM.Z))
		{
			OutError = FString::Printf(TEXT("invalid repeat: count must be 1..%d, total pieces <= %d, and step non-zero when count > 1"),
				MaxRepeatCount, MaxTotalPreviewPieces);
			return false;
		}
		return true;
	}

	FVector RotateOffsetM(const FVector& OffsetM, int32 QuarterTurns)
	{
		double Ox = 0.0, Oy = 0.0, Oz = 0.0;
		RotateOffset(OffsetM.X, OffsetM.Y, OffsetM.Z, QuarterTurns, Ox, Oy, Oz);
		return FVector(Ox, Oy, Oz);
	}

	EPieceKind ParsePieceKind(const FString& KindStr)
	{
		if (KindStr == TEXT("foundation")) return EPieceKind::Foundation;
		if (KindStr == TEXT("machine")) return EPieceKind::Machine;
		if (KindStr == TEXT("storage")) return EPieceKind::Storage;
		if (KindStr == TEXT("splitter")) return EPieceKind::Splitter;
		if (KindStr == TEXT("pole")) return EPieceKind::Pole;
		return EPieceKind::Other;
	}

	EPieceKind ClassifyBuildable(const AFGBuildable* Actor)
	{
		if (!Actor) return EPieceKind::Other;
		const FString Cls = Actor->GetClass()->GetName();
		if (Actor->IsA<AFGBuildableFoundation>() || Cls.Contains(TEXT("Foundation"))) return EPieceKind::Foundation;
		if (Actor->IsA<AFGBuildableConveyorAttachment>() || Cls.Contains(TEXT("Splitter")) || Cls.Contains(TEXT("Merger"))) return EPieceKind::Splitter;
		if (Actor->IsA<AFGBuildablePowerPole>() || Cls.Contains(TEXT("Pole")) || Cls.Contains(TEXT("PowerTower"))) return EPieceKind::Pole;
		if (Actor->IsA<AFGBuildableStorage>()) return EPieceKind::Storage;
		if (Actor->IsA<AFGBuildableFactory>()) return EPieceKind::Machine;
		return EPieceKind::Other;
	}

	bool IsUniqueNonBlueprintable(const AFGBuildable* Actor)
	{
		if (!Actor) return true;
		if (Actor->IsA<AFGBuildableTradingPost>() || Actor->IsA<AFGBuildableSpaceElevator>()) return true;
		const FString Cls = Actor->GetClass()->GetName();
		return Cls.Contains(TEXT("TradingPost")) || Cls.Contains(TEXT("SpaceElevator")) || Cls.Contains(TEXT("HubTerminal"));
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

	UFGFactoryConnectionComponent* BeltEnd(AFGBuildableConveyorBase* Belt, EFactoryConnectionDirection Direction)
	{
		for (const TCHAR* Field : {TEXT("mConnection0"), TEXT("mConnection1")})
		{
			auto* Port = Cast<UFGFactoryConnectionComponent>(McpInternal::ReflectObjectField(Belt, Field));
			if (Port && Port->GetDirection() == Direction) return Port;
		}
		return nullptr;
	}

	int32 MeasureBuiltCostMultiplier(UWorld* World, AActor* Actor, TSubclassOf<UFGRecipe> Recipe, double LengthCm, double FallbackStepCm)
	{
		if (IsValid(Actor) && Recipe)
		{
			if (UFunction* RefundFn = Actor->FindFunction(TEXT("GetDismantleRefund")))
			{
				FStructOnScope Params(RefundFn);
				if (const FArrayProperty* RefundProp = FindFProperty<FArrayProperty>(RefundFn, TEXT("out_refund")))
				{
					Actor->ProcessEvent(RefundFn, Params.GetStructMemory());
					const auto& Stacks = *RefundProp->ContainerPtrToValuePtr<TArray<FInventoryStack>>(Params.GetStructMemory());
					TArray<FItemAmount> Refunded;
					for (const FInventoryStack& S : Stacks)
					{
						if (S.HasItems()) Refunded.Emplace(S.Item.GetItemClass(), S.NumItems);
					}
					Refunded = McpInternal::MergeAmounts(Refunded);
					const TArray<FItemAmount> Base = McpInternal::MergeAmounts(UFGRecipe::GetIngredients(World, Recipe));
					if (!Base.IsEmpty() && Base[0].Amount > 0)
					{
						for (const FItemAmount& Line : Refunded)
						{
							if (Line.ItemClass == Base[0].ItemClass && Line.Amount > 0)
							{
								return FMath::Max(1, FMath::RoundToInt(static_cast<double>(Line.Amount) / static_cast<double>(Base[0].Amount)));
							}
						}
					}
				}
			}
		}
		return CostMultiplierForLength(LengthCm, FallbackStepCm);
	}

	bool AreBlueprintsUnlocked(UWorld* World)
	{
		if (!World) return false;
		if (AFGUnlockSubsystem* Unlocks = AFGUnlockSubsystem::Get(World))
		{
			if (McpInternal::ReflectBoolField(Unlocks, TEXT("mIsBlueprintsUnlocked"), false))
			{
				return true;
			}
		}
		if (AFGSchematicManager* Schematics = AFGSchematicManager::Get(World))
		{
			TArray<TSubclassOf<UFGSchematic>> Purchased;
			Schematics->GetPurchasedSchematicsOfTypes({ESchematicType::EST_Milestone}, Purchased);
			for (TSubclassOf<UFGSchematic> S : Purchased)
			{
				if (S && (S->GetFName() == FName(TEXT("Schematic_4-5_C"))
					|| S->GetName().Contains(TEXT("Schematic_4-5"))))
				{
					return true;
				}
			}
		}
		return false;
	}

	bool IsOverclockUnlocked(UWorld* World)
	{
		if (AFGUnlockSubsystem* Unlocks = World ? AFGUnlockSubsystem::Get(World) : nullptr)
		{
			return McpInternal::ReflectBoolField(Unlocks, TEXT("mIsBuildingOverclockUnlocked"), false);
		}
		return false;
	}

	bool IsProductionBoostUnlocked(UWorld* World)
	{
		if (AFGUnlockSubsystem* Unlocks = World ? AFGUnlockSubsystem::Get(World) : nullptr)
		{
			return McpInternal::ReflectBoolField(Unlocks, TEXT("mIsBuildingProductionBoostUnlocked"), false);
		}
		return false;
	}

	TSharedRef<FJsonObject> BlueprintToJson(const FBlueprintDoc& Doc)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetNumberField(TEXT("version"), Doc.Version);
		Root->SetStringField(TEXT("name"), Doc.Name);
		Root->SetStringField(TEXT("capturedAt"), Doc.CapturedAt);
		Root->SetObjectField(TEXT("anchor"), PointObj(Doc.AnchorM));
		Root->SetBoolField(TEXT("includeFoundations"), Doc.bIncludeFoundations);
		if (Doc.bTruncated) Root->SetBoolField(TEXT("truncated"), true);

		TArray<TSharedPtr<FJsonValue>> PiecesArr;
		for (const FPieceDef& P : Doc.Pieces)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("id"), P.Id);
			J->SetStringField(TEXT("kind"), ANSI_TO_TCHAR(PieceKindName(P.Kind)));
			J->SetStringField(TEXT("class"), P.ClassName);
			if (!P.RecipeName.IsEmpty()) J->SetStringField(TEXT("recipe"), P.RecipeName);
			if (!P.ProductName.IsEmpty()) J->SetStringField(TEXT("product"), P.ProductName);
			J->SetNumberField(TEXT("dx"), Round3(P.OffsetM.X));
			J->SetNumberField(TEXT("dy"), Round3(P.OffsetM.Y));
			J->SetNumberField(TEXT("dz"), Round3(P.OffsetM.Z));
			J->SetNumberField(TEXT("yaw"), Round2(P.YawDeg));
			if (P.bLightweight) J->SetBoolField(TEXT("lightweight"), true);
			if (P.bIsExtractor) J->SetBoolField(TEXT("isExtractor"), true);
			if (!P.CraftRecipe.IsEmpty()) J->SetStringField(TEXT("craftRecipe"), P.CraftRecipe);
			if (!FMath::IsNearlyEqual(P.ClockPercent, 100.0, 0.01)) J->SetNumberField(TEXT("clockPercent"), Round2(P.ClockPercent));
			if (!FMath::IsNearlyEqual(P.ProductionMultiplier, 1.0, 0.001)) J->SetNumberField(TEXT("productionMultiplier"), Round3(P.ProductionMultiplier));
			if (P.bStandby) J->SetBoolField(TEXT("standby"), true);
			if (P.Shards > 0) J->SetNumberField(TEXT("shards"), P.Shards);
			if (P.Somersloops > 0) J->SetNumberField(TEXT("somersloops"), P.Somersloops);
			if (P.bHasSplitterOutputs && P.SplitterOutputs.Num() == 3)
			{
				TArray<TSharedPtr<FJsonValue>> Outs;
				for (const TArray<FString>& Slot : P.SplitterOutputs)
				{
					if (Slot.Num() == 1)
					{
						Outs.Add(MakeShared<FJsonValueString>(Slot[0]));
					}
					else
					{
						TArray<TSharedPtr<FJsonValue>> Items;
						for (const FString& Item : Slot) Items.Add(MakeShared<FJsonValueString>(Item));
						Outs.Add(MakeShared<FJsonValueArray>(Items));
					}
				}
				J->SetArrayField(TEXT("splitterOutputs"), Outs);
			}
			if (!P.Ports.IsEmpty())
			{
				TArray<TSharedPtr<FJsonValue>> PortsArr;
				for (const FPortDef& Port : P.Ports)
				{
					TSharedRef<FJsonObject> PJ = MakeShared<FJsonObject>();
					PJ->SetStringField(TEXT("name"), Port.Name);
					PJ->SetStringField(TEXT("kind"), Port.Kind);
					PJ->SetStringField(TEXT("dir"), Port.Dir);
					PJ->SetNumberField(TEXT("dx"), Round3(Port.LocalOffsetM.X));
					PJ->SetNumberField(TEXT("dy"), Round3(Port.LocalOffsetM.Y));
					PJ->SetNumberField(TEXT("dz"), Round3(Port.LocalOffsetM.Z));
					PortsArr.Add(MakeShared<FJsonValueObject>(PJ));
				}
				J->SetArrayField(TEXT("ports"), PortsArr);
			}
			if (!P.PowerSockets.IsEmpty())
			{
				TArray<TSharedPtr<FJsonValue>> SocksArr;
				for (const FSocketDef& Sock : P.PowerSockets)
				{
					TSharedRef<FJsonObject> SJ = MakeShared<FJsonObject>();
					SJ->SetStringField(TEXT("name"), Sock.Name);
					SJ->SetNumberField(TEXT("dx"), Round3(Sock.LocalOffsetM.X));
					SJ->SetNumberField(TEXT("dy"), Round3(Sock.LocalOffsetM.Y));
					SJ->SetNumberField(TEXT("dz"), Round3(Sock.LocalOffsetM.Z));
					SJ->SetNumberField(TEXT("maxConnections"), Sock.MaxConnections);
					SocksArr.Add(MakeShared<FJsonValueObject>(SJ));
				}
				J->SetArrayField(TEXT("powerSockets"), SocksArr);
			}
			PiecesArr.Add(MakeShared<FJsonValueObject>(J));
		}
		Root->SetArrayField(TEXT("pieces"), PiecesArr);

		TArray<TSharedPtr<FJsonValue>> BeltsArr;
		for (const FBeltDef& B : Doc.Belts)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("id"), B.Id);
			J->SetStringField(TEXT("class"), B.ClassName);
			if (!B.RecipeName.IsEmpty()) J->SetStringField(TEXT("recipe"), B.RecipeName);
			if (!B.ProductName.IsEmpty()) J->SetStringField(TEXT("product"), B.ProductName);
			if (B.bLift) J->SetBoolField(TEXT("lift"), true);
			J->SetStringField(TEXT("fromPiece"), B.FromPiece);
			J->SetStringField(TEXT("fromPort"), B.FromPort);
			J->SetStringField(TEXT("toPiece"), B.ToPiece);
			J->SetStringField(TEXT("toPort"), B.ToPort);
			J->SetNumberField(TEXT("length_m"), Round2(B.LengthM));
			if (B.CostMultiplier > 0) J->SetNumberField(TEXT("costMultiplier"), B.CostMultiplier);
			BeltsArr.Add(MakeShared<FJsonValueObject>(J));
		}
		Root->SetArrayField(TEXT("belts"), BeltsArr);

		TArray<TSharedPtr<FJsonValue>> PipesArr;
		for (const FPipeDef& P : Doc.Pipes)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("id"), P.Id);
			J->SetStringField(TEXT("class"), P.ClassName);
			if (!P.RecipeName.IsEmpty()) J->SetStringField(TEXT("recipe"), P.RecipeName);
			if (!P.ProductName.IsEmpty()) J->SetStringField(TEXT("product"), P.ProductName);
			J->SetStringField(TEXT("fromPiece"), P.FromPiece);
			J->SetStringField(TEXT("fromPort"), P.FromPort);
			J->SetStringField(TEXT("toPiece"), P.ToPiece);
			J->SetStringField(TEXT("toPort"), P.ToPort);
			J->SetNumberField(TEXT("length_m"), Round2(P.LengthM));
			if (P.CostMultiplier > 0) J->SetNumberField(TEXT("costMultiplier"), P.CostMultiplier);
			PipesArr.Add(MakeShared<FJsonValueObject>(J));
		}
		Root->SetArrayField(TEXT("pipes"), PipesArr);

		TArray<TSharedPtr<FJsonValue>> WiresArr;
		for (const FWireDef& W : Doc.Wires)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("id"), W.Id);
			J->SetStringField(TEXT("class"), W.ClassName);
			if (!W.RecipeName.IsEmpty()) J->SetStringField(TEXT("recipe"), W.RecipeName);
			J->SetStringField(TEXT("fromPiece"), W.FromPiece);
			J->SetStringField(TEXT("fromSocket"), W.FromSocket);
			J->SetStringField(TEXT("toPiece"), W.ToPiece);
			J->SetStringField(TEXT("toSocket"), W.ToSocket);
			J->SetNumberField(TEXT("length_m"), Round2(W.LengthM));
			WiresArr.Add(MakeShared<FJsonValueObject>(J));
		}
		Root->SetArrayField(TEXT("wires"), WiresArr);

		TArray<TSharedPtr<FJsonValue>> UncapArr;
		for (const FUncapturedDef& U : Doc.Uncaptured)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			if (!U.Actor.IsEmpty()) J->SetStringField(TEXT("actor"), U.Actor);
			if (!U.ClassName.IsEmpty()) J->SetStringField(TEXT("class"), U.ClassName);
			J->SetStringField(TEXT("reason"), U.Reason);
			UncapArr.Add(MakeShared<FJsonValueObject>(J));
		}
		Root->SetArrayField(TEXT("uncaptured"), UncapArr);
		return Root;
	}

	bool ParseBlueprintJson(const TSharedPtr<FJsonObject>& Obj, FBlueprintDoc& OutDoc, FString& OutError)
	{
		if (!Obj.IsValid())
		{
			OutError = TEXT("blueprint object is invalid");
			return false;
		}
		OutDoc = FBlueprintDoc();
		Obj->TryGetNumberField(TEXT("version"), OutDoc.Version);
		Obj->TryGetStringField(TEXT("name"), OutDoc.Name);
		Obj->TryGetStringField(TEXT("capturedAt"), OutDoc.CapturedAt);
		Obj->TryGetBoolField(TEXT("includeFoundations"), OutDoc.bIncludeFoundations);
		ReadAnchorM(Obj, OutDoc.AnchorM);

		const TArray<TSharedPtr<FJsonValue>>* PiecesArr = nullptr;
		if (!Obj->TryGetArrayField(TEXT("pieces"), PiecesArr) || !PiecesArr || PiecesArr->IsEmpty())
		{
			OutError = TEXT("blueprint must contain a non-empty pieces array");
			return false;
		}
		if (PiecesArr->Num() > MaxBlueprintPieces)
		{
			OutError = FString::Printf(TEXT("blueprint exceeds max pieces (%d)"), MaxBlueprintPieces);
			return false;
		}
		TSet<FString> SeenIds;
		for (const TSharedPtr<FJsonValue>& Val : *PiecesArr)
		{
			const TSharedPtr<FJsonObject>* PO = nullptr;
			if (!Val->TryGetObject(PO) || !PO || !PO->IsValid())
			{
				OutError = TEXT("each piece must be a JSON object");
				return false;
			}
			FPieceDef P;
			if (!(*PO)->TryGetStringField(TEXT("id"), P.Id) || P.Id.IsEmpty() || SeenIds.Contains(P.Id))
			{
				OutError = TEXT("each piece requires a unique non-empty id");
				return false;
			}
			SeenIds.Add(P.Id);
			FString KindStr;
			if ((*PO)->TryGetStringField(TEXT("kind"), KindStr)) P.Kind = ParsePieceKind(KindStr);
			(*PO)->TryGetStringField(TEXT("class"), P.ClassName);
			(*PO)->TryGetStringField(TEXT("recipe"), P.RecipeName);
			(*PO)->TryGetStringField(TEXT("product"), P.ProductName);
			if (P.RecipeName.IsEmpty() && P.ClassName.IsEmpty() && P.ProductName.IsEmpty())
			{
				OutError = FString::Printf(TEXT("piece %s needs recipe, product, or class"), *P.Id);
				return false;
			}
			if (!(*PO)->TryGetNumberField(TEXT("dx"), P.OffsetM.X)
				|| !(*PO)->TryGetNumberField(TEXT("dy"), P.OffsetM.Y)
				|| !(*PO)->TryGetNumberField(TEXT("dz"), P.OffsetM.Z)
				|| P.OffsetM.ContainsNaN())
			{
				OutError = FString::Printf(TEXT("piece %s requires finite dx, dy, dz"), *P.Id);
				return false;
			}
			(*PO)->TryGetNumberField(TEXT("yaw"), P.YawDeg);
			(*PO)->TryGetBoolField(TEXT("lightweight"), P.bLightweight);
			(*PO)->TryGetBoolField(TEXT("isExtractor"), P.bIsExtractor);
			(*PO)->TryGetStringField(TEXT("craftRecipe"), P.CraftRecipe);
			(*PO)->TryGetNumberField(TEXT("clockPercent"), P.ClockPercent);
			(*PO)->TryGetNumberField(TEXT("productionMultiplier"), P.ProductionMultiplier);
			(*PO)->TryGetBoolField(TEXT("standby"), P.bStandby);
			(*PO)->TryGetNumberField(TEXT("shards"), P.Shards);
			(*PO)->TryGetNumberField(TEXT("somersloops"), P.Somersloops);
			P.Shards = FMath::Max(0, P.Shards);
			P.Somersloops = FMath::Max(0, P.Somersloops);

			const TArray<TSharedPtr<FJsonValue>>* SplitOuts = nullptr;
			if ((*PO)->TryGetArrayField(TEXT("splitterOutputs"), SplitOuts) && SplitOuts && SplitOuts->Num() == 3)
			{
				P.bHasSplitterOutputs = true;
				for (const TSharedPtr<FJsonValue>& Entry : *SplitOuts)
				{
					TArray<FString>& Slot = P.SplitterOutputs.AddDefaulted_GetRef();
					FString One;
					const TArray<TSharedPtr<FJsonValue>>* Many = nullptr;
					if (Entry->TryGetString(One)) Slot.Add(One);
					else if (Entry->TryGetArray(Many) && Many)
					{
						for (const TSharedPtr<FJsonValue>& It : *Many)
						{
							if (It->TryGetString(One)) Slot.Add(One);
						}
					}
					if (Slot.IsEmpty()) Slot.Add(TEXT("none"));
				}
			}

			const TArray<TSharedPtr<FJsonValue>>* PortsArr = nullptr;
			if ((*PO)->TryGetArrayField(TEXT("ports"), PortsArr) && PortsArr)
			{
				for (const TSharedPtr<FJsonValue>& PV : *PortsArr)
				{
					const TSharedPtr<FJsonObject>* PortObj = nullptr;
					if (!PV->TryGetObject(PortObj) || !PortObj || !PortObj->IsValid()) continue;
					FPortDef Port;
					(*PortObj)->TryGetStringField(TEXT("name"), Port.Name);
					(*PortObj)->TryGetStringField(TEXT("kind"), Port.Kind);
					(*PortObj)->TryGetStringField(TEXT("dir"), Port.Dir);
					(*PortObj)->TryGetNumberField(TEXT("dx"), Port.LocalOffsetM.X);
					(*PortObj)->TryGetNumberField(TEXT("dy"), Port.LocalOffsetM.Y);
					(*PortObj)->TryGetNumberField(TEXT("dz"), Port.LocalOffsetM.Z);
					P.Ports.Add(Port);
				}
			}
			const TArray<TSharedPtr<FJsonValue>>* SocksArr = nullptr;
			if ((*PO)->TryGetArrayField(TEXT("powerSockets"), SocksArr) && SocksArr)
			{
				for (const TSharedPtr<FJsonValue>& SV : *SocksArr)
				{
					const TSharedPtr<FJsonObject>* SockObj = nullptr;
					if (!SV->TryGetObject(SockObj) || !SockObj || !SockObj->IsValid()) continue;
					FSocketDef Sock;
					(*SockObj)->TryGetStringField(TEXT("name"), Sock.Name);
					(*SockObj)->TryGetNumberField(TEXT("dx"), Sock.LocalOffsetM.X);
					(*SockObj)->TryGetNumberField(TEXT("dy"), Sock.LocalOffsetM.Y);
					(*SockObj)->TryGetNumberField(TEXT("dz"), Sock.LocalOffsetM.Z);
					(*SockObj)->TryGetNumberField(TEXT("maxConnections"), Sock.MaxConnections);
					Sock.MaxConnections = FMath::Max(1, Sock.MaxConnections);
					P.PowerSockets.Add(Sock);
				}
			}
			OutDoc.Pieces.Add(MoveTemp(P));
		}

		int32 LinkCount = 0;
		const TArray<TSharedPtr<FJsonValue>>* BeltsArr = nullptr;
		if (Obj->TryGetArrayField(TEXT("belts"), BeltsArr) && BeltsArr)
		{
			for (const TSharedPtr<FJsonValue>& Val : *BeltsArr)
			{
				const TSharedPtr<FJsonObject>* BO = nullptr;
				if (!Val->TryGetObject(BO) || !BO || !BO->IsValid()) continue;
				if (++LinkCount > MaxBlueprintLinks) { OutError = TEXT("blueprint exceeds max links"); return false; }
				FBeltDef B;
				(*BO)->TryGetStringField(TEXT("id"), B.Id);
				(*BO)->TryGetStringField(TEXT("class"), B.ClassName);
				(*BO)->TryGetStringField(TEXT("recipe"), B.RecipeName);
				(*BO)->TryGetStringField(TEXT("product"), B.ProductName);
				(*BO)->TryGetBoolField(TEXT("lift"), B.bLift);
				(*BO)->TryGetStringField(TEXT("fromPiece"), B.FromPiece);
				(*BO)->TryGetStringField(TEXT("fromPort"), B.FromPort);
				(*BO)->TryGetStringField(TEXT("toPiece"), B.ToPiece);
				(*BO)->TryGetStringField(TEXT("toPort"), B.ToPort);
				(*BO)->TryGetNumberField(TEXT("length_m"), B.LengthM);
				(*BO)->TryGetNumberField(TEXT("costMultiplier"), B.CostMultiplier);
				if (B.Id.IsEmpty()) B.Id = FString::Printf(TEXT("b%d"), OutDoc.Belts.Num());
				OutDoc.Belts.Add(MoveTemp(B));
			}
		}

		const TArray<TSharedPtr<FJsonValue>>* PipesArr = nullptr;
		if (Obj->TryGetArrayField(TEXT("pipes"), PipesArr) && PipesArr)
		{
			for (const TSharedPtr<FJsonValue>& Val : *PipesArr)
			{
				const TSharedPtr<FJsonObject>* PO = nullptr;
				if (!Val->TryGetObject(PO) || !PO || !PO->IsValid()) continue;
				if (++LinkCount > MaxBlueprintLinks) { OutError = TEXT("blueprint exceeds max links"); return false; }
				FPipeDef P;
				(*PO)->TryGetStringField(TEXT("id"), P.Id);
				(*PO)->TryGetStringField(TEXT("class"), P.ClassName);
				(*PO)->TryGetStringField(TEXT("recipe"), P.RecipeName);
				(*PO)->TryGetStringField(TEXT("product"), P.ProductName);
				(*PO)->TryGetStringField(TEXT("fromPiece"), P.FromPiece);
				(*PO)->TryGetStringField(TEXT("fromPort"), P.FromPort);
				(*PO)->TryGetStringField(TEXT("toPiece"), P.ToPiece);
				(*PO)->TryGetStringField(TEXT("toPort"), P.ToPort);
				(*PO)->TryGetNumberField(TEXT("length_m"), P.LengthM);
				(*PO)->TryGetNumberField(TEXT("costMultiplier"), P.CostMultiplier);
				if (P.Id.IsEmpty()) P.Id = FString::Printf(TEXT("pipe%d"), OutDoc.Pipes.Num());
				OutDoc.Pipes.Add(MoveTemp(P));
			}
		}

		const TArray<TSharedPtr<FJsonValue>>* WiresArr = nullptr;
		if (Obj->TryGetArrayField(TEXT("wires"), WiresArr) && WiresArr)
		{
			for (const TSharedPtr<FJsonValue>& Val : *WiresArr)
			{
				const TSharedPtr<FJsonObject>* WO = nullptr;
				if (!Val->TryGetObject(WO) || !WO || !WO->IsValid()) continue;
				if (++LinkCount > MaxBlueprintLinks) { OutError = TEXT("blueprint exceeds max links"); return false; }
				FWireDef W;
				(*WO)->TryGetStringField(TEXT("id"), W.Id);
				(*WO)->TryGetStringField(TEXT("class"), W.ClassName);
				(*WO)->TryGetStringField(TEXT("recipe"), W.RecipeName);
				(*WO)->TryGetStringField(TEXT("fromPiece"), W.FromPiece);
				(*WO)->TryGetStringField(TEXT("fromSocket"), W.FromSocket);
				(*WO)->TryGetStringField(TEXT("toPiece"), W.ToPiece);
				(*WO)->TryGetStringField(TEXT("toSocket"), W.ToSocket);
				(*WO)->TryGetNumberField(TEXT("length_m"), W.LengthM);
				if (W.Id.IsEmpty()) W.Id = FString::Printf(TEXT("w%d"), OutDoc.Wires.Num());
				OutDoc.Wires.Add(MoveTemp(W));
			}
		}
		return true;
	}

	bool LoadBlueprintFromArgs(const TSharedPtr<FJsonObject>& Args, FBlueprintDoc& OutDoc, FString& OutError)
	{
		FString Name;
		const TSharedPtr<FJsonObject>* InlineObj = nullptr;
		const bool bHasName = Args->TryGetStringField(TEXT("name"), Name) && !Name.IsEmpty();
		const bool bHasInline = Args->TryGetObjectField(TEXT("blueprint"), InlineObj) && InlineObj && InlineObj->IsValid();
		if (bHasName == bHasInline)
		{
			OutError = TEXT("supply exactly one of name (saved blueprint) or blueprint (inline JSON)");
			return false;
		}
		if (bHasInline)
		{
			return ParseBlueprintJson(*InlineObj, OutDoc, OutError);
		}
		if (!IsValidName(Name))
		{
			OutError = TEXT("invalid blueprint name (use 1..64 chars of [A-Za-z0-9_-], starting with alphanumeric)");
			return false;
		}
		const FString Path = BlueprintFilePath(Name);
		FString FileText;
		if (!FFileHelper::LoadFileToString(FileText, *Path))
		{
			OutError = FString::Printf(TEXT("blueprint '%s' not found"), *Name);
			return false;
		}
		TSharedPtr<FJsonObject> Parsed;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(FileText), Parsed) || !Parsed.IsValid())
		{
			OutError = FString::Printf(TEXT("blueprint '%s' file is not valid JSON"), *Name);
			return false;
		}
		return ParseBlueprintJson(Parsed, OutDoc, OutError);
	}

	FString ClassifyFloorHit(const FHitResult& Hit, bool bHit, bool bOnBlueprintFoundation)
	{
		if (bOnBlueprintFoundation) return TEXT("blueprint_foundation");
		if (!bHit) return TEXT("void");
		const AActor* Actor = Hit.GetActor();
		if (!Actor) return TEXT("static");
		const FString Cls = Actor->GetClass()->GetName();
		if (Cls.Contains(TEXT("Landscape"))) return TEXT("terrain");
		if (Actor->IsA<AFGBuildableFoundation>() || Cls.Contains(TEXT("Foundation"))
			|| Cls.Contains(TEXT("AbstractInstance")) || Cls.Contains(TEXT("Lightweight")))
			return TEXT("foundation");
		if (Actor->IsA<AFGBuildable>()) return TEXT("buildable");
		return TEXT("static");
	}

	FString NearestBuildableDescription(UWorld* World, const FVector& AtCm, double MaxRadiusCm = 1200.0)
	{
		AFGBuildable* Best = nullptr;
		double BestDistSq = MaxRadiusCm * MaxRadiusCm;
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double D = FVector::DistSquared(It->GetActorLocation(), AtCm);
			if (D < BestDistSq)
			{
				BestDistSq = D;
				Best = *It;
			}
		}
		return Best ? FString::Printf(TEXT("%s (%s)"), *Best->GetClass()->GetName(), *Best->GetName()) : FString();
	}

	TSharedRef<FJsonObject> CopyWalletFields(const TSharedPtr<FJsonObject>& Args, const McpInternal::FWallet& Wallet)
	{
		TSharedRef<FJsonObject> Common = MakeShared<FJsonObject>();
		for (const TCHAR* Field : {TEXT("worker"), TEXT("charge_from"), TEXT("storage_x"), TEXT("storage_y"), TEXT("storage_z"), TEXT("storage_radius_m")})
		{
			if (const auto Value = Args->TryGetField(Field)) Common->SetField(Field, Value);
		}
		Common->SetStringField(TEXT("charge_from"), Wallet.Mode);
		return Common;
	}

	// Shared preview engine: runs synchronously on the game thread, read-only on world.
	struct FPreviewState
	{
		bool bPass = false;
		bool bBlueprintsUnlocked = false;
		bool bCanAfford = false;
		TArray<FString> MissingUnlocks;
		TArray<FString> Reasons;
		TArray<FItemAmount> TotalCost;
		TSharedPtr<FJsonObject> ReplyJson;
	};

	void AddUniqueBounded(TArray<FString>& List, const FString& Text, int32 MaxLen = MaxPreviewReasons)
	{
		if (Text.IsEmpty() || List.Contains(Text) || List.Num() >= MaxLen) return;
		List.Add(Text);
	}

	bool FindCraftRecipeByName(UWorld* World, const FString& RecipeName, TSubclassOf<UFGRecipe>& OutRecipe)
	{
		UClass* Base = UFGRecipe::StaticClass();
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* RClass = *It;
			if (!RClass || !IsValid(RClass) || RClass == Base || !RClass->IsChildOf(Base)) continue;
			if (RClass->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated)) continue;
			if (RClass->GetName().Equals(RecipeName, ESearchCase::IgnoreCase)
				|| UFGRecipe::GetRecipeName(RClass).ToString().Equals(RecipeName, ESearchCase::IgnoreCase))
			{
				OutRecipe = RClass;
				return true;
			}
		}
		return false;
	}

	TSubclassOf<UFGItemDescriptor> FindShardDescriptor()
	{
		TArray<FString> Near;
		TSubclassOf<UFGItemDescriptor> Desc = McpInternal::FindItemDescriptor(TEXT("Desc_CrystalShard_C"), Near);
		if (!Desc) Desc = McpInternal::FindItemDescriptor(TEXT("Power Shard"), Near);
		return Desc;
	}

	TSubclassOf<UFGItemDescriptor> FindSomersloopDescriptor()
	{
		TArray<FString> Near;
		TSubclassOf<UFGItemDescriptor> Desc = McpInternal::FindItemDescriptor(TEXT("Desc_WAT1_C"), Near);
		if (!Desc) Desc = McpInternal::FindItemDescriptor(TEXT("Somersloop"), Near);
		return Desc;
	}

	void RunPreviewOnGameThread(UWorld* World, const FBlueprintDoc& Doc, const FVector& AnchorM, int32 QuarterTurns,
		int32 RepeatCount, const FVector& StepM, bool bForceFlatZ, const TSharedPtr<FJsonObject>& Args,
		const McpInternal::FWallet& Wallet, FPreviewState& Out)
	{
		Out = FPreviewState();
		Out.bBlueprintsUnlocked = AreBlueprintsUnlocked(World);
		if (!Out.bBlueprintsUnlocked)
		{
			const FString Msg = TEXT("FICSIT Blueprints milestone (Tier 4, Schematic_4-5_C) is not unlocked");
			AddUniqueBounded(Out.MissingUnlocks, Msg);
			AddUniqueBounded(Out.Reasons, Msg);
		}

		AFGRecipeManager* Recipes = AFGRecipeManager::Get(World);
		const bool bOverclockOk = IsOverclockUnlocked(World);
		const bool bBoostOk = IsProductionBoostUnlocked(World);
		const TSharedRef<FJsonObject> WalletFields = CopyWalletFields(Args, Wallet);

		const TSubclassOf<UFGItemDescriptor> ShardItem = FindShardDescriptor();
		const TSubclassOf<UFGItemDescriptor> SloopItem = FindSomersloopDescriptor();

		// Preload power line class/defaults once for exact native wire span & cost math.
		UClass* WireCls = StaticLoadClass(AFGBuildableWire::StaticClass(), nullptr,
			TEXT("/Game/FactoryGame/Buildable/Factory/PowerLine/Build_PowerLine.Build_PowerLine_C"));
		TSubclassOf<UFGRecipe> WireRecipe;
		FString WireProduct;
		TArray<FString> WireNear;
		const bool bHasWireRecipe = McpInternal::ResolveBuildRecipe(TEXT("Recipe_PowerLine_C"), WireRecipe, WireProduct, WireNear);
		const bool bWireUnlocked = bHasWireRecipe && Recipes && Recipes->IsRecipeAvailable(WireRecipe);
		const float WireMaxLenCm = WireCls ? McpInternal::ReflectFloatField(WireCls->GetDefaultObject(), TEXT("mMaxLength"), 10000.f) : 10000.f;
		const float WireTowerMaxLenCm = WireCls ? McpInternal::ReflectFloatField(WireCls->GetDefaultObject(), TEXT("mMaxPowerTowerLength"), 30000.f) : 30000.f;
		const float WireLenPerCostCm = WireCls ? McpInternal::ReflectFloatField(WireCls->GetDefaultObject(), TEXT("mLengthPerCost"), 1000.f) : 1000.f;

		struct FPlannedPieceBox
		{
			FString Label;
			bool bFoundation = false;
			FOrientedBox2D Box;
		};
		TArray<FPlannedPieceBox> PlannedBoxes;

		// Order pieces in the same safe order blueprint_place uses (foundations first).
		TArray<const FPieceDef*> OrderedPieces;
		for (const FPieceDef& P : Doc.Pieces) OrderedPieces.Add(&P);
		OrderedPieces.Sort([](const FPieceDef& A, const FPieceDef& B)
		{
			const int32 RA = PlacementOrderRank(A.Kind);
			const int32 RB = PlacementOrderRank(B.Kind);
			if (RA != RB) return RA < RB;
			if (!FMath::IsNearlyEqual(A.OffsetM.Z, B.OffsetM.Z, 0.01)) return A.OffsetM.Z < B.OffsetM.Z;
			return A.Id < B.Id;
		});

		TMap<FString, const FPieceDef*> PieceById;
		for (const FPieceDef& P : Doc.Pieces) PieceById.Add(P.Id, &P);

		TArray<TSharedPtr<FJsonValue>> CopiesArr;
		bool bAllCopiesPass = true;

		for (int32 CopyIdx = 0; CopyIdx < RepeatCount; ++CopyIdx)
		{
			double OriginX = 0.0, OriginY = 0.0, OriginZ = 0.0;
			CopyOrigin(AnchorM.X, AnchorM.Y, AnchorM.Z, CopyIdx, StepM.X, StepM.Y, StepM.Z, OriginX, OriginY, OriginZ);
			const FVector OriginM(OriginX, OriginY, OriginZ);

			bool bCopyPass = true;
			TMap<FString, FVector> ResolvedLocCm;
			TMap<FString, bool> PieceValidMap;
			TArray<FOrientedBox2D> CopyFoundationBoxes;
			TArray<TSharedPtr<FJsonValue>> PieceRows;

			for (const FPieceDef* PPtr : OrderedPieces)
			{
				const FPieceDef& P = *PPtr;
				const FVector RotOffM = RotateOffsetM(P.OffsetM, QuarterTurns);
				const FVector TargetM = OriginM + RotOffM;
				const double TargetYaw = RotateYawDeg(P.YawDeg, QuarterTurns);
				const bool bIsFoundation = P.Kind == EPieceKind::Foundation;

				// Check if this non-foundation piece's center rests on a foundation placed earlier in this same blueprint copy.
				// Full rotated footprint coverage is checked below once the hologram yields Outcome.OrientedClearances.
				const FVector TargetCm = TargetM * 100.0;
				bool bOnBlueprintFoundation = false;
				if (!bIsFoundation && !CopyFoundationBoxes.IsEmpty())
				{
					bOnBlueprintFoundation = PointCoveredByOrientedFoundations(
						TargetCm.X, TargetCm.Y, TargetCm.Z,
						CopyFoundationBoxes.GetData(), CopyFoundationBoxes.Num());
				}

				// Downward ground/floor trace at target XY (with +/-5cm seam guard for lightweight decks).
				FHitResult FloorHit;
				bool bHitFloor = false;
				FCollisionQueryParams TraceParams(FName(TEXT("McpBlueprintFloorTrace")), false);
				auto TraceSample = [&](const FVector& Pt, FHitResult& OutH) -> bool
				{
					for (ECollisionChannel Ch : {ECC_Visibility, ECC_WorldStatic})
					{
						if (World->LineTraceSingleByChannel(OutH, Pt + FVector(0, 0, 3000.0), Pt - FVector(0, 0, 5000.0), Ch, TraceParams))
							return true;
					}
					return false;
				};
				bHitFloor = TraceSample(TargetCm, FloorHit);
				if (!bHitFloor || FloorHit.ImpactPoint.Z < TargetCm.Z - 50.0)
				{
					static const FVector2D Offs[] = {{5.0, 5.0}, {-5.0, -5.0}, {5.0, -5.0}, {-5.0, 5.0}};
					for (const FVector2D& Off : Offs)
					{
						FHitResult Alt;
						if (TraceSample(TargetCm + FVector(Off.X, Off.Y, 0.0), Alt)
							&& (!bHitFloor || (Alt.ImpactPoint.Z > FloorHit.ImpactPoint.Z + 25.0 && Alt.ImpactPoint.Z <= TargetCm.Z + 150.0)))
						{
							FloorHit = Alt;
							bHitFloor = true;
						}
					}
				}
				const FString FloorType = ClassifyFloorHit(FloorHit, bHitFloor, bOnBlueprintFoundation);

				// Resolve build recipe and check unlock.
				const FString Query = !P.RecipeName.IsEmpty() ? P.RecipeName : (!P.ProductName.IsEmpty() ? P.ProductName : P.ClassName);
				TSubclassOf<UFGRecipe> BuildRecipe;
				FString ProductName;
				TArray<FString> Near;
				const bool bRecipeFound = McpInternal::ResolveBuildRecipe(Query, BuildRecipe, ProductName, Near);
				const bool bUnlocked = bRecipeFound && Recipes && Recipes->IsRecipeAvailable(BuildRecipe);

				bool bPieceValid = true;
				bool bOverlap = false;
				FString OverlapWith;
				FString PieceReason;

				if (!bRecipeFound)
				{
					bPieceValid = false;
					PieceReason = FString::Printf(TEXT("build recipe not found for '%s'"), *Query);
				}
				else if (!bUnlocked)
				{
					bPieceValid = false;
					PieceReason = FString::Printf(TEXT("build recipe locked: %s"), *BuildRecipe->GetName());
					AddUniqueBounded(Out.MissingUnlocks, FString::Printf(TEXT("build recipe %s (%s)"), *BuildRecipe->GetName(), *ProductName));
				}

				// Check crafting recipe unlock if specified.
				if (!P.CraftRecipe.IsEmpty())
				{
					TSubclassOf<UFGRecipe> CraftRec;
					if (!FindCraftRecipeByName(World, P.CraftRecipe, CraftRec) || !Recipes || !Recipes->IsRecipeAvailable(CraftRec))
					{
						bPieceValid = false;
						const FString Msg = FString::Printf(TEXT("craft recipe locked or unknown: %s"), *P.CraftRecipe);
						PieceReason += (PieceReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Msg;
						AddUniqueBounded(Out.MissingUnlocks, Msg);
					}
				}

				// Check overclock / boost unlocks and add shard/somersloop costs.
				if (P.Shards > 0 || !FMath::IsNearlyEqual(P.ClockPercent, 100.0, 0.01))
				{
					if (!bOverclockOk)
					{
						bPieceValid = false;
						const FString Msg = TEXT("Overclock Production MAM research is not unlocked");
						PieceReason += (PieceReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Msg;
						AddUniqueBounded(Out.MissingUnlocks, Msg);
					}
					if (P.Shards > 0)
					{
						if (ShardItem) Out.TotalCost.Emplace(ShardItem, P.Shards);
						else
						{
							bPieceValid = false;
							PieceReason += TEXT("; Power Shard descriptor not found");
						}
					}
				}
				if (P.Somersloops > 0 || P.ProductionMultiplier > 1.001)
				{
					if (!bBoostOk)
					{
						bPieceValid = false;
						const FString Msg = TEXT("Production Amplifier MAM research is not unlocked");
						PieceReason += (PieceReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Msg;
						AddUniqueBounded(Out.MissingUnlocks, Msg);
					}
					if (P.Somersloops > 0)
					{
						if (SloopItem) Out.TotalCost.Emplace(SloopItem, P.Somersloops);
						else
						{
							bPieceValid = false;
							PieceReason += TEXT("; Somersloop descriptor not found");
						}
					}
				}

				// Run the real hologram dry-run via BuildPieceInternal (exact native placement & cost check).
				FVector PlacedCm = TargetCm;
				if (bRecipeFound && bUnlocked)
				{
					TSharedRef<FJsonObject> BuildArgs = MakeShared<FJsonObject>();
					BuildArgs->Values = WalletFields->Values;
					BuildArgs->SetStringField(TEXT("query"), BuildRecipe->GetName());
					BuildArgs->SetNumberField(TEXT("x"), TargetM.X);
					BuildArgs->SetNumberField(TEXT("y"), TargetM.Y);
					BuildArgs->SetNumberField(TEXT("z"), TargetM.Z);
					BuildArgs->SetNumberField(TEXT("yaw"), TargetYaw);
					BuildArgs->SetBoolField(TEXT("dry_run"), true);
					if (bIsFoundation || bForceFlatZ || bOnBlueprintFoundation)
					{
						BuildArgs->SetNumberField(TEXT("flat_z"), TargetM.Z);
					}

					McpInternal::FBuildOutcome Outcome;
					Outcome.bIgnoreUnaffordableDryRun = true;
					Outcome.bIgnoreFloorDryRun = bOnBlueprintFoundation;
					const FMcpToolResult DryRes = McpInternal::BuildPieceInternal(BuildArgs, &Outcome, 1000.0);
					Out.TotalCost.Append(Outcome.Cost);
					if (!Outcome.Location.IsNearlyZero() || DryRes.Text.Contains(TEXT("\"dryRun\"")))
					{
						PlacedCm = Outcome.Location;
					}
					if (!DryRes.Text.Contains(TEXT("\"dryRun\":true")))
					{
						bPieceValid = false;
						const auto ParsedErr = McpInternal::ParseArgs(DryRes.Text);
						FString ErrMsg;
						ParsedErr->TryGetStringField(TEXT("error"), ErrMsg);
						PieceReason += (PieceReason.IsEmpty() ? TEXT("") : TEXT("; ")) + (ErrMsg.IsEmpty() ? DryRes.Text : ErrMsg);
					}
					else if (!Outcome.bValid)
					{
						bPieceValid = false;
						bOverlap = Outcome.bOverlap || FloorType == TEXT("buildable")
							|| Outcome.Disqualifiers.Contains(TEXT("InvalidAimLocation"));
						if (bOverlap) OverlapWith = NearestBuildableDescription(World, PlacedCm);
						PieceReason += (PieceReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Outcome.Disqualifiers;
					}

					// When relying on blueprint-supplied foundations to satisfy FGCDInvalidFloor,
					// verify the piece's FULL ROTATED horizontal footprint (corners, edges, interior
					// in the piece's rotated local frame — not an inflated AABB) is covered by
					// blueprint foundations. Otherwise blueprint_place will fail mid-way.
					if (bPieceValid && bOnBlueprintFoundation && !bIsFoundation
						&& Outcome.Disqualifiers.Contains(TEXT("InvalidFloor")))
					{
						TArray<FOrientedBox2D> PieceFootprints;
						if (!Outcome.OrientedClearances.IsEmpty())
						{
							for (FOrientedBox2D Box : Outcome.OrientedClearances)
							{
								Box.MinZ = TargetCm.Z;
								PieceFootprints.Add(Box);
							}
						}
						else
						{
							PieceFootprints.Add(FOrientedBox2D{
								PlacedCm.X, PlacedCm.Y, 200.0, 200.0, TargetYaw,
								TargetCm.Z, TargetCm.Z + 200.0
							});
						}
						for (const FOrientedBox2D& FP : PieceFootprints)
						{
							if (!IsOrientedFootprintCoveredByFoundations(FP, CopyFoundationBoxes.GetData(), CopyFoundationBoxes.Num()))
							{
								bPieceValid = false;
								const FString Msg = FString::Printf(
									TEXT("rotated footprint (%.1fm x %.1fm @ %.0f deg) extends beyond blueprint foundations (FGCDInvalidFloor)"),
									(2.0 * FP.HalfX) / 100.0, (2.0 * FP.HalfY) / 100.0, FP.YawDeg);
								PieceReason += (PieceReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Msg;
								break;
							}
						}
					}

					// Inter-piece & inter-copy overlap check using oriented hologram clearances (catches colliding repeat copies without AABB false positives at 45 deg).
					TArray<FOrientedBox2D> CandidateBoxes = Outcome.OrientedClearances;
					if (CandidateBoxes.IsEmpty() && Outcome.Bounds.IsValid)
					{
						const FVector C = Outcome.Bounds.GetCenter();
						const FVector E = Outcome.Bounds.GetExtent();
						CandidateBoxes.Add(FOrientedBox2D{C.X, C.Y, E.X, E.Y, 0.0, Outcome.Bounds.Min.Z, Outcome.Bounds.Max.Z});
					}
					if (!CandidateBoxes.IsEmpty())
					{
						bool bHitOverlap = false;
						for (const FOrientedBox2D& Cand : CandidateBoxes)
						{
							for (const FPlannedPieceBox& Other : PlannedBoxes)
							{
								// Allow a non-foundation piece sitting on top of a foundation.
								if (bIsFoundation != Other.bFoundation) continue;
								if (OrientedBoxesOverlap(Cand, Other.Box, 20.0))
								{
									bPieceValid = false;
									bOverlap = true;
									bHitOverlap = true;
									OverlapWith = Other.Label;
									const FString Msg = FString::Printf(TEXT("overlaps planned blueprint piece %s"), *Other.Label);
									PieceReason += (PieceReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Msg;
									break;
								}
							}
							if (bHitOverlap) break;
						}
						const FString BoxLabel = FString::Printf(TEXT("copy%d:%s"), CopyIdx, *P.Id);
						for (const FOrientedBox2D& Cand : CandidateBoxes)
						{
							PlannedBoxes.Add({BoxLabel, bIsFoundation, Cand});
						}
					}
					if (bIsFoundation && bPieceValid)
					{
						if (!Outcome.OrientedClearances.IsEmpty())
						{
							CopyFoundationBoxes.Append(Outcome.OrientedClearances);
						}
						else if (Outcome.Bounds.IsValid)
						{
							const FVector C = Outcome.Bounds.GetCenter();
							const FVector E = Outcome.Bounds.GetExtent();
							CopyFoundationBoxes.Add(FOrientedBox2D{C.X, C.Y, E.X, E.Y, TargetYaw, Outcome.Bounds.Min.Z, Outcome.Bounds.Max.Z});
						}
						else
						{
							CopyFoundationBoxes.Add(FOrientedBox2D{
								PlacedCm.X, PlacedCm.Y, 400.0, 400.0, TargetYaw,
								PlacedCm.Z - 200.0, PlacedCm.Z + 200.0
							});
						}
					}
				}
				ResolvedLocCm.Add(P.Id, PlacedCm);
				PieceValidMap.Add(P.Id, bPieceValid);
				if (!bPieceValid)
				{
					bCopyPass = false;
					AddUniqueBounded(Out.Reasons, FString::Printf(TEXT("copy %d piece %s (%s): %s"), CopyIdx, *P.Id, *P.ClassName, *PieceReason));
				}

				TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("id"), P.Id);
				Row->SetStringField(TEXT("class"), P.ClassName);
				if (!ProductName.IsEmpty()) Row->SetStringField(TEXT("product"), ProductName);
				Row->SetObjectField(TEXT("at"), PointObj(PlacedCm / 100.0));
				Row->SetNumberField(TEXT("yaw"), Round2(TargetYaw));
				if (bHitFloor) Row->SetNumberField(TEXT("groundZ_m"), Round2(FloorHit.ImpactPoint.Z / 100.0));
				else Row->SetField(TEXT("groundZ_m"), MakeShared<FJsonValueNull>());
				Row->SetStringField(TEXT("floorType"), FloorType);
				Row->SetBoolField(TEXT("unlocked"), bUnlocked);
				Row->SetBoolField(TEXT("overlap"), bOverlap);
				if (!OverlapWith.IsEmpty()) Row->SetStringField(TEXT("overlapWith"), OverlapWith);
				Row->SetBoolField(TEXT("valid"), bPieceValid);
				if (!PieceReason.IsEmpty()) Row->SetStringField(TEXT("reasons"), PieceReason);
				PieceRows.Add(MakeShared<FJsonValueObject>(Row));
			}

			// Validate all connections (belts, pipes, wires) in this copy.
			TArray<TSharedPtr<FJsonValue>> ConnRows;
			TSet<FString> UsedBeltPorts;
			TSet<FString> UsedPipePorts;
			TMap<FString, int32> UsedWireSlots;

			const auto PredictPortWorldCm = [&](const FString& PieceId, const FString& PortName, const FString& Kind, FVector& OutWorldCm, bool& bFoundPort)
			{
				bFoundPort = false;
				const FVector* PieceLoc = ResolvedLocCm.Find(PieceId);
				const FPieceDef* const* PiecePtr = PieceById.Find(PieceId);
				if (!PieceLoc || !PiecePtr) return;
				OutWorldCm = *PieceLoc;
				for (const FPortDef& Port : (*PiecePtr)->Ports)
				{
					if (Port.Kind == Kind && (Port.Name == PortName || PortName.IsEmpty()))
					{
						OutWorldCm = *PieceLoc + RotateOffsetM(Port.LocalOffsetM, QuarterTurns) * 100.0;
						bFoundPort = true;
						return;
					}
				}
				// Inline blueprints may omit port offsets; allow piece center fallback if ports array is empty.
				bFoundPort = (*PiecePtr)->Ports.IsEmpty();
			};

			auto AppendReason = [](FString& Dst, const FString& Part)
			{
				if (Part.IsEmpty()) return;
				if (!Dst.IsEmpty()) Dst += TEXT("; ");
				Dst += Part;
			};

			// Belts & Lifts
			for (const FBeltDef& B : Doc.Belts)
			{
				bool bWillSnap = true;
				FString ConnReason;
				const bool bFromOk = PieceValidMap.FindRef(B.FromPiece);
				const bool bToOk = PieceValidMap.FindRef(B.ToPiece);
				if (!bFromOk || !bToOk)
				{
					bWillSnap = false;
					AppendReason(ConnReason, TEXT("endpoint piece did not pass preview"));
				}
				const FString BeltQuery = !B.RecipeName.IsEmpty() ? B.RecipeName : (!B.ProductName.IsEmpty() ? B.ProductName : TEXT("Conveyor Belt Mk.1"));
				TSubclassOf<UFGRecipe> BeltRecipe;
				FString BeltProd;
				TArray<FString> BeltNear;
				const bool bRecipeOk = McpInternal::ResolveBuildRecipe(BeltQuery, BeltRecipe, BeltProd, BeltNear);
				const bool bBeltUnlocked = bRecipeOk && Recipes && Recipes->IsRecipeAvailable(BeltRecipe);
				if (!bBeltUnlocked)
				{
					bWillSnap = false;
					const FString Msg = FString::Printf(TEXT("belt recipe locked or unknown: %s"), *BeltQuery);
					AppendReason(ConnReason, Msg);
					AddUniqueBounded(Out.MissingUnlocks, Msg);
				}
				const FString FromKey = B.FromPiece + TEXT(":") + B.FromPort;
				const FString ToKey = B.ToPiece + TEXT(":") + B.ToPort;
				if (!B.FromPort.IsEmpty() && UsedBeltPorts.Contains(FromKey))
				{
					bWillSnap = false;
					AppendReason(ConnReason, TEXT("duplicate output port usage"));
				}
				if (!B.ToPort.IsEmpty() && UsedBeltPorts.Contains(ToKey))
				{
					bWillSnap = false;
					AppendReason(ConnReason, TEXT("duplicate input port usage"));
				}
				UsedBeltPorts.Add(FromKey);
				UsedBeltPorts.Add(ToKey);

				FVector FromCm = FVector::ZeroVector, ToCm = FVector::ZeroVector;
				bool bHasFromPort = false, bHasToPort = false;
				PredictPortWorldCm(B.FromPiece, B.FromPort, TEXT("belt"), FromCm, bHasFromPort);
				PredictPortWorldCm(B.ToPiece, B.ToPort, TEXT("belt"), ToCm, bHasToPort);
				if (!bHasFromPort || !bHasToPort)
				{
					bWillSnap = false;
					AppendReason(ConnReason, TEXT("named belt port not found on piece"));
				}
				const double DistCm = FVector::Dist(FromCm, ToCm);
				const double MaxLenCm = B.bLift ? 4800.0 : 5600.0;
				if (DistCm > MaxLenCm)
				{
					bWillSnap = false;
					AppendReason(ConnReason, FString::Printf(TEXT("span %.1f m exceeds max %.1f m"), DistCm / 100.0, MaxLenCm / 100.0));
				}

				// Belt cost calculation: prefer captured exact native multiplier when endpoint chord matches capture.
				if (bRecipeOk)
				{
					double OrigChordCm = B.LengthM * 100.0;
					const FPieceDef* const* OrigFromP = PieceById.Find(B.FromPiece);
					const FPieceDef* const* OrigToP = PieceById.Find(B.ToPiece);
					if (OrigFromP && OrigToP)
					{
						FVector OF = (*OrigFromP)->OffsetM;
						FVector OT = (*OrigToP)->OffsetM;
						for (const FPortDef& Pt : (*OrigFromP)->Ports)
						{
							if (Pt.Kind == TEXT("belt") && Pt.Name == B.FromPort) { OF += Pt.LocalOffsetM; break; }
						}
						for (const FPortDef& Pt : (*OrigToP)->Ports)
						{
							if (Pt.Kind == TEXT("belt") && Pt.Name == B.ToPort) { OT += Pt.LocalOffsetM; break; }
						}
						OrigChordCm = FVector::Dist(OF, OT) * 100.0;
					}
					const int32 Mult = (B.CostMultiplier > 0 && FMath::Abs(DistCm - OrigChordCm) < 30.0)
						? B.CostMultiplier
						: CostMultiplierForLength(DistCm > 0.0 ? DistCm : B.LengthM * 100.0, 200.0);
					for (FItemAmount Line : UFGRecipe::GetIngredients(World, BeltRecipe))
					{
						Line.Amount *= Mult;
						Out.TotalCost.Add(Line);
					}
				}

				if (!bWillSnap)
				{
					bCopyPass = false;
					AddUniqueBounded(Out.Reasons, FString::Printf(TEXT("copy %d belt %s (%s->%s): %s"), CopyIdx, *B.Id, *B.FromPiece, *B.ToPiece, *ConnReason));
				}

				TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("id"), B.Id);
				Row->SetStringField(TEXT("type"), B.bLift ? TEXT("lift") : TEXT("belt"));
				Row->SetStringField(TEXT("fromPiece"), B.FromPiece);
				Row->SetStringField(TEXT("fromPort"), B.FromPort);
				Row->SetStringField(TEXT("toPiece"), B.ToPiece);
				Row->SetStringField(TEXT("toPort"), B.ToPort);
				Row->SetNumberField(TEXT("length_m"), Round2((DistCm > 0.0 ? DistCm : B.LengthM * 100.0) / 100.0));
				Row->SetBoolField(TEXT("unlocked"), bBeltUnlocked);
				Row->SetBoolField(TEXT("willSnap"), bWillSnap);
				if (!ConnReason.IsEmpty()) Row->SetStringField(TEXT("reasons"), ConnReason);
				ConnRows.Add(MakeShared<FJsonValueObject>(Row));
			}

			// Pipes
			for (const FPipeDef& Pipe : Doc.Pipes)
			{
				bool bWillSnap = true;
				FString ConnReason;
				if (!PieceValidMap.FindRef(Pipe.FromPiece) || !PieceValidMap.FindRef(Pipe.ToPiece))
				{
					bWillSnap = false;
					ConnReason = TEXT("endpoint piece did not pass preview");
				}
				const FString PipeQuery = !Pipe.RecipeName.IsEmpty() ? Pipe.RecipeName : (!Pipe.ProductName.IsEmpty() ? Pipe.ProductName : TEXT("Pipeline Mk.1"));
				TSubclassOf<UFGRecipe> PipeRecipe;
				FString PipeProd;
				TArray<FString> PipeNear;
				const bool bRecipeOk = McpInternal::ResolveBuildRecipe(PipeQuery, PipeRecipe, PipeProd, PipeNear);
				const bool bPipeUnlocked = bRecipeOk && Recipes && Recipes->IsRecipeAvailable(PipeRecipe);
				if (!bPipeUnlocked)
				{
					bWillSnap = false;
					const FString Msg = FString::Printf(TEXT("pipe recipe locked or unknown: %s"), *PipeQuery);
					ConnReason += (ConnReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Msg;
					AddUniqueBounded(Out.MissingUnlocks, Msg);
				}
				const FString FromKey = Pipe.FromPiece + TEXT(":") + Pipe.FromPort;
				const FString ToKey = Pipe.ToPiece + TEXT(":") + Pipe.ToPort;
				if (!Pipe.FromPort.IsEmpty() && UsedPipePorts.Contains(FromKey))
				{
					bWillSnap = false;
					ConnReason += TEXT("; duplicate pipe source port usage");
				}
				if (!Pipe.ToPort.IsEmpty() && UsedPipePorts.Contains(ToKey))
				{
					bWillSnap = false;
					ConnReason += TEXT("; duplicate pipe destination port usage");
				}
				UsedPipePorts.Add(FromKey);
				UsedPipePorts.Add(ToKey);

				FVector FromCm = FVector::ZeroVector, ToCm = FVector::ZeroVector;
				bool bHasFromPort = false, bHasToPort = false;
				PredictPortWorldCm(Pipe.FromPiece, Pipe.FromPort, TEXT("pipe"), FromCm, bHasFromPort);
				PredictPortWorldCm(Pipe.ToPiece, Pipe.ToPort, TEXT("pipe"), ToCm, bHasToPort);
				if (!bHasFromPort || !bHasToPort)
				{
					bWillSnap = false;
					ConnReason += TEXT("; named pipe port not found on piece");
				}
				const double DistCm = FVector::Dist(FromCm, ToCm);
				if (DistCm > 5600.0)
				{
					bWillSnap = false;
					ConnReason += FString::Printf(TEXT("; pipe span %.1f m exceeds max 56.0 m"), DistCm / 100.0);
				}
				if (bRecipeOk)
				{
					double OrigChordCm = Pipe.LengthM * 100.0;
					const FPieceDef* const* OrigFromP = PieceById.Find(Pipe.FromPiece);
					const FPieceDef* const* OrigToP = PieceById.Find(Pipe.ToPiece);
					if (OrigFromP && OrigToP)
					{
						FVector OF = (*OrigFromP)->OffsetM;
						FVector OT = (*OrigToP)->OffsetM;
						for (const FPortDef& Pt : (*OrigFromP)->Ports)
						{
							if (Pt.Kind == TEXT("pipe") && Pt.Name == Pipe.FromPort) { OF += Pt.LocalOffsetM; break; }
						}
						for (const FPortDef& Pt : (*OrigToP)->Ports)
						{
							if (Pt.Kind == TEXT("pipe") && Pt.Name == Pipe.ToPort) { OT += Pt.LocalOffsetM; break; }
						}
						OrigChordCm = FVector::Dist(OF, OT) * 100.0;
					}
					const int32 Mult = (Pipe.CostMultiplier > 0 && FMath::Abs(DistCm - OrigChordCm) < 30.0)
						? Pipe.CostMultiplier
						: CostMultiplierForLength(DistCm > 0.0 ? DistCm : Pipe.LengthM * 100.0, 200.0);
					for (FItemAmount Line : UFGRecipe::GetIngredients(World, PipeRecipe))
					{
						Line.Amount *= Mult;
						Out.TotalCost.Add(Line);
					}
				}
				if (!bWillSnap)
				{
					bCopyPass = false;
					AddUniqueBounded(Out.Reasons, FString::Printf(TEXT("copy %d pipe %s (%s->%s): %s"), CopyIdx, *Pipe.Id, *Pipe.FromPiece, *Pipe.ToPiece, *ConnReason));
				}

				TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("id"), Pipe.Id);
				Row->SetStringField(TEXT("type"), TEXT("pipe"));
				Row->SetStringField(TEXT("fromPiece"), Pipe.FromPiece);
				Row->SetStringField(TEXT("fromPort"), Pipe.FromPort);
				Row->SetStringField(TEXT("toPiece"), Pipe.ToPiece);
				Row->SetStringField(TEXT("toPort"), Pipe.ToPort);
				Row->SetNumberField(TEXT("length_m"), Round2((DistCm > 0.0 ? DistCm : Pipe.LengthM * 100.0) / 100.0));
				Row->SetBoolField(TEXT("unlocked"), bPipeUnlocked);
				Row->SetBoolField(TEXT("willSnap"), bWillSnap);
				if (!ConnReason.IsEmpty()) Row->SetStringField(TEXT("reasons"), ConnReason);
				ConnRows.Add(MakeShared<FJsonValueObject>(Row));
			}

			// Wires
			const auto PredictSocketWorldCm = [&](const FString& PieceId, const FString& SocketName, FVector& OutWorldCm, int32& OutMaxConn, bool& bFoundSock)
			{
				bFoundSock = false;
				OutMaxConn = 4;
				const FVector* PieceLoc = ResolvedLocCm.Find(PieceId);
				const FPieceDef* const* PiecePtr = PieceById.Find(PieceId);
				if (!PieceLoc || !PiecePtr) return;
				OutWorldCm = *PieceLoc;
				for (const FSocketDef& Sock : (*PiecePtr)->PowerSockets)
				{
					if (Sock.Name == SocketName || SocketName.IsEmpty())
					{
						OutWorldCm = *PieceLoc + RotateOffsetM(Sock.LocalOffsetM, QuarterTurns) * 100.0;
						OutMaxConn = FMath::Max(1, Sock.MaxConnections);
						bFoundSock = true;
						return;
					}
				}
				bFoundSock = (*PiecePtr)->PowerSockets.IsEmpty();
			};

			TMap<FString, FString> WireParent;
			auto FindWireRoot = [&](const FString& Id)
			{
				FString Cur = Id;
				while (const FString* Next = WireParent.Find(Cur))
				{
					if (*Next == Cur) break;
					Cur = *Next;
				}
				return Cur;
			};

			for (const FWireDef& W : Doc.Wires)
			{
				bool bWillSnap = true;
				FString ConnReason;
				if (!PieceValidMap.FindRef(W.FromPiece) || !PieceValidMap.FindRef(W.ToPiece))
				{
					bWillSnap = false;
					ConnReason = TEXT("endpoint piece did not pass preview");
				}
				if (!bWireUnlocked)
				{
					bWillSnap = false;
					const FString Msg = TEXT("Power Line recipe is locked or unavailable");
					ConnReason += (ConnReason.IsEmpty() ? TEXT("") : TEXT("; ")) + Msg;
					AddUniqueBounded(Out.MissingUnlocks, Msg);
				}
				FVector ACm = FVector::ZeroVector, BCm = FVector::ZeroVector;
				int32 MaxA = 4, MaxB = 4;
				bool bFoundA = false, bFoundB = false;
				PredictSocketWorldCm(W.FromPiece, W.FromSocket, ACm, MaxA, bFoundA);
				PredictSocketWorldCm(W.ToPiece, W.ToSocket, BCm, MaxB, bFoundB);
				if (!bFoundA || !bFoundB)
				{
					bWillSnap = false;
					AppendReason(ConnReason, TEXT("named power socket not found on piece"));
				}
				const FString RootA = FindWireRoot(W.FromPiece);
				const FString RootB = FindWireRoot(W.ToPiece);
				const bool bRedundantCircuit = (RootA == RootB);
				if (!bRedundantCircuit)
				{
					const FString KeyA = W.FromPiece + TEXT(":") + W.FromSocket;
					const FString KeyB = W.ToPiece + TEXT(":") + W.ToSocket;
					if (++UsedWireSlots.FindOrAdd(KeyA) > MaxA)
					{
						bWillSnap = false;
						AppendReason(ConnReason, FString::Printf(TEXT("socket %s exceeds max connections (%d)"), *KeyA, MaxA));
					}
					if (++UsedWireSlots.FindOrAdd(KeyB) > MaxB)
					{
						bWillSnap = false;
						AppendReason(ConnReason, FString::Printf(TEXT("socket %s exceeds max connections (%d)"), *KeyB, MaxB));
					}
				}
				const double DistCm = FVector::Dist(ACm, BCm);
				const FPieceDef* const* PA = PieceById.Find(W.FromPiece);
				const FPieceDef* const* PB = PieceById.Find(W.ToPiece);
				const bool bBothTowers = PA && PB && (*PA)->ClassName.Contains(TEXT("PowerTower")) && (*PB)->ClassName.Contains(TEXT("PowerTower"));
				const double LimitCm = bBothTowers ? WireTowerMaxLenCm : WireMaxLenCm;
				if (DistCm > LimitCm)
				{
					bWillSnap = false;
					AppendReason(ConnReason, FString::Printf(TEXT("wire span %.1f m exceeds max %.1f m"), DistCm / 100.0, LimitCm / 100.0));
				}
				if (bHasWireRecipe && !bRedundantCircuit)
				{
					const double EffLenCm = DistCm > 0.0 ? DistCm : W.LengthM * 100.0;
					const int32 Mult = WireLenPerCostCm > 0.0f ? FMath::Max(1, FMath::CeilToInt(EffLenCm / WireLenPerCostCm)) : 1;
					for (FItemAmount Line : McpInternal::MergeAmounts(UFGRecipe::GetIngredients(World, WireRecipe)))
					{
						Line.Amount *= Mult;
						Out.TotalCost.Add(Line);
					}
				}
				if (bWillSnap && !bRedundantCircuit)
				{
					WireParent.Add(RootA, RootB);
				}
				if (!bWillSnap)
				{
					bCopyPass = false;
					AddUniqueBounded(Out.Reasons, FString::Printf(TEXT("copy %d wire %s (%s->%s): %s"), CopyIdx, *W.Id, *W.FromPiece, *W.ToPiece, *ConnReason));
				}

				TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("id"), W.Id);
				Row->SetStringField(TEXT("type"), TEXT("wire"));
				Row->SetStringField(TEXT("fromPiece"), W.FromPiece);
				Row->SetStringField(TEXT("fromPort"), W.FromSocket);
				Row->SetStringField(TEXT("toPiece"), W.ToPiece);
				Row->SetStringField(TEXT("toPort"), W.ToSocket);
				Row->SetNumberField(TEXT("length_m"), Round2((DistCm > 0.0 ? DistCm : W.LengthM * 100.0) / 100.0));
				Row->SetBoolField(TEXT("unlocked"), bWireUnlocked);
				Row->SetBoolField(TEXT("willSnap"), bWillSnap);
				if (!ConnReason.IsEmpty()) Row->SetStringField(TEXT("reasons"), ConnReason);
				ConnRows.Add(MakeShared<FJsonValueObject>(Row));
			}

			if (!bCopyPass) bAllCopiesPass = false;
			TSharedRef<FJsonObject> CopyObj = MakeShared<FJsonObject>();
			CopyObj->SetNumberField(TEXT("copyIndex"), CopyIdx);
			CopyObj->SetObjectField(TEXT("origin"), PointObj(OriginM));
			CopyObj->SetBoolField(TEXT("pass"), bCopyPass);
			CopyObj->SetArrayField(TEXT("pieces"), PieceRows);
			CopyObj->SetArrayField(TEXT("connections"), ConnRows);
			CopiesArr.Add(MakeShared<FJsonValueObject>(CopyObj));
		}

		// Merge total cost and compare against wallet.
		Out.TotalCost = McpInternal::MergeAmounts(Out.TotalCost);
		Out.bCanAfford = Wallet.CanPay(Out.TotalCost);
		TArray<TSharedPtr<FJsonValue>> CostArr;
		for (const FItemAmount& Line : Out.TotalCost)
		{
			const int32 Have = Wallet.Count(Line.ItemClass);
			const int32 Shortfall = FMath::Max(0, Line.Amount - Have);
			TSharedRef<FJsonObject> C = MakeShared<FJsonObject>();
			C->SetStringField(TEXT("item"), McpInternal::ItemName(Line.ItemClass));
			C->SetStringField(TEXT("class"), Line.ItemClass ? Line.ItemClass->GetName() : TEXT(""));
			C->SetNumberField(TEXT("required"), Line.Amount);
			C->SetNumberField(TEXT("available"), Have);
			C->SetNumberField(TEXT("shortfall"), Shortfall);
			CostArr.Add(MakeShared<FJsonValueObject>(C));
			if (Shortfall > 0)
			{
				AddUniqueBounded(Out.Reasons, FString::Printf(TEXT("wallet short %d %s (need %d, have %d)"),
					Shortfall, *McpInternal::ItemName(Line.ItemClass), Line.Amount, Have));
			}
		}

		Out.bPass = Out.bBlueprintsUnlocked && bAllCopiesPass && Out.bCanAfford;

		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("pass"), Out.bPass);
		if (!Doc.Name.IsEmpty()) Reply->SetStringField(TEXT("blueprint"), Doc.Name);
		Reply->SetBoolField(TEXT("blueprintsUnlocked"), Out.bBlueprintsUnlocked);
		Reply->SetObjectField(TEXT("anchor"), PointObj(AnchorM));
		Reply->SetNumberField(TEXT("yaw"), QuarterTurns * 90);
		Reply->SetNumberField(TEXT("repeatCount"), RepeatCount);
		TSharedRef<FJsonObject> WalletJson = MakeShared<FJsonObject>();
		WalletJson->SetStringField(TEXT("charge_from"), Wallet.Mode);
		if (!Wallet.WorkerName.IsEmpty()) WalletJson->SetStringField(TEXT("worker"), Wallet.WorkerName);
		WalletJson->SetBoolField(TEXT("canAfford"), Out.bCanAfford);
		Reply->SetObjectField(TEXT("wallet"), WalletJson);
		Reply->SetArrayField(TEXT("totalCost"), CostArr);

		TArray<TSharedPtr<FJsonValue>> MissingArr;
		for (const FString& M : Out.MissingUnlocks) MissingArr.Add(MakeShared<FJsonValueString>(M));
		Reply->SetArrayField(TEXT("missingUnlocks"), MissingArr);

		TArray<TSharedPtr<FJsonValue>> ReasonsArr;
		for (const FString& R : Out.Reasons) ReasonsArr.Add(MakeShared<FJsonValueString>(R));
		Reply->SetArrayField(TEXT("reasons"), ReasonsArr);
		Reply->SetArrayField(TEXT("copies"), CopiesArr);
		Out.ReplyJson = Reply;
	}

	UFGFactoryConnectionComponent* FindBeltPortByName(AActor* Actor, const FString& PortName, EFactoryConnectionDirection Dir)
	{
		if (!IsValid(Actor)) return nullptr;
		TArray<UFGFactoryConnectionComponent*> Ports;
		Actor->GetComponents<UFGFactoryConnectionComponent>(Ports);
		UFGFactoryConnectionComponent* Fallback = nullptr;
		for (UFGFactoryConnectionComponent* P : Ports)
		{
			if (!P || P->GetDirection() != Dir) continue;
			if (!PortName.IsEmpty() && P->GetName() == PortName) return P;
			if (!Fallback && !P->IsConnected()) Fallback = P;
		}
		return PortName.IsEmpty() ? Fallback : nullptr;
	}

	UFGPipeConnectionComponent* FindPipePortByName(AActor* Actor, const FString& PortName)
	{
		if (!IsValid(Actor)) return nullptr;
		TArray<UFGPipeConnectionComponent*> Ports;
		Actor->GetComponents<UFGPipeConnectionComponent>(Ports);
		UFGPipeConnectionComponent* Fallback = nullptr;
		for (UFGPipeConnectionComponent* P : Ports)
		{
			if (!P) continue;
			if (!PortName.IsEmpty() && P->GetName() == PortName) return P;
			if (!Fallback && !P->IsConnected()) Fallback = P;
		}
		return PortName.IsEmpty() ? Fallback : nullptr;
	}

	UFGPowerConnectionComponent* FindPowerSocketByName(AActor* Actor, const FString& SocketName)
	{
		if (!IsValid(Actor)) return nullptr;
		TArray<UFGPowerConnectionComponent*> Socks;
		Actor->GetComponents<UFGPowerConnectionComponent>(Socks);
		UFGPowerConnectionComponent* Fallback = nullptr;
		for (UFGPowerConnectionComponent* S : Socks)
		{
			if (!S) continue;
			if (!SocketName.IsEmpty() && S->GetName() == SocketName) return S;
			if (!Fallback) Fallback = S;
		}
		return Fallback;
	}

	UObject* PowerCircuitOf(UFGPowerConnectionComponent* C)
	{
		UObject* Circ = nullptr;
		if (C)
		{
			if (UFunction* F = C->FindFunction(FName(TEXT("GetPowerCircuit")))) C->ProcessEvent(F, &Circ);
		}
		return Circ;
	}

	bool RollbackLightweight(UWorld* World, FLightweightBuildableInstanceRef& Ref, const McpInternal::FWallet& Wallet,
		TArray<FInventoryStack>& OutRefunded, FString& OutError)
	{
		if (!Ref.IsValid()) return true;
		const TSubclassOf<AFGBuildable> Cls = Ref.GetBuildableClass();
		const AFGBuildable* CDO = Cls ? Cls->GetDefaultObject<AFGBuildable>() : nullptr;
		TArray<FInventoryStack> Stacks;
		if (CDO && Ref.GetBuiltWithRecipe())
		{
			const FFGDynamicStruct EmptyData;
			const FFGDynamicStruct* Data = Ref.GetTypeSpecificData();
			CDO->GetLightweightBuildableDismantleRefundReturns(World, Ref.GetBuiltWithRecipe(), Data ? *Data : EmptyData, Stacks);
		}
		const FVector Loc = Ref.GetBuildableTransform().GetTranslation();
		if (!Ref.Remove())
		{
			OutError = TEXT("failed to remove lightweight foundation instance");
			return false;
		}
		TArray<FInventoryStack> Overflow;
		for (const FInventoryStack& Stack : Stacks)
		{
			FInventoryStack Rem = Stack;
			const int32 Credited = Wallet.Credit(Stack);
			if (Credited > 0)
			{
				FInventoryStack Added = Stack;
				Added.NumItems = Credited;
				OutRefunded.Add(Added);
			}
			Rem.NumItems -= Credited;
			if (Rem.NumItems > 0) Overflow.Add(Rem);
		}
		if (!Overflow.IsEmpty())
		{
			AFGCrate* Crate = nullptr;
			AFGItemPickup_Spawnable::SpawnInventoryCrate(World, Overflow, Loc, {}, Crate);
		}
		return true;
	}
}

FMcpToolResult ToolBlueprintCapture(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpBlueprints;
	FString Name;
	if (!Args->TryGetStringField(TEXT("name"), Name) || !IsValidName(Name))
	{
		return BpError(TEXT("valid blueprint name required (1..64 chars of [A-Za-z0-9_-], starting with alphanumeric)"));
	}

	const TArray<TSharedPtr<FJsonValue>>* IdsArr = nullptr;
	const bool bByIds = Args->TryGetArrayField(TEXT("ids"), IdsArr) && IdsArr && !IdsArr->IsEmpty();
	FVector AnchorM = FVector::ZeroVector;
	const bool bHasAnchor = ReadAnchorM(Args, AnchorM);
	if (!bByIds && !bHasAnchor)
	{
		return BpError(TEXT("supply anchor {x,y,z} (or x,y,z) with radius_m, or ids[]"));
	}
	double RadiusM = 30.0;
	Args->TryGetNumberField(TEXT("radius_m"), RadiusM);
	if (!FMath::IsFinite(RadiusM) || RadiusM < 1.0 || RadiusM > MaxCaptureRadiusM)
	{
		return BpError(FString::Printf(TEXT("radius_m must be between 1 and %.0f"), MaxCaptureRadiusM));
	}
	bool bIncludeFoundations = false;
	Args->TryGetBoolField(TEXT("include_foundations"), bIncludeFoundations);
	bool bOverwrite = true;
	Args->TryGetBoolField(TEXT("overwrite"), bOverwrite);

	const FString SavePath = BlueprintFilePath(Name);
	if (!bOverwrite && IFileManager::Get().FileExists(*SavePath))
	{
		return BpError(FString::Printf(TEXT("blueprint '%s' already exists and overwrite=false"), *Name));
	}

	TSet<FString> RequestedIds;
	if (bByIds)
	{
		for (const TSharedPtr<FJsonValue>& V : *IdsArr)
		{
			FString IdStr;
			if (V->TryGetString(IdStr) && !IdStr.IsEmpty()) RequestedIds.Add(IdStr);
		}
		if (RequestedIds.IsEmpty()) return BpError(TEXT("ids[] must contain non-empty actor id strings"));
	}

	FMcpToolResult Result = BpError(TEXT("no active game world"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;

		const FVector AnchorCm = AnchorM * 100.0;
		const double RadiusCmSq = FMath::Square(RadiusM * 100.0);

		TArray<AFGBuildable*> StructuralActors;
		TArray<AFGBuildableConveyorBase*> BeltActors;
		TArray<AFGBuildablePipeline*> PipeActors;
		TArray<AFGBuildableWire*> WireActors;
		TSet<FString> MatchedIds;
		TArray<FUncapturedDef> Uncaptured;

		auto ConsiderActor = [&](AFGBuildable* B)
		{
			if (!IsValid(B) || B->IsValidLowLevelFast(true) == false) return;
			const FString ActorName = B->GetName();
			if (bByIds)
			{
				if (!RequestedIds.Contains(ActorName)) return;
				MatchedIds.Add(ActorName);
			}
			else
			{
				const bool bInRadius = FVector::DistSquared(B->GetActorLocation(), AnchorCm) <= RadiusCmSq;
				if (!bInRadius)
				{
					// Links (belts, pipes, wires) can have origins slightly outside radius when endpoints are inside.
					if (!B->IsA<AFGBuildableConveyorBase>() && !B->IsA<AFGBuildablePipeline>() && !B->IsA<AFGBuildableWire>())
						return;
				}
			}

			if (AFGBuildableConveyorBase* Belt = Cast<AFGBuildableConveyorBase>(B))
			{
				BeltActors.Add(Belt);
				return;
			}
			if (AFGBuildablePipeline* Pipe = Cast<AFGBuildablePipeline>(B))
			{
				PipeActors.Add(Pipe);
				return;
			}
			if (AFGBuildableWire* Wire = Cast<AFGBuildableWire>(B))
			{
				WireActors.Add(Wire);
				return;
			}
			const EPieceKind Kind = ClassifyBuildable(B);
			if (Kind == EPieceKind::Foundation && !bIncludeFoundations && !bByIds)
			{
				return;
			}
			if (IsUniqueNonBlueprintable(B))
			{
				Uncaptured.Add({ActorName, B->GetClass()->GetName(), TEXT("unique progression structure cannot be blueprinted")});
				return;
			}
			StructuralActors.Add(B);
		};

		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			ConsiderActor(*It);
		}
		if (bByIds)
		{
			// Also include connecting belts/pipes/wires between the explicitly selected structural pieces.
			TSet<AActor*> SelectedSet;
			for (AFGBuildable* S : StructuralActors) SelectedSet.Add(S);
			for (TActorIterator<AFGBuildableConveyorBase> It(World); It; ++It)
			{
				if (!IsValid(*It) || BeltActors.Contains(*It)) continue;
				UFGFactoryConnectionComponent* In = BeltEnd(*It, EFactoryConnectionDirection::FCD_INPUT);
				UFGFactoryConnectionComponent* Out = BeltEnd(*It, EFactoryConnectionDirection::FCD_OUTPUT);
				AActor* Src = (In && In->GetConnection()) ? In->GetConnection()->GetOuterBuildable() : nullptr;
				AActor* Dst = (Out && Out->GetConnection()) ? Out->GetConnection()->GetOuterBuildable() : nullptr;
				if (Src && Dst && SelectedSet.Contains(Src) && SelectedSet.Contains(Dst)) BeltActors.Add(*It);
			}
			for (TActorIterator<AFGBuildablePipeline> It(World); It; ++It)
			{
				if (!IsValid(*It) || PipeActors.Contains(*It)) continue;
				TInlineComponentArray<UFGPipeConnectionComponent*> PComps(*It);
				if (PComps.Num() >= 2 && PComps[0]->GetPipeConnection() && PComps[1]->GetPipeConnection())
				{
					AActor* A0 = PComps[0]->GetPipeConnection()->GetOwner();
					AActor* A1 = PComps[1]->GetPipeConnection()->GetOwner();
					if (A0 && A1 && SelectedSet.Contains(A0) && SelectedSet.Contains(A1)) PipeActors.Add(*It);
				}
			}
			for (TActorIterator<AFGBuildableWire> It(World); It; ++It)
			{
				if (!IsValid(*It) || WireActors.Contains(*It)) continue;
				UFGCircuitConnectionComponent* C0 = It->GetConnection(0);
				UFGCircuitConnectionComponent* C1 = It->GetConnection(1);
				AActor* A0 = C0 ? C0->GetOwner() : nullptr;
				AActor* A1 = C1 ? C1->GetOwner() : nullptr;
				if (A0 && A1 && SelectedSet.Contains(A0) && SelectedSet.Contains(A1)) WireActors.Add(*It);
			}
			for (const FString& Req : RequestedIds)
			{
				if (!MatchedIds.Contains(Req))
				{
					Uncaptured.Add({Req, TEXT(""), TEXT("buildable id not found in world")});
				}
			}
		}

		// Collect lightweight foundations if requested and spatial capture is used.
		struct FLwFoundation
		{
			TSubclassOf<AFGBuildable> Class;
			TSubclassOf<UFGRecipe> Recipe;
			FTransform Transform;
		};
		TArray<FLwFoundation> LwFoundations;
		if (bIncludeFoundations && !bByIds)
		{
			if (AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World))
			{
				for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
				{
					if (!Kv.Key || !Kv.Key->GetName().Contains(TEXT("Foundation"))) continue;
					for (const FRuntimeBuildableInstanceData& D : Kv.Value)
					{
						if (!D.BuiltWithRecipe) continue;
						const FVector Loc = D.Transform.GetTranslation();
						if (FVector::DistSquared(Loc, AnchorCm) > RadiusCmSq) continue;
						bool bDuplicateActor = false;
						for (const AFGBuildable* Existing : StructuralActors)
						{
							if (FVector::DistSquared(Existing->GetActorLocation(), Loc) < 100.0)
							{
								bDuplicateActor = true;
								break;
							}
						}
						if (!bDuplicateActor) LwFoundations.Add({Kv.Key, D.BuiltWithRecipe, D.Transform});
					}
				}
			}
		}

		if (StructuralActors.IsEmpty() && LwFoundations.IsEmpty())
		{
			Result = BpError(TEXT("no capturable buildables found in selection"));
			return;
		}

		// Determine anchor when ids[] was given without an explicit anchor.
		FVector EffectiveAnchorM = AnchorM;
		if (!bHasAnchor)
		{
			EffectiveAnchorM = StructuralActors[0]->GetActorLocation() / 100.0;
		}
		const FVector EffectiveAnchorCm = EffectiveAnchorM * 100.0;

		FBlueprintDoc Doc;
		Doc.Name = Name;
		Doc.CapturedAt = FDateTime::UtcNow().ToIso8601();
		Doc.AnchorM = EffectiveAnchorM;
		Doc.bIncludeFoundations = bIncludeFoundations;
		Doc.Uncaptured = MoveTemp(Uncaptured);

		// Build piece entries for structural actors + lightweight foundations.
		struct FPieceRecord
		{
			FPieceDef Def;
			AFGBuildable* Actor = nullptr;
		};
		TArray<FPieceRecord> Records;

		const TSubclassOf<UFGItemDescriptor> ShardItem = FindShardDescriptor();
		const TSubclassOf<UFGItemDescriptor> SloopItem = FindSomersloopDescriptor();

		for (AFGBuildable* B : StructuralActors)
		{
			FPieceDef P;
			P.Kind = ClassifyBuildable(B);
			P.ClassName = B->GetClass()->GetName();
			P.OffsetM = (B->GetActorLocation() - EffectiveAnchorCm) / 100.0;
			P.YawDeg = NormalizeYawDeg(B->GetActorRotation().Yaw);
			P.bIsExtractor = B->IsA<AFGBuildableResourceExtractorBase>();

			TSubclassOf<UFGRecipe> BuildRecipe = Cast<UClass>(McpInternal::ReflectObjectField(B, TEXT("mBuiltWithRecipe")));
			FString ProductName;
			if (BuildRecipe)
			{
				const UFGRecipe* CDO = BuildRecipe.GetDefaultObject();
				if (CDO && !CDO->GetProducts().IsEmpty()) ProductName = McpInternal::ItemName(CDO->GetProducts()[0].ItemClass);
			}
			else
			{
				McpInternal::FindBuildRecipeForClass(B->GetClass(), BuildRecipe, ProductName);
			}
			if (!BuildRecipe)
			{
				Doc.Uncaptured.Add({B->GetName(), P.ClassName, TEXT("no build recipe found for this class")});
				continue;
			}
			P.RecipeName = BuildRecipe->GetName();
			P.ProductName = ProductName;

			if (AFGBuildableManufacturer* Manu = Cast<AFGBuildableManufacturer>(B))
			{
				if (UClass* Craft = Cast<UClass>(McpInternal::ReflectObjectField(Manu, TEXT("mCurrentRecipe"))))
				{
					P.CraftRecipe = Craft->GetName();
				}
			}
			if (AFGBuildableFactory* Fact = Cast<AFGBuildableFactory>(B))
			{
				const float PendingPot = McpInternal::ReflectFloatField(Fact, TEXT("mPendingPotential"), 1.0f);
				const float PendingBoost = McpInternal::ReflectFloatField(Fact, TEXT("mPendingProductionBoost"), 1.0f);
				P.ClockPercent = static_cast<double>(PendingPot) * 100.0;
				P.ProductionMultiplier = static_cast<double>(PendingBoost);
				P.bStandby = McpInternal::ReflectBoolField(Fact, TEXT("mIsProductionPaused"), false);
				if (UFGInventoryComponent* PotInv = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Fact, TEXT("mInventoryPotential"))))
				{
					if (ShardItem) P.Shards = PotInv->GetNumItems(ShardItem);
					if (SloopItem) P.Somersloops = PotInv->GetNumItems(SloopItem);
				}
			}
			if (AFGBuildableSplitterSmart* Smart = Cast<AFGBuildableSplitterSmart>(B))
			{
				const TArray<FSplitterSortRule> Rules = Smart->GetSortRules();
				P.bHasSplitterOutputs = true;
				P.SplitterOutputs.SetNum(3);
				for (const FSplitterSortRule& Rule : Rules)
				{
					if (Rule.OutputIndex >= 0 && Rule.OutputIndex < 3)
					{
						P.SplitterOutputs[Rule.OutputIndex].Add(SortRuleName(Rule.ItemClass));
					}
				}
				for (TArray<FString>& Slot : P.SplitterOutputs)
				{
					if (Slot.IsEmpty()) Slot.Add(TEXT("none"));
				}
			}

			// Capture belt ports, pipe ports, and power sockets relative to piece origin.
			TArray<UFGFactoryConnectionComponent*> BeltPorts;
			B->GetComponents<UFGFactoryConnectionComponent>(BeltPorts);
			BeltPorts.Sort([](const UFGFactoryConnectionComponent& A, const UFGFactoryConnectionComponent& C) { return A.GetName() < C.GetName(); });
			for (UFGFactoryConnectionComponent* Port : BeltPorts)
			{
				if (!IsValid(Port)) continue;
				FPortDef PD;
				PD.Name = Port->GetName();
				PD.Kind = TEXT("belt");
				PD.Dir = Port->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT ? TEXT("out") : TEXT("in");
				PD.LocalOffsetM = (Port->GetComponentLocation() - B->GetActorLocation()) / 100.0;
				P.Ports.Add(MoveTemp(PD));
			}

			TArray<UFGPipeConnectionComponent*> PipePorts;
			B->GetComponents<UFGPipeConnectionComponent>(PipePorts);
			PipePorts.Sort([](const UFGPipeConnectionComponent& A, const UFGPipeConnectionComponent& C) { return A.GetName() < C.GetName(); });
			for (UFGPipeConnectionComponent* Port : PipePorts)
			{
				if (!IsValid(Port)) continue;
				FPortDef PD;
				PD.Name = Port->GetName();
				PD.Kind = TEXT("pipe");
				const auto Type = static_cast<EPipeConnectionType>(McpInternal::ReflectByteField(Port, TEXT("mPipeConnectionType")));
				PD.Dir = Type == EPipeConnectionType::PCT_PRODUCER ? TEXT("out")
					: Type == EPipeConnectionType::PCT_CONSUMER ? TEXT("in") : TEXT("any");
				PD.LocalOffsetM = (Port->GetConnectorLocation() - B->GetActorLocation()) / 100.0;
				P.Ports.Add(MoveTemp(PD));
			}

			TArray<UFGPowerConnectionComponent*> PowerSocks;
			B->GetComponents<UFGPowerConnectionComponent>(PowerSocks);
			PowerSocks.Sort([](const UFGPowerConnectionComponent& A, const UFGPowerConnectionComponent& C) { return A.GetName() < C.GetName(); });
			for (UFGPowerConnectionComponent* Sock : PowerSocks)
			{
				if (!IsValid(Sock)) continue;
				FSocketDef SD;
				SD.Name = Sock->GetName();
				SD.LocalOffsetM = (Sock->GetComponentLocation() - B->GetActorLocation()) / 100.0;
				SD.MaxConnections = FMath::Max(1, Sock->GetMaxNumConnections());
				P.PowerSockets.Add(MoveTemp(SD));
			}

			Records.Add({MoveTemp(P), B});
		}

		for (const FLwFoundation& F : LwFoundations)
		{
			FPieceDef P;
			P.Kind = EPieceKind::Foundation;
			P.ClassName = F.Class->GetName();
			P.RecipeName = F.Recipe->GetName();
			const UFGRecipe* CDO = F.Recipe.GetDefaultObject();
			if (CDO && !CDO->GetProducts().IsEmpty()) P.ProductName = McpInternal::ItemName(CDO->GetProducts()[0].ItemClass);
			P.OffsetM = (F.Transform.GetTranslation() - EffectiveAnchorCm) / 100.0;
			P.YawDeg = NormalizeYawDeg(F.Transform.Rotator().Yaw);
			P.bLightweight = true;
			Records.Add({MoveTemp(P), nullptr});
		}

		// Sort deterministically: foundations first, then by Z, X, Y, class.
		Records.Sort([](const FPieceRecord& A, const FPieceRecord& B)
		{
			const int32 RA = PlacementOrderRank(A.Def.Kind);
			const int32 RB = PlacementOrderRank(B.Def.Kind);
			if (RA != RB) return RA < RB;
			if (!FMath::IsNearlyEqual(A.Def.OffsetM.Z, B.Def.OffsetM.Z, 0.05)) return A.Def.OffsetM.Z < B.Def.OffsetM.Z;
			if (!FMath::IsNearlyEqual(A.Def.OffsetM.X, B.Def.OffsetM.X, 0.05)) return A.Def.OffsetM.X < B.Def.OffsetM.X;
			if (!FMath::IsNearlyEqual(A.Def.OffsetM.Y, B.Def.OffsetM.Y, 0.05)) return A.Def.OffsetM.Y < B.Def.OffsetM.Y;
			return A.Def.ClassName < B.Def.ClassName;
		});

		if (Records.Num() > MaxBlueprintPieces)
		{
			TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
			Err->SetStringField(TEXT("error"), FString::Printf(
				TEXT("selection has %d pieces, exceeding max blueprint pieces (%d); narrow radius_m or pass ids[]"),
				Records.Num(), MaxBlueprintPieces));
			Err->SetNumberField(TEXT("pieceCount"), Records.Num());
			Err->SetNumberField(TEXT("maxPieces"), MaxBlueprintPieces);
			Result = {true, McpInternal::FinishJson(Err)};
			return;
		}

		TMap<AActor*, FString> ActorToPieceId;
		for (int32 i = 0; i < Records.Num(); ++i)
		{
			Records[i].Def.Id = FString::Printf(TEXT("p%d"), Doc.Pieces.Num());
			if (Records[i].Actor) ActorToPieceId.Add(Records[i].Actor, Records[i].Def.Id);
			Doc.Pieces.Add(MoveTemp(Records[i].Def));
		}

		// Capture belts & lifts whose BOTH endpoints are in the captured piece set.
		int32 LinkCount = 0;
		int32 OverflowLinks = 0;
		for (AFGBuildableConveyorBase* Belt : BeltActors)
		{
			UFGFactoryConnectionComponent* Inlet = BeltEnd(Belt, EFactoryConnectionDirection::FCD_INPUT);
			UFGFactoryConnectionComponent* Outlet = BeltEnd(Belt, EFactoryConnectionDirection::FCD_OUTPUT);
			UFGFactoryConnectionComponent* SrcPort = Inlet ? Inlet->GetConnection() : nullptr;
			UFGFactoryConnectionComponent* DstPort = Outlet ? Outlet->GetConnection() : nullptr;
			AFGBuildable* SrcOwner = SrcPort ? SrcPort->GetOuterBuildable() : nullptr;
			AFGBuildable* DstOwner = DstPort ? DstPort->GetOuterBuildable() : nullptr;
			const FString* FromId = SrcOwner ? ActorToPieceId.Find(SrcOwner) : nullptr;
			const FString* ToId = DstOwner ? ActorToPieceId.Find(DstOwner) : nullptr;
			if (!FromId || !ToId)
			{
				// Only report external links if at least one end belongs to our captured set or the belt was within radius.
				if (FromId || ToId || FVector::DistSquared(Belt->GetActorLocation(), EffectiveAnchorCm) <= RadiusCmSq)
				{
					Doc.Uncaptured.Add({Belt->GetName(), Belt->GetClass()->GetName(),
						TEXT("belt/lift connects outside captured selection or has a loose end (only piece-to-piece links are placeable)")});
				}
				continue;
			}
			if (LinkCount >= MaxBlueprintLinks)
			{
				++OverflowLinks;
				continue;
			}
			const FString Cls = Belt->GetClass()->GetName();
			const bool bLift = Cls.Contains(TEXT("Lift"));
			TSubclassOf<UFGRecipe> BeltRecipe = Cast<UClass>(McpInternal::ReflectObjectField(Belt, TEXT("mBuiltWithRecipe")));
			FString BeltProd;
			if (BeltRecipe)
			{
				const UFGRecipe* CDO = BeltRecipe.GetDefaultObject();
				if (CDO && !CDO->GetProducts().IsEmpty()) BeltProd = McpInternal::ItemName(CDO->GetProducts()[0].ItemClass);
			}
			else
			{
				McpInternal::FindBuildRecipeForClass(Belt->GetClass(), BeltRecipe, BeltProd);
			}
			double LengthCm = 0.0;
			if (const USplineComponent* Spline = bLift ? nullptr : Belt->FindComponentByClass<USplineComponent>())
				LengthCm = Spline->GetSplineLength();
			else if (Inlet && Outlet)
				LengthCm = FVector::Dist(Inlet->GetComponentLocation(), Outlet->GetComponentLocation());

			FBeltDef BD;
			BD.Id = FString::Printf(TEXT("b%d"), Doc.Belts.Num());
			BD.ClassName = Cls;
			BD.RecipeName = BeltRecipe ? BeltRecipe->GetName() : FString();
			BD.ProductName = BeltProd;
			BD.bLift = bLift;
			BD.FromPiece = *FromId;
			BD.FromPort = SrcPort->GetName();
			BD.ToPiece = *ToId;
			BD.ToPort = DstPort->GetName();
			BD.LengthM = LengthCm / 100.0;
			BD.CostMultiplier = MeasureBuiltCostMultiplier(World, Belt, BeltRecipe, LengthCm, 200.0);
			Doc.Belts.Add(MoveTemp(BD));
			++LinkCount;
		}

		// Capture pipes whose BOTH endpoints are in the captured piece set.
		for (AFGBuildablePipeline* Pipe : PipeActors)
		{
			TInlineComponentArray<UFGPipeConnectionComponent*> PComps(Pipe);
			UFGPipeConnectionComponent* Partner0 = (PComps.Num() >= 1 && IsValid(PComps[0])) ? PComps[0]->GetPipeConnection() : nullptr;
			UFGPipeConnectionComponent* Partner1 = (PComps.Num() >= 2 && IsValid(PComps[1])) ? PComps[1]->GetPipeConnection() : nullptr;
			AActor* Owner0 = Partner0 ? Partner0->GetOwner() : nullptr;
			AActor* Owner1 = Partner1 ? Partner1->GetOwner() : nullptr;
			const FString* Id0 = Owner0 ? ActorToPieceId.Find(Owner0) : nullptr;
			const FString* Id1 = Owner1 ? ActorToPieceId.Find(Owner1) : nullptr;
			if (!Id0 || !Id1)
			{
				if (Id0 || Id1 || FVector::DistSquared(Pipe->GetActorLocation(), EffectiveAnchorCm) <= RadiusCmSq)
				{
					Doc.Uncaptured.Add({Pipe->GetName(), Pipe->GetClass()->GetName(),
						TEXT("pipe connects outside captured selection or has an unconnected end")});
				}
				continue;
			}
			if (LinkCount >= MaxBlueprintLinks)
			{
				++OverflowLinks;
				continue;
			}
			// Orient from producer -> consumer (or keep 0 -> 1 for bidirectional ports).
			const auto Type0 = static_cast<EPipeConnectionType>(McpInternal::ReflectByteField(Partner0, TEXT("mPipeConnectionType")));
			const auto Type1 = static_cast<EPipeConnectionType>(McpInternal::ReflectByteField(Partner1, TEXT("mPipeConnectionType")));
			const bool bSwap = (Type0 == EPipeConnectionType::PCT_CONSUMER) || (Type1 == EPipeConnectionType::PCT_PRODUCER);
			UFGPipeConnectionComponent* FromP = bSwap ? Partner1 : Partner0;
			UFGPipeConnectionComponent* ToP = bSwap ? Partner0 : Partner1;
			const FString& FromId = bSwap ? *Id1 : *Id0;
			const FString& ToId = bSwap ? *Id0 : *Id1;

			TSubclassOf<UFGRecipe> PipeRecipe = Cast<UClass>(McpInternal::ReflectObjectField(Pipe, TEXT("mBuiltWithRecipe")));
			FString PipeProd;
			if (PipeRecipe)
			{
				const UFGRecipe* CDO = PipeRecipe.GetDefaultObject();
				if (CDO && !CDO->GetProducts().IsEmpty()) PipeProd = McpInternal::ItemName(CDO->GetProducts()[0].ItemClass);
			}
			else
			{
				McpInternal::FindBuildRecipeForClass(Pipe->GetClass(), PipeRecipe, PipeProd);
			}
			double LengthCm = FVector::Dist(FromP->GetConnectorLocation(), ToP->GetConnectorLocation());
			if (const USplineComponent* Spline = Pipe->FindComponentByClass<USplineComponent>())
			{
				LengthCm = FMath::Max(LengthCm, static_cast<double>(Spline->GetSplineLength()));
			}

			FPipeDef PD;
			PD.Id = FString::Printf(TEXT("pipe%d"), Doc.Pipes.Num());
			PD.ClassName = Pipe->GetClass()->GetName();
			PD.RecipeName = PipeRecipe ? PipeRecipe->GetName() : FString();
			PD.ProductName = PipeProd;
			PD.FromPiece = FromId;
			PD.FromPort = FromP->GetName();
			PD.ToPiece = ToId;
			PD.ToPort = ToP->GetName();
			PD.LengthM = LengthCm / 100.0;
			PD.CostMultiplier = MeasureBuiltCostMultiplier(World, Pipe, PipeRecipe, LengthCm, 200.0);
			Doc.Pipes.Add(MoveTemp(PD));
			++LinkCount;
		}

		// Capture wires whose BOTH endpoints are in the captured piece set.
		for (AFGBuildableWire* Wire : WireActors)
		{
			UFGCircuitConnectionComponent* C0 = Wire->GetConnection(0);
			UFGCircuitConnectionComponent* C1 = Wire->GetConnection(1);
			AActor* A0 = C0 ? C0->GetOwner() : nullptr;
			AActor* A1 = C1 ? C1->GetOwner() : nullptr;
			const FString* Id0 = A0 ? ActorToPieceId.Find(A0) : nullptr;
			const FString* Id1 = A1 ? ActorToPieceId.Find(A1) : nullptr;
			if (!Id0 || !Id1)
			{
				if (Id0 || Id1)
				{
					Doc.Uncaptured.Add({Wire->GetName(), Wire->GetClass()->GetName(),
						TEXT("wire connects outside captured selection; connect placed copy to your power grid separately")});
				}
				continue;
			}
			if (LinkCount >= MaxBlueprintLinks)
			{
				++OverflowLinks;
				continue;
			}
			TSubclassOf<UFGRecipe> WireRecipe = Cast<UClass>(McpInternal::ReflectObjectField(Wire, TEXT("mBuiltWithRecipe")));
			const double LengthCm = FVector::Dist(C0->GetComponentLocation(), C1->GetComponentLocation());
			FWireDef WD;
			WD.Id = FString::Printf(TEXT("w%d"), Doc.Wires.Num());
			WD.ClassName = Wire->GetClass()->GetName();
			WD.RecipeName = WireRecipe ? WireRecipe->GetName() : TEXT("Recipe_PowerLine_C");
			WD.FromPiece = *Id0;
			WD.FromSocket = C0->GetName();
			WD.ToPiece = *Id1;
			WD.ToSocket = C1->GetName();
			WD.LengthM = LengthCm / 100.0;
			Doc.Wires.Add(MoveTemp(WD));
			++LinkCount;
		}

		if (OverflowLinks > 0)
		{
			TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
			Err->SetStringField(TEXT("error"), FString::Printf(
				TEXT("selection has %d internal links, exceeding max blueprint links (%d); narrow radius_m or pass ids[]"),
				LinkCount + OverflowLinks, MaxBlueprintLinks));
			Err->SetNumberField(TEXT("linkCount"), LinkCount + OverflowLinks);
			Err->SetNumberField(TEXT("maxLinks"), MaxBlueprintLinks);
			Result = {true, McpInternal::FinishJson(Err)};
			return;
		}

		// Persist to Saved/SatisfactoryMCP/Blueprints/<name>.json.
		const TSharedRef<FJsonObject> DocJson = BlueprintToJson(Doc);
		IFileManager::Get().MakeDirectory(*BlueprintDirectory(), true);
		FString PrettyJson;
		auto Writer = TJsonWriterFactory<TCHAR, TPrettyJsonPrintPolicy<TCHAR>>::Create(&PrettyJson);
		FJsonSerializer::Serialize(DocJson, Writer);
		if (!FFileHelper::SaveStringToFile(PrettyJson, *SavePath, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
		{
			Result = BpError(FString::Printf(TEXT("failed to save blueprint file: %s"), *SavePath));
			return;
		}

		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("saved"), true);
		Reply->SetStringField(TEXT("name"), Doc.Name);
		Reply->SetStringField(TEXT("savedPath"), SavePath);
		Reply->SetNumberField(TEXT("pieceCount"), Doc.Pieces.Num());
		Reply->SetNumberField(TEXT("beltCount"), Doc.Belts.Num());
		Reply->SetNumberField(TEXT("pipeCount"), Doc.Pipes.Num());
		Reply->SetNumberField(TEXT("wireCount"), Doc.Wires.Num());
		Reply->SetNumberField(TEXT("uncapturedCount"), Doc.Uncaptured.Num());
		Reply->SetObjectField(TEXT("blueprint"), DocJson);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolBlueprintList(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpBlueprints;
	int32 Limit = 100;
	Args->TryGetNumberField(TEXT("limit"), Limit);
	Limit = FMath::Clamp(Limit, 1, 500);

	const FString Dir = BlueprintDirectory();
	TArray<FString> Files;
	IFileManager::Get().FindFiles(Files, *(Dir / TEXT("*.json")), true, false);
	Files.Sort();

	TArray<TSharedPtr<FJsonValue>> Items;
	for (const FString& File : Files)
	{
		if (Items.Num() >= Limit) break;
		const FString FullPath = Dir / File;
		FString Text;
		if (!FFileHelper::LoadFileToString(Text, *FullPath)) continue;
		TSharedPtr<FJsonObject> Parsed;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Parsed) || !Parsed.IsValid()) continue;

		TSharedRef<FJsonObject> Row = MakeShared<FJsonObject>();
		FString Name = FPaths::GetBaseFilename(File);
		Parsed->TryGetStringField(TEXT("name"), Name);
		Row->SetStringField(TEXT("name"), Name);
		FString CapturedAt;
		if (Parsed->TryGetStringField(TEXT("capturedAt"), CapturedAt)) Row->SetStringField(TEXT("capturedAt"), CapturedAt);
		bool bInclFound = false;
		Parsed->TryGetBoolField(TEXT("includeFoundations"), bInclFound);
		Row->SetBoolField(TEXT("includeFoundations"), bInclFound);
		const auto ArrLen = [&Parsed](const TCHAR* Key) -> int32
		{
			const TArray<TSharedPtr<FJsonValue>>* Arr = nullptr;
			return Parsed->TryGetArrayField(Key, Arr) && Arr ? Arr->Num() : 0;
		};
		Row->SetNumberField(TEXT("pieceCount"), ArrLen(TEXT("pieces")));
		Row->SetNumberField(TEXT("beltCount"), ArrLen(TEXT("belts")));
		Row->SetNumberField(TEXT("pipeCount"), ArrLen(TEXT("pipes")));
		Row->SetNumberField(TEXT("wireCount"), ArrLen(TEXT("wires")));
		Row->SetNumberField(TEXT("uncapturedCount"), ArrLen(TEXT("uncaptured")));
		Row->SetNumberField(TEXT("sizeBytes"), static_cast<double>(IFileManager::Get().FileSize(*FullPath)));
		Items.Add(MakeShared<FJsonValueObject>(Row));
	}

	TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
	Reply->SetNumberField(TEXT("count"), Items.Num());
	Reply->SetStringField(TEXT("directory"), Dir);
	Reply->SetArrayField(TEXT("blueprints"), Items);
	return {false, McpInternal::FinishJson(Reply)};
}

FMcpToolResult ToolBlueprintGet(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpBlueprints;
	FString Name;
	if (!Args->TryGetStringField(TEXT("name"), Name) || !IsValidName(Name))
	{
		return BpError(TEXT("valid blueprint name required"));
	}
	const FString Path = BlueprintFilePath(Name);
	FString Text;
	if (!FFileHelper::LoadFileToString(Text, *Path))
	{
		return BpError(FString::Printf(TEXT("blueprint '%s' not found"), *Name));
	}
	TSharedPtr<FJsonObject> Parsed;
	if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(Text), Parsed) || !Parsed.IsValid())
	{
		return BpError(FString::Printf(TEXT("blueprint '%s' contains invalid JSON"), *Name));
	}
	TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
	Reply->SetStringField(TEXT("name"), Name);
	Reply->SetStringField(TEXT("savedPath"), Path);
	Reply->SetObjectField(TEXT("blueprint"), Parsed);
	return {false, McpInternal::FinishJson(Reply)};
}

FMcpToolResult ToolBlueprintPreview(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpBlueprints;
	FBlueprintDoc Doc;
	FString Err;
	if (!LoadBlueprintFromArgs(Args, Doc, Err)) return BpError(Err);

	FVector AnchorM = FVector::ZeroVector;
	if (!ReadAnchorM(Args, AnchorM)) return BpError(TEXT("anchor {x,y,z} or x,y,z (meters) required"));

	double YawDeg = 0.0;
	Args->TryGetNumberField(TEXT("yaw"), YawDeg);
	int32 QuarterTurns = 0;
	if (!ParseQuarterTurnYaw(YawDeg, QuarterTurns))
	{
		return BpError(TEXT("yaw must be a multiple of 90 degrees (0, 90, 180, 270)"));
	}

	int32 RepeatCount = 1;
	FVector StepM = FVector::ZeroVector;
	if (!ReadRepeat(Args, Doc.Pieces.Num(), RepeatCount, StepM, Err)) return BpError(Err);

	bool bForceFlatZ = false;
	Args->TryGetBoolField(TEXT("flat_z"), bForceFlatZ);

	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args)) return BpError(TEXT("invalid charge_from or storage coordinates"));

	FMcpToolResult Result = BpError(TEXT("no active game world"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		if (!Wallet.Resolve(World))
		{
			Result = BpError(TEXT("selected payment wallet unavailable"));
			return;
		}
		FPreviewState State;
		RunPreviewOnGameThread(World, Doc, AnchorM, QuarterTurns, RepeatCount, StepM, bForceFlatZ, Args, Wallet, State);
		Result = {false, McpInternal::FinishJson(State.ReplyJson.ToSharedRef())};
	});
	return Result;
}

FMcpToolResult ToolBlueprintPlace(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpBlueprints;
	FBlueprintDoc Doc;
	FString Err;
	if (!LoadBlueprintFromArgs(Args, Doc, Err)) return BpError(Err);

	FVector AnchorM = FVector::ZeroVector;
	if (!ReadAnchorM(Args, AnchorM)) return BpError(TEXT("anchor {x,y,z} or x,y,z (meters) required"));

	double YawDeg = 0.0;
	Args->TryGetNumberField(TEXT("yaw"), YawDeg);
	int32 QuarterTurns = 0;
	if (!ParseQuarterTurnYaw(YawDeg, QuarterTurns))
	{
		return BpError(TEXT("yaw must be a multiple of 90 degrees (0, 90, 180, 270)"));
	}

	int32 RepeatCount = 1;
	FVector StepM = FVector::ZeroVector;
	if (!ReadRepeat(Args, Doc.Pieces.Num(), RepeatCount, StepM, Err)) return BpError(Err);

	bool bForceFlatZ = false;
	Args->TryGetBoolField(TEXT("flat_z"), bForceFlatZ);

	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args)) return BpError(TEXT("invalid charge_from or storage coordinates"));

	FMcpToolResult Result = BpError(TEXT("no active game world"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		if (!Wallet.Resolve(World))
		{
			Result = BpError(TEXT("selected payment wallet unavailable"));
			return;
		}

		// Step 1: Full dry-run preview. Nothing may be placed or charged unless every check passes.
		FPreviewState Preview;
		RunPreviewOnGameThread(World, Doc, AnchorM, QuarterTurns, RepeatCount, StepM, bForceFlatZ, Args, Wallet, Preview);
		if (!Preview.bPass)
		{
			TSharedRef<FJsonObject> Fail = MakeShared<FJsonObject>();
			Fail->SetBoolField(TEXT("placed"), false);
			Fail->SetStringField(TEXT("error"), TEXT("blueprint preview failed; nothing was placed or charged"));
			Fail->SetObjectField(TEXT("preview"), Preview.ReplyJson);
			Fail->SetArrayField(TEXT("charged"), TArray<TSharedPtr<FJsonValue>>());
			Result = {true, McpInternal::FinishJson(Fail)};
			return;
		}

		const TSharedRef<FJsonObject> WalletFields = CopyWalletFields(Args, Wallet);
		const TSubclassOf<UFGItemDescriptor> ShardItem = FindShardDescriptor();
		const TSubclassOf<UFGItemDescriptor> SloopItem = FindSomersloopDescriptor();

		TArray<const FPieceDef*> OrderedPieces;
		for (const FPieceDef& P : Doc.Pieces) OrderedPieces.Add(&P);
		OrderedPieces.Sort([](const FPieceDef& A, const FPieceDef& B)
		{
			const int32 RA = PlacementOrderRank(A.Kind);
			const int32 RB = PlacementOrderRank(B.Kind);
			if (RA != RB) return RA < RB;
			if (!FMath::IsNearlyEqual(A.OffsetM.Z, B.OffsetM.Z, 0.01)) return A.OffsetM.Z < B.OffsetM.Z;
			return A.Id < B.Id;
		});

		TArray<TWeakObjectPtr<AActor>> PlacedActors;
		TArray<FLightweightBuildableInstanceRef> PlacedLightweights;
		struct FInstalledPotential
		{
			TWeakObjectPtr<AFGBuildableFactory> Factory;
			TSubclassOf<UFGItemDescriptor> Item;
			int32 Count = 0;
		};
		TArray<FInstalledPotential> InstalledPotentials;
		TArray<FItemAmount> ChargedTotal;

		bool bFailed = false;
		FString FailStep;
		FString FailReason;
		TArray<TSharedPtr<FJsonValue>> CopiesOut;
		int32 TotalPiecesPlaced = 0, TotalBeltsPlaced = 0, TotalPipesPlaced = 0, TotalWiresPlaced = 0;

		for (int32 CopyIdx = 0; CopyIdx < RepeatCount && !bFailed; ++CopyIdx)
		{
			double OriginX = 0.0, OriginY = 0.0, OriginZ = 0.0;
			CopyOrigin(AnchorM.X, AnchorM.Y, AnchorM.Z, CopyIdx, StepM.X, StepM.Y, StepM.Z, OriginX, OriginY, OriginZ);
			const FVector OriginM(OriginX, OriginY, OriginZ);

			TMap<FString, AActor*> PieceActors;
			TArray<TSharedPtr<FJsonValue>> PieceResults;
			TArray<TSharedPtr<FJsonValue>> ConnResults;

			// Phase A & B: Place foundations first, then machines, splitters, poles, other.
			for (const FPieceDef* PPtr : OrderedPieces)
			{
				const FPieceDef& P = *PPtr;
				const FVector TargetM = OriginM + RotateOffsetM(P.OffsetM, QuarterTurns);
				const double TargetYaw = RotateYawDeg(P.YawDeg, QuarterTurns);
				const bool bIsFoundation = P.Kind == EPieceKind::Foundation;
				const FString Query = !P.RecipeName.IsEmpty() ? P.RecipeName : (!P.ProductName.IsEmpty() ? P.ProductName : P.ClassName);

				// Snapshot existing lightweight instance counts before placing a foundation so we can track it for rollback.
				TMap<TSubclassOf<AFGBuildable>, int32> LwCountsBefore;
				AFGLightweightBuildableSubsystem* LW = bIsFoundation ? AFGLightweightBuildableSubsystem::Get(World) : nullptr;
				if (LW)
				{
					for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
					{
						LwCountsBefore.Add(Kv.Key, Kv.Value.Num());
					}
				}

				TSharedRef<FJsonObject> BuildArgs = MakeShared<FJsonObject>();
				BuildArgs->Values = WalletFields->Values;
				BuildArgs->SetStringField(TEXT("query"), Query);
				BuildArgs->SetNumberField(TEXT("x"), TargetM.X);
				BuildArgs->SetNumberField(TEXT("y"), TargetM.Y);
				BuildArgs->SetNumberField(TEXT("z"), TargetM.Z);
				BuildArgs->SetNumberField(TEXT("yaw"), TargetYaw);
				if (bIsFoundation || bForceFlatZ)
				{
					BuildArgs->SetNumberField(TEXT("flat_z"), TargetM.Z);
				}

				McpInternal::FBuildOutcome Outcome;
				const FMcpToolResult BuildRes = McpInternal::BuildPieceInternal(BuildArgs, &Outcome, 1000.0);
				if (!Outcome.bBuilt)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d piece %s (%s)"), CopyIdx, *P.Id, *P.ClassName);
					FailReason = BuildRes.Text;
					break;
				}
				ChargedTotal.Append(Outcome.Cost);
				++TotalPiecesPlaced;

				if (IsValid(Outcome.BuiltActor))
				{
					PlacedActors.Add(Outcome.BuiltActor);
					PieceActors.Add(P.Id, Outcome.BuiltActor);
				}
				else if (LW)
				{
					// Locate newly added lightweight foundation instance for rollback tracking.
					bool bFoundNew = false;
					for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
					{
						const int32 PrevNum = LwCountsBefore.FindRef(Kv.Key);
						for (int32 Idx = PrevNum; Idx < Kv.Value.Num(); ++Idx)
						{
							if (Kv.Value[Idx].BuiltWithRecipe
								&& FVector::DistSquared(Kv.Value[Idx].Transform.GetTranslation(), Outcome.Location) < 2500.0)
							{
								FLightweightBuildableInstanceRef Ref;
								Ref.Initialize(LW, Kv.Key, Idx);
								PlacedLightweights.Add(Ref);
								bFoundNew = true;
								break;
							}
						}
						if (bFoundNew) break;
					}
				}

				TSharedRef<FJsonObject> PRow = MakeShared<FJsonObject>();
				PRow->SetStringField(TEXT("id"), P.Id);
				PRow->SetStringField(TEXT("class"), IsValid(Outcome.BuiltActor) ? Outcome.BuiltActor->GetClass()->GetName() : P.ClassName);
				if (IsValid(Outcome.BuiltActor)) PRow->SetStringField(TEXT("actor"), Outcome.BuiltActor->GetName());
				else PRow->SetBoolField(TEXT("lightweight"), true);
				PRow->SetObjectField(TEXT("at"), PointObj(Outcome.Location / 100.0));
				PRow->SetNumberField(TEXT("yaw"), Round2(Outcome.Rotation.Yaw));
				PieceResults.Add(MakeShared<FJsonValueObject>(PRow));
			}
			if (bFailed) break;

			// Phase C: Configure recipes, smart splitter rules, shards/somersloops, clocks, boost, standby.
			for (const FPieceDef* PPtr : OrderedPieces)
			{
				const FPieceDef& P = *PPtr;
				AActor* Actor = PieceActors.FindRef(P.Id);
				if (!IsValid(Actor)) continue;
				const FVector LocM = Actor->GetActorLocation() / 100.0;

				if (!P.CraftRecipe.IsEmpty())
				{
					TSharedRef<FJsonObject> SetArgs = MakeShared<FJsonObject>();
					SetArgs->SetNumberField(TEXT("x"), LocM.X);
					SetArgs->SetNumberField(TEXT("y"), LocM.Y);
					SetArgs->SetNumberField(TEXT("z"), LocM.Z);
					SetArgs->SetNumberField(TEXT("radius_m"), 1.0);
					SetArgs->SetStringField(TEXT("recipe"), P.CraftRecipe);
					const FMcpToolResult Res = McpInternal::SetRecipeInternal(SetArgs);
					if (Res.bIsError || !Res.Text.Contains(TEXT("\"recipeSet\":true")))
					{
						bFailed = true;
						FailStep = FString::Printf(TEXT("copy %d set_recipe %s"), CopyIdx, *P.Id);
						FailReason = Res.Text;
						break;
					}
				}

				if (P.bHasSplitterOutputs && P.SplitterOutputs.Num() == 3 && Actor->IsA<AFGBuildableSplitterSmart>())
				{
					TSharedRef<FJsonObject> SplitArgs = MakeShared<FJsonObject>();
					SplitArgs->SetNumberField(TEXT("x"), LocM.X);
					SplitArgs->SetNumberField(TEXT("y"), LocM.Y);
					SplitArgs->SetNumberField(TEXT("z"), LocM.Z);
					SplitArgs->SetNumberField(TEXT("radius_m"), 1.0);
					TArray<TSharedPtr<FJsonValue>> Outs;
					for (const TArray<FString>& Slot : P.SplitterOutputs)
					{
						if (Slot.Num() == 1) Outs.Add(MakeShared<FJsonValueString>(Slot[0]));
						else
						{
							TArray<TSharedPtr<FJsonValue>> Items;
							for (const FString& Item : Slot) Items.Add(MakeShared<FJsonValueString>(Item));
							Outs.Add(MakeShared<FJsonValueArray>(Items));
						}
					}
					SplitArgs->SetArrayField(TEXT("outputs"), Outs);
					const FMcpToolResult Res = ToolConfigureSmartSplitter(SplitArgs);
					if (Res.bIsError || !Res.Text.Contains(TEXT("\"applied\":true")))
					{
						bFailed = true;
						FailStep = FString::Printf(TEXT("copy %d configure_smart_splitter %s"), CopyIdx, *P.Id);
						FailReason = Res.Text;
						break;
					}
				}

				// Insert shards / somersloops before configuring clock / production multiplier.
				if (AFGBuildableFactory* Factory = Cast<AFGBuildableFactory>(Actor))
				{
					auto InstallPotential = [&](TSubclassOf<UFGItemDescriptor> Item, int32 Count, const TCHAR* Label) -> bool
					{
						if (Count <= 0) return true;
						UFGInventoryComponent* PotInv = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Factory, TEXT("mInventoryPotential")));
						if (!Item || !PotInv || !PotInv->IsItemAllowed(Item))
						{
							FailStep = FString::Printf(TEXT("copy %d install %s on %s"), CopyIdx, Label, *P.Id);
							FailReason = TEXT("machine shard/somersloop slot rejected item or unlocking research is missing");
							return false;
						}
						int32 Moved = 0;
						const TArray<FItemAmount> Need = {FItemAmount(Item, Count)};
						const bool bWalletOk = McpInternal::WithWalletInventory(World, Wallet, Need, [&](UFGInventoryComponent* SrcInv)
						{
							Moved = McpFactory::MoveActualStacks(SrcInv, PotInv, Item, Count);
						}, nullptr);
						if (!bWalletOk || Moved != Count)
						{
							if (Moved > 0) InstalledPotentials.Add({Factory, Item, Moved});
							FailStep = FString::Printf(TEXT("copy %d install %s on %s"), CopyIdx, Label, *P.Id);
							FailReason = FString::Printf(TEXT("installed %d of %d %s"), Moved, Count, Label);
							return false;
						}
						InstalledPotentials.Add({Factory, Item, Moved});
						ChargedTotal.Emplace(Item, Moved);
						return true;
					};

					if (!InstallPotential(ShardItem, P.Shards, TEXT("Power Shard"))
						|| !InstallPotential(SloopItem, P.Somersloops, TEXT("Somersloop")))
					{
						bFailed = true;
						break;
					}

					const bool bSetClock = !FMath::IsNearlyEqual(P.ClockPercent, 100.0, 0.01);
					const bool bSetBoost = !FMath::IsNearlyEqual(P.ProductionMultiplier, 1.0, 0.001);
					if (bSetClock || bSetBoost || P.bStandby)
					{
						TSharedRef<FJsonObject> CfgArgs = MakeShared<FJsonObject>();
						CfgArgs->SetNumberField(TEXT("x"), LocM.X);
						CfgArgs->SetNumberField(TEXT("y"), LocM.Y);
						CfgArgs->SetNumberField(TEXT("z"), LocM.Z);
						CfgArgs->SetNumberField(TEXT("radius_m"), 1.0);
						if (bSetClock) CfgArgs->SetNumberField(TEXT("clock_percent"), P.ClockPercent);
						if (bSetBoost) CfgArgs->SetNumberField(TEXT("production_multiplier"), P.ProductionMultiplier);
						if (P.bStandby) CfgArgs->SetBoolField(TEXT("standby"), true);
						const FMcpToolResult Res = ToolConfigureMachine(CfgArgs);
						if (Res.bIsError || !Res.Text.Contains(TEXT("\"applied\":true")))
						{
							bFailed = true;
							FailStep = FString::Printf(TEXT("copy %d configure_machine %s"), CopyIdx, *P.Id);
							FailReason = Res.Text;
							break;
						}
					}
				}
			}
			if (bFailed) break;

			// Phase D: Place belts & lifts using exact live port coordinates of newly placed actors.
			for (const FBeltDef& B : Doc.Belts)
			{
				AActor* FromActor = PieceActors.FindRef(B.FromPiece);
				AActor* ToActor = PieceActors.FindRef(B.ToPiece);
				UFGFactoryConnectionComponent* FromPort = FindBeltPortByName(FromActor, B.FromPort, EFactoryConnectionDirection::FCD_OUTPUT);
				UFGFactoryConnectionComponent* ToPort = FindBeltPortByName(ToActor, B.ToPort, EFactoryConnectionDirection::FCD_INPUT);
				if (!FromPort || !ToPort)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d belt %s"), CopyIdx, *B.Id);
					FailReason = TEXT("could not resolve output/input conveyor ports on placed pieces");
					break;
				}
				const FVector FromM = FromPort->GetComponentLocation() / 100.0;
				const FVector ToM = ToPort->GetComponentLocation() / 100.0;
				const FString BeltQuery = !B.RecipeName.IsEmpty() ? B.RecipeName : (!B.ProductName.IsEmpty() ? B.ProductName : TEXT("Conveyor Belt Mk.1"));

				TSharedRef<FJsonObject> BeltArgs = MakeShared<FJsonObject>();
				BeltArgs->Values = WalletFields->Values;
				BeltArgs->SetStringField(TEXT("query"), BeltQuery);
				BeltArgs->SetNumberField(TEXT("from_x"), FromM.X);
				BeltArgs->SetNumberField(TEXT("from_y"), FromM.Y);
				BeltArgs->SetNumberField(TEXT("from_z"), FromM.Z);
				BeltArgs->SetNumberField(TEXT("to_x"), ToM.X);
				BeltArgs->SetNumberField(TEXT("to_y"), ToM.Y);
				BeltArgs->SetNumberField(TEXT("to_z"), ToM.Z);
				BeltArgs->SetNumberField(TEXT("radius_m"), 0.4);

				TArray<FItemAmount> BeltCost;
				const FMcpToolResult Res = McpInternal::BuildBeltInternal(BeltArgs, &BeltCost);
				AFGBuildable* PlacedBelt = (FromPort->IsConnected() && FromPort->GetConnection())
					? FromPort->GetConnection()->GetOuterBuildable() : nullptr;
				AFGBuildable* PlacedBeltTo = (ToPort->IsConnected() && ToPort->GetConnection())
					? ToPort->GetConnection()->GetOuterBuildable() : nullptr;
				if (IsValid(PlacedBelt)) PlacedActors.Add(PlacedBelt);
				if (Res.bIsError || !Res.Text.Contains(TEXT("\"built\"")) || !IsValid(PlacedBelt) || PlacedBelt != PlacedBeltTo)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d belt %s (%s->%s)"), CopyIdx, *B.Id, *B.FromPiece, *B.ToPiece);
					FailReason = Res.Text;
					break;
				}
				ChargedTotal.Append(BeltCost);
				++TotalBeltsPlaced;

				TSharedRef<FJsonObject> CRow = MakeShared<FJsonObject>();
				CRow->SetStringField(TEXT("id"), B.Id);
				CRow->SetStringField(TEXT("type"), B.bLift ? TEXT("lift") : TEXT("belt"));
				CRow->SetStringField(TEXT("actor"), PlacedBelt->GetName());
				CRow->SetBoolField(TEXT("connected"), true);
				ConnResults.Add(MakeShared<FJsonValueObject>(CRow));
			}
			if (bFailed) break;

			// Phase E: Place pipes using exact live pipe port coordinates.
			for (const FPipeDef& Pipe : Doc.Pipes)
			{
				AActor* FromActor = PieceActors.FindRef(Pipe.FromPiece);
				AActor* ToActor = PieceActors.FindRef(Pipe.ToPiece);
				UFGPipeConnectionComponent* FromPort = FindPipePortByName(FromActor, Pipe.FromPort);
				UFGPipeConnectionComponent* ToPort = FindPipePortByName(ToActor, Pipe.ToPort);
				if (!FromPort || !ToPort)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d pipe %s"), CopyIdx, *Pipe.Id);
					FailReason = TEXT("could not resolve fluid ports on placed pieces");
					break;
				}
				const FVector FromM = FromPort->GetConnectorLocation() / 100.0;
				const FVector ToM = ToPort->GetConnectorLocation() / 100.0;
				const FString PipeQuery = !Pipe.RecipeName.IsEmpty() ? Pipe.RecipeName : (!Pipe.ProductName.IsEmpty() ? Pipe.ProductName : TEXT("Pipeline Mk.1"));

				TSharedRef<FJsonObject> PipeArgs = MakeShared<FJsonObject>();
				PipeArgs->Values = WalletFields->Values;
				PipeArgs->SetStringField(TEXT("query"), PipeQuery);
				PipeArgs->SetNumberField(TEXT("from_x"), FromM.X);
				PipeArgs->SetNumberField(TEXT("from_y"), FromM.Y);
				PipeArgs->SetNumberField(TEXT("from_z"), FromM.Z);
				PipeArgs->SetNumberField(TEXT("to_x"), ToM.X);
				PipeArgs->SetNumberField(TEXT("to_y"), ToM.Y);
				PipeArgs->SetNumberField(TEXT("to_z"), ToM.Z);
				PipeArgs->SetNumberField(TEXT("radius_m"), 0.4);

				TArray<FItemAmount> PipeCost;
				const FMcpToolResult Res = McpInternal::BuildPipeInternal(PipeArgs, &PipeCost);
				AActor* PlacedPipe = (FromPort->IsConnected() && FromPort->GetPipeConnection())
					? FromPort->GetPipeConnection()->GetOwner() : nullptr;
				AActor* PlacedPipeTo = (ToPort->IsConnected() && ToPort->GetPipeConnection())
					? ToPort->GetPipeConnection()->GetOwner() : nullptr;
				if (IsValid(PlacedPipe)) PlacedActors.Add(PlacedPipe);
				if (Res.bIsError || !Res.Text.Contains(TEXT("\"built\"")) || !IsValid(PlacedPipe) || PlacedPipe != PlacedPipeTo)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d pipe %s (%s->%s)"), CopyIdx, *Pipe.Id, *Pipe.FromPiece, *Pipe.ToPiece);
					FailReason = Res.Text;
					break;
				}
				ChargedTotal.Append(PipeCost);
				++TotalPipesPlaced;

				TSharedRef<FJsonObject> CRow = MakeShared<FJsonObject>();
				CRow->SetStringField(TEXT("id"), Pipe.Id);
				CRow->SetStringField(TEXT("type"), TEXT("pipe"));
				CRow->SetStringField(TEXT("actor"), PlacedPipe->GetName());
				CRow->SetBoolField(TEXT("connected"), true);
				ConnResults.Add(MakeShared<FJsonValueObject>(CRow));
			}
			if (bFailed) break;

			// Phase F: Place wires using exact live power socket coordinates and paid wallet.
			for (const FWireDef& W : Doc.Wires)
			{
				AActor* FromActor = PieceActors.FindRef(W.FromPiece);
				AActor* ToActor = PieceActors.FindRef(W.ToPiece);
				UFGPowerConnectionComponent* SockA = FindPowerSocketByName(FromActor, W.FromSocket);
				UFGPowerConnectionComponent* SockB = FindPowerSocketByName(ToActor, W.ToSocket);
				if (!SockA || !SockB)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d wire %s"), CopyIdx, *W.Id);
					FailReason = TEXT("could not resolve power sockets on placed pieces");
					break;
				}
				const FVector AM = SockA->GetComponentLocation() / 100.0;
				const FVector BM = SockB->GetComponentLocation() / 100.0;

				TSharedRef<FJsonObject> WireArgs = MakeShared<FJsonObject>();
				WireArgs->Values = WalletFields->Values;
				WireArgs->SetNumberField(TEXT("x1"), AM.X);
				WireArgs->SetNumberField(TEXT("y1"), AM.Y);
				WireArgs->SetNumberField(TEXT("z1"), AM.Z);
				WireArgs->SetNumberField(TEXT("x2"), BM.X);
				WireArgs->SetNumberField(TEXT("y2"), BM.Y);
				WireArgs->SetNumberField(TEXT("z2"), BM.Z);
				WireArgs->SetNumberField(TEXT("r1"), 0.4);
				WireArgs->SetNumberField(TEXT("r2"), 0.4);

				TArray<FItemAmount> WireCost;
				const FMcpToolResult Res = McpInternal::WireInternal(WireArgs, &WireCost);
				if (Res.bIsError)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d wire %s (%s->%s)"), CopyIdx, *W.Id, *W.FromPiece, *W.ToPiece);
					FailReason = Res.Text;
					break;
				}
				AFGBuildableWire* PlacedWire = nullptr;
				for (TActorIterator<AFGBuildableWire> It(World); It; ++It)
				{
					if (!IsValid(*It)) continue;
					UFGCircuitConnectionComponent* C0 = It->GetConnection(0);
					UFGCircuitConnectionComponent* C1 = It->GetConnection(1);
					if ((C0 == SockA && C1 == SockB) || (C0 == SockB && C1 == SockA))
					{
						PlacedWire = *It;
						break;
					}
				}
				if (IsValid(PlacedWire)) PlacedActors.Add(PlacedWire);
				UObject* CircA = PowerCircuitOf(SockA);
				UObject* CircB = PowerCircuitOf(SockB);
				if (!CircA || CircA != CircB)
				{
					bFailed = true;
					FailStep = FString::Printf(TEXT("copy %d wire %s"), CopyIdx, *W.Id);
					FailReason = TEXT("wire verification failed: sockets are not on the same circuit");
					break;
				}
				ChargedTotal.Append(WireCost);
				++TotalWiresPlaced;

				TSharedRef<FJsonObject> CRow = MakeShared<FJsonObject>();
				CRow->SetStringField(TEXT("id"), W.Id);
				CRow->SetStringField(TEXT("type"), TEXT("wire"));
				if (IsValid(PlacedWire)) CRow->SetStringField(TEXT("actor"), PlacedWire->GetName());
				CRow->SetBoolField(TEXT("connected"), true);
				ConnResults.Add(MakeShared<FJsonValueObject>(CRow));
			}

			if (!bFailed)
			{
				TSharedRef<FJsonObject> CopyOut = MakeShared<FJsonObject>();
				CopyOut->SetNumberField(TEXT("copyIndex"), CopyIdx);
				CopyOut->SetObjectField(TEXT("origin"), PointObj(OriginM));
				CopyOut->SetArrayField(TEXT("pieces"), PieceResults);
				CopyOut->SetArrayField(TEXT("connections"), ConnResults);
				CopiesOut.Add(MakeShared<FJsonValueObject>(CopyOut));
			}
		}

		// Rollback on mid-way failure: return installed shards/somersloops, then dismantle every placed actor and foundation in reverse order.
		if (bFailed)
		{
			TArray<FInventoryStack> RefundedStacks;
			TArray<FInventoryStack> OverflowStacks;
			TArray<TSharedPtr<FJsonValue>> Leftover;
			int32 DismantledCount = 0;

			for (int32 i = InstalledPotentials.Num() - 1; i >= 0; --i)
			{
				const FInstalledPotential& Inst = InstalledPotentials[i];
				if (!Inst.Factory.IsValid() || !Inst.Item || Inst.Count <= 0) continue;
				if (UFGInventoryComponent* PotInv = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Inst.Factory.Get(), TEXT("mInventoryPotential"))))
				{
					const int32 Have = FMath::Min(Inst.Count, PotInv->GetNumItems(Inst.Item));
					if (Have > 0)
					{
						PotInv->Remove(Inst.Item, Have);
						const int32 Credited = Wallet.Credit(FInventoryStack(Have, Inst.Item));
						if (Credited > 0) RefundedStacks.Add(FInventoryStack(Credited, Inst.Item));
						if (Credited < Have)
						{
							AFGCrate* Crate = nullptr;
							AFGItemPickup_Spawnable::SpawnInventoryCrate(World, {FInventoryStack(Have - Credited, Inst.Item)},
								Inst.Factory->GetActorLocation(), {}, Crate);
						}
					}
				}
			}

			for (int32 i = PlacedActors.Num() - 1; i >= 0; --i)
			{
				AActor* Actor = PlacedActors[i].Get();
				if (!IsValid(Actor)) continue;
				FString DismErr;
				TArray<FInventoryStack> Ref, Ovf;
				if (McpInternal::DismantleActorWithRefund(World, Actor, Wallet, Ref, Ovf, DismErr))
				{
					++DismantledCount;
					RefundedStacks.Append(Ref);
					OverflowStacks.Append(Ovf);
				}
				else
				{
					TSharedRef<FJsonObject> Left = MakeShared<FJsonObject>();
					Left->SetStringField(TEXT("class"), Actor->GetClass()->GetName());
					Left->SetStringField(TEXT("actor"), Actor->GetName());
					Left->SetObjectField(TEXT("at"), PointObj(Actor->GetActorLocation() / 100.0));
					Left->SetStringField(TEXT("reason"), DismErr);
					Leftover.Add(MakeShared<FJsonValueObject>(Left));
				}
			}

			for (int32 i = PlacedLightweights.Num() - 1; i >= 0; --i)
			{
				FLightweightBuildableInstanceRef& Ref = PlacedLightweights[i];
				if (!Ref.IsValid()) continue;
				FString DismErr;
				TArray<FInventoryStack> RefStacks;
				if (RollbackLightweight(World, Ref, Wallet, RefStacks, DismErr))
				{
					++DismantledCount;
					RefundedStacks.Append(RefStacks);
				}
				else
				{
					TSharedRef<FJsonObject> Left = MakeShared<FJsonObject>();
					Left->SetStringField(TEXT("class"), Ref.GetBuildableClass() ? Ref.GetBuildableClass()->GetName() : TEXT("lightweight"));
					Left->SetBoolField(TEXT("lightweight"), true);
					Left->SetObjectField(TEXT("at"), PointObj(Ref.GetBuildableTransform().GetTranslation() / 100.0));
					Left->SetStringField(TEXT("reason"), DismErr);
					Leftover.Add(MakeShared<FJsonValueObject>(Left));
				}
			}

			TSharedRef<FJsonObject> Fail = MakeShared<FJsonObject>();
			Fail->SetBoolField(TEXT("placed"), false);
			Fail->SetStringField(TEXT("error"), FString::Printf(TEXT("placement failed at %s: %s"), *FailStep, *FailReason));
			Fail->SetStringField(TEXT("failedAt"), FailStep);
			Fail->SetBoolField(TEXT("rolledBack"), Leftover.IsEmpty());
			Fail->SetNumberField(TEXT("dismantledCount"), DismantledCount);
			Fail->SetArrayField(TEXT("leftover"), Leftover);
			Fail->SetArrayField(TEXT("refunded"), McpInternal::StacksToJson(RefundedStacks));
			Result = {true, McpInternal::FinishJson(Fail)};
			return;
		}

		// Final verification and exact charge summary.
		const TArray<FItemAmount> MergedCharge = McpInternal::MergeAmounts(ChargedTotal);
		const bool bCountsMatch = TotalPiecesPlaced == Doc.Pieces.Num() * RepeatCount
			&& TotalBeltsPlaced == Doc.Belts.Num() * RepeatCount
			&& TotalPipesPlaced == Doc.Pipes.Num() * RepeatCount
			&& TotalWiresPlaced == Doc.Wires.Num() * RepeatCount;

		bool bChargeMatchesPreview = MergedCharge.Num() == Preview.TotalCost.Num();
		for (const FItemAmount& PLine : Preview.TotalCost)
		{
			if (!bChargeMatchesPreview) break;
			const FItemAmount* Found = MergedCharge.FindByPredicate([&](const FItemAmount& C) { return C.ItemClass == PLine.ItemClass; });
			if (!Found || Found->Amount != PLine.Amount) bChargeMatchesPreview = false;
		}

		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("placed"), true);
		if (!Doc.Name.IsEmpty()) Reply->SetStringField(TEXT("blueprint"), Doc.Name);
		Reply->SetNumberField(TEXT("copiesPlaced"), RepeatCount);
		Reply->SetBoolField(TEXT("verified"), bCountsMatch);
		Reply->SetBoolField(TEXT("chargeMatchesPreview"), bChargeMatchesPreview);

		TSharedRef<FJsonObject> Totals = MakeShared<FJsonObject>();
		Totals->SetNumberField(TEXT("pieces"), TotalPiecesPlaced);
		Totals->SetNumberField(TEXT("belts"), TotalBeltsPlaced);
		Totals->SetNumberField(TEXT("pipes"), TotalPipesPlaced);
		Totals->SetNumberField(TEXT("wires"), TotalWiresPlaced);
		Reply->SetObjectField(TEXT("totals"), Totals);

		Reply->SetStringField(TEXT("chargedFrom"), Wallet.Mode);
		Reply->SetArrayField(TEXT("charged"), McpInternal::AmountsToJson(MergedCharge));
		Reply->SetArrayField(TEXT("previewCost"), McpInternal::AmountsToJson(Preview.TotalCost));
		Reply->SetArrayField(TEXT("copies"), CopiesOut);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
