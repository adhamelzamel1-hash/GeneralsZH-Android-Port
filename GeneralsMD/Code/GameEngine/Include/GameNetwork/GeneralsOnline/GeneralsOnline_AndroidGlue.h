#pragma once

#include <string>

// GeneralsX @feature Android port 10/07/2026 entry point for MainMenuUtils.cpp's
// Online-button handler to hand off to GeneralsOnline instead of the dead
// GameSpy patch-check/DNS path. Not ported from upstream -- ours.

// GeneralsX @refactor Android port 01/01/2027 Returns true whenever the online manager could be
// created -- the sign-in is started here (NGMP_OnlineServices_AuthInterface::EnsureSession) and the
// realtime channel opens when it lands, so a device that never used the launcher's account screen
// goes online too. It returns false (and does nothing) only when that is not possible, so the caller
// falls through to the legacy GameSpy path, and on any non-Android build. The marker file it used to
// require is now one of the two places a stored session is looked for, not a precondition.
bool TryStartGeneralsOnline();

// GeneralsX @refactor Android port 01/01/2027 GeneralsOnline_GetDeviceIdentity() is gone. The service
// used machine_guid / mac_addr / vol_serial -- which the launcher invents one stable value for per
// installation, Android having none of the three, and both processes had to agree -- to tie a session
// to an installation. Nothing in this backend records an installation, so the engine stopped reading
// them; the launcher's marker file still carries the lines, and they are simply not parsed.

// GeneralsX @bugfix Android port 03/10/2026 Session renewal. The service's session tokens last
// fifteen minutes; the PC client renews them every ten with its refresh token, and this port never
// did, so every online session older than that met 401 on every request (lobby list, match result)
// with no word to the player. Refresh tokens are single use: each renewal rotates it, and only the
// newest is accepted (the previous one for five more minutes).
// GeneralsX @refactor Android port 01/01/2027 The launcher used to renew sessions itself and so had
// to share this file; it talked to the old service's endpoints, which are gone, so the engine is now
// the only writer. It still reads the marker first -- a file from a build that renewed there is the
// current store -- and falls back to the engine's own credentials file when the backend refuses it.
//
// Reads the newest refresh token: the marker's refresh_token, or, for a launcher too old to write
// one there (1.3.0 and earlier), the one in its own preferences file. False if there is none.
bool GeneralsOnline_ReadStoredRefreshToken(std::string& outRefreshToken);

// Writes a renewed session into the marker file (session_token and refresh_token), atomically.
bool GeneralsOnline_StoreRenewedSession(const std::string& sessionToken, const std::string& refreshToken);

// GeneralsX @feature Android port 01/01/2027 The reverse, for a sign-out: removes the stored tokens
// from both places a renewal reads them, so the next launch cannot renew the identity just dropped.
// True when nothing is left to find (which includes a build with no launcher files at all).
bool GeneralsOnline_ClearStoredSession();
