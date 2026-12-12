#include "shot_jpeg.h"

#include <base/detect.h>

#if defined(CONF_FAMILY_WINDOWS)
#undef WIN32_LEAN_AND_MEAN
#undef NOGDI
#include <windows.h>

#include <wincodec.h>

#include <vector>

namespace
{
// the WIC values, written here so no import library is needed
const GUID SHOT_CLSID_WICImagingFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
const GUID SHOT_IID_IWICImagingFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
const GUID SHOT_GUID_ContainerFormatJpeg = {0x19e4a5aa, 0x5662, 0x4fc5, {0xa0, 0xc0, 0x17, 0x58, 0x02, 0x8e, 0x10, 0x57}};
const GUID SHOT_GUID_WICPixelFormat24bppBGR = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0c}};

struct SShotJpeg
{
	bool m_ComStarted = false;
	IWICImagingFactory *m_pFactory = nullptr;
	IWICStream *m_pStream = nullptr;
	IWICBitmapEncoder *m_pEncoder = nullptr;
	IWICBitmapFrameEncode *m_pFrame = nullptr;
	int m_Width = 0;
	std::vector<uint8_t> m_vBgr;
};

template<class T>
void SafeRelease(T *&pObject)
{
	if(pObject)
	{
		pObject->Release();
		pObject = nullptr;
	}
}
}

void ShotJpegClose(void *pJpeg)
{
	SShotJpeg *p = static_cast<SShotJpeg *>(pJpeg);
	if(!p)
		return;
	SafeRelease(p->m_pFrame);
	SafeRelease(p->m_pEncoder);
	SafeRelease(p->m_pStream);
	SafeRelease(p->m_pFactory);
	if(p->m_ComStarted)
		CoUninitialize();
	delete p;
}

void *ShotJpegBegin(const char *pPath, int Width, int Height, float Quality)
{
	if(Width <= 0 || Height <= 0 || Width > 65535 || Height > 65535)
		return nullptr;
	wchar_t aWide[MAX_PATH * 2];
	if(!MultiByteToWideChar(CP_UTF8, 0, pPath, -1, aWide, (int)(sizeof(aWide) / sizeof(aWide[0]))))
		return nullptr;
	SShotJpeg *p = new SShotJpeg;
	p->m_Width = Width;
	p->m_ComStarted = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
	bool Ok = SUCCEEDED(CoCreateInstance(SHOT_CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, SHOT_IID_IWICImagingFactory, (void **)&p->m_pFactory));
	Ok = Ok && SUCCEEDED(p->m_pFactory->CreateStream(&p->m_pStream));
	Ok = Ok && SUCCEEDED(p->m_pStream->InitializeFromFilename(aWide, GENERIC_WRITE));
	Ok = Ok && SUCCEEDED(p->m_pFactory->CreateEncoder(SHOT_GUID_ContainerFormatJpeg, nullptr, &p->m_pEncoder));
	Ok = Ok && SUCCEEDED(p->m_pEncoder->Initialize(p->m_pStream, WICBitmapEncoderNoCache));
	IPropertyBag2 *pProps = nullptr;
	Ok = Ok && SUCCEEDED(p->m_pEncoder->CreateNewFrame(&p->m_pFrame, &pProps));
	if(Ok && pProps)
	{
		PROPBAG2 Option = {};
		wchar_t aName[] = L"ImageQuality";
		Option.pstrName = aName;
		VARIANT Value = {}; // no VariantInit, it needs oleaut32
		Value.vt = VT_R4;
		Value.fltVal = Quality;
		pProps->Write(1, &Option, &Value);
	}
	Ok = Ok && SUCCEEDED(p->m_pFrame->Initialize(pProps));
	if(pProps)
		pProps->Release();
	Ok = Ok && SUCCEEDED(p->m_pFrame->SetSize(Width, Height));
	WICPixelFormatGUID Format = SHOT_GUID_WICPixelFormat24bppBGR;
	Ok = Ok && SUCCEEDED(p->m_pFrame->SetPixelFormat(&Format)) && IsEqualGUID(Format, SHOT_GUID_WICPixelFormat24bppBGR);
	if(!Ok)
	{
		ShotJpegClose(p);
		return nullptr;
	}
	return p;
}

bool ShotJpegRows(void *pJpeg, const uint8_t *pRgb, size_t Stride, int Rows)
{
	SShotJpeg *p = static_cast<SShotJpeg *>(pJpeg);
	if(!p || Rows <= 0)
		return p != nullptr;
	const size_t RowBytes = (size_t)p->m_Width * 3;
	p->m_vBgr.resize(RowBytes * Rows);
	for(int y = 0; y < Rows; y++)
	{
		const uint8_t *pSrc = pRgb + (size_t)y * Stride;
		uint8_t *pDst = p->m_vBgr.data() + (size_t)y * RowBytes;
		for(int x = 0; x < p->m_Width; x++)
		{
			pDst[x * 3 + 0] = pSrc[x * 3 + 2];
			pDst[x * 3 + 1] = pSrc[x * 3 + 1];
			pDst[x * 3 + 2] = pSrc[x * 3 + 0];
		}
	}
	return SUCCEEDED(p->m_pFrame->WritePixels(Rows, (UINT)RowBytes, (UINT)p->m_vBgr.size(), p->m_vBgr.data()));
}

bool ShotJpegEnd(void *pJpeg)
{
	SShotJpeg *p = static_cast<SShotJpeg *>(pJpeg);
	const bool Ok = p && SUCCEEDED(p->m_pFrame->Commit()) && SUCCEEDED(p->m_pEncoder->Commit());
	ShotJpegClose(p);
	return Ok;
}

#else

void *ShotJpegBegin(const char *pPath, int Width, int Height, float Quality) { return nullptr; }
bool ShotJpegRows(void *pJpeg, const uint8_t *pRgb, size_t Stride, int Rows) { return false; }
bool ShotJpegEnd(void *pJpeg) { return false; }
void ShotJpegClose(void *pJpeg) {}

#endif
