# C++ migration issue index

The implementation specifications and acceptance criteria are maintained in the
GitHub issues linked below.

Parent: [#14 — Convert SentinelSender to a complete C++ machine service and CLI](https://github.com/qprime/SentinelSender/issues/14).

| Issue | Deliverable | Prerequisites |
|---|---|---|
| [#15](https://github.com/qprime/SentinelSender/issues/15) | Execution contracts and invariant mapping | — |
| [#23](https://github.com/qprime/SentinelSender/issues/23) | Policy compiler adoption and generation/review artifacts | #15 |
| [#16](https://github.com/qprime/SentinelSender/issues/16) | C++20 build, pinned dependencies, test harness, and CI | #15, #23 |
| [#17](https://github.com/qprime/SentinelSender/issues/17) | Single-owner GRBL session and serial/TCP transports | #16 |
| [#18](https://github.com/qprime/SentinelSender/issues/18) | Jobs, configuration, modal state, and durable journals | #17 |
| [#19](https://github.com/qprime/SentinelSender/issues/19) | Machine service, command catalog, CLI, and events | #17, #18 |
| [#20](https://github.com/qprime/SentinelSender/issues/20) | C++ UPS monitoring and power-event handling | #17, #18, #19 |
| [#21](https://github.com/qprime/SentinelSender/issues/21) | C++ recovery, rewind, and soft resume | #18, #19, #20 |
| [#22](https://github.com/qprime/SentinelSender/issues/22) | Native Pi validation, deployment, and C++ cutover | #15–#21, #23 |

The C++ target includes UPS monitoring, power-event handling, checkpoint recovery,
rewind, and soft resume. Policy compiler adoption precedes the build scaffold and
provides the generation/review artifacts for subsequent C++ work.

Related work: [#8](https://github.com/qprime/SentinelSender/issues/8) file identity,
[#9](https://github.com/qprime/SentinelSender/issues/9) soft resume, [#12](https://github.com/qprime/SentinelSender/issues/12) machine verbs,
and [#13](https://github.com/qprime/SentinelSender/issues/13) external simulator.

See the [migration plan](cpp-migration.md) for architecture, baseline findings,
compatibility, and validation.
