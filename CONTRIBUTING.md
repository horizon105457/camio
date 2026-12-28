# Contributing to CamIO

Describe the capture mode, GStreamer version and expected frame or
sensor behavior in a pull request. Include a synthetic regression test
for changes to frame ownership, metadata or buffer lifetime. Keep changes
to the public headers compatible with existing ABI 3 consumers or
document the ABI transition and update the affected packages.

Run the [native checks](.github/workflows/check.yml) on Ubuntu 24.04.
The workflow builds the UnixFD extension, checks its transport behavior
and runs `make check` with the pinned RGA header. For a packaging change,
update the relevant Debian changelog and follow the
[ARM64 package checks](README.md#debian-package-checks). Report hardware
results separately from host and emulated tests.

Use synthetic data in examples. Keep private device identifiers,
calibration data, SDK archives, IQ files and binary artifacts out of
commits and issue attachments. Preserve upstream notices and include
the source revision for any third-party change.
