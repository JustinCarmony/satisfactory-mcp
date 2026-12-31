#include "McpSpectatorCamera.h"

#include "McpSpectatorCameraMath.h"
#include "McpToolsInternal.h"
#include "McpWorker.h"
#include "McpWorkerMenu.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Components/WorldPartitionStreamingSourceComponent.h"
#include "Containers/Ticker.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGHUD.h"
#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/PlayerController.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	using namespace McpSpectatorCameraMath;

	constexpr double MaxPositionMeters = 100000.0;
	constexpr double MaxLerpSeconds = 60.0;
	constexpr double MinFov = 20.0;
	constexpr double MaxFov = 120.0;
	constexpr double MinOrbitRadiusMeters = 2.0;
	constexpr double MaxOrbitRadiusMeters = 2000.0;
	constexpr double MaxOrbitDegPerSecond = 45.0;
	constexpr int32 MaxOwnerLength = 32;

	struct FCameraPose
	{
		FVector Location = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
		float Fov = 90.f;

		static FCameraPose Blend(const FCameraPose& From, const FCameraPose& To, double Alpha)
		{
			return {
				FMath::Lerp(From.Location, To.Location, Alpha),
				FQuat::Slerp(From.Rotation, To.Rotation, Alpha),
				FMath::Lerp(From.Fov, To.Fov, static_cast<float>(Alpha))
			};
		}
	};

	struct FCameraShot
	{
		FCameraPose Destination;
		TOptional<float> Fov;
		FString TargetName;
		FVector Offset = FVector(-800.0, -600.0, 400.0);
		double Duration = DefaultLerpSeconds;
		// Orbit shots circle Center forever; the angle advances from StartDeg.
		bool bOrbit = false;
		FVector Center = FVector::ZeroVector;
		double Radius = 0.0;
		double Height = 0.0;
		double DegPerSecond = DefaultOrbitDegPerSecond;
		TOptional<double> StartDeg;
		// Stream presentation, held only while this shot owns the viewport.
		bool bHideHud = false;
		bool bProtectPlayer = false;
		FString Owner;

		bool IsFollow() const { return !TargetName.IsEmpty(); }
		const TCHAR* Mode() const { return bOrbit ? TEXT("orbit") : IsFollow() ? TEXT("follow") : TEXT("fixed"); }
	};

	struct FCameraState
	{
		TWeakObjectPtr<APlayerController> Player;
		TWeakObjectPtr<APawn> Pawn;
		TWeakObjectPtr<ACameraActor> Camera;
		TWeakObjectPtr<AActor> Target;
		TSharedPtr<IInputProcessor> Input;
		FTSTicker::FDelegateHandle Ticker;
		FDelegateHandle PreLoadMap;
		FDelegateHandle WorldTearDown;
		FDelegateHandle PreExit;
		TSet<FKey> HeldKeys;
		FIdleGate Idle;
		double RequiredIdle = DefaultIdleSeconds;
		double Started = 0.0;
		double LastFrame = 0.0;
		bool bActive = false;
		bool bYielded = false;
		bool bHudHidden = false;
		bool bPlayerProtected = false;
		const TCHAR* StopReason = TEXT("idle");
		FCameraShot Shot;
		FCameraPose StartPose;
		FCameraPose CurrentPose;

		// The HUD and damage overrides never outlive the shot that asked for them.
		void Present(bool bHideHud, bool bProtectPlayer)
		{
			APlayerController* PC = Player.Get();
			if (bHideHud != bHudHidden)
			{
				if (AFGHUD* Hud = IsValid(PC) ? Cast<AFGHUD>(PC->GetHUD()) : nullptr)
					Hud->SetPartialPumpiMode(bHideHud);
				bHudHidden = bHideHud;
			}
			if (bProtectPlayer != bPlayerProtected)
			{
				if (APawn* Pioneer = Pawn.Get()) Pioneer->SetCanBeDamaged(!bProtectPlayer);
				bPlayerProtected = bProtectPlayer;
			}
		}

		void Stop(const TCHAR* Reason)
		{
			Present(false, false);
			ACameraActor* Actor = Camera.Get();
			APlayerController* PC = Player.Get();
			// Possession or a game cinematic may have replaced our view already.
			if (Actor && IsValid(PC) && PC->GetViewTarget() == Actor)
			{
				AActor* NormalView = PC->GetPawn();
				PC->SetViewTargetWithBlend(IsValid(NormalView) ? NormalView : PC, 0.f);
			}
			if (Actor) Actor->Destroy();
			Camera.Reset();
			Target.Reset();
			bActive = false;
			StopReason = Reason;
		}

		void ResetPlayer(double Now)
		{
			if (bActive) Stop(TEXT("world_changed"));
			Player.Reset();
			Pawn.Reset();
			Idle.Reset(Now);
		}

		void OnInput()
		{
			Idle.Reset(FPlatformTime::Seconds());
			if (bActive)
			{
				bYielded = true;
				Stop(TEXT("local_input"));
			}
		}

		APlayerController* RefreshPlayer(double Now)
		{
			UWorld* World = McpInternal::GetGameWorld();
			APlayerController* PC = nullptr;
			if (World && World->HasBegunPlay() && !World->bIsTearingDown && !McpInternal::IsWorldTransitionInProgress())
			{
				const AGameModeBase* Mode = World->GetAuthGameMode();
				if (!Mode || !Mode->GetClass()->GetName().Contains(TEXT("Menu")))
					PC = World->GetFirstPlayerController();
			}
			APawn* CurrentPawn = IsValid(PC) ? PC->GetPawn() : nullptr;
			if (!IsValid(CurrentPawn) || !CurrentPawn->IsA<AFGCharacterPlayer>() ||
				!PC->GetLocalPlayer() || !IsValid(PC->PlayerCameraManager))
			{
				PC = nullptr;
				CurrentPawn = nullptr;
			}
			if (Player.Get() != PC || Pawn.Get() != CurrentPawn || (bActive && !PC))
			{
				ResetPlayer(Now);
				Player = PC;
				Pawn = CurrentPawn;
			}
			return PC;
		}

		const TCHAR* BlockReason(APlayerController* PC) const
		{
			if (!PC) return TEXT("no_playable_local_pioneer");
			if (!Input || !FSlateApplication::IsInitialized()) return TEXT("local_input_unavailable");
			if (PC->ShouldShowMouseCursor() || PC->IsPaused() || McpWorkerMenu::IsOpen()) return TEXT("local_ui_active");
			AActor* ExpectedView = bActive ? static_cast<AActor*>(Camera.Get()) : Pawn.Get();
			if (!ExpectedView || PC->GetViewTarget() != ExpectedView)
				return TEXT("game_view_in_use");
			return nullptr;
		}

		double IdleSeconds(double Now) const { return Idle.IdleSeconds(Now, !HeldKeys.IsEmpty()); }

		void ApplyPose() const
		{
			ACameraActor* Actor = Camera.Get();
			Actor->SetActorLocationAndRotation(CurrentPose.Location, CurrentPose.Rotation);
			Actor->GetCameraComponent()->SetFieldOfView(CurrentPose.Fov);
		}

		void Update()
		{
			const double Now = FPlatformTime::Seconds();
			APlayerController* PC = RefreshPlayer(Now);
			if (const TCHAR* Block = BlockReason(PC))
			{
				Idle.Reset(Now);
				if (bActive) Stop(Block);
				return;
			}
			if (!bActive) return;

			AActor* Followed = Target.Get();
			if (Shot.IsFollow() && !Followed)
			{
				Stop(TEXT("target_lost"));
				return;
			}
			FCameraPose Destination = Shot.Destination;
			if (Followed)
			{
				const FVector Focus = Followed->GetActorLocation();
				Destination.Location = Focus + Shot.Offset;
				Destination.Rotation = (-Shot.Offset).ToOrientationQuat();
			}

			const double Elapsed = Now - Started;
			if (Shot.bOrbit)
			{
				const FOrbitOffset Orbit = OrbitOffset(Shot.Radius, Shot.Height, *Shot.StartDeg + Shot.DegPerSecond * Elapsed);
				Destination.Location = Shot.Center + FVector(Orbit.X, Orbit.Y, Orbit.Z);
				Destination.Rotation = (Shot.Center - Destination.Location).ToOrientationQuat();
			}
			if (Shot.bOrbit && Elapsed >= Shot.Duration)
				CurrentPose = Destination;
			else if (Followed && LastFrame >= Started + Shot.Duration)
				CurrentPose = FCameraPose::Blend(CurrentPose, Destination, FollowAlpha(Now - LastFrame, Shot.Duration));
			else
				CurrentPose = FCameraPose::Blend(StartPose, Destination, ShotAlpha(Elapsed, Shot.Duration));
			LastFrame = Now;
			ApplyPose();
		}
	};

	FCameraState& Spectator()
	{
		static FCameraState State;
		return State;
	}

	class FCameraInputProcessor : public IInputProcessor
	{
	public:
		void Tick(float, FSlateApplication& Slate, TSharedRef<ICursor>) override
		{
			if (!Slate.IsActive() && !Spectator().HeldKeys.IsEmpty())
			{
				// Windows can route the matching release to a different application.
				Spectator().HeldKeys.Reset();
				Spectator().Idle.Reset(FPlatformTime::Seconds());
			}
		}
		bool HandleKeyDownEvent(FSlateApplication&, const FKeyEvent& Event) override { return Press(Event.GetKey()); }
		bool HandleKeyUpEvent(FSlateApplication&, const FKeyEvent& Event) override { return Release(Event.GetKey()); }
		bool HandleMouseButtonDownEvent(FSlateApplication&, const FPointerEvent& Event) override { return Press(Event.GetEffectingButton()); }
		bool HandleMouseButtonUpEvent(FSlateApplication&, const FPointerEvent& Event) override { return Release(Event.GetEffectingButton()); }
		bool HandleMouseButtonDoubleClickEvent(FSlateApplication&, const FPointerEvent& Event) override { return Press(Event.GetEffectingButton()); }
		bool HandleMouseMoveEvent(FSlateApplication&, const FPointerEvent& Event) override
		{
			if (!Event.GetCursorDelta().IsZero()) Spectator().OnInput();
			return false;
		}
		bool HandleMouseWheelOrGestureEvent(FSlateApplication&, const FPointerEvent&, const FPointerEvent*) override
		{
			Spectator().OnInput();
			return false;
		}
		bool HandleAnalogInputEvent(FSlateApplication&, const FAnalogInputEvent& Event) override
		{
			if (FMath::Abs(Event.GetAnalogValue()) >= 0.1f) Spectator().OnInput();
			return false;
		}

	private:
		static bool Press(const FKey& Key)
		{
			Spectator().HeldKeys.Add(Key);
			Spectator().OnInput();
			return false;
		}

		static bool Release(const FKey& Key)
		{
			Spectator().HeldKeys.Remove(Key);
			Spectator().OnInput();
			return false;
		}
	};

	bool ReadNumber(const FJsonObject& Args, const TCHAR* Key, double Min, double Max, double& Value)
	{
		const TSharedPtr<FJsonValue> Field = Args.TryGetField(Key);
		return Field && Field->Type == EJson::Number && Field->TryGetNumber(Value) &&
			FMath::IsFinite(Value) && Value >= Min && Value <= Max;
	}

	bool ReadVector(const FJsonObject& Args, const TCHAR* Key, FVector& Value)
	{
		const TSharedPtr<FJsonObject>* Object = nullptr;
		if (!Args.TryGetObjectField(Key, Object) || !Object || !Object->IsValid()) return false;
		if (!ReadNumber(**Object, TEXT("x"), -MaxPositionMeters, MaxPositionMeters, Value.X)
			|| !ReadNumber(**Object, TEXT("y"), -MaxPositionMeters, MaxPositionMeters, Value.Y)
			|| !ReadNumber(**Object, TEXT("z"), -MaxPositionMeters, MaxPositionMeters, Value.Z)) return false;
		Value *= 100.0;
		return true;
	}

	bool ReadShotOptions(const FJsonObject& Args, FCameraShot& Shot)
	{
		double Fov = 0.0;
		if (Args.HasField(TEXT("fov")))
		{
			if (!ReadNumber(Args, TEXT("fov"), MinFov, MaxFov, Fov)) return false;
			Shot.Fov = static_cast<float>(Fov);
		}
		return !Args.HasField(TEXT("lerp_s")) || ReadNumber(Args, TEXT("lerp_s"), 0.0, MaxLerpSeconds, Shot.Duration);
	}

	// hide_hud, protect_player and owner are shared by every shot tool.
	bool ReadPresentation(const FJsonObject& Args, FCameraShot& Shot)
	{
		if (Args.HasField(TEXT("hide_hud")) && !Args.TryGetBoolField(TEXT("hide_hud"), Shot.bHideHud)) return false;
		if (Args.HasField(TEXT("protect_player")) && !Args.TryGetBoolField(TEXT("protect_player"), Shot.bProtectPlayer)) return false;
		if (Args.HasField(TEXT("owner")))
		{
			if (!Args.TryGetStringField(TEXT("owner"), Shot.Owner)) return false;
			Shot.Owner.TrimStartAndEndInline();
			if (Shot.Owner.Len() > MaxOwnerLength) return false;
		}
		return true;
	}

	const TCHAR* const ShotOptionsError =
		TEXT("fov must be 20-120 degrees, lerp_s 0-60 seconds, hide_hud and protect_player booleans, and owner at most 32 characters");

	FMcpToolResult CameraReply(const TCHAR* Error = nullptr)
	{
		const auto& State = Spectator();
		const double Now = FPlatformTime::Seconds();
		const TCHAR* Block = State.BlockReason(State.Player.Get());
		auto Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("active"), State.bActive);
		Reply->SetBoolField(TEXT("yielded"), State.bYielded);
		Reply->SetBoolField(TEXT("available"), Block == nullptr);
		Reply->SetStringField(TEXT("reason"), State.StopReason);
		Reply->SetNumberField(TEXT("idleSeconds"), Block ? 0.0 : State.IdleSeconds(Now));
		Reply->SetNumberField(TEXT("requiredIdleSeconds"), State.RequiredIdle);
		if (Block) Reply->SetStringField(TEXT("unavailableReason"), Block);
		if (Error) Reply->SetStringField(TEXT("error"), Error);
		if (State.bActive)
		{
			Reply->SetStringField(TEXT("mode"), State.Shot.Mode());
			Reply->SetBoolField(TEXT("hudHidden"), State.bHudHidden);
			Reply->SetBoolField(TEXT("playerProtected"), State.bPlayerProtected);
			if (!State.Shot.Owner.IsEmpty()) Reply->SetStringField(TEXT("owner"), State.Shot.Owner);
			if (State.Shot.IsFollow()) Reply->SetStringField(TEXT("target"), State.Shot.TargetName);
			const auto& Pose = State.CurrentPose;
			const FRotator Rot = Pose.Rotation.Rotator();
			auto View = MakeShared<FJsonObject>();
			View->SetNumberField(TEXT("x"), Pose.Location.X / 100.0);
			View->SetNumberField(TEXT("y"), Pose.Location.Y / 100.0);
			View->SetNumberField(TEXT("z"), Pose.Location.Z / 100.0);
			View->SetNumberField(TEXT("pitch"), Rot.Pitch);
			View->SetNumberField(TEXT("yaw"), Rot.Yaw);
			View->SetNumberField(TEXT("roll"), Rot.Roll);
			View->SetNumberField(TEXT("fov"), Pose.Fov);
			Reply->SetObjectField(TEXT("camera"), View);
		}
		return {Error != nullptr, McpInternal::FinishJson(Reply)};
	}

	AActor* ResolveTarget(UWorld* World, const FString& Name)
	{
		if (auto* Worker = McpInternal::FindWorker(World, Name)) return Worker;
		if (Name.Contains(TEXT(".")))
		{
			AActor* Actor = FindObject<AActor>(nullptr, *Name);
			return IsValid(Actor) && Actor->GetWorld() == World && Actor != Spectator().Camera.Get() ? Actor : nullptr;
		}
		AActor* Match = nullptr;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			if (Actor == Spectator().Camera.Get()) continue;
			if (Actor->GetName() == Name)
			{
				if (Match) return nullptr;
				Match = Actor;
			}
		}
		return Match;
	}

	FMcpToolResult StartShot(FCameraShot Shot)
	{
		FMcpToolResult Result;
		McpInternal::RunOnGameThread([&]()
		{
			auto& State = Spectator();
			State.Update();
			const double Now = FPlatformTime::Seconds();
			APlayerController* PC = State.Player.Get();
			if (const TCHAR* Block = State.BlockReason(PC))
			{
				Result = CameraReply(Block);
				return;
			}
			if (State.IdleSeconds(Now) < State.RequiredIdle)
			{
				Result = CameraReply(TEXT("local_player_not_idle"));
				return;
			}
			AActor* Target = Shot.IsFollow() ? ResolveTarget(PC->GetWorld(), Shot.TargetName) : nullptr;
			if (Shot.IsFollow() && !IsValid(Target))
			{
				Result = CameraReply(TEXT("follow target missing or ambiguous; use a worker name or full actor path"));
				return;
			}

			ACameraActor* Actor = State.Camera.Get();
			if (!Actor)
			{
				const APlayerCameraManager* Manager = PC->PlayerCameraManager;
				State.CurrentPose = {Manager->GetCameraLocation(), Manager->GetCameraRotation().Quaternion(), Manager->GetFOVAngle()};
				FActorSpawnParameters Spawn;
				Spawn.ObjectFlags |= RF_Transient;
				Spawn.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
				Actor = PC->GetWorld()->SpawnActor<ACameraActor>(State.CurrentPose.Location, State.CurrentPose.Rotation.Rotator(), Spawn);
				if (!Actor)
				{
					Result = CameraReply(TEXT("could not spawn local camera"));
					return;
				}
				State.Camera = Actor;
				// Frame shots to the actual viewport, including ultrawide displays.
				Actor->GetCameraComponent()->bConstrainAspectRatio = false;
				// The pioneer may be far away: load terrain and foliage around the camera too.
				if (auto* Streaming = NewObject<UWorldPartitionStreamingSourceComponent>(Actor, TEXT("McpCameraStreaming"), RF_Transient))
				{
					Streaming->RegisterComponent();
					Streaming->EnableStreamingSource();
				}
				State.ApplyPose();
				PC->SetViewTargetWithBlend(Actor, 0.f);
			}

			Shot.Destination.Fov = Shot.Fov.Get(State.CurrentPose.Fov);
			if (Shot.bOrbit && !Shot.StartDeg.IsSet())
			{
				// Continue from wherever the camera already is, so repeated orbit calls never jump.
				const FVector FromCenter = State.CurrentPose.Location - Shot.Center;
				Shot.StartDeg = FromCenter.SizeSquared2D() < 1.0 ? 0.0 : FMath::RadiansToDegrees(FMath::Atan2(FromCenter.Y, FromCenter.X));
			}
			State.Present(Shot.bHideHud, Shot.bProtectPlayer);
			State.Shot = MoveTemp(Shot);
			State.Target = Target;
			State.StartPose = State.CurrentPose;
			State.Started = State.LastFrame = Now;
			State.bActive = true;
			State.bYielded = false;
			State.StopReason = TEXT("active");
			State.Update();
			Result = CameraReply();
		});
		return Result;
	}

	FMcpToolResult ArgumentError(const TCHAR* Message)
	{
		auto Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("error"), Message);
		return {true, McpInternal::FinishJson(Reply)};
	}
}

namespace McpSpectatorCamera
{
	void Startup()
	{
		auto& State = Spectator();
		double IdleSeconds = DefaultIdleSeconds;
		if (GConfig && GConfig->GetDouble(TEXT("SatisfactoryMCP.SpectatorCamera"), TEXT("IdleSeconds"), IdleSeconds, GGameIni) &&
			FMath::IsFinite(IdleSeconds) && IdleSeconds >= 1.0 && IdleSeconds <= 3600.0)
		{
			State.RequiredIdle = IdleSeconds;
		}
		State.PreLoadMap = FCoreUObjectDelegates::PreLoadMap.AddLambda([](const FString&)
		{
			Spectator().ResetPlayer(FPlatformTime::Seconds());
		});
		State.WorldTearDown = FWorldDelegates::OnWorldBeginTearDown.AddLambda([](UWorld* World)
		{
			if (auto* PC = Spectator().Player.Get(); PC && PC->GetWorld() == World)
				Spectator().ResetPlayer(FPlatformTime::Seconds());
		});
		State.PreExit = FCoreDelegates::OnPreExit.AddLambda([]()
		{
			Spectator().ResetPlayer(FPlatformTime::Seconds());
		});
		State.Ticker = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([](float)
		{
			auto& Current = Spectator();
			if (!Current.Input && FSlateApplication::IsInitialized())
			{
				auto Input = MakeShared<FCameraInputProcessor>();
				if (FSlateApplication::Get().RegisterInputPreProcessor(Input, 0))
				{
					Current.Input = Input;
					Current.Idle.Reset(FPlatformTime::Seconds());
				}
			}
			Current.Update();
			return true;
		}));
	}

	void Shutdown()
	{
		auto& State = Spectator();
		State.ResetPlayer(FPlatformTime::Seconds());
		FTSTicker::GetCoreTicker().RemoveTicker(State.Ticker);
		FCoreUObjectDelegates::PreLoadMap.Remove(State.PreLoadMap);
		FWorldDelegates::OnWorldBeginTearDown.Remove(State.WorldTearDown);
		FCoreDelegates::OnPreExit.Remove(State.PreExit);
		if (State.Input && FSlateApplication::IsInitialized())
			FSlateApplication::Get().UnregisterInputPreProcessor(State.Input);
		State = FCameraState{};
	}

	FMcpToolResult Set(const TSharedPtr<FJsonObject>& Args)
	{
		FCameraShot Shot;
		if (!ReadVector(*Args, TEXT("pos"), Shot.Destination.Location))
			return ArgumentError(TEXT("pos requires x, y and z in meters within +/-100000"));
		if (Args->HasField(TEXT("look_at")) == Args->HasField(TEXT("rotation")))
			return ArgumentError(TEXT("provide exactly one of look_at and rotation"));
		if (!ReadShotOptions(*Args, Shot) || !ReadPresentation(*Args, Shot))
			return ArgumentError(ShotOptionsError);
		if (Args->HasField(TEXT("look_at")))
		{
			FVector Focus;
			if (!ReadVector(*Args, TEXT("look_at"), Focus) || (Focus - Shot.Destination.Location).IsNearlyZero())
				return ArgumentError(TEXT("look_at requires x, y and z in meters at a point distinct from pos"));
			Shot.Destination.Rotation = (Focus - Shot.Destination.Location).ToOrientationQuat();
		}
		else
		{
			const TSharedPtr<FJsonObject>* RotationObject = nullptr;
			FRotator Rotation = FRotator::ZeroRotator;
			if (!Args->TryGetObjectField(TEXT("rotation"), RotationObject) || !RotationObject || !RotationObject->IsValid() ||
				!ReadNumber(**RotationObject, TEXT("pitch"), -90.0, 90.0, Rotation.Pitch) ||
				!ReadNumber(**RotationObject, TEXT("yaw"), -360.0, 360.0, Rotation.Yaw) ||
				((*RotationObject)->HasField(TEXT("roll")) && !ReadNumber(**RotationObject, TEXT("roll"), -360.0, 360.0, Rotation.Roll)))
				return ArgumentError(TEXT("rotation needs pitch (-90 to 90), yaw and optional roll (-360 to 360) in degrees"));
			Shot.Destination.Rotation = Rotation.Quaternion();
		}
		return StartShot(MoveTemp(Shot));
	}

	FMcpToolResult Follow(const TSharedPtr<FJsonObject>& Args)
	{
		FCameraShot Shot;
		Args->TryGetStringField(TEXT("target"), Shot.TargetName);
		Shot.TargetName.TrimStartAndEndInline();
		if (Shot.TargetName.IsEmpty())
			return ArgumentError(TEXT("target must be a worker name or exact actor name or path"));
		if (Args->HasField(TEXT("offset")) && (!ReadVector(*Args, TEXT("offset"), Shot.Offset) || Shot.Offset.SizeSquared() < 2500.0))
			return ArgumentError(TEXT("offset must be x, y and z in meters, at least 0.5 m from the target"));
		if (!ReadShotOptions(*Args, Shot) || !ReadPresentation(*Args, Shot))
			return ArgumentError(ShotOptionsError);
		return StartShot(MoveTemp(Shot));
	}

	FMcpToolResult Orbit(const TSharedPtr<FJsonObject>& Args)
	{
		FCameraShot Shot;
		Shot.bOrbit = true;
		if (!ReadVector(*Args, TEXT("center"), Shot.Center))
			return ArgumentError(TEXT("center requires x, y and z in meters within +/-100000"));
		if (!ReadNumber(*Args, TEXT("radius_m"), MinOrbitRadiusMeters, MaxOrbitRadiusMeters, Shot.Radius))
			return ArgumentError(TEXT("radius_m must be 2-2000 meters"));
		Shot.Height = Shot.Radius * 0.5;
		if (Args->HasField(TEXT("height_m")) && !ReadNumber(*Args, TEXT("height_m"), -MaxOrbitRadiusMeters, MaxOrbitRadiusMeters, Shot.Height))
			return ArgumentError(TEXT("height_m must be within +/-2000 meters of the center"));
		if (Args->HasField(TEXT("deg_per_s")) && !ReadNumber(*Args, TEXT("deg_per_s"), -MaxOrbitDegPerSecond, MaxOrbitDegPerSecond, Shot.DegPerSecond))
			return ArgumentError(TEXT("deg_per_s must be within +/-45"));
		if (Args->HasField(TEXT("start_deg")))
		{
			double Start = 0.0;
			if (!ReadNumber(*Args, TEXT("start_deg"), -360.0, 360.0, Start))
				return ArgumentError(TEXT("start_deg must be within +/-360"));
			Shot.StartDeg = Start;
		}
		if (!ReadShotOptions(*Args, Shot) || !ReadPresentation(*Args, Shot))
			return ArgumentError(ShotOptionsError);
		Shot.Radius *= 100.0;
		Shot.Height *= 100.0;
		return StartShot(MoveTemp(Shot));
	}

	FMcpToolResult Release()
	{
		FMcpToolResult Result;
		McpInternal::RunOnGameThread([&]()
		{
			auto& State = Spectator();
			if (State.bActive) State.Stop(TEXT("released"));
			State.Update();
			Result = CameraReply();
		});
		return Result;
	}

	FMcpToolResult GetState()
	{
		FMcpToolResult Result;
		McpInternal::RunOnGameThread([&]()
		{
			Spectator().Update();
			Result = CameraReply();
		});
		return Result;
	}
}
