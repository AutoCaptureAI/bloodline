# Bloodline

A local film studio by **The Emonad Foundation**. Shape a shot in the viewport, keyframe its parameters on the timeline, inspect the generated Blood cut and render it with Bloodshot. Work directly with footage in Media or write a procedural film in Native Film.

![Sun over the mountain ridges in Into the Quiet](assets/hero.png)

## Mac source alpha

This tree targets Apple silicon. Bloodline's own application, helpers, tests and build tools are written in Blood. The build also uses the Blood toolchain, two pinned Bloodshot checkouts, the upstream variable-speed C helper, Apple frameworks and FFmpeg. See [credits and scope](NOTICE.md).

The supported path is local editing, preview, project recovery, Native Film and export. No AI account or second computer is needed. The Director's online providers require a separately installed compatible OpenCode client at `mac/runtime/bin/opencode` and your own credentials. This checkout omits PC pairing, development-only capture and plate services, private sound banks and production footage. The offline coordinator rehearsal requires the private Premiere cut and its exact media manifest. Windows builds and standalone signed distribution are outside this alpha.

## Build from a fresh checkout

Use an Apple silicon Mac with Xcode and the command line tools, Git and Homebrew. Development verification used macOS 26.5.2, Apple Clang 17 and FFmpeg 9. Install `brew install ffmpeg-full` if needed. Several media tools use `/opt/homebrew/opt/ffmpeg-full/bin` directly. Allow several GB for tools, compiler caches and exports.

Clone into a new directory named **Bloodline** beneath a directory ending in **.noindex**. This keeps development bundles separate from installed apps. Set `SOURCE` to the repository URL or the path to an existing local repository.

```sh
git clone "$SOURCE" "$HOME/Developer/bloodline.noindex/Bloodline"
cd "$HOME/Developer/bloodline.noindex/Bloodline"
```

Run this block once from the checkout. It downloads the compiler, checks the archive before extraction, builds the supervisor and fetches [three pinned source archives](mac/manage/sources.blood). It builds the hosts, indexes the library, builds the editor and runs the offline suite.

```sh
(
set -eu
mkdir -p .tools/blood/bin
curl -q --proto '=https' --proto-redir '=https' -fsSL --retry 3 -o .tools/compiler.tar.gz https://github.com/anomalyco/blood/releases/download/v0.0.23/blood-0.0.23-macos-arm64.tar.gz
printf '%s\n' 'f211878a859e2c230a952092a10b07979783afc18d68ab321f4ea927c3e34355  .tools/compiler.tar.gz' | /usr/bin/shasum -a 256 -c -
tar -xzf .tools/compiler.tar.gz -C .tools/blood/bin
export BLOOD_BIN="$PWD/.tools/blood/bin/blood"
export BLOOD_STD_STORE="$PWD/.tools/blood/bin/std-store"
(cd mac/manage && "$BLOOD_BIN" build manage.main -o ../manage-tools)
./mac/manage-tools fetch
./mac/manage-tools prepare
./mac/manage-tools build
./mac/manage-tools check
)
```

After the initial setup, run `./mac/manage-tools build` for application changes and `./mac/manage-tools check` for the offline suite. Run `prepare` again when changing staging or the renderer. A renderer change requires reviewing the pinned host digest. On a digest mismatch, preserve the log and use a clean checkout to investigate.

## Make a first cut

1. Start `./Bloodline`. A fresh workspace opens **Into the Quiet**, a three-shot cut. A [reference copy](examples/Into%20the%20Quiet/project.blood) is included.
2. Scrub the timeline, change the light on a shot and undo the edit. Verify the saved revision before exporting. Your working cut lives under `projects/` and deliveries go to `exports/`.
3. In **Native Film**, inspect [First Light](native/FirstLight/film.blood), build it and verify the 96-frame film. Try the sweep and glow controls. Only compile films you trust.

For a local development bundle, run `./mac/manage-tools bundle` once. Keep `Bloodline.app` next to its matching `Bloodline` checkout. It is ad hoc signed, uses the adjacent runtime and refuses to replace an existing bundle. Do not move the bundle alone.

## Recover an earlier save

Quit the editor. If the cut has a valid `project.previous`, restore it into an unused name.

```sh
./Bloodline --recover-project "Into the Quiet" "Recovered cut"
```

The original folder remains untouched. A failed write can leave a reserved folder with a hidden temporary file. Keep that folder for inspection and retry with another name. Back up projects, source media and exports independently of Git.

See the [regression guide](docs/regression.md), [Mac tools](docs/mac-tools.md), [contribution guide](CONTRIBUTING.md) and [security reporting instructions](SECURITY.md).

## License

[MIT](LICENSE) © 2026 The Emonad Foundation. See [third-party notices and asset scope](NOTICE.md).
