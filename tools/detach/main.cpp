#include <cstdio>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: realm_detach <command> [args...]\n");
        return 2;
    }
    if (::setsid() < 0) {
        std::perror("realm_detach: setsid");
        return 1;
    }
    ::execvp(argv[1], &argv[1]);
    std::perror("realm_detach: execvp");
    return 127;
}
