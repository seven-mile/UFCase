// Standalone probe. Load only a matching servicing stack from the running Windows installation.
#define NOMINMAX
#include <windows.h>
#include <wrl/client.h>
#include "CsiApi.h"
#include "stack.h"
#include "mum.h"
#include <filesystem>
#include <iostream>
#include <string>
#include <array>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace
{
    void check(HRESULT hr, const char *stage)
    {
        if (FAILED(hr))
        {
            std::cerr << stage << ": HRESULT 0x" << std::hex << static_cast<unsigned>(hr)
                      << std::dec << "\n";
            throw std::runtime_error("WCP operation failed");
        }
    }

    // Opt in only for this short-lived collector. Never modify account policy.
    void enable_privileges(std::wstring_view mode)
    {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES, &token))
            check(HRESULT_FROM_WIN32(GetLastError()), "OpenProcessToken");
        struct CloseToken
        {
            HANDLE token;
            ~CloseToken() { CloseHandle(token); }
        } close{token};
        auto enable = [&](const wchar_t *name) {
            TOKEN_PRIVILEGES tp{};
            tp.PrivilegeCount = 1;
            tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
            if (!LookupPrivilegeValueW(nullptr, name, &tp.Privileges[0].Luid))
                check(HRESULT_FROM_WIN32(GetLastError()), "LookupPrivilegeValue");
            SetLastError(ERROR_SUCCESS);
            auto ok = AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
            auto error = GetLastError();
            if (!ok || error != ERROR_SUCCESS)
                check(error ? HRESULT_FROM_WIN32(error) : E_FAIL, "AdjustTokenPrivileges");
        };
        if (mode == L"backup" || mode == L"both")
            enable(L"SeBackupPrivilege");
        if (mode == L"restore" || mode == L"both")
            enable(L"SeRestorePrivilege");
    }

    template <class T> T proc(HMODULE dll, const char *name)
    {
        auto fn = GetProcAddress(dll, name);
        if (!fn)
            throw std::runtime_error(std::string("missing WCP export: ") + name);
        return reinterpret_cast<T>(fn);
    }
    struct Runtime
    {
        void *cookie = nullptr;
        PWCP_SHUTDOWN_FUNCTION shutdown;
        explicit Runtime(HMODULE dll) : shutdown(proc<PWCP_SHUTDOWN_FUNCTION>(dll, "WcpShutdown"))
        {
            check(proc<PWCP_INITIALIZE_FUNCTION>(dll, "WcpInitialize")(&cookie), "WcpInitialize");
        }
        ~Runtime()
        {
            shutdown(cookie);
        }
    };

    std::string read_manifest(ICSIStore *csi, IDefinitionIdentity *identity)
    {
        ComPtr<IUnknown> raw;
        check(csi->GetComponentManifests(0, 1, &identity, __uuidof(IStream), raw.GetAddressOf()),
              "GetComponentManifests");
        ComPtr<IStream> stream;
        check(raw.As(&stream), "IStream");
        std::string xml;
        std::array<char, 32768> buf;
        while (true)
        {
            ULONG bytes = 0;
            auto hr = stream->Read(buf.data(), static_cast<ULONG>(buf.size()), &bytes);
            check(hr, "Read");
            if (xml.size() + bytes > 32 * 1024 * 1024)
                throw std::runtime_error("oversized manifest");
            xml.append(buf.data(), bytes);
            if (hr == S_FALSE || !bytes)
                break;
        }
        if (xml.empty())
            throw std::runtime_error("empty manifest");
        return xml;
    }
    int probe(const fs::path &output)
    {
        wchar_t windows[MAX_PATH];
        auto n = GetSystemWindowsDirectoryW(windows, MAX_PATH);
        if (!n || n >= MAX_PATH)
            throw std::runtime_error("cannot locate Windows");
        auto dllPath = ufcase::detail::stack_path(windows);
        std::cerr << ufcase::detail::utf8(dllPath) << "\n";
        auto dll = LoadLibraryExW(dllPath.c_str(), nullptr,
                                  LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll)
            check(HRESULT_FROM_WIN32(GetLastError()), "LoadLibraryExW");
        Runtime runtime(dll);
        ComPtr<IMalloc> allocator;
        check(CoGetMalloc(1, &allocator), "CoGetMalloc");
        check(proc<PSET_ISOLATION_IMALLOC_FUNCTION>(dll, "SetIsolationIMalloc")(allocator.Get()),
              "SetIsolationIMalloc");
        auto get = proc<PGET_SYSTEM_STORE_FUNCTION>(dll, "GetSystemStore");
        ComPtr<IStore> store;
        ComPtr<ICSIStore> csi;
        std::cerr << "WcpInitialize and SetIsolationIMalloc succeeded\n";
        check(get(0, __uuidof(IStore), reinterpret_cast<IUnknown **>(store.GetAddressOf())),
              "GetSystemStore(IStore)");
        check(get(0, __uuidof(ICSIStore), reinterpret_cast<IUnknown **>(csi.GetAddressOf())),
              "GetSystemStore(ICSIStore)");
        ComPtr<IEnumSTORE_ASSEMBLY> it;
        check(store->EnumAssemblies(0, nullptr, __uuidof(IEnumSTORE_ASSEMBLY),
                                    reinterpret_cast<IUnknown **>(it.GetAddressOf())),
              "EnumAssemblies");
        auto next = [&]() {
            STORE_ASSEMBLY item{};
            SIZE_T count = 0;
            check(it->Next(1, &item, &count), "Next");
            ComPtr<IDefinitionIdentity> id;
            if (count)
                id.Attach(item.pIDefinitionIdentity);
            return id;
        };
        if (output.empty())
        {
            auto id = next();
            if (!id)
                throw std::runtime_error("empty store");
            auto xml = read_manifest(csi.Get(), id.Get());
            auto manifest = ufcase::detail::parse_xml(xml, ".manifest");
            std::cout << "GetComponentManifests: " << xml.size() << " bytes, " << manifest.root.name
                      << "\n";
            return 0;
        }
        auto stats = ufcase::detail::capture(output, [&](const ufcase::detail::AddDocument &add) {
            size_t index = 0;
            while (auto id = next())
            {
                add("wcp/" + std::to_string(++index) + ".manifest", [&] {
                    try
                    {
                        return ufcase::detail::parse_xml(read_manifest(csi.Get(), id.Get()),
                                                         ".manifest");
                    }
                    catch (const std::runtime_error &e)
                    {
                        throw ufcase::detail::InvalidManifest(e.what());
                    }
                });
            }
            if (!index)
                throw std::runtime_error("empty store");
        });
        std::cout << "Imported " << stats.imported << ", failed " << stats.failed << "\n";
        return stats.failed ? 2 : 0;
    }
} // namespace
int wmain(int argc, wchar_t **argv)
{
    std::wstring_view mode;
    int pos = 1;
    if (argc >= 3 && std::wstring_view(argv[1]) == L"--privileges")
    {
        mode = argv[2];
        pos += 2;
    }
    if ((pos != 1 && mode != L"backup" && mode != L"restore" && mode != L"both") ||
        (argc != pos && (argc != pos + 2 || std::wstring_view(argv[pos]) != L"--out")))
    {
        std::cerr << "ufcase_wcp [--privileges backup|restore|both] [--out NEW_DB]\n";
        return 1;
    }
    try
    {
        check(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "CoInitializeEx");
        struct Apartment
        {
            ~Apartment()
            {
                CoUninitialize();
            }
        } apartment;
        if (!mode.empty())
            enable_privileges(mode);
        return probe(argc == pos ? fs::path{} : fs::path(argv[pos + 1]));
    }
    catch (const std::exception &e)
    {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
