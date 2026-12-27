//          Copyright Malte Skarupke 2017.
// Distributed under the Boost Software License, Version 1.0.
//    (See http://www.boost.org/LICENSE_1_0.txt)

#pragma once

#include "flat_hash_map.hpp"
#include <algorithm>
#include <array>
#include <bit> // qb local modification: std::bit_cast for the factor's sign (Huly QB-1284)
#include <cmath> // qb local modification: std::signbit, std::fabs for the walk's mark (Huly QB-1284)
#include <cstddef>
#include <cstdint>
#include <exception> // qb local modification: std::exception_ptr for a destructor that throws (Huly QB-1284)
#include <iterator>
#include <limits> // qb local modification: the factor's infinity (Huly QB-1284)
#include <tuple> // qb local modification: std::forward_as_tuple for try_emplace (Huly QB-369)
#include <type_traits>
#include <utility>

namespace ska {

namespace detailv10 {
template <typename T, typename Allocator>
struct sherwood_v10_entry {
    static_assert(!std::is_reference_v<T>, "sherwood_v10_entry: T must not be a reference type. "
                                           "Use a pointer type instead — storing references in a "
                                           "hash table's union storage violates container requirements "
                                           "and produces undefined behaviour under MSVC.");

    sherwood_v10_entry() {}
    ~sherwood_v10_entry() {}

    using EntryPointer =
        typename std::allocator_traits<typename std::allocator_traits<Allocator>::template rebind_alloc<sherwood_v10_entry>>::pointer;

    EntryPointer next = nullptr;
    union {
        T value;
    };

    // qb local modification: the shared empty sentinel must NOT be a function-local
    // static.
    //
    // Upstream wrote `static EntryPointer result[3]` inside empty_pointer(). Every
    // empty table points at it, and deallocate_data() decides whether to free by
    // comparing against it (`entries != Entry::empty_pointer()`), so ALL translation
    // units in a program must agree on one address. They do not, across compilers:
    // when T carries libstdc++'s cxx11 ABI tag (any std::string in the key or value),
    // clang appends `B5cxx11` to the mangled name of the function-LOCAL STATIC and
    // gcc does not. Measured on Debian 13/aarch64, clang-19 vs gcc-14.2:
    //
    //   clang  _ZZN3ska9detailv1018sherwood_v10_entryI...13empty_pointerEvE6resultB5cxx11
    //   gcc    _ZZN3ska9detailv1018sherwood_v10_entryI...13empty_pointerEvE6result
    //
    // The two do not merge at link time, so a program mixing a clang-built qb with a
    // gcc-built consumer holds two sentinels. An empty map created on one side and
    // destroyed on the other compares against the wrong one, takes the free branch,
    // and calls the allocator on static storage -- `free(): invalid size`, SIGABRT.
    // Silent heap corruption, and no diagnostic at link time.
    //
    // Making it a static DATA MEMBER removes the function-local-static mangling from
    // the picture entirely: a variable's name is mangled from the class template's
    // own arguments, which both compilers spell identically (verified: byte-identical
    // symbols). Internal linkage would be the opposite of a fix -- it would give every
    // translation unit its own sentinel and guarantee the mismatch.
    //
    // It stays constant-initialized (no guard variable emitted), so no static
    // initialization order hazard is introduced: EntryPointer(1) folds to the literal
    // address 1 exactly as it did inside the function.
    inline static EntryPointer empty_table[3] = {EntryPointer(1), nullptr, nullptr};

    static EntryPointer *
    empty_pointer() {
        return empty_table + 1;
    }
};

using ska::detailv3::AssignIfTrue;
using ska::detailv3::functor_storage;
using ska::detailv3::HashPolicySelector;
using ska::detailv3::KeyOrValueEquality;
using ska::detailv3::KeyOrValueHasher;

template <typename T, typename FindKey, typename ArgumentHash, typename Hasher, typename ArgumentEqual, typename Equal, typename ArgumentAlloc,
          typename EntryAlloc, typename BucketAllocator>
class sherwood_v10_table
    : private EntryAlloc
    , private Hasher
    , private Equal
    , private BucketAllocator {
    using Entry                 = detailv10::sherwood_v10_entry<T, ArgumentAlloc>;
    using AllocatorTraits       = std::allocator_traits<EntryAlloc>;
    using BucketAllocatorTraits = std::allocator_traits<BucketAllocator>;
    using EntryPointer          = typename AllocatorTraits::pointer;
    struct convertible_to_iterator;

public:
    using value_type      = T;
    using size_type       = size_t;
    using difference_type = std::ptrdiff_t;
    using hasher          = ArgumentHash;
    using key_equal       = ArgumentEqual;

private:
    // qb local modification: whether this table offers heterogeneous lookup -- true exactly when
    // both functors declare `is_transparent` (the standard's condition for std::unordered_map).
    template <typename H, typename E, typename = void>
    struct transparent_lookup : std::false_type {};
    template <typename H, typename E>
    struct transparent_lookup<H, E, std::void_t<typename H::is_transparent, typename E::is_transparent>> : std::true_type {};
    using is_transparent_lookup = transparent_lookup<ArgumentHash, ArgumentEqual>;

public:
    using allocator_type  = EntryAlloc;
    using reference       = value_type &;
    using const_reference = const value_type &;
    using pointer         = value_type *;
    using const_pointer   = const value_type *;

    sherwood_v10_table() {}
    explicit sherwood_v10_table(size_type bucket_count, const ArgumentHash &hash = ArgumentHash(), const ArgumentEqual &equal = ArgumentEqual(),
                                const ArgumentAlloc &alloc = ArgumentAlloc())
        : EntryAlloc(alloc)
        , Hasher(hash)
        , Equal(equal)
        , BucketAllocator(alloc) {
        rehash(bucket_count);
    }
    sherwood_v10_table(size_type bucket_count, const ArgumentAlloc &alloc)
        : sherwood_v10_table(bucket_count, ArgumentHash(), ArgumentEqual(), alloc) {}
    sherwood_v10_table(size_type bucket_count, const ArgumentHash &hash, const ArgumentAlloc &alloc)
        : sherwood_v10_table(bucket_count, hash, ArgumentEqual(), alloc) {}
    explicit sherwood_v10_table(const ArgumentAlloc &alloc)
        : EntryAlloc(alloc)
        , BucketAllocator(alloc) {}
    template <typename It>
    sherwood_v10_table(It first, It last, size_type bucket_count = 0, const ArgumentHash &hash = ArgumentHash(),
                       const ArgumentEqual &equal = ArgumentEqual(), const ArgumentAlloc &alloc = ArgumentAlloc())
        : sherwood_v10_table(bucket_count, hash, equal, alloc) {
        insert(first, last);
    }
    template <typename It>
    sherwood_v10_table(It first, It last, size_type bucket_count, const ArgumentAlloc &alloc)
        : sherwood_v10_table(first, last, bucket_count, ArgumentHash(), ArgumentEqual(), alloc) {}
    template <typename It>
    sherwood_v10_table(It first, It last, size_type bucket_count, const ArgumentHash &hash, const ArgumentAlloc &alloc)
        : sherwood_v10_table(first, last, bucket_count, hash, ArgumentEqual(), alloc) {}
    sherwood_v10_table(std::initializer_list<T> il, size_type bucket_count = 0, const ArgumentHash &hash = ArgumentHash(),
                       const ArgumentEqual &equal = ArgumentEqual(), const ArgumentAlloc &alloc = ArgumentAlloc())
        : sherwood_v10_table(bucket_count, hash, equal, alloc) {
        if (bucket_count == 0)
            reserve(il.size());
        insert(il.begin(), il.end());
    }
    sherwood_v10_table(std::initializer_list<T> il, size_type bucket_count, const ArgumentAlloc &alloc)
        : sherwood_v10_table(il, bucket_count, ArgumentHash(), ArgumentEqual(), alloc) {}
    sherwood_v10_table(std::initializer_list<T> il, size_type bucket_count, const ArgumentHash &hash, const ArgumentAlloc &alloc)
        : sherwood_v10_table(il, bucket_count, hash, ArgumentEqual(), alloc) {}
    sherwood_v10_table(const sherwood_v10_table &other)
        : sherwood_v10_table(other, AllocatorTraits::select_on_container_copy_construction(other.get_allocator())) {}
    sherwood_v10_table(const sherwood_v10_table &other, const ArgumentAlloc &alloc)
        : EntryAlloc(alloc)
        , Hasher(other)
        , Equal(other)
        , BucketAllocator(alloc)
        , _max_load_factor(other.max_load_factor()) {
        try {
            rehash_for_other_container(other);
            insert(other.begin(), other.end());
        } catch (...) {
            clear();
            deallocate_data();
            throw;
        }
    }
    sherwood_v10_table(sherwood_v10_table &&other) noexcept
        : EntryAlloc(std::move(other))
        , Hasher(std::move(other))
        , Equal(std::move(other))
        , BucketAllocator(std::move(other))
        , _max_load_factor(other._max_load_factor) {
        swap_pointers(other);
        settle_taken(other);
    }
    // qb local modification (Huly QB-370): the storage is stolen only when `alloc` can free it. With
    // an unequal allocator the elements are moved one by one into storage `alloc` owns -- upstream
    // stole the pointers whatever the allocators, and `alloc` later freed storage another allocator
    // made. noexcept only when every allocator of the type is equal (std::allocator: the steal alone).
    sherwood_v10_table(sherwood_v10_table &&other, const ArgumentAlloc &alloc) noexcept(AllocatorTraits::is_always_equal::value
                                                                                         && BucketAllocatorTraits::is_always_equal::value)
        : EntryAlloc(alloc)
        , Hasher(std::move(other))
        , Equal(std::move(other))
        , BucketAllocator(alloc)
        , _max_load_factor(out_of_a_walk(other)._max_load_factor) {
        if constexpr (AllocatorTraits::is_always_equal::value && BucketAllocatorTraits::is_always_equal::value) {
            swap_pointers(other);
        } else {
            if (static_cast<EntryAlloc &>(*this) == static_cast<EntryAlloc &>(other)
                && static_cast<BucketAllocator &>(*this) == static_cast<BucketAllocator &>(other)) {
                swap_pointers(other);
                return;
            }
            try {
                rehash_for_other_container(other);
                for (T &elem : other)
                    emplace(std::move(elem));
            } catch (...) {
                clear();
                deallocate_data();
                throw;
            }
            other.clear();
        }
    }
    sherwood_v10_table &
    operator=(const sherwood_v10_table &other) {
        if (this == std::addressof(other))
            return *this;

        empty_out();
        static_assert(AllocatorTraits::propagate_on_container_copy_assignment::value
                          == BucketAllocatorTraits::propagate_on_container_copy_assignment::value,
                      "The allocators have to behave the same way");
        if (AllocatorTraits::propagate_on_container_copy_assignment::value) {
            if (static_cast<EntryAlloc &>(*this) != static_cast<const EntryAlloc &>(other)
                || static_cast<BucketAllocator &>(*this) != static_cast<const BucketAllocator &>(other)) {
                reset_to_empty_state();
            }
            AssignIfTrue<EntryAlloc, AllocatorTraits::propagate_on_container_copy_assignment::value>()(*this, other);
            AssignIfTrue<BucketAllocator, BucketAllocatorTraits::propagate_on_container_copy_assignment::value>()(*this, other);
        }
        _max_load_factor             = other.max_load_factor();
        static_cast<Hasher &>(*this) = other;
        static_cast<Equal &>(*this)  = other;
        rehash_for_other_container(other);
        insert(other.begin(), other.end());
        return *this;
    }
    // qb local modification (Huly QB-371): in the unequal-allocator branch the hasher and the equality
    // are installed BEFORE the elements are re-inserted -- upstream re-inserted with the OLD hasher and
    // installed the new one after, so every key sat in the bucket of a hash the table no longer
    // computes. noexcept only when that branch cannot be taken: it allocates, and a bad_alloc there
    // was std::terminate.
    sherwood_v10_table &
    operator=(sherwood_v10_table &&other) noexcept(AllocatorTraits::propagate_on_container_move_assignment::value
                                                   || AllocatorTraits::is_always_equal::value) {
        static_assert(AllocatorTraits::propagate_on_container_move_assignment::value
                          == BucketAllocatorTraits::propagate_on_container_move_assignment::value,
                      "The allocators have to behave the same way");
        if (this == std::addressof(other))
            return *this;
        if (AllocatorTraits::propagate_on_container_move_assignment::value) {
            give_up_everything();
            AssignIfTrue<EntryAlloc, AllocatorTraits::propagate_on_container_move_assignment::value>()(*this, std::move(other));
            AssignIfTrue<BucketAllocator, BucketAllocatorTraits::propagate_on_container_move_assignment::value>()(*this, std::move(other));
            swap_pointers(other);
            static_cast<Hasher &>(*this) = std::move(other);
            static_cast<Equal &>(*this)  = std::move(other);
            settle_taken(other);
            return *this;
        }
        out_of_a_walk(other);
        if (static_cast<EntryAlloc &>(*this) == static_cast<EntryAlloc &>(other)
                   && static_cast<BucketAllocator &>(*this) == static_cast<BucketAllocator &>(other)) {
            out_of_a_walk(*this);
            swap_pointers(other);
        } else {
            empty_out();
            _max_load_factor             = other._max_load_factor;
            static_cast<Hasher &>(*this) = std::move(other);
            static_cast<Equal &>(*this)  = std::move(other);
            rehash_for_other_container(other);
            for (T &elem : other)
                emplace(std::move(elem));
            other.clear();
            return *this;
        }
        static_cast<Hasher &>(*this) = std::move(other);
        static_cast<Equal &>(*this)  = std::move(other);
        return *this;
    }
    // qb local modification (Huly QB-1284): the destruction lets the entries go as clear() does, in turns: what a
    // value's destructor inserted dies in the next one. A table ended while a clear() walks its array -- by a value's
    // destructor -- has walked that array to its end here, so that the values still in it die before the table and what
    // owns it; the array is then left to the outer walk, which frees it. The entries of an array the table had parted
    // from before that are the exception: they die in the clear() that walks it, after the table.
    ~sherwood_v10_table() {
        if constexpr (qb::detail::dies_quietly_v<T>) {
            if (num_elements)
                free_entries<false>();
            deallocate_data();
        } else if (entries != Entry::empty_pointer()) {
            end_with_an_array();
        }
    }

    const allocator_type &
    get_allocator() const {
        return static_cast<const allocator_type &>(*this);
    }
    const ArgumentEqual &
    key_eq() const {
        return static_cast<const ArgumentEqual &>(*this);
    }
    const ArgumentHash &
    hash_function() const {
        return static_cast<const ArgumentHash &>(*this);
    }

    template <typename ValueType>
    struct templated_iterator {
        templated_iterator() {}
        templated_iterator(EntryPointer element, EntryPointer *bucket)
            : current_element(element)
            , current_bucket(bucket) {}

        EntryPointer  current_element = nullptr;
        EntryPointer *current_bucket  = nullptr;

        using iterator_category = std::forward_iterator_tag;
        using value_type        = ValueType;
        using difference_type   = ptrdiff_t;
        using pointer           = ValueType *;
        using reference         = ValueType &;

        friend bool
        operator==(const templated_iterator &lhs, const templated_iterator &rhs) {
            return lhs.current_element == rhs.current_element;
        }
        friend bool
        operator!=(const templated_iterator &lhs, const templated_iterator &rhs) {
            return !(lhs == rhs);
        }

        templated_iterator &
        operator++() {
            if (!current_element->next) {
                do {
                    --current_bucket;
                } while (!*current_bucket);
                current_element = *current_bucket;
            } else
                current_element = current_element->next;
            return *this;
        }
        templated_iterator
        operator++(int) {
            templated_iterator copy(*this);
            ++*this;
            return copy;
        }

        ValueType &
        operator*() const {
            return current_element->value;
        }
        ValueType *
        operator->() const {
            return std::addressof(current_element->value);
        }

        operator templated_iterator<const value_type>() const {
            return {current_element, current_bucket};
        }
    };
    using iterator       = templated_iterator<value_type>;
    using const_iterator = templated_iterator<const value_type>;

    iterator
    begin() {
        EntryPointer *end = entries - 1;
        if (!num_elements) // qb: an empty table is not scanned (Huly QB-1284): its slots stay after an erase
            return {*end, end};
        for (EntryPointer *it = entries + num_slots_minus_one; it != end; --it) {
            if (*it)
                return {*it, it};
        }
        return {*end, end};
    }
    const_iterator
    begin() const {
        return const_cast<sherwood_v10_table *>(this)->begin();
    }
    const_iterator
    cbegin() const {
        return begin();
    }
    iterator
    end() {
        EntryPointer *end = entries - 1;
        return {*end, end};
    }
    const_iterator
    end() const {
        EntryPointer *end = entries - 1;
        return {*end, end};
    }
    const_iterator
    cend() const {
        return end();
    }

    iterator
    find(const FindKey &key) {
        size_t        index  = hash_policy.index_for_hash(hash_object(key), num_slots_minus_one);
        EntryPointer *bucket = entries + ptrdiff_t(index);
        for (EntryPointer it = *bucket; it; it = it->next) {
            if (compares_equal(key, it->value))
                return {it, bucket};
        }
        return end();
    }
    const_iterator
    find(const FindKey &key) const {
        return const_cast<sherwood_v10_table *>(this)->find(key);
    }
    // qb local modification: heterogeneous lookup, on the standard's condition -- BOTH the hash
    // and the equality declare `is_transparent` (C++20 [unord.map.overview]) -- and for a key
    // type other than the map's own, which the exact overloads above keep. The same walk, with
    // the key hashed and compared as the type it arrives in: a map keyed on std::string with
    // qb::string_hash / std::equal_to<> looks a std::string_view up without building a string.
    // A map whose functors are not transparent has none of these, as before: nothing is promised
    // that the functors cannot keep.
    template <typename K, typename = std::enable_if_t<is_transparent_lookup::value && !std::is_same<K, FindKey>::value>>
    iterator
    find(const K &key) {
        size_t        index  = hash_policy.index_for_hash(hash_object(key), num_slots_minus_one);
        EntryPointer *bucket = entries + ptrdiff_t(index);
        for (EntryPointer it = *bucket; it; it = it->next) {
            if (compares_equal(key, it->value))
                return {it, bucket};
        }
        return end();
    }
    template <typename K, typename = std::enable_if_t<is_transparent_lookup::value && !std::is_same<K, FindKey>::value>>
    const_iterator
    find(const K &key) const {
        return const_cast<sherwood_v10_table *>(this)->find(key);
    }
    template <typename K, typename = std::enable_if_t<is_transparent_lookup::value && !std::is_same<K, FindKey>::value>>
    size_t
    count(const K &key) const {
        return find(key) == end() ? 0 : 1;
    }
    template <typename K, typename = std::enable_if_t<is_transparent_lookup::value && !std::is_same<K, FindKey>::value>>
    bool
    contains(const K &key) const {
        return find(key) != end();
    }
    // The position forms keep every iterator argument: a type that converts to one never selects this.
    template <typename K, typename = std::enable_if_t<is_transparent_lookup::value && !std::is_same<K, FindKey>::value
                                                      && !std::is_convertible<const K &, const_iterator>::value
                                                      && !std::is_convertible<const K &, iterator>::value>>
    size_t
    erase(const K &key) {
        auto found = find(key);
        if (found == end())
            return 0;
        erase(found);
        return 1;
    }
    size_t
    count(const FindKey &key) const {
        return find(key) == end() ? 0 : 1;
    }
    // qb local modification: C++20 added contains() to every standard associative
    // container, and qb::unordered_map / qb::unordered_set present themselves as
    // drop-in replacements for the std types. Upstream predates C++20 and has no
    // such member, so its absence was the one place that promise failed -- a caller
    // reaching for the obvious spelling got a compile error naming a template deep
    // inside this file. Scoped exactly like count() above (same FindKey, same
    // lookup, same O(1)); no heterogeneous overload, because find() has none either
    // and inventing one here would out-promise the container.
    bool
    contains(const FindKey &key) const {
        return find(key) != end();
    }
    std::pair<iterator, iterator>
    equal_range(const FindKey &key) {
        iterator found = find(key);
        if (found == end())
            return {found, found};
        else
            return {found, std::next(found)};
    }
    std::pair<const_iterator, const_iterator>
    equal_range(const FindKey &key) const {
        const_iterator found = find(key);
        if (found == end())
            return {found, found};
        else
            return {found, std::next(found)};
    }

    template <typename Key, typename... Args>
    std::pair<iterator, bool>
    emplace(Key &&key, Args &&...args) {
        size_t        index  = hash_policy.index_for_hash(hash_object(key), num_slots_minus_one);
        EntryPointer *bucket = entries + ptrdiff_t(index);
        for (EntryPointer it = *bucket; it; it = it->next) {
            if (compares_equal(key, it->value))
                return {{it, bucket}, false};
        }
        return emplace_new_key(bucket, std::forward<Key>(key), std::forward<Args>(args)...);
    }

    // qb local modification (Huly QB-369): a pair for `key`, when it is absent, built in place, piecewise, from `key`
    // and `args`: try_emplace's contract, where `args` construct the MAPPED value (zero, one or several of them) and
    // nothing is constructed for a key already here. The key is hashed once, a growth included (Huly QB-1284).
    template <typename Key, typename... Args>
    std::pair<iterator, bool>
    emplace_piecewise(Key &&key, Args &&...args) {
        const size_t  hash   = hash_object(key);
        EntryPointer *bucket = slot_of(hash);
        for (EntryPointer it = *bucket; it; it = it->next) {
            if (compares_equal(key, it->value))
                return {{it, bucket}, false};
        }
        if (is_full())
            bucket = make_room(hash);
        EntryPointer new_entry = AllocatorTraits::allocate(*this, 1);
        try {
            AllocatorTraits::construct(*this, std::addressof(new_entry->value), std::piecewise_construct,
                                       std::forward_as_tuple(std::forward<Key>(key)),
                                       std::forward_as_tuple(std::forward<Args>(args)...));
        } catch (...) {
            AllocatorTraits::deallocate(*this, new_entry, 1);
            throw;
        }
        ++num_elements;
        new_entry->next = *bucket;
        *bucket         = new_entry;
        return {{new_entry, bucket}, true};
    }

    std::pair<iterator, bool>
    insert(const value_type &value) {
        return emplace(value);
    }
    std::pair<iterator, bool>
    insert(value_type &&value) {
        return emplace(std::move(value));
    }
    template <typename... Args>
    iterator
    emplace_hint(const_iterator, Args &&...args) {
        return emplace(std::forward<Args>(args)...).first;
    }
    iterator
    insert(const_iterator, const value_type &value) {
        return emplace(value).first;
    }
    iterator
    insert(const_iterator, value_type &&value) {
        return emplace(std::move(value)).first;
    }

    template <typename It>
    void
    insert(It begin, It end) {
        for (; begin != end; ++begin) {
            emplace(*begin);
        }
    }
    void
    insert(std::initializer_list<value_type> il) {
        insert(il.begin(), il.end());
    }

    void
    rehash(size_t num_buckets) {
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            // a clear() walks this array: it is left to that walk, never rebuilt
            if (std::signbit(_max_load_factor)) [[unlikely]] {
                rehash_under_a_walk(num_buckets);
                return;
            }
        }
        rehash_out_of_a_walk(num_buckets);
    }

    // qb local modification (Huly QB-1284): asked as is_full() asks -- more entries than the slots take under the factor?
    // -- with one product. The slots they need are worked out, by a quotient rounded up, when the table takes an array.
    void
    reserve(size_t count) {
        if (count <= static_cast<double>(static_cast<ptrdiff_t>(bucket_count())) * static_cast<double>(max_load_factor()))
            return;
        const size_t slots = slots_needed_for(count);
        if (slots > bucket_count())
            rehash(slots);
    }

    // the return value is a type that can be converted to an iterator
    // the reason for doing this is that it's not free to find the
    // iterator pointing at the next element. if you care about the
    // next iterator, turn the return value into an iterator
    //
    // qb local modification (Huly QB-1284): the entry leaves the table -- counted out, unlinked -- before its value is
    // destroyed, as std::unordered_map's erase does: a destructor that reaches the table (a session's that broadcasts
    // on its server) finds it whole and without the entry, never a value half destroyed in a node still linked. The
    // position returned is valid only if that destructor did not change the table.
    convertible_to_iterator
    erase(const_iterator to_erase) {
        --num_elements;
        EntryPointer *previous = to_erase.current_bucket;
        while (*previous != to_erase.current_element) {
            previous = &(*previous)->next;
        }
        EntryPointer const erased = to_erase.current_element;
        EntryPointer const next   = erased->next;
        *previous                 = next;
        let_go(*this, *this, erased);
        return {next, to_erase.current_bucket};
    }

    // qb local modification (Huly QB-1284): the whole range leaves the table -- unlinked, counted out, chained by the
    // entries themselves, in its order -- before the first of its values is destroyed: a value's destructor finds the
    // table whole, without any entry of the range, and may do there what it may in erase(). A destructor that throws stops
    // nothing: every entry of the range dies, and the first exception goes on. A value with no destructor runs nobody's
    // code: its entries go one by one.
    convertible_to_iterator
    erase(const_iterator begin_it, const_iterator end_it) {
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            EntryPointer *const last  = end_it.current_bucket;
            EntryPointer       *link  = begin_it.current_bucket;
            EntryPointer        range = nullptr, *tail = &range;
            size_t              count = 0;
            const auto          take  = [&](EntryPointer *from, EntryPointer stop) { // what `from` leads to, up to `stop`: one entry at least
                EntryPointer e = *from;
                *tail = e;
                *from = stop;
                do {
                    ++count;
                    tail = &e->next;
                    e    = *tail;
                } while (e != stop);
            };
            while (*link != begin_it.current_element)
                link = &(*link)->next;
            for (EntryPointer *bucket = begin_it.current_bucket; bucket != last; link = bucket) { // the slots descending, as the iterators go
                take(link, nullptr);
                do
                    --bucket;
                while (!*bucket); // it stops at the end's slot at the latest: that one holds an entry, or it is the word before the slots
            }
            if (*link != end_it.current_element)
                take(link, end_it.current_element);
            *tail = nullptr;
            num_elements -= count;
            if (range) {
                EntryAlloc memory(static_cast<EntryAlloc &>(*this));
                throw_again(let_chain_go(*this, memory, range));
            }
            return {end_it.current_element, last};
        } else {
            while (begin_it.current_bucket != end_it.current_bucket) {
                begin_it = erase(begin_it);
            }
            EntryPointer *bucket   = begin_it.current_bucket;
            EntryPointer *previous = bucket;
            while (*previous != begin_it.current_element)
                previous = &(*previous)->next;
            while (*previous != end_it.current_element) {
                --num_elements;
                EntryPointer entry = *previous;
                *previous          = entry->next;
                let_go(*this, *this, entry);
            }
            return {*previous, bucket};
        }
    }

    size_t
    erase(const FindKey &key) {
        auto found = find(key);
        if (found == end())
            return 0;
        else {
            erase(found);
            return 1;
        }
    }

    // qb local modification (Huly QB-1284): each entry leaves the table -- unlinked, counted out -- just before its
    // value is destroyed, the slots ascending, each slot's chain from its head (3.3.0's order). A value's destructor
    // finds the table whole, without its own entry and with the others: it may search, walk, read size(), and erase
    // another entry by its key or by a position it holds. It may also insert, reserve, rehash, clear() again, swap,
    // move, assign, or end the table, and what it inserts stays; the capacity is kept.
    // THE RULE: an insertion, a reserve or a rehash made while clear() runs parts the table from the entries still to
    // die -- find() no longer sees them, size() counts what was put in since, and a position held to one of them is no
    // longer valid, as after any rehash. They die in clear(), in its order; a swap and a move part the table from them
    // the same way.
    // The destructor and the assignments let the entries go as clear() does, but they go on after it: the table must not
    // be ended there, and what a destructor inserts dies as well, in a further turn -- a value whose destructor always
    // puts its own key back never lets them finish.
    // A destructor that throws out of clear() leaves the table whole, with the entries the walk had not reached; those
    // the table had parted from die first.
    // A value with no destructor runs nobody's code: its entries are freed where they are and the count is settled
    // once, as in 3.3.0.
    void
    clear() {
        if (!num_elements) // qb: nothing to destroy, every slot null (Huly QB-1284)
            return;
        if constexpr (qb::detail::dies_quietly_v<T>) {
            free_entries<true>();
            num_elements = 0;
        } else {
            let_entries_go();
        }
    }

    void
    swap(sherwood_v10_table &other) {
        using std::swap;
        swap_pointers(other);
        swap(static_cast<ArgumentHash &>(*this), static_cast<ArgumentHash &>(other));
        swap(static_cast<ArgumentEqual &>(*this), static_cast<ArgumentEqual &>(other));
        if (AllocatorTraits::propagate_on_container_swap::value)
            swap(static_cast<EntryAlloc &>(*this), static_cast<EntryAlloc &>(other));
        if (BucketAllocatorTraits::propagate_on_container_swap::value)
            swap(static_cast<BucketAllocator &>(*this), static_cast<BucketAllocator &>(other));
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            if ((std::bit_cast<std::uint32_t>(_max_load_factor) | std::bit_cast<std::uint32_t>(other._max_load_factor)) & walk_bit) [[unlikely]]
                swapped_a_walked_array(other);
        }
    }

    size_t
    size() const {
        return num_elements;
    }
    size_t
    max_size() const {
        return (AllocatorTraits::max_size(*this)) / sizeof(Entry);
    }
    size_t
    bucket_count() const {
        return num_slots_minus_one + 1;
    }
    size_type
    max_bucket_count() const {
        return (AllocatorTraits::max_size(*this) - 1) / sizeof(Entry);
    }
    size_t
    bucket(const FindKey &key) const {
        // qb local modification (Huly QB-373): the hash policies' index_for_hash is not a template;
        // upstream's `.template index_for_hash<0>` failed to compile at the first use of bucket(). An
        // empty table counts ONE bucket while its hash policy still spans the two slots of the shared
        // empty sentinel (fibonacci: shift 63), so its only bucket is answered directly.
        return num_slots_minus_one ? hash_policy.index_for_hash(hash_object(key), num_slots_minus_one) : 0;
    }
    float
    load_factor() const {
        size_t buckets = bucket_count();
        if (buckets)
            return static_cast<float>(num_elements) / bucket_count();
        else
            return 0;
    }
    // qb local modification (Huly QB-1284): the factor's SIGN says that a clear() is walking this table's array
    // (let_entries_go). It is the walk's alone: the setter stores the magnitude of what it is given -- a NaN, which no
    // insertion ever found exceeded, as infinity -- and keeps the sign; the getter hides it, and answers the factor the
    // table uses.
    void
    max_load_factor(float value) {
        _max_load_factor = std::copysign(detailv3::usable_load_factor(value), _max_load_factor);
    }
    float
    max_load_factor() const {
        if constexpr (qb::detail::dies_quietly_v<T>)
            return _max_load_factor;
        else
            return std::fabs(_max_load_factor);
    }

    bool
    empty() const {
        return num_elements == 0;
    }

protected:
    // qb local modification (Huly QB-1004): std::unordered_map / std::unordered_set ::merge. The NODE of each element of
    // `source` whose key is absent here is unlinked from `source` and linked into this table: nothing is allocated,
    // built, moved or freed, and "pointers and references to the transferred elements remain valid, but now refer into
    // *this". An element whose key is already here stays in `source`. The keys are hashed and compared by THIS table,
    // so `source` may differ in its hasher and its equality, never in its entry type. A growth that throws leaves both
    // tables whole: the node being taken is still in `source`. The previous merge (unordered_map's) built every element
    // again in a new node and freed the old one. Allocators that may differ and do -- std makes equal ones a
    // precondition -- move the elements instead, one by one, as before.
    template <typename OtherTable>
    void
    merge_nodes(OtherTable &source) {
        static_assert(std::is_same_v<typename OtherTable::EntryPointer, EntryPointer>, "merge: the two tables hold the same entries");
        if (static_cast<const void *>(&source) == static_cast<const void *>(this))
            return; // every key of a table is already in it
        if constexpr (!AllocatorTraits::is_always_equal::value) {
            if (!(get_allocator() == source.get_allocator())) {
                for (auto it = source.begin(); it != source.end();) {
                    if (emplace(std::move(*it)).second)
                        it = source.erase(it);
                    else
                        ++it;
                }
                return;
            }
        }
        for (EntryPointer *slot = source.entries, *last = source.entries + ptrdiff_t(source.num_slots_minus_one); slot <= last; ++slot) {
            EntryPointer *link = slot;
            while (EntryPointer const node = *link) {
                const size_t  hash    = hash_object(node->value);
                EntryPointer *bucket  = slot_of(hash);
                bool          present = false;
                for (EntryPointer it = *bucket; it && !present; it = it->next)
                    present = compares_equal(node->value, it->value);
                if (present) {
                    link = &node->next; // stays in source
                    continue;
                }
                if (is_full())
                    bucket = make_room(hash); // may throw: the node is still linked in source
                *link      = node->next;
                node->next = *bucket;
                *bucket    = node;
                --source.num_elements;
                ++num_elements;
            }
        }
    }

private:
    template <typename, typename, typename, typename, typename, typename, typename, typename, typename>
    friend class sherwood_v10_table; // merge_nodes reads the table it takes from, whose hasher may differ
    friend struct slot_access;       // qb local modification (Huly QB-1284): the one way to the slots, at the file's end
    EntryPointer                                   *entries             = Entry::empty_pointer();
    size_t                                          num_slots_minus_one = 0;
    typename HashPolicySelector<ArgumentHash>::type hash_policy;
    float                                           _max_load_factor = 1.0f;
    size_t                                          num_elements     = 0;

    // qb local modification (Huly QB-1284): reserve() for the entries of a table, a count that converts as a signed one;
    // they are about to be inserted: slots out of reach are refused here, as by an insertion
    void
    rehash_for_other_container(const sherwood_v10_table &other) {
        if (static_cast<double>(static_cast<ptrdiff_t>(other.num_elements))
            > static_cast<double>(static_cast<ptrdiff_t>(bucket_count())) * static_cast<double>(_max_load_factor))
            rehash(slots_needed_for<true>(other.num_elements));
    }

    void
    swap_pointers(sherwood_v10_table &other) {
        using std::swap;
        swap(hash_policy, other.hash_policy);
        swap(entries, other.entries);
        swap(num_slots_minus_one, other.num_slots_minus_one);
        swap(num_elements, other.num_elements);
        swap(_max_load_factor, other._max_load_factor);
    }

    template <typename Key, typename... Args>
    SKA_NOINLINE(std::pair<iterator, bool>)
    emplace_new_key(EntryPointer *bucket, Key &&key, Args &&...args) {
        if (is_full())
            bucket = make_room(hash_object(key)); // qb: the key is absent, it is not searched for again (Huly QB-1284)
        EntryPointer new_entry = AllocatorTraits::allocate(*this, 1);
        try {
            AllocatorTraits::construct(*this, std::addressof(new_entry->value), std::forward<Key>(key), std::forward<Args>(args)...);
        } catch (...) {
            AllocatorTraits::deallocate(*this, new_entry, 1);
            throw;
        }
        ++num_elements;
        new_entry->next = *bucket;
        *bucket         = new_entry;
        return {{new_entry, bucket}, true};
    }

    SKA_EMPTYING_WALK_BODY(bool) // qb: cl called it, 4 instructions more an insertion (Huly QB-1284)
    is_full() const {
        if (!num_slots_minus_one)
            return true;
        else
            return num_elements + 1 > (num_slots_minus_one + 1) * static_cast<double>(_max_load_factor);
    }

    // The slots `count` entries need under the table's factor.
    template <bool Growing = false>
    size_t
    slots_needed_for(size_t count) const {
        return detailv3::slots_needed<Growing>(count, max_load_factor());
    }

    // qb local modification (Huly QB-1284): rehash() of a table whose array a clear() walks. Asked for the slots the
    // table has, it does nothing, as 3.3.0; for another count the table parts with the array.
    SKA_NOINLINE(void)
    rehash_under_a_walk(size_t num_buckets) {
        num_buckets = std::max(num_buckets, slots_needed_for(num_elements));
        auto policy = hash_policy;
        if (num_buckets)
            policy.commit(policy.next_size_over(num_buckets));
        if (num_buckets != bucket_count())
            new_array_under_a_walk(num_buckets, policy);
    }

    // rehash() of a table no clear() walks.
    // qb local modification (Huly QB-1284): the table takes the new array once every entry is in it. An allocation refused
    // leaves it as it was; so does a hash that throws, which 3.3.0 let through with the entries not yet moved lost, their
    // array never freed and size() counting them.
    void
    rehash_out_of_a_walk(size_t num_buckets) {
        num_buckets = std::max(num_buckets, slots_needed_for(num_elements));
        if (num_buckets == 0) {
            if (!num_elements) {
                reset_to_empty_state();
                return;
            }
            num_buckets = 1; // qb: a factor that asks for no slot (infinity): the entries need one (Huly QB-1284)
        }
        auto policy = hash_policy;
        policy.commit(policy.next_size_over(num_buckets));
        if (num_buckets != bucket_count())
            take_array_of(num_buckets, policy);
    }

    // With cl a try block keeps the walk of take_array_of() in memory, 8 instructions an entry: the walk has none there
    // when nothing can throw -- a hash declared noexcept, under one of the three policies here; a program may write its
    // own. g++ and clang pay nothing for the try. (A function, whose body is instantiated where the table grows: cl
    // evaluates a constant of the class with the class, and the hash may ask what the key's type does, not complete yet
    // there.)
    static constexpr bool
    moves_without_a_try() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
        return std::is_nothrow_invocable_v<ArgumentHash &, FindKey const &>
               && std::is_nothrow_invocable_v<ArgumentHash const &, FindKey const &>
               && (std::is_same_v<typename HashPolicySelector<ArgumentHash>::type, fibonacci_hash_policy>
                   || std::is_same_v<typename HashPolicySelector<ArgumentHash>::type, power_of_two_hash_policy>
                   || std::is_same_v<typename HashPolicySelector<ArgumentHash>::type, prime_number_hash_policy>);
#else
        return false;
#endif
    }

    // The table on an array of `num_buckets` slots, the size of `policy`, every entry in it; whatever throws leaves the
    // table as it was.
    template <typename Policy>
    void
    take_array_of(size_t num_buckets, Policy const &policy) {
        EntryPointer *const fresh = new_array(num_buckets);
        // qb local modification (Huly QB-1284): nothing to rehash and nothing to free when the array left behind is the
        // static empty one. Upstream asked whether the table had a slot above the first, which says so only under a
        // policy that never sizes a table at ONE slot: the Fibonacci and the prime policies -- they keep upstream's
        // test, and its code. The power-of-two policy makes an array of one slot (rehash(1) of a table of one entry),
        // whose entry upstream left behind here with its array: any other policy is asked what the array is.
        bool holds_an_array;
        if constexpr (std::is_same_v<decltype(hash_policy), fibonacci_hash_policy>
                      || std::is_same_v<decltype(hash_policy), prime_number_hash_policy>)
            holds_an_array = num_slots_minus_one != 0;
        else
            holds_an_array = entries != Entry::empty_pointer();
        if (holds_an_array) {
            if constexpr (moves_without_a_try()) {
                for (EntryPointer *it = entries, *const end = it + static_cast<ptrdiff_t>(num_slots_minus_one + 1); it != end; ++it) {
                    for (EntryPointer e = *it; e;) {
                        EntryPointer  next     = e->next;
                        size_t        index    = policy.index_for_hash(hash_object(e->value), num_buckets - 1);
                        EntryPointer &new_slot = fresh[index];
                        e->next                = new_slot;
                        new_slot               = e;
                        e                      = next;
                    }
                }
            } else {
                EntryPointer *it = entries;
                EntryPointer  e  = nullptr;
                try {
                    for (EntryPointer *const end = it + static_cast<ptrdiff_t>(num_slots_minus_one + 1); it != end; ++it) {
                        for (e = *it; e;) {
                            EntryPointer  next     = e->next;
                            size_t        index    = policy.index_for_hash(hash_object(e->value), num_buckets - 1);
                            EntryPointer &new_slot = fresh[index];
                            e->next                = new_slot;
                            new_slot               = e;
                            e                      = next;
                        }
                    }
                } catch (...) {
                    take_entries_back(fresh, num_buckets, it, e);
                    throw;
                }
            }
            BucketAllocatorTraits::deallocate(*this, entries - 1, num_slots_minus_one + 2);
        }
        entries             = fresh;
        num_slots_minus_one = num_buckets - 1;
        hash_policy         = policy;
    }

    // qb local modification (Huly QB-1284): the hash threw for `failed`, an entry of the slot `at`, while rehash() moved
    // the entries to the `slots` slots at `fresh`. The table is still on its own array, whose slots name the heads they
    // had: every entry moved goes back to the slot it came from, and `fresh` is freed. Where a slot of the smaller of two
    // arrays follows from the slot of the larger -- the Fibonacci and the power-of-two policies -- no hash is asked: the
    // table holds what it held. Another policy hashes again; an entry whose hash throws again is let go, counted out, once
    // the table is whole.
    SKA_NOINLINE(void)
    take_entries_back(EntryPointer *fresh, size_t slots, EntryPointer *at, EntryPointer failed) noexcept {
        constexpr bool slot_tells = std::is_same_v<decltype(hash_policy), fibonacci_hash_policy>
                                    || std::is_same_v<decltype(hash_policy), power_of_two_hash_policy>;
        const size_t   had        = bucket_count();
        EntryPointer   lost       = nullptr;
        if (slots < had && slot_tells) {
            // several slots went to one: its chain is theirs, one after the other, the last entry moved first
            for (EntryPointer *slot = at;; --slot) {
                EntryPointer &from  = fresh[slot_in_fewer(static_cast<size_t>(slot - entries), had, slots)];
                EntryPointer  chain = slot == at ? failed : nullptr;
                while (chain != *slot) {
                    EntryPointer const e = from;
                    from                 = e->next;
                    e->next              = chain;
                    chain                = e;
                }
                if (slot == entries)
                    break;
            }
        } else {
            std::fill(entries, at, nullptr);
            *at = failed;
            for (size_t slot = 0; slot != slots; ++slot) {
                while (EntryPointer const e = fresh[slot]) {
                    fresh[slot]       = e->next;
                    EntryPointer *home = &lost;
                    if constexpr (slot_tells) {
                        home = entries + static_cast<ptrdiff_t>(slot_in_fewer(slot, slots, had));
                    } else {
                        try {
                            home = entries + static_cast<ptrdiff_t>(hash_policy.index_for_hash(hash_object(e->value), num_slots_minus_one));
                        } catch (...) {
                            --num_elements;
                        }
                    }
                    e->next = *home;
                    *home   = e;
                }
            }
        }
        BucketAllocatorTraits::deallocate(*this, fresh - 1, slots + 1);
        while (EntryPointer const e = lost) {
            lost = e->next;
            let_go(*this, *this, e);
        }
    }

    // The slot, in a table of `fewer` slots, of an entry that has `slot` in a table of `slots`: the same bits of its hash,
    // fewer of them -- the lowest ones under the power-of-two policy, the highest of the product under the Fibonacci one.
    static size_t
    slot_in_fewer(size_t slot, size_t slots, size_t fewer) {
        if constexpr (std::is_same_v<decltype(hash_policy), power_of_two_hash_policy>)
            return slot & (fewer - 1);
        else
            return slot / (slots / fewer);
    }

    // For an insertion that finds the table full: room for one entry more, and the slot of `hash` in it.
    // qb local modification (Huly QB-1284): out of line, for every insertion that does not grow. The first array, 4 slots,
    // is a path of its own: nothing to move, and every size known when it is compiled.
    SKA_NOINLINE(EntryPointer *)
    make_room(size_t hash) {
        constexpr size_t least = 4;
        if (entries != Entry::empty_pointer() || !(1.0 <= least * static_cast<double>(_max_load_factor)))
            return grow(hash);
        size_t slots  = least;
        auto   policy = hash_policy;
        policy.commit(policy.next_size_over(slots));
        entries             = new_array(slots);
        num_slots_minus_one = slots - 1;
        hash_policy         = policy;
        return slot_of(hash);
    }

    // An array of twice the slots, 4 at least, or as many as one entry more needs, where the factor is small. A table whose array
    // a clear() walks is "full" for every insertion (is_full()): it parts with the array for one of as many slots. The slots the
    // entries need are told by one product; the quotient is worked out when these are too few, under a factor lowered since.
    SKA_NOINLINE(EntryPointer *)
    grow(size_t hash) {
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            if (std::signbit(_max_load_factor)) [[unlikely]] {
                new_array_under_a_walk(bucket_count(), hash_policy);
                return is_full() ? grow(hash) : slot_of(hash);
            }
        }
        size_t slots  = std::max(size_t(4), 2 * bucket_count());
        auto   policy = hash_policy;
        if (static_cast<double>(static_cast<ptrdiff_t>(num_elements + 1))
            > static_cast<double>(static_cast<ptrdiff_t>(slots)) * static_cast<double>(_max_load_factor)) [[unlikely]] {
            slots = std::max(slots, slots_needed_for<true>(num_elements));
            policy.commit(detailv3::size_with_room(policy, slots, num_elements + 1, _max_load_factor));
        } else {
            policy.commit(policy.next_size_over(slots));
        }
        take_array_of(slots, policy);
        return slot_of(hash);
    }

    // An array of `slots` empty slots, with the word before them.
    EntryPointer *
    new_array(size_t slots) {
        EntryPointer *const fresh = &*BucketAllocatorTraits::allocate(*this, slots + 1);
        *fresh                    = held_array_mark();
        std::fill(fresh + 1, fresh + 1 + static_cast<ptrdiff_t>(slots), nullptr);
        return fresh + 1;
    }

    EntryPointer *
    slot_of(size_t hash) const {
        return entries + static_cast<ptrdiff_t>(hash_policy.index_for_hash(hash, num_slots_minus_one));
    }

    void
    deallocate_data() {
        if (entries != Entry::empty_pointer()) {
            BucketAllocatorTraits::deallocate(*this, entries - 1, num_slots_minus_one + 2);
        }
    }

    void
    reset_to_empty_state() {
        deallocate_data();
        entries             = Entry::empty_pointer();
        num_slots_minus_one = 0;
        hash_policy.reset();
    }

    // qb local modification (Huly QB-1284): the first half of a move assignment that takes the other table's array: the
    // target gives up all it holds as its destruction does -- its entries let go in turns by the destruction's walk,
    // which frees the array it ends holding -- and stays alive, on the static empty array, to take the other's content.
    // While a value's destructor runs inside that walk the target is a table under clear(): whole, without that
    // value's entry and with the others. What the destructor then puts in it -- by an insertion, a swap, an assignment
    // to it -- is let go too, in a further turn: the target holds nothing when it takes the other table's content, and
    // that content is read then, after the last destructor (one of them may have emptied the other table). Moved from,
    // or cleared, by a destructor, it is empty already. Assigned to from a destructor under its own clear(), it has
    // walked the array to its end and leaves it to that clear(), as a table that ends does.
    void
    give_up_everything() {
        if (entries != Entry::empty_pointer()) {
            if constexpr (qb::detail::dies_quietly_v<T>) {
                if (num_elements)
                    free_entries<false>();
                num_elements = 0;
                deallocate_data();
            } else {
                end_with_an_array();
            }
            entries             = Entry::empty_pointer();
            num_slots_minus_one = 0;
            hash_policy.reset();
            if constexpr (!qb::detail::dies_quietly_v<T>)
                _max_load_factor = std::fabs(_max_load_factor); // the walk's sign, which a table that ends leaves set
        }
    }

    // qb local modification (Huly QB-1284): the value of an entry the table no longer holds destroyed, and the entry freed
    // -- also when the destructor throws, which 3.3.0 answered with an entry never freed.
    static void
    let_go(EntryAlloc &destroyer, EntryAlloc &memory, EntryPointer entry) {
        if constexpr (std::is_nothrow_destructible_v<T>) {
            AllocatorTraits::destroy(destroyer, std::addressof(entry->value));
            AllocatorTraits::deallocate(memory, entry, 1);
        } else {
            struct freed_at_the_end {
                EntryAlloc  &memory;
                EntryPointer entry;
                ~freed_at_the_end() { AllocatorTraits::deallocate(memory, entry, 1); }
            } const freed{memory, entry};
            if constexpr (requires { destroyer.destroy(std::addressof(entry->value)); })
                AllocatorTraits::destroy(destroyer, std::addressof(entry->value));
            else
                entry->value.~T(); // std::destroy_at() is noexcept in MSVC's library: the program would end here
        }
    }

    // qb local modification (Huly QB-1284): every entry destroyed and freed where it is, the slots ascending, each chain
    // from its head -- 3.3.0's order -- for values with no destructor: nobody's code runs. The table holds one entry at
    // least: the walk goes up to the last slot that holds one, found first from the top, and tests no bound on a slot
    // that holds none. KeepSlots leaves each slot null, for a table that keeps them.
    template <bool KeepSlots>
    SKA_EMPTYING_WALK(void)
    free_entries() {
        EntryPointer *it   = entries - 1; // the word before the slots
        EntryPointer *last = entries + static_cast<ptrdiff_t>(num_slots_minus_one);
        while (!*last)
            --last;
        do {
            EntryPointer e;
            do
                e = *++it;
            while (!e);
            if constexpr (KeepSlots)
                *it = nullptr;
            do {
                EntryPointer const next = e->next;
                AllocatorTraits::destroy(*this, std::addressof(e->value));
                AllocatorTraits::deallocate(*this, e, 1);
                e = next;
            } while (e);
        } while (it != last);
    }

    // The word before an array's slots: 1 in every array a table holds. Once the table has left the array to the
    // clear() that walks it (leave_array_to_its_walk): the first of the entries that were still in it, chained in the
    // walk's order, or 2 when there was none.
    static EntryPointer
    held_array_mark() {
        return EntryPointer(1);
    }
    static EntryPointer
    left_array_mark() {
        return EntryPointer(2);
    }

    // qb local modification (Huly QB-1284): clear()'s walk, for values with a destructor -- 3.3.0's order: the slots
    // ascending, each slot's chain from its head. Each entry leaves the table -- its slot's head moved past it, counted
    // out -- just before its value is destroyed, and the head is read again after: the value's destructor finds the
    // table whole, without that entry and with the others.
    //
    // While the walk lasts the factor's sign says that a clear() walks this table's array. Every insertion then finds
    // the table full (is_full(), no test added) and goes to grow(); and a table that must part with the array -- to
    // grow or to rehash, in a swap or a move, when it is destroyed -- LEAVES it to the walk (leave_array_to_its_walk):
    // no slot holds an entry any more. AN ENTRY FOUND IN A SLOT PROVES THAT THE TABLE LIVES AND HOLDS THE ARRAY: the
    // walk reads nothing else of the table after a destructor. At its end the walk reads the word before the slots, in
    // the array: still held, the sign goes back; left, the entries that were still in the array die here, and the
    // outer walk frees the array. A clear() called under a walk, and the destruction of the table under a walk, walk
    // the same array to its end and leave sign and array to the outer one (walk_under_a_walk).
    SKA_EMPTYING_WALK(void)
    let_entries_go() {
        if (std::signbit(_max_load_factor)) [[unlikely]] {
            walk_under_a_walk();
            return;
        }
        walk_out<false>();
    }

    // The destruction of a table that has an array, and the first half of a move assignment (give_up_everything): the
    // entries let go in turns -- what a value's destructor inserted dies in the next one. The outer walk frees the
    // array it ends holding; a table that ends under a walk has walked the array to its end, so that its values die
    // before it and what owns it, and leaves the array to that walk. `entries` then names an array the table no longer
    // has: the destruction is over, and give_up_everything() puts the static empty one in its place.
    SKA_EMPTYING_WALK(void)
    end_with_an_array() {
        while (num_elements) {
            if (std::signbit(_max_load_factor)) [[unlikely]] {
                if (walk_under_a_walk())
                    break; // walked to its end; the array is the outer walk's
            } else if (walk_out<true>()) {
                return; // walked to its end, and freed
            }
        }
        if (entries != Entry::empty_pointer()) {
            if (std::signbit(_max_load_factor)) [[unlikely]]
                entries[-1] = left_array_mark();
            else
                BucketAllocatorTraits::deallocate(*this, entries - 1, num_slots_minus_one + 2);
        }
    }

    // The sign of the factor, as the bit it is: set and taken off where the factor is.
    static constexpr std::uint32_t walk_bit = 0x80000000u;

    // The walk itself: the slots ascending, each chain from its head; the head read again after each destructor.
    SKA_EMPTYING_WALK_BODY(void)
    let_go_of_slots(EntryAlloc &memory, EntryPointer *const array, EntryPointer *const end) {
        for (EntryPointer *it = array; it != end; ++it) {
            while (EntryPointer const e = *it) {
                *it = e->next;
                --num_elements;
                let_go(*this, memory, e); // the table lives, its allocator destroys; it may be gone when the entry is freed
            }
        }
    }

    SKA_EMPTYING_WALK_IN_A_TRY(void)
    let_go_of_slots_that_throw(EntryAlloc &memory, BucketAllocator &slots_memory, EntryPointer *const array, EntryPointer *const end) {
        try {
            let_go_of_slots(memory, array, end);
        } catch (...) {
            end_interrupted_walk(memory, slots_memory, array, end);
            throw;
        }
    }

    // The outer walk of an array: no clear() walks it yet. True when the walk ends holding the array -- the sign taken
    // off again, or, for a table that ends (Dying), the array freed --, false when the table left the array to it.
    template <bool Dying>
    SKA_EMPTYING_WALK_BODY(bool)
    walk_out() {
        EntryAlloc          memory(static_cast<EntryAlloc &>(*this));
        BucketAllocator     slots_memory(static_cast<BucketAllocator &>(*this));
        EntryPointer *const array = entries;
        EntryPointer *const end   = array + static_cast<ptrdiff_t>(num_slots_minus_one + 1);
        _max_load_factor          = std::bit_cast<float>(std::bit_cast<std::uint32_t>(_max_load_factor) | walk_bit);
        if constexpr (std::is_nothrow_destructible_v<T>)
            let_go_of_slots(memory, array, end);
        else
            let_go_of_slots_that_throw(memory, slots_memory, array, end);
        const EntryPointer rest = array[-1];
        if (rest == held_array_mark()) [[likely]] {
            if constexpr (Dying) // held: the table lives, and says how many slots it has
                BucketAllocatorTraits::deallocate(slots_memory, array - 1, num_slots_minus_one + 2);
            else
                _max_load_factor = std::bit_cast<float>(std::bit_cast<std::uint32_t>(_max_load_factor) & ~walk_bit);
            return true;
        }
        end_left_array(memory, slots_memory, array, end, rest, true);
        return false;
    }

    // qb local modification (Huly QB-1396): the entries handed to the table's owner, which lets its values go OUTSIDE
    // the table -- the array taken out first, whole, and the table left as a new one --, in clear()'s order: the slots
    // ascending, each chain from its head. Of each entry `take(value)` gives what the owner keeps, the entry is
    // destroyed and freed, `leave(kept)` runs, and what was kept dies: code of the program's that runs there finds a
    // table that holds none of the entries, and what it puts in the table stays. Nothing reaches the array that is
    // walked: the walk counts the entries down, tests no bound on a slot that holds none while one is still to come,
    // reads no slot past the last entry and writes none, and the array is freed at its end. Neither function throws.
    // False, and nothing done, for an array a clear() walks (let_entries_go): that array is the walk's, and its owner
    // lets the entries go through the table. In line in its one caller, which is out of line itself.
    template <typename Take, typename Leave>
    SKA_EMPTYING_WALK_BODY(bool)
    hand_out(Take const &take, Leave const &leave) noexcept {
        static_assert(noexcept(leave(take(std::declval<T &>()))),
                      "hand_out(): an entry is out of the table when its two functions run, and nothing puts it back");
        if (std::bit_cast<std::uint32_t>(_max_load_factor) & walk_bit) [[unlikely]]
            return false;
        size_t left = num_elements;
        if (!left)
            return true;
        EntryAlloc          memory(static_cast<EntryAlloc &>(*this));
        BucketAllocator     slots_memory(static_cast<BucketAllocator &>(*this));
        EntryPointer *const array = entries;
        const size_t        words = num_slots_minus_one + 2;
        entries                   = Entry::empty_pointer();
        num_slots_minus_one       = 0;
        hash_policy.reset();
        num_elements = 0;
        EntryPointer *it = array;
        do {
            EntryPointer e = *it;
            while (!e)
                e = *++it;
            ++it;
            do {
                EntryPointer const next = e->next;
                --left;
                const auto kept(take(e->value));
                let_go(memory, memory, e);
                leave(kept);
                e = next;
            } while (e);
        } while (left);
        BucketAllocatorTraits::deallocate(slots_memory, array - 1, words);
        return true;
    }

    // A walk of an array that a clear() walks already -- a clear() called by a value's destructor, the destruction of
    // the table by one --: the same walk, to the array's end; sign and array are the outer walk's. True when it ends
    // holding the array.
    SKA_NOINLINE(bool)
    walk_under_a_walk() {
        EntryAlloc          memory(static_cast<EntryAlloc &>(*this));
        BucketAllocator     slots_memory(static_cast<BucketAllocator &>(*this));
        EntryPointer *const array = entries;
        EntryPointer *const end   = array + static_cast<ptrdiff_t>(num_slots_minus_one + 1);
        let_go_of_slots(memory, array, end);
        const EntryPointer rest = array[-1];
        if (rest == held_array_mark())
            return true;
        end_left_array(memory, slots_memory, array, end, rest, false);
        return false;
    }

    // The entries of a chain no table holds any more, let go from its head. A destructor that throws stops nothing: every
    // entry dies. The first exception is the caller's to throw again. (Its type is asked in the bodies alone: a table may
    // be a member of the very type of its values, not complete yet where the table's class is instantiated.)
    template <typename Value>
    using kept_exception = std::conditional_t<std::is_nothrow_destructible_v<Value>, std::nullptr_t, std::exception_ptr>;
    template <typename Kept>
    static void
    throw_again([[maybe_unused]] Kept const &first) {
        if constexpr (!std::is_same_v<Kept, std::nullptr_t>) {
            if (first)
                std::rethrow_exception(first);
        }
    }
    static auto
    let_chain_go(EntryAlloc &destroyer, EntryAlloc &memory, EntryPointer chain) {
        kept_exception<T> first = nullptr;
        do {
            EntryPointer const e = chain;
            chain                = e->next;
            if constexpr (std::is_nothrow_destructible_v<T>) {
                let_go(destroyer, memory, e);
            } else {
                try {
                    let_go(destroyer, memory, e);
                } catch (...) {
                    if (!first)
                        first = std::current_exception();
                }
            }
        } while (chain);
        return first;
    }

    // The end of a walk whose array the table left: the entries gathered in it die here, in the walk's order -- taken
    // first, so that an outer walk of the array finds none -- and the outer walk frees the array. A destructor that throws
    // stops nothing: every entry dies, the array is freed, and the first exception goes on.
    SKA_NOINLINE(static void)
    end_left_array(EntryAlloc &memory, BucketAllocator &slots_memory, EntryPointer *array, EntryPointer *end,
                   EntryPointer rest, bool outer) {
        kept_exception<T> first = nullptr;
        if (rest != left_array_mark()) {
            array[-1] = left_array_mark();
            first     = let_chain_go(memory, memory, rest);
        }
        if (outer)
            BucketAllocatorTraits::deallocate(slots_memory, array - 1, static_cast<size_t>(end - array) + 1);
        throw_again(first);
    }

    // The outer walk's end when a value's destructor threw out of it. The table that still holds the array keeps the entries
    // the walk had not reached, and no walk is on it any more; a table that left the array is not touched -- it may have
    // ended --: the entries it left there die here, and the array is freed.
    SKA_NOINLINE(void)
    end_interrupted_walk(EntryAlloc &memory, BucketAllocator &slots_memory, EntryPointer *array, EntryPointer *end) {
        if (array[-1] == held_array_mark()) {
            _max_load_factor = std::fabs(_max_load_factor);
            return;
        }
        try {
            end_left_array(memory, slots_memory, array, end, array[-1], true);
        } catch (...) { // the exception that ended the walk goes on, not this one
        }
    }

    // qb local modification (Huly QB-1284): a table whose array a clear() walks parts with that array. The array is
    // LEFT to the walk, not freed: the entries still in it are gathered into one chain -- the slots ascending, each
    // chain from its head: the order the walk would have met them in -- hung at the word before the slots, and every
    // slot is null. While a table holds a walked array no slot gains an entry (every insertion parts), so nothing
    // stands behind the walk: the gathering needs no order of its own. The table goes on on the static empty array,
    // holding nothing, its factor's sign plain again.
    SKA_NOINLINE(void)
    leave_array_to_its_walk() noexcept {
        EntryPointer rest = left_array_mark();
        if (num_elements) {
            EntryPointer *tail = &rest;
            EntryPointer *const end = entries + static_cast<ptrdiff_t>(num_slots_minus_one + 1);
            for (EntryPointer *it = entries; it != end; ++it) {
                EntryPointer e = *it;
                if (!e)
                    continue;
                *it   = nullptr;
                *tail = e;
                while (e->next)
                    e = e->next;
                tail = &e->next;
            }
        }
        entries[-1]         = rest;
        entries             = Entry::empty_pointer();
        num_slots_minus_one = 0;
        hash_policy.reset();
        num_elements     = 0;
        _max_load_factor = std::fabs(_max_load_factor);
    }

    // qb local modification (Huly QB-1284): rehash() and grow() of a table whose array a clear() walks: an array of
    // `slots` slots, the size of `policy` -- none for 0 -- is made FIRST, so that a refusal changes nothing, and the walked
    // array is left to its walk. An insertion (grow) asks for as many slots as the table has: the capacity is kept. An
    // insertion made while the table ends takes such an array too, freed by the next turn of the end.
    template <typename Policy>
    SKA_NOINLINE(void)
    new_array_under_a_walk(size_t slots, Policy policy) {
        if (!slots) {
            leave_array_to_its_walk();
            return;
        }
        EntryPointer *const fresh = new_array(slots);
        leave_array_to_its_walk();
        entries             = fresh;
        num_slots_minus_one = slots - 1;
        hash_policy         = policy;
    }

    // qb local modification (Huly QB-1284): a move, a move assignment and a swap are the plain exchange of the two
    // tables' content (swap_pointers), and the factor's sign goes with the content. After it, a table that holds an
    // array a clear() walks leaves it to that walk: the cold end, a tail call. What the two tables hold in the end is
    // what they would hold had the walked table left its array first.
    void
    settle_taken(sherwood_v10_table &other) noexcept {
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            if (std::signbit(_max_load_factor)) [[unlikely]]
                took_a_walked_array(other);
        }
    }
    SKA_NOINLINE(void)
    took_a_walked_array(sherwood_v10_table &other) noexcept {
        leave_array_to_its_walk();
        // a move constructor copied the factor, sign and all: the table it took from is at rest again
        other._max_load_factor = std::fabs(other._max_load_factor);
    }
    SKA_NOINLINE(void)
    swapped_a_walked_array(sherwood_v10_table &other) noexcept {
        out_of_a_walk(*this);
        out_of_a_walk(other);
    }

    // qb local modification (Huly QB-1284): a table about to change hands or content is first taken out of the walk of
    // a clear() that walks its array, if one does.
    static sherwood_v10_table &
    out_of_a_walk(sherwood_v10_table &table) {
        if constexpr (!qb::detail::dies_quietly_v<T>) {
            if (std::signbit(table._max_load_factor))
                table.leave_array_to_its_walk();
        }
        return table;
    }

    // qb local modification (Huly QB-1284): the first half of an assignment that keeps the target's array: the entries let
    // go as clear() lets them, in turns -- what a value's destructor inserted meanwhile goes in the next one -- until a
    // turn ends on the array it walked. An array that an outer clear() walks is left to it: the target is then a table at
    // rest, on the static empty array.
    SKA_EMPTYING_WALK_BODY(void)
    empty_out() {
        if constexpr (qb::detail::dies_quietly_v<T>) {
            clear();
        } else {
            while (num_elements) {
                if (std::signbit(_max_load_factor)) [[unlikely]] {
                    if (walk_under_a_walk())
                        break;
                } else if (walk_out<false>()) {
                    return;
                }
            }
            out_of_a_walk(*this);
        }
    }

    template <typename U>
    size_t
    hash_object(const U &key) {
        return static_cast<Hasher &>(*this)(key);
    }
    template <typename U>
    size_t
    hash_object(const U &key) const {
        return static_cast<const Hasher &>(*this)(key);
    }
    template <typename L, typename R>
    bool
    compares_equal(const L &lhs, const R &rhs) {
        return static_cast<Equal &>(*this)(lhs, rhs);
    }

    struct convertible_to_iterator {
        EntryPointer  element;
        EntryPointer *bucket;

        operator iterator() {
            if (element)
                return {element, bucket};
            else {
                do {
                    --bucket;
                } while (!*bucket);
                return {*bucket, bucket};
            }
        }
        operator const_iterator() {
            if (element)
                return {element, bucket};
            else {
                do {
                    --bucket;
                } while (!*bucket);
                return {*bucket, bucket};
            }
        }
    };
};
} // namespace detailv10

template <typename K, typename V, typename H = std::hash<K>, typename E = std::equal_to<K>, typename A = std::allocator<std::pair<K, V>>>
class unordered_map
    : public detailv10::sherwood_v10_table<
          std::pair<K, V>, K, H, detailv10::KeyOrValueHasher<K, std::pair<K, V>, H>, E, detailv10::KeyOrValueEquality<K, std::pair<K, V>, E>, A,
          typename std::allocator_traits<A>::template rebind_alloc<detailv10::sherwood_v10_entry<std::pair<K, V>, A>>,
          typename std::allocator_traits<A>::template rebind_alloc<
              typename std::allocator_traits<A>::template rebind_traits<detailv10::sherwood_v10_entry<std::pair<K, V>, A>>::pointer>> {
    using Table = detailv10::sherwood_v10_table<
        std::pair<K, V>, K, H, detailv10::KeyOrValueHasher<K, std::pair<K, V>, H>, E, detailv10::KeyOrValueEquality<K, std::pair<K, V>, E>, A,
        typename std::allocator_traits<A>::template rebind_alloc<detailv10::sherwood_v10_entry<std::pair<K, V>, A>>,
        typename std::allocator_traits<A>::template rebind_alloc<
            typename std::allocator_traits<A>::template rebind_traits<detailv10::sherwood_v10_entry<std::pair<K, V>, A>>::pointer>>;

public:
    using key_type    = K;
    using mapped_type = V;

    using Table::Table;
    unordered_map() {}

    V &
    operator[](const K &key) {
        return emplace(key, convertible_to_value()).first->second;
    }
    V &
    operator[](K &&key) {
        return emplace(std::move(key), convertible_to_value()).first->second;
    }
    V &
    at(const K &key) {
        auto found = this->find(key);
        if (found == this->end())
            throw std::out_of_range("Argument passed to at() was not in the map.");
        return found->second;
    }
    const V &
    at(const K &key) const {
        auto found = this->find(key);
        if (found == this->end())
            throw std::out_of_range("Argument passed to at() was not in the map.");
        return found->second;
    }

    using Table::emplace;
    std::pair<typename Table::iterator, bool>
    emplace() {
        return emplace(key_type(), convertible_to_value());
    }

    template <typename... Args>
    std::pair<typename Table::iterator, bool>
    try_emplace(const key_type &key, Args &&...args) {
        return this->try_emplace_impl(key, std::forward<Args>(args)...);
    }

    template <typename... Args>
    std::pair<typename Table::iterator, bool>
    try_emplace(key_type &&key, Args &&...args) {
        return try_emplace_impl(std::forward<key_type>(key), std::forward<Args>(args)...);
    }

    template <typename... Args>
    typename Table::iterator
    try_emplace(typename Table::const_iterator, const key_type &key, Args &&...args) {
        return try_emplace(key, std::forward<Args>(args)...).first;
    }
    template <typename... Args>
    typename Table::iterator
    try_emplace(typename Table::const_iterator, key_type &&key, Args &&...args) {
        return try_emplace(std::forward<key_type>(key), std::forward<Args>(args)...).first;
    }

    template <typename _Obj>
    std::pair<typename Table::iterator, bool>
    insert_or_assign(const key_type &__k, _Obj &&__obj) {
        auto __ret = try_emplace(__k, std::forward<_Obj>(__obj));
        if (!__ret.second)
            __ret.first->second = std::forward<_Obj>(__obj);
        return __ret;
    }

    // move-capable overload
    template <typename _Obj>
    std::pair<typename Table::iterator, bool>
    insert_or_assign(key_type &&__k, _Obj &&__obj) {
        auto __ret = try_emplace(std::move(__k), std::forward<_Obj>(__obj));
        if (!__ret.second)
            __ret.first->second = std::forward<_Obj>(__obj);
        return __ret;
    }

    template <typename _Obj>
    typename Table::iterator
    insert_or_assign(typename Table::const_iterator, const key_type &__k, _Obj &&__obj) {
        auto __ret = try_emplace(__k, std::forward<_Obj>(__obj));
        if (!__ret.second)
            __ret.first->second = std::forward<_Obj>(__obj);
        return __ret.first;
    }

    // move-capable overload
    template <typename _Obj>
    typename Table::iterator
    insert_or_assign(typename Table::const_iterator, key_type &&__k, _Obj &&__obj) {
        auto __ret = try_emplace(std::move(__k), std::forward<_Obj>(__obj));
        if (!__ret.second)
            __ret.first->second = std::forward<_Obj>(__obj);
        return __ret.first;
    }

    // qb local modification (Huly QB-372): std::unordered_map::merge -- an element whose key is absent
    // here MOVES in and leaves `source`; one whose key is already here stays in `source`, untouched.
    // Upstream copied every element and left `source` whole, and its rvalue overload read through
    // const iterators, so it copied too (a move-only mapped type did not compile). A source of the same
    // key, mapped and allocator types gives its NODES (merge_nodes, Huly QB-1004: no allocation, and a
    // pointer to a merged element stays valid); any other moves each element, with one lookup:
    // emplace() only reads its arguments on a hit, and moves them only on a miss.
    template <typename K2, typename V2, typename H2, typename E2, typename A2>
    void
    merge(unordered_map<K2, V2, H2, E2, A2> &source) {
        if (static_cast<const void *>(&source) == static_cast<const void *>(this))
            return; // every key of a map is already in it
        if constexpr (std::is_same_v<K2, K> && std::is_same_v<V2, V> && std::is_same_v<A2, A>) {
            this->merge_nodes(source);
        } else {
            for (auto it = source.begin(); it != source.end();) {
                if (this->emplace(std::move(it->first), std::move(it->second)).second)
                    it = source.erase(it);
                else
                    ++it;
            }
        }
    }

    template <typename K2, typename V2, typename H2, typename E2, typename A2>
    void
    merge(unordered_map<K2, V2, H2, E2, A2> &&source) {
        merge(source);
    }

    friend bool
    operator==(const unordered_map &lhs, const unordered_map &rhs) {
        if (lhs.size() != rhs.size())
            return false;
        for (const typename Table::value_type &value : lhs) {
            auto found = rhs.find(value.first);
            if (found == rhs.end())
                return false;
            else if (value.second != found->second)
                return false;
        }
        return true;
    }
    friend bool
    operator!=(const unordered_map &lhs, const unordered_map &rhs) {
        return !(lhs == rhs);
    }

private:
    struct convertible_to_value {
        operator V() const {
            return V();
        }
    };

    // qb local modification (Huly QB-369): on a miss the mapped value is built in place from ALL of
    // `args` -- zero, one or several -- as std::unordered_map::try_emplace does; upstream forwarded
    // `key, args...` to the PAIR's constructor, so `try_emplace(k)` and `try_emplace(k, a, b)` did not
    // compile. On a hit nothing is constructed, `args` are not touched.
    template <typename KeyType = key_type, class... Args>
    std::pair<typename Table::iterator, bool>
    try_emplace_impl(KeyType &&key, Args &&...args) {
        return this->emplace_piecewise(std::forward<KeyType>(key), std::forward<Args>(args)...);
    }
};

template <typename T, typename H = std::hash<T>, typename E = std::equal_to<T>, typename A = std::allocator<T>>
class unordered_set
    : public detailv10::sherwood_v10_table<T, T, H, detailv10::functor_storage<size_t, H>, E, detailv10::functor_storage<bool, E>, A,
                                           typename std::allocator_traits<A>::template rebind_alloc<detailv10::sherwood_v10_entry<T, A>>,
                                           typename std::allocator_traits<A>::template rebind_alloc<typename std::allocator_traits<
                                               A>::template rebind_traits<detailv10::sherwood_v10_entry<T, A>>::pointer>> {
    using Table = detailv10::sherwood_v10_table<T, T, H, detailv10::functor_storage<size_t, H>, E, detailv10::functor_storage<bool, E>, A,
                                                typename std::allocator_traits<A>::template rebind_alloc<detailv10::sherwood_v10_entry<T, A>>,
                                                typename std::allocator_traits<A>::template rebind_alloc<typename std::allocator_traits<
                                                    A>::template rebind_traits<detailv10::sherwood_v10_entry<T, A>>::pointer>>;

public:
    using key_type = T;

    using Table::Table;
    unordered_set() {}

    template <typename... Args>
    std::pair<typename Table::iterator, bool>
    emplace(Args &&...args) {
        return Table::emplace(T(std::forward<Args>(args)...));
    }
    std::pair<typename Table::iterator, bool>
    emplace(const key_type &arg) {
        return Table::emplace(arg);
    }
    std::pair<typename Table::iterator, bool>
    emplace(key_type &arg) {
        return Table::emplace(arg);
    }
    std::pair<typename Table::iterator, bool>
    emplace(const key_type &&arg) {
        return Table::emplace(std::move(arg));
    }
    std::pair<typename Table::iterator, bool>
    emplace(key_type &&arg) {
        return Table::emplace(std::move(arg));
    }

    // qb local modification (Huly QB-1004): std::unordered_set::merge, by relinking nodes (merge_nodes): the keys absent
    // here leave `source`, the others stay; nothing is allocated, and a pointer to a merged key stays valid.
    template <typename H2, typename E2>
    void
    merge(unordered_set<T, H2, E2, A> &source) {
        this->merge_nodes(source);
    }

    template <typename H2, typename E2>
    void
    merge(unordered_set<T, H2, E2, A> &&source) {
        this->merge_nodes(source);
    }

    friend bool
    operator==(const unordered_set &lhs, const unordered_set &rhs) {
        if (lhs.size() != rhs.size())
            return false;
        for (const T &value : lhs) {
            if (rhs.find(value) == rhs.end())
                return false;
        }
        return true;
    }
    friend bool
    operator!=(const unordered_set &lhs, const unordered_set &rhs) {
        return !(lhs == rhs);
    }
};

namespace detailv10 {
// qb local modification (Huly QB-1284): the one way to a node table's slots -- a detail, no member of the public table.
// head() is the head of a slot's chain: end() for an empty slot, one past the last, or an empty table. An owner that
// lets its values go one at a time -- the slots ascending, each slot's head taken again after each release -- lets them
// go in the order clear() destroys them, holds no position across a value's destructor and allocates nothing: an erase
// never rehashes, only an insertion grows the table.
struct slot_access {
    template <typename Table>
    [[nodiscard]] static typename Table::iterator
    head(Table &table, size_t slot) {
        auto &self = node_table(table);
        if (!self.num_elements || slot > self.num_slots_minus_one || !self.entries[static_cast<ptrdiff_t>(slot)])
            return table.end();
        return {self.entries[static_cast<ptrdiff_t>(slot)], self.entries + static_cast<ptrdiff_t>(slot)};
    }

    // qb local modification (Huly QB-1396): the entries of a node table handed to its owner and let go outside the
    // table, in the order clear() destroys them -- the table's hand_out(), which says what `take` and `leave` are.
    // False, and nothing done, while a clear() walks the table's array.
    template <typename Table, typename Take, typename Leave>
    [[nodiscard]] SKA_EMPTYING_WALK_BODY(static bool)
    hand_out(Table &table, Take const &take, Leave const &leave) noexcept {
        return node_table(table).hand_out(take, leave);
    }

private:
    /// The node table a map or a set is: its public base.
    template <typename T, typename FindKey, typename AH, typename H, typename AE, typename E, typename AA, typename EA, typename BA>
    static sherwood_v10_table<T, FindKey, AH, H, AE, E, AA, EA, BA> &
    node_table(sherwood_v10_table<T, FindKey, AH, H, AE, E, AA, EA, BA> &table) noexcept {
        return table;
    }
};
} // namespace detailv10

} // end namespace ska
