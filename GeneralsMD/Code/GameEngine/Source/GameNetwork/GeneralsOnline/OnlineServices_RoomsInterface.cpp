#include "GameNetwork/GeneralsOnline/NGMP_interfaces.h"
#include "GameClient/GameText.h"
#include <algorithm>
#if defined(__ANDROID__) || defined(__linux__)
#include <link.h>
#endif
#include "GameNetwork/GeneralsOnline/NGMP_include.h"
// GeneralsX @bugfix Android port 10/07/2026 NetworkPacket.h/NetworkBitstream.h
// (P2P transport) deferred, see NGMP_include.h -- unused in this file beyond
// the include itself.
#include "GameNetwork/GeneralsOnline/json.hpp"
#include "GameNetwork/GeneralsOnline/OnlineServices_Init.h"
// GeneralsX @bugfix Android port 16/09/2026 This is the only unconditional
// P2P-transport dependency in this file -- every actual use of the complete
// NetworkMesh type below is already gated on GENERALS_ONLINE_ENABLE_P2P_TRANSPORT
// (pointer-only uses work fine against the forward declaration in
// NGMP_include.h/OnlineServices_Init.h), but this raw #include still pulled in
// the real definition -- and with it <steam/isteamnetworkingutils.h> -- on every
// platform, including the ones where GameNetworkingSockets is never linked
// (see the CMakeLists.txt if(ANDROID) guard on that library). Gate the include
// itself the same way.
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
#include "GameNetwork/GeneralsOnline/NetworkMesh.h"
#endif // GENERALS_ONLINE_ENABLE_P2P_TRANSPORT
#include "GameNetwork/GeneralsOnline/HTTP/HTTPManager.h"
#include "GameNetwork/GameSpy/PeerDefs.h"
#include "GameNetwork/GameSpyOverlay.h"
#include "Common/GameEngine.h"


WebSocket::WebSocket()
{
	m_pMulti = curl_multi_init();
	m_pHeaders = nullptr;
}

WebSocket::~WebSocket()
{
	Shutdown();

	if (m_pHeaders != nullptr)
	{
		curl_slist_free_all(m_pHeaders);
		m_pHeaders = nullptr;
	}
}

int WebSocket::Ping()
{
	// GeneralsX @feature Android port 01/01/2027 Supabase Realtime has no
	// application-level PING/PONG pair; the Phoenix heartbeat on the "phoenix"
	// topic is what proves the connection is still usable in both directions, and
	// HandleInboundFrame stamps m_lastPong from its reply, so the timeout and
	// reconnect logic below is unchanged. A raw WebSocket control frame would be
	// answered by whatever terminates TLS rather than by the channel itself, so it
	// proves less. Sent on the old one-second cadence.
	std::string strFrame = std::format("[null,\"{}\",\"phoenix\",\"heartbeat\",{{}}]", NextPhoenixRef());
	TransmitFrame(strFrame);

	return 0;
}


void WebSocket::Connect(const char* url, bool bIsReconnect, std::function<void(void)> fnWebsocketConnectedCallback)
{
	if (m_bConnected)
	{
		return;
	}

	m_lastPong = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

	// TODO_CACHE: Cleanup multi too
	if (m_pCurlWS != nullptr)
	{
        // cleanup
        curl_easy_cleanup(m_pCurlWS);
        m_pCurlWS = nullptr;
	}

    // Free old headers before creating new ones
	if (m_pHeaders != nullptr)
	{
		curl_slist_free_all(m_pHeaders);
		m_pHeaders = nullptr;
	}

	m_pCurlWS = curl_easy_init();

	if (m_pCurlWS != nullptr)
	{
		m_fnWebsocketConnectedCallback = fnWebsocketConnectedCallback;

		// GeneralsX @bugfix Android port 10/07/2026 CURLINFO_RESPONSE_CODE
		// requires a `long*` per libcurl's docs, not `int*` -- on LP64
		// platforms (Android arm64, unlike Windows LLP64 where long==int)
		// curl writes a full 8-byte long through this pointer, overflowing
		// a 4-byte int's stack storage by 4 bytes. Concrete, deterministic
		// stack corruption on the very first curl call in this whole
		// module's connect path -- the actual cause of the Online-button
		// crash. Same fix applied to the other two int/long curl mismatches
		// this module had (Tick() below, HTTPRequest.cpp's m_responseCode).
		long httpResponseCode = -1;
		// GeneralsX @bugfix Android port 03/10/2026 A retry passes m_strWebsocketAddr.c_str() as url,
		// and the assignment below freed that buffer before curl read it: the last retry of a failed
		// connect went out as "URL using bad/illegal format or missing URL". Copy first, use the copy.
		std::string strUrl(url);
		m_strWebsocketAddr = strUrl;
		curl_easy_setopt(m_pCurlWS, CURLOPT_URL, m_strWebsocketAddr.c_str());

		curl_easy_getinfo(m_pCurlWS, CURLINFO_RESPONSE_CODE, &httpResponseCode);

		curl_easy_setopt(m_pCurlWS, CURLOPT_CONNECT_ONLY, 2L); /* websocket style */

        // HTTP v1 seems to have a higher success rate of bypassing DPI
		curl_easy_setopt(m_pCurlWS, CURLOPT_HTTP_VERSION, (long)NGMP_OnlineServicesManager::Settings.Network_GetHTTPVersionForCurl());

#if _DEBUG
		curl_easy_setopt(m_pCurlWS, CURLOPT_SSL_VERIFYPEER, 0);
		curl_easy_setopt(m_pCurlWS, CURLOPT_SSL_VERIFYHOST, 0);

		curl_easy_setopt(m_pCurlWS, CURLOPT_VERBOSE, 1L);
#else
		curl_easy_setopt(m_pCurlWS, CURLOPT_SSL_VERIFYPEER, 0);
		curl_easy_setopt(m_pCurlWS, CURLOPT_SSL_VERIFYHOST, 0);
#endif


		// GeneralsX @bugfix Android port 01/01/2027 No session token on the handshake. The old
		// service authenticated the socket here, and Supabase's realtime does not: a bearer token
		// on the upgrade request makes it answer 401 "The token provided is not a valid JWT",
		// because its connection check only understands the older signing algorithm this project's
		// tokens are not using. The publishable key in the URL is what opens the socket, and the
		// player's token travels in each channel's phx_join payload instead (see JoinRoomChannel),
		// which is where private topics get their permissions from -- the same order the web client
		// uses, and measured working against this project.
		char szHeaderBuffer[8192] = { 0 };
        snprintf(szHeaderBuffer, sizeof(szHeaderBuffer), "is-reconnect: %s", bIsReconnect ? "true": "false");
		m_pHeaders = curl_slist_append(m_pHeaders, szHeaderBuffer);

		curl_easy_setopt(m_pCurlWS, CURLOPT_HTTPHEADER, m_pHeaders);

		//curl_easy_setopt(m_pCurl, CURLOPT_TIMEOUT_MS, 1000);

		/* Perform the request, res gets the return code */
		//CURLcode res = curl_easy_perform(m_pCurl);
		curl_multi_add_handle(m_pMulti, m_pCurlWS);
	}
}

void WebSocket::Disconnect()
{
	// GeneralsX @refactor Android port 01/01/2027 Joining a lobby is a property of
	// the socket, not of the player's intent, so it goes away with the socket. The
	// bookkeeping is cleared above the connected guard: a reconnect re-joins from
	// scratch (see Tick), and a stale join_ref handed to a new socket is refused.
	LeaveRoomChannel();

	if (!m_bConnected)
	{
		return;
	}

	if (m_pCurlWS != nullptr)
	{
		// send close
		size_t sent;
		(void)curl_ws_send(m_pCurlWS, "", 0, &sent, 0, CURLWS_CLOSE);

		// release headers
		if (m_pHeaders != nullptr)
		{
			curl_slist_free_all(m_pHeaders);
			m_pHeaders = nullptr;
		}

		// cleanup
		curl_easy_cleanup(m_pCurlWS);
		m_pCurlWS = nullptr;
	}

	m_vecWSPartialBuffer.clear();
}

void WebSocket::Send(const char* send_payload)
{
	if (!AcquireLock())
	{
		return;
	}

	if (!m_bConnected)
	{
		// just queue it instead -- the engine-shaped body, so the frame can be
		// built later with the join_ref of whichever channel we end up on.
		m_vecQueuedOutboungMsgs.push_back(std::string(send_payload));

		ReleaseLock();
		return;
	}

	std::string strFrame;
	if (BuildBroadcastFrame(send_payload, &strFrame))
	{
		TransmitFrame(strFrame);
	}

	ReleaseLock();
}

class WebSocketMessageBase
{
public:
	EWebSocketMessageID msg_id;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessageBase, msg_id)
};

class WebSocketMessage_NetworkStartSignalling : public WebSocketMessageBase
{
public:
	int64_t lobby_id;
	int64_t user_id;
	uint16_t preferred_port;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_NetworkStartSignalling, msg_id, lobby_id, user_id, preferred_port)
};

class WebSocketMessage_NetworkDisconnectPlayer : public WebSocketMessageBase
{
public:
	int64_t lobby_id;
	int64_t user_id;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_NetworkDisconnectPlayer, msg_id, lobby_id, user_id)
};

class WebSocketMessage_MatchmakingAction_JoinPrearrangedLobby : public WebSocketMessageBase
{
public:
	int64_t lobby_id;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_MatchmakingAction_JoinPrearrangedLobby, msg_id, lobby_id)
};


class WebSocketMessage_Social_FriendChatMessage_Incoming : public WebSocketMessageBase
{
public:
	int64_t source_user_id;
	int64_t target_user_id;
	std::string message;
	
	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_Social_FriendChatMessage_Incoming, msg_id, source_user_id, target_user_id, message)
};

class WebSocketMessage_Social_FriendStatusChanged : public WebSocketMessageBase
{
public:
	std::string display_name;
	bool online;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_Social_FriendStatusChanged, display_name, online)
};

class WebSocketMessage_Social_FriendRequestAccepted : public WebSocketMessageBase
{
public:
	std::string display_name;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_Social_FriendRequestAccepted, display_name)
};

class WebSocketMessage_FriendsOverallStatusUpdate : public WebSocketMessageBase
{
public:
	int num_online;
	int num_pending;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_FriendsOverallStatusUpdate, num_online, num_pending)
};

class WebSocketMessage_NetworkSignal : public WebSocketMessageBase
{
public:
	int64_t target_user_id = -1;
	std::vector<uint8_t> payload;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_NetworkSignal, target_user_id, payload)
};

class WebSocketMessage_LobbyChatIncoming : public WebSocketMessageBase
{
public:
	std::string message;
	bool action;
	bool announcement;
	bool show_announcement_to_host;
	int64_t user_id;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_LobbyChatIncoming, msg_id, message, action, announcement, show_announcement_to_host, user_id)
};

class WebSocketMessage_MatchmakingMessage : public WebSocketMessageBase
{
public:
	std::string message;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_MatchmakingMessage, msg_id, message)
};

class WebSocketMessage_Social_NewFriendRequest : public WebSocketMessageBase
{
public:
	std::string display_name;

	NLOHMANN_DEFINE_TYPE_INTRUSIVE(WebSocketMessage_Social_NewFriendRequest, msg_id, display_name)
};

static bool JSONDeserialize(const char* szBuffer, nlohmann::json* jsonObject)
{
	try
	{
		*jsonObject = nlohmann::json::parse(szBuffer);
		return true;
	}
	catch (nlohmann::json::exception& jsonException)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "JSONDeserialize: Unparsable JSON: %s (%s)", szBuffer, jsonException.what());
		return false;
	}
	catch (...)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "JSONDeserialize: Unparsable JSON: %s", szBuffer);
		return false;
	}

	return false;
}

template<typename T>
static bool JSONGetAsObject(nlohmann::json& jsonObject, T* outMsg)
{
	try
	{
		*outMsg = jsonObject.get<T>();

		return true;
	}
	catch (nlohmann::json::exception& jsonException)
	{
		std::string targetTypeName = typeid(T).name();
		NetworkLog(ELogVerbosity::LOG_RELEASE, "JSONGetAsObject: Unparsable JSON: Target Type is %s (%s)", targetTypeName.c_str(), jsonException.what());
		return false;
	}
	catch (...)
	{
		std::string targetTypeName = typeid(T).name();
		NetworkLog(ELogVerbosity::LOG_RELEASE, "JSONGetAsObject: Unparsable JSON: Target Type is %s", targetTypeName.c_str());
		return false;
	}

	return false;
}

// GeneralsX @feature Android port 02/10/2026 See WS_KEEPALIVE. Every object the dynamic linker
// has mapped into this process (the engine, SDL, the GPU driver, system libraries), with the size
// of its loaded segments -- the counterpart of the PC client's EnumProcessModulesEx list.
static std::vector<std::vector<std::string>> GetLoadedModulesForProbe()
{
	std::vector<std::vector<std::string>> vecModules;
#if defined(__ANDROID__) || defined(__linux__)
	dl_iterate_phdr([](struct dl_phdr_info* info, size_t, void* data) -> int
		{
			auto* pModules = static_cast<std::vector<std::vector<std::string>>*>(data);
			if (info->dlpi_name == nullptr || info->dlpi_name[0] == '\0')
			{
				return 0; // the main executable (app_process) and the vdso have no path here
			}
			uint64_t loadedSize = 0;
			for (int i = 0; i < info->dlpi_phnum; ++i)
			{
				if (info->dlpi_phdr[i].p_type == PT_LOAD)
				{
					loadedSize += info->dlpi_phdr[i].p_memsz;
				}
			}
			pModules->push_back({ std::string(info->dlpi_name), std::to_string(loadedSize) });
			return 0;
		}, &vecModules);
#endif
	return vecModules;
}

//static std::string strSignal = "str:1 ";
// GeneralsX @feature Android port 01/01/2027
// ===========================================================================
// Phoenix framing for the Supabase Realtime transport, which replaces the
// GeneralsOnline WebSocket protocol. A lobby's traffic is one private channel
// named "room:<uuid>" to the database and "realtime:room:<uuid>" on the wire
// (see GX_REALTIME_TOPIC_PREFIX for why both spellings are correct); joining it
// is the step the database's row level security
// evaluates, so a player who is not a member of the room is refused there rather
// than filtered after the fact. Every frame is a JSON array
// [join_ref, ref, topic, event, payload] -- the shape vsn=2.0.0 selects, checked
// against the live project. Text frames, not MessagePack: the server relays
// plain JSON and hands it back as text, which keeps both ends of this protocol
// inside the JSON library the engine already carries.
// ===========================================================================

std::string WebSocket::NextPhoenixRef()
{
	++m_nextPhoenixRef;
	return std::format("{}", m_nextPhoenixRef);
}

void WebSocket::TransmitFrame(const std::string& strFrame)
{
	if (strFrame.empty() || m_pCurlWS == nullptr)
	{
		return;
	}

	size_t sent = 0;
	CURLcode result = curl_ws_send(m_pCurlWS, strFrame.c_str(), strFrame.length(), &sent, 0, CURLWS_TEXT);

	if (result != CURLE_OK)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "curl_ws_send() failed: %s\n", curl_easy_strerror(result));
	}
}

bool WebSocket::BuildBroadcastFrame(const char* szEngineMessage, std::string* strFrame)
{
	if (szEngineMessage == nullptr || strFrame == nullptr)
	{
		return false;
	}

	nlohmann::json jsonMessage;
	try
	{
		jsonMessage = nlohmann::json::parse(szEngineMessage);
	}
	catch (const nlohmann::json::exception& jsonException)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Unparsable outgoing message dropped: %s", jsonException.what());
		return false;
	}

	// Nothing to push to until a channel is joined: a player outside every lobby
	// has no one to talk to, and the lobby joins the channel on entry.
	if (m_strRoomChannel.empty() || m_strChannelJoinRef.empty())
	{
		NetworkLog(ELogVerbosity::LOG_DEBUG, "[NGMP] Message dropped, no realtime channel joined");
		return false;
	}

	nlohmann::json jsonBroadcast;
	jsonBroadcast["type"] = "broadcast";
	jsonBroadcast["event"] = NGMP_OnlineServicesManager::GX_REALTIME_EVENT;
	jsonBroadcast["payload"] = jsonMessage;

	nlohmann::json jsonFrameArray = {
		m_strChannelJoinRef,
		NextPhoenixRef(),
		std::string(NGMP_OnlineServicesManager::GX_REALTIME_TOPIC_PREFIX) + m_strRoomChannel,
		"broadcast",
		jsonBroadcast
	};

	*strFrame = jsonFrameArray.dump();
	return true;
}

void WebSocket::SendChannelJoin()
{
	if (m_strRoomChannel.empty() || !m_bConnected)
	{
		return;
	}

	int64_t currTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	if (m_lastChannelJoinTry != -1 && currTime - m_lastChannelJoinTry < 2000)
	{
		// A refused join (kicked, room closed) must not turn into a retry storm;
		// the lobby's own polling notices the room is gone and leaves it.
		return;
	}
	m_lastChannelJoinTry = currTime;

	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	if (pAuthInterface == nullptr)
	{
		return;
	}

	std::string strRef = NextPhoenixRef();
	m_strChannelJoinRef = strRef;
	m_bChannelJoinPending = true;
	m_bChannelJoined = false;

	nlohmann::json jsonConfig;
	jsonConfig["private"] = true;
	// self:false is what makes the local echo below necessary; ack:true gets a
	// phx_reply per push, so a refused publish is visible in the log instead of
	// silently vanishing into a channel the player no longer belongs to.
	jsonConfig["broadcast"] = { { "self", false }, { "ack", true } };

	nlohmann::json jsonPayload;
	jsonPayload["config"] = jsonConfig;
	jsonPayload["access_token"] = pAuthInterface->GetAuthToken();

	nlohmann::json jsonFrameArray = {
		strRef, strRef,
		std::string(NGMP_OnlineServicesManager::GX_REALTIME_TOPIC_PREFIX) + m_strRoomChannel,
		"phx_join", jsonPayload
	};

	TransmitFrame(jsonFrameArray.dump());
}

void WebSocket::JoinRoomChannel(const std::string& strRoomID)
{
	if (strRoomID.empty())
	{
		return;
	}

	if (m_strRoomChannel == strRoomID && (m_bChannelJoined || m_bChannelJoinPending))
	{
		return;
	}

	m_strRoomChannel = strRoomID;
	m_strChannelJoinRef.clear();
	m_bChannelJoined = false;
	m_bChannelJoinPending = false;
	m_lastChannelJoinTry = -1;

	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Joining realtime channel for room %s", strRoomID.c_str());

	if (m_bConnected)
	{
		SendChannelJoin();
	}
}

void WebSocket::LeaveRoomChannel()
{
	if (m_strRoomChannel.empty())
	{
		return;
	}

	// phx_leave is more than politeness: Realtime caches the channel's publish
	// permission from the join-time policy check, so an open subscription can
	// still send after the player stops being a member until it is closed.
	if (m_bConnected && !m_strChannelJoinRef.empty())
	{
		nlohmann::json jsonFrameArray = {
			m_strChannelJoinRef, NextPhoenixRef(),
			std::string(NGMP_OnlineServicesManager::GX_REALTIME_TOPIC_PREFIX) + m_strRoomChannel,
			"phx_leave", nlohmann::json::object()
		};
		TransmitFrame(jsonFrameArray.dump());
	}

	m_strRoomChannel.clear();
	m_strChannelJoinRef.clear();
	m_bChannelJoined = false;
	m_bChannelJoinPending = false;
}

WebSocket::EInboundFrame WebSocket::HandleInboundFrame(const nlohmann::json& jsonFrame, nlohmann::json* jsonEngineMessage)
{
	if (jsonEngineMessage == nullptr || !jsonFrame.is_array() || jsonFrame.size() < 5)
	{
		return EInboundFrame::MALFORMED;
	}

	std::string strTopic = jsonFrame[2].is_string() ? jsonFrame[2].get<std::string>() : std::string();
	std::string strEvent = jsonFrame[3].is_string() ? jsonFrame[3].get<std::string>() : std::string();
	const nlohmann::json jsonPayload = jsonFrame.size() > 4 ? jsonFrame[4] : nlohmann::json::object();
	std::string strRef = jsonFrame[1].is_string() ? jsonFrame[1].get<std::string>() : std::string();

	int64_t currTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

	if (strEvent == "phx_reply")
	{
		std::string strStatus = jsonPayload.contains("status") && jsonPayload["status"].is_string()
			? jsonPayload["status"].get<std::string>() : std::string();

		if (strTopic == "phoenix")
		{
			// heartbeat ack -- the transport is alive.
			m_lastPong = currTime;
			return EInboundFrame::CONSUMED;
		}

		if (!strRef.empty() && strRef == m_strChannelJoinRef)
		{
			if (strStatus == "ok")
			{
				m_bChannelJoined = true;
				m_bChannelJoinPending = false;
				m_lastPong = currTime;
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Realtime channel %s joined", strTopic.c_str());
			}
			else
			{
				std::string strReason;
				if (jsonPayload.contains("response") && jsonPayload["response"].is_object()
					&& jsonPayload["response"].contains("reason") && jsonPayload["response"]["reason"].is_string())
				{
					strReason = jsonPayload["response"]["reason"].get<std::string>();
				}

				// The database refused the join: not a member any more (kicked, or
				// the room closed). The lobby poll sees the same thing and takes the
				// player out; nothing here needs to retry.
				m_bChannelJoined = false;
				m_bChannelJoinPending = false;
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Realtime channel %s refused: %s", strTopic.c_str(), strReason.c_str());
			}
			return EInboundFrame::CONSUMED;
		}

		if (strStatus != "ok")
		{
			// A push (broadcast) the server would not accept -- usually a message
			// raced a channel we had just left.
			NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Realtime push on %s refused: %s", strTopic.c_str(), strStatus.c_str());
		}
		return EInboundFrame::CONSUMED;
	}

	if (strEvent == "broadcast")
	{
		if (jsonPayload.is_object() && jsonPayload.contains("payload") && jsonPayload["payload"].is_object())
		{
			*jsonEngineMessage = jsonPayload["payload"];
			return jsonEngineMessage->contains("msg_id") ? EInboundFrame::MESSAGE : EInboundFrame::CONSUMED;
		}
		return EInboundFrame::MALFORMED;
	}

	if (strEvent == "phx_close")
	{
		m_bChannelJoined = false;
		if (!m_strRoomChannel.empty())
		{
			// Closed underneath us (the room was shut, or the server recycled the
			// channel) while the player is still in a lobby: re-join, which the
			// policy either confirms or refuses.
			m_bChannelJoinPending = true;
			m_lastChannelJoinTry = -1;
		}
		return EInboundFrame::CONSUMED;
	}

	if (strEvent == "phx_error")
	{
		m_bChannelJoined = false;
		m_bChannelJoinPending = !m_strRoomChannel.empty();
		m_lastChannelJoinTry = -1;
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Realtime channel %s errored", strTopic.c_str());
		return EInboundFrame::CONSUMED;
	}

	if (strEvent == "system")
	{
		std::string strMessage = jsonPayload.contains("message") && jsonPayload["message"].is_string()
			? jsonPayload["message"].get<std::string>() : std::string();
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Realtime system notice: %s", strMessage.c_str());
		return EInboundFrame::CONSUMED;
	}

	// A Realtime event this client has no case for (a presence diff, say). It is not
	// damage and it is not ours to act on, but silence here would hide a server change.
	NetworkLog(ELogVerbosity::LOG_DEBUG, "[NGMP] Ignoring realtime event '%s' on %s", strEvent.c_str(), strTopic.c_str());
	return EInboundFrame::CONSUMED;
}

void WebSocket::QueueLocalEcho(const nlohmann::json& jsonIncomingShaped)
{
	// Bounded: a player typing into a chat box generates a handful of messages,
	// and anything that cannot be echoed within a few ticks of sending it is
	// stale anyway.
	if (m_vecLocalEchoMsgs.size() >= 32)
	{
		m_vecLocalEchoMsgs.erase(m_vecLocalEchoMsgs.begin());
	}

	m_vecLocalEchoMsgs.push_back(jsonIncomingShaped);
}

void WebSocket::DeliverLobbyChatMessage(nlohmann::json& jsonObject)
{
	WebSocketMessage_LobbyChatIncoming chatData;
	if (!JSONGetAsObject(jsonObject, &chatData))
	{
		return;
	}

	NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pLobbyInterface == nullptr)
	{
		return;
	}

	int lobbySlot = -1;
	auto lobbyMembers = pLobbyInterface->GetMembersListForCurrentRoom();
	for (const auto& lobbyMember : lobbyMembers)
	{
		if (lobbyMember.user_id == chatData.user_id)
		{
			lobbySlot = lobbyMember.m_SlotIndex;
			break;
		}
	}

	UnicodeString unicodeStr(from_utf8(chatData.message).c_str());

	// no admin chat in lobby
	Color color = DetermineColorForChatMessage(EChatMessageType::CHAT_MESSAGE_TYPE_LOBBY, true, chatData.action, false, lobbySlot);

	// GeneralsX @refactor Android port 01/01/2027 The lobby menu prints its chat box
	// through the rooms interface and the game setup menu through the lobby
	// interface; the old service had two kinds of chat to feed them, a lobby has one
	// channel, so the line goes to whichever box is up. Both menus keep their own
	// registration, which is what stops a line from being printed into a window that
	// has already been torn down.
	if (pLobbyInterface->m_OnChatCallback != nullptr)
	{
		pLobbyInterface->m_OnChatCallback(unicodeStr, color);
	}

	NGMP_OnlineServices_RoomsInterface* pRoomsInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_RoomsInterface>();
	if (pRoomsInterface != nullptr && pRoomsInterface->m_OnChatCallback != nullptr)
	{
		pRoomsInterface->m_OnChatCallback(unicodeStr, color);
	}
}

void WebSocket::DeliverFriendChatMessage(nlohmann::json& jsonObject)
{
	WebSocketMessage_Social_FriendChatMessage_Incoming chatData;
	if (!JSONGetAsObject(jsonObject, &chatData))
	{
		return;
	}

	NGMP_OnlineServices_SocialInterface* pSocialInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_SocialInterface>();
	if (pSocialInterface != nullptr)
	{
		UnicodeString unicodeStr(from_utf8(chatData.message).c_str());
		pSocialInterface->OnChatMessage(chatData.source_user_id, chatData.target_user_id, unicodeStr);
	}
}

void WebSocket::FinishMeshConnectivityCheck()
{
	if (m_cbOnConnectivityCheckComplete == nullptr)
	{
		m_vecMeshCheckPeers.clear();
		m_meshCheckStartedAt = -1;
		return;
	}

	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pAuthInterface == nullptr)
	{
		m_cbOnConnectivityCheckComplete = nullptr;
		m_vecMeshCheckPeers.clear();
		m_meshCheckStartedAt = -1;
		return;
	}

	// The host's own links are part of the mesh too, and only it knows them.
	MeshCheckPeer self;
	self.userID = pAuthInterface->GetUserID();
	self.bResponded = true;
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
	NetworkMesh* pMesh = pLobbyInterface != nullptr ? pLobbyInterface->GetNetworkMeshForLobby() : nullptr;
	if (pMesh != nullptr)
	{
		for (auto& conn : pMesh->GetAllConnections())
		{
			if (conn.second.GetState() == EConnectionState::CONNECTED_DIRECT)
			{
				self.vecConnected.push_back(conn.first);
			}
			else if (conn.second.GetState() == EConnectionState::CONNECTING_DIRECT || conn.second.GetState() == EConnectionState::FINDING_ROUTE)
			{
				self.vecConnecting.push_back(conn.first);
			}
		}
	}
#else
	(void)pLobbyInterface;
#endif

	std::vector<MeshCheckPeer> reports = m_vecMeshCheckPeers;
	reports.push_back(self);

	std::list<std::pair<int64_t, int64_t>> missingConnections;
	for (const auto& from : reports)
	{
		for (const auto& to : reports)
		{
			if (from.userID == to.userID)
			{
				continue;
			}

			bool bLinked = std::find(from.vecConnected.begin(), from.vecConnected.end(), to.userID) != from.vecConnected.end();
			if (!bLinked)
			{
				missingConnections.push_back(std::make_pair(from.userID, to.userID));
			}
		}
	}

	bool bMeshComplete = missingConnections.empty();
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[MESH CHECK] Complete: %s, missing pairs: %d", bMeshComplete ? "yes" : "no", (int)missingConnections.size());

	std::function<void(bool, std::list<std::pair<int64_t, int64_t>>)> cb = m_cbOnConnectivityCheckComplete;
	m_cbOnConnectivityCheckComplete = nullptr;
	m_vecMeshCheckPeers.clear();
	m_meshCheckStartedAt = -1;

	cb(bMeshComplete, missingConnections);
}

void WebSocket::Tick()
{
    if (!AcquireLock())
    {
        return;
    }

	// attempting to reconnect?
	if (m_bReconnecting)
	{
		int64_t currTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

		int maxReconnectAttempts = (TheNGMPGame != nullptr && TheNGMPGame->isGameInProgress()) ? maxReconnectAttempts_Ingame : maxReconnectAttempts_Frontend;
		if (m_numReconnectAttempts >= maxReconnectAttempts)
		{
			// fully disconnect
            NetworkLog(ELogVerbosity::LOG_RELEASE, "Going to teardown (reconnect 1)");
            NGMP_OnlineServicesManager::GetInstance()->SetPendingFullTeardown(EGOTearDownReason::LOST_CONNECTION);
            m_bConnected = false;
            m_vecWSPartialBuffer.clear();

            // clear reconnection flags
            m_bReconnecting = false;
            m_numReconnectAttempts = 0;
            m_lastReconnectAttempt = -1;
		}
		else
		{
			int timeBetweenReconnectAttempts = (TheNGMPGame != nullptr && TheNGMPGame->isGameInProgress()) ? timeBetweenReconnectAttempts_Ingame : timeBetweenReconnectAttempts_Frontend;

            if (currTime - m_lastReconnectAttempt >= timeBetweenReconnectAttempts)
            {
                m_lastReconnectAttempt = currTime;
                ++m_numReconnectAttempts;

				Connect(m_strWebsocketAddr.c_str(), true, nullptr);
            }
		}
	}

	// GeneralsX @bugfix Android port 12/07/2026 mirrors the m_bReconnecting
	// backoff above, but for a retry of the *initial* connect (see
	// maxInitialConnectAttempts in OnlineServices_Init.h for why).
	if (m_bPendingInitialRetry)
	{
		int64_t currTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		if (currTime - m_lastInitialConnectAttempt >= timeBetweenInitialConnectAttempts)
		{
			m_bPendingInitialRetry = false;
			Connect(m_strWebsocketAddr.c_str(), false, m_fnWebsocketConnectedCallback);
		}
	}



	/*
	if (strSignal.length() == 6)
	{
		for (int i = 0; i < 5000 - 6; ++i)
		{
			if (i == 5000 - 6 - 1)
			{
				strSignal += "+";
			}
			else
			{
				strSignal += i % 2 == 0 ? 'a' : 'b';
			}
		}
	}

	WebSocket* pWS = NGMP_OnlineServicesManager::GetWebSocket();;
	pWS->SendData_Signalling(strSignal);
	*/

	// ping?
	int64_t currTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	if ((currTime - m_lastPing) > m_timeBetweenUserPings)
	{
		m_lastPing = currTime;
		Ping();
	};

	// GeneralsX @feature Android port 01/01/2027 A peer that left takes its mesh
	// report with it, and if the transport died mid-check nothing more will ever
	// arrive. Settle the check on the clock as well as on the last report, above
	// the connected guard below, so a host's start is never held by a silence.
	if (m_meshCheckStartedAt != -1)
	{
		int64_t checkTime = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		if (checkTime - m_meshCheckStartedAt >= m_timeMeshCheckTimeout)
		{
			FinishMeshConnectivityCheck();
		}
	}

    int numReqs = 0;
    curl_multi_perform(m_pMulti, &numReqs);
    curl_multi_poll(m_pMulti, NULL, 0, 0, NULL);

    {
        // Check for completed requests (initial connection only)
        int msgq = 0;
        CURLMsg* m = nullptr;
        while ((m = curl_multi_info_read(m_pMulti, &msgq)) != nullptr)
        {
            if (m->msg == CURLMSG_DONE)
            {
                CURL* pCurlHandle = m->easy_handle;

                if (pCurlHandle == m_pCurlWS) // shouldnt hear about anything else
                {
					// GeneralsX @bugfix Android port 10/07/2026 see Connect() above --
					// CURLINFO_RESPONSE_CODE needs a long*, not int*.
					long httpResponseCode = -1;
					curl_easy_getinfo(pCurlHandle, CURLINFO_RESPONSE_CODE, &httpResponseCode);

					/* Check for errors */
                    if (m->data.result != CURLE_OK)
                    {
                        m_bConnected = false;
                        m_vecWSPartialBuffer.clear();
                        NetworkLog(ELogVerbosity::LOG_RELEASE, "[WebSocket] Failed to connect (%d - %s)", m->data.result, curl_easy_strerror(m->data.result));

                        // reconnecting? give up eventually
                        if (m_bReconnecting)
                        {
                            int maxReconnectAttempts = (TheNGMPGame != nullptr && TheNGMPGame->isGameInProgress()) ? maxReconnectAttempts_Ingame : maxReconnectAttempts_Frontend;

                            if (m_numReconnectAttempts >= maxReconnectAttempts || (m->data.result == CURLE_HTTP_RETURNED_ERROR && httpResponseCode == 205)) // 205 = need full teardown
                            {
                                if (httpResponseCode == 205)
                                {
                                    NetworkLog(ELogVerbosity::LOG_RELEASE, "Going to teardown (reconnect 205)");
                                }
                                else
                                {
                                    NetworkLog(ELogVerbosity::LOG_RELEASE, "Going to teardown (reconnect 2)");
                                }

                                NGMP_OnlineServicesManager::GetInstance()->SetPendingFullTeardown(EGOTearDownReason::LOST_CONNECTION);
                                m_bConnected = false;
                                m_vecWSPartialBuffer.clear();

                                // clear reconnection flags
                                m_bReconnecting = false;
                                m_numReconnectAttempts = 0;
                                m_lastReconnectAttempt = -1;
                            }
                        }
                        else if (m_numInitialConnectAttempts < maxInitialConnectAttempts)
                        {
                            // GeneralsX @bugfix Android port 12/07/2026 retry
                            // the initial connect a few times (see
                            // maxInitialConnectAttempts) before giving up --
                            // a device log showed this exact failure
                            // ("HTTP response code said error") resolve
                            // itself on the very next app launch with no
                            // other change, i.e. a transient failure that a
                            // retry should absorb instead of forcing the
                            // player to restart the app.
                            ++m_numInitialConnectAttempts;
                            NetworkLog(ELogVerbosity::LOG_RELEASE, "[WebSocket] Initial connect attempt %d/%d failed (%d - %s), retrying",
                                m_numInitialConnectAttempts, maxInitialConnectAttempts, m->data.result, curl_easy_strerror(m->data.result));
                            m_bConnected = false;
                            m_vecWSPartialBuffer.clear();
                            m_bPendingInitialRetry = true;
                            m_lastInitialConnectAttempt = currTime;
                        }
                        else // give up for real
                        {
                            NetworkLog(ELogVerbosity::LOG_RELEASE, "Going to teardown (initial connect, HTTP %ld)", httpResponseCode);
                            m_bConnected = false;
                            m_vecWSPartialBuffer.clear();

                            // clear reconnection flags
                            m_bReconnecting = false;
                            m_numReconnectAttempts = 0;
                            m_lastReconnectAttempt = -1;
                            m_numInitialConnectAttempts = 0;

                            // GeneralsX @bugfix Android port 10/07/2026 the
                            // connected-callback no longer fires on failure
                            // (see above), so without this the "Connecting..."
                            // box put up by GeneralsOnline_AndroidGlue.cpp
                            // would just sit there forever with no feedback.
                            //
                            // GeneralsX @bugfix Android port 03/10/2026 ... and through
                            // AbortGeneralsOnlineStart: the services are torn down and the
                            // main menu gets its buttons back (they stayed hidden, and only
                            // killing the game helped), and a refused sign-in (401/403 on
                            // the upgrade) says so instead of quoting curl.
                            AbortGeneralsOnlineStart(httpResponseCode == 401 || httpResponseCode == 403,
                                curl_easy_strerror(m->data.result));
                        }
                    }
                    else
                    {
                        if (m_bReconnecting)
                        {
                            NetworkLog(ELogVerbosity::LOG_RELEASE, "[WebSocket] Re-Connected");
                        }
                        else
                        {
                            NetworkLog(ELogVerbosity::LOG_RELEASE, "[WebSocket] Connected");
                        }

                        /* connected and ready */
                        m_bConnected = true;
                        m_vecWSPartialBuffer.clear();

                        // clear reconnection flags
                        m_bReconnecting = false;
                        m_numReconnectAttempts = 0;
                        m_lastReconnectAttempt = -1;
                        m_numInitialConnectAttempts = 0;

                        // connecting is as good as a pong
                        m_lastPong = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

                        // GeneralsX @feature Android port 01/01/2027 a new transport
                        // is not a member of anything yet: the Phoenix channel join is
                        // what the database's row level security evaluates, so this
                        // reconnect has to re-join the lobby it was in (if any) before
                        // the connection is of any use to the player.
                        if (!m_strRoomChannel.empty())
                        {
                            m_bChannelJoined = false;
                            m_bChannelJoinPending = false;
                            m_lastChannelJoinTry = -1;
                            SendChannelJoin();
                        }

                        // GeneralsX @bugfix Android port 10/07/2026 this used
                        // to fire unconditionally, even in the m->data.result
                        // != CURLE_OK branch above -- so a connection that
                        // actually failed (confirmed via a real device log:
                        // "[WebSocket] Failed to connect (1 - Unsupported
                        // protocol)" immediately followed by "Going to
                        // teardown") still told the caller it succeeded,
                        // which is what let the game show "Connected to
                        // GeneralsOnline" and fire GetFriendsList/
                        // GetBlockList (both then got rejected 401, since
                        // there was never a real session). Only invoke this
                        // on the success path now.
                        if (m_fnWebsocketConnectedCallback != nullptr)
                        {
                            m_fnWebsocketConnectedCallback();
                        }
                    }
                }
            }
        }
    }

    if (!m_bConnected)
    {
        ReleaseLock();
        return;
    }

	// GeneralsX @feature Android port 01/01/2027 A join requested while the
	// transport was down (entering a lobby on a dropped link) goes out now.
	if (m_bChannelJoinPending && !m_bChannelJoined)
	{
		SendChannelJoin();
	}

	// send anything we have buffered (e.g. things that were queued while not connected)
	// GeneralsX @refactor Android port 01/01/2027 these are engine messages, not
	// frames: a Phoenix push carries the channel's join_ref, which a reconnect
	// changes, so each is wrapped at the moment it actually goes out. Swapping the
	// queue out first keeps Send() re-queueing into the vector being iterated from
	// ever looping.
	std::vector<std::string> vecQueuedMsgs;
	vecQueuedMsgs.swap(m_vecQueuedOutboungMsgs);
	for (std::string& strPayload : vecQueuedMsgs)
	{
		Send(strPayload.c_str());
	}

	// GeneralsX @feature Android port 01/01/2027 Deliver one locally echoed
	// message per tick. The channel is joined with self:false, so a player's own
	// chat never comes back to them the way the old service echoed it, and the
	// lobby menus print chat on receipt rather than on send. Same code path as an
	// incoming frame, so what the sender sees matches what the room sees.
	if (!m_vecLocalEchoMsgs.empty())
	{
		nlohmann::json jsonEcho = m_vecLocalEchoMsgs.front();
		m_vecLocalEchoMsgs.erase(m_vecLocalEchoMsgs.begin());

		EWebSocketMessageID echoID = EWebSocketMessageID::UNKNOWN;
		if (jsonEcho.contains("msg_id") && jsonEcho["msg_id"].is_number_integer())
		{
			echoID = (EWebSocketMessageID) jsonEcho["msg_id"].get<int>();
		}

		switch (echoID)
		{
		case EWebSocketMessageID::LOBBY_CHAT_FROM_SERVER:
			DeliverLobbyChatMessage(jsonEcho);
			break;

		case EWebSocketMessageID::SOCIAL_FRIEND_CHAT_MESSAGE_SERVER_TO_CLIENT:
			DeliverFriendChatMessage(jsonEcho);
			break;

		default:
			NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Unexpected local echo of message %d", (int) echoID);
			break;
		}
	}

	// do recv
	size_t rlen = 0;
	const struct curl_ws_frame* meta = nullptr;
	char bufferThisRecv[8196 * 4] = { 0 };

	CURLcode ret = CURL_LAST;
	ret = curl_ws_recv(m_pCurlWS, bufferThisRecv, sizeof(bufferThisRecv), &rlen, &meta);

	if (ret != CURLE_RECV_ERROR && ret != CURL_LAST && ret != CURLE_AGAIN && ret != CURLE_GOT_NOTHING)
	{
		NetworkLog(ELogVerbosity::LOG_DEBUG, "Got websocket msg: %s", bufferThisRecv);
		NetworkLog(ELogVerbosity::LOG_DEBUG, "Got websocket len: %d", rlen);
		NetworkLog(ELogVerbosity::LOG_DEBUG, "Got websocket flags: %d", meta->flags);

		// what type of message?
		if (meta != nullptr)
		{
			if (meta->flags & CURLWS_PONG) // PONG
			{

			}
			else if (meta->flags & CURLWS_TEXT)
			{
				bool bMessageComplete = false;

				m_vecWSPartialBuffer.resize(m_vecWSPartialBuffer.size() + rlen);
				memcpy(m_vecWSPartialBuffer.data() + m_vecWSPartialBuffer.size() - rlen, bufferThisRecv, rlen);

				if (meta->flags & CURLWS_CONT)
				{
					bMessageComplete = false;
					NetworkLog(ELogVerbosity::LOG_DEBUG, "WEBSOCKET PARTIAL (CONT) OF SIZE %d, offset %d, bytes left %d! [MESSAGE COMPLETE: %d]", rlen, meta->offset, meta->bytesleft, bMessageComplete);
				}
				else if (meta->bytesleft > 0)
				{
					bMessageComplete = false;
					NetworkLog(ELogVerbosity::LOG_DEBUG, "WEBSOCKET PARTIAL (BYTESLEFT) OF SIZE %d, offset %d! [MESSAGE COMPLETE: %d]", rlen, meta->offset, bMessageComplete);
				}
				else
				{
					// if we got in here, it's a whole message, or the last part of a fragmented message
					bMessageComplete = true;
					NetworkLog(ELogVerbosity::LOG_DEBUG, "WEBSOCKET LAST FRAME OF SIZE %d!", rlen);
				}

				if (bMessageComplete)
				{
					try
					{
						// null terminate buffer
						m_vecWSPartialBuffer.push_back('\0');

						// process it
						nlohmann::json jsonObject;
						bool bDeserializedOK = JSONDeserialize(m_vecWSPartialBuffer.data(), &jsonObject);
						bool bSettledControlFrame = false;

						// clear buffer and resize
						m_vecWSPartialBuffer.clear();
						m_vecWSPartialBuffer.resize(0);

						if (bDeserializedOK)
						{
							// GeneralsX @feature Android port 01/01/2027 what arrived is a
							// Phoenix frame -- [join_ref, ref, topic, event, payload] -- and
							// the engine's own message is the payload of the channel
							// broadcast inside it.
							//
							// GeneralsX @bugfix Android port 01/01/2027 A heartbeat ack is one
							// of those frames too: HandleInboundFrame settles it and hands
							// nothing back. That used to land in the same "Malformed
							// WebSocketMessage" as a genuinely broken receive -- once a second,
							// on every client -- and a log that repeats a false alarm every tick
							// is the one thing a reader cannot scan for the real one. Only a
							// frame that is not a frame at all is reported now.
							if (jsonObject.is_array())
							{
								nlohmann::json jsonEngineMessage;
								const EInboundFrame eFrame = HandleInboundFrame(jsonObject, &jsonEngineMessage);

								if (eFrame == EInboundFrame::MESSAGE)
								{
									jsonObject = jsonEngineMessage;
								}
								else
								{
									bDeserializedOK = false;
									bSettledControlFrame = (eFrame == EInboundFrame::CONSUMED);
								}
							}
							else
							{
								// Not a Phoenix frame: nothing on this transport speaks
								// anything else, and guessing would be worse than dropping it.
								bDeserializedOK = false;
							}
						}

						if (bDeserializedOK)
						{
							if (jsonObject.contains("msg_id"))
							{
								WebSocketMessageBase msgDetails;
								bool bParsedBase = JSONGetAsObject<WebSocketMessageBase>(jsonObject, &msgDetails);

								if (bParsedBase)
								{
									EWebSocketMessageID msgID = msgDetails.msg_id;

									switch (msgID)
									{

									// GeneralsX @refactor Android port 01/01/2027 the chat cases now
									// share their bodies with the local echo (see Deliver* above); the
									// service's PONG is gone with the service, the heartbeat ack in
									// HandleInboundFrame is what keeps m_lastPong fresh.
									case EWebSocketMessageID::SOCIAL_FRIEND_CHAT_MESSAGE_SERVER_TO_CLIENT:
									{
										// GeneralsX @feature Android port 01/01/2027 a channel reaches
										// every member of the lobby, so a private message is addressed
										// here and dropped by anyone it was not meant for -- the service
										// used to route it instead.
										if (jsonObject.contains("target_user_id") && jsonObject["target_user_id"].is_number_integer())
										{
											NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
											if (pAuthInterface != nullptr && jsonObject["target_user_id"].get<int64_t>() != pAuthInterface->GetUserID())
											{
												break;
											}
										}

										DeliverFriendChatMessage(jsonObject);
									}
									break;

									case EWebSocketMessageID::SOCIAL_FRIEND_ONLINE_STATUS_CHANGED:
									{
										WebSocketMessage_Social_FriendStatusChanged statusChangedData;
										bool bParsed = JSONGetAsObject(jsonObject, &statusChangedData);

										if (bParsed)
										{
											NGMP_OnlineServices_SocialInterface* pSocialInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_SocialInterface>();
											if (pSocialInterface != nullptr)
											{
												pSocialInterface->OnOnlineStatusChanged(statusChangedData.display_name, statusChangedData.online);
											}
										}
									}
									break;

									case EWebSocketMessageID::SOCIAL_FRIEND_FRIEND_REQUEST_ACCEPTED_BY_TARGET:
									{
										WebSocketMessage_Social_FriendRequestAccepted statusChangedData;
										bool bParsed = JSONGetAsObject(jsonObject, &statusChangedData);

										if (bParsed)
										{
											NGMP_OnlineServices_SocialInterface* pSocialInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_SocialInterface>();
											if (pSocialInterface != nullptr)
											{
												pSocialInterface->OnFriendRequestAccepted(statusChangedData.display_name);
											}
										}
									}
									break;

									case EWebSocketMessageID::SOCIAL_FRIENDS_LIST_DIRTY:
									{
                                        // nothing to parse here, it's just an event only
                                        extern void updateBuddyInfo(bool bIsAutoRefresh = false, bool bUseCache = false);
										updateBuddyInfo(true);
									}
									break;

									case EWebSocketMessageID::SOCIAL_CANT_ADD_FRIEND_LIST_FULL:
									{
										// always show this notification, it's tied to a local user action
										showNotificationBox(AsciiString::TheEmptyString, TheGameText->fetch("GX:FriendsListFull"));
									}
									break;

									case EWebSocketMessageID::SOCIAL_FRIENDS_OVERALL_STATUS_UPDATE:
									{
										WebSocketMessage_FriendsOverallStatusUpdate statusUpdateData;
										bool bParsed = JSONGetAsObject(jsonObject, &statusUpdateData);

										if (bParsed)
										{
											UnicodeString strFormat = UnicodeString::TheEmptyString;
											if (statusUpdateData.num_online > 0 && statusUpdateData.num_pending > 0)
											{
												strFormat.format(L"You have %d friend(s) online and %d pending friend request(s)", statusUpdateData.num_online, statusUpdateData.num_pending);
											}
											else if (statusUpdateData.num_online > 0)
											{
												strFormat.format(L"You have %d friend(s) online.", statusUpdateData.num_online);
											}
											else if (statusUpdateData.num_pending > 0)
											{
												strFormat.format(L"You have %d pending friend request(s)", statusUpdateData.num_pending);
											}
											else
											{
												strFormat = TheGameText->fetch("GX:CommunicatorHint");
											}

											// show it on the communicator too
											if (statusUpdateData.num_pending > 0)
											{
                                                NGMP_OnlineServices_SocialInterface* pSocialInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_SocialInterface>();
                                                if (pSocialInterface != nullptr)
                                                {
													pSocialInterface->RegisterInitialPendingRequestsUponLogin(statusUpdateData.num_pending);
                                                }
											}

											if (!strFormat.isEmpty())
											{
												// always show this notification
												showNotificationBox(AsciiString::TheEmptyString, strFormat);
											}
										}
									}
									break;

									case EWebSocketMessageID::START_GAME:
									{
										// GeneralsX @feature Android port 02/10/2026 Where the loading screen's
										// screenshot goes; the match starts whether or not it is there.
										if (jsonObject.contains("screenshot_url") && jsonObject["screenshot_url"].is_string())
										{
											NGMP_OnlineServicesManager::GetInstance()->SetScreenshotS3URI_StartMatch(jsonObject["screenshot_url"].get<std::string>());
										}

										NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
										if (pLobbyInterface != nullptr && pLobbyInterface->m_callbackStartGamePacket != nullptr)
										{
											pLobbyInterface->m_callbackStartGamePacket();
										}
									}
									break;

										// GeneralsX @feature Android port 01/01/2027 The whole-mesh connectivity check
										// used to be arbitrated by the service: it asked every client, collected the
										// reports and answered the host with the pairs that could not talk. The lobby
										// channel reaches everyone instead, so the host asks over the channel, collects
										// the replies itself (see FinishMeshConnectivityCheck) and answers itself.
									case EWebSocketMessageID::FULL_MESH_CONNECTIVITY_CHECK_HOST_REQUESTS_BEGIN:
									{
										int64_t meshCheckID = 0;
										int meshCheckAttempt = 0;
										if (jsonObject.contains("mesh_check_id") && jsonObject["mesh_check_id"].is_number_integer())
										{
											meshCheckID = jsonObject["mesh_check_id"].get<int64_t>();
										}
										if (jsonObject.contains("attempt") && jsonObject["attempt"].is_number_integer())
										{
											meshCheckAttempt = jsonObject["attempt"].get<int>();
										}

										NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
										if (pAuthInterface == nullptr)
										{
											break;
										}

										std::vector<int64_t> connectivityMap;
										std::vector<int64_t> connectingMap;
										NetworkMesh* pMesh = nullptr;
										NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
										if (pLobbyInterface != nullptr)
										{
											pMesh = pLobbyInterface->GetNetworkMeshForLobby();
										}

										// GeneralsX @bugfix Android port 10/07/2026 P2P transport (NetworkMesh,
										// Valve GameNetworkingSockets) is deferred -- see NGMP_include.h. pMesh
										// is always null in a build without it, so this report has nothing to
										// report; the host then sees an empty map, which is what it needs to know.
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
										if (pMesh != nullptr)
										{
											for (auto& conn : pMesh->GetAllConnections())
											{
																					int64_t userID = conn.first;
																					PlayerConnection& playerConn = conn.second;

																					if (playerConn.GetState() == EConnectionState::CONNECTED_DIRECT)
																					{
																															connectivityMap.push_back(userID);
																					}
																					else if (playerConn.GetState() == EConnectionState::CONNECTING_DIRECT || playerConn.GetState() == EConnectionState::FINDING_ROUTE)
																					{
																															// still negotiating: lets the host hold off restarting the check
																															connectingMap.push_back(userID);
																					}
											}
										}
#else
										(void)pMesh;
#endif

										// Tag the reply with who is answering: on a shared channel the host cannot
										// otherwise tell one peer's report from another's.
										nlohmann::json j;
										j["msg_id"] = EWebSocketMessageID::FULL_MESH_CONNECTIVITY_CHECK_RESPONSE;
										j["mesh_check_id"] = meshCheckID;
										j["attempt"] = meshCheckAttempt;
										j["responder_user_id"] = pAuthInterface->GetUserID();
										j["connectivity_map"] = connectivityMap;
										j["connecting_map"] = connectingMap;
										std::string strBody = j.dump();

										Send(strBody.c_str());
										break;
									}

									case EWebSocketMessageID::FULL_MESH_CONNECTIVITY_CHECK_RESPONSE:
									{
										NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
										if (pLobbyInterface == nullptr || !pLobbyInterface->IsHost() || m_cbOnConnectivityCheckComplete == nullptr || m_vecMeshCheckPeers.empty())
										{
											// not the host, or no check running: the report was for the host alone.
											break;
										}

										int64_t meshCheckID = 0;
										int64_t responderID = -1;
										std::vector<int64_t> connectivityMap;
										std::vector<int64_t> connectingMap;

										if (jsonObject.contains("mesh_check_id") && jsonObject["mesh_check_id"].is_number_integer())
										{
											meshCheckID = jsonObject["mesh_check_id"].get<int64_t>();
										}
										if (meshCheckID != m_meshCheckID)
										{
											NetworkLog(ELogVerbosity::LOG_RELEASE, "[MESH CHECK] Stale report (check %lld, current %lld)", meshCheckID, m_meshCheckID);
											break;
										}
										if (jsonObject.contains("responder_user_id") && jsonObject["responder_user_id"].is_number_integer())
										{
											responderID = jsonObject["responder_user_id"].get<int64_t>();
										}
										if (jsonObject.contains("connectivity_map") && jsonObject["connectivity_map"].is_array())
										{
											jsonObject["connectivity_map"].get_to(connectivityMap);
										}
										if (jsonObject.contains("connecting_map") && jsonObject["connecting_map"].is_array())
										{
											jsonObject["connecting_map"].get_to(connectingMap);
										}

										bool bAllIn = true;
										for (auto& peer : m_vecMeshCheckPeers)
										{
											if (peer.userID == responderID)
											{
																					peer.bResponded = true;
																					peer.vecConnected = connectivityMap;
																					peer.vecConnecting = connectingMap;
											}
											if (!peer.bResponded)
											{
																					bAllIn = false;
											}
										}

										if (bAllIn)
										{
											FinishMeshConnectivityCheck();
										}
										break;
									}


									case EWebSocketMessageID::NETWORK_CONNECTION_START_SIGNALLING:
									{
										WebSocketMessage_NetworkStartSignalling startSignallingData;
										bool bParsed = JSONGetAsObject(jsonObject, &startSignallingData);

										// TODO_NGMP: Better location for this
										// When we find a new player, get their latest stats. Tooltip and loading screen need it, so we'll grab it now and then use cached data later since it cannot possibly change while in a lobby
										NGMP_OnlineServices_StatsInterface* pStatsInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_StatsInterface>();
										if (pStatsInterface != nullptr)
										{
											pStatsInterface->findPlayerStatsByID(startSignallingData.user_id, [=](bool bSuccess, PSPlayerStats stats)
												{

												}, EStatsRequestPolicy::BYPASS_CACHE_FORCE_REQUEST);
										}

										if (bParsed)
										{
											NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
											if (pLobbyInterface != nullptr)
											{
												NetworkMesh* pMesh = pLobbyInterface->GetNetworkMeshForLobby();

												// GeneralsX @bugfix Android port 10/07/2026 P2P transport deferred,
												// see NGMP_include.h -- pMesh is always null in this build.
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
												if (pMesh != nullptr)
												{
													pMesh->StartConnectionSignalling(startSignallingData.user_id, startSignallingData.preferred_port);
												}
												else
#endif
												{
													(void)pMesh;
													NetworkLog(ELogVerbosity::LOG_RELEASE, "[NETWORK_CONNECTION_START_SIGNALLING] Network mesh is null");
													break;
												}
											}
											else
											{
												NetworkLog(ELogVerbosity::LOG_RELEASE, "[NETWORK_CONNECTION_START_SIGNALLING] Lobby interface is null");
												break;
											}
										}
									}
									break;

									case EWebSocketMessageID::NETWORK_CONNECTION_DISCONNECT_PLAYER:
									{
										WebSocketMessage_NetworkDisconnectPlayer disconnectPlayerData;
										bool bParsed = JSONGetAsObject(jsonObject, &disconnectPlayerData);

										if (bParsed)
										{
											NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
											if (pLobbyInterface != nullptr)
											{
												int64_t currentLobbyID = pLobbyInterface->GetCurrentLobby().lobbyID;

												if (currentLobbyID == -1 || currentLobbyID != disconnectPlayerData.lobby_id)
												{
													NetworkLog(ELogVerbosity::LOG_RELEASE, "[NETWORK_CONNECTION_DISCONNECT_PLAYER] Lobby ID mismatch! Expected %lld, got %lld", currentLobbyID, disconnectPlayerData.lobby_id);
													break;
												}

												NetworkMesh* pMesh = pLobbyInterface->GetNetworkMeshForLobby();

												// GeneralsX @bugfix Android port 10/07/2026 P2P transport deferred,
												// see NGMP_include.h -- pMesh is always null in this build.
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
												if (pMesh != nullptr)
												{
													pMesh->DisconnectUser(disconnectPlayerData.user_id);
												}
												else
#endif
												{
													(void)pMesh;
													NetworkLog(ELogVerbosity::LOG_RELEASE, "[NETWORK_CONNECTION_DISCONNECT_PLAYER] Network mesh is null");
													break;
												}
											}
											else
											{
												NetworkLog(ELogVerbosity::LOG_RELEASE, "[NETWORK_CONNECTION_DISCONNECT_PLAYER] Lobby interface is null");
												break;
											}
										}
									}
									break;

									case EWebSocketMessageID::NETWORK_SIGNAL:
									{
										NetworkLog(ELogVerbosity::LOG_RELEASE, "[SIGNAL] GOT SIGNAL!");

										WebSocketMessage_NetworkSignal signalData;
										bool bParsed = JSONGetAsObject(jsonObject, &signalData);

										// GeneralsX @feature Android port 01/01/2027 The service delivered a
										// signal to its target only; a lobby channel carries everything to
										// everyone, so handing another peer's ICE candidate to our own mesh
										// would break the connection it was meant for.
										NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
										if (pAuthInterface != nullptr && signalData.target_user_id != -1
											&& signalData.target_user_id != pAuthInterface->GetUserID())
										{
											NetworkLog(ELogVerbosity::LOG_DEBUG, "[SIGNAL] Not addressed to us (%lld), ignoring", signalData.target_user_id);
											break;
										}

										if (bParsed)
										{
											NetworkLog(ELogVerbosity::LOG_RELEASE, "[SIGNAL] Signal User: %lld!", signalData.target_user_id);
											NetworkLog(ELogVerbosity::LOG_RELEASE, "[SIGNAL] Signal Payload Size: %d!", (int)signalData.payload.size());
											m_pendingSignals.push(signalData.payload);
										}
									}
									break;

									case EWebSocketMessageID::LOBBY_CHAT_FROM_SERVER:
									{
										DeliverLobbyChatMessage(jsonObject);
									}
									break;

									case EWebSocketMessageID::PROBE:
									{
										NetworkLog(ELogVerbosity::LOG_RELEASE, "[PROBE] GOT PROBE REQUEST!");

										// GeneralsX @feature Android port 02/10/2026 The probe carries the presigned
										// URL its screenshot goes to (see S3ScreenshotEntry).
										std::string strProbeURI;
										if (jsonObject.contains("url") && jsonObject["url"].is_string())
										{
											strProbeURI = jsonObject["url"].get<std::string>();
										}
										NGMP_OnlineServicesManager::GetInstance()->CaptureScreenshotForProbe(EScreenshotType::SCREENSHOT_TYPE_GAMEPLAY, strProbeURI);

										// service needs the response
                                        nlohmann::json j;
                                        j["msg_id"] = EWebSocketMessageID::PROBE_RESP;
										j["timestamp"] = "0";
                                        std::string strBody = j.dump();
                                        Send(strBody.c_str());
									}
									break;

									case EWebSocketMessageID::WS_KEEPALIVE:
									{
										// GeneralsX @feature Android port 02/10/2026 The service's second anti-cheat
										// probe: the modules loaded in the game's process, as [path, size] pairs.
										// The PC client lists its DLLs; this lists the shared objects mapped into
										// this process, which is the same question asked honestly on Android. Not
										// answering is recorded against the account as a missing probe response.
										nlohmann::json j;
										j["msg_id"] = EWebSocketMessageID::WS_KEEPALIVE_CLIENT;
										j["resp"] = GetLoadedModulesForProbe();
										std::string strBody = j.dump();
										Send(strBody.c_str());
									}
									break;

									case EWebSocketMessageID::MATCHMAKING_ACTION_JOIN_PREARRANGED_LOBBY:
									{
										WebSocketMessage_MatchmakingAction_JoinPrearrangedLobby mmEvent;
										bool bParsed = JSONGetAsObject(jsonObject, &mmEvent);

										if (bParsed)
										{
											NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
											if (pLobbyInterface != nullptr)
											{
												pLobbyInterface->InvokeMatchmakingMatchFoundCallback();

												// TODO_QUICKMATCH: Only if really in quickmatch

												// TODO_QUICKMATCH: We need to retrieve this info instead
												// basic info needed to join
												LobbyEntry lobbyEntry;
												lobbyEntry.lobbyID = mmEvent.lobby_id;
												lobbyEntry.map_path = "Maps\\Alpine Assault\\Alpine Assault.map";

												pLobbyInterface->JoinLobby(lobbyEntry, std::string());

												pLobbyInterface->InvokeMatchmakingMessageCallback("Joining QuickMatch Lobby");
											}
											else
											{
												NetworkLog(ELogVerbosity::LOG_RELEASE, "[NETWORK_CONNECTION_DISCONNECT_PLAYER] Lobby interface is null");
												break;
											}
										}
									}
									break;

									case EWebSocketMessageID::MATCHMAKING_ACTION_START_GAME:
									{
										NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
										if (pLobbyInterface != nullptr)
										{
											pLobbyInterface->InvokeMatchmakingStartGameCallback();
										}
									}
									break;

									case EWebSocketMessageID::MATCHMAKING_MESSAGE:
									{
										WebSocketMessage_MatchmakingMessage matchmakingMsg;
										bool bParsed = JSONGetAsObject(jsonObject, &matchmakingMsg);

										if (bParsed)
										{
											NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
											if (pLobbyInterface != nullptr)
											{
												pLobbyInterface->InvokeMatchmakingMessageCallback(matchmakingMsg.message);
											}
										}
									}
									break;

									case EWebSocketMessageID::SOCIAL_NEW_FRIEND_REQUEST:
									{
										WebSocketMessage_Social_NewFriendRequest incomingNotify;
										bool bParsed = JSONGetAsObject(jsonObject, &incomingNotify);

										if (bParsed)
										{
											NGMP_OnlineServices_SocialInterface* pSocialInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_SocialInterface>();
											if (pSocialInterface != nullptr)
											{
												pSocialInterface->InvokeCallback_NewFriendRequest(incomingNotify.display_name);
											}
										}
									}
									break;

									default:
										NetworkLog(ELogVerbosity::LOG_RELEASE, "Unhandled WebSocketMessage: %d", (int)msgID);
										break;
									}
								}
								else
								{
									NetworkLog(ELogVerbosity::LOG_RELEASE, "Malformed WebSocketMessage: couldn't parse as WebSocketMessageBase");
								}
							}
						}
						else if (!bSettledControlFrame)
						{
							NetworkLog(ELogVerbosity::LOG_RELEASE, "Malformed WebSocketMessage");
						}
					}
					catch (nlohmann::json::exception& jsonException)
					{

						NetworkLog(ELogVerbosity::LOG_RELEASE, "Unparsable WebSocketMessage 101: %s (JSON: %s)", bufferThisRecv, jsonException.what());
						NetworkLog(ELogVerbosity::LOG_RELEASE, "Buildup buffer is: %s", m_vecWSPartialBuffer.data());

						m_vecWSPartialBuffer.clear();
					}
					catch (std::exception& e)
					{
						NetworkLog(ELogVerbosity::LOG_RELEASE, "Unparsable WebSocketMessage 100: %s (%s)", bufferThisRecv, e.what());

						m_vecWSPartialBuffer.clear();
					}
					catch (...)
					{
						NetworkLog(ELogVerbosity::LOG_RELEASE, "Unparsable WebSocketMessage 102: %s", bufferThisRecv);

						m_vecWSPartialBuffer.clear();
					}
				}
			}
			else if (meta->flags & CURLWS_BINARY)
			{
				NetworkLog(ELogVerbosity::LOG_DEBUG, "Got websocket binary");
				// noop
			}
			else if (meta->flags & CURLWS_CLOSE)
			{
				// TODO_NGMP: Dont do this during gameplay, they can play without the WS, just 'queue' it for when they get back to the front end

				NetworkLog(ELogVerbosity::LOG_DEBUG, "Got websocket close");
				NGMP_OnlineServicesManager::GetInstance()->SetPendingFullTeardown(EGOTearDownReason::LOST_CONNECTION);
				m_bConnected = false;
				m_vecWSPartialBuffer.clear();
				// TODO_NGMP: Handle this
			}
			else if (meta->flags & CURLWS_PING)
			{
				// TODO_NGMP: Handle this
			}
			else if (meta->flags & CURLWS_OFFSET)
			{
				NetworkLog(ELogVerbosity::LOG_DEBUG, "Got websocket offset");
				// noop
			}
		}
		else
		{
			NetworkLog(ELogVerbosity::LOG_DEBUG, "websocket meta was null");
		}
	}
	else if (ret == CURLE_RECV_ERROR)
	{

		NetworkLog(ELogVerbosity::LOG_RELEASE, "Got websocket disconnect (ERROR: %s), Attempting reconnect", curl_easy_strerror(ret));

		m_bConnected = false;
		m_bReconnecting = true;
        m_numReconnectAttempts = 0;
        m_lastReconnectAttempt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		m_vecWSPartialBuffer.clear();
	}

	// time since last pong?
	if (m_lastPong != -1 && (currTime - m_lastPong) >= m_timeForWSTimeout)
	{

		NetworkLog(ELogVerbosity::LOG_RELEASE, "Got websocket disconnect (Timeout: %s), timeout is %lld, last pong was at %lld, current time is %lld, attempting reconnect", curl_easy_strerror(ret), currTime - m_lastPong, m_lastPong, currTime);
        m_bConnected = false;
        m_bReconnecting = true;
        m_numReconnectAttempts = 0;
        m_lastReconnectAttempt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        m_vecWSPartialBuffer.clear();
	};

	ReleaseLock();
}

NGMP_OnlineServices_RoomsInterface::NGMP_OnlineServices_RoomsInterface()
{

}

void NGMP_OnlineServices_RoomsInterface::GetRoomList(std::function<void(void)> cb)
{
	// GeneralsX @refactor Android port 01/01/2027 Group rooms were a GeneralsOnline
	// idea: service-side chat rooms the player sat in, which also filtered the game
	// list. This backend has one realtime channel per lobby and no room to be in
	// before joining one, so there is nothing to list. Empty is the honest answer and
	// what the menu already showed whenever the old request failed.
	m_vecRooms.clear();
	m_CurrentRoomID = -1;

	// Cache our buddies on lobby list
	NGMP_OnlineServices_SocialInterface* pSocialInterface =
		NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_SocialInterface>();
	if (pSocialInterface != nullptr)
	{
		pSocialInterface->GetFriendsList(false, nullptr);
	}

	if (cb != nullptr)
	{
		cb();
	}
}
std::unordered_map<uint64_t, NetworkRoomMember>& NGMP_OnlineServices_RoomsInterface::GetMembersListForCurrentRoom()
{
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Repopulating network room roster using local data");
	return m_mapMembers;
}

void NGMP_OnlineServices_RoomsInterface::SendChatMessageToCurrentRoom(UnicodeString& strChatMsgUnicode, bool bIsAction)
{
	// GeneralsX @refactor Android port 01/01/2027 Both lobby chat boxes come here. In
	// a lobby the line goes out on that lobby's channel; outside one there is no
	// channel and no group room to speak into, so the message is dropped with a log
	// instead of being sent to nobody.
	std::shared_ptr<WebSocket> pWS = NGMP_OnlineServicesManager::GetWebSocket();
	if (pWS == nullptr)
	{
		return;
	}

	NGMP_OnlineServices_LobbyInterface* pLobbyInterface =
		NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pLobbyInterface == nullptr || !pLobbyInterface->IsInLobby())
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Chat dropped: not in a lobby");
		return;
	}

	pWS->SendData_LobbyChatMessage(strChatMsgUnicode, bIsAction, false, false);
}

void NGMP_OnlineServices_RoomsInterface::OnRosterUpdated(std::unordered_map<uint64_t, NetworkRoomMember> mapMembers)
{
	m_mapMembers = mapMembers;

	if (m_RosterNeedsRefreshCallback != nullptr)
	{
		m_RosterNeedsRefreshCallback();
	}
}

