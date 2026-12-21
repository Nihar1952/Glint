#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ITheme.h"
#include "FrostedGlassTheme.h"
#include "PlainBlackTheme.h"

class ThemeRegistry {
public:
    ThemeRegistry() {
        registerTheme<FrostedGlassTheme>();
        registerTheme<PlainBlackTheme>();
    }

    template <typename T, typename... Args>
    void registerTheme(Args&&... args) {
        m_themes.push_back(std::make_unique<T>(std::forward<Args>(args)...));
    }

    int count() const { return static_cast<int>(m_themes.size()); }

    const ITheme* get(int index) const {
        if (m_themes.empty()) return nullptr;
        int n = count();
        return m_themes[(index % n + n) % n].get();
    }

    int findIndexById(const std::wstring& id) const {
        for (int i = 0; i < count(); ++i) {
            if (id == m_themes[i]->id()) return i;
        }
        return 0;
    }

private:
    std::vector<std::unique_ptr<ITheme>> m_themes;
};