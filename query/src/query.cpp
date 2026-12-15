#include <ufcase/query.h>
#include "mum.h"
#include <sqlite3.h>
#include <algorithm>
#include <unordered_set>
#include <map>
#include <utility>
#include <cctype>

namespace ufcase
{
    namespace fs = std::filesystem;
    namespace
    {
        using detail::utf8;
        struct Database
        {
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> handle{nullptr, sqlite3_close};
            explicit Database(const std::string &file, int flags)
            {
                sqlite3 *db = nullptr;
                auto rc = sqlite3_open_v2(file.c_str(), &db, flags, nullptr);
                handle.reset(db);
                check(rc);
                exec("PRAGMA foreign_keys=ON; PRAGMA trusted_schema=OFF;");
            }
            void check(int rc) const
            {
                if (rc != SQLITE_OK)
                    throw std::runtime_error(sqlite3_errmsg(handle.get()));
            }
            void exec(const char *sql) const
            {
                check(sqlite3_exec(handle.get(), sql, nullptr, nullptr, nullptr));
            }
        };
        class Statement
        {
            const Database &db;
            std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt{nullptr,
                                                                            sqlite3_finalize};

          public:
            Statement(const Database &database, const char *sql) : db(database)
            {
                sqlite3_stmt *s = nullptr;
                db.check(sqlite3_prepare_v2(db.handle.get(), sql, -1, &s, nullptr));
                stmt.reset(s);
            }
            void bind(int i, const std::string &s)
            {
                db.check(sqlite3_bind_text(stmt.get(), i, s.c_str(), static_cast<int>(s.size()),
                                           SQLITE_TRANSIENT));
            }
            void bind(int i, Id value)
            {
                db.check(sqlite3_bind_int64(stmt.get(), i, value));
            }
            template <typename... Args> void run(const Args &...args)
            {
                int i = 1;
                (bind(i++, args), ...);
                if (next())
                    throw std::logic_error("unexpected result row");
                db.check(sqlite3_reset(stmt.get()));
            }
            bool next()
            {
                int rc = sqlite3_step(stmt.get());
                if (rc == SQLITE_ROW)
                    return true;
                if (rc != SQLITE_DONE)
                    db.check(rc);
                return false;
            }
            Id number(int col) const
            {
                return sqlite3_column_int64(stmt.get(), col);
            }
            std::string text(int col) const
            {
                auto s = sqlite3_column_text(stmt.get(), col);
                if (!s)
                    throw std::runtime_error("missing snapshot value");
                return reinterpret_cast<const char *>(s);
            }
            Entity entity() const
            {
                return {number(0), text(1), text(2), text(3), number(4) != 0};
            }
        };

        constexpr auto schema = R"sql(
PRAGMA application_id=1430668097;
PRAGMA user_version=1;
CREATE TABLE entity(
 id INTEGER PRIMARY KEY, kind TEXT NOT NULL, name TEXT NOT NULL, identity TEXT NOT NULL,
 defined INTEGER NOT NULL CHECK(defined IN (0,1)), UNIQUE(kind,identity)
);
CREATE INDEX by_name ON entity(name COLLATE NOCASE,kind);
CREATE TABLE document(
 path TEXT PRIMARY KEY NOT NULL, package INTEGER REFERENCES entity, error TEXT,
 CHECK((package IS NULL) != (error IS NULL))
);
CREATE TABLE ref(
 id INTEGER PRIMARY KEY, source INTEGER NOT NULL REFERENCES entity,
 target INTEGER NOT NULL REFERENCES entity, relation TEXT NOT NULL,
 path TEXT NOT NULL REFERENCES document, locator TEXT NOT NULL, context TEXT NOT NULL,
 line INTEGER NOT NULL, UNIQUE(path,locator)
);
CREATE INDEX outgoing ON ref(source,id);
CREATE INDEX incoming ON ref(target,id);
)sql";

        Summary countRows(const Database &db)
        {
            Statement s(db, R"(SELECT (SELECT count(package) FROM document),
        (SELECT count(error) FROM document),(SELECT count(*) FROM entity),(SELECT count(*) FROM ref))");
            if (!s.next())
                throw std::runtime_error("invalid snapshot");
            return {s.number(0), s.number(1), s.number(2), s.number(3)};
        }
        bool isMum(const fs::path &path)
        {
            auto ext = utf8(path.extension());
            for (char &c : ext)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return ext == ".mum";
        }
    } // namespace

    Summary import_mums(const fs::path &input, const fs::path &output)
    {
        if (fs::exists(output))
            throw std::runtime_error("output already exists");
        std::vector<fs::path> files;
        auto base = input;
        if (fs::is_regular_file(input) && isMum(input))
        {
            base = input.parent_path();
            files.push_back(input.filename());
        }
        else if (fs::is_directory(input))
        {
            for (auto &entry : fs::recursive_directory_iterator(input))
                if (!entry.is_symlink() && isMum(entry.path()) && entry.is_regular_file())
                    files.push_back(entry.path().lexically_relative(base));
        }
        if (files.empty())
            throw std::runtime_error("expected a .mum file or directory containing MUMs");
        std::sort(files.begin(), files.end());

        Database db(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        db.exec(schema);
        db.exec("BEGIN");
        Statement entity(db, "INSERT INTO entity VALUES(?,?,?,?,?)");
        Statement define(db, "UPDATE entity SET defined=1 WHERE id=?");
        Statement doc(db, "INSERT INTO document(path,package) VALUES(?,?)");
        Statement issue(db, "INSERT INTO document(path,error) VALUES(?,?)");
        Statement ref(db, "INSERT INTO ref(source,target,relation,path,locator,context,line) "
                          "VALUES(?,?,?,?,?,?,?)");
        std::map<std::pair<std::string, std::string>, Id> ids;
        auto intern = [&](const detail::Identity &item, bool root) {
            auto [it, inserted] = ids.try_emplace(std::make_pair(item.kind, item.attributes),
                                                  static_cast<Id>(ids.size() + 1));
            auto id = it->second;
            if (inserted)
                entity.run(id, item.kind, item.name, item.attributes, root);
            else if (root)
                define.run(id);
            return id;
        };
        for (const auto &file : files)
        {
            auto path = utf8(file);
            detail::Manifest manifest;
            try
            {
                manifest = detail::parse_mum(base / file);
            }
            catch (const detail::InvalidManifest &e)
            {
                issue.run(path, std::string(e.what()));
                continue;
            }
            auto source = intern(manifest.package, true);
            doc.run(path, source);
            for (auto &r : manifest.declarations)
                ref.run(source, intern(r.target, false), r.relation, path, r.locator, r.context,
                        r.line);
        }
        db.exec("COMMIT");
        auto summary = countRows(db);
        // Publish only after the in-memory transaction succeeds.
        Statement save(db, "VACUUM INTO ?");
        save.run(utf8(fs::absolute(output)));
        return summary;
    }

    struct Snapshot::Impl : Database
    {
        explicit Impl(const fs::path &path)
            : Database(utf8(fs::absolute(path)), SQLITE_OPEN_READONLY)
        {
            Statement app(*this, "PRAGMA application_id"), version(*this, "PRAGMA user_version");
            if (!app.next() || app.number(0) != 1430668097 || !version.next() ||
                version.number(0) != 1)
                throw std::runtime_error("not a UFCase snapshot or unsupported schema version");
        }
    };
    Snapshot::Snapshot(const fs::path &file) : db(std::make_unique<Impl>(file))
    {
    }
    Snapshot::~Snapshot() = default;
    Summary Snapshot::summary() const
    {
        return countRows(*db);
    }
    std::vector<Issue> Snapshot::issues() const
    {
        Statement s(*db, "SELECT path,error FROM document WHERE error IS NOT NULL ORDER BY path");
        std::vector<Issue> result;
        while (s.next())
            result.push_back({s.text(0), s.text(1)});
        return result;
    }
    std::vector<Entity> Snapshot::find(const std::string &name, const std::string &kind) const
    {
        Statement s(*db, R"(SELECT id,kind,name,identity,defined FROM entity
        WHERE name=? COLLATE NOCASE AND (?2='' OR kind=?2) ORDER BY kind,identity)");
        s.bind(1, name);
        s.bind(2, kind);
        std::vector<Entity> result;
        while (s.next())
            result.push_back(s.entity());
        return result;
    }
    std::vector<Entity> Snapshot::list(const std::string &kind, Id after, unsigned limit) const
    {
        if (after < 0 || !limit || limit > 1000)
            throw std::invalid_argument("invalid cursor or limit (1..1000)");
        Statement s(*db, "SELECT id,kind,name,identity,defined FROM entity "
                         "WHERE id>? AND (?2='' OR kind=?2) ORDER BY id LIMIT ?3");
        s.bind(1, after);
        s.bind(2, kind);
        s.bind(3, limit);
        std::vector<Entity> result;
        while (s.next())
            result.push_back(s.entity());
        return result;
    }

    Entity Snapshot::get(Id id) const
    {
        Statement s(*db, "SELECT id,kind,name,identity,defined FROM entity WHERE id=?");
        s.bind(1, id);
        if (!s.next())
            throw std::runtime_error("unknown entity id");
        return s.entity();
    }
    std::vector<Reference> Snapshot::refs(Id id, Direction direction, unsigned depth) const
    {
        if (!depth || depth > 64)
            throw std::invalid_argument("depth must be 1..64");
        get(id);
        std::unordered_set<Id> seen{id};
        std::vector<Id> frontier{id};
        std::vector<Reference> result;
        bool incoming = direction == Direction::incoming;
        for (unsigned level = 1; level <= depth && !frontier.empty(); ++level)
        {
            std::vector<Id> following;
            for (auto current : frontier)
            {
                Statement s(*db, incoming
                                     ? "SELECT id,source,target,relation,path,locator,context,line "
                                       "FROM ref WHERE target=? ORDER BY id"
                                     : "SELECT id,source,target,relation,path,locator,context,line "
                                       "FROM ref WHERE source=? ORDER BY id");
                s.bind(1, current);
                while (s.next())
                {
                    if (result.size() >= 100000)
                        throw std::runtime_error("edge limit exceeded, reduce depth");
                    result.push_back({s.number(0), s.number(1), s.number(2), s.text(3), s.text(4),
                                      s.text(5), s.text(6), static_cast<int>(s.number(7)), level});
                    auto next = s.number(incoming ? 1 : 2);
                    if (seen.insert(next).second)
                        following.push_back(next);
                }
            }
            frontier = std::move(following);
        }
        return result;
    }
} // namespace ufcase
