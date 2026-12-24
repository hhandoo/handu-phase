# ADR 0010: Project licence

## Status

Accepted as working decision 2026-12-24. Whether to add a licence exception for plugins is not
decided; it will be settled before outside contributions are merged.

## Context

handuPHASE is free and open-source software distributed as binary installers with published
source. Its planned inputs include LGPL-licensed Qt modules and permissively licensed SDKs and
libraries, and it must be able to host third-party plugins. The licence and the contribution
rules have to be in place from the first public commit, because file headers and sign-offs start
there.

## Decision

1. The application is licensed **GPL-3.0-or-later**.
2. The engine, DSP and model libraries stay free of copyleft-only dependencies, so that the core
   remains reusable and parts of it could be offered under other terms later.
3. Separable artefacts that others should be free to implement (the project file-format
   specification and schema, a remote-control protocol, plugin helper headers) may be published
   under a permissive licence by a later decision.
4. Contributions are accepted under the **Developer Certificate of Origin**: every commit carries a
   `Signed-off-by` line. No contributor licence agreement is required.
5. **REUSE**-style licence information from the first commit: an SPDX header in every source file,
   `REUSE.toml` for files that cannot carry a header, and licence texts under `LICENSES/`.
6. A dependency deny-list keeps out GPL-2.0-only code, commercial-only or GPL-only Qt modules and
   anything without a known licence.
7. Releases ship the licence texts and notices generated from the dependency list, and the
   corresponding source, including the exact Qt sources, is published next to each release. The
   installer shows the licence without adding terms.

## Consequences

- Forks and redistributed builds stay free software.
- The LGPL Qt modules and permissive inputs fit inside a GPL-3.0-or-later work.
- Proprietary reuse of the application is not possible; reuse of separable artefacts may be,
  depending on item 3.
- Revisit if a plugin exception is adopted, if a planned input turns out to be incompatible, or
  if the project chooses a different licence for the core libraries.
