# HoloNight File Browser

Before changing shared file views and selection, read the umbrella theme usage rules
([coordinated checkout](../docs/design/theme-usage.md) · [standalone](https://github.com/lebedenko/holonight/blob/main/docs/design/theme-usage.md)).

## Codex session scope

The repository where the session starts defines its scope for the entire session.
Start cross-repository work and umbrella work, including changing component
pins and coordinated installation, from the HoloNight umbrella root.

If the session starts in a component checkout or any directory within it,
keep edits, Git operations, and verification scoped to that component. If the
task requires work in the umbrella or another component, stop and tell the
user which work must be done from a new session at the umbrella root. Changing
directories or invoking tools against another checkout does not broaden the
session's scope.

Read CONTRIBUTING.md. This independent provider owns shared browsing, selection,
search, storage browsing and preview primitives. Keep application settings, commands,
navigation policy and window composition in consumers. Native path bytes identify
entries; display strings do not.

Preserve the HolonightFileBrowser package, Core/Quick targets and Holonight.FileBrowser
QML import. Keep optional dependencies out of Core. Verify installed C++/QML consumers
and Core-only builds. System installation and ownership transfer belong to the umbrella.
Use Conventional Commits. Publication and umbrella pin updates require authorization.
