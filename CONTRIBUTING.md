# Contributing to Bloodline

Follow the [build instructions](README.md). For a bug, include the commit, macOS and compiler versions, a minimal synthetic input, exact steps, expected output and observed output. Report security issues [privately](SECURITY.md).

Keep changes focused. Implement first-party functionality, tests and development tools in Blood. Add a regression test for a fix. Run `./mac/manage-tools check` and the [editor regression](docs/regression.md) for changes to project, playback or export behavior. For a visual change, provide before and after frames from an example you can share.

Review `git diff --cached` and `git diff --cached --check`. Keep generated media, personal footage, toolchains, model sessions and machine-specific settings out of commits. Document third-party origin and permission for any new assets. State which environments you tested and what you could not verify.
