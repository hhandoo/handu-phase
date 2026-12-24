# ADR 0006: Project format and storage

## Status

Accepted as working decision 2026-12-24.

## Context

A project must be human-readable, versioned and byte-stable when saved again without changes. It
must keep large binary data outside the main document, migrate step by step between versions,
preserve data written by newer versions, survive a crash or power loss during a save, recover
after a crash and move between machines as a folder. Projects are also exchanged between users,
so opening one must be safe against crafted content.

## Decision

1. **A project is a folder bundle** (see [architecture.md](../architecture.md#project-folder-bundle)):
   a canonical JSON document as the only source of truth; recorded and imported media that are
   never changed once referenced; content-addressed plugin state files above a size threshold;
   renders, snapshots and backups; a deletable cache; and a lock file. Folder and file names may
   still change before the format is declared stable.
2. **Canonical JSON:** a header with the format name, an integer schema version, the minimum
   reader version and the writer version; stable entity IDs; integer musical time; large sample
   positions stored as strings; floating-point numbers in shortest round-trip form, independent of
   locale; keys in schema order; fixed indentation. Every object has an extension area that keeps
   unknown keys and entities. Small plugin state stays inline and is never re-encoded. Optional
   compression wraps the same text; uncompressed is the default.
3. **Parser safety:** limits on document size, nesting depth, string, array and blob length,
   derived from the product's maximum project size. A memory budget is checked before reading.
   Duplicate keys, non-finite numbers and invalid UTF-8 are rejected. Validation is linear-time
   and overflow-checked, and runs before anything reaches the engine. Every parser has a fuzz
   target from its first commit.
4. **Migrations** operate on the unparsed JSON tree and advance one schema version per step. The
   user sees a report of what changed. A set of fixture projects, each with the expected hash of
   its rendered audio, is used to test them.
5. **Atomic save:** new state files are written and flushed first; the document is written to a
   new temporary file in the same folder and flushed; the previous document is kept as a backup;
   then the document is replaced. On Windows the replace uses `MoveFileExW` with replace and
   write-through flags; on POSIX systems a rename followed by a directory flush. Opening a project
   recovers from an interrupted save. Recovery never overwrites a document that this build cannot
   read; it moves it aside and asks.
6. **Autosave and all saves and opens run off the UI thread**, with progress and cancel. Autosave
   serialises an immutable model snapshot (ADR 0007).
7. **Paths:** relative, with `/` separators, inside the project. External media are stored with an
   absolute path plus hints for finding them again (relative path, volume, size, length, content
   hash). Names are Unicode-normalised; names that differ only by case are never created; names
   reserved on any supported operating system are rejected.
8. **One file-system layer** handles all project file access: it opens files relative to the
   project folder, refuses symbolic links and other reparse points, verifies that every path
   stays inside the project, never writes through hard links and creates new files exclusively
   under random names.
9. **Databases are used only for rebuildable caches and indexes**, never for the project document.

## Consequences

- Projects can be read, compared and repaired with ordinary text tools.
- Every save rewrites the whole document, so save cost grows with project size; saving off the
  UI thread keeps the interface responsive. If very large projects make saves too slow, the
  document can be split (for example into separate MIDI files) under a later decision.
- A folder is not a single file; an archive export will cover sending projects to others.
- Revisit if the atomic save procedure fails a random-kill test on any supported system, or if
  save and load cost for large projects cannot be brought within the interactive budgets.
