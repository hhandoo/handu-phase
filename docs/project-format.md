# Project format

This page describes the project bundle as implemented in `src/core/project` (library
`hp::project`) and the platform file-system layers. The decisions behind it are in
[ADR 0006](adr/0006-project-format-and-storage.md). The format is not yet declared stable:
names and members may still change, and every change before that point is made without a
migration.

## Bundle layout

| Path | Contents |
|---|---|
| `project.hdp.json` | The canonical document |
| `media/recorded/`, `media/imported/` | Audio referenced by the document |
| `state/<sha256>.bin` | Plugin state above the inline threshold, named by its SHA-256 |
| `backups/project-NNNNNN.hdp.json` | The previous document, one per save (the newest 10 are kept) |
| `snapshots/autosave-NNNNNN.hdp.json` | Autosave snapshots |
| `snapshots/session.json` | Present while a session has the project open; left behind by a crash |
| `snapshots/recovery.json` | Present while a recovery is being applied |
| `renders/` | Rendered output |
| `cache/` | Rebuildable data; safe to delete |
| `.lock` | Created exclusively by the session that has the project open; left behind by a crash |

Temporary files are named `<target>.tmp-<16 hex digits>` next to their target.

Backups and snapshots are numbered series (6 to 18 digits: exactly 6, or more without a leading
zero, so no two names share a number). The next number is one above the highest number any entry
of that name form uses, whatever its kind, so a folder or link planted at a number cannot block
saving; names that are not of the form are ignored and never removed.
If the highest number is the 18-digit maximum, the series' files are first renamed, oldest first,
to 1, 2, 3, ..., which keeps their order even if a crash interrupts it.

## Document

The document is canonical JSON: two-space indentation, a final newline, no carriage returns,
members in schema order followed by unknown members in their original order, UTF-8 without
escaping, and numbers in the shortest form that reads back to the same value, independent of the
C locale.

```
{
  "format": "handuphase.project",
  "schema": 1,
  "minReader": 1,
  "writer": "handuPHASE 0.0.0",
  "project": {
    "id": "...", "name": "...", "sampleRate": 48000, "ticksPerQuarter": 960,
    "tempo": { "bpm": 120.0, "numerator": 4, "denominator": 4 },
    "media": [ ... ],
    "tracks": [ ... ]
  }
}
```

- **Header.** A document whose `minReader` is newer than this build is refused. A document whose
  `schema` is newer but whose `minReader` this build satisfies opens read-only.
- **Entities** (tracks, clips, plugin slots, automation lanes, media references) have stable IDs
  of 1 to 64 characters from `A-Z a-z 0-9 _ -`, unique within the project.
- **Time.** Musical time is in integer ticks. Sample positions (`lengthSamples`, `sourceOffset`)
  are decimal strings, because they can exceed the integers that every JSON reader handles
  exactly.
- **Tracks** are `audio`, `instrument` or `bus`. A track may route its output to a bus; loops are
  rejected. Audio tracks hold audio clips, instrument tracks MIDI clips.
- **Plugin state** is `none`, `inline` (base64 with its size and SHA-256) or `file` (in `state/`,
  with its size and SHA-256). State above 64 KiB is stored as a file. Inline state is kept as the
  stored text and never re-encoded.
- **Forward compatibility.** Unknown members of any object are kept and written back. Tracks and
  clips of a kind this build does not know are kept whole and written back unchanged.

## Limits

A project is untrusted input. Before any model object exists, the decoder enforces limits on
document size, nesting depth (64), string length, array length, members per object, the total
number of values and an estimate of the memory the decoded tree needs. It rejects duplicate
keys, invalid UTF-8, integers outside 64 bits and non-finite numbers. Validation then checks
counts against the product maxima, references, routing and time ranges in linear time with
overflow-checked arithmetic.

The limits are derived from one set of product maxima (`hp/project/limits.hpp`). **The values are
provisional working values**, chosen to be generous for a desktop project; they will be revised
when the product's own targets are fixed.

| Maximum | Value |
|---|---|
| Tracks | 1,024 |
| Clips (whole project) | 100,000 |
| Notes (whole project) | 1,000,000 |
| Automation points (whole project) | 1,000,000 |
| Automation lanes (whole project) | 8,192 |
| Media references | 20,000 |
| Plugin slots per track | 64 |
| Document size | 128 MiB |
| Timeline end | 2^40 ticks |
| Media length | 2^40 sample frames |
| Name length | 1,024 bytes |
| Path length | 4,096 bytes |
| Inline plugin state | 64 KiB |
| One state file | 1 GiB |

## Paths

Paths stored in the document are relative to the bundle, use `/` and must pass
`validate_bundle_path()`: no empty, `.` or `..` components, no absolute or drive forms, none of
`\ : * ? " < > |`, no control characters, no trailing dot or space and no leading space in a
component, no Windows device names (`CON`, `NUL`, `COM1`, ... with or without an extension) and no
8.3 short-name aliases (`NAME~1`). The same rules apply on every operating system, so a bundle
stays valid when it moves between them. New names are made unique without regard to case.
Unicode normalisation of names (ADR 0006, item 7) is deferred. Names are compared byte for byte,
apart from ASCII case folding. A portable NFC implementation needs the Unicode composition
tables, which would be a new dependency or a generated data file; using the Windows
`NormalizeString()` alone would make the same name valid or unique on one system and not on
another, which the rules above exist to prevent. No code creates bundle names from user text yet;
normalisation will be added together with the first code that does (media import), with one
implementation used on every system.

External media (`"location": "external"`) store the absolute path on the machine that saved the
project and a hint relative to the project folder. Both come from an untrusted document, so
`validate_external_path()` and `validate_path_hint()` restrict them to forms that name an ordinary
local file:

- the path is absolute: POSIX (`/srv/audio/b.wav`) or a Windows drive path (`C:\a\b.wav`,
  `C:/a/b.wav`); `/` and `\` both separate components;
- no UNC or namespace prefix (`\\server\share`, `//server`, `\\?\`, `\\.\`), no drive-relative
  form (`C:a`), no path rooted without a drive (`\a`), no `/dev`, `/proc` or `/sys`, no
  automounter folder (`/net`, `/Network`), in any ASCII case;
- no empty, `.` or `..` component, no control characters, no Windows device names; in drive paths
  also none of `: * ? " < > |` and no trailing dot or space;
- the hint is empty or zero or more leading `..` components followed by a valid bundle path.

A document that breaks these rules does not load. The rules are the same on every system; code
that resolves an external reference first checks it with `validate_external_path_on()` for its
own system, which refuses the form that names something else there (on Windows a `/a` path is
rooted on the current drive; on POSIX `C:/a` is relative). It must still open the file as a
regular file and check it against the stored size and digest: the text of a path cannot show
every network or device mount.

## File-system layer

All bundle access goes through `hp::project::IBundleFileSystem`. The platform layers implement
it (`hp::platform_fs`):

- **Windows** (`src/platform/win/src/bundle_fs.cpp`): every folder on the way to a file is opened
  with `FILE_FLAG_OPEN_REPARSE_POINT` and checked, so junctions, symbolic links and other reparse
  points are refused, and the folders are held open so they cannot be swapped during the
  operation. The final path of the bundle folder is checked against the folder that was opened.
- **POSIX** (`src/platform/posix/src/bundle_fs.cpp`): files are opened relative to a folder
  descriptor with `openat()` and `O_NOFOLLOW`, one component at a time.

AtomicFile writes a new temporary file created exclusively under a random name, flushes it, and
replaces the target: `MoveFileExW` with `MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH` on
Windows, `rename()` followed by `fsync()` of the folder on POSIX. Files are never written in
place, so a hard link from outside the bundle never sees a change.

## Save and recovery

A save writes, in order: new plugin state files; a copy of the current document into `backups/`;
the new document through AtomicFile; then removes the oldest backups. A crash at any point
leaves the previous or the new document.

Opening a project (steps 1 and 2 change the bundle, so they run only while the caller holds the
bundle lock, passed as `OpenOptions::lock_owner`; without it a temporary file may belong to a
save in another session, and the open reports `lock_not_held` and changes nothing; a lock left
behind by a crashed session is replaced with `take_over_lock()` once the caller has decided it is
stale, for example on the user's confirmation):

1. If the document loads, stale temporary files are removed.
2. If the document is missing, one complete temporary document is renamed into place, or else
   the newest backup that loads is restored.
3. A document this build cannot read because it is newer is left untouched.
4. A damaged document, or several complete temporary documents, are never replaced
   automatically: the caller asks the user, and `restore_document()` (which also needs the
   lock) moves the damaged document aside as `project.hdp.json.damaged-N` before restoring the
   chosen candidate. It first puts the candidate in a complete temporary document, so a crash
   while the document is aside leaves that file for step 2 (or, if several exist, for the user
   to choose again).

Autosave writes numbered snapshots from a background thread (`AutosaveWriter`, newest request
wins) on a schedule that waits for unsaved changes (`AutosaveSchedule`). After a crash,
`assess_previous_session()` reports the leftover session marker and the newest snapshot that
loads; `restore_snapshot()` keeps the current document as a backup before replacing it.

## Migrations

Migrations operate on the JSON tree, one schema version per step, and produce a report of what
changed. Schema 1 is the first schema, so the shipped registry has no steps yet; the framework is
tested with test registries.

## Tests

- `tests/core/test_project_*.cpp`: round trips, byte stability, forward compatibility,
  validation, limits, migrations, bundle paths, and save, recovery and autosave on an in-memory
  file system that can simulate a crash after any number of steps.
- `tests/platform/test_bundle_fs.cpp`: the real file system, including a matrix of junctions,
  symbolic links, hard links and path traversal attempts, all created inside a temporary
  folder.
- `tests/kill/`: a child process saves in a loop and is killed at random moments; after every
  kill the document must be the last committed generation or the one being written. ctest runs
  `HP_KILL_TEST_ITERATIONS` kills (default 100); CI runs 1000.
- `tests/fuzz/`: fuzz targets for document loading, the JSON decoder and bundle paths, seeded from
  `tests/fuzz/corpus` (regenerate with `python -I tests/fuzz/make_corpus.py`). Without
  `HP_FUZZ` they run as ctest tests that replay the corpus plus random mutations.
