// Copyright Ricky Antonelli
// Code written by Ricky Antonelli, but used in reference to https://www.udemy.com/course/unreal-engine-5-multiplayer 

#include "Systems/MultiplayerSessionsSubsystem.h"
#include "OnlineSessionSettings.h"
#include "OnlineSubsystem.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "Interfaces/OnlineExternalUIInterface.h"
#include <Online/OnlineSessionNames.h>
#include "Systems/CoopGameInstance.h"

UMultiplayerSessionsSubsystem::UMultiplayerSessionsSubsystem()
{
	CreateServerAfterDestroy = false;
	DestroyServerName = "";
	ServerNameToFind = "";
	MySessionName = FName("Nova Session Name:");
}

void UMultiplayerSessionsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	IOnlineSubsystem* OnlineSubsystem = IOnlineSubsystem::Get(); // this is going to return the online subsystem for us (i.e. Steam)
	if (OnlineSubsystem)
	{
		SessionInterface = OnlineSubsystem->GetSessionInterface(); // returns a pointer to the session interface of type IOnlineSessionPointer
		if (SessionInterface.IsValid()) // checks if this is valid or not since this is a shared pointer
		{
			SessionInterface->OnCreateSessionCompleteDelegates.AddUObject(this, &UMultiplayerSessionsSubsystem::OnCreateSessionComplete);
			SessionInterface->OnDestroySessionCompleteDelegates.AddUObject(this, &UMultiplayerSessionsSubsystem::OnDestroySessionComplete);
			SessionInterface->OnFindSessionsCompleteDelegates.AddUObject(this, &UMultiplayerSessionsSubsystem::OnFindSessionsComplete);
			SessionInterface->OnJoinSessionCompleteDelegates.AddUObject(this, &UMultiplayerSessionsSubsystem::OnJoinSessionComplete);
			// Steam holds cold-launch (+connect_lobby) invites until something is bound here, so binding in Initialize is early enough.
			SessionInterface->OnSessionUserInviteAcceptedDelegates.AddUObject(this, &UMultiplayerSessionsSubsystem::OnSessionUserInviteAccepted);
		}
	}
}

void UMultiplayerSessionsSubsystem::Deinitialize()
{
	UE_LOG(LogTemp, Warning, TEXT("MSS Deinitialize"));
}

void UMultiplayerSessionsSubsystem::CreateServer(FString ServerName)
{
	GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, IOnlineSubsystem::Get()->GetSubsystemName().ToString());
	if (ServerName.IsEmpty())
	{
		// do nothing if we have an empty server name
		ServerCreateDel.Broadcast(false);
		return;
	}

	FNamedOnlineSession* ExistingSession = SessionInterface->GetNamedSession(MySessionName);
	if (ExistingSession)
	{
		CreateServerAfterDestroy = true;
		DestroyServerName = ServerName;
		SessionInterface->DestroySession(MySessionName); // want to destroy the session if it exists so we can create a new one, but we need to wait for the delegate to fire
		return; // since we have to wait, its better off just not doing anything else (for now) - aka we will have to click create server twice
	}

	FOnlineSessionSettings SessionSettings;
	bool IsLan = false;

	SessionSettings.bAllowJoinInProgress = true; // allows players to join while the game is in progress
	SessionSettings.bIsDedicated = false; // whether or not the server is a dedicated server
	SessionSettings.bShouldAdvertise = true; // should this be publicly advertised on the online servers
	SessionSettings.NumPublicConnections = 2; // how many players we want in a game session - maximum
	SessionSettings.bUseLobbiesIfAvailable = true; // use lobbies API if it's available
	SessionSettings.bUsesPresence = true; // something Steam uses, has to do with player info and regions
	SessionSettings.bAllowJoinViaPresence = true; // another presence thing for steam
	SessionSettings.bAllowJoinViaPresenceFriendsOnly = false;
	SessionSettings.bIsLANMatch = IsLan; // depends on the subsystem, want this to be true for NULL but false for Steam



	if (IOnlineSubsystem::Get()->GetSubsystemName() == "NULL")
	{
		IsLan = true;
	}

	SessionSettings.Set(FName("SERVER_NAME"), ServerName, EOnlineDataAdvertisementType::ViaOnlineServiceAndPing); // we can store this into session settings, so that we can get this back later


	SessionInterface->CreateSession(0, MySessionName, SessionSettings);
	// the session is not created until we hear back from Steam
}

void UMultiplayerSessionsSubsystem::ReturnToMainMenu()
{
	// If a session exists, destroy it first — OnDestroySessionComplete will do the travel.
	if (SessionInterface.IsValid())
	{
		FNamedOnlineSession* ExistingSession = SessionInterface->GetNamedSession(MySessionName);
		if (ExistingSession)
		{
			bReturnToMainMenuAfterDestroy = true;
			SessionInterface->DestroySession(MySessionName);
			return;
		}
	}

	// No session to destroy — travel immediately.
	APlayerController* PC = GetGameInstance()->GetFirstLocalPlayerController();
	if (PC)
	{
		PC->ClientTravel(TEXT("/Game/Dynamic/MainMenu/MainMenu"), ETravelType::TRAVEL_Absolute);
	}
}

void UMultiplayerSessionsSubsystem::FindServer(FString ServerName)
{
	GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, IOnlineSubsystem::Get()->GetSubsystemName().ToString());
	if (ServerName.IsEmpty())
	{
		// do nothing if we have an empty server name
		ServerJoinDel.Broadcast(false);
		return;
	}

	SessionSearch = MakeShareable(new FOnlineSessionSearch());

	bool IsLan = false;
	if (IOnlineSubsystem::Get()->GetSubsystemName() == "NULL")
	{
		IsLan = true;
	}

	SessionSearch->bIsLanQuery = IsLan; // will make the search purely a lan search
	SessionSearch->MaxSearchResults = 9999; // the max search results that we can get
	SessionSearch->QuerySettings.Set(SEARCH_PRESENCE, true, EOnlineComparisonOp::Equals); 
	SessionSearch->QuerySettings.Set(SEARCH_LOBBIES, true, EOnlineComparisonOp::Equals);
	SessionSearch->QuerySettings.Set(FName("SERVER_NAME"), ServerName, EOnlineComparisonOp::Equals);


	ServerNameToFind = ServerName;

	SessionInterface->FindSessions(0, SessionSearch.ToSharedRef()); // will turn the TSharedRef to a shared pointer
}

bool UMultiplayerSessionsSubsystem::ShowInviteUI()
{
	if (!HasActiveSession())
	{
		UE_LOG(LogTemp, Warning, TEXT("ShowInviteUI: no active session to invite to."));
		return false;
	}

	IOnlineSubsystem* OnlineSubsystem = IOnlineSubsystem::Get();
	IOnlineExternalUIPtr ExternalUI = OnlineSubsystem ? OnlineSubsystem->GetExternalUIInterface() : nullptr;
	if (!ExternalUI.IsValid())
	{
		UE_LOG(LogTemp, Warning, TEXT("ShowInviteUI: external UI interface unavailable."));
		return false;
	}

	// Returns false if the Steam overlay is disabled for this user.
	const bool bShown = ExternalUI->ShowInviteUI(0, MySessionName);
	if (!bShown)
	{
		UE_LOG(LogTemp, Warning, TEXT("ShowInviteUI: overlay did not open (is the Steam overlay enabled?)."));
	}
	return bShown;
}

bool UMultiplayerSessionsSubsystem::HasActiveSession() const
{
	return SessionInterface.IsValid() && SessionInterface->GetNamedSession(MySessionName) != nullptr;
}

void UMultiplayerSessionsSubsystem::OnSessionUserInviteAccepted(const bool bWasSuccessful, const int32 ControllerId, FUniqueNetIdPtr UserId, const FOnlineSessionSearchResult& InviteResult)
{
	if (!bWasSuccessful || !InviteResult.IsValid())
	{
		UE_LOG(LogTemp, Warning, TEXT("OnSessionUserInviteAccepted: invite was not valid."));
		ServerJoinDel.Broadcast(false);
		return;
	}

	if (!SessionInterface.IsValid())
	{
		return;
	}

	// Let the UI switch into a "joining friend's game" state before anything travels.
	InviteJoinStartedDel.Broadcast();

	// Cancel any pending name-based search so OnFindSessionsComplete doesn't race us.
	ServerNameToFind = "";

	if (HasActiveSession())
	{
		// Hosting or already a client: we must leave the current session first or JoinSession fails with AlreadyInSession.
		// Destroying the session as host will disconnect anyone connected to us.
		PendingInviteResult = InviteResult; // copy - the reference is only valid for this callback
		PendingInviteControllerId = ControllerId;
		bJoinInviteAfterDestroy = true;
		SessionInterface->DestroySession(MySessionName);
		return;
	}

	UE_LOG(LogTemp, Warning, TEXT("OnSessionUserInviteAccepted: joining invited session."));
	SessionInterface->JoinSession(ControllerId, MySessionName, InviteResult);
}

void UMultiplayerSessionsSubsystem::OnCreateSessionComplete(FName SessionName, bool WasSuccessful)
{
	// session was successfully created - so lets do some stuff
	ServerCreateDel.Broadcast(WasSuccessful);

	if (WasSuccessful)
	{
		GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, "Successfuly created server");
		UE_LOG(LogTemp, Warning, TEXT("Successfuly created server"));

		UCoopGameInstance* GI = Cast<UCoopGameInstance>(GetGameInstance());
		if (!GI)
		{
			UE_LOG(LogTemp, Error, TEXT("OnCreateSessionComplete: could not get CoopGameInstance."));
			return;
		}

		GI->TravelToLevel(PendingLevel, PendingCheckpointID);
	}
}

void UMultiplayerSessionsSubsystem::OnDestroySessionComplete(FName SessionName, bool WasSuccessful)
{
	// session was successfully destroyed
	if (CreateServerAfterDestroy)
	{
		CreateServerAfterDestroy = false;
		CreateServer(DestroyServerName);
		return;
	}

	if (bJoinInviteAfterDestroy)
	{
		bJoinInviteAfterDestroy = false;
		if (WasSuccessful && PendingInviteResult.IsValid() && SessionInterface.IsValid())
		{
			UE_LOG(LogTemp, Warning, TEXT("OnDestroySessionComplete: previous session destroyed, joining invited session."));
			SessionInterface->JoinSession(PendingInviteControllerId, MySessionName, PendingInviteResult);
		}
		else
		{
			UE_LOG(LogTemp, Warning, TEXT("OnDestroySessionComplete: could not destroy previous session, invite join aborted."));
			ServerJoinDel.Broadcast(false);
		}
		return;
	}

	if (bReturnToMainMenuAfterDestroy)
	{
		bReturnToMainMenuAfterDestroy = false;
		APlayerController* PC = GetGameInstance()->GetFirstLocalPlayerController();
		if (PC)
		{
			PC->ClientTravel(TEXT("/Game/Dynamic/MainMenu/MainMenu"), ETravelType::TRAVEL_Absolute);
		}
	}
}

void UMultiplayerSessionsSubsystem::OnFindSessionsComplete(bool WasSuccessful)
{
	// successfully finished searching, but didnt necessarily find something to join
	if (!WasSuccessful) return;
	if (ServerNameToFind.IsEmpty()) return;

	const TArray<FOnlineSessionSearchResult>& Results = SessionSearch->SearchResults;
	bool bFoundResult = false;
	FOnlineSessionSearchResult CorrectResult;

	if (Results.Num() > 0)
	{
		for (const FOnlineSessionSearchResult& Result : Results)
		{
			if (Result.IsValid())
			{
				FString ServerName = "No-name";
				Result.Session.SessionSettings.Get(FName("SERVER_NAME"), ServerName);

				if (ServerName.Equals(ServerNameToFind))
				{
					CorrectResult = Result; // copy by value - safe to use after the loop
					bFoundResult = true;
					break;
				}
			}
		}

		if (bFoundResult)
		{
			GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, "Successfully found - joining");
			UE_LOG(LogTemp, Warning, TEXT("Successfully found - joining"));
			SessionInterface->JoinSession(0, MySessionName, CorrectResult);
		}
		else
		{
			GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, "Unsuccessful join but we found results");
			UE_LOG(LogTemp, Warning, TEXT("Unsuccessful join but we found results"));
			// we are not joining the server
			ServerNameToFind = "";
			ServerJoinDel.Broadcast(false);
		}
	}
	else
	{
		GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, "Unsuccessful join but no results");
		UE_LOG(LogTemp, Warning, TEXT("Unsuccessful join but no results"));
		// we are not joining the server
		ServerJoinDel.Broadcast(false);
	}
}

void UMultiplayerSessionsSubsystem::OnJoinSessionComplete(FName SessionName, EOnJoinSessionCompleteResult::Type Result)
{
	GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, "Joining");
	ServerJoinDel.Broadcast(Result == EOnJoinSessionCompleteResult::Success);

	if (Result == EOnJoinSessionCompleteResult::Success)
	{
		FString Address = "";
		UE_LOG(LogTemp, Warning, TEXT("OnJoinSessionComplete: Result=%d"), (int32)Result);
		bool Success = SessionInterface->GetResolvedConnectString(SessionName, Address);
		UE_LOG(LogTemp, Warning, TEXT("ResolvedConnectString: Success=%d Address='%s'"), Success, *Address);
		if (Success)
		{
			// Invite accepts can arrive mid-level-transition, when there is no local player controller yet.
			UGameInstance* GI = GetGameInstance();
			APlayerController* PlayerController = GI ? GI->GetFirstLocalPlayerController() : nullptr;
			if (PlayerController)
			{
				GEngine->AddOnScreenDebugMessage(-1, 15.0f, FColor::Cyan, "player controller");
				PlayerController->ClientTravel(Address, ETravelType::TRAVEL_Absolute);
			}
			else
			{
				UE_LOG(LogTemp, Warning, TEXT("OnJoinSessionComplete: no local player controller available to travel."));
			}
		}
		else
		{
			UE_LOG(LogTemp, Warning, TEXT("Could not get connect string."));
		}
	}
	else
	{
		UE_LOG(LogTemp, Warning, TEXT("Could not join session."));
	}
}



