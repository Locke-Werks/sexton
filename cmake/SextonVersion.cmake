# Single source of truth for the version: project(), the VERSIONINFO resource,
# and later the installer tag check all derive from it.
set(SEXTON_VERSION_MAJOR 0)
set(SEXTON_VERSION_MINOR 1)
set(SEXTON_VERSION_PATCH 0)

set(SEXTON_VERSION "${SEXTON_VERSION_MAJOR}.${SEXTON_VERSION_MINOR}.${SEXTON_VERSION_PATCH}")
set(SEXTON_VERSION_RC "${SEXTON_VERSION_MAJOR},${SEXTON_VERSION_MINOR},${SEXTON_VERSION_PATCH},0")
set(SEXTON_VERSION_RC_STR "${SEXTON_VERSION}.0")

set(SEXTON_PRODUCT   "Sexton")
set(SEXTON_COMPANY   "Locke Werks")
set(SEXTON_COPYRIGHT "Copyright (C) 2026 Locke Werks")
