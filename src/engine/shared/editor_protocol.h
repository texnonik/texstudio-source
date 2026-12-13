#ifndef ENGINE_SHARED_EDITOR_PROTOCOL_H
#define ENGINE_SHARED_EDITOR_PROTOCOL_H

#include <base/hash.h>
#include <base/hash_ctxt.h>
#include <base/str.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Network protocol between the map editor and DDNet-EditorServer.
// TCP frames: u32 length (of type + payload), u8 type, payload.
// The server does not understand maps. It stores the map bytes and an ordered log of edit operations.
namespace EditorProtocol
{
inline constexpr int VERSION = 14; // 14: group/layer order + settings, envelopes, new/deleted layers as OP_STRUCT; TexStudio 4: edit areas, 5: areas only in game layers, 6: auto zones, 7: zone grid + grow by moving, 8: 128 people, free old zones, 9: delete one area, 10: admin password, saves send only changed parts, 11: Everyone area options, 12: tune_zone lines by non-admins, 13: saves/snapshots send changed data blocks only
inline constexpr int DEFAULT_PORT = 8103;
inline constexpr int DISCOVERY_PORTS = 10;
inline constexpr int MAX_EDITOR_CLIENTS = 128;
inline constexpr int MAX_GROUPS = 256;
inline constexpr int NAME_LENGTH = 64;
inline constexpr int PASSWORD_LENGTH = 64;
inline constexpr uint32_t MAX_FRAME_SIZE = 64 * 1024 * 1024;
inline constexpr uint32_t MAX_FRAME_SIZE_PREAUTH = 4 * 1024;
inline constexpr uint32_t MAX_FRAME_SIZE_NO_MAP = 8 * 1024 * 1024;
inline constexpr int SALT_SIZE = 16;
inline constexpr const char *const DISCOVERY_REQUEST = "DDEDITQ1";
inline constexpr const char *const DISCOVERY_RESPONSE = "DDEDITR1";
inline constexpr int DISCOVERY_MAGIC_SIZE = 8;

enum EPermission
{
	PERM_SAVE = 1 << 0,
	PERM_EDIT_ALL = 1 << 1,
	PERM_ADMIN = 1 << 2,
	FLAG_OWNER = 1 << 3,
	PERM_AUTO_RELOAD = 1 << 4,
	PERM_AREA_GROUPS = 1 << 5, // TexStudio: with edit areas, the ticked groups too only inside the areas (else everywhere)
	PERM_ZONE = 1 << 6, // TexStudio: the edit areas allow all tile layers of all groups (given with an auto zone)
	PERM_MASK = PERM_SAVE | PERM_EDIT_ALL | PERM_ADMIN | PERM_AUTO_RELOAD | PERM_AREA_GROUPS | PERM_ZONE,
};

enum EMessage
{
	// server to client
	S_CHALLENGE = 1, // u32 version, salt, u8 has password
	S_REJECT, // str reason
	S_WELCOME, // u8 client id, str server name, str map name, str game server
	S_ROSTER, // u8 num, {u8 id, str name, str skin, u8 custom colors, u32 body, u32 feet, u8 flags, u16 num, str groups..., u16 num, area...}..., u16 num, str map groups..., zone settings, u16 num, {str person, area}... (all zones of this map, also of people not here)
	S_SNAPSHOT, // u32 epoch, u32 seq, map bytes
	S_SNAPSHOT_RESULT, // u8 ESnapshotResult, u32 epoch, u32 seq
	S_OP, // u32 epoch, u32 seq, u8 author, op
	S_CURSOR, // u8 id, f32 x, f32 y, u8 cursor type
	S_NOTICE, // str text
	S_MAP_NAME, // str map name, the host loaded another map and its snapshot follows
	S_LOAD_RESULT, // u32 epoch, u32 seq
	S_BANS, // u8 num, {u32 id, str name}...
	S_SAVED, // u8 author, u8 reload the game server
	S_GAME_MAP, // TexStudio: str map path, to the host: the game server changed its map (sv_map in the game), save and open that one
	S_ZONE_MOVES, // TexStudio: to the admin who grew a zone: u16 num, {u32 x0, y0, x1, y1 (old place), u32 x, y (new top left)}..., u32 x0, y0, x1, y1 (the grown zone), then move the blocks there
	S_ZONE_VIEW, // TexStudio: to the person whose zone moved: s32 dx, dy (how far it moved), u32 x0, y0, x1, y1 (the zone now): the camera follows
	S_GAME_RCON, // TexStudio: str rcon password of the game server this server started, to admins (empty = no longer admin): they log in by themselves
	S_SAVE_FULL, // TexStudio: the server doesn't have the base of a C_SAVE_DELTA: send the whole map (C_SAVE / C_AUTOSAVE)
	S_SNAPSHOT_BLOCKS, // TexStudio: u32 epoch, u32 seq, 32 bytes sha256 of the base snapshot, 32 bytes sha256 of the new snapshot, changed blocks (see AddChangedBlocks)

	// client to server
	C_HELLO = 32, // u32 version, str name, str skin, u8 custom colors, u32 body, u32 feet, password response, owner response
	C_SNAPSHOT, // u32 base epoch, u32 base seq, u16 num, str groups..., game layers, map bytes
	C_OP, // u32 epoch, op
	C_CURSOR, // f32 x, f32 y, u8 cursor type
	C_SET_PERMISSIONS, // u8 id, u8 flags, u16 num, str groups...
	C_SAVE, // map bytes
	C_GROUPS, // u16 num, str groups..., game layers
	C_RESYNC, // TexStudio: optional 32 bytes sha256 of the snapshot the client already has (the server may answer with S_SNAPSHOT_BLOCKS)
	C_STOP,
	C_LOAD_MAP, // str save path, u16 num, str groups..., game layers, map bytes
	C_KICK, // u8 id, u8 ban
	C_UNBAN, // u32 id
	C_SET_AREAS, // TexStudio: u8 id, u16 num, area...
	C_ZONE_SETTINGS, // TexStudio: zone settings (admins)
	C_GROW_ZONE, // TexStudio: u8 id (255: by name, str person at the end: also somebody away), u8 side (0 left, 1 right, 2 up, 3 down), u32 tiles, u8 move, u32 x, u32 y (admins): the zone gets one more area on that side; with move the whole zone (and its blocks) goes to x, y first (its top left), because the side was taken
	C_CLEAR_ZONES, // TexStudio: (admins) the zones of people who are not here are removed on this map (their places become free)
	C_DELETE_AREA, // TexStudio: (admins) str person, u32 x0, y0, x1, y1: that area of the person (here or away) is removed on this map
	C_AUTOSAVE, // TexStudio: map bytes, like C_SAVE but without reloading the game server (the host's / an admin's timed save)
	C_ADMIN_LOGIN, // TexStudio: SecretResponse(salt, admin password), u8 automatic (sent on joining: no notice when the server has no admin password)
	C_SAVE_DELTA, // TexStudio: u8 autosave, 32 bytes sha256 of the base (the last saved file or the map snapshot), u32 new size, {u8 0, u32 len, bytes | u8 1, u32 base offset, u32 len}...
	C_SAVE_BLOCKS, // TexStudio: u8 autosave, 32 bytes sha256 of the base, changed blocks (see AddChangedBlocks); the server assembles the standard .map from its block store
};

// TexStudio: auto zones: somebody new (not an admin) gets a free rectangle of this size. The places start at (X, Y):
// 5 across, then the next row under them, 10 rows; place 51 starts the next block of 5 x 10 right of the first.
// Packed as: u8 flags (1 = on, 2 = any tele numbers, 4 = Everyone areas: all tile layers, 8 = Everyone areas: spawns, 16 / 32 = tune_zone lines: free numbers / any), u32 width, u32 height, u32 x, u32 y.
struct SZoneSettings
{
	bool m_On = false;
	bool m_AnyTele = false; // TexStudio: everybody may use tele numbers others already use (else only the host/admins)
	bool m_EveryoneAll = false; // TexStudio: the Everyone areas allow every tile layer of every group (else only the game layers)
	bool m_EveryoneSpawns = false; // TexStudio: everybody may place spawns in the Everyone areas (else only the host/admins)
	int m_TuneMode = 0; // TexStudio: who may add tune_zone lines: 0 the host and admins, 1 also others for zone numbers nobody else uses, 2 everybody any number
	int m_W = 500, m_H = 1000, m_X = 0, m_Y = 0;
};
inline constexpr int ZONE_COLUMNS = 5, ZONE_ROWS = 10, MAX_ZONE_PLACES = 10000;
// top left of zone place K (0 = the first)
inline void ZonePlace(const SZoneSettings &Zone, int K, int &X, int &Y)
{
	const int Block = K / (ZONE_COLUMNS * ZONE_ROWS), In = K % (ZONE_COLUMNS * ZONE_ROWS);
	X = Zone.m_X + (Block * ZONE_COLUMNS + In % ZONE_COLUMNS) * Zone.m_W;
	Y = Zone.m_Y + (In / ZONE_COLUMNS) * Zone.m_H;
}

// TexStudio: a rectangle (tiles, inclusive) of one group that somebody may edit without having the whole group.
// Packed as: str group, u32 x0, u32 y0, u32 x1, u32 y1.
inline constexpr int MAX_AREAS = 64;
// TexStudio: areas of this "person" are open to everybody (any tile layer); stored on the server like an away profile
inline constexpr const char *const EVERYONE_NAME = "Everyone";
struct SEditArea
{
	std::string m_Group;
	int m_X0, m_Y0, m_X1, m_Y1;
	bool Contains(int x, int y) const { return x >= m_X0 && x <= m_X1 && y >= m_Y0 && y <= m_Y1; }
};

// TexStudio: a quad (raw map bytes: the first 4 points are its corners, int x, y in 1/1024 pixels) lies inside the
// areas when all 4 corners are inside one of them (measured in tiles like the game layer, the right/bottom tile edge
// counts as inside)
inline bool QuadInsideAreas(const uint8_t *pQuad, const std::vector<const SEditArea *> &vpAreas)
{
	const auto &&Int = [&](size_t Pos) {
		uint32_t Value;
		std::memcpy(&Value, pQuad + Pos, sizeof(Value));
		return (int64_t)(int32_t)Value;
	};
	for(int Corner = 0; Corner < 4; Corner++)
	{
		const int64_t X = Int(Corner * 8), Y = Int(Corner * 8 + 4);
		const bool Inside = std::any_of(vpAreas.begin(), vpAreas.end(), [&](const SEditArea *pArea) {
			return X >= (int64_t)pArea->m_X0 * 32 * 1024 && X <= ((int64_t)pArea->m_X1 + 1) * 32 * 1024 &&
			       Y >= (int64_t)pArea->m_Y0 * 32 * 1024 && Y <= ((int64_t)pArea->m_Y1 + 1) * 32 * 1024;
		});
		if(!Inside)
			return false;
	}
	return true;
}

// TexStudio: every quad that was added, changed or removed between the two lists (same quads in any order count as
// unchanged) lies inside the areas
inline bool QuadChangesInsideAreas(const uint8_t *pOld, size_t NumOld, const uint8_t *pNew, size_t NumNew, size_t QuadSize, const std::vector<const SEditArea *> &vpAreas)
{
	if(QuadSize < 32)
		return false;
	std::vector<std::string> vOld;
	vOld.reserve(NumOld);
	for(size_t i = 0; i < NumOld; i++)
		vOld.emplace_back(reinterpret_cast<const char *>(pOld + i * QuadSize), QuadSize);
	std::sort(vOld.begin(), vOld.end());
	std::vector<bool> vUsed(vOld.size(), false);
	for(size_t i = 0; i < NumNew; i++)
	{
		const std::string Quad(reinterpret_cast<const char *>(pNew + i * QuadSize), QuadSize);
		auto It = std::lower_bound(vOld.begin(), vOld.end(), Quad);
		while(It != vOld.end() && *It == Quad && vUsed[It - vOld.begin()])
			++It;
		if(It != vOld.end() && *It == Quad)
			vUsed[It - vOld.begin()] = true; // the same quad as before
		else if(!QuadInsideAreas(pNew + i * QuadSize, vpAreas))
			return false; // added or changed outside
	}
	for(size_t i = 0; i < vOld.size(); i++)
		if(!vUsed[i] && !QuadInsideAreas(reinterpret_cast<const uint8_t *>(vOld[i].data()), vpAreas))
			return false; // removed or changed from outside
	return true;
}

enum ESnapshotResult
{
	SNAPSHOT_ACCEPTED = 0,
	SNAPSHOT_RETRY, // others edited in the meantime: apply their edits and upload again
	SNAPSHOT_STALE, // somebody else's snapshot won and will replace the map
	SNAPSHOT_DENIED,
};

enum EOperation
{
	OP_TILES = 1, // u16 group, u16 layer, u32 width, u32 height, u8 extra size, u32 num, {u32 index, CTile, extra}...
	OP_QUADS, // u16 group, u16 layer, u32 num, CQuad...
	OP_SOUNDS, // u16 group, u16 layer, u32 num, CSoundSource...
	OP_SETTINGS, // TexStudio: u16 0, u16 0, u16 num, {str old line ("" = add), str new line ("" = remove)}... (map settings; non-admins: only tune_zone lines)
	OP_STRUCT, // TexStudio: u16 0, u16 0, map info, settings, envelopes, groups with their layers (each layer: where it was
	// before, or new) and their settings; no tile data (tiles/quads follow as OP_TILES / OP_QUADS). Host and admins only
};

class CEditorPacker
{
public:
	std::vector<uint8_t> m_vData;

	void AddU8(uint8_t Value) { m_vData.push_back(Value); }
	void AddU16(uint16_t Value)
	{
		AddU8(Value & 0xff);
		AddU8(Value >> 8);
	}
	void AddU32(uint32_t Value)
	{
		AddU16(Value & 0xffff);
		AddU16(Value >> 16);
	}
	void AddF32(float Value)
	{
		uint32_t Raw;
		std::memcpy(&Raw, &Value, sizeof(Raw));
		AddU32(Raw);
	}
	void AddRaw(const void *pData, size_t Size)
	{
		const uint8_t *pBytes = static_cast<const uint8_t *>(pData);
		m_vData.insert(m_vData.end(), pBytes, pBytes + Size);
	}
	void AddStr(const char *pStr)
	{
		const size_t Length = str_length(pStr);
		AddU16(Length);
		AddRaw(pStr, Length);
	}
};

class CEditorUnpacker
{
	const uint8_t *m_pData;
	size_t m_Size;
	size_t m_Pos = 0;
	bool m_Error = false;

public:
	CEditorUnpacker(const void *pData, size_t Size) :
		m_pData(static_cast<const uint8_t *>(pData)), m_Size(Size) {}

	bool Error() const { return m_Error; }
	size_t Remaining() const { return m_Size - m_Pos; }
	const uint8_t *Current() const { return m_pData + m_Pos; }

	const uint8_t *GetRaw(size_t Size)
	{
		if(m_Error || Size > Remaining())
		{
			m_Error = true;
			return nullptr;
		}
		const uint8_t *pResult = Current();
		m_Pos += Size;
		return pResult;
	}
	uint8_t GetU8()
	{
		const uint8_t *pRaw = GetRaw(1);
		return pRaw ? pRaw[0] : 0;
	}
	uint16_t GetU16()
	{
		const uint8_t *pRaw = GetRaw(2);
		return pRaw ? (uint16_t)(pRaw[0] | (pRaw[1] << 8)) : 0;
	}
	uint32_t GetU32()
	{
		const uint8_t *pRaw = GetRaw(4);
		return pRaw ? ((uint32_t)pRaw[0] | ((uint32_t)pRaw[1] << 8) | ((uint32_t)pRaw[2] << 16) | ((uint32_t)pRaw[3] << 24)) : 0;
	}
	float GetF32()
	{
		const uint32_t Raw = GetU32();
		float Value;
		std::memcpy(&Value, &Raw, sizeof(Value));
		return Value;
	}
	std::string GetStr(size_t MaxLength = 1024)
	{
		const size_t Length = GetU16();
		const uint8_t *pRaw = GetRaw(Length);
		if(pRaw == nullptr || Length > MaxLength)
		{
			m_Error = true;
			return std::string();
		}
		std::string Result(reinterpret_cast<const char *>(pRaw), Length);
		if(!str_utf8_check(Result.c_str()))
		{
			m_Error = true;
			return std::string();
		}
		return Result;
	}
};

// TexStudio: the data blocks of a map file (datafile v3/v4: each layer's tiles, image, envelope points... compressed on
// its own) as {offset, size}; empty when it isn't a datafile. An unchanged layer gives the same bytes again, so a save
// sends only the blocks the server doesn't have yet (C_SAVE_DELTA).
inline std::vector<std::pair<size_t, size_t>> DatafileBlocks(const uint8_t *pData, size_t Size)
{
	std::vector<std::pair<size_t, size_t>> vBlocks;
	const auto &&U32 = [&](uint64_t Offset) -> uint64_t {
		return (uint64_t)pData[Offset] | ((uint64_t)pData[Offset + 1] << 8) | ((uint64_t)pData[Offset + 2] << 16) | ((uint64_t)pData[Offset + 3] << 24);
	};
	if(Size < 36 || (std::memcmp(pData, "DATA", 4) != 0 && std::memcmp(pData, "ATAD", 4) != 0))
		return vBlocks;
	const uint64_t Version = U32(4);
	if(Version != 3 && Version != 4)
		return vBlocks;
	const uint64_t NumTypes = U32(16), NumItems = U32(20), NumData = U32(24), ItemSize = U32(28), DataSize = U32(32);
	const uint64_t DataOffsets = 36 + NumTypes * 12 + NumItems * 4;
	const uint64_t DataStart = DataOffsets + NumData * 4 + (Version == 4 ? NumData * 4 : 0) + ItemSize;
	if(NumTypes > Size || NumItems > Size || NumData > Size || DataStart > Size || DataSize > Size - DataStart)
		return vBlocks;
	for(uint64_t i = 0; i < NumData; i++)
	{
		const uint64_t Start = U32(DataOffsets + i * 4);
		const uint64_t End = i + 1 < NumData ? U32(DataOffsets + (i + 1) * 4) : DataSize;
		if(Start > End || End > DataSize)
			return {};
		vBlocks.emplace_back(DataStart + Start, End - Start);
	}
	return vBlocks;
}


// TexStudio: changed data blocks only (protocol 13). A map file is a prefix (header, item types, offsets,
// uncompressed sizes, items) followed by its data blocks. A changed-blocks message sends the new prefix and,
// for every data block of the new file, either a reference to an identical block of the base file or the
// block bytes. The receiver assembles prefix + blocks, which is byte-identical to the new file, and
// validates the result as a datafile before using it. Wire format (after the message's own header):
// u32 new size, u32 prefix length, prefix bytes, u32 num blocks,
// {u8 0, u32 base block index | u8 1, u32 length, bytes}...
struct SDatafileLayout
{
	uint32_t m_Version = 0;
	uint32_t m_NumItemTypes = 0;
	uint32_t m_NumItems = 0;
	uint32_t m_NumData = 0;
	uint32_t m_ItemSize = 0;
	uint32_t m_DataSize = 0;
	size_t m_PrefixSize = 0; // everything before the first data block
	std::vector<std::pair<size_t, size_t>> m_vBlocks; // {offset, size} of each data block
	std::vector<uint32_t> m_vUncompressedSizes; // v4 only, empty for v3
};

inline bool ParseDatafileLayout(const uint8_t *pData, size_t Size, SDatafileLayout &Layout)
{
	const auto &&U32 = [&](uint64_t Offset) -> uint64_t {
		return (uint64_t)pData[Offset] | ((uint64_t)pData[Offset + 1] << 8) | ((uint64_t)pData[Offset + 2] << 16) | ((uint64_t)pData[Offset + 3] << 24);
	};
	if(Size < 36 || (std::memcmp(pData, "DATA", 4) != 0 && std::memcmp(pData, "ATAD", 4) != 0))
		return false;
	Layout = SDatafileLayout{};
	Layout.m_Version = U32(4);
	if(Layout.m_Version != 3 && Layout.m_Version != 4)
		return false;
	const uint64_t FileSize = U32(8) + 16;
	Layout.m_NumItemTypes = U32(16);
	Layout.m_NumItems = U32(20);
	Layout.m_NumData = U32(24);
	Layout.m_ItemSize = U32(28);
	Layout.m_DataSize = U32(32);
	const uint64_t DataOffsets = 36 + (uint64_t)Layout.m_NumItemTypes * 12 + (uint64_t)Layout.m_NumItems * 4;
	const uint64_t DataStart = DataOffsets + (uint64_t)Layout.m_NumData * 4 + (Layout.m_Version == 4 ? (uint64_t)Layout.m_NumData * 4 : 0) + Layout.m_ItemSize;
	if(FileSize != Size || DataStart > Size || Layout.m_DataSize > Size - DataStart || DataStart + Layout.m_DataSize != Size)
		return false;
	Layout.m_PrefixSize = DataStart;
	for(uint32_t i = 0; i < Layout.m_NumData; i++)
	{
		const uint64_t Start = U32(DataOffsets + (uint64_t)i * 4);
		const uint64_t End = i + 1 < Layout.m_NumData ? U32(DataOffsets + ((uint64_t)i + 1) * 4) : Layout.m_DataSize;
		if(Start > End || End > Layout.m_DataSize)
			return false;
		Layout.m_vBlocks.emplace_back(DataStart + Start, End - Start);
		if(Layout.m_Version == 4)
			Layout.m_vUncompressedSizes.push_back(U32(DataOffsets + (uint64_t)Layout.m_NumData * 4 + (uint64_t)i * 4));
	}
	return true;
}

// TexStudio: write the changed-blocks body for vNew against vBase; false when either is not a datafile.
// Returns the number of literal (sent) bytes in *pLiteralBytes when given.
inline bool AddChangedBlocks(CEditorPacker &Packer, const uint8_t *pBase, size_t BaseSize, const uint8_t *pNew, size_t NewSize, size_t *pLiteralBytes = nullptr)
{
	SDatafileLayout BaseLayout, NewLayout;
	if(!ParseDatafileLayout(pBase, BaseSize, BaseLayout) || !ParseDatafileLayout(pNew, NewSize, NewLayout))
		return false;
	Packer.AddU32(NewSize);
	Packer.AddU32(NewLayout.m_PrefixSize);
	Packer.AddRaw(pNew, NewLayout.m_PrefixSize);
	Packer.AddU32(NewLayout.m_vBlocks.size());
	size_t Literal = 0;
	for(size_t i = 0; i < NewLayout.m_vBlocks.size(); i++)
	{
		const auto &[Offset, Len] = NewLayout.m_vBlocks[i];
		int Reuse = -1;
		// the same block at the same index is the common case (one layer edited)
		if(i < BaseLayout.m_vBlocks.size() && BaseLayout.m_vBlocks[i].second == Len &&
			std::memcmp(pBase + BaseLayout.m_vBlocks[i].first, pNew + Offset, Len) == 0)
			Reuse = (int)i;
		else
		{
			for(size_t b = 0; b < BaseLayout.m_vBlocks.size() && Reuse < 0; b++)
				if(BaseLayout.m_vBlocks[b].second == Len && std::memcmp(pBase + BaseLayout.m_vBlocks[b].first, pNew + Offset, Len) == 0)
					Reuse = (int)b;
		}
		if(Reuse >= 0)
		{
			Packer.AddU8(0);
			Packer.AddU32(Reuse);
		}
		else
		{
			Packer.AddU8(1);
			Packer.AddU32(Len);
			Packer.AddRaw(pNew + Offset, Len);
			Literal += Len;
		}
	}
	if(pLiteralBytes != nullptr)
		*pLiteralBytes = Literal;
	return true;
}

// TexStudio: read a changed-blocks body and assemble the new file from the base blocks. Every offset, size
// and the assembled layout are validated; false means the caller must fall back to a full transfer.
inline bool ReadChangedBlocks(CEditorUnpacker &Unpacker, const uint8_t *pBase, size_t BaseSize, std::vector<uint8_t> &vNew)
{
	SDatafileLayout BaseLayout;
	if(!ParseDatafileLayout(pBase, BaseSize, BaseLayout))
		return false;
	const uint32_t NewSize = Unpacker.GetU32();
	const uint32_t PrefixLen = Unpacker.GetU32();
	const uint8_t *pPrefix = Unpacker.GetRaw(PrefixLen);
	const uint32_t NumBlocks = Unpacker.GetU32();
	if(Unpacker.Error() || NewSize == 0 || NewSize > 4 * MAX_FRAME_SIZE || PrefixLen > NewSize || NumBlocks > 1000000)
		return false;
	vNew.clear();
	vNew.reserve(NewSize);
	vNew.insert(vNew.end(), pPrefix, pPrefix + PrefixLen);
	for(uint32_t i = 0; i < NumBlocks; i++)
	{
		const int Kind = Unpacker.GetU8();
		if(Kind == 0)
		{
			const uint32_t BaseIndex = Unpacker.GetU32();
			if(Unpacker.Error() || BaseIndex >= BaseLayout.m_vBlocks.size())
				return false;
			const auto &[Offset, Len] = BaseLayout.m_vBlocks[BaseIndex];
			if(vNew.size() + Len > NewSize)
				return false;
			vNew.insert(vNew.end(), pBase + Offset, pBase + Offset + Len);
		}
		else if(Kind == 1)
		{
			const uint32_t Len = Unpacker.GetU32();
			const uint8_t *pBytes = Unpacker.GetRaw(Len);
			if(pBytes == nullptr || vNew.size() + Len > NewSize)
				return false;
			vNew.insert(vNew.end(), pBytes, pBytes + Len);
		}
		else
			return false;
	}
	if(Unpacker.Error() || vNew.size() != NewSize)
		return false;
	// the assembled bytes must be a valid datafile whose layout matches what was sent
	SDatafileLayout NewLayout;
	return ParseDatafileLayout(vNew.data(), vNew.size(), NewLayout) &&
		NewLayout.m_PrefixSize == PrefixLen && NewLayout.m_vBlocks.size() == NumBlocks;
}

// TexStudio: diff of two datafiles for the staged map swap. "Structure same" means every item and data
// block keeps its index, size and uncompressed size, so the new map can be applied to the live map by
// swapping only the changed data blocks and updating the changed items in place (no full reload).
// Anything else (layer added/removed/resized, image resized, ...) is a structural change and the
// caller prebuilds the whole new map beside the old one instead.
struct SDatafileDiff
{
	bool m_StructureSame = false;
	std::vector<int> m_vChangedData; // data block indices whose (compressed) bytes differ
	std::vector<int> m_vChangedItems; // item indices whose bytes differ (only when structure is same)
};

inline bool DiffDatafiles(const uint8_t *pBase, size_t BaseSize, const uint8_t *pNew, size_t NewSize, SDatafileDiff &Diff)
{
	Diff = SDatafileDiff{};
	SDatafileLayout BaseLayout, NewLayout;
	if(!ParseDatafileLayout(pBase, BaseSize, BaseLayout) || !ParseDatafileLayout(pNew, NewSize, NewLayout))
		return false;
	if(BaseLayout.m_Version != NewLayout.m_Version ||
		BaseLayout.m_NumItemTypes != NewLayout.m_NumItemTypes ||
		BaseLayout.m_NumItems != NewLayout.m_NumItems ||
		BaseLayout.m_NumData != NewLayout.m_NumData ||
		BaseLayout.m_ItemSize != NewLayout.m_ItemSize ||
		BaseLayout.m_PrefixSize != NewLayout.m_PrefixSize ||
		BaseLayout.m_vUncompressedSizes != NewLayout.m_vUncompressedSizes)
		return true; // valid files, different structure
	// item type table and item offsets must match, otherwise item indices mean something else
	const size_t ItemTypesSize = 36 + (size_t)BaseLayout.m_NumItemTypes * 12;
	const size_t ItemOffsetsEnd = ItemTypesSize + (size_t)BaseLayout.m_NumItems * 4;
	if(std::memcmp(pBase + 36, pNew + 36, ItemOffsetsEnd - 36) != 0)
		return true;
	Diff.m_StructureSame = true;
	const auto &&U32 = [](const uint8_t *pData, size_t Offset) -> uint32_t {
		return (uint32_t)pData[Offset] | ((uint32_t)pData[Offset + 1] << 8) | ((uint32_t)pData[Offset + 2] << 16) | ((uint32_t)pData[Offset + 3] << 24);
	};
	const size_t ItemStart = BaseLayout.m_PrefixSize - BaseLayout.m_ItemSize;
	for(uint32_t i = 0; i < BaseLayout.m_NumItems; i++)
	{
		const size_t Offset = ItemStart + U32(pBase, ItemTypesSize + (size_t)i * 4);
		const size_t End = i + 1 < BaseLayout.m_NumItems ? ItemStart + U32(pBase, ItemTypesSize + (size_t)(i + 1) * 4) : BaseLayout.m_PrefixSize;
		if(Offset > End || End > BaseLayout.m_PrefixSize)
		{
			Diff = SDatafileDiff{};
			return false;
		}
		if(std::memcmp(pBase + Offset, pNew + Offset, End - Offset) != 0)
			Diff.m_vChangedItems.push_back((int)i);
	}
	for(uint32_t i = 0; i < BaseLayout.m_NumData; i++)
	{
		const auto &[BaseOffset, BaseLen] = BaseLayout.m_vBlocks[i];
		const auto &[NewOffset, NewLen] = NewLayout.m_vBlocks[i];
		if(BaseLen != NewLen || std::memcmp(pBase + BaseOffset, pNew + NewOffset, BaseLen) != 0)
			Diff.m_vChangedData.push_back((int)i);
	}
	return true;
}

using CFrame = std::shared_ptr<const std::vector<uint8_t>>;

inline CFrame MakeFrame(int Type, const void *pPayload = nullptr, size_t PayloadSize = 0, const void *pPayload2 = nullptr, size_t Payload2Size = 0)
{
	auto pFrame = std::make_shared<std::vector<uint8_t>>();
	const uint32_t Length = 1 + PayloadSize + Payload2Size;
	pFrame->reserve(4 + Length);
	pFrame->push_back(Length & 0xff);
	pFrame->push_back((Length >> 8) & 0xff);
	pFrame->push_back((Length >> 16) & 0xff);
	pFrame->push_back((Length >> 24) & 0xff);
	pFrame->push_back((uint8_t)Type);
	if(PayloadSize > 0)
		pFrame->insert(pFrame->end(), static_cast<const uint8_t *>(pPayload), static_cast<const uint8_t *>(pPayload) + PayloadSize);
	if(Payload2Size > 0)
		pFrame->insert(pFrame->end(), static_cast<const uint8_t *>(pPayload2), static_cast<const uint8_t *>(pPayload2) + Payload2Size);
	return pFrame;
}

inline CFrame MakeFrame(int Type, const CEditorPacker &Packer)
{
	return MakeFrame(Type, Packer.m_vData.data(), Packer.m_vData.size());
}

// TexStudio: edit areas in frames
inline void AddAreas(CEditorPacker &Packer, const std::vector<SEditArea> &vAreas)
{
	Packer.AddU16(vAreas.size());
	for(const SEditArea &Area : vAreas)
	{
		Packer.AddStr(Area.m_Group.c_str());
		Packer.AddU32(Area.m_X0);
		Packer.AddU32(Area.m_Y0);
		Packer.AddU32(Area.m_X1);
		Packer.AddU32(Area.m_Y1);
	}
}

inline void AddZoneSettings(CEditorPacker &Packer, const SZoneSettings &Zone)
{
	Packer.AddU8((Zone.m_On ? 1 : 0) | (Zone.m_AnyTele ? 2 : 0) | (Zone.m_EveryoneAll ? 4 : 0) | (Zone.m_EveryoneSpawns ? 8 : 0) | (Zone.m_TuneMode == 1 ? 16 : Zone.m_TuneMode == 2 ? 32 : 0));
	Packer.AddU32(Zone.m_W);
	Packer.AddU32(Zone.m_H);
	Packer.AddU32(Zone.m_X);
	Packer.AddU32(Zone.m_Y);
}

inline bool ReadZoneSettings(CEditorUnpacker &Unpacker, SZoneSettings &Zone)
{
	const int Flags = Unpacker.GetU8();
	Zone.m_On = (Flags & 1) != 0;
	Zone.m_AnyTele = (Flags & 2) != 0;
	Zone.m_EveryoneAll = (Flags & 4) != 0;
	Zone.m_EveryoneSpawns = (Flags & 8) != 0;
	Zone.m_TuneMode = (Flags & 32) ? 2 : (Flags & 16) ? 1 : 0;
	Zone.m_W = std::clamp((int)Unpacker.GetU32(), 10, 10000);
	Zone.m_H = std::clamp((int)Unpacker.GetU32(), 10, 10000);
	Zone.m_X = std::clamp((int)Unpacker.GetU32(), 0, 100000);
	Zone.m_Y = std::clamp((int)Unpacker.GetU32(), 0, 100000);
	return !Unpacker.Error();
}

inline bool ReadAreas(CEditorUnpacker &Unpacker, std::vector<SEditArea> &vAreas)
{
	const int Num = Unpacker.GetU16();
	if(Num > MAX_AREAS)
		return false;
	for(int i = 0; i < Num && !Unpacker.Error(); i++)
	{
		SEditArea Area;
		Area.m_Group = Unpacker.GetStr(NAME_LENGTH);
		Area.m_X0 = (int)Unpacker.GetU32();
		Area.m_Y0 = (int)Unpacker.GetU32();
		Area.m_X1 = (int)Unpacker.GetU32();
		Area.m_Y1 = (int)Unpacker.GetU32();
		vAreas.push_back(Area);
	}
	return !Unpacker.Error();
}

// TexStudio: the game, front, tele, speedup, switch and tune layers (group, layer), the only layers edit areas allow.
// Packed as: u16 num, num * (u16 group, u16 layer).
inline constexpr int MAX_GAME_LAYERS = 64;
inline void AddGameLayers(CEditorPacker &Packer, const std::vector<std::pair<int, int>> &vLayers)
{
	Packer.AddU16(vLayers.size());
	for(const auto &[Group, Layer] : vLayers)
	{
		Packer.AddU16(Group);
		Packer.AddU16(Layer);
	}
}

inline bool ReadGameLayers(CEditorUnpacker &Unpacker, std::vector<std::pair<int, int>> &vLayers)
{
	const int Num = Unpacker.GetU16();
	if(Num > MAX_GAME_LAYERS)
		return false;
	vLayers.clear();
	for(int i = 0; i < Num && !Unpacker.Error(); i++)
	{
		const int Group = Unpacker.GetU16();
		const int Layer = Unpacker.GetU16();
		vLayers.emplace_back(Group, Layer);
	}
	return !Unpacker.Error();
}

// TexStudio: the zone number of a "tune_zone N ..." line, -1 when it isn't one
inline int TuneZoneLineNumber(const char *pLine)
{
	while(*pLine == ' ')
		pLine++;
	if(str_startswith(pLine, "tune_zone ") == nullptr)
		return -1;
	pLine += 10;
	while(*pLine == ' ')
		pLine++;
	if(*pLine < '0' || *pLine > '9')
		return -1;
	const int Number = str_toint(pLine);
	return Number >= 0 && Number <= 255 ? Number : -1;
}

inline SHA256_DIGEST SecretResponse(const uint8_t *pSalt, const char *pSecret)
{
	SHA256_CTX Ctx;
	sha256_init(&Ctx);
	sha256_update(&Ctx, pSalt, SALT_SIZE);
	sha256_update(&Ctx, pSecret, str_length(pSecret));
	return sha256_finish(&Ctx);
}
} // namespace EditorProtocol

#endif
