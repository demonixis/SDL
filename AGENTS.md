# AGENTS.md

Guidelines for working in this `demonixis/SDL` fork (`enhanced` branch).

## Scope and workflow

- Write code, comments, documentation, diagnostics, and commit messages in English. Match the user's language in conversation.
- Keep this fork strictly application-agnostic: never commit application-specific code, identifiers, paths, assets, or references to any downstream project in source files, comments, documentation, or commit messages. All GPU and VR/XR enhancements must be generic and reusable by any SDL3 application.
- Keep changes minimal, modular, and easy to rebase or merge against upstream `libsdl-org/SDL` `main`.
- Follow upstream SDL3 C / Objective-C conventions (`SDL_malloc`/`SDL_calloc`/`SDL_free`, `SDL_zero`, `SDL_SetError`, `SDL_GetError`, proper platform guards such as `HAVE_GPU_OPENXR`, `SDL_GPU_VULKAN`, `SDL_GPU_METAL`, and `SDL_GPU_D3D12`).
- When adding new public SDL3 APIs, follow SDL3 naming (`SDL_GPU*`, `SDL_PROP_GPU_*`) and update `src/dynapi/` accordingly so both static and shared builds stay consistent.
- Guard optional extensions behind runtime capability queries so unsupported hardware or drivers degrade gracefully.

## Documentation (`ENHANCEMENTS.md`)

- Update `ENHANCEMENTS.md` whenever a **major** enhancement, feature, or significant behavioral change is added or redesigned.
- Do **not** list minor bug fixes, small cleanups, refactors, or routine maintenance in `ENHANCEMENTS.md` — the git history covers those.

## Commits and validation

- Make focused, atomic commits using the configured Git identity. Do not add AI attribution trailers or alter the author.
- Verify that changes compile cleanly both with XR enabled and disabled (and without breaking non-target backends such as Metal, Vulkan, D3D12, iOS, or Android).
