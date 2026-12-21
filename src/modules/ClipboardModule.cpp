#include "ClipboardModule.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <fstream>

namespace {

bool ptInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

UINT pngClipboardFormat() {
    static UINT fmt = RegisterClipboardFormatW(L"PNG");
    return fmt;
}

bool isImageExtension(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring ext = path.substr(dot);
    for (wchar_t& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    return ext == L".png" || ext == L".jpg" || ext == L".jpeg" ||
           ext == L".bmp" || ext == L".gif" || ext == L".webp" ||
           ext == L".tif" || ext == L".tiff";
}

std::wstring currentTimeLabel() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[16]{};
    std::swprintf(buf, 16, L"%02u:%02u", st.wHour, st.wMinute);
    return buf;
}

std::wstring collapseWhitespace(const std::wstring& in, size_t maxLen = 140) {
    std::wstring out;
    out.reserve(std::min(in.size(), maxLen));
    bool lastSpace = false;
    for (wchar_t ch : in) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\t' || ch == L' ') {
            if (!out.empty() && !lastSpace) {
                out.push_back(L' ');
                lastSpace = true;
            }
        } else {
            out.push_back(ch);
            lastSpace = false;
        }
        if (out.size() >= maxLen) break;
    }
    while (!out.empty() && out.back() == L' ') out.pop_back();
    return out;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string s(needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), needed, nullptr, nullptr);
    return s;
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring w(needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), needed);
    return w;
}

std::string escapeLine(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

std::string unescapeLine(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char next = s[++i];
            if (next == '\\') out.push_back('\\');
            else if (next == 'n') out.push_back('\n');
            else if (next == 'r') out.push_back('\r');
            else if (next == 't') out.push_back('\t');
            else out.push_back(next);
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

bool readFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    auto sz = ifs.tellg();
    if (sz <= 0 || sz > 32 * 1024 * 1024) return false;
    out.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out.data()), sz));
}

bool encodeBitmapSourceToPngFileAndThumb(
    IWICImagingFactory* wic,
    IWICBitmapSource* source,
    const std::wstring& pngPath,
    int& outW,
    int& outH,
    std::vector<uint8_t>& outThumbBgra,
    uint32_t& outThumbW,
    uint32_t& outThumbH
) {
    if (!wic || !source) return false;
    UINT w = 0, h = 0;
    if (FAILED(source->GetSize(&w, &h)) || w == 0 || h == 0) return false;
    outW = static_cast<int>(w);
    outH = static_cast<int>(h);

    // Save full PNG to %LOCALAPPDATA%\Glint\clipboard\...
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(wic->CreateStream(stream.put()))) return false;
    if (FAILED(stream->InitializeFromFilename(pngPath.c_str(), GENERIC_WRITE))) return false;

    winrt::com_ptr<IWICBitmapEncoder> encoder;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()))) return false;
    if (FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache))) return false;

    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(frame.put(), nullptr))) return false;
    if (FAILED(frame->Initialize(nullptr))) return false;
    if (FAILED(frame->SetSize(w, h))) return false;

    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    frame->SetPixelFormat(&fmt);
    if (FAILED(frame->WriteSource(source, nullptr))) return false;
    if (FAILED(frame->Commit())) return false;
    if (FAILED(encoder->Commit())) return false;

    // Generate compact 44x44 thumbnail
    double scale = std::min(
        static_cast<double>(ClipboardModule::kThumbSize) / static_cast<double>(w),
        static_cast<double>(ClipboardModule::kThumbSize) / static_cast<double>(h)
    );
    uint32_t tw = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(w * scale)));
    uint32_t th = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(h * scale)));

    winrt::com_ptr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(scaler.put()))) return false;
    if (FAILED(scaler->Initialize(source, tw, th, WICBitmapInterpolationModeFant))) return false;

    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(conv.put()))) return false;
    if (FAILED(conv->Initialize(scaler.get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    outThumbW = tw;
    outThumbH = th;
    outThumbBgra.resize(static_cast<size_t>(tw) * th * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, tw * 4, static_cast<UINT>(outThumbBgra.size()), outThumbBgra.data()));
}

bool decodePngToDibBytes(const std::vector<uint8_t>& pngBytes, std::vector<uint8_t>& outDib) {
    if (pngBytes.empty()) return false;
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())))) {
        return false;
    }
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(wic->CreateStream(stream.put()))) return false;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(pngBytes.data()), static_cast<DWORD>(pngBytes.size())))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put()))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put()))) return false;

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) return false;

    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(conv.put()))) return false;
    if (FAILED(conv->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    size_t stride = static_cast<size_t>(w) * 4;
    size_t pixelBytes = stride * h;
    outDib.resize(sizeof(BITMAPINFOHEADER) + pixelBytes);
    auto* bih = reinterpret_cast<BITMAPINFOHEADER*>(outDib.data());
    std::memset(bih, 0, sizeof(BITMAPINFOHEADER));
    bih->biSize = sizeof(BITMAPINFOHEADER);
    bih->biWidth = static_cast<LONG>(w);
    bih->biHeight = -static_cast<LONG>(h); // top-down DIB
    bih->biPlanes = 1;
    bih->biBitCount = 32;
    bih->biCompression = BI_RGB;
    bih->biSizeImage = static_cast<DWORD>(pixelBytes);

    return SUCCEEDED(conv->CopyPixels(nullptr, static_cast<UINT>(stride), static_cast<UINT>(pixelBytes),
                                      outDib.data() + sizeof(BITMAPINFOHEADER)));
}

HGLOBAL allocHGlobalBytes(const void* data, size_t size) {
    if (!data || size == 0) return nullptr;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (!hMem) return nullptr;
    if (void* dst = GlobalLock(hMem)) {
        std::memcpy(dst, data, size);
        GlobalUnlock(hMem);
        return hMem;
    }
    GlobalFree(hMem);
    return nullptr;
}

HGLOBAL allocDropFilesHGlobal(const std::vector<std::wstring>& paths) {
    if (paths.empty()) return nullptr;
    size_t charCount = 1;
    for (const auto& p : paths) charCount += p.size() + 1;
    size_t totalBytes = sizeof(DROPFILES) + charCount * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, totalBytes);
    if (!hMem) return nullptr;
    if (uint8_t* dst = static_cast<uint8_t*>(GlobalLock(hMem))) {
        auto* df = reinterpret_cast<DROPFILES*>(dst);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        wchar_t* cur = reinterpret_cast<wchar_t*>(dst + sizeof(DROPFILES));
        for (const auto& p : paths) {
            std::memcpy(cur, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
            cur += p.size() + 1;
        }
        *cur = L'\0';
        GlobalUnlock(hMem);
        return hMem;
    }
    GlobalFree(hMem);
    return nullptr;
}

class GlintEnumFormatEtc : public winrt::implements<GlintEnumFormatEtc, IEnumFORMATETC> {
public:
    explicit GlintEnumFormatEtc(std::vector<FORMATETC> fmts, size_t idx = 0)
        : m_formats(std::move(fmts)), m_index(idx) {}

    HRESULT STDMETHODCALLTYPE Next(ULONG celt, FORMATETC* rgelt, ULONG* pceltFetched) noexcept override {
        if (!rgelt) return E_INVALIDARG;
        ULONG fetched = 0;
        while (fetched < celt && m_index < m_formats.size()) {
            rgelt[fetched++] = m_formats[m_index++];
        }
        if (pceltFetched) *pceltFetched = fetched;
        return (fetched == celt) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) noexcept override {
        m_index = std::min(m_formats.size(), m_index + celt);
        return (m_index < m_formats.size()) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Reset() noexcept override {
        m_index = 0;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** ppenum) noexcept override {
        if (!ppenum) return E_INVALIDARG;
        *ppenum = winrt::make<GlintEnumFormatEtc>(m_formats, m_index).detach();
        return S_OK;
    }

private:
    std::vector<FORMATETC> m_formats;
    size_t m_index = 0;
};

class GlintDragDataObject : public winrt::implements<GlintDragDataObject, IDataObject> {
public:
    struct Payload {
        UINT format = 0;
        std::vector<uint8_t> bytes;
    };

    explicit GlintDragDataObject(std::vector<Payload> payloads)
        : m_payloads(std::move(payloads)) {
        for (const auto& p : m_payloads) {
            FORMATETC fe{};
            fe.cfFormat = static_cast<CLIPFORMAT>(p.format);
            fe.dwAspect = DVASPECT_CONTENT;
            fe.lindex = -1;
            fe.tymed = TYMED_HGLOBAL;
            m_formats.push_back(fe);
        }
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pfe, STGMEDIUM* pmed) noexcept override {
        if (!pfe || !pmed) return E_INVALIDARG;
        std::memset(pmed, 0, sizeof(STGMEDIUM));
        if (!(pfe->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
        for (size_t i = 0; i < m_formats.size(); ++i) {
            if (m_formats[i].cfFormat == pfe->cfFormat && (pfe->dwAspect & DVASPECT_CONTENT)) {
                HGLOBAL hMem = allocHGlobalBytes(m_payloads[i].bytes.data(), m_payloads[i].bytes.size());
                if (!hMem) return E_OUTOFMEMORY;
                pmed->tymed = TYMED_HGLOBAL;
                pmed->hGlobal = hMem;
                return S_OK;
            }
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) noexcept override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pfe) noexcept override {
        if (!pfe) return E_INVALIDARG;
        if (!(pfe->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
        for (const auto& f : m_formats) {
            if (f.cfFormat == pfe->cfFormat && (pfe->dwAspect & DVASPECT_CONTENT)) return S_OK;
        }
        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* pOut) noexcept override {
        if (pOut) pOut->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }

    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) noexcept override { return E_NOTIMPL; }

    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dwDirection, IEnumFORMATETC** ppEnum) noexcept override {
        if (!ppEnum) return E_INVALIDARG;
        if (dwDirection != DATADIR_GET) return E_NOTIMPL;
        *ppEnum = winrt::make<GlintEnumFormatEtc>(m_formats).detach();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) noexcept override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) noexcept override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) noexcept override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::vector<Payload> m_payloads;
    std::vector<FORMATETC> m_formats;
};

class GlintDropSource : public winrt::implements<GlintDropSource, IDropSource> {
public:
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL fEscapePressed, DWORD grfKeyState) noexcept override {
        if (fEscapePressed) return DRAGDROP_S_CANCEL;
        if (!(grfKeyState & MK_LBUTTON)) return DRAGDROP_S_DROP;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) noexcept override {
        return DRAGDROP_S_USEDEFAULTCURSORS;
    }
};

} // namespace

ClipboardModule::ClipboardModule() {
    loadFromDisk();
}

std::wstring ClipboardModule::storageDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring dir = (len > 0 && len < MAX_PATH) ? std::wstring(buf, len) : L".";
    dir += L"\\Glint";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring ClipboardModule::imagesDir() {
    std::wstring dir = storageDir() + L"\\clipboard";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring ClipboardModule::storagePath() {
    return storageDir() + L"\\clipboard_history.txt";
}

void ClipboardModule::deleteImageFile(const std::wstring& fileName) const {
    if (fileName.empty()) return;
    std::wstring full = imagesDir() + L"\\" + fileName;
    DeleteFileW(full.c_str());
}

void ClipboardModule::clearUnpinnedEntries(bool alsoClearSystemClipboard) {
    auto it = m_items.begin();
    while (it != m_items.end()) {
        if (!it->pinned) {
            if (it->kind == EntryKind::Image && !it->imageFileName.empty()) {
                deleteImageFile(it->imageFileName);
            }
            it = m_items.erase(it);
        } else {
            ++it;
        }
    }
    m_scrollOffset = 0;
    m_copiedRow = -1;
    m_copiedLabel.clear();
    m_lassoPending = false;
    m_lassoActive = false;
    m_lassoBaseSelection.clear();
    m_dragCandidateIdx = -1;
    m_plainClickPending = false;
    clearSelection();
    saveToDisk();

    bool sysCleared = false;
    if (alsoClearSystemClipboard) {
        if (OpenClipboard(nullptr)) {
            m_ignoreNextUpdate = true;
            if (EmptyClipboard()) {
                sysCleared = true;
            } else {
                m_ignoreNextUpdate = false;
            }
            CloseClipboard();
        }
    }

    m_clearedLabel = sysCleared ? L"Cleared + system clipboard" : L"Clipboard cleared";
    m_clearedUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
}

void ClipboardModule::clearSelection() {
    m_selectedIndices.clear();
    m_selectionAnchor = -1;
}

void ClipboardModule::pruneSelection() {
    const int n = static_cast<int>(m_items.size());
    for (auto it = m_selectedIndices.begin(); it != m_selectedIndices.end();) {
        if (*it < 0 || *it >= n) {
            it = m_selectedIndices.erase(it);
        } else {
            ++it;
        }
    }
    if (m_selectionAnchor < 0 || m_selectionAnchor >= n) {
        m_selectionAnchor = -1;
    }
}

std::vector<std::wstring> ClipboardModule::collectSelectedFilePaths(const std::set<int>& indices) const {
    std::vector<std::wstring> out;
    std::set<std::wstring> seenLower;

    auto tryAddPath = [&](const std::wstring& path) {
        if (path.empty()) return;
        DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) return;

        std::wstring key = path;
        for (wchar_t& ch : key) ch = static_cast<wchar_t>(std::towlower(ch));
        if (seenLower.insert(key).second) {
            out.push_back(path);
        }
    };

    const int n = static_cast<int>(m_items.size());
    for (int idx : indices) {
        if (idx < 0 || idx >= n) continue;
        const auto& entry = m_items[idx];
        if (entry.kind == EntryKind::Files) {
            for (const auto& p : entry.filePaths) {
                tryAddPath(p);
            }
        } else if (entry.kind == EntryKind::Image && !entry.imageFileName.empty()) {
            tryAddPath(imagesDir() + L"\\" + entry.imageFileName);
        }
    }
    return out;
}

size_t ClipboardModule::countPinned() const {
    size_t n = 0;
    for (const auto& e : m_items) {
        if (e.pinned) ++n;
    }
    return n;
}

size_t ClipboardModule::countUnpinned() const {
    size_t n = 0;
    for (const auto& e : m_items) {
        if (!e.pinned) ++n;
    }
    return n;
}

void ClipboardModule::rebuildOrderedView() {
    std::stable_partition(m_items.begin(), m_items.end(), [](const Entry& e) {
        return e.pinned;
    });
}

bool ClipboardModule::loadThumbForEntry(Entry& entry) {
    if (entry.imageFileName.empty()) return false;
    std::wstring pngPath = imagesDir() + L"\\" + entry.imageFileName;

    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(pngPath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, decoder.put()))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put()))) return false;

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) return false;
    double scale = std::min(
        static_cast<double>(kThumbSize) / static_cast<double>(w),
        static_cast<double>(kThumbSize) / static_cast<double>(h)
    );
    uint32_t tw = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(w * scale)));
    uint32_t th = std::max<uint32_t>(1, static_cast<uint32_t>(std::round(h * scale)));

    winrt::com_ptr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(scaler.put()))) return false;
    if (FAILED(scaler->Initialize(frame.get(), tw, th, WICBitmapInterpolationModeFant))) return false;

    winrt::com_ptr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(conv.put()))) return false;
    if (FAILED(conv->Initialize(scaler.get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
        return false;
    }

    entry.thumbW = tw;
    entry.thumbH = th;
    entry.thumbBgra.resize(static_cast<size_t>(tw) * th * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, tw * 4, static_cast<UINT>(entry.thumbBgra.size()), entry.thumbBgra.data()));
}

bool ClipboardModule::importImageFromBytes(const uint8_t* data, size_t size, Entry& outEntry) {
    if (!data || size == 0 || size > 24 * 1024 * 1024) return false;
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())))) {
        return false;
    }
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(wic->CreateStream(stream.put()))) return false;
    if (FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(data), static_cast<DWORD>(size)))) return false;

    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand, decoder.put()))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put()))) return false;

    wchar_t fname[64]{};
    std::swprintf(fname, 64, L"img_%llu_%llu.png",
                  static_cast<unsigned long long>(GetTickCount64()),
                  static_cast<unsigned long long>(m_nextImageId++));
    std::wstring pngPath = imagesDir() + L"\\" + fname;

    if (!encodeBitmapSourceToPngFileAndThumb(
            wic.get(), frame.get(), pngPath,
            outEntry.imgWidth, outEntry.imgHeight,
            outEntry.thumbBgra, outEntry.thumbW, outEntry.thumbH)) {
        DeleteFileW(pngPath.c_str());
        return false;
    }

    outEntry.kind = EntryKind::Image;
    outEntry.imageFileName = fname;
    wchar_t buf[64]{};
    std::swprintf(buf, 64, L"Image (%d \u00D7 %d)", outEntry.imgWidth, outEntry.imgHeight);
    outEntry.preview = buf;
    return true;
}

bool ClipboardModule::importImageFromDib(const uint8_t* dibData, size_t size, Entry& outEntry) {
    if (!dibData || size < sizeof(BITMAPINFOHEADER) || size > 24 * 1024 * 1024) return false;
    const auto* bih = reinterpret_cast<const BITMAPINFOHEADER*>(dibData);
    if (bih->biSize < sizeof(BITMAPINFOHEADER)) return false;

    DWORD colorTableBytes = 0;
    if (bih->biBitCount <= 8) {
        DWORD colors = bih->biClrUsed ? bih->biClrUsed : (1u << bih->biBitCount);
        colorTableBytes = colors * sizeof(RGBQUAD);
    } else if (bih->biCompression == BI_BITFIELDS) {
        colorTableBytes = 3 * sizeof(DWORD);
    }

    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42; // 'BM'
    bfh.bfSize = static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + size);
    bfh.bfOffBits = static_cast<DWORD>(sizeof(BITMAPFILEHEADER) + bih->biSize + colorTableBytes);

    std::vector<uint8_t> bmp(sizeof(BITMAPFILEHEADER) + size);
    std::memcpy(bmp.data(), &bfh, sizeof(BITMAPFILEHEADER));
    std::memcpy(bmp.data() + sizeof(BITMAPFILEHEADER), dibData, size);
    return importImageFromBytes(bmp.data(), bmp.size(), outEntry);
}

bool ClipboardModule::importImageFromFile(const std::wstring& filePath, Entry& outEntry) {
    winrt::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(wic.put())))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(filePath.c_str(), nullptr, GENERIC_READ,
                                              WICDecodeMetadataCacheOnDemand, decoder.put()))) {
        return false;
    }
    winrt::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, frame.put()))) return false;

    wchar_t fname[64]{};
    std::swprintf(fname, 64, L"img_%llu_%llu.png",
                  static_cast<unsigned long long>(GetTickCount64()),
                  static_cast<unsigned long long>(m_nextImageId++));
    std::wstring pngPath = imagesDir() + L"\\" + fname;

    if (!encodeBitmapSourceToPngFileAndThumb(
            wic.get(), frame.get(), pngPath,
            outEntry.imgWidth, outEntry.imgHeight,
            outEntry.thumbBgra, outEntry.thumbW, outEntry.thumbH)) {
        DeleteFileW(pngPath.c_str());
        return false;
    }

    outEntry.kind = EntryKind::Image;
    outEntry.imageFileName = fname;

    size_t slash = filePath.find_last_of(L"\\/");
    std::wstring base = (slash != std::wstring::npos) ? filePath.substr(slash + 1) : filePath;
    wchar_t buf[160]{};
    std::swprintf(buf, 160, L"%s (%d \u00D7 %d)", base.c_str(), outEntry.imgWidth, outEntry.imgHeight);
    outEntry.preview = buf;
    return true;
}

void ClipboardModule::loadFromDisk() {
    std::ifstream ifs(storagePath(), std::ios::binary);
    if (!ifs.is_open()) return;

    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 3) continue;
        size_t tab1 = line.find('\t');
        if (tab1 == std::string::npos) continue;
        size_t tab2 = line.find('\t', tab1 + 1);
        if (tab2 == std::string::npos) continue;

        std::string kindStr = line.substr(0, tab1);
        std::string timeStr = line.substr(tab1 + 1, tab2 - tab1 - 1);
        std::string payload = unescapeLine(line.substr(tab2 + 1));

        bool isPinned = false;
        if (kindStr.size() == 2 && kindStr[0] == 'P') {
            isPinned = true;
            kindStr = kindStr.substr(1);
        }

        Entry e;
        e.pinned = isPinned;
        e.timestampStr = utf8ToWide(timeStr);
        if (kindStr == "T") {
            e.kind = EntryKind::Text;
            e.fullText = utf8ToWide(payload);
            e.preview = collapseWhitespace(e.fullText);
            if (!e.preview.empty()) {
                m_items.push_back(std::move(e));
            }
        } else if (kindStr == "F") {
            e.kind = EntryKind::Files;
            size_t start = 0;
            while (start <= payload.size()) {
                size_t nl = payload.find('\n', start);
                std::string one = (nl == std::string::npos) ? payload.substr(start) : payload.substr(start, nl - start);
                if (!one.empty()) e.filePaths.push_back(utf8ToWide(one));
                if (nl == std::string::npos) break;
                start = nl + 1;
            }
            if (!e.filePaths.empty()) {
                std::wstring first = e.filePaths[0];
                size_t slash = first.find_last_of(L"\\/");
                std::wstring name = (slash != std::wstring::npos) ? first.substr(slash + 1) : first;
                e.preview = (e.filePaths.size() == 1)
                    ? name
                    : (name + L" (+" + std::to_wstring(e.filePaths.size() - 1) + L" more)");
                m_items.push_back(std::move(e));
            }
        } else if (kindStr == "I") {
            // Format: width\theight\tfilename\tpreview
            size_t p1 = payload.find('\t');
            size_t p2 = (p1 != std::string::npos) ? payload.find('\t', p1 + 1) : std::string::npos;
            size_t p3 = (p2 != std::string::npos) ? payload.find('\t', p2 + 1) : std::string::npos;
            if (p1 != std::string::npos && p2 != std::string::npos) {
                e.kind = EntryKind::Image;
                e.imgWidth = std::atoi(payload.substr(0, p1).c_str());
                e.imgHeight = std::atoi(payload.substr(p1 + 1, p2 - p1 - 1).c_str());
                e.imageFileName = utf8ToWide(
                    (p3 != std::string::npos) ? payload.substr(p2 + 1, p3 - p2 - 1) : payload.substr(p2 + 1)
                );
                if (p3 != std::string::npos) {
                    e.preview = utf8ToWide(payload.substr(p3 + 1));
                } else {
                    wchar_t buf[64]{};
                    std::swprintf(buf, 64, L"Image (%d \u00D7 %d)", e.imgWidth, e.imgHeight);
                    e.preview = buf;
                }
                if (loadThumbForEntry(e)) {
                    m_items.push_back(std::move(e));
                }
            }
        }
        if (countUnpinned() >= kMaxItems && !isPinned) continue;
    }
    rebuildOrderedView();
}

void ClipboardModule::saveToDisk() const {
    std::ofstream ofs(storagePath(), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return;

    for (const auto& e : m_items) {
        std::string prefix = e.pinned ? "P" : "";
        if (e.kind == EntryKind::Text) {
            ofs << prefix << "T\t" << wideToUtf8(e.timestampStr) << "\t" << escapeLine(wideToUtf8(e.fullText)) << "\n";
        } else if (e.kind == EntryKind::Files && !e.filePaths.empty()) {
            std::string joined;
            for (size_t i = 0; i < e.filePaths.size(); ++i) {
                if (i > 0) joined.push_back('\n');
                joined += wideToUtf8(e.filePaths[i]);
            }
            ofs << prefix << "F\t" << wideToUtf8(e.timestampStr) << "\t" << escapeLine(joined) << "\n";
        } else if (e.kind == EntryKind::Image && !e.imageFileName.empty()) {
            std::string meta = std::to_string(e.imgWidth) + "\t" +
                               std::to_string(e.imgHeight) + "\t" +
                               wideToUtf8(e.imageFileName) + "\t" +
                               wideToUtf8(e.preview);
            ofs << prefix << "I\t" << wideToUtf8(e.timestampStr) << "\t" << escapeLine(meta) << "\n";
        }
    }
}

void ClipboardModule::pushEntry(Entry&& entry, bool asPinned) {
    entry.pinned = entry.pinned || asPinned;

    for (auto it = m_items.begin(); it != m_items.end(); ++it) {
        bool same = false;
        if (it->kind == entry.kind) {
            if (entry.kind == EntryKind::Text) {
                same = (it->fullText == entry.fullText);
            } else if (entry.kind == EntryKind::Files) {
                same = (it->filePaths == entry.filePaths);
            } else if (entry.kind == EntryKind::Image) {
                same = (it->imgWidth == entry.imgWidth && it->imgHeight == entry.imgHeight &&
                        it->thumbBgra.size() == entry.thumbBgra.size() &&
                        !entry.thumbBgra.empty() &&
                        std::memcmp(it->thumbBgra.data(), entry.thumbBgra.data(), entry.thumbBgra.size()) == 0);
            }
        }
        if (same) {
            if (entry.kind == EntryKind::Image && !entry.imageFileName.empty() &&
                entry.imageFileName != it->imageFileName) {
                deleteImageFile(entry.imageFileName);
            }
            Entry promoted = std::move(*it);
            promoted.timestampStr = entry.timestampStr;
            promoted.pinned = promoted.pinned || entry.pinned;
            m_items.erase(it);
            m_items.push_front(std::move(promoted));
            rebuildOrderedView();
            m_scrollOffset = 0;
            clearSelection();
            saveToDisk();
            return;
        }
    }

    m_items.push_front(std::move(entry));
    rebuildOrderedView();

    // Only evict unpinned history entries; never evict pinned/staged items
    while (countUnpinned() > kMaxItems) {
        bool removed = false;
        for (auto it = m_items.end(); it != m_items.begin();) {
            --it;
            if (!it->pinned) {
                if (it->kind == EntryKind::Image) {
                    deleteImageFile(it->imageFileName);
                }
                m_items.erase(it);
                removed = true;
                break;
            }
        }
        if (!removed) break;
    }
    m_scrollOffset = 0;
    clearSelection();
    saveToDisk();
}

bool ClipboardModule::onClipboardUpdate() {
    if (m_ignoreNextUpdate) {
        m_ignoreNextUpdate = false;
        return false;
    }

    if (!OpenClipboard(nullptr)) {
        return false;
    }

    Entry entry;
    entry.timestampStr = currentTimeLabel();
    bool captured = false;

    const UINT cfPng = pngClipboardFormat();

    if (IsClipboardFormatAvailable(CF_HDROP)) {
        if (HANDLE hDrop = GetClipboardData(CF_HDROP)) {
            if (HDROP drop = static_cast<HDROP>(GlobalLock(hDrop))) {
                UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < count && i < 64; ++i) {
                    UINT len = DragQueryFileW(drop, i, nullptr, 0);
                    if (len > 0) {
                        std::wstring p(len + 1, L'\0');
                        DragQueryFileW(drop, i, p.data(), len + 1);
                        p.resize(len);
                        entry.filePaths.push_back(std::move(p));
                    }
                }
                GlobalUnlock(hDrop);
                if (entry.filePaths.size() == 1 && isImageExtension(entry.filePaths[0])) {
                    captured = importImageFromFile(entry.filePaths[0], entry);
                }
                if (!captured && !entry.filePaths.empty()) {
                    entry.kind = EntryKind::Files;
                    std::wstring first = entry.filePaths[0];
                    size_t slash = first.find_last_of(L"\\/");
                    std::wstring name = (slash != std::wstring::npos) ? first.substr(slash + 1) : first;
                    entry.preview = (entry.filePaths.size() == 1)
                        ? name
                        : (name + L" (+" + std::to_wstring(entry.filePaths.size() - 1) + L" more)");
                    captured = true;
                }
            }
        }
    } else if (cfPng != 0 && IsClipboardFormatAvailable(cfPng)) {
        if (HANDLE hPng = GetClipboardData(cfPng)) {
            SIZE_T sz = GlobalSize(hPng);
            if (const uint8_t* ptr = static_cast<const uint8_t*>(GlobalLock(hPng))) {
                captured = importImageFromBytes(ptr, sz, entry);
                GlobalUnlock(hPng);
            }
        }
    } else if (IsClipboardFormatAvailable(CF_DIB)) {
        if (HANDLE hDib = GetClipboardData(CF_DIB)) {
            SIZE_T sz = GlobalSize(hDib);
            if (const uint8_t* ptr = static_cast<const uint8_t*>(GlobalLock(hDib))) {
                captured = importImageFromDib(ptr, sz, entry);
                GlobalUnlock(hDib);
            }
        }
    } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        if (HANDLE hText = GetClipboardData(CF_UNICODETEXT)) {
            if (const wchar_t* ptr = static_cast<const wchar_t*>(GlobalLock(hText))) {
                std::wstring txt(ptr);
                GlobalUnlock(hText);
                std::wstring prev = collapseWhitespace(txt);
                if (!prev.empty()) {
                    entry.kind = EntryKind::Text;
                    entry.fullText = std::move(txt);
                    entry.preview = std::move(prev);
                    captured = true;
                }
            }
        }
    }

    CloseClipboard();

    if (captured) {
        pushEntry(std::move(entry));
        return true;
    }
    return false;
}

bool ClipboardModule::handleDataObjectDrop(IDataObject* dataObj) {
    if (!dataObj) return false;
    bool anyAdded = false;

    FORMATETC feDrop{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM med{};
    if (SUCCEEDED(dataObj->GetData(&feDrop, &med))) {
        if (HDROP drop = static_cast<HDROP>(GlobalLock(med.hGlobal))) {
            UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::wstring> nonImages;
            for (UINT i = 0; i < count && i < 32; ++i) {
                UINT len = DragQueryFileW(drop, i, nullptr, 0);
                if (len == 0) continue;
                std::wstring p(len + 1, L'\0');
                DragQueryFileW(drop, i, p.data(), len + 1);
                p.resize(len);
                if (isImageExtension(p)) {
                    Entry imgEntry;
                    imgEntry.timestampStr = currentTimeLabel();
                    if (importImageFromFile(p, imgEntry)) {
                        pushEntry(std::move(imgEntry), true);
                        anyAdded = true;
                    }
                } else {
                    nonImages.push_back(std::move(p));
                }
            }
            GlobalUnlock(med.hGlobal);

            if (!nonImages.empty()) {
                Entry filesEntry;
                filesEntry.kind = EntryKind::Files;
                filesEntry.timestampStr = currentTimeLabel();
                filesEntry.filePaths = std::move(nonImages);
                std::wstring first = filesEntry.filePaths[0];
                size_t slash = first.find_last_of(L"\\/");
                std::wstring name = (slash != std::wstring::npos) ? first.substr(slash + 1) : first;
                filesEntry.preview = (filesEntry.filePaths.size() == 1)
                    ? name
                    : (name + L" (+" + std::to_wstring(filesEntry.filePaths.size() - 1) + L" more)");
                pushEntry(std::move(filesEntry), true);
                anyAdded = true;
            }
        }
        ReleaseStgMedium(&med);
        if (anyAdded) return true;
    }

    const UINT cfPng = pngClipboardFormat();
    if (cfPng != 0) {
        FORMATETC fePng{ static_cast<CLIPFORMAT>(cfPng), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        if (SUCCEEDED(dataObj->GetData(&fePng, &med))) {
            SIZE_T sz = GlobalSize(med.hGlobal);
            if (const uint8_t* ptr = static_cast<const uint8_t*>(GlobalLock(med.hGlobal))) {
                Entry imgEntry;
                imgEntry.timestampStr = currentTimeLabel();
                if (importImageFromBytes(ptr, sz, imgEntry)) {
                    pushEntry(std::move(imgEntry), true);
                    anyAdded = true;
                }
                GlobalUnlock(med.hGlobal);
            }
            ReleaseStgMedium(&med);
            if (anyAdded) return true;
        }
    }

    FORMATETC feDib{ CF_DIB, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (SUCCEEDED(dataObj->GetData(&feDib, &med))) {
        SIZE_T sz = GlobalSize(med.hGlobal);
        if (const uint8_t* ptr = static_cast<const uint8_t*>(GlobalLock(med.hGlobal))) {
            Entry imgEntry;
            imgEntry.timestampStr = currentTimeLabel();
            if (importImageFromDib(ptr, sz, imgEntry)) {
                pushEntry(std::move(imgEntry), true);
                anyAdded = true;
            }
            GlobalUnlock(med.hGlobal);
        }
        ReleaseStgMedium(&med);
        if (anyAdded) return true;
    }

    FORMATETC feTxt{ CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    if (SUCCEEDED(dataObj->GetData(&feTxt, &med))) {
        if (const wchar_t* ptr = static_cast<const wchar_t*>(GlobalLock(med.hGlobal))) {
            std::wstring txt(ptr);
            GlobalUnlock(med.hGlobal);
            std::wstring prev = collapseWhitespace(txt);
            if (!prev.empty()) {
                Entry txtEntry;
                txtEntry.kind = EntryKind::Text;
                txtEntry.timestampStr = currentTimeLabel();
                txtEntry.fullText = std::move(txt);
                txtEntry.preview = std::move(prev);
                pushEntry(std::move(txtEntry), true);
                anyAdded = true;
            }
        }
        ReleaseStgMedium(&med);
    }

    return anyAdded;
}

bool ClipboardModule::copyEntryToClipboard(size_t index) {
    if (index >= m_items.size()) return false;
    Entry chosen = m_items[index];

    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();

    bool ok = false;
    if (chosen.kind == EntryKind::Text) {
        size_t bytes = (chosen.fullText.size() + 1) * sizeof(wchar_t);
        if (HGLOBAL hMem = allocHGlobalBytes(chosen.fullText.c_str(), bytes)) {
            if (SetClipboardData(CF_UNICODETEXT, hMem)) ok = true;
            else GlobalFree(hMem);
        }
    } else if (chosen.kind == EntryKind::Files && !chosen.filePaths.empty()) {
        if (HGLOBAL hMem = allocDropFilesHGlobal(chosen.filePaths)) {
            if (SetClipboardData(CF_HDROP, hMem)) ok = true;
            else GlobalFree(hMem);
        }
    } else if (chosen.kind == EntryKind::Image && !chosen.imageFileName.empty()) {
        std::vector<uint8_t> pngBytes;
        if (readFileBytes(imagesDir() + L"\\" + chosen.imageFileName, pngBytes)) {
            const UINT cfPng = pngClipboardFormat();
            if (cfPng != 0) {
                if (HGLOBAL hPng = allocHGlobalBytes(pngBytes.data(), pngBytes.size())) {
                    if (SetClipboardData(cfPng, hPng)) ok = true;
                    else GlobalFree(hPng);
                }
            }
            std::vector<uint8_t> dibBytes;
            if (decodePngToDibBytes(pngBytes, dibBytes)) {
                if (HGLOBAL hDib = allocHGlobalBytes(dibBytes.data(), dibBytes.size())) {
                    if (SetClipboardData(CF_DIB, hDib)) ok = true;
                    else GlobalFree(hDib);
                }
            }
        }
    }

    if (ok) {
        m_ignoreNextUpdate = true;
    }
    CloseClipboard();

    if (ok) {
        chosen.timestampStr = currentTimeLabel();
        bool wasPinned = chosen.pinned;
        if (index > 0) {
            m_items.erase(m_items.begin() + static_cast<ptrdiff_t>(index));
            m_items.push_front(std::move(chosen));
            rebuildOrderedView();
            m_scrollOffset = 0;
            saveToDisk();
        }
        m_copiedRow = 0;
        if (!wasPinned) {
            m_copiedRow = static_cast<int>(countPinned());
        }
        m_selectedIndices.clear();
        m_selectedIndices.insert(m_copiedRow);
        m_selectionAnchor = m_copiedRow;
        m_copiedLabel = L"Copied";
        m_copiedUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(1100);
    }
    return ok;
}

bool ClipboardModule::copyEntryPathToClipboard(size_t index) {
    if (index >= m_items.size()) return false;
    const auto& entry = m_items[index];

    std::wstring pathText;
    if (entry.kind == EntryKind::Files && !entry.filePaths.empty()) {
        for (size_t i = 0; i < entry.filePaths.size(); ++i) {
            if (i > 0) pathText += L"\r\n";
            pathText += entry.filePaths[i];
        }
    } else if (entry.kind == EntryKind::Image && !entry.imageFileName.empty()) {
        pathText = imagesDir() + L"\\" + entry.imageFileName;
    } else {
        return false;
    }

    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();
    bool ok = false;
    size_t bytes = (pathText.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL hMem = allocHGlobalBytes(pathText.c_str(), bytes)) {
        if (SetClipboardData(CF_UNICODETEXT, hMem)) {
            ok = true;
            m_ignoreNextUpdate = true;
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();

    if (ok) {
        m_copiedRow = static_cast<int>(index);
        m_copiedLabel = L"Path!";
        m_copiedUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(1100);
    }
    return ok;
}

void ClipboardModule::togglePin(size_t index) {
    if (index >= m_items.size()) return;
    m_items[index].pinned = !m_items[index].pinned;
    rebuildOrderedView();
    clearSelection();
    saveToDisk();
}

bool ClipboardModule::startDragOut(size_t index) {
    if (index >= m_items.size()) return false;
    pruneSelection();

    std::vector<GlintDragDataObject::Payload> payloads;
    const bool isMultiDrag = (m_selectedIndices.size() >= 2 &&
                              m_selectedIndices.count(static_cast<int>(index)) > 0);
    int badgeCount = 0;

    if (isMultiDrag) {
        auto allPaths = collectSelectedFilePaths(m_selectedIndices);
        if (allPaths.empty()) return false;
        badgeCount = static_cast<int>(allPaths.size());
        if (HGLOBAL hDrop = allocDropFilesHGlobal(allPaths)) {
            SIZE_T sz = GlobalSize(hDrop);
            if (void* ptr = GlobalLock(hDrop)) {
                std::vector<uint8_t> buf(sz);
                std::memcpy(buf.data(), ptr, sz);
                GlobalUnlock(hDrop);
                payloads.push_back({ CF_HDROP, std::move(buf) });
            }
            GlobalFree(hDrop);
        }
    } else {
        const auto& entry = m_items[index];
        if (entry.kind == EntryKind::Text && !entry.fullText.empty()) {
            size_t bytes = (entry.fullText.size() + 1) * sizeof(wchar_t);
            std::vector<uint8_t> buf(bytes);
            std::memcpy(buf.data(), entry.fullText.c_str(), bytes);
            payloads.push_back({ CF_UNICODETEXT, std::move(buf) });
        } else if (entry.kind == EntryKind::Files && !entry.filePaths.empty()) {
            if (HGLOBAL hDrop = allocDropFilesHGlobal(entry.filePaths)) {
                SIZE_T sz = GlobalSize(hDrop);
                if (void* ptr = GlobalLock(hDrop)) {
                    std::vector<uint8_t> buf(sz);
                    std::memcpy(buf.data(), ptr, sz);
                    GlobalUnlock(hDrop);
                    payloads.push_back({ CF_HDROP, std::move(buf) });
                }
                GlobalFree(hDrop);
            }
        } else if (entry.kind == EntryKind::Image && !entry.imageFileName.empty()) {
            std::wstring pngPath = imagesDir() + L"\\" + entry.imageFileName;
            if (HGLOBAL hDrop = allocDropFilesHGlobal({ pngPath })) {
                SIZE_T sz = GlobalSize(hDrop);
                if (void* ptr = GlobalLock(hDrop)) {
                    std::vector<uint8_t> buf(sz);
                    std::memcpy(buf.data(), ptr, sz);
                    GlobalUnlock(hDrop);
                    payloads.push_back({ CF_HDROP, std::move(buf) });
                }
                GlobalFree(hDrop);
            }
            std::vector<uint8_t> pngBytes;
            if (readFileBytes(pngPath, pngBytes)) {
                std::vector<uint8_t> dibBytes;
                if (decodePngToDibBytes(pngBytes, dibBytes)) {
                    payloads.push_back({ CF_DIB, std::move(dibBytes) });
                }
                const UINT cfPng = pngClipboardFormat();
                if (cfPng != 0) {
                    payloads.push_back({ cfPng, std::move(pngBytes) });
                }
            }
        }
    }

    if (payloads.empty()) return false;

    if (GetCapture()) {
        ReleaseCapture();
    }

    struct DragScopeGuard {
        bool& active;
        int& badge;
        explicit DragScopeGuard(bool& a, int& b, int count) : active(a), badge(b) {
            active = true;
            badge = count;
        }
        ~DragScopeGuard() {
            active = false;
            badge = 0;
        }
    } guard(m_oleDragActive, m_dragBadgeCount, badgeCount);

    auto dataObj = winrt::make<GlintDragDataObject>(std::move(payloads));
    auto dropSrc = winrt::make<GlintDropSource>();
    DWORD effect = DROPEFFECT_NONE;
    DoDragDrop(dataObj.get(), dropSrc.get(), DROPEFFECT_COPY, &effect);
    return true;
}

void ClipboardModule::onWake() {
    m_hoverRow = -1;
    m_hoverPinIdx = -1;
    m_hoverPathIdx = -1;
    m_hoverClear = false;
    m_dragCandidateIdx = -1;
    m_plainClickPending = false;
    m_lassoPending = false;
    m_lassoActive = false;
    m_lassoBaseSelection.clear();
    pruneSelection();
}

void ClipboardModule::onSleep() {
    m_hoverRow = -1;
    m_hoverPinIdx = -1;
    m_hoverPathIdx = -1;
    m_hoverClear = false;
    m_copiedRow = -1;
    m_copiedLabel.clear();
    m_dragCandidateIdx = -1;
    m_plainClickPending = false;
    m_lassoPending = false;
    m_lassoActive = false;
    m_lassoBaseSelection.clear();
    clearSelection();
    if (GetCapture()) {
        ReleaseCapture();
    }
}

ClipboardModule::Layout ClipboardModule::computeLayout(const D2D1_RECT_F& c) const {
    Layout l{};
    l.headerRect = D2D1::RectF(c.left, c.top, c.right - 62.0f, c.top + 22.0f);
    l.clearBtn = D2D1::RectF(c.right - 56.0f, c.top + 1.0f, c.right, c.top + 21.0f);
    l.listRect = D2D1::RectF(c.left, c.top + 26.0f, c.right, c.bottom);

    size_t pinnedCnt = countPinned();
    size_t totalItems = m_items.size();
    struct VirtualRow {
        bool isHeader = false;
        std::wstring text;
        int dataIdx = -1;
    };
    std::vector<VirtualRow> vrows;
    if (pinnedCnt > 0) {
        vrows.push_back({ true, L"PINNED / STAGED (" + std::to_wstring(pinnedCnt) + L")", -1 });
        for (size_t i = 0; i < totalItems; ++i) {
            if (m_items[i].pinned) vrows.push_back({ false, L"", static_cast<int>(i) });
        }
    }
    size_t unpinnedCnt = totalItems - pinnedCnt;
    if (unpinnedCnt > 0) {
        if (pinnedCnt > 0) {
            vrows.push_back({ true, L"HISTORY (" + std::to_wstring(unpinnedCnt) + L")", -1 });
        }
        for (size_t i = 0; i < totalItems; ++i) {
            if (!m_items[i].pinned) vrows.push_back({ false, L"", static_cast<int>(i) });
        }
    }

    float y = l.listRect.top;
    int start = std::clamp(m_scrollOffset, 0, static_cast<int>(vrows.size()));
    for (int vi = start; vi < static_cast<int>(vrows.size()); ++vi) {
        const auto& vr = vrows[vi];
        if (vr.isHeader) {
            float hh = 16.0f;
            if (y + hh > l.listRect.bottom + 2.0f) break;
            RowLayout rl{};
            rl.isSectionHeader = true;
            rl.headerText = vr.text;
            rl.rowRect = D2D1::RectF(l.listRect.left + 2.0f, y, l.listRect.right - 2.0f, y + hh);
            l.rows.push_back(std::move(rl));
            y += hh + 2.0f;
        } else {
            float rh = 34.0f;
            if (y + rh > l.listRect.bottom + 2.0f) break;
            RowLayout rl{};
            rl.dataIndex = vr.dataIdx;
            rl.rowRect = D2D1::RectF(l.listRect.left, y, l.listRect.right, y + rh);
            rl.pinBtn = D2D1::RectF(rl.rowRect.right - 28.0f, y + 6.0f, rl.rowRect.right - 6.0f, y + rh - 6.0f);
            const auto& entry = m_items[vr.dataIdx];
            if (entry.kind == EntryKind::Files || entry.kind == EntryKind::Image) {
                rl.pathBtn = D2D1::RectF(rl.pinBtn.left - 36.0f, y + 6.0f, rl.pinBtn.left - 4.0f, y + rh - 6.0f);
            }
            l.rows.push_back(std::move(rl));
            y += rh + 4.0f;
        }
    }
    return l;
}

void ClipboardModule::ensureTextFormats(IDWriteFactory* dwrite) {
    if (!dwrite) return;
    auto addEllipsis = [&](IDWriteTextFormat* fmt) {
        if (!fmt) return;
        winrt::com_ptr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(fmt, ellipsis.put()))) {
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            fmt->SetTrimming(&trim, ellipsis.get());
        }
    };

    if (!m_headerFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 11.0f, L"en-us", m_headerFormat.put());
        if (m_headerFormat) {
            m_headerFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_headerFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }
    if (!m_itemFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 12.0f, L"en-us", m_itemFormat.put());
        if (m_itemFormat) {
            m_itemFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_itemFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_itemFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_itemFormat.get());
        }
    }
    if (!m_metaFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 10.0f, L"en-us", m_metaFormat.put());
        if (m_metaFormat) {
            m_metaFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
            m_metaFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }
    if (!m_centerFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 10.5f, L"en-us", m_centerFormat.put());
        if (m_centerFormat) {
            m_centerFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            m_centerFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }
}

void ClipboardModule::render(
    ID2D1DeviceContext* dc,
    IDWriteFactory* dwrite,
    const D2D1_RECT_F& contentRect,
    float opacity
) {
    if (!dc) return;
    m_lastContentRect = contentRect;
    ensureTextFormats(dwrite);

    Layout l = computeLayout(contentRect);

    winrt::com_ptr<ID2D1SolidColorBrush> rowBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.065f * opacity), rowBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> hoverBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f * opacity), hoverBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> badgeBg;
    dc->CreateSolidColorBrush(
        D2D1::ColorF(IModule::kUnifiedAccentTint.r, IModule::kUnifiedAccentTint.g, IModule::kUnifiedAccentTint.b, 0.24f * opacity),
        badgeBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> textBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 1.0f, 0.94f * opacity), textBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> mutedBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.86f, 0.94f, 0.60f * opacity), mutedBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> accentBrush;
    dc->CreateSolidColorBrush(
        D2D1::ColorF(IModule::kUnifiedAccentTint.r, IModule::kUnifiedAccentTint.g, IModule::kUnifiedAccentTint.b, 0.95f * opacity),
        accentBrush.put());

    auto now = std::chrono::steady_clock::now();
    bool showCleared = (now < m_clearedUntil);
    size_t unpinnedCntNow = countUnpinned();

    if (m_headerFormat) {
        size_t pinnedCnt = countPinned();
        wchar_t hbuf[112]{};
        if (showCleared && !m_clearedLabel.empty()) {
            std::swprintf(hbuf, 112, L"%s", m_clearedLabel.c_str());
        } else if (m_selectedIndices.size() >= 2) {
            int fileCount = static_cast<int>(collectSelectedFilePaths(m_selectedIndices).size());
            if (m_dragBadgeCount >= 2) {
                std::swprintf(hbuf, 112, L"Dragging %d files  \u2022  Esc to clear", m_dragBadgeCount);
            } else if (fileCount >= 2) {
                std::swprintf(hbuf, 112, L"%d files selected  \u2022  Drag out or Esc to clear", fileCount);
            } else {
                std::swprintf(hbuf, 112, L"%zu selected  \u2022  Ctrl/Shift+Click  \u2022  Esc to clear", m_selectedIndices.size());
            }
        } else if (pinnedCnt > 0) {
            std::swprintf(hbuf, 112, L"%zu pinned  \u2022  %zu/%zu history  \u2022  Shift+Clear empties PC",
                          pinnedCnt, unpinnedCntNow, kMaxItems);
        } else {
            std::swprintf(hbuf, 112, L"%zu / %zu  \u2022  Click copy  \u2022  Shift+Clear empties PC",
                          unpinnedCntNow, kMaxItems);
        }
        dc->DrawTextW(hbuf, static_cast<UINT32>(std::wcslen(hbuf)),
                      m_headerFormat.get(), l.headerRect,
                      (showCleared || m_selectedIndices.size() >= 2) ? accentBrush.get() : mutedBrush.get());
    }

    if (m_centerFormat) {
        bool canClear = (unpinnedCntNow > 0);
        D2D1_ROUNDED_RECT clrRr = D2D1::RoundedRect(l.clearBtn, 7.0f, 7.0f);
        if (canClear) {
            dc->FillRoundedRectangle(clrRr, m_hoverClear ? badgeBg.get() : rowBg.get());
            if (m_hoverClear) {
                dc->DrawRoundedRectangle(clrRr, accentBrush.get(), 1.0f);
            } else {
                dc->DrawRoundedRectangle(clrRr, badgeBg.get(), 1.0f);
            }
            dc->DrawTextW(L"Clear", 5, m_centerFormat.get(), l.clearBtn, textBrush.get());
        } else {
            winrt::com_ptr<ID2D1SolidColorBrush> dimBg;
            dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.03f * opacity), dimBg.put());
            winrt::com_ptr<ID2D1SolidColorBrush> dimTxt;
            dc->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.86f, 0.94f, 0.30f * opacity), dimTxt.put());
            dc->FillRoundedRectangle(clrRr, dimBg.get());
            dc->DrawTextW(L"Clear", 5, m_centerFormat.get(), l.clearBtn, dimTxt.get());
        }
    }

    if (m_items.empty()) {
        if (m_centerFormat) {
            const wchar_t* msg = showCleared
                ? L"Clipboard cleared\nCopy text or drop files/images here to stage"
                : L"Clipboard & Shelf empty\nCopy text or drop files/images here to stage";
            dc->DrawTextW(msg, static_cast<UINT32>(std::wcslen(msg)),
                          m_centerFormat.get(), l.listRect, mutedBrush.get());
        }
        return;
    }

    bool showCopied = (m_copiedRow >= 0 && now < m_copiedUntil);

    for (const auto& rl : l.rows) {
        if (rl.isSectionHeader) {
            if (m_headerFormat) {
                dc->DrawTextW(rl.headerText.c_str(), static_cast<UINT32>(rl.headerText.size()),
                              m_headerFormat.get(), rl.rowRect, accentBrush.get());
            }
            continue;
        }

        int idx = rl.dataIndex;
        if (idx < 0 || idx >= static_cast<int>(m_items.size())) continue;
        auto& e = m_items[idx];
        const auto& r = rl.rowRect;

        bool isSelected = (m_selectedIndices.count(idx) > 0);
        if (isSelected) {
            winrt::com_ptr<ID2D1SolidColorBrush> selBg;
            dc->CreateSolidColorBrush(
                D2D1::ColorF(IModule::kUnifiedAccentTint.r, IModule::kUnifiedAccentTint.g, IModule::kUnifiedAccentTint.b, 0.24f * opacity),
                selBg.put());
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), selBg.get());
            dc->DrawRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), accentBrush.get(), 1.5f);
        } else {
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f),
                                     (m_hoverRow == idx) ? hoverBg.get() : rowBg.get());
            if (e.pinned) {
                dc->DrawRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), badgeBg.get(), 1.0f);
            }
        }

        D2D1_RECT_F badgeRect = D2D1::RectF(r.left + 8.0f, r.top + 5.0f, r.left + 38.0f, r.bottom - 5.0f);
        if (e.kind == EntryKind::Image && !e.thumbBgra.empty() && e.thumbW > 0 && e.thumbH > 0) {
            if (!e.thumbBitmap) {
                D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_NONE,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
                );
                dc->CreateBitmap(
                    D2D1::SizeU(e.thumbW, e.thumbH),
                    e.thumbBgra.data(),
                    e.thumbW * 4,
                    &props,
                    e.thumbBitmap.put()
                );
            }
            if (e.thumbBitmap) {
                dc->DrawBitmap(e.thumbBitmap.get(), badgeRect, opacity, D2D1_INTERPOLATION_MODE_LINEAR);
            }
        } else {
            dc->FillRoundedRectangle(D2D1::RoundedRect(badgeRect, 5.0f, 5.0f), badgeBg.get());
            if (m_centerFormat) {
                const wchar_t* kindLbl = (e.kind == EntryKind::Files) ? L"FILE"
                                       : (e.kind == EntryKind::Image ? L"IMG" : L"TXT");
                dc->DrawTextW(kindLbl, static_cast<UINT32>(std::wcslen(kindLbl)),
                              m_centerFormat.get(), badgeRect, accentBrush.get());
            }
        }

        bool hasPathBtn = (rl.pathBtn.right > rl.pathBtn.left);
        float rightBoundary = hasPathBtn ? rl.pathBtn.left : rl.pinBtn.left;
        D2D1_RECT_F metaRect = D2D1::RectF(rightBoundary - 46.0f, r.top, rightBoundary - 4.0f, r.bottom);
        D2D1_RECT_F txtRect = D2D1::RectF(badgeRect.right + 8.0f, r.top, metaRect.left - 4.0f, r.bottom);

        if (m_itemFormat) {
            dc->DrawTextW(e.preview.c_str(), static_cast<UINT32>(e.preview.size()),
                          m_itemFormat.get(), txtRect, textBrush.get());
        }
        if (m_metaFormat) {
            const std::wstring& meta = (showCopied && idx == m_copiedRow) ? m_copiedLabel : e.timestampStr;
            dc->DrawTextW(meta.c_str(), static_cast<UINT32>(meta.size()),
                          m_metaFormat.get(), metaRect,
                          (showCopied && idx == m_copiedRow) ? accentBrush.get() : mutedBrush.get());
        }

        if (hasPathBtn && m_centerFormat) {
            dc->FillRoundedRectangle(D2D1::RoundedRect(rl.pathBtn, 5.0f, 5.0f),
                                     (m_hoverPathIdx == idx) ? hoverBg.get() : badgeBg.get());
            dc->DrawTextW(L"Path", 4, m_centerFormat.get(), rl.pathBtn, textBrush.get());
        }

        if (m_centerFormat) {
            dc->FillRoundedRectangle(D2D1::RoundedRect(rl.pinBtn, 5.0f, 5.0f),
                                     (m_hoverPinIdx == idx || e.pinned) ? badgeBg.get() : rowBg.get());
            const wchar_t* pinSym = e.pinned ? L"\u2605" : L"\u2606";
            dc->DrawTextW(pinSym, 1, m_centerFormat.get(), rl.pinBtn,
                          e.pinned ? accentBrush.get() : mutedBrush.get());
        }
    }

    if (m_lassoActive) {
        D2D1_RECT_F lasso = D2D1::RectF(
            std::min(m_lassoStartX, m_lassoCurX),
            std::min(m_lassoStartY, m_lassoCurY),
            std::max(m_lassoStartX, m_lassoCurX),
            std::max(m_lassoStartY, m_lassoCurY)
        );
        lasso.left = std::clamp(lasso.left, contentRect.left, contentRect.right);
        lasso.right = std::clamp(lasso.right, contentRect.left, contentRect.right);
        lasso.top = std::clamp(lasso.top, contentRect.top, contentRect.bottom);
        lasso.bottom = std::clamp(lasso.bottom, contentRect.top, contentRect.bottom);

        winrt::com_ptr<ID2D1SolidColorBrush> lassoFill;
        dc->CreateSolidColorBrush(
            D2D1::ColorF(IModule::kUnifiedAccentTint.r, IModule::kUnifiedAccentTint.g, IModule::kUnifiedAccentTint.b, 0.16f * opacity),
            lassoFill.put());
        winrt::com_ptr<ID2D1SolidColorBrush> lassoBorder;
        dc->CreateSolidColorBrush(
            D2D1::ColorF(IModule::kUnifiedAccentTint.r, IModule::kUnifiedAccentTint.g, IModule::kUnifiedAccentTint.b, 0.85f * opacity),
            lassoBorder.put());

        D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(lasso, 4.0f, 4.0f);
        dc->FillRoundedRectangle(rr, lassoFill.get());
        dc->DrawRoundedRectangle(rr, lassoBorder.get(), 1.25f);
    }
}

bool ClipboardModule::onMouseDown(float x, float y, bool rightButton) {
    Layout l = computeLayout(m_lastContentRect);

    if (rightButton) {
        for (const auto& rl : l.rows) {
            if (!rl.isSectionHeader && ptInRect(x, y, rl.rowRect)) {
                return copyEntryPathToClipboard(static_cast<size_t>(rl.dataIndex));
            }
        }
        return false;
    }

    if (ptInRect(x, y, l.clearBtn)) {
        if (countUnpinned() > 0) {
            bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
            clearUnpinnedEntries(shiftDown);
        }
        return true;
    }

    bool ctrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    for (const auto& rl : l.rows) {
        if (rl.isSectionHeader) continue;
        if (ptInRect(x, y, rl.pinBtn)) {
            togglePin(static_cast<size_t>(rl.dataIndex));
            return true;
        }
        if (rl.pathBtn.right > rl.pathBtn.left && ptInRect(x, y, rl.pathBtn)) {
            copyEntryPathToClipboard(static_cast<size_t>(rl.dataIndex));
            return true;
        }
        if (ptInRect(x, y, rl.rowRect)) {
            int idx = rl.dataIndex;

            if (ctrlDown) {
                if (m_selectedIndices.count(idx) > 0) {
                    m_selectedIndices.erase(idx);
                } else {
                    m_selectedIndices.insert(idx);
                }
                m_selectionAnchor = idx;
                m_dragCandidateIdx = -1;
                m_plainClickPending = false;
                m_lassoPending = true;
                m_lassoActive = false;
                m_lassoAdditive = true;
                m_lassoBaseSelection = m_selectedIndices;
                m_lassoStartX = m_lassoCurX = x;
                m_lassoStartY = m_lassoCurY = y;
                return true;
            }
            if (shiftDown) {
                int anchor = (m_selectionAnchor >= 0 && m_selectionAnchor < static_cast<int>(m_items.size()))
                    ? m_selectionAnchor : idx;
                int lo = std::min(anchor, idx);
                int hi = std::max(anchor, idx);
                m_selectedIndices.clear();
                for (int k = lo; k <= hi; ++k) {
                    m_selectedIndices.insert(k);
                }
                m_dragCandidateIdx = -1;
                m_plainClickPending = false;
                m_lassoPending = true;
                m_lassoActive = false;
                m_lassoAdditive = true;
                m_lassoBaseSelection = m_selectedIndices;
                m_lassoStartX = m_lassoCurX = x;
                m_lassoStartY = m_lassoCurY = y;
                return true;
            }

            if (m_selectedIndices.count(idx) > 0) {
                // Already selected: dragging initiates multi-file OLE DoDragDrop after ~5px deadzone
                m_dragCandidateIdx = idx;
                m_plainClickPending = true;
                m_lassoPending = false;
                m_lassoActive = false;
                m_dragStartX = x;
                m_dragStartY = y;
                return true;
            }

            // Unselected item: click copies it; dragging starts rubber-band selection
            m_selectedIndices.clear();
            m_selectedIndices.insert(idx);
            m_selectionAnchor = idx;
            m_dragCandidateIdx = idx;
            m_plainClickPending = true;
            m_lassoPending = true;
            m_lassoActive = false;
            m_lassoAdditive = false;
            m_lassoBaseSelection.clear();
            m_lassoStartX = m_lassoCurX = x;
            m_lassoStartY = m_lassoCurY = y;
            return true;
        }
    }

    // Empty space inside Clipboard content area: start rubber-band selection
    if (ptInRect(x, y, m_lastContentRect)) {
        m_lassoPending = true;
        m_lassoActive = false;
        m_lassoAdditive = (ctrlDown || shiftDown);
        if (m_lassoAdditive) {
            m_lassoBaseSelection = m_selectedIndices;
        } else {
            m_selectedIndices.clear();
            m_selectionAnchor = -1;
            m_lassoBaseSelection.clear();
        }
        m_lassoStartX = m_lassoCurX = x;
        m_lassoStartY = m_lassoCurY = y;
        m_dragCandidateIdx = -1;
        m_plainClickPending = false;
        return true;
    }

    return false;
}

bool ClipboardModule::onMouseMove(float x, float y) {
    if (m_lassoPending || m_lassoActive) {
        if (!m_lassoActive && std::hypot(x - m_lassoStartX, y - m_lassoStartY) >= 5.0f) {
            m_lassoActive = true;
            m_plainClickPending = false;
            m_dragCandidateIdx = -1;
        }
        if (m_lassoActive) {
            m_lassoCurX = x;
            m_lassoCurY = y;

            float lx1 = std::min(m_lassoStartX, m_lassoCurX);
            float lx2 = std::max(m_lassoStartX, m_lassoCurX);
            float ly1 = std::min(m_lassoStartY, m_lassoCurY);
            float ly2 = std::max(m_lassoStartY, m_lassoCurY);

            m_selectedIndices = m_lassoAdditive ? m_lassoBaseSelection : std::set<int>{};
            Layout l = computeLayout(m_lastContentRect);
            for (const auto& rl : l.rows) {
                if (rl.isSectionHeader) continue;
                bool intersects = !(rl.rowRect.right < lx1 || rl.rowRect.left > lx2 ||
                                    rl.rowRect.bottom < ly1 || rl.rowRect.top > ly2);
                if (intersects) {
                    int idx = rl.dataIndex;
                    if (idx >= 0 && idx < static_cast<int>(m_items.size())) {
                        const auto& e = m_items[idx];
                        if ((e.kind == EntryKind::Files && !e.filePaths.empty()) ||
                            (e.kind == EntryKind::Image && !e.imageFileName.empty())) {
                            m_selectedIndices.insert(idx);
                            if (m_selectionAnchor < 0) m_selectionAnchor = idx;
                        }
                    }
                }
            }
            return true;
        }
        return false;
    }

    if (m_dragCandidateIdx >= 0) {
        float dx = x - m_dragStartX;
        float dy = y - m_dragStartY;
        if (std::hypot(dx, dy) >= 5.0f) {
            int idx = m_dragCandidateIdx;
            m_dragCandidateIdx = -1;
            m_plainClickPending = false;
            startDragOut(static_cast<size_t>(idx));
            return true;
        }
        return false;
    }

    Layout l = computeLayout(m_lastContentRect);
    int nextHover = -1;
    int nextPin = -1;
    int nextPath = -1;
    for (const auto& rl : l.rows) {
        if (rl.isSectionHeader) continue;
        if (ptInRect(x, y, rl.rowRect)) {
            nextHover = rl.dataIndex;
            if (ptInRect(x, y, rl.pinBtn)) nextPin = rl.dataIndex;
            else if (rl.pathBtn.right > rl.pathBtn.left && ptInRect(x, y, rl.pathBtn)) nextPath = rl.dataIndex;
            break;
        }
    }
    bool nextClear = (countUnpinned() > 0) && ptInRect(x, y, l.clearBtn);
    if (nextHover != m_hoverRow || nextPin != m_hoverPinIdx ||
        nextPath != m_hoverPathIdx || nextClear != m_hoverClear) {
        m_hoverRow = nextHover;
        m_hoverPinIdx = nextPin;
        m_hoverPathIdx = nextPath;
        m_hoverClear = nextClear;
        return true;
    }
    return false;
}

bool ClipboardModule::onMouseUp(float /*x*/, float /*y*/, bool rightButton) {
    if (rightButton) return false;
    if (m_lassoActive) {
        m_lassoActive = false;
        m_lassoPending = false;
        m_lassoBaseSelection.clear();
        m_dragCandidateIdx = -1;
        m_plainClickPending = false;
        return true;
    }
    m_lassoPending = false;
    m_lassoBaseSelection.clear();

    if (m_plainClickPending && m_dragCandidateIdx >= 0) {
        int idx = m_dragCandidateIdx;
        m_dragCandidateIdx = -1;
        m_plainClickPending = false;
        m_selectedIndices.clear();
        m_selectedIndices.insert(idx);
        m_selectionAnchor = idx;
        copyEntryToClipboard(static_cast<size_t>(idx));
        return true;
    }
    m_dragCandidateIdx = -1;
    m_plainClickPending = false;
    return false;
}

bool ClipboardModule::onKeyDown(WPARAM vk) {
    if (vk == VK_ESCAPE) {
        if (!m_selectedIndices.empty()) {
            clearSelection();
            return true;
        }
        return false;
    }
    if ((vk == 'A' || vk == 'a') && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
        m_selectedIndices.clear();
        for (size_t i = 0; i < m_items.size(); ++i) {
            const auto& e = m_items[i];
            if ((e.kind == EntryKind::Files && !e.filePaths.empty()) ||
                (e.kind == EntryKind::Image && !e.imageFileName.empty())) {
                m_selectedIndices.insert(static_cast<int>(i));
            }
        }
        if (!m_selectedIndices.empty()) {
            m_selectionAnchor = *m_selectedIndices.begin();
        }
        return true;
    }
    return false;
}

bool ClipboardModule::onMouseWheel(float x, float y, int delta) {
    Layout l = computeLayout(m_lastContentRect);
    if (!ptInRect(x, y, l.listRect)) return false;

    size_t pinnedCnt = countPinned();
    size_t unpinnedCnt = m_items.size() - pinnedCnt;
    int totalVirtual = static_cast<int>(m_items.size()) +
                       (pinnedCnt > 0 ? 1 : 0) +
                       ((pinnedCnt > 0 && unpinnedCnt > 0) ? 1 : 0);
    int maxOffset = std::max(0, totalVirtual - kVisibleRows);
    if (maxOffset <= 0) return false;

    int dir = (delta > 0) ? -1 : 1;
    int next = std::clamp(m_scrollOffset + dir, 0, maxOffset);
    if (next != m_scrollOffset) {
        m_scrollOffset = next;
        return true;
    }
    return false;
}
