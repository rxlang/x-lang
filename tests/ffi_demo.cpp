#include "abi2.h"
#include <string>

static int ffi_add(int a, int b) { return a + b; }
static std::string ffi_greet(std::string s) { return "hello " + s; }
static double ffi_hypot(double a, double b) { return a*a + b*b; }

extern "C" void lax_extension_register(LaxVM* vm) {
    XEN_EXPORT_FN("ffidemo", ffi_add)
    XEN_EXPORT_FN("ffidemo", ffi_greet)
    XEN_EXPORT_FN("ffidemo", ffi_hypot)
}
