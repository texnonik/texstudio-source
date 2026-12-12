#include "test.h"

#include <engine/shared/datafile.h>
#include <engine/shared/editor_protocol.h>
#include <engine/storage.h>

#include <game/mapitems_ex.h>

#include <gtest/gtest.h>

#include <base/io.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

TEST(Datafile, ExtendedType)
{
	std::unique_ptr<IStorage> pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr) << "Error creating local storage";

	CTestInfo Info;

	CMapItemTest ItemTest;
	ItemTest.m_Version = 1;
	ItemTest.m_aFields[0] = 1234;
	ItemTest.m_aFields[1] = 5678;
	ItemTest.m_Field3 = 9876;
	ItemTest.m_Field4 = 5432;

	{
		CDataFileWriter Writer;
		ASSERT_TRUE(Writer.Open(pStorage.get(), Info.m_aFilename));

		Writer.AddItem(MAPITEMTYPE_TEST, 0x8000, sizeof(ItemTest), &ItemTest);

		Writer.Finish();
	}

	{
		CDataFileReader Reader;
		ASSERT_TRUE(Reader.Open(pStorage.get(), Info.m_aFilename, IStorage::TYPE_ALL));

		int Start, Num;
		Reader.GetType(MAPITEMTYPE_TEST, &Start, &Num);
		EXPECT_EQ(Num, 1);

		int Index = Reader.FindItemIndex(MAPITEMTYPE_TEST, 0x8000);
		EXPECT_EQ(Start, Index);
		ASSERT_GE(Index, 0);
		ASSERT_EQ(Reader.GetItemSize(Index), (int)sizeof(ItemTest));

		int Type, Id;
		const CMapItemTest *pTest = (const CMapItemTest *)Reader.GetItem(Index, &Type, &Id);
		EXPECT_EQ(pTest, Reader.FindItem(MAPITEMTYPE_TEST, 0x8000));
		EXPECT_EQ(Type, MAPITEMTYPE_TEST);
		EXPECT_EQ(Id, 0x8000);

		EXPECT_EQ(pTest->m_Version, ItemTest.m_Version);
		EXPECT_EQ(pTest->m_aFields[0], ItemTest.m_aFields[0]);
		EXPECT_EQ(pTest->m_aFields[1], ItemTest.m_aFields[1]);
		EXPECT_EQ(pTest->m_Field3, ItemTest.m_Field3);
		EXPECT_EQ(pTest->m_Field4, ItemTest.m_Field4);

		Reader.Close();
	}

	if(!HasFailure())
	{
		pStorage->RemoveFile(Info.m_aFilename, IStorage::TYPE_SAVE);
	}
}

TEST(Datafile, StringData)
{
	std::unique_ptr<IStorage> pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr) << "Error creating local storage";

	CTestInfo Info;

	{
		CDataFileWriter Writer;
		ASSERT_TRUE(Writer.Open(pStorage.get(), Info.m_aFilename));

		EXPECT_EQ(Writer.AddDataString(""), -1); // Empty string is not added
		EXPECT_EQ(Writer.AddDataString("Abc"), 0);
		EXPECT_EQ(Writer.AddDataString("DDNet最好了"), 1);
		EXPECT_EQ(Writer.AddDataString("aβい🐘"), 2);
		EXPECT_EQ(Writer.AddData(3, "Abc"), 3); // Not zero-terminated
		EXPECT_EQ(Writer.AddData(7, "foo\0bar"), 4); // Early zero-terminator
		EXPECT_EQ(Writer.AddData(5, "xyz\xff\0"), 5); // Truncated UTF-8
		EXPECT_EQ(Writer.AddData(4, "XYZ\xff"), 6); // Truncated UTF-8 and not zero-terminated

		Writer.Finish();
	}

	{
		CDataFileReader Reader;
		ASSERT_TRUE(Reader.Open(pStorage.get(), Info.m_aFilename, IStorage::TYPE_ALL));

		EXPECT_EQ(Reader.GetDataString(-1000), nullptr);
		EXPECT_STREQ(Reader.GetDataString(-1), "");
		EXPECT_STREQ(Reader.GetDataString(0), "Abc");
		EXPECT_STREQ(Reader.GetDataString(1), "DDNet最好了");
		EXPECT_STREQ(Reader.GetDataString(2), "aβい🐘");
		EXPECT_EQ(Reader.GetDataString(3), nullptr);
		EXPECT_EQ(Reader.GetDataString(4), nullptr);
		EXPECT_EQ(Reader.GetDataString(5), nullptr);
		EXPECT_EQ(Reader.GetDataString(6), nullptr);
		EXPECT_EQ(Reader.GetDataString(1000), nullptr);

		Reader.Close();
	}

	if(!HasFailure())
	{
		pStorage->RemoveFile(Info.m_aFilename, IStorage::TYPE_SAVE);
	}
}

// TexStudio: .texmap fast format roundtrip (raw, RLE and incompressible blocks) and corrupt data rejection
TEST(Datafile, TexStudioFastFormat)
{
	std::unique_ptr<IStorage> pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr) << "Error creating local storage";

	CTestInfo Info;

	// sparse tile-like data: mostly empty 4 byte words
	std::vector<uint32_t> vSparse(25000, 0);
	for(size_t i = 0; i < vSparse.size(); i += 977)
		vSparse[i] = 0x01020304 + (uint32_t)i;
	// incompressible data
	std::vector<unsigned char> vRandom(10007);
	uint32_t State = 0x12345678;
	for(unsigned char &Byte : vRandom)
	{
		State = State * 1664525 + 1013904223;
		Byte = (unsigned char)(State >> 24);
	}
	// byte runs, not a multiple of 4
	std::vector<unsigned char> vRuns(5001, 'a');
	for(size_t i = 2500; i < vRuns.size(); i++)
		vRuns[i] = 'b';

	{
		CDataFileWriter Writer;
		Writer.m_TexStudioFastFormat = true;
		ASSERT_TRUE(Writer.Open(pStorage.get(), Info.m_aFilename));
		EXPECT_EQ(Writer.AddData(vSparse.size() * sizeof(uint32_t), vSparse.data()), 0);
		EXPECT_EQ(Writer.AddData(vRandom.size(), vRandom.data()), 1);
		EXPECT_EQ(Writer.AddData(vRuns.size(), vRuns.data()), 2);
		EXPECT_EQ(Writer.AddDataString("texmap"), 3);
		Writer.Finish();
	}

	// the file starts with the TEXM magic, so standard clients reject it
	void *pFileData = nullptr;
	unsigned FileSize = 0;
	ASSERT_TRUE(pStorage->ReadFile(Info.m_aFilename, IStorage::TYPE_SAVE, &pFileData, &FileSize));
	ASSERT_GE(FileSize, 36u);
	EXPECT_EQ(std::memcmp(pFileData, "TEXM", 4), 0);
	// sparse data must shrink drastically, the whole file stays far below the raw size
	EXPECT_LT(FileSize, vSparse.size() * sizeof(uint32_t) / 2);

	{
		CDataFileReader Reader;
		ASSERT_TRUE(Reader.Open(pStorage.get(), Info.m_aFilename, IStorage::TYPE_ALL));
		ASSERT_EQ(Reader.NumData(), 4);
		EXPECT_EQ(Reader.GetDataSize(0), (int)(vSparse.size() * sizeof(uint32_t)));
		EXPECT_EQ(std::memcmp(Reader.GetData(0), vSparse.data(), vSparse.size() * sizeof(uint32_t)), 0);
		EXPECT_EQ(Reader.GetDataSize(1), (int)vRandom.size());
		EXPECT_EQ(std::memcmp(Reader.GetData(1), vRandom.data(), vRandom.size()), 0);
		EXPECT_EQ(Reader.GetDataSize(2), (int)vRuns.size());
		EXPECT_EQ(std::memcmp(Reader.GetData(2), vRuns.data(), vRuns.size()), 0);
		EXPECT_STREQ(Reader.GetDataString(3), "texmap");
		Reader.Close();
	}

	// corrupt the codec byte of the first data block: loading that block must fail safely
	{
		int aHeader[8];
		std::memcpy(aHeader, (unsigned char *)pFileData + 4, sizeof(aHeader));
		// aHeader: version, size, swaplen, num item types, num items, num raw data, item size, data size
		const int DataStart = 36 + aHeader[3] * 12 + aHeader[4] * 4 + aHeader[5] * 8 + aHeader[6];
		ASSERT_LT(DataStart, (int)FileSize);
		((unsigned char *)pFileData)[DataStart] = 0xFF;
		IOHANDLE File = pStorage->OpenFile(Info.m_aFilename, IOFLAG_WRITE, IStorage::TYPE_SAVE);
		ASSERT_NE(File, nullptr);
		io_write(File, pFileData, FileSize);
		io_close(File);
	}
	free(pFileData);

	{
		CDataFileReader Reader;
		ASSERT_TRUE(Reader.Open(pStorage.get(), Info.m_aFilename, IStorage::TYPE_ALL));
		EXPECT_EQ(Reader.GetData(0), nullptr);
		Reader.Close();
	}

	if(!HasFailure())
	{
		pStorage->RemoveFile(Info.m_aFilename, IStorage::TYPE_SAVE);
	}
}

// TexStudio: changed-blocks co-create transfer (editor_protocol.h): only changed data blocks are sent,
// the receiver assembles the standard .map from the base it already has
TEST(Datafile, TexStudioChangedBlocks)
{
	std::unique_ptr<IStorage> pStorage = CreateLocalStorage();
	ASSERT_NE(pStorage, nullptr);

	// two maps with the same items, one data block changed
	const auto &&WriteMap = [&](const char *pFilename, const std::vector<char> &vChanged) {
		{
			CDataFileWriter Writer;
			EXPECT_TRUE(Writer.Open(pStorage.get(), pFilename));
			const std::vector<char> vSame(1000, 'a');
			const int Same = Writer.AddData(vSame.size(), vSame.data());
			const int Changed = Writer.AddData(vChanged.size(), vChanged.data());
			int aItem[2] = {Same, Changed};
			Writer.AddItem(1, 0, sizeof(aItem), aItem);
			Writer.Finish();
		}
		void *pData = nullptr;
		unsigned Size = 0;
		EXPECT_TRUE(pStorage->ReadFile(pFilename, IStorage::TYPE_SAVE, &pData, &Size));
		std::vector<uint8_t> vBytes(static_cast<uint8_t *>(pData), static_cast<uint8_t *>(pData) + Size);
		free(pData);
		return vBytes;
	};

	const std::vector<uint8_t> vBase = WriteMap("texstudio_blocks_base.map", std::vector<char>(2000, 'b'));
	const std::vector<uint8_t> vNew = WriteMap("texstudio_blocks_new.map", std::vector<char>(500, 'c'));

	EditorProtocol::CEditorPacker Packer;
	size_t Literal = 0;
	ASSERT_TRUE(EditorProtocol::AddChangedBlocks(Packer, vBase.data(), vBase.size(), vNew.data(), vNew.size(), &Literal));
	EXPECT_LT(Packer.m_vData.size(), vNew.size());
	EditorProtocol::CEditorUnpacker Unpacker(Packer.m_vData.data(), Packer.m_vData.size());
	std::vector<uint8_t> vAssembled;
	ASSERT_TRUE(EditorProtocol::ReadChangedBlocks(Unpacker, vBase.data(), vBase.size(), vAssembled));
	EXPECT_EQ(vAssembled, vNew);

	// a wrong base is rejected instead of assembling a corrupt map
	std::vector<uint8_t> vWrongBase = vBase;
	vWrongBase.resize(vWrongBase.size() / 2);
	EditorProtocol::CEditorUnpacker BadUnpacker(Packer.m_vData.data(), Packer.m_vData.size());
	std::vector<uint8_t> vBad;
	EXPECT_FALSE(EditorProtocol::ReadChangedBlocks(BadUnpacker, vWrongBase.data(), vWrongBase.size(), vBad));
}
