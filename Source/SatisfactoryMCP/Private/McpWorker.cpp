#include "McpWorker.h"
#include "McpToolsInternal.h"
#include "McpWorkerCapacity.h"

#include "Animation/AnimSequence.h"
#include "Animation/AnimSingleNodeInstance.h"
#include "Animation/Skeleton.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "Components/CapsuleComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/TextRenderComponent.h"
#include "Components/WorldPartitionStreamingSourceComponent.h"
#include "Engine/SkeletalMesh.h"
#include "EngineUtils.h"
#include "FGActorRepresentationManager.h"
#include "FGCharacterPlayer.h"
#include "FGGamePhase.h"
#include "FGGamePhaseManager.h"
#include "FGInventoryComponent.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/PlayerController.h"

namespace
{
	constexpr int32 WorkerSlots = 24;
	constexpr float WorkerRadius = 36.0f;
	constexpr float WorkerHalfHeight = 88.0f;
	constexpr double WorkerStepUp = 45.0;
	constexpr double WorkerStepDown = 64.0;
	constexpr double WorkerFootClearance = 3.0;
	constexpr double WorkerMaxStepDistance = 25.0;

	const FColor WorkerColors[] = {
		FColor(74, 190, 255), FColor(255, 151, 57), FColor(93, 236, 142),
		FColor(244, 104, 210), FColor(247, 229, 80), FColor(255, 86, 91),
		FColor(178, 144, 255), FColor(41, 232, 224), FColor(179, 218, 55),
		FColor(255, 194, 209), FColor(107, 129, 255), FColor(222, 175, 133),
		FColor(244, 244, 244), FColor(176, 89, 48), FColor(68, 176, 119),
		FColor(198, 54, 160), FColor(72, 97, 156), FColor(163, 172, 191),
		FColor(176, 159, 51)
	};

	struct FWorkerCapacity
	{
		explicit FWorkerCapacity(UWorld* World)
		{
			if (auto* Manager = AFGGamePhaseManager::Get(World))
			{
				// Match get_progression's current phase, rather than the delivery target.
				if (auto* Phase = Cast<UFGGamePhase>(McpInternal::ReflectObjectField(Manager, TEXT("mCurrentGamePhase"))))
				{
					PhaseIndex = Manager->GetGamePhaseIndexFromGamePhase(Phase);
					PhaseName = McpInternal::ReflectTextField(Phase, TEXT("mDisplayName")).ToString();
				}
			}
		}

		int32 Limit() const { return McpWorkerCapacity::LimitForPhase(PhaseIndex); }

		int32 PhaseIndex = INDEX_NONE;
		FString PhaseName = TEXT("unavailable");
	};

	struct FWorkerIcon
	{
		const TCHAR* Name;
		const TCHAR* Texture;
	};

	constexpr FWorkerIcon WorkerIcons[] = {
		{TEXT("person"), TEXT("/Game/FactoryGame/Interface/UI/Assets/MonochromeIcons/TXUI_MIcon_Pioneer.TXUI_MIcon_Pioneer")},
		{TEXT("mining"), TEXT("/Game/FactoryGame/Interface/UI/InGame/MapMarker/Icons/TXUI_Rock_Map.TXUI_Rock_Map")},
		{TEXT("build"), TEXT("/Game/FactoryGame/Interface/UI/Assets/MonochromeIcons/TXUI_MIcon_Factory.TXUI_MIcon_Factory")},
		{TEXT("logistics"), TEXT("/Game/FactoryGame/Interface/UI/InGame/MapMarker/Icons/TXUI_Crate_Map.TXUI_Crate_Map")},
		{TEXT("gather"), TEXT("/Game/FactoryGame/Interface/UI/InGame/MapMarker/Icons/TXUI_Biomass_Map.TXUI_Biomass_Map")},
		{TEXT("power"), TEXT("/Game/FactoryGame/Interface/UI/Assets/MonochromeIcons/TXUI_MIcon_Power.TXUI_MIcon_Power")},
		{TEXT("scout"), TEXT("/Game/FactoryGame/Interface/UI/Assets/MonochromeIcons/TXUI_MIcon_Explorer.TXUI_MIcon_Explorer")},
	};

	const FWorkerIcon* FindWorkerIcon(const FString& Name)
	{
		for (const auto& Icon : WorkerIcons)
			if (Name == Icon.Name) return &Icon;
		return nullptr;
	}

	bool ReadWorkerIcon(const TSharedPtr<FJsonObject>& Args, FString& Icon)
	{
		return !Args->HasField(TEXT("icon"))
			|| (Args->TryGetStringField(TEXT("icon"), Icon) && FindWorkerIcon(Icon));
	}

	FString WorkerIconError()
	{
		TArray<FString> Names;
		for (const auto& Icon : WorkerIcons) Names.Add(Icon.Name);
		return TEXT("unknown worker icon; valid icons: ") + FString::Join(Names, TEXT(", "));
	}

	UAnimSequence* FindPioneerIdle(const USkeletalMesh* BodyMesh)
	{
		const USkeleton* Skeleton = BodyMesh->GetSkeleton();
		if (!Skeleton) return nullptr;

		const FString SkeletonPath = Skeleton->GetPathName();
		const auto& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TArray<FAssetData> Sequences;
		Registry.GetAssetsByClass(UAnimSequence::StaticClass()->GetClassPathName(), Sequences);
		Sequences.RemoveAll([&](const FAssetData& Asset)
		{
			const FString Name = Asset.AssetName.ToString();
			FString AssetSkeleton;
			return Name != TEXT("Idle_01") || !Asset.GetTagValue(TEXT("Skeleton"), AssetSkeleton)
				|| !AssetSkeleton.Contains(SkeletonPath);
		});
		for (const FAssetData& Asset : Sequences)
		{
			if (auto* Animation = Cast<UAnimSequence>(Asset.GetAsset())) return Animation;
		}
		return nullptr;
	}

	template <typename MeshComponent>
	void CopyWorkerMaterials(MeshComponent* Target, const MeshComponent* Source)
	{
		for (int32 Index = 0; Index < Source->GetNumMaterials(); ++Index)
			Target->SetMaterial(Index, Source->GetMaterial(Index));
	}

	FMcpToolResult WorkerError(const FString& Message)
	{
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("error"), Message);
		return {true, McpInternal::FinishJson(Reply)};
	}

	bool WorkerPoint(const TSharedPtr<FJsonObject>& Args, FVector& At)
	{
		if (!Args->TryGetNumberField(TEXT("x"), At.X) || !Args->TryGetNumberField(TEXT("y"), At.Y)
			|| !Args->TryGetNumberField(TEXT("z"), At.Z)) return false;
		At *= 100.0;
		return !At.ContainsNaN() && At.GetAbsMax() < WORLD_MAX;
	}

	bool WorkerGround(UWorld* World, const AActor* Worker, FVector& Center, double Up, double Down)
	{
		const FVector Feet = Center - FVector(0, 0, WorkerHalfHeight + WorkerFootClearance);
		FCollisionQueryParams Query(SCENE_QUERY_STAT(McpWorkerGround), false, Worker);
		if (const AFGCharacterPlayer* Pioneer = McpInternal::LocalCharacter(World)) Query.AddIgnoredActor(Pioneer);
		FHitResult Ground;
		if (!World->LineTraceSingleByChannel(Ground, Feet + FVector(0, 0, Up), Feet - FVector(0, 0, Down),
			ECC_Visibility, Query) || Ground.ImpactNormal.Z < 0.7) return false;
		Center.Z = Ground.ImpactPoint.Z + WorkerHalfHeight + WorkerFootClearance;
		return true;
	}
}

AMcpWorker::AMcpWorker()
{
	PrimaryActorTick.bCanEverTick = true;
	SetCanBeDamaged(false);

	Body = CreateDefaultSubobject<UCapsuleComponent>(TEXT("Body"));
	SetRootComponent(Body);
	Body->InitCapsuleSize(WorkerRadius, WorkerHalfHeight);
	Body->SetCollisionProfileName(TEXT("Pawn"));
	Body->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	Body->SetCollisionResponseToChannel(ECC_Pawn, ECR_Ignore);
	Body->SetCollisionResponseToChannel(ECC_Visibility, ECR_Ignore);
	Body->SetCollisionResponseToChannel(ECC_Camera, ECR_Ignore);
	Body->SetGenerateOverlapEvents(false);
	Body->SetCanEverAffectNavigation(false);

	Mesh = CreateDefaultSubobject<USkeletalMeshComponent>(TEXT("PioneerMesh"));
	Mesh->SetupAttachment(Body);
	Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	Mesh->SetAnimationMode(EAnimationMode::AnimationSingleNode);
	Helmet = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("PioneerHelmet"));
	Helmet->SetupAttachment(Mesh);
	Helmet->SetCollisionEnabled(ECollisionEnabled::NoCollision);

	Label = CreateDefaultSubobject<UTextRenderComponent>(TEXT("WorkerLabel"));
	Label->SetupAttachment(Body);
	Label->SetRelativeLocation(FVector(0, 0, WorkerHalfHeight + 42.0));
	Label->SetHorizontalAlignment(EHTA_Center);
	Label->SetVerticalAlignment(EVRTA_TextCenter);
	Label->SetWorldSize(20.0f);
	Label->SetTextRenderColor(FColor(158, 238, 255));

	Streaming = CreateDefaultSubobject<UWorldPartitionStreamingSourceComponent>(TEXT("WorkerStreaming"));
	FStreamingSourceShape Area;
	Area.bUseGridLoadingRange = false;
	Area.Radius = 8000.0f;
	Streaming->Shapes.Add(Area);
	Streaming->EnableStreamingSource();
}

void AMcpWorker::Initialize(const FString& Name, const FString& Icon, AFGCharacterPlayer* Pioneer)
{
	WorkerName = Name;
	MarkerIcon = Icon;
	AssignMarkerSlots();
	UseDistance = McpInternal::ReflectFloatField(Pioneer, TEXT("mUseDistance"));
	RunSpeed = McpInternal::ReflectFloatField(Pioneer->GetCharacterMovement(), TEXT("mMaxSprintSpeed"),
		Pioneer->GetCharacterMovement()->MaxWalkSpeed);
	RefreshAppearance(Pioneer);
	RefreshLabel();
	AddAsRepresentation();
}

UFGInventoryComponent* AMcpWorker::GetItems()
{
	if (!Items)
	{
		Items = NewObject<UFGInventoryComponent>(this, NAME_None, RF_Transient);
		Items->Resize(WorkerSlots);
	}
	return Items;
}

bool AMcpWorker::IsAreaReady() const
{
	return Streaming->IsStreamingCompleted();
}

bool AMcpWorker::CanReachActor(AActor* Target) const
{
	if (Target == this) return true;
	if (!IsValid(Target)) return false;
	const FVector From = GetEyes();
	FCollisionQueryParams Query(SCENE_QUERY_STAT(McpWorkerEndpoint), true, this);
	if (const auto* Pioneer = McpInternal::LocalCharacter(GetWorld())) Query.AddIgnoredActor(Pioneer);
	const auto Reachable = [&](const FVector& At)
	{
		FHitResult Hit;
		return FVector::DistSquared(From, At) <= FMath::Square(UseDistance)
			&& (!GetWorld()->LineTraceSingleByChannel(Hit, From, At, ECC_Visibility, Query) || Hit.GetActor() == Target);
	};
	if (Reachable(Target->GetActorLocation())) return true;
	TArray<UPrimitiveComponent*> Components;
	Target->GetComponents(Components);
	for (auto* Component : Components)
	{
		FVector Closest;
		if (Component->GetClosestPointOnCollision(From, Closest) > 0.0f && Reachable(Closest)) return true;
	}
	return false;
}

FVector AMcpWorker::GetEyes() const
{
	return GetActorLocation() + FVector(0, 0, 64.0);
}

void AMcpWorker::PreSaveGame_Implementation(int32, int32)
{
	AssignMarkerSlots();
	SaveQueueProgress();
	GetItems()->GetInventoryStacks(SavedItems, false);
}

void AMcpWorker::PostSaveGame_Implementation(int32, int32)
{
	SavedItems.Reset();
}

void AMcpWorker::PostLoadGame_Implementation(int32, int32)
{
	GetItems()->AddStacks(SavedItems);
	SavedItems.Reset();
	RefreshLabel();
}

void AMcpWorker::EndPlay(const EEndPlayReason::Type Reason)
{
	if (bMarker && Reason == EEndPlayReason::Destroyed) RemoveAsRepresentation();
	Super::EndPlay(Reason);
}

bool AMcpWorker::AddAsRepresentation()
{
	AssignMarkerSlots();
	if (!MarkerTexture) MarkerTexture = ResolveMarkerTexture(MarkerIcon);
	auto* Manager = AFGActorRepresentationManager::Get(GetWorld());
	if (!Manager || !MarkerTexture || !MarkerMaterial || WorkerName.IsEmpty()) return false;
	bMarker = Manager->FindActorRepresentation(this) != nullptr
		|| Manager->CreateAndAddNewRepresentation(this) != nullptr;
	return bMarker;
}

bool AMcpWorker::UpdateRepresentation()
{
	auto* Manager = AFGActorRepresentationManager::Get(GetWorld());
	return bMarker && Manager && Manager->UpdateRepresentationOfActor(this);
}

bool AMcpWorker::RemoveAsRepresentation()
{
	auto* Manager = AFGActorRepresentationManager::Get(GetWorld());
	bMarker = false;
	return Manager && Manager->RemoveRepresentationOfActor(this);
}

void AMcpWorker::RefreshAppearance(AFGCharacterPlayer* Pioneer)
{
	if (!Pioneer) return;
	if (!MarkerMaterial)
	{
		MarkerMaterial = Pioneer->GetActorRepresentationCompassMaterial();
		if (!MarkerMaterial)
		{
			if (auto* Manager = AFGActorRepresentationManager::Get(GetWorld()))
			{
				if (auto* Representation = Manager->FindActorRepresentation(Pioneer))
					MarkerMaterial = Representation->GetRepresentationCompassMaterial();
			}
		}
	}
	if (!Mesh->GetSkeletalMeshAsset())
	{
		USkeletalMeshComponent* Source = Pioneer->GetMesh3P();
		if (Source && Source->GetSkeletalMeshAsset())
		{
			Mesh->SetSkeletalMeshAsset(Source->GetSkeletalMeshAsset());
			Mesh->SetRelativeTransform(Source->GetComponentTransform().GetRelativeTransform(Pioneer->GetActorTransform()));
			CopyWorkerMaterials(Mesh.Get(), Source);
			if (auto* Idle = FindPioneerIdle(Source->GetSkeletalMeshAsset()))
				Mesh->PlayAnimation(Idle, true);
		}
	}
	if (!Helmet->GetStaticMesh() && Mesh->GetSkeletalMeshAsset())
	{
		const auto* Source = Cast<UStaticMeshComponent>(McpInternal::ReflectObjectField(Pioneer, TEXT("mHelmetMesh")));
		if (Source && Source->GetStaticMesh())
		{
			Helmet->SetStaticMesh(Source->GetStaticMesh());
			Helmet->AttachToComponent(Mesh, FAttachmentTransformRules::KeepRelativeTransform, Source->GetAttachSocketName());
			Helmet->SetRelativeTransform(Source->GetRelativeTransform());
			CopyWorkerMaterials(Helmet.Get(), Source);
		}
	}
}

void AMcpWorker::AssignMarkerSlots()
{
	if (MarkerSlot >= 0) return;

	TSet<int32> Used;
	TArray<AMcpWorker*> Unassigned;
	for (TActorIterator<AMcpWorker> It(GetWorld()); It; ++It)
	{
		const int32 Slot = It->MarkerSlot;
		if (Slot >= 0) Used.Add(Slot);
		else if (!It->WorkerName.IsEmpty()) Unassigned.Add(*It);
	}

	// Older saves have no slots. Give those workers a stable initial ordering.
	Unassigned.Sort([](const AMcpWorker& Left, const AMcpWorker& Right)
	{
		return Left.WorkerName < Right.WorkerName;
	});
	int32 Slot = 0;
	for (auto* Worker : Unassigned)
	{
		while (Used.Contains(Slot)) ++Slot;
		Worker->MarkerSlot = Slot++;
	}
}

FColor AMcpWorker::GetMarkerColor() const
{
	return WorkerColors[FMath::Max(MarkerSlot, 0) % UE_ARRAY_COUNT(WorkerColors)];
}

FLinearColor AMcpWorker::GetActorRepresentationColor()
{
	return FLinearColor(GetMarkerColor());
}

UTexture2D* AMcpWorker::ResolveMarkerTexture(const FString& Icon) const
{
	const auto* Choice = FindWorkerIcon(Icon);
	return Choice ? LoadObject<UTexture2D>(nullptr, Choice->Texture) : nullptr;
}

UTexture2D* AMcpWorker::GetMarkerTexture()
{
	AssignMarkerSlots();
	if (!MarkerTexture) MarkerTexture = ResolveMarkerTexture(MarkerIcon);
	return MarkerTexture;
}

FString AMcpWorker::GetDisplayStatus() const
{
	if (!Task.IsEmpty()) return Task;
	if (!QueueError.IsEmpty()) return TEXT("Paused: ") + QueueError;
	if (!Status.IsEmpty()) return Status;
	return TEXT("Idle");
}

bool AMcpWorker::SetMarkerIcon(const FString& Icon)
{
	UTexture2D* Texture = ResolveMarkerTexture(Icon);
	if (!Texture) return false;
	if (MarkerIcon == Icon && MarkerTexture == Texture) return true;

	MarkerIcon = Icon;
	MarkerTexture = Texture;
	if (bMarker) RemoveAsRepresentation();
	AddAsRepresentation();
	return true;
}

void AMcpWorker::SetTask(const FString& Text)
{
	Task = Text;
	RefreshLabel();
}

void AMcpWorker::SetStatus(const FString& Text)
{
	Status = Text;
	RefreshLabel();
}

void AMcpWorker::RefreshLabel()
{
	const FString Detail = Task.IsEmpty() ? (Status.IsEmpty() ? TEXT("Idle") : Status) : Task;
	Label->SetText(FText::FromString(WorkerName + TEXT("\n") + Detail));
}

void AMcpWorker::Tick(float DeltaSeconds)
{
	Super::Tick(DeltaSeconds);
	if ((!bMarker || !Mesh->GetSkeletalMeshAsset() || !Helmet->GetStaticMesh()) && GetWorld()->GetTimeSeconds() >= NextAppearanceAttempt)
	{
		NextAppearanceAttempt = GetWorld()->GetTimeSeconds() + 1.0;
		RefreshAppearance(McpInternal::LocalCharacter(GetWorld()));
		if (!bMarker) AddAsRepresentation();
	}
	if (MoveState == TEXT("running")) AdvanceMove(DeltaSeconds);
	TickQueue();
	if (const APlayerController* Controller = GetWorld()->GetFirstPlayerController())
	{
		FVector Camera;
		FRotator View;
		Controller->GetPlayerViewPoint(Camera, View);
		Label->SetWorldRotation((Camera - Label->GetComponentLocation()).Rotation());
	}
}

void AMcpWorker::StartMove(const FVector& Destination, bool bJump)
{
	MoveTarget = Destination;
	MoveStarted = GetWorld()->GetTimeSeconds();
	MoveSeconds = 0.0;
	MoveReason.Reset();
	MoveState = TEXT("running");
	if (bJump)
	{
		SetActorLocation(Destination, false, nullptr, ETeleportType::TeleportPhysics);
		const bool bArrived = GetActorLocation().Equals(Destination, 0.1);
		if (bArrived) UpdateRepresentation();
		StopMove(bArrived ? TEXT("arrived") : TEXT("blocked"),
			bArrived ? TEXT("") : TEXT("could not relocate to the requested point"));
		return;
	}
	SetTask(TEXT("Walking"));
}

void AMcpWorker::StopMove(const FString& State, const FString& Reason)
{
	if (MoveState != TEXT("running")) return;
	MoveSeconds = GetWorld()->GetTimeSeconds() - MoveStarted;
	MoveState = State;
	MoveReason = Reason;
	SetTask({});
}

void AMcpWorker::AdvanceMove(float DeltaSeconds)
{
	if (RunSpeed <= 0.0f)
	{
		StopMove(TEXT("blocked"), TEXT("native pioneer run speed unavailable"));
		return;
	}
	// Subdivide long frames so a single ground probe cannot skip a ledge.
	double Budget = FMath::Min(DeltaSeconds, 0.25f) * RunSpeed;
	while (Budget > KINDA_SMALL_NUMBER)
	{
		const FVector From = GetActorLocation();
		const FVector Offset(MoveTarget.X - From.X, MoveTarget.Y - From.Y, 0);
		const double Distance = Offset.Size();
		if (Distance <= 1.0)
		{
			const bool bCorrectFloor = FMath::Abs(From.Z - MoveTarget.Z) <= 25.0;
			StopMove(bCorrectFloor ? TEXT("arrived") : TEXT("blocked"),
				bCorrectFloor ? TEXT("") : TEXT("destination is on another elevation"));
			return;
		}
		const double Step = FMath::Min3(Budget, WorkerMaxStepDistance, Distance);
		FVector Next = From + Offset * (Step / Distance);
		if (!WorkerGround(GetWorld(), this, Next, WorkerStepUp, WorkerStepDown))
		{
			StopMove(TEXT("blocked"), TEXT("no walkable ground within step height"));
			return;
		}
		FHitResult Hit;
		SetActorRotation(Offset.Rotation());
		SetActorLocation(Next, true, &Hit);
		if (Hit.bBlockingHit)
		{
			StopMove(TEXT("blocked"), TEXT("obstacle on the straight-line path"));
			return;
		}
		Budget -= Step;
	}
}

TSharedRef<FJsonObject> AMcpWorker::DescribeMove() const
{
	auto Reply = McpInternal::WorkerPosition(GetActorLocation());
	Reply->SetStringField(TEXT("worker"), WorkerName);
	Reply->SetStringField(TEXT("state"), MoveState);
	Reply->SetStringField(TEXT("reason"), MoveReason);
	Reply->SetObjectField(TEXT("destination"), McpInternal::WorkerPosition(MoveTarget));
	Reply->SetNumberField(TEXT("travelSeconds"), MoveState == TEXT("running") ? GetWorld()->GetTimeSeconds() - MoveStarted : MoveSeconds);
	Reply->SetNumberField(TEXT("runSpeedMps"), RunSpeed / 100.0);
	Reply->SetBoolField(TEXT("areaReady"), IsAreaReady());
	return Reply;
}

TSharedRef<FJsonObject> AMcpWorker::Describe()
{
	AssignMarkerSlots();
	auto Reply = McpInternal::WorkerPosition(GetActorLocation());
	Reply->SetStringField(TEXT("name"), WorkerName);
	Reply->SetStringField(TEXT("icon"), MarkerIcon);
	Reply->SetStringField(TEXT("color"), TEXT("#") + GetMarkerColor().ToHex().Left(6));
	Reply->SetStringField(TEXT("task"), Task);
	Reply->SetStringField(TEXT("status"), Status);
	Reply->SetBoolField(TEXT("hasPioneerMesh"), Mesh->GetSkeletalMeshAsset() != nullptr);
	Reply->SetBoolField(TEXT("hasPioneerHelmet"), Helmet->GetStaticMesh() != nullptr);
	auto* Animation = Mesh->GetSingleNodeInstance();
	Reply->SetStringField(TEXT("pioneerAnimation"), GetNameSafe(Animation ? Animation->GetCurrentAsset() : nullptr));
	auto* Manager = AFGActorRepresentationManager::Get(GetWorld());
	auto* Representation = Manager && bMarker ? Manager->FindActorRepresentation(this) : nullptr;
	Reply->SetBoolField(TEXT("hasMapMarker"), Representation && Representation->GetShouldShowOnMap());
	if (Representation)
	{
		auto Marker = McpInternal::WorkerPosition(Representation->GetActorLocation());
		Marker->SetStringField(TEXT("name"), Representation->GetRepresentationText().ToString());
		Marker->SetStringField(TEXT("icon"), GetNameSafe(Representation->GetRepresentationTexture()));
		Marker->SetStringField(TEXT("compassMaterial"), GetNameSafe(Representation->GetRepresentationCompassMaterial()));
		Marker->SetBoolField(TEXT("shownOnMap"), Representation->GetShouldShowOnMap());
		Marker->SetBoolField(TEXT("shownInCompass"), Representation->GetShouldShowInCompass());
		Reply->SetObjectField(TEXT("marker"), Marker);
	}
	Reply->SetNumberField(TEXT("reachMeters"), UseDistance / 100.0);
	Reply->SetBoolField(TEXT("areaReady"), IsAreaReady());
	TArray<FInventoryStack> Stacks;
	GetItems()->GetInventoryStacks(Stacks, false);
	TArray<FItemAmount> Totals;
	for (const auto& Stack : Stacks) Totals.Emplace(Stack.Item.GetItemClass(), Stack.NumItems);
	TArray<FInventoryStack> Summary;
	for (const auto& Line : McpInternal::MergeAmounts(Totals)) Summary.Emplace(Line.Amount, Line.ItemClass);
	Reply->SetArrayField(TEXT("inventory"), McpInternal::StacksToJson(Summary));
	Reply->SetNumberField(TEXT("inventorySlotsUsed"), Stacks.Num());
	DescribeQueue(*Reply);
	return Reply;
}

namespace McpInternal
{
	AMcpWorker* FindWorker(UWorld* World, const FString& Name)
	{
		if (!World || Name.IsEmpty()) return nullptr;
		for (TActorIterator<AMcpWorker> It(World); It; ++It)
		{
			if (It->GetWorkerName().Equals(Name, ESearchCase::IgnoreCase)) return *It;
		}
		return nullptr;
	}

	bool ReadWorkerName(const TSharedPtr<FJsonObject>& Args, FString& Name, const TCHAR* Field)
	{
		if (!Args->HasField(Field))
		{
			Name.Reset();
			return true;
		}
		return Args->TryGetStringField(Field, Name) && Name.Len() > 0 && Name.Len() <= 32
			&& Name == Name.TrimStartAndEnd() && !Name.Contains(TEXT("\n")) && !Name.Contains(TEXT("\r"));
	}

	TSharedRef<FJsonObject> WorkerPosition(const FVector& Position)
	{
		auto Reply = MakeShared<FJsonObject>();
		Reply->SetNumberField(TEXT("x"), Position.X / 100.0);
		Reply->SetNumberField(TEXT("y"), Position.Y / 100.0);
		Reply->SetNumberField(TEXT("z"), Position.Z / 100.0);
		return Reply;
	}
}

FMcpToolResult ToolSpawnWorker(const TSharedPtr<FJsonObject>& Args)
{
	FString Name, Icon = TEXT("person");
	if (!ReadWorkerIcon(Args, Icon)) return WorkerError(WorkerIconError());
	FVector At = FVector::ZeroVector;
	const bool bExplicit = Args->HasField(TEXT("x")) || Args->HasField(TEXT("y")) || Args->HasField(TEXT("z"));
	if (!McpInternal::ReadWorkerName(Args, Name, TEXT("name")) || Name.IsEmpty() || (bExplicit && !WorkerPoint(Args, At)))
		return WorkerError(TEXT("a name of 1 to 32 characters and either all or no coordinates are required"));

	FMcpToolResult Result = WorkerError(TEXT("no active pioneer"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AFGCharacterPlayer* Pioneer = World ? McpInternal::LocalCharacter(World) : nullptr;
		if (!Pioneer || !World->HasBegunPlay()) return;
		if (McpInternal::FindWorker(World, Name))
		{
			Result = WorkerError(TEXT("a worker with that name already exists"));
			return;
		}
		int32 Count = 0;
		for (TActorIterator<AMcpWorker> It(World); It; ++It) ++Count;
		const FWorkerCapacity Capacity(World);
		if (Count >= Capacity.Limit())
		{
			Result = WorkerError(FString::Printf(
				TEXT("worker limit is %d in Project Assembly phase %d (%s); the next phase adds %d workers"),
				Capacity.Limit(), Capacity.PhaseIndex, *Capacity.PhaseName, McpWorkerCapacity::WorkersPerPhase));
			return;
		}
		FActorSpawnParameters Params;
		Params.OverrideLevel = World->PersistentLevel;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::DontSpawnIfColliding;
		AMcpWorker* Worker = nullptr;
		if (bExplicit) Worker = World->SpawnActor<AMcpWorker>(At, FRotator::ZeroRotator, Params);
		else
		{
			TArray<FVector> Occupied;
			for (TActorIterator<AMcpWorker> It(World); It; ++It) Occupied.Add(It->GetActorLocation());
			for (int32 Sample = 0; Sample < 16 && !Worker; ++Sample)
			{
				const double Radians = (Sample % 8) * (2.0 * PI / 8.0);
				const double Radius = Sample < 8 ? 190.0 : 340.0;
				At = Pioneer->GetActorLocation() + FVector(FMath::Cos(Radians), FMath::Sin(Radians), 0) * Radius;
				if (!WorkerGround(World, nullptr, At, 100.0, 150.0)) continue;
				if (Occupied.ContainsByPredicate([&](const FVector& Position) { return FVector::DistSquared(Position, At) < FMath::Square(100.0); }))
					continue;
				Worker = World->SpawnActor<AMcpWorker>(At, FRotator::ZeroRotator, Params);
			}
		}
		if (!Worker)
		{
			Result = WorkerError(bExplicit ? TEXT("worker spawn point is obstructed")
				: TEXT("no clear ground near the pioneer; supply x,y,z"));
			return;
		}
		Worker->Initialize(Name, Icon, Pioneer);
		Result = {false, McpInternal::FinishJson(Worker->Describe())};
	});
	return Result;
}

FMcpToolResult ToolListWorkers()
{
	FMcpToolResult Result = WorkerError(TEXT("no active game world"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World) return;
		TArray<TSharedPtr<FJsonValue>> Workers;
		for (TActorIterator<AMcpWorker> It(World); It; ++It)
			Workers.Add(MakeShared<FJsonValueObject>(It->Describe()));
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetArrayField(TEXT("workers"), Workers);
		const FWorkerCapacity Capacity(World);
		Reply->SetNumberField(TEXT("phase"), Capacity.PhaseIndex);
		Reply->SetNumberField(TEXT("limit"), Capacity.Limit());
		Reply->SetNumberField(TEXT("nextLimit"), Capacity.Limit() + McpWorkerCapacity::WorkersPerPhase);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolDespawnWorker(const TSharedPtr<FJsonObject>& Args)
{
	FString Name;
	McpInternal::FWallet Storage;
	if (!McpInternal::ReadWorkerName(Args, Name, TEXT("name")) || Name.IsEmpty()
		|| !Storage.Read(Args, TEXT("refund_to"), TEXT("storage")) || Storage.Mode != TEXT("storage"))
		return WorkerError(TEXT("name and storage_x, storage_y, storage_z required"));

	FMcpToolResult Result = WorkerError(TEXT("worker or storage unavailable"));
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		AMcpWorker* Worker = McpInternal::FindWorker(World, Name);
		if (!Worker || !Storage.Resolve(World)) return;
		if (Worker->IsBusy())
		{
			Result = WorkerError(TEXT("cancel the active worker job before despawning"));
			return;
		}
		TArray<FInventoryStack> Contents;
		Worker->GetItems()->GetInventoryStacks(Contents, false);
		if (!Storage.Inventory->HasEnoughSpaceForStacks(Contents))
		{
			Result = WorkerError(TEXT("storage cannot hold all worker items"));
			return;
		}
		TArray<FInventoryStack> Added;
		for (FInventoryStack Stack : Contents)
		{
			const int32 Count = Storage.Inventory->AddStack(Stack);
			if (Count > 0)
			{
				Stack.NumItems = Count;
				Added.Add(Stack);
			}
		}
		int32 Total = 0;
		for (const FInventoryStack& Stack : Contents) Total += Stack.NumItems;
		for (const FInventoryStack& Stack : Added) Total -= Stack.NumItems;
		if (Total != 0 || !Worker->Destroy())
		{
			for (const FInventoryStack& Stack : Added) Storage.Inventory->Remove(Stack.Item.GetItemClass(), Stack.NumItems);
			Result = WorkerError(TEXT("worker could not be stored and removed"));
			return;
		}
		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetStringField(TEXT("despawned"), Name);
		Reply->SetArrayField(TEXT("stored"), McpInternal::StacksToJson(Added));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolWorkerMove(const TSharedPtr<FJsonObject>& Args)
{
	FString Name, Action = TEXT("start"), Mode = TEXT("walk");
	FVector At = FVector::ZeroVector;
	if (!McpInternal::ReadWorkerName(Args, Name) || Name.IsEmpty()
		|| (Args->HasField(TEXT("action")) && !Args->TryGetStringField(TEXT("action"), Action))
		|| (Args->HasField(TEXT("mode")) && !Args->TryGetStringField(TEXT("mode"), Mode))
		|| (Action != TEXT("start") && Action != TEXT("status") && Action != TEXT("cancel"))
		|| (Mode != TEXT("walk") && Mode != TEXT("jump"))
		|| (Action == TEXT("start") && !WorkerPoint(Args, At)))
		return WorkerError(TEXT("worker required; start requires x,y,z and accepts mode walk or jump"));

	FMcpToolResult Result = WorkerError(TEXT("worker unavailable"));
	McpInternal::RunOnGameThread([&]()
	{
		AMcpWorker* Worker = McpInternal::FindWorker(McpInternal::GetGameWorld(), Name);
		if (!Worker) return;
		if (Action == TEXT("start"))
		{
			if (Worker->IsBusy())
			{
				Result = WorkerError(TEXT("worker already has an active job"));
				return;
			}
			Worker->StartMove(At, Mode == TEXT("jump"));
		}
		else if (Action == TEXT("cancel")) Worker->StopMove(TEXT("cancelled"));
		Result = {false, McpInternal::FinishJson(Worker->DescribeMove())};
	});
	return Result;
}

FMcpToolResult ToolSetWorkerStatus(const TSharedPtr<FJsonObject>& Args)
{
	FString Name, Status, Icon;
	if (!ReadWorkerIcon(Args, Icon)) return WorkerError(WorkerIconError());
	const bool bSetText = Args->HasField(TEXT("text"));
	if (!McpInternal::ReadWorkerName(Args, Name) || Name.IsEmpty() || (!bSetText && Icon.IsEmpty())
		|| (bSetText && (!Args->TryGetStringField(TEXT("text"), Status) || Status.Len() > 80
			|| Status.Contains(TEXT("\n")) || Status.Contains(TEXT("\r")))))
		return WorkerError(TEXT("worker and either icon or a single line of text up to 80 characters required"));

	FMcpToolResult Result = WorkerError(TEXT("worker unavailable"));
	McpInternal::RunOnGameThread([&]()
	{
		AMcpWorker* Worker = McpInternal::FindWorker(McpInternal::GetGameWorld(), Name);
		if (!Worker) return;
		if (!Icon.IsEmpty() && !Worker->SetMarkerIcon(Icon))
		{
			Result = WorkerError(TEXT("the selected stock icon is unavailable in this game build"));
			return;
		}
		if (bSetText) Worker->SetStatus(Status);
		Result = {false, McpInternal::FinishJson(Worker->Describe())};
	});
	return Result;
}
