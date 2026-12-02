#include "ConfigDialog.h"
#include "ConfigDialogInternal.h"
#include "common/WindowEnumerator.h"

#include <algorithm>
#include <commctrl.h>
#include <limits>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace stage {

void ConfigDialog::refresh_process_lists() {
    HWND available = child(IDC_PROC_LIST);
    if (!available) return;
    if (!ListView_DeleteAllItems(available)) {
        return;
    }

    auto windows = WindowEnumerator::enumerate(
        nullptr, cfg_.processes.ignored);
    std::sort(windows.begin(), windows.end(),
        [](const WindowInfo& a, const WindowInfo& b) {
            return a.process < b.process;
        });

    int row = 0;
    for (const auto& window : windows) {
        if (window.process.empty()) continue;

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.iSubItem = 0;
        item.pszText = const_cast<LPWSTR>(window.process.c_str());
        const int inserted = ListView_InsertItem(available, &item);
        if (inserted < 0) {
            ListView_DeleteAllItems(available);
            return;
        }

        LVITEMW title_item{};
        title_item.iSubItem = 1;
        title_item.pszText = const_cast<LPWSTR>(window.title.c_str());
        SendMessageW(available,
                     LVM_SETITEMTEXTW,
                     static_cast<WPARAM>(inserted),
                     reinterpret_cast<LPARAM>(&title_item));
        if (inserted == (std::numeric_limits<int>::max)()) {
            ListView_DeleteAllItems(available);
            return;
        }
        row = inserted + 1;
    }

    if (ListView_GetItemCount(available) > 0) {
        LVITEMW selection{};
        selection.state = LVIS_SELECTED | LVIS_FOCUSED;
        selection.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        SendMessageW(available,
                     LVM_SETITEMSTATE,
                     0,
                     reinterpret_cast<LPARAM>(&selection));
    }

    HWND ignored = child(IDC_PROC_IGNLIST);
    if (!ignored) return;
    if (!ListView_DeleteAllItems(ignored)) {
        return;
    }

    int ignored_row = 0;
    for (const auto& process : cfg_.processes.ignored) {
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = ignored_row;
        item.iSubItem = 0;
        item.pszText = const_cast<LPWSTR>(process.c_str());
        const int inserted = ListView_InsertItem(ignored, &item);
        if (inserted < 0) {
            ListView_DeleteAllItems(ignored);
            return;
        }
        if (inserted == (std::numeric_limits<int>::max)()) {
            ListView_DeleteAllItems(ignored);
            return;
        }
        ignored_row = inserted + 1;
    }
}

void ConfigDialog::normalize_ignored_processes() {
    std::vector<std::wstring> unique;
    std::set<std::wstring> seen;
    for (const auto& process : cfg_.processes.ignored) {
        std::wstring key = config_dialog_lower_exe(process);
        if (key.empty() || !seen.insert(key).second) continue;
        unique.push_back(std::move(key));
    }
    cfg_.processes.ignored = std::move(unique);
}

}
