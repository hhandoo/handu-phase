# Architecture decision records

Each record states one decision, why it was made and what follows from it. Records are short on
purpose: they say what was decided, not every option that was considered.

Status values:

- **Accepted as working decision:** the project builds on this decision now. It can be revisited
  when the stated conditions change; a revision is recorded in the same file.
- **Proposed:** the direction is written down, but part of it still needs a decision. Code may
  be prepared for it, but nothing depends on it being final.

| Record | Title | Status |
|---|---|---|
| [0001](0001-ui-framework.md) | UI framework | Accepted as working decision |
| [0002](0002-audio-engine-and-backend-abstraction.md) | Audio engine and back-end abstraction | Accepted as working decision |
| [0003](0003-windows-audio-and-midi-backends.md) | Windows audio and MIDI back ends | Accepted as working decision |
| [0004](0004-plugin-formats-and-hosting.md) | Plugin formats and hosting | Accepted as working decision |
| [0005](0005-plugin-process-isolation.md) | Plugin process isolation | Proposed |
| [0006](0006-project-format-and-storage.md) | Project format and storage | Accepted as working decision |
| [0007](0007-threading-and-realtime-model.md) | Threading and real-time model | Accepted as working decision |
| [0008](0008-build-and-dependency-management.md) | Build system and dependency management | Accepted as working decision |
| [0009](0009-testing-and-ci.md) | Testing and CI | Accepted as working decision |
| [0010](0010-project-licence.md) | Project licence | Accepted as working decision |
| [0011](0011-windows-platform-baseline.md) | Windows platform baseline | Accepted as working decision |
| [0012](0012-update-check.md) | Update check | Accepted as working decision |
| [0013](0013-security-baseline.md) | Security baseline | Accepted as working decision |

New records use the next free number and the same sections: Status, Context, Decision,
Consequences.
