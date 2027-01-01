#include "GameNetwork/GeneralsOnline/NGMP_interfaces.h"
#include "GameClient/GameText.h"

#include "GameNetwork/GeneralsOnline/HTTP/HTTPManager.h"
#include "GameNetwork/GeneralsOnline/HTTP/HTTPRequest.h"
#include "GameNetwork/GeneralsOnline/PluginInterfaces.h"
#include "GameNetwork/GeneralsOnline/GeneralsOnline_AndroidGlue.h"
#include "GameNetwork/GeneralsOnline/json.hpp"
#include <algorithm>
#include <chrono>
#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#include <wincred.h>
#pragma comment(lib, "Crypt32.lib")
#endif
#include "GameNetwork/GameSpyOverlay.h"

#if defined(USE_TEST_ENV)
#define CREDENTIALS_FILENAME "credentials_env_test.json"
#elif !defined(DEBUG) || defined(USE_DEBUG_ON_LIVE_SERVER)
#define CREDENTIALS_FILENAME "credentials.json"
#endif

#include <curl/curl.h>
#include "GameClient/ClientInstance.h"

// GeneralsX @refactor Android port 01/01/2027 The message of the day came from the service, and
// this backend has nowhere to keep one, so the GET is gone. What the function actually did for the
// login flow is the second half of its old body: decide whether the session counts as signed in --
// which needs the realtime socket to be up, since the lobby channel is joined over it -- and hand
// the answer to whoever is waiting on it. Running it from here rather than from a request callback
// means one fewer way for the login screen to sit waiting on something that will not answer.
void NGMP_OnlineServices_AuthInterface::GoToDetermineNetworkCaps()
{
	ELoginResult loginResult = ELoginResult::Success;

	std::shared_ptr<WebSocket> pWS = NGMP_OnlineServicesManager::GetWebSocket();
	if (pWS == nullptr || !pWS->IsConnected())
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] The realtime channel is not up, the login did not complete");
		loginResult = ELoginResult::Failed;
	}

	ClearGSMessageBoxes();

	if (m_cb_LoginPendingCallback != nullptr)
	{
		m_cb_LoginPendingCallback(loginResult);
	}
}

// GeneralsX @feature Android port 01/01/2027 Where a refresh token can be found, in the order the
// two writers keep it. The Android launcher's session file comes first because it is the one that
// rotates: the launcher renews on its own at launch, which leaves the engine's credentials file
// holding a token Supabase has already spent, and that renewal is refused -- refresh tokens are
// single use.
bool NGMP_OnlineServices_AuthInterface::ReadStoredRefreshToken(std::string& outRefreshToken)
{
	outRefreshToken.clear();

	if (GeneralsOnline_ReadStoredRefreshToken(outRefreshToken) && !outRefreshToken.empty())
	{
		return true;
	}

	return GetCredentials(outRefreshToken);
}

// GeneralsX @feature Android port 01/01/2027 Brings the device to a session the backend recognises
// and an identity the lobby can use, then reports it. This is the whole sign-in: a stored session is
// kept (renewed if it needs it), a device with none is given an anonymous account. Nothing here
// touches the shell or the socket, so both the login screen (BeginLogin) and the Android start path
// (TryStartGeneralsOnline) can run it and do their own thing with the answer.
void NGMP_OnlineServices_AuthInterface::EnsureSession(std::function<void(bool bHaveSession)> onDone)
{
	std::string strRefreshToken;
	if (!ReadStoredRefreshToken(strRefreshToken))
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] No session stored on this device, signing in as an anonymous player");
		AnonymousSignIn(onDone);
		return;
	}

	// A token that is not near its expiry is used as it stands. Renewal is how a session is kept, not
	// how one is proved, and a renewal that cannot reach the backend would otherwise cost the player
	// their identity -- which, for an anonymous account, is gone for good.
	if (!SessionTokenExpiresWithin(m_secondsBeforeExpiryToRefresh))
	{
		FetchOwnProfile(onDone);
		return;
	}

	// bFatalOnFailure=false: this renewal is an attempt to keep an identity, not a live session being
	// kept alive, so a refusal must not be reported as a lost session. See OnRefreshTokenFailed.
	RefreshToken([this, onDone](bool bRenewed)
		{
			// Only a session that is actually dead is replaced. If the token still has time on it, the
			// renewal failed for a reason the network can recover from, and the identity behind that
			// token is worth more than a fresh anonymous one.
			if (!bRenewed && SessionTokenExpiresWithin(0))
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] The stored session could not be renewed, signing in as an anonymous player");
				AnonymousSignIn(onDone);
				return;
			}

			FetchOwnProfile(onDone);
		}, false);
}

// GeneralsX @refactor Android port 01/01/2027 Sign-in, which used to need a browser. The old flow
// made up a code, opened playgenerals.online/login and asked CheckLogin once a second until a human
// typed that code in the page; this backend has no website to type into. BeginLogin keeps its shape
// -- no answer until the session is settled -- and completes the login with it.
void NGMP_OnlineServices_AuthInterface::BeginLogin()
{
	EnsureSession([this](bool bHaveSession)
		{
			OnLoginComplete(bHaveSession ? ELoginResult::Success : ELoginResult::Failed, "");
		});
}

// GeneralsX @feature Android port 01/01/2027 POST /auth/v1/signup with the publishable key and no
// identity at all, and Supabase creates an anonymous auth user, answering with the same session
// shape a real sign-in returns. The trigger on auth.users (go_on_auth_user_created) gives the new
// uid its profile row and its int64 user id in the same transaction, so the reply is enough to reach
// the lobby. There is nothing to remember and nothing to leak: the refresh token IS the account,
// which is why it is written to both stores below before anything else can need it.
void NGMP_OnlineServices_AuthInterface::AnonymousSignIn(std::function<void(bool bSuccess)> cbOnDone)
{
	if (m_bSignInInFlight)
	{
		if (cbOnDone != nullptr)
		{
			cbOnDone(false);
		}

		return;
	}

	m_bSignInInFlight = true;
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Asking the backend for an anonymous account");

	const std::string strURI = NGMP_OnlineServicesManager::GetProjectURL("auth/v1/signup");
	std::map<std::string, std::string> mapHeaders;
	mapHeaders["apikey"] = NGMP_OnlineServicesManager::GetSupabaseAnonKey();
	mapHeaders["Content-Type"] = "application/json";

	nlohmann::json jsonRequest;
	jsonRequest["data"] = nlohmann::json::object();
	const std::string strPostData = jsonRequest.dump();

	NGMP_OnlineServicesManager::GetInstance()->GetHTTPManager()->SendPOSTRequest(strURI.c_str(), EIPProtocolVersion::DONT_CARE, mapHeaders, strPostData.c_str(),
		[this, cbOnDone](bool bSuccess, int statusCode, std::string strBody, HTTPRequest* pReq)
		{
			m_bSignInInFlight = false;

			if (!bSuccess || statusCode < 200 || statusCode >= 300)
			{
				// A 422 with "Anonymous sign-ins are disabled" is the usual one: the switch lives in
				// the project's Auth providers, not in this client.
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Anonymous sign-in refused (HTTP %d): %s",
					statusCode, strBody.substr(0, 256).c_str());

				if (cbOnDone != nullptr)
				{
					cbOnDone(false);
				}

				return;
			}

			nlohmann::json j = nlohmann::json::parse(strBody, nullptr, false);
			const std::string strSession = (!j.is_discarded() && j.contains("access_token") && j["access_token"].is_string())
				? j["access_token"].get<std::string>() : std::string();
			const std::string strRefresh = (!j.is_discarded() && j.contains("refresh_token") && j["refresh_token"].is_string())
				? j["refresh_token"].get<std::string>() : std::string();

			if (strSession.empty() || strRefresh.empty())
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] The anonymous sign-in reply carried no session to keep");

				if (cbOnDone != nullptr)
				{
					cbOnDone(false);
				}

				return;
			}

			m_strToken = strSession;
			SaveCredentials(strRefresh.c_str());
			GeneralsOnline_StoreRenewedSession(strSession, strRefresh);
			ScheduleTokenRefresh();
			NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Signed in as an anonymous player");

			FetchOwnProfile(cbOnDone);
		}, nullptr, -1, true /* no session exists yet, so the publishable key is the only credential */);
}

// GeneralsX @feature Android port 01/01/2027 The session token does not say who the player is: its
// subject claim is the auth uid, while every room in this backend is keyed by the bigint the profile
// row was handed. go_whoami reads that id back for the caller's own uid, with the display name the
// lobby lists show. cbOnDone says only whether the read worked -- finishing the login is the
// caller's business (EnsureSession), because the Android path already has a socket to open too.
void NGMP_OnlineServices_AuthInterface::FetchOwnProfile(std::function<void(bool bSuccess)> cbOnDone)
{
	NGMP_OnlineServicesManager::PostRpc("go_whoami", nlohmann::json::object(),
		[this, cbOnDone](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			if (!bSuccess || !jsonBody.is_object() || !jsonBody.contains("user_id") || !jsonBody["user_id"].is_number())
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] The backend has no profile for this session (HTTP %d)", statusCode);

				if (cbOnDone != nullptr)
				{
					cbOnDone(false);
				}

				return;
			}

			m_userID = jsonBody["user_id"].get<int64_t>();
			if (jsonBody.contains("display_name") && jsonBody["display_name"].is_string())
			{
				m_strDisplayName = jsonBody["display_name"].get<std::string>();
			}

			NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Playing as '%s' (id %lld)", m_strDisplayName.c_str(), (long long)m_userID);

			// GeneralsX @feature Android port 01/01/2027 An anonymous account starts with no name:
			// the profile row is provisioned empty because there is no email or persona to take one
			// from. A blank cell in the roster is unreadable for everyone else -- they see the stored
			// column, not this client's copy -- so a nameless player claims one built from the same
			// id the room is keyed by, once. Nothing waits for it: it is a write to the player's own
			// row, and the rename RPC keeps the local copy current when it lands.
			if (m_strDisplayName.find_first_not_of(" \t\r\n") == std::string::npos)
			{
				char szGeneratedName[32];
				snprintf(szGeneratedName, sizeof(szGeneratedName), "Player%04lld",
					(long long)(m_userID % 10000));
				UnicodeString strGeneratedName = UnicodeString(from_utf8(szGeneratedName).c_str());
				SetDisplayName(strGeneratedName, nullptr);
			}

			if (cbOnDone != nullptr)
			{
				cbOnDone(true);
			}
		});
}

// GeneralsX @bugfix Android port 03/10/2026 Session renewal -- see OnlineServices_Auth.h and
// GeneralsOnline_AndroidGlue.h. Adapted from upstream's RefreshToken()/OnRefreshTokenFailed(): the
// schedule follows the token's own expiry rather than a fixed ten minutes after creation, because
// here the session can come from the launcher minutes (or, after a failed launch-time refresh, much
// longer) before the engine sees it.
static int64_t NowMs()
{
	return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

static bool Base64UrlDecode(const std::string& in, std::string& out)
{
	out.clear();
	int val = 0;
	int bits = -8;
	for (char c : in)
	{
		int d;
		if (c >= 'A' && c <= 'Z') d = c - 'A';
		else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
		else if (c >= '0' && c <= '9') d = c - '0' + 52;
		else if (c == '-' || c == '+') d = 62;
		else if (c == '_' || c == '/') d = 63;
		else if (c == '=') break;
		else return false;
		val = (val << 6) | d;
		bits += 6;
		if (bits >= 0)
		{
			out.push_back(static_cast<char>((val >> bits) & 0xFF));
			bits -= 8;
		}
	}
	return true;
}

int64_t NGMP_OnlineServices_AuthInterface::TokenExpirySeconds(const std::string& strToken)
{
	size_t first = strToken.find('.');
	size_t second = first == std::string::npos ? std::string::npos : strToken.find('.', first + 1);
	if (second == std::string::npos)
	{
		return -1;
	}
	std::string payload;
	if (!Base64UrlDecode(strToken.substr(first + 1, second - first - 1), payload))
	{
		return -1;
	}
	nlohmann::json j = nlohmann::json::parse(payload, nullptr, false);
	if (j.is_discarded() || !j.contains("exp") || !j["exp"].is_number())
	{
		return -1;
	}
	return j["exp"].get<int64_t>();
}

bool NGMP_OnlineServices_AuthInterface::SessionTokenExpiresWithin(int secondsAhead) const
{
	int64_t exp = TokenExpirySeconds(m_strToken);
	return exp < 0 || exp * 1000 <= NowMs() + static_cast<int64_t>(secondsAhead) * 1000;
}

void NGMP_OnlineServices_AuthInterface::ScheduleTokenRefresh()
{
	int64_t exp = TokenExpirySeconds(m_strToken);
	int64_t now = NowMs();
	// A token whose expiry cannot be read is renewed on upstream's ten-minute schedule.
	int64_t at = exp > 0 ? (exp - m_secondsBeforeExpiryToRefresh) * 1000 : now + 10 * 60 * 1000;
	m_nextTokenRefreshTime = at > now ? at : now;
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Session token expires in %llds, renewal in %llds",
		exp > 0 ? (long long)(exp - now / 1000) : -1LL, (long long)((m_nextTokenRefreshTime - now) / 1000));
}

void NGMP_OnlineServices_AuthInterface::OnRefreshTokenFailed(const char* szReason, const std::string& strBody, bool bFinal)
{
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Token renewal attempt %d failed (%s): %s",
		m_currentRefreshAttempt, szReason, strBody.substr(0, 256).c_str());

	// The session token stays usable until its expiry, so keep trying until then; a renewal that
	// fails once the token is gone (and has had a retry) ends the online session.
	bool bTokenAlive = !SessionTokenExpiresWithin(0);
	if (!bFinal && (bTokenAlive || m_currentRefreshAttempt < 2))
	{
		m_nextRefreshRetryTime = NowMs() + m_secondsUntilRefreshRetry * 1000;
		return;
	}

	// A renewal asked for by the sign-in path is one attempt at keeping an identity, not a live
	// session losing its breath: the caller decides what to do instead of the session being torn
	// down here. See BeginLogin.
	if (!m_bFailureIsFatal)
	{
		m_nextRefreshRetryTime = -1;
		m_nextTokenRefreshTime = -1;
		m_currentRefreshAttempt = 0;
		return;
	}

	NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Session could not be renewed, ending the online session");
	m_nextRefreshRetryTime = -1;
	m_nextTokenRefreshTime = -1;
	m_currentRefreshAttempt = 0;
	NGMP_OnlineServicesManager::GetInstance()->SetPendingFullTeardown(EGOTearDownReason::AUTH_FAILED);
}

// GeneralsX @feature Android port 01/01/2027 Every refresh token this device has, most recent store
// first. A renewal spends the token it sends, so the store that rotated is the only one that still
// works and the other is refuse; trying them in order is what keeps a player who signed in on this
// device, rather than handing them a new anonymous identity because the launcher wrote its file last.
std::vector<std::string> NGMP_OnlineServices_AuthInterface::StoredRefreshTokens()
{
	std::vector<std::string> vecCandidates;

	std::string strToken;
	if (GeneralsOnline_ReadStoredRefreshToken(strToken) && !strToken.empty())
	{
		vecCandidates.push_back(strToken);
	}

	strToken.clear();
	if (GetCredentials(strToken) && !strToken.empty()
		&& std::find(vecCandidates.begin(), vecCandidates.end(), strToken) == vecCandidates.end())
	{
		vecCandidates.push_back(strToken);
	}

	return vecCandidates;
}

void NGMP_OnlineServices_AuthInterface::RefreshToken(std::function<void(bool bRenewed)> onDone, bool bFatalOnFailure)
{
	m_bFailureIsFatal = bFatalOnFailure;

	if (m_bRefreshInFlight)
	{
		if (onDone) onDone(false);
		return;
	}

	// Read every time: the launcher may have rotated it since the last renewal.
	std::vector<std::string> vecCandidates = StoredRefreshTokens();
	if (vecCandidates.empty())
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] No refresh token stored, the session cannot be renewed");
		m_nextTokenRefreshTime = -1;
		m_nextRefreshRetryTime = -1;
		if (onDone) onDone(false);
		return;
	}

	RefreshTokenWith(vecCandidates, onDone);
}

// One renewal attempt with the first candidate token, falling through to the next store when the
// backend says it is spent. Called by RefreshToken above and by itself.
void NGMP_OnlineServices_AuthInterface::RefreshTokenWith(std::vector<std::string> vecCandidates, std::function<void(bool bRenewed)> onDone)
{
	const size_t nStores = vecCandidates.size();
	const std::string strRefreshToken = vecCandidates.front();
	vecCandidates.erase(vecCandidates.begin());

	++m_currentRefreshAttempt;
	m_nextRefreshRetryTime = -1;
	m_nextTokenRefreshTime = -1;
	m_bRefreshInFlight = true;
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Renewing the session token (attempt %d, stored session %zu of %zu)",
		m_currentRefreshAttempt, nStores - vecCandidates.size(), nStores);

	// GeneralsX @refactor Android port 01/01/2027 Supabase's own token endpoint
	// replaces the service's: POST auth/v1/token?grant_type=refresh_token with the
	// token in the body. The apikey authorises the call rather than the session it is
	// replacing -- that session may well be expired already -- so no bearer token goes
	// out here, and Go rotates the refresh token on every success, which is why the
	// pair is written back to the session file together below.
	std::string strURI = NGMP_OnlineServicesManager::GetProjectURL("auth/v1/token?grant_type=refresh_token");
	std::map<std::string, std::string> mapHeaders;
	mapHeaders["apikey"] = NGMP_OnlineServicesManager::GetSupabaseAnonKey();
	mapHeaders["Content-Type"] = "application/json";

	nlohmann::json jsonRequest;
	jsonRequest["refresh_token"] = strRefreshToken;
	std::string strPostData = jsonRequest.dump();

	NGMP_OnlineServicesManager::GetInstance()->GetHTTPManager()->SendPOSTRequest(strURI.c_str(), EIPProtocolVersion::DONT_CARE, mapHeaders, strPostData.c_str(),
		[=](bool bSuccess, int statusCode, std::string strBody, HTTPRequest* pReq)
		{
			m_bRefreshInFlight = false;

			// A refused token is not a hiccup: it was rotated somewhere else, or the account is gone.
			// Sending the same string again cannot work, so this is the one failure that moves on --
			// to the other store this device has, and only then ends the session.
			if (statusCode == 400 || statusCode == 401)
			{
				if (!vecCandidates.empty())
				{
					NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] That refresh token was refused, trying the other session stored on this device");
					RefreshTokenWith(vecCandidates, onDone);
					return;
				}

				OnRefreshTokenFailed("refresh token refused", strBody, true);
				if (onDone) onDone(false);
				return;
			}
			if (!bSuccess || statusCode < 200 || statusCode >= 300)
			{
				char reason[64];
				snprintf(reason, sizeof(reason), "HTTP %d", statusCode);
				OnRefreshTokenFailed(reason, strBody, false);
				if (onDone) onDone(false);
				return;
			}

			nlohmann::json j = nlohmann::json::parse(strBody, nullptr, false);
			std::string strSession = (!j.is_discarded() && j.contains("access_token") && j["access_token"].is_string())
				? j["access_token"].get<std::string>() : std::string();
			std::string strRefresh = (!j.is_discarded() && j.contains("refresh_token") && j["refresh_token"].is_string())
				? j["refresh_token"].get<std::string>() : std::string();
			if (strSession.empty())
			{
				OnRefreshTokenFailed("no access_token in the response", strBody, false);
				if (onDone) onDone(false);
				return;
			}

			m_strToken = strSession;
			m_currentRefreshAttempt = 0;
			// The old refresh token is single use now: the new one must be on disk before anything
			// else can need it, or the next renewal -- ours or the launcher's -- is refused. Both
			// stores are written, because either can be the one read back: the marker keeps the
			// launcher's copy current, and the credentials file is all a build without a launcher
			// sign-in screen has.
			const std::string strKeepRefresh = strRefresh.empty() ? strRefreshToken : strRefresh;
			SaveCredentials(strKeepRefresh.c_str());
			if (!GeneralsOnline_StoreRenewedSession(strSession, strKeepRefresh))
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Session renewed, but writing it to the session file failed");
			}
			NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Session renewed");
			ScheduleTokenRefresh();
			if (onDone) onDone(true);
		}, nullptr, -1, true /* the refresh token authenticates this request, not the session token */);
}

void NGMP_OnlineServices_AuthInterface::Tick()
{
	if (IsLoggedIn() && !m_bRefreshInFlight)
	{
		int64_t now = NowMs();
		if (m_nextRefreshRetryTime != -1 ? now >= m_nextRefreshRetryTime
			: (m_nextTokenRefreshTime != -1 && now >= m_nextTokenRefreshTime))
		{
			RefreshToken();
		}
	}

// GeneralsX @refactor Android port 01/01/2027 The other half of this tick was the device-code
// poll: once BeginLogin had handed a code to a browser it asked the service about it every second
// until a human typed the code in. There is no such page any more and BeginLogin answers in one
// request, so nothing here has to wait for anything -- keeping a live session renewed is all
// Tick does.
}

void NGMP_OnlineServices_AuthInterface::OnLoginComplete(ELoginResult loginResult, const char* szWSAddr)
{
	if (loginResult == ELoginResult::Success)
	{
		// GeneralsX @refactor Android port 01/01/2027 AnticheatPlugInterface::Authenticate()
		// is gone with the rest of the anti-cheat channel: it told the service that a
		// signed-in player had loaded the plugin, and there is neither the plugin nor a
		// service to report to. The client-side integrity checks (exe/ini CRC) are
		// untouched and still run in LobbyInterface.

		NGMP_OnlineServicesManager::GetInstance()->OnLogin(loginResult, szWSAddr, [=]() // wait for WS to connect
			{
                // move on to network capabilities section
                ClearGSMessageBoxes();
                GoToDetermineNetworkCaps();
			});
	}
	else
	{
		if (m_cb_LoginPendingCallback != nullptr)
		{
			m_cb_LoginPendingCallback(loginResult);
		}

		TheShell->pop();
	}
}

void NGMP_OnlineServices_AuthInterface::LogoutOfMyAccount()
{
	// GeneralsX @refactor Android port 01/01/2027 The old call deleted the account row
	// on the service. There is nothing to delete here that a player should want: the
	// identity is an anonymous auth uid with a profile row, and removing it while a
	// room still refers to it would leave the roster with a hole. Signing out is
	// therefore local -- forget the session on this device, which is what the button
	// has always looked like it does, and the next launch signs in as somebody new.
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Signing out of the online session on this device");

	m_strToken.clear();
	m_userID = -1;
	m_strDisplayName = "NO_USER";
	m_nextTokenRefreshTime = -1;
	m_nextRefreshRetryTime = -1;
	m_currentRefreshAttempt = 0;
	m_bRefreshInFlight = false;

	// delete local credentials cache
	std::string strCredentialsCachePath = GetCredentialsFilePath();

	if (std::filesystem::exists(strCredentialsCachePath))
	{
		std::filesystem::remove(strCredentialsCachePath);
	}

	// GeneralsX @feature Android port 01/01/2027 That file is not the only copy. The session marker
	// -- and, on a device with an older launcher, its preferences too -- hold the same refresh token,
	// and Renewal reads those first, so clearing only the engine's own left the next launch signing
	// the player straight back in as the identity they just logged out of.
	if (!GeneralsOnline_ClearStoredSession())
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] The stored session file could not be rewritten, this device may sign back in as the same player");
	}
}

void NGMP_OnlineServices_AuthInterface::SetDisplayName(UnicodeString& strNewName, std::function<void(bool bSuccess)> cbOnDone)
{
	// GeneralsX @feature Android port 01/01/2027 A name is a column on the player's own
	// profile row, not a session property the service remembered: go_set_display_name
	// writes it and every lobby's next read carries it to the other members, so there
	// is no rename message to broadcast. Applied locally on success because the roster
	// shows the stored string, which the RPC truncates -- keeping the client's copy
	// identical avoids displaying a name the room never sees.
	std::string strNewNameUTF8 = to_utf8(strNewName.str());
	if (strNewNameUTF8.empty())
	{
		if (cbOnDone != nullptr)
		{
			cbOnDone(false);
		}
		return;
	}

	nlohmann::json jsonArgs;
	jsonArgs["p_name"] = strNewNameUTF8;

	NGMP_OnlineServicesManager::PostRpc("go_set_display_name", jsonArgs,
		[this, strNewNameUTF8, cbOnDone](bool bSuccess, int statusCode, nlohmann::json jsonBody)
		{
			std::string strStored = strNewNameUTF8;
			if (bSuccess && jsonBody.is_string())
			{
				strStored = jsonBody.get<std::string>();
			}

			if (!bSuccess)
			{
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Changing the display name failed (HTTP %d): %s",
					statusCode, jsonBody.dump().substr(0, 256).c_str());
			}
			else
			{
				m_strDisplayName = strStored;
				NetworkLog(ELogVerbosity::LOG_RELEASE, "[AUTH] Display name is now %s", strStored.c_str());
			}

			if (cbOnDone != nullptr)
			{
				cbOnDone(bSuccess);
			}
		});
}

void NGMP_OnlineServices_AuthInterface::SaveCredentials(const char* szRefreshToken)
{
	// store in data dir
	nlohmann::json root = { {"refresh_token", szRefreshToken} };

	std::string strData = root.dump(1);

	FILE* file = fopen(GetCredentialsFilePath().c_str(), "wb");
	if (file)
	{
#if defined(GENERALS_ONLINE_ENCRYPT_CREDENTIALS)
		DATA_BLOB inputBlob;
		DATA_BLOB outputBlob;

		inputBlob.pbData = (BYTE*)strData.c_str();
		inputBlob.cbData = static_cast<DWORD>(strData.size());

		if (CryptProtectData(&inputBlob, L"GO Credentials", nullptr, nullptr, nullptr, 0, &outputBlob))
		{
			fwrite(outputBlob.pbData, 1, outputBlob.cbData, file);
		}
		else
		{
			// TODO_JWT: Handle failure case
		}
#else
		fwrite(strData.data(), 1, strData.size(), file);
#endif

		fclose(file);
	}
}

bool NGMP_OnlineServices_AuthInterface::GetCredentials(std::string& strRefreshToken)
{
#if defined(_DEBUG) && !defined(USE_TEST_ENV) && !defined(USE_DEBUG_ON_LIVE_SERVER)
	return false;
#endif
	std::vector<uint8_t> vecBytes;
	FILE* file = fopen(GetCredentialsFilePath().c_str(), "rb");
	if (file)
	{
		fseek(file, 0, SEEK_END);
		long fileSize = ftell(file);
		fseek(file, 0, SEEK_SET);
		if (fileSize > 0)
		{
			vecBytes.resize(fileSize);
			fread(vecBytes.data(), 1, fileSize, file);
		}
		fclose(file);
	}


	if (!vecBytes.empty())
	{
		// needs decrypt first
#if defined(GENERALS_ONLINE_ENCRYPT_CREDENTIALS)
		DATA_BLOB encryptedBlob;
		encryptedBlob.pbData = const_cast<BYTE*>(vecBytes.data());
		encryptedBlob.cbData = static_cast<DWORD>(vecBytes.size());
		std::string strJSON;

		DATA_BLOB decryptedBlob = { 0 };
		if (CryptUnprotectData(&encryptedBlob, nullptr, nullptr, nullptr, nullptr, 0, &decryptedBlob))
		{
			strJSON = std::string((char*)decryptedBlob.pbData, decryptedBlob.cbData);
			LocalFree(decryptedBlob.pbData); // Free memory allocated by CryptUnprotectData
		}
		else
		{
			// TODO_JWT: Handle failure
		}
#else
		std::string strJSON = std::string((char*)vecBytes.data(), vecBytes.size());
#endif

		
		nlohmann::json jsonCredentials = nullptr;

		try
		{
			jsonCredentials = nlohmann::json::parse(strJSON);

			if (jsonCredentials != nullptr)
			{
				if (jsonCredentials.contains("refresh_token"))
				{
					strRefreshToken = jsonCredentials["refresh_token"];

					if (strRefreshToken.empty())
					{
						return false;
					}

					return true;
				}
			}

		}
		catch (...)
		{
			return false;
		}
	}

	return false;
}

std::string NGMP_OnlineServices_AuthInterface::GetCredentialsFilePath()
{
	// debug supports multi inst, so needs seperate tokens
#if defined(_DEBUG) && !defined(USE_TEST_ENV) && !defined(USE_DEBUG_ON_LIVE_SERVER)
	std::string strCredsPath = std::format("{}/GeneralsOnlineData/credentials_dev_env_{}.json", TheGlobalData->getPath_UserData().str(), rts::ClientInstance::getInstanceIndex());
#else
	std::string strCredsPath = std::format("{}/GeneralsOnlineData/{}", TheGlobalData->getPath_UserData().str(), CREDENTIALS_FILENAME);
#endif
	return strCredsPath;
}
