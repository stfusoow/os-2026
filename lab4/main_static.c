#include "common.h"
#include "contracts.h"

int main(void) {
    char line[256];
    write_str(STDOUT_FILENO, "Команды: 1 a b e - интеграл sin(x); 2 a b - площадь; Ctrl+D - выход\n");
    while (read_line(line, sizeof line))
        run_command(line, sin_integral, area);
    return 0;
}
