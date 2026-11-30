# Raspberry Pi deployment

These instructions use 64-bit Raspberry Pi OS or Debian with systemd, a GRBL 1.1 controller on USB, and the `dialout` serial group. The [acceptance record](validation/issue-22.md) covers the lab installation on Debian 13 ARM64.

## Release contents

Use a clean checkout of the selected commit and the native [development and sanitizer builds](cpp-build.md). Verify its exact GitHub Actions revision, including policy and lint. A release is a directory under `/opt/sentinel-sender/releases/<commit>-arm64-dev`, containing:

- `bin/sentinel-service` and `bin/sentinel-sender` from the native development build;
- `REVISION`, `BUILD`, and `SHA256SUMS`;
- the unit, CLI wrapper, reference configuration, validation evidence, and [license](../LICENSE).

For a source installation, stage the two executables from `build/dev/service/` and `build/dev/cli/` and include the matching deployment assets. Record the commit SHA in `REVISION` and the platform and toolchain in `BUILD`. The development preset produces a Debug build, matching the native acceptance builds. Generate `SHA256SUMS` over the staged files and verify it with `sha256sum -c SHA256SUMS` before selection. Retain the previous directory and a versioned package archive. Do not overwrite binaries in an existing release.

## First installation

Stop all Sender services before changing the selected release. One service owns the serial device. Stop the temporary `sentinel-sender-validation.service` too if it was used.

Install the selected, checksum-verified release under `/opt/sentinel-sender/releases/`. For a new installation using the default account, create the `sentinel-sender` system user and group if they are absent. From the matching repository checkout, install the unit, CLI wrapper, and initial configuration.

```sh
sudo useradd --system --user-group --no-create-home --shell /usr/sbin/nologin sentinel-sender
sudo install -d -o root -g sentinel-sender -m 0750 /etc/sentinel-sender
sudo install -d -o sentinel-sender -g sentinel-sender -m 0700 /var/lib/sentinel-sender/jobs
sudo install -m 0644 deploy/pi/sentinel-sender.service /etc/systemd/system/sentinel-sender.service
sudo install -m 0755 deploy/pi/sentinel-sender /usr/local/bin/sentinel-sender
sudo install -o root -g sentinel-sender -m 0640 deploy/pi/sender.toml /etc/sentinel-sender/sender.toml
sudo install -o root -g sentinel-sender -m 0640 fixtures/machines/genmitsu-4040.toml /etc/sentinel-sender/genmitsu-4040.toml
```

The unit grants the service access to USB serial through the supplementary `dialout` group. The deployed service and CLI use native binaries.

| Path | Owner / mode | Purpose |
| --- | --- | --- |
| `/etc/sentinel-sender` | `root:sentinel-sender` / 0750 | persistent configuration, with files at 0640 |
| `/var/lib/sentinel-sender/jobs` | `sentinel-sender` / 0700 | durable run journals |
| `/opt/sentinel-sender/releases` | `root` / 0755 | immutable release directories |
| `/run/sentinel-sender` | `sentinel-sender` / 0700 | systemd runtime directory |
| `/run/sentinel-sender/control.sock` | `sentinel-sender` / 0600 | private local IPC |

### Use an existing service account

For a binary upgrade, keep using the installed systemd unit and account. If you plan to replace the unit on an existing installation, first record its effective account with `systemctl show -p User -p Group sentinel-sender.service`. After installing the new unit, run `sudo systemctl edit sentinel-sender.service` and add a drop-in using that account and group before starting the service.

```ini
[Service]
User=your-existing-user
Group=your-existing-group
```

For a new installation with a custom account, substitute its user and group in the directory and file permissions above. The service account needs read access to its config and write access to its journal directory. Systemd assigns ownership of the runtime directory to the configured account. Run the CLI as that account to access the private socket.

### Select a machine profile

The checked-in `sender.toml` selects the [unverified Genmitsu reference profile](../fixtures/machines/genmitsu-4040.toml). Set `[job].machine_profile` in `/etc/sentinel-sender/sender.toml` to your installed profile. In that profile, set `[machine].port` to the absolute path for your USB serial device, preferably an entry under `/dev/serial/by-id/` when available. Use `[job].journal_root` to choose the journal location and grant the service account write access there.

The [commissioned lab profile](../deploy/pi/commissioning-window.toml) records the signed limits measured on one Genmitsu, with X 0..430 mm, Y 0..400 mm, and Z -75..0 mm. See the [measured travel notes](../README.md#travel-measured-after-cleaning). Start another installation with the unverified reference and check homing and all six signed travel bounds on that machine before marking its envelope verified.

When closing a commissioning or profile change, confirm the running service loads the intended profile. Record its machine ID, envelope verification flag, six signed bounds, and commissioning evidence in the installation record. After a firmware settings change, record the board configuration separately using a fresh [settings readback](contracts/commands.md#controller-settings). Confirm stock and clamp clearance before recovery and review the submitted path before program streaming.

Leave `[power]` unset. UPS commissioning remains deferred; the native test suites exercise the power workflow with simulated NUT and GRBL.

### Select the release and check startup

Select a release atomically while stopped, using a temporary symlink in `/opt/sentinel-sender` and renaming it to `current`. Use the installed release name. From the checkout at that revision, the commands are:

```sh
SENDER_TARGET="releases/$(git rev-parse HEAD)-arm64-dev"
test -x "/opt/sentinel-sender/$SENDER_TARGET/bin/sentinel-service" &&
    sudo ln -sT "$SENDER_TARGET" /opt/sentinel-sender/current.next &&
    sudo mv -Tf /opt/sentinel-sender/current.next /opt/sentinel-sender/current
```

The commands check that the selected binary is installed before creating the symlink. If `current.next` already exists, inspect that unfinished selection before proceeding. The `-T` flags treat both symlink paths as individual entries. Once selection succeeds, verify and start the service.

```sh
sudo systemd-analyze verify /etc/systemd/system/sentinel-sender.service
sudo systemctl daemon-reload
sudo systemctl start sentinel-sender.service
sudo -u sentinel-sender -- /usr/local/bin/sentinel-sender --json status
```

Substitute the configured user in the status command if you set a drop-in. The unit stays disabled at boot unless an administrator enables it. Startup probes the controller and reads settings, and motion and reference restoration require fresh operator intent. Status should report no active job and unverified home and work references. Verify drive power independently of the reported Idle state. Verify that an unrelated account is denied access to the private socket.

## Upgrade and rollback

1. With the machine Idle and no recovery pending, stop normal and validation services. Save the existing `current` symlink target, the complete `/etc/sentinel-sender` directory, and the passing CI metadata in a timestamped directory under `/var/lib/sentinel-sender/deployments/`.
2. Install the new versioned directory and verify its manifest. Keep the installed unit, wrapper, account, and configuration for a binary upgrade. Review any planned configuration changes and retain journals and staged program bytes.
3. Select the new symlink atomically, start the normal unit, and verify stationary startup, private IPC, configuration, and installed revision. After a restart, home and restore work zero through fresh operator intent before motion.
4. To roll back, stop the service, restore the saved configuration if it changed, verify the retained release manifest, and atomically reselect the saved target. Start and check status again. Rollback does not authorize replay or restore machine references.

The issue-22 installation records release selection, checksum verification, configuration snapshots, and stationary startup. Older retained releases can contain the hardware compatibility limitations listed in the acceptance record; selecting an old directory does not establish fresh motion readiness.
