#include "sound_convert.h"

#include <base/detect.h>

#if defined(CONF_FAMILY_WINDOWS)
// the media foundation headers need the parts of windows.h that the lean version leaves out
#undef WIN32_LEAN_AND_MEAN
#undef NOGDI
#include <windows.h>

#include <mfidl.h>
#include <mfobjects.h>
#include <mfreadwrite.h>

#include <base/windows.h>
#endif

#include <base/mem.h>
#include <base/str.h>
#include <base/time.h>

#include <ogg/ogg.h>
#include <opus.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
// the PCM sound as it is decoded
struct SPcm
{
	int m_Channels = 0;
	int m_Rate = 0;
	std::vector<int16_t> m_vSamples; // interleaved
};

#if defined(CONF_FAMILY_WINDOWS)
// the media foundation values, written here so no import library is needed
const GUID GUID_MT_MAJOR_TYPE = {0x48eba18e, 0xf8c9, 0x4687, {0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f}};
const GUID GUID_MT_SUBTYPE = {0xf7e34c9a, 0x42e8, 0x4714, {0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5}};
const GUID GUID_MT_AUDIO_NUM_CHANNELS = {0x37e48bf5, 0x645e, 0x4c5b, {0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a}};
const GUID GUID_MT_AUDIO_SAMPLES_PER_SECOND = {0x5faeeae7, 0x0290, 0x4c31, {0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba}};
const GUID GUID_MT_AUDIO_BITS_PER_SAMPLE = {0xf2deb57f, 0x40fa, 0x4764, {0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69}};
const GUID GUID_MEDIATYPE_AUDIO = {0x73647561, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID GUID_AUDIOFORMAT_PCM = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
constexpr DWORD FIRST_AUDIO_STREAM = 0xfffffffd;
constexpr DWORD ALL_STREAMS = 0xfffffffe;
constexpr DWORD FLAG_END_OF_STREAM = 0x2;
constexpr ULONG MEDIA_FOUNDATION_VERSION = 0x00020070;
constexpr DWORD STARTUP_LITE = 0x1;

template<class T>
void SafeRelease(T *&pObject)
{
	if(pObject)
	{
		pObject->Release();
		pObject = nullptr;
	}
}

bool DecodeWithMediaFoundation(const char *pPath, SPcm &Pcm, char *pError, int ErrorSize)
{
	using FStartup = HRESULT(WINAPI *)(ULONG, DWORD);
	using FShutdown = HRESULT(WINAPI *)();
	using FCreateMediaType = HRESULT(WINAPI *)(IMFMediaType **);
	using FCreateReader = HRESULT(WINAPI *)(LPCWSTR, IMFAttributes *, IMFSourceReader **);
	HMODULE PlatformLib = LoadLibraryW(L"mfplat.dll");
	HMODULE ReaderLib = LoadLibraryW(L"mfreadwrite.dll");
	if(!PlatformLib || !ReaderLib)
	{
		str_copy(pError, "Windows Media Foundation is missing, it decodes the sound.", ErrorSize);
		return false;
	}
	const FStartup pfnStartup = (FStartup)(void *)GetProcAddress(PlatformLib, "MFStartup");
	const FShutdown pfnShutdown = (FShutdown)(void *)GetProcAddress(PlatformLib, "MFShutdown");
	const FCreateMediaType pfnCreateMediaType = (FCreateMediaType)(void *)GetProcAddress(PlatformLib, "MFCreateMediaType");
	const FCreateReader pfnCreateReader = (FCreateReader)(void *)GetProcAddress(ReaderLib, "MFCreateSourceReaderFromURL");
	if(!pfnStartup || !pfnShutdown || !pfnCreateMediaType || !pfnCreateReader)
	{
		str_copy(pError, "Windows Media Foundation is incomplete.", ErrorSize);
		return false;
	}

	const HRESULT ComResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	const bool ComStarted = SUCCEEDED(ComResult);
	if(FAILED(pfnStartup(MEDIA_FOUNDATION_VERSION, STARTUP_LITE)))
	{
		if(ComStarted)
			CoUninitialize();
		str_copy(pError, "Windows Media Foundation could not start.", ErrorSize);
		return false;
	}

	bool Success = false;
	IMFSourceReader *pReader = nullptr;
	IMFMediaType *pWanted = nullptr;
	IMFMediaType *pActual = nullptr;
	const std::wstring WidePath = windows_utf8_to_wide(pPath);
	do
	{
		if(FAILED(pfnCreateReader(WidePath.c_str(), nullptr, &pReader)))
		{
			str_copy(pError, "The sound file could not be opened or its format is not known.", ErrorSize);
			break;
		}
		pReader->SetStreamSelection(ALL_STREAMS, FALSE);
		pReader->SetStreamSelection(FIRST_AUDIO_STREAM, TRUE);
		if(FAILED(pfnCreateMediaType(&pWanted)))
			break;
		pWanted->SetGUID(GUID_MT_MAJOR_TYPE, GUID_MEDIATYPE_AUDIO);
		pWanted->SetGUID(GUID_MT_SUBTYPE, GUID_AUDIOFORMAT_PCM);
		pWanted->SetUINT32(GUID_MT_AUDIO_BITS_PER_SAMPLE, 16);
		if(FAILED(pReader->SetCurrentMediaType(FIRST_AUDIO_STREAM, nullptr, pWanted)) || FAILED(pReader->GetCurrentMediaType(FIRST_AUDIO_STREAM, &pActual)))
		{
			str_copy(pError, "The sound could not be decoded.", ErrorSize);
			break;
		}
		UINT32 Channels = 0, Rate = 0;
		pActual->GetUINT32(GUID_MT_AUDIO_NUM_CHANNELS, &Channels);
		pActual->GetUINT32(GUID_MT_AUDIO_SAMPLES_PER_SECOND, &Rate);
		if(Channels == 0 || Rate == 0)
		{
			str_copy(pError, "The sound has no channels.", ErrorSize);
			break;
		}
		Pcm.m_Channels = (int)Channels;
		Pcm.m_Rate = (int)Rate;
		while(true)
		{
			DWORD Flags = 0;
			IMFSample *pSample = nullptr;
			if(FAILED(pReader->ReadSample(FIRST_AUDIO_STREAM, 0, nullptr, &Flags, nullptr, &pSample)))
				break;
			if(pSample)
			{
				IMFMediaBuffer *pBuffer = nullptr;
				if(SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuffer)))
				{
					BYTE *pData = nullptr;
					DWORD Length = 0;
					if(SUCCEEDED(pBuffer->Lock(&pData, nullptr, &Length)))
					{
						const int16_t *pSamples = reinterpret_cast<const int16_t *>(pData);
						Pcm.m_vSamples.insert(Pcm.m_vSamples.end(), pSamples, pSamples + Length / sizeof(int16_t));
						pBuffer->Unlock();
					}
					SafeRelease(pBuffer);
				}
				SafeRelease(pSample);
			}
			if(Flags & FLAG_END_OF_STREAM)
				break;
		}
		Success = !Pcm.m_vSamples.empty();
		if(!Success)
			str_copy(pError, "The sound is empty.", ErrorSize);
	} while(false);

	SafeRelease(pActual);
	SafeRelease(pWanted);
	SafeRelease(pReader);
	pfnShutdown();
	if(ComStarted)
		CoUninitialize();
	return Success;
}
#endif

// opus works at 48 kHz with one or two channels
void PrepareForOpus(SPcm &Pcm)
{
	if(Pcm.m_Channels > 2)
	{
		std::vector<int16_t> vStereo;
		const size_t Frames = Pcm.m_vSamples.size() / Pcm.m_Channels;
		vStereo.reserve(Frames * 2);
		for(size_t f = 0; f < Frames; f++)
		{
			vStereo.push_back(Pcm.m_vSamples[f * Pcm.m_Channels]);
			vStereo.push_back(Pcm.m_vSamples[f * Pcm.m_Channels + 1]);
		}
		Pcm.m_vSamples = std::move(vStereo);
		Pcm.m_Channels = 2;
	}
	if(Pcm.m_Rate != 48000)
	{
		const int C = Pcm.m_Channels;
		const size_t Frames = Pcm.m_vSamples.size() / C;
		const size_t OutFrames = (size_t)((double)Frames * 48000.0 / Pcm.m_Rate);
		std::vector<int16_t> vOut(OutFrames * C);
		for(size_t f = 0; f < OutFrames; f++)
		{
			const double Pos = (double)f * Pcm.m_Rate / 48000.0;
			const size_t I = std::min((size_t)Pos, Frames - 1), J = std::min(I + 1, Frames - 1);
			const double T = Pos - (double)I;
			for(int c = 0; c < C; c++)
				vOut[f * C + c] = (int16_t)std::lround(Pcm.m_vSamples[I * C + c] * (1.0 - T) + Pcm.m_vSamples[J * C + c] * T);
		}
		Pcm.m_vSamples = std::move(vOut);
		Pcm.m_Rate = 48000;
	}
}

void AppendPage(const ogg_page &Page, std::vector<uint8_t> &vOut)
{
	vOut.insert(vOut.end(), Page.header, Page.header + Page.header_len);
	vOut.insert(vOut.end(), Page.body, Page.body + Page.body_len);
}

void PutLE16(unsigned char *p, int v)
{
	p[0] = v & 0xff;
	p[1] = (v >> 8) & 0xff;
}

void PutLE32(unsigned char *p, uint32_t v)
{
	for(int i = 0; i < 4; i++)
		p[i] = (v >> (8 * i)) & 0xff;
}

bool EncodeOpus(const SPcm &Pcm, int SourceRate, std::vector<uint8_t> &vOut, char *pError, int ErrorSize)
{
	int Error = 0;
	OpusEncoder *pEncoder = opus_encoder_create(48000, Pcm.m_Channels, OPUS_APPLICATION_AUDIO, &Error);
	if(Error != OPUS_OK || !pEncoder)
	{
		str_format(pError, ErrorSize, "The opus encoder could not start (error %d).", Error);
		return false;
	}
	opus_encoder_ctl(pEncoder, OPUS_SET_BITRATE(Pcm.m_Channels == 1 ? 64000 : 96000));
	opus_int32 PreSkip = 0;
	opus_encoder_ctl(pEncoder, OPUS_GET_LOOKAHEAD(&PreSkip));

	ogg_stream_state Stream;
	ogg_stream_init(&Stream, (int)(time_get() & 0x7fffffff));
	ogg_page Page;
	ogg_packet Packet;

	// the identification header and the comment header, each on its own page
	unsigned char aHead[19];
	mem_copy(aHead, "OpusHead", 8);
	aHead[8] = 1;
	aHead[9] = (unsigned char)Pcm.m_Channels;
	PutLE16(aHead + 10, PreSkip);
	PutLE32(aHead + 12, (uint32_t)SourceRate);
	PutLE16(aHead + 16, 0);
	aHead[18] = 0;
	Packet = {aHead, (long)sizeof(aHead), 1, 0, 0, 0};
	ogg_stream_packetin(&Stream, &Packet);
	while(ogg_stream_flush(&Stream, &Page))
		AppendPage(Page, vOut);

	const char *pVendor = "TexStudio";
	std::vector<unsigned char> vTags(8 + 4 + str_length(pVendor) + 4);
	mem_copy(vTags.data(), "OpusTags", 8);
	PutLE32(vTags.data() + 8, str_length(pVendor));
	mem_copy(vTags.data() + 12, pVendor, str_length(pVendor));
	PutLE32(vTags.data() + 12 + str_length(pVendor), 0);
	Packet = {vTags.data(), (long)vTags.size(), 0, 0, 0, 1};
	ogg_stream_packetin(&Stream, &Packet);
	while(ogg_stream_flush(&Stream, &Page))
		AppendPage(Page, vOut);

	// 20 ms packets, the last one filled with silence
	constexpr int FRAME = 960;
	const int C = Pcm.m_Channels;
	const int64_t TotalFrames = (int64_t)(Pcm.m_vSamples.size() / C);
	std::vector<int16_t> vFrame((size_t)FRAME * C);
	std::vector<unsigned char> vData(4000);
	int64_t PacketNo = 2;
	bool Success = true;
	for(int64_t Start = 0; Start < TotalFrames; Start += FRAME)
	{
		const int64_t Count = std::min<int64_t>(FRAME, TotalFrames - Start);
		std::fill(vFrame.begin(), vFrame.end(), 0);
		std::copy(Pcm.m_vSamples.begin() + Start * C, Pcm.m_vSamples.begin() + (Start + Count) * C, vFrame.begin());
		const int Bytes = opus_encode(pEncoder, vFrame.data(), FRAME, vData.data(), (opus_int32)vData.size());
		if(Bytes < 0)
		{
			str_format(pError, ErrorSize, "Encoding failed (error %d).", Bytes);
			Success = false;
			break;
		}
		const bool Last = Start + FRAME >= TotalFrames;
		Packet = {vData.data(), Bytes, 0, Last ? 1 : 0, (ogg_int64_t)(PreSkip + Start + Count), PacketNo++};
		ogg_stream_packetin(&Stream, &Packet);
		while(Last ? ogg_stream_flush(&Stream, &Page) : ogg_stream_pageout(&Stream, &Page))
			AppendPage(Page, vOut);
	}
	ogg_stream_clear(&Stream);
	opus_encoder_destroy(pEncoder);
	return Success;
}
}

bool ConvertSoundToOpus(const char *pPath, std::vector<uint8_t> &vOpus, char *pError, int ErrorSize)
{
	vOpus.clear();
	SPcm Pcm;
#if defined(CONF_FAMILY_WINDOWS)
	if(!DecodeWithMediaFoundation(pPath, Pcm, pError, ErrorSize))
		return false;
#else
	(void)pPath;
	str_copy(pError, "Only .opus sounds can be added on this system.", ErrorSize);
	return false;
#endif
	const int SourceRate = Pcm.m_Rate;
	PrepareForOpus(Pcm);
	return EncodeOpus(Pcm, SourceRate, vOpus, pError, ErrorSize);
}
