# 💛 FPS Optimization

A small, careful AML mod that helps **GTA San Andreas (Android, 64-bit)** run
smoother on weaker phones. Made with love for people who just want their game
to feel good again.

## What it does (v1.0.0)
- Finds oversized compressed textures (larger than `MAX_TEXTURE_SIDE`, default **512**)
  and skips their biggest mip level, so the GPU works with smaller textures.
  Less memory, less bandwidth, steadier FPS.
- Hooks OpenGL ES calls through libGTASA.so's GOT. **No hardcoded offsets**, so it
  isn't tied to one game build.
- Fail-safe: if a texture has no smaller level, it is uploaded unchanged.

## Not included yet
Shadow, particle and detail removal need memory patches for your exact
`libGTASA.so` (arm64) build. Send the game version and file size and they can be added.

## Install
1. Install **AML 2.10 (64-bit)**.
2. Build with GitHub Actions: push this folder to a repo, open **Actions → Build**,
   and download `libfps_optimization.so`.
3. Copy it to `Android/data/<game package>/files/mods/` (or wherever AML's `mods` folder is).
4. Launch the game. Check `adb logcat -s FPSOpt` for the "patched N GOT slots" line.

## Tweak
Edit `MAX_TEXTURE_SIDE` in `fps_optimization.cpp` (256 = faster and blurrier, 1024 = lighter effect).

## Honest notes
- This source was written without an Android device or NDK to test on. If it
  crashes, remove the `.so` and share the logcat output.
- If logcat shows `patched 0 GOT slots`, your libGTASA.so resolves GL differently
  (for example packed relocations). Share the log and it can be adapted.

With love, for smoother driving in Los Santos. 🚗💨
