// TexStudio undo history that stays after closing: the last 20 states of each map are saved in
// editor/history/<map name>/ (a copy when nothing changed for 5 seconds, at most once a minute, and when leaving the editor or closing the map,
// saved without showing it). Since there are more of them now, the last 50 are kept. When Ctrl+Z
// has nothing left to undo (after opening the map again), it opens the state before, step by step, and Ctrl+Y goes
// forward again.

#include "editor.h"

#include <base/io.h>
#include <base/log.h>
#include <base/str.h>
#include <base/time.h>

#include <ctime>

#include <engine/shared/config.h>
#include <engine/storage.h>

#include <algorithm>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

static constexpr int MAX_HISTORY_STATES = 50;
// a saved copy holds the whole map (big maps: hundreds of MB of images copied, the editor stops for seconds), so it is
// made only when nothing changed for a while, at most once a minute (it was a second after each undo step: freezes)
static constexpr float HISTORY_IDLE_TIME = 5.0f; // after the last change
static constexpr float HISTORY_MIN_INTERVAL = 60.0f;

static bool HistoryFolderOf(const char *pMapPath, char *pBuf, int Size)
{
	if(pMapPath[0] == '\0')
		return false;
	char aName[IO_MAX_PATH_LENGTH];
	str_copy(aName, fs_filename(pMapPath));
	if(str_endswith(aName, ".map"))
		aName[str_length(aName) - 4] = '\0';
	for(char *p = aName; *p; p++)
		if(*p == '/' || *p == '\\' || *p == ':')
			*p = '_';
	if(aName[0] == '\0')
		return false;
	str_format(pBuf, Size, "editor/history/%s", aName);
	return true;
}

static bool HistoryFolder(const CEditorMap *pMap, char *pBuf, int Size)
{
	return HistoryFolderOf(pMap->m_aFilename, pBuf, Size);
}

static int ListStatesCallback(const char *pName, int IsDir, int StorageType, void *pUser)
{
	if(!IsDir && str_endswith(pName, ".map"))
		static_cast<std::vector<std::string> *>(pUser)->emplace_back(pName);
	// a state still being written ("<state>.map.<n>.tmp", big maps take seconds): it counts already, as the newest
	else if(!IsDir && str_endswith(pName, ".tmp"))
	{
		const char *pMap = str_find(pName, ".map.");
		if(pMap)
			static_cast<std::vector<std::string> *>(pUser)->emplace_back(std::string(pName, pMap - pName + 4));
	}
	return 0;
}

static std::vector<std::string> ListStates(IStorage *pStorage, const char *pFolder)
{
	std::vector<std::string> vStates;
	pStorage->ListDirectory(IStorage::TYPE_SAVE, pFolder, ListStatesCallback, &vStates);
	std::sort(vStates.begin(), vStates.end()); // the names are dates, oldest first
	vStates.erase(std::unique(vStates.begin(), vStates.end()), vStates.end());
	return vStates;
}

// the note of a state: <state>.txt beside it, with what was changed since the state before (the undo actions)
static void NotePath(const char *pStatePath, char *pBuf, int Size)
{
	str_copy(pBuf, pStatePath, Size);
	if(str_endswith(pBuf, ".map"))
		pBuf[str_length(pBuf) - 4] = '\0';
	str_append(pBuf, ".txt", Size);
}

static void SaveNote(IStorage *pStorage, CEditorMap *pMap, const char *pStatePath)
{
	const auto &vpActions = pMap->m_EditorHistory.m_vpUndoActions;
	const std::shared_ptr<IEditorAction> pLast = pMap->m_pHistoryNoteAction.lock();
	size_t First = 0;
	if(pLast)
		for(size_t i = 0; i < vpActions.size(); i++)
			if(vpActions[i] == pLast)
				First = i + 1;
	pMap->m_pHistoryNoteAction = vpActions.empty() ? std::weak_ptr<IEditorAction>() : std::weak_ptr<IEditorAction>(vpActions.back());

	// newest first, the same action in a row counted once with xN
	std::string Note;
	int Shown = 0, Hidden = 0;
	for(size_t i = vpActions.size(); i-- > First;)
	{
		if(Shown >= 4)
		{
			Hidden++;
			continue;
		}
		int Same = 1;
		while(i > First && str_comp(vpActions[i - 1]->DisplayText(), vpActions[i]->DisplayText()) == 0)
		{
			i--;
			Same++;
		}
		if(!Note.empty())
			Note += ", ";
		Note += vpActions[i]->DisplayText();
		if(Same > 1)
			Note += " (" + std::to_string(Same) + " times)";
		Shown++;
	}
	if(Note.empty())
		Note = "changes not in the undo list (opened step or tool)";
	else if(Hidden > 0)
	{
		char aMore[64];
		str_format(aMore, sizeof(aMore), "  +%d more", Hidden);
		Note += aMore;
	}

	char aPath[IO_MAX_PATH_LENGTH];
	NotePath(pStatePath, aPath, sizeof(aPath));
	IOHANDLE File = pStorage->OpenFile(aPath, IOFLAG_WRITE, IStorage::TYPE_SAVE);
	if(!File)
		return;
	io_write(File, Note.c_str(), Note.size());
	io_close(File);
}

static void RemoveState(IStorage *pStorage, const char *pStatePath)
{
	pStorage->RemoveFile(pStatePath, IStorage::TYPE_SAVE);
	char aNote[IO_MAX_PATH_LENGTH];
	NotePath(pStatePath, aNote, sizeof(aNote));
	pStorage->RemoveFile(aNote, IStorage::TYPE_SAVE);
}

// saves the map as the newest state, returns its file name (empty when it could not be saved)
static std::string SaveState(CEditor *pEditor, CEditorMap *pMap, const char *pFolder, const std::vector<std::string> &vStates)
{
	char aDate[20];
	str_timestamp(aDate, sizeof(aDate));
	char aName[64];
	str_format(aName, sizeof(aName), "%s.map", aDate);
	// two states in the same second: the later one sorts after the first
	for(int k = 0; !vStates.empty() && std::find(vStates.begin(), vStates.end(), std::string(aName)) != vStates.end() && k < 26; k++)
		str_format(aName, sizeof(aName), "%s_%c.map", aDate, 'a' + k);
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/%s", pFolder, aName);
	if(pEditor->IsSaving(aPath))
		return "";
	pEditor->Storage()->CreateFolder("editor", IStorage::TYPE_SAVE);
	pEditor->Storage()->CreateFolder("editor/history", IStorage::TYPE_SAVE);
	pEditor->Storage()->CreateFolder(pFolder, IStorage::TYPE_SAVE);

	// saving does not change the map, keep its state anyway like the recovery copies do
	char aFilename[IO_MAX_PATH_LENGTH];
	str_copy(aFilename, pMap->m_aFilename);
	const bool ValidSaveFilename = pMap->m_ValidSaveFilename;
	const bool Modified = pMap->m_Modified;
	const bool ModifiedAuto = pMap->m_ModifiedAuto;
	const float LastSaveTime = pMap->m_LastSaveTime;
	const bool Saved = pMap->Save(aPath, [](const char *pErrorMessage) { log_error("editor/history", "%s", pErrorMessage); });
	if(Saved)
		SaveNote(pEditor->Storage(), pMap, aPath);
	str_copy(pMap->m_aFilename, aFilename);
	pMap->m_ValidSaveFilename = ValidSaveFilename;
	pMap->m_Modified = Modified;
	pMap->m_ModifiedAuto = ModifiedAuto;
	pMap->m_LastSaveTime = LastSaveTime;
	return Saved ? std::string(aName) : std::string();
}

void CEditor::UpdateHistorySnapshots(bool Now)
{
	// ed_save_history 0 (Settings > TexStudio): no copies while editing; Pack and Apply still keep one for their Ctrl+Z
	if(!g_Config.m_EdSaveHistory)
		return;
	if(!Now && (Ui()->MouseButton(0) || Ui()->MouseButton(1)))
		return;
	for(const auto &pOpenMap : m_vpMaps)
	{
		// TexStudio: no copies of a co-create map (its saved steps can't be loaded there, and copying a big map lagged)
		if(AnyCollabMap(pOpenMap.get()))
			continue;
		UpdateHistorySnapshot(pOpenMap.get(), Now);
	}
}

void CEditor::UpdateHistorySnapshot(CEditorMap *pMap, bool Now)
{
	const float Time = Client()->GlobalTime();
	if(pMap->m_LastModifiedTime < 0.0f || pMap->m_LastModifiedTime <= pMap->m_LastHistorySnapTime)
		return;
	if(!Now)
	{
		if(Time - pMap->m_LastModifiedTime < HISTORY_IDLE_TIME || (pMap->m_LastHistorySnapTime >= 0.0f && Time - pMap->m_LastHistorySnapTime < HISTORY_MIN_INTERVAL))
			return;
	}
	char aFolder[IO_MAX_PATH_LENGTH];
	if(!HistoryFolder(pMap, aFolder, sizeof(aFolder)))
		return;

	std::vector<std::string> vStates = ListStates(Storage(), aFolder);
	// a change after going back: the states that were after it are gone, like with the normal undo
	if(pMap->m_HistoryRestoreIndex >= 0 || pMap->m_HistoryForwardFromFile)
	{
		while((int)vStates.size() > pMap->m_HistoryRestoreIndex + 1)
		{
			char aOld[IO_MAX_PATH_LENGTH];
			str_format(aOld, sizeof(aOld), "%s/%s", aFolder, vStates.back().c_str());
			RemoveState(Storage(), aOld);
			vStates.pop_back();
		}
	}
	pMap->m_LastHistorySnapTime = Time;
	const std::string Name = SaveState(this, pMap, aFolder, vStates);
	if(Name.empty())
		return;
	pMap->m_HistoryRestoreIndex = -1; // a new change: going back starts again from the newest state
	pMap->m_HistoryForwardFromFile = false;

	// keep the last 20 (the one being written is not listed yet)
	while((int)vStates.size() >= MAX_HISTORY_STATES)
	{
		char aOld[IO_MAX_PATH_LENGTH];
		str_format(aOld, sizeof(aOld), "%s/%s", aFolder, vStates.front().c_str());
		RemoveState(Storage(), aOld);
		vStates.erase(vStates.begin());
	}
}

// before Pack / Apply: the map as it is now is kept (also right after opening it, when nothing changed yet), so Ctrl+Z
// comes back to it; the change made right after counts as newer, so it is kept too
void CEditor::SaveHistoryBefore(CEditorMap *pMap)
{
	if(pMap->m_LastHistorySnapTime >= 0.0f && pMap->m_LastModifiedTime <= pMap->m_LastHistorySnapTime)
		return; // kept as it is already
	if(pMap->m_LastModifiedTime < 0.0f)
		pMap->m_LastModifiedTime = Client()->GlobalTime();
	UpdateHistorySnapshot(pMap, true);
	pMap->m_LastHistorySnapTime -= 0.001f;
}

bool CEditor::LoadHistoryState(const char *pFolder, int Index)
{
	CEditorMap *pMap = Map();
	const std::vector<std::string> vStates = ListStates(Storage(), pFolder);
	if(Index < 0 || Index >= (int)vStates.size())
	{
		log_error("editor/history", "no saved state %d in '%s' (%d there)", Index, pFolder, (int)vStates.size());
		return false;
	}
	char aPath[IO_MAX_PATH_LENGTH];
	str_format(aPath, sizeof(aPath), "%s/%s", pFolder, vStates[Index].c_str());
	if(!Storage()->FileExists(aPath, IStorage::TYPE_SAVE))
	{
		// counted, but still being written
		ShowFileDialogError("That saved step is still being written. Press it again in a moment.");
		return false;
	}
	const auto &&ErrorHandler = [this](const char *pErrorMessage) {
		log_error("editor/history", "%s", pErrorMessage);
		ShowFileDialogError("%s", pErrorMessage);
	};
	Reset();
	std::unique_ptr<CEditorMap> pNewMap = std::make_unique<CEditorMap>(this);
	if(!pNewMap->Load(aPath, IStorage::TYPE_SAVE, ErrorHandler))
		return false;

	// the map stays the same file with the same view, only its content changes
	str_copy(pNewMap->m_aFilename, pMap->m_aFilename);
	pNewMap->m_ValidSaveFilename = pMap->m_ValidSaveFilename;
	str_copy(pNewMap->m_aAutosaveName, pMap->m_aAutosaveName);
	pNewMap->m_MapViewState = pMap->m_MapViewState;
	pNewMap->m_Modified = true;
	pNewMap->m_HistoryRestoreIndex = Index;
	pNewMap->m_HistoryFileBelow = pMap->m_HistoryFileBelow || pMap->m_HistoryForwardFromFile;
	pNewMap->m_LastHistorySnapTime = Client()->GlobalTime();
	m_vpMaps[m_SelectedMap] = std::move(pNewMap);
	UpdateMapDisplayNames();
	for(CEditorComponent &Component : m_vComponents)
		Component.OnMapLoad();
	return true;
}

static int ListFoldersCallback(const char *pName, int IsDir, int StorageType, void *pUser)
{
	if(IsDir && pName[0] != '.')
		static_cast<std::vector<std::string> *>(pUser)->emplace_back(pName);
	return 0;
}

// a map deleted in the file browser: its saved history goes too (the folder of that map name)
void CEditor::DeleteMapHistory(const char *pMapPath)
{
	char aFolder[IO_MAX_PATH_LENGTH];
	if(!HistoryFolderOf(pMapPath, aFolder, sizeof(aFolder)))
		return;
	int Removed = 0;
	for(const std::string &State : ListStates(Storage(), aFolder))
	{
		char aPath[IO_MAX_PATH_LENGTH];
		str_format(aPath, sizeof(aPath), "%s/%s", aFolder, State.c_str());
		RemoveState(Storage(), aPath);
		Removed++;
	}
	Storage()->RemoveFolder(aFolder, IStorage::TYPE_SAVE);
	if(Removed)
		log_info("editor/history", "Deleted %d saved states of the deleted map '%s'", Removed, pMapPath);
}

int CEditor::DeleteHistory(bool AllMaps)
{
	std::vector<std::string> vFolders;
	if(AllMaps)
	{
		std::vector<std::string> vNames;
		Storage()->ListDirectory(IStorage::TYPE_SAVE, "editor/history", ListFoldersCallback, &vNames);
		for(const std::string &Name : vNames)
			vFolders.push_back("editor/history/" + Name);
	}
	else
	{
		char aFolder[IO_MAX_PATH_LENGTH];
		if(!HistoryFolder(Map(), aFolder, sizeof(aFolder)))
			return 0;
		vFolders.emplace_back(aFolder);
	}
	int Removed = 0;
	for(const std::string &Folder : vFolders)
	{
		for(const std::string &State : ListStates(Storage(), Folder.c_str()))
		{
			char aPath[IO_MAX_PATH_LENGTH];
			str_format(aPath, sizeof(aPath), "%s/%s", Folder.c_str(), State.c_str());
			RemoveState(Storage(), aPath);
			Removed++;
		}
		Storage()->RemoveFolder(Folder.c_str(), IStorage::TYPE_SAVE);
	}
	// the open maps start again from their current state
	for(const auto &pOpenMap : m_vpMaps)
		if(AllMaps || pOpenMap.get() == Map())
		{
			pOpenMap->m_HistoryRestoreIndex = -1;
			pOpenMap->m_HistoryForwardFromFile = false;
		}
	return Removed;
}

// TexStudio: after Ctrl+Y from the map file (the saved steps were all newer than the file), Ctrl+Z comes back to the
// map file as it is saved
bool CEditor::LoadHistoryFile()
{
	CEditorMap *pMap = Map();
	const auto &&ErrorHandler = [this](const char *pErrorMessage) {
		log_error("editor/history", "%s", pErrorMessage);
		ShowFileDialogError("%s", pErrorMessage);
	};
	std::unique_ptr<CEditorMap> pNewMap = std::make_unique<CEditorMap>(this);
	const int StorageType = fs_is_relative_path(pMap->m_aFilename) ? IStorage::TYPE_ALL : IStorage::TYPE_ABSOLUTE;
	Reset();
	if(!pNewMap->Load(pMap->m_aFilename, StorageType, ErrorHandler))
		return false;
	str_copy(pNewMap->m_aFilename, pMap->m_aFilename);
	pNewMap->m_ValidSaveFilename = pMap->m_ValidSaveFilename;
	str_copy(pNewMap->m_aAutosaveName, pMap->m_aAutosaveName);
	pNewMap->m_MapViewState = pMap->m_MapViewState;
	pNewMap->m_HistoryRestoreIndex = -1;
	pNewMap->m_HistoryForwardFromFile = true; // Ctrl+Y goes to the first saved step again
	pNewMap->m_LastHistorySnapTime = Client()->GlobalTime();
	m_vpMaps[m_SelectedMap] = std::move(pNewMap);
	UpdateMapDisplayNames();
	for(CEditorComponent &Component : m_vComponents)
		Component.OnMapLoad();
	return true;
}

bool CEditor::UndoFromSnapshot()
{
	// TexStudio: on a co-create map a saved step would replace the map for everybody: only the normal undo there
	if(CollabOf(Map()) != nullptr && CollabOf(Map())->IsOnCollabMap())
	{
		ShowFileDialogError("On a co-create map Ctrl+Z / Ctrl+Y only undo your own changes (each person has their own); saved steps of the whole map can't be loaded there.");
		return false;
	}
	CEditorMap *pMap = Map();
	char aFolder[IO_MAX_PATH_LENGTH];
	if(!HistoryFolder(pMap, aFolder, sizeof(aFolder)))
		return false;
	std::vector<std::string> vStates = ListStates(Storage(), aFolder);
	if(pMap->m_HistoryForwardFromFile && pMap->m_LastModifiedTime <= pMap->m_LastHistorySnapTime)
	{
		// opened again after a crash as it was last saved: all saved states are newer
		ShowFileDialogError("No older saved steps of this map. Ctrl+Y goes forward to the unsaved steps.");
		return false;
	}
	int Target;
	if(pMap->m_HistoryRestoreIndex >= 0 && pMap->m_LastModifiedTime <= pMap->m_LastHistorySnapTime)
		Target = pMap->m_HistoryRestoreIndex - 1;
	else
	{
		// changes not kept yet: keep them first, so Ctrl+Y can come back to them
		if(pMap->m_LastModifiedTime > pMap->m_LastHistorySnapTime || vStates.empty())
		{
			if(pMap->m_HistoryRestoreIndex >= 0 || pMap->m_HistoryForwardFromFile)
				while((int)vStates.size() > pMap->m_HistoryRestoreIndex + 1)
				{
					char aOld[IO_MAX_PATH_LENGTH];
					str_format(aOld, sizeof(aOld), "%s/%s", aFolder, vStates.back().c_str());
					RemoveState(Storage(), aOld);
					vStates.pop_back();
				}
			const std::string Name = SaveState(this, pMap, aFolder, vStates);
			if(!Name.empty())
				vStates.push_back(Name);
		}
		Target = (int)vStates.size() - 2; // the newest state is what is open now
	}
	if(Target == -1 && pMap->m_HistoryFileBelow && pMap->m_HistoryRestoreIndex == 0)
		return LoadHistoryFile();
	if(Target < 0 || Target >= (int)vStates.size())
	{
		log_info("editor/history", "no older state: target %d of %d", Target, (int)vStates.size());
		ShowFileDialogError("No older saved steps of this map.");
		return false;
	}
	// the state just saved may still be being written, it is the newest and the target is older
	return LoadHistoryState(aFolder, Target);
}

std::vector<std::string> CEditor::HistoryStates()
{
	// read again at most every second, the History panel asks every frame
	static std::vector<std::string> s_vStates;
	static std::string s_Folder;
	static float s_LastRead = -10.0f;
	char aFolder[IO_MAX_PATH_LENGTH];
	if(!HistoryFolder(Map(), aFolder, sizeof(aFolder)))
		return {};
	const float Time = Client()->GlobalTime();
	if(s_Folder != aFolder || Time - s_LastRead > 1.0f || Time < s_LastRead)
	{
		s_vStates = ListStates(Storage(), aFolder);
		s_Folder = aFolder;
		s_LastRead = Time;
	}
	return s_vStates;
}

std::string CEditor::HistoryStateNote(const std::string &Name)
{
	// read once per state, the History panel asks every frame
	static std::map<std::string, std::string> s_Notes;
	char aFolder[IO_MAX_PATH_LENGTH];
	if(!HistoryFolder(Map(), aFolder, sizeof(aFolder)))
		return "";
	char aState[IO_MAX_PATH_LENGTH];
	str_format(aState, sizeof(aState), "%s/%s", aFolder, Name.c_str());
	const auto It = s_Notes.find(aState);
	if(It != s_Notes.end())
		return It->second;
	char aPath[IO_MAX_PATH_LENGTH];
	NotePath(aState, aPath, sizeof(aPath));
	char *pText = Storage()->ReadFileStr(aPath, IStorage::TYPE_SAVE);
	std::string Note = pText ? pText : "";
	free(pText);
	if(s_Notes.size() > 500)
		s_Notes.clear();
	s_Notes[aState] = Note;
	return Note;
}

bool CEditor::GoToHistoryState(int Index)
{
	CEditorMap *pMap = Map();
	char aFolder[IO_MAX_PATH_LENGTH];
	if(!HistoryFolder(pMap, aFolder, sizeof(aFolder)))
		return false;
	std::vector<std::string> vStates = ListStates(Storage(), aFolder);
	if(Index < 0 || Index >= (int)vStates.size())
		return false;
	// changes not kept yet are kept first as the newest step; after going back, the steps after the open one go,
	// like with the normal undo
	if(pMap->m_LastModifiedTime > pMap->m_LastHistorySnapTime)
	{
		if(pMap->m_HistoryRestoreIndex >= 0 || pMap->m_HistoryForwardFromFile)
			while((int)vStates.size() > pMap->m_HistoryRestoreIndex + 1)
			{
				char aOld[IO_MAX_PATH_LENGTH];
				str_format(aOld, sizeof(aOld), "%s/%s", aFolder, vStates.back().c_str());
				RemoveState(Storage(), aOld);
				vStates.pop_back();
			}
		if(Index >= (int)vStates.size())
		{
			ShowFileDialogError("The map was changed after going back, that step is gone.");
			return false;
		}
		SaveState(this, pMap, aFolder, vStates);
	}
	return LoadHistoryState(aFolder, Index);
}

int CEditor::HistoryAfterCrash()
{
	// the map is open as it was last saved; its states saved after that are the unsaved work, reached with Ctrl+Y
	CEditorMap *pMap = Map();
	char aFolder[IO_MAX_PATH_LENGTH];
	if(!HistoryFolder(pMap, aFolder, sizeof(aFolder)))
		return 0;
	const std::vector<std::string> vStates = ListStates(Storage(), aFolder);
	time_t Created = 0, Modified = 0;
	char aFileTime[64] = "";
	if(Storage()->RetrieveTimes(pMap->m_aFilename, IStorage::TYPE_SAVE, &Created, &Modified) ||
		Storage()->RetrieveTimes(pMap->m_aFilename, IStorage::TYPE_ABSOLUTE, &Created, &Modified))
		str_timestamp_ex(Modified, aFileTime, sizeof(aFileTime), TimestampFormat::NOSPACE);
	int Older = 0;
	for(const std::string &State : vStates)
		if(aFileTime[0] != '\0' && str_comp(State.c_str(), aFileTime) <= 0)
			Older++;
	const int Newer = (int)vStates.size() - Older;
	if(Newer <= 0)
		return 0;
	pMap->m_HistoryRestoreIndex = Older - 1;
	pMap->m_HistoryForwardFromFile = Older == 0;
	pMap->m_LastHistorySnapTime = Client()->GlobalTime();
	return Newer;
}

bool CEditor::RedoFromSnapshot()
{
	// TexStudio: on a co-create map a saved step would replace the map for everybody: only the normal undo there
	if(CollabOf(Map()) != nullptr && CollabOf(Map())->IsOnCollabMap())
	{
		ShowFileDialogError("On a co-create map Ctrl+Z / Ctrl+Y only undo your own changes (each person has their own); saved steps of the whole map can't be loaded there.");
		return false;
	}
	CEditorMap *pMap = Map();
	char aFolder[IO_MAX_PATH_LENGTH];
	if((pMap->m_HistoryRestoreIndex < 0 && !pMap->m_HistoryForwardFromFile) || !HistoryFolder(pMap, aFolder, sizeof(aFolder)))
		return false;
	if(pMap->m_LastModifiedTime > pMap->m_LastHistorySnapTime)
	{
		ShowFileDialogError("The map was changed after going back, there is nothing to redo.");
		return false;
	}
	const int Target = pMap->m_HistoryRestoreIndex + 1;
	if(Target >= (int)ListStates(Storage(), aFolder).size())
	{
		ShowFileDialogError("No newer saved steps of this map.");
		return false;
	}
	return LoadHistoryState(aFolder, Target);
}
