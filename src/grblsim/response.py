from __future__ import annotations

import enum
from collections import deque
from dataclasses import dataclass


class ResponseType(enum.Enum):
    OK = "ok"
    ERROR = "error"
    STATUS = "status"
    ALARM = "alarm"
    MESSAGE = "message"
    BANNER = "banner"


@dataclass(frozen=True)
class Response:
    response_type: ResponseType
    payload: str


class ResponseQueue:
    def __init__(self) -> None:
        self._queue: deque[Response] = deque()

    def enqueue(self, response: Response) -> None:
        self._queue.append(response)

    def drain(self) -> list[Response]:
        items = list(self._queue)
        self._queue.clear()
        return items

    def drain_one(self) -> Response | None:
        if self._queue:
            return self._queue.popleft()
        return None
