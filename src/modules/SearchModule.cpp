#include "SearchModule.h"
#include "sqlite3.h"

#include <shellapi.h>
#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <deque>
#include <unordered_set>

namespace {

bool ptInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string s(needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), needed, nullptr, nullptr);
    return s;
}

std::wstring utf8ToWide(const char* s) {
    if (!s || s[0] == '\0') return {};
    int len = static_cast<int>(std::strlen(s));
    int needed = MultiByteToWideChar(CP_UTF8, 0, s, len, nullptr, 0);
    if (needed <= 0) return {};
    std::wstring w(needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, len, w.data(), needed);
    return w;
}

std::wstring toLowerStr(std::wstring s) {
    for (wchar_t& ch : s) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return s;
}

bool shouldSkipDirName(const wchar_t* name) {
    if (!name || name[0] == L'\0') return true;
    if (name[0] == L'.') {
        if (_wcsicmp(name, L".git") == 0 || _wcsicmp(name, L".vs") == 0 || _wcsicmp(name, L".cache") == 0) {
            return true;
        }
    }
    if (name[0] == L'$') return true;
    return _wcsicmp(name, L"Windows") == 0 ||
           _wcsicmp(name, L"WinSxS") == 0 ||
           _wcsicmp(name, L"servicing") == 0 ||
           _wcsicmp(name, L"System Volume Information") == 0 ||
           _wcsicmp(name, L"node_modules") == 0 ||
           _wcsicmp(name, L"__pycache__") == 0 ||
           _wcsicmp(name, L"Temp") == 0;
}

std::string buildFts5Query(const std::wstring& rawQuery) {
    std::string out;
    std::wstring token;
    auto flushToken = [&]() {
        if (token.empty()) return;
        std::string u8 = wideToUtf8(token);
        std::string clean;
        clean.reserve(u8.size());
        for (char c : u8) {
            if (c != '"' && c != '*' && c != '(' && c != ')' && c != ':' && c != '^') {
                clean.push_back(c);
            }
        }
        if (!clean.empty()) {
            if (!out.empty()) out += " AND ";
            out += "\"" + clean + "\"*";
        }
        token.clear();
    };

    for (wchar_t ch : rawQuery) {
        if (std::iswspace(ch)) {
            flushToken();
        } else {
            token.push_back(ch);
        }
    }
    flushToken();
    return out;
}

std::wstring parentOfPath(const std::wstring& p) {
    size_t slash = p.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"";
    if (slash == 2 && p.size() >= 3 && p[1] == L':') {
        return p.substr(0, 3);
    }
    return p.substr(0, slash);
}

} // namespace

SearchModule::SearchModule() {
    m_worker = std::thread([this]() { workerLoop(); });
}

SearchModule::~SearchModule() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopWorker = true;
    }
    m_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

std::wstring SearchModule::dbPath() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring dir = (len > 0 && len < MAX_PATH) ? std::wstring(buf, len) : L".";
    dir += L"\\Glint";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\search_index.db";
}

void SearchModule::setNotifyHwnd(HWND hwnd, UINT msgId) {
    m_notifyHwnd = hwnd;
    m_notifyMsg = msgId;
}

void SearchModule::postUiUpdate() {
    if (m_notifyHwnd && m_notifyMsg != 0) {
        PostMessageW(m_notifyHwnd, m_notifyMsg, 0, 0);
    }
}

bool SearchModule::processPendingUpdates() {
    bool changed = m_dirtyUi.exchange(false);
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_hasPendingResults) {
        m_results = std::move(m_pendingResults);
        m_pendingResults.clear();
        m_hasPendingResults = false;
        m_selectedIdx = 0;
        m_scrollOffset = 0;
        changed = true;
    }
    return changed;
}

void SearchModule::resetCaretBlink() {
    m_caretVisible = true;
    m_lastCaretToggle = std::chrono::steady_clock::now();
}

void SearchModule::onTick() {
    if (!m_awake || !m_searchFocused) return;
    auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration<double>(now - m_lastCaretToggle).count() >= kCaretBlinkIntervalSec) {
        m_caretVisible = !m_caretVisible;
        m_lastCaretToggle = now;
    }
}

void SearchModule::onWake() {
    m_awake = true;
    m_searchFocused = true;
    resetCaretBlink();
    m_hoverRow = -1;
    m_hoverRescan = false;
    if (!m_initialIndexChecked) {
        triggerIndex(false);
    }
}

void SearchModule::onSleep() {
    m_awake = false;
    m_caretVisible = false;
    m_hoverRow = -1;
    m_hoverRescan = false;
}

void SearchModule::scheduleQuery() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pendingQuery = m_query;
        m_queryPending = true;
        m_queryDue = std::chrono::steady_clock::now() + std::chrono::milliseconds(65);
    }
    m_cv.notify_one();
}

void SearchModule::triggerIndex(bool force) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_indexPending = true;
        if (force) m_forceIndex = true;
        m_initialIndexChecked = true;
    }
    m_cv.notify_one();
}

bool SearchModule::openDatabase() {
    if (m_db) return true;
    std::string pathU8 = wideToUtf8(dbPath());
    if (sqlite3_open(pathU8.c_str(), &m_db) != SQLITE_OK) {
        if (m_db) {
            sqlite3_close(m_db);
            m_db = nullptr;
        }
        return false;
    }

    sqlite3_busy_timeout(m_db, 1500);
    sqlite3_exec(m_db, "PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;", nullptr, nullptr, nullptr);
    const char* ddl =
        "CREATE VIRTUAL TABLE IF NOT EXISTS files_fts USING fts5("
        "  name, path, is_dir UNINDEXED, tokenize='unicode61 remove_diacritics 2'"
        ");"
        "CREATE TABLE IF NOT EXISTS meta(key TEXT PRIMARY KEY, value TEXT);";
    if (sqlite3_exec(m_db, ddl, nullptr, nullptr, nullptr) != SQLITE_OK) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }

    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "SELECT count(*) FROM files_fts;", -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            m_indexedCount.store(sqlite3_column_int64(stmt, 0));
        }
        sqlite3_finalize(stmt);
    }
    return true;
}

void SearchModule::closeDatabase() {
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

void SearchModule::workerLoop() {
    while (true) {
        bool doQuery = false;
        std::wstring queryStr;
        bool doIndex = false;
        bool forceIdx = false;

        {
            std::unique_lock<std::mutex> lock(m_mutex);
            while (!m_stopWorker && !m_indexPending) {
                if (m_queryPending) {
                    auto now = std::chrono::steady_clock::now();
                    if (now >= m_queryDue) {
                        break;
                    }
                    m_cv.wait_until(lock, m_queryDue);
                } else {
                    m_cv.wait(lock);
                }
            }
            if (m_stopWorker) break;

            if (m_queryPending && std::chrono::steady_clock::now() >= m_queryDue) {
                doQuery = true;
                queryStr = m_pendingQuery;
                m_queryPending = false;
            }
            if (m_indexPending) {
                doIndex = true;
                forceIdx = m_forceIndex;
                m_indexPending = false;
                m_forceIndex = false;
            }
        }

        if (!openDatabase()) continue;

        if (doQuery) {
            runQueryOnWorker(queryStr);
        }
        if (doIndex) {
            if (forceIdx || m_indexedCount.load() == 0) {
                runIndexOnWorker();
                // Re-run active query after index finishes if user already typed
                std::wstring curQ;
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    curQ = m_pendingQuery;
                }
                if (!curQ.empty()) {
                    runQueryOnWorker(curQ);
                }
            }
        }
    }
    closeDatabase();
}

void SearchModule::runQueryOnWorker(const std::wstring& query) {
    std::vector<SearchResult> results;
    std::string fts = buildFts5Query(query);

    if (!fts.empty() && m_db) {
        const char* sql =
            "SELECT name, path, is_dir FROM files_fts "
            "WHERE files_fts MATCH ? "
            "ORDER BY bm25(files_fts, 10.0, 1.0) "
            "LIMIT 40;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(m_db, sql, -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, fts.c_str(), -1, SQLITE_TRANSIENT);
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                const char* n = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
                const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
                int isDir = sqlite3_column_int(stmt, 2);
                SearchResult r;
                r.name = utf8ToWide(n);
                r.path = utf8ToWide(p);
                r.parentDir = parentOfPath(r.path);
                r.isDir = (isDir != 0);
                results.push_back(std::move(r));
            }
            sqlite3_finalize(stmt);
        }
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pendingResults = std::move(results);
        m_hasPendingResults = true;
    }
    postUiUpdate();
}

void SearchModule::runIndexOnWorker() {
    if (!m_db) return;
    m_indexing.store(true);
    m_dirtyUi.store(true);
    postUiUpdate();

    sqlite3_exec(m_db, "DELETE FROM files_fts;", nullptr, nullptr, nullptr);
    m_indexedCount.store(0);

    sqlite3_stmt* insertStmt = nullptr;
    if (sqlite3_prepare_v2(m_db, "INSERT INTO files_fts(name, path, is_dir) VALUES (?, ?, ?);", -1, &insertStmt, nullptr) != SQLITE_OK) {
        m_indexing.store(false);
        return;
    }

    struct WalkNode {
        std::wstring dir;
        int depth;
    };
    std::deque<WalkNode> queue;
    std::unordered_set<std::wstring> visitedDirs;

    auto enqueueRoot = [&](const std::wstring& root) {
        if (root.empty()) return;
        std::wstring norm = root;
        while (norm.size() > 3 && (norm.back() == L'\\' || norm.back() == L'/')) norm.pop_back();
        std::wstring key = toLowerStr(norm);
        if (visitedDirs.insert(key).second) {
            queue.push_back({ norm, 0 });
        }
    };

    // Prioritize user profile directories first
    wchar_t profileBuf[MAX_PATH]{};
    DWORD pLen = GetEnvironmentVariableW(L"USERPROFILE", profileBuf, MAX_PATH);
    if (pLen > 0 && pLen < MAX_PATH) {
        std::wstring prof(profileBuf, pLen);
        enqueueRoot(prof + L"\\Desktop");
        enqueueRoot(prof + L"\\Documents");
        enqueueRoot(prof + L"\\Downloads");
        enqueueRoot(prof + L"\\Pictures");
        enqueueRoot(prof + L"\\Videos");
        enqueueRoot(prof + L"\\Music");
        enqueueRoot(prof);
    }

    // Add all fixed local drives
    wchar_t drives[512]{};
    DWORD dLen = GetLogicalDriveStringsW(511, drives);
    for (const wchar_t* d = drives; d < drives + dLen && *d; d += std::wcslen(d) + 1) {
        if (GetDriveTypeW(d) == DRIVE_FIXED) {
            enqueueRoot(d);
        }
    }

    constexpr int64_t kMaxIndexedFiles = 180000;
    constexpr int kMaxDepth = 7;
    int64_t totalInserted = 0;
    int batchCount = 0;

    sqlite3_exec(m_db, "BEGIN TRANSACTION;", nullptr, nullptr, nullptr);

    while (!queue.empty() && totalInserted < kMaxIndexedFiles) {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_stopWorker) break;
        }

        WalkNode cur = std::move(queue.front());
        queue.pop_front();

        std::wstring pattern = cur.dir;
        if (pattern.back() != L'\\') pattern.push_back(L'\\');
        pattern.push_back(L'*');

        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileExW(
            pattern.c_str(),
            FindExInfoBasic,
            &fd,
            FindExSearchNameMatch,
            nullptr,
            FIND_FIRST_EX_LARGE_FETCH
        );
        if (hFind == INVALID_HANDLE_VALUE) continue;

        do {
            if (fd.cFileName[0] == L'.' &&
                (fd.cFileName[1] == L'\0' || (fd.cFileName[1] == L'.' && fd.cFileName[2] == L'\0'))) {
                continue;
            }
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) continue;

            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (isDir && shouldSkipDirName(fd.cFileName)) continue;

            std::wstring fullPath = cur.dir;
            if (fullPath.back() != L'\\') fullPath.push_back(L'\\');
            fullPath += fd.cFileName;

            std::string nameU8 = wideToUtf8(fd.cFileName);
            std::string pathU8 = wideToUtf8(fullPath);

            sqlite3_reset(insertStmt);
            sqlite3_bind_text(insertStmt, 1, nameU8.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(insertStmt, 2, pathU8.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(insertStmt, 3, isDir ? 1 : 0);
            sqlite3_step(insertStmt);

            ++totalInserted;
            ++batchCount;

            if (isDir && cur.depth < kMaxDepth) {
                std::wstring key = toLowerStr(fullPath);
                if (visitedDirs.insert(key).second) {
                    queue.push_back({ std::move(fullPath), cur.depth + 1 });
                }
            }

            if (batchCount >= 2500) {
                sqlite3_exec(m_db, "COMMIT; BEGIN TRANSACTION;", nullptr, nullptr, nullptr);
                batchCount = 0;
                m_indexedCount.store(totalInserted);
                if (m_awake) {
                    m_dirtyUi.store(true);
                    postUiUpdate();
                }
            }
        } while (FindNextFileW(hFind, &fd) && totalInserted < kMaxIndexedFiles);

        FindClose(hFind);
    }

    sqlite3_exec(m_db, "COMMIT;", nullptr, nullptr, nullptr);
    sqlite3_finalize(insertStmt);

    m_indexedCount.store(totalInserted);
    m_indexing.store(false);
    m_dirtyUi.store(true);
    postUiUpdate();
}

void SearchModule::openResult(int resultIndex, bool revealInExplorer) {
    if (resultIndex < 0 || resultIndex >= static_cast<int>(m_results.size())) return;
    const auto& r = m_results[resultIndex];
    if (revealInExplorer) {
        std::wstring args = L"/select,\"" + r.path + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        ShellExecuteW(nullptr, L"open", r.path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

SearchModule::Layout SearchModule::computeLayout(const D2D1_RECT_F& c) const {
    Layout l{};
    l.rescanBtn = D2D1::RectF(c.right - 66.0f, c.top + 2.0f, c.right, c.top + 32.0f);
    l.searchBox = D2D1::RectF(c.left, c.top + 2.0f, l.rescanBtn.left - 8.0f, c.top + 32.0f);
    l.statusRect = D2D1::RectF(c.left + 4.0f, c.top + 35.0f, c.right - 4.0f, c.top + 51.0f);
    l.listRect = D2D1::RectF(c.left, c.top + 54.0f, c.right, c.bottom);

    float rowH = 34.0f;
    float gap = 4.0f;
    for (int i = 0; i < kVisibleRows; ++i) {
        float y = l.listRect.top + i * (rowH + gap);
        if (y + rowH > l.listRect.bottom + 2.0f) break;
        l.rowRects.push_back(D2D1::RectF(l.listRect.left, y, l.listRect.right, y + rowH));
    }
    return l;
}

void SearchModule::ensureTextFormats(IDWriteFactory* dwrite) {
    if (!dwrite) return;
    auto addEllipsis = [&](IDWriteTextFormat* fmt) {
        if (!fmt) return;
        winrt::com_ptr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwrite->CreateEllipsisTrimmingSign(fmt, ellipsis.put()))) {
            DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
            fmt->SetTrimming(&trim, ellipsis.get());
        }
    };

    if (!m_queryFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 13.0f, L"en-us", m_queryFormat.put());
        if (m_queryFormat) {
            m_queryFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_queryFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_queryFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_queryFormat.get());
        }
    }
    if (!m_statusFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 10.5f, L"en-us", m_statusFormat.put());
        if (m_statusFormat) {
            m_statusFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_statusFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }
    if (!m_titleFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 12.0f, L"en-us", m_titleFormat.put());
        if (m_titleFormat) {
            m_titleFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_titleFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_titleFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_titleFormat.get());
        }
    }
    if (!m_pathFormat) {
        dwrite->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
                                 DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                 10.0f, L"en-us", m_pathFormat.put());
        if (m_pathFormat) {
            m_pathFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            m_pathFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            m_pathFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            addEllipsis(m_pathFormat.get());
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

void SearchModule::render(
    ID2D1DeviceContext* dc,
    IDWriteFactory* dwrite,
    const D2D1_RECT_F& contentRect,
    float opacity
) {
    if (!dc) return;
    m_lastContentRect = contentRect;
    ensureTextFormats(dwrite);

    Layout l = computeLayout(contentRect);

    winrt::com_ptr<ID2D1SolidColorBrush> boxBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f * opacity), boxBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> rowBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f * opacity), rowBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> selBg;
    dc->CreateSolidColorBrush(
        D2D1::ColorF(IModule::kUnifiedAccentTint.r, IModule::kUnifiedAccentTint.g, IModule::kUnifiedAccentTint.b, 0.28f * opacity),
        selBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> hoverBg;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f * opacity), hoverBg.put());
    winrt::com_ptr<ID2D1SolidColorBrush> rimBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f * opacity), rimBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> textBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.96f, 0.97f, 1.0f, 0.95f * opacity), textBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> mutedBrush;
    dc->CreateSolidColorBrush(D2D1::ColorF(0.82f, 0.86f, 0.94f, 0.60f * opacity), mutedBrush.put());
    winrt::com_ptr<ID2D1SolidColorBrush> accentBrush;
    dc->CreateSolidColorBrush(
        D2D1::ColorF(IModule::kUnifiedAccentTint.r, IModule::kUnifiedAccentTint.g, IModule::kUnifiedAccentTint.b, 0.95f * opacity),
        accentBrush.put());

    // Search input box
    D2D1_ROUNDED_RECT boxRr = D2D1::RoundedRect(l.searchBox, 9.0f, 9.0f);
    dc->FillRoundedRectangle(boxRr, boxBg.get());
    dc->DrawRoundedRectangle(boxRr, rimBrush.get(), 1.0f);

    D2D1_RECT_F queryTextRect = D2D1::RectF(l.searchBox.left + 12.0f, l.searchBox.top,
                                            l.searchBox.right - 10.0f, l.searchBox.bottom);
    if (m_queryFormat) {
        dc->PushAxisAlignedClip(queryTextRect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float caretX = queryTextRect.left;

        if (m_query.empty()) {
            const wchar_t* ph = L"\U0001F50D  Type to search files across drives\u2026";
            dc->DrawTextW(ph, static_cast<UINT32>(std::wcslen(ph)),
                          m_queryFormat.get(), queryTextRect, mutedBrush.get());
        } else {
            float maxW = std::max(1.0f, queryTextRect.right - queryTextRect.left);
            float maxH = std::max(1.0f, queryTextRect.bottom - queryTextRect.top);
            winrt::com_ptr<IDWriteTextLayout> layout;
            if (dwrite && SUCCEEDED(dwrite->CreateTextLayout(
                    m_query.c_str(), static_cast<UINT32>(m_query.size()),
                    m_queryFormat.get(), maxW, maxH, layout.put()))) {
                dc->DrawTextLayout(D2D1::Point2F(queryTextRect.left, queryTextRect.top),
                                   layout.get(), textBrush.get());
                FLOAT hitX = 0.0f, hitY = 0.0f;
                DWRITE_HIT_TEST_METRICS metrics{};
                if (SUCCEEDED(layout->HitTestTextPosition(
                        static_cast<UINT32>(m_query.size()), FALSE, &hitX, &hitY, &metrics))) {
                    caretX = queryTextRect.left + hitX;
                }
            } else {
                dc->DrawTextW(m_query.c_str(), static_cast<UINT32>(m_query.size()),
                              m_queryFormat.get(), queryTextRect, textBrush.get());
            }
        }

        if (m_awake && m_searchFocused && m_caretVisible) {
            caretX = std::clamp(caretX, queryTextRect.left, queryTextRect.right - 1.5f);
            float midY = (queryTextRect.top + queryTextRect.bottom) * 0.5f;
            dc->DrawLine(
                D2D1::Point2F(caretX, midY - 8.0f),
                D2D1::Point2F(caretX, midY + 8.0f),
                accentBrush.get(),
                1.5f
            );
        }

        dc->PopAxisAlignedClip();
    }

    // Rescan button
    dc->FillRoundedRectangle(D2D1::RoundedRect(l.rescanBtn, 9.0f, 9.0f),
                             m_hoverRescan ? hoverBg.get() : boxBg.get());
    if (m_centerFormat) {
        const wchar_t* btnLbl = m_indexing.load() ? L"Indexing" : L"Rescan";
        dc->DrawTextW(btnLbl, static_cast<UINT32>(std::wcslen(btnLbl)),
                      m_centerFormat.get(), l.rescanBtn, textBrush.get());
    }

    // Status line
    if (m_statusFormat) {
        wchar_t sbuf[96]{};
        int64_t cnt = m_indexedCount.load();
        if (m_indexing.load()) {
            std::swprintf(sbuf, 96, L"Indexing drives\u2026 %lld items", cnt);
        } else if (m_query.empty()) {
            std::swprintf(sbuf, 96, L"%lld files indexed  \u2022  Enter: Open  \u2022  Right-click: Explorer", cnt);
        } else {
            std::swprintf(sbuf, 96, L"%zu results (%lld indexed)", m_results.size(), cnt);
        }
        dc->DrawTextW(sbuf, static_cast<UINT32>(std::wcslen(sbuf)),
                      m_statusFormat.get(), l.statusRect, mutedBrush.get());
    }

    if (m_query.empty()) {
        if (m_centerFormat) {
            const wchar_t* hint = L"Start typing any filename or folder";
            dc->DrawTextW(hint, static_cast<UINT32>(std::wcslen(hint)),
                          m_centerFormat.get(), l.listRect, mutedBrush.get());
        }
        return;
    }

    if (m_results.empty()) {
        if (m_centerFormat) {
            const wchar_t* emptyMsg = L"No matching files";
            dc->DrawTextW(emptyMsg, static_cast<UINT32>(std::wcslen(emptyMsg)),
                          m_centerFormat.get(), l.listRect, mutedBrush.get());
        }
        return;
    }

    for (int i = 0; i < static_cast<int>(l.rowRects.size()); ++i) {
        int idx = i + m_scrollOffset;
        if (idx >= static_cast<int>(m_results.size())) break;
        const auto& res = m_results[idx];
        const auto& r = l.rowRects[i];

        ID2D1SolidColorBrush* bg = (idx == m_selectedIdx)
            ? selBg.get()
            : ((m_hoverRow == i) ? hoverBg.get() : rowBg.get());
        dc->FillRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), bg);

        D2D1_RECT_F iconRect = D2D1::RectF(r.left + 8.0f, r.top, r.left + 30.0f, r.bottom);
        if (m_centerFormat) {
            const wchar_t* icon = res.isDir ? L"\U0001F4C1" : L"\U0001F4C4";
            dc->DrawTextW(icon, static_cast<UINT32>(std::wcslen(icon)),
                          m_centerFormat.get(), iconRect, accentBrush.get());
        }

        D2D1_RECT_F nameRect = D2D1::RectF(iconRect.right + 4.0f, r.top + 3.0f, r.right - 10.0f, r.top + 19.0f);
        D2D1_RECT_F pathRect = D2D1::RectF(iconRect.right + 4.0f, r.top + 18.0f, r.right - 10.0f, r.bottom - 2.0f);

        if (m_titleFormat) {
            dc->DrawTextW(res.name.c_str(), static_cast<UINT32>(res.name.size()),
                          m_titleFormat.get(), nameRect, textBrush.get());
        }
        if (m_pathFormat) {
            dc->DrawTextW(res.parentDir.c_str(), static_cast<UINT32>(res.parentDir.size()),
                          m_pathFormat.get(), pathRect, mutedBrush.get());
        }
    }
}

bool SearchModule::onMouseDown(float x, float y, bool rightButton) {
    Layout l = computeLayout(m_lastContentRect);

    if (!rightButton && ptInRect(x, y, l.searchBox)) {
        m_searchFocused = true;
        resetCaretBlink();
        return true;
    }

    if (!rightButton && ptInRect(x, y, l.rescanBtn)) {
        if (!m_indexing.load()) {
            triggerIndex(true);
        }
        return true;
    }

    for (int i = 0; i < static_cast<int>(l.rowRects.size()); ++i) {
        if (ptInRect(x, y, l.rowRects[i])) {
            int idx = i + m_scrollOffset;
            if (idx < static_cast<int>(m_results.size())) {
                m_selectedIdx = idx;
                openResult(idx, rightButton);
                return true;
            }
        }
    }
    return false;
}

bool SearchModule::onMouseMove(float x, float y) {
    Layout l = computeLayout(m_lastContentRect);
    int nextHover = -1;
    for (int i = 0; i < static_cast<int>(l.rowRects.size()); ++i) {
        if (ptInRect(x, y, l.rowRects[i])) {
            nextHover = i;
            break;
        }
    }
    bool nextRescan = ptInRect(x, y, l.rescanBtn);
    if (nextHover != m_hoverRow || nextRescan != m_hoverRescan) {
        m_hoverRow = nextHover;
        m_hoverRescan = nextRescan;
        return true;
    }
    return false;
}

bool SearchModule::onMouseWheel(float x, float y, int delta) {
    Layout l = computeLayout(m_lastContentRect);
    if (!ptInRect(x, y, l.listRect)) return false;

    int maxOffset = std::max(0, static_cast<int>(m_results.size()) - static_cast<int>(l.rowRects.size()));
    if (maxOffset <= 0) return false;

    int dir = (delta > 0) ? -1 : 1;
    int next = std::clamp(m_scrollOffset + dir, 0, maxOffset);
    if (next != m_scrollOffset) {
        m_scrollOffset = next;
        return true;
    }
    return false;
}

bool SearchModule::onChar(wchar_t ch) {
    if (ch == L'\b') {
        m_searchFocused = true;
        resetCaretBlink();
        if (!m_query.empty()) {
            m_query.pop_back();
            scheduleQuery();
            return true;
        }
        return false;
    }
    if (ch >= 0x20 && ch != 0x7F) {
        if (m_query.size() < 96) {
            m_searchFocused = true;
            resetCaretBlink();
            m_query.push_back(ch);
            scheduleQuery();
            return true;
        }
    }
    return false;
}

bool SearchModule::onKeyDown(WPARAM vk) {
    if (vk == VK_ESCAPE) {
        if (!m_query.empty()) {
            m_query.clear();
            m_searchFocused = true;
            resetCaretBlink();
            scheduleQuery();
            return true;
        }
        return false;
    }
    if (vk == VK_UP) {
        if (!m_results.empty() && m_selectedIdx > 0) {
            --m_selectedIdx;
            if (m_selectedIdx < m_scrollOffset) m_scrollOffset = m_selectedIdx;
            return true;
        }
        return false;
    }
    if (vk == VK_DOWN) {
        if (!m_results.empty() && m_selectedIdx + 1 < static_cast<int>(m_results.size())) {
            ++m_selectedIdx;
            if (m_selectedIdx >= m_scrollOffset + kVisibleRows) {
                m_scrollOffset = m_selectedIdx - kVisibleRows + 1;
            }
            return true;
        }
        return false;
    }
    if (vk == VK_RETURN) {
        if (!m_results.empty()) {
            openResult(m_selectedIdx, false);
            return true;
        }
        return false;
    }
    return false;
}
