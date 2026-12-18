#include "capture/WindowDetector.h"

#include <dwmapi.h>
#include <algorithm>
#include <cwchar>

namespace justsnip {

namespace {

bool IsRectValid(const RECT& r, int minW, int minH) {
    return (r.right - r.left) >= minW && (r.bottom - r.top) >= minH;
}

RECT ClampRect(const RECT& r, int maxW, int maxH) {
    RECT out{};
    out.left = std::clamp<LONG>(r.left, 0, maxW);
    out.top = std::clamp<LONG>(r.top, 0, maxH);
    out.right = std::clamp<LONG>(r.right, 0, maxW);
    out.bottom = std::clamp<LONG>(r.bottom, 0, maxH);
    return out;
}

RECT IntersectRects(const RECT& a, const RECT& b) {
    RECT out{};
    out.left = std::max(a.left, b.left);
    out.top = std::max(a.top, b.top);
    out.right = std::min(a.right, b.right);
    out.bottom = std::min(a.bottom, b.bottom);
    return out;
}

bool IsIgnoredDesktopClass(HWND hwnd) {
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, 128) <= 0) {
        return false;
    }
    return std::wcscmp(cls, L"Progman") == 0 ||
           std::wcscmp(cls, L"WorkerW") == 0 ||
           std::wcscmp(cls, L"EdgeUiInputTopWndClass") == 0 ||
           std::wcscmp(cls, L"NativeHWNDHost") == 0;
}

bool IsWindowCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
        return cloaked != 0;
    }
    return false;
}

bool GetVisualWindowRect(HWND hwnd, RECT& outRect) {
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outRect, sizeof(outRect)))) {
        if (outRect.right > outRect.left && outRect.bottom > outRect.top) {
            return true;
        }
    }
    return GetWindowRect(hwnd, &outRect) != FALSE;
}

struct ChildEnumContext {
    int originX;
    int originY;
    RECT parentBounds;
    int64_t parentArea;
    std::vector<RECT>* regions;
};

BOOL CALLBACK EnumChildRegionsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<ChildEnumContext*>(lParam);
    if (!ctx || !ctx->regions) {
        return FALSE;
    }
    if (!IsWindowVisible(hwnd)) {
        return TRUE;
    }
    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) {
        return TRUE;
    }
    rc.left -= ctx->originX;
    rc.top -= ctx->originY;
    rc.right -= ctx->originX;
    rc.bottom -= ctx->originY;
    rc = IntersectRects(rc, ctx->parentBounds);

    if (!IsRectValid(rc, 28, 24)) {
        return TRUE;
    }

    const int64_t area = static_cast<int64_t>(rc.right - rc.left) * (rc.bottom - rc.top);
    // Keep meaningful sub-regions distinct from the full parent window
    if (area < ctx->parentArea * 95 / 100) {
        ctx->regions->push_back(rc);
    }
    return TRUE;
}

struct TopEnumContext {
    DWORD selfPid;
    int originX;
    int originY;
    int maxW;
    int maxH;
    std::vector<DetectedWindow>* windows;
};

BOOL CALLBACK EnumTopWindowsProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<TopEnumContext*>(lParam);
    if (!ctx || !ctx->windows) {
        return FALSE;
    }

    if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == ctx->selfPid) {
        return TRUE;
    }

    if (IsIgnoredDesktopClass(hwnd)) {
        return TRUE;
    }

    const LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((exStyle & WS_EX_LAYERED) && (exStyle & WS_EX_TRANSPARENT)) {
        return TRUE;
    }
    if (exStyle & WS_EX_LAYERED) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags)) {
            if ((flags & LWA_ALPHA) && alpha == 0) {
                return TRUE;
            }
        }
    }

    if (IsWindowCloaked(hwnd)) {
        return TRUE;
    }

    RECT screenRect{};
    if (!GetVisualWindowRect(hwnd, screenRect)) {
        return TRUE;
    }

    RECT localRect{};
    localRect.left = screenRect.left - ctx->originX;
    localRect.top = screenRect.top - ctx->originY;
    localRect.right = screenRect.right - ctx->originX;
    localRect.bottom = screenRect.bottom - ctx->originY;
    localRect = ClampRect(localRect, ctx->maxW, ctx->maxH);

    if (!IsRectValid(localRect, 16, 16)) {
        return TRUE;
    }

    DetectedWindow dw{};
    dw.hwnd = hwnd;
    dw.visualBounds = localRect;

    // Collect distinct child control/pane regions inside this window
    const int64_t parentArea = static_cast<int64_t>(localRect.right - localRect.left) *
                               (localRect.bottom - localRect.top);
    ChildEnumContext childCtx{ctx->originX, ctx->originY, localRect, parentArea, &dw.childRegions};
    EnumChildWindows(hwnd, EnumChildRegionsProc, reinterpret_cast<LPARAM>(&childCtx));

    // Also include the client area if it meaningfully differs from full frame (e.g. non-client titlebar)
    RECT clientRc{};
    if (GetClientRect(hwnd, &clientRc) && clientRc.right > 0 && clientRc.bottom > 0) {
        POINT tl{clientRc.left, clientRc.top};
        POINT br{clientRc.right, clientRc.bottom};
        if (ClientToScreen(hwnd, &tl) && ClientToScreen(hwnd, &br)) {
            RECT localClient{
                tl.x - ctx->originX,
                tl.y - ctx->originY,
                br.x - ctx->originX,
                br.y - ctx->originY};
            localClient = IntersectRects(localClient, localRect);
            if (IsRectValid(localClient, 32, 32)) {
                const int64_t cArea = static_cast<int64_t>(localClient.right - localClient.left) *
                                      (localClient.bottom - localClient.top);
                if (cArea < parentArea * 95 / 100) {
                    dw.childRegions.push_back(localClient);
                }
            }
        }
    }

    ctx->windows->push_back(std::move(dw));
    return TRUE;
}

} // namespace

void WindowDetector::CaptureSnapshot(
    int virtualOriginX,
    int virtualOriginY,
    int virtualWidth,
    int virtualHeight,
    const std::vector<RECT>& monitorRects) {
    Clear();
    virtualWidth_ = virtualWidth;
    virtualHeight_ = virtualHeight;
    monitorRects_ = monitorRects;

    TopEnumContext ctx{
        GetCurrentProcessId(),
        virtualOriginX,
        virtualOriginY,
        virtualWidth,
        virtualHeight,
        &windows_};
    EnumWindows(EnumTopWindowsProc, reinterpret_cast<LPARAM>(&ctx));
}

RECT WindowDetector::HitTest(int x, int y, bool preferChildRegion) const {
    POINT pt{x, y};

    // Walk top-level windows in Z-order (front-to-back).
    // Stop at the first visible window containing pt so occluded windows never bleed through.
    for (const DetectedWindow& win : windows_) {
        if (!PtInRect(&win.visualBounds, pt)) {
            continue;
        }

        if (preferChildRegion && !win.childRegions.empty()) {
            // Hovering near the top titlebar (top 28px) or outer 6px frame selects the entire window
            const bool nearEdge =
                (y - win.visualBounds.top) < 28 ||
                (x - win.visualBounds.left) < 6 ||
                (win.visualBounds.right - x) < 6 ||
                (win.visualBounds.bottom - y) < 6;

            if (!nearEdge) {
                const RECT* bestChild = nullptr;
                int64_t bestArea = INT64_MAX;
                for (const RECT& child : win.childRegions) {
                    if (PtInRect(&child, pt)) {
                        const int64_t area = static_cast<int64_t>(child.right - child.left) *
                                             (child.bottom - child.top);
                        if (area < bestArea) {
                            bestArea = area;
                            bestChild = &child;
                        }
                    }
                }
                if (bestChild) {
                    return *bestChild;
                }
            }
        }

        return win.visualBounds;
    }

    // Fallback: select the monitor containing cursor
    for (const RECT& mon : monitorRects_) {
        if (PtInRect(&mon, pt)) {
            return mon;
        }
    }
    return RECT{0, 0, virtualWidth_, virtualHeight_};
}

void WindowDetector::SetSnapshotForTesting(
    std::vector<DetectedWindow> windows,
    std::vector<RECT> monitorRects,
    int virtualWidth,
    int virtualHeight) {
    windows_ = std::move(windows);
    monitorRects_ = std::move(monitorRects);
    virtualWidth_ = virtualWidth;
    virtualHeight_ = virtualHeight;
}

void WindowDetector::Clear() {
    windows_.clear();
    monitorRects_.clear();
    virtualWidth_ = 0;
    virtualHeight_ = 0;
}

} // namespace justsnip
