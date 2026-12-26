; Pure x64 tail-jump thunks for all System32\xinput1_4.dll exports (named + undocumented ordinals).
EXTERN g_real_XInputGetState:QWORD
EXTERN g_real_XInputSetState:QWORD
EXTERN g_real_XInputGetCapabilities:QWORD
EXTERN g_real_XInputEnable:QWORD
EXTERN g_real_XInputGetBatteryInformation:QWORD
EXTERN g_real_XInputGetKeystroke:QWORD
EXTERN g_real_XInputGetAudioDeviceIds:QWORD
EXTERN g_real_Ord100:QWORD
EXTERN g_real_Ord101:QWORD
EXTERN g_real_Ord102:QWORD
EXTERN g_real_Ord103:QWORD
EXTERN g_real_Ord104:QWORD
EXTERN g_real_Ord108:QWORD
EXTERN g_real_Ord109:QWORD

EXTERN EnsureRealXInputLoaded:PROC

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
    call EnsureRealXInputLoaded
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
    mov eax, 1167 ; ERROR_DEVICE_NOT_CONNECTED
    ret
proxy_&name ENDP
ENDM

MAKE_THUNK XInputGetState
MAKE_THUNK XInputSetState
MAKE_THUNK XInputGetCapabilities
MAKE_THUNK XInputEnable
MAKE_THUNK XInputGetBatteryInformation
MAKE_THUNK XInputGetKeystroke
MAKE_THUNK XInputGetAudioDeviceIds
MAKE_THUNK Ord100
MAKE_THUNK Ord101
MAKE_THUNK Ord102
MAKE_THUNK Ord103
MAKE_THUNK Ord104
MAKE_THUNK Ord108
MAKE_THUNK Ord109

END
