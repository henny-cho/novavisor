import contextlib
import io
import os
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import mock

from novakit.machine import commands
from novakit.machine.regions import NotYet
from novakit.services import steps, surfaces
from novakit.services.workbench import client
from tests.support import run_dirs


class TerminalTest(unittest.TestCase):
    """Whom a terminal command asks, given what runs."""

    def setUp(self):
        self.enterContext(run_dirs.under(Path(self.enterContext(TemporaryDirectory()))))
        self.tail = self.enterContext(mock.patch.object(client, "_tail", return_value=0))
        self.report = self.enterContext(mock.patch.object(client.trace, "report"))
        self.machine = self.enterContext(mock.patch.object(steps, "Machine"))
        self.carry_out = self.enterContext(mock.patch.object(steps, "carry_out", return_value=("ok", "")))

    def opened(self, *, age: int, port: int | None = None, machine: bool = True, driven: bool = True) -> surfaces.Surfaces:
        """One live run, last changed `age` seconds before the youngest could be."""
        run = self.enterContext(surfaces.open_surfaces(driven=driven))
        if port is not None:
            run.port_path.write_text(f"{port}\n")
        if machine:
            run.shm_path.touch()
        os.utime(run.directory, (1000 - age, 1000 - age))
        return run

    def said(self, ask, *args) -> tuple[int, str, str]:
        with contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(io.StringIO()) as err:
            return ask(*args), out.getvalue(), err.getvalue()

    def test_a_trace_is_the_bridges_where_one_has_the_machine(self):
        self.opened(age=2, port=8790)
        self.opened(age=1)  # a verification, begun since
        self.opened(age=0, port=8791, machine=False)
        self.assertEqual(self.said(client.show, 40, True, 5.0), (0, "", ""))
        self.tail.assert_called_once_with(8790, 5.0, 40, True)
        self.report.assert_not_called()

    def test_a_trace_is_the_rings_own_where_no_bridge_has_the_machine(self):
        run = self.opened(age=1, driven=False)
        self.opened(age=0, port=8790, machine=False)
        self.assertEqual(self.said(client.show, 40, False, 5.0), (0, "", ""))
        self.assertEqual((self.report.call_args.args[0], self.report.call_args.args[-1]), (run.shm_path, 40))
        code, _, err = self.said(client.show, 40, True, 5.0)
        self.assertEqual(code, 0)
        self.assertIn("--follow needs a bridge", err)

    def test_a_machine_without_rings_is_said_and_not_a_traceback(self):
        self.opened(age=0, driven=False)
        self.report.side_effect = NotYet("no trace region yet")
        self.assertEqual(self.said(client.show, 40, False, 5.0), (1, "", "[workbench] trace: no trace region yet\n"))

    def test_a_trace_is_a_bridges_history_once_its_machine_ended(self):
        self.opened(age=0, port=8790, machine=False)
        self.said(client.show, 40, False, 5.0)
        self.tail.assert_called_once_with(8790, 5.0, 40, False)

    def test_nothing_running_is_a_failure_that_says_so(self):
        for ask, args in ((client.show, (40, False, 5.0)), (client.issue, ("stop 1", 1.0))):
            with self.subTest(ask=ask.__name__):
                code, out, err = self.said(ask, *args)
                self.assertEqual((code, out), (1, ""))
                self.assertIn("is running (nova", err)

    def test_a_command_goes_to_the_machine_its_opener_leaves_to_others(self):
        mine = self.opened(age=2, driven=False)
        self.opened(age=1, port=8790)
        self.opened(age=0)  # a verification
        self.assertEqual(self.said(client.issue, "stop 1", 1.0)[0], 0)
        self.machine.assert_called_once_with(mine)

    def test_a_machine_its_opener_drives_takes_no_command(self):
        self.opened(age=1, port=8790)
        self.opened(age=0)
        code, _, err = self.said(client.issue, "stop 1", 1.0)
        self.assertEqual(code, 1)
        self.assertIn("a bridge's is driven from its page", err)
        self.carry_out.assert_not_called()

    def test_a_command_that_was_not_taken_fails_and_says_why(self):
        self.opened(age=0, driven=False)
        self.carry_out.return_value = ("", "stop takes 1 argument(s), not 0")
        self.assertEqual(self.said(client.issue, "stop", 1.0), (1, "", "[command] stop takes 1 argument(s), not 0\n"))

    def test_a_command_ends_with_the_machines_own_verdict(self):
        self.opened(age=0, driven=False)
        for answer, number in commands.RESULTS.items():
            with self.subTest(answer=answer):
                self.carry_out.return_value = (answer, f"stop 1 -> {answer}")
                code, out, err = self.said(client.issue, "stop 1", 1.0)
                self.assertEqual(code, number)
                self.assertEqual(err if number else out, f"[command] stop 1 -> {answer}\n")
        self.assertEqual(self.machine.return_value.close.call_count, len(commands.RESULTS))


if __name__ == "__main__":
    unittest.main()
