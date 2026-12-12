// TexStudio updates: every time the client starts (and when the support button is clicked) the editor downloads
// texstudio_update.json from ed_update_url, compares the listed files with the installed ones and, when some are changed
// or missing, asks whether to update. Updating downloads only those files, puts them in place and restarts.
//
// texstudio_update.json:
// {
//   "version": "1.2",
//   "files": [{"path": "texstudio.exe", "sha256": "..."}, {"path": "data/editor/foo.png", "sha256": "..."}],
//   "remove": ["old.dll"]
// }
// Each file is downloaded from ed_update_url + "/" + its path.
#include "editor.h"

#include <base/fs.h>
#include <base/hash_ctxt.h>
#include <base/io.h>
#include <base/log.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/client.h>
#include <engine/engine.h>
#include <engine/external/json-parser/json.h>
#include <engine/http.h>
#include <engine/shared/config.h>
#include <engine/shared/jobs.h>
#include <engine/shared/json.h>
#include <engine/storage.h>

#include <ctime>
#include <string>
#include <vector>

static constexpr const char *UPDATE_CHECKED_FILE = "editor/update_checked.txt";
static constexpr const char *UPDATE_MANIFEST = "texstudio_update.json";

namespace
{
struct SUpdateFile
{
	std::string m_Path;
	SHA256_DIGEST m_Sha256;
	std::string m_Url; // where it is downloaded from (a release file), empty: next to the update list
};

// compares the listed files with the installed ones, in a worker thread
class CUpdateHashJob : public IJob
{
public:
	std::vector<SUpdateFile> m_vFiles;
	std::vector<std::string> m_vAbsolutePaths;
	std::vector<int> m_vChanged;

protected:
	void Run() override
	{
		for(size_t i = 0; i < m_vFiles.size(); i++)
		{
			bool Same = false;
			if(IOHANDLE File = io_open(m_vAbsolutePaths[i].c_str(), IOFLAG_READ))
			{
				SHA256_CTX Ctx;
				sha256_init(&Ctx);
				static thread_local unsigned char s_aBuf[64 * 1024];
				while(const unsigned Read = io_read(File, s_aBuf, sizeof(s_aBuf)))
					sha256_update(&Ctx, s_aBuf, Read);
				io_close(File);
				Same = sha256_finish(&Ctx) == m_vFiles[i].m_Sha256;
			}
			if(!Same)
				m_vChanged.push_back(i);
		}
	}
};

enum
{
	UPDATE_IDLE,
	UPDATE_MANIFEST_DOWNLOAD,
	UPDATE_HASHING,
	UPDATE_ASK,
	UPDATE_DOWNLOADING,
	UPDATE_MESSAGE,
	UPDATE_READY, // downloaded: asks to restart
	UPDATE_INSTALLING, // the maps are saved, then the new files go in place and TexStudio restarts
};
} // namespace

static int s_UpdateState = UPDATE_IDLE;
static bool s_UpdateManual = false;
static std::shared_ptr<IHttpRequest> s_pUpdateRequest;
static std::shared_ptr<CUpdateHashJob> s_pUpdateHashJob;
static std::vector<SUpdateFile> s_vUpdateFiles; // the changed or missing files
static std::vector<std::string> s_vUpdateRemove;
static size_t s_UpdateNext = 0;
static int s_UpdateTries = 0; // tries of the file being downloaded
static double s_UpdateRetryTime = 0.0;
static constexpr const char *UPDATE_VERSION_FILE = "texstudio_version.txt"; // the installed version, next to texstudio.exe
static constexpr const char *UPDATE_LOCATION_FILE = "texstudio_location.txt"; // in the DDNet folder: where TexStudio is

// before updating, every changed map is saved (one never saved goes to maps/unnamed_<time>.map) and the open one is
// opened again after the restart
void CEditor::SaveMapsForUpdate()
{
	const auto ErrorHandler = [](const char *pMessage) { log_error("texstudio", "update: %s", pMessage); };
	char aTime[64];
	str_timestamp(aTime, sizeof(aTime));
	int Unnamed = 0;
	for(const auto &pMap : m_vpMaps)
	{
		if(!pMap->m_Modified)
			continue;
		if(!pMap->m_ValidSaveFilename || !pMap->m_aFilename[0])
		{
			if(Unnamed++ == 0)
				str_format(pMap->m_aFilename, sizeof(pMap->m_aFilename), "maps/unnamed_%s.map", aTime);
			else
				str_format(pMap->m_aFilename, sizeof(pMap->m_aFilename), "maps/unnamed_%s_%d.map", aTime, Unnamed);
		}
		if(IsSaving(pMap->m_aFilename) || !pMap->Save(pMap->m_aFilename, ErrorHandler))
			continue;
		pMap->m_ValidSaveFilename = true;
		pMap->m_Modified = false;
	}
	if(Map()->m_ValidSaveFilename && Map()->m_aFilename[0])
		str_copy(g_Config.m_EdLastSavedMap, Map()->m_aFilename);
	UpdateMapDisplayNames();
}
static char s_aUpdateVersion[64] = "";
static char s_aUpdateMessage[256] = "";
static SPopupMenuId s_UpdatePopupId;
static bool s_UpdatePopupShown = false;

static bool UpdatePathAllowed(const char *pPath)
{
	return pPath && pPath[0] && fs_is_relative_path(pPath) && !str_find(pPath, "..") && !str_find(pPath, ":") && pPath[0] != '/' && pPath[0] != '\\';
}

// GitHub's raw files are cached for minutes (also with a query added): when ed_update_url is a raw.githubusercontent.com
// branch, the update list comes from the GitHub API and the files from the release tag "v<version>", which is never stale
static const char *const RAW_GITHUB = "https://raw.githubusercontent.com/";
static bool UpdateGithubRepo(char *pRepo, int RepoSize)
{
	const char *pRest = str_startswith(g_Config.m_EdUpdateUrl, RAW_GITHUB);
	if(!pRest)
		return false;
	// owner/repo/branch/
	const char *pSlash = str_find(pRest, "/");
	if(!pSlash || !(pSlash = str_find(pSlash + 1, "/")))
		return false;
	str_truncate(pRepo, RepoSize, pRest, pSlash - pRest);
	return true;
}

static void UpdateUrl(char *pBuf, int BufSize, const char *pFile)
{
	static const char s_aHex[] = "0123456789ABCDEF";
	char aRepo[256];
	if(s_aUpdateVersion[0] && UpdateGithubRepo(aRepo, sizeof(aRepo)))
		str_format(pBuf, BufSize, "%s%s/v%s/", RAW_GITHUB, aRepo, s_aUpdateVersion);
	else
		str_copy(pBuf, g_Config.m_EdUpdateUrl, BufSize);
	const int Len = str_length(pBuf);
	if(Len > 0 && pBuf[Len - 1] != '/')
		str_append(pBuf, "/", BufSize);
	char aEncoded[1024];
	int w = 0;
	for(const char *p = pFile; *p && w < (int)sizeof(aEncoded) - 4; p++)
	{
		const unsigned char c = *p;
		if((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~' || c == '/')
			aEncoded[w++] = c;
		else
		{
			aEncoded[w++] = '%';
			aEncoded[w++] = s_aHex[c >> 4];
			aEncoded[w++] = s_aHex[c & 15];
		}
	}
	aEncoded[w] = '\0';
	str_append(pBuf, aEncoded, BufSize);
}

// TexStudio synced with Syncthing between PCs: while texstudio.exe runs, Syncthing can't replace it and keeps the new
// one as "~syncthing~texstudio.exe.tmp". The PC that builds it also writes texstudio.exe.sha256 (its hash). When the
// tmp file is whole (same hash) the update button (and the start, and a check every 30 s) offers to use it: the running
// program is renamed to texstudio.exe.old, the tmp file becomes texstudio.exe, TexStudio restarts.
static constexpr const char *SYNC_TMP_EXE = "~syncthing~texstudio.exe.tmp";
static constexpr const char *SYNC_EXE_HASH = "texstudio.exe.sha256";
static bool s_SyncedExe = false; // the update ready is the synced program (not downloaded files)
static bool s_SyncedLater = false; // "Later" was pressed: no more asking by itself, the update button still asks

static bool FileSha256(const char *pAbsolutePath, SHA256_DIGEST *pDigest)
{
	IOHANDLE File = io_open(pAbsolutePath, IOFLAG_READ);
	if(!File)
		return false;
	SHA256_CTX Ctx;
	sha256_init(&Ctx);
	static unsigned char s_aBuf[64 * 1024];
	while(const unsigned Read = io_read(File, s_aBuf, sizeof(s_aBuf)))
		sha256_update(&Ctx, s_aBuf, Read);
	io_close(File);
	*pDigest = sha256_finish(&Ctx);
	return true;
}

// the tmp file of Syncthing is whole and newer than the running program
static bool SyncedExeReady(IStorage *pStorage)
{
	char aTmp[IO_MAX_PATH_LENGTH], aHashFile[IO_MAX_PATH_LENGTH], aExe[IO_MAX_PATH_LENGTH];
	pStorage->GetBinaryPathAbsolute(SYNC_TMP_EXE, aTmp, sizeof(aTmp));
	if(!fs_is_file(aTmp))
		return false;
	// hashing 18 MB takes a moment: only again when the tmp file changed
	static int64_t s_LastSize = -1;
	static time_t s_LastModified = 0;
	static bool s_LastReady = false;
	time_t Created, Modified;
	int64_t Size = -1;
	if(IOHANDLE File = io_open(aTmp, IOFLAG_READ))
	{
		Size = io_length(File);
		io_close(File);
	}
	if(fs_file_time(aTmp, &Created, &Modified) != 0)
		Modified = 0;
	if(Size == s_LastSize && Modified == s_LastModified)
		return s_LastReady;
	s_LastSize = Size;
	s_LastModified = Modified;
	s_LastReady = false;
	pStorage->GetBinaryPathAbsolute(SYNC_EXE_HASH, aHashFile, sizeof(aHashFile));
	char aWanted[SHA256_MAXSTRSIZE] = "";
	if(IOHANDLE File = io_open(aHashFile, IOFLAG_READ))
	{
		const unsigned Read = io_read(File, aWanted, sizeof(aWanted) - 1);
		aWanted[Read] = '\0';
		io_close(File);
	}
	str_utf8_trim_right(aWanted);
	SHA256_DIGEST Tmp, Running;
	if(!aWanted[0] || !FileSha256(aTmp, &Tmp))
		return false;
	char aTmpHash[SHA256_MAXSTRSIZE];
	sha256_str(Tmp, aTmpHash, sizeof(aTmpHash));
	if(str_comp_nocase(aTmpHash, aWanted) != 0)
		return false; // still downloading (or an older one)
	pStorage->GetBinaryPathAbsolute("texstudio.exe", aExe, sizeof(aExe));
	if(FileSha256(aExe, &Running) && Running == Tmp)
		return false; // already this one
	s_LastReady = true;
	return true;
}

static void UpdateMessage(bool Show, const char *pMessage)
{
	str_copy(s_aUpdateMessage, pMessage);
	s_UpdateState = Show ? UPDATE_MESSAGE : UPDATE_IDLE;
	s_UpdatePopupShown = false;
	if(!Show)
		log_info("texstudio", "update: %s", pMessage);
}

void CEditor::CheckTexStudioUpdate(bool Manual)
{
	if(s_UpdateState == UPDATE_MANIFEST_DOWNLOAD || s_UpdateState == UPDATE_HASHING || s_UpdateState == UPDATE_DOWNLOADING || s_UpdateState == UPDATE_INSTALLING)
		return;
	s_UpdateManual = Manual;
	if(SyncedExeReady(Storage()))
	{
		// the new program came with Syncthing and waits next to the running one
		s_SyncedExe = true;
		str_copy(s_aUpdateVersion, "(synced)");
		s_UpdateState = UPDATE_READY;
		s_UpdatePopupShown = false;
		return;
	}
	if(IOHANDLE File = Storage()->OpenFile(UPDATE_CHECKED_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE))
	{
		char aTime[32];
		str_format(aTime, sizeof(aTime), "%lld\n", (long long)std::time(nullptr));
		io_write(File, aTime, str_length(aTime));
		io_close(File);
	}
	if(!g_Config.m_EdUpdateUrl[0])
	{
		UpdateMessage(Manual, "TexStudio updates are not set up yet: there is no update address (ed_update_url).");
		return;
	}
	char aUrl[1024], aRepo[256];
	s_aUpdateVersion[0] = '\0';
	const bool Github = UpdateGithubRepo(aRepo, sizeof(aRepo));
	if(Github)
		str_format(aUrl, sizeof(aUrl), "https://api.github.com/repos/%s/contents/%s", aRepo, UPDATE_MANIFEST);
	else
		UpdateUrl(aUrl, sizeof(aUrl), UPDATE_MANIFEST);
	std::shared_ptr<IHttpRequest> pRequest = HttpGet(aUrl);
	if(Github)
		pRequest->HeaderString("Accept", "application/vnd.github.raw");
	pRequest->Timeout(CTimeout{10000, 0, 500, 10});
	pRequest->MaxResponseSize(4 * 1024 * 1024);
	pRequest->LogProgress(HTTPLOG::FAILURE);
	s_pUpdateRequest = pRequest;
	Kernel()->RequestInterface<IHttp>()->Run(s_pUpdateRequest);
	s_UpdateState = UPDATE_MANIFEST_DOWNLOAD;
}

static CUi::EPopupMenuFunctionResult PopupTexStudioUpdate(void *pContext, CUIRect View, bool Active)
{
	CEditor *pEditor = static_cast<CEditor *>(pContext);
	CUIRect Text, Buttons, Left, Right;
	View.HSplitBottom(18.0f, &Text, &Buttons);
	char aText[512];
	if(s_UpdateState == UPDATE_ASK)
	{
		str_format(aText, sizeof(aText), "A new TexStudio version%s%s is out. Download it? You can keep working while it downloads.",
			s_aUpdateVersion[0] ? " " : "", s_aUpdateVersion);
		pEditor->Ui()->DoLabel(&Text, aText, 10.0f, TEXTALIGN_TL, {.m_MaxWidth = Text.w});
		Buttons.VSplitMid(&Left, &Right, 6.0f);
		static int s_NotNow = 0, s_Download = 0;
		if(pEditor->DoButton_Editor(&s_NotNow, "Not now", 0, &Left, BUTTONFLAG_LEFT, nullptr))
		{
			s_UpdateState = UPDATE_IDLE;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->DoButton_Editor(&s_Download, "Download", 0, &Right, BUTTONFLAG_LEFT, nullptr))
		{
			s_UpdateNext = 0;
			s_UpdateTries = 0;
			s_pUpdateRequest = nullptr;
			s_UpdateState = UPDATE_DOWNLOADING;
		}
		return CUi::POPUP_KEEP_OPEN;
	}
	if(s_UpdateState == UPDATE_READY)
	{
		if(s_SyncedExe)
			str_copy(aText, "A new TexStudio came with Syncthing. Restart and update now? Your open maps are saved, TexStudio closes, updates and opens again.");
		else
			str_format(aText, sizeof(aText), "TexStudio%s%s is downloaded. Restart and update now? Your open maps are saved, TexStudio closes, updates and opens again.",
				s_aUpdateVersion[0] ? " " : "", s_aUpdateVersion);
		pEditor->Ui()->DoLabel(&Text, aText, 10.0f, TEXTALIGN_TL, {.m_MaxWidth = Text.w});
		Buttons.VSplitMid(&Left, &Right, 6.0f);
		static int s_Later = 0, s_Restart = 0;
		if(pEditor->DoButton_Editor(&s_Later, "Later", 0, &Left, BUTTONFLAG_LEFT, nullptr))
		{
			s_UpdateState = UPDATE_IDLE; // the update button finds the downloaded files again
			s_SyncedLater |= s_SyncedExe;
			s_SyncedExe = false;
			return CUi::POPUP_CLOSE_CURRENT;
		}
		if(pEditor->DoButton_Editor(&s_Restart, "Restart and update", 0, &Right, BUTTONFLAG_LEFT, nullptr))
		{
			pEditor->SaveMapsForUpdate();
			s_UpdateState = UPDATE_INSTALLING;
		}
		return CUi::POPUP_KEEP_OPEN;
	}
	if(s_UpdateState == UPDATE_INSTALLING)
	{
		pEditor->Ui()->DoLabel(&Text, "Saving the maps and updating TexStudio...", 10.0f, TEXTALIGN_TL, {.m_MaxWidth = Text.w});
		return CUi::POPUP_KEEP_OPEN;
	}
	if(s_UpdateState == UPDATE_DOWNLOADING)
	{
		const size_t Index = std::min(s_UpdateNext, s_vUpdateFiles.size());
		str_format(aText, sizeof(aText), "Downloading TexStudio%s%s: file %d of %d (%d%%)\n%s", s_aUpdateVersion[0] ? " " : "", s_aUpdateVersion, (int)Index, (int)s_vUpdateFiles.size(),
			s_pUpdateRequest ? s_pUpdateRequest->Progress() : 0, Index > 0 ? s_vUpdateFiles[Index - 1].m_Path.c_str() : "");
		pEditor->Ui()->DoLabel(&Text, aText, 10.0f, TEXTALIGN_TL, {.m_MaxWidth = Text.w});
		return CUi::POPUP_KEEP_OPEN;
	}
	pEditor->Ui()->DoLabel(&Text, s_aUpdateMessage, 10.0f, TEXTALIGN_TL, {.m_MaxWidth = Text.w});
	static int s_Ok = 0;
	if(pEditor->DoButton_Editor(&s_Ok, "OK", 0, &Buttons, BUTTONFLAG_LEFT, nullptr))
	{
		s_UpdateState = UPDATE_IDLE;
		return CUi::POPUP_CLOSE_CURRENT;
	}
	return CUi::POPUP_KEEP_OPEN;
}

// TexStudio's version for the start menu and the updates button: the installed version (texstudio_version.txt, written
// by the installer and the updater) and when the program file was made, as "2026.12.01.1830"
const char *TexStudioVersionText(IStorage *pStorage)
{
	static char s_aText[128] = "";
	if(s_aText[0])
		return s_aText;
	char aInstalled[64] = "";
	char aPath[IO_MAX_PATH_LENGTH];
	if(IOHANDLE File = io_open(pStorage->GetBinaryPathAbsolute(UPDATE_VERSION_FILE, aPath, sizeof(aPath)), IOFLAG_READ))
	{
		const unsigned Read = io_read(File, aInstalled, sizeof(aInstalled) - 1);
		aInstalled[Read] = '\0';
		io_close(File);
		str_utf8_trim_right(aInstalled);
	}
	char aBuild[32] = "";
	for(const char *pExe : {"texstudio.exe", "DDNet.exe", "texstudio", "DDNet"})
	{
		time_t Created, Modified;
		if(fs_file_time(pStorage->GetBinaryPathAbsolute(pExe, aPath, sizeof(aPath)), &Created, &Modified) == 0)
		{
			str_timestamp_ex(Modified, aBuild, sizeof(aBuild), "%Y.%m.%d.%H%M");
			break;
		}
	}
	if(aInstalled[0] && aBuild[0] && str_comp(aInstalled, aBuild) != 0)
		str_format(s_aText, sizeof(s_aText), "TexStudio %s (build %s)", aInstalled, aBuild);
	else
		str_format(s_aText, sizeof(s_aText), "TexStudio %s", aInstalled[0] ? aInstalled : (aBuild[0] ? aBuild : "(version unknown)"));
	return s_aText;
}

void CEditor::HandleTexStudioUpdate()
{
	// every time the client starts (once a day was not enough: all installed copies share the user folder, so one
	// copy's check kept the others from checking for a day)
	static bool s_Started = false;
	if(!s_Started)
	{
		s_Started = true;
		// the program of the last update, renamed while it was running
		Storage()->RemoveBinaryFile("texstudio.exe.old");
		// the folder of this TexStudio, in the DDNet folder: the installer installs the new version there
		char aDir[IO_MAX_PATH_LENGTH];
		Storage()->GetBinaryPathAbsolute(UPDATE_VERSION_FILE, aDir, sizeof(aDir));
		if(fs_parent_dir(aDir) == 0)
			if(IOHANDLE File = Storage()->OpenFile(UPDATE_LOCATION_FILE, IOFLAG_WRITE, IStorage::TYPE_SAVE))
			{
				io_write(File, aDir, str_length(aDir));
				io_close(File);
			}
		if(g_Config.m_EdUpdateUrl[0])
			CheckTexStudioUpdate(false);
	}

	// a synced program may arrive while TexStudio runs
	{
		static int64_t s_NextSyncCheck = 0;
		if(s_UpdateState == UPDATE_IDLE && !s_SyncedLater && time_get() >= s_NextSyncCheck)
		{
			s_NextSyncCheck = time_get() + 30 * time_freq();
			if(SyncedExeReady(Storage()))
				CheckTexStudioUpdate(false);
		}
	}

	if(s_UpdateState == UPDATE_MANIFEST_DOWNLOAD && s_pUpdateRequest && s_pUpdateRequest->Done())
	{
		if(s_pUpdateRequest->State() != EHttpState::DONE)
		{
			UpdateMessage(s_UpdateManual, "Could not check for TexStudio updates: the update address can't be reached.");
			s_pUpdateRequest = nullptr;
			return;
		}
		unsigned char *pData = nullptr;
		size_t Length = 0;
		s_pUpdateRequest->Result(&pData, &Length);
		json_value *pJson = JsonParse((const json_char *)pData, Length);
		s_pUpdateRequest = nullptr;
		std::vector<SUpdateFile> vFiles;
		s_vUpdateRemove.clear();
		s_aUpdateVersion[0] = '\0';
		if(pJson && pJson->type == json_object)
		{
			if(const char *pVersion = json_string_get(json_object_get(pJson, "version")))
				str_copy(s_aUpdateVersion, pVersion);
			const json_value *pFiles = json_object_get(pJson, "files");
			for(int i = 0; pFiles && pFiles->type == json_array && i < json_array_length(pFiles); i++)
			{
				const json_value *pFile = json_array_get(pFiles, i);
				const char *pPath = json_string_get(json_object_get(pFile, "path"));
				const char *pSha = json_string_get(json_object_get(pFile, "sha256"));
				SUpdateFile File;
				if(!UpdatePathAllowed(pPath) || !pSha || sha256_from_str(&File.m_Sha256, pSha) != 0)
				{
					log_error("texstudio", "update: skipping an invalid file in %s", UPDATE_MANIFEST);
					continue;
				}
				File.m_Path = pPath;
				const char *pFileUrl = json_string_get(json_object_get(pFile, "url"));
				if(pFileUrl && str_startswith(pFileUrl, "https://"))
					File.m_Url = pFileUrl;
				vFiles.push_back(File);
			}
			const json_value *pRemove = json_object_get(pJson, "remove");
			for(int i = 0; pRemove && pRemove->type == json_array && i < json_array_length(pRemove); i++)
			{
				const char *pPath = json_string_get(json_array_get(pRemove, i));
				char aPath[IO_MAX_PATH_LENGTH];
				if(UpdatePathAllowed(pPath) && fs_is_file(Storage()->GetBinaryPathAbsolute(pPath, aPath, sizeof(aPath))))
					s_vUpdateRemove.emplace_back(pPath);
			}
		}
		const bool Valid = pJson && pJson->type == json_object;
		json_value_free(pJson);
		if(!Valid)
		{
			UpdateMessage(s_UpdateManual, "Could not check for TexStudio updates: the update file is broken.");
			return;
		}
		// only a newer version asks: with the installed one the newest, nothing is said at start and the update
		// button says so (without a known installed version the files are compared)
		char aInstalled[64] = "";
		char aVersionPath[IO_MAX_PATH_LENGTH];
		if(IOHANDLE File = io_open(Storage()->GetBinaryPathAbsolute(UPDATE_VERSION_FILE, aVersionPath, sizeof(aVersionPath)), IOFLAG_READ))
		{
			const unsigned Read = io_read(File, aInstalled, sizeof(aInstalled) - 1);
			aInstalled[Read] = '\0';
			io_close(File);
			str_utf8_trim_right(aInstalled);
		}
		if(s_aUpdateVersion[0] && str_comp(aInstalled, s_aUpdateVersion) == 0)
		{
			char aMessage[128];
			str_format(aMessage, sizeof(aMessage), "TexStudio is up to date (version %s).", s_aUpdateVersion);
			UpdateMessage(s_UpdateManual, aMessage);
			return;
		}
		// a program built after the release (a test build put in place by hand or by Syncthing) is newer: the release
		// would be a step back. Release versions are times like the build time ("2026.11.29.0944"), so they compare
		// as text
		{
			char aBuild[32] = "";
			time_t Created, Modified;
			if(fs_file_time(Storage()->GetBinaryPathAbsolute("texstudio.exe", aVersionPath, sizeof(aVersionPath)), &Created, &Modified) == 0)
				str_timestamp_ex(Modified, aBuild, sizeof(aBuild), "%Y.%m.%d.%H%M");
			if(aBuild[0] && str_length(s_aUpdateVersion) == str_length(aBuild) && str_comp(aBuild, s_aUpdateVersion) >= 0)
			{
				char aMessage[192];
				str_format(aMessage, sizeof(aMessage), "Your TexStudio (build %s) is newer than the newest release (%s), so there is nothing to update.", aBuild, s_aUpdateVersion);
				UpdateMessage(s_UpdateManual, aMessage);
				return;
			}
		}
		s_pUpdateHashJob = std::make_shared<CUpdateHashJob>();
		for(const SUpdateFile &File : vFiles)
		{
			char aPath[IO_MAX_PATH_LENGTH];
			s_pUpdateHashJob->m_vAbsolutePaths.emplace_back(Storage()->GetBinaryPathAbsolute(File.m_Path.c_str(), aPath, sizeof(aPath)));
		}
		s_pUpdateHashJob->m_vFiles = std::move(vFiles);
		Engine()->AddJob(s_pUpdateHashJob);
		s_UpdateState = UPDATE_HASHING;
	}

	if(s_UpdateState == UPDATE_HASHING && s_pUpdateHashJob && s_pUpdateHashJob->Done())
	{
		s_vUpdateFiles.clear();
		if(s_pUpdateHashJob->State() == IJob::STATE_DONE)
			for(const int i : s_pUpdateHashJob->m_vChanged)
				s_vUpdateFiles.push_back(s_pUpdateHashJob->m_vFiles[i]);
		s_pUpdateHashJob = nullptr;
		if(s_vUpdateFiles.empty() && s_vUpdateRemove.empty())
			UpdateMessage(s_UpdateManual, "TexStudio is up to date.");
		else
		{
			s_UpdateState = UPDATE_ASK;
			s_UpdatePopupShown = false;
		}
	}

	if(s_UpdateState == UPDATE_DOWNLOADING)
	{
		if(s_pUpdateRequest && !s_pUpdateRequest->Done())
			return;
		if(s_pUpdateRequest && s_pUpdateRequest->State() != EHttpState::DONE && ++s_UpdateTries < 4)
		{
			// tried again a little later
			s_pUpdateRequest = nullptr;
			s_UpdateNext--;
			s_UpdateRetryTime = Client()->GlobalTime() + 3.0;
			return;
		}
		if(s_pUpdateRequest && s_pUpdateRequest->State() != EHttpState::DONE)
		{
			s_UpdateTries = 0;
			char aMessage[256];
			str_format(aMessage, sizeof(aMessage), "The TexStudio update failed while downloading %s. Nothing was changed.", s_vUpdateFiles[s_UpdateNext - 1].m_Path.c_str());
			s_pUpdateRequest = nullptr;
			UpdateMessage(true, aMessage);
			return;
		}
		if(s_pUpdateRequest)
			s_UpdateTries = 0; // downloaded
		if(Client()->GlobalTime() < s_UpdateRetryTime)
			return;
		if(s_UpdateNext < s_vUpdateFiles.size())
		{
			s_pUpdateRequest = nullptr;
			const SUpdateFile &File = s_vUpdateFiles[s_UpdateNext++];
			char aUrl[1024], aRelative[IO_MAX_PATH_LENGTH];
			if(!File.m_Url.empty())
				str_copy(aUrl, File.m_Url.c_str());
			else
				UpdateUrl(aUrl, sizeof(aUrl), File.m_Path.c_str());
			str_format(aRelative, sizeof(aRelative), "update/%s", File.m_Path.c_str());
			// TYPE_ABSOLUTE takes the path relative to the program folder (an absolute one was put after it twice)
			std::shared_ptr<IHttpRequest> pRequest = HttpGetFile(aUrl, Storage(), aRelative, IStorage::TYPE_ABSOLUTE);
			pRequest->ExpectSha256(File.m_Sha256);
			pRequest->LogProgress(HTTPLOG::FAILURE);
			s_pUpdateRequest = pRequest;
			Kernel()->RequestInterface<IHttp>()->Run(s_pUpdateRequest);
			return;
		}
		// all downloaded (into update/): asks to restart
		s_pUpdateRequest = nullptr;
		log_info("texstudio", "update: %s downloaded", s_aUpdateVersion);
		s_UpdateState = UPDATE_READY;
		s_UpdatePopupShown = false;
		return;
	}

	if(s_UpdateState == UPDATE_INSTALLING)
	{
		if(!m_WriterFinishJobs.empty())
			return; // the maps are still being saved
		if(Client()->EditorHasUnsavedData())
		{
			UpdateMessage(true, "A map could not be saved, so TexStudio was not updated. Save it, then update again.");
			return;
		}
		if(s_SyncedExe)
		{
			// the synced program: the running one to .old, Syncthing's tmp file in its place
			Storage()->RemoveBinaryFile("texstudio.exe.old");
			Storage()->RenameBinaryFile("texstudio.exe", "texstudio.exe.old");
			if(!Storage()->RenameBinaryFile(SYNC_TMP_EXE, "texstudio.exe"))
			{
				Storage()->RenameBinaryFile("texstudio.exe.old", "texstudio.exe");
				s_SyncedExe = false;
				UpdateMessage(true, "Could not put the synced TexStudio in place (Syncthing may be using the file). Try again in a moment.");
				return;
			}
			log_info("texstudio", "update: synced texstudio.exe in place, restarting");
			s_SyncedExe = false;
			s_UpdateState = UPDATE_IDLE;
			Client()->Restart();
			return;
		}
		// the old files (also the running texstudio.exe) are renamed to .old, the new ones go in place
		bool Success = true;
		for(const SUpdateFile &File : s_vUpdateFiles)
		{
			char aOld[IO_MAX_PATH_LENGTH], aNew[IO_MAX_PATH_LENGTH], aPath[IO_MAX_PATH_LENGTH];
			str_format(aOld, sizeof(aOld), "%s.old", File.m_Path.c_str());
			str_format(aNew, sizeof(aNew), "update/%s", File.m_Path.c_str());
			if(fs_is_file(Storage()->GetBinaryPathAbsolute(File.m_Path.c_str(), aPath, sizeof(aPath))))
			{
				Storage()->RemoveBinaryFile(aOld);
				Storage()->RenameBinaryFile(File.m_Path.c_str(), aOld);
			}
			if(!Storage()->RenameBinaryFile(aNew, File.m_Path.c_str()))
			{
				log_error("texstudio", "update: could not put %s in place", File.m_Path.c_str());
				Success = false;
			}
		}
		for(const std::string &Path : s_vUpdateRemove)
			Storage()->RemoveBinaryFile(Path.c_str());
		if(!Success)
			UpdateMessage(true, "The TexStudio update could not put all files in place. Close TexStudio and start it again.");
		else
		{
			log_info("texstudio", "update: files in place, restarting");
			s_UpdateState = UPDATE_IDLE;
			Client()->Restart();
		}
		return;
	}

	// the question, the progress and the messages are in one popup in the middle of the screen
	// (the download goes on with the popup closed; when it ends the popup comes back with the restart question)
	const bool Asking = s_UpdateState == UPDATE_ASK || s_UpdateState == UPDATE_MESSAGE || s_UpdateState == UPDATE_READY;
	if(Asking && !s_UpdatePopupShown && Ui()->IsPopupOpen(&s_UpdatePopupId))
		s_UpdatePopupShown = true; // the open update popup shows it (a second one made the message appear twice)
	else if(Asking && !s_UpdatePopupShown)
	{
		s_UpdatePopupShown = true;
		const CUIRect *pScreen = Ui()->Screen();
		constexpr float WIDTH = 360.0f, HEIGHT = 86.0f;
		Ui()->DoPopupMenu(&s_UpdatePopupId, pScreen->w / 2.0f - WIDTH / 2.0f, pScreen->h / 2.0f - HEIGHT / 2.0f, WIDTH, HEIGHT, this, PopupTexStudioUpdate);
	}
	// the popup closed with a click outside: not now
	else if(Asking && !Ui()->IsPopupOpen(&s_UpdatePopupId))
		s_UpdateState = UPDATE_IDLE;
}
