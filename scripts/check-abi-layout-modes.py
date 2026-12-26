#!/usr/bin/env python3
"""check-abi-layout-modes.py -- the compiled oracle: no build-mode macro changes a record's layout.

WHY THIS EXISTS
---------------
qb's headers must not change a class's LAYOUT with a build-mode macro (`NDEBUG`, `_DEBUG`, `DEBUG`): a
library compiled in one mode and a consumer in another then disagree on every object that crosses between
them -- the 2026-08 `qb::Event::id_type` split moved `Event::dest` from byte 8 to byte 16. `NDEBUG` is no part
of a library's identity: a consumer sets it from its own `CMAKE_BUILD_TYPE`, and nothing makes it agree with
how the installed archive was built.

`check-abi-macro-split.py` reads the headers' TEXT: it refuses each line a build-mode conditional compiles unless a
reason is pinned to it, and, with no reason possible, a value returned, a pragma, an include, a `#line` or
`__COUNTER__` under one. A reader of text is not a compiler, and what a line selects through other code it does not
follow -- a default template argument that follows the mode through what an `assert` does in a constant expression
(`constexpr bool checked() { int n = 0; assert(++n); return n != 0; }`: true where it runs, false under `NDEBUG`,
on macOS and over glibc alike) has no line under a conditional: this script's uses hold it
(`--default-arguments`, below). This script asks the
compiler. It compiles ONE translation unit of the given headers once per build mode and compares the layout
clang computed for every record, record by record, and the underlying type of every enumeration a record of
every mode holds by value as a member, whatever its spelling. It is the authority for the layouts the TU lays
out -- the reach is measured, below, not assumed: a class template has no layout until a specialization of it is
laid out --; the text reader stays the early warning, line-precise, for what no layout shows (below) -- and it
skips the vendored headers (`/vendor/`), which only this script reads, through the headers that include them.

HOW IT READS
------------
Seven modes, each a build, each with the other build-mode macros undefined -- `NDEBUG`,
`_DEBUG`, `DEBUG`:

    mode           flags              stands for
    release        -DNDEBUG -O2       CMake's Release (-O3 defines the macros -O2 does) and RelWithDebInfo
    plain          -O0                CMake's Debug
    Os             -DNDEBUG -Os       CMake's MinSizeRel
    O2             -O2                an optimized build without NDEBUG
    _DEBUG         -D_DEBUG -O0       a consumer's own macro, as Windows Debug builds have it
    DEBUG          -DDEBUG -O0        a consumer's own macro, as Xcode's Debug configuration has it
    _DEBUG+DEBUG   -D_DEBUG -DDEBUG   both, at -O0

 The optimizer's level is a build mode too:
GCC and Clang define `__OPTIMIZE__` from `-O1` on, `__OPTIMIZE_SIZE__` at `-Os` and `__NO_INLINE__` at
`-O0`, from the consumer's `-O` -- its `CMAKE_BUILD_TYPE` --, and CMake's optimized configurations define `NDEBUG` with
them: `NDEBUG` alone shows between release and O2, the level alone between plain and O2, `__OPTIMIZE_SIZE__` alone
between release and Os, and a width the two select together between release and plain. No mode defines an optimizer's
macro by hand: the level is given, after the caller's flags, and what the compiler then predefines in each mode is
read first (`-dM -E` of an empty unit, the caller's flags and the mode's): the control expects that (THE POSITIVE
CONTROL), and a mode whose build-mode macros are not the mode's fails the run. With `--body-floor` the first compile
dumps the AST too (THE REACH). Each mode runs

    <compiler> <flags> -D.../-U... -O... -fsyntax-only -w -Xclang -fdump-record-layouts-complete
               -Xclang -fdump-record-layouts-canonical -x c++ -

on a TU of `#include <header>` lines, and clang prints the layout of every complete record of the TU: its
size, data size and alignment, every base and every member at its offset with its CANONICAL type -- an alias
printed as the type it names, so a member whose alias widens prints another type even where the next
member's alignment absorbs the width -- and the layouts of the bases and members held by value inside it. A
record is keyed by its name as clang prints it, template arguments included (`struct std::array<int, 5>`),
a lambda's closure by its place (`class (lambda at qb/io/async/listener.h:<line>:<column>)`), the path of a place
normalised (`qb/io/async/../system/sys__socket.h` is `qb/io/system/sys__socket.h`: a header is one place
whichever spelling a mode entered it by first). clang prints a function's local class without its function
(`struct Busy`), and a closure of a function template once per instantiation under one place: such a key
names several records, and holds their layouts as a multiset.

An enumeration prints by its name alone (`enum qb::level l`, `qb::state_t s` for one a typedef names), its
underlying type nowhere: a second compile per mode appends a PROBE for every member of a record present in
every mode whose type may be an enumeration -- not a builtin type, a record, a pointer, a reference, a function --
that takes the type from the MEMBER: `template std::size_t qb_abi_member_probe<7, decltype(qb::route::kind)>();`,
its cv-qualifiers and array extents taken off, instantiates `qb_abi_enum_probe<E>` -- a record of the
underlying type, the enumeration and a `char` -- when the type is an enumeration (`std::is_enum_v`), and
nothing otherwise. A const or volatile member, an enumeration a typedef names and an unnamed one are probed
alike; explicit instantiation names a private member too; the members of an anonymous union or structure are
the record's own, and those of a member of an unnamed type are reached through its name (`state.kind`). A
member whose type has a spelling is probed by it as well (`qb_abi_member_probe<8, enum qb::level>`) -- the
only probe of a closure's capture or a local class's member, whose record C++ cannot name, and the one that
reaches a local class's member when a structure of the global namespace has its name and a member of the
same name (the two print alike, `struct Busy`). A probe is trusted only for the record it names, and four rules
say what that covers. (1) A SPELLING that names several records in some mode -- a key of several layouts, or keys
of one spelling (`struct`, `class`, `union` of one name: a local class named as a structure, a class or a union of
the global namespace) -- makes no probe: neither through it nor of a type spelled in its scope. (2) A probe whose
second compile ADDS a layout under a key the first compile has named a stand-in its own spelling declared --
`slot<struct key2>` at namespace scope declares `::key2`, and `slot<key2>` then prints like the local key's
specialization --: every probe through that spelling is dropped. (3) A member printed `enum ...` is probed only
when the second compile holds that enumeration's probe, `qb_abi_enum_probe<enum ...>`, in every mode: an alias or
a namespace of a local class's name compiles the spelling for another entity, which is no enumeration of that
name. (4) Every probe lays out `qb_abi_member_seen<N, T>` too, keyed by its index and the type T it measured (cv and
extents off), and counts for a member only when T prints, in every mode, as the member's type does: a typedef-named
enumeration of a local class, printed without `enum`, behind an alias, a namespace or an enumeration of the local
class's name is measured as the other entity's type, and that probe does not count; the
`qb_abi_member_seen` records are instruments, out of the compare. A member no probe then reaches is NOT PROBED. An
enumeration held through `_Atomic(E)` (libc++'s
`std::atomic<E>`) is probed by E's spelling; an unnamed bit-field holds nothing and is no member. A type is read
through the scopes clang prints it with: an anonymous namespace (`qb::(anonymous namespace)::e`) and, from clang 22,
the function that declares a local class (`qb::f(int)::holder::e`, which Apple clang 21 prints `holder::e`) --
`operator==`, `operator[]` and a conversion function among them -- are scopes, not a function's type; whatever
scopes a type is printed through, printed `enum ...` or by a typedef's name, an operator's own name is a scope's
(`operator*`, `&`, `&&`, `->*`, `*=`, `&=`, a conversion to a pointer, a reference or a function pointer: its `*`,
`&` and parentheses are no declarator) and only what follows its last `::` is read for a declarator (a pointer, a
reference, a function). A builtin type whose name is a keyword (`int`, `__int128`,
`_Float16`) is no enumeration and is never probed; one that clang prints by a name a program may declare too --
`nullptr_t`, which libstdc++ declares in `std` alone, `__mfp8`, and `char8_t`, a keyword from C++20 only (under
C++17 or `-fno-char8_t` a program may name a type so) -- is probed by its spelling first, and taken for the builtin
only when that probe does not compile. A probe that does not compile is dropped and the second compile runs again.
A member none of whose probes compiles and holds is NOT PROBED, and that fails the run -- the safe side: an
enumeration whose name C++ cannot spell at namespace scope, one a function or its local class declares, one of a
class template's specialization keyed by a local class or a closure. Its way out, which the failure says: declare
the enumeration where C++ can name it -- out of the function, out of the class template, an alias left in the class
(as `tcp::connector`'s phase is, `qb::io::async::detail::connector_phase`) --, or, for an enumeration whose
definition reads the template's parameter, the KEY out of the function. The probe is compared as any record: its
underlying type -- its size and its signedness (`signed char` against `unsigned char`) --, alignment, mode against
mode. The probes need C++17.

THE REACH
---------
A template's body has no layout until a record made from it is laid out, and a project's headers make few of theirs.
`--instantiations HEADER` is included after the tree's headers and lays the others out with stub arguments declared at
namespace scope: a `sizeof` of a specialization, of one whose arguments select a partial specialization, an explicit
instantiation of a member class or of a member template's specialization (`template struct qb::batcher<int>::state;`,
private ones too) -- qb's is `tests/core/unit/build-contracts/abi-layout/instantiations.h`; it needs the census (a
usage error without it). `--body-floor N` turns the CENSUS on, and it is the compiler's: the first compile of every
mode dumps, after the layouts, clang's AST -- in six modes of the declarations whose qualified name holds the first
`--namespace` (`-Xclang -ast-dump -Xclang -ast-dump-filter=qb`), in the release mode (WHOLE_MODE) of the WHOLE unit --,
and the census reads in them every BODY of the tree's headers, whatever its namespace (qb's type_traits.h's public
macros write fifteen class templates in the global namespace: read in the whole dump, of the release mode alone) -- the
headers the TU includes from `--include-root`, less what `--exclude` takes out -- that
becomes a record only by instantiation: a class template's definition, a partial specialization, a member template, a
member class of one of these at any depth, defined in its class or out of it (`template <class T> struct outer<T>::inner
{...};`, its `parent 0x..` a body), an explicit specialization written in a class template (a MEMBER SPECIALIZATION, a
record once its class is made), and a LOCAL CLASS of a templated function -- a function template's, a member
function's of a class template, defined in its class or out of it (a function's `parent 0x..` is read as a record's:
printed at namespace level, its class is its scope), a variable template's initializer's, a lambda's in them -- a
generic lambda's too, whose call operator is a function template, and a default member initializer's, whose closure's
class clang prints as a member of the class as well (one class however often clang prints it: the same node printed
again is the body first read, by its address) --: one entity across the program's translation units, as its inline
function is, and a coroutine's frame
holds its awaiters (a width planted in one passed both guards) --, laid out by a use of its function in
the instantiation header; what the body declares in that mode -- a non-static data
member (a bit-field is one), a base, a virtual function (written so, or an override), an alignment of its own --; and
the complete records the TU made from it. A place is not an identity: a body is its PLACE and
its QUALIFIED NAME together, one node of each mode's dump -- a second node of one mode with them both fails the run,
and the same node printed again is the same body, by its address, whatever name that print computes -- and a record
made from it carries that place and name (a
specialization's injected class name, which an explicit instantiation's own place does not) or names its node
(`instantiated_from 0x..`: a member class's, a local class's) --; a record under an instantiation is made only where
no function template's pattern stands between them (a generic lambda's call operator in an instantiated function, a
member function template of a specialization): there it is a dependent copy of its body, which its own line names, and
nothing is laid out until that template is made; across the modes it is its place and its name:
the place of its name (header, line, column: one body whichever spelling of its path a mode printed), or the first place
of its declaration where the name has none of the tree's (a name a macro pastes is spelled in clang's `<scratch space>`)
-- two bodies one macro writes with two names are two bodies; two nodes of one mode with one place and one name (one
macro writing a member class in a class template and in its partial specialization) are two bodies the census cannot
tell apart, and the run fails naming them. A word is read where clang prints that kind of word: a
flag before a record's class key, its name after it (`struct implicit definition` is a record named `implicit`), and a
namespace's name is the identifier its source holds at its place (`used`, `hidden` are names a header may give, and
flags of the dump). A body that declares one of the four in some mode can hold or order storage: it must be laid out in
every mode it is defined in, or the run fails naming its place, its kind, what it holds and what to add. A body that
declares none in any mode needs no layout -- the compiler's facts decide, never a reason someone wrote -- and is
counted; an explicit specialization at namespace scope is a class laid out as any. A body that holds storage and that no record can be
made from is listed, with that reason, in `--not-laid-out` (one a line, `<header>:<line> <qualified name> <digest> --
<reason>`): the census holds each entry to the tree, and an entry excuses the body it was written for and no other --
by its header, its qualified name (no identity: two overloads, a member function of a class template and of its
partial specialization give local classes of one name) and the DIGEST of that body's own lines, from its name's line
-- a local class's, from the line where the compiler begins its function's own declaration (the return type's, or a
GNU `__attribute__((...))` line's above it -- clang begins the node there, never at a `[[...]]` line; for a member
defined out of its class template, that template's head), which holds the condition around it -- to the end of
its definition's range as the compiler gives it, each line stripped (qb lists one local class,
`qb::VirtualCore::DefaultEventResolver::resolve()::destroy_on_exit`: VirtualCore.h from `resolve`'s return type to the
class's closing line). A function template's head, a requires-clause or an attribute written above that line is not in
it: an edit there adds or removes specializations of the function and moves no layout one already has. Moved, the
entry holds, its line information corrected in a note; edited or replaced, no body of that name has its digest and the
run fails, naming each with its digest -- whoever edits it re-reads the reason and writes the digest of the one it is
for. What a reason names outside those lines (a static_assert of the class, the types an argument can be, a function
template's head) the digest does not hold: an edit there fails the entry only where the unit then lays the body out.
One that
names no body holding storage fails the run, and so does one laid out in some mode, for the modes it is not: a
record IS made from it. The
bodies laid out in every mode they are defined in are held to `--body-floor`: a census that reads nothing fails. A
template's DEFAULT template argument chooses for its user. `--default-arguments FILE` holds this, whatever any layout
says: for every CLASS template and every ALIAS template of the tree that carries a default template argument in some
declaration (a template parameter's own `TemplateArgument` child in the dump; whatever the template holds or names),
the run fails when the specialization its use names with the defaulted arguments left out is not the same in every
mode, or where its use names a class, when that class's OWN record differs. One
line a template, `<header> <qualified name> <use> [<fact> ...]`: the header of its definition (or of its first
declaration), the template's qualified name, and the USE -- the template named with the arguments that have no
default, every default left out, written without a blank (`qb::ring_buffer<int,4>`, `qb::io::async::task<>`). No line
says its kind: the node tells a class template from an alias template, as C++ declares no two of one qualified name.
The run writes each use into the unit after the instantiation header, on the list's line -- `using u<line> = <use>;`,
the explicit instantiation of an empty function template of its own whose argument is the use
(`template void qb_abi_layout_use_u<line><u<line>>();`), and the use's size where it names a class (a constant of
`sizeof`, which completes the class -- an array of a class, its element; a class the unit cannot complete is refused
by the list's line, saying to list a use a consumer can hold by value, unless the line ends with the word
`incomplete`: the template has no definition for its defaults (an extension point a consumer defines), and the run
holds that the use is incomplete in every mode and its name one in every mode, the word on a use complete in some mode
refused -- it does not prove that no other use of the template is complete: the word is the author's) -- and an error
the use causes names the list's line, the
error's own or the note's that requires it where the error is at the template's line (a default that does not compile
for the use's argument). Each mode's AST dump says what the use writes: the template it names must be the line's, and
the arguments it writes as many as the template's parameters without a default -- both counted on the compiler's
nodes; a template with a parameter pack of any kind, read where clang prints it (` ...` after the parameter's depth
and index), is refused: how many arguments leave every default out cannot be told. What the use names is the
COMPILER'S NAME of it: the second compile dumps the uses' function templates alone as JSON, and the mangled name of
each instantiation (its `mangledName` field) is the specialization the use names, every argument resolved to any
depth -- a template-id, a template template argument, a value, a character, an alias seen through --, compared whole,
mode against mode (the name a record is printed by leaves out an argument equal to its default: never that). The
two compares hold two things. The NAME holds which specialization a consumer gets with every default left out: a
default that chooses another one in some mode is named, by the list's line with both. The LAYOUT holds the use's OWN
record: a use that names a class is laid out in every mode, its record compared like any -- a default whose name is
one in every mode while what it holds follows it (an alias template given as a template template argument, a
reference or a pointer to a constant, a policy's member, a named function object) is named by the record it lays out;
an array of a class lays the element out, its record compared the same way. Neither holds a record the default shapes
that the use reaches only through a pointer, a container or a member template (a member class held by pointer, a
node of a container, a member template's specialization: none is laid out by the use), an enumeration a use names
(named only: no probe of it), a use with no record (a function type, a pointer: its name alone compared), nor a
default whose name and layout are one while its BEHAVIOUR follows the mode -- outside a layout oracle. The bound of
those: where the build mode reaches such a value through a conditional line (`#ifdef NDEBUG`),
`check-abi-macro-split.py` refuses that line or wants its reason; where it reaches it through what an `assert` does in
a constant expression, no guard sees it unless a record of the unit lays it out. A specialization of any namespace is compared so, the alias templates of qb's tree that name `ska`'s
maps and sets as any; a CLASS template of a namespace the filtered dumps do not hold is refused, what its use writes
not read in the filtered modes. A default that holds a closure has one name whatever the closure does: refused, by its
line, saying to write it as a named type or a value, whose layout the record then holds (qb's tree holds none). The
run says how many uses it wrote, how many it laid out in every mode, how many it compared by their names and how many
named another specialization in some mode, demangled where llvm-cxxfilt or c++filt is found -- after it compared
them. A line may end with facts of the floors key, each as the key
spells it (`ssl=ON`; several: all must hold; no negation, no alternative -- a token that is no fact, a fact twice and
two facts of one field are refused): where they hold, the line is judged as any line; where they do not, it is not
judged (its use not written), the run saying how many lines and the facts that kept them out, and the template must
not be declared there (one the unit declares where its line is not judged is a template not listed).
scripts/abi-layout-floors.py fails on a line no configuration it measures judges. The run fails, too, where the
AST's set and the lines judged differ: a template of the set not listed (the line to add is said), a line that names
none (remove it), two templates of one qualified name each with a default (two chains of declarations: a line
cannot say which -- rename one; a template of that name without a default is no second). A VARIABLE template with a
default template argument is refused, by name: no list holds one (qb's tree declares none). A FUNCTION template's
default is not held: a function has no layout here, and a record it returns through its default is compared only where
a record of the unit lays that record out (one name, `make<int>`, whose return type follows the mode passes); the run
counts those of the tree -- never a member template's copy in a specialization, never a deduction guide the compiler makes -- and
asks no use of them. A run given no list says the defaults are not held there. The canary proves the readings on
every run: a class template declared only, and an alias template of a template of a namespace the filtered dumps do
not hold, each with a default that follows `NDEBUG`, each used -- the census must read one argument written of two
parameters, one defaulted, no pack, and two names of what each use names, one with NDEBUG and one without --, and a
class template with a default and a pack of each kind, types, values and templates, each read as having one; anything
else fails the run.
`--floors FILE` gives both floors from a table of MEASURES, one row a configuration (scripts/abi-layout-floors.py
measures every configuration CMake makes and prints the file): the row is the one of the configuration the COMPILER and
its standard library name, asked with the release mode's flags of a unit that includes `<version>`, never a build
system's idea of it -- the facts that move the measure: the standard (`__cplusplus`), whether QB_HAS_SSL,
QB_HAS_COMPRESSION and QB_WITH_LOGGING are defined, the jthread qb uses (`__cpp_lib_jthread`, unless
QB_COMPAT_FORCE_THREAD_FALLBACK) and the `expected` it uses (`__cpp_lib_expected`) --, printed with the measures. A
floor is a lower bound: the measure may stand above it (a sanitizer's build lays out one record more, and reads the
plain build's row). A configuration with no row is not checked -- the compare and the census give their own
verdicts -- and the run says so among its first lines and in its last: a JUnit document keeps the head of a passing
entry's output, `ctest -V` shows it whole, and a plain `ctest` shows nothing of a passing entry. Under
`--require-floors` it fails, naming the key and the command (qb's registration passes it where qb's option
QB_ABI_LAYOUT_REQUIRE_FLOORS is ON: the four clang rows of qb's cmake workflow -- clang 22 at C++20 and C++23, clang 19,
Apple clang on macOS --, which read the registered command back; the sanitize and sanitize-thread workflows build with
clang and leave it OFF). The cmake workflow's floors job measures the sixteen configurations on a push to `main` or
`develop` and on a pull request to either, and fails where a row moved, printing the file to commit. The
same AST says which specializations the instantiation header's stubs key -- a record it declares, in whatever
namespace (the whole dump holds them all; the filter's name once decided it), named in a template
argument, by its qualified name -- and which of them have a virtual function: each must be instantiated whole in the
header (`template class ...;`). A name is read past what clang prints around it: clang 23 prints a namespace the TU
names `referenced` before its name and every declaration's linkage after it; read as a name, the first made every
qualified name wrong -- the lines to add, and the stubs: a specialization not instantiated whole passed. So the census
proves its reader on every run, on the compiler that runs it: the script appends its own CANARY to every unit whose
census runs (`<first --namespace>::abi_layout_canary`, the instantiation header or none), entered as the tree's headers
are, first through another spelling of its path (`<dir>/spelled/../abi-layout-canary.h`: clang prints a header by
the spelling that entered it first, and a reader that placed a body by that spelling lost twelve of qb's bodies with
the canary read exactly) -- a class template in a
nested, an inline and an anonymous namespace, each of the four facts alone in a body of its own, a partial
specialization, a member class and a member template, each of those two defined in its class and out of it, a name a
macro pastes, one macro writing two bodies in two namespaces (one laid out, one not), a member function defined out
of its class template holding a local class and a closure, a local class of a lambda, an explicit specialization
written in its class template, one macro writing a member class in a class template and in its partial specialization
(which the census must say it cannot tell apart), class templates named `implicit`
and `definition` and a namespace named `used`, two stubs and a polymorphic specialization keyed by each, one
instantiated whole -- and the census must read every body exactly (place, name, spelling, kind, facts in every mode,
the modes it is laid out in) and no other of the canary's header, the stubs by their qualified names, and the stub
check must name the one specialization not whole; anything else fails the run, "the AST dump of <compiler> is not
read as expected (<what was read in place of what>): the census cannot be trusted" -- never a pass, never the skip.
The canary then leaves the figures and the compare.

THE DUMP'S GRAMMAR
------------------
clang's `-ast-dump` is not one node a line: a type is printed as written, and a type that holds a lambda (`decltype` of
one, a `noexcept`-specifier calling one) is written with the lambda's body, on several lines. The reader holds every
line to the dump's grammar: a node's line (its tree prefix -- `| ` or two blanks a level -- ending in `|-` or `` `- ``,
then the node's kind or `<<<NULL>>>`) where clang's tree can hold it -- at most one level below the node's line above
it, never after a node printed as its parent's last child at its level --, the root -- a node's kind and its address, where a root stands: the dump's first line, after a block's `Dumping
<name>:` line or the blank line after a block --, that `Dumping` line where a block begins (the dump's first line, after
the blank line, even one a raw string's quotes leave open took in) and the blank line; or a line that continues the node above while a quote that node's text opened is
open (a backslash escapes in every quote: `'\\''`, `'\\x00'`) -- joined to it, counted, and read as one line, the
words clang prints after a type that spans lines read with it. Any other line fails the run, by its number and its
text: a line that is no node's never pops a frame or adds a fact; a node's line the tree cannot hold fails it the same
way, on one line, naming the nearest node above it whose string clang prints raw. clang prints an attribute's string raw (a pragma's too): a quote escaped in its source ends it
there, and the line after is refused, by the header and the line of the attribute, saying to write the string without
the escaped quote or on one line. The quote is read only before a line that is no node's (none on qb's unit).

THE LISTING
-----------
The census is total over what one dump holds: besides the bodies, the WHOLE dump of the RELEASE mode is read for every
record definition placed in a header of the tree -- a class, a struct, a union, a closure's class, a partial or an
explicit specialization, wherever clang prints it and whatever stands above it -- and each node ends in exactly one
class, the run saying how many in each: a body the census judges (it holds storage: laid out in every mode it is
defined in, or listed); a body that holds no storage in any mode; a record made from a body; a closure's class
(`implicit ... definition` with `DefinitionData lambda`, wherever clang prints it: under its LambdaExpr, and as a
member of the namespace or the class that holds its declaration); a record of the TU the compiler laid out -- no
template the reader reads above it, placed by the name clang gives it, its layout in the release mode's dump: a closure
or an unnamed record by its place -- the place of its node, and the place in the name clang gives its type, `(lambda at
P)`, `(unnamed struct at P)`, the expansion's where a macro writes it --, a named record by its qualified name (its
arguments and its inline namespaces left out, as the layouts print it), a local class by its bare name, a member
class of a local class by the ONE name its compiler prints -- its local names (`outer::inner`, Apple clang 21 and LLVM
clang 19) or its whole name (LLVM clang 22 and 23: the function with its parameter types, a closure's call operator as
`(lambda)::operator()()`, no inline namespace -- `qb::f(int)::(lambda)::operator()()::outer::inner`), read every run
from the canary's own (a function with a parameter, in a lambda, in an inline namespace), never either; the reader's
name and the layout's are compared with every parameter list emptied, a closure's call operator taken out and the
inline namespaces left out, where the compiler prints a whole name; where it prints the local names, those are
compared as printed, and the run says which print placed it --; or
UNPLACED, which fails the run naming its place, its kind, its name, what the census looked for and what the dump holds
of that name. Two records that print one string cannot be placed -- a layout bears that string alone: two local classes
of the tree of one local name, or a local class and a record of namespace scope of any header that prints the same --:
the run names every one, saying which no template holds; rename that one. This is a refusal by design: every clang
prints a plain local class by its bare name, so a tree holding two local chains of one name fails on every compiler,
and nothing places a record by a name another record prints. A local namesake outside the tree (an excluded header's)
is not the tree's: the tree's one is placed. A closure's class is placed in its own class:
the run says how many closures the tree's headers define and how many the unit lays out. A closure no instantiation
makes has no layout to compare; a closure the unit lays out is compared as every record is -- one printed with no
namespace (`class (lambda at ...)`) is compared and not counted by the records floor -- and what it captures is a
record of its own. LIMITS: the listing is the release mode's dump -- a shape the reader does not know, defined under
another mode's arm alone, is listed nowhere; a class in the lambda of a `noexcept`-specifier is printed nowhere as a
node (no object of it leaves its operand); a body every token of which a macro of a header outside the tree writes (an
excluded or a vendored header) has no place of the tree -- clang prints spelling places only --, and is not listed.
The census's reading of bodies has run on Apple clang 21, LLVM clang 19, 22 and 23 (glibc's libstdc++ and libc++) and
the NDK's clang 18 for the AST alone; the listing and the grammar on Apple clang 21, LLVM clang 22 and 23 over libc++
and clang 22 over libstdc++; the uses' names on Apple clang 21, LLVM clang 22 and 23 over libc++; any other compiler
is held by the canary, not by a list.
A compiler may instantiate a virtual member with its class (clang 19 does, 22 does not): a stub that cannot
serve one then fails on every compiler, not on one CI row. The TU failing in a mode where the headers alone compile is
said as the uses' failure where it compiles without them (by the list's lines the compiler's words cite), as the
instantiation header's where it does not. A mode whose compile with the AST dump ends non-zero where its layouts alone
compile died in its AST's part, and that is never the headers' failure. A dump the compiler could not write (clang:
"IO failure on output stream: <why>", which clang 22 prints after its bug-report banner and a stack dump) fails the
run on every compiler, saying "no room" where the disk or a size limit refused it (ENOSPC, EDQUOT, EFBIG), the
compiler's words otherwise. Apple clang's dumper crash -- 21 printing an unsatisfied requirement with a return-type
constraint, which qbm-http instantiates in `tcp::connector`, saying "unable to execute command: Segmentation fault" or
"failed due to signal" (measured; clang 22 and 23 do not crash there) -- is the one SKIP: the layouts are compiled
again without the dump and compared as ever -- a difference fails the run, exit 1 -- and a clean compare ends
SKIPPED, exit 77, naming the compiler and its version, what it said, the last nodes it printed, and what runs the
census (LLVM clang 22 or later). Any other compiler's dying AST compile FAILS the run, exit 1, naming what it said:
the census must run there. CTest counts a skip as passed: qb's workflow holds the oracle's nine
entries (the compare and the self-test's eight shards) executed and not skipped on its clang rows. Its cost, measured on qb's unit before it was written (the
three compilers here, the release mode): a filtered dump is 53 MB, the whole one about 400 MB (531 MB on qbm-http's
unit), the whole one adding 1.2 to 1.6 s to that mode's compile and about 6 s of reading. Each dump is read as a stream
in the run's own thread as its compile ends, the other modes compiling meanwhile, and removed once read: at most
`--jobs` dumps are on the disk at once -- the temporary directory holds about 720 MB at peak for qb's entry with seven
compiles at once, 1.2 GB for qbm-http's. The reader's memory stays near 50 MB. The run prints the AST's lines.
Two readings of one mode agree: a body of the first namespace is read the same from a `Dumping` block (its root given
the scope its name holds) and from the whole unit (nested under its namespaces), keyed by its place and qualified name,
a declaration a filtered dump prints twice read twice into the same body -- measured on qb's unit (the release mode's
261 bodies of `qb`, the three compilers, identical) and held by the self-test, one tree read with the release mode
whole and then with the plain mode whole, every body of the first namespace the same, mode by mode.

The flags are the caller's -- a target's include directories, definitions and options -- and each mode's
own `-D`/`-U` of the three macros and its `-O` come after them: the `-DNDEBUG` of CMake's Release flags is undone
in every mode but release, its `-O3` in every mode. `-w` comes after them too: a warning is no layout, and under it
`-Werror`, `-Werror=...` and `-pedantic-errors` fail nothing (measured). Several `-arch` (an Apple universal build):
the driver reads the TU from stdin for the first architecture only, so the run is made once per
architecture, each with its own control, and fails when one does.

WHAT IS A FINDING
-----------------
  * A record present in every mode whose layouts differ -- whoever owns it: qb's own, a vendored library's
    (`uuids::uuid` is the public `qb::uuid`, returned by value from the library; nanolog's `NanoLogLine` is
    built inline by `QB_LOG_*` in the consumer and read by the library), the standard library's, a C
    structure, a local class or a lambda's closure of an inline function (a static of one is one object per
    program). A record of another namespace is named with the records that hold it by value -- as a base or
    a member, const or not, an array of it, at any depth --, and an enumeration's probe with the records
    that hold the enumeration. Under a key that names several records, the layouts differ when two modes
    each hold a layout the other holds fewer of -- a record changed; some modes holding MORE records, every
    record of the others among them (a debug-only copy of a closure, an instantiation of their own), is no
    difference: it is counted.
  * A record of a project namespace (`--namespace`; qb's call names `qb`, `nanolog`, `ska` and `uuids` --
    every namespace qb and the three qbm modules declare is `qb` or nested in it, and the three others are
    the vendored libraries qb ships) whose OWN name -- its keyword and template arguments taken off -- is in
    one of them, and that exists in some modes only: a shipped header declares a type in one build mode
    alone. So is a specialization of one of their templates that exists in some modes only, whatever the
    other modes hold: a mode may SELECT it (a static or an inline variable of the type a mode chooses, one
    object per program of two layouts -- whether or not the other mode's choice exists anyway), or only those
    modes instantiate it (an `assert`, a function body that names it): the run cannot tell the two apart, and
    takes the safe side. That is the price of the second, and the finding says its way out: instantiate in
    every mode, outside the conditional, each record it names -- `static_assert(sizeof(qb::checked<long>) != 0,
    "...");`, one a record (a nested `promise_type` is a record of its own) -- and it is compared like any
    record. A closure or a local class that a specialization's member initializer declares
    (`qb::keyed<long>::(lambda at ...)`) is a record of a project namespace by its name too: its way out is the
    object, `static_assert(sizeof(qb::keyed<long>{}) != 0, "...")`, which instantiates the initializers. The
    self-test runs the four. Closures and local classes of a function, which have no name of a project
    namespace, are not under this rule (counted, above).
  * A member of a record of every mode that may be an enumeration and that no probe reaches (above): an
    enumeration not compared is not passed.
  * Counted, not reported: a record of another namespace that exists in some modes only -- the standard
    library instantiates traits in some modes alone (assert's machinery, the optimizer's: traits and sequences and
    closures of the library, `std::__is_val_expr<class std::shared_ptr<class qb::CircuitBreaker> >` among them, the
    run saying how many); a record one mode
    never has holds no object of the other mode's -- and a key some modes hold more records under (above).

WHAT IT DOES NOT SEE
--------------------
  * a VTABLE is NOT compared: clang lays one out only when code generation needs it. Measured on qb's
    five umbrella headers (a TU with 205 dynamic records, 42 of them in `qb::`): `-Xclang
    -fdump-vtable-layouts` dumps none under `-fsyntax-only`, 7 under `-emit-llvm` and 128 under `-emit-llvm
    -femit-all-decls` -- 36 of them for a class of `qb::`, not every one, in 2.7 times the time. A virtual
    function added under a conditional to a class that has no other one adds the vtable pointer, a layout,
    and is seen; one added to a class that already has a vtable moves no byte of the record and is not:
    `check-abi-macro-split.py` refuses each line a build-mode conditional compiles unless a reason is pinned to it,
    and, with no reason possible, a value returned, a pragma, an include, a `#line` or `__COUNTER__` under one, in
    qb's own headers; nothing guards it in the vendored ones;
  * a body outside the first `--namespace` that only another mode's preprocessor arm defines: the whole dump is one
    mode's (qb's tree has none -- the bodies outside `qb` of the release and the plain modes' whole dumps are the same
    sixteen, counted by hand); a CLOSURE of templated code that no instantiation makes: placed as a closure's class,
    the run saying how many the tree's headers define and how many the unit lays out, never a body -- its type has no
    name an instantiation header can spell and only an instantiation of its function makes it (one the TU makes is a
    record compared as any): what
    that leaves unguarded is a capture whose type a constant derived from the build-mode macros selects, in a function
    no TU of the run instantiates; a vendored library's bodies, whose headers are not the tree's; without
    `--body-floor`, any body no record is made from; and a width a template's ARGUMENT selects in a specialization no TU
    lays out -- the census asks for a record of each body, not of each argument. A class or an alias template's
    default is held by `--default-arguments`, a variable template's refused, above; a FUNCTION template's is not held
    (a function has no layout here: a record its default makes it return is compared only where the unit lays it
    out); a default that holds a closure is refused, its name one whatever the closure does; a listed use's record
    is laid out, not what the default shapes behind a pointer, a container or a member template of it, nor an
    enumeration a use names; a listed use that names no class has its name alone compared; and a default whose name
    and layout are one while its behaviour follows the mode is no layout's -- each held, where the mode reaches it
    through a conditional line, by `check-abi-macro-split.py`;
  * a probe through a spelling that names one entity in the probe and another in the record (rule 3) when both
    are enumerations of one printed name -- a namesake enumeration of the global namespace and the local class's:
    the probe holds, of the other one; a typedef a FUNCTION declares of a builtin's name (`nullptr_t`,
    `char8_t`): the probe of the name compiles for the global one, or for none;
  * an enumeration that no record of every mode holds by value as a member: one held through a pointer, a
    reference or a heap container -- a `std::vector<E>`'s element, whose stride follows the mode --, one a
    static member or a function's parameter has (a `std::array<E, N>`, a `std::optional<E>`, a `std::pair`, a
    `std::atomic<E>` hold it by value and are seen);
  * an enumerator's VALUE: an enumerator declared under a conditional renumbers the ones after it and moves no
    byte (`enum class state : std::uint8_t { running, #ifndef NDEBUG checking, #endif stopped }`): no layout
    shows it, and this script leaves it to the reader of the text;
  * under a key that names several records (a local class's name, a closure's place): some modes holding a
    record of a layout the others have none of while every record of the others is among theirs -- the
    debug-only `qb::io::async::task<short>` brings a `final_awaiter` of its own -- is taken for an
    instantiation of those modes, not a change; and records that trade their exact layouts between modes, or
    any permutation of them, compare equal;
  * a closure or a local class that a mode selects from two places of a function's code: each exists in some
    modes only, as a record of another namespace, and is counted; the type of a static or an inline variable
    that a mode selects among a template of another namespace's specializations (`std::array<tick_t, 4>`) or
    among builtin types;
  * per contra, a specialization of a project template that only a function body or an `assert` of some modes
    instantiates is named, though no object of it crosses a build (the price above): the finding says what it
    saw, "exists in some modes only", and that a selection and an instantiation look alike;
  * a header that is not in the TU, a combination of macros that is none of the seven modes (`NDEBUG` with
    `DEBUG`, `NDEBUG` at `-O0`, `_DEBUG` or `DEBUG` optimized, `-Os` without `NDEBUG`: none is one of CMake's four
    configurations), and a layout chosen by anything but the three macros and the optimizer's level (`-O1` and
    `-O3` define what `-O2` does; `-Og`, `-Oz` and `-ffast-math`'s macros are not compiled) -- the configuration's
    capabilities (`QB_HAS_SSL`, ...) are the ABI fingerprint's axes; and, on a build whose flags define an
    optimizer's macro at every level (`-fno-inline`), a layout that macro alone selects (said not testable);
  * what is no layout: a function's signature or body (`assert`), a static member, an inline variable of a
    type that is the same in every mode;
  * a string literal written to imitate the compiler's own lines: `dump_lines` and `read_ast` read its TEXT AST
    dump line by line (`parse_dump` its layouts), and clang prints an attribute's string raw, so the text after a line
    break in it that begins with a node's mark (`|-`, `` `- ``, a flag in backticks) at a depth the tree holds there
    -- at most one level below the line above, not a sibling after a last child -- is read as a node's line, whatever
    blanks or bars stand before the mark (a child of the attribute, say), and one at another depth is refused; for a
    declaration of the first namespace the filtered blocks meet it at several depths and refuse it in one of them. A
    `Dumping ` text is joined, never a block's head; this script is a guard against drift, not against its own
    author.

THE POSITIVE CONTROL
--------------------
Before the headers, every run compiles a planted fixture in the same seven modes, with the same compiler and
flags, through the same two compiles and the same compare. For each of the three macros, of three conditionals on
the optimizer's macros (`#ifndef __OPTIMIZE__`, `#ifdef __OPTIMIZE_SIZE__`, `#ifdef __NO_INLINE__`) and of one on
`NDEBUG` and `__OPTIMIZE__` together (CMake's optimized configurations against Debug): a member, a base,
a virtual function (the class's only one), an alignment, an alias whose width the next member's alignment
absorbs, an enumeration's underlying type absorbed the same way -- held by a member, a const member and a
volatile one, an enumeration a typedef names, an unnamed one, one in a member of unnamed type, one a local
class holds and one a local class named as a structure of the global namespace holds --, an
enumeration's underlying type and one widened by an enumerator (each with a member behind it), a class
template instantiated by a member, a record that exists under the conditional only, a template that only
that mode instantiates with a member under it and one with none, the two specializations a static of the
mode's type selects and a selection whose other side is held in every mode anyway, an enumeration held through
`std::atomic` whose underlying type changes its signedness alone, a record of another namespace held as a member and one held as a
base, one held by nothing, one instantiated with a project type, a local class, two local classes of one name of
two layouts and two of one layout, and a lambda's capture -- each under a conditional on that macro; an alias and
an enumeration selected through a constant derived from `NDEBUG` (as `qb::debug` is); and a member under `_DEBUG`
and `DEBUG` together. Every planted record must be named, for the reason planted, as differing in exactly the
modes its conditional holds in by what the compiler predefines there -- a flag of the caller's defines an optimizer's
macro too (`-fno-inline` defines `__NO_INLINE__` at every level): a conditional that then holds in every mode or in
none plants nothing that can differ, and is said NOT TESTABLE on this build, by name, its plants expected nowhere,
never a broken compare --, and every probed one with the records that hold it; a twin whose conditional
changes no layout (static members, member functions, an alias, a function body) must not be seen differing, a
specialization instantiated in every mode by a `static_assert` outside the conditional (the way out) must not be
named, nor an unnamed bit-field of an enumeration type; an instantiation of another namespace's template in some modes only must be
counted, and two closures of a function template that one mode instantiates more -- a copy, and one of another
layout -- must be counted as held more, not named. No member of the fixture may be left not probed. A
control that does not come out exactly so fails the run: a broken oracle is never green.

REFUSING TO PASS VACUOUSLY
--------------------------
The run FAILS, saying why, when: the compiler cannot be run; a mode does not compile (its errors are
printed) -- a build-mode macro that breaks the headers is a finding too: until 3.4, a `DEBUG` macro rewrote
nanolog's `LogLevel::DEBUG` and no translation unit that defined it compiled `<qb/io.h>` (Huly QB-1284); the
second compile fails where no probe is to blame; a member that may be an enumeration is reached by no probe; a
mode prints no layout; fewer records of a project namespace than `--floor` were compared in every mode; the census
finds a body that can hold storage and is laid out in no mode it is defined in, or a specialization of a stub with a
virtual function the instantiation header does not instantiate whole; fewer bodies than `--body-floor` were laid out
in every mode; the instantiation header does not compile where the headers alone do (said as its failure); an
`--exclude` matches no header of the trees (an exclusion that outlives its file). Every failure is printed before
the floors': the run says all it saw.
A compiler that does not take
`-Xclang -fdump-record-layouts-complete` (not clang, or a clang without it) ends the run SKIPPED, exit status 77,
with what the compiler said; so does a clean compare whose census a crashing AST dumper did not let run (THE REACH).

USAGE
-----
    check-abi-layout-modes.py --compiler clang++ (--floor N [--body-floor N] | --floors FILE [--require-floors])
                              [--flags-file FILE] [--include-root DIR --tree SUBDIR ...]
                              [--header H ...] [--exclude REGEX ...] [--namespace NS ...]
                              [--instantiations HEADER] [--not-laid-out FILE]
                              [--dump-dir DIR] [--jobs N] [-- FLAG ...]
    check-abi-layout-modes.py --self-test --compiler clang++ [--flags-file FILE] [--shard I/N]

`--flags-file` holds one compiler argument per line (CMake writes it, cmake/qbAbiLayout.cmake); a line
`SHELL:a b` is split as a shell would. `--header` names a header as the TU includes it (`qb/main.h`), in
order, first; `--tree SUBDIR` adds every `.h` and `.hpp` under `--include-root`/SUBDIR, sorted, less those an
`--exclude` (a regular expression searched in the path relative to the include root) matches. `--namespace`
names a project namespace (default `qb`). `--floor` is the number of records of a project namespace the
compare must reach in every mode. `--dump-dir` keeps each mode's layouts. `--self-test` runs the refusals
above on planted headers -- each must refuse, with its words, and the sound cases pass, a caller's `-DNDEBUG`
and a warning made an error among them, a header entered by two spellings of its path must be one place, an
enumeration a function declares, one of a local class whose values a mode changes -- whichever scope the compiler
prints its type with, `operator==`, `operator<` and `operator[]` among the functions, typedef-named ones too, through
an anonymous namespace, a lambda's call operator and an unnamed structure -- and
one of a local class named as a structure, a class or an alias of the global namespace, or by a structure or a class
that declares a namesake enumeration, and one of a specialization a probe's spelling stands in for, must fail the run as
not probed, saying the way out, one of an anonymous namespace and ones a typedef names `half` or `char8_t` must be
probed, a builtin type no probe can spell must not fail it, each price's way out must pass, the census must name by
its place a body of each kind no record is made from (one behind a comparison in a default argument, one of an inline
namespace) and pass them laid out, need a layout for a body whose storage one mode declares, refuse a stub's
polymorphic specialization not instantiated whole and say an instantiation header that does not compile as its own
failure, the body floor must hold, a member not probed must be said with a floor not met, a table of
printed member types must read as it says (a type printed `enum ...` through a scope the scope reader does not take is
an enumeration), an instantiation
header must lay out a template whose width a derived constant selects, and with a flags file qb's own class
templates keyed by types a function declares -- the QUIC handler's among them -- must pass -- with the compiler
and flags given (C++17 when no flags file gives a standard); off Windows, eight stand-in compilers too, each the
real one but where said: one that refuses the dump option (a skip), one that prints no layout, one deaf to the three
macros even when it preprocesses (a failure before any compare), one whose AST dump crashes (a clean compare skipped,
the census said not run, and a planted difference still a failure), one whose AST reads as clang 23 prints it
(every body and stub named as ever), one whose AST carries a word no clang prints before a namespace's name and one
after it (the run fails by the canary, where it passed without), and one blind to the three macros and one blind to the optimization level where
they dump the
layouts, under which the positive control must fail the run; a member
under `__OPTIMIZE__` and one under `__OPTIMIZE_SIZE__` must be named in the modes their level selects, one under
`NDEBUG` and `__OPTIMIZE__` together in the modes with both, and `-fno-inline` must leave `__NO_INLINE__` said not
testable and the run passing; on macOS, two architectures, the second of which a planted header splits.
`--shard I/N` runs the I-th of N shards of the self-test (the registration deals it to eight entries, each under two
thirds of its time limit on CI's slowest row): the case that compiles qb's own headers (a flags file's) takes the last
shard alone, the others, in their fixed order, are dealt in turn to the shards left; every shard checks the
whole deal first -- every case in exactly one shard, no shard empty, never more shards than cases -- and that it ran
every case dealt to it, and says `shard I/N: K of the T case(s)` and the deal (`T dealt a + b + ...`). A deal planted
wrong (a case left out, a case given twice) and more shards than cases are cases of the self-test.

Exit status: 0 -- the control came out exactly and no record differs between modes (what is counted is
listed: not a difference, as above); 1 a finding or a failure; 2 a usage error; 77 skipped (the compiler
dumps no layout, or its AST dumper crashed and the compare is clean: the census did not run).
"""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import contextlib
import difflib
import errno
import hashlib
import io
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time
import traceback

PROG = "check-abi-layout-modes"

# (mode, the build-mode macros it defines, its optimization level); every mode undefines the other macros. A mode is a
# build, not a macro: GCC and Clang define __OPTIMIZE__ from -O1 on, __OPTIMIZE_SIZE__ at -Os and
# __NO_INLINE__ at -O0, from the consumer's -O -- its CMAKE_BUILD_TYPE --, and CMake's optimized configurations define
# NDEBUG with them. release is Release and RelWithDebInfo (-O3 and -O2 define the same macros), plain is Debug, Os is
# MinSizeRel; the three debug macros are a consumer's own, at -O0; O2 is an optimized build without NDEBUG. NDEBUG alone
# shows between release and O2, the level alone between plain and O2, __OPTIMIZE_SIZE__ alone between release and Os.
# Each mode's -D/-U and -O come after the caller's flags: no optimizer macro is defined by hand, and the control expects
# in each mode what the compiler predefines there (predefined()).
BUILD_MODE_MACROS = ("NDEBUG", "_DEBUG", "DEBUG")
OPTIMIZER_MACROS = ("__OPTIMIZE__", "__OPTIMIZE_SIZE__", "__NO_INLINE__")
MODES = (("release", ("NDEBUG",), "-O2"), ("plain", (), "-O0"), ("_DEBUG", ("_DEBUG",), "-O0"),
         ("DEBUG", ("DEBUG",), "-O0"), ("_DEBUG+DEBUG", ("_DEBUG", "DEBUG"), "-O0"), ("O2", (), "-O2"),
         ("Os", ("NDEBUG",), "-Os"))
MODE_NAMES = tuple(m for m, _, _ in MODES)
MODE_MACROS = {m: d for m, d, _ in MODES}
MODE_LEVEL = {m: o for m, _, o in MODES}
REFERENCE_MODE = "release"

DUMP_OPTIONS = ("-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete", "-Xclang",
                "-fdump-record-layouts-canonical", "-x", "c++", "-")
DUMP_MARK = "*** Dumping AST Record Layout"
# The record's line: offset 0, its name unindented -- `struct qb::Event`, and a specialization clang names by its
# preferred name with no keyword, `std::string_view` -- and ` (empty)` when it is.
HEAD_RE = re.compile(r"^\s*0 \| (?P<key>\S.*?)(?: \(empty\))?$")
UNKNOWN_OPTION_RE = re.compile(
    r"unknown argument|unrecognized command[- ]line option|unknown command line argument|"
    r"unsupported option|unknown option", re.IGNORECASE)
BASE_RE = re.compile(r"^ \((?:primary |virtual )?base\)")
STDIN_LINE_RE = re.compile(r"<stdin>:(\d+):")
HEADER_SUFFIXES = (".h", ".hpp")
SKIP_STATUS = 77
DIFF_LINES = 60       # per record shown
SHOWN_RECORDS = 25    # records shown in full

ENUM_PROBE = "qb_abi_enum_probe"
MEMBER_PROBE = "qb_abi_member_probe"
MEMBER_SEEN = "qb_abi_member_seen"  # a record keyed by a probe's index and the type it measured
SEEN_RE = re.compile(r"struct %s<(\d+), (.*)>" % MEMBER_SEEN)
# A member's probe takes its type from the member itself (decltype), cv-qualifiers and array extents off: an enumeration
# -- named, typedef-named or unnamed, const or volatile -- instantiates the enumeration's probe, anything else nothing.
PROBE_PRELUDE = ("#if __cplusplus < 201703L\n#error the layout oracle's probes need C++17 or later\n#endif\n"
                 "#include <cstddef>\n#include <type_traits>\n"
                 "template <class E> struct %s { std::underlying_type_t<E> underlying; E value; char after; };\n"
                 "template <std::size_t N, class M> struct %s { char seen; };\n"
                 "template <std::size_t N, class M, class E = std::remove_cv_t<std::remove_all_extents_t<M>>>\n"
                 "std::size_t %s() {\n"
                 "    if constexpr (std::is_enum_v<E>) return sizeof(%s<N, E>) + sizeof(%s<E>); else return sizeof(%s<N, E>);\n"
                 "}\n" % (ENUM_PROBE, MEMBER_SEEN, MEMBER_PROBE, MEMBER_SEEN, ENUM_PROBE, MEMBER_SEEN))
PROBE_OPTIONS = ("-ferror-limit=0",)  # every probe that does not compile is named at once
PROBE_ATTEMPTS = 6  # a probe that does not compile, or that names another record, is dropped and the second
                    # compile runs again


class Failure(Exception):
    """A run that cannot conclude: said, exit status 1."""


class Skip(Exception):
    """The compiler dumps no layout: said, exit status 77."""


class UsesFailure(Failure):
    """The unit does not compile in a mode where it does without the uses the census wrote: the uses' failure, said by
    the lines of the list (check_one) -- wherever the compiler puts the error, the use a note's line or its own."""

    def __init__(self, mode: str, rc: int, stderr: str) -> None:
        super().__init__("the %s mode does not compile the uses the census wrote from --default-arguments (exit status "
                         "%d)" % (mode, rc))
        self.mode, self.rc, self.stderr = mode, rc, stderr


def say(msg: str = "") -> None:
    print(msg, flush=True)


# --------------------------------------------------------------------------------------------------------------
# Flags

def read_flags_file(path: str) -> list[str]:
    try:
        with open(path, encoding="utf-8") as f:
            lines = f.read().splitlines()
    except OSError as exc:
        raise Failure("cannot read the flags file %s: %s" % (path, exc)) from exc
    out: list[str] = []
    for line in lines:
        if not line.strip():
            continue
        if line.startswith("SHELL:"):
            out.extend(shlex.split(line[len("SHELL:"):]))
        else:
            out.append(line)
    return out


def mode_flags(mode: str) -> list[str]:
    defined = MODE_MACROS[mode]
    return [("-D" if m in defined else "-U") + m for m in BUILD_MODE_MACROS] + [MODE_LEVEL[mode]]


def split_architectures(flags: list[str]) -> list[list[str]]:
    """One flag list per `-arch` (the flags less every `-arch` pair, then that one); the flags alone with none or one."""
    archs: list[str] = []
    rest: list[str] = []
    i = 0
    while i < len(flags):
        if flags[i] == "-arch" and i + 1 < len(flags):
            if flags[i + 1] not in archs:
                archs.append(flags[i + 1])
            i += 2
            continue
        rest.append(flags[i])
        i += 1
    if len(archs) <= 1:
        return [flags]
    return [rest + ["-arch", a] for a in archs]


# --------------------------------------------------------------------------------------------------------------
# The dump

Layouts = tuple  # the layouts printed under one key in one mode, sorted: a multiset

# A place clang names a record by -- a closure, an unnamed or anonymous record -- carries the path of its header as the
# preprocessor first entered it (`qb/io/async/../system/sys__socket.h`): normalised, one header is one place whichever
# spelling a mode reached it by first.
PLACE_RE = re.compile(r"\((lambda|unnamed|anonymous) at (.+?):(\d+):(\d+)\)")


def _normal_place(m: re.Match) -> str:
    return "(%s at %s:%s:%s)" % (m.group(1), os.path.normpath(m.group(2)), m.group(3), m.group(4))


def parse_dump(text: str) -> tuple[dict[str, Layouts], int]:
    """{record key: the multiset of its layouts}, and the number of layouts read."""
    chunks = PLACE_RE.sub(_normal_place, text).split(DUMP_MARK)
    if chunks[0].strip():
        raise Failure("the compiler printed something before its first layout: %r" % chunks[0].strip()[:200])
    records: dict[str, list[str]] = {}
    count = 0
    for chunk in chunks[1:]:
        lines = [line.rstrip() for line in chunk.splitlines()]
        while lines and not lines[0].strip():
            lines.pop(0)
        while lines and not lines[-1].strip():
            lines.pop()
        if not lines:
            raise Failure("an empty layout in the compiler's output")
        head = HEAD_RE.match(lines[0])
        if not head:
            raise Failure("a layout that does not begin with its record: %r" % lines[0])
        records.setdefault(head.group("key"), []).append("\n".join(lines))
        count += 1
    return {k: tuple(sorted(v)) for k, v in records.items()}, count


# An operator whose name holds `<` or `>` (a local class of one is named through it): its name, never an argument list
# -- `operator` a whole word (`binary_operator<int>` is a template's name and its arguments)
OPERATOR_ANGLES_RE = re.compile(r"\boperator\s*(<=>|<<=|>>=|<<|>>|<=|>=|->\*|->|<|>)")


def own_name(key: str) -> str:
    """The record's own qualified name: its keyword and every template argument list taken off (an operator's `<`, `>`
    -- `operator<(const cls &)` -- is its name's)."""
    name = re.sub(r"^(?:struct|class|union|__interface) ", "", key)
    ops = OPERATOR_ANGLES_RE.findall(name)
    name = OPERATOR_ANGLES_RE.sub("operator\x00", name)
    out, depth = [], 0
    for ch in name:
        if ch == "<":
            depth += 1
        elif ch == ">" and depth:
            depth -= 1
        elif not depth:
            out.append(ch)
    text = "".join(out)
    for op in ops:
        text = text.replace("operator\x00", "operator" + op, 1)
    return text


OWN_NAME_CASES = (  # a record's key -> its own qualified name
    ("struct qb::ln_op::cls::operator<(const cls &)::local_outer::nested_in",
     "qb::ln_op::cls::operator<(const cls &)::local_outer::nested_in"),
    ("struct qb::ln_op::cls::operator>(const cls &)::local_more::nested_more",
     "qb::ln_op::cls::operator>(const cls &)::local_more::nested_more"),
    ("struct qb::ln_op::cls::operator<=>(const cls &)::local_cmp", "qb::ln_op::cls::operator<=>(const cls &)::local_cmp"),
    ("struct qb::ln_op::cls::operator->()::local_arrow", "qb::ln_op::cls::operator->()::local_arrow"),
    ("struct qb::holder<int, qb::other<char>>::inner<long>", "qb::holder::inner"),
    ("struct qb::binary_operator<int>", "qb::binary_operator"),
    ("struct qb::holder<qb::less_operator<int>>", "qb::holder"),
    ("struct qb::ops::operator_<int>::operator<(const qb::ops::operator_<int> &)::local",
     "qb::ops::operator_::operator<(const qb::ops::operator_ &)::local"))


def local_print_key(name: str, inline_scopes: set[str] | frozenset[str] = frozenset()) -> str:
    """A member class of a local class's name, as the reader's and a layout's are compared: every function's parameter
    list emptied (LLVM clang prints the function with its parameter types), a closure's call operator taken out
    (`(lambda)::operator()()::`, which the reader names by its function alone), and the inline namespaces left out
    (a layout's name has none)."""
    name = name.replace("(lambda)::operator()", "\x01")
    out, depth = [], 0
    for ch in name:
        if ch == "(":
            depth += 1
            if depth == 1:
                out.append(ch)
        elif ch == ")" and depth:
            depth -= 1
            if not depth:
                out.append(ch)
        elif not depth:
            out.append(ch)
    text = "".join(out).replace("::\x01()", "").replace("\x01()::", "")
    if inline_scopes:
        parts = text.split("::")
        text = "::".join(p for i, p in enumerate(parts) if "::".join(parts[:i + 1]) not in inline_scopes)
    return text


class Ownership:
    """Whether a record's own name is in a project namespace."""

    def __init__(self, namespaces: list[str]) -> None:
        self.own = re.compile(r"^(?:%s)::" % "|".join(re.escape(ns) for ns in namespaces))

    def owns(self, key: str) -> bool:
        return bool(self.own.match(own_name(key)))


def _content(line: str) -> str:
    """A layout line's text, its offset column and indentation off."""
    return line.split("|", 1)[1].strip() if "|" in line else line.strip()


CV_RE = re.compile(r"^(?:(?:const|volatile) )+")


def holds(text: str, key: str) -> bool:
    """Whether a layout line is a base or a member OF TYPE `key` held by value (an array of it too, const or volatile)
    -- not a pointer to it, a reference or a function."""
    text = CV_RE.sub("", text)
    if not text.startswith(key):
        return False
    rest = text[len(key):]
    if not rest or rest[0] == "[":
        return True
    if BASE_RE.match(rest):
        return True
    return rest[0] == " " and not rest[1:].lstrip().startswith(("*", "&", "("))


# A layout's member line: its offset (`20:0-3` for a bit-field), then two spaces of indentation a level.
FIELD_RE = re.compile(r"^\s*\d+(?P<bits>:\d+-\d+)? \|(?P<indent> +)(?P<text>\S.*)$")
NOT_A_MEMBER_RE = re.compile(r" \((?:primary |virtual )?base\)(?: \(empty\))?$|^\([^()]* pointer\)$")
# clang 22 names a record without a name, inside another one's name, by its kind alone: `(unnamed struct)`.
UNNAMED_KIND_RE = re.compile(r"\((?:unnamed|anonymous) (?:struct|union|class|enum)\)")
UNSPELLABLE_RE = re.compile(r"\((?:lambda|unnamed|anonymous) at |" + UNNAMED_KIND_RE.pattern)
CLOSURE_RE = re.compile(r"\(lambda at [^()]*\)$")
RECORD_TYPE_RE = re.compile(r"^(?:struct|class|union|__interface) ")
MEMBER_NAME_RE = re.compile(r"^(?P<type>.*\S) (?P<name>[A-Za-z_]\w*)$")
TAG_WORDS = frozenset(("enum ", "struct ", "class ", "union "))
TYPE_WORDS = frozenset(("_Bool", "bool", "char", "wchar_t", "char8_t", "char16_t", "char32_t", "short", "int", "long",
                        "signed", "unsigned", "__int128", "float", "double", "const", "volatile"))
# What no enumeration is: a builtin type, as clang prints it in a layout -- measured with clang 22 on x86_64, aarch64
# and powerpc64le Linux and on macOS. Its name is a KEYWORD, which no program declares: a member of one is never
# probed. `_BitInt(N)`, `_Complex T` and vector types are no enumeration either: a parenthesis rules out the first and
# the last, a probe of `_Complex T` compiles.
BUILTIN_TYPES = frozenset((
    "_Bool", "bool", "char", "signed char", "unsigned char", "wchar_t", "char16_t", "char32_t", "short",
    "unsigned short", "int", "unsigned int", "long", "unsigned long", "long long", "unsigned long long", "__int128",
    "unsigned __int128", "float", "double", "long double", "_Float16", "__fp16", "__bf16", "__float128", "__ibm128",
    "decltype(nullptr)"))
# A builtin type clang prints by a name that is no keyword, which a program may declare too (a typedef of an unnamed
# enumeration in the global namespace prints by its name alone): probed by its spelling like any type, and taken for
# the builtin only when no probe of it compiles. `nullptr_t` is decltype(nullptr): libc++'s <cstddef> declares
# ::nullptr_t, libstdc++ declares std::nullptr_t alone (no probe of `nullptr_t` compiles there); `__mfp8` is AArch64's
# FP8 type; `char8_t` is a keyword from C++20 only -- under C++17 or -fno-char8_t a program may name a type so. (`half`
# is OpenCL's and HLSL's: clang prints it for no C++ type.) A typedef a FUNCTION declares of one of these names is not
# seen: where the probe of the name compiles for the global one (libc++'s ::nullptr_t) or none does (libstdc++).
BUILTIN_NAMES = frozenset(("nullptr_t", "std::nullptr_t", "__mfp8", "char8_t"))


def spell(name: str) -> str | None:
    """A type or record as C++ spells it at namespace scope, or None: a closure and an unnamed record have no name.
    (A class a function declares prints, on clang 22, through the function: a probe of that spelling does not
    compile, and is dropped.)"""
    name = RECORD_TYPE_RE.sub("", name).replace("(anonymous namespace)::", "")
    if UNSPELLABLE_RE.search(name):
        return None
    return re.sub(r"\b_Bool\b", "bool", name)



ATOMIC_RE = re.compile(r"_Atomic\((.*)\)")


# An operator's name whose characters would open or close a list: `operator<`, `operator<<=`, `operator->`.
OPERATOR_ANGLE_RE = re.compile(r"\boperator\s*(?:<=>|<<=?|>>=?|<=|>=|->\*?|[<>])")


def _last_name(text: str) -> str:
    """What follows a qualified name's last `::` outside template argument lists and parentheses -- its declarator. An
    operator's own name is in a scope, before that `::`: its `*`, `&` and parentheses are never read, and one whose
    characters would open or close a list is taken off first."""
    text = OPERATOR_ANGLE_RE.sub("operator_", text)
    depth, cut = 0, 0
    for i, ch in enumerate(text):
        if ch in "<(":
            depth += 1
        elif ch in ">)" and depth:
            depth -= 1
        elif not depth and text.startswith("::", i):
            cut = i + 2
    return text[cut:]


def may_be_enumeration(typ: str) -> str | None:
    """A member's type with its cv-qualifiers and array extents off, unless it can be no enumeration held by value: a
    builtin type, a record (compared itself), a pointer, a reference, a function, an atomic. A type printed `enum ...`
    IS an enumeration, whatever scopes it is printed through (clang 22: a local class of `operator==`): only what
    follows its last `::` is read for a declarator (`*`, `&`, a parameter list)."""
    t = CV_RE.sub("", re.sub(r"(?:\[\d*\])+$", "", CV_RE.sub("", typ.strip()))).strip()
    atomic = ATOMIC_RE.fullmatch(t)
    if atomic:
        return may_be_enumeration(atomic.group(1))  # libc++'s std::atomic<E> holds `_Atomic(E)`: E by value
    if not t or t in BUILTIN_TYPES or RECORD_TYPE_RE.match(t):
        return None
    # Printed `enum ...` or by a typedef's name, through whatever scopes it is printed with (a function's parameter
    # list, an operator's name, an anonymous namespace, a closure), only what follows its last `::` is its declarator;
    # an unnamed enumeration's place is no parenthesis of one.
    tail = _last_name(PLACE_RE.sub("", t[5:] if t.startswith("enum ") else t))
    return None if any(c in tail for c in "*&()") else t


def members(key: str, layout: str) -> tuple[list[tuple[str | None, str]], list[str]]:
    """A record's data members, as (the path a member is named by from the record, or None: a closure's capture has no
    name; its type as printed), the members of an anonymous union or structure among the record's own and those of a
    member of an unnamed type through its name (`state.kind`); and the unnamed records so reached."""
    closure = bool(CLOSURE_RE.search(key))
    out: list[tuple[str | None, str]] = []
    reached: list[str] = []
    reach: dict[int, str] = {1: ""}  # depth -> the path prefix of the members reachable at it
    for line in layout.splitlines()[1:]:
        m = FIELD_RE.match(line)
        if not m:
            continue
        depth = (len(m.group("indent")) - 1) // 2
        for d in [d for d in reach if d > depth]:
            del reach[d]
        if depth not in reach:
            continue
        prefix = reach[depth]
        text = m.group("text")
        if NOT_A_MEMBER_RE.search(text):
            continue
        text = re.sub(r" \(empty\)$", "", text)
        bare = CV_RE.sub("", text)
        if RECORD_TYPE_RE.match(bare) and UNSPELLABLE_RE.search(bare) and not closure:
            # A member of an unnamed type: its own members are reached through it, an anonymous one's as the record's.
            places = list(PLACE_RE.finditer(bare))
            place = places[-1] if places else None  # the member's own type: the last place of its name
            rest = bare[place.end():].strip() if place else ""
            if place and (not rest or re.fullmatch(r"[A-Za-z_]\w*", rest)):
                reach[depth + 1] = prefix + (rest + "." if rest else "")
                reached.append(bare[:place.end()].replace("(anonymous at ", "(unnamed at "))
                continue
        name = MEMBER_NAME_RE.match(text) if not closure else None
        if name and (name.group("name") in TYPE_WORDS or CV_RE.sub("", name.group("type") + " ") in TAG_WORDS):
            name = None  # an unnamed bit-field: `unsigned int`, `enum glevel` -- its type's last word is no name
        if not name and m.group("bits"):
            continue  # an unnamed bit-field holds nothing: no member
        if name:
            out.append((prefix + name.group("name"), name.group("type")))
        else:
            out.append((None, text))
    return out, reached


# --------------------------------------------------------------------------------------------------------------
# The compare

class Finding:
    def __init__(self, why: str, layouts: dict[str, Layouts | None], holders: list[str]) -> None:
        self.why, self.layouts, self.holders = why, layouts, holders


OWN, FOREIGN, ENUMERATION, ONE_MODE, ONE_MODE_SPEC = (
    "of a project namespace", "of another namespace", "an enumeration's underlying type", "exists in some modes only",
    "exists in some modes only -- a specialization a mode selects, or one only those modes instantiate (an assert, a "
    "function body): the run cannot tell them apart. Its way out: instantiate it in every mode, outside the "
    "conditional -- static_assert(sizeof(T) != 0) for each record named; for a closure or a local class a "
    "specialization's member initializer declares, the object: static_assert(sizeof(T{}) != 0) -- and it is compared")
# The way out of an enumeration no probe reaches, in the failure.
NOT_PROBED_WAY_OUT = (
    "an enumeration whose name C++ cannot spell at namespace scope -- one a function or its local class declares, one "
    "of a class template's specialization keyed by a local class or a closure, an unnamed one in a record without a "
    "name -- or one of a local class named as another entity of the global namespace. Declare it where C++ can name "
    "it: out of the function, out of the class template, an alias left in the class -- as tcp::connector's phase is, "
    "qb::io::async::detail::connector_phase; or, for an enumeration whose definition reads the template's parameter, "
    "the KEY out of the function (the template's argument declared where C++ names it)")


class Compared:
    """What the compare of the modes' records found."""

    def __init__(self) -> None:
        self.findings: dict[str, Finding] = {}
        self.counted: list[str] = []  # differing records not reported: another namespace's, in some modes only
        self.grown: list[str] = []  # keys some modes hold more records under, every record of the others among them
        self.own_compared = 0  # records of a project namespace present in every mode
        self.compared = 0  # records present in every mode
        self.not_probed: list[str] = []  # enumerations held and not probed


def partition(layouts: dict[str, Layouts | None]) -> list[tuple[str, ...]]:
    """The modes grouped by what they hold for one record (None: absent), each group in MODES order."""
    groups: dict[Layouts | None, list[str]] = {}
    for mode in MODE_NAMES:
        if mode in layouts:
            groups.setdefault(layouts[mode], []).append(mode)
    return sorted(tuple(g) for g in groups.values())


def probe_target(key: str) -> str | None:
    """The enumeration an enumeration probe's key names, as a member's type prints it (`enum qb::level`, `qb::state_t`
    for an enumeration named by a typedef), or None."""
    m = re.fullmatch(r"struct %s<(.+)>" % ENUM_PROBE, key)
    return m.group(1).rstrip() if m else None


def splits(layouts: dict[str, Layouts]) -> bool:
    """Whether two modes hold, under one key, each a layout the other has fewer of: a record that changed. Some modes
    holding more of the records -- a copy, an instantiation of their own -- while every record of the others is among
    them changes none (a key names several records: a local class's name, a closure's place in a template, a record
    keyed by a closure)."""
    counts = [collections.Counter(v) for v in layouts.values()]
    return any(a - b and b - a for i, a in enumerate(counts) for b in counts[i + 1:])


def compare(per_mode: dict[str, dict[str, Layouts]], ownership: Ownership) -> Compared:
    out = Compared()
    modes = [m for m in MODE_NAMES if m in per_mode]
    keys: set[str] = set()
    for recs in per_mode.values():
        keys.update(recs)
    differing: dict[str, dict[str, Layouts | None]] = {}
    for key in keys:
        layouts = {m: per_mode[m].get(key) for m in modes}
        present = all(v is not None for v in layouts.values())
        own = ownership.owns(key)
        out.compared += present
        out.own_compared += present and own
        if len(set(layouts.values())) == 1:
            continue
        if present:
            if splits(layouts):
                differing[key] = layouts
            else:
                out.grown.append(key)
        elif own:
            out.findings[key] = Finding(ONE_MODE_SPEC if "<" in key else ONE_MODE, layouts, [])
        else:
            out.counted.append(key)
    if differing:
        # Who holds what differs: a record held by value, an enumeration held by a member.
        wanted = {key: probe_target(key) or key for key in differing}
        holders: dict[str, set[str]] = {key: set() for key in differing}
        for key in keys:
            for recs in per_mode.values():
                for layout in recs.get(key, ()):
                    for line in layout.splitlines()[1:]:
                        text = _content(line)
                        for dkey, typed in wanted.items():
                            if dkey != key and holds(text, typed):
                                holders[dkey].add(key)
        for key, layouts in differing.items():
            if probe_target(key):
                why = ENUMERATION
            elif ownership.owns(key):
                why = OWN
            else:
                why = FOREIGN
            out.findings[key] = Finding(why, layouts, sorted(holders[key]))
    out.counted.sort()
    out.grown.sort()
    return out


def show_finding(key: str, finding: Finding) -> list[str]:
    layouts = finding.layouts
    name = ("enumeration " + probe_target(key)) if probe_target(key) else key
    lines = ["  %s -- %s; modes %s" % (name, finding.why, " | ".join(",".join(g) for g in partition(layouts)))]
    if finding.holders:
        lines.append("    %s: %s" % ("held by" if finding.why != ENUMERATION else "held in", ", ".join(finding.holders)))
    ref_mode = REFERENCE_MODE if REFERENCE_MODE in layouts else next(iter(layouts))
    ref = layouts[ref_mode]
    if any(v is None for v in layouts.values()):
        lines.append("    exists in %s only" % ", ".join(m for m, v in layouts.items() if v is not None))
        return lines
    for group in partition(layouts):
        if ref_mode in group:
            continue
        a = "\n\n".join(ref).splitlines()
        b = "\n\n".join(layouts[group[0]]).splitlines()
        diff = list(difflib.unified_diff(a, b, ref_mode, ",".join(group), n=1, lineterm=""))
        for d in diff[:DIFF_LINES]:
            lines.append("    " + d)
        if len(diff) > DIFF_LINES:
            lines.append("    ... %d more diff lines" % (len(diff) - DIFF_LINES))
    return lines


# --------------------------------------------------------------------------------------------------------------
# Compiling

class ModeRun:
    def __init__(self, mode: str, rc: int, stdout: str, stderr: str, seconds: float, ast: str | None = None,
                 ast_offset: int = 0) -> None:
        self.mode, self.rc, self.stdout, self.stderr, self.seconds = mode, rc, stdout, stderr, seconds
        self.ast = ast  # the file that holds the mode's output, its AST dump from `ast_offset` on (after the layouts)
        self.ast_offset = ast_offset


# The mode whose AST is dumped WHOLE (unfiltered): the census reads in it the tree's bodies and the instantiation
# header's stubs whatever their namespace -- the six other modes' dumps hold the first `--namespace`'s declarations.
WHOLE_MODE = "release"


def ast_options(namespace: str, whole: bool = False) -> tuple[str, ...]:
    """The AST dump, after the layouts, in the same compile: of the declarations whose qualified name holds `namespace`,
    or of the whole TU; no colour whatever the caller's flags ask (a dump in colour reads as no place at all)."""
    return ("-fno-color-diagnostics", "-Xclang", "-ast-dump") + (
        () if whole else ("-Xclang", "-ast-dump-filter=" + namespace))


AST_FIRST = (b"Dumping ", b"TranslationUnitDecl")  # the first line of a filtered dump, of a whole one


def _split_ast(path: str) -> tuple[str, int]:
    """The layouts of a mode's output, and the offset of its AST dump, which follows them: the file is read up to there,
    never copied (a whole dump is 400 MB on qb's tree)."""
    layouts: list[bytes] = []
    offset = 0
    with open(path, "rb") as f:
        for line in f:
            if line.startswith(AST_FIRST):
                break
            layouts.append(line)
            offset += len(line)
    return b"".join(layouts).decode("utf-8", errors="replace"), offset


def read_dump(run: ModeRun, census: "Census") -> None:
    """Read a mode's AST dump into the census as a stream, then remove it: the dumps of a run are written at once and
    one is whole, so each leaves the temporary directory as soon as it is read."""
    with open(run.ast, "rb") as raw:
        raw.seek(run.ast_offset)
        read_ast(io.TextIOWrapper(raw, encoding="utf-8", errors="replace", newline=""), run.mode, census)
    size = os.path.getsize(run.ast)
    os.remove(run.ast)
    census.dumps_removed += not os.path.exists(run.ast)  # counted from the disk, once gone: the run prints it
    run.ast = None
    census.largest_dump = max(census.largest_dump, size)


def run_mode(compiler: str, flags: list[str], mode: str, tu: str, extra: tuple[str, ...] = (),
             ast_dir: str | None = None, ast_namespace: str = "", whole_mode: str | None = WHOLE_MODE) -> ModeRun:
    cmd = [compiler, *flags, *mode_flags(mode), *extra, *DUMP_OPTIONS]
    if ast_dir:
        cmd[-3:-3] = ast_options(ast_namespace, mode == whole_mode)
    start = time.monotonic()
    try:
        if ast_dir:
            path = os.path.join(ast_dir, mode.replace("+", "_") + ".ast")
            with open(path, "w", encoding="utf-8") as out:
                proc = subprocess.run(cmd, input=tu, stdout=out, stderr=subprocess.PIPE, text=True,
                                      encoding="utf-8", errors="replace", timeout=900)
            layouts, offset = _split_ast(path)
            return ModeRun(mode, proc.returncode, layouts, proc.stderr, time.monotonic() - start, path, offset)
        proc = subprocess.run(cmd, input=tu, capture_output=True, text=True, encoding="utf-8", errors="replace",
                              timeout=900)
    except FileNotFoundError as exc:
        raise Failure("cannot run the compiler %s: %s" % (compiler, exc)) from exc
    except PermissionError as exc:
        raise Failure("cannot run the compiler %s: %s" % (compiler, exc)) from exc
    except subprocess.TimeoutExpired as exc:
        raise Failure("the %s mode did not end in %d s" % (mode, exc.timeout)) from exc
    return ModeRun(mode, proc.returncode, proc.stdout, proc.stderr, time.monotonic() - start)


def run_modes(compiler: str, flags: list[str], tu: str, jobs: int, extra: tuple[str, ...] = (),
              ast_dir: str | None = None, ast_namespace: str = "") -> dict[str, ModeRun]:
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futures = {mode: pool.submit(run_mode, compiler, flags, mode, tu, extra, ast_dir, ast_namespace)
                   for mode in MODE_NAMES}
        return {mode: f.result() for mode, f in futures.items()}


ANSI_RE = re.compile(r"\x1b\[[0-9;]*m")


def first_errors(stderr: str, limit: int = 12) -> list[str]:
    lines = [ANSI_RE.sub("", line) for line in stderr.splitlines() if line.strip()]
    errors = [line for line in lines if "error" in line.lower()]
    return (errors or lines)[:limit]


def parse_modes(per_run: dict[str, ModeRun], what: str) -> dict[str, dict[str, Layouts]]:
    per_mode: dict[str, dict[str, Layouts]] = {}
    for mode in MODE_NAMES:
        r = per_run[mode]
        if r.rc != 0:
            refused = [line for line in r.stderr.splitlines()
                       if UNKNOWN_OPTION_RE.search(line) and ("fdump-record-layouts" in line or "Xclang" in line)]
            if refused:
                raise Skip("the compiler does not take -Xclang -fdump-record-layouts-complete: %s" % refused[0].strip())
            raise Failure("the %s mode does not compile %s (exit status %d):\n%s"
                          % (mode, what, r.rc, "\n".join("    " + line for line in first_errors(r.stderr))))
        records, count = parse_dump(r.stdout)
        if count == 0:
            raise Failure("the %s mode compiled %s and printed no layout" % (mode, what))
        per_mode[mode] = records
    return per_mode


class Layout:
    """The layouts of a TU in every mode, its enumerations probed (the second compile)."""

    def __init__(self) -> None:
        self.per_mode: dict[str, dict[str, Layouts]] = {}
        self.runs: dict[str, ModeRun] = {}
        self.members_probed = 0  # members of a record of every mode probed through decltype
        self.types_probed = 0  # member types probed by their spelling (a closure's, a local class's)
        self.enums_probed = 0  # enumerations among them
        self.not_probed: list[str] = []  # a member type that may be an enumeration, and that no probe compiled for
        self.census_crash: str | None = None  # why the census could not run: the compiler's AST dumper crashed
        self.whole_keys: dict[str, int] = {}  # the whole mode's records, the canary's among them: the listing's places
        self.names: dict[str, dict[str, list[str]]] = {}  # mode -> each use's function -> its mangled names


class Probe:
    def __init__(self, kind: str, what: str, argument: str) -> None:
        self.kind, self.what, self.argument, self.dropped = kind, what, argument, False
        self.measured: dict[str, str] = {}  # mode -> the type it measured there, as printed (qb_abi_member_seen)

    def measures(self, typ: str) -> bool:
        """Whether it measured, in every mode, the type a member prints: its spelling named that member's type, not
        another entity's -- an alias or a namespace of a local class's name, a namesake."""
        return all(self.measured.get(mode) == typ for mode in MODE_NAMES)


class Member:
    """A member of a record of every mode whose type may be an enumeration, and the probes that reach it: through
    decltype of the member when the record can be named, through its type's spelling when the type has one -- both
    when both are. A probe is made only where it names THIS record: never through a spelling that names several
    records (a local class named as a structure, a class or a union of the global namespace, two records of one
    spelling), nor of a type spelled in such a scope. A probe that adds a layout under its holder's key named a stand-in
    its own spelling declared (`slot<struct key>` at namespace scope declares `::key`): dropped. A member printed `enum
    ...` is probed only when the second compile holds that enumeration's probe in every mode (an alias or a namespace
    of the local class's name compiles for another entity). Probed when one of them compiles and holds."""

    def __init__(self, key: str, typ: str) -> None:
        self.key, self.typ, self.probes = key, typ, []
        self.unheld = False  # an `enum ...` member whose enumeration's probe the second compile does not hold

    def probed(self) -> bool:
        return not self.unheld and any(not p.dropped and p.measures(self.typ) for p in self.probes)


def member_probes(first: dict[str, dict[str, Layouts]], keys_all: set[str]) -> tuple[list[Probe], list[Member]]:
    """The probes of every member of a record of every mode whose type may be an enumeration."""
    per_key: dict[str, set[tuple[str | None, str]]] = {}
    reached: set[str] = set()
    atomic_paths: dict[str, set[str]] = {}
    for key in keys_all:
        common: set[tuple[str | None, str]] | None = None
        for recs in first.values():
            here: set[tuple[str | None, str]] = set()
            for layout in recs[key]:
                fields, unnamed = members(key, layout)
                here |= {(path, t) for path, typ in fields for t in [may_be_enumeration(typ)] if t}
                atomic_paths.setdefault(key, set()).update(
                    path for path, typ in fields if path and ATOMIC_RE.match(CV_RE.sub("", typ.strip())))
                if spell(key):
                    reached.update(unnamed)
            common = here if common is None else common & here
        if common:
            per_key[key] = common
    # A SPELLING that names several records in some mode -- a key of several layouts, or keys of one spelling (`struct`,
    # `class`, `union` of one name): a probe through it would name whichever C++ finds -- the global structure, not the
    # local class it prints alike --, so none is made through it, nor of a type spelled in its scope.
    by_spelling: dict[str, set[str]] = {}
    for recs in first.values():
        for key in recs:
            spelled_key = spell(key)
            if spelled_key:
                by_spelling.setdefault(spelled_key, set()).add(key)
    several = {sp for sp, keys in by_spelling.items()
               if len(keys) > 1 or any(len(recs.get(k, ())) > 1 for k in keys for recs in first.values())}
    probes: list[Probe] = []
    by_type: dict[str, Probe] = {}
    found: list[Member] = []
    for key in sorted(per_key):
        if key in reached:
            continue  # an unnamed record a member of a named one holds: probed through that one's members
        holder = spell(key) if spell(key) not in several else None
        for path, t in sorted(per_key[key], key=lambda c: (c[0] or "", c[1])):
            member = Member(key, t)
            if holder and path and path not in atomic_paths.get(key, ()):
                probes.append(Probe("member", "%s::%s" % (key, path), "decltype(%s::%s)" % (holder, path)))
                member.probes.append(probes[-1])
            bare = re.sub(r"^enum ", "", t)
            spelled = spell(t) if bare.rpartition("::")[0] not in several else None
            if spelled:
                if spelled not in by_type:
                    by_type[spelled] = Probe("type", t, spelled)
                    probes.append(by_type[spelled])
                member.probes.append(by_type[spelled])
            found.append(member)
    return probes, found


def not_probed(found: list[Member]) -> list[str]:
    """The types of the members no probe reaches, each with the records that hold such a member -- less a builtin
    type that clang prints by a name a program may declare too, whose probe did not compile (BUILTIN_NAMES)."""
    holders: dict[str, set[str]] = {}
    for m in found:
        if not m.probed() and m.typ not in BUILTIN_NAMES:
            holders.setdefault(m.typ, set()).add(m.key)
    return ["%s (held by %s)" % (t, ", ".join(sorted(k))) for t, k in sorted(holders.items())]


def _names(probe: Probe, key: str) -> bool:
    """Whether a probe's spelling names a record: decltype of its member, a type spelled in its scope, or a holder
    whose template arguments spell it (`std::pair<const K, io_handler<struct h, struct s>::ended_stream>`)."""
    spelled_key = spell(key)
    if not spelled_key:
        return False
    return re.search(r"(?<![\w:])" + re.escape(spelled_key) + r"(?![\w<])", probe.argument) is not None


def lay_out(compiler: str, flags: list[str], tu: str, jobs: int, what: str, census: Census | None = None,
            ast_namespace: str = "", alone: str | None = None, attempts: int = PROBE_ATTEMPTS,
            whole_mode: str | None = WHOLE_MODE, uses_free: str | None = None) -> Layout:
    """Compile `tu` in every mode, then again with a probe for every member of a record of every mode that may be an
    enumeration; a probe that does not compile is dropped, and the second compile runs again. With a census, the
    first compile dumps the AST of the declarations of `ast_namespace` too, read into it. Where the TU does not
    compile in a mode, whose failure it is is said by what compiles there: `alone`, the TU less its instantiation
    header and its uses -- the headers' failure where it does not --, then `uses_free`, the TU less the uses the census
    wrote (where it wrote some) -- the uses' failure where it compiles (UsesFailure), the instantiation header's
    where it does not."""
    census_crash = None
    if census is None:
        first_runs = run_modes(compiler, flags, tu, jobs)
    else:
        with tempfile.TemporaryDirectory(prefix="abi-layout-ast-") as ast_dir:
            # Each mode's dump is read in this thread as its compile ends, the others compiling meanwhile, and removed:
            # at most `jobs` dumps are on the disk at once, and none once read (a mode that failed keeps its own for
            # what is said of it). A dump read before another mode crashed is read for nothing: no census then.
            first_runs = {}
            with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
                futures = [pool.submit(run_mode, compiler, flags, mode, tu, (), ast_dir, ast_namespace, whole_mode)
                           for mode in MODE_NAMES]
                for future in concurrent.futures.as_completed(futures):
                    r = future.result()
                    first_runs[r.mode] = r
                    if r.rc == 0 and r.ast:
                        read_dump(r, census)
            first_runs = {mode: first_runs[mode] for mode in MODE_NAMES}
            # A mode whose compile with the AST dump ends non-zero where its layouts alone compile: the AST's part of
            # the compile died. Never the headers' failure, never a clean census. A dump that could not be written
            # (clang: "IO failure on output stream: <why>") fails the run on every compiler, saying no room where the
            # disk or a size limit refused it. Apple clang's dumper crash (21 on an unsatisfied requirement with a
            # return-type constraint, which qbm-http instantiates; clang 22 and 23 do not crash there) is the one
            # SKIP: the layouts are compiled again without the dump and compared as ever, the census said not run.
            # Any other compiler's dying AST compile fails the run, naming what it said: the census must run there.
            died = [m for m in MODE_NAMES if first_runs[m].rc != 0]
            if died and run_mode(compiler, flags, died[0], tu).rc == 0:
                r = first_runs[died[0]]
                lines = [line.strip() for line in ANSI_RE.sub("", r.stderr).splitlines() if line.strip()]
                last = ""
                if r.ast and os.path.exists(r.ast):
                    with open(r.ast, encoding="utf-8", errors="replace") as f:
                        tail = collections.deque(f, maxlen=3)
                    last = " | ".join(line.strip()[:160] for line in tail)
                version = compiler_version(compiler)
                said = next((line for line in lines if AST_WRITE_RE.search(line)), None)
                if said:
                    why = AST_WRITE_RE.search(said).group(1).strip()
                    room = why in NO_ROOM
                    raise Failure("%s the %s mode's AST dump in %s: %s said `%s` (the whole dump of the %s mode is the "
                                  "largest, 400 MB on qb's tree); the census did not run" % (
                                      "no room for" if room else "the compiler could not write", died[0],
                                      os.path.dirname(r.ast or "") or "the temporary directory", version,
                                      said, WHOLE_MODE))
                crashed = [line for line in lines if AST_CRASH_RE.search(line)]
                if APPLE_CLANG in version and crashed:
                    census_crash = ("%s's AST dumper crashed in the %s mode (%s), its layouts alone compiling; the "
                                    "last nodes it printed: %s" % (version, died[0], "; ".join(crashed[:2]),
                                                                   last or "none"))
                    first_runs = run_modes(compiler, flags, tu, jobs)
                else:
                    raise Failure("the %s mode's compile with the AST dump died (exit status %d) where its layouts "
                                  "alone compile: %s said %s; the last nodes it printed: %s -- the census did not run, "
                                  "and with this compiler it must (the skip is Apple clang's dumper crash alone)" % (
                                      died[0], r.rc, version, "; ".join("`%s`" % line[:200] for line in lines[:3])
                                      or "nothing", last or "none"))
            if census_crash is None and alone is not None:
                failed = [m for m in MODE_NAMES if first_runs[m].rc != 0]
                if failed and run_mode(compiler, flags, failed[0], alone).rc == 0:
                    r = first_runs[failed[0]]
                    errors = first_errors(r.stderr)
                    if uses_free is not None and (uses_free == alone
                                                  or run_mode(compiler, flags, failed[0], uses_free).rc == 0):
                        raise UsesFailure(failed[0], r.rc, r.stderr)
                    raise Failure("the %s mode compiles the headers alone and not the instantiation header after them "
                                  "(exit status %d): the instantiation header's failure:\n%s"
                                  % (failed[0], r.rc, "\n".join("    " + line for line in errors)))

    first = parse_modes(first_runs, what)
    whole_keys = {k: len(v) for k, v in first[whole_mode].items()} if whole_mode in first else {}
    scopes = census.canary_scopes if census is not None else ()
    for recs in first.values():  # the census's canary: read, never compared
        for key in [k for k in recs if canary_record(k, scopes)]:
            del recs[key]
    keys_all = set.intersection(*(set(recs) for recs in first.values()))
    out = Layout()
    out.per_mode, out.runs = first, first_runs
    out.census_crash = census_crash
    out.whole_keys = whole_keys
    probes, found = member_probes(first, keys_all)
    header_lines = tu.rstrip("\n").split("\n")
    # With a census, the second compile dumps the uses' function templates too, as JSON after its layouts: the mangled
    # name of each use's explicit instantiation (read_use_names). It runs for them where no member is probed.
    names_extra = uses_json_options(census.uses_scope) if census is not None and census.uses_scope else ()
    for attempt in range(1, attempts + 1):
        if not probes and not names_extra:
            out.not_probed = not_probed(found)
            return out
        lines = header_lines + (PROBE_PRELUDE.rstrip("\n").split("\n") if probes else [])
        first_probe_line = len(lines) + 1
        for i, p in enumerate(probes):
            lines.append("template std::size_t %s<%d, %s>();" % (MEMBER_PROBE, i, p.argument))
        runs = run_modes(compiler, flags, "\n".join(lines) + "\n", jobs, PROBE_OPTIONS + names_extra)
        failed = {m: r for m, r in runs.items() if r.rc != 0}
        if not failed:
            if names_extra:
                out.names = {}
                for mode in MODE_NAMES:
                    r = runs[mode]
                    # the JSON objects follow the layouts, each beginning at column 0 with `{` (no layout's line does)
                    cut = 0 if r.stdout.startswith("{") else r.stdout.find("\n{") + 1 or len(r.stdout)
                    r.stdout, dumped = r.stdout[:cut], r.stdout[cut:]
                    out.names[mode] = read_use_names(dumped, mode)
            second = parse_modes(runs, what + " and its probes")
            # A probe that ADDS a layout under a key the first compile has named a stand-in its spelling declared:
            # every probe through that key's spelling, or of a type spelled in its scope, is dropped.
            grown = {key for key in keys_all
                     if any(len(second[mode].get(key, ())) > len(first[mode][key]) for mode in MODE_NAMES)}
            stand_ins = [p for p in probes if any(_names(p, key) for key in grown)]
            if stand_ins and attempt == attempts:
                raise Failure("%s: probes still name a stand-in of a record of the first compile after %d attempt(s): "
                              "%s" % (what, attempts, ", ".join(p.argument for p in stand_ins[:SHOWN_RECORDS])))
            if stand_ins:
                for p in stand_ins:
                    p.dropped = True
                probes = [p for p in probes if not p.dropped]
                continue
            # The type each probe measured, read off the record it laid out, then taken out of the compare: an
            # instrument, not a record of the TU.
            for mode in MODE_NAMES:
                for key in [k for k in second[mode] if k.startswith("struct %s<" % MEMBER_SEEN)]:
                    seen = SEEN_RE.fullmatch(key)
                    if seen and int(seen.group(1)) < len(probes):
                        probes[int(seen.group(1))].measured[mode] = seen.group(2).strip()
                    del second[mode][key]
                for key in [k for k in second[mode] if canary_record(k, scopes)]:
                    del second[mode][key]
            out.per_mode, out.runs = second, runs
            out.members_probed = sum(1 for p in probes if p.kind == "member")
            out.types_probed = sum(1 for p in probes if p.kind == "type")
            out.enums_probed = sum(1 for k in out.per_mode[REFERENCE_MODE] if probe_target(k))
            for m in found:
                if m.typ.startswith("enum ") and m.probed():
                    m.unheld = not all(enum_probe_key(m.typ[5:]) in second[mode] for mode in MODE_NAMES)
            out.not_probed = not_probed(found)
            return out
        blamed: set[int] = set()
        for mode, r in failed.items():
            # The headers compiled alone in every mode (the first compile): an error now is a probe's, at its line or
            # at a line its instantiation reached (the prelude, a template of the headers), the probe's line cited in
            # the note that requested it. None of a probe cited: no probe to blame.
            cited = {int(n) for n in STDIN_LINE_RE.findall(r.stderr)}
            probed = {n - first_probe_line for n in cited if n >= first_probe_line}
            if attempt == attempts or not probed:
                raise Failure("the %s mode does not compile %s with its probes (exit status %d):\n%s"
                              % (mode, what, r.rc, "\n".join("    " + line for line in first_errors(r.stderr))))
            blamed |= probed
        # A probe that does not compile is dropped: a member that no other probe reaches is NOT PROBED -- a failure.
        for i in blamed:
            probes[i].dropped = True
        probes = [p for p in probes if not p.dropped]
    out.not_probed = not_probed(found)
    return out


# --------------------------------------------------------------------------------------------------------------
# The census: the bodies of the tree's headers that become a record only by instantiation, read from the compiler's
# AST of the TU it lays out (clang's -ast-dump, in the same compile as the layouts)

# A node of the dump: its prefix (two characters a level of the tree), its kind, the rest of its line.
AST_NODE_RE = re.compile(r"([| `-]*)([A-Za-z_]\w*)(.*)")
# The dump's grammar, which the reader holds every line to (dump_lines): a node's line is its tree prefix -- `| ` or two
# blanks per level -- then `|-` or `` `- `` and the node (a kind, or `<<<NULL>>>` for a child that is none); the root
# has no prefix; outside the tree clang prints a `Dumping <name>:` line before each block of a filtered dump and a blank
# line after it. A type is printed as written, and a type that holds a lambda (`decltype` of one, a
# `noexcept`-specifier calling one) is written with the lambda's body, on several lines: those lines continue the
# node above, whose quoted text they close, and are joined to it.
AST_TREE_LINE_RE = re.compile(r"(?:[| ] )*[|`]-(?:[A-Za-z_]|<<<NULL>>>)")
AST_ROOT_LINE_RE = re.compile(r"[A-Za-z_]\w* 0x[0-9a-fA-F]+(?: |$)")  # a root: a node's kind and its address


def open_quote(text: str, state: str = "") -> str:
    """The quote a dump line's text leaves open, starting in `state`: '' none, "'" a single quote (a type, a name, a
    source text), '"' a double one (a string, a comment's text). A backslash escapes the character after it in every
    state (`'\\''`, `'\\x00'`, `\\"`)."""
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "\\":
            i += 2
            continue
        if state:
            if c == state:
                state = ""
        elif c in "'\"":
            state = c
        i += 1
    return state


# The nodes whose text clang prints with a string RAW, as its source spelled none of its escapes: an attribute's
# (`DeprecatedAttr ... "the message"`), a pragma's -- a line break in it puts the string's rest on lines of their own.
AST_RAW_STRING_KINDS = ("PragmaCommentDecl", "PragmaDetectMismatchDecl")


def node_kind(text: str) -> str:
    """The kind of the node a line of the dump is (`DeprecatedAttr`), or "" for a line that is no node's."""
    start = AST_TREE_LINE_RE.match(text)
    return text[start.end() - 1:].split(" ", 1)[0] if start else ""


def prints_raw(kind: str) -> bool:
    """Whether clang prints a string of a node of that kind raw: an attribute's, a pragma's."""
    return kind.endswith("Attr") or kind in AST_RAW_STRING_KINDS


def dump_lines(lines, mode: str, census: "Census", place_of=None):
    """The dump's lines as the reader reads them: each node's line, joined to the lines that continue it (its quoted
    text left open, the next line no node's -- a lambda's body printed in a type); every other line is refused, by its
    number and its text: a line that is no node's never pops a frame, never adds a fact. A `Dumping` head is one only
    where a block begins, a node's line one only at a depth clang's tree can hold there (at most one level below the
    line above, never a sibling after a last child): an attribute's string, printed raw, whose line break puts
    `Dumping ...` or a node's mark at the start of a line is joined, or refused, naming the attribute. `place_of(text)`: the header and the line a node's text names, as the reader's places stand, to
    say where the refused text is."""
    def said_of(text: str) -> str:
        kind = node_kind(text.rstrip()) or "a node"
        where = place_of(text) if place_of is not None else ""
        return "the `%s` of %s" % (kind, where) if where else "the `%s`" % kind

    def refused_tree(n: int, raw: str, why: str) -> Failure:
        # one line: the node whose string the line break is in -- the nearest above that prints a string raw -- or,
        # where none is, an attribute above
        return Failure("the AST dump of the %s mode is not read as expected: its line %d is a node's line %s -- %r "
                       "(the line above, %d: %r) -- %s: a string clang prints raw puts the text after its line break on "
                       "a line of its own, and a line of a node's shape there reads as the dump's own -- write that "
                       "string on one line; the census cannot be trusted" % (
                           mode, n, why, raw.rstrip()[:160], held_at, (held or "").rstrip()[:120],
                           said_of(raw_node) if raw_node else "a string of an attribute above line %d" % n))

    held, held_at, state, known = None, 0, "", True  # known: the quote the held line leaves open is read (lazily)
    raw_node = None  # the last node's line read whose kind prints a string raw
    # The dump's tree as clang prints it: a node's line is at most one level below the node's line before it, and a
    # node printed as its parent's last child (`` `- ``) has no sibling after it. `marks[d]`: the mark of the last
    # node's line at depth d (a root's: None); empty before the first root, set again by each root.
    marks: list[str | None] = []
    blank = False  # the line before this one was blank
    for n, raw in enumerate(lines, 1):
        census.lines += 1
        after_blank, blank = blank, not raw.strip()
        if AST_TREE_LINE_RE.match(raw):  # a node's line
            d = (raw.index("-") + 1) // 2
            if d > len(marks):
                raise refused_tree(n, raw, "%d level(s) below the node's line above it, where the dump prints a child "
                                          "one level down" % (d - len(marks) + 1))
            if d < len(marks) and marks[d] == "`":
                raise refused_tree(n, raw, "its tree does not continue: the node above at its level was printed as "
                                          "its parent's last child")
            del marks[d:]
            marks.append(raw[2 * d - 2])
            if held is not None:
                yield held
            held, held_at, state, known = raw, n, "", False
            if '"' in raw and prints_raw(node_kind(raw.rstrip())):
                raw_node = raw
            continue
        if raw.startswith("Dumping ") and (held is None or after_blank):  # a block's head, where a block begins: first,
            if held is not None:  # or after the blank line -- even one a string the quotes leave open took in
                yield held
            yield raw
            held, state, known = None, "", True
            continue
        if held is not None and not known:  # read only before a line that is no node's: none on qb's unit
            state, known = open_quote(held), True
        if held is not None and state:  # a quoted text a lambda's body continues on this line: one line, read whole
            census.joined_strings += state == '"'  # a string's line break (an attribute's, printed raw)
            held = held.rstrip("\r\n") + " " + raw
            state = open_quote(raw, state)
            census.joined += 1
        elif not raw.strip():  # the blank line after a block
            if held is not None:
                yield held
            held, state, known = None, "", True
        elif held is None and AST_ROOT_LINE_RE.match(raw):  # the root of the dump, or of a block (after its line)
            held, held_at, state, known, marks = raw, n, "", False, [None]
        elif raw.startswith(DUMP_MARK):
            raise Failure("the compiler printed a record's layout inside its AST dump: the census cannot read it")
        else:
            raw_attr = held is not None and '"' in held and prints_raw(node_kind(held))
            raise Failure("the AST dump of the %s mode is not read as expected: its line %d is no node's line and "
                          "continues no quoted text of the line above -- %r (after line %d, %r)%s: the census cannot "
                          "be trusted" % (
                              mode, n, raw.rstrip()[:160], held_at, (held or "").rstrip()[:120],
                              (" -- %s, whose string clang prints raw: a quote escaped in it (`\\\"`) ends it there and a "
                               "line break puts its rest on a line of its own -- write that string without the escaped "
                               "quote, or on one line" % said_of(held)) if raw_attr
                              else (" -- the line above is %s" % said_of(held)) if held is not None else ""))
    if held is not None:
        yield held
AST_POINTERS_RE = re.compile(r"(?: (?:(?:prev|parent) )?0x[0-9a-fA-F]+)*")
# A node's own address, its semantic parent's (a definition out of its scope); a prior declaration's is skipped.
AST_ADDR_RE = re.compile(r"(?:(prev|parent) )?(0x[0-9a-fA-F]+)")
AST_ADDRESSED = frozenset(("CXXRecordDecl", "ClassTemplatePartialSpecializationDecl", "ClassTemplateSpecializationDecl",
                           "ClassTemplateDecl", "NamespaceDecl", "FunctionTemplateDecl", "FunctionDecl",
                           "TypeAliasTemplateDecl", "VarTemplateDecl",
                           "CXXMethodDecl", "CXXConstructorDecl", "CXXDestructorDecl", "CXXConversionDecl",
                           "CXXDeductionGuideDecl"))
# A place as clang prints it, each relative to the last one it printed: `<file>:L:C` when the file changed, `line:L:C`
# when the line did, `col:C` otherwise; `<invalid sloc>` for none. A file may be `<scratch space>` or `<built-in>`.
AST_LOC_RE = re.compile(r"line:(\d+):(\d+)|col:(\d+)|<invalid sloc>|(<[^<>]*>|[^\s<>,=][^<>,=]*?):(\d+):(\d+)")
AST_VIRTUAL_RE = re.compile(r" virtual(?: |$)")
# What Apple clang 21's driver prints when its dumper crashes, each alone a crash: the frontend killed by a signal.
AST_CRASH_RE = re.compile(r"unable to execute command: Segmentation fault|failed due to signal")
APPLE_CLANG = "Apple clang version"  # the first line of `--version` of the one compiler whose crash is a skip
# What clang prints when its output cannot be written, and the reasons that are no room.
AST_WRITE_RE = re.compile(r"IO failure on output stream: (.*)")
NO_ROOM = frozenset(os.strerror(e) for e in (errno.ENOSPC, errno.EFBIG, getattr(errno, "EDQUOT", errno.ENOSPC)))


def compiler_version(compiler: str) -> str:
    """The compiler's first line of --version, or its path."""
    try:
        proc = subprocess.run([compiler, "--version"], capture_output=True, text=True, timeout=60)
        first = proc.stdout.strip().splitlines()
        return "%s (%s)" % (compiler, first[0].strip()) if first else compiler
    except (OSError, subprocess.SubprocessError):
        return compiler
AST_POLYMORPHIC_RE = re.compile(r" polymorphic(?: |$)")
AST_QUOTED_RE = re.compile(r"'([^']*)'")
AST_SCOPES = frozenset(("TranslationUnitDecl", "NamespaceDecl", "LinkageSpecDecl", "ExportDecl", "ClassTemplateDecl",
                        "CXXRecordDecl", "ClassTemplatePartialSpecializationDecl", "ClassTemplateSpecializationDecl"))
AST_RECORDS = frozenset(("CXXRecordDecl", "ClassTemplatePartialSpecializationDecl", "ClassTemplateSpecializationDecl"))
AST_TEMPLATE_PARMS = frozenset(("TemplateTypeParmDecl", "NonTypeTemplateParmDecl", "TemplateTemplateParmDecl"))
# A template parameter's node ends with its depth and its index, then ` ...` where it is a pack, then its name where it
# has one -- of each kind: `class depth 0 index 0 ... Ts`, `'int' depth 0 index 1 ... Ns` (a non-type parameter's type
# printed BEFORE it), `depth 0 index 1 ... Tts`. A node that does not end so -- a name of another character than an
# ASCII letter, digit or `_` (a letter outside ASCII, `$`) -- is not read: whether it is a pack unknown, refused.
AST_PARM_TAIL_RE = re.compile(r" depth \d+ index \d+( \.\.\.)?(?: [A-Za-z_]\w*)?$", re.ASCII)
# The templates whose parameters' defaults the census reads, each into its own set: a class template's, an alias
# template's (both held by --default-arguments), a variable template's (refused)
AST_DEFAULTED = {"ClassTemplateDecl": "defaulted", "TypeAliasTemplateDecl": "defaulted_alias",
                 "VarTemplateDecl": "defaulted_variable", "FunctionTemplateDecl": "defaulted_function"}
# The namespace, in the first --namespace, the census writes the defaults' uses in: one a line -- `using u<N> = <use>;`,
# what the use writes, and the explicit instantiation of an empty function template of its own whose argument is the
# use, `qb_abi_layout_use_<N><u<N>>`: the compiler's mangled name of it is the specialization the use names, every
# argument resolved to any depth (an alias seen through), the one thing compared between the modes.
USES_NAMESPACE = "abi_layout_default_uses"
USES_HEADER = "abi-layout-default-uses.h"
USES_FUNCTION = "qb_abi_layout_use_"
USES_LAID = "_laid"  # the suffix of a use's second function: instantiated where the use is laid out
USES_OPEN = "_open"  # and of its third: instantiated where the use names a class the unit cannot complete
AST_ADDRESS_RE = re.compile(r"0x[0-9a-fA-F]+")
AST_METHODS = frozenset(("CXXMethodDecl", "CXXDestructorDecl", "CXXConversionDecl"))
AST_BASES = frozenset(("public", "protected", "private", "virtual"))
AST_TAGS = frozenset(("struct", "class", "union", "__interface"))
# What clang prints about a declaration around its name: before it, whether it is imported, hidden, implicit, used or
# referenced, or invalid (clang 23 prints a namespace the TU names `referenced`); after it, from clang 23, its linkage.
AST_FLAGS = frozenset(("imported", "hidden", "implicit", "used", "referenced", "invalid"))
AST_INSTANTIATED = frozenset(("implicit_instantiation", "explicit_instantiation_definition",
                              "explicit_instantiation_declaration"))
BODY_KINDS = ("class template", "partial specialization", "member template", "member class", "local class",
              "member specialization")
# A function's node: it is named in the dump after its place and its flags, before its type (`'void ()'`).
AST_FUNCTIONS = frozenset(("FunctionDecl", "CXXMethodDecl", "CXXConstructorDecl", "CXXDestructorDecl",
                           "CXXConversionDecl", "CXXDeductionGuideDecl"))
# What a body may hold that occupies or orders storage, in the compiler's words: a FieldDecl (a bit-field is one),
# a base, a virtual function -- written so, or an override -- and an alignment the record itself declares.
FACTS = ("a data member", "a base", "a virtual function", "an alignment")


class Body:
    """A body of the tree's headers that becomes a record only by instantiation: a class template's definition, a
    partial specialization, a member template, a member class of one of these, at any depth, wherever it is defined
    (a member class or template defined out of its class is its class's). It is its PLACE and its qualified name
    together, one node of each mode's dump, which its address names again wherever clang prints it -- two bodies one
    macro writes share a place and are two bodies. The place is its name's, or, where the name has none of the tree's (a name a macro pastes
    is spelled in clang's `<scratch space>`), the first place of its declaration's range."""

    def __init__(self, place: tuple[str, int, int], kind: str, name: str, spelling: str = "", tag: str = "struct") -> None:
        self.place, self.kind, self.name = place, kind, name
        self.spelling = spelling or name  # as C++ names it, `<...>` where a template's arguments go
        self.tag = tag  # its class key: an explicit instantiation of it spells it
        self.facts: dict[str, set[str]] = {}  # mode -> what it holds there; a mode is a key where the body is defined
        self.laid: set[str] = set()  # modes whose TU holds a complete record made from it
        self.nodes: dict[str, set[str]] = {}  # mode -> the definition nodes of that mode's dump that are this body
        self.functions = False  # it declares a member function of its own (a constructor too)
        self.generic = False  # a local class of a generic lambda: its use calls that lambda
        self.variable = False  # a local class of a variable template's initializer: its use names the variable
        self.end = None  # the last place of its definition's range, as the compiler gives it
        self.start = None  # a local class's: the first line of its function's declaration, where its digest begins
        self.via = None  # its function is no use's to name: ("local", the member of a local class), ("friend", class)

    def where(self) -> str:
        return "%s:%d" % self.place[:2]

    def needs(self) -> set[str]:
        return set().union(*self.facts.values()) if self.facts else set()


class Made:
    """A specialization the TU instantiates, for the explicit instantiations' rule: the body it was made from
    (resolved at the end of its mode), whether it is polymorphic, instantiated whole, and what its template arguments
    print."""

    def __init__(self, explicit: bool) -> None:
        self.explicit = explicit
        self.body: Body | None = None
        self.outer: Made | None = None  # a member class's: the specialization (or member class) it is made in
        self.member = ""  # a member class's own name
        self.target: str | None = None  # `instantiated_from 0x..`: the pattern's address (clang 22 and later)
        self.key: tuple | None = None  # its injected class name's place and qualified name (every clang)
        self.polymorphic = False
        self.arguments: list[str] = []  # the direct template arguments, as printed
        self.text: list[str] = []  # every line of its template arguments, the types they name


class _Frame:
    __slots__ = ("depth", "kind", "name", "role", "body", "inst", "local", "made", "argument_of", "tmpl", "qual",
                 "spell", "in_record", "pending_key", "addr", "text", "at", "first", "via", "begin")

    def __init__(self, depth: int, kind: str, name: str, role: str, body: Body | None, inst: bool, local: bool,
                 made: Made | None = None, argument_of: Made | None = None, qual: str = "", spell: str = "",
                 in_record: bool = False) -> None:
        self.depth, self.kind, self.name, self.role, self.body, self.inst, self.local = (
            depth, kind, name, role, body, inst, local)
        self.made, self.argument_of = made, argument_of
        self.tmpl = False  # a template's body: its name takes arguments
        self.qual, self.spell = qual, spell  # the scope this node opens: its qualified name, and as C++ spells it
        self.in_record = in_record  # a ClassTemplateDecl whose scope is a record: its body is a member template
        self.pending_key = None  # a specialization's injected class name, until read
        self.addr: str | None = None  # the node's own address in this mode's dump
        self.text = ""  # a LambdaExpr's line: the name clang gives its closure, `(lambda at <place>)`
        self.at = None  # a class, alias or variable template's place in the tree, where it has one
        self.first = None  # a class template's: the place of the first declaration of its chain in the tree
        self.via = None  # a function no use names by its spelling: ("local", member) or ("friend", its class)


def _path_key(path: str) -> str:
    return os.path.normcase(os.path.realpath(path))


def _join(scope: str, name: str) -> str:
    return scope + "::" + name if scope and name else (name or scope)


class Census:
    """What the AST of every mode says of the tree's bodies."""

    def body_digest(self, body: "Body") -> str | None:
        """The digest of a body's own lines: from its name's line -- a local class's, from the line where the compiler
        begins its function's own declaration (a function template's head and a requires-clause above it are not in
        it) -- to the last line of its definition's range (where that is in its own header), each stripped; None where
        the header cannot be read."""
        path = os.path.join(self.root, body.place[0])
        if path not in self._text:
            try:
                with open(path, encoding="utf-8", errors="replace") as f:
                    self._text[path] = f.read().split("\n")
            except OSError:
                self._text[path] = None
        lines = self._text[path]
        if lines is None:
            return None
        last = body.place[1]
        if body.end and body.end[0] and _path_key(body.end[0]) == _path_key(path) and body.end[1] >= last:
            last = body.end[1]
        return lines_digest(lines[(body.start or body.place[1]) - 1:last])

    def __init__(self, tree: dict[str, str], stub_headers: list[str]) -> None:
        self.tree = tree  # a header's normalised path -> its name in the tree
        self.stub_headers = {_path_key(h) for h in stub_headers}  # the instantiation header's and the canary's
        self.bodies: dict[tuple, Body] = {}  # (place, qualified name) -> the body
        self.specializations: dict[str, list[Made]] = {}  # mode -> the specializations instantiated
        self.stubs: set[str] = set()  # the qualified names of the records the instantiation header declares
        self.explicit_specializations: set[tuple] = set()
        self.canary_scopes: tuple[str, ...] = ()  # the canary's namespaces and global names: the script's own
        self.intruders: set[str] = set()  # a record defined there by another header than the canary's
        # The total listing, read in the whole dump alone: every record-definition node placed in a header of the
        # tree, by its address -- what it is, where, and whether a template stands above it.
        self.listing: dict[str, dict] = {}
        self.conflicts: dict[tuple, set[str]] = {}  # (place, qualified name) -> the modes two nodes of it share it
        self.local_names: dict[str, dict[str, bool]] = {}  # a named local class's bare name -> {address: made}
        # a class template of the tree's headers that carries a default template argument, in some declaration ->
        # the places of its declarations that do; an alias template's, a variable template's (no list holds that)
        self.defaulted: dict[str, set[tuple[str, int, int]]] = {}
        self.defaulted_alias: dict[str, set[tuple[str, int, int]]] = {}
        self.defaulted_function: dict[str, set[tuple[str, int, int]]] = {}  # counted: a function's name carries them
        # The defaults' uses (--default-arguments), per mode: each use the census writes -> what the dump says of it
        # (the template it names, the arguments it writes); a template's node -> its parameters; each use's function
        # -> the mangled names the compiler gave its explicit instantiation (the second compile's JSON dump)
        self.uses_scope = ""  # the namespace the census writes the uses in
        self.root = ""  # the include root: a body's lines are read there for its digest
        self._text: dict[str, list[str] | None] = {}
        self.uses: dict[str, dict[str, dict]] = {}  # `u<line>` a line's, `c<n>` the canary's
        self.names: dict[str, dict[str, list[str]]] = {}
        self.tparams: dict[str, dict[str, list]] = {}
        self.closure_defaults: dict[str, set[tuple[str, int, int]]] = {}  # a template whose default holds a closure
        self.defaulted_variable: dict[str, set[tuple[str, int, int]]] = {}
        self.scope_names: set[str] = set()  # the records of namespace or class scope the whole dump defines, any header's
        self.inline_scopes: set[str] = set()  # the inline namespaces: a layout's name leaves them out
        self.lines = 0
        self.joined = 0  # the dump's lines that continue a node's quoted text (a lambda's body printed in a type)
        self.joined_strings = 0  # of them, the lines that continue a string (an attribute's, printed raw)
        self.dumps_removed = 0  # the AST dumps read and removed once read
        self.largest_dump = 0  # bytes
        self._rel: dict[str, str | None] = {}
        self._stub: dict[str, bool] = {}
        self._source: dict[str, list[str] | None] = {}

    def rel(self, path: str) -> str | None:
        """A printed path's header name in the tree, or None: one place whichever spelling of its path a mode printed,
        a link or `..` in it (`qb/io/async/../system/sys__socket.h`)."""
        if path not in self._rel:
            self._rel[path] = self.tree.get(_path_key(path))
        return self._rel[path]

    def is_stub_header(self, path: str) -> bool:
        if path not in self._stub:
            self._stub[path] = _path_key(path) in self.stub_headers
        return self._stub[path]

    def place(self, loc: tuple[str, int, int] | None) -> tuple[str, int, int] | None:
        if loc is None or not loc[0]:
            return None
        rel = self.rel(loc[0])
        return (rel, loc[1], loc[2]) if rel else None

    def identifier_at(self, loc: tuple[str, int, int] | None) -> str | None:
        """The identifier the source holds at a place clang printed, or "" where it holds none (a brace: an unnamed
        namespace), or None where the source cannot be read (`<scratch space>`)."""
        if loc is None or not loc[0] or loc[0].startswith("<"):
            return None
        if loc[0] not in self._source:
            try:
                with open(loc[0], encoding="utf-8", errors="replace") as f:
                    self._source[loc[0]] = f.read().split("\n")
            except OSError:
                self._source[loc[0]] = None
        text = self._source[loc[0]]
        if text is None or not 0 < loc[1] <= len(text):
            return None
        m = IDENTIFIER_RE.match(text[loc[1] - 1], loc[2] - 1)
        return m.group(0) if m else ""


IDENTIFIER_RE = re.compile(r"[A-Za-z_]\w*")


def _balanced(text: str, start: int) -> int:
    """The index of the `>` that closes the `<` at `start`."""
    level = 0
    for i in range(start, len(text)):
        c = text[i]
        if c == "<":
            level += 1
        elif c == ">":
            level -= 1
            if not level:
                return i
    return len(text)


def _record_words(words: list[str], ident: str | None = None) -> tuple[bool, str, str, list[str]] | None:
    """A record's words after its place, as clang prints them: the flags (`implicit`, `used`, `referenced`, ...) BEFORE
    its class key, then its name, then what it is (`definition`, `instantiated_from 0x..`, how it was instantiated, a
    linkage). Returns (implicit, tag, name, the words after the name), or None without a class key. A name is never
    read as a flag nor a flag as a name: `struct implicit definition` is a record named `implicit`. Whether it has a
    name is the source's to say where it can be read (`ident`, the identifier at its place: an unnamed record's place
    is its class key): `struct definition` is an unnamed record's definition or the declaration of one named
    `definition`, and only the source tells them apart; where it cannot be read, the words decide."""
    k = next((i for i, w in enumerate(words) if w in AST_TAGS), None)
    if k is None:
        return None
    implicit = "implicit" in words[:k]
    after = words[k + 1:]
    if ident is not None:
        unnamed = ident in AST_TAGS or not ident or not after
    else:
        unnamed = not after or after[0].startswith("0x") or after[0].endswith("-linkage") \
            or (after[0] == "instantiated_from" and len(after) > 1 and after[1].startswith("0x")) \
            or (after[0] == "definition" and "definition" not in after[1:])
    if unnamed:
        return implicit, words[k], "", after
    return implicit, words[k], after[0], after[1:]


def _scopes(qualified: str) -> list[str]:
    """A qualified name's parts, each without its template arguments (`qb::outer<int>::member` -> qb, outer, member)."""
    parts, level, cur = [], 0, ""
    i = 0
    while i < len(qualified):
        c = qualified[i]
        if c in "<(":
            level += 1
        elif c in ">)" and level:
            level -= 1
        elif c == ":" and not level and qualified.startswith("::", i):
            parts.append(cur)
            cur = ""
            i += 2
            continue
        if not level and c not in ">)":
            cur += c
        i += 1
    parts.append(cur)
    return [p for p in parts if p]


def _namespace_name(words: list[str], loc: tuple[str, int, int] | None, census: Census) -> str:
    """A namespace's name: the identifier its source holds at its place (an unnamed namespace's place is its brace),
    whatever words the dump prints around it (`used`, `hidden`, `nested` are names a header may give); where the source
    cannot be read, the last word that is no flag of the dump's after a namespace's name."""
    ident = census.identifier_at(loc)
    if ident is not None:
        return ident if ident not in ("namespace", "inline") else ""
    rest = [w for w in words if not w.endswith("-linkage")]
    while rest and rest[-1] in ("inline", "nested"):
        rest.pop()
    return rest[-1] if rest and rest[-1] not in AST_FLAGS else ""


def read_ast(lines, mode: str, census: Census) -> None:
    """Read clang's `-ast-dump` text into the census: the bodies of the tree, what each holds in this mode, the
    complete records the TU made from each, and the specializations it instantiated, polymorphic or not, every line
    held to the dump's grammar (dump_lines). A body is its place and qualified name, its node printed again the same
    body by its address; a record made from it names its node (`instantiated_from 0x..`: a member class's, a local
    class's) or carries its place and qualified name (a specialization's injected class name); both are resolved once
    the mode is read, whatever the order the dump prints them in. The filtered dump (`Dumping <name>:`
    blocks) and the whole dump (one `TranslationUnitDecl`) give the same bodies: a block's root is given the scope its
    header names, so a body is named the same in both."""
    cur_file, cur_line = None, 0
    stack: list[_Frame] = []
    specs = census.specializations.setdefault(mode, [])
    addr_body: dict[str, Body] = {}  # this mode's nodes of a body: its pattern, its template
    addr_scope: dict[str, tuple[str, str, bool]] = {}  # a scope's node -> (qualified name, spelling, a record?)
    prior: dict[str, str] = {}  # a node -> the declaration of the same entity printed before it (its `prev 0x..`)
    qual_spell: dict[str, str] = {}  # a record's qualified name -> its spelling, for a block's root
    made_addrs: list[str] = []
    made_keys: list[tuple] = []
    root = ("", "")  # the scope a `Dumping` block's root sits in
    unnamed_at: dict[int, str] = {}  # at a depth, the unnamed record just read: the declarator after it names it
    chain_first: dict[str, tuple | None] = {}  # a class template's node -> its chain's first declaration's place
    tparams = census.tparams.setdefault(mode, {})
    uses = census.uses.setdefault(mode, {})
    dflt_seen: set[str] = set()  # the parameters (their nodes' addresses) whose default is counted
    use_cap: list = []  # [depth, the use's record]
    dflt_cap: list = []  # [depth, the template's qualified name, its place]: a class or alias template's default read

    def printed_place(m) -> tuple | None:
        rel = census.rel(m.group(2))
        return (m.group(1), rel, int(m.group(3)), int(m.group(4))) if rel else None
    whole_dump = False  # the whole TU's dump (TranslationUnitDecl): the total listing is read there

    def where(loc, begin) -> tuple[str, int, int] | None:
        return census.place(loc) or census.place(begin)

    def pop_to(depth: int) -> None:
        while stack and stack[-1].depth >= depth:
            stack.pop()

    range_last = None  # the last place of the range `track` read last

    def track(text: str, start: int, end: int):
        nonlocal cur_file, cur_line, range_last
        first = None
        for t in AST_LOC_RE.finditer(text, start, end):
            if t.group(4) is not None:
                cur_file, cur_line = t.group(4), int(t.group(5))
                here = (cur_file, cur_line, int(t.group(6)))
            elif t.group(1) is not None:
                cur_line = int(t.group(1))
                here = (cur_file, cur_line, int(t.group(2)))
            elif t.group(3) is not None:
                here = (cur_file, cur_line, int(t.group(3)))
            else:
                here = None
            if first is None:
                first = here
            range_last = here
        return first

    def place_of(text: str) -> str:
        """The header and the line the first place of a node's range names, as the reader's places stand (a place is
        printed relative to the one before it): `<header>:<line>`, or nothing where none can be said."""
        at = text.find(" <")
        t = AST_LOC_RE.search(text, at + 2) if at >= 0 else None
        if t is None or t.group(0) == "<invalid sloc>":
            return ""
        path, line = (t.group(4), int(t.group(5))) if t.group(4) is not None else (
            cur_file, int(t.group(1)) if t.group(1) is not None else cur_line)
        return "%s:%d" % (census.rel(path) or path, line) if path else ""

    for raw in dump_lines(lines, mode, census, place_of):
        if raw.startswith("TranslationUnitDecl"):
            whole_dump = True
        if raw.startswith("Dumping "):
            pop_to(0)
            cur_file, cur_line = None, 0  # every dump of the filter's restarts the relative places
            parts = [p for p in _scopes(raw[8:].rstrip().rstrip(":")) if not p.startswith("(anonymous")]
            scope = "::".join(parts[:-1])
            root = (scope, qual_spell.get(scope, scope))
            continue
        m = AST_NODE_RE.match(raw)
        if not m:  # a blank line, a child that is none (`<<<NULL>>>`): held to the grammar, nothing to read
            continue
        prefix, kind, rest = m.groups()
        depth = len(prefix) // 2
        pos = AST_POINTERS_RE.match(rest).end()
        addr = semantic = prev = None
        if kind in AST_ADDRESSED:  # a scope's node: its own address, its semantic parent's, its prior declaration's
            for k, a in AST_ADDR_RE.findall(rest, 0, pos):
                if not k:
                    addr = a
                elif k == "parent":
                    semantic = a
                elif k == "prev":
                    prev = a
            if addr and prev:
                prior[addr] = prev

        loc = begin = None
        if rest.startswith(" <", pos):
            end = _balanced(rest, pos + 1)
            begin = track(rest, pos + 2, end)
            pos = end + 1
            if kind.endswith("Decl") and rest.startswith(" ", pos):
                t = AST_LOC_RE.match(rest, pos + 1)
                if t:
                    if t.group(4) is not None:
                        cur_file, cur_line = t.group(4), int(t.group(5))
                        loc = (cur_file, cur_line, int(t.group(6)))
                    elif t.group(1) is not None:
                        cur_line = int(t.group(1))
                        loc = (cur_file, cur_line, int(t.group(2)))
                    elif t.group(3) is not None:
                        loc = (cur_file, cur_line, int(t.group(3)))
                    pos = t.end()
        pop_to(depth)
        parent = stack[-1] if stack else None
        # a use the census wrote: the first template-id's written arguments and the template it names (what the use
        # names is the compiler's mangled name of it, read from the second compile)
        if use_cap and depth <= use_cap[0]:
            use_cap.clear()
        if use_cap:
            u = use_cap[1]
            if kind == "TemplateSpecializationType" and u["tst"] is None:
                u["tst"] = depth
            elif u["tst"] is not None and kind == "TemplateArgument" and depth == u["tst"] + 1:
                u["written"] += 1
            elif u["tst"] is not None and depth == u["tst"] + 2 and u["decl"] is None \
                    and parent is not None and parent.kind == "name" \
                    and kind in ("ClassTemplateDecl", "TypeAliasTemplateDecl"):
                u["decl"] = addr
        # a class or an alias template's default that holds a closure: its mangled name is one whatever the closure
        # does (`3lamIiXtlNS1_UlvE_EEE` in every mode), so no use's name can tell what it chooses
        if dflt_cap and depth <= dflt_cap[0]:
            dflt_cap.clear()
        if dflt_cap and kind == "LambdaExpr":
            census.closure_defaults.setdefault(dflt_cap[1], set()).add(dflt_cap[2])
        enc_qual, enc_spell = (parent.qual, parent.spell) if parent else root
        enc_record = parent is not None and parent.kind in AST_RECORDS
        if semantic is not None and semantic in addr_scope:  # defined out of its scope: the scope it belongs to
            enc_qual, enc_spell, enc_record = addr_scope[semantic]
        argument_of = None
        if parent is not None:
            b = parent.body
            if b is not None:
                facts = b.facts[mode]
                if kind == "FieldDecl":
                    facts.add(FACTS[0])
                elif kind in AST_BASES:
                    facts.add(FACTS[1])
                elif kind in AST_METHODS and AST_VIRTUAL_RE.search(rest.rsplit("'", 1)[-1]):
                    facts.add(FACTS[2])
                elif kind == "DefinitionData" and AST_POLYMORPHIC_RE.search(rest):
                    facts.add(FACTS[2])
                elif kind == "AlignedAttr":
                    facts.add(FACTS[3])
            if kind in AST_TEMPLATE_PARMS and parent.kind in AST_DEFAULTED and parent.addr:
                tp = tparams.setdefault(parent.addr, [_join(parent.qual, parent.name), parent.kind, 0, 0, False])
                tp[2] += 1
                tail = AST_PARM_TAIL_RE.search(rest.rstrip())
                # whether the template has a pack: True as soon as one parameter is, unknown (None) where one is not read
                tp[4] = True if tp[4] is True or (tail is not None and tail.group(1)) else \
                    None if tp[4] is None or tail is None else False
            if kind == "TemplateArgument" and parent.kind in AST_TEMPLATE_PARMS and len(stack) > 1 \
                    and stack[-2].kind in AST_DEFAULTED:
                if stack[-2].addr in tparams and parent.addr and parent.addr not in dflt_seen:
                    dflt_seen.add(parent.addr)
                    tparams[stack[-2].addr][3] += 1
                if stack[-2].at and not stack[-2].inst:
                    # a template parameter's own default (`inherited from` a declaration before: a default all the
                    # same), in the set of the template's kind -- the node says it, never a name; a class template's
                    # by the first declaration of its chain (two templates of one name are two chains)
                    getattr(census, AST_DEFAULTED[stack[-2].kind]).setdefault(
                        _join(stack[-2].qual, stack[-2].name), set()).add(stack[-2].first or stack[-2].at)
                    if stack[-2].kind in ("ClassTemplateDecl", "TypeAliasTemplateDecl"):
                        dflt_cap[:] = [depth, _join(stack[-2].qual, stack[-2].name), stack[-2].first or stack[-2].at]
            if kind == "DefinitionData" and rest.split(None, 1)[:1] == ["lambda"] and parent.kind == "CXXRecordDecl":
                # a closure's class wherever clang prints it: under its LambdaExpr, and as a member of the namespace
                # or the class that holds its declaration (a default argument's, a default member initializer's, a
                # lambda in a member's type)
                parent.role = "closure"
                if whole_dump and parent.addr in census.listing:
                    census.listing[parent.addr]["closure"] = True
            if b is not None and (kind in AST_FUNCTIONS or kind == "FunctionTemplateDecl") \
                    and " implicit " not in rest[pos:].split("'", 1)[0] + " ":
                b.functions = True
            elif kind in ("OverrideAttr", "FinalAttr") and parent.kind in AST_METHODS and len(stack) > 1 \
                    and stack[-2].body is not None:
                stack[-2].body.facts[mode].add(FACTS[2])
            if parent.made is not None:
                if kind == "DefinitionData" and AST_POLYMORPHIC_RE.search(rest):
                    parent.made.polymorphic = True
                elif parent.made.outer is not None and (kind in AST_METHODS or kind == "CXXConstructorDecl") \
                        and " explicit_instantiation_definition" in rest:
                    parent.made.explicit = True
                elif kind == "TemplateArgument":
                    argument_of = parent.made
                    value = rest.split(" integral ", 1)[1].strip() if " integral " in rest else None
                    quoted = [value[1:-1]] if value and value[0] == value[-1] == "'" else AST_QUOTED_RE.findall(rest)
                    if quoted:
                        parent.made.arguments.append(quoted[0])
            if parent.argument_of is not None:
                argument_of = parent.argument_of
            if argument_of is not None:
                argument_of.text.append(rest)
            if parent.pending_key is not None and kind == "CXXRecordDecl":
                rw = _record_words(rest[pos:].split())
                if rw is not None and rw[0]:  # the injected class name: made from the body of that place and name
                    key = (where(loc, begin), parent.qual)
                    made_keys.append(key)
                    if parent.made is not None:
                        parent.made.key = key
                    parent.pending_key = None
        inst = parent.inst if parent else False
        local = (parent.local or parent.kind not in AST_SCOPES) if parent else False
        if kind not in AST_RECORDS and kind not in ("ClassTemplateDecl", "NamespaceDecl"):
            # templated code: a function template, or a function whose semantic parent is a body -- a member function
            # of a class template defined out of its class is printed at namespace level, `parent 0x..` its class
            role = "templated" if kind in ("FunctionTemplateDecl", "VarTemplateDecl") \
                or (semantic is not None and semantic in addr_body) else "other"
            if kind in ("FunctionTemplateDecl", "VarTemplateDecl"):
                inst = False  # a template's pattern: dependent, under an instantiation too, until a specialization
            if kind.endswith("Decl") and AST_INSTANTIATED.intersection(rest.rsplit("'", 1)[-1].split()):
                inst = True  # an instantiated function: its local classes are made, not bodies
            qual, spell = enc_qual, enc_spell
            via = None  # a function no use names by its spelling (below)
            if kind in AST_FUNCTIONS and parent is not None and (
                    parent.role == "closure" or (parent.kind == "FunctionTemplateDecl" and len(stack) > 1
                                                 and stack[-2].role == "closure")):
                pass  # a closure's call operator, a generic one's too: a local class of a lambda is its function's
            elif kind in AST_FUNCTIONS:  # a local class of it is named `<function>()::<class>`
                head = rest[pos:].split("'", 1)[0]
                if "<deduction guide for " in head:  # a deduction guide: named as clang names it
                    fname = head[head.index("<deduction guide for "):head.index(">", head.index("<deduction")) + 1]
                else:
                    fname = head[head.index("operator"):].strip() if "operator" in head.split() \
                        or " operator" in head else (head.split() or [""])[-1]
                qual = _join(enc_qual, fname + "()")
                templated = parent is not None and parent.kind == "FunctionTemplateDecl"
                spell = _join(enc_spell, fname + ("<...>" if templated else ""))
                outer_fn = next((f for i, f in enumerate(stack) if f.kind in AST_FUNCTIONS
                                 and not (i and stack[i - 1].role == "closure")), None)
                friend_of = next((f for f in reversed(stack) if f.kind in AST_RECORDS), None) \
                    if parent is not None and parent.kind == "FriendDecl" else None
                if outer_fn is not None:  # a member function of a local class: its function is what a use names
                    spell, via = outer_fn.spell, ("local", fname)
                elif friend_of is not None:  # a friend defined in its class: no qualified name names it
                    spell, via = fname, ("friend", friend_of.spell)
            named = [w for w in rest[pos:].split() if not w.endswith("-linkage")]  # clang 23 prints a linkage last
            if kind in ("VarTemplateDecl", "TypeAliasTemplateDecl", "FunctionTemplateDecl") and named:
                head = rest[pos:].split("'", 1)[0]
                own = head[head.index("<deduction guide for "):head.index(">", head.index("<deduction guide for ")) + 1] \
                    if "<deduction guide for " in head else named[-1]  # a guide: named as clang names it
            elif kind == "VarDecl":  # a variable's name: the last word before its quoted type
                words = rest[pos:].split("'", 1)[0].split()
                own = next((w for w in reversed(words) if not w.endswith("-linkage")), "")
            else:
                own = ""
            frame = _Frame(depth, kind, own, role, None, inst, local, argument_of=argument_of, qual=qual, spell=spell)
            if kind in AST_FUNCTIONS:
                frame.via = via
                frame.begin = census.place(begin) or census.place(loc)  # where a local class's digest begins
            if kind in ("VarTemplateDecl", "TypeAliasTemplateDecl", "FunctionTemplateDecl"):
                # a template of the tree's has its place: never one the compiler makes (an implicit deduction guide),
                # never a member template's copy in a specialization (its pattern is the tree's, counted once)
                made = (parent is not None and parent.inst) or (
                    kind == "FunctionTemplateDecl" and "implicit" in rest[pos:].split("'", 1)[0].split())
                frame.at = None if made else where(loc, begin)
                frame.addr = addr
            elif kind in AST_TEMPLATE_PARMS:  # a parameter's own node: its default is counted once
                m_addr = AST_ADDRESS_RE.match(rest.lstrip())
                frame.addr = m_addr.group(0) if m_addr else None
            if kind == "TypeAliasDecl" and parent is not None and parent.kind == "NamespaceDecl" \
                    and census.uses_scope and parent.qual == census.uses_scope:
                name = rest[pos:].split("'", 1)[0].split()
                if "'" in rest and name and name[-1][:1] in ("u", "c") and name[-1][1:].isdigit():
                    u = uses[name[-1]] = {"tst": None, "written": 0, "decl": None}
                    use_cap[:] = [depth, u]
            if kind == "LambdaExpr":
                frame.text = rest
            elif kind in ("FieldDecl", "VarDecl", "TypedefDecl", "TypeAliasDecl") and unnamed_at.get(depth):
                # the declarator after an unnamed record's definition names it as clang does: its printed place
                m = AST_PRINTED_RE.search(rest)
                e = census.listing.get(unnamed_at[depth])
                if m and e is not None and m.group(1) in ("unnamed", "anonymous"):
                    e["printed"] = printed_place(m)
            unnamed_at.pop(depth, None)
            stack.append(frame)
            continue
        words = rest[pos:].split()
        unnamed_at.pop(depth, None)
        if kind == "NamespaceDecl":
            name = _namespace_name(words, loc, census)
            frame = _Frame(depth, kind, name, "scope", None, inst, local, qual=_join(enc_qual, name),
                           spell=_join(enc_spell, name))
            if "inline" in words:
                census.inline_scopes.add(frame.qual)
            if addr:
                addr_scope[addr] = (frame.qual, frame.spell, False)
            stack.append(frame)
            continue
        if kind == "ClassTemplateDecl":
            named = [w for w in words if not w.endswith("-linkage")]
            name = named[-1] if named else ""  # always named, its name last: flags before it are flags
            frame = _Frame(depth, kind, name, "scope", None, inst, local, qual=enc_qual, spell=enc_spell,
                           in_record=enc_record)
            frame.addr = addr
            frame.at = where(loc, begin)
            frame.first = chain_first[addr] = (chain_first.get(prev) if prev else None) or frame.at
            stack.append(frame)
            if addr:
                addr_scope[addr] = (enc_qual, enc_spell, enc_record)
            continue
        rw = _record_words(words, census.identifier_at(loc) if census.place(loc) else None)
        implicit, tag, name, after = rw if rw is not None else (False, "struct", "", words)
        definition = "definition" in after
        qual = _join(enc_qual, name)
        role, body, spec = "scope", None, None
        spell = _join(enc_spell, name)
        if definition and census.canary_scopes and not inst and not implicit \
                and any(qual == c or qual.startswith(c + "::") for c in census.canary_scopes):
            here = where(loc, begin)  # placed as the census places a body: its name's place, or its range's
            if not here or here[0] != CANARY_HEADER:
                here = here or (loc and loc[0] and (os.path.basename(loc[0]), loc[1], loc[2]))
                census.intruders.add("`%s` at %s" % (qual, "%s:%d" % here[:2] if here else "no place"))
        if definition:
            marks = set(after)
            target = after[after.index("instantiated_from") + 1] if "instantiated_from" in after[:-1] else None
            if kind == "CXXRecordDecl" and not implicit and addr and addr in addr_body:
                # a node read before, printed again where an instantiation stands above (the LambdaExpr's own
                # statement of a generic lambda's call operator): the body it was read as, never a record made
                role, body = "pattern", addr_body[addr]
                body.facts.setdefault(mode, set())
            elif kind == "ClassTemplateSpecializationDecl" and AST_INSTANTIATED.intersection(marks):
                role, inst = "inst", True
                if not local:
                    spec = Made("explicit_instantiation_definition" in marks)
                    specs.append(spec)  # made from the body its injected class name's place and name key
            elif inst and kind in ("CXXRecordDecl", "ClassTemplateSpecializationDecl") and not implicit:
                role = "inst"  # a member class of a specialization (an explicit one too), a local class of a function
                if target:
                    made_addrs.append(target)
                else:
                    made_keys.append((where(loc, begin), qual))
                within = next((f.made for f in reversed(stack) if f.made is not None), None)
                if not local and within is not None:  # a member class: keyed by what its specialization is
                    spec = Made(False)  # instantiated whole: its methods say explicit_instantiation_definition
                    spec.target, spec.outer, spec.member = target, within, name
                    spec.text, spec.arguments = within.text, within.arguments
                    specs.append(spec)
            elif not inst and not implicit:
                body_kind = None
                if local:  # a local class of a templated function: one entity across TUs, as its function is
                    if kind == "CXXRecordDecl" and any(f.role in ("pattern", "templated") for f in stack):
                        body_kind = BODY_KINDS[4]
                elif kind == "ClassTemplatePartialSpecializationDecl":
                    body_kind = BODY_KINDS[1]
                elif kind == "CXXRecordDecl" and parent is not None and parent.kind == "ClassTemplateDecl":
                    body_kind = BODY_KINDS[2] if parent.in_record else BODY_KINDS[0]
                elif kind == "CXXRecordDecl" and (any(f.role == "pattern" for f in stack)
                                                   or (semantic is not None and semantic in addr_body)):
                    body_kind = BODY_KINDS[3]
                elif kind == "ClassTemplateSpecializationDecl" and (
                        any(f.role == "pattern" for f in stack) or (semantic is not None and semantic in addr_body)):
                    body_kind = BODY_KINDS[5]  # written in a class template: a record once its class is made
                elif kind == "ClassTemplateSpecializationDecl":
                    p = where(loc, begin)
                    if p:
                        census.explicit_specializations.add((p, qual))
                if body_kind == BODY_KINDS[4]:  # named by its function: its spelling is the function's (a lambda's
                    # call operator is no function a use can name: its enclosing function is)
                    fn = next((f for i, f in reversed(list(enumerate(stack))) if f.kind in AST_FUNCTIONS
                               and not (i and stack[i - 1].role == "closure")
                               and not (i > 1 and stack[i - 1].kind == "FunctionTemplateDecl"
                                        and stack[i - 2].role == "closure")), None)
                    vt = next((f for f in reversed(stack) if f.kind == "VarTemplateDecl"), None) if fn is None else None
                    var = next((f for f in reversed(stack) if f.kind == "VarDecl" and f.name), None) \
                        if fn is None and vt is None else None
                    enc_spell = fn.spell if fn is not None else _join(vt.qual, vt.name + "<...>") if vt is not None \
                        else _join(var.qual, var.name) if var is not None else enc_spell
                if body_kind:
                    role = "pattern"
                    p = where(loc, begin)
                    again = addr_body.get(addr) if addr else None
                    if again is None and target and any(f.inst for f in stack):
                        again = addr_body.get(target)  # a dependent copy under an instantiation: its pattern's body
                    if p and again is not None and again.place == p:
                        # the same node printed again (a lambda's body, under its call operator and under the
                        # LambdaExpr; a closure's class as a member of its scope), or a copy of it: the body first
                        # read, whatever name this print computes
                        body, qual, spell = again, again.name, again.spelling
                    elif p:
                        own = name or "(anonymous %s)" % tag
                        qual = _join(enc_qual, own)
                        tmpl = body_kind in BODY_KINDS[:3] or body_kind == BODY_KINDS[5]
                        spell = enc_spell if body_kind == BODY_KINDS[4] else _join(enc_spell,
                                                                                    own + ("<...>" if tmpl else ""))
                        body = census.bodies.get((p, qual))
                        if body is None:
                            body = census.bodies[(p, qual)] = Body(p, body_kind, qual, spell, tag)
                            body.end = range_last
                            if body_kind == BODY_KINDS[4] and fn is not None and fn.begin is not None \
                                    and fn.begin[0] == p[0] and fn.begin[1] <= p[1]:
                                body.start = fn.begin[1]
                            body.generic = any(f.kind == "FunctionTemplateDecl" and i and stack[i - 1].role == "closure"
                                               for i, f in enumerate(stack))
                            # the function its spelling names (a closure's call operator is none): how a use reaches it
                            body.via = fn.via if body_kind == BODY_KINDS[4] and fn is not None else None
                            body.variable = body_kind == BODY_KINDS[4] and not any(
                                f.kind in AST_FUNCTIONS and not (i and stack[i - 1].role == "closure")
                                for i, f in enumerate(stack)) and any(f.kind == "VarTemplateDecl" for f in stack)
                        elif addr and body.nodes.get(mode) and addr not in body.nodes[mode]:
                            # another node of this mode with the same place and name: two bodies the census cannot
                            # tell apart (one macro writing a member class in a template and in its partial
                            # specialization) -- never merged; the same node printed again (clang prints a lambda's
                            # body under its call operator and under the LambdaExpr) is the same body
                            census.conflicts.setdefault((p, qual), set()).add(mode)
                    if p:
                        body.facts.setdefault(mode, set())
                        if addr:
                            body.nodes.setdefault(mode, set()).add(addr)
                        # its node, its template's node
                        for a in (addr, parent.addr if parent is not None and parent.kind == "ClassTemplateDecl"
                                  else None):
                            if a:
                                addr_body[a] = body
                        # declared before it is defined (`template <class T> class c;`, a header before its own): a
                        # member defined out of the class names the class's FIRST declaration for its parent, never
                        # the definition -- every declaration before this one is the same body's
                        a = prior.get(addr) if addr else None
                        while a and a not in addr_body:
                            addr_body[a] = body
                            a = prior.get(a)
                elif census.stub_headers and not local and kind == "CXXRecordDecl" and name and loc and loc[0] \
                        and census.is_stub_header(loc[0]):
                    census.stubs.add(qual)
        if definition and implicit and parent is not None and parent.kind == "LambdaExpr":
            role = "closure"  # a closure's class
        frame = _Frame(depth, kind, name, role, body, inst, local, spec, argument_of, qual=qual, spell=spell)
        frame.addr = addr
        if whole_dump and definition and addr:
            in_function = any(f.kind in AST_FUNCTIONS for f in stack)
            if name and not implicit and not in_function:
                census.scope_names.add(qual)  # a record of namespace scope prints its qualified name
            chain = [name]  # a local class's names from its function down (a lambda's too), as its layout bears them
            for f in reversed(stack):
                if f.kind in AST_FUNCTIONS:
                    break
                if f.kind in AST_RECORDS and f.name and f.role != "closure":
                    chain.append(f.name)
            chain = "::".join(reversed(chain))
            if name and not implicit and in_function and where(loc, begin):  # a namesake of the tree's
                census.local_names.setdefault("%s %s" % (tag, chain), {})[addr] = role == "inst"
            p = where(loc, begin)
            if p:
                e = census.listing.get(addr)
                if e is None:
                    census.listing[addr] = {
                        "kind": kind, "place": p, "begin": census.place(begin) or p, "qual": qual, "name": name,
                        "tag": tag, "made": bool(inst) or role == "inst", "closure": role == "closure",
                        "in_function": in_function,
                        "templated": not inst and (any(f.role in ("pattern", "templated") for f in stack)
                                                   or (semantic is not None and semantic in addr_body)),
                        "body": None, "prints": 1, "chain": chain, "printed": None}
                    e = census.listing[addr]
                else:
                    e["prints"] += 1
                    e["closure"] = e["closure"] or role == "closure"
                if role == "closure" and parent is not None and parent.kind == "LambdaExpr":
                    m = AST_PRINTED_RE.search(parent.text)
                    if m and m.group(1) == "lambda":
                        e["printed"] = e["printed"] or printed_place(m)
                if not name and role != "closure" and not implicit:
                    unnamed_at[depth] = addr
        frame.tmpl = role == "pattern" and body is not None and body.kind in BODY_KINDS[:3]
        if spec is not None:
            frame.pending_key = True
        if addr:
            addr_scope[addr] = (qual, spell, True)
            if role == "pattern":
                qual_spell[qual] = spell
                a = prior.get(addr)  # the declarations before a body's definition: spelt as it is (above)
                while a and addr_scope.get(a, (qual,))[0] == qual and addr_scope.get(a) != (qual, spell, True):
                    addr_scope[a] = (qual, spell, True)
                    a = prior.get(a)
        stack.append(frame)
    pop_to(0)
    if whole_dump:
        for a, e in census.listing.items():
            if e["body"] is None and a in addr_body:
                e["body"] = addr_body[a]
    # every record made in this mode, to the body it was made from
    for a in made_addrs:
        body = addr_body.get(a)
        if body is not None:
            body.laid.add(mode)
    for key in made_keys:
        body = census.bodies.get(key)
        if body is not None:
            body.laid.add(mode)
    for spec in specs:
        if spec.body is None:
            spec.body = addr_body.get(spec.target) if spec.target else None
            if spec.body is None and spec.key is not None:
                spec.body = census.bodies.get(spec.key)


LISTING_CLASSES = ("a body the census judges", "a body that holds no storage", "made from a body",
                   "a closure's class", "a record of the TU, laid out", "UNPLACED")
LAYOUT_PLACE_RE = re.compile(r"\((lambda|unnamed|anonymous) at (.+?):(\d+):(\d+)\)")
# The name clang gives a closure or an unnamed record in a type of the dump -- `(lambda at <place>)`, `(unnamed struct
# at <place>)`, `(anonymous union at <place>)`: the place of its EXPANSION where a macro writes it, as its layout bears
# it (the node's own range is its SPELLING's place, in the macro's definition).
AST_PRINTED_RE = re.compile(r"\((lambda|unnamed|anonymous)(?: \w+)? at (.+?):(\d+):(\d+)\)")


class Placed:
    """The total listing, placed: each record-definition node of the tree's headers in the whole dump, in exactly one
    class -- a body the census judges (it holds storage: laid out in every mode it is defined in, or listed), a body
    that holds no storage, a record made from a body (an instantiation: the compiler's), a closure's class, a record
    of the TU the compiler laid out (no template above it: its layout is in the dump, by its place or its name), or
    UNPLACED -- with the closures the tree's headers define and those the unit lays out."""

    def __init__(self) -> None:
        self.classes: dict[str, int] = {c: 0 for c in LISTING_CLASSES}
        self.unplaced: list[str] = []
        self.untold: dict[str, list[str]] = {}  # a bare name -> the local classes the layouts cannot tell apart
        self.closures_defined: set[tuple] = set()
        self.closures_laid: set[tuple] = set()
        self.local_form = "local"  # how the compiler prints a member class of a local class (the canary's says it)
        self.nodes = 0


def place_listing(census: Census, layouts: dict[str, int]) -> Placed:
    """Place every node of the listing: by what the reader knows of it (a body, a record made from one, a closure's
    class), else by the compiler's word -- its layout in the whole mode's dump: an unnamed record or a closure by its
    place, a named record by its qualified name (its arguments and its inline namespaces left out, as the layouts print
    it), a named local class by its bare name, the only name its layout bears -- and only where no other local class of
    the unit bears that name: a count of layouts cannot tell which class one belongs to, so those are named, never
    placed. Anything else is UNPLACED."""
    out = Placed()
    places: set[tuple] = set()
    names: set[str] = set()
    for key in layouts:
        for m in LAYOUT_PLACE_RE.finditer(key):
            rel = census.rel(m.group(2))
            if rel:
                places.add((m.group(1), rel, int(m.group(3)), int(m.group(4))))
        names.add(own_name(key.replace("(anonymous namespace)::", "")))

    def held(word: str, place: tuple) -> list[str]:
        """What the dump holds near a place a layout was looked for at: the layouts of that header's same word."""
        near = sorted("%s:%d:%d" % p[1:] for p in places if p[0] == word and p[1] == place[0])
        return near[:3] + (["..."] if len(near) > 3 else [])
    # How the compiler prints a member class of a local class: its local names (Apple clang 21) or its whole name (LLVM
    # clang 22, 23) -- the canary's own says it, every run, and that print alone places one (never either).
    ns = census.canary_scopes[0] if census.canary_scopes else ""
    printed_names = {local_print_key(n) for n in names}
    whole_form, local_form = ns + "::local_member_in()::canary_local_outer::canary_local_member", \
        "canary_local_outer::canary_local_member"
    if ns and (whole_form in printed_names) == (local_form in names):
        raise Failure("the canary's member class of a local class is laid out as %s: the census cannot tell how this "
                      "compiler prints one" % ("both its whole name and its local names" if whole_form in printed_names
                                               else "neither its whole name nor its local names"))
    out.local_form = "whole" if whole_form in printed_names else "local"
    for a, e in sorted(census.listing.items(), key=lambda x: (x[1]["place"], x[1]["qual"])):
        if e["place"][0] == CANARY_HEADER:
            continue
        out.nodes += 1
        where = "%s:%d:%d" % e["place"]
        if e["closure"]:
            here = e["begin"]
            printed = e.get("printed")
            laid = ("lambda",) + tuple(here) in places or (printed is not None and printed in places)
            if not e["made"]:
                out.closures_defined.add(here)
            if laid:
                out.closures_laid.add(here)
            if laid or e["templated"]:
                out.classes[LISTING_CLASSES[3]] += 1
                continue
            out.classes[LISTING_CLASSES[5]] += 1
            out.unplaced.append(
                "%s: a closure's class no template the reader reads stands above -- the census looked for its "
                "layout as `(lambda at %s)`%s and the dump holds none there (its layouts of closures in %s: %s): a "
                "shape the reader does not place; the run cannot vouch for it -- report it to the oracle's maintainers"
                % (where, "%s:%d:%d" % tuple(here),
                   (" or `(lambda at %s:%d:%d)`" % printed[1:]) if printed and printed[1:] != tuple(here) else "",
                   here[0], ", ".join(held("lambda", here)) or "none"))
            continue
        if e["body"] is not None:
            out.classes[LISTING_CLASSES[0] if e["body"].needs() else LISTING_CLASSES[1]] += 1
            continue
        if e["made"]:
            out.classes[LISTING_CLASSES[2]] += 1
            continue
        parts, cum = [], ""
        for part in _scopes(e["qual"]):
            cum = _join(cum, part)
            if cum not in census.inline_scopes:
                parts.append(part)
        printed = e.get("printed")
        if not e["name"]:
            looked = "`(unnamed at %s:%d:%d)`" % tuple(e["begin"]) + (
                " or `(%s at %s:%d:%d)`" % printed if printed else "")
            laid = any((w,) + tuple(e["begin"]) in places for w in ("unnamed", "anonymous")) \
                or (printed is not None and any((w,) + printed[1:] in places for w in ("unnamed", "anonymous")))
            near = ", ".join(held("unnamed", e["begin"])) or "none"
        elif e["in_function"]:
            bare = "%s %s" % (e["tag"], e["chain"])
            others = [x for x in census.local_names.get(bare, {}) if x != a]
            member = "::" in e["chain"]  # a member class of a local class: printed one way per compiler
            printed = own_name(e["qual"]) if member and out.local_form == "whole" else e["chain"]
            looked = "`%s`" % printed + (" (its parameter lists emptied, a closure's call operator and the inline "
                                         "namespaces left out, as each name is compared)"
                                         if member and out.local_form == "whole" else "")
            near = ", ".join(sorted(n for n in names if n.split("::")[-1] == e["name"])[:3]) or "none"
            if others or (printed == e["chain"] and e["chain"] in census.scope_names):
                out.untold.setdefault(bare, [])
                laid = None
            elif member and out.local_form == "whole":
                laid = local_print_key(printed, census.inline_scopes) in printed_names
            else:
                laid = printed in names
        else:
            looked = "`%s`" % "::".join(parts)
            near = ", ".join(sorted(n for n in names if n.split("::")[-1] == e["name"])[:3]) or "none"
            laid = "::".join(parts) in names
        if laid is None:
            out.classes[LISTING_CLASSES[5]] += 1
            continue
        if laid:
            out.classes[LISTING_CLASSES[4]] += 1
            continue
        out.classes[LISTING_CLASSES[5]] += 1
        out.unplaced.append("%s: %s %s `%s` -- a record definition no template the reader reads stands above: the "
                            "census looked for its layout as %s and the dump holds none of that name (its layouts of "
                            "that last name: %s): a shape the reader does not place; the run cannot vouch for it -- "
                            "report it to the oracle's maintainers" % (where, e["kind"], e["tag"], e["qual"], looked,
                                                                      near))
    for bare in out.untold:
        out.untold[bare] = sorted("%s:%d (%s%s)" % (x["place"][0], x["place"][1], x["qual"],
                                                   ", a template's body: placed" if x["body"] is not None
                                                   or x["templated"] else ", no template holds it")
                                  for x in census.listing.values()
                                  if x["name"] and x["in_function"] and "%s %s" % (x["tag"], x["chain"]) == bare
                                  and not x["made"] and x["place"][0] != CANARY_HEADER) + (
            ["a record of namespace scope printed `%s`" % bare.split(" ", 1)[1]]
            if bare.split(" ", 1)[1] in census.scope_names else [])
    return out


def unexplicit_dynamic(census: Census) -> list[str]:
    """The specializations the TU instantiates -- and their member classes --, keyed by a record the instantiation
    header declares, with a virtual function, that the header does not instantiate whole: a compiler may instantiate a virtual member with its class
    (clang 19 does, 22 does not), so a stub that cannot serve one fails on that compiler alone."""
    if not census.stubs:
        return []
    stub_re = re.compile(r"(?<![\w:])(?:%s)(?![\w])" % "|".join(re.escape(s) for s in sorted(census.stubs)))
    out: dict[str, None] = {}
    for mode in MODE_NAMES:
        for spec in census.specializations.get(mode, ()):
            if spec.polymorphic and not spec.explicit and spec.body is not None \
                    and (spec.outer is None or spec.body.functions) and any(stub_re.search(t) for t in spec.text):
                out["%s (%s)" % (_made_name(spec), spec.body.where())] = None
    return list(out)


def _made_name(spec: Made) -> str:
    """A specialization as C++ names it, its direct arguments as printed: `qb::b6::outer<stub>::inner`."""
    if spec.outer is not None:
        return "%s::%s" % (_made_name(spec.outer), spec.member)
    return "%s<%s>" % (spec.body.name if spec.body is not None else "?", ", ".join(spec.arguments))


FLOORS_COMMAND = "python3 scripts/abi-layout-floors.py --work <an empty directory>"
FLOORS_ROW_RE = re.compile(r"row (?P<key>c\+\+\S+ ssl=(?:ON|OFF) compression=(?:ON|OFF) logging=(?:ON|OFF) "
                           r"jthread=(?:std|fallback) expected=(?:std|qb)) records (?P<records>[1-9]\d*) "
                           r"bodies (?P<bodies>[1-9]\d*)")
FLOORS_STANDARDS = {"201703": "c++17", "202002": "c++20", "202101": "c++23", "202302": "c++23"}  # __cplusplus
# The key's fields in its order and the values each takes; a fact is a field's `name=value`, the standard's its value
# alone. floors_key writes the key from them; a line of --default-arguments may end with facts, each one of these.
FLOORS_KEY_FIELDS = (("standard", tuple(sorted(set(FLOORS_STANDARDS.values())))), ("ssl", ("ON", "OFF")),
                     ("compression", ("ON", "OFF")), ("logging", ("ON", "OFF")), ("jthread", ("std", "fallback")),
                     ("expected", ("std", "qb")))


def key_fact(field: str, value: str) -> str:
    """A fact of the floors key as the key spells it: `ssl=ON`, the standard's value alone (`c++20`)."""
    return value if field == "standard" else "%s=%s" % (field, value)


def fact_field(token: str) -> str | None:
    """The field of the floors key a token is a fact of, or None: no fact of the key."""
    return next((field for field, values in FLOORS_KEY_FIELDS if token in {key_fact(field, v) for v in values}), None)
DEFINE_RE = re.compile(r"^#define (\w+)(?: (.*))?$", re.M)
# The unit the key is asked of: the standard library's own word on what it provides (`<version>`), as qb's headers
# read it (qb/utility/compat.h, qb/utility/abi.h).
FLOORS_KEY_UNIT = "#include <version>\n"


def _macro_number(macros: dict[str, str], name: str) -> int:
    try:
        return int(macros.get(name, "0").rstrip("L"))
    except ValueError:
        return 0


def standard_of(compiler: str, flags: list[str]) -> int:
    """`__cplusplus` as the compiler defines it with the release mode's flags, 0 when it cannot say: the canary writes
    what only C++20 compiles (a lambda in a member's type) where the unit is C++20 or later."""
    cmd = [compiler, *flags, *mode_flags(WHOLE_MODE), "-dM", "-E", "-x", "c++", "-"]
    try:
        proc = subprocess.run(cmd, input="", capture_output=True, text=True, encoding="utf-8", errors="replace",
                              timeout=300)
    except (OSError, subprocess.SubprocessError):
        return 0
    m = re.search(r"^#define __cplusplus (\d+)L?$", proc.stdout, re.M)
    return int(m.group(1)) if proc.returncode == 0 and m else 0


def floors_key(compiler: str, flags: list[str]) -> str:
    """The configuration a TU is compiled in, as its own compiler and its standard library say it with the release
    mode's flags (one reader of each fact, never the build system's idea of it), the facts measured to move what the
    census and the compare count: the standard (`__cplusplus`); whether QB_HAS_SSL, QB_HAS_COMPRESSION and
    QB_WITH_LOGGING are defined; the jthread qb uses (the library's `std::jthread` -- `__cpp_lib_jthread` -- unless
    QB_COMPAT_FORCE_THREAD_FALLBACK, else qb's own: four records more); and the `expected` it uses (the library's --
    `__cpp_lib_expected`, not the standard's word -- else qb's: four bodies more) --
    `c++20 ssl=ON compression=ON logging=ON jthread=std expected=qb`. Not among them: a sanitizer (one record more,
    qb/io/async/listener.h under QB_LISTENER_ASAN: its build reads the plain build's row, a floor being a lower bound),
    and OpenSSL's version (no header of the tree reads it). scripts/abi-layout-floors.py writes each row under the
    key this function gives."""
    cmd = [compiler, *flags, *mode_flags(WHOLE_MODE), "-dM", "-E", "-x", "c++", "-"]
    try:
        proc = subprocess.run(cmd, input=FLOORS_KEY_UNIT, capture_output=True, text=True, encoding="utf-8",
                              errors="replace", timeout=300)
    except (OSError, subprocess.SubprocessError) as exc:
        raise Failure("cannot run the compiler %s: %s" % (compiler, exc)) from exc
    if proc.returncode != 0:
        raise Failure("the %s mode does not preprocess `#include <version>` (exit status %d): the floors' key cannot "
                      "be read:\n%s" % (WHOLE_MODE, proc.returncode,
                                         "\n".join("    " + line for line in first_errors(proc.stderr))))
    macros = {m.group(1): (m.group(2) or "") for m in DEFINE_RE.finditer(proc.stdout)}
    value = macros.get("__cplusplus", "none").rstrip("L")
    jthread = "std" if "QB_COMPAT_FORCE_THREAD_FALLBACK" not in macros \
        and _macro_number(macros, "__cpp_lib_jthread") >= 201911 else "fallback"
    expected = "std" if _macro_number(macros, "__cpp_lib_expected") >= 202202 else "qb"
    values = ("ON" if "QB_HAS_SSL" in macros else "OFF", "ON" if "QB_HAS_COMPRESSION" in macros else "OFF",
              "ON" if "QB_WITH_LOGGING" in macros else "OFF", jthread, expected)
    return " ".join([FLOORS_STANDARDS.get(value, "__cplusplus=" + value)]
                    + [key_fact(field, v) for (field, _), v in zip(FLOORS_KEY_FIELDS[1:], values)])


def read_floors(path: str, key: str) -> tuple[int, int, str] | None:
    """`--floors`: the floors MEASURED in each configuration, one row a line -- `row <key> records <n> bodies <n>` --
    as scripts/abi-layout-floors.py prints them; `#` starts a comment. The row of `key` (floors_key: the compiler's and
    the library's word) gives both floors; a configuration with no row gets None -- never another row's floor. A row of
    another configuration is another build's floor, not read here; a line that is no row, and a file that is gone, are
    refused."""
    rows: dict[str, tuple[int, int]] = {}
    try:
        with open(path, encoding="utf-8") as f:
            text = f.read()
    except OSError as exc:
        raise Failure("the floors file %s cannot be read (%s): the registration names it, the run needs it" % (
            path, exc.strerror or exc)) from exc
    for n, line in enumerate(text.splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        m = FLOORS_ROW_RE.fullmatch(line)
        if not m:
            raise Failure("%s:%d: not `row c++<std> ssl=<ON|OFF> compression=<ON|OFF> logging=<ON|OFF> "
                          "jthread=<std|fallback> expected=<std|qb> records <n> bodies <n>`: %s" % (path, n, line))
        rows[m.group("key")] = (int(m.group("records")), int(m.group("bodies")))
    if key not in rows:
        return None
    return rows[key] + ("floors of `%s` (the compiler's word, %s): records %d, bodies %d" % (
        key, os.path.basename(path), rows[key][0], rows[key][1]),)


NOT_LAID_OUT_RE = re.compile(r"(\S+):(\d+) (\S.*?) ([0-9a-f]{12}) -- (\S.*)")
BODY_DIGEST_LEN = 12  # hex digits of the sha256 of a body's own lines, each stripped, joined by newlines


def lines_digest(lines: list[str]) -> str:
    """The digest an entry of --not-laid-out holds its body by: of its lines, each stripped, joined by newlines."""
    return hashlib.sha256("\n".join(line.strip() for line in lines).encode("utf-8")).hexdigest()[:BODY_DIGEST_LEN]


def read_not_laid_out(path: str) -> dict[tuple[str, int, str], tuple[str, str]]:
    """`--not-laid-out`: one body a line, `<header>:<line> <qualified name> <digest> -- <why no record can be made from
    it>` -- the digest of the body's own lines, which holds the entry to that body; `#` starts a comment. The reason is
    a developer's, and the census holds the entry to the tree: a listed body that is no body, holds nothing, is laid
    out, or is no longer the body the digest was written for fails the run (census_wrong)."""
    out: dict[tuple[str, int, str], tuple[str, str]] = {}
    if not os.path.isfile(path):
        raise Failure("the list of bodies not laid out %s cannot be read: the registration names it, the run needs it"
                      % path)
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            m = NOT_LAID_OUT_RE.fullmatch(line)
            if not m:
                raise Failure("%s:%d: not `<header>:<line> <qualified name> <digest> -- <reason>` (the digest: %d hex "
                              "digits of the body's own lines, the run says it): %s" % (path, n, BODY_DIGEST_LEN, line))
            out[(m.group(1), int(m.group(2)), m.group(3))] = (m.group(4), m.group(5))
    return out


DEFAULT_ARGUMENTS_RE = re.compile(r"(\S+) ([A-Za-z_][\w:]*)")


def read_default_arguments(path: str) -> dict[tuple[str, str], tuple[int, str, tuple[str, ...]]]:
    """`--default-arguments`: one class or alias template a line, `<header> <qualified name> <use> [<fact> ...]` -- the
    use names the template with the arguments that have no default and leaves every default out, written without a
    blank; each fact one of the floors key's, spelled as the key spells it (`ssl=ON`): the line is judged where all
    hold --, and the word USES_WORD among them where the use is incomplete in every mode; `#` starts a comment. -> {(header, name): (its line, its use, its facts)}; a line that is no entry, a
    token that is no fact of the key, a fact written twice, two facts of one field (no line says an alternative), a
    second entry of one template, a file that is gone are refused."""
    out: dict[tuple[str, str], tuple[int, str, tuple[str, ...]]] = {}
    if not os.path.isfile(path):
        raise Failure("the list of templates with default arguments %s cannot be read: the registration names "
                      "it, the run needs it" % path)
    with open(path, encoding="utf-8") as f:
        for n, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            tokens = line.split()
            m = DEFAULT_ARGUMENTS_RE.fullmatch(" ".join(tokens[:2]))
            if not m or len(tokens) < 3 or fact_field(tokens[2]) is not None:
                raise Failure("%s:%d: not `<header> <qualified name> <use> [<fact of the floors key> ...]` -- the use "
                              "names the template with its defaults left out, written without a blank: %s"
                              % (path, n, line))
            use, facts = tokens[2], tuple(tokens[3:])
            for fact in facts:
                if fact_field(fact) is None and fact != USES_WORD:
                    raise Failure("%s:%d: `%s` is no fact of the floors key (%s): a line ends with facts the key "
                                  "spells, and holds where all of them do" % (
                                      path, n, fact, ", ".join(key_fact(f, v) for f, vs in FLOORS_KEY_FIELDS
                                                               for v in vs)))
            twice = sorted({f for f in facts if facts.count(f) > 1})
            if twice:
                raise Failure("%s:%d: the fact `%s` written twice" % (path, n, twice[0]))
            by_field: dict[str, list[str]] = {}
            for fact in facts:
                if fact != USES_WORD:
                    by_field.setdefault(fact_field(fact), []).append(fact)
            both = next((v for v in by_field.values() if len(v) > 1), None)
            if both:
                raise Failure("%s:%d: `%s` and `%s` cannot both hold: a line holds where all its facts do, and none "
                              "says an alternative -- a template that needs one says why first" % (
                                  path, n, both[0], both[1]))
            if (m.group(1), m.group(2)) in out:
                raise Failure("%s:%d: a second line for `%s`" % (path, n, m.group(2)))
            out[(m.group(1), m.group(2))] = (n, use, facts)
    return out


class Defaulted:
    """A template of the set --default-arguments holds: its kind (the node's), its qualified name, its place, how it
    is spelled with arguments (`qb::x::ring<...>`), as the message asks for its use."""
    __slots__ = ("kind", "qual", "place", "spelling")

    def __init__(self, kind: str, qual: str, place: tuple[str, int, int], spelling: str) -> None:
        self.kind, self.qual, self.place, self.spelling = kind, qual, place, spelling

    def where(self) -> str:
        return "%s:%d" % self.place[:2]


def defaulted_set(census: Census) -> tuple[dict[tuple[str, str], Defaulted], list[str], set[str]]:
    """The templates of the tree that carry a default template argument in some declaration, by (header, qualified
    name): each class template (the header is its primary's definition's, else its first declaration's) and each alias
    template, whatever either holds or names. Two templates of one qualified name with a default -- two chains of
    declarations, each carrying one (a member template of a class template and of its partial specialization) --
    cannot be told apart by a line: named, never merged; a template of that name without a default is no second."""
    out: dict[tuple[str, str], Defaulted] = {}
    wrong = []
    ambiguous: set[str] = set()
    for qual in sorted(census.defaulted):
        chains = sorted(p for p in census.defaulted[qual] if p[0] != CANARY_HEADER)
        if not chains:
            continue
        if len(chains) > 1:
            wrong.append("`%s`: %d class templates of one qualified name carry a default template argument (%s) -- a "
                         "line of the list cannot say which; rename one" % (
                             qual, len(chains), ", ".join("%s:%d" % p[:2] for p in chains)))
            ambiguous.add(qual)
            continue
        bodies = sorted((b for b in census.bodies.values() if b.name == qual and b.kind == BODY_KINDS[0]
                         and b.place[0] != CANARY_HEADER), key=lambda b: (b.place != chains[0], b.place))
        place = bodies[0].place if bodies else chains[0]
        spelling = bodies[0].spelling if bodies else qual + "<...>"
        out[(place[0], qual)] = Defaulted("class template", qual, place, spelling)
    for qual in sorted(census.defaulted_alias):
        places = sorted(p for p in census.defaulted_alias[qual] if p[0] != CANARY_HEADER)
        if len(places) > 1:
            wrong.append("`%s`: %d alias templates of one qualified name carry a default template argument (%s) -- a "
                         "line of the list cannot say which; rename one" % (
                             qual, len(places), ", ".join("%s:%d" % p[:2] for p in places)))
            ambiguous.add(qual)
        elif places:
            out[(places[0][0], qual)] = Defaulted("alias template", qual, places[0], qual + "<...>")
    return out, wrong, ambiguous


def judged_lines(listed: dict[tuple[str, str], tuple[int, str, tuple[str, ...]]],
                 here: str | None) -> dict[tuple[str, str], tuple[int, str, tuple[str, ...]]]:
    """The lines of the list judged in this configuration: those with no fact, and those whose facts are all of
    `here`, the floors key of this configuration."""
    holds = set((here or "").split())
    return {key: v for key, v in listed.items() if set(v[2]) - {USES_WORD} <= holds}


def defaults_wrong(census: Census, listed: dict[tuple[str, str], tuple[int, str, tuple[str, ...]]], path: str,
                   here: str | None) -> list[str]:
    """The AST's set against the lines judged here: a template of the set not listed (or listed by a line not judged
    here: the template is declared where its facts do not hold), a line judged here that names none of the set."""
    found, wrong, ambiguous = defaulted_set(census)
    name = os.path.basename(path)
    judged = judged_lines(listed, here)
    for key, d in sorted(found.items()):
        if key in judged:
            continue
        if key in listed:
            n, use, facts = listed[key]
            wrong.append("%s: %s %s carries a default template argument here, and its line %s:%d holds only where "
                         "`%s` -- this configuration is `%s`: the template is declared where its line is not judged; "
                         "correct the line's facts" % (d.where(), d.kind, key[1], name, n, " ".join(facts), here))
        else:
            wrong.append("%s: %s %s carries a default template argument, and %s does not list it -- add the line "
                         "`%s %s %s`: the run writes that use and fails where what it names is not the same in every "
                         "mode (ending with `%s` where that use is incomplete in every mode)" % (
                             d.where(), d.kind, key[1], name, key[0], key[1], d.spelling.replace(
                                 "<...>", "<...the arguments with no default, every default left out...>", 1), USES_WORD))
    for key, (n, use, facts) in sorted(judged.items(), key=lambda kv: kv[1][0]):
        if key not in found and key[1] not in ambiguous:
            wrong.append("%s:%d: `%s %s` -- no class or alias template of %s by that name carries a default template "
                         "argument%s: remove the line, or correct it" % (
                             name, n, key[0], key[1], key[0],
                             " (its facts, `%s`, hold here)" % " ".join(facts) if facts else ""))
    return wrong


def defaults_unjudged(listed: dict[tuple[str, str], tuple[int, str, tuple[str, ...]]], here: str | None) -> list[str]:
    """The lines of the list not judged in this configuration, each with the facts that keep it out: `:47 (ssl=ON)`."""
    holds = set((here or "").split())
    return ["%d (%s)" % (n, " ".join(f for f in facts if f not in holds))
            for n, _, facts in sorted(listed.values()) if not set(facts) - {USES_WORD} <= holds]


# The word that ends a line of the list whose use is incomplete in every mode (a template with no definition for its
# defaults: an extension point a consumer defines) -- the author's, never a fact of the floors key -- and what a use
# that names a class the unit cannot complete is refused with, by its line, without it
USES_WORD = "incomplete"
USES_INCOMPLETE = ("the use names a class this unit cannot complete, so its layout cannot be compared: list a use a "
                   "consumer can hold by value, or, where the template has no definition for its defaults in any mode "
                   "(an extension point a consumer defines), end the line with `%s`" % USES_WORD)


def use_line(scope: str, n: str, use: str, laid: bool = True) -> str:
    """One use as the census writes it, on one line: what it writes (`using <n> = <use>;`, read in the AST dump); the
    explicit instantiation of an empty function template of its own whose argument is the use -- the compiler's
    mangled name of that instantiation names the specialization the use names, every argument resolved --; and,
    `laid`, the use's size where it names a class: a variable template whose partial specialization matches a
    complete class or union only takes `sizeof` of it through a second function of its own (`..._laid`, its
    instantiation in the same JSON dump says the use was laid out), so the record a consumer gets is laid out in every
    mode and compared like any -- an array of a class by its element (the class test takes the element, the array's
    `sizeof` completes it). A class it cannot complete instantiates a third function instead (`..._open`): the run
    refuses that line unless it ends with USES_WORD; a use that names no class (a function type, a pointer) instantiates
    neither and is named only. The canary's uses are declared only: never laid."""
    size, cls, elem, fn, op = ("qb_abi_layout_size_" + n, "qb_abi_layout_class_" + n, "qb_abi_layout_elem_" + n,
                               USES_FUNCTION + n + USES_LAID, USES_FUNCTION + n + USES_OPEN)
    return "namespace %s { using %s = %s; template <class> void %s%s() {} template void %s%s<%s>();%s }" % (
        scope, n, use, USES_FUNCTION, n, USES_FUNCTION, n, n,
        (" template <class T> constexpr bool %s() { return sizeof(T) != 0; } template <class T> constexpr bool %s() "
         "{ return true; } template <class T, class V> constexpr bool %s = %s<T>(); template <class T> constexpr bool "
         "%s<T, decltype(void(sizeof(T)))> = %s<T>(); template <class T, class V> constexpr bool %s = true; template "
         "<class T> using %s = __remove_all_extents(T); template <class T> constexpr bool %s<T, "
         "decltype(void(static_cast<int %s<T>::*>(nullptr)))> = %s<T, void>; "
         "static_assert(%s<%s, void>);" % (fn, op, size, op, size, fn, cls, elem, cls, elem, size, cls, n))
        if laid else "")


def uses_text(scope: str, judged: dict[tuple[str, str], tuple[int, str, tuple[str, ...]]]) -> str:
    """The header the census writes after the instantiation header: the use of each line judged here (use_line), ON
    the line n of the list -- a compiler's error in it names the list's line."""
    lines = [""] * max([n for n, _, _ in judged.values()] + [1])
    for n, use, _ in judged.values():
        lines[n - 1] = use_line(scope, "u%d" % n, use)
    return "\n".join(lines) + "\n"


def uses_failure_text(exc: UsesFailure, path: str, judged: dict[tuple[str, str], tuple[int, str, tuple[str, ...]]]
                      ) -> str:
    """What a run says when the uses do not compile: the lines of the list whose use the compiler's words cite -- the
    error's own line, or a note's (`in instantiation of default argument for ... required here`) where the error is at
    the template's line --, then those words, each line of the uses header said as the list's line and its use."""
    name = os.path.basename(path)
    by_line = {n: u for n, u, _ in judged.values()}
    lines = [ANSI_RE.sub("", line) for line in exc.stderr.splitlines() if line.strip()]
    cited = sorted({int(n) for line in lines for n in re.findall(re.escape(USES_HEADER) + r":(\d+):", line)})
    shown = [line for line in lines if "error" in line.lower() or USES_HEADER in line][:24]
    said = [re.sub(r"\S*%s:(\d+):\d+:" % re.escape(USES_HEADER), lambda m: "%s:%s: the use `%s`:" % (
        name, m.group(1), by_line.get(int(m.group(1)), "?")), line) for line in shown]
    return ("the %s mode compiles the headers and the instantiation header, and not the uses the census wrote from "
            "--default-arguments (exit status %d): a line's use does not compile -- %s:\n%s" % (
                exc.mode, exc.rc, ", ".join("%s:%d (`%s`)" % (name, n, by_line.get(n, "?")) for n in cited)
                if cited else "the compiler's words cite no line of the uses",
                "\n".join("    " + line for line in said)))


def uses_json_options(scope: str) -> tuple[str, ...]:
    """The second compile's JSON dump of the uses' function templates alone, after its layouts: each carries the
    mangled name of its explicit instantiation (`"mangledName"`), a field of a structured dump."""
    return ("-Xclang", "-ast-dump=json", "-Xclang", "-ast-dump-filter=%s::%s" % (scope.split("::")[-1],
                                                                                 USES_FUNCTION))


def read_use_names(text: str, mode: str) -> dict[str, list[str]]:
    """The JSON dump of the uses' function templates (uses_json_options), one object a template: its name ->
    the mangled names of the specializations it holds. A text that is no sequence of JSON objects fails the run."""
    out: dict[str, list[str]] = {}
    decoder = json.JSONDecoder()
    i, n = 0, len(text)
    while True:
        while i < n and text[i].isspace():
            i += 1
        if i >= n:
            return out
        try:
            obj, i = decoder.raw_decode(text, i)
        except ValueError as exc:
            raise Failure("the %s mode's JSON dump of the uses is not read as expected (%s, at character %d): what "
                          "a use names cannot be compared" % (mode, exc.msg, exc.pos)) from exc
        if not isinstance(obj, dict) or obj.get("kind") != "FunctionTemplateDecl":
            raise Failure("the %s mode's JSON dump of the uses holds a %s where the uses' function templates are "
                          "dumped: what a use names cannot be compared" % (
                              mode, obj.get("kind", "value") if isinstance(obj, dict) else type(obj).__name__))
        out.setdefault(str(obj.get("name", "")), []).extend(
            c["mangledName"] for c in obj.get("inner", ())
            if isinstance(c, dict) and c.get("kind") == "FunctionDecl" and "mangledName" in c)


def use_read(census: Census, mode: str, n: str) -> dict | None:
    """What one mode says of the use `n` (`u<line>`, `c<n>` the canary's): the template it names (qualified name,
    kind, parameters, defaults, a pack) and the arguments it writes, read in the AST dump, and the specialization it
    names -- the mangled name of its function's one explicit instantiation (None where the mode gave not exactly
    one)."""
    u = census.uses.get(mode, {}).get(n)
    if u is None:
        return None
    tp = census.tparams.get(mode, {}).get(u["decl"]) if u["decl"] else None
    names = census.names.get(mode, {}).get(USES_FUNCTION + n, [])
    return {"written": u["written"], "template": tp, "name": names[0] if len(names) == 1 else None,
            "laid": bool(census.names.get(mode, {}).get(USES_FUNCTION + n + USES_LAID)),
            "open": bool(census.names.get(mode, {}).get(USES_FUNCTION + n + USES_OPEN))}


def demangled(compiler: str, names: list[str]) -> dict[str, str]:
    """The names as a demangler prints them (llvm-cxxfilt beside the compiler or on the path, else c++filt), each as
    C++ spells the specialization -- `qb::ring<int, qb::slots<32ul>>` --; the name itself where none can say it. For
    the reader only: what is compared is the mangled name."""
    tools = [os.path.join(os.path.dirname(os.path.realpath(compiler)), "llvm-cxxfilt"), "llvm-cxxfilt", "c++filt"]
    for tool in tools:
        try:
            proc = subprocess.run([tool], input="\n".join(names) + "\n", capture_output=True, text=True, timeout=60)
        except (OSError, subprocess.SubprocessError):
            continue
        said = proc.stdout.splitlines()
        if proc.returncode == 0 and len(said) == len(names):
            out = {}
            for mangled, text in zip(names, said):
                m = re.search(r"%s\w*<(.*)>\(\)$" % USES_FUNCTION, text.strip())
                out[mangled] = m.group(1) if m else text.strip()
            return out
    return {n: n for n in names}


def uses_compared(census: Census, judged: dict[tuple[str, str], tuple[int, str, tuple[str, ...]]], path: str,
                  compiler: str) -> tuple[list[str], int, int, int]:
    """Each use the census wrote, held: it names its line's template, writes exactly the arguments that have no
    default, and names the same specialization in every mode -- the compiler's mangled name of it, every argument
    resolved to any depth, compared whole. -> (what is wrong, the uses compared, those laid out in every mode, those
    incomplete in every mode by their line's word)."""
    name = os.path.basename(path)
    wrong: list[str] = []
    compared = laid = incomplete = 0
    for key, (n, use, facts) in sorted(judged.items(), key=lambda kv: kv[1][0]):
        where = "%s:%d: `%s`" % (name, n, use)
        read = {m: use_read(census, m, "u%d" % n) for m in MODE_NAMES}
        laid += all(r is not None and r["laid"] for r in read.values())  # its record compared, whatever follows
        # not read: its template is no node of that mode's dump (a class template outside the namespace a filtered
        # dump holds), the use is not, or its function's explicit instantiation has not one mangled name there
        unread = [m for m, r in read.items() if r is None or r["template"] is None or r["name"] is None]
        if unread:
            wrong.append("%s -- the census did not read the use in the %s mode(s): what it names cannot be compared"
                         % (where, ",".join(unread)))
            continue
        first = read[MODE_NAMES[0]]
        qual, kind, nparms, ndefault, pack = first["template"]
        if qual != key[1]:
            wrong.append("%s names `%s`, not the line's `%s`" % (where, qual, key[1]))
            continue
        if pack is None:
            wrong.append("%s -- a template parameter of `%s` has a name of another character than an ASCII letter, "
                         "digit or `_` (a letter outside ASCII, a `$`), which this run does not read after its depth "
                         "and its index: whether it is a pack, and so how many arguments leave every default out, "
                         "cannot be told -- name that parameter in ASCII" % (where, qual))
            continue
        if pack:
            wrong.append("%s -- `%s` has a parameter pack: how many arguments leave every default out cannot be told; "
                         "say how it is held before it is listed" % (where, qual))
            continue
        written = {r["written"] for r in read.values()}
        if written != {nparms - ndefault}:
            wrong.append("%s writes %s argument(s) of `%s`, which has %d parameter(s), %d with a default: the use writes "
                         "the %d without one and leaves every default out" % (
                             where, "/".join(str(w) for w in sorted(written)), qual, nparms, ndefault,
                             nparms - ndefault))
            continue
        closures = sorted(p for p in census.closure_defaults.get(qual, ()) if p[0] != CANARY_HEADER)
        if closures:
            wrong.append("%s -- a default template argument of `%s` holds a closure (%s): a closure's type has one "
                         "name whatever its body does, so what the use names cannot be compared -- write that default "
                         "as a named type or a value (a named type's use is laid out, its record compared)"
                         % (where, qual, ", ".join("%s:%d" % p[:2] for p in closures)))
            continue
        complete = [m for m in MODE_NAMES if not read[m]["open"]]
        if USES_WORD in facts and complete:
            wrong.append("%s -- the line ends with `%s`, and the use is no incomplete class in the %s mode(s): remove "
                         "the word" % (where, USES_WORD, ",".join(complete)))
            continue
        if USES_WORD not in facts and len(complete) < len(MODE_NAMES):
            wrong.append("%s -- %s" % (where, USES_INCOMPLETE))
            continue
        incomplete += USES_WORD in facts
        compared += 1
        groups: dict[str, list[str]] = {}
        for m in MODE_NAMES:
            groups.setdefault(read[m]["name"], []).append(m)
        if len(groups) > 1:
            said = demangled(compiler, list(groups))
            wrong.append("%s -- what it names, `%s` with every default left out, is not the same in every mode: %s -- "
                         "a default that follows the build mode" % (
                             where, qual, "; ".join("`%s` (`%s`) in %s" % (said[k], k, ",".join(ms))
                                                    for k, ms in groups.items())))
    return wrong, compared, laid, incomplete


def variables_wrong(census: Census) -> list[str]:
    """A variable template of the tree with a default template argument: refused, by name -- no list holds one."""
    return ["%s:%d: variable template %s carries a default template argument: say how it is held before it is "
            "written -- the census holds a class or an alias template's default by --default-arguments and a use "
            "that leaves it out, a variable template's by nothing" % (p[0], p[1], qual)
            for qual, places in sorted(census.defaulted_variable.items())
            for p in sorted(x for x in places if x[0] != CANARY_HEADER)[:1]]


def census_wrong(census: Census, excused: dict[tuple[str, int, str], tuple[str, str]] | None = None,
                 notes: list[str] | None = None) -> list[str]:
    """Every body that holds storage in some mode and has no record made from it in a mode it is defined in, less the
    bodies `excused` lists -- and every entry of it that names no body holding storage, or one laid out in some mode
    (a record IS made from it: the reason is not true, and it fails for the modes it is not laid out in). An entry
    names ONE body: by its header, its qualified name -- no identity (two overloads of a function, a member function of
    a class template and of its partial specialization give local classes of one name) -- and the digest of its own
    lines: the body it was written for, and no other. Moved, it holds, its line corrected in `notes`; edited or
    replaced, no body of that name has its digest, and the run fails naming each body of that name with its digest
    (whoever edits it re-reads the reason and writes the one it is for)."""
    wrong = []
    excused = excused or {}
    listed: dict[tuple[str, str], list[Body]] = {}
    for b in census.bodies.values():
        listed.setdefault((b.place[0], b.name), []).append(b)
    held: set[int] = set()  # the bodies the entries hold, each by its identity: never every body of a name
    for (header, line, name), (digest, why) in sorted(excused.items()):
        found = sorted((b for b in listed.get((header, name), []) if b.needs()), key=lambda b: b.place)
        if not found:
            wrong.append("%s:%d: the list of bodies not laid out names %s, which is no body of %s holding storage -- "
                         "correct or remove the entry" % (header, line, name, header))
            continue
        mine = [b for b in found if census.body_digest(b) == digest]
        several = len(mine) > 1
        if several:  # two bodies of one text: the line tells them apart
            mine = [b for b in mine if b.place[1] == line]
        if len(mine) != 1:
            wrong.append("%s:%d: the list of bodies not laid out names %s with the digest %s, and %s -- the body the "
                         "entry was written for was edited or replaced: re-read its reason, and if it is for one of "
                         "them write that one's line and digest" % (
                             header, line, name, digest,
                             "no body of that name holding storage has it now; they are at %s" % ", ".join(
                                 "line %d (digest %s)" % (b.place[1], census.body_digest(b)) for b in found)
                             if not several else "several of its text do, none at its line"))
            continue
        body = mine[0]
        held.add(id(body))
        if body.place[1] != line and notes is not None:
            notes.append("the list of bodies not laid out names %s at %s:%d; it is at %s:%d -- the line is "
                         "information, correct it" % (name, header, line, header, body.place[1]))
        laid = [m for m in MODE_NAMES if m in body.laid]
        missing = [m for m in MODE_NAMES if m in body.facts and m not in body.laid]
        if laid and not missing:
            wrong.append("%s:%d: the list of bodies not laid out names %s, which is laid out in every mode it is "
                         "defined in -- remove the entry" % (header, body.place[1], name))
        elif laid:
            wrong.append("%s:%d: the list of bodies not laid out names %s, which is laid out in the %s mode(s): a "
                         "record IS made from it, and it is not in the %s mode(s) -- lay it out there, and remove the "
                         "entry" % (header, body.place[1], name, ",".join(laid), ",".join(missing)))
    for body in sorted(census.bodies.values(), key=lambda b: b.place):
        needs = body.needs()
        if not needs or body.place[0] == CANARY_HEADER or id(body) in held:
            continue
        missing = [m for m in MODE_NAMES if m in body.facts and m not in body.laid]
        if not missing:
            continue
        add = {BODY_KINDS[0]: "`sizeof(%s)`, the arguments of one of its specializations for `...`",
               BODY_KINDS[1]: "`sizeof(%s)`, for `...` arguments that select this partial specialization",
               BODY_KINDS[2]: "`template " + body.tag + " %s;`, for each `...` the arguments of a specialization",
               BODY_KINDS[3]: "`template " + body.tag + " %s;`, for each `...` the arguments of a specialization of "
                              "what encloses it (it names a private one too)",
               BODY_KINDS[5]: "`sizeof(%s)`, for each `...` before its own arguments the arguments of a "
                              "specialization of what encloses it",
               BODY_KINDS[4]: "a use of `%s` that instantiates its body -- a call, in an inline function, with "
                              "arguments for each `...`"}[body.kind] % body.spelling
        if body.kind == BODY_KINDS[4] and "<deduction guide for " in body.name:
            guided = body.name.split("<deduction guide for ", 1)
            add = ("a declaration that deduces `%s%s`'s arguments through that guide, its default argument used -- "
                   "`%s%s x(<arguments>);` in an inline function" % (guided[0], guided[1].split(">", 1)[0],
                                                                    guided[0], guided[1].split(">", 1)[0]))
        elif body.kind == BODY_KINDS[4] and body.variable:
            add = ("a use of the variable template `%s`, with arguments for each `...`, in an inline function"
                   % body.spelling)
        elif body.kind == BODY_KINDS[4] and body.via and body.via[0] == "local":
            add = ("a call of `%s`, in an inline function, with arguments for each `...` -- its local class's member "
                   "`%s`, which no use outside it can name, must itself %s" % (
                       body.spelling, body.via[1], "call the generic lambda that holds it" if body.generic
                       else "be called there"))
        elif body.kind == BODY_KINDS[4] and body.via and body.via[0] == "friend":
            add = ("a call `%s(...)`, in an inline function, with an argument of `%s` -- a friend defined in its class "
                   "template has no qualified name: the argument's class finds it" % (body.spelling, body.via[1]))
        elif body.kind == BODY_KINDS[4] and body.generic:
            add = ("a use of `%s` that calls the generic lambda that holds it, with arguments for its `auto` "
                   "parameters -- a call, in an inline function, with arguments for each `...`" % body.spelling)
        elif body.kind == BODY_KINDS[3] and body.name.rsplit("::", 1)[-1].startswith("("):
            add = ("`sizeof(%s)`, for each `...` the arguments of a specialization -- an unnamed member class is laid "
                   "out with the class that holds it" % body.spelling.rsplit("::", 1)[0])
        held = [f for f in FACTS if f in needs]
        wrong.append("%s: %s %s holds %s; no record is made from it%s -- add to the instantiation header %s"
                     % (body.where(), body.kind, body.name, " and ".join([", ".join(held[:-1]), held[-1]] if len(held) > 1
                                                                       else held),
                        "" if len(missing) == len(body.facts) else " in the %s mode(s)" % ",".join(missing), add))
    return wrong


# --------------------------------------------------------------------------------------------------------------
# The census's canary: the census reads the AST's TEXT, and a compiler that prints a new word around a name makes it
# read wrong names and pass (clang 23 printed `referenced` before a namespace's name: a stub's specialization not
# instantiated whole passed). So every unit whose census runs ends with declarations the script writes and KNOWS --
# a nested, an inline and an anonymous namespace, each fact alone, a partial specialization, a member template and a
# member class, two stubs and a polymorphic specialization keyed by each, one instantiated whole -- and the census must
# read every one exactly, by its place, name, spelling, kind, facts and modes laid out, the stubs by their qualified
# names and the stub check naming the one specialization not whole, or the run fails: the reader proves itself on the
# compiler that runs it, every run. The canary then leaves the figures, the census's verdicts and the compare.

CANARY_HEADER = "abi-layout-canary.h"
CANARY_NS = "abi_layout_canary"
CANARY_SHOWN = 6  # the misreadings a failure names, then their count
# The C++ keywords the canary spells: never a macro name the canary undefines (the rest of what it spells is).
CXX_KEYWORDS = frozenset(("template", "typename", "struct", "class", "union", "namespace", "inline", "constexpr",
                          "virtual", "static", "return", "sizeof", "auto", "int", "unsigned", "long", "char", "bool",
                          "void", "const", "using", "alignas", "define", "include", "once", "pragma", "undef",
                          "if", "endif", "decltype", "noexcept", "delete", "__cplusplus", "ifdef", "else",
                          "NDEBUG"))  # NDEBUG: the canary reads the mode's own, never one a header defined
CANARY_SPELLING = "spelled"  # the directory of the canary's other spelling, `<dir>/spelled/../abi-layout-canary.h`


CANARY_ELSEWHERE = ("abi_layout_canary_elsewhere", "zz_canary_elsewhere")  # a namespace the filter does not keep


class Canary:
    """The canary's text for the first `--namespace` -- most of its declarations live in
    `<namespace>::abi_layout_canary`, which every mode's dump holds; some live outside the first namespace (the global
    namespace, a namespace whose name does not hold its text), which only the whole dump of WHOLE_MODE holds -- and
    what the census must read of it."""

    def __init__(self, namespace: str, whole_mode: str | None = WHOLE_MODE, cxx20: bool = False) -> None:
        ns = "%s::%s" % (namespace, CANARY_NS)
        self.ns = ns
        out = next((n for n in CANARY_ELSEWHERE if namespace not in n), CANARY_ELSEWHERE[0])
        self.lines = [
            "#pragma once",
            "// The census's canary (scripts/check-abi-layout-modes.py): what the census must read exactly.",
            "#include <cstddef>",
            "namespace %s {" % ns,
            "namespace nested {",
            "template <typename T>",
            "struct held {",
            "    T t;",
            "};",
            "} // namespace nested",
            "inline namespace in_inline {",
            "template <typename T>",
            "struct based : T {};",
            "} // namespace in_inline",
            "namespace {",
            "template <typename T>",
            "struct alignas(16) aligned {};",
            "} // namespace",
            "template <typename T>",
            "struct dynamic {",
            "    virtual ~dynamic() {}",
            "};",
            "template <typename T>",
            "struct part {",
            "    T t;",
            "};",
            "template <typename T>",
            "struct part<T *> {",
            "    T *p;",
            "};",
            "template <typename T>",
            "struct outer {",
            "    struct member {",
            "        T t;",
            "    };",
            "    template <typename U>",
            "    struct mt {",
            "        U u;",
            "    };",
            "};",
            # a name a macro pastes (spelled in clang's scratch space: placed by the declaration's range)
            "#define QB_ABI_LAYOUT_CANARY_PASTE(name) template <typename T> struct pasted_##name { T t; }",
            "QB_ABI_LAYOUT_CANARY_PASTE(one);",
            # one macro writing two bodies (one place, two names): one laid out, the other not
            "#define QB_ABI_LAYOUT_CANARY_TWICE template <typename T> struct twice { T t; }",
            "namespace first_use { QB_ABI_LAYOUT_CANARY_TWICE; }",
            "namespace second_use { QB_ABI_LAYOUT_CANARY_TWICE; }",
            # a member class and a member template defined out of their class template
            "template <typename T>",
            "struct outer_ool {",
            "    struct member;",
            "    template <typename U>",
            "    struct mt;",
            "};",
            "template <typename T>",
            "struct outer_ool<T>::member {",
            "    T t;",
            "};",
            "template <typename T>",
            "template <typename U>",
            "struct outer_ool<T>::mt {",
            "    U u;",
            "};",
            # names that are words of the dump
            "template <typename T>",
            "struct implicit {",
            "    T t;",
            "};",
            "template <typename T>",
            "struct definition {",
            "    T t;",
            "};",
            "namespace used {",
            "template <typename T>",
            "struct in_used {",
            "    T t;",
            "};",
            "} // namespace used",
            # local classes of a templated function, laid out by a call; a closure of templated code, counted
            "template <typename T>",
            "struct with_local {",
            "    static std::size_t f() {",
            "        struct local {",
            "            T t;",
            "        };",
            "        return sizeof(local);",
            "    }",
            "};",
            "template <typename T>",
            "std::size_t local_in() {",
            "    struct local_t {",
            "        T t;",
            "    };",
            "    auto closure = [] { return 0; };",
            "    return sizeof(local_t) + std::size_t(closure());",
            "}",
            # a member function defined out of its class template, holding a local class and a closure
            "template <typename T>",
            "struct with_ool {",
            "    static std::size_t f();",
            "};",
            "template <typename T>",
            "std::size_t with_ool<T>::f() {",
            "    struct ool_local {",
            "        T t;",
            "    };",
            "    auto ool_closure = [] { return 0; };",
            "    return sizeof(ool_local) + std::size_t(ool_closure());",
            "}",
            # a local class of a lambda: clang prints the lambda's body twice, the class is one body
            "template <typename T>",
            "std::size_t in_lambda() {",
            "    auto lambda = [] {",
            "        struct lambda_local {",
            "            T t;",
            "        };",
            "        return sizeof(lambda_local);",
            "    };",
            "    return lambda();",
            "}",
            # an explicit specialization written in its class template: a body, a record once its class is made
            "template <typename T>",
            "struct with_spec {",
            "    template <typename U>",
            "    struct inner_t {",
            "        U u;",
            "    };",
            "    template <>",
            "    struct inner_t<int> {",
            "        T t;",
            "    };",
            "};",
            # one macro writing a member class in a class template and in its partial specialization: one place, one
            # name, two records -- the census must say it cannot tell them apart
            "#define QB_ABI_LAYOUT_CANARY_STATE struct state { T t; }",
            "template <typename T>",
            "struct two_state {",
            "    QB_ABI_LAYOUT_CANARY_STATE;",
            "};",
            "template <typename T>",
            "struct two_state<T *> {",
            "    QB_ABI_LAYOUT_CANARY_STATE;",
            "};",
            # a class template with a default template argument, its body holding storage: read as one
            "template <typename T, int N = 2>",
            "struct defaulted {",
            "    T t[N];",
            "};",
            # an alias template and a variable template with a default template argument: each read as one
            "template <typename T, typename U = int>",
            "using alias_defaulted = defaulted<T>;",
            "template <typename T, int N = 3>",
            "inline constexpr int variable_defaulted = N;",
            # a class template whose default follows the mode, declared only (no layout), and an alias template of a
            # template the filtered dumps do not hold, its default following the mode: each use names two
            # specializations, which the census must read as two
            "#ifdef NDEBUG",
            "inline constexpr int default_follows_n = 1;",
            "#else",
            "inline constexpr int default_follows_n = 2;",
            "#endif",
            "template <typename T, int N = default_follows_n>",
            "struct default_follows;",
            # a class template with a default and a parameter pack of each kind -- of types, of values, of templates
            # --, declared only: each read as having one
            "template <typename T, typename U = int, typename... Ts>",
            "struct pack_type;",
            "template <typename T, int N = 1, int... Ns>",
            "struct pack_value;",
            "template <typename T, int N = 1, template <typename> class... Tts>",
            "struct pack_template;",
            # a local class of a generic lambda (its call operator a function template) and of a default member
            # initializer's lambda (its closure's class printed as a member of the class): one body each
            "template <typename T>",
            "std::size_t in_generic_lambda() {",
            "    auto g = [](auto x) {",
            "        struct generic_local {",
            "            T t;",
            "        };",
            "        return sizeof(generic_local) + sizeof(x);",
            "    };",
            "    return g(0);",
            "}",
            "template <typename T>",
            "struct with_nsdmi {",
            "    std::size_t n = [] {",
            "        struct nsdmi_local {",
            "            T t;",
            "        };",
            "        return sizeof(nsdmi_local);",
            "    }();",
            "};",
            # types printed on several lines (a lambda's body in a member's type), before a data member: under C++20,
            # where a lambda may stand in an unevaluated operand
            "template <typename T>",
            "struct multi_line {",
            "#if __cplusplus >= 202002L",
            "    using deleter = decltype([](T *p) {",
            "        delete p;",
            "    });",
            "    void f() noexcept(noexcept([] {",
            "        int s = 0;",
            "        return s;",
            "    }()));",
            "#endif",
            "    T t;",
            "};",
            # a function template whose own type is printed on several lines, holding a local class, instantiated:
            # what clang prints after its type -- that the specialization is an instantiation -- is read
            "#if __cplusplus >= 202002L",
            "template <typename T>",
            "std::size_t multi_line_fn(T) noexcept(noexcept([] { return 1; }())) {",
            "    struct multi_local {",
            "        T t;",
            "    };",
            "    return sizeof(multi_local);",
            "}",
            "inline std::size_t called_multi = multi_line_fn(0);",
            "#endif",
            # a member class of a local class of a plain function: its layout's name is the compiler's print of one
            # -- with a parameter, in a lambda, in an inline namespace: three things LLVM clang prints in it
            "inline namespace canary_inline {",
            "inline std::size_t local_member_in(int x) {",
            "    auto in_lambda = [] {",
            "        struct canary_local_outer {",
            "            struct canary_local_member {",
            "                int a;",
            "            };",
            "            canary_local_member m;",
            "        };",
            "        return sizeof(canary_local_outer);",
            "    };",
            "    return in_lambda() + static_cast<std::size_t>(x);",
            "}",
            "} // namespace canary_inline",
            "inline std::size_t called = with_local<int>::f() + local_in<int>() + with_ool<int>::f() + in_lambda<int>()",
            "                            + sizeof(with_spec<int>::inner_t<int>) + sizeof(with_spec<int>::inner_t<char>)",
            "                            + sizeof(two_state<int>) + sizeof(two_state<int *>) + sizeof(multi_line<int>)",
            "                            + in_generic_lambda<int>() + with_nsdmi<int>{}.n",
            "                            + local_member_in(0) + sizeof(defaulted<int>);",
            "struct stub {};",
            "struct other_stub {};",
            "inline constexpr std::size_t laid[] = {sizeof(nested::held<int>), sizeof(based<stub>),",
            "                                       sizeof(aligned<int>), sizeof(dynamic<other_stub>),",
            "                                       sizeof(part<int>), sizeof(part<int *>), sizeof(pasted_one<int>),",
            "                                       sizeof(first_use::twice<int>), sizeof(implicit<int>),",
            "                                       sizeof(definition<int>), sizeof(used::in_used<int>)};",
            "} // namespace %s" % ns,
            # outside the first namespace: read in the whole dump alone (WHOLE_MODE)
            "template <typename T>",
            "struct abi_layout_canary_global {",
            "    T t;",
            "};",
            "namespace %s {" % out,
            "template <typename T>",
            "struct held_elsewhere {",
            "    T t;",
            "};",
            "#define QB_ABI_LAYOUT_CANARY_PASTE_ELSEWHERE(name) template <typename T> struct pasted_##name { T t; }",
            "QB_ABI_LAYOUT_CANARY_PASTE_ELSEWHERE(elsewhere);",
            "struct stub_elsewhere {};",
            "template <typename T, int N>",
            "struct default_target;",
            "template <typename T>",
            "struct dynamic_elsewhere {",
            "    virtual ~dynamic_elsewhere() {}",
            "};",
            "inline constexpr std::size_t laid[] = {sizeof(::abi_layout_canary_global<int>),",
            "                                       sizeof(held_elsewhere<int>), sizeof(pasted_elsewhere<int>),",
            "                                       sizeof(dynamic_elsewhere<stub_elsewhere>)};",
            "} // namespace %s" % out,
            "template struct %s::dynamic<%s::stub>;" % (ns, ns),
            "template struct %s::outer<int>::member;" % ns,
            "template struct %s::outer<int>::mt<int>;" % ns,
            "template struct %s::outer_ool<int>::member;" % ns,
            "template struct %s::outer_ool<int>::mt<int>;" % ns,
            "namespace %s {" % ns,
            "template <typename T, int N = default_follows_n>",
            "using default_follows_alias = ::%s::default_target<T, N>;" % out,
            "} // namespace %s" % ns,
            # the canary's uses, as the census writes a line's
            use_line("%s::%s" % (namespace, USES_NAMESPACE), "c0", "%s::default_follows<int>" % ns, False),
            use_line("%s::%s" % (namespace, USES_NAMESPACE), "c1", "%s::default_follows_alias<int>" % ns, False),
            use_line("%s::%s" % (namespace, USES_NAMESPACE), "c2", "%s::pack_type<int>" % ns, False),
            use_line("%s::%s" % (namespace, USES_NAMESPACE), "c3", "%s::pack_value<int>" % ns, False),
            use_line("%s::%s" % (namespace, USES_NAMESPACE), "c4", "%s::pack_template<int>" % ns, False),
        ]
        data, base, virtual, alignment = FACTS
        cls, partial, member_template, member_class, local_class, member_spec = BODY_KINDS
        # A tree's macro must not rewrite the canary (`#define member m_` made the compiler read another canary, and
        # the run blamed the compiler): every identifier its declarations use is saved, undefined, and given back
        # after it (`#pragma push_macro`, `#undef`, `#pragma pop_macro`), its own macros among them.
        decl_at = self.lines.index("#include <cstddef>") + 1
        used = sorted({w for line in self.lines[decl_at:] if not line.lstrip().startswith("//")
                       for w in IDENTIFIER_RE.findall(re.sub(r"^#\s*define\s+", "", line).replace("##", " "))
                       if w not in CXX_KEYWORDS and not w.startswith("pragma")})
        self.lines[decl_at:decl_at] = ['#pragma push_macro("%s")' % w for w in used] + ["#undef %s" % w for w in used]
        self.lines += ['#pragma pop_macro("%s")' % w for w in reversed(used)]
        self.guarded = used
        # (its place, its qualified name) -> kind, spelling, facts, laid out (in every mode or in none): placed by the
        # line's text and the token the place points at -- its name, or where the name has no place of the tree's the
        # first token of the record's declaration, its class key
        self.bodies: dict[tuple[tuple[str, int, int], str], tuple[str, str, frozenset[str], bool]] = {}
        laid_none = {ns + "::second_use::twice"}
        for text, name, kind, qualified, spelling, facts in (
                ("struct held {", "held", cls, ns + "::nested::held", ns + "::nested::held<...>", {data}),
                ("struct based : T {};", "based", cls, ns + "::in_inline::based", ns + "::in_inline::based<...>",
                 {base}),
                ("struct alignas(16) aligned {};", "aligned", cls, ns + "::aligned", ns + "::aligned<...>",
                 {alignment}),
                ("struct dynamic {", "dynamic", cls, ns + "::dynamic", ns + "::dynamic<...>", {virtual}),
                ("struct part {", "part", cls, ns + "::part", ns + "::part<...>", {data}),
                ("struct part<T *> {", "part", partial, ns + "::part", ns + "::part<...>", {data}),
                ("struct outer {", "outer", cls, ns + "::outer", ns + "::outer<...>", set()),
                ("    struct member {", "member", member_class, ns + "::outer::member", ns + "::outer<...>::member",
                 {data}),
                ("    struct mt {", "mt", member_template, ns + "::outer::mt", ns + "::outer<...>::mt<...>", {data}),
                (self.lines[self.lines.index("QB_ABI_LAYOUT_CANARY_PASTE(one);") - 1], "struct", cls,
                 ns + "::pasted_one", ns + "::pasted_one<...>", {data}),
                (self.lines[self.lines.index("namespace first_use { QB_ABI_LAYOUT_CANARY_TWICE; }") - 1], "twice", cls,
                 ns + "::first_use::twice", ns + "::first_use::twice<...>", {data}),
                (self.lines[self.lines.index("namespace first_use { QB_ABI_LAYOUT_CANARY_TWICE; }") - 1], "twice", cls,
                 ns + "::second_use::twice", ns + "::second_use::twice<...>", {data}),
                ("struct outer_ool {", "outer_ool", cls, ns + "::outer_ool", ns + "::outer_ool<...>", set()),
                ("struct outer_ool<T>::member {", "member", member_class, ns + "::outer_ool::member",
                 ns + "::outer_ool<...>::member", {data}),
                ("struct outer_ool<T>::mt {", "mt", member_template, ns + "::outer_ool::mt",
                 ns + "::outer_ool<...>::mt<...>", {data}),
                ("struct implicit {", "implicit", cls, ns + "::implicit", ns + "::implicit<...>", {data}),
                ("struct definition {", "definition", cls, ns + "::definition", ns + "::definition<...>", {data}),
                ("struct in_used {", "in_used", cls, ns + "::used::in_used", ns + "::used::in_used<...>", {data}),
                ("struct with_local {", "with_local", cls, ns + "::with_local", ns + "::with_local<...>", set()),
                ("        struct local {", "local", local_class, ns + "::with_local::f()::local",
                 ns + "::with_local<...>::f", {data}),
                ("    struct local_t {", "local_t", local_class, ns + "::local_in()::local_t", ns + "::local_in<...>",
                 {data}),
                ("struct with_ool {", "with_ool", cls, ns + "::with_ool", ns + "::with_ool<...>", set()),
                ("    struct ool_local {", "ool_local", local_class, ns + "::with_ool::f()::ool_local",
                 ns + "::with_ool<...>::f", {data}),
                ("        struct lambda_local {", "lambda_local", local_class, ns + "::in_lambda()::lambda_local",
                 ns + "::in_lambda<...>", {data}),
                ("struct with_spec {", "with_spec", cls, ns + "::with_spec", ns + "::with_spec<...>", set()),
                ("    struct inner_t {", "inner_t", member_template, ns + "::with_spec::inner_t",
                 ns + "::with_spec<...>::inner_t<...>", {data}),
                ("    struct inner_t<int> {", "inner_t", member_spec, ns + "::with_spec::inner_t",
                 ns + "::with_spec<...>::inner_t<...>", {data}),
                ("struct two_state {", "two_state", cls, ns + "::two_state", ns + "::two_state<...>", set()),
                ("struct multi_line {", "multi_line", cls, ns + "::multi_line", ns + "::multi_line<...>", {data}),
                ("    struct multi_local {", "multi_local", local_class, ns + "::multi_line_fn()::multi_local",
                 ns + "::multi_line_fn<...>", {data}),
                ("struct defaulted {", "defaulted", cls, ns + "::defaulted", ns + "::defaulted<...>", {data}),
                ("        struct generic_local {", "generic_local", local_class, ns + "::in_generic_lambda()::generic_local",
                 ns + "::in_generic_lambda<...>", {data}),
                ("struct with_nsdmi {", "with_nsdmi", cls, ns + "::with_nsdmi", ns + "::with_nsdmi<...>", {data}),
                ("        struct nsdmi_local {", "nsdmi_local", local_class, ns + "::with_nsdmi::nsdmi_local",
                 ns + "::with_nsdmi<...>", {data}),
                ("struct two_state<T *> {", "two_state", partial, ns + "::two_state", ns + "::two_state<...>",
                 set()),
                ("struct abi_layout_canary_global {", "abi_layout_canary_global", cls, "abi_layout_canary_global",
                 "abi_layout_canary_global<...>", {data}),
                ("struct held_elsewhere {", "held_elsewhere", cls, out + "::held_elsewhere",
                 out + "::held_elsewhere<...>", {data}),
                (self.lines[self.lines.index("QB_ABI_LAYOUT_CANARY_PASTE_ELSEWHERE(elsewhere);") - 1], "struct", cls,
                 out + "::pasted_elsewhere", out + "::pasted_elsewhere<...>", {data}),
                ("struct dynamic_elsewhere {", "dynamic_elsewhere", cls, out + "::dynamic_elsewhere",
                 out + "::dynamic_elsewhere<...>", {virtual})):
            if text == "    struct multi_local {" and not cxx20:
                continue
            line = self.lines.index(text) + 1
            modes = set(MODE_NAMES) if qualified.startswith(ns + "::") else {whole_mode} - {None}
            self.bodies[((CANARY_HEADER, line, text.index(name) + 1), qualified)] = (
                kind, spelling, frozenset(facts), qualified not in laid_none, frozenset(modes))
        self.closures = frozenset((CANARY_HEADER, self.lines.index(line) + 1, line.index("[") + 1) for line in (
            "    auto closure = [] { return 0; };", "    auto ool_closure = [] { return 0; };",
            "    auto lambda = [] {", "    auto g = [](auto x) {", "    std::size_t n = [] {",
            "    auto in_lambda = [] {")
            + (("    using deleter = decltype([](T *p) {",
                "std::size_t multi_line_fn(T) noexcept(noexcept([] { return 1; }())) {") if cxx20 else ()))
        self.cxx20 = cxx20
        state_line = "#define QB_ABI_LAYOUT_CANARY_STATE struct state { T t; }"
        self.conflicts = frozenset({((CANARY_HEADER, self.lines.index(state_line) + 1, state_line.index("state {") + 1),
                                     ns + "::two_state::state")})
        self.stubs = frozenset((ns + "::stub", ns + "::other_stub", out + "::stub_elsewhere"))
        dynamic_place = next(p for p, q in self.bodies if q == ns + "::dynamic")
        elsewhere_place = next(p for p, q in self.bodies if q == out + "::dynamic_elsewhere")
        self.not_whole = ["%s::dynamic<%s::other_stub> (%s:%d)" % (ns, ns, CANARY_HEADER, dynamic_place[1]),
                          "%s::dynamic_elsewhere<%s::stub_elsewhere> (%s:%d)" % (out, out, CANARY_HEADER,
                                                                                elsewhere_place[1])]
        self.out = out
        # every name the canary may use: a tree's record in any of them is refused, whichever the run uses
        self.scopes = (ns, *CANARY_ELSEWHERE, CANARY_GLOBAL)

    def text(self) -> str:
        return "\n".join(self.lines) + "\n"

    def wrong(self, census: Census) -> list[str]:
        """What the census read of the canary in place of what it must: the stubs and the stub check first (what a
        misread lets pass), then each body."""
        out = []
        read_stubs = {s for s in census.stubs if CANARY_NS in s or s.startswith(self.out + "::")}
        if read_stubs != set(self.stubs):
            out.append("%s read in place of the stubs %s" % (
                ", ".join("`%s`" % s for s in sorted(read_stubs)) or "no stub",
                ", ".join("`%s`" % s for s in sorted(self.stubs))))
        named = sorted(d for d in unexplicit_dynamic(census) if CANARY_HEADER in d)
        if named != sorted(self.not_whole):
            out.append("%s read in place of the specializations keyed by a stub, not instantiated whole, %s" % (
                ", ".join("`%s`" % d for d in named) or "none", ", ".join("`%s`" % d for d in self.not_whole)))
        for (place, qualified), (kind, spelling, facts, laid_out, modes) in self.bodies.items():
            where = "%s:%d:%d" % place
            at = [b for b in census.bodies.values() if b.place == place]  # by place, then by name among those
            body = census.bodies.get((place, qualified)) or (at[0] if len(at) == 1 else None)
            if body is None:
                near = sorted("`%s` at %s" % (b.name, "%s:%d:%d" % b.place) for b in census.bodies.values()
                              if b.place[0] == CANARY_HEADER and b.place[1] == place[1])
                out.append("%s in place of the %s `%s` at %s" % (", ".join(near) or "nothing", kind, qualified, where))
                continue
            read = body.needs()
            for what, got, want in (("name", body.name, qualified), ("spelling", body.spelling, spelling),
                                    ("kind", body.kind, kind)):
                if got != want:
                    out.append("the %s `%s` in place of `%s` at %s" % (what, got, want, where))
            if read != facts:
                out.append("`%s` holding %s in place of %s" % (qualified, ", ".join(sorted(read)) or "nothing",
                                                               ", ".join(sorted(facts)) or "nothing"))
            if set(body.facts) != modes:
                out.append("`%s` defined in the modes %s in place of %s" % (
                    qualified, ",".join(m for m in MODE_NAMES if m in body.facts),
                    ",".join(m for m in MODE_NAMES if m in modes)))
            if body.laid != (modes if laid_out else set()):
                out.append("`%s` laid out in the modes %s in place of %s"
                           % (qualified, ",".join(m for m in MODE_NAMES if m in body.laid) or "none",
                              ",".join(m for m in MODE_NAMES if m in modes) if laid_out else "none"))
        closures = {e["begin"] for e in census.listing.values() if e["closure"] and not e["made"]
                    and e["place"][0] == CANARY_HEADER}
        if closures != (self.closures if census.listing else set()):
            out.append("the closures at %s in place of %s" % (
                ", ".join("%s:%d:%d" % c for c in sorted(closures)) or "none",
                ", ".join("%s:%d:%d" % c for c in sorted(self.closures))))
        held_at = next(((p, q) for p, q in self.bodies if q == self.ns + "::nested::held"), None)
        held_body = census.bodies.get(held_at) if held_at else None
        if held_body is not None and not (held_body.end and census.tree.get(_path_key(held_body.end[0] or "")) == CANARY_HEADER
                                          and held_body.end[1] == held_body.place[1] + 2):
            out.append("the end of `%s::nested::held`'s definition read at %s in place of %s:%d: the digest of a "
                       "body's lines cannot be trusted" % (
                           self.ns, "%s:%d" % (census.tree.get(_path_key(held_body.end[0] or ""), held_body.end[0]),
                                               held_body.end[1]) if held_body.end else "nothing",
                           CANARY_HEADER, held_body.place[1] + 2))
        local_at = next(((p, q) for p, q in self.bodies if q == self.ns + "::local_in()::local_t"), None)
        local_body = census.bodies.get(local_at) if local_at else None
        local_fn = self.lines.index("std::size_t local_in() {") + 1
        if local_body is not None and local_body.start != local_fn:
            out.append("the first line of `%s::local_in()`'s declaration read at %s in place of %s:%d: the digest of a "
                       "local class's lines cannot be trusted" % (
                           self.ns, "%s:%d" % (CANARY_HEADER, local_body.start) if local_body.start else "nothing",
                           CANARY_HEADER, local_fn))
        if census.listing and (self.ns + "::defaulted") not in census.defaulted:
            out.append("`%s::defaulted` not read as a class template with a default template argument" % self.ns)
        if census.listing:
            ndebug = [m for m in MODE_NAMES if "NDEBUG" in MODE_MACROS[m]]
            other = [m for m in MODE_NAMES if m not in ndebug]
            for use, template in (("c0", "default_follows"), ("c1", "default_follows_alias")):
                read = {m: use_read(census, m, use) for m in MODE_NAMES}
                held = {m: (r["name"] if r else None) for m, r in read.items()}
                ok = all(r is not None and r["written"] == 1 and r["template"] is not None
                         and r["template"][0] == "%s::%s" % (self.ns, template) and r["template"][2:5] == [2, 1, False]
                         for r in read.values())
                ok = ok and all(h is not None for h in held.values()) and len({held[m] for m in ndebug}) == 1 \
                    and len({held[m] for m in other}) == 1 and held[ndebug[0]] != held[other[0]]
                if not ok:
                    out.append("the canary's use of `%s::%s<int>`, whose default follows NDEBUG, read as %s: one "
                               "argument written of a template of two parameters, one defaulted; two names of the "
                               "specialization it names, one with NDEBUG and one without" % (
                                   self.ns, template, "; ".join(
                                       "%s: %s" % (m, "nothing" if r is None else "%s, %d written, of %s" % (
                                           "`%s`" % r["name"] if r["name"] else "no one name", r["written"],
                                           r["template"] and r["template"][0])) for m, r in read.items())))
            for use, template in (("c2", "pack_type"), ("c3", "pack_value"), ("c4", "pack_template")):
                read = {m: use_read(census, m, use) for m in MODE_NAMES}
                if not all(r is not None and r["template"] is not None and r["template"][0] == "%s::%s" % (
                        self.ns, template) and r["template"][2:5] == [3, 1, True] for r in read.values()):
                    out.append("the canary's `%s::%s`, a template of three parameters, one defaulted, the last a pack, "
                               "read as %s" % (self.ns, template, "; ".join(
                                   "%s: %s" % (m, "nothing" if r is None or r["template"] is None else
                                               "%s, %d parameter(s), %d defaulted, a pack %s" % (
                                                   r["template"][0], r["template"][2], r["template"][3],
                                                   {True: "read", False: "not read", None: "unknown"}[r["template"][4]]))
                                   for m, r in read.items())))
        if census.listing and (self.ns + "::alias_defaulted") not in census.defaulted_alias:
            out.append("`%s::alias_defaulted` not read as an alias template with a default template argument" % self.ns)
        if census.listing and (self.ns + "::variable_defaulted") not in census.defaulted_variable:
            out.append("`%s::variable_defaulted` not read as a variable template with a default template argument"
                       % self.ns)
        conflicts = {k for k in census.conflicts if k[0][0] == CANARY_HEADER}
        if conflicts != set(self.conflicts):
            out.append("%s said two bodies it cannot tell apart in place of %s" % (
                ", ".join("`%s` at %s:%d:%d" % ((q,) + p) for p, q in sorted(conflicts)) or "nothing",
                ", ".join("`%s` at %s:%d:%d" % ((q,) + p) for p, q in sorted(self.conflicts))))
        unknown = sorted("`%s` at %s" % (b.name, "%s:%d:%d" % b.place) for b in census.bodies.values()
                         if b.place[0] == CANARY_HEADER and (b.place, b.name) not in self.bodies
                         and (b.place, b.name) not in self.conflicts)
        if unknown:
            out.append("%s read where the canary declares no such body" % ", ".join(unknown))
        return out


CANARY_GLOBAL = "abi_layout_canary_global"
CANARY_GLOBAL_RE = re.compile(r"^(?:struct|class|union) %s<" % CANARY_GLOBAL)


def canary_record(key: str, scopes: tuple[str, ...]) -> bool:
    """A record of the canary's: read by the census, never compared -- its OWN name (after its class key, before any
    argument) begins with one of the canary's namespaces (`<first namespace>::abi_layout_canary`, the two outside the
    first one), or it is the global class template by its whole name. A tree's record in a namespace named
    `abi_layout_canary` elsewhere, and a specialization keyed by a type of the canary's, are records of the TU:
    compared."""
    if not scopes:
        return False
    own = key.split(" ", 1)[-1]
    return bool(CANARY_GLOBAL_RE.match(key)) or any(own.startswith(n + "::") for n in scopes if n != CANARY_GLOBAL)


# --------------------------------------------------------------------------------------------------------------
# The positive control

CONTROL_NS = "qb_abi_layout_control"
OTHER_NS = "qb_abi_layout_other"
# (the macro's tag, the conditional of its plants, the macros whose definition in a mode makes it hold -- each
# (name, defined?)). The modes in which it holds come from what the compiler predefines in each (predefined()).
CONTROL_MACROS = (("ndebug", "#ifndef NDEBUG", (("NDEBUG", False),)),
                  ("udebug", "#ifdef _DEBUG", (("_DEBUG", True),)),
                  ("debug", "#ifdef DEBUG", (("DEBUG", True),)),
                  ("optimize", "#ifndef __OPTIMIZE__", (("__OPTIMIZE__", False),)),
                  ("optimize_size", "#ifdef __OPTIMIZE_SIZE__", (("__OPTIMIZE_SIZE__", True),)),
                  ("no_inline", "#ifdef __NO_INLINE__", (("__NO_INLINE__", True),)),
                  # CMake's optimized configurations against Debug: the two together
                  ("release", "#if defined(NDEBUG) && defined(__OPTIMIZE__)", (("NDEBUG", True), ("__OPTIMIZE__", True))))
PREDEFINE_RE = re.compile(r"^#define (\w+)(?:[ (]|$)", re.M)


def predefined(compiler: str, flags: list[str], jobs: int) -> dict[str, frozenset[str]]:
    """{mode: the build-mode and optimizer macros the compiler defines there}: `-dM -E` of an empty unit, with the
    caller's flags and the mode's -- a flag of the caller's (-fno-inline) defines __NO_INLINE__ at every level."""
    def one(mode: str) -> frozenset[str]:
        cmd = [compiler, *flags, *mode_flags(mode), "-dM", "-E", "-x", "c++", "-"]
        try:
            proc = subprocess.run(cmd, input="", capture_output=True, text=True, encoding="utf-8", errors="replace",
                                  timeout=300)
        except (FileNotFoundError, PermissionError) as exc:
            raise Failure("cannot run the compiler %s: %s" % (compiler, exc)) from exc
        if proc.returncode != 0:
            raise Failure("the %s mode does not preprocess an empty unit (exit status %d):\n%s" % (
                mode, proc.returncode, "\n".join("    " + line for line in first_errors(proc.stderr))))
        names = set(PREDEFINE_RE.findall(proc.stdout))
        return frozenset(names & set(BUILD_MODE_MACROS + OPTIMIZER_MACROS))
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, jobs)) as pool:
        futures = {mode: pool.submit(one, mode) for mode in MODE_NAMES}
        defined = {mode: f.result() for mode, f in futures.items()}
    # The build-mode macros are the modes' own (-D/-U after the caller's flags): a compiler that does not define them so
    # compiles no mode it is asked for -- a failure, never "not testable".
    wrong = ["%s: %s" % (mode, ", ".join("%s %s" % (m, "not defined" if m in MODE_MACROS[mode] else "defined")
                                          for m in BUILD_MODE_MACROS if (m in defined[mode]) != (m in MODE_MACROS[mode])))
             for mode in MODE_NAMES if any((m in defined[mode]) != (m in MODE_MACROS[mode]) for m in BUILD_MODE_MACROS)]
    if wrong:
        raise Failure("the compiler does not define the build-mode macros each mode asks for (-dM -E): %s"
                      % "; ".join(wrong))
    return defined


def holding(defined: dict[str, frozenset[str]], when: tuple[tuple[str, bool], ...]) -> tuple[str, ...]:
    """The modes in which a conditional holds."""
    return tuple(m for m in MODE_NAMES if all((name in defined[m]) == want for name, want in when))


def control_modes(defined: dict[str, frozenset[str]]) -> tuple[dict[str, tuple[str, ...]], list[str]]:
    """{tag: the modes its plants hold in} for the macros this build tells apart, and the words for those it does not:
    a conditional that holds in every mode or in none plants nothing that can differ -- not testable on this build,
    said by name, never a broken compare."""
    modes, untestable = {}, []
    for tag, cond, when in CONTROL_MACROS:
        held = holding(defined, when)
        if 0 < len(held) < len(MODE_NAMES):
            modes[tag] = held
        else:
            untestable.append("%s (`%s` holds in %s mode)" % (tag, cond, "every" if held else "no"))
    return modes, untestable


def enum_probe_key(enum: str) -> str:
    return "struct %s<enum %s>" % (ENUM_PROBE, enum)


def control_fixture() -> str:
    parts = ["#include <atomic>", "#include <cstddef>", "#include <cstdint>", "#include <type_traits>", """
namespace {ns} {{
#ifdef NDEBUG
inline constexpr bool debug = false;
#else
inline constexpr bool debug = true;
#endif
using tick_t = std::conditional_t<debug, std::uint64_t, std::uint32_t>;
enum class probe_kind : std::conditional_t<debug, std::uint16_t, std::uint8_t> {{ none, armed }};
struct const_alias {{
    tick_t ticks;
    std::uint64_t next;
}};
struct const_enum {{
    probe_kind kind;
    std::uint32_t next;
}};
struct both {{
    int a;
#if defined(DEBUG) && defined(_DEBUG)
    int both_debug;
#endif
}};
}} // namespace {ns}""".format(ns=CONTROL_NS)]
    for t, c, _when in CONTROL_MACROS:
        parts.append("""
namespace {ns} {{
struct member_{t} {{
    int a;
{c}
    int extra;
#endif
}};
struct base_extra_{t} {{
    long pad[2];
}};
struct base_{t}
{c}
    : base_extra_{t}
#endif
{{
    int a;
}};
struct virtual_{t} {{
    int a;
{c}
    virtual void check() const;
#endif
}};
struct align_{t} {{
{c}
    alignas(32)
#endif
    int a;
}};
{c}
using counter_{t} = std::uint64_t;
#else
using counter_{t} = std::uint32_t;
#endif
struct alias_pad_{t} {{
    counter_{t} n;
    std::uint64_t next;
}};
enum class level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
struct enum_pad_{t} {{
    level_{t} l;
    std::uint32_t next;
}};
enum class kind_{t} :
{c}
    std::int64_t
#else
    std::int8_t
#endif
{{ k0, k1 }};
struct enum_type_{t} {{
    kind_{t} k;
    char c;
}};
enum wide_{t} {{
    w0_{t},
{c}
    wbig_{t} = 0x100000000,
#endif
}};
struct enum_wide_{t} {{
    wide_{t} w;
    char c;
}};
enum class cv_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
struct const_member_{t} {{
    const cv_level_{t} l;
    std::uint32_t next;
}};
enum class vol_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
struct volatile_member_{t} {{
    volatile vol_level_{t} l;
    std::uint32_t next;
}};
typedef enum :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ tag_lo_{t}, tag_hi_{t} }} tag_{t}_t;
struct typedef_enum_{t} {{
    tag_{t}_t tag;
    std::uint32_t next;
}};
struct unnamed_enum_{t} {{
    enum :
{c}
        std::uint16_t
#else
        std::uint8_t
#endif
    {{ u_lo_{t}, u_hi_{t} }} state;
    std::uint32_t next;
}};
struct nested_enum_{t} {{
    struct {{
        enum :
{c}
            std::uint16_t
#else
            std::uint8_t
#endif
        {{ n_lo_{t}, n_hi_{t} }} e;
        std::uint32_t pad;
    }} s;
    std::uint32_t next;
}};
template <class T>
struct box_{t} {{
    T v;
{c}
    T shadow;
#endif
}};
struct boxed_{t} {{
    box_{t}<int> b;
}};
{c}
struct only_{t} {{
    int a;
}};
#endif
template <class T>
struct once_same_{t} {{
    T v;
}};
template <class T>
struct once_split_{t} {{
    T v;
{c}
    T extra;
#endif
}};
inline std::size_t once_use_{t}() {{
{c}
    return sizeof(once_same_{t}<int>) + sizeof(once_split_{t}<int>);
#else
    return 0;
#endif
}}
template <class T>
struct select_{t} {{
    T slots[2];
}};
{c}
using selected_{t} = long long;
#else
using selected_{t} = int;
#endif
inline select_{t}<selected_{t}> &selected_ring_{t}() {{ // one object per program, of the specialization a mode selects
    static select_{t}<selected_{t}> r{{}};
    return r;
}}
template <class T>
struct also_{t} {{
    T slots[2];
}};
struct also_stats_{t} {{
    also_{t}<int> recent; // the specialization the other modes select, held in every mode: one way only
}};
inline also_{t}<selected_{t}> &also_ring_{t}() {{
    static also_{t}<selected_{t}> r{{}};
    return r;
}}
template <class T>
struct out_{t} {{
    T v;
}};
static_assert(sizeof(out_{t}<int>) != 0, "instantiated in every mode: the way out of an assert's instantiation");
inline std::size_t out_use_{t}() {{
{c}
    return sizeof(out_{t}<int>);
#else
    return 0;
#endif
}}
enum class sign_{t} :
{c}
    std::uint8_t
#else
    std::int8_t
#endif
{{ lo, hi }};
struct atomic_sign_{t} {{
    std::atomic<sign_{t}> s; // the same size, another signedness: the probe of the enumeration inside the atomic
    std::uint32_t next;
}};
struct calm_{t} {{
    int a;
{c}
    static int counter;
    static constexpr int level = 1;
    void check() const;
    using size_type = std::size_t;
    static_assert(sizeof(int) >= 2, "an int");
#endif
    int value() const {{
{c}
        return a + 1;
#else
        return a;
#endif
    }}
}};
inline int local_{t}() {{
    struct local_state_{t} {{
        int a;
{c}
        int extra;
#endif
    }};
    static local_state_{t} s{{}};
    return s.a;
}}
inline int twin_a_{t}() {{
    struct twin_local_{t} {{
        int a;
    }};
    static twin_local_{t} s{{}};
    return s.a;
}}
inline long twin_b_{t}() {{ // the one that differs sorts after the one that does not: a key holds both
    struct twin_local_{t} {{
        long b;
{c}
        long extra;
#endif
    }};
    static twin_local_{t} s{{}};
    return s.b;
}}
inline int lambda_{t}(int x) {{
    static auto fn_{t} = [a = x
{c}
                         , b = x
#endif
    ]() {{ return a; }};
    return fn_{t}();
}}
enum class local_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
inline int local_enum_{t}() {{
    struct local_enum_holder_{t} {{
        local_level_{t} l;
        std::uint32_t next;
    }};
    static local_enum_holder_{t} h{{}};
    return int(h.next);
}}
enum class collide_level_{t} :
{c}
    std::uint16_t
#else
    std::uint8_t
#endif
{{ lo, hi }};
inline int collide_{t}() {{
    struct qb_abi_collide_{t} {{ // named as a structure of the global namespace, a member of the same name
        collide_level_{t} l;
        std::uint32_t next;
    }};
    static qb_abi_collide_{t} c{{}};
    return int(c.next);
}}
inline int same_a_{t}() {{
    struct same_local_{t} {{
        int a;
    }};
    static same_local_{t} s{{}};
    return s.a;
}}
inline int same_b_{t}() {{ // two local classes of one name, alike but in one mode: the other keeps its layout
    struct same_local_{t} {{
        int a;
{c}
        int extra;
#endif
    }};
    static same_local_{t} s{{}};
    return s.a;
}}
template <class T>
inline int copies_{t}(T v) {{
    auto empty_{t} = [] {{ return 1; }};
    auto capture_{t} = [v] {{ return int(v); }};
    return empty_{t}() + capture_{t}();
}}
inline int copies_use_{t}() {{ // some modes instantiate more: a copy of a closure, and one of another layout
{c}
    return copies_{t}(1) + copies_{t}(2L);
#else
    return copies_{t}(1);
#endif
}}
}} // namespace {ns}
struct qb_abi_collide_{t} {{
    int l;
}};
enum qb_abi_glevel_{t} : unsigned {{ qb_abi_g0_{t}, qb_abi_g1_{t} }};
struct qb_abi_unnamed_bits_{t} {{ // an unnamed bit-field of an enumeration type: no member, nothing to probe
    unsigned a : 3;
    qb_abi_glevel_{t} : 5;
    unsigned b : 8;
}};
namespace {other} {{
struct noisy_{t} {{
    int a;
{c}
    int extra;
#endif
}};
struct contained_{t} {{
    int a;
{c}
    int extra;
#endif
}};
struct base_held_{t} {{
    int a;
{c}
    int extra;
#endif
}};
template <class T>
struct wrap_{t} {{
    T v;
{c}
    int extra;
#endif
}};
template <class T>
struct trait_{t} {{
    T *p;
}};
}} // namespace {other}
namespace {ns} {{
struct holds_{t} {{
    {other}::contained_{t} c;
}};
struct derives_{t} : {other}::base_held_{t} {{
    int b;
}};
inline {other}::wrap_{t}<calm_{t}> wrapped_{t}{{}};
inline std::size_t trait_size_{t}() {{
{c}
    return sizeof({other}::trait_{t}<member_{t}>);
#else
    return 0;
#endif
}}
}} // namespace {ns}""".format(ns=CONTROL_NS, other=OTHER_NS, t=t, c=c))
    return "\n".join(parts) + "\n"


def control_expected(fixture: str, defined: dict[str, frozenset[str]]) -> dict[str, tuple[str, str, tuple[str, ...],
                                                                                       list[str] | None]]:
    """{key: (plant, why, the modes in which it differs from the others, its holders or None)}, for the plants this
    build tells apart."""
    ns, other = CONTROL_NS, OTHER_NS
    testable, _ = control_modes(defined)
    ndebug_modes = holding(defined, (("NDEBUG", False),))
    both_modes = holding(defined, (("_DEBUG", True), ("DEBUG", True)))
    exp: dict[str, tuple[str, str, tuple[str, ...], list[str] | None]] = {
        "struct %s::const_alias" % ns: ("an alias through a constant", OWN, ndebug_modes, None),
        enum_probe_key("%s::probe_kind" % ns): ("an enumeration through a constant", ENUMERATION, ndebug_modes,
                                                 ["struct %s::const_enum" % ns]),
        "struct %s::both" % ns: ("a member under _DEBUG and DEBUG", OWN, both_modes, None),
    }
    lines = fixture.split("\n")
    for t, modes in testable.items():
        own = lambda name: "struct %s::%s" % (ns, name)  # noqa: E731
        for plant, key, why, holders in (
                ("member", own("member_" + t), OWN, None),
                ("base", own("base_" + t), OWN, None),
                ("virtual", own("virtual_" + t), OWN, None),
                ("alignment", own("align_" + t), OWN, None),
                ("padded alias", own("alias_pad_" + t), OWN, None),
                ("padded enumeration", enum_probe_key("%s::level_%s" % (ns, t)), ENUMERATION, [own("enum_pad_" + t)]),
                ("enumeration type", own("enum_type_" + t), OWN, None),
                ("enumeration type", enum_probe_key("%s::kind_%s" % (ns, t)), ENUMERATION, [own("enum_type_" + t)]),
                ("widened enumeration", own("enum_wide_" + t), OWN, None),
                ("widened enumeration", enum_probe_key("%s::wide_%s" % (ns, t)), ENUMERATION,
                 [own("enum_wide_" + t)]),
                ("template", own("box_%s<int>" % t), OWN, None),
                ("template", own("boxed_" + t), OWN, None),
                ("one-mode record", own("only_" + t), ONE_MODE, None),
                ("one-mode template, split", own("once_split_%s<int>" % t), ONE_MODE_SPEC, None),
                ("one-mode template, alike (the price)", own("once_same_%s<int>" % t), ONE_MODE_SPEC, None),
                ("one-way selected specialization", own("also_%s<long long>" % t), ONE_MODE_SPEC, None),
                ("enumeration held through std::atomic, another signedness", enum_probe_key("%s::sign_%s" % (ns, t)),
                 ENUMERATION, None),
                ("held member", "struct %s::contained_%s" % (other, t), FOREIGN, [own("holds_" + t)]),
                ("held member", own("holds_" + t), OWN, None),
                ("held base", "struct %s::base_held_%s" % (other, t), FOREIGN, [own("derives_" + t)]),
                ("held base", own("derives_" + t), OWN, None),
                ("held by nothing", "struct %s::noisy_%s" % (other, t), FOREIGN, []),
                ("instantiated", "struct %s::wrap_%s<struct %s::calm_%s>" % (other, t, ns, t), FOREIGN, None),
                ("local class", "struct local_state_" + t, FOREIGN, None),
                ("two local classes of one name", "struct twin_local_" + t, FOREIGN, None),
                ("two local classes of one name alike", "struct same_local_" + t, FOREIGN, None),
                ("const member's enumeration", enum_probe_key("%s::cv_level_%s" % (ns, t)), ENUMERATION,
                 [own("const_member_" + t)]),
                ("volatile member's enumeration", enum_probe_key("%s::vol_level_%s" % (ns, t)), ENUMERATION,
                 [own("volatile_member_" + t)]),
                ("enumeration named by a typedef", "struct %s<%s::tag_%s_t>" % (ENUM_PROBE, ns, t), ENUMERATION,
                 [own("typedef_enum_" + t)]),
                ("selected specialization", own("select_%s<long long>" % t), ONE_MODE_SPEC, None),
                ("selected specialization", own("select_%s<int>" % t), ONE_MODE_SPEC, None),
                ("local class's enumeration", enum_probe_key("%s::local_level_%s" % (ns, t)), ENUMERATION,
                 ["struct local_enum_holder_" + t]),
                ("enumeration of a local class named as a structure", enum_probe_key("%s::collide_level_%s" % (ns, t)),
                 ENUMERATION, ["struct qb_abi_collide_" + t])):
            exp[key] = (plant, why, modes, holders)
        marker = "    static auto fn_%s = [" % t
        row = next(i for i, line in enumerate(lines) if line.startswith(marker))
        exp["class (lambda at <stdin>:%d:%d)" % (row + 1, len(marker))] = ("lambda capture", FOREIGN, modes, None)
        row = next(i for i, line in enumerate(lines) if line == "struct unnamed_enum_%s {" % t) + 1
        exp[enum_probe_key("%s::unnamed_enum_%s::(unnamed at <stdin>:%d:5)" % (ns, t, row + 1))] = (
            "unnamed enumeration", ENUMERATION, modes, [own("unnamed_enum_" + t)])
        row = next(i for i, line in enumerate(lines) if line == "struct nested_enum_%s {" % t) + 1
        exp[enum_probe_key("%s::nested_enum_%s::(unnamed at <stdin>:%d:9)" % (ns, t, row + 2))] = (
            "unnamed enumeration in a member of unnamed type", ENUMERATION, modes,
            [own("nested_enum_" + t), own("nested_enum_%s::(unnamed at <stdin>:%d:5)" % (t, row + 1))])
    return exp


def control_grown(fixture: str, testable: dict[str, tuple[str, ...]]) -> list[str]:
    """The closures some modes instantiate more of -- an identical copy, and one of another layout -- each record of
    the other modes among them: counted, never named."""
    lines = fixture.split("\n")
    out = []
    for t in testable:
        for marker in ("    auto empty_%s = [" % t, "    auto capture_%s = [" % t):
            row = next(i for i, line in enumerate(lines) if line.startswith(marker))
            out.append("class (lambda at <stdin>:%d:%d)" % (row + 1, len(marker)))
    return out


TWINS = ["struct {ns}::calm_{t}", "struct {ns}::out_{t}<int>", "struct qb_abi_unnamed_bits_{t}"]
COUNTED = ["struct {other}::trait_{t}<struct {ns}::member_{t}>"]


def control_key(key: str, found: Compared) -> str:
    """The key under which this compiler names a planted record: clang 22 names an unnamed enumeration declared in a
    member of unnamed type through `(unnamed struct)`, AppleClang 21 without it."""
    if key not in found.findings and "(unnamed at <stdin>" in key:
        head, sep, tail = key.rpartition("::(unnamed at <stdin>")
        other = head + "::(unnamed struct)" + sep + tail
        if other in found.findings:
            return other
    return key


def check_control(found: Compared, fixture: str, defined: dict[str, frozenset[str]]) -> list[str]:
    """What the control's compare got wrong (empty: it came out exactly)."""
    wrong: list[str] = []
    testable, _ = control_modes(defined)
    expected = {control_key(k, found): v for k, v in control_expected(fixture, defined).items()}
    for key, (plant, why, modes, holders) in sorted(expected.items()):
        finding = found.findings.get(key)
        if finding is None:
            wrong.append("the planted %s `%s` is not named" % (plant, key))
            continue
        want = sorted([modes, tuple(m for m in MODE_NAMES if m not in modes)])
        got = partition(finding.layouts)
        if got != want:
            wrong.append("the planted %s `%s` is named for modes %s, not %s" % (plant, key, got, want))
        if finding.why != why:
            wrong.append("the planted %s `%s` is named as %r, not %r" % (plant, key, finding.why, why))
        if holders is not None and finding.holders != holders:
            wrong.append("the planted %s `%s` is named as held by %s, not %s" % (plant, key, finding.holders, holders))
    for t, _c, _when in CONTROL_MACROS:
        for twin in TWINS:
            twin = twin.format(ns=CONTROL_NS, other=OTHER_NS, t=t)
            if twin in found.findings or twin in found.counted:
                wrong.append("the twin `%s` is seen differing: it changes no layout" % twin)
        if t not in testable:
            continue
        for name in COUNTED:
            key = name.format(ns=CONTROL_NS, other=OTHER_NS, t=t)
            if key not in found.counted:
                wrong.append("`%s` exists in some modes only and is not counted" % key)
    for key in control_grown(fixture, testable):
        if key not in found.grown:
            wrong.append("`%s` is held more in some modes, every record of the others among them, and is not counted so"
                         % key)
    for key in sorted(set(found.findings) - set(expected)):
        wrong.append("`%s` is named, and nothing was planted there" % key)
    return wrong


# --------------------------------------------------------------------------------------------------------------
# The headers

def collect_headers(include_root: str | None, trees: list[str], named: list[str],
                    excludes: list[str]) -> tuple[list[str], dict[str, list[str]]]:
    """The TU's headers in order -- the named ones first -- and what each exclusion took."""
    patterns = []
    for rx in excludes:
        try:
            patterns.append((rx, re.compile(rx)))
        except re.error as exc:
            raise Failure("--exclude %r is no regular expression: %s" % (rx, exc)) from exc
    taken: dict[str, list[str]] = {rx: [] for rx in excludes}
    found: list[str] = []
    for tree in trees:
        base = os.path.join(include_root, tree)
        if not os.path.isdir(base):
            raise Failure("no such tree: %s" % base)
        for dirpath, dirnames, filenames in os.walk(base):
            dirnames.sort()
            for name in sorted(filenames):
                if not name.endswith(HEADER_SUFFIXES):
                    continue
                rel = os.path.relpath(os.path.join(dirpath, name), include_root).replace(os.sep, "/")
                hit = [rx for rx, p in patterns if p.search(rel)]
                for rx in hit:
                    taken[rx].append(rel)
                if not hit:
                    found.append(rel)
    stale = [rx for rx, hit in taken.items() if not hit]
    if stale and trees:
        raise Failure("an exclusion that excludes nothing (its header moved or is gone): %s" % ", ".join(stale))
    headers = list(named)
    headers += [h for h in sorted(found) if h not in named]
    return headers, taken


# --------------------------------------------------------------------------------------------------------------
# The self-test: the refusals, each on a planted case

# Two of the prices, each with a way out to fill in: a record nested in a specialization, a closure a specialization's
# member initializer declares.
_PRICE_NESTED = ("namespace qb {\ntemplate <class T>\nstruct task_like {\n    struct promise_type {\n        T v;\n"
                 "    };\n    T value;\n};\n%s#ifndef NDEBUG\ninline task_like<short>::promise_type debug_only_promise() {\n"
                 "    return {};\n}\n#endif\n}\n")
_PRICE_CLOSURE = ("#include <cassert>\nnamespace qb {\ntemplate <class T>\nstruct keyed {\n    T key{};\n"
                  "    int (*hash)(T) = [](T v) { return static_cast<int>(v); };\n};\n%s\nstruct anchor_keyed {\n"
                  "    keyed<int> k;\n};\ninline int check(int x) {\n    assert(keyed<long>{}.hash(x) == x);\n"
                  "    return x;\n}\n}\n")
def _op_typedef() -> str:
    """A typedef-named enumeration -- printed without `enum` -- of a local class of each operator whose own name holds
    `*` or `&`, and of conversions to a pointer, a reference and a function pointer: never probed, whichever scope the
    compiler prints its type through."""
    holder = ("        struct holder_{k} {{\n            typedef enum {{\n#ifdef NDEBUG\n                lo = -1\n#else\n"
              "                lo = 1\n#endif\n            }} pick_{k};\n            pick_{k} k;\n        }};\n"
              "        static holder_{k} h{{}};\n        (void)h;\n")
    ops = (("star", "int operator*(const op_t &) const", "v"), ("amp", "int operator&(const op_t &) const", "v"),
           ("and", "bool operator&&(const op_t &) const", "true"), ("arrow_star", "int operator->*(int) const", "v"),
           ("star_assign", "op_t &operator*=(int)", "*this"), ("amp_assign", "op_t &operator&=(int)", "*this"),
           ("conv_ptr", "operator const char *() const", "nullptr"), ("conv_ref", "operator const int &() const", "v"),
           ("conv_fptr", "operator fptr() const", "nullptr"))
    body = "".join("    %s {\n%s        return %s;\n    }\n" % (sig, holder.format(k=k), ret) for k, sig, ret in ops)
    return ("namespace qb {\nstruct op_anchor {\n    int a;\n};\nstruct op_t {\n    using fptr = int (*)(int);\n"
            "    int v = 0;\n" + body + "};\n}\n")


OP_TYPEDEF_KINDS = ("star", "amp", "and", "arrow_star", "star_assign", "amp_assign", "conv_ptr", "conv_ref", "conv_fptr")


SELF_TEST_HEADERS = {
    "planted/op_typedef.h": _op_typedef(),
    # An alias of the local class's name: decltype(g_busy::k) names the alias's int, not the local class's
    # typedef-named enumeration -- the probe measures `int`, and is not taken for it.
    "planted/collide_alias_typedef.h": ("struct g_other {\n    int k;\n};\nusing g_busy = g_other;\nnamespace qb {\n"
                                        "struct g_anchor {\n    int a;\n};\ninline int g_state() {\n"
                                        "    struct g_busy {\n        typedef enum {\n#ifdef NDEBUG\n            lo = -1\n"
                                        "#else\n            lo = 1\n#endif\n        } sign_t;\n        sign_t k;\n"
                                        "    };\n    static g_busy b{};\n    return int(b.k);\n}\n}\n"),
    "planted/clean.h": "namespace qb {\nstruct clean_a {\n    int a;\n};\nstruct clean_b {\n    long b;\n};\n}\n",
    "planted/layout.h": ("namespace qb {\nstruct planted_layout {\n    int a;\n#ifndef NDEBUG\n    int debug_only;\n#endif\n"
                         "};\n}\n"),
    "planted/refuse_udebug.h": "#ifdef _DEBUG\n#error planted: this header refuses _DEBUG\n#endif\nnamespace qb {\nstruct r {\n};\n}\n",
    "planted/warns.h": ("namespace qb {\nstruct warns {\n    int a;\n};\ninline int warns_f() {\n    int unused = 0;\n"
                        "    return 0;\n}\n}\n"),
    # <type_traits> first: a probe's instantiation error inside it is printed under an include stack that names a
    # header line of the TU, which blames no header. An enumeration of a function: no probe names it.
    "planted/enum_local.h": ("#include <type_traits>\nnamespace qb {\nstruct anchor {\n    int a;\n};\n"
                             "inline int enum_local() {\n    enum class local_kind : unsigned char { a = 1, b };\n"
                             "    struct holder {\n        local_kind k;\n    };\n    static holder h{};\n"
                             "    return int(h.k);\n}\n}\n"),
    # An unnamed enumeration of a local class: no probe names it.
    "planted/enum_unnamed_local.h": ("#include <type_traits>\nnamespace qb {\nstruct anchor {\n    int a;\n};\n"
                                     "inline int enum_unnamed_local() {\n    struct holder {\n"
                                     "        enum : unsigned char { a, b } k;\n    };\n    static holder h{};\n"
                                     "    return int(h.k);\n}\n}\n"),
    # A named enumeration of a local class whose enumerators' values a mode changes, not its record's layout, in a
    # function and in a lambda: clang 22 prints the type through the function, `qb::enum_local_sign()::holder::sign_e`,
    # `qb::(lambda)::operator()()::holder_l::sign_l`, where Apple clang 21 prints `holder::sign_e`, `holder_l::sign_l`
    # -- a type, not a function's, which no probe names.
    "planted/enum_local_sign.h": ("#include <type_traits>\nnamespace qb {\nstruct anchor {\n    int a;\n};\n"
                                  "inline int enum_local_sign() {\n    struct holder {\n        enum sign_e {\n"
                                  "#ifdef NDEBUG\n            lo = -1\n#else\n            lo = 1\n#endif\n"
                                  "        } k;\n    };\n    static holder h{};\n    return int(h.k);\n}\n"
                                  "inline auto enum_local_sign_lambda = [] {\n    struct holder_l {\n"
                                  "        enum sign_l {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                  "            lo = 1\n#endif\n        } k;\n    };\n    static holder_l h{};\n"
                                  "    return int(h.k);\n};\n}\n"),
    # An enumeration of an anonymous namespace, whose type clang prints with that scope: `qb::(anonymous namespace)::e`.
    "planted/enum_anon_ns.h": ("namespace qb {\nnamespace {\nenum anon_e {\n#ifdef NDEBUG\n    lo = -1\n#else\n"
                               "    lo = 1\n#endif\n};\n}\nstruct holder_anon {\n    anon_e k;\n};\n}\n"),
    # A builtin type no probe may spell: clang prints decltype(nullptr) `nullptr_t`, which names nothing at namespace
    # scope under libstdc++ (std::nullptr_t alone; libc++'s <cstddef> declares ::nullptr_t), and the holder's name
    # holds it too.
    "planted/builtin_np.h": ("namespace qb {\ntemplate <class T>\nstruct holder_np {\n    T p;\n    int a;\n};\n"
                             "inline holder_np<decltype(nullptr)> np_instance{};\n}\n"),
    # An unnamed enumeration of the global namespace a typedef names `half` -- a builtin's name in OpenCL, none in C++:
    # probed by its spelling like any type.
    "planted/typedef_half.h": ("typedef enum {\n#ifdef NDEBUG\n    half_lo = -1\n#else\n    half_lo = 1\n#endif\n"
                               "} half;\nnamespace qb {\nstruct holder_half {\n    half h;\n};\n}\n"),
    # A local class named as a structure of the global namespace, with a member of the same name: its own enumeration,
    # whose values a mode changes, is no probe's -- decltype(d_busy::k) names the global structure's int.
    "planted/collide_local.h": ("#include <type_traits>\nstruct d_busy {\n    int k;\n};\nnamespace qb {\n"
                                "struct anchor_collide {\n    int a;\n};\ninline int busy_state() {\n"
                                "    struct d_busy {\n        enum sign_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                "            lo = 1\n#endif\n        } k;\n    };\n    static d_busy b{};\n"
                                "    return int(b.k);\n}\n}\n"),
    # The four prices of the safe side and their ways out (a specialization that only the modes without NDEBUG
    # instantiate): an assert, a nested record, a closure a member initializer declares, a function body.
    "planted/price_assert.h": ("#include <cassert>\nnamespace qb {\ntemplate <class T>\nstruct checked {\n    T v;\n};\n"
                               "static_assert(sizeof(checked<long>) != 0, \"the way out\");\ninline int f(int x) {\n"
                               "    assert(sizeof(checked<long>) == sizeof(long));\n    return x;\n}\n}\n"),
    "planted/price_nested.h": _PRICE_NESTED % ("static_assert(sizeof(task_like<short>) != 0, \"the way out\");\n"
                                               "static_assert(sizeof(task_like<short>::promise_type) != 0, \"the way "
                                               "out\");\n"),
    "planted/price_nested_one.h": _PRICE_NESTED % "static_assert(sizeof(task_like<short>) != 0, \"one record\");\n",
    "planted/price_closure.h": _PRICE_CLOSURE % "static_assert(sizeof(keyed<long>{}) != 0, \"the way out\");",
    "planted/price_closure_type.h": _PRICE_CLOSURE % "static_assert(sizeof(keyed<long>) != 0, \"the class alone\");",
    "planted/price_body.h": ("#include <cstddef>\n#include <cstdint>\nnamespace qb {\ntemplate <class T>\n"
                             "struct width {\n    T probe;\n};\nstatic_assert(sizeof(width<std::uint32_t>) != 0 && "
                             "sizeof(width<std::uint64_t>) != 0, \"the way out\");\nstruct anchor_width {\n    int a;\n};\n"
                             "inline std::size_t record_width() {\n#ifdef NDEBUG\n    return sizeof(width<std::uint32_t>);\n"
                             "#else\n    return sizeof(width<std::uint64_t>);\n#endif\n}\n}\n"),
    # qb's own class templates keyed by types a function declares: their enumerations are declared out of them (Huly
    # QB-1284), so a probe names each; nothing changes with a macro. Needs qb's headers (the flags file).
    "planted/qb_keyed_local.h": ("#include <qb/io/async/coroutine/shared_task.h>\n#include <qb/core/Actor.h>\n"
                                 "#include <qb/io/async/quic/io_handler.h>\n"
                                 "namespace qb::planted_keyed {\nstruct anchor {\n    int a;\n};\n"
                                 "inline qb::io::async::task<int> local_shared() {\n    struct reply {\n"
                                 "        int v;\n    };\n"
                                 "    auto inner = []() -> qb::io::async::task<reply> { co_return reply{1}; };\n"
                                 "    auto s     = qb::io::async::make_shared_task(inner());\n"
                                 "    reply r    = co_await s;\n    co_return r.v;\n}\n"
                                 "inline std::size_t local_ask() {\n"
                                 "    struct local_reply : qb::Event {\n        int v;\n    };\n"
                                 "    return sizeof(qb::detail::ask_awaiter<local_reply>);\n}\n"
                                 "inline bool local_quic_handler() {\n    struct session_local {};\n"
                                 "    struct handler_local\n"
                                 "        : qb::io::async::quic::io_handler<handler_local, session_local> {};\n"
                                 "    handler_local h;\n    return h.__is_ended_stream__(0, 0);\n}\n}\n"),
    "planted/standin.h": ("#include <cstdint>\n#include <type_traits>\nnamespace qb {\nstruct anchor_standin {\n"
                          "    int a;\n};\ntemplate <class T, class = void>\nstruct rep_of {\n"
                          "    using type = std::uint8_t;\n};\ntemplate <class T>\n"
                          "struct rep_of<T, std::void_t<typename T::rep>> {\n    using type = typename T::rep;\n};\n"
                          "template <class T>\nstruct slot {\n    enum kind : typename rep_of<T>::type { lo, hi };\n"
                          "    kind k;\n    std::uint32_t next;\n};\ninline int use_slot() {\n    struct key2 {\n"
                          "#ifdef NDEBUG\n        using rep = std::uint8_t;\n#else\n"
                          "        using rep = std::uint16_t;\n#endif\n    };\n    static slot<key2> s{};\n"
                          "    return int(s.next);\n}\n}\n"),
    "planted/collide_class.h": ("class d_busy {\npublic:\n    int k;\n};\nnamespace qb {\nstruct anchor_cc {\n"
                                "    int a;\n};\ninline int busy_class() {\n    struct d_busy {\n"
                                "        enum sign_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                "            lo = 1\n#endif\n        } k;\n    };\n    static d_busy b{};\n"
                                "    return int(b.k);\n}\n}\n"),
    "planted/collide_alias.h": ("struct d_other {\n    int k;\n};\nusing d_busy = d_other;\nnamespace qb {\n"
                                "struct anchor_ca {\n    int a;\n};\ninline int busy_alias() {\n    struct d_busy {\n"
                                "        enum sign_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n"
                                "            lo = 1\n#endif\n        } k;\n    };\n    static d_busy b{};\n"
                                "    return int(b.k);\n}\n}\n"),
    "planted/collide_struct_enum.h": ("struct d_busy {\n    enum sign_e { g0, g1 } k;\n};\nnamespace qb {\n"
                                      "struct anchor_cs {\n    int a;\n};\ninline int busy_struct_enum() {\n"
                                      "    struct d_busy {\n        enum sign_e {\n#ifdef NDEBUG\n"
                                      "            lo = -1\n#else\n            lo = 1\n#endif\n        } k;\n    };\n"
                                      "    static d_busy b{};\n    return int(b.k);\n}\n}\n"),
    "planted/collide_class_enum.h": ("class d_busy {\npublic:\n    enum sign_e { g0, g1 } k;\n};\nnamespace qb {\n"
                                     "struct anchor_ce {\n    int a;\n};\ninline int busy_class_enum() {\n"
                                     "    struct d_busy {\n        enum sign_e {\n#ifdef NDEBUG\n"
                                     "            lo = -1\n#else\n            lo = 1\n#endif\n        } k;\n    };\n"
                                     "    static d_busy b{};\n    return int(b.k);\n}\n}\n"),
    # A member the optimizer's level selects (its OPT-min.h), and one -Os selects.
    # CMake's Release, RelWithDebInfo and MinSizeRel define NDEBUG and __OPTIMIZE__ both, Debug neither: a member under
    # the two, and one whose width a constant derived from the two selects.
    "planted/release_conj.h": ("#include <cstdint>\n#include <type_traits>\nnamespace qb {\n"
                               "#if defined(NDEBUG) && defined(__OPTIMIZE__)\ninline constexpr bool released = true;\n"
                               "#else\ninline constexpr bool released = false;\n#endif\nstruct planted_release {\n"
                               "    int v;\n#if defined(NDEBUG) && defined(__OPTIMIZE__)\n    int fast;\n#endif\n};\n"
                               "struct planted_release_const {\n"
                               "    std::conditional_t<released, std::uint32_t, std::uint64_t> width;\n};\n}\n"),
    "planted/optimize.h": ("namespace qb {\nstruct planted_optimize {\n    int v;\n#ifndef __OPTIMIZE__\n"
                           "    int debug_x = 0;\n#endif\n};\nstruct planted_optimize_size {\n    int v;\n"
                           "#ifdef __OPTIMIZE_SIZE__\n    int small_x = 0;\n#endif\n};\n}\n"),
    # A typedef-named enumeration prints without `enum`: read through an anonymous namespace and, on clang 22, through
    # a lambda's call operator, the scopes a type printed `enum ...` no longer needs read.
    "planted/typedef_scopes.h": ("namespace qb {\nnamespace {\ntypedef enum {\n#ifdef NDEBUG\n    ta_lo = -1\n#else\n"
                                 "    ta_lo = 1\n#endif\n} anon_kind_t;\n}\n"
                                 "struct holder_anon_t {\n    anon_kind_t k;\n};\n"
                                 "inline int typedef_in_lambda() {\n    auto f = [] {\n        struct holder_l {\n"
                                 "            typedef enum {\n#ifdef NDEBUG\n                tl_lo = -1\n#else\n"
                                 "                tl_lo = 1\n#endif\n            } lam_kind_t;\n"
                                 "            lam_kind_t k;\n"
                                 "        };\n        static holder_l h{};\n        return int(h.k);\n    };\n"
                                 "    return f();\n}\n"
                                 "struct holder_unnamed {\n    struct {\n        typedef enum {\n#ifdef NDEBUG\n"
                                 "            tu_lo = -1\n#else\n            tu_lo = 1\n#endif\n        } inner_t;\n"
                                 "        inner_t k;\n    } s;\n};\n"
                                 "inline int unnamed_in_function() {\n    struct local_u {\n        struct {\n"
                                 "            typedef enum {\n#ifdef NDEBUG\n                tf_lo = -1\n#else\n"
                                 "                tf_lo = 1\n#endif\n            } inner_f;\n            inner_f k;\n"
                                 "        } s;\n    };\n    static local_u h{};\n    return int(h.s.k);\n}\n}\n"),
    "planted/op_local.h": ("namespace qb {\nstruct ord {\n    int v;\n    int operator[](int i) const {\n"
                           "        struct holder_i {\n            enum pick_i {\n#ifdef NDEBUG\n"
                           "                lo = -1\n#else\n                lo = 1\n#endif\n            } k;\n"
                           "        };\n        static holder_i h{};\n        return v + i + int(h.k);\n    }\n};\n"
                           "inline bool operator==(const ord &a, const ord &b) {\n    struct holder_e {\n"
                           "        enum pick_e {\n#ifdef NDEBUG\n            lo = -1\n#else\n            lo = 1\n"
                           "#endif\n        } k;\n        typedef enum {\n#ifdef NDEBUG\n            t_lo = -1\n"
                           "#else\n            t_lo = 1\n#endif\n        } pick_t;\n        pick_t t;\n"
                           "    };\n    static holder_e h{};\n"
                           "    return a.v == b.v + int(h.k);\n}\n"
                           "inline bool operator<(const ord &a, const ord &b) {\n    struct holder_l {\n"
                           "        enum pick_l {\n#ifdef NDEBUG\n            lo = -1\n#else\n            lo = 1\n"
                           "#endif\n        } k;\n    };\n    static holder_l h{};\n"
                           "    return a.v < b.v + int(h.k);\n}\n}\n"),
    "planted/typedef_char8.h": ("typedef enum {\n#ifdef NDEBUG\n    c8_lo = -1\n#else\n    c8_lo = 1\n#endif\n"
                                "} char8_t;\nnamespace qb {\nstruct holder_c8 {\n    char8_t h;\n};\n}\n"),
    # The census: a body of each kind, a comparison in a default argument and an inline namespace among them (a reader
    # of the text lost the first and named the second wrongly), and one that holds nothing.
    "planted/b1/t.h": ("#pragma once\nnamespace qb::b1 {\nstruct anchor {\n    int a;\n};\n"
                       "template <class T, bool small = (sizeof(T) <= 4)>\nstruct prim {\n    T v;\n"
                       "    struct inner {\n        T w;\n    };\n    template <class U>\n    struct mt {\n        U u;\n"
                       "    };\n};\ntemplate <class T>\nstruct prim<T, true> {\n    T s;\n};\n"
                       "template <class T>\nstruct trait {\n    using type = T;\n    static constexpr bool value = true;\n};\n"
                       "inline namespace v2 {\ntemplate <class T>\nstruct versioned {\n    T v;\n};\n}\n"
                       "template <class T>\nstruct tagged : anchor {};\ntemplate <class T>\nstruct dynamic_only {\n"
                       "    virtual ~dynamic_only() = default;\n};\ntemplate <class T>\nstruct alignas(16) aligned_only {};\n}\n"),
    "planted/b1_inst.h": ("#include <cstddef>\n#include <planted/b1/t.h>\nnamespace qb_planted_b1 {\n"
                          "inline constexpr std::size_t laid[] = {sizeof(qb::b1::prim<long>), sizeof(qb::b1::prim<char>),\n"
                          "    sizeof(qb::b1::prim<long>::mt<int>), sizeof(qb::b1::versioned<int>), sizeof(qb::b1::tagged<int>),\n"
                          "    sizeof(qb::b1::dynamic_only<int>), sizeof(qb::b1::aligned_only<int>)};\n}\n"
                          "template struct qb::b1::prim<long>::inner;\n"),
    # A body whose storage a mode alone declares: it needs a layout, and laid out, it differs.
    "planted/b2/t.h": ("#pragma once\nnamespace qb::b2 {\nstruct anchor {\n    int a;\n};\ntemplate <class T>\n"
                       "struct debug_only {\n#ifndef NDEBUG\n    T checked;\n#endif\n};\n}\n"),
    "planted/b2_inst.h": ("#include <cstddef>\n#include <planted/b2/t.h>\nnamespace qb_planted_b2 {\n"
                          "inline constexpr std::size_t laid = sizeof(qb::b2::debug_only<int>);\n}\n"),
    # A specialization keyed by a stub of the instantiation header, with a virtual function, instantiated whole or not.
    # A body laid out in some modes only: named for the others.
    "planted/b4/t.h": ("#pragma once\nnamespace qb::b4 {\nstruct anchor {\n    int a;\n};\ntemplate <class T>\n"
                       "struct some {\n    T v;\n};\n}\n"),
    "planted/b4_inst.h": ("#include <cstddef>\n#include <planted/b4/t.h>\nnamespace qb_planted_b4 {\n#ifndef NDEBUG\n"
                          "inline constexpr std::size_t laid = sizeof(qb::b4::some<int>);\n#endif\n}\n"),
    "planted/b3/t.h": ("#pragma once\nnamespace qb::b3 {\nstruct anchor {\n    int a;\n};\ntemplate <class T>\n"
                       "struct dyn {\n    virtual ~dyn() = default;\n    T v{};\n};\n}\n"),
    "planted/b3_inst.h": ("#include <cstddef>\n#include <planted/b3/t.h>\nnamespace qb_planted_b3 {\nstruct stub {};\n"
                          "inline constexpr std::size_t laid = sizeof(qb::b3::dyn<stub>);\n}\n"),
    "planted/b3_inst_whole.h": ("#include <cstddef>\n#include <planted/b3/t.h>\nnamespace qb_planted_b3 {\n"
                                "struct stub {};\ninline constexpr std::size_t laid = sizeof(qb::b3::dyn<stub>);\n}\n"
                                "template struct qb::b3::dyn<qb_planted_b3::stub>;\n"),
    # a body in an anonymous namespace: clang 23 prints the namespace's linkage where a name would be
    "planted/b5/t.h": ("#pragma once\nnamespace qb::b5 {\nnamespace {\ntemplate <typename T>\nstruct hidden {\n"
                       "    T t;\n};\n}\n}\n"),
    # the stub's namespace named from outside it: clang 23 prints it `referenced`
    "planted/b3_inst_named.h": ("#include <cstddef>\n#include <planted/b3/t.h>\nnamespace qb_planted_b3 {\n"
                                "struct stub {};\n}\ninline constexpr std::size_t qb_planted_b3_laid = "
                                "sizeof(qb::b3::dyn<qb_planted_b3::stub>);\n"),
    "planted/b3_inst_broken.h": ('#include "b3_inst.h"\nnamespace qb_planted_b3 {\ninline int broken = no_such_name;\n}\n'),
    "planted/m1b/handler.h": ("#pragma once\n#include <type_traits>\nnamespace qb::m1b {\n"
                              "struct anchor {\n    int a;\n};\n"
                              "#ifdef NDEBUG\ninline constexpr bool checked = false;\n#else\n"
                              "inline constexpr bool checked = true;\n#endif\ntemplate <class D>\nstruct handler {\n"
                              "    std::conditional_t<checked, unsigned long long, unsigned> marks = 0;\n};\n}\n"),
    "planted/m1b_inst.h": ("#include <cstddef>\n#include <planted/m1b/handler.h>\nnamespace qb_abi_reach_planted {\n"
                           "struct derived_stub {};\n"
                           "inline constexpr std::size_t laid = sizeof(qb::m1b::handler<derived_stub>);\n}\n"),
    "planted/arch.h": ("namespace qb {\nstruct arch_split {\n    int a;\n#if defined(__x86_64__) && !defined(NDEBUG)\n"
                       "    int x86_debug_only;\n#endif\n};\n}\n"),
    # One header, entered first through another spelling of its path in the modes without NDEBUG.
    "planted/path/a.h": ("#pragma once\nnamespace qb {\nstruct path_anchor {\n    int a;\n};\ninline int path_state(int x) {\n"
                         "    static auto fn = [a = x\n#ifndef NDEBUG\n                      , b = x\n#endif\n"
                         "    ]() { return a; };\n    return fn();\n}\n}\n"),
    "planted/path/sub/keep.h": "// a directory the other spelling walks through\n",
    "planted/path_main.h": '#ifndef NDEBUG\n#include "path/sub/../a.h"\n#endif\n#include "path/a.h"\n',
}


def _width_tree(ns: str, body: str) -> str:
    """A planted header of the census's cases: in `qb::<ns>`, a width a constant derived from `NDEBUG` selects (`W`),
    an anchor record, then `body`."""
    return ("#pragma once\n#include <cstddef>\n#include <cstdint>\n#include <type_traits>\nnamespace qb::%s {\n"
            "#ifdef NDEBUG\ninline constexpr bool dbg = false;\n#else\ninline constexpr bool dbg = true;\n#endif\n"
            "using W = std::conditional_t<dbg, std::uint64_t, std::uint32_t>;\nstruct anchor {\n    int a;\n};\n%s}\n"
            % (ns, body))


# A place is not an identity -- a name a macro pastes has no place of the tree's, one macro writes
# two bodies at one place, a member class or a member template is defined out of its class template, a class template
# or a namespace is named like a word of the dump. Each a body holding a width W selects, no record made from it.
SELF_TEST_HEADERS.update({
    "planted/g_paste/t.h": _width_tree("g_paste", "#define QB_G_PASTE(name) template <class T> struct holder_##name "
                                                  "{ W w; T t; }\nQB_G_PASTE(on);\n"),
    "planted/g_twice/t.h": _width_tree("g_twice", "#define QB_G_HELPER template <class T> struct helper { W w; T t; }\n"
                                                  "namespace one {\nQB_G_HELPER;\n"
                                                  "inline constexpr std::size_t laid = sizeof(helper<int>);\n}\n"
                                                  "namespace two {\nQB_G_HELPER;\n}\n"),
    "planted/g_ool/t.h": _width_tree("g_ool", "template <class T>\nstruct outer {\n    struct inner;\n    T t;\n};\n"
                                              "template <class T>\nstruct outer<T>::inner {\n    W w;\n};\n"
                                              "inline constexpr std::size_t laid = sizeof(outer<int>);\n"),
    # the class template declared before it is defined: its member class, defined out of it, names that FIRST
    # declaration for its parent -- a member class of that one and a closure of its function are under it too
    "planted/g_oolfwd/t.h": _width_tree("g_oolfwd", "template <class T>\nstruct outer;\ntemplate <class T>\n"
                                                    "struct outer {\n    struct inner;\n    T t;\n};\n"
                                                    "template <class T>\nstruct outer<T>::inner {\n"
                                                    "    struct deep {\n        W w;\n    };\n    W w;\n"
                                                    "    static std::size_t f(outer &o) {\n"
                                                    "        auto g = [&o] { return sizeof(o); };\n"
                                                    "        return g();\n    }\n};\n"
                                                    "inline constexpr std::size_t laid = sizeof(outer<int>);\n"),
    "planted/g_oolfwd_inst.h": ("#include <planted/g_oolfwd/t.h>\n"
                                "template struct qb::g_oolfwd::outer<int>::inner;\n"),
    "planted/g_oolmt/t.h": _width_tree("g_oolmt", "template <class T>\nstruct outer {\n    template <class U>\n"
                                                  "    struct mt;\n    T t;\n};\ntemplate <class T>\n"
                                                  "template <class U>\nstruct outer<T>::mt {\n    W w;\n    U u;\n};\n"
                                                  "inline constexpr std::size_t laid = sizeof(outer<int>);\n"),
    "planted/g_local/t.h": _width_tree("g_local", "template <class T>\nstruct with_local {\n    T t;\n"
                                                  "    std::size_t f() {\n        struct loc {\n            W w;\n"
                                                  "        };\n        static loc l{};\n        return sizeof(l);\n"
                                                  "    }\n};\n"
                                                  "inline constexpr std::size_t laid = sizeof(with_local<int>);\n"),
    "planted/g_local_inst.h": ("#include <cstddef>\n#include <planted/g_local/t.h>\nnamespace qb_planted_g_local {\n"
                               "inline std::size_t call(qb::g_local::with_local<int> &w) { return w.f(); }\n}\n"),
    # the list of bodies no record can be made from: an entry excuses its body; a stale one, one that names no body, a
    # malformed line fail the run
    "planted/g_local_list.txt": ("# planted\nplanted/g_local/t.h:19 qb::g_local::with_local::f()::loc "
                                 "@D:planted/g_local/t.h:18-19@ -- planted: its function is never called\n"),
    "planted/g_bad_list.txt": "planted/g_local/t.h:3 qb::g_local::nothing 000000000000 -- planted: no such body\n",
    "planted/g_malformed_list.txt": "planted/g_local/t.h:19 qb::g_local::with_local::f()::loc -- planted: no digest\n",
    # held by its header and its qualified name: a line another edit moved is information, corrected in a note
    "planted/g_local_moved_list.txt": ("planted/g_local/t.h:7 qb::g_local::with_local::f()::loc "
                                       "@D:planted/g_local/t.h:18-19@ -- planted: its function is never called, its line "
                                       "moved\n"),
    # a listed body laid out in some modes only: the list's reason is not true there
    "planted/h_part/t.h": _width_tree("h_part", "template <class T>\nstruct holder {\n    W w;\n    T t;\n};\n"
                                                "#ifdef NDEBUG\ninline constexpr std::size_t laid = sizeof(holder<int>);\n"
                                                "#endif\ntemplate <class T>\nstruct twin {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/h_records/t.h": _width_tree("h_records", "inline namespace v1 {\nstruct in_inline {\n    int a;\n};\n"
                                                      "} // namespace v1\nstruct with_unnamed {\n    struct {\n"
                                                      "        int b;\n    } member;\n};\ntemplate <class T>\n"
                                                      "struct twin {\n    T t;\n};\ninline constexpr std::size_t "
                                                      "used = sizeof(twin<int>);\n"),
    # an entry names one body: two overloads of a function, a member function of a class template and of its partial
    # specialization, each with a local class of one qualified name, the width in the second
    "planted/h_nlo/t.h": _width_tree("h_nlo", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                              "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                              "template <class T>\nstd::size_t f(T) {\n    struct loc {\n        T t;\n"
                                              "    };\n    return sizeof(loc);\n}\ntemplate <class T>\n"
                                              "std::size_t f(T, int) {\n    struct loc {\n        W w;\n        T t;\n"
                                              "    };\n    return sizeof(loc);\n}\n"),
    "planted/h_nlo_list.txt": ("planted/h_nlo/t.h:22 qb::h_nlo::f()::loc @D:planted/h_nlo/t.h:21-22@ -- planted: the "
                               "first overload is never called\n"),
    "planted/h_nlo_noline_list.txt": "planted/h_nlo/t.h:3 qb::h_nlo::f()::loc 000000000000 -- planted: which of the two?\n",
    # the body an entry was written for replaced by another of its header and name: the entry is not the new one's
    "planted/h_nlob/t.h": _width_tree("h_nlo", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                               "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                               "template <class T>\nstd::size_t f(T, int) {\n    struct loc {\n"
                                               "        W w;\n        T t;\n    };\n    return sizeof(loc);\n}\n"),
    "planted/h_nlob_list.txt": ("planted/h_nlob/t.h:22 qb::h_nlo::f()::loc @D:planted/h_nlo/t.h:21-22@ -- planted: the "
                                "first overload is never called\n"),
    "planted/h_nlo3/t.h": _width_tree("h_nlo3", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                "template <class T>\nstruct outer {\n    T t;\n"
                                                "    static std::size_t f() {\n        struct loc {\n            T t;\n"
                                                "        };\n        return sizeof(loc);\n    }\n};\ntemplate <class T>\n"
                                                "struct outer<T *> {\n    T *p;\n    static std::size_t f() {\n"
                                                "        struct loc {\n            W w;\n            T t;\n        };\n"
                                                "        return sizeof(loc);\n    }\n};\n"
                                                "inline constexpr std::size_t outer_used = sizeof(outer<int>) + "
                                                "sizeof(outer<int *>);\n"),
    # an entry's reason stands on the condition around its local class: the condition changed so that a record can be
    # made, the entry written for the body as it was no longer holds (its digest begins at its function's first line)
    "planted/h_nloctx/t.h": _width_tree("h_nloctx", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                    "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                    "template <class T>\nstd::size_t f(T) {\n"
                                                    "    if constexpr (sizeof(T) > 1) {\n        struct loc {\n"
                                                    "            W w;\n            T t;\n        };\n"
                                                    "        return sizeof(loc);\n    }\n    return 0;\n}\n"),
    "planted/h_nloctx_was/t.h": _width_tree("h_nloctx", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                        "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                        "template <class T>\nstd::size_t f(T) {\n"
                                                        "    if constexpr (false) {\n        struct loc {\n"
                                                        "            W w;\n            T t;\n        };\n"
                                                        "        return sizeof(loc);\n    }\n    return 0;\n}\n"),
    "planted/h_nloctx_list.txt": ("planted/h_nloctx/t.h:23 qb::h_nloctx::f()::loc @D:planted/h_nloctx_was/t.h:21-23@ -- "
                                  "planted: the `if constexpr (false)` branch that declares it is discarded\n"),
    "planted/h_nloctx_was_list.txt": ("planted/h_nloctx_was/t.h:23 qb::h_nloctx::f()::loc "
                                      "@D:planted/h_nloctx_was/t.h:21-23@ -- planted: the `if constexpr (false)` branch "
                                      "that declares it is discarded\n"),
    "planted/h_nlo3_list.txt": ("planted/h_nlo3/t.h:24 qb::h_nlo3::outer::f()::loc @D:planted/h_nlo3/t.h:23-24@ -- "
                                "planted: the primary's function is never called\n"),
    # a type printed on several lines (a lambda's body in a `noexcept`-specifier) before a data member: the members
    # after it are the class's, read as such (C++20: a lambda in an unevaluated operand)
    "planted/h_noex/t.h": _width_tree("h_noex", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                "template <class T>\nstruct holder {\n"
                                                "    void f() noexcept(noexcept([] {\n        struct in_noex {\n"
                                                "            int a;\n        };\n        return sizeof(in_noex);\n"
                                                "    }()));\n    W w;\n    T t;\n};\n"),
    "planted/h_noexl/t.h": _width_tree("h_noexl", "template <class T>\nstruct holder {\n"
                                                  "    using deleter = decltype([](T *p) {\n        delete p;\n    });\n"
                                                  "    void f() noexcept(noexcept([] {\n        int s = 0;\n"
                                                  "        return s;\n    }()));\n    int w;\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(holder<int>);\n"),
    "planted/h_glok/t.h": _width_tree("h_glok", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ntemplate <class T>\nstd::size_t f(T v) {\n    auto g = [v](auto x) {\n        struct in_generic {\n            int w;\n            T t;\n        };\n        return sizeof(in_generic) + sizeof(x) + sizeof(v);\n    };\n    return g(0);\n}\ninline std::size_t called = f(1);\n"),
    "planted/h_glin/t.h": _width_tree("h_glin", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ntemplate <class T>\nstd::size_t f(T v) {\n    auto g = [v](auto x) {\n        struct in_generic {\n            W w;\n            T t;\n        };\n        return sizeof(in_generic) + sizeof(x);\n    };\n    (void)g;\n    return sizeof(v);\n}\ninline std::size_t called = f(1);\n"),
    "planted/h_nsdmis/t.h": _width_tree("h_nsdmis", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ntemplate <class T>\nstruct holder {\n    T t;\n    std::size_t n = [] {\n        struct in_nsdmi {\n            int w;\n            T t;\n        };\n        return sizeof(in_nsdmi);\n    }();\n};\ninline std::size_t laid = holder<int>{}.n;\n"),
    "planted/h_macl/t.h": _width_tree("h_macl", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n#define QB_H_MACL_DEFER(name) auto name = [] { return 0; }\ninline int use() {\n    QB_H_MACL_DEFER(d);\n    return d();\n}\n"),
    "planted/h_maclw/t.h": _width_tree("h_maclw", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n#define QB_H_MACLW_DEFER(name, v) auto name = [v] { return sizeof(v); }\ninline std::size_t use() {\n    W w{};\n    QB_H_MACLW_DEFER(d, w);\n    return d();\n}\n"),
    "planted/h_macu/t.h": _width_tree("h_macu", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n#define QB_H_MACU_PAIR struct { int a; int b; }\nstruct holder {\n    QB_H_MACU_PAIR p;\n    int c;\n};\n"),
    "planted/h_macuw/t.h": _width_tree("h_macuw", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n#define QB_H_MACUW_PAIR struct { W a; int b; }\nstruct holder {\n    QB_H_MACUW_PAIR p;\n    int c;\n};\n"),
    "planted/h_nestloc/t.h": _width_tree("h_nestloc", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline std::size_t plain() {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n        int b;\n    };\n    return sizeof(local_outer);\n}\n"),
    "planted/h_nestlocw/t.h": _width_tree("h_nestlocw", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline std::size_t plain() {\n    struct local_outer {\n        struct nested_in {\n            W a;\n        };\n        nested_in n;\n        int b;\n    };\n    return sizeof(local_outer);\n}\n"),
    "planted/h_defargp/t.h": _width_tree("h_defargp", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline int with_default(int n = [] { return 1; }()) {\n    return n;\n}\n"),
    "planted/h_defargpw/t.h": _width_tree("h_defargpw", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline int with_default(int n = [] {\n    struct in_default {\n        W w;\n    };\n    return int(sizeof(in_default));\n}()) {\n    return n;\n}\ninline int called = with_default();\n"),
    "planted/h_sysname/t.h": _width_tree("h_sysname", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline int mine() {\n    struct scratch {\n        long b;\n    };\n    return int(sizeof(scratch));\n}\n").replace("#include <type_traits>\n", "#include <type_traits>\n#include <planted/h_sysname/vend/v.h>\n"),
    "planted/h_sysnamew/t.h": _width_tree("h_sysnamew", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline int mine() {\n    struct scratch {\n        W b;\n    };\n    return int(sizeof(scratch));\n}\n").replace("#include <type_traits>\n", "#include <type_traits>\n#include <planted/h_sysnamew/vend/v.h>\n"),
    "planted/h_dguide/t.h": _width_tree("h_dguide", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ntemplate <class T>\nstruct holder {\n    holder(T) {}\n    T t;\n};\ntemplate <class T>\nholder(T, int n = [] {\n    struct in_guide {\n        W w;\n        T t;\n    };\n    return int(sizeof(in_guide));\n}()) -> holder<T>;\ninline constexpr std::size_t laid = sizeof(holder<int>);\n"),
    "planted/h_anon/t.h": _width_tree("h_anon", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ntemplate <class T>\nstruct holder {\n    union {\n        W w;\n        T t;\n    };\n};\n"),
    "planted/h_co,ma/t.h": _width_tree("h_co_ma", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/h_plains/t.h": _width_tree("h_plains", "template <class T>\nstd::size_t made() {\n    struct named {\n        T t;\n    };\n    return sizeof(named);\n}\ninline std::size_t plain() {\n    struct named {\n        int w;\n    };\n    return sizeof(named);\n}\ninline std::size_t called = made<int>() + plain();\n"),
    "planted/h_sysname/vend/v.h": ("#pragma once\ninline int vendored_scratch() {\n    struct scratch {\n"
                                   "        int a;\n    };\n    return int(sizeof(scratch));\n}\n"),
    "planted/h_sysnamew/vend/v.h": ("#pragma once\ninline int vendored_scratch() {\n    struct scratch {\n"
                                    "        int a;\n    };\n    return int(sizeof(scratch));\n}\n"),
    "planted/h_part_list.txt": ("planted/h_part/t.h:16 qb::h_part::holder @D:planted/h_part/t.h:16@ -- planted: laid "
                                "out in some modes\n"),
    # the canary's names: a tree's record in the canary's other namespace, a class template whose name holds the
    # canary's global marker
    "planted/h_zz/t.h": _width_tree("h_zz", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                            "inline constexpr std::size_t used = sizeof(twin<int>);\n")
                        + "namespace zz_canary_elsewhere {\nstruct leak {\n    qb::h_zz::W w;\n};\n}\n",
    "planted/h_glob/t.h": _width_tree("h_glob", "template <class T>\nstruct not_abi_layout_canary_global {\n    W w;\n"
                                                "    T t;\n};\ninline constexpr std::size_t used = "
                                                "sizeof(not_abi_layout_canary_global<int>);\n"),
    # the floors, keyed by what the compiler says (-std and -D/-U of the case pick the row)
    "planted/floors.txt": ("# planted\n"
                           "row c++20 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=qb records 2 bodies 8\n"
                           "row c++23 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=std records 3 bodies 7\n"
                           "row c++20 ssl=ON compression=OFF logging=OFF jthread=fallback expected=qb records 999 bodies 8\n"
                           "row c++20 ssl=OFF compression=OFF logging=ON jthread=fallback expected=qb records 4 bodies 6\n"
                           "row c++26 ssl=ON compression=ON logging=ON jthread=std expected=std records 5 bodies 5\n"),
    # a `<version>` that provides the two features where the host's library does not (it includes the host's first)
    "planted/h_version/version": ("#pragma once\n#include_next <version>\n#ifndef __cpp_lib_jthread\n"
                                  "#define __cpp_lib_jthread 201911L\n#endif\n#ifndef __cpp_lib_expected\n"
                                  "#define __cpp_lib_expected 202211L\n#endif\n"),
    "planted/floors_std.txt": ("row c++23 ssl=OFF compression=OFF logging=OFF jthread=std expected=std records 3 bodies 6\n"
                               "row c++23 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=std records 99 "
                               "bodies 99\n"
                               "row c++23 ssl=OFF compression=OFF logging=OFF jthread=std expected=qb records 99 bodies 99\n"),
    "planted/h_nolay/t.h": _width_tree("h_nolay", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                  "struct plain_rec {\n    int a;\n};\n"),
    "planted/h_nolayu/t.h": _width_tree("h_nolayu", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                    "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                    "struct holder {\n    struct {\n        int a;\n    } p;\n};\n"),
    # the class templates of the tree with a default template argument, a trait's too: one line each, with its use
    "planted/h_dflt/t.h": _width_tree("h_dflt", "template <class T, int N = 4>\nstruct ring {\n    T t[N];\n};\n"
                                                "template <class T, class U = void>\nstruct tag_only {\n"
                                                "    using type = T;\n};\n"
                                                "template <class T, int N = 2>\nstruct fwd;\n"
                                                "template <class T, int N>\nstruct fwd {\n    T t[N];\n};\n"
                                                "inline constexpr std::size_t used = sizeof(ring<int>) + "
                                                "sizeof(tag_only<int>) + sizeof(fwd<int>);\n"),
    "planted/h_dflt_list.txt": "# planted\nplanted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<int>\nplanted/h_dflt/t.h qb::h_dflt::tag_only qb::h_dflt::tag_only<int>\n"
                               "planted/h_dflt/t.h qb::h_dflt::fwd qb::h_dflt::fwd<int>\n",
    "planted/h_dflt_missing.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<int>\nplanted/h_dflt/t.h qb::h_dflt::tag_only qb::h_dflt::tag_only<int>\n",
    "planted/h_dflt_stale.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<int>\nplanted/h_dflt/t.h qb::h_dflt::tag_only qb::h_dflt::tag_only<int>\n"
                                "planted/h_dflt/t.h qb::h_dflt::fwd qb::h_dflt::fwd<int>\nplanted/h_dflt/t.h qb::h_dflt::gone qb::h_dflt::ring<int>\n",
    "planted/h_dflt_trait.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<int>\nplanted/h_dflt/t.h qb::h_dflt::fwd qb::h_dflt::fwd<int>\n",
    "planted/h_dflt_hidden.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<int>\nplanted/h_dflt/t.h qb::h_dflt::tag_only qb::h_dflt::tag_only<int>\n"
                                 "planted/h_other/t.h qb::h_dflt::fwd qb::h_dflt::fwd<int>\n",
    "planted/h_dflt_written.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<int,4>\nplanted/h_dflt/t.h qb::h_dflt::tag_only qb::h_dflt::tag_only<int>\n"
                                  "planted/h_dflt/t.h qb::h_dflt::fwd qb::h_dflt::fwd<int>\n",
    "planted/h_dflt_other.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::tag_only<int>\nplanted/h_dflt/t.h qb::h_dflt::tag_only qb::h_dflt::tag_only<int>\n"
                                "planted/h_dflt/t.h qb::h_dflt::fwd qb::h_dflt::fwd<int>\n",
    "planted/h_dflt_bad.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<no_such_type>\nplanted/h_dflt/t.h qb::h_dflt::tag_only qb::h_dflt::tag_only<int>\n"
                              "planted/h_dflt/t.h qb::h_dflt::fwd qb::h_dflt::fwd<int>\n",
    "planted/h_dflt_nouse.txt": "planted/h_dflt/t.h qb::h_dflt::ring\n",
    "planted/h_dflt_fact.txt": "planted/h_dflt/t.h qb::h_dflt::ring ssl=ON\n",
    "planted/h_dflt_twice.txt": "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<int>\n"
                                "planted/h_dflt/t.h qb::h_dflt::ring qb::h_dflt::ring<long>\n",
    # two member templates of one qualified name, each with a default: a line of the list cannot say which
    "planted/h_dflt2/t.h": _width_tree("h_dflt2", "template <class T>\nstruct outer {\n    template <class U, int N = 2>\n"
                                                  "    struct inner {\n        U u[N];\n    };\n};\n"
                                                  "template <class T>\nstruct outer<T *> {\n"
                                                  "    template <class U, int N = 3>\n    struct inner {\n"
                                                  "        U u[N];\n    };\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(outer<int>::inner<int>) + "
                                                  "sizeof(outer<int *>::inner<int>);\n"),
    "planted/h_dflt2_list.txt": "planted/h_dflt2/t.h qb::h_dflt2::outer::inner qb::h_dflt2::outer<int>::inner<int>\n",
    # two member templates of one qualified name, ONE with a default: one template of the set, never a second
    "planted/h_dflt3/t.h": _width_tree("h_dflt3", "template <class T>\nstruct outer {\n    template <class U, int N = 2>\n"
                                                  "    struct inner {\n        U u[N];\n    };\n};\n"
                                                  "template <class T>\nstruct outer<T *> {\n"
                                                  "    template <class U>\n    struct inner {\n        U u;\n    };\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(outer<int>::inner<int>) + "
                                                  "sizeof(outer<int *>::inner<int>);\n"),
    "planted/h_dflt3_list.txt": "planted/h_dflt3/t.h qb::h_dflt3::outer::inner qb::h_dflt3::outer<int>::inner<int>\n",
    # the premise: each default follows the mode -- of a type, of a value, depending on an earlier parameter, of a
    # member template, of an alias template -- each listed with its use; the bodies laid out with arguments written
    "planted/h_dprem/t.h": _width_tree("h_dprem", "template <class T, class U = W>\nstruct by_type {\n    T t;\n"
                                                  "    U u;\n};\n"
                                                  "template <class T, std::size_t N = (dbg ? 8 : 4)>\n"
                                                  "struct by_value {\n    T t[N];\n};\n"
                                                  "template <class T, class U = std::conditional_t<dbg, T *, T>>\n"
                                                  "struct by_dep {\n    U u;\n};\n"
                                                  "template <class T>\nstruct holder {\n"
                                                  "    template <class U, int N = (dbg ? 2 : 1)>\n    struct inner {\n"
                                                  "        U u[N];\n    };\n};\n"
                                                  "template <class T, std::size_t N = (dbg ? 6 : 3)>\n"
                                                  "using by_alias = by_value<T, N>;\n"
                                                  "template <class T, int N = 2>\nconstexpr int fn() {\n    return N;\n}\n"
                                                  "inline constexpr std::size_t used = sizeof(by_type<int, int>) + "
                                                  "sizeof(by_value<int, 1>) + sizeof(by_dep<int, int>) + "
                                                  "sizeof(holder<int>::inner<int, 1>) + std::size_t(fn<int>());\n"),
    "planted/h_dprem_list.txt": "planted/h_dprem/t.h qb::h_dprem::by_type qb::h_dprem::by_type<int>\nplanted/h_dprem/t.h qb::h_dprem::by_value qb::h_dprem::by_value<int>\n"
                                "planted/h_dprem/t.h qb::h_dprem::by_dep qb::h_dprem::by_dep<int>\nplanted/h_dprem/t.h qb::h_dprem::holder::inner qb::h_dprem::holder<int>::inner<int>\n"
                                "planted/h_dprem/t.h qb::h_dprem::by_alias qb::h_dprem::by_alias<int>\n",
    # alias templates with a default: one of a class template, one of a trait, one declared only where QB_HAS_SSL is
    # defined -- its line holds where the floors key says `ssl=ON`
    "planted/h_dfla/t.h": _width_tree("h_dfla", "template <class T, int N = 4>\nstruct ring {\n    T t[N];\n};\n"
                                                "template <class T, int N = 2>\nusing ring_of = ring<T, N>;\n"
                                                "template <class T, class U = void>\nusing trait_of = std::is_same<T, U>;\n"
                                                "#ifdef QB_HAS_SSL\ntemplate <class T, int N = 3>\n"
                                                "using secure_of = ring<T, N>;\n#endif\n"
                                                "inline constexpr std::size_t used = sizeof(ring<int>);\n"),
    "planted/h_dfla_list.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                               "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\nplanted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> ssl=ON\n",
    "planted/h_dfla_plain.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                                "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\nplanted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int>\n",
    "planted/h_dfla_nossl.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                                "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\n",
    "planted/h_dfla_missing.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\n"
                                  "planted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> ssl=ON\n",
    "planted/h_dfla_trait.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                                "planted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> ssl=ON\n",
    "planted/h_dfla_stale.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                                "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\nplanted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> ssl=ON\n"
                                "planted/h_dfla/t.h qb::h_dfla::gone_of qb::h_dfla::ring<int>\n",
    "planted/h_dfla_negative.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int> ssl=ON\n"
                                   "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\nplanted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> ssl=ON\n",
    "planted/h_dfla_absent.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                                 "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\nplanted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::ring<int> ssl=OFF\n",
    "planted/h_dfla_unknown.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                                  "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\nplanted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> tls=ON\n",
    "planted/h_dfla_twice.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                                "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\n"
                                "planted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> ssl=ON ssl=ON\n",
    "planted/h_dfla_both.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                               "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\n"
                               "planted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> ssl=ON ssl=OFF\n",
    "planted/h_dfla_std.txt": "planted/h_dfla/t.h qb::h_dfla::ring qb::h_dfla::ring<int>\nplanted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<int>\n"
                              "planted/h_dfla/t.h qb::h_dfla::trait_of qb::h_dfla::trait_of<int>\nplanted/h_dfla/t.h qb::h_dfla::secure_of qb::h_dfla::secure_of<int> c++20 ssl=ON\n",
    # two member alias templates of one qualified name, each with a default: a line of the list cannot say which
    "planted/h_dfla2/t.h": _width_tree("h_dfla2", "template <class T>\nstruct outer {\n    template <class U, int N = 2>\n"
                                                  "    using inner = U[N];\n    inner<T> a;\n};\n"
                                                  "template <class T>\nstruct outer<T *> {\n"
                                                  "    template <class U, int N = 3>\n    using inner = U[N];\n"
                                                  "    inner<T> a;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(outer<int>) + "
                                                  "sizeof(outer<int *>);\n"),
    "planted/h_dfla2_list.txt": "planted/h_dfla2/t.h qb::h_dfla2::outer::inner qb::h_dfla2::outer<int>::inner<int>\n",
    # a variable template with a default template argument: no list holds one
    "planted/h_dflv/t.h": _width_tree("h_dflv", "template <class T, int N = 2>\ninline constexpr int width_of = N;\n"
                                                "template <class T>\nstruct holder {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(holder<int>) + "
                                                "std::size_t(width_of<int>);\n"),
    # the grammar: a character literal in a lambda in a type (sound); a string with a newline in an attribute, read as
    # a double-quoted continuation (sound); the same with an escaped quote clang prints raw (refused, by its line)
    "planted/g_char/t.h": _width_tree("g_char", "using is_quote = decltype([](char c) { return c == '\\''; });\n"
                                                "struct plain_user {\n    is_quote q;\n    int after;\n};\n"
                                                "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(plain_user) + "
                                                "sizeof(twin<int>);\n"),
    "planted/g_dq/t.h": _width_tree("g_dq", "template <class T>\nstruct holder {\n"
                                            "    [[deprecated(\"the first line\\nthe second one\")]] void old_api();\n"
                                            "    T t;\n};\n"
                                            "inline constexpr std::size_t used = sizeof(holder<int>);\n"),
    # an attribute's string whose second line begins as the dump's own lines do: a block's head (`Dumping `), a node's
    # line (a flag in backticks) -- neither where the dump writes one; the class's members follow it
    "planted/g_dhead/t.h": _width_tree("g_dhead", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "template <class T>\nstruct holder {\n"
                                                  "    [[deprecated(\"the first line\\nDumping it is no longer "
                                                  "supported\")]] void old_api();\n    W w;\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/g_dnode/t.h": _width_tree("g_dnode", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "template <class T>\nstruct holder {\n"
                                                  "    [[deprecated(\"the first line\\n`-DQB_LEGACY_API` restores "
                                                  "it\")]] void old_api();\n    W w;\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"),
    # the same flag on a function of namespace qb itself: the line after the string sits where a sibling of a last
    # child, or a child under a `|` its parent did not print, would -- the tree's marks refuse it, at no depth jump
    "planted/g_dsib/t.h": (_width_tree("g_dsib", "") + "namespace qb {\n[[deprecated(\"the first line\\n"
                                                        "`-DQB_LEGACY_API` restores it\")]] void old_api_dsib();\n}\n"),
    # a flag in backticks two levels and more below the attribute (the depth arm), and two lines of a string read as
    # nodes before the line the tree refuses (the words name the attribute, on one line)
    "planted/g_ddeep/t.h": _width_tree("g_ddeep", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "template <class T>\nstruct holder {\n    W w;\n    T t;\n"
                                                  "    [[deprecated(\"the first line\\n            `-DQB_LEGACY_API` "
                                                  "restores it\")]] void old_api();\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/g_dbar/t.h": _width_tree("g_dbar", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                "template <class T>\nstruct holder {\n"
                                                "    [[deprecated(\"moved:\\n  |-qb::io::old_name\\n  `-qb::io::new_name\")]] "
                                                "void old_api();\n    W w;\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(twin<int>);\n"),
    # a one-line string with one escaped quote on the last declaration of a filtered block: the quotes leave it open,
    # the blank line and the next block's head follow -- a sound header
    "planted/g_dlast/t.h": _width_tree("g_dlast", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                  "[[deprecated(\"use the 3.5\\\" drive\")]] void old_drive();\n"),
    "planted/g_dqraw/t.h": _width_tree("g_dqraw", "template <class T>\nstruct holder {\n"
                                                  "    [[deprecated(\"the 5\\\" API is gone\\nuse the other one\")]] "
                                                  "void old_api();\n    W w;\n    T t;\n};\n"),
    # a member class of a local class of a function with a parameter, of a lambda a variable holds, of a lambda in a
    # function, of a function in an inline namespace, of an operator whose name holds `<`: sound trees
    "planted/ln_param/t.h": _width_tree("ln_param", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline std::size_t plain(int x) {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n    };\n"
                                                    "    return sizeof(local_outer) + static_cast<std::size_t>(x);\n}\n"),
    "planted/ln_lambda/t.h": _width_tree("ln_lambda", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline auto pick = [] {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n    };\n"
                                                      "    return sizeof(local_outer);\n};\n"
                                                      "inline std::size_t picked = pick();\n"),
    "planted/ln_lambda_fn/t.h": _width_tree("ln_lambda_fn", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline std::size_t plain() {\n    auto l = [] {\n"
                                                            "        struct local_outer {\n"
                                                            "            struct nested_in {\n                int a;\n"
                                                            "            };\n            nested_in n;\n        };\n"
                                                            "        return sizeof(local_outer);\n    };\n"
                                                            "    return l();\n}\n"),
    "planted/ln_inline/t.h": _width_tree("ln_inline", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\ninline namespace v1 {\ninline std::size_t plain() {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n    };\n"
                                                      "    return sizeof(local_outer);\n}\n} // namespace v1\n"),
    "planted/ln_op/t.h": _width_tree("ln_op", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\nstruct cls {\n    bool operator<(const cls &) const {\n"
                                              "        struct local_outer {\n            struct nested_in {\n"
                                              "                int a;\n            };\n            nested_in n;\n"
                                              "        };\n        return sizeof(local_outer) > 1;\n    }\n"
                                              "    bool operator>(const cls &) const {\n"
                                              "        struct local_more {\n            struct nested_more {\n"
                                              "                long b;\n            };\n            nested_more n;\n"
                                              "        };\n        return sizeof(local_more) > 1;\n    }\n};\n"),
    # a local class no use outside names a way to: in a member function of a local class, in a friend
    "planted/h_locgen/t.h": _width_tree("h_locgen", "template <class T>\nstd::size_t f(T v) {\n    struct local {\n"
                                                    "        std::size_t run() {\n            auto g = [](auto x) {\n"
                                                    "                struct in_local_generic {\n"
                                                    "                    W w;\n                    T t;\n"
                                                    "                };\n"
                                                    "                return sizeof(in_local_generic) + sizeof(x);\n"
                                                    "            };\n            (void) g;\n            return 0;\n"
                                                    "        }\n        T t;\n    };\n    return local{v}.run();\n}\n"
                                                    "inline std::size_t called = f(1);\n"),
    "planted/h_friend/t.h": _width_tree("h_friend", "template <class T>\nstruct outer {\n"
                                                    "    friend std::size_t probe(outer &) {\n"
                                                    "        struct in_friend {\n            W w;\n            T t;\n"
                                                    "        };\n        return sizeof(in_friend);\n    }\n    T t;\n};\n"
                                                    "inline constexpr std::size_t outer_used = sizeof(outer<int>);\n"),
    # a class template with a pack and a default; one outside the namespace the filtered dumps hold
    "planted/h_dpack/t.h": _width_tree("h_dpack", "template <class T, class U = int, class... Rest>\nstruct packed {\n"
                                                  "    T t;\n    U u;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(packed<int>);\n"),
    "planted/h_dpack_list.txt": "planted/h_dpack/t.h qb::h_dpack::packed qb::h_dpack::packed<int>\n",
    # a class template whose defaulted parameter is named outside ASCII (`\u00dc`, a letter clang 21 to 23 accept)
    "planted/h_putf8/t.h": _width_tree("h_putf8", "template <class T, class \u00dc = int>\nstruct p_utf8 {\n    T t;\n"
                                                  "    \u00dc u;\n};\ninline constexpr std::size_t used = "
                                                  "sizeof(p_utf8<int>);\n"),
    "planted/h_putf8_list.txt": "planted/h_putf8/t.h qb::h_putf8::p_utf8 qb::h_putf8::p_utf8<int>\n",
    # one named outside ASCII past its first letter (`T\u00fc`): read ASCII-only, refused as the first
    "planted/h_putf8b/t.h": _width_tree("h_putf8b", "template <class T, class T\u00fc = int>\nstruct p_utf8b {\n"
                                                    "    T t;\n    T\u00fc u;\n};\ninline constexpr std::size_t used = "
                                                    "sizeof(p_utf8b<int>);\n"),
    "planted/h_putf8b_list.txt": "planted/h_putf8b/t.h qb::h_putf8b::p_utf8b qb::h_putf8b::p_utf8b<int>\n",
    # a default that does not compile for the argument a use writes: the error is at the template's line, the use a
    # note's; an instantiation header beside it, sound or not
    "planted/h_dinst/t.h": _width_tree("h_dinst", "struct with_session {\n    using session = int;\n};\n"
                                                  "template <class T, class S = typename T::session>\nstruct conn {\n"
                                                  "    T t;\n};\ninline constexpr std::size_t used = "
                                                  "sizeof(conn<with_session>);\n"),
    "planted/h_dinst_list.txt": "planted/h_dinst/t.h qb::h_dinst::conn qb::h_dinst::conn<int>\n",
    "planted/h_dinst_sound.txt": "planted/h_dinst/t.h qb::h_dinst::conn qb::h_dinst::conn<qb::h_dinst::with_session>\n",
    "planted/h_dinst_inst.h": "#include <planted/h_dinst/t.h>\nnamespace qb_planted_h_dinst {\nstruct stub {};\n}\n",
    "planted/h_dinst_inst_broken.h": "#include <planted/h_dinst/t.h>\nnamespace qb_planted_h_dinst {\nno_such_name x;\n}\n",
    # a class template whose name ends in `operator`, explicitly specialized at namespace scope: placed by its name
    "planted/h_opx/t.h": _width_tree("h_opx", "template <class T>\nstruct binary_operator {\n    T t;\n};\n"
                                              "template <>\nstruct binary_operator<int> {\n    int x;\n    long y;\n};\n"
                                              "inline constexpr std::size_t used = sizeof(binary_operator<char>) + "
                                              "sizeof(binary_operator<int>);\n"),
    # a pack of values after a default (its type printed before its `...`), and a pack of templates: each a pack
    "planted/h_dpackn/t.h": _width_tree("h_dpackn", "template <class T = W, int... Ns>\nstruct packed_n {\n    T t;\n};\n"
                                                    "template <class T, class U = W, template <class> class... Tts>\n"
                                                    "struct packed_tt {\n    T t;\n    U u;\n};\n"
                                                    "inline constexpr std::size_t used = sizeof(packed_n<int>) + "
                                                    "sizeof(packed_tt<int, int>);\n"),
    "planted/h_dpackn_left.txt": "planted/h_dpackn/t.h qb::h_dpackn::packed_n qb::h_dpackn::packed_n<>\n"
                                 "planted/h_dpackn/t.h qb::h_dpackn::packed_tt qb::h_dpackn::packed_tt<int>\n",
    "planted/h_dpackn_written.txt": "planted/h_dpackn/t.h qb::h_dpackn::packed_n qb::h_dpackn::packed_n<int>\n"
                                    "planted/h_dpackn/t.h qb::h_dpackn::packed_tt qb::h_dpackn::packed_tt<int,int>\n",
    "planted/h_dside/t.h": ("#pragma once\n#include <cstddef>\nnamespace other_side {\ntemplate <class T, int N = 2>\n"
                            "struct side {\n    T t[N];\n};\ninline constexpr std::size_t side_used = sizeof(side<int>);\n"
                            "} // namespace other_side\nnamespace qb::h_dside {\ntemplate <class T>\nstruct twin {\n"
                            "    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n}\n"),
    "planted/h_dside_list.txt": "planted/h_dside/t.h other_side::side other_side::side<int>\n",
    # the function templates of the tree that carry a default: a constructor template of a class template, its class
    # instantiated (the specialization holds a copy of it) and deduced (the compiler makes a guide of it), and a
    # function template -- two, each once
    "planted/h_dfn/t.h": _width_tree("h_dfn", "template <class E>\nstruct holder {\n    template <class G = E>\n"
                                              "    explicit holder(G &&g) : e(static_cast<G &&>(g)) {}\n    E e;\n};\n"
                                              "template <class E>\nholder(E) -> holder<E>;\n"
                                              "inline holder<int> made{1};\ninline holder deduced{2};\n"
                                              "template <class T, int N = 2>\nconstexpr int fn() {\n    return N;\n}\n"
                                              "inline constexpr std::size_t used = sizeof(holder<int>) + "
                                              "std::size_t(fn<int>());\n"),
    "planted/h_dfn_list.txt": "# planted: no class or alias template of the tree carries a default\n",
    # defaults that follow the mode and resolve to a template-id -- a size, a boolean, a selection of two
    # specializations, an alias seen through --, to a template template argument, and one whose use writes the
    # character `':'`: each use names one specialization a mode, its name another in each
    "planted/h_dtid/t.h": _width_tree("h_dtid", "template <int N>\nstruct slots {\n    char b[N];\n};\n"
                                                "template <bool C>\nstruct session;\n"
                                                "template <class U>\nstruct box {\n    U u;\n};\n"
                                                "template <class T, class S = slots<(dbg ? 64 : 32)>>\n"
                                                "struct ring {\n    T t;\n    S s;\n};\n"
                                                "template <class T, class S = session<dbg>>\n"
                                                "struct conn {\n    T t;\n};\n"
                                                "template <class T, class B = std::conditional_t<dbg, box<long>, "
                                                "box<int>>>\nstruct keeps {\n    T t;\n    B b;\n};\n"
                                                "template <class T, class S = slots<(dbg ? 16 : 8)>>\n"
                                                "using ring_of = ring<T, S>;\n"
                                                "template <bool B>\nstruct sel {\n    template <class>\n"
                                                "    struct tmpl {};\n};\n"
                                                "template <>\nstruct sel<true> {\n    template <class>\n"
                                                "    struct tmpl {};\n};\n"
                                                "template <>\nstruct sel<false> {\n    template <class>\n"
                                                "    struct tmpl {};\n};\n"
                                                "template <class T, template <class> class C = "
                                                "sel<dbg>::template tmpl>\n"
                                                "struct via {\n    T t;\n};\n"
                                                "template <class>\nstruct other_tmpl {};\n"
                                                "template <class T, char Sep, std::size_t N = (dbg ? 8 : 4)>\n"
                                                "struct delimited {\n    T t[N];\n};\n"
                                                "inline constexpr std::size_t used = sizeof(slots<1>) + "
                                                "sizeof(box<char>) "
                                                "+ sizeof(ring<int, int>) + sizeof(conn<int, int>) + "
                                                "sizeof(keeps<int, int>) + sizeof(via<int, other_tmpl>) + "
                                                "sizeof(delimited<int, 'x', 1>);\n"),
    "planted/h_dtid_list.txt": "planted/h_dtid/t.h qb::h_dtid::ring qb::h_dtid::ring<int>\n"
                               "planted/h_dtid/t.h qb::h_dtid::conn qb::h_dtid::conn<int>\n"
                               "planted/h_dtid/t.h qb::h_dtid::keeps qb::h_dtid::keeps<int>\n"
                               "planted/h_dtid/t.h qb::h_dtid::ring_of qb::h_dtid::ring_of<int>\n"
                               "planted/h_dtid/t.h qb::h_dtid::via qb::h_dtid::via<int>\n"
                               "planted/h_dtid/t.h qb::h_dtid::delimited qb::h_dtid::delimited<int,':'>\n",
    # an alias template of the tree naming a template of a namespace the filtered dumps do not hold (as qb's name
    # ska's maps), its default following the mode
    "planted/h_dalias/t.h": _width_tree("h_dalias", "template <class T, int N = (dbg ? 2 : 1)>\n"
                                                    "using target_of = ::other_target::target<T, N>;\n"
                                                    "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                    "inline constexpr std::size_t used = sizeof(twin<int>);\n").replace(
        "namespace qb::h_dalias {", "namespace other_target {\ntemplate <class T, int N>\nstruct target {\n"
                                    "    T t[N];\n};\n"
                                    "inline constexpr std::size_t target_used = sizeof(target<int, 1>);\n}\n"
                                    "namespace qb::h_dalias {"),
    "planted/h_dalias_list.txt": "planted/h_dalias/t.h qb::h_dalias::target_of qb::h_dalias::target_of<int>\n",
    # a default whose type is a closure: one name whatever the closure's body does -- refused
    "planted/h_dlam/t.h": _width_tree("h_dlam", "template <class T, auto F = [] { return dbg; }>\nstruct lam {\n"
                                                "    T t;\n};\ntemplate <class T, int N = 2>\nstruct plain_ring {\n"
                                                "    T t[N];\n};\ninline int after = [] { return 1; }();\n"
                                                "inline constexpr std::size_t used = sizeof(lam<int>) + "
                                                "sizeof(plain_ring<int>);\n"),
    # defaults whose name is one in every mode while what they hold follows it -- an alias template given as a template
    # template argument, a reference and a function pointer to a constant, a policy's member, a named functor, a
    # closure named through a variable --: the use names one specialization, and laid out, its record differs
    "planted/h_lay/t.h": _width_tree("h_lay", "template <class U>\nstruct wide {\n    U u[4];\n};\n"
                                              "template <class U>\nstruct narrow {\n    U u;\n};\n"
                                              "template <class U>\nusing pick = std::conditional_t<dbg, wide<U>, "
                                              "narrow<U>>;\ntemplate <class U>\nusing fixed_t = narrow<U>;\n"
                                              "template <class T, template <class> class C = pick>\nstruct holder {\n"
                                              "    T t;\n    C<T> c;\n};\n"
                                              "template <class T, template <class> class C = pick>\n"
                                              "using hold_t = holder<T, C>;\n"
                                              "inline constexpr int width = dbg ? 8 : 4;\ninline constexpr int two = 2;\n"
                                              "template <class T, const int &N = width>\nstruct ring {\n    T t[N];\n};\n"
                                              "constexpr int pick_n() noexcept {\n    return dbg ? 8 : 4;\n}\n"
                                              "constexpr int pick_two() noexcept {\n    return 2;\n}\n"
                                              "template <class T, int (*F)() noexcept = pick_n>\nstruct fring {\n"
                                              "    T t[F()];\n};\n"
                                              "struct policy {\n    static constexpr std::size_t size = dbg ? 64 : 32;\n};\n"
                                              "struct policy_one {\n    static constexpr std::size_t size = 1;\n};\n"
                                              "template <class T, class P = policy>\nstruct pring {\n    T t;\n"
                                              "    char b[P::size];\n};\n"
                                              "struct pick_t {\n    constexpr int operator()() const noexcept {\n"
                                              "        return dbg ? 8 : 4;\n    }\n};\n"
                                              "struct one_t {\n    constexpr int operator()() const noexcept {\n"
                                              "        return 1;\n    }\n};\n"
                                              "template <class T, class F = pick_t>\nstruct lam {\n    T t[F{}()];\n};\n"
                                              "inline constexpr auto pickl = [] { return dbg ? 8 : 4; };\n"
                                              "template <class T, class F = decltype(pickl)>\nstruct lring {\n"
                                              "    T t[F{}()];\n};\n"
                                              "inline constexpr std::size_t used = sizeof(wide<int>) + sizeof(narrow<int>) "
                                              "+ sizeof(holder<int, fixed_t>) + sizeof(ring<int, two>) + "
                                              "sizeof(fring<int, pick_two>) + sizeof(pring<int, policy_one>) + "
                                              "sizeof(lam<int, one_t>) + sizeof(lring<int, one_t>);\n"),
    "planted/h_lay_list.txt": "planted/h_lay/t.h qb::h_lay::holder qb::h_lay::holder<int>\n"
                              "planted/h_lay/t.h qb::h_lay::hold_t qb::h_lay::hold_t<int>\n"
                              "planted/h_lay/t.h qb::h_lay::ring qb::h_lay::ring<int>\n"
                              "planted/h_lay/t.h qb::h_lay::fring qb::h_lay::fring<int>\n"
                              "planted/h_lay/t.h qb::h_lay::pring qb::h_lay::pring<int>\n"
                              "planted/h_lay/t.h qb::h_lay::lam qb::h_lay::lam<int>\n"
                              "planted/h_lay/t.h qb::h_lay::lring qb::h_lay::lring<int>\n",
    # stated limits, as found: a record the default shapes that the use reaches only through a
    # container or a member template (l_q1d), through a pointer to a member class, an enumeration a use names, a
    # function template's default (l_q1b) -- each follows NDEBUG while the run passes. A change that holds one turns
    # its case red: then the limit is no longer one, and its texts must say so
    "planted/l_q1d/t.h": (
        "#pragma once\n"
        "#include <cstddef>\n"
        "#include <cstdint>\n"
        "#include <type_traits>\n"
        "#include <vector>\n"
        "namespace qb::l_q1d {\n"
        "#ifdef NDEBUG\n"
        "inline constexpr bool dbg = false;\n"
        "#else\n"
        "inline constexpr bool dbg = true;\n"
        "#endif\n"
        "struct anchor {\n"
        "    int a;\n"
        "};\n"
        "// a policy whose member follows the mode, and one that does not\n"
        "struct policy {\n"
        "    static constexpr std::size_t size = dbg ? 64 : 32;\n"
        "    enum class kind : std::conditional_t<dbg, std::uint64_t, std::uint8_t> { a, b };\n"
        "};\n"
        "struct fixed {\n"
        "    static constexpr std::size_t size = 8;\n"
        "};\n"
        "template <class T, class P>\n"
        "struct cell {\n"
        "    T t;\n"
        "    char b[P::size];\n"
        "};\n"
        "// a container of what the default makes: the vector's record is the same, its element's is not\n"
        "template <class T, class P = policy>\n"
        "using slots_t = std::vector<cell<T, P>>;\n"
        "// a member template of the class the default makes, held through a pointer\n"
        "template <class T, class P = policy>\n"
        "struct outer {\n"
        "    template <class U>\n"
        "    struct in {\n"
        "        U u;\n"
        "        char b[P::size];\n"
        "    };\n"
        "    in<T> *p = nullptr;\n"
        "};\n"
        "inline constexpr std::size_t used = sizeof(cell<int, fixed>) + sizeof(outer<int, fixed>::in<int>);\n"
        "} // namespace qb::l_q1d\n"),
    "planted/l_q1d_list.txt": "planted/l_q1d/t.h qb::l_q1d::slots_t qb::l_q1d::slots_t<int>\n"
                              "planted/l_q1d/t.h qb::l_q1d::outer qb::l_q1d::outer<int>\n",
    "planted/l_q1b/t.h": (
        "#pragma once\n"
        "#include <cstddef>\n"
        "#include <cstdint>\n"
        "#include <type_traits>\n"
        "namespace qb::l_q1b {\n"
        "#ifdef NDEBUG\n"
        "inline constexpr bool dbg = false;\n"
        "#else\n"
        "inline constexpr bool dbg = true;\n"
        "#endif\n"
        "struct anchor {\n"
        "    int a;\n"
        "};\n"
        "// a policy whose member follows the mode, and one that does not\n"
        "struct policy {\n"
        "    static constexpr std::size_t size = dbg ? 64 : 32;\n"
        "    enum class kind : std::conditional_t<dbg, std::uint64_t, std::uint8_t> { a, b };\n"
        "};\n"
        "struct fixed {\n"
        "    static constexpr std::size_t size = 8;\n"
        "};\n"
        "template <class T, class P>\n"
        "struct cell {\n"
        "    T t;\n"
        "    char b[P::size];\n"
        "};\n"
        "// (B) an alias naming an enumeration the default holds\n"
        "template <class T, class P = policy>\n"
        "using kind_t = typename P::kind;\n"
        "// (D) a member class made from the default, the class holding it through a pointer\n"
        "template <class T, class P = policy>\n"
        "struct pimpl {\n"
        "    struct impl {\n"
        "        T t;\n"
        "        char b[P::size];\n"
        "    };\n"
        "    impl *p = nullptr;\n"
        "};\n"
        "// (E) a function template whose default selects the class it returns\n"
        "template <class T, class P = policy>\n"
        "cell<T, P> make_cell() {\n"
        "    return {};\n"
        "}\n"
        "inline constexpr std::size_t used = sizeof(cell<int, fixed>) + sizeof(pimpl<int, fixed>::impl);\n"
        "} // namespace qb::l_q1b\n"),
    "planted/l_q1b_list.txt": "planted/l_q1b/t.h qb::l_q1b::kind_t qb::l_q1b::kind_t<int>\n"
                              "planted/l_q1b/t.h qb::l_q1b::pimpl qb::l_q1b::pimpl<int>\n",
    # an extension point: a class template with no definition for its default (a consumer defines one), the tree's
    # own flavour a partial specialization (h_dtag) or an explicit one (h_dtagx) -- the use is incomplete in every
    # mode, and its line says so by its word; a template whose use is complete beside it
    "planted/h_dtag/t.h": _width_tree("h_dtag", "struct default_tag;\nstruct json_tag;\n"
                                                "template <class T, class Tag = default_tag>\nstruct codec;\n"
                                                "template <class T>\nstruct codec<T, json_tag> {\n    T value;\n};\n"
                                                "template <class T, class U = int>\nstruct pair_t {\n    T t;\n    U u;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(codec<int, json_tag>);\n"),
    "planted/h_dtag_word.txt": "planted/h_dtag/t.h qb::h_dtag::codec qb::h_dtag::codec<int> incomplete\n"
                               "planted/h_dtag/t.h qb::h_dtag::pair_t qb::h_dtag::pair_t<int>\n",
    "planted/h_dtag_list.txt": "planted/h_dtag/t.h qb::h_dtag::codec qb::h_dtag::codec<int>\n"
                               "planted/h_dtag/t.h qb::h_dtag::pair_t qb::h_dtag::pair_t<int>\n",
    "planted/h_dtag_wrong.txt": "planted/h_dtag/t.h qb::h_dtag::codec qb::h_dtag::codec<int> incomplete\n"
                                "planted/h_dtag/t.h qb::h_dtag::pair_t qb::h_dtag::pair_t<int> incomplete\n",
    "planted/h_dtagx/t.h": _width_tree("h_dtagx", "struct default_tag;\nstruct json_tag;\n"
                                                  "template <class T, class Tag = default_tag>\nstruct codec;\n"
                                                  "template <>\nstruct codec<int, json_tag> {\n    int value;\n};\n"
                                                  "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/h_dtagx_word.txt": "planted/h_dtagx/t.h qb::h_dtagx::codec qb::h_dtagx::codec<int> incomplete\n",
    # an alias whose use is an array of a class: the element is laid out -- its record differs where the default's
    # policy follows the mode (h_arr), is compared and the same where it does not (h_arrf)
    "planted/h_arr/t.h": _width_tree("h_arr", "struct policy {\n    static constexpr std::size_t size = dbg ? 64 : 32;\n};\n"
                                              "struct fixed {\n    static constexpr std::size_t size = 8;\n};\n"
                                              "template <class T, class P>\nstruct cell {\n    T t;\n    char b[P::size];\n};\n"
                                              "template <class T, class P = policy>\nusing arr_t = cell<T, P>[2];\n"
                                              "inline constexpr std::size_t used_cell = sizeof(cell<int, fixed>);\n"),
    "planted/h_arr_list.txt": "planted/h_arr/t.h qb::h_arr::arr_t qb::h_arr::arr_t<int>\n",
    "planted/h_arrf/t.h": _width_tree("h_arrf", "struct fixed {\n    static constexpr std::size_t size = 8;\n};\n"
                                                "template <class T, class P>\nstruct cell {\n    T t;\n    char b[P::size];\n};\n"
                                                "template <class T, class P = fixed>\nusing arr_t = cell<T, P>[2];\n"),
    "planted/h_arrf_list.txt": "planted/h_arrf/t.h qb::h_arrf::arr_t qb::h_arrf::arr_t<int>\n",
    # a class template the unit defines, only for some arguments (a partial specialization), whose listed use selects
    # no definition: a class this unit cannot complete -- refused by its line, saying what to list
    "planted/h_dsel/t.h": _width_tree("h_dsel", "template <class T, class Enable = void>\nstruct sel;\n"
                                                "template <class T>\nstruct sel<T, std::enable_if_t<std::is_floating_point_v"
                                                "<T>>> {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(sel<double>);\n"),
    "planted/h_dsel_list.txt": "planted/h_dsel/t.h qb::h_dsel::sel qb::h_dsel::sel<int>\n",
    # alias templates naming no class -- a function type, a pointer --: compared by their names, nothing to lay out
    "planted/h_dnoc/t.h": _width_tree("h_dnoc", "template <class R = int>\nusing fn_of = R();\n"
                                                "template <class T = int>\nusing ptr_of = T *;\n"
                                                "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/h_dnoc_list.txt": "planted/h_dnoc/t.h qb::h_dnoc::fn_of qb::h_dnoc::fn_of<>\n"
                               "planted/h_dnoc/t.h qb::h_dnoc::ptr_of qb::h_dnoc::ptr_of<>\n",
    "planted/h_dlam_list.txt": "planted/h_dlam/t.h qb::h_dlam::lam qb::h_dlam::lam<int>\n"
                               "planted/h_dlam/t.h qb::h_dlam::plain_ring qb::h_dlam::plain_ring<int>\n",
    # two overloads whose local classes are one text: their digests are one, the entry's line tells them apart
    "planted/h_nlo2/t.h": _width_tree("h_nlo2", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                "template <class T>\nstruct outer {\n    static std::size_t f() {\n"
                                                "        struct loc {\n            W w;\n        };\n"
                                                "        return sizeof(loc);\n    }\n};\ntemplate <class T>\n"
                                                "struct outer<T *> {\n    static std::size_t f() {\n"
                                                "        struct loc {\n            W w;\n        };\n"
                                                "        return sizeof(loc);\n    }\n};\n"),
    "planted/h_nlo2_list.txt": ("planted/h_nlo2/t.h:23 qb::h_nlo2::outer::f()::loc @D:planted/h_nlo2/t.h:22-23@ -- "
                                "planted: the primary's function is never called\n"),
    "planted/h_nlo2_off_list.txt": ("planted/h_nlo2/t.h:3 qb::h_nlo2::outer::f()::loc @D:planted/h_nlo2/t.h:22-23@ -- "
                                    "planted: which of the two?\n"),
    "planted/floors_high.txt": "row c++20 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=qb records 2 bodies 9\n",
    "planted/floors_bad.txt": "records c++20 ssl=OFF 2\n",
    "planted/g_closure/t.h": _width_tree("g_closure", "template <class T>\nstruct with_closure {\n    T t;\n"
                                                      "    auto make(W w) {\n        return [w, this] { return w + "
                                                      "sizeof(*this); };\n    }\n};\n"
                                                      "inline constexpr std::size_t laid = "
                                                      "sizeof(with_closure<int>);\n"),
    # outside the first namespace: a body of the global namespace, a stub of another namespace
    "planted/g_global/t.h": ("#pragma once\n#include <cstdint>\n#include <type_traits>\nnamespace qb::g_global {\n"
                             "#ifdef NDEBUG\ninline constexpr bool dbg = false;\n#else\n"
                             "inline constexpr bool dbg = true;\n#endif\n"
                             "using W = std::conditional_t<dbg, std::uint64_t, std::uint32_t>;\n"
                             "struct anchor {\n    int a;\n};\n}\ntemplate <class T>\nstruct g_global_holder {\n"
                             "    qb::g_global::W w;\n    T t;\n};\n"),
    # a body whose name holds the first namespace's text in a namespace that does not: a `Dumping` block of its own,
    # rooted in a scope the filter does not keep
    "planted/g_root/t.h": ("#pragma once\n#include <cstddef>\nnamespace other_ns {\ntemplate <class T>\n"
                           "struct qbthing {\n    T t;\n};\n"
                           "inline constexpr std::size_t laid = sizeof(qbthing<int>);\n}\n"),
    "planted/b3_inst_elsewhere.h": ("#include <cstddef>\n#include <planted/b3/t.h>\n"
                                    "namespace planted_b3_elsewhere {\nstruct stub {};\n"
                                    "inline constexpr std::size_t laid = sizeof(qb::b3::dyn<stub>);\n}\n"),
    # a header first entered through another spelling of its path: placed in the tree all the same
    "planted/g_spell/a.h": '#pragma once\n#include "sub/../b.h"\n',
    "planted/g_spell/b.h": _width_tree("g_spell", "template <class T>\nstruct spelled {\n    W w;\n    T t;\n};\n"),
    "planted/g_spell/sub/keep.h": "#pragma once\n",
    # a tree whose macros are words of the canary's, and one that declares a record in the canary's namespace
    # (the canary's own names are no tree's)
    "planted/g_macros/t.h": ("#pragma once\n#include <cstddef>\nnamespace qb::g_macros {\ntemplate <class V>\n"
                             "struct kept {\n    V v;\n};\ninline constexpr std::size_t laid = sizeof(kept<int>);\n}\n"
                             "#define member m_\n#define held held_x\n#define aligned(n) __attribute__((aligned(n)))\n"
                             "#define stub nope\n#define outer 0\n#define dynamic static\n"),
    "planted/g_intrude/t.h": ("#pragma once\n#include <cstddef>\nnamespace qb::g_intrude {\ntemplate <class V>\n"
                              "struct kept {\n    V v;\n};\ninline constexpr std::size_t laid = sizeof(kept<int>);\n}\n"
                              "namespace qb::abi_layout_canary {\nstruct intruder {\n    int a;\n};\n}\n"),
    # a polymorphic member class of a specialization keyed by a stub: its virtual function
    # calls what the stub does not have -- clang 19 would instantiate it with the class
    "planted/b6/t.h": ("#pragma once\nnamespace qb::b6 {\nstruct anchor {\n    int a;\n};\ntemplate <class T>\n"
                       "struct outer {\n    struct inner {\n        virtual ~inner() = default;\n"
                       "        virtual void f() { T{}.must_exist(); }\n    };\n    inner i;\n};\n}\n"),
    "planted/b6_inst.h": ("#include <cstddef>\n#include <planted/b6/t.h>\nnamespace qb_planted_b6 {\nstruct stub {\n"
                          "    void must_exist() {}\n};\ninline constexpr std::size_t laid = sizeof(qb::b6::outer<stub>);\n"
                          "}\n"),
    # instantiated whole: the stub declared HERE (a stub is a record the instantiation header itself declares; one it
    # includes would key no rule and pass for that)
    "planted/b6_inst_whole.h": ("#include <cstddef>\n#include <planted/b6/t.h>\nnamespace qb_planted_b6w {\n"
                                "struct stub {\n    void must_exist() {}\n};\n"
                                "inline constexpr std::size_t laid = sizeof(qb::b6::outer<stub>);\n}\n"
                                "template struct qb::b6::outer<qb_planted_b6w::stub>::inner;\n"),
    "planted/g_words/t.h": _width_tree("g_words", "".join(
        "template <class T>\nstruct %s {\n    W w;\n    T t;\n};\n" % w
        for w in ("implicit", "definition", "referenced", "imported", "invalid"))
        + "namespace used {\ntemplate <class T>\nstruct in_used {\n    W w;\n};\n}\n"
        + "namespace hidden {\ntemplate <class T>\nstruct in_hidden {\n    W w;\n};\n}\n"),
})


class Absent(str):
    """A case's needle that the run must NOT print."""


class LastLine(str):
    """A case's needle that the run's LAST line must begin with."""


class FirstLine(str):
    """A case's needle that the run's FIRST line must begin with."""


def _needle_holds(n: str, text: str) -> bool:
    if isinstance(n, Absent):
        return n not in text
    if isinstance(n, LastLine):
        lines = [line for line in text.splitlines() if line.strip()]
        return bool(lines) and lines[-1].startswith(n)
    if isinstance(n, FirstLine):
        lines = [line for line in text.splitlines() if line.strip()]
        return bool(lines) and lines[0].startswith(n)
    return n in text


# Printed member types and how they read (None: no enumeration held by value). Through any scopes it is printed with --
# a function's parameter list, `noexcept(true)` included, which the reader of function scopes does not take; an
# operator's own name, symbols or a conversion to a pointer, a reference or a function pointer --,
# a type is read for its declarator after its last `::` alone, printed `enum ...` or by a typedef's name.
# The total listing: a member function defined out of its class template, a macro writing a member class in a template
# and in its partial specialization, an explicit specialization written in its class template, a local class of a
# lambda, polymorphic member classes with no member function of their own, a record no reader's role holds (a local
# class of a variable template's lambda), two local classes of one bare name, a body an excluded header's macro writes.
SELF_TEST_HEADERS.update({
    "planted/h_ool/t.h": _width_tree("h_ool", "template <class T>\nstruct outer {\n    void f();\n    T t;\n};\n"
                                              "template <class T>\nvoid outer<T>::f() {\n    struct local {\n"
                                              "        W w;\n        T t;\n    };\n    local l{};\n    (void)l;\n}\n"
                                              "inline constexpr std::size_t laid = sizeof(outer<int>);\n"),
    "planted/h_oolc/t.h": _width_tree("h_oolc", "template <class T>\nstruct outer {\n    outer();\n    T t;\n};\n"
                                                "template <class T>\nouter<T>::outer() {\n    auto c = [w = W{}] { "
                                                "return sizeof(w); };\n    (void)c;\n}\n"
                                                "inline constexpr std::size_t laid = sizeof(outer<int>);\n"),
    "planted/h_ps2/t.h": _width_tree("h_ps2", "#define QB_H_STATE struct state { W w; T t; }\ntemplate <class T>\n"
                                              "struct outer {\n    QB_H_STATE;\n    T t;\n};\ntemplate <class T>\n"
                                              "struct outer<T *> {\n    QB_H_STATE;\n    T *p;\n};\n"
                                              "inline constexpr std::size_t laid = sizeof(outer<int>) + "
                                              "sizeof(outer<int *>) + sizeof(outer<int>::state);\n"),
    "planted/h_spec/t.h": _width_tree("h_spec", "template <class T>\nstruct outer {\n    template <class U>\n"
                                                "    struct mt {\n        using type = U;\n    };\n    template <>\n"
                                                "    struct mt<int> {\n        W w;\n        T t;\n    };\n};\n"
                                        "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/h_lam/t.h": _width_tree("h_lam", "template <class T>\nstd::size_t f(T v) {\n    auto c = [v] {\n"
                                              "        struct in_lambda {\n            int w;\n            T t;\n"
                                              "        };\n        in_lambda l{0, v};\n        return sizeof(l);\n"
                                              "    };\n    return c();\n}\ninline std::size_t called = f(1);\n"),
    "planted/h_whole/t.h": _width_tree("h_whole", "struct vroot {\n    virtual ~vroot() = default;\n};\n"
                                                  "template <class T>\nstruct outer {\n"
                                                  "    struct inherits : vroot {\n        T t;\n    };\n"
                                                  "    struct constructed : vroot {\n        constructed() {}\n"
                                                  "        T t;\n    };\n    T t;\n};\n"),
    "planted/h_whole_made.h": ("#include <cstddef>\n#include <planted/h_whole/t.h>\nnamespace qb_planted_h_whole {\n"
                               "struct stub {};\ninline constexpr std::size_t laid = sizeof(qb::h_whole::outer<stub>)"
                               " + sizeof(qb::h_whole::outer<stub>::inherits) + "
                               "sizeof(qb::h_whole::outer<stub>::constructed);\n}\n"),
    "planted/h_whole_whole.h": ("#include <cstddef>\n#include <planted/h_whole/t.h>\nnamespace qb_planted_h_whole {\n"
                                "struct stub {};\ninline constexpr std::size_t laid = "
                                "sizeof(qb::h_whole::outer<stub>);\n}\n"
                                "template struct qb::h_whole::outer<qb_planted_h_whole::stub>::inherits;\n"
                                "template struct qb::h_whole::outer<qb_planted_h_whole::stub>::constructed;\n"),
    "planted/h_vt/t.h": _width_tree("h_vt", "template <class T>\ninline constexpr std::size_t width = [] {\n"
                                            "    struct in_variable {\n        W w;\n        T t;\n    };\n"
                                            "    return sizeof(in_variable);\n}();\n"
                                        "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n"),
    "planted/h_alias/t.h": _width_tree("h_alias", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                  "template <class T>\nusing made_in_alias = decltype([] {\n"
                                                  "    struct in_alias {\n        W w;\n        T t;\n    };\n"
                                                  "    return in_alias{};\n}());\n"),
    "planted/h_cz2/t.h": _width_tree("h_cz2", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                              "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                              "namespace abi_layout_canary {\nstruct leak {\n    W w;\n};\n}\n"),
    "planted/h_cz3/t.h": _width_tree("h_cz3", "template <class T>\nstruct holder {\n    W w;\n    T t;\n};\n"
                                              "}\nnamespace zz_canary_elsewhere {\nenum class tag { a };\n}\n"
                                              "namespace qb::h_cz3 {\ninline constexpr std::size_t used = "
                                              "sizeof(holder<zz_canary_elsewhere::tag>);\n"),
    # the print of a local class and of a member class of one: two functions' local names, one with a record of
    # namespace scope of that name, a member class whose whole name its compiler prints
    "planted/h_ln2/t.h": _width_tree("h_ln2", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n" "inline std::size_t f() {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n    };\n    return sizeof(local_outer);\n}\n" "inline std::size_t g() {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n    };\n    return sizeof(local_outer);\n}\n"),
    "planted/h_lnglob/t.h": _width_tree("h_lnglob", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n" "inline std::size_t f() {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n    };\n    return sizeof(local_outer);\n}\n").replace(
        "namespace qb::h_lnglob {", "struct local_outer {\n    struct nested_in {\n        int b;\n    };\n};\n"
                                    "namespace qb::h_lnglob {"),
    "planted/h_lnper/t.h": _width_tree("h_lnper", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n" "inline std::size_t plain() {\n    struct local_outer {\n        struct nested_in {\n            int a;\n        };\n        nested_in n;\n    };\n    return sizeof(local_outer);\n}\n"),
    "planted/h_glvar/t.h": _width_tree("h_glvar", "template <class T>\nstruct twin {\n    T t;\n};\n"
                                                  "inline constexpr std::size_t used = sizeof(twin<int>);\n"
                                                  "inline auto pick = [](auto x) {\n    struct in_generic {\n"
                                                  "        W w;\n        decltype(x) v;\n    };\n"
                                                  "    return sizeof(in_generic);\n};\n"),
    "planted/h_plain/t.h": _width_tree("h_plain", "template <class T>\nstd::size_t made() {\n    struct named {\n"
                                                  "        T t;\n    };\n    return sizeof(named);\n}\n"
                                                  "inline std::size_t plain() {\n    struct named {\n        W w;\n"
                                                  "    };\n    return sizeof(named);\n}\n"
                                                  "inline std::size_t called = made<int>() + plain();\n"),
    "planted/h_macx/m.h": ("#pragma once\n#define QB_H_MACX_WRITE template <class T> struct written { T t; T u; }\n"),
    "planted/h_macx/t.h": _width_tree("h_macx", "template <class T>\nstruct twin {\n    T t;\n};\ninline constexpr std::size_t used = sizeof(twin<int>);\n").replace("#include <type_traits>\n",
                                                            "#include <type_traits>\n#include <planted/h_macx/m.h>\n")
                          .replace("struct anchor {", "QB_H_MACX_WRITE;\nstruct anchor {"),
})

READ_CASES = (
    ("enum qb::f(int) noexcept(true)::holder::e", "enum qb::f(int) noexcept(true)::holder::e"),
    ("qb::f(int) noexcept(true)::holder::e", "qb::f(int) noexcept(true)::holder::e"),
    ("enum qb::table::operator[](int)::holder::e", "enum qb::table::operator[](int)::holder::e"),
    ("enum qb::operator<(const qb::ord &, const qb::ord &)::holder::e",
     "enum qb::operator<(const qb::ord &, const qb::ord &)::holder::e"),
    ("qb::operator==(int)::holder::pick_t", "qb::operator==(int)::holder::pick_t"),
    ("qb::t::operator*(const qb::t &)::holder::pick_t", "qb::t::operator*(const qb::t &)::holder::pick_t"),
    ("qb::t::operator&(const qb::t &)::holder::pick_t", "qb::t::operator&(const qb::t &)::holder::pick_t"),
    ("qb::t::operator&&(const qb::t &)::holder::pick_t", "qb::t::operator&&(const qb::t &)::holder::pick_t"),
    ("qb::t::operator->*(int)::holder::pick_t", "qb::t::operator->*(int)::holder::pick_t"),
    ("qb::t::operator*=(int)::holder::pick_t", "qb::t::operator*=(int)::holder::pick_t"),
    ("qb::t::operator&=(int)::holder::pick_t", "qb::t::operator&=(int)::holder::pick_t"),
    ("qb::t::operator const char *()::holder::pick_t", "qb::t::operator const char *()::holder::pick_t"),
    ("qb::t::operator const int &()::holder::pick_t", "qb::t::operator const int &()::holder::pick_t"),
    ("qb::t::operator int (*)(int)()::holder::pick_t", "qb::t::operator int (*)(int)()::holder::pick_t"),
    ("qb::t::operator*(const qb::t &)::holder::pick_t *", None),
    ("enum qb::level *", None),
    ("enum qb::level &", None),
    ("int (*)(int)", None),
    ("int qb::t::*", None),
)


# What a run says of the print of a member class of a local class, per form (local_member_form): the ln_ cases hold
# which reading placed it -- the names compared emptied of their parameter lists where the compiler prints a whole name
# (LLVM clang 22 and 23), the local names alone where it prints those (Apple clang 21, LLVM clang 19).
LOCAL_FORM_SAID = {"whole": "a member class of a local class printed by its whole name, as the canary's is",
                   "local": "a member class of a local class printed by its local names, as the canary's is"}
# The stand-in compilers of the self-test, one case each (POSIX shell scripts).
STAND_INS = ("refuses", "silent", "deaf", "blind", "blind_opt", "ast_crash", "ast_flags", "ast_novel", "ast_segv_apple",
             "ast_signal_apple", "ast_crash_llvm", "ast_full", "ast_noroom_apple", "ast_noroom_llvm", "ast_unwritten",
             "ast_layout", "ast_stray", "lay_rename_local_member", "lay_drop_canary_member", "lay_drop_named",
             "lay_drop_unnamed", "ast_hide_defaulted", "ast_hide_use", "ast_col0", "ast_hide_tree_use",
             "ast_short_range", "ast_stray_root", "ast_block_stray", "json_one_name", "json_stray",
             "ast_parm_unread", "json_two_names", "ast_fn_begin")
# What a compiler prints, measured: Apple clang 21's two lines when its dumper crashed on qbm-http's unit; the first
# line of `--version` of Apple clang 21 and of clang 22; what clang 22 prints, and Apple clang 21, when its output
# cannot be written (`ulimit -f`, run by hand on both: clang 22 its bug-report banner and a stack dump first).
APPLE_SEGV = "clang++: error: unable to execute command: Segmentation fault: 11"
APPLE_SIGNAL = "clang++: error: clang frontend command failed due to signal (use -v to see invocation)"
APPLE_VERSION = "Apple clang version 21.0.0 (clang-2100.3.34.2)"
LLVM_VERSION = "Homebrew clang version 22.1.8"
LLVM_BANNER = ("PLEASE submit a bug report to https://github.com/Homebrew/homebrew-core/issues and include the crash "
               "backtrace, preprocessed source, and associated run script.\nStack dump:\n0.\tProgram arguments: "
               "clang++ -fsyntax-only\n1.\t<eof> parser at end of file")
WRITE_FAILED = "LLVM ERROR: IO failure on output stream: %s"


def _stand_in_dying(version: str, said: str, compiler: str) -> str:
    """A stand-in compiler: its --version says `version`; asked for the AST, it prints `said` on stderr and ends 1;
    anything else is the real compiler's."""
    return ("[ \"$1\" = --version ] && { printf '%%s\\n' %s; exit 0; }\nfor a do\n    [ \"$a\" = -ast-dump ] && "
            "{ printf '%%s\\n' %s >&2; exit 1; }\ndone\nexec %s \"$@\"\n"
            % (shlex.quote(version), shlex.quote(said), shlex.quote(compiler)))
# A stand-in compiler's first lines: whether it is asked for the layouts (and not for its predefines).
DUMP_ONLY = "dump=0\nfor a do\n    [ \"$a\" = -fdump-record-layouts-complete ] && dump=1\ndone\n"


def _modes_text(held: list[str]) -> str:
    """The modes a finding names, as partition() prints them: the two groups, sorted."""
    rest = tuple(m for m in MODE_NAMES if m not in held)
    return " | ".join(",".join(g) for g in sorted([tuple(m for m in MODE_NAMES if m in held), rest]))


# The self-test's case that compiles qb's own headers in every mode (its flags file's), listed by name: placed by what
# it compiles, not by a timing -- a third of the whole by itself (34.7 of 218.5 s at --jobs 2 here) -- it takes the
# last shard alone. A second case that compiles qb's headers must be listed the same way: the deal check refuses one
# that shares its shard (deal_wrong(), heavy).
SHARD_ALONE = ("qb's own templates keyed by types a function declares hold enumerations a probe names",)


def compiles_qb(case: tuple) -> bool:
    """A case of the self-test whose planted headers include qb's own: what makes a case heavy."""
    argv = case[1]
    return any(a == "--header" and "#include <qb/" in SELF_TEST_HEADERS.get(b, "") for a, b in zip(argv, argv[1:]))


def deal(total: int, shards: int, plant: str | None = None, alone: tuple[int, ...] = ()) -> list[list[int]]:
    """The cases 0..total-1 dealt to `shards` shards in a fixed order: each case of `alone` takes a shard of its own,
    from the last down, and the others are dealt in turn to the shards left -- case k to the k-th of them, modulo
    their number (0-based). `plant` (the self-test's): a deal made wrong -- `drop:K` leaves case K out, `twice:K`
    gives it to the next shard too, `join:K` moves it into the last shard (the first case dealt alone's)."""
    out: list[list[int]] = [[] for _ in range(shards)]
    alone = tuple(k for k in alone if k < total)[:shards - 1]
    for j, k in enumerate(alone):
        out[shards - 1 - j].append(k)
    left = shards - len(alone)
    for i, k in enumerate(k for k in range(total) if k not in alone):
        out[i % left].append(k)
    if plant:
        how, k = plant.split(":")
        k = int(k) % total
        holder = next(j for j, cases in enumerate(out) if k in cases)
        if how == "drop":
            out[holder].remove(k)
        elif how == "join":
            out[holder].remove(k)
            out[shards - 1].append(k)
        else:
            out[(holder + 1) % shards].append(k)
    return out


def deal_wrong(dealt: list[list[int]], total: int, heavy: tuple[int, ...] = ()) -> list[str]:
    """Every case in exactly one shard, no shard empty, and a case that compiles qb's own headers (`heavy`) alone in
    its shard: else what is wrong."""
    seen: dict[int, list[int]] = {}
    for i, cases in enumerate(dealt, 1):
        for k in cases:
            seen.setdefault(k, []).append(i)
    wrong = ["case %d is in no shard" % (k + 1) for k in range(total) if k not in seen]
    wrong += ["case %d is in the shards %s" % (k + 1, " and ".join(map(str, v))) for k, v in sorted(seen.items())
              if len(v) > 1]
    wrong += ["shard %d/%d runs no case" % (i, len(dealt)) for i, cases in enumerate(dealt, 1) if not cases]
    wrong += ["case %d compiles qb's own headers and shares shard %d/%d with %d other case(s): such a case takes a "
              "shard alone (SHARD_ALONE)" % (k + 1, i, len(dealt), len(cases) - 1)
              for i, cases in enumerate(dealt, 1) for k in cases if k in heavy and len(cases) > 1]
    return wrong


def local_member_form(compiler: str, flags: list[str]) -> str:
    """How `compiler` prints the layout of a member class of a local class: "whole" (`qb::f()::outer::inner`, LLVM clang
    22 and 23) or "local" (`outer::inner`, Apple clang 21) -- what the self-test's cases of that print expect."""
    tu = ("inline int f() {\n    struct probe_outer {\n        struct probe_inner {\n            int a;\n        };\n"
          "        probe_inner i;\n    };\n    return int(sizeof(probe_outer));\n}\nint g = f();\n")
    cmd = [compiler, *split_architectures(flags)[0], *DUMP_OPTIONS]
    proc = subprocess.run(cmd, input=tu, capture_output=True, text=True, encoding="utf-8", errors="replace",
                          timeout=300)
    return "whole" if "f()::probe_outer::probe_inner" in proc.stdout else "local"


# In a planted list of bodies not laid out, `@D:<header>:[<from>-]<line>@` is the digest of that planted header's body
# whose name is on that line, through the brace that closes it -- the lines the compiler's range gives the census --,
# from the line `from` where it is given (a local class's: its function's first line).
PLANTED_DIGEST_RE = re.compile(r"@D:(\S+?):(?:(\d+)-)?(\d+)@")


def planted_digest(rel: str, line: int, start: int | None = None) -> str:
    """The digest of a planted body, from its name's line (or `start`) to the brace that closes it."""
    lines = SELF_TEST_HEADERS[rel].split("\n")
    depth, end = 0, line - 1
    for i in range(line - 1, len(lines)):
        depth += lines[i].count("{") - lines[i].count("}")
        end = i
        if depth <= 0 and "}" in lines[i]:
            break
    return lines_digest(lines[(start or line) - 1:end + 1])


def self_test(compiler: str, flags_file: str | None, jobs: int, shard: tuple[int, int] | None = None,
              plant: str | None = None) -> int:
    """Run the script on planted cases; every refusal must refuse, with its words, and the sound cases pass. With a
    shard I/N, the cases are dealt (deal()) and only the I-th's run; the whole deal is checked first, by every shard:
    every case in exactly one shard, none empty -- the N shards together run the cases one run would."""
    with tempfile.TemporaryDirectory(prefix="abi-layout-modes-") as tmp:
        inc = os.path.join(tmp, "inc")
        for rel, text in SELF_TEST_HEADERS.items():
            os.makedirs(os.path.dirname(os.path.join(inc, rel)), exist_ok=True)
            with open(os.path.join(inc, rel), "w", encoding="utf-8") as f:
                f.write(PLANTED_DIGEST_RE.sub(lambda m: planted_digest(m.group(1), int(m.group(3)), int(m.group(2))
                                                                       if m.group(2) else None), text))
        stubs = {}
        if os.name != "nt":  # a compiler that is a shell script: POSIX only
            for name, body in (("refuses", DUMP_ONLY + "if [ $dump = 1 ]; then\n    echo \"clang: error: unknown argument: "
                                           "'-fdump-record-layouts-complete'\" >&2\n    exit 1\nfi\nexec %s \"$@\"\n"
                                           % shlex.quote(compiler)),
                               ("silent", DUMP_ONLY + "if [ $dump = 1 ]; then\n    cat >/dev/null\n    exit 0\nfi\n"
                                          "exec %s \"$@\"\n" % shlex.quote(compiler)),
                               # The real compiler, deaf to the build-mode macros everywhere, its predefines too.
                               ("deaf", "for a do\n    shift\n    case \"$a\" in -DNDEBUG|-D_DEBUG|-DDEBUG) ;; "
                                        "*) set -- \"$@\" \"$a\" ;; esac\ndone\nexec %s \"$@\"\n"
                                        % shlex.quote(compiler)),
                               # The real compiler, blind to the build-mode macros where it dumps the layouts: every
                               # mode compiles the same, its predefines (-dM -E) told apart all the same.
                               ("blind", DUMP_ONLY + "for a do\n    shift\n    case \"$a\" in -DNDEBUG|-D_DEBUG|-DDEBUG) "
                                         "[ $dump = 1 ] || set -- \"$@\" \"$a\" ;; *) set -- \"$@\" \"$a\" ;; esac\n"
                                         "done\nexec %s \"$@\"\n" % shlex.quote(compiler)),
                               # The real compiler, crashing where it is asked for the AST as well (Apple clang 21's
                               # dumper on an unsatisfied requirement with a return-type constraint).
                               ("ast_crash", "for a do\n    [ \"$a\" = -ast-dump ] && { echo \"clang++: error: clang "
                                             "frontend command failed due to signal (use -v to see invocation)\" >&2; "
                                             "exit 1; }\ndone\nexec %s \"$@\"\n" % shlex.quote(compiler)),
                               # Apple clang 21's dumper crash, each line it prints alone, and an LLVM clang's
                               ("ast_segv_apple", _stand_in_dying(APPLE_VERSION, APPLE_SEGV, compiler)),
                               ("ast_signal_apple", _stand_in_dying(APPLE_VERSION, APPLE_SIGNAL, compiler)),
                               ("ast_crash_llvm", _stand_in_dying(LLVM_VERSION, LLVM_BANNER + "\n" + APPLE_SIGNAL,
                                                                  compiler)),
                               # A dump that cannot be written, as each compiler says it: no room, and another reason
                               ("ast_noroom_apple", _stand_in_dying(APPLE_VERSION, WRITE_FAILED % os.strerror(
                                   errno.ENOSPC), compiler)),
                               ("ast_noroom_llvm", _stand_in_dying(LLVM_VERSION, LLVM_BANNER + "\n" + WRITE_FAILED
                                                                   % os.strerror(errno.ENOSPC), compiler)),
                               ("ast_unwritten", _stand_in_dying(LLVM_VERSION, WRITE_FAILED % "Broken pipe", compiler)),
                               # The real compiler, its output's size limited where it dumps the AST: a REAL write
                               # that fails (EFBIG), on every POSIX host
                               ("ast_full", "for a do\n    [ \"$a\" = -ast-dump ] && { trap '' XFSZ; ulimit -f 64; }\n"
                                            "done\nexec %s \"$@\"\n" % shlex.quote(compiler)),
                               # The real compiler, its AST printed as clang 23 prints it: `referenced` between a
                               # namespace's place and its name once the TU names it, a linkage after every name.
                               ("ast_flags", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                             "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                             "%s \"$@\" > \"$out\"\nrc=$?\n"
                                             "sed -e '/NamespaceDecl /s/\\(<[^>]*> [^ ]*\\)/\\1 referenced/' "
                                             "-e '/NamespaceDecl /s/$/ external-linkage/' "
                                             "-e '/ClassTemplateDecl /s/$/ external-linkage/' "
                                             "-e '/CXXRecordDecl /s/$/ external-linkage/' \"$out\"\n"
                                             "rm -f \"$out\"\nexit $rc\n"
                                             % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, its AST printed with words no clang prints today: before and
                               # after a namespace's name (read from the source: harmless), and between a record's
                               # class key and its name (read from the dump: misread). What the next compiler may print.
                               # The real compiler, a record's layout printed after its AST dump: inside it.
                               ("ast_layout", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                              "%s \"$@\"\nrc=$?\n[ -n \"$ast\" ] && "
                                              "echo '*** Dumping AST Record Layout'\nexit $rc\n" % shlex.quote(compiler)),
                               # The real compiler, a line that is no node's and continues no quoted text printed
                               # after the first namespace's line of its AST dump: what the reader must refuse.
                               # The real compiler, the canary's alias and variable templates with a default
                               # printed as an alias and a variable: the census must say it did not read them.
                               ("ast_hide_defaulted", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                      "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                      "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                      "sed -e '/alias_defaulted/s/TypeAliasTemplateDecl/TypeAliasDecl/' "
                                                      "-e '/variable_defaulted/s/VarTemplateDecl/VarDecl/' \"$out\"\n"
                                                      "rm -f \"$out\"\nexit $rc\n"
                                                      % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, the canary's uses printed by other names: the census must say it
                               # did not read the canary's default that follows the mode.
                               ("ast_hide_use", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                "sed -e \"/TypeAliasDecl/s/ c\\([01]\\) '/ d\\1 '/\" \"$out\"\n"
                                                "rm -f \"$out\"\nexit $rc\n" % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, the uses the census writes from a list printed by other names:
                               # the census must say it did not read them.
                               ("ast_hide_tree_use", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                     "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                     "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                     "sed -e \"/TypeAliasDecl/s/ u\\([0-9]*\\) '/ x\\1 '/\" \"$out\"\n"
                                                     "rm -f \"$out\"\nexit $rc\n" % (shlex.quote(compiler),
                                                                                       shlex.quote(compiler))),
                               # The real compiler, every mangled name of its JSON dump of the uses printed as one: the
                               # canary's uses, whose defaults follow the mode, must be read as two names each.
                               ("json_one_name", "js=\nfor a do\n    [ \"$a\" = -ast-dump=json ] && js=1\ndone\n"
                                                 "[ -z \"$js\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                 "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                 "sed -e 's/\"mangledName\": \"[^\"]*\"/\"mangledName\": \"_Z1xv\"/' "
                                                 "\"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                 % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, a second mangled name in every function template of its JSON dump
                               # of the uses (an instantiation more): a use reads one name, or none.
                               ("json_two_names", "js=\nfor a do\n    [ \"$a\" = -ast-dump=json ] && js=1\ndone\n"
                                                  "[ -z \"$js\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                  "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                  "sed -e 's/^  ]$/  ,{\"kind\": \"FunctionDecl\", \"mangledName\": "
                                                  "\"_Z1yv\"}\\\n  ]/' \"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                  % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, a function template's node printed from its template head's line
                               # (the canary's `local_in`; clang 23 ends the template's line with `external-linkage`):
                               # where a local class's digest begins must be read right.
                               ("ast_fn_begin", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                "awk '/FunctionTemplateDecl/ && (/ local_in$/ || / local_in /) { if (match($0, "
                                                "/<line:[0-9]+:[0-9]+/)) b = substr($0, RSTART + 1, RLENGTH - 1) }\n"
                                                "/-FunctionDecl/ && / local_in / && b != \"\" { sub(/<line:[0-9]+:"
                                                "[0-9]+/, \"<\" b); b = \"\" }\n{ print }' \"$out\"\n"
                                                "rm -f \"$out\"\nexit $rc\n" % (shlex.quote(compiler),
                                                                                   shlex.quote(compiler))),
                               # The real compiler, a declaration of another kind printed after its JSON dump of the
                               # uses: what the run reads there must be the uses' function templates alone.
                               ("json_stray", "js=\nfor a do\n    [ \"$a\" = -ast-dump=json ] && js=1\ndone\n"
                                              "%s \"$@\"\nrc=$?\n[ -n \"$js\" ] && echo '{\"kind\": \"VarDecl\"}'\n"
                                              "exit $rc\n" % shlex.quote(compiler)),
                               # The real compiler, a non-type template parameter printed without its depth and its
                               # index: whether it is a pack is not read, and the census must say so.
                               ("ast_parm_unread", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                   "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                   "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                   "sed -e '/NonTypeTemplateParmDecl/s/ depth [0-9]* index [0-9]*//' "
                                                   "\"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                   % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, the canary's `held` printed with a range that ends on its first
                               # line: the census must say it cannot trust the digest of a body's lines.
                               ("ast_short_range", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                   "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                   "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                   "sed -e \"/ struct held definition/s/, line:[0-9]*:[0-9]*>/, col:2>/\" "
                                                   "\"$out\"\nrm -f \"$out\"\nexit $rc\n" % (shlex.quote(compiler),
                                                                                         shlex.quote(compiler))),
                               # The real compiler, every line of its AST dump that is no node's line printed from
                               # column 0: a continuation is joined wherever it starts.
                               ("ast_col0", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                            "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                            "%s \"$@\" > \"$out\"\nrc=$?\n"
                                            "sed -E 's/^ +([^ |`])/\\1/' \"$out\"\n"
                                            "rm -f \"$out\"\nexit $rc\n" % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, a line that is a root's -- a kind and an address -- printed after
                               # a namespace's node, where no root stands: refused by the grammar, by its number.
                               ("ast_stray_root", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                  "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                  "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                  "awk '{ print } /NamespaceDecl / && !done { print \"RecordDecl "
                                                  "0x1 stray\"; done = 1 }' \"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                  % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, a line of words with no address printed before a filtered
                               # dump's second block, where a root may stand: refused by the grammar, by its number.
                               ("ast_block_stray", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                                   "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                                   "%s \"$@\" > \"$out\"\nrc=$?\n"
                                                   "awk '/^Dumping / && ++n == 2 { print \"stray words\" } { print }' "
                                                   "\"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                   % (shlex.quote(compiler), shlex.quote(compiler))),
                               ("ast_stray", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                             "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                             "%s \"$@\" > \"$out\"\nrc=$?\n"
                                             "awk '{ print } /NamespaceDecl / && !done { print \"    stray text\"; "
                                             "done = 1 }' \"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                             % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, the whole name of one member class of a local class printed as
                               # its local names (as Apple clang prints it): where the compiler prints the whole name,
                               # the local names must not place it.
                               ("lay_rename_local_member", "out=$(mktemp) || exit 1\n%s \"$@\" > \"$out\"\nrc=$?\n"
                                                           "sed -e 's/| struct qb::h_lnper::plain()::local_outer::"
                                                           "nested_in/| struct local_outer::nested_in/' \"$out\"\n"
                                                           "rm -f \"$out\"\nexit $rc\n" % shlex.quote(compiler)),
                               # The real compiler, the layout of the canary's member class of a local class taken
                               # out of its output: the census cannot tell how this compiler prints one.
                               ("lay_drop_canary_member", "out=$(mktemp) || exit 1\n%s \"$@\" > \"$out\"\nrc=$?\n"
                                                          "awk '/^\\*\\*\\* Dumping AST Record Layout/ { hold = $0; "
                                                          "next } hold != \"\" { h = hold; hold = \"\"; if (index($0, "
                                                          "\"canary_local_member\") && index($0, \"0 | \")) { skip = 1; "
                                                          "next } else print h } skip { if ($0 ~ /^[ \\t]*$/) skip = 0; "
                                                          "next } { print }' \"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                          % shlex.quote(compiler)),
                               # The real compiler, the layout of one record no template stands above taken out of
                               # its output: the census must find no layout of it, by its name, by its place.
                               ("lay_drop_named", ("for a do\n    :\ndone\nout=$(mktemp) || exit 1\n%s \"$@\" > \"$out\"\nrc=$?\n"
                                                  "awk -v t=%s '/^\\*\\*\\* Dumping AST Record Layout/ { hold = $0; next } "
                                                  "hold != \"\" { h = hold; hold = \"\"; if (index($0, t)) { skip = 1; next } "
                                                  "else print h } skip { if ($0 ~ /^[ \\t]*$/) skip = 0; next } { print }' "
                                                  "\"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                  % (shlex.quote(compiler), shlex.quote("| struct qb::h_nolay::plain_rec")))),
                               ("lay_drop_unnamed", ("for a do\n    :\ndone\nout=$(mktemp) || exit 1\n%s \"$@\" > \"$out\"\nrc=$?\n"
                                                  "awk -v t=%s '/^\\*\\*\\* Dumping AST Record Layout/ { hold = $0; next } "
                                                  "hold != \"\" { h = hold; hold = \"\"; if (index($0, t)) { skip = 1; next } "
                                                  "else print h } skip { if ($0 ~ /^[ \\t]*$/) skip = 0; next } { print }' "
                                                  "\"$out\"\nrm -f \"$out\"\nexit $rc\n"
                                                    % (shlex.quote(compiler), shlex.quote("qb::h_nolayu::holder::(unnamed at")))),
                               ("ast_novel", "ast=\nfor a do\n    [ \"$a\" = -ast-dump ] && ast=1\ndone\n"
                                             "[ -z \"$ast\" ] && exec %s \"$@\"\nout=$(mktemp) || exit 1\n"
                                             "%s \"$@\" > \"$out\"\nrc=$?\n"
                                             "sed -e '/NamespaceDecl /s/\\(<[^>]*> [^ ]*\\)/\\1 moonlit/' "
                                             "-e '/NamespaceDecl /s/$/ tidal-scope/' "
                                             "-e '/CXXRecordDecl /s/ struct / struct moonlit /' \"$out\"\n"
                                             "rm -f \"$out\"\nexit $rc\n"
                                             % (shlex.quote(compiler), shlex.quote(compiler))),
                               # The real compiler, blind to the optimization level where it dumps the layouts.
                               ("blind_opt", DUMP_ONLY + "for a do\n    shift\n    case \"$a\" in -O0|-O2|-Os) "
                                             "[ $dump = 1 ] || set -- \"$@\" \"$a\" ;; *) set -- \"$@\" \"$a\" ;; "
                                             "esac\ndone\nexec %s \"$@\"\n" % shlex.quote(compiler))):
                path = os.path.join(tmp, name + "-compiler")
                with open(path, "w", encoding="utf-8") as f:
                    f.write("#!/bin/sh\n" + body)
                os.chmod(path, 0o755)
                stubs[name] = path
        common = ["--jobs", str(jobs)] + (["--flags-file", flags_file] if flags_file else [])
        apple_host = APPLE_CLANG in compiler_version(compiler)  # the crash stand-in's real compiler
        form = local_member_form(compiler, read_flags_file(flags_file) if flags_file else [])
        extra = ["--", "-I" + inc] + ([] if flags_file else ["-std=c++17"])  # the probes' standard
        with_ndebug = [m for m in MODE_NAMES if "NDEBUG" in MODE_MACROS[m]]
        at_opt = [m for m in MODE_NAMES if MODE_LEVEL[m] != "-O0"]
        at_os = [m for m in MODE_NAMES if MODE_LEVEL[m] == "-Os"]
        cases = [
            ("a sound header passes, the control telling apart every conditional, the conjunction among them", [
                compiler, "--header", "planted/clean.h", "--floor", "2"], 0,
             ("OK -- ", "alone (ndebug, udebug, debug, optimize, optimize_size, no_inline, release)")),
            ("never more compilers at once than the modes", [compiler, "--header", "planted/clean.h", "--floor", "2",
                                                              "--jobs", "99"], 0,
             "%d compiler(s) at once" % min(len(MODES), os.cpu_count() or 1)),
            ("a member under NDEBUG is named", [compiler, "--header", "planted/layout.h", "--floor", "1"], 1,
             "struct qb::planted_layout -- %s; modes %s" % (OWN, _modes_text(with_ndebug))),
            ("a caller's -DNDEBUG is undone in the other modes", [compiler, "--header", "planted/layout.h",
                                                                   "--floor", "1", "--", "-DNDEBUG"], 1,
             "struct qb::planted_layout -- %s; modes %s" % (OWN, _modes_text(with_ndebug))),
            ("a width NDEBUG and the optimizer select together is named in the optimized modes with NDEBUG", [
                compiler, "--header", "planted/release_conj.h", "--floor", "1"], 1,
             # literal: release is NDEBUG at -O2, Os MinSizeRel's NDEBUG at -Os
             ("struct qb::planted_release -- %s; modes plain,_DEBUG,DEBUG,_DEBUG+DEBUG,O2 | release,Os" % OWN,
              "struct qb::planted_release_const -- %s; modes plain,_DEBUG,DEBUG,_DEBUG+DEBUG,O2 | release,Os" % OWN)),
            ("-fno-inline defines __NO_INLINE__ in every mode: said not testable, never a broken compare", [
                compiler, "--header", "planted/clean.h", "--floor", "2", "--", "-fno-inline"], 0,
             ("OK -- ", "not testable on this build", "no_inline (`#ifdef __NO_INLINE__` holds in every mode)")),
            ("a warning made an error fails nothing", [compiler, "--header", "planted/warns.h", "--floor", "1", "--",
                                                       "-Werror", "-Wunused-variable", "-pedantic-errors"], 0,
             "OK -- "),
            ("an enumeration of a function no probe names fails the run, saying the way out", [
                compiler, "--header", "planted/enum_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "local_kind (held by struct holder)", "Declare it where C++ can name it",
              "the KEY out of the function")),
            ("an unnamed enumeration of a local class fails the run", [
                compiler, "--header", "planted/enum_unnamed_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "holder::(unnamed at ")),
            ("an enumeration of a local class fails the run, however the compiler prints its scope", [
                compiler, "--header", "planted/enum_local_sign.h", "--floor", "1"], 1,
             ("not probed: enum ", "holder::sign_e (held by struct holder)",
              "holder_l::sign_l (held by struct holder_l)")),
            ("a probe of a global structure is not taken for the local class it prints as", [
                compiler, "--header", "planted/collide_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("an enumeration a typedef names half is probed", [compiler, "--header", "planted/typedef_half.h",
                                                               "--floor", "1"], 1,
             ("enumeration half -- " + ENUMERATION, "held in: struct qb::holder_half")),
            ("an enumeration of an anonymous namespace is probed", [compiler, "--header", "planted/enum_anon_ns.h",
                                                                    "--floor", "1"], 1,
             ("enumeration enum qb::(anonymous namespace)::anon_e -- " + ENUMERATION,
              "held in: struct qb::holder_anon")),
            ("a builtin type no probe can spell is no enumeration", [compiler, "--header", "planted/builtin_np.h",
                                                                     "--floor", "1"], 0, "OK -- "),
            ("a member the optimizer's level selects is named, in the modes compiled at that level", [
                compiler, "--header", "planted/optimize.h", "--floor", "1"], 1,
             ("struct qb::planted_optimize -- %s; modes %s" % (OWN, _modes_text(at_opt)),
              "struct qb::planted_optimize_size -- %s; modes %s" % (OWN, _modes_text(at_os)))),
            ("a stand-in specialization a probe's spelling declares is not taken for the local key's", [
                compiler, "--header", "planted/standin.h", "--floor", "1"], 1,
             ("not probed: enum qb::slot<", "::kind (held by struct qb::slot<")),
            ("a stand-in a probe still names at the last attempt fails the run", [
                compiler, "--header", "planted/standin.h", "--floor", "1", "--probe-attempts", "1"], 1,
             "probes still name a stand-in of a record of the first compile after 1 attempt(s)"),
            ("a class of the local class's name is no probe of its member", [
                compiler, "--header", "planted/collide_class.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("an alias of the local class's name is no probe of its member", [
                compiler, "--header", "planted/collide_alias.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("a structure that declares a namesake enumeration is no probe of the local class's", [
                compiler, "--header", "planted/collide_struct_enum.h", "--floor", "1"], 1,
             ("not probed: enum ", "d_busy::sign_e (held by struct d_busy)")),
            ("a class of the local class's name that declares a namesake enumeration is no probe either", [
                compiler, "--header", "planted/collide_class_enum.h", "--floor", "1"], 1,
             ("d_busy::sign_e (held by ", "struct d_busy)")),
            ("a probe that measured another entity's type is not taken: an alias of the local class's name", [
                compiler, "--header", "planted/collide_alias_typedef.h", "--floor", "1"], 1,
             ("not probed: ", "g_busy::sign_t (held by struct g_busy)")),
            ("a typedef-named enumeration of a local class of an operator of * or &, or of a conversion, is not "
             "probed", [compiler, "--header", "planted/op_typedef.h", "--floor", "1"], 1,
             tuple("holder_%s::pick_%s (held by struct holder_%s)" % (k, k, k) for k in OP_TYPEDEF_KINDS)),
            ("an enumeration of a local class of operator==, operator< and operator[] fails the run", [
                compiler, "--header", "planted/op_local.h", "--floor", "1"], 1,
             ("not probed: enum ", "holder_e::pick_e (held by struct holder_e)",
              "holder_i::pick_i (held by struct holder_i)", "holder_e::pick_t (held by struct holder_e)",
              "holder_l::pick_l (held by struct holder_l)")),
            ("typedef-named enumerations are read through an anonymous namespace, a lambda's call operator and an "
             "unnamed structure", [compiler, "--header", "planted/typedef_scopes.h", "--floor", "1"], 1,
             ("enumeration qb::(anonymous namespace)::anon_kind_t -- " + ENUMERATION,
              "lam_kind_t (held by struct holder_l)", "inner_t -- " + ENUMERATION,
              "inner_f (held by struct local_u)")),
            ("an enumeration a typedef names char8_t is probed (-fno-char8_t)", [
                compiler, "--header", "planted/typedef_char8.h", "--floor", "1", "--", "-fno-char8_t"], 1,
             ("enumeration char8_t -- " + ENUMERATION, "held in: struct qb::holder_c8")),
            ("the census names every body that can hold storage and is laid out in no mode, by its place", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/b1/t.h:7: class template qb::b1::prim holds a data member; no record is made from it -- add "
              "to the instantiation header `sizeof(qb::b1::prim<...>)`, the arguments of one of its specializations",
              "planted/b1/t.h:9: member class qb::b1::prim::inner holds a data member; no record is made from it -- "
              "add to the instantiation header `template struct qb::b1::prim<...>::inner;`",
              "planted/b1/t.h:13: member template qb::b1::prim::mt holds a data member; no record is made from it "
              "-- add to the instantiation header `template struct qb::b1::prim<...>::mt<...>;`",
              "planted/b1/t.h:18: partial specialization qb::b1::prim holds a data member; no record is made from "
              "it -- add to the instantiation header `sizeof(qb::b1::prim<...>)`, for `...` arguments that select",
              "planted/b1/t.h:28: class template qb::b1::v2::versioned holds a data member; no record is made from "
              "it -- add to the instantiation header `sizeof(qb::b1::v2::versioned<...>)`",
              "planted/b1/t.h:33: class template qb::b1::tagged holds a base; no record",
              "planted/b1/t.h:35: class template qb::b1::dynamic_only holds a virtual function; no record",
              "planted/b1/t.h:39: class template qb::b1::aligned_only holds an alignment; no record",
              "9 bodies of the tree's headers become a record only by instantiation -- class templates: 6, partial "
              "specializations: 1, member templates: 1, member classes: 1", "1 hold none in any mode")),
            ("a body whose name a macro pastes is read, placed by its declaration", [
                compiler, "--include-root", inc, "--tree", "planted/g_paste", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_paste/t.h:15: class template qb::g_paste::holder_on holds a data member; no record is made "
              "from it -- add to the instantiation header `sizeof(qb::g_paste::holder_on<...>)`",)),
            ("two bodies one macro writes are two bodies: the one laid out passes, the other is named", [
                compiler, "--include-root", inc, "--tree", "planted/g_twice", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_twice/t.h:15: class template qb::g_twice::two::helper holds a data member; no record is "
              "made from it", Absent("qb::g_twice::one::helper holds"))),
            ("a member class defined out of its class template is a body", [
                compiler, "--include-root", inc, "--tree", "planted/g_ool", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_ool/t.h:21: member class qb::g_ool::outer::inner holds a data member; no record is made "
              "from it -- add to the instantiation header `template struct qb::g_ool::outer<...>::inner;`",)),
            ("a member class defined out of a class template declared before its definition is a body, and what "
             "it holds is under it", [
                compiler, "--include-root", inc, "--tree", "planted/g_oolfwd", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_oolfwd/t.h:23: member class qb::g_oolfwd::outer::inner holds a data member; no record is "
              "made from it -- add to the instantiation header `template struct qb::g_oolfwd::outer<...>::inner;`",
              "planted/g_oolfwd/t.h:24: member class qb::g_oolfwd::outer::inner::deep holds a data member; no record "
              "is made from it -- add to the instantiation header `template struct "
              "qb::g_oolfwd::outer<...>::inner::deep;`", " 0 UNPLACED", Absent("the reader reads stands above"))),
            ("laid out by its explicit instantiation, it passes with the member class it holds, their widths "
             "compared", [
                compiler, "--include-root", inc, "--tree", "planted/g_oolfwd", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/g_oolfwd_inst.h")], 1,
             ("struct qb::g_oolfwd::outer<int>::inner -- ", "struct qb::g_oolfwd::outer<int>::inner::deep -- ",
              " 0 UNPLACED", Absent("no record is made from it"), Absent("the reader reads stands above"))),
            ("a member template defined out of its class template is named as one, by a line that compiles", [
                compiler, "--include-root", inc, "--tree", "planted/g_oolmt", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_oolmt/t.h:23: member template qb::g_oolmt::outer::mt holds a data member; no record is "
              "made from it -- add to the instantiation header `template struct qb::g_oolmt::outer<...>::mt<...>;`",)),
            ("class templates and namespaces named like the dump's words are read by their names", [
                compiler, "--include-root", inc, "--tree", "planted/g_words", "--floor", "1", "--body-floor", "1"], 1,
             tuple("class template qb::g_words::%s holds a data member; no record is made from it -- add to the "
                   "instantiation header `sizeof(qb::g_words::%s<...>)`" % (w, w)
                   for w in ("implicit", "definition", "referenced", "imported", "invalid", "used::in_used",
                             "hidden::in_hidden"))),
            ("a local class of a class template's member function is a body", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_local/t.h:19: local class qb::g_local::with_local::f()::loc holds a data member; no record "
              "is made from it -- add to the instantiation header a use of `qb::g_local::with_local<...>::f` that "
              "instantiates its body",)),
            ("laid out by a call of its function, a local class passes, and its width is compared", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/g_local_inst.h")], 1,
             ("struct loc -- ", Absent("no record is made from it"))),
            ("a body the list of bodies not laid out names, with its reason, is excused", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/g_local_list.txt")], 0,
             ("OK -- ", "1 listed as no record can be made from them, each with its reason (g_local_list.txt)",
              Absent("holds a data member; no record is made from it"))),
            ("an entry of the list whose body is laid out fails the run: remove it", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/g_local_inst.h"), "--not-laid-out",
                os.path.join(inc, "planted/g_local_list.txt")], 1,
             ("planted/g_local/t.h:19: the list of bodies not laid out names qb::g_local::with_local::f()::loc, which "
              "is laid out in every mode it is defined in -- remove the entry",)),
            ("an entry of the list that names no body holding storage fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/g_bad_list.txt")], 1,
             ("planted/g_local/t.h:3: the list of bodies not laid out names qb::g_local::nothing, which is no body of "
              "planted/g_local/t.h holding storage",)),
            ("an entry of the list is held by its header and its name: a moved line is corrected in a note", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/g_local_moved_list.txt")], 0,
             ("OK -- ", "note: the list of bodies not laid out names qb::g_local::with_local::f()::loc at "
                        "planted/g_local/t.h:7; it is at planted/g_local/t.h:19 -- the line is information")),
            ("a member whose type holds a lambda's body, printed on several lines, leaves the members after it the "
             "class's: its width is named", [
                compiler, "--include-root", inc, "--tree", "planted/h_noex", "--floor", "1", "--body-floor", "1", "--",
                "-std=c++20"], 1,
             ("planted/h_noex/t.h:21: class template qb::h_noex::holder holds a data member; no record is made from it",
              Absent("1 hold none in any mode"))),
            ("types printed on several lines are joined to their node, said, and a sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/h_noexl", "--floor", "1", "--body-floor", "1", "--",
                "-std=c++20"], 0,
             ("OK -- ", "joined, a type or a string printed on several lines", Absent("one -- 0 joined"))),
            ("an entry names one body: the second overload's local class of the same name is judged, and named", [
                compiler, "--include-root", inc, "--tree", "planted/h_nlo", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nlo_list.txt")], 1,
             ("planted/h_nlo/t.h:29: local class qb::h_nlo::f()::loc holds a data member; no record is made from it",
              Absent("planted/h_nlo/t.h:22: local class"), "1 listed as no record can be made from them")),
            ("an entry names one body: the partial specialization's local class of the same name is judged, and named", [
                compiler, "--include-root", inc, "--tree", "planted/h_nlo3", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nlo3_list.txt")], 1,
             ("planted/h_nlo3/t.h:34: local class qb::h_nlo3::outer::f()::loc holds a data member; no record is made "
              "from it", Absent("planted/h_nlo3/t.h:24: local class"))),
            ("an entry whose line is none of the bodies of its name fails naming each", [
                compiler, "--include-root", inc, "--tree", "planted/h_nlo", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nlo_noline_list.txt")], 1,
             ("planted/h_nlo/t.h:3: the list of bodies not laid out names qb::h_nlo::f()::loc with the digest "
              "000000000000, and no body of that name holding storage has it now; they are at line 22 (digest ",
              "line 29 (digest ")),
            ("an entry whose body was replaced by another of its header and name fails, saying the digest to write", [
                compiler, "--include-root", inc, "--tree", "planted/h_nlob", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nlob_list.txt")], 1,
             ("planted/h_nlob/t.h:22: the list of bodies not laid out names qb::h_nlo::f()::loc with the digest ",
              "the body the entry was written for was edited or replaced", "they are at line 22 (digest ")),
            ("a listed body laid out in some modes fails for the modes it is not, never excused whole", [
                compiler, "--include-root", inc, "--tree", "planted/h_part", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_part_list.txt")], 1,
             ("planted/h_part/t.h:16: the list of bodies not laid out names qb::h_part::holder, which is laid out in "
              "the release,Os mode(s): a record IS made from it, and it is not in the plain,",)),
            ("records with no template above them, in an inline namespace and unnamed, are placed by their layouts", [
                compiler, "--include-root", inc, "--tree", "planted/h_records", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "4 a record of the TU, laid out, 0 UNPLACED")),
            ("a tree's record in the canary's other namespace is refused, whichever name the run uses", [
                compiler, "--include-root", inc, "--tree", "planted/h_zz", "--floor", "1", "--body-floor", "1"], 1,
             ("`zz_canary_elsewhere::leak` at planted/h_zz/t.h:", "in the canary's namespace")),
            ("a class template whose name holds the canary's global marker is no canary's: compared", [
                compiler, "--include-root", inc, "--tree", "planted/h_glob", "--floor", "1", "--body-floor", "1"], 1,
             ("qb::h_glob::not_abi_layout_canary_global<int>",)),
            ("a tree's record in a namespace named like the canary's, elsewhere, is compared", [
                compiler, "--include-root", inc, "--tree", "planted/h_cz2", "--floor", "1", "--body-floor", "1"], 1,
             ("struct qb::h_cz2::abi_layout_canary::leak -- ",)),
            ("a specialization keyed by a type of a canary's namespace is compared", [
                compiler, "--include-root", inc, "--tree", "planted/h_cz3", "--floor", "1", "--body-floor", "1"], 1,
             ("struct qb::h_cz3::holder<enum zz_canary_elsewhere::tag> -- ",)),
            ("a first --namespace inside the canary's own names is refused by saying so", [
                compiler, "--include-root", inc, "--tree", "planted/h_glob", "--floor", "1", "--body-floor", "1",
                "--namespace", "canary"], 2, ("the first --namespace 'canary' is a part of the census's canary's own "
                                              "names",)),
            ("a malformed line of the list fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/g_malformed_list.txt")], 1,
             ("g_malformed_list.txt:1: not `<header>:<line> <qualified name> <digest> -- <reason>`",)),
            ("the floors are the row the compiler and its library name, said with the key", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors.txt"),
                "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++20", "-UQB_HAS_SSL",
                "-UQB_HAS_COMPRESSION", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-UQB_WITH_LOGGING"], 0,
             ("floors of `c++20 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=qb` (the compiler's word, "
              "floors.txt): records 2, bodies 8",
              "(floor 2, the row `c++20 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=qb` of floors.txt)",
              "(floor 8, the row `c++20 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=qb` of floors.txt)")),
            ("the same flags, the standard changed: the other row, `expected` the library's (the key follows the "
             "compiler, not an argument)", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors.txt"),
                "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++23", "-UQB_HAS_SSL",
                "-UQB_HAS_COMPRESSION", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-UQB_WITH_LOGGING"], 0,
             ("floors of `c++23 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=std`", "(floor 3, the row",
              "(floor 7, the row")),
            ("the library's jthread and its `expected` read as the library defines them: `std` picks its row", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors_std.txt"),
                "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++23", "-UQB_HAS_SSL",
                "-UQB_HAS_COMPRESSION", "-UQB_WITH_LOGGING", "-I" + os.path.join(inc, "planted/h_version")], 0,
             ("floors of `c++23 ssl=OFF compression=OFF logging=OFF jthread=std expected=std`", "(floor 3, the row",
              Absent("NOT checked"))),
            ("a configuration with no row says so in the run's first line and in its last", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors.txt"),
                "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++20", "-DQB_HAS_SSL=1",
                "-DQB_HAS_COMPRESSION=1", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-UQB_WITH_LOGGING"], 0,
             (FirstLine("check-abi-layout-modes: floors of `c++20 ssl=ON compression=ON logging=OFF jthread=fallback "
                        "expected=qb`: no row in floors.txt -- the floors are NOT checked"),
              LastLine("check-abi-layout-modes: floors NOT checked: no row for `c++20 ssl=ON compression=ON logging=OFF "
                       "jthread=fallback expected=qb` in floors.txt -- `" + FLOORS_COMMAND))),
            ("logging defined picks its row", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors.txt"),
                "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++20", "-UQB_HAS_SSL",
                "-UQB_HAS_COMPRESSION", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-DQB_WITH_LOGGING=1"], 0,
             ("floors of `c++20 ssl=OFF compression=OFF logging=ON jthread=fallback expected=qb`", "(floor 4, the row",
              "(floor 6, the row")),
            ("a feature the compiler sees defined picks its row: one above the measure fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors.txt"),
                "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++20", "-DQB_HAS_SSL=1",
                "-UQB_HAS_COMPRESSION", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-UQB_WITH_LOGGING"], 1,
             ("floors of `c++20 ssl=ON compression=OFF logging=OFF jthread=fallback expected=qb`",
              "under the floor of 999, the row `c++20 ssl=ON compression=OFF logging=OFF jthread=fallback "
              "expected=qb` of floors.txt")),
            ("a body floor above the measure fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors",
                os.path.join(inc, "planted/floors_high.txt"), "--instantiations", os.path.join(inc, "planted/b1_inst.h"),
                "--", "-std=c++20", "-UQB_HAS_SSL", "-UQB_HAS_COMPRESSION", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-UQB_WITH_LOGGING"], 1,
             "8 body(ies) of the tree's templates laid out in every mode, under the body floor of 9, the row "
             "`c++20 ssl=OFF compression=OFF logging=OFF jthread=fallback expected=qb` of floors_high.txt"),
            ("a configuration with no row is not checked, and says so, naming the key and the command", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors.txt"),
                "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++20", "-DQB_HAS_SSL=1",
                "-DQB_HAS_COMPRESSION=1", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-UQB_WITH_LOGGING"], 0,
             ("floors of `c++20 ssl=ON compression=ON logging=OFF jthread=fallback expected=qb`: no row in floors.txt "
              "-- the floors are NOT checked", "`" + FLOORS_COMMAND, "OK -- ", ", no row of floors.txt for `")),
            ("where floors are required, a configuration with no row fails the run, naming the key and the command", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors", os.path.join(inc, "planted/floors.txt"),
                "--require-floors", "--instantiations", os.path.join(inc, "planted/b1_inst.h"), "--", "-std=c++20",
                "-DQB_HAS_SSL=1", "-DQB_HAS_COMPRESSION=1", "-DQB_COMPAT_FORCE_THREAD_FALLBACK=1", "-UQB_WITH_LOGGING"], 1,
             ("no floor for `c++20 ssl=ON compression=ON logging=OFF jthread=fallback expected=qb` (the compiler's "
              "word) in ", "floors are required here", "QB_ABI_LAYOUT_REQUIRE_FLOORS=ON", "`" + FLOORS_COMMAND,
              "a configuration it does not make has no floors to require")),
            ("a line of the floors that is no row fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors",
                os.path.join(inc, "planted/floors_bad.txt"), "--", "-std=c++20"], 1,
             "floors_bad.txt:1: not `row c++<std>"),
            ("a floors file that is gone is a named failure", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floors",
                os.path.join(inc, "planted/no-such-floors.txt"), "--", "-std=c++20"], 1,
             ("the floors file ", "no-such-floors.txt cannot be read")),
            ("a list of bodies not laid out that is gone is a named failure", [
                compiler, "--include-root", inc, "--tree", "planted/g_local", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/no-such-list.txt")], 1,
             ("the list of bodies not laid out ", "no-such-list.txt cannot be read")),
            ("a closure of templated code is placed in its own class, defined and not laid out", [
                compiler, "--include-root", inc, "--tree", "planted/g_closure", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "1 a closure's class", "closures: 1 defined by the tree's headers, 0 laid out by the unit")),
            ("a local class of a member function defined out of its class template is a body", [
                compiler, "--include-root", inc, "--tree", "planted/h_ool", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/h_ool/t.h:22: local class qb::h_ool::outer::f()::local holds a data member; no record is made "
              "from it -- add to the instantiation header a use of `qb::h_ool::outer<...>::f`",)),
            ("a closure of a constructor defined out of its class template is a closure of templated code", [
                compiler, "--include-root", inc, "--tree", "planted/h_oolc", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "closures: 1 defined by the tree's headers, 0 laid out by the unit")),
            ("one macro writing a member class in a template and in its partial specialization: two bodies the census "
             "cannot tell apart", [
                compiler, "--include-root", inc, "--tree", "planted/h_ps2", "--floor", "1", "--body-floor", "1"], 1,
             ("two bodies the census cannot tell apart, `qb::h_ps2::outer::state`",)),
            ("an explicit specialization written in its class template is a body", [
                compiler, "--include-root", inc, "--tree", "planted/h_spec", "--floor", "1", "--body-floor", "1"], 1,
             ("member specialization qb::h_spec::outer::mt holds a data member; no record is made from it -- add to the "
              "instantiation header `sizeof(qb::h_spec::outer<...>::mt<...>)`",)),
            ("a local class of a lambda is one body, laid out and passing", [
                compiler, "--include-root", inc, "--tree", "planted/h_lam", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "local classes: 1")),
            ("a polymorphic member class that declares no member function of its own is whole once made; one with a "
             "constructor alone is not", [
                compiler, "--include-root", inc, "--tree", "planted/h_whole", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/h_whole_made.h")], 1,
             ("qb::h_whole::outer<qb_planted_h_whole::stub>::constructed (", Absent("::inherits ("))),
            ("its constructor says a member class is instantiated whole", [
                compiler, "--include-root", inc, "--tree", "planted/h_whole", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/h_whole_whole.h")], 0, "OK -- "),
            ("a local class of a variable template's lambda is a body, named by its variable template", [
                compiler, "--include-root", inc, "--tree", "planted/h_vt", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/h_vt/t.h:17: local class qb::h_vt::in_variable holds a data member; no record is made from it "
              "-- add to the instantiation header a use of the variable template `qb::h_vt::width<...>`",
              "0 UNPLACED")),
            ("a record no reader's role holds is UNPLACED, by its place, its kind, its name and what was looked for", [
                compiler, "--include-root", inc, "--tree", "planted/h_alias", "--floor", "1", "--body-floor", "1", "--",
                "-std=c++20"], 1,
             ("planted/h_alias/t.h:22:12: CXXRecordDecl struct `qb::h_alias::in_alias` -- a record definition no "
              "template the reader reads stands above: the census looked for its layout as `in_alias` and the dump "
              "holds none of that name", "planted/h_alias/t.h:21:32: a closure's class no template the reader reads "
              "stands above -- the census looked for its layout as `(lambda at planted/h_alias/t.h:21:32)`")),
            ("a local class of a generic lambda is one body, made by the lambda's call: a sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/h_glok", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", Absent("no record is made"), )),
            ("a local class of a generic lambda a variable holds: the call to add names the variable", [
                compiler, "--include-root", inc, "--tree", "planted/h_glvar", "--floor", "1", "--body-floor", "1"], 1,
             ("local class qb::h_glvar::in_generic holds a data member; no record is made from it -- add to the "
              "instantiation header a use of `qb::h_glvar::pick` that calls the generic lambda that holds it",)),
            ('a local class of a generic lambda never called is named, with the call to add', [
                compiler, "--include-root", inc, "--tree", "planted/h_glin", "--floor", "1", "--body-floor", "1"], 1,
             ("local class qb::h_glin::f()::in_generic holds a data member; no record is made from it -- add to the instantiation header a use of `qb::h_glin::f<...>` that calls the generic lambda that holds it", )),
            ("a local class of a default member initializer's lambda is one body: a sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/h_nsdmis", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", Absent("no record is made"), "0 UNPLACED", )),
            ("a closure a macro writes is placed by the name clang gives it, its expansion's place", [
                compiler, "--include-root", inc, "--tree", "planted/h_macl", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", )),
            ('a closure a macro writes, a width in its capture: the compare names it', [
                compiler, "--include-root", inc, "--tree", "planted/h_maclw", "--floor", "1", "--body-floor", "1"], 1,
             ("class (lambda at ", "0 UNPLACED", )),
            ('an unnamed record a macro writes is placed by the name clang gives it', [
                compiler, "--include-root", inc, "--tree", "planted/h_macu", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", )),
            ('an unnamed record a macro writes, a width in it: the compare names it', [
                compiler, "--include-root", inc, "--tree", "planted/h_macuw", "--floor", "1", "--body-floor", "1"], 1,
             ("qb::h_macuw::holder::(unnamed at ", "0 UNPLACED", )),
            ("two functions' local classes and their member classes print one name: the run names them all", [
                compiler, "--include-root", inc, "--tree", "planted/h_ln2", "--floor", "1", "--body-floor", "1"], 1,
             ("the census cannot tell apart the records printed `local_outer`: planted/h_ln2/t.h:21 "
              "(qb::h_ln2::f()::local_outer, no template holds it); planted/h_ln2/t.h:30 (qb::h_ln2::g()::local_outer, "
              "no template holds it)",
              "the census cannot tell apart the records printed `local_outer::nested_in`")),
            ("a local class and a record of namespace scope print one name: the run names both", [
                compiler, "--include-root", inc, "--tree", "planted/h_lnglob", "--floor", "1", "--body-floor", "1"], 1,
             ("the census cannot tell apart the records printed `local_outer`: planted/h_lnglob/t.h:26 "
              "(qb::h_lnglob::f()::local_outer, no template holds it); a record of namespace scope printed "
              "`local_outer`",) + ((("the census cannot tell apart the records printed `local_outer::nested_in`",)
                                   if form == "local" else (Absent("printed `local_outer::nested_in`"),)))),
            ("a member class of a local class is placed by the one name its compiler prints, never by the other", [
                stubs.get("lay_rename_local_member", compiler), "--include-root", inc, "--tree", "planted/h_lnper",
                "--floor", "1", "--body-floor", "1"], 1 if form == "whole" else 0,
             ("the census looked for its layout as `qb::h_lnper::plain()::local_outer::nested_in` (its parameter "
              "lists emptied", "and the dump holds none of that name") if form == "whole" else ("OK -- ", "0 UNPLACED")),
            ("the canary's member class of a local class laid out under neither name: the run cannot tell the "
             "compiler's print, and fails", [
                stubs.get("lay_drop_canary_member", compiler), "--include-root", inc, "--tree", "planted/h_lnper",
                "--floor", "1", "--body-floor", "1"], 1,
             "the canary's member class of a local class is laid out as neither its whole name nor its local names: "
             "the census cannot tell how this compiler prints one"),
            ('a member class of a local class is placed by its local chain', [
                compiler, "--include-root", inc, "--tree", "planted/h_nestloc", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", )),
            ('a member class of a local class, a width in it: the compare names it', [
                compiler, "--include-root", inc, "--tree", "planted/h_nestlocw", "--floor", "1", "--body-floor", "1"], 1,
             ("local_outer::nested_in -- ", "0 UNPLACED", )),
            ("a closure printed as a member of its namespace (a default argument's) is placed", [
                compiler, "--include-root", inc, "--tree", "planted/h_defargp", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", )),
            ("a default argument's lambda holding a width in a local class: the compare names it", [
                compiler, "--include-root", inc, "--tree", "planted/h_defargpw", "--floor", "1", "--body-floor", "1"], 1,
             ("struct in_default -- ", "0 UNPLACED", )),
            ('a plain local class whose only namesake is in an excluded header is placed', [
                compiler, "--include-root", inc, "--tree", "planted/h_sysname", "--floor", "1", "--body-floor", "1", '--exclude', 'h_sysname/vend/'], 0,
             ("OK -- ", "0 UNPLACED", Absent("cannot tell apart"), )),
            ('a plain local class whose namesake is excluded, a width in it: the compare names it', [
                compiler, "--include-root", inc, "--tree", "planted/h_sysnamew", "--floor", "1", "--body-floor", "1", '--exclude', 'h_sysnamew/vend/'], 1,
             ("struct scratch -- ", Absent("cannot tell apart"), )),
            ("a deduction guide's local class: the use to add is C++", [
                compiler, "--include-root", inc, "--tree", "planted/h_dguide", "--floor", "1", "--body-floor", "1"], 1,
             ("a declaration that deduces `qb::h_dguide::holder`'s arguments through that guide", )),
            ('an unnamed member class of a class template: laid out with its class', [
                compiler, "--include-root", inc, "--tree", "planted/h_anon", "--floor", "1", "--body-floor", "1"], 1,
             ("member class qb::h_anon::holder::(anonymous union) holds a data member; no record is made from it -- add to the instantiation header `sizeof(qb::h_anon::holder<...>)`", )),
            ('a tree whose path holds a comma fails by name', [
                compiler, "--include-root", inc, "--tree", "planted/h_co,ma", "--floor", "1", "--body-floor", "1"], 1,
             ("the AST dump ends a file's name at `,`", )),
            ("a local class no template holds sharing its bare name with a template's, both sound: the rule alone fails the run, naming the one to rename", [
                compiler, "--include-root", inc, "--tree", "planted/h_plains", "--floor", "1", "--body-floor", "1"], 1,
             ("the census cannot tell apart the records printed `named`", "named, no template holds it", "rename the one no template holds", Absent("differ between build modes"), )),
            ("a local class that is no template's and shares its bare name cannot be placed: the run names them", [
                compiler, "--include-root", inc, "--tree", "planted/h_plain", "--floor", "1", "--body-floor", "1"], 1,
             ("the census cannot tell apart the records printed `named`",)),
            ("every class template with a default, a trait's too, is the list's set, each used with its defaults left out: it passes, saying what it held", [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_list.txt")], 0,
             ("OK -- ", "default arguments: 3 class template(s) and 0 alias template(s) of the tree carry a default template argument", "3 use(s) the run wrote from its lines", "3 compared in the 7 modes by the name the compiler gives the specialization it names", "0 named another specialization in some mode")),
            ('a class template with a default argument the list does not hold fails, named, with the line to add', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_missing.txt")], 1,
             ("class template qb::h_dflt::fwd carries a default template argument, and h_dflt_missing.txt does not list it -- add the line `planted/h_dflt/t.h qb::h_dflt::fwd qb::h_dflt::fwd<...the arguments with no default, every default left out...>`", )),
            ('a line that names no such template fails: stale', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_stale.txt")], 1,
             ("h_dflt_stale.txt:4: `planted/h_dflt/t.h qb::h_dflt::gone` -- no class or alias template", )),
            ('a class template whose body holds no storage is in the set all the same: unlisted, it fails', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_trait.txt")], 1,
             ("class template qb::h_dflt::tag_only carries a default template argument, and h_dflt_trait.txt does not list it", )),
            ('a line of another header for a template of the set: not listed, and stale', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_hidden.txt")], 1,
             ("class template qb::h_dflt::fwd carries a default template argument", "h_dflt_hidden.txt:3: `planted/h_other/t.h qb::h_dflt::fwd` -- no class or alias template")),
            ('a use that writes a defaulted argument is refused: it leaves every default out', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_written.txt")], 1,
             ("h_dflt_written.txt:1: `qb::h_dflt::ring<int,4>` writes 2 argument(s) of `qb::h_dflt::ring`, which has 2 parameter(s), 1 with a default", )),
            ("a use that names another template than its line's is refused", [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_other.txt")], 1,
             ("h_dflt_other.txt:1: `qb::h_dflt::tag_only<int>` names `qb::h_dflt::tag_only`, not the line's `qb::h_dflt::ring`", )),
            ("a use that does not compile is the uses' failure, said as such", [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_bad.txt")], 1,
             ("not the uses the census wrote from --default-arguments", "a line's use does not compile")),
            ('a line without its use is refused, by the grammar', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_nouse.txt")], 1,
             ("h_dflt_nouse.txt:1: not `<header> <qualified name> <use> [<fact of the floors key> ...]`", )),
            ('a line whose use is a fact of the floors key is refused, by the grammar: the use comes first', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dflt_fact.txt")], 1,
             ("h_dflt_fact.txt:1: not `<header> <qualified name> <use> [<fact of the floors key> ...]`", )),
            ('a second line for one template is refused, by its line', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dflt_twice.txt")], 1,
             ("h_dflt_twice.txt:2: a second line for `qb::h_dflt::ring`", )),
            ('two class templates of one qualified name with a default argument cannot be told apart by a line', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt2", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt2_list.txt")], 1,
             ("`qb::h_dflt2::outer::inner`: 2 class templates of one qualified name carry a default template argument (planted/h_dflt2/t.h:18, planted/h_dflt2/t.h:25) -- a line of the list cannot say which; rename one", Absent("h_dflt2_list.txt:1: `planted/h_dflt2/t.h qb::h_dflt2::outer::inner` -- no class"))),
            ('two member templates of one qualified name, ONE with a default: one template of the set, its use held', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflt3", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt3_list.txt")], 0,
             ("OK -- ", "default arguments: 1 class template(s) and 0 alias template(s)", Absent("cannot say which"))),
            ('a default that follows the mode -- of a type, of a value, depending on an earlier parameter, of a member template, of an alias template -- fails the run, each named with the two specializations it names', [
                compiler, "--include-root", inc, "--tree", "planted/h_dprem", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dprem_list.txt")], 1,
             ("h_dprem_list.txt:1: `qb::h_dprem::by_type<int>` -- what it names, `qb::h_dprem::by_type` with every default left out, is not the same in every mode", "h_dprem_list.txt:2: `qb::h_dprem::by_value<int>` -- what it names", "h_dprem_list.txt:3: `qb::h_dprem::by_dep<int>` -- what it names", "h_dprem_list.txt:4: `qb::h_dprem::holder<int>::inner<int>` -- what it names", "h_dprem_list.txt:5: `qb::h_dprem::by_alias<int>` -- what it names", "in release,Os", "1 function template(s) carry one, not held")),
            ("class and alias templates with a default are the list's set, a line whose facts do not hold not judged: it passes, saying the line", [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_list.txt"), "--", '-UQB_HAS_SSL'], 0,
             ("OK -- ", "and 2 alias template(s) of the tree carry a default template argument", "1 line(s) not judged in this configuration", "their facts not its own: line 4 (ssl=ON)")),
            ('a line whose facts hold is judged as any line: it passes, every line judged', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_list.txt"), "--", '-DQB_HAS_SSL'], 0,
             ("OK -- ", "and 3 alias template(s) of the tree carry", "every line judged here")),
            ('an alias template with a default the list does not hold fails, named, with the line to add', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_missing.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("planted/h_dfla/t.h:20: alias template qb::h_dfla::ring_of carries a default template argument, and h_dfla_missing.txt does not list it -- add the line `planted/h_dfla/t.h qb::h_dfla::ring_of qb::h_dfla::ring_of<...the arguments with no default, every default left out...>`", )),
            ('an alias template of a trait (no storage) is listed all the same: unlisted, it fails', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_trait.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("alias template qb::h_dfla::trait_of carries a default template argument, and h_dfla_trait.txt does not list it", )),
            ('a line that names no alias template fails: stale', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_stale.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("h_dfla_stale.txt:5: `planted/h_dfla/t.h qb::h_dfla::gone_of` -- no class or alias template", )),
            ("a template declared under a feature, its line with no fact: judged where the feature is off, its use does not compile there, said by the list's line", [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_plain.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("a line's use does not compile", "h_dfla_plain.txt:4: the use `qb::h_dfla::secure_of<int>`:", "secure_of")),
            ('a template declared under a feature, no line for it: not listed where the feature is on', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_nossl.txt"), "--", '-DQB_HAS_SSL'], 1,
             ("alias template qb::h_dfla::secure_of carries a default template argument, and h_dfla_nossl.txt does not list it", )),
            ('a line whose facts do not hold, its template declared all the same: not listed here, named', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_negative.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("alias template qb::h_dfla::ring_of carries a default template argument here, and its line h_dfla_negative.txt:2 holds only where `ssl=ON`", "the template is declared where its line is not judged")),
            ('a line whose facts hold, its template absent: stale, its facts said', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_absent.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("h_dfla_absent.txt:4: `planted/h_dfla/t.h qb::h_dfla::secure_of` -- no class or alias template", "(its facts, `ssl=OFF`, hold here)")),
            ('a token that is no fact of the floors key is refused by name', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_unknown.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("h_dfla_unknown.txt:4: `tls=ON` is no fact of the floors key", )),
            ('a fact written twice is refused', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_twice.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("h_dfla_twice.txt:4: the fact `ssl=ON` written twice", )),
            ('two facts of one field cannot both hold: refused', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_both.txt"), "--", '-UQB_HAS_SSL'], 1,
             ("h_dfla_both.txt:4: `ssl=ON` and `ssl=OFF` cannot both hold", )),
            ("a line's facts, the standard's and a field's, all hold: the line is judged", [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla_std.txt"), "--", '-DQB_HAS_SSL', '-std=c++20'], 0,
             ("OK -- ", "and 3 alias template(s) of the tree carry", "every line judged here")),
            ('two alias templates of one qualified name with a default argument cannot be told apart by a line', [
                compiler, "--include-root", inc, "--tree", "planted/h_dfla2", "--floor", "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dfla2_list.txt")], 1,
             ("`qb::h_dfla2::outer::inner`: 2 alias templates of one qualified name carry a default template argument (planted/h_dfla2/t.h:18, planted/h_dfla2/t.h:24) -- a line of the list cannot say which; rename one", Absent("h_dfla2_list.txt:1: `planted/h_dfla2/t.h qb::h_dfla2::outer::inner` -- no class"))),
            ("the canary's alias and variable templates with a default not read as such: the run fails by the canary", [
                stubs.get("ast_hide_defaulted", compiler), "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--", '-UQB_HAS_SSL'], 1,
             ("::alias_defaulted` not read as an alias template with a default template argument", "::variable_defaulted` not read as a variable template with a default template argument")),
            ("the canary's use, its default following the mode, not read: the run fails by the canary", [
                stubs.get("ast_hide_use", compiler), "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1", "--body-floor", "1", "--", '-UQB_HAS_SSL'], 1,
             ("the canary's use of `", "::default_follows<int>`, whose default follows NDEBUG, read as", "::default_follows_alias<int>`, whose default follows NDEBUG, read as", "not read as expected")),
            ('a variable template with a default template argument is refused, named', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflv", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/h_dflv/t.h:16: variable template qb::h_dflv::width_of carries a default template argument: say how it is held before it is written", )),
            ('a run given no list of defaults says that it holds none', [
                compiler, "--include-root", inc, "--tree", "planted/h_dflv", "--floor", "1", "--body-floor", "1"], 1,
             ("default arguments: NOT held -- the run was given no list (--default-arguments)", )),
            ("a character literal in a lambda in a type, its quote escaped: a sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/g_char", "--floor", "1", "--body-floor", "1", "--",
                "-std=c++20"], 0, ("OK -- ", )),
            ("a string printed on two lines, a double-quoted continuation: joined, a sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/g_dq", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", Absent(", 0 of them continuing a string"))),
            ("a continuation at column 0: joined as any, a sound tree passes", [
                stubs.get("ast_col0", compiler), "--include-root", inc, "--tree", "planted/g_dq", "--floor", "1",
                "--body-floor", "1", "--", "-std=c++20"], 0, ("OK -- ", Absent(", 0 of them continuing a string"))),
            ("an attribute's string whose second line begins `Dumping `: no block's head where no block begins -- the "
             "string joined, the class's members read, its body judged", [
                compiler, "--include-root", inc, "--tree", "planted/g_dhead", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_dhead/t.h:", "class template qb::g_dhead::holder holds a data member; no record is made from "
                                      "it")),
            ("an attribute's string whose second line begins as a node's line (a flag in backticks): no node's line "
             "where the dump's tree cannot hold one -- refused, by the grammar", [
                compiler, "--include-root", inc, "--tree", "planted/g_dnode", "--floor", "1", "--body-floor", "1"], 1,
             ("is not read as expected: its line ", "`-DQB_LEGACY_API` restores it",
              "the `DeprecatedAttr` of planted/g_dnode/t.h:", "write that string on one line")),
            ("an attribute's string on a function of namespace qb whose second line begins as a node's line: refused "
             "by the tree's marks -- no sibling after a last child, no `|` its parent did not print", [
                compiler, "--include-root", inc, "--tree", "planted/g_dsib", "--floor", "1", "--body-floor", "1"], 1,
             ("is not read as expected: its line ", "its tree does not continue",
              "write that string on one line")),
            ("a flag in backticks two levels and more below the attribute whose string holds it: refused by the depth "
             "of clang's tree", [
                compiler, "--include-root", inc, "--tree", "planted/g_ddeep", "--floor", "1", "--body-floor", "1"], 1,
             ("level(s) below the node's line above it, where the dump prints a child one level down",
              "the `DeprecatedAttr` of planted/g_ddeep/t.h:")),
            ("two lines of an attribute's string read as nodes before the line refused: the words, on one line, name "
             "the attribute", [
                compiler, "--include-root", inc, "--tree", "planted/g_dbar", "--floor", "1", "--body-floor", "1"], 1,
             ("is not read as expected: its line ", "-- the `DeprecatedAttr` of planted/g_dbar/t.h:",
              "write that string on one line")),
            ("a one-line string with one escaped quote last in a filtered block: the next block's head read as one "
             "after the blank line, a sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/g_dlast", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ",)),
            ("a quote clang prints raw ends a string early: the line after it is no node's and continues none, refused "
             "by the grammar, by its number", [
                compiler, "--include-root", inc, "--tree", "planted/g_dqraw", "--floor", "1", "--body-floor", "1"], 1,
             ("is not read as expected: its line ", "is no node's line and continues no quoted text of the line above "
                                                    "-- 'use the other one", "the `DeprecatedAttr` of planted/g_dqraw/t.h:",
              "write that string without the escaped quote, or on one line")),
            ('a member class of a local class of a function with a parameter: placed by its name as its compiler prints it -- '
             'by the print this compiler makes, said (its whole name: the names compared; its local names: the case '
             'holds the placing alone)', [
                compiler, "--include-root", inc, "--tree", "planted/ln_param", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", LOCAL_FORM_SAID[form])),
            ('a member class of a local class of a lambda a variable holds: placed -- '
             'by the print this compiler makes, said (its whole name: the names compared; its local names: the case '
             'holds the placing alone)', [
                compiler, "--include-root", inc, "--tree", "planted/ln_lambda", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", LOCAL_FORM_SAID[form])),
            ('a member class of a local class of a lambda in a function: placed -- '
             'by the print this compiler makes, said (its whole name: the names compared; its local names: the case '
             'holds the placing alone)', [
                compiler, "--include-root", inc, "--tree", "planted/ln_lambda_fn", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", LOCAL_FORM_SAID[form])),
            ('a member class of a local class of a function in an inline namespace: placed -- '
             'by the print this compiler makes, said (its whole name: the names compared; its local names: the case '
             'holds the placing alone)', [
                compiler, "--include-root", inc, "--tree", "planted/ln_inline", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", LOCAL_FORM_SAID[form])),
            ("an explicit specialization of a class template whose name ends in `operator`: placed by its name, a "
             "sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/h_opx", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED")),
            ('a member class of a local class of an operator whose name holds `<`, and of one whose name holds `>`: each placed by its own -- '
             'by the print this compiler makes, said (its whole name: the names compared; its local names: the case '
             'holds the placing alone)', [
                compiler, "--include-root", inc, "--tree", "planted/ln_op", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "0 UNPLACED", LOCAL_FORM_SAID[form])),
            ("a local class in a member function of a local class: the use to add is a call of its function, that "
             "member calling the generic lambda", [
                compiler, "--include-root", inc, "--tree", "planted/h_locgen", "--floor", "1", "--body-floor", "1", "--",
                "-std=c++20"], 1,
             ("add to the instantiation header a call of `qb::h_locgen::f<...>`, in an inline function", "its local "
              "class's member `run`, which no use outside it can name, must itself call the generic lambda that holds "
              "it", Absent("`qb::h_locgen::f<...>::run`"))),
            ("a local class of a friend defined in a class template: the use to add is a call its argument finds", [
                compiler, "--include-root", inc, "--tree", "planted/h_friend", "--floor", "1", "--body-floor", "1"], 1,
             ("add to the instantiation header a call `probe(...)`, in an inline function, with an argument of "
              "`qb::h_friend::outer<...>`", Absent("`qb::h_friend::probe`"))),
            ("a template with a parameter pack and a default is refused: how many arguments leave the defaults out "
             "cannot be told", [
                compiler, "--include-root", inc, "--tree", "planted/h_dpack", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dpack_list.txt")], 1,
             ("h_dpack_list.txt:1: `qb::h_dpack::packed<int>` -- `qb::h_dpack::packed` has a parameter pack",)),
            ("a template parameter named outside ASCII is refused, the words saying what was met and what to write", [
                compiler, "--include-root", inc, "--tree", "planted/h_putf8", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_putf8_list.txt")], 1,
             ("h_putf8_list.txt:1: `qb::h_putf8::p_utf8<int>` -- a template parameter of `qb::h_putf8::p_utf8` has a "
              "name of another character than an ASCII letter, digit or `_`", "name that parameter in ASCII")),
            ("a template parameter named in ASCII but for a later letter is refused the same way: the name is read "
             "ASCII-only, every letter of it", [
                compiler, "--include-root", inc, "--tree", "planted/h_putf8b", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_putf8b_list.txt")], 1,
             ("h_putf8b_list.txt:1: `qb::h_putf8b::p_utf8b<int>` -- a template parameter of `qb::h_putf8b::p_utf8b` "
              "has a name of another character than an ASCII letter, digit or `_`", "name that parameter in ASCII")),
            ("a template parameter whose node does not end with its depth and its index: whether it is a pack is "
             "not read, and the canary says so", [
                stubs.get("ast_parm_unread", compiler), "--include-root", inc, "--tree", "planted/h_dflt", "--floor",
                "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dflt_list.txt")], 1,
             ("::pack_value`, a template of three parameters, one defaulted, the last a pack, read as ",
              "a pack unknown", "not read as expected")),
            ("a template with a pack of values or of templates and a default is refused by that reason, whichever "
             "arguments its use writes", [
                compiler, "--include-root", inc, "--tree", "planted/h_dpackn", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dpackn_left.txt")], 1,
             ("h_dpackn_left.txt:1: `qb::h_dpackn::packed_n<>` -- `qb::h_dpackn::packed_n` has a parameter pack: how "
              "many arguments leave every default out cannot be told", "h_dpackn_left.txt:2: "
              "`qb::h_dpackn::packed_tt<int>` -- `qb::h_dpackn::packed_tt` has a parameter pack",
              Absent("without one and leaves every default out"))),
            ("a template with a pack of values or of templates, its use writing the default: refused by that reason", [
                compiler, "--include-root", inc, "--tree", "planted/h_dpackn", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dpackn_written.txt")], 1,
             ("h_dpackn_written.txt:1: `qb::h_dpackn::packed_n<int>` -- `qb::h_dpackn::packed_n` has a parameter "
              "pack", "h_dpackn_written.txt:2: `qb::h_dpackn::packed_tt<int,int>` -- `qb::h_dpackn::packed_tt` has a "
              "parameter pack")),
            ("a use the census did not read is no use compared: the run says so", [
                stubs.get("ast_hide_tree_use", compiler), "--include-root", inc, "--tree", "planted/h_dpack", "--floor",
                "1", "--body-floor", "1", "--default-arguments", os.path.join(inc, "planted/h_dpack_list.txt")], 1,
             ("h_dpack_list.txt:1: `qb::h_dpack::packed<int>` -- the census did not read the use in the release,",
              Absent("has a parameter pack"))),
            ("a class template outside the namespace the filtered dumps hold: its use is not read there, refused", [
                compiler, "--include-root", inc, "--tree", "planted/h_dside", "--floor", "1", "--body-floor", "1",
                "--namespace", "qb", "--default-arguments", os.path.join(inc, "planted/h_dside_list.txt")], 1,
             ("h_dside_list.txt:1: `other_side::side<int>` -- the census did not read the use in the plain,",
              "what it names cannot be compared")),
            ("a default that follows the mode and resolves to a template-id -- a size, a boolean, one of two "
             "specializations, an alias seen through --, to a template template argument, or past a use's `':'`: "
             "each line named with the two specializations its use names", [
                compiler, "--include-root", inc, "--tree", "planted/h_dtid", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dtid_list.txt")], 1,
             ("h_dtid_list.txt:1: `qb::h_dtid::ring<int>` -- what it names", "h_dtid_list.txt:2: "
              "`qb::h_dtid::conn<int>` -- what it names", "h_dtid_list.txt:3: `qb::h_dtid::keeps<int>` -- what it "
              "names", "h_dtid_list.txt:4: `qb::h_dtid::ring_of<int>` -- what it names", "h_dtid_list.txt:5: "
              "`qb::h_dtid::via<int>` -- what it names", "h_dtid_list.txt:6: `qb::h_dtid::delimited<int,':'>` -- what "
              "it names", "is not the same in every mode", "in release,Os;", "-- 6 named another specialization",
              "struct qb::h_dtid::ring<int> -- of a project namespace")),
            ("an alias template of the tree naming a template of a namespace the filtered dumps do not hold, its "
             "default following the mode: its line named", [
                compiler, "--include-root", inc, "--tree", "planted/h_dalias", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dalias_list.txt")], 1,
             ("h_dalias_list.txt:1: `qb::h_dalias::target_of<int>` -- what it names, `qb::h_dalias::target_of` with "
              "every default left out, is not the same in every mode", "-- 1 named another specialization",
              Absent("differ between build modes"))),
            ("the function templates of the tree with a default are counted once each: never a specialization's copy, "
             "never a guide the compiler makes", [
                compiler, "--include-root", inc, "--tree", "planted/h_dfn", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dfn_list.txt"), "--", "-std=c++20"], 0,
             ("OK -- ", "; 2 function template(s) carry one, not held")),
            ("defaults whose name is one in every mode while what they hold follows it -- an alias template as a "
             "template template argument, a reference, a function pointer, a policy's member, a named functor, a "
             "closure named through a variable --: each use laid out, its record named differing", [
                compiler, "--include-root", inc, "--tree", "planted/h_lay", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_lay_list.txt"), "--", "-std=c++20"], 1,
             ("6 record(s) differ between build modes", "struct qb::h_lay::holder<int> -- of a project namespace",
              "struct qb::h_lay::ring<int> -- of a project namespace", "struct qb::h_lay::fring<int> -- of a project "
              "namespace", "struct qb::h_lay::pring<int> -- of a project namespace", "struct qb::h_lay::lam<int> -- "
              "of a project namespace", "struct qb::h_lay::lring<int> -- of a project namespace",
              "7 use(s) the run wrote from its lines", "7 laid out in every mode",
              "-- 0 named another specialization in some mode")),
            ("the same tree with no list: no use lays its defaults out, and the run passes saying the defaults are not "
             "held", [
                compiler, "--include-root", inc, "--tree", "planted/h_lay", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "default arguments: NOT held")),
            ("a limit, stated: a record the default shapes that the use reaches only through a container or a member "
             "template is not laid out -- the run passes while the element and the member template follow NDEBUG", [
                compiler, "--include-root", inc, "--tree", "planted/l_q1d", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/l_q1d_list.txt")], 0,
             ("OK -- ", "2 laid out in every mode")),
            ("a limit, stated: a member class held by pointer, an enumeration a use names and a function template's "
             "default are not laid out -- the run passes while each follows NDEBUG", [
                compiler, "--include-root", inc, "--tree", "planted/l_q1b", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/l_q1b_list.txt")], 0,
             ("OK -- ", "1 laid out in every mode", "1 function template(s) carry one, not held")),
            ("a class template with no definition for its default, its line ending with the word: incomplete in every "
             "mode, counted, its name compared -- a partial specialization for another tag beside it", [
                compiler, "--include-root", inc, "--tree", "planted/h_dtag", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dtag_word.txt")], 0,
             ("OK -- ", "1 incomplete in every mode by their line's word (`incomplete`)", "2 compared in the 7 modes")),
            ("the same with an explicit specialization for another tag: counted", [
                compiler, "--include-root", inc, "--tree", "planted/h_dtagx", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dtagx_word.txt")], 0,
             ("OK -- ", "1 incomplete in every mode by their line's word (`incomplete`)")),
            ("the same line without the word: refused, the word named", [
                compiler, "--include-root", inc, "--tree", "planted/h_dtag", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dtag_list.txt")], 1,
             ("h_dtag_list.txt:1: `qb::h_dtag::codec<int>` -- " + USES_INCOMPLETE,)),
            ("the word on a use complete in every mode: refused", [
                compiler, "--include-root", inc, "--tree", "planted/h_dtag", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dtag_wrong.txt")], 1,
             ("h_dtag_wrong.txt:2: `qb::h_dtag::pair_t<int>` -- the line ends with `incomplete`, and the use is no "
              "incomplete class in the release,", Absent("h_dtag_wrong.txt:1:"))),
            ("an alias whose use is an array of a class, its default's policy following the mode: the element laid "
             "out, its record named", [
                compiler, "--include-root", inc, "--tree", "planted/h_arr", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_arr_list.txt")], 1,
             ("struct qb::h_arr::cell<int, struct qb::h_arr::policy> -- of a project namespace",
              "1 laid out in every mode")),
            ("the same array with a fixed policy: the element laid out and the same in every mode", [
                compiler, "--include-root", inc, "--tree", "planted/h_arrf", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_arrf_list.txt")], 0,
             ("OK -- ", "1 laid out in every mode")),
            ("a class template defined for some arguments, its listed use selecting no definition: refused by its "
             "line, saying what to list", [
                compiler, "--include-root", inc, "--tree", "planted/h_dsel", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dsel_list.txt")], 1,
             ("h_dsel_list.txt:1: `qb::h_dsel::sel<int>` -- " + USES_INCOMPLETE,)),
            ("alias templates that name no class -- a function type, a pointer -- are compared by their names, nothing "
             "laid out: a sound tree passes", [
                compiler, "--include-root", inc, "--tree", "planted/h_dnoc", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dnoc_list.txt")], 0,
             ("OK -- ", "2 use(s) the run wrote from its lines", "0 laid out in every mode", "2 compared in the 7 modes")),
            ("a default whose type is a closure is refused, by its line: one name whatever the closure does", [
                compiler, "--include-root", inc, "--tree", "planted/h_dlam", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dlam_list.txt"), "--", "-std=c++20"], 1,
             ("h_dlam_list.txt:1: `qb::h_dlam::lam<int>` -- a default template argument of `qb::h_dlam::lam` holds a "
              "closure (planted/h_dlam/t.h:", "write that default as a named type or a value",
              Absent("`qb::h_dlam::plain_ring<int>` -- a default template argument"))),
            ("the uses' names read as one, where the canary's defaults follow the mode: the run fails by the canary", [
                stubs.get("json_one_name", compiler), "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1",
                "--body-floor", "1", "--", '-UQB_HAS_SSL'], 1,
             ("the canary's use of `", "::default_follows<int>`, whose default follows NDEBUG, read as",
              "::default_follows_alias<int>`, whose default follows NDEBUG, read as", "not read as expected")),
            ("two names of one use's specialization in a mode: the use is not read, and the run fails by the canary", [
                stubs.get("json_two_names", compiler), "--include-root", inc, "--tree", "planted/h_dfla", "--floor",
                "1", "--body-floor", "1", "--", '-UQB_HAS_SSL'], 1,
             ("the canary's use of `", "::default_follows<int>`, whose default follows NDEBUG, read as",
              "no one name", "not read as expected")),
            ("a function template's node begun at its template head's line: where the canary's local class's digest "
             "begins is not where it must, and the run fails by the canary", [
                stubs.get("ast_fn_begin", compiler), "--include-root", inc, "--tree", "planted/g_local", "--floor",
                "1", "--body-floor", "1", "--not-laid-out", os.path.join(inc, "planted/g_local_list.txt")], 1,
             ("the first line of `", "::local_in()`'s declaration read at abi-layout-canary.h:",
              "the digest of a local class's lines cannot be trusted", "not read as expected")),
            ("a declaration of another kind in the JSON dump of the uses fails the run, by its kind", [
                stubs.get("json_stray", compiler), "--include-root", inc, "--tree", "planted/h_dfla", "--floor", "1",
                "--body-floor", "1", "--", '-UQB_HAS_SSL'], 1,
             ("mode's JSON dump of the uses holds a VarDecl where the uses' function templates are dumped",)),
            ("two bodies of one text and one name: the entry's line tells which it excuses, the other judged", [
                compiler, "--include-root", inc, "--tree", "planted/h_nlo2", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nlo2_list.txt")], 1,
             ("planted/h_nlo2/t.h:32: local class qb::h_nlo2::outer::f()::loc holds a data member; no record is made "
              "from it", Absent("planted/h_nlo2/t.h:23: local class"), "1 listed as no record can be made from them")),
            ("an entry written for a local class behind a condition that discards it: the condition changed so that a "
             "record can be made, the entry no longer holds -- its digest holds its function's lines from the first", [
                compiler, "--include-root", inc, "--tree", "planted/h_nloctx", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nloctx_list.txt")], 1,
             ("planted/h_nloctx/t.h:23: the list of bodies not laid out names qb::h_nloctx::f()::loc with the digest ",
              "no body of that name holding storage has it now")),
            ("the same entry on the body it was written for: excused", [
                compiler, "--include-root", inc, "--tree", "planted/h_nloctx_was", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nloctx_was_list.txt")], 0,
             ("OK -- ", "1 listed as no record can be made from them")),
            ("two bodies of one text and one name, the entry's line neither: refused, naming none as its", [
                compiler, "--include-root", inc, "--tree", "planted/h_nlo2", "--floor", "1", "--body-floor", "1",
                "--not-laid-out", os.path.join(inc, "planted/h_nlo2_off_list.txt")], 1,
             ("planted/h_nlo2/t.h:3: the list of bodies not laid out names qb::h_nlo2::outer::f()::loc with the "
              "digest ",
              "several of its text do, none at its line")),
            ("the canary's body read with a range that ends on its first line: the digest of a body's lines cannot "
             "be trusted, and the run fails by the canary", [
                stubs.get("ast_short_range", compiler), "--include-root", inc, "--tree", "planted/g_local", "--floor",
                "1", "--body-floor", "1", "--not-laid-out", os.path.join(inc, "planted/g_local_list.txt")], 1,
             ("::nested::held`'s definition read at abi-layout-canary.h:", "the digest of a body's lines cannot be "
              "trusted", "not read as expected")),
            ("--default-arguments without the census is a usage error", [
                compiler, "--header", "planted/clean.h", "--floor", "1", "--default-arguments", "x.txt"], 2,
             "--default-arguments needs --body-floor"),
            ("a body every token of which an excluded header's macro writes has no place of the tree: not listed", [
                compiler, "--include-root", inc, "--tree", "planted/h_macx", "--exclude", "h_macx/m\\.h$", "--floor",
                "1"] + (["--body-floor", "1"]), 0, ("OK -- ", "0 UNPLACED")),
            ("a body of the global namespace is read in the whole dump", [
                compiler, "--include-root", inc, "--tree", "planted/g_global", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/g_global/t.h:16: class template g_global_holder holds a data member; no record is made from it "
              "-- add to the instantiation header `sizeof(g_global_holder<...>)`",)),
            ("a stub of any namespace keys the rule: its polymorphic specialization not "
             "whole fails", [compiler, "--include-root", inc, "--tree", "planted/b3", "--floor", "1", "--body-floor", "1",
                          "--instantiations", os.path.join(inc, "planted/b3_inst_elsewhere.h")], 1,
             ("qb::b3::dyn<planted_b3_elsewhere::stub> (planted/b3/t.h:7): a specialization keyed by a stub of the "
              "instantiation header has a virtual function and is not instantiated whole",)),
            ("no mode's dump whole: the canary's bodies outside the first namespace are not read, the run fails", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor", "1",
                "--whole-mode", "none", "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 1,
             ("is not read as expected (", "nothing in place of the class template `abi_layout_canary_global`",
              "): the census cannot be trusted")),
            ("a body of a header first entered through another spelling of its path is the "
             "tree's", [compiler, "--include-root", inc, "--tree", "planted/g_spell", "--floor", "1",
                          "--body-floor", "1"], 1,
             ("planted/g_spell/b.h:16: class template qb::g_spell::spelled holds a data member; no record is made "
              "from it",)),
            ("a tree's macros named like the canary's words leave the canary read exactly", [
                compiler, "--include-root", inc, "--tree", "planted/g_macros", "--floor", "1", "--body-floor", "1"], 0,
             ("OK -- ", "canary: the census read its ")),
            ("a record a tree defines in the canary's namespace is refused by its name", [
                compiler, "--include-root", inc, "--tree", "planted/g_intrude", "--floor", "1", "--body-floor", "1"], 1,
             ("the tree defines `qb::abi_layout_canary::intruder` at planted/g_intrude/t.h:11 in the canary's "
              "namespace, the script's own",)),
            ("laid out by the instantiation header, every body passes, and the bodies are counted", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor", "5",
                "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 0,
             ("OK -- ", "8 bodies of the tree's templates laid out", "8 hold storage in some mode",
              "7 AST dump(s) read, each removed once read",
              "8 laid out in every mode they are defined in (floor 5)")),
            ("a body floor not met fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor", "9",
                "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 1,
             ("8 body(ies) of the tree's templates laid out in every mode, under the body floor of 9",)),
            ("a body laid out in some modes only is named for the others", [
                compiler, "--include-root", inc, "--tree", "planted/b4", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/b4_inst.h")], 1,
             ("planted/b4/t.h:7: class template qb::b4::some holds a data member; no record is made from it in the "
              "%s mode(s)" % ",".join(with_ndebug),)),
            ("a body whose storage a mode alone declares needs a layout", [
                compiler, "--include-root", inc, "--tree", "planted/b2", "--floor", "1", "--body-floor", "1"], 1,
             ("planted/b2/t.h:7: class template qb::b2::debug_only holds a data member; no record is made from it",)),
            ("laid out, it is named as differing", [
                compiler, "--include-root", inc, "--tree", "planted/b2", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/b2_inst.h")], 1,
             ("struct qb::b2::debug_only<int> -- " + OWN,)),
            ("a specialization of a stub with a virtual function, not instantiated whole, fails the run", [
                compiler, "--include-root", inc, "--tree", "planted/b3", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/b3_inst.h")], 1,
             ("qb::b3::dyn<qb_planted_b3::stub> (planted/b3/t.h:7): a specialization keyed by a stub of the "
              "instantiation header has a virtual function and is not instantiated whole",)),
            ("a polymorphic member class of a specialization keyed by a stub, not instantiated whole, "
             "fails the run", [compiler, "--include-root", inc, "--tree", "planted/b6", "--floor", "1",
                                        "--body-floor", "1", "--instantiations", os.path.join(inc, "planted/b6_inst.h")],
             1, ("qb::b6::outer<qb_planted_b6::stub>::inner (planted/b6/t.h:8): a specialization keyed by a stub of "
                 "the instantiation header has a virtual function and is not instantiated whole",)),
            ("the member class instantiated whole, it passes", [
                compiler, "--include-root", inc, "--tree", "planted/b6", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/b6_inst_whole.h")], 0, "OK -- "),
            ("instantiated whole, it passes", [
                compiler, "--include-root", inc, "--tree", "planted/b3", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/b3_inst_whole.h")], 0, "OK -- "),
            ("a use whose default does not compile for its argument -- the error at the template's line, the use a "
             "note's -- is said by the list's line, no instantiation header given", [
                compiler, "--include-root", inc, "--tree", "planted/h_dinst", "--floor", "1", "--body-floor", "1",
                "--default-arguments", os.path.join(inc, "planted/h_dinst_list.txt")], 1,
             ("a line's use does not compile -- h_dinst_list.txt:1 (`qb::h_dinst::conn<int>`)",
              "h_dinst_list.txt:1: the use `qb::h_dinst::conn<int>`: note: ", Absent("instantiation header's failure"))),
            ("the same use beside a sound instantiation header: the uses' failure, by the list's line", [
                compiler, "--include-root", inc, "--tree", "planted/h_dinst", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/h_dinst_inst.h"), "--default-arguments",
                os.path.join(inc, "planted/h_dinst_list.txt")], 1,
             ("a line's use does not compile -- h_dinst_list.txt:1 (`qb::h_dinst::conn<int>`)",
              Absent("instantiation header's failure"))),
            ("an instantiation header that does not compile, beside uses that do: its own failure", [
                compiler, "--include-root", inc, "--tree", "planted/h_dinst", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/h_dinst_inst_broken.h"), "--default-arguments",
                os.path.join(inc, "planted/h_dinst_sound.txt")], 1,
             ("the instantiation header's failure", "no_such_name", Absent("a line's use does not compile"))),
            ("an instantiation header that does not compile is said as its failure", [
                compiler, "--include-root", inc, "--tree", "planted/b3", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/b3_inst_broken.h")], 1,
             ("compiles the headers alone and not the instantiation header after them", "no_such_name")),
            ("a member no probe reaches and a floor not met are both said, the member first", [
                compiler, "--header", "planted/enum_local.h", "--floor", "1000"], 1,
             ("not probed: enum ", "under the floor of 1000")),
            ("the instantiation header lays a template out, and a width a derived constant selects there is found", [
                compiler, "--include-root", inc, "--tree", "planted/m1b", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/m1b_inst.h")], 1,
             ("struct qb::m1b::handler<struct qb_abi_reach_planted::derived_stub> -- " + OWN,)),
            ("the way out of an assert's instantiation passes", [compiler, "--header", "planted/price_assert.h",
                                                                 "--floor", "1"], 0, "OK -- "),
            ("one assert for the class, a nested record still named", [
                compiler, "--header", "planted/price_nested_one.h", "--floor", "1"], 1,
             ("struct qb::task_like<short>::promise_type -- " + ONE_MODE_SPEC,)),
            ("one assert a record named: the way out of a nested record", [
                compiler, "--header", "planted/price_nested.h", "--floor", "1"], 0, "OK -- "),
            ("sizeof of the class leaves its member initializer's closure named", [
                compiler, "--header", "planted/price_closure_type.h", "--floor", "1"], 1,
             ("qb::keyed<long>::(lambda at ", ONE_MODE_SPEC)),
            ("sizeof of the object: the way out of a closure a member initializer declares", [
                compiler, "--header", "planted/price_closure.h", "--floor", "1"], 0, "OK -- "),
            ("the way out of a function body's instantiation passes", [compiler, "--header", "planted/price_body.h",
                                                                       "--floor", "1"], 0, "OK -- "),
            ("a header entered by two spellings of its path is one place", [compiler, "--header",
                                                                            "planted/path_main.h", "--floor", "1"], 1,
             "planted/path/a.h:7:22) -- of another namespace"),
            ("a mode that does not compile fails the run", [compiler, "--header", "planted/refuse_udebug.h",
                                                            "--floor", "1"], 1,
             "the _DEBUG mode does not compile the headers"),
            ("a floor not met fails the run", [compiler, "--header", "planted/clean.h", "--floor", "3"], 1,
             "2 records of a project namespace compared in every mode, under the floor of 3"),
            ("a missing compiler fails the run", [os.path.join(tmp, "no-such-compiler"), "--header", "planted/clean.h",
                                                  "--floor", "1"], 1, "cannot run the compiler"),
            ("a tree less its exclusions passes", [compiler, "--include-root", inc, "--tree", "planted", "--exclude",
                                                   "/(refuse_|layout|arch|enum_|path|typedef_half|collide_|"
                                                   "price_nested_one|price_closure_type|qb_keyed|standin|op_local|g_|h_|"
                                                   "typedef_char8|typedef_scopes|m1|b[1234]|optimize|release_conj|op_typedef)", "--floor", "2"],
             0,
             "OK -- "),
            ("an exclusion that excludes nothing fails the run", [compiler, "--include-root", inc, "--tree", "planted",
                                                                  "--exclude", "/no_such_header", "--floor", "1"], 1,
             "an exclusion that excludes nothing"),
            # The usage errors: each refused, exit 2, saying why -- before any compile.
            ("--instantiations without --body-floor is a usage error: the census says what the header lays out", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--instantiations",
                os.path.join(inc, "planted/b1_inst.h")], 2, "--instantiations needs --body-floor"),
            ("--body-floor without --include-root is a usage error", [
                compiler, "--header", "planted/clean.h", "--floor", "1", "--body-floor", "1"], 2,
             "--body-floor needs --include-root"),
            ("--body-floor below 0 is a usage error", [
                compiler, "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor", "-1"], 2,
             "--body-floor must be at least 1"),
            ("--floor 0 is a usage error: an empty compare would pass", [
                compiler, "--header", "planted/clean.h", "--floor", "0"], 2, "--floor must be at least 1"),
            ("no --floor is a usage error", [compiler, "--header", "planted/clean.h"], 2, "--floor is required"),
            ("--tree without --include-root is a usage error", [compiler, "--tree", "planted/b1", "--floor", "1"], 2,
             "--tree needs --include-root"),
            ("nothing to compile is a usage error", [compiler, "--floor", "1"], 2, "nothing to compile"),
            ("--probe-attempts 0 is a usage error", [
                compiler, "--header", "planted/clean.h", "--floor", "1", "--probe-attempts", "0"], 2,
             "--probe-attempts must be at least 1"),
            ("--require-floors without --floors is a usage error", [
                compiler, "--header", "planted/clean.h", "--floor", "1", "--require-floors"], 2,
             "--require-floors goes with --floors"),
            ("--floors with --floor is a usage error", [
                compiler, "--header", "planted/clean.h", "--floors", "x.txt", "--floor", "1"], 2,
             "--floors gives both floors"),
            ("--not-laid-out without --body-floor is a usage error", [
                compiler, "--header", "planted/clean.h", "--floor", "1", "--not-laid-out", "x.txt"], 2,
             "--not-laid-out needs --body-floor"),
            ("--shard without --self-test is a usage error", [
                compiler, "--header", "planted/clean.h", "--floor", "1", "--shard", "1/2"], 2,
             "--shard I/N goes with --self-test"),
            ("--shard-plant without --shard is a usage error", [compiler, "--self-test", "--shard-plant", "drop:1"], 2,
             "--shard-plant goes with --shard"),
            ("a --namespace that is no namespace name is a usage error", [
                compiler, "--header", "planted/clean.h", "--floor", "1", "--namespace", "not a name"], 2,
             "is no namespace name"),
            # The shards (the registration deals the self-test to several entries): a deal planted wrong fails every
            # shard before any case runs, and so do more shards than cases.
            ("a deal that leaves a case out of every shard fails each shard, before any case runs", [
                compiler, "--self-test", "--shard", "2/4", "--shard-plant", "drop:5"], 1,
             ("self-test: FAIL -- the ", "case(s) are not dealt to the 4 shards one each: case 6 is in no shard")),
            ("a deal that gives a case to two shards fails each shard, before any case runs", [
                compiler, "--self-test", "--shard", "3/4", "--shard-plant", "twice:5"], 1,
             ("self-test: FAIL -- the ", "case 6 is in the shards ")),
            ("more shards than cases: a shard would run nothing, and each fails", [
                compiler, "--self-test", "--shard", "1/1000"], 1,
             ("self-test: FAIL -- 1000 shards for ", "a shard would run no case")),
        ] + [
            ("--shard %s is a usage error" % bad, [compiler, "--self-test", "--shard", bad], 2,
             "--shard I/N goes with --self-test, 1 <= I <= N: %r" % bad) for bad in ("0/6", "7/6", "x")
        ] + [
            ("a malformed --shard-plant is a usage error", [
                compiler, "--self-test", "--shard", "1/6", "--shard-plant", "drop:x"], 2,
             "--shard-plant goes with --shard: drop:K, twice:K or join:K"),
        ]
        if flags_file:  # qb's headers: the flags file's include directories and standard
            cases.append(("qb's own templates keyed by types a function declares hold enumerations a probe names", [
                compiler, "--header", "planted/qb_keyed_local.h", "--floor", "1"], 0, "OK -- "))
            # the one case a shard holds alone, dropped from the deal: that shard runs nothing, and every shard fails
            cases.append(("a shard left with no case fails each shard, before any case runs", [
                compiler, "--self-test", "--shard", "1/6", "--shard-plant",
                "drop:%d" % (len(READ_CASES) + len(cases) - 1)], 1, ("runs no case",)))
            cases.append(("a deal that gives the case compiling qb's headers a shard with another fails each shard", [
                compiler, "--self-test", "--shard", "1/4", "--shard-plant", "join:5"], 1,
                ("compiles qb's own headers and shares shard 4/4 with 1 other case(s): such a case takes a shard "
                 "alone",)))
        if sys.platform == "darwin":  # two architectures: Apple's driver only
            cases.append(("each architecture is compared, the second one too", [
                compiler, "--header", "planted/arch.h", "--floor", "1", "--", "-arch", "arm64", "-arch", "x86_64"], 1,
                "-arch x86_64: FAIL -- 1 record(s) differ"))
        if stubs:
            cases += [
                ("a compiler without the dump skips", [stubs["refuses"], "--header", "planted/clean.h", "--floor", "1"],
                 SKIP_STATUS, "SKIPPED -- the compiler does not take -Xclang -fdump-record-layouts-complete"),
                ("a compiler that prints no layout fails the run", [stubs["silent"], "--header", "planted/clean.h",
                                                                    "--floor", "1"], 1, "printed no layout"),
                ("a compiler that does not define a mode's macros fails the run, before any compare", [
                    stubs["deaf"], "--header", "planted/clean.h", "--floor", "1"], 1,
                 "the compiler does not define the build-mode macros each mode asks for (-dM -E): release: NDEBUG "
                 "not defined"),
                ("Apple clang's dumper crash, its signal line: its clean compare skips, the census said not run", [
                    stubs["ast_signal_apple"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1"], SKIP_STATUS,
                 ("census: NOT RUN -- ", "AST dumper crashed in the release mode (" + APPLE_SIGNAL,
                  "SKIPPED -- the compare found no difference", "The census runs with LLVM clang 22 or later")),
                ("Apple clang's dumper crash, its Segmentation fault line: the same skip", [
                    stubs["ast_segv_apple"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1"], SKIP_STATUS, ("AST dumper crashed in the release mode (" + APPLE_SEGV,)),
                ("another compiler's dying AST compile fails the run, saying what it said", [
                    stubs["ast_crash_llvm"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1"], 1,
                 ("the release mode's compile with the AST dump died (exit status 1) where its layouts alone compile: ",
                  "(" + LLVM_VERSION + ") said `PLEASE submit a bug report",
                  "the skip is Apple clang's dumper crash alone")),
                ("the host's compiler behind the crash stand-in: Apple clang skips, any other fails", [
                    stubs["ast_crash"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor",
                    "1"], SKIP_STATUS if apple_host else 1,
                 "census: NOT RUN -- " if apple_host else "the skip is Apple clang's dumper crash alone"),
                ("no room for a dump fails the run on Apple clang too, saying no room", [
                    stubs["ast_noroom_apple"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1"], 1,
                 ("no room for the release mode's AST dump in ", WRITE_FAILED % os.strerror(errno.ENOSPC),
                  Absent("SKIPPED"), Absent("crashed"))),
                ("no room under clang 22's bug-report banner and stack dump: no room, never the dumper's crash", [
                    stubs["ast_noroom_llvm"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1"], 1,
                 ("no room for the release mode's AST dump in ", Absent("crashed"))),
                ("a dump that cannot be written for another reason says the compiler's words", [
                    stubs["ast_unwritten"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1"], 1,
                 ("the compiler could not write the release mode's AST dump in ", WRITE_FAILED % "Broken pipe")),
                ("a real write that fails (a file size limit) fails the run, saying no room", [
                    stubs["ast_full"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor",
                    "1"], 1, ("no room for the ", "mode's AST dump in ", os.strerror(errno.EFBIG))),
                ("an AST printed as clang 23 prints it: every body named as ever, its line to add too", [
                    stubs["ast_flags"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor",
                    "1"], 1, ("planted/b1/t.h:7: class template qb::b1::prim holds a data member",
                              "`template struct qb::b1::prim<...>::inner;`",
                              "planted/b1/t.h:28: class template qb::b1::v2::versioned holds a data member",
                              "`sizeof(qb::b1::v2::versioned<...>)`")),
                ("an AST printed as clang 23 prints it: a body of an anonymous namespace named as ever", [
                    stubs["ast_flags"], "--include-root", inc, "--tree", "planted/b5", "--floor", "1", "--body-floor",
                    "1"], 1, ("planted/b5/t.h:5: class template qb::b5::hidden holds a data member",
                              "`sizeof(qb::b5::hidden<...>)`")),
                ("an AST printed as clang 23 prints it: a stub's polymorphic specialization not whole still fails", [
                    stubs["ast_flags"], "--include-root", inc, "--tree", "planted/b3", "--floor", "1", "--body-floor",
                    "1", "--instantiations", os.path.join(inc, "planted/b3_inst_named.h")], 1,
                 ("qb::b3::dyn<qb_planted_b3::stub> (planted/b3/t.h:7): a specialization keyed by a stub of the "
                  "instantiation header has a virtual function and is not instantiated whole",)),
                ("an AST with a word no clang prints before a record's name: the canary is misread, the run fails "
                 "by it", [
                    stubs["ast_novel"], "--include-root", inc, "--tree", "planted/b3", "--floor", "1", "--body-floor",
                    "1", "--instantiations", os.path.join(inc, "planted/b3_inst_named.h")], 1,
                 ("is not read as expected (", "::moonlit` read in place of the stubs ",
                  "the name `qb::abi_layout_canary::nested::moonlit` in place of `qb::abi_layout_canary::nested::held` "
                  "at abi-layout-canary.h:", " more): the census cannot be trusted")),
                ("an AST with a word no clang prints before a name: a tree laid out whole fails all the same", [
                    stubs["ast_novel"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor",
                    "5", "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 1,
                 ("is not read as expected (", "): the census cannot be trusted")),
                ("Apple clang's dumper crash: a layout that differs still fails", [
                    stubs["ast_signal_apple"], "--include-root", inc, "--tree", "planted/b2", "--floor", "1",
                    "--body-floor",
                    "1", "--instantiations", os.path.join(inc, "planted/b2_inst.h")], 1,
                 ("struct qb::b2::debug_only<int> -- " + OWN, "the census did not run either")),
                ("a line of the AST dump that is no node's and continues no quoted text fails the run, by its "
                 "number and its text", [
                    stubs["ast_stray"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor",
                    "1", "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 1,
                 ("is not read as expected: its line ", " is no node's line and continues no quoted text of the line "
                                                         "above -- '    stray text' (after line ")),
                ("a root's line where no root stands -- after a node, no block begun -- fails the run, by its "
                 "number and its text", [
                    stubs["ast_stray_root"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1", "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 1,
                 ("is not read as expected: its line ", " is no node's line and continues no quoted text of the line "
                                                         "above -- 'RecordDecl 0x1 stray' (after line ")),
                ("a line of words with no address where a root may stand fails the run, by its number and its "
                 "text: a root is a node's kind and its address", [
                    stubs["ast_block_stray"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1",
                    "--body-floor", "1", "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 1,
                 ("is not read as expected: its line ", " is no node's line and continues no quoted text of the line "
                                                         "above -- 'stray words' (after line ")),
                ("a named record no template stands above whose layout the dump does not hold is UNPLACED, by "
                 "the name looked for", [
                    stubs["lay_drop_named"], "--include-root", inc, "--tree", "planted/h_nolay", "--floor", "1",
                    "--body-floor", "1"], 1,
                 ("planted/h_nolay/t.h:20:8: CXXRecordDecl struct `qb::h_nolay::plain_rec` -- a record definition no "
                  "template the reader reads stands above: the census looked for its layout as "
                  "`qb::h_nolay::plain_rec` and the dump holds none of that name",)),
                ("an unnamed record no template stands above whose layout the dump does not hold is UNPLACED, by the "
                 "place looked for", [
                    stubs["lay_drop_unnamed"], "--include-root", inc, "--tree", "planted/h_nolayu", "--floor", "1",
                    "--body-floor", "1"], 1,
                 ("planted/h_nolayu/t.h:21:5: CXXRecordDecl struct `qb::h_nolayu::holder` -- a record definition no "
                  "template the reader reads stands above: the census looked for its layout as `(unnamed at "
                  "planted/h_nolayu/t.h:21:5)`",)),
                ("a layout printed inside the AST dump fails the run: the census cannot read it", [
                stubs["ast_layout"], "--include-root", inc, "--tree", "planted/b1", "--floor", "1", "--body-floor", "1",
                "--instantiations", os.path.join(inc, "planted/b1_inst.h")], 1,
             "the compiler printed a record's layout inside its AST dump: the census cannot read it"),
            ("a compare blind to the modes fails the control", [stubs["blind"], "--header", "planted/layout.h",
                                                                     "--floor", "1"], 1,
                 "the positive control did not come out exactly"),
                ("a compare blind to the optimization level fails the control", [
                    stubs["blind_opt"], "--header", "planted/optimize.h", "--floor", "1"], 1,
                 "the positive control did not come out exactly"),
            ]
        # One tree read two ways: the census's bodies of the first
        # namespace read with the release mode's dump whole and the plain mode's filtered, then the other way round,
        # must be the same bodies, with the same facts and the same modes laid out, mode by mode.
        both_ways = ("a tree's bodies read from a whole dump and from a filtered one are the same, mode by mode", [
            compiler, "--include-root", inc, "--tree", "planted/b1", "--tree", "planted/g_ool", "--tree",
            "planted/g_oolmt", "--tree", "planted/g_twice", "--tree", "planted/g_local", "--tree", "planted/g_paste",
            "--tree", "planted/b5", "--tree", "planted/g_root", "--floor", "1", "--body-floor", "1", "--census-list",
            "--instantiations",
            os.path.join(inc, "planted/b1_inst.h")], ("release", "plain"))
        items = [("read", c) for c in READ_CASES] + [("run", c) for c in cases] \
            + [("own", c) for c in OWN_NAME_CASES] + [("same", both_ways)]
        total = len(items)
        mine = list(range(total))
        if shard is not None:
            i, n = shard
            if n > total:
                say("%s: self-test: FAIL -- %d shards for %d case(s): a shard would run no case" % (PROG, n, total))
                return 1
            alone = tuple(k for k, (kind, c) in enumerate(items) if kind == "run" and c[0] in SHARD_ALONE)
            heavy = tuple(k for k, (kind, c) in enumerate(items) if kind == "run" and compiles_qb(c))
            dealt = deal(total, n, plant, alone)
            wrong_deal = deal_wrong(dealt, total, heavy)
            if wrong_deal:
                say("%s: self-test: FAIL -- the %d case(s) are not dealt to the %d shards one each: %s"
                    % (PROG, total, n, "; ".join(wrong_deal)))
                return 1
            mine = dealt[i - 1]
        wrong = 0
        ran = 0
        for kind, case in [items[k] for k in mine]:
            ran += 1
            if kind == "read":
                typ, want = case
                got = may_be_enumeration(typ)
                wrong += got != want
                say("%s: self-test: the member type %r reads %r -- %s" % (PROG, typ, got,
                                                                        "ok" if got == want else "WRONG"))
                continue
            if kind == "own":
                key, want = case
                got = own_name(key)
                wrong += got != want
                say("%s: self-test: the record %r's own name reads %r -- %s" % (PROG, key, got,
                                                                             "ok" if got == want else "WRONG"))
                continue
            if kind == "same":
                name, (cxx, *rest), whole = case
                start = time.monotonic()
                read = []
                for mode in whole:
                    out = io.StringIO()
                    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                        rc = main(["--compiler", cxx, *common, *rest, "--whole-mode", mode, *extra])
                    read.append({line.strip() for line in out.getvalue().splitlines()
                                 if line.startswith("  census body: ") and "qb" in line.split()[3]})
                ok = read[0] == read[1] and len(read[0]) >= 10
                wrong += not ok
                say("%s: self-test: %s -- %s (%d bodies of qb each way, %.1f s)" % (
                    PROG, name, "ok" if ok else "WRONG", len(read[0]), time.monotonic() - start))
                if not ok:
                    for line in sorted(read[0] ^ read[1])[:12]:
                        say("    %s %s" % ("only %s whole:" % (whole[0] if line in read[0] else whole[1]), line))
                continue
            name, (cxx, *rest), want_rc, want_text = case
            own = rest[rest.index("--") + 1:] if "--" in rest else []
            rest = rest[:rest.index("--")] if "--" in rest else rest
            out = io.StringIO()
            start = time.monotonic()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
                try:
                    rc = main(["--compiler", cxx, *common, *rest, *extra, *own])  # a case's own --jobs wins
                except SystemExit as exc:  # a usage error: argparse says it and exits 2
                    rc = exc.code if isinstance(exc.code, int) else 1
                except Exception:  # the run raised: this case is wrong, by its name, and the others still run
                    print(traceback.format_exc().rstrip())
                    rc = -1
            seconds = time.monotonic() - start
            text = out.getvalue()
            needles = want_text if isinstance(want_text, tuple) else (want_text,)  # every one, in any order
            ok = rc == want_rc and all(_needle_holds(n, text) for n in needles)
            wrong += not ok
            say("%s: self-test: %s -- %s (exit %d, %.1f s)" % (PROG, name, "ok" if ok else "WRONG", rc, seconds))
            if not ok:
                say("  wanted exit %d and %s; the run said:" % (want_rc, " and ".join(
                    ("no " if isinstance(n, Absent) else "a last line " if isinstance(n, LastLine)
                     else "a first line " if isinstance(n, FirstLine) else "")
                    + repr(str(n)) for n in needles)))
                for line in text.splitlines()[-12:]:
                    say("    " + line)
        if not stubs:
            say("%s: self-test: the cases of the %d stand-in compilers are not run on Windows (shell scripts)"
                % (PROG, len(STAND_INS)))
        if not flags_file:
            say("%s: self-test: the case of qb's own templates needs a flags file (qb's headers): not run" % PROG)
        if sys.platform != "darwin":
            say("%s: self-test: the case of two architectures is run on macOS only (Apple's -arch)" % PROG)
        if ran != len(mine) or not ran:
            say("%s: self-test: FAIL -- %d case(s) run of the %d dealt to this run" % (PROG, ran, len(mine)))
            return 1
        if shard is not None:
            say("%s: self-test: %s -- shard %d/%d: %d of the %d case(s), %d wrong; the %d dealt %s, each to one shard"
                % (PROG, "OK" if not wrong else "FAIL", shard[0], shard[1], ran, total, wrong, total,
                   " + ".join(str(len(d)) for d in deal(total, shard[1], None, alone))))
        else:
            say("%s: self-test: %s -- %d case(s), %d wrong" % (PROG, "OK" if not wrong else "FAIL", total, wrong))
        return 1 if wrong else 0


# --------------------------------------------------------------------------------------------------------------

def check_one(compiler: str, flags: list[str], args: argparse.Namespace, namespaces: list[str], label: str) -> int:
    """The control, then the headers, for one architecture's flags."""
    def note(msg: str) -> None:
        say("%s:%s %s" % (PROG, label, msg))

    # 1. The positive control, before the headers, against what the compiler predefines in each mode.
    defined = predefined(compiler, flags, args.jobs)
    _testable, untestable = control_modes(defined)
    fixture = control_fixture()
    control_layout = lay_out(compiler, flags, fixture, args.jobs, "the control's fixture")
    control = compare(control_layout.per_mode, Ownership([CONTROL_NS]))
    wrong = check_control(control, fixture, defined)
    wrong += ["a member of the control could not be probed: %s" % n for n in control_layout.not_probed]
    if wrong:
        note("FAIL -- the positive control did not come out exactly; the compare cannot be trusted:")
        for w in wrong:
            say("  " + w)
        return 1
    note("control -- %d planted records named, each in its conditional's modes alone (%s); %d twins not named, %d "
         "counted, %d held more in some modes" % (len(control.findings), ", ".join(_testable),
                                                  len(TWINS) * len(CONTROL_MACROS), len(control.counted),
                                                  len(control.grown)))
    for u in untestable:
        say("  not testable on this build, the same in every mode -- its plants cannot differ, and a record that "
            "depends on it alone cannot either here: %s" % u)

    # 2. The headers.
    headers, taken = collect_headers(args.include_root, args.tree, args.header, args.exclude)
    if not headers:
        raise Failure("no header to compile")
    odd = sorted({os.path.join(args.include_root, h) for h in headers if args.include_root and set(",=") & set(
        os.path.join(os.path.abspath(args.include_root), h))})
    if odd and args.body_floor:
        raise Failure("the AST dump ends a file's name at `,` and at `=` (`<file>:<line>:<col>, ...`), and %d header "
                      "path(s) hold one (%s): the census cannot place what they define -- move the tree to a path "
                      "without them" % (len(odd), odd[0]))
    excluded = sum(len(v) for v in taken.values())
    note("%d header(s)%s; project namespace(s): %s" % (
        len(headers), (", %d excluded" % excluded) if excluded else "", ", ".join(namespaces)))
    for rx, hit in taken.items():
        say("  excluded by %s: %s" % (rx, " ".join(hit)))
    ownership = Ownership(namespaces)
    tu = "".join("#include <%s>\n" % h for h in headers)
    alone = None
    census = None
    canary = None
    excused = read_not_laid_out(args.not_laid_out) if args.not_laid_out else {}
    default_listed = read_default_arguments(args.default_arguments) if args.default_arguments else None
    # the key of this configuration, read by the floors' own reader where a line ends with facts
    here = floors_key(compiler, flags) if default_listed and any(v[2] for v in default_listed.values()) else None
    judged = judged_lines(default_listed, here) if default_listed is not None else {}
    with tempfile.TemporaryDirectory(prefix="abi-layout-canary-") as canary_dir:
        last = ""
        if args.body_floor:  # the census's canary, last in the unit (and in the unit without the instantiation header)
            canary = Canary(namespaces[0], args.whole_mode, standard_of(compiler, flags) >= 202002)
            canary_path = os.path.join(canary_dir, CANARY_HEADER)
            with open(canary_path, "w", encoding="utf-8") as f:
                f.write(canary.text())
            # Entered as a tree's headers are: first through another spelling of its path (clang prints a header by
            # the spelling that entered it first -- `qb/io/async/../system/sys__socket.h`), then by its own, which
            # `#pragma once` keeps out. A reader that places a body by the printed spelling loses the canary.
            os.makedirs(os.path.join(canary_dir, CANARY_SPELLING), exist_ok=True)
            last = "".join('#include "%s"\n' % p.replace(os.sep, "/") for p in (
                os.path.join(canary_dir, CANARY_SPELLING, os.pardir, CANARY_HEADER), canary_path))
            uses_path = os.path.join(canary_dir, USES_HEADER)
            with open(uses_path, "w", encoding="utf-8") as f:
                f.write(uses_text("%s::%s" % (namespaces[0], USES_NAMESPACE), judged))
            stub_headers = [canary_path] + ([args.instantiations] if args.instantiations else [])
            census = Census({**{_path_key(os.path.join(args.include_root, h)): h for h in headers},
                             _path_key(canary_path): CANARY_HEADER}, stub_headers)
            census.canary_scopes = canary.scopes
            census.root = args.include_root
            census.uses_scope = "%s::%s" % (namespaces[0], USES_NAMESPACE)
        if args.instantiations:  # after the tree: the specializations that lay out the bodies of its templates
            alone = tu + last
            tu += '#include "%s"\n' % os.path.abspath(args.instantiations).replace(os.sep, "/")
        uses_free = None
        if census is not None:  # the defaults' uses, after the instantiation header (a use may name its stubs)
            alone = alone if alone is not None else tu + last
            uses_free = tu + last if judged else None
            tu += '#include "%s"\n' % uses_path.replace(os.sep, "/")
        tu += last
        try:
            layout = lay_out(compiler, flags, tu, args.jobs, "the headers", census, namespaces[0], alone,
                             args.probe_attempts, args.whole_mode, uses_free)
        except UsesFailure as exc:  # said by the lines of the list, wherever the compiler put the error
            raise Failure(uses_failure_text(exc, args.default_arguments, judged)) from exc
        except Failure as exc:  # a use's error, said by the list's line (the uses header's line n is the list's)
            if not args.default_arguments or USES_HEADER not in str(exc):
                raise
            uses_by_line = {n: u for n, u, _ in judged.values()}
            raise Failure(re.sub(r"\S*%s:(\d+):\d+:" % re.escape(USES_HEADER), lambda m: "%s:%s: the use `%s`:" % (
                os.path.basename(args.default_arguments), m.group(1), uses_by_line.get(int(m.group(1)), "?")),
                str(exc))) from exc
    if census is not None:
        census.names = layout.names
    for mode in MODE_NAMES:
        recs = layout.per_mode[mode]
        own = sum(1 for k in recs if ownership.owns(k))
        say("  %-13s %6d records (%d of a project namespace) in %.1f s" % (mode, len(recs), own,
                                                                         layout.runs[mode].seconds))
    say("  probes: %d members (%d by decltype, %d by their type's spelling), %d enumerations among them" % (
        layout.members_probed + layout.types_probed, layout.members_probed, layout.types_probed, layout.enums_probed))
    # The script's own records -- the probes' `qb_abi_member_seen<N, T>` and the canary's -- are instruments, never
    # records of the TU: one that reached the compare would be counted, and compared, as the headers'.
    leaked = sorted({k for recs in layout.per_mode.values() for k in recs
                     if k.startswith("struct %s<" % MEMBER_SEEN)
                     or canary_record(k, census.canary_scopes if census is not None else ())})
    if leaked:
        raise Failure("the script's own records reached the compare -- %s: instruments, never records of the TU"
                      % ", ".join(leaked[:SHOWN_RECORDS]))
    if census is not None and census.intruders:
        raise Failure("the tree defines %s in the canary's namespace, the script's own (%s): refused -- its records "
                      "would leave the compare as the canary's" % (", ".join(sorted(census.intruders)[:SHOWN_RECORDS]),
                                                                   ", ".join(canary.scopes)))
    if census is not None and canary is not None and not layout.census_crash:
        misread = canary.wrong(census)
        if misread:
            shown = misread[:CANARY_SHOWN] + (["and %d more" % (len(misread) - CANARY_SHOWN)]
                                              if len(misread) > CANARY_SHOWN else [])
            raise Failure("the AST dump of %s is not read as expected (%s): the census cannot be trusted"
                          % (compiler_version(compiler), "; ".join(shown)))
        say("  canary: the census read its %d bodies (%d outside %s, in the whole dump of the %s mode), %d stubs and "
            "the %d specializations not whole exactly" % (
                len(canary.bodies), sum(1 for _, q in canary.bodies if not q.startswith(canary.ns + "::")),
                namespaces[0], args.whole_mode, len(canary.stubs), len(canary.not_whole)))
    if args.dump_dir:
        os.makedirs(args.dump_dir, exist_ok=True)
        for mode in MODE_NAMES:
            with open(os.path.join(args.dump_dir, (label.strip(" :") + "." if label else "") + mode + ".layouts"), "w",
                      encoding="utf-8") as f:
                f.write(layout.runs[mode].stdout)
    found = compare(layout.per_mode, ownership)
    reach_wrong: list[str] = []
    listing_wrong: list[str] = []
    defaults_failed: list[str] = []
    laid_bodies = 0
    if census is not None and layout.census_crash:
        say("  census: NOT RUN -- %s" % layout.census_crash)
    elif census is not None:
        bodies = [b for b in census.bodies.values() if b.place[0] != CANARY_HEADER]
        needing = [b for b in bodies if b.needs()]
        laid = [b for b in needing if all(m in b.laid for m in b.facts)]
        laid_bodies = len(laid)
        say("  census (the compiler's AST of the TU, the declarations of %s in %d modes and the whole TU in the %s "
            "mode, %d lines, every one a node's or joined to one -- %d joined, a type or a string printed on several "
            "lines, %d of them continuing a string; %d AST "
            "dump(s) read, each removed once read, the largest %.0f MB): %d bodies of the tree's headers become a "
            "record only by instantiation -- %s" % (
                namespaces[0], len(MODE_NAMES) - (1 if args.whole_mode else 0), args.whole_mode or "no", census.lines,
                census.joined, census.joined_strings,
                census.dumps_removed, census.largest_dump / 1048576, len(bodies),
                ", ".join("%s%s %d" % (k, "es:" if k.endswith("ss") else "s:", sum(1 for b in bodies if b.kind == k))
                          for k in BODY_KINDS)))
        say("  bodies: %d hold storage in some mode (%s), %d laid out in every mode they are defined in (floor %d%s); "
            "%d hold none in any mode, exempt by the compiler's facts; %d explicit specializations, laid out as any "
            "class%s" % (
                len(needing), ", ".join("%d %s" % (sum(1 for b in needing if f in b.needs()), f.split(" ", 1)[1])
                                        for f in FACTS),
                laid_bodies, args.body_floor, getattr(args, "floors_row", ""), len(bodies) - len(needing),
                len(census.explicit_specializations),
                "; %d listed as no record can be made from them, each with its reason (%s)" % (
                    len(excused), os.path.basename(args.not_laid_out)) if args.not_laid_out else ""))
        if args.census_list:  # the self-test's: every body, to compare two readings of one tree
            for b in sorted(bodies, key=lambda b: (b.place, b.name)):
                say("  census body: %s:%d:%d %s %s | %s | laid %s" % (
                    b.place + (b.name, b.kind, "; ".join("%s: %s" % (m, ", ".join(sorted(b.facts[m])) or "-")
                                                         for m in MODE_NAMES if m in b.facts),
                               ",".join(m for m in MODE_NAMES if m in b.laid) or "none")))
        if census.listing:
            placed = place_listing(census, layout.whole_keys)
            say("  listing (every record definition of the tree's headers in the whole dump of the %s mode): %d -- "
                "%s; closures: %d defined by the tree's headers, %d laid out by the unit; a member class of a local "
                "class printed by its %s, as the canary's is" % (
                    args.whole_mode, placed.nodes, ", ".join("%d %s" % (placed.classes[c], c) for c in LISTING_CLASSES),
                    len(placed.closures_defined), len(placed.closures_laid),
                    "whole name" if placed.local_form == "whole" else "local names"))
            listing_wrong += placed.unplaced
            listing_wrong += ["the census cannot tell apart the records printed `%s`: %s -- a layout bears that name "
                              "alone, and no layout says which class it is; rename the one no template holds"
                              % (bare.split(" ", 1)[1], "; ".join(classes))
                              for bare, classes in sorted(placed.untold.items())]
        listing_wrong += ["%s:%d: two bodies the census cannot tell apart, `%s`: two records of one place and one name in "
                          "the %s mode(s) (one macro writing a class in a template and in its partial specialization) "
                          "-- rename one" % (p[0], p[1], q, ",".join(m for m in MODE_NAMES if m in modes))
                          for (p, q), modes in sorted(census.conflicts.items()) if p[0] != CANARY_HEADER]
        list_notes: list[str] = []
        reach_wrong = census_wrong(census, excused, list_notes)
        functions = len([q for q, ps in census.defaulted_function.items()
                         if any(p[0] != CANARY_HEADER for p in ps)])
        if default_listed is not None:
            defaults_found = defaulted_set(census)[0]
            unjudged = defaults_unjudged(default_listed, here)
            set_wrong = defaults_wrong(census, default_listed, args.default_arguments, here)
            use_wrong, compared, laid, incomplete = uses_compared(
                census, {k: v for k, v in judged.items() if k in defaults_found}, args.default_arguments, compiler)
            defaults_failed += set_wrong + use_wrong
            # said after it is done: what the run held, and of how many
            say("  default arguments: %d class template(s) and %d alias template(s) of the tree carry a default "
                "template argument, the set of %s; %d use(s) the run wrote from its lines, each naming its template "
                "with every default left out, %d laid out in every mode (a class: its record compared like any), "
                "%d incomplete in every mode by their line's word (`%s`), "
                "%d compared in the %d modes by the name the compiler gives the specialization it names (its "
                "mangled name: every argument resolved, to any depth) -- %d named another specialization in some "
                "mode; %d function template(s) carry one, not held (a function has no layout here); "
                "%s" % (
                    sum(1 for d in defaults_found.values() if d.kind == "class template"),
                    sum(1 for d in defaults_found.values() if d.kind == "alias template"),
                    os.path.basename(args.default_arguments), len(judged), laid, incomplete, USES_WORD, compared,
                    len(MODE_NAMES),
                    sum(1 for w in use_wrong if "is not the same in every mode" in w), functions,
                    "%d line(s) not judged in this configuration, `%s`, their facts not its own: line %s" % (
                        len(unjudged), here, ", line ".join(unjudged)) if unjudged else "every line judged here"))
        else:
            say("  default arguments: NOT held -- the run was given no list (--default-arguments): a default template "
                "argument of the tree's that follows the build mode is not looked for here")
        defaults_failed += variables_wrong(census)
        for n in list_notes:
            say("  note: " + n)
        reach_wrong += ["%s: a specialization keyed by a stub of the instantiation header has a virtual function and "
                        "is not instantiated whole -- add `template class` of it to the instantiation header, so that "
                        "every compiler compiles its virtual members" % d for d in unexplicit_dynamic(census)
                        if CANARY_HEADER not in d]
    if found.findings:
        note("FAIL -- %d record(s) differ between build modes:" % len(found.findings))
        for i, key in enumerate(sorted(found.findings)):
            if i == SHOWN_RECORDS:
                say("  ... and %d more: %s" % (len(found.findings) - i, ", ".join(sorted(found.findings)[i:])))
                break
            for line in show_finding(key, found.findings[key]):
                say(line)
    if layout.not_probed:
        note("FAIL -- %d member type(s) of a record of every mode may be an enumeration and no probe reaches them: %s:"
             % (len(layout.not_probed), NOT_PROBED_WAY_OUT))
        for n in layout.not_probed:
            say("  not probed: %s" % n)
    if listing_wrong:
        note("FAIL -- %d record definition(s) of the tree's headers the census cannot place:" % len(listing_wrong))
        for w in listing_wrong:
            say("  " + w)
    if reach_wrong:
        note("FAIL -- %d body(ies) of the tree's templates against the census (a body that can hold storage is laid "
             "out):" % len(reach_wrong))
        for w in reach_wrong:
            say("  " + w)
    if defaults_failed:
        note("FAIL -- %d default template argument(s) of the tree's templates against the list of defaults (every "
             "class and alias template with a default listed, its use naming one specialization in every mode; a "
             "variable template's refused):" % len(defaults_failed))
        for w in defaults_failed:
            say("  " + w)
    floors = []
    if found.own_compared < args.floor:
        floors.append("%d records of a project namespace compared in every mode, under the floor of %d%s: the TU does "
                      "not reach what it must" % (found.own_compared, args.floor, getattr(args, "floors_row", "")))
    if census is not None and not layout.census_crash and laid_bodies < args.body_floor:
        floors.append("%d body(ies) of the tree's templates laid out in every mode, under the body floor of %d%s: the "
                      "census does not read what it must" % (laid_bodies, args.body_floor, getattr(args, "floors_row", "")))
    for f in floors:
        note("FAIL -- " + f)
    if found.findings or layout.not_probed or reach_wrong or listing_wrong or defaults_failed or floors:
        if layout.census_crash:
            note("the census did not run either (above): no record was required of the templates' bodies")
        return 1
    if census is not None and layout.census_crash:
        note("SKIPPED -- the compare found no difference (%d records compared in %d modes, %d of a project namespace), "
             "and the census did not run: %s. The census runs with LLVM clang 22 or later -- the Linux rows of CI"
             % (found.compared, len(layout.per_mode), found.own_compared, layout.census_crash))
        return SKIP_STATUS
    note("OK -- %d records compared in %d modes, %d of a project namespace (floor %d%s), %s%d enumerations probed; none "
         "differs. Counted, not compared: %d record(s) of another namespace that exist in some modes only, %d key(s) "
         "some modes hold more records under, every record of the others among them"
         % (found.compared, len(layout.per_mode), found.own_compared, args.floor, getattr(args, "floors_row", ""),
            ("%d bodies of the tree's templates laid out, " % laid_bodies) if census is not None else "",
            layout.enums_probed, len(found.counted), len(found.grown)))
    for what, keys in (("counted", found.counted), ("held more", found.grown)):
        for i, k in enumerate(keys):
            if i == SHOWN_RECORDS:
                say("  ... and %d more" % (len(keys) - i))
                break
            say("  %s: %s" % (what, k))
    return 0


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(prog=PROG, description="Compare the record layouts of a TU of headers across "
                                 "seven build modes (CMake's four configurations, the debug macros, -O2 without NDEBUG);"
                                 " see the module's docstring.")
    ap.add_argument("--compiler", required=True)
    ap.add_argument("--floor", type=int,
                    help="records of the project's namespaces the compare must reach in every mode")
    ap.add_argument("--self-test", action="store_true", help="run the script's refusals on planted cases")
    ap.add_argument("--shard", metavar="I/N", help="with --self-test: run the I-th of N shards -- the cases dealt in a "
                    "fixed order, every case in exactly one shard (the one that compiles qb's headers alone in the "
                    "last)")
    ap.add_argument("--shard-plant", help=argparse.SUPPRESS)  # the self-test's: a deal planted wrong (drop:K, twice:K)
    ap.add_argument("--flags-file")
    ap.add_argument("--include-root")
    ap.add_argument("--tree", action="append", default=[])
    ap.add_argument("--header", action="append", default=[])
    ap.add_argument("--exclude", action="append", default=[])
    ap.add_argument("--namespace", action="append", default=[])
    ap.add_argument("--default-arguments", help="the list of the tree's class and alias templates that carry a "
                    "default template argument, `<header> <qualified name> <use> [<fact of the floors key> ...]` a "
                    "line, judged where its facts hold: the run writes each use, the template with every default left "
                    "out, and fails where what it names is not the same in every mode, or where the AST's set and the "
                    "lines judged differ (the census on)")
    ap.add_argument("--require-floors", action="store_true",
                    help="a configuration --floors has no row for fails the run, not only goes unchecked (qb's "
                         "registration passes it where QB_ABI_LAYOUT_REQUIRE_FLOORS is ON: the clang rows of qb's cmake workflow)")
    ap.add_argument("--floors", help="the floors measured in each configuration (scripts/abi-layout-floors.py prints "
                    "it); the row is the one the compiler's own preprocessor names")
    ap.add_argument("--dump-dir")
    ap.add_argument("--whole-mode", default=WHOLE_MODE, choices=list(MODE_NAMES) + ["none"],
                    help=argparse.SUPPRESS)  # the self-test's: which mode's AST is dumped whole (none: no mode)
    ap.add_argument("--census-list", action="store_true", help=argparse.SUPPRESS)  # the self-test's: every body
    ap.add_argument("--instantiations", help="a header, included after the tree's, whose specializations lay out the "
                    "bodies of its templates")
    ap.add_argument("--not-laid-out", help="the bodies no record can be made from, one a line with its reason")
    ap.add_argument("--body-floor", type=int, default=0,
                    help="the census: bodies of the tree's templates that hold storage, laid out in every mode")
    ap.add_argument("--jobs", type=int, default=0,
                    help="compilers at once: never more than the modes nor the machine's cores (default: both bound)")
    ap.add_argument("--probe-attempts", type=int, default=PROBE_ATTEMPTS,
                    help="the headers' second compile, run again at most so many times (the self-test lowers it)")
    ap.add_argument("flags", nargs="*", help="more compiler flags, after --")
    args = ap.parse_args(argv)
    if args.whole_mode == "none":
        args.whole_mode = None
    cores = os.cpu_count() or 1
    args.jobs = max(1, min(args.jobs or len(MODES), len(MODES), cores))

    shard = None
    if args.shard is not None:
        m = re.fullmatch(r"([1-9]\d*)/([1-9]\d*)", args.shard)
        if not args.self_test or not m or int(m.group(1)) > int(m.group(2)):
            ap.error("--shard I/N goes with --self-test, 1 <= I <= N: %r" % args.shard)
        shard = (int(m.group(1)), int(m.group(2)))
    if args.shard_plant is not None and (shard is None or not re.fullmatch(r"(drop|twice|join):\d+",
                                                                           args.shard_plant)):
        ap.error("--shard-plant goes with --shard: drop:K, twice:K or join:K")
    if args.self_test:
        return self_test(args.compiler, args.flags_file, args.jobs, shard, args.shard_plant)
    if args.require_floors and not args.floors:
        ap.error("--require-floors goes with --floors")
    if args.floors and (args.floor is not None or args.body_floor):
        ap.error("--floors gives both floors: not with --floor or --body-floor")
    if args.floors:  # the census is on; the floors are the row of the configuration the compiler says (below)
        args.floor, args.body_floor = 1, 1
    if args.floor is None:
        ap.error("--floor is required")
    if args.tree and not args.include_root:
        ap.error("--tree needs --include-root")
    if not args.tree and not args.header:
        ap.error("nothing to compile: give --header or --tree")
    if args.floor < 1:
        ap.error("--floor must be at least 1: a floor of 0 lets an empty compare pass")
    if args.probe_attempts < 1:
        ap.error("--probe-attempts must be at least 1")
    if args.body_floor and not args.include_root:
        ap.error("--body-floor needs --include-root: the census places a body in the tree's headers there")
    if args.instantiations and not args.body_floor:
        ap.error("--instantiations needs --body-floor: the census is what says the header lays out what it must")
    if args.not_laid_out and not args.body_floor:
        ap.error("--not-laid-out needs --body-floor: the census holds each entry to the tree")
    if args.default_arguments and not args.body_floor:
        ap.error("--default-arguments needs --body-floor: the census holds the set")
    if args.body_floor < 0:
        ap.error("--body-floor must be at least 1 (0: no census)")
    namespaces = args.namespace or ["qb"]
    if args.body_floor or args.floors:
        inside = [n for n in (CANARY_NS, *CANARY_ELSEWHERE, CANARY_GLOBAL) if namespaces[0] in n]
        if inside:
            ap.error("the first --namespace %r is a part of the census's canary's own names (%s): the six filtered "
                     "modes would hold every canary body, which the census expects in the whole dump alone -- name "
                     "the project's namespace" % (namespaces[0], ", ".join(inside)))
    for ns in namespaces:
        if not re.fullmatch(r"[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*", ns):
            ap.error("--namespace %r is no namespace name" % ns)

    try:
        flags = (read_flags_file(args.flags_file) if args.flags_file else []) + list(args.flags)
        per_arch = split_architectures(flags)
        if args.floors:
            try:
                key = floors_key(args.compiler, per_arch[0])
                row = read_floors(args.floors, key)
            except Failure as exc:
                say("%s: FAIL -- %s" % (PROG, exc))
                return 1
            if row is None and args.require_floors:
                say("%s: FAIL -- no floor for `%s` (the compiler's word) in %s, and floors are required here "
                    "(--require-floors: the clang rows of qb's cmake workflow configure "
                    "QB_ABI_LAYOUT_REQUIRE_FLOORS=ON): this configuration was not measured -- `%s` on this tree measures "
                    "it, and the file holds the rows the cmake workflow's job makes, no other: a configuration it does "
                    "not make has no floors to require"
                    % (PROG, key, args.floors, FLOORS_COMMAND))
                return 1
            if row is None:
                args.floors_row = ", no row of %s for `%s`: not checked" % (os.path.basename(args.floors), key)
                args.floors_unchecked = key
                say("%s: floors of `%s`: no row in %s -- the floors are NOT checked in this configuration (the compare "
                    "and the census give their own verdicts; one that reads nothing still fails); `%s` on this tree "
                    "measures it" % (PROG, key, os.path.basename(args.floors), FLOORS_COMMAND))
            else:
                args.floor, args.body_floor, said = row
                args.floors_row = ", the row `%s` of %s" % (key, os.path.basename(args.floors))
                say("%s: %s" % (PROG, said))
        say("%s: %s, %d flag(s), %d compiler(s) at once%s" % (
            PROG, compiler_version(args.compiler), len(flags), args.jobs,
            (", %d architectures: one run each" % len(per_arch)) if len(per_arch) > 1 else ""))
        rc = 0
        for arch_flags in per_arch:
            label = (" -arch %s:" % arch_flags[-1]) if len(per_arch) > 1 else ""
            one = check_one(args.compiler, arch_flags, args, namespaces, label)
            rc = one if rc == 0 or one == 1 else rc  # a failure wins over a skip, a skip over a pass
        if getattr(args, "floors_unchecked", None) and rc != SKIP_STATUS:
            # said last, where a reader of a passing entry's output looks
            say("%s: floors NOT checked: no row for `%s` in %s -- `%s` measures it" % (
                PROG, args.floors_unchecked, os.path.basename(args.floors), FLOORS_COMMAND))
        return rc
    except Skip as exc:
        say("%s: SKIPPED -- %s" % (PROG, exc))
        return SKIP_STATUS
    except Failure as exc:
        say("%s: FAIL -- %s" % (PROG, exc))
        return 1


if __name__ == "__main__":
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))  # not there under -I, as the entries run it
    from bounded import bounded
    sys.exit(bounded(lambda: main(sys.argv[1:]), 3600))  # a run by hand: an entry has its CTest TIMEOUT
