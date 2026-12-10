// A unit of a SHARED library whose name is no C identifier (`scope-dashed`): its default export symbol is the name made
// an identifier, scope_dashed_EXPORTS, as CMake makes it (review A4-F DETAIL 8, m3).
#ifndef scope_dashed_EXPORTS
#error the unit is not compiled with the export symbol of its library
#endif
int qb_debug_macro_scope_dashed = 0;
