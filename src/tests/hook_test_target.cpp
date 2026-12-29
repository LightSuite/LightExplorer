// Controlled GUI test target for the global file-dialog hook (DEV only, never packaged).
// Opens a hidden message window so the WH_GETMESSAGE hook DLL is injected, waits briefly for
// injection, invokes the requested dialog API and writes markers to --out <file>.
// A helper thread can close a native #32770 dialog so the fail-open fallback path is testable
// without a human.

#include <cwchar>
#include <cstdio>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>

namespace {

HINSTANCE g_instance = nullptr;
HWND g_hwnd = nullptr;
std::wstring g_mode = L"com-open";
std::wstring g_out_path;
bool g_close_native = false;
volatile LONG g_closer_stop = 0;
UINT_PTR g_timer = 0;
bool g_ran = false;

void write_out(const std::wstring& text)
{
    if (g_out_path.empty())
        return;
    std::wstring data = L"\uFEFF" + text;
    HANDLE f = CreateFileW(g_out_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(f, data.data(), static_cast<DWORD>(data.size() * sizeof(wchar_t)), &written, nullptr);
    CloseHandle(f);
}

std::wstring hex_hr(HRESULT hr)
{
    wchar_t buf[32]{};
    swprintf(buf, 32, L"0x%08lX", static_cast<unsigned long>(hr));
    return buf;
}

DWORD WINAPI closer_thread(LPVOID)
{
    while (InterlockedCompareExchange(&g_closer_stop, 0, 0) == 0) {
        HWND target = nullptr;
        const DWORD pid = GetCurrentProcessId();
        EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
            DWORD wpid = 0;
            GetWindowThreadProcessId(hwnd, &wpid);
            if (wpid != GetCurrentProcessId() || !IsWindowVisible(hwnd) || hwnd == g_hwnd)
                return TRUE;
            wchar_t cls[64]{};
            GetClassNameW(hwnd, cls, 64);
            if (wcscmp(cls, L"#32770") == 0) {
                *reinterpret_cast<HWND*>(lp) = hwnd;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&target));
        (void)pid;
        if (target) {
            Sleep(350);
            PostMessageW(target, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
            Sleep(100);
            if (IsWindow(target))
                PostMessageW(target, WM_CLOSE, 0, 0);
            Sleep(250);
            InterlockedExchange(&g_closer_stop, 1);
            break;
        }
        Sleep(50);
    }
    return 0;
}

std::wstring item_path(IShellItem* item)
{
    if (!item)
        return L"";
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p)
        out = p;
    if (p)
        CoTaskMemFree(p);
    return out;
}

void run_test()
{
    const bool native_close = g_close_native;
    if (native_close) {
        InterlockedExchange(&g_closer_stop, 0);
        HANDLE thread = CreateThread(nullptr, 0, closer_thread, nullptr, 0, nullptr);
        if (thread)
            CloseHandle(thread);
    }
    std::wstring out = L"START mode=" + g_mode + L"\r\n";
    if (g_mode.rfind(L"com-", 0) == 0) {
        const bool save = g_mode == L"com-save";
        const CLSID clsid = save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
        IFileDialog* dlg = nullptr;
        const HRESULT cr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_IFileDialog,
                                            reinterpret_cast<void**>(&dlg));
        if (FAILED(cr) || !dlg) {
            out += L"RESULT create_failed hr=" + hex_hr(cr) + L"\r\n";
        } else {
            dlg->SetTitle(g_mode == L"com-folder" ? L"Hook Test Folder"
                                                 : (save ? L"Hook Test Save" : L"Hook Test Open"));
            FILEOPENDIALOGOPTIONS opts = FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST;
            if (g_mode == L"com-folder")
                opts |= FOS_PICKFOLDERS;
            if (g_mode == L"com-multi")
                opts |= FOS_ALLOWMULTISELECT;
            dlg->SetOptions(opts);
            if (g_mode == L"com-save")
                dlg->SetDefaultExtension(L"txt");
            const HRESULT sr = dlg->Show(g_hwnd);
            if (sr == S_OK) {
                if (g_mode == L"com-multi") {
                    IFileOpenDialog* open = nullptr;
                    if (SUCCEEDED(dlg->QueryInterface(IID_IFileOpenDialog, reinterpret_cast<void**>(&open))) && open) {
                        IShellItemArray* arr = nullptr;
                        if (SUCCEEDED(open->GetResults(&arr)) && arr) {
                            DWORD count = 0;
                            arr->GetCount(&count);
                            out += L"RESULT ok count=" + std::to_wstring(count) + L"\r\n";
                            for (DWORD i = 0; i < count; ++i) {
                                IShellItem* item = nullptr;
                                if (SUCCEEDED(arr->GetItemAt(i, &item)) && item) {
                                    out += L"PATH " + item_path(item) + L"\r\n";
                                    item->Release();
                                }
                            }
                            arr->Release();
                        } else {
                            out += L"RESULT error results_missing\r\n";
                        }
                        open->Release();
                    }
                } else {
                    IShellItem* item = nullptr;
                    if (SUCCEEDED(dlg->GetResult(&item)) && item) {
                        out += L"RESULT ok path=" + item_path(item) + L"\r\n";
                        item->Release();
                    } else {
                        out += L"RESULT error result_missing\r\n";
                    }
                    LPWSTR name = nullptr;
                    if (SUCCEEDED(dlg->GetFileName(&name)) && name) {
                        out += L"NAME " + std::wstring(name) + L"\r\n";
                        CoTaskMemFree(name);
                    }
                }
            } else if (sr == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
                out += L"RESULT cancel\r\n";
            } else {
                out += L"RESULT show_failed hr=" + hex_hr(sr) + L"\r\n";
            }
            dlg->Release();
        }
    } else if (g_mode == L"legacy-open" || g_mode == L"legacy-save") {
        wchar_t file_buf[1024]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = g_hwnd;
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = 1024;
        ofn.lpstrTitle = L"Hook Test Legacy";
        ofn.lpstrFilter = L"Text files (*.txt)\0*.txt\0All files (*.*)\0*.*\0\0";
        ofn.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | (g_mode == L"legacy-save" ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
        const BOOL ok = g_mode == L"legacy-save" ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
        if (ok) {
            out += L"RESULT ok path=" + std::wstring(file_buf) + L"\r\n";
        } else if (CommDlgExtendedError() == 0) {
            out += L"RESULT cancel\r\n";
        } else {
            out += L"RESULT legacy_failed err=" + std::to_wstring(CommDlgExtendedError()) + L"\r\n";
        }
    } else if (g_mode == L"legacy-invalid") {
        // Invalid lStructSize is passed straight through to the preserved original export.
        OPENFILENAMEW ofn{};
        ofn.lStructSize = 0;
        wchar_t buf[32]{};
        ofn.lpstrFile = buf;
        ofn.nMaxFile = 32;
        const BOOL ok = GetOpenFileNameW(&ofn);
        out += std::wstring(L"RESULT ") + (ok ? L"unexpected_ok" : L"original_failed") +
               L" err=" + std::to_wstring(CommDlgExtendedError()) + L"\r\n";
    }
    InterlockedExchange(&g_closer_stop, 1);
    out += L"DONE\r\n";
    write_out(out);
    DestroyWindow(g_hwnd);
    PostQuitMessage(0);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (msg == WM_TIMER && wparam == 1 && !g_ran) {
        g_ran = true;
        KillTimer(hwnd, 1);
        run_test();
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int)
{
    g_instance = instance;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    DWORD delay_ms = 1200;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg = argv[i];
            if (arg == L"--mode" && i + 1 < argc)
                g_mode = argv[++i];
            else if (arg == L"--out" && i + 1 < argc)
                g_out_path = argv[++i];
            else if (arg == L"--native-close")
                g_close_native = true;
            else if (arg == L"--delay" && i + 1 < argc)
                delay_ms = wcstoul(argv[++i], nullptr, 10);
        }
        LocalFree(argv);
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = instance;
    wc.lpszClassName = L"LightExplorerTestTargetWindow";
    RegisterClassExW(&wc);
    // Real top-level window (not visible) so the process owns a GUI message queue.
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"LightExplorerHookTestTarget", WS_OVERLAPPEDWINDOW,
                                0, 0, 200, 120, nullptr, nullptr, instance, nullptr);
    g_hwnd = hwnd;
    if (!hwnd) {
        CoUninitialize();
        return 2;
    }
    SetTimer(hwnd, 1, delay_ms, nullptr);
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}
