#pragma once

// UniqueHandle (moves, one close, INVALID_HANDLE_VALUE as no handle, many handles) and ComApartment (TryEnter on a
// fresh thread, nested, on a thread of the other model, many times).
int TestWin32Resources();
