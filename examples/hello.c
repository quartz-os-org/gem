#include <stdio.h>

int main(void)
{
    puts("Hello from a quartz gem.");
    return fflush(stdout) == EOF;
}
