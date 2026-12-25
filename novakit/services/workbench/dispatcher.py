"""Uplink request dispatching and query lifecycle management.

Handles uplink frame parsing, preconditions, query concurrency slotting,
and cancellation semantics for the workbench wire protocol.
"""

from __future__ import annotations

from collections.abc import Callable, Coroutine
from dataclasses import dataclass

from ...machine.regions import NOT_YET, Refused
from .protocol import Asker, ProtocolError, Topic, UplinkError, parse_uplink
from .state import Act


@dataclass(frozen=True)
class Handler:
    """One uplink topic: what answers it, or raises why not, and what it asks of the session.

    `act` is None for a question about what is already held, and where the request's own data says which act it is.
    """

    topic: Topic
    call: Callable[[Request], object]
    act: Act | None = None
    query: bool = False


@dataclass(frozen=True)
class Request:
    """One identified uplink and whom its answer goes to."""

    asker: Asker
    topic: Topic
    data: dict


@dataclass
class QuerySlot:
    """The running question and the only newer one worth retaining."""

    active: Request
    replacement: Request | None = None


class QueryCancelled(RuntimeError):
    """A question whose run disappeared while its answer was built."""


def told(error: Exception) -> str:
    """What whoever asked is told: the reason where it is theirs to act on, and otherwise that the bridge failed."""
    if isinstance(error, (Refused, *NOT_YET)):
        return str(error)
    return f"internal failure: {type(error).__name__}: {error}"


class Dispatcher:
    """Routes each uplink to its handler and holds the questions still being answered, per client and topic."""

    def __init__(
        self,
        handlers: tuple[Handler, ...],
        *,
        require: Callable[[Act], None],
        is_live: Callable[[Request], bool],
        reject: Callable[[Asker, str], None],
        cancel: Callable[[Asker, str], None],
        spawn: Callable[[Coroutine], None],
    ) -> None:
        self._handlers = {handler.topic: handler for handler in handlers}
        self._require = require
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
            self._reject(Asker(connection, error.request_id), str(error))
            return
        handler = self._handlers[uplink.topic]
        request = Request(Asker(connection, uplink.request_id), uplink.topic, uplink.data)
        try:
            if handler.act is not None:
                self._require(handler.act)
            if handler.query:
                self._schedule(handler, request)
            else:
                handler.call(request)
        except Exception as error:
            self._refuse(request, told(error))

    def _refuse(self, request: Request, reason: str) -> None:
        self._reject(request.asker, f"{request.topic.value}: {reason}")

    def _schedule(self, handler: Handler, request: Request) -> None:
        slot = self._queries.get((request.asker.connection, request.topic))
        if slot is None:
            self._ask(handler, request)
            return
        if slot.replacement is not None:
            self._refuse(slot.replacement, "superseded by a newer request")
        slot.replacement = request

    def _ask(self, handler: Handler, request: Request) -> None:
        self._queries[request.asker.connection, request.topic] = QuerySlot(request)
        self._spawn(self._run_query(handler, request))

    async def _run_query(self, handler: Handler, request: Request) -> None:
        try:
            await handler.call(request)
        except QueryCancelled as error:
            self._cancel(request.asker, str(error))
        except Exception as error:
            self._refuse(request, told(error))
        finally:
            self._finish(handler, request)

    def _finish(self, handler: Handler, request: Request) -> None:
        key = (request.asker.connection, request.topic)
        slot = self._queries.get(key)
        if slot is None or slot.active is not request:
            return
        del self._queries[key]
        if slot.replacement is not None and self._is_live(slot.replacement):
            self._ask(handler, slot.replacement)
