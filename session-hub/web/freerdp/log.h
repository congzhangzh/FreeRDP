#include <stdio.h>
#define FREERDP_TAG(name) name
#define WLog_WARN(tag, ...) ((void)fprintf(stderr, __VA_ARGS__), (void)fputc('\n', stderr))
#define WLog_ERR WLog_WARN
