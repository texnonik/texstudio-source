#ifndef ENGINE_SHARED_STAGED_MAP_H
#define ENGINE_SHARED_STAGED_MAP_H

// TexStudio: staged (atomic) map swap for co-create game servers.
//
// When a co-create save would hot_reload the game map, the game server instead
// keeps simulating the old map while TexStudio-capable clients preload only the
// changed data blocks of the new map (same changed-blocks encoding as the
// editor protocol, see editor_protocol.h AddChangedBlocks/ReadChangedBlocks),
// assemble + verify the new standard .map beside the old one and reply ready.
// The server swaps (tee/team state preserved exactly like hot_reload) when
// every capable in-game client is ready, or when the timeout expires.
// Standard DDNet clients never receive these messages: a client only becomes
// "capable" by sending NETMSG_TEXSTAGED_HELLO, and only capable clients are
// sent BEGIN/DATA. At swap time standard clients get the ordinary map change.
//
// Wire messages (system UUID messages, see protocol_ex_msgs.h):
//   client -> server  TEXSTAGED_HELLO: int version (1)
//   server -> client  TEXSTAGED_BEGIN: int staging id, raw base sha256,
//                     raw new sha256, int base size, int new size, int new crc,
//                     int payload size, string map name
//   server -> client  TEXSTAGED_DATA:  int staging id, int offset, int size, raw bytes
//                     (a slice of the changed-blocks payload)
//   client -> server  TEXSTAGED_READY: int staging id, raw new sha256
//   server -> client  TEXSTAGED_ABORT: int staging id
//
// This header holds the pure decision logic so it can be unit-tested without
// a running server (see the staging harness in the package README).

#include <cstddef>
#include <cstdint>

namespace TexStaged
{
inline constexpr int VERSION = 1;
// Payload bytes per TEXSTAGED_DATA message (net chunk is 1023 bytes, the UUID
// + id + offset overhead leaves room; map download uses 895).
inline constexpr size_t CHUNK_SIZE = 880;
// Data messages sent to one client per server loop iteration (~50/s), so a
// one-layer change arrives in well under a second without flooding the
// vital-message queue: 16 * 880 * 50 = ~700 KB/s per client.
inline constexpr int CHUNKS_PER_TICK = 16;
// Refuse to stage absurd payloads; the caller falls back to hot_reload.
inline constexpr size_t MAX_PAYLOAD_SIZE = 64 * 1024 * 1024;
inline constexpr size_t MAX_MAP_SIZE = 256 * 1024 * 1024;

enum class EDecision
{
	WAIT, // keep simulating the old map, clients are still preloading
	SWAP_READY, // every required client verified the new map
	SWAP_TIMEOUT, // deadline passed; not-ready clients load normally at swap
	SWAP_NO_CAPABLE, // nobody can preload; staging buys nothing, swap now
};

// Required = capable clients currently in game. Connecting capable clients
// do not block the swap (they load the new map through the normal connect
// flow if the swap happens first), disconnected clients drop out of the set.
inline EDecision Decide(int NumRequired, int NumReady, bool DeadlinePassed)
{
	if(NumRequired <= 0)
		return EDecision::SWAP_NO_CAPABLE;
	if(NumReady >= NumRequired)
		return EDecision::SWAP_READY;
	if(DeadlinePassed)
		return EDecision::SWAP_TIMEOUT;
	return EDecision::WAIT;
}

// A newer save supersedes the staging in progress unless it is byte-identical
// to the map already being staged (duplicate save command) or to the map the
// server is already running (nothing to swap to).
enum class ESupersede
{
	START_NEW,
	ALREADY_STAGING,
	SAME_AS_CURRENT,
};

inline ESupersede ClassifySave(bool StagingActive, bool NewEqualsStaged, bool NewEqualsCurrent)
{
	if(NewEqualsCurrent)
		return ESupersede::SAME_AS_CURRENT;
	if(StagingActive && NewEqualsStaged)
		return ESupersede::ALREADY_STAGING;
	return ESupersede::START_NEW;
}
} // namespace TexStaged

#endif
