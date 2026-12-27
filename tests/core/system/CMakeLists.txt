#
# qb - C++ Actor Framework
# Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#         http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

# -----------------------------------------------------------------------------
# qb-core SYSTEM tests — in-process qb::Main engine + event loop, NO external daemon.
# Registered through the shared tiered helper (tier:system + module:qb-core labels,
# system TIMEOUT, IDE folder). Feature tags per file: coroutine / init / patterns /
# slow / signal / serial / requires-multicore.
#
# NOTE: the files still listed flat at the bottom (SPLIT_PENDING) are large monoliths
# being decomposed into smaller files; they are registered as-is
# (tier:system) so the suite stays green until the split wave replaces them.
# -----------------------------------------------------------------------------

# --- engine / runtime -------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME main-lifecycle   SOURCES engine/main-lifecycle.cpp   DEPENDS ${PROJECT_NAME} LABELS signal serial requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME sigterm-shutdown SOURCES engine/sigterm-shutdown.cpp DEPENDS ${PROJECT_NAME} LABELS signal serial)
# `serial` + `signal`: drives Main::stop(), which is process-wide state. Its second case ASSERTS a
# wedge (a KillEvent-only no_default_events actor cannot be stopped), so it detaches one engine
# thread on purpose -- see the file header. Bounded, and it is what the corrected docs rest on.
qb_add_test(MODULE qb-core TIER system NAME no-default-events SOURCES engine/no-default-events.cpp DEPENDS ${PROJECT_NAME} LABELS signal serial)
# default-event-registry pins what the five default events must still do now that they dispatch
# through the actor registry (3.2, QB-174) instead of five per-type handler tables.
qb_add_test(MODULE qb-core TIER system NAME default-event-registry SOURCES engine/default-event-registry.cpp DEPENDS ${PROJECT_NAME})
# core-park-policy measures WHEN a latency>0 core parks, with a qb-io timer as its clock; a loaded
# host stretches every figure, so it runs alone.
qb_add_test(MODULE qb-core TIER system NAME core-park-policy SOURCES engine/core-park-policy.cpp DEPENDS ${PROJECT_NAME} LABELS serial)
# core-io-poll-interval pins the plumbing of the io poll cadence's knob from the initializer to the core's listener (QB-191).
qb_add_test(MODULE qb-core TIER system NAME core-io-poll-interval SOURCES engine/core-io-poll-interval.cpp DEPENDS ${PROJECT_NAME})
# core-park-wake measures what WAKES a parked core -- a readable socket, a cross-core push into a
# loop park, a cross-core push into a cv park -- against bounds a missed wake overshoots by the
# whole latency; its two push cases bring up a second VirtualCore, and its CPU-time assertion
# (parked, not polling) is meaningless on a loaded host, so it is both serial and multicore.
qb_add_test(MODULE qb-core TIER system NAME core-park-wake   SOURCES engine/core-park-wake.cpp   DEPENDS ${PROJECT_NAME} LABELS serial requires-multicore)
# actor-close-after-peer pins what a core's loop does with the descriptor of a connection an actor ended itself and
# died with (Huly QB-1270): an engine never waits for it, a core that lives on keeps it until the peer closes, a core
# that stops closes it before join() returns, and a destructor's close in a stopped core leaves nothing behind.
qb_add_test(MODULE qb-core TIER system NAME actor-close-after-peer SOURCES engine/actor-close-after-peer.cpp DEPENDS ${PROJECT_NAME})
# actor-udp-datagrams pins what a datagram is for an actor that is a UDP object (Huly QB-1284): the events one pass of
# its core delivers -- one iteration of its loop -- publish one datagram each, and one message too long is refused alone.
qb_add_test(MODULE qb-core TIER system NAME actor-udp-datagrams SOURCES engine/actor-udp-datagrams.cpp DEPENDS ${PROJECT_NAME})
# engine-io-smoke drives the LOGGING BACKEND itself -- it points the global logger at a throwaway
# temp path with qb::io::log::init() and reads the rolled files back. That namespace, and nanolog
# behind it, only exist when QB_WITH_LOGGING is ON, and the test uses them unguarded, so with
# logging off it does not compile: 14 x "'log' is not a class, namespace, or enumeration" plus
# 3 x "use of undeclared identifier 'nanolog'". Nothing caught that: no preset and no CI lane built
# with QB_WITH_LOGGING=OFF -- the `cmake` workflow's `nolog` row does now (Huly QB-1284). Registering it
# conditionally is the honest fix: with the backend compiled out there is nothing here to smoke-test.
#
if (QB_WITH_LOGGING)
    qb_add_test(MODULE qb-core TIER system NAME engine-io-smoke  SOURCES runtime/engine-io-smoke.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
endif ()

# This binary replaces the global allocation functions where the sanitizer runtime permits it.
if (NOT (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT APPLE
         AND (QB_SANITIZE MATCHES "thread|memory|dataflow" OR (QB_SANITIZE MATCHES "leak" AND NOT QB_SANITIZE MATCHES "address"))))
    qb_add_test(MODULE qb-core TIER system NAME allocation-refusal SOURCES engine/allocation-refusal.cpp
                DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
endif ()

# --- actor ------------------------------------------------------------------
# actor-add and actor-dependency each bring up a SECOND VirtualCore -- actor-add's
# BroadcastKillLeavesNoSurvivors puts its sender on core 0 and 1024 targets on core 1
# (actor/actor-add.cpp:968-971), and three of actor-dependency's cases run cores 0+1 to
# completion in actor/actor-dependency.cpp. Neither is guarded by
# hardware_concurrency(), so both belong under the shared qb-multicore lock the label derives.
qb_add_test(MODULE qb-core TIER system NAME actor-add        SOURCES actor/actor-add.cpp         DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME actor-dependency SOURCES actor/actor-dependency.cpp  DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME actor-callback   SOURCES actor/actor-callback.cpp    DEPENDS ${PROJECT_NAME})

# --- timer ------------------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME async-callback-ordering SOURCES timer/async-callback-ordering.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)

# --- messaging --------------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME messaging-api           SOURCES messaging/messaging-api.cpp           DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME messaging-reply-forward SOURCES messaging/messaging-reply-forward.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME messaging-oversize-event SOURCES messaging/oversize-event-probe.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME messaging-wide-event SOURCES messaging/wide-event.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME messaging-relocatable-payload SOURCES messaging/relocatable-payload.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME messaging-send-nontrivial SOURCES messaging/send-nontrivial-payload.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME messaging-push-reference-stability SOURCES messaging/push-reference-stability.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME messaging-dispatch-batch SOURCES messaging/dispatch-batch.cpp DEPENDS ${PROJECT_NAME})

# --- event ------------------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME service-event-ring SOURCES event/service-event-ring.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)

# --- coroutine --------------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME coroutine-basics   SOURCES coroutine/coroutine-basics.cpp   DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-core TIER system NAME coroutine-detached SOURCES coroutine/coroutine-detached.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME coroutine-scope    SOURCES coroutine/coroutine-scope.cpp    DEPENDS ${PROJECT_NAME} LABELS coroutine)
# `serial`: it swaps std::cerr's streambuf to read the diagnostic back, which is process-global.
qb_add_test(MODULE qb-core TIER system NAME coroutine-escaped-exception SOURCES coroutine/coroutine-escaped-exception.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine serial)
qb_add_test(MODULE qb-core TIER system NAME ask-roundtrip      SOURCES coroutine/ask-roundtrip.cpp      DEPENDS ${PROJECT_NAME} LABELS coroutine requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME ask-deadlines      SOURCES coroutine/ask-deadlines.cpp      DEPENDS ${PROJECT_NAME} LABELS coroutine)
qb_add_test(MODULE qb-core TIER system NAME ask-patterns       SOURCES coroutine/ask-patterns.cpp       DEPENDS ${PROJECT_NAME} LABELS coroutine requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME coroutine-resilience SOURCES coroutine/coroutine-resilience.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine patterns)

# --- lifecycle --------------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME actor-lifecycle-ordering SOURCES lifecycle/actor-lifecycle-ordering.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER system NAME kill-during-reap SOURCES lifecycle/kill-during-reap.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER system NAME actor-state-roundtrip    SOURCES lifecycle/actor-state-roundtrip.cpp    DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER system NAME actor-resource-cleanup   SOURCES lifecycle/actor-resource-cleanup.cpp   DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER system NAME actor-invalid-reference  SOURCES lifecycle/actor-invalid-reference.cpp  DEPENDS ${PROJECT_NAME})
# main-shutdown is the most exposed of the three that were missing `requires-multicore`: both of
# its cases build cores 0+1, start the engine ASYNC (`main.start(true)`) and then assert a
# WALL-CLOCK bound -- `elapsed.count() < 10` in both lifecycle/main-shutdown.cpp cases. A timing
# assertion measured on an oversubscribed engine is a timing assertion measuring the scheduler,
# not the shutdown path it names.
qb_add_test(MODULE qb-core TIER system NAME main-shutdown            SOURCES lifecycle/main-shutdown.cpp            DEPENDS ${PROJECT_NAME} LABELS slow requires-multicore)

# --- core hardening (range checks, customization points) --------------------
qb_add_test(MODULE qb-core TIER system NAME main-core-range            SOURCES core/main-core-range.cpp            DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER system NAME actor-customization-points SOURCES core/actor-customization-points.cpp DEPENDS ${PROJECT_NAME})

# --- concurrency ------------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME actor-message-serialization SOURCES concurrency/actor-message-serialization.cpp DEPENDS ${PROJECT_NAME})
qb_add_test(MODULE qb-core TIER system NAME qos1-backpressure           SOURCES concurrency/qos1-backpressure.cpp           DEPENDS ${PROJECT_NAME} LABELS slow requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME shutdown-saturation         SOURCES concurrency/shutdown-saturation.cpp         DEPENDS ${PROJECT_NAME} LABELS slow requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME shutdown-multibucket-residue SOURCES concurrency/shutdown-multibucket-residue.cpp DEPENDS ${PROJECT_NAME} LABELS slow requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME unhandled-event-disposal SOURCES concurrency/unhandled-event-disposal.cpp DEPENDS ${PROJECT_NAME})

# --- regression -------------------------------------------------------------
qb_add_test(MODULE qb-core TIER system NAME router-callback-regressions SOURCES regression/router-callback-regressions.cpp DEPENDS ${PROJECT_NAME})

# --- patterns (resilience / aggregate / saga / routing / pubsub / discovery) -
qb_add_test(MODULE qb-core TIER system NAME supervisor-strategies   SOURCES patterns/supervisor-strategies.cpp   DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER system NAME resilience-rate-limiter SOURCES patterns/resilience-rate-limiter.cpp DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME resilience-bulkhead     SOURCES patterns/resilience-bulkhead.cpp     DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME aggregate-scatter       SOURCES patterns/aggregate-scatter.cpp       DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME aggregate-quorum        SOURCES patterns/aggregate-quorum.cpp        DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME aggregate-batcher       SOURCES patterns/aggregate-batcher.cpp       DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME request-deadline        SOURCES patterns/request-deadline.cpp        DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME streaming-ask-stream    SOURCES patterns/streaming-ask-stream.cpp    DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME idempotency-answer      SOURCES patterns/idempotency-answer.cpp      DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME saga-cancel             SOURCES patterns/saga-cancel.cpp             DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME discovery-ping-require  SOURCES patterns/discovery-ping-require.cpp  DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
qb_add_test(MODULE qb-core TIER system NAME routing-dispatch        SOURCES patterns/routing-dispatch.cpp        DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER system NAME pubsub-fanout           SOURCES patterns/pubsub-fanout.cpp           DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER system NAME pubsub-dead-subscribers SOURCES patterns/pubsub-dead-subscribers.cpp DEPENDS ${PROJECT_NAME} LABELS patterns)
qb_add_test(MODULE qb-core TIER system NAME pubsub-subscriber-states SOURCES patterns/pubsub-subscriber-states.cpp DEPENDS ${PROJECT_NAME} LABELS patterns init)
# The shipped actor test kit, qb/testkit.h (Huly QB-57): one case runs its probe on core 1.
qb_add_test(MODULE qb-core TIER system NAME testkit                 SOURCES patterns/testkit.cpp                 DEPENDS ${PROJECT_NAME} LABELS patterns coroutine requires-multicore)
# qb::spawn_on / qb::Spawner (Huly QB-54): actors created on another core while the engine runs, driven by the kit.
qb_add_test(MODULE qb-core TIER system NAME spawn-on                SOURCES patterns/spawn-on.cpp                DEPENDS ${PROJECT_NAME} LABELS patterns coroutine requires-multicore)

# --- init (async onInit: state machine / stash / deadline / activation) ------
qb_add_test(MODULE qb-core TIER system NAME init-lifecycle     SOURCES init/init-lifecycle.cpp     DEPENDS ${PROJECT_NAME} LABELS init coroutine)
qb_add_test(MODULE qb-core TIER system NAME handler-throw      SOURCES messaging/handler-throw.cpp DEPENDS ${PROJECT_NAME} LABELS messaging requires-multicore TIMEOUT 120)
qb_add_test(MODULE qb-core TIER system NAME init-ask-gate      SOURCES init/init-ask-gate.cpp      DEPENDS ${PROJECT_NAME} LABELS init coroutine requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME init-service-actor SOURCES init/init-service-actor.cpp DEPENDS ${PROJECT_NAME} LABELS init coroutine)
qb_add_test(MODULE qb-core TIER system NAME init-stash-lifetime SOURCES init/init-stash-lifetime.cpp DEPENDS ${PROJECT_NAME} LABELS init coroutine)
qb_add_test(MODULE qb-core TIER system NAME init-patterns      SOURCES init/init-patterns.cpp      DEPENDS ${PROJECT_NAME} LABELS init coroutine)
qb_add_test(MODULE qb-core TIER system NAME init-multicore     SOURCES init/init-multicore.cpp     DEPENDS ${PROJECT_NAME} LABELS init coroutine requires-multicore)
qb_add_test(MODULE qb-core TIER system NAME init-deadline      SOURCES init/init-deadline.cpp      DEPENDS ${PROJECT_NAME} LABELS init coroutine slow requires-multicore serial)
qb_add_test(MODULE qb-core TIER system NAME init-stress        SOURCES init/init-stress.cpp        DEPENDS ${PROJECT_NAME} LABELS init coroutine slow)
qb_add_test(MODULE qb-core TIER system NAME init-handle        SOURCES init/init-handle.cpp        DEPENDS ${PROJECT_NAME} LABELS init coroutine)
qb_add_test(MODULE qb-core TIER system NAME init-ready-async   SOURCES init/init-ready-async.cpp   DEPENDS ${PROJECT_NAME} LABELS init coroutine)
# A wait on an activation that ends while the core ends that activation. Under AddressSanitizer it runs with every
# coroutine frame given back to the allocator (unpooled-frames below).
qb_add_test(MODULE qb-core TIER system NAME init-waiter-lifetime SOURCES init/init-waiter-lifetime.cpp DEPENDS ${PROJECT_NAME} LABELS init coroutine)
qb_add_test(MODULE qb-core TIER system NAME init-gate-edges    SOURCES init/init-gate-edges.cpp    DEPENDS ${PROJECT_NAME} LABELS init coroutine)
qb_add_test(MODULE qb-core TIER system NAME init-gate-disposal SOURCES init/init-gate-disposal.cpp DEPENDS ${PROJECT_NAME} LABELS init coroutine)
# The OTHER awaiter family in onInit: qb-io awaiters that cache their scheduler at SUSPEND time
# (connect / sleep), as opposed to the actor-surface awaiters every other init test uses, which
# resolve theirs at resume time via schedule_via_current. requires-multicore: each case runs a
# watchdog actor on its own core.
#
# TIMEOUT is EXPLICIT, and overriding the 600 s `requires-multicore` floor downwards is the point.
# Measured: 23 ms for all four cases healthy; a regression WEDGES the engine (the awaiter holds no
# cancellation token, so nothing in-band can end the run -- see the file's header), and this
# timeout is the only thing that reports it. Ten minutes to report a millisecond test is a worse
# report, not a safer one.
qb_add_test(MODULE qb-core TIER system NAME init-io-awaiters SOURCES init/init-io-awaiters.cpp DEPENDS ${PROJECT_NAME} LABELS init coroutine requires-multicore TIMEOUT 120)
qb_add_test(MODULE qb-core TIER system NAME init-clock         SOURCES init/init-clock.cpp         DEPENDS ${PROJECT_NAME} LABELS init coroutine)

qb_debug_message("Configured ${CMAKE_CURRENT_SOURCE_DIR} with the tiered test helper")
# actor-arena pins that the actor object comes from its core thread's thread_arena (QB-212): a burst
# of addRefActor lifetimes is a burst of arena blocks, the slabs return to the cache when the core
# stops, an over-aligned or large actor falls through, a class with its own operators keeps them.
qb_add_test(MODULE qb-core TIER system NAME actor-arena SOURCES engine/actor-arena.cpp DEPENDS ${PROJECT_NAME})
# request-operation pins the surface of the frame-free `qb::ask` (QB-214): direct await, laziness of a stored
# operation, the task<E> conversion (the ask_all shape), the variadic combinators and coro_with_timeout over
# operations (when_any reclaiming a parked loser), the emplace form, the timeout.
qb_add_test(MODULE qb-core TIER system NAME request-operation SOURCES patterns/request-operation.cpp DEPENDS ${PROJECT_NAME} LABELS patterns coroutine)
# actor-arena-poison exists in an AddressSanitizer build only (Huly QB-217): the arena poisons a block on its
# free list under ASan, and this death test reads a reaped actor through the pointer its constructor leaked --
# the report must say use-after-poison. A capability gate, not a skip: elsewhere there is nothing to observe.
if(QB_SANITIZE MATCHES "address")
    qb_add_test(MODULE qb-core TIER system NAME actor-arena-poison SOURCES engine/actor-arena-poison.cpp DEPENDS ${PROJECT_NAME})
endif()
# core-stats pins Actor::getCoreStats() (Huly QB-162): every count conserves -- a cross-core exchange
# counts each push and each direct reply once, same-core traffic is received and never sent, a QoS-0 burst
# into a blocked core is published or dropped (the sink receives exactly the published), a QoS-2 burst loses
# nothing and reports its backpressure, a send/reply/forward refused by a full ring is one blocked attempt (QB-356),
# io callbacks and passes are counted, a core's io callbacks being its own on a reused thread (QB-357).
qb_add_test(MODULE qb-core TIER system NAME core-stats SOURCES engine/core-stats.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
# dead-letters pins the dead-letter path (Huly QB-163): every event that reaches no actor is counted and reported
# with its exact reason -- not_found / unhandled whichever router path dropped it, a removed actor's id (the
# same-pass window before its reap stays unreported, and a broadcast reports nothing), a failed async init's stash,
# a full stash, the residue for a stopped core, a broadcast to a core the engine does not run (QB-268) -- and a
# throwing handler is contained.
qb_add_test(MODULE qb-core TIER system NAME dead-letters SOURCES engine/dead-letters.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
# pass-timing pins CoreInitializer::setPassTiming (Huly QB-165): a timed core counts every completed pass and shows
# a stall inside a handler as its longest and recent-worst pass; the park is not a pass; an untimed core reports zero.
# serial: it measures how long passes take, and a neighbour's load stretches them.
qb_add_test(MODULE qb-core TIER system NAME pass-timing SOURCES engine/pass-timing.cpp DEPENDS ${PROJECT_NAME} LABELS serial)
# death-watch pins Actor::watch (Huly QB-51): one DownEvent after the destructor, same core and across cores; an id
# with no actor answers unknown, a stopped core core_stopped; init failures say why; unwatch and a watcher that dies
# first deliver nothing (no dead letter anywhere); a recycled id can be watched again; shutdown with watches in place; a
# stopping core tells only the cores that watched it: a core that never talked takes in no event (QB-203).
qb_add_test(MODULE qb-core TIER system NAME death-watch SOURCES engine/death-watch.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
# coroutine-offload pins ScopedCoroContext::offload (Huly QB-69): a kill ends the WAIT, not the call -- the killed
# actor's coroutine unwinds with cancelled_error while its call still runs, nothing after its co_await runs, and the
# call's result is discarded on the core when it returns. The qb-io half is qb-io-test-system-offload.
qb_add_test(MODULE qb-core TIER system NAME coroutine-offload SOURCES coroutine/coroutine-offload.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
# coroutine-dump pins an actor's named coroutine in its core's dump (Huly QB-71): spawn(name, fn), tracking turned on
# for the core, the named root and, at the end of its chain, an ask. The qb-io half is qb-io-test-system-suspension-tracking.
qb_add_test(MODULE qb-core TIER system NAME coroutine-dump SOURCES coroutine/coroutine-dump.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
# service-registration pins the service registry (Huly QB-1007): no reader of a service id loads
# ServiceActor<Tag>::ServiceIndex, which is 0 until its unordered initialiser has run -- an addActor<Service> made from
# a global initialiser and the three runtime readers all see the registered id; naming a tag registers it before the
# cores exist; a tag first registered while a core is alive is refused (a death test in debug) and accepted again
# once every core is gone. Single-core engines on the calling thread.
qb_add_test(MODULE qb-core TIER system NAME service-registration SOURCES actor/service-registration.cpp DEPENDS ${PROJECT_NAME})
# flush-yields-to-inbound pins the flush's backpressure rule (Huly QB-979): a core whose peer's ring is full and
# that has inbound work -- a self-addressed chain -- tries the head once per pass while the peer is held still.
# After two full warmup passes, 64 measured passes require 64 refusals (513 each without the rule); FIFO stays whole.
qb_add_test(MODULE qb-core TIER system NAME flush-yields-to-inbound SOURCES concurrency/flush-yields-to-inbound.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
# flush-wait-is-bounded pins the limit in time of the flush's wait for a full ring (Huly QB-1370): where a yield costs a time
# slice, a pass makes one, 66 attempts, not 448 of them, and a pass that no longer waits, its core having work of its own, still
# makes one. On POSIX the executable defines the sched_yield() that qb-core calls, which a shared qb-core on Mach-O does not
# bind to.
if(NOT (APPLE AND QB_BUILD_SHARED_LIBS))
    qb_add_test(MODULE qb-core TIER system NAME flush-wait-is-bounded SOURCES concurrency/flush-wait-is-bounded.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
endif()
# engine-restart-faults and engine-restart-mailboxes pin that an engine started after another one in the same process
# builds its per-core buffers in memory its predecessor left faulted (Huly QB-1012): the router's tables, the actor
# registry, the kill queues and the broadcast snapshot of a 40 000-actor core in the first, re-faulted by every engine
# after the first when they lived in malloc; in the second, the mailbox rings of a 16-core engine whose pairs all talk
# -- a lap of every ring, each core's mailbox finding its own block again (Huly QB-203), with separate bounds
# for startup and for the senders. The second engine of a fresh process is judged, a binary of its own because
# only a fresh process decided the eager rings' fate the same way every time. Both count page faults, never time. A
# sanitizer replaces the allocator whose behaviour they count, so neither exists in a sanitizer build -- a capability
# gate, like actor-arena-poison's; the per-thread count of the second is Linux's.
if(NOT QB_SANITIZE AND (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32))
    qb_add_test(MODULE qb-core TIER system NAME engine-restart-faults SOURCES engine/engine-restart-faults.cpp DEPENDS ${PROJECT_NAME})
endif()
if(NOT QB_SANITIZE AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    qb_add_test(MODULE qb-core TIER system NAME engine-restart-mailboxes SOURCES engine/engine-restart-mailboxes.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
endif()
# mailbox-footprint pins what an engine holds before its first event (Huly QB-203): an engine of 64 idle cores grows the
# process's resident memory (Windows: also its private commit) by a page per ring and a budget per core, not by a whole
# mailbox ring per pair of cores, measured after a warm-up engine and a region_cache::trim(). Counts bytes, never time; a
# platform with no reading skips. The mechanism is qb-core-test-unit-mpsc-ring-allocation.
qb_add_test(MODULE qb-core TIER system NAME mailbox-footprint SOURCES engine/mailbox-footprint.cpp DEPENDS ${PROJECT_NAME})
# core-affinity pins where a VirtualCore's thread runs, read back from the OS (Huly QB-1081, QB-1082, QB-1083): default
# cores take the CPUs of the mask their thread inherits in order, an explicit CPU outside that mask is left out, start(false)
# puts the calling thread's affinity back, and start() warns on stderr when more cores spin at latency 0 than the process
# can run. Each case narrows the inherited mask itself (the calling thread's on Linux, the process's on Windows).
qb_add_test(MODULE qb-core TIER system NAME core-affinity SOURCES core/core-affinity.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore)
# ask-self: an ask addressed to the asking actor itself, in every form (Huly QB-1100).
qb_add_test(MODULE qb-core TIER system NAME ask-self SOURCES coroutine/ask-self.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
# queued-wake-ask: a coroutine of a program's own type destroyed once its ask or its stream has woken it (Huly QB-1292).
qb_add_test(MODULE qb-core TIER system NAME queued-wake-ask SOURCES coroutine/queued-wake-ask.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
# ask-exit-teardown pins `exit()` from an actor's coroutine (Huly QB-1246): resumed by the core's drain, inline by
# its `ask` reply or by hand for an `onInit()`, it destroys no frame and resumes none -- the thread's scheduler
# abandons, in a child process -- and a scheduler the resumed coroutine built for itself destroys what it owns.
qb_add_test(MODULE qb-core TIER system NAME ask-exit-teardown SOURCES coroutine/ask-exit-teardown.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
# metrics-scrape pins qb::metrics::Registry and scrape() (Huly QB-154): every core answers through the scraping
# actor's own registry, a core without a registry is reported down instead of failing the scrape, a throwing source
# is contained and counted, a reset source is gone, and a core with no registry refuses to scrape.
qb_add_test(MODULE qb-core TIER system NAME metrics-scrape SOURCES engine/metrics-scrape.cpp DEPENDS ${PROJECT_NAME} LABELS requires-multicore coroutine)
# delay-clock pins the delays qb-core measures -- an activation deadline, a supervisor's restart window, a qb::deadline,
# the clock ask_guarded and rate_limiter::acquire read -- to the monotonic clock (Huly QB-1199). It steps the time of day
# by defining std::chrono::system_clock::now() in its own executable, which qb-core's qb::wall_now() calls bind to when
# the standard library compiles now() out of line (libc++, a shared libstdc++) and qb-core is static, or shared on ELF
# (the executable's definition interposes): not MSVC's STL (now() is header code), not a shared qb-core on Mach-O, not a
# statically linked standard library (its chrono object defines now() beside the steady clock qb reads: a duplicate
# definition at the link, not a silent pass -- flags a toolchain file or target_link_options adds are not seen here).
if(NOT WIN32 AND NOT (APPLE AND QB_BUILD_SHARED_LIBS) AND NOT " ${CMAKE_EXE_LINKER_FLAGS} ${CMAKE_CXX_FLAGS} " MATCHES "static-libstdc|static-libc\\+\\+| -static ")
    qb_add_test(MODULE qb-core TIER system NAME delay-clock SOURCES engine/delay-clock.cpp DEPENDS ${PROJECT_NAME} LABELS init patterns serial)
endif()
# unpooled-frames is the control of QB_TEST_UNPOOLED_FRAMES=1 (../CMakeLists.txt, Huly QB-1284): with the variable, a read
# of a dead coroutine frame on a core's thread is a heap-use-after-free the sanitizer reports. AddressSanitizer builds only.
if(QB_SANITIZE MATCHES "address" AND NOT WIN32)
    qb_add_test(MODULE qb-core TIER system NAME unpooled-frames SOURCES coroutine/unpooled-frames.cpp DEPENDS ${PROJECT_NAME} LABELS coroutine)
    set_tests_properties(qb-core-test-system-unpooled-frames qb-core-test-system-init-waiter-lifetime
                         PROPERTIES ENVIRONMENT "QB_TEST_UNPOOLED_FRAMES=1")
endif()
