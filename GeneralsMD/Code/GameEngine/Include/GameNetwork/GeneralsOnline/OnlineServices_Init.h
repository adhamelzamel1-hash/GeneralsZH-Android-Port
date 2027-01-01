#pragma once

#include "NGMP_include.h"

#include <thread>
#include <memory>

class HTTPManager;

class NGMP_OnlineServices_AuthInterface;
class NGMP_OnlineServices_LobbyInterface;
class NGMP_OnlineServices_RoomsInterface;
class NGMP_OnlineServices_StatsInterface;
class NGMP_OnlineServices_MatchmakingInterface;
class NGMP_OnlineServices_SocialInterface;

class NetworkMesh;

enum class EScreenshotType : int
{
	SCREENSHOT_TYPE_LOADSCREEN = 0,
	SCREENSHOT_TYPE_GAMEPLAY = 1,
	SCREENSHOT_TYPE_SCORESCREEN = 2
};

// GeneralsX @feature Android port 02/10/2026 The service's integrated anti-cheat probes upload
// to presigned S3 URLs it hands out: the gameplay screenshot with the PROBE message, the
// loading-screen one with START_GAME, the score-screen one and the replay with the match
// outcome reply. The image or replay is often ready before its URL (or the other way round),
// so each waits for the other, matched by match id. Upstream OnlineServices_Init.cpp.
struct S3ScreenshotEntry
{
	std::vector<uint8_t> vecBytes;
	std::string strSignedURI;
	EScreenshotType screenshotType = EScreenshotType::SCREENSHOT_TYPE_GAMEPLAY;
};

struct CachedMatchUpload
{
	uint64_t dataMatchID = 0;
	std::vector<uint8_t> bytes;
	uint64_t uriMatchID = 0;
	std::string signedURI;
};

#include <mutex>
#include <atomic>

// GeneralsX @bugfix Android port 10/07/2026 this literal Windows-style path
// doesn't correspond to a real library anywhere in our build (we link
// CURL::libcurl via CMake instead) -- Clang honors #pragma comment(lib,...)
// cross-platform via an ELF "dependent libraries" directive, so on Android
// (lld) this became a hard link error: "unable to find library from
// dependent library specifier: libcurl/libcurl.lib" for every object file
// that (transitively) includes this header.
#if defined(_WIN32)
#pragma comment(lib, "libcurl/libcurl.lib")
#endif


#include <curl/curl.h>
#include <chrono>
#include "GeneralsOnline_Settings.h"
#include "GameClient/DisplayStringManager.h"
#include "Common/GameEngine.h"

enum EWebSocketMessageID
{
	UNKNOWN = -1,
	NETWORK_ROOM_CHAT_FROM_CLIENT = 1,
	NETWORK_ROOM_CHAT_FROM_SERVER = 2,
	NETWORK_ROOM_CHANGE_ROOM = 3,
	NETWORK_ROOM_MEMBER_LIST_UPDATE = 4,
	NETWORK_ROOM_MARK_READY = 5,
	LOBBY_CURRENT_LOBBY_UPDATE = 6,
	NETWORK_ROOM_LOBBY_LIST_UPDATE = 7,
	ANTICHEAT_MESSAGE = 8, // GeneralsX @tweak Android port 02/10/2026 named as the service names it (was UNUSED_PLACEHOLDER)
	PLAYER_NAME_CHANGE = 9,
	LOBBY_ROOM_CHAT_FROM_CLIENT = 10,
	LOBBY_CHAT_FROM_SERVER = 11,
	NETWORK_SIGNAL = 12,
	START_GAME = 13,
	PING = 14,
	PONG = 15,
	PROBE = 16,
	NETWORK_CONNECTION_START_SIGNALLING = 17,
	NETWORK_CONNECTION_DISCONNECT_PLAYER = 18,
	NETWORK_CONNECTION_CLIENT_REQUEST_SIGNALLING = 19,
	MATCHMAKING_ACTION_JOIN_PREARRANGED_LOBBY = 20,
	MATCHMAKING_ACTION_START_GAME = 21,
	MATCHMAKING_MESSAGE = 22,
	START_GAME_COUNTDOWN_STARTED = 23,
	LOBBY_REMOVE_PASSWORD = 24,
	LOBBY_CHANGE_PASSWORD = 25,
	FULL_MESH_CONNECTIVITY_CHECK_HOST_REQUESTS_BEGIN = 26,
	FULL_MESH_CONNECTIVITY_CHECK_RESPONSE = 27,
	FULL_MESH_CONNECTIVITY_CHECK_RESPONSE_COMPLETE_TO_HOST = 28,
	SOCIAL_NEW_FRIEND_REQUEST = 29,
	SOCIAL_FRIEND_CHAT_MESSAGE_CLIENT_TO_SERVER = 30,
	SOCIAL_FRIEND_CHAT_MESSAGE_SERVER_TO_CLIENT = 31,
	SOCIAL_FRIEND_ONLINE_STATUS_CHANGED = 32,
	SOCIAL_SUBSCRIBE_REALTIME_UPDATES = 33,
	SOCIAL_UNSUBSCRIBE_REALTIME_UPDATES = 34,
	SOCIAL_FRIENDS_OVERALL_STATUS_UPDATE = 35,
	SOCIAL_FRIEND_FRIEND_REQUEST_ACCEPTED_BY_TARGET = 36,
	SOCIAL_FRIENDS_LIST_DIRTY = 37,
	SOCIAL_CANT_ADD_FRIEND_LIST_FULL = 38,
	PROBE_RESP = 39,
	// GeneralsX @feature Android port 02/10/2026 The rest of the service's current list
	// (GenOnlineService/Constants.cs); only the keepalive probe is handled so far.
	AC_REGISTER_PLAYER = 40,
	AC_DEREGISTER_PLAYER = 41,
	WS_KEEPALIVE = 42,
	WS_KEEPALIVE_CLIENT = 43,
	MATCHMAKING_ACTION_REQUEUE = 44,
	MATCHMAKING_ACTION_SETUP_PROGRESS = 45,
	MODERATION_NOTICE = 46,
	MODERATION_COMMAND = 47,
	MODERATION_COMMAND_RESULT = 48
};

enum class EQoSRegions
{
	UNKNOWN = -1,
	WestUS = 0,
	CentralUS = 1,
	WestEurope = 2, 
	SouthCentralUS = 3,
	NorthEurope = 4,
	NorthCentralUS = 5,
	EastUS = 6,
	BrazilSouth = 7,
	AustraliaEast = 8,
	JapanWest = 9,
	AustraliaSoutheast = 10,
	EastAsia = 11,
	JapanEast = 12,
	SoutheastAsia = 13,
	SouthAfricaNorth = 14,
	UaeNorth = 15
};

enum class EGOTearDownReason
{
	UNKNOWN = -1,
	LOST_CONNECTION = 0,
	USER_LOGOUT = 1,
	USER_REQUESTED_SILENT = 2,
	// GeneralsX @bugfix Android port 03/10/2026 From upstream: the session could not be renewed.
	AUTH_FAILED = 3
};

class WebSocket
{
public:
	WebSocket();
	~WebSocket();
	void Connect(const char* url, bool bIsReconnect, std::function<void(void)> fnWebsocketConnectedCallback);
	void Disconnect();

	bool IsConnected()
	{
		return m_bConnected;
	}

	std::vector<char> m_vecWSPartialBuffer;

	std::vector<std::string> m_vecQueuedOutboungMsgs;

	std::function<void(void)> m_fnWebsocketConnectedCallback = nullptr;

	void Shutdown();

	// GeneralsX @refactor Android port 01/01/2027 Only the messages a lobby channel
	// actually carries are sent from here now. The ones the old service did with its
	// own bookkeeping -- joining a group room, marking ready, changing the persona
	// name, lobby password, friend-list subscriptions -- are database calls against
	// the Supabase RPCs, and live with the code that owns the room (LobbyInterface)
	// or the profile (AuthInterface).
	void SendData_FriendMessage(UnicodeString& msg, int64_t target_user_id);
	void SendData_LobbyChatMessage(UnicodeString& msg, bool bIsAction, bool bIsAnnouncement, bool bShowAnnouncementToHost);

	void SendData_RequestSignalling(int64_t targetUserID);
	void SendData_Signalling(int64_t targetUserID, std::vector<uint8_t> vecPayload);
	void SendData_StartGame();

	void SendData_CountdownStarted();

	std::function<void(bool, std::list<std::pair<int64_t, int64_t>>)> m_cbOnConnectivityCheckComplete = nullptr;
	void SendData_StartFullMeshConnectivityCheck(std::function<void(bool, std::list<std::pair<int64_t, int64_t>>)> cbOnConnectivityCheckComplete);

	void Tick();

	int Ping();

	void Send(const char* message);

	// GeneralsX @feature Android port 01/01/2027 Supabase Realtime relays a
	// lobby's traffic over a private Phoenix channel named "room:<uuid>", and
	// the join -- not the transport connect -- is the step that runs the row
	// level security check. JoinRoomChannel is therefore what actually admits
	// the player to a lobby's traffic; the socket re-joins by itself after a
	// reconnect with the same room id.
	void JoinRoomChannel(const std::string& strRoomID);
	void LeaveRoomChannel();
	bool IsInRoomChannel() { return m_bChannelJoined && !m_strRoomChannel.empty(); }
	// Broadcast pushes must carry the join_ref of the channel they belong to.
	const std::string& GetRoomChannelJoinRef() { return m_strChannelJoinRef; }
	std::string NextPhoenixRef();

	// GeneralsX @feature Android port 01/01/2027 Framing helpers for the Phoenix
	// transport Supabase Realtime speaks. BuildBroadcastFrame wraps one of the
	// engine's own JSON messages in the channel push frame; HandleInboundFrame
	// sorts a parsed inbound frame three ways: a game message it hands back, a
	// control frame it has already settled (the channel join result, the heartbeat
	// ack, close and error), or something that is not a frame at all. Only the
	// last is an error -- a heartbeat ack arrives once a second and is normal, so
	// reporting it as malformed buried the real ones.
	enum class EInboundFrame { MESSAGE, CONSUMED, MALFORMED };
	bool BuildBroadcastFrame(const char* szEngineMessage, std::string* strFrame);
	EInboundFrame HandleInboundFrame(const nlohmann::json& jsonFrame, nlohmann::json* jsonEngineMessage);

	// GeneralsX @feature Android port 01/01/2027 Puts one already-framed Phoenix
	// array on the wire (or queues the engine message behind it while offline).
	// Caller holds the socket lock, exactly as Tick() does.
	void TransmitFrame(const std::string& strFrame);
	void SendChannelJoin();

	// GeneralsX @feature Android port 01/01/2027 The old service echoed a
	// player's own chat back to them and the menus print on that echo, so a
	// channel configured with self:false has to supply it locally. One message
	// is drained per tick, mirroring the single frame the receive path reads.
	void QueueLocalEcho(const nlohmann::json& jsonIncomingShaped);
	std::vector<nlohmann::json> m_vecLocalEchoMsgs;

	// GeneralsX @feature Android port 01/01/2027 Chat rendering split out of the
	// message switch so the local echo and the channel copy share one code path.
	// A lobby has one chat, so the lobby delivery prints into whichever box is up.
	void DeliverLobbyChatMessage(nlohmann::json& jsonObject);
	void DeliverFriendChatMessage(nlohmann::json& jsonObject);

	// GeneralsX @feature Android port 01/01/2027 The whole-mesh connectivity
	// check used to be arbitrated by the service, which collected every peer's
	// report and answered the host. With a peer-to-peer channel the host is the
	// collector, so it needs to remember who was asked and what they said.
	struct MeshCheckPeer
	{
		int64_t userID = -1;
		std::vector<int64_t> vecConnected;
		std::vector<int64_t> vecConnecting;
		bool bResponded = false;
	};
	int64_t m_meshCheckID = 0;
	int64_t m_meshCheckStartedAt = -1;
	std::vector<MeshCheckPeer> m_vecMeshCheckPeers;
	const int64_t m_timeMeshCheckTimeout = 8000;
	void FinishMeshConnectivityCheck();

	// TODO_STEAM: clear this on connect
	std::queue<std::vector<uint8_t>> m_pendingSignals;

	bool AcquireLock()
	{
		return m_mutex.try_lock_for(std::chrono::milliseconds(1));
	}

	void ReleaseLock()
	{
		m_mutex.unlock();
	}

private:
	CURL* m_pCurlWS = nullptr;
    CURLM* m_pMulti = nullptr;
	struct curl_slist* m_pHeaders = nullptr;

	bool m_bConnected = false;

    const int maxReconnectAttempts_Frontend = 15;
	const int timeBetweenReconnectAttempts_Frontend = 1000;

	const int maxReconnectAttempts_Ingame = 240;
	const int timeBetweenReconnectAttempts_Ingame = 2500;
	bool m_bReconnecting = false;
    int m_numReconnectAttempts = 0;
    int64_t m_lastReconnectAttempt = -1;

	// GeneralsX @bugfix Android port 12/07/2026 A device log showed the very
	// first WebSocket connect of a session fail with a transient HTTP error
	// (curl 22) while the identical token/network succeeded on the next app
	// launch a minute later -- i.e. restarting the app was standing in for a
	// retry that this class already does for mid-session drops (see
	// m_bReconnecting above) but never did for the initial connect, which
	// gave up after exactly one attempt. Give the initial connect a few
	// retries of its own before surfacing "Could not connect" to the player.
	const int maxInitialConnectAttempts = 3;
	const int timeBetweenInitialConnectAttempts = 1500;
	bool m_bPendingInitialRetry = false;
	int m_numInitialConnectAttempts = 0;
	int64_t m_lastInitialConnectAttempt = -1;

	std::string m_strWebsocketAddr;

	int64_t m_lastPong = -1;
	int64_t m_lastPing = -1;
	const int64_t m_timeBetweenUserPings = 1000;
	const int64_t m_timeForWSTimeout = 20000;

	// GeneralsX @feature Android port 01/01/2027 Phoenix channel state for the
	// Supabase Realtime transport: the room uuid whose channel is joined, the
	// join_ref the server echoed back, and a monotonically increasing ref
	// string stamped on every push so its phx_reply can be matched. The
	// heartbeat replaces the old protocol's PING/PONG pair -- its reply is what
	// keeps m_lastPong fresh, so the existing timeout/reconnect logic works
	// unchanged.
	std::string m_strRoomChannel;
	std::string m_strChannelJoinRef;
	bool m_bChannelJoined = false;
	bool m_bChannelJoinPending = false;
	int64_t m_lastChannelJoinTry = -1;
	int64_t m_nextPhoenixRef = 0;

	std::atomic<bool> m_bShuttingDown = false;

	std::recursive_timed_mutex m_mutex;
};

enum class ERoomFlags : int
{
	ROOM_FLAGS_DEFAULT = 0,
	ROOM_FLAGS_SHOW_ALL_MATCHES = 1
};

class NetworkRoom
{
public:
	NetworkRoom(int roomID, std::string strRoomName, ERoomFlags roomFlags)
	{
		m_RoomID = roomID;
		m_strRoomDisplayName.translate(AsciiString(strRoomName.c_str()));
		m_RoomFlags = roomFlags;
	}

	~NetworkRoom()
	{

	}

	int GetRoomID() const { return m_RoomID; }
	UnicodeString GetRoomDisplayName() const { return m_strRoomDisplayName; }
	ERoomFlags GetRoomFlags() const { return m_RoomFlags; }

private:
	int m_RoomID;
	UnicodeString m_strRoomDisplayName;
	ERoomFlags m_RoomFlags = ERoomFlags::ROOM_FLAGS_DEFAULT;
};

struct RegionResponse
{
	std::string countryCode;

    NLOHMANN_DEFINE_TYPE_INTRUSIVE(RegionResponse, countryCode)
};

struct ServiceConfig
{
	bool retry_signalling = false;
	bool use_mapped_port = true;
	int min_run_ahead_frames = 4;
	int ra_update_frequency_frames = 10;
	bool relay_all_traffic = false;
	int ra_slack_percent = 20;
	int frame_grouping_frames = 2;
	bool enable_host_migration = true;

	bool network_do_immediate_flush_per_frame = true;
	int network_send_flags = -1;

	int network_latency_logic_model = 0;

	bool use_default_config = false;
	int ra_slack_override_percent_in_default = 10;
	// GeneralsX @tweak Android port 01/01/2027 These two drove uploads to presigned S3 URLs the
	// old service handed out with a match's result. This backend stores nothing about a finished
	// match, so there is no URL to upload to: the flags are off by default rather than left
	// switched on and failing. Every other value here is now the whole configuration, because the
	// service that used to override it at startup is gone (see GetServiceConfig below).
	bool do_probes = false;
	bool do_replay_upload = false;

	int network_mesh_histogram_duration = 20000;

	bool ibra_ra_tweaks = false;
	float ibra_minslack_default = 0.25f;
	float ibra_maxslack_default = 1.f;

    float ibra_minslack_greaterthan300ms = 0.35f;
    float ibra_maxslack_greaterthan300ms = 1.f;

    float ibra_minslack_greaterthan200ms = 0.3f;
    float ibra_maxslack_greaterthan200ms = 1.f;

	
	NLOHMANN_DEFINE_TYPE_INTRUSIVE(ServiceConfig, retry_signalling, use_mapped_port, min_run_ahead_frames, ra_update_frequency_frames, relay_all_traffic,
		ra_slack_percent, frame_grouping_frames, enable_host_migration, network_do_immediate_flush_per_frame, network_send_flags, network_latency_logic_model,
		use_default_config, ra_slack_override_percent_in_default, do_probes, do_replay_upload, network_mesh_histogram_duration,
		ibra_ra_tweaks, ibra_minslack_default, ibra_maxslack_default, ibra_minslack_greaterthan300ms, ibra_maxslack_greaterthan300ms, ibra_minslack_greaterthan200ms, ibra_maxslack_greaterthan200ms)
};

class NGMP_OnlineServicesManager
{
private:
	static NGMP_OnlineServicesManager* m_pOnlineServicesManager;

public:

	static GenOnlineSettings Settings;

	

	NGMP_OnlineServicesManager();
	
	enum EEnvironment
	{
		DEV,
		TEST,
		PROD
	};

#if defined(USE_TEST_ENV)
	const static EEnvironment g_Environment = EEnvironment::TEST;
	#pragma message ("Building for TEST environment")
#elif defined(USE_DEBUG_ON_LIVE_SERVER)
	const static EEnvironment g_Environment = EEnvironment::PROD;
#pragma message ("Building for PROD environment (Debug Client)")
#else
	#if defined(_DEBUG)
		const static EEnvironment g_Environment = EEnvironment::DEV;
		#pragma message ("Building for DEV environment")
	#else
		const static EEnvironment g_Environment = EEnvironment::PROD;
		#pragma message ("Building for PROD environment")
	#endif
#endif
	static std::string GetAPIEndpoint(const char* szEndpoint);

	// GeneralsX @feature Android port 01/01/2027 GeneralsOnline's hosted backend
	// (api.playgenerals.online) no longer exists, so the lobby state and the
	// peer-to-peer signalling relay were moved to a Supabase project: Postgres
	// RPCs (go_*) for every room mutation, and the private Realtime channel
	// "room:<uuid>" for signalling, chat and the start broadcast. Only the
	// publishable (anon) key ships in the binary -- Row Level Security is what
	// keeps a player inside their own rooms, so there is nothing to leak.
	// A launcher-written file may point the client at another project.
	static const char* GetSupabaseURL();
	static const char* GetSupabaseAnonKey();
	// Called by the platform glue before login when the launcher supplies its own
	// project. Empty or null arguments keep the current value.
	static void SetSupabaseProject(const char* szURL, const char* szAnonKey);
	// wss://<project>/realtime/v1/websocket?apikey=<key>&vsn=2.0.0
	static std::string GetRealtimeWSURL();
	// https://<project>/rest/v1/rpc/<name>
	static std::string GetRpcURL(const char* szRpcName);
	// https://<project>/<path>
	static std::string GetProjectURL(const char* szPath);
	// apikey + JSON content type + the player's bearer token. Sent by value so
	// callers can hand the map straight to HTTPManager, which wants a mutable
	// reference.
	static std::map<std::string, std::string> GetSupabaseHeaders();

	// GeneralsX @feature Android port 01/01/2027 Calls one of the backend's
	// go_* functions. Every lobby operation in the new architecture is such a
	// call: the database applies the rule (is this player the host, is that slot
	// free, is the room still in the lobby) inside a transaction and answers with
	// the whole room state, or with an error the caller can show. The callback
	// runs on the HTTP completion thread with the parsed body -- an object on
	// success, the error document (code/message) otherwise.
	static void PostRpc(const char* szRpcName, const nlohmann::json& jsonArgs,
		std::function<void(bool bSuccess, int statusCode, nlohmann::json jsonBody)> cbOnDone,
		int timeoutMS = 10000);

	// GeneralsX @feature Android port 01/01/2027 Realtime relays a broadcast to
	// every member of the channel, so the engine tags its own messages with a
	// recipient id and drops the ones not addressed to it. One channel event
	// name carries all message types; the msg_id inside the payload selects the
	// handler, exactly as the old WebSocket protocol did.
	static const char* const GX_REALTIME_EVENT;
	static const char* const GX_REALTIME_TOPIC_PREFIX;

	static void CreateInstance()
	{
		if (m_pOnlineServicesManager == nullptr)
		{
			m_pOnlineServicesManager = new NGMP_OnlineServicesManager();
		}
	}

	static void DestroyInstance()
	{
		if (m_pOnlineServicesManager != nullptr)
		{
			m_pOnlineServicesManager->Shutdown();

			delete m_pOnlineServicesManager;
			m_pOnlineServicesManager = nullptr;
		}
	}

	static NGMP_OnlineServicesManager* GetInstance()
	{
		return m_pOnlineServicesManager;
	}

	static std::shared_ptr<WebSocket> GetWebSocket()
	{
		if (m_pOnlineServicesManager != nullptr)
		{
			return m_pOnlineServicesManager->Internal_GetWebSocket();
		}

		return nullptr;
	}

	template<typename T>
	static T* GetInterface()
	{
		// need the root mgr first
		if (m_pOnlineServicesManager != nullptr)
		{
			if constexpr (std::is_same<T, NGMP_OnlineServices_AuthInterface>::value)
			{
				return m_pOnlineServicesManager->m_pAuthInterface;
			}
			else if constexpr (std::is_same<T, NGMP_OnlineServices_LobbyInterface>::value)
			{
				return m_pOnlineServicesManager->m_pLobbyInterface;
			}
			else if constexpr (std::is_same<T, NGMP_OnlineServices_RoomsInterface>::value)
			{
				return m_pOnlineServicesManager->m_pRoomInterface;
			}
			else if constexpr (std::is_same<T, NGMP_OnlineServices_StatsInterface>::value)
			{
				return m_pOnlineServicesManager->m_pStatsInterface;
			}
			else if constexpr (std::is_same<T, NGMP_OnlineServices_MatchmakingInterface>::value)
			{
				return m_pOnlineServicesManager->m_pMatchmakingInterface;
			}
			else if constexpr (std::is_same<T, NGMP_OnlineServices_SocialInterface>::value)
			{
				return m_pOnlineServicesManager->m_pSocialInterface;
			}
		}

		return nullptr;
	}

	static std::thread::id g_MainThreadID;

	static NetworkMesh* GetNetworkMesh();

	void Shutdown();

	void WaitForScreenshotThreads();

	// GeneralsX @bugfix Android port 11/07/2026 defined out-of-line in
	// OnlineServices_Init.cpp instead of inline here -- NGMP_interfaces.h
	// includes this header BEFORE OnlineServices_Auth.h/LobbyInterface.h/
	// RoomsInterface.h, so an inline body here would delete through those
	// classes' forward declarations (still incomplete at this point) in
	// every translation unit, silently deferring their implicit
	// destructors' definition to link time -- and since no other TU ever
	// destroys these types where they're complete, the linker fails with
	// "undefined symbol: NGMP_OnlineServices_*Interface::~...()". Defining
	// the body in the .cpp (after NGMP_interfaces.h has been fully expanded)
	// lets the compiler see the complete types and inline their implicit
	// destructors directly, with no external symbol required.
	~NGMP_OnlineServicesManager();

	std::shared_ptr<WebSocket> Internal_GetWebSocket() const { return m_pWebSocket; }
	HTTPManager* GetHTTPManager() const { return m_pHTTPManager; }

	void CancelUpdate();
	void LaunchPatcher();
	void StartDownloadUpdate(std::function<void(void)> cb);
	void ContinueUpdate();

	static void CaptureScreenshot(bool bResizeForTransmit, std::function<void(std::vector<unsigned char>)> cbOnDataAvailable);
	static void CaptureScreenshotToDisk();
	// strURI empty: the URL arrives later (loading screen, score screen)
	static void CaptureScreenshotForProbe(EScreenshotType screenshotType, std::string strURI);

	void SetScreenshotS3URI_StartMatch(const std::string& strURI);
	void SetScreenshotS3URI_EndMatch(uint64_t matchID, std::string strURI);
	void SetScreenshotS3URI_Replay(uint64_t matchID, std::string strURI);

	static bool g_bAdvancedNetworkStats;
	static void ToggleAdvancedNetworkStats() { g_bAdvancedNetworkStats = !g_bAdvancedNetworkStats; }
	static bool IsAdvancedNetworkStatsEnabled() { return g_bAdvancedNetworkStats; }

	void OnLogin(ELoginResult loginResult, const char* szWSAddr, std::function<void(void)> fnWebsocketConnectedCallback);
	
	void Init();

	void Tick();

	void ProcessMOTD(const char* szMOTD)
	{
		m_strMOTD = std::string(szMOTD);
	}

	std::string& GetMOTD() { return m_strMOTD; }

	void SetPendingFullTeardown(EGOTearDownReason reason) { m_bPendingFullTeardown = true; m_teardownReason = reason; }
	bool IsPendingFullTeardown() const { return m_bPendingFullTeardown; }
	EGOTearDownReason GetTeardownReason() const { return m_teardownReason; }
	void ConsumePendingFullTeardown() { m_bPendingFullTeardown = false; }

	void ResetPendingFullTeardownReason() { m_teardownReason = EGOTearDownReason::UNKNOWN; }

private:
		
		

		std::string GetPatcherDirectoryPath();

public:
	NGMP_OnlineServices_AuthInterface* m_pAuthInterface = nullptr;
	NGMP_OnlineServices_LobbyInterface* m_pLobbyInterface = nullptr;
	NGMP_OnlineServices_RoomsInterface* m_pRoomInterface = nullptr;
	NGMP_OnlineServices_StatsInterface* m_pStatsInterface = nullptr;
	NGMP_OnlineServices_MatchmakingInterface* m_pMatchmakingInterface = nullptr;
	NGMP_OnlineServices_SocialInterface* m_pSocialInterface = nullptr;

	ServiceConfig& GetServiceConfig() { return m_ServiceConfig; }

private:
	// main thread SS Upload
	static std::mutex m_ScreenshotMutex;
	static std::vector<S3ScreenshotEntry> m_vecGuardedSSData;

	// waiting for their URL or their bytes, all under m_ScreenshotMutex
	static std::vector<uint8_t> m_vecCachedScreenshotBytes_MatchStart;
	static std::string m_strCachedScreenshot_MatchStart_S3URI;
	static CachedMatchUpload m_cachedMatchEndUpload;
	static CachedMatchUpload m_cachedReplayUpload;
	static void CacheMatchUploadBytes(CachedMatchUpload& upload, uint64_t matchID, std::vector<uint8_t> data);
	static void CacheMatchUploadURI(CachedMatchUpload& upload, uint64_t matchID, std::string uri);
	void UploadToS3(const std::string& strURI, std::vector<uint8_t> vecBytes, const char* szContentType, const char* szWhat);

	// Screenshot thread management
	std::vector<std::thread*> m_vecScreenshotThreads;
	std::mutex m_mutexScreenshotThreads;

	ServiceConfig m_ServiceConfig;

	HTTPManager* m_pHTTPManager = nullptr;

	std::shared_ptr<WebSocket> m_pWebSocket;

	std::string m_strMOTD;

	EGOTearDownReason m_teardownReason = EGOTearDownReason::UNKNOWN;
	bool m_bPendingFullTeardown = false;

	std::queue<std::string> m_vecFilesToDownload;
	std::queue<int64_t> m_vecFilesSizes;
	std::vector<std::string> m_vecFilesDownloaded;
	std::function<void(void)> m_updateCompleteCallback = nullptr;

	std::string m_patcher_name;
	std::string m_patcher_path;
	int64_t m_patcher_size;
};
