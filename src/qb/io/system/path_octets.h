/**
 * @file qb/io/system/path_octets.h
 * @brief The octets that name a path to a call that takes a char string: one conversion for the Unix sockets, OpenSSL and the loop's watchers
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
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
 * @ingroup IO
 */

#ifndef QB_IO_SYSTEM_PATH_OCTETS_H_
#define QB_IO_SYSTEM_PATH_OCTETS_H_

#include <filesystem>
#include <new>
#include <string>
#include <system_error>

namespace qb::detail {

/**
 * @brief Who reads the octets that name a path.
 */
enum class path_reader {
    unix_socket,       ///< The system, in the address of a Unix socket (`sun_path`).
    openssl,           ///< OpenSSL, in the name of a file it opens.
    openssl_directory, ///< OpenSSL, in the name of a directory of authorities, whose files it names to the C library.
    watcher            ///< The loop's `ev_stat`, which names the file it polls to the C library.
};

/**
 * @brief Writes into @p octets what names @p path to @p reader (since 3.4).
 * @details On POSIX the path's own octets, whoever reads them. On Windows, whose paths are UTF-16: for a Unix socket their
 *          UTF-8, which Windows reads in its address (measured), and for a file OpenSSL opens too, which reads a name as
 *          UTF-8 first (measured with 3.6.3); for a watcher, and for a directory of authorities, the process's ANSI code
 *          page, in which the C library reads the name -- a name that page lacks has no octets to give. Never
 *          `path::string()` alone: what it throws for such a name ended the process, under the `noexcept` of what takes a
 *          path (Huly QB-1284), and left a call that answers `false`, `nullptr` or `ok()` (Huly QB-1393).
 * @return no error, or `illegal_byte_sequence` for a name @p reader cannot be given -- one that has no UTF-8 either: half
 *         of a surrogate pair, which NTFS takes --, or `not_enough_memory`; @p octets is then empty.
 */
[[nodiscard]] inline std::errc
path_octets(std::filesystem::path const &path, [[maybe_unused]] path_reader reader, std::string &octets) noexcept {
    octets.clear();
    try {
#ifdef _WIN32
        if (reader == path_reader::watcher || reader == path_reader::openssl_directory) {
            octets = path.string();
            return {};
        }
        auto const utf8 = path.u8string(); // of char8_t, or of char where the language has none
        octets.assign(reinterpret_cast<char const *>(utf8.data()), utf8.size());
#else
        octets = path.native();
#endif
        return {};
    } catch (std::bad_alloc const &) {
        return std::errc::not_enough_memory;
    } catch (...) {
        return std::errc::illegal_byte_sequence;
    }
}

/**
 * @brief The name by which OpenSSL opens the file @p path, in any alphabet (since 3.4, Huly QB-1393): its UTF-8 on Windows,
 *        its own octets on POSIX.
 * @return Empty for a name no UTF-8 spells, which OpenSSL then refuses as it refuses a file it does not find.
 * @throw std::bad_alloc and nothing else.
 */
[[nodiscard]] inline std::string
utf8_name(std::filesystem::path const &path) {
    std::string octets;
    if (path_octets(path, path_reader::openssl, octets) == std::errc::not_enough_memory)
        throw std::bad_alloc();
    return octets;
}

} // namespace qb::detail

#endif // QB_IO_SYSTEM_PATH_OCTETS_H_
