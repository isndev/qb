/*
 * qb - C++ Actor Framework
 * Licensed under the Apache License, Version 2.0 (the "License").
 * See the License for the specific terms.
 */

#include <qb/system/container/unordered_map.h>
#include <gtest/gtest.h>

// R denotes 3.3.0. Use the same key with two different byte counts throughout.
namespace icase_compat_test {
using String = std::string;
using View   = std::string_view;
using Lower  = qb::string_to_lower;
template <class Trait>
using Hashed = qb::icase_unordered_map<int, Trait>;
template <class Trait>
using Ordered = qb::icase_map<int, Trait>;
template <class Trait>
using Opaque = qb::icase_basic_map<std::map<String, int>, Trait>;

struct ViewOnly {
    static String
    convert(View v) {
        return Lower::convert(v);
    }
};
struct Legacy : ViewOnly {
    static void
    fold(const char *s, char *d, std::size_t n) {
        Lower::fold(s, d, n);
    }
};
struct DerivedView : Lower {
    static String
    convert(View v) {
        return Lower::convert(v);
    }
};
struct WithPointer : DerivedView {
    using DerivedView::convert;
    static String
    convert(const char *p) {
        return Lower::convert(View(p));
    }
    static String
    convert(const String &s) {
        return Lower::convert(s);
    }
};
struct WithPointerRef : DerivedView {
    using DerivedView::convert;
    static String
    convert(const char *const &p) {
        return Lower::convert(View(p));
    }
    static String
    convert(const String &s) {
        return Lower::convert(s);
    }
};
struct PointerOnly {
    static String
    convert(const char *p) {
        return Lower::convert(View(p));
    }
};
struct StringOnly {
    static String
    convert(const String &s) {
        return Lower::convert(s);
    }
};

template <class Map>
void
check_array_lookup() {
    Map map;
    map[View("A\0B", 3)] = 7;
    map["a"]             = 8;
    ASSERT_EQ(map.size(), 2u);
    const auto &c = map;
    ASSERT_NE(map.find("A\0B"), map.end());
    EXPECT_EQ(map.find("A\0B")->second, 7);
    ASSERT_NE(c.find("A\0B"), c.end());
    EXPECT_EQ(c.find("A\0B")->second, 7);
    EXPECT_EQ(map.at("A\0B"), 7);
    EXPECT_EQ(c.at("A\0B"), 7);
    const char *p = "A\0B";
    EXPECT_EQ(c.at(p), 8);
    EXPECT_EQ(c.at(static_cast<const char *>(p)), 8);
    EXPECT_EQ(map.erase("A\0B"), 1u);
    ASSERT_EQ(map.size(), 1u);
    EXPECT_EQ(map.begin()->first, "a");
    EXPECT_EQ(c.at("A"), 8);
    EXPECT_FALSE(c.has("A\0B"));
    EXPECT_FALSE(c.has(View("a\0b", 3)));
    map[View("Z\0", 2)] = 9;
    EXPECT_EQ(c.at("z\0"), 9);
}

template <class Map>
void
check_array_storage() {
    const String expected("a\0b", 3);
    const char  *p = "A\0B";
    EXPECT_EQ(Map::convert_key("A\0B"), expected);
    for (int path = 0; path != 3; ++path) {
        Map map;
        if (path == 0) {
            EXPECT_TRUE(map.emplace("A\0B", 7).second);
        }
        if (path == 1) {
            EXPECT_TRUE(map.try_emplace("A\0B", 7).second);
        }
        if (path == 2)
            map["A\0B"] = 7;
        EXPECT_EQ(map.begin()->first, expected);
        EXPECT_TRUE(map.has("A\0B"));
        EXPECT_FALSE(map.has(p));
        map["a"] = 8;
        ASSERT_EQ(map.size(), 2u);
        EXPECT_EQ(map.erase("a"), 1u);
        EXPECT_EQ(map.at(expected), 7);
    }
}

// R finds 7 and erases just the three-byte entry, even with a pointer overload.
TEST(IcaseCompatibility, SizedLookupAndErase) {
    check_array_lookup<Hashed<DerivedView>>();
    check_array_lookup<Ordered<DerivedView>>();
    check_array_lookup<Hashed<WithPointer>>();
    check_array_lookup<Ordered<WithPointerRef>>();
    check_array_lookup<Hashed<Lower>>();
    check_array_lookup<Ordered<Lower>>();
}

// R hands the array to the converter. A C-string conversion stops at the zero,
// even when the lookup path uses a three-byte view of the same array.
template <class Map>
void
check_prefix_storage() {
    EXPECT_EQ(Map::convert_key("A\0B"), "a");
    for (int path = 0; path != 3; ++path) {
        Map map;
        if (path == 0) {
            EXPECT_TRUE(map.emplace("A\0B", 7).second);
        }
        if (path == 1) {
            EXPECT_TRUE(map.try_emplace("A\0B", 7).second);
        }
        if (path == 2)
            map["A\0B"] = 7;
        EXPECT_EQ(map.begin()->first, "a");
        EXPECT_EQ(map.at("A"), 7);
        EXPECT_FALSE(map.has("A\0B"));
        EXPECT_EQ(map.erase("A\0B"), 0u);
        map[View("A\0B", 3)] = 8;
        ASSERT_EQ(map.size(), 2u);
        EXPECT_EQ(map.at("A\0B"), 8);
        EXPECT_EQ(map.erase("A\0B"), 1u);
        ASSERT_EQ(map.size(), 1u);
        EXPECT_EQ(map.begin()->first, "a");
        EXPECT_EQ(map.begin()->second, 7);
    }
}

TEST(IcaseCompatibility, ArrayStorageFollowsTheSelectedConverter) {
    check_prefix_storage<Hashed<DerivedView>>();
    check_prefix_storage<Ordered<DerivedView>>();
    check_prefix_storage<Hashed<WithPointer>>();
    check_prefix_storage<Ordered<WithPointerRef>>();
    check_prefix_storage<Hashed<Legacy>>();
    check_array_storage<Hashed<Lower>>();
    check_array_storage<Ordered<Lower>>();
    char key[131] = "A";
    key[129]      = 'B';
    Hashed<DerivedView> map;
    map[key] = 7;
    EXPECT_EQ(map.at("A"), 7);
    EXPECT_FALSE(map.has(View(key, 130)));
    EXPECT_EQ(map.erase(key), 0u);
}

// R forwards the array on both paths when there is no view lookup or no fold.
template <class Map>
void
check_c_string() {
    Map         map;
    const char *p = "A\0B";
    map[p]        = 1;
    map["A\0B"]   = 2;
    ASSERT_EQ(map.size(), 1u);
    EXPECT_EQ(map.begin()->first, "a");
    EXPECT_EQ(map.at(p), 2);
    EXPECT_EQ(map.at("a\0b"), 2);
    EXPECT_EQ(map.erase("a\0b"), 1u);
    EXPECT_TRUE(map.empty());
    const char bytes[] = {'X', '\0', '\0', 'Y', '\0'};
    EXPECT_EQ(Map::convert_key(bytes), "x");
}

TEST(IcaseCompatibility, ConvertingLookupAlsoUsesTheCStringPrefix) {
    check_c_string<Hashed<PointerOnly>>();
    check_c_string<Opaque<ViewOnly>>();
    check_c_string<Ordered<StringOnly>>();
}

// R receives the pair's already constructed string. Preserve the length at that boundary.
TEST(IcaseCompatibility, InitializerListReceivesStrings) {
    Hashed<Lower> map{{"X\0Y", 1}, {String("X\0Y", 3), 2}};
    EXPECT_EQ(map.at("x"), 1);
    EXPECT_EQ(map.at("x\0y"), 2);
}

struct UnrelatedTemplate : Legacy {
    template <class T>
    static auto
    fold_in_place(T p, std::size_t) {
        return p->size();
    }
};
struct HiddenFold : Lower {
    template <class T>
    static auto
    fold(T p, char *, std::size_t) {
        return p->size();
    }
};

// R accepts all three calls and the explicit instantiation below.
TEST(IcaseCompatibility, LegacyTemplateStaysUninstantiated) {
    Hashed<UnrelatedTemplate> map;
    EXPECT_FALSE(map.has("x"));
    map["X"]         = 1;
    map[String("X")] = 2;
    EXPECT_EQ(map.at("x"), 2);
}

// R accepts insertion alone. A lookup or explicit instantiation in R diagnoses
// the body of the hidden fold. The disabled capacity probe needs neither body.
TEST(IcaseCompatibility, DisabledFoldStaysUninstantiated) {
    Hashed<HiddenFold> map;
    map["X"] = 1;
    EXPECT_EQ(map.begin()->first, "x");
    EXPECT_EQ(map.lookup_fold_capacity, 0u);
}

struct Imports : Lower {
    using Lower::convert;
    static void
    fold(const char *s, char *d, std::size_t n) {
        for (std::size_t i = 0; i < n; ++i)
            d[i] = s[i] >= 'a' && s[i] <= 'z' ? static_cast<char>(s[i] - 32) : s[i];
    }
    static String
    convert(const String &s) {
        String k = s;
        fold(s.data(), k.data(), s.size());
        return k;
    }
    static String
    convert(const View &v) {
        return convert(String(v));
    }
    template <std::size_t N>
    static String
    convert(const char (&a)[N]) {
        return convert(String(a, N - 1));
    }
};

template <class Map>
void
check_imports() {
    Map map;
    map[String("x")] = 1;
    EXPECT_EQ(map.begin()->first, "X");
    const char *p = "X";
    EXPECT_TRUE(map.has(String("x")));
    EXPECT_TRUE(map.has(View("x")));
    EXPECT_TRUE(map.has("X"));
    EXPECT_TRUE(map.has(p));
    map["X"] = 2;
    EXPECT_EQ(map.size(), 1u);
    EXPECT_EQ(map.at("x"), 2);
}

// R stores X, finds all four forms and retains one entry.
TEST(IcaseCompatibility, ImportingReleaseOverloadsPreservesUppercase) {
    check_imports<Hashed<Imports>>();
    check_imports<Ordered<Imports>>();
}

struct NamedView : Lower {
    static String
    convert(const String &s) {
        return Lower::convert(s);
    }
    static String
    convert(const View &v) {
        return Lower::convert(v);
    }
    static String convert(View &&) = delete;
};

// R passes a named const view for both pointer categories and for long keys.
TEST(IcaseCompatibility, DeletedViewRvalueDoesNotDisableLookup) {
    Hashed<NamedView> map;
    const char       *p = "a";
    map[String("A")]    = 1;
    EXPECT_TRUE(map.has(p));
    EXPECT_TRUE(map.has(static_cast<const char *>(p)));
    EXPECT_TRUE(map.has("a"));
    String long_key(200, 'A');
    map[long_key] = 2;
    EXPECT_EQ(map.at(long_key.c_str()), 2);
}

// R rejects both direct conversions. The fallback uses a named const view.
TEST(IcaseCompatibility, AmbiguousConversionsUseTheNamedView) {
    const char       *p = "a";
    Opaque<NamedView> opaque;
    opaque[String("A")] = 1;
    EXPECT_TRUE(opaque.has(p));
    // R's direct array conversion is ambiguous. The named view still carries the full key.
    check_array_storage<Ordered<NamedView>>();
}

// R uses the named view where direct pointer or array conversion is deleted or ambiguous.
TEST(IcaseCompatibility, DeletedDirectConversionsCanStillUseViews) {
    struct NoPointer : DerivedView {
        using DerivedView::convert;
        static String
        convert(const String &s) {
            return Lower::convert(s);
        }
        static String convert(const char *) = delete;
    };
    struct NoArray : DerivedView {
        using DerivedView::convert;
        static String
        convert(const String &s) {
            return Lower::convert(s);
        }
        static String convert(const char (&)[2]) = delete;
    };
    struct NoMutable : DerivedView {
        using DerivedView::convert;
        static String
        convert(const String &s) {
            return Lower::convert(s);
        }
        static String convert(String &) = delete;
    };
    struct NoTemporary : DerivedView {
        using DerivedView::convert;
        static String convert(View &&) = delete;
        static String
        convert(const String &s) {
            return Lower::convert(s);
        }
    };
    const char       *p = "A";
    String            k = "a";
    Hashed<NoPointer> map;
    map[k] = 1;
    EXPECT_TRUE(map.has(p));
    EXPECT_TRUE(map.has(k.c_str()));
    EXPECT_TRUE(map.has("A"));
    Hashed<NoArray> a;
    a[k] = 1;
    EXPECT_TRUE(a.has("A"));
    Hashed<NoMutable> m;
    m[std::as_const(k)] = 1;
    EXPECT_TRUE(m.has(k));
    Hashed<NoTemporary> n;
    n[k] = 1;
    EXPECT_TRUE(n.has("a"));
}

// R forwards a mutable lvalue even through const map operations and key erase.
TEST(IcaseCompatibility, MutableReferenceRemainsUsable) {
    struct Mutable {
        static String
        convert(String &s) {
            return Lower::convert(s);
        }
        static String convert(const String &) = delete;
    };
    Hashed<Mutable> map;
    String          key = "Ab";
    map[key]            = 1;
    EXPECT_TRUE(map.has(key));
    EXPECT_EQ(std::as_const(map).at(key), 1);
    EXPECT_EQ(map.erase(key), 1u);
    EXPECT_EQ(key, "Ab");
}

struct Counters {
    inline static int strings = 0, views = 0, moves = 0;
    static String
    convert(const String &s) {
        ++strings;
        return Lower::convert(s);
    }
    static String
    convert(const View &v) {
        ++views;
        return Lower::convert(v);
    }
    static String
    convert(String &&s) {
        ++moves;
        String tmp = std::exchange(s, {});
        return Lower::convert(tmp);
    }
};

// R selects the original overload. For a consuming rvalue converter R loses the probe.
TEST(IcaseCompatibility, LookupForwardsTheOriginalProbe) {
    Hashed<Counters> map;
    String           key(200, 'A');
    map[key]          = 1;
    Counters::strings = Counters::views = Counters::moves = 0;
    EXPECT_TRUE(map.has(key));
    EXPECT_EQ(Counters::strings, 1);
    EXPECT_EQ(Counters::views, 0);
    EXPECT_TRUE(map.has(View(key)));
    EXPECT_EQ(Counters::views, 1);
    EXPECT_EQ(map.at(std::move(key)), 1);
    EXPECT_EQ(Counters::moves, 1);
    EXPECT_TRUE(key.empty());
    key.assign(200, 'A');
    EXPECT_EQ(map.erase(std::move(key)), 1u);
    EXPECT_EQ(Counters::moves, 2);
    EXPECT_TRUE(key.empty());
}

// R can insert the key but tries to pass a view to the long conversion, even for short lookups.
TEST(IcaseCompatibility, FoldDoesNotRequireViewConversionForEveryKey) {
    struct MutableFold {
        static String
        convert(String &k) {
            return Lower::convert(k);
        }
        static void
        fold(const char *s, char *d, std::size_t n) {
            Lower::fold(s, d, n);
        }
    };
    Hashed<MutableFold> map;
    for (std::size_t n : {1u, 200u}) {
        String k(n, 'A');
        map[k] = 1;
        EXPECT_TRUE(map.has(k));
        EXPECT_EQ(map.erase(k), 1u);
    }
}

struct OtherName : Legacy {
    using folds_as = int;
};
struct AccidentalSelf : Legacy {
    using folds_as = AccidentalSelf;
    static void
    fold_in_place(char *d, std::size_t) {
        *d = 'z';
    }
};

// R ignores both pre-existing aliases and leaves the duplicate unchanged.
TEST(IcaseCompatibility, UnrelatedMemberTypesRemainInert) {
    EXPECT_EQ(Hashed<OtherName>::lookup_fold_capacity, 128u);
    EXPECT_EQ(Hashed<AccidentalSelf>::lookup_fold_capacity, 128u);
    Hashed<AccidentalSelf> map;
    map[String("A")] = 1;
    EXPECT_TRUE(map.has("a"));
    String k = "A";
    EXPECT_FALSE(map.try_emplace(std::move(k), 2).second);
    EXPECT_EQ(k, "A");
}

struct Foreign {
    using folds_as = int;
};
struct Upper : Lower {
    static String
    convert(View v) {
        return Imports::convert(v);
    }
};
struct Multiple
    : Upper
    , Foreign {};
struct Private : Upper {
private:
    using folds_as = Private;
};
struct Value : Upper {
    static constexpr int folds_as = 1;
};
struct Template : Upper {
    template <class T>
    using folds_as = T;
};
struct PrivateBase : private Lower {
    static String
    convert(View v) {
        return Imports::convert(v);
    }
};

template <class Trait>
void
check_derived() {
    Hashed<Trait> map;
    EXPECT_EQ(map.lookup_fold_capacity, 0u);
    map["a"] = 1;
    EXPECT_EQ(map.begin()->first, "A");
    EXPECT_TRUE(map.has("A"));
    EXPECT_EQ(map.erase("a"), 1u);
}

// R misses with the inherited lowercase fold. The privately inherited fold is inaccessible in R.
TEST(IcaseCompatibility, OwnershipIsIndependentOfMemberLookup) {
    check_derived<Multiple>();
    check_derived<Private>();
    check_derived<Value>();
    check_derived<Template>();
    check_derived<PrivateBase>();
    check_derived<const volatile Upper>();
}

// R sees only the program's declarations. Access checks alone cannot prevent ambiguity.
TEST(IcaseCompatibility, DerivedClassesCanUseTheirOwnNames) {
    struct D
        : Lower
        , Foreign {
        folds_as v = 1;
    };
    struct Other {
        enum { trait_names_itself = 1, trait_names_another = 2, trait_folds_in_place = 3, stored_key = 4 };
    };
    struct Map
        : Hashed<Lower>
        , Other {
        int
        sum() const {
            return trait_names_itself + trait_names_another + trait_folds_in_place + stored_key;
        }
    };
    EXPECT_EQ(D{}.v, 1);
    EXPECT_EQ(Map{}.sum(), 10);
}

// R's default and cv-qualified traits all fold up to 128. R copies duplicate strings.
TEST(IcaseCompatibility, CvQualificationDoesNotChangeTheTrait) {
    EXPECT_EQ(Hashed<const Lower>::lookup_fold_capacity, 128u);
    EXPECT_EQ(Ordered<volatile Lower>::lookup_fold_capacity, 128u);
    EXPECT_EQ(Hashed<const volatile Lower>::lookup_fold_capacity, 128u);
    Ordered<const Lower> map;
    map["a"] = 1;
    String k = "A";
    EXPECT_FALSE(map.try_emplace(std::move(k), 2).second);
    EXPECT_EQ(k, "a");
}

// R gives 128 to both but rejects the actual buffer calls.
TEST(IcaseCompatibility, CapacityUsesTheReleaseProbeEvenForAnInvalidBufferCall) {
    struct References : ViewOnly {
        static void
        fold(const char *&, char *&, std::size_t &) {}
    };
    struct Ambiguous : Legacy {
        using Legacy::fold;
        static void
        fold(const char *, char (&)[128], std::size_t) {}
    };
    Hashed<References> first;
    Ordered<Ambiguous> second;
    EXPECT_EQ(first.lookup_fold_capacity, 128u);
    EXPECT_EQ(second.lookup_fold_capacity, 128u);
    first["x"] = second["x"] = 1;
    EXPECT_TRUE(first.has("X"));
    EXPECT_TRUE(second.has("X"));
}

struct CapacityOnly : ViewOnly {
    static void
    fold(const char *&, char *&, std::size_t &) {}
    template <class T>
    static auto
    fold(T &&s, char *, std::size_t &&) {
        return s->size();
    }
};

// R never needs the deduced return type of the array call to report a capacity.
TEST(IcaseCompatibility, CapacityDoesNotInstantiateTheBufferCall) {
    EXPECT_EQ(Ordered<CapacityOnly>::lookup_fold_capacity, 128u);
}

struct InPlaceRefs : ViewOnly {
    static void
    fold_in_place(char *&, std::size_t &) {}
};
struct SizeRef : ViewOnly {
    static void
    fold_in_place(char *, std::size_t &) {}
};
struct Result : ViewOnly {
    template <class T>
    [[nodiscard]] static bool
    fold_in_place(T p, std::size_t n) {
        Lower::fold(p, p, n);
        return true;
    }
    [[nodiscard]] static bool
    fold(const char *s, char *d, std::size_t n) {
        Lower::fold(s, d, n);
        return true;
    }
};

struct Generic {
    template <class T>
    static String
    convert(const T &v) {
        if constexpr (requires { v->first; })
            return "b";
        else
            return Lower::convert(v);
    }
};

// R selects key erase for a mutable iterator accepted by the converter.
// A const_iterator still selects position erase.
TEST(IcaseCompatibility, IteratorAcceptedAsAKeyKeepsReleaseOverloadResolution) {
    Ordered<Generic> map;
    map["a"] = 1;
    map["b"] = 2;
    auto it  = map.begin();
    map.erase(it);
    ASSERT_EQ(map.size(), 1u);
    EXPECT_EQ(map.begin()->first, "a");
    map.erase(map.cbegin());
    EXPECT_TRUE(map.empty());
}

template <class Map>
void
check_pointer() {
    Map         map;
    const char *p = "A\0B";
    EXPECT_EQ(Map::convert_key(p), "a");
    EXPECT_TRUE(map.emplace(p, 1).second);
    EXPECT_FALSE(map.try_emplace(static_cast<const char *>(p), 2).second);
    EXPECT_EQ(map[p], 1);
    EXPECT_EQ(map.at("a"), 1);
    EXPECT_EQ(map.erase(p), 1u);
}

// R accepts pointers for every operation with these overload sets.
TEST(IcaseCompatibility, PointerStorageDependsOnTheConverter) {
    check_pointer<Hashed<Legacy>>();
    check_pointer<Ordered<StringOnly>>();
    check_pointer<Hashed<WithPointer>>();
}

struct ReleaseSet {
    static String
    convert(const String &v) {
        return Lower::convert(v);
    }
    static String
    convert(const View &v) {
        return Lower::convert(v);
    }
    template <std::size_t N>
    static String
    convert(const char (&a)[N]) {
        return Lower::convert(a);
    }
};

// R rejects ambiguous pointer lookup without the transparent fold.
TEST(IcaseCompatibility, OpaqueAndLegacyPointerFallbacksUseTheWholeCString) {
    Opaque<Lower>      opaque;
    Hashed<ReleaseSet> legacy;
    String             s(129, 'X');
    const char        *p = s.c_str();
    opaque[s] = legacy[s] = 1;
    EXPECT_TRUE(opaque.has(p));
    EXPECT_TRUE(legacy.has(p));
}

// R ignores in-place functions with or without a buffer fold.
TEST(IcaseCompatibility, NoFoldDoesNotEnableUnrelatedInPlace) {
    struct Unrelated : ViewOnly {
        static void
        fold_in_place(char *d, std::size_t) {
            *d = 'z';
        }
    };
    Hashed<Unrelated> map;
    map[String("A")] = 1;
    EXPECT_TRUE(map.has("a"));
}

struct Boundary : ViewOnly {
    inline static int folds = 0;
    template <class T>
    static void
    fold(T s, char *d, std::size_t n) {
        ++folds;
        Lower::fold(s, d, n);
    }
};
struct InPlaceOnly : ViewOnly {
    inline static int calls = 0;
    static void
    fold_in_place(char *d, std::size_t n) {
        ++calls;
        Lower::fold(d, d, n);
    }
};
struct Independent : Boundary {
    inline static int calls = 0;
    static void
    fold_in_place(char *d, std::size_t n) noexcept {
        ++calls;
        Lower::fold(d, d, n);
    }
};
struct Descendant : Independent {};
struct Allocating : Lower {
    inline static int calls = 0;
    static void
    fold(const char *s, char *d, std::size_t n) {
        ++calls;
        String copy(s, n);
        Lower::fold(copy.data(), d, n);
    }
};
struct TextKey {
    String text;
};

struct GenericConverter : Lower {
    using Lower::convert;

    template <class K>
    static auto
    convert(const K &key) {
        return Lower::convert(key.text);
    }
};

struct GenericFold : Lower {
    using Lower::convert;
    using Lower::fold;

    template <class P>
    static auto
    fold(P p, char *, std::size_t) {
        return p->size();
    }
    static String
    convert(const TextKey &key) {
        return Lower::convert(key.text);
    }
};

struct OptedFold : GenericFold {};
} // namespace icase_compat_test

template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::InPlaceRefs> = true;
template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::SizeRef> = true;
template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::Result> = true;
template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::Boundary> = true;
template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::InPlaceOnly> = true;
template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::Independent> = true;
template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::Allocating> = true;
template <>
inline constexpr bool qb::icase_trait_owns_folds<icase_compat_test::OptedFold> = true;

// R instantiates the unrelated in-place template's enclosing class without inspecting it.
// Its buffer probe diagnoses HiddenFold. SizeRef is harmless.
template class qb::icase_basic_map<std::map<std::string, int, std::less<>>, icase_compat_test::UnrelatedTemplate>;
template class qb::icase_basic_map<std::map<std::string, int, std::less<>>, icase_compat_test::HiddenFold>;
template class qb::icase_basic_map<std::map<std::string, int, std::less<>>, icase_compat_test::SizeRef>;

namespace icase_compat_test {

// R ignores the in-place overloads. A discarded nodiscard buffer result fails with warnings as errors.
TEST(IcaseCompatibility, InPlaceChecksPrvaluesAndDiscardsResultsExplicitly) {
    Hashed<InPlaceRefs> refs;
    Hashed<SizeRef>     size;
    Ordered<Result>     result;
    refs[String("A")]   = 1;
    size[String("A")]   = 1;
    result[String("A")] = 1;
    EXPECT_TRUE(refs.has("a"));
    EXPECT_TRUE(size.has("a"));
    EXPECT_TRUE(result.has("a"));
}

// R accepts the template and folds 0 and 128, never 129.
TEST(IcaseCompatibility, OptedInTemplateIncludesBothEndpoints) {
    Hashed<Boundary> map;
    EXPECT_EQ(map.lookup_fold_capacity, 128u);
    for (std::size_t n : {0u, 128u, 129u}) {
        String key(n, 'X');
        map[key]        = 1;
        Boundary::folds = 0;
        EXPECT_TRUE(map.has(key));
        EXPECT_EQ(Boundary::folds, n <= 128 ? 1 : 0);
    }
}

// R converts on both inserts. Opt-in works with no fold, without noexcept, and on an opaque base.
TEST(IcaseCompatibility, InPlaceDoesNotDependOnBufferLookupOrNoexcept) {
    Hashed<InPlaceOnly> map;
    Opaque<Independent> opaque;
    EXPECT_EQ(map.lookup_fold_capacity, 0u);
    EXPECT_EQ(opaque.lookup_fold_capacity, 0u);
    InPlaceOnly::calls = Independent::calls = 0;
    map[String("X")]                        = 1;
    opaque[String("X")]                     = 1;
    EXPECT_EQ(InPlaceOnly::calls, 1);
    EXPECT_EQ(Independent::calls, 1);
    EXPECT_TRUE(map.has("x"));
    EXPECT_TRUE(opaque.has("x"));
}

// R uses the independent buffer fold. Specializations do not pass to descendants.
TEST(IcaseCompatibility, IndependentOptInDoesNotPropagate) {
    Hashed<Descendant> map;
    Independent::calls = Boundary::folds = 0;
    map[String("X")]                     = 1;
    EXPECT_TRUE(map.has("x"));
    EXPECT_EQ(map.lookup_fold_capacity, 128u);
    EXPECT_EQ(Independent::calls, 0);
    EXPECT_EQ(Boundary::folds, 1);
}

// R runs the allocating trait inside the bound. A miss at at() can allocate for the exception.
TEST(IcaseCompatibility, CapacityOnlyDescribesTheWrapperBuffer) {
    Ordered<Allocating> map;
    String              key(24, 'X');
    map[key]          = 1;
    Allocating::calls = 0;
    EXPECT_EQ(map.at(key), 1);
    EXPECT_EQ(Allocating::calls, 1);
    EXPECT_THROW((void) map.at("absent"), std::out_of_range);
    EXPECT_EQ(Allocating::calls, 2);
}

// R copies on duplicates. A non-opted derivative keeps this behavior. A user converter can consume a duplicate.
TEST(IcaseCompatibility, DuplicateStateFollowsTheConversionPath) {
    struct Empty : Lower {};
    Hashed<Empty> map;
    map["a"] = 1;
    String k = "A";
    EXPECT_FALSE(map.try_emplace(std::move(k), 2).second);
    EXPECT_EQ(k, "A");
    EXPECT_EQ(map[std::move(k)], 1);
    EXPECT_EQ(k, "A");
    Hashed<Counters> consuming;
    consuming[View("x")] = 1;
    Counters::moves      = 0;
    String probe         = "X";
    EXPECT_FALSE(consuming.try_emplace(std::move(probe), 2).second);
    EXPECT_EQ(Counters::moves, 1);
    EXPECT_EQ(consuming.at(View("X")), 1);
}

class FriendTrait {
    template <class, class>
    friend class qb::icase_basic_map;

    static String
    convert(View v) {
        return Lower::convert(v);
    }
    static void
    fold(const char *s, char *d, std::size_t n) {
        Lower::fold(s, d, n);
    }
};

// R checks access in the befriended class.
TEST(IcaseCompatibility, TheMapCanRemainAFriend) {
    Hashed<FriendTrait> map;
    EXPECT_EQ(map.lookup_fold_capacity, 128u);
    map["A"] = 1;
    EXPECT_TRUE(map.has("a"));
}

struct OnlyRvalues : ViewOnly {
    static void
    fold(const char *&&, char *, std::size_t &&) {}
};

// R ignores a fold accepting only rvalue pointer and size arguments.
TEST(IcaseCompatibility, LegacyRequiresTheReleaseProbeToo) {
    Hashed<OnlyRvalues> map;
    EXPECT_EQ(map.lookup_fold_capacity, 0u);
    map["X"] = 1;
    EXPECT_TRUE(map.has("x"));
}

struct NoRvalue : Lower {
    using Lower::convert;
    static String convert(String &&) = delete;
};

// R accepts an imported array overload even when string rvalues are deleted.
TEST(IcaseCompatibility, DeletedStringRvalueLeavesArrayOverloadsUsable) {
    Hashed<NoRvalue> map;
    map["a"] = 1;
    EXPECT_TRUE(map.has("a"));
}

struct NamedViewCounter : Lower {
    inline static int strings = 0, views = 0;
    static String
    convert(const View &v) {
        ++views;
        return Lower::convert(v);
    }
    static String
    convert(const String &v) {
        ++strings;
        return Lower::convert(v);
    }
};

// R calls the named view overload on the transparent long path even for a string.
TEST(IcaseCompatibility, LongDerivedLookupStillReceivesTheNamedView) {
    Hashed<NamedViewCounter> map;
    String                   key(129, 'A');
    map[key]                  = 1;
    NamedViewCounter::strings = NamedViewCounter::views = 0;
    EXPECT_TRUE(map.has(key));
    EXPECT_EQ(NamedViewCounter::strings, 0);
    EXPECT_EQ(NamedViewCounter::views, 1);
}

struct ArrayOverload : ViewOnly {
    using ViewOnly::convert;
    inline static int arrays = 0;
    template <std::size_t N>
    static String
    convert(const char (&a)[N]) {
        ++arrays;
        return Lower::convert(a);
    }
};

// R selects the array overload directly on both storage and converting lookup.
TEST(IcaseCompatibility, DedicatedArrayOverloadKeepsTheOriginalArgument) {
    Hashed<ArrayOverload> map;
    ArrayOverload::arrays = 0;
    map["A\0B"]           = 1;
    EXPECT_TRUE(map.has("a\0b"));
    EXPECT_EQ(ArrayOverload::arrays, 2);
}

// R forwards an rvalue-only probe even to a consuming converter.
TEST(IcaseCompatibility, RvalueOnlyConverterReceivesTheCallerObject) {
    struct Key {
        String bytes;
    };
    struct Take {
        static String
        convert(Key &&k) {
            return std::exchange(k.bytes, {});
        }
    };
    Ordered<Take> map;
    map[Key{"a"}] = 1;
    Key k{"a"};
    EXPECT_TRUE(map.has(std::move(k)));
    EXPECT_TRUE(k.bytes.empty());
    k.bytes = "a";
    EXPECT_EQ(map.erase(std::move(k)), 1u);
    EXPECT_TRUE(k.bytes.empty());
}

// R can report zero for a trait that is still incomplete.
TEST(IcaseCompatibility, ForwardDeclarationDoesNotRequireABaseList) {
    struct Incomplete;
    EXPECT_EQ(Ordered<Incomplete>::lookup_fold_capacity, 0u);
}

// R selects the inherited array overload. Only TextKey needs the generic body.
TEST(IcaseCompatibility, GenericConverterAcceptsTemporaryKeys) {
    Hashed<GenericConverter> map;
    map["Abc"]         = 1;
    map[String("ABC")] = 2;
    String key         = "aBc";
    map[key]           = 3;
    map[View("abC")]   = 4;
    ASSERT_EQ(map.size(), 1u);
    map[TextKey{"KEY"}] = 5;
    ASSERT_EQ(map.size(), 2u);
    EXPECT_TRUE(map.has("ABC"));
    EXPECT_EQ(map.at("abc"), 4);
    EXPECT_NE(map.find(TextKey{"key"}), map.end());
    EXPECT_EQ(map.erase("abc"), 1u);
    ASSERT_EQ(map.size(), 1u);
    EXPECT_EQ(map.begin()->first, "key");
    EXPECT_EQ(map.erase(TextKey{"Key"}), 1u);
}

template <class Map>
void
check_imported_overloads() {
    Map           map;
    const String  s("AbC");
    const View    v("aBc");
    const TextKey k{"XYZ"};
    map[s]             = 1;
    map[v]             = 2;
    map["ABC"]         = 3;
    map[String("abc")] = 4;
    ASSERT_EQ(map.size(), 1u);
    map[k] = 5;
    ASSERT_EQ(map.size(), 2u);
    ASSERT_NE(map.find("AbC"), map.end());
    EXPECT_EQ(map.at("ABC"), 4);
    ASSERT_NE(map.find(k), map.end());
    EXPECT_EQ(map.at(k), 5);
    EXPECT_EQ(map.erase(v), 1u);
    ASSERT_EQ(map.size(), 1u);
    EXPECT_EQ(map.at("xYz"), 5);
    EXPECT_EQ(map.erase(k), 1u);
    EXPECT_TRUE(map.empty());
}

// R imports the three string conversions and never deduces convert<String> or convert<View>.
// The unopted derivative keeps the results with capacity zero instead of R's 128.
TEST(IcaseCompatibility, GenericConverterLeavesImportedOverloadsAlone) {
    EXPECT_EQ(Ordered<GenericConverter>::lookup_fold_capacity, 0u);
    check_imported_overloads<Ordered<GenericConverter>>();
    check_imported_overloads<Hashed<GenericConverter>>();
    check_array_storage<Hashed<GenericConverter>>();
    check_array_lookup<Ordered<GenericConverter>>();
}

// R selects the inherited non-template fold. An address probe would deduce fold<const char *>.
TEST(IcaseCompatibility, GenericFoldLeavesImportedOverloadsAlone) {
    EXPECT_EQ(Hashed<GenericFold>::lookup_fold_capacity, 0u);
    check_imported_overloads<Ordered<GenericFold>>();
    check_imported_overloads<Hashed<GenericFold>>();
    EXPECT_EQ(Ordered<OptedFold>::lookup_fold_capacity, 128u);
    check_imported_overloads<Ordered<OptedFold>>();
    check_imported_overloads<Hashed<OptedFold>>();
}

struct PointerAndTemplate : PointerOnly {
    using PointerOnly::convert;
    template <class K>
    requires(!std::is_array_v<K>)
    static auto
    convert(const K &key) {
        return Lower::convert(key.text);
    }
};

// R selects the pointer overload for arrays. No other argument type needs to work.
TEST(IcaseCompatibility, ArrayConversionNeverProbesAnUnrelatedView) {
    using Map          = Ordered<PointerAndTemplate>;
    const char bytes[] = {'\0', 'A', '\0', '\0', 'B', '\0', '!'};
    EXPECT_EQ(Map::convert_key(bytes), "");
    Map map;
    map[""]    = 1;
    map[bytes] = 2;
    ASSERT_EQ(map.size(), 1u);
    EXPECT_EQ(map.at(bytes), 2);
    EXPECT_EQ(map.erase(bytes), 1u);
    EXPECT_TRUE(map.empty());
}

struct Shorten {
    inline static int         calls = 0;
    inline static const char *seen  = nullptr;
    static String
    convert(char (&key)[4]) {
        ++calls;
        seen = key;
        return String(1, key[3]);
    }
};

// R passes the original array even if the last byte is nonzero and the result
// happens to be the length of the C-string prefix.
TEST(IcaseCompatibility, ShorteningConverterRunsOnceOnTheOriginalArray) {
    char             key[] = {'A', '\0', 'B', 'Z'};
    Ordered<Shorten> map;
    Shorten::calls = 0;
    EXPECT_EQ(map.convert_key(key), "Z");
    EXPECT_EQ(Shorten::seen, key);
    EXPECT_EQ(Shorten::calls, 1);
    map[key] = 1;
    EXPECT_EQ(map.begin()->first, "Z");
    EXPECT_EQ(Shorten::seen, key);
    EXPECT_EQ(Shorten::calls, 2);
    EXPECT_EQ(map.at(key), 1);
    EXPECT_EQ(Shorten::seen, key);
    EXPECT_EQ(Shorten::calls, 3);
    EXPECT_EQ(map.erase(key), 1u);
    EXPECT_EQ(Shorten::seen, key);
    EXPECT_EQ(Shorten::calls, 4);
}

struct DeletedFold : Lower {
    static void fold(const char *, char *, std::size_t) = delete;
    static String
    convert(const String &key) {
        return key;
    }
    template <class K>
    static auto
    convert(const K &key) {
        return key.text;
    }
};

// R forwards the string when its fold probe fails. A view probe instantiates
// a generic converter that only works for TextKey.
TEST(IcaseCompatibility, DeletedFoldKeepsTheForwardedLookup) {
    Hashed<DeletedFold> map;
    String              key = "A";
    map[key]                = 1;
    EXPECT_EQ(map.lookup_fold_capacity, 0u);
    EXPECT_TRUE(map.has(key));
    EXPECT_EQ(map.at(TextKey{"A"}), 1);
    EXPECT_EQ(map.erase(std::move(key)), 1u);
}

struct ArrayResult {
    template <std::size_t N>
    static View
    convert(const char (&key)[N]) {
        return View(key, N - 1);
    }
};

// R passes the returned view straight to emplace and find. It cannot be
// implicitly converted to the string return type of convert_key.
TEST(IcaseCompatibility, ArrayConverterCanReturnAView) {
    Ordered<ArrayResult> map;
    EXPECT_TRUE(map.emplace("A\0B", 1).second);
    EXPECT_EQ(map.begin()->first, String("A\0B", 3));
    EXPECT_TRUE(map.has("A\0B"));
    EXPECT_FALSE(map.has("A"));
    EXPECT_EQ(map.erase("A\0B"), 1u);
}
} // namespace icase_compat_test
