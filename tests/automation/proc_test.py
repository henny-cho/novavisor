"""What a command prints on the way to its result, and the result."""

from __future__ import annotations

import sys
import unittest

from novakit.core import proc

SCRIPT = """
import subprocess, sys
from novakit.core import proc
with proc.progress():
    print("building")
    subprocess.run([sys.executable, "-c", "print('a child building')"])
print("result")
"""


class ProgressTest(unittest.TestCase):
    def test_only_the_result_is_left_on_stdout(self):
        done = proc.run([sys.executable, "-c", SCRIPT], capture=True)
        self.assertEqual(done.stdout, "result\n")
        self.assertLessEqual({"building", "a child building"}, set(done.stderr.splitlines()))


if __name__ == "__main__":
    unittest.main()
