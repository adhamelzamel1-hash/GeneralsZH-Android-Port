#include "GameNetwork/GeneralsOnline/NGMP_interfaces.h"
#include "GameClient/GameText.h"
#include "GameNetwork/GeneralsOnline/json.hpp"
#include "GameNetwork/GeneralsOnline/HTTP/HTTPManager.h"
#include "GameNetwork/GeneralsOnline/OnlineServices_Init.h"
#include "GameNetwork/GeneralsOnline/PluginInterfaces.h"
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
#include "GameClient/MapUtil.h"
#include "GameLogic/GameLogic.h"

extern void OnKickedFromLobby();

extern NGMPGame* TheNGMPGame;

// GeneralsX @bugfix Android port 05/10/2026 Custom maps in online lobbies (4PDA: the preview was a
// question mark for every player, Android host or not; skirmish was fine).
//
// The lobby carries a custom map as its file name only -- "mymap.map" -- and each client finds it
// under its own user map folder. Both halves assumed Windows paths. Sending cut the name after the
// last backslash, and this port's map keys use forward slashes, so the whole phone path went out
// ("/storage/emulated/0/..."). Receiving rebuilt "<user map dir>\mymap.map", without the map's own
// folder and with a backslash, which is no key in this port's map cache ("<user map dir>/mymap/
// mymap.map", lowercase) -- so not even the host found its own map.
//
// The leaf is cut at either separator, and a received name is matched against the custom maps
// this client actually has, by file name. When it has none, the path is where this client keeps
// such a map (its own folder, named like the file), which is where a map transfer puts it.
static AsciiString gxMapFileLeaf(const AsciiString& mapPath)
{
	const char* s = mapPath.str();
	const char* leaf = s;
	for (const char* c = s; *c != '\0'; ++c)
	{
		if (*c == '\\' || *c == '/')
			leaf = c + 1;
	}
	return AsciiString(leaf);
}

static std::string gxResolveCustomMapPath(const std::string& receivedMapPath)
{
	AsciiString leaf = gxMapFileLeaf(AsciiString(receivedMapPath.c_str()));
	leaf.toLower();
	if (TheMapCache != nullptr)
	{
		for (MapCache::iterator it = TheMapCache->begin(); it != TheMapCache->end(); ++it)
		{
			if (it->second.m_isOfficial)
				continue;
			if (gxMapFileLeaf(it->first).compareNoCase(leaf) == 0)
				return std::string(it->first.str());
		}
	}

	AsciiString userMapDir = TheMapCache ? TheMapCache->getUserMapDir() : AsciiString::TheEmptyString;
	userMapDir.toLower();
	AsciiString stem = leaf;
	if (stem.endsWithNoCase(".map"))
		stem.truncateBy(4);
#if defined(_WIN32)
	const char sep = '\\';
#else
	const char sep = '/';
#endif
	return std::format("{}{}{}{}{}", userMapDir.str(), sep, stem.str(), sep, leaf.str());
}

// GeneralsX @bugfix Android port 01/01/2027 The other half of the same round trip, and on this
// port its guess has never once been right. A lobby carries only the map file's leaf
// ("killing fields.map"); both readers rebuilt an official path as "maps\killing fields.map".
// This port's cache keys that map "maps/killing fields/killing fields.map" -- one directory
// deeper, forward slashes, because that is how the archive listing spells it here. So every
// official map named by a lobby missed the cache: the seat row said has_map false for the host
// standing on the map it had just chosen, and pressing start answered "this map only supports up
// to 0 players" -- NGMPGame::SyncWithLobby writes the unresolvable string into the game's map
// name when it finds nothing, and WOLGameSetupMenu prints 0 for a map that is not in the cache.
// Match the leaf against the official maps this client has, which is what the custom branch
// already does; the folder name is not carried in the lobby, and the leaf is enough because the
// game requires the map's folder and file to share a name.
static std::string gxResolveOfficialMapPath(const std::string& receivedMapPath)
{
	AsciiString leaf = gxMapFileLeaf(AsciiString(receivedMapPath.c_str()));
	leaf.toLower();

	if (TheMapCache != nullptr)
	{
		// A sender that already knew this port's layout wins outright.
		AsciiString received(receivedMapPath.c_str());
		received.toLower();
		if (TheMapCache->find(received) != TheMapCache->end())
			return std::string(received.str());

		for (MapCache::iterator it = TheMapCache->begin(); it != TheMapCache->end(); ++it)
		{
			if (!it->second.m_isOfficial)
				continue;
			if (gxMapFileLeaf(it->first).compareNoCase(leaf) == 0)
				return std::string(it->first.str());
		}
	}

	// Not in this client's cache. Name the path where this port keeps such a map, so the
	// transfer path has somewhere to put it rather than a string nothing can ever find.
	AsciiString mapDir = TheMapCache ? TheMapCache->getMapDir() : AsciiString::TheEmptyString;
	mapDir.toLower();
	AsciiString stem = leaf;
	if (stem.endsWithNoCase(".map"))
		stem.truncateBy(4);
#if defined(_WIN32)
	const char sep = '\\';
#else
	const char sep = '/';
#endif
	return std::format("{}{}{}{}{}", mapDir.str(), sep, stem.str(), sep, leaf.str());
}

// GeneralsX @refactor Android port 01/01/2027 GeneralsOnline answered a lobby read with a
// documented object, so the fields were declared next to a deserializer. The backend answers
// with a settings document this client writes for itself plus one row per seat, so the reads are
// keyed lookups: these four treat a missing or wrongly typed key as "not set" rather than as an
// exception, because what a lobby carries is whatever the last host left there, and dropping a
// frame over it would be a worse outcome than showing a default.
static std::string gxStr(const nlohmann::json& jsonRoot, const char* szKey, const std::string& strDefault = std::string())
{
	if (!jsonRoot.is_object() || !jsonRoot.contains(szKey) || !jsonRoot[szKey].is_string())
		return strDefault;
	return jsonRoot[szKey].get<std::string>();
}

static int gxInt(const nlohmann::json& jsonRoot, const char* szKey, int nDefault = 0)
{
	if (!jsonRoot.is_object() || !jsonRoot.contains(szKey) || !jsonRoot[szKey].is_number())
		return nDefault;
	return jsonRoot[szKey].get<int>();
}

static int64_t gxInt64(const nlohmann::json& jsonRoot, const char* szKey, int64_t nDefault = -1)
{
	if (!jsonRoot.is_object() || !jsonRoot.contains(szKey) || !jsonRoot[szKey].is_number())
		return nDefault;
	return jsonRoot[szKey].get<int64_t>();
}

static bool gxBool(const nlohmann::json& jsonRoot, const char* szKey, bool bDefault = false)
{
	if (!jsonRoot.is_object() || !jsonRoot.contains(szKey) || !jsonRoot[szKey].is_boolean())
		return bDefault;
	return jsonRoot[szKey].get<bool>();
}

// The timers in this file are all milliseconds since the epoch, which is also what the
// countdown code in NGMPGame compares against.
static int64_t gxNowMS(void)
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

// GeneralsX @feature Android port 01/01/2027 What the database said when it refused a call.
// PostgREST turns a raise_exception into HTTP 400 with {code, message}, so the text is the only
// difference between "that lobby is gone" and "the network blinked" -- which is why the callers
// that must not treat one as the other ask here rather than guessing from the status.
static void gxLogFailure(const char* szWhat, int statusCode, const nlohmann::json& jsonBody)
{
	std::string strMessage = jsonBody.is_object() ? gxStr(jsonBody, "message", jsonBody.dump()) : jsonBody.dump();
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] %s failed (HTTP %d): %s", szWhat, statusCode, strMessage.c_str());
}

// Case-insensitive because the message is prose written by whoever authored the migration, not a
// code the two sides agree on. Compared a character at a time so this needs no locale header.
static bool gxRpcSays(const nlohmann::json& jsonBody, const char* szPhrase)
{
	if (!jsonBody.is_object() || !jsonBody.contains("message") || !jsonBody["message"].is_string())
		return false;

	const std::string strMessage = jsonBody["message"].get<std::string>();
	const size_t nPhraseLen = strlen(szPhrase);
	if (nPhraseLen == 0 || strMessage.size() < nPhraseLen)
		return false;

	for (size_t i = 0; i + nPhraseLen <= strMessage.size(); ++i)
	{
		size_t nMatched = 0;
		while (nMatched < nPhraseLen)
		{
			char a = strMessage[i + nMatched];
			char b = szPhrase[nMatched];
			if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
			if (b >= 'A' && b <= 'Z') b = (char)(b - 'A' + 'a');
			if (a != b)
				break;
			++nMatched;
		}

		if (nMatched == nPhraseLen)
			return true;
	}

	return false;
}

// GeneralsX @feature Android port 01/01/2027 Fills the parts of a LobbyEntry the client owns from
// the room's settings document, which is the whole of the game options: map, cap, cash, factions
// allowed, superweapons, stats, observers, camera height, the two checksums, and the AI seats.
// Taking the parent object rather than the document lets one function serve both replies, because
// a lobby-list row keeps the title next to the document while a room state keeps it only inside.
static void gxApplySettingsInto(const nlohmann::json& jsonLobby, LobbyEntry& lobbyEntry)
{
	if (!jsonLobby.is_object())
		return;

	const nlohmann::json jsonSettings = jsonLobby.contains("settings") && jsonLobby["settings"].is_object()
		? jsonLobby["settings"]
		: nlohmann::json::object();

	lobbyEntry.settings = jsonSettings;

	lobbyEntry.name = gxStr(jsonSettings, "name", gxStr(jsonLobby, "name"));
	lobbyEntry.map_name = gxStr(jsonSettings, "map_name");
	lobbyEntry.map_path = gxStr(jsonSettings, "map_path");
	lobbyEntry.map_official = gxBool(jsonSettings, "is_map_official", false);
	lobbyEntry.max_players = gxInt(jsonSettings, "max_players", MAX_SLOTS);
	lobbyEntry.vanilla_teams = gxBool(jsonSettings, "vanilla_teams", false);
	lobbyEntry.starting_cash = (uint32_t)gxInt(jsonSettings, "starting_cash", 10000);
	lobbyEntry.limit_superweapons = gxBool(jsonSettings, "limit_superweapons", false);
	lobbyEntry.track_stats = gxBool(jsonSettings, "track_stats", true);
	lobbyEntry.allow_observers = gxBool(jsonSettings, "allow_observers", false);
	lobbyEntry.max_cam_height = (uint16_t)gxInt(jsonSettings, "max_cam_height", 0);
	lobbyEntry.exe_crc = (uint32_t)gxInt64(jsonSettings, "exe_crc", 0);
	lobbyEntry.ini_crc = (uint32_t)gxInt64(jsonSettings, "ini_crc", 0);
	lobbyEntry.match_id = (uint64_t)gxInt64(jsonSettings, "match_id", 0);
	lobbyEntry.lobby_type = (ELobbyType)gxInt(jsonSettings, "lobby_type", (int)ELobbyType::CustomGame);
	lobbyEntry.password = gxStr(jsonSettings, "password");

	// A room state carries the password in the document, so its lock is whether that is non-empty.
	// A lobby-list row has the password stripped before it reaches anyone, and its own "passworded"
	// flag -- set by the caller -- is all a stranger is told.
	if (jsonSettings.contains("password"))
	{
		lobbyEntry.passworded = !lobbyEntry.password.empty();
	}
}

// GeneralsX @feature Android port 01/01/2027 One row of the room's members: a person, never an
// AI (an AI has no account to key a row on, see gxAISeatFor). The seat index comes from the
// database, and a row naming a seat outside the game's eight is dropped here rather than
// clamped, so a damaged document loses one player instead of writing past the slot array.
static bool gxMemberRowFromJSON(const nlohmann::json& jsonMember, LobbyMemberEntry& memberEntry)
{
	const int nSlot = gxInt(jsonMember, "slot", -1);
	if (nSlot < 0 || nSlot >= MAX_SLOTS)
		return false;

	memberEntry.user_id = gxInt64(jsonMember, "user_id", -1);
	if (memberEntry.user_id < 0)
		return false;

	memberEntry.display_name = gxStr(jsonMember, "name", "PLAYER");
	memberEntry.m_bIsReady = gxBool(jsonMember, "ready", false);
	memberEntry.m_SlotIndex = (uint16_t)nSlot;
	memberEntry.m_SlotState = (uint16_t)gxInt(jsonMember, "slot_state", SlotState::SLOT_PLAYER);
	memberEntry.side = gxInt(jsonMember, "faction", -1);
	memberEntry.color = gxInt(jsonMember, "color", -1);
	memberEntry.team = gxInt(jsonMember, "team", -1);
	memberEntry.startpos = gxInt(jsonMember, "start_pos", -1);
	memberEntry.has_map = gxBool(jsonMember, "has_map", true);
	memberEntry.preferredPort = (uint16_t)gxInt(jsonMember, "preferred_port", 0);
	return true;
}

// GeneralsX @feature Android port 01/01/2027 The AI seats of the settings document, as an array
// of {slot, slot_state, faction, color, team, start_pos}. NGMPGame::UpdateSlotsFromCurrentLobby
// reads one entry per game slot in slot order, so the seats are kept here as a sparse list and
// expanded into that dense vector when a room state arrives.
static const nlohmann::json& gxAISlots(const LobbyEntry& lobbyEntry)
{
	static const nlohmann::json jsonEmpty = nlohmann::json::array();
	if (!lobbyEntry.settings.is_object() || !lobbyEntry.settings.contains("ai_slots") || !lobbyEntry.settings["ai_slots"].is_array())
		return jsonEmpty;
	return lobbyEntry.settings["ai_slots"];
}

// Does this slot hold an AI seat right now? Finding out must never add one, which is why it is a
// separate question from gxAISlotFor.
static bool gxAISlotHeld(const LobbyEntry& lobbyEntry, int nSlot)
{
	for (const nlohmann::json& jsonSeat : gxAISlots(lobbyEntry))
	{
		if (gxInt(jsonSeat, "slot", -1) == nSlot)
			return true;
	}
	return false;
}

// Finds the host's seat for this slot, adding an empty one if the slot has none. Returns null
// only when the settings document itself is unusable, which the callers report rather than fix.
static nlohmann::json* gxAISlotFor(LobbyEntry& lobbyEntry, int nSlot)
{
	if (!lobbyEntry.settings.is_object())
		return nullptr;

	nlohmann::json& jsonSlots = lobbyEntry.settings["ai_slots"];
	if (!jsonSlots.is_array())
		jsonSlots = nlohmann::json::array();

	for (nlohmann::json& jsonSeat : jsonSlots)
	{
		if (gxInt(jsonSeat, "slot", -1) == nSlot)
			return &jsonSeat;
	}

	jsonSlots.push_back(nlohmann::json::object());
	return &jsonSlots.back();
}

// Takes a seat for the host: the seat is created with the difficulty asked for and every play
// property left at "random", which is what the game setup menu shows a freshly AI-filled slot as.
static void gxTakeAISlot(LobbyEntry& lobbyEntry, int nSlot, int nSlotState)
{
	if (nSlot < 0 || nSlot >= MAX_SLOTS)
		return;

	nlohmann::json* pSeat = gxAISlotFor(lobbyEntry, nSlot);
	if (pSeat == nullptr)
		return;

	(*pSeat)["slot"] = nSlot;
	(*pSeat)["slot_state"] = nSlotState;
	(*pSeat)["faction"] = -1;
	(*pSeat)["color"] = -1;
	(*pSeat)["team"] = -1;
	(*pSeat)["start_pos"] = -1;
}

static void gxFreeAISlot(LobbyEntry& lobbyEntry, int nSlot)
{
	if (!lobbyEntry.settings.is_object() || !lobbyEntry.settings.contains("ai_slots") || !lobbyEntry.settings["ai_slots"].is_array())
		return;

	nlohmann::json& jsonSlots = lobbyEntry.settings["ai_slots"];
	for (size_t i = 0; i < jsonSlots.size(); ++i)
	{
		if (gxInt(jsonSlots[i], "slot", -1) == nSlot)
		{
			jsonSlots.erase(jsonSlots.begin() + (std::ptrdiff_t)i);
			return;
		}
	}
}

// Changes one field of a seat that is already held. The menu only offers AI controls for slots
// it currently shows as an AI, so a missing seat means this client's view of the lobby is older
// than the host's edit; reporting that is more useful than writing a seat nobody asked for.
static bool gxSetAISlotField(LobbyEntry& lobbyEntry, int nSlot, const char* szKey, int nValue)
{
	if (!gxAISlotHeld(lobbyEntry, nSlot))
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] AI slot %d holds no seat, %s not sent", nSlot, szKey);
		return false;
	}

	nlohmann::json* pSeat = gxAISlotFor(lobbyEntry, nSlot);
	if (pSeat == nullptr)
		return false;

	(*pSeat)[szKey] = nValue;
	return true;
}

UnicodeString NGMP_OnlineServices_LobbyInterface::GetCurrentLobbyDisplayName()
{
	UnicodeString strDisplayName;

	if (IsInLobby())
	{
		strDisplayName = UnicodeString(from_utf8(m_CurrentLobby.name).c_str());
	}

	return strDisplayName;
}

UnicodeString NGMP_OnlineServices_LobbyInterface::GetCurrentLobbyMapDisplayName()
{
	UnicodeString strDisplayName;

	if (IsInLobby())
	{
		strDisplayName = UnicodeString(from_utf8(m_CurrentLobby.map_name).c_str());
	}

	return strDisplayName;
}

AsciiString NGMP_OnlineServices_LobbyInterface::GetCurrentLobbyMapPath()
{
	AsciiString strPath;

	if (IsInLobby())
	{
		strPath = m_CurrentLobby.map_path.c_str();
	}

	return strPath;
}

// GeneralsX @refactor Android port 01/01/2027 The eleven field ids GeneralsOnline's single lobby
// endpoint took are gone: the room's parts are now three writes -- go_update_my_slot for this
// player's own row, go_host_update_slot for somebody else's, and go_set_settings for the
// document that holds the map, the cash and the AI seats. Which one a menu action needs is now
// obvious from its name instead of from a number the server unpacked.
//
// Every write carries only what changed. The database applies its own rules to it (still the
// host, still waiting, seat in range) and answers with an error this client logs; the room then
// arrives intact on the next poll, so a rejected edit cannot leave the screen holding a state
// that never existed.

// GeneralsX @tweak Android port 01/01/2027 Any lobby edit cancels the host's auto-start countdown
// because it can un-accept a player. Eight functions did these two lines; one does them now.
static void gxStopAutoStart(void)
{
	NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pLobbyInterface != nullptr)
	{
		pLobbyInterface->ClearAutoReadyCountdown();
	}

	if (TheNGMPGame != nullptr && TheNGMPGame->IsCountdownStarted())
	{
		TheNGMPGame->StopCountdown();
	}
}

// The room this client is in, by the id the realtime channel and every RPC take. Empty whenever
// IsInLobby() is false, which is how the three senders below refuse an edit made from a screen
// that is already on its way out.
static std::string gxCurrentRoomID(void)
{
	NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pLobbyInterface == nullptr || !pLobbyInterface->IsInLobby())
		return std::string();
	return pLobbyInterface->GetCurrentLobby().room_uuid;
}

void NGMP_OnlineServices_LobbyInterface::SendMySlot(const nlohmann::json& jsonFields, std::function<void(bool)> cbOnDone)
{
	std::string strRoomID = gxCurrentRoomID();
	if (strRoomID.empty())
	{
		if (cbOnDone != nullptr)
		{
			cbOnDone(false);
		}
		return;
	}

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = strRoomID;
	jsonArgs["p_fields"] = jsonFields;

	NGMP_OnlineServicesManager::PostRpc("go_update_my_slot", jsonArgs,
		[cbOnDone](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				gxLogFailure("Updating this player's seat", statusCode, jsonBody);
			}
			if (cbOnDone != nullptr)
			{
				cbOnDone(bSuccess);
			}
		});
}

void NGMP_OnlineServices_LobbyInterface::SendHostSlot(int64_t targetUserID, const nlohmann::json& jsonFields, std::function<void(bool)> cbOnDone)
{
	std::string strRoomID = gxCurrentRoomID();
	if (strRoomID.empty())
	{
		if (cbOnDone != nullptr)
		{
			cbOnDone(false);
		}
		return;
	}

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = strRoomID;
	jsonArgs["p_user_id"] = targetUserID;
	jsonArgs["p_fields"] = jsonFields;

	NGMP_OnlineServicesManager::PostRpc("go_host_update_slot", jsonArgs,
		[cbOnDone](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				gxLogFailure("Updating another player's seat", statusCode, jsonBody);
			}
			if (cbOnDone != nullptr)
			{
				cbOnDone(bSuccess);
			}
		});
}

void NGMP_OnlineServices_LobbyInterface::SendSettings(std::function<void(bool)> cbOnDone)
{
	if (!IsInLobby() || m_CurrentLobby.room_uuid.empty())
	{
		if (cbOnDone != nullptr)
		{
			cbOnDone(false);
		}
		return;
	}

	// GeneralsX @feature Android port 01/01/2027 The name and the password are read out of the
	// document into their own columns by the database, so a settings write is also how the lobby
	// list keeps showing the right title and lock.
	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = m_CurrentLobby.room_uuid;
	jsonArgs["p_settings"] = m_CurrentLobby.settings;

	std::string strUUID = m_CurrentLobby.room_uuid;
	NGMP_OnlineServicesManager::PostRpc("go_set_settings", jsonArgs,
		[strUUID, cbOnDone](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Settings for room %s were refused (HTTP %d)", strUUID.c_str(), statusCode);
				gxLogFailure("Saving the lobby settings", statusCode, jsonBody);
			}
			if (cbOnDone != nullptr)
			{
				cbOnDone(bSuccess);
			}
		});
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_Map(UnicodeString strMap, AsciiString strMapPath, bool bIsOfficial, int newMaxPlayers)
{
	gxStopAutoStart();

	// sanitize map path
	// we need to parse out the map name for custom maps... its an absolute path
	// it's safe to just get the file name, dir name and file name MUST be the same. Game enforces this
	AsciiString sanitizedMapPath = gxMapFileLeaf(strMapPath);

	// GeneralsX @bugfix Android port 27/09/2026 The map name goes out as UTF-8, as the PC client's
	// CreateLobby sends it and every client's game list reads it (LobbyUtils, from_utf8). Taken
	// through an 8-bit AsciiString instead, a Russian install listed "Турнир Б" on every PC as
	// `"C@=8@ (4)` -- each letter with its high byte cut off.
	m_CurrentLobby.settings["map_name"] = to_utf8(strMap.str());
	m_CurrentLobby.settings["map_path"] = sanitizedMapPath.str();
	m_CurrentLobby.settings["is_map_official"] = bIsOfficial;
	m_CurrentLobby.settings["max_players"] = newMaxPlayers;

	// GeneralsX @feature Android port 01/01/2027 A seat beyond the new cap is not a seat any
	// more: the menu stops drawing it, and an AI left behind would be a player the map has no
	// start position for.
	if (m_CurrentLobby.settings.contains("ai_slots") && m_CurrentLobby.settings["ai_slots"].is_array())
	{
		nlohmann::json& jsonSlots = m_CurrentLobby.settings["ai_slots"];
		for (size_t i = jsonSlots.size(); i-- > 0;)
		{
			if (gxInt(jsonSlots[i], "slot", 0) >= newMaxPlayers)
			{
				jsonSlots.erase(jsonSlots.begin() + (std::ptrdiff_t)i);
			}
		}
	}

	SendSettings();

	// Whether this client still has the map is a question the new map just reopened.
	UpdateCurrentLobby_HasMap();
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_LimitSuperweapons(bool bLimitSuperweapons)
{
	gxStopAutoStart();

	m_CurrentLobby.settings["limit_superweapons"] = bLimitSuperweapons;
	SendSettings();
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_StartingCash(UnsignedInt startingCashValue)
{
	gxStopAutoStart();

	m_CurrentLobby.settings["starting_cash"] = startingCashValue;
	SendSettings();
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_HasMap()
{
	// do we have the map?
	bool bHasMap = TheMapCache->findMap(AsciiString(m_CurrentLobby.map_path.c_str()));

	nlohmann::json jsonFields;
	jsonFields["has_map"] = bHasMap;
	SendMySlot(jsonFields);
}

// start AI
void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_AISide(int slot, int side, int updatedStartPos)
{
	gxStopAutoStart();

	bool bChanged = gxSetAISlotField(m_CurrentLobby, slot, "faction", side);
	bChanged = gxSetAISlotField(m_CurrentLobby, slot, "start_pos", updatedStartPos) || bChanged;
	if (bChanged)
	{
		SendSettings();
	}
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_AITeam(int slot, int team)
{
	gxStopAutoStart();

	if (gxSetAISlotField(m_CurrentLobby, slot, "team", team))
	{
		SendSettings();
	}
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_AIStartPos(int slot, int startpos)
{
	gxStopAutoStart();

	if (gxSetAISlotField(m_CurrentLobby, slot, "start_pos", startpos))
	{
		SendSettings();
	}
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_AIColor(int slot, int color)
{
	gxStopAutoStart();

	if (gxSetAISlotField(m_CurrentLobby, slot, "color", color))
	{
		SendSettings();
	}
}
// end AI

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobbyMaxCameraHeight(uint16_t maxCameraHeight)
{
	if (IsHost())
	{
		UnicodeString strInform;
		strInform.format(L"The host has set the maximum camera height to %lu.", maxCameraHeight);

		SendAnnouncementMessageToCurrentLobby(strInform, true);

		gxStopAutoStart();

		m_CurrentLobby.settings["max_cam_height"] = (int)maxCameraHeight;
		SendSettings();
	}
}

void NGMP_OnlineServices_LobbyInterface::SetJoinability(ELobbyJoinability joinabilityFlag)
{
	if (IsHost())
	{
		UnicodeString strInform(joinabilityFlag == ELobbyJoinability::LobbyJoinability_FriendsOnly ? L"The host has set the lobby joinability to friends only" : L"The host has set the lobby joinability to public");

		SendAnnouncementMessageToCurrentLobby(strInform, false);

		// GeneralsX @feature Android port 01/01/2027 Stored, not enforced: only the old service
		// could tell a friend of the host from a stranger, and that friend graph lives in an
		// account system this build does not have (anonymous logins, no social server). A host
		// who sets it expects the lobby to stop advertising itself, so the field is carried with
		// the rest of the settings and the lobby list filter is where it takes effect.
		m_CurrentLobby.settings["joinability"] = (int)joinabilityFlag;
		SendSettings();
	}
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_MySide(int side, int updatedStartPos)
{
	gxStopAutoStart();

	nlohmann::json jsonFields;
	jsonFields["faction"] = side;
	jsonFields["start_pos"] = updatedStartPos;
	SendMySlot(jsonFields);
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_MyColor(int color)
{
	gxStopAutoStart();

	nlohmann::json jsonFields;
	jsonFields["color"] = color;
	SendMySlot(jsonFields);
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_MyStartPos(int startpos)
{
	gxStopAutoStart();

	nlohmann::json jsonFields;
	jsonFields["start_pos"] = startpos;
	SendMySlot(jsonFields);
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_MyTeam(int team)
{
	gxStopAutoStart();

	nlohmann::json jsonFields;
	jsonFields["team"] = team;
	SendMySlot(jsonFields);
}

// GeneralsX @feature Android port 01/01/2027 The host moving a slot between open, closed and the
// three AI difficulties. Only non-player states ever reach here: the caller in the game setup
// menu takes the human case through UpdateCurrentLobby_KickUser first, and a seat nobody is in
// is a settings entry rather than a row, which is why this writes the document and not a slot.
void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_SetSlotState(uint16_t slotIndex, uint16_t slotState)
{
	if (slotState == SlotState::SLOT_EASY_AI || slotState == SlotState::SLOT_MED_AI || slotState == SlotState::SLOT_BRUTAL_AI)
	{
		gxTakeAISlot(m_CurrentLobby, (int)slotIndex, (int)slotState);
	}
	else
	{
		gxFreeAISlot(m_CurrentLobby, (int)slotIndex);
	}

	SendSettings();
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_KickUser(int64_t userID, UnicodeString name)
{
	std::string strRoomID = gxCurrentRoomID();
	if (strRoomID.empty())
	{
		return;
	}

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = strRoomID;
	jsonArgs["p_user_id"] = userID;

	NGMP_OnlineServicesManager::PostRpc("go_kick_member", jsonArgs,
		[name](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				gxLogFailure("Removing a player from the lobby", statusCode, jsonBody);
				return;
			}

			UnicodeString msg;
			msg.format(L"'%s' was kicked by the host.", name.str());
			NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
			if (pLobbyInterface != nullptr)
			{
				pLobbyInterface->SendAnnouncementMessageToCurrentLobby(msg, true);
			}
		});
}

void NGMP_OnlineServices_LobbyInterface::UpdateCurrentLobby_ForceReady()
{
	std::string strRoomID = gxCurrentRoomID();
	if (strRoomID.empty())
	{
		return;
	}

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = strRoomID;

	NGMP_OnlineServicesManager::PostRpc("go_force_ready", jsonArgs,
		[](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				gxLogFailure("Accepting everyone for the host", statusCode, jsonBody);
				return;
			}

			NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
			if (pLobbyInterface != nullptr)
			{
				UnicodeString msg = TheGameText->fetch("GX:ForcedReady");
				pLobbyInterface->SendAnnouncementMessageToCurrentLobby(msg, true);
			}
		});
}

// GeneralsX @feature Android port 01/01/2027 The other half of the host pressing start. The
// channel message is what launches everyone a tick later; this is what makes the room a match, so
// a player whose channel dropped still starts on their next poll, and so a second press cannot
// reopen a game that began. The database answers "not everyone is ready" and the host's screen
// keeps the accept boxes as they are.
void NGMP_OnlineServices_LobbyInterface::StartGame()
{
	std::string strRoomID = gxCurrentRoomID();
	if (strRoomID.empty())
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Start refused: not in a lobby");
		return;
	}

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = strRoomID;

	NGMP_OnlineServicesManager::PostRpc("go_start_game", jsonArgs,
		[](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				gxLogFailure("Starting the match", statusCode, jsonBody);
			}
			else
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Match started on the server");
			}
		});
}

// GeneralsX @feature Android port 01/01/2027 Ready, which the old socket carried as a push. The
// value is remembered so a poll that redraws the lobby with the state we already sent does not
// write it a second time; the room is small and the free tier is not unlimited.
void NGMP_OnlineServices_LobbyInterface::SetReady(bool bReady)
{
	const int nReady = bReady ? 1 : 0;
	if (nReady == m_nReadySent)
	{
		return;
	}

	std::string strRoomID = gxCurrentRoomID();
	if (strRoomID.empty())
	{
		return;
	}

	m_nReadySent = nReady;

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = strRoomID;
	jsonArgs["p_ready"] = bReady;

	NGMP_OnlineServicesManager::PostRpc("go_set_ready", jsonArgs,
		[bReady](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				gxLogFailure("Setting ready state", statusCode, jsonBody);
			}
			else
			{
				NetworkLog(ELogVerbosity::LOG_DEBUG, "[NGMP] Ready state sent: %d", (int)bReady);
			}
		});
}

// GeneralsX @feature Android port 01/01/2027 The lobby lock is a settings field now, which the
// database mirrors into its own column when the document is saved; empty means open.
void NGMP_OnlineServices_LobbyInterface::SetLobbyPassword(std::string strPassword)
{
	if (!IsInLobby())
	{
		return;
	}

	m_CurrentLobby.settings["password"] = strPassword;
	SendSettings();
}

void NGMP_OnlineServices_LobbyInterface::RemoveLobbyPassword()
{
	SetLobbyPassword(std::string());
}

void NGMP_OnlineServices_LobbyInterface::SendChatMessageToCurrentLobby(UnicodeString& strChatMsgUnicode, bool bIsAction)
{
	std::shared_ptr<WebSocket>  pWS = NGMP_OnlineServicesManager::GetWebSocket();;
	if (pWS != nullptr)
	{
		pWS->SendData_LobbyChatMessage(strChatMsgUnicode, bIsAction, false, false);
	}
}

// TODO_NGMP: Just send a separate packet for each announce, more efficient and less hacky
void NGMP_OnlineServices_LobbyInterface::SendAnnouncementMessageToCurrentLobby(UnicodeString& strAnnouncementMsgUnicode, bool bShowToHost)
{
	std::shared_ptr<WebSocket>  pWS = NGMP_OnlineServicesManager::GetWebSocket();;
	if (pWS != nullptr)
	{
		pWS->SendData_LobbyChatMessage(strAnnouncementMsgUnicode, false, true, bShowToHost);
	}
}

NGMP_OnlineServices_LobbyInterface::NGMP_OnlineServices_LobbyInterface()
{

}

void NGMP_OnlineServices_LobbyInterface::SearchForLobbies(std::function<void()> onStartCallback, std::function<void(std::vector<LobbyEntry>)> onCompleteCallback)
{
	if (m_bSearchInProgress)
	{
		return;
	}

	m_fnCallbackSearchForLobbiesComplete = onCompleteCallback;

	m_bSearchInProgress = true;
	m_vecLobbies.clear();

	if (onStartCallback != nullptr)
	{
		onStartCallback();
	}

	// GeneralsX @refactor Android port 01/01/2027 One RPC instead of a GET: go_list_lobbies
	// answers with waiting rooms only, already newest-first, and with the password taken out of
	// the settings it hands back -- the row's "passworded" flag is all a stranger gets to see.
	//
	// Two things the old reply carried and this one cannot: a latency per lobby and a region per
	// player. Both were measured by a service that no longer exists, so those fields keep their
	// defaults -- which is what the game list already showed whenever that request failed.
	NGMP_OnlineServicesManager::PostRpc("go_list_lobbies", nlohmann::json::object(),
		[this](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess)
			{
				gxLogFailure("Listing open lobbies", statusCode, jsonBody);
			}
			else if (!jsonBody.is_array())
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Lobby list came back as something other than an array");
			}
			else
			{
				for (const nlohmann::json& jsonLobby : jsonBody)
				{
					LobbyEntry lobbyEntry;

					lobbyEntry.lobbyID = gxInt64(jsonLobby, "lobby_id", -1);
					lobbyEntry.room_uuid = gxStr(jsonLobby, "id");
					lobbyEntry.code = gxStr(jsonLobby, "code");
					lobbyEntry.state = "waiting";
					lobbyEntry.owner = gxInt64(jsonLobby, "owner", -1);
					lobbyEntry.passworded = gxBool(jsonLobby, "passworded", false);

					gxApplySettingsInto(jsonLobby, lobbyEntry);

					if (jsonLobby.contains("members") && jsonLobby["members"].is_array())
					{
						for (const nlohmann::json& jsonMember : jsonLobby["members"])
						{
							LobbyMemberEntry memberEntry;
							if (gxMemberRowFromJSON(jsonMember, memberEntry))
							{
								lobbyEntry.members.push_back(memberEntry);
							}
						}
					}

					BuildDenseMembers(lobbyEntry);

					// correct map path: a lobby carries the map file's leaf, not a path this client can use
					if (lobbyEntry.map_official)
					{
						lobbyEntry.map_path = gxResolveOfficialMapPath(lobbyEntry.map_path);
					}
					else
					{
						lobbyEntry.map_path = gxResolveCustomMapPath(lobbyEntry.map_path);
					}

					m_vecLobbies.push_back(lobbyEntry);
				}
			}

			if (m_fnCallbackSearchForLobbiesComplete != nullptr)
			{
				m_fnCallbackSearchForLobbiesComplete(m_vecLobbies);
			}
			m_bSearchInProgress = false;
		});
}

void NGMP_OnlineServices_LobbyInterface::ResetJoinOrder()
{
	m_setMembersBeforeUs.clear();
	m_bJoinOrderKnown = false;
}

// the first member list after joining holds everyone who was there before us
void NGMP_OnlineServices_LobbyInterface::RecordJoinOrder(const std::vector<LobbyMemberEntry>& members)
{
	if (m_bJoinOrderKnown)
	{
		return;
	}

	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	int64_t myUserID = pAuthInterface == nullptr ? -1 : pAuthInterface->GetUserID();

	// only a list from after our join counts
	std::set<int64_t> setOthers;
	bool bContainsUs = false;
	for (const LobbyMemberEntry& member : members)
	{
		if (member.user_id == myUserID)
		{
			bContainsUs = true;
		}
		else
		{
			setOthers.insert(member.user_id);
		}
	}

	if (!bContainsUs)
	{
		return;
	}

	m_setMembersBeforeUs = std::move(setOthers);
	m_bJoinOrderKnown = true;
}

bool NGMP_OnlineServices_LobbyInterface::IsHost()
{
	if (IsInLobby())
	{
		NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
		int64_t myUserID = pAuthInterface == nullptr ? -1 : pAuthInterface->GetUserID();
		return m_CurrentLobby.owner == myUserID;
	}

	return false;
}


// GeneralsX @feature Android port 01/01/2027 Nothing opened the first P2P connection once
// GeneralsOnline went away. The service used to pick one side of every pair and tell it to
// start signalling; with no service both sides waited for the other, the mesh stayed empty,
// and pressing start answered "The following players are still connecting".
// GeneralsX @bugfix Android port 01/01/2027 First cut of this nudge only made the higher user id
// broadcast a request, copying the reconnect rule in NetworkMesh.cpp. Measured on two devices
// that got signalling flowing but no connection: the asked-for side connected, and the asking
// side died with GameNetworkingSockets problem 5003 "App didn't accept or close incoming
// connection in time". The reason is in OnSteamNetConnectionStatusChanged - it finds which
// lobby player a handle belongs to by scanning m_mapConnections for a matching handle, and this
// code never adds an entry except in StartConnectionSignalling (NetworkMesh.cpp line 1093). A
// purely inbound connection therefore has no entry, the lookup answers -1, every guard in the
// Connecting branch is skipped, AcceptConnection is never called, and the request times out.
// GeneralsX @bugfix Android port 02/01/2027 Making both sides dial was the wrong answer to that, and
// two devices showed why. When two connect attempts between the same pair meet, GameNetworkingSockets
// merges them by letting the side that was already connecting accept the incoming one -- and that
// shortcut calls AcceptConnection instead of the path that finishes the crypto handshake first. Its
// ConnectOK therefore carries no certificate and no session key (the tablet asserted
// "connections.cpp(2622) m_bCryptKeysValid" and "p2p.cpp(1611) BCryptKeysValid()" at the moment it
// built one), and the peer refuses it with problem 4002 "Crypto handshake missing cert or session
// data". So one side dials and the other answers the knock, which is what the mesh now does by naming
// a caller from its identity rather than only from its handle. The dialer is the lower user id, the
// same rule the mesh's reconnect path uses, so the two never disagree about who speaks.
void NGMP_OnlineServices_LobbyInterface::KickMeshSignallingForMissingPeers()
{
	if (m_pLobbyMesh == nullptr || !IsInLobby())
	{
		return;
	}

	const int64_t nNow = gxNowMS();
	if (nNow < m_timeNextMeshKickMS)
	{
		return;
	}
	m_timeNextMeshKickMS = nNow + 4000;

	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	if (pAuthInterface == nullptr)
	{
		return;
	}

	const int64_t myUserID = pAuthInterface->GetUserID();

	for (const LobbyMemberEntry& member : m_CurrentLobby.members)
	{
		if (!member.IsHuman() || member.user_id == myUserID)
		{
			continue;
		}

		// A connection that exists, even one still negotiating, is one already asked about.
		if (m_pLobbyMesh->GetConnectionForUser(member.user_id) != nullptr)
		{
			continue;
		}

		// GeneralsX @bugfix Android port 02/01/2027 Of a pair, the lower user id is the one that dials;
		// the other side's job is to answer, which the mesh now knows how to do. See above for what
		// happens when both dial.
		if (myUserID > member.user_id)
		{
			continue;
		}

		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] No mesh connection to user %lld yet, opening one from this side", member.user_id);
		m_pLobbyMesh->StartConnectionSignalling(member.user_id, 0);
	}
}


void NGMP_OnlineServices_LobbyInterface::Tick()
{
	// cheats
#if defined(GENERALS_ONLINE_ALL_SCIENCES)
	static bool GrantAllSciences = true;
	if (GrantAllSciences)
	{
		//GrantAllSciences = false;
		Player* player = ThePlayerList->getLocalPlayer();
		if (player)
		{
			// cheese festival: do NOT imitate this code. it is for debug purposes only.
			std::vector<AsciiString> v = TheScienceStore->friend_getScienceNames();
			for (int i = 0; i < v.size(); ++i)
			{
				ScienceType st = TheScienceStore->getScienceFromInternalName(v[i]);
				if (st != SCIENCE_INVALID && TheScienceStore->isScienceGrantable(st))
				{
					player->grantScience(st);
					TheInGameUI->message(UnicodeString(L"Granting all sciences!"));
				}
			}
		}

	}
#endif

#if defined(GENERALS_ONLINE_MAX_SCIENCES_POINTS)
	static bool GrantSciencePoints = false;
	if (GrantSciencePoints)
	{
		GrantSciencePoints = false;
		Player* player2 = ThePlayerList->getLocalPlayer();
		if (player2 && player2->isPlayerActive())
		{
			player2->setRankLevel(5);
			player2->addSciencePurchasePoints(100);
			TheInGameUI->message(UnicodeString(L"Adding a SciencePurchasePoint and setting to max general level"));
		}
	}
#endif

	// GeneralsX @bugfix Android port 10/07/2026 P2P transport (NetworkMesh)
	// deferred, see NGMP_include.h -- m_pLobbyMesh is always null in this build.
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
	if (m_pLobbyMesh != nullptr)
	{
		m_pLobbyMesh->Flush();
		m_pLobbyMesh->Tick();
		KickMeshSignallingForMissingPeers();
	}

	if (m_bCannotConnectToLobbyPending)
	{
		m_bCannotConnectToLobbyPending = false;

		auto callbackCopy = m_OnCannotConnectToLobbyCallback;
		if (callbackCopy != nullptr)
		{
			callbackCopy();
		}
	}
#endif

	// GeneralsX @refactor Android port 01/01/2027 The block here used to be a five second timer
	// around a commented-out UpdateRoomDataCache() and a note asking whether the safety measure was
	// still needed. It was: GeneralsOnline pushed the lobby to everyone in it, so the read was only
	// insurance against a lost push. Nothing pushes a database row now, so this is how a lobby stays
	// true -- a short clock while the room is a lobby, a longer one once the match has begun, and a
	// stale flag on the game list so it re-queries the way it already does when the player presses
	// refresh.
	if (IsInLobby())
	{
		PollCurrentRoom();
	}
	else
	{
		PollLobbyListDirty();
	}

	// do we have a pending start?
	if (IsHost())
	{
		if (m_timeStartAutoReadyCountdown > 0)
		{
			const int64_t currTime = gxNowMS();
			if ((currTime - m_timeStartAutoReadyCountdown) > 30000)
			{
				// TODO_NGMP: Don't do this clientside...
				UpdateCurrentLobby_ForceReady();
				ClearAutoReadyCountdown();
				if (TheNGMPGame && TheNGMPGame->IsCountdownStarted())
					TheNGMPGame->StopCountdown();
			}
		}
	}

	// real time outcome upload
	if (TheVictoryConditions != nullptr && TheNGMPGame != nullptr && TheNGMPGame->isGameInProgress())
	{
		// is the game over for us?
		if (TheVictoryConditions->isLocalAlliedDefeat() || TheVictoryConditions->isLocalDefeat() || TheVictoryConditions->isLocalAlliedVictory())
		{
			NGMP_OnlineServices_StatsInterface* pStatsInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_StatsInterface>();
			if (pStatsInterface != nullptr)
			{
				Player* localPlayer = ThePlayerList->getLocalPlayer();

				if (localPlayer != nullptr)
				{
					if (!TheNGMPGame->HasCommittedOutcome())
					{
						TheNGMPGame->SetHasCommittedOutcome();
						pStatsInterface->CommitMyOutcome(localPlayer->getScoreKeeper(), TheVictoryConditions->isLocalAlliedVictory());
					}
				}
			}
		}
	}
}

// GeneralsX @refactor Android port 01/01/2027 Ready is a column on the member row now, not a packet
// on the socket, so the one decision this makes -- am I ready -- is written through SetReady, which
// remembers what it last sent and stays quiet while the answer is unchanged. That is what lets the
// game setup menu keep calling this on every refresh of the player list. The rule is the old one:
// a host is always ready, and everybody else is ready when the game's own slot says they are
// accepted, because the accept boxes on the screen are the thing the player is looking at.
void NGMP_OnlineServices_LobbyInterface::ApplyLocalUserPropertiesToCurrentNetworkRoom()
{
	if (!IsInLobby() || TheNGMPGame == nullptr)
	{
		return;
	}

	if (IsHost())
	{
		SetReady(true);
		return;
	}

	GameSlot* pLocalSlot = TheNGMPGame->getSlot(TheNGMPGame->getLocalSlotNum());
	if (pLocalSlot != nullptr)
	{
		SetReady(pLocalSlot->isAccepted());
	}
}

// GeneralsX @feature Android port 01/01/2027 The room's member rows are the people in it, which
// is exactly what a database row can be. AI seats are not, so they live in the settings document
// instead, and the game needs the two merged: NGMPGame::UpdateSlotsFromCurrentLobby walks slot
// index 0..MAX_SLOTS and reads one entry per index, so anything short of a full vector makes it
// show the wrong name on the wrong seat.
void NGMP_OnlineServices_LobbyInterface::BuildDenseMembers(LobbyEntry& lobbyEntry)
{
	std::vector<LobbyMemberEntry> vecHumans;
	vecHumans.swap(lobbyEntry.members);

	std::vector<LobbyMemberEntry> vecDense(MAX_SLOTS);
	for (Int i = 0; i < MAX_SLOTS; ++i)
	{
		vecDense[i].user_id = -1;
		vecDense[i].m_SlotIndex = (uint16_t)i;
		vecDense[i].m_SlotState = SlotState::SLOT_OPEN;
	}

	Int nAICount = 0;
	for (const nlohmann::json& jsonSeat : gxAISlots(lobbyEntry))
	{
		const Int nSlot = gxInt(jsonSeat, "slot", -1);
		const Int nState = gxInt(jsonSeat, "slot_state", 0);
		if (nSlot < 0 || nSlot >= MAX_SLOTS)
			continue;
		if (nState != SlotState::SLOT_EASY_AI && nState != SlotState::SLOT_MED_AI && nState != SlotState::SLOT_BRUTAL_AI)
			continue;

		LobbyMemberEntry& seat = vecDense[nSlot];
		seat.user_id = -1;
		seat.display_name.clear();
		seat.m_SlotIndex = (uint16_t)nSlot;
		seat.m_SlotState = (uint16_t)nState;
		seat.m_bIsReady = true;
		seat.has_map = true;
		seat.side = gxInt(jsonSeat, "faction", -1);
		seat.color = gxInt(jsonSeat, "color", -1);
		seat.team = gxInt(jsonSeat, "team", -1);
		seat.startpos = gxInt(jsonSeat, "start_pos", -1);
		++nAICount;
	}

	for (const LobbyMemberEntry& human : vecHumans)
	{
		const Int nSlot = (Int)human.m_SlotIndex;
		if (nSlot < 0 || nSlot >= MAX_SLOTS)
			continue;

		// A person who arrives in a seat the host had given an AI takes it: the database hands out
		// slots without reading the settings document, and the alternative is two players on one
		// start position. The host writes the seat back off, in ApplyRoomState.
		if (vecDense[nSlot].m_SlotState != SlotState::SLOT_OPEN && vecDense[nSlot].m_SlotState != SlotState::SLOT_CLOSED)
			--nAICount;

		vecDense[nSlot] = human;
	}

	lobbyEntry.members = std::move(vecDense);

	// GeneralsX @feature Android port 01/01/2027 Players shown against the cap counts everyone in
	// a seat, not only the humans. A lobby the host filled with three bots is finished as far as a
	// joiner is concerned -- the server would happily seat a fourth person, since it has no idea
	// the seats are taken, and the only thing that would come of it is a game nobody can start.
	lobbyEntry.current_players = (Int)vecHumans.size() + nAICount;
}

// GeneralsX @feature Android port 01/01/2027 One room state -- from go__room_state, or handed back
// by any mutation that returns it -- into the lobby this client holds. Returns false when the
// room is not ours any more, which it has already left by then.
bool NGMP_OnlineServices_LobbyInterface::ApplyRoomState(const nlohmann::json& jsonRoom)
{
	if (!jsonRoom.is_object() || TheNGMPGame == nullptr)
	{
		return false;
	}

	LobbyEntry lobbyEntry;
	lobbyEntry.lobbyID = gxInt64(jsonRoom, "lobby_id", -1);
	lobbyEntry.room_uuid = gxStr(jsonRoom, "id");
	lobbyEntry.code = gxStr(jsonRoom, "code");
	lobbyEntry.state = gxStr(jsonRoom, "state", "waiting");
	lobbyEntry.owner = gxInt64(jsonRoom, "host_user_id", -1);

	gxApplySettingsInto(jsonRoom, lobbyEntry);

	if (jsonRoom.contains("members") && jsonRoom["members"].is_array())
	{
		for (const nlohmann::json& jsonMember : jsonRoom["members"])
		{
			LobbyMemberEntry memberEntry;
			if (gxMemberRowFromJSON(jsonMember, memberEntry))
			{
				lobbyEntry.members.push_back(memberEntry);
			}
		}
	}

	BuildDenseMembers(lobbyEntry);

	// correct map path: a lobby carries the map file's leaf, not a path this client can use
	if (lobbyEntry.map_official)
	{
		lobbyEntry.map_path = gxResolveOfficialMapPath(lobbyEntry.map_path);
	}
	else
	{
		lobbyEntry.map_path = gxResolveCustomMapPath(lobbyEntry.map_path);
	}

	if (lobbyEntry.lobby_type == ELobbyType::QuickMatch)
	{
		TheNGMPGame->markGameAsQM();
	}

	// store, we'll need it later and the lobby object is gone once we leave
	m_CurrentMatchID = lobbyEntry.match_id;

	// did the map change? cache that we need to reset and transmit our map ownership
	bool bNeedsHasMapUpdate = strcasecmp(lobbyEntry.map_path.c_str(), TheNGMPGame->getMap().str()) != 0;

	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	const int64_t myUserID = pAuthInterface == nullptr ? -1 : pAuthInterface->GetUserID();
	const bool bIAmHost = myUserID != -1 && lobbyEntry.owner == myUserID;

	// GeneralsX @feature Android port 01/01/2027 The durable half of the host pressing start. The
	// channel push is what launches everyone a tick later; this is what launches a player who was
	// not on the channel when it happened. Guarded by m_bStartObserved so one start is one start,
	// however many reads arrive after it -- and asked for at each exit, because a match can begin
	// while this client is already sitting in the game it started.
	auto observeStart = [&lobbyEntry, this]()
	{
		if (lobbyEntry.state != "ingame" || m_bStartObserved)
			return;

		m_bStartObserved = true;
		if (m_callbackStartGamePacket != nullptr)
		{
			m_callbackStartGamePacket();
		}
	};

	// dont let the database be authoritative during gameplay over the play list -- the game host
	// handles connections at this point. Everything else still applies, because match_id and the
	// room's state are exactly what a player whose channel hiccupped needs in order to start.
	if (TheNGMPGame->isGameInProgress() && !TheGameLogic->isLoadingMap())
	{
		lobbyEntry.members = m_CurrentLobby.members;
		lobbyEntry.current_players = m_CurrentLobby.current_players;
		m_CurrentLobby = lobbyEntry;

		observeStart();
		return true;
	}

	bool bWasMemberBefore = false;
	for (const LobbyMemberEntry& currentMember : m_CurrentLobby.members)
	{
		if (currentMember.IsHuman() && currentMember.user_id == myUserID)
		{
			bWasMemberBefore = true;
			break;
		}
	}

	bool bAmMemberNow = false;
	for (const LobbyMemberEntry& memberEntry : lobbyEntry.members)
	{
		if (!memberEntry.IsHuman())
			continue;

		if (memberEntry.user_id == myUserID)
			bAmMemberNow = true;

		// did anyone's map ownership change, and are they now without it?
		bool bKnown = false;
		bool bOldHadMap = false;
		for (const LobbyMemberEntry& currentMember : m_CurrentLobby.members)
		{
			if (currentMember.IsHuman() && currentMember.user_id == memberEntry.user_id)
			{
				bKnown = true;
				bOldHadMap = currentMember.has_map;
				break;
			}
		}

		if ((!bKnown || bOldHadMap != memberEntry.has_map) && !memberEntry.has_map && m_cbPlayerDoesntHaveMap != nullptr)
		{
			m_cbPlayerDoesntHaveMap(memberEntry);
		}
	}

	if (bWasMemberBefore && !bAmMemberNow)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] We were kicked from the lobby...");
		LeaveCurrentLobby();
		OnKickedFromLobby();
		return false;
	}

	// GeneralsX @feature Android port 01/01/2027 A room that is closed is a room nobody is in:
	// the host left, or someone closed it, and the seat this player held is gone with it. The
	// game setup menu already turns this flag into "the host has left" and a trip back to the
	// lobby list, which is exactly what the old service's 404 on a lobby read did.
	if (lobbyEntry.state == "closed")
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] The lobby we were in has been closed");
		m_bPendingHostHasLeft = true;
		LeaveCurrentLobby();
		return false;
	}

	// did the host change?
	if (lobbyEntry.owner != m_CurrentLobby.owner && m_CurrentLobby.lobbyID != -1)
	{
		if (lobbyEntry.lobby_type != ELobbyType::QuickMatch)
		{
			m_bHostMigrated = true;
		}
	}

	// stop countdown if the seat count actually dropped and we're the host
	if (bIAmHost && TheNGMPGame->IsCountdownStarted() && lobbyEntry.current_players < m_CurrentLobby.current_players)
	{
		TheNGMPGame->StopCountdown();
	}

	// store
	m_CurrentLobby = lobbyEntry;
	RecordJoinOrder(lobbyEntry.members);

	// GeneralsX @bugfix Android port 02/01/2027 Ready is a database column, and the host clears it
	// when the lobby changes (map or settings, a slot edit, a kick, a join or a leave), the way
	// retail clears every guest's accept and pushes the roster. m_nReadySent caches what this
	// client last wrote; without reading the room's own row back into it, a guest whose ready was
	// cleared would press ACCEPT and SetReady would return early, still believing it had sent the
	// value the host just reset. Keeping the cache equal to the room's row makes the next accept
	// send go_set_ready again.
	for (const LobbyMemberEntry& memberEntry : m_CurrentLobby.members)
	{
		if (memberEntry.IsHuman() && memberEntry.user_id == myUserID)
		{
			m_nReadySent = memberEntry.m_bIsReady ? 1 : 0;
			break;
		}
	}

	// GeneralsX @feature Android port 01/01/2027 The realtime channel is the room, so it follows
	// the room: a join names the channel, and the only way onto another one is through a lobby
	// list, which has already left this one. JoinRoomChannel does nothing when this channel is
	// already open or on its way, so a poll -- which is most of these calls -- costs nothing.
	std::shared_ptr<WebSocket> pWS = NGMP_OnlineServicesManager::GetWebSocket();
	if (pWS != nullptr && !m_CurrentLobby.room_uuid.empty())
	{
		pWS->JoinRoomChannel(m_CurrentLobby.room_uuid);
	}

	// The host's client is the one that can write settings, so it is the one that clears a seat a
	// person has moved into. One write; every other player's board follows on their next read.
	if (bIAmHost)
	{
		bool bSeatFreed = false;
		for (const LobbyMemberEntry& memberEntry : m_CurrentLobby.members)
		{
			if (!memberEntry.IsHuman())
				continue;

			if (gxAISlotHeld(m_CurrentLobby, (Int)memberEntry.m_SlotIndex))
			{
				gxFreeAISlot(m_CurrentLobby, (Int)memberEntry.m_SlotIndex);
				bSeatFreed = true;
			}
		}

		if (bSeatFreed)
		{
			SendSettings();
		}
	}

	// inform game instance too
	TheNGMPGame->SyncWithLobby(m_CurrentLobby);
	TheNGMPGame->UpdateSlotsFromCurrentLobby();

	if (bNeedsHasMapUpdate)
	{
		UpdateCurrentLobby_HasMap();
	}

	// GeneralsX @feature Android port 01/01/2027 The lobby menu's player list reads the rooms
	// interface, which has no roster of its own any more: the lobby is the only group a player is
	// ever in. AIs stay out of it -- that list is a list of people, keyed by account.
	NGMP_OnlineServices_RoomsInterface* pRoomsInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_RoomsInterface>();
	if (pRoomsInterface != nullptr)
	{
		std::unordered_map<uint64_t, NetworkRoomMember> mapRoster;
		for (const LobbyMemberEntry& memberEntry : m_CurrentLobby.members)
		{
			if (!memberEntry.IsHuman())
				continue;

			NetworkRoomMember roomMember;
			roomMember.user_id = memberEntry.user_id;
			roomMember.display_name = memberEntry.display_name;
			roomMember.m_bIsReady = memberEntry.m_bIsReady;
			roomMember.m_bIsHost = memberEntry.user_id == m_CurrentLobby.owner;
			roomMember.m_connectionState = memberEntry.m_connectionState;
			mapRoster[(uint64_t)memberEntry.user_id] = roomMember;
		}

		pRoomsInterface->OnRosterUpdated(mapRoster);
	}

	if (m_RosterNeedsRefreshCallback != nullptr)
	{
		m_RosterNeedsRefreshCallback();
	}

	observeStart();

	return true;
}

// GeneralsX @bugfix Android port 07/11/2026 - sync with upstream: callback now reports success/failure
// GeneralsX @refactor Android port 01/01/2027 This used to GET the lobby from GeneralsOnline and
// parse the answer the service chose to give. It is now go_get_room on the room's uuid, and the
// parsing lives in ApplyRoomState so a mutation that hands back the same room state can use it.
void NGMP_OnlineServices_LobbyInterface::UpdateRoomDataCache(std::function<void(bool)> fnCallback)
{
	// refresh lobby
	if (m_CurrentLobby.lobbyID == -1 || TheNGMPGame == nullptr)
	{
		if (fnCallback != nullptr)
		{
			fnCallback(false);
		}
		return;
	}

	const std::string strRoomID = m_CurrentLobby.room_uuid;
	if (strRoomID.empty())
	{
		if (fnCallback != nullptr)
		{
			fnCallback(false);
		}
		return;
	}

	const int64_t nLobbyID = m_CurrentLobby.lobbyID;

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = strRoomID;

	NGMP_OnlineServicesManager::PostRpc("go_get_room", jsonArgs,
		[this, nLobbyID, fnCallback](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			// safety, the lobby could have been torn down by the time the answer arrives
			if (!IsInLobby() || m_CurrentLobby.lobbyID != nLobbyID || TheNGMPGame == nullptr)
			{
				if (fnCallback != nullptr)
				{
					fnCallback(false);
				}
				return;
			}

			if (!bSuccess)
			{
				gxLogFailure("Reading the lobby", statusCode, jsonBody);
				if (fnCallback != nullptr)
				{
					fnCallback(false);
				}
				return;
			}

			if (fnCallback != nullptr)
			{
				fnCallback(ApplyRoomState(jsonBody));
			}
		});
}

// GeneralsX @feature Android port 01/01/2027 The lobby reads itself, on a clock, because a
// Supabase channel relays what is broadcast on it and holds no state: a seat that changed while
// this player's socket was renegotiating is only ever seen by asking. While the room is a lobby
// the question goes out every 1.2 s, which is shorter than the host's start countdown and long
// enough that four players cost a fraction of the free tier's requests; once the match has begun
// it settles to five seconds, where its job is to catch the one player who never got the push.
void NGMP_OnlineServices_LobbyInterface::PollCurrentRoom(void)
{
	if (m_bRoomPollInFlight)
	{
		return;
	}

	const int64_t nNow = gxNowMS();
	if (nNow < m_nextRoomPollTime)
	{
		return;
	}

	m_nextRoomPollTime = nNow + (m_CurrentLobby.state == "ingame" ? 5000 : 1200);
	m_bRoomPollInFlight = true;

	nlohmann::json jsonArgs;
	jsonArgs["p_room"] = m_CurrentLobby.room_uuid;

	NGMP_OnlineServicesManager::PostRpc("go_get_room", jsonArgs,
		[this](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			m_bRoomPollInFlight = false;

			if (!bSuccess)
			{
				// GeneralsX @feature Android port 01/01/2027 Two different things look the same from
				// here: the room is gone, and the network blinked. PostgREST turns the database's
				// own raise_exception into HTTP 400 carrying the text, and only that text tells
				// them apart -- go_get_room has no membership row to read for a room that closed,
				// so it answers the same way whether this player was kicked or the lobby vanished.
				// Anything else is retried on the next tick, because the alternative to retrying
				// is throwing a player out of a game over a dropped packet.
				if (gxRpcSays(jsonBody, "not a member"))
				{
					NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Lobby poll says this room is no longer ours, leaving");
					if (IsInLobby())
					{
						LeaveCurrentLobby();
					}
					return;
				}

				gxLogFailure("Polling the lobby", statusCode, jsonBody);
				return;
			}

			if (IsInLobby())
			{
				ApplyRoomState(jsonBody);
			}
		});
}

// GeneralsX @feature Android port 01/01/2027 The game list used to be pushed whenever any lobby
// opened, closed or filled a seat. Nothing pushes that now, so the list is simply marked stale on
// a timer and the lobby menu rebuilds it the way it already does when the player hits refresh.
void NGMP_OnlineServices_LobbyInterface::PollLobbyListDirty(void)
{
	const int64_t nNow = gxNowMS();
	if (nNow < m_nextListStaleTime)
	{
		return;
	}

	m_nextListStaleTime = nNow + 5000;
	SetLobbyListDirty();
}

// GeneralsX @refactor Android port 01/01/2027 Joining is one call now. go_join_room_by_id hands out
// the seat and answers with the whole room state, so the extra read the old path made after a
// successful join -- "TODO_NGMP: dont do extra get here, just return it in the put" -- is gone:
// ApplyRoomState consumes the reply directly, and the joiner's own seat is in it.
//
// What the room refuses, it refuses in words. The old service said 401 for a wrong password, 406
// for a full lobby, 404 for one that had closed, and PostgREST turns each raise_exception here into
// HTTP 400 carrying the text, so the three verdicts the player can act on are read off the message.
// A refusal that matches none of them stays the generic failure and the log carries what the room
// actually answered, which is the whole point of the log line.
void NGMP_OnlineServices_LobbyInterface::JoinLobby(LobbyEntry lobbyInfo, std::string strPassword)
{
	if (m_bAttemptingToJoinLobby)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "Not attempting to join lobby because a join attempt is already in progress");
		return;
	}

	m_bAttemptingToJoinLobby = true;
	m_CurrentLobby = LobbyEntry();
	ResetJoinOrder();

	// GeneralsX @feature Android port 01/01/2027 The version gate used to be the service's: it
	// compared the host's exe_crc/ini_crc against the joiner's and answered 417. Nothing here can
	// open a game executable, so the same two numbers the lobby list carried are compared on this
	// machine and reported through the result the menu already shows for 417. A lobby whose host
	// never published them (crc 0) is not gated, exactly as a lobby from a build that predates the
	// check was not.
	//
	// The numbers are not secret and not a defence -- they are a version stamp, and the reason the
	// check exists is that a mismatched pair desyncs on the first frame, which looks nothing like a
	// version problem to the two players involved.
	if (lobbyInfo.exe_crc != 0 && lobbyInfo.ini_crc != 0 &&
		(lobbyInfo.exe_crc != TheGlobalData->m_exeCRC || lobbyInfo.ini_crc != TheGlobalData->m_iniCRC))
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Failed to join lobby: Anticheat mismatch (host exe_crc=%u ini_crc=%u, local exe_crc=%u ini_crc=%u)",
			lobbyInfo.exe_crc, lobbyInfo.ini_crc, TheGlobalData->m_exeCRC, TheGlobalData->m_iniCRC);

		m_bAttemptingToJoinLobby = false;
		if (m_callbackJoinedLobby != nullptr)
		{
			m_callbackJoinedLobby(EJoinLobbyResult::JoinLobbyResult_AnticheatMismatch);
		}
		return;
	}

	// GeneralsX @bugfix Android port 13/09/2026 The mesh is built HERE, before the request, and that
	// ordering is load-bearing: the signalling notice reaches the WebSocket handler while this
	// request is still in flight, and a handler with no mesh drops it (OnlineServices_RoomsInterface,
	// "Network mesh is null"). The joiner then never starts signalling, cannot accept the host's
	// inbound connection either, and both sides wait for each other until the connection times out.
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
	if (m_pLobbyMesh == nullptr)
	{
		m_pLobbyMesh = new NetworkMesh();
	}

	// GeneralsX @feature Android port 01/01/2027 AwaitTurnCredentials() is deliberately not called.
	// It exists so a mesh can wait out the few hundred milliseconds between the join request and the
	// join response that carried relay credentials, and this backend issues none: holding signalling
	// for credentials that will never come would only add that wait's timeout (5 s) to every join.
	// The mesh goes out with the STUN servers it configures for itself, which is the honest state of
	// affairs -- two phones on different carriers may well need a relay this build does not have.
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Lobby mesh has no TURN credentials (this backend issues none), signalling starts immediately");
#endif

	nlohmann::json jsonArgs;
	jsonArgs["p_lobby_id"] = lobbyInfo.lobbyID;
	if (!strPassword.empty())
	{
		jsonArgs["p_password"] = strPassword;
	}

	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Joining lobby with id %lld", (long long)lobbyInfo.lobbyID);

	const int64_t nLobbyID = lobbyInfo.lobbyID;

	NGMP_OnlineServicesManager::PostRpc("go_join_room_by_id", jsonArgs,
		[this, nLobbyID](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			// reset trying to join
			ResetLobbyTryingToJoin();

			EJoinLobbyResult JoinResult = EJoinLobbyResult::JoinLobbyResult_JoinFailed;

			if (!bSuccess)
			{
				if (gxRpcSays(jsonBody, "bad password"))
				{
					JoinResult = EJoinLobbyResult::JoinLobbyResult_BadPassword;
					NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Couldn't join lobby, the password was wrong");
				}
				else if (gxRpcSays(jsonBody, "room full"))
				{
					JoinResult = EJoinLobbyResult::JoinLobbyResult_FullRoom;
					NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Failed to join lobby: Lobby is full");
				}
				else if (gxRpcSays(jsonBody, "room not found"))
				{
					NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Failed to join lobby: Lobby not found");
				}
				else
				{
					gxLogFailure("Joining the lobby", statusCode, jsonBody);
				}
			}
			else
			{
				// One account, one seat: go_join_room_by_id hands back the room unchanged when this
				// player is already in it, so a second device on one login sits in the first
				// device's lobby rather than being refused. That is worth a line in the log because
				// it is the first thing a player with a phone and a tablet blames the port for.
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Joined lobby %lld", (long long)nLobbyID);
				JoinResult = EJoinLobbyResult::JoinLobbyResult_Success;
			}

			if (JoinResult != EJoinLobbyResult::JoinLobbyResult_Success)
			{
				m_bAttemptingToJoinLobby = false;
				if (m_callbackJoinedLobby != nullptr)
				{
					m_callbackJoinedLobby(JoinResult);
				}
				return;
			}

			// for safety
			if (TheNGMPGame != nullptr)
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "NGMP_OnlineServices_LobbyInterface::JoinLobby - Safety check - Expected NGMPGame to be null by now, it wasn't so forcefully destroying");
				delete TheNGMPGame;
				TheNGMPGame = nullptr;
			}

			// TODO_NGMP: Cleanup game + dont store 2 ptrs
			TheNGMPGame = new NGMPGame();

			// set in game, this actually means in lobby... not in game play, and is necessary to start the game
			TheNGMPGame->setInGame();

			// set some initial dummy data so the game doesnt balk; ApplyRoomState below replaces it
			// with what the lobby says before anything is drawn.
			TheNGMPGame->setStartingCash(TheGlobalData->m_defaultStartingCash);

			// A join is a new room with new seats: nothing has been written to it yet, and no start
			// of this room has been seen.
			m_nReadySent = -1;
			m_bStartObserved = false;
			m_nextRoomPollTime = 0;

			// ApplyRoomState needs the game object, which is why it runs after the lines above; it
			// syncs the slots, marks the map question, and joins the room's channel.
			if (!ApplyRoomState(jsonBody))
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] The room refused to describe itself after a successful join");

				m_bAttemptingToJoinLobby = false;
				if (m_callbackJoinedLobby != nullptr)
				{
					m_callbackJoinedLobby(EJoinLobbyResult::JoinLobbyResult_JoinFailed);
				}
				return;
			}

			OnJoinedOrCreatedLobby(true, [this]()
				{
					m_bAttemptingToJoinLobby = false;
					if (m_callbackJoinedLobby != nullptr)
					{
						m_callbackJoinedLobby(EJoinLobbyResult::JoinLobbyResult_Success);
					}
				});
		});
}

// GeneralsX @feature Android port 01/01/2027 Leaving is a room write, and one call covers both
// cases the old client distinguished: go_leave_room deletes this player's member row, and when the
// player leaving is the host it also closes the room and removes everybody else's. That is what
// makes a host leaving a lobby read as "the host has left" for the others rather than as a lobby
// with one fewer person -- their next poll gets "not a member of this room", which the room state
// path already turns into the flag the game setup menu shows.
void NGMP_OnlineServices_LobbyInterface::LeaveCurrentLobby()
{
	m_bCannotConnectToLobbyPending = false;
	ResetJoinOrder();

	// reset host migration flags
	ResetHostMigrationFlags();

	// GeneralsX @bugfix Android port 10/07/2026 P2P transport (NetworkMesh)
	// deferred, see NGMP_include.h -- m_pLobbyMesh is always null in this build.
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
	// kill mesh
	if (m_pLobbyMesh != nullptr)
	{
		m_pLobbyMesh->Disconnect();
		delete m_pLobbyMesh;
		m_pLobbyMesh = nullptr;
	}
#endif

	if (TheNGMPGame != nullptr)
	{
		delete TheNGMPGame;
		TheNGMPGame = nullptr;
	}

	m_timeStartAutoReadyCountdown = -1;

	// GeneralsX @feature Android port 01/01/2027 The things that were true of this room and of no
	// other: the ready value the server holds, whether this room's start has been seen, and when to
	// ask about it next. Left unset, the first lobby of a session would believe it had already sent
	// ready, and a second lobby would not poll for a second.
	m_nReadySent = -1;
	m_bStartObserved = false;
	m_nextRoomPollTime = 0;
	m_bRoomPollInFlight = false;

	if (!IsInLobby())
	{
		return;
	}

	// leave on service
	const std::string strRoomID = m_CurrentLobby.room_uuid;
	if (!strRoomID.empty())
	{
		nlohmann::json jsonArgs;
		jsonArgs["p_room"] = strRoomID;

		NGMP_OnlineServicesManager::PostRpc("go_leave_room", jsonArgs,
			[strRoomID](bool bSuccess, int statusCode, nlohmann::json jsonBody)
			{
				// A room that is already gone is not worth an error: leaving after a close, or after
				// being kicked, arrives here too, and by then the row has had its members deleted.
				if (!bSuccess && !gxRpcSays(jsonBody, "room not found"))
				{
					gxLogFailure("Leaving the lobby", statusCode, jsonBody);
				}
			});
	}

	// GeneralsX @feature Android port 01/01/2027 Close the channel with the room, not only our row
	// in it: Realtime remembers the publish permission it checked when this client joined, so an
	// open subscription can still broadcast as a player who left (see WebSocket::LeaveRoomChannel).
	std::shared_ptr<WebSocket> pWS = NGMP_OnlineServicesManager::GetWebSocket();
	if (pWS != nullptr)
	{
		pWS->LeaveRoomChannel();
	}

	// reset local data
	ResetCachedRoomData();
}


LobbyEntry NGMP_OnlineServices_LobbyInterface::GetLobbyFromID(int64_t lobbyID)
{
	// TODO_NGMP: Optimize for lookup
	for (LobbyEntry& lobbyEntry : m_vecLobbies)
	{
		if (lobbyEntry.lobbyID == lobbyID)
		{
			return lobbyEntry;
		}
	}

	return LobbyEntry();
}



// GeneralsX @refactor Android port 01/01/2027 The shape of the answer changed as well as the call:
// CreateLobby used to get {result, lobby_id, turn_username, turn_token} and then a second request
// for the lobby itself, which is why it hand-built a first member row here. go_create_room answers
// with the room state -- the host's row included, since the room is created with the host seated in
// slot 0 and ready -- so this now sends a settings document and reads that state back, and the
// "we always need to get the enc key etc" read that followed is gone with it.
//
// The two fields the old request carried that this one does not are preferred_port (a port the
// dead service used to pin a peer to) and anticheat_id, which was a number identifying the Windows
// anticheat plugin; on this platform the plugin is a stub and reported 0, and the version gate that
// mattered is the crc pair, which goes into the settings document where every client can read it.
void NGMP_OnlineServices_LobbyInterface::CreateLobby(UnicodeString strLobbyName, UnicodeString strInitialMapName, AsciiString strInitialMapPath, bool bIsOfficial, int initialMaxSize, bool bVanillaTeamsOnly, bool bTrackStats, uint32_t startingCash, bool bPassworded, std::string strPassword, bool bAllowObservers)
{
	m_CurrentLobby = LobbyEntry();
	// the creator is the first member: nobody joined before it
	ResetJoinOrder();
	m_bJoinOrderKnown = true;

	// A host is starting a fresh room with a fresh socket view of it.
	m_nReadySent = -1;
	m_bStartObserved = false;
	m_nextRoomPollTime = 0;
	m_bRoomPollInFlight = false;

	// sanitize map path
	// we need to parse out the map name for custom maps... its an absolute path
	// it's safe to just get the file name, dir name and file name MUST be the same. Game enforces this
	const AsciiString sanitizedMapPath = gxMapFileLeaf(strInitialMapPath);

	// UTF-8, as the PC client sends it and every client's game list reads it (see
	// UpdateCurrentLobby_Map for what an 8-bit conversion did to a Russian install).
	nlohmann::json jsonSettings;
	jsonSettings["name"] = to_utf8(strLobbyName.str());
	jsonSettings["map_name"] = to_utf8(strInitialMapName.str());
	jsonSettings["map_path"] = sanitizedMapPath.str();
	jsonSettings["is_map_official"] = bIsOfficial;
	jsonSettings["max_players"] = initialMaxSize;
	jsonSettings["vanilla_teams"] = bVanillaTeamsOnly;
	jsonSettings["track_stats"] = bTrackStats;
	jsonSettings["starting_cash"] = startingCash;
	jsonSettings["allow_observers"] = bAllowObservers;
	jsonSettings["exe_crc"] = TheGlobalData->m_exeCRC;
	jsonSettings["ini_crc"] = TheGlobalData->m_iniCRC;
	jsonSettings["max_cam_height"] = (int)NGMP_OnlineServicesManager::Settings.Camera_GetMaxHeight_WhenLobbyHost();
	jsonSettings["lobby_type"] = (int)ELobbyType::CustomGame;
	jsonSettings["ai_slots"] = nlohmann::json::array();

	// GeneralsX @feature Android port 01/01/2027 The lock lives in the document, and the database
	// reads it out of there for both the lobby list's "passworded" flag and the join check -- so an
	// open lobby carries an empty password rather than no password key at all.
	jsonSettings["password"] = bPassworded ? strPassword : std::string();

	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] CreateLobby request: name='%s' map_name='%s' map_path='%s' max_players=%d exe_crc=%u ini_crc=%u",
		to_utf8(strLobbyName.str()).c_str(), to_utf8(strInitialMapName.str()).c_str(), sanitizedMapPath.str(),
		initialMaxSize, TheGlobalData->m_exeCRC, TheGlobalData->m_iniCRC);

	nlohmann::json jsonArgs;
	jsonArgs["p_settings"] = jsonSettings;

	NGMP_OnlineServicesManager::PostRpc("go_create_room", jsonArgs,
		[this](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
			NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();

			if (pAuthInterface == nullptr || pLobbyInterface == nullptr)
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] CreateLobby callback: required interface is null, aborting");
				return;
			}

			if (!bSuccess)
			{
				gxLogFailure("Creating the lobby", statusCode, jsonBody);
				pLobbyInterface->InvokeCreateLobbyCallback(false);
				return;
			}

			// for safety
			if (TheNGMPGame != nullptr)
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "NGMP_OnlineServices_LobbyInterface::CreateLobby - Safety check - Expected NGMPGame to be null by now, it wasn't so forcefully destroying");
				delete TheNGMPGame;
				TheNGMPGame = nullptr;
			}

			TheNGMPGame = new NGMPGame();

			// set in game, this actually means in lobby... not in game play, and is necessary to start the game
			TheNGMPGame->setInGame();

			// reset before the room state lands
			pLobbyInterface->ResetCachedRoomData();

			if (!pLobbyInterface->ApplyRoomState(jsonBody))
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] The room we created refused to describe itself");
				pLobbyInterface->InvokeCreateLobbyCallback(false);
				return;
			}

			NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Created lobby %lld (code %s)",
				(long long)pLobbyInterface->GetCurrentLobby().lobbyID, pLobbyInterface->GetCurrentLobby().code.c_str());

			// we always need to get the enc key etc
			pLobbyInterface->OnJoinedOrCreatedLobby(true, [=]()
				{
					pLobbyInterface->InvokeCreateLobbyCallback(true);

					// Set our properties
					pLobbyInterface->ApplyLocalUserPropertiesToCurrentNetworkRoom();
				});
		});
}

// GeneralsX @refactor Android port 01/01/2027 What happens the moment a client is in a room, on
// either path. The anticheat session call is gone with the rest of that layer: the plugin this port
// carries is a stub whose only effect was a log line, and there is no server here that could ask it
// a question (see the crc note in JoinLobby for what replaced the version gate).
void NGMP_OnlineServices_LobbyInterface::OnJoinedOrCreatedLobby(bool bAlreadyUpdatedDetails, std::function<void(void)> fnCallback)
{
	// join the network mesh too
#if defined(GENERALS_ONLINE_ENABLE_P2P_TRANSPORT)
	if (m_pLobbyMesh == nullptr)
	{
		m_pLobbyMesh = new NetworkMesh();
	}
#endif

	m_bMarkedGameAsFinished = false;

	// reset timer
	m_timeStartAutoReadyCountdown = -1;

	// GeneralsX @bugfix Android port 01/01/2027 The callback used to run only from inside the
	// "details still need fetching" branch, so a caller that passed bAlreadyUpdatedDetails=true got
	// no answer at all -- which is what the join and create paths below would have done, since both
	// now receive the room state in their own reply. Both branches run it; the read branch runs it
	// when the read comes back, because that is the ordering its callers expect.
	if (!bAlreadyUpdatedDetails)
	{
		UpdateRoomDataCache([fnCallback](bool bSuccess)
			{
				if (fnCallback != nullptr)
				{
					fnCallback();
				}
			});
	}
	else if (fnCallback != nullptr)
	{
		fnCallback();
	}
}
