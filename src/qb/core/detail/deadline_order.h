/**
 * @file qb/core/detail/deadline_order.h
 * @brief The order of a core's request deadlines: what arming one, disarming one and firing the earliest read.
 *
 * @author qb - C++ Actor Framework
 * @copyright Copyright (c) 2011-2026 qb - isndev (cpp.actor)
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *         http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 * @ingroup Core
 */

#ifndef QB_CORE_DETAIL_DEADLINE_ORDER_H
#define QB_CORE_DETAIL_DEADLINE_ORDER_H

#include <memory>
#include <cstdint>
#include <qb/utility/branch_hints.h>

namespace qb::detail {

/**
 * @brief Where a core holds a request deadline (`request_deadline::place`, Huly QB-1284).
 * @details In the LIST when it was armed with at most `deadline_order::step_back` of the list's deadlines after it --
 *          the case of a core whose requests share one timeout --, else in the TREE, a red-black tree, as a red or a
 *          black node. An unlinked node says `list`, so an arm into the list writes no place.
 */
struct deadline_place {
    static constexpr std::uint8_t list  = 0;
    static constexpr std::uint8_t red   = 1;
    static constexpr std::uint8_t black = 2;
};

/**
 * @brief The order of a core's request deadlines (`deadline_list`, Huly QB-1284), on its nodes (`request_deadline`).
 * @details A node is ordered by `at`, then by `seq` -- the core's count of arms when it was armed --, so two deadlines
 *          of one instant fire in the order they were armed. A deadline armed with at most `step_back` (4) of the
 *          list's deadlines after it goes into the list, in order, after stepping back over them: O(1), what a core
 *          whose requests share one timeout pays for each, and what one longer request armed before them costs them
 *          too. Any other goes into a red-black tree that the node itself carries (`prev` and `next` are its children,
 *          `up` its parent): no allocation anywhere, and at most 2 log2(n + 1) levels for n nodes in the tree, so an
 *          insert and a removal read O(log n) nodes and rebalance on the way. `first` is the earliest of the list's
 *          head and the tree's leftmost node, the node a pass reads: O(1) when nothing is due, and a removal of it
 *          finds the next in O(log n). Removing a node never reads another deadline's `at` but to find the new
 *          earliest.
 *
 *          Before, the list was all there was, sorted by `at` and inserted from its tail: a deadline earlier than
 *          others pending -- a shorter timeout, a deadline `ask_by` propagated -- stepped back over every one of them.
 *
 *          `List` and `Node` are the core's `deadline_list` and `request_deadline`; a test runs the same steps on
 *          types of its own that count what they read. The tree's steps are the textbook's red-black insert and delete
 *          (Cormen, Leiserson, Rivest and Stein, *Introduction to Algorithms*, chapter 13), on nodes with null leaves.
 */
template <typename List, typename Node>
struct deadline_order {
    /// Whether `a` fires before `b`: the earlier `at`, else the earlier arm.
    [[nodiscard]] static bool
    before(Node const &a, Node const &b) noexcept {
        return a.at < b.at || (a.at == b.at && a.seq < b.seq);
    }

    /// The most of the list's deadlines an arm steps back over, from its tail, before it goes to the tree.
    static constexpr unsigned step_back = 4;

    /// Links `d`, unlinked, whose `at` is set: into the list, in order after its equals, when at most `step_back` of
    /// the list's deadlines follow it -- reading at most `step_back` + 1 of them, then `first` --, else into the tree,
    /// after stepping back over those `step_back` + 1: an arm that ends in the tree reads them on top of its O(log n).
    static void
    insert(List &l, Node &d) noexcept {
        d.seq            = ++l.seq;
        Node *const tail = l.tail;
        if (tail != nullptr) {
            if (d.at < tail->at) {
                insert_before_tail(l, d, tail);
                return;
            }
            tail->next = std::addressof(d); // in order: after the tail; the head stays before it, and so does the earliest
            d.prev     = tail;
            d.next     = nullptr;
            l.tail     = std::addressof(d);
            return;
        }
        d.prev = nullptr;
        d.next = nullptr;
        l.head = std::addressof(d);
        l.tail = std::addressof(d);
        lead(l, d);
    }

    /// Unlinks `d`, linked in `l`. When it was the earliest, the next earliest takes its place. Its links are left as they
    /// were: nothing reads them until an arm writes them again.
    static void
    remove(List &l, Node &d) noexcept {
        if (d.place != deadline_place::list) {
            remove_from_tree(l, d);
            return;
        }
        Node *const prev = d.prev;
        Node *const next = d.next;
        if (next != nullptr)
            next->prev = prev;
        else
            l.tail = prev;
        if (prev != nullptr) {
            prev->next = next;
            return; // a node before it in the list fires before it: it was not the earliest
        }
        l.head = next;
        if (l.root == nullptr)
            l.first = next; // the tree is empty: the head is the earliest
        else if (l.first == std::addressof(d))
            l.first = earliest(l);
    }

    /// The earliest of the list's head and the tree's leftmost node: the head alone when the tree is empty.
    [[nodiscard]] static Node *
    earliest(List &l) noexcept {
        Node *const head = l.head;
        Node       *n    = l.root;
        if (n == nullptr)
            return head;
        for (Node *left = n->prev; left != nullptr; left = n->prev)
            n = left;
        return head != nullptr && before(*head, *n) ? head : n;
    }

private:
    // `d` is the earliest when it fires before `first`, or when nothing else is armed.
    static void
    lead(List &l, Node &d) noexcept {
        Node *const first = l.first;
        if (first == nullptr || before(d, *first))
            l.first = std::addressof(d);
    }

    // These two stay out of line, each the last thing its caller does: a request armed in order, and its removal by the
    // reply, then save no register and set up no frame for them.

    // `d` is earlier than the tail: back over at most `step_back` of the list's deadlines, else into the tree.
    QB_NOINLINE static void
    insert_before_tail(List &l, Node &d, Node *const tail) noexcept {
        Node *after = tail->prev; // the last one `d` does not precede, once found
        for (unsigned steps = 1; after != nullptr && d.at < after->at; ++steps, after = after->prev) {
            if (steps == step_back) {
                tree_insert(l, d);
                lead(l, d);
                return;
            }
        }
        Node *const next = after != nullptr ? after->next : l.head; // between `after` (or the head) and the node after it
        d.prev           = after;
        d.next           = next;
        if (after != nullptr)
            after->next = std::addressof(d);
        else
            l.head = std::addressof(d);
        next->prev = std::addressof(d); // `d` precedes the tail: a next there is
        lead(l, d);
    }

    QB_NOINLINE static void
    remove_from_tree(List &l, Node &d) noexcept {
        tree_erase(l, d);
        d.place = deadline_place::list;
        if (l.first == std::addressof(d))
            l.first = earliest(l);
    }

    [[nodiscard]] static bool
    red(Node const *n) noexcept {
        return n != nullptr && n->place == deadline_place::red;
    }

    // `v` takes `u`'s place under `u`'s parent.
    static void
    transplant(List &l, Node *u, Node *v) noexcept {
        Node *const up = u->up;
        if (up == nullptr)
            l.root = v;
        else if (u == up->prev)
            up->prev = v;
        else
            up->next = v;
        if (v != nullptr)
            v->up = up;
    }

    // `x`'s right child takes its place, `x` becoming its left child.
    static void
    rotate_left(List &l, Node *x) noexcept {
        Node *const y = x->next;
        Node *const b = y->prev;
        x->next       = b;
        if (b != nullptr)
            b->up = x;
        transplant(l, x, y);
        y->prev = x;
        x->up   = y;
    }

    // `x`'s left child takes its place, `x` becoming its right child.
    static void
    rotate_right(List &l, Node *x) noexcept {
        Node *const y = x->prev;
        Node *const b = y->next;
        x->prev       = b;
        if (b != nullptr)
            b->up = x;
        transplant(l, x, y);
        y->next = x;
        x->up   = y;
    }

    static void
    tree_insert(List &l, Node &z) noexcept {
        Node *parent = nullptr;
        bool  left   = false;
        for (Node *x = l.root; x != nullptr;) {
            parent = x;
            left   = before(z, *x); // never true of an equal `at`: `z` is the latest arm, after every equal one
            x      = left ? x->prev : x->next;
        }
        z.prev  = nullptr;
        z.next  = nullptr;
        z.up    = parent;
        z.place = deadline_place::red;
        if (parent == nullptr)
            l.root = std::addressof(z);
        else if (left)
            parent->prev = std::addressof(z);
        else
            parent->next = std::addressof(z);
        // Fix-up: a red node under a red parent climbs, two levels a step, or is settled by one or two rotations.
        Node *x = std::addressof(z);
        for (Node *p = x->up; red(p); p = x->up) {
            Node *const g = p->up; // a red node is never the root
            if (p == g->prev) {
                Node *const uncle = g->next;
                if (red(uncle)) {
                    p->place     = deadline_place::black;
                    uncle->place = deadline_place::black;
                    g->place     = deadline_place::red;
                    x            = g;
                    continue;
                }
                if (x == p->next) {
                    rotate_left(l, p);
                    p = x;
                }
                p->place = deadline_place::black;
                g->place = deadline_place::red;
                rotate_right(l, g);
            } else {
                Node *const uncle = g->prev;
                if (red(uncle)) {
                    p->place     = deadline_place::black;
                    uncle->place = deadline_place::black;
                    g->place     = deadline_place::red;
                    x            = g;
                    continue;
                }
                if (x == p->prev) {
                    rotate_right(l, p);
                    p = x;
                }
                p->place = deadline_place::black;
                g->place = deadline_place::red;
                rotate_left(l, g);
            }
            break;
        }
        Node *const root = l.root;
        root->place      = deadline_place::black;
    }

    static void
    tree_erase(List &l, Node &z) noexcept {
        Node        *x          = nullptr;               // what takes the place of the node that leaves its place
        Node        *parent     = nullptr;               // `x`'s parent: `x` may be a null leaf
        std::uint8_t left_place = deadline_place::black; // the colour of the node that leaves its place
        if (z.prev == nullptr || z.next == nullptr) {
            x          = z.prev != nullptr ? z.prev : z.next;
            parent     = z.up;
            left_place = z.place;
            transplant(l, std::addressof(z), x);
        } else {
            Node *y = z.next; // `z`'s successor, the leftmost of its right subtree, takes its place
            for (Node *left = y->prev; left != nullptr; left = y->prev)
                y = left;
            left_place = y->place;
            x          = y->next;
            if (y->up == std::addressof(z)) {
                parent = y;
            } else {
                parent = y->up;
                transplant(l, y, x);
                Node *const right = z.next;
                y->next           = right;
                right->up         = y;
            }
            transplant(l, std::addressof(z), y);
            Node *const left = z.prev;
            y->prev          = left;
            left->up         = y;
            y->place         = z.place;
        }
        if (left_place != deadline_place::black)
            return;
        // Fix-up: `x` carries one black too many; it climbs, or is settled by up to three rotations.
        while (x != l.root && !red(x)) {
            if (x == parent->prev) {
                Node *w = parent->next; // non-null: its side holds a black node more than `x`'s
                if (red(w)) {
                    w->place      = deadline_place::black;
                    parent->place = deadline_place::red;
                    rotate_left(l, parent);
                    w = parent->next;
                }
                if (!red(w->prev) && !red(w->next)) {
                    w->place = deadline_place::red;
                    x        = parent;
                    parent   = x->up;
                    continue;
                }
                if (!red(w->next)) {
                    Node *const wl = w->prev;
                    wl->place      = deadline_place::black;
                    w->place       = deadline_place::red;
                    rotate_right(l, w);
                    w = parent->next;
                }
                w->place       = parent->place;
                parent->place  = deadline_place::black;
                Node *const wr = w->next;
                wr->place      = deadline_place::black;
                rotate_left(l, parent);
            } else {
                Node *w = parent->prev;
                if (red(w)) {
                    w->place      = deadline_place::black;
                    parent->place = deadline_place::red;
                    rotate_right(l, parent);
                    w = parent->prev;
                }
                if (!red(w->prev) && !red(w->next)) {
                    w->place = deadline_place::red;
                    x        = parent;
                    parent   = x->up;
                    continue;
                }
                if (!red(w->prev)) {
                    Node *const wr = w->next;
                    wr->place      = deadline_place::black;
                    w->place       = deadline_place::red;
                    rotate_left(l, w);
                    w = parent->prev;
                }
                w->place       = parent->place;
                parent->place  = deadline_place::black;
                Node *const wl = w->prev;
                wl->place      = deadline_place::black;
                rotate_right(l, parent);
            }
            x = l.root;
            break;
        }
        if (x != nullptr)
            x->place = deadline_place::black;
    }
};

} // namespace qb::detail

#endif // QB_CORE_DETAIL_DEADLINE_ORDER_H
