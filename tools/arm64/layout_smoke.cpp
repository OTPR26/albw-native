#include <stdint.h>
struct Base {
  virtual int read() = 0;
  int value;
};
struct Child : Base {
  int read() override { return value; }
};
Child child;
Base *root = &child;
float choice_a=3.0f, choice_b=4.0f, choice_c=5.0f;
__attribute__((noinline)) static float choose_float(unsigned flag) {
  float f=choice_a;
  if(flag) { f=choice_b; if(flag!=1 && flag!=2) f=choice_c; }
  return f;
}
extern "C" uint32_t data_pointer32;
__attribute__((noinline)) static void touch_stack(uint32_t *p) {
  p[0] = 123;
  __asm__ volatile("" : : "r"(p) : "memory");
}
extern "C" int layout_probe(uint32_t *memory) {
  if (sizeof(Base) != 8 || sizeof(void *) != 4)
    return 1;
  if (data_pointer32 != (uint32_t)(uintptr_t)&root)
    return 9;
  if (choose_float(0)!=3.0f || choose_float(1)!=4.0f || choose_float(3)!=5.0f) return 11;
  child.value = 37;
  if (root->read() != 37)
    return 2;
  struct Node {
    Node *next;
    uint32_t value;
  };
  Node *nodes = (Node *)memory;
  nodes[0].next = &nodes[1];
  nodes[1].value = 91;
  if (nodes[0].next->value != 91)
    return 3;
  memory[4] = 0xCAFEBABE;
  nodes[1].next = &nodes[0];
  if (memory[4] != 0xCAFEBABE || nodes[1].value != 91)
    return 4;
  uint32_t escaped[4];
  touch_stack(escaped);
  if (escaped[0] != 123) return 10;
  uint32_t local[4] = {1, 2, 3, 4};
  __builtin_memcpy(memory + 8, local, sizeof(local));
  if (memory[11] != 4)
    return 5;
  // Force libc-size memory lowering, address-returning intrinsics and atomics.
  __builtin_memset(memory + 32, 0x5a, 4096);
  if (memory[32] != 0x5a5a5a5a || memory[1055] != 0x5a5a5a5a)
    return 6;
  static uint32_t ready;
  __atomic_store_n(&ready, 17, __ATOMIC_RELEASE);
  if (__atomic_load_n(&ready, __ATOMIC_ACQUIRE) != 17)
    return 7;
  if (!__builtin_return_address(0))
    return 8;
  return 0;
}
