#include "McpTools.h"
#include "McpToolsInternal.h"
#include "McpArchitecture.h"
#include "McpConveyorLiftMath.h"
#include "McpSpectatorCamera.h"
#include "McpRouteHelpers.h"
#include "Hologram/FGConveyorBeltHologram.h"
#include "Hologram/FGConveyorLiftHologram.h"
#include "McpWorker.h"
#include "Algo/AnyOf.h"
#include "UObject/UObjectGlobals.h"

#include "Async/Async.h"
#include "Containers/StaticArray.h"
#include "HAL/CriticalSection.h"
#include "HAL/PlatformProcess.h"
#include "Misc/ScopeLock.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonReader.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonSerializer.h"

#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "CollisionQueryParams.h"
#include "Components/PrimitiveComponent.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/WorldSettings.h"

#include "FGCharacterPlayer.h"
#include "FGHealthComponent.h"
#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableStorage.h"
#include "Buildables/FGBuildableGeneratorFuel.h"
#include "FGInventoryComponent.h"
#include "FGRecipeManager.h"
#include "FGItemPickup_Spawnable.h"
#include "FGStartingPod.h"
#include "FGCrashSiteBaseActor.h"
#include "FGDropPod.h"
#include "FGCentralStorageSubsystem.h"
#include "UObject/StructOnScope.h"
#include "FGRecipe.h"
#include "ItemAmount.h"
#include "Resources/FGItemDescriptor.h"
#include "Resources/FGBuildDescriptor.h"
#include "Resources/FGResourceDescriptor.h"
#include "Resources/FGResourceNode.h"
#include "Resources/FGResourceDeposit.h"
#include "FGWaterVolume.h"
#include "Components/BrushComponent.h"
#include "Hologram/FGWaterPumpHologram.h"
#include "FGBuildableSubsystem.h" // FNetConstructionID lives here
#include "FGLightweightBuildableSubsystem.h"
#include "FGGamePhaseManager.h"
#include "Buildables/FGBuildableFactory.h"
#include "Buildables/FGBuildableManufacturer.h"
#include "FGFactoryConnectionComponent.h"
#include "Buildables/FGBuildableConveyorBase.h"
#include "Buildables/FGBuildableConveyorLift.h"
#include "Hologram/FGConveyorAttachmentHologram.h"
#include "Hologram/FGPipelineAttachmentHologram.h"

#include "Hologram/FGHologram.h"
#include "Hologram/FGBuildableHologram.h"
#include "Hologram/FGSplineHologram.h"
#include "Hologram/FGWireHologram.h"
#include "Hologram/FGResourceExtractorHologram.h"
#include "FGConstructDisqualifier.h"
#include "FGClearanceData.h"

#include <atomic>
#include "Buildables/FGBuildableGenerator.h"
#include "Buildables/FGBuildableWire.h"
#include "Buildables/FGBuildablePowerPole.h"
#include "FGPowerConnectionComponent.h"
#include "FGPowerInfoComponent.h"
#include "FGPowerCircuit.h"
#include "FGPlayerController.h"
#include "UObject/UnrealType.h"
#include "FGRailroadSubsystem.h"
#include "FGRailroadTimeTable.h"
#include "FGTrain.h"
#include "FGTrainStationIdentifier.h"
#include "FGTrainDockingRules.h"
#include "FGLocomotive.h"
#include "FGRailroadVehicle.h"

#include "Engine/SceneCapture2D.h"
#include "FGTimeSubsystem.h"
#include "Hologram/FGBeamHologram.h"
#include "McpCaptureBrightness.h"
#include "McpLogisticsMath.h"
#include "McpPowerMath.h"
#include "Components/SceneCaptureComponent2D.h"
#include "Engine/TextureRenderTarget2D.h"
#include "TextureResource.h"
#include "Engine/GameViewportClient.h"
#include "UnrealClient.h"
#include "Camera/PlayerCameraManager.h"
#include "IImageWrapperModule.h"
#include "IImageWrapper.h"
#include "Misc/Base64.h"
#include "FGSaveSession.h"
#include "FGSaveSystem.h"
#include "FGSaveManagerInterface.h"
#include "GameFramework/GameModeBase.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"

// SML grants access in Config/AccessTransformers.ini. Use the same state that
// the native lift serializes and consumes when constructing the buildable.
class FMcpConveyorLiftPlacement
{
public:
	static bool StageInlineInlet(AFGConveyorLiftHologram& Lift, UFGFactoryConnectionComponent& Source)
	{
		UFGFactoryConnectionComponent* Inlet = Lift.mConnectionComponents[0].Get();
		UFGFactoryConnectionComponent* Outlet = Lift.mConnectionComponents[1].Get();
		if (!Inlet || !Outlet || Source.IsConnected() || Source.GetConnection()
			|| Source.GetDirection() != EFactoryConnectionDirection::FCD_OUTPUT)
		{
			return false;
		}

		// The endpoint of the parent lift is already on its axis. Align the
		// next inlet there, with its connector facing back toward the parent.
		const FQuat InverseRotation = Lift.GetActorQuat().Inverse();
		const double LocalInletYaw = InverseRotation.RotateVector(Inlet->GetConnectorNormal()).Rotation().Yaw;
		const double Yaw = Source.GetComponentRotation().Yaw + 180.0 - LocalInletYaw;
		const FRotator InletRotation(0.0, FRotator::NormalizeAxis(Yaw), 0.0);
		const FVector LocalInlet = Lift.GetActorTransform().InverseTransformPosition(Inlet->GetComponentLocation());

		Lift.mSnappedConnectionComponents[0] = &Source;
		Lift.mIsReversed = false;
		Lift.mArrowDirection = EFactoryConnectionDirection::FCD_OUTPUT;
		Lift.mFirstStepYaw = static_cast<float>(InletRotation.Yaw);
		Inlet->SetDirection(EFactoryConnectionDirection::FCD_INPUT);
		Outlet->SetDirection(EFactoryConnectionDirection::FCD_OUTPUT);
		Lift.SetActorLocationAndRotation(Source.GetComponentLocation() - InletRotation.RotateVector(LocalInlet), InletRotation);
		Lift.SetDisabled(false);

		// StageOutlet sets the signed Z and refreshes the native lift geometry.
		FVector End = Lift.mTopTransform.GetTranslation();
		End.X = 0.0;
		End.Y = 0.0;
		Lift.mTopTransform.SetTranslation(End);
		return true;
	}

	static double StageOutlet(AFGConveyorLiftHologram& Lift, double RequestedHeight, bool bVerticalPort, bool bLooseOutlet)
	{
		const double MinHeight = bVerticalPort ? Lift.mMinimumHeightWithVerticalConnection : Lift.mMinimumHeight;
		const double Height = McpConveyorLiftMath::ResolveHeight(RequestedHeight, MinHeight, Lift.mMaximumHeight, Lift.mStepHeight);
		if (Height == 0.0 || (bLooseOutlet && !McpConveyorLiftMath::MatchesHeight(RequestedHeight, Height)))
		{
			return Height;
		}

		// Placement point 0 is the snapped transport inlet. A negative local Z
		// places point 1 below it without reversing which port transports items in.
		Lift.mActivePointIdx = 1;
		FVector End = Lift.mTopTransform.GetTranslation();
		End.Z = Height;
		Lift.mTopTransform.SetTranslation(End);
		Lift.OnRep_TopTransform();
		return Height;
	}

	static double SignedHeight(const AFGConveyorLiftHologram& Lift)
	{
		return Lift.GetActorTransform().TransformVector(Lift.mTopTransform.GetTranslation()).Z;
	}

	static bool MatchesPorts(const AFGConveyorLiftHologram& Lift, const UFGFactoryConnectionComponent* Source,
		const UFGFactoryConnectionComponent* Target)
	{
		const UFGFactoryConnectionComponent* Inlet = Lift.mConnectionComponents[0].Get();
		const UFGFactoryConnectionComponent* Outlet = Lift.mConnectionComponents[1].Get();
		return Lift.mSnappedConnectionComponents[0].Get() == Source
			&& Lift.mSnappedConnectionComponents[1].Get() == Target
			&& Inlet && Inlet->GetDirection() == EFactoryConnectionDirection::FCD_INPUT
			&& Outlet && Outlet->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT;
	}

	static bool HasInlineAxis(const AFGConveyorLiftHologram& Lift, const FVector& SourceAt)
	{
		const FVector EndAt = Lift.GetActorTransform().TransformPosition(Lift.mTopTransform.GetTranslation());
		const double ToleranceSquared = FMath::Square(McpConveyorLiftMath::HeightToleranceCm);
		return FVector::DistSquared2D(SourceAt, Lift.GetActorLocation()) <= ToleranceSquared
			&& FVector::DistSquared2D(SourceAt, EndAt) <= ToleranceSquared;
	}

	static TSharedRef<FJsonObject> Preview(const AFGConveyorLiftHologram& Lift)
	{
		const FTransform& LocalEnd = Lift.mTopTransform;
		const FTransform WorldEnd = LocalEnd * Lift.GetActorTransform();
		TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
		Reply->SetObjectField(TEXT("baseAt"), McpArchitecture::PointJson(Lift.GetActorLocation() / 100.0));
		Reply->SetObjectField(TEXT("topAt"), McpArchitecture::PointJson(WorldEnd.GetLocation() / 100.0));
		Reply->SetObjectField(TEXT("topLocal"), McpArchitecture::PointJson(LocalEnd.GetLocation() / 100.0));
		Reply->SetObjectField(TEXT("topRotation"), McpArchitecture::RotationJson(WorldEnd.Rotator()));
		Reply->SetNumberField(TEXT("nativeHeightM"), SignedHeight(Lift) / 100.0);
		Reply->SetNumberField(TEXT("minHeightM"), Lift.mMinimumHeight / 100.0);
		Reply->SetNumberField(TEXT("verticalPortMinHeightM"), Lift.mMinimumHeightWithVerticalConnection / 100.0);
		Reply->SetNumberField(TEXT("maxHeightM"), Lift.mMaximumHeight / 100.0);
		Reply->SetNumberField(TEXT("stepHeightM"), Lift.mStepHeight / 100.0);
		Reply->SetNumberField(TEXT("placementStep"), Lift.mActivePointIdx);
		Reply->SetBoolField(TEXT("reversed"), Lift.mIsReversed);
		return Reply;
	}
};

namespace
{
	UWorld* GetGameWorld()
	{
		if (!GEngine)
		{
			return nullptr;
		}
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			if ((Ctx.WorldType == EWorldType::Game || Ctx.WorldType == EWorldType::PIE) && Ctx.World())
			{
				return Ctx.World();
			}
		}
		return nullptr;
	}

	FString SaveSessionName(const AGameModeBase* GameMode)
	{
		if (GameMode)
		{
			if (const FStrProperty* Property = FindFProperty<FStrProperty>(GameMode->GetClass(), TEXT("mSaveSessionName")))
			{
				return Property->GetPropertyValue_InContainer(GameMode);
			}
		}
		return FString();
	}

	// Runs Fn on the game thread and blocks until it has finished.
	// Callers' lambdas capture locals by reference, so returning before Fn has run
	// (the old timeout behaviour) let the game thread write into a dead stack frame
	// later and crash the game. We now always wait; TimeoutSec only controls when
	// a slow call gets logged.
	bool RunOnGameThread(TFunction<void()> Fn, float TimeoutSec = 15.f)
	{
		if (IsInGameThread())
		{
			Fn();
			return true;
		}
		auto Done = MakeShared<std::atomic<bool>>(false);
		AsyncTask(ENamedThreads::GameThread, [Fn, Done]()
		{
			Fn();
			Done->store(true);
		});
		const double Start = FPlatformTime::Seconds();
		bool bWarned = false;
		while (!Done->load())
		{
			if (!bWarned && FPlatformTime::Seconds() - Start > TimeoutSec)
			{
				UE_LOG(LogTemp, Warning, TEXT("SatisfactoryMCP: game-thread task still running after %.0fs, waiting"), TimeoutSec);
				bWarned = true;
			}
			FPlatformProcess::Sleep(0.002f);
		}
		return true;
	}

	// ---- World transition guard (load_game / new_game race protection) ----
	FCriticalSection GTransitionGateMutex;
	std::atomic<bool> GMapLoading{false};
	std::atomic<double> GMapLoadingSince{0.0};
	std::atomic<bool> GWorldTearingDown{false};
	std::atomic<double> GWorldTearDownSince{0.0};
	std::atomic<bool> GTransitionActive{false};
	std::atomic<bool> GTransitionDraining{false};
	std::atomic<bool> GTransitionTimedOut{false};
	std::atomic<int32> GInFlightWorldCalls{0};
	std::atomic<uint64> GPostLoadMapCount{0};
	std::atomic<uint64> GTransitionStartPostLoadCount{0};
	std::atomic<double> GTransitionStartTime{0.0};
	std::atomic<uint32> GLastWorldId{0};
	FDelegateHandle GPreLoadMapHandle;
	FDelegateHandle GPostLoadMapHandle;
	FDelegateHandle GWorldTearDownHandle;

	uint32 TrackWorldIdOnGameThread(UWorld* World)
	{
		static TWeakObjectPtr<UWorld> LastWorld;
		static uint64 LastPostLoadSeen = 0;
		const uint64 CurPostLoad = GPostLoadMapCount.load();
		if (LastWorld.Get() != World || (CurPostLoad != LastPostLoadSeen && World != nullptr))
		{
			LastWorld = World;
			LastPostLoadSeen = CurPostLoad;
			GLastWorldId.fetch_add(1);
		}
		return GLastWorldId.load();
	}

	void OnPreLoadMapCallback(const FString&)
	{
		GMapLoadingSince.store(FPlatformTime::Seconds());
		GMapLoading.store(true);
		GTransitionTimedOut.store(false);
	}

	void OnPostLoadMapCallback(UWorld*)
	{
		GPostLoadMapCount.fetch_add(1);
		GWorldTearingDown.store(false);
		GWorldTearDownSince.store(0.0);
		GMapLoading.store(false);
		GMapLoadingSince.store(0.0);
		GTransitionTimedOut.store(false);
	}

	void OnWorldBeginTearDownCallback(UWorld* World)
	{
		if (World && (World->WorldType == EWorldType::Game || World->WorldType == EWorldType::PIE))
		{
			GWorldTearDownSince.store(FPlatformTime::Seconds());
			GWorldTearingDown.store(true);
			GTransitionTimedOut.store(false);
		}
	}

	// Expire any transition/loading/teardown flag stuck past the 120 s safety timeout
	// so a missed engine delegate can never wedge the server permanently.
	bool ExpireStaleTransitionFlags()
	{
		const double Now = FPlatformTime::Seconds();
		bool bExpired = false;
		if (GMapLoading.load())
		{
			const double Since = GMapLoadingSince.load();
			if (Since > 0.0 && (Now - Since) >= 120.0)
			{
				GMapLoading.store(false);
				GMapLoadingSince.store(0.0);
				bExpired = true;
			}
		}
		if (GWorldTearingDown.load())
		{
			const double Since = GWorldTearDownSince.load();
			if (Since > 0.0 && (Now - Since) >= 120.0)
			{
				GWorldTearingDown.store(false);
				GWorldTearDownSince.store(0.0);
				bExpired = true;
			}
		}
		if (GTransitionActive.load())
		{
			const double Since = GTransitionStartTime.load();
			if (Since > 0.0 && (Now - Since) >= 120.0)
			{
				GTransitionActive.store(false);
				bExpired = true;
			}
		}
		if (bExpired)
		{
			GTransitionTimedOut.store(true);
		}
		return bExpired;
	}

	McpRouteHelpers::FTransitionSnapshot CaptureTransitionSnapshotOnGameThread()
	{
		const double Now = FPlatformTime::Seconds();
		McpRouteHelpers::FTransitionSnapshot S;
		S.bMapLoading = GMapLoading.load();
		S.MapLoadingElapsedSec = (S.bMapLoading && GMapLoadingSince.load() > 0.0) ? (Now - GMapLoadingSince.load()) : 0.0;
		S.bWorldTearingDown = GWorldTearingDown.load();
		S.WorldTearDownElapsedSec = (S.bWorldTearingDown && GWorldTearDownSince.load() > 0.0) ? (Now - GWorldTearDownSince.load()) : 0.0;
		S.bTransitionActive = GTransitionActive.load();
		S.PostLoadCount = GPostLoadMapCount.load();
		S.StartPostLoadCount = GTransitionStartPostLoadCount.load();
		S.ElapsedSec = (S.bTransitionActive && GTransitionStartTime.load() > 0.0) ? (Now - GTransitionStartTime.load()) : 0.0;
		if (!McpRouteHelpers::IsMapLoadingActive(S))
		{
			UWorld* World = GetGameWorld();
			if (World && IsValid(World) && !World->bIsTearingDown && World->HasBegunPlay())
			{
				S.bWorldReady = true;
				const AGameModeBase* GM = World->GetAuthGameMode();
				const FString GMName = GM ? GM->GetClass()->GetName() : FString(TEXT("none"));
				S.bInMainMenu = GMName.Contains(TEXT("Menu"));
				const APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
				S.bHasPawn = PC && PC->GetPawn();
			}
		}
		return S;
	}

	bool CheckWorldTransitionInProgress()
	{
		ExpireStaleTransitionFlags();
		if (GTransitionDraining.load() || GMapLoading.load() || GWorldTearingDown.load()) return true;
		if (!GTransitionActive.load()) return false;

		// Before PostLoadMapWithWorld fires, the old world is still mounted or mid-teardown;
		// do NOT dispatch onto the game thread (safety timeout already checked above).
		if (GPostLoadMapCount.load() <= GTransitionStartPostLoadCount.load())
		{
			return true;
		}

		// New map has loaded; check on game thread whether pawn is ready.
		bool bStillTransitioning = true;
		RunOnGameThread([&]()
		{
			const auto Snap = CaptureTransitionSnapshotOnGameThread();
			if (McpRouteHelpers::IsWorldTransitionComplete(Snap))
			{
				GTransitionActive.store(false);
				bStillTransitioning = false;
			}
			else
			{
				bStillTransitioning = McpRouteHelpers::ShouldRejectDuringTransition(Snap);
			}
		}, 15.f);
		return bStillTransitioning;
	}

	struct FInFlightWorldCallGuard
	{
		bool bActive = false;
		~FInFlightWorldCallGuard()
		{
			if (bActive) GInFlightWorldCalls.fetch_sub(1);
		}
	};

	// Read UPROPERTY fields by name instead of through FORCEINLINE accessors, so a
	// DLL built against slightly different FactoryGame headers can't read a wrong
	// offset (that returned null recipes and crashed list_storages on game 588266).
	UObject* ReflectObjectField(UObject* Obj, const TCHAR* Field)
	{
		if (!IsValid(Obj)) return nullptr;
		if (FObjectPropertyBase* P = FindFProperty<FObjectPropertyBase>(Obj->GetClass(), Field))
		{
			UObject* V = P->GetObjectPropertyValue_InContainer(Obj);
			return IsValid(V) ? V : nullptr;
		}
		return nullptr;
	}

	UFGInventoryComponent* StorageInventoryOf(AFGBuildableStorage* S)
	{
		return Cast<UFGInventoryComponent>(ReflectObjectField(S, TEXT("mStorageInventory")));
	}

	TSubclassOf<UFGRecipe> CurrentRecipeOf(AFGBuildableManufacturer* M)
	{
		return Cast<UClass>(ReflectObjectField(M, TEXT("mCurrentRecipe")));
	}

	TSharedPtr<FJsonObject> ParseArgs(const FString& ArgsJson)
	{
		if (ArgsJson.IsEmpty())
		{
			return MakeShared<FJsonObject>();
		}
		TSharedPtr<FJsonObject> Obj;
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ArgsJson);
		FJsonSerializer::Deserialize(Reader, Obj);
		return Obj.IsValid() ? Obj : MakeShared<FJsonObject>();
	}

	// ---- tool implementations (run on game thread) ----

	FMcpToolResult ToolGetPlayerState()
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Result]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			APawn* Pawn = PC ? PC->GetPawn() : nullptr;
			if (!Pawn)
			{
				Result = TEXT("{\"error\":\"no player pawn\"}");
				return;
			}
			const FVector Loc = Pawn->GetActorLocation();
			const FRotator Rot = Pawn->GetActorRotation();
			FString HealthJson = TEXT("null");
			if (AFGCharacterPlayer* Char = Cast<AFGCharacterPlayer>(Pawn))
			{
				if (const UFGHealthComponent* HC = Char->GetHealthComponent())
				{
					HealthJson = FString::Printf(TEXT("%.1f"), HC->GetCurrentHealth());
				}
			}
			const FVector Vel = Pawn->GetVelocity();
			Result = FString::Printf(
				TEXT("{\"positionMeters\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f},\"yawDegrees\":%.1f,\"health\":%s,\"velocityCmPerSec\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f}}"),
				Loc.X / 100.0, Loc.Y / 100.0, Loc.Z / 100.0, Rot.Yaw, *HealthJson,
				Vel.X, Vel.Y, Vel.Z);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolListBuildables(const TSharedPtr<FJsonObject>& Args)
	{
		int32 MaxCount = 100;
		Args->TryGetNumberField(TEXT("max"), MaxCount);
		MaxCount = FMath::Clamp(MaxCount, 1, 1000);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString Result;
		RunOnGameThread([&World, MaxCount, &Result]()
		{
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Total = 0;
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				++Total;
				if (Items.Num() < MaxCount)
				{
					AFGBuildable* B = *It;
					if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
					const FVector Loc = B->GetActorLocation();
					TSharedRef<FJsonObject> Item = MakeShared<FJsonObject>();
					Item->SetStringField(TEXT("class"), B->GetClass()->GetName());
					Item->SetNumberField(TEXT("x"), Loc.X / 100.0);
					Item->SetNumberField(TEXT("y"), Loc.Y / 100.0);
					Item->SetNumberField(TEXT("z"), Loc.Z / 100.0);
					Item->SetBoolField(TEXT("hidden"), B->IsHidden());
					Items.Add(MakeShared<FJsonValueObject>(Item));
				}
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalBuildables"), Total);
			Root->SetArrayField(TEXT("items"), Items);
			FString Out;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
			FJsonSerializer::Serialize(Root, Writer);
			Result = MoveTemp(Out);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FString ItemName(TSubclassOf<UFGItemDescriptor> Cls)
	{
		return Cls ? UFGItemDescriptor::GetItemName(Cls).ToString() : FString(TEXT("Unknown"));
	}

	TSharedPtr<FJsonObject> StackToJson(const FInventoryStack& S)
	{
		TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
		J->SetStringField(TEXT("item"), ItemName(S.Item.GetItemClass()));
		J->SetNumberField(TEXT("count"), S.NumItems);
		return J;
	}

	TArray<TSharedPtr<FJsonValue>> StacksToJson(const TArray<FInventoryStack>& Stacks)
	{
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (const FInventoryStack& S : Stacks)
		{
			if (S.HasItems())
			{
				Arr.Add(MakeShared<FJsonValueObject>(StackToJson(S)));
			}
		}
		return Arr;
	}

	FString LowerUnicode(const FString& S)
	{
		// Shipping builds lowercase only ASCII (ToLower and ESearchCase::IgnoreCase alike);
		// do non-ASCII uppercase (Cyrillic A-Ya / Yo range) by hand, then let ToLower handle the rest.
		FString Out = S;
		for (TCHAR& C : Out)
		{
			if (C >= 0x0410 && C <= 0x042F) { C = static_cast<TCHAR>(C + 0x20); }
			else if (C == 0x0401) { C = 0x0451; }
		}
		return Out.ToLower();
	}

	FString FinishJson(TSharedRef<FJsonObject> Root)
	{
		FString Out;
		const auto W = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Out);
		FJsonSerializer::Serialize(Root, W);
		return Out;
	}

	FMcpToolResult ToolBuildablesSummary()
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Result]()
		{
			TMap<FString, int32> Counts;
			int32 Total = 0;
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				++Total;
				Counts.FindOrAdd((*It)->GetClass()->GetName())++;
			}
			TArray<TPair<FString, int32>> Pairs;
			for (auto& P : Counts)
			{
				Pairs.Add(P);
			}
			Pairs.Sort([](const TPair<FString, int32>& A, const TPair<FString, int32>& B) { return A.Value > B.Value; });
			TArray<TSharedPtr<FJsonValue>> Arr;
			for (const auto& P : Pairs)
			{
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("class"), P.Key);
				J->SetNumberField(TEXT("count"), P.Value);
				Arr.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalBuildables"), Total);
			Root->SetArrayField(TEXT("byClass"), Arr);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolFindBuildables(const TSharedPtr<FJsonObject>& Args)
	{
		FString NameFilter;
		Args->TryGetStringField(TEXT("name"), NameFilter);
		NameFilter = NameFilter.ToLower();
		double NX = 0, NY = 0, NZ = 0;
		const bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX)
			&& Args->TryGetNumberField(TEXT("near_y"), NY)
			&& Args->TryGetNumberField(TEXT("near_z"), NZ);
		double Radius = 100.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		int32 Limit = 50;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 500);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &NameFilter, bNear, NX, NY, NZ, Radius, Limit, &Result]()
		{
			const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Matches = 0;
			for (TActorIterator<AFGBuildable> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const FString Cls = (*It)->GetClass()->GetName();
				if (!NameFilter.IsEmpty() && !Cls.Contains(NameFilter, ESearchCase::IgnoreCase))
				{
					continue;
				}
				const FVector Loc = (*It)->GetActorLocation();
				if (bNear && FVector::Dist(Loc, Center) > Radius * 100.0)
				{
					continue;
				}
				++Matches;
				if (Items.Num() < Limit)
				{
					TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
					J->SetStringField(TEXT("id"), (*It)->GetName());
					J->SetStringField(TEXT("class"), Cls);
					J->SetNumberField(TEXT("x"), Loc.X / 100.0);
					J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
					J->SetNumberField(TEXT("z"), Loc.Z / 100.0);
					Items.Add(MakeShared<FJsonValueObject>(J));
				}
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalMatches"), Matches);
			Root->SetArrayField(TEXT("items"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolPlayerInventory()
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Result]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			if (!Char || !Char->GetInventory())
			{
				Result = TEXT("{\"error\":\"no player inventory\"}");
				return;
			}
			TArray<FInventoryStack> Stacks;
			Char->GetInventory()->GetInventoryStacks(Stacks, false);
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("usedSlots"), Stacks.Num());
			Root->SetArrayField(TEXT("items"), StacksToJson(Stacks));
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolListStorages(const TSharedPtr<FJsonObject>& Args)
	{
		int32 Limit = 25;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 200);
		bool bIncludeEmpty = false;
		Args->TryGetBoolField(TEXT("include_empty"), bIncludeEmpty);
		double NX = 0, NY = 0, NZ = 0;
		const bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX)
			&& Args->TryGetNumberField(TEXT("near_y"), NY)
			&& Args->TryGetNumberField(TEXT("near_z"), NZ);
		double Radius = 200.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, Limit, bIncludeEmpty, bNear, NX, NY, NZ, Radius, &Result]()
		{
			const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Total = 0;
			for (TActorIterator<AFGBuildableStorage> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const FVector Loc = (*It)->GetActorLocation();
				if (bNear && FVector::Dist(Loc, Center) > Radius * 100.0)
				{
					continue;
				}
				++Total;
				if (Items.Num() >= Limit)
				{
					continue;
				}
				TArray<FInventoryStack> Stacks;
				if (UFGInventoryComponent* Inv = StorageInventoryOf(*It))
				{
					Inv->GetInventoryStacks(Stacks, false);
				}
				if (!bIncludeEmpty && Stacks.Num() == 0)
				{
					continue;
				}
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("class"), (*It)->GetClass()->GetName());
				J->SetNumberField(TEXT("x"), Loc.X / 100.0);
				J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				J->SetNumberField(TEXT("z"), Loc.Z / 100.0);
				J->SetArrayField(TEXT("items"), StacksToJson(Stacks));
				Items.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalStorages"), Total);
			Root->SetArrayField(TEXT("storages"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	AFGBuildableFactory* FindFactoryNear(UWorld* World, const FVector& At, double RadiusCm)
	{
		double BestDistance = FMath::Square(RadiusCm);
		AFGBuildableFactory* Best = nullptr;
		for (TActorIterator<AFGBuildableFactory> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			const double Distance = FVector::DistSquared(It->GetActorLocation(), At);
			if (Distance > BestDistance || (Best && Distance == BestDistance)) continue;
			BestDistance = Distance;
			Best = *It;
		}
		return Best;
	}

	FMcpToolResult ToolSetRecipe(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"x,y,z (meters) required\"}")};
		}
		FString Product;
		FString Recipe;
		Args->TryGetStringField(TEXT("product"), Product);
		Args->TryGetStringField(TEXT("recipe"), Recipe);
		if (Product.IsEmpty() && Recipe.IsEmpty())
		{
			return {true, TEXT("{\"error\":\"recipe (exact class or name) or product required\"}")};
		}
		double Radius = 10.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		bool bReadbackFailed = false;
		RunOnGameThread([&World, X, Y, Z, Radius, &Product, &Recipe, &Result, &bReadbackFailed]()
		{
			const FVector C(X * 100.0, Y * 100.0, Z * 100.0);
			AFGBuildableFactory* Mach = Radius >= 0 ? FindFactoryNear(World, C, Radius * 100.0) : nullptr;
			if (!Mach)
			{
				Result = FString::Printf(TEXT("{\"error\":\"no factory within %.0f m\"}"), Radius);
				return;
			}
			AFGBuildableManufacturer* Manu = Cast<AFGBuildableManufacturer>(Mach);
			if (!Manu)
			{
				Result = FString::Printf(TEXT("{\"error\":\"nearest is not a manufacturer\",\"class\":\"%s\"}"), *Mach->GetClass()->GetName());
				return;
			}
			TArray<TSubclassOf<UFGRecipe>> Available;
			Manu->GetAvailableRecipes(Available);
			const FString PF = LowerUnicode(Product);
			FString ChosenName, Candidates;
			TSubclassOf<UFGRecipe> Chosen = nullptr;
			for (TSubclassOf<UFGRecipe> RC : Available)
			{
				const UFGRecipe* RCD0 = RC ? RC.GetDefaultObject() : nullptr;
				if (!RCD0) continue;
				if (!Recipe.IsEmpty())
				{
					if (RC->GetName().Equals(Recipe, ESearchCase::IgnoreCase)
						|| UFGRecipe::GetRecipeName(RC).ToString().Equals(Recipe, ESearchCase::IgnoreCase))
					{
						Chosen = RC;
						if (!RCD0->GetProducts().IsEmpty()) ChosenName = ItemName(RCD0->GetProducts()[0].ItemClass);
						break;
					}
					continue;
				}
				for (const FItemAmount& P : RCD0->GetProducts())
				{
					const FString PN = ItemName(P.ItemClass);
					if (LowerUnicode(PN).Contains(PF))
					{
						Chosen = RC; ChosenName = PN; break;
					}
				}
				if (Chosen) break;
			}
			if (!Chosen)
			{
				if (!Recipe.IsEmpty())
				{
					Result = TEXT("{\"error\":\"exact recipe is not available on this machine\"}");
					return;
				}
				for (TSubclassOf<UFGRecipe> RC : Available)
				{
					const UFGRecipe* RCD0 = RC ? RC.GetDefaultObject() : nullptr;
					if (!RCD0) continue;
					for (const FItemAmount& P : RCD0->GetProducts()) { Candidates += ItemName(P.ItemClass) + TEXT("; "); }
				}
				Result = FString::Printf(TEXT("{\"error\":\"product not in machine recipes\",\"available\":[\"%s\"]}"), *Candidates);
				return;
			}
			if (CurrentRecipeOf(Manu) != Chosen)
			{
				// The native setter requires both buffers to be empty, even for a first recipe.
				for (const TCHAR* Field : {TEXT("mInputInventory"), TEXT("mOutputInventory")})
				{
					if (UFGInventoryComponent* Inventory = Cast<UFGInventoryComponent>(ReflectObjectField(Manu, Field)))
					{
						TArray<FInventoryStack> Stacks;
						Inventory->GetInventoryStacks(Stacks, false);
						if (!Stacks.IsEmpty())
						{
							Result = TEXT("{\"error\":\"empty machine input and output inventories before changing the recipe\"}");
							return;
						}
					}
				}
				Manu->SetRecipe(Chosen);
			}
			// Read the machine back: only report success when the native active recipe matches.
			const TSubclassOf<UFGRecipe> Active = CurrentRecipeOf(Manu);
			bReadbackFailed = Active != Chosen;
			TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
			Reply->SetBoolField(TEXT("recipeSet"), !bReadbackFailed);
			if (bReadbackFailed) Reply->SetStringField(TEXT("error"), TEXT("machine readback does not show the requested recipe"));
			Reply->SetStringField(TEXT("machine"), Mach->GetClass()->GetName());
			Reply->SetStringField(TEXT("product"), ChosenName);
			Reply->SetStringField(TEXT("recipe"), Chosen->GetName());
			Reply->SetStringField(TEXT("recipeName"), UFGRecipe::GetRecipeName(Chosen).ToString());
			Reply->SetStringField(TEXT("activeRecipe"), Active ? Active->GetName() : TEXT("none"));
			Reply->SetNumberField(TEXT("clockPercent"), 100.f * McpInternal::ReflectFloatField(Mach, TEXT("mCurrentPotential"), 1.f));
			Reply->SetNumberField(TEXT("pendingClockPercent"), 100.f * McpInternal::ReflectFloatField(Mach, TEXT("mPendingPotential"), 1.f));
			Result = FinishJson(Reply);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{bReadbackFailed, Result};
	}

	// Downward trace for one point; returns false when nothing was hit.
	bool TraceGroundZ(UWorld* World, double X, double Y, double& OutZ)
	{
		FHitResult Hit;
		FCollisionQueryParams Q(SCENE_QUERY_STAT(McpGroundZ), false);
		if (!World->LineTraceSingleByChannel(Hit, FVector(X * 100.0, Y * 100.0, 50000.0), FVector(X * 100.0, Y * 100.0, -50000.0), ECC_WorldStatic, Q))
			return false;
		OutZ = Hit.ImpactPoint.Z / 100.0;
		return true;
	}

	// Batch form: points [{x,y}] or grid {x0,y0,x1,y1,step_m}, at most McpLogisticsMath::MaxGroundPoints.
	// Replies with compact [x,y,z|null] rows.
	FMcpToolResult ToolGroundZBatch(const TSharedPtr<FJsonObject>& Args)
	{
		TArray<FVector2D> Points;
		const TArray<TSharedPtr<FJsonValue>>* List = nullptr;
		const TSharedPtr<FJsonObject>* Grid = nullptr;
		if (Args->TryGetArrayField(TEXT("points"), List))
		{
			if (List->Num() < 1 || List->Num() > McpLogisticsMath::MaxGroundPoints)
				return {true, TEXT("{\"error\":\"points must hold 1 to 100 {x,y} entries\"}")};
			for (const TSharedPtr<FJsonValue>& Value : *List)
			{
				const TSharedPtr<FJsonObject>* Point = nullptr;
				double PX = 0, PY = 0;
				if (!Value->TryGetObject(Point) || !(*Point)->TryGetNumberField(TEXT("x"), PX) || !(*Point)->TryGetNumberField(TEXT("y"), PY))
					return {true, TEXT("{\"error\":\"each point needs x and y (meters)\"}")};
				Points.Add(FVector2D(PX, PY));
			}
		}
		else if (Args->TryGetObjectField(TEXT("grid"), Grid))
		{
			double X0 = 0, Y0 = 0, X1 = 0, Y1 = 0, Step = 0;
			if (!(*Grid)->TryGetNumberField(TEXT("x0"), X0) || !(*Grid)->TryGetNumberField(TEXT("y0"), Y0)
				|| !(*Grid)->TryGetNumberField(TEXT("x1"), X1) || !(*Grid)->TryGetNumberField(TEXT("y1"), Y1)
				|| !(*Grid)->TryGetNumberField(TEXT("step_m"), Step)
				|| McpLogisticsMath::ForEachGridPoint(X0, Y0, X1, Y1, Step, McpLogisticsMath::MaxGroundPoints,
					[&Points](double PX, double PY) { Points.Add(FVector2D(PX, PY)); }) < 0)
				return {true, TEXT("{\"error\":\"grid needs x0,y0,x1,y1,step_m (meters) giving at most 100 points\"}")};
		}
		UWorld* World = GetGameWorld();
		if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
		FString Result;
		RunOnGameThread([&World, &Points, &Result]()
		{
			FString Rows;
			for (const FVector2D& Point : Points)
			{
				double GroundZ = 0;
				const bool bHit = TraceGroundZ(World, Point.X, Point.Y, GroundZ);
				Rows += FString::Printf(TEXT("%s[%.2f,%.2f,%s]"), Rows.IsEmpty() ? TEXT("") : TEXT(","), Point.X, Point.Y,
					bHit ? *FString::Printf(TEXT("%.2f"), GroundZ) : TEXT("null"));
			}
			Result = FString::Printf(TEXT("{\"count\":%d,\"columns\":[\"x\",\"y\",\"groundZ_m\"],\"points\":[%s]}"), Points.Num(), *Rows);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolGroundZ(const TSharedPtr<FJsonObject>& Args)
	{
		if (Args->HasField(TEXT("points")) || Args->HasField(TEXT("grid"))) return ToolGroundZBatch(Args);
		double X = 0, Y = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y))
		{
			return {true, TEXT("{\"error\":\"x,y (meters), points or grid required\"}")};
		}
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, &Result]()
		{
			FHitResult Hit;
			const FVector Start(X * 100.0, Y * 100.0, 50000.0);
			const FVector End(X * 100.0, Y * 100.0, -50000.0);
			FCollisionQueryParams Q(SCENE_QUERY_STAT(McpGroundZ), false);
			if (World->LineTraceSingleByChannel(Hit, Start, End, ECC_WorldStatic, Q))
			{
				Result = FString::Printf(TEXT("{\"groundZ_m\":%.2f}"), Hit.ImpactPoint.Z / 100.0);
			}
			else
			{
				Result = TEXT("{\"groundZ_m\":null}");
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolResourceNodes(const TSharedPtr<FJsonObject>& Args)
	{
		int32 Limit = 60;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 2000);
		double NX = 0, NY = 0, Radius = 0.0;
		bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX) && Args->TryGetNumberField(TEXT("near_y"), NY);
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		FString ResFilter;
		Args->TryGetStringField(TEXT("resource"), ResFilter);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, Limit, bNear, NX, NY, Radius, &ResFilter, &Result]()
		{
			static const TCHAR* PurityNames[] = { TEXT("Impure"), TEXT("Normal"), TEXT("Pure") };
			TArray<TSharedPtr<FJsonValue>> Items;
			int32 Total = 0;
			const FString RF = LowerUnicode(ResFilter);
			for (TActorIterator<AFGResourceNode> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				const FVector LocPre = (*It)->GetActorLocation();
				if (bNear && Radius > 0.0) { const double ddx = LocPre.X / 100.0 - NX, ddy = LocPre.Y / 100.0 - NY; if (ddx*ddx + ddy*ddy > Radius*Radius) continue; }
				++Total;
				if (Items.Num() >= Limit)
				{
					continue;
				}
				const FString ResName = ItemName((*It)->GetResourceClass());
				if (!RF.IsEmpty() && !LowerUnicode(ResName).Contains(RF)) continue;
				const int32 Purity = (int32)(*It)->GetResourcePurity();
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("resource"), ItemName((*It)->GetResourceClass()));
				J->SetBoolField(TEXT("isDeposit"), It->IsA<AFGResourceDeposit>());
				J->SetStringField(TEXT("purity"), Purity >= 0 && Purity < 3 ? PurityNames[Purity] : TEXT("Unknown"));
				const FVector Loc = (*It)->GetActorLocation();
				J->SetNumberField(TEXT("x"), Loc.X / 100.0);
				J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				J->SetNumberField(TEXT("z"), Loc.Z / 100.0);
				Items.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalNodes"), Total);
			Root->SetArrayField(TEXT("nodes"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolListRecipes(const TSharedPtr<FJsonObject>& Args)
	{
		FString Filter;
		Args->TryGetStringField(TEXT("item"), Filter);
		Filter = LowerUnicode(Filter);
		int32 Limit = 40;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 300);
		int32 Mode = 2; // 0=count only, 1=+product names, 2=full with ingredients
		Args->TryGetNumberField(TEXT("mode"), Mode);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &Filter, Limit, Mode, &Result]()
		{
			// NOTE: do NOT go through AFGGameState::GetRecipeManager() - its member layout
			// differs between our headers (CL491125) and the running game (CL513885).
			// Enumerate recipe classes directly instead (engine calls only, ABI-safe).
			auto AmountsToJson = [](const TArray<FItemAmount>& Amounts)
			{
				TArray<TSharedPtr<FJsonValue>> Arr;
				for (const FItemAmount& A : Amounts)
				{
					TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
					J->SetStringField(TEXT("item"), ItemName(A.ItemClass));
					J->SetNumberField(TEXT("count"), A.Amount);
					Arr.Add(MakeShared<FJsonValueObject>(J));
				}
				return Arr;
			};
			TArray<TSharedPtr<FJsonValue>> Items;
			AFGRecipeManager* RecipeManager = AFGRecipeManager::Get(World);
			int32 Matches = 0;
			UClass* RecipeBase = UFGRecipe::StaticClass();
			for (TObjectIterator<UClass> It; It; ++It)
			{
				UClass* RClass = *It;
				if (!RClass || !IsValid(RClass) || RClass->IsValidLowLevelFast(true) == false) continue;
				if (!RClass || RClass == RecipeBase || !RClass->IsChildOf(RecipeBase))
				{
					continue;
				}
				if (RClass->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated))
				{
					continue;
				}
				const UFGRecipe* CDO = RClass->GetDefaultObject<UFGRecipe>();
				if (!CDO)
				{
					continue;
				}
				FString ProdNamesLower;
				const TArray<FItemAmount>* Products = nullptr;
				if (Mode >= 1)
				{
					Products = &CDO->GetProducts();
					for (const FItemAmount& P : *Products)
					{
						ProdNamesLower += LowerUnicode(ItemName(P.ItemClass)) + TEXT(";");
					}
					if (!Filter.IsEmpty() && !ProdNamesLower.Contains(Filter, ESearchCase::IgnoreCase))
					{
						continue;
					}
				}
				else
				{
					if (!Filter.IsEmpty())
					{
						continue; // filter requires names
					}
				}
				++Matches;
				if (Items.Num() >= Limit)
				{
					continue;
				}
				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetStringField(TEXT("recipe"), RClass ? RClass->GetName() : TEXT("?"));
				if (Mode >= 1 && Products)
				{
					J->SetArrayField(TEXT("products"), AmountsToJson(*Products));
					// Mark buildable recipes: product descriptor carries a hologram class,
					// so the build/build_belt tools can drive it through the game pipeline.
					for (const FItemAmount& P : *Products)
					{
						UClass* PCls = P.ItemClass;
						if (PCls && PCls->IsChildOf(UFGBuildDescriptor::StaticClass()))
						{
							UClass* HC = UFGBuildDescriptor::GetHologramClass(TSubclassOf<UFGBuildDescriptor>(PCls));
							if (HC)
							{
								J->SetBoolField(TEXT("buildable"), true);
								J->SetStringField(TEXT("hologram"), HC->GetName());
								break;
							}
						}
					}
				}
				if (Mode >= 1 && !J->HasField(TEXT("buildable")))
				{
					J->SetNumberField(TEXT("craftDurationSeconds"), UFGRecipe::GetManufacturingDuration(RClass));
					J->SetBoolField(TEXT("unlocked"), RecipeManager && RecipeManager->IsRecipeAvailable(RClass));
					J->SetBoolField(TEXT("alternate"), RClass->GetName().StartsWith(TEXT("Recipe_Alternate_")));
					TArray<TSharedPtr<FJsonValue>> Producers;
					for (const TSubclassOf<UObject>& Producer : UFGRecipe::GetProducedIn(RClass))
					{
						if (!Producer) continue;
						const auto Info = MakeShared<FJsonObject>();
						Info->SetStringField(TEXT("class"), Producer->GetName());
						UObject* Default = Producer->GetDefaultObject();
						const FText Display = McpInternal::ReflectTextField(Default, TEXT("mDisplayName"));
						if (!Display.IsEmpty()) Info->SetStringField(TEXT("name"), Display.ToString());
						if (Producer->IsChildOf(AFGBuildableFactory::StaticClass()))
						{
							Info->SetNumberField(TEXT("basePowerMW"), McpInternal::ReflectFloatField(Default, TEXT("mPowerConsumption")));
						}
						Producers.Add(MakeShared<FJsonValueObject>(Info));
					}
					J->SetArrayField(TEXT("producers"), Producers);
				}
				if (Mode >= 2)
				{
					J->SetArrayField(TEXT("ingredients"), AmountsToJson(CDO->GetIngredients()));
				}
				Items.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalRecipes"), Matches);
			Root->SetArrayField(TEXT("items"), Items);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	UClass* FindClassByPattern(UClass* Base, const FString& Pattern, TArray<FString>& OutNearMatches)
	{
		const FString P = LowerUnicode(Pattern);
		UClass* Best = nullptr;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* C = *It;
			if (!C || !IsValid(C) || C->IsValidLowLevelFast(true) == false) continue;
			if (!C || C == Base || !C->IsChildOf(Base))
			{
				continue;
			}
			if (C->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated))
			{
				continue;
			}
			const FString CName = LowerUnicode(C->GetName());
			if (CName == P)
			{
				return C; // exact class name wins immediately
			}
			if (CName.Contains(P))
			{
				if (!Best)
				{
					Best = C;
				}
				if (OutNearMatches.Num() < 8)
				{
					OutNearMatches.Add(C->GetName());
				}
			}
		}
		return Best;
	}

	TSubclassOf<UFGItemDescriptor> FindItemDescriptor(const FString& Query, TArray<FString>& OutNearMatches)
	{
		const FString Q = LowerUnicode(Query);
		UClass* Exact = nullptr;
		UClass* Partial = nullptr;
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* C = *It;
			if (!C || !IsValid(C) || C->IsValidLowLevelFast(true) == false) continue;
			if (!C || !C->IsChildOf(UFGItemDescriptor::StaticClass()))
			{
				continue;
			}
			if (C->HasAnyClassFlags(EClassFlags::CLASS_Abstract))
			{
				continue;
			}
			const FString Disp = LowerUnicode(UFGItemDescriptor::GetItemName(C).ToString());
			const FString CName = LowerUnicode(C->GetName());
			if (Disp == Q || CName == Q)
			{
				Exact = C;
				break;
			}
			if (!Partial && (Disp.Contains(Q) || CName.Contains(Q)))
			{
				Partial = C;
			}
			if ((Disp.Contains(Q) || CName.Contains(Q)) && OutNearMatches.Num() < 8)
			{
				OutNearMatches.Add(UFGItemDescriptor::GetItemName(C).ToString());
			}
		}
		return (Exact ? Exact : Partial);
	}

	FMcpToolResult ToolGiveItem(const TSharedPtr<FJsonObject>& Args)
	{
		FString ItemQuery;
		if (!Args->TryGetStringField(TEXT("item"), ItemQuery) || ItemQuery.IsEmpty())
		{
			return {true, TEXT("{\"error\":\"item (display name or class) required\"}")};
		}
		int32 Count = 1;
		Args->TryGetNumberField(TEXT("count"), Count);
		if (Count < 0) { Count = FMath::Clamp(Count, -10000, -1); }
		else { Count = FMath::Clamp(Count, 1, 10000); }
		double NX = 0, NY = 0, NZ = 0;
		const bool bStorage = Args->TryGetNumberField(TEXT("storage_x"), NX)
			&& Args->TryGetNumberField(TEXT("storage_y"), NY)
			&& Args->TryGetNumberField(TEXT("storage_z"), NZ);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, &ItemQuery, Count, bStorage, NX, NY, NZ, &Result]()
		{
			TArray<FString> Near;
			TSubclassOf<UFGItemDescriptor> Desc = FindItemDescriptor(ItemQuery, Near);
			if (!Desc)
			{
				FString List;
				for (const FString& N : Near) { List += N + TEXT("; "); }
				Result = FString::Printf(TEXT("{\"error\":\"item not found\",\"nearMatches\":[\"%s\"]}"), *List);
				return;
			}
			UFGInventoryComponent* TargetInv = nullptr;
			auto PropInv=[&](AActor* A,const TCHAR* Name)->UFGInventoryComponent*
			{
				for (TFieldIterator<FObjectProperty> Pit(A->GetClass()); Pit; ++Pit)
				{
					if (FCString::Stricmp(*Pit->GetName(), Name) == 0)
					{
						UObject* V = Pit->GetObjectPropertyValue(A);
						return Cast<UFGInventoryComponent>(V);
					}
				}
				return nullptr;
			};
			if (bStorage)
			{
				const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
				// fuel generators within 15 m win over storages at any distance
				for (TActorIterator<AFGBuildableGeneratorFuel> It(World); It; ++It)
				{
					if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
					const float D = FVector::Dist((*It)->GetActorLocation(), Center);
					if (D < 1500.f)
					{
						TargetInv = (*It)->GetFuelInventory();
						if (!TargetInv) TargetInv = PropInv(*It, TEXT("mFuelInventory"));
						if (!TargetInv)
						{
							TArray<UFGInventoryComponent*> Invs;
							(*It)->GetComponents<UFGInventoryComponent>(Invs);
							for (UFGInventoryComponent* I : Invs)
							{
								if (I) { TargetInv = I; break; }
							}
						}
						if (TargetInv) break;
					}
				}
			}
			if (bStorage)
			{
				if (!TargetInv)
				{
					const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
					float BestDist = TNumericLimits<float>::Max();
					for (TActorIterator<AFGBuildableStorage> It(World); It; ++It)
					{
						if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
						const float D = FVector::Dist((*It)->GetActorLocation(), Center);
						UFGInventoryComponent* SI = StorageInventoryOf(*It);
						if (!SI) SI = PropInv(*It, TEXT("mInventory"));
						if (D < BestDist && SI)
						{
							BestDist = D;
							TargetInv = SI;
						}
					}
					if (!TargetInv)
					{
						// generators: fill the fuel inventory when pointing at one
						for (TActorIterator<AFGBuildableGeneratorFuel> It(World); It; ++It)
						{
							if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
							const float D = FVector::Dist((*It)->GetActorLocation(), Center);
							if (D < 3000.f && (*It)->GetFuelInventory())
							{
								TargetInv = (*It)->GetFuelInventory();
								break;
							}
						}
					}
					if (!TargetInv)
					{
						APlayerController* PC0 = World->GetFirstPlayerController();
						AFGCharacterPlayer* Ch0 = PC0 ? Cast<AFGCharacterPlayer>(PC0->GetPawn()) : nullptr;
						if (Ch0) TargetInv = Ch0->GetInventory(); // fell back to player inventory, caller can move it via UI/belt
					}
				}
			}
			else
			{
				APlayerController* PC = World->GetFirstPlayerController();
				AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
				TargetInv = Char ? Char->GetInventory() : nullptr;
			}
			if (!TargetInv)
			{
				Result = TEXT("{\"error\":\"no target inventory\"}");
				return;
			}
			const FInventoryItem Item(Desc);
			if (Count < 0)
			{
				const int32 Want = -Count;
				const int32 Have = TargetInv->GetNumItems(Desc);
				const int32 Rem = FMath::Min(Want, Have);
				if (Rem > 0) { TargetInv->Remove(Desc, Rem); }
				Result = FString::Printf(TEXT("{\"item\":\"%s\",\"removed\":%d,\"requested\":%d}"), *UFGItemDescriptor::GetItemName(Desc).ToString(), Rem, Want);
			}
			else
			{
				int32 Added = 0;
				for (int32 i = 0; i < Count; ++i)
				{
					if (!TargetInv->AddItem(Item))
					{
						break;
					}
					++Added;
				}
				const AActor* Tgt = TargetInv->GetOwner();
				const FString TgtCls = Tgt ? Tgt->GetClass()->GetName() : TEXT("?");
				int32 DbgGen = 0, DbgSto = 0;
				FString DbgInv;
				AFGBuildableGeneratorFuel* NearGen = nullptr;
				float NearD = TNumericLimits<float>::Max();
				for (TActorIterator<AFGBuildableGeneratorFuel> It(World); It; ++It) { ++DbgGen; const float D = FVector::Dist((*It)->GetActorLocation(), FVector(NX*100.0,NY*100.0,NZ*100.0)); if (D < NearD) { NearD = D; NearGen = *It; } }
				for (TActorIterator<AFGBuildableStorage> It(World); It; ++It) { ++DbgSto; }
				if (NearGen)
				{
					TArray<UFGInventoryComponent*> Invs;
					NearGen->GetComponents<UFGInventoryComponent>(Invs);
					DbgInv = FString::Printf(TEXT("neargen=%s d=%.1f comps=%d"), *NearGen->GetClass()->GetName(), NearD / 100.0, Invs.Num());
					for (UFGInventoryComponent* I : Invs) DbgInv += FString::Printf(TEXT("|%s"), *GetNameSafe(I));
				}
				Result = FString::Printf(TEXT("{\"item\":\"%s\",\"added\":%d,\"requested\":%d,\"target\":\"%s\",\"bStorage\":%s,\"gens\":%d,\"stor\":%d,\"dbg\":\"%s\"}"), *UFGItemDescriptor::GetItemName(Desc).ToString(), Added, Count, *TgtCls, bStorage ? TEXT("true") : TEXT("false"), DbgGen, DbgSto, *DbgInv);
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// =====================================================================
	// Hologram build pipeline - everything is built exactly like the player
	// does it with the build gun: spawn hologram from recipe, feed it hit
	// results (placement/snap/ground logic runs inside game code), step
	// multi-step placement ("clicks"), validate through the game's own
	// rules and finally Construct() - which spawns the real buildable(s)
	// with proper spline geometry, connector snapping, power linking and
	// child support poles.
	// =====================================================================

	FHitResult MakePointHit(const FVector& Pos, AActor* TargetActor, const FVector& Normal)
	{
		// This engine build's FHitResult identifies the hit actor via HitObjectHandle
		// (FActorInstanceHandle); there is no Actor/bStartInside/TraceTag member.
		FHitResult Hit;
		Hit.Init(Pos, Pos);
		Hit.bBlockingHit = true;
		Hit.Time = 0.f;
		Hit.Distance = 0.f;
		Hit.Location = Pos;
		Hit.ImpactPoint = Pos;
		Hit.Normal = Normal.GetSafeNormal();
		Hit.ImpactNormal = Hit.Normal;
		if (TargetActor)
		{
			Hit.HitObjectHandle = FActorInstanceHandle(TargetActor);
		}
		return Hit;
	}

	// Resolve a user query ("smelter", "Conveyor Belt Mk1", "Build_SmelterMk1"...) to a
	// recipe whose product is a build descriptor with a hologram class.
	// Prefers exact class matches, then unlocked recipes over locked ones when multiple
	// recipes share a display name (e.g. standalone vs HUB-integrated Biomass Burner).
	bool ResolveBuildRecipe(const FString& Query, TSubclassOf<UFGRecipe>& OutRecipe, FString& OutProduct, TArray<FString>& Near)
	{
		const FString Q = LowerUnicode(Query);
		UClass* RecipeBase = UFGRecipe::StaticClass();
		UWorld* World = GetGameWorld();
		AFGRecipeManager* Recipes = World ? AFGRecipeManager::Get(World) : nullptr;

		TSubclassOf<UFGRecipe> BestRecipe = nullptr;
		FString BestProduct;
		int BestScore = -1;

		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* RClass = *It;
			if (!RClass || !IsValid(RClass) || RClass->IsValidLowLevelFast(true) == false) continue;
			if (RClass == RecipeBase || !RClass->IsChildOf(RecipeBase)) continue;
			if (RClass->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated)) continue;
			const UFGRecipe* CDO = RClass->GetDefaultObject<UFGRecipe>();
			if (!CDO) continue;
			const FString RClassName = RClass->GetName();
			const FString RClassLow = LowerUnicode(RClassName);
			const bool bUnlocked = Recipes && Recipes->IsRecipeAvailable(RClass);
			const bool bStandard = !RClassLow.Contains(TEXT("integrated")) && !RClassLow.Contains(TEXT("alternate"));

			for (const FItemAmount& P : CDO->GetProducts())
			{
				UClass* PCls = P.ItemClass;
				if (!PCls || !PCls->IsChildOf(UFGBuildDescriptor::StaticClass())) continue;
				if (!UFGBuildDescriptor::GetHologramClass(TSubclassOf<UFGBuildDescriptor>(PCls))) continue;
				const FString DispRaw = UFGItemDescriptor::GetItemName(PCls).ToString();
				const FString Disp = LowerUnicode(DispRaw);
				const FString CName = LowerUnicode(PCls->GetName());
				const bool bExactClass = (RClassLow == Q)
					|| (Q == TEXT("build_hub_c") && RClass->GetFName() == TEXT("Recipe_TradingPost_C"));
				const bool bExactName = (Disp == Q || CName == Q);
				const bool bPartial = !bExactClass && !bExactName && (Disp.Contains(Q) || CName.Contains(Q));
				if (!bExactClass && !bExactName && !bPartial) continue;

				if (bPartial && Near.Num() < 8) Near.AddUnique(DispRaw);

				McpRouteHelpers::FRecipeCandidate Cand;
				Cand.bExactClass = bExactClass;
				Cand.bExactName = bExactName;
				Cand.bPartial = bPartial;
				Cand.bUnlocked = bUnlocked;
				Cand.bStandard = bStandard;
				Cand.NameLength = RClassName.Len();
				const int Score = McpRouteHelpers::ScoreRecipeCandidate(Cand);
				if (Score > BestScore || (Score == BestScore && BestRecipe && RClassName < BestRecipe->GetName()))
				{
					BestScore = Score;
					BestRecipe = RClass;
					BestProduct = DispRaw;
				}
			}
		}
		if (BestRecipe)
		{
			OutRecipe = BestRecipe;
			OutProduct = BestProduct;
			return true;
		}
		return false;
	}

	bool FindBuildRecipeForClass(UClass* BuildableClass, TSubclassOf<UFGRecipe>& OutRecipe, FString& OutProduct)
	{
		if (!BuildableClass) return false;
		UClass* RecipeBase = UFGRecipe::StaticClass();
		for (TObjectIterator<UClass> It; It; ++It)
		{
			UClass* RClass = *It;
			if (!RClass || !IsValid(RClass) || RClass->IsValidLowLevelFast(true) == false) continue;
			if (RClass == RecipeBase || !RClass->IsChildOf(RecipeBase)) continue;
			if (RClass->HasAnyClassFlags(EClassFlags::CLASS_Abstract | EClassFlags::CLASS_Deprecated)) continue;
			const UFGRecipe* CDO = RClass->GetDefaultObject<UFGRecipe>();
			if (!CDO) continue;
			for (const FItemAmount& P : CDO->GetProducts())
			{
				UClass* PCls = P.ItemClass;
				if (!PCls || !PCls->IsChildOf(UFGBuildDescriptor::StaticClass())) continue;
				const TSubclassOf<UFGBuildDescriptor> BuildDesc(PCls);
				if (!UFGBuildDescriptor::GetHologramClass(BuildDesc)) continue;
				if (UFGBuildDescriptor::GetBuildClass(BuildDesc) == BuildableClass)
				{
					OutRecipe = RClass;
					OutProduct = UFGItemDescriptor::GetItemName(PCls).ToString();
					return true;
				}
			}
		}
		return false;
	}

	void ApplyHologramYaw(AFGHologram* H, double TargetYaw, const FHitResult& Hit, bool bUpdatePlacement)
	{
		if (!H) return;
		const float CurYaw = H->GetActorRotation().Yaw;
		const float DeltaDeg = FMath::UnwindDegrees(static_cast<float>(TargetYaw) - CurYaw);
		if (!FMath::IsNearlyZero(DeltaDeg, 0.5f))
		{
			const int32 Step = H->GetRotationStep();
			if (Step > 0)
			{
				const int32 Clicks = FMath::RoundToInt(DeltaDeg / static_cast<float>(Step));
				if (Clicks != 0) H->ScrollRotate(Clicks, 1);
			}
			else
			{
				H->ScrollRotate(FMath::RoundToInt(DeltaDeg), 1);
			}
			if (bUpdatePlacement)
			{
				H->UpdateHologramPlacement(Hit);
			}
			const float AfterDeg = FMath::UnwindDegrees(static_cast<float>(TargetYaw) - H->GetActorRotation().Yaw);
			if (bUpdatePlacement && !FMath::IsNearlyZero(AfterDeg, 1.0f))
			{
				H->SetScrollRotateValue(H->GetScrollRotateValue() + FMath::RoundToInt(AfterDeg));
				H->UpdateHologramPlacement(Hit);
			}
		}
	}

	FString HoloDisqualifierText(AFGHologram* H)
	{
		TArray<TSubclassOf<UFGConstructDisqualifier>> Disqs;
		H->GetConstructDisqualifiers(Disqs);
		FString Out;
		for (TSubclassOf<UFGConstructDisqualifier> D : Disqs)
		{
			if (!D) continue;
			const FString Name = D->GetName();
			const FString Text = UFGConstructDisqualifier::GetDisqualifyingText(D).ToString();
			if (!Out.IsEmpty()) Out += TEXT("; ");
			Out += Name + (Text.IsEmpty() ? FString() : FString::Printf(TEXT(" (%s)"), *Text));
		}
		return Out;
	}

	// Validate + construct + reconcile build cost against the player inventory.
	// Destroys the hologram on every path. Returns a JSON result string.
	FString CompleteHologram(AFGHologram* H, UWorld* World, const FString& Label, bool bDryRun,
		const McpInternal::FWallet& Wallet, bool bAllowSnappedNodePlacement = false,
		TArray<FItemAmount>* PreviewCost = nullptr, McpInternal::FBuildOutcome* Outcome = nullptr, bool bDetails = false)
	{
		if (!H) return FString::Printf(TEXT("{\"error\":\"%s: hologram spawn failed\"}"), *Label);

		const bool bIgnoreUnaffordableDryRun = bDryRun && Outcome && Outcome->bIgnoreUnaffordableDryRun;
		const bool bIgnoreFloorDryRun = bDryRun && Outcome && Outcome->bIgnoreFloorDryRun;
		const TArray<FItemAmount> PreCost = McpInternal::MergeAmounts(H->GetCost(true));

		UFGInventoryComponent* Inv = Wallet.Inventory;
		if (bIgnoreUnaffordableDryRun || Wallet.Depot)
		{
			Inv = NewObject<UFGInventoryComponent>(World->GetWorldSettings());
			Inv->Resize(FMath::Max(32, PreCost.Num() * 4));
			for (const FItemAmount& Line : PreCost)
			{
				const int32 Amt = bIgnoreUnaffordableDryRun ? Line.Amount : FMath::Min(Line.Amount, Wallet.Count(Line.ItemClass));
				if (Amt > 0) Inv->AddStack(FInventoryStack(Amt, Line.ItemClass), true);
			}
		}

		// The game keeps FGCDInitializing on the disqualifier list until the hologram
		// has ticked a few times after spawn. We run synchronously on the game thread,
		// so pump the hologram's own Tick() (public virtual, exported) to fast-forward
		// that initialization instead of waiting for real frames.
		for (int32 t = 0; t < 60; ++t)
		{
			H->ValidatePlacementAndCost(Inv);
			if (H->CanConstruct()) break;
			TArray<TSubclassOf<UFGConstructDisqualifier>> DqNow;
			H->GetConstructDisqualifiers(DqNow);
			bool bInitializing = false;
			for (TSubclassOf<UFGConstructDisqualifier> D : DqNow)
			{
				if (D && (LowerUnicode(D->GetName()).Contains(TEXT("initializing")) || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)))
				{
					bInitializing = true;
					break;
				}
			}
			if (!bInitializing) break;
			if (!H->HasActorBegunPlay())
			{
				H->DispatchBeginPlay();
			}
			H->Tick(0.05f);
		}

		H->ValidatePlacementAndCost(Inv);
		const auto CanIgnoreDisqualifier = [bAllowSnappedNodePlacement, bIgnoreUnaffordableDryRun, bIgnoreFloorDryRun](TSubclassOf<UFGConstructDisqualifier> D)
		{
			if (!D) return false;
			const FString Name = LowerUnicode(D->GetName());
			if (Name.Contains(TEXT("initializing")) || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)) return true;
			if (bAllowSnappedNodePlacement && D->GetFName() == FName(TEXT("FGCDInvalidPlacement"))) return true;
			if (bIgnoreUnaffordableDryRun && Name.Contains(TEXT("unaffordable"))) return true;
			if (bIgnoreFloorDryRun && Name.Contains(TEXT("invalidfloor"))) return true;
			return false;
		};
		const TArray<FItemAmount> Cost = McpInternal::MergeAmounts(H->GetCost(true));
		const bool bCanPay = Wallet.CanPay(Cost);
		if (PreviewCost) *PreviewCost = Cost;

		if (bDryRun)
		{
			const FString Dq = HoloDisqualifierText(H);
			// Mirror the real path: init/soft disqualifiers do not block construction.
			bool bValid = H->CanConstruct();
			bool bOverlap = false;
			TArray<TSubclassOf<UFGConstructDisqualifier>> DqDry;
			H->GetConstructDisqualifiers(DqDry);
			for (TSubclassOf<UFGConstructDisqualifier> D : DqDry)
			{
				if (!D || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)) continue;
				const FString DN = LowerUnicode(D->GetName());
				if (DN.Contains(TEXT("encroaching")) || DN.Contains(TEXT("overlap")) || DN.Contains(TEXT("occupied")))
				{
					bOverlap = true;
				}
			}
			if (!bValid)
			{
				bValid = DqDry.Num() > 0;
				for (TSubclassOf<UFGConstructDisqualifier> D : DqDry)
				{
					if (!CanIgnoreDisqualifier(D))
					{
						bValid = false;
						break;
					}
				}
			}
			const FVector HL = H->GetActorLocation();
			const FRotator HR = H->GetActorRotation();
			FBox HB(ForceInit);
			TArray<McpBlueprintMath::FOrientedBox2D> OrientedBoxes;
			TArray<const FFGClearanceData*> Clearances;
			H->GetClearanceData(Clearances);
			const FTransform HoloTransform = H->GetActorTransform();
			for (const FFGClearanceData* CD : Clearances)
			{
				if (!CD || !CD->IsValid() || CD->Type == EClearanceType::CT_Soft) continue;
				const FTransform WorldXform = CD->RelativeTransform * HoloTransform;
				HB += CD->ClearanceBox.TransformBy(WorldXform);
				const FVector LocalCenter = CD->ClearanceBox.GetCenter();
				const FVector LocalExtent = CD->ClearanceBox.GetExtent();
				const FVector AbsScale = WorldXform.GetScale3D().GetAbs();
				const FVector WorldCenter = WorldXform.TransformPosition(LocalCenter);
				const double YawDeg = WorldXform.GetRotation().Rotator().Yaw;
				const double HalfX = LocalExtent.X * AbsScale.X;
				const double HalfY = LocalExtent.Y * AbsScale.Y;
				const double HalfZ = LocalExtent.Z * AbsScale.Z;
				OrientedBoxes.Add(McpBlueprintMath::FOrientedBox2D{
					WorldCenter.X, WorldCenter.Y, HalfX, HalfY, YawDeg,
					WorldCenter.Z - HalfZ, WorldCenter.Z + HalfZ
				});
			}
			if (Outcome)
			{
				Outcome->bValid = bValid;
				Outcome->bCanPay = bCanPay;
				Outcome->bOverlap = bOverlap;
				Outcome->Location = HL;
				Outcome->Rotation = HR;
				Outcome->Bounds = HB;
				Outcome->OrientedClearances = MoveTemp(OrientedBoxes);
				Outcome->Disqualifiers = Dq;
				Outcome->Cost = Cost;
			}
			TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
			Reply->SetBoolField(TEXT("dryRun"), true);
			Reply->SetBoolField(TEXT("valid"), bValid && bCanPay);
			Reply->SetStringField(TEXT("reasons"), Dq);
			Reply->SetObjectField(TEXT("at"), McpArchitecture::PointJson(HL / 100.0));
			if (bDetails)
			{
				Reply->SetObjectField(TEXT("rotation"), McpArchitecture::RotationJson(HR));
				Reply->SetStringField(TEXT("hologram"), H->GetClass()->GetName());
				if (const auto Class = AFGBuildable::GetBuildableClassFromRecipe(H->GetRecipe()))
					Reply->SetStringField(TEXT("class"), Class->GetName());
				Reply->SetArrayField(TEXT("cost"), McpInternal::AmountsToJson(Cost));
				Reply->SetBoolField(TEXT("affordable"), bCanPay);
				if (HB.IsValid)
				{
					TSharedRef<FJsonObject> Bounds = MakeShared<FJsonObject>();
					Bounds->SetObjectField(TEXT("min"), McpArchitecture::PointJson(HB.Min / 100.0));
					Bounds->SetObjectField(TEXT("max"), McpArchitecture::PointJson(HB.Max / 100.0));
					Reply->SetObjectField(TEXT("clearanceBounds"), Bounds);
				}
				FBox MeshBounds(ForceInit);
				TArray<UStaticMeshComponent*> Meshes;
				H->GetComponents(Meshes);
				for (const UStaticMeshComponent* Mesh : Meshes)
				{
					if (Mesh && Mesh->GetStaticMesh() && Mesh->IsVisible())
						MeshBounds += Mesh->CalcBounds(Mesh->GetComponentTransform().GetRelativeTransform(HoloTransform)).GetBox();
				}
				if (MeshBounds.IsValid)
				{
					TSharedRef<FJsonObject> Mesh = MakeShared<FJsonObject>();
					Mesh->SetObjectField(TEXT("min"), McpArchitecture::PointJson(MeshBounds.Min / 100.0));
					Mesh->SetObjectField(TEXT("max"), McpArchitecture::PointJson(MeshBounds.Max / 100.0));
					Reply->SetObjectField(TEXT("localMeshBounds"), Mesh);
				}
			}
			H->Destroy();
			return FinishJson(Reply);
		}
		if (!H->CanConstruct())
		{
			// FGCDInitializing is UI noise: Construct() succeeds without it cleared
			// (verified live). Soft disqualifiers (yellow clearance warnings) are
			// buildable in vanilla too. The explicit synthetic-node option also
			// allows the placement warning for an extractor that snapped successfully.
			TArray<TSubclassOf<UFGConstructDisqualifier>> DqSoft;
			H->GetConstructDisqualifiers(DqSoft);
			bool bOnlyInit = DqSoft.Num() > 0;
			for (TSubclassOf<UFGConstructDisqualifier> D : DqSoft)
			{
				if (!CanIgnoreDisqualifier(D))
				{
					bOnlyInit = false;
					break;
				}
			}
			if (bOnlyInit)
			{
				H->ResetConstructDisqualifiers();
				H->SetPlacementMaterialState(EHologramMaterialState::HMS_OK);
			}
			else
			{
				const FString Dq = HoloDisqualifierText(H);
				if (Outcome)
				{
					Outcome->bValid = false;
					Outcome->bCanPay = bCanPay;
					Outcome->Disqualifiers = Dq;
					Outcome->Cost = Cost;
				}
				H->Destroy();
				return FString::Printf(TEXT("{\"error\":\"placement rejected by game rules\",\"holoClass\":\"%s\",\"reasons\":\"%s\"}"),
					*H->GetClass()->GetName(), *Dq);
			}
		}

		if (!bCanPay || !Wallet.Debit(Cost))
		{
			if (Outcome)
			{
				Outcome->bCanPay = false;
				Outcome->Cost = Cost;
			}
			H->Destroy();
			return TEXT("{\"error\":\"selected wallet cannot cover full hologram cost\"}");
		}

		TArray<AActor*> Children;
		AActor* Built = nullptr;
		UWorld* BuildWorld = H->GetWorld();
		const FVector HoloPos = H->GetActorLocation();
		const FRotator HoloRot = H->GetActorRotation();
		auto DoConstructOnce = [&](void) -> AActor*
		{
			// A default FNetConstructionID{-1,0,0} never gets its construction ACK,
			// which can leave spawned buildables in limbo (ghost builds: Construct
			// returns an actor that vanishes right after). Mint a real id like the
			// game's build gun does.
			FNetConstructionID NetID;
			if (AFGBuildableSubsystem* Sub = AFGBuildableSubsystem::Get(H))
				NetID = Sub->GetNewNetConstructionID();
			TArray<AActor*> Kids;
			AActor* B = nullptr;
			if (AFGBuildableHologram* BH = Cast<AFGBuildableHologram>(H))
				B = BH->Construct(Kids, NetID);
			else
				B = H->Construct(Kids, NetID);
			Children.Append(Kids);
			return B;
		};
		const auto CountNear = [&]() -> int32
		{
			int32 Count = 0;
			for (TActorIterator<AFGBuildable> It(BuildWorld); It; ++It)
			{
				if (IsValid(*It) && FVector::DistSquared(It->GetActorLocation(), HoloPos) < 10000.0)
					++Count;
			}
			if (AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(BuildWorld))
			{
				for (const auto& Group : LW->GetAllLightweightBuildableInstances())
				{
					for (const FRuntimeBuildableInstanceData& Instance : Group.Value)
					{
						if (Instance.BuiltWithRecipe && FVector::DistSquared(Instance.Transform.GetTranslation(), HoloPos) < 10000.0)
							++Count;
					}
				}
			}
			return Count;
		};
		const int32 Before = CountNear();
		Built = DoConstructOnce();
		const bool bVerified = IsValid(Built) || CountNear() > Before
			|| Children.ContainsByPredicate([](AActor* Child) { return IsValid(Child); });
		H->Destroy();

		if (!bVerified)
		{
			for (const FItemAmount& Line : Cost) Wallet.Credit(FInventoryStack(Line.Amount, Line.ItemClass));
			return FString::Printf(TEXT("{\"error\":\"%s: construct produced no registered actor\"}"), *Label);
		}
		int32 Deducted = 0;
		for (const FItemAmount& Line : Cost) Deducted += Line.Amount;

		const bool bHasBuilt = Built && IsValid(Built);
		const FVector Loc = bHasBuilt ? Built->GetActorLocation() : HoloPos;
		const FRotator Rot = bHasBuilt ? Built->GetActorRotation() : HoloRot;
		if (Outcome)
		{
			Outcome->bValid = true;
			Outcome->bBuilt = true;
			Outcome->bCanPay = true;
			Outcome->Location = Loc;
			Outcome->Rotation = Rot;
			Outcome->Cost = Cost;
			Outcome->BuiltActor = bHasBuilt ? Built : nullptr;
		}
		const FString Cls = bHasBuilt ? Built->GetClass()->GetName() : TEXT("lightweight-instance");
		return FString::Printf(TEXT("{\"built\":\"%s\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"yaw\":%.0f,\"children\":%d,\"extraCostDeducted\":%d}"),
			*Cls, Loc.X / 100.0, Loc.Y / 100.0, Loc.Z / 100.0,
			Rot.Yaw, Children.Num(), Deducted);
	}

	FMcpToolResult ToolBuild(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* PreviewCost = nullptr,
		McpInternal::FBuildOutcome* Outcome = nullptr, double MaxNodeSnapCm = 12000.0,
		TMap<FString, TPair<TSubclassOf<UFGRecipe>, FString>>* RecipeCache = nullptr)
	{
		FString Query;
		if (!Args->TryGetStringField(TEXT("query"), Query) || Query.IsEmpty())
		{
			return {true, TEXT("{\"error\":\"query (product display name or class, e.g. 'Smelter' / 'Foundation') required\"}")};
		}
		double X = 0, Y = 0, Z = 0, Yaw = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}
		const bool bHasYaw = Args->TryGetNumberField(TEXT("yaw"), Yaw);
		bool bSnapHypertube = false;
		if (Args->HasField(TEXT("snap_hypertube")) && !Args->TryGetBoolField(TEXT("snap_hypertube"), bSnapHypertube))
			return McpArchitecture::ArchError(TEXT("snap_hypertube must be a boolean"));
		if (Query.Equals(TEXT("Build_PipeHyperStart_C"), ESearchCase::IgnoreCase))
			Query = TEXT("Recipe_PipeHyperStart_C");
		bool bExact = false, bDetails = false;
		Args->TryGetBoolField(TEXT("exact"), bExact);
		Args->TryGetBoolField(TEXT("details"), bDetails);
		double Pitch = 0.0, Roll = 0.0;
		const bool bTilt = Args->HasField(TEXT("pitch")) || Args->HasField(TEXT("roll"));
		if (!FMath::IsFinite(X) || !FMath::IsFinite(Y) || !FMath::IsFinite(Z) || !FMath::IsFinite(Yaw)
			|| (Args->HasField(TEXT("pitch")) && !Args->TryGetNumberField(TEXT("pitch"), Pitch))
			|| (Args->HasField(TEXT("roll")) && !Args->TryGetNumberField(TEXT("roll"), Roll))
			|| !FMath::IsFinite(Pitch) || !FMath::IsFinite(Roll) || (bTilt && !bExact)
			|| FVector(X, Y, Z).GetAbsMax() > 100000.0)
			return McpArchitecture::ArchError(TEXT("valid world coordinates and angles required; pitch/roll require exact:true"));
		Yaw = FRotator::NormalizeAxis(Yaw);
		FVector TraceStart, TraceEnd;
		const bool bTrace = Args->HasField(TEXT("surface"));
		const TSharedPtr<FJsonObject>* Surface = nullptr;
		const TSharedPtr<FJsonObject>* From = nullptr;
		const TSharedPtr<FJsonObject>* To = nullptr;
		if (bTrace && (!Args->TryGetObjectField(TEXT("surface"), Surface)
			|| !(*Surface)->TryGetObjectField(TEXT("from"), From) || !(*Surface)->TryGetObjectField(TEXT("to"), To)
			|| !McpArchitecture::ReadPoint(*From, TraceStart) || !McpArchitecture::ReadPoint(*To, TraceEnd)
			|| FVector::DistSquared(TraceStart, TraceEnd) < 1.0 || FVector::DistSquared(TraceStart, TraceEnd) > FMath::Square(3000.0)))
			return McpArchitecture::ArchError(TEXT("surface requires from and to points 0.01 to 30 m apart"));
		double FlatZ = 0;
		const bool bFlat = Args->TryGetNumberField(TEXT("flat_z"), FlatZ);
		if (bSnapHypertube && (bExact || bTrace || bFlat || bHasYaw))
			return McpArchitecture::ArchError(TEXT("snap_hypertube uses the socket transform and cannot be combined with exact, surface, flat_z or yaw"));
		if (bFlat && (!FMath::IsFinite(FlatZ) || FMath::Abs(FlatZ) > 100000.0))
			return McpArchitecture::ArchError(TEXT("flat_z must be a valid world height"));
		bool DryRun = false;
		const bool bDry = Args->TryGetBoolField(TEXT("dry_run"), DryRun) && DryRun;
		bool bAllowSyntheticNodePlacement = false;
		Args->TryGetBoolField(TEXT("allow_synthetic_node_placement"), bAllowSyntheticNodePlacement);
		// grid: snap x,y to world-grid cell centers (cell size g, centers at k*g + g/2,
		// which is exactly how the game's 8m foundation grid sits around world origin).
		double Grid = 0;
		Args->TryGetNumberField(TEXT("grid"), Grid);
		if (!FMath::IsFinite(Grid) || (Grid > 0.0 && (Grid < 0.001 || Grid > 100000.0)))
			return McpArchitecture::ArchError(TEXT("grid must be 0.001 to 100000 meters when enabled"));
		if (Grid > 0.0)
		{
			const double G = Grid * 100.0;
			X = (FMath::FloorToDouble(X * 100.0 / G) * G + G * 0.5) / 100.0;
			Y = (FMath::FloorToDouble(Y * 100.0 / G) * G + G * 0.5) / 100.0;
		}

		McpInternal::FWallet Wallet;
		if (!Wallet.Read(Args)) return {true, TEXT("{\"error\":\"invalid charge_from or storage coordinates\"}")};
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&]()
		{
			TSubclassOf<UFGRecipe> Recipe = nullptr;
			FString ProductName;
			TArray<FString> Near;
			const auto* Cached = RecipeCache ? RecipeCache->Find(Query) : nullptr;
			if (Cached)
			{
				Recipe = Cached->Key;
				ProductName = Cached->Value;
			}
			else if (!ResolveBuildRecipe(Query, Recipe, ProductName, Near))
			{
				FString List;
				for (const FString& N : Near) { List += N + TEXT("; "); }
				Result = FString::Printf(TEXT("{\"error\":\"no buildable recipe matched\",\"nearMatches\":[\"%s\"]}"), *List);
				return;
			}

			if (RecipeCache && !Cached) RecipeCache->Emplace(Query, TPair<TSubclassOf<UFGRecipe>, FString>(Recipe, ProductName));
			AFGRecipeManager* Recipes = AFGRecipeManager::Get(World);
			if (!Recipes || !Recipes->IsRecipeAvailable(Recipe))
			{
				Result = FString::Printf(
					TEXT("{\"error\":\"build recipe is locked: %s (%s)\",\"recipe\":\"%s\",\"product\":\"%s\"}"),
					*McpInternal::McpJsonEscape(ProductName), *McpInternal::McpJsonEscape(Recipe->GetName()),
					*McpInternal::McpJsonEscape(Recipe->GetName()), *McpInternal::McpJsonEscape(ProductName));
				return;
			}
			if (!Wallet.Resolve(World))
			{
				Result = TEXT("{\"error\":\"selected payment source unavailable\"}");
				return;
			}

			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);

			AFGHologram* H = AFGHologram::SpawnHologramFromRecipe(Recipe, Char ? (AActor*)Char : (AActor*)World->GetWorldSettings(), Target, Char);
			if (!H)
			{
				Result = FString::Printf(TEXT("{\"error\":\"recipe %s has no hologram or spawn failed\"}"), *Recipe->GetName());
				return;
			}
			if (!H->HasActorBegunPlay())
			{
				H->DispatchBeginPlay();
			}

			if (bSnapHypertube)
			{
				if (H->GetClass()->GetFName() != FName(TEXT("Holo_PipeHyperStart_C"))
					|| !McpInternal::SnapHypertubeEntrance(H, World, Target))
				{
					H->Destroy();
					Result = McpArchitecture::ArchError(TEXT("Hypertube Entrance could not snap to a free Hypertube socket within 3 m")).Text;
					return;
				}
				McpInternal::FBuildOutcome LocalOutcome;
				McpInternal::FBuildOutcome* Receipt = Outcome ? Outcome : &LocalOutcome;
				Result = CompleteHologram(H, World, TEXT("build"), bDry, Wallet, false, PreviewCost, Receipt, bDetails);
				if (Receipt->bBuilt && IsValid(Receipt->BuiltActor))
				{
					auto Reply = ParseArgs(Result);
					Reply->SetStringField(TEXT("product"), ProductName);
					Reply->SetStringField(TEXT("id"), Receipt->BuiltActor->GetName());
					if (const auto* Power = Receipt->BuiltActor->FindComponentByClass<UFGPowerConnectionComponent>())
						Reply->SetObjectField(TEXT("powerConnector"), McpArchitecture::PointJson(Power->GetComponentLocation() / 100.0));
					Result = FinishJson(Reply.ToSharedRef());
				}
				return;
			}

			if (bTilt && !H->IsA<AFGBeamHologram>())
			{
				H->Destroy();
				Result = McpArchitecture::ArchError(TEXT("explicit pitch/roll are supported for structural beams and cables")).Text;
				return;
			}

			if (H->IsA<AFGWaterPumpHologram>())
			{
				AFGWaterVolume* Water = McpInternal::FindWaterVolume(World, Target);
				if (!Water)
				{
					H->Destroy();
					Result = TEXT("{\"error\":\"water extractor must target an extractable water volume\"}");
					return;
				}
				const FVector Surface = Water->GetPlacementLocation(Target);
				FHitResult WaterHit = MakePointHit(Surface, Water, FVector::UpVector);
				WaterHit.Component = Water->GetBrushComponent();
				H->UpdateHologramPlacement(WaterHit);
				ApplyHologramYaw(H, Yaw, WaterHit, true);
				Result = CompleteHologram(H, World, TEXT("build water extractor"), bDry, Wallet, false, PreviewCost, Outcome);
				return;
			}

			// Extractor holograms must snap onto a real resource-node actor: the vanilla
			// build gun hits the node's collider; a plain ground trace fails NeedsResourceNode.
			if (H->IsA(AFGResourceExtractorHologram::StaticClass()))
			{
				AFGResourceNodeBase* BestNode = nullptr;
				double BestD = MaxNodeSnapCm * MaxNodeSnapCm;
				for (TObjectIterator<AFGResourceNodeBase> It; It; ++It)
				{
					AFGResourceNodeBase* N = *It;
					if (!N || !IsValid(N) || N->IsValidLowLevelFast(true) == false) continue;
					if (N->GetWorld() != World || N->IsA<AFGResourceDeposit>()) continue;
					const double D = FVector::DistSquared(N->GetActorLocation(), Target);
					if (D < BestD) { BestD = D; BestNode = N; }
				}
				if (BestNode)
				{
					FVector NodeLoc = BestNode->GetActorLocation();
					FHitResult NodeHit;
					bool bRealNodeHit = false;
					// Trace the selected node's components directly. Deposits and foliage
					// can occlude the node in a world trace even when it can host a miner.
					const FVector NUp = NodeLoc + FVector(0, 0, 2000.0);
					const FVector NDn = NodeLoc - FVector(0, 0, 3000.0);
					FCollisionQueryParams NP(FName(TEXT("McpNodeTrace")));
					TArray<UPrimitiveComponent*> Components;
					BestNode->GetComponents<UPrimitiveComponent>(Components);
					for (UPrimitiveComponent* Component : Components)
					{
						FHitResult Candidate;
						if (Component && Component->LineTraceComponent(Candidate, NUp, NDn, NP) && H->IsValidHitResult(Candidate))
						{
							NodeHit = Candidate;
							bRealNodeHit = true;
							break;
						}
					}
					if (!bRealNodeHit)
					{
						NodeLoc.Z += 150.0;
						NodeHit = MakePointHit(NodeLoc, BestNode, FVector::UpVector);
						NodeHit.TraceStart = NUp;
						NodeHit.TraceEnd = NDn;
						for (UPrimitiveComponent* Component : Components)
						{
							if (!Component) continue;
							NodeHit.Component = Component;
							if (H->IsValidHitResult(NodeHit)) break;
						}
					}
					H->PreHologramPlacement(NodeHit, false);
					const bool bSnap = H->TrySnapToActor(NodeHit);
					H->SetHologramLocationAndRotation(NodeHit);
					H->UpdateHologramPlacement(NodeHit);
					ApplyHologramYaw(H, Yaw, NodeHit, true);
					const FVector HL = H->GetActorLocation();
					const bool bUseSyntheticSnap = bAllowSyntheticNodePlacement && bSnap && !bRealNodeHit;
					Result = CompleteHologram(H, World, TEXT("build"), bDry, Wallet, bUseSyntheticSnap, PreviewCost, Outcome);
					if (Result.StartsWith(TEXT("{\"built\"")) || Result.StartsWith(TEXT("{\"dryRun\"")))
					{
						Result = Result.Left(Result.Len() - 1) + FString::Printf(
							TEXT(",\"product\":\"%s\",\"nodeSnap\":%s,\"syntheticNodeHit\":%s}"),
							*ProductName, bSnap ? TEXT("true") : TEXT("false"), bRealNodeHit ? TEXT("false") : TEXT("true"));
					}
					else if (Result.StartsWith(TEXT("{\"error\"")))
					{
						Result = Result.Left(Result.Len() - 1) + FString::Printf(TEXT(",\"nodeSnap\":false,\"snapRet\":%s,\"realHit\":%s,\"node\":\"%s\",\"nodeAt\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"holoAt\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f}}"),
							bSnap ? TEXT("true") : TEXT("false"), bRealNodeHit ? TEXT("true") : TEXT("false"), *BestNode->GetClass()->GetName(),
							BestNode->GetActorLocation().X / 100.0, BestNode->GetActorLocation().Y / 100.0, BestNode->GetActorLocation().Z / 100.0,
							HL.X / 100.0, HL.Y / 100.0, HL.Z / 100.0);
					}
					return;
				}
			}

			// Prefer a REAL engine trace hit (like the build gun's aim raycast): some
			// blueprint-side init logic only completes when it sees a fully populated
			// FHitResult (component, physics object, sweep data). Fall back to synthetic.
			// Probe tiny +/-5cm XY offsets if the center ray slips through a lightweight
			// foundation tile seam onto terrain far below Target.Z.
			FHitResult PlaceHit;
			FCollisionQueryParams Params(FName(TEXT("McpBuildTrace")), false, Char);
			bool bRealHit = false;
			auto TraceFloorAt = [&](const FVector& Pt, FHitResult& OutHit) -> bool
			{
				const FVector S = Pt + FVector(0, 0, 3000.0);
				const FVector E = Pt - FVector(0, 0, 5000.0);
				for (ECollisionChannel Ch : { ECC_Visibility, ECC_WorldStatic, ECC_GameTraceChannel1 })
				{
					if (World->LineTraceSingleByChannel(OutHit, S, E, Ch, Params)) return true;
				}
				return false;
			};
			if (bTrace)
			{
				bRealHit = World->LineTraceSingleByChannel(PlaceHit, TraceStart, TraceEnd, ECC_Visibility, Params)
					|| World->LineTraceSingleByChannel(PlaceHit, TraceStart, TraceEnd, ECC_WorldStatic, Params);
				if (!bRealHit)
				{
					H->Destroy();
					Result = McpArchitecture::ArchError(TEXT("surface ray missed actual geometry")).Text;
					return;
				}
				McpArchitecture::ResolveSurfaceHit(PlaceHit);
			}
			else if (bExact)
			{
				bRealHit = World->LineTraceSingleByChannel(PlaceHit, Target + FVector(0, 0, 25), Target - FVector(0, 0, 300), ECC_Visibility, Params);
				if (bRealHit) McpArchitecture::ResolveSurfaceHit(PlaceHit);
			}
			else bRealHit = TraceFloorAt(Target, PlaceHit);
			if (!bTrace && !bExact && (!bRealHit || PlaceHit.ImpactPoint.Z < Target.Z - 50.0))
			{
				static const FVector2D SeamOffsets[] = { {5.0, 5.0}, {-5.0, -5.0}, {5.0, -5.0}, {-5.0, 5.0} };
				for (const FVector2D& Off : SeamOffsets)
				{
					FHitResult AltHit;
					if (TraceFloorAt(Target + FVector(Off.X, Off.Y, 0.0), AltHit))
					{
						if (!bRealHit || (AltHit.ImpactPoint.Z > PlaceHit.ImpactPoint.Z + 25.0 && AltHit.ImpactPoint.Z <= Target.Z + 150.0))
						{
							AltHit.ImpactPoint.X = Target.X;
							AltHit.ImpactPoint.Y = Target.Y;
							AltHit.Location.X = Target.X;
							AltHit.Location.Y = Target.Y;
							PlaceHit = AltHit;
							bRealHit = true;
						}
					}
				}
			}

			// One placement pass: game code does snapping, grid alignment and ground adjust.
			const FHitResult InitialHit = bRealHit ? PlaceHit : MakePointHit(Target, nullptr, FVector::UpVector);
			H->UpdateHologramPlacement(InitialHit);

			// Apply the requested yaw through the build gun's own rotation input.
			if (bHasYaw || (!bTrace && !bExact)) ApplyHologramYaw(H, Yaw, InitialHit, !bFlat);

			if (bExact)
			{
				FRotator Rotation = H->GetActorRotation();
				if (bTilt)
				{
					Rotation.Pitch = FRotator::NormalizeAxis(Pitch);
					Rotation.Roll = FRotator::NormalizeAxis(Roll);
					if (bHasYaw) Rotation.Yaw = FRotator::NormalizeAxis(Yaw);
				}
				H->SetActorLocationAndRotation(FVector(Target.X, Target.Y, bFlat ? FlatZ * 100.0 : Target.Z), Rotation);
			}
			// flat_z: force the hologram onto one absolute plane (level floors regardless of terrain).
			else if (bFlat)
			{
				const FVector FlatLoc(Target.X, Target.Y, FlatZ * 100.0);
				H->SetHologramLocationAndRotation(MakePointHit(FlatLoc, nullptr, FVector::UpVector));
				H->SetActorLocation(FlatLoc);
			}

			// Conveyor/pipeline attachments (splitters, mergers) must snap onto an existing
			// line: reproduce the build gun's snap so vanilla "must be built on ..." rules pass.
			if (H->IsA(AFGConveyorAttachmentHologram::StaticClass()) || H->IsA(AFGPipelineAttachmentHologram::StaticClass()))
			{
				AFGBuildable* BestLine = nullptr;
				double BestD = 1e9;
				for (AActor* A : World->GetCurrentLevel()->Actors)
				{
					AFGBuildable* B = Cast<AFGBuildable>(A);
					if (!B) continue;
					const FString BName = B->GetClass()->GetName();
					if (!BName.Contains(TEXT("Belt")) && !BName.Contains(TEXT("Pipeline")) && !BName.Contains(TEXT("Pipe"))) continue;
					FVector Sum = FVector::ZeroVector; int32 N = 0;
					TArray<UFGFactoryConnectionComponent*> Comps;
					B->GetComponents(Comps);
					for (UFGFactoryConnectionComponent* C : Comps) { if (C) { Sum += C->GetComponentLocation(); ++N; } }
					if (!N) continue;
					const double D = FVector::DistSquared(Sum / N, Target);
					if (D < BestD) { BestD = D; BestLine = B; }
				}
				if (BestLine && BestD < 3600.0) // within 0.6 m of a line
				{
					// Hit straight at the middle of the line, carrying one of its real
					// primitive components: IsValidHitResult only accepts conveyor hits.
					FVector LineMid = FVector::ZeroVector; int32 N = 0;
					TArray<UFGFactoryConnectionComponent*> CompsL;
					BestLine->GetComponents(CompsL);
					for (UFGFactoryConnectionComponent* C : CompsL) { if (C) { LineMid += C->GetComponentLocation(); ++N; } }
					LineMid /= N;
					FHitResult SnapHit = MakePointHit(LineMid, BestLine, -FVector::UpVector);
					for (UActorComponent* Cc : BestLine->GetComponents())
					{
						if (UPrimitiveComponent* P = Cast<UPrimitiveComponent>(Cc)) { SnapHit.Component = P; break; }
					}
					H->PreHologramPlacement(SnapHit, false);
					H->TryUpgrade(SnapHit);          // upgrade path: replace line segment with attachment
					H->TrySnapToActor(SnapHit);      // plain snap onto the line
					H->UpdateHologramPlacement(SnapHit);
				}
			}

			Result = CompleteHologram(H, World, TEXT("build"), bDry, Wallet, false, PreviewCost, Outcome, bDetails);
			if (Result.StartsWith(TEXT("{\"built\"")))
			{
				Result = Result.Left(Result.Len() - 1) + FString::Printf(TEXT(",\"product\":\"%s\"}"), *ProductName);
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FString ConnectorJson(const UFGFactoryConnectionComponent* C, double DistanceCm = -1.0)
	{
		if (!C) return TEXT("null");
		const AFGBuildable* Owner = C->GetOuterBuildable();
		const FVector At = C->GetComponentLocation() / 100.0;
		return FString::Printf(TEXT("{\"actor\":\"%s\",\"class\":\"%s\",\"port\":\"%s\",\"at\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f}%s,\"connected\":%s}"),
			Owner ? *Owner->GetName() : TEXT("?"), Owner ? *Owner->GetClass()->GetName() : TEXT("?"), *C->GetName(), At.X, At.Y, At.Z,
			DistanceCm >= 0.0 ? *FString::Printf(TEXT(",\"distance_m\":%.2f"), DistanceCm / 100.0) : TEXT(""),
			C->IsConnected() ? TEXT("true") : TEXT("false"));
	}

	// Nearest connector of the wanted direction within RadiusUU. bFreeOnly skips connectors
	// that already have a partner (a belt hologram cannot snap to those).
	UFGFactoryConnectionComponent* FindConnectorNear(UWorld* World, const FVector& P, double RadiusUU, bool bWantOutput, FString& OutInfo, bool bFreeOnly = false, bool bRequireInput = false)
	{
		UFGFactoryConnectionComponent* Best = nullptr;
		float BestDist = 1e30f;
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
			AFGBuildable* B = *It;
			if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
			TArray<UFGFactoryConnectionComponent*> Comps;
			B->GetComponents<UFGFactoryConnectionComponent>(Comps);
			for (UFGFactoryConnectionComponent* C : Comps)
			{
				if (!C) continue;
				const auto Direction = C->GetDirection();
				const bool bOut = Direction == EFactoryConnectionDirection::FCD_OUTPUT;
				if (bOut != bWantOutput || (bRequireInput && Direction != EFactoryConnectionDirection::FCD_INPUT)
					|| (bFreeOnly && C->IsConnected())) continue;
				const float D = FVector::Dist(C->GetComponentLocation(), P);
				if (D > RadiusUU || D >= BestDist) continue;
				Best = C;
				BestDist = D;
			}
		}
		if (Best) OutInfo = ConnectorJson(Best, BestDist);
		return Best;
	}

	bool DismantleActorCore(UWorld* World, AActor* Target, const McpInternal::FWallet& Wallet, bool bForce,
		TArray<FInventoryStack>& OutRefunded, TArray<FInventoryStack>& OutOverflow, FString& OutError)
	{
		if (!World || !IsValid(Target))
		{
			OutError = TEXT("target is no longer valid");
			return false;
		}
		if (Target->IsA<AFGCrashSiteBaseActor>())
		{
			if (McpInternal::ReflectBoolField(Target, TEXT("mIsDismantled"), false))
			{
				OutError = TEXT("crash-site target has already been dismantled");
				return false;
			}
			if (AFGDropPod* DropPod = Cast<AFGDropPod>(Target))
			{
				if (!McpInternal::ReflectBoolField(DropPod, TEXT("mHasBeenOpened"), false) || !DropPod->HasBeenLooted())
				{
					OutError = TEXT("cannot dismantle an unopened or unlooted drop pod");
					return false;
				}
			}
		}
		UFunction* CanFn = Target->FindFunction(TEXT("CanDismantle"));
		UFunction* RefundFn = Target->FindFunction(TEXT("GetDismantleRefund"));
		UFunction* DismantleFn = Target->FindFunction(TEXT("Dismantle"));
		bool bCanDismantle = false;
		if (CanFn) Target->ProcessEvent(CanFn, &bCanDismantle);
		if (!bCanDismantle || !RefundFn || !DismantleFn)
		{
			OutError = TEXT("target cannot be dismantled or refund destination unavailable");
			return false;
		}
		if (Wallet.Inventory && Wallet.Inventory->GetOwner() == Target)
		{
			OutError = TEXT("choose a refund destination other than the target being dismantled");
			return false;
		}

		FStructOnScope RefundParams(RefundFn);
		const FArrayProperty* RefundProperty = FindFProperty<FArrayProperty>(RefundFn, TEXT("out_refund"));
		if (!RefundProperty)
		{
			OutError = TEXT("native refund unavailable");
			return false;
		}
		// Free wires were spawned without a build recipe. Suppress any default
		// wire construction refund so a free line cannot mint Cable.
		if (Target->IsA<AFGBuildableWire>() && !McpInternal::ReflectObjectField(Target, TEXT("mBuiltWithRecipe")))
		{
			if (const FBoolProperty* NoCost = FindFProperty<FBoolProperty>(RefundFn, TEXT("noBuildCostEnabled")))
				NoCost->SetPropertyValue_InContainer(RefundParams.GetStructMemory(), true);
		}
		Target->ProcessEvent(RefundFn, RefundParams.GetStructMemory());
		const auto& Stacks = *RefundProperty->ContainerPtrToValuePtr<TArray<FInventoryStack>>(RefundParams.GetStructMemory());
		if (Wallet.Inventory && !Wallet.Inventory->HasEnoughSpaceForStacks(Stacks))
		{
			OutError = TEXT("refund inventory cannot hold all items");
			return false;
		}
		if (Wallet.Depot)
		{
			TArray<FItemAmount> Amounts;
			for (const FInventoryStack& Stack : Stacks) Amounts.Emplace(Stack.Item.GetItemClass(), Stack.NumItems);
			for (const FItemAmount& Line : McpInternal::MergeAmounts(Amounts))
			{
				if (Line.Amount + Wallet.Count(Line.ItemClass) <= Wallet.Depot->GetCentralStorageItemLimit(Line.ItemClass)) continue;
				OutError = TEXT("Depot cannot hold all refund items");
				return false;
			}
		}

		const FVector TargetLocation = Target->GetActorLocation();
		Target->ProcessEvent(DismantleFn, nullptr);
		bool bDead = !IsValid(Target) || Target->IsPendingKillPending();
		if (!bDead && Target->IsA<AFGCrashSiteBaseActor>()
			&& McpInternal::ReflectBoolField(Target, TEXT("mIsDismantled"), false))
		{
			// Crash-site debris and looted drop pods set mIsDismantled=true and finish
			// destroying themselves after their dismantle effect completes. CanDismantle
			// immediately returns false, preventing any repeat refund.
			bDead = true;
		}
		if (!bDead && Target->IsA<AFGBuildable>())
		{
			// Native factory dismantling can wait for its visual effect before
			// destroying the actor. Finish the already validated removal
			// here so its refund and the actor removal share one transaction.
			bDead = Target->Destroy();
		}
		if (!bDead && bForce) bDead = Target->Destroy();
		if (bDead)
		{
			for (const FInventoryStack& Stack : Stacks)
			{
				FInventoryStack Remainder = Stack;
				const int32 Count = Wallet.Credit(Stack);
				if (Count > 0)
				{
					FInventoryStack Added = Stack;
					Added.NumItems = Count;
					OutRefunded.Add(Added);
				}
				Remainder.NumItems -= Count;
				if (Remainder.NumItems > 0) OutOverflow.Add(Remainder);
			}
			if (!OutOverflow.IsEmpty())
			{
				AFGCrate* Crate = nullptr;
				AFGItemPickup_Spawnable::SpawnInventoryCrate(World, OutOverflow, TargetLocation, {}, Crate);
			}
		}
		else
		{
			OutError = TEXT("dismantle did not destroy target actor");
		}
		return bDead;
	}

	FMcpToolResult ToolDismantle(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}
		double Radius = 30.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		FString NameFilter;
		Args->TryGetStringField(TEXT("name"), NameFilter);
		bool bApply = true;
		Args->TryGetBoolField(TEXT("apply"), bApply);
		bool bForce = false;
		Args->TryGetBoolField(TEXT("force"), bForce);

		McpInternal::FWallet Wallet;
		if (!Wallet.Read(Args, TEXT("refund_to")))
			return {true, TEXT("{\"error\":\"invalid refund_to or storage coordinates\"}")};
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, Z, Radius, &NameFilter, bApply, bForce, &Wallet, &Result]()
		{
			const FVector Center(X * 100.0, Y * 100.0, Z * 100.0);
			const FString F = LowerUnicode(NameFilter);
			AActor* Target = nullptr;
			double BestDist = FMath::Square(Radius * 100.0);
			const auto Consider = [&](AActor* Actor)
			{
				if (!IsValid(Actor) || (!F.IsEmpty() && !LowerUnicode(Actor->GetClass()->GetName()).Contains(F))) return;
				const double Distance = FVector::DistSquared(Actor->GetActorLocation(), Center);
				if (Distance > BestDist) return;
				Target = Actor;
				BestDist = Distance;
			};
			for (TActorIterator<AFGBuildable> It(World); It; ++It) Consider(*It);
			for (TActorIterator<AFGStartingPod> It(World); It; ++It) Consider(*It);
			for (TActorIterator<AFGCrashSiteBaseActor> It(World); It; ++It)
			{
				if (!IsValid(*It) || McpInternal::ReflectBoolField(*It, TEXT("mIsDismantled"), false)) continue;
				if (AFGDropPod* DropPod = Cast<AFGDropPod>(*It))
				{
					if (!McpInternal::ReflectBoolField(DropPod, TEXT("mHasBeenOpened"), false) || !DropPod->HasBeenLooted()) continue;
				}
				bool bCanDismantle = false;
				if (UFunction* CanFn = It->FindFunction(TEXT("CanDismantle"))) It->ProcessEvent(CanFn, &bCanDismantle);
				if (!bCanDismantle) continue;
				Consider(*It);
			}
			if (!Target)
			{
				Result = TEXT("{\"error\":\"no buildable in radius\"}");
				return;
			}
			const FString Cls = Target->GetClass()->GetName();
			if (!bApply)
			{
				Result = FString::Printf(TEXT("{\"target\":\"%s\",\"distance_m\":%.1f,\"apply\":false}"), *Cls, FMath::Sqrt(BestDist) / 100.0);
				return;
			}
			if (AFGStartingPod* Pod = Cast<AFGStartingPod>(Target))
			{
				const AActor* Body = Wallet.WorkerName.IsEmpty() ? static_cast<AActor*>(McpInternal::LocalCharacter(World))
					: McpInternal::FindWorker(World, Wallet.WorkerName);
				if (!Body || Pod->IsIntroSequencePlaying()
					|| FVector::DistSquared(Body->GetActorLocation(), Pod->GetActorLocation()) > FMath::Square(1000.0))
				{
					Result = TEXT("{\"error\":\"finish the intro and move within reach of the starting pod\"}");
					return;
				}
			}
			if (Target->IsA<AFGCrashSiteBaseActor>())
			{
				AMcpWorker* WorkerBody = Wallet.WorkerName.IsEmpty() ? nullptr : McpInternal::FindWorker(World, Wallet.WorkerName);
				AFGCharacterPlayer* PlayerBody = McpInternal::LocalCharacter(World);
				const AActor* Body = Wallet.WorkerName.IsEmpty() ? static_cast<AActor*>(PlayerBody) : static_cast<AActor*>(WorkerBody);
				if (!Body)
				{
					Result = TEXT("{\"error\":\"crash-site dismantle requires a live worker or pioneer within 25 m\"}");
					return;
				}
				const FVector BodyPos = WorkerBody ? (WorkerBody->GetActorLocation() + FVector(0, 0, 150.0))
					: PlayerBody->GetPawnViewLocation();
				if (FVector::DistSquared(BodyPos, Target->GetActorLocation()) > FMath::Square(2500.0))
				{
					Result = TEXT("{\"error\":\"crash-site target is too far from body (move within 25 m)\"}");
					return;
				}
			}
			if (!Wallet.Resolve(World))
			{
				Result = TEXT("{\"error\":\"target cannot be dismantled or refund destination unavailable\"}");
				return;
			}
			TArray<FInventoryStack> Refunded;
			TArray<FInventoryStack> Overflow;
			FString Error;
			const bool bDead = DismantleActorCore(World, Target, Wallet, bForce, Refunded, Overflow, Error);
			if (!bDead && !Error.IsEmpty() && Refunded.IsEmpty())
			{
				Result = FString::Printf(TEXT("{\"error\":\"%s\"}"), *McpInternal::McpJsonEscape(Error));
				return;
			}
			TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
			Reply->SetStringField(TEXT("dismantled"), Cls);
			Reply->SetBoolField(TEXT("gone"), bDead);
			Reply->SetArrayField(TEXT("refunded"), StacksToJson(Refunded));
			Reply->SetArrayField(TEXT("overflow"), StacksToJson(Overflow));
			Result = FinishJson(Reply);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{Result.StartsWith(TEXT("{\"error\"")), Result};
	}

	FMcpToolResult ToolBuildMany(const TSharedPtr<FJsonObject>& Args, const TArray<FItemAmount>& ExtraCost = {})
	{
		const TArray<TSharedPtr<FJsonValue>>* Items = nullptr;
		if (!Args->TryGetArrayField(TEXT("items"), Items) || !Items || Items->IsEmpty() || Items->Num() > 512)
			return McpArchitecture::ArchError(TEXT("items must contain 1 to 512 build argument objects"));
		McpInternal::FWallet Wallet;
		if (!Wallet.Read(Args)) return {true, TEXT("{\"error\":\"invalid batch payment source\"}")};
		FMcpToolResult Result{true, TEXT("{\"error\":\"selected payment source unavailable\"}")};
		RunOnGameThread([&]()
		{
			UWorld* World = GetGameWorld();
			if (!World || !Wallet.Resolve(World)) return;
			TArray<TSharedPtr<FJsonObject>> Builds;
			TMap<FString, TPair<TSubclassOf<UFGRecipe>, FString>> RecipeCache;
			TArray<FItemAmount> Total = ExtraCost;
			for (const TSharedPtr<FJsonValue>& Value : *Items)
			{
				const TSharedPtr<FJsonObject>* Input = nullptr;
				if (!Value->TryGetObject(Input) || !Input || !Input->IsValid())
				{
					Result = {true, TEXT("{\"error\":\"items must be build argument objects\"}")};
					return;
				}
				TSharedPtr<FJsonObject> Build = MakeShared<FJsonObject>();
				Build->Values = (*Input)->Values;
				for (const TCHAR* Field : {TEXT("charge_from"), TEXT("worker"), TEXT("storage_x"), TEXT("storage_y"), TEXT("storage_z"), TEXT("storage_radius_m")})
				{
					if (const auto* Setting = Args->Values.Find(Field)) Build->SetField(Field, *Setting);
					else Build->RemoveField(Field);
				}
				Builds.Add(Build);
				bool bDry = false;
				Build->TryGetBoolField(TEXT("dry_run"), bDry);
				Build->SetBoolField(TEXT("dry_run"), true);
				TArray<FItemAmount> Cost;
				const FMcpToolResult Check = ToolBuild(Build, &Cost, nullptr, 12000.0, &RecipeCache);
				Build->SetBoolField(TEXT("dry_run"), bDry);
				if (!Check.Text.Contains(TEXT("\"dryRun\":true")))
				{
					Result = {true, Check.Text};
					return;
				}
				if (!bDry) Total.Append(Cost);
			}
			if (!Wallet.CanPay(Total))
			{
				Result = {true, TEXT("{\"error\":\"selected wallet cannot cover full batch cost\"}")};
				return;
			}
			FString Replies;
			int32 Built = 0;
			for (const TSharedPtr<FJsonObject>& Build : Builds)
			{
				const FMcpToolResult Reply = ToolBuild(Build, nullptr, nullptr, 12000.0, &RecipeCache);
				if (Reply.Text.Contains(TEXT("\"built\"")) || Reply.Text.Contains(TEXT("\"valid\":true"))) ++Built;
				if (!Replies.IsEmpty()) Replies += TEXT(",");
				Replies += Reply.Text;
			}
			Result = {false, FString::Printf(TEXT("{\"requested\":%d,\"processed\":%d,\"built\":%d,\"failed\":%d,\"results\":[%s]}"),
				Builds.Num(), Builds.Num(), Built, Builds.Num() - Built, *Replies)};
		});
		return Result;
	}

	FMcpToolResult ToolBuildRow(const TSharedPtr<FJsonObject>& Args)
	{
		FString Query, Recipe, Belt;
		FVector Start;
		double Spacing = 0.0, Direction = 0.0, Yaw = 0.0, PowerOffset = 5.0;
		int32 Count = 0;
		bool bPower = false;
		McpInternal::FWallet Wallet;
		if (!Args->TryGetStringField(TEXT("query"), Query) || Query.IsEmpty()
			|| !Args->TryGetNumberField(TEXT("x"), Start.X) || !Args->TryGetNumberField(TEXT("y"), Start.Y)
			|| !Args->TryGetNumberField(TEXT("z"), Start.Z) || Start.ContainsNaN()
			|| !Args->TryGetNumberField(TEXT("count"), Count) || Count < 1 || Count > 32
			|| !Args->TryGetNumberField(TEXT("spacing_m"), Spacing) || !FMath::IsFinite(Spacing) || Spacing <= 0.0 || Spacing > 200.0
			|| (Args->HasField(TEXT("recipe")) && !Args->TryGetStringField(TEXT("recipe"), Recipe))
			|| (Args->HasField(TEXT("belt")) && !Args->TryGetStringField(TEXT("belt"), Belt))
			|| (Args->HasField(TEXT("power")) && !Args->TryGetBoolField(TEXT("power"), bPower))
			|| !Wallet.Read(Args))
			return {true, TEXT("{\"error\":\"query, x,y,z, count from 1 to 32, spacing_m and a valid paid wallet required\"}")};
		Args->TryGetNumberField(TEXT("direction_deg"), Direction);
		Args->TryGetNumberField(TEXT("yaw"), Yaw);
		Args->TryGetNumberField(TEXT("power_offset_m"), PowerOffset);
		if (!FMath::IsFinite(Direction) || !FMath::IsFinite(Yaw) || !FMath::IsFinite(PowerOffset)
			|| (bPower && (PowerOffset < 2.0 || PowerOffset > 30.0)))
			return {true, TEXT("{\"error\":\"finite angles and a power offset from 2 to 30 m required\"}")};

		const double Radians = FMath::DegreesToRadians(Direction);
		const FVector Step = FVector(FMath::Cos(Radians), FMath::Sin(Radians), 0) * Spacing;
		const FVector PoleOffset = FVector(-FMath::Sin(Radians), FMath::Cos(Radians), 0) * PowerOffset;
		auto Common = MakeShared<FJsonObject>();
		for (const TCHAR* Field : {TEXT("worker"), TEXT("charge_from"), TEXT("storage_x"), TEXT("storage_y"), TEXT("storage_z"),
			TEXT("storage_radius_m")})
		{
			if (auto Value = Args->TryGetField(Field)) Common->SetField(Field, Value);
		}
		// A row is always paid, including wires with no charge_from argument.
		Common->SetStringField(TEXT("charge_from"), Wallet.Mode);
		FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
		RunOnGameThread([&]()
		{
			UWorld* World = GetGameWorld();
			if (!World) return;
			TArray<FItemAmount> Reserved;
			const auto Reserve = [&](const FString& BuildQuery, int32 Multiplier, bool bBelt = false)
			{
				TSubclassOf<UFGRecipe> BuildRecipe;
				FString Product;
				TArray<FString> Near;
				if (!ResolveBuildRecipe(BuildQuery, BuildRecipe, Product, Near)) return false;
				if (bBelt)
				{
					bool bConveyor = false;
					for (const auto& Line : UFGRecipe::GetProducts(BuildRecipe))
					{
						UClass* ProductClass = Line.ItemClass.Get();
						if (!ProductClass || !ProductClass->IsChildOf(UFGBuildDescriptor::StaticClass())) continue;
						UClass* Hologram = UFGBuildDescriptor::GetHologramClass(TSubclassOf<UFGBuildDescriptor>(ProductClass));
						if (Hologram && Hologram->IsChildOf(AFGConveyorBeltHologram::StaticClass()))
						{
							bConveyor = true;
							break;
						}
					}
					if (!bConveyor) return false;
				}
				TArray<FItemAmount> Lines = UFGRecipe::GetIngredients(World, BuildRecipe);
				if (Lines.IsEmpty()) return false;
				for (FItemAmount& Line : Lines)
				{
					Line.Amount *= Multiplier;
					Reserved.Add(Line);
				}
				return true;
			};
			// New port coordinates are only available after construction. Reserve a
			// conservative material allowance for their native maximum spans, then
			// charge the native link cost only when an individual link is built.
			if ((!Belt.IsEmpty() && Count > 1 && !Reserve(Belt, 60 * (Count - 1), true))
				|| (bPower && !Reserve(TEXT("Recipe_PowerLine_C"), 6 * (2 * Count - 1))))
			{
				Result = {true, TEXT("{\"error\":\"optional conveyor or power line recipe unavailable\"}")};
				return;
			}

			TArray<TSharedPtr<FJsonValue>> Items;
			const auto AddBuild = [&](const FString& BuildQuery, const FVector& At)
			{
				auto Entry = McpInternal::WorkerPosition(At * 100.0);
				Entry->SetStringField(TEXT("query"), BuildQuery);
				Entry->SetNumberField(TEXT("yaw"), Yaw);
				Items.Add(MakeShared<FJsonValueObject>(Entry));
			};
			for (int32 Index = 0; Index < Count; ++Index) AddBuild(Query, Start + Step * Index);
			if (bPower)
			{
				for (int32 Index = 0; Index < Count; ++Index)
					AddBuild(TEXT("Power Pole Mk.1"), Start + Step * Index + PoleOffset);
			}

			auto Batch = MakeShared<FJsonObject>();
			Batch->Values = Common->Values;
			Batch->SetArrayField(TEXT("items"), Items);
			const FMcpToolResult Built = ToolBuildMany(Batch, Reserved);
			if (Built.bIsError)
			{
				Result = Built;
				return;
			}
			const auto Reply = ParseArgs(Built.Text);
			Reply->SetNumberField(TEXT("requestedMachines"), Count);
			Reply->SetArrayField(TEXT("reservedLinkMaterials"), McpInternal::AmountsToJson(McpInternal::MergeAmounts(Reserved)));
			TArray<AFGBuildableFactory*> Machines;
			TArray<AActor*> Poles;
			const auto& Placements = Reply->GetArrayField(TEXT("results"));
			for (int32 Index = 0; Index < Placements.Num(); ++Index)
			{
				const auto Placement = Placements[Index]->AsObject();
				const TSharedPtr<FJsonObject>* At = nullptr;
				AActor* Actor = nullptr;
				FString Class;
				if (Placement->TryGetObjectField(TEXT("at"), At) && Placement->TryGetStringField(TEXT("built"), Class))
				{
					const FVector Position((*At)->GetNumberField(TEXT("x")) * 100.0, (*At)->GetNumberField(TEXT("y")) * 100.0,
						(*At)->GetNumberField(TEXT("z")) * 100.0);
					for (TActorIterator<AFGBuildable> It(World); It; ++It)
					{
						if (It->GetClass()->GetName() == Class && FVector::DistSquared(It->GetActorLocation(), Position) <= FMath::Square(75.0))
						{
							Actor = *It;
							break;
						}
					}
				}
				if (Index < Count) Machines.Add(Cast<AFGBuildableFactory>(Actor));
				else Poles.Add(Actor);
			}
			const auto Invoke = [](const TCHAR* Tool, const TSharedRef<FJsonObject>& Parameters)
			{
				return MakeShared<FJsonValueObject>(ParseArgs(FMcpTools::Call(Tool, FinishJson(Parameters)).Text));
			};
			const auto Failure = [](const TCHAR* Reason)
			{
				auto Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("error"), Reason);
				return MakeShared<FJsonValueObject>(Row);
			};
			TArray<TSharedPtr<FJsonValue>> Configured, Belts, Wires;
			for (int32 Index = 0; Index < Machines.Num(); ++Index)
			{
				if (!Recipe.IsEmpty())
				{
					if (auto* Machine = Machines[Index])
					{
						auto Set = McpInternal::WorkerPosition(Machine->GetActorLocation());
						Set->SetStringField(TEXT("recipe"), Recipe);
						Configured.Add(Invoke(TEXT("set_recipe"), Set));
					}
					else Configured.Add(Failure(TEXT("recipe needs a placed machine")));
				}
				if (!Belt.IsEmpty() && Index > 0)
				{
					TArray<UFGFactoryConnectionComponent*> Outputs, Inputs;
					if (auto* Previous = Machines[Index - 1]) Previous->GetComponents(Outputs);
					if (auto* Current = Machines[Index]) Current->GetComponents(Inputs);
					UFGFactoryConnectionComponent* Out = nullptr;
					UFGFactoryConnectionComponent* In = nullptr;
					double Best = TNumericLimits<double>::Max();
					for (auto* Source : Outputs)
					{
						if (Source->GetDirection() != EFactoryConnectionDirection::FCD_OUTPUT || Source->IsConnected()) continue;
						for (auto* Target : Inputs)
						{
							if (Target->GetDirection() != EFactoryConnectionDirection::FCD_INPUT || Target->IsConnected()) continue;
							const double Distance = FVector::DistSquared(Source->GetComponentLocation(), Target->GetComponentLocation());
							if (Distance >= Best) continue;
							Best = Distance;
							Out = Source;
							In = Target;
						}
					}
					if (Out && In)
					{
						auto Link = MakeShared<FJsonObject>();
						Link->Values = Common->Values;
						const FVector From = Out->GetComponentLocation() / 100.0, To = In->GetComponentLocation() / 100.0;
						Link->SetNumberField(TEXT("from_x"), From.X); Link->SetNumberField(TEXT("to_x"), To.X);
						Link->SetNumberField(TEXT("from_y"), From.Y); Link->SetNumberField(TEXT("to_y"), To.Y);
						Link->SetNumberField(TEXT("from_z"), From.Z); Link->SetNumberField(TEXT("to_z"), To.Z);
						Link->SetNumberField(TEXT("radius_m"), 0.25);
						Link->SetStringField(TEXT("query"), Belt);
						Belts.Add(Invoke(TEXT("build_belt"), Link));
					}
					else Belts.Add(Failure(TEXT("no free compatible conveyor endpoints between placements")));
				}
			}
			const auto ConnectPower = [&](AActor* A, AActor* B)
			{
				auto* From = A ? A->FindComponentByClass<UFGPowerConnectionComponent>() : nullptr;
				auto* To = B ? B->FindComponentByClass<UFGPowerConnectionComponent>() : nullptr;
				if (!From || !To)
				{
					Wires.Add(Failure(TEXT("power link lacks two placed power sockets")));
					return;
				}
				auto Link = MakeShared<FJsonObject>();
				Link->Values = Common->Values;
				const FVector P = From->GetComponentLocation() / 100.0, Q = To->GetComponentLocation() / 100.0;
				Link->SetNumberField(TEXT("x1"), P.X); Link->SetNumberField(TEXT("x2"), Q.X);
				Link->SetNumberField(TEXT("y1"), P.Y); Link->SetNumberField(TEXT("y2"), Q.Y);
				Link->SetNumberField(TEXT("z1"), P.Z); Link->SetNumberField(TEXT("z2"), Q.Z);
				Link->SetNumberField(TEXT("r1"), 0.25); Link->SetNumberField(TEXT("r2"), 0.25);
				Wires.Add(Invoke(TEXT("wire"), Link));
			};
			for (int32 Index = 0; Index < Poles.Num(); ++Index)
			{
				ConnectPower(Poles[Index], Machines[Index]);
				if (Index > 0) ConnectPower(Poles[Index - 1], Poles[Index]);
			}
			Reply->SetArrayField(TEXT("recipes"), Configured);
			Reply->SetArrayField(TEXT("belts"), Belts);
			Reply->SetArrayField(TEXT("wires"), Wires);
			Result = {false, FinishJson(Reply.ToSharedRef())};
		});
		return Result;
	}


	// bLooseStart lets a caller start on a bare point instead of a connector (unused by tools today).
	FMcpToolResult ToolBuildBelt(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* PreviewCost = nullptr, bool bLooseStart = false)
	{
		double FX = 0, FY = 0, FZ = 0, TX = 0, TY = 0, TZ = 0;
		if (!Args->TryGetNumberField(TEXT("from_x"), FX) || !Args->TryGetNumberField(TEXT("from_y"), FY) || !Args->TryGetNumberField(TEXT("from_z"), FZ) ||
			!Args->TryGetNumberField(TEXT("to_x"), TX) || !Args->TryGetNumberField(TEXT("to_y"), TY) || !Args->TryGetNumberField(TEXT("to_z"), TZ))
		{
			return {true, TEXT("{\"error\":\"from_x,from_y,from_z,to_x,to_y,to_z (meters) required\"}")};
		}
		double LiftHeightM = 0.0;
		const bool bHasLiftHeight = Args->HasField(TEXT("lift_height_m"));
		if (bHasLiftHeight && (!Args->TryGetNumberField(TEXT("lift_height_m"), LiftHeightM)
			|| !FMath::IsFinite(LiftHeightM * 100.0) || LiftHeightM == 0.0))
		{
			return {true, TEXT("{\"error\":\"lift_height_m must be a nonzero finite number\"}")};
		}
		double Radius = 6.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		double FromRadius = Radius, ToRadius = Radius;
		Args->TryGetNumberField(TEXT("from_radius_m"), FromRadius);
		Args->TryGetNumberField(TEXT("to_radius_m"), ToRadius);
		bool bAllowLooseEnd = false;
		Args->TryGetBoolField(TEXT("allow_loose_end"), bAllowLooseEnd);
		FString BeltQuery = TEXT("Conveyor Belt Mk.1");
		Args->TryGetStringField(TEXT("query"), BeltQuery);
		// mode: "straight" (orthogonal, only 90-degree corners) or "curve" (free spline),
		// mirroring the in-game build-mode toggle. via: intermediate anchor points [m].
		FString BeltMode;
		Args->TryGetStringField(TEXT("mode"), BeltMode);
		int32 MaxSteps = 10;
		Args->TryGetNumberField(TEXT("max_steps"), MaxSteps);
		MaxSteps = FMath::Clamp(MaxSteps, 1, 40);
		bool DryRun = false;
		const bool bDry = Args->TryGetBoolField(TEXT("dry_run"), DryRun) && DryRun;
		TArray<FVector> ViaPts;
		if (const TArray<TSharedPtr<FJsonValue>>* ViaArr = nullptr; Args->TryGetArrayField(TEXT("via"), ViaArr))
		{
			for (const TSharedPtr<FJsonValue>& V : *ViaArr)
			{
				const TSharedPtr<FJsonObject>* VO = nullptr;
				if (!V->TryGetObject(VO) || !VO) continue;
				double vx = 0, vy = 0, vz = 0;
				(*VO)->TryGetNumberField(TEXT("x"), vx);
				(*VO)->TryGetNumberField(TEXT("y"), vy);
				(*VO)->TryGetNumberField(TEXT("z"), vz);
				ViaPts.Add(FVector(vx * 100.0, vy * 100.0, vz * 100.0));
			}
		}

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		McpInternal::FWallet Wallet;
		if (!Wallet.Read(Args)) return {true, TEXT("{\"error\":\"invalid charge_from or storage coordinates\"}")};
		FString Result;
		RunOnGameThread([&World, FX, FY, FZ, TX, TY, TZ, FromRadius, ToRadius, bAllowLooseEnd, bLooseStart, PreviewCost, &BeltQuery, &BeltMode, MaxSteps, bDry, bHasLiftHeight, LiftHeightM, &ViaPts, &Wallet, &Result]()
		{
			const FVector A(FX * 100.0, FY * 100.0, FZ * 100.0);
			FVector B(TX * 100.0, TY * 100.0, TZ * 100.0);
			// Resolve the source first so an explicit lift height can be relative to its exact port.
			FString AInfo, BInfo, Nearest;
			UFGFactoryConnectionComponent* OutConn = FindConnectorNear(World, A, FromRadius * 100.0, true, AInfo, true);
			if (!OutConn && !bLooseStart)
			{
				FindConnectorNear(World, A, FromRadius * 100.0, true, Nearest);
				Result = FString::Printf(TEXT("{\"error\":\"from_* does not snap to a free output connector within the radius\",\"nearestOutput\":%s}"),
					Nearest.IsEmpty() ? TEXT("null") : *Nearest);
				return;
			}

			TSubclassOf<UFGRecipe> Recipe = nullptr;
			FString ProductName;
			TArray<FString> Near;
			if (!ResolveBuildRecipe(BeltQuery, Recipe, ProductName, Near))
			{
				FString List;
				for (const FString& N : Near) { List += N + TEXT("; "); }
				Result = FString::Printf(TEXT("{\"error\":\"no belt recipe matched\",\"nearMatches\":[\"%s\"]}"), *List);
				return;
			}

			AFGRecipeManager* Recipes = AFGRecipeManager::Get(World);
			if (!Recipes || !Recipes->IsRecipeAvailable(Recipe))
			{
				Result = FString::Printf(
					TEXT("{\"error\":\"belt recipe is locked: %s (%s)\",\"recipe\":\"%s\",\"product\":\"%s\"}"),
					*McpInternal::McpJsonEscape(ProductName), *McpInternal::McpJsonEscape(Recipe->GetName()),
					*McpInternal::McpJsonEscape(Recipe->GetName()), *McpInternal::McpJsonEscape(ProductName));
				return;
			}
			const auto BuildClass = AFGBuildable::GetBuildableClassFromRecipe(Recipe);
			const bool bIsLift = BuildClass && BuildClass->IsChildOf(AFGBuildableConveyorLift::StaticClass());
			if (bHasLiftHeight && !bIsLift)
			{
				Result = TEXT("{\"error\":\"lift_height_m requires a conveyor lift recipe\"}");
				return;
			}
			if (bIsLift && (!OutConn || !ViaPts.IsEmpty()))
			{
				Result = TEXT("{\"error\":\"a conveyor lift requires a free output and does not support intermediate waypoints\"}");
				return;
			}
			const FVector P0 = OutConn ? OutConn->GetComponentLocation() : A;
			if (bHasLiftHeight) B.Z = P0.Z + LiftHeightM * 100.0;
			UFGFactoryConnectionComponent* InConn = FindConnectorNear(World, B, ToRadius * 100.0, false, BInfo, true, bIsLift);
			if (!InConn && !bAllowLooseEnd)
			{
				FindConnectorNear(World, B, ToRadius * 100.0, false, Nearest, false, bIsLift);
				Result = FString::Printf(TEXT("{\"error\":\"to_* does not snap to a free input connector within the radius; set allow_loose_end to leave a free end\",\"fromOutput\":%s,\"nearestInput\":%s}"),
					OutConn ? *AInfo : TEXT("null"), Nearest.IsEmpty() ? TEXT("null") : *Nearest);
				return;
			}

			const double RequestedHeight = bHasLiftHeight ? LiftHeightM * 100.0
				: (InConn ? InConn->GetComponentLocation().Z : B.Z) - P0.Z;
			if (bIsLift && (!FMath::IsFinite(RequestedHeight) || RequestedHeight == 0.0))
			{
				Result = TEXT("{\"error\":\"conveyor lift inlet and outlet must be at different elevations\"}");
				return;
			}

			if (!Wallet.Resolve(World))
			{
				Result = TEXT("{\"error\":\"payment source unavailable\"}");
				return;
			}

			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			if (!Char)
			{
				for (TActorIterator<AFGCharacterPlayer> PIt(World); PIt; ++PIt)
				{
					if (*PIt && IsValid(*PIt)) { Char = *PIt; break; }
				}
			}

			AFGHologram* H = AFGHologram::SpawnHologramFromRecipe(Recipe, Char ? (AActor*)Char : (AActor*)World->GetWorldSettings(), P0, Char);
			if (!H)
			{
				Result = FString::Printf(TEXT("{\"error\":\"belt hologram spawn failed for recipe %s\"}"), *Recipe->GetName());
				return;
			}
			AFGConveyorLiftHologram* Lift = Cast<AFGConveyorLiftHologram>(H);
			if (bIsLift != (Lift != nullptr))
			{
				H->Destroy();
				Result = TEXT("{\"error\":\"conveyor lift recipe and native hologram type do not agree\"}");
				return;
			}
			if (!H->HasActorBegunPlay())
			{
				H->DispatchBeginPlay();
			}

			// Loose ends aim at the real surface below the point, like the build gun does.
			const auto SurfaceHit = [World](const FVector& P)
			{
				FHitResult Hit;
				FCollisionQueryParams Q(SCENE_QUERY_STAT(McpBeltEnd), false);
				if (World->LineTraceSingleByChannel(Hit, P + FVector(0.0, 0.0, 300.0), P - FVector(0.0, 0.0, 600.0), ECC_WorldStatic, Q)) return Hit;
				return MakePointHit(P, nullptr, FVector(0.f, 0.f, 1.f));
			};
			FHitResult HitFrom = OutConn
				? MakePointHit(P0, OutConn->GetOuterBuildable(), OutConn->GetForwardVector())
				: SurfaceHit(A);
			FHitResult HitTo = InConn
				? MakePointHit(InConn->GetComponentLocation(), InConn->GetOuterBuildable(), InConn->GetForwardVector())
				: bIsLift ? MakePointHit(B, nullptr, FVector::UpVector) : SurfaceHit(B);
			// A port supplies the snap location and normal, but a hit component
			// must be a primitive on the hit actor.
			if (AActor* SourceActor = HitFrom.GetActor();
				OutConn && SourceActor && (Lift || SourceActor->IsA<AFGBuildableConveyorLift>()))
			{
				HitFrom.Component = SourceActor->FindComponentByClass<UPrimitiveComponent>();
			}
			if (AActor* TargetActor = HitTo.GetActor(); Lift && InConn && TargetActor)
			{
				HitTo.Component = TargetActor->FindComponentByClass<UPrimitiveComponent>();
			}

			// Native build modes: read mBuildModeStraight / mBuildModeCurve off the
			// hologram (blueprint classes, names not hardcoded) and override.
			FString ModeNote;
			if (!BeltMode.IsEmpty())
			{
				const bool bCurve = BeltMode.Equals(TEXT("curve"), ESearchCase::IgnoreCase);
				const FName PropName(bCurve ? TEXT("mBuildModeCurve") : TEXT("mBuildModeStraight"));
				UClass* ModeCls = nullptr;
				for (UClass* C = H->GetClass(); C && !ModeCls; C = C->GetSuperClass())
				{
					if (FClassProperty* CP = FindFProperty<FClassProperty>(C, PropName))
					{
						ModeCls = Cast<UClass>(CP->GetObjectPropertyValue_InContainer(H));
					}
				}
				if (ModeCls)
				{
					H->SetBuildModeOverride(ModeCls);
					ModeNote = bCurve ? TEXT("curve") : TEXT("straight");
				}
				else
				{
					ModeNote = FString::Printf(TEXT("mode '%s' unavailable"), *BeltMode);
				}
			}

			const auto AimAtPort = [&](const FHitResult& Hit)
			{
				if (Lift && Cast<AFGBuildableConveyorLift>(Hit.GetActor()))
				{
					// Snap to the port without selecting the existing lift for upgrade.
					Lift->PreHologramPlacement(Hit, true);
					if (!Lift->TrySnapToActor(Hit)) return false;
					Lift->SetDisabled(false);
					Lift->PostHologramPlacement(Hit, true);
					return true;
				}
				H->UpdateHologramPlacement(Hit);
				return true;
			};
			const auto* SourceLift = Lift ? Cast<AFGBuildableConveyorLift>(OutConn->GetOuterBuildable()) : nullptr;
			const bool bInlineLift = SourceLift != nullptr;
			if (SourceLift)
			{
				if (SourceLift->IsFlowUpwards() != (RequestedHeight > 0.0))
				{
					H->Destroy();
					Result = TEXT("{\"error\":\"an inline continuation must extend in the source lift's flow direction\"}");
					return;
				}
				if (!FMcpConveyorLiftPlacement::StageInlineInlet(*Lift, *OutConn))
				{
					H->Destroy();
					Result = TEXT("{\"error\":\"could not align a conveyor lift to the source lift's free output\"}");
					return;
				}
			}
			else AimAtPort(HitFrom);

			const auto LiftError = [&](const TCHAR* Message)
			{
				TSharedRef<FJsonObject> Error = MakeShared<FJsonObject>();
				Error->SetStringField(TEXT("error"), Message);
				Error->SetNumberField(TEXT("requestedHeightM"), RequestedHeight / 100.0);
				Error->SetNumberField(TEXT("nativeHeightM"), FMcpConveyorLiftPlacement::SignedHeight(*Lift) / 100.0);
				Error->SetStringField(TEXT("reasons"), HoloDisqualifierText(Lift));
				Error->SetObjectField(TEXT("liftPreview"), FMcpConveyorLiftPlacement::Preview(*Lift));
				H->Destroy();
				return Error;
			};
			if (Lift)
			{
				// Lock the first snap before setting the outlet. The native hover
				// path can leave a connector-snapped lift at its initial height.
				if (Lift->GetUpgradedActor() || (!bInlineLift && Lift->DoMultiStepPlacement(false)))
				{
					Result = FinishJson(LiftError(TEXT("native conveyor lift did not enter outlet placement")));
					return;
				}
				const bool bVerticalPort = OutConn->IsConnectionVertical() || (InConn && InConn->IsConnectionVertical());
				const double GridHeight = FMcpConveyorLiftPlacement::StageOutlet(*Lift, RequestedHeight, bVerticalPort, !InConn);
				if (GridHeight == 0.0 || (!InConn && !McpConveyorLiftMath::MatchesHeight(RequestedHeight, GridHeight)))
				{
					TSharedRef<FJsonObject> Error = LiftError(TEXT("requested signed height does not fit the native conveyor lift grid"));
					Error->SetNumberField(TEXT("nearestGridHeightM"), GridHeight / 100.0);
					Result = FinishJson(Error);
					return;
				}
				if (InConn) AimAtPort(HitTo);
			}
			for (const FVector& VP : ViaPts)
			{
				H->UpdateHologramPlacement(MakePointHit(VP, nullptr, FVector(0.f, 0.f, 1.f)));
				H->DoMultiStepPlacement(true);
			}
			// A loose outlet already has complete geometry at placement point 1.
			// Paired lifts still need the native second click to accept the target.
			bool bDone = Lift && !InConn;
			for (int32 i = 0; i < MaxSteps && !bDone; ++i)
			{
				if (H->DoMultiStepPlacement(true))
				{
					bDone = true;
					break;
				}
				AimAtPort(HitTo);
				// Same trick as FinishHoloBuild: the game keeps FGCDInitializing on
				// the list until the hologram ticks a few times; pump its Tick() so
				// multi-step placement can actually finish within one synchronous call.
				if (!H->HasActorBegunPlay())
				{
					H->DispatchBeginPlay();
				}
				for (int32 t = 0; t < 20 && !bDone; ++t)
				{
					H->Tick(0.05f);
					if (H->DoMultiStepPlacement(true))
					{
						bDone = true;
						break;
					}
					AimAtPort(HitTo);
				}
			}
			if (!bDone && !Lift)
			{
				// Dry-run parity: if the only remaining disqualifiers are init/soft,
				// let FinishHoloBuild's dry path report validity instead of failing.
				bool bSoftOnly = true;
				TArray<TSubclassOf<UFGConstructDisqualifier>> DqBelt;
				H->GetConstructDisqualifiers(DqBelt);
				for (TSubclassOf<UFGConstructDisqualifier> D : DqBelt)
				{
					if (!D || !(LowerUnicode(D->GetName()).Contains(TEXT("initializing")) || UFGConstructDisqualifier::GetIsSoftDisqualifier(D)))
					{
						bSoftOnly = false;
						break;
					}
				}
				if (!(bDry && bSoftOnly))
				{
					const FString Dq = HoloDisqualifierText(H);
					H->Destroy();
					Result = FString::Printf(TEXT("{\"error\":\"belt placement did not complete\",\"reasons\":\"%s\"}"), *Dq);
					return;
				}
			}

			double NativeHeight = 0.0;
			TSharedPtr<FJsonObject> LiftPreview;
			if (Lift)
			{
				NativeHeight = FMcpConveyorLiftPlacement::SignedHeight(*Lift);
				if (!McpConveyorLiftMath::MatchesHeight(RequestedHeight, NativeHeight))
				{
					Result = FinishJson(LiftError(TEXT("native conveyor lift did not reach the requested signed height")));
					return;
				}
				if (bInlineLift && !FMcpConveyorLiftPlacement::HasInlineAxis(*Lift, P0))
				{
					Result = FinishJson(LiftError(TEXT("native conveyor lift did not stay in line with the source lift")));
					return;
				}
				if (!bDone || Lift->GetUpgradedActor() || !FMcpConveyorLiftPlacement::MatchesPorts(*Lift, OutConn, InConn))
				{
					Result = FinishJson(LiftError(TEXT("native conveyor lift could not finish with the requested inlet and outlet")));
					return;
				}
				if (bDry) LiftPreview = FMcpConveyorLiftPlacement::Preview(*Lift);
			}

			McpInternal::FBuildOutcome BeltOutcome;
			Result = CompleteHologram(H, World, TEXT("build_belt"), bDry, Wallet, false, PreviewCost, &BeltOutcome);
			const bool bBuilt = Result.StartsWith(TEXT("{\"built\""));
			UFGFactoryConnectionComponent* BuiltOutlet = nullptr;
			if (bBuilt && bIsLift)
			{
				if (!IsValid(BeltOutcome.BuiltActor))
				{
					Result = TEXT("{\"error\":\"constructed lift actor could not be verified\",\"rolledBack\":false}");
					return;
				}
				auto* BuiltLift = Cast<AFGBuildableConveyorLift>(BeltOutcome.BuiltActor);
				auto* Inlet = BuiltLift ? BuiltLift->GetConnection0() : nullptr;
				BuiltOutlet = BuiltLift ? BuiltLift->GetConnection1() : nullptr;
				if (Inlet && Inlet->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT) Swap(Inlet, BuiltOutlet);

				const double BuiltHeight = Inlet && BuiltOutlet
					? BuiltOutlet->GetComponentLocation().Z - Inlet->GetComponentLocation().Z : 0.0;
				const FVector SourceAt = OutConn->GetComponentLocation();
				constexpr double AlignmentToleranceCm = McpConveyorLiftMath::HeightToleranceCm;
				const bool bInlineGeometry = !bInlineLift || (Inlet && BuiltOutlet
					&& FVector::DistSquared(SourceAt, Inlet->GetComponentLocation()) <= FMath::Square(AlignmentToleranceCm)
					&& FVector::DistSquared2D(SourceAt, BuiltOutlet->GetComponentLocation()) <= FMath::Square(AlignmentToleranceCm));
				const bool bMatchesPreview = bInlineGeometry
					&& Inlet && Inlet->GetDirection() == EFactoryConnectionDirection::FCD_INPUT
					&& BuiltOutlet && BuiltOutlet->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT
					&& BuiltOutlet->GetConnection() == InConn
					&& McpConveyorLiftMath::MatchesHeight(NativeHeight, BuiltHeight)
					&& McpConveyorLiftMath::MatchesHeight(RequestedHeight, BuiltHeight);
				if (bMatchesPreview && bInlineLift && !Inlet->IsConnected() && !OutConn->IsConnected()
					&& !Inlet->GetConnection() && !OutConn->GetConnection()
					&& (Inlet->CanConnectTo(OutConn) || OutConn->CanConnectTo(Inlet)))
				{
					// Finalize a compatible shared-endpoint joint if Construct left it open.
					OutConn->SetConnection(Inlet);
				}
				if (!bMatchesPreview || Inlet->GetConnection() != OutConn || OutConn->GetConnection() != Inlet)
				{
					const FString ActorName = BeltOutcome.BuiltActor->GetName();
					TArray<FInventoryStack> Refunded, Overflow;
					FString RollbackError;
					const bool bRefunded = McpInternal::DismantleActorWithRefund(World, BeltOutcome.BuiltActor, Wallet,
						Refunded, Overflow, RollbackError);
					if (bRefunded && PreviewCost) PreviewCost->Reset();
					Result = FString::Printf(TEXT("{\"error\":\"created lift did not match the previewed alignment, height, direction or connections\",\"rolledBack\":%s,\"leftoverActor\":\"%s\",\"rollbackError\":\"%s\"}"),
						bRefunded ? TEXT("true") : TEXT("false"), bRefunded ? TEXT("") : *McpInternal::McpJsonEscape(ActorName),
						*McpInternal::McpJsonEscape(RollbackError));
					return;
				}
			}
			if (bBuilt || Result.StartsWith(TEXT("{\"dryRun\"")))
			{
				const TSharedRef<FJsonObject> Reply = McpInternal::ParseArgs(Result).ToSharedRef();
				Reply->SetStringField(TEXT("product"), ProductName);
				if (OutConn) Reply->SetObjectField(TEXT("from"), McpInternal::ParseArgs(AInfo));
				else Reply->SetField(TEXT("from"), MakeShared<FJsonValueNull>());
				if (InConn) Reply->SetObjectField(TEXT("to"), McpInternal::ParseArgs(BInfo));
				else Reply->SetField(TEXT("to"), MakeShared<FJsonValueNull>());
				if (!OutConn) Reply->SetBoolField(TEXT("looseStart"), true);
				if (!InConn) Reply->SetBoolField(TEXT("looseEnd"), true);
				if (bIsLift)
				{
					Reply->SetNumberField(TEXT("liftHeightM"), NativeHeight / 100.0);
					Reply->SetStringField(TEXT("liftDirection"), NativeHeight < 0.0 ? TEXT("down") : TEXT("up"));
					if (LiftPreview) Reply->SetObjectField(TEXT("liftPreview"), LiftPreview);
				}
				if (bDry && !BeltOutcome.bCanPay)
				{
					TArray<FItemAmount> Missing;
					for (const FItemAmount& Line : BeltOutcome.Cost)
					{
						const int32 Shortfall = Line.Amount - Wallet.Count(Line.ItemClass);
						if (Shortfall > 0) Missing.Emplace(Line.ItemClass, Shortfall);
					}
					Reply->SetArrayField(TEXT("missingMaterials"), McpInternal::AmountsToJson(Missing));
				}
				if (!ModeNote.IsEmpty()) Reply->SetStringField(TEXT("mode"), ModeNote);
				if (bBuilt)
				{
					const TSharedRef<FJsonObject> Snapped = MakeShared<FJsonObject>();
					if (OutConn) Snapped->SetBoolField(TEXT("from"), OutConn->IsConnected());
					else Snapped->SetField(TEXT("from"), MakeShared<FJsonValueNull>());
					if (InConn) Snapped->SetBoolField(TEXT("to"), InConn->IsConnected());
					else Snapped->SetField(TEXT("to"), MakeShared<FJsonValueNull>());
					Reply->SetObjectField(TEXT("snapped"), Snapped);
					if (!InConn)
					{
						// Return the lift's actual free output; the native snap can shift its XY.
						FString Outlet;
						if (BuiltOutlet) Outlet = ConnectorJson(BuiltOutlet);
						else
						{
							UFGFactoryConnectionComponent* End = FindConnectorNear(World, B, 300.0, true, Outlet, true);
							if (End && !Cast<AFGBuildableConveyorBase>(End->GetOuterBuildable())) Outlet.Empty();
						}
						if (Outlet.IsEmpty()) Reply->SetField(TEXT("outlet"), MakeShared<FJsonValueNull>());
						else Reply->SetObjectField(TEXT("outlet"), McpInternal::ParseArgs(Outlet));
					}
				}
				Result = FinishJson(Reply);
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	UFGPowerConnectionComponent* FindPowerConnectorNear(UWorld* World, const FVector& P, double RadiusUU, FString& OutInfo)
	{
		UFGPowerConnectionComponent* Best = nullptr;
		float BestDist = 1e30f;
		auto CheckActor = [&](AActor* Actor)
		{
			if (!Actor || !IsValid(Actor) || Actor->IsValidLowLevelFast(true) == false) return;
			TArray<UFGPowerConnectionComponent*> Comps;
			Actor->GetComponents<UFGPowerConnectionComponent>(Comps);
			for (UFGPowerConnectionComponent* C : Comps)
			{
				if (!C) continue;
				const float D = FVector::Dist(C->GetComponentLocation(), P);
				if (D > RadiusUU || D >= BestDist) continue;
				Best = C;
				BestDist = D;
			}
		};
		for (TActorIterator<AFGBuildable> It(World); It; ++It) CheckActor(*It);
		for (TActorIterator<AFGDropPod> It(World); It; ++It) CheckActor(*It);
		if (Best)
		{
			AActor* Owner = Best->GetOwner();
			OutInfo = FString::Printf(TEXT("{\"class\":\"%s\",\"distance_m\":%.1f}"),
				Owner ? *Owner->GetClass()->GetName() : TEXT("?"), BestDist / 100.0);
		}
		return Best;
	}

	FMcpToolResult ToolWire(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* OutCost = nullptr)
	{
		double AX = 0, AY = 0, AZ = 0, BX = 0, BY = 0, BZ = 0, RA = 12.0, RB = 12.0;
		if (!Args->TryGetNumberField(TEXT("x1"), AX) || !Args->TryGetNumberField(TEXT("y1"), AY) || !Args->TryGetNumberField(TEXT("z1"), AZ) ||
			!Args->TryGetNumberField(TEXT("x2"), BX) || !Args->TryGetNumberField(TEXT("y2"), BY) || !Args->TryGetNumberField(TEXT("z2"), BZ))
			return {true, TEXT("{\"error\":\"x1,y1,z1,x2,y2,z2 (meters) required\"}")};
		Args->TryGetNumberField(TEXT("r1"), RA);
		Args->TryGetNumberField(TEXT("r2"), RB);

		McpInternal::FWallet Wallet;
		if (!Wallet.Read(Args, TEXT("charge_from"), TEXT("none")))
		{
			if (Wallet.Mode == TEXT("storage"))
				return {true, TEXT("{\"error\":\"storage payment requires storage_x, storage_y, storage_z and a positive storage_radius_m if provided\"}")};
			return {true, TEXT("{\"error\":\"invalid charge_from or storage coordinates\"}")};
		}
		const FString& ChargeFrom = Wallet.Mode;

		FString Result = TEXT("{\"error\":\"no active game world\"}");
		RunOnGameThread([&]()
		{
			UWorld* World = GetGameWorld();
			if (!World) return;
			const FVector A(AX * 100.0, AY * 100.0, AZ * 100.0);
			const FVector B(BX * 100.0, BY * 100.0, BZ * 100.0);

			auto CircuitOf = [](UFGPowerConnectionComponent* C) -> UObject*
			{
				UObject* Circ = nullptr;
				if (UFunction* F = C->FindFunction(FName(TEXT("GetPowerCircuit")))) C->ProcessEvent(F, &Circ);
				return Circ;
			};

			FString AInfo, BInfo;
			UFGPowerConnectionComponent* CompA = FindPowerConnectorNear(World, A, RA * 100.0, AInfo);
			UFGPowerConnectionComponent* CompB = FindPowerConnectorNear(World, B, RB * 100.0, BInfo);
			if (!CompA || !CompB)
			{
				Result = FString::Printf(TEXT("{\"error\":\"power connector not found\",\"a\":%s,\"b\":%s}"),
					CompA ? *AInfo : TEXT("null"), CompB ? *BInfo : TEXT("null"));
				return;
			}
			// A direct line between the two connectors means the call is a repeat: report it and
			// never charge or spawn again. Circuit identity alone misses unpowered circuits.
			bool bDirectlyWired = false;
			for (TActorIterator<AFGBuildableWire> It(World); It && !bDirectlyWired; ++It)
			{
				AFGBuildableWire* Existing = *It;
				if (!IsValid(Existing)) continue;
				UFGCircuitConnectionComponent* C0 = Existing->GetConnection(0);
				UFGCircuitConnectionComponent* C1 = Existing->GetConnection(1);
				bDirectlyWired = (C0 == CompA && C1 == CompB) || (C0 == CompB && C1 == CompA);
			}
			UObject* CircA = CircuitOf(CompA);
			UObject* CircB = CircuitOf(CompB);
			if (bDirectlyWired || (CircA && CircA == CircB))
			{
				Result = FString::Printf(TEXT("{\"alreadyConnected\":true,\"a\":%s,\"b\":%s,\"chargedFrom\":\"none\",\"charged\":[]}"), *AInfo, *BInfo);
				return;
			}

			// The native Connect path bypasses the build gun and its inventory charge.
			TArray<FString> NearW;
			UClass* WireCls = FindClassByPattern(AFGBuildableWire::StaticClass(), TEXT("PowerLine"), NearW);
			if (!WireCls)
			{
				// No wire instance ever built in this save -> class not loaded. Force-load
				// the vanilla blueprint (path from save-format docs).
				WireCls = StaticLoadClass(AFGBuildableWire::StaticClass(), nullptr,
					TEXT("/Game/FactoryGame/Buildable/Factory/PowerLine/Build_PowerLine.Build_PowerLine_C"));
			}
			if (!WireCls)
			{
				Result = TEXT("{\"error\":\"wire class not found\"}");
				return;
			}

			TArray<FItemAmount> Cost;
			TSubclassOf<UFGRecipe> RecipeClass;
			if (ChargeFrom != TEXT("none"))
			{
				FString Product;
				TArray<FString> Near;
				AFGRecipeManager* Recipes = AFGRecipeManager::Get(World);
				if (!ResolveBuildRecipe(TEXT("Recipe_PowerLine_C"), RecipeClass, Product, Near)
					|| !Recipes || !Recipes->IsRecipeAvailable(RecipeClass))
				{
					Result = TEXT("{\"error\":\"power line recipe unavailable\"}");
					return;
				}
				const auto AType = static_cast<EPowerConnectionType>(McpInternal::ReflectByteField(CompA, TEXT("mPowerConnectionType")));
				const auto BType = static_cast<EPowerConnectionType>(McpInternal::ReflectByteField(CompB, TEXT("mPowerConnectionType")));
				if (CompA == CompB || CompA->GetOwner() == CompB->GetOwner()
					|| CompA->GetNumFreeConnections() <= 0 || CompB->GetNumFreeConnections() <= 0
					|| (AType != BType && AType != EPowerConnectionType::PCT_Any && BType != EPowerConnectionType::PCT_Any))
				{
					Result = TEXT("{\"error\":\"power sockets cannot accept this connection\"}");
					return;
				}
				const bool bTowerA = AType == EPowerConnectionType::PCT_PowerTower;
				const bool bTowerB = BType == EPowerConnectionType::PCT_PowerTower;
				const double Length = FVector::Dist(CompA->GetComponentLocation(), CompB->GetComponentLocation());
				UObject* WireDefaults = WireCls->GetDefaultObject();
				const float MaxLength = McpInternal::ReflectFloatField(WireDefaults, bTowerA && bTowerB ? TEXT("mMaxPowerTowerLength") : TEXT("mMaxLength"));
				if (MaxLength <= 0.0f || Length > MaxLength)
				{
					Result = TEXT("{\"error\":\"power line exceeds the native socket span limit\"}");
					return;
				}
				Cost = McpInternal::MergeAmounts(UFGRecipe::GetIngredients(World, RecipeClass));
				const float LengthPerCost = McpInternal::ReflectFloatField(WireDefaults, TEXT("mLengthPerCost"));
				if (LengthPerCost > 0.0f)
				{
					const int32 Multiplier = FMath::Max(1, FMath::CeilToInt(Length / LengthPerCost));
					for (FItemAmount& Line : Cost) Line.Amount *= Multiplier;
				}
				if (!Wallet.Resolve(World))
				{
					Result = TEXT("{\"error\":\"selected wire payment inventory unavailable\"}");
					return;
				}
				if (Cost.IsEmpty() || !Wallet.CanPay(Cost))
				{
					Result = TEXT("{\"error\":\"insufficient items for the power line cost\"}");
					return;
				}
			}


			if (ChargeFrom != TEXT("none") && !Wallet.Debit(Cost))
			{
				Result = TEXT("{\"error\":\"wire payment failed\"}");
				return;
			}
			const auto RestoreCost = [&]()
			{
				for (const FItemAmount& Line : Cost) Wallet.Credit(FInventoryStack(Line.Amount, Line.ItemClass));
			};

			const FVector P0 = CompA->GetComponentLocation();
			const FVector P1 = CompB->GetComponentLocation();
			FTransform WT;
			WT.SetTranslation((P0 + P1) * 0.5);
			WT.SetRotation((P1 - P0).GetSafeNormal().ToOrientationQuat());
			AFGBuildableWire* Wire = World->SpawnActorDeferred<AFGBuildableWire>(WireCls, WT, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (!Wire)
			{
				RestoreCost();
				Result = TEXT("{\"error\":\"wire spawn failed\"}");
				return;
			}
			if (RecipeClass)
			{
				if (FObjectPropertyBase* BuiltWith = FindFProperty<FObjectPropertyBase>(Wire->GetClass(), TEXT("mBuiltWithRecipe")))
					BuiltWith->SetObjectPropertyValue_InContainer(Wire, RecipeClass.Get());
			}
			UGameplayStatics::FinishSpawningActor(Wire, WT);
			const bool bConn = Wire->Connect(CompA, CompB);

			UObject* CircA2 = CircuitOf(CompA);
			UObject* CircB2 = CircuitOf(CompB);
			const bool bSame = CircA2 && (CircA2 == CircB2);
			const FVector WL = Wire->GetActorLocation();
			if (!bConn || !bSame)
			{
				// Clean up a dangling wire so we do not litter the world on failure.
				Wire->Destroy();
				RestoreCost();
				Result = FString::Printf(TEXT("{\"error\":\"wire connect failed\",\"connect\":%s,\"sameCircuit\":%s,\"a\":%s,\"b\":%s}"),
					bConn ? TEXT("true") : TEXT("false"), bSame ? TEXT("true") : TEXT("false"), *AInfo, *BInfo);
				return;
			}
			if (OutCost) *OutCost = Cost;
			TSharedRef<FJsonObject> Payment = MakeShared<FJsonObject>();
			Payment->SetStringField(TEXT("chargedFrom"), ChargeFrom);
			Payment->SetArrayField(TEXT("charged"), McpInternal::AmountsToJson(Cost));
			if (ChargeFrom == TEXT("storage") && Wallet.Inventory && Wallet.Inventory->GetOwner())
			{
				const FVector Location = Wallet.Inventory->GetOwner()->GetActorLocation() / 100.0;
				const auto Storage = MakeShared<FJsonObject>();
				Storage->SetNumberField(TEXT("x"), Location.X);
				Storage->SetNumberField(TEXT("y"), Location.Y);
				Storage->SetNumberField(TEXT("z"), Location.Z);
				Payment->SetObjectField(TEXT("storageAt"), Storage);
			}
			Result = FString::Printf(TEXT("{\"built\":\"Build_PowerLine\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"sameCircuit\":true,\"a\":%s,\"b\":%s,%s"),
				WL.X / 100.0, WL.Y / 100.0, WL.Z / 100.0, *AInfo, *BInfo, *FinishJson(Payment).RightChop(1));
		});
		return {Result.StartsWith(TEXT("{\"error\"")), Result};
	}

	FMcpToolResult ToolResetPowerFuse(const TSharedPtr<FJsonObject>& Args)
	{
		FVector At;
		if (!Args->TryGetNumberField(TEXT("x"), At.X)
			|| !Args->TryGetNumberField(TEXT("y"), At.Y)
			|| !Args->TryGetNumberField(TEXT("z"), At.Z) || At.ContainsNaN())
		{
			return {true, TEXT("{\"error\":\"x,y,z required\"}")};
		}
		double Radius = 8.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		if (!FMath::IsFinite(Radius) || Radius <= 0.0) return {true, TEXT("{\"error\":\"radius_m must be positive\"}")};
		FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
		RunOnGameThread([&]()
		{
			UWorld* World = GetGameWorld();
			if (!World) return;
			FString Info;
			UFGPowerConnectionComponent* Connector = FindPowerConnectorNear(World, At * 100.0, Radius * 100.0, Info);
			UFGPowerCircuit* Circuit = nullptr;
			if (Connector)
			{
				if (UFunction* Function = Connector->FindFunction(TEXT("GetPowerCircuit")))
				{
					Connector->ProcessEvent(Function, &Circuit);
				}
			}
			if (!Circuit)
			{
				Result = {true, TEXT("{\"error\":\"no circuit at selected power connector\"}")};
				return;
			}
			const bool bWasTripped = McpInternal::ReflectBoolField(Circuit, TEXT("mIsFuseTriggered"));
			if (bWasTripped) Circuit->ResetFuse(Cast<AFGPlayerController>(World->GetFirstPlayerController()));
			TSharedRef<FJsonObject> Reply = MakeShared<FJsonObject>();
			Reply->SetBoolField(TEXT("wasTripped"), bWasTripped);
			Reply->SetBoolField(TEXT("isTripped"), McpInternal::ReflectBoolField(Circuit, TEXT("mIsFuseTriggered")));
			Result = {false, FinishJson(Reply)};
		});
		return Result;
	}

	FMcpToolResult ToolPowerCheck(const TSharedPtr<FJsonObject>& Args)
	{
		double NX = 0, NY = 0, Radius = 80.0;
		if (!Args->TryGetNumberField(TEXT("near_x"), NX) || !Args->TryGetNumberField(TEXT("near_y"), NY)
			|| !FMath::IsFinite(NX) || !FMath::IsFinite(NY))
			return FMcpToolResult{true, TEXT("{\"error\":\"near_x,near_y required\"}")};
		if (Args->HasField(TEXT("radius_m")))
		{
			if (!Args->TryGetNumberField(TEXT("radius_m"), Radius) || !FMath::IsFinite(Radius) || Radius <= 0.0)
				return FMcpToolResult{true, TEXT("{\"error\":\"radius_m must be positive\"}")};
		}
		double RawLimit = static_cast<double>(McpPowerMath::DefaultPowerCheckLimit);
		if (Args->HasField(TEXT("limit"))) Args->TryGetNumberField(TEXT("limit"), RawLimit);
		const int32 Limit = McpPowerMath::ClampLimit(RawLimit);
		double RawOffset = 0.0;
		if (Args->HasField(TEXT("offset"))) Args->TryGetNumberField(TEXT("offset"), RawOffset);
		const int32 Offset = McpPowerMath::ClampOffset(RawOffset);
		bool bStartArg = false;
		Args->TryGetBoolField(TEXT("start"), bStartArg);
		const double R2 = Radius * 100.0;
		UWorld* World = GetGameWorld();
		if (!World) return FMcpToolResult{true, TEXT("{\"error\":\"no active game world\"}")};
		FString Result;
		RunOnGameThread([&World, NX, NY, R2, Limit, Offset, bStartArg, &Result]()
		{
			auto SocketsArray = [](AActor* A) -> TArray<TSharedPtr<FJsonValue>>
			{
				TArray<TSharedPtr<FJsonValue>> Arr;
				if (!A) return Arr;
				TArray<UFGPowerConnectionComponent*> PCs;
				A->GetComponents<UFGPowerConnectionComponent>(PCs);
				for (UFGPowerConnectionComponent* PC : PCs)
				{
					if (!PC) continue;
					const FVector PL = PC->GetComponentLocation();
					auto Obj = MakeShared<FJsonObject>();
					Obj->SetNumberField(TEXT("px"), PL.X / 100.0);
					Obj->SetNumberField(TEXT("py"), PL.Y / 100.0);
					Obj->SetNumberField(TEXT("pz"), PL.Z / 100.0);
					Arr.Add(MakeShared<FJsonValueObject>(Obj));
				}
				return Arr;
			};

			struct FGenRec
			{
				double DistSq = 0.0;
				FString ClassName;
				FString ActorName;
				double X = 0.0;
				double Y = 0.0;
				bool bCan = false;
				float Cap = -1.f;
				float Active = 0.f;
				bool bHasFuel = false;
				float FuelAmt = -1.f;
				AFGBuildableGenerator* Actor = nullptr;
			};
			TArray<FGenRec> GenRecs;
			TMap<FString, McpPowerMath::FGeneratorTypeSubtotal> Subtotals;
			for (TActorIterator<AFGBuildableGenerator> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				AFGBuildableGenerator* G = *It;
				const FVector L = G->GetActorLocation();
				const double DX = L.X - NX * 100.0, DY = L.Y - NY * 100.0;
				const double DistSq = DX * DX + DY * DY;
				if (DistSq > R2 * R2) continue;
				bool bCan = false; float Cap = -1.f; bool bHasFuel = false; float FuelAmt = -1.f;
				if (UFunction* F = G->FindFunction(FName(TEXT("CanStartPowerProduction")))) G->ProcessEvent(F, &bCan);
				if (UFunction* F2 = G->FindFunction(FName(TEXT("GetPowerProductionCapacity")))) G->ProcessEvent(F2, &Cap);
				if (UFunction* F3 = G->FindFunction(FName(TEXT("HasFuel"))))
				{
					G->ProcessEvent(F3, &bHasFuel);
				}
				else
				{
					bHasFuel = bCan;
				}
				if (UFunction* F4 = G->FindFunction(FName(TEXT("GetFuelAmount")))) G->ProcessEvent(F4, &FuelAmt);
				if (bStartArg)
				{
					if (UFunction* F5 = G->FindFunction(FName(TEXT("Factory_StartPowerProduction")))) G->ProcessEvent(F5, nullptr);
				}
				const UFGPowerInfoComponent* Info = G->FindComponentByClass<UFGPowerInfoComponent>();
				const float Active = Info ? Info->GetBaseProduction()
					+ Info->GetDynamicProductionCapacity() * Info->GetDynamicProductionDemandFactor() : 0.f;
				const FString ClassName = G->GetClass()->GetName();
				McpPowerMath::AccumulateGeneratorSubtotal(Subtotals.FindOrAdd(ClassName), bHasFuel, Cap, Active);
				GenRecs.Add({DistSq, ClassName, G->GetName(), L.X / 100.0, L.Y / 100.0, bCan, Cap, Active, bHasFuel, FuelAmt, G});
			}
			GenRecs.Sort([](const FGenRec& A, const FGenRec& B)
			{
				if (A.DistSq != B.DistSq) return A.DistSq < B.DistSq;
				if (A.ClassName != B.ClassName) return A.ClassName < B.ClassName;
				if (A.X != B.X) return A.X < B.X;
				if (A.Y != B.Y) return A.Y < B.Y;
				return A.ActorName < B.ActorName;
			});
			const McpPowerMath::FPageSlice GenPage = McpPowerMath::ComputePage(GenRecs.Num(), Offset, Limit);
			TArray<TSharedPtr<FJsonValue>> GensArr;
			GensArr.Reserve(GenPage.Count);
			for (int32 i = GenPage.Start; i < GenPage.Start + GenPage.Count; ++i)
			{
				const FGenRec& R = GenRecs[i];
				auto Obj = MakeShared<FJsonObject>();
				Obj->SetStringField(TEXT("class"), R.ClassName);
				Obj->SetNumberField(TEXT("x"), R.X);
				Obj->SetNumberField(TEXT("y"), R.Y);
				Obj->SetBoolField(TEXT("canStart"), R.bCan);
				Obj->SetNumberField(TEXT("capacity"), McpPowerMath::Round1(R.Cap));
				Obj->SetNumberField(TEXT("activeProduction"), McpPowerMath::Round2(R.Active));
				Obj->SetBoolField(TEXT("hasFuel"), R.bHasFuel);
				Obj->SetNumberField(TEXT("fuelAmount"), McpPowerMath::Round1(R.FuelAmt));
				Obj->SetArrayField(TEXT("sockets"), SocketsArray(R.Actor));
				GensArr.Add(MakeShared<FJsonValueObject>(Obj));
			}

			struct FCompRec
			{
				double DistSq = 0.0;
				FString OwnerClass;
				FString ActorName;
				double X = 0.0;
				double Y = 0.0;
				UFGPowerInfoComponent* Comp = nullptr;
				AActor* Owner = nullptr;
			};
			TArray<FCompRec> CompRecs;
			for (TObjectIterator<UFGPowerInfoComponent> It; It; ++It)
			{
				UFGPowerInfoComponent* C = *It;
				if (!C || !IsValid(C) || C->IsValidLowLevelFast(true) == false) continue;
				AActor* Ow = C->GetOwner();
				if (!Ow || !IsValid(Ow) || Ow->GetWorld() != World) continue;
				const FVector L = Ow->GetActorLocation();
				const double DX = L.X - NX * 100.0, DY = L.Y - NY * 100.0;
				const double DistSq = DX * DX + DY * DY;
				if (DistSq > R2 * R2) continue;
				CompRecs.Add({DistSq, Ow->GetClass()->GetName(), Ow->GetName(), L.X / 100.0, L.Y / 100.0, C, Ow});
			}
			CompRecs.Sort([](const FCompRec& A, const FCompRec& B)
			{
				if (A.DistSq != B.DistSq) return A.DistSq < B.DistSq;
				if (A.OwnerClass != B.OwnerClass) return A.OwnerClass < B.OwnerClass;
				if (A.X != B.X) return A.X < B.X;
				if (A.Y != B.Y) return A.Y < B.Y;
				return A.ActorName < B.ActorName;
			});
			const McpPowerMath::FPageSlice CompPage = McpPowerMath::ComputePage(CompRecs.Num(), Offset, Limit);
			TArray<TSharedPtr<FJsonValue>> CompsArr;
			CompsArr.Reserve(CompPage.Count);
			for (int32 i = CompPage.Start; i < CompPage.Start + CompPage.Count; ++i)
			{
				const FCompRec& R = CompRecs[i];
				float Actual = -1.f, Target = -1.f;
				if (UFunction* F = R.Comp->FindFunction(FName(TEXT("GetActualConsumption")))) R.Comp->ProcessEvent(F, &Actual);
				if (UFunction* F2 = R.Comp->FindFunction(FName(TEXT("GetTargetConsumption")))) R.Comp->ProcessEvent(F2, &Target);
				UObject* Circ = nullptr;
				if (UFunction* F3 = R.Comp->FindFunction(FName(TEXT("GetPowerCircuit")))) R.Comp->ProcessEvent(F3, &Circ);
				auto Obj = MakeShared<FJsonObject>();
				Obj->SetStringField(TEXT("owner"), R.OwnerClass);
				Obj->SetNumberField(TEXT("x"), R.X);
				Obj->SetNumberField(TEXT("y"), R.Y);
				Obj->SetNumberField(TEXT("actual"), McpPowerMath::Round2(Actual));
				Obj->SetNumberField(TEXT("target"), McpPowerMath::Round2(Target));
				Obj->SetBoolField(TEXT("net"), Circ != nullptr);
				Obj->SetArrayField(TEXT("sockets"), SocketsArray(R.Owner));
				CompsArr.Add(MakeShared<FJsonValueObject>(Obj));
			}

			TArray<FString> TypeKeys;
			Subtotals.GetKeys(TypeKeys);
			TypeKeys.Sort();
			TArray<TSharedPtr<FJsonValue>> ByTypeArr;
			ByTypeArr.Reserve(TypeKeys.Num());
			for (const FString& Key : TypeKeys)
			{
				const McpPowerMath::FGeneratorTypeSubtotal& Sub = Subtotals[Key];
				auto Row = MakeShared<FJsonObject>();
				Row->SetStringField(TEXT("class"), Key);
				Row->SetNumberField(TEXT("count"), Sub.Count);
				Row->SetNumberField(TEXT("fueled"), Sub.Fueled);
				Row->SetNumberField(TEXT("running"), Sub.Running);
				Row->SetNumberField(TEXT("capacityMW"), McpPowerMath::Round1(Sub.CapacityMW));
				Row->SetNumberField(TEXT("producedMW"), McpPowerMath::Round1(Sub.ProducedMW));
				ByTypeArr.Add(MakeShared<FJsonValueObject>(Row));
			}

			const int32 TotalMatched = GenRecs.Num() + CompRecs.Num();
			const int32 Returned = GensArr.Num() + CompsArr.Num();
			const bool bTruncated = GenPage.bTruncated || CompPage.bTruncated;
			auto Reply = MakeShared<FJsonObject>();
			Reply->SetNumberField(TEXT("limit"), Limit);
			Reply->SetNumberField(TEXT("offset"), Offset);
			Reply->SetNumberField(TEXT("totalMatched"), TotalMatched);
			Reply->SetNumberField(TEXT("returned"), Returned);
			Reply->SetBoolField(TEXT("truncated"), bTruncated);
			if (bTruncated) Reply->SetNumberField(TEXT("nextOffset"), Offset + Limit);
			Reply->SetNumberField(TEXT("generatorsTotal"), GenRecs.Num());
			Reply->SetNumberField(TEXT("generatorsReturned"), GensArr.Num());
			Reply->SetBoolField(TEXT("generatorsTruncated"), GenPage.bTruncated);
			Reply->SetNumberField(TEXT("consumersTotal"), CompRecs.Num());
			Reply->SetNumberField(TEXT("consumersReturned"), CompsArr.Num());
			Reply->SetBoolField(TEXT("consumersTruncated"), CompPage.bTruncated);
			Reply->SetArrayField(TEXT("byType"), ByTypeArr);
			Reply->SetArrayField(TEXT("generators"), GensArr);
			Reply->SetArrayField(TEXT("powerConsumers"), CompsArr);
			Result = FinishJson(Reply);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolMachineStatus(const TSharedPtr<FJsonObject>& Args)
	{
		double NX = 0, NY = 0, NZ = 0;
		if (!Args->TryGetNumberField(TEXT("near_x"), NX) || !Args->TryGetNumberField(TEXT("near_y"), NY) || !Args->TryGetNumberField(TEXT("near_z"), NZ))
		{
			return {true, TEXT("{\"error\":\"near_x,near_y,near_z (meters) required\"}")};
		}
		double Radius = 50.0;
		Args->TryGetNumberField(TEXT("radius_m"), Radius);
		bool bIncludeInventory = false;
		Args->TryGetBoolField(TEXT("include_inventory"), bIncludeInventory);
		FString ClassFilter;
		Args->TryGetStringField(TEXT("class"), ClassFilter);
		int32 Limit = 15;
		Args->TryGetNumberField(TEXT("limit"), Limit);
		Limit = FMath::Clamp(Limit, 1, 100);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, NX, NY, NZ, Radius, &ClassFilter, Limit, bIncludeInventory, &Result]()
		{
			const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
			const FString F = LowerUnicode(ClassFilter);
			TArray<TSharedPtr<FJsonValue>> Machines;
			int32 Total = 0;
			for (TActorIterator<AFGBuildableFactory> It(World); It; ++It)
			{
				if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
				AFGBuildableFactory* M = *It;
				if (!M || !IsValid(M) || M->IsValidLowLevelFast(true) == false) continue;
				const FVector Loc = M->GetActorLocation();
				if (FVector::Dist(Loc, Center) > Radius * 100.0) continue;
				const FString Cls = M->GetClass()->GetName();
				if (!F.IsEmpty() && !LowerUnicode(Cls).Contains(F)) continue;
				++Total;
				if (Machines.Num() >= Limit) continue;

				TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
				J->SetNumberField(TEXT("basePowerMW"), McpInternal::ReflectFloatField(M->GetClass()->GetDefaultObject(), TEXT("mPowerConsumption")));
				J->SetStringField(TEXT("class"), Cls);
				J->SetNumberField(TEXT("x"), Loc.X / 100.0);
				J->SetNumberField(TEXT("y"), Loc.Y / 100.0);
				J->SetNumberField(TEXT("z"), Loc.Z / 100.0);

				J->SetBoolField(TEXT("hasPower"), McpInternal::ReflectBoolField(M, TEXT("mHasPower")));
				J->SetBoolField(TEXT("isProducing"), McpInternal::ReflectBoolField(M, TEXT("mIsProducing")));
				J->SetBoolField(TEXT("isPaused"), McpInternal::ReflectBoolField(M, TEXT("mIsProductionPaused")));
				J->SetNumberField(TEXT("clockPercent"), 100.f * McpInternal::ReflectFloatField(M, TEXT("mCurrentPotential"), 1.f));
				J->SetNumberField(TEXT("pendingClockPercent"), 100.f * McpInternal::ReflectFloatField(M, TEXT("mPendingPotential"), 1.f));
				J->SetNumberField(TEXT("productionMultiplier"), McpInternal::ReflectFloatField(M, TEXT("mCurrentProductionBoost"), 1.f));
				J->SetNumberField(TEXT("pendingProductionMultiplier"), McpInternal::ReflectFloatField(M, TEXT("mPendingProductionBoost"), 1.f));
				J->SetNumberField(TEXT("productivity"), M->GetProductivity());
				float Progress = 0.f;
				if (UFunction* Function = M->FindFunction(TEXT("GetProductionProgress")))
				{
					M->ProcessEvent(Function, &Progress);
				}
				J->SetNumberField(TEXT("productionProgress"), Progress);
				if (const AActor* Resource = Cast<AActor>(ReflectObjectField(M, TEXT("mExtractableResource"))))
				{
					J->SetStringField(TEXT("resourceNodeClass"), Resource->GetClass()->GetName());
				}
				if (bIncludeInventory)
				{
					const auto AddInventory = [&J, M](const TCHAR* Field, const TCHAR* Key)
					{
						if (UFGInventoryComponent* Inventory = Cast<UFGInventoryComponent>(ReflectObjectField(M, Field)))
						{
							TArray<FInventoryStack> Stacks;
							Inventory->GetInventoryStacks(Stacks, false);
							J->SetArrayField(Key, StacksToJson(Stacks));
						}
					};
					AddInventory(TEXT("mInputInventory"), TEXT("inputInventory"));
					AddInventory(TEXT("mOutputInventory"), TEXT("outputInventory"));
					AddInventory(TEXT("mInventoryPotential"), TEXT("potentialInventory"));
				}

				if (AFGBuildableManufacturer* Manu = Cast<AFGBuildableManufacturer>(M))
				{
					TSubclassOf<UFGRecipe> Recipe = CurrentRecipeOf(Manu);
					const UFGRecipe* RCDO = Recipe ? Recipe.GetDefaultObject() : nullptr;
					if (RCDO)
					{
						J->SetStringField(TEXT("recipe"), Recipe->GetName());
						TArray<TSharedPtr<FJsonValue>> Prods;
						for (const FItemAmount& P : RCDO->GetProducts())
						{
							TSharedRef<FJsonObject> PJ = MakeShared<FJsonObject>();
							PJ->SetStringField(TEXT("item"), ItemName(P.ItemClass));
							PJ->SetNumberField(TEXT("perCycle"), P.Amount);
							Prods.Add(MakeShared<FJsonValueObject>(PJ));
						}
						J->SetArrayField(TEXT("recipeProducts"), Prods);
					}
					else
					{
						J->SetStringField(TEXT("recipeProducts"), TEXT("none"));
					}
				}

				TArray<TSharedPtr<FJsonValue>> Conns;
				TArray<UFGFactoryConnectionComponent*> CompArray;
				M->GetComponents<UFGFactoryConnectionComponent>(CompArray);
				for (UFGFactoryConnectionComponent* C : CompArray)
				{
					if (!C) continue;
					TSharedRef<FJsonObject> CJ = MakeShared<FJsonObject>();
					CJ->SetStringField(TEXT("dir"), C->GetDirection() == EFactoryConnectionDirection::FCD_INPUT ? TEXT("in") : TEXT("out"));
			CJ->SetNumberField(TEXT("cx"), C->GetComponentLocation().X / 100.0);
			CJ->SetNumberField(TEXT("cy"), C->GetComponentLocation().Y / 100.0);
			CJ->SetNumberField(TEXT("cz"), C->GetComponentLocation().Z / 100.0);
					CJ->SetBoolField(TEXT("connected"), C->IsConnected());
					if (C->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT)
					{
						TArray<FInventoryItem> Peeked;
						if (C->Factory_PeekOutput(Peeked) && Peeked.Num() > 0)
						{
							CJ->SetStringField(TEXT("carries"), ItemName(Peeked[0].GetItemClass()));
						}
					}
					Conns.Add(MakeShared<FJsonValueObject>(CJ));
				}
				J->SetArrayField(TEXT("connections"), Conns);

				TArray<TSharedPtr<FJsonValue>> Power;
				TArray<UFGPowerConnectionComponent*> PComps;
				M->GetComponents<UFGPowerConnectionComponent>(PComps);
				for (UFGPowerConnectionComponent* PC : PComps)
				{
					if (!PC) continue;
					TSharedRef<FJsonObject> PJ = MakeShared<FJsonObject>();
					const FVector PL = PC->GetComponentLocation();
					PJ->SetNumberField(TEXT("px"), PL.X / 100.0);
					PJ->SetNumberField(TEXT("py"), PL.Y / 100.0);
					PJ->SetNumberField(TEXT("pz"), PL.Z / 100.0);
					Power.Add(MakeShared<FJsonValueObject>(PJ));
				}
				J->SetArrayField(TEXT("powerSockets"), Power);
				Machines.Add(MakeShared<FJsonValueObject>(J));
			}
			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalMachines"), Total);
			Root->SetArrayField(TEXT("machines"), Machines);
			Result = FinishJson(Root);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolConstructTest(const TSharedPtr<FJsonObject>& Args)
	{
		FString Query;
		if (!Args->TryGetStringField(TEXT("query"), Query) || Query.IsEmpty())
			return {true, TEXT("{\"error\":\"query required\"}")};
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
			return {true, TEXT("{\"error\":\"x,y,z required\"}")};

		UWorld* World = GetGameWorld();
		if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
		FString Result;
		RunOnGameThread([&World, &Query, X, Y, Z, &Result]()
		{
			TSubclassOf<UFGRecipe> Recipe = nullptr;
			FString ProductName;
			TArray<FString> Near;
			if (!ResolveBuildRecipe(Query, Recipe, ProductName, Near))
			{
				Result = TEXT("{\"error\":\"no recipe\"}");
				return;
			}
			APlayerController* PC = World->GetFirstPlayerController();
			AFGCharacterPlayer* Char = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			AFGHologram* H = AFGHologram::SpawnHologramFromRecipe(Recipe, Char ? (AActor*)Char : (AActor*)World->GetWorldSettings(), Target, Char);
			if (!H) { Result = TEXT("{\"error\":\"holo spawn failed\"}"); return; }

			FHitResult PlaceHit;
			FCollisionQueryParams Params(FName(TEXT("McpCtTrace")));
			bool bReal = World->LineTraceSingleByChannel(PlaceHit, Target + FVector(0, 0, 3000.0), Target - FVector(0, 0, 5000.0), ECC_Visibility, Params);
			H->UpdateHologramPlacement(bReal ? PlaceHit : MakePointHit(Target, nullptr, FVector::UpVector));

			const bool bCanBefore = H->CanConstruct();
			TArray<TSubclassOf<UFGConstructDisqualifier>> Dq;
			H->GetConstructDisqualifiers(Dq);
			FString DqList;
			for (auto& D : Dq) { if (!D) continue; const UFGConstructDisqualifier* C = D->GetDefaultObject<UFGConstructDisqualifier>(); DqList += D->GetName() + (C && CastField<FBoolProperty>(C->GetClass()->FindPropertyByName(FName(TEXT("mIsSoftDisqualifier")))) ? TEXT("") : TEXT("")); DqList += TEXT(";"); }

			H->ResetConstructDisqualifiers();
			H->SetPlacementMaterialState(EHologramMaterialState::HMS_OK);
			const bool bCanAfter = H->CanConstruct();

			AActor* Built = nullptr;
			FString Err;
			TArray<AActor*> Children;
			// Wrap: Construct may assert/crash if truly invalid; we accept the risk deliberately (throwaway test).
			if (AFGBuildableHologram* BH = Cast<AFGBuildableHologram>(H))
				Built = BH->Construct(Children, FNetConstructionID());
			else
				Built = H->Construct(Children, FNetConstructionID());
			H->Destroy();
			if (Built)
			{
				const FVector L = Built->GetActorLocation();
				Result = FString::Printf(TEXT("{\"constructed\":\"%s\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"canBefore\":%s,\"canAfterReset\":%s,\"dqWas\":\"%s\"}"),
					*Built->GetClass()->GetName(), L.X / 100.0, L.Y / 100.0, L.Z / 100.0,
					bCanBefore ? TEXT("true") : TEXT("false"), bCanAfter ? TEXT("true") : TEXT("false"), *DqList);
			}
			else
			{
				Result = FString::Printf(TEXT("{\"constructed\":null,\"canBefore\":%s,\"canAfterReset\":%s,\"dqWas\":\"%s\"}"),
					bCanBefore ? TEXT("true") : TEXT("false"), bCanAfter ? TEXT("true") : TEXT("false"), *DqList);
			}
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// Convert lightweight (instanced) buildables - foundations especially - into
	// real registered actors within a radius, using the game's own converter
	// subsystem (same mechanism that triggers when a player walks up to them).
	FMcpToolResult ToolLightweightConvert(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0, R = 15;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}
		Args->TryGetNumberField(TEXT("radius_m"), R);

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString Result;
		RunOnGameThread([&World, X, Y, Z, R, &Result]()
		{
			AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World);
			if (!LW)
			{
				Result = TEXT("{\"error\":\"no lightweight subsystem\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			AActor* A = LW->AddInstanceConverterInstigator((float)(R * 100.0), nullptr, FTransform(Target));
			Result = A ? TEXT("{\"converter\":true}") : TEXT("{\"error\":\"converter not added\"}");
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// List lightweight (instanced) buildables - foundations/walls/etc stored without actors.
	FMcpToolResult ToolLightweightList(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0, R = 50;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y))
		{
			return {true, TEXT("{\"error\":\"arguments x,y required\"}")};
		}
		Args->TryGetNumberField(TEXT("z"), Z);
		Args->TryGetNumberField(TEXT("radius_m"), R);
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, Z, R, &Result]()
		{
			AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World);
			if (!LW)
			{
				Result = TEXT("{\"error\":\"no lightweight subsystem\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			const double R2 = R * 100.0 * (R * 100.0);
			FString Items;
			int32 Total = 0;
			for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
			{
				const FString Cls = Kv.Key ? Kv.Key->GetName() : TEXT("?");
				for (int32 i = 0; i < Kv.Value.Num(); ++i)
				{
					const FRuntimeBuildableInstanceData& D = Kv.Value[i];
					if (!D.BuiltWithRecipe) continue;
					const FVector L = D.Transform.GetTranslation();
					if (FVector::DistSquared(L, Target) > R2) continue;
					++Total;
					const FRotator Rot = D.Transform.Rotator();
					if (Items.Len() > 0) Items += TEXT(",");
					Items += FString::Printf(TEXT("{\"cls\":\"%s\",\"idx\":%d,\"x\":%.1f,\"y\":%.1f,\"z\":%.1f,\"yaw\":%.0f}"),
						*Cls, i, L.X / 100.0, L.Y / 100.0, L.Z / 100.0, Rot.Yaw);
				}
			}
			Result = FString::Printf(TEXT("{\"total\":%d,\"items\":[%s]}"), Total, *Items);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	// Remove lightweight instances within radius (cleanup of misplaced lightweights).
	FMcpToolResult ToolLightweightRemove(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0, R = 50;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y))
		{
			return {true, TEXT("{\"error\":\"arguments x,y required\"}")};
		}
		Args->TryGetNumberField(TEXT("z"), Z);
		Args->TryGetNumberField(TEXT("radius_m"), R);
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		FString Result;
		RunOnGameThread([&World, X, Y, Z, R, &Result]()
		{
			AFGLightweightBuildableSubsystem* LW = AFGLightweightBuildableSubsystem::Get(World);
			if (!LW)
			{
				Result = TEXT("{\"error\":\"no lightweight subsystem\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			const double R2 = R * 100.0 * (R * 100.0);
			int32 Removed = 0;
			TArray<TSubclassOf<AFGBuildable>> Keys;
			for (const auto& Kv : LW->GetAllLightweightBuildableInstances()) Keys.Add(Kv.Key);
			for (TSubclassOf<AFGBuildable> Cls : Keys)
			{
				const TArray<FRuntimeBuildableInstanceData>* Arr = nullptr;
				for (const auto& Kv : LW->GetAllLightweightBuildableInstances())
					if (Kv.Key == Cls) { Arr = &Kv.Value; break; }
				if (!Arr) continue;
				TArray<int32> Hits;
				for (int32 i = 0; i < Arr->Num(); ++i)
				{
					const FRuntimeBuildableInstanceData& D = (*Arr)[i];
					if (!D.BuiltWithRecipe) continue;
					if (FVector::DistSquared(D.Transform.GetTranslation(), Target) <= R2) Hits.Add(i);
				}
				for (int32 i = Hits.Num() - 1; i >= 0; --i)
				{
					LW->InvalidateRuntimeInstanceDataForIndex(Cls, Hits[i]);
					LW->RemoveByInstanceIndex(Cls, Hits[i]);
					++Removed;
				}
			}
			Result = FString::Printf(TEXT("{\"removed\":%d}"), Removed);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolTeleportPlayer(const TSharedPtr<FJsonObject>& Args)
	{
		double X = 0, Y = 0, Z = 0;
		if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		{
			return {true, TEXT("{\"error\":\"arguments x,y,z (meters) required\"}")};
		}
		const bool bYaw = Args->HasField(TEXT("yaw"));
		const bool bPitch = Args->HasField(TEXT("pitch"));
		double Yaw = 0, Pitch = 0;
		if ((bYaw && (!Args->TryGetNumberField(TEXT("yaw"), Yaw) || !FMath::IsFinite(Yaw) || FMath::Abs(Yaw) > 360.0)) ||
			(bPitch && (!Args->TryGetNumberField(TEXT("pitch"), Pitch) || !FMath::IsFinite(Pitch) || FMath::Abs(Pitch) > 89.0)))
		{
			return {true, TEXT("{\"error\":\"yaw must be within +/-360 and pitch within +/-89 degrees\"}")};
		}

		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString Result;
		RunOnGameThread([&World, X, Y, Z, bYaw, bPitch, Yaw, Pitch, &Result]()
		{
			APlayerController* PC = World->GetFirstPlayerController();
			APawn* Pawn = PC ? PC->GetPawn() : nullptr;
			if (!Pawn)
			{
				Result = TEXT("{\"error\":\"no player pawn\"}");
				return;
			}
			const FVector Target(X * 100.0, Y * 100.0, Z * 100.0);
			FHitResult Hit;
			const bool bOk = Pawn->K2_SetActorLocation(Target, false, Hit, true);
			if (bOk && (bYaw || bPitch))
			{
				// A missing angle keeps its current value.
				FRotator View = PC->GetControlRotation();
				if (bYaw) View.Yaw = Yaw;
				if (bPitch) View.Pitch = Pitch;
				View.Roll = 0.0;
				PC->SetControlRotation(View);
			}
			Result = bOk ? TEXT("{\"ok\":true}") : TEXT("{\"error\":\"move blocked\"}");
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}
}

FMcpToolResult ToolSpawnBuildable(const TSharedPtr<FJsonObject>& Args)
{
	FString Query;
	if (!Args->TryGetStringField(TEXT("query"), Query) || Query.IsEmpty())
		return {true, TEXT("{\"error\":\"query (class name substring, e.g. Build_Hub_C) required\"}")};
	double X = 0, Y = 0, Z = 0, Yaw = 0;
	Args->TryGetNumberField(TEXT("x"), X);
	Args->TryGetNumberField(TEXT("y"), Y);
	Args->TryGetNumberField(TEXT("z"), Z);
	Args->TryGetNumberField(TEXT("yaw"), Yaw);

	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	FString Result;
	RunOnGameThread([&World, Query, X, Y, Z, Yaw, &Result]()
	{
		TArray<FString> Near;
		UClass* Cls = FindClassByPattern(AFGBuildable::StaticClass(), Query, Near);
		if (!Cls)
		{
			FString NearJ;
			for (int32 i = 0; i < Near.Num(); ++i)
			{
				if (i) NearJ += TEXT(",");
				NearJ += FString::Printf(TEXT("\"%s\""), *Near[i]);
			}
			Result = FString::Printf(TEXT("{\"error\":\"buildable class not found for '%s'\",\"near\":[%s]}"), *Query, *NearJ);
			return;
		}
		FTransform T(FRotator(0.0, Yaw, 0.0), FVector(X * 100.0, Y * 100.0, Z * 100.0));
		AFGBuildableSubsystem* BS = AFGBuildableSubsystem::Get(World);
		AFGBuildable* B = nullptr;
		if (BS)
		{
			B = BS->BeginSpawnBuildable(Cls, T);
			if (B) UGameplayStatics::FinishSpawningActor(B, T);
		}
		if (!B)
		{
			B = World->SpawnActorDeferred<AFGBuildable>(Cls, T, nullptr, nullptr, ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
			if (B) UGameplayStatics::FinishSpawningActor(B, T);
		}
		const FVector L = B->GetActorLocation();
		Result = FString::Printf(TEXT("{\"spawned\":\"%s\",\"at\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},\"root\":%s}"),
			*B->GetClass()->GetName(), L.X / 100.0, L.Y / 100.0, L.Z / 100.0,
			B->GetRootComponent() ? TEXT("true") : TEXT("false"));
	});
	return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
}

FMcpToolResult ToolMoveBuildable(const TSharedPtr<FJsonObject>& Args)
{
	FString NameFilter;
	if (!Args->TryGetStringField(TEXT("name"), NameFilter) || NameFilter.IsEmpty())
		return {true, TEXT("{\"error\":\"name filter required\"}")};
	double NX = 0, NY = 0, NZ = 0, X = 0, Y = 0, Z = 0;
	Args->TryGetNumberField(TEXT("near_x"), NX);
	Args->TryGetNumberField(TEXT("near_y"), NY);
	Args->TryGetNumberField(TEXT("near_z"), NZ);
	double Radius = 500.0;
	Args->TryGetNumberField(TEXT("radius_m"), Radius);
	bool bDestroy = false;
	Args->TryGetBoolField(TEXT("destroy"), bDestroy);
	if (!Args->TryGetNumberField(TEXT("x"), X) || !Args->TryGetNumberField(TEXT("y"), Y) || !Args->TryGetNumberField(TEXT("z"), Z))
		return {true, TEXT("{\"error\":\"target x,y,z required\"}")};
	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	FString Result;
	RunOnGameThread([&World, NameFilter, NX, NY, NZ, Radius, X, Y, Z, bDestroy, &Result]()
	{
		const FVector Center(NX * 100.0, NY * 100.0, NZ * 100.0);
		const FString F = LowerUnicode(NameFilter);
		AFGBuildable* Best = nullptr;
		float BestD = TNumericLimits<float>::Max();
		for (TActorIterator<AFGBuildable> It(World); It; ++It)
		{
			if (!*It || !IsValid(*It) || (*It)->IsValidLowLevelFast(true) == false) continue;
			AFGBuildable* B = *It;
			if (!B || !IsValid(B) || B->IsValidLowLevelFast(true) == false) continue;
			if (!LowerUnicode(B->GetClass()->GetName()).Contains(F)) continue;
			const float D = FVector::Dist(B->GetActorLocation(), Center);
			if (D < BestD && D < Radius * 100.0) { BestD = D; Best = B; }
		}
		if (!Best)
		{
			Result = TEXT("{\"error\":\"no matching buildable near\"}");
			return;
		}
		const FVector To(X * 100.0, Y * 100.0, Z * 100.0);
		FHitResult IgnoreHit;
		const bool bMoved = Best->K2_SetActorLocationAndRotation(To, Best->GetActorRotation(), false, IgnoreHit, true);
		if (bDestroy)
		{
			Best->K2_DestroyActor();
			Result = TEXT("{\"destroyed\":true}");
			return;
		}
		const FVector L = Best->GetActorLocation();
		Result = FString::Printf(TEXT("{\"moved\":%s,\"class\":\"%s\",\"from_d_m\":%.1f,\"at\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f}}"),
			bMoved ? TEXT("true") : TEXT("false"), *Best->GetClass()->GetName(), BestD / 100.0, L.X / 100.0, L.Y / 100.0, L.Z / 100.0);
	});
	return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
}

FMcpToolResult ToolSetPhase(const TSharedPtr<FJsonObject>& Args)
{
	double Index = 0;
	if (!Args->TryGetNumberField(TEXT("index"), Index))
		return {true, TEXT("{\"error\":\"index (game phase number) required\"}")};

	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	FString Result;
	RunOnGameThread([&World, Index, &Result]()
	{
		AFGGamePhaseManager* PM = AFGGamePhaseManager::Get(World);
		if (!PM)
		{
			Result = TEXT("{\"error\":\"phase manager unavailable\"}");
			return;
		}
		const bool bOk = PM->SetGamePhaseFromGamePhaseIndex((int32)Index);
		const int32 After = PM->GetGamePhaseIndexFromGamePhase(PM->GetCurrentGamePhase());
		Result = FString::Printf(TEXT("{\"ok\":%s,\"wanted\":%d,\"after\":%d}"),
			bOk ? TEXT("true") : TEXT("false"), (int32)Index, After);
	});
	return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
}


	FMcpToolResult ToolListTrains(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}
		int32 Limit = 50;
		Args->TryGetNumberField(TEXT("limit"), Limit);

		FString Result;
		RunOnGameThread([&World, Limit, &Result]()
		{
			AFGRailroadSubsystem* RS = AFGRailroadSubsystem::Get(World);
			if (!RS)
			{
				Result = TEXT("{\"error\":\"no railroad subsystem found\"}");
				return;
			}

			TArray<AFGTrain*> AllTrains;
			RS->GetAllTrains(AllTrains);

			TArray<TSharedPtr<FJsonValue>> TrainItems;
			for (AFGTrain* Train : AllTrains)
			{
				if (!Train || !IsValid(Train)) continue;
				if (TrainItems.Num() >= Limit) break;

				TSharedRef<FJsonObject> TrainObj = MakeShared<FJsonObject>();
				TrainObj->SetStringField(TEXT("name"), Train->GetTrainName().ToString());
				TrainObj->SetBoolField(TEXT("isSelfDriving"), Train->IsSelfDrivingEnabled());

				// Locomotives / Vehicles
				TArray<TSharedPtr<FJsonValue>> VehiclesArr;
				if (AFGLocomotive* Master = Train->GetMultipleUnitMaster())
				{
					if (IsValid(Master))
					{
						const FVector Loc = Master->GetActorLocation();
						TSharedRef<FJsonObject> VObj = MakeShared<FJsonObject>();
						VObj->SetStringField(TEXT("class"), Master->GetClass()->GetName());
						VObj->SetNumberField(TEXT("x"), Loc.X / 100.0);
						VObj->SetNumberField(TEXT("y"), Loc.Y / 100.0);
						VObj->SetNumberField(TEXT("z"), Loc.Z / 100.0);
						VehiclesArr.Add(MakeShared<FJsonValueObject>(VObj));
					}
				}
				TrainObj->SetArrayField(TEXT("vehicles"), VehiclesArr);

				// Timetable
				AFGRailroadTimeTable* TT = Train->GetTimeTable();
				if (TT)
				{
					TrainObj->SetNumberField(TEXT("currentStop"), TT->GetCurrentStop());
					TArray<FTimeTableStop> Stops;
					TT->GetStops(Stops);
					TArray<TSharedPtr<FJsonValue>> StopsArr;
					for (int32 i = 0; i < Stops.Num(); ++i)
					{
						const FTimeTableStop& Stop = Stops[i];
						TSharedRef<FJsonObject> StopObj = MakeShared<FJsonObject>();
						StopObj->SetNumberField(TEXT("index"), i);
						FString StationName = TEXT("Unknown");
						if (Stop.Station && IsValid(Stop.Station))
						{
							StationName = Stop.Station->GetStationName().ToString();
							const FVector SLoc = Stop.Station->GetActorLocation();
							StopObj->SetNumberField(TEXT("x"), SLoc.X / 100.0);
							StopObj->SetNumberField(TEXT("y"), SLoc.Y / 100.0);
							StopObj->SetNumberField(TEXT("z"), SLoc.Z / 100.0);
						}
						StopObj->SetStringField(TEXT("stationName"), StationName);
						StopObj->SetNumberField(TEXT("rule"), (int32)Stop.DockingRuleSet.DockingDefinition);
						StopObj->SetNumberField(TEXT("duration"), Stop.DockingRuleSet.DockForDuration);
						StopsArr.Add(MakeShared<FJsonValueObject>(StopObj));
					}
					TrainObj->SetArrayField(TEXT("stops"), StopsArr);
				}
				else
				{
					TrainObj->SetArrayField(TEXT("stops"), TArray<TSharedPtr<FJsonValue>>());
				}

				TrainItems.Add(MakeShared<FJsonValueObject>(TrainObj));
			}

			TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
			Root->SetNumberField(TEXT("totalTrains"), AllTrains.Num());
			Root->SetArrayField(TEXT("trains"), TrainItems);

			FString Out;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
			FJsonSerializer::Serialize(Root, Writer);
			Result = MoveTemp(Out);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolSetTrainTimetable(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString TrainName;
		Args->TryGetStringField(TEXT("train_name"), TrainName);
		double NX = 0.0, NY = 0.0, NZ = 0.0, Radius = 100.0;
		const bool bNear = Args->TryGetNumberField(TEXT("near_x"), NX)
			&& Args->TryGetNumberField(TEXT("near_y"), NY)
			&& Args->TryGetNumberField(TEXT("near_z"), NZ);
		Args->TryGetNumberField(TEXT("radius_m"), Radius);

		bool bSelfDriving = false;
		const bool bHasSelfDriving = Args->TryGetBoolField(TEXT("self_driving"), bSelfDriving);

		const TArray<TSharedPtr<FJsonValue>>* StopsJson = nullptr;
		Args->TryGetArrayField(TEXT("stops"), StopsJson);

		FString Result;
		RunOnGameThread([&World, TrainName, bNear, NX, NY, NZ, Radius, bHasSelfDriving, bSelfDriving, StopsJson, &Result]()
		{
			AFGRailroadSubsystem* RS = AFGRailroadSubsystem::Get(World);
			if (!RS)
			{
				Result = TEXT("{\"error\":\"no railroad subsystem\"}");
				return;
			}

			TArray<AFGTrain*> AllTrains;
			RS->GetAllTrains(AllTrains);

			// Find target train
			AFGTrain* TargetTrain = nullptr;
			const FVector NearPos(NX * 100.0, NY * 100.0, NZ * 100.0);
			float BestDistSq = (Radius * 100.0) * (Radius * 100.0);

			for (AFGTrain* T : AllTrains)
			{
				if (!T || !IsValid(T)) continue;
				if (!TrainName.IsEmpty() && T->GetTrainName().ToString().Contains(TrainName))
				{
					TargetTrain = T;
					break;
				}
				if (bNear)
				{
					for (const TObjectPtr<AFGRailroadVehicle>& V : T->mConsistData.Vehicles)
					{
						if (!V || !IsValid(V.Get())) continue;
						const float DistSq = FVector::DistSquared(V->GetActorLocation(), NearPos);
						if (DistSq < BestDistSq)
						{
							BestDistSq = DistSq;
							TargetTrain = T;
						}
					}
					if (AFGLocomotive* Master = T->GetMultipleUnitMaster())
					{
						const float DistSq = FVector::DistSquared(Master->GetActorLocation(), NearPos);
						if (DistSq < BestDistSq)
						{
							BestDistSq = DistSq;
							TargetTrain = T;
						}
					}
				}
			}

			if (!TargetTrain)
			{
				Result = TEXT("{\"error\":\"no matching train found\"}");
				return;
			}

			AFGRailroadTimeTable* TT = TargetTrain->GetTimeTable();
			if (!TT)
			{
				TT = TargetTrain->NewTimeTable();
			}
			if (!TT)
			{
				Result = TEXT("{\"error\":\"failed to get or create timetable for train\"}");
				return;
			}

			// Collect all stations in world to resolve station names / coordinates
			TArray<AFGTrainStationIdentifier*> AllStations;
			RS->GetAllTrainStations(AllStations);

			if (StopsJson)
			{
				TArray<FTimeTableStop> NewStops;
				for (const TSharedPtr<FJsonValue>& StopVal : *StopsJson)
				{
					const TSharedPtr<FJsonObject> StopObj = StopVal->AsObject();
					if (!StopObj.IsValid()) continue;

					FString StationName;
					StopObj->TryGetStringField(TEXT("station_name"), StationName);
					double SX = 0.0, SY = 0.0, SZ = 0.0;
					const bool bStopNear = StopObj->TryGetNumberField(TEXT("near_x"), SX)
						&& StopObj->TryGetNumberField(TEXT("near_y"), SY)
						&& StopObj->TryGetNumberField(TEXT("near_z"), SZ);

					AFGTrainStationIdentifier* BestStation = nullptr;
					float BestStationDistSq = 1e12f;

					for (AFGTrainStationIdentifier* St : AllStations)
					{
						if (!St || !IsValid(St)) continue;
						if (!StationName.IsEmpty() && St->GetStationName().ToString().Contains(StationName))
						{
							BestStation = St;
							break;
						}
						if (bStopNear)
						{
							const float DSq = FVector::DistSquared(St->GetActorLocation(), FVector(SX * 100.0, SY * 100.0, SZ * 100.0));
							if (DSq < BestStationDistSq)
							{
								BestStationDistSq = DSq;
								BestStation = St;
							}
						}
					}

					if (!BestStation)
					{
						Result = FString::Printf(TEXT("{\"error\":\"station not found: %s\"}"), *StationName);
						return;
					}

					FTimeTableStop Stop;
					Stop.Station = BestStation;

					FString RuleStr;
					StopObj->TryGetStringField(TEXT("rule"), RuleStr);
					double Duration = 0.0;
					StopObj->TryGetNumberField(TEXT("duration"), Duration);

					Stop.DockingRuleSet.DockForDuration = Duration;
					if (RuleStr == TEXT("full") || RuleStr == TEXT("fully_load_unload"))
					{
						Stop.DockingRuleSet.DockingDefinition = ETrainDockingDefinition::TDD_FullyLoadUnload;
					}
					else
					{
						Stop.DockingRuleSet.DockingDefinition = ETrainDockingDefinition::TDD_LoadUnloadOnce;
					}

					NewStops.Add(Stop);
				}

				TT->SetStops(NewStops);
			}

			if (bHasSelfDriving)
			{
				TargetTrain->SetSelfDrivingEnabled(bSelfDriving);
			}

			TSharedRef<FJsonObject> Resp = MakeShared<FJsonObject>();
			Resp->SetBoolField(TEXT("ok"), true);
			Resp->SetStringField(TEXT("trainName"), TargetTrain->GetTrainName().ToString());
			Resp->SetBoolField(TEXT("isSelfDriving"), TargetTrain->IsSelfDrivingEnabled());
			Resp->SetNumberField(TEXT("numStops"), TT->GetNumStops());

			FString Out;
			TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
			FJsonSerializer::Serialize(Resp, Writer);
			Result = MoveTemp(Out);
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

	FMcpToolResult ToolSetTrainSelfDriving(const TSharedPtr<FJsonObject>& Args)
	{
		UWorld* World = GetGameWorld();
		if (!World)
		{
			return {true, TEXT("{\"error\":\"no active game world\"}")};
		}

		FString TrainName;
		Args->TryGetStringField(TEXT("train_name"), TrainName);
		bool bEnable = true;
		Args->TryGetBoolField(TEXT("enabled"), bEnable);

		FString Result;
		RunOnGameThread([&World, TrainName, bEnable, &Result]()
		{
			AFGRailroadSubsystem* RS = AFGRailroadSubsystem::Get(World);
			if (!RS)
			{
				Result = TEXT("{\"error\":\"no railroad subsystem\"}");
				return;
			}

			TArray<AFGTrain*> AllTrains;
			RS->GetAllTrains(AllTrains);

			AFGTrain* TargetTrain = nullptr;
			for (AFGTrain* T : AllTrains)
			{
				if (T && IsValid(T) && T->GetTrainName().ToString().Contains(TrainName))
				{
					TargetTrain = T;
					break;
				}
			}

			if (!TargetTrain)
			{
				Result = TEXT("{\"error\":\"no matching train found\"}");
				return;
			}

			TargetTrain->SetSelfDrivingEnabled(bEnable);

			Result = FString::Printf(TEXT("{\"ok\":true,\"trainName\":\"%s\",\"isSelfDriving\":%s}"),
				*TargetTrain->GetTrainName().ToString(),
				TargetTrain->IsSelfDrivingEnabled() ? TEXT("true") : TEXT("false"));
		});
		return Result.IsEmpty() ? FMcpToolResult{true, TEXT("{\"error\":\"game thread timeout\"}")} : FMcpToolResult{false, Result};
	}

// ---------------------------------------------------------------------------
// Image capture: screenshot (player viewport) and capture_view (scene capture
// from any position/angle). Images are returned as MCP image content.
// ---------------------------------------------------------------------------
namespace McpCapture
{
	struct FImageOpts
	{
		int32 MaxWidth = 1280;
		bool bPng = false;
		int32 Quality = 75;
	};

	FImageOpts ReadImageOpts(const TSharedPtr<FJsonObject>& Args, int32 DefaultMaxWidth)
	{
		FImageOpts O;
		O.MaxWidth = DefaultMaxWidth;
		double D = 0;
		if (Args->TryGetNumberField(TEXT("max_width"), D)) O.MaxWidth = FMath::Clamp((int32)D, 64, 3840);
		if (Args->TryGetNumberField(TEXT("quality"), D)) O.Quality = FMath::Clamp((int32)D, 10, 100);
		FString Fmt;
		if (Args->TryGetStringField(TEXT("format"), Fmt)) O.bPng = Fmt.Equals(TEXT("png"), ESearchCase::IgnoreCase);
		return O;
	}

	// Box-filter downscale so the longest edge fits MaxWidth (keeps aspect ratio).
	void Downscale(const TArray<FColor>& Src, int32 W, int32 H, int32 MaxWidth, TArray<FColor>& Dst, int32& OutW, int32& OutH)
	{
		if (MaxWidth <= 0 || W <= MaxWidth)
		{
			Dst = Src; OutW = W; OutH = H;
			return;
		}
		OutW = MaxWidth;
		OutH = FMath::Max(1, (int32)FMath::RoundToInt((double)H * OutW / W));
		Dst.SetNumUninitialized(OutW * OutH);
		const double SX = (double)W / OutW, SY = (double)H / OutH;
		for (int32 Y = 0; Y < OutH; ++Y)
		{
			const int32 Y0 = (int32)(Y * SY), Y1 = FMath::Min(H, FMath::Max(Y0 + 1, (int32)((Y + 1) * SY)));
			for (int32 X = 0; X < OutW; ++X)
			{
				const int32 X0 = (int32)(X * SX), X1 = FMath::Min(W, FMath::Max(X0 + 1, (int32)((X + 1) * SX)));
				uint32 R = 0, G = 0, B = 0, N = 0;
				for (int32 YY = Y0; YY < Y1; ++YY)
				{
					const FColor* Row = Src.GetData() + (int64)YY * W;
					for (int32 XX = X0; XX < X1; ++XX) { R += Row[XX].R; G += Row[XX].G; B += Row[XX].B; ++N; }
				}
				Dst[Y * OutW + X] = FColor(R / N, G / N, B / N, 255);
			}
		}
	}

	// Encode pixels (thread-safe; ImageWrapper module must already be loaded).
	bool Encode(IImageWrapperModule* IWM, const TArray<FColor>& Px, int32 W, int32 H, const FImageOpts& O,
		FMcpToolResult& Out, int32& OutW, int32& OutH)
	{
		if (!IWM || Px.Num() != W * H || W <= 0 || H <= 0) return false;
		TArray<FColor> Small;
		Downscale(Px, W, H, O.MaxWidth, Small, OutW, OutH);
		for (FColor& C : Small) C.A = 255;
		TSharedPtr<IImageWrapper> IW = IWM->CreateImageWrapper(O.bPng ? EImageFormat::PNG : EImageFormat::JPEG);
		if (!IW.IsValid()) return false;
		if (!IW->SetRaw(Small.GetData(), (int64)Small.Num() * sizeof(FColor), OutW, OutH, ERGBFormat::BGRA, 8)) return false;
		const TArray64<uint8> Bytes = IW->GetCompressed(O.bPng ? 0 : O.Quality);
		if (Bytes.Num() == 0) return false;
		Out.ImageBase64 = FBase64::Encode(Bytes.GetData(), (uint32)Bytes.Num());
		Out.ImageMimeType = O.bPng ? TEXT("image/png") : TEXT("image/jpeg");
		return true;
	}

	// RTF_RGBA8 stores linear RGB. Encode expects display-referred RGB values, as
	// received from the viewport screenshot delegate.
	void ConvertScenePixelsToSRGB(TArray<FColor>& Pixels)
	{
		static const TStaticArray<uint8, 256> Transfer = []()
		{
			TStaticArray<uint8, 256> Values;
			for (int32 Index = 0; Index < Values.Num(); ++Index)
			{
				Values[Index] = FLinearColor(Index / 255.f, 0.f, 0.f).ToFColor(true).R;
			}
			return Values;
		}();
		for (FColor& Pixel : Pixels)
		{
			Pixel.R = Transfer[Pixel.R];
			Pixel.G = Transfer[Pixel.G];
			Pixel.B = Transfer[Pixel.B];
		}
	}

	// Per-image levels stretch: map the 1st..99th luminance percentiles to 0..255, mild gamma lift.
	void AutoLevels(TArray<FColor>& Px)
	{
		if (Px.Num() == 0) return;
		uint32 Hist[256] = {0};
		for (const FColor& C : Px) Hist[(C.R * 54 + C.G * 183 + C.B * 19) >> 8]++;
		const uint64 N = Px.Num();
		int32 Lo = 0, Hi = 255; uint64 Acc = 0;
		for (int32 i = 0; i < 256; ++i) { Acc += Hist[i]; if (Acc >= N / 100) { Lo = i; break; } }
		Acc = 0;
		for (int32 i = 255; i >= 0; --i) { Acc += Hist[i]; if (Acc >= N / 100) { Hi = i; break; } }
		if (Hi - Lo < 8) return;
		uint8 Lut[256];
		for (int32 i = 0; i < 256; ++i)
		{
			const double T = FMath::Clamp((double)(i - Lo) / (Hi - Lo), 0.0, 1.0);
			Lut[i] = (uint8)FMath::RoundToInt(255.0 * FMath::Pow(T, 0.8));
		}
		for (FColor& C : Px) { C.R = Lut[C.R]; C.G = Lut[C.G]; C.B = Lut[C.B]; }
	}

	bool ReadBrightness(const TSharedPtr<FJsonObject>& Args, bool bAllowDay, FString& Mode)
	{
		Mode = TEXT("auto");
		return !Args->HasField(TEXT("brightness")) ||
			(Args->TryGetStringField(TEXT("brightness"), Mode) &&
				(Mode == TEXT("auto") || Mode == TEXT("off") || (bAllowDay && Mode == TEXT("day"))));
	}

	bool IsLowDaylight(UWorld* World)
	{
		const auto* Time = AFGTimeOfDaySubsystem::Get(World);
		return !Time || Time->IsNight() || Time->GetDayPct() < 0.2f;
	}

	struct FCaptureLuminance
	{
		int32 Median = 0;
		int32 UpperQuartile = 0;
	};

	FCaptureLuminance MeasureLuminance(const TArray<FColor>& Pixels, int32 Width, int32 Height)
	{
		// Favor the subject below the horizon and ignore HUD elements at the edges.
		int32 Histogram[256]{};
		int32 Count = 0;
		for (int32 Y = Height / 3; Y < Height * 7 / 8; Y += 4)
		{
			for (int32 X = Width / 8; X < Width * 7 / 8; X += 4)
			{
				const FColor Pixel = Pixels[Y * Width + X];
				++Histogram[(Pixel.R * 54 + Pixel.G * 183 + Pixel.B * 19) >> 8];
				++Count;
			}
		}

		int32 Accumulated = 0;
		FCaptureLuminance Result;
		bool bFoundMedian = false;
		for (int32 Luma = 0; Luma < 256; ++Luma)
		{
			Accumulated += Histogram[Luma];
			if (!bFoundMedian && Accumulated * 2 >= Count)
			{
				Result.Median = Luma;
				bFoundMedian = true;
			}
			if (Accumulated * 4 >= Count * 3)
			{
				Result.UpperQuartile = Luma;
				break;
			}
		}
		return Result;
	}

	void LiftCaptureShadows(TArray<FColor>& Pixels, int32 Median)
	{
		uint8 Transfer[256];
		for (int32 Channel = 0; Channel < 256; ++Channel)
			Transfer[Channel] = McpCaptureBrightness::LiftShadow(Channel, Median);

		for (FColor& Pixel : Pixels)
		{
			Pixel.R = Transfer[Pixel.R];
			Pixel.G = Transfer[Pixel.G];
			Pixel.B = Transfer[Pixel.B];
		}
	}

	struct FSceneShot
	{
		FVector Loc = FVector::ZeroVector;
		FRotator Rot = FRotator::ZeroRotator;
		float Fov = 90.f;
		int32 W = 1280, H = 720;
		bool bClear = false;
		bool bOrtho = false;
		float OrthoWidthCm = 10000.f;
		bool bManualExposure = false;
		float ExposureBias = 0.f;
	};

	// Must run on the game thread. Renders one frame from a temporary scene capture.
	bool CaptureScene(UWorld* World, const FSceneShot& S, TArray<FColor>& OutPx, FString& OutErr,
		ESceneCaptureSource Source = ESceneCaptureSource::SCS_FinalColorLDR)
	{
		FActorSpawnParameters SP;
		SP.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		SP.ObjectFlags |= RF_Transient;
		ASceneCapture2D* Cap = World->SpawnActor<ASceneCapture2D>(S.Loc, S.Rot, SP);
		if (!Cap) { OutErr = TEXT("could not spawn scene capture"); return false; }

		UTextureRenderTarget2D* RT = NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient);
		RT->RenderTargetFormat = ETextureRenderTargetFormat::RTF_RGBA8;
		RT->ClearColor = FLinearColor::Black;
		RT->InitAutoFormat(S.W, S.H);
		RT->UpdateResourceImmediate(true);

		USceneCaptureComponent2D* C = Cap->GetCaptureComponent2D();
		C->TextureTarget = RT;
		C->CaptureSource = Source;
		C->bCaptureEveryFrame = false;
		C->bCaptureOnMovement = false;
		C->FOVAngle = S.Fov;
		if (S.bOrtho)
		{
			C->ProjectionType = ECameraProjectionMode::Orthographic;
			C->OrthoWidth = S.OrthoWidthCm;
		}
		if (S.bClear)
		{
			C->ShowFlags.SetFog(false);
			C->ShowFlags.SetVolumetricFog(false);
			C->ShowFlags.SetCloud(false);
		}
		if (S.bManualExposure)
		{
			FPostProcessSettings& PP = C->PostProcessSettings;
			PP.bOverride_AutoExposureMethod = true;
			PP.AutoExposureMethod = EAutoExposureMethod::AEM_Manual;
			PP.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
			PP.AutoExposureApplyPhysicalCameraExposure = false;
			PP.bOverride_AutoExposureBias = true;
			PP.AutoExposureBias = S.ExposureBias;
			C->PostProcessBlendWeight = 1.f;
		}

		C->CaptureScene();
		bool bOk = false;
		if (FTextureRenderTargetResource* Res = RT->GameThread_GetRenderTargetResource())
		{
			FReadSurfaceDataFlags Flags;
			Flags.SetLinearToGamma(false);
			bOk = Res->ReadPixels(OutPx, Flags); // flushes rendering commands
		}
		Cap->Destroy();
		RT->ReleaseResource();
		if (!bOk) OutErr = TEXT("reading capture pixels failed");
		return bOk && OutPx.Num() == S.W * S.H;
	}

	// Light material and normal buffers with a fixed diffuse sun and ambient fill.
	// The captures read geometry only. They never touch the world's lights or clock.
	bool CaptureDaylight(UWorld* World, const FSceneShot& Shot, TArray<FColor>& Out, FString& Error)
	{
		TArray<FColor> Albedo, Normals;
		if (!CaptureScene(World, Shot, Albedo, Error, ESceneCaptureSource::SCS_BaseColor)
			|| !CaptureScene(World, Shot, Normals, Error, ESceneCaptureSource::SCS_Normal)) return false;

		const FVector3f Sun = FVector3f(-0.55f, -0.35f, 0.75f).GetSafeNormal();
		for (int32 Index = 0; Index < Albedo.Num(); ++Index)
		{
			const FColor Packed = Normals[Index];
			const FVector3f Normal(Packed.R / 127.5f - 1.f, Packed.G / 127.5f - 1.f, Packed.B / 127.5f - 1.f);
			const float Direct = FMath::Max(0.f, FVector3f::DotProduct(Normal.GetSafeNormal(), Sun));
			const float Shade = 0.58f + 0.42f * Direct;
			const FColor Material = Albedo[Index];
			Albedo[Index] = FColor(Material.R * Shade, Material.G * Shade, Material.B * Shade);
		}
		Out = MoveTemp(Albedo);
		return true;
	}

	bool GetPlayerView(UWorld* World, FVector& Loc, FRotator& Rot, float& Fov)
	{
		APlayerCameraManager* PCM = UGameplayStatics::GetPlayerCameraManager(World, 0);
		if (!PCM) return false;
		Loc = PCM->GetCameraLocation();
		Rot = PCM->GetCameraRotation();
		Fov = PCM->GetFOVAngle();
		return true;
	}

	FString ViewJson(const FVector& Loc, const FRotator& Rot, float Fov)
	{
		return FString::Printf(TEXT("\"camera\":{\"x\":%.2f,\"y\":%.2f,\"z\":%.2f,\"yaw\":%.1f,\"pitch\":%.1f,\"fov\":%.1f}"),
			Loc.X / 100.0, Loc.Y / 100.0, Loc.Z / 100.0, Rot.Yaw, Rot.Pitch, Fov);
	}

	struct FViewportShot
	{
		std::atomic<bool> bDone{false};
		int32 W = 0, H = 0;
		TArray<FColor> Px;
		FDelegateHandle Handle;
	};
}

FMcpToolResult ToolScreenshot(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpCapture;
	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	const FImageOpts Opts = ReadImageOpts(Args, 1280);
	FString Brightness;
	if (!ReadBrightness(Args, false, Brightness))
		return {true, TEXT("{\"error\":\"brightness must be auto or off\"}")};
	bool bShowUI = false;
	Args->TryGetBoolField(TEXT("show_ui"), bShowUI);

	IImageWrapperModule* IWM = nullptr;
	FVector Loc; FRotator Rot; float Fov = 90.f;
	bool bHaveView = false;
	bool bLowDaylight = false;
	TSharedRef<FViewportShot, ESPMode::ThreadSafe> Shot = MakeShared<FViewportShot, ESPMode::ThreadSafe>();
	RunOnGameThread([&]()
	{
		IWM = &FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
		bHaveView = GetPlayerView(World, Loc, Rot, Fov);
		bLowDaylight = Brightness == TEXT("auto") && IsLowDaylight(World);
		Shot->Handle = UGameViewportClient::OnScreenshotCaptured().AddLambda(
			[Shot](int32 W, int32 H, const TArray<FColor>& Colors)
			{
				if (Shot->bDone.load()) return;
				Shot->W = W; Shot->H = H; Shot->Px = Colors;
				Shot->bDone.store(true);
			});
		FScreenshotRequest::RequestScreenshot(FString(), bShowUI, /*bAddFilenameSuffix*/ false);
	});

	const double Start = FPlatformTime::Seconds();
	while (!Shot->bDone.load() && FPlatformTime::Seconds() - Start < 5.0)
	{
		FPlatformProcess::Sleep(0.01f);
	}
	const bool bViewportOk = Shot->bDone.load();

	FString Source = TEXT("viewport");
	TArray<FColor> Px; int32 W = 0, H = 0;
	FString Err;
	RunOnGameThread([&]()
	{
		UGameViewportClient::OnScreenshotCaptured().Remove(Shot->Handle);
		if (!bViewportOk)
		{
			// No callback (HDR output, minimized window, ...): drop the pending request and
			// fall back to rendering the player's camera view with a scene capture.
			FScreenshotRequest::Reset();
			if (!bHaveView) { Err = TEXT("viewport screenshot timed out and no player camera"); return; }
			FSceneShot S; S.Loc = Loc; S.Rot = Rot; S.Fov = Fov; S.W = 1280; S.H = 720;
			if (CaptureScene(World, S, Px, Err)) { W = S.W; H = S.H; }
			Source = TEXT("scene_capture_fallback");
		}
	});
	if (bViewportOk) { Px = MoveTemp(Shot->Px); W = Shot->W; H = Shot->H; }
	else ConvertScenePixelsToSRGB(Px);
	if (Px.Num() == 0)
	{
		return {true, FString::Printf(TEXT("{\"error\":\"%s\"}"), Err.IsEmpty() ? TEXT("no pixels captured") : *Err)};
	}

	const TCHAR* Applied = TEXT("off");
	if (bLowDaylight)
	{
		const auto Levels = MeasureLuminance(Px, W, H);
		if (McpCaptureBrightness::IsDark(Levels.Median, Levels.UpperQuartile))
		{
			LiftCaptureShadows(Px, Levels.Median);
			Applied = TEXT("shadow_lift");
		}
	}

	FMcpToolResult R;
	int32 OW = 0, OH = 0;
	if (!Encode(IWM, Px, W, H, Opts, R, OW, OH))
	{
		return {true, TEXT("{\"error\":\"image encoding failed\"}")};
	}
	R.Text = FString::Printf(TEXT("{\"source\":\"%s\",\"brightness\":\"%s\",\"brightnessApplied\":\"%s\",\"width\":%d,\"height\":%d,\"originalWidth\":%d,\"originalHeight\":%d,\"bytesBase64\":%d%s%s}"),
		*Source, *Brightness, Applied, OW, OH, W, H, R.ImageBase64.Len(), bHaveView ? TEXT(",") : TEXT(""), bHaveView ? *ViewJson(Loc, Rot, Fov) : TEXT(""));
	return R;
}

FMcpToolResult ToolCaptureView(const TSharedPtr<FJsonObject>& Args)
{
	using namespace McpCapture;
	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	const FImageOpts Opts = ReadImageOpts(Args, 0);
	FString Brightness;
	if (!ReadBrightness(Args, true, Brightness))
		return {true, TEXT("{\"error\":\"brightness must be auto, off or day\"}")};

	double D = 0;
	FSceneShot S;
	if (Args->TryGetNumberField(TEXT("width"), D)) S.W = FMath::Clamp((int32)D, 64, 3840);
	if (Args->TryGetNumberField(TEXT("height"), D)) S.H = FMath::Clamp((int32)D, 64, 2160);
	Args->TryGetBoolField(TEXT("clear"), S.bClear);
	if (Args->TryGetNumberField(TEXT("exposure"), D)) { S.bManualExposure = true; S.ExposureBias = (float)D; }

	FString Mode = TEXT("perspective");
	Args->TryGetStringField(TEXT("mode"), Mode);
	const bool bTopDown = Mode.Equals(TEXT("top_down"), ESearchCase::IgnoreCase);
	S.bOrtho = bTopDown;

	double X = 0, Y = 0, Z = 0;
	const bool bHasX = Args->TryGetNumberField(TEXT("x"), X);
	const bool bHasY = Args->TryGetNumberField(TEXT("y"), Y);
	const bool bHasZ = Args->TryGetNumberField(TEXT("z"), Z);
	double Yaw = 0, Pitch = 0, Fov = 90, Span = 100, Height = 150;
	const bool bHasYaw = Args->TryGetNumberField(TEXT("yaw"), Yaw);
	const bool bHasPitch = Args->TryGetNumberField(TEXT("pitch"), Pitch);
	const bool bHasFov = Args->TryGetNumberField(TEXT("fov"), Fov);
	Args->TryGetNumberField(TEXT("span_m"), Span);
	Args->TryGetNumberField(TEXT("height_m"), Height);

	TArray<FColor> Px;
	FString Err;
	bool bOk = false;
	bool bDaylight = false;
	IImageWrapperModule* IWM = nullptr;
	RunOnGameThread([&]()
	{
		IWM = &FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
		FVector PLoc; FRotator PRot; float PFov = 90.f;
		const bool bPlayer = GetPlayerView(World, PLoc, PRot, PFov);
		if (bTopDown)
		{
			// Look straight down at (x,y) from height_m above z (or above the player's z).
			if (!(bHasX && bHasY) && !bPlayer) { Err = TEXT("x,y required (no player camera)"); return; }
			const double CX = bHasX ? X * 100.0 : PLoc.X;
			const double CY = bHasY ? Y * 100.0 : PLoc.Y;
			const double BaseZ = bHasZ ? Z * 100.0 : (bPlayer ? PLoc.Z : 0.0);
			S.Loc = FVector(CX, CY, BaseZ + Height * 100.0);
			// Yaw 0 = image "up" is +X (north-ish in world space); pass yaw to rotate.
			S.Rot = FRotator(-90.0, bHasYaw ? Yaw : 0.0, 0.0);
			S.OrthoWidthCm = FMath::Max(1.0, Span) * 100.0;
		}
		else
		{
			if (!(bHasX && bHasY && bHasZ) && !bPlayer) { Err = TEXT("x,y,z required (no player camera)"); return; }
			S.Loc = (bHasX && bHasY && bHasZ) ? FVector(X * 100.0, Y * 100.0, Z * 100.0) : PLoc;
			S.Rot = FRotator(bHasPitch ? Pitch : PRot.Pitch, bHasYaw ? Yaw : PRot.Yaw, 0.0);
			S.Fov = bHasFov ? FMath::Clamp((float)Fov, 5.f, 170.f) : PFov;
		}
		bOk = Brightness == TEXT("day") ? CaptureDaylight(World, S, Px, Err) : CaptureScene(World, S, Px, Err);
		if (!bOk) return;
		bDaylight = Brightness == TEXT("day");
		ConvertScenePixelsToSRGB(Px);
		if (Brightness != TEXT("auto") || !IsLowDaylight(World)) return;

		const auto Levels = MeasureLuminance(Px, S.W, S.H);
		if (McpCaptureBrightness::IsDark(Levels.Median, Levels.UpperQuartile))
		{
			bDaylight = CaptureDaylight(World, S, Px, Err);
			if (bDaylight) ConvertScenePixelsToSRGB(Px);
		}
	});
	if (!bOk) return {true, FString::Printf(TEXT("{\"error\":\"%s\"}"), Err.IsEmpty() ? TEXT("capture failed") : *Err)};

	bool bAutoLevels = false;
	Args->TryGetBoolField(TEXT("auto_levels"), bAutoLevels);
	if (bAutoLevels) AutoLevels(Px);

	FMcpToolResult R;
	int32 OW = 0, OH = 0;
	if (!Encode(IWM, Px, S.W, S.H, Opts, R, OW, OH)) return {true, TEXT("{\"error\":\"image encoding failed\"}")};
	FString Extra;
	if (bTopDown)
	{
		Extra = FString::Printf(TEXT(",\"spanMeters\":%.1f,\"metersPerPixel\":%.4f,\"imageUpIsYawDeg\":%.1f"),
			S.OrthoWidthCm / 100.0, S.OrthoWidthCm / 100.0 / OW, S.Rot.Yaw);
	}
	R.Text = FString::Printf(TEXT("{\"mode\":\"%s\",\"brightness\":\"%s\",\"brightnessApplied\":\"%s\",\"width\":%d,\"height\":%d,\"bytesBase64\":%d,%s%s}"),
		bTopDown ? TEXT("top_down") : TEXT("perspective"), *Brightness, bDaylight ? TEXT("day") : TEXT("off"), OW, OH, R.ImageBase64.Len(), *ViewJson(S.Loc, S.Rot, S.Fov), *Extra);
	return R;
}


// save_game: trigger a real save through the game's save session (same path as the pause menu).
struct FMcpSaveState
{
	std::atomic<bool> bDone{false};
	bool bOk = false;
	FString Message;
};

FMcpToolResult ToolSaveGame(const TSharedPtr<FJsonObject>& Args)
{
	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	FString Name;
	Args->TryGetStringField(TEXT("name"), Name);

	TSharedRef<FMcpSaveState, ESPMode::ThreadSafe> St = MakeShared<FMcpSaveState, ESPMode::ThreadSafe>();
	FString Err, SessionName, FileName;
	RunOnGameThread([&]()
	{
		// Session name via reflection (inline getters read stale offsets across game versions).
		SessionName = SaveSessionName(World->GetAuthGameMode());
		UFGSaveSession* SS = UFGSaveSession::Get(World);
		if (!SS) { Err = TEXT("save session unavailable (not the host?)"); return; }
		FileName = Name.IsEmpty() ? (SessionName.IsEmpty() ? FString(TEXT("MCP_Save")) : SessionName + TEXT("_mcp")) : Name;
		FileName = FPaths::MakeValidFileName(FileName, TEXT('_'));
		SS->SaveGame(FileName, FOnSaveGameComplete::CreateLambda([St](bool bOk, const FText& Msg, void*)
		{
			St->bOk = bOk;
			St->Message = Msg.ToString();
			St->bDone.store(true);
		}), nullptr);
	});
	if (!Err.IsEmpty()) return {true, FString::Printf(TEXT("{\"error\":\"%s\"}"), *Err)};

	const double Start = FPlatformTime::Seconds();
	while (!St->bDone.load() && FPlatformTime::Seconds() - Start < 60.0)
	{
		FPlatformProcess::Sleep(0.05f);
	}
	if (!St->bDone.load())
	{
		return {true, FString::Printf(TEXT("{\"error\":\"save did not report completion within 60s\",\"saveName\":\"%s\"}"), *FileName)};
	}
	const FString Msg = St->Message.Replace(TEXT("\\"), TEXT("/")).Replace(TEXT("\""), TEXT("'"));
	return {!St->bOk, FString::Printf(TEXT("{\"ok\":%s,\"saveName\":\"%s\",\"sessionName\":\"%s\",\"message\":\"%s\",\"seconds\":%.2f}"),
		St->bOk ? TEXT("true") : TEXT("false"), *FileName, *SessionName, *Msg, FPlatformTime::Seconds() - Start)};
}


FString McpJsonEscape(const FString& In)
{
	return In.Replace(TEXT("\\"), TEXT("\\\\")).Replace(TEXT("\""), TEXT("\\\""));
}

// list_saves: save headers from the game's save directory, newest first.
FMcpToolResult ToolListSaves(const TSharedPtr<FJsonObject>& Args)
{
	UWorld* World = GetGameWorld();
	if (!World) return {true, TEXT("{\"error\":\"no active game world\"}")};
	int32 Limit = 20;
	double D = 0;
	if (Args->TryGetNumberField(TEXT("limit"), D)) Limit = FMath::Clamp((int32)D, 1, 500);
	FString Session;
	Args->TryGetStringField(TEXT("session"), Session);

	FString Result;
	RunOnGameThread([&]()
	{
		UFGSaveSystem* Sys = UFGSaveSystem::Get(World);
		if (!Sys) { Result = TEXT("{\"error\":\"save system unavailable\"}"); return; }
		TArray<FSaveHeader> Saves = Sys->NativeEnumerateSaveGamesSync();
		Saves.Sort([](const FSaveHeader& A, const FSaveHeader& B) { return A.SaveDateTime > B.SaveDateTime; });
		TArray<FString> Items;
		for (const FSaveHeader& H : Saves)
		{
			if (!Session.IsEmpty() && !H.SessionName.Contains(Session)) continue;
			if (Items.Num() >= Limit) break;
			Items.Add(FString::Printf(TEXT("{\"saveName\":\"%s\",\"sessionName\":\"%s\",\"mapName\":\"%s\",\"savedAt\":\"%s\",\"playHours\":%.2f}"),
				*McpJsonEscape(H.SaveName), *McpJsonEscape(H.SessionName), *McpJsonEscape(H.MapName), *H.SaveDateTime.ToIso8601(), H.PlayDurationSeconds / 3600.0));
		}
		Result = FString::Printf(TEXT("{\"total\":%d,\"saves\":[%s]}"), Saves.Num(), *FString::Join(Items, TEXT(",")));
	});
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

// load_game: load a save (works from the main menu or in-game).
// With wait=true, blocks until the new world has loaded with an active pawn.
FMcpToolResult ToolLoadGame(const TSharedPtr<FJsonObject>& Args)
{
	FString Name, Session;
	Args->TryGetStringField(TEXT("name"), Name);
	Args->TryGetStringField(TEXT("session"), Session);
	bool bWait = false;
	Args->TryGetBoolField(TEXT("wait"), bWait);
	double WaitTimeoutSec = 120.0;
	if (Args->TryGetNumberField(TEXT("wait_timeout_s"), WaitTimeoutSec))
	{
		WaitTimeoutSec = FMath::Clamp(WaitTimeoutSec, 5.0, 300.0);
	}

	FString DrainErr;
	int32 InFlight = 0;
	if (!McpInternal::AcquireWorldTransitionSlot(0.5, DrainErr, InFlight))
	{
		TSharedRef<FJsonObject> ErrObj = MakeShared<FJsonObject>();
		ErrObj->SetStringField(TEXT("error"), DrainErr);
		if (InFlight > 0)
		{
			ErrObj->SetNumberField(TEXT("inFlightWorldCalls"), InFlight);
			ErrObj->SetStringField(TEXT("message"), FString::Printf(TEXT("%d world-touching tool call(s) still in flight; retry after they complete"), InFlight));
		}
		return {true, FinishJson(ErrObj)};
	}

	FString Result;
	FString LoadedSaveName, LoadedSessionName;
	bool bStarted = false;
	RunOnGameThread([&]()
	{
		UWorld* World = GetGameWorld();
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
		FSaveHeader Header;
		bool bFound = false;
		if (!Name.IsEmpty())
		{
			bFound = Sys->LoadSaveGameHeaderSync(Name, Header);
			if (bFound && !Session.IsEmpty() && Header.SessionName != Session)
			{
				Result = TEXT("{\"error\":\"named save belongs to a different session\"}");
				return;
			}
		}
		else
		{
			// Newest save, optionally within a session.
			TArray<FSaveHeader> Saves = Sys->NativeEnumerateSaveGamesSync();
			for (const FSaveHeader& H : Saves)
			{
				if (!Session.IsEmpty() && !H.SessionName.Contains(Session)) continue;
				if (!bFound || H.SaveDateTime > Header.SaveDateTime) { Header = H; bFound = true; }
			}
		}
		if (!bFound) { Result = TEXT("{\"error\":\"save not found\"}"); return; }

		LoadedSaveName = Header.SaveName;
		LoadedSessionName = Header.SessionName;
		FLoadSaveFileParameters Params;
		McpInternal::BeginWorldTransition(World, TEXT("load_game"));
		USessionMigrationSequence* Seq = Sys->LoadSaveFile(Header, Params, PC);
		if (!Seq)
		{
			McpInternal::CancelWorldTransition();
			Result = TEXT("{\"error\":\"load_game failed to start session migration\"}");
			return;
		}
		bStarted = true;
		Result = FString::Printf(TEXT("{\"ok\":true,\"loading\":\"%s\",\"sessionName\":\"%s\",\"note\":\"world is reloading; poll get_game_info until worldTransitionInProgress=false and hasPawn=true\"}"),
			*McpJsonEscape(Header.SaveName), *McpJsonEscape(Header.SessionName));
	});
	McpInternal::ReleaseWorldTransitionDrain();
	if (!bStarted)
	{
		return {true, Result.IsEmpty() ? TEXT("{\"error\":\"load_game failed\"}") : Result};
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
			ErrObj->SetStringField(TEXT("loading"), LoadedSaveName);
			ErrObj->SetStringField(TEXT("sessionName"), LoadedSessionName);
			return {true, FinishJson(ErrObj)};
		}
		WaitInfo->SetBoolField(TEXT("ok"), true);
		WaitInfo->SetBoolField(TEXT("waited"), true);
		WaitInfo->SetStringField(TEXT("loaded"), LoadedSaveName);
		return {false, FinishJson(WaitInfo)};
	}
	return {Result.StartsWith(TEXT("{\"error")), Result};
}

// quit_game: exit the game cleanly (optionally saving first).
FMcpToolResult ToolQuitGame(const TSharedPtr<FJsonObject>& Args)
{
	bool bSaveFirst = false;
	Args->TryGetBoolField(TEXT("save_first"), bSaveFirst);
	FString SaveInfo = TEXT("null");
	if (bSaveFirst)
	{
		const FMcpToolResult Saved = ToolSaveGame(Args);
		if (Saved.bIsError)
		{
			return {true, FString::Printf(TEXT("{\"error\":\"save failed, not quitting\",\"save\":%s}"), *Saved.Text)};
		}
		SaveInfo = Saved.Text;
	}
	RunOnGameThread([]() { FPlatformMisc::RequestExit(false); });
	return {false, FString::Printf(TEXT("{\"ok\":true,\"quitting\":true,\"save\":%s}"), *SaveInfo)};
}

FString FMcpTools::GetToolsListJson()
{
	static const TCHAR* ToolsJsonA = LR"json([
	{"name":"get_game_info","description":"Current map name, world time, world transition state, and Advanced Game Settings flag.","inputSchema":{"type":"object","properties":{}}},
	{"name":"get_player_state","description":"Player position (meters), yaw, health, velocity.","inputSchema":{"type":"object","properties":{}}},
	{"name":"list_buildables","description":"List built machines/structures with class and location. Args: max (int, default 100).","inputSchema":{"type":"object","properties":{"max":{"type":"integer"}}}},
	{"name":"get_buildables_summary","description":"Histogram of all built objects grouped by class name, sorted by count.","inputSchema":{"type":"object","properties":{}}},
	{"name":"find_buildables","description":"Find buildables by class-name substring and/or radius around a point (meters). Args: name (string), near_x/near_y/near_z (numbers), radius_m (default 100), limit (default 50).","inputSchema":{"type":"object","properties":{"name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"limit":{"type":"integer"}}}},
	{"name":"get_player_inventory","description":"Player inventory: item display names and counts, total slots.","inputSchema":{"type":"object","properties":{}}},
	{"name":"list_storages","description":"Storage containers with contents (item names, counts). Args: limit (default 25), include_empty (bool), near_x/near_y/near_z + radius_m filter.","inputSchema":{"type":"object","properties":{"limit":{"type":"integer"},"include_empty":{"type":"boolean"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"}}}},
	{"name":"set_recipe","description":"Set a recipe available on the nearest manufacturer. Empty its input and output inventories before assigning a new recipe. recipe selects an exact class or display name, including alternates. product retains substring matching by product name. recipeSet is true only when the machine reads the recipe back; the reply includes activeRecipe and clock. Coordinates are in meters.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"recipe":{"type":"string"},"product":{"type":"string"},"radius_m":{"type":"number"}},"required":["x","y","z"],"anyOf":[{"required":["recipe"]},{"required":["product"]}]}},
	{"name":"get_ground_z","description":"Terrain/building surface Z (meters) via downward trace. Give x,y for one point, points [{x,y}] or grid {x0,y0,x1,y1,step_m} (corners inclusive) for up to 100 points; batch replies are [x,y,z|null] rows.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"points":{"type":"array","minItems":1,"maxItems":100,"items":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"}},"required":["x","y"]}},"grid":{"type":"object","properties":{"x0":{"type":"number"},"y0":{"type":"number"},"x1":{"type":"number"},"y1":{"type":"number"},"step_m":{"type":"number","exclusiveMinimum":0}},"required":["x0","y0","x1","y1","step_m"]}},"oneOf":[{"required":["x","y"]},{"required":["points"]},{"required":["grid"]}]}},
	{"name":"get_resource_nodes","description":"Resource nodes: resource name, purity (Impure/Normal/Pure), location in meters. Args: limit (default 60).","inputSchema":{"type":"object","properties":{"limit":{"type":"integer"}}}},
	{"name":"list_recipes","description":"Game crafting/build recipes (products + ingredients with display names; buildable recipes marked with hologram class). Args: item (substring filter on product names, e.g. 'conveyor'), limit (default 40). Non-buildable recipes report seconds per batch, producers and their base power, alternate status, and unlock state.","inputSchema":{"type":"object","properties":{"item":{"type":"string"},"limit":{"type":"integer"}}}},
	{"name":"teleport_player","description":"Teleport the player to x,y,z in meters. Optional yaw and pitch in degrees set where the pioneer looks on arrival.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number","minimum":-360,"maximum":360},"pitch":{"type":"number","minimum":-89,"maximum":89}},"required":["x","y","z"]}},
	{"name":"lightweight_convert","description":"Convert lightweight instanced buildables (foundations!) into real actors within radius of a point.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["x","y","z"]}},
	{"name":"lightweight_list","description":"List lightweight instanced buildables (foundations/walls) near x,y within radius_m: class, index, position.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["x","y"]}},
	{"name":"lightweight_remove","description":"[CHEAT] Remove lightweight instanced buildables near x,y within radius_m (cleanup).","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["x","y"]},"_meta":{"satisfactory-mcp/cheat":true}},
	{"name":"spawn_buildable","description":"[CHEAT] Spawn a buildable class directly (for special classes with no build recipe, e.g. Build_Hub_C). Args: query (exact class name preferred), x,y,z (meters), yaw (deg).","inputSchema":{"type":"object","properties":{"query":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"}},"required":["query"]},"_meta":{"satisfactory-mcp/cheat":true}},
	{"name":"move_buildable","description":"[CHEAT] Move the nearest buildable whose class contains 'name' (from near_x/y/z within radius_m) to x,y,z. Useful for relocating stasis-parked buildables. Args: name, near_x,near_y,near_z, radius_m, x,y,z.","inputSchema":{"type":"object","properties":{"name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["name","x","y","z"]},"_meta":{"satisfactory-mcp/cheat":true}},
)json";
	static const TCHAR* ToolsJsonA2 = LR"json(
	{"name":"set_phase","description":"[CHEAT] Set the game phase (legit advanced game rule, unlocks research trees up to that phase). Args: index (0-based phase number).","inputSchema":{"type":"object","properties":{"index":{"type":"integer"}},"required":["index"]},"_meta":{"satisfactory-mcp/cheat":true}},
	{"name":"give_item","description":"[CHEAT] Give items to the player inventory (or nearest storage at storage_x/y/z). Args: item (display name like 'Steel Ingot' or class), count (default 1, max 10000), optional storage_x/storage_y/storage_z.","inputSchema":{"type":"object","properties":{"item":{"type":"string"},"count":{"type":"integer"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"}},"required":["item"]},"_meta":{"satisfactory-mcp/cheat":true}},
	{"name":"build","description":"Place an unlocked build recipe through its native hologram at world coordinates in meters. Pay its full hologram cost from the selected wallet. dry_run previews placement and affordability. Supply worker to use its inventory by default; it cannot select the player wallet. exact keeps requested coordinates while preserving native validation. For wall and ceiling mounts, surface is a real ray from the exposed side toward the piece. Set snap_hypertube for a Hypertube Entrance to snap to a nearby free tube end or support. Explicit pitch/roll are supported for beams and cables in exact mode.","inputSchema":{"type":"object","properties":{"query":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"},"snap_hypertube":{"type":"boolean"},"grid":{"type":"number"},"flat_z":{"type":"number"},"dry_run":{"type":"boolean"},"allow_synthetic_node_placement":{"type":"boolean"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32},"exact":{"type":"boolean","description":"Keep requested coordinates after native placement and validation."},"pitch":{"type":"number"},"roll":{"type":"number"},"surface":{"type":"object","properties":{"from":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"to":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"required":["from","to"]},"details":{"type":"boolean","description":"Include native cost, rotation and bounds in dry runs."}},"required":["query","x","y","z"]},"_meta":{"satisfactory-mcp/cheatArguments":{"allow_synthetic_node_placement":{"equals":true,"default":false}}}},
	{"name":"build_belt","description":"Lay a belt or lift through the native hologram. A belt snaps to a free OUTPUT connector near from_* and a free INPUT connector near to_*, game routes the spline (bends, inclines, support poles) and connects both ends itself. For a lift recipe, lift_height_m sets the signed outlet elevation relative to the selected source port (negative drops); otherwise the resolved input port or loose to_z supplies the elevation. With lift_height_m, the target search uses that computed elevation in place of to_z. The game must support the requested height. Lifts report liftHeightM and liftDirection, dry runs include the native transform and limits in liftPreview, and a built loose lift returns its actual outlet for the next build_belt call. A conveyor lift floor hole is a passthrough, not a free factory port. Both ends are resolved before anything is placed or charged: a missing or occupied connector is an error, unless allow_loose_end leaves a free end at to_*. Replies (dry runs too) name the resolved actor, port and coordinates for from and to; a built belt also reports snapped. Args: from_x,from_y,from_z,to_x,to_y,to_z (meters), radius_m (default 6; from_radius_m/to_radius_m override one end), allow_loose_end (bool), query (belt product name, default 'Conveyor Belt Mk1'), mode ('straight' = game orthogonal build mode, only 90-degree corners; 'curve' = free spline mode; both native in-game modes), lift_height_m (optional, lifts only), via ([{x,y,z}] meters, belts only: intermediate anchors clicked before finishing, use with curve for multi-bend runs), max_steps (default 10), dry_run (bool)). Select player, storage or Depot with charge_from. Dry runs list missingMaterials when the wallet cannot afford the native cost. Supply worker to use its inventory by default; it cannot select the player wallet.","inputSchema":{"type":"object","properties":{"from_x":{"type":"number"},"from_y":{"type":"number"},"from_z":{"type":"number"},"to_x":{"type":"number"},"to_y":{"type":"number"},"to_z":{"type":"number"},"radius_m":{"type":"number"},"query":{"type":"string"},"lift_height_m":{"type":"number","description":"Signed lift outlet minus inlet elevation in meters. Negative builds downward."},"mode":{"type":"string","enum":["straight","curve"]},"via":{"type":"array","items":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}}}},"max_steps":{"type":"integer"},"dry_run":{"type":"boolean"},"allow_loose_end":{"type":"boolean","default":false},"from_radius_m":{"type":"number"},"to_radius_m":{"type":"number"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["from_x","from_y","from_z","to_x","to_y","to_z"]}},
	{"name":"build_many","description":"Build items[] in order via native holograms. An aggregate cost check uses the top-level charge_from and storage coordinates before any construction. Supply worker to use its inventory by default; it cannot select the player wallet. Accepts up to 512 pieces.","inputSchema":{"type":"object","properties":{"items":{"type":"array","items":{"type":"object","properties":{"query":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"},"grid":{"type":"number"},"flat_z":{"type":"number"},"dry_run":{"type":"boolean"},"exact":{"type":"boolean","description":"Keep requested coordinates after native placement and validation."},"pitch":{"type":"number"},"roll":{"type":"number"},"surface":{"type":"object","properties":{"from":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"to":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"required":["from","to"]},"details":{"type":"boolean","description":"Include native cost, rotation and bounds in dry runs."}},"required":["query","x","y","z"]},"minItems":1,"maxItems":512},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["items"]},"_meta":{"satisfactory-mcp/cheatArguments":{"items[].allow_synthetic_node_placement":{"equals":true,"default":false}}}},
)json";
	static const TCHAR* ToolsJsonB = LR"json(
	{"name":"wire","description":"Connect two power sockets. Paid modes use the unlocked Power Line recipe. An existing connection is never charged again. Unpaid wiring is the default. Supply worker to use its inventory by default; it cannot select the player wallet.","inputSchema":{"type":"object","properties":{"x1":{"type":"number"},"y1":{"type":"number"},"z1":{"type":"number"},"x2":{"type":"number"},"y2":{"type":"number"},"z2":{"type":"number"},"r1":{"type":"number"},"r2":{"type":"number"},"charge_from":{"type":"string","enum":["none","player","storage","depot","worker"],"default":"none","description":"With a worker name, omission charges the worker. Otherwise omission is free."},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["x1","y1","z1","x2","y2","z2"]},"_meta":{"satisfactory-mcp/cheatArguments":{"charge_from":{"equals":"none","default":"none","defaultWhenPresent":{"worker":"worker"}}}}},
	{"name":"get_machine_status","description":"Factories near a point with power, production, recipe products and connections. Set include_inventory=true to include machine input/output stacks if present.","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"class":{"type":"string"},"limit":{"type":"integer"},"include_inventory":{"type":"boolean"}},"required":["near_x","near_y","near_z"]}},
	{"name":"power_check","description":"Power diagnostics near point (sorted closest first): generators (canStart, capacity MW, activeProduction, hasFuel, fuelAmount) and consumers (actual vs target MW; 0 actual = unpowered or idle). Always returns totalMatched, returned, truncated, per-list counts, and generator byType subtotals (count, fueled, running, capacityMW, producedMW) over ALL matched generators before limit/offset pagination. Args: near_x, near_y, radius_m (default 80), limit (1-200, default 50 per list), offset (default 0).","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"radius_m":{"type":"number","default":80},"limit":{"type":"integer","minimum":1,"maximum":200,"default":50},"offset":{"type":"integer","minimum":0,"default":0}},"required":["near_x","near_y"]}},
	{"name":"dismantle","description":"Dismantle a buildable, reachable starting pod (within 10 m), or crash site wreck debris / opened looted drop pod (within 25 m of worker if given, else pioneer) and send its native refund to player, storage, Depot or worker. apply=false previews the target. Supply worker to use its inventory by default; it cannot select the player wallet.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"name":{"type":"string"},"apply":{"type":"boolean"},"force":{"type":"boolean"},"refund_to":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["x","y","z"]},"_meta":{"satisfactory-mcp/cheatArguments":{"force":{"equals":true,"default":false}}}}
])json";
	static const TCHAR* ToolsJsonRailroad = LR"json(
	,{"name":"list_trains","description":"List all trains on the railroad network: train name, self-driving status, vehicles, current stop, and configured timetable stops with rules and wait durations. Args: limit (default 50).","inputSchema":{"type":"object","properties":{"limit":{"type":"integer"}}}},
	{"name":"set_train_timetable","description":"Configure timetable and self-driving status of a train. Target train by train_name or near locomotive coords. Stops: array of { station_name, near_x/y/z, rule ('once'|'full'), duration (seconds) }. Toggle self_driving (bool).","inputSchema":{"type":"object","properties":{"train_name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"self_driving":{"type":"boolean"},"stops":{"type":"array","items":{"type":"object","properties":{"station_name":{"type":"string"},"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"rule":{"type":"string","enum":["once","full"]},"duration":{"type":"number"}}}}}}},
	{"name":"screenshot","description":"Screenshot of what the player currently sees (game viewport), returned as an image. Brightness auto lifts dark nighttime pixels after capture. Off preserves the original image. The reply reports brightnessApplied. Falls back to rendering the player camera if the viewport can't be captured (e.g. HDR output). Args: show_ui (bool, default false), max_width (px, default 1280), format ('jpeg' default | 'png'), quality (jpeg 10-100, default 75).","inputSchema":{"type":"object","properties":{"brightness":{"type":"string","enum":["auto","off"],"default":"auto"},"show_ui":{"type":"boolean"},"max_width":{"type":"integer"},"format":{"type":"string","enum":["jpeg","png"]},"quality":{"type":"integer"}}}},
	{"name":"capture_view","description":"Render one image from any camera position without moving the player. Brightness auto uses simulated daylight for dark nighttime views. Off preserves original lighting. Day always uses simulated daylight. The reply reports brightnessApplied. mode 'perspective' (default): camera at x,y,z (meters) looking yaw/pitch (deg) with fov; omitted values come from the player camera. mode 'top_down': orthographic map-style view straight down centered on x,y (default: player), covering span_m meters across (default 100), from height_m above z (default 150); result includes metersPerPixel. Only streamed-in areas near the player render in full detail. Args: mode, x,y,z, yaw, pitch, fov, span_m, height_m, width/height (render px, default 1280x720), clear (bool: disable fog/clouds), exposure (EV bias for manual exposure; the game's post-process may override it), auto_levels (bool, default false: stretch brightness after display color conversion), max_width, format, quality.","inputSchema":{"type":"object","properties":{"brightness":{"type":"string","enum":["auto","off","day"],"default":"auto"},"mode":{"type":"string","enum":["perspective","top_down"]},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number"},"pitch":{"type":"number"},"fov":{"type":"number"},"span_m":{"type":"number"},"height_m":{"type":"number"},"width":{"type":"integer"},"height":{"type":"integer"},"clear":{"type":"boolean"},"exposure":{"type":"number"},"auto_levels":{"type":"boolean"},"max_width":{"type":"integer"},"format":{"type":"string","enum":["jpeg","png"]},"quality":{"type":"integer"}}}},
	{"name":"save_game","description":"Save the game now through the game's own save system (host only). Writes to the normal save folder; it shows up in Load Game. Args: name (save file name; default '<session>_mcp', overwritten each time).","inputSchema":{"type":"object","properties":{"name":{"type":"string"}}}},
	{"name":"list_saves","description":"List save files, newest first: saveName, sessionName, savedAt, playHours. Args: session (substring filter), limit (default 20).","inputSchema":{"type":"object","properties":{"session":{"type":"string"},"limit":{"type":"integer"}}}},
	{"name":"load_game","description":"Load a save (from the main menu or in-game). Args: name (exact saveName from list_saves) or session (newest save in that session); neither = newest save overall. Set wait=true to wait until the new world has an active pawn (optional wait_timeout_s, default 120). While loading, world-changing tools fail cleanly with world_transition_in_progress.","inputSchema":{"type":"object","properties":{"name":{"type":"string"},"session":{"type":"string"},"wait":{"type":"boolean","default":false},"wait_timeout_s":{"type":"number","minimum":5,"maximum":300,"default":120}}}},
	{"name":"quit_game","description":"Exit the game cleanly. Args: save_first (bool; saves via save_game first and aborts the quit if saving fails), name (save name when save_first).","inputSchema":{"type":"object","properties":{"save_first":{"type":"boolean"},"name":{"type":"string"}}}},
	{"name":"set_train_self_driving","description":"Enable or disable self-driving for a specific train by name. Args: train_name (string), enabled (bool, default true).","inputSchema":{"type":"object","properties":{"train_name":{"type":"string"},"enabled":{"type":"boolean"}},"required":["train_name"]}}
)json";
	static const TCHAR* ToolsJsonProgression = LR"json(
	,{"name":"new_game","description":"Create a new game session and travel into it (works from the main menu or in-game). Args: session_name (required), starting_location (default 'Grass Fields'; e.g. 'Grass Fields', 'Rocky Desert', 'Northern Forest', 'Dune Desert'), skip_onboarding (bool, default true), creature_hostility ('default'|'passive'|'retaliate'), map_asset (optional full soft object path), wait (bool, default false: wait until the new world has an active pawn), wait_timeout_s (default 120).","inputSchema":{"type":"object","properties":{"session_name":{"type":"string"},"starting_location":{"type":"string"},"skip_onboarding":{"type":"boolean"},"creature_hostility":{"type":"string","enum":["default","passive","retaliate"]},"map_asset":{"type":"string"},"wait":{"type":"boolean","default":false},"wait_timeout_s":{"type":"number","minimum":5,"maximum":300,"default":120}},"required":["session_name"]},"_meta":{"satisfactory-mcp/cheatArguments":{"skip_onboarding":{"equals":true,"default":true}}}},
	{"name":"get_progression","description":"Snapshot of progression: game phase, active/remaining phase costs, HUB status & active milestone, Space Elevator status & input inventory, and MAM status.","inputSchema":{"type":"object","properties":{}}},
	{"name":"list_schematics","description":"List game schematics (HUB milestones, tutorials, MAM, alternates, AWESOME Shop, etc.). Args: type ('all'|'milestone'|'tutorial'|'mam'|'alternate'|'resource_sink'|'hard_drive'|'story'|'customization'|'custom'|'cheat'|'prototype'), tier (int), state ('available'|'purchased'|'locked'|'hidden'), query (substring), include_unlocks (bool), limit (default 100, max 1000).","inputSchema":{"type":"object","properties":{"type":{"type":"string"},"tier":{"type":"integer"},"state":{"type":"string"},"query":{"type":"string"},"include_unlocks":{"type":"boolean"},"limit":{"type":"integer"}}}},
	{"name":"select_milestone","description":"Select a HUB milestone/tutorial schematic as the active schematic. Args: schematic (class name, display name, or substring).","inputSchema":{"type":"object","properties":{"schematic":{"type":"string"}},"required":["schematic"]}},
	{"name":"submit_milestone","description":"Pay off and optionally launch the HUB freighter for a milestone (defaults to the active schematic). Args: schematic (optional), from_player_inventory (bool, default true; false cheats the cost directly), launch (bool, default true). Select player, storage or Depot with charge_from. Supply worker to use its inventory by default; it cannot select the player wallet.","inputSchema":{"type":"object","properties":{"schematic":{"type":"string"},"from_player_inventory":{"type":"boolean"},"launch":{"type":"boolean"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}}},"_meta":{"satisfactory-mcp/cheatArguments":{"from_player_inventory":{"equals":false,"default":true}}}},
	{"name":"unlock_schematic","description":"[CHEAT] Cheat/fast-forward unlock a schematic or all HUB schematics up to a tier. Args: schematic (class/display/substring) and/or tier (int, inclusive).","inputSchema":{"type":"object","properties":{"schematic":{"type":"string"},"tier":{"type":"integer"}}},"_meta":{"satisfactory-mcp/cheat":true}},
	{"name":"get_space_elevator","description":"Read Space Elevator actor state, input ports, input inventory, readiness, upgrade timer, and target phase remaining costs.","inputSchema":{"type":"object","properties":{}}},
	{"name":"submit_space_elevator","description":"Pay remaining phase costs and optionally launch. Set pay_remaining=false to launch using only previously delivered parts. With pay_remaining=true (default), from_player_inventory chooses inventory payment (default) or free payment. launch defaults to true. The optional complete_final flag marks the game completed only after it has reached the terminal game phase. Select player, storage or Depot with charge_from. Supply worker to use its inventory by default; it cannot select the player wallet.","inputSchema":{"type":"object","properties":{"pay_remaining":{"type":"boolean"},"from_player_inventory":{"type":"boolean"},"launch":{"type":"boolean"},"complete_final":{"type":"boolean"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}}},"_meta":{"satisfactory-mcp/cheatArguments":{"from_player_inventory":{"equals":false,"default":true}}}},
	{"name":"get_mam_status","description":"Read MAM activation, all research trees and their nodes (costs, state, afford/initiate flags), completed research, and unclaimed hard drives. Args: tree (optional substring), include_nodes (bool, default true).","inputSchema":{"type":"object","properties":{"tree":{"type":"string"},"include_nodes":{"type":"boolean"}}}},
	{"name":"start_mam_research","description":"Start a MAM research node (or hard drive research) using items from player inventory. Args: schematic (required: class/display/substring), tree (optional tree filter). Select player, storage or Depot with charge_from. Supply worker to use its inventory by default; it cannot select the player wallet.","inputSchema":{"type":"object","properties":{"schematic":{"type":"string"},"tree":{"type":"string"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["schematic"]}},
	{"name":"claim_mam_research","description":"Claim completed MAM research (optionally finishing ongoing research timer immediately). Args: schematic (optional; defaults to first completed or ongoing), finish_now (bool, default false).","inputSchema":{"type":"object","properties":{"schematic":{"type":"string"},"finish_now":{"type":"boolean"}}},"_meta":{"satisfactory-mcp/cheatArguments":{"finish_now":{"equals":true,"default":false}}}},
	{"name":"unlock_mam_tree","description":"[CHEAT] Fast-forward unlock one MAM research tree (or 'all'), optionally unlocking all non-event node schematics inside it. Args: tree (required: name/class substring or 'all'), unlock_all_nodes (bool, default false).","inputSchema":{"type":"object","properties":{"tree":{"type":"string"},"unlock_all_nodes":{"type":"boolean"}},"required":["tree"]},"_meta":{"satisfactory-mcp/cheat":true}}
)json";
	static const TCHAR* ToolsJsonRoute = LR"json(
	,{"name":"list_hard_drives","description":"List unclaimed researched hard drives in the MAM library with each drive's index, hardDriveId, reroll availability, and offered alternate schematics and recipes.","inputSchema":{"type":"object","properties":{}}},
	{"name":"claim_hard_drive","description":"Claim one offered alternate recipe from an unclaimed researched hard drive through the native MAM UI path. Rejects any recipe not offered by that drive. Args: schematic (required: offered schematic or recipe name/class), hard_drive_id or index (optional when only one unclaimed drive offers the schematic).","inputSchema":{"type":"object","properties":{"schematic":{"type":"string"},"hard_drive_id":{"type":"integer"},"index":{"type":"integer","minimum":0}},"required":["schematic"]}},
	{"name":"rescan_hard_drive","description":"Rescan (reroll) an unclaimed researched hard drive through the native MAM UI path. Enforces the vanilla one-rescan-per-drive rule. Args: hard_drive_id or index (0-based).","inputSchema":{"type":"object","properties":{"hard_drive_id":{"type":"integer"},"index":{"type":"integer","minimum":0}},"anyOf":[{"required":["hard_drive_id"]},{"required":["index"]}]}},
	{"name":"creature_hostility","description":"Read or set the game's creature hostility option (FG.PlayerRules.CreatureHostilityMode: 'default', 'passive', or 'retaliate'). Omit mode to read. Writes the user's GameUserSettings, persists across restarts, and applies to every save. Never touches Advanced Game Settings or creative mode, and reports whether Advanced Game Settings is enabled on the save (null if unknown).","inputSchema":{"type":"object","properties":{"mode":{"type":"string","enum":["default","passive","retaliate"]}}}}
)json";
	FString BStr = FString(ToolsJsonB).TrimEnd();
	if (BStr.EndsWith(TEXT("]"))) {
		BStr.LeftChopInline(1);
	}
	static const TCHAR* ToolsJsonFactory = LR"json(
	,{"name":"transfer_machine_item","description":"Move real items between a wallet inventory (charge_from: player, storage or worker) and the nearest factory's input, output, potential, fuel, or storage inventory. to_machine defaults to true. The potential inventory holds both Power Shards and Somersloops in typed slots; the game's slot filter decides what fits (research required), and the reply adds maxClockPercent and maxProductionMultiplier. Returns the number moved and resulting counts. Coordinates are in meters.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"slot":{"type":"string","enum":["input","output","potential","fuel","storage"]},"item":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":10000},"to_machine":{"type":"boolean"},"charge_from":{"type":"string","enum":["player","storage","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["x","y","z","slot","item"]}},
	{"name":"configure_machine","description":"Set standby, clock speed and/or production multiplier on the nearest factory. The game applies pending clock and multiplier changes at production-cycle boundaries. Installed Power Shards and Somersloops determine the upper limits. applied is true (and the call succeeds) only when the machine reads the settings back; the reply includes activeRecipe and clock.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"standby":{"type":"boolean"},"clock_percent":{"type":"number"},"production_multiplier":{"type":"number"}},"required":["x","y","z"]}},
	{"name":"get_belt_status","description":"Read-only belt or lift check at a point (or up to 8 points): connected source and destination actors and ports, length, tier, items in flight by type, and state from two samples sample_s apart (empty, moving, stalled = items not moving, unconnected_outlet).","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"points":{"type":"array","minItems":1,"maxItems":8,"items":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"radius_m":{"type":"number","default":3},"sample_s":{"type":"number","minimum":0.1,"maximum":2,"default":0.5}},"oneOf":[{"required":["x","y","z"]},{"required":["points"]}]}},
	{"name":"configure_smart_splitter","description":"Set the sort rules of the nearest Smart or Programmable Splitter. outputs has three entries, one per output index; each is an item name or list (Programmable only), or any, none, overflow, any_undefined. Free, like in game. The reply reads the rules back and lists each output's port and what it feeds.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number","default":3},"outputs":{"type":"array","minItems":3,"maxItems":3,"items":{"oneOf":[{"type":"string"},{"type":"array","items":{"type":"string"}}]}}},"required":["x","y","z","outputs"]}},
	{"name":"configure_drone_port","description":"Pair the nearest drone port with the drone port near pair_*, like the in-game destination picker, and read the pairing back. Drone ports have no native item filter.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"pair_x":{"type":"number"},"pair_y":{"type":"number"},"pair_z":{"type":"number"},"radius_m":{"type":"number","default":5}},"required":["x","y","z","pair_x","pair_y","pair_z"]}}
	)json";
	static const TCHAR* ToolsJsonPipes = LR"json(
	,{"name":"get_pipe_status","description":"Read pipe connectors, fluid contents, flow per minute and head lift for nearby buildables. Coordinates and radius are in meters.","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"radius_m":{"type":"number"},"limit":{"type":"integer"}},"required":["near_x","near_y","near_z"]}},
	{"name":"build_pipe","description":"Build a paid fluid pipeline (default) or Hypertube between existing sockets. For a Hypertube, set kind to hypertube and optionally pass from_actor and to_actor to identify the endpoint buildables by actor name. For fluid pipelines, the source must be an output or bidirectional port, and the destination an input or bidirectional port. Coordinates and search radius are in meters. For fluid pipelines, query defaults to Pipeline Mk.1. Select player, storage or Depot with charge_from. Supply worker to use its inventory by default; it cannot select the player wallet.","inputSchema":{"type":"object","properties":{"kind":{"type":"string","enum":["fluid","hypertube"],"default":"fluid"},"from_actor":{"type":"string","minLength":1},"to_actor":{"type":"string","minLength":1},"from_x":{"type":"number"},"from_y":{"type":"number"},"from_z":{"type":"number"},"to_x":{"type":"number"},"to_y":{"type":"number"},"to_z":{"type":"number"},"radius_m":{"type":"number"},"query":{"type":"string"},"dry_run":{"type":"boolean"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["from_x","from_y","from_z","to_x","to_y","to_z"]}},
	{"name":"get_water_sites","description":"Find sample surface coordinates within nearby extractable water volumes. A Water Extractor still needs enough depth at its placement point.","inputSchema":{"type":"object","properties":{"near_x":{"type":"number"},"near_y":{"type":"number"},"near_z":{"type":"number"},"limit":{"type":"integer"}},"required":["near_x","near_y","near_z"]}},
	{"name":"reset_power_fuse","description":"Reset the fuse on the circuit at the nearest power connector. Coordinates and search radius are in meters.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["x","y","z"]}}
	)json";
	static const TCHAR* ToolsJsonCommerce = LR"json(
	,{"name":"get_sink_status","description":"Read AWESOME Sink point balances, the next coupon threshold, and available coupons.","inputSchema":{"type":"object","properties":{}}},
	{"name":"claim_sink_coupons","description":"Print coupons at the AWESOME Sink near x,y,z and collect them into the player inventory. Coupons that cannot fit stay in the sink. Supply worker to receive the items there.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"count":{"type":"integer","minimum":1,"maximum":10000},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["x","y","z"]}},
	{"name":"buy_sink_schematic","description":"Buy an exact schematic class or display name at the nearby AWESOME Shop using coupons in the selected wallet. Optional count (1-100, default 1) buys multiple repeatable part bundles in one call. Refuses without spending coupons if the 30-slot shop inventory cannot fit the purchase. Item rewards land in shopInventory; move them with transfer_items from slot shop. Select player, storage, Depot or worker with charge_from.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"schematic":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":100,"default":1},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["x","y","z","schematic"]}},
	{"name":"get_depot_status","description":"Read the global Dimensional Depot contents, uploader count, upload time and stack limit.","inputSchema":{"type":"object","properties":{}}},
	{"name":"withdraw_depot","description":"Withdraw items from the Dimensional Depot to the player inventory. Returns the quantity that fit and the resulting depot and inventory counts. Supply worker to receive the items there.","inputSchema":{"type":"object","properties":{"item":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":10000},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["item"]}}
	)json";
	static const TCHAR* ToolsJsonManual = LR"json(
	,{"name":"construct_test","description":"[CHEAT] Diagnose construction by bypassing placement and cost.","_meta":{"satisfactory-mcp/cheat":true},"inputSchema":{"type":"object","properties":{"query":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["query","x","y","z"]}},
	{"name":"hand_mine","description":"Start, check or cancel a timed job mining a nearby resource node or deposit into the pioneer inventory. Coordinates in meters. With worker, measure reach from that body and use its inventory. Use until.count for extracted items or until.inventory for a total instead of cycles.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"cycles":{"type":"integer","minimum":1,"maximum":1000,"default":1},"action":{"type":"string","enum":["start","status","cancel"],"default":"start"},"worker":{"type":"string","minLength":1,"maxLength":32},"until":{"type":"object","properties":{"count":{"type":"integer","minimum":1,"maximum":10000},"inventory":{"type":"integer","minimum":1,"maximum":10000}},"oneOf":[{"required":["count"]},{"required":["inventory"]}]}}}},
	{"name":"hand_craft","description":"Start, check or cancel a timed job crafting an unlocked recipe at a reachable Crafting Bench or Equipment Workshop. With worker, measure reach from that body and use its inventory.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"cycles":{"type":"integer","minimum":1,"maximum":1000,"default":1},"action":{"type":"string","enum":["start","status","cancel"],"default":"start"},"recipe":{"type":"string"},"worker":{"type":"string","minLength":1,"maxLength":32}}}},
	{"name":"gather","description":"Collect a nearby pickup, harvest hand-pickable foliage, open and collect crash-site loot (paying item costs from worker/storage/player/depot wallet through the native pod path), or dismantle crash-site wreck debris (crash_debris). survey shows nearby target coordinates including crash sites and debris. Supply worker to use its inventory by default; it cannot select the player wallet. Timed worker pickups also accept status and cancel.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"kind":{"type":"string","enum":["pickup","foliage","crash_site","crash_debris","survey"],"default":"pickup"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32},"action":{"type":"string","enum":["start","status","cancel"],"default":"start"}}}},
	{"name":"initialize_starting_inventory","description":"[CHEAT] Grant the fixed starter kit in a world crate once per save.","inputSchema":{"type":"object","properties":{}},"_meta":{"satisfactory-mcp/cheat":true}},
	{"name":"transfer_items","description":"Move actual item stacks between worker inventories, storage, a world crate, the AWESOME Shop's purchased items (from slot shop) and factory slots.","inputSchema":{"type":"object","properties":{"from":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"slot":{"type":"string","enum":["storage","crate","worker","output","shop"]},"radius_m":{"type":"number","default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["slot"],"if":{"properties":{"slot":{"const":"worker"}}},"then":{"required":["worker"]},"else":{"required":["x","y","z"]}},"to":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"slot":{"type":"string","enum":["storage","worker","input","fuel"]},"radius_m":{"type":"number","default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["slot"],"if":{"properties":{"slot":{"const":"worker"}}},"then":{"required":["worker"]},"else":{"required":["x","y","z"]}},"item":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":10000,"default":1}},"required":["from","to","item"]}},
	{"name":"spawn_worker","description":"Spawn a named, empty pioneer stand-in in this save. Capacity starts at five and grows by two per unlocked Project Assembly phase. Supply all three coordinates in meters for explicit placement or omit all to spawn nearby. Icon defaults to person. Valid icons: person, mining, build, logistics, gather, power, scout.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":32},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"icon":{"type":"string","enum":["person","mining","build","logistics","gather","power","scout"]}},"required":["name"]}},
	{"name":"list_workers","description":"List worker positions, tasks, labels, marker icons, colors, visibility and inventories. Reports the current zero-based Project Assembly phase, current worker limit and next phase limit.","inputSchema":{"type":"object","properties":{},"required":[]}},
	{"name":"despawn_worker","description":"Remove an idle worker after moving its entire inventory to a storage container.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":32},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3}},"required":["name","storage_x","storage_y","storage_z"]}},
	{"name":"worker_move","description":"Start, check or cancel a worker movement job. Walk follows a straight ground-traced path; jump relocates instantly. Coordinates in meters.","inputSchema":{"type":"object","properties":{"worker":{"type":"string","minLength":1,"maxLength":32},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"mode":{"type":"string","enum":["walk","jump"],"default":"walk"},"action":{"type":"string","enum":["start","status","cancel"],"default":"start"}},"required":["worker"]}},
	{"name":"set_worker_status","description":"Set the idle overhead status, marker icon, or both. Valid icons: person, mining, build, logistics, gather, power, scout. Active jobs show their task until they end.","inputSchema":{"type":"object","properties":{"worker":{"type":"string","minLength":1,"maxLength":32},"text":{"type":"string","maxLength":80},"icon":{"type":"string","enum":["person","mining","build","logistics","gather","power","scout"]}},"required":["worker"],"anyOf":[{"required":["text"]},{"required":["icon"]}]}},
	{"name":"teleport_player_to_worker","description":"Teleport the human pioneer to a safe ground spot at least 3 m from a live worker (or beside the HUB when name is HUB), facing the target. Uses the same code path as the in-game J worker teleport menu. Never moves or alters workers.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":32,"description":"Worker name (case-insensitive) or HUB."}},"required":["name"]}},
	{"name":"open_worker_menu","description":"Open, refresh, or close the in-game J worker teleport overlay menu and return the current destination entries.","inputSchema":{"type":"object","properties":{"open":{"type":"boolean","default":true,"description":"True to open or refresh the menu; false to close it."}},"required":[]}}
)json";
	static const TCHAR* ToolsJsonForeman = LR"json(,
	{"name":"worker_queue","description":"Append or replace save-persistent worker jobs. A failed job pauses with its reason. Append an empty jobs array to retry, or replace it to clear the queue. Repeat is the total number of passes; forever is allowed.","inputSchema":{"type":"object","properties":{"worker":{"type":"string"},"jobs":{"type":"array","maxItems":128,"items":{"oneOf":[{"type":"object","properties":{"type":{"const":"move"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"mode":{"type":"string","enum":["walk","jump"]}},"required":["type","x","y","z"]},{"type":"object","properties":{"type":{"const":"mine"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"until":{"type":"object","properties":{"count":{"type":"integer","minimum":1,"maximum":10000},"inventory":{"type":"integer","minimum":1,"maximum":10000}},"oneOf":[{"required":["count"]},{"required":["inventory"]}]}},"required":["type","x","y","z","until"]},{"type":"object","properties":{"type":{"const":"craft"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"recipe":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":1000}},"required":["type","x","y","z","recipe","count"]},{"type":"object","properties":{"type":{"const":"gather"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"kinds":{"type":"array","items":{"type":"string","enum":["pickup","foliage","chainsaw","crash_site","crash_debris"]}}},"required":["type","x","y","z"]},{"type":"object","properties":{"type":{"const":"deposit"},"endpoint":{"type":"object","properties":{"slot":{"type":"string","enum":["worker","storage","crate","output","input","fuel"]},"worker":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["slot"]},"item":{"type":"string"},"count":{"oneOf":[{"type":"integer","minimum":1,"maximum":10000},{"const":"all"}]}},"required":["type","endpoint","item","count"]},{"type":"object","properties":{"type":{"const":"withdraw"},"endpoint":{"type":"object","properties":{"slot":{"type":"string","enum":["worker","storage","crate","output","input","fuel"]},"worker":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"}},"required":["slot"]},"item":{"type":"string"},"count":{"oneOf":[{"type":"integer","minimum":1,"maximum":10000},{"const":"all"}]}},"required":["type","endpoint","item","count"]},{"type":"object","properties":{"type":{"const":"refuel"},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"item":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":5000},"charge_from":{"type":"string","enum":["player","worker","storage","depot"]},"worker":{"type":"string"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number"}},"required":["type","x","y","z"]},{"type":"object","properties":{"type":{"const":"wait"},"seconds":{"type":"number","minimum":0,"maximum":86400}},"required":["type","seconds"]}]}},"mode":{"type":"string","enum":["append","replace"],"default":"append"},"repeat":{"oneOf":[{"type":"integer","minimum":1,"maximum":10000},{"const":"forever"}]}},"required":["worker","jobs"]}},
	{"name":"gather_area","description":"Run a timed sweep of reachable world targets within the requested radius. Default kinds are pickup and foliage; include chainsaw for a named worker with a crafted Chainsaw and one Solid Biofuel per cut. Include crash_site and/or crash_debris for drop pods and wreck debris. Worker is optional. Poll or cancel with action and the same worker.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"kinds":{"type":"array","items":{"type":"string","enum":["pickup","foliage","crash_site","crash_debris"]}},"action":{"type":"string","enum":["start","status","cancel"],"default":"start"},"charge_from":{"type":"string","enum":["player","worker","storage","depot"]},"worker":{"type":"string"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number"}},"required":[]}},
	{"name":"refuel_generators","description":"Top up compatible generator item inventories from a paid wallet near x,y,z. count is the desired units per generator, default 100. radius_m defaults to 3.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number"},"item":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":5000},"charge_from":{"type":"string","enum":["player","worker","storage","depot"]},"worker":{"type":"string"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number"}},"required":["x","y","z"]}},
	{"name":"build_row","description":"Pay for an evenly spaced row, then set an optional recipe and link adjacent conveyor ports or a local power-pole row. An aggregate check reserves link materials first; only successfully built parts are charged.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"query":{"type":"string"},"count":{"type":"integer","minimum":1,"maximum":32},"spacing_m":{"type":"number"},"direction_deg":{"type":"number"},"yaw":{"type":"number"},"recipe":{"type":"string"},"belt":{"type":"string"},"power":{"type":"boolean"},"power_offset_m":{"type":"number"},"charge_from":{"type":"string","enum":["player","worker","storage","depot"]},"worker":{"type":"string"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number"}},"required":["query","x","y","z","count","spacing_m"]}},
	{"name":"factory_overview","description":"Read grouped production, power circuits (with circuit-wide powerStorage: units, storedMWh, capacityMWh, netChargeMW where + is charging and - is discharging, percentFull; omitted when a circuit has no storage), generator fuel, storage totals and progression in one call. Optional near and radius_m filter factory data; progression and per-circuit powerStorage stay circuit-wide/global.","inputSchema":{"type":"object","properties":{"near":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"radius_m":{"type":"number"}},"required":[]}}
)json";
	static const TCHAR* ToolsJsonBlueprints = LR"json(,
	{"name":"blueprint_capture","description":"Read-only capture of existing buildables (machines, splitters, mergers, poles, storages, belts, lifts, pipes, wires, and optional foundations) into a named blueprint saved under Saved/SatisfactoryMCP/Blueprints. Specify anchor+radius_m or ids[]. Records class, recipe, clock, shards, somersloops, smart-splitter rules, relative transform, and piece-to-piece connections; marks uncapturable or external links. Errors instead of truncating if selection exceeds 256 pieces or 512 links.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":64},"anchor":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number","minimum":1,"maximum":200,"default":30},"ids":{"type":"array","minItems":1,"maxItems":512,"items":{"type":"string"}},"include_foundations":{"type":"boolean","default":false},"overwrite":{"type":"boolean","default":true}},"required":["name"]}},
	{"name":"blueprint_list","description":"List saved blueprints from Saved/SatisfactoryMCP/Blueprints with piece, belt, pipe, and wire counts.","inputSchema":{"type":"object","properties":{"limit":{"type":"integer","minimum":1,"maximum":500,"default":100}}}},
	{"name":"blueprint_get","description":"Read a saved blueprint JSON by name from Saved/SatisfactoryMCP/Blueprints.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":64}},"required":["name"]}},
	{"name":"blueprint_preview","description":"Dry-run a saved blueprint (by name) or inline blueprint JSON at anchor x,y,z, yaw (multiple of 90 deg), and optional repeat {count, step} (up to 32 copies / 1024 total pieces). Reports per-piece ground height, floor type, full foundation footprint coverage, overlap, connection snap feasibility, unlock requirements (including FICSIT Blueprints), and total cost vs chosen wallet. Changes nothing.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":64},"blueprint":{"type":"object"},"anchor":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number","default":0},"repeat":{"type":"object","properties":{"count":{"type":"integer","minimum":1,"maximum":32,"default":1},"step":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y"]},"step_x":{"type":"number"},"step_y":{"type":"number"},"step_z":{"type":"number"}}},"flat_z":{"type":"boolean","default":false},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"oneOf":[{"required":["name"]},{"required":["blueprint"]}]}},
	{"name":"blueprint_place","description":"Run blueprint_preview first and, only if all pieces and unlocks (including FICSIT Blueprints) pass, place all copies (up to 32 copies / 1024 total pieces) through normal paid build paths (foundations, machines, splitters, poles, recipes, shards/somersloops, clocks, belts, pipes, wires) and verify counts and connections. On mid-way failure, dismantles what this call placed with normal refunds and reports any leftover.","inputSchema":{"type":"object","properties":{"name":{"type":"string","minLength":1,"maxLength":64},"blueprint":{"type":"object"},"anchor":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"yaw":{"type":"number","default":0},"repeat":{"type":"object","properties":{"count":{"type":"integer","minimum":1,"maximum":32,"default":1},"step":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y"]},"step_x":{"type":"number"},"step_y":{"type":"number"},"step_z":{"type":"number"}}},"flat_z":{"type":"boolean","default":false},"charge_from":{"type":"string","enum":["player","storage","depot","worker"],"default":"player"},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"oneOf":[{"required":["name"]},{"required":["blueprint"]}]}}
)json";
	static const TCHAR* ToolsJsonCamera = LR"json(,
	{"name":"set_spectator_camera","description":"Take the local viewport after the configured idle interval (default 120 seconds). Coordinates are in meters and rotation in degrees. Give a look_at point or explicit rotation. Eases from the current view in 3 seconds by default. Local input instantly restores the pioneer view. Retry explicitly after a refusal or yield. Optional hide_hud hides the game HUD and protect_player makes the pioneer undamageable; both last only while this shot holds the viewport. owner is a free label returned by get_camera_state.","inputSchema":{"type":"object","$defs":{"point":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"properties":{"pos":{"$ref":"#/$defs/point"},"look_at":{"$ref":"#/$defs/point"},"rotation":{"type":"object","properties":{"pitch":{"type":"number","minimum":-90,"maximum":90},"yaw":{"type":"number","minimum":-360,"maximum":360},"roll":{"type":"number","minimum":-360,"maximum":360,"default":0}},"required":["pitch","yaw"]},"fov":{"type":"number","minimum":20,"maximum":120},"lerp_s":{"type":"number","minimum":0,"maximum":60,"default":3},"hide_hud":{"type":"boolean","default":false},"protect_player":{"type":"boolean","default":false},"owner":{"type":"string","maxLength":32}},"required":["pos"],"oneOf":[{"required":["look_at"]},{"required":["rotation"]}]},"_meta":{"satisfactory-mcp/cheatArguments":{"protect_player":{"equals":true,"default":false}}}},
	{"name":"follow_camera","description":"Follow a saved worker name or an exact loaded actor name or path in the local viewport. Offset is world-space meters relative to the actor, default (-8,-6,4). Eases in and smooths pursuit. Same idle and local-input rules as set_spectator_camera. Releases when the target disappears.","inputSchema":{"type":"object","properties":{"target":{"type":"string","minLength":1},"offset":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"fov":{"type":"number","minimum":20,"maximum":120},"lerp_s":{"type":"number","minimum":0,"maximum":60,"default":3},"hide_hud":{"type":"boolean","default":false},"protect_player":{"type":"boolean","default":false},"owner":{"type":"string","maxLength":32}},"required":["target"]},"_meta":{"satisfactory-mcp/cheatArguments":{"protect_player":{"equals":true,"default":false}}}},
	{"name":"orbit_camera","description":"Circle a point in the local viewport until released, always looking at it. center is in meters; height_m is the camera height above the center (default half the radius). deg_per_s defaults to 4 and may be negative. Without start_deg the orbit continues from the camera's current bearing, so repeated calls never jump. Same idle, local-input, hide_hud, protect_player and owner rules as set_spectator_camera.","inputSchema":{"type":"object","properties":{"center":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"radius_m":{"type":"number","minimum":2,"maximum":2000},"height_m":{"type":"number","minimum":-2000,"maximum":2000},"deg_per_s":{"type":"number","minimum":-45,"maximum":45,"default":4},"start_deg":{"type":"number","minimum":-360,"maximum":360},"fov":{"type":"number","minimum":20,"maximum":120},"lerp_s":{"type":"number","minimum":0,"maximum":60,"default":3},"hide_hud":{"type":"boolean","default":false},"protect_player":{"type":"boolean","default":false},"owner":{"type":"string","maxLength":32}},"required":["center","radius_m"]},"_meta":{"satisfactory-mcp/cheatArguments":{"protect_player":{"equals":true,"default":false}}}},
	{"name":"release_camera","description":"Immediately restore the pioneer viewport if the mod owns the camera. Safe to repeat.","inputSchema":{"type":"object","properties":{}}},
	{"name":"get_camera_state","description":"Report viewport camera activity, pose, input yield, and idle time or availability.","inputSchema":{"type":"object","properties":{}}}
)json";
	static const TCHAR* ToolsJsonArchitecture = LR"json(,
	{"name":"dismantle_box","description":"Preview or dismantle up to 512 real and lightweight buildables by pivot inside an inclusive box. class_filter is a case-insensitive class substring. apply defaults to false. The native refund goes to refund_to, with per-piece results.","inputSchema":{"type":"object","properties":{"box":{"type":"object","properties":{"min":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"max":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"required":["min","max"]},"class_filter":{"type":"string"},"apply":{"type":"boolean","default":false},"refund_to":{"type":"string","enum":["player","storage","depot","worker"]},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"required":["box","class_filter"]}},
	{"name":"list_customizations","description":"Find native swatch, pattern, material and finish descriptors, exact recipe IDs, unlock state and costs.","inputSchema":{"type":"object","properties":{"filter":{"type":"string"},"category":{"type":"string","enum":["swatch","pattern","material","finish"]}}}},
	{"name":"customize_buildables","description":"Apply native cosmetic recipes to one pivot, targets[], or a box. Use exact descriptor or recipe from list_customizations. Native unlocks and costs apply. apply:false previews. Pattern 'none' removes it. Material supports quotes only (apply:false); use the unlocked variant recipe to build it. primary/secondary choose custom swatch if one is omitted.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number","exclusiveMinimum":0,"maximum":2,"default":0.35},"box":{"type":"object","properties":{"min":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"max":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"required":["min","max"]},"class_filter":{"type":"string"},"targets":{"type":"array","minItems":1,"maxItems":512,"items":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"swatch":{"type":"string"},"primary":{"type":"string","pattern":"^#[0-9a-fA-F]{6}$"},"secondary":{"type":"string","pattern":"^#[0-9a-fA-F]{6}$"},"pattern":{"type":"string"},"pattern_rotation":{"type":"integer","enum":[0,90,180,270]},"finish":{"type":"string"},"material":{"type":"string"},"apply":{"type":"boolean"},"charge_from":{"type":"string","enum":["player","storage","depot","worker"]},"storage_x":{"type":"number"},"storage_y":{"type":"number"},"storage_z":{"type":"number"},"storage_radius_m":{"type":"number","exclusiveMinimum":0,"default":3},"worker":{"type":"string","minLength":1,"maxLength":32}},"oneOf":[{"required":["x","y","z"]},{"required":["targets"]},{"required":["box"]}]}},
	{"name":"set_factory_swatch","description":"Read or set a factory-wide swatch definition by native slot ID. Colors use sRGB #RRGGBB. Paint finishes must be unlocked.","inputSchema":{"type":"object","properties":{"slot":{"type":"integer","minimum":0,"maximum":254},"primary":{"type":"string","pattern":"^#[0-9a-fA-F]{6}$"},"secondary":{"type":"string","pattern":"^#[0-9a-fA-F]{6}$"},"finish":{"type":"string"}},"required":["slot"]}},
	{"name":"configure_sign","description":"Read or update a sign at its pivot. Text can be a string or native element-name map. Use native layout index and icon IDs. Omit edits to read current data and valid layout names.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number","exclusiveMinimum":0,"maximum":2,"default":0.35},"text":{"oneOf":[{"type":"string","maxLength":256},{"type":"object","additionalProperties":{"type":"string","maxLength":256}}]},"icons":{"type":"object","additionalProperties":{"type":"integer","minimum":-1}},"icon_search":{"type":"string","description":"Find local icon IDs by display name."},"layout":{"type":"integer","minimum":0},"foreground":{"type":"string","pattern":"^#[0-9a-fA-F]{6}$"},"background":{"type":"string","pattern":"^#[0-9a-fA-F]{6}$"},"auxiliary":{"type":"string","pattern":"^#[0-9a-fA-F]{6}$"},"emissive":{"type":"number","minimum":0,"maximum":5},"glossiness":{"type":"number","minimum":0,"maximum":5},"apply":{"type":"boolean"}},"required":["x","y","z"]}},
	{"name":"configure_light","description":"Read or update a light or a native light control panel (panel:true). night_only switches from always on to night-only. Connect a panel and its light circuit with the paid wire tool using powerPorts from this reply.","inputSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"},"radius_m":{"type":"number","exclusiveMinimum":0,"maximum":2,"default":0.35},"panel":{"type":"boolean"},"color_slot":{"type":"integer","minimum":0},"intensity":{"type":"number","minimum":0,"maximum":1},"enabled":{"type":"boolean"},"night_only":{"type":"boolean"},"apply":{"type":"boolean"}},"required":["x","y","z"]}}
)json";
	return FString(ToolsJsonA) + FString(ToolsJsonA2) + BStr + FString(ToolsJsonRailroad)
		+ FString(ToolsJsonProgression) + FString(ToolsJsonRoute) + FString(ToolsJsonFactory) + FString(ToolsJsonPipes) + FString(ToolsJsonCommerce) + FString(ToolsJsonManual) + FString(ToolsJsonForeman) + FString(ToolsJsonBlueprints) + FString(ToolsJsonCamera) + FString(ToolsJsonArchitecture) + TEXT("]");
}

FMcpToolResult FMcpTools::Call(const FString& ToolName, const FString& ParamsJson, bool bFromWorkerQueue)
{
	const TSharedPtr<FJsonObject> Args = ParseArgs(ParamsJson);

	// Reject world-touching calls cleanly while load_game / new_game or map teardown is in flight,
	// and count in-flight world-touching calls so load_game / new_game wait or refuse while they run.
	const bool bIsNonWorldTool = (ToolName == TEXT("get_game_info")
		|| ToolName == TEXT("blueprint_list") || ToolName == TEXT("blueprint_get"));
	const bool bIsTransitionTool = (ToolName == TEXT("load_game") || ToolName == TEXT("new_game"));
	const FTCHARToUTF8 ToolUtf8(*ToolName);
	const bool bIsRecoveryTool = McpRouteHelpers::IsTransitionRecoveryTool(ToolUtf8.Get());

	FInFlightWorldCallGuard InFlightGuard;
	if (!bFromWorkerQueue && !bIsNonWorldTool)
	{
		if (bIsTransitionTool)
		{
			// Expire any stale flags (>120 s) so load_game/new_game can recover after a wedged load.
			ExpireStaleTransitionFlags();
			if (!GTransitionTimedOut.load() && CheckWorldTransitionInProgress())
			{
				return {true, TEXT("{\"error\":\"world_transition_in_progress\",\"message\":\"a world load or new_game transition is in progress; poll get_game_info until worldTransitionInProgress is false and hasPawn is true\"}")};
			}
		}
		else
		{
			// Atomically verify no transition is active/draining before incrementing GInFlightWorldCalls.
			for (int32 Attempt = 0; Attempt < 2; ++Attempt)
			{
				bool bNeedPostLoadCheck = false;
				{
					FScopeLock Lock(&GTransitionGateMutex);
					ExpireStaleTransitionFlags();
					const bool bAllowRecoveryNow = bIsRecoveryTool && GTransitionTimedOut.load();
					if (!bAllowRecoveryNow && (GTransitionDraining.load() || GMapLoading.load() || GWorldTearingDown.load()))
					{
						return {true, TEXT("{\"error\":\"world_transition_in_progress\",\"message\":\"a world load or new_game transition is in progress; poll get_game_info until worldTransitionInProgress is false and hasPawn is true\"}")};
					}
					if (!bAllowRecoveryNow && GTransitionActive.load())
					{
						if (GPostLoadMapCount.load() <= GTransitionStartPostLoadCount.load())
						{
							return {true, TEXT("{\"error\":\"world_transition_in_progress\",\"message\":\"a world load or new_game transition is in progress; poll get_game_info until worldTransitionInProgress is false and hasPawn is true\"}")};
						}
						bNeedPostLoadCheck = true;
					}
					else
					{
						GInFlightWorldCalls.fetch_add(1);
						InFlightGuard.bActive = true;
						break;
					}
				}
				if (bNeedPostLoadCheck)
				{
					if (CheckWorldTransitionInProgress())
					{
						return {true, TEXT("{\"error\":\"world_transition_in_progress\",\"message\":\"a world load or new_game transition is in progress; poll get_game_info until worldTransitionInProgress is false and hasPawn is true\"}")};
					}
				}
			}
			if (!InFlightGuard.bActive)
			{
				return {true, TEXT("{\"error\":\"world_transition_in_progress\",\"message\":\"a world load or new_game transition is in progress; poll get_game_info until worldTransitionInProgress is false and hasPawn is true\"}")};
			}
		}
	}

	if (Args->HasField(TEXT("worker")))
	{
		const TCHAR* WorkerTools[] = {
			TEXT("spawn_worker"), TEXT("worker_move"), TEXT("set_worker_status"),
			TEXT("hand_mine"), TEXT("hand_craft"), TEXT("gather"), TEXT("build"), TEXT("build_many"),
			TEXT("build_belt"), TEXT("build_pipe"), TEXT("wire"), TEXT("dismantle"), TEXT("submit_milestone"),
			TEXT("submit_space_elevator"), TEXT("start_mam_research"), TEXT("buy_sink_schematic"),
			TEXT("transfer_machine_item"), TEXT("claim_sink_coupons"), TEXT("withdraw_depot"),
			TEXT("worker_queue"), TEXT("gather_area"), TEXT("refuel_generators"), TEXT("build_row"),
			TEXT("blueprint_preview"), TEXT("blueprint_place"), TEXT("customize_buildables"), TEXT("dismantle_box")
		};
		if (!Algo::AnyOf(WorkerTools, [&](const TCHAR* Tool) { return ToolName == Tool; }))
			return {true, TEXT("{\"error\":\"this tool does not accept a worker argument\"}")};
	}

	if (!bFromWorkerQueue && Args->HasField(TEXT("worker"))
		&& (ToolName == TEXT("worker_move") || ToolName == TEXT("hand_mine") || ToolName == TEXT("hand_craft")
			|| ToolName == TEXT("gather") || ToolName == TEXT("gather_area")))
	{
		FString Action = TEXT("start"), Kind, Name;
		Args->TryGetStringField(TEXT("action"), Action);
		Args->TryGetStringField(TEXT("kind"), Kind);
		if (Action != TEXT("status") && Kind != TEXT("survey") && McpInternal::ReadWorkerName(Args, Name))
		{
			bool bOwned = false;
			RunOnGameThread([&]()
			{
				if (auto* Worker = McpInternal::FindWorker(GetGameWorld(), Name)) bOwned = Worker->OwnsQueueJob();
			});
			if (bOwned) return {true, TEXT("{\"error\":\"worker is executing a queued job; change it through worker_queue\"}")};
		}
	}

	if (ToolName == TEXT("blueprint_capture")) return ToolBlueprintCapture(Args);
	if (ToolName == TEXT("blueprint_list")) return ToolBlueprintList(Args);
	if (ToolName == TEXT("blueprint_get")) return ToolBlueprintGet(Args);
	if (ToolName == TEXT("blueprint_preview")) return ToolBlueprintPreview(Args);
	if (ToolName == TEXT("blueprint_place")) return ToolBlueprintPlace(Args);
	if (ToolName == TEXT("worker_queue")) return ToolWorkerQueue(Args);
	if (ToolName == TEXT("gather_area")) return ToolGatherArea(Args);
	if (ToolName == TEXT("refuel_generators")) return ToolRefuelGenerators(Args);
	if (ToolName == TEXT("build_row")) return ToolBuildRow(Args);
	if (ToolName == TEXT("factory_overview")) return ToolFactoryOverview(Args);
	if (ToolName == TEXT("spawn_worker")) return ToolSpawnWorker(Args);
	if (ToolName == TEXT("list_workers")) return ToolListWorkers();
	if (ToolName == TEXT("despawn_worker")) return ToolDespawnWorker(Args);
	if (ToolName == TEXT("worker_move")) return ToolWorkerMove(Args);
	if (ToolName == TEXT("set_worker_status")) return ToolSetWorkerStatus(Args);
	if (ToolName == TEXT("teleport_player_to_worker")) return ToolTeleportPlayerToWorker(Args);
	if (ToolName == TEXT("open_worker_menu")) return ToolOpenWorkerMenu(Args);
	if (ToolName == TEXT("hand_mine")) return ToolHandMine(Args);
	if (ToolName == TEXT("hand_craft")) return ToolHandCraft(Args);
	if (ToolName == TEXT("gather")) return ToolGather(Args);
	if (ToolName == TEXT("initialize_starting_inventory")) return ToolInitializeStartingInventory();
	if (ToolName == TEXT("transfer_items")) return ToolTransferItems(Args);

	if (ToolName == TEXT("get_game_info"))
	{
		ExpireStaleTransitionFlags();
		if (GMapLoading.load() || GWorldTearingDown.load())
		{
			const FString LoadingReply = FString::Printf(
				TEXT("{\"mapName\":\"\",\"worldId\":%u,\"worldTimeSeconds\":0.0,\"gameMode\":\"loading\",\"sessionName\":\"\",\"inMainMenu\":false,\"hasPlayerController\":false,\"hasPawn\":false,\"worldTransitionInProgress\":true,\"startingInventoryUsed\":false,\"advancedGameSettingsEnabled\":null,\"modBuildTime\":\"%s\"}"),
				GLastWorldId.load(), ANSI_TO_TCHAR(__DATE__ " " __TIME__));
			return {false, LoadingReply};
		}
		FString Result;
		if (!RunOnGameThread([&Result]()
			{
				const auto Snap = CaptureTransitionSnapshotOnGameThread();
				if (GTransitionActive.load() && McpRouteHelpers::IsWorldTransitionComplete(Snap))
				{
					GTransitionActive.store(false);
				}
				const bool bTransitioning = GTransitionDraining.load()
					|| McpRouteHelpers::ShouldRejectDuringTransition(CaptureTransitionSnapshotOnGameThread());
				UWorld* World = GetGameWorld();
				Result = (World && IsValid(World) && !World->bIsTearingDown)
					? [World, bTransitioning]()
					{
						const uint32 WorldId = TrackWorldIdOnGameThread(World);
						const AGameModeBase* GM = World->GetAuthGameMode();
						const FString GMName = GM ? GM->GetClass()->GetName() : FString(TEXT("none"));
						const APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
						const bool bPawn = PC && PC->GetPawn();
						const bool bMenu = GMName.Contains(TEXT("Menu"));
						const TOptional<bool> AgsOpt = bMenu ? TOptional<bool>() : McpInternal::GetAdvancedGameSettingsEnabled(World);
						const TCHAR* AgsJson = AgsOpt.IsSet() ? (AgsOpt.GetValue() ? TEXT("true") : TEXT("false")) : TEXT("null");
						const auto* Time = bMenu ? nullptr : AFGTimeOfDaySubsystem::Get(World);
						return FString::Printf(TEXT("{\"mapName\":\"%s\",\"worldId\":%u,\"worldTimeSeconds\":%.1f,\"gameMode\":\"%s\",\"sessionName\":\"%s\",\"inMainMenu\":%s,\"hasPlayerController\":%s,\"hasPawn\":%s,\"worldTransitionInProgress\":%s,\"startingInventoryUsed\":%s,\"advancedGameSettingsEnabled\":%s,\"timeOfDayHours\":%.2f,\"isNight\":%s,\"modBuildTime\":\"%s\"}"),
							*World->GetMapName(), WorldId, World->GetTimeSeconds(), *GMName, *McpJsonEscape(SaveSessionName(GM)),
							bMenu ? TEXT("true") : TEXT("false"),
							PC ? TEXT("true") : TEXT("false"), bPawn ? TEXT("true") : TEXT("false"),
							bTransitioning ? TEXT("true") : TEXT("false"),
							StartingInventoryGranted(World) ? TEXT("true") : TEXT("false"),
							AgsJson, Time ? Time->GetTimeOfDayHours() : 0.0, Time && Time->IsNight() ? TEXT("true") : TEXT("false"),
							ANSI_TO_TCHAR(__DATE__ " " __TIME__));
					}()
					: FString(TEXT("{\"error\":\"no active game world\"}"));
			}))
		{
			return {true, TEXT("{\"error\":\"game thread timeout\"}")};
		}
		return {false, Result};
	}
	if (ToolName == TEXT("get_player_state"))
	{
		return ToolGetPlayerState();
	}
	if (ToolName == TEXT("list_buildables"))
	{
		return ToolListBuildables(Args);
	}
	if (ToolName == TEXT("get_buildables_summary"))
	{
		return ToolBuildablesSummary();
	}
	if (ToolName == TEXT("find_buildables"))
	{
		return ToolFindBuildables(Args);
	}
	if (ToolName == TEXT("get_player_inventory"))
	{
		return ToolPlayerInventory();
	}
	if (ToolName == TEXT("list_storages"))
	{
		return ToolListStorages(Args);
	}
	if (ToolName == TEXT("get_resource_nodes"))
	{
		return ToolResourceNodes(Args);
	}
	if (ToolName == TEXT("list_recipes"))
	{
		return ToolListRecipes(Args);
	}
	if (ToolName == TEXT("set_recipe"))
	{
		return ToolSetRecipe(Args);
	}
	if (ToolName == TEXT("get_ground_z"))
	{
		return ToolGroundZ(Args);
	}
	if (ToolName == TEXT("dismantle_box")) return ToolDismantleBox(Args);
	if (ToolName == TEXT("list_customizations")) return ToolListCustomizations(Args);
	if (ToolName == TEXT("customize_buildables")) return ToolCustomizeBuildables(Args);
	if (ToolName == TEXT("set_factory_swatch")) return ToolSetFactorySwatch(Args);
	if (ToolName == TEXT("configure_sign")) return ToolConfigureSign(Args);
	if (ToolName == TEXT("configure_light")) return ToolConfigureLight(Args);
	if (ToolName == TEXT("build_many"))
		return ToolBuildMany(Args);
	if (ToolName == TEXT("build_belt"))
	{
		return ToolBuildBelt(Args);
	}
	if (ToolName == TEXT("get_belt_status")) return ToolGetBeltStatus(Args);
	if (ToolName == TEXT("configure_smart_splitter")) return ToolConfigureSmartSplitter(Args);
	if (ToolName == TEXT("configure_drone_port")) return ToolConfigureDronePort(Args);
	if (ToolName == TEXT("power_check"))
		return ToolPowerCheck(Args);
	if (ToolName == TEXT("reset_power_fuse"))
		return ToolResetPowerFuse(Args);
	if (ToolName == TEXT("wire"))
		return ToolWire(Args);
	if (ToolName == TEXT("get_machine_status"))
	{
		return ToolMachineStatus(Args);
	}
	if (ToolName == TEXT("transfer_machine_item"))
	{
		return ToolTransferMachineItem(Args);
	}
	if (ToolName == TEXT("configure_machine"))
	{
		return ToolConfigureMachine(Args);
	}
	if (ToolName == TEXT("get_pipe_status"))
	{
		return ToolGetPipeStatus(Args);
	}
	if (ToolName == TEXT("build_pipe"))
	{
		return ToolBuildPipe(Args);
	}
	if (ToolName == TEXT("get_water_sites"))
	{
		return ToolGetWaterSites(Args);
	}
	if (ToolName == TEXT("get_sink_status")) return ToolGetSinkStatus();
	if (ToolName == TEXT("claim_sink_coupons")) return ToolClaimSinkCoupons(Args);
	if (ToolName == TEXT("buy_sink_schematic")) return ToolBuySinkSchematic(Args);
	if (ToolName == TEXT("get_depot_status")) return ToolGetDepotStatus();
	if (ToolName == TEXT("withdraw_depot")) return ToolWithdrawDepot(Args);
	if (ToolName == TEXT("give_item"))
	{
		return ToolGiveItem(Args);
	}
	if (ToolName == TEXT("build"))
	{
		return ToolBuild(Args);
	}
	if (ToolName == TEXT("dismantle"))
	{
		return ToolDismantle(Args);
	}
	if (ToolName == TEXT("teleport_player"))
	{
		return ToolTeleportPlayer(Args);
	}
	if (ToolName == TEXT("lightweight_convert"))
	{
		return ToolLightweightConvert(Args);
	}
	if (ToolName == TEXT("lightweight_list"))
	{
		return ToolLightweightList(Args);
	}
	if (ToolName == TEXT("lightweight_remove"))
	{
		return ToolLightweightRemove(Args);
	}
	if (ToolName == TEXT("construct_test"))
	{
		return ToolConstructTest(Args);
	}
	if (ToolName == TEXT("spawn_buildable"))
	{
		return ToolSpawnBuildable(Args);
	}
	if (ToolName == TEXT("move_buildable"))
	{
		return ToolMoveBuildable(Args);
	}
	if (ToolName == TEXT("set_phase"))
	{
		return ToolSetPhase(Args);
	}
	if (ToolName == TEXT("list_trains"))
	{
		return ToolListTrains(Args);
	}
	if (ToolName == TEXT("set_train_timetable"))
	{
		return ToolSetTrainTimetable(Args);
	}
	if (ToolName == TEXT("set_spectator_camera")) return McpSpectatorCamera::Set(Args);
	if (ToolName == TEXT("follow_camera")) return McpSpectatorCamera::Follow(Args);
	if (ToolName == TEXT("orbit_camera")) return McpSpectatorCamera::Orbit(Args);
	if (ToolName == TEXT("release_camera")) return McpSpectatorCamera::Release();
	if (ToolName == TEXT("get_camera_state")) return McpSpectatorCamera::GetState();
	if (ToolName == TEXT("screenshot"))
	{
		return ToolScreenshot(Args);
	}
	if (ToolName == TEXT("capture_view"))
	{
		return ToolCaptureView(Args);
	}
	if (ToolName == TEXT("save_game"))
	{
		return ToolSaveGame(Args);
	}
	if (ToolName == TEXT("list_saves"))
	{
		return ToolListSaves(Args);
	}
	if (ToolName == TEXT("load_game"))
	{
		return ToolLoadGame(Args);
	}
	if (ToolName == TEXT("quit_game"))
	{
		return ToolQuitGame(Args);
	}
	if (ToolName == TEXT("set_train_self_driving"))
	{
		return ToolSetTrainSelfDriving(Args);
	}
	if (ToolName == TEXT("new_game"))
	{
		return ToolNewGame(Args);
	}
	if (ToolName == TEXT("get_progression"))
	{
		return ToolGetProgression(Args);
	}
	if (ToolName == TEXT("list_schematics"))
	{
		return ToolListSchematics(Args);
	}
	if (ToolName == TEXT("select_milestone"))
	{
		return ToolSelectMilestone(Args);
	}
	if (ToolName == TEXT("submit_milestone"))
	{
		return ToolSubmitMilestone(Args);
	}
	if (ToolName == TEXT("unlock_schematic"))
	{
		return ToolUnlockSchematic(Args);
	}
	if (ToolName == TEXT("get_space_elevator"))
	{
		return ToolGetSpaceElevator(Args);
	}
	if (ToolName == TEXT("submit_space_elevator"))
	{
		return ToolSubmitSpaceElevator(Args);
	}
	if (ToolName == TEXT("get_mam_status"))
	{
		return ToolGetMamStatus(Args);
	}
	if (ToolName == TEXT("start_mam_research"))
	{
		return ToolStartMamResearch(Args);
	}
	if (ToolName == TEXT("claim_mam_research"))
	{
		return ToolClaimMamResearch(Args);
	}
	if (ToolName == TEXT("unlock_mam_tree"))
	{
		return ToolUnlockMamTree(Args);
	}
	if (ToolName == TEXT("list_hard_drives"))
	{
		return ToolListHardDrives(Args);
	}
	if (ToolName == TEXT("claim_hard_drive"))
	{
		return ToolClaimHardDrive(Args);
	}
	if (ToolName == TEXT("rescan_hard_drive"))
	{
		return ToolRescanHardDrive(Args);
	}
	if (ToolName == TEXT("creature_hostility"))
	{
		return ToolCreatureHostility(Args);
	}

	FMcpToolResult Unknown;
	Unknown.bIsError = true;
	Unknown.Text = FString::Printf(TEXT("{\"error\":\"unknown tool: %s\"}"), *ToolName);
	return Unknown;
}

namespace McpInternal
{
	void InitWorldTransitionHooks()
	{
		if (!GPreLoadMapHandle.IsValid())
		{
			GPreLoadMapHandle = FCoreUObjectDelegates::PreLoadMap.AddStatic(&OnPreLoadMapCallback);
		}
		if (!GPostLoadMapHandle.IsValid())
		{
			GPostLoadMapHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddStatic(&OnPostLoadMapCallback);
		}
		if (!GWorldTearDownHandle.IsValid())
		{
			GWorldTearDownHandle = FWorldDelegates::OnWorldBeginTearDown.AddStatic(&OnWorldBeginTearDownCallback);
		}
	}

	void ShutdownWorldTransitionHooks()
	{
		if (GPreLoadMapHandle.IsValid())
		{
			FCoreUObjectDelegates::PreLoadMap.Remove(GPreLoadMapHandle);
			GPreLoadMapHandle.Reset();
		}
		if (GPostLoadMapHandle.IsValid())
		{
			FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(GPostLoadMapHandle);
			GPostLoadMapHandle.Reset();
		}
		if (GWorldTearDownHandle.IsValid())
		{
			FWorldDelegates::OnWorldBeginTearDown.Remove(GWorldTearDownHandle);
			GWorldTearDownHandle.Reset();
		}
		GTransitionActive.store(false);
		GTransitionDraining.store(false);
		GTransitionTimedOut.store(false);
		GMapLoading.store(false);
		GMapLoadingSince.store(0.0);
		GWorldTearingDown.store(false);
		GWorldTearDownSince.store(0.0);
	}

	bool AcquireWorldTransitionSlot(double DrainWaitSec, FString& OutError, int32& OutInFlight)
	{
		OutInFlight = 0;
		{
			FScopeLock Lock(&GTransitionGateMutex);
			ExpireStaleTransitionFlags();
			if (GTransitionDraining.load() || GMapLoading.load() || GWorldTearingDown.load() || GTransitionActive.load())
			{
				OutError = TEXT("world_transition_in_progress");
				return false;
			}
			GTransitionDraining.store(true);
		}
		const double Start = FPlatformTime::Seconds();
		while (GInFlightWorldCalls.load() > 0)
		{
			if (FPlatformTime::Seconds() - Start >= DrainWaitSec)
			{
				OutInFlight = GInFlightWorldCalls.load();
				GTransitionDraining.store(false);
				OutError = TEXT("world_calls_in_flight");
				return false;
			}
			FPlatformProcess::Sleep(0.01f);
		}
		return true;
	}

	void ReleaseWorldTransitionDrain()
	{
		GTransitionDraining.store(false);
	}

	void BeginWorldTransition(UWorld* OldWorld, const FString&)
	{
		if (OldWorld) TrackWorldIdOnGameThread(OldWorld);
		GTransitionStartPostLoadCount.store(GPostLoadMapCount.load());
		GTransitionStartTime.store(FPlatformTime::Seconds());
		GTransitionTimedOut.store(false);
		GTransitionActive.store(true);
	}

	void CancelWorldTransition()
	{
		GTransitionActive.store(false);
		GTransitionDraining.store(false);
	}

	bool IsWorldTransitionInProgress()
	{
		return CheckWorldTransitionInProgress();
	}

	bool WaitForWorldTransition(double TimeoutSec, TSharedRef<FJsonObject>& OutInfo, FString& OutError)
	{
		const double Start = FPlatformTime::Seconds();
		while (FPlatformTime::Seconds() - Start < TimeoutSec)
		{
			if (!CheckWorldTransitionInProgress())
			{
				bool bReady = false;
				::RunOnGameThread([&]()
				{
					UWorld* World = ::GetGameWorld();
					if (!World || !IsValid(World) || World->bIsTearingDown) return;
					const AGameModeBase* GM = World->GetAuthGameMode();
					const FString GMName = GM ? GM->GetClass()->GetName() : FString(TEXT("none"));
					const APlayerController* PC = UGameplayStatics::GetPlayerController(World, 0);
					const bool bPawn = PC && PC->GetPawn();
					const bool bMenu = GMName.Contains(TEXT("Menu"));
					if (!bMenu && bPawn)
					{
						const uint32 WorldId = TrackWorldIdOnGameThread(World);
						OutInfo->SetStringField(TEXT("mapName"), World->GetMapName());
						OutInfo->SetNumberField(TEXT("worldId"), WorldId);
						OutInfo->SetNumberField(TEXT("worldTimeSeconds"), World->GetTimeSeconds());
						OutInfo->SetStringField(TEXT("sessionName"), SaveSessionName(GM));
						OutInfo->SetBoolField(TEXT("inMainMenu"), false);
						OutInfo->SetBoolField(TEXT("hasPawn"), true);
						OutInfo->SetBoolField(TEXT("worldTransitionInProgress"), false);
						const TOptional<bool> AgsOpt = GetAdvancedGameSettingsEnabled(World);
						if (AgsOpt.IsSet()) OutInfo->SetBoolField(TEXT("advancedGameSettingsEnabled"), AgsOpt.GetValue());
						else OutInfo->SetField(TEXT("advancedGameSettingsEnabled"), MakeShared<FJsonValueNull>());
						OutInfo->SetNumberField(TEXT("waitSeconds"), FPlatformTime::Seconds() - Start);
						bReady = true;
					}
				}, 15.f);
				if (bReady) return true;
			}
			FPlatformProcess::Sleep(0.05f);
		}
		OutError = FString::Printf(TEXT("world did not finish loading with an active pawn within %.0fs"), TimeoutSec);
		return false;
	}

	UWorld* GetGameWorld() { return ::GetGameWorld(); }
	bool RunOnGameThread(TFunction<void()> Fn, float TimeoutSec) { return ::RunOnGameThread(MoveTemp(Fn), TimeoutSec); }
	AFGBuildableFactory* FindFactoryNear(UWorld* World, const FVector& At, double RadiusCm) { return ::FindFactoryNear(World, At, RadiusCm); }
	bool ResolveBuildRecipe(const FString& Query, TSubclassOf<UFGRecipe>& Recipe, FString& Product, TArray<FString>& Near)
	{
		return ::ResolveBuildRecipe(Query, Recipe, Product, Near);
	}
	bool FindBuildRecipeForClass(UClass* BuildableClass, TSubclassOf<UFGRecipe>& OutRecipe, FString& OutProduct)
	{
		return ::FindBuildRecipeForClass(BuildableClass, OutRecipe, OutProduct);
	}
	FHitResult MakePointHit(const FVector& Position, AActor* Actor, const FVector& Normal)
	{
		return ::MakePointHit(Position, Actor, Normal);
	}
	FString FinishHoloBuild(AFGHologram* Hologram, UWorld* World, const FString& Label, bool bDryRun, const FWallet& Wallet, TArray<FItemAmount>* OutCost, FBuildOutcome* Outcome)
	{
		return ::CompleteHologram(Hologram, World, Label, bDryRun, Wallet, false, OutCost, Outcome);
	}
	FMcpToolResult BuildPieceInternal(const TSharedPtr<FJsonObject>& Args, FBuildOutcome* OutOutcome, double MaxNodeSnapCm)
	{
		return ::ToolBuild(Args, nullptr, OutOutcome, MaxNodeSnapCm);
	}
	FMcpToolResult BuildBeltInternal(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* OutCost)
	{
		return ::ToolBuildBelt(Args, OutCost, false);
	}
	FMcpToolResult WireInternal(const TSharedPtr<FJsonObject>& Args, TArray<FItemAmount>* OutCost)
	{
		return ::ToolWire(Args, OutCost);
	}
	FMcpToolResult SetRecipeInternal(const TSharedPtr<FJsonObject>& Args)
	{
		return ::ToolSetRecipe(Args);
	}
	bool DismantleActorWithRefund(UWorld* World, AActor* Target, const FWallet& Wallet,
		TArray<FInventoryStack>& OutRefunded, TArray<FInventoryStack>& OutOverflow, FString& OutError)
	{
		return ::DismantleActorCore(World, Target, Wallet, false, OutRefunded, OutOverflow, OutError);
	}
	FString HoloDisqualifierText(AFGHologram* Hologram) { return ::HoloDisqualifierText(Hologram); }

	UObject* ReflectObjectField(UObject* Obj, const TCHAR* Field) { return ::ReflectObjectField(Obj, Field); }

	bool ReflectBoolField(UObject* Obj, const TCHAR* Field, bool DefaultVal)
	{
		if (!IsValid(Obj)) return DefaultVal;
		if (FBoolProperty* P = FindFProperty<FBoolProperty>(Obj->GetClass(), Field))
		{
			return P->GetPropertyValue_InContainer(Obj);
		}
		return DefaultVal;
	}

	int32 ReflectIntField(UObject* Obj, const TCHAR* Field, int32 DefaultVal)
	{
		if (!IsValid(Obj)) return DefaultVal;
		if (FIntProperty* P = FindFProperty<FIntProperty>(Obj->GetClass(), Field))
		{
			return P->GetPropertyValue_InContainer(Obj);
		}
		return DefaultVal;
	}

	float ReflectFloatField(UObject* Obj, const TCHAR* Field, float DefaultVal)
	{
		if (!IsValid(Obj)) return DefaultVal;
		const FFloatProperty* Property = FindFProperty<FFloatProperty>(Obj->GetClass(), Field);
		return Property ? Property->GetPropertyValue_InContainer(Obj) : DefaultVal;
	}

	uint8 ReflectByteField(UObject* Obj, const TCHAR* Field, uint8 DefaultVal)
	{
		if (!IsValid(Obj)) return DefaultVal;
		if (FByteProperty* P = FindFProperty<FByteProperty>(Obj->GetClass(), Field))
		{
			return P->GetPropertyValue_InContainer(Obj);
		}
		if (FEnumProperty* EP = FindFProperty<FEnumProperty>(Obj->GetClass(), Field))
		{
			if (FNumericProperty* UP = EP->GetUnderlyingProperty())
			{
				const void* Addr = EP->ContainerPtrToValuePtr<void>(Obj);
				return static_cast<uint8>(UP->GetUnsignedIntPropertyValue(Addr));
			}
		}
		return DefaultVal;
	}

	FText ReflectTextField(UObject* Obj, const TCHAR* Field)
	{
		if (!IsValid(Obj)) return FText::GetEmpty();
		if (FTextProperty* P = FindFProperty<FTextProperty>(Obj->GetClass(), Field))
		{
			return P->GetPropertyValue_InContainer(Obj);
		}
		return FText::GetEmpty();
	}

	FString ItemName(TSubclassOf<UFGItemDescriptor> Cls) { return ::ItemName(Cls); }
	TSharedPtr<FJsonObject> StackToJson(const FInventoryStack& S) { return ::StackToJson(S); }
	TArray<TSharedPtr<FJsonValue>> StacksToJson(const TArray<FInventoryStack>& Stacks) { return ::StacksToJson(Stacks); }

	TArray<TSharedPtr<FJsonValue>> AmountsToJson(const TArray<FItemAmount>& Amounts)
	{
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (const FItemAmount& A : Amounts)
		{
			TSharedRef<FJsonObject> J = MakeShared<FJsonObject>();
			J->SetStringField(TEXT("item"), ::ItemName(A.ItemClass));
			J->SetStringField(TEXT("class"), A.ItemClass ? A.ItemClass->GetName() : TEXT(""));
			J->SetNumberField(TEXT("count"), A.Amount);
			Arr.Add(MakeShared<FJsonValueObject>(J));
		}
		return Arr;
	}

	FString LowerUnicode(const FString& S) { return ::LowerUnicode(S); }
	FString FinishJson(TSharedRef<FJsonObject> Root) { return ::FinishJson(Root); }
	FString McpJsonEscape(const FString& In) { return ::McpJsonEscape(In); }
	TSharedPtr<FJsonObject> ParseArgs(const FString& ArgsJson) { return ::ParseArgs(ArgsJson); }
	TSubclassOf<UFGItemDescriptor> FindItemDescriptor(const FString& Query, TArray<FString>& OutNearMatches) { return ::FindItemDescriptor(Query, OutNearMatches); }
}
