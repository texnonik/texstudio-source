/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "mem.h"

void mem_copy(void *dest, const void *source, size_t size)
{
	memcpy(dest, source, size);
}

void mem_move(void *dest, const void *source, size_t size)
{
	memmove(dest, source, size);
}

int mem_comp(const void *a, const void *b, size_t size)
{
	return memcmp(a, b, size);
}

bool mem_has_null(const void *block, size_t size)
{
	const unsigned char *bytes = (const unsigned char *)block;
	for(size_t i = 0; i < size; i++)
	{
		if(bytes[i] == 0)
		{
			return true;
		}
	}
	return false;
}

bool mem_is_null(const void *block, size_t size)
{
	const unsigned char *bytes = (const unsigned char *)block;
	for(size_t i = 0; i < size; i++)
	{
		if(bytes[i] != 0)
		{
			return false;
		}
	}
	return true;
}

// TexStudio: deferred save capture registry (see mem.h)
#include <cstdlib>
#include <map>
#include <mutex>
#include <vector>

namespace {
struct SCapture
{
	int m_Refs = 0;
	bool m_HandedOver = false; // the owner gave the buffer up; free it when the capture ends
	bool m_ArrayDelete = false;
};
std::mutex s_CaptureMutex;
std::map<const void *, std::vector<SCapture>> s_Captures;
} // namespace

void mem_capture_begin(const void *block)
{
	if(block == nullptr)
		return;
	const std::lock_guard<std::mutex> Lock(s_CaptureMutex);
	std::vector<SCapture> &vEntries = s_Captures[block];
	// a handed-over buffer at this address is a different allocation than a new capture of the same address
	if(vEntries.empty() || vEntries.back().m_HandedOver)
		vEntries.push_back(SCapture{});
	vEntries.back().m_Refs++;
}

void mem_capture_end(const void *block)
{
	if(block == nullptr)
		return;
	void *pFree = nullptr;
	bool ArrayDelete = false;
	{
		const std::lock_guard<std::mutex> Lock(s_CaptureMutex);
		const auto Found = s_Captures.find(block);
		if(Found == s_Captures.end())
			return;
		std::vector<SCapture> &vEntries = Found->second;
		for(size_t i = 0; i < vEntries.size(); i++)
		{
			if(vEntries[i].m_Refs <= 0)
				continue;
			if(--vEntries[i].m_Refs == 0)
			{
				// TexStudio: erase finished captures even when not handed over, else a later
				// mem_capture_release finds the stale entry and leaks the buffer forever
				if(vEntries[i].m_HandedOver)
				{
					pFree = const_cast<void *>(block);
					ArrayDelete = vEntries[i].m_ArrayDelete;
				}
				vEntries.erase(vEntries.begin() + i);
			}
			break;
		}
		if(vEntries.empty())
			s_Captures.erase(Found);
	}
	if(pFree != nullptr)
	{
		if(ArrayDelete)
			delete[] static_cast<unsigned char *>(pFree);
		else
			free(pFree);
	}
}

bool mem_capture_release(void *block, bool array_delete)
{
	if(block == nullptr)
		return true;
	const std::lock_guard<std::mutex> Lock(s_CaptureMutex);
	const auto Found = s_Captures.find(block);
	if(Found == s_Captures.end())
		return false;
	for(SCapture &Entry : Found->second)
	{
		if(Entry.m_Refs > 0 && !Entry.m_HandedOver)
		{
			Entry.m_HandedOver = true;
			Entry.m_ArrayDelete = array_delete;
			return true;
		}
	}
	// already handed over (capture still running): freeing again would be a double free.
	// A refs==0 entry is stale (capture already ended): forget it and let the caller free.
	bool HandedOver = false;
	for(const SCapture &Entry : Found->second)
		HandedOver |= Entry.m_HandedOver && Entry.m_Refs > 0;
	if(!HandedOver)
		s_Captures.erase(Found);
	return HandedOver;
}
