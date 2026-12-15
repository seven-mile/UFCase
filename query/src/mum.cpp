#include "mum.h"
#include <expat.h>
#include <array>
#include <string_view>
#include <fstream>
#include <map>
#include <memory>
#include <exception>
#include <algorithm>

namespace ufcase::detail
{
    std::string quote(const std::string &value)
    {
        std::string result = "\"";
        for (unsigned char c : value)
        {
            if (c < 32)
            {
                constexpr char hex[] = "0123456789abcdef";
                result += "\\u00";
                result += hex[c / 16];
                result += hex[c % 16];
            }
            else
            {
                if (c == '"' || c == '\\')
                    result += '\\';
                result += static_cast<char>(c);
            }
        }
        return result + '"';
    }

    std::string normalize_path(std::string path, bool registry)
    {
        std::replace(path.begin(), path.end(), '/', '\\');
        while (!path.empty() && path.back() == '\\')
            path.pop_back();
        auto prefix = path.substr(0, path.find('\\'));
        auto lower = prefix;
        for (char &c : lower)
            if (c >= 'A' && c <= 'Z')
                c += 32;
        static const std::map<std::string, std::string> registryNames = {
            {"hkey_local_machine", "HKLM"},
            {"hkey_current_user", "HKCU"},
            {"hkey_classes_root", "HKCR"},
            {"hkey_users", "HKU"},
            {"hkey_current_config", "HKCC"}};
        static const std::map<std::string, std::string> folders = {
            {"$(runtime.windows)", "%SystemRoot%"},
            {"%windir%", "%SystemRoot%"},
            {"$(runtime.system32)", "%SystemRoot%\\System32"},
            {"$(runtime.syswow64)", "%SystemRoot%\\SysWOW64"},
            {"$(runtime.wbem)", "%SystemRoot%\\System32\\wbem"},
            {"$(runtime.fonts)", "%SystemRoot%\\Fonts"},
            {"$(runtime.programfiles)", "%ProgramFiles%"},
            {"$(runtime.commonfiles)", "%CommonProgramFiles%"},
            {"$(runtime.programdata)", "%ProgramData%"},
            {"$(runtime.userprofile)", "%UserProfile%"},
            {"$(runtime.inf)", "%SystemRoot%\\INF"},
            {"$(runtime.drivers)", "%SystemRoot%\\System32\\drivers"}};
        auto &aliases = registry ? registryNames : folders;
        if (auto i = aliases.find(lower); i != aliases.end())
            path.replace(0, prefix.size(), i->second);
        return path;
    }

    namespace
    {
        using Attributes = std::map<std::string, std::string>;
        std::string json(const Attributes &attrs)
        {
            std::string out = "{";
            for (auto &[name, value] : attrs)
            {
                if (out.size() > 1)
                    out += ',';
                out += quote(name) + ":" + quote(value);
            }
            return out + "}";
        }
        struct Frame
        {
            std::string name, attrs;
            unsigned index;
            std::map<std::string, unsigned> counts;
        };

        struct Parser
        {
            XML_Parser parser;
            Manifest result;
            std::vector<Frame> stack;
            std::exception_ptr error;
            bool package = false;
            std::string key;

            std::string locator() const
            {
                std::string out;
                for (auto &f : stack)
                    out += "/" + f.name + "[" + std::to_string(f.index) + "]";
                return out;
            }
            void resource(std::string kind, std::string name, std::string location)
            {
                auto where = locator();
                evidenceBytes += location.size() + where.size() + stack.back().attrs.size();
                if (evidenceBytes > 64 * 1024 * 1024)
                    throw InvalidManifest("manifest evidence exceeds 64 MiB");
                result.resources.push_back({kind, std::move(name), std::move(location),
                                            stack.back().attrs, std::move(where),
                                            static_cast<int>(XML_GetCurrentLineNumber(parser))});
            }
            size_t evidenceBytes = 0;

            void start(std::string_view element, const char **pairs)
            {
                if (stack.size() >= 128)
                    throw InvalidManifest("element nesting exceeds 128");
                std::string tag = "#";
                for (std::string_view ns :
                     {"urn:schemas-microsoft-com:asm.v3|", "urn:schemas-microsoft-com:asm.v1|",
                      "urn:schemas-microsoft-com:asm.v2|"})
                {
                    if (element.starts_with(ns))
                    {
                        tag = element.substr(ns.size());
                        break;
                    }
                }
                if (stack.empty() && tag != "assembly")
                    throw InvalidManifest("expected assembly namespace");
                Attributes attrs;
                for (; *pairs; pairs += 2)
                    attrs.emplace(pairs[0], pairs[1]);
                unsigned index = stack.empty() ? 1 : ++stack.back().counts[tag];
                stack.push_back({tag, json(attrs), index, {}});
                std::string path;
                for (auto &f : stack)
                    path += "/" + f.name;
                if (path == "/assembly/package")
                    package = true;
                if (path == "/assembly/file")
                {
                    auto name = attrs["name"];
                    if (name.empty())
                        throw InvalidManifest("file missing name");
                    auto folder = normalize_path(attrs["destinationPath"], false);
                    std::replace(name.begin(), name.end(), '/', '\\');
                    auto leaf = name.substr(name.find_last_of('\\') + 1);
                    resource("file", leaf, folder.empty() ? name : folder + "\\" + name);
                }
                else if (path == "/assembly/registryKeys/registryKey")
                {
                    key = normalize_path(attrs["keyName"], true);
                    if (key.empty())
                        throw InvalidManifest("missing registry keyName");
                    resource("key", "", key);
                }
                else if (path == "/assembly/registryKeys/registryKey/registryValue")
                {
                    resource("value", attrs["name"], key);
                }
                if (tag != "assemblyIdentity" && tag != "capabilityIdentity")
                    return;
                if (std::any_of(stack.begin(), stack.end(), [](auto &f) { return f.name == "#"; }))
                    return;
                if (attrs["name"].empty())
                    throw InvalidManifest("identity missing name");
                Identity target{"package", attrs["name"], stack.back().attrs};
                std::string relation;
                if (path == "/assembly/assemblyIdentity")
                {
                    if (!result.root.name.empty())
                        throw InvalidManifest("duplicate root identity");
                    result.root = target;
                    return;
                }
                if (path == "/assembly/dependency/dependentAssembly/assemblyIdentity")
                    relation = "dependency";
                else if (path == "/assembly/file/dependencies/dependentAssembly/assemblyIdentity")
                    relation = "file_dependency";
                else if (path == "/assembly/migration/supportedComponents/supportedComponent/"
                                 "assemblyIdentity")
                    relation = "migration";
                else if (path == "/assembly/package/update/component/assemblyIdentity")
                    relation = "component";
                else if (path == "/assembly/package/update/driver/assemblyIdentity")
                    relation = "driver";
                else if (path == "/assembly/package/update/package/assemblyIdentity")
                    relation = "package";
                else if (path ==
                         "/assembly/package/update/applicable/updateComponent/assemblyIdentity")
                    relation = "applicable";
                else if (path ==
                         "/assembly/package/declareCapability/capability/capabilityIdentity")
                    relation = "declares_capability";
                else if (path == "/assembly/package/update/capability/capabilityIdentity")
                    relation = "updates_capability";
                else if (path.starts_with("/assembly/package/parent/") &&
                         tag == "assemblyIdentity" &&
                         std::all_of(stack.begin() + 2, stack.end() - 1,
                                     [](auto &f) { return f.name == "parent"; }))
                    relation = "parent";
                else
                    throw InvalidManifest("unsupported identity path " + path);
                if (tag == "capabilityIdentity")
                    target.kind = "capability";
                else if (relation != "package" && relation != "parent")
                    target.kind = "assembly";

                // Preserve every occurrence and the containing update/parent conditions.
                auto where = locator();
                std::string context = "[";
                for (auto &f : stack)
                {
                    if (&f != &stack.back() && f.attrs != "{}")
                    {
                        if (context.size() > 1)
                            context += ',';
                        context += "{\"element\":" + quote(f.name) + ",\"attrs\":" + f.attrs + "}";
                    }
                }
                context += ']';
                evidenceBytes += context.size() + where.size();
                if (evidenceBytes > 64 * 1024 * 1024)
                    throw InvalidManifest("manifest evidence exceeds 64 MiB");
                result.declarations.push_back({std::move(target), relation, std::move(where),
                                               std::move(context),
                                               static_cast<int>(XML_GetCurrentLineNumber(parser))});
            }
        };
    } // namespace

    Manifest parse_manifest(const std::filesystem::path &path, const std::string &dictionary)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            throw InvalidManifest("cannot open file");
        std::string bytes;
        std::array<char, 32768> buf;
        while (in)
        {
            in.read(buf.data(), buf.size());
            bytes.append(buf.data(), in.gcount());
            if (bytes.size() > max_manifest_bytes)
                throw InvalidManifest("manifest exceeds 32 MiB");
        }
        if (in.bad() || !in.eof())
            throw InvalidManifest("read failed");
        if (bytes.starts_with("DCM"))
            bytes = decode_dcm(bytes, dictionary);
        return parse_xml(bytes, utf8(path.extension()));
    }
    Manifest parse_xml(const std::string &bytes, std::string ext)
    {
        std::unique_ptr<XML_ParserStruct, decltype(&XML_ParserFree)> xml(
            XML_ParserCreateNS(nullptr, '|'), XML_ParserFree);
        if (!xml)
            throw std::bad_alloc();
        Parser state{xml.get(), {}, {}, {}};
        XML_SetUserData(xml.get(), &state);
        XML_SetStartDoctypeDeclHandler(
            xml.get(), [](void *data, const char *, const char *, const char *, int) {
                XML_StopParser(static_cast<Parser *>(data)->parser, XML_FALSE);
            });
        XML_SetElementHandler(
            xml.get(),
            [](void *data, const char *tag, const char **attrs) {
                auto &p = *static_cast<Parser *>(data);
                try
                {
                    p.start(tag, attrs);
                }
                catch (...)
                {
                    p.error = std::current_exception();
                    XML_StopParser(p.parser, XML_FALSE);
                }
            },
            [](void *data, const char *) {
                auto &p = *static_cast<Parser *>(data);
                if (!p.error)
                    p.stack.pop_back();
            });
        if (XML_Parse(xml.get(), bytes.data(), static_cast<int>(bytes.size()), XML_TRUE) ==
            XML_STATUS_ERROR)
        {
            if (state.error)
                std::rethrow_exception(state.error);
            auto code = XML_GetErrorCode(xml.get());
            throw InvalidManifest(
                "line " + std::to_string(XML_GetCurrentLineNumber(xml.get())) + ": " +
                (code == XML_ERROR_ABORTED ? "DOCTYPE forbidden" : XML_ErrorString(code)));
        }
        for (char &c : ext)
            if (c >= 'A' && c <= 'Z')
                c += 32;
        if (state.result.root.name.empty() || (ext == ".mum" && !state.package))
            throw InvalidManifest("missing package or root identity");
        if (!state.package)
            state.result.root.kind = "assembly";
        return std::move(state.result);
    }
} // namespace ufcase::detail
