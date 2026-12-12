#ifndef GAME_EDITOR_SHOT_JPEG_H
#define GAME_EDITOR_SHOT_JPEG_H

#include <cstddef>
#include <cstdint>

// Writes a JPG row by row with the image encoder of the system (Windows Imaging Component).
// pPath is a complete UTF-8 path. Returns nullptr when it can't start. Sides are at most 65535.
void *ShotJpegBegin(const char *pPath, int Width, int Height, float Quality);
// Rows of RGB pixels, from the top
bool ShotJpegRows(void *pJpeg, const uint8_t *pRgb, size_t Stride, int Rows);
// finishes the file; the writer is closed afterwards either way
bool ShotJpegEnd(void *pJpeg);
void ShotJpegClose(void *pJpeg);

#endif
