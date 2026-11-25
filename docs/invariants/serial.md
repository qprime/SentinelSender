# Serial Protocol Invariants (SE)

These invariants govern communication between SentinelSender and GRBL/grblHAL controllers over serial.

## SE-1: BUFFER_ACCOUNTING
Reserve encoded bytes against the selected dialect's verified window. A paired line response releases the reservation. On epoch invalidation retain evidence of unresolved lines while clearing the unusable old window.

## SE-2: ONE_ACK_PER_LINE
Pair each line response to the oldest unresolved line in the current epoch. Record the result once. Missing or ambiguous replies leave line identity and uncertainty visible. Never automatically retransmit ambiguous motion. Publish a requested settings report only after its complete reply and paired acknowledgment in the current controller epoch. A settings write completes only with matching readback in its originating epoch. Never resend an ambiguous settings write. After an ambiguous settings write, require a fresh complete report before another write or dependent motion.

## SE-3: REALTIME_BYPASS
Real-time commands (`!`, `~`, `?`, `0x18`) are single-byte characters that bypass the RX line buffer. They must never be counted in buffer accounting. They do not produce `ok`/`error` responses and must not appear in the pending line queue.

## SE-4: ERROR_DECREMENTS
An `error:N` response consumes the same buffer space as an `ok` for the same line. Buffer accounting must decrement on `error` responses identically to `ok`. Failing to do so causes buffer tracking to drift, eventually deadlocking the sender.

## SE-5: STATUS_NOT_PENDING
Status query responses (`<...>`) are not line acknowledgments. They must not be processed as `ok` or `error`. If a status response arrives while waiting for a line acknowledgment, it must be handled separately without disturbing the pending line queue.

## SE-6: ENCODING
Use the selected dialect's supported line encoding and terminator. Account for exactly the encoded bytes sent. Realtime controls follow the dialect's separate rules.

## SE-7: CONNECTION_INIT
Establish the current controller epoch, discover the dialect and capabilities, and obtain fresh state before accepting motion. A startup banner alone cannot prove readiness or position. A reset or disconnect invalidates the old epoch.

## SE-8: FRESH_PROBE_RESULT
Associate a single valid probe report with the in-flight probe line and its successful acknowledgment in the current epoch. Reports outside that line or following an unresolved write cannot authorize coordinate changes.
