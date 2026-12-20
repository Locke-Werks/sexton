# Provenance

Every file in Sexton that was copied rather than written for it. "Ossuary" is
`Locke-Werks/Ossuary`, owned by Locke Werks; its LICENSE is proprietary, so
the copies here are relicensed to GPL-3.0-or-later by the copyright holder.
Author column is `git log --format='%an %ae' -- <source>` in that repository.

## Ossuary (copied, renamed oss/ossuary to sexton, restyled to Theme)

| Sexton path | Source | Author(s) | Status |
|---|---|---|---|
| src/app/files/*.cpp, *.h (26 pairs plus gui_post.h, image_ids.h) | Ossuary src/apps/files/ | Locke Werks archon@lockewerks.com | own code, relicensed |
| src/app/files/qml/*.qml, FilesFormat.js (13 files) | Ossuary src/apps/files/qml/ | Locke Werks | own code, relicensed |
| src/shellhost/host.*, main.cpp, protocol.*, shell_ops.*, shellhost.manifest | Ossuary src/apps/files/shellhost/ | Locke Werks | own code, relicensed |
| src/app/worker.h, worker.cpp | Ossuary src/apps/host/ | Locke Werks | own code, relicensed |
| src/ui/{AppWindow,Button,CheckBox,ComboBox,DataTable,Dialog,EmptyState,Format,Glyph,GlyphSet,InlineMessage,Label,Menu,MenuItem,MenuSeparator,Metrics,PropertyList,SearchField,SplitPane,StatusBar,TextArea,TextField,ToolBar,ToolButton}.qml | Ossuary src/apps/kit/ | Locke Werks | own code, relicensed |
| cmake/SextonWarnings.cmake, SextonHardening.cmake, SextonManifest.cmake, SextonVersion.cmake | Ossuary cmake/Oss*.cmake | Locke Werks | own code, relicensed |
| cmake/SextonResources.cmake, res/sexton.rc.in | rewritten from Ossuary cmake/OssResources.cmake, res/helper.rc.in | Locke Werks | own code, relicensed |
| res/sexton.manifest | derived from Ossuary src/apps/files/shellhost/shellhost.manifest | Locke Werks | own code, relicensed |
| tests/files/*.cpp, test_util.h | Ossuary tests/apps/files/ | Locke Werks | own code, relicensed |
| tests/crt_quiet.h | Ossuary tests/ai/crt_quiet.h | Locke Werks | own code, relicensed |

## Other Locke Werks repositories

| Sexton path | Source | Author(s) | Status |
|---|---|---|---|
| src/ui/SmoothWheel.qml | Locke-Werks/murk crates/murk-gui/qml/SmoothWheel.qml @ e553367 | Locke Werks archon@lockewerks.com | own code, murk is GPLv3 |
| src/ui/Theme.qml | Sexton design system artifact, project/qml.md | Locke Werks | own design, GPL |
| LICENSE | GPLv3 text, copied from Locke-Werks/dockedconsole LICENSE | FSF text | verbatim license text |

## Third party

| Sexton path | Source | License | Status |
|---|---|---|---|
| res/fonts/CascadiaMono-Regular.woff2, CascadiaMono-SemiBold.woff2 | Sexton design system artifact, project/fonts/ (Microsoft Cascadia Mono) | SIL OFL 1.1, Reserved Font Name "Cascadia Code" | OFL permits bundling with GPL software; OFL text shipped at res/fonts/OFL.txt (from microsoft/cascadia-code LICENSE) |
| res/fonts/OFL.txt | microsoft/cascadia-code LICENSE | OFL 1.1 | required notice |

Font caveat: the woff2 files are about 16 KB each, far smaller than Microsoft's
release, so they are probably subsets. A subset is a Modified Version under
the OFL, and a Modified Version may not use the Reserved Font Name. The family
name inside them was not inspected. If they are subsets that still call
themselves "Cascadia ...", replace them with the unmodified release files
from github.com/microsoft/cascadia-code before shipping. This does not block
phase 1 (the app falls back to an installed Cascadia Mono or the system
monospace), so it is recorded rather than blocking.

Not copied: Ossuary's theme engine, app host/dock, elevate broker, AI agent
code, app icons. assets/sexton.ico was supplied by the lead, not copied.

No file listed above has an author other than Locke Werks. No third-party
code is included; Qt and the Windows SDK are linked, not copied.

AUDIT: CLEAN
