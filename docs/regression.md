# Editor regression

Use the [build guide](../README.md) first. Run on a Mac with an active display, working Metal and audio. This test starts the real worker, edits a temporary project and exports a short movie. It refuses an existing project, export, runtime or Git directory. Keep the generated artifacts private.

```sh
(
set -eu
run="$(mktemp -d "${TMPDIR:-/tmp}/bloodline.XXXXXXXX")/trial.noindex/Bloodline"
mkdir -p "$run"
export BLOOD_BIN="$PWD/.tools/blood/bin/blood"
export BLOOD_STD_STORE="$PWD/.tools/blood/bin/std-store"
export PATH="/opt/homebrew/opt/ffmpeg-full/bin:$PATH"
(cd studio && "$BLOOD_BIN" build studio.regression.main -o "$run/regression")
cp -cR .engine assets dist mac .tools studio Bloodline "$run/"
cd "$run"
printf '%s\n' bloodline-regression > isolated-run.txt
printf 'Evidence folder %s\n' "$run"
./regression
for file in exports/*.mp4
do
  ffprobe -v error -show_streams "$file"
  ffmpeg -v error -xerror -i "$file" -f null -
done
)
```

Check three window sizes, worker restart, seeking, keyframes, split, drag, undo, redo, persistence and repeated stills. The short delivery should contain 60 video frames at 960 × 540 and 24 fps, plus 48 kHz stereo audio. Review the movie by eye and ear before judging presentation quality.

## Release checks

- Use a clean checkout, fresh home and cache. Check the library, version, startup, sample cut, Native Film build and parameters. Verify any bundle with `codesign --verify --strict`.
- In a disposable folder, remove a primary cut or corrupt it. Check that recovery to a new name preserves the original files. Test invalid sources, name collisions and write failures.
- Disconnect a copy of a source and try a read-only export directory. Interrupt a render in a separate test workspace. Check every input hash, ensure no partial delivery appears and decode a successful retry.
- Inspect the tracked files and archive, check asset distribution permissions and enable private vulnerability reporting before making the repository public. Keep credentials, user media, caches and local test logs private.
