#include "ShellSupport.h"

#include <shellapi.h>
#include <strsafe.h>
#include <array>
#include <atomic>
#include <memory>
#include <new>

namespace {
HMODULE module = nullptr;
std::atomic<long> activeObjects{ 0 };
std::atomic<long> serverLocks{ 0 };
constexpr CLSID ClassId{ 0xc52b9871, 0xe5e9, 0x41fd, { 0xb8, 0x4d, 0xc5, 0xac, 0xad, 0xbe, 0xc7, 0xae } };

struct BitmapCloser { void operator()(HBITMAP value) const noexcept { if (value) DeleteObject(value); } };
using Bitmap = std::unique_ptr<std::remove_pointer_t<HBITMAP>, BitmapCloser>;
struct MenuCloser { void operator()(HMENU value) const noexcept { if (value) DestroyMenu(value); } };
using Menu = std::unique_ptr<std::remove_pointer_t<HMENU>, MenuCloser>;
struct Medium {
    STGMEDIUM value{};
    ~Medium() { if (value.tymed != TYMED_NULL) ReleaseStgMedium(&value); }
};

enum class Action { Run, ManageApp, ManageAll, RunProfile };
struct Command {
    std::wstring text;
    Action action;
    std::wstring guid;
    bool mainMenu = false;
    HBITMAP bitmap = nullptr;
};

HRESULT LastErrorResult() noexcept {
    const auto error = GetLastError();
    return HRESULT_FROM_WIN32(error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error);
}

bool InsertSeparator(HMENU menu, UINT position) noexcept {
    MENUITEMINFOW item{ sizeof(item) };
    item.fMask = MIIM_FTYPE;
    item.fType = MFT_SEPARATOR;
    return InsertMenuItemW(menu, position, TRUE, &item) != FALSE;
}

bool InsertCommand(HMENU menu, UINT position, UINT id, const Command& command) noexcept {
    MENUITEMINFOW item{ sizeof(item) };
    item.fMask = MIIM_STRING | MIIM_ID | MIIM_STATE | MIIM_FTYPE | MIIM_BITMAP;
    item.fType = MFT_STRING;
    item.fState = MFS_ENABLED;
    item.wID = id;
    item.dwTypeData = const_cast<PWSTR>(command.text.c_str());
    item.hbmpItem = command.bitmap;
    return InsertMenuItemW(menu, position, TRUE, &item) != FALSE;
}

class ContextMenu final : public IShellExtInit, public IContextMenu {
    std::atomic<ULONG> references_{ 1 };
    std::wstring selected_;
    std::vector<Command> commands_;
    std::array<Bitmap, 4> bitmaps_;
    UINT bitmapDpi_ = 0;

    void LoadBitmaps() noexcept {
        const auto window = GetForegroundWindow();
        const auto dpi = window ? GetDpiForWindow(window) : GetDpiForSystem();
        if (bitmapDpi_ == dpi) return;
        for (UINT i = 0; i < bitmaps_.size(); ++i) bitmaps_[i].reset(le::shell::LoadMenuBitmap(module, 101 + i, dpi));
        bitmapDpi_ = dpi;
    }

    HRESULT PopulateMenu(HMENU parent, UINT position, UINT first, UINT last) {
        auto profiles = le::shell::ReadProfiles();
        const auto labels = le::shell::ReadLabels(le::shell::InstallRoot(module));
        const auto count = le::shell::CommandCapacity(first, last, 3 + profiles.size());
        if (count == 0) return S_OK;
        LoadBitmaps();
        std::vector<Command> commands;
        commands.reserve(count);
        commands.push_back({ labels.runDefault, Action::Run, {}, false, bitmaps_[3].get() });
        if (count > 1) commands.push_back({ labels.manageApp, Action::ManageApp, {}, false, bitmaps_[1].get() });
        if (count > 2) commands.push_back({ labels.manageAll, Action::ManageAll, {}, false, bitmaps_[2].get() });
        for (size_t i = 0; i < profiles.size() && commands.size() < count; ++i) {
            commands.push_back({ std::move(profiles[i].name), Action::RunProfile, std::move(profiles[i].guid), profiles[i].mainMenu, bitmaps_[0].get() });
        }

        Menu submenu(CreatePopupMenu());
        if (!submenu) return LastErrorResult();
        UINT subPosition = 0;
        for (UINT i = 3; i < commands.size(); ++i) {
            if (!commands[i].mainMenu && !InsertCommand(submenu.get(), subPosition++, first + i, commands[i])) return LastErrorResult();
        }
        if (subPosition && !InsertSeparator(submenu.get(), subPosition++)) return LastErrorResult();
        if (!InsertCommand(submenu.get(), subPosition++, first, commands[0])) return LastErrorResult();
        if (count > 1 && !InsertSeparator(submenu.get(), subPosition++)) return LastErrorResult();
        for (UINT i = 1; i < commands.size() && i < 3; ++i) {
            if (!InsertCommand(submenu.get(), subPosition++, first + i, commands[i])) return LastErrorResult();
        }

        // Build the popup before attaching it. Roll back every parent insertion on failure.
        UINT inserted = 0;
        auto rollback = [&]() noexcept { while (inserted) { RemoveMenu(parent, position, MF_BYPOSITION); --inserted; } };
        if (!InsertSeparator(parent, position)) return LastErrorResult();
        ++inserted;
        for (UINT i = 3; i < commands.size(); ++i) {
            if (commands[i].mainMenu) {
                if (!InsertCommand(parent, position + inserted, first + i, commands[i])) { const auto hr = LastErrorResult(); rollback(); return hr; }
                ++inserted;
            }
        }
        MENUITEMINFOW item{ sizeof(item) };
        item.fMask = MIIM_STRING | MIIM_SUBMENU | MIIM_STATE | MIIM_FTYPE | MIIM_BITMAP;
        item.fType = MFT_STRING;
        item.fState = MFS_ENABLED;
        item.dwTypeData = const_cast<PWSTR>(labels.submenu.c_str());
        item.hSubMenu = submenu.get();
        item.hbmpItem = bitmaps_[3].get();
        if (!InsertMenuItemW(parent, position + inserted, TRUE, &item)) { const auto hr = LastErrorResult(); rollback(); return hr; }
        submenu.release(); // The host owns the attached popup and destroys it with its menu.
        commands_ = std::move(commands);
        return MAKE_HRESULT(SEVERITY_SUCCESS, 0, count);
    }

public:
    ContextMenu() { ++activeObjects; }
    ~ContextMenu() { --activeObjects; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid == IID_IUnknown || iid == IID_IShellExtInit) *result = static_cast<IShellExtInit*>(this);
        else if (iid == IID_IContextMenu) *result = static_cast<IContextMenu*>(this);
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto count = --references_;
        if (count == 0) delete this;
        return count;
    }

    HRESULT STDMETHODCALLTYPE Initialize(PCIDLIST_ABSOLUTE, IDataObject* data, HKEY) override {
        try {
            selected_.clear();
            commands_.clear();
            if (!data) return E_INVALIDARG;
            FORMATETC format{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            Medium medium;
            auto hr = data->GetData(&format, &medium.value);
            if (FAILED(hr)) return hr;
            if (medium.value.tymed != TYMED_HGLOBAL || !medium.value.hGlobal) return E_INVALIDARG;
            const auto drop = static_cast<HDROP>(medium.value.hGlobal);
            if (DragQueryFileW(drop, 0xffffffff, nullptr, 0) != 1) return E_INVALIDARG;
            const auto size = DragQueryFileW(drop, 0, nullptr, 0);
            if (size == 0 || size > 32767) return E_INVALIDARG;
            std::wstring path(static_cast<size_t>(size) + 1, L'\0');
            if (DragQueryFileW(drop, 0, path.data(), size + 1) != size) return E_FAIL;
            path.resize(size);
            if (!le::shell::IsEligible(path)) return E_FAIL;
            selected_ = std::move(path);
            return S_OK;
        } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
        catch (...) { return E_FAIL; }
    }

    HRESULT STDMETHODCALLTYPE QueryContextMenu(HMENU parent, UINT position, UINT first, UINT last, UINT flags) override {
        try {
            commands_.clear();
            if (flags & CMF_DEFAULTONLY || selected_.empty()) return S_OK;
            if (!IsMenu(parent) || position > static_cast<UINT>(GetMenuItemCount(parent))) return E_INVALIDARG;
            return PopulateMenu(parent, position, first, last);
        } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
        catch (...) { return E_FAIL; }
    }

    HRESULT STDMETHODCALLTYPE InvokeCommand(LPCMINVOKECOMMANDINFO info) override {
        try {
            if (!info || info->cbSize < sizeof(CMINVOKECOMMANDINFO) || selected_.empty()) return E_INVALIDARG;
            ULONG_PTR verb = reinterpret_cast<ULONG_PTR>(info->lpVerb);
            if (info->cbSize >= sizeof(CMINVOKECOMMANDINFOEX) && (info->fMask & CMIC_MASK_UNICODE)) verb = reinterpret_cast<ULONG_PTR>(reinterpret_cast<const CMINVOKECOMMANDINFOEX*>(info)->lpVerbW);
            // Do not dereference a string verb or truncate a 64-bit pointer to a command ID.
            if (verb > 0xffff || verb >= commands_.size()) return E_INVALIDARG;
            const auto& command = commands_[verb];
            const auto root = le::shell::InstallRoot(module);
            if (root.empty()) return E_FAIL;
            const auto launcher = root + L"\\LEProc.exe";
            std::wstring arguments;
            switch (command.action) {
            case Action::Run: arguments = L"-run " + le::shell::QuoteArgument(selected_); break;
            case Action::ManageApp: arguments = L"-manage " + le::shell::QuoteArgument(selected_); break;
            case Action::ManageAll: arguments = L"-global"; break;
            case Action::RunProfile: arguments = L"-runas " + le::shell::QuoteArgument(command.guid) + L" " + le::shell::QuoteArgument(selected_); break;
            }
            auto line = le::shell::QuoteArgument(launcher) + L" " + arguments;
            if (line.size() >= 32767) return HRESULT_FROM_WIN32(ERROR_FILENAME_EXCED_RANGE);
            STARTUPINFOW startup{ sizeof(startup) };
            startup.dwFlags = STARTF_USESHOWWINDOW;
            startup.wShowWindow = static_cast<WORD>(info->nShow);
            PROCESS_INFORMATION process{};
            if (!CreateProcessW(launcher.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, root.c_str(), &startup, &process)) return LastErrorResult();
            CloseHandle(process.hThread);
            CloseHandle(process.hProcess);
            return S_OK;
        } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
        catch (...) { return E_FAIL; }
    }

    HRESULT STDMETHODCALLTYPE GetCommandString(UINT_PTR command, UINT flags, UINT*, LPSTR buffer, UINT length) override {
        try {
            if (command >= commands_.size()) return E_INVALIDARG;
            if (flags == GCS_VALIDATEA || flags == GCS_VALIDATEW) return S_OK;
            if (!buffer || length == 0) return E_POINTER;
            if (flags == GCS_HELPTEXTW) return StringCchCopyW(reinterpret_cast<LPWSTR>(buffer), length, commands_[command].text.c_str());
            if (flags == GCS_HELPTEXTA) {
                if (length > static_cast<UINT>(INT_MAX)) return E_INVALIDARG;
                if (WideCharToMultiByte(CP_ACP, 0, commands_[command].text.c_str(), -1, buffer, static_cast<int>(length), nullptr, nullptr)) return S_OK;
                buffer[0] = '\0';
                return LastErrorResult();
            }
            return E_NOTIMPL;
        } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
        catch (...) { return E_FAIL; }
    }
};

class ClassFactory final : public IClassFactory {
    std::atomic<ULONG> references_{ 1 };
public:
    ClassFactory() { ++activeObjects; }
    ~ClassFactory() { --activeObjects; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (iid != IID_IUnknown && iid != IID_IClassFactory) return E_NOINTERFACE;
        *result = static_cast<IClassFactory*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++references_; }
    ULONG STDMETHODCALLTYPE Release() override { const auto count = --references_; if (!count) delete this; return count; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID iid, void** result) override {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        try {
            auto instance = new (std::nothrow) ContextMenu;
            if (!instance) return E_OUTOFMEMORY;
            const auto hr = instance->QueryInterface(iid, result);
            instance->Release();
            return hr;
        } catch (const std::bad_alloc&) { return E_OUTOFMEMORY; }
        catch (...) { return E_FAIL; }
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) ++serverLocks;
        else { auto count = serverLocks.load(); while (count > 0 && !serverLocks.compare_exchange_weak(count, count - 1)) {} }
        return S_OK;
    }
};
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) module = instance;
    return TRUE;
}

extern "C" HRESULT __stdcall DllGetClassObject(REFCLSID clsid, REFIID iid, void** result) {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (clsid != ClassId) return CLASS_E_CLASSNOTAVAILABLE;
    auto factory = new (std::nothrow) ClassFactory;
    if (!factory) return E_OUTOFMEMORY;
    const auto hr = factory->QueryInterface(iid, result);
    factory->Release();
    return hr;
}

extern "C" HRESULT __stdcall DllCanUnloadNow() { return activeObjects == 0 && serverLocks == 0 ? S_OK : S_FALSE; }
