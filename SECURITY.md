# Security policy

## Supported versions

None yet. handuPHASE is pre-alpha and has no releases. Security fixes are made on the `main`
branch only.

## Reporting a vulnerability

Please report security problems privately. Do not open a public issue, pull request or
discussion for them.

Use GitHub private vulnerability reporting: on the repository page, open the **Security** tab and
choose **Report a vulnerability**. The report is visible only to the maintainers until an
advisory is published.

Please include:

- what the problem is and where it is (file, function or component);
- how to reproduce it, ideally with a minimal input file or test case;
- what an attacker could achieve;
- the version or commit, operating system and compiler you used.

Before attaching logs, crash reports or input files, remove personal data: your home directory
path, account name, machine name and anything else that identifies you or others.

## What to expect

This is a volunteer project. We aim to acknowledge a report within 14 days, keep you informed of
progress, and credit you in the advisory unless you prefer otherwise. Please give us a
reasonable time to fix the problem before disclosing it publicly.

## Scope

Third-party plugins are programs from their own authors. They run with your user rights and are
not checked by handuPHASE. Problems inside a third-party plugin should be reported to its author;
problems in how handuPHASE loads, isolates or communicates with plugins are in scope.
