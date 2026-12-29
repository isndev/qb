/*
 * qb - C++ Actor Framework
 * Copyright (c) 2011-2026 qb - isndev (cpp.actor). All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*!
 * @mainpage QB Actor Framework: High-Performance C++20/23 Concurrent Systems
 * @image html logo.svg width=250px
 *
 * Welcome to the official documentation for the **QB Actor Framework** — a modern **C++20/23**
 * toolkit for crafting powerful, scalable, and maintainable concurrent and distributed
 * applications.
 *
 * QB empowers developers to build responsive, high-performance systems by elegantly integrating
 * the **Actor Model** with a robust **Asynchronous I/O Engine** and native **C++20/23
 * coroutine support**. Whether you are tackling real-time data processing, complex network
 * services, or large-scale distributed computations, QB provides the abstractions and tooling
 * to simplify development and maximise efficiency.
 *
 * This site offers a comprehensive guide — from foundational concepts and API reference to
 * practical examples and advanced usage patterns.
 *
 * ---
 *
 * @section main_highlights Key Highlights
 *
 * | Feature | Description |
 * |---------|-------------|
 * | **Actor Model** | Isolated, message-driven concurrent entities (`qb::Actor`) |
 * | **Event System** | Type-safe, zero-copy inter-actor messaging (`qb::Event`) |
 * | **Multi-Core Engine** | Lock-free MPSC scheduling across `qb::VirtualCore` threads |
 * | **Async I/O** | Integrated non-blocking I/O (TCP, UDP, SSL, files) via `qb-io` |
 * | **C++20 Coroutines** | `actor.spawn()` (scoped) / `actor.spawn_detached()` for co-routine-based async flows |
 * | **Service Actors** | Singleton actors per core with automatic discovery |
 * | **CPU Affinity** | Fine-grained thread-to-core pinning via `CoreInitializer` |
 * | **Graceful Shutdown** | Register for `qb::SignalEvent` to handle `qb::Main::stop()`, SIGINT and SIGTERM |
 *
 * ---
 *
 * @section main_project_readme Project README
 *   For a broad overview, features, a quick code example, and top-level navigation,
 *   please start with the main **[Project README](https://github.com/isndev/qb/blob/main/README.md)**.
 *
 * @section main_getting_started Getting Started Fast
 * - **New to QB?** Begin with the **[Introduction Section Overview](https://github.com/isndev/qb/blob/main/readme/1_introduction/README.md)**.
 * - Jump right in: **[Step-by-Step Getting Started Guide](https://github.com/isndev/qb/blob/main/readme/6_guides/getting_started.md)**.
 *
 * ---
 *
 * @section main_documentation_structure Navigating The Documentation
 *
 * The documentation is organised into the following key areas:
 *
 * - **1. Introduction**
 *      - [Introduction Overview](https://github.com/isndev/qb/blob/main/readme/1_introduction/README.md)
 *      - [Framework Overview](https://github.com/isndev/qb/blob/main/readme/1_introduction/overview.md)
 *      - [Core Philosophy](https://github.com/isndev/qb/blob/main/readme/1_introduction/philosophy.md)
 *
 * - **2. Core Concepts**
 *      - [Core Concepts Overview](https://github.com/isndev/qb/blob/main/readme/2_core_concepts/README.md)
 *      - [Actor Model](https://github.com/isndev/qb/blob/main/readme/2_core_concepts/actor_model.md)
 *      - [Event System](https://github.com/isndev/qb/blob/main/readme/2_core_concepts/event_system.md)
 *      - [Async I/O Model](https://github.com/isndev/qb/blob/main/readme/2_core_concepts/async_io.md)
 *      - [Concurrency & Parallelism](https://github.com/isndev/qb/blob/main/readme/2_core_concepts/concurrency.md)
 *
 * - **3. QB-IO Module (Asynchronous I/O & Utilities)**
 *      - [QB-IO Overview](https://github.com/isndev/qb/blob/main/readme/3_qb_io/README.md)
 *      - [QB-IO Features](https://github.com/isndev/qb/blob/main/readme/3_qb_io/features.md)
 *      - [QB-IO Async Engine](https://github.com/isndev/qb/blob/main/readme/3_qb_io/async_system.md)
 *      - [QB-IO C++20 Coroutines](https://github.com/isndev/qb/blob/main/readme/3_qb_io/coroutines.md)
 *      - [QB-IO Transports](https://github.com/isndev/qb/blob/main/readme/3_qb_io/transports.md)
 *      - [QB-IO Protocols](https://github.com/isndev/qb/blob/main/readme/3_qb_io/protocols.md)
 *      - [QB-IO SSL/TLS](https://github.com/isndev/qb/blob/main/readme/3_qb_io/ssl_transport.md)
 *      - [QB-IO Utilities](https://github.com/isndev/qb/blob/main/readme/3_qb_io/utilities.md)
 *
 * - **4. QB-Core Module (Actor Engine)**
 *      - [QB-Core Overview](https://github.com/isndev/qb/blob/main/readme/4_qb_core/README.md)
 *      - [QB-Core Features](https://github.com/isndev/qb/blob/main/readme/4_qb_core/features.md)
 *      - [Mastering qb::Actor](https://github.com/isndev/qb/blob/main/readme/4_qb_core/actor.md)
 *      - [Event Messaging](https://github.com/isndev/qb/blob/main/readme/4_qb_core/messaging.md)
 *      - [Engine: Main & VirtualCore](https://github.com/isndev/qb/blob/main/readme/4_qb_core/engine.md)
 *      - [Actor Patterns & Utilities](https://github.com/isndev/qb/blob/main/readme/4_qb_core/patterns.md)
 *
 * - **5. Core & IO Integration**
 *      - [Core & IO Integration Overview](https://github.com/isndev/qb/blob/main/readme/5_core_io_integration/README.md)
 *      - [Async Ops in Actors](https://github.com/isndev/qb/blob/main/readme/5_core_io_integration/async_in_actors.md)
 *      - [Network-Enabled Actors](https://github.com/isndev/qb/blob/main/readme/5_core_io_integration/network_actors.md)
 *      - **Example Analyses**
 *          - [Example Analyses Overview](https://github.com/isndev/qb/blob/main/readme/5_core_io_integration/examples/README.md)
 *          - [Example: TCP Chat](https://github.com/isndev/qb/blob/main/readme/5_core_io_integration/examples/chat_tcp_analysis.md)
 *          - [Example: File Processor](https://github.com/isndev/qb/blob/main/readme/5_core_io_integration/examples/file_processor_analysis.md)
 *          - [Example: Message Broker](https://github.com/isndev/qb/blob/main/readme/5_core_io_integration/examples/message_broker_analysis.md)
 *
 * - **6. Developer Guides**
 *      - [Developer Guides Overview](https://github.com/isndev/qb/blob/main/readme/6_guides/README.md)
 *      - [Getting Started](https://github.com/isndev/qb/blob/main/readme/6_guides/getting_started.md)
 *      - [Design Patterns Cookbook](https://github.com/isndev/qb/blob/main/readme/6_guides/patterns_cookbook.md)
 *      - [Advanced Usage](https://github.com/isndev/qb/blob/main/readme/6_guides/advanced_usage.md)
 *      - [Performance Tuning](https://github.com/isndev/qb/blob/main/readme/6_guides/performance_tuning.md)
 *      - [Error Handling](https://github.com/isndev/qb/blob/main/readme/6_guides/error_handling.md)
 *      - [Resource Management](https://github.com/isndev/qb/blob/main/readme/6_guides/resource_management.md)
 *
 * - **7. Reference**
 *      - [Reference Overview](https://github.com/isndev/qb/blob/main/readme/7_reference/README.md)
 *      - [API Overview](https://github.com/isndev/qb/blob/main/readme/7_reference/api_overview.md)
 *      - [Building QB](https://github.com/isndev/qb/blob/main/readme/7_reference/building.md)
 *      - [Testing QB](https://github.com/isndev/qb/blob/main/readme/7_reference/testing.md)
 *      - [FAQ](https://github.com/isndev/qb/blob/main/readme/7_reference/faq.md)
 *      - [Glossary](https://github.com/isndev/qb/blob/main/readme/7_reference/glossary.md)
 *      - [Concurrency Primitives](https://github.com/isndev/qb/blob/main/readme/0_foundations/concurrency_primitives.md)
 *      - [QB-IO: Async & Lifecycle Invariants](https://github.com/isndev/qb/blob/main/readme/7_reference/io_invariants.md)
 *
 * ---
 *
 * ---
 *
 * @section main_build_status Build Status
 *   qb is built and tested on every change by its [GitHub Actions lanes](https://github.com/isndev/qb/actions):
 *   the suites, the installed package, the ABI fingerprint, the documentation, the sanitizers and the coverage.
 *
 * #### License
 *   Apache Version 2
 */