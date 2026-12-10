#!/usr/bin/env python3
"""check-abi-macro-split.py — refuse a build-mode macro that changes qb's ABI.

The completeness authority is a compiled fact, `check-abi-layout-modes.py` (ctest
`qb-core-test-unit-abi-layout-modes`: qb's headers compiled in each build mode, the layout
clang gives every record compared), and this reader of qb's own text is the early warning,
line-precise, and a guard of two things no layout shows -- a template no header instantiates,
a virtual function added to a class that has a vtable; the vendored headers it skips.

WHY THIS EXISTS
---------------
Twice in one day a *public type* was found to be selected by a build-mode macro:

  * `qb::unordered_map` picked a different container under `NDEBUG`;
  * `qb::Event::id_type` was `EventId` under `NDEBUG` and `const char *` otherwise,
    which moved `Event::dest` from byte 8 to byte 16.

Both are the same defect. `NDEBUG` is not part of a library's identity — a consumer sets
it from `CMAKE_BUILD_TYPE`, which nothing forces to agree with how the installed
`libqb-core.a` was compiled. When a build-mode macro selects a type, member or alignment
in a *header*, the library and its consumer silently disagree about memory layout. qb's
events are memcpy-relocated across cores and the header is shipped in the install tree,
so the failure mode is silent misrouting or a corrupted read, not a link error.

No CMake gate can catch this: `find_package()` runs before generator expressions are
evaluated, and any `add_compile_options(-UNDEBUG)` placed after it escapes. The only
check that sees the truth is one that reads the header the compiler will actually read.
That is this script.

WHAT IT FORBIDS
---------------
Inside a `#if`/`#ifdef`/`#ifndef`/`#elif` conditional on a build-mode macro (`NDEBUG`,
`_DEBUG`, `DEBUG`; the optimizer's `__OPTIMIZE__`, `__NO_INLINE__` and `__OPTIMIZE_SIZE__`,
which GCC and Clang define from the -O level a consumer's CMAKE_BUILD_TYPE gives -- what
`__OPTIMIZE_SIZE__` derives is not followed: libev's fallback derives EV_FEATURES from it,
and of what that changes no header reads more than EV_FEATURE_CODE and EV_FEATURE_DATA,
which are build-mode macros by name --; MSVC's `__MSVC_RUNTIME_CHECKS` (/RTC1, CMake's Debug
flags) and `_ITERATOR_DEBUG_LEVEL` (its library's, following `_DEBUG`), from MSVC's
documentation, not run here; or a macro derived from one: `#define`d inside such a
conditional, or whose replacement names a build-mode macro or a derived one -- `#define
QB_CHECKED _DEBUG`, `#define QB_RELEASE defined(NDEBUG)`; a name behind `::`, `.` or `->` is
a member's, no macro: `::lg::Level::DEBUG` --: it governs as the macro it derives from does)
in a scanned HEADER, these are errors -- the reading applies to the headers the script scans
(`.h`, `.hh`, `.hpp`, `.hxx`, `.tpp`, `.ipp`, `.inl`), and nothing else is read. The
conditional is read WHOLE: its continuation lines are spliced to it as the preprocessor
splices them, with no space (`#if defined(X) \\` / `&& !defined(NDEBUG)`; `#ifndef NDE\\` /
`BUG` is `#ifndef NDEBUG`), and so are the lines a block comment it opened runs over (`#if
defined(X) /* ...` / `... */ && !defined(NDEBUG)`: a comment is one space before any
directive is read). Every other directive is read whole the same way (`#pragma \\` /
`pack(push, 1)` is the pragma, rule 1). And a line is the compiler's: a header is split at a
line feed alone, after `\\r\\n` and `\\r` -- a form feed, a vertical tab, U+0085, U+2028,
U+2029 or FS / GS / RS ends no line (`#ifndef<FF>NDEBUG` is `#ifndef NDEBUG`); a byte order
mark is no character of line 1; and a `//` comment ends at its line feed unless a backslash
ends the line -- blanks between the two included, as GCC and Clang splice them.

  1. an alignment: `alignas(...)`, `#pragma pack` -- and its operator spellings,
     `_Pragma("pack(...)")`, `__pragma(pack(...))`, a call whose argument begins with
     `pack(` (qb's own `DO_PRAGMA(pack(push, 1))`) --, `ms_struct` (the layout of
     bit-fields) and Apple clang's `#pragma options align=...` / `#pragma align=...` (a
     record of 5 bytes in one build mode, 8 in the other, under `packed`) in the same
     spellings, written as the pragma is (`#pragma ms_struct on`, `__pragma(ms_struct on)`,
     `DO_PRAGMA(ms_struct on)`, `_Pragma("options align=packed")`, `DO_PRAGMA(align=packed)`),
     `__declspec(align(...))`, `__attribute__((aligned / packed))`, `[[gnu::aligned /
     packed]]` -- in any position of its list: `[[nodiscard, gnu::aligned(8)]]`,
     `__attribute__((unused, aligned(8)))`, `__declspec(noinline align(8))` --, and the
     project's alignment macros -- a name the scanned headers `#define` as one of those,
     a pragma of these included: `_Pragma`'s string or `__pragma(...)` wherever it stands
     in the replacement, a macro's call that begins as the pragma where it BEGINS the
     replacement (`#define QB_PACK_BEGIN _Pragma("pack(push, 1)")`, `#define QB_PACK1
     DO_PRAGMA(pack(push, 1))`, expanded under the conditional; a string that holds
     `pack(`, or a call of `pack` behind other tokens, makes none) --, or any `QB_*ALIGN*`
  2. a type alias           `using X = ...;`  /  `typedef ...;` -- with a macro or an
     attribute between its name and its `=` (`using X QB_DEPRECATED("...") = ...;`, `using
     X __attribute__((deprecated)) = ...;`, `using X [[deprecated]] = ...;`; an `=` behind
     the KEYWORD `operator` is none: `using Base::operator=;`), wherever it
     stands on its line, or written over several (`using X` / `= ...;`): behind an attribute
     (`[[maybe_unused]] typedef ...;`) or a macro that takes no `;`, and in the
     REPLACEMENT of a `#define` the conditional governs (`#define QB_ID_DECL using
     id_type = std::uint16_t`: the declaration, carried by a macro)
  3. a class/struct/union/enum DEFINITION (a forward declaration is fine) -- at class
     and namespace scope behind an access specifier, an attribute or a macro in capitals
     too (`public: enum class Kind { A, B };`, `[[deprecated]] struct Tag {};`,
     `DEP_NODISCARD enum class Kind : T { A };`) --, in such a replacement too
  4. a NON-STATIC DATA MEMBER, read STRUCTURALLY: at class scope, every declaration
     that is not a member function, a static member, a `using` / `typedef`, a `friend`,
     a `static_assert`, a template or a nested type -- whatever its declarator: an
     initializer (`T x = v;`, `T x{};`), a pointer or a reference in any style
     (`T *p;`, `T &r;`), east const, a type of several words (`unsigned long long x;`,
     `struct S s;`, `enum E e;`), a bit-field, several declarators (`int a, b;` -- and
     beside a function's: `int f(), x;`, `void f() const, (*g)(int);`), an
     array of several bounds, template arguments that hold parentheses
     (`std::function<void()> f;`), a nested name (`typename T::type x;`), a pointer to
     function (`void (*fn)(int);`) or to member (`void (Event::*pm)(int);`) -- behind a
     calling convention or a macro too (`void (__cdecl *fn)(int);`, `void (WINAPI
     *fn)(DWORD);`, `int (DEP_UNUSED *p);`, `void (__cdecl Event::*pm)(int);`), behind
     any type (`decltype(x) (__cdecl *fn)(int);`, `std::vector<std::vector<int>>
     (WINAPI *make)(int);`, `struct tm (*clock_fn)(void);`), whatever names the
     member's class (`void (T::template rebind<int>::*pm)(int);`, `void
     (A<B<C<D<int>>>>::*pm)(int);`) --, a name in parentheses (`int (x);`), an
     attribute, and a declaration written over several lines, one of which the
     conditional governs
  5. a VIRTUAL function declared at class scope (`virtual`; `override` or `final`
     anywhere behind its parameter list; or a pure-specifier, `= 0` and nothing else): a
     slot of the vtable, and the pointer to it, in one build mode alone
  6. a BASE CLASS, or an enumeration's UNDERLYING TYPE: a line of a class's or an
     enumeration's head that the conditional governs when the head began outside it; and an
     ENUMERATOR under the conditional, in an enumeration anywhere -- at class or namespace
     scope, or in a function's body, whose type a deduced return type can carry into a
     record --, whatever its underlying type: it shifts the VALUES of the enumerators behind
     it (`enum class state : std::uint8_t { running, checking, stopped };`, `checking` under
     the conditional: a Release library stores `stopped` as 1, a Debug consumer reads 1 as
     `checking`), which no layout shows -- for an enumeration of a fixed type this reading
     is the only guard --; and, in an unscoped `enum` with no `: type`, its size, which the
     compiler chooses from the enumerators' values (from any of them under `-fshort-enums`:
     `debug_wide = 0x100000000,`) -- an unnamed one too, constants alone: `sizeof` of one of
     its enumerators reads its size (`enum { k = 4, ... }; char pad[sizeof(k)];`). Any line
     of the body under the conditional is one -- an X-macro's call, an `#include`,
     `#include_next` or `#import`; a line inside a value's own braces (`a = int{` / the
     conditional / `},`) or in any branch of any conditional --, and so is a line on which
     the ENUMERATION'S text names a macro the conditional derives
     (`QB_DEBUG_STATES(QB_ENUMERATOR)`, in the `#else` of a platform conditional too; what
     stands beside the enumeration on that line is none of it: `enum class st { a, b };
     QB_TRACE("f");`). Each enumerator's line is its own: an enumeration whose KEYWORD
     stands on a line the conditional governs is refused on that line by the rule that reads
     it (3 or 2: the definition), and each of its enumerators' lines under a conditional is
     refused on its own line too. One at the END of an enumeration, or followed only by
     enumerators with values of their own, shifts nothing and is refused all the same: the
     SET of values a consumer may pass differs by build mode. `// abi-lint: allow <reason>`
     exempts the line it stands on: one enumerator's line under a conditional, or the
     keyword's line's own finding -- never another line of the enumeration --; one written
     over several lines is annotated on each; and an enumerator's line under NO conditional
     (one that names a derived macro) by nothing but the annotation on that line
  9. an `#include` -- `#include_next`, `#import` -- at class scope: the file it names
     declares members there, and the directive is no code this reads

And anywhere in a scanned header, conditional or not:

  7. `qb::debug` -- the `constexpr bool` that qb/io.h derives from `NDEBUG` -- as a
     template argument, an array bound or the operand of `alignas`
  8. a macro derived from a build-mode macro, expanded in a class's or an enumeration's
     head (`enum class Kind : QB_KIND_T {`), in a declaration
     at class scope -- a member, a base or a `virtual` behind a `#define` -- or in a type
     alias WHEREVER it stands (`using id_type = QB_ID_T;` at namespace scope, under no
     conditional, then `struct Event { id_type id; };`: the 2026-08 defect, through a
     macro) -- behind an attribute or a macro too (`[[maybe_unused]] typedef QB_ID_T
     id_type;`) --; and such a macro that CARRIES a declaration -- an alias or a type's
     definition in its replacement, or in the replacement of a macro it expands --,
     expanded outside class scope (`#define QB_ID_DECL using id_type = QB_ID_T`, then
     `QB_ID_DECL;`)
 10. a header whose braces this cannot follow (below) -- or that it ends with a parenthesis
     or a bracket still open, rule 10's twin: every later brace was read as an argument's
     (`#if 0` / `(see the note` / `#endif`); what a scope leaves open goes on with its
     parent (`EV_CPP(` / `})`) --, or that holds a template head it
     cannot read (`template <int N, bool Small = N < 8>`: nothing tells a class's body
     from a function's behind it): the structural rules 4, 5, 6 and 8 are off for it, so
     it is an error of its own -- no line's finding: no `allow` answers it -- unless a line
     of the header says why, `// abi-lint: unfollowed <reason>`; and that line is an error
     where the braces ARE followed, or with no reason. A head this cannot place is no
     longer one of them (`class dep_export(1) Box {`, `struct DEP_EXPORT(1) Box
     dep_final(2) {`, `DEP_STRUCT(debug_box) {`: rounds 16 to 20 left such a head
     unfollowed, or read it as a function's where its text seemed to say so): its brace is
     read with the class rules (below)

Outside class scope -- at namespace scope, in the body of a function read as one -- rule 4
is the first version's SHAPE match (`Type name;` with no initialiser and no `(`), unchanged.

WHAT IT ALLOWS
--------------
Everything that changes behaviour but not layout, in what this reader reads: `assert`,
`static_assert`, logging, `fprintf` diagnostics, statements, the bodies of the functions it
PROVES functions (an enumerator under the conditional in one is refused, rule 6; a type
defined in one, below; a body it does not prove a function's -- one behind a head that holds
a class key or `enum`, or behind a macro's call alone -- is read as a class's, below),
member functions declared under the conditional, and `#define`s that do not name a type. A
`constexpr bool` flag, or a static member declared under the conditional, changes no layout
UNTIL a type reads it -- a template argument, an array bound or a member's type that names
such a constant (review A4-E's EP3: `std::conditional_t<detail::marks_checked, ...>
_marks;`; EP4: `char _marks[detail::marks_width::n];`) is the listed limit below, the
compiled layout check's, and nothing's in a class template no header instantiates. Those are
why the conditionals qb has today pass. (They still leave a formal ODR difference on inline
functions containing `assert()` — see dev/analysis/EVENT-ID-ABI-3.0.md §3.4 — but they
change no layout.)

HOW IT READS A HEADER, AND WHAT IT STILL DOES NOT SEE
-----------------------------------------------------
It is not a compiler. Comments and literals are blanked, digraph braces (`<%`, `%>`) are
braces, the preprocessor's
conditionals are followed (each branch read from the scope its `#if` began in), and
braces are matched to tell a class's scope from a namespace's, a function's body or an
initializer's. A declaration at class scope is then classified by its shape: a
parameter list makes a function, `static` a static member, anything else a data
member. A name in capitals before a parenthesis is read as a macro's -- unless it stands
where a function's own name does: as the constructor or destructor of its class, or
behind exactly one type AND before what ends a function's declarator (`void RESET();`,
`void RESET() const noexcept {`, `= 0`, `-> T`, `&&`, an attribute): a name behind its
parenthesis makes it a macro, and the declaration a data member's (`int DEP_ATTR(8)
debug_x;`), and so do an array's bound, a bit-field's width or a second declarator.
What stands before it is counted so: a type's word; a name; a name in capitals where a
pointer operator or another name follows it -- a type (`SSL *ssl DEP_GUARDED_BY(mu);`,
`DWORD n DEP_GUARDED_BY(mu);`: data members) --; and `decltype(...)`, a type before a
name and none alone (`decltype(x) DEP_FIELD(mask);` declares what the macro expands
to). And `void (*get())(int);` is the function it declares only where a parenthesis
stands directly behind the DECLARED name, the last one of its group: one inside an
array's bound declares no function (`void (*hooks[sizeof(void *)])(int);` is an array
of pointers, a data member), nor does one behind an attribute or a macro's call that
stands between the pointer operator and the name (`void (*__attribute__((unused))
fn)(int);`, `int (*DEP_ATTR(8) p);`). A group DIRECTLY behind a name in capitals -- no blank
between them -- is that macro's arguments, never a declarator's own name in parentheses:
`Flags DEP_FIELD(mask) (DEP_CC *p);` declares a data member (review 1284-20-G, V08: read
as a function `mask` at every commit since 43067fca).

A parenthesised group is read ON THE SAFE SIDE. It is a function's parameter list only
where THREE things hold. One stands there: directly behind a declared name that stands
behind a type (`void RESET(Event *other);`, `DEP_NODISCARD Result visit(Other
Event::*f);`), or behind the class's own name with no type before it, its constructor's
(`Event(Event *parent);`) -- the name read as any name, a macro the scanned headers
define or not. Its inside READS as one, or as nothing else: it is empty, begins with a
type's word, a qualified name, `...` or an attribute, or is names and a pointer, or a
name and a parenthesised declarator (`Foo (*cb)(int)`) -- never
a group, a number, a literal, an operator or an operand's keyword (`dbg_attr(8) int x;`,
`int x dbg_attr(8);`: unread -- a group that wholly holds another is none either: `Foo
DEP_ATTR ((x));` declares x). And nothing behind it says otherwise: another group
(`(WINAPI *hook)(int)`, `(WINAPI *hooks)[4]`), a type's word, a name that is none of a
function's qualifiers and not in capitals (`int dep_attr(int) x;`), an initializer (`=
nullptr`, `= 0.5`; `= 0` too behind the class's own name: no constructor is pure).
Behind a name whose type only a macro of the project, or a macro's call, can spell
(`const EV_ATOMIC_T *addr() const;`), it is one where its inside begins as a parameter
does FOR SURE or a function's own qualifier follows it (`const`, `noexcept`, `-> T`, `=
delete`, `= default`); and behind a type and the keywords, attributes or macros before
it, a group whose inside begins as ONE name -- no type's word -- and a bound or an
attribute is a declarator (`const Foo (x[4]);`, `QB_API Foo (x[4]);`, `const Foo (x
[[maybe_unused]]);`) where no function's qualifier follows it; a comma or an `=` at its
top level makes it a parameter list (`QB_HANDLE_T open(Peer[4], int n);`). Anywhere
else the group is what its inside reads as, and never a parameter list: a declarator led
by a calling convention, a macro or an attribute
(`void (__cdecl *hook)(int);`, `void (WINAPI *hook)(DWORD);`, `int (DEP_UNUSED *p);`,
`decltype(x) (__cdecl Event::*pm)(int);`, `Event (DEP_UNUSED Event::*pm) = nullptr;`), a
declared name in parentheses (`int (x);`, `int ((x));` -- and `int (max)(int a, int
b);`, the function it is; a call in lower case behind such a name is a macro's: `int (x)
dep_guard(mu);` declares x), or a group that is neither: a macro's arguments before the
declaration (`dep_attr(8) int x;`), a bit-field's width (`unsigned bits : (4);`), a
declarator in two pairs of parentheses behind a word (`const Foo ((*p));`), a group
behind a group nothing resolved. What the reading cannot resolve is meant to be a data
member's, refused -- never a function's: that is what the control's forms and the
witnesses of this script's reviews measure, and what they found read otherwise is listed
below. A group that a calling convention or `__attribute__` /
`__declspec` leads is a declarator wherever it stands (`Event (__cdecl *next);`: no
constructor). A type is its words, ONE name or `decltype(...)`; a template-id counts
for its name whatever its arguments hold (`std::vector<std::vector<int>>`; an `operator`
they name declares no operator: `Bind<&Foo::operator()> (cb);` declares cb); and names
are joined by `::` across no white space before it (`QB_ATTR ::ns::Foo` is a macro and
a type). The words the reading writes for itself -- an operator's name, `->`, what a
declarator returns -- are spelled as no identifier of a header is: `int
operator_count;` is a data member.

A pointer to member's operator is its class's NAME before the `*`: names joined by
`::`, each with its template arguments to any depth, `template` before a name,
`decltype(...)` for the first (`Event::*`, `A::B::*`, `::Event::*`, `T<int, long>::*`,
`A<B<C<D<int>>>>::*`, `T::template rebind<int>::*`, `decltype(x)::*`), read by a scan
that counts its brackets -- behind a calling convention or a macro too (`void (__cdecl
Event::*pm)(int);`). A type's words before that name make the group a parameter list
(`void visit(int Event::*field) const;`, `Event(int Event::*f);`), and a type's word
begins no class's name (`void visit(int ::Event::*field) const;`). And `= 0` behind a
parameter list is a pure-specifier -- rule 5, with the `virtual` keyword or without it
--: a data member initialized with 0 that the reading took for a function is refused
with it, and `= 0.5` or `= 0 | 4` is no pure-specifier.

A class's head is read as one whatever stands before its keyword: the template heads are
taken off, their brackets counted (a `<` behind a group or a number is the operator),
and the LAST `class` / `struct` / `union` behind which nothing stands but what a class's
head holds makes the brace a class's -- behind a requires-clause with parentheses too
(`template <class T> requires std::integral<T> && (sizeof(T) == 4) struct Box {`) --, and
a class key behind a trailing return type's `->` is the return type's: `auto make() ->
struct Foo {` is a function. An elaborated type before TWO names declares a member,
braces behind it or not (`struct tag mark{};`, `enum kind what = {};`).

A brace is one of three things (round 20, ninth pass: the DEFAULT, not a grammar). (a)
Layout-bearing by its head: a head that holds a class key or `enum` outside its groups is
a class's or an enumeration's -- `struct DEP_EXPORT(1) Box dep_final(2) {`, `typedef
struct DEP_EXPORT(1) Box dep_final(2) {`, `enum dep_export(1) Kind {`, `struct Foo make()
{`, `static struct ev_loop *loop() {` -- unless what no such head holds outside its groups
says it is none: `operator` or a trailing return type's `->` before the key, an `=`
behind it. (b) Not layout-bearing by a SURE test, each named in the head: a namespace or
a linkage specification (`extern "C" {`); a function's body -- a head that holds a
parameter list behind a declared name (a call with no name, type or qualifier before it,
`dep_struct(debug_box) {`, is none -- unless a type's keyword names it, `int (__cdecl
*make(int n)) {`: no macro is so named --; and a group led by a word behind a type of one
name or a name in capitals is a call's or a macro's arguments, `Foo (__cdecl *make(int n))
{`, `DWORD (WINAPI *get(void)) {`: no parameter list of its own is proven there); a brace
inside a parenthesis (a lambda's body, a braced argument); an initializer behind `=`, or
behind `, name` after an initializer's brace, or behind a declarator whose type no class
head spells (a template-id, a qualified name, a type's keyword, a pointer or a reference:
`std::atomic<bool> stop{false}`); a statement's or a value's brace inside a body none of the
class rules read. (c) Everything else is UNPLACED, and read with the class rules (4, 5, 8,
9, rule 6's base) as (a) is: `template <> struct debug_traits<int{1}> {` -- the argument's
brace ended the declaration, the body's brace behind `>` is unplaced and read (review
1284-20-G, M1: at the eighth pass it was skipped, a member under the conditional passed) --,
`DEP_STRUCT(debug_box) {`, `DEP_CLASS debug_box {` (a key a macro supplies), `Foo x{`,
`TEST(a, b) {`. A body read so ends its declaration at its closing brace (a declarator
behind it is a declaration of its own, a member's at class scope). No evidence of a function
is weighed for a head that is not proven one: eight passes of deciding from its text each
opened a silent pass. This can only ADD refusals to the eighth pass's reading: no header of
the trees below and no row of the round's table or sweeps goes from refused to accepted.

The price is on the visible side, each line answered by `// abi-lint: allow <reason>` on
the line it reports: a statement under a build-mode conditional, or a derived macro, in a
body read as a class's -- a FUNCTION that returns an elaborated type or `enum E`, or
whose declarator sits in a group led by a word behind a type of one name or a name in
capitals (`Foo (__cdecl *make(int n)) {`, `DWORD (WINAPI *get(void)) {`), or a body behind a
macro's call alone -- is refused as a member (a call there is a macro's, which may declare
one). Measured when this reading was written (the ninth pass of round 20), on the headers
the script reads -- qb's src and tests, the three modules, the examples: 0 unplaced braces
holding a governed line, 0 lines refused anew; 13 heads that return an elaborated type --
`struct ev_loop *`, `struct io_uring_sqe *`, `struct event_base *`, in libev's C, ev.h and
the tests -- and no line of them refused. In review 1284-20-A's sweeps of the declarator
grammar it refuses, of the functions the eighth pass accepted, 15 132 of 7 859 676 -- each
named in capitals, its call read as a macro's (a false positive listed below) -- and 102 of
the fuzz's 548 508, each of the shape above: a group led by a word. On what the script does
NOT read, for whoever points it at sources: qb's test sources hold 89 lines that the default
refuses, in 26 bodies of gtest's `TEST(suite, name) {` / `TEST_F` (a call in capitals of a
macro defined in gtest.h -- the same text as `DEP_STRUCT(debug_box) {` -- with statements
under `#ifndef NDEBUG` in death tests). In review 1284-20-E's third-party corpus, in what
the script reads: 3 lines -- upb 2, statements in the `#else` branches of an NDEBUG
conditional in a function that returns a `struct upb_*` pointer (a group directly behind a
name in capitals is that macro's arguments now: the V08 reading above), absl 1, in a gtest
`TYPED_TEST_P` body; with the `.inc` files read too, upb 4 and absl 18.

A declaration read as a function's declares ONE thing. One that holds a comma at its top
level -- outside every group and every template-id -- declares more: `int f(), x;`, `int
x, f();`, `void f() const, (*g)(int);`, `int (*f(int))(double), x;` each declare a data
member beside their function, and one parameter list made the whole declaration a
function's (until round 20). What it declares besides the function cannot be told from
here: it is a data member's, refused. The one comma a function's declaration holds at
that level stands between the initializers of the class's OWN constructor, behind the
colon that follows its parameter list (`Event() : a(0), b(1) {}`; `int x : 3, f();` has
a bit-field's colon there, and is refused). A template-id is taken out whatever its
arguments hold: `<<`, `<=` and `>=` between them are operators, no brackets
(`std::array<char, 1 << 10> buf() const;`, `std::enable_if_t<N >= 2, int> f();`).

THE READING OF A BRACE IS FROZEN for this release (round 20, ninth pass): what a later
review finds that is NOT a refusal lost against an earlier commit and has no instance in
qb, the modules or the examples is LISTED below with a LIMIT form of the control -- the
reading does not change for it -- and the compiled layout check is what holds a layout
there (a record-layout dump of the headers in each build mode, compared record by record).

What that reading misses, by construction:

  * a layout selected by `qb::debug` named WITHOUT its namespace (`debug` alone, inside
    `namespace qb`) -- in a member's type, in an alias a record then holds (`using tick_t =
    std::conditional_t<debug, std::uint64_t, std::uint32_t>;`), in an enumeration's
    underlying type (`enum class kind : std::conditional_t<debug, std::uint16_t,
    std::uint8_t> {...};`) --, or through a variable or a trait computed from it (the
    compiled layout check measures each, in a record it compiles: an alias or an
    enumeration no record holds, it does not -- nor a class template no header
    instantiates, 101 of qb's 144 by review A4-E's count: there NOTHING sees it);
  * a build-mode macro tested in an expression (`#if` aside): `sizeof`, a template
    argument, an array bound or an enumerator's value that names `NDEBUG`-derived
    constants other than `qb::debug` (`enum class st { a = debug_base };`, `debug_base` a
    constant `#ifndef NDEBUG` defines); and what `__OPTIMIZE_SIZE__` derives (a macro
    defined under it is not derived: libev's fallback taints EV_FEATURES whole, and of its
    bits no header reads more than EV_FEATURE_CODE and EV_FEATURE_DATA, build-mode macros
    by name -- followed, the derivation refused 68 lines of qb's src the two bits do not
    reach);
  * a macro defined OUTSIDE the scanned roots from a build-mode macro (a compiler's, a
    dependency's), and a macro that derives from one through `#if defined(X)` in a file
    the scan does not read;
  * a derived macro expanded where no rule looks: a function's parameter or return type,
    a variable or a constant at namespace scope that a
    type then reads (`inline constexpr std::size_t n = QB_N; struct S { char a[n]; };`),
    a template argument outside an alias and outside a class;
  * a declaration a macro CARRIES when it is none of the two this looks for in a
    replacement -- an alias, a type's definition at the replacement's beginning --: a
    variable or a constant a type then reads, a definition behind other tokens of the
    replacement, a replacement built by `##`; an alias of a derived macro whose KEYWORD
    a macro defined under no conditional supplies (`#define QB_TYPEDEF typedef`, then
    `QB_TYPEDEF QB_ID_T id_type;`); and a carrying macro defined outside the scanned
    roots;
  * a macro from OUTSIDE the scanned roots that spells a declarator, a type or a
    specifier where the text of the header reads as a function's declaration -- what no
    reading of the text tells apart; each is a form of the control, planted as it is
    read: a pointer or a reference to the class's OWN type behind such a macro, with
    nothing or a brace behind the group (`Event (DEP_UNUSED *next);`, `Event (DEP_UNUSED
    &self);`: the constructor `Event(Event *parent);`); a pointer -- or a reference, or
    a pointer to member -- behind such a macro, or a name in parentheses, where another
    one stands before the type (`DEP_NODISCARD
    Result (DEP_UNUSED *p);`, `DEP_NODISCARD Result (x);`: the function `DEP_NODISCARD
    Result visit(Other *p);`); a data member whose declarator such a macro produces
    directly behind its type -- in capitals, with nothing but a function's own
    qualifiers after it (`Flags DEP_FIELD(mask);`, `int DEP_ATTR(8) DEP_FIELD(x);`, and
    behind a pointer operator, `int *DEP_NONNULL (p);`: the function `Foo *MAKE(Tag);`),
    or in lower case, with arguments that read as a parameter list (`Flags
    dep_field(mask);`) --; a macro in lower case invoked behind the type with such
    arguments and the declared name in capitals behind it (`int dep_attr(int)
    DEBUG_X;`), invoked behind the declared name (`int x dep_guard(mu);`), or written
    between the type and a declarator or a name in parentheses (`Foo dep_attr (DEP_CC
    &&p);`, `bool dep_attr (x);`);
    `override`, `final` or `virtual` that a macro spells (`void check() const
    DEP_OVERRIDE;`); and a function-like macro
    invoked at class scope with no `;` after it, read as part of the declaration that
    follows (`DEP_FIELD(int, x)` on a line, then a member function). A macro the
    scanned headers define, or one of the project's prefix (`QB_`, `QBM_`, `QEV_`), is
    known for one: a name in capitals so defined or so prefixed is never a function's;
  * the other way -- a function refused, a false positive, one annotated line --: a function
    named in capitals with a name behind its parameter list that is none of a function's
    qualifiers (`void RESET() DEP_COLD;`), behind a return type in capitals with nothing
    between (`DWORD RESET();`), behind a macro in capitals and a type (`DEP_NODISCARD Result
    RESET();`), behind a macro's call whose argument is a name (`dep_attr(reason) void
    RESET();`) or behind `decltype(...)` alone (`decltype(x) RESET();`); a function named in
    lower case with a name in lower case behind its parameter list (`void f() dep_cold;`),
    or with a call in lower case behind it whose argument is an expression (`void f()
    dep_noexcept_if(sizeof(int) > 2);`); a function that returns a pointer to function or to
    member and whose own name stands in parentheses behind a calling convention or a macro
    in capitals, or is written in capitals before a parameter that begins with no type's
    word (`void (*(__stdcall get)(int))(int);`, `void (*__cdecl (get)(int))(int);`, `void
    (*DEP_NONNULL (get)(int))(int);`, `void (*RESET(Tag))(int);`); a function that returns a
    pointer, a reference or a pointer to member, declared in a group behind a macro that
    stands behind its type -- a macro of the project, or one from outside behind
    `decltype(...)`, a type in capitals or another macro (`std::size_t QB_ATTR (WINAPI
    *get(int));`, `decltype(x) DEP_ATTR (WINAPI *get(int));`: the group is read as the
    macro's arguments); a function whose return type a macro of the project spells, or a
    macro's call, and whose one parameter is a pointer or a reference to a type of one name,
    or that type alone, with none of a function's qualifiers behind it (`QB_HANDLE_T
    open(Peer *peer);`, `DEP_RESULT(int) open(Peer *peer);`, `QB_HANDLE_T open(Peer);` --
    `QB_HANDLE_T open(Peer *peer) const;` and `... = delete;` are read right), or an array
    of it unnamed (`QB_HANDLE_T open(Peer[4]);`: ONE name and a bound in a group behind a
    type is a declarator, `const Foo (x[4]);`); a function defined under the conditional
    whose return type is written `struct S` or `enum E`, or declared so with a brace in it
    (`struct S f(Foo f = {});`) (rule 3 reads the line as a type's definition where the line
    begins with the keyword; and a function that returns `struct S` has its body read as a
    class's wherever it stands: `inline struct S RESET() { return x; }`, `constexpr struct S
    DEP_ATTR (DEP_CC *make(int)) { return x; }`); two functions declared in ONE declaration
    (`void f(), g();`: what a function's declaration declares besides it is not read); a
    macro invoked in lower case as a declaration of its own (`dep_declare(int, x);`: as one
    in capitals always was); a parameter that is ONE name and a bound in parentheses behind
    a type of one name (`void visit(Foo (x[4]));`: the group is read as a declarator); a
    call whose argument begins with a call of `pack`, on a line the conditional governs
    (`run(pack(x));`: read as a pragma's operator spelling), or a macro whose replacement
    begins with such a call, expanded on one (`#define QB_SEND(x) send(pack(x))`: read as
    `DO_PRAGMA(pack(push, 1))` is); a type defined under the conditional in a function's
    body (`inline int f() { struct L { int v; }; ... }`: rule 3 reads the line); a statement
    under the conditional, or a derived macro, in the body of a function that returns an
    elaborated type -- decorated or not, behind a specifier or not (`struct tm make() {`,
    `static struct ev_loop *loop() {`, `struct DEP_ATTR(1) Foo make(int n) {`) -- or in a
    body behind a macro's call alone (`TEST(suite, name) {`, a test macro's in a header) or
    in that of a function whose declarator sits in a group led by a word behind a type of
    one name or a name in capitals (`Foo (__cdecl *make(int n)) {`, `DWORD (WINAPI
    *get(void)) {`: the group reads as a call's or a macro's arguments; `int (__cdecl
    *make(int n)) {` is read right): its body is read as a class's (above), and one
    annotated line answers each line it reports; a name under the conditional in the braces
    that initialize a variable of an elaborated type (`struct Foo foo{` / the conditional /
    `debug_b` / ... `};`: the braces are read as a class's body, `struct Foo foo` a class's
    head, and what a class's closing brace ends with no `;` is read as a declaration -- and
    so in the braces of `Foo x{` / the conditional / `debug_b` / `};`, whose type a macro
    may spell: unplaced); a line under the conditional in the body of a function that
    returns `enum E` (`enum Kind make(int n) {`, `enum Kind MAKE(int n) DEP_COLD {`: a head
    that holds `enum` outside its groups is an enumeration's, as one that holds a class key
    is a class's -- every line of an enumeration's body is read); an enumerator under the
    conditional at the END of an enumeration, or followed only by enumerators with values of
    their own (rule 6: no value shifts, the set of values does; annotated, it passes); and
    whatever stands in a declaration behind its sixty-fourth group read so;
  * a directive spelled with a digraph or a trigraph (`%:ifndef NDEBUG`, `??=if`): it is
    read as code;
  * an alignment attribute written over several lines, its keyword on a line of its own
    (rule 1 reads a line at a time);
  * a class or an enumeration defined inside a macro's arguments (`DEP_DECLARE(enum
    class st : int { ... })`): a brace inside parentheses is read as a lambda's body;
  * a pragma's call -- pack, `ms_struct`, `options align` -- in a macro's replacement behind
    other tokens (`#define QB_BEGIN f(); DO_PRAGMA(pack(push, 1))`: `_Pragma` and
    `__pragma` are read wherever they stand, a call only where it begins the replacement);
  * a base or an enumeration's underlying type in a branch of the conditional other than
    its FIRST (`#ifdef NDEBUG` / `#else` / the line), and in a build-mode conditional
    nested in the `#else` of another: each branch is read from the scope its `#if` began in
    and the scope the first branch left is kept -- a member, a virtual function or an alias
    that ends in the branch is refused, and an enumerator's line wherever it stands in the
    body, but rule 6 fires when the head closes, behind the branch (a record's base and
    size: the compiled layout check measures them);
  * a `_Pragma` whose string stands on the next line (`_Pragma(` / `"pack(push, 1)")`: a
    line is read at a time; the compiled layout check measures it, in a record it
    compiles);
  * a bound written with digraphs in a group behind a type (`const Foo (x<:4:>);`: only
    the braces' digraphs, `<%` `%>`, are read as what they spell; the compiled layout
    check measures it);
  * an `#include` under a build-mode conditional OUTSIDE class scope whose file declares
    types or aliases (the file is read on its own when it lies under the scanned roots,
    with no knowledge of the conditional that includes it); and an `#include` under none
    in an enumeration's body of a file that holds the conditional (`#include
    "states_part.h"`, the enumerator under the conditional in it: the file is read on its
    own, at namespace scope);
  * a header whose braces do not balance once comments and literals are blanked -- a brace a
    macro supplies, a brace the two branches of an `#if` do not agree on in a way the
    snapshot of the scope cannot follow: rule 10 refuses it, and with its `abi-lint:
    unfollowed <reason>` line the shape rule ALONE reads its declarations: a member with an
    initializer, a base, a virtual function or an enumerator under a build-mode conditional
    are not seen in that header (the note every run prints names the four); and BOTH braces
    of a class that macros supply (`#define QB_BEGIN struct Event {`, `#define QB_END };`):
    they balance, nothing of them is in the header's text, and the class's members are read
    at namespace scope, where the shape rule alone looks;
  * anything in a file the scan excludes (vendored code) or that is not a header.

What it costs in time: on the shapes the round measured, a time that grows as the header
does, but for those below, all older than the round, where it grows as the square of a
count. Every brace of one declaration reads the declaration again, but one directly behind
the declaration's `=`, or behind `, NAME` where the last brace was an initializer's: a brace
behind a type (`inline int a0 = int{0}, a1 = int{1}, ...;`), behind a pointer's name
(`*p0{nullptr}, *p1{nullptr}`), a lambda's body (`[]{ return 0; }() + []{ return 0; }()`),
and any brace of a declaration whose first 64 characters hold `template` anywhere (`inline
int template_a0 = {0}, ...`); a declaration, an enumeration's body or an initializer across
many conditionals (each `#if` keeps a copy of the scope it began in, what was read so far
with it); a chain of macros each defined from the next, in reverse order (`#define M0 M1`,
`#define M1 M2`, ...: the derivation is asked again until nothing changes). Bodies one
behind another, each behind a macro's call with no `;` between them (`DEP_HANDLER(x) { ...
}`, a test macro's shape), were one declaration to the reader until the ninth pass, each
brace reading it again -- 2 000 in over 10 s with a009c08a's script, 466d3d55's stopped at
30 s on 1 000 --; each such body is unplaced now, and ends its declaration at its brace:
2 000 in under a tenth of a second. Braces behind a bound, an attribute or a bit-field's
width (`a0[1]{0}`, `a0 [[maybe_unused]]{0}`, `a0 : 1 {0}`), each of which read its whole
declaration again until the ninth pass, are no longer among them (2 000 in 5 to 10 s with
a009c08a's script, under a tenth of a second now). Measured on the round's host through the
command line, by the run of these bytes as committed, under the load average the round's
account gives beside each figure (its log's first line names the commit): 2 000 declarators
of the pointer's brace shape in 5 to 10 s (466d3d55's script: 2 to 5 s for it and for each
of the three above), 4 000 entries under conditionals in 2 to 5 s, 800 macros in reverse in
1 to 3 s; every other shape the round measured, at up to 16 000 of its unit (32 000 to
128 000 for some), in under 3 s. A busier host takes longer (9.69 s for a brace shape,
review 1284-20-F); what checks these bounds is the round's own tool, in no repository, and
no run of the script holds them.

What changes the layout of a record that a compiled header defines is measured beyond
this reading by the compiled layout check (a record-layout dump of the headers in each
build mode, compared record by record); not a class template no header instantiates, an
enumeration no record uses, a function's signature, nor an enumerator's VALUE: an
enumerator under the conditional in an enumeration of a fixed type is this reading's
alone.

The bias is deliberate — a false positive costs one annotated line, a false negative
costs silent memory corruption in a consumer — and the escape hatch below is how a
line the reading takes wrongly is resolved.

ESCAPE HATCH
------------
A line may be exempted with a trailing comment:

    // abi-lint: allow <reason>

It exempts the findings PRINTED FOR THE LINE IT STANDS ON, and nothing else: it changes
nothing of how a brace is read -- a class head so annotated is read as the class it is, its
body with it (review 1284-20-F, m1) --. A finding is printed on the line of what it refuses:
a declaration written over several lines on its declarator's line, never on an access
specifier's, an attribute's or a macro call's line that only precedes it (`private:` / `int
debug_x = 0;` is printed on the member's line, and a comment on `private:` exempts nothing:
review 1284-20-G, m2). On an enumeration's keyword's line it exempts that line's own
finding; each enumerator's line is its own, annotated or refused -- one under no conditional
(a derived macro's) too: the keyword's annotation never reaches it. The reason is mandatory
and is words: a bare `abi-lint: allow` -- nothing behind it but punctuation, or the marker
written inside a block comment (`/* // abi-lint: allow */` keeps `*/`) -- is itself an error
on ANY line, so an exemption always carries an argument someone had to write down. Every run
lists each LINE an annotation exempted, and each annotation that exempted nothing, as a
note, and counts both in its last line, OK or not: no run exits 0 by an exemption the count
does not show. The marker -- and `abi-lint: unfollowed` -- counts in a comment only: the
same words in a string literal exempt nothing and say nothing. `braces not followed` (rule
10) is no line's finding, and no `allow` answers it: `// abi-lint: unfollowed <reason>` on a
line of the header does, and every run says that header's structural rules were off.

USAGE
-----
    ./scripts/check-abi-macro-split.py            # scans src/ from the qb root
    ./scripts/check-abi-macro-split.py DIR [DIR…]

Exit status: 0 clean, 1 findings, 2 usage/IO error.
"""

from __future__ import annotations

import bisect
import copy
import os
import re
import sys

# NDEBUG, MSVC's _DEBUG, DEBUG; the optimizer's, which GCC and Clang define from the -O level a consumer's
# CMAKE_BUILD_TYPE gives: `__OPTIMIZE__` from -O1 on, `__NO_INLINE__` at -O0 (review 1284-20-F, d7: `#ifndef
# __OPTIMIZE__` / `int debug_x = 0;` passed; sizeof 8 at -O0, 4 at -O2), `__OPTIMIZE_SIZE__` at -Os (MinSizeRel: 8 at
# -O2, 4 at -Os; review 1284-20-G, m4); MSVC's `__MSVC_RUNTIME_CHECKS` (/RTC1, which CMake's Debug flags for MSVC hold)
# and `_ITERATOR_DEBUG_LEVEL` (its library's, following `_DEBUG`) -- from MSVC's documentation, not run here (d1); and
# libev's EV_FEATURE_CODE and EV_FEATURE_DATA, by NAME: see GOVERNS_ONLY
BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG", "__OPTIMIZE__", "__NO_INLINE__", "__OPTIMIZE_SIZE__",
                     "__MSVC_RUNTIME_CHECKS", "_ITERATOR_DEBUG_LEVEL", "EV_FEATURE_CODE", "EV_FEATURE_DATA")
# A build-mode macro whose DERIVATION is not followed: a line under it is governed, a macro defined under it is not
# derived. libev's fallback in qb's ev.h (`#ifndef EV_FEATURES` / `#if defined __OPTIMIZE_SIZE__` / `#define EV_FEATURES
# 0x7c`) is compiled by a unit that reaches ev.h with no configuration header (src/qb/ev/CMakeLists.txt: "a miss is
# SILENT"), and of the bits it changes, -Os against -O2, only two differ -- EV_FEATURE_CODE and EV_FEATURE_DATA, which
# no header reads (ev.c does): what makes the fallback harmless is held by those two names above, not assumed. Followed,
# the derivation tainted EV_FEATURES whole, and refused 68 lines of qb's src that the two bits do not reach (ev.h 43,
# ev++.h 24, io/async/listener.h 1)
GOVERNS_ONLY = ("__OPTIMIZE_SIZE__",)

HEADER_SUFFIXES = (".h", ".hh", ".hpp", ".hxx", ".tpp", ".ipp", ".inl")

# Directories that are not qb's own public surface.
EXCLUDED_PARTS = ("/vendor/", "/modules/", "/build/", "/tests/", "/third_party/")

COND_OPEN = re.compile(r"^\s*#\s*(if|ifdef|ifndef)\b(.*)$")
COND_ELIF = re.compile(r"^\s*#\s*(elif|elifdef|elifndef|else)\b(.*)$")
COND_CLOSE = re.compile(r"^\s*#\s*endif\b")
DIRECTIVE = re.compile(r"^\s*#")
DEFINE = re.compile(r"^\s*#\s*define\s+([A-Za-z_]\w*)(.*)$")
INCLUDE = re.compile(r"^\s*#\s*(?:include(?:_next)?|import)\b")  # `#include_next`, `#import` too (review 1284-20-E, d1)

ALLOW = re.compile(r"//\s*abi-lint:\s*allow\b(?P<reason>.*)$")
# a reason holds a word: `*/` -- what a marker written inside a block comment keeps -- is none (review 1284-20-G, m2)
A_REASON = re.compile(r"[A-Za-z0-9]")
# A line of a declaration holds its declarator when a name stands on it OUTSIDE every group -- the groups the lines
# before it opened included --, and outside what only precedes a declarator: an access specifier, an attribute, a word
# in capitals and a macro's call (review 1284-20-G, m2: `private:` / `int debug_x = 0;` was printed on the specifier's
# line). One token at a time: a name, a bracket, `::`, `:`, or any other character.
DECLARATOR_TOKEN = re.compile(r"[A-Za-z_]\w*|::|[()\[\]:]|\S")
UNFOLLOWED = re.compile(r"//\s*abi-lint:\s*unfollowed\b(?P<reason>.*)$")

# An alignment, wherever it stands in its list: `[[nodiscard, gnu::aligned(8)]]`, `__attribute__((unused,
# aligned(8)))`, `__declspec(noinline align(8))` -- the first version anchored each as the FIRST of its list.
ALIGNMENT = (
    r"alignas\s*\(|#\s*pragma\s+(?:pack|(?:options\s+)?align)\b"
    r"|__declspec\s*\((?:[^()]|\([^()]*\))*?\balign\s*\("
    r"|__attribute__\s*\(\s*\((?:[^()]|\([^()]*\))*?\b_*(?:aligned|packed)_*\b"
    r"|\[\[[^\[\]]*?\b(?:gnu|clang)\s*::\s*(?:aligned|packed)\b"
    r"|\[\[\s*using\s+(?:gnu|clang)\s*:[^\[\]]*?\b(?:aligned|packed)\b"
)
ALIGNMENT_RE = re.compile(ALIGNMENT)
PROJECT_ALIGNMENT = re.compile(ALIGNMENT + r"|\bQB_\w*ALIGN\w*\b")  # and the project's own alignment macros, by name
# `#pragma pack` in its operator spellings -- `_Pragma("pack(push, 1)")`, MSVC's `__pragma(pack(push, 1))`, a macro's
# call whose argument begins with `pack(` (qb's own `DO_PRAGMA(pack(push, 1))`, build_macros.h) -- and `ms_struct`, the
# bit-field layout of GCC and Clang, in any spelling (review 1284-20-B, m6) -- in a call as the pragma is written,
# `ms_struct on`, no parenthesis behind the word (`__pragma(ms_struct on)`, `DO_PRAGMA(ms_struct on)`: round A4, the
# sixth pass) --, and Apple clang's `options align=` and `align=` (`#pragma options align=packed`: a record of 5 bytes
# in one build mode, 8 in the other -- review 1284-20-E, m5). PACK_PRAGMA is read on the blanked line; PRAGMA_STRING,
# `_Pragma`'s string -- a raw one too --, on the line as written, outside comments.
# (a call's argument begins with `pack(`, with `ms_struct` and its state -- a call of the WORD `ms_struct` is none: review
# 1284-20-E, d2 --, or with `options align` / `align=` and a setting of Apple clang's: `set(align = 4)` is none)
PACK_WORDS = (r"(?:pack\s*\(|ms_struct\s+(?:on|off|reset)\b|options\s+align\b"
              r"|align\s*=\s*(?:native|natural|power|packed|mac68k|reset)\b)")
PACK_PRAGMA = re.compile(r"\b[A-Za-z_]\w*\s*\(\s*%s|#\s*pragma\s+ms_struct\b" % PACK_WORDS)  # `#pragma pack`, `options align`: ALIGNMENT
PRAGMA_STRING = re.compile(
    r'\b_Pragma\s*\(\s*(?:u8|u|U|L)?(?:R"[^"(\s]{0,16}\(|")\s*(?:pack|ms_struct|options\s+align|align)\b')
# A macro's replacement that is one of those pragmas (`pack_pragma()`): `_Pragma`'s string and MSVC's `__pragma(...)`,
# the operators no call of the program spells, wherever they stand in it; a macro's call whose argument begins so
# (`DO_PRAGMA(pack(push, 1))`), where it BEGINS the replacement alone -- `send(pack(x))` begins as `DO_PRAGMA(pack(push,
# 1))` does (the head's listed refusal), `"call run(pack(x)) first"` is no call, and `f(); g(pack(x))` none (review
# 1284-20-E, d2)
PACK_BEGIN = re.compile(r"\s*(?:#\s*pragma\s+(?:pack|ms_struct|options\s+align|align)\b|[A-Za-z_]\w*\s*\(\s*%s)" % PACK_WORDS)
MSVC_PRAGMA = re.compile(r"\b__pragma\s*\(\s*%s" % PACK_WORDS)

RULE_ALIGNMENT = "alignment directive selected by a build-mode macro"
RULE_ALIAS = "type alias selected by a build-mode macro"
RULE_TYPE = "type DEFINITION inside a build-mode conditional"
RULE_MEMBER = "data member declared inside a build-mode conditional"
RULE_VIRTUAL = "virtual function declared inside a build-mode conditional"
RULE_BASE = "base class selected by a build-mode macro"
RULE_ENUM_BASE = "underlying type of an enumeration selected by a build-mode macro"
RULE_ENUMERATOR = ("enumerator inside a build-mode conditional: the values of the enumerators behind it, and the size of "
                   "an enumeration of no fixed type, differ by build mode")
RULE_DEBUG = "qb::debug selects a template argument, an array bound or an alignment"
RULE_EXPANDS = "macro defined under a build-mode conditional expands at class scope"
RULE_EXPANDS_ALIAS = "macro defined under a build-mode conditional expands in a type alias"
RULE_EXPANDS_TYPE = "macro defined under a build-mode conditional expands to a type definition"
RULE_INCLUDE = "#include at class scope inside a build-mode conditional"
RULE_UNFOLLOWED = "braces not followed: the structural rules cannot read this header"
RULE_FOLLOWED = "`abi-lint: unfollowed` on a header whose braces are followed"
RULE_NO_REASON = "`abi-lint: allow` without a reason"
RULE_UNFOLLOWED_NO_REASON = "`abi-lint: unfollowed` without a reason"

# An alias, wherever it stands in a line, in a declaration written over several lines or in a macro's replacement:
# behind `template <...>`, an attribute (`[[maybe_unused]] typedef T x;`) or a macro that takes no `;` -- the first
# versions anchored it at the first token. `using X;` and `using namespace N;` are none: no `=`.
USING = re.compile(r"\busing\s+[A-Za-z_]\w*\b")
TYPEDEF = re.compile(r"\btypedef\b")


def is_alias(text: str) -> bool:
    """Whether `text` holds a type alias: `typedef`, or `using` NAME, then what holds no `;`, `{` or `=` at its top
    level, then an `=` at its top level (no `==`): `using X = T;`, and with a macro, a GNU attribute or `[[...]]`
    between the name and the `=` -- `using id QB_DEPRECATED("x") = T;`, `using id __attribute__((deprecated)) = T;`,
    `using id [[deprecated]] = T;` (review 1284-20-B, M1: only `[[...]]` was read there). Each `using` is read up to
    the next one at most: a line of n of them is read in one pass."""
    if TYPEDEF.search(text):
        return True
    starts = [m.end() for m in USING.finditer(text)] + [len(text)]
    for k in range(len(starts) - 1):
        depth = 0
        for i in range(starts[k], starts[k + 1]):
            c = text[i]
            if c in "([":
                depth += 1
            elif c in ")]":
                depth -= 1
                if depth < 0:
                    break
            elif c in ";{":
                break
            elif c == "=" and depth == 0:
                # no `==`, `<=`, `!=`; and `using Base::operator=;`, `using Base::operator+=;` declare no alias: the
                # KEYWORD `operator` ends the text before the `=` or its compound operator -- the identifier read
                # backwards, whole: `using id_operator = T;` is an alias (review 1284-20-C, M1)
                j = i
                while j > 0 and text[j - 1].isspace():
                    j -= 1
                if j > 0 and text[j - 1] in "+-*/%^&|":
                    j -= 1
                    while j > 0 and text[j - 1].isspace():
                        j -= 1
                k = j
                while k > 0 and (text[k - 1].isalnum() or text[k - 1] == "_"):
                    k -= 1
                if text[i + 1:i + 2] != "=" and text[i - 1] not in "=!<>" and text[k:j] != "operator":
                    return True
                break
    return False
TYPE_RE = re.compile(r"^\s*(?:template\s*<[^>]*>\s*)?(?:struct|class|union|enum)\b(?![^{;]*;\s*$)")
# The first version's rule 4, kept for what is not at class scope: `Qualified::Type  name;` /
# `Type *name;` — no '(', no '=', not a statement keyword.
SHAPE_RE = re.compile(
    r"^\s*(?!return\b|delete\b|throw\b|break\b|continue\b|goto\b|case\b|using\b|friend\b)"
    r"(?:(?:const|volatile|mutable|static|inline|constexpr|unsigned|signed)\s+)*"
    r"[A-Za-z_][\w:]*(?:\s*<[^;()]*>)?(?:\s*[*&]+)?\s+"
    r"[A-Za-z_]\w*\s*(?:\[[^\];]*\])?\s*;\s*$"
)

IDENT = re.compile(r"[A-Za-z_]\w*")
# The words of a text that a name of a macro may be: what `\bNAME\b` matches, looked for in a set (`names_in()`)
WORD = re.compile(r"\b[A-Za-z_]\w*")


def names_in(names: frozenset[str] | set[str], text: str) -> bool:
    """Whether `text` names one of `names` as a word -- what a regular expression alternating every name answered, in
    a time that grows with the text alone (review 1284-20-E, m3)."""
    return bool(names) and not names.isdisjoint(WORD.findall(text))
OPERATOR = re.compile(
    r"\boperator\s*(?:\(\s*\)|\[\s*\]|<=>|<<=|>>=|<<|>>|->\*|->|<=|>=|==|!=|&&|\|\||\+\+|--"
    r"|[-+*/%^&|~!=<>,]=?|new\b(?:\s*\[\s*\])?|delete\b(?:\s*\[\s*\])?|co_await\b|\"\s*\"\s*\w+)"
)
ACCESS = re.compile(r"^\s*(?:(?:public|private|protected)\s*:(?!:)\s*)+")
NOT_A_MEMBER = ("using", "typedef", "friend", "static_assert", "template", "namespace", "concept", "requires")
# What may stand before a parenthesis without making a function of the declaration.
OPERAND_OF = ("alignas", "_Alignas", "__attribute__", "__attribute", "__declspec", "_declspec", "decltype", "__typeof__",
              "typeof", "noexcept", "throw", "requires", "sizeof", "alignof", "_Alignof", "__alignof__", "asm", "__asm",
              "__asm__")
NO_CALL = r"\b(?:%s)\s*\(\)" % "|".join(OPERAND_OF)
# What names a TYPE with an operand in parentheses: `decltype(x) (__cdecl *hook)(int);` declares behind a type.
TYPE_OF = ("decltype", "__typeof__", "typeof")
# A keyword whose parenthesis is neither an operand nor a declarator: `explicit(true)`, the handler of a
# function-try-block (`catch (...)`, read as a declaration of its own behind the function's body).
KEYWORD_GROUP = ("explicit", "catch")
# The words of `NO_NAME` a constructor's declaration may begin with: behind any other -- `const Event (`, `struct
# Event (`, `mutable Event (` -- the class's name is a TYPE, and what follows it a declarator.
BEFORE_A_CONSTRUCTOR = frozenset(("explicit", "constexpr", "consteval", "inline", "friend"))
# What follows a function's parameter list and no declarator of a data member (`follows()`).
# The markers flatten() writes into a declaration, each ended by a letter no declaration it reads can hold (flatten()
# writes `_` for that letter first): no identifier of the source spells one. An operator's name is the keyword
# `operator` alone, which no identifier is either. (`operator_`, `ARROW`, `decltype_` and `declarator_` were words of
# the source too: `int operator_count;` was a function, review 1284-20-A, m1.)
MARK = "\u01c2"
ARROW = "arrow" + MARK                  # `->`
DECLTYPE = "decltype" + MARK            # `decltype(...)`, `typeof(...)`: a type
DECLARATOR = "declarator" + MARK        # `(*fn)(int)`, `(*table)[4]`: a declarator and its suffixes
RETURNS = "returns_declarator" + MARK   # `(*get())`: a function that returns a declarator
FUNCTION_ONLY = frozenset(("const", "volatile", "noexcept", "override", "final", ARROW, "requires", "try", "throw"))
MACRO_CALL = re.compile(r"\b([A-Z][A-Z0-9_]{2,})\s*\(\)")
CAPITALS = re.compile(r"^[A-Z][A-Z0-9_]{2,}$")
PROJECT_PREFIXES = ("QB_", "QBM_", "QEV_")  # a name in capitals that begins so is a macro of the project's, never a function
# What a declaration's type is made of when it is no name of the program's: the fundamental types' words, and the
# words that are neither a type nor a declarator's name.
TYPE_WORDS = frozenset("void bool char wchar_t char8_t char16_t char32_t short int long signed unsigned float double auto".split())
NO_NAME = frozenset(("static inline constexpr consteval constinit virtual explicit friend mutable extern thread_local const volatile "
                     "typename register struct class union enum template").split())
# A name with what qualifies it -- `ns::T<>`, `::ns::T`, `T::template rebind<>` --, joined across NO white space before
# a `::`: `QB_ATTR ::ns::Foo` is a macro and a type, two tokens (read as one, it was a macro's call: review
# 1284-20-A, m5 f).
QUALIFIED = re.compile(r"(?:::\s*)?[A-Za-z_]\w*(?:\s*<>)?(?:::\s*(?:template\s+)?[A-Za-z_]\w*(?:\s*<>)?)*")
# What stands between an initializer's closing brace and the next declarator's: `, NAME` (group_kind())
INIT_NEXT = re.compile(r"\s*,\s*[A-Za-z_]\w*\s*")
# A name and its parenthesis, behind a declarator's own name written without its parentheses (flatten(), m2)
FOLLOWER = re.compile(r"\s*([A-Za-z_]\w*)\s*\(")
# The inside of a group that is ONE name and a bound or an attribute (`x[4]`, `x [[maybe_unused]]`): behind keywords, an
# attribute or a macro and one type name (stands(): "behind") a declarator, never a parameter list -- `const Foo
# (x[4]);` (review 1284-20-B, m1). A type's word and a bound -- `(int[4])` -- begins a parameter for sure: no
# declarator.
ONE_NAME_BOUND = re.compile(r"\s*(?!(?:%s)\b)[A-Za-z_]\w*\s*\[" % "|".join(sorted(TYPE_WORDS | NO_NAME)))
# A call the project's prefix marks as a macro's, in any case (`QB_handle_t (x)`): never a function's own name.
PREFIXED_CALL = re.compile(r"\b(?:%s)\w*\s*\(\)" % "|".join(PROJECT_PREFIXES))
# What may follow the parameter list of a FUNCTION's declarator, in a flattened declaration: its qualifiers -- an
# attribute is `[[]]` there, an array's bound `[]` --, then the declaration's end, a body, `= 0` / `= default` / `=
# delete`, a trailing return type, a requires-clause or a function-try-block (`&&?(?!&)`: a run of `&` is read one way,
# not as every split into `&` and `&&` -- review 1284-20-B, m4). Anything else behind a name in capitals
# and its parenthesis -- a declarator's name, a bound, a bit-field's width, a comma -- makes that name a macro's.
ENDS_A_FUNCTION = re.compile(
    r"\s*(?:(?:const\b|volatile\b|noexcept\b|override\b|final\b|&&?(?!&)|\[\[\]\]|throw\s*\(\))\s*)*(?:$|;|\{\}|=|%s\b|requires\b|try\b)" % ARROW)
# The pointer and reference operators a declarator begins with, and their qualifiers -- behind the class's name, for a
# pointer to member (`member_of()`).
POINTERS = re.compile(r"[*&^]\s*(?:(?:[*&^]|const\b|volatile\b)\s*)*")
DECLARED_NAME = re.compile(r"[A-Za-z_]\w*(?:\s*::\s*~?[A-Za-z_]\w*)*\s*")
# In a declaration whose earlier groups are collapsed: a call -- a macro's, `alignas`'s -- with its group, read (`()`)
# or unresolved (`(?)`); and the call that IS a type.
CALLED = re.compile(r"\b(?!(?:%s)\b)[A-Za-z_]\w*\s*\(\??\)" % "|".join(sorted(TYPE_WORDS | NO_NAME)))
TYPE_CALLED = re.compile(r"\b(?:%s)\s*\(\)" % "|".join(TYPE_OF))
# What stands before the pointer operator or the declared name of a parenthesised declarator and is NO type's name: a
# calling convention, an attribute's keyword. A group that one of them leads is a declarator wherever it stands
# (`Event (__cdecl *next);` is no constructor: no parameter's type begins so).
NO_TYPE = frozenset(("__cdecl __stdcall __fastcall __thiscall __vectorcall __clrcall __regcall __pascal _cdecl _stdcall "
                     "_fastcall _thiscall _vectorcall __attribute__ __attribute __declspec _declspec").split())
# What begins an EXPRESSION and no parameter: an operand's keyword, a literal's word.
NO_PARAMETER = frozenset(("sizeof alignof _Alignof __alignof__ noexcept requires throw new delete this true false nullptr "
                          "static_cast const_cast reinterpret_cast dynamic_cast typeid co_await").split())
# How deep the groups of one parenthesised declarator are read (`declares_a_function()`): past it the declarator
# declares no function -- the safe side --, and nothing recurses.
NESTING_READ = 64
# A colon that is no half of `::`: a constructor's initializer list begins at one, and so does a bit-field's width.
LONE_COLON = re.compile(r"(?<!:):(?!:)")
# How many parenthesised groups of ONE declaration are read against what stands before them: past it a group is
# unresolved -- the safe side --, and is not read so.
GROUPS_READ = 64


NOT_A_NEWLINE = re.compile(r"[^\n]")
BLANKS = re.compile(r"[ \t]+")
COMMENT_OR_LITERAL = re.compile(r"[/\"']")


def spaces(text: str) -> str:
    """`text` with everything but its newlines made a space."""
    return NOT_A_NEWLINE.sub(" ", text)


def blank(text: str, open_lines: set[int] | None = None, comments: list[tuple[int, int]] | None = None) -> str:
    """The header with comments and the contents of literals blanked, every line kept. `open_lines`, when given,
    receives the lines (from 0) that END inside a block comment: the next line continues what that one began --
    a directive too, which the comment does not end (translation phase 3 makes the comment one space before phase 4
    reads a directive: `#if defined(X) /* ...` / `... */ && !defined(NDEBUG)` is ONE conditional). `comments`, when
    given, receives where each comment is in `text`: (start, end), in order."""
    out: list[str] = []
    i, n = 0, len(text)
    line = counted = 0  # the line of `counted`, kept for the block comments alone
    while i < n:
        c = text[i]
        nxt = text[i + 1] if i + 1 < n else ""
        if c == "/" and nxt == "/":
            j = text.find("\n", i)
            j = n if j < 0 else j
            # a comment continued by a backslash -- blanks between it and the line feed too, as GCC and Clang splice
            # them (with a warning: review 1284-20-G, d1)
            while j < n and text[i:j].rstrip(" \t").endswith("\\"):
                k = text.find("\n", j + 1)
                j = n if k < 0 else k
            if comments is not None:
                comments.append((i, j))
            out.append(spaces(text[i:j]))
            i = j
        elif c == "/" and nxt == "*":
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            if open_lines is not None:
                line += text.count("\n", counted, i)
                counted = i
                open_lines.update(range(line, line + text.count("\n", i, j)))
            if comments is not None:
                comments.append((i, j))
            out.append(spaces(text[i:j]))
            i = j
        elif c == '"':
            raw = re.compile(r'"([^()\\\s]{0,16})\(').match(text, i) if re.search(r"(?:^|[^\w])(?:u8|u|U|L)?R$", text[max(0, i - 4):i]) else None
            if raw:
                end = text.find(")" + raw.group(1) + '"', raw.end())
                end = n if end < 0 else end + len(raw.group(1)) + 2
                out.append('"' + spaces(text[i + 1:end - 1]) + '"')
                i = end
                continue
            j = i + 1
            while j < n and text[j] not in '"\n':
                j += 2 if text[j] == "\\" else 1
            j = min(j, n)
            closed = j < n and text[j] == '"'
            out.append('"' + spaces(text[i + 1:j]) + ('"' if closed else ""))
            i = j + 1 if closed else j
        elif c == "'":
            k = i
            while k > 0 and (text[k - 1].isalnum() or text[k - 1] in "_'."):
                k -= 1
            if k < i and text[k].isdigit():  # a digit separator: 1'000
                out.append(" ")
                i += 1
                continue
            j = i + 1
            while j < n and text[j] not in "'\n":
                j += 2 if text[j] == "\\" else 1
            j = min(j, n)
            closed = j < n and text[j] == "'"
            out.append("'" + spaces(text[i + 1:j]) + ("'" if closed else ""))
            i = j + 1 if closed else j
        else:
            # ordinary characters, up to the next that may begin a comment or a literal, as one piece (one a time: the
            # battery's time, review 1284-20-F, d5)
            m = COMMENT_OR_LITERAL.search(text, i + 1)
            j = m.start() if m else n
            out.append(text[i:j])
            i = j
    return "".join(out)


def closing(text: str, i: int) -> int:
    """The index BEHIND the bracket that closes the one at `text[i]` -- `(`, `[` or `{` --, or -1 when none does."""
    depth = 0
    for j in range(i, len(text)):
        if text[j] in "([{":
            depth += 1
        elif text[j] in ")]}":
            depth -= 1
            if depth == 0:
                return j + 1
    return -1


def one_name_bound(inner: str) -> bool:
    """Whether a group's inside begins as ONE name -- no type's word -- and a bound or an attribute, and holds no comma
    and no `=` at its top level: `x[4]`, `x[2][3]`, `x [[maybe_unused]]` behind a type and the words before it are a
    declarator (review 1284-20-B, m1). A declarator in parentheses never holds a comma or a default argument at its top
    level, a parameter list does: `Peer[4], int n`, `Peer[4] = nullptr` (review 1284-20-C, m2)."""
    if not ONE_NAME_BOUND.match(inner):
        return False
    depth = 0
    for c in inner:
        if c in "([{":
            depth += 1
        elif c in ")]}":
            depth -= 1
        elif c in ",=" and depth == 0:
            return False
    return True


def wrapped(inner: str) -> bool:
    """Whether the inside of a parenthesised group is WHOLLY another group -- `(x)` of `((x))`: no parameter list
    begins with a parenthesis, so such a group is none where one stands (`Foo DEP_ATTR ((x));` declares x behind a
    macro), and is read as the group it holds where a declarator does (`int ((max))(int);`, `const Foo ((*p));`)."""
    return inner.startswith("(") and closing(inner, 0) == len(inner)


def angles(text: str, i: int) -> int:
    """The index BEHIND the `>` that closes the template arguments opened at `text[i]`, a `<`, or -1 when the text
    ends first: the brackets are COUNTED, to any depth (the pattern this replaces stopped at three: review 18, m2), a
    parenthesis, a bracket or a brace is skipped whole -- `T<(a > b)>`, `T<decltype(f())>`, `T<void(int)>` --, and
    `<<`, `<=`, `>=` are operators, no brackets (`T<1 << 4>`). A `<` opens template arguments only behind a NAME or
    a closing `>`: behind a group or a number it is the operator (`bool Small = sizeof(T) < 8`: review 1284-20-A, m8
    a)."""
    depth, n = 1, len(text)
    i += 1
    behind = "name"  # what stands before the character read: a name, a `>`, or anything else
    while i < n:
        ch = text[i]
        if ch in "([{":
            i = closing(text, i)
            if i < 0:
                return -1
            behind = ""
            continue
        if ch in ")]}":
            return -1
        if text.startswith(("<=>", "<<=", ">>="), i):
            i, behind = i + 3, ""
            continue
        if text.startswith(("<<", "<=", ">="), i):
            i, behind = i + 2, ""
            continue
        if ch == "<":
            if behind:
                depth += 1
            behind = ""
        elif ch == ">":
            depth -= 1
            if depth == 0:
                return i + 1
            behind = ">"
        elif ch.isalpha() or ch == "_":
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] == "_"):
                j += 1
            i, behind = j, "name"
            continue
        elif ch.isdigit():
            j = i + 1
            while j < n and (text[j].isalnum() or text[j] in "_.'"):
                j += 1
            i, behind = j, ""
            continue
        elif not ch.isspace():
            behind = ""
        i += 1
    return -1


def blanks(text: str, i: int) -> int:
    """The index of the first character of `text` from `i` on that is no white space."""
    while i < len(text) and text[i].isspace():
        i += 1
    return i


def member_of(text: str, i: int = 0) -> int:
    """Where the `*` of a pointer to member's operator stands when the operator's CLASS is named from `text[i]` on:
    names joined by `::`, each with its template arguments (`angles()`), `template` before a name behind a `::`, a
    leading `::`, a `decltype(...)` for the first -- `Event::*`, `A::B::*`, `::Event::*`, `T<int, long>::*`,
    `A<B<C<D<int>>>>::*`, `T::template rebind<int>::*`, `decltype(x)::*`. -1 when no such operator begins there; -2
    when template arguments opened there never close: what follows cannot be read. A type's WORD begins no class's
    name: `int ::Event::*field` is a parameter of type `int`, where the pattern this replaces read the class
    `int::Event` and a data member (review 18, d1)."""
    n = len(text)
    j = blanks(text, i)
    if text.startswith("::", j):
        j = blanks(text, j + 2)
    first = True
    while True:
        name = IDENT.match(text, j)
        if name and name.group() == "template" and not first:
            name = IDENT.match(text, blanks(text, name.end()))
        if not name:
            return -1
        if first and name.group() in TYPE_OF:
            j = blanks(text, name.end())
            if j >= n or text[j] != "(":
                return -1
            j = closing(text, j)
            if j < 0:
                return -1
        elif name.group() in TYPE_WORDS or name.group() in NO_NAME:
            return -1
        else:
            j = blanks(text, name.end())
            if j < n and text[j] == "<":
                j = angles(text, j)
                if j < 0:
                    return -2
        j = blanks(text, j)
        if not text.startswith("::", j):
            return -1
        j = blanks(text, j + 2)
        first = False
        if j < n and text[j] == "*":
            return j


def pointer_ops(text: str, i: int = 0) -> int:
    """The index BEHIND the pointer operators a declarator begins with at `text[i]` -- `*`, `&`, `^`, or a pointer to
    member's `Class::*` (`member_of()`), then more of them and their qualifiers --, or -1 when none begins there."""
    j, end = blanks(text, i), -1
    while True:  # `*`, `Event::*`, `A::*B::*`: every operator, a class's name before each `::*`
        star = member_of(text, j)
        ops = POINTERS.match(text, star if star >= 0 else j)
        if not ops:
            return end
        j = end = ops.end()


def declares_a_function(inner: str) -> bool:
    """Whether the inside of a parenthesised declarator -- `*get()` of `void (*get())(int);` -- declares a FUNCTION:
    a parenthesis stands DIRECTLY behind the DECLARED name, which may itself lie in a group of its own (`*(*get())(int)`:
    a function that returns a pointer to a function that returns one). A parenthesis anywhere else declares none:
    in an array's bound -- `*hooks[sizeof(void *)]`, `*hooks[std::size(names)]`, `*hooks[COUNT_OF(x)]` are arrays of
    pointers, data members (the round-16 reading took any `name(` in the group for a parameter list) --, behind a
    group that holds a pointer (`*(*fn)(int)`: a pointer to function), or behind a name that is NOT the declared one:
    an attribute or a macro's call between the pointer operator and the name -- `*__attribute__((unused)) fn`,
    `*DEP_ATTR(8) p`, `__attribute__((cdecl)) *fn` one group down -- is followed by the name it qualifies (the first
    name behind the operator was taken for the declared one: review 1284-20-A, m5 c). And the parenthesis behind the
    declared name is a parameter list where its inside may be one (`read_group()`: "list", "led", "name") -- `*get()`,
    `*get(int which)`, `*get(Foo *p)`, `Other::*pick() const` --, and behind a name in capitals or a calling
    convention only where it is one FOR SURE ("list"): `*DEP_NONNULL (x)` is a macro and a name in parentheses.
    The groups are read in a
    loop, `NESTING_READ` deep at most: past it the declarator declares no function, and nothing recurses (1 100
    nested groups ended in a RecursionError: m6)."""
    # walked by INDEX: slicing at each name read a group of n names in n * n steps (review 1284-20-B, m4)
    text, i = inner, 0
    for _ in range(NESTING_READ):
        while True:
            ops = pointer_ops(text, i)
            i = ops if ops >= 0 else blanks(text, i)
            if text.startswith("(", i):
                break
            name = DECLARED_NAME.match(text, i)
            if not name:
                return False
            r = name.end()
            if not text.startswith("(", r):
                if r >= len(text) or text[r] == "[":
                    return False  # the declared name, and no parenthesis behind it
                i = r  # a name another one follows, or an operator: a calling convention, a macro
                continue
            end = closing(text, r)
            if end < 0:
                return False
            t = blanks(text, end)
            group = text[r + 1:end - 1].strip()
            kind = read_group(group)[0]
            macro = CAPITALS.match(name.group().strip()) or name.group().strip() in NO_TYPE
            if wrapped(group) or kind not in (("list",) if macro else ("list", "led", "name")):
                # arguments that read as no parameter list -- `DEP_ATTR(8)`, `__attribute__((unused))`, `dep_attr(8)`,
                # a group whole: `get((x))` --, or, behind a name in capitals or a calling convention, as none for
                # sure -- `DEP_NONNULL (x)`, a name in parentheses behind a macro --: the declared name follows, or
                # nothing
                i = t
                continue
            while True:  # what a function's own parameter list is followed by, inside its group: `pick() const`
                word = IDENT.match(text, t)
                if word and word.group() in FUNCTION_ONLY:
                    t = blanks(text, word.end())
                elif text.startswith("&", t):
                    while text.startswith("&", t):
                        t += 1
                    t = blanks(text, t)
                elif text.startswith("[[", t):
                    close = closing(text, t)
                    t = blanks(text, close) if close > 0 else len(text)
                else:
                    break
            return t >= len(text) or text[t] in "(["  # the declared name, its parameter list directly behind it
        end = closing(text, i)
        if end < 0:
            return False
        inner, behind = text[i + 1:end - 1].strip(), text[end:].lstrip()
        # a name in parentheses is the name -- in two pairs too, as at a declaration's top (`int ((max))(int);`):
        # `*(get)(int which)` and `*((get))(int which)` declare the function `*get(int which)` does
        name = inner
        for _ in range(NESTING_READ):
            if not wrapped(name):
                break
            name = name[1:-1].strip()
        text, i = (name + behind if DECLARED_NAME.fullmatch(name) and behind.startswith("(") else inner), 0
    return False


def read_group(inner: str) -> tuple[str, str, bool]:
    """What the inside of a parenthesised group is, read from its beginning -- (kind, text, certain):

      "pointer"  it begins with a pointer operator (`*fn`, `&ref`, `Event::*pm`): a declarator;
      "led"      NAMES ALONE stand before its pointer operator -- a calling convention, a macro, an attribute with the
                 parenthesis of its own -- and a declared name or a group stands behind that operator, with no comma
                 and no default argument after it: `__cdecl *hook`, `WINAPI *hooks[4]`, `__attribute__((cdecl))
                 *hook`, `__cdecl Event::*pm` -- and `Other *p`, `Other Event::*f`, which a parameter list is written
                 as too: what stands AROUND the group tells the two apart (`flatten()`). `text`: the group from its
                 operator on;
      "name"     names alone, the last one plain: a declarator's own name in parentheses (`x`, `__cdecl x`) -- and
                 `Tag`, `value_type v`, a parameter list's too. `text`: the names;
      "list"     it READS as a parameter list: it is empty, or begins with a type's word, a qualified name or a
                 template-id, `...` or an attribute (`int *p`, `const Event &e`, `int Event::*field`, `std::string
                 *s`, `decltype(x) *p`, `T<int> v`, `[[maybe_unused]] int n`), or with names that a comma, a default
                 argument, a bound or `...` follows (`Tag, int`, `Foo x = 1`, `Foo a[4]`, `Args... args`), or with
                 a name and a parenthesised declarator (`Foo (*cb)(int)`, `Foo (&a)[4]`), or it names nothing behind
                 its operator (`Event *`), or holds a comma or a default argument behind it;
      "unread"   anything else, and nothing of it can be told: template arguments that open in it and never close,
                 a group (`(*p)`: no parameter list begins with a parenthesis), a number, a literal, an operator, a
                 brace, an operand's keyword (`sizeof`, `nullptr`), a name with its arguments and nothing behind
                 (`DEP_ATTR(8)`). Rounds 18 to 20 called both "other" and took it for a parameter list's wherever
                 one may stand: `const Foo ((*p));` and `Event ((*next));` were functions (review 1284-20-A, m5 b).

    `certain`: one of the leading names is no type's (`NO_TYPE`) -- a declarator, wherever the group stands."""
    # `((max))`, `((*p))`: a group that is wholly another one is read as that one -- as a declarator; where a parameter
    # list stands, such a group is none (`wrapped()`: no parameter list begins with a parenthesis)
    for _ in range(NESTING_READ):
        if not (inner.startswith("(") and closing(inner, 0) == len(inner)):
            break
        inner = inner[1:-1].strip()
    i, n, names, plain, certain = 0, len(inner), [], False, False
    while True:
        i = blanks(inner, i)
        if i >= n or inner[i] in "*&^":
            break
        star = member_of(inner, i)
        if star == -2:
            return "unread", "", False
        if star >= 0:
            break  # `Event::*`, `T<int, long>::*`: a pointer to member's operator, behind its leading names or none
        name = IDENT.match(inner, i)
        if not name:
            # no name there: `...`, an attribute and a leading `::` begin a parameter; behind names, so do a comma,
            # a default argument and a bound. Anything else begins none
            if inner.startswith(("...", "[[", "::"), i) or (names and inner[i] in ",=["):
                return "list", "", False
            return "unread", "", False
        if name.group() in TYPE_WORDS or name.group() in NO_NAME or name.group() in TYPE_OF:
            return "list", "", False
        if name.group() in NO_PARAMETER or name.group() == ARROW:
            return "unread", "", False
        k = blanks(inner, name.end())
        if inner.startswith("::", k):
            return "list", "", False  # a qualified name that is no class of a `::*`: a type
        if inner.startswith("<", k):  # a template-id -- where its arguments close: `a < b` is an expression
            return ("list" if angles(inner, k) >= 0 else "unread"), "", False
        names.append(name.group())
        plain, certain = True, certain or name.group() in NO_TYPE
        i = name.end()
        if k < n and inner[k] == "(" and pointer_ops(inner, k + 1) >= 0:
            # a name before a parenthesised declarator -- `Foo (*cb)(int)`, `Foo (&a)[4]`, `Foo (Bar::*pm)(int)` -- is a
            # parameter's type: no macro's arguments begin with a pointer operator (`Event(Event (*copy)(Event const
            # &));` was refused: the pilot's probe)
            return "list", "", False
        if k < n and inner[k] == "(":  # the parenthesis a leading name takes: `__attribute__((cdecl))`, `DEP_ATTR(8)`
            i, plain = closing(inner, k), False
            if i < 0:
                return "unread", "", False
    if i >= n:
        if plain:
            return "name", " ".join(names), certain
        return ("unread" if names else "list"), "", False  # a name with its arguments alone; or nothing at all
    if not names:
        return "pointer", inner, False
    part = inner[i:]
    ops = pointer_ops(part)
    if ops < 0:
        return "unread", "", False
    behind = part[ops:]
    if not re.match(r"[A-Za-z_(]", behind):
        # names, an operator and no declared name: a parameter's where the list goes on or ends (`Other *`, `Other
        # *, int`, `Other * = nullptr`); an expression's where a number or an operator follows (`a * 2`)
        return ("list" if re.match(r"(?:$|[,=\[]|\.\.\.)", behind) else "unread"), "", False
    depth = 0
    # behind EVERY operator (`pointer_ops()`): a comma of `*Tpl<int, long>::*x` is behind none -- and the template
    # arguments taken out: a macro's call between two operators stops the scan of the operators, and the comma of
    # `*DEP_ATTR(8) Tpl<int, long>::*x` stood behind it (review 1284-20-A, d3, another way)
    for ch in without_template_arguments(behind)[0]:
        depth += (ch in "([{") - (ch in ")]}")
        if depth == 0 and ch in ",=":
            return "list", "", False
    return "led", part, certain


def without_template_arguments(text: str) -> tuple[str, bool]:
    """`text` less every pair of template brackets and what stands between them, to any depth and in one pass --
    `std::vector<std::vector<int>>` gives `std::vector`: the reduction this replaces left `<>` behind, which its next
    pass could not cross (review 18, m2) --, and whether a `<` is left that nothing closes: what follows it stands
    INSIDE template arguments. `<<`, `<=` and `>=` are operators."""
    out: list[str] = []
    opened: list[int] = []
    i, n = 0, len(text)
    while i < n:
        if text.startswith(("<<", "<=", ">="), i):
            width = 3 if text.startswith(("<=>", "<<=", ">>="), i) else 2
            out.append(text[i:i + width])
            i += width
            continue
        if text[i] == "<":
            opened.append(len(out))
            out.append("<")
        elif text[i] == ">" and opened:
            del out[opened.pop():]
        else:
            out.append(text[i])
        i += 1
    return "".join(out), bool(opened)


def stands(before: str, own: str, macros: frozenset[str]) -> tuple[str, bool, str]:
    """Where a parenthesised group of a declaration AT CLASS SCOPE stands, from what is written before it (`before`:
    the declaration up to the group, its earlier groups collapsed) -- (where, constructor, the name it stands behind):

      "parameters"  where a function's PARAMETER LIST stands: directly behind a declared name that stands behind a
                    type -- `void visit (`, `unsigned long RESET (`, `Result *make (`, `DEP_NODISCARD Result visit (`
                    --, behind the class's own name with no type before it (its constructor's: `constructor` is
                    True), behind `~name`, or in an operator's or a conversion function's declaration;
      "behind"      behind a name before which no type stands for sure -- a macro of the project or a macro's call,
                    which may spell one or an attribute (`const EV_ATOMIC_T *wake_pending_addr (`, `QB_API make (`,
                    `DEP_RESULT(int) get (`), or a word no constructor begins with (`const Event (`): a parameter
                    list where the group's INSIDE reads as one, no evidence against a declarator;
      "template"    inside template arguments that are still open (`std::function<void (`): no part of this
                    declaration's declarator;
      "none"        anywhere else -- behind the declaration's type and no name (`void (`, `const char *(`, `DWORD (`,
                    `std::vector<std::vector<int>> (`, `decltype(x) (`, `struct Foo (`), behind the comma of an
                    earlier declarator, behind a bit-field's colon, behind a macro's call (`int DEP_ATTR(8) (`), at
                    the declaration's beginning: NO function's parameter list stands there.

    A type is its words, ONE name or `decltype(...)`; a macro's call and `alignas(...)` are no part of it; a
    template-id counts for its name, whatever its arguments hold. The name the group stands DIRECTLY behind is read as
    any name, a macro the scanned headers define or not: what the group holds decides (`read_group()`), and a member
    function named as a macro of the tree (`backend()`, `poll()`: the event loop's) is one because its parameter list
    reads as one -- where every group behind such a name was `()`, `#define dbg_attr(n)` made a function of `dbg_attr(8)
    int x;` that the same line read right with the macro unknown (review 1284-20-A, m5 a)."""
    end = len(before)
    while True:  # an attribute behind the declared name -- read from the end: a pattern gave the run back one by one
        while end and before[end - 1].isspace():
            end -= 1
        if not before.endswith("[[]]", 0, end):
            break
        end -= 4
    head, inside = without_template_arguments(before[:end])
    if inside:
        return "template", False, ""
    # an operator's declaration -- on the text less its template arguments: `Bind<&Foo::operator()> (cb)` declares
    # no operator (review 1284-20-B, m3)
    if re.search(r"\boperator\b", head):
        return "parameters", False, ""
    head, called = CALLED.subn(" ", TYPE_CALLED.sub(" %s " % DECLTYPE, head))
    head = head.rstrip()
    tokens = list(QUALIFIED.finditer(head))
    if not tokens or tokens[-1].end() != len(head) or re.search(r"(?<!:):(?!:)", head):
        return "none", False, ""
    last = tokens[-1].group()
    if head[:tokens[-1].start()].rstrip().endswith("~"):
        return "parameters", False, last
    if "::" in last or last in NO_TYPE:
        # a qualified name declares no member -- `dep_attr ::ns::Foo (` stands behind a TYPE --, and a calling
        # convention is no function's name: `double &__cdecl (x)` holds a declared name in its parentheses
        return "none", False, ""
    words, named, typed, spelled = 0, [], False, called > 0
    for at, token in enumerate(found.group() for found in tokens):
        if token in NO_NAME:
            typed = typed or token not in BEFORE_A_CONSTRUCTOR
        elif token in TYPE_WORDS or token == DECLTYPE:
            words += 1
        elif at + 1 < len(tokens) and (token in macros or token.startswith(PROJECT_PREFIXES)):
            spelled = True
        else:
            named.append(token)
    if not named or named[-1] != last:
        return "none", False, ""  # the group stands behind the type's own words
    if words or len(named) > 1:
        return "parameters", False, last
    if own and last == own and not typed:
        return "parameters", True, last
    return ("behind", False, last) if typed or spelled else ("none", False, "")


def follows(after: str, constructor: bool) -> str:
    """What the text behind a parenthesised group says of it:

      "refuses"   it is NO function's parameter list: another group follows -- `(WINAPI *hook)(int)`, `(WINAPI
                  *hooks)[4]`; an attribute's `[[` is none --, a type's word (`dep_attr(8) int x;`), a name that is
                  none of a function's qualifiers and not in capitals (`int dep_attr(int) x;`), or an initializer:
                  `= nullptr`, `= 0.5`, `= 0 | 4` -- and `= 0` behind what would be a constructor's (no constructor
                  is pure);
      "function"  only a function's parameter list is followed so: `const`, `volatile`, `noexcept`, `override`,
                  `final`, a reference qualifier, a trailing return type, `requires`, `try`, `throw` -- and `=
                  default`, `= delete`, which end no data member;
      ""          nothing either way: the declaration's end, a body or a brace-initializer, a comma, a name in
                  capitals (a macro's, or the declared name: the head's list) -- and
                  the pure-specifier, `= 0` and NOTHING behind it (the first word of the initializer was read alone:
                  `= 0.5` and `= 0 | 4` passed for it, review 1284-20-A, m5 d)."""
    tail = after.lstrip()
    if tail[:1] == "(" or (tail[:1] == "[" and not re.match(r"\[\s*\[", tail)):
        return "refuses"
    word = IDENT.match(tail)
    if word and word.group() in FUNCTION_ONLY or tail[:1] == "&":
        return "function"
    if word and not (CAPITALS.match(word.group()) or word.group() in OPERAND_OF or word.group().startswith("__")):
        # a WORD behind the group that is none of a function's qualifiers and no macro's as far as this can tell (one
        # in capitals may be an attribute's: `void f() DEP_COLD;`): a type's word -- the group was a macro's, before
        # the declaration's type (`dep_attr(8) int x;`) -- or the declared name, behind a macro's call: `int
        # dep_attr(int) debug_x;` was the function `dep_attr`, whatever followed it (the head's list, until this)
        return "refuses"
    init = re.match(r"=(?!=)\s*(\w*)\s*(.?)", tail)
    if not init:
        return ""
    if init.group(1) in ("default", "delete") and init.group(2) in ("", "("):
        return "function"
    return "" if init.group(1) == "0" and not init.group(2) and not constructor else "refuses"


def flatten(text: str, own: str | None = None, macros: frozenset[str] = frozenset()) -> str:
    """A declaration with its groups collapsed: `()`, `[]` -- `[[]]` for an attribute, which is no array's bound --,
    `{}` and `<>`; an operator's name made the keyword `operator` alone, `->` and what a declarator returns made
    markers no identifier spells (`ARROW`, `RETURNS`). A parenthesised group that begins with a pointer operator is a
    declarator, `(*)` -- and `RETURNS ()` where it declares a function that returns one (`void (*get())(int);`).

    With `own` -- the name of the class whose scope the declaration stands at, "" for none known: a declaration AT
    CLASS SCOPE -- every other group before the declaration's `=` is read ON THE SAFE SIDE (round 20; review 18, m2):
    it is a parameter list, `()`, only where a function's parameter list stands (`stands()`: behind a declared name
    that stands behind a type, or behind the class's own name) AND nothing behind it says otherwise (`follows()`).
    Anywhere else it is what its inside reads as (`read_group()`): a declarator led by a calling convention or a
    macro, `(*)` -- `void (__cdecl *hook)(int);`, `int (DEP_UNUSED *p);`, `DEP_NODISCARD Result (__cdecl
    Event::*pm)(int);`, `Event (DEP_UNUSED Event::*pm) = nullptr;` --; a declarator's own name in parentheses, written
    without them -- `int (x);` reads `int x`, `int (max)(int a, int b);` reads `int max ()` --; or a group that is
    neither, `(?)`: a macro's arguments before the declaration (`DEP_ATTR(8) int x;`), a bit-field's width (`unsigned
    bits : (4);`), a group inside template arguments, one whose own template arguments never close. `(*)` and `(?)`
    make no function of a declaration: what the reader cannot resolve is a data member's, never a function's. Rounds
    18 and 19 asked the other way -- a declarator only where the reader could PROVE one -- and every type it did not
    know (`decltype(x)`, a template-id inside a template-id, a macro before the type) made a function of a pointer to
    member."""
    t = OPERATOR.sub(" operator ", text.replace(MARK, "_")).replace("->", " %s " % ARROW)
    out: list[str] = []
    i, n = 0, len(t)
    pairs = {"(": ")", "[": "]", "{": "}"}
    function = initializer = False  # a parameter list was read; the declaration's `=` was passed
    read = 0  # the groups read against what stands before them: GROUPS_READ at most
    # The last token written to `out`, white space aside -- an identifier WHOLE, a collapsed group, or one other
    # character --, and whether the next character continues it. (The 48 last elements of `out` were read for it: an
    # identifier of 49 characters that ends in `catch` was that keyword, review 1284-20-A, m5.)
    token, open_word = "", False
    # the last word of a declarator's own name written without its parentheses (`int (x)` reads `int x`) where a name in
    # lower case and its call follow it: the call is no parameter list -- `int (x) dep_guard(mu);` declares x (review
    # 1284-20-B, m2: refused at 43067fca and 4e1a8f84, passed at bf105bbf)
    named = ""
    while i < n:
        c = t[i]
        if c in pairs:
            depth, j = 1, i + 1
            while j < n and depth:
                if t[j] in pairs:
                    depth += 1
                elif t[j] in ")]}":
                    depth -= 1
                j += 1
            inner = t[i + 1:j - 1].strip()
            if c == "(":
                keyword = token in OPERAND_OF or token in KEYWORD_GROUP
                kind, part, certain = ("operand", "", False) if keyword else read_group(inner)
                if kind == "pointer":
                    # `(*fn)` declares a pointer, `(Event::*pm)` a pointer to member; `(*get())` -- a parameter list
                    # directly behind the declared name -- a function that returns one: its own `()` is kept
                    returns = declares_a_function(inner)
                    out.append(" %s () " % RETURNS if returns else "(*)")
                    function = function or returns
                elif kind == "operand" or own is None or function or initializer or token == "(*)":
                    # an operand (`alignas(8)`, `decltype(*p)`) or a keyword's group, a group outside class scope, one
                    # behind the declaration's parameter list or its `=`, or the suffix of a declarator (`(*fn)(int)`)
                    out.append("()")
                else:
                    read += 1
                    where, constructor, name = "template", False, ""  # past GROUPS_READ: unresolved
                    if read <= GROUPS_READ:
                        where, constructor, name = stands("".join(out), own, macros)
                    behind = follows(t[j:j + 24], constructor)
                    # a parameter list: where one stands, where the group's inside is no "unread" and no group
                    # whole (`wrapped()`), where nothing behind the group refuses it and where no unresolved group
                    # stands directly before it -- and,
                    # behind a name whose type a macro may spell, only where the inside READS as one or a function's
                    # qualifier follows
                    parameters = behind != "refuses" and not certain and token != "(?)" and not wrapped(inner) and (
                        not named or token == named) and (
                        where == "parameters" or (where == "behind" and (
                            (kind == "list" and not one_name_bound(inner)) or behind == "function")))
                    if kind == "unread" or where == "template" or (
                            kind == "name" and not parameters and CAPITALS.match(token) and IDENT_END.match(t, i - 1)):
                        # a group directly behind a name in capitals is that macro's arguments: `DEP_FIELD(mask)`
                        # declares no `mask` in parentheses (review 1284-20-G, V08; 466d3d55 refused it)
                        out.append("(?)")
                    elif kind == "led" and not parameters:
                        returns = declares_a_function(part)
                        out.append(" %s () " % RETURNS if returns else "(*)")
                        function = function or returns
                    elif kind == "name" and not parameters:
                        # a declarator's own name in parentheses, written without them: `int (x);`, `int (__cdecl
                        # f)(int);`, `QB_HANDLE_T (max)(int);` -- whatever follows it: `int (x) DEP_GUARDED_BY(mu);`
                        # declares x, and the macro behind it stands behind a type AND a name (kept in its
                        # parentheses where a name followed, the group was no name, and the macro a function's)
                        out.append(" %s " % part)
                        # behind it, a name in lower case and its call (`(x) dep_guard(mu)`): that call is a macro's
                        follower = FOLLOWER.match(t, j)
                        if follower and not (follower.group(1) in TYPE_WORDS or follower.group(1) in NO_NAME
                                             or follower.group(1) in FUNCTION_ONLY or follower.group(1) in OPERAND_OF
                                             or CAPITALS.match(follower.group(1))):
                            named = part.split()[-1]
                    elif parameters:
                        out.append("()")
                        # a name in capitals may be a macro's, whose call makes no function (`calls()` tells)
                        function = name == own or not CAPITALS.match(name)
                    else:
                        out.append("(?)")
            elif c == "[" and inner.startswith("[") and inner.endswith("]"):
                out.append("[[]]")  # an attribute: what may follow a function's parameter list, where a bound may not
            else:
                out.append(c + pairs[c])
            token, open_word = (out[-1].split() or [""])[-1], False
            i = j
        else:
            if c == "=" and (out[-1][-1:] if out else "") not in ("=", "!", "<", ">") and t[i + 1:i + 2] != "=":
                initializer = True
            out.append(c)
            if c.isalnum() or c == "_":
                token, open_word = (token + c if open_word else c), True
            elif not c.isspace():
                token, open_word = c, False
            else:
                open_word = False
            i += 1
    t = "".join(out)
    # Template brackets: a `<` that follows a name, `template` or another closing bracket, with the `>` that closes it,
    # every bracket between the two counted. The pairs are found in ONE pass: the scan this replaces began again at
    # each bracket that nothing closes, and read a line of n of them in n * n steps (round 20). `<<`, `<=`, `>=` and
    # their three-character kin are OPERATORS, as `angles()` reads them: counted as brackets, the shift of
    # `std::array<char, 1 << 10>` left its template-id open and the comma of its arguments at the declaration's top
    # level, where `declares_another()` reads a second declarator (round 20, second pass).
    closes: dict[int, int] = {}
    operators: dict[int, int] = {}  # where an operator begins: its width
    opened: list[int] = []
    k, n = 0, len(t)
    while k < n:
        if t.startswith(("<<", "<=", ">=", ">>="), k):
            operators[k] = 3 if t.startswith(("<=>", "<<=", ">>="), k) else 2
            k += operators[k]
            continue
        if t[k] == "<":
            opened.append(k)
        elif t[k] == ">" and opened:
            closes[opened.pop()] = k
        k += 1
    out = []
    i, last = 0, ""  # `last`: the last character read that is no white space
    while i < n:
        c = t[i]
        if c == "<" and i in closes and (last in (">", "_") or last.isalnum()):
            out.append("<>")
            i, last = closes[i] + 1, ">"
            continue
        if i in operators:  # no bracket, and nothing a template-id follows
            out.append(t[i:i + operators[i]])
            i, last = i + operators[i], "="
            continue
        out.append(c)
        if not c.isspace():
            last = c
        i += 1
    return "".join(out)


def before_initializer(flat: str) -> str:
    """What stands before the first `=` of a flattened declaration: its specifiers and its declarator."""
    m = re.search(r"(?<![=!<>])=(?!=)", flat)
    return flat[:m.start()] if m else flat


def names_a_function(words: int, typed: int, named: int, name: str, own: str, macros: frozenset[str], flat: str,
                     end: int) -> bool:
    """Whether `name`, written in capitals before a parenthesis, stands where a FUNCTION's name does and not a
    macro's: as the constructor or the destructor of the class `own`, or behind exactly one type -- `void RESET()`,
    `unsigned long RESET()`, `Result RESET()`, `std::size_t COUNT()` -- AND before what ends a function's declarator
    (what follows its parenthesis, from `flat[end]` on: `ENDS_A_FUNCTION`). `words`, `typed` and `named` count what
    stands before it (`calls()`): the type's words, the types `decltype(...)` gives, and the names that are none --
    `decltype(...)` ALONE is no type for it (`decltype(x) DEP_FIELD(mask);` declares what the macro expands to), and
    before a name it is one (`decltype(x) debug_x DEP_GUARDED_BY(mu);`). A parameter list is never followed by a
    declarator's name: `int DEP_ATTR(8) debug_x;` and `std::atomic<int> DEP_ATTR(64) debug_n = 0;` invoke a macro
    behind their type and declare a data member (the round-16 reading asked nothing of what follows, and took both
    for functions); nor by a bound, a bit-field's width or a second declarator. Never a name the scanned headers
    `#define` (`macros`), nor one that carries the project's prefix: `Flags QB_FIELD(mask);` declares what the macro
    expands to, a data member as far as this can tell. Behind a type AND a name it is a macro invoked after a
    declarator (`int x GUARDED_BY(mutex);`), and with nothing before it a macro that declares (`QB_ALIGNED(8) int
    x;`): both leave the declaration a data member's."""
    if name in macros or name.startswith(PROJECT_PREFIXES):
        return False
    if own and name == own:
        return True
    if not ENDS_A_FUNCTION.match(flat, end):
        return False
    return (words > 0 and named == 0) or (words + typed == 0 and named == 1)


def calls(flat: str, own: str = "", macros: frozenset[str] = frozenset()) -> str:
    """A flattened declaration with the parentheses that make no function of it taken out: an operand of `alignas`,
    `decltype` and their like, a declarator -- `(*fn)(int)`, `(*table)[4]` --, a call of a name with the project's
    prefix, and a macro's arguments: a name in capitals before a parenthesis, unless it stands where a function's own
    name does (`names_a_function()`: the first version read `void RESET();` as a data member).

    What stands before such a name is counted ONCE for the whole declaration, in one pass (a count begun again at
    each name read a line of n calls in n * n steps: review 1284-20-A, m6): a type's word; a name; and a name in
    CAPITALS, which is a type's where a pointer operator or another name follows it -- `SSL *debug_ssl
    DEP_GUARDED_BY(mu);`, `DWORD debug_n DEP_GUARDED_BY(mu);` declare a data member behind a type written in capitals,
    and the macro behind the name was read as a function's own name while every name in capitals counted for nothing
    (m2) -- and nothing anywhere else (`DEP_NODISCARD` before a type's word, `DWORD` before `RESET()`).
    `decltype(...)` is counted apart (`names_a_function()`): alone before the name it is NOT a type for it --
    `decltype(x) DEP_FIELD(mask);` declares what the macro expands to, and so may `decltype(x) RESET();`, a function
    refused, the head's list (round 20's first pass counted it, and accepted both: m3)."""
    flat = re.sub(r"\(\*\)(?:\s*(?:\(\)|\[\]))*", " %s " % DECLARATOR, flat)
    flat = PREFIXED_CALL.sub(" ", re.sub(NO_CALL, " ", TYPE_CALLED.sub(" %s " % DECLTYPE, flat)))
    # a call with arguments that read as none, BEFORE everything else: a macro's, no name of the declaration's
    # (`dep_attr(8) void RESET();`: counted as a name, it made a macro's call of `RESET()`)
    flat = re.sub(r"^(?:\s*[A-Za-z_]\w*\s*\(\?\))+", " ", flat)
    # ... and so is one in capitals anywhere (`__typeof__(x) DEP_ATTR("s") *p`: no type before the pointer)
    flat = re.sub(r"\b[A-Z][A-Z0-9_]{2,}\s*\(\?\)", " ", flat).replace("(?)", " ")
    tokens = list(QUALIFIED.finditer(flat))
    kinds = ["skip" if t.group() in NO_NAME else "word" if t.group() in TYPE_WORDS else "typed" if t.group() == DECLTYPE else
             "capitals" if CAPITALS.match(t.group()) else "name" for t in tokens]
    behind = ""  # the kind of the next token that is no qualifier: a name in capitals before a NAME is a type
    for k in range(len(tokens) - 1, -1, -1):
        if kinds[k] == "capitals" and (behind == "name" or POINTER_BEHIND.match(flat, tokens[k].end())):
            kinds[k] = "type"
        if kinds[k] != "skip":
            behind = "name" if kinds[k] == "name" else ""
    starts = [t.start() for t in tokens]
    out: list[str] = []
    last = k = words = typed = named = 0
    for m in MACRO_CALL.finditer(flat):
        while k < len(tokens) and starts[k] < m.start(1):
            words += kinds[k] in ("word", "type")
            typed += kinds[k] == "typed"
            named += kinds[k] == "name"
            k += 1
        if names_a_function(words, typed, named, m.group(1), own, macros, flat, m.end()):
            continue
        out.append(flat[last:m.start()])
        out.append(" ")
        last = m.end()
    out.append(flat[last:])
    return "".join(out)


POINTER_BEHIND = re.compile(r"\s*[*&]")
IDENT_END = re.compile(r"\w")  # the character before a group is an identifier's: no blank between the name and it
OVERRIDES = re.compile(r"\b(?:override|final)\b")
INITIALIZES_A_FUNCTION = re.compile(r"\s*(?:0|default|delete(?:\s*\(\))?)\s*(?:\{\}\s*)?")
CLASS_KEY = re.compile(r"\b(?:class|struct|union)\b")
# What a class's head holds behind its keyword: attributes, an alignment or a macro's call (one in capitals), the
# class's name -- behind macros, with what qualifies it, `final` behind it --, then a base clause. An item begins with
# `::` only where neither a name nor a `>` stands directly before it, and `::template b` is read one way (`template` is
# no name after a `::`): `a::b::c` is ONE item -- read as `a` + `::b` + `::c` too, a head that fails to match was tried
# every way, and 26 names took 16 s (review 1284-20-B, m4).
CLASS_TAIL = re.compile(
    r"(?:\s*(?:\[\[\]\]|\b(?:alignas|_Alignas|__attribute__|__attribute|__declspec|_declspec)\s*\(\)|\b[A-Z][A-Z0-9_]*\s*\(\)"
    r"|(?:(?<![\w>])::\s*)?\b[A-Za-z_]\w*\b(?!\s*\()(?:\s*<>)?"
    r"(?:::\s*(?:template\s+)?(?!template\b)[A-Za-z_]\w*\b(?:\s*<>)?)*))*"
    r"\s*(?::(?!:).*)?", re.S)


def template_heads_off(text: str) -> str | None:
    """A declaration's head less the template heads it begins with -- `template <...>`, their brackets counted
    (`angles()`): whatever a default template argument holds is out of what follows. None when one never closes: a
    head this cannot read."""
    t = ACCESS.sub("", text).lstrip()
    while True:
        m = re.match(r"template\b\s*", t)
        if not m or not t.startswith("<", m.end()):
            return t
        end = angles(t, m.end())
        if end < 0:
            return None
        t = t[end:].lstrip()


def class_head(flat: str) -> re.Match[str] | None:
    """The keyword a class's head is written with, in a flattened head: the LAST `class` / `struct` / `union` behind
    which nothing stands but what a class's head holds (`CLASS_TAIL`) -- whatever stands before it: a
    requires-clause with its parentheses (`requires std::integral<T> && (sizeof(T) == 4) struct Box`), which the
    reading of the whole head took for a function's parameter list, and the class's body for a function's (review
    1284-20-A, m8 a). None where the head is no class's: a function that returns an elaborated type (`struct Foo
    make()`), a variable (`struct Foo x =`)."""
    found = None
    for found in CLASS_KEY.finditer(flat):
        pass
    if found and re.search(re.escape(ARROW) + r"\s*(?:(?:const|volatile|typename)\s+)*$", flat[:found.start()]):
        return None  # `auto make() -> struct Foo {`: the return type, no class head (review 1284-20-C, m6)
    return found if found and CLASS_TAIL.fullmatch(flat, found.end()) else None


def undecided_class_key(flat: str) -> re.Match[str] | None:
    """The LAST class key of a flattened head that `class_head()` does not read as a class's, unless a sure test says
    the head is none: `operator` before it (a conversion function's name: `operator struct Foo *() {`), a trailing
    return type's `->` before it (`auto make() -> struct Foo {`), or an `=` behind it (`struct Foo x = {`: an
    initializer). A class head holds none of the three outside its groups. Whatever else stands around the key --
    `struct DEP_EXPORT(1) Box dep_final(2) {`, `struct Foo make() {`, `static struct Foo *get() {`, `typedef struct
    DEP_EXPORT(1) Box dep_final(2) {` -- the text cannot tell a class's head from a function's, and none of it is
    weighed: the body is read as a class's (review 1284-20-F: seven passes of deciding opened a silent pass each)."""
    found = None
    for found in CLASS_KEY.finditer(flat):
        pass
    if found is None:
        return None
    before = flat[:found.start()]
    if re.search(r"\boperator\b", before) or ARROW in before:
        return None
    if re.search(r"(?<![=!<>])=(?!=)", flat[found.end():]):
        return None  # an initializer
    return found


def undecided_enum_key(flat: str) -> re.Match[str] | None:
    """`enum` outside the groups of a flattened head that holds no class key, unless a sure test says the head is
    none (`undecided_class_key()`'s three): `enum dep_export(1) Kind {`, `enum Kind dep_flags(1) {` -- the call in lower
    case made a function's head of it, and its enumerators under the conditional passed (review 1284-20-G, m3)."""
    found = None
    for found in re.finditer(r"\benum\b", flat):
        pass
    if found is None:
        return None
    before = flat[:found.start()]
    if re.search(r"\boperator\b", before) or ARROW in before:
        return None
    if re.search(r"(?<![=!<>])=(?!=)", flat[found.end():]):
        return None  # an initializer
    return found


# A head that is one call and no name before it -- `name(...)`, attributes or what a brace left (`>`) before it, a
# colon's clause behind it (one colon: `::` begins a qualified name, `DEP_ATTR(8) ::Foo make() {` is a function's head):
# no type, no qualifier, no template-id stands before the name
LONE_CALL = re.compile(r"[^A-Za-z_~:<]*?(?:\[\[\]\]\s*)*(?P<name>[A-Za-z_]\w*)\s*\(\)\s*(?::(?!:).*)?$", re.S)
# A brace an initializer opens for SURE where no `=` stands before it: behind a declarator's name (and its array
# bounds) whose type is one no class head can spell -- a template-id (`std::atomic<bool> stop{`), a qualified name
# (`std::string text{`), a type's keyword (`int hits{`), a pointer or a reference (`Foo *p{`). `Foo x{` is not: a
# macro may supply a class key there (`DEP_CLASS debug_box {`, review 1284-20-G, d1) -- it is unplaced, read as a class.
SURE_INITIALIZED = re.compile(
    r"(?:<>|[*&]|::\s*[A-Za-z_]\w*|\b(?:bool|char|char8_t|char16_t|char32_t|wchar_t|short|int|long|float|double|signed"
    r"|unsigned|auto))\s*(?:(?:const|volatile|constexpr|constinit)\s+)*[A-Za-z_]\w*\s*(?:\[\]\s*)*$")


def declares_another(flat: str, own: str) -> bool:
    """Whether a flattened declaration read as a FUNCTION's declares something else too: it holds a comma at its top
    level. Every group and every template-id is taken out of a flattened declaration, so a comma left in it stands
    between two declarators -- `int f(), x;`, `int x, f();`, `void f() const, (*g)(int);`, `int (*f(int))(double),
    x;`: one parameter list made the whole declaration a function's, and the data member beside it passed (rounds 16
    to 20) -- or between two initializers of the class's own constructor, behind the colon that follows its parameter
    list (`Event() : a(0), b(1) {}`): the one place a function's declaration holds one, and it is told by the name of
    the class `own` before that colon (`int x : 3, f();` has a bit-field's colon there, and declares two things). What
    the declaration declares besides its function cannot be told from here: a data member's, the safe side -- two
    functions too (`void f(), g();`: the head's false positive)."""
    comma = flat.find(",")
    if comma < 0:
        return False
    colon = LONE_COLON.search(flat, 0, comma)
    return not (colon and own and re.search(r"(?<![\w~:])%s\s*\(\)" % re.escape(own), flat[:colon.start()]))


def class_name(head: str) -> str:
    """The name a class head declares: its last name before the base clause, `final` aside -- the head read less the
    access specifier before it (`template_heads_off()`): behind `public: struct Inner {` the first reading split at that
    specifier's colon, named the class `public`, and no constructor of such a class was its own (round 20)."""
    flat = flatten(template_heads_off(head) or head)  # less its template heads and its access specifier
    names = IDENT.findall(re.split(r"(?<!:):(?!:)", flat, maxsplit=1)[0])
    names = [name for name in names if name != "final"]
    return names[-1] if names else ""


def classify_member(text: str, own: str = "", macros: frozenset[str] = frozenset()) -> str:
    """What a declaration at class scope is: 'data', 'function', 'virtual' or 'other'. `own`: the class's name;
    `macros`: the names the scanned headers `#define`."""
    t = ACCESS.sub("", text)
    flat = re.sub(r"^(?:\s*(?:\[\[\]\]|\[\])\s*)+", "", flatten(t, own, macros)).strip()
    if not flat:
        return "other"
    names = IDENT.findall(flat)
    if not names or names[0] in NOT_A_MEMBER:
        return "other"
    head = before_initializer(flat)
    if "static" in IDENT.findall(head):
        return "other"  # a static member: no part of an object
    function = "operator" in IDENT.findall(head) or "()" in calls(head, own, macros)
    if function:
        # `= 0` behind a parameter list is a pure-specifier, and only a virtual function has one -- with the keyword or
        # without it (an overrider's): the same slot of the vtable. And what the reader took for a parameter list
        # where a data member was initialized with 0 (`DEP_NODISCARD Result (DEP_UNUSED *p) = 0;`) is refused with it.
        # `override` and `final` stand anywhere behind the parameter list: behind a trailing return type or an
        # attribute too (`auto name() const -> std::string override;` passed: review 1284-20-A, m8 c).
        listed = head.find("()")
        if (re.search(r"\bvirtual\b", head) or (listed >= 0 and OVERRIDES.search(head, listed))
                or re.fullmatch(r"\s*0\s*", flat[len(head) + 1:])):
            return "virtual"
        # A function's declaration is followed by `= 0`, `= default` or `= delete` and by no other initializer: one
        # read as a function's that is initialized otherwise declares a data member (`Flags DEP_FIELD(mask)
        # DEP_GUARDED = 4;`: a macro stands between the group and the `=`, where follows() does not look)
        if head != flat and not INITIALIZES_A_FUNCTION.fullmatch(flat, len(head) + 1):
            return "data"
        return "data" if declares_another(flat, own) else "function"
    first = names[0]
    if first in ("class", "struct", "union", "enum"):
        if "(*)" in head or "(?)" in head:
            return "data"  # a declarator, or a group nothing resolves: `struct Foo ((x)){};`
        if "{}" in head:
            # `struct S {...} s;` declares s, and `struct S {...};` nothing -- but two names before the braces are a
            # type and a member with its initializer: `struct tag mark{};`, `enum kind what{};` (they were a type's
            # definition, which rule 3 refuses only where the keyword begins its line: review 1284-20-A, m8 b)
            before, behind = head.split("{}", 1)
            before = re.split(r"(?<!:):(?!:)", calls(before[len(first):], own, macros), maxsplit=1)[0]
            plain = [t.group() for t in QUALIFIED.finditer(re.sub(r"\[\[\]\]", " ", before))
                     if t.group() not in ("final", "class", "struct") and t.group() not in macros
                     and not CAPITALS.match(t.group())]
            return "data" if IDENT.search(behind) or len(plain) >= 2 else "other"
        rest = head[len(first):]
        if first == "enum":  # an enumeration's underlying type stands behind ONE colon: `enum ns::Color c;` has none
            rest = re.split(r"(?<!:):(?!:)", re.sub(r"^\s*(?:class|struct)\b", "", rest), maxsplit=1)[0]
        # behind the elaborated type, a second name declares: `struct S s;` -- a forward declaration has none (a
        # declarator in parentheses was answered above: `struct tm (*clock_fn)(void);`, `enum Color (*pick)(int);`)
        named = re.findall(r"[A-Za-z_]\w*(?:\s*::\s*[A-Za-z_]\w*)*", rest)
        return "data" if len(named) >= 2 else "other"
    return "data"


def defines_a_type(text: str) -> bool:
    """Whether a declaration at class or namespace scope DEFINES a type (rule 3), wherever its keyword stands on its
    line: an elaborated head and its body, and no declarator behind or before the body (`classify_member()` reads it
    as no member). The line rule reads a line that BEGINS with the keyword: behind an access specifier or an attribute
    -- `public: enum class Kind { A, B };`, `[[deprecated]] struct Tag {};` -- a definition passed whole (review
    1284-20-A, m8 b, read for a type's definition as it was for a member)."""
    text = decorations_off(ACCESS.sub("", text))
    flat = re.sub(r"^(?:\s*(?:\[\[\]\]|\[\])\s*)+", "", flatten(text, "")).strip()
    return (re.match(r"(?:class|struct|union|enum)\b", flat) is not None and "{}" in before_initializer(flat)
            and classify_member(text) == "other")


# A word decorations_off() takes off: an attribute's or an alignment's keyword, or a name in capitals
DECORATION = re.compile(r"(?:alignas|_Alignas|__attribute__|__attribute|__declspec|_declspec)\b|[A-Z][A-Z0-9_]*\b")


def decorations_off(text: str) -> str:
    """`text` less what stands before its first word and decorates it: `[[...]]`, `__attribute__((...))`,
    `__declspec(...)`, `alignas(...)`, and names in capitals with or without a call -- `DEP_NODISCARD enum class Kind
    {...}` defines the type `enum class Kind {...}` does (review 1284-20-B, d3: rule 3 read the keyword behind an
    attribute, never behind a macro). A group that does not close stops the reading: what is left is returned."""
    i = 0
    for _ in range(GROUPS_READ):
        i = blanks(text, i)
        word = DECORATION.match(text, i)
        if text.startswith("[[", i):
            end = closing(text, i)
        elif word:
            end = blanks(text, word.end())
            if text.startswith("(", end):
                end = closing(text, end)
        else:
            break
        if end < 0:
            break
        i = end
    return text[i:]




class Scope:
    """One level of braces: what it is, and the declaration being read in it."""

    __slots__ = ("kind", "name", "buf", "lines", "paren", "pending_end", "init_brace", "closed_at", "named",
                 "at", "start", "undecided", "opened", "debt")

    def __init__(self, kind: str, name: str = "") -> None:
        self.kind = kind  # 'ns', 'class', 'enum', 'init' (a braced initializer) or 'other' (a function's body)
        self.name = name  # a class's own name: what its constructors and its destructor are written with
        self.buf: list[str] = []
        self.lines: dict[int, bool] = {}  # the lines of the declaration: whether a build-mode conditional governs each
        self.at = 0  # the line the declaration's last character was read on, and where in `buf` that line begins: the
        self.start = 0  # declaration's own text on its current line
        self.paren = 0
        self.pending_end = False  # a function's braces just closed: the declaration ends unless `,` or `{` follows
        self.init_brace = False  # a brace of the declaration was an initializer's (group_kind())
        self.closed_at = 0  # where in `buf` the declaration's last closed brace ends
        # an enumeration's, where a macro derives from a build-mode one: the lines on which its OWN text names one
        # (review 1284-20-E, m2: the whole line was read)
        self.named: set[int] | None = None
        self.undecided = False  # a body read as a class's whose head is not surely one (`undecided_class_key()`)
        self.opened = 0  # an enumeration's: the line its brace opened on
        self.debt = 0  # the `)` and `]` read in this scope that closed nothing of it: its parent's, at its `}`

    def reset(self) -> None:
        self.buf, self.lines, self.paren, self.pending_end, self.at, self.start = [], {}, 0, False, 0, 0
        self.init_brace, self.closed_at = False, 0


class Reader:
    """Follows the braces of one header and classifies what is declared at class scope."""

    def __init__(self, derived: frozenset[str], macros: frozenset[str] = frozenset(), carried: dict[str, str] | None = None) -> None:
        self.stack = [Scope("ns")]
        self.derived = derived
        self.macros = macros  # every name the scanned headers `#define`: never a function's own name
        self.carried = carried or {}  # the derived macros whose replacement IS a declaration: 'alias' or 'type'
        self.found: list[tuple[int, str, tuple[int, ...]]] = []  # (line, rule, the governed lines of the declaration)
        self.underflow = False
        self.unread = False  # a brace opened behind a head this could not read: the header's braces are not followed
        # the header ends with a parenthesis or a bracket still open -- what a scope leaves open goes on with its
        # parent: every later brace of it was read as an argument's, and nothing said so (review 1284-20-G, d1: `#if 0`
        # / `(see the note` / `#endif`, then a class: its members passed) -- rule 10's twin, the header's braces are
        # not followed
        self.unclosed = False
        self.lost_at = 0  # the line of the first closing brace that matched no opening one, or of such a head
        # the enumerator rule's lines: said last (scan()), each on its own (review 1284-20-G, m1)
        self.enumerators: list[int] = []
        # each enumeration's braces: (the line its brace opened on, the line it closed on) -- every line between is its
        # body's, whichever branch of a conditional read it (scan())
        self.enum_spans: list[tuple[int, int]] = []

    def names_derived(self, scope: Scope) -> None:
        """An enumeration's current line, read as the reading leaves it: where the enumeration's own text on it --
        from where that line begins in its buffer -- names a derived macro, the line is kept (`Scope.named`)."""
        if scope.named is not None and scope.at and self.derived.intersection(IDENT.findall("".join(scope.buf[scope.start:]))):
            scope.named.add(scope.at)

    def snapshot(self) -> list[Scope]:
        return copy.deepcopy(self.stack)

    def restore(self, stack: list[Scope]) -> None:
        self.stack = copy.deepcopy(stack)

    def group_kind(self, top: Scope) -> str:
        """What the brace about to open at `top` is, from what was read before it. "unread": the head begins with
        a template head whose brackets never close -- nothing tells a class's body from a function's there."""
        if top.paren:
            return "other"  # inside a parenthesis: a lambda's body, a braced argument
        # Two braces answered from the END of the declaration, before it is joined and read whole (each brace read the
        # whole declaration so far: n braces in one declaration were n * n steps -- review 1284-20-B, m4), where no
        # template head begins it (a template head that never closes is "unread", below): a brace directly behind the
        # declaration's own `=` (`int a0 = {0}, ...`), and a brace behind `, NAME` where the declaration's last brace
        # was an initializer's (`int a0{0}, a1{1}, ...`) -- each an initializer's.
        if "template" not in "".join(top.buf[:64]):
            k = len(top.buf) - 1
            while k >= 0 and top.buf[k] == " ":
                k -= 1
            if k > 0 and top.buf[k] == "=" and top.buf[k - 1] not in "=!<>":
                return "init"
            if top.init_brace and INIT_NEXT.fullmatch("".join(top.buf[top.closed_at:])):
                return "init"
        head = template_heads_off("".join(top.buf))
        if head is None:
            return "unread"
        flat = flatten(head)
        key = class_head(flat)
        if key:  # a class's head, whatever stands before its keyword -- or the scoped enumeration's `enum class`
            return "enum" if re.search(r"\benum\s*$", flat[:key.start()]) else "class"
        key = undecided_class_key(flat)
        if key:
            # a head with a class key that is not surely a class's: its body is read as a CLASS's, always -- no
            # evidence of a function is weighed (review 1284-20-F, m1 and m2; the pilot's decision)
            return "enum" if re.search(r"\benum\s*$", flat[:key.start()]) else "undecided"
        if undecided_enum_key(flat):
            # `enum` outside the head's groups: an enumeration's, as a class key's head is a class's (m3) --
            # whatever its name, its decorations or the type behind its colon (ENUM_BASE_HEAD read those: review
            # 1284-20-D d1, review 1284-20-E d1; this reads them before it could, and the pattern is gone)
            return "enum"
        if before_initializer(flat) != flat:
            return "init"
        names = IDENT.findall(flat)
        function = "()" in calls(flat, top.name, self.macros) or "operator" in names
        lone = LONE_CALL.match(flat)
        if function and lone and lone.group("name") != top.name and lone.group("name") not in TYPE_WORDS:
            # `dep_struct(debug_box) {`: a call and nothing before it -- no function's declarator (a definition has
            # its type, or is the class's own constructor): a macro's, which may supply a class head (d1). A type's
            # keyword names no macro: `int (__cdecl *make(int n)) {` is a function's head, its group a declarator's
            function = False
        if not function:
            if "namespace" in names or re.match(r'^\s*extern\s*"\s*"\s*$', head):
                return "ns"
            if any(key in names for key in ("class", "struct", "union")):
                return "class"
            if SURE_INITIALIZED.search(flat):
                return "init"  # `std::atomic<bool> stop{false}`: a declarator behind a type no class head spells
        if top.kind in ("other", "init", "enum"):
            # inside a body no class rule reads -- a function's, a statement's, an initializer's, an enumeration's --
            # a brace with no key is a statement's or a value's: a local class or enumeration has its key (above)
            return "other"
        if function:
            return "other"  # a function's body: its head holds a declarator's parameter list
        # UNPLACED: no sure test placed the brace -- read with the class rules, as an undecided class head's body
        # (review 1284-20-G, M1: `struct debug_traits<int{1}> {`, the brace behind `>` once the argument's brace had
        # ended the declaration; d1: a key a macro supplies, `DEP_STRUCT(debug_box) {`)
        return "unplaced"

    def carries(self, text: str) -> str:
        """The rule a declaration breaks by expanding a macro that carries an alias or a type's definition; "" for none."""
        kinds = {self.carried[name] for name in IDENT.findall(text) if name in self.carried}
        return RULE_EXPANDS_ALIAS if "alias" in kinds else RULE_EXPANDS_TYPE if kinds else ""

    def function_like(self, top: Scope) -> bool:
        flat = before_initializer(flatten("".join(top.buf)))
        return "()" in calls(flat, top.name, self.macros) or "operator" in IDENT.findall(flat)

    def end_declaration(self, scope: Scope) -> None:
        text, lines = "".join(scope.buf).strip(), scope.lines
        scope.reset()
        if not text:
            return
        governed = tuple(sorted(n for n, g in lines.items() if g))
        at = governed[0] if governed else min(lines) if lines else 0
        if governed and is_alias(text):
            # rule 2 for an alias written over several lines, one of which the conditional governs: the line rule
            # reads `using id_type` and `= const char *;` apart, and sees an alias in neither (review 1284-20-A, d3)
            self.found.append((at, RULE_ALIAS, governed))
        expands = bool(self.derived and self.derived.intersection(IDENT.findall(text)))
        if scope.kind != "class":
            # An alias made of such a macro selects a type wherever it stands -- at namespace scope, and under no
            # conditional: `using id_type = QB_ID_T;`, then `struct Event { id_type id; };` --, behind an attribute or
            # a macro that takes no `;` too. And so does the expansion of a macro that CARRIES the declaration:
            # `QB_ID_DECL;`, whose replacement is the alias, or a type's definition
            if expands and is_alias(text):
                self.found.append((at, RULE_EXPANDS_ALIAS, governed or (at,)))
            elif expands and self.carries(text):
                self.found.append((at, self.carries(text), governed or (at,)))
            elif governed and scope.kind == "ns" and defines_a_type(text):
                self.found.append((at, RULE_TYPE, governed))  # rule 3, the keyword behind an attribute
            return
        if expands:
            self.found.append((at, RULE_EXPANDS, governed or (at,)))
            return
        if not governed:
            return
        what = classify_member(text, scope.name, self.macros)
        if what == "data":
            self.found.append((at, RULE_MEMBER, governed))
        elif what == "virtual":
            self.found.append((at, RULE_VIRTUAL, governed))
        elif what == "other" and defines_a_type(text):  # rule 3, the keyword behind an access specifier or an attribute
            self.found.append((at, RULE_TYPE, governed))

    def feed(self, ch: str, line: int, governed: bool) -> None:
        top = self.stack[-1]
        if ch.isspace():
            if top.buf and top.buf[-1] != " ":
                top.buf.append(" ")
            return
        if top.pending_end:
            top.pending_end = False
            if not (ch == ";" or (ch in ",{" and self.function_like(top))):
                self.end_declaration(top)
        if ch == "{":
            kind = self.group_kind(top)
            undecided = kind in ("undecided", "unplaced")
            if undecided:
                kind = "class"
            top.init_brace = top.init_brace or kind == "init"
            if kind == "unread":
                self.unread, kind = True, "other"
                self.lost_at = self.lost_at or line
            if kind in ("class", "enum"):
                # rule 6: a line of the head that the conditional governs when the head began outside it -- a base
                # class, or an enumeration's underlying type (its size: review 1284-20-A, d3)
                head = sorted(top.lines)
                late = [n for n in head if top.lines[n]]
                if late and not top.lines[head[0]]:
                    self.found.append((late[0], RULE_BASE if kind == "class" else RULE_ENUM_BASE, tuple(late)))
            if kind in ("class", "enum"):  # rule 8 in an enumeration's head as in a class's (review 1284-20-B, m7 b)
                head = sorted(top.lines)
                late = [n for n in head if top.lines[n]]
                if self.derived and self.derived.intersection(IDENT.findall("".join(top.buf))):
                    self.found.append((head[0] if head else line, RULE_EXPANDS, tuple(late) or (head[0] if head else line,)))
            elif kind == "ns" and self.carried and self.carries("".join(top.buf)):
                # a carrying macro that takes no `;`, read with the namespace that follows it: the head is dropped
                # when that namespace closes, so it is said here
                head = sorted(top.lines)
                self.found.append((head[0] if head else line, self.carries("".join(top.buf)), (head[0] if head else line,)))
            # every enumeration is read, wherever it stands and whatever its underlying type: an enumerator under the
            # conditional shifts the values of those behind it, which no layout shows (review A4-B, MINOR 5) -- in a
            # function's body too, whose enumeration a deduced return type carries into a record (round A4)
            self.stack.append(Scope(kind, class_name("".join(top.buf)) if kind == "class" else ""))
            self.stack[-1].undecided = undecided
            self.stack[-1].opened = line
            if kind == "enum" and self.derived:
                self.stack[-1].named = set()
            return
        if ch == "}":
            if len(self.stack) == 1:
                if not self.underflow:
                    self.lost_at = line
                self.underflow = True
                return
            closed = self.stack.pop()
            top = self.stack[-1]
            # what the scope leaves open, less what it closed of its parent's, goes on with its parent: `EV_CPP(` / `})`
            # opens a parenthesis inside libev's `extern "C"` body that the parent's `)` closes. What the header's
            # end leaves open is rule 10's twin (scan())
            net = closed.paren - closed.debt
            if net > 0:
                top.paren += net
            elif net < 0:
                take = min(top.paren, -net)
                top.paren -= take
                top.debt += -net - take
            self.names_derived(closed)  # the enumeration's last line, up to its brace
            if closed.kind in ("class", "ns") and closed.buf:
                # a declaration the brace ends with no `;` -- a macro that supplies its own (`QB_DBG_FIELD` / `};`) --
                # is read as one the `;` ends: it was dropped (review 1284-20-F, A02f)
                self.end_declaration(closed)
            if closed.kind == "enum":
                # an enumerator under the conditional: the values behind it change, and the size of an enumeration of
                # no fixed type may (m9; review A4-B, MINOR 5). One finding a line: an annotation exempts the enumerator
                # it stands on, never the enumeration (review 1284-20-D, m2). A line of the enumeration that names a
                # macro the conditional derives supplies enumerators the text does not show -- an X-macro (review
                # 1284-20-D, m4) --: the enumeration's own text on that line, never what stands beside it (a logging
                # macro behind `};` was refused as an enumerator: review 1284-20-E, m2)
                late = {n for n, g in closed.lines.items() if g}
                if closed.named:
                    late.update(closed.named)
                self.enumerators.extend(sorted(late))
                self.enum_spans.append((closed.opened, line))
            top.buf.append("{}")
            top.closed_at = len(top.buf)
            if top.paren == 0:
                if closed.kind == "ns":
                    top.reset()
                elif closed.kind == "other":
                    top.pending_end = True
                elif closed.undecided:
                    # the declaration ends with the body: what follows is a declaration of its own -- a declarator a
                    # class's head would have (`} debug_box;`) is then read as a data member's, never with the head
                    # as a function's; a function's next definition is not read as part of this one
                    self.end_declaration(top)
            return
        if ch == ";" and top.paren == 0:
            self.end_declaration(top)
            return
        if ch in "([":
            top.paren += 1
        elif ch in ")]":
            if top.paren:
                top.paren -= 1
            else:
                top.debt += 1
        if top.at != line:
            self.names_derived(top)  # the line the reading leaves
            top.at, top.start = line, len(top.buf)
        top.buf.append(ch)
        top.lines[line] = top.lines.get(line, False) or governed


def split_lines(text: str) -> list[str]:
    """The lines of a header's text as a compiler reads them: at a line feed alone, after universal newlines (`\\r\\n`
    and `\\r` are line feeds) -- never at a form feed, a vertical tab, U+0085, U+2028, U+2029 or FS / GS / RS, where
    `str.splitlines()` breaks too: a white space, or an ordinary character, to a compiler (review 1284-20-F, d3:
    `#ifndef<FF>NDEBUG` was read as `#ifndef` and a line of its own, and a comment's tail behind U+2028 as `#endif`)."""
    if text.startswith("\ufeff"):
        # a byte order mark: no character of line 1 to a compiler (`#ifndef NDEBUG` there was read as none)
        text = text[1:]
    lines = text.replace("\r\n", "\n").replace("\r", "\n").split("\n")
    if lines and lines[-1] == "":
        lines.pop()  # the line feed that ends the last line begins none
    return lines


def read_lines(path: str) -> list[str]:
    try:
        with open(path, "r", encoding="utf-8", errors="replace", newline="") as fh:
            return split_lines(fh.read())
    except OSError as exc:  # pragma: no cover
        print("check-abi-macro-split: cannot read %s: %s" % (path, exc), file=sys.stderr)
        raise SystemExit(2)


def directive_texts(code: list[str], open_lines: frozenset[int] | set[int] = frozenset()) -> list[str | None]:
    """For each blanked line: None when it belongs to no preprocessor directive; at the line that BEGINS a directive,
    the directive whole -- its continuation lines joined to it, the backslashes dropped: `#if defined(X) \\` /
    `&& !defined(NDEBUG)` is ONE conditional, and it names a build-mode macro; and so is `#if defined(X) /* ...` /
    `... */ && !defined(NDEBUG)`: a line that ends inside a block comment (`open_lines`, from `blank()`) is continued
    by the next, the comment being one space of the directive --; and "" at each continuation line, which is read
    with the line that began it."""
    texts: list[str | None] = [None] * len(code)
    i = 0  # joined with no space: the preprocessor's splice (review 1284-20-B, d2)
    while i < len(code):
        if not DIRECTIVE.match(code[i]):
            i += 1
            continue
        parts, j = [], i
        while True:
            line = code[j].rstrip()
            continued = line.endswith("\\")
            # a backslash spliced as phase 2 splices it; a line that ends inside a block comment keeps one blank (the
            # comment's: phase 3)
            parts.append(line[:-1] if continued else line + (" " if j in open_lines else ""))
            texts[j] = ""
            if not (continued or j in open_lines) or j + 1 == len(code):
                break
            j += 1
        texts[i] = "".join(parts)
        i = j + 1
    return texts


def replacement(rest: str) -> str:
    """What a `#define` replaces its name with: `rest`, what follows the name, less the parameter list of a
    function-like macro (a parenthesis DIRECTLY behind the name)."""
    if rest.startswith("("):
        depth = 0
        for k, ch in enumerate(rest):
            depth += (ch == "(") - (ch == ")")
            if depth == 0:
                return rest[k + 1:].strip()
        return ""
    return rest.strip()


def carried_by(text: str) -> str:
    """The declaration a macro's replacement IS, of the two a build mode must not select: 'alias' (rule 2, wherever
    it stands in the replacement), 'type' (rule 3: a definition, at its beginning and with its body -- `struct box`
    alone names a type, and the body written where it is expanded is a class head's, rule 8), or "" for neither."""
    return "alias" if is_alias(text) else "type" if TYPE_RE.search(text) and "{" in text else ""


# A build-mode macro's name behind `::`, `.` or `->`: a member's or an enumerator's, no macro (`::lg::Level::DEBUG`:
# review 1284-20-C, m7)
QUALIFIED_BUILD_MODE = re.compile(r"(?:::|\.|->)\s*(?:%s)\b" % "|".join(BUILD_MODE_MACROS))


def pack_pragma(blanked: str | None, as_written: str | None) -> bool:
    """Whether a `#define` defines a pack, an `ms_struct` or an `options align` pragma in one of its operator
    spellings: `_Pragma`'s string (`#define QB_PACK_BEGIN _Pragma("pack(push, 1)")`, `_Pragma("options
    align=packed")`) or MSVC's `__pragma(pack(push, 1))` anywhere in its replacement, a macro's call whose argument
    begins as the pragma (`DO_PRAGMA(pack(push, 1))`, `DO_PRAGMA(ms_struct on)`) where it BEGINS the replacement --
    read on the blanked replacement, and on the replacement as written for `_Pragma`'s string alone: a string that
    holds `pack(` is no pragma (`#define QB_HELP "call run(pack(x)) first"`: review 1284-20-E, d2), nor is a call of
    `pack` behind other tokens."""
    m, w = DEFINE.match(blanked or ""), DEFINE.match(as_written or "")
    if not (m and w):
        return False
    text = replacement(m.group(2))
    return bool(PACK_BEGIN.match(text) or MSVC_PRAGMA.search(text) or PRAGMA_STRING.search(replacement(w.group(2))))


def defined_names(paths: list[str]) -> tuple[frozenset[str], frozenset[str], frozenset[str], dict[str, str]]:
    """The macros the headers derive from a build-mode macro, those they define as an alignment, every name they
    `#define`, and the derived macros that CARRY a declaration. Derived, to a fixpoint: a macro `#define`d inside a
    build-mode conditional -- a conditional on one of them governs as the macro it derives from does --, and a macro
    whose REPLACEMENT names one, wherever it is defined (`#define QB_FIELD QB_DBG(int x;)`, under no conditional: what
    expands `QB_FIELD` expands `QB_DBG`). Carrying, to the same fixpoint: a derived macro whose replacement is an
    alias or a type's definition (`#define QB_ID_DECL using id_type = QB_ID_T`), or names a macro that carries one."""
    directives: list[list[str | None]] = []
    literal: list[list[str | None]] = []  # each directive with its literals KEPT, its comments blanked: `_Pragma`'s string
    for path in paths:
        opened: set[int] = set()
        spans: list[tuple[int, int]] = []
        text = "\n".join(read_lines(path))
        directives.append(directive_texts(blank(text, opened, spans).split("\n"), opened))
        kept = list(text)
        for a, b in spans:
            for k in range(a, b):
                if kept[k] != "\n":
                    kept[k] = " "
        literal.append(directive_texts("".join(kept).split("\n"), opened))
    derived: set[str] = set()
    aligned: set[str] = set()
    defined: set[str] = set()
    carried: dict[str, str] = {}
    while True:
        # a conditional, or a replacement, that names a build-mode macro or a derived one (`#define QB_CHECKED _DEBUG`:
        # review 1284-20-B, m5); a replacement that names an alignment macro -- each by its words, as a pass began
        macros = (frozenset(BUILD_MODE_MACROS) - frozenset(GOVERNS_ONLY)) | frozenset(derived)
        aligning = frozenset(aligned)
        before = (len(derived), len(aligned), len(carried))
        for texts, literals in zip(directives, literal):
            stack: list[bool] = []
            for text, as_written in zip(texts, literals):
                if not text:  # no directive, or a continuation line read with the line that began it
                    continue
                m = COND_OPEN.match(text)
                if m:
                    stack.append(names_in(macros, m.group(2)))
                    continue
                m = COND_ELIF.match(text)
                if m:
                    if stack and m.group(1) != "else" and names_in(macros, m.group(2)):
                        stack[-1] = True
                    continue
                if COND_CLOSE.match(text):
                    if stack:
                        stack.pop()
                    continue
                m = DEFINE.match(text)
                if m:
                    defined.add(m.group(1))
                    if any(stack) or names_in(macros, QUALIFIED_BUILD_MODE.sub(" ", m.group(2))):
                        derived.add(m.group(1))
                    if ALIGNMENT_RE.search(m.group(2)) or names_in(aligning, m.group(2)) or pack_pragma(text, as_written):
                        aligned.add(m.group(1))  # an alignment, or a pack or ms_struct pragma (round A4, sixth pass)
                    if m.group(1) in derived and m.group(1) not in carried:
                        what = carried_by(replacement(m.group(2))) or next(
                            (carried[name] for name in IDENT.findall(m.group(2)) if name in carried), "")
                        if what:
                            carried[m.group(1)] = what
        if before == (len(derived), len(aligned), len(carried)):
            return frozenset(derived), frozenset(aligned), frozenset(defined), carried


def debug_selects(code: str) -> list[int]:
    """The offsets at which `qb::debug` stands as a template argument, an array bound or `alignas`'s operand."""
    hits = []
    for m in re.finditer(r"\bqb\s*::\s*debug\b", code):
        depth: dict[str, int] = {")": 0, "]": 0, ">": 0}
        i = m.start() - 1
        opener = ""
        while i >= 0 and m.start() - i < 600 and code[i] not in ";{}":
            c = code[i]
            if c in ")]>" and not (c == ">" and code[i - 1:i] == "-"):
                depth[c] += 1
            elif c in "([<":
                closer = {"(": ")", "[": "]", "<": ">"}[c]
                if depth[closer]:
                    depth[closer] -= 1
                else:
                    opener = c
                    break
            i -= 1
        j = i - 1
        while j >= 0 and code[j].isspace():
            j -= 1
        before = code[max(0, j - 6):j + 1] if opener else ""  # the end of what stands before the opener: all it is asked
        if opener == "[" or (opener == "<" and re.search(r"[\w>]$", before)) or (opener == "(" and before.endswith("alignas")):
            hits.append(m.start())
    return hits


def scan(path: str, derived: frozenset[str] = frozenset(), aligned: frozenset[str] = frozenset(),
         defined: frozenset[str] = frozenset(), carried: dict[str, str] | None = None,
         annotations: list[tuple[int, str, bool]] | None = None) -> tuple[list[tuple[int, str, str]], bool]:
    """Return ([(lineno, rule, source line)], whether the header's braces were followed) for one file; and, into
    `annotations` where one is given, each line `// abi-lint: allow <reason>` stands on: (lineno, reason, whether it
    exempted a finding of that line)."""
    raw = read_lines(path)
    opened: set[int] = set()  # the lines that end inside a block comment: a directive begun there goes on
    comments: list[tuple[int, int]] = []  # where the comments are: a marker counts in one, never in a string
    joined = "\n".join(raw)
    text = blank(joined, opened, comments)
    # digraph braces are braces (`struct Event <% ... %>;` was read at namespace scope: review 1284-20-B, m8)
    code = text.replace("<%", "{ ").replace("%>", " }").split("\n")
    starts = [0]
    for line in raw:
        starts.append(starts[-1] + len(line) + 1)
    comment_starts = [a for a, _b in comments]

    def in_comment(n: int, col: int) -> bool:
        """Whether column `col` of line `n` (from 1) of the header lies in a comment."""
        at = starts[n - 1] + col
        k = bisect.bisect_right(comment_starts, at) - 1
        return k >= 0 and comments[k][0] <= at < comments[k][1]

    def marker(pattern: re.Pattern[str], n: int) -> re.Match[str] | None:
        """The marker on line `n`, looked for in each comment of the line -- never in a string literal (review
        1284-20-B, m8) --, comment by comment: the first match of the line was one, and a marker in a string before a
        real one hid it (review 1284-20-C, d2)."""
        begin, end = starts[n - 1], starts[n - 1] + len(raw[n - 1])
        k = max(0, bisect.bisect_right(comment_starts, begin) - 1)
        while k < len(comments) and comments[k][0] < end:
            a, b = comments[k]
            if b > begin:
                m = pattern.search(raw[n - 1][max(a, begin) - begin:min(b, end) - begin])
                if m:
                    return m
            k += 1
        return None

    def reason_of(pattern: re.Pattern[str], n: int) -> str | None:
        """The reason a marker on line `n` gives: None for no marker, "" for a bare one -- no word behind it, or one
        written inside a block comment (`/* // abi-lint: allow */` kept `*/` for its reason: review 1284-20-G, m2)."""
        m = marker(pattern, n)
        if not m:
            return None
        begin = starts[n - 1] + raw[n - 1].find(m.group(0))
        k = bisect.bisect_right(comment_starts, begin) - 1
        block = k >= 0 and joined.startswith("/*", comments[k][0])
        reason = m.group("reason").strip()
        return "" if block or not A_REASON.search(reason) else reason
    macros = frozenset(BUILD_MODE_MACROS) | derived

    def alignment(line: str) -> bool:
        """An alignment on a line: a spelling of rule 1, a `QB_*ALIGN*` name, or a macro the headers define as one --
        the last by its words (review 1284-20-E, m3: n of them alternated, against each line)."""
        return bool(PROJECT_ALIGNMENT.search(line)) or names_in(aligned, line)

    governed = [False] * (len(code) + 1)
    class_scope = [False] * (len(code) + 1)
    conditional = [False] * (len(code) + 1)
    included: set[int] = set()  # the `#include` lines a build-mode conditional governs at class scope
    enumerated: list[int] = []  # ... and in an enumeration's body
    carrying: dict[int, str] = {}  # the `#define` lines it governs whose replacement is a declaration: which
    reader = Reader(derived, defined, carried)
    stack: list[bool] = []  # is this conditional nesting level governed by a build-mode macro?
    branches: list[tuple[list[Scope], list[Scope] | None]] = []  # the scope each #if began in; what its first branch left
    of_a_conditional = False  # the directive being read, and its continuation lines, is a conditional's
    spliced = directive_texts(code, opened)  # each directive whole, at the line that begins it
    for n, (line, directive) in enumerate(zip(code, spliced), 1):
        if directive == "":  # a continuation line: read with the line that began its directive
            conditional[n] = of_a_conditional
            governed[n] = any(stack)
            continue
        if directive is not None:
            of_a_conditional = True
            m = COND_OPEN.match(directive)
            if m:
                stack.append(names_in(macros, m.group(2)))
                branches.append((reader.snapshot(), None))
                conditional[n] = True
                continue
            m = COND_ELIF.match(directive)
            if m:
                if stack:
                    # `#else` keeps the governing state of its `#if`; `#elif` may add a macro.
                    if m.group(1) != "else" and names_in(macros, m.group(2)):
                        stack[-1] = True
                    began, first = branches[-1]
                    if first is None:
                        branches[-1] = (began, reader.snapshot())
                    reader.restore(began)  # each branch is read from the scope its #if began in
                conditional[n] = True
                continue
            if COND_CLOSE.match(directive):
                if stack:
                    stack.pop()
                    began, first = branches.pop()
                    if first is not None:
                        reader.restore(first)  # ... and what follows from what the first branch left
                conditional[n] = True
                continue
            of_a_conditional = False
            governed[n] = any(stack)
            # A file included at class scope declares members there: the directive is no code the reader follows
            if governed[n] and INCLUDE.match(directive) and reader.stack[-1].kind == "class":
                included.add(n)
            # ... and one in an enumeration's body supplies enumerators (review 1284-20-D, m4)
            if governed[n] and INCLUDE.match(directive) and reader.stack[-1].kind == "enum":
                enumerated.append(n)
            # A macro the conditional defines may CARRY the declaration rules 2 and 3 refuse: its replacement is
            # read as the line it will be (`#define QB_ID_DECL using id_type = std::uint16_t`, whole: a replacement
            # written over several lines is one text here)
            m = DEFINE.match(directive)
            if governed[n] and m and carried_by(replacement(m.group(2))):
                carrying[n] = carried_by(replacement(m.group(2)))
            continue
        governed[n] = any(stack)
        class_scope[n] = reader.stack[-1].kind == "class"
        # a run of blanks is fed as one, and none at the line's start: a blank behind a blank, or behind the line feed
        # that ended the line before, adds nothing to what the reader holds (Reader.feed())
        for ch in BLANKS.sub(" ", line).lstrip(" "):
            reader.feed(ch, n, governed[n])
        reader.feed("\n", n, governed[n])
    if len(reader.stack) == 1:
        if reader.stack[0].paren and not reader.unclosed:
            reader.unclosed = True  # the header ends with a parenthesis or a bracket open (rule 10's twin)
            reader.lost_at = reader.lost_at or len(code)
        reader.end_declaration(reader.stack[0])  # what the header's end leaves with no `;`
    followed = len(reader.stack) == 1 and not reader.underflow and not reader.unread and not reader.unclosed

    # `// abi-lint: allow <reason>`: the lines it stands on, each exempting the findings OF THAT LINE alone -- it changes
    # nothing of how a brace is read (review 1284-20-F, m1: on a decorated class head's line it read the class as a
    # function, and a whole body went unread) --; `exempting`: those it exempted a finding of
    allows = {n: r for n in range(1, len(raw) + 1) if "abi-lint" in raw[n - 1] for r in (reason_of(ALLOW, n),)
              if r is not None}
    exempting: set[int] = set()

    def allowed(n: int) -> bool:
        """Whether line `n` is exempted: `// abi-lint: allow` with its reason stands on it (a bare marker is an error
        of its own, below, and exempts nothing)."""
        return bool(allows.get(n))

    findings: dict[int, str] = {}
    for n in range(1, len(code) + 1):
        if not governed[n] or conditional[n]:
            continue
        # a directive is read whole, its continuation lines spliced to it: `#pragma \` / `pack(push, 1)` is the pragma
        # (review 1284-20-F, d4: rule 1 read a physical line at a time)
        line = spliced[n - 1] or code[n - 1]
        if not line.strip():
            continue
        # Order matters: the first matching rule names the finding, so the most specific diagnosis (alignment) is
        # tested before the more general ones. `class alignas(128) X {` satisfies both the alignment rule and the
        # type-definition rule; "alignment" is the useful message.
        pragma = PACK_PRAGMA.search(line) or any(
            not in_comment(n, m.start()) for m in PRAGMA_STRING.finditer(raw[n - 1]))
        if alignment(line) or pragma:
            findings[n] = RULE_ALIGNMENT
        elif n in included:
            findings[n] = RULE_INCLUDE
        elif n in carrying:
            findings[n] = RULE_ALIAS if carrying[n] == "alias" else RULE_TYPE
        elif is_alias(line):
            findings[n] = RULE_ALIAS
        elif TYPE_RE.search(line):
            findings[n] = RULE_TYPE
        elif not (followed and class_scope[n]) and SHAPE_RE.search(line):
            findings[n] = RULE_MEMBER
        if n in findings and allowed(n):
            del findings[n]
            exempting.add(n)
    def printed(at: int, lines: tuple[int, ...]) -> int:
        """The line a declaration's finding is printed on: of the lines the conditional governs, up to the one that
        holds its `=`, the last that holds a name outside every group, an access specifier, an attribute, a word in
        capitals and a macro's call -- the declarator's; failing one, the last that holds a macro's call
        (`DEP_FIELD(int, debug_x)`). Never a line that only precedes it (`private:`, `[[maybe_unused]]`,
        `DEP_DISALLOW_COPY(debug_box)`: review 1284-20-G, m2), nor one that holds only a group's arguments."""
        own = [n for n in lines if 0 < n <= len(code)]
        if len(own) < 2:
            return at
        named: list[int] = []
        called: list[int] = []
        depth = 0
        for n in own:
            line = code[n - 1]
            toks = DECLARATOR_TOKEN.findall(line)
            holds = False
            for k, tok in enumerate(toks):
                if tok in "([":
                    depth += 1
                elif tok in ")]":
                    depth = max(0, depth - 1)
                elif depth == 0 and IDENT.fullmatch(tok):
                    after = toks[k + 1] if k + 1 < len(toks) else ""
                    if tok in ("public", "private", "protected") and after == ":":
                        continue
                    if re.fullmatch(r"[A-Z][A-Z0-9_]*", tok) or tok in (
                            "__attribute__", "__attribute", "__declspec", "_declspec", "alignas", "_Alignas"):
                        if after == "(":
                            called.append(n)
                        continue
                    holds = True
            if holds:
                named.append(n)
            if re.search(r"(?<![=!<>])=(?!=)", line):
                break
        return named[-1] if named else called[-1] if called else at

    if followed:
        for at, rule, lines in reader.found:
            if any(n in findings for n in lines):
                continue
            # printed on its declarator's line, and exempted by the annotation on THAT line alone: one on a line that
            # only precedes it, or on another of its lines, answers for nothing it does not show (review 1284-20-G, m2)
            at = printed(at, lines)
            if not 0 < at <= len(raw):
                continue
            if allowed(at):
                exempting.add(at)
                continue
            findings[at] = rule
    # The enumerator rule, LAST: one finding a line, the annotation on it exempting it -- and an enumeration whose
    # keyword's line the conditional governs is the whole of the rule that refuses that line (rule 3, rule 2: the
    # definition), or of the annotation that exempts it: its enumerators are not said again. Where no rule reads that
    # line -- a keyword behind a macro in capitals in a function's body --, they are (review 1284-20-E, d1: the first
    # line of the declaration's buffer was asked, at the brace, and a governed `case` label or macro's call before the
    # keyword hid every enumerator behind it)
    # Every line strictly between an enumeration's two braces is its body's: one the conditional governs is an
    # enumerator's line wherever it stands -- inside the braces of a value (`a = int{` / the conditional / `},`: they
    # open a scope of their own), or in a later branch of any conditional, whose reading the `#endif` puts back -- and
    # so is one that names a derived macro (an X-macro in the `#else` of a platform conditional): review 1284-20-F, d4.
    # A directive is none (an `#include` is `enumerated`'s); the lines of the two braces are read as the reader read
    # them (the enumeration's own text alone: review 1284-20-E, m2)
    body: list[int] = []
    for first, last in (reader.enum_spans if followed else []):
        for k in range(first + 1, last):
            if spliced[k - 1] is None and code[k - 1].strip() and (governed[k] or (derived and names_in(derived, code[k - 1]))):
                body.append(k)
    # Each enumerator's line is its own: it is exempted by the annotation on IT, never by one on the keyword's line
    # (that exempts the keyword line's own finding) -- a line under NO conditional that names a derived macro least of
    # all (review 1284-20-G, m1: the keyword's annotation exempted enumerators under its conditional and under none,
    # and the run counted none of them)
    for n in sorted(set((reader.enumerators if followed else []) + enumerated + body)):
        if not 0 < n <= len(raw) or n in findings:
            continue
        if allowed(n):
            exempting.add(n)
            continue
        findings[n] = RULE_ENUMERATOR
    # A header whose braces the reader lost is read by the first version's shape rule alone -- the blind spot the
    # structural rules closed, back for one file: an error, unless a line of the header says why
    # (`// abi-lint: unfollowed <reason>`); and that line is an error on a header that IS followed.
    said = [(n, reason_of(UNFOLLOWED, n)) for n in range(1, len(raw) + 1) if "abi-lint" in raw[n - 1]]
    marks = [(n, r) for n, r in said if r is not None]
    for n, reason in marks:
        if not reason:
            findings[n] = RULE_UNFOLLOWED_NO_REASON
        elif followed:
            findings[n] = RULE_FOLLOWED
    if not followed and not marks:
        at = reader.lost_at or len(raw) or 1
        findings.setdefault(min(at, max(len(raw), 1)), RULE_UNFOLLOWED)
    lines_of = [0]
    for line in code:
        lines_of.append(lines_of[-1] + len(line) + 1)
    for offset in debug_selects(text):
        # the line of the hit, by bisection (a scan of every line for each hit: review 1284-20-D, d3)
        n = min(bisect.bisect_right(lines_of, offset), len(lines_of) - 1)
        if n in findings:
            continue
        if allowed(n):
            exempting.add(n)
            continue
        findings[n] = RULE_DEBUG
    # a bare marker is an error on ANY line (review 1284-20-F, d2: on a line no conditional governs it was read as no
    # marker, silently): the reason is what the exemption is
    for n, reason in allows.items():
        if not reason:
            findings[n] = RULE_NO_REASON
    if annotations is not None:
        annotations.extend((n, reason, n in exempting) for n, reason in sorted(allows.items()) if reason)
    return [(n, findings[n], raw[n - 1].strip()) for n in sorted(findings)], followed


def main(argv: list[str]) -> int:
    roots = argv[1:] or ["src"]
    files: list[str] = []
    for root in roots:
        if os.path.isfile(root):
            files.append(root)
            continue
        if not os.path.isdir(root):
            print("check-abi-macro-split: no such path: %s" % root, file=sys.stderr)
            return 2
        for dirpath, _dirnames, filenames in os.walk(root):
            for name in filenames:
                if not name.endswith(HEADER_SUFFIXES):
                    continue
                path = os.path.join(dirpath, name)
                probe = "/" + path.replace(os.sep, "/").lstrip("./") + "/"
                if any(part in probe for part in EXCLUDED_PARTS):
                    continue
                files.append(path)

    if not files:
        print("check-abi-macro-split: no headers found under %s" % ", ".join(roots),
              file=sys.stderr)
        return 2

    files = sorted(files)
    derived, aligned, defined, carried = defined_names(files)
    total = 0
    unfollowed: list[str] = []
    rules: set[str] = set()
    exempted = idle = 0
    for path in files:
        notes: list[tuple[int, str, bool]] = []
        found, followed = scan(path, derived, aligned, defined, carried, notes)
        if not followed:
            unfollowed.append(path)
        for lineno, rule, text in found:
            total += 1
            rules.add(rule)
            print("%s:%d: error: %s" % (path, lineno, rule))
            print("    %s" % text)
        # every annotation, at every run: what it exempts is said where it stands (review 1284-20-F, m1)
        for lineno, reason, used in notes:
            exempted += used
            idle += not used
            said = ("the findings printed for this line are exempted" if used
                    else "nothing printed for this line is exempted")
            print("%s:%d: note: %s by `// abi-lint: allow %s`" % (path, lineno, said, reason))
    for path in unfollowed:
        print("%s: note: its braces were not followed -- the shape rule alone read its declarations: a member with an "
              "initializer, a base, a virtual function, an enumerator under a build-mode conditional are NOT seen in "
              "it" % path)
    counted = ("%d line(s) exempted by `// abi-lint: allow <reason>`, %d annotation(s) exempting nothing (each a note "
               "above)" % (exempted, idle))

    if total:
        print()
        print("check-abi-macro-split: %d finding(s) in %d header(s); %s." % (total, len(files), counted))
        print("A build-mode macro (%s) must never select a type, a member or an alignment in a"
              % ", ".join(BUILD_MODE_MACROS))
        print("shipped header: a consumer's NDEBUG comes from its own CMAKE_BUILD_TYPE and is")
        print("not required to match the one qb was compiled with, so the two disagree about")
        print("memory layout with no diagnostic. Pick one representation for all build modes.")
        if rules - {RULE_UNFOLLOWED, RULE_NO_REASON, RULE_UNFOLLOWED_NO_REASON, RULE_FOLLOWED}:
            print("A refused LINE that provably changes no layout: annotate the line the finding is printed")
            print("on, `// abi-lint: allow <reason>` -- it exempts the findings printed for that line,")
            print("nothing else, and every run lists it.")
        if RULE_UNFOLLOWED in rules:
            print("`braces not followed` is no line's finding, and no `allow` answers it: balance the braces,")
            print("parentheses and brackets, or say why on a line of the header, `// abi-lint: unfollowed")
            print("<reason>` -- the structural rules are then off for that whole header, and every run says so.")
        if rules & {RULE_NO_REASON, RULE_UNFOLLOWED_NO_REASON}:
            print("A marker with no reason exempts nothing and is an error of its own: write the reason.")
        return 1

    print("check-abi-macro-split: OK — %d header(s) scanned (%d followed brace by brace), %s; no build-mode macro "
          "selects a type, member or alignment in what this reader reads -- a constant derived from a build-mode macro "
          "is the compiled layout check's." % (len(files), len(files) - len(unfollowed), counted))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
