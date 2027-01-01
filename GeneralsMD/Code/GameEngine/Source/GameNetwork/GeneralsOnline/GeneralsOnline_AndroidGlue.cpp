// GeneralsX @feature Android port 11/07/2026 This file is NOT ported from
// upstream -- it's our own glue reading the Android launcher's session
// marker file and kicking off GeneralsOnline login. TheNGMPGame and
// OnKickedFromLobby() used to be stubbed here (upstream defines them in
// WOLGameSetupMenu.cpp, which this port originally skipped); now that the
// real WOLGameSetupMenu.cpp/WOLWelcomeMenu.cpp/etc. are ported too, those
// stubs were deleted to avoid duplicate-symbol link errors.
// GeneralsX @refactor Android port 01/01/2027 What this file reads of the launcher has narrowed to
// the session stores: the marker's refresh token (and the shared_prefs one older launchers wrote),
// which is all a returning player is. The sign-in itself is the engine's now -- see EnsureSession.

#include "GameNetwork/GeneralsOnline/NGMP_interfaces.h"
#include "GameClient/GameText.h"
#include "GameNetwork/GeneralsOnline/GeneralsOnline_AndroidGlue.h"
#include "GameNetwork/GeneralsOnline/OnlineServices_Auth.h"
#include "GameNetwork/GameSpyOverlay.h"
#include "GameClient/Shell.h"
#include "Common/GameEngine.h"
#include <string>

#if defined(__ANDROID__)
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstring>
#endif

#if defined(__ANDROID__)
namespace
{
	struct AndroidSession
	{
		std::string sessionToken;
		std::string refreshToken;
	};

	// Mirrors SDL3Main.cpp's gamedata_path.txt reader: the Android launcher
	// (GeneralsOnlineActivity.java) writes this plain "key=value" marker file
	// straight into getFilesDir() -- the same directory
	// SDL_GetAndroidInternalStoragePath() resolves to -- there is no JNI
	// plumbing involved on either side, just a shared filesystem convention.
	bool ReadAndroidSession(AndroidSession& outSession)
	{
		const char* internalPath = SDL_GetAndroidInternalStoragePath();
		if (internalPath == nullptr)
		{
			fprintf(stderr, "DEBUG-ONLINE: ReadAndroidSession bail -- SDL_GetAndroidInternalStoragePath() returned null\n");
			fflush(stderr);
			return false;
		}

		char markerPath[1024];
		snprintf(markerPath, sizeof(markerPath), "%s/generalsonline_session.txt", internalPath);
		FILE* f = fopen(markerPath, "r");
		if (f == nullptr)
		{
			fprintf(stderr, "DEBUG-ONLINE: ReadAndroidSession bail -- could not open '%s' (not signed in yet?)\n", markerPath);
			fflush(stderr);
			return false;
		}

		char line[2048];
		while (fgets(line, sizeof(line), f) != nullptr)
		{
			size_t len = strlen(line);
			while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
			{
				line[--len] = '\0';
			}

			char* eq = strchr(line, '=');
			if (eq == nullptr)
			{
				continue;
			}
			*eq = '\0';
			const char* key = line;
			const char* value = eq + 1;

			if (strcmp(key, "session_token") == 0) outSession.sessionToken = value;
			else if (strcmp(key, "refresh_token") == 0) outSession.refreshToken = value;
		}
		fclose(f);

		// GeneralsX @refactor Android port 01/01/2027 Only the session token is required now. The
		// socket address used to have to be in the file because the service named its own endpoint
		// per login; the realtime URL is derived from the project, so a launcher that never wrote a
		// ws_uri line signs in exactly the same as one that did.
		bool bValid = !outSession.sessionToken.empty();
		fprintf(stderr, "DEBUG-ONLINE: ReadAndroidSession parsed '%s' -- hasToken=%d valid=%d\n",
			markerPath, !outSession.sessionToken.empty(), (int)bValid);
		fflush(stderr);
		return bValid;
	}
}
#endif // __ANDROID__
#if defined(__ANDROID__)
namespace
{
	std::string MarkerPath()
	{
		const char* internalPath = SDL_GetAndroidInternalStoragePath();
		return internalPath != nullptr ? std::string(internalPath) + "/generalsonline_session.txt" : std::string();
	}

	// Launchers up to 1.3.0 keep the refresh token only in their SharedPreferences, an XML file in
	// this same app's data directory (files/../shared_prefs). A JWT is [A-Za-z0-9._-] only, so it
	// needs no XML unescaping.
	bool ReadRefreshTokenFromLauncherPrefs(std::string& out)
	{
		const char* internalPath = SDL_GetAndroidInternalStoragePath();
		if (internalPath == nullptr)
		{
			return false;
		}
		std::string path = std::string(internalPath) + "/../shared_prefs/generalsonline_session.xml";
		FILE* f = fopen(path.c_str(), "r");
		if (f == nullptr)
		{
			return false;
		}
		std::string xml;
		char buf[4096];
		size_t n;
		while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		{
			xml.append(buf, n);
		}
		fclose(f);
		const std::string key = "<string name=\"refresh_token\">";
		size_t start = xml.find(key);
		if (start == std::string::npos)
		{
			return false;
		}
		start += key.size();
		size_t end = xml.find("</string>", start);
		if (end == std::string::npos || end == start)
		{
			return false;
		}
		out = xml.substr(start, end - start);
		return true;
	}
}
#endif

bool GeneralsOnline_ReadStoredRefreshToken(std::string& outRefreshToken)
{
	outRefreshToken.clear();
#if defined(__ANDROID__)
	AndroidSession session;
	ReadAndroidSession(session);
	if (!session.refreshToken.empty())
	{
		outRefreshToken = session.refreshToken;
		return true;
	}
	return ReadRefreshTokenFromLauncherPrefs(outRefreshToken);
#else
	return false;
#endif
}

bool GeneralsOnline_StoreRenewedSession(const std::string& sessionToken, const std::string& refreshToken)
{
#if defined(__ANDROID__)
	std::string path = MarkerPath();
	if (path.empty())
	{
		return false;
	}
	std::string content;
	FILE* in = fopen(path.c_str(), "r");
	if (in != nullptr)
	{
		char line[4096];
		while (fgets(line, sizeof(line), in) != nullptr)
		{
			if (strncmp(line, "session_token=", 14) == 0 || strncmp(line, "refresh_token=", 14) == 0)
			{
				continue;
			}
			content += line;
			if (!content.empty() && content.back() != '\n')
			{
				content += '\n';
			}
		}
		fclose(in);
	}
	content = "session_token=" + sessionToken + "\n" + content;
	if (!refreshToken.empty())
	{
		content += "refresh_token=" + refreshToken + "\n";
	}

	std::string tmp = path + ".tmp";
	FILE* out = fopen(tmp.c_str(), "w");
	if (out == nullptr)
	{
		return false;
	}
	bool bOk = fwrite(content.data(), 1, content.size(), out) == content.size();
	bOk = (fclose(out) == 0) && bOk;
	if (!bOk || rename(tmp.c_str(), path.c_str()) != 0)
	{
		remove(tmp.c_str());
		return false;
	}
	return true;
#else
	(void)sessionToken;
	(void)refreshToken;
	return false;
#endif
}

// GeneralsX @feature Android port 01/01/2027 Forgets the session this device holds: the marker's two
// token lines are dropped and the copy in the launcher's preferences is emptied, so a sign-out cannot
// be undone by whichever store the next launch reads first. Everything else stays -- the device
// identity in particular, which is not a credential. True when no stored token is left to find; on a
// build with no launcher file to speak of, there is none by definition.
bool GeneralsOnline_ClearStoredSession()
{
#if defined(__ANDROID__)
	bool bCleared = true;

	const std::string strMarker = MarkerPath();
	if (!strMarker.empty())
	{
		std::string content;
		FILE* in = fopen(strMarker.c_str(), "r");
		if (in != nullptr)
		{
			char line[4096];
			while (fgets(line, sizeof(line), in) != nullptr)
			{
				if (strncmp(line, "session_token=", 14) == 0 || strncmp(line, "refresh_token=", 14) == 0)
				{
					continue;
				}
				content += line;
				if (!content.empty() && content.back() != '\n')
				{
					content += '\n';
				}
			}
			fclose(in);
		}

		if (!content.empty())
		{
			std::string tmp = strMarker + ".tmp";
			FILE* out = fopen(tmp.c_str(), "w");
			if (out == nullptr)
			{
				bCleared = false;
			}
			else
			{
				bool bWritten = fwrite(content.data(), 1, content.size(), out) == content.size();
				bWritten = (fclose(out) == 0) && bWritten;
				if (!bWritten || rename(tmp.c_str(), strMarker.c_str()) != 0)
				{
					remove(tmp.c_str());
					bCleared = false;
				}
			}
		}
	}

	// Preference keys are emptied rather than the rows removed: the launcher keeps its own copy of
	// the file in memory and writes the whole map back when it exits, so a deleted row would come
	// straight back. An empty value is read as "no token" by ReadRefreshTokenFromLauncherPrefs.
	const char* internalPath = SDL_GetAndroidInternalStoragePath();
	if (internalPath != nullptr)
	{
		std::string path = std::string(internalPath) + "/../shared_prefs/generalsonline_session.xml";
		FILE* f = fopen(path.c_str(), "r");
		if (f != nullptr)
		{
			std::string xml;
			char buf[4096];
			size_t n;
			while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
			{
				xml.append(buf, n);
			}
			fclose(f);

			bool bChanged = false;
			const char* keys[] = { "session_token", "refresh_token" };
			for (const char* szKey : keys)
			{
				const std::string open = std::string("<string name=\"") + szKey + "\">";
				size_t start = xml.find(open);
				if (start == std::string::npos)
				{
					continue;
				}
				start += open.size();
				size_t end = xml.find("</string>", start);
				if (end == std::string::npos || end == start)
				{
					continue;
				}
				xml.erase(start, end - start);
				bChanged = true;
			}

			if (bChanged)
			{
				std::string tmp = path + ".tmp";
				FILE* out = fopen(tmp.c_str(), "w");
				if (out != nullptr)
				{
					bool bWritten = fwrite(xml.data(), 1, xml.size(), out) == xml.size();
					bWritten = (fclose(out) == 0) && bWritten;
					if (!bWritten || rename(tmp.c_str(), path.c_str()) != 0)
					{
						remove(tmp.c_str());
						bCleared = false;
					}
				}
				else
				{
					bCleared = false;
				}
			}
		}
	}

	return bCleared;
#else
	return true;
#endif
}

bool TryStartGeneralsOnline()
{
#if defined(__ANDROID__)
	fprintf(stderr, "DEBUG-ONLINE: TryStartGeneralsOnline enter\n");
	fflush(stderr);

	if (NGMP_OnlineServicesManager::GetInstance() == nullptr)
	{
		NGMP_OnlineServicesManager::CreateInstance();
		NGMP_OnlineServicesManager::GetInstance()->Init();
	}

	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	if (pAuthInterface == nullptr)
	{
		fprintf(stderr, "DEBUG-ONLINE: TryStartGeneralsOnline -- no auth interface, falling through to legacy path\n");
		fflush(stderr);
		return false;
	}

	// GeneralsX @refactor Android port 01/01/2027 The session file used to BE the login: the launcher
	// (GeneralsOnlineActivity.java) ran a browser flow against playgenerals.online, wrote the token it
	// got, and this adopted it and opened the socket without ever asking the backend whether that
	// session was real -- which is how a stale marker left a "Connecting" box on screen forever. The
	// engine establishes its own session now (EnsureSession: renew what this device stored, otherwise
	// take an anonymous account, then read the profile), so a marker from the dead service is just a
	// session the backend does not recognise: it costs a sign-in, not the game, and a player who never
	// opened the launcher's account screen still gets online. The file is still read, for the log line
	// and the refresh token in it -- which store it came from is the first thing to know when an
	// identity does not come back.
	AndroidSession session;
	const bool bMarker = ReadAndroidSession(session);
	fprintf(stderr, "DEBUG-ONLINE: TryStartGeneralsOnline -- session file %s, stored refresh token %s\n",
		bMarker ? "present" : "absent", session.refreshToken.empty() ? "not found" : "found");
	fflush(stderr);

	ClearGSMessageBoxes();
	GSMessageBoxNoButtons(UnicodeString(L"GeneralsOnline"), TheGameText->fetch("GX:Connecting"), false);

	// GeneralsX @feature Android port 01/01/2027 The realtime channel is opened here rather than by
	// the auth path's own completion, because this entry point is the one that knows what comes next:
	// upstream's login screen has its own idea of where a finished login goes and the Online button
	// does not use it. OnLogin's callback fires once the channel is up, which is the moment the
	// welcome menu can start polling rooms.
	pAuthInterface->EnsureSession([](bool bHaveSession)
		{
			if (!bHaveSession)
			{
				fprintf(stderr, "DEBUG-ONLINE: TryStartGeneralsOnline -- no session, not connecting\n");
				fflush(stderr);
				AbortGeneralsOnlineStart(false, "the backend refused the sign-in");
				return;
			}

			fprintf(stderr, "DEBUG-ONLINE: TryStartGeneralsOnline -- session ready, connecting the realtime channel\n");
			fflush(stderr);
			NGMP_OnlineServicesManager::GetInstance()->OnLogin(ELoginResult::Success, "", []()
				{
					// GeneralsX @feature Android port 11/07/2026 the real upstream
					// WOLWelcomeMenu (ported from GeneralsOnlineDevelopmentTeam/
					// GameClient) replaces our earlier hand-rolled GeneralsOnlineHome
					// screen -- same entry point upstream's own MainMenu -> Online
					// button flow uses.
					fprintf(stderr, "DEBUG-ONLINE: OnLogin callback fired, pushing WOLWelcomeMenu.wnd\n");
					fflush(stderr);
					ClearGSMessageBoxes();
					TheShell->push("Menus/WOLWelcomeMenu.wnd");
				});
		});

	return true;
#else
	return false;
#endif
}
