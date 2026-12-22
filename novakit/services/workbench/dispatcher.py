"""Uplink request dispatching and query lifecycle management.

Handles uplink frame parsing, preconditions, query concurrency slotting,
and cancellation semantics for the workbench wire protocol.
"""

from __future__ import annotations

from collections.abc import Callable, Coroutine
from dataclasses import dataclass
from enum import StrEnum

from .protocol import Phase, ProtocolError, Topic, UplinkError, parse_uplink


class Needs(StrEnum):
    """What a handler must be given before it can act, and what the
    reader is told when it is not there.
    """

    NOTHING = ""
    MACHINE = "this is a replay; there is no machine to drive"
    RUNNING = "session is {phase}"
    REPLAY = "only a replay can be moved in time"

    def unmet(self, phase: Phase) -> str | None:
        """Why a handler that needs this cannot act on a session in `phase`, or None."""
        met = {
            Needs.NOTHING: True,
            Needs.MACHINE: phase is not Phase.REPLAY,
            Needs.RUNNING: phase is Phase.RUNNING,
            Needs.REPLAY: phase is Phase.REPLAY,
        }[self]
        return None if met else self.value.format(phase=phase.value)


@dataclass(frozen=True)
class Handler:
    """One uplink topic: what answers it, and what it needs to."""

    topic: Topic
    call: Callable[[Request], object]
    needs: Needs = Needs.NOTHING
    query: bool = False


@dataclass(frozen=True)
class Request:
    """One identified uplink and the connection that owns its reply."""

    connection: object
    topic: Topic
    data: dict
    request_id: str


@dataclass
class QuerySlot:
    """The running question and the only newer one worth retaining."""

    active: Request
    replacement: Request | None = None


class QueryRejected(ValueError):
    """A valid question the bridge cannot answer."""


class QueryCancelled(RuntimeError):
    """A question whose run disappeared while its answer was built."""


class Dispatcher:
    """Routes each uplink to its handler and holds the questions still being answered, per client and topic."""

    def __init__(
        self,
        handlers: tuple[Handler, ...],
        *,
        phase: Callable[[], Phase],
        is_live: Callable[[Request], bool],
        reject: Callable[[str, str | None], None],
        cancel: Callable[[Request, str], None],
        spawn: Callable[[Coroutine], None],
    ) -> None:
        self._handlers = {handler.topic: handler for handler in handlers}
        self._phase = phase
        self._is_live = is_live
        self._reject = reject
        self._cancel = cancel
        self._spawn = spawn
        self._queries: dict[tuple[object, Topic], QuerySlot] = {}

    def forget(self, connection: object) -> None:
        """Drop what a client that left was still asking."""
        for key in [key for key in self._queries if key[0] is connection]:
            del self._queries[key]

    def handle(self, message: str | bytes, connection: object) -> None:
        """Answer one uplink or say why not; raises `ProtocolError` for a message that is not one."""
        if isinstance(message, bytes):
            try:
                message = message.decode("utf-8")
            except UnicodeDecodeError as error:
                raise ProtocolError(f"uplink must be UTF-8: {error}") from error
        try:
            uplink = parse_uplink(message, frozenset(self._handlers))
        except UplinkError as error:
            self._reject(str(error), error.request_id)
            return
        handler = self._handlers[uplink.topic]
        request = Request(connection, uplink.topic, uplink.data, uplink.request_id)
        reason = handler.needs.unmet(self._phase())
        if reason is not None:
            self._refuse(request, reason)
        elif handler.query:
            self._schedule(handler, request)
        else:
            try:
                handler.call(request)
            except Exception as error:
                self._refuse(request, str(error))

    def _refuse(self, request: Request, reason: str) -> None:
        self._reject(f"{request.topic.value}: {reason}", request.request_id)

    def _schedule(self, handler: Handler, request: Request) -> None:
        slot = self._queries.get((request.connection, request.topic))
        if slot is None:
            self._ask(handler, request)
            return
        if slot.replacement is not None:
            self._refuse(slot.replacement, "superseded by a newer request")
        slot.replacement = request

    def _ask(self, handler: Handler, request: Request) -> None:
        self._queries[request.connection, request.topic] = QuerySlot(request)
        self._spawn(self._run_query(handler, request))

    async def _run_query(self, handler: Handler, request: Request) -> None:
        try:
            await handler.call(request)
        except QueryCancelled as error:
            if self._is_live(request):
                self._cancel(request, str(error))
        except Exception as error:
            if self._is_live(request):
                told = str(error) if isinstance(error, QueryRejected) else f"internal failure: {error}"
                self._refuse(request, told)
        finally:
            self._finish(handler, request)

    def _finish(self, handler: Handler, request: Request) -> None:
        key = (request.connection, request.topic)
        slot = self._queries.get(key)
        if slot is None or slot.active is not request:
            return
        del self._queries[key]
        if slot.replacement is not None and self._is_live(slot.replacement):
            self._ask(handler, slot.replacement)
