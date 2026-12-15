# Offline MUM queries

A **snapshot** is one SQLite file containing the package declarations found in a file or directory. It can be copied and queried without the original image, an elevated process, COM registration, the Windows App SDK, or network access. A reference tells you what a manifest says. Installation state, applicability decisions and the assembly selected by a running system require other evidence.

## Build and run

Use CMake 3.24+, a C++20 compiler and a C compiler. The default build downloads hash-pinned SQLite and Expat sources on the first configure. Use `-DUFCASE_SYSTEM_DEPS=ON` with installed development libraries to configure offline. The tests need Python 3.9+ and only its standard library. Use `-DBUILD_TESTING=OFF` to build without Python.

From the repository root in a Visual Studio developer shell with Ninja:

```powershell
cmake -S query -B x64/query -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build x64/query
ctest --test-dir x64/query --output-on-failure
$u = ".\x64\query\ufcase.exe"
$db = ".\x64\packages.db"
& $u import "$env:windir\servicing\Packages" --out $db
& $u --snapshot $db stats
& $u --snapshot $db issues
& $u --snapshot $db list --kind capability --limit 10
& $u --snapshot $db find DiskIo-QoS-Package --kind package
```

For a mounted image, pass its `Windows\servicing\Packages` directory. To inspect a single file, pass its path. Enumeration recurses into subdirectories, accepts mixed-case .mum extensions and skips symbolic link entries. Use a fresh output path. The importer refuses to replace an existing snapshot.

### Follow a declaration in both directions

The example selects a real component edge from the local snapshot. The package used here varies by image. If absent, pick another package from `list --kind package` that has a component declaration.

```powershell
$matchesByName = (& $u --snapshot $db find DiskIo-QoS-Package --json | ConvertFrom-Json).rows
$edge = $matchesByName | Where-Object defined | ForEach-Object {
    (& $u --snapshot $db refs $_.id --out --json | ConvertFrom-Json).rows
} | Where-Object relation -eq component | Select-Object -First 1
if (!$edge) { throw "Choose a package with a component on this image" }
& $u --snapshot $db show $edge.source
& $u --snapshot $db refs $edge.source --out
& $u --snapshot $db show $edge.target
& $u --snapshot $db refs $edge.target --in
& $u --snapshot $db refs $edge.target --in --depth 3 --json
```

In a local run, both direct queries identified the declaration on line 7 of `DiskIo-QoS-Package~31bf3856ad364e35~amd64~~10.0.26100.1150.mum`. IDs are local to that file's snapshot. Use identity attributes when comparing results across imports.

### CLI contract

| Command after `--snapshot DB` | Result |
| --- | --- |
| `stats` | Imported files, rejected files, distinct identities and declaration occurrences |
| `issues` | Rejected relative paths and errors |
| `list [--kind KIND] [--after ID] [--limit N]` | Ascending IDs. Pass the last ID to resume. Default 100, maximum 1,000 |
| `find NAME [--kind KIND]` | All exact name matches, ASCII case-insensitive. Kinds are package, assembly and capability |
| `show ID` | Full identity and whether a root package definition was seen |
| `refs ID [--in or --out] [--depth N]` | Incoming or outgoing declarations. Default outgoing, one hop. Maximum 64 hops |

Append `--json` last. Import and stats return a JSON object with schema_version, imported, failed, entities and references. Other commands return schema_version, failed and rows. Reference rows include source and target IDs, relation, depth, path, line, locator and context. Even on an incoming traversal, source always owns the declaration. Diagnostics go to stderr. Exit 0 means success, 1 means command failure and 2 means a snapshot was written with rejected inputs. A successful query on a partial snapshot reports the rejected count. Empty results cover only the files successfully imported.

## Architecture and boundaries

```mermaid
flowchart LR
    subgraph Capture["Offline import"]
        M["MUM files"] --> P["Expat parser"]
        P --> V["One validated manifest"]
        V --> W["Identity index and writer"]
        P -->|invalid input| I["File diagnostic"]
    end
    W --> DB[("SQLite snapshot")]
    I --> DB
    DB -->|read only| Q["Snapshot API"]
    Q --> T["CLI text"]
    Q --> J["CLI JSON"]
    DB --> S["Local SQL readers"]
    H["Future Host adapter"] -.-> W
    Q -.-> U["Future WinUI queries"]
```

Solid arrows are implemented. The existing WinUI and Host projects retain their own query paths. No changes to their COM contracts, activation, mutation operations or packaging are required.

- [Public API](../query/include/ufcase/query.h) exposes ordinary C++ values and snapshot-local IDs. Link the `ufcase_query` target. No Expat or SQLite types appear in the API.
- [MUM parser](../query/src/mum.cpp) uses namespace-aware events. It accepts the asm.v3 namespace under any prefix. DTDs are rejected. Input is limited to 32 MiB per file, nesting to 128 elements and accumulated locator/context evidence to 64 MiB per file. Unknown asm.v3 identity paths reject a document so incomplete extraction is visible. Foreign extension subtrees are ignored.
- [Storage and traversal](../query/src/query.cpp) intern typed identities and write one transaction in memory, then use SQLite VACUUM INTO to produce the output file. This keeps malformed documents out of the graph. Memory scales with the snapshot. Discard the output if writing fails or the process is interrupted. For reproducible results, import from a frozen directory. Files can change during a live scan.
- [CLI](../query/src/main.cpp) owns argument handling, rendering and exit status. Read commands open SQLite read-only and check application ID and schema version. Treat snapshots as trusted local artifacts.

### SQLite schema v1

```mermaid
erDiagram
    ENTITY ||--o{ REF : source
    ENTITY ||--o{ REF : target
    ENTITY o|--o{ DOCUMENT : defines
    DOCUMENT ||--o{ REF : evidence
    ENTITY {
        integer id PK
        text kind
        text name
        text identity
        integer defined
    }
    DOCUMENT {
        text path PK
        integer package FK
        text error
    }
    REF {
        integer id PK
        integer source FK
        integer target FK
        text relation
        text path FK
        text locator
        text context
        integer line
    }
```

One entity represents a kind and **all** XML identity attributes, sorted by attribute name and serialized as JSON. Values are case-sensitive and preserve missing attributes, wildcards and version strings. A reference-only node can later acquire a matching root definition. Multiple files may describe that root. Missing, neutral and wildcard languages remain distinct. No best-version or partial-identity guessing takes place. A later CBS/CSI adapter can add candidate and binding tables without changing these declarations.

One ref represents one occurrence, including duplicate and self references. Path and indexed XML locator identify the occurrence. The context array records ancestor attributes in order, including update names and parent predicates. Conditions are preserved without evaluation. This importer covers the following paths below `assembly/package`.

| Path to identity container | Relation | Target kind |
| --- | --- | --- |
| parent, including nested parents | parent | package |
| update/package | package | package |
| update/component | component | assembly |
| update/driver | driver | assembly |
| update/applicable/updateComponent | applicable | assembly |
| declareCapability/capability | declares_capability | capability |
| update/capability | updates_capability | capability |

Only package roots are definitions in this importer. Assembly-to-assembly dependencies inside WinSxS .manifest files and runtime capability dependency lists are outside this scope. Querying a capability's incoming edges identifies packages declaring or updating it.

```mermaid
flowchart LR
    P["Package A"] -->|package| B["Package B"]
    B -->|parent| P
    P -->|component| A["Assembly X"]
    C["Package C"] -->|applicable| A
    C -->|declares_capability| K["Capability Y"]
    P -->|parent| P
```

Both endpoints have indexes. Breadth-first traversal expands a node once, retains every occurrence including cycle-closing edges, and reports the expansion depth starting at 1. It returns a reachable subgraph rather than enumerating every path. A query exceeding 100,000 edges fails explicitly. In the example, an incoming query on X includes C, but the applicable edge alone does not establish ownership.

For ad hoc analysis, open the database read-only with a SQLite client. This query finds assemblies mentioned by multiple distinct packages as components.

```sql
SELECT e.id, e.name, count(DISTINCT r.source) AS packages
FROM entity AS e JOIN ref AS r ON r.target = e.id
WHERE r.relation = 'component'
GROUP BY e.id, e.name
HAVING count(DISTINCT r.source) > 1
ORDER BY packages DESC, e.id;
```

## Validation

CTest runs [synthetic integration tests](../query/tests/test_query.py) in temporary directories. They cover cycles, multiple parents, repeated endpoints, identity versions, namespaces, UTF-16, non-ASCII paths, pagination, bad input isolation, SQL integrity and read-only behavior. [Query CI](../.github/workflows/query.yml) builds independently on Windows and Linux.

For a trusted local servicing corpus, run the optional check below. It creates a temporary database and independently extracts declarations with Python ElementTree. It compares the complete multiset of file, owner identity, relation, target kind and target identity. It then checks both CLI directions for one occurrence of every relation found. The corpus and database stay local.

```powershell
python query/tests/verify_mums.py $u "$env:windir\servicing\Packages"
```

A local run over 3,072 MUMs found 14,618 identities and 30,131 declarations with zero rejected inputs. These numbers describe one machine and are not test thresholds.

## Planned extensions

1. Add a Windows-only collector behind the same value boundary. Record CBS state, CSI definitions and actual binding evidence separately. Keep host architecture selection and process isolation.
2. Add image provenance, scan coverage and normalized resource facts before comparing builds. Pair versions only when identity families and capture scopes support the comparison.
3. Migrate individual UI queries and publish reviewed derived data for web use. Preserve evidence and uncertainty through both interfaces. Keep write operations separate from snapshot queries.
