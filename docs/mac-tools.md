# Mac performance capture and rendering

Run these examples from the checkout after building the Mac tools. Use your own trusted input files. The Bloodshot launcher may build additional tools the first time you call it.

## Motion capture

For a trusted skinned Y-up T-pose with unique Mixamo bone names and a matching Bloodshot landmark take, install Assimp and use a fresh output directory.

    mac/bs performance mocap "$PWD/take.json" --mannequin "$PWD/actor.fbx" -o "$PWD/solved"

## Inspect a capture

Use the resulting GLB for inspection. The optional Godot check requires the entire capture directory and a local Godot installation.

    mac/bs performance verify "$PWD/solved/capture.glb"
    mac/bs performance godot-check "$PWD/solved"

## External plates

The Blender adapter requires a separately installed Baku runtime. Use only trusted projects. Scene files can reference other files on disk. Import a frozen EXR sequence with its take manifest and keep the frame directories together.
