#include "McpToolsInternal.h"

#include "Engine/World.h"
#include "EngineUtils.h"
#include "Kismet/GameplayStatics.h"
#include "UObject/UnrealType.h"

#include "FGSaveSystem.h"
#include "FGSaveManagerInterface.h"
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
	int32 HardDriveId(AFGResearchManager* Manager, UFGHardDrive* Drive)
	{
		const FArrayProperty* Array = FindFProperty<FArrayProperty>(Manager->GetClass(), TEXT("mUnclaimedHardDriveData"));
		const FStructProperty* Entry = Array ? CastField<FStructProperty>(Array->Inner) : nullptr;
		if (!Entry) return INDEX_NONE;
		const FObjectPropertyBase* DriveField = FindFProperty<FObjectPropertyBase>(Entry->Struct, TEXT("HardDrive"));
		const FIntProperty* IdField = FindFProperty<FIntProperty>(Entry->Struct, TEXT("HardDriveID"));
		if (!DriveField || !IdField) return INDEX_NONE;

		const FScriptArrayHelper Data(Array, Array->ContainerPtrToValuePtr<void>(Manager));
		for (int32 Index = 0; Index < Data.Num(); ++Index)
		{
			const void* Record = Data.GetRawPtr(Index);
			if (DriveField->GetObjectPropertyValue_InContainer(Record) == Drive)
			{
				return IdField->GetPropertyValue_InContainer(Record);
			}
		}
		return INDEX_NONE;
	}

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

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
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
		USessionMigrationSequence* Seq = Sys->CreateNewGame(SessionName, FSoftObjectPath(MapAsset), Params, PC);

		TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetBoolField(TEXT("ok"), Seq != nullptr);
		Root->SetStringField(TEXT("sessionName"), SessionName);
		Root->SetStringField(TEXT("startingLocation"), StartLoc);
		Root->SetBoolField(TEXT("skipOnboarding"), bSkipOnboarding);
		Root->SetStringField(TEXT("mapAsset"), MapAsset);
		Root->SetStringField(TEXT("note"), TEXT("world is loading; poll get_game_info until inMainMenu=false and hasPawn=true"));
		Result = McpInternal::FinishJson(Root);
	});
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

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		if (!SM) { Result = TEXT("{\"error\":\"schematic manager unavailable\"}"); return; }

		APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		UFGInventoryComponent* Inv = Char ? Char->GetInventory() : nullptr;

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
		if (bFromInv && !Inv)
		{
			Result = TEXT("{\"error\":\"no player inventory\"}");
			return;
		}

		TArray<FItemAmount> Remaining = SM->GetRemainingCostFor(Target);
		TMap<UClass*, int32> RemovedByClass;
		TMap<UClass*, int32> PaidBeforeByClass;
		if (Remaining.Num() > 0)
		{
			for (const FItemAmount& P : SM->GetPaidOffCostFor(Target))
			{
				if (P.ItemClass) PaidBeforeByClass.FindOrAdd(P.ItemClass) += P.Amount;
			}
			TArray<FItemAmount> ToPay;
			for (const FItemAmount& R : Remaining)
			{
				if (!R.ItemClass || R.Amount <= 0) continue;
				if (bFromInv)
				{
					const int32 Have = Inv->GetNumItems(R.ItemClass);
					const int32 Take = FMath::Min(Have, R.Amount);
					if (Take > 0)
					{
						Inv->Remove(R.ItemClass, Take);
						RemovedByClass.FindOrAdd(R.ItemClass) += Take;
						ToPay.Add(FItemAmount(R.ItemClass, Take));
					}
				}
				else
				{
					ToPay.Add(R);
				}
			}
			if (ToPay.Num() > 0)
			{
				SM->PayOffOnSchematic(Target, ToPay);
			}
		}

		const bool bPaidOff = SM->IsSchematicPaidOff(Target);
		bool bPurchased = SM->IsSchematicPurchased(Target);

		// Refund any unconsumed items back to player inventory so nothing is silently lost.
		int32 RefundedTotal = 0;
		if (bFromInv && Inv && !bPaidOff && !bPurchased && RemovedByClass.Num() > 0)
		{
			TMap<UClass*, int32> PaidAfterByClass;
			for (const FItemAmount& P : SM->GetPaidOffCostFor(Target))
			{
				if (P.ItemClass) PaidAfterByClass.FindOrAdd(P.ItemClass) += P.Amount;
			}
			for (const auto& Kv : RemovedByClass)
			{
				const int32 Delta = PaidAfterByClass.FindRef(Kv.Key) - PaidBeforeByClass.FindRef(Kv.Key);
				const int32 Refund = Kv.Value - FMath::Max(0, Delta);
				if (Refund > 0)
				{
					const FInventoryItem Item(TSubclassOf<UFGItemDescriptor>(Kv.Key));
					for (int32 i = 0; i < Refund; ++i)
					{
						if (!Inv->AddItem(Item)) break;
						++RefundedTotal;
					}
				}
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
		Root->SetBoolField(TEXT("fromPlayerInventory"), bFromInv);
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
		AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
		UFGInventoryComponent* Inv = Char ? Char->GetInventory() : nullptr;

		UFGGamePhase* CurBefore = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(PM, TEXT("mCurrentGamePhase")));
		const int32 PhaseBefore = CurBefore ? PM->GetGamePhaseIndexFromGamePhase(CurBefore) : -1;

		int32 PaidTotal = 0;
		TArray<FRemainingPhaseCost> Rem;
		if (bPayRemaining) PM->GetRemainingPhaseCosts(Rem);
		for (const FRemainingPhaseCost& RC : Rem)
		{
			if (!RC.ItemClass || RC.RemainingCost <= 0) continue;
			int32 Take = RC.RemainingCost;
			if (bFromInv)
			{
				if (!Inv) { Result = TEXT("{\"error\":\"no player inventory\"}"); return; }
				Take = FMath::Min(Inv->GetNumItems(RC.ItemClass), RC.RemainingCost);
			}
			if (Take > 0)
			{
				const int32 Paid = PM->PayOffOnTargetGamePhase(FItemAmount(RC.ItemClass, Take));
				if (bFromInv && Paid > 0)
				{
					Inv->Remove(RC.ItemClass, Paid);
				}
				PaidTotal += Paid;
			}
		}

		bool bLaunched = false;
		if (bLaunch && (Elev->IsReadyToUpgrade() || PM->ReadyToGoToNextGamePhase()))
		{
			Elev->SetSpaceElevatorState(ESES_Seal, PC);
			Elev->SetSpaceElevatorState(ESES_Send, PC);
			Elev->UpgradeTowTruck();
			bLaunched = true;
		}

		if (bCompleteFinal && !McpInternal::ReflectBoolField(PM, TEXT("mIsGameCompleted"), false))
		{
			TArray<FRemainingPhaseCost> RemAfterCheck;
			PM->GetRemainingPhaseCosts(RemAfterCheck);
			bool bAllPaid = true;
			for (const FRemainingPhaseCost& RC : RemAfterCheck)
			{
				if (RC.RemainingCost > 0) { bAllPaid = false; break; }
			}
			if (PM->IsLastGamePhaseReached() || bAllPaid)
			{
				PM->SetGameIsCompleted(false);
			}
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
		Root->SetBoolField(TEXT("isLastPhaseReached"), PM->IsLastGamePhaseReached());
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

		TArray<UFGHardDrive*> Drives;
		RM->GetUnclaimedHardDrives(Drives);
		TArray<TSharedPtr<FJsonValue>> DrivesArr;
		for (UFGHardDrive* HD : Drives)
		{
			if (!IsValid(HD)) continue;
			TSharedRef<FJsonObject> DJ = MakeShared<FJsonObject>();
			DJ->SetNumberField(TEXT("hardDriveId"), McpProg::HardDriveId(RM, HD));
			DJ->SetBoolField(TEXT("hasReroll"), HD->HasReroll());
			DJ->SetBoolField(TEXT("canReroll"), HD->CanReroll());
			TArray<TSubclassOf<UFGSchematic>> Opts;
			HD->GetSchematics(Opts);
			TArray<TSharedPtr<FJsonValue>> OptsArr;
			for (TSubclassOf<UFGSchematic> O : Opts)
			{
				if (!O) continue;
				TSharedRef<FJsonObject> OJ = MakeShared<FJsonObject>();
				OJ->SetStringField(TEXT("class"), O->GetName());
				OJ->SetStringField(TEXT("name"), UFGSchematic::GetSchematicDisplayName(O).ToString());
				OptsArr.Add(MakeShared<FJsonValueObject>(OJ));
			}
			DJ->SetArrayField(TEXT("schematics"), OptsArr);
			DrivesArr.Add(MakeShared<FJsonValueObject>(DJ));
		}
		Root->SetArrayField(TEXT("unclaimedHardDrives"), DrivesArr);
		Result = McpInternal::FinishJson(Root);
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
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

	UWorld* World = McpInternal::GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};

	FString Result;
	McpInternal::RunOnGameThread([&]()
	{
		AFGResearchManager* RM = AFGResearchManager::Get(World);
		AFGSchematicManager* SM = AFGSchematicManager::Get(World);
		AFGPlayerController* FGPC = Cast<AFGPlayerController>(UGameplayStatics::GetPlayerController(World, 0));
		AFGCharacterPlayer* Char = FGPC ? Cast<AFGCharacterPlayer>(FGPC->GetPawn()) : nullptr;
		UFGInventoryComponent* Inv = Char ? Char->GetInventory() : nullptr;
		if (!RM || !SM || !FGPC || !Inv)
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
		const bool bCanAfford = RM->CanAffordResearch(Inv, MatchedS);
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

		RM->InitiateResearch(FGPC, MatchedS, MatchedT);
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

FMcpToolResult ToolChooseHardDriveReward(const TSharedPtr<FJsonObject>& Args)
{
	int32 Id = INDEX_NONE;
	FString Query;
	bool bReroll = false;
	Args->TryGetBoolField(TEXT("reroll"), bReroll);
	Args->TryGetStringField(TEXT("schematic"), Query);
	const bool bHasChoice = !Query.IsEmpty();
	if (!Args->TryGetNumberField(TEXT("hard_drive_id"), Id) || Id < 0 || bReroll == bHasChoice)
	{
		return {true, TEXT("{\"error\":\"provide a hard drive id and exactly one of reroll=true or schematic\"}")};
	}
	FMcpToolResult Result{true, TEXT("{\"error\":\"unclaimed hard drive with that id was not found\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGResearchManager* Manager = World ? AFGResearchManager::Get(World) : nullptr;
		AFGSchematicManager* Schematics = World ? AFGSchematicManager::Get(World) : nullptr;
		AFGPlayerController* Player = World ? Cast<AFGPlayerController>(World->GetFirstPlayerController()) : nullptr;
		if (!Manager || !Schematics || !Player) return;

		TArray<UFGHardDrive*> Drives;
		Manager->GetUnclaimedHardDrives(Drives);
		UFGHardDrive** Match = Drives.FindByPredicate([&](UFGHardDrive* Drive)
		{
			return IsValid(Drive) && McpProg::HardDriveId(Manager, Drive) == Id;
		});
		if (!Match) return;
		UFGHardDrive* Drive = *Match;
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("hardDriveId"), Id);
		if (bReroll)
		{
			if (!Drive->CanReroll() || !Drive->HasReroll())
			{
				Result = {true, TEXT("{\"error\":\"this hard drive cannot reroll its offers\"}")};
				return;
			}
			Drive->Reroll(Player);
			Reply->SetBoolField(TEXT("rerollRequested"), true);
		}
		else
		{
			TArray<TSubclassOf<UFGSchematic>> Offers;
			Drive->GetSchematics(Offers);
			const TSubclassOf<UFGSchematic>* Chosen = Offers.FindByPredicate([&](TSubclassOf<UFGSchematic> Offer)
			{
				return Offer && (Offer->GetName().Equals(Query, ESearchCase::IgnoreCase) ||
					UFGSchematic::GetSchematicDisplayName(Offer).ToString().Equals(Query, ESearchCase::IgnoreCase));
			});
			if (!Chosen)
			{
				Result = {true, TEXT("{\"error\":\"schematic is not a current hard drive offer\"}")};
				return;
			}
			const TSubclassOf<UFGSchematic> Selected = *Chosen;
			Drive->ClaimSchematic(Player, Selected);
			Reply->SetStringField(TEXT("schematic"), Selected->GetName());
			Reply->SetBoolField(TEXT("purchased"), Schematics->IsSchematicPurchased(Selected));
		}
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
