# Offline servicing queries

A **snapshot** is one SQLite file containing package, assembly and resource declarations found in a file or directory. It can be copied and queried without the original image, an elevated process, COM registration, the Windows App SDK, or network access. A reference tells you what a manifest says. Installation state, applicability decisions and the assembly selected by a running system require other evidence.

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

For packages only, pass a mounted image's `Windows\servicing\Packages` directory. For packages and assemblies use `import-image` as shown below. Directory import scans .mum and .manifest files recursively, accepts mixed-case extensions and skips symbolic link entries. Add `--xml` to include exported .xml files. A single .xml file is accepted without this switch. Use a fresh output path. The importer refuses to replace an existing snapshot.

### From a file or registry value to packages

The MSVC build supports compressed DCM manifests through MSDelta. The following command reads only the servicing package and WinSxS manifest directories plus the servicing stack dictionary. It does not initialize WCP, open a registry hive, run the UI or request elevation. The folder argument is the Windows directory, including for a mounted image.

```powershell
$db = ".\x64\image.db"
& $u import-image "$env:windir" --out $db
& $u --snapshot $db file calc.exe
& $u --snapshot $db file '%SystemRoot%\System32\calc.exe'
$key = 'HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\ApplicationFrame\Positions\Microsoft.WindowsCalculator_8wekyb3d8bbwe!App'
& $u --snapshot $db reg $key --value RestoredRect
$hits = (& $u --snapshot $db file calc.exe --json | ConvertFrom-Json).rows
foreach ($id in ($hits.owner | Sort-Object -Unique)) {
    & $u --snapshot $db refs $id --in --depth 2
}
```

In one Windows image, both example lookups found the amd64 version 10.0.26100.1 of Microsoft-Windows-calc. Other versions and architectures can coexist. Use the full identity and evidence fields before drawing conclusions.

```mermaid
flowchart LR
    P["ShellOptions Package"] -->|component| D["ShellOptions Deployment"]
    D -->|dependency| A["Microsoft-Windows-calc"]
    A -->|file| F["calc.exe"]
    A -->|registry value| V["RestoredRect"]
```

For a small portable test without an image or dictionary:

```powershell
& $u import docs/manifests --out x64/samples.db --xml
& $u --snapshot x64/samples.db file shell32.dll --json
```

### Sources and permissions

| Source | How it is read | Limits |
| --- | --- | --- |
| Exported XML | Expat in the portable library | Supports assembly namespaces v1, v2 and v3 |
| Raw DCM | MSVC build, data-only mapping of wcp.dll resource type 614, ID 1 and MSDelta | Requires read access, matching dictionary and supported compression |
| Online WCP | Separate experimental MSVC executable using the installed servicing stack | Access depends on the token and the running system. No automatic elevation |

`import-image` looks for a unique installed servicing stack matching the build architecture under servicing/Version and WinSxS. Pass `--dictionary PATH_TO_WCP_DLL` after the output path to select a dictionary explicitly for another architecture, an ambiguous image or an extracted folder. For ordinary `import`, compressed files need this explicit switch. The DLL is mapped as a resource, with no execution of image code. Decode errors are reported per file. A missing or ambiguous requested dictionary is an initialization error. Portable builds can process plain XML and read the resulting snapshots.

**WCP experiment.** Run `x64/msvc/ufcase_wcp.exe` without arguments to initialize WCP, get IStore and ICSIStore, enumerate one assembly and parse its XML stream. The separate process loads WCP only from the running Windows installation. By default it does not change privileges or trigger UAC. In an elevated shell, test the probe first and then capture into a new file.

```powershell
.\x64\msvc\ufcase_wcp.exe --privileges backup
if ($LASTEXITCODE -eq 0) {
    .\x64\msvc\ufcase_wcp.exe --privileges backup --out x64\wcp.db
}
```

The switch enables privileges already assigned to the collector process token for its lifetime. It does not change account policy. Results on the tested amd64 servicing stack 10.0.26100.10248:

| Token | Explicitly enabled | Probe result |
| --- | --- | --- |
| Standard | None | GetSystemStore(IStore) returned 0x80070005 |
| Elevated | None or restore only | Same access denial |
| Elevated | Backup only or both | Read and parsed the first manifest |

The diagnostic modes are `backup`, `restore` and `both`. The full capture used only `backup`. It read 37,801 manifests without errors. This verifies online read access on one system. Offline stores and CBS sessions may have different requirements.

WCP paths are enumeration ordinals. Compare the two snapshots without elevation using `python query/tests/compare_stores.py x64/windows.db x64/wcp.db`. The script rejects partial snapshots and compares exact assembly definitions, document multiplicity, resource declarations and outgoing reference multisets with their contexts. It ignores paths, line numbers, local IDs, order and MUM-only facts. The two readers agreed on all 37,801 definitions, 78,029 references, 65,606 file declarations, 692,132 keys and 1,558,023 values in this run. Both readers use the same parser, so shared extraction omissions are outside this check.

For a coverage check, open the raw database read-only with a SQLite client and attach the WCP snapshot as `wcp`. Run this query and then swap the two inputs. Compare exact definitions, not snapshot-local IDs or unresolved declarations.

```sql
SELECT identity FROM main.entity WHERE kind='assembly' AND defined=1
EXCEPT
SELECT identity FROM wcp.entity WHERE kind='assembly' AND defined=1;
```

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
| `show ID` | Full identity and whether a root definition was seen |
| `file NAME_OR_PATH` | File basename or full logical destination path |
| `reg KEY` | Exact registry key and its value declarations |
| `reg KEY --value NAME` or `reg KEY --default` | Named or default value at a key |
| `resources ID` | All files, keys and values declared by the root entity |
| `refs ID [--in or --out] [--depth N]` | Incoming or outgoing declarations. Default outgoing, one hop. Maximum 64 hops |

Append `--json` last. The JSON contract remains at schema_version 1. SQLite uses a separate user_version. Resource rows include owner ID, identity, kind, name, location, original attributes, path, locator and line. Stats count file, key and value occurrences, including duplicates. Import and stats return a JSON object with schema_version, imported, failed, entities and references. Other commands return schema_version, failed and rows. Reference rows include source and target IDs, relation, depth, path, line, locator and context. Even on an incoming traversal, source always owns the declaration. Diagnostics go to stderr. Exit 0 means success, 1 means command failure and 2 means a snapshot was written with rejected inputs. A successful query on a partial snapshot reports the rejected count. Empty results cover only the files successfully imported.

## Architecture and boundaries

```mermaid
flowchart LR
    subgraph Capture["Offline import"]
        M["MUM and assembly XML"] --> P["Expat parser"]
        DCM["DCM and WCP dictionary"] -->|MSDelta| P
        CSI["Experimental online WCP reader"] -->|IStream| P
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
    H["Future CBS state adapter"] -.-> W
    Q -.-> U["Future WinUI queries"]
```

Solid arrows are implemented. The existing WinUI and Host projects retain their own query paths. No changes to their COM contracts, activation, mutation operations or packaging are required.

- [Public API](../query/include/ufcase/query.h) exposes ordinary C++ values and snapshot-local IDs. Link the `ufcase_query` target. No Expat or SQLite types appear in the API.
- [Manifest parser](../query/src/mum.cpp) uses namespace-aware events. It accepts asm.v1, asm.v2 and asm.v3 namespaces under any prefix. DTDs are rejected. Input is limited to 32 MiB per file, nesting to 128 elements and accumulated locator/context evidence to 64 MiB per file. Unknown asm.v3 identity paths reject a document so incomplete extraction is visible. Foreign extension subtrees are ignored.
- [Storage and traversal](../query/src/query.cpp) intern typed identities and write one transaction in a temporary SQLite database, build indexes and cached totals, then use SQLite VACUUM INTO to produce the output file. This keeps malformed documents out of the graph. Memory scales with the identity map and largest document. Allow disk space for both the temporary database and output. Discard the output if writing fails or the process is interrupted. For reproducible results, import from a frozen directory. Files can change during a live scan.
- [CLI](../query/src/main.cpp) owns argument handling, rendering and exit status. Read commands open SQLite read-only and check application ID and schema version. Treat snapshots as trusted local artifacts.

### SQLite schema v2

Version 1 MUM snapshots remain readable. Resource commands require a new v2 import. The totals table caches summary counts for fast CLI startup.

```mermaid
erDiagram
    ENTITY ||--o{ REF : source
    ENTITY ||--o{ REF : target
    ENTITY o|--o{ DOCUMENT : defines
    DOCUMENT ||--o{ RESOURCE : declares
    DOCUMENT ||--o{ REF : evidence
    ENTITY {
        integer id PK
        text kind
        text name
        text identity
        integer defined
    }
    DOCUMENT {
        integer id PK
        text path UK
        integer root FK
        text error
    }
    RESOURCE {
        integer id PK
        integer doc FK
        text kind
        text name
        text location
        text attributes
        text locator
        integer line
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

For assembly documents the following paths are relative to the assembly root.

| Path | Result |
| --- | --- |
| dependency/dependentAssembly/assemblyIdentity | dependency reference |
| file/dependencies/dependentAssembly/assemblyIdentity | file_dependency reference with parent file context |
| migration/supportedComponents/supportedComponent/assemblyIdentity | migration reference, separate from install dependencies |
| file | File resource |
| registryKeys/registryKey | Key resource |
| registryKeys/registryKey/registryValue | Value resource, including unnamed defaults |

Resource indexes cover basename, logical destination, key plus value name, and owner via document. Search uses SQLite ASCII NOCASE. Registry hive aliases and selected runtime folder macros are normalized without consulting the host environment. Unrecognized macros are preserved. The original attributes remain available. These are declarations only. The parser does not evaluate conditions, redirect WOW64 paths, compute payload hashes, bind wildcards, or check runtime registry values. Runtime capability dependency lists remain outside this scope.
Querying a capability's incoming edges identifies packages declaring or updating it.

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

A local run over 3,072 MUMs found 14,618 identities and 30,131 declarations with zero rejected inputs. On the same machine a full raw import of those packages and 37,801 WinSxS manifests produced 65,606 files, 692,132 keys and 1,558,023 values, counting declaration occurrences. These numbers describe one machine and are not test thresholds.

## Planned extensions

1. Repeat the comparison across builds and architectures, then integrate a Windows collector with the existing Host. Record CBS state, CSI definitions and actual binding evidence separately. Keep host architecture selection and process isolation.
2. Add image provenance, scan coverage and normalized resource facts before comparing builds. Pair versions only when identity families and capture scopes support the comparison.
3. Migrate individual UI queries and publish reviewed derived data for web use. Preserve evidence and uncertainty through both interfaces. Keep write operations separate from snapshot queries.
