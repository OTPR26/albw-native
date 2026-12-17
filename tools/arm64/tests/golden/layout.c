/* Golden input for tools/arm64/layout_bridge.cpp (tools/tests/arm64_tools_test.py Golden): a game-layout
 * module with a pointer field, a pointer initializer, a stack object, a call with a pointer argument,
 * a packed-doubleword inttoptr, a memcpy and a return address. Regenerate layout.ll with
 * tools/tests/arm64_tools_test.py --regen (then review the .expected.ll diff). */
struct node { struct node *next; int value; char tag; };
struct node head = { &head, 7, 'h' };
struct node *table[2] = { &head, 0 };
extern void sink(struct node *n, int v);
extern void *where;

int walk(struct node *n, unsigned long long packed) {
    struct node local;
    __builtin_memcpy(&local, n, sizeof local);
    local.next = (struct node *)(unsigned)packed;
    sink(&local, local.value);
    where = __builtin_return_address(0);
    return local.next ? local.next->value + local.tag : 0;
}
