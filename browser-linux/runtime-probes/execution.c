/* Exercise the real pinned libffi and Emscripten execution mode, without a VM
 * substitute or provider credentials. Use the emulator's compile/link flags. */
#include <emscripten.h>
#include <ffi.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern void sting_worker_yield(void);

EM_JS(void, schedule_cooperative_work, (uintptr_t pointer), {
    queueMicrotask(function() { HEAP32[pointer >>> 2] = 1; });
});

static void require(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "STING_EXECUTION_PROBE_FAILED %s\n", message);
        abort();
    }
}

static uint64_t combine(uint64_t first, uint64_t second)
{
    volatile uint64_t saved = first;
    emscripten_sleep(0);
    return (saved ^ second) + UINT64_C(0x100000001);
}

typedef struct {
    uint64_t first;
    uint64_t second;
} Pair;

static Pair transform(Pair pair, uint64_t delta)
{
    emscripten_sleep(0);
    pair.first += delta;
    pair.second ^= delta;
    return pair;
}

static uint64_t sum(unsigned int count, ...)
{
    va_list args;
    uint64_t result = 0;
    unsigned int i;

    va_start(args, count);
    for (i = 0; i < count; i++) {
        emscripten_sleep(0);
        result += va_arg(args, uint64_t);
    }
    va_end(args);
    return result;
}

static void callback(ffi_cif *cif, void *result, void **arguments, void *opaque)
{
    uint64_t argument = *(uint64_t *)arguments[0];
    uint64_t delta = *(uint64_t *)opaque;

    emscripten_sleep(0);
    *(uint64_t *)result = argument + delta;
}

static __thread jmp_buf escape;

static void jump_after_suspend(void)
{
    emscripten_sleep(0);
    longjmp(escape, 23);
}

static void exercise(void)
{
    uint64_t first = UINT64_C(0xfedcba9876543210);
    uint64_t second = UINT64_C(0x1020304050607080);
    uint64_t result = 0;
    ffi_cif cif;
    ffi_type *integers[] = {&ffi_type_uint64, &ffi_type_uint64};
    void *integer_values[] = {&first, &second};
    ffi_type *pair_members[] = {&ffi_type_uint64, &ffi_type_uint64, NULL};
    ffi_type pair_type = {0, 0, FFI_TYPE_STRUCT, pair_members};
    ffi_type *pair_arguments[] = {&pair_type, &ffi_type_uint64};
    Pair pair = {first, second}, transformed;
    void *pair_values[] = {&pair, &second};
    unsigned int count = 2;
    ffi_type *var_arguments[] = {&ffi_type_uint32, &ffi_type_uint64,
                                 &ffi_type_uint64};
    void *var_values[] = {&count, &first, &second};
    ffi_closure *closure;
    void *entry;
    uint64_t (*closure_call)(uint64_t);
    int jumped;
    volatile int cooperative_ready = 0;
    volatile uint64_t yield_canary = UINT64_C(0x8765432101234567);

    schedule_cooperative_work((uintptr_t)&cooperative_ready);
    sting_worker_yield();
    require(cooperative_ready == 1, "worker yield executes pending event-loop work");
    require(yield_canary == UINT64_C(0x8765432101234567),
            "worker yield preserves the native C stack");

    require(ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2, &ffi_type_uint64,
                         integers) == FFI_OK, "prepare i64");
    ffi_call(&cif, FFI_FN(combine), &result, integer_values);
    require(result == (first ^ second) + UINT64_C(0x100000001),
            "i64 suspension and C stack");

    require(ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 2, &pair_type,
                         pair_arguments) == FFI_OK, "prepare struct");
    ffi_call(&cif, FFI_FN(transform), &transformed, pair_values);
    require(transformed.first == first + second &&
            transformed.second == (second ^ second), "struct ABI suspension");

    require(ffi_prep_cif_var(&cif, FFI_DEFAULT_ABI, 1, 3, &ffi_type_uint64,
                             var_arguments) == FFI_OK, "prepare varargs");
    ffi_call(&cif, FFI_FN(sum), &result, var_values);
    require(result == first + second, "varargs suspension");

    require(ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 1, &ffi_type_uint64,
                         integers) == FFI_OK, "prepare closure");
    closure = ffi_closure_alloc(sizeof(*closure), &entry);
    require(closure != NULL, "allocate closure");
    require(ffi_prep_closure_loc(closure, &cif, callback, &second,
                                 entry) == FFI_OK, "prepare closure entry");
    closure_call = (uint64_t (*)(uint64_t))entry;
    require(closure_call(first) == first + second, "closure suspension");
    ffi_closure_free(closure);

    require(ffi_prep_cif(&cif, FFI_DEFAULT_ABI, 0, &ffi_type_void,
                         NULL) == FFI_OK, "prepare longjmp");
    jumped = setjmp(escape);
    if (jumped == 0) {
        ffi_call(&cif, FFI_FN(jump_after_suspend), NULL, NULL);
        require(0, "longjmp returned");
    }
    require(jumped == 23, "longjmp across suspended FFI");
}

static void exercise_high_addresses(void)
{
    struct HighCall {
        ffi_cif cif;
        ffi_type integer;
        ffi_type *types[2];
        void *values[2];
        uint64_t first, second, result;
    };
    const size_t offset = UINT32_C(0x80000000);
    unsigned char *arena = malloc(offset + sizeof(struct HighCall));
    struct HighCall *call;

    require(arena != NULL, "reserve actual high-address arena");
    call = (struct HighCall *)(arena + offset);
    require((uintptr_t)call >= UINT32_C(0x80000000),
            "exercise pointer sign-bit boundary");
    call->integer = ffi_type_uint64;
    call->first = UINT64_C(0xfedcba9876543210);
    call->second = UINT64_C(0x1020304050607080);
    call->result = 0;
    call->types[0] = call->types[1] = &call->integer;
    call->values[0] = &call->first;
    call->values[1] = &call->second;
    require(ffi_prep_cif(&call->cif, FFI_DEFAULT_ABI, 2, &call->integer,
                         call->types) == FFI_OK, "prepare high-address cif");
    ffi_call(&call->cif, FFI_FN(combine), &call->result, call->values);
    require(call->result == (call->first ^ call->second) + UINT64_C(0x100000001),
            "high-address cif, descriptors, arguments and result");
    free(arena);
}

static void *worker(void *opaque)
{
    exercise();
    return NULL;
}

int main(void)
{
    pthread_t first, second;

    require(pthread_create(&first, NULL, worker, NULL) == 0, "first pthread");
    require(pthread_create(&second, NULL, worker, NULL) == 0, "second pthread");
    exercise();
    require(pthread_join(first, NULL) == 0, "join first pthread");
    require(pthread_join(second, NULL) == 0, "join second pthread");
    exercise_high_addresses();
    puts("STING_EXECUTION_PROBE_OK main+pthreads ffi64 struct varargs closure longjmp high-address");
    return 0;
}
