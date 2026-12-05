# PSQGlide

SKSE plugin (CommonLibSSE-NG, Skyrim SE/AE) used by the "PSQ Succubus Double Jump" mod: while the Papyrus script
enables glide and the player is airborne, it clears the character controller's fall timer every frame (prevents
the engine from "landing" a slowly falling actor mid-air) and caps the downward speed.

Papyrus API (`PSQDJ_Native`, global native): `SetGlide(Bool, Float maxFallSpeed)`, `IsSupported()`,
`GetVerticalSpeed()`, `GetVersion()`.

Build: GitHub Actions (`.github/workflows/build.yml`) or locally with Visual Studio 2022, CMake 3.24+, Git:

```
python tools/fetch_dependencies.py
cmake -S . -B build -A x64
cmake --build build --config Release
```

Note: if the environment variable `NoDefaultCurrentDirectoryInExePath` is set (Claude Code sets it), DirectXTK's
shader step (`CompileShaders.cmd`) fails with "no such file or directory". Clear it before building, e.g. in PowerShell
`Remove-Item Env:NoDefaultCurrentDirectoryInExePath`.

License: GPL-3.0-or-later. Dependency setup and the fall-timer technique follow Wingflight
(https://github.com/RoVerehr/Wingflight, GPL-3.0-or-later).
