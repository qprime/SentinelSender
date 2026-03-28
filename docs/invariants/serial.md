# Serial Protocol Invariants (SE)

These invariants govern communication between SentinelSender and GRBL/grblHAL controllers over serial.

## SE-1: BUFFER_ACCOUNTING
The sender must track the number of bytes in GRBL's RX buffer. The tracked count must never exceed `RX_BUFFER_SIZE` (128 bytes for GRBL 1.1). Every `send_line()` increments the count by the encoded byte length. Every `ok` or `error` response decrements it by the corresponding sent line's byte length.

## SE-2: ONE_ACK_PER_LINE
Every line sent to the controller produces exactly one acknowledgment: either `ok` or `error:N`. The sender must pair each acknowledgment with the oldest unacknowledged line (FIFO). No line may be acknowledged twice. No acknowledgment may be dropped.

## SE-3: REALTIME_BYPASS
Real-time commands (`!`, `~`, `?`, `0x18`) are single-byte characters that bypass the RX line buffer. They must never be counted in buffer accounting. They do not produce `ok`/`error` responses and must not appear in the pending line queue.

## SE-4: ERROR_DECREMENTS
An `error:N` response consumes the same buffer space as an `ok` for the same line. Buffer accounting must decrement on `error` responses identically to `ok`. Failing to do so causes buffer tracking to drift, eventually deadlocking the sender.

## SE-5: STATUS_NOT_PENDING
Status query responses (`<...>`) are not line acknowledgments. They must not be processed as `ok` or `error`. If a status response arrives while waiting for a line acknowledgment, it must be handled separately without disturbing the pending line queue.

## SE-6: ENCODING
All commands sent to the controller are ASCII-encoded with a single `\n` terminator. No CR. No UTF-8. The encoded byte length (including newline) is what buffer accounting tracks.

## SE-7: CONNECTION_INIT
On initial connection, send `\r\n\r\n` and wait for the GRBL banner. Do not send any G-code until the banner is received. The banner indicates the controller is ready and its buffer is empty.
