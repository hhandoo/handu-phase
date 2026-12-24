# ADR 0012: Update check

## Status

Accepted as working decision 2026-12-24. The user-facing wording will be reviewed again before
the first release that contains the check.

## Context

handuPHASE works offline. The only network feature it may have is a check that tells the user a
newer version has been published on the project's GitHub releases page. There is no telemetry,
no account and no crash upload. Any request to a server reveals at least the user's IP address
and the time of the request to that server, so the check has to be optional, minimal and easy to
understand.

## Decision

1. **Off by default.** At first start the user is asked one neutral question with two equal
   choices ("Turn on" / "Leave off") and nothing pre-selected. The same switch is in the settings,
   and turning it off takes effect immediately.
2. **Manual paths:** "Check now" sends one request even when automatic checks are off; "Open
   releases page" opens the user's browser and makes no request from the application.
3. **Frequency:** while enabled, at most once per application start and at most once a day. No
   background service, no timer, no check while the application is closed, no retry loop.
4. **Endpoint:** one fixed HTTPS address for the project's latest release on `api.github.com`.
   Redirects are followed only within the same fixed hosts.
5. **Request:** a single unauthenticated GET with no query string, no cookies, no tokens, no
   installation or user identifier, no version, operating system, architecture, locale or
   settings. The application writes every header itself with a constant value (`User-Agent:
   handuPHASE` plus the `Accept` value the API needs) and replaces any default from the toolkit or
   the system that would leak language or similar details. The real request is captured and documented before release.
6. **Transport:** the HTTP and TLS implementation that ships with the operating system (on
   Windows: WinHTTP, which uses Schannel), wrapped in a narrow `UpdateProbe` interface. Certificate
   and host-name checks keep their default behaviour and cannot be switched off. Other platforms choose their stack when they are ported.
7. **Threading:** the check runs on a background thread once start-up has finished, bounded by a
   connection timeout and an overall timeout. The scanner, the plugin host and the renderer never
   perform it. A failed automatic check is silent apart from a local log
   line.
8. **Response:** treated as untrusted input, parsed strictly with a small size limit. Only a
   strictly validated version tag is used. No text, HTML or URL from the response is displayed or
   opened; the "View release" button opens a link that the application assembles itself from the
   known repository address plus the validated tag.
9. **Notice only.** The application never downloads or runs anything because of the check. Any
   automatic update feature would need a new decision, a new threat review and a new privacy
   review.
10. **Local state:** the machine keeps two values, when the most recent check happened and which
    version it reported, and nothing else.

## Consequences

- With the check off, handuPHASE makes no network connections at all; this is tested on a clean
  installation.
- Many users may never enable the check and may learn about new versions later.
- Little attack surface is added: one fixed host, one strictly parsed field, no downloads.
- The user-facing description is in [privacy.md](../privacy.md).
- Revisit on any change to the default, frequency, request content or endpoint.
