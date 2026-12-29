# M15 sensor test kit · T1 through T4-B

[Download the tagged repository source](https://github.com/orange200213/sky-linux/archive/refs/tags/m15-t4b-tests.tar.gz) · [Plan](PLAN.md) · [Next desktop handoff](HANDOFF.md)

This snapshot contains the Linux test programs, mock tests, an isolated device tree experiment and the measured results for one Japanese Redmi 12 5G. The shipping desktop still uses Xfce/X11 with a fixed landscape transform. The sensor tools run manually.

## Reproduce the offline checks

From the repository root in a Linux checkout with LF endings, use Bash, GNU Make, GCC, Python 3, GNU patch, coreutils and Linux userspace headers including `misc/fastrpc.h` with `FASTRPC_IOCTL_INIT_ATTACH_SNS`. A Debian 13 host was used for the checks.

```sh
bash tools/m15-test-kit.sh check
```

The command creates a fresh directory under `out/m15-kit.*`. It verifies both the base and candidate DTS hashes, then runs synthetic tests without connecting to a phone. The registry checker, probe, attach, listener, discovery, accelerometer, orientation, light and magnetometer suites passed respectively 5, 7, 6, 6, 8, 5, 7, 10 and 10 tests or test groups. The optional listener test using private device configuration is excluded.

## Build the eight device tools

Add `gcc-aarch64-linux-gnu`, `libc6-dev-arm64-cross`, binutils and tar. For the hardware build, point `UAPI_SRC` at the FastRPC header from the matching kernel tree. Without the override, the script uses `/usr/include/misc/fastrpc.h`.

```sh
UAPI_SRC=/path/to/linux-7.3/include/uapi/misc/fastrpc.h bash tools/m15-test-kit.sh arm64
```

The command runs the checks, verifies static AArch64 ELF files and prints the location and SHA-256 of `m15-t4b-arm64.tar.gz`. The archive contains eight programs and `SHA256SUMS`. Verify with `sha256sum -c SHA256SUMS` in its extracted directory. The [reference hashes](arm64.sha256) matched all eight on-device builds when rebuilt with the #93 header (SHA-256 `d4b65d7045d0fdabb3834db470eab563c6898c3bc00f969edd60e1e045459c9c`). Compiler and header changes can change the hashes.

## Evidence from the phone

| Stage | Program | Observed result |
|---|---|---|
| [T1](../workflow/reviews/M15-T1-review.md) · [R1](../workflow/reviews/M15-T1-r1-review.md) · [R2](../workflow/reviews/M15-T1-r2-review.md) | `m15-ssc-probe`, `m15-fastrpc-attach` | SSC lookup, FastRPC binding and a sensor PD attach. Early accel lookups were empty. |
| [R3](../workflow/reviews/M15-T1-r3-review.md) · [R4](../workflow/reviews/M15-T1-r4-review.md) · [R5](../workflow/reviews/M15-T1-r5-review.md) | `m15-ssc-listener`, `m15-ssc-discovery` | A clean start with R4 produced 182 nonempty registry groups and exposed the three sensors. |
| [T2](../workflow/reviews/M15-T2-review.md) | `m15-ssc-accel` | BMA4xy at 25 Hz, 747 samples in 30 seconds, six faces checked. |
| [T3](../workflow/reviews/M15-T3-review.md) | `m15-ssc-orientation` | 12/12 orientation changes, flat hold, lock, unlock and restart. Outputs physical edges only. |
| [T4-A](../workflow/reviews/M15-T4-A-review.md) · [R1](../workflow/reviews/M15-T4-A-r1-review.md) | `m15-ssc-als` | BU27030 responded to 3/3 cover cycles. Six fields retained. No absolute lux calibration. |
| [T4-B](../workflow/reviews/M15-T4-B-review.md) | `m15-ssc-mag` | QMC630x at 20 Hz across eight poses in two sessions. Calibration and heading remain unverified. |

## Hardware prerequisites

The [test-only FastRPC diff](sky-fastrpc-test.diff) recreates the candidate source used for R1. The script writes a separate DTS in the output directory. The default board DTS, boot image, rootfs and system services stay unchanged. The test archive cannot boot a device.

The hardware results used a temporary boot with kernel #93, the candidate DT, a matching FastRPC module and the phone's own sensor configuration. Follow the [R5 clean-start record](../workflow/reviews/M15-T1-r5-review.md) before attempting live sampling. R2 attach was a diagnostic stage. The working path starts R4 directly and redirects registry writes to private volatile storage. No Android persist mount is required. The snapshot excludes vendor firmware, private configuration, calibration data, raw captures and device images. Raw replay examples in earlier documents refer to local operator files.
