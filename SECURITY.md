# QWFG security and release policy

## Current incident

- Alpha 3.1 is on hold after a Chrome dangerous-download warning. Do not bypass the warning, rename/repackage that executable to get around it, or distribute the blocked artifact.
- The original Alpha 3.1 ZIP and executable matched the recorded SHA-256 digests and ClamAV reported no infections on 2026-12-15 ([audit run](https://github.com/biciciarda0-lgtm/fg-overlay/actions/runs/49571492137)). This is not a Chrome clearance or a guarantee of safety.
- Official browser-vendor re-evaluation is pending. The direct download used was not established as a stable, publicly reviewable URL. Do not submit private or temporary access URLs to a third party. See [Google's publisher guidance](https://support.google.com/chrome/answer/6261569).
- The isolated security baseline uses the original Alpha 2.3 source commit. No performance or executable source code changes are part of the security-only change.

## Release gate

Use this secure baseline or a descendant for future releases. The workflow `.github/workflows/qwfg-alpha2-tests.yml` builds and tests on Windows; the intermediate artifact is labeled INTERNAL-UNVERIFIED-CANDIDATE and expires after one day. It is not for distribution. The independent Linux job verifies the exact artifact SHA-256, executable SHA-256, archive CRC, expected members, and archive size. It then updates ClamAV and scans both the original ZIP and the extracted files. Any failed step blocks the verified artifact step.

Only an explicit `qwfg-release-*` branch inherited from this baseline may produce the verified release artifact. That artifact contains the exact scanned ZIP and SHA256SUMS.txt. Do not use older workflows to distribute builds. The validation branch never publishes a verified release artifact.

Maintain the strict package allowlist when deliberately adding a file. Keep the build dependencies pinned by commit and SHA-256. A successful single-engine scan is not a digital signature, a complete dependency audit, or proof that a file is safe. If a browser or antivirus blocks a build, stop distribution and investigate before resuming. Independent Windows runtime monitoring, dependency review and proper signing are additional hardening work.

Never disable endpoint protections or instruct users to ignore security warnings.
