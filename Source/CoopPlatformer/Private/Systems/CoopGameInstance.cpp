// Copyright Ricky Antonelli

#include "Systems/CoopGameInstance.h"
#include "Systems/NovaSaveGame.h"
#include "Systems/NovaLevelData.h"
#include "Systems/MultiplayerSessionsSubsystem.h"
#include "Engine/World.h"
#include "Engine/Engine.h"
#include "Misc/PackageName.h"

const FString UCoopGameInstance::SaveSlotName = TEXT("CoopPlatformerSlot");

void UCoopGameInstance::Init()
{
	Super::Init();

	if (GEngine)
	{
		NetworkFailureHandle = GEngine->OnNetworkFailure().AddWeakLambda(this, [this](UWorld* World, UNetDriver* NetDriver, ENetworkFailure::Type FailureType, const FString& ErrorString)
		{
			if (!World || World->GetGameInstance() != this) return;
			if (UMultiplayerSessionsSubsystem* Sessions = GetSubsystem<UMultiplayerSessionsSubsystem>())
				Sessions->HandleConnectionFailure(World, NetDriver, ErrorString);
		});
		TravelFailureHandle = GEngine->OnTravelFailure().AddWeakLambda(this, [this](UWorld* World, ETravelFailure::Type FailureType, const FString& ErrorString)
		{
			if (!World || World->GetGameInstance() != this) return;
			if (UMultiplayerSessionsSubsystem* Sessions = GetSubsystem<UMultiplayerSessionsSubsystem>())
				Sessions->HandleConnectionFailure(World, nullptr, ErrorString);
		});
	}
}

void UCoopGameInstance::Shutdown()
{
	if (GEngine)
	{
		GEngine->OnNetworkFailure().Remove(NetworkFailureHandle);
		GEngine->OnTravelFailure().Remove(TravelFailureHandle);
	}
	Super::Shutdown();
}

FString UCoopGameInstance::GetLevelPath(ENovaLevel Level) const
{
	const FNovaLevelEntry* Found = LevelMap.Find(Level);
	if (!Found || Found->MapAsset.IsNull())
	{
		UE_LOG(LogTemp, Warning, TEXT("GetLevelPath: ENovaLevel %d is not configured in BP_GameInstance's LevelMap."), static_cast<int32>(Level));
		return FString();
	}

	// ServerTravel expects a package path like "/Game/Dynamic/Maps/MAP_World1".
	return Found->MapAsset.GetLongPackageName();
}

void UCoopGameInstance::TravelToLevel(ENovaLevel Level, int32 CheckpointID /* = -1 */, bool bAttachBall /* = false */)
{
	TryTravelToLevel(Level, CheckpointID, bAttachBall);
}

bool UCoopGameInstance::ValidateGameplaySelection(ENovaLevel Level, int32 CheckpointID, FString& OutError) const
{
	const FNovaLevelEntry* Entry = LevelMap.Find(Level);
	if (Level == ENovaLevel::MainMenu || Level == ENovaLevel::WaitingArea || !Entry
		|| Entry->MapAsset.IsNull() || !FPackageName::DoesPackageExist(Entry->MapAsset.GetLongPackageName()))
	{
		OutError = TEXT("The selected gameplay map is not configured or available.");
		return false;
	}
	if (CheckpointID != INDEX_NONE && (CheckpointID < 1 || !Entry->LevelData
		|| !Entry->LevelData->CheckpointIDs.Contains(CheckpointID)))
	{
		OutError = TEXT("The selected checkpoint is not in the level's baked checkpoint data.");
		return false;
	}
	return true;
}

bool UCoopGameInstance::TryTravelToLevel(ENovaLevel Level, int32 CheckpointID, bool bAttachBall)
{
	const FString Path = GetLevelPath(Level);
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client || Path.IsEmpty() || !FPackageName::DoesPackageExist(Path))
	{
		UE_LOG(LogTemp, Warning, TEXT("TravelToLevel: invalid server world or map: %s"), *Path);
		return false;
	}

	const int32 PreviousCheckpoint = PendingCheckpointID;
	const bool bPreviousAttachBall = bPendingAttachBall;
	PendingCheckpointID = CheckpointID;
	bPendingAttachBall  = bAttachBall;
	const FString TravelURL = FString::Printf(TEXT("%s?listen"), *Path);
	if (!World->ServerTravel(TravelURL))
	{
		PendingCheckpointID = PreviousCheckpoint;
		bPendingAttachBall = bPreviousAttachBall;
		UE_LOG(LogTemp, Warning, TEXT("TravelToLevel: ServerTravel rejected %s"), *Path);
		return false;
	}

	// Initialize save entry for this level if it doesn't exist yet
	if (Level != ENovaLevel::MainMenu && Level != ENovaLevel::WaitingArea && bSavingEnabled && CurrentSaveGame)
	{
		const FName LevelName = FName(*FPackageName::GetShortName(Path));
		CurrentSaveGame->LevelProgress.FindOrAdd(LevelName);
	}
	return true;
}
