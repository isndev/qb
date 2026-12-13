# An OBJECT library defined outside the root the DEBUG build check walks (check.cmake's PLANT=outside): a library under
# the root that takes its objects must stop the configure, its units unchecked otherwise.
add_library(scope_outside_objs OBJECT outside_unit.cpp)
