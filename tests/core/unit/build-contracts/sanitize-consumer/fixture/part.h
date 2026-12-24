// What qb_part gives the project, as a header of qb's does: the classes, with their functions inline, and one function.
#ifndef QB_SANITIZE_CONSUMER_PART_H
#define QB_SANITIZE_CONSUMER_PART_H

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

int part_value(Base *base);

#endif
