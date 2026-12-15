#pragma once
#include <filesystem>
#include <functional>
#include <ufcase/query.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace ufcase::detail
{
    struct Identity
    {
        std::string kind, name, attributes;
    };
    struct Declaration
    {
        Identity target;
        std::string relation, locator, context;
        int line;
    };
    struct Resource
    {
        std::string kind, name, location, attributes, locator;
        int line;
    };
    struct Manifest
    {
        Identity root;
        std::vector<Resource> resources;
        std::vector<Declaration> declarations;
    };
    struct InvalidManifest : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };
    constexpr size_t max_manifest_bytes = 32 * 1024 * 1024;
    std::string load_dictionary(const std::filesystem::path &dll);
    std::string decode_dcm(const std::string &data, const std::string &dictionary);
    Manifest parse_xml(const std::string &bytes, std::string extension);
    using Loader = std::function<Manifest()>;
    using AddDocument = std::function<void(const std::string &, const Loader &)>;
    Summary capture(const std::filesystem::path &output,
                    const std::function<void(const AddDocument &)> &enumerate);
    Manifest parse_manifest(const std::filesystem::path &path, const std::string &dictionary);
    std::string normalize_path(std::string path, bool registry);
    std::string quote(const std::string &value);
    inline std::string utf8(const std::filesystem::path &path)
    {
        auto s = path.generic_u8string();
        return {reinterpret_cast<const char *>(s.data()), s.size()};
    }
} // namespace ufcase::detail
