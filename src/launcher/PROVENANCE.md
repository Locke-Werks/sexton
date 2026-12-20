Code adapted from Locke Werks' Ossuary:

- src/key_hook.cpp: WinKeyFilter logic, IntegrityOf, OwnIntegrity, ForegroundTakesOurInput, ReplayWinUp, mask key, hook thread setup. From shellcore/shell_keys.cpp and shellcore/shell_keys.h. Snap keys, Ctrl+Esc, Alt+Tab and RegisterHotKey parts removed; key buffering and replay are new.
- src/ranking.cpp: SearchKey, MatchScore and the match tiers. From shell/app_search.cpp and shell/app_search.h. Strong match, question, web address and web-row rules are new.
- src/shell.cpp: ComApartment, TakeDisplayName, shell:AppsFolder enumeration. From shell/apps_folder.cpp. Settings pages, unelevated launch, browser detection and step-aside are new.
- demo/main.cpp: the AttachThreadInput foreground fallback, after ForceForeground in shell/shell_focus.cpp.
