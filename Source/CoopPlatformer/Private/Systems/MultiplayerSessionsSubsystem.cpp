// Copyright Ricky Antonelli

#include "Systems/MultiplayerSessionsSubsystem.h"
#include "Systems/CoopGameInstance.h"
#include "Systems/LobbyGameMode.h"
#include "Systems/LobbyGameState.h"
#include "OnlineSubsystem.h"
#include "OnlineSubsystemUtils.h"
#include "Interfaces/OnlineExternalUIInterface.h"
#include "Online/OnlineSessionNames.h"
#include "Engine/NetDriver.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/PackageName.h"

namespace
{
	const TCHAR* MainMenuMap = TEXT("/Game/Dynamic/MainMenu/MainMenu");
	constexpr double OperationTimeout = 60.0;
}

UMultiplayerSessionsSubsystem::UMultiplayerSessionsSubsystem()
	: MySessionName(TEXT("Nova Session Name:"))
{
	LobbyMap = TSoftObjectPtr<UWorld>(FSoftObjectPath(TEXT("/Game/Dynamic/Maps/MAP_WaitingArea.MAP_WaitingArea")));
}

void UMultiplayerSessionsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	EnsureSessionInterface();
	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UMultiplayerSessionsSubsystem::TickSession), 0.1f);
}

bool UMultiplayerSessionsSubsystem::EnsureSessionInterface()
{
	if (SessionInterface.IsValid()) return true;
	if (!GetWorld()) return false;
	OnlineService = Online::GetSubsystem(GetWorld());
	if (!OnlineService) return false;
	SessionInterface = OnlineService->GetSessionInterface();
	if (!SessionInterface.IsValid()) return false;
	CreateHandle = SessionInterface->AddOnCreateSessionCompleteDelegate_Handle(FOnCreateSessionCompleteDelegate::CreateUObject(this, &UMultiplayerSessionsSubsystem::OnCreateSessionComplete));
	DestroyHandle = SessionInterface->AddOnDestroySessionCompleteDelegate_Handle(FOnDestroySessionCompleteDelegate::CreateUObject(this, &UMultiplayerSessionsSubsystem::OnDestroySessionComplete));
	FindHandle = SessionInterface->AddOnFindSessionsCompleteDelegate_Handle(FOnFindSessionsCompleteDelegate::CreateUObject(this, &UMultiplayerSessionsSubsystem::OnFindSessionsComplete));
	JoinHandle = SessionInterface->AddOnJoinSessionCompleteDelegate_Handle(FOnJoinSessionCompleteDelegate::CreateUObject(this, &UMultiplayerSessionsSubsystem::OnJoinSessionComplete));
	// Steam defers cold-launch invites until this delegate has a listener.
	InviteHandle = SessionInterface->AddOnSessionUserInviteAcceptedDelegate_Handle(FOnSessionUserInviteAcceptedDelegate::CreateUObject(this, &UMultiplayerSessionsSubsystem::OnSessionUserInviteAccepted));
	return true;
}

void UMultiplayerSessionsSubsystem::Deinitialize()
{
	FTSTicker::RemoveTicker(TickerHandle);
	TickerHandle.Reset();
	if (SessionInterface.IsValid())
	{
		SessionInterface->ClearOnCreateSessionCompleteDelegate_Handle(CreateHandle);
		SessionInterface->ClearOnDestroySessionCompleteDelegate_Handle(DestroyHandle);
		SessionInterface->ClearOnFindSessionsCompleteDelegate_Handle(FindHandle);
		SessionInterface->ClearOnJoinSessionCompleteDelegate_Handle(JoinHandle);
		SessionInterface->ClearOnSessionUserInviteAcceptedDelegate_Handle(InviteHandle);
	}
	ResetOperation();
	SessionInterface.Reset();
	OnlineService = nullptr;
	Super::Deinitialize();
}

bool UMultiplayerSessionsSubsystem::HasActiveSession() const
{
	return SessionInterface.IsValid() && SessionInterface->GetNamedSession(MySessionName) != nullptr;
}

bool UMultiplayerSessionsSubsystem::IsHostingSession() const
{
	const FNamedOnlineSession* Session = SessionInterface.IsValid() ? SessionInterface->GetNamedSession(MySessionName) : nullptr;
	return Session && Session->bHosting;
}

bool UMultiplayerSessionsSubsystem::IsBusy() const
{
	return Operation != EOperation::None || SessionState == ELobbySessionState::StartingGame;
}

void UMultiplayerSessionsSubsystem::SetState(ELobbySessionState NewState)
{
	if (SessionState == NewState) return;
	SessionState = NewState;
	OnSessionStateChanged.Broadcast(NewState);
}

bool UMultiplayerSessionsSubsystem::ReportError(const FString& Message)
{
	LastError = Message;
	UE_LOG(LogTemp, Warning, TEXT("Lobby: %s"), *Message);
	OnSessionError.Broadcast(Message);
	return false;
}

void UMultiplayerSessionsSubsystem::ResetOperation()
{
	Operation = EOperation::None;
	bDestroyPending = false;
	bTravelIssued = false;
	bCreateReported = false;
	bHostAfterMenu = false;
	Deadline = 0.0;
	PendingAddress.Empty();
	ExpectedMap.Empty();
	ServerNameToFind.Empty();
	RequestedServerName.Empty();
	SessionSearch.Reset();
	PendingInviteResult = FOnlineSessionSearchResult();
	PendingInviteControllerId = 0;
	TravelSourceWorld.Reset();
	IgnoredOldNetDriver.Reset();
}

void UMultiplayerSessionsSubsystem::FailOperation(const FString& Message, bool bCleanupSession)
{
	const EOperation FailedOperation = Operation;
	const bool bNotifyCreate = (Operation == EOperation::HostLobby || Operation == EOperation::LegacyHost) && !bCreateReported;
	const bool bNotifyJoin = Operation == EOperation::JoinInvite || Operation == EOperation::FindAndJoin;
	const bool bHadDestroyPending = bDestroyPending;
	const bool bWasSearching = SessionState == ELobbySessionState::Searching;
	const bool bNeedsMenu = GetWorld() && (GetWorld()->GetNetMode() != NM_Standalone
		|| SessionState == ELobbySessionState::InLobby || SessionState == ELobbySessionState::InGame
		|| SessionState == ELobbySessionState::StartingGame);
	const bool bRecover = bCleanupSession && !bHadDestroyPending && FailedOperation != EOperation::Recover
		&& (HasActiveSession() || bNeedsMenu);
	ResetOperation();
	if (bWasSearching && SessionInterface.IsValid()) SessionInterface->CancelFindSessions();
	if (UCoopGameInstance* GI = Cast<UCoopGameInstance>(GetGameInstance()))
	{
		GI->PendingCheckpointID = INDEX_NONE;
		GI->bPendingAttachBall = false;
	}
	if (bRecover) Operation = EOperation::Recover;
	SetState(bRecover ? ELobbySessionState::Leaving : ELobbySessionState::Failed);
	ReportError(Message);
	if (bNotifyCreate) ServerCreateDel.Broadcast(false);
	if (bNotifyJoin) ServerJoinDel.Broadcast(false);
	if (bRecover)
	{
		if (HasActiveSession()) DestroyCurrentSession();
		else QueueMenuTravel();
	}
}

bool UMultiplayerSessionsSubsystem::HostLobby(ENovaLevel Level, int32 CheckpointID)
{
	if (IsBusy()) return ReportError(TEXT("A session operation is already in progress."));
	UCoopGameInstance* GI = Cast<UCoopGameInstance>(GetGameInstance());
	FString Error;
	if (!GI || !GI->ValidateGameplaySelection(Level, CheckpointID, Error))
		return ReportError(Error.IsEmpty() ? TEXT("CoopGameInstance is required.") : Error);
	PendingLevel = Level;
	PendingCheckpointID = CheckpointID;
	return RequestHost(TEXT("Friends Lobby"), true);
}

void UMultiplayerSessionsSubsystem::CreateServer(FString ServerName)
{
	RequestHost(ServerName, false);
}

bool UMultiplayerSessionsSubsystem::RequestHost(const FString& ServerName, bool bLobby)
{
	if (IsBusy()) return ReportError(TEXT("A session operation is already in progress."));
	const auto RejectHost = [this](const FString& Message)
	{
		ReportError(Message);
		ServerCreateDel.Broadcast(false);
		return false;
	};
	if (!EnsureSessionInterface()) return RejectHost(TEXT("The online session service is unavailable."));
	UCoopGameInstance* GI = Cast<UCoopGameInstance>(GetGameInstance());
	FString Error;
	if (!GI || !GI->ValidateGameplaySelection(PendingLevel, PendingCheckpointID, Error))
		return RejectHost(Error.IsEmpty() ? TEXT("CoopGameInstance is required.") : Error);
	if (ServerName.IsEmpty()) return RejectHost(TEXT("The legacy server name cannot be empty."));
	const FString MapPath = bLobby ? LobbyMap.GetLongPackageName() : GI->GetLevelPath(PendingLevel);
	if (MapPath.IsEmpty() || !FPackageName::DoesPackageExist(MapPath))
		return RejectHost(TEXT("The host destination map is unavailable."));
	ResetOperation();
	LastError.Empty();
	Operation = bLobby ? EOperation::HostLobby : EOperation::LegacyHost;
	RequestedServerName = ServerName;
	ExpectedMap = MapPath;
	return HasActiveSession() ? DestroyCurrentSession() : ContinueOperation();
}

bool UMultiplayerSessionsSubsystem::DestroyCurrentSession()
{
	if (!HasActiveSession()) return ContinueOperation();
	bDestroyPending = true;
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	if (GetWorld()) IgnoredOldNetDriver = GetWorld()->GetNetDriver();
	SetState(ELobbySessionState::Destroying);
	const bool bAccepted = SessionInterface->DestroySession(MySessionName);
	if (!bAccepted && bDestroyPending)
	{
		bDestroyPending = false;
		FailOperation(TEXT("The online service rejected session destruction; the session has not been left."), false);
		return false;
	}
	return bAccepted;
}

bool UMultiplayerSessionsSubsystem::ContinueOperation()
{
	switch (Operation)
	{
	case EOperation::HostLobby:
	case EOperation::LegacyHost:
		// DestroySession leaves the old net driver alive. Disconnect before hosting again.
		if (GetWorld() && GetWorld()->GetNetMode() != NM_Standalone)
		{
			bHostAfterMenu = true;
			QueueMenuTravel();
			return true;
		}
		return CreateRequestedSession();
	case EOperation::JoinInvite:
		return JoinRequestedSession();
	case EOperation::Leave:
	case EOperation::Recover:
		QueueMenuTravel();
		return true;
	default:
		FailOperation(TEXT("No valid operation remained after session destruction."), false);
		return false;
	}
}

bool UMultiplayerSessionsSubsystem::CreateRequestedSession()
{
	FOnlineSessionSettings Settings;
	Settings.bIsLANMatch = OnlineService && OnlineService->GetSubsystemName() == FName(TEXT("NULL"));
	Settings.bIsDedicated = false;
	Settings.NumPublicConnections = 2;
	Settings.bShouldAdvertise = true;
	Settings.bAllowInvites = true;
	Settings.bAllowJoinInProgress = true;
	Settings.bUseLobbiesIfAvailable = true;
	Settings.bUsesPresence = true;
	Settings.bAllowJoinViaPresence = true;
	Settings.bAllowJoinViaPresenceFriendsOnly = false;
	Settings.Set(FName(TEXT("SERVER_NAME")), RequestedServerName, EOnlineDataAdvertisementType::ViaOnlineServiceAndPing);
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	SetState(ELobbySessionState::Creating);
	const bool bAccepted = SessionInterface.IsValid() && SessionInterface->CreateSession(0, MySessionName, Settings);
	if (!bAccepted && SessionState == ELobbySessionState::Creating
		&& (Operation == EOperation::HostLobby || Operation == EOperation::LegacyHost))
	{
		FailOperation(TEXT("The online service rejected session creation."));
		return false;
	}
	return bAccepted;
}

void UMultiplayerSessionsSubsystem::OnCreateSessionComplete(FName SessionName, bool bWasSuccessful)
{
	if (SessionName != MySessionName || SessionState != ELobbySessionState::Creating
		|| (Operation != EOperation::HostLobby && Operation != EOperation::LegacyHost)) return;
	if (!bWasSuccessful)
	{
		FailOperation(TEXT("Session creation failed."));
		return;
	}
	bool bQueued = false;
	if (Operation == EOperation::HostLobby)
	{
		bQueued = QueueServerTravel(ExpectedMap);
	}
	else if (UCoopGameInstance* GI = Cast<UCoopGameInstance>(GetGameInstance()))
	{
		TravelSourceWorld = GetWorld();
		bTravelIssued = true;
		Deadline = FPlatformTime::Seconds() + OperationTimeout;
		SetState(ELobbySessionState::Connecting);
		bQueued = GI->TryTravelToLevel(PendingLevel, PendingCheckpointID);
	}
	if (!bQueued)
	{
		FailOperation(TEXT("The host could not queue travel to the destination."));
		return;
	}
	bCreateReported = true;
	ServerCreateDel.Broadcast(true);
}

bool UMultiplayerSessionsSubsystem::QueueServerTravel(const FString& MapPath)
{
	UWorld* World = GetWorld();
	if (!World || World->GetNetMode() == NM_Client || !FPackageName::DoesPackageExist(MapPath)) return false;
	ExpectedMap = MapPath;
	TravelSourceWorld = World;
	bTravelIssued = true;
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	SetState(ELobbySessionState::Connecting);
	return World->ServerTravel(MapPath + TEXT("?listen"));
}

void UMultiplayerSessionsSubsystem::OnDestroySessionComplete(FName SessionName, bool bWasSuccessful)
{
	if (SessionName != MySessionName || !bDestroyPending || Operation == EOperation::None) return;
	bDestroyPending = false;
	if (!bWasSuccessful)
	{
		FailOperation(TEXT("The existing session could not be destroyed."), false);
		return;
	}
	ContinueOperation();
}

void UMultiplayerSessionsSubsystem::FindServer(FString ServerName)
{
	if (IsBusy()) { ReportError(TEXT("A session operation is already in progress.")); return; }
	if (!EnsureSessionInterface() || ServerName.IsEmpty() || HasActiveSession())
	{
		ReportError(TEXT("A non-empty server name and no active session are required for legacy search."));
		ServerJoinDel.Broadcast(false);
		return;
	}
	ResetOperation();
	LastError.Empty();
	Operation = EOperation::FindAndJoin;
	ServerNameToFind = ServerName;
	SessionSearch = MakeShared<FOnlineSessionSearch>();
	SessionSearch->bIsLanQuery = OnlineService->GetSubsystemName() == FName(TEXT("NULL"));
	SessionSearch->MaxSearchResults = 9999;
	SessionSearch->QuerySettings.Set(SEARCH_LOBBIES, true, EOnlineComparisonOp::Equals);
	SessionSearch->QuerySettings.Set(FName(TEXT("SERVER_NAME")), ServerName, EOnlineComparisonOp::Equals);
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	SetState(ELobbySessionState::Searching);
	if (!SessionInterface->FindSessions(0, SessionSearch.ToSharedRef()))
		FailOperation(TEXT("The online service rejected the session search."));
}

void UMultiplayerSessionsSubsystem::OnFindSessionsComplete(bool bWasSuccessful)
{
	if (Operation != EOperation::FindAndJoin || SessionState != ELobbySessionState::Searching || !SessionSearch.IsValid()) return;
	if (!bWasSuccessful)
	{
		FailOperation(TEXT("The session search failed."));
		return;
	}
	for (const FOnlineSessionSearchResult& Result : SessionSearch->SearchResults)
	{
		FString FoundName;
		if (Result.IsValid() && Result.Session.SessionSettings.Get(FName(TEXT("SERVER_NAME")), FoundName) && FoundName == ServerNameToFind)
		{
			PendingInviteResult = Result;
			PendingInviteControllerId = 0;
			JoinRequestedSession();
			return;
		}
	}
	FailOperation(TEXT("No matching server was found."));
}

void UMultiplayerSessionsSubsystem::OnSessionUserInviteAccepted(bool bWasSuccessful, int32 ControllerId, FUniqueNetIdPtr UserId, const FOnlineSessionSearchResult& InviteResult)
{
	if (IsBusy()) { ReportError(TEXT("Finish the current session operation before accepting another invite.")); return; }
	if (!bWasSuccessful || !InviteResult.IsValid() || ControllerId < 0 || !EnsureSessionInterface())
	{
		ReportError(TEXT("The Steam invite could not be resolved."));
		ServerJoinDel.Broadcast(false);
		return;
	}
	const FNamedOnlineSession* Existing = SessionInterface->GetNamedSession(MySessionName);
	if (Existing && Existing->SessionInfo.IsValid() && InviteResult.Session.SessionInfo.IsValid()
		&& Existing->SessionInfo->GetSessionId() == InviteResult.Session.SessionInfo->GetSessionId())
	{
		ReportError(TEXT("You are already in the invited session."));
		return;
	}
	ResetOperation();
	LastError.Empty();
	Operation = EOperation::JoinInvite;
	PendingInviteResult = InviteResult;
	PendingInviteControllerId = ControllerId;
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	SetState(ELobbySessionState::Joining);
	InviteJoinStartedDel.Broadcast();
	if (HasActiveSession()) DestroyCurrentSession();
	else JoinRequestedSession();
}

bool UMultiplayerSessionsSubsystem::JoinRequestedSession()
{
	if (!SessionInterface.IsValid() || !PendingInviteResult.IsValid())
	{
		FailOperation(TEXT("The pending session invitation is no longer valid."));
		return false;
	}
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	SetState(ELobbySessionState::Joining);
	const bool bAccepted = SessionInterface->JoinSession(PendingInviteControllerId, MySessionName, PendingInviteResult);
	if (!bAccepted && SessionState == ELobbySessionState::Joining
		&& (Operation == EOperation::JoinInvite || Operation == EOperation::FindAndJoin))
	{
		FailOperation(TEXT("The online service rejected the session join."));
		return false;
	}
	return bAccepted;
}

void UMultiplayerSessionsSubsystem::OnJoinSessionComplete(FName SessionName, EOnJoinSessionCompleteResult::Type Result)
{
	if (SessionName != MySessionName || SessionState != ELobbySessionState::Joining
		|| (Operation != EOperation::JoinInvite && Operation != EOperation::FindAndJoin)) return;
	if (Result != EOnJoinSessionCompleteResult::Success)
	{
		FailOperation(FString::Printf(TEXT("Session join failed (result %d)."), static_cast<int32>(Result)));
		return;
	}
	if (!SessionInterface.IsValid() || !SessionInterface->GetResolvedConnectString(MySessionName, PendingAddress) || PendingAddress.IsEmpty())
	{
		FailOperation(TEXT("The joined session did not provide a connection address."));
		return;
	}
	ExpectedMap.Empty(); // Steam resolves the host address, not its current map.
	TravelSourceWorld = GetWorld();
	bTravelIssued = false;
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	SetState(ELobbySessionState::Connecting);
	// TickSession waits for a local controller instead of losing a cold-launch invite.
}

bool UMultiplayerSessionsSubsystem::ShowInviteUI()
{
	if (IsBusy() || !IsHostingSession()) return ReportError(TEXT("Only an idle session host can invite friends."));
	IOnlineExternalUIPtr ExternalUI = OnlineService ? OnlineService->GetExternalUIInterface() : nullptr;
	if (!ExternalUI.IsValid() || !ExternalUI->ShowInviteUI(0, MySessionName))
		return ReportError(TEXT("Steam could not accept the invite-overlay request."));
	return true;
}

bool UMultiplayerSessionsSubsystem::SetLobbySelection(ENovaLevel Level, int32 CheckpointID)
{
	if (IsBusy() || !IsHostingSession()) return ReportError(TEXT("Only an idle lobby host can change the selection."));
	ALobbyGameMode* Mode = GetWorld() ? GetWorld()->GetAuthGameMode<ALobbyGameMode>() : nullptr;
	FString Error;
	if (!Mode || !Mode->SetLobbySelection(GetGameInstance()->GetFirstLocalPlayerController(), Level, CheckpointID, Error))
		return ReportError(Error.IsEmpty() ? TEXT("The waiting map must use LobbyGameMode.") : Error);
	return true;
}

bool UMultiplayerSessionsSubsystem::CanStartLobbyGame() const
{
	const UWorld* World = GetWorld();
	const ALobbyGameState* State = World ? World->GetGameState<ALobbyGameState>() : nullptr;
	return World && !IsBusy() && IsHostingSession() && World->GetAuthGameMode<ALobbyGameMode>() && State && State->CanStartGame();
}

bool UMultiplayerSessionsSubsystem::StartLobbyGame()
{
	if (!CanStartLobbyGame()) return ReportError(TEXT("The lobby must contain exactly two players and only its host can start."));
	ALobbyGameMode* Mode = GetWorld()->GetAuthGameMode<ALobbyGameMode>();
	const FLobbySnapshot Snapshot = GetWorld()->GetGameState<ALobbyGameState>()->GetLobbySnapshot();
	UCoopGameInstance* GI = Cast<UCoopGameInstance>(GetGameInstance());
	FString Error;
	if (!GI || !GI->ValidateGameplaySelection(Snapshot.SelectedLevel, Snapshot.SelectedCheckpointID, Error))
		return ReportError(Error.IsEmpty() ? TEXT("CoopGameInstance is required.") : Error);
	Operation = EOperation::StartGame;
	LastError.Empty();
	ExpectedMap = GI->GetLevelPath(Snapshot.SelectedLevel);
	TravelSourceWorld = GetWorld();
	bTravelIssued = true;
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	SetState(ELobbySessionState::StartingGame);
	if (!Mode->TryStartGame(GetGameInstance()->GetFirstLocalPlayerController(), Error))
	{
		ResetOperation();
		SetState(ELobbySessionState::InLobby);
		return ReportError(Error);
	}
	return true;
}

void UMultiplayerSessionsSubsystem::ReturnToMainMenu()
{
	if (IsBusy()) { ReportError(TEXT("A session operation is already in progress.")); return; }
	ResetOperation();
	LastError.Empty();
	Operation = EOperation::Leave;
	if (HasActiveSession()) DestroyCurrentSession();
	else QueueMenuTravel();
}

void UMultiplayerSessionsSubsystem::QueueMenuTravel()
{
	ExpectedMap = MainMenuMap;
	TravelSourceWorld = GetWorld();
	PendingAddress = MainMenuMap;
	bTravelIssued = false;
	Deadline = FPlatformTime::Seconds() + OperationTimeout;
	if (GetWorld()) IgnoredOldNetDriver = GetWorld()->GetNetDriver();
	SetState(ELobbySessionState::Leaving);
	if (GetWorld() && GetWorld()->GetNetMode() == NM_Standalone
		&& GetWorld()->GetMapName().EndsWith(FPackageName::GetShortName(ExpectedMap))) CompleteArrival();
}

void UMultiplayerSessionsSubsystem::HandleConnectionFailure(UWorld* World, UNetDriver* NetDriver, const FString& Message)
{
	if (!World || World->GetGameInstance() != GetGameInstance()) return;
	if (NetDriver && IgnoredOldNetDriver.IsValid() && NetDriver == IgnoredOldNetDriver.Get()) return;
	if (World != GetWorld() && NetDriver && GetWorld() && NetDriver != GetWorld()->GetNetDriver()) return;
	if (Operation == EOperation::Leave || Operation == EOperation::Recover)
	{
		FailOperation(Message.IsEmpty() ? TEXT("Returning to the main menu failed.") : Message, false);
		return;
	}
	FailOperation(Message.IsEmpty() ? TEXT("The network connection or level travel failed.") : Message);
}

void UMultiplayerSessionsSubsystem::CompleteArrival()
{
	if (bHostAfterMenu)
	{
		bHostAfterMenu = false;
		bTravelIssued = false;
		PendingAddress.Empty();
		const UCoopGameInstance* GI = Cast<UCoopGameInstance>(GetGameInstance());
		ExpectedMap = Operation == EOperation::HostLobby ? LobbyMap.GetLongPackageName() : (GI ? GI->GetLevelPath(PendingLevel) : FString());
		ContinueOperation();
		return;
	}
	const EOperation Completed = Operation;
	const bool bJoined = Completed == EOperation::JoinInvite || Completed == EOperation::FindAndJoin;
	const bool bLeaving = Completed == EOperation::Leave || Completed == EOperation::Recover;
	const bool bLobby = GetWorld() && GetWorld()->GetGameState<ALobbyGameState>() != nullptr;
	if (Completed == EOperation::HostLobby && !bLobby)
	{
		FailOperation(TEXT("The waiting map must use LobbyGameMode and LobbyGameState before hosting a lobby."));
		return;
	}
	ResetOperation();
	if (bLeaving)
	{
		SetState(Completed == EOperation::Recover ? ELobbySessionState::Failed : ELobbySessionState::Idle);
		return;
	}
	SetState(bLobby ? ELobbySessionState::InLobby : ELobbySessionState::InGame);
	if (bJoined) ServerJoinDel.Broadcast(true);
	OnSessionReady.Broadcast();
}

bool UMultiplayerSessionsSubsystem::TickSession(float DeltaSeconds)
{
	if (!SessionInterface.IsValid()) EnsureSessionInterface();
	if (Deadline > 0.0 && FPlatformTime::Seconds() >= Deadline)
	{
		const bool bMayCleanup = !bDestroyPending && Operation != EOperation::Recover;
		FailOperation(TEXT("The session operation timed out."), bMayCleanup);
		return true;
	}
	UWorld* World = GetWorld();
	if (!World) return true;
	if (!PendingAddress.IsEmpty() && !bTravelIssued)
	{
		if (APlayerController* PC = GetGameInstance()->GetFirstLocalPlayerController())
		{
			bTravelIssued = true;
			const FString Address = MoveTemp(PendingAddress);
			PC->ClientTravel(Address, ETravelType::TRAVEL_Absolute);
		}
	}
	if (bTravelIssued && World != TravelSourceWorld.Get() && World->HasBegunPlay()
		&& GetGameInstance()->GetFirstLocalPlayerController() && World->GetGameState())
	{
		const bool bJoined = Operation == EOperation::JoinInvite || Operation == EOperation::FindAndJoin;
		const bool bExpectedMap = ExpectedMap.IsEmpty() || World->GetMapName().EndsWith(FPackageName::GetShortName(ExpectedMap));
		if (bExpectedMap && (!bJoined || World->GetNetMode() == NM_Client)) CompleteArrival();
	}
	// A guest does not execute StartLobbyGame locally, but follows the replicated phase.
	if (Operation == EOperation::None && HasActiveSession())
	{
		if (const ALobbyGameState* State = World->GetGameState<ALobbyGameState>())
		{
			if (State->GetLobbySnapshot().bStarting && SessionState == ELobbySessionState::InLobby)
			{
				Deadline = FPlatformTime::Seconds() + OperationTimeout;
				SetState(ELobbySessionState::StartingGame);
			}
		}
		else if (World->HasBegunPlay() && World->GetGameState()
			&& (SessionState == ELobbySessionState::InLobby || SessionState == ELobbySessionState::StartingGame))
		{
			Deadline = 0.0;
			SetState(ELobbySessionState::InGame);
			OnSessionReady.Broadcast();
		}
	}
	return true;
}
