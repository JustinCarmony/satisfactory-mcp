#include "McpToolsInternal.h"
#include "McpRouteHelpers.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/Variant.h"
#include "UObject/UnrealType.h"

#include "FGSaveSystem.h"
#include "FGSaveManagerInterface.h"
#include "FGGameState.h"
#include "FGGameUserSettings.h"
#include "FGCreatureSubsystem.h"
#include "Settings/FGAdvancedGameSettings.h"
#include "Settings/FGGameModeSettings.h"
#include "Settings/FGUserSetting.h"
#include "Settings/FGUserSettingApplyType.h"
#include "FGSchematicManager.h"
#include "FGSchematic.h"
#include "Unlocks/FGUnlockRecipe.h"
#include "Buildables/FGBuildableTradingPost.h"
#include "FGGamePhaseManager.h"
#include "FGGamePhase.h"
#include "Buildables/FGBuildableSpaceElevator.h"
#include "FGResearchManager.h"
#include "FGResearchTree.h"
#include "FGResearchTreeNode.h"
#include "FGHardDrive.h"
#include "FGPlayerController.h"
#include "FGCharacterPlayer.h"
#include "FGInventoryComponent.h"
#include "FGFactoryConnectionComponent.h"
#include "FGRecipe.h"

namespace McpProg
{
	const TCHAR* SchematicTypeToString(ESchematicType T)
	{
		switch (T)
		{
		case ESchematicType::EST_Custom: return TEXT("custom");
		case ESchematicType::EST_Cheat: return TEXT("cheat");
		case ESchematicType::EST_Tutorial: return TEXT("tutorial");
		case ESchematicType::EST_Milestone: return TEXT("milestone");
		case ESchematicType::EST_Alternate: return TEXT("alternate");
		case ESchematicType::EST_Story: return TEXT("story");
		case ESchematicType::EST_MAM: return TEXT("mam");
		case ESchematicType::EST_ResourceSink: return TEXT("resource_sink");
		case ESchematicType::EST_HardDrive: return TEXT("hard_drive");
		case ESchematicType::EST_Prototype: return TEXT("prototype");
		case ESchematicType::EST_Customization: return TEXT("customization");
		default: return TEXT("unknown");
		}
	}

	const TCHAR* SchematicStateToString(ESchematicState S)
	{
		switch (S)
		{
		case ESchematicState::ESS_Locked: return TEXT("locked");
		case ESchematicState::ESS_Purchased: return TEXT("purchased");
		case ESchematicState::ESS_Available: return TEXT("available");
		case ESchematicState::ESS_Hidden: return TEXT("hidden");
		default: return TEXT("unknown");
		}
	}

	const TCHAR* SpaceElevatorStateToString(uint8 S)
	{
		switch (S)
		{
		case ESES_Load: return TEXT("Load");
		case ESES_Seal: return TEXT("Seal");
		case ESES_Send: return TEXT("Send");
		default: return TEXT("Unknown");
		}
	}

	const TCHAR* ResearchTreeStatusToString(EResearchTreeStatus S)
	{
		switch (S)
		{
		case ERTS_Locked: return TEXT("Locked");
		case ERTS_Unlocked: return TEXT("Unlocked");
		case ERTS_StartedResearch: return TEXT("StartedResearch");
		case ERTS_FinishedAllResearch: return TEXT("FinishedAllResearch");
		default: return TEXT("Unknown");
		}
	}

	TArray<TSharedPtr<FJsonValue>> RemainingPhaseCostsToJson(const TArray<FRemainingPhaseCost>& Costs)
	{
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (const FRemainingPhaseCost& C : Costs)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("item"), McpInternal::ItemName(C.ItemClass));
			J->SetStringField(TEXT("class"), C.ItemClass ? C.ItemClass->GetName() : TEXT(""));
			J->SetNumberField(TEXT("total"), C.TotalCost);
			J->SetNumberField(TEXT("remaining"), C.RemainingCost);
			J->SetNumberField(TEXT("paid"), FMath::Max(0, C.TotalCost - C.RemainingCost));
			Arr.Add(MakeShared<FJsonValueObject>(J));
		}
		return Arr;
	}

	TArray<FItemAmount> ReflectItemAmountArray(UObject* Obj, const TCHAR* Field)
	{
		TArray<FItemAmount> Out;
		if (!IsValid(Obj)) return Out;
		FArrayProperty* ArrProp = FindFProperty<FArrayProperty>(Obj->GetClass(), Field);
		if (!ArrProp) return Out;
		FStructProperty* InnerStruct = CastField<FStructProperty>(ArrProp->Inner);
		if (!InnerStruct) return Out;
		FObjectPropertyBase* ItemClassProp = FindFProperty<FObjectPropertyBase>(InnerStruct->Struct, TEXT("ItemClass"));
		FIntProperty* AmountProp = FindFProperty<FIntProperty>(InnerStruct->Struct, TEXT("Amount"));
		if (!ItemClassProp || !AmountProp) return Out;

		FScriptArrayHelper Helper(ArrProp, ArrProp->ContainerPtrToValuePtr<void>(Obj));
		for (int32 i = 0; i < Helper.Num(); ++i)
		{
			const void* Elem = Helper.GetRawPtr(i);
			UClass* IC = Cast<UClass>(ItemClassProp->GetObjectPropertyValue_InContainer(Elem));
			const int32 Amt = AmountProp->GetPropertyValue_InContainer(Elem);
			Out.Add(FItemAmount(IC, Amt));
		}
		return Out;
	}

	TSharedRef<FJsonObject> GamePhaseToJson(UFGGamePhase* Phase, int32 Index)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetNumberField(TEXT("index"), Index);
		if (!IsValid(Phase))
		{
			J->SetStringField(TEXT("class"), TEXT(""));
			J->SetStringField(TEXT("name"), TEXT(""));
			return J;
		}
		J->SetStringField(TEXT("class"), Phase->GetName());
		J->SetStringField(TEXT("name"), McpInternal::ReflectTextField(Phase, TEXT("mDisplayName")).ToString());
		J->SetNumberField(TEXT("lastTier"), McpInternal::ReflectIntField(Phase, TEXT("mLastTierOfPhase"), 0));
		J->SetArrayField(TEXT("costs"), McpInternal::AmountsToJson(ReflectItemAmountArray(Phase, TEXT("mCosts"))));
		return J;
	}

	TArray<TSharedPtr<FJsonValue>> UnlockedRecipesOfSchematic(TSubclassOf<UFGSchematic> S)
	{
		TArray<TSharedPtr<FJsonValue>> Arr;
		if (!S) return Arr;
		TArray<UFGUnlock*> Unlocks = UFGSchematic::GetUnlocks(S);
		for (UFGUnlock* U : Unlocks)
		{
			if (!IsValid(U) || !U->IsA(UFGUnlockRecipe::StaticClass())) continue;
			FArrayProperty* ArrProp = FindFProperty<FArrayProperty>(U->GetClass(), TEXT("mRecipes"));
			if (!ArrProp) continue;
			FObjectPropertyBase* InnerObj = CastField<FObjectPropertyBase>(ArrProp->Inner);
			if (!InnerObj) continue;
			FScriptArrayHelper Helper(ArrProp, ArrProp->ContainerPtrToValuePtr<void>(U));
			for (int32 i = 0; i < Helper.Num(); ++i)
			{
				const void* Elem = Helper.GetRawPtr(i);
				UClass* RCls = Cast<UClass>(InnerObj->GetObjectPropertyValue(Elem));
				if (!RCls || !IsValid(RCls)) continue;
				TSharedRef<FJsonObject> RJ = MakeShared<FJsonObject>();
				RJ->SetStringField(TEXT("recipe"), RCls->GetName());
				if (const UFGRecipe* RCDO = RCls->GetDefaultObject<UFGRecipe>())
				{
					TArray<TSharedPtr<FJsonValue>> Prods;
					for (const FItemAmount& P : RCDO->GetProducts())
					{
						Prods.Add(MakeShared<FJsonValueString>(McpInternal::ItemName(P.ItemClass)));
					}
					RJ->SetArrayField(TEXT("products"), Prods);
				}
				Arr.Add(MakeShared<FJsonValueObject>(RJ));
			}
		}
		return Arr;
	}

	TSubclassOf<UFGSchematic> ResolveSchematic(AFGSchematicManager* SM, const FString& Query, bool bPreferHub, TArray<FString>& OutNear)
	{
		const FString Q = McpInternal::LowerUnicode(Query);
		TArray<TSubclassOf<UFGSchematic>> All;
		SM->GetAllSchematics(All);

		TSubclassOf<UFGSchematic> ExactClass = nullptr;
		TSubclassOf<UFGSchematic> ExactName = nullptr;
		TSubclassOf<UFGSchematic> SubHub = nullptr;
		TSubclassOf<UFGSchematic> SubAny = nullptr;

		for (TSubclassOf<UFGSchematic> S : All)
		{
			if (!S || !IsValid(S)) continue;
			const FString CName = S->GetName();
			const FString DName = UFGSchematic::GetSchematicDisplayName(S).ToString();
			const FString CLow = McpInternal::LowerUnicode(CName);
			const FString DLow = McpInternal::LowerUnicode(DName);
			const ESchematicType ST = UFGSchematic::GetType(S);
			const bool bIsHub = (ST == ESchematicType::EST_Milestone || ST == ESchematicType::EST_Tutorial);

			if (CLow == Q)
			{
				ExactClass = S;
				break;
			}
			if (DLow == Q)
			{
				if (!ExactName || (bPreferHub && bIsHub))
				{
					ExactName = S;
				}
			}
			if (CLow.Contains(Q) || DLow.Contains(Q))
			{
				if (bIsHub && !SubHub) SubHub = S;
				if (!SubAny) SubAny = S;
				if (OutNear.Num() < 10)
				{
					OutNear.Add(FString::Printf(TEXT("%s (%s)"), *DName, *CName));
				}
			}
		}

		if (ExactClass) return ExactClass;
		if (ExactName) return ExactName;
		if (bPreferHub && SubHub) return SubHub;
		return SubAny;
	}

	TSubclassOf<UFGSchematic> ActiveSchematicOf(AFGSchematicManager* SM)
	{
		return Cast<UClass>(McpInternal::ReflectObjectField(SM, TEXT("mActiveSchematic")));
	}

	AFGBuildableTradingPost* FindTradingPost(UWorld* World)
	{
		for (TActorIterator<AFGBuildableTradingPost> It(World); It; ++It)
		{
			if (*It && IsValid(*It) && (*It)->IsValidLowLevelFast(true))
			{
				return *It;
			}
		}
		return nullptr;
	}

	AFGBuildableSpaceElevator* FindSpaceElevator(UWorld* World)
	{
		for (TActorIterator<AFGBuildableSpaceElevator> It(World); It; ++It)
		{
			if (*It && IsValid(*It) && (*It)->IsValidLowLevelFast(true))
			{
				return *It;
			}
		}
		return nullptr;
	}

	TSharedRef<FJsonObject> SpaceElevatorToJson(AFGBuildableSpaceElevator* Elev, AFGGamePhaseManager* PM)
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		if (Elev)
		{
			Root->SetBoolField(TEXT("built"), true);
			const FVector Loc = Elev->GetActorLocation();
			TSharedRef<FJsonObject> Pos = MakeShared<FJsonObject>();
			Pos->SetNumberField(TEXT("x"), Loc.X / 100.0);
			Pos->SetNumberField(TEXT("y"), Loc.Y / 100.0);
			Pos->SetNumberField(TEXT("z"), Loc.Z / 100.0);
			Root->SetObjectField(TEXT("location"), Pos);

			const uint8 St = McpInternal::ReflectByteField(Elev, TEXT("mSpaceElevatorState"), 0);
			Root->SetNumberField(TEXT("stateIndex"), St);
			Root->SetStringField(TEXT("state"), SpaceElevatorStateToString(St));
			Root->SetBoolField(TEXT("isReadyToUpgrade"), Elev->IsReadyToUpgrade());
			Root->SetBoolField(TEXT("isFullyUpgraded"), Elev->IsFullyUpgraded());
			Root->SetNumberField(TEXT("upgradeTimer"), Elev->GetSpaceElevatorUpgradeTimer());

			TArray<TSharedPtr<FJsonValue>> Ports;
			TArray<UFGFactoryConnectionComponent*> Conns;
			Elev->GetComponents<UFGFactoryConnectionComponent>(Conns);
			for (UFGFactoryConnectionComponent* C : Conns)
			{
				if (!C) continue;
				const FVector CL = C->GetComponentLocation();
				TSharedRef<FJsonObject> PJ = MakeShared<FJsonObject>();
				PJ->SetStringField(TEXT("dir"), C->GetDirection() == EFactoryConnectionDirection::FCD_INPUT ? TEXT("in") : TEXT("out"));
				PJ->SetNumberField(TEXT("x"), CL.X / 100.0);
				PJ->SetNumberField(TEXT("y"), CL.Y / 100.0);
				PJ->SetNumberField(TEXT("z"), CL.Z / 100.0);
				PJ->SetBoolField(TEXT("connected"), C->IsConnected());
				Ports.Add(MakeShared<FJsonValueObject>(PJ));
			}
			Root->SetArrayField(TEXT("inputPorts"), Ports);

			TArray<FInventoryStack> Stacks;
			if (UFGInventoryComponent* InInv = Cast<UFGInventoryComponent>(McpInternal::ReflectObjectField(Elev, TEXT("mInputInventory"))))
			{
				InInv->GetInventoryStacks(Stacks, false);
			}
			Root->SetArrayField(TEXT("inputInventory"), McpInternal::StacksToJson(Stacks));
		}
		else
		{
			Root->SetBoolField(TEXT("built"), false);
		}

		if (PM)
		{
			UFGGamePhase* Cur = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(PM, TEXT("mCurrentGamePhase")));
			UFGGamePhase* Tgt = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(PM, TEXT("mTargetGamePhase")));
			const int32 CurIdx = Cur ? PM->GetGamePhaseIndexFromGamePhase(Cur) : -1;
			const int32 TgtIdx = Tgt ? PM->GetGamePhaseIndexFromGamePhase(Tgt) : -1;
			Root->SetNumberField(TEXT("currentPhaseIndex"), CurIdx);
			Root->SetStringField(TEXT("currentPhaseName"), Cur ? McpInternal::ReflectTextField(Cur, TEXT("mDisplayName")).ToString() : TEXT(""));
			Root->SetNumberField(TEXT("targetPhaseIndex"), TgtIdx);
			Root->SetStringField(TEXT("targetPhaseName"), Tgt ? McpInternal::ReflectTextField(Tgt, TEXT("mDisplayName")).ToString() : TEXT(""));
			Root->SetBoolField(TEXT("readyToGoToNextPhase"), PM->ReadyToGoToNextGamePhase());
			Root->SetBoolField(TEXT("isLastPhaseReached"), PM->IsLastGamePhaseReached());
			Root->SetBoolField(TEXT("isGameCompleted"), McpInternal::ReflectBoolField(PM, TEXT("mIsGameCompleted"), false));

			TArray<FRemainingPhaseCost> Rem;
			PM->GetRemainingPhaseCosts(Rem);
			Root->SetArrayField(TEXT("remainingCosts"), RemainingPhaseCostsToJson(Rem));
		}
		return Root;
	}

	struct FHardDriveEntry
	{
		int32 Index = INDEX_NONE;
		int32 HardDriveId = INDEX_NONE;
		int32 RerollsExecuted = 0;
		bool bHasReroll = false;
		bool bCanReroll = false;
		UFGHardDrive* Object = nullptr;
		TArray<TSubclassOf<UFGSchematic>> Schematics;
	};

	TArray<FHardDriveEntry> InspectHardDrives(AFGResearchManager* RM)
	{
		TArray<FHardDriveEntry> Entries;
		if (!RM) return Entries;

		TArray<UFGHardDrive*> Drives;
		RM->GetUnclaimedHardDrives(Drives);

		struct FRawHardDriveMeta
		{
			int32 Id = INDEX_NONE;
			int32 Rerolls = 0;
			UObject* Obj = nullptr;
		};
		TArray<FRawHardDriveMeta> Meta;
		if (FArrayProperty* ArrProp = FindFProperty<FArrayProperty>(RM->GetClass(), TEXT("mUnclaimedHardDriveData")))
		{
			if (FStructProperty* Inner = CastField<FStructProperty>(ArrProp->Inner))
			{
				FIntProperty* IdProp = FindFProperty<FIntProperty>(Inner->Struct, TEXT("HardDriveID"));
				FIntProperty* RerollProp = FindFProperty<FIntProperty>(Inner->Struct, TEXT("PendingRewardsRerollsExecuted"));
				FObjectPropertyBase* HdProp = FindFProperty<FObjectPropertyBase>(Inner->Struct, TEXT("HardDrive"));
				FScriptArrayHelper Helper(ArrProp, ArrProp->ContainerPtrToValuePtr<void>(RM));
				for (int32 i = 0; i < Helper.Num(); ++i)
				{
					const void* Elem = Helper.GetRawPtr(i);
					FRawHardDriveMeta M;
					if (IdProp) M.Id = IdProp->GetPropertyValue_InContainer(Elem);
					if (RerollProp) M.Rerolls = RerollProp->GetPropertyValue_InContainer(Elem);
					if (HdProp) M.Obj = HdProp->GetObjectPropertyValue_InContainer(Elem);
					Meta.Add(M);
				}
			}
		}

		for (int32 i = 0; i < Drives.Num(); ++i)
		{
			UFGHardDrive* HD = Drives[i];
			if (!IsValid(HD)) continue;
			FHardDriveEntry E;
			E.Index = Entries.Num();
			E.Object = HD;
			E.bHasReroll = HD->HasReroll();
			E.bCanReroll = HD->CanReroll();
			HD->GetSchematics(E.Schematics);

			const FRawHardDriveMeta* Matched = Meta.FindByPredicate([HD](const FRawHardDriveMeta& M) { return M.Obj == HD; });
			if (!Matched && Meta.IsValidIndex(i)) Matched = &Meta[i];
			if (Matched)
			{
				E.HardDriveId = Matched->Id;
				E.RerollsExecuted = Matched->Rerolls;
			}
			else
			{
				E.HardDriveId = E.Index;
			}
			Entries.Add(MoveTemp(E));
		}
		return Entries;
	}

	TArray<TSharedPtr<FJsonValue>> HardDriveSchematicsToJson(const TArray<TSubclassOf<UFGSchematic>>& Schematics)
	{
		TArray<TSharedPtr<FJsonValue>> OptsArr;
		for (TSubclassOf<UFGSchematic> O : Schematics)
		{
			if (!O || !IsValid(O)) continue;
			TSharedRef<FJsonObject> OJ = MakeShared<FJsonObject>();
			OJ->SetStringField(TEXT("class"), O->GetName());
			OJ->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(O).ToString());
			OJ->SetArrayField(TEXT("recipes"), UnlockedRecipesOfSchematic(O));
			OptsArr.Add(MakeShared<FJsonValueObject>(OJ));
		}
		return OptsArr;
	}

	TSharedRef<FJsonObject> HardDriveEntryToJson(const FHardDriveEntry& E)
	{
		TSharedRef<FJsonObject> DJ = MakeShared<FJsonObject>();
		DJ->SetNumberField(TEXT("index"), E.Index);
		DJ->SetNumberField(TEXT("hardDriveId"), E.HardDriveId);
		DJ->SetBoolField(TEXT("hasReroll"), E.bHasReroll);
		DJ->SetBoolField(TEXT("canReroll"), E.bCanReroll);
		DJ->SetNumberField(TEXT("rerollsExecuted"), E.RerollsExecuted);
		DJ->SetArrayField(TEXT("schematics"), HardDriveSchematicsToJson(E.Schematics));
		return DJ;
	}

	// Match a query strictly against the offered schematics of one hard drive (by schematic
	// class/display name, or by recipe class/display name unlocked by that schematic).
	// Never resolves outside Offered.
	TSubclassOf<UFGSchematic> MatchOfferedHardDriveSchematic(const TArray<TSubclassOf<UFGSchematic>>& Offered, const FString& Query)
	{
		const FString Q = McpInternal::LowerUnicode(Query.TrimStartAndEnd());
		if (Q.IsEmpty()) return nullptr;

		// Pass 1: exact match on schematic class or display name, or unlocked recipe class/display name.
		for (TSubclassOf<UFGSchematic> S : Offered)
		{
			if (!S || !IsValid(S)) continue;
			if (McpInternal::LowerUnicode(S->GetName()) == Q
				|| McpInternal::LowerUnicode(UFGSchematic::GetSchematicDisplayName(S).ToString()) == Q)
			{
				return S;
			}
			for (UFGUnlock* U : UFGSchematic::GetUnlocks(S))
			{
				if (!IsValid(U) || !U->IsA(UFGUnlockRecipe::StaticClass())) continue;
				FArrayProperty* ArrProp = FindFProperty<FArrayProperty>(U->GetClass(), TEXT("mRecipes"));
				FObjectPropertyBase* InnerObj = ArrProp ? CastField<FObjectPropertyBase>(ArrProp->Inner) : nullptr;
				if (!ArrProp || !InnerObj) continue;
				FScriptArrayHelper Helper(ArrProp, ArrProp->ContainerPtrToValuePtr<void>(U));
				for (int32 i = 0; i < Helper.Num(); ++i)
				{
					UClass* RCls = Cast<UClass>(InnerObj->GetObjectPropertyValue(Helper.GetRawPtr(i)));
					if (!RCls || !IsValid(RCls)) continue;
					const FString RClassLow = McpInternal::LowerUnicode(RCls->GetName());
					const FString RNameLow = McpInternal::LowerUnicode(UFGRecipe::GetRecipeName(RCls).ToString());
					if (RClassLow == Q || RNameLow == Q) return S;
				}
			}
		}

		// Pass 2: unique substring match within Offered (e.g., "Solid Steel Ingot" matching "Alternate: Solid Steel Ingot").
		TSubclassOf<UFGSchematic> Unique = nullptr;
		int32 MatchCount = 0;
		for (TSubclassOf<UFGSchematic> S : Offered)
		{
			if (!S || !IsValid(S)) continue;
			bool bMatches = McpInternal::LowerUnicode(S->GetName()).Contains(Q)
				|| McpInternal::LowerUnicode(UFGSchematic::GetSchematicDisplayName(S).ToString()).Contains(Q);
			if (!bMatches)
			{
				for (UFGUnlock* U : UFGSchematic::GetUnlocks(S))
				{
					if (!IsValid(U) || !U->IsA(UFGUnlockRecipe::StaticClass())) continue;
					FArrayProperty* ArrProp = FindFProperty<FArrayProperty>(U->GetClass(), TEXT("mRecipes"));
					FObjectPropertyBase* InnerObj = ArrProp ? CastField<FObjectPropertyBase>(ArrProp->Inner) : nullptr;
					if (!ArrProp || !InnerObj) continue;
					FScriptArrayHelper Helper(ArrProp, ArrProp->ContainerPtrToValuePtr<void>(U));
					for (int32 i = 0; i < Helper.Num(); ++i)
					{
						UClass* RCls = Cast<UClass>(InnerObj->GetObjectPropertyValue(Helper.GetRawPtr(i)));
						if (!RCls || !IsValid(RCls)) continue;
						if (McpInternal::LowerUnicode(RCls->GetName()).Contains(Q)
							|| McpInternal::LowerUnicode(UFGRecipe::GetRecipeName(RCls).ToString()).Contains(Q))
						{
							bMatches = true;
							break;
						}
					}
					if (bMatches) break;
				}
			}
			if (bMatches)
			{
				Unique = S;
				++MatchCount;
			}
		}
		return MatchCount == 1 ? Unique : nullptr;
	}

	struct FHostilityOptionHandle
	{
		IFGOptionInterface* Interface = nullptr;
		UFGGameUserSettings* UserSettings = nullptr;
		UFGAdvancedGameSettings* AdvancedSettings = nullptr;
		UFGGameModeSettings* GameModeSettings = nullptr;
		FString ManagerName;
		FString OptionId;
		TMap<FString, int32> ModeToValue; // canonical lowercase mode -> game int value
		TMap<int32, FString> ValueToMode; // game int value -> canonical lowercase mode
	};

	bool InspectOptionForHostility(IFGOptionInterfaceImpl* Impl, const FString& MgrName,
		UFGGameUserSettings* UserSettings, UFGAdvancedGameSettings* AdvSettings, UFGGameModeSettings* ModeSettings,
		FHostilityOptionHandle& Out)
	{
		if (!Impl) return false;
		IFGOptionInterface* OptIf = Impl;

		TMap<FString, TObjectPtr<UFGUserSettingApplyType>> Map;
		Impl->GetAllUserSettingsMap(Map);
		if (Map.IsEmpty()) return false;

		auto TryMatchEntry = [&](const FString& Key, UFGUserSettingApplyType* ApplyType, bool bExactIdOnly) -> bool
		{
			if (!IsValid(ApplyType)) return false;
			UObject* Setting = McpInternal::ReflectObjectField(ApplyType, TEXT("UserSetting"));
			FString StrId = Key;
			if (Setting)
			{
				if (const FStrProperty* IdProp = FindFProperty<FStrProperty>(Setting->GetClass(), TEXT("StrId")))
				{
					const FString ReflectedId = IdProp->GetPropertyValue_InContainer(Setting);
					if (!ReflectedId.IsEmpty()) StrId = ReflectedId;
				}
			}
			const FString IdLow = McpInternal::LowerUnicode(StrId);
			const FString DispLow = Setting ? McpInternal::LowerUnicode(McpInternal::ReflectTextField(Setting, TEXT("DisplayName")).ToString()) : FString();

			const bool bExactId = IdLow == TEXT("fg.creaturehostility")
				|| IdLow == TEXT("fg.gameplay.creaturehostility")
				|| IdLow == TEXT("fg.playerrules.creaturehostility")
				|| IdLow == TEXT("fg.gamemode.creaturehostility");
			const bool bFuzzy = IdLow.Contains(TEXT("creaturehostility"))
				|| (IdLow.Contains(TEXT("hostility")) && (IdLow.Contains(TEXT("creature")) || DispLow.Contains(TEXT("creature"))))
				|| DispLow.Contains(TEXT("creature hostility"));
			if (bExactIdOnly ? !bExactId : !bFuzzy) return false;

			Out = FHostilityOptionHandle{};
			Out.Interface = OptIf;
			Out.UserSettings = UserSettings;
			Out.AdvancedSettings = AdvSettings;
			Out.GameModeSettings = ModeSettings;
			Out.ManagerName = MgrName;
			Out.OptionId = StrId;

			// Extract enum integer mapping from UFGUserSetting_IntSelector if present.
			if (UObject* Selector = Setting ? McpInternal::ReflectObjectField(Setting, TEXT("ValueSelector")) : nullptr)
			{
				if (FArrayProperty* SelArr = FindFProperty<FArrayProperty>(Selector->GetClass(), TEXT("IntegerSelectionValues")))
				{
					if (FStructProperty* Inner = CastField<FStructProperty>(SelArr->Inner))
					{
						FTextProperty* NameProp = FindFProperty<FTextProperty>(Inner->Struct, TEXT("Name"));
						FIntProperty* ValProp = FindFProperty<FIntProperty>(Inner->Struct, TEXT("Value"));
						FScriptArrayHelper Helper(SelArr, SelArr->ContainerPtrToValuePtr<void>(Selector));
						for (int32 i = 0; i < Helper.Num(); ++i)
						{
							const void* Elem = Helper.GetRawPtr(i);
							const FString Label = NameProp ? McpInternal::LowerUnicode(NameProp->GetPropertyValue_InContainer(Elem).ToString().TrimStartAndEnd()) : FString();
							const int32 Val = ValProp ? ValProp->GetPropertyValue_InContainer(Elem) : i;
							int ParsedEnum = 0;
							const char* Canonical = nullptr;
							const FTCHARToUTF8 LabelUtf8(*Label);
							if (McpRouteHelpers::ParseCreatureHostilityMode(LabelUtf8.Get(), ParsedEnum, Canonical))
							{
								const FString CanonStr = ANSI_TO_TCHAR(Canonical);
								Out.ModeToValue.Add(CanonStr, Val);
								Out.ValueToMode.Add(Val, CanonStr);
							}
						}
					}
				}
			}

			// Fallback to EPlayerHostilityMode enum values if selector labels were localized or absent.
			if (!Out.ModeToValue.Contains(TEXT("default")))
			{
				Out.ModeToValue.Add(TEXT("default"), McpRouteHelpers::HostilityDefault);
				Out.ValueToMode.FindOrAdd(McpRouteHelpers::HostilityDefault, TEXT("default"));
			}
			if (!Out.ModeToValue.Contains(TEXT("passive")))
			{
				Out.ModeToValue.Add(TEXT("passive"), McpRouteHelpers::HostilityPassive);
				Out.ValueToMode.FindOrAdd(McpRouteHelpers::HostilityPassive, TEXT("passive"));
			}
			if (!Out.ModeToValue.Contains(TEXT("retaliate")))
			{
				Out.ModeToValue.Add(TEXT("retaliate"), McpRouteHelpers::HostilityRetaliate);
				Out.ValueToMode.FindOrAdd(McpRouteHelpers::HostilityRetaliate, TEXT("retaliate"));
			}
			return true;
		};

		for (const auto& Pair : Map)
		{
			if (TryMatchEntry(Pair.Key, Pair.Value.Get(), true)) return true;
		}
		for (const auto& Pair : Map)
		{
			if (TryMatchEntry(Pair.Key, Pair.Value.Get(), false)) return true;
		}
		return false;
	}

	bool FindCreatureHostilityHandle(UWorld* World, FHostilityOptionHandle& Out)
	{
		// 1. Standard Gameplay Options (UFGGameUserSettings) — does NOT enable creative mode.
		if (UFGGameUserSettings* GUS = UFGGameUserSettings::GetFGGameUserSettings())
		{
			if (InspectOptionForHostility(GUS, TEXT("GameUserSettings"), GUS, nullptr, nullptr, Out))
				return true;
		}
		// 2. Advanced Game Settings subsystem (only if the game moved Creature Hostility there).
		if (World)
		{
			if (UFGAdvancedGameSettings* AGS = World->GetSubsystem<UFGAdvancedGameSettings>())
			{
				if (InspectOptionForHostility(AGS, TEXT("AdvancedGameSettings"), nullptr, AGS, nullptr, Out))
					return true;
			}
		}
		// 3. Game Mode Settings object (if Creature Hostility lives in GameModeSettings).
		if (World)
		{
			if (UFGGameModeSettings* GMS = NewObject<UFGGameModeSettings>(World))
			{
				GMS->Initialize();
				if (InspectOptionForHostility(GMS, TEXT("GameModeSettings"), nullptr, nullptr, GMS, Out))
					return true;
			}
		}
		return false;
	}

	bool ReadVariantAsInt(const FVariant& V, int32& OutInt)
	{
		switch (V.GetType())
		{
		case EVariantTypes::Int32: OutInt = V.GetValue<int32>(); return true;
		case EVariantTypes::UInt8: OutInt = static_cast<int32>(V.GetValue<uint8>()); return true;
		case EVariantTypes::Int8: OutInt = static_cast<int32>(V.GetValue<int8>()); return true;
		case EVariantTypes::Int16: OutInt = static_cast<int32>(V.GetValue<int16>()); return true;
		case EVariantTypes::UInt16: OutInt = static_cast<int32>(V.GetValue<uint16>()); return true;
		case EVariantTypes::UInt32: OutInt = static_cast<int32>(V.GetValue<uint32>()); return true;
		case EVariantTypes::Int64: OutInt = static_cast<int32>(V.GetValue<int64>()); return true;
		case EVariantTypes::Float: OutInt = FMath::RoundToInt(V.GetValue<float>()); return true;
		case EVariantTypes::Double: OutInt = FMath::RoundToInt(V.GetValue<double>()); return true;
		default: return false;
		}
	}

	FVariant MakeVariantMatchingType(const FVariant& Existing, int32 Value)
	{
		switch (Existing.GetType())
		{
		case EVariantTypes::UInt8: return FVariant(static_cast<uint8>(Value));
		case EVariantTypes::Int64: return FVariant(static_cast<int64>(Value));
		case EVariantTypes::Float: return FVariant(static_cast<float>(Value));
		default: return FVariant(Value);
		}
	}

	bool InvokeResearchTimerComplete(AFGResearchManager* RM, TSubclassOf<UFGSchematic> S)
	{
		if (!RM || !S) return false;
		UFunction* Fn = RM->FindFunction(FName(TEXT("OnResearchTimerComplete")));
		if (!Fn || Fn->ParmsSize <= 0) return false;
		TArray<uint8> Params;
		Params.SetNumZeroed(Fn->ParmsSize);
		bool bSet = false;
		for (TFieldIterator<FProperty> It(Fn); It; ++It)
		{
			if (It->PropertyFlags & CPF_ReturnParm) continue;
			if (FObjectPropertyBase* OP = CastField<FObjectPropertyBase>(*It))
			{
				OP->SetObjectPropertyValue_InContainer(Params.GetData(), S.Get());
				bSet = true;
				break;
			}
		}
		if (!bSet) return false;
		RM->ProcessEvent(Fn, Params.GetData());
		return true;
	}
}

FMcpToolResult ToolNewGame(const TSharedPtr<FJsonObject>& Args)
{
	FString SessionName;
	if (!Args->TryGetStringField(TEXT("session_name"), SessionName) || SessionName.IsEmpty())
	{
		return {true, TEXT("{\"error\":\"session_name required\"}")};
	}
	FString StartLoc = TEXT("Grass Fields");
	Args->TryGetStringField(TEXT("starting_location"), StartLoc);
	bool bSkipOnboarding = true;
	Args->TryGetBoolField(TEXT("skip_onboarding"), bSkipOnboarding);
	FString MapAsset = TEXT("/Game/FactoryGame/Map/GameLevel01/Persistent_Level.Persistent_Level");
	Args->TryGetStringField(TEXT("map_asset"), MapAsset);
	FString CreatureHostility;
	const bool bHasHostility = Args->TryGetStringField(TEXT("creature_hostility"), CreatureHostility) && !CreatureHostility.IsEmpty();
	if (bHasHostility)
	{
		int EnumVal = 0;
		const char* Canonical = nullptr;
		const FTCHARToUTF8 HostUtf8(*CreatureHostility.TrimStartAndEnd());
		if (!McpRouteHelpers::ParseCreatureHostilityMode(HostUtf8.Get(), EnumVal, Canonical))
		{
			return {true, TEXT("{\"error\":\"creature_hostility must be default, passive, or retaliate\"}")};
		}
		CreatureHostility = ANSI_TO_TCHAR(Canonical);
	}
	bool bWait = false;
	Args->TryGetBoolField(TEXT("wait"), bWait);
	double WaitTimeoutSec = 120.0;
	if (Args->TryGetNumberField(TEXT("wait_timeout_s"), WaitTimeoutSec))
	{
		WaitTimeoutSec = FMath::Clamp(WaitTimeoutSec, 5.0, 300.0);
	}

	FString Result;
	bool bStarted = false;
	FString AppliedMgr, AppliedOptId;
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World)
		{
			Result = TEXT("{\"error\":\"no active game world\"}");
			return;
		}
		UFGSaveSystem* Sys = UFGSaveSystem::Get(World);
		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
		if (!Sys || !PC)
		{
			Result = FString::Printf(TEXT("{\"error\":\"not ready\",\"saveSystem\":%s,\"playerController\":%s}"),
				Sys ? TEXT("true") : TEXT("false"), PC ? TEXT("true") : TEXT("false"));
			return;
		}
		FCreateNewGameParameters Params;
		Params.StartingLocation = StartLoc;
		Params.bSkipOnboarding = bSkipOnboarding;
		if (bHasHostility)
		{
			FString HostErr;
			if (!McpInternal::ApplyCreatureHostilityForNewGame(World, CreatureHostility, HostErr, Params, AppliedMgr, AppliedOptId))
			{
				Result = FString::Printf(TEXT("{\"error\":\"%s\"}"), *McpInternal::McpJsonEscape(HostErr));
				return;
			}
		}

		McpInternal::BeginWorldTransition(World, TEXT("new_game"));
		USessionMigrationSequence* Seq = Sys->CreateNewGame(SessionName, FSoftObjectPath(MapAsset), Params, PC);
		if (!Seq)
		{
			McpInternal::CancelWorldTransition();
		}
		bStarted = (Seq != nullptr);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), bStarted);
		Root->SetStringField(TEXT("sessionName"), SessionName);
		Root->SetStringField(TEXT("startingLocation"), StartLoc);
		Root->SetBoolField(TEXT("skipOnboarding"), bSkipOnboarding);
		Root->SetStringField(TEXT("mapAsset"), MapAsset);
		if (bHasHostility)
		{
			Root->SetStringField(TEXT("creatureHostility"), CreatureHostility);
			if (!AppliedMgr.IsEmpty()) Root->SetStringField(TEXT("creatureHostilityManager"), AppliedMgr);
			if (!AppliedOptId.IsEmpty()) Root->SetStringField(TEXT("creatureHostilityOptionId"), AppliedOptId);
		}
		if (!bWait)
		{
			Root->SetStringField(TEXT("note"), TEXT("world is loading; poll get_game_info until worldTransitionInProgress=false and hasPawn=true"));
		}
		Result = McpInternal::FinishJson(Root);
	});
	if (!bStarted)
	{
		return {true, Result.IsEmpty() ? TEXT("{\"error\":\"new_game failed to start\"}") : Result};
	}
	if (bWait)
	{
		TSharedRef<FJsonObject> WaitInfo = MakeShared<FJsonObject>();
		FString WaitErr;
		if (!McpInternal::WaitForWorldTransition(WaitTimeoutSec, WaitInfo, WaitErr))
		{
			TSharedRef<FJsonObject> ErrObj = MakeShared<FJsonObject>();
			ErrObj->SetStringField(TEXT("error"), TEXT("world_transition_timeout"));
			ErrObj->SetStringField(TEXT("message"), WaitErr);
			ErrObj->SetStringField(TEXT("sessionName"), SessionName);
			return {true, McpInternal::FinishJson(ErrObj)};
		}
		WaitInfo->SetBoolField(TEXT("ok"), true);
		WaitInfo->SetBoolField(TEXT("waited"), true);
		WaitInfo->SetStringField(TEXT("sessionName"), SessionName);
		WaitInfo->SetStringField(TEXT("startingLocation"), StartLoc);
		WaitInfo->SetBoolField(TEXT("skipOnboarding"), bSkipOnboarding);
		if (bHasHostility) WaitInfo->SetStringField(TEXT("creatureHostility"), CreatureHostility);
		return {false, McpInternal::FinishJson(WaitInfo)};
	}
	return {Result.StartsWith(TEXT("{\"error")) || Result.Contains(TEXT("\"ok\":false")), Result};
}

FMcpToolResult ToolGetProgression(const TSharedPtr<FJsonObject>&)
{
	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();

		AFGGamePhaseManager* PM = AFGGamePhaseManager::Get(World);
		if (PM)
		{
			TSharedRef<FJsonObject> PhaseJ = MakeShared<FJsonObject>();
			UFGGamePhase* Cur = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(PM, TEXT("mCurrentGamePhase")));
			UFGGamePhase* Tgt = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(PM, TEXT("mTargetGamePhase")));
			PhaseJ->SetNumberField(TEXT("currentIndex"), Cur ? PM->GetGamePhaseIndexFromGamePhase(Cur) : -1);
			PhaseJ->SetStringField(TEXT("currentClass"), Cur ? Cur->GetName() : TEXT(""));
			PhaseJ->SetStringField(TEXT("currentName"), Cur ? McpInternal::ReflectTextField(Cur, TEXT("mDisplayName")).ToString() : TEXT(""));
			PhaseJ->SetNumberField(TEXT("targetIndex"), Tgt ? PM->GetGamePhaseIndexFromGamePhase(Tgt) : -1);
			PhaseJ->SetStringField(TEXT("targetClass"), Tgt ? Tgt->GetName() : TEXT(""));
			PhaseJ->SetStringField(TEXT("targetName"), Tgt ? McpInternal::ReflectTextField(Tgt, TEXT("mDisplayName")).ToString() : TEXT(""));
			PhaseJ->SetBoolField(TEXT("isLastPhaseReached"), PM->IsLastGamePhaseReached());
			PhaseJ->SetBoolField(TEXT("readyToGoToNextPhase"), PM->ReadyToGoToNextGamePhase());
			PhaseJ->SetBoolField(TEXT("isGameCompleted"), McpInternal::ReflectBoolField(PM, TEXT("mIsGameCompleted"), false));

			TArray<FRemainingPhaseCost> Rem;
			PM->GetRemainingPhaseCosts(Rem);
			PhaseJ->SetArrayField(TEXT("remainingCosts"), McpProg::RemainingPhaseCostsToJson(Rem));

			TArray<UFGGamePhase*> AllPhases = UFGGamePhase::GetAllGamePhaseAssetsSorted();
			TArray<TSharedPtr<FJsonValue>> AllArr;
			for (int32 i = 0; i < AllPhases.Num(); ++i)
			{
				AllArr.Add(MakeShared<FJsonValueObject>(McpProg::GamePhaseToJson(AllPhases[i], i)));
			}
			PhaseJ->SetArrayField(TEXT("allPhases"), AllArr);
			Root->SetObjectField(TEXT("phase"), PhaseJ);
		}

		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		if (SM)
		{
			TSharedRef<FJsonObject> HubJ = MakeShared<FJsonObject>();
			AFGBuildableTradingPost* TP = McpProg::FindTradingPost(World);
			HubJ->SetBoolField(TEXT("tradingPostBuilt"), TP != nullptr);
			if (TP)
			{
				HubJ->SetNumberField(TEXT("tradingPostLevel"), TP->GetTradingPostLevel());
				const FVector Loc = TP->GetActorLocation();
				TSharedRef<FJsonObject> Pos = MakeShared<FJsonObject>();
				Pos->SetNumberField(TEXT("x"), Loc.X / 100.0);
				Pos->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				Pos->SetNumberField(TEXT("z"), Loc.Z / 100.0);
				HubJ->SetObjectField(TEXT("location"), Pos);
			}
			HubJ->SetNumberField(TEXT("highestAvailableTechTier"), SM->GetHighestAvailableTechTier());
			HubJ->SetNumberField(TEXT("maxAllowedTechTier"), SM->GetMaxAllowedTechTier());
			HubJ->SetBoolField(TEXT("isShipAtTradingPost"), SM->IsShipAtTradingPost());
			HubJ->SetNumberField(TEXT("timeUntilShipReturn"), SM->GetTimeUntilShipReturn());

			TArray<TSubclassOf<UFGSchematic>> Purchased;
			SM->GetAllPurchasedSchematics(Purchased);
			HubJ->SetNumberField(TEXT("purchasedSchematicsCount"), Purchased.Num());

			if (TSubclassOf<UFGSchematic> Active = McpProg::ActiveSchematicOf(SM))
			{
				TSharedRef<FJsonObject> ActJ = MakeShared<FJsonObject>();
				ActJ->SetStringField(TEXT("class"), Active->GetName());
				ActJ->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(Active).ToString());
				ActJ->SetNumberField(TEXT("tier"), UFGSchematic::GetTechTier(Active));
				ActJ->SetStringField(TEXT("type"), McpProg::SchematicTypeToString(UFGSchematic::GetType(Active)));
				ActJ->SetBoolField(TEXT("isPaidOff"), SM->IsSchematicPaidOff(Active));
				ActJ->SetBoolField(TEXT("purchased"), SM->IsSchematicPurchased(Active));
				ActJ->SetArrayField(TEXT("cost"), McpInternal::AmountsToJson(UFGSchematic::GetCost(Active)));
				ActJ->SetArrayField(TEXT("remainingCost"), McpInternal::AmountsToJson(SM->GetRemainingCostFor(Active)));
				ActJ->SetArrayField(TEXT("paidOffCost"), McpInternal::AmountsToJson(SM->GetPaidOffCostFor(Active)));
				HubJ->SetObjectField(TEXT("activeSchematic"), ActJ);
			}
			else
			{
				HubJ->SetField(TEXT("activeSchematic"), MakeShared<FJsonValueNull>());
			}
			Root->SetObjectField(TEXT("hub"), HubJ);
		}

		Root->SetObjectField(TEXT("spaceElevator"), McpProg::SpaceElevatorToJson(McpProg::FindSpaceElevator(World), PM));

		AFGResearchManager* RM = AFGResearchManager::Get(World);
		if (RM)
		{
			TSharedRef<FJsonObject> MamJ = MakeShared<FJsonObject>();
			MamJ->SetBoolField(TEXT("isActivated"), McpInternal::ReflectBoolField(RM, TEXT("mIsActivated"), false));
			TSubclassOf<UFGSchematic> Ongoing = RM->GetResearchBeingConducted();
			MamJ->SetBoolField(TEXT("isResearching"), Ongoing != nullptr);
			if (Ongoing)
			{
				TSharedRef<FJsonObject> OnJ = MakeShared<FJsonObject>();
				OnJ->SetStringField(TEXT("class"), Ongoing->GetName());
				OnJ->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(Ongoing).ToString());
				OnJ->SetNumberField(TEXT("timeLeft"), RM->GetOngoingResearchTimeLeft(Ongoing));
				MamJ->SetObjectField(TEXT("ongoingSchematic"), OnJ);
			}
			TArray<TSubclassOf<UFGSchematic>> Completed;
			RM->GetAllCompletedResearch(Completed);
			MamJ->SetNumberField(TEXT("completedResearchCount"), Completed.Num());
			TArray<UFGHardDrive*> Drives;
			RM->GetUnclaimedHardDrives(Drives);
			MamJ->SetNumberField(TEXT("unclaimedHardDrivesCount"), Drives.Num());
			Root->SetObjectField(TEXT("mam"), MamJ);
		}

		Result = McpInternal::FinishJson(Root);
	});
	return {false, Result};
}

FMcpToolResult ToolListSchematics(const TSharedPtr<FJsonObject>& Args)
{
	FString TypeFilter = TEXT("all");
	Args->TryGetStringField(TEXT("type"), TypeFilter);
	TypeFilter = McpInternal::LowerUnicode(TypeFilter);

	double TierD = 0;
	const bool bHasTier = Args->TryGetNumberField(TEXT("tier"), TierD);
	const int32 TierFilter = static_cast<int32>(TierD);

	FString StateFilter;
	Args->TryGetStringField(TEXT("state"), StateFilter);
	StateFilter = McpInternal::LowerUnicode(StateFilter);

	FString QueryFilter;
	Args->TryGetStringField(TEXT("query"), QueryFilter);
	QueryFilter = McpInternal::LowerUnicode(QueryFilter);

	bool bIncludeUnlocks = false;
	Args->TryGetBoolField(TEXT("include_unlocks"), bIncludeUnlocks);

	int32 Limit = 100;
	double LimitD = 0;
	if (Args->TryGetNumberField(TEXT("limit"), LimitD)) Limit = FMath::Clamp(static_cast<int32>(LimitD), 1, 1000);

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		if (!SM) { Result = TEXT("{\"error\":\"schematic manager unavailable\"}"); return; }

		TArray<TSubclassOf<UFGSchematic>> All;
		SM->GetAllSchematics(All);

		int32 Matched = 0;
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (TSubclassOf<UFGSchematic> S : All)
		{
			if (!S || !IsValid(S)) continue;
			const FString TypeStr = McpProg::SchematicTypeToString(UFGSchematic::GetType(S));
			if (!TypeFilter.IsEmpty() && TypeFilter != TEXT("all") && TypeStr != TypeFilter) continue;

			const int32 Tier = UFGSchematic::GetTechTier(S);
			if (bHasTier && Tier != TierFilter) continue;

			const FString StateStr = McpProg::SchematicStateToString(UFGSchematic::GetSchematicState(S, World));
			if (!StateFilter.IsEmpty() && StateStr != StateFilter) continue;

			const FString CName = S->GetName();
			const FString DName = UFGSchematic::GetSchematicDisplayName(S).ToString();
			if (!QueryFilter.IsEmpty() && !McpInternal::LowerUnicode(CName).Contains(QueryFilter) && !McpInternal::LowerUnicode(DName).Contains(QueryFilter)) continue;

			++Matched;
			if (Arr.Num() >= Limit) continue;

			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("class"), CName);
			J->SetStringField(TEXT("name"), DName);
			J->SetStringField(TEXT("type"), TypeStr);
			J->SetNumberField(TEXT("tier"), Tier);
			J->SetStringField(TEXT("state"), StateStr);
			J->SetBoolField(TEXT("purchased"), SM->IsSchematicPurchased(S));
			J->SetBoolField(TEXT("isPaidOff"), SM->IsSchematicPaidOff(S));
			J->SetNumberField(TEXT("timeToComplete"), UFGSchematic::GetTimeToComplete(S));
			J->SetArrayField(TEXT("cost"), McpInternal::AmountsToJson(UFGSchematic::GetCost(S)));
			J->SetArrayField(TEXT("remainingCost"), McpInternal::AmountsToJson(SM->GetRemainingCostFor(S)));
			J->SetArrayField(TEXT("paidOffCost"), McpInternal::AmountsToJson(SM->GetPaidOffCostFor(S)));
			if (bIncludeUnlocks)
			{
				J->SetArrayField(TEXT("unlocks"), McpProg::UnlockedRecipesOfSchematic(S));
			}
			Arr.Add(MakeShared<FJsonValueObject>(J));
		}

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetNumberField(TEXT("totalMatched"), Matched);
		Root->SetNumberField(TEXT("returned"), Arr.Num());
		Root->SetArrayField(TEXT("schematics"), Arr);
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

FMcpToolResult ToolSelectMilestone(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	if (!Args->TryGetStringField(TEXT("schematic"), Query) || Query.IsEmpty())
	{
		return {true, TEXT("{\"error\":\"schematic required\"}")};
	}
	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		if (!SM) { Result = TEXT("{\"error\":\"schematic manager unavailable\"}"); return; }

		TArray<FString> Near;
		TSubclassOf<UFGSchematic> Target = McpProg::ResolveSchematic(SM, Query, true, Near);
		if (!Target)
		{
			TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
			Err->SetStringField(TEXT("error"), TEXT("schematic not found"));
			TArray<TSharedPtr<FJsonValue>> NJ;
			for (const FString& N : Near) NJ.Add(MakeShared<FJsonValueString>(N));
			Err->SetArrayField(TEXT("nearMatches"), NJ);
			Result = McpInternal::FinishJson(Err);
			return;
		}
		const bool bCanSet = SM->CanSetAsActiveSchematic(Target);
		const bool bOk = SM->SetActiveSchematic(Target);
		const bool bIsActive = (McpProg::ActiveSchematicOf(SM) == Target);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), bOk || bIsActive);
		Root->SetStringField(TEXT("class"), Target->GetName());
		Root->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(Target).ToString());
		Root->SetNumberField(TEXT("tier"), UFGSchematic::GetTechTier(Target));
		Root->SetBoolField(TEXT("canSet"), bCanSet);
		Root->SetBoolField(TEXT("isActive"), bIsActive);
		Root->SetArrayField(TEXT("remainingCost"), McpInternal::AmountsToJson(SM->GetRemainingCostFor(Target)));
		Root->SetArrayField(TEXT("paidOffCost"), McpInternal::AmountsToJson(SM->GetPaidOffCostFor(Target)));
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")) || Result.Contains(TEXT("\"ok\":false")), Result};
}

FMcpToolResult ToolSubmitMilestone(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	Args->TryGetStringField(TEXT("schematic"), Query);
	bool bFromInv = true;
	Args->TryGetBoolField(TEXT("from_player_inventory"), bFromInv);
	bool bLaunch = true;
	Args->TryGetBoolField(TEXT("launch"), bLaunch);

	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args) || (!bFromInv && (Args->HasField(TEXT("charge_from")) || !Wallet.WorkerName.IsEmpty())))
		return {true, TEXT("{\"error\":\"invalid or conflicting payment source\"}")};

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		if (!SM) { Result = TEXT("{\"error\":\"schematic manager unavailable\"}"); return; }

		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;

		TSubclassOf<UFGSchematic> Target = nullptr;
		if (!Query.IsEmpty())
		{
			TArray<FString> Near;
			Target = McpProg::ResolveSchematic(SM, Query, true, Near);
		}
		else
		{
			Target = McpProg::ActiveSchematicOf(SM);
		}
		if (!Target)
		{
			Result = TEXT("{\"error\":\"no target or active schematic\"}");
			return;
		}
		bool bPurchased = SM->IsSchematicPurchased(Target);
		if (!bPurchased && bFromInv)
		{
			if (!McpProg::FindTradingPost(World))
			{
				Result = TEXT("{\"error\":\"HUB must be built before paying a milestone\"}");
				return;
			}
			if (McpProg::ActiveSchematicOf(SM) != Target && !SM->CanSetAsActiveSchematic(Target))
			{
				Result = TEXT("{\"error\":\"milestone unavailable in current progression\"}");
				return;
			}
		}
		TArray<FItemAmount> Remaining = bPurchased ? TArray<FItemAmount>() : SM->GetRemainingCostFor(Target);
		const TArray<FItemAmount> Charged = McpInternal::MergeAmounts(Remaining);
		if (bFromInv && !Charged.IsEmpty() && (!Wallet.Resolve(World) || !Wallet.Debit(Charged)))
		{
			Result = TEXT("{\"error\":\"selected wallet cannot cover full remaining milestone cost\"}");
			return;
		}
		if (!bPurchased && McpProg::ActiveSchematicOf(SM) != Target) SM->SetActiveSchematic(Target);
		TMap<TSubclassOf<UFGItemDescriptor>, int32> PaidBefore;
		for (const FItemAmount& Line : SM->GetPaidOffCostFor(Target)) PaidBefore.FindOrAdd(Line.ItemClass) += Line.Amount;
		if (!Remaining.IsEmpty()) SM->PayOffOnSchematic(Target, Remaining);
		const bool bPaidOff = SM->IsSchematicPaidOff(Target);
		bPurchased = SM->IsSchematicPurchased(Target);

		int32 RefundedTotal = 0;
		if (bFromInv && !bPurchased && !bPaidOff)
		{
			TMap<TSubclassOf<UFGItemDescriptor>, int32> PaidAfter;
			for (const FItemAmount& Line : SM->GetPaidOffCostFor(Target)) PaidAfter.FindOrAdd(Line.ItemClass) += Line.Amount;
			for (const FItemAmount& Line : Charged)
			{
				const int32 Refund = Line.Amount - FMath::Clamp(PaidAfter.FindRef(Line.ItemClass) - PaidBefore.FindRef(Line.ItemClass), 0, Line.Amount);
				if (Refund > 0) RefundedTotal += Wallet.Credit(FInventoryStack(Refund, Line.ItemClass));
			}
		}

		bool bLaunched = false;
		if (bLaunch && bPaidOff && !bPurchased && SM->IsShipAtTradingPost())
		{
			SM->LaunchShip(Char);
			bLaunched = true;
			bPurchased = SM->IsSchematicPurchased(Target);
		}

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), true);
		Root->SetStringField(TEXT("class"), Target->GetName());
		Root->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(Target).ToString());
		Root->SetNumberField(TEXT("tier"), UFGSchematic::GetTechTier(Target));
		Root->SetBoolField(TEXT("fromPlayerInventory"), bFromInv && Wallet.Mode == TEXT("player"));
		Root->SetStringField(TEXT("chargedFrom"), bFromInv ? Wallet.Mode : TEXT("none"));
		Root->SetBoolField(TEXT("isPaidOff"), bPaidOff);
		Root->SetBoolField(TEXT("purchased"), bPurchased);
		Root->SetBoolField(TEXT("launched"), bLaunched);
		Root->SetBoolField(TEXT("shipAtTradingPost"), SM->IsShipAtTradingPost());
		Root->SetNumberField(TEXT("timeUntilShipReturn"), SM->GetTimeUntilShipReturn());
		Root->SetNumberField(TEXT("refundedItems"), RefundedTotal);
		Root->SetArrayField(TEXT("remainingCost"), McpInternal::AmountsToJson(SM->GetRemainingCostFor(Target)));
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

FMcpToolResult ToolUnlockSchematic(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	const bool bHasSchem = Args->TryGetStringField(TEXT("schematic"), Query) && !Query.IsEmpty();
	double TierD = 0;
	const bool bHasTier = Args->TryGetNumberField(TEXT("tier"), TierD);
	const int32 Tier = static_cast<int32>(TierD);
	if (!bHasSchem && !bHasTier)
	{
		return {true, TEXT("{\"error\":\"schematic or tier required\"}")};
	}

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		if (!SM) { Result = TEXT("{\"error\":\"schematic manager unavailable\"}"); return; }
		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;

		TArray<TSubclassOf<UFGSchematic>> Before;
		SM->GetAllPurchasedSchematics(Before);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		if (bHasSchem)
		{
			TArray<FString> Near;
			TSubclassOf<UFGSchematic> Target = McpProg::ResolveSchematic(SM, Query, false, Near);
			if (!Target)
			{
				Result = TEXT("{\"error\":\"schematic not found\"}");
				return;
			}
			SM->GiveAccessToSchematic(Target, Char);
			Root->SetStringField(TEXT("schematicClass"), Target->GetName());
			Root->SetStringField(TEXT("schematicName"), UFGSchematic::GetSchematicDisplayName(Target).ToString());
			Root->SetBoolField(TEXT("purchased"), SM->IsSchematicPurchased(Target));
		}
		if (bHasTier)
		{
			SM->UnlockSchematicsUpToTier(Tier + 1);
			TArray<TSubclassOf<UFGSchematic>> TierHub;
			SM->GetHubSchematicsForTier(Tier, TierHub);
			for (TSubclassOf<UFGSchematic> S : TierHub)
			{
				if (S && !SM->IsSchematicPurchased(S))
				{
					SM->GiveAccessToSchematic(S, Char);
				}
			}
			Root->SetNumberField(TEXT("unlockedUpToTier"), Tier);
		}

		TArray<TSubclassOf<UFGSchematic>> After;
		SM->GetAllPurchasedSchematics(After);
		Root->SetBoolField(TEXT("ok"), true);
		Root->SetNumberField(TEXT("newlyPurchasedCount"), FMath::Max(0, After.Num() - Before.Num()));
		Root->SetNumberField(TEXT("totalPurchasedCount"), After.Num());
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

FMcpToolResult ToolGetSpaceElevator(const TSharedPtr<FJsonObject>&)
{
	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGGamePhaseManager* PM = AFGGamePhaseManager::Get(World);
		AFGBuildableSpaceElevator* Elev = McpProg::FindSpaceElevator(World);
		Result = McpInternal::FinishJson(McpProg::SpaceElevatorToJson(Elev, PM));
	});
	return {false, Result};
}

FMcpToolResult ToolSubmitSpaceElevator(const TSharedPtr<FJsonObject>& Args)
{
	bool bFromInv = true;
	Args->TryGetBoolField(TEXT("from_player_inventory"), bFromInv);
	bool bPayRemaining = true;
	Args->TryGetBoolField(TEXT("pay_remaining"), bPayRemaining);
	bool bLaunch = true;
	Args->TryGetBoolField(TEXT("launch"), bLaunch);
	bool bCompleteFinal = false;
	Args->TryGetBoolField(TEXT("complete_final"), bCompleteFinal);

	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args) || (!bFromInv && (Args->HasField(TEXT("charge_from")) || !Wallet.WorkerName.IsEmpty())))
		return {true, TEXT("{\"error\":\"invalid or conflicting payment source\"}")};

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGGamePhaseManager* PM = AFGGamePhaseManager::Get(World);
		AFGBuildableSpaceElevator* Elev = McpProg::FindSpaceElevator(World);
		if (!PM) { Result = TEXT("{\"error\":\"phase manager unavailable\"}"); return; }
		if (!Elev) { Result = TEXT("{\"error\":\"space elevator not built\"}"); return; }

		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);

		UFGGamePhase* CurBefore = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(PM, TEXT("mCurrentGamePhase")));
		const int32 PhaseBefore = CurBefore ? PM->GetGamePhaseIndexFromGamePhase(CurBefore) : -1;

		int32 PaidTotal = 0;
		TArray<FRemainingPhaseCost> Rem;
		if (bPayRemaining) PM->GetRemainingPhaseCosts(Rem);
		TArray<FItemAmount> Cost;
		for (const FRemainingPhaseCost& Line : Rem)
		{
			if (Line.ItemClass && Line.RemainingCost > 0) Cost.Emplace(Line.ItemClass, Line.RemainingCost);
		}
		if (bFromInv && !Cost.IsEmpty() && (!Wallet.Resolve(World) || !Wallet.Debit(Cost)))
		{
			Result = TEXT("{\"error\":\"selected wallet cannot cover full remaining phase cost\"}");
			return;
		}
		for (const FItemAmount& Line : Cost)
		{
			const int32 Paid = PM->PayOffOnTargetGamePhase(Line);
			PaidTotal += Paid;
			if (bFromInv && Paid < Line.Amount) Wallet.Credit(FInventoryStack(Line.Amount - Paid, Line.ItemClass));
		}

		bool bLaunched = false;
		if (bLaunch && (Elev->IsReadyToUpgrade() || PM->ReadyToGoToNextGamePhase()))
		{
			Elev->SetSpaceElevatorState(ESES_Seal, PC);
			Elev->SetSpaceElevatorState(ESES_Send, PC);
			Elev->UpgradeTowTruck();
			bLaunched = true;
		}

		const bool bReachedLastPhase = PM->IsLastGamePhaseReached();
		if (bCompleteFinal && bReachedLastPhase &&
			!McpInternal::ReflectBoolField(PM, TEXT("mIsGameCompleted"), false))
		{
			PM->SetGameIsCompleted(false);
		}

		UFGGamePhase* CurAfter = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(PM, TEXT("mCurrentGamePhase")));
		const int32 PhaseAfter = CurAfter ? PM->GetGamePhaseIndexFromGamePhase(CurAfter) : -1;
		const uint8 St = McpInternal::ReflectByteField(Elev, TEXT("mSpaceElevatorState"), 0);
		TArray<FRemainingPhaseCost> RemAfter;
		PM->GetRemainingPhaseCosts(RemAfter);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), true);
		Root->SetNumberField(TEXT("phaseBefore"), PhaseBefore);
		Root->SetNumberField(TEXT("phaseAfter"), PhaseAfter);
		Root->SetNumberField(TEXT("paidTotal"), PaidTotal);
		Root->SetBoolField(TEXT("launched"), bLaunched);
		Root->SetStringField(TEXT("state"), McpProg::SpaceElevatorStateToString(St));
		Root->SetBoolField(TEXT("isReadyToUpgrade"), Elev->IsReadyToUpgrade());
		Root->SetBoolField(TEXT("isFullyUpgraded"), Elev->IsFullyUpgraded());
		Root->SetNumberField(TEXT("upgradeTimer"), Elev->GetSpaceElevatorUpgradeTimer());
		Root->SetBoolField(TEXT("isLastPhaseReached"), bReachedLastPhase);
		Root->SetBoolField(TEXT("isGameCompleted"), McpInternal::ReflectBoolField(PM, TEXT("mIsGameCompleted"), false));
		Root->SetArrayField(TEXT("remainingCosts"), McpProg::RemainingPhaseCostsToJson(RemAfter));
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

FMcpToolResult ToolGetMamStatus(const TSharedPtr<FJsonObject>& Args)
{
	FString TreeFilter;
	Args->TryGetStringField(TEXT("tree"), TreeFilter);
	TreeFilter = McpInternal::LowerUnicode(TreeFilter);
	bool bIncludeNodes = true;
	Args->TryGetBoolField(TEXT("include_nodes"), bIncludeNodes);

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGResearchManager* RM = AFGResearchManager::Get(World);
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		if (!RM || !SM) { Result = TEXT("{\"error\":\"research/schematic manager unavailable\"}"); return; }

		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		UFGInventoryComponent* Inv = Char ? Char->GetInventory() : nullptr;

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("isActivated"), McpInternal::ReflectBoolField(RM, TEXT("mIsActivated"), false));
		TSubclassOf<UFGSchematic> Ongoing = RM->GetResearchBeingConducted();
		if (Ongoing)
		{
			TSharedRef<FJsonObject> OnJ = MakeShared<FJsonObject>();
			OnJ->SetStringField(TEXT("class"), Ongoing->GetName());
			OnJ->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(Ongoing).ToString());
			OnJ->SetNumberField(TEXT("timeLeft"), RM->GetOngoingResearchTimeLeft(Ongoing));
			Root->SetObjectField(TEXT("ongoingResearch"), OnJ);
		}
		else
		{
			Root->SetField(TEXT("ongoingResearch"), MakeShared<FJsonValueNull>());
		}

		TArray<TSubclassOf<UFGResearchTree>> Trees;
		RM->GetAllResearchTrees(Trees);
		TArray<TSharedPtr<FJsonValue>> TreesArr;
		for (TSubclassOf<UFGResearchTree> T : Trees)
		{
			if (!T || !IsValid(T)) continue;
			const FString CName = T->GetName();
			const FString DName = UFGResearchTree::GetDisplayName(T).ToString();
			const FString PreName = UFGResearchTree::GetPreUnlockDisplayName(T).ToString();
			if (!TreeFilter.IsEmpty() && !McpInternal::LowerUnicode(CName).Contains(TreeFilter) && !McpInternal::LowerUnicode(DName).Contains(TreeFilter) && !McpInternal::LowerUnicode(PreName).Contains(TreeFilter))
			{
				continue;
			}
			const UFGResearchTree* CDO = T.GetDefaultObject();
			const bool bIsEvent = CDO ? McpInternal::ReflectBoolField(const_cast<UFGResearchTree*>(CDO), TEXT("mIsEventTree"), false) : false;

			TSharedRef<FJsonObject> TJ = MakeShared<FJsonObject>();
			TJ->SetStringField(TEXT("class"), CName);
			TJ->SetStringField(TEXT("name"), DName);
			TJ->SetStringField(TEXT("preUnlockName"), PreName);
			TJ->SetStringField(TEXT("status"), McpProg::ResearchTreeStatusToString(UFGResearchTree::GetResearchTreeStatus(T, World)));
			TJ->SetBoolField(TEXT("isUnlocked"), RM->IsResesearchTreeUnlocked(T));
			TJ->SetBoolField(TEXT("isEventTree"), bIsEvent);
			TJ->SetBoolField(TEXT("isFullyResearched"), AFGResearchManager::IsTreeFullyResearched(World, T, nullptr));

			if (bIncludeNodes)
			{
				TArray<UFGResearchTreeNode*> Nodes = UFGResearchTree::GetNodes(T);
				TArray<TSharedPtr<FJsonValue>> NodesArr;
				for (UFGResearchTreeNode* N : Nodes)
				{
					if (!IsValid(N)) continue;
					TSubclassOf<UFGSchematic> S = N->GetNodeSchematic();
					if (!S || !IsValid(S)) continue;
					TSharedRef<FJsonObject> NJ = MakeShared<FJsonObject>();
					NJ->SetStringField(TEXT("schematicClass"), S->GetName());
					NJ->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(S).ToString());
					NJ->SetStringField(TEXT("state"), McpProg::SchematicStateToString(UFGSchematic::GetSchematicState(S, World)));
					NJ->SetBoolField(TEXT("purchased"), SM->IsSchematicPurchased(S));
					NJ->SetNumberField(TEXT("timeToComplete"), UFGSchematic::GetTimeToComplete(S));
					NJ->SetBoolField(TEXT("canInitiate"), RM->CanResearchBeInitiated(S));
					NJ->SetBoolField(TEXT("isResearching"), RM->IsResearchBeingConducted(S));
					NJ->SetBoolField(TEXT("isComplete"), RM->IsResearchComplete(S));
					NJ->SetNumberField(TEXT("timeLeft"), RM->GetOngoingResearchTimeLeft(S));
					NJ->SetBoolField(TEXT("canAfford"), Inv ? RM->CanAffordResearch(Inv, S) : false);
					NJ->SetArrayField(TEXT("cost"), McpInternal::AmountsToJson(UFGSchematic::GetCost(S)));
					NodesArr.Add(MakeShared<FJsonValueObject>(NJ));
				}
				TJ->SetNumberField(TEXT("nodeCount"), NodesArr.Num());
				TJ->SetArrayField(TEXT("nodes"), NodesArr);
			}
			TreesArr.Add(MakeShared<FJsonValueObject>(TJ));
		}
		Root->SetNumberField(TEXT("treeCount"), TreesArr.Num());
		Root->SetArrayField(TEXT("trees"), TreesArr);

		TArray<TSubclassOf<UFGSchematic>> Completed;
		RM->GetAllCompletedResearch(Completed);
		TArray<TSharedPtr<FJsonValue>> CompArr;
		for (TSubclassOf<UFGSchematic> S : Completed)
		{
			if (!S) continue;
			TSharedRef<FJsonObject> CJ = MakeShared<FJsonObject>();
			CJ->SetStringField(TEXT("class"), S->GetName());
			CJ->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(S).ToString());
			CompArr.Add(MakeShared<FJsonValueObject>(CJ));
		}
		Root->SetArrayField(TEXT("completedResearch"), CompArr);

		const TArray<McpProg::FHardDriveEntry> Drives = McpProg::InspectHardDrives(RM);
		TArray<TSharedPtr<FJsonValue>> DrivesArr;
		for (const McpProg::FHardDriveEntry& E : Drives)
		{
			DrivesArr.Add(MakeShared<FJsonValueObject>(McpProg::HardDriveEntryToJson(E)));
		}
		Root->SetArrayField(TEXT("unclaimedHardDrives"), DrivesArr);
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

namespace
{
	// The inventory-paying entry point accepts only a controller. The native
	// timer entry point is protected and takes the same research arguments.
	class FMcpWorkerResearchAccess : public AFGResearchManager
	{
	public:
		static auto Starter() { return &FMcpWorkerResearchAccess::StartResearch; }
	};
}

FMcpToolResult ToolStartMamResearch(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	if (!Args->TryGetStringField(TEXT("schematic"), Query) || Query.IsEmpty())
	{
		return {true, TEXT("{\"error\":\"schematic required\"}")};
	}
	FString TreeFilter;
	Args->TryGetStringField(TEXT("tree"), TreeFilter);
	TreeFilter = McpInternal::LowerUnicode(TreeFilter);

	McpInternal::FWallet Wallet;
	if (!Wallet.Read(Args)) return {true, TEXT("{\"error\":\"invalid charge_from or storage coordinates\"}")};
	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGResearchManager* RM = AFGResearchManager::Get(World);
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		AFGPlayerController* FGPC = Cast<AFGPlayerController>(UGameplayStatics::GetPlayerController(World, 0));
		AFGCharacterPlayer* Char = FGPC ? Cast<AFGCharacterPlayer>(FGPC->GetPawn()) : nullptr;
		if (!RM || !SM || !FGPC || !Char || !Wallet.Resolve(World))
		{
			Result = TEXT("{\"error\":\"research manager, player controller, or inventory unavailable\"}");
			return;
		}

		const FString Q = McpInternal::LowerUnicode(Query);
		TSubclassOf<UFGSchematic> MatchedS = nullptr;
		TSubclassOf<UFGResearchTree> MatchedT = nullptr;
		bool bExact = false;

		TArray<TSubclassOf<UFGResearchTree>> Trees;
		RM->GetAllResearchTrees(Trees);
		for (TSubclassOf<UFGResearchTree> T : Trees)
		{
			if (!T || !IsValid(T)) continue;
			const FString TClass = McpInternal::LowerUnicode(T->GetName());
			const FString TName = McpInternal::LowerUnicode(UFGResearchTree::GetDisplayName(T).ToString());
			if (!TreeFilter.IsEmpty() && !TClass.Contains(TreeFilter) && !TName.Contains(TreeFilter)) continue;

			for (UFGResearchTreeNode* N : UFGResearchTree::GetNodes(T))
			{
				if (!IsValid(N)) continue;
				TSubclassOf<UFGSchematic> S = N->GetNodeSchematic();
				if (!S || !IsValid(S)) continue;
				const FString SC = McpInternal::LowerUnicode(S->GetName());
				const FString SN = McpInternal::LowerUnicode(UFGSchematic::GetSchematicDisplayName(S).ToString());
				if (SC == Q || SN == Q)
				{
					MatchedS = S; MatchedT = T; bExact = true; break;
				}
				if (!MatchedS && (SC.Contains(Q) || SN.Contains(Q)))
				{
					MatchedS = S; MatchedT = T;
				}
			}
			if (bExact) break;
		}

		if (!MatchedS)
		{
			TArray<TSubclassOf<UFGSchematic>> HardDrives;
			SM->GetAllSchematicsOfType(ESchematicType::EST_HardDrive, HardDrives);
			for (TSubclassOf<UFGSchematic> S : HardDrives)
			{
				if (!S || !IsValid(S)) continue;
				const FString SC = McpInternal::LowerUnicode(S->GetName());
				const FString SN = McpInternal::LowerUnicode(UFGSchematic::GetSchematicDisplayName(S).ToString());
				if (SC == Q || SN == Q || (!MatchedS && (SC.Contains(Q) || SN.Contains(Q))))
				{
					MatchedS = S;
					MatchedT = nullptr;
					if (SC == Q || SN == Q) break;
				}
			}
		}

		if (!MatchedS)
		{
			Result = TEXT("{\"error\":\"MAM research schematic not found\"}");
			return;
		}

		const bool bCanInit = RM->CanResearchBeInitiated(MatchedS);
		const TArray<FItemAmount> Cost = UFGSchematic::GetCost(MatchedS);
		const bool bCanAfford = Wallet.CanPay(Cost);
		if (!bCanInit || !bCanAfford)
		{
			TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
			Err->SetStringField(TEXT("error"), TEXT("research cannot be initiated"));
			Err->SetStringField(TEXT("schematic"), MatchedS->GetName());
			Err->SetBoolField(TEXT("canInitiate"), bCanInit);
			Err->SetBoolField(TEXT("canAfford"), bCanAfford);
			Err->SetBoolField(TEXT("treeUnlocked"), MatchedT ? RM->IsResesearchTreeUnlocked(MatchedT) : true);
			Err->SetArrayField(TEXT("cost"), McpInternal::AmountsToJson(UFGSchematic::GetCost(MatchedS)));
			Result = McpInternal::FinishJson(Err);
			return;
		}

		if (!Wallet.WorkerName.IsEmpty())
		{
			if (!McpInternal::ReflectBoolField(RM, TEXT("mIsActivated"))
				|| (MatchedT && !RM->IsResesearchTreeUnlocked(MatchedT)) || !Wallet.Debit(Cost))
			{
				Result = TEXT("{\"error\":\"research tree or worker payment unavailable\"}");
				return;
			}
			(RM->*FMcpWorkerResearchAccess::Starter())(FGPC, MatchedS, MatchedT);
			if (!RM->IsResearchBeingConducted(MatchedS) && !RM->IsResearchComplete(MatchedS)) Wallet.Refund(Cost);
		}
		else if (!McpInternal::WithPlayerWallet(World, Char, Wallet, Cost, [&](UFGInventoryComponent* Payment)
		{
			if (RM->CanAffordResearch(Payment, MatchedS)) RM->InitiateResearch(FGPC, MatchedS, MatchedT);
		}))
		{
			Result = TEXT("{\"error\":\"research payment source unavailable\"}");
			return;
		}
		const bool bResearching = RM->IsResearchBeingConducted(MatchedS);
		const bool bComplete = RM->IsResearchComplete(MatchedS);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), bResearching || bComplete);
		Root->SetStringField(TEXT("schematicClass"), MatchedS->GetName());
		Root->SetStringField(TEXT("schematicName"), UFGSchematic::GetSchematicDisplayName(MatchedS).ToString());
		Root->SetStringField(TEXT("tree"), MatchedT ? MatchedT->GetName() : TEXT(""));
		Root->SetBoolField(TEXT("isResearching"), bResearching);
		Root->SetBoolField(TEXT("isComplete"), bComplete);
		Root->SetNumberField(TEXT("timeLeft"), RM->GetOngoingResearchTimeLeft(MatchedS));
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")) || Result.Contains(TEXT("\"ok\":false")), Result};
}

FMcpToolResult ToolClaimMamResearch(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	Args->TryGetStringField(TEXT("schematic"), Query);
	bool bFinishNow = false;
	Args->TryGetBoolField(TEXT("finish_now"), bFinishNow);

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGResearchManager* RM = AFGResearchManager::Get(World);
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		AFGPlayerController* FGPC = Cast<AFGPlayerController>(UGameplayStatics::GetPlayerController(World, 0));
		if (!RM || !SM || !FGPC) { Result = TEXT("{\"error\":\"research/schematic manager or PC unavailable\"}"); return; }

		TSubclassOf<UFGSchematic> Target = nullptr;
		if (!Query.IsEmpty())
		{
			TArray<FString> Near;
			Target = McpProg::ResolveSchematic(SM, Query, false, Near);
		}
		else
		{
			TArray<TSubclassOf<UFGSchematic>> Completed;
			RM->GetAllCompletedResearch(Completed);
			if (Completed.Num() > 0) Target = Completed[0];
			else Target = RM->GetResearchBeingConducted();
		}
		if (!Target)
		{
			Result = TEXT("{\"error\":\"no completed or ongoing research found\"}");
			return;
		}

		bool bFinishedEarly = false;
		if (bFinishNow && RM->IsResearchBeingConducted(Target))
		{
			bFinishedEarly = McpProg::InvokeResearchTimerComplete(RM, Target);
		}

		const bool bCompleteBefore = RM->IsResearchComplete(Target);
		if (bCompleteBefore)
		{
			RM->ClaimResearchResults(FGPC, Target);
		}

		TArray<UFGHardDrive*> Drives;
		RM->GetUnclaimedHardDrives(Drives);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), bCompleteBefore || SM->IsSchematicPurchased(Target));
		Root->SetStringField(TEXT("schematicClass"), Target->GetName());
		Root->SetStringField(TEXT("schematicName"), UFGSchematic::GetSchematicDisplayName(Target).ToString());
		Root->SetBoolField(TEXT("finishedEarly"), bFinishedEarly);
		Root->SetBoolField(TEXT("isComplete"), bCompleteBefore);
		Root->SetBoolField(TEXT("isStillResearching"), RM->IsResearchBeingConducted(Target));
		Root->SetNumberField(TEXT("timeLeft"), RM->GetOngoingResearchTimeLeft(Target));
		Root->SetBoolField(TEXT("purchased"), SM->IsSchematicPurchased(Target));
		Root->SetNumberField(TEXT("unclaimedHardDrivesCount"), Drives.Num());
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")) || Result.Contains(TEXT("\"ok\":false")), Result};
}

FMcpToolResult ToolUnlockMamTree(const TSharedPtr<FJsonObject>& Args)
{
	FString TreeFilter;
	if (!Args->TryGetStringField(TEXT("tree"), TreeFilter) || TreeFilter.IsEmpty())
	{
		return {true, TEXT("{\"error\":\"tree required (name/class substring or 'all')\"}")};
	}
	TreeFilter = McpInternal::LowerUnicode(TreeFilter);
	bool bUnlockNodes = false;
	Args->TryGetBoolField(TEXT("unlock_all_nodes"), bUnlockNodes);

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGResearchManager* RM = AFGResearchManager::Get(World);
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		if (!RM || !SM) { Result = TEXT("{\"error\":\"research/schematic manager unavailable\"}"); return; }

		const bool bAll = (TreeFilter == TEXT("all"));
		if (bAll)
		{
			RM->UnlockAllResearchTrees();
		}

		TArray<TSubclassOf<UFGResearchTree>> Trees;
		RM->GetAllResearchTrees(Trees);
		TArray<TSharedPtr<FJsonValue>> UnlockedNames;
		int32 SchemCount = 0;

		for (TSubclassOf<UFGResearchTree> T : Trees)
		{
			if (!T || !IsValid(T)) continue;
			const FString CName = T->GetName();
			const FString DName = UFGResearchTree::GetDisplayName(T).ToString();
			const UFGResearchTree* CDO = T.GetDefaultObject();
			const bool bIsEvent = CDO ? McpInternal::ReflectBoolField(const_cast<UFGResearchTree*>(CDO), TEXT("mIsEventTree"), false) : false;

			if (!bAll)
			{
				if (!McpInternal::LowerUnicode(CName).Contains(TreeFilter) && !McpInternal::LowerUnicode(DName).Contains(TreeFilter)) continue;
				RM->UnlockResearchTree(T);
			}
			else if (bIsEvent)
			{
				continue;
			}
			UnlockedNames.Add(MakeShared<FJsonValueString>(CName));

			if (bUnlockNodes)
			{
				for (UFGResearchTreeNode* N : UFGResearchTree::GetNodes(T))
				{
					if (!IsValid(N)) continue;
					TSubclassOf<UFGSchematic> S = N->GetNodeSchematic();
					if (S && !SM->IsSchematicPurchased(S))
					{
						SM->GiveAccessToSchematic(S, Char);
						if (SM->IsSchematicPurchased(S)) ++SchemCount;
					}
				}
			}
		}

		if (UnlockedNames.Num() == 0)
		{
			Result = TEXT("{\"error\":\"no matching research tree found\"}");
			return;
		}
		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), true);
		Root->SetArrayField(TEXT("unlockedTrees"), UnlockedNames);
		Root->SetNumberField(TEXT("unlockedSchematicsCount"), SchemCount);
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

FMcpToolResult ToolListHardDrives(const TSharedPtr<FJsonObject>&)
{
	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGResearchManager* RM = World ? AFGResearchManager::Get(World) : nullptr;
		if (!RM) { Result = TEXT("{\"error\":\"research manager unavailable\"}"); return; }

		const TArray<McpProg::FHardDriveEntry> Drives = McpProg::InspectHardDrives(RM);
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (const McpProg::FHardDriveEntry& E : Drives)
		{
			Arr.Add(MakeShared<FJsonValueObject>(McpProg::HardDriveEntryToJson(E)));
		}

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetNumberField(TEXT("count"), Arr.Num());
		Root->SetBoolField(TEXT("canRerollAny"), McpInternal::ReflectBoolField(RM, TEXT("mCanRerollHardDrives"), false));
		TSubclassOf<UFGSchematic> Ongoing = RM->GetResearchBeingConducted();
		const bool bScanning = Ongoing && UFGSchematic::GetType(Ongoing) == ESchematicType::EST_HardDrive;
		Root->SetBoolField(TEXT("isScanning"), bScanning);
		if (bScanning)
		{
			Root->SetStringField(TEXT("scanningSchematic"), Ongoing->GetName());
			Root->SetNumberField(TEXT("scanTimeLeft"), RM->GetOngoingResearchTimeLeft(Ongoing));
		}
		Root->SetArrayField(TEXT("hardDrives"), Arr);
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

FMcpToolResult ToolClaimHardDrive(const TSharedPtr<FJsonObject>& Args)
{
	FString SchematicQuery;
	if (!Args->TryGetStringField(TEXT("schematic"), SchematicQuery) || SchematicQuery.TrimStartAndEnd().IsEmpty())
	{
		return {true, TEXT("{\"error\":\"schematic (offered alternate schematic or recipe name/class) required\"}")};
	}
	double IdD = 0.0, IndexD = 0.0;
	const bool bHasId = Args->TryGetNumberField(TEXT("hard_drive_id"), IdD);
	const bool bHasIndex = Args->TryGetNumberField(TEXT("index"), IndexD);
	const int32 ReqId = FMath::RoundToInt(IdD);
	const int32 ReqIndex = FMath::RoundToInt(IndexD);

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGResearchManager* RM = World ? AFGResearchManager::Get(World) : nullptr;
		AFGSchematicManager* SM = World ? AFGSchematicManager::Get(World) : nullptr;
		AFGPlayerController* FGPC = World ? Cast<AFGPlayerController>(UGameplayStatics::GetPlayerController(World, 0)) : nullptr;
		if (!RM || !SM || !FGPC) { Result = TEXT("{\"error\":\"research/schematic manager or player controller unavailable\"}"); return; }

		const TArray<McpProg::FHardDriveEntry> Drives = McpProg::InspectHardDrives(RM);
		if (Drives.IsEmpty())
		{
			Result = TEXT("{\"error\":\"no unclaimed hard drives available\"}");
			return;
		}

		const McpProg::FHardDriveEntry* Selected = nullptr;
		TSubclassOf<UFGSchematic> Chosen = nullptr;

		if (bHasId || bHasIndex)
		{
			for (const McpProg::FHardDriveEntry& E : Drives)
			{
				if ((bHasId && E.HardDriveId == ReqId) || (!bHasId && bHasIndex && E.Index == ReqIndex))
				{
					Selected = &E;
					break;
				}
			}
			if (!Selected)
			{
				Result = TEXT("{\"error\":\"hard drive not found; call list_hard_drives to see valid index and hardDriveId values\"}");
				return;
			}
			Chosen = McpProg::MatchOfferedHardDriveSchematic(Selected->Schematics, SchematicQuery);
			if (!Chosen)
			{
				TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
				Err->SetStringField(TEXT("error"), TEXT("schematic is not offered by this hard drive"));
				Err->SetNumberField(TEXT("index"), Selected->Index);
				Err->SetNumberField(TEXT("hardDriveId"), Selected->HardDriveId);
				Err->SetArrayField(TEXT("offered"), McpProg::HardDriveSchematicsToJson(Selected->Schematics));
				Result = McpInternal::FinishJson(Err);
				return;
			}
		}
		else
		{
			int32 DriveMatches = 0;
			for (const McpProg::FHardDriveEntry& E : Drives)
			{
				if (TSubclassOf<UFGSchematic> M = McpProg::MatchOfferedHardDriveSchematic(E.Schematics, SchematicQuery))
				{
					Selected = &E;
					Chosen = M;
					++DriveMatches;
				}
			}
			if (DriveMatches == 0)
			{
				Result = TEXT("{\"error\":\"schematic is not offered by any unclaimed hard drive\"}");
				return;
			}
			if (DriveMatches > 1)
			{
				Result = TEXT("{\"error\":\"multiple unclaimed hard drives match schematic; specify hard_drive_id or index\"}");
				return;
			}
		}

		// Defense-in-depth: confirm Chosen is strictly in the live offered set before claiming.
		TArray<TSubclassOf<UFGSchematic>> LiveOffered;
		Selected->Object->GetSchematics(LiveOffered);
		if (!LiveOffered.Contains(Chosen))
		{
			Result = TEXT("{\"error\":\"schematic is not in the hard drive's live offered list\"}");
			return;
		}

		const int32 ClaimedDriveId = Selected->HardDriveId;
		const int32 ClaimedDriveIndex = Selected->Index;
		// Invoke the game's real MAM UI hard-drive claim path.
		Selected->Object->ClaimSchematic(FGPC, Chosen);

		const bool bPurchased = SM->IsSchematicPurchased(Chosen);
		TArray<UFGHardDrive*> Remaining;
		RM->GetUnclaimedHardDrives(Remaining);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), bPurchased);
		if (!bPurchased) Root->SetStringField(TEXT("error"), TEXT("hard drive claim did not unlock the selected schematic"));
		Root->SetNumberField(TEXT("index"), ClaimedDriveIndex);
		Root->SetNumberField(TEXT("hardDriveId"), ClaimedDriveId);
		Root->SetStringField(TEXT("claimedClass"), Chosen->GetName());
		Root->SetStringField(TEXT("claimedName"), UFGSchematic::GetSchematicDisplayName(Chosen).ToString());
		Root->SetArrayField(TEXT("recipes"), McpProg::UnlockedRecipesOfSchematic(Chosen));
		Root->SetBoolField(TEXT("purchased"), bPurchased);
		Root->SetNumberField(TEXT("remainingUnclaimed"), Remaining.Num());
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")) || Result.Contains(TEXT("\"ok\":false")), Result};
}

FMcpToolResult ToolRescanHardDrive(const TSharedPtr<FJsonObject>& Args)
{
	double IdD = 0.0, IndexD = 0.0;
	const bool bHasId = Args->TryGetNumberField(TEXT("hard_drive_id"), IdD);
	const bool bHasIndex = Args->TryGetNumberField(TEXT("index"), IndexD);
	if (!bHasId && !bHasIndex)
	{
		return {true, TEXT("{\"error\":\"hard_drive_id or index required\"}")};
	}
	const int32 ReqId = FMath::RoundToInt(IdD);
	const int32 ReqIndex = FMath::RoundToInt(IndexD);

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGResearchManager* RM = World ? AFGResearchManager::Get(World) : nullptr;
		AFGPlayerController* FGPC = World ? Cast<AFGPlayerController>(UGameplayStatics::GetPlayerController(World, 0)) : nullptr;
		if (!RM || !FGPC) { Result = TEXT("{\"error\":\"research manager or player controller unavailable\"}"); return; }

		const TArray<McpProg::FHardDriveEntry> Drives = McpProg::InspectHardDrives(RM);
		const McpProg::FHardDriveEntry* Selected = nullptr;
		for (const McpProg::FHardDriveEntry& E : Drives)
		{
			if ((bHasId && E.HardDriveId == ReqId) || (!bHasId && bHasIndex && E.Index == ReqIndex))
			{
				Selected = &E;
				break;
			}
		}
		if (!Selected)
		{
			Result = TEXT("{\"error\":\"hard drive not found; call list_hard_drives to see valid index and hardDriveId values\"}");
			return;
		}
		if (!Selected->Object->HasReroll())
		{
			TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
			Err->SetStringField(TEXT("error"), TEXT("hard drive has already been rescanned (vanilla limit: 1 rescan per drive)"));
			Err->SetNumberField(TEXT("index"), Selected->Index);
			Err->SetNumberField(TEXT("hardDriveId"), Selected->HardDriveId);
			Err->SetBoolField(TEXT("hasReroll"), false);
			Err->SetNumberField(TEXT("rerollsExecuted"), Selected->RerollsExecuted);
			Result = McpInternal::FinishJson(Err);
			return;
		}
		if (!Selected->Object->CanReroll())
		{
			TSharedRef<FJsonObject> Err = MakeShared<FJsonObject>();
			Err->SetStringField(TEXT("error"), TEXT("cannot rescan hard drive (no other alternate recipes available in pool)"));
			Err->SetNumberField(TEXT("index"), Selected->Index);
			Err->SetNumberField(TEXT("hardDriveId"), Selected->HardDriveId);
			Err->SetBoolField(TEXT("hasReroll"), true);
			Err->SetBoolField(TEXT("canReroll"), false);
			Result = McpInternal::FinishJson(Err);
			return;
		}

		const int32 DriveId = Selected->HardDriveId;
		const int32 DriveIndex = Selected->Index;
		const int32 RerollsBefore = Selected->RerollsExecuted;
		const TArray<TSubclassOf<UFGSchematic>> Previous = Selected->Schematics;

		// Invoke the game's real MAM UI hard-drive reroll path (enforces vanilla 1-rescan rule).
		Selected->Object->Reroll(FGPC);

		// Re-inspect after reroll.
		const TArray<McpProg::FHardDriveEntry> AfterDrives = McpProg::InspectHardDrives(RM);
		const McpProg::FHardDriveEntry* Updated = nullptr;
		for (const McpProg::FHardDriveEntry& E : AfterDrives)
		{
			if (E.HardDriveId == DriveId || (DriveId == INDEX_NONE && E.Index == DriveIndex))
			{
				Updated = &E;
				break;
			}
		}

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		const bool bRerolled = Updated && (Updated->RerollsExecuted > RerollsBefore || !Updated->bHasReroll);
		Root->SetBoolField(TEXT("ok"), bRerolled);
		if (!bRerolled) Root->SetStringField(TEXT("error"), TEXT("hard drive rescan did not execute"));
		Root->SetNumberField(TEXT("index"), Updated ? Updated->Index : DriveIndex);
		Root->SetNumberField(TEXT("hardDriveId"), DriveId);
		Root->SetBoolField(TEXT("hasReroll"), Updated ? Updated->bHasReroll : false);
		Root->SetBoolField(TEXT("canReroll"), Updated ? Updated->bCanReroll : false);
		Root->SetNumberField(TEXT("rerollsExecuted"), Updated ? Updated->RerollsExecuted : RerollsBefore);
		Root->SetArrayField(TEXT("previousSchematics"), McpProg::HardDriveSchematicsToJson(Previous));
		Root->SetArrayField(TEXT("schematics"), Updated ? McpProg::HardDriveSchematicsToJson(Updated->Schematics) : TArray<TSharedPtr<FJsonValue>>());
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")) || Result.Contains(TEXT("\"ok\":false")), Result};
}

FMcpToolResult ToolCreatureHostility(const TSharedPtr<FJsonObject>& Args)
{
	FString ModeArg;
	const bool bWrite = Args->TryGetStringField(TEXT("mode"), ModeArg) && !ModeArg.TrimStartAndEnd().IsEmpty();
	int TargetEnumVal = 0;
	const char* CanonicalMode = nullptr;
	if (bWrite)
	{
		const FTCHARToUTF8 ModeUtf8(*ModeArg.TrimStartAndEnd());
		if (!McpRouteHelpers::ParseCreatureHostilityMode(ModeUtf8.Get(), TargetEnumVal, CanonicalMode))
		{
			return {true, TEXT("{\"error\":\"mode must be default, passive, or retaliate\"}")};
		}
	}

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		McpProg::FHostilityOptionHandle Handle;
		if (!McpProg::FindCreatureHostilityHandle(World, Handle))
		{
			Result = TEXT("{\"error\":\"creature hostility option not found in game settings\"}");
			return;
		}

		const FVariant BeforeVar = Handle.Interface->GetOptionValue(Handle.OptionId);
		if (bWrite)
		{
			const FString CanonStr = ANSI_TO_TCHAR(CanonicalMode);
			const int32* MappedVal = Handle.ModeToValue.Find(CanonStr);
			const int32 NewInt = MappedVal ? *MappedVal : TargetEnumVal;
			const FVariant NewVar = McpProg::MakeVariantMatchingType(BeforeVar, NewInt);

			// Only touch the single creature hostility option — never any other setting.
			Handle.Interface->SetOptionValue(Handle.OptionId, NewVar);
			Handle.Interface->ApplyChanges();
			if (Handle.UserSettings)
			{
				Handle.UserSettings->SaveSettings();
			}
		}

		const FVariant AfterVar = Handle.Interface->GetOptionValue(Handle.OptionId);
		int32 AfterInt = 0;
		const bool bReadOk = McpProg::ReadVariantAsInt(AfterVar, AfterInt);
		FString AfterMode = TEXT("unknown");
		if (bReadOk)
		{
			if (const FString* Found = Handle.ValueToMode.Find(AfterInt)) AfterMode = *Found;
			else AfterMode = ANSI_TO_TCHAR(McpRouteHelpers::CreatureHostilityNameFromValue(AfterInt));
		}

		const bool bAgsFlag = McpInternal::IsAdvancedGameSettingsEnabled(World);
		const bool bOk = bReadOk && (!bWrite || AfterMode == ANSI_TO_TCHAR(CanonicalMode));

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), bOk);
		if (!bOk) Root->SetStringField(TEXT("error"), TEXT("creature hostility readback did not match requested mode"));
		Root->SetStringField(TEXT("mode"), AfterMode);
		if (bReadOk) Root->SetNumberField(TEXT("value"), AfterInt);
		Root->SetStringField(TEXT("optionId"), Handle.OptionId);
		Root->SetStringField(TEXT("optionManager"), Handle.ManagerName);
		Root->SetBoolField(TEXT("advancedGameSettingsEnabled"), bAgsFlag);
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")) || Result.Contains(TEXT("\"ok\":false")), Result};
}

namespace McpInternal
{
	TArray<FItemAmount> ReflectItemAmountArray(UObject* Obj, const TCHAR* Field)
	{
		return McpProg::ReflectItemAmountArray(Obj, Field);
	}

	bool IsAdvancedGameSettingsEnabled(UWorld* World)
	{
		if (!World) return false;
		AFGGameState* GS = Cast<AFGGameState>(World->GetGameState());
		return GS ? ReflectBoolField(GS, TEXT("mIsCreativeModeEnabled"), false) : false;
	}

	bool ApplyCreatureHostilityForNewGame(UWorld* World, const FString& ModeStr, FString& OutError,
		FCreateNewGameParameters& InOutParams, FString& OutManager, FString& OutOptionId)
	{
		McpProg::FHostilityOptionHandle Handle;
		if (!McpProg::FindCreatureHostilityHandle(World, Handle))
		{
			OutError = TEXT("creature hostility option not found in game settings");
			return false;
		}
		const FString CanonLow = LowerUnicode(ModeStr);
		const int32* MappedVal = Handle.ModeToValue.Find(CanonLow);
		int EnumVal = 0;
		const char* Unused = nullptr;
		const FTCHARToUTF8 ModeUtf8(*CanonLow);
		McpRouteHelpers::ParseCreatureHostilityMode(ModeUtf8.Get(), EnumVal, Unused);
		const int32 NewInt = MappedVal ? *MappedVal : EnumVal;
		const FVariant CurrentVar = Handle.Interface->GetOptionValue(Handle.OptionId);
		const FVariant NewVar = McpProg::MakeVariantMatchingType(CurrentVar, NewInt);

		Handle.Interface->SetOptionValue(Handle.OptionId, NewVar);
		Handle.Interface->ApplyChanges();
		if (Handle.UserSettings)
		{
			Handle.UserSettings->SaveSettings();
		}
		else if (Handle.GameModeSettings)
		{
			InOutParams.GameModeSettings = TScriptInterface<IFGAdvancedGameSettingsInterface>(Handle.GameModeSettings);
		}
		else if (Handle.AdvancedSettings)
		{
			InOutParams.AdvancedGameSettings = TScriptInterface<IFGAdvancedGameSettingsInterface>(Handle.AdvancedSettings);
		}
		OutManager = Handle.ManagerName;
		OutOptionId = Handle.OptionId;
		return true;
	}
}
