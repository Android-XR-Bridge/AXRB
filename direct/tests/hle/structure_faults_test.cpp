// HLE runtime test: LD2, LD3, LD4, ST2, ST3 and ST4 (multiple structures) across
// the border of two pages of which one is protected, with the guest's own
// SIGSEGV handler (AXRB_DIRECT_STRUCTURES, UserConfig::whole_structure_accesses).
// The handler notes the address and code it gets and jumps out. Checked are the
// fault, which must be the first element that cannot be accessed, and what is
// loaded or stored: all of it without a fault, and up to there with one. (The
// handler does not return to the instruction: the runtime raises a fault when
// the translated block is over, and the registers are then those behind it.)
// An ARM64 shared library built with the NDK; run with
//   axrb-direct --hle libaxrb_structure_faults_test.so --hle-entry axrb_structure_faults_test
// In the build: the tests "structure-faults" and "structure-faults-elements"
// (without the option). It returns the number of failures.

#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <initializer_list>

namespace {

int failures = 0, handled = 0;
uint8_t* memory = nullptr;
size_t page = 0;

sigjmp_buf behind;
volatile int faults = 0;
volatile uintptr_t fault_address = 0;
volatile int fault_code = 0;

void on_fault(int, siginfo_t* info, void*) {
    faults = faults + 1;
    fault_address = reinterpret_cast<uintptr_t>(info->si_addr);
    fault_code = info->si_code;
    siglongjmp(behind, 1);
}

struct Registers {
    uint8_t v[4][16];
};

using Run = void (*)(uint8_t* memory, Registers* registers);
struct Form {
    const char* name;
    bool load;
    int structure, element, bytes;  // of a structure, an element and a register
    Run run;
};

#define FORM(instruction, structure, arrangement, element, bytes, list) \
    {#instruction "." #arrangement, #instruction[0] == 'l', structure, element, bytes, [](uint8_t* at, Registers* r) { \
         __asm__ volatile("ld1 {v0.16b-v3.16b}, [%1]\n" #instruction " {" list "}, [%0]\nst1 {v0.16b-v3.16b}, [%1]\n" \
                          : : "r"(at), "r"(r) : "v0", "v1", "v2", "v3", "memory"); \
     }}
#define TWO(a) "v0." #a ", v1." #a
#define THREE(a) TWO(a) ", v2." #a
#define FOUR(a) THREE(a) ", v3." #a
#define FORMS(a, element, bytes) \
    FORM(ld2, 2, a, element, bytes, TWO(a)), FORM(ld3, 3, a, element, bytes, THREE(a)), FORM(ld4, 4, a, element, bytes, FOUR(a)), \
        FORM(st2, 2, a, element, bytes, TWO(a)), FORM(st3, 3, a, element, bytes, THREE(a)), FORM(st4, 4, a, element, bytes, FOUR(a))

const Form kForms[] = {FORMS(8b, 1, 8), FORMS(16b, 1, 16), FORMS(4h, 2, 8), FORMS(8h, 2, 16), FORMS(2s, 4, 8), FORMS(4s, 4, 16), FORMS(2d, 8, 16)};

void check(const Form& form, int offset, bool second_protected, int protection) {
    static uint8_t before[256], expected[256];
    uint8_t* const at = memory + page + offset;
    uint8_t* const around = memory + page - 128;
    const int size = form.structure * form.bytes;
    for (int i = 0; i < 256; ++i) around[i] = before[i] = static_cast<uint8_t>(i * 7 + offset * 13 + form.structure);
    memcpy(expected, before, sizeof expected);
    Registers r, want;
    for (int i = 0; i < 64; ++i) (&r.v[0][0])[i] = static_cast<uint8_t>(200 - i * 3);
    want = r;
    if (form.load)
        for (int s = 0; s < form.structure; ++s) memset(want.v[s], 0, 16);

    // Element by element, and the first that cannot be accessed.
    const bool faulting_page = !(form.load && protection == PROT_READ);
    bool faulting = false;
    int first = 0;  // from the border
    for (int i = 0; i < size / form.element; ++i) {
        const int from = offset + i * form.element, to = from + form.element - 1;
        const bool touches = second_protected ? to >= 0 : from < 0;
        if (!faulting && touches && faulting_page) faulting = true, first = from;
        uint8_t* const lane = want.v[i % form.structure] + i / form.structure * form.element;
        if (form.load) memcpy(lane, before + 128 + from, form.element);
        else memcpy(expected + 128 + from, lane, form.element);
    }

    mprotect(memory + (second_protected ? page : 0), page, protection);
    faults = 0;
    if (sigsetjmp(behind, 1) == 0) form.run(at, &r);
    const int count = faults;
    mprotect(memory, 2 * page, PROT_READ | PROT_WRITE);
    handled += count != 0;
    const char* wrong = nullptr;
    if (count != faulting) wrong = "number of faults";
    // (Of an element across the border, a processor reports the first byte behind it.)
    else if (faulting && fault_address - reinterpret_cast<uintptr_t>(memory + page + first) >= static_cast<uintptr_t>(form.element)) wrong = "si_addr";
    else if (faulting && fault_code != SEGV_ACCERR) wrong = "si_code";
    else if (!faulting && memcmp(&r, &want, sizeof r)) wrong = "registers";
    else if (memcmp(around, expected, faulting ? 128 + first : sizeof expected)) wrong = "memory";
    else if (faulting && memcmp(around + 128 + offset + size, before + 128 + offset + size, sizeof before - 128 - offset - size)) wrong = "memory behind";
    if (wrong && ++failures <= 20) {
        printf("FAIL %s at %d of the border, %s page %s: %s (%d faults, first at %ld, expected %d)\n", form.name, offset, second_protected ? "second" : "first",
               protection == PROT_READ ? "read-only" : "protected", wrong, count, static_cast<long>(fault_address - reinterpret_cast<uintptr_t>(memory + page)), first);
        fflush(stdout);
    }
}

}  // namespace

extern "C" __attribute__((visibility("default"))) int axrb_structure_faults_test() {
    page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    memory = static_cast<uint8_t*>(mmap(nullptr, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (memory == MAP_FAILED) return 1;
    struct sigaction action {}, old {};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &action, &old);
    int runs = 0;
    for (const Form& form : kForms) {
        const int size = form.structure * form.bytes;
        for (const int offset : {-size, -size + 1, -size + form.element, -size / 2 - 1, -size / 2, -form.element, -1, 0})
            for (const bool second : {false, true})
                for (const int protection : {PROT_NONE, PROT_READ}) {
                    check(form, offset, second, protection);
                    ++runs;
                }
    }
    sigaction(SIGSEGV, &old, nullptr);
    munmap(memory, 2 * page);
    printf("%s: %d runs, %d of them faulted\n", failures ? "STRUCTURE_FAULTS_FAIL" : "STRUCTURE_FAULTS_PASS", runs, handled);
    fflush(stdout);
    return failures;
}
