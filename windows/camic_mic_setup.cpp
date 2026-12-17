// camic_mic_setup.exe: installs the Camic phone-microphone driver, like WDK's "devcon install".
// Usage: camic_mic_setup.exe [path\to\SimpleAudioSample.inf]  (default: the .inf next to this exe)
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <cstdio>
#include <string>

static const wchar_t kHwid[] = L"ROOT\\SimpleAudioSample";

static int finish(const wchar_t* step, BOOL ok, BOOL reboot) {
    if (ok) wprintf(L"Camic microphone installed.%s\n", reboot ? L" Restart Windows to finish." : L"");
    else wprintf(L"%s failed (error %lu). Run this as administrator with test signing on.\n", step, GetLastError());
    return ok ? 0 : 1;
}

static int run(int argc, wchar_t** argv) {
    wchar_t inf[MAX_PATH];
    if (argc > 1) {
        if (!GetFullPathNameW(argv[1], MAX_PATH, inf, nullptr)) return finish(L"Finding the INF", FALSE, FALSE);
    } else {
        std::wstring p(MAX_PATH, L'\0');
        p.resize(GetModuleFileNameW(nullptr, &p[0], MAX_PATH));
        p = p.substr(0, p.rfind(L'\\') + 1) + L"SimpleAudioSample.inf";
        if (p.size() >= MAX_PATH) return finish(L"Finding the INF", FALSE, FALSE);
        wcscpy_s(inf, p.c_str());
    }

    // Already installed: only update the driver, so running this twice does not add a second microphone.
    BOOL reboot = FALSE;
    if (UpdateDriverForPlugAndPlayDevicesW(nullptr, kHwid, inf, INSTALLFLAG_FORCE, &reboot)) return finish(nullptr, TRUE, reboot);
    if (GetLastError() != ERROR_NO_SUCH_DEVINST) return finish(L"Updating the driver", FALSE, FALSE);

    GUID cls;
    wchar_t clsName[64];
    if (!SetupDiGetINFClassW(inf, &cls, clsName, ARRAYSIZE(clsName), nullptr)) return finish(L"Reading the INF", FALSE, FALSE);
    HDEVINFO set = SetupDiCreateDeviceInfoList(&cls, nullptr);
    if (set == INVALID_HANDLE_VALUE) return finish(L"Creating the device", FALSE, FALSE);

    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof dev;
    const wchar_t ids[] = L"ROOT\\SimpleAudioSample\0";  // REG_MULTI_SZ: the literal adds the second terminator
    BOOL ok = SetupDiCreateDeviceInfoW(set, clsName, &cls, nullptr, nullptr, DICD_GENERATE_ID, &dev) &&
              SetupDiSetDeviceRegistryPropertyW(set, &dev, SPDRP_HARDWAREID, (const BYTE*)ids, sizeof ids) &&
              SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &dev);
    const wchar_t* step = L"Creating the device";
    if (ok) {
        step = L"Installing the driver";
        ok = UpdateDriverForPlugAndPlayDevicesW(nullptr, kHwid, inf, INSTALLFLAG_FORCE, &reboot);
        if (!ok) {
            DWORD err = GetLastError();
            SetupDiCallClassInstaller(DIF_REMOVE, set, &dev);  // don't leave a driverless device behind
            SetLastError(err);
        }
    }
    DWORD err = GetLastError();
    SetupDiDestroyDeviceInfoList(set);
    SetLastError(err);
    return finish(step, ok, reboot);
}

int wmain(int argc, wchar_t** argv) {
    int r = run(argc, argv);
    if (argc < 2) {  // started by double-click: keep the window open
        wprintf(L"Press Enter to close.");
        getwchar();
    }
    return r;
}
