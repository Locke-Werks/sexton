# Provenance

| File | Source | What was taken |
| --- | --- | --- |
| tracer.cpp | Ring0 `src/core/etw_sampler.cpp` | Session lifecycle: `PropsBuf`/`fill_props` properties buffer, stop-orphan-and-retry on `ERROR_ALREADY_EXISTS`, `OpenTraceW` before starting the consumer thread, `ControlTrace(STOP)` then `CloseTrace` then join in `stop()`. Adapted from the NT Kernel Logger to a private named session ("Sexton-History") on the Microsoft-Windows-Kernel-File and Microsoft-Windows-Kernel-Process manifest providers. Event decoding is new (TDH by property name). |

Ring0 has no Kernel-File consumer; its ETW code covers DiskIo/TcpIp/Thread only.
