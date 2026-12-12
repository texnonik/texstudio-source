/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef ENGINE_SHARED_DATAFILE_H
#define ENGINE_SHARED_DATAFILE_H

#include "uuid_manager.h"

#include <base/hash.h>
#include <base/types.h>

#include <engine/storage.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

enum
{
	ITEMTYPE_EX = 0xFFFF,
};

/**
 * The data processor function is called after a particular data item is first successfully uncompressed.
 * The function can validate the data and return `std::make_pair(nullptr, 0)` on error or the original data
 * on success. The function can also replace the data and return a new data pointer and size. The new data
 * must be allocated with `malloc`. When returning different data or on errors, the original data must be
 * freed by the function using `free`.
 */
typedef std::function<std::pair<void *, size_t>(void *pData, size_t Size)> FDataProcessor;

// raw datafile access
class CDataFileReader
{
	class CDatafile *m_pDataFile = nullptr;

	int GetExternalItemType(int InternalType, CUuid *pUuid);
	int GetInternalItemType(int ExternalType);

public:
	~CDataFileReader();
	CDataFileReader &operator=(CDataFileReader &&Other);

	[[nodiscard]] bool Open(const char *pFullName, IStorage *pStorage, const char *pPath, int StorageType);
	[[nodiscard]] bool Open(IStorage *pStorage, const char *pPath, int StorageType);
	void Close();
	bool IsOpen() const;
	IOHANDLE File() const;

	int GetDataSize(int Index) const;
	void *GetData(int Index);
	void *GetDataSwapped(int Index); // makes sure that the data is 32bit LE ints when saved
	const char *GetDataString(int Index);
	void AddDataProcessor(int Index, FDataProcessor DataProcessor);
	void UnloadData(int Index);
	// TexStudio: staged map swap. Turn this (live) reader into the staged file without moving any
	// item/data addresses that other code points into: requires identical structure (same version,
	// item/data counts and item size, see EditorProtocol::DiffDatafiles). Item bytes are updated in
	// place, unchanged decompressed blocks are kept, changed blocks take the staged reader's already
	// decompressed buffers (the caller must have loaded them there), and the file handle, name, path
	// and hashes become the staged file's. Consumes the staged reader either way.
	bool AdoptStagedInPlace(CDataFileReader &&Staged, const std::vector<int> &vChangedData, const std::vector<int> &vChangedItems);
	// TexStudio: install an already decompressed (and data-processed) block, taking ownership of the
	// malloc'd buffer. Used to decompress staged map blocks in parallel background jobs (each job has
	// its own reader/file handle) and collect the results into one staged reader.
	bool SetLoadedData(int Index, void *pData, int Size);
	void *TakeLoadedData(int Index, int *pSize);
	int NumData() const;

	int GetItemSize(int Index) const;
	void *GetItem(int Index, int *pType = nullptr, int *pId = nullptr, CUuid *pUuid = nullptr);
	void GetType(int Type, int *pStart, int *pNum);
	int FindItemIndex(int Type, int Id);
	void *FindItem(int Type, int Id);
	bool OverrideItemData(int Index, const void *pData, size_t Size);
	int NumItems() const;

	const char *FullName() const;
	const char *BaseName() const;
	const char *Path() const;
	SHA256_DIGEST Sha256() const;
	unsigned Crc() const;
	int Size() const;
};

// write access
class CDataFileWriter
{
public:
	enum ECompressionLevel
	{
		COMPRESSION_DEFAULT,
		COMPRESSION_BEST,
		COMPRESSION_FAST, // TexStudio: co-create saves (big, mostly empty layers)
	};

private:
	class CDataInfo
	{
	public:
		void *m_pUncompressedData;
		int m_UncompressedSize;
		void *m_pCompressedData;
		int m_CompressedSize;
		ECompressionLevel m_CompressionLevel;
		std::string m_CacheKey; // TexStudio: with m_CacheCompression: content key (compressed bytes reused when it is the same)
		// TexStudio: deferred capture: the data is only referenced here and is hashed/copied/compressed in
		// Finish() on the background job, so saving a big map does not stop the editor thread. The keep-alive
		// holds the owning layer/image/sound; mem_capture_* keeps the buffer itself alive across a resize/free.
		const void *m_pDeferredData = nullptr;
		std::shared_ptr<const void> m_pKeepAlive;
		bool m_Zeros = false; // TexStudio: a block of zero bytes (the empty tiles of tele/speedup/... layers)
		bool m_TileFixup = false; // TexStudio: rewrite CTile flags while capturing (what PrepareForSave did)
		bool m_HasTileFlags = false;
		unsigned char m_aTileFlags[256] = {};
	};

	class CItemInfo
	{
	public:
		int m_Type;
		int m_Id;
		int m_Size;
		int m_Next;
		int m_Prev;
		void *m_pData;
	};

	class CItemTypeInfo
	{
	public:
		int m_Num = 0;
		int m_First = -1;
		int m_Last = -1;
	};

	class CExtendedItemType
	{
	public:
		int m_Type;
		CUuid m_Uuid;
	};

	IOHANDLE m_File;
	std::map<uint16_t, CItemTypeInfo, std::less<>> m_ItemTypes; // item types must be sorted in ascending order
	std::vector<CItemInfo> m_vItems;
	std::vector<CDataInfo> m_vDatas;
	std::vector<CExtendedItemType> m_vExtendedItemTypes;

	int GetTypeFromIndex(int Index) const;
	int GetExtendedItemTypeIndex(int Type, const CUuid *pUuid);

public:
	CDataFileWriter();
	bool m_CacheCompression = false; // TexStudio: reuse the compressed bytes of data that was the same at the last such save
	bool m_TexStudioFastFormat = false; // TexStudio: write the .texmap format (TEXM magic, raw/RLE data blocks, no zlib); only TexStudio reads it
	bool m_BackgroundFriendly = false; // TexStudio: leave CPU cores for the game while finishing (co-create saves)
	std::string m_CacheSlot; // TexStudio: which map the cache belongs to (each map keeps its own last save)
	CDataFileWriter(CDataFileWriter &&Other)
	{
		m_CacheCompression = Other.m_CacheCompression;
		m_TexStudioFastFormat = Other.m_TexStudioFastFormat;
		m_BackgroundFriendly = Other.m_BackgroundFriendly;
		m_CacheSlot = Other.m_CacheSlot;
		m_File = Other.m_File;
		Other.m_File = nullptr;
		m_ItemTypes = std::move(Other.m_ItemTypes);
		m_vItems = std::move(Other.m_vItems);
		m_vDatas = std::move(Other.m_vDatas);
		m_vExtendedItemTypes = std::move(Other.m_vExtendedItemTypes);
	}
	~CDataFileWriter();

	[[nodiscard]] bool Open(class IStorage *pStorage, const char *pFilename, int StorageType = IStorage::TYPE_SAVE);
	int AddItem(int Type, int Id, size_t Size, const void *pData, const CUuid *pUuid = nullptr);
	int AddData(size_t Size, const void *pData, ECompressionLevel CompressionLevel = COMPRESSION_DEFAULT);
	// TexStudio: like AddData, but nothing is hashed or copied on the calling thread: Finish() reads the
	// referenced buffer on the background job. pKeepAlive must keep the buffer's owner alive until then, and
	// the buffer must be handed over with mem_capture_release if it is freed/resized in between. Editing the
	// data in place while it is captured is allowed: the saved block then mixes the old and new values.
	int AddDataDeferred(size_t Size, const void *pData, ECompressionLevel CompressionLevel, std::shared_ptr<const void> pKeepAlive);
	// TexStudio: deferred CTile array; the tile flags are rewritten while capturing (pTileFlags is the image's
	// opaque-tile flags, or nullptr to only strip the non-transform flags), like CLayerTiles::PrepareForSave.
	int AddDataDeferredTiles(size_t Size, const void *pData, ECompressionLevel CompressionLevel, std::shared_ptr<const void> pKeepAlive, const unsigned char *pTileFlags);
	// TexStudio: a block of Size zero bytes without allocating or hashing them on the calling thread
	int AddDataZeros(size_t Size, ECompressionLevel CompressionLevel = COMPRESSION_DEFAULT);
	int AddDataSwapped(size_t Size, const void *pData);
	int AddDataString(const char *pStr);
	void Finish();
};

#endif
