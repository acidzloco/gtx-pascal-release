; Export forwarders: each jumps through p_tbl[i], filled from the system d3d12.dll in Init().
EXTERN p_tbl:QWORD
.code
STUB MACRO n
Stub&n PROC
    jmp QWORD PTR [p_tbl + n*8]
Stub&n ENDP
ENDM
STUB 0
STUB 1
STUB 2
STUB 3
STUB 4
STUB 5
STUB 6
STUB 7
STUB 9
STUB 10
STUB 11
STUB 12
STUB 13
STUB 14
STUB 15
STUB 16
STUB 17

; Command-list thunks (MESHEMU_BATCH): save the argument registers, ask ThunkPre(self, slot) for the original
; (it first flushes the list's pending mesh batch), restore, and jump to it.
EXTERN ThunkPre:PROC
THK MACRO n
Thk&n PROC FRAME
    sub rsp, 88h
    .allocstack 88h
    .endprolog
    mov [rsp+20h], rcx
    mov [rsp+28h], rdx
    mov [rsp+30h], r8
    mov [rsp+38h], r9
    movdqu [rsp+40h], xmm0
    movdqu [rsp+50h], xmm1
    movdqu [rsp+60h], xmm2
    movdqu [rsp+70h], xmm3
    mov edx, n
    call ThunkPre
    mov rcx, [rsp+20h]
    mov rdx, [rsp+28h]
    mov r8, [rsp+30h]
    mov r9, [rsp+38h]
    movdqu xmm0, [rsp+40h]
    movdqu xmm1, [rsp+50h]
    movdqu xmm2, [rsp+60h]
    movdqu xmm3, [rsp+70h]
    add rsp, 88h
    jmp rax
Thk&n ENDP
ENDM
THK 0
THK 1
THK 2
THK 3
THK 4
THK 5
THK 6
THK 7
THK 8
THK 9
THK 10
THK 11
THK 12
THK 13
THK 14
THK 15
THK 16
THK 17
THK 18
THK 19
THK 20
THK 21
THK 22
THK 23
THK 24
THK 25
THK 26
THK 27
THK 28
THK 29
THK 30
THK 31
THK 32
THK 33
THK 34
THK 35
THK 36
THK 37
THK 38
THK 39
THK 40
THK 41
THK 42
THK 43
THK 44
THK 45
THK 46
THK 47
THK 48
THK 49
THK 50
THK 51
THK 52
THK 53
THK 54
THK 55
THK 56
THK 57
THK 58
THK 59
THK 60
THK 61
THK 62
THK 63
THK 64
THK 65
THK 66
THK 67
THK 68
THK 69
THK 70
THK 71
THK 72
THK 73
THK 74
THK 75
THK 76
THK 77
THK 78
THK 79
THK 80
THK 81
THK 82
THK 83
THK 84
THK 85
THK 86
THK 87
THK 88
THK 89
THK 90
THK 91
THK 92
THK 93
THK 94
THK 95
.data
PUBLIC thunk_tbl
thunk_tbl LABEL QWORD
    QWORD Thk0
    QWORD Thk1
    QWORD Thk2
    QWORD Thk3
    QWORD Thk4
    QWORD Thk5
    QWORD Thk6
    QWORD Thk7
    QWORD Thk8
    QWORD Thk9
    QWORD Thk10
    QWORD Thk11
    QWORD Thk12
    QWORD Thk13
    QWORD Thk14
    QWORD Thk15
    QWORD Thk16
    QWORD Thk17
    QWORD Thk18
    QWORD Thk19
    QWORD Thk20
    QWORD Thk21
    QWORD Thk22
    QWORD Thk23
    QWORD Thk24
    QWORD Thk25
    QWORD Thk26
    QWORD Thk27
    QWORD Thk28
    QWORD Thk29
    QWORD Thk30
    QWORD Thk31
    QWORD Thk32
    QWORD Thk33
    QWORD Thk34
    QWORD Thk35
    QWORD Thk36
    QWORD Thk37
    QWORD Thk38
    QWORD Thk39
    QWORD Thk40
    QWORD Thk41
    QWORD Thk42
    QWORD Thk43
    QWORD Thk44
    QWORD Thk45
    QWORD Thk46
    QWORD Thk47
    QWORD Thk48
    QWORD Thk49
    QWORD Thk50
    QWORD Thk51
    QWORD Thk52
    QWORD Thk53
    QWORD Thk54
    QWORD Thk55
    QWORD Thk56
    QWORD Thk57
    QWORD Thk58
    QWORD Thk59
    QWORD Thk60
    QWORD Thk61
    QWORD Thk62
    QWORD Thk63
    QWORD Thk64
    QWORD Thk65
    QWORD Thk66
    QWORD Thk67
    QWORD Thk68
    QWORD Thk69
    QWORD Thk70
    QWORD Thk71
    QWORD Thk72
    QWORD Thk73
    QWORD Thk74
    QWORD Thk75
    QWORD Thk76
    QWORD Thk77
    QWORD Thk78
    QWORD Thk79
    QWORD Thk80
    QWORD Thk81
    QWORD Thk82
    QWORD Thk83
    QWORD Thk84
    QWORD Thk85
    QWORD Thk86
    QWORD Thk87
    QWORD Thk88
    QWORD Thk89
    QWORD Thk90
    QWORD Thk91
    QWORD Thk92
    QWORD Thk93
    QWORD Thk94
    QWORD Thk95
END
