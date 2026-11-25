# Raspberry Pi deployment

The lab target is Debian 13 ARM64 on `cncpi`, with service account `squinlan` and USB group `dialout`. The [acceptance record](validation/issue-22.md) distinguishes controller evidence, operator observations, and uncommissioned capabilities. Other installations must adapt the unit account and serial endpoint.

## Release contents

Use a clean checkout of the selected commit and the native [development and sanitizer builds](cpp-build.md). Verify its exact GitHub Actions revision, including policy and lint. A release is a directory under `/opt/sentinel-sender/releases/<commit>-arm64-dev`, containing:

- `bin/sentinel-service` and `bin/sentinel-sender` from the native development build;
- `REVISION`, `BUILD`, and `SHA256SUMS`;
- the unit, CLI wrapper, reference configuration, and validation evidence.

The commissioning release is a Debug build, matching the native acceptance builds. The manifest covers every packaged file except itself. Verify it with `sha256sum -c SHA256SUMS` before selection. Retain the previous directory and a versioned package archive. Do not overwrite binaries in an existing release.

## First installation

Stop all Sender services before changing the selected release. One service owns the serial device; the temporary `sentinel-sender-validation.service` must also be stopped before the normal unit starts.

Install the selected, checksum-verified package under `/opt/sentinel-sender/releases/`. On the lab Pi, the persistent layout is:

| Path | Owner / mode | Purpose |
| --- | --- | --- |
| `/etc/sentinel-sender` | root:squinlan / 0750 | persistent configuration; files 0640 |
| `/var/lib/sentinel-sender/jobs` | squinlan / 0700 | durable run journals |
| `/opt/sentinel-sender/releases` | root / 0755 | immutable release directories |
| `/run/sentinel-sender` | squinlan / 0700 | systemd runtime directory |
| `/run/sentinel-sender/control.sock` | squinlan / 0600 | private local IPC |

Install `deploy/pi/sentinel-sender.service` as `/etc/systemd/system/sentinel-sender.service`, and `deploy/pi/sentinel-sender` as executable `/usr/local/bin/sentinel-sender`. For a new configuration, install `deploy/pi/sender.toml` as `/etc/sentinel-sender/sender.toml` and `fixtures/machines/genmitsu-4040.toml` as `/etc/sentinel-sender/genmitsu-4040.toml`. Preserve existing configuration on upgrades. No Python runtime is used by the deployed service or CLI.

For `cncpi`, install [the commissioned lab profile](../deploy/pi/commissioning-window.toml) as `/etc/sentinel-sender/commissioning-window.toml` and select that path in `[job].machine_profile`. Its machine-coordinate bounds are X 0..430 mm, Y 0..400 mm, and Z -75..0 mm. See the [TenneCNC installation record](https://github.com/qprime/tennecnc-machines/blob/main/machines.toml) and the [measured travel notes](../README.md#travel-measured-after-cleaning). The [acceptance record](validation/issue-22.md#configuration-and-deployment-scope) documents the original commissioning window. Use root:squinlan with mode 0640 on this Pi so the service account can read the profile. Restart Sender while the machine is idle to load a changed profile. The separate full-travel reference profile is unverified and has no recovery clearance.

When closing a commissioning or profile change, read the profile selected by the running service's configuration. Compare its machine ID, envelope verification flag, and all six signed bounds in millimeters with the matching catalog installation. Record reviewed changes and cite the commissioning evidence in the catalog. After a firmware settings change, verify the board values with a fresh [settings readback](contracts/commands.md#controller-settings) and record the board configuration separately. Verify signed bounds and stock clearance before enabling generated jog or recovery motion for another setup. Program streaming requires operator review of the submitted path.

Leave `[power]` unset. UPS commissioning remains deferred; the native test suites exercise the power workflow with simulated NUT and GRBL.

Select a release atomically while stopped, using a temporary symlink in `/opt/sentinel-sender` and renaming it to `current`. For the validated code release:

```sh
SENDER_TARGET="releases/504612c7dbfbf6ed387e54dbeb9566dd0a23376f-arm64-dev"
sudo ln -s "$SENDER_TARGET" /opt/sentinel-sender/current.next
sudo mv -Tf /opt/sentinel-sender/current.next /opt/sentinel-sender/current
```

Use `mv -Tf` so an existing `current` symlink is replaced instead of followed into its directory. Stop if `current.next` already exists and inspect that unfinished selection. Then run:

```sh
sudo systemd-analyze verify /etc/systemd/system/sentinel-sender.service
sudo systemctl daemon-reload
sudo systemctl start sentinel-sender.service
sentinel-sender --json status
```

The unit remains disabled at boot for lab operation. Startup probes the controller and reads settings; it must not resume a job, restore a work reference, or move the machine. Status should report no active job and unverified home/work references. A connected Idle controller does not prove drive power. Use the service account over SSH for the private CLI. Verify that an unrelated account cannot access the socket.

## Upgrade and rollback

1. With the machine Idle and no recovery pending, stop normal and validation services. Save the existing `current` symlink target, the complete `/etc/sentinel-sender` directory, and the passing CI metadata in a timestamped directory under `/var/lib/sentinel-sender/deployments/`.
2. Install the new versioned directory and verify its manifest. Review configuration differences explicitly; retain journals and staged program bytes.
3. Select the new symlink atomically, start the normal unit, and verify stationary startup, private IPC, configuration, and installed revision. After a restart, home and restore work zero through fresh operator intent before motion.
4. To roll back, stop the service, restore the saved configuration if it changed, verify the retained release manifest, and atomically reselect the saved target. Start and check status again. Rollback does not authorize replay or restore machine references.

The issue-22 installation records release selection, checksum verification, configuration snapshots, and stationary startup. Older retained releases can contain the hardware compatibility limitations listed in the acceptance record; selecting an old directory does not establish fresh motion readiness.
