# Diagnose and measure

Use this workflow when you need to explain a fault or answer a specific performance question.

## Inspect the running service

From the checkout, query the running service using its configured socket. Add `--socket` with that path if it uses a custom endpoint.

```sh
build/dev/cli/sentinel-sender status --json
build/dev/cli/sentinel-sender events --after 0 --json
```

Capture the service ID, controller epoch, and applicable run and operation IDs. Use the event cursor to read further pages and the returned snapshot to recover from gaps. Compare monotonic observation times within the same service instance. The [command contract](../contracts/commands.md#json-and-retry-behavior) explains these fields.

## Establish a baseline

For a repeatable timing check without a machine, build the [development preset](../cpp-build.md) and run the staged-job integration test against its simulated controller.

```sh
ctest --preset dev --output-on-failure \
  -R '^A staged job runs through the controller session and publishes after Idle$' \
  --repeat until-fail:5
```

Record the revision, build preset, machine, and per-run elapsed times. This measures the whole test. For a narrower question, such as controller reply latency or journal publication time, measure that boundary separately with a profiler or targeted instrumentation. Add a small analysis tool when it makes the measurement repeatable. Compare the baseline and changed revision with the same inputs and build settings.
