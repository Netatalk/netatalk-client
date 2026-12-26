---
type: Reading Guide
title: "OKF Knowledge Graph"
description: "Where the graph is, how to navigate it, the rules for reading it (trust an edge that exists, never the absence of one) and recipes over graph.json."
tags: ["guide"]
status: stable
generated: { by: process:okf-from-doxygen/1, at: 2026-12-27T00:15:00+11:00 }
---

# OKF Knowledge Graph

The knowledge graph is a map of the Netatalk Client sources drawn by Doxygen
and published as an
[Open Knowledge Format](https://github.com/GoogleCloudPlatform/open-knowledge-format/blob/main/SPEC.md)
v0.2 bundle: one markdown concept per source file and per subsystem, with
include, call, table, dispatch, variable-use and documented-reference edges
as markdown links and in a `graph.json`. A CI job rebuilds it on every merge
to `main` that touches the scanned sources and publishes it under `okf/` on
the `gh-pages` branch. Every concept is machine-generated and carries
`generated` without `verified`, so the OKF trust tier is unverified
throughout. This page is shipped inside the bundle as `reading.md`; its
source is `docs/okf-knowledge-graph.md`.

The Netatalk server publishes a graph of its own sources in the same form at
`https://netatalk.github.io/netatalk/okf/index.md`; read it for what afpd does
with a request.

## Where the graph is

- Browse: `https://github.com/Netatalk/netatalk-client/tree/gh-pages/okf`
- Read raw markdown over HTTPS: `https://netatalk.github.io/netatalk-client/okf/index.md`
  (the branch carries `.nojekyll`, so files are served as they are; the site
  follows the branch once GitHub has rebuilt it)
- Fetch the graph data: `https://raw.githubusercontent.com/Netatalk/netatalk-client/gh-pages/okf/graph.json`
- Take the whole bundle into a private folder from any clone, a fork's
  included. The `gh-pages` branch also holds the performance dashboards, so
  clone only `okf/`:

```sh
okf=$(mktemp -d) && echo "bundle folder: $okf" &&
git clone --depth 1 --filter=blob:none --sparse --branch gh-pages https://github.com/Netatalk/netatalk-client.git "${okf:?}" &&
git -C "${okf:?}" sparse-checkout set okf
```

Run the block as one script: each line runs only if the one before it
succeeded, because `git -C` on a folder that holds no clone acts on any
checkout around it. If your shell does not keep variables from one command
to the next, put the folder it printed in place of `${okf:?}`, and stop at
the first command that fails.

The [build record](build.md)
names the commit the bundle was built from. A file's line numbers hold where
the file on disk is unchanged since that commit; in a fork's clone, fetch
Netatalk/netatalk-client first, so that the commit is there:

```sh
git diff --quiet <build commit> -- <path> && echo "<path> matches the bundle"
```

The published copy is a convenience: changes to `main` go through review, and
nothing on `gh-pages` does, since CI jobs write it. That holds for this page
too, whose reviewed text is `docs/okf-knowledge-graph.md` on `main`. To check
a bundle's graph data, check out the commit that `okf/build.md` in the bundle
folder names, in a clone with no local changes, and at the top of that
checkout, with the Doxygen version that `build.md` names and the Perl module
XML::LibXML, run:

```sh
git fetch https://github.com/Netatalk/netatalk-client.git main &&
git merge-base --is-ancestor HEAD FETCH_HEAD &&
check=$(mktemp -d) &&
perl .github/scripts/okf_from_doxygen.pl --source . --out "${check:?}/okf" --commit "$(git rev-parse HEAD)" --commit-date "$(git show -s --format=%cI HEAD)" &&
cmp "${check:?}/okf/graph.json" "${okf:?}/okf/graph.json" && echo "graph.json matches the published one"
```

The block prints "graph.json matches the published one" only when the commit
is on `main` and the rebuilt `graph.json` equals the copy in the bundle
folder; it compares `graph.json` alone. It stops at its second line, with no
message, when the commit is not on `main`. A shallow clone lacks the history
that line reads and can stop there too: run `git fetch --unshallow` in it
first. Another Doxygen version can draw a different graph; the `build.md`
beside each `graph.json` names the version that drew it.

## What is in it

| Path | Content |
| --- | --- |
| `index.md` | Root index: this guide first, the build record, subsystems, sources, graph data |
| `reading.md` | This page |
| `build.md` | Commit, Doxygen version, the `PREDEFINED` macro set, counts, edge kinds |
| `src/<dir>.md` | One concept per subsystem (`src/lib.md`, `src/discovery/client.md`): files, include and call aggregates, most called functions, functions without a static caller |
| `src/<path>.md` | One concept per source or header file (`src/lib/dsi.c.md`): includes, included by, function tables, functions, types, typedefs and enums, macros, file-scope variables |
| `graph.json` | `nodes` (kind `file`, `function`, `table`) and `edges` (kind `include`, `call`, `use`, `table`, `dispatch`, `doc`); function ids are `path#name`; a `dispatch` edge carries `via`, the `struct::field` it goes through, and a `table` edge from a single structure of a type defined in this tree carries `field`, one edge for each field the function fills (rule 4) |

A concept id is its path without `.md`. Each function is a `###` section in
its file's concept, so `src/lib/dsi.c.md#send_frame` is the stable address
of a function. A section carries the signature, the defining lines, the
Doxygen text where there is one, and its edges: calls, called by, calls
through, called through by, uses, dispatched via, mentioned in.

## How to navigate

- Start at `index.md`, open a subsystem concept, then a file concept, then a
  function section. Each index line carries the concept's description, so a
  level can be scanned without opening its files.
- To find a function by name, search the section headings
  (`grep -rl '^### send_frame$' okf/src`) or the node ids in `graph.json`.
- To find who depends on a file, read its "Included by" list; for a
  subsystem, read "Headers included by" and "Called from".
- For anything transitive, query `graph.json` rather than following links;
  the recipes below cover the common questions.

## Rules for reading it

1. **Trust an edge that exists; never trust the absence of one.** An include,
   call, table, dispatch, use or doc edge was observed in the source at the
   build commit, though it can come from an `#if` branch the build does not
   take (rule 9). A missing edge means Doxygen saw nothing, which is also
   what a call hidden inside a macro, a call through a pointer field no table
   assigns, or a function defined behind an undefined `#ifdef` looks like.
   Doxygen's parser also misses the calls that follow a statement holding
   `sizeof(struct x)` when a condition on a structure member comes next:
   `daemon/commands.c#process_read` has no call edge, though it calls
   `ml_read`, and the DSI handlers that `lib/dsi.c#afpc_dsi_recv_frame` calls
   near its end have none from it. Nor does it record a call through a field
   of a global structure, such as `afpc_discovery_backend.start()` in
   `discovery/discovery.c`. Before concluding that nothing calls or reads
   something, search the source tree, for the function's name and for any
   table that holds it.
2. **A call edge is a name seen in a body, not a proven runtime call.**
   Doxygen links identifiers by name. The generator resolves a name to a
   definition in the same file first; then, among the functions declared in
   a header the file reaches, to Doxygen's own target, else the only one,
   else the only one in the same directory; then to the only function of
   that name anywhere when the body calls it outside comments and strings;
   and drops the edge otherwise.
   A function whose address is taken inside another body is listed as a
   callee of that body, the registration site, not of the code that later
   invokes the pointer. Read "Calls" as "names" and "Called by" as "named in".
3. **"Functions without a static caller" is a candidate list, never a
   deletion list.** It holds library entry points that no scanned file calls
   (the `afpc_transport_*` functions, for example), functions used only from
   `test/` or from functions that the graph's build leaves out
   (`ml_getattr_finderinfo`, which the macOS `fuse_getattr_darwin` calls),
   callbacks set in a variable's initializer rather than in a table
   (`daemon/stateless.c#default_log_callback`), and functions whose calls
   Doxygen missed (rule 1), such as the DSI handlers that
   `afpc_dsi_recv_frame` calls. A function in a table has an edge and is
   not listed, and so, as a rule, does one whose address a body passes on.
   Confirm each one with a repository-wide search and the build
   configuration before acting on it.
4. **Table edges name the mechanism, not the index.** "Dispatched via
   afp_replies" says a reply handler sits in that table. Which AFP command
   reaches it is in the source of `lib/proto_reply.c`, not in the edge. A
   single structure of a type defined in this tree is the exception: its
   section lists the fields each function fills, and its `graph.json` edges
   carry `field`, one edge for each field. An array of structures is not mapped
   (`cmdline/cmdline_main.c#commands`), and the FUSE operations table,
   `fuse/fuse_fs.c#afp_oper`, is of libfuse's `struct fuse_operations`, which
   the scan does not read, so the edges of both carry no field: read the
   table's source for the fields each function fills.
5. **A dispatch edge is a candidate set.** `afp_dologin` calls through the
   `do_server_login` field of `struct afp_uam`. Doxygen resolves the field,
   and the generator draws one edge to every function a table assigns to it:
   the login functions of the seven UAMs, from `cleartxt_login` to
   `srp_login`. Which one runs is decided at login, by the UAM the session
   uses. "Calls through" names the field; a field filled by code rather than
   by a table initializer has the line but no edge. So does a field that an
   array of structures fills, and its section reads "no table assigns this
   field": `execute_line` calls through `COMMAND::func`, which
   `cmdline/cmdline_main.c#commands` fills, so a walk up from one of
   afpcmd's commands stops at `commands`; go on by hand from `execute_line`.
   A call through a field of a global structure has neither line nor edge
   (rule 1): a walk up from a discovery backend's `avahi_start` stops at its
   `afpc_discovery_backend` table, which `discovery/discovery.c` calls
   through.
6. **A mechanical description means "no Doxygen brief", not "nothing to
   know".** A description such as "65 files, 576 functions." is the
   generator's placeholder. Read the signature and the code; the absence of
   prose says nothing about importance or risk.
7. **Prose is as current as the comment it was copied from.** Doxygen text is
   copied, never checked against the body. Where comment and code disagree,
   the code is the fact and the disagreement is a documentation defect worth
   reporting.
8. **Line numbers belong to the build commit.** "Defined at lines 643 to 836"
   is true for the commit in the build record, and on any commit where that
   file is unchanged (the line check above). Elsewhere, locate code by function
   name.
9. **The graph's definitions are a Linux build with every optional feature
   on; its call and use edges are not.** The `PREDEFINED` list in the build
   record defines `__linux__` and turns on every optional feature, so the
   functions, types, macros and includes that only other platforms compile
   are not in it: the macFUSE operations under `__APPLE__` in
   `fuse/fuse_fs.c`, for example. Every discovery backend is in it
   (`backend_avahi.c`, `backend_dnssd.c` with its `HAVE_DNSSD_GETADDRINFO`
   code, `backend_stub.c`), though a build compiles one, and
   `discovery/discovery.c`'s uses of `afpc_discovery_backend` all point at
   the avahi one, the first definition Doxygen pairs with the declaration in
   `discovery/backend.h`; the dnssd and stub tables have no incoming edge.
   Call and use edges are read from the whole text of a body, every `#if`
   branch included: `fuse_rename`'s call to `ml_exchange` is macOS code,
   `daemon/metadata.c`'s `sys_get` calls `afp_xattr_strip_user_prefix` only
   on FreeBSD, and the calls behind `DEBUG_DSI` are debug code. A macro the
   list does not define counts as undefined even when a system header would
   define it, and an `#if` that tests the value of a macro the source
   defines reads it as 0; either can select a file's fallback definition
   over its usual one. Read the `#if`s around a call before you count it for
   a platform.
10. **Use the graph to choose where to read, then read the source.** The
    bundle is for navigation (index, subsystem, file, function), impact
    candidates (transitive callers), layering (subsystem include and call
    aggregates) and hotspots (most called functions). A claim made to a human
    cites the source file, not this bundle.
11. **Walk anything transitive in `graph.json`; read anything textual in the
    concepts.** Following links across a hundred files by hand is slow and
    loses edges; a breadth-first search over `graph.json` is one call.
12. **An old `generated.at` is not staleness.** A concept's stamp moves only
    when its extracted content changed; every concept is current for the
    build commit. The bundle's age is the distance between the build commit
    and `main`.
13. **Never edit the bundle.** It is replaced on the next merge. Knowledge
    that should persist goes into a Doxygen comment in the source, which
    appears on the next rebuild. This page is edited at
    `docs/okf-knowledge-graph.md`.
14. **Report where the map misled you.** A missing edge you expected, a wrong
    description, a function you needed that had no brief: each is an input to
    the documentation and to the generator. Tell the maintainers rather than
    working around it silently; an agent tells its user, who decides whether
    to report it.

## Recipes

The recipes read `okf/graph.json` from the current directory: run them in the
folder the clone above made. `python3 -I` keeps Python from importing any
file it finds there.

Where a function is defined:

```sh
python3 -I -c 'import json, sys; g = json.load(open("okf/graph.json")); print("\n".join("%s line %s" % (n["id"], n["line"]) for n in g["nodes"] if n["kind"] == "function" and n["id"].endswith("#" + sys.argv[1])))' send_frame
```

Transitive callers of a function, through call, table and dispatch edges:

```sh
python3 -I - <<'EOF'
import collections, json
g = json.load(open("okf/graph.json"))
callers = collections.defaultdict(set)
for e in g["edges"]:
    if e["kind"] in ("call", "table", "dispatch"):
        callers[e["to"]].add(e["from"])
start = "lib/dsi.c#send_frame"
seen, queue = {start}, [start]
while queue:
    node = queue.pop(0)
    for c in callers[node]:
        if c not in seen:
            seen.add(c)
            queue.append(c)
print("\n".join(sorted(seen - {start})))
EOF
```

Edges from `lib/` into the front ends, a layering check. The library
reaches `cmdline/`, `control/`, `daemon/` and `fuse/` only through the hooks
they register, which the graph shows as dispatch edges via
`libafpclient::<hook>`. The check leaves those out, and doc edges, which are
mentions in comments, so it prints nothing:

```sh
python3 -I -c 'import json; g = json.load(open("okf/graph.json")); print("\n".join(sorted({e["from"] + " -> " + e["to"] for e in g["edges"] if e["kind"] not in ("doc", "dispatch") and e["from"].startswith("lib/") and e["to"].split("/")[0] in ("cmdline", "control", "daemon", "fuse")})))'
```

The twenty most called functions:

```sh
python3 -I -c 'import collections, json; g = json.load(open("okf/graph.json")); c = collections.Counter(e["to"] for e in g["edges"] if e["kind"] == "call"); print("\n".join("%5d %s" % (n, f) for f, n in c.most_common(20)))'
```

## Pointing an agent at the graph

An agent instruction file (`AGENTS.md`, `CLAUDE.md` or similar) needs no more
than this:

> Netatalk Client publishes a knowledge graph of its sources at
> `https://netatalk.github.io/netatalk-client/okf/index.md`, also on the
> `gh-pages` branch under `okf/`. Read `reading.md` there first. Use the graph
> to find callers, dependencies and hotspots before changing code, and
> confirm every conclusion in the source before acting on it.
