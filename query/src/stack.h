#pragma once
#include <filesystem>
#include <stdexcept>
#include <string>

namespace ufcase::detail
{
    inline std::filesystem::path stack_path(const std::filesystem::path &windows)
    {
        namespace fs = std::filesystem;
#if defined(_M_X64) || defined(__x86_64__)
        std::wstring arch = L"amd64";
#elif defined(_M_ARM64) || defined(__aarch64__)
        std::wstring arch = L"arm64";
#else
        std::wstring arch = L"x86";
#endif
        fs::path result;
        for (auto &version : fs::directory_iterator(windows / L"servicing/Version"))
        {
            if (!fs::exists(version.path() / (arch + L"_installed")))
                continue;
            auto prefix = arch + L"_microsoft-windows-servicingstack_31bf3856ad364e35_" +
                          version.path().filename().wstring() + L"_none_";
            for (auto &folder : fs::directory_iterator(windows / L"WinSxS"))
            {
                if (!folder.path().filename().wstring().starts_with(prefix))
                    continue;
                auto dll = folder.path() / L"wcp.dll";
                if (!fs::is_regular_file(dll))
                    continue;
                if (!result.empty())
                    throw std::runtime_error("ambiguous active servicing stack");
                result = dll;
            }
        }
        if (result.empty())
            throw std::runtime_error("active servicing stack not found");
        return result;
    }

} // namespace ufcase::detail
