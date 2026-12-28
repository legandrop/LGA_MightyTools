#include "qa/WindowPlacementProbe.h"

#include "platform/WindowPlacement.h"

#include <QRectF>
#include <QString>

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <thread>

namespace {

constexpr wchar_t kClassName[] = L"LGA_MightyTools_PlacementProbe";
constexpr UINT kMinimize = WM_APP + 1;
constexpr UINT kSlowRestore = WM_APP + 2;
constexpr DWORD kBlockMs = 700;
constexpr RECT kHome{300, 200, 1100, 800};

// La ventana de prueba vive en su propio hilo, como la de otra app.
std::atomic<bool> g_minimizing{false};
std::atomic<bool> g_blockRestore{false};
std::atomic<int> g_minWidth{0};
HANDLE g_blocked = nullptr;

bool onMonitor(const RECT &rect)
{
    return MonitorFromRect(&rect, MONITOR_DEFAULTTONULL) != nullptr;
}

LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (g_minimizing && message == WM_WINDOWPOSCHANGING) {
        // El escritorio del runner no tiene Explorador y deja las minimizadas a la vista; el de verdad las
        // manda a -32000.
        auto *pos = reinterpret_cast<WINDOWPOS *>(lParam);
        pos->flags &= ~UINT(SWP_NOMOVE);
        pos->x = -32000;
        pos->y = -32000;
    }
    if (g_blockRestore && !IsIconic(hwnd)) {
        // El instante de la falla: ya no figura minimizada y su rectangulo todavia es el de minimizada.
        RECT rect{};
        if (GetWindowRect(hwnd, &rect) && !onMonitor(rect)) {
            g_blockRestore = false;
            SetEvent(g_blocked);
            Sleep(kBlockMs);
        }
    }
    switch (message) {
    case kMinimize:
        g_minimizing = true;
        ShowWindow(hwnd, SW_SHOWMINNOACTIVE);
        g_minimizing = false;
        return 0;
    case kSlowRestore:
        g_blockRestore = true;
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        g_blockRestore = false;
        return 0;
    case WM_GETMINMAXINFO:
        if (g_minWidth > 0) {
            reinterpret_cast<MINMAXINFO *>(lParam)->ptMinTrackSize.x = g_minWidth;
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

void usePerMonitorDpi()
{
    using SetContext = HANDLE(WINAPI *)(HANDLE);
    const auto set = reinterpret_cast<SetContext>(
        reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext")));
    if (set) set(reinterpret_cast<HANDLE>(static_cast<LONG_PTR>(-4))); // PER_MONITOR_AWARE_V2
}

// Nunca en el escritorio de quien usa la PC: solo en el que crea run_headless.ps1.
bool onRunnerDesktop()
{
    wchar_t name[256] = {};
    DWORD needed = 0;
    return GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, name, sizeof(name), &needed)
        && !std::wcsncmp(name, L"LGA_QA_", 7);
}

bool sameRect(const RECT &a, const RECT &b)
{
    return EqualRect(&a, &b) != 0;
}

} // namespace

int runWindowPlacementProbe()
{
    if (!onRunnerDesktop()) {
        std::fprintf(stderr, "window-placement: solo corre por run_headless.ps1\n");
        return 2;
    }
    usePerMonitorDpi();
    g_blocked = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWND hwnd = nullptr;
    std::thread owner([&]() {
        usePerMonitorDpi();
        WNDCLASSW type{};
        type.lpfnWndProc = &windowProc;
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpszClassName = kClassName;
        RegisterClassW(&type);
        hwnd = CreateWindowExW(WS_EX_NOACTIVATE, kClassName, L"Placement probe", WS_OVERLAPPEDWINDOW, kHome.left,
                               kHome.top, kHome.right - kHome.left, kHome.bottom - kHome.top, nullptr, nullptr,
                               type.hInstance, nullptr);
        if (hwnd) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        SetEvent(ready);
        MSG message;
        while (hwnd && GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
    });
    WaitForSingleObject(ready, INFINITE);

    int failures = 0;
    const auto check = [&](bool ok, const char *what) {
        std::fprintf(stdout, "%s %s\n", ok ? "ok   " : "FALLO", what);
        if (!ok) ++failures;
    };
    const auto rect = [&]() {
        SendMessageW(hwnd, WM_NULL, 0, 0); // que el hilo de la ventana haya terminado lo pendiente
        RECT value{};
        GetWindowRect(hwnd, &value);
        std::fprintf(stdout, "      %ld,%ld %ldx%ld\n", value.left, value.top, value.right - value.left,
                     value.bottom - value.top);
        return value;
    };
    const auto goHome = [&]() {
        SetWindowPos(hwnd, nullptr, kHome.left, kHome.top, kHome.right - kHome.left, kHome.bottom - kHome.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    };
    const QRectF leftHalf(0, 0, 0.5, 1);

    if (!hwnd) {
        check(false, "se creo la ventana de prueba");
    } else {
        const quintptr window = reinterpret_cast<quintptr>(hwnd);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof(monitor);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
        const int half = int(monitor.rcWork.right - monitor.rcWork.left) / 2;
        const auto isHalf = [&](const RECT &value) {
            // El borde invisible suma unos pixeles por lado; el movedor ya comparo lo visible con 2 px.
            return std::abs(int(value.right - value.left) - half) <= 40 && onMonitor(value);
        };
        QString error;

        check(WindowPlacement::moveWindow(window, leftHalf, &error) && isHalf(rect()), "una ventana comun se acomoda");

        // La que tarda en restaurarse, en el instante en que no esta minimizada y sigue en -32000.
        goHome();
        SendMessageW(hwnd, kMinimize, 0, 0);
        RECT minimized{};
        GetWindowRect(hwnd, &minimized);
        check(IsIconic(hwnd) && !onMonitor(minimized), "minimizada, queda fuera de los monitores");
        PostMessageW(hwnd, kSlowRestore, 0, 0);
        check(WaitForSingleObject(g_blocked, 5000) == WAIT_OBJECT_0, "la restauracion quedo trabada a mitad de camino");
        RECT during{};
        GetWindowRect(hwnd, &during);
        check(!IsIconic(hwnd) && !onMonitor(during), "trabada: no figura minimizada y sigue fuera de los monitores");
        error.clear();
        const bool moved = WindowPlacement::moveWindow(window, leftHalf, &error);
        check(!moved && !error.isEmpty(), "trabada: se rechaza con un aviso");
        check(sameRect(rect(), kHome), "al terminar de restaurarse vuelve a su lugar, no a -32000");
        WINDOWPLACEMENT placement{};
        placement.length = sizeof(placement);
        GetWindowPlacement(hwnd, &placement);
        check(onMonitor(placement.rcNormalPosition), "su posicion normal guardada sigue en un monitor");
        check(WindowPlacement::moveWindow(window, leftHalf, &error) && isHalf(rect()), "ya restaurada, se acomoda");

        // Una app que limita su tamano: el movimiento no sale y vuelve adonde estaba.
        goHome();
        g_minWidth = half + 200;
        goHome();
        const RECT limited = rect();
        error.clear();
        check(!WindowPlacement::moveWindow(window, QRectF(0, 0, 0.25, 1), &error) && !error.isEmpty(),
              "con tamano minimo, se avisa");
        check(sameRect(rect(), limited), "con tamano minimo, vuelve adonde estaba");
        g_minWidth = 0;

        goHome();
        ShowWindow(hwnd, SW_MAXIMIZE);
        check(IsZoomed(hwnd) && WindowPlacement::moveWindow(window, leftHalf, &error) && !IsZoomed(hwnd)
                  && isHalf(rect()),
              "maximizada, se restaura y se acomoda");

        // Fuera de los monitores y quieta: no se la usa como posicion de vuelta.
        SetWindowPos(hwnd, nullptr, -32000, -32000, 800, 600, SWP_NOZORDER | SWP_NOACTIVATE);
        error.clear();
        check(!WindowPlacement::moveWindow(window, leftHalf, &error) && !error.isEmpty(),
              "fuera de los monitores, se rechaza con un aviso");
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    owner.join();
    CloseHandle(ready);
    CloseHandle(g_blocked);
    std::fprintf(stdout, "window-placement: %d fallas\n", failures);
    return failures ? 1 : 0;
}
