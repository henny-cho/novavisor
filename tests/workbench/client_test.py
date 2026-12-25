import contextlib
import io
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest import mock

from novakit.machine import commands
from novakit.services import steps, surfaces
from novakit.services.workbench import client


class TerminalTest(unittest.TestCase):
    """Whom a terminal command asks, given what runs."""

    def setUp(self):
        self.live = surfaces.Surfaces(Path(self.enterContext(TemporaryDirectory())))
        self.live.port_path.write_text("8790\n")
        self.runs(bridge=False, machine=False)
        self.tail = self.enterContext(mock.patch.object(client, "_tail", return_value=0))
        self.report = self.enterContext(mock.patch.object(client.trace, "report", return_value=0))
        self.machine = self.enterContext(mock.patch.object(steps, "Machine")).return_value
        self.carry_out = self.enterContext(mock.patch.object(steps, "carry_out"))

    def runs(self, *, bridge: bool, machine: bool) -> None:
        for name, there in (("bridged", bridge), ("machine", machine)):
            self.enterContext(mock.patch.object(surfaces, name, return_value=self.live if there else None))

    def said(self, ask, *args) -> tuple[int, str, str]:
        with contextlib.redirect_stdout(io.StringIO()) as out, contextlib.redirect_stderr(io.StringIO()) as err:
            return ask(*args), out.getvalue(), err.getvalue()

    def test_a_trace_is_the_bridges_where_one_runs(self):
        self.runs(bridge=True, machine=True)
        self.assertEqual(self.said(client.show, 40, True, 5.0), (0, "", ""))
        self.tail.assert_called_once_with(8790, 5.0, 40, True)
        self.report.assert_not_called()

    def test_a_trace_is_the_rings_own_where_only_a_machine_runs(self):
        self.runs(bridge=False, machine=True)
        self.assertEqual(self.said(client.show, 40, False, 5.0), (0, "", ""))
        self.assertEqual((self.report.call_args.args[0], self.report.call_args.args[-1]), (self.live.shm_path, 40))
        code, _, err = self.said(client.show, 40, True, 5.0)
        self.assertEqual(code, 0)
        self.assertIn("--follow needs a running bridge", err)

    def test_nothing_running_is_a_failure_that_says_so(self):
        for ask, args in ((client.show, (40, False, 5.0)), (client.issue, ("stop 1", 1.0))):
            with self.subTest(ask=ask.__name__):
                code, out, err = self.said(ask, *args)
                self.assertEqual((code, out), (1, ""))
                self.assertIn("is running (nova", err)

    def test_a_command_is_refused_while_a_bridge_writes_the_ring(self):
        self.runs(bridge=True, machine=True)
        code, _, err = self.said(client.issue, "stop 1", 1.0)
        self.assertEqual(code, 1)
        self.assertIn("a bridge is running", err)
        self.carry_out.assert_not_called()

    def test_a_command_ends_with_the_machines_own_verdict(self):
        self.runs(bridge=False, machine=True)
        for answer, number in commands.RESULTS.items():
            with self.subTest(answer=answer):
                self.carry_out.return_value = (answer, f"stop 1 -> {answer}")
                code, out, err = self.said(client.issue, "stop 1", 1.0)
                self.assertEqual(code, number)
                self.assertEqual(err if number else out, f"[command] stop 1 -> {answer}\n")
        self.assertEqual(self.machine.close.call_count, len(commands.RESULTS))


if __name__ == "__main__":
    unittest.main()
