// The game's string hash (bStringHash), as XtendedInput's tables in this folder use it. Included once, by Input.ixx.
#pragma once
int bStringHash(const char* a1)
{
    int result = -1;
    for (const char* p = a1; *p; ++p) result = *p + 33 * result;
    return result;
}
