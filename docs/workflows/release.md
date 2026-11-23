# Release and deploy

1. Select the exact commit to release. Record its SHA and passing [CI run](../cpp-build.md#verify-a-change) in the release or deployment issue.
2. Check installation, configuration and permissions on the target. Identify the previous version and the artifacts and steps needed to roll back before switching versions.
3. Verify startup and status on the target, including the requirement for explicit operator intent before motion. Follow the target's acceptance checklist for controller and hardware checks. Pi and Genmitsu validation requires supervision and operator authorization for physical motion or recovery. See the [current Pi deployment checklist](https://github.com/qprime/SentinelSender/issues/22) and [lab baseline](../../README.md#genmitsu-lab-notes).
4. Record the installed revision, toolchain, firmware, test results, and rollback evidence, as applicable. Record the deployment outcome and any remaining target-specific work in the issue.
