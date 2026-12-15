#pragma once
#include <filesystem>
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
    struct Manifest
    {
        Identity package;
        std::vector<Declaration> declarations;
    };
    struct InvalidManifest : std::runtime_error
    {
        using std::runtime_error::runtime_error;
    };
    Manifest parse_mum(const std::filesystem::path &path);
    std::string quote(const std::string &value);
    inline std::string utf8(const std::filesystem::path &path)
    {
        auto s = path.generic_u8string();
        return {reinterpret_cast<const char *>(s.data()), s.size()};
    }
} // namespace ufcase::detail
