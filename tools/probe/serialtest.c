/*
 * serialtest -- validate debug.lib's KPrintF over amiberry's serial-to-TCP
 * redirect (serial_port=TCP:// in the .uae config -> host connects to
 * port 1234). Standalone probe before wiring KPrintF into the real
 * driver/server code.
 */
#include <exec/types.h>
#include <proto/exec.h>
#include <clib/debug_protos.h>

int main(void)
{
    int i;
    KPrintF((CONST_STRPTR)"serialtest: hello over KPrintF\n");
    for (i = 0; i < 5; i++)
        KPrintF((CONST_STRPTR)"serialtest: count=%ld\n", (LONG)i);
    return 0;
}
