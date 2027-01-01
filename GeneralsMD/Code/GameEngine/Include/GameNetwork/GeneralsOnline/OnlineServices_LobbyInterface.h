#pragma once

#include "NGMP_include.h"
#include "OnlineServices_RoomsInterface.h"
#include "GameNetwork/GameInfo.h"
#include <chrono>
#include "Common/PlayerList.h"
#include "Common/Player.h"
#include "GameClient/InGameUI.h"
#include "GameLogic/VictoryConditions.h"
#include <set>

extern NGMPGame* TheNGMPGame;

struct LobbyMemberEntry : public NetworkMemberBase
{

	uint16_t preferredPort;
	// NOTE: NetworkMemberBase is not deserialized

	int side = -1;
	int color = -1;
	int team = -1;
	int startpos = -1;
	bool has_map = false;

	uint16_t m_SlotIndex = 999999;
	uint16_t m_SlotState = SlotState::SLOT_OPEN;

	std::string region;
	int latency = 0;

	bool IsHuman() const
	{
		return user_id != -1 && m_SlotState == SlotState::SLOT_PLAYER;
	}
};

enum class ELobbyType
{
	UNKNOWN = -1,
	CustomGame = 0,
	QuickMatch = 1
};

// GeneralsX @refactor Android port 01/01/2027 Every field gained a default: a LobbyEntry is
// now built by copying one of these and filling in what the room's settings document
// carried, so a key the host never set (a lobby created before superweapons were limited,
// say) reads as the same value the game itself would use rather than as whatever bytes the
// stack had lying around.
struct LobbyEntry
{
	int64_t lobbyID = -1;

	// GeneralsX @feature Android port 01/01/2027 The service knew a lobby by an integer it
	// handed out; the room here is a Postgres row, so it has a uuid (which names the realtime
	// channel), a short code a player can type to find it, and a state ("waiting", "ingame",
	// "closed") that says whether it is still a lobby at all.
	std::string room_uuid;
	std::string code;
	std::string state;

	// GeneralsX @feature Android port 01/01/2027 The settings document, kept verbatim. The
	// server never interprets it beyond "name" and "password", so this is the client's own
	// storage -- and the reason changing one setting means sending the whole document: it is
	// easier to merge a copy of what we have than to guess what the other keys held. It also
	// carries the AI slots, which are not members because a member is a person with a login.
	nlohmann::json settings;

	int64_t owner = -1;
	std::string name;
	std::string map_name;
	std::string map_path;
	bool map_official = false;
	int current_players = 0;
	int max_players = 0;
	bool vanilla_teams = false;
	uint32_t starting_cash = 0;
	bool limit_superweapons = false;
	bool track_stats = false;
	bool allow_observers = false;
	uint16_t max_cam_height = 0;

	uint32_t exe_crc = 0;
	uint32_t ini_crc = 0;

	uint64_t match_id = 0;

	ELobbyType lobby_type = ELobbyType::UNKNOWN;

	int rng_seed = -1;

	bool passworded = false;
	std::string password;

	std::vector<LobbyMemberEntry> members;

	std::string region;
	int latency = 0;
};

enum class EJoinLobbyResult
{
	JoinLobbyResult_Success, // The room was joined.
	JoinLobbyResult_FullRoom,       // The room is full.
	JoinLobbyResult_BadPassword,    // An incorrect password (or none) was given for a passworded room.
	JoinLobbyResult_JoinFailed, // Generic failure.
	// GeneralsX @bugfix Android port 07/11/2026 - ported from upstream GeneralsOnline, used by WOLLobbyMenu.cpp
	JoinLobbyResult_AnticheatMismatch // Anticheat mismatch
};

enum class ELobbyJoinability
{
	LobbyJoinability_Public,
	LobbyJoinability_FriendsOnly,
};

struct LobbyMemberEntry;
struct LobbyEntry;

class NGMP_OnlineServices_LobbyInterface
{
public:
	NGMP_OnlineServices_LobbyInterface();
	void StopMatchStartCountdownIfRunning();
	void SearchForLobbies(std::function<void()> onStartCallback, std::function<void(std::vector<LobbyEntry>)> onCompleteCallback);
	void DeregisterForSearchForLobbiesCallback()
	{
		m_fnCallbackSearchForLobbiesComplete = nullptr;
	}
	std::function<void(std::vector<LobbyEntry>)> m_fnCallbackSearchForLobbiesComplete = nullptr;

	std::function<void(std::string)> m_fnCallbackMatchmakingMessage = nullptr;
	void RegisterForMatchmakingMessageCallback(std::function<void(std::string)> cb)
	{
		m_fnCallbackMatchmakingMessage = cb;
	}

	void DeregisterForMatchmakingMessageCallback()
	{
		m_fnCallbackMatchmakingMessage = nullptr;
	}

	void InvokeMatchmakingMessageCallback(std::string str)
	{
		if (m_fnCallbackMatchmakingMessage != nullptr)
		{
			m_fnCallbackMatchmakingMessage(str);
		}
	}

	void InvokeMatchmakingStartGameCallback()
	{
		if (m_fnCallbackMatchmakingStartGame != nullptr)
		{
			m_fnCallbackMatchmakingStartGame();
		}
	}

	std::function<void()> m_fnCallbackMatchmakingStartGame = nullptr;
	void RegisterForMatchmakingStartGameCallback(std::function<void()> cb)
	{
		m_fnCallbackMatchmakingStartGame = cb;
	}

	void DeregisterForMatchmakingStartGameCallback()
	{
		m_fnCallbackMatchmakingStartGame = nullptr;
	}

	std::function<void()> m_fnCallbackMatchmakingMatchFound = nullptr;
	void RegisterForMatchmakingMatchFoundCallback(std::function<void()> cb)
	{
		m_fnCallbackMatchmakingMatchFound = cb;
	}

	void DeRegisterForMatchmakingMatchFoundCallback()
	{
		m_fnCallbackMatchmakingMatchFound = nullptr;
	}

	void InvokeMatchmakingMatchFoundCallback()
	{
		if (m_fnCallbackMatchmakingMatchFound != nullptr)
		{
			m_fnCallbackMatchmakingMatchFound();
		}
	}
	

	// updates
	void UpdateCurrentLobby_Map(UnicodeString strMap, AsciiString strMapPath, bool bIsOfficial, int newMaxPlayers);
	void UpdateCurrentLobby_LimitSuperweapons(bool bLimitSuperweapons);
	void UpdateCurrentLobby_StartingCash(UnsignedInt startingCashValue);

	void UpdateCurrentLobby_HasMap();

	void UpdateCurrentLobby_MySide(int side, int updatedStartPos);
	void UpdateCurrentLobby_MyColor(int side);
	void UpdateCurrentLobby_MyStartPos(int side);
	void UpdateCurrentLobby_MyTeam(int side);

	// AI
	void UpdateCurrentLobby_AIColor(int slot, int color);
	void UpdateCurrentLobby_AISide(int slot, int side, int updatedStartPos);
	void UpdateCurrentLobby_AITeam(int slot, int team);
	void UpdateCurrentLobby_AIStartPos(int slot, int startpos);

	void UpdateCurrentLobbyMaxCameraHeight(uint16_t maxCameraHeight);

	void SetJoinability(ELobbyJoinability joinabilityFlag);

	void UpdateCurrentLobby_KickUser(int64_t userID, UnicodeString name);
	void UpdateCurrentLobby_SetSlotState(uint16_t slotIndex, uint16_t slotState);

	void UpdateCurrentLobby_ForceReady();

	// GeneralsX @feature Android port 01/01/2027 The four lobby actions that were WebSocket
	// pushes (start, ready, set password, clear password) are RPC calls now, so they live here
	// rather than on the socket. StartGame is the durable half of the host pressing start: the
	// channel push tells everyone at once, this makes the room "ingame" so a player who missed
	// the push still starts on their next poll, and the database is what refuses the press while
	// somebody is not ready.
	void StartGame();
	void SetReady(bool bReady);
	void SetLobbyPassword(std::string strPassword);
	void RemoveLobbyPassword();

	// GeneralsX @bugfix Android port 07/11/2026 - sync with upstream: callback now reports success/failure, needed by WOLQuickMatchMenu.cpp/WOLGameSetupMenu.cpp callers.
	// The room as the database sees it, from go__room_state: lobby fields, then a member vector
	// with one entry per game slot (a person, an AI, or an open/closed seat). fnCallback runs
	// once with whether the room is still there -- false means it was closed or we were kicked,
	// and this has already left the lobby.
	void UpdateRoomDataCache(std::function<void(bool)> fnCallback = nullptr);

	void SetLobbyListDirty()
	{
		m_bLobbyListDirty = true;
	}

	void ConsumeLobbyListDirtyFlag()
	{
		m_bLobbyListDirty = false;
	}

	bool IsLobbyListDirty()
	{
		return m_bLobbyListDirty;
	}

	UnicodeString m_PendingCreation_LobbyName;
	UnicodeString m_PendingCreation_InitialMapDisplayName;
	AsciiString m_PendingCreation_InitialMapPath;
	void CreateLobby(UnicodeString strLobbyName, UnicodeString strInitialMapName, AsciiString strInitialMapPath, bool bIsOfficial, int initialMaxSize, bool bVanillaTeamsOnly, bool bTrackStats, uint32_t startingCash, bool bPassworded, std::string strPassword, bool bAllowObservers);

	void OnJoinedOrCreatedLobby(bool bAlreadyUpdatedDetails, std::function<void(void)> fnCallback);

	UnicodeString GetCurrentLobbyDisplayName();
	UnicodeString GetCurrentLobbyMapDisplayName();
	AsciiString GetCurrentLobbyMapPath();

	void SendChatMessageToCurrentLobby(UnicodeString& strChatMsgUnicode, bool bIsAction);
	void SendAnnouncementMessageToCurrentLobby(UnicodeString& strAnnouncementMsgUnicode, bool bShowToHost);

	void InvokeCreateLobbyCallback(bool bSuccess)
	{
		if (m_cb_CreateLobbyPendingCallback != nullptr)
		{
			m_cb_CreateLobbyPendingCallback(bSuccess);
		}
	}


	LobbyEntry& GetCurrentLobby()
	{
		return m_CurrentLobby;
	}

	NGMPGame* GetCurrentGame()
	{
		return TheNGMPGame;
	}

	// lobby roster
	std::function<void()> m_RosterNeedsRefreshCallback = nullptr;
	void RegisterForRosterNeedsRefreshCallback(std::function<void()> cb)
	{
		m_RosterNeedsRefreshCallback = cb;
	}

	void DeregisterForRosterNeedsRefreshCallback()
	{
		m_RosterNeedsRefreshCallback = nullptr;
	}

	// TODO_NGMP: Better support for packet callbacks
	std::function<void()> m_callbackStartGamePacket = nullptr;
	void RegisterForGameStartPacket(std::function<void()> cb)
	{
		m_callbackStartGamePacket = cb;
	}

	void DeregisterForGameStartPacket()
	{
		m_callbackStartGamePacket = nullptr;
	}

	void Tick();

	int64_t GetCurrentLobbyOwnerID()
	{
		return m_CurrentLobby.owner;
	}

	LobbyMemberEntry GetRoomMemberFromIndex(int index)
	{
		// TODO_NGMP: Optimize data structure
		if (index < m_CurrentLobby.members.size())
		{
			return m_CurrentLobby.members.at(index);
		}

		return LobbyMemberEntry();
	}

	LobbyMemberEntry GetRoomMemberFromID(int64_t userid)
	{
		for (const LobbyMemberEntry& lobbyMember : m_CurrentLobby.members)
		{
			if (lobbyMember.user_id == userid)
			{
				return lobbyMember;
			}
		}

		return LobbyMemberEntry();
	}

	std::vector<LobbyMemberEntry>& GetMembersListForCurrentRoom()
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Refreshing network room roster");
		return m_CurrentLobby.members;
	}

	void RegisterForCreateLobbyCallback(std::function<void(bool)> callback)
	{
		m_cb_CreateLobbyPendingCallback = callback;
	}

	void DeregisterForCreateLobbyCallback()
	{
		m_cb_CreateLobbyPendingCallback = nullptr;
	}

	void ApplyLocalUserPropertiesToCurrentNetworkRoom();

	void SetCurrentLobby_AcceptState(bool bAccepted)
	{

	}

	bool IsHost();

	// GeneralsX @bugfix Android port 02/10/2026 Who was in the lobby before us decides which side
	// of a pair that cannot connect gives up (upstream d60a850c9): only the later joiner leaves,
	// so a newcomer on a bad network no longer makes an established player drop out.
private:
	std::set<int64_t> m_setMembersBeforeUs;
	bool m_bJoinOrderKnown = false;
	void ResetJoinOrder();
	void RecordJoinOrder(const std::vector<LobbyMemberEntry>& members);

public:
	// true if userID was already in the lobby when we joined, i.e. we are the later joiner of that pair
	bool JoinedAfter(int64_t userID) const
	{
		return m_bJoinOrderKnown && m_setMembersBeforeUs.contains(userID);
	}

	bool IsJoinOrderKnown() const
	{
		return m_bJoinOrderKnown;
	}

	bool IsLobbyMember(int64_t userID) const
	{
		for (const LobbyMemberEntry& member : m_CurrentLobby.members)
		{
			if (member.user_id == userID)
			{
				return true;
			}
		}
		return false;
	}

	std::function<void(LobbyMemberEntry)> m_cbPlayerDoesntHaveMap = nullptr;
	void RegisterForPlayerDoesntHaveMapCallback(std::function<void(LobbyMemberEntry)> cb)
	{
		m_cbPlayerDoesntHaveMap = cb;
	}

	void DeregisterForPlayerDoesntHaveMapCallback()
	{
		m_cbPlayerDoesntHaveMap = nullptr;
	}

	std::function<void(void)> m_OnCannotConnectToLobbyCallback = nullptr;
	void RegisterForCannotConnectToLobbyCallback(std::function<void(void)> cb)
	{
			m_OnCannotConnectToLobbyCallback = cb;
	}

	void DeregisterForCannotConnectToLobbyCallback()
	{
		m_OnCannotConnectToLobbyCallback = nullptr;
	}

	// GeneralsX @bugfix Android port 02/10/2026 Raised from inside the mesh's GNS callbacks and
	// dispatched by Tick once the mesh is done with them: the handler leaves the lobby, which
	// deletes the mesh while it is still inside RunCallbacks. Upstream 2e04467af.
	bool m_bCannotConnectToLobbyPending = false;
	void QueueCannotConnectToLobby()
	{
		m_bCannotConnectToLobbyPending = true;
	}

	std::function<void(UnicodeString strMessage, Color color)> m_OnChatCallback = nullptr;
	void RegisterForChatCallback(std::function<void(UnicodeString strMessage, Color color)> cb)
	{
		m_OnChatCallback = cb;
	}

	void DeregisterForChatCallback()
	{
		m_OnChatCallback = nullptr;
	}

	void RegisterForJoinLobbyCallback(std::function<void(EJoinLobbyResult)> cb)
	{
		m_callbackJoinedLobby = cb;
	}

	void DeregisterForJoinLobbyCallback()
	{
		m_callbackJoinedLobby = nullptr;
	}

	void ResetCachedRoomData()
	{
		m_CurrentLobby = LobbyEntry();

		if (m_RosterNeedsRefreshCallback != nullptr)
		{
			m_RosterNeedsRefreshCallback();
		}
	}

	bool IsInLobby() const { return m_CurrentLobby.lobbyID != -1; }

	NetworkMesh* GetNetworkMeshForLobby() { return m_pLobbyMesh; }

	// GeneralsX @feature Android port 01/01/2027 Opens a P2P connection from this side to every
	// lobby member the mesh has none for. Called from Tick. See the definition for why only the
	// lower user id of a pair dials and the other one waits to be asked.
	void KickMeshSignallingForMissingPeers();
	int64_t m_timeNextMeshKickMS = 0;

	void JoinLobby(LobbyEntry lobby, std::string strPassword);

	void LeaveCurrentLobby();

	void ResetHostMigrationFlags()
	{
		m_bHostMigrated = false;
		m_bPendingHostHasLeft = false;
	}

	LobbyEntry GetLobbyFromID(int64_t lobbyID);

	std::vector<LobbyEntry> m_vecLobbies;

	bool m_bHostMigrated = false;
	bool m_bPendingHostHasLeft = false;

	void StartAutoReadyCountdown()
	{
		m_timeStartAutoReadyCountdown = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	}

	void ClearAutoReadyCountdown()
	{
		m_timeStartAutoReadyCountdown = -1;
	}

	bool HasAutoReadyCountdown()
	{
		return m_timeStartAutoReadyCountdown != -1;
	}

	void SetLobbyTryingToJoin(LobbyEntry lobby)
	{
		m_LobbyTryingToJoin = lobby;
	}

	void ResetLobbyTryingToJoin()
	{
		m_LobbyTryingToJoin = LobbyEntry();
	}

	LobbyEntry GetLobbyTryingToJoin()
	{
		return m_LobbyTryingToJoin;
	}

	std::string GetLobbyTurnUsername() { return m_strTURNUsername; }
	std::string GetLobbyTurnToken() { return m_strTURNToken; }

	uint64_t GetCurrentMatchID()
	{
		return m_CurrentMatchID;
	}

private:
	std::function<void(bool)> m_cb_CreateLobbyPendingCallback = nullptr;

	// GeneralsX @feature Android port 01/01/2027 The three shapes every lobby edit takes now.
	// SendMySlot and SendHostSlot are one RPC each (go_update_my_slot for the row this player
	// owns, go_host_update_slot for someone else's, which the database refuses unless the
	// caller is the host); SendSettings writes the whole document back, which is what the map,
	// the cash, the camera height and the AI seats need, since those are not columns.
	// All three keep a copy of what they sent and, on failure, log it: the poll below is what
	// makes the screen match the room again either way.
	void SendMySlot(const nlohmann::json& jsonFields, std::function<void(bool)> cbOnDone = nullptr);
	void SendHostSlot(int64_t targetUserID, const nlohmann::json& jsonFields, std::function<void(bool)> cbOnDone = nullptr);
	void SendSettings(std::function<void(bool)> cbOnDone = nullptr);

	// GeneralsX @feature Android port 01/01/2027 Reads one go__room_state / go_list_lobbies
	// reply into the structures the menus read. Returns false when the room is not ours any
	// more -- closed, or this player is no longer in it -- which it has already left by then.
	// Applying a state also joins the realtime channel of the room it names, so the channel
	// always matches the lobby.
	bool ApplyRoomState(const nlohmann::json& jsonRoom);
	void BuildDenseMembers(LobbyEntry& lobbyEntry);

	// GeneralsX @feature Android port 01/01/2027 The service used to push the lobby and every
	// lobby list changed; a channel only carries what is broadcast on it, so the room is polled
	// while in a lobby and the list is marked stale on a timer. PollCurrentRoom does one read,
	// one at a time (m_bRoomPollInFlight), and PollLobbyListDirty only raises the flag the game
	// list already consumes.
	void PollCurrentRoom();
	void PollLobbyListDirty();
	int64_t m_nextRoomPollTime = 0;
	bool m_bRoomPollInFlight = false;
	int64_t m_nextListStaleTime = 0;

	// GeneralsX @feature Android port 01/01/2027 Ready is a database column now rather than a
	// socket push, and the lobby reads itself on a clock, so the value last written is kept to
	// stop every poll that redraws the same lobby from writing it again. -1 means nothing has
	// been sent for this lobby yet, which is what makes a fresh join send it once.
	int m_nReadySent = -1;

	// GeneralsX @feature Android port 01/01/2027 The host's start is seen both on the channel and
	// in the room state; whichever arrives first launches the game and this stops the other.
	bool m_bStartObserved = false;

	std::function<void(EJoinLobbyResult)> m_callbackJoinedLobby = nullptr;

	LobbyEntry m_CurrentLobby;

	// GeneralsX @feature Android port 01/01/2027 GeneralsOnline issued short-lived TURN
	// credentials with a lobby ticket; this backend issues none, so these stay empty and the mesh
	// is left with its own STUN servers (NetworkMesh.cpp) to find a route. The fields and their
	// getters remain because the mesh still asks, and because a relay is the first thing a
	// cross-NAT phone game needs if direct pairs ever fail.
	std::string m_strTURNUsername = "";
	std::string m_strTURNToken = "";

	// TODO_NGMP: cleanup
	NetworkMesh* m_pLobbyMesh = nullptr;

	bool m_bLobbyListDirty = false;

	int64_t m_timeStartAutoReadyCountdown = -1;

	bool m_bAttemptingToJoinLobby = false;
	LobbyEntry m_LobbyTryingToJoin;

	bool m_bSearchInProgress = false;

	bool m_bMarkedGameAsFinished = false;

	uint64_t m_CurrentMatchID = 0;
};
