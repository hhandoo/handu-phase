# Privacy

## The offline promise

handuPHASE works fully offline, except for an optional update check that is off unless you turn it
on.

- There is no telemetry, no usage statistics and no analytics.
- There is no account and no sign-in.
- Crash reports stay on your machine. handuPHASE never uploads them; you decide whether to share
  one, and the report has your home directory and account name removed.
- Your projects, recordings and settings stay on your machine.
- With the update check off, handuPHASE makes no network connections. The release dry run checks
  that the shipped programs open no socket while they run, and the release process adds a packet
  capture of a scripted session on a clean installation ([release.md](release.md)).

**Plugins are outside this promise.** Third-party plugins are software written by other people.
They have the same rights as your user account, handuPHASE does not vet them, and they can open
network connections of their own.

The application does not exist yet; this page describes the design that the code must follow
([ADR 0012](adr/0012-update-check.md), [ADR 0013](adr/0013-security-baseline.md)).

## The update check

The update check only tells you that a newer version has been published. It never downloads or
installs anything.

**Off by default.** On first start handuPHASE asks once whether it should check for new versions,
with two equal buttons and no choice pre-selected. You can change your answer at any time in the
settings; turning the check off takes effect immediately.

**When it runs.** While it is on: at most once each time you start the application and at most once
a day. There is no background service, no timer and nothing runs while the application is closed.
A "Check now" button sends one request on demand, even when automatic checks are off. An "Open
releases page" button opens the releases page in your browser without any request from
handuPHASE.

**What is sent.** One HTTPS request to `api.github.com`, where the project publishes its releases.
The request contains no identifier of you or your installation, no version number, no operating
system, language or settings, no cookies and no tokens. Its headers are fixed: the user agent is
the plain text `handuPHASE`. The version comparison happens on your machine.

**What GitHub sees.** Like any server, GitHub receives your IP address and the time of the request.
GitHub's own privacy statement applies to that. The handuPHASE project receives nothing from the
check.

**What is stored.** On your machine: when the most recent check happened and which version it
reported. Nothing else.

**What is done with the answer.** The response is treated as untrusted. Only a validated version
number is taken from it. No text, link or other content from the response is shown or opened. If
a newer version exists, handuPHASE shows a notice with a button that opens the release page; the
address of that page is built from the project's fixed repository address and the version number.

## The exact request

The update check is part of the application: `src/core/update` holds the version and response
handling, `src/platform/win` the Windows request, and `src/ui` the first-start question, the
settings switch (File > Settings, with "Check now" and "Open releases page") and the notice. A test
records what the Windows code sends to a server on the same machine
([release.md](release.md#the-update-check-request-sec-001-a)). It is exactly one request:

```
GET /repos/hhandoo/handu-phase/releases/latest HTTP/1.1
Connection: Close
Accept: application/vnd.github+json
User-Agent: handuPHASE
Host: api.github.com
```

sent over HTTPS (TLS 1.2 or 1.3, with the operating system's normal certificate checks) to
`api.github.com`, port 443. There is no other header: no language, no compression preference, no
cookies, no credentials, no referrer, no version and no identifier. The request does not use a
proxy and does not look for one, so on a network that only allows Internet access through a proxy
the check fails silently. A redirect is followed only to another address on `api.github.com`
(at most three); any other redirect, an authentication request or an answer larger than 128 KiB
ends the check. The check gives up after 10 seconds without a connection and after 30 seconds in
total, and it runs on its own thread, never in the audio engine, the plugin scanner or the
renderer.

When Windows checks the server's certificate, it may itself contact the certificate authority to
fetch a missing intermediate certificate or revocation information. Those connections come from
the operating system's certificate service, not from handuPHASE, and are documented with the
first capture.

**Stored state.** A small text file, `update-state.txt`, with at most two values: the time of the
most recent check (as a number of seconds) and the newest version it reported. It is replaced
atomically, so an interrupted write leaves the previous file. If it is damaged, it is ignored and
the next check writes a new one. Your answer to the question (on or off) is kept in
`settings.json` in the same folder (the per-user application data folder); if that file is
missing or damaged the check counts as off and the question is asked again at the next start.
Closing the question without choosing also leaves the check off. A failed check writes nothing
but its time to the state file; its log line goes to the application's debug output only.

**Before release.** The request above is recorded against a local test server. Before the first
release that contains the check, the real request and the absence of any other traffic are also
captured on a clean test machine (this needs administrator rights and is listed as blocked in
[release.md](release.md)). Any change to the default, the frequency, the request or the server is
a new decision and is described on this page.
