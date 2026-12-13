#include "texstudio_lang.h"

#include <base/log.h>
#include <base/str.h>
#include <engine/shared/config.h>
#include <engine/storage.h>

#include <algorithm>

// Undo the C escapes the texts have in the source (\n, \", \\, \t)
static std::string Unescape(const std::string &In)
{
	std::string Out;
	for(size_t i = 0; i < In.size(); i++)
	{
		if(In[i] == '\\' && i + 1 < In.size())
		{
			char c = In[++i];
			Out += c == 'n' ? '\n' : c == 't' ? '\t' : c;
		}
		else
			Out += In[i];
	}
	return Out;
}

std::vector<CEditorLang::SPiece> CEditorLang::Parse(const std::string &Format)
{
	std::vector<SPiece> vPieces;
	std::string Literal;
	for(size_t i = 0; i < Format.size(); i++)
	{
		if(Format[i] != '%')
		{
			Literal += Format[i];
			continue;
		}
		size_t j = i + 1;
		if(j < Format.size() && Format[j] == '%')
		{
			Literal += '%';
			i = j;
			continue;
		}
		while(j < Format.size() && str_find("-+ 0#.123456789lhz", std::string(1, Format[j]).c_str()))
			j++;
		if(j >= Format.size())
		{
			Literal += Format.substr(i);
			break;
		}
		char Conv = Format[j];
		char Kind = (Conv == 'd' || Conv == 'i' || Conv == 'u' || Conv == 'x' || Conv == 'X') ? 'd' : (Conv == 'f' || Conv == 'g' || Conv == 'e') ? 'f' : Conv == 'c' ? 'c' : 's';
		if(!Literal.empty())
			vPieces.push_back({false, 0, Literal});
		Literal.clear();
		vPieces.push_back({true, Kind, ""});
		i = j;
	}
	if(!Literal.empty())
		vPieces.push_back({false, 0, Literal});
	return vPieces;
}

bool CEditorLang::Match(const std::vector<SPiece> &vPieces, size_t Piece, const char *pText, std::vector<std::string> &vCaptures) const
{
	if(Piece == vPieces.size())
		return *pText == '\0';
	const SPiece &P = vPieces[Piece];
	if(!P.m_Spec)
	{
		if(str_comp_num(pText, P.m_Text.c_str(), P.m_Text.size()) != 0)
			return false;
		return Match(vPieces, Piece + 1, pText + P.m_Text.size(), vCaptures);
	}
	// try every length of the value, shortest first
	size_t Len = str_length(pText);
	for(size_t n = 1; n <= Len; n++)
	{
		char c = pText[n - 1];
		if(P.m_Kind == 'c' && n > 1)
			break;
		if(P.m_Kind == 'd' && !((c >= '0' && c <= '9') || ((c == '-' || c == '+') && n == 1) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
			break;
		if(P.m_Kind == 'f' && !((c >= '0' && c <= '9') || c == '.' || ((c == '-' || c == '+') && n == 1)))
			break;
		vCaptures.emplace_back(pText, n);
		if(Match(vPieces, Piece + 1, pText + n, vCaptures))
			return true;
		vCaptures.pop_back();
	}
	return false;
}

void CEditorLang::Load(IStorage *pStorage)
{
	m_Loaded = true;
	m_Exact.clear();
	m_vTemplates.clear();
	m_Cache.clear();
	void *pData = nullptr;
	unsigned Size = 0;
	if(!pStorage->ReadFile("editor/russian.txt", IStorage::TYPE_ALL, &pData, &Size))
		return;
	std::string File((const char *)pData, Size);
	free(pData);

	// lines: English, then "== Russian"; lines starting with # are comments
	std::string En;
	size_t Pos = 0;
	while(Pos <= File.size())
	{
		size_t End = File.find('\n', Pos);
		if(End == std::string::npos)
			End = File.size();
		std::string Line = File.substr(Pos, End - Pos);
		Pos = End + 1;
		if(!Line.empty() && Line.back() == '\r')
			Line.pop_back();
		if(Line.empty() || Line[0] == '#')
			continue;
		if(Line.rfind("== ", 0) == 0)
		{
			if(En.empty())
				continue;
			std::string Ru = Unescape(Line.substr(3));
			std::string EnText = Unescape(En);
			En.clear();
			if(Ru.empty() || Ru == EnText)
				continue;
			m_Exact[EnText] = Ru;
			if(EnText.find('%') != std::string::npos)
			{
				STemplate T;
				T.m_vEn = Parse(EnText);
				T.m_vRu = Parse(Ru);
				auto Specs = [](const std::vector<SPiece> &v) { return std::count_if(v.begin(), v.end(), [](const SPiece &p) { return p.m_Spec; }); };
				if(Specs(T.m_vEn) == 0 || Specs(T.m_vEn) != Specs(T.m_vRu))
					continue;
				T.m_Literal = 0;
				for(const SPiece &p : T.m_vEn)
					if(!p.m_Spec)
						for(char c : p.m_Text)
							T.m_Literal += (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
				if(T.m_Literal >= 3)
					m_vTemplates.push_back(std::move(T));
			}
		}
		else
			En = Line;
	}
	std::stable_sort(m_vTemplates.begin(), m_vTemplates.end(), [](const STemplate &a, const STemplate &b) { return a.m_Literal > b.m_Literal; });
	log_info("editor", "Russian editor texts: %d", (int)m_Exact.size());
}

bool CEditorLang::Active() const
{
	return str_find_nocase(g_Config.m_ClLanguagefile, "russian") != nullptr;
}

bool CEditorLang::Lookup(const char *pText, std::string &Out) const
{
	auto It = m_Exact.find(pText);
	if(It != m_Exact.end())
	{
		Out = It->second;
		return true;
	}
	std::vector<std::string> vCaptures;
	for(const STemplate &T : m_vTemplates)
	{
		vCaptures.clear();
		if(!Match(T.m_vEn, 0, pText, vCaptures))
			continue;
		Out.clear();
		size_t c = 0;
		for(const SPiece &p : T.m_vRu)
		{
			if(!p.m_Spec)
			{
				Out += p.m_Text;
				continue;
			}
			const std::string &Value = vCaptures[c++];
			// a value is translated too when known, also when it is itself a filled-in template (shorter, so this ends)
			std::string Sub;
			Out += Value.size() < str_length(pText) && Lookup(Value.c_str(), Sub) && Sub.find('%') == std::string::npos ? Sub : Value;
		}
		return true;
	}
	// "Label: value" / "Label (value)" with only the label known
	for(const char *pSep : {": ", " ("})
	{
		const char *pFound = str_find(pText, pSep);
		if(!pFound)
			continue;
		auto ItLabel = m_Exact.find(std::string(pText, pFound - pText));
		if(ItLabel == m_Exact.end())
			continue;
		Out = ItLabel->second + pFound;
		return true;
	}
	return false;
}

const char *CEditorLang::Translate(const char *pText)
{
	if(!pText || !pText[0] || !Active() || m_Exact.empty())
		return pText;
	auto It = m_Cache.find(pText);
	if(It == m_Cache.end())
	{
		std::string Out;
		if(!Lookup(pText, Out))
			Out.clear();
		It = m_Cache.emplace(pText, Out).first;
	}
	return It->second.empty() ? pText : It->second.c_str();
}

void CEditorLang::NewFrame()
{
	if(m_Cache.size() > 20000)
		m_Cache.clear();
}
