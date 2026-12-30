/*
 * PROJECT:    NanaZip Platform User Library (K7User)
 * FILE:       K7UserModernTaskDialog.h
 * PURPOSE:    Internal dynamic invocation for TaskDialogIndirect
 *
 * LICENSE:    The MIT License
 */

#ifndef K7_USER_MODERN_TASK_DIALOG
#define K7_USER_MODERN_TASK_DIALOG

#include <Windows.h>
#include <CommCtrl.h>

// This header is shared by K7UserModern.cpp and the modern File Manager code.
// TaskDialogIndirect only exists in comctl32.dll version 6, and the import
// library binds it by ordinal, so calling it directly makes the importing
// module fail to load on systems that only have the legacy comctl32.dll.
// Load the system copy of comctl32.dll on demand and resolve the function by
// name instead, so callers can fall back when it is unavailable.

namespace K7UserModernTaskDialogInternal
{
    inline HRESULT Invoke(
        _In_ const TASKDIALOGCONFIG* TaskConfig,
        _Out_opt_ int* Button,
        _Out_opt_ int* RadioButton,
        _Out_opt_ BOOL* VerificationChecked)
    {
        HMODULE ModuleHandle = ::LoadLibraryExW(
            L"comctl32.dll",
            nullptr,
            LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!ModuleHandle)
        {
            DWORD ErrorCode = ::GetLastError();
            return ErrorCode
                ? HRESULT_FROM_WIN32(ErrorCode)
                : E_FAIL;
        }

        using TaskDialogIndirectProc = HRESULT (WINAPI*)(
            const TASKDIALOGCONFIG*,
            int*,
            int*,
            BOOL*);

        TaskDialogIndirectProc ProcAddress =
            reinterpret_cast<TaskDialogIndirectProc>(
                ::GetProcAddress(ModuleHandle, "TaskDialogIndirect"));

        HRESULT Result = ProcAddress
            ? ProcAddress(
                TaskConfig,
                Button,
                RadioButton,
                VerificationChecked)
            : HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);

        ::FreeLibrary(ModuleHandle);

        return Result;
    }
}

#endif // !K7_USER_MODERN_TASK_DIALOG
