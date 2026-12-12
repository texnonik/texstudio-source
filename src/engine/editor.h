/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef ENGINE_EDITOR_H
#define ENGINE_EDITOR_H
#include "kernel.h"

class IEditor : public IInterface
{
	MACRO_INTERFACE("editor")
public:
	virtual void Init() = 0;
	virtual void OnUpdate() = 0;
	virtual void OnBackgroundUpdate() {} // TexStudio: every frame while the game (not the editor) is shown
	virtual void OnRender() = 0;
	virtual void OnActivate() = 0;
	virtual void OnWindowResize() = 0;
	virtual void OnClose() = 0;
	virtual void OnQuit() {} // TexStudio: before the client shuts down, while jobs still run
	virtual bool HasUnsavedData() const = 0;
	// TexStudio: if pAddress is the game server of a co-create server you are
	// connected to, its password is the co-create password you already entered
	// correctly (not rcon/admin) - fill pPassword and return true, so connecting
	// to the game server doesn't ask for the password again.
	virtual bool GamePasswordForAddress(const char *pAddress, char *pPassword, int PasswordSize) const { (void)pAddress; (void)pPassword; (void)PasswordSize; return false; }
	virtual bool HandleMapDrop(const char *pFilename, int StorageType) = 0;
	virtual bool Load(const char *pFilename, int StorageType) = 0;
	virtual bool Save(const char *pFilename) = 0;
	virtual void UpdateMentions() = 0;
	virtual void ResetMentions() = 0;
	virtual void OnIngameMoved() = 0;
	virtual void ResetIngameMoved() = 0;
};

extern IEditor *CreateEditor();
#endif
