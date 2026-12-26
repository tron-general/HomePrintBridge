// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 keunsoolee
/*****************************************************************************************************************
 파일: src/render.cpp
 기능: PDF, JPEG, URF, PWG Raster 문서를 페이지별 그림으로 바꾼다.
       해석 프로세스: 네트워크에서 받은 문서를 해석하는 코드는 모두 여기에만 있다. AppContainer 안에서만 실행된다.
 버전: 1.0.0

 [수정 이력]
 1.0.0  2026-12-25  최초 작성
*****************************************************************************************************************/
#include "render.h"

#include "common.h"

#include <unknwn.h>
#include <shcore.h>
#include <wincodec.h>

#include <winrt/Windows.Data.Pdf.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <optional>

using namespace winrt::Windows::Data::Pdf;
using namespace winrt::Windows::Storage::Streams;

namespace {
/**********************************************************************************************************
 열린 문서 하나를 나타내는 공통 인터페이스. 사용법: Rewind() 다음에 Next()가 true인 동안 Draw()를 호출한다.
 문서 종류별 페이지 공급자. Next()는 페이지가 더 없으면 false, Draw()는 Next()로 고른 페이지를 그린다.
**********************************************************************************************************/
struct Source {
    /************************************************
     파생 클래스를 Source 포인터로 지울 수 있게 한다.
    ************************************************/
    virtual ~Source() = default;
    /*************************************************************
     첫 페이지 앞으로 되돌린다. 여러 부를 인쇄할 때 다시 호출된다.
     @return 없음
    *************************************************************/
    virtual void Rewind() = 0;
    /***************************************************************
     다음 페이지를 고르고 정보를 채운다.
     @param r 페이지 크기(inW, inH, 인치)와 image, scalable을 채운다
     @return 페이지가 있으면 true, 더 없으면 false
    ***************************************************************/
    virtual bool Next(RenderReply& r) = 0;
    /***************************************************************
     Next()로 고른 페이지를 비트맵으로 만든다.
     @param w 원하는 너비(픽셀). scalable이 아닌 문서에서는 무시한다
     @param h 원하는 높이(픽셀). scalable이 아닌 문서에서는 무시한다
     @param bmp 그림을 받는다
     @return 없음
    ***************************************************************/
    virtual void Draw(uint32_t w, uint32_t h, Bitmap& bmp) = 0;
};

/**********************************************************************************************************
 Windows 이미지 처리(WIC) 객체를 구한다. 처음 호출할 때 한 번만 만든다. COM이 초기화된 스레드에서 호출한다.
 @return WIC 팩토리. 만들지 못하면 hresult_error 예외
**********************************************************************************************************/
winrt::com_ptr<IWICImagingFactory> Wic() {
    static auto f = winrt::create_instance<IWICImagingFactory>(CLSID_WICImagingFactory);
    return f;
}
/*******************************************************************
 WIC 그림을 32비트 비트맵으로 바꾼다.
 @param src 바꿀 그림
 @return 바꾼 비트맵. 너무 크거나 해독하지 못하면 hresult_error 예외
*******************************************************************/
static Bitmap Decode(IWICBitmapSource* src) {
    winrt::com_ptr<IWICFormatConverter> c;
    winrt::check_hresult(Wic()->CreateFormatConverter(c.put()));
    winrt::check_hresult(c->Initialize(src, GUID_WICPixelFormat32bppBGR, WICBitmapDitherTypeNone, nullptr, 0,
                                       WICBitmapPaletteTypeCustom));
    UINT w, h; winrt::check_hresult(c->GetSize(&w, &h));
    if (!w || !h || w > (UINT)kMaxSide || h > (UINT)kMaxSide || (uint64_t)w * h > kMaxPixels) throw winrt::hresult_error(E_FAIL, L"image too large");
    Bitmap b; b.w = (int)w; b.h = (int)h; b.px.resize((size_t)w * h * 4);
    winrt::check_hresult(c->CopyPixels(nullptr, w * 4, (UINT)b.px.size(), b.px.data()));
    return b;
}

/*******************************************************************************************
 Windows 내장 기능(Windows.Data.Pdf)으로 PDF를 그린다. 원하는 크기로 그릴 수 있다(scalable).
*******************************************************************************************/
struct PdfSource : Source {
    PdfDocument doc{nullptr}; PdfPage page{nullptr}; uint32_t i = 0;
    /**********************************************************
     PDF를 연다. 열 수 없으면 hresult_error 예외
     @param d PDF 파일 내용. 복사하므로 만든 뒤에는 지워도 된다
    **********************************************************/
    explicit PdfSource(const std::vector<uint8_t>& d) {
        InMemoryRandomAccessStream s;
        DataWriter w(s);
        w.WriteBytes(d);
        w.StoreAsync().get(); w.DetachStream();
        s.Seek(0);
        doc = PdfDocument::LoadFromStreamAsync(s).get();
    }
    /**************************
     첫 페이지 앞으로 되돌린다.
     @return 없음
    **************************/
    void Rewind() override { i = 0; }
    /**************************************************
     다음 페이지를 열고 크기를 채운다.
     @param r 페이지 크기(인치)와 scalable = 1을 채운다
     @return 페이지가 있으면 true, 더 없으면 false
    **************************************************/
    bool Next(RenderReply& r) override {
        if (i >= doc.PageCount()) return false;
        page = doc.GetPage(i++);
        auto sz = page.Size();                                  // 1/96 인치 단위
        r.inW = sz.Width / 96.0; r.inH = sz.Height / 96.0; r.scalable = 1;
        return true;
    }
    /**********************************
     현재 페이지를 흰 배경 위에 그린다.
     @param w 너비(픽셀)
     @param h 높이(픽셀)
     @param bmp 그림을 받는다
     @return 없음
    **********************************/
    void Draw(uint32_t w, uint32_t h, Bitmap& bmp) override {
        PdfPageRenderOptions ro;
        ro.DestinationWidth(w); ro.DestinationHeight(h);
        ro.BackgroundColor({255, 255, 255, 255});
        ro.IsIgnoringHighContrast(true);
        ro.BitmapEncoderId(winrt::Windows::Graphics::Imaging::BitmapEncoder::BmpEncoderId());
        InMemoryRandomAccessStream s;
        page.RenderToStreamAsync(s, ro).get();
        winrt::com_ptr<IStream> is;
        winrt::check_hresult(CreateStreamOverRandomAccessStream(winrt::get_unknown(s), IID_PPV_ARGS(is.put())));
        winrt::com_ptr<IWICBitmapDecoder> dec; winrt::com_ptr<IWICBitmapFrameDecode> fr;
        winrt::check_hresult(Wic()->CreateDecoderFromStream(is.get(), nullptr, WICDecodeMetadataCacheOnDemand, dec.put()));
        winrt::check_hresult(dec->GetFrame(0, fr.put()));
        bmp = Decode(fr.get());
    }
};

/**********************************************************
 URF와 PWG Raster 문서를 읽는다. 크기는 문서에 정해져 있다.
**********************************************************/
struct RasterSource : Source {
    const std::vector<uint8_t>& d; std::optional<RasterReader> r; Bitmap page;
    /********************************************************************
     문서를 연다. 머리글이 잘못되었으면 hresult_error 예외
     @param x 문서 내용. 복사하지 않으므로 객체를 쓰는 동안 유지해야 한다
    ********************************************************************/
    explicit RasterSource(const std::vector<uint8_t>& x) : d(x) { Rewind(); }
    /**************************
     첫 페이지 앞으로 되돌린다.
     @return 없음
    **************************/
    void Rewind() override {
        r.emplace(d.data(), d.size());
        if (!r->Open()) throw winrt::hresult_error(E_FAIL, L"bad raster header");
    }
    /*******************************************************************************
     다음 페이지의 압축을 풀어 page에 둔다. 데이터가 손상되었으면 hresult_error 예외
     @param x 페이지 크기(인치)를 채운다
     @return 페이지가 있으면 true, 더 없으면 false
    *******************************************************************************/
    bool Next(RenderReply& x) override {
        const int rc = r->Next(page, x.inW, x.inH);
        if (rc < 0) throw winrt::hresult_error(E_FAIL, L"corrupt raster data");
        return rc > 0;
    }
    /************************************************************************************************************
     Next()가 읽어 둔 그림을 넘긴다. 크기 인자는 쓰지 않는다. 복사하지 않고 옮기므로 페이지마다 한 번만 호출한다.
     @param bmp 그림을 받는다
     @return 없음
    ************************************************************************************************************/
    void Draw(uint32_t, uint32_t, Bitmap& bmp) override { bmp = std::move(page); }
};

/**************************************
 사진(JPEG) 한 장을 한 페이지로 다룬다.
**************************************/
struct ImageSource : Source {
    Bitmap img; bool done = false;
    /**************************************************************************
     사진을 해독하고 EXIF 정보대로 회전한다. 해독하지 못하면 hresult_error 예외
     @param d 파일 내용. 만든 뒤에는 지워도 된다
    **************************************************************************/
    explicit ImageSource(std::vector<uint8_t>& d) {
        winrt::com_ptr<IWICStream> s; winrt::com_ptr<IWICBitmapDecoder> dec; winrt::com_ptr<IWICBitmapFrameDecode> fr;
        winrt::check_hresult(Wic()->CreateStream(s.put()));
        winrt::check_hresult(s->InitializeFromMemory(d.data(), (DWORD)d.size()));
        winrt::check_hresult(Wic()->CreateDecoderFromStream(s.get(), nullptr, WICDecodeMetadataCacheOnDemand, dec.put()));
        winrt::check_hresult(dec->GetFrame(0, fr.put()));
        UINT ori = 1;                                            // EXIF 회전 정보
        winrt::com_ptr<IWICMetadataQueryReader> q;
        if (SUCCEEDED(fr->GetMetadataQueryReader(q.put()))) {
            PROPVARIANT v; PropVariantInit(&v);
            if (SUCCEEDED(q->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) && v.vt == VT_UI2) ori = v.uiVal;
            PropVariantClear(&v);
        }
        static const int map[9] = {0, 0, WICBitmapTransformFlipHorizontal, WICBitmapTransformRotate180,
            WICBitmapTransformFlipVertical, WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal,
            WICBitmapTransformRotate90, WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal,
            WICBitmapTransformRotate270};
        // 회전 변환은 임의 접근이 필요하므로 먼저 메모리로 디코딩
        img = Decode(fr.get());
        if (ori > 1 && ori <= 8) {
            winrt::com_ptr<IWICBitmap> mem; winrt::com_ptr<IWICBitmapFlipRotator> fr2;
            winrt::check_hresult(Wic()->CreateBitmapFromMemory(img.w, img.h, GUID_WICPixelFormat32bppBGR, img.w * 4,
                                                               (UINT)img.px.size(), img.px.data(), mem.put()));
            winrt::check_hresult(Wic()->CreateBitmapFlipRotator(fr2.put()));
            winrt::check_hresult(fr2->Initialize(mem.get(), (WICBitmapTransformOptions)map[ori]));
            img = Decode(fr2.get());
        }
    }
    /*****************************************
     사진을 다시 처음부터 내보낼 수 있게 한다.
     @return 없음
    *****************************************/
    void Rewind() override { done = false; }
    /****************************************************
     사진을 한 번만 내보낸다.
     @param r 크기(300dpi 기준 인치)와 image = 1을 채운다
     @return 처음 호출하면 true, 그다음부터 false
    ****************************************************/
    bool Next(RenderReply& r) override {
        if (done) return false;
        done = true;
        r.inW = img.w / 300.0; r.inH = img.h / 300.0; r.image = 1;      // 해상도 정보는 무의미하므로 용지에 맞춘다
        return true;
    }
    /********************************************************
     해독해 둔 사진을 복사해 넘긴다. 크기 인자는 쓰지 않는다.
     @param bmp 사진을 받는다
     @return 없음
    ********************************************************/
    void Draw(uint32_t, uint32_t, Bitmap& bmp) override { bmp = img; }
};

/********************************************************
 파이프에서 정확히 n바이트를 읽는다.
 @param h 읽을 핸들
 @param p 받을 버퍼. n바이트 이상이어야 한다
 @param n 읽을 바이트 수
 @return 모두 읽었으면 true. 상대가 닫았거나 오류면 false
********************************************************/
bool ReadAll(HANDLE h, void* p, size_t n) {
    for (DWORD got; n; n -= got, p = (char*)p + got)
        if (!ReadFile(h, p, (DWORD)std::min<size_t>(n, 1 << 24), &got, nullptr) || !got) return false;
    return true;
}
/******************************************************
 파이프에 n바이트를 모두 쓴다.
 @param h 쓸 핸들
 @param p 보낼 데이터
 @param n 보낼 바이트 수
 @return 모두 썼으면 true. 상대가 닫았거나 오류면 false
******************************************************/
bool WriteAll(HANDLE h, const void* p, size_t n) {
    for (DWORD put; n; n -= put, p = (const char*)p + put)
        if (!WriteFile(h, p, (DWORD)std::min<size_t>(n, 1 << 24), &put, nullptr) || !put) return false;
    return true;
}
/*************************************************************************************************
 내용을 보고 형식(URF, PWG Raster, JPEG, PDF)을 알아내 문서를 연다.
 @param data 문서 내용. 반환된 객체가 참조할 수 있으므로 유지해야 한다. PDF면 비워진다
 @return 열린 문서. 비었거나 지원하지 않는 형식이면 DocumentError, 손상되었으면 hresult_error 예외
*************************************************************************************************/
std::unique_ptr<Source> OpenDocument(std::vector<uint8_t>& data) {
    if (data.size() < 12) throw DocumentError("empty document");
    // 선언된 형식보다 실제 내용을 우선한다
    auto head = std::string_view((char*)data.data(), std::min<size_t>(data.size(), 1024));
    if (head.starts_with("UNIRAST") || head.starts_with("RaS2")) return std::make_unique<RasterSource>(data);
    if (head.starts_with("\xFF\xD8")) return std::make_unique<ImageSource>(data);
    if (head.find("%PDF-") != head.npos) {
        auto s = std::make_unique<PdfSource>(data);
        std::vector<uint8_t>().swap(data);      // 스트림에 복사했으므로 돌려준다
        return s;
    }
    throw DocumentError("unsupported document format");
}
}  // namespace

/*****************************************************************************************************************
 해석 프로세스의 본체. 요청을 받아 처리하고 응답하는 일을 파이프가 닫힐 때까지 반복한다. 문서는 첫 요청 때 읽는다.
 @param doc 읽을 문서 파일
 @param in RenderRequest를 받을 파이프
 @param out RenderReply와 데이터를 보낼 파이프
 @return 0: 정상 종료, 1: 응답을 보내지 못함, 2: 문서 오류를 알리고 끝냄
*****************************************************************************************************************/
int RenderMain(HANDLE doc, HANDLE in, HANDLE out) {
    winrt::init_apartment();
    std::vector<uint8_t> data; std::unique_ptr<Source> src; RenderRequest rq;
    while (ReadAll(in, &rq, sizeof rq)) {
        RenderReply r{}; std::string err; Bitmap bmp;
        try {
            if (!src) {
                LARGE_INTEGER size{};
                if (GetFileSizeEx(doc, &size) && size.QuadPart > 0) data.reserve((size_t)size.QuadPart);
                std::vector<uint8_t> chunk(1 << 20); DWORD got;
                while (ReadFile(doc, chunk.data(), (DWORD)chunk.size(), &got, nullptr) && got)
                    data.insert(data.end(), chunk.begin(), chunk.begin() + got);
                src = OpenDocument(data);
            }
            if (rq.op == RenderRequest::Rewind) src->Rewind();
            else if (rq.op == RenderRequest::Next) { if (!src->Next(r)) r.status = RenderReply::End; }
            else {
                src->Draw(rq.w, rq.h, bmp);
                r.w = (uint32_t)bmp.w; r.h = (uint32_t)bmp.h; r.bytes = bmp.px.size();
            }
        }
        catch (const winrt::hresult_error& e) { char b[16]; snprintf(b, sizeof b, " (%08x)", (unsigned)e.code().value); err = ToUtf8(std::wstring(e.message())) + b; }
        catch (const std::exception& e) { err = e.what(); }
        if (!err.empty()) { r = {}; r.status = RenderReply::Error; r.bytes = err.size(); }
        if (!WriteAll(out, &r, sizeof r) || !WriteAll(out, err.empty() ? (const void*)bmp.px.data() : err.data(), (size_t)r.bytes)) return 1;
        if (!err.empty()) return 2;
    }
    return 0;
}
