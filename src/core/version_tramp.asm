; Pure x64 tail-jump thunks for all System32\version.dll exports (preserves stack args 5..8).
EXTERN g_real_GetFileVersionInfoA:QWORD
EXTERN g_real_GetFileVersionInfoByHandle:QWORD
EXTERN g_real_GetFileVersionInfoExA:QWORD
EXTERN g_real_GetFileVersionInfoExW:QWORD
EXTERN g_real_GetFileVersionInfoSizeA:QWORD
EXTERN g_real_GetFileVersionInfoSizeExA:QWORD
EXTERN g_real_GetFileVersionInfoSizeExW:QWORD
EXTERN g_real_GetFileVersionInfoSizeW:QWORD
EXTERN g_real_GetFileVersionInfoW:QWORD
EXTERN g_real_VerFindFileA:QWORD
EXTERN g_real_VerFindFileW:QWORD
EXTERN g_real_VerInstallFileA:QWORD
EXTERN g_real_VerInstallFileW:QWORD
EXTERN g_real_VerLanguageNameA:QWORD
EXTERN g_real_VerLanguageNameW:QWORD
EXTERN g_real_VerQueryValueA:QWORD
EXTERN g_real_VerQueryValueW:QWORD

EXTERN EnsureRealVersionLoaded:PROC

.code

MAKE_THUNK MACRO name
PUBLIC proxy_&name
proxy_&name PROC
    mov rax, qword ptr [g_real_&name]
    test rax, rax
    jnz do_jmp_&name
    sub rsp, 28h
    mov [rsp+30h], rcx
    mov [rsp+38h], rdx
    mov [rsp+40h], r8
    mov [rsp+48h], r9
    call EnsureRealVersionLoaded
    mov rcx, [rsp+30h]
    mov rdx, [rsp+38h]
    mov r8,  [rsp+40h]
    mov r9,  [rsp+48h]
    add rsp, 28h
    mov rax, qword ptr [g_real_&name]
    test rax, rax
    jz fail_ret_&name
do_jmp_&name:
    jmp rax
fail_ret_&name:
    xor eax, eax
    ret
proxy_&name ENDP
ENDM

MAKE_THUNK GetFileVersionInfoA
MAKE_THUNK GetFileVersionInfoByHandle
MAKE_THUNK GetFileVersionInfoExA
MAKE_THUNK GetFileVersionInfoExW
MAKE_THUNK GetFileVersionInfoSizeA
MAKE_THUNK GetFileVersionInfoSizeExA
MAKE_THUNK GetFileVersionInfoSizeExW
MAKE_THUNK GetFileVersionInfoSizeW
MAKE_THUNK GetFileVersionInfoW
MAKE_THUNK VerFindFileA
MAKE_THUNK VerFindFileW
MAKE_THUNK VerInstallFileA
MAKE_THUNK VerInstallFileW
MAKE_THUNK VerLanguageNameA
MAKE_THUNK VerLanguageNameW
MAKE_THUNK VerQueryValueA
MAKE_THUNK VerQueryValueW

END
