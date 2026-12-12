#ifndef GAME_EDITOR_TEXSTUDIO_LANG_H
#define GAME_EDITOR_TEXSTUDIO_LANG_H

#include <string>
#include <unordered_map>
#include <vector>

class IStorage;

// TexStudio: the editor's texts in Russian (data/editor/russian.txt) while the game language is Russian
class CEditorLang
{
	struct SPiece
	{
		bool m_Spec; // a printf spec (%d, %s, ...) or literal text
		char m_Kind; // 'd' number, 'f' decimal, 's' any text, 'c' one char
		std::string m_Text;
	};
	struct STemplate
	{
		std::vector<SPiece> m_vEn;
		std::vector<SPiece> m_vRu;
		size_t m_Literal; // letters of literal text, more = tried first
	};

	std::unordered_map<std::string, std::string> m_Exact;
	std::vector<STemplate> m_vTemplates;
	std::unordered_map<std::string, std::string> m_Cache; // drawn text -> text to draw ("" = stays English)
	bool m_Loaded = false;

	static std::vector<SPiece> Parse(const std::string &Format);
	bool Match(const std::vector<SPiece> &vPieces, size_t Piece, const char *pText, std::vector<std::string> &vCaptures) const;
	bool Lookup(const char *pText, std::string &Out) const;

public:
	void Load(IStorage *pStorage);
	bool Active() const;
	// returns pText when there is no translation; the result stays valid at least until the next NewFrame
	const char *Translate(const char *pText);
	void NewFrame();
};

#endif
