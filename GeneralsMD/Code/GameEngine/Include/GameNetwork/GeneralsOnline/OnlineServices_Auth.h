#pragma once
#include <functional>
#include <string>
#include <vector>
#include "NGMP_types.h"

class NGMP_OnlineServices_AuthInterface
{
public:

	std::string GetDisplayName()
	{
		return m_strDisplayName;
	}

	std::wstring GetDisplayNameW()
	{
		return from_utf8(m_strDisplayName);
	}

	int64_t GetUserID() const { return m_userID; }

	void GoToDetermineNetworkCaps();

	void BeginLogin();

	// GeneralsX @feature Android port 01/01/2027 The sign-in that replaced the browser flow, without
	// its shell behaviour: keep the session this device stored (renewing it if it needs it) or ask the
	// backend for an anonymous account, and read the profile that goes with it. onDone reports whether
	// there is a usable session and identity; opening a socket and moving the shell is the caller's.
	// BeginLogin is this with the login-screen's own completion on the end.
	void EnsureSession(std::function<void(bool bHaveSession)> onDone);

	// GeneralsX @feature Android port 01/01/2027 Signs in as a new anonymous player. cbOnDone reports
	// the outcome and runs after the profile read, so an identity is complete when it does.
	void AnonymousSignIn(std::function<void(bool bSuccess)> cbOnDone = nullptr);

	// GeneralsX @feature Android port 01/01/2027 go_whoami: this session's int64 user id and display
	// name, which the JWT does not carry. cbOnDone reports only whether the read worked; it does not
	// complete the login (see EnsureSession).
	void FetchOwnProfile(std::function<void(bool bSuccess)> cbOnDone = nullptr);

	void Tick();

	void OnLoginComplete(ELoginResult loginResult, const char* szWSAddr);

	void RegisterForLoginCallback(std::function<void(ELoginResult)> callback)
	{
		m_cb_LoginPendingCallback = callback;
	}

	void DeregisterForLoginCallback()
	{
		m_cb_LoginPendingCallback = nullptr;
	}

	std::string& GetAuthToken() { return m_strToken; }

	bool IsLoggedIn() const
	{
		return m_userID != -1 && !m_strToken.empty();
	}

	// GeneralsX @refactor Android port 01/01/2027 SetExternalSession() is gone. It existed because the
	// launcher used to run the sign-in and hand the token over in its session file; the engine can
	// establish the same session itself now (EnsureSession), and a token it did not mint still has to
	// be accepted by the backend before anything trusts it -- which is what that function skipped.
	// The launcher's file is still read, for the refresh token in it.

	// GeneralsX @bugfix Android port 03/10/2026 Session renewal, after upstream's RefreshToken() (see
	// GeneralsOnline_AndroidGlue.h for why the refresh token comes from the session marker file).
	// Renews when the session token is five minutes from its expiry; a failed renewal is retried
	// every 30 s while the token still lives, and the online session is torn down -- with a message --
	// once it cannot be renewed. onDone, if given, runs once with the outcome.
	// GeneralsX @feature Android port 01/01/2027 bFatalOnFailure=false is for a renewal that is part
	// of signing in rather than keeping a game alive: the caller has somewhere to go if the token is
	// dead (a new anonymous account), so a refusal must not be reported as a lost session.
	void RefreshToken(std::function<void(bool bRenewed)> onDone = nullptr, bool bFatalOnFailure = true);

	// Whether the session token expires within the next secondsAhead seconds (or cannot be read).
	bool SessionTokenExpiresWithin(int secondsAhead) const;

	// GeneralsX @feature Android port 01/01/2027 Renames the player: one write to their
	// own profile row (go_set_display_name, which truncates to what the column holds),
	// after which every lobby read shows the new name. cbOnDone, if given, runs once
	// with the outcome.
	void SetDisplayName(UnicodeString& strNewName, std::function<void(bool bSuccess)> cbOnDone = nullptr);

	void LogoutOfMyAccount();

private:
	// GeneralsX @feature Android port 01/01/2027 The refresh token lives in two places -- the Android
	// launcher's session file and this engine's own credentials file -- and either can be the one that
	// is current, so both are asked, the marker first. RefreshToken reads them the same way, which is
	// what lets a session survive the launcher writing its file after ours.
	bool ReadStoredRefreshToken(std::string& outRefreshToken);
	std::vector<std::string> StoredRefreshTokens();

	// One renewal attempt with candidates.front(); a refused token retries with the rest.
	void RefreshTokenWith(std::vector<std::string> vecCandidates, std::function<void(bool bRenewed)> onDone);

	void SaveCredentials(const char* szRefreshToken);
	bool GetCredentials(std::string& strRefreshToken);

	std::string GetCredentialsFilePath();

private:
	std::string m_strToken = std::string();
	int64_t m_userID = -1;
	std::string m_strDisplayName = "NO_USER";

	std::function<void(ELoginResult)> m_cb_LoginPendingCallback = nullptr;

	// GeneralsX @bugfix Android port 03/10/2026 Session renewal state (RefreshToken()).
	void ScheduleTokenRefresh();
	void OnRefreshTokenFailed(const char* szReason, const std::string& strBody, bool bFinal);
	static int64_t TokenExpirySeconds(const std::string& strToken);

	int64_t m_nextTokenRefreshTime = -1;   // ms since the epoch; -1 = nothing scheduled
	int64_t m_nextRefreshRetryTime = -1;
	int m_currentRefreshAttempt = 0;
	bool m_bRefreshInFlight = false;
	bool m_bFailureIsFatal = true;         // set per call by RefreshToken, read by OnRefreshTokenFailed
	bool m_bSignInInFlight = false;        // one anonymous sign-in at a time, see AnonymousSignIn
	const int m_secondsBeforeExpiryToRefresh = 5 * 60;
	const int m_secondsUntilRefreshRetry = 30;
};
