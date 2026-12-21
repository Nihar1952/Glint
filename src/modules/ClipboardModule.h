#pragma once
#include <unknwn.h>
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <objidl.h>
#include <winrt/base.h>

#include <chrono>
#include <cstdint>
#include <deque>
#include <set>
#include <string>
#include <vector>

#include "IModule.h"

class ClipboardModule final : public IModule {
public:
    static constexpr size_t kMaxItems = 50;
    static constexpr int kVisibleRows = 6;
    static constexpr uint32_t kThumbSize = 44;

    enum class EntryKind { Text, Files, Image };

    struct Entry {
        EntryKind kind = EntryKind::Text;
        bool pinned = false;
        std::wstring preview;
        std::wstring fullText;
        std::vector<std::wstring> filePaths;
        std::wstring imageFileName; // Stored under %LOCALAPPDATA%\Glint\clipboard
        std::vector<uint8_t> thumbBgra;
        uint32_t thumbW = 0;
        uint32_t thumbH = 0;
        int imgWidth = 0;
        int imgHeight = 0;
        std::wstring timestampStr;
        winrt::com_ptr<ID2D1Bitmap1> thumbBitmap;
    };

    ClipboardModule();
    ~ClipboardModule() override = default;

    const wchar_t* id() const override { return L"clipboard"; }
    const wchar_t* title() const override { return L"Clipboard"; }
    D2D1_SIZE_F preferredSize() const override { return D2D1::SizeF(500.0f, 300.0f); }
    D2D1_COLOR_F accentTint() const override { return IModule::kUnifiedAccentTint; }

    // Called from GlintApp on WM_CLIPBOARDUPDATE (event-driven, zero polling)
    bool onClipboardUpdate();

    // Called from GlintApp's IDropTarget::Drop
    bool handleDataObjectDrop(IDataObject* dataObj);

    bool isOleDragActive() const { return m_oleDragActive; }
    bool isDragOrSelectActive() const { return m_oleDragActive || m_lassoActive || m_lassoPending; }

    void onWake() override;
    void onSleep() override;

    void render(
        ID2D1DeviceContext* dc,
        IDWriteFactory* dwrite,
        const D2D1_RECT_F& contentRect,
        float opacity
    ) override;

    bool onMouseDown(float x, float y, bool rightButton) override;
    bool onMouseMove(float x, float y) override;
    bool onMouseUp(float x, float y, bool rightButton) override;
    bool onMouseWheel(float x, float y, int delta) override;
    bool onKeyDown(WPARAM vk) override;

private:
    struct RowLayout {
        int dataIndex = -1;
        bool isSectionHeader = false;
        std::wstring headerText;
        D2D1_RECT_F rowRect{};
        D2D1_RECT_F pinBtn{};
        D2D1_RECT_F pathBtn{};
    };

    struct Layout {
        D2D1_RECT_F headerRect{};
        D2D1_RECT_F clearBtn{};
        D2D1_RECT_F listRect{};
        std::vector<RowLayout> rows;
    };

    Layout computeLayout(const D2D1_RECT_F& content) const;
    void ensureTextFormats(IDWriteFactory* dwrite);
    void pushEntry(Entry&& entry, bool asPinned = false);
    bool copyEntryToClipboard(size_t index);
    bool copyEntryPathToClipboard(size_t index);
    void togglePin(size_t index);
    bool startDragOut(size_t index);
    void deleteImageFile(const std::wstring& fileName) const;
    void clearUnpinnedEntries(bool alsoClearSystemClipboard = false);
    void clearSelection();
    void pruneSelection();
    std::vector<std::wstring> collectSelectedFilePaths(const std::set<int>& indices) const;
    void rebuildOrderedView();
    size_t countPinned() const;
    size_t countUnpinned() const;

    bool importImageFromBytes(const uint8_t* data, size_t size, Entry& outEntry);
    bool importImageFromDib(const uint8_t* dibData, size_t size, Entry& outEntry);
    bool importImageFromFile(const std::wstring& filePath, Entry& outEntry);
    bool loadThumbForEntry(Entry& entry);

    void loadFromDisk();
    void saveToDisk() const;
    static std::wstring storageDir();
    static std::wstring imagesDir();
    static std::wstring storagePath();

    std::deque<Entry> m_items;
    int m_scrollOffset = 0;
    int m_hoverRow = -1;
    int m_hoverPinIdx = -1;
    int m_hoverPathIdx = -1;
    bool m_hoverClear = false;
    bool m_ignoreNextUpdate = false;
    int m_copiedRow = -1;
    std::wstring m_copiedLabel;
    std::chrono::steady_clock::time_point m_copiedUntil{};
    std::wstring m_clearedLabel;
    std::chrono::steady_clock::time_point m_clearedUntil{};
    D2D1_RECT_F m_lastContentRect{};

    int m_dragCandidateIdx = -1;
    bool m_plainClickPending = false;
    bool m_oleDragActive = false;
    int m_dragBadgeCount = 0;
    float m_dragStartX = 0.0f;
    float m_dragStartY = 0.0f;
    bool m_lassoPending = false;
    bool m_lassoActive = false;
    bool m_lassoAdditive = false;
    float m_lassoStartX = 0.0f;
    float m_lassoStartY = 0.0f;
    float m_lassoCurX = 0.0f;
    float m_lassoCurY = 0.0f;
    std::set<int> m_lassoBaseSelection;
    std::set<int> m_selectedIndices;
    int m_selectionAnchor = -1;
    uint64_t m_nextImageId = 1;

    winrt::com_ptr<IDWriteTextFormat> m_headerFormat;
    winrt::com_ptr<IDWriteTextFormat> m_itemFormat;
    winrt::com_ptr<IDWriteTextFormat> m_metaFormat;
    winrt::com_ptr<IDWriteTextFormat> m_centerFormat;
};
