# Security policy

## Reporting a vulnerability

Please **do not open a public issue** for security problems.

Report privately through GitHub: [Security → Report a vulnerability](https://github.com/ExecSam/NoHello/security/advisories/new). Include the Windows version, NoHello version, what you did, and what happened. A proof of concept helps but is not required.

You should get an acknowledgement within a week. Fixes are released as soon as practical, and reporters are credited in the advisory unless they prefer otherwise.

## Supported versions

Only the latest release receives security fixes.

## Scope

In scope, for example:

- Signing in as the enrolled user without their face, password or PIN, other than by presenting a convincing likeness of their face (see below)
- A standard (non-admin) user reading the stored password, enrolled face data, or tampering with the engine, models or configuration
- Crashes or hangs in LogonUI caused by the credential provider
- Secrets or face data written to logs or other readable locations
- Model download or integrity-check bypasses

Known limitations, not treated as vulnerabilities:

- **Spoofing with a photo, video, mask or lookalike.** NoHello uses an ordinary RGB camera and software liveness detection. It is inherently easier to fool than IR Windows Hello. Liveness improvements are welcome as regular issues or pull requests.
- **Administrators or SYSTEM recovering the stored password.** The password is an LSA private secret; anyone with admin or SYSTEM rights on the machine can read it by design.
- Attacks that need physical access to an unencrypted disk.

See the [security model](README.md#security-model) in the README for the full picture.
