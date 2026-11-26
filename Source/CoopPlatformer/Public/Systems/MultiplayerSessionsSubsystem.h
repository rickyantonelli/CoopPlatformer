// Copyright Ricky Antonelli

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Interfaces/OnlineSessionInterface.h"
#include "OnlineSessionSettings.h"
#include "Systems/ENovaLevel.h"
#include "MultiplayerSessionsSubsystem.generated.h"

class UNetDriver;
class IOnlineSubsystem;

UENUM(BlueprintType)
enum class ELobbySessionState : uint8
{
	Idle,
	Creating,
	Destroying,
	Searching,
	Joining,
	Connecting,
	InLobby,
	StartingGame,
	InGame,
	Leaving,
	Failed
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FServerCreateDelegate, bool, WasSuccessful);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FServerJoinDelegate, bool, WasSuccessful);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FInviteJoinStartedDelegate);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FLobbySessionStateDelegate, ELobbySessionState, NewState);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FLobbySessionErrorDelegate, const FString&, Message);
DECLARE_DYNAMIC_MULTICAST_DELEGATE(FLobbySessionReadyDelegate);

/** Local online-session lifecycle. Replicated lobby data lives in ALobbyGameState. */
UCLASS()
class COOPPLATFORMER_API UMultiplayerSessionsSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	UMultiplayerSessionsSubsystem();
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/** Starts an invite-first lobby. True means the asynchronous request was accepted. */
	UFUNCTION(BlueprintCallable, Category = "Lobby")
	bool HostLobby(ENovaLevel Level = ENovaLevel::World1, int32 CheckpointID = -1);

	UFUNCTION(BlueprintCallable, Category = "Lobby")
	bool SetLobbySelection(ENovaLevel Level, int32 CheckpointID = -1);

	/** Host-only; the server also checks there are exactly two connected members. */
	UFUNCTION(BlueprintCallable, Category = "Lobby")
	bool StartLobbyGame();

	UFUNCTION(BlueprintPure, Category = "Lobby")
	bool CanStartLobbyGame() const;

	/** Legacy entry point retained for existing Blueprints; still hosts the selected gameplay map directly. */
	UFUNCTION(BlueprintCallable)
	void CreateServer(FString ServerName);

	/** Legacy name search retained for existing Blueprints. */
	UFUNCTION(BlueprintCallable)
	void FindServer(FString ServerName);

	UFUNCTION(BlueprintCallable, Category = "Lobby")
	void ReturnToMainMenu();

	/** Requests Steam's invite overlay. A true result is not confirmation the overlay was displayed. */
	UFUNCTION(BlueprintCallable, Category = "Lobby")
	bool ShowInviteUI();

	UFUNCTION(BlueprintPure, Category = "Lobby")
	bool HasActiveSession() const;

	UFUNCTION(BlueprintPure, Category = "Lobby")
	bool IsHostingSession() const;

	UFUNCTION(BlueprintPure, Category = "Lobby")
	bool IsBusy() const;

	UFUNCTION(BlueprintPure, Category = "Lobby")
	ELobbySessionState GetSessionState() const { return SessionState; }

	UFUNCTION(BlueprintPure, Category = "Lobby")
	FString GetLastError() const { return LastError; }

	UPROPERTY(BlueprintAssignable)
	FServerCreateDelegate ServerCreateDel;

	/** Success now means the joined map has loaded, not just that Steam accepted the join. */
	UPROPERTY(BlueprintAssignable)
	FServerJoinDelegate ServerJoinDel;

	UPROPERTY(BlueprintAssignable)
	FInviteJoinStartedDelegate InviteJoinStartedDel;

	UPROPERTY(BlueprintAssignable, Category = "Lobby")
	FLobbySessionStateDelegate OnSessionStateChanged;

	UPROPERTY(BlueprintAssignable, Category = "Lobby")
	FLobbySessionErrorDelegate OnSessionError;

	/** Fires after arrival for either the host or a joining client. */
	UPROPERTY(BlueprintAssignable, Category = "Lobby")
	FLobbySessionReadyDelegate OnSessionReady;

	/** Gameplay destination, deliberately separate from LobbyMap. Retained for existing selectors. */
	UPROPERTY(BlueprintReadWrite, Category = "Travel")
	ENovaLevel PendingLevel = ENovaLevel::World1;

	UPROPERTY(BlueprintReadWrite, Category = "Travel")
	int32 PendingCheckpointID = INDEX_NONE;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Lobby|Travel")
	TSoftObjectPtr<UWorld> LobbyMap;

	/** Bound to the current world's online subsystem, rather than the global PIE instance. */
	IOnlineSessionPtr SessionInterface;

	/** Called by the game instance's scoped failure handlers. */
	void HandleConnectionFailure(UWorld* World, UNetDriver* NetDriver, const FString& Message);

private:
	enum class EOperation : uint8 { None, HostLobby, LegacyHost, FindAndJoin, JoinInvite, Leave, Recover, StartGame };

	UPROPERTY(Transient)
	ELobbySessionState SessionState = ELobbySessionState::Idle;

	UPROPERTY(Transient)
	FString LastError;

	EOperation Operation = EOperation::None;
	IOnlineSubsystem* OnlineService = nullptr;
	FName MySessionName;
	FString RequestedServerName;
	FString ServerNameToFind;
	FString ExpectedMap;
	FString PendingAddress;
	TSharedPtr<FOnlineSessionSearch> SessionSearch;
	FOnlineSessionSearchResult PendingInviteResult;
	int32 PendingInviteControllerId = 0;
	bool bDestroyPending = false;
	bool bTravelIssued = false;
	bool bCreateReported = false;
	bool bHostAfterMenu = false;
	double Deadline = 0.0;
	TWeakObjectPtr<UWorld> TravelSourceWorld;
	TWeakObjectPtr<UNetDriver> IgnoredOldNetDriver;
	FTSTicker::FDelegateHandle TickerHandle;
	FDelegateHandle CreateHandle;
	FDelegateHandle DestroyHandle;
	FDelegateHandle FindHandle;
	FDelegateHandle JoinHandle;
	FDelegateHandle InviteHandle;

	bool EnsureSessionInterface();
	bool RequestHost(const FString& ServerName, bool bLobby);
	bool ContinueOperation();
	bool DestroyCurrentSession();
	bool CreateRequestedSession();
	bool JoinRequestedSession();
	bool QueueServerTravel(const FString& MapPath);
	void QueueMenuTravel();
	bool TickSession(float DeltaSeconds);
	void CompleteArrival();
	void ResetOperation();
	void SetState(ELobbySessionState NewState);
	bool ReportError(const FString& Message);
	void FailOperation(const FString& Message, bool bCleanupSession = true);
	void OnCreateSessionComplete(FName SessionName, bool bWasSuccessful);
	void OnDestroySessionComplete(FName SessionName, bool bWasSuccessful);
	void OnFindSessionsComplete(bool bWasSuccessful);
	void OnJoinSessionComplete(FName SessionName, EOnJoinSessionCompleteResult::Type Result);
	void OnSessionUserInviteAccepted(bool bWasSuccessful, int32 ControllerId, FUniqueNetIdPtr UserId, const FOnlineSessionSearchResult& InviteResult);
};
