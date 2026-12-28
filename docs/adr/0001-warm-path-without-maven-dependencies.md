# ADR 0001: the warm path is built on the JDK alone, for now

Date: 13 Nov 2026. Status: accepted, revisit when Maven Central is reachable from the build machines.

## Context

The design doc names Aeron and Aeron Archive for messaging, SBE for encoding, Agrona, Spring Boot at the REST
edge and QuestDB as the tick store. The machines that build this project (the cloud workspace and the desktop
VM) cannot reach Maven Central or services.gradle.org, so none of those JVM libraries can be downloaded, and
sbe-tool cannot run to generate codecs. npm is reachable, so the React console is unaffected.

## Decision

Keep the architecture and the ports, and swap the implementations behind them for dependency-free equivalents.

| Design doc | Built now | Why it is close enough | How to switch back |
| --- | --- | --- | --- |
| Aeron IPC between engine and warm path | `platform/shm_ring.hpp` + `MappedRing.java`: an SPSC ring in a memory-mapped file, release/acquire on head and tail | Aeron IPC is exactly this (a ring in a mapped log buffer); one producer and one consumer per direction is all phase 4 needs | Replace the two ring adapters with Aeron publications/subscriptions; the message structs stay |
| SBE-generated codecs | `schemas/ipc_messages.hpp` (fixed layouts, static_asserts) and `Wire.java`, hand-written | Same zero-copy, read-in-place encoding; `ipc_selftest` + `WarmSelfTest codec` check every offset across the two languages | Write the SBE XML from the header, generate both sides, keep the cross-language test |
| Spring Boot REST edge | JDK `HttpServer` with virtual threads, Server-Sent Events for the stream | Five POST endpoints and one stream need no framework | Port `WebServer` to Spring MVC/WebFlux; the endpoints and JSON are the contract |
| QuestDB | ILP over TCP to QuestDB when it runs, otherwise the same ILP lines to `data/tickstore/*.ilp` | ILP needs only a socket; the files import into QuestDB later | Run QuestDB and start the warm path with `--tickstore questdb` |
| Gradle multi-module | One jar built by `warm/build.sh` (javac + jar); packages per bounded context | Same boundaries, enforced by package structure instead of module visibility | `build.gradle` per package once Gradle can download its wrapper |

## Consequences

- No third-party JVM code to audit or patch; the warm path is about 1,700 lines.
- We own the ring and codec correctness, which is why they have their own tests (ring wrap with 7,000 records
  through 4 KB, cross-language codec check in CI).
- Operator identity is a typed name and the server binds to localhost only. Before this leaves one desk PC it
  needs real authentication (SSO or mTLS) in front of the REST edge; that is not a library question.
