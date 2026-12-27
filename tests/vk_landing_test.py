"""runtime/nvn_vk_landing.c (readable memory past the compiling threads' stack tops) and runtime/nvn_vk_skip.inc (the pipelines a
graphics driver's compiler crashed on, vulkan_skip_auto.txt), built into two small programs (Windows). There is no GeForce RTX 50
card here: a made-up reader stands in for its driver (after OpenSmash Ultimate's tests/test_vk_stack_landing.py), and the game's
flaming hammer itself is NOT reproduced.
    python tests/vk_landing_test.py          (RECOMP_CLANG: the compiler, default C:\\llvm-9.0.0\\bin\\clang.exe, else clang)"""
import os
import shutil
import subprocess
import sys
import tempfile

RT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'runtime')
CLANG = os.environ.get('RECOMP_CLANG') or next((c for c in (r'C:\llvm-9.0.0\bin\clang.exe',) if os.path.exists(c)), 'clang')

LANDING = r'''
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
HANDLE vk_landing_thread(SIZE_T, DWORD, LPTHREAD_START_ROUTINE, void *);
void vk_landing_card(int); void vk_landing_report(void (*)(const char *));
static volatile LONG faults, fine; static volatile unsigned last;
static __declspec(noinline) unsigned past(const unsigned char *p) { return *(volatile const unsigned *)p; }
static LONG only_ours(EXCEPTION_POINTERS *e) { return e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH; }
static DWORD WINAPI worker(void *arg) {
    const unsigned char *top = (const unsigned char *)((NT_TIB *)NtCurrentTeb())->StackBase;
    __try { last = past(top + (size_t)arg); InterlockedIncrement(&fine); } __except (only_ours(GetExceptionInformation())) { InterlockedIncrement(&faults); }
    Sleep(200); return 0;
}
static void say(const char *t) { printf("%s", t); }
int main(int argc, char **argv) {
    HANDLE t[17]; vk_landing_card(atoi(argv[1]));
    for (int i = 0; i < 17; i++) t[i] = vk_landing_thread(0, 0, worker, (void *)(size_t)strtoull(argv[2], NULL, 0));
    WaitForMultipleObjects(17, t, TRUE, INFINITE);
    printf("%ld %ld %08x\n", fine, faults, last); vk_landing_report(say); return 0;
}
'''
SKIP = r'''
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static struct { struct { unsigned vendorID; } props; } V;
static const char *vkc_dir(void) { return "."; }
static uint64_t fnv(uint64_t h, const void *p, size_t n) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001B3ULL; return h; }
#include "nvn_vk_skip.inc"
static HANDLE go, up;
static DWORD WINAPI other(void *a) { making_begin("pipeline", (uint64_t)(uintptr_t)a, 1, 2); ReleaseSemaphore(up, 1, NULL); WaitForSingleObject(go, INFINITE); making_end(); return 0; }
static void say(const char *t) { printf("%s", t); }
int main(int argc, char **argv) {      /* argv: module, how many other threads are compiling, does this one */
    int n = atoi(argv[2]), own = atoi(argv[3]); HANDLE t[8];
    go = CreateEventA(NULL, TRUE, FALSE, NULL); up = CreateSemaphoreA(NULL, 0, 8, NULL);
    printf("%d %d %d %d %d\n", vk_left_out(0x77, 0, 0), vk_left_out(0x10, 0x20, 1), vk_left_out(0x10, 0x21, 1), vk_left_out(0, 0, 1), vk_left_out(0x5, 0x77, 1));
    for (int i = 0; i < n; i++) { t[i] = CreateThread(NULL, 0, other, (void *)(uintptr_t)(0xa0 + i), 0, NULL); WaitForSingleObject(up, INFINITE); }
    making_begin("pipeline", 1, 1, 1); making_end();
    if (own) making_begin("pipeline", vk_pair_id(0x10, 0x20), 0x10, 0x20);
    nvn_vk_crash_note(argv[1]); nvn_vk_report_compiles(say);
    SetEvent(go); if (n) WaitForMultipleObjects((DWORD)n, t, TRUE, INFINITE); return 0;
}
'''
bad = 0


def check(ok, what, more=''):
    global bad
    print('ok   ' if ok else 'FAIL ', what, '' if ok else more, flush=True)
    bad += not ok


def main():
    d = tempfile.mkdtemp(prefix='vkland')
    try:
        def build(name, text, *src):
            c = os.path.join(d, name + '.c')
            open(c, 'w').write(text)
            subprocess.run([CLANG, '-O1', '-w', '-fms-extensions', '-D_CRT_SECURE_NO_WARNINGS', '-I', RT, c, *src, '-o', os.path.join(d, name + '.exe')], check=True)
        land = os.path.join(RT, 'nvn_vk_landing.c')
        build('landing', LANDING, land)
        build('skip', SKIP, land)

        def run(name, *a, **env):
            e = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
            r = subprocess.run([os.path.join(d, name + '.exe'), *map(str, a)], cwd=d, env={**e, **env}, capture_output=True, text=True, timeout=60)
            return r.stdout if not r.returncode else 'EXIT %x %s' % (r.returncode, r.stdout + r.stderr)
        for off in ('4', '0x10004', hex(15 << 20)):
            o = run('landing', 1, off)
            check(o.startswith('17 0 ffffffff'), 'NVIDIA: a read at the stack top + %s goes on, ones there' % off, o)
        o = run('landing', 1, '0x1000004')
        check(o.startswith('0 17 ') and 'at the stack top + 0x1000004' in o, 'past the 16 MB: the fault is named', o)
        o = run('landing', 0, '4')
        check(o == '0 17 00000000\n', 'another card: threads as before, no report line (the read faults)', o)
        check(run('landing', 0, '4', SSBU_VK_STACK_LANDING='2').startswith('17 0 ffffffff'), 'SSBU_VK_STACK_LANDING=2: on any card')
        check(run('landing', 1, '4', SSBU_VK_STACK_LANDING='0') == '0 17 00000000\n', 'SSBU_VK_STACK_LANDING=0: off on NVIDIA')

        f = os.path.join(d, 'vulkan_skip_auto.txt')
        first = lambda o: [l for l in o.splitlines() if l[:1] in '01' and len(l) == 9][:1]
        o = run('skip', 'ssbu_native.exe', 0, 1)
        check(first(o) == ['0 0 0 0 0'] and not os.path.exists(f), "the game's own crash: nothing is written", o)
        check('pipeline ' in o and 'fragment stage 0000000000000020' in o, 'the crash report names what was being made', o)
        run('skip', 'nvgpucomp64.dll', 2, 0)
        check(not os.path.exists(f), 'several being made, none by the crashed thread: nothing is written')
        run('skip', 'NVGPUCOMP64.dll', 2, 1, SSBU_VK_AUTO_SKIP='0')
        check(not os.path.exists(f), 'SSBU_VK_AUTO_SKIP=0: nothing is written')
        run('skip', 'NVGPUCOMP64.dll', 2, 1)
        check(os.path.exists(f) and len(open(f).read().split()) == 1, "the crashed thread's own pipeline is written, whatever the others make")
        o = run('skip', 'nvgpucomp64.dll', 0, 1)
        check(first(o) == ['0 1 0 0 0'] and '1 pipelines the graphics driver crashed on' in o, 'the next start leaves out that pair and no other', o)
        check(len(open(f).read().split()) == 1, 'the same one is not written twice')
        check(first(run('skip', 'x', 0, 0, SSBU_VK_AUTO_SKIP='0')) == ['0 0 0 0 0'], 'SSBU_VK_AUTO_SKIP=0: the file is not read')
        os.remove(f)
        run('skip', 'nvgpucomp64.dll', 1, 0)
        check(open(f).read().split() == ['00000000000000a0'], 'one alone being made on another thread: that one')
        os.remove(f)
        check(first(run('skip', 'x', 0, 0, SSBU_VK_SKIP_PIPE='77, 5;')) == ['1 0 0 0 1'], 'SSBU_VK_SKIP_PIPE: by hand, a stage leaves out all its pairs')
    finally:
        shutil.rmtree(d, ignore_errors=True)
    print('%d failed' % bad if bad else 'all passed')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main() if os.name == 'nt' else print('Windows only') or 0)
