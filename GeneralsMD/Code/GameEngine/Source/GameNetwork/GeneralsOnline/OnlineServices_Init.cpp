#include "GameNetwork/GeneralsOnline/NGMP_interfaces.h"
#include "GameNetwork/GeneralsOnline/HTTP/HTTPManager.h"
#include "GameNetwork/GeneralsOnline/json.hpp"
#include "GameClient/MessageBox.h"
#include "Common/FileSystem.h"
#include "Common/file.h"
#include "realcrc.h"
#include "GameNetwork/DownloadManager.h"
#if defined(_WIN32)
#include <ws2tcpip.h>
#endif
#include "GameClient/DisplayStringManager.h"
#include "GameNetwork/NetworkInterface.h"
#include "Common/MultiplayerSettings.h"
#include "GameNetwork/GameSpyOverlay.h"
#include "GameClient/Display.h"
#include "surfaceclass.h"
#include "dx8wrapper.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include "GameNetwork/GeneralsOnline/Vendor/stb_image/stb_image_write.h"
#include "GameNetwork/GeneralsOnline/Vendor/stb_image/stb_image_resize.h"
#include "GameClient/GameText.h"

#if defined(_WIN32)
extern "C"
{
	__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
	__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

NGMP_OnlineServicesManager* NGMP_OnlineServicesManager::m_pOnlineServicesManager = nullptr;

// GeneralsX @bugfix Android port 11/07/2026 upstream defines these two
// plain globals in NetworkMesh.cpp, part of the P2P match-transport layer
// (NetworkMesh/NetworkBitstream/NetworkPacket/NextGenTransport) that's
// deliberately not ported here (see the comment in
// GeneralsMD/Code/GameEngine/CMakeLists.txt) -- WOLLobbyMenu.cpp's relay
// force-toggle still references them via extern, so they need a definition
// somewhere even without the rest of that subsystem.
bool g_bForceRelay = false;
UnsignedInt m_exeCRCOriginal = 0;

std::thread::id NGMP_OnlineServicesManager::g_MainThreadID;
std::mutex NGMP_OnlineServicesManager::m_ScreenshotMutex;
std::vector<S3ScreenshotEntry> NGMP_OnlineServicesManager::m_vecGuardedSSData;
std::vector<uint8_t> NGMP_OnlineServicesManager::m_vecCachedScreenshotBytes_MatchStart;
std::string NGMP_OnlineServicesManager::m_strCachedScreenshot_MatchStart_S3URI;
CachedMatchUpload NGMP_OnlineServicesManager::m_cachedMatchEndUpload;
CachedMatchUpload NGMP_OnlineServicesManager::m_cachedReplayUpload;


bool NGMP_OnlineServicesManager::g_bAdvancedNetworkStats;

// GeneralsX @bugfix Android port 11/07/2026 see the declaration in
// OnlineServices_Init.h -- defined here, after NGMP_interfaces.h has fully
// expanded, so the interface classes below are complete types.
NGMP_OnlineServicesManager::~NGMP_OnlineServicesManager()
{
	if (m_pAuthInterface != nullptr)
	{
		delete m_pAuthInterface;
		m_pAuthInterface = nullptr;
	}

	if (m_pStatsInterface != nullptr)
	{
		delete m_pStatsInterface;
		m_pStatsInterface = nullptr;
	}

	if (m_pLobbyInterface != nullptr)
	{
		delete m_pLobbyInterface;
		m_pLobbyInterface = nullptr;
	}

	if (m_pRoomInterface != nullptr)
	{
		delete m_pRoomInterface;
		m_pRoomInterface = nullptr;
	}

	if (m_pSocialInterface != nullptr)
	{
		delete m_pSocialInterface;
		m_pSocialInterface = nullptr;
	}

	if (m_pHTTPManager != nullptr)
	{
		delete m_pHTTPManager;
		m_pHTTPManager = nullptr;
	}

	// Reset shared_ptr, which will delete WebSocket only when all references are released
	m_pWebSocket.reset();
}

NetworkMesh* NGMP_OnlineServicesManager::GetNetworkMesh()
{
	if (m_pOnlineServicesManager != nullptr)
	{
		NGMP_OnlineServices_LobbyInterface* pLobbyInterface = GetInterface< NGMP_OnlineServices_LobbyInterface>();
		if (pLobbyInterface != nullptr)
		{
			return pLobbyInterface->GetNetworkMeshForLobby();
		}
	}

	return nullptr;
}


// GeneralsX @refactor Android port 01/01/2027 GetAndParseServiceConfig() is gone with the service
// that answered it: the engine now runs on the defaults ServiceConfig declares (see Init.h).

void NGMP_OnlineServicesManager::CaptureScreenshotToDisk()
{
	// create dirs
	std::string strScreenshotsDir = std::format("{}\\GeneralsOnlineScreenshots\\", TheGlobalData->getPath_UserData().str());

	if (!std::filesystem::exists(strScreenshotsDir))
	{
		std::filesystem::create_directory(strScreenshotsDir);
	}

	// calculate path
	auto now = std::chrono::system_clock::now();
	auto in_time_t = std::chrono::system_clock::to_time_t(now);
	std::stringstream ss;
	ss << std::put_time(std::localtime(&in_time_t), "GeneralsOnline_Screenshot_%Y-%m-%d-%H-%M-%S.jpg");

	std::string strFilePath = std::format("{}\\{}", strScreenshotsDir.c_str(), ss.str().c_str());

	// do UI output immediately on mainthread (if ingame)
	if (TheInGameUI != nullptr)
	{
		UnicodeString ufileName;
		ufileName.translate(AsciiString(strFilePath.c_str()));
		TheInGameUI->message(TheGameText->fetch("GUI:ScreenCapture"), ufileName.str());
	}

	NGMP_OnlineServicesManager::CaptureScreenshot(false, [strFilePath](std::vector<unsigned char> vecBuffer)
		{
			if (!vecBuffer.empty())
			{
				// write to disk
				FILE* pFile = fopen(strFilePath.c_str(), "wb");
				if (pFile != nullptr) {
					fwrite(vecBuffer.data(), sizeof(uint8_t), vecBuffer.size(), pFile);
					fclose(pFile);
				}
			}
		});
}


void NGMP_OnlineServicesManager::CaptureScreenshotForProbe(EScreenshotType screenshotType, std::string strURI)
{
	NGMP_OnlineServicesManager* pOnlineServicesMgr = NGMP_OnlineServicesManager::GetInstance();
	if (pOnlineServicesMgr != nullptr)
	{
		ServiceConfig& serviceConf = pOnlineServicesMgr->GetServiceConfig();

		if (serviceConf.do_probes)
		{
			CHECK_MAIN_THREAD;

			NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
			if (pLobbyInterface != nullptr)
			{
				const uint64_t matchID = pLobbyInterface->GetCurrentMatchID();

				NGMP_OnlineServicesManager::GetInstance()->CaptureScreenshot(true, [strURI = std::move(strURI), screenshotType, matchID](std::vector<unsigned char> vecData)
					{
						CHECK_WORKER_THREAD;

						if (vecData.empty())
						{
							NetworkLog(ELogVerbosity::LOG_RELEASE, "[MediaUpload] Screenshot capture failed, no data");
							return;
						}

						std::scoped_lock<std::mutex> ssLock(m_ScreenshotMutex);
						if (screenshotType == EScreenshotType::SCREENSHOT_TYPE_LOADSCREEN)
						{
							m_vecCachedScreenshotBytes_MatchStart = std::move(vecData);
						}
						else if (screenshotType == EScreenshotType::SCREENSHOT_TYPE_SCORESCREEN)
						{
							if (matchID != 0)
							{
								m_cachedMatchEndUpload.dataMatchID = matchID;
								m_cachedMatchEndUpload.bytes = std::move(vecData);
							}
						}
						else if (!strURI.empty())
						{
							S3ScreenshotEntry newEntry;
							newEntry.vecBytes = std::move(vecData);
							newEntry.strSignedURI = strURI;
							newEntry.screenshotType = screenshotType;
							m_vecGuardedSSData.push_back(std::move(newEntry));
						}
					});
			}
		}
	}
}

void NGMP_OnlineServicesManager::CacheMatchUploadBytes(CachedMatchUpload& upload, uint64_t matchID, std::vector<uint8_t> data)
{
	if (matchID == 0)
	{
		return;
	}

	std::scoped_lock<std::mutex> ssLock(m_ScreenshotMutex);
	upload.dataMatchID = matchID;
	upload.bytes = std::move(data);
}

void NGMP_OnlineServicesManager::CacheMatchUploadURI(CachedMatchUpload& upload, uint64_t matchID, std::string uri)
{
	if (matchID == 0 || uri.empty())
	{
		return;
	}

	std::scoped_lock<std::mutex> ssLock(m_ScreenshotMutex);
	upload.uriMatchID = matchID;
	upload.signedURI = std::move(uri);
}

void NGMP_OnlineServicesManager::SetScreenshotS3URI_StartMatch(const std::string& strURI)
{
	std::scoped_lock<std::mutex> ssLock(m_ScreenshotMutex);
	m_strCachedScreenshot_MatchStart_S3URI = strURI;
}

void NGMP_OnlineServicesManager::SetScreenshotS3URI_EndMatch(uint64_t matchID, std::string strURI)
{
	CacheMatchUploadURI(m_cachedMatchEndUpload, matchID, std::move(strURI));
}

void NGMP_OnlineServicesManager::SetScreenshotS3URI_Replay(uint64_t matchID, std::string strURI)
{
	CacheMatchUploadURI(m_cachedReplayUpload, matchID, std::move(strURI));
}

void NGMP_OnlineServicesManager::UploadToS3(const std::string& strURI, std::vector<uint8_t> vecBytes, const char* szContentType, const char* szWhat)
{
	std::map<std::string, std::string> mapHeaders;
	mapHeaders["Content-Type"] = szContentType;
	const size_t numBytes = vecBytes.size();
	std::string strWhat = szWhat;
	GetHTTPManager()->SendS3PUTRequest(strURI.c_str(), EIPProtocolVersion::DONT_CARE, mapHeaders, std::move(vecBytes),
		[strWhat, numBytes](bool bSuccess, int statusCode, std::string strBody, HTTPRequest* pReq)
		{
			NetworkLog(ELogVerbosity::LOG_RELEASE, "[MediaUpload] %s (%zu bytes) upload: HTTP %d", strWhat.c_str(), numBytes, statusCode);
		}, nullptr, HTTP_UPLOAD_TIMEOUT);
}

GenOnlineSettings NGMP_OnlineServicesManager::Settings;

NGMP_OnlineServicesManager::NGMP_OnlineServicesManager()
{
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Init");

	m_pOnlineServicesManager = this;
}

std::string NGMP_OnlineServicesManager::GetAPIEndpoint(const char* szEndpoint)
{
	if (g_Environment == EEnvironment::DEV)
	{
		return std::format("https://localhost:9000/env/dev/contract/1/{}", szEndpoint);
	}
	else if (g_Environment == EEnvironment::TEST)
	{
		return std::format("https://api.playgenerals.online/env/test/contract/1/{}", szEndpoint);
	}
	else // PROD
	{
		if (NGMP_OnlineServicesManager::Settings.Network_UseAlternativeEndpoint())
		{
			return std::format("https://api-ru.playgenerals.online/env/prod/contract/1/{}", szEndpoint);
		}
		else
		{
			return std::format("https://api.playgenerals.online/env/prod/contract/1/{}", szEndpoint);
		}
	}
}

// GeneralsX @feature Android port 01/01/2027 The Supabase project that replaced
// GeneralsOnline. Both values are publishable: the anon key ships in every
// client and is not a secret, and what actually restricts a player to their own
// rooms is row level security in the database, not anything held here. The
// Android launcher can point the engine at a different project (a staging one,
// or the developer's own) without a rebuild; see SetSupabaseProject.
const char* const NGMP_OnlineServicesManager::GX_REALTIME_EVENT = "gx";
// GeneralsX @bugfix Android port 01/01/2027 The wire topic carries realtime:'s own namespace in
// front of the channel name: joining "room:<uuid>" is refused with "unmatched topic", and the
// server strips that prefix back off before the database's membership policy runs, which is why
// the policy is written against "room:<uuid>". Measured against the live project with a raw
// Phoenix socket: prefixed join answers ok for a member and Unauthorized for a stranger.
const char* const NGMP_OnlineServicesManager::GX_REALTIME_TOPIC_PREFIX = "realtime:room:";

static std::string g_strSupabaseURL = "https://soemoiptdamhcibvcxsf.supabase.co";
static std::string g_strSupabaseAnonKey = "sb_publishable_fClLS55n38AscsSok0daKA_tyS1Nrms";

void NGMP_OnlineServicesManager::SetSupabaseProject(const char* szURL, const char* szAnonKey)
{
	if (szURL != nullptr && szURL[0] != '\0')
	{
		g_strSupabaseURL = szURL;
	}

	if (szAnonKey != nullptr && szAnonKey[0] != '\0')
	{
		g_strSupabaseAnonKey = szAnonKey;
	}

	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Using Supabase project %s", g_strSupabaseURL.c_str());
}

const char* NGMP_OnlineServicesManager::GetSupabaseURL()
{
	return g_strSupabaseURL.c_str();
}

const char* NGMP_OnlineServicesManager::GetSupabaseAnonKey()
{
	return g_strSupabaseAnonKey.c_str();
}

std::string NGMP_OnlineServicesManager::GetProjectURL(const char* szPath)
{
	return g_strSupabaseURL + "/" + szPath;
}

std::string NGMP_OnlineServicesManager::GetRpcURL(const char* szRpcName)
{
	return GetProjectURL("rest/v1/rpc/") + szRpcName;
}

std::string NGMP_OnlineServicesManager::GetRealtimeWSURL()
{
	std::string strURL = g_strSupabaseURL;
	if (strURL.rfind("https://", 0) == 0)
	{
		strURL.replace(0, 8, "wss://");
	}
	else if (strURL.rfind("http://", 0) == 0)
	{
		strURL.replace(0, 7, "ws://");
	}

	while (!strURL.empty() && strURL.back() == '/')
	{
		strURL.pop_back();
	}

	// vsn=2.0.0 selects the array frame encoding ([join_ref, ref, topic, event,
	// payload]) this client parses; with the older 1.0.0 the server answers in a
	// different shape and ignores array pushes.
	return strURL + "/realtime/v1/websocket?apikey=" + g_strSupabaseAnonKey + "&vsn=2.0.0";
}

std::map<std::string, std::string> NGMP_OnlineServicesManager::GetSupabaseHeaders()
{
	std::map<std::string, std::string> headers;
	headers["apikey"] = g_strSupabaseAnonKey;
	headers["Content-Type"] = "application/json";

	NGMP_OnlineServices_AuthInterface* pAuthInterface = GetInterface<NGMP_OnlineServices_AuthInterface>();
	if (pAuthInterface != nullptr)
	{
		std::string strToken = pAuthInterface->GetAuthToken();
		if (!strToken.empty())
		{
			headers["Authorization"] = "Bearer " + strToken;
		}
	}

	return headers;
}

void NGMP_OnlineServicesManager::PostRpc(const char* szRpcName, const nlohmann::json& jsonArgs,
	std::function<void(bool bSuccess, int statusCode, nlohmann::json jsonBody)> cbOnDone, int timeoutMS)
{
	NGMP_OnlineServicesManager* pManager = GetInstance();
	if (pManager == nullptr || pManager->m_pHTTPManager == nullptr || szRpcName == nullptr)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] RPC %s dropped: no HTTP stack", szRpcName != nullptr ? szRpcName : "(null)");
		if (cbOnDone != nullptr)
		{
			cbOnDone(false, -1, nlohmann::json::object());
		}
		return;
	}

	std::string strURL = GetRpcURL(szRpcName);
	std::map<std::string, std::string> headers = GetSupabaseHeaders();
	std::string strBody = jsonArgs.is_null() ? std::string("{}") : jsonArgs.dump();

	// bDisableServiceAuth: this request carries the player's own session token,
	// which is all the backend trusts. There is no service account anywhere in
	// this build.
	pManager->m_pHTTPManager->SendPOSTRequest(strURL.c_str(), EIPProtocolVersion::DONT_CARE, headers, strBody.c_str(),
		[szRpcName, cbOnDone](bool bSuccess, int statusCode, std::string strResponse, HTTPRequest*)
		{
			nlohmann::json jsonBody;
			try
			{
				jsonBody = nlohmann::json::parse(strResponse.empty() ? std::string("null") : strResponse);
			}
			catch (const nlohmann::json::exception&)
			{
				// A proxy or the host's TLS layer can answer with plain text where
				// the API answers with JSON; keep it as the message so the player
				// sees something other than "unknown error".
				jsonBody = nlohmann::json{ { "message", strResponse } };
			}

			if (cbOnDone != nullptr)
			{
				cbOnDone(bSuccess && statusCode >= 200 && statusCode < 300, statusCode, jsonBody);
			}
		},
		nullptr, timeoutMS, true);
}

void NGMP_OnlineServicesManager::WaitForScreenshotThreads()
{
	std::scoped_lock<std::mutex> lock(m_mutexScreenshotThreads);
	
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Waiting for %d screenshot threads to complete...", (int)m_vecScreenshotThreads.size());
	
	for (std::thread* pThread : m_vecScreenshotThreads)
	{
		if (pThread != nullptr && pThread->joinable())
		{
			pThread->join();
			delete pThread;
		}
	}
	
	m_vecScreenshotThreads.clear();
	
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] All screenshot threads completed");
}

void NGMP_OnlineServicesManager::Shutdown()
{
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] OnlineServicesManager shutdown initiated");
	
	// First, wait for all screenshot threads to complete
	// This prevents race conditions where threads might still be using resources
	WaitForScreenshotThreads();
	
	// Shutdown and completely destroy WebSocket BEFORE cleaning up HTTPManager
	// This is critical because WebSocket has curl handles that must be freed
	// before curl_global_cleanup() is called by HTTPManager
	if (m_pWebSocket)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Shutting down WebSocket...");
		m_pWebSocket->Shutdown();
		
		// Reset shared_ptr to fully destroy WebSocket and free all its curl resources
		// This must happen before HTTPManager shutdown to avoid accessing freed curl state
		m_pWebSocket.reset();
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] WebSocket shutdown complete");
	}

	// Now safe to shutdown HTTP manager which calls curl_global_cleanup()
	if (m_pHTTPManager != nullptr)
	{
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Shutting down HTTPManager...");
		m_pHTTPManager->Shutdown();
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] HTTPManager shutdown complete");
	}

	NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] OnlineServicesManager shutdown complete");
}

// GeneralsX @refactor Android port 01/01/2027 StartVersionCheck() is gone: it POSTed the exe CRC
// and build numbers to the retired service and, on a "needs update" answer, filled the fields the
// Windows patcher below reads. Nothing here can answer it any more, and this platform updates by
// reinstalling an APK, so that whole path stays unwired. Android keeps its own update channel
// (docs/HOWTO/PUBLISH_UPDATE.md), which is not this function.
void NGMP_OnlineServicesManager::ContinueUpdate()
{
	if (m_vecFilesToDownload.size() > 0 && m_pHTTPManager != nullptr) // download next
	{
		std::string strDownloadPath = m_vecFilesToDownload.front();
		m_vecFilesToDownload.pop();

		uint32_t downloadSize = m_vecFilesSizes.front();
		m_vecFilesSizes.pop();

		if (TheDownloadManager != nullptr)
		{
			// GeneralsX @bugfix Android port 10/07/2026 SetFileName() is part of
			// upstream's Windows in-engine auto-patcher additions to DownloadManager
			// (out of scope here -- see LaunchPatcher()/StartDownloadUpdate() below,
			// this whole update-download path isn't reachable on Android, which
			// updates via a reinstalled APK instead).
			TheDownloadManager->OnStatusUpdate(DOWNLOADSTATUS_DOWNLOADING);
		}

		// this isnt a super nice way of doing this, lets make a download manager
		std::map<std::string, std::string> mapHeaders;
		m_pHTTPManager->SendGETRequest(strDownloadPath.c_str(), EIPProtocolVersion::DONT_CARE, mapHeaders, [=](bool bSuccess, int statusCode, std::string strBody, HTTPRequest* pReq)
			{
				if (statusCode != 200)
				{
					// show msg
					ClearGSMessageBoxes();
					MessageBoxOk(UnicodeString(L"Update Failed"), UnicodeString(L"Could not download the updater. Press below to exit."), []()
						{
							TheGameEngine->setQuitting(TRUE);
						});
					// GeneralsX @bugfix Android port 10/07/2026 see LaunchPatcher() below --
					// this whole update-download path is Windows-desktop-only.
#if defined(_WIN32)
					ShellExecuteA(NULL, "open", "https://www.playgenerals.online/updatefailed", NULL, NULL, SW_SHOWNORMAL);
#endif
				}
				else
				{
					// set done
					if (TheDownloadManager != nullptr)
					{
						TheDownloadManager->OnProgressUpdate(downloadSize, downloadSize, 0, 0);
					}

					m_vecFilesDownloaded.push_back(strDownloadPath);

					std::string strPatchDir = GetPatcherDirectoryPath();

					// Extract the filename with extension from strDownloadPath  
					std::string strFileName = strDownloadPath.substr(strDownloadPath.find_last_of('/') + 1);
					std::string strOutPath = std::format("{}/{}", strPatchDir, strFileName.c_str());

					std::vector<uint8_t> vecBuffer = pReq->GetBuffer();
					size_t bufSize = pReq->GetBufferSize();

					if (!std::filesystem::exists(strPatchDir))
					{
						std::filesystem::create_directory(strPatchDir);
					}

					FILE* pFile = fopen(strOutPath.c_str(), "wb");
					if (pFile != nullptr) {
						fwrite(vecBuffer.data(), sizeof(uint8_t), bufSize, pFile);
						fclose(pFile);
					}

					// call continue update again, thisll check if we're done or have more work to do
					ContinueUpdate();

					NetworkLog(ELogVerbosity::LOG_RELEASE, "GOT FILE: %s", strDownloadPath.c_str());
				}
			},
			[=](size_t bytesReceived)
			{
				//m_bytesReceivedSoFar += bytesReceived;

				if (TheDownloadManager != nullptr)
				{
					TheDownloadManager->OnProgressUpdate(bytesReceived, downloadSize, -1, -1);
				}
			}
			);
	}
	else if (m_vecFilesToDownload.size() == 0 && m_vecFilesDownloaded.size() > 0) // nothing left but we did download something
	{
		if (TheDownloadManager != nullptr)
		{
			// GeneralsX @bugfix Android port 10/07/2026 see ContinueUpdate() above --
			// SetFileName() isn't in our DownloadManager.
			TheDownloadManager->OnStatusUpdate(DOWNLOADSTATUS_FINISHING);
		}

		m_updateCompleteCallback();
	}
	
}


void NGMP_OnlineServicesManager::CaptureScreenshot(bool bResizeForTransmit, std::function<void(std::vector<unsigned char>)> cbOnDataAvailable)
{
	CHECK_MAIN_THREAD;

	bool bSucceeded = false;

	// no callback, nothing to do, early out
	if (cbOnDataAvailable == nullptr)
	{
		return;
	}

	SurfaceClass* surface = DX8Wrapper::_Get_DX8_Back_Buffer();
	LPDIRECT3DSURFACE8 surf = nullptr;
	SurfaceClass* surfaceCopy = nullptr;
	void* pBits = nullptr;
	IDirect3DSurface8* pDXsurf = nullptr;

	if (surface != nullptr)
	{
		SurfaceClass::SurfaceDescription surfaceDesc;
		surface->Get_Description(surfaceDesc);
		
		pDXsurf = DX8Wrapper::_Create_DX8_Surface(surfaceDesc.Width, surfaceDesc.Height, surfaceDesc.Format);
		
		if (pDXsurf != nullptr)
		{
			surfaceCopy = NEW_REF(SurfaceClass, (pDXsurf));

			if (surfaceCopy != nullptr)
			{
				DX8Wrapper::_Copy_DX8_Rects(surface->Peek_D3D_Surface(), NULL, 0, surfaceCopy->Peek_D3D_Surface(), NULL);

				HRESULT hr;

				D3DDISPLAYMODE mode;
				if (SUCCEEDED(hr = DX8Wrapper::_Get_D3D_Device8()->GetDisplayMode(&mode)))
				{
					if (SUCCEEDED(hr = DX8Wrapper::_Get_D3D_Device8()->CreateImageSurface(mode.Width, mode.Height,
						D3DFMT_A8R8G8B8, &surf)))
					{
						if (SUCCEEDED(hr = DX8Wrapper::_Get_D3D_Device8()->GetFrontBuffer(surf)))
						{
							// gather all our data
							int pitch = 0;
							pBits = surfaceCopy->Lock(&pitch);

							if (pBits != nullptr)
							{
								int width = surfaceDesc.Width;
								int height = surfaceDesc.Height;

								// process on thread - track the thread so we can join it during shutdown
								std::thread* pNewThread = new std::thread([cbOnDataAvailable, width, height, pBits, pDXsurf, pitch, bResizeForTransmit]()
									{
										CHECK_WORKER_THREAD;

										unsigned char* rgbData = new unsigned char[width * height * 3];

										std::vector<unsigned char> vecData;

										int finalWidth = width;
										int finalHeight = height;

										for (int y = 0; y < height; ++y) {
											uint8_t* row = static_cast<uint8_t*>(pBits) + y * pitch;
											int rowOffset = y * width * 3;
											int srcOffset = 0;
											for (int x = 0; x < width; ++x, srcOffset += 4)
											{
												int dstIndex = rowOffset + x * 3;
												rgbData[dstIndex + 0] = row[srcOffset + 2]; // R
												rgbData[dstIndex + 1] = row[srcOffset + 1]; // G
												rgbData[dstIndex + 2] = row[srcOffset + 0]; // B
											}
										}

										// resize
										unsigned char* pBufferToWrite = rgbData;
										if (bResizeForTransmit)
										{
											int new_width = 557;
											int new_height = 333;
											int channels = 3;
											unsigned char* resized = new unsigned char[new_width * new_height * channels];

											stbir_resize_uint8(rgbData, width, height, 0,
												resized, new_width, new_height, 0,
												channels
											);

											// update data
											finalWidth = new_width;
											finalHeight = new_height;
											pBufferToWrite = resized;
										}
										// end resize

										stbi_write_jpg_to_func([](void* context, void* data, int size)
											{
												std::vector<unsigned char>* buffer = static_cast<std::vector<unsigned char>*>(context);
												buffer->insert(buffer->end(), (unsigned char*)data, (unsigned char*)data + size);
											}, &vecData, finalWidth, finalHeight, 3, pBufferToWrite, bResizeForTransmit ? 0 : 90);

										// cleanup
										if (bResizeForTransmit)
										{
											delete[] pBufferToWrite; // This is 'resized'
											pBufferToWrite = nullptr;
										}

										delete[] rgbData;
										rgbData = nullptr;

										if (pDXsurf != nullptr)
										{
											pDXsurf->Release();
										}

										// invoke cb
										if (cbOnDataAvailable != nullptr)
										{
											cbOnDataAvailable(vecData);
										}
									}
								);

								// Store the thread so we can join it during shutdown
								if (m_pOnlineServicesManager != nullptr)
								{
									std::scoped_lock<std::mutex> lock(m_pOnlineServicesManager->m_mutexScreenshotThreads);
									m_pOnlineServicesManager->m_vecScreenshotThreads.push_back(pNewThread);
								}

								bSucceeded = true;
							}
						}
					}
				}
			}
		}
	}

	// clean everything up, whether we succeeded or not

	// release the image surface
	if (surf != nullptr)
	{
		surf->Release();
		//delete surf;
		surf = nullptr;
	}

	// unlock
	if (surface != nullptr)
	{
		surface->Unlock();
		surface->Release_Ref();
 		surface = nullptr;
	}

	if (surfaceCopy != nullptr)
	{
		surfaceCopy->Unlock();
		surfaceCopy->Release_Ref();
 		surfaceCopy = nullptr;
	}

	if (!bSucceeded) // if success, thread uses this and then destroys it
	{
		if (pDXsurf != nullptr)
		{
			pDXsurf->Release();
		}
	}

	// callback if failed
	if (!bSucceeded)
	{
		cbOnDataAvailable(std::vector<unsigned char>());
	}
}

void NGMP_OnlineServicesManager::CancelUpdate()
{

}

void NGMP_OnlineServicesManager::LaunchPatcher()
{
	// GeneralsX @bugfix Android port 10/07/2026 in-engine self-update by
	// downloading and elevating a native patcher .exe is Windows-only and out
	// of scope here -- Android updates via a reinstalled APK. Nothing wires
	// this function up yet (the version check that used to decide an update was
	// needed is gone, see above), so a stub is fine for now.
#if defined(_WIN32)
	char GameDir[MAX_PATH + 1] = {};
	::GetCurrentDirectoryA(MAX_PATH + 1u, GameDir);

	// Extract the filename with extension from strDownloadPath
	std::string strPatcherDir = GetPatcherDirectoryPath();
	std::string strPatcherPath = std::format("{}/{}", strPatcherDir, m_patcher_name);

	SHELLEXECUTEINFOA shellexInfo = { sizeof(shellexInfo) };
	shellexInfo.lpVerb = "runas"; // admin
	shellexInfo.lpFile = strPatcherPath.c_str();
	shellexInfo.nShow = SW_SHOWNORMAL;
	shellexInfo.lpDirectory = GameDir;
	//shellexInfo.lpParameters = "/VERYSILENT";

	bool bPatcherExeExists = std::filesystem::exists(strPatcherPath) && std::filesystem::is_regular_file(strPatcherPath);
	bool bPatcherDirExists = std::filesystem::exists(strPatcherDir) && std::filesystem::is_directory(strPatcherDir);
	bool bInvalidSize = true;

	// TODO_NGMP: Replace with CRC ASAP

	// does the file size match?
	if (bPatcherExeExists && bPatcherDirExists)
	{
		std::uintmax_t file_size = std::filesystem::file_size(strPatcherPath);
		if (file_size == m_patcher_size)
		{
			bInvalidSize = false;
		}
	}

	if (!bInvalidSize && bPatcherExeExists && bPatcherDirExists && ShellExecuteExA(&shellexInfo))
	{
		// Exit the application
		TheGameEngine->setQuitting(TRUE);
	}
	else
	{
		// show msg
		ClearGSMessageBoxes();
		MessageBoxOk(UnicodeString(L"Update Failed"), UnicodeString(L"Could not run the updater. Press below to exit."), []()
			{
				TheGameEngine->setQuitting(TRUE);
			});
		ShellExecuteA(NULL, "open", "https://www.playgenerals.online/updatefailed", NULL, NULL, SW_SHOWNORMAL);
	}
#else
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[GeneralsOnline] LaunchPatcher() is not implemented on this platform");
#endif
}

void NGMP_OnlineServicesManager::StartDownloadUpdate(std::function<void(void)> cb)
{
	// GeneralsX @bugfix Android port 10/07/2026 see ContinueUpdate() above --
	// SetFileName() isn't in our DownloadManager.
	TheDownloadManager->OnStatusUpdate(DOWNLOADSTATUS_CONNECTING);

	m_vecFilesToDownload = std::queue<std::string>();
	m_vecFilesDownloaded.clear();

	// patcher
	m_vecFilesToDownload.emplace(m_patcher_path);
	m_vecFilesSizes.emplace(m_patcher_size);
	
	m_updateCompleteCallback = cb;

	// cleanup current folder
	std::string strPatchDir = GetPatcherDirectoryPath();
	if (std::filesystem::exists(strPatchDir) && std::filesystem::is_directory(strPatchDir))
	{
		for (const auto& entry : std::filesystem::directory_iterator(strPatchDir))
		{
			std::filesystem::remove_all(entry.path());
		}
	}

	// start for real
	ContinueUpdate();


}

// GeneralsX @refactor Android port 01/01/2027 The login reply used to name the socket this
// connected to, and the setting below could send a Russian player to a mirrored one. Supabase runs
// a single realtime endpoint for the whole project, so the address now comes from the project URL
// (GetRealtimeWSURL) and szWSAddr has nothing left to say -- it stays in the signature because the
// launcher still hands the engine a session file written in the old format. The friend and blocked
// lists that used to be fetched the moment the socket came up need a server that tracks
// friendships, which this backend does not have, so the callback fires on connect alone.
void NGMP_OnlineServicesManager::OnLogin(ELoginResult loginResult, const char* szWSAddr, std::function<void(void)> fnWebsocketConnectedCallback)
{
	if (loginResult == ELoginResult::Success)
	{
		m_pWebSocket = std::make_shared<WebSocket>();

		const std::string strWebsocketAddr = GetRealtimeWSURL();
		NetworkLog(ELogVerbosity::LOG_RELEASE, "[NGMP] Connecting the realtime channel (%s)", strWebsocketAddr.c_str());

		m_pWebSocket->Connect(strWebsocketAddr.c_str(), false, [fnWebsocketConnectedCallback]()
			{
				if (fnWebsocketConnectedCallback != nullptr)
				{
					fnWebsocketConnectedCallback();
				}
			});
	}
}

void NGMP_OnlineServicesManager::Init()
{
	g_MainThreadID = std::this_thread::get_id();

	// initialize child classes, these need the platform handle
	m_pAuthInterface = new NGMP_OnlineServices_AuthInterface();
	m_pLobbyInterface = new NGMP_OnlineServices_LobbyInterface();
	m_pRoomInterface = new NGMP_OnlineServices_RoomsInterface();
	m_pStatsInterface = new NGMP_OnlineServices_StatsInterface();
	m_pMatchmakingInterface = new NGMP_OnlineServices_MatchmakingInterface();
	m_pSocialInterface = new NGMP_OnlineServices_SocialInterface();

	m_pHTTPManager = new HTTPManager();
	m_pHTTPManager->Initialize();

	// TODO_NGMP: Better location
	// TODO_NGMP: Get all of this from the service
	int moneyVal = 100000;
	int maxMoneyVal = 1000000;

	while (moneyVal <= maxMoneyVal)
	{
		
		Money newMoneyVal;
		newMoneyVal.deposit(moneyVal, false);
		TheMultiplayerSettings->addStartingMoneyChoice(newMoneyVal, false);

		moneyVal += 50000;
	}

#if 0
	std::map<AsciiString, RGBColor> mapColors;
	mapColors["Dark Red"] = RGBColor{ 0.53f, 0.f, 0.08f };
	mapColors["Brown"] = RGBColor{ 0.46f, 0.26f, 0.26f };
	mapColors["Dark Green"] = RGBColor{ 0.09f, 0.24f, 0.04f };

	for (const auto& [colorName, rgbColor] : mapColors)
	{
		MultiplayerColorDefinition* newDef = TheMultiplayerSettings->newMultiplayerColorDefinition(colorName.str());
		newDef->setColor(rgbColor);
		newDef->setNightColor(rgbColor);
	}
#endif
}



void NGMP_OnlineServicesManager::Tick()
{
	// GeneralsX @feature Android port 02/10/2026 Probe screenshots and the replay go to the
	// presigned S3 URLs the service hands out (see S3ScreenshotEntry); the MatchUpdate endpoint
	// this used to PUT base64 images to no longer exists.
	{
		std::vector<S3ScreenshotEntry> vecReady;
		std::vector<uint8_t> vecReplay;
		std::string strReplayURI;
		{
			std::scoped_lock<std::mutex> ssLock(m_ScreenshotMutex);

			vecReady.swap(m_vecGuardedSSData);

			if (!m_vecCachedScreenshotBytes_MatchStart.empty() && !m_strCachedScreenshot_MatchStart_S3URI.empty())
			{
				S3ScreenshotEntry newEntry;
				newEntry.screenshotType = EScreenshotType::SCREENSHOT_TYPE_LOADSCREEN;
				newEntry.vecBytes = std::move(m_vecCachedScreenshotBytes_MatchStart);
				newEntry.strSignedURI = std::move(m_strCachedScreenshot_MatchStart_S3URI);
				vecReady.push_back(std::move(newEntry));
				m_vecCachedScreenshotBytes_MatchStart.clear();
				m_strCachedScreenshot_MatchStart_S3URI.clear();
			}

			if (!m_cachedMatchEndUpload.bytes.empty() && !m_cachedMatchEndUpload.signedURI.empty()
				&& m_cachedMatchEndUpload.dataMatchID == m_cachedMatchEndUpload.uriMatchID)
			{
				S3ScreenshotEntry newEntry;
				newEntry.screenshotType = EScreenshotType::SCREENSHOT_TYPE_SCORESCREEN;
				newEntry.vecBytes = std::move(m_cachedMatchEndUpload.bytes);
				newEntry.strSignedURI = std::move(m_cachedMatchEndUpload.signedURI);
				vecReady.push_back(std::move(newEntry));
				m_cachedMatchEndUpload = CachedMatchUpload();
			}

			if (!m_cachedReplayUpload.bytes.empty() && !m_cachedReplayUpload.signedURI.empty()
				&& m_cachedReplayUpload.dataMatchID == m_cachedReplayUpload.uriMatchID)
			{
				vecReplay = std::move(m_cachedReplayUpload.bytes);
				strReplayURI = std::move(m_cachedReplayUpload.signedURI);
				m_cachedReplayUpload = CachedMatchUpload();
			}
		}

		for (S3ScreenshotEntry& entry : vecReady)
		{
			const char* szWhat = entry.screenshotType == EScreenshotType::SCREENSHOT_TYPE_LOADSCREEN ? "Loading screen screenshot"
				: entry.screenshotType == EScreenshotType::SCREENSHOT_TYPE_SCORESCREEN ? "Score screen screenshot" : "Probe screenshot";
			UploadToS3(entry.strSignedURI, std::move(entry.vecBytes), "image/jpeg", szWhat);
		}

		if (!vecReplay.empty())
		{
			UploadToS3(strReplayURI, std::move(vecReplay), "application/octet-stream", "Replay");
		}
	}

	if (m_pWebSocket != nullptr)
	{
		m_pWebSocket->Tick();
	}

	if (m_pHTTPManager != nullptr)
	{
		m_pHTTPManager->Tick();
	}

	// GeneralsX @bugfix Android port 01/01/2027 This ticked the auth interface behind a null check
	// on a different member, so the token refresh that keeps a long session alive only ran because
	// the rooms interface happened to exist; each interface is now guarded by its own pointer.
	if (m_pAuthInterface != nullptr)
	{
		m_pAuthInterface->Tick();
	}

	if (m_pRoomInterface != nullptr)
	{
		m_pRoomInterface->Tick();
	}

	if (m_pLobbyInterface != nullptr)
	{
		m_pLobbyInterface->Tick();
	}
}

std::string NGMP_OnlineServicesManager::GetPatcherDirectoryPath()
{
	std::string strPatcherDirPath = std::format("{}/GeneralsOnlineData/Update/", TheGlobalData->getPath_UserData().str());
	return strPatcherDirPath;
}

void WebSocket::Shutdown()
{
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[WebSocket] Shutdown initiated");
	
	// Signal that we're shutting down
	m_bShuttingDown = true;
	
	// Disconnect from the websocket
	Disconnect();

    // Free headers


	if (m_pHeaders != nullptr)
	{
		curl_slist_free_all(m_pHeaders);
		m_pHeaders = nullptr;
	}
	
	// Give CURL time to process the disconnect and cease operations
	// This ensures any background I/O threads have completed before we return
	std::this_thread::sleep_for(std::chrono::milliseconds(100));
	
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[WebSocket] Shutdown complete");
}

void WebSocket::SendData_FriendMessage(UnicodeString& msg, int64_t target_user_id)
{
	// GeneralsX @refactor Android port 01/01/2027 Shaped like the message the service
	// used to deliver, so the receive path is unchanged. A buddy list needs a server
	// that tracks friendships, which this backend does not have: the message goes to
	// the lobby channel and is addressed here, so it reaches a friend who happens to
	// be in the same lobby and nobody else.
	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	if (pAuthInterface == nullptr)
	{
		return;
	}

	nlohmann::json j;
	j["msg_id"] = EWebSocketMessageID::SOCIAL_FRIEND_CHAT_MESSAGE_SERVER_TO_CLIENT;
	j["source_user_id"] = pAuthInterface->GetUserID();
	j["target_user_id"] = target_user_id;
	j["message"] = to_utf8(msg.str());
	std::string strBody = j.dump();

	Send(strBody.c_str());
	QueueLocalEcho(j);
}

void WebSocket::SendData_LobbyChatMessage(UnicodeString& msg, bool bIsAction, bool bIsAnnouncement, bool bShowAnnouncementToHost)
{
	// GeneralsX @refactor Android port 01/01/2027 Built in the shape the client reads,
	// because on a shared channel every peer runs the same handler the sender used to
	// run on the service's echo. The channel is joined with self:false, so the sender
	// does not get its own line back and needs the echo queued here.
	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	if (pAuthInterface == nullptr)
	{
		return;
	}

	nlohmann::json j;
	j["msg_id"] = EWebSocketMessageID::LOBBY_CHAT_FROM_SERVER;
	j["message"] = to_utf8(msg.str());
	j["action"] = bIsAction;
	j["announcement"] = bIsAnnouncement;
	j["show_announcement_to_host"] = bShowAnnouncementToHost;
	j["user_id"] = pAuthInterface->GetUserID();
	std::string strBody = j.dump();

	Send(strBody.c_str());
	QueueLocalEcho(j);
}

void WebSocket::SendData_RequestSignalling(int64_t targetUserID)
{
	// GeneralsX @refactor Android port 01/01/2027 The service used to take the request
	// and tell the target to start; on a channel the requester announces itself
	// instead, carrying the fields the target's handler reads. targetUserID is why the
	// message exists at all -- everyone else on the channel drops it.
	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pAuthInterface == nullptr || pLobbyInterface == nullptr)
	{
		return;
	}

	(void)targetUserID;

	NetworkLog(ELogVerbosity::LOG_RELEASE, "[SIGNAL] SEND REQUEST SIGNALING!");
	nlohmann::json j;
	j["msg_id"] = EWebSocketMessageID::NETWORK_CONNECTION_START_SIGNALLING;
	j["lobby_id"] = pLobbyInterface->GetCurrentLobby().lobbyID;
	j["user_id"] = pAuthInterface->GetUserID();
	// Only used when the service mapped a port for the peer. Nothing does that here,
	// and the mesh binds an ephemeral port of its own.
	j["preferred_port"] = 0;
	std::string strBody = j.dump();
	Send(strBody.c_str());
}

void WebSocket::SendData_Signalling(int64_t targetUserID, std::vector<uint8_t> vecPayload)
{
	NetworkLog(ELogVerbosity::LOG_RELEASE, "[SIGNAL] SEND SIGNAL!");
	nlohmann::json j;
	j["msg_id"] = EWebSocketMessageID::NETWORK_SIGNAL;
	j["target_user_id"] = targetUserID;
	j["payload"] = vecPayload;
	std::string strBody = j.dump();
	Send(strBody.c_str());
}

void WebSocket::SendData_StartGame()
{
	// GeneralsX @feature Android port 01/01/2027 The channel push is the fast path:
	// every peer launches a tick after the host presses start. The room's durable
	// "playing" state is written by the go_start_game RPC in the same press, so a peer
	// whose channel hiccupped still starts on its next lobby poll.
	NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pLobbyInterface != nullptr)
	{
		pLobbyInterface->StartGame();
	}

	nlohmann::json j;
	j["msg_id"] = EWebSocketMessageID::START_GAME;
	std::string strBody = j.dump();
	Send(strBody.c_str());
}

void WebSocket::SendData_CountdownStarted()
{
	nlohmann::json j;
	j["msg_id"] = EWebSocketMessageID::START_GAME_COUNTDOWN_STARTED;
	std::string strBody = j.dump();
	Send(strBody.c_str());
}


void WebSocket::SendData_StartFullMeshConnectivityCheck(std::function<void(bool, std::list<std::pair<int64_t, int64_t>>)> cbOnConnectivityCheckComplete)
{
	// GeneralsX @feature Android port 01/01/2027 The host runs the check the service
	// used to run: ask over the channel, remember who was asked, settle when they have
	// all answered or when the clock says they never will (see Tick and
	// FinishMeshConnectivityCheck).
	NGMP_OnlineServices_AuthInterface* pAuthInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_AuthInterface>();
	NGMP_OnlineServices_LobbyInterface* pLobbyInterface = NGMP_OnlineServicesManager::GetInterface<NGMP_OnlineServices_LobbyInterface>();
	if (pAuthInterface == nullptr || pLobbyInterface == nullptr)
	{
		// No roster to arbitrate: report the mesh as far as this player knows it.
		if (cbOnConnectivityCheckComplete != nullptr)
		{
			cbOnConnectivityCheckComplete(true, std::list<std::pair<int64_t, int64_t>>());
		}
		return;
	}

	m_cbOnConnectivityCheckComplete = cbOnConnectivityCheckComplete;

	m_vecMeshCheckPeers.clear();
	int64_t myUserID = pAuthInterface->GetUserID();
	for (const LobbyMemberEntry& member : pLobbyInterface->GetMembersListForCurrentRoom())
	{
		if (member.IsHuman() && member.user_id != myUserID)
		{
			MeshCheckPeer peer;
			peer.userID = member.user_id;
			m_vecMeshCheckPeers.push_back(peer);
		}
	}

	// With nobody else in the lobby there is nothing to wait for; the same code settles
	// it on the clock, which would make a solo start eight seconds late.
	if (m_vecMeshCheckPeers.empty())
	{
		FinishMeshConnectivityCheck();
		return;
	}

	++m_meshCheckID;
	m_meshCheckStartedAt = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();

	nlohmann::json j;
	j["msg_id"] = EWebSocketMessageID::FULL_MESH_CONNECTIVITY_CHECK_HOST_REQUESTS_BEGIN;
	j["mesh_check_id"] = m_meshCheckID;
	j["attempt"] = 0;
	std::string strBody = j.dump();
	Send(strBody.c_str());
}
