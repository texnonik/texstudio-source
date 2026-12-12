/* (c) Magnus Auvinen. See licence.txt in the root of the distribution for more information. */
/* If you are missing that file, acquire a complete release at teeworlds.com.                */
#ifndef ENGINE_SHARED_DEMO_H
#define ENGINE_SHARED_DEMO_H

#include "snapshot.h"

#include <base/bytes.h>
#include <base/hash.h>
#include <base/mem.h>
#include <base/str.h>

#include <engine/demo.h>
#include <engine/shared/protocol.h>

#include <functional>
#include <vector>

typedef std::function<void()> TUpdateIntraTimesFunc;

// TexStudio: demo continuation across a same-map reload. The updated map is
// embedded in the demo as chunks of type 0 (unused by the standard format):
// standard players decompress and ignore them, TexStudio reassembles the map
// and switches to it at the segment tick during playback. Payload layout
// (all integers big-endian): magic "TXDM", version u8, reserved u8,
// name length u16, map SHA256 (32 bytes), map CRC u32, total map size u32,
// data offset u32, data length u32, map name bytes, map data bytes.
namespace DemoMapUpdate
{
inline constexpr unsigned char VERSION = 1;
inline constexpr int HEADER_SIZE = 56;
inline constexpr int MAX_NAME_LENGTH = 255;
inline constexpr unsigned MAX_MAP_SIZE = 256u * 1024u * 1024u;
// Small enough that the variable-int + huffman encoding in
// CDemoRecorder::Write always fits its 64 KiB buffers.
inline constexpr int DATA_PER_CHUNK = 24 * 1024;

struct SHeader
{
	char m_aName[MAX_NAME_LENGTH + 1] = "";
	SHA256_DIGEST m_Sha256 = {};
	unsigned m_Crc = 0;
	unsigned m_TotalSize = 0;
	unsigned m_Offset = 0;
	unsigned m_DataSize = 0;
};

inline int EncodeHeader(unsigned char *pDst, int DstSize, const SHeader &Header)
{
	const int NameLength = str_length(Header.m_aName);
	if(NameLength <= 0 || NameLength > MAX_NAME_LENGTH || DstSize < HEADER_SIZE + NameLength)
		return -1;
	mem_copy(pDst, "TXDM", 4);
	pDst[4] = VERSION;
	pDst[5] = 0;
	pDst[6] = (unsigned char)(NameLength >> 8);
	pDst[7] = (unsigned char)NameLength;
	mem_copy(pDst + 8, Header.m_Sha256.data, sizeof(Header.m_Sha256.data));
	uint_to_bytes_be(pDst + 40, Header.m_Crc);
	uint_to_bytes_be(pDst + 44, Header.m_TotalSize);
	uint_to_bytes_be(pDst + 48, Header.m_Offset);
	uint_to_bytes_be(pDst + 52, Header.m_DataSize);
	mem_copy(pDst + HEADER_SIZE, Header.m_aName, NameLength);
	return HEADER_SIZE + NameLength;
}

// Returns the payload offset of the map data, or -1 if invalid. The payload
// may carry up to 3 zero padding bytes after the data (chunk alignment).
inline int DecodeHeader(const unsigned char *pSrc, int SrcSize, SHeader *pHeader)
{
	if(pSrc == nullptr || SrcSize < HEADER_SIZE || mem_comp(pSrc, "TXDM", 4) != 0 || pSrc[4] != VERSION)
		return -1;
	const int NameLength = (pSrc[6] << 8) | pSrc[7];
	if(NameLength <= 0 || NameLength > MAX_NAME_LENGTH || SrcSize < HEADER_SIZE + NameLength)
		return -1;
	mem_copy(pHeader->m_aName, pSrc + HEADER_SIZE, NameLength);
	pHeader->m_aName[NameLength] = '\0';
	if(!str_valid_filename(pHeader->m_aName))
		return -1;
	mem_copy(pHeader->m_Sha256.data, pSrc + 8, sizeof(pHeader->m_Sha256.data));
	pHeader->m_Crc = bytes_be_to_uint(pSrc + 40);
	pHeader->m_TotalSize = bytes_be_to_uint(pSrc + 44);
	pHeader->m_Offset = bytes_be_to_uint(pSrc + 48);
	pHeader->m_DataSize = bytes_be_to_uint(pSrc + 52);
	if(pHeader->m_TotalSize == 0 || pHeader->m_TotalSize > MAX_MAP_SIZE ||
		pHeader->m_Offset >= pHeader->m_TotalSize || pHeader->m_DataSize == 0 ||
		pHeader->m_DataSize > pHeader->m_TotalSize - pHeader->m_Offset ||
		pHeader->m_DataSize > (unsigned)DATA_PER_CHUNK ||
		SrcSize < HEADER_SIZE + NameLength + (int)pHeader->m_DataSize)
		return -1;
	return HEADER_SIZE + NameLength;
}

// Demo tick for the first snapshot after a reload: keep the offset when the
// server tick kept running (staged in-place swap), otherwise shift the
// offset so the demo tick continues right after the last recorded tick
// instead of going backwards when the server tick reset.
inline int AdjustTickForContinue(int Tick, int LastTickMarker, int *pTickOffset)
{
	int DemoTick = Tick + *pTickOffset;
	if(LastTickMarker >= 0 && DemoTick <= LastTickMarker)
	{
		*pTickOffset += LastTickMarker + 1 - DemoTick;
		DemoTick = LastTickMarker + 1;
	}
	return DemoTick;
}
} // namespace DemoMapUpdate

class CSnapshotDelta;
class IStorage;

class CDemoRecorder : public IDemoRecorder
{
	IStorage *m_pStorage;

	IOHANDLE m_File;
	char m_aCurrentFilename[IO_MAX_PATH_LENGTH];
	int m_LastTickMarker;
	int m_LastKeyFrame;
	int m_FirstTick;

	CSnapshotBuffer m_LastSnapshotData;
	CSnapshotDelta *m_pSnapshotDelta;

	int m_NumTimelineMarkers;
	int m_aTimelineMarkers[MAX_TIMELINE_MARKERS];

	bool m_NoMapData;

	// TexStudio: continuation across a same-map reload (see DemoMapUpdate).
	// Recorded ticks are server tick + m_TickOffset; the offset grows when
	// the server tick resets on reload so demo ticks stay monotonic.
	int m_TickOffset = 0;
	bool m_PendingContinue = false;
	bool m_HasMapSha256 = false;
	SHA256_DIGEST m_MapSha256 = {};
	char m_aMapName[DemoMapUpdate::MAX_NAME_LENGTH + 1] = "";
	bool WriteMapUpdateChunk(const DemoMapUpdate::SHeader &Header, const unsigned char *pData);

	DEMOFUNC_FILTER m_pfnFilter;
	void *m_pUser;

	void WriteTickMarker(int Tick, bool Keyframe);
	bool Write(int Type, const void *pData, int Size);

public:
	CDemoRecorder(CSnapshotDelta *pSnapshotDelta, bool NoMapData = false);
	CDemoRecorder() = default;
	~CDemoRecorder() override;

	int Start(IStorage *pStorage, const char *pFilename, const char *pNetversion, const char *pMap, const SHA256_DIGEST &Sha256, unsigned MapCrc, const char *pType, unsigned MapSize, unsigned char *pMapData, IOHANDLE MapFile, DEMOFUNC_FILTER pfnFilter, void *pUser);
	int Stop(IDemoRecorder::EStopMode Mode, const char *pTargetFilename = "") override;

	void AddDemoMarker();
	void AddDemoMarker(int Tick);

	// TexStudio: the same map is about to reload / has reloaded while this
	// recorder keeps recording into the same file. Prepare only arms the
	// tick adjustment and a keyframe (used as soon as the reload is known,
	// before the new map is loaded); Continue additionally embeds the new
	// map as type-0 chunks when its SHA256 differs from the recorded one.
	void PrepareContinueOnReload();
	void ContinueOnReload(const char *pMap, const SHA256_DIGEST &Sha256, unsigned MapCrc, unsigned MapSize, IOHANDLE MapFile);
	// Not an overload of the IOHANDLE version: IOHANDLE is void*, so an
	// unsigned char* map buffer would silently resolve to the file
	// version and be treated as a FILE* (crash in io_seek on save).
	void ContinueOnReloadWithMapData(const char *pMap, const SHA256_DIGEST &Sha256, unsigned MapCrc, unsigned MapSize, const void *pMapData);

	void RecordSnapshot(int Tick, const void *pData, int Size);
	void RecordMessage(const void *pData, int Size);

	bool IsRecording() const override { return m_File != nullptr; }
	const char *CurrentFilename() const override { return m_aCurrentFilename; }

	bool HasMarkers() const override { return m_NumTimelineMarkers > 0; }
	int Length() const override { return (m_LastTickMarker - m_FirstTick) / SERVER_TICK_SPEED; }
};

class CDemoPlayer : public IDemoPlayer
{
public:
	class IListener
	{
	public:
		virtual ~IListener() = default;
		virtual void OnDemoPlayerSnapshot(void *pData, int Size) = 0;
		virtual void OnDemoPlayerMessage(void *pData, int Size) = 0;
		// TexStudio: a complete embedded map update (same-map reload) was
		// reassembled and its SHA256 verified during playback.
		virtual void OnDemoPlayerMapUpdate(const char *pMapName, const SHA256_DIGEST &Sha256, unsigned MapCrc, const void *pMapData, unsigned MapSize) {}

	};

	class CPlaybackInfo
	{
	public:
		CDemoHeader m_Header;
		CTimelineMarkers m_TimelineMarkers;

		IDemoPlayer::CInfo m_Info;

		int64_t m_LastUpdate;
		int64_t m_LastScan;
		int64_t m_CurrentTime;

		int m_NextTick;
		int m_PreviousTick;

		float m_IntraTick;
		float m_IntraTickSincePrev;
		float m_TickTime;

		bool m_LiveStateUpdating;
		int m_LiveStateFailedCount;
		int m_LiveStateUnchangedCount;
	};

	class CMapSegment
	{
	public:
		int m_Tick = -1; // first demo tick recorded on this map version
		char m_aName[DemoMapUpdate::MAX_NAME_LENGTH + 1] = "";
		SHA256_DIGEST m_Sha256 = {};
		unsigned m_Crc = 0;
		unsigned m_Size = 0;
		int64_t m_Filepos = 0; // first type-0 chunk of this update
	};

private:
	IListener *m_pListener;

	TUpdateIntraTimesFunc m_UpdateIntraTimesFunc;

	// Playback
	class CKeyFrame
	{
	public:
		int64_t m_Filepos;
		int m_Tick;

		CKeyFrame(int64_t Filepos, int Tick) :
			m_Filepos(Filepos), m_Tick(Tick)
		{
		}
	};

	IOHANDLE m_File;
	int64_t m_MapOffset;

	// TexStudio: embedded map updates found by ScanFile. A segment applies
	// from m_Tick (the first tick marker after its chunks) until the next
	// segment; seeking uses these to load the map version of the wanted tick.
	std::vector<CMapSegment> m_vMapSegments;
	// Reassembly of the map update currently being read in DoTick.
	std::vector<unsigned char> m_vMapUpdateData;
	DemoMapUpdate::SHeader m_MapUpdateHeader;
	unsigned m_MapUpdateReceived = 0;
	bool m_MapUpdateActive = false;
	void ResetMapUpdateAssembly();
	bool HandleMapUpdateChunk(const unsigned char *pData, int Size);

	char m_aFilename[IO_MAX_PATH_LENGTH];
	char m_aErrorMessage[256];
	std::vector<CKeyFrame> m_vKeyFrames;
	CMapInfo m_MapInfo;
	int m_SpeedIndex;

	CPlaybackInfo m_Info;
	unsigned char m_aCompressedSnapshotData[CSnapshot::MAX_SIZE];
	unsigned char m_aDecompressedSnapshotData[CSnapshot::MAX_SIZE];

	// Depending on the chunk header
	// this is either a full CSnapshot or a CSnapshotDelta.
	unsigned char m_aChunkData[CSnapshot::MAX_SIZE];
	// Storage for the full snapshot
	// where the delta gets unpacked into.
	CSnapshotBuffer m_Snapshot;
	CSnapshotBuffer m_LastSnapshotData;
	int m_LastSnapshotDataSize;
	CSnapshotDelta *m_pSnapshotDelta;
	CSnapshotDelta *m_pSnapshotDeltaSixup;

	bool m_UseVideo;
#if defined(CONF_VIDEORECORDER)
	bool m_WasRecording = false;
#endif

	enum EReadChunkHeaderResult
	{
		CHUNKHEADER_SUCCESS,
		CHUNKHEADER_ERROR,
		CHUNKHEADER_EOF,
	};
	EReadChunkHeaderResult ReadChunkHeader(int *pType, int *pSize, int *pTick);
	void DoTick();
	enum class EScanFileResult
	{
		SUCCESS,
		ERROR_RECOVERABLE,
		ERROR_UNRECOVERABLE,
	};
	EScanFileResult ScanFile();
	void UpdateTimes();

	int64_t Time();
	bool m_Sixup;

	CSnapshotDelta *SnapshotDelta();
	void Construct(CSnapshotDelta *pSnapshotDelta, CSnapshotDelta *pSnapshotDeltaSixup, bool UseVideo);

public:
	CDemoPlayer(CSnapshotDelta *pSnapshotDelta, CSnapshotDelta *pSnapshotDeltaSixup, bool UseVideo);
	CDemoPlayer(CSnapshotDelta *pSnapshotDelta, CSnapshotDelta *pSnapshotDeltaSixup, bool UseVideo, TUpdateIntraTimesFunc &&UpdateIntraTimesFunc);
	~CDemoPlayer() override;

	void SetListener(IListener *pListener);

	int Load(IStorage *pStorage, const char *pFilename, int StorageType);
	unsigned char *GetMapData(IStorage *pStorage);
	bool ExtractMap(IStorage *pStorage);
	// TexStudio: map-update segments and extraction of one segment's map to
	// downloadedmaps/<name>_<sha256>.map (verified against its SHA256).
	const std::vector<CMapSegment> &MapSegments() const { return m_vMapSegments; }
	bool ExtractMapSegment(IStorage *pStorage, const CMapSegment &Segment);
	void Play();
	void Pause() override;
	void Unpause() override;
	void Stop(const char *pErrorMessage = "");
	void SetSpeed(float Speed) override;
	void SetSpeedIndex(int SpeedIndex) override;
	void AdjustSpeedIndex(int Offset) override;
	bool SeekPercent(float Percent) override;
	bool SeekTime(float Seconds) override;
	bool SeekTick(ETickOffset TickOffset) override;
	bool SetPos(int WantedTick) override;
	const CInfo *BaseInfo() const override { return &m_Info.m_Info; }
	void GetDemoName(char *pBuffer, size_t BufferSize) const override;
	bool GetDemoInfo(IStorage *pStorage, const char *pFilename, int StorageType, CDemoHeader *pDemoHeader, CTimelineMarkers *pTimelineMarkers, CMapInfo *pMapInfo, IOHANDLE *pFile = nullptr, char *pErrorMessage = nullptr, size_t ErrorMessageSize = 0) const override;
	const char *Filename() const { return m_aFilename; }
	const char *ErrorMessage() const override { return m_aErrorMessage; }

	void Update(bool RealTime = true);
	bool IsSixup() const { return m_Sixup; }

	const CPlaybackInfo *Info() const { return &m_Info; }
	bool IsPlaying() const override { return m_File != nullptr; }
	const CMapInfo *GetMapInfo() const { return &m_MapInfo; }
};

class CDemoEditor : public IDemoEditor
{
	IStorage *m_pStorage;
	CSnapshotDelta *m_pSnapshotDelta;
	CSnapshotDelta *m_pSnapshotDeltaSixup;

public:
	virtual void Init(CSnapshotDelta *pSnapshotDelta, CSnapshotDelta *pSnapshotDeltaSixup, IStorage *pStorage);
	bool Slice(const char *pDemo, const char *pDst, int StartTick, int EndTick, DEMOFUNC_FILTER pfnFilter, void *pUser) override;
};

#endif
