// Copyright Ricky Antonelli

#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "OnlineSessionSettings.h"
#include "Systems/ENovaLevel.h"
#include "MultiplayerSessionsSubsystem.generated.h"

// creating a custom delegate
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FServerCreateDelegate, bool, WasSuccessful); // name of delegate, type of parameter that we will accept, name of the parameter
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FServerJoinDelegate, bool, WasSuccessful);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FInviteJoinStartedDelegate);

/**
 * The MultiplayerSessionsSubsystem class handles:
 * Creating and destroying servers
 * Creating and destroying sessions
 * Joining and leaving sessions
 * Transporting the player to a listen server
 */
UCLASS()
class COOPPLATFORMER_API UMultiplayerSessionsSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()


public:
	/** Default constructor for UMultiplayerSessionsSubsystem*/
	UMultiplayerSessionsSubsystem();

	/** Overrides initialize to bind delegates */
	void Initialize(FSubsystemCollectionBase& Collection) override; // these exist in the parent so thats why we use override

	/** Overrides Deinitialize*/
	void Deinitialize() override;

	/** The session interface, that we bind delegates to */
	IOnlineSessionPtr SessionInterface;

	/**
	* Creates the server, sets properties, and destroys the server if needed
	* @param ServerName: The name of the server
	*/
	UFUNCTION(BlueprintCallable)
	void CreateServer(FString ServerName);

	/**
	* Destroys the current session and sends all local players back to the main menu.
	* The host should call this; clients are disconnected automatically when the session is destroyed.
	* If no session exists, travels to the main menu immediately.
	*/
	UFUNCTION(BlueprintCallable)
	void ReturnToMainMenu();

	/**
	* Finds the server
	* @param ServerName: The name of the server
	*/
	UFUNCTION(BlueprintCallable)
	void FindServer(FString ServerName);

	/**
	* Opens the Steam overlay's "Invite Friends" dialog for the current session.
	* Only meaningful while hosting a session. Requires the Steam overlay to be enabled.
	* @return true if the overlay was opened
	*/
	UFUNCTION(BlueprintCallable)
	bool ShowInviteUI();

	/**
	* @return true if this game instance currently has a named session (hosting or joined as a client)
	*/
	UFUNCTION(BlueprintPure)
	bool HasActiveSession() const;

	/**
	* When the session created delegate has been fired, travels the server
	* @params SessionName: The name of the session
	* @params WasSuccessful: Whether the session was created successfully
	*/
	void OnCreateSessionComplete(FName SessionName, bool WasSuccessful);

	/**
	* When the session destroyed delegate has been fired
	* @params SessionName: The name of the session
	* @params WasSuccessful: Whether the session was created successfully
	*/
	void OnDestroySessionComplete(FName SessionName, bool WasSuccessful);

	/**
	* When the join session delegate has been fired, joins the server
	* @params SessionName: The name of the session
	* @params WasSuccessful: Whether the session was created successfully
	*/
	void OnJoinSessionComplete(FName SessionName, EOnJoinSessionCompleteResult::Type Result);

	/**
	* When the find session delegate has been fired, attempts to join the server
	* @params WasSuccessful: Whether the session was created successfully
	*/
	void OnFindSessionsComplete(bool WasSuccessful);

	/**
	* Fired by the online subsystem when the local user accepts a Steam invite or uses "Join Game" from the friends list.
	* Covers both in-game accepts (GameLobbyJoinRequested) and cold launches (+connect_lobby on the command line).
	* If we are already in a session (hosting or client), destroys it first and joins from OnDestroySessionComplete.
	* @params bWasSuccessful: Whether Steam resolved the invite into a valid search result
	* @params ControllerId: Local user index that accepted the invite
	* @params UserId: Net id of the local user
	* @params InviteResult: The session to join
	*/
	void OnSessionUserInviteAccepted(const bool bWasSuccessful, const int32 ControllerId, FUniqueNetIdPtr UserId, const FOnlineSessionSearchResult& InviteResult);

	/** For creating a server after we destroy the last */
	bool CreateServerAfterDestroy;

	/** When true, OnDestroySessionComplete will ClientTravel to the main menu. */
	bool bReturnToMainMenuAfterDestroy = false;

	/** When true, OnDestroySessionComplete will join PendingInviteResult. */
	bool bJoinInviteAfterDestroy = false;

	/** Invite we are waiting to join once the current session is destroyed. */
	FOnlineSessionSearchResult PendingInviteResult;

	/** Local user index that accepted the pending invite. */
	int32 PendingInviteControllerId = 0;

	/** The name of the server to destroy */
	FString DestroyServerName;

	/** The name of the server to find */
	FString ServerNameToFind;

	/** The session name */
	FName MySessionName;

	/** The FOnlineSessionSearch to look for a session */
	TSharedPtr<FOnlineSessionSearch> SessionSearch;

	/** The delegate for creating a server */
	UPROPERTY(BlueprintAssignable)
	FServerCreateDelegate ServerCreateDel;

	/** The delegate for destroying a server */
	UPROPERTY(BlueprintAssignable)
	FServerJoinDelegate ServerJoinDel;

	/** Fired when a Steam invite has been accepted and we have started joining (or destroying our session to join). UI should show a "joining" state. */
	UPROPERTY(BlueprintAssignable)
	FInviteJoinStartedDelegate InviteJoinStartedDel;

	/** The level to travel to when the session is created. */
	UPROPERTY(BlueprintReadWrite, Category = "Travel")
	ENovaLevel PendingLevel = ENovaLevel::World1;

	/** Checkpoint to teleport to after loading. -1 = no teleport (default). */
	UPROPERTY(BlueprintReadWrite, Category = "Travel")
	int32 PendingCheckpointID = -1;

};

