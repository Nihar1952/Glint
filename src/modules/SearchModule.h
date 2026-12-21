#pragma once
#include <unknwn.h>
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>
#include <winrt/base.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "IModule.h"

struct sqlite3;

class SearchModule final : public IModule {
public:
    static constexpr int kVisibleRows = 5;

    struct SearchResult {
        std::wstring name;
        std::wstring path;
        std::wstring parentDir;
        bool isDir = false;
    };

    SearchModule();
    ~SearchModule() override;

    const wchar_t* id() const override { return L"search"; }
    const wchar_t* title() const override { return L"Search"; }
    D2D1_SIZE_F preferredSize() const override { return D2D1::SizeF(520.0f, 300.0f); }
    D2D1_COLOR_F accentTint() const override { return IModule::kUnifiedAccentTint; }

    void setNotifyHwnd(HWND hwnd, UINT msgId);
    bool processPendingUpdates();

    void onTick() override;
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
    bool onMouseWheel(float x, float y, int delta) override;
    bool onChar(wchar_t ch) override;
    bool onKeyDown(WPARAM vk) override;

private:
    struct Layout {
        D2D1_RECT_F searchBox{};
        D2D1_RECT_F rescanBtn{};
        D2D1_RECT_F statusRect{};
        D2D1_RECT_F listRect{};
        std::vector<D2D1_RECT_F> rowRects;
    };

    Layout computeLayout(const D2D1_RECT_F& content) const;
    void ensureTextFormats(IDWriteFactory* dwrite);
    void scheduleQuery();
    void triggerIndex(bool force);
    void openResult(int resultIndex, bool revealInExplorer);
    void postUiUpdate();
    void resetCaretBlink();

    void workerLoop();
    bool openDatabase();
    void closeDatabase();
    void runQueryOnWorker(const std::wstring& query);
    void runIndexOnWorker();
    static std::wstring dbPath();

    HWND m_notifyHwnd = nullptr;
    UINT m_notifyMsg = 0;
    bool m_awake = false;
    bool m_searchFocused = true;
    bool m_caretVisible = true;
    std::chrono::steady_clock::time_point m_lastCaretToggle{};
    static constexpr double kCaretBlinkIntervalSec = 0.53;

    std::wstring m_query;
    std::vector<SearchResult> m_results;
    int m_selectedIdx = 0;
    int m_scrollOffset = 0;
    int m_hoverRow = -1;
    bool m_hoverRescan = false;
    D2D1_RECT_F m_lastContentRect{};

    std::atomic<bool> m_indexing{ false };
    std::atomic<int64_t> m_indexedCount{ 0 };
    std::atomic<bool> m_dirtyUi{ false };

    std::thread m_worker;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stopWorker = false;
    bool m_queryPending = false;
    std::chrono::steady_clock::time_point m_queryDue{};
    std::wstring m_pendingQuery;
    bool m_indexPending = false;
    bool m_forceIndex = false;
    bool m_initialIndexChecked = false;
    std::vector<SearchResult> m_pendingResults;
    bool m_hasPendingResults = false;

    sqlite3* m_db = nullptr;

    winrt::com_ptr<IDWriteTextFormat> m_queryFormat;
    winrt::com_ptr<IDWriteTextFormat> m_statusFormat;
    winrt::com_ptr<IDWriteTextFormat> m_titleFormat;
    winrt::com_ptr<IDWriteTextFormat> m_pathFormat;
    winrt::com_ptr<IDWriteTextFormat> m_centerFormat;
};
