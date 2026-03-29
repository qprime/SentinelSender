from __future__ import annotations

from grblsim.response import Response, ResponseQueue, ResponseType


class TestFIFOOrdering:
    def test_ok_error_ordering_preserved(self) -> None:
        q = ResponseQueue()
        q.enqueue(Response(ResponseType.OK, "ok"))
        q.enqueue(Response(ResponseType.ERROR, "error:20"))
        q.enqueue(Response(ResponseType.OK, "ok"))
        items = q.drain()
        assert [r.payload for r in items] == ["ok", "error:20", "ok"]

    def test_status_interleaves_without_disturbing_order(self) -> None:
        q = ResponseQueue()
        q.enqueue(Response(ResponseType.OK, "ok"))
        q.enqueue(Response(ResponseType.STATUS, "<Idle|MPos:0,0,0>"))
        q.enqueue(Response(ResponseType.OK, "ok"))
        items = q.drain()
        assert items[0].response_type == ResponseType.OK
        assert items[1].response_type == ResponseType.STATUS
        assert items[2].response_type == ResponseType.OK


class TestDrain:
    def test_drain_returns_all_and_clears(self) -> None:
        q = ResponseQueue()
        q.enqueue(Response(ResponseType.OK, "ok"))
        q.enqueue(Response(ResponseType.OK, "ok"))
        items = q.drain()
        assert len(items) == 2
        assert q.drain() == []

    def test_drain_one_returns_oldest(self) -> None:
        q = ResponseQueue()
        q.enqueue(Response(ResponseType.OK, "ok"))
        q.enqueue(Response(ResponseType.ERROR, "error:1"))
        item = q.drain_one()
        assert item is not None
        assert item.payload == "ok"
        item2 = q.drain_one()
        assert item2 is not None
        assert item2.payload == "error:1"

    def test_drain_one_returns_none_when_empty(self) -> None:
        q = ResponseQueue()
        assert q.drain_one() is None
