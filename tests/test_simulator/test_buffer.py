from __future__ import annotations

import pytest

from grblsim.buffer import CAPACITY, RxBuffer


class TestFeedAndDequeue:
    def test_feed_and_dequeue_single_line(self) -> None:
        buf = RxBuffer()
        buf.feed(b"G0 X10\n")
        assert buf.has_line()
        assert buf.dequeue_line() == "G0 X10\n"
        assert not buf.has_line()

    def test_partial_line_held(self) -> None:
        buf = RxBuffer()
        buf.feed(b"G0 X10")
        assert not buf.has_line()
        buf.feed(b"\n")
        assert buf.has_line()
        assert buf.dequeue_line() == "G0 X10\n"

    def test_multiple_lines_in_single_feed(self) -> None:
        buf = RxBuffer()
        buf.feed(b"G0 X10\nG1 Y20\n")
        assert buf.has_line()
        assert buf.dequeue_line() == "G0 X10\n"
        assert buf.has_line()
        assert buf.dequeue_line() == "G1 Y20\n"
        assert not buf.has_line()


class TestCapacity:
    def test_available_tracks_usage(self) -> None:
        buf = RxBuffer()
        assert buf.available == CAPACITY
        buf.feed(b"G0 X10\n")
        assert buf.available == CAPACITY - 7
        buf.dequeue_line()
        assert buf.available == CAPACITY

    def test_overflow_raises(self) -> None:
        buf = RxBuffer()
        with pytest.raises(BufferError):
            buf.feed(b"x" * (CAPACITY + 1))


class TestClear:
    def test_clear_resets_buffer(self) -> None:
        buf = RxBuffer()
        buf.feed(b"G0 X10\n")
        buf.clear()
        assert not buf.has_line()
        assert buf.available == CAPACITY


class TestRealtimeExtraction:
    def test_extract_realtime_chars(self) -> None:
        data = b"G0?X10!~\x18\n"
        remaining, codes = RxBuffer.extract_realtime(data)
        assert remaining == b"G0X10\n"
        assert codes == [0x3F, 0x21, 0x7E, 0x18]

    def test_no_realtime_chars(self) -> None:
        data = b"G0 X10\n"
        remaining, codes = RxBuffer.extract_realtime(data)
        assert remaining == data
        assert codes == []

    def test_only_realtime_chars(self) -> None:
        data = b"?!\x18~"
        remaining, codes = RxBuffer.extract_realtime(data)
        assert remaining == b""
        assert codes == [0x3F, 0x21, 0x18, 0x7E]
