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
            size_t evidenceBytes = 0;

            void start(std::string_view element, const char **pairs)
            {
                if (stack.size() >= 128)
                    throw InvalidManifest("element nesting exceeds 128");
                constexpr std::string_view prefix = "urn:schemas-microsoft-com:asm.v3|";
                std::string tag =
                    element.starts_with(prefix) ? std::string(element.substr(prefix.size())) : "#";
                if (stack.empty() && tag != "assembly")
                    throw InvalidManifest("expected asm.v3 assembly");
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
                    if (!result.package.name.empty())
                        throw InvalidManifest("duplicate package identity");
                    result.package = target;
                    return;
                }
                if (path == "/assembly/package/update/component/assemblyIdentity")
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
                std::string locator, context = "[";
                for (auto &f : stack)
                {
                    locator += "/" + f.name + "[" + std::to_string(f.index) + "]";
                    if (&f != &stack.back() && f.attrs != "{}")
                    {
                        if (context.size() > 1)
                            context += ',';
                        context += "{\"element\":" + quote(f.name) + ",\"attrs\":" + f.attrs + "}";
                    }
                }
                context += ']';
                evidenceBytes += context.size() + locator.size();
                if (evidenceBytes > 64 * 1024 * 1024)
                    throw InvalidManifest("manifest evidence exceeds 64 MiB");
                result.declarations.push_back({std::move(target), relation, std::move(locator),
                                               std::move(context),
                                               static_cast<int>(XML_GetCurrentLineNumber(parser))});
            }
        };
    } // namespace

    Manifest parse_mum(const std::filesystem::path &path)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            throw InvalidManifest("cannot open file");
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
        std::array<char, 32768> buf;
        size_t size = 0;
        do
        {
            in.read(buf.data(), buf.size());
            if (in.bad() || (in.fail() && !in.eof()))
                throw InvalidManifest("read failed");
            size += in.gcount();
            if (size > 32 * 1024 * 1024)
                throw InvalidManifest("manifest exceeds 32 MiB");
            if (XML_Parse(xml.get(), buf.data(), static_cast<int>(in.gcount()), in.eof()) ==
                XML_STATUS_ERROR)
            {
                if (state.error)
                    std::rethrow_exception(state.error);
                auto code = XML_GetErrorCode(xml.get());
                throw InvalidManifest(
                    "line " + std::to_string(XML_GetCurrentLineNumber(xml.get())) + ": " +
                    (code == XML_ERROR_ABORTED ? "DOCTYPE forbidden" : XML_ErrorString(code)));
            }
        } while (!in.eof());
        if (!state.package || state.result.package.name.empty())
            throw InvalidManifest("missing package or root identity");
        return std::move(state.result);
    }
} // namespace ufcase::detail
