#include "mum.h"
#ifdef UFCASE_DCM
#define NOMINMAX
#include <windows.h>
#include <msdelta.h>
#include <memory>
#endif

namespace ufcase::detail
{
    std::string load_dictionary(const std::filesystem::path &dll)
    {
#ifdef UFCASE_DCM
        // Data only. Never execute code from a supplied image.
        std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> module(
            LoadLibraryExW(std::filesystem::absolute(dll).c_str(), nullptr,
                           LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE | LOAD_LIBRARY_AS_IMAGE_RESOURCE),
            FreeLibrary);
        if (!module)
            throw std::runtime_error("cannot map WCP dictionary file");
        auto resource = FindResourceW(module.get(), MAKEINTRESOURCEW(1), MAKEINTRESOURCEW(614));
        if (!resource)
            throw std::runtime_error("missing WCP dictionary resource (614,1)");
        auto size = SizeofResource(module.get(), resource);
        auto bytes = LockResource(LoadResource(module.get(), resource));
        if (!bytes || !size)
            throw std::runtime_error("empty WCP dictionary");
        return {static_cast<const char *>(bytes), size};
#else
        throw std::runtime_error("DCM decoding requires a Windows SDK build");
#endif
    }

    std::string decode_dcm(const std::string &data, const std::string &dictionary)
    {
#ifdef UFCASE_DCM
        if (dictionary.empty())
            throw InvalidManifest("DCM input needs --dictionary PATH_TO_WCP_DLL");
        if (data.size() <= 4 || !data.starts_with("DCM\1"))
            throw InvalidManifest("unsupported DCM header");
        DELTA_INPUT delta{data.data() + 4, data.size() - 4, FALSE};
        DELTA_INPUT source{dictionary.data(), dictionary.size(), FALSE};
        DELTA_HEADER_INFO info{};
        if (!GetDeltaInfoB(delta, &info))
            throw InvalidManifest("invalid delta header");
        if (info.TargetSize > max_manifest_bytes || !info.TargetSize)
            throw InvalidManifest("invalid decoded size");
        std::string xml(info.TargetSize, '\0');
        if (!ApplyDeltaProvidedB(DELTA_FLAG_NONE, source, delta, xml.data(), xml.size()))
            throw InvalidManifest("delta decode error " + std::to_string(GetLastError()));
        return xml;
#else
        throw InvalidManifest("DCM decoding requires a Windows SDK build");
#endif
    }
} // namespace ufcase::detail
