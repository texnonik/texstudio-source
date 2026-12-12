#ifndef GAME_EDITOR_LETTER_FINDER_H
#define GAME_EDITOR_LETTER_FINDER_H

#include <array>

class CImageInfo;
class IStorage;

// Tile index for every ASCII character, -1 if the character was not found
using CLetterTiles = std::array<int, 128>;

/**
 * Finds the tiles of a 16x16 tileset that show letters, numbers and punctuation.
 * Compares the shape of every tile with the characters of a font of the game.
 *
 * @param pOrdered Set to whether the letters were found in alphabetical order. Otherwise
 * single tiles only looked like letters, which is unsure.
 *
 * @return The number of characters found.
 */
int FindLetterTiles(IStorage *pStorage, const CImageInfo &Image, CLetterTiles &aTiles, bool *pOrdered = nullptr);

#endif
