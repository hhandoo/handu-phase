# ADR 0004: Plugin formats and hosting

## Status

Accepted as working decision 2026-12-24.

## Context

Hosting third-party plugins is a core use case, and built-in processors should use the same
public interface as third-party ones. Parameter changes and note events must be sample-accurate,
and plugin state must survive byte for byte, including when a plugin is missing on the machine
that opens the project.

## Decision

1. **Internal interface** `hp::PluginInstance`, modelled on CLAP: activation with sample rate and
   maximum block size; a process call with audio buffers, input and output event lists with
   sample offsets (notes, note expression, parameter changes) and transport; latency and tail;
   state save and load as opaque bytes; parameter metadata; and an editor that attaches to a
   native parent window or opens its own top-level window.
2. **CLAP is the first format**, through a direct adapter. Its thread-check and thread-pool
   extensions map to the engine's worker threads.
3. **Further formats** are added later as separate adapters, each with its own decision record
   once its licence and trademark terms have been reviewed.
4. **Placeholder node:** a missing plugin is replaced by a node that keeps the state bytes and the
   channel layout, outputs silence and reports zero latency. Its state is saved back unchanged.
5. **Scanner** in a helper process without a UI toolkit:
   - started from a worker thread, never from the UI thread;
   - "in progress" marks attribute crashes; heartbeats and a kill timeout detect hangs;
   - static metadata files shipped with a plugin are read before the plugin is loaded, where a
     format provides them;
   - everything the scanner reports is untrusted: bounded in size, checked against a schema and
     parsed without exceptions;
   - results are cached by a content fingerprint computed by the application, and re-checked
     before a cached plugin is loaded, so unchanged folders are not rescanned one process per
     file.
6. **Loading:** every process restricts the DLL search path first; plugins load only by absolute
   path, with their own folder and the system folders as the only search locations for their
   dependencies (ADR 0013).
7. **`CLAP_PATH`:** honoured as the CLAP specification asks. The plugin settings show each search
   root and where it came from, and the user can turn the environment variable off.
8. **Built-in processors** are built as CLAP plugins against the same adapter and are tested by a
   conformance suite in CI.
9. **Naming:** no third-party format or driver trademark appears in any product or component
   name.

## Consequences

- Every feature of each format is reachable, but each format needs its own adapter to maintain.
- Sample-accurate events and opaque state are part of the interface from the start.
- The scanner protects the application from crashes and hangs during discovery; running plugins
  is covered by ADR 0005.
- Revisit if CLAP coverage among the plugins users need is too thin for the first release (pull
  another format forward), or if a format's terms impose conditions the project cannot meet.
