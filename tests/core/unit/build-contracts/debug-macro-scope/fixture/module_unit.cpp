// A unit of a MODULE library: the build compiles it with the library's export symbol, as a SHARED library's (CMake's
// DEFINE_SYMBOL, by default <target>_EXPORTS), and the check must give it that symbol too (review A4-F DETAIL 8, m2).
#ifndef scope_module_EXPORTS
#error the unit is not compiled with the export symbol of its library
#endif
int qb_debug_macro_scope_module = 0;
