/* BUG-018 — every ray cast runs part of a Havok constructor in the SecuROM interpreter (v1.0-code builds).
 * See verification/BUG-018.md.
 *
 * Every ray cast builds an hkpGroupFilter (an RTTI name) on the stack and calls its constructor through a
 * one-instruction thunk, ESI = the object. In v1.1 the constructor is native. In v1.0 code it calls the base
 * constructor and stores the first vtable natively, then runs its other stores in the SecuROM interpreter:
 * about 260 µs a call in a DLC mission, where a frame casts 10 to 50 rays. The hook gives v1.0-code builds
 * v1.1's constructor (m2_physics_group_filter_construct). Sites from m2-sdk (m2_physics.h); in the v1.0
 * reference builds the thunk is 0x006AEF70 and the body 0x03490000. A v1.1-code build is skipped: its
 * constructor is native already.
 *
 * What the interpreter stores cannot be read from the image. So the hook proves on the running game that the
 * two constructors agree before it uses v1.1's: for the first VERIFY_CALLS calls it runs the game's own
 * constructor, builds v1.1's on a copy of the object as it was before the call, and compares every byte of
 * the object. When all agree it switches to v1.1's; at the first difference it keeps the game's own for the
 * rest of the session and logs the dwords that differ. */
#include "../src/fixpack.h"

#include <string.h>

/* The three callers' objects are 0x100 bytes or more (FUN_00413310 allocates 0x100 for one; the two ray
 * casts build theirs on the stack and write +0x100). v1.1's constructor writes nothing past +0xB3; the
 * comparison covers the whole 0x100, so a store of the interpreter's past +0xB3 counts as a difference. */
#define OBJECT_BYTES 0x100
#define VERIFY_CALLS 64
/* Differing dwords logged at most. */
#define LOGGED_DIFFERENCES 16

enum { STATE_VERIFY, STATE_NATIVE, STATE_ORIGINAL };
static volatile LONG g_state = STATE_VERIFY;
static volatile LONG g_matched;
static m2_group_filter_sites g_sites;

/* The MinHook trampoline: the game's constructor, entered with ESI = the object. */
void* bug018_orig;
void bug018_stub(void);
void __cdecl bug018_call_original(void* object);
void* __cdecl bug018_on_construct(unsigned char* object) __attribute__((used));

/* bug018_stub, the hook: entered as the thunk is, ESI = the object and the return address on the stack. It
 * leaves what v1.1's constructor leaves: EAX = ECX = the object, EBX, ESI, EDI, EBP and EDX as they were.
 * None of the callers reads the flags afterwards.
 * bug018_call_original(object): the game's constructor on `object`, ESI set as its callers set it. */
__asm__(".text\n"
        ".globl _bug018_stub\n"
        "_bug018_stub:\n"
        "    pushl %edx\n"
        "    pushl %esi\n"
        "    call _bug018_on_construct\n"
        "    addl $4, %esp\n"
        "    popl %edx\n"
        "    movl %eax, %ecx\n"
        "    ret\n"
        ".globl _bug018_call_original\n"
        "_bug018_call_original:\n"
        "    pushl %ebx\n"
        "    pushl %esi\n"
        "    pushl %edi\n"
        "    pushl %ebp\n"
        "    movl 20(%esp), %esi\n"
        "    call *_bug018_orig\n"
        "    popl %ebp\n"
        "    popl %edi\n"
        "    popl %esi\n"
        "    popl %ebx\n"
        "    ret\n");

static unsigned long dword_at(const unsigned char* b, int at) {
    unsigned long v;
    memcpy(&v, b + at, sizeof v);
    return v;
}

static void report_difference(const unsigned char* before, const unsigned char* game, const unsigned char* v11) {
    int at, logged = 0, differing = 0;
    for (at = 0; at < OBJECT_BYTES; at += 4) {
        if (dword_at(game, at) == dword_at(v11, at)) continue;
        differing++;
        if (logged < LOGGED_DIFFERENCES) {
            m2_logf("BUG-018:   +0x%02X before %08lX, the game's constructor %08lX, v1.1's %08lX", at,
                    dword_at(before, at), dword_at(game, at), dword_at(v11, at));
            logged++;
        }
    }
    m2_logf("BUG-018: NOT APPLIED: the game's constructor and v1.1's differ in %d dwords of the object after %ld "
            "matching calls; the game's own constructor stays in use",
            differing, (long)g_matched);
}

void* __cdecl bug018_on_construct(unsigned char* object) {
    unsigned char before[OBJECT_BYTES], v11[OBJECT_BYTES];
    LONG state = g_state;
    if (state == STATE_NATIVE) {
        m2_physics_group_filter_construct(object);
        return object;
    }
    if (state == STATE_ORIGINAL) {
        bug018_call_original(object);
        return object;
    }
    memcpy(before, object, OBJECT_BYTES);
    bug018_call_original(object);
    memcpy(v11, before, OBJECT_BYTES);
    m2_physics_group_filter_construct(v11);
    if (memcmp(v11, object, OBJECT_BYTES) != 0) {
        if (InterlockedExchange(&g_state, STATE_ORIGINAL) != STATE_ORIGINAL) report_difference(before, object, v11);
        return object;
    }
    if (InterlockedIncrement(&g_matched) == VERIFY_CALLS &&
        InterlockedCompareExchange(&g_state, STATE_NATIVE, STATE_VERIFY) == STATE_VERIFY) {
        m2_logf("BUG-018: the game's constructor and v1.1's left the same %d bytes in %d objects; using v1.1's",
                OBJECT_BYTES, VERIFY_CALLS);
    }
    return object;
}

int bug_018_install(void) {
    g_sites.size = sizeof g_sites;
    if (!m2_physics_group_filter_sites(&g_sites)) {
        m2_logf("BUG-018: %s", m2_physics_last_error());
        return FIXPACK_FAILED;
    }
    if (!g_sites.interpreted) {
        m2_logf("BUG-018  skipped (the constructor at %p is native in this build)", g_sites.body);
        return FIXPACK_SKIPPED;
    }
    if (!m2_hook_attach(g_sites.ctor, (void*)bug018_stub, &bug018_orig)) {
        m2_logf("BUG-018: the hook on the constructor thunk %p would not attach", g_sites.ctor);
        return FIXPACK_FAILED;
    }
    m2_logf("BUG-018: constructor thunk %p, interpreted body %p, base constructor %p; checking %d calls against "
            "v1.1's constructor",
            g_sites.ctor, g_sites.body, g_sites.base_ctor, VERIFY_CALLS);
    return FIXPACK_ARMED;
}
