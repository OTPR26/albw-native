"""ARM64-specific source corrections backed by the existing ARM ABI audit."""
from pathlib import Path


# The ARM32 snapshot sometimes describes a pair of words as one long long,
# or vice versa. On AArch64 these signatures use different registers.
_ABI = {
    # Below VRAM, a negative byte-index offset looks like the u16 flag.
    # The renderer recovers the missing address bit from the mapped regions.
    'func_003FCE5C.c': [
        ('*puVar6 = iVar1 - uVar2;\njoined_r0x003fd018:',
         '*puVar6 = (iVar1 - uVar2) & 0x7fffffffu;\njoined_r0x003fd018:')],
    'func_003DCB78.cpp': [
        ('func_003DDFC8(void*,u32,unsigned long long)', 'func_003DDFC8(void*,u32,u32,u32)'),
        ('func_003DDFC8(bss_007A8798,i,0)', 'func_003DDFC8(bss_007A8798,i,0,0)')],
    'func_001057F4.cpp': [
        ('struct S{u32 pad; long long a;}', 'struct S{u32 pad; void *callback; int context;}'),
        ('func_001057F4(long long a){data_007157F8.a=a;}',
         'func_001057F4(void *cb,int ctx){data_007157F8.callback=cb; data_007157F8.context=ctx;}')],
    'func_003009F4.c': [
        ('int func_001145C0(int param_1,uint param_2)', 'uint func_001145C0(unsigned long long bits)'),
        ('func_001145C0(local_30,local_2c)', 'func_001145C0(((unsigned long long)local_2c << 32) | local_30)')],
    'func_00104F90.c': [
        ('int func_0010639C(undefined4 *param_1,undefined4 param_2,undefined4 param_3)',
         'uint func_0010639C(int *,const uint *,int,int,long long)'),
        ('func_0010639C(&local_20,&local_1c,0xffffffff)',
         'func_0010639C((int *)&local_20,(const uint *)&local_1c,3,0,-1LL)')],
}
# Resource setup uses the native VRAM bank ends but the snapshot pairs
# them with fixed 3DS starts. Derive both starts from the same mapping.
for bank_init in ('0010A574', '0010A644'):
    _ABI[f'{bank_init}_replace_pragma1126.c'] = [
        ('extern int FUN_0010bb14();', 'extern int FUN_0010bb14(unsigned int);\nextern unsigned int albw_vram_base(void);'),
        ('(0x1effffff < *puVar4)', '(albw_vram_base() <= *puVar4)'),
        ('(((uint)0x1F300000u) <= *puVar4)', '((albw_vram_base() + 0x300000u) <= *puVar4)')]

for caller in ('0049AA90', '0049AAC8', '0049AE58'):
    args = 'void*,void*' if caller == '0049AA90' else 'u32,u32'
    _ABI[f'func_{caller}.cpp'] = [
        (f'void func_004964F8(void*,void*,{args},u32,u32)',
         f'u32 func_004964F8(void*,void*,{args},unsigned long long)'),
        ('p->b,0x500,0)', 'p->b,0x500ULL)')]

_SLEEP = []
for name, unit in [('00104338', 'int'), ('0049BCF4', 'uint')]:
    # Some generated callers expect a result from the void sleep operation.
    # Return success explicitly and keep native callers on the single s64 ABI.
    old = f'extern int func_{name}(uint param_1,{unit} param_2);'
    new = (f'extern void func_{name}(long long);\n'
           f'static inline int sleep_words_{name}(uint lo, uint hi) {{\n'
           f'    func_{name}((long long)(((unsigned long long)hi << 32) | lo)); return 0;\n'
           f'}}\n#define func_{name}(lo, hi) sleep_words_{name}((lo), (hi))')
    _SLEEP.append((old, new))


def fix_source(path):
    path = Path(path)
    if path.name in _ABI or (path.suffix == '.c' and 'ghidra_fallback' in path.parts):
        original = text = path.read_text()
        for old, new in _ABI.get(path.name, ()):
            if old not in text and new not in text:
                raise RuntimeError(f'{path.name}: ARM64 call signature changed, review {old}')
            text = text.replace(old, new)
        for old, new in _SLEEP:
            text = text.replace(old, new)
        if text != original:
            path.write_text(text)
    if path.name == 'func_003F9538.c':
        # Effect teardown, EU 003F9518. The virtual deallocator needs the
        # allocation in r1. The snapshot omits it at eight call sites.
        text = path.read_text()
        call = '(**(code **)(*unaff_r7 + 0xc))(unaff_r7);'
        args = ['uVar4'] * 3 + ['*(int *)(param_1 + 0x18)'] + [
            f'*(int *)(puVar7 + {offset})' for offset in ('0x14', '0x28', '0x3c', '0x50')]
        if not text.count(call):
            return
        if text.count(call) != len(args):
            raise RuntimeError('Effect teardown changed; check deallocator arguments')
        for arg in args:
            text = text.replace(call, call[:-2] + ',' + arg + ');', 1)
        path.write_text(text)
        return
    if path.name != 'func_00349214.c':
        return
    old = 'func_00349214(int param_1,uint param_2,float param_3)'
    new = 'func_00349214(int param_1,uint param_2,uint param_3)'
    text = path.read_text()
    if old not in text and new not in text:
        raise RuntimeError('ARM64 player-state prototype changed; re-audit tools/armpatch.py evidence')
    fixed = text.replace(old, new).replace('(param_3 != 0.0)', '(param_3 != 0)')
    if fixed != text:
        path.write_text(fixed)
