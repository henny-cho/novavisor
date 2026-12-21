"""Repository root for the suite; `novakit` is imported from here, not installed.

Discovery must take the repository as its top level, so the runner puts it on the path:

    python -m unittest discover -s tests -t . -p '*_test.py'   # `nova test`
    python -m unittest tests.workbench.session_test            # one module

unittest skips a group directory without `__init__.py` silently, so every group has one.
"""

from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
