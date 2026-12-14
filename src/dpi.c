#ifdef _WIN32
#include <windows.h>
void set_dpi_mode(void)
{
    typedef BOOL (WINAPI *SetMode)(HANDLE);
    union { FARPROC addr; SetMode set; } fn;
    fn.addr=GetProcAddress(GetModuleHandleW(L"user32.dll"),"SetProcessDpiAwarenessContext");
    if (fn.set) fn.set((HANDLE)(INT_PTR)-1);
}
#endif
