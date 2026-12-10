// A unit of a SHARED library whose export symbol the target names (DEFINE_SYMBOL): the check must give it that one, not
// the default <target>_EXPORTS (review A4-F DETAIL 8, m3).
#ifndef scope_custom_api
#error the unit is not compiled with the export symbol its library names
#endif
#ifdef scope_custom_EXPORTS
#error the unit is compiled with the default export symbol, not the one its library names
#endif
int qb_debug_macro_scope_custom = 0;
