# Privacy

## The offline promise

handuPHASE works fully offline, except for an optional update check that is off unless you turn it
on.

- There is no telemetry, no usage statistics and no analytics.
- There is no account and no sign-in.
- Crash reports stay on your machine. handuPHASE never uploads them; you decide whether to share
  one, and the report has your home directory and account name removed.
- Your projects, recordings and settings stay on your machine.
- With the update check off, handuPHASE makes no network connections. This is tested by
  monitoring the network traffic of a scripted session on a clean installation.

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

**Before release.** The exact request is captured on a test machine and documented here before the
first release that contains the check. Any change to the default, the frequency, the request or
the server is a new decision and is described on this page.
