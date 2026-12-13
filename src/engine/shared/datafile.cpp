/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */

#include "datafile.h"

#include "uuid_manager.h"

#include <base/bytes.h>
#include <base/dbg.h>
#include <base/fs.h>
#include <base/hash.h>
#include <base/hash_ctxt.h>
#include <base/io.h>
#include <base/log.h>
#include <base/math.h>
#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <engine/storage.h>

#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unordered_set>
#include <vector>

static constexpr int MAX_ITEM_TYPE = 0xFFFF;
static constexpr int MAX_ITEM_ID = 0xFFFF;
static constexpr int OFFSET_UUID_TYPE = 0x8000;

static inline void SwapEndianInPlace(void *pObj, size_t Size)
{
#if defined(CONF_ARCH_ENDIAN_BIG)
	swap_endian(pObj, sizeof(int), Size / sizeof(int));
#endif
}

template<typename T>
static inline void SwapEndianInPlace(T *pObj)
{
	static_assert(sizeof(T) % sizeof(int) == 0);
	SwapEndianInPlace(pObj, sizeof(T));
}

static inline int SwapEndianInt(int Number)
{
	SwapEndianInPlace(&Number);
	return Number;
}

// TexStudio: .texmap data blocks start with a 1 byte codec: 0 = raw, 1 = byte RLE, 2 = 4 byte word RLE
// (tile layers and RGBA images repeat whole 4 byte words). RLE payload is a stream of tags: 0-127 = that many
// +1 literal units follow, 129-254 = the next unit repeats (tag - 127) times, 255 = long run: the next unit
// repeats the little-endian uint32 count after it times (empty tile layers are one huge run). No zlib: encoding and decoding
// are simple scans/memsets, so big mostly-empty layers save and load much faster (the file is bigger).
static constexpr unsigned char TEXMAP_CODEC_RAW = 0;
static constexpr unsigned char TEXMAP_CODEC_RLE8 = 1;
static constexpr unsigned char TEXMAP_CODEC_RLE32 = 2;

template<typename T>
static size_t TexMapRleEncodedSizeT(const T *pData, size_t NumUnits)
{
	constexpr size_t MinRun = sizeof(T) == 1 ? 3 : 2;
	size_t Encoded = 0;
	size_t Pos = 0;
	while(Pos < NumUnits)
	{
		size_t RunEnd = Pos + 1;
		while(RunEnd < NumUnits && pData[RunEnd] == pData[Pos])
			RunEnd++;
		if(RunEnd - Pos >= MinRun)
		{
			Encoded += RunEnd - Pos <= 127 ? 1 + sizeof(T) : 1 + sizeof(T) + 4;
			Pos = RunEnd;
			continue;
		}
		const size_t Start = Pos++;
		while(Pos < NumUnits && Pos - Start < 128)
		{
			// stop the literal run where a repeat run starts
			bool RunStarts = Pos + MinRun <= NumUnits;
			for(size_t k = 1; RunStarts && k < MinRun; k++)
				RunStarts = pData[Pos + k] == pData[Pos];
			if(RunStarts)
				break;
			Pos++;
		}
		Encoded += 1 + (Pos - Start) * sizeof(T);
	}
	return Encoded;
}

static size_t TexMapRleEncodedSize(const unsigned char *pData, size_t Size, int Unit)
{
	if(Unit == 1)
		return TexMapRleEncodedSizeT(pData, Size);
	return TexMapRleEncodedSizeT(reinterpret_cast<const uint32_t *>(pData), Size / 4);
}

template<typename T>
static void TexMapRleEncodeT(const T *pData, size_t NumUnits, unsigned char *pOut)
{
	constexpr size_t MinRun = sizeof(T) == 1 ? 3 : 2;
	size_t Pos = 0;
	while(Pos < NumUnits)
	{
		size_t RunEnd = Pos + 1;
		while(RunEnd < NumUnits && pData[RunEnd] == pData[Pos])
			RunEnd++;
		if(RunEnd - Pos >= MinRun)
		{
			if(RunEnd - Pos <= 127)
			{
				*pOut++ = (unsigned char)(127 + (RunEnd - Pos));
			}
			else
			{
				*pOut++ = 255;
			}
			std::memcpy(pOut, &pData[Pos], sizeof(T));
			pOut += sizeof(T);
			if(RunEnd - Pos > 127)
			{
				const uint32_t Count = (uint32_t)(RunEnd - Pos);
				pOut[0] = (unsigned char)Count;
				pOut[1] = (unsigned char)(Count >> 8);
				pOut[2] = (unsigned char)(Count >> 16);
				pOut[3] = (unsigned char)(Count >> 24);
				pOut += 4;
			}
			Pos = RunEnd;
			continue;
		}
		const size_t Start = Pos++;
		while(Pos < NumUnits && Pos - Start < 128)
		{
			bool RunStarts = Pos + MinRun <= NumUnits;
			for(size_t k = 1; RunStarts && k < MinRun; k++)
				RunStarts = pData[Pos + k] == pData[Pos];
			if(RunStarts)
				break;
			Pos++;
		}
		*pOut++ = (unsigned char)(Pos - Start - 1);
		std::memcpy(pOut, &pData[Start], (Pos - Start) * sizeof(T));
		pOut += (Pos - Start) * sizeof(T);
	}
}

static void TexMapRleEncode(const unsigned char *pData, size_t Size, int Unit, unsigned char *pOut)
{
	if(Unit == 1)
		TexMapRleEncodeT(pData, Size, pOut);
	else
		TexMapRleEncodeT(reinterpret_cast<const uint32_t *>(pData), Size / 4, pOut);
}

// TexStudio: bounds-checked .texmap RLE decoding; corrupt data returns false instead of writing out of bounds
static bool TexMapRleDecode(const unsigned char *pIn, size_t InSize, int Unit, unsigned char *pOut, size_t OutSize)
{
	if(OutSize % Unit != 0)
		return false;
	size_t InPos = 0;
	size_t OutPos = 0;
	while(InPos < InSize)
	{
		const unsigned char Tag = pIn[InPos++];
		if(Tag == 128)
			return false; // never written by the encoder
		if(Tag < 128) // literal run
		{
			const size_t Length = (size_t)(Tag + 1) * Unit;
			if(Length > InSize - InPos || Length > OutSize - OutPos)
				return false;
			std::memcpy(pOut + OutPos, pIn + InPos, Length);
			InPos += Length;
			OutPos += Length;
		}
		else // repeat run (255 = long run with a uint32 count after the unit)
		{
			size_t Count = Tag - 127;
			const size_t Extra = Tag == 255 ? 4 : 0;
			if((size_t)Unit + Extra > InSize - InPos)
				return false;
			if(Tag == 255)
			{
				const unsigned char *pCount = pIn + InPos + Unit;
				Count = (size_t)pCount[0] | ((size_t)pCount[1] << 8) | ((size_t)pCount[2] << 16) | ((size_t)pCount[3] << 24);
				if(Count <= 127)
					return false; // long runs are only written for counts above the short form
			}
			if(Count > (OutSize - OutPos) / Unit)
				return false;
			const size_t Length = Count * Unit;
			if(Unit == 1)
			{
				std::memset(pOut + OutPos, pIn[InPos], Length);
			}
			else
			{
				uint32_t Value;
				std::memcpy(&Value, pIn + InPos, sizeof(Value));
				std::fill_n(reinterpret_cast<uint32_t *>(pOut + OutPos), Count, Value);
			}
			InPos += Unit + Extra;
			OutPos += Length;
		}
	}
	return OutPos == OutSize;
}

static bool TexMapDecodeData(const unsigned char *pIn, size_t InSize, unsigned char *pOut, size_t OutSize)
{
	if(InSize < 1)
		return false;
	switch(pIn[0])
	{
	case TEXMAP_CODEC_RAW:
		if(InSize - 1 != OutSize)
			return false;
		std::memcpy(pOut, pIn + 1, OutSize);
		return true;
	case TEXMAP_CODEC_RLE8:
		return TexMapRleDecode(pIn + 1, InSize - 1, 1, pOut, OutSize);
	case TEXMAP_CODEC_RLE32:
		return TexMapRleDecode(pIn + 1, InSize - 1, 4, pOut, OutSize);
	default:
		return false;
	}
}

// TexStudio: encode one .texmap data block (codec byte + payload), picking raw/RLE8/RLE32 by encoded size.
// Sizes are measured first so no worst-case buffers are allocated for huge sparse layers.
static void TexMapEncodeData(const unsigned char *pData, size_t Size, void **ppOut, int *pOutSize)
{
	unsigned char Codec = TEXMAP_CODEC_RAW;
	size_t BestSize = Size;
	if(Size >= 16)
	{
		if(Size % 4 == 0)
		{
			const size_t Rle32Size = TexMapRleEncodedSize(pData, Size, 4);
			if(Rle32Size < BestSize)
			{
				Codec = TEXMAP_CODEC_RLE32;
				BestSize = Rle32Size;
			}
			// a tiny word-RLE result cannot be beaten by enough to pay for another full scan
			if(Rle32Size > Size / 16)
			{
				const size_t Rle8Size = TexMapRleEncodedSize(pData, Size, 1);
				if(Rle8Size < BestSize)
				{
					Codec = TEXMAP_CODEC_RLE8;
					BestSize = Rle8Size;
				}
			}
		}
		else
		{
			const size_t Rle8Size = TexMapRleEncodedSize(pData, Size, 1);
			if(Rle8Size < BestSize)
			{
				Codec = TEXMAP_CODEC_RLE8;
				BestSize = Rle8Size;
			}
		}
	}
	unsigned char *pEncoded = static_cast<unsigned char *>(malloc(BestSize + 1));
	pEncoded[0] = Codec;
	if(Codec == TEXMAP_CODEC_RAW)
		std::memcpy(pEncoded + 1, pData, Size);
	else
		TexMapRleEncode(pData, Size, Codec == TEXMAP_CODEC_RLE32 ? 4 : 1, pEncoded + 1);
	*ppOut = pEncoded;
	*pOutSize = (int)(BestSize + 1);
}

class CItemEx
{
public:
	int m_aUuid[UUID_INT_SIZE];

	static CItemEx FromUuid(CUuid Uuid)
	{
		CItemEx Result;
		UuidToInts(Uuid, Result.m_aUuid);
		return Result;
	}

	CUuid ToUuid() const
	{
		return UuidFromInts(m_aUuid);
	}
};

class CDatafileItemType
{
public:
	int m_Type;
	int m_Start;
	int m_Num;
};

class CDatafileItem
{
public:
	unsigned m_TypeAndId;
	int m_Size;

	int Type() const
	{
		return (m_TypeAndId >> 16u) & MAX_ITEM_TYPE;
	}

	int Id() const
	{
		return m_TypeAndId & MAX_ITEM_ID;
	}
};

class CDatafileHeader
{
public:
	char m_aId[4];
	int m_Version;
	int m_Size;
	int m_Swaplen;
	int m_NumItemTypes;
	int m_NumItems;
	int m_NumRawData;
	int m_ItemSize;
	int m_DataSize;

	constexpr size_t SizeOffset()
	{
		// The size of these members is not included in m_Size and m_Swaplen
		return sizeof(m_aId) + sizeof(m_Version) + sizeof(m_Size) + sizeof(m_Swaplen);
	}
};

class CDatafileInfo
{
public:
	CDatafileItemType *m_pItemTypes;
	int *m_pItemOffsets;
	int *m_pDataOffsets;
	int *m_pDataSizes;

	char *m_pItemStart;
};

class CDataProcessorWrapper
{
public:
	FDataProcessor m_DataProcessor;
};

class CDatafile
{
public:
	IOHANDLE m_File;
	char m_aFullName[IO_MAX_PATH_LENGTH];
	const char *m_pBaseName;
	char m_aPath[IO_MAX_PATH_LENGTH];
	unsigned m_FileSize;
	SHA256_DIGEST m_Sha256;
	unsigned m_Crc;
	bool m_TexStudioFastFormat = false; // TexStudio: .texmap file (TEXM magic, raw/RLE data blocks)

	CDatafileInfo m_Info;
	CDatafileHeader m_Header;
	int m_DataStartOffset;
	void **m_ppDataPtrs;
	CDataProcessorWrapper **m_ppDataProcessors;
	CDatafileItem **m_ppOverriddenItems;
	int *m_pDataSizes;
	char *m_pData;

	int GetFileDataSize(int Index) const
	{
		dbg_assert(Index >= 0 && Index < m_Header.m_NumRawData, "Invalid Index: %d", Index);

		if(Index == m_Header.m_NumRawData - 1)
		{
			return m_Header.m_DataSize - m_Info.m_pDataOffsets[Index];
		}

		return m_Info.m_pDataOffsets[Index + 1] - m_Info.m_pDataOffsets[Index];
	}

	int GetDataSize(int Index) const
	{
		// Invalid data indices may appear in map items
		if(Index < 0 || Index >= m_Header.m_NumRawData)
		{
			return 0;
		}

		if(m_ppDataPtrs[Index] == nullptr)
		{
			if(m_Info.m_pDataSizes != nullptr)
			{
				return m_Info.m_pDataSizes[Index];
			}
			else
			{
				return GetFileDataSize(Index);
			}
		}

		const int Size = m_pDataSizes[Index];
		if(Size < 0)
		{
			return 0; // summarize all errors as zero size
		}
		return Size;
	}

	void *GetData(int Index, bool Swap) const
	{
		// Invalid data indices may appear in map items
		if(Index < 0 || Index >= m_Header.m_NumRawData)
		{
			return nullptr;
		}

		// Data already loaded
		if(m_ppDataPtrs[Index] != nullptr)
		{
			return m_ppDataPtrs[Index];
		}

		// Don't try to load the data again if it previously failed
		if(m_pDataSizes[Index] < 0)
		{
			return nullptr;
		}

		const unsigned DataSize = GetFileDataSize(Index);
		if(m_Info.m_pDataSizes != nullptr)
		{
			// v4 has compressed data
			const unsigned OriginalUncompressedSize = m_Info.m_pDataSizes[Index];
			log_trace("datafile", "loading data. index=%d size=%d uncompressed=%d", Index, DataSize, OriginalUncompressedSize);
			if(OriginalUncompressedSize == 0)
			{
				log_error("datafile", "data size invalid. data will be ignored. index=%d size=%d uncompressed=%d", Index, DataSize, OriginalUncompressedSize);
				m_ppDataPtrs[Index] = nullptr;
				m_pDataSizes[Index] = -1;
				return nullptr;
			}

			// read the compressed data
			void *pCompressedData = malloc(DataSize);
			if(pCompressedData == nullptr)
			{
				log_error("datafile", "out of memory. could not allocate memory for compressed data. index=%d size=%d", Index, DataSize);
				m_ppDataPtrs[Index] = nullptr;
				m_pDataSizes[Index] = -1;
				return nullptr;
			}
			unsigned ActualDataSize = 0;
			if(io_seek(m_File, m_DataStartOffset + m_Info.m_pDataOffsets[Index], EIoSeekOrigin::START) == 0)
			{
				ActualDataSize = io_read(m_File, pCompressedData, DataSize);
			}
			if(DataSize != ActualDataSize)
			{
				log_error("datafile", "truncation error. could not read all compressed data. index=%d wanted=%d got=%d", Index, DataSize, ActualDataSize);
				free(pCompressedData);
				m_ppDataPtrs[Index] = nullptr;
				m_pDataSizes[Index] = -1;
				return nullptr;
			}

			// decompress the data
			m_ppDataPtrs[Index] = static_cast<char *>(malloc(OriginalUncompressedSize));
			if(m_ppDataPtrs[Index] == nullptr)
			{
				free(pCompressedData);
				log_error("datafile", "out of memory. could not allocate memory for uncompressed data. index=%d size=%d", Index, OriginalUncompressedSize);
				m_pDataSizes[Index] = -1;
				return nullptr;
			}
			unsigned long UncompressedSize = OriginalUncompressedSize;
			int Result;
			if(m_TexStudioFastFormat)
			{
				// TexStudio: .texmap blocks are raw/RLE with a codec byte, never zlib
				Result = TexMapDecodeData(static_cast<unsigned char *>(pCompressedData), DataSize, static_cast<unsigned char *>(m_ppDataPtrs[Index]), OriginalUncompressedSize) ? Z_OK : Z_DATA_ERROR;
			}
			else
			{
				Result = uncompress(static_cast<Bytef *>(m_ppDataPtrs[Index]), &UncompressedSize, static_cast<Bytef *>(pCompressedData), DataSize);
			}
			free(pCompressedData);
			if(Result != Z_OK || UncompressedSize != OriginalUncompressedSize)
			{
				log_error("datafile", "failed to uncompress data. index=%d result=%d wanted=%d got=%ld", Index, Result, OriginalUncompressedSize, UncompressedSize);
				free(m_ppDataPtrs[Index]);
				m_ppDataPtrs[Index] = nullptr;
				m_pDataSizes[Index] = -1;
				return nullptr;
			}
			m_pDataSizes[Index] = OriginalUncompressedSize;
		}
		else
		{
			log_trace("datafile", "loading data. index=%d size=%d", Index, DataSize);
			m_ppDataPtrs[Index] = malloc(DataSize);
			if(m_ppDataPtrs[Index] == nullptr)
			{
				log_error("datafile", "out of memory. could not allocate memory for uncompressed data. index=%d size=%d", Index, DataSize);
				m_pDataSizes[Index] = -1;
				return nullptr;
			}
			unsigned ActualDataSize = 0;
			if(io_seek(m_File, m_DataStartOffset + m_Info.m_pDataOffsets[Index], EIoSeekOrigin::START) == 0)
			{
				ActualDataSize = io_read(m_File, m_ppDataPtrs[Index], DataSize);
			}
			if(DataSize != ActualDataSize)
			{
				log_error("datafile", "truncation error. could not read all uncompressed data. index=%d wanted=%d got=%d", Index, DataSize, ActualDataSize);
				free(m_ppDataPtrs[Index]);
				m_ppDataPtrs[Index] = nullptr;
				m_pDataSizes[Index] = -1;
				return nullptr;
			}
			m_pDataSizes[Index] = DataSize;
		}

		if(Swap)
		{
			SwapEndianInPlace(m_ppDataPtrs[Index], m_pDataSizes[Index]);
		}

		if(m_ppDataProcessors[Index] != nullptr)
		{
			const auto [pNewData, NewSize] = m_ppDataProcessors[Index]->m_DataProcessor(m_ppDataPtrs[Index], m_pDataSizes[Index]);
			if(pNewData == nullptr)
			{
				m_ppDataPtrs[Index] = nullptr;
				m_pDataSizes[Index] = -1;
				return nullptr;
			}
			m_ppDataPtrs[Index] = pNewData;
			m_pDataSizes[Index] = NewSize;
		}

		return m_ppDataPtrs[Index];
	}

	void AddDataProcessor(int Index, FDataProcessor DataProcessor) // NOLINT(readability-make-member-function-const)
	{
		dbg_assert(Index >= 0 && Index < m_Header.m_NumRawData, "Index invalid: %d", Index);
		dbg_assert(m_ppDataProcessors[Index] == nullptr, "Data already intercepted: %d", Index);

		m_ppDataProcessors[Index] = new CDataProcessorWrapper;
		m_ppDataProcessors[Index]->m_DataProcessor = std::move(DataProcessor);
	}

	int GetFileItemSize(int Index) const
	{
		dbg_assert(Index >= 0 && Index < m_Header.m_NumItems, "Invalid Index: %d", Index);

		if(m_ppOverriddenItems[Index] != nullptr)
		{
			return m_ppOverriddenItems[Index]->m_Size + sizeof(CDatafileItem);
		}

		if(Index == m_Header.m_NumItems - 1)
		{
			return m_Header.m_ItemSize - m_Info.m_pItemOffsets[Index];
		}

		return m_Info.m_pItemOffsets[Index + 1] - m_Info.m_pItemOffsets[Index];
	}

	int GetItemSize(int Index) const
	{
		return GetFileItemSize(Index) - sizeof(CDatafileItem);
	}

	CDatafileItem *GetItem(int Index) const
	{
		dbg_assert(Index >= 0 && Index < m_Header.m_NumItems, "Invalid Index: %d", Index);

		if(m_ppOverriddenItems[Index] != nullptr)
		{
			return m_ppOverriddenItems[Index];
		}
		return static_cast<CDatafileItem *>(static_cast<void *>(m_Info.m_pItemStart + m_Info.m_pItemOffsets[Index]));
	}

	bool OverrideItemData(int Index, const void *pData, size_t Size) // NOLINT(readability-make-member-function-const)
	{
		const CDatafileItem *pCurrentItem = GetItem(Index);
		dbg_assert(m_ppOverriddenItems[Index] == nullptr, "Item already overridden: %d", Index);
		dbg_assert(Size == 0 || pData != nullptr, "Data missing"); // Items without data are allowed
		dbg_assert(Size <= (size_t)std::numeric_limits<int>::max(), "Data too large");
		dbg_assert(Size % sizeof(int) == 0, "Invalid data boundary");
		m_ppOverriddenItems[Index] = static_cast<CDatafileItem *>(malloc(sizeof(CDatafileItem) + Size));
		if(m_ppOverriddenItems[Index] == nullptr)
		{
			log_error("datafile", "out of memory. could not allocate memory for overridden item data. index=%d size=%" PRIzu, Index, Size);
			return false;
		}
		m_ppOverriddenItems[Index]->m_TypeAndId = pCurrentItem->m_TypeAndId;
		m_ppOverriddenItems[Index]->m_Size = Size;
		if(pData)
		{
			mem_copy(static_cast<void *>(m_ppOverriddenItems[Index] + 1), pData, Size);
		}
		return true;
	}

	bool Validate() const
	{
#define Check(Test, ErrorMessage, ...) \
	do \
	{ \
		if(!(Test)) \
		{ \
			log_error("datafile", "invalid file information: " ErrorMessage, ##__VA_ARGS__); \
			return false; \
		} \
	} while(false)

		// validate item types
		int64_t CountedItems = 0;
		std::unordered_set<int> UsedItemTypes;
		for(int Index = 0; Index < m_Header.m_NumItemTypes; Index++)
		{
			const CDatafileItemType &ItemType = m_Info.m_pItemTypes[Index];
			Check(ItemType.m_Type >= 0 && ItemType.m_Type <= MAX_ITEM_TYPE, "item type has invalid type. index=%d type=%d", Index, ItemType.m_Type);
			const auto [_, Inserted] = UsedItemTypes.insert(ItemType.m_Type);
			Check(Inserted, "item type has duplicate type. index=%d type=%d", Index, ItemType.m_Type);
			Check(ItemType.m_Num > 0, "item type has invalid number of items. index=%d type=%d num=%d", Index, ItemType.m_Type, ItemType.m_Num);
			Check(ItemType.m_Start == CountedItems, "item type has invalid start. index=%d type=%d start=%d", Index, ItemType.m_Type, ItemType.m_Start);
			CountedItems += ItemType.m_Num;
			if(CountedItems > m_Header.m_NumItems)
			{
				break;
			}
		}
		Check(CountedItems == m_Header.m_NumItems, "mismatched number of items in item types. counted=%" PRId64 " header=%d", CountedItems, m_Header.m_NumItems);

		// validate item offsets
		int PrevItemOffset = -1;
		for(int Index = 0; Index < m_Header.m_NumItems; Index++)
		{
			const int Offset = m_Info.m_pItemOffsets[Index];
			if(Index == 0)
			{
				Check(Offset == 0, "first item offset is not zero. offset=%d", Offset);
			}
			else
			{
				Check(Offset > PrevItemOffset, "item offset not greater than previous. index=%d offset=%d previous=%d", Index, Offset, PrevItemOffset);
			}
			Check(Offset < m_Header.m_ItemSize, "item offset larger than total item size. index=%d offset=%d total=%d", Index, Offset, m_Header.m_ItemSize);
			PrevItemOffset = Offset;
		}

		// validate item sizes, types and IDs
		int64_t TotalItemSize = 0;
		for(int TypeIndex = 0; TypeIndex < m_Header.m_NumItemTypes; TypeIndex++)
		{
			std::unordered_set<int> UsedItemIds;
			const CDatafileItemType &ItemType = m_Info.m_pItemTypes[TypeIndex];
			for(int ItemIndex = ItemType.m_Start; ItemIndex < ItemType.m_Start + ItemType.m_Num; ItemIndex++)
			{
				const int FileItemSize = GetFileItemSize(ItemIndex);
				Check(FileItemSize >= (int)sizeof(CDatafileItem), "map item too small for header. type_index=%d item_index=%d size=%d header=%d", TypeIndex, ItemIndex, FileItemSize, (int)sizeof(CDatafileItem));
				const CDatafileItem *pItem = GetItem(ItemIndex);
				Check(pItem->Type() == ItemType.m_Type, "mismatched item type. type_index=%d item_index=%d type=%d expected=%d", TypeIndex, ItemIndex, pItem->Type(), ItemType.m_Type);
				// Many old maps contain duplicate map items of type ITEMTYPE_EX due to a bug in DDNet tools.
				if(pItem->Type() != ITEMTYPE_EX)
				{
					const auto [_, Inserted] = UsedItemIds.insert(pItem->Id());
					Check(Inserted, "map item has duplicate ID. type_index=%d item_index=%d type=%d ID=%d", TypeIndex, ItemIndex, pItem->Type(), pItem->Id());
				}
				Check(pItem->m_Size >= 0, "map item size invalid. type_index=%d item_index=%d size=%d", TypeIndex, ItemIndex, pItem->m_Size);
				Check(pItem->m_Size % sizeof(int) == 0, "map item size not integer aligned. type_index=%d item_index=%d size=%d", TypeIndex, ItemIndex, pItem->m_Size);
				Check(pItem->m_Size == GetItemSize(ItemIndex), "map item size does not match file. type_index=%d item_index=%d size=%d file_size=%d", TypeIndex, ItemIndex, pItem->m_Size, GetItemSize(ItemIndex));
				TotalItemSize += FileItemSize;
				if(TotalItemSize > m_Header.m_ItemSize)
				{
					break;
				}
			}
		}
		Check(TotalItemSize == m_Header.m_ItemSize, "mismatched total item size. expected=%" PRId64 " header=%d", TotalItemSize, m_Header.m_ItemSize);

		// validate data offsets
		int PrevDataOffset = -1;
		for(int Index = 0; Index < m_Header.m_NumRawData; Index++)
		{
			const int Offset = m_Info.m_pDataOffsets[Index];
			if(Index == 0)
			{
				Check(Offset == 0, "first data offset must be zero. offset=%d", Offset);
			}
			else
			{
				Check(Offset > PrevDataOffset, "data offset not greater than previous. index=%d offset=%d previous=%d", Index, Offset, PrevDataOffset);
			}
			Check(Offset < m_Header.m_DataSize, "data offset larger than total data size. index=%d offset=%d total=%d", Index, Offset, m_Header.m_DataSize);
			PrevDataOffset = Offset;
		}

		// validate data sizes
		if(m_Info.m_pDataSizes != nullptr)
		{
			for(int Index = 0; Index < m_Header.m_NumRawData; Index++)
			{
				const int Size = m_Info.m_pDataSizes[Index];
				Check(Size >= 0, "data size invalid. index=%d size=%d", Index, Size);
				if(m_TexStudioFastFormat)
				{
					// TexStudio: every .texmap block holds at least its codec byte, and empty data is never written
					Check(GetFileDataSize(Index) >= 1, "texmap data block missing codec byte. index=%d", Index);
					Check(Size > 0, "texmap data size invalid. index=%d size=%d", Index, Size);
				}
				if(Size == 0)
				{
					// Data of size zero is not allowed, but due to existing maps with this quirk we instead allow
					// the file to be loaded and fail loading the data in the GetData function if the size is zero.
					log_warn("datafile", "invalid file information: data size invalid. index=%d size=%d", Index, Size);
				}
			}
		}

		return true;
#undef Check
	}
};

CDataFileReader::~CDataFileReader()
{
	Close();
}

CDataFileReader &CDataFileReader::operator=(CDataFileReader &&Other)
{
	m_pDataFile = Other.m_pDataFile;
	Other.m_pDataFile = nullptr;
	return *this;
}

bool CDataFileReader::Open(const char *pFullName, IStorage *pStorage, const char *pPath, int StorageType)
{
	dbg_assert(m_pDataFile == nullptr, "File already open");

	log_trace("datafile", "loading '%s' from '%s'", pFullName, pPath);

	IOHANDLE File = pStorage->OpenFile(pPath, IOFLAG_READ, StorageType);
	if(!File)
	{
		log_error("datafile", "failed to open file '%s' for reading", pPath);
		return false;
	}

	// read header first: TexStudio .texmap files skip the full-file hash pass below (it reads the whole file
	// again and defeats fast loading; the editor never uses a loaded map's Sha256/Crc, they stay zero for .texmap)
	CDatafileHeader Header;
	if(io_read(File, &Header, sizeof(Header)) != sizeof(Header))
	{
		io_close(File);
		log_error("datafile", "could not read file header. file truncated or not a datafile.");
		return false;
	}
	const bool TexStudioFastFormat = Header.m_aId[0] == 'T' && Header.m_aId[1] == 'E' && Header.m_aId[2] == 'X' && Header.m_aId[3] == 'M';

	// determine size and hashes of the file and store them
	int64_t FileSize = 0;
	unsigned Crc = 0;
	SHA256_DIGEST Sha256;
	mem_zero(&Sha256, sizeof(Sha256));
	if(TexStudioFastFormat)
	{
		FileSize = io_length(File);
		// io_length seeks back to the start of the file: go on reading after the header
		if(FileSize <= 0 || io_seek(File, sizeof(Header), EIoSeekOrigin::START) != 0)
		{
			io_close(File);
			log_error("datafile", "could not determine file size");
			return false;
		}
	}
	else
	{
		if(io_seek(File, 0, EIoSeekOrigin::START) != 0)
		{
			io_close(File);
			log_error("datafile", "could not seek to start before calculating hashes");
			return false;
		}
		SHA256_CTX Sha256Ctxt;
		sha256_init(&Sha256Ctxt);
		unsigned char aBuffer[64 * 1024];
		while(true)
		{
			const unsigned Bytes = io_read(File, aBuffer, sizeof(aBuffer));
			if(Bytes == 0)
				break;
			FileSize += Bytes;
			Crc = crc32(Crc, aBuffer, Bytes);
			sha256_update(&Sha256Ctxt, aBuffer, Bytes);
		}
		Sha256 = sha256_finish(&Sha256Ctxt);
		if(io_seek(File, 0, EIoSeekOrigin::START) != 0)
		{
			io_close(File);
			log_error("datafile", "could not seek to start after calculating hashes");
			return false;
		}
		// read header again (it was consumed by the hash pass)
		if(io_read(File, &Header, sizeof(Header)) != sizeof(Header))
		{
			io_close(File);
			log_error("datafile", "could not read file header. file truncated or not a datafile.");
			return false;
		}
	}

	// check header magic
	if(!TexStudioFastFormat &&
		(Header.m_aId[0] != 'A' || Header.m_aId[1] != 'T' || Header.m_aId[2] != 'A' || Header.m_aId[3] != 'D') &&
		(Header.m_aId[0] != 'D' || Header.m_aId[1] != 'A' || Header.m_aId[2] != 'T' || Header.m_aId[3] != 'A'))
	{
		io_close(File);
		log_error("datafile", "wrong header magic. magic=%x%x%x%x", Header.m_aId[0], Header.m_aId[1], Header.m_aId[2], Header.m_aId[3]);
		return false;
	}

	SwapEndianInPlace(&Header);

	// check header version (TexStudio .texmap always uses the version 4 layout)
	if(TexStudioFastFormat ? Header.m_Version != 4 : (Header.m_Version != 3 && Header.m_Version != 4))
	{
		io_close(File);
		log_error("datafile", "unsupported header version. version=%d", Header.m_Version);
		return false;
	}

	// validate header information
	if(Header.m_NumItemTypes < 0 ||
		Header.m_NumItemTypes > MAX_ITEM_TYPE + 1 ||
		Header.m_NumItems < 0 ||
		Header.m_NumRawData < 0 ||
		Header.m_ItemSize < 0 ||
		Header.m_ItemSize % sizeof(int) != 0 ||
		Header.m_DataSize < 0)
	{
		io_close(File);
		log_error("datafile", "invalid header information. num_types=%d num_items=%d num_data=%d item_size=%d data_size=%d",
			Header.m_NumItemTypes, Header.m_NumItems, Header.m_NumRawData, Header.m_ItemSize, Header.m_DataSize);
		return false;
	}

	// calculate and validate sizes
	int64_t Size = 0;
	Size += (int64_t)Header.m_NumItemTypes * sizeof(CDatafileItemType);
	Size += (int64_t)Header.m_NumItems * sizeof(int);
	Size += (int64_t)Header.m_NumRawData * sizeof(int);
	int64_t SizeFix = 0;
	if(Header.m_Version == 4) // v4 has uncompressed data sizes as well
	{
		// The size of the uncompressed data sizes was not included in
		// Header.m_Size and Header.m_Swaplen of version 4 maps prior
		// to commit 3dd1ea0d8f6cb442ac41bd223279f41d1ed1b2bb. We also
		// support loading maps created prior to this commit by fixing
		// the sizes transparently when loading.
		SizeFix = (int64_t)Header.m_NumRawData * sizeof(int);
		Size += SizeFix;
	}
	Size += Header.m_ItemSize;

	if((int64_t)sizeof(Header) + Size + (int64_t)Header.m_DataSize != FileSize)
	{
		io_close(File);
		log_error("datafile", "invalid header data size or truncated file. data_size=%d file_size=%" PRId64, Header.m_DataSize, FileSize);
		return false;
	}

	const int64_t HeaderFileSize = (int64_t)Header.m_Size + Header.SizeOffset();
	if(HeaderFileSize != FileSize)
	{
		if(SizeFix != 0 && HeaderFileSize + SizeFix == FileSize)
		{
			log_warn("datafile", "fixing invalid header size. size=%d fix=+%" PRId64, Header.m_Size, SizeFix);
			Header.m_Size += SizeFix;
		}
		else
		{
			io_close(File);
			log_error("datafile", "invalid header size or truncated file. size=%" PRId64 " actual=%" PRId64, HeaderFileSize, FileSize);
			return false;
		}
	}

	const int64_t HeaderSwaplen = (int64_t)Header.m_Swaplen + Header.SizeOffset();
	const int64_t FileSizeSwaplen = FileSize - Header.m_DataSize;
	if(HeaderSwaplen != FileSizeSwaplen)
	{
		if(Header.m_Swaplen % sizeof(int) == 0 && SizeFix != 0 && HeaderSwaplen + SizeFix == FileSizeSwaplen)
		{
			log_warn("datafile", "fixing invalid header swaplen. swaplen=%d fix=+%" PRId64, Header.m_Swaplen, SizeFix);
			Header.m_Swaplen += SizeFix;
		}
		else
		{
			io_close(File);
			log_error("datafile", "invalid header swaplen or truncated file. swaplen=%" PRId64 " actual=%" PRId64, HeaderSwaplen, FileSizeSwaplen);
			return false;
		}
	}

	constexpr int64_t MaxAllocSize = (int64_t)2 * 1024 * 1024 * 1024;
	int64_t AllocSize = Size;
	AllocSize += sizeof(CDatafile); // add space for info structure
	AllocSize += (int64_t)Header.m_NumRawData * sizeof(void *); // add space for data pointers
	AllocSize += (int64_t)Header.m_NumRawData * sizeof(CDataProcessorWrapper *); // add space for data interceptors
	AllocSize += (int64_t)Header.m_NumItems * sizeof(CDatafileItem *); // add space for item overrides
	AllocSize += (int64_t)Header.m_NumRawData * sizeof(int); // add space for data sizes
	if(AllocSize > MaxAllocSize)
	{
		io_close(File);
		log_error("datafile", "file too large. alloc_size=%" PRId64 " max=%" PRId64, AllocSize, MaxAllocSize);
		return false;
	}

	CDatafile *pTmpDataFile = static_cast<CDatafile *>(malloc(AllocSize));
	if(pTmpDataFile == nullptr)
	{
		io_close(File);
		log_error("datafile", "out of memory. could not allocate memory for datafile. alloc_size=%" PRId64, AllocSize);
		return false;
	}
	pTmpDataFile->m_Header = Header;
	pTmpDataFile->m_DataStartOffset = sizeof(CDatafileHeader) + Size;
	pTmpDataFile->m_ppDataPtrs = (void **)(pTmpDataFile + 1);
	pTmpDataFile->m_ppDataProcessors = (CDataProcessorWrapper **)(pTmpDataFile->m_ppDataPtrs + Header.m_NumRawData);
	pTmpDataFile->m_ppOverriddenItems = (CDatafileItem **)(pTmpDataFile->m_ppDataProcessors + Header.m_NumRawData);
	pTmpDataFile->m_pDataSizes = (int *)(pTmpDataFile->m_ppOverriddenItems + Header.m_NumItems);
	pTmpDataFile->m_pData = (char *)(pTmpDataFile->m_pDataSizes + Header.m_NumRawData);
	pTmpDataFile->m_File = File;
	str_copy(pTmpDataFile->m_aFullName, pFullName);
	pTmpDataFile->m_pBaseName = fs_filename(pTmpDataFile->m_aFullName);
	str_copy(pTmpDataFile->m_aPath, pPath);
	pTmpDataFile->m_FileSize = FileSize;
	pTmpDataFile->m_Sha256 = Sha256;
	pTmpDataFile->m_Crc = Crc;
	pTmpDataFile->m_TexStudioFastFormat = TexStudioFastFormat;

	// clear the data pointers and sizes
	mem_zero(pTmpDataFile->m_ppDataPtrs, Header.m_NumRawData * sizeof(void *));
	mem_zero(pTmpDataFile->m_ppDataProcessors, Header.m_NumRawData * sizeof(CDataProcessorWrapper *));
	mem_zero(pTmpDataFile->m_ppOverriddenItems, Header.m_NumItems * sizeof(CDatafileItem *));
	mem_zero(pTmpDataFile->m_pDataSizes, Header.m_NumRawData * sizeof(int));

	// read types, offsets, sizes and item data
	const unsigned ReadSize = io_read(pTmpDataFile->m_File, pTmpDataFile->m_pData, Size);
	if((int64_t)ReadSize != Size)
	{
		io_close(pTmpDataFile->m_File);
		free(pTmpDataFile);
		log_error("datafile", "truncation error. could not read all item data. wanted=%" PRId64 " got=%d", Size, ReadSize);
		return false;
	}

	// The swap len also includes the size of the header (without the size offset), but the header was already swapped above.
	const int64_t DataSwapLen = pTmpDataFile->m_Header.m_Swaplen - (int)(sizeof(Header) - Header.SizeOffset());
	dbg_assert(DataSwapLen == Size, "Swap len and file size mismatch");
	SwapEndianInPlace(pTmpDataFile->m_pData, DataSwapLen);

	pTmpDataFile->m_Info.m_pItemTypes = (CDatafileItemType *)pTmpDataFile->m_pData;
	pTmpDataFile->m_Info.m_pItemOffsets = (int *)&pTmpDataFile->m_Info.m_pItemTypes[pTmpDataFile->m_Header.m_NumItemTypes];
	pTmpDataFile->m_Info.m_pDataOffsets = &pTmpDataFile->m_Info.m_pItemOffsets[pTmpDataFile->m_Header.m_NumItems];
	if(pTmpDataFile->m_Header.m_Version == 4) // v4 has uncompressed data sizes as well
	{
		pTmpDataFile->m_Info.m_pDataSizes = &pTmpDataFile->m_Info.m_pDataOffsets[pTmpDataFile->m_Header.m_NumRawData];
		pTmpDataFile->m_Info.m_pItemStart = (char *)&pTmpDataFile->m_Info.m_pDataSizes[pTmpDataFile->m_Header.m_NumRawData];
	}
	else
	{
		pTmpDataFile->m_Info.m_pDataSizes = nullptr;
		pTmpDataFile->m_Info.m_pItemStart = (char *)&pTmpDataFile->m_Info.m_pDataOffsets[pTmpDataFile->m_Header.m_NumRawData];
	}

	if(!pTmpDataFile->Validate())
	{
		io_close(pTmpDataFile->m_File);
		free(pTmpDataFile);
		return false;
	}

	m_pDataFile = pTmpDataFile;
	log_trace("datafile", "loading done. name='%s' path='%s'", pFullName, pPath);

	return true;
}

bool CDataFileReader::Open(IStorage *pStorage, const char *pPath, int StorageType)
{
	char aFilename[IO_MAX_PATH_LENGTH];
	fs_split_file_extension(fs_filename(pPath), aFilename, sizeof(aFilename));
	return Open(aFilename, pStorage, pPath, StorageType);
}

void CDataFileReader::Close()
{
	if(!m_pDataFile)
	{
		return;
	}

	for(int i = 0; i < m_pDataFile->m_Header.m_NumRawData; i++)
	{
		free(m_pDataFile->m_ppDataPtrs[i]);
		delete m_pDataFile->m_ppDataProcessors[i];
	}

	for(int i = 0; i < m_pDataFile->m_Header.m_NumItems; i++)
	{
		free(m_pDataFile->m_ppOverriddenItems[i]);
	}

	io_close(m_pDataFile->m_File);
	free(m_pDataFile);
	m_pDataFile = nullptr;
}

bool CDataFileReader::AdoptStagedInPlace(CDataFileReader &&Staged, const std::vector<int> &vChangedData, const std::vector<int> &vChangedItems)
{
	if(m_pDataFile == nullptr || Staged.m_pDataFile == nullptr)
		return false;
	CDatafile *pLive = m_pDataFile;
	CDatafile *pStaged = Staged.m_pDataFile;
	if(pLive->m_Header.m_Version != pStaged->m_Header.m_Version ||
		pLive->m_Header.m_NumItemTypes != pStaged->m_Header.m_NumItemTypes ||
		pLive->m_Header.m_NumItems != pStaged->m_Header.m_NumItems ||
		pLive->m_Header.m_NumRawData != pStaged->m_Header.m_NumRawData ||
		pLive->m_Header.m_ItemSize != pStaged->m_Header.m_ItemSize ||
		pLive->m_DataStartOffset != pStaged->m_DataStartOffset)
		return false;
	std::vector<bool> vDataChanged(pLive->m_Header.m_NumRawData, false);
	for(int Index : vChangedData)
	{
		if(Index < 0 || Index >= pLive->m_Header.m_NumRawData)
			return false;
		vDataChanged[Index] = true;
	}
	std::vector<bool> vItemChanged(pLive->m_Header.m_NumItems, false);
	for(int Index : vChangedItems)
	{
		if(Index < 0 || Index >= pLive->m_Header.m_NumItems)
			return false;
		vItemChanged[Index] = true;
	}

	for(int i = 0; i < pLive->m_Header.m_NumRawData; i++)
	{
		if(vDataChanged[i] || (pLive->m_ppDataPtrs[i] == nullptr && pStaged->m_ppDataPtrs[i] != nullptr))
		{
			// take the staged buffer (already decompressed and data-processed there); the live
			// processor must not run on it again
			free(pLive->m_ppDataPtrs[i]);
			pLive->m_ppDataPtrs[i] = pStaged->m_ppDataPtrs[i];
			pLive->m_pDataSizes[i] = pStaged->m_pDataSizes[i];
			pStaged->m_ppDataPtrs[i] = nullptr;
			delete pLive->m_ppDataProcessors[i];
			pLive->m_ppDataProcessors[i] = nullptr;
		}
		else
		{
			free(pStaged->m_ppDataPtrs[i]);
			pStaged->m_ppDataPtrs[i] = nullptr;
		}
		delete pStaged->m_ppDataProcessors[i];
		pStaged->m_ppDataProcessors[i] = nullptr;
	}
	for(int i = 0; i < pLive->m_Header.m_NumItems; i++)
	{
		if(vItemChanged[i])
		{
			free(pLive->m_ppOverriddenItems[i]);
			pLive->m_ppOverriddenItems[i] = pStaged->m_ppOverriddenItems[i];
			pStaged->m_ppOverriddenItems[i] = nullptr;
		}
		else
		{
			free(pStaged->m_ppOverriddenItems[i]);
			pStaged->m_ppOverriddenItems[i] = nullptr;
		}
	}
	// item types, offsets, uncompressed sizes and the items themselves, updated in place so every
	// pointer into the live item area (layers, render layers, envelope access) stays valid
	const size_t InfoSize = pLive->m_DataStartOffset - sizeof(CDatafileHeader);
	mem_copy(pLive->m_pData, pStaged->m_pData, InfoSize);
	io_close(pLive->m_File);
	pLive->m_File = pStaged->m_File;
	pStaged->m_File = nullptr;
	str_copy(pLive->m_aFullName, pStaged->m_aFullName);
	pLive->m_pBaseName = fs_filename(pLive->m_aFullName);
	str_copy(pLive->m_aPath, pStaged->m_aPath);
	pLive->m_FileSize = pStaged->m_FileSize;
	pLive->m_Sha256 = pStaged->m_Sha256;
	pLive->m_Crc = pStaged->m_Crc;
	pLive->m_TexStudioFastFormat = pStaged->m_TexStudioFastFormat;
	pLive->m_Header = pStaged->m_Header;
	free(pStaged);
	Staged.m_pDataFile = nullptr;
	return true;
}

bool CDataFileReader::SetLoadedData(int Index, void *pData, int Size)
{
	if(m_pDataFile == nullptr || Index < 0 || Index >= m_pDataFile->m_Header.m_NumRawData || pData == nullptr || Size < 0)
	{
		free(pData);
		return false;
	}
	free(m_pDataFile->m_ppDataPtrs[Index]);
	m_pDataFile->m_ppDataPtrs[Index] = pData;
	m_pDataFile->m_pDataSizes[Index] = Size;
	delete m_pDataFile->m_ppDataProcessors[Index];
	m_pDataFile->m_ppDataProcessors[Index] = nullptr;
	return true;
}

void *CDataFileReader::TakeLoadedData(int Index, int *pSize)
{
	if(m_pDataFile == nullptr || Index < 0 || Index >= m_pDataFile->m_Header.m_NumRawData)
		return nullptr;
	void *pData = m_pDataFile->m_ppDataPtrs[Index];
	if(pSize != nullptr)
		*pSize = m_pDataFile->m_pDataSizes[Index];
	m_pDataFile->m_ppDataPtrs[Index] = nullptr;
	m_pDataFile->m_pDataSizes[Index] = 0;
	return pData;
}

bool CDataFileReader::IsOpen() const
{
	return m_pDataFile != nullptr;
}

IOHANDLE CDataFileReader::File() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_File;
}

int CDataFileReader::GetDataSize(int Index) const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->GetDataSize(Index);
}

void *CDataFileReader::GetData(int Index)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->GetData(Index, false);
}

void *CDataFileReader::GetDataSwapped(int Index)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->GetData(Index, true);
}

const char *CDataFileReader::GetDataString(int Index)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	if(Index == -1)
	{
		return "";
	}

	const int DataSize = GetDataSize(Index);
	if(!DataSize)
	{
		return nullptr;
	}

	const char *pData = static_cast<const char *>(GetData(Index));
	if(pData == nullptr || mem_has_null(pData, DataSize - 1) || pData[DataSize - 1] != '\0' || !str_utf8_check(pData))
	{
		return nullptr;
	}
	return pData;
}

void CDataFileReader::AddDataProcessor(int Index, FDataProcessor DataProcessor)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	m_pDataFile->AddDataProcessor(Index, std::move(DataProcessor));
}

void CDataFileReader::UnloadData(int Index)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	if(Index < 0 || Index >= m_pDataFile->m_Header.m_NumRawData)
		return;

	// Don't try to load the data again if it previously failed
	if(m_pDataFile->m_pDataSizes[Index] < 0)
		return;

	free(m_pDataFile->m_ppDataPtrs[Index]);
	m_pDataFile->m_ppDataPtrs[Index] = nullptr;
	m_pDataFile->m_pDataSizes[Index] = 0;
}

int CDataFileReader::NumData() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_Header.m_NumRawData;
}

int CDataFileReader::GetItemSize(int Index) const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->GetItemSize(Index);
}

int CDataFileReader::GetExternalItemType(int InternalType, CUuid *pUuid)
{
	if(InternalType <= OFFSET_UUID_TYPE || InternalType == ITEMTYPE_EX)
	{
		if(pUuid)
		{
			*pUuid = UUID_ZEROED;
		}
		return InternalType;
	}

	const int TypeIndex = FindItemIndex(ITEMTYPE_EX, InternalType);
	if(TypeIndex < 0 || GetItemSize(TypeIndex) < (int)sizeof(CItemEx))
	{
		if(pUuid)
		{
			*pUuid = UUID_ZEROED;
		}
		return InternalType;
	}

	const CItemEx *pItemEx = static_cast<const CItemEx *>(GetItem(TypeIndex));
	const CUuid Uuid = pItemEx->ToUuid();
	if(pUuid)
	{
		*pUuid = Uuid;
	}
	// Propagate UUID_UNKNOWN, it doesn't hurt.
	return g_UuidManager.LookupUuid(Uuid);
}

int CDataFileReader::GetInternalItemType(int ExternalType)
{
	if(ExternalType < OFFSET_UUID)
	{
		return ExternalType;
	}

	const CUuid Uuid = g_UuidManager.GetUuid(ExternalType);
	int Start, Num;
	GetType(ITEMTYPE_EX, &Start, &Num);
	for(int Index = Start; Index < Start + Num; Index++)
	{
		if(GetItemSize(Index) < (int)sizeof(CItemEx))
		{
			continue;
		}
		int Id;
		if(Uuid == static_cast<const CItemEx *>(GetItem(Index, nullptr, &Id))->ToUuid())
		{
			return Id;
		}
	}
	return -1;
}

void *CDataFileReader::GetItem(int Index, int *pType, int *pId, CUuid *pUuid)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	CDatafileItem *pItem = m_pDataFile->GetItem(Index);
	const int ExternalType = GetExternalItemType(pItem->Type(), pUuid);
	if(pType)
	{
		*pType = ExternalType;
	}
	if(pId)
	{
		*pId = pItem->Id();
	}
	return static_cast<void *>(pItem + 1);
}

void CDataFileReader::GetType(int Type, int *pStart, int *pNum)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	*pStart = 0;
	*pNum = 0;

	const int InternalType = GetInternalItemType(Type);
	for(int Index = 0; Index < m_pDataFile->m_Header.m_NumItemTypes; Index++)
	{
		const CDatafileItemType &ItemType = m_pDataFile->m_Info.m_pItemTypes[Index];
		if(ItemType.m_Type == InternalType)
		{
			*pStart = ItemType.m_Start;
			*pNum = ItemType.m_Num;
			return;
		}
	}
}

int CDataFileReader::FindItemIndex(int Type, int Id)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	int Start, Num;
	GetType(Type, &Start, &Num);
	for(int Index = Start; Index < Start + Num; Index++)
	{
		const CDatafileItem *pItem = m_pDataFile->GetItem(Index);
		if(pItem->Id() == Id)
		{
			return Index;
		}
	}
	return -1;
}

void *CDataFileReader::FindItem(int Type, int Id)
{
	const int Index = FindItemIndex(Type, Id);
	if(Index < 0)
	{
		return nullptr;
	}
	return GetItem(Index);
}

bool CDataFileReader::OverrideItemData(int Index, const void *pData, size_t Size)
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->OverrideItemData(Index, pData, Size);
}

int CDataFileReader::NumItems() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_Header.m_NumItems;
}

const char *CDataFileReader::FullName() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_aFullName;
}

const char *CDataFileReader::BaseName() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_pBaseName;
}

const char *CDataFileReader::Path() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_aPath;
}

SHA256_DIGEST CDataFileReader::Sha256() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_Sha256;
}

unsigned CDataFileReader::Crc() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_Crc;
}

int CDataFileReader::Size() const
{
	dbg_assert(m_pDataFile != nullptr, "File not open");

	return m_pDataFile->m_FileSize;
}

CDataFileWriter::CDataFileWriter()
{
	m_File = nullptr;
}

CDataFileWriter::~CDataFileWriter()
{
	if(m_File)
	{
		io_close(m_File);
		m_File = nullptr;
	}

	for(CItemInfo &ItemInfo : m_vItems)
	{
		free(ItemInfo.m_pData);
	}

	for(CDataInfo &DataInfo : m_vDatas)
	{
		free(DataInfo.m_pUncompressedData);
		free(DataInfo.m_pCompressedData);
		if(DataInfo.m_pDeferredData != nullptr)
			mem_capture_end(DataInfo.m_pDeferredData); // TexStudio: a save that never finished
	}
}

bool CDataFileWriter::Open(class IStorage *pStorage, const char *pFilename, int StorageType)
{
	dbg_assert(!m_File, "File already open");
	m_File = pStorage->OpenFile(pFilename, IOFLAG_WRITE, StorageType);
	return m_File != nullptr;
}

int CDataFileWriter::GetTypeFromIndex(int Index) const
{
	return ITEMTYPE_EX - Index - 1;
}

int CDataFileWriter::GetExtendedItemTypeIndex(int Type, const CUuid *pUuid)
{
	int Index = 0;
	if(Type == -1)
	{
		// Unknown type, search for UUID
		for(const auto &ExtendedItemType : m_vExtendedItemTypes)
		{
			if(ExtendedItemType.m_Uuid == *pUuid)
			{
				return Index;
			}
			++Index;
		}
	}
	else
	{
		for(const auto &ExtendedItemType : m_vExtendedItemTypes)
		{
			if(ExtendedItemType.m_Type == Type)
			{
				return Index;
			}
			++Index;
		}
	}

	// Type not found, add it.
	const CUuid Uuid = Type == -1 ? *pUuid : g_UuidManager.GetUuid(Type);
	CExtendedItemType ExtendedType;
	ExtendedType.m_Type = Type;
	ExtendedType.m_Uuid = Uuid;
	m_vExtendedItemTypes.emplace_back(ExtendedType);

	const CItemEx ItemEx = CItemEx::FromUuid(Uuid);
	AddItem(ITEMTYPE_EX, GetTypeFromIndex(Index), sizeof(ItemEx), &ItemEx);
	return Index;
}

int CDataFileWriter::AddItem(int Type, int Id, size_t Size, const void *pData, const CUuid *pUuid)
{
	dbg_assert((Type >= 0 && Type <= MAX_ITEM_TYPE) || Type >= OFFSET_UUID || (Type == -1 && pUuid != nullptr), "Invalid Type: %d", Type);
	dbg_assert(Id >= 0 && Id <= MAX_ITEM_ID, "Invalid Id: %d", Id);
	dbg_assert(Size == 0 || pData != nullptr, "Data missing"); // Items without data are allowed
	dbg_assert(Size <= (size_t)std::numeric_limits<int>::max(), "Data too large");
	dbg_assert(Size % sizeof(int) == 0, "Invalid data boundary");
	dbg_assert(m_vItems.size() < (size_t)std::numeric_limits<int>::max(), "Too many items");

	if(Type == -1 || Type >= OFFSET_UUID)
	{
		Type = GetTypeFromIndex(GetExtendedItemTypeIndex(Type, pUuid));
	}

	const int NumItems = m_vItems.size();
	m_vItems.emplace_back();
	CItemInfo &Info = m_vItems.back();
	Info.m_Type = Type;
	Info.m_Id = Id;
	Info.m_Size = Size;

	// copy data
	if(Size > 0)
	{
		Info.m_pData = malloc(Size);
		mem_copy(Info.m_pData, pData, Size);
	}
	else
	{
		Info.m_pData = nullptr;
	}

	// link
	CItemTypeInfo &ItemType = m_ItemTypes[Type];
	Info.m_Prev = ItemType.m_Last;
	Info.m_Next = -1;

	if(ItemType.m_Last != -1)
	{
		m_vItems[ItemType.m_Last].m_Next = NumItems;
	}
	ItemType.m_Last = NumItems;

	if(ItemType.m_First == -1)
	{
		ItemType.m_First = NumItems;
	}

	ItemType.m_Num++;
	return NumItems;
}

// TexStudio: compressed data of the last cached save (co-create saves: unchanged layers, images, envelopes aren't
// compressed again, and give the same bytes, so only changed parts are sent to the server)
static std::mutex s_CompressCacheMutex;
using TCompressCache = std::map<std::string, std::vector<unsigned char>>;
static std::map<std::string, TCompressCache> s_CompressCaches; // per slot (map); the last few maps saved are kept
static std::vector<std::string> s_vCompressCacheOrder; // oldest first

// TexStudio: a fast 256 bit content key (4 lanes over 8 byte words + size), for the compression cache: reading
// hundreds of MB of layers with sha256 took seconds
static std::string FastContentKey(const void *pData, size_t Size, int Level)
{
	constexpr uint64_t P1 = 0x9E3779B185EBCA87ULL, P2 = 0xC2B2AE3D27D4EB4FULL;
	uint64_t aLane[4] = {P1 ^ Size, P2 + Size, (P1 * 3) ^ (uint64_t)Level, P2 * 5};
	const unsigned char *p = static_cast<const unsigned char *>(pData);
	size_t i = 0;
	for(; i + 32 <= Size; i += 32)
	{
		for(int l = 0; l < 4; l++)
		{
			uint64_t Word;
			std::memcpy(&Word, p + i + l * 8, 8);
			aLane[l] += Word * P2;
			aLane[l] = (aLane[l] << 31) | (aLane[l] >> 33);
			aLane[l] *= P1;
		}
	}
	for(; i < Size; i++)
	{
		aLane[i & 3] ^= p[i] + 0x9E37ULL * (i + 1);
		aLane[i & 3] *= P1;
	}
	for(int Round = 0; Round < 2; Round++)
		for(int l = 0; l < 4; l++)
		{
			aLane[l] ^= aLane[(l + 1) & 3] >> 29;
			aLane[l] *= P2;
			aLane[l] ^= aLane[l] >> 32;
		}
	std::string Key((const char *)aLane, sizeof(aLane));
	Key += std::to_string(Size) + ":" + std::to_string(Level);
	return Key;
}

// TexStudio: the content key of a CTile array as it will be saved, with the tile flags rewritten the way
// CLayerTiles::PrepareForSave rewrites them (keep the transform flags, take the opaque flag from the image).
// Hashing the fixed-up form lets the capture run in the background without touching the editor's tiles.
static std::string FastContentKeyTiles(const void *pData, size_t Size, int Level, const unsigned char *pTileFlags)
{
	constexpr uint64_t P1 = 0x9E3779B185EBCA87ULL, P2 = 0xC2B2AE3D27D4EB4FULL;
	constexpr unsigned char Keep = 1 | 2 | 8; // TILEFLAG_XFLIP | TILEFLAG_YFLIP | TILEFLAG_ROTATE
	uint64_t aLane[4] = {P1 ^ Size, P2 + Size, (P1 * 3) ^ (uint64_t)Level, P2 * 5};
	const unsigned char *p = static_cast<const unsigned char *>(pData);
	const auto &&FixedWord = [&](size_t Offset) {
		uint64_t Word;
		std::memcpy(&Word, p + Offset, 8);
		// two CTiles per word: index at bytes 0 and 4, flags at bytes 1 and 5
		for(int Half = 0; Half < 2; Half++)
		{
			const unsigned char Index = p[Offset + Half * 4];
			const unsigned char Flags = (p[Offset + Half * 4 + 1] & Keep) | (pTileFlags != nullptr ? pTileFlags[Index] : 0);
			Word = (Word & ~(0xffULL << (Half * 32 + 8))) | ((uint64_t)Flags << (Half * 32 + 8));
		}
		return Word;
	};
	size_t i = 0;
	for(; i + 32 <= Size; i += 32)
	{
		for(int l = 0; l < 4; l++)
		{
			aLane[l] += FixedWord(i + l * 8) * P2;
			aLane[l] = (aLane[l] << 31) | (aLane[l] >> 33);
			aLane[l] *= P1;
		}
	}
	for(; i < Size; i++)
	{
		unsigned char Byte = p[i];
		if(i % 4 == 1)
			Byte = (Byte & Keep) | (pTileFlags != nullptr ? pTileFlags[p[i - 1]] : 0);
		aLane[i & 3] ^= Byte + 0x9E37ULL * (i + 1);
		aLane[i & 3] *= P1;
	}
	for(int Round = 0; Round < 2; Round++)
		for(int l = 0; l < 4; l++)
		{
			aLane[l] ^= aLane[(l + 1) & 3] >> 29;
			aLane[l] *= P2;
			aLane[l] ^= aLane[l] >> 32;
		}
	std::string Key((const char *)aLane, sizeof(aLane));
	Key += std::to_string(Size) + ":" + std::to_string(Level);
	return Key;
}

// TexStudio: rewrite the CTile flags of a captured copy, like CLayerTiles::PrepareForSave does in place
static void ApplyTileFlagFixup(unsigned char *pData, size_t Size, const unsigned char *pTileFlags)
{
	constexpr unsigned char Keep = 1 | 2 | 8; // TILEFLAG_XFLIP | TILEFLAG_YFLIP | TILEFLAG_ROTATE
	for(size_t i = 0; i + 4 <= Size; i += 4)
		pData[i + 1] = (pData[i + 1] & Keep) | (pTileFlags != nullptr ? pTileFlags[pData[i]] : 0);
}

int CDataFileWriter::AddData(size_t Size, const void *pData, ECompressionLevel CompressionLevel)
{
	dbg_assert(Size > 0 && pData != nullptr, "Data missing");
	dbg_assert(Size <= (size_t)std::numeric_limits<int>::max(), "Data too large");
	dbg_assert(m_vDatas.size() < (size_t)std::numeric_limits<int>::max(), "Too many data");

	CDataInfo Info;
	Info.m_UncompressedSize = Size;
	Info.m_pCompressedData = nullptr;
	Info.m_CompressedSize = 0;
	Info.m_CompressionLevel = CompressionLevel;
	Info.m_pUncompressedData = nullptr;
	if(m_CacheCompression && !m_TexStudioFastFormat) // TexStudio: .texmap has no zlib cache to reuse, skip hashing all layer bytes
	{
		// TexStudio: the same data as at the last cached save: its compressed bytes, nothing is copied or compressed
		Info.m_CacheKey = FastContentKey(pData, Size, (int)CompressionLevel);
		const std::lock_guard<std::mutex> Lock(s_CompressCacheMutex);
		TCompressCache &Cache = s_CompressCaches[m_CacheSlot];
		const auto Found = Cache.find(Info.m_CacheKey);
		if(Found != Cache.end())
		{
			Info.m_pCompressedData = malloc(Found->second.size());
			mem_copy(Info.m_pCompressedData, Found->second.data(), Found->second.size());
			Info.m_CompressedSize = Found->second.size();
		}
	}
	if(Info.m_pCompressedData == nullptr)
	{
		Info.m_pUncompressedData = malloc(Size);
		mem_copy(Info.m_pUncompressedData, pData, Size);
	}
	m_vDatas.emplace_back(std::move(Info));

	return m_vDatas.size() - 1;
}

int CDataFileWriter::AddDataDeferred(size_t Size, const void *pData, ECompressionLevel CompressionLevel, std::shared_ptr<const void> pKeepAlive)
{
	dbg_assert(Size > 0 && pData != nullptr, "Data missing");
	dbg_assert(Size <= (size_t)std::numeric_limits<int>::max(), "Data too large");
	dbg_assert(m_vDatas.size() < (size_t)std::numeric_limits<int>::max(), "Too many data");

	CDataInfo Info;
	Info.m_UncompressedSize = Size;
	Info.m_pCompressedData = nullptr;
	Info.m_CompressedSize = 0;
	Info.m_CompressionLevel = CompressionLevel;
	Info.m_pUncompressedData = nullptr;
	Info.m_pDeferredData = pData;
	Info.m_pKeepAlive = std::move(pKeepAlive);
	mem_capture_begin(pData); // TexStudio: the buffer stays alive until Finish() has read it
	m_vDatas.emplace_back(std::move(Info));
	return m_vDatas.size() - 1;
}

int CDataFileWriter::AddDataDeferredTiles(size_t Size, const void *pData, ECompressionLevel CompressionLevel, std::shared_ptr<const void> pKeepAlive, const unsigned char *pTileFlags)
{
	const int Index = AddDataDeferred(Size, pData, CompressionLevel, std::move(pKeepAlive));
	CDataInfo &Info = m_vDatas[Index];
	Info.m_TileFixup = true;
	Info.m_HasTileFlags = pTileFlags != nullptr;
	if(pTileFlags != nullptr)
		mem_copy(Info.m_aTileFlags, pTileFlags, sizeof(Info.m_aTileFlags));
	return Index;
}

int CDataFileWriter::AddDataZeros(size_t Size, ECompressionLevel CompressionLevel)
{
	dbg_assert(Size > 0, "Data missing");
	dbg_assert(Size <= (size_t)std::numeric_limits<int>::max(), "Data too large");
	dbg_assert(m_vDatas.size() < (size_t)std::numeric_limits<int>::max(), "Too many data");

	CDataInfo Info;
	Info.m_UncompressedSize = Size;
	Info.m_pCompressedData = nullptr;
	Info.m_CompressedSize = 0;
	Info.m_CompressionLevel = CompressionLevel;
	Info.m_pUncompressedData = nullptr;
	Info.m_Zeros = true;
	if(m_CacheCompression && !m_TexStudioFastFormat)
	{
		// TexStudio: zero blocks are known without reading anything: their cache key is just the size
		Info.m_CacheKey = "zeros:" + std::to_string(Size) + ":" + std::to_string((int)CompressionLevel);
		const std::lock_guard<std::mutex> Lock(s_CompressCacheMutex);
		TCompressCache &Cache = s_CompressCaches[m_CacheSlot];
		const auto Found = Cache.find(Info.m_CacheKey);
		if(Found != Cache.end())
		{
			Info.m_pCompressedData = malloc(Found->second.size());
			mem_copy(Info.m_pCompressedData, Found->second.data(), Found->second.size());
			Info.m_CompressedSize = Found->second.size();
		}
	}
	m_vDatas.emplace_back(std::move(Info));
	return m_vDatas.size() - 1;
}

int CDataFileWriter::AddDataSwapped(size_t Size, const void *pData)
{
	dbg_assert(Size > 0 && pData != nullptr, "Data missing");
	dbg_assert(Size <= (size_t)std::numeric_limits<int>::max(), "Data too large");
	dbg_assert(m_vDatas.size() < (size_t)std::numeric_limits<int>::max(), "Too many data");
	dbg_assert(Size % sizeof(int) == 0, "Invalid data boundary");

#if defined(CONF_ARCH_ENDIAN_BIG)
	void *pSwapped = malloc(Size); // temporary buffer that we use during compression
	mem_copy(pSwapped, pData, Size);
	swap_endian(pSwapped, sizeof(int), Size / sizeof(int));
	int Index = AddData(Size, pSwapped);
	free(pSwapped);
	return Index;
#else
	return AddData(Size, pData);
#endif
}

int CDataFileWriter::AddDataString(const char *pStr)
{
	dbg_assert(pStr != nullptr, "Data missing");

	if(pStr[0] == '\0')
	{
		return -1;
	}
	return AddData(str_length(pStr) + 1, pStr);
}

static int CompressionLevelToZlib(CDataFileWriter::ECompressionLevel CompressionLevel)
{
	switch(CompressionLevel)
	{
	case CDataFileWriter::COMPRESSION_DEFAULT:
		return Z_DEFAULT_COMPRESSION;
	case CDataFileWriter::COMPRESSION_BEST:
		return Z_BEST_COMPRESSION;
	case CDataFileWriter::COMPRESSION_FAST:
		return Z_BEST_SPEED;
	default:
		dbg_assert_failed("Invalid CompressionLevel: %d", static_cast<int>(CompressionLevel));
	}
}


void CDataFileWriter::Finish()
{
	dbg_assert((bool)m_File, "File not open");

	std::map<std::string, std::vector<unsigned char>> UsedCache;
	const int64_t FinishStart = time_get_impl();
	int NumCached = 0;
	size_t RawBytes = 0;
	// Compress data. This takes the majority of the time when saving a datafile,
	// so it's delayed until the end so it can be off-loaded to another thread.
	// TexStudio: the data that needs compressing is compressed on all CPU cores at once (biggest first)
	std::vector<size_t> vToCompress;
	for(size_t i = 0; i < m_vDatas.size(); i++)
		if(m_vDatas[i].m_pCompressedData == nullptr)
			vToCompress.push_back(i);
	std::sort(vToCompress.begin(), vToCompress.end(), [&](size_t a, size_t b) { return m_vDatas[a].m_UncompressedSize > m_vDatas[b].m_UncompressedSize; });
	std::atomic<int> NumReused{0};
	{
		std::atomic<size_t> Next{0};
		const auto &&Work = [&]() {
			for(size_t n = Next++; n < vToCompress.size(); n = Next++)
			{
				CDataInfo &DataInfo = m_vDatas[vToCompress[n]];
				// TexStudio: deferred capture: hash/copy the referenced buffer here, on the background job,
				// instead of on the editor thread while saving. Unchanged blocks hit the compression cache
				// and are never copied or compressed again.
				if(DataInfo.m_pDeferredData != nullptr)
				{
					const unsigned char *pTileFlags = DataInfo.m_HasTileFlags ? DataInfo.m_aTileFlags : nullptr;
					if(m_CacheCompression && !m_TexStudioFastFormat)
					{
						DataInfo.m_CacheKey = DataInfo.m_TileFixup ? FastContentKeyTiles(DataInfo.m_pDeferredData, DataInfo.m_UncompressedSize, (int)DataInfo.m_CompressionLevel, pTileFlags) : FastContentKey(DataInfo.m_pDeferredData, DataInfo.m_UncompressedSize, (int)DataInfo.m_CompressionLevel);
						const std::lock_guard<std::mutex> Lock(s_CompressCacheMutex);
						const auto Slot = s_CompressCaches.find(m_CacheSlot);
						if(Slot != s_CompressCaches.end())
						{
							const auto Found = Slot->second.find(DataInfo.m_CacheKey);
							if(Found != Slot->second.end())
							{
								DataInfo.m_pCompressedData = malloc(Found->second.size());
								mem_copy(DataInfo.m_pCompressedData, Found->second.data(), Found->second.size());
								DataInfo.m_CompressedSize = Found->second.size();
								NumReused++;
							}
						}
					}
					if(DataInfo.m_pCompressedData == nullptr)
					{
						DataInfo.m_pUncompressedData = malloc(DataInfo.m_UncompressedSize);
						mem_copy(DataInfo.m_pUncompressedData, DataInfo.m_pDeferredData, DataInfo.m_UncompressedSize);
						if(DataInfo.m_TileFixup)
							ApplyTileFlagFixup(static_cast<unsigned char *>(DataInfo.m_pUncompressedData), DataInfo.m_UncompressedSize, pTileFlags);
					}
					mem_capture_end(DataInfo.m_pDeferredData);
					DataInfo.m_pDeferredData = nullptr;
					DataInfo.m_pKeepAlive.reset();
					if(DataInfo.m_pCompressedData != nullptr)
						continue; // reused from the cache: nothing to compress
				}
				if(DataInfo.m_Zeros && DataInfo.m_pUncompressedData == nullptr)
				{
					DataInfo.m_pUncompressedData = malloc(DataInfo.m_UncompressedSize);
					mem_zero(static_cast<unsigned char *>(DataInfo.m_pUncompressedData), DataInfo.m_UncompressedSize);
				}
				if(m_TexStudioFastFormat)
				{
					// TexStudio: .texmap blocks are raw/RLE, encoded here on the same thread pool
					TexMapEncodeData(static_cast<unsigned char *>(DataInfo.m_pUncompressedData), DataInfo.m_UncompressedSize, &DataInfo.m_pCompressedData, &DataInfo.m_CompressedSize);
				}
				else
				{
					unsigned long CompressedSize = compressBound(DataInfo.m_UncompressedSize);
					DataInfo.m_pCompressedData = malloc(CompressedSize);
					const int Result = compress2(static_cast<Bytef *>(DataInfo.m_pCompressedData), &CompressedSize, static_cast<Bytef *>(DataInfo.m_pUncompressedData), DataInfo.m_UncompressedSize, CompressionLevelToZlib(DataInfo.m_CompressionLevel));
					DataInfo.m_CompressedSize = CompressedSize;
					dbg_assert(Result == Z_OK, "datafile zlib compression failed with error %d", Result);
				}
				free(DataInfo.m_pUncompressedData);
				DataInfo.m_pUncompressedData = nullptr;
			}
		};
		// TexStudio: co-create saves leave cores for the game, so saving does not make it lag
		const int NumThreads = m_BackgroundFriendly ? std::clamp((int)std::thread::hardware_concurrency() - 2, 1, 8) : std::clamp((int)std::thread::hardware_concurrency(), 1, 16);
		std::vector<std::thread> vThreads;
		for(int t = 1; t < NumThreads && t < (int)vToCompress.size(); t++)
			vThreads.emplace_back(Work);
		Work();
		for(std::thread &Thread : vThreads)
			Thread.join();
	}
	NumCached = (int)(m_vDatas.size() - vToCompress.size()) + NumReused.load();
	for(CDataInfo &DataInfo : m_vDatas)
	{
		if(m_CacheCompression || m_TexStudioFastFormat)
			RawBytes += DataInfo.m_UncompressedSize;
		if(m_CacheCompression && !m_TexStudioFastFormat && !DataInfo.m_CacheKey.empty())
			UsedCache.emplace(DataInfo.m_CacheKey, std::vector<unsigned char>(static_cast<unsigned char *>(DataInfo.m_pCompressedData), static_cast<unsigned char *>(DataInfo.m_pCompressedData) + DataInfo.m_CompressedSize));
	}
	if(m_CacheCompression && !m_TexStudioFastFormat)
	{
		// only what this save used is kept for its map, and only the last 3 maps saved (memory stays small)
		const std::lock_guard<std::mutex> Lock(s_CompressCacheMutex);
		s_CompressCaches[m_CacheSlot] = std::move(UsedCache);
		s_vCompressCacheOrder.erase(std::remove(s_vCompressCacheOrder.begin(), s_vCompressCacheOrder.end(), m_CacheSlot), s_vCompressCacheOrder.end());
		s_vCompressCacheOrder.push_back(m_CacheSlot);
		while(s_vCompressCacheOrder.size() > 3)
		{
			s_CompressCaches.erase(s_vCompressCacheOrder.front());
			s_vCompressCacheOrder.erase(s_vCompressCacheOrder.begin());
		}
		log_info("datafile", "cached save: %d data, %d reused, %d MB raw, compressing %d ms", (int)m_vDatas.size(), NumCached, (int)(RawBytes >> 20), (int)((time_get_impl() - FinishStart) * 1000 / time_freq()));
	}

	if(m_TexStudioFastFormat)
	{
		size_t StoredBytes = 0;
		for(const CDataInfo &DataInfo : m_vDatas)
			StoredBytes += DataInfo.m_CompressedSize;
		log_info("datafile", "texmap save: %d data, %d MB raw, %d MB stored, encoding %d ms", (int)m_vDatas.size(), (int)(RawBytes >> 20), (int)(StoredBytes >> 20), (int)((time_get_impl() - FinishStart) * 1000 / time_freq()));
	}

	// Calculate total size of items
	int64_t ItemSize = 0;
	for(const CItemInfo &ItemInfo : m_vItems)
	{
		ItemSize += ItemInfo.m_Size;
		ItemSize += sizeof(CDatafileItem);
	}

	// Calculate total size of data
	int64_t DataSize = 0;
	for(const CDataInfo &DataInfo : m_vDatas)
	{
		DataSize += DataInfo.m_CompressedSize;
	}

	// Calculate complete file size
	const int64_t TypesSize = m_ItemTypes.size() * sizeof(CDatafileItemType);
	const int64_t HeaderSize = sizeof(CDatafileHeader);
	const int64_t OffsetSize = (m_vItems.size() + m_vDatas.size() * 2) * sizeof(int); // ItemOffsets, DataOffsets, DataUncompressedSizes
	const int64_t SwapSize = HeaderSize + TypesSize + OffsetSize + ItemSize;
	const int64_t FileSize = SwapSize + DataSize;

	// This also ensures that SwapSize, ItemSize and DataSize are valid.
	dbg_assert(FileSize <= (int64_t)std::numeric_limits<int>::max(), "File size too large");

	// Construct and write header
	{
		CDatafileHeader Header;
		if(m_TexStudioFastFormat)
		{
			// TexStudio: .texmap magic, so standard clients reject the file instead of misreading raw/RLE blocks as zlib
			Header.m_aId[0] = 'T';
			Header.m_aId[1] = 'E';
			Header.m_aId[2] = 'X';
			Header.m_aId[3] = 'M';
		}
		else
		{
			Header.m_aId[0] = 'D';
			Header.m_aId[1] = 'A';
			Header.m_aId[2] = 'T';
			Header.m_aId[3] = 'A';
		}
		Header.m_Version = 4;
		Header.m_Size = FileSize - Header.SizeOffset();
		Header.m_Swaplen = SwapSize - Header.SizeOffset();
		Header.m_NumItemTypes = m_ItemTypes.size();
		Header.m_NumItems = m_vItems.size();
		Header.m_NumRawData = m_vDatas.size();
		Header.m_ItemSize = ItemSize;
		Header.m_DataSize = DataSize;

		SwapEndianInPlace(&Header);
		io_write(m_File, &Header, sizeof(Header));
	}

	// Write item types
	int ItemCount = 0;
	for(const auto &[Type, ItemType] : m_ItemTypes)
	{
		dbg_assert(ItemType.m_Num > 0, "Invalid ItemType.m_Num: %d", ItemType.m_Num);

		CDatafileItemType Info;
		Info.m_Type = Type;
		Info.m_Start = ItemCount;
		Info.m_Num = ItemType.m_Num;

		SwapEndianInPlace(&Info);
		io_write(m_File, &Info, sizeof(Info));
		ItemCount += ItemType.m_Num;
	}

	// Write item offsets sorted by type
	int ItemOffset = 0;
	for(const auto &[Type, ItemType] : m_ItemTypes)
	{
		// Write all items offsets of this type
		for(int ItemIndex = ItemType.m_First; ItemIndex != -1; ItemIndex = m_vItems[ItemIndex].m_Next)
		{
			const int ItemOffsetWrite = SwapEndianInt(ItemOffset);
			io_write(m_File, &ItemOffsetWrite, sizeof(ItemOffsetWrite));
			ItemOffset += m_vItems[ItemIndex].m_Size + sizeof(CDatafileItem);
		}
	}

	// Write data offsets
	int DataOffset = 0;
	for(const CDataInfo &DataInfo : m_vDatas)
	{
		const int DataOffsetWrite = SwapEndianInt(DataOffset);
		io_write(m_File, &DataOffsetWrite, sizeof(DataOffsetWrite));
		DataOffset += DataInfo.m_CompressedSize;
	}

	// Write data uncompressed sizes
	for(const CDataInfo &DataInfo : m_vDatas)
	{
		const int UncompressedSizeWrite = SwapEndianInt(DataInfo.m_UncompressedSize);
		io_write(m_File, &UncompressedSizeWrite, sizeof(UncompressedSizeWrite));
	}

	// Write items sorted by type
	for(const auto &[Type, ItemType] : m_ItemTypes)
	{
		// Write all items of this type
		for(int ItemIndex = ItemType.m_First; ItemIndex != -1; ItemIndex = m_vItems[ItemIndex].m_Next)
		{
			CDatafileItem Item;
			Item.m_TypeAndId = ((unsigned)Type << 16u) | (unsigned)m_vItems[ItemIndex].m_Id;
			Item.m_Size = m_vItems[ItemIndex].m_Size;

			SwapEndianInPlace(&Item);
			io_write(m_File, &Item, sizeof(Item));

			if(m_vItems[ItemIndex].m_pData != nullptr)
			{
				SwapEndianInPlace(m_vItems[ItemIndex].m_pData, m_vItems[ItemIndex].m_Size);
				io_write(m_File, m_vItems[ItemIndex].m_pData, m_vItems[ItemIndex].m_Size);
				free(m_vItems[ItemIndex].m_pData);
				m_vItems[ItemIndex].m_pData = nullptr;
			}
		}
	}

	// Write data
	for(CDataInfo &DataInfo : m_vDatas)
	{
		io_write(m_File, DataInfo.m_pCompressedData, DataInfo.m_CompressedSize);
		free(DataInfo.m_pCompressedData);
		DataInfo.m_pCompressedData = nullptr;
	}

	io_close(m_File);
	m_File = nullptr;
}
