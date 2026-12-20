# Provenance

No files in `agent/` were copied from Ossuary, Strata, Ring0 or any other
repository. Third-party code enters only as Cargo dependencies: `serde_json`,
`libc`, `blake3`, `sha2` (crates.io). Archive decoding uses the Debian `7zip`
package already installed on the host; nothing from 7-Zip is linked.
