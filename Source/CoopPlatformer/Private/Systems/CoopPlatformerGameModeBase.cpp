// Copyright Ricky Antonelli


#include "Systems/CoopPlatformerGameModeBase.h"
#include "Kismet/GameplayStatics.h"
#include "GameFramework/PlayerStart.h"
#include "Systems/MyPlayerState.h"
#include "Systems/CoopGameInstance.h"

void ACoopPlatformerGameModeBase::BeginPlay()
{
	Super::BeginPlay();

	// Store the ball actor here
	TArray<AActor*> BallActors;
	UGameplayStatics::GetAllActorsWithTag(GetWorld(), "Ball", BallActors);
	AMyGameStateBase* MyGameState = GetGameState<AMyGameStateBase>();
	if (!BallActors.IsEmpty() && HasAuthority() && MyGameState)
	{
		MyGameState->BallActor = Cast<ABallActor>(BallActors[0]);
	}
	CheckAllPlayersLoaded();
}

void ACoopPlatformerGameModeBase::PostLogin(APlayerController* NewPlayer)
{
	Super::PostLogin(NewPlayer);

	UE_LOG(LogTemp, Log, TEXT("Gameplay player logged in: %s"), *GetNameSafe(NewPlayer));
}

void ACoopPlatformerGameModeBase::HandleStartingNewPlayer_Implementation(APlayerController* NewPlayer)
{
	if (!HasAuthority() || !IsValid(NewPlayer)) return;
	const bool bNewController = !ActiveControllers.Contains(NewPlayer);
	ActiveControllers.AddUnique(NewPlayer);
	if (bNewController)
	{
		bAllPlayersLoaded = false;
		if (AMyPlayerState* PS = NewPlayer->GetPlayerState<AMyPlayerState>()) PS->IsLoaded = false;
	}

	// The base spawns the pawn. This hook also runs for seamless arrivals.
	Super::HandleStartingNewPlayer_Implementation(NewPlayer);
	AMyGameStateBase* State = GetGameState<AMyGameStateBase>();
	AMyPaperCharacter* Character = Cast<AMyPaperCharacter>(NewPlayer->GetPawn());
	if (!State || !Character) return;
	const bool bNewCharacter = !State->ActivePlayers.Contains(Character);
	State->ActivePlayers.AddUnique(Character);
	ActivePlayers.AddUnique(Character);
	Character->bFirstPlayer = NewPlayer->IsLocalController();
	PlayersFull = ActiveControllers.Num() == 2 && State->ActivePlayers.Num() == 2;
	if (bNewCharacter) OnPlayersChangedActivated.Broadcast(Character);
	CheckAllPlayersLoaded();
}

void ACoopPlatformerGameModeBase::Logout(AController* Exiting)
{
	APlayerController* ExitingController = Cast<APlayerController>(Exiting);
	if (ExitingController)
	{
		bAllPlayersLoaded = false;
		PlayersFull = false;
		ActiveControllers.Remove(ExitingController);
		AMyPaperCharacter* Character = Cast<AMyPaperCharacter>(ExitingController->GetPawn());
		ActivePlayers.RemoveAll([ExitingController, Character](const AMyPaperCharacter* Player)
		{
			return !IsValid(Player) || Player == Character || Player->GetController() == ExitingController;
		});
		if (AMyGameStateBase* State = GetGameState<AMyGameStateBase>())
		{
			State->ActivePlayers.RemoveAll([ExitingController, Character](const AMyPaperCharacter* Player)
			{
				return !IsValid(Player) || Player == Character || Player->GetController() == ExitingController;
			});
			if (!IsValid(State->BallHolder) || State->BallHolder == Character) State->SetBallHolder(nullptr);
		}
	}
	Super::Logout(Exiting);
}

void ACoopPlatformerGameModeBase::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	DOREPLIFETIME(ACoopPlatformerGameModeBase, ActiveControllers);
	DOREPLIFETIME(ACoopPlatformerGameModeBase, BallActor);
	DOREPLIFETIME(ACoopPlatformerGameModeBase, ActivePlayers);
	DOREPLIFETIME(ACoopPlatformerGameModeBase, PlayersFull);

}

void ACoopPlatformerGameModeBase::TeleportPlayersToCheckpoints(int32 CheckpointID)
{
	TArray<AActor*> FoundCheckpoints;
	UGameplayStatics::GetAllActorsOfClass(GetWorld(), ACheckpoint::StaticClass(), FoundCheckpoints);
	if (FoundCheckpoints.IsEmpty()) return;

	ACheckpoint* TargetCheckpoint = nullptr;
	for (AActor* Actor : FoundCheckpoints)
	{
		ACheckpoint* CP = Cast<ACheckpoint>(Actor);
		if (CP && CP->CheckpointID == CheckpointID)
		{
			TargetCheckpoint = CP;
			break;
		}
	}

	if (!TargetCheckpoint)
	{
		UE_LOG(LogTemp, Warning, TEXT("TeleportPlayersToCheckpoints: No checkpoint found with ID %d"), CheckpointID);
		return;
	}

	const FVector TargetLoc = TargetCheckpoint->GetActorLocation();
	for (APlayerController* PC : ActiveControllers)
	{
		if (!PC) continue;
		if (AMyPaperCharacter* Pawn = Cast<AMyPaperCharacter>(PC->GetPawn()))
		{
			Pawn->SetActorLocation(TargetLoc, false, nullptr, ETeleportType::TeleportPhysics);
			Pawn->SpawnLocation = TargetLoc;
		}
	}
}

void ACoopPlatformerGameModeBase::CheckAllPlayersLoaded()
{
	// Wait until both players are connected before checking
	if (bAllPlayersLoaded || !HasActorBegunPlay() || ActiveControllers.Num() != 2) return;

	for (APlayerController* PC : ActiveControllers)
	{
		if (!IsValid(PC) || !IsValid(PC->GetPawn())) return;

		AMyPlayerState* PS = PC->GetPlayerState<AMyPlayerState>();
		if (!PS || !PS->IsLoaded)
		{
			return;
		}
	}

	UE_LOG(LogTemp, Log, TEXT("All players loaded! Count: %d"), ActiveControllers.Num());
	bAllPlayersLoaded = true;

	// Teleport to checkpoint if one was requested for this travel
	if (UCoopGameInstance* GI = GetGameInstance<UCoopGameInstance>())
	{
		if (GI->PendingCheckpointID > 1)
		{
			TeleportPlayersToCheckpoints(GI->PendingCheckpointID);
		}
		GI->PendingCheckpointID = -1; // always clear regardless

		if (GI->bPendingAttachBall)
		{
			GiveBallToHost();
		}
		GI->bPendingAttachBall = false; // always clear regardless
	}

	for (APlayerController* PC : ActiveControllers)
	{
		if (!PC) continue;
		if (AMyPaperCharacter* Pawn = Cast<AMyPaperCharacter>(PC->GetPawn()))
		{
		Pawn->ClientDismissLoadingScreen();
		}
	}
}

void ACoopPlatformerGameModeBase::GiveBallToHost()
{
	AMyGameStateBase* MyGameState = GetGameState<AMyGameStateBase>();
	if (!MyGameState) return;

	ABallActor* Ball = MyGameState->BallActor;
	if (!Ball) return;

	// Find the host player (bFirstPlayer == true)
	AMyPaperCharacter* HostPlayer = nullptr;
	for (AMyPaperCharacter* Player : MyGameState->ActivePlayers)
	{
		if (Player && Player->bFirstPlayer)
		{
			HostPlayer = Player;
			break;
		}
	}

	if (!HostPlayer)
	{
		UE_LOG(LogTemp, Warning, TEXT("GiveBallToHost: Could not find host player (bFirstPlayer)."));
		return;
	}

	// Clear any previous holder state
	AMyPaperCharacter* PreviousHolder = MyGameState->GetHolder();
	if (PreviousHolder && PreviousHolder != HostPlayer)
	{
		PreviousHolder->IsHolding = false;
	}

	// Mirror the state set by Controller2D::ServerApplyBallCaught
	Ball->DetachFromActor(FDetachmentTransformRules::KeepWorldTransform);
	MyGameState->SetBallHolder(HostPlayer);
	HostPlayer->IsHolding = true;
	HostPlayer->RemoveBallArrivingClientRPCFunction();
	Ball->CanPass = true;
	Ball->IsAttached = true;
	Ball->IsMoving = false;
	Ball->AttachToComponent(HostPlayer->BallSocket, FAttachmentTransformRules::SnapToTargetNotIncludingScale);

	UE_LOG(LogTemp, Log, TEXT("GiveBallToHost: Ball given to %s"), *HostPlayer->GetName());
}