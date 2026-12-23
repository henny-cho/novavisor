"""What the session is, moved only by its own transitions, and what it lets a client ask for."""

from __future__ import annotations

import unittest

from novakit.services.workbench.protocol import LifeEvent, Phase
from novakit.services.workbench.state import Act, Hold, Machine, SessionState, refusal

RUNNING = SessionState(Phase.RUNNING, machine=Machine(run_id=3))


class TransitionTest(unittest.TestCase):
    def test_leaving_a_phase_leaves_the_machine_neither_at_rest_nor_held(self):
        stopped = RUNNING.heard(LifeEvent.BOOTED, {}).resting("trap").held(Hold("run"))
        for phase in Phase:
            machine = stopped.entered(phase).machine
            self.assertEqual((machine.rest, machine.hold), (None, None), phase)
            self.assertEqual((machine.run_id, machine.booted), (3, True), "what it said outlives it")

    def test_only_a_running_session_has_a_machine_to_rest(self):
        for phase in Phase:
            rest = SessionState(phase).resting("trap").machine.rest
            self.assertEqual(rest, "trap" if phase is Phase.RUNNING else None, phase)

    def test_guests_that_ended_stay_ended_through_a_stop_and_a_resume(self):
        ended = RUNNING.heard(LifeEvent.HALTED, {})
        self.assertTrue(ended.resting("").resting(None).machine.halted)

    def test_the_next_machine_starts_from_nothing(self):
        said = RUNNING.heard(LifeEvent.PANIC, {"message": "PANIC here"}).heard(LifeEvent.BOOTED, {})
        self.assertEqual(said.machine.panic, "PANIC here")
        self.assertEqual(said.launched(Phase.VERIFYING), SessionState(Phase.VERIFYING, machine=Machine(run_id=4)))

    def test_a_line_that_says_nothing_of_the_state_changes_nothing(self):
        self.assertIs(RUNNING.heard(LifeEvent.DEMO_EXIT, {"code": 0}), RUNNING)

    def test_two_holds_of_one_command_are_two_holds(self):
        self.assertNotEqual(RUNNING.held(Hold("run")), RUNNING.held(Hold("run")))


class ActTest(unittest.TestCase):
    """The whole rule, state by state: the bridge refuses by it and the page offers its controls by it."""

    HELD = Hold("run")
    ALLOWED = (
        # state                                          what may be asked of it
        (SessionState(Phase.IDLE),                       {"launch", "stop"}),
        (SessionState(Phase.EXITED, code=0),             {"launch", "stop"}),
        (SessionState(Phase.FAILED),                     {"launch", "stop"}),
        (SessionState(Phase.BUILDING),                   {"stop"}),
        (SessionState(Phase.VERIFYING),                  {"stop"}),
        (RUNNING,                                        {"launch", "stop", "input", "inspect", "advance"}),
        (RUNNING.held(HELD),                             {"launch", "stop", "input", "abort"}),
        (RUNNING.resting("trap"),                        {"launch", "stop", "inspect", "advance"}),
        (RUNNING.resting(""),                            {"launch", "stop", "inspect", "advance"}),
        (RUNNING.resting("trap").held(HELD),             {"launch", "stop", "abort"}),
        (RUNNING.heard(LifeEvent.HALTED, {}),            {"launch", "stop", "input", "inspect", "advance"}),
        (SessionState(Phase.REPLAY),                     {"seek"}),
    )

    def test_what_each_state_lets_a_client_ask_for(self):
        for state, allowed in self.ALLOWED:
            with self.subTest(phase=state.phase, rest=state.machine.rest, held=state.machine.hold is not None):
                self.assertEqual({act.value for act in Act if refusal(state, act) is None}, allowed)
                self.assertEqual(set(state.as_dict()["can"]), allowed, "the page is told another rule")
        self.assertEqual({state.phase for state, _ in self.ALLOWED}, set(Phase))

    def test_a_refusal_says_what_stands_in_the_way(self):
        held = RUNNING.held(Hold("run"))
        self.assertEqual(refusal(held, Act.ADVANCE), "inspection in progress: run")
        self.assertEqual(refusal(RUNNING.resting(""), Act.INPUT), "machine is paused")
        self.assertEqual(refusal(SessionState(Phase.EXITED), Act.INPUT), "session is exited")
        self.assertIn("replay", refusal(SessionState(Phase.REPLAY), Act.STOP))


if __name__ == "__main__":
    unittest.main()
