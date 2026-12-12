#ifndef GAME_EDITOR_SOUND_CONVERT_H
#define GAME_EDITOR_SOUND_CONVERT_H

#include <cstdint>
#include <vector>

// Decodes a sound file (mp3, wav, flac, m4a, aac, wma) with the decoders of the system and encodes it as an Ogg Opus
// file like the ones in mapres. pPath is a complete path. Returns false with a message in pError when it fails.
bool ConvertSoundToOpus(const char *pPath, std::vector<uint8_t> &vOpus, char *pError, int ErrorSize);

#endif
