#include "McpSpectatorCamera.h"

#include "McpSpectatorCameraMath.h"
#include "McpToolsInternal.h"
#include "McpWorker.h"
#include "McpWorkerMenu.h"

#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Camera/PlayerCameraManager.h"
#include "Containers/Ticker.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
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

		bool IsFollow() const { return !TargetName.IsEmpty(); }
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
		const TCHAR* StopReason = TEXT("idle");
		FCameraShot Shot;
		FCameraPose StartPose;
		FCameraPose CurrentPose;

		void Stop(const TCHAR* Reason)
		{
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
			if (Followed && LastFrame >= Started + Shot.Duration)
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
			Reply->SetStringField(TEXT("mode"), State.Shot.IsFollow() ? TEXT("follow") : TEXT("fixed"));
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
		AActor* Match = nullptr;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			AActor* Actor = *It;
			if (Actor == Spectator().Camera.Get()) continue;
			if (Actor->GetPathName() == Name) return Actor;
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
				State.ApplyPose();
				PC->SetViewTargetWithBlend(Actor, 0.f);
			}

			Shot.Destination.Fov = Shot.Fov.Get(State.CurrentPose.Fov);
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

	const TCHAR* ToolsJson()
	{
		return LR"json(,
	{"name":"set_spectator_camera","description":"Take the local viewport after the configured idle interval (default 120 seconds). Coordinates are in meters and rotation in degrees. Give a look_at point or explicit rotation. Eases from the current view in 3 seconds by default. Local input instantly restores the pioneer view. Retry explicitly after a refusal or yield.","inputSchema":{"type":"object","$defs":{"point":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]}},"properties":{"pos":{"$ref":"#/$defs/point"},"look_at":{"$ref":"#/$defs/point"},"rotation":{"type":"object","properties":{"pitch":{"type":"number","minimum":-90,"maximum":90},"yaw":{"type":"number","minimum":-360,"maximum":360},"roll":{"type":"number","minimum":-360,"maximum":360,"default":0}},"required":["pitch","yaw"]},"fov":{"type":"number","minimum":20,"maximum":120},"lerp_s":{"type":"number","minimum":0,"maximum":60,"default":3}},"required":["pos"],"oneOf":[{"required":["look_at"]},{"required":["rotation"]}]}},
	{"name":"follow_camera","description":"Follow a saved worker name or an exact loaded actor name or path in the local viewport. Offset is world-space meters relative to the actor, default (-8,-6,4). Eases in and smooths pursuit. Same idle and local-input rules as set_spectator_camera. Releases when the target disappears.","inputSchema":{"type":"object","properties":{"target":{"type":"string","minLength":1},"offset":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"},"z":{"type":"number"}},"required":["x","y","z"]},"fov":{"type":"number","minimum":20,"maximum":120},"lerp_s":{"type":"number","minimum":0,"maximum":60,"default":3}},"required":["target"]}},
	{"name":"release_camera","description":"Immediately restore the pioneer viewport if the mod owns the camera. Safe to repeat.","inputSchema":{"type":"object","properties":{}}},
	{"name":"get_camera_state","description":"Report viewport camera activity, pose, input yield, and idle time or availability.","inputSchema":{"type":"object","properties":{}}}
)json";
	}

	FMcpToolResult Set(const TSharedPtr<FJsonObject>& Args)
	{
		FCameraShot Shot;
		if (!ReadVector(*Args, TEXT("pos"), Shot.Destination.Location))
			return ArgumentError(TEXT("pos requires x, y and z in meters within +/-100000"));
		if (Args->HasField(TEXT("look_at")) == Args->HasField(TEXT("rotation")))
			return ArgumentError(TEXT("provide exactly one of look_at and rotation"));
		if (!ReadShotOptions(*Args, Shot))
			return ArgumentError(TEXT("fov must be 20-120 degrees and lerp_s must be 0-60 seconds"));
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
		if (!ReadShotOptions(*Args, Shot))
			return ArgumentError(TEXT("fov must be 20-120 degrees and lerp_s must be 0-60 seconds"));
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
