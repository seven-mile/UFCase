#include <ufcase/query.h>
#include "mum.h"
#include <algorithm>
#include <charconv>
#include <iostream>
#include <sstream>
#include <map>

namespace
{
    using namespace ufcase;
    using detail::quote;
    constexpr auto usage = R"(ufcase import INPUT --out DB [--xml] [--dictionary WCP_DLL] [--json]
ufcase import-image WINDOWS --out DB [--dictionary WCP_DLL] [--json]
ufcase --snapshot DB file NAME_OR_PATH [--json]
ufcase --snapshot DB reg KEY [--value NAME|--default] [--json]
ufcase --snapshot DB resources ID [--json]
ufcase --snapshot DB stats|issues [--json]
ufcase --snapshot DB list [--kind KIND] [--after ID] [--limit N] [--json]
ufcase --snapshot DB find NAME [--kind package|assembly|capability] [--json]
ufcase --snapshot DB show ID [--json]
ufcase --snapshot DB refs ID [--in|--out] [--depth 1..64] [--json]
INPUT is a .mum, .manifest, .xml or directory. IDs are local to one snapshot.
Exit codes: 0 success, 1 error, 2 partial import (see issues).
)";
    Id number(const std::string &input)
    {
        Id value{};
        auto end = input.data() + input.size();
        auto [ptr, ec] = std::from_chars(input.data(), end, value);
        if (ec != std::errc{} || ptr != end || value < 1)
            throw std::invalid_argument("expected a positive integer");
        return value;
    }

    std::string entity(const Entity &e, bool json)
    {
        if (!json)
            return std::to_string(e.id) + " " + e.kind + " " + e.identity +
                   (e.defined ? " [root]" : "");
        return "{\"id\":" + std::to_string(e.id) + ",\"kind\":" + quote(e.kind) +
               ",\"name\":" + quote(e.name) + ",\"identity\":" + e.identity +
               ",\"defined\":" + (e.defined ? "true" : "false") + "}";
    }
    int run(std::vector<std::string> args)
    {
        if (args.empty() || args[0] == "--help")
        {
            std::cout << usage;
            return args.empty() ? 1 : 0;
        }
        bool json = !args.empty() && args.back() == "--json";
        if (json)
            args.pop_back();
        auto path = [](const std::string &s) {
            return std::filesystem::path(std::u8string(s.begin(), s.end()));
        };
        auto stats = [&](Summary s) {
            if (json)
                std::cout << "{\"schema_version\":1,\"imported\":" << s.imported
                          << ",\"failed\":" << s.failed << ",\"entities\":" << s.entities
                          << ",\"references\":" << s.references << ",\"files\":" << s.files
                          << ",\"keys\":" << s.keys << ",\"values\":" << s.values << "}\n";
            else
                std::cout << "Imported " << s.imported << ", failed " << s.failed << ", entities "
                          << s.entities << ", references " << s.references << ", files " << s.files
                          << ", keys " << s.keys << ", values " << s.values << "\n";
        };
        if (args.size() >= 4 && (args[0] == "import" || args[0] == "import-image") &&
            args[2] == "--out")
        {
            ImportOptions options;
            options.image = args[0] == "import-image";
            for (size_t i = 4; i < args.size(); ++i)
            {
                if (args[i] == "--xml" && !options.image)
                    options.include_xml = true;
                else if (args[i] == "--dictionary" && i + 1 < args.size())
                    options.dictionary = path(args[++i]);
                else
                    throw std::invalid_argument(usage);
            }
            auto summary = import_manifests(path(args[1]), path(args[3]), options);
            stats(summary);
            if (summary.failed)
                std::cerr << "Incomplete snapshot. Inspect it with the issues command.\n";
            return summary.failed ? 2 : 0;
        }
        if (args.size() < 3 || args[0] != "--snapshot")
            throw std::invalid_argument(usage);
        Snapshot db(path(args[1]));
        const auto &cmd = args[2];
        auto summary = db.summary();
        if (cmd == "stats" && args.size() == 3)
        {
            stats(summary);
            return 0;
        }
        if (summary.failed)
            std::cerr << "Warning: " << summary.failed
                      << " rejected files. Results may be incomplete.\n";
        std::ostringstream out;
        if (json)
            out << "{\"schema_version\":1,\"failed\":" << summary.failed << ",\"rows\":[";
        size_t count = 0;
        auto row = [&](const std::string &value) {
            if (count++ && json)
                out << ',';
            out << value;
            if (!json)
                out << '\n';
        };
        if ((cmd == "file" || cmd == "resources" || cmd == "reg") && args.size() >= 4)
        {
            std::vector<ResourceHit> hits;
            if (cmd == "reg" && args.size() == 6 && args[4] == "--value")
                hits = db.registry(args[3], &args[5]);
            else if (cmd == "reg" && args.size() == 5 && args[4] == "--default")
            {
                const std::string empty;
                hits = db.registry(args[3], &empty);
            }
            else if (args.size() != 4)
                throw std::invalid_argument(usage);
            else if (cmd == "reg")
                hits = db.registry(args[3]);
            else if (cmd == "file")
                hits = db.files(args[3]);
            else
                hits = db.resources(number(args[3]));
            std::map<Id, Entity> owners;
            for (auto &r : hits)
            {
                if (!owners.contains(r.owner))
                    owners.emplace(r.owner, db.get(r.owner));
                auto &owner = owners.at(r.owner);
                if (json)
                    row("{\"owner\":" + std::to_string(r.owner) +
                        ",\"identity\":" + owner.identity + ",\"kind\":" + quote(r.kind) +
                        ",\"name\":" + quote(r.name) + ",\"location\":" + quote(r.location) +
                        ",\"attributes\":" + r.attributes + ",\"path\":" + quote(r.path) +
                        ",\"locator\":" + quote(r.locator) + ",\"line\":" + std::to_string(r.line) +
                        "}");
                else
                    row(std::to_string(r.owner) + " " + owner.name + " " + r.kind + " " +
                        r.location + (r.kind == "value" ? " " + r.attributes : "") + "  " + r.path +
                        ":" + std::to_string(r.line));
            }
        }
        else if (cmd == "issues" && args.size() == 3)
        {
            for (auto &i : db.issues())
                row(json ? "{\"path\":" + quote(i.path) + ",\"error\":" + quote(i.message) + "}"
                         : i.path + ": " + i.message);
        }
        else if (cmd == "list" || (cmd == "find" && args.size() >= 4))
        {
            std::string kind;
            Id after = 0, limit = 100;
            for (size_t i = cmd == "find" ? 4 : 3; i < args.size(); i += 2)
            {
                if (i + 1 == args.size())
                    throw std::invalid_argument(usage);
                if (args[i] == "--kind")
                {
                    kind = args[i + 1];
                    if (kind != "package" && kind != "assembly" && kind != "capability")
                        throw std::invalid_argument("unknown kind");
                }
                else if (cmd == "list" && args[i] == "--after")
                    after = number(args[i + 1]);
                else if (cmd == "list" && args[i] == "--limit")
                    limit = number(args[i + 1]);
                else
                    throw std::invalid_argument(usage);
            }
            if (limit > 1000)
                throw std::invalid_argument("limit must be 1..1000");
            auto items = cmd == "find" ? db.find(args[3], kind)
                                       : db.list(kind, after, static_cast<unsigned>(limit));
            for (auto &e : items)
                row(entity(e, json));
        }
        else if (cmd == "show" && args.size() == 4)
            row(entity(db.get(number(args[3])), json));
        else if (cmd == "refs" && args.size() >= 4)
        {
            auto direction = Direction::outgoing;
            bool haveDirection = false, haveDepth = false;
            Id depth = 1;
            for (size_t i = 4; i < args.size(); ++i)
            {
                if (!haveDirection && (args[i] == "--in" || args[i] == "--out"))
                {
                    direction = args[i] == "--in" ? Direction::incoming : Direction::outgoing;
                    haveDirection = true;
                }
                else if (!haveDepth && args[i] == "--depth" && i + 1 < args.size())
                {
                    depth = number(args[++i]);
                    if (depth > 64)
                        throw std::invalid_argument("depth must be 1..64");
                    haveDepth = true;
                }
                else
                    throw std::invalid_argument(usage);
            }
            std::map<Id, Entity> cache;
            auto label = [&](Id id) {
                if (!cache.contains(id))
                    cache.emplace(id, db.get(id));
                auto &e = cache.at(id);
                return std::to_string(id) + " " + e.name;
            };
            for (auto &r : db.refs(number(args[3]), direction, static_cast<unsigned>(depth)))
            {
                if (json)
                    row("{\"id\":" + std::to_string(r.id) + ",\"source\":" +
                        std::to_string(r.source) + ",\"target\":" + std::to_string(r.target) +
                        ",\"relation\":" + quote(r.relation) +
                        ",\"depth\":" + std::to_string(r.depth) + ",\"path\":" + quote(r.path) +
                        ",\"line\":" + std::to_string(r.line) + ",\"locator\":" + quote(r.locator) +
                        ",\"context\":" + r.context + "}");
                else
                    row(label(r.source) + " --" + r.relation + "--> " + label(r.target) + "  " +
                        r.path + ":" + std::to_string(r.line));
            }
        }
        else
            throw std::invalid_argument(usage);
        if (json)
            out << "]}\n";
        std::cout << out.str();
        return 0;
    }
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
#else
int main(int argc, char **argv)
#endif
{
    try
    {
        std::vector<std::string> args;
        for (int i = 1; i < argc; ++i)
        {
#ifdef _WIN32
            auto bytes = std::filesystem::path(argv[i]).u8string();
            args.emplace_back(reinterpret_cast<const char *>(bytes.data()), bytes.size());
#else
            args.emplace_back(argv[i]);
#endif
        }
        return run(std::move(args));
    }
    catch (const std::exception &ex)
    {
        std::cerr << "ufcase: " << ex.what() << "\n";
        return 1;
    }
}
