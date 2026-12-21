#include "McpWorkerMenu.h"

#include "McpTeleportMath.h"
#include "McpToolsInternal.h"
#include "McpWorker.h"

#include "Brushes/SlateColorBrush.h"
#include "Buildables/FGBuildableFactory.h"
#include "Buildables/FGBuildableTradingPost.h"
#include "Components/CapsuleComponent.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FGCharacterPlayer.h"
#include "FGPlayerController.h"
#include "Framework/Application/IInputProcessor.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/PlayerController.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "UI/FGGameUI.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	struct FMenuEntry
	{
		FString Name;
		FString Kind;      // "hub" or "worker"
		FString IconName;  // "hub" or worker marker icon name
		FString StatusText;
		FColor Color = FColor(242, 153, 74);
		UTexture2D* IconTexture = nullptr;
		double DistanceCm = -1.0;
		bool bAvailable = true;
	};

	bool IsPlayableWorld(UWorld* World)
	{
		if (!World || !World->HasBegunPlay()) return false;
		const AGameModeBase* GM = World->GetAuthGameMode();
		if (GM && GM->GetClass()->GetName().Contains(TEXT("Menu"))) return false;
		APlayerController* PC = World->GetFirstPlayerController();
		return PC && PC->GetPawn() != nullptr;
	}

	AFGBuildableTradingPost* FindHub(UWorld* World)
	{
		if (!World) return nullptr;
		for (TActorIterator<AFGBuildableTradingPost> It(World); It; ++It)
		{
			if (IsValid(*It)) return *It;
		}
		return nullptr;
	}

	bool IsPlayerInVehicle(AFGCharacterPlayer* Pioneer)
	{
		return Pioneer && McpInternal::ReflectObjectField(Pioneer, TEXT("mDrivenVehicle")) != nullptr;
	}

	bool HasOtherActiveUi(APlayerController* PC)
	{
		AFGPlayerController* FGPC = Cast<AFGPlayerController>(PC);
		if (!FGPC) return false;
		if (FGPC->IsPauseMenuOpen()) return true;
		if (UFGGameUI* GameUI = FGPC->GetGameUI())
		{
			if (FArrayProperty* StackProp = FindFProperty<FArrayProperty>(GameUI->GetClass(), TEXT("mInteractWidgetStack")))
			{
				FScriptArrayHelper Helper(StackProp, StackProp->ContainerPtrToValuePtr<void>(GameUI));
				if (Helper.Num() > 0) return true;
			}
		}
		return false;
	}

	bool IsTypingInEditableText()
	{
		if (!FSlateApplication::IsInitialized()) return false;
		const TSharedPtr<SWidget> Focused = FSlateApplication::Get().GetKeyboardFocusedWidget();
		if (!Focused.IsValid()) return false;
		const FString WidgetType = Focused->GetTypeAsString();
		return WidgetType.Contains(TEXT("EditableText"));
	}

	FString FormatDistance(double DistanceCm)
	{
		if (DistanceCm < 0.0) return TEXT("--");
		return UTF8_TO_TCHAR(McpTeleportMath::FormatDistanceMeters(DistanceCm).c_str());
	}

	TArray<FMenuEntry> GatherEntries(UWorld* World)
	{
		TArray<FMenuEntry> Entries;
		if (!World) return Entries;

		const APlayerController* PC = World->GetFirstPlayerController();
		const APawn* Pawn = PC ? PC->GetPawn() : nullptr;
		const FVector PlayerLoc = Pawn ? Pawn->GetActorLocation() : FVector::ZeroVector;
		const bool bHasPlayerLoc = Pawn != nullptr;

		// Pin HUB at the top of the list.
		FMenuEntry HubEntry;
		HubEntry.Name = TEXT("HUB");
		HubEntry.Kind = TEXT("hub");
		HubEntry.IconName = TEXT("hub");
		HubEntry.Color = FColor(242, 153, 74);
		if (AFGBuildableTradingPost* Hub = FindHub(World))
		{
			HubEntry.bAvailable = true;
			HubEntry.StatusText = TEXT("Trading Post");
			HubEntry.DistanceCm = bHasPlayerLoc ? FVector::Dist(PlayerLoc, Hub->GetActorLocation()) : -1.0;
			HubEntry.IconTexture = Hub->GetActorRepresentationTexture();
		}
		else
		{
			HubEntry.bAvailable = false;
			HubEntry.StatusText = TEXT("Not built yet");
			HubEntry.DistanceCm = -1.0;
		}
		Entries.Add(MoveTemp(HubEntry));

		TArray<AMcpWorker*> Workers;
		for (TActorIterator<AMcpWorker> It(World); It; ++It)
		{
			if (IsValid(*It) && !It->GetWorkerName().IsEmpty())
			{
				It->EnsureMarkerSlot();
				Workers.Add(*It);
			}
		}
		Workers.Sort([](const AMcpWorker& Left, const AMcpWorker& Right)
		{
			return Left.GetWorkerName().Compare(Right.GetWorkerName(), ESearchCase::IgnoreCase) < 0;
		});

		for (AMcpWorker* Worker : Workers)
		{
			FMenuEntry Entry;
			Entry.Name = Worker->GetWorkerName();
			Entry.Kind = TEXT("worker");
			Entry.IconName = Worker->GetMarkerIcon();
			Entry.StatusText = Worker->GetDisplayStatus();
			Entry.Color = Worker->GetMarkerColor();
			Entry.IconTexture = Worker->GetMarkerTexture();
			Entry.DistanceCm = bHasPlayerLoc ? FVector::Dist(PlayerLoc, Worker->GetActorLocation()) : -1.0;
			Entry.bAvailable = true;
			Entries.Add(MoveTemp(Entry));
		}

		return Entries;
	}

	TArray<TSharedPtr<FJsonValue>> EntriesToJson(const TArray<FMenuEntry>& Entries)
	{
		TArray<TSharedPtr<FJsonValue>> Arr;
		for (const FMenuEntry& E : Entries)
		{
			TSharedRef<FJsonObject> Obj = MakeShared<FJsonObject>();
			Obj->SetStringField(TEXT("name"), E.Name);
			Obj->SetStringField(TEXT("kind"), E.Kind);
			Obj->SetStringField(TEXT("icon"), E.IconName);
			Obj->SetStringField(TEXT("status"), E.StatusText);
			Obj->SetStringField(TEXT("color"), TEXT("#") + E.Color.ToHex().Left(6));
			Obj->SetBoolField(TEXT("available"), E.bAvailable);
			if (E.DistanceCm >= 0.0)
			{
				Obj->SetNumberField(TEXT("distanceMeters"), FMath::RoundToDouble((E.DistanceCm / 100.0) * 10.0) / 10.0);
				Obj->SetStringField(TEXT("distanceText"), FormatDistance(E.DistanceCm));
			}
			Arr.Add(MakeShared<FJsonValueObject>(Obj));
		}
		return Arr;
	}

	bool FindSafeTeleportSpot(
		UWorld* World,
		AFGCharacterPlayer* Pioneer,
		const FVector& TargetCenter,
		const FVector& TargetLookPoint,
		double PreferredYawDeg,
		const std::vector<double>& RadiiCm,
		double MinDistanceCm,
		const AActor* TargetActor,
		bool bIsHub,
		double HubBaseZ,
		const FBox& HubBounds,
		FVector& OutLocation,
		int32& OutPass)
	{
		float Radius = 42.0f;
		float HalfHeight = 92.0f;
		if (const UCapsuleComponent* Capsule = Pioneer->GetCapsuleComponent())
		{
			Radius = FMath::Max(Capsule->GetScaledCapsuleRadius(), 30.0f);
			HalfHeight = FMath::Max(Capsule->GetScaledCapsuleHalfHeight(), 60.0f);
		}
		const double EyeOffsetZ = Pioneer->BaseEyeHeight > 10.0f ? static_cast<double>(Pioneer->BaseEyeHeight) : 64.0;
		const FCollisionShape TestCapsule = FCollisionShape::MakeCapsule(Radius + 6.0f, FMath::Max(HalfHeight - 2.0f, 10.0f));

		TArray<const AActor*> AllWorkers;
		TArray<FVector> OtherWorkerLocations;
		for (TActorIterator<AMcpWorker> It(World); It; ++It)
		{
			if (!IsValid(*It)) continue;
			AllWorkers.Add(*It);
			if (*It != TargetActor) OtherWorkerLocations.Add(It->GetActorLocation());
		}

		const auto Offsets = McpTeleportMath::GenerateRingOffsets(RadiiCm, PreferredYawDeg, 16);

		FCollisionQueryParams GroundQuery(SCENE_QUERY_STAT(McpTeleportGround), false, Pioneer);
		for (const AActor* W : AllWorkers) GroundQuery.AddIgnoredActor(W);

		FCollisionQueryParams OverlapQuery(SCENE_QUERY_STAT(McpTeleportOverlap), false, Pioneer);

		FCollisionQueryParams LosQuery(SCENE_QUERY_STAT(McpTeleportLos), false, Pioneer);
		for (const AActor* W : AllWorkers) LosQuery.AddIgnoredActor(W);

		const FBox ExpandedHubBox = HubBounds.ExpandBy(150.0);

		auto IsOnFactoryOrHub = [&](const AActor* HitActor) -> bool
		{
			if (!HitActor) return false;
			if (Cast<AFGBuildableFactory>(HitActor) != nullptr) return true;
			if (bIsHub && TargetActor)
			{
				if (HitActor == TargetActor || HitActor->GetAttachParentActor() == TargetActor) return true;
			}
			return false;
		};

		for (int32 Pass = 1; Pass <= 3; ++Pass)
		{
			const double ProbeUp = (Pass == 1) ? 240.0 : 450.0;
			const double ProbeDown = (Pass == 1) ? 350.0 : 650.0;
			const bool bRejectMachineFloor = (Pass <= 2);
			const double ReferenceZ = bIsHub ? HubBaseZ : TargetCenter.Z;

			for (const auto& Off : Offsets)
			{
				const FVector TraceStart(TargetCenter.X + Off.Dx, TargetCenter.Y + Off.Dy, ReferenceZ + ProbeUp);
				const FVector TraceEnd(TargetCenter.X + Off.Dx, TargetCenter.Y + Off.Dy, ReferenceZ - ProbeDown);

				FHitResult GroundHit;
				if (!World->LineTraceSingleByChannel(GroundHit, TraceStart, TraceEnd, ECC_Visibility, GroundQuery)) continue;
				if (GroundHit.bStartPenetrating || GroundHit.ImpactNormal.Z < 0.7f) continue;

				if (bRejectMachineFloor && IsOnFactoryOrHub(GroundHit.GetActor())) continue;

				const FVector Candidate(
					TargetCenter.X + Off.Dx,
					TargetCenter.Y + Off.Dy,
					GroundHit.ImpactPoint.Z + HalfHeight + 4.0);

				if (bIsHub)
				{
					if (Pass == 1 && FMath::Abs(Candidate.Z - (HubBaseZ + HalfHeight)) > 220.0) continue;
					if (Pass == 2 && Candidate.Z > HubBaseZ + 350.0) continue;
				}

				const McpTeleportMath::FVec3 CandV{Candidate.X, Candidate.Y, Candidate.Z};
				const McpTeleportMath::FVec3 TargV{TargetCenter.X, TargetCenter.Y, TargetCenter.Z};
				if (!McpTeleportMath::IsFarEnoughFromTarget(CandV, TargV, MinDistanceCm)) continue;

				bool bTooCloseToOtherWorker = false;
				for (const FVector& Other : OtherWorkerLocations)
				{
					if (FVector::Dist2D(Candidate, Other) < McpTeleportMath::OtherWorkerClearanceCm
						&& FMath::Abs(Candidate.Z - Other.Z) < 220.0)
					{
						bTooCloseToOtherWorker = true;
						break;
					}
				}
				if (bTooCloseToOtherWorker) continue;

				if (World->OverlapBlockingTestByProfile(Candidate, FQuat::Identity, TEXT("Pawn"), TestCapsule, OverlapQuery))
					continue;

				// For the HUB, avoid landing underneath the HUB's deck/overhang in Pass 1 & 2.
				if (bIsHub && Pass <= 2)
				{
					FHitResult OverheadHit;
					if (World->LineTraceSingleByChannel(OverheadHit, Candidate, Candidate + FVector(0.0, 0.0, 500.0),
						ECC_Visibility, GroundQuery))
					{
						continue;
					}
				}

				const FVector Eyes = Candidate + FVector(0.0, 0.0, EyeOffsetZ);
				if (Pass == 1)
				{
					FHitResult LosHit;
					if (World->LineTraceSingleByChannel(LosHit, Eyes, TargetLookPoint, ECC_Visibility, LosQuery))
					{
						if (bIsHub)
						{
							// Seeing any part of the HUB itself counts as clear line of sight.
							if (!ExpandedHubBox.IsInsideOrOn(LosHit.ImpactPoint)) continue;
						}
						else
						{
							// Allow a tiny tolerance only if the ray gets right next to the worker.
							if (FVector::Dist(LosHit.ImpactPoint, TargetLookPoint) > 90.0) continue;
						}
					}
				}
				else if (Pass == 2)
				{
					// Even when direct sightline is partially blocked, never drop the player staring into a wall < 2 m away.
					FHitResult ForwardHit;
					const FVector Dir = (TargetLookPoint - Eyes).GetSafeNormal();
					if (!Dir.IsNearlyZero()
						&& World->LineTraceSingleByChannel(ForwardHit, Eyes, Eyes + Dir * 200.0, ECC_Visibility, LosQuery))
					{
						continue;
					}
				}

				OutLocation = Candidate;
				OutPass = Pass;
				return true;
			}
		}

		return false;
	}

	class SWorkerTeleportMenu : public SCompoundWidget
	{
	public:
		DECLARE_DELEGATE_OneParam(FOnSelectDestination, const FString& /*TargetName*/);

		SLATE_BEGIN_ARGS(SWorkerTeleportMenu) {}
			SLATE_EVENT(FSimpleDelegate, OnCloseRequested)
			SLATE_EVENT(FSimpleDelegate, OnRefreshRequested)
			SLATE_EVENT(FOnSelectDestination, OnSelectDestination)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			OnCloseRequested = InArgs._OnCloseRequested;
			OnRefreshRequested = InArgs._OnRefreshRequested;
			OnSelectDestination = InArgs._OnSelectDestination;

			RowButtonStyle = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("Button");
			RowButtonStyle.SetNormal(FSlateColorBrush(FLinearColor(0.11f, 0.14f, 0.19f, 0.96f)));
			RowButtonStyle.SetHovered(FSlateColorBrush(FLinearColor(0.18f, 0.23f, 0.32f, 1.0f)));
			RowButtonStyle.SetPressed(FSlateColorBrush(FLinearColor(0.25f, 0.32f, 0.44f, 1.0f)));
			RowButtonStyle.SetDisabled(FSlateColorBrush(FLinearColor(0.08f, 0.10f, 0.13f, 0.65f)));
			RowButtonStyle.SetNormalPadding(FMargin(12.f, 9.f));
			RowButtonStyle.SetPressedPadding(FMargin(12.f, 9.f));

			HubButtonStyle = RowButtonStyle;
			HubButtonStyle.SetNormal(FSlateColorBrush(FLinearColor(0.16f, 0.13f, 0.10f, 0.96f)));
			HubButtonStyle.SetHovered(FSlateColorBrush(FLinearColor(0.26f, 0.19f, 0.13f, 1.0f)));
			HubButtonStyle.SetPressed(FSlateColorBrush(FLinearColor(0.34f, 0.24f, 0.15f, 1.0f)));

			ActionButtonStyle = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("Button");
			ActionButtonStyle.SetNormal(FSlateColorBrush(FLinearColor(0.16f, 0.20f, 0.27f, 1.0f)));
			ActionButtonStyle.SetHovered(FSlateColorBrush(FLinearColor(0.24f, 0.30f, 0.40f, 1.0f)));
			ActionButtonStyle.SetPressed(FSlateColorBrush(FLinearColor(0.30f, 0.37f, 0.49f, 1.0f)));
			ActionButtonStyle.SetNormalPadding(FMargin(10.f, 5.f));
			ActionButtonStyle.SetPressedPadding(FMargin(10.f, 5.f));

			const FSlateFontInfo TitleFont = FCoreStyle::GetDefaultFontStyle("Bold", 15);
			const FSlateFontInfo SubtitleFont = FCoreStyle::GetDefaultFontStyle("Regular", 10);
			const FSlateFontInfo ButtonFont = FCoreStyle::GetDefaultFontStyle("Bold", 10);

			ChildSlot
			[
				SNew(SOverlay)
				+ SOverlay::Slot()
				.HAlign(HAlign_Fill)
				.VAlign(VAlign_Fill)
				[
					SNew(SBorder)
					.BorderImage(&BackdropBrush)
					.OnMouseButtonDown_Lambda([this](const FGeometry&, const FPointerEvent&)
					{
						OnCloseRequested.ExecuteIfBound();
						return FReply::Handled();
					})
				]
				+ SOverlay::Slot()
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				.Padding(FMargin(24.f))
				[
					SNew(SBox)
					.WidthOverride(560.f)
					.MaxDesiredHeight(680.f)
					[
						SNew(SBorder)
						.BorderImage(&PanelBorderBrush)
						.Padding(FMargin(2.f))
						.OnMouseButtonDown_Lambda([](const FGeometry&, const FPointerEvent&) { return FReply::Handled(); })
						[
							SNew(SBorder)
							.BorderImage(&PanelBgBrush)
							.Padding(FMargin(0.f))
							[
								SNew(SVerticalBox)
								// Top FICSIT orange accent bar
								+ SVerticalBox::Slot()
								.AutoHeight()
								[
									SNew(SBox)
									.HeightOverride(4.f)
									[
										SNew(SBorder)
										.BorderImage(&AccentBrush)
									]
								]
								// Header
								+ SVerticalBox::Slot()
								.AutoHeight()
								[
									SNew(SBorder)
									.BorderImage(&HeaderBgBrush)
									.Padding(FMargin(16.f, 12.f))
									[
										SNew(SHorizontalBox)
										+ SHorizontalBox::Slot()
										.FillWidth(1.f)
										.VAlign(VAlign_Center)
										[
											SNew(SVerticalBox)
											+ SVerticalBox::Slot()
											.AutoHeight()
											[
												SNew(STextBlock)
												.Text(FText::FromString(TEXT("WORKER TELEPORT")))
												.Font(TitleFont)
												.ColorAndOpacity(FLinearColor(0.97f, 0.65f, 0.34f, 1.f))
											]
											+ SVerticalBox::Slot()
											.AutoHeight()
											.Padding(FMargin(0.f, 2.f, 0.f, 0.f))
											[
												SAssignNew(SubtitleText, STextBlock)
												.Text(FText::FromString(TEXT("Press F8 or Esc to close")))
												.Font(SubtitleFont)
												.ColorAndOpacity(FLinearColor(0.68f, 0.74f, 0.82f, 1.f))
											]
										]
										+ SHorizontalBox::Slot()
										.AutoWidth()
										.VAlign(VAlign_Center)
										.Padding(FMargin(8.f, 0.f, 0.f, 0.f))
										[
											SNew(SButton)
											.ButtonStyle(&ActionButtonStyle)
											.OnClicked_Lambda([this]()
											{
												OnRefreshRequested.ExecuteIfBound();
												return FReply::Handled();
											})
											[
												SNew(STextBlock)
												.Text(FText::FromString(TEXT("Refresh")))
												.Font(ButtonFont)
												.ColorAndOpacity(FLinearColor(0.88f, 0.92f, 0.97f, 1.f))
											]
										]
										+ SHorizontalBox::Slot()
										.AutoWidth()
										.VAlign(VAlign_Center)
										.Padding(FMargin(8.f, 0.f, 0.f, 0.f))
										[
											SNew(SButton)
											.ButtonStyle(&ActionButtonStyle)
											.OnClicked_Lambda([this]()
											{
												OnCloseRequested.ExecuteIfBound();
												return FReply::Handled();
											})
											[
												SNew(STextBlock)
												.Text(FText::FromString(TEXT("Close")))
												.Font(ButtonFont)
												.ColorAndOpacity(FLinearColor(0.97f, 0.72f, 0.45f, 1.f))
											]
										]
									]
								]
								// Optional feedback banner
								+ SVerticalBox::Slot()
								.AutoHeight()
								[
									SAssignNew(ErrorContainer, SBorder)
									.BorderImage(&ErrorBgBrush)
									.Padding(FMargin(16.f, 8.f))
									.Visibility(EVisibility::Collapsed)
									[
										SAssignNew(ErrorText, STextBlock)
										.Font(SubtitleFont)
										.AutoWrapText(true)
										.ColorAndOpacity(FLinearColor(1.f, 0.88f, 0.88f, 1.f))
									]
								]
								// Scrollable destination list
								+ SVerticalBox::Slot()
								.FillHeight(1.f)
								.Padding(FMargin(12.f, 10.f))
								[
									SAssignNew(ListBox, SScrollBox)
								]
								// Footer
								+ SVerticalBox::Slot()
								.AutoHeight()
								[
									SNew(SBorder)
									.BorderImage(&HeaderBgBrush)
									.Padding(FMargin(16.f, 8.f))
									[
										SNew(STextBlock)
										.Text(FText::FromString(TEXT("Click any destination to teleport beside it facing the target. Workers keep running.")))
										.Font(SubtitleFont)
										.ColorAndOpacity(FLinearColor(0.60f, 0.67f, 0.76f, 1.f))
									]
								]
							]
						]
					]
				]
			];
		}

		virtual bool SupportsKeyboardFocus() const override { return true; }

		virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override
		{
			const FKey Key = InKeyEvent.GetKey();
			if (!InKeyEvent.IsRepeat() && (Key == EKeys::Escape || Key == EKeys::F8))
			{
				OnCloseRequested.ExecuteIfBound();
				return FReply::Handled();
			}
			return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
		}

		void SetError(const FString& Message)
		{
			if (!ErrorContainer.IsValid() || !ErrorText.IsValid()) return;
			if (Message.IsEmpty())
			{
				ErrorContainer->SetVisibility(EVisibility::Collapsed);
				ErrorText->SetText(FText::GetEmpty());
			}
			else
			{
				ErrorText->SetText(FText::FromString(Message));
				ErrorContainer->SetVisibility(EVisibility::Visible);
			}
		}

		void Populate(const TArray<FMenuEntry>& Entries)
		{
			if (!ListBox.IsValid()) return;
			ListBox->ClearChildren();
			IconBrushes.Reset();
			HeldTextures.Reset();

			int32 WorkerCount = 0;
			for (const FMenuEntry& E : Entries)
			{
				if (E.Kind == TEXT("worker")) ++WorkerCount;
			}
			if (SubtitleText.IsValid())
			{
				const FString CountLabel = (WorkerCount == 1)
					? TEXT("1 live worker  |  F8 or Esc to close")
					: FString::Printf(TEXT("%d live workers  |  F8 or Esc to close"), WorkerCount);
				SubtitleText->SetText(FText::FromString(CountLabel));
			}

			const FSlateFontInfo NameFont = FCoreStyle::GetDefaultFontStyle("Bold", 13);
			const FSlateFontInfo TagFont = FCoreStyle::GetDefaultFontStyle("Bold", 9);
			const FSlateFontInfo StatusFont = FCoreStyle::GetDefaultFontStyle("Regular", 10);
			const FSlateFontInfo DistFont = FCoreStyle::GetDefaultFontStyle("Bold", 12);

			for (int32 Index = 0; Index < Entries.Num(); ++Index)
			{
				const FMenuEntry& Entry = Entries[Index];
				const bool bIsHub = Entry.Kind == TEXT("hub");
				const FString TargetName = Entry.Name;
				const FLinearColor AccentColor(Entry.Color);

				TSharedRef<SWidget> IconWidget = SNullWidget::NullWidget;
				if (Entry.IconTexture)
				{
					HeldTextures.Emplace(Entry.IconTexture);
					TSharedPtr<FSlateBrush> Brush = MakeShared<FSlateBrush>();
					Brush->SetResourceObject(Entry.IconTexture);
					Brush->ImageSize = FVector2D(22.0, 22.0);
					Brush->DrawAs = ESlateBrushDrawType::Image;
					Brush->TintColor = FSlateColor(AccentColor);
					IconBrushes.Add(Brush);

					IconWidget = SNew(SImage)
						.Image(Brush.Get());
				}
				else
				{
					TSharedPtr<FSlateBrush> Swatch = MakeShared<FSlateColorBrush>(AccentColor);
					IconBrushes.Add(Swatch);
					IconWidget = SNew(SBox)
						.WidthOverride(14.f)
						.HeightOverride(14.f)
						[
							SNew(SBorder)
							.BorderImage(Swatch.Get())
						];
				}

				const FString TagText = bIsHub ? TEXT("HUB") : Entry.IconName.ToUpper();
				const FString DistLabel = Entry.bAvailable ? FormatDistance(Entry.DistanceCm) : TEXT("--");
				const FString ClippedStatus = Entry.StatusText.Len() > 64
					? Entry.StatusText.Left(61) + TEXT("...")
					: Entry.StatusText;

				ListBox->AddSlot()
				.Padding(FMargin(0.f, 0.f, 0.f, 6.f))
				[
					SNew(SButton)
					.ButtonStyle(bIsHub ? &HubButtonStyle : &RowButtonStyle)
					.IsEnabled(Entry.bAvailable)
					.OnClicked_Lambda([this, TargetName]()
					{
						OnSelectDestination.ExecuteIfBound(TargetName);
						return FReply::Handled();
					})
					[
						SNew(SHorizontalBox)
						// Colored marker icon box
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(FMargin(0.f, 0.f, 12.f, 0.f))
						[
							SNew(SBox)
							.WidthOverride(34.f)
							.HeightOverride(34.f)
							[
								SNew(SBorder)
								.BorderImage(&IconBgBrush)
								.HAlign(HAlign_Center)
								.VAlign(VAlign_Center)
								.Padding(FMargin(4.f))
								[
									IconWidget
								]
							]
						]
						// Name, role tag, and status line
						+ SHorizontalBox::Slot()
						.FillWidth(1.f)
						.VAlign(VAlign_Center)
						[
							SNew(SVerticalBox)
							+ SVerticalBox::Slot()
							.AutoHeight()
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								[
									SNew(STextBlock)
									.Text(FText::FromString(Entry.Name))
									.Font(NameFont)
									.ColorAndOpacity(Entry.bAvailable
										? FLinearColor(0.96f, 0.97f, 0.99f, 1.f)
										: FLinearColor(0.55f, 0.58f, 0.64f, 1.f))
								]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								.Padding(FMargin(8.f, 0.f, 0.f, 0.f))
								[
									SNew(STextBlock)
									.Text(FText::FromString(FString::Printf(TEXT("[%s]"), *TagText)))
									.Font(TagFont)
									.ColorAndOpacity(AccentColor)
								]
							]
							+ SVerticalBox::Slot()
							.AutoHeight()
							.Padding(FMargin(0.f, 2.f, 0.f, 0.f))
							[
								SNew(STextBlock)
								.Text(FText::FromString(ClippedStatus))
								.Font(StatusFont)
								.ColorAndOpacity(FLinearColor(0.70f, 0.76f, 0.84f, 1.f))
							]
						]
						// Distance right-aligned
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(FMargin(12.f, 0.f, 2.f, 0.f))
						[
							SNew(STextBlock)
							.Text(FText::FromString(DistLabel))
							.Font(DistFont)
							.ColorAndOpacity(bIsHub
								? FLinearColor(0.97f, 0.65f, 0.34f, 1.f)
								: FLinearColor(0.84f, 0.90f, 0.97f, 1.f))
						]
					]
				];

				if (bIsHub && WorkerCount > 0)
				{
					ListBox->AddSlot()
					.Padding(FMargin(0.f, 2.f, 0.f, 8.f))
					[
						SNew(SBox)
						.HeightOverride(1.f)
						[
							SNew(SBorder)
							.BorderImage(&DividerBrush)
						]
					];
				}
			}

			if (WorkerCount == 0)
			{
				ListBox->AddSlot()
				.Padding(FMargin(8.f, 12.f))
				[
					SNew(STextBlock)
					.Text(FText::FromString(TEXT("No live workers in this world.")))
					.Font(StatusFont)
					.ColorAndOpacity(FLinearColor(0.62f, 0.68f, 0.76f, 1.f))
				];
			}
		}

	private:
		FSimpleDelegate OnCloseRequested;
		FSimpleDelegate OnRefreshRequested;
		FOnSelectDestination OnSelectDestination;

		FSlateColorBrush BackdropBrush{FLinearColor(0.01f, 0.015f, 0.025f, 0.55f)};
		FSlateColorBrush PanelBorderBrush{FLinearColor(0.20f, 0.24f, 0.31f, 0.98f)};
		FSlateColorBrush PanelBgBrush{FLinearColor(0.07f, 0.09f, 0.12f, 0.97f)};
		FSlateColorBrush HeaderBgBrush{FLinearColor(0.10f, 0.125f, 0.17f, 1.0f)};
		FSlateColorBrush AccentBrush{FLinearColor(0.95f, 0.60f, 0.29f, 1.0f)};
		FSlateColorBrush DividerBrush{FLinearColor(0.22f, 0.26f, 0.34f, 0.9f)};
		FSlateColorBrush IconBgBrush{FLinearColor(0.05f, 0.065f, 0.09f, 1.0f)};
		FSlateColorBrush ErrorBgBrush{FLinearColor(0.38f, 0.10f, 0.10f, 0.95f)};

		FButtonStyle RowButtonStyle;
		FButtonStyle HubButtonStyle;
		FButtonStyle ActionButtonStyle;

		TSharedPtr<STextBlock> SubtitleText;
		TSharedPtr<SBorder> ErrorContainer;
		TSharedPtr<STextBlock> ErrorText;
		TSharedPtr<SScrollBox> ListBox;
		TArray<TSharedPtr<FSlateBrush>> IconBrushes;
		TArray<TStrongObjectPtr<UTexture2D>> HeldTextures;
	};

	class FMcpWorkerMenuInputProcessor;

	struct FMenuState
	{
		TSharedPtr<SWorkerTeleportMenu> Widget;
		TSharedPtr<FMcpWorkerMenuInputProcessor> InputProcessor;
		TWeakObjectPtr<UWorld> OpenWorld;
		TWeakObjectPtr<UGameViewportClient> Viewport;
		FTSTicker::FDelegateHandle TickerHandle;
		FDelegateHandle WorldTearDownHandle;
		bool bSwallowF8Up = false;
		bool bSwallowEscUp = false;
	};

	FMenuState& State()
	{
		static FMenuState Instance;
		return Instance;
	}

	void HandleDestinationClicked(const FString& TargetName)
	{
		UWorld* World = McpInternal::GetGameWorld();
		const McpWorkerMenu::FTeleportResult Res = McpWorkerMenu::TeleportPlayerToTarget(World, TargetName);
		if (Res.bSuccess)
		{
			McpWorkerMenu::Close();
		}
		else if (State().Widget.IsValid())
		{
			State().Widget->SetError(Res.Error);
			State().Widget->Populate(GatherEntries(World));
		}
	}

	void HandleRefreshClicked()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (State().Widget.IsValid() && IsPlayableWorld(World))
		{
			State().Widget->SetError(FString());
			State().Widget->Populate(GatherEntries(World));
		}
	}

	class FMcpWorkerMenuInputProcessor : public IInputProcessor
	{
	public:
		virtual void Tick(const float DeltaTime, FSlateApplication& SlateApp, TSharedRef<ICursor> Cursor) override
		{
			if (McpWorkerMenu::IsOpen())
			{
				UWorld* CurrentWorld = McpInternal::GetGameWorld();
				if (!CurrentWorld || State().OpenWorld.Get() != CurrentWorld || !IsPlayableWorld(CurrentWorld))
				{
					McpWorkerMenu::Close();
				}
			}
		}

		virtual bool HandleKeyDownEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override
		{
			const FKey Key = InKeyEvent.GetKey();
			if (McpWorkerMenu::IsOpen())
			{
				if (!InKeyEvent.IsRepeat() && Key == EKeys::Escape)
				{
					State().bSwallowEscUp = true;
					McpWorkerMenu::Close();
					return true;
				}
				if (!InKeyEvent.IsRepeat() && Key == EKeys::F8
					&& !InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown()
					&& !InKeyEvent.IsShiftDown() && !InKeyEvent.IsCommandDown())
				{
					State().bSwallowF8Up = true;
					McpWorkerMenu::Close();
					return true;
				}
				return false;
			}

			if (!InKeyEvent.IsRepeat() && Key == EKeys::F8
				&& !InKeyEvent.IsControlDown() && !InKeyEvent.IsAltDown()
				&& !InKeyEvent.IsShiftDown() && !InKeyEvent.IsCommandDown())
			{
				if (IsTypingInEditableText()) return false;
				UWorld* World = McpInternal::GetGameWorld();
				if (!IsPlayableWorld(World)) return false;
				if (APlayerController* PC = World->GetFirstPlayerController())
				{
					if (AFGPlayerController* FGPC = Cast<AFGPlayerController>(PC))
					{
						if (FGPC->IsPauseMenuOpen()) return false;
					}
				}
				if (McpWorkerMenu::Open())
				{
					State().bSwallowF8Up = true;
					return true;
				}
			}
			return false;
		}

		virtual bool HandleKeyUpEvent(FSlateApplication& SlateApp, const FKeyEvent& InKeyEvent) override
		{
			const FKey Key = InKeyEvent.GetKey();
			if (Key == EKeys::F8 && State().bSwallowF8Up)
			{
				State().bSwallowF8Up = false;
				return true;
			}
			if (Key == EKeys::Escape && State().bSwallowEscUp)
			{
				State().bSwallowEscUp = false;
				return true;
			}
			return false;
		}
	};

	bool TryRegisterInputProcessor()
	{
		if (State().InputProcessor.IsValid()) return true;
		if (!FSlateApplication::IsInitialized()) return false;
		State().InputProcessor = MakeShared<FMcpWorkerMenuInputProcessor>();
		FSlateApplication::Get().RegisterInputPreProcessor(State().InputProcessor, 0);
		return true;
	}
}

namespace McpWorkerMenu
{
	void Startup()
	{
		if (!State().WorldTearDownHandle.IsValid())
		{
			State().WorldTearDownHandle = FWorldDelegates::OnWorldBeginTearDown.AddLambda([](UWorld* World)
			{
				if (IsOpen() && State().OpenWorld.Get() == World)
				{
					Close();
				}
			});
		}
		if (!TryRegisterInputProcessor() && !State().TickerHandle.IsValid())
		{
			State().TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
				FTickerDelegate::CreateLambda([](float) -> bool
				{
					if (TryRegisterInputProcessor())
					{
						State().TickerHandle.Reset();
						return false;
					}
					return true;
				}), 0.25f);
		}
	}

	void Shutdown()
	{
		Close();
		if (State().TickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(State().TickerHandle);
			State().TickerHandle.Reset();
		}
		if (State().WorldTearDownHandle.IsValid())
		{
			FWorldDelegates::OnWorldBeginTearDown.Remove(State().WorldTearDownHandle);
			State().WorldTearDownHandle.Reset();
		}
		if (State().InputProcessor.IsValid())
		{
			if (FSlateApplication::IsInitialized())
			{
				FSlateApplication::Get().UnregisterInputPreProcessor(State().InputProcessor);
			}
			State().InputProcessor.Reset();
		}
	}

	bool IsOpen()
	{
		return State().Widget.IsValid();
	}

	bool Open()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!IsPlayableWorld(World) || !GEngine || !GEngine->GameViewport) return false;
		APlayerController* PC = World->GetFirstPlayerController();
		if (!PC) return false;

		if (State().Widget.IsValid())
		{
			State().Widget->SetError(FString());
			State().Widget->Populate(GatherEntries(World));
			return true;
		}

		TSharedRef<SWorkerTeleportMenu> Menu = SNew(SWorkerTeleportMenu)
			.OnCloseRequested(FSimpleDelegate::CreateStatic(&Close))
			.OnRefreshRequested(FSimpleDelegate::CreateStatic(&HandleRefreshClicked))
			.OnSelectDestination(SWorkerTeleportMenu::FOnSelectDestination::CreateStatic(&HandleDestinationClicked));

		Menu->Populate(GatherEntries(World));

		UGameViewportClient* Viewport = GEngine->GameViewport;
		Viewport->AddViewportWidgetContent(Menu, 500);

		State().Widget = Menu;
		State().OpenWorld = World;
		State().Viewport = Viewport;

		PC->FlushPressedKeys();
		FInputModeUIOnly InputMode;
		InputMode.SetWidgetToFocus(Menu);
		InputMode.SetLockMouseToViewportBehavior(EMouseLockMode::DoNotLock);
		PC->SetInputMode(InputMode);
		PC->SetShowMouseCursor(true);

		return true;
	}

	void Close()
	{
		if (!State().Widget.IsValid()) return;

		if (UGameViewportClient* Viewport = State().Viewport.Get())
		{
			Viewport->RemoveViewportWidgetContent(State().Widget.ToSharedRef());
		}
		else if (GEngine && GEngine->GameViewport)
		{
			GEngine->GameViewport->RemoveViewportWidgetContent(State().Widget.ToSharedRef());
		}

		UWorld* World = State().OpenWorld.Get();
		if (!World) World = McpInternal::GetGameWorld();

		State().Widget.Reset();
		State().OpenWorld.Reset();
		State().Viewport.Reset();

		if (World && IsPlayableWorld(World))
		{
			if (APlayerController* PC = World->GetFirstPlayerController())
			{
				if (!HasOtherActiveUi(PC))
				{
					FInputModeGameOnly GameMode;
					PC->SetInputMode(GameMode);
					PC->SetShowMouseCursor(false);
					if (FSlateApplication::IsInitialized())
					{
						FSlateApplication::Get().SetAllUserFocusToGameViewport();
					}
				}
			}
		}
	}

	bool Toggle()
	{
		if (IsOpen())
		{
			Close();
			return false;
		}
		return Open();
	}

	FTeleportResult TeleportPlayerToTarget(UWorld* World, const FString& TargetName)
	{
		FTeleportResult Out;
		if (!World || !IsPlayableWorld(World))
		{
			Out.Error = TEXT("no active playable world");
			return Out;
		}
		APlayerController* PC = World->GetFirstPlayerController();
		AFGCharacterPlayer* Pioneer = McpInternal::LocalCharacter(World);
		if (!PC || !Pioneer || PC->GetPawn() != Pioneer || IsPlayerInVehicle(Pioneer))
		{
			Out.Error = TEXT("exit vehicle before teleporting");
			return Out;
		}

		const FString Trimmed = TargetName.TrimStartAndEnd();
		if (Trimmed.IsEmpty())
		{
			Out.Error = TEXT("destination name required");
			return Out;
		}

		const bool bIsHub = McpTeleportMath::IsHubTargetName(TCHAR_TO_UTF8(*Trimmed));
		FVector TargetCenter = FVector::ZeroVector;
		FVector TargetLookPoint = FVector::ZeroVector;
		double PreferredYawDeg = 0.0;
		std::vector<double> RadiiCm;
		double MinDistanceCm = McpTeleportMath::SafeMinWorkerDistanceCm;
		const AActor* TargetActor = nullptr;
		double HubBaseZ = 0.0;
		FBox HubBounds(ForceInit);

		if (bIsHub)
		{
			AFGBuildableTradingPost* Hub = FindHub(World);
			if (!Hub)
			{
				Out.Error = TEXT("HUB is not built yet");
				return Out;
			}
			FVector HubOrigin, HubExtent;
			Hub->GetActorBounds(true, HubOrigin, HubExtent);
			HubBounds = FBox::BuildAABB(HubOrigin, HubExtent);
			HubBaseZ = Hub->GetActorLocation().Z;
			TargetCenter = FVector(HubOrigin.X, HubOrigin.Y, HubBaseZ);
			TargetLookPoint = FVector(HubOrigin.X, HubOrigin.Y, HubBaseZ + 200.0);
			PreferredYawDeg = Hub->GetActorRotation().Yaw;
			const double MinExt = FMath::Min(HubExtent.X, HubExtent.Y);
			const double MaxExt = FMath::Max(HubExtent.X, HubExtent.Y);
			RadiiCm = McpTeleportMath::HubRingsCm(MinExt, MaxExt);
			MinDistanceCm = McpTeleportMath::SafeMinWorkerDistanceCm;
			TargetActor = Hub;
			Out.TargetName = TEXT("HUB");
			Out.TargetKind = TEXT("hub");
		}
		else
		{
			AMcpWorker* Worker = McpInternal::FindWorker(World, Trimmed);
			if (!Worker)
			{
				Out.Error = FString::Printf(TEXT("no live worker named '%s'"), *Trimmed);
				return Out;
			}
			TargetCenter = Worker->GetActorLocation();
			TargetLookPoint = Worker->GetEyes();
			PreferredYawDeg = Worker->GetActorRotation().Yaw;
			RadiiCm = McpTeleportMath::WorkerRingsCm();
			MinDistanceCm = McpTeleportMath::SafeMinWorkerDistanceCm;
			TargetActor = Worker;
			Out.TargetName = Worker->GetWorkerName();
			Out.TargetKind = TEXT("worker");
		}

		FVector SafeSpot = FVector::ZeroVector;
		int32 PassUsed = 0;
		if (!FindSafeTeleportSpot(World, Pioneer, TargetCenter, TargetLookPoint, PreferredYawDeg,
			RadiiCm, MinDistanceCm, TargetActor, bIsHub, HubBaseZ, HubBounds, SafeSpot, PassUsed))
		{
			Out.Error = FString::Printf(TEXT("no clear ground found near %s"), *Out.TargetName);
			return Out;
		}

		const double EyeOffsetZ = Pioneer->BaseEyeHeight > 10.0f ? static_cast<double>(Pioneer->BaseEyeHeight) : 64.0;
		const McpTeleportMath::FVec3 FromEyes{SafeSpot.X, SafeSpot.Y, SafeSpot.Z + EyeOffsetZ};
		const McpTeleportMath::FVec3 LookAt{TargetLookPoint.X, TargetLookPoint.Y, TargetLookPoint.Z};
		const McpTeleportMath::FRot2 Facing = McpTeleportMath::FacingRotation(FromEyes, LookAt);
		const FRotator ControlRot(static_cast<float>(Facing.PitchDeg), static_cast<float>(Facing.YawDeg), 0.0f);
		const FRotator BodyRot(0.0f, static_cast<float>(Facing.YawDeg), 0.0f);

		if (UCharacterMovementComponent* Movement = Pioneer->GetCharacterMovement())
		{
			Movement->StopMovementImmediately();
		}
		const bool bMoved = Pioneer->SetActorLocationAndRotation(
			SafeSpot, BodyRot, false, nullptr, ETeleportType::TeleportPhysics);
		if (!bMoved)
		{
			Out.Error = TEXT("teleport was blocked by the game engine");
			return Out;
		}
		PC->SetControlRotation(ControlRot);

		Out.bSuccess = true;
		Out.DestinationCm = Pioneer->GetActorLocation();
		Out.TargetLocationCm = TargetCenter;
		Out.ControlRotation = ControlRot;
		Out.DistanceToTargetCm = FVector::Dist(Out.DestinationCm, TargetCenter);
		Out.PassUsed = PassUsed;
		return Out;
	}
}

FMcpToolResult ToolTeleportPlayerToWorker(const TSharedPtr<FJsonObject>& Args)
{
	FString Name;
	if (!Args->TryGetStringField(TEXT("name"), Name) || Name.TrimStartAndEnd().IsEmpty())
	{
		return {true, TEXT("{\"error\":\"name (worker name or HUB) required\"}")};
	}

	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		const McpWorkerMenu::FTeleportResult Res = McpWorkerMenu::TeleportPlayerToTarget(World, Name);
		const auto Reply = MakeShared<FJsonObject>();
		if (!Res.bSuccess)
		{
			Reply->SetStringField(TEXT("error"), Res.Error);
			Result = {true, McpInternal::FinishJson(Reply)};
			return;
		}
		Reply->SetBoolField(TEXT("ok"), true);
		Reply->SetStringField(TEXT("target"), Res.TargetName);
		Reply->SetStringField(TEXT("kind"), Res.TargetKind);
		Reply->SetObjectField(TEXT("player"), McpInternal::WorkerPosition(Res.DestinationCm));
		Reply->SetObjectField(TEXT("targetPosition"), McpInternal::WorkerPosition(Res.TargetLocationCm));
		Reply->SetNumberField(TEXT("distanceMeters"), FMath::RoundToDouble((Res.DistanceToTargetCm / 100.0) * 100.0) / 100.0);
		Reply->SetNumberField(TEXT("yawDegrees"), FMath::RoundToDouble(Res.ControlRotation.Yaw * 10.0) / 10.0);
		Reply->SetNumberField(TEXT("pitchDegrees"), FMath::RoundToDouble(Res.ControlRotation.Pitch * 10.0) / 10.0);
		Reply->SetNumberField(TEXT("placementPass"), Res.PassUsed);
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}

FMcpToolResult ToolOpenWorkerMenu(const TSharedPtr<FJsonObject>& Args)
{
	bool bOpen = true;
	Args->TryGetBoolField(TEXT("open"), bOpen);

	FMcpToolResult Result{true, TEXT("{\"error\":\"no active game world\"}")};
	McpInternal::RunOnGameThread([&]()
	{
		UWorld* World = McpInternal::GetGameWorld();
		if (!World || !IsPlayableWorld(World))
		{
			Result = {true, TEXT("{\"error\":\"no active playable world\"}")};
			return;
		}
		if (bOpen)
		{
			if (!McpWorkerMenu::Open())
			{
				Result = {true, TEXT("{\"error\":\"could not open worker menu\"}")};
				return;
			}
		}
		else
		{
			McpWorkerMenu::Close();
		}

		const auto Reply = MakeShared<FJsonObject>();
		Reply->SetBoolField(TEXT("open"), McpWorkerMenu::IsOpen());
		Reply->SetStringField(TEXT("hotkey"), TEXT("F8"));
		Reply->SetArrayField(TEXT("entries"), EntriesToJson(GatherEntries(World)));
		Result = {false, McpInternal::FinishJson(Reply)};
	});
	return Result;
}
