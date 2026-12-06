#include <stdio.h>
FILE *popen(const char *cmd, const char *mode) { (void)cmd; (void)mode; return NULL; }
int pclose(FILE *f) { (void)f; return -1; }
unsigned int _newlib_heap_size_user = 64 * 1024 * 1024;
