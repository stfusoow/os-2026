#include <dlfcn.h>
#include <stdlib.h>
#include "common.h"

static const char *paths[] = {"./libimpl1.so", "./libimpl2.so"};

typedef struct {
    void *handle;
    sin_integral_fn sin_integral;
    area_fn area;
} Library;

static void *load_symbol(void *handle, const char *name) {
    void *sym = dlsym(handle, name);
    if (!sym) {
        write_str(STDERR_FILENO, "dlsym: ");
        write_str(STDERR_FILENO, dlerror());
        write_str(STDERR_FILENO, "\n");
        _exit(EXIT_FAILURE);
    }
    return sym;
}

static Library load_library(const char *path) {
    Library lib;
    lib.handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!lib.handle) {
        write_str(STDERR_FILENO, "dlopen: ");
        write_str(STDERR_FILENO, dlerror());
        write_str(STDERR_FILENO, "\n");
        _exit(EXIT_FAILURE);
    }
    *(void **)&lib.sin_integral = load_symbol(lib.handle, "sin_integral");
    *(void **)&lib.area = load_symbol(lib.handle, "area");
    return lib;
}

int main(void) {
    int current = 0;
    Library lib = load_library(paths[current]);
    char line[256];

    write_str(STDOUT_FILENO, "Команды: 0 - сменить реализацию; 1 a b e - интеграл sin(x); "
         "2 a b - площадь; Ctrl+D - выход\n");
    while (read_line(line, sizeof line)) {
        float value;
        if (parse_args(line, &value, 1) == 1 && value == 0) {
            dlclose(lib.handle);
            current = !current;
            lib = load_library(paths[current]);
            write_str(STDOUT_FILENO, current ? "Реализация №2\n" : "Реализация №1\n");
        } else {
            run_command(line, lib.sin_integral, lib.area);
        }
    }
    dlclose(lib.handle);
    return 0;
}
