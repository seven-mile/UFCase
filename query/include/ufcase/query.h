#pragma once
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace ufcase
{
    using Id = std::int64_t;
    struct Entity
    {
        Id id;
        std::string kind, name, identity; // Sorted XML attributes as JSON.
        bool defined;                     // Observed as a package root.
    };
    struct Reference
    {
        Id id, source, target;
        std::string relation, path, locator, context;
        int line;
        unsigned depth;
    };
    struct Issue
    {
        std::string path, message;
    };
    struct Summary
    {
        Id imported, failed, entities, references;
    };
    enum class Direction
    {
        outgoing,
        incoming
    };

    Summary import_mums(const std::filesystem::path &input, const std::filesystem::path &output);

    class Snapshot
    {
      public:
        explicit Snapshot(const std::filesystem::path &file);
        ~Snapshot();
        Summary summary() const;
        std::vector<Issue> issues() const;
        std::vector<Entity> find(const std::string &name, const std::string &kind = {}) const;
        // Cursor is the last entity id of the previous page, or zero for the first page.
        std::vector<Entity> list(const std::string &kind = {}, Id after = 0,
                                 unsigned limit = 100) const;
        Entity get(Id id) const;
        std::vector<Reference> refs(Id id, Direction direction, unsigned depth = 1) const;

      private:
        struct Impl;
        std::unique_ptr<Impl> db;
    };
} // namespace ufcase
