# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 The handuPHASE contributors
"""Tests for the owner's session scripts in tools/sessions (Windows PowerShell only).

Nothing here starts the application or touches an audio device: every case stops at the
argument checks, before a session would start anything.

Run with:  python -I -m unittest discover -s tests/tools -p "test_*.py" -v
"""

from __future__ import annotations

import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SESSIONS = REPO / "tools" / "sessions"
POWERSHELL = shutil.which("powershell.exe") if os.name == "nt" else None


def run_session(script: str, *args: str) -> subprocess.CompletedProcess[str]:
    env = {k: v for k, v in os.environ.items()
           if k not in ("HP_SESSION_ANSWERS", "HP_ALLOW_EXCLUSIVE_TEST")}
    return subprocess.run([POWERSHELL, "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                           "-File", str(SESSIONS / script), *args],
                          capture_output=True, text=True, env=env, stdin=subprocess.DEVNULL,
                          timeout=120, check=False)


@unittest.skipUnless(POWERSHELL, "needs Windows PowerShell")
class UiFrameSessionScales(unittest.TestCase):
    """run-all passes the UI scales as one comma-separated argument through powershell -File."""

    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory(prefix="hp-sessions-")
        self.tmp = Path(self._tmp.name)
        # An application that does not exist: the session stops before it starts anything.
        self.app = str(self.tmp / "missing" / "handuphase.exe")

    def tearDown(self) -> None:
        self._tmp.cleanup()

    def test_three_scales_in_one_argument(self) -> None:
        r = run_session("ui-frame-session.ps1", "-App", self.app, "-Out", str(self.tmp / "out"),
                        "-Seconds", "20", "-Scales", "1.0,1.5,2.0")
        out = r.stdout + r.stderr
        self.assertNotIn("positional parameter", out)
        self.assertIn("scales:      1.0, 1.5, 2.0", out)
        # Stopped at the missing application (exit code 2), after the scales were accepted.
        self.assertEqual(r.returncode, 2, out)
        self.assertIn("handuphase", out)

    def test_each_scale_is_checked(self) -> None:
        r = run_session("ui-frame-session.ps1", "-App", self.app, "-Scales", "1.0,1.5,9")
        out = r.stdout + r.stderr
        self.assertEqual(r.returncode, 2, out)
        self.assertIn("not a scale factor from 0.5 to 4: '9'", out)


if __name__ == "__main__":
    unittest.main()
