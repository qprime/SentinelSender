# SentinelSender layers

The Raspberry Pi is the target for one machine service and a thin CLI. Use these layers to group the units in the [approved architecture](https://github.com/qprime/SentinelSender/blob/main/docs/contracts/architecture.md). Keep units as ordinary C++ types and functions within their owning layer. Use a small asynchronous byte-stream interface at the controller connection so USB and a future TCP implementation can share session logic.

| Layer | Responsibilities | May depend on |
| --- | --- | --- |
| `core` | Shared run, command, coordinate, and configuration values. Pure program parsing, source mapping, clearance checks, and supported re-entry calculations. | Standard library. |
| `machine` | Controller session and dialect, job engine, and power-interruption policy. The session defines the byte-stream interface and owns controller framing, ordering, and connection epochs. | `core`. |
| `io` | USB transport, settings and machine profile loading, immutable program staging, durable journals, checkpoint assessment, and NUT polling. | `core` and `machine` for its controller transport interface. |
| `service` | Compose the units, arbitrate machine actions, sequence approved recovery steps, and expose commands, state, and events through local IPC. | `core`, `machine`, and `io`. |
| `cli` | Send local requests and present structured results and passive progress. | The shared command and result values in `core` and the local IPC client. |

The service serializes machine decisions. The controller session owns the connection and receives observations through its byte stream. Keep blocking storage and UPS work off the controller I/O path. Use bounded work and deadlines where either can delay a decision. Isolate display and client work from motion.

## Layout and test conventions

- Place public headers under `include/sentinel/<layer>/`, sources under `<layer>/`, and public names in `sentinel::<layer>`. Keep the implementation library targets aligned with the layers. Apply STD-0003 and STD-0028.
- Put `<unit>_test.cpp` beside the unit and integration tests under `tests/`. Use Catch2 3 for both under STD-0008 and STD-0029.
- Use comments for intent, contracts, or constraints that names and code cannot express under STD-0022.

## Failure and value boundaries

Apply POL-0183 at module boundaries. Parsers, configuration, staging, and storage return a typed outcome with useful context for expected failures. Use an optional value for ordinary absence with no reason to report. The asynchronous controller session reports I/O failure, timeout, rejection, and uncertain execution as distinct results or events. Job, power, and recovery decisions carry eligibility, current evidence, and reasons back to the service. The service translates these into command outcomes and the CLI translates the outcome into JSON and exit status. Reserve exceptions for exceptional failures. Keep expected control flow and ambiguous machine outcomes in reported results.

Apply POL-0229 where values cross boundaries. Distinguish machine and work coordinates, physical source lines and send indices, and operation and run identities where a mix-up changes behavior. Normalize linear positions to mm and applicable feeds to mm/min at the boundary. Use named, unit-suffixed fields for clear local arithmetic and stronger types where an interface can otherwise accept the wrong quantity.
