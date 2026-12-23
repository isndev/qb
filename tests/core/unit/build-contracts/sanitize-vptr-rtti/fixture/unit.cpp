// The unit of the fixture: compiled with the line each plant gives it. EXPECT_RTTI is what the fixture says of that
// line -- 0 where the plant puts -fno-rtti on it --, and the unit refuses to compile when the line says otherwise: a
// plant that did not reach the line proves nothing about the rule. The cast is the kind the vptr check instruments.
#if defined(__GXX_RTTI) != EXPECT_RTTI
#error "sanitize-vptr-rtti: the plant and this unit's line disagree on RTTI"
#endif

struct Base {
    virtual ~Base() = default;
    virtual int
    value() {
        return 1;
    }
};

struct Derived : Base {
    int
    value() override {
        return 2;
    }
};

int
vptr_unit_value(Base *base) {
    return static_cast<Derived *>(base)->value();
}
