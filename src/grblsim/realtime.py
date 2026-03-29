from __future__ import annotations

from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from grblsim.controller import GrblController

REALTIME_HANDLERS: dict[int, str] = {
    0x3F: "query_status",
    0x21: "feed_hold",
    0x7E: "cycle_resume",
    0x18: "soft_reset",
}


def dispatch(controller: GrblController, code: int) -> None:
    method_name = REALTIME_HANDLERS.get(code)
    if method_name is not None:
        getattr(controller, method_name)()
