#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
int main(void)
{
    char result[128];
    size_t length = sizeof(result);
    char request[] = "call-inventory";
    if (sysctlbyname("kern.mapple_modem", result, &length, request, strlen(request))) {
        perror("call inventory");
        return 1;
    }
    if (!length || length > sizeof(result) || result[length-1]) return 1;
    printf("Modem call inventory: %s\n", result);
    length = sizeof(result);
    int ready, token;
    if (sysctlbyname("kern.mapple_modem", result, &length, NULL, 0) ||
        !length || length > sizeof(result) || result[length-1] ||
        sscanf(result,"%d %d",&ready,&token) != 2) return 1;
    printf("Modem %s, voice call %s\n",ready ? "ready" : "starting",token ? "present" : "idle");
    return !ready;
}
