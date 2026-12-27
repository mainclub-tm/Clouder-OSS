; clouder.asm - Clouder (.cld) interpreter, x64 MASM, Win32
; Build (x64 Native Tools Command Prompt):
;   ml64 /nologo clouder.asm /link /subsystem:console /stack:16777216 kernel32.lib msvcrt.lib /out:clouder.exe

extrn ExitProcess        : proc
extrn GetCommandLineA    : proc
extrn GetStdHandle       : proc
extrn WriteFile          : proc
extrn ReadFile           : proc
extrn SetConsoleOutputCP : proc
extrn fopen              : proc
extrn fread              : proc
extrn fclose             : proc
extrn _atoi64            : proc
extrn fwrite             : proc
extrn fseek              : proc
extrn ftell              : proc
extrn _getch             : proc
extrn _kbhit             : proc
extrn Sleep              : proc
extrn GetTickCount64     : proc
extrn GetConsoleMode     : proc
extrn SetConsoleMode     : proc
extrn GetLocalTime       : proc
extrn remove             : proc
extrn rename             : proc
extrn _mkdir             : proc
extrn system             : proc
extrn getenv             : proc
; GUI, network and JSON module (clouder_ext.c, clouder_ui.c)
extrn cld_ext_find       : proc
extrn cld_on_die         : proc
; memory manager (clouder_gc.c)
extrn cld_alloc          : proc
extrn cld_alloc_atomic   : proc
extrn cld_gc_init        : proc
extrn cld_intern         : proc

MAX_TOKENS  equ 65536
MAX_VARS    equ 65536
MAX_FUNCS   equ 1024
MAX_ARGS    equ 4096
MAX_DEPTH   equ 5000
MAX_ARRAY   equ 10000000
SRC_MAX     equ 1048576
MAX_IMPORTS equ 64
LINE_MAX    equ 4096

; value types
V_INT       equ 0
V_STR       equ 1
V_ARR       equ 2
V_MAP       equ 3

; statement status
S_NEXT      equ 0
S_BREAK     equ 1
S_CONT      equ 2
S_RET       equ 3

; token kinds (single-char symbols use their ASCII code)
T_EOF       equ 0
T_NUM       equ 1
T_STR       equ 2
T_ID        equ 3
T_FN        equ 200
T_LET       equ 201
T_VAR       equ 202
T_IF        equ 203
T_ELSE      equ 204
T_WHILE     equ 205
T_BREAK     equ 206
T_CONTINUE  equ 207
T_RETURN    equ 208
T_FOR       equ 209
T_IN        equ 210
T_IMPORT    equ 211
T_EQ        equ 300
T_NE        equ 301
T_LE        equ 302
T_GE        equ 303
T_ANDAND    equ 304
T_OROR      equ 305
T_ARROW     equ 306
T_ADDA      equ 307
T_SUBA      equ 308
T_MULA      equ 309
T_DIVA      equ 310
T_MODA      equ 311
T_DOTDOT    equ 312

.data
hStdout     dq 0
hStdin      dq 0
io_count    dd 0
tok_count   dd 0
tok_idx     dd 0
cur_line    dd 1
func_count  dd 0
lexing      dd 0
var_top     dq 0
frame_base  dq 0
global_top  dq 0
arg_sp      dq 0
depth       dq 0
ret_val     dq 0
ret_type    dq 0
slot_create dq 0
rng_state   dq 0
con_mode    dd 0
cur_file    dq 0
import_count dq 0
ext_result  dq 0, 0             ; value, type returned by an extension

msg_usage   db "Usage: clouder.exe <file.cld>", 13, 10, 0
msg_open    db "Error: cannot open file: ", 0
msg_err     db "Error (line ", 0
msg_err2    db "): ", 0
msg_space   db " ", 0
msg_nl      db 13, 10, 0
msg_map     db "{map}", 0
msg_deep    db "[...]", 0
msg_open_br db "[", 0
msg_close_br db "]", 0
msg_comma   db ", ", 0
msg_csi     db 27, "[", 0
msg_semi    db ";", 0
msg_m       db "m", 0
msg_h       db "H", 0
msg_cls     db 27, "[2J", 27, "[H", 0
mode_wb     db "wb", 0
mode_ab     db "ab", 0
ty_int       db "int", 0
ty_str       db "str", 0
ty_array     db "array", 0
ty_map       db "map", 0
e_key       db "no such key:", 0
e_imports   db "too many imports", 0
e_file      db "cannot open file:", 0
empty_str   db 0
mode_rb     db "rb", 0

e_memory    db "out of memory", 0
e_big       db "source file is too big", 0
e_tokens    db "program is too big", 0
e_string    db "unterminated string", 0
e_char      db "unexpected character", 0
e_token     db "unexpected token", 0
e_name      db "name expected", 0
e_lparen    db "'(' expected", 0
e_rparen    db "')' expected", 0
e_lbrace    db "'{' expected", 0
e_rbrace    db "'}' expected", 0
e_rbrack    db "']' expected", 0
e_assign    db "'=' expected", 0
e_undef     db "undefined variable:", 0
e_nofunc    db "undefined function:", 0
e_dupfunc   db "function defined twice:", 0
e_const     db "cannot assign to let variable:", 0
e_int       db "number expected", 0
e_type      db "wrong value type", 0
e_index     db "index out of range", 0
e_size      db "bad array size", 0
e_divzero   db "division by zero", 0
e_args      db "wrong number of arguments:", 0
e_vars      db "too many variables", 0
e_deep      db "recursion is too deep", 0
e_funcs     db "too many functions", 0
e_loop      db "break/continue outside of a loop", 0
e_nested    db "fn is allowed only at top level", 0
e_nomain    db "fn main() not found", 0

k_fn        db "fn", 0
k_let       db "let", 0
k_var       db "var", 0
k_if        db "if", 0
k_else      db "else", 0
k_while     db "while", 0
k_break     db "break", 0
k_continue  db "continue", 0
k_return    db "return", 0
k_main      db "main", 0
k_for       db "for", 0
k_import    db "import", 0
k_in        db "in", 0

align 8
gc_table    dq v_val, var_top, arg_val, arg_sp, ret_val, ext_result
            dq tok_val, tok_count, imports
kw_table    dq k_fn, T_FN, k_let, T_LET, k_var, T_VAR, k_if, T_IF
            dq k_else, T_ELSE, k_while, T_WHILE, k_break, T_BREAK
            dq k_continue, T_CONTINUE, k_return, T_RETURN, k_for, T_FOR
            dq k_in, T_IN, k_import, T_IMPORT, 0, 0

.data?
num_buf     db 32 dup(?)
line_buf    db LINE_MAX dup(?)
tok_kind    dd MAX_TOKENS dup(?)
tok_line    dd MAX_TOKENS dup(?)
tok_val     dq MAX_TOKENS dup(?)
tok_file    dq MAX_TOKENS dup(?)
imports     dq MAX_IMPORTS dup(?)
v_name      dq MAX_VARS dup(?)
v_val       dq MAX_VARS dup(?)
v_type      dq MAX_VARS dup(?)
v_mut       dq MAX_VARS dup(?)
f_name      dq MAX_FUNCS dup(?)
f_params    dd MAX_FUNCS dup(?)
f_body      dd MAX_FUNCS dup(?)
f_after     dd MAX_FUNCS dup(?)
arg_val     dq MAX_ARGS dup(?)
arg_type    dq MAX_ARGS dup(?)
c_ptr       dq MAX_TOKENS dup(?)    ; resolved function of a call site
tok_after   dd MAX_TOKENS dup(?)    ; token after the block that starts here
c_kind      db MAX_TOKENS dup(?)    ; 0 unknown, 1 user, 2 built-in, 3 C module

.code

; ------------------------------------------------------------ strings and output

; rcx = string -> rax = length
my_strlen proc
    xor eax, eax
    test rcx, rcx
    jz @@done
@@loop:
    cmp byte ptr [rcx + rax], 0
    je @@done
    inc rax
    jmp @@loop
@@done:
    ret
my_strlen endp

; rcx, rdx = strings -> rax = -1/0/1 (clobbers r8, rcx, rdx)
my_strcmp proc
@@loop:
    movzx eax, byte ptr [rcx]
    movzx r8d, byte ptr [rdx]
    cmp eax, r8d
    jne @@diff
    test eax, eax
    jz @@eq
    inc rcx
    inc rdx
    jmp @@loop
@@eq:
    xor eax, eax
    ret
@@diff:
    jb @@less
    mov rax, 1
    ret
@@less:
    mov rax, -1
    ret
my_strcmp endp

print_cstr proc
    push rbx
    sub rsp, 48
    mov rbx, rcx
    call my_strlen
    test rax, rax
    jz @@done
    mov r8d, eax
    mov rdx, rbx
    mov rcx, hStdout
    lea r9, io_count
    mov qword ptr [rsp + 32], 0
    call WriteFile
@@done:
    add rsp, 48
    pop rbx
    ret
print_cstr endp

; report an error and stop. rcx = message, rdx = extra text or 0
die proc
    and rsp, -16
    sub rsp, 32
    mov rbx, rcx
    mov rsi, rdx
    lea rcx, msg_err
    call print_cstr
    mov ecx, cur_line
    cmp lexing, 0
    jne @@have_line
    mov eax, tok_idx
    lea r10, tok_line
    mov ecx, dword ptr [r10 + rax*4]
@@have_line:
    call int_to_str
    mov rcx, rax
    call print_cstr
    mov rdi, cur_file
    cmp lexing, 0
    jne @@have_file
    mov eax, tok_idx
    lea r10, tok_file
    mov rdi, qword ptr [r10 + rax*8]
@@have_file:
    test rdi, rdi
    jz @@no_file
    lea rcx, msg_comma
    call print_cstr
    mov rcx, rdi
    call print_cstr
@@no_file:
    lea rcx, msg_err2
    call print_cstr
    mov rcx, rbx
    call print_cstr
    test rsi, rsi
    jz @@end
    lea rcx, msg_space
    call print_cstr
    mov rcx, rsi
    call print_cstr
@@end:
    lea rcx, msg_nl
    call print_cstr
    mov rcx, rbx                ; show a message box if the console is hidden
    mov rdx, rsi
    call cld_on_die
    mov ecx, 1
    call ExitProcess
die endp

; rcx = size -> rax = zero filled block of the collected heap
xalloc proc
    push rbp
    mov rbp, rsp
    and rsp, -16
    sub rsp, 32
    call cld_alloc
    mov rsp, rbp
    pop rbp
    ret
xalloc endp

; the same for text: the collector does not look inside
xalloc_atomic proc
    push rbp
    mov rbp, rsp
    and rsp, -16
    sub rsp, 32
    call cld_alloc_atomic
    mov rsp, rbp
    pop rbp
    ret
xalloc_atomic endp

; rcx = identifier -> rax = the one shared copy of this name
intern proc
    push rbp
    mov rbp, rsp
    and rsp, -16
    sub rsp, 32
    call cld_intern
    mov rsp, rbp
    pop rbp
    ret
intern endp

; rcx = src, rdx = len -> rax = new string
dup_bytes proc
    push rbx
    push rsi
    sub rsp, 40
    mov rsi, rcx
    mov rbx, rdx
    lea rcx, [rbx + 1]
    call xalloc_atomic
    mov byte ptr [rax + rbx], 0
@@copy:
    test rbx, rbx
    jz @@done
    dec rbx
    mov cl, byte ptr [rsi + rbx]
    mov byte ptr [rax + rbx], cl
    jmp @@copy
@@done:
    add rsp, 40
    pop rsi
    pop rbx
    ret
dup_bytes endp

; rcx = signed number -> rax = new string
int_to_str proc
    sub rsp, 40
    mov rax, rcx
    lea r9, num_buf
    add r9, 31
    mov r8, r9                  ; r8 = end
    mov byte ptr [r9], 0
    mov r10, 10
    test rax, rax
    jns @@digits
    neg rax
@@digits:
    xor edx, edx
    div r10
    add dl, '0'
    dec r9
    mov byte ptr [r9], dl
    test rax, rax
    jnz @@digits
    test rcx, rcx
    jns @@copy
    dec r9
    mov byte ptr [r9], '-'
@@copy:
    mov rcx, r9
    mov rdx, r8
    sub rdx, r9
    call dup_bytes
    add rsp, 40
    ret
int_to_str endp

; rcx, rdx = strings -> rax = new string a+b
concat proc
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 40
    mov rsi, rcx
    mov rdi, rdx
    call my_strlen
    mov rbx, rax
    mov rcx, rdi
    call my_strlen
    mov r12, rax
    lea rcx, [rbx + r12 + 1]
    call xalloc_atomic
    xor rcx, rcx
@@first:
    cmp rcx, rbx
    jae @@second
    mov dl, byte ptr [rsi + rcx]
    mov byte ptr [rax + rcx], dl
    inc rcx
    jmp @@first
@@second:
    lea r8, [rax + rbx]
    xor rcx, rcx
@@tail:
    mov dl, byte ptr [rdi + rcx]
    mov byte ptr [r8 + rcx], dl
    inc rcx
    cmp rcx, r12
    jbe @@tail
    add rsp, 40
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret
concat endp

; rcx = value, rdx = type
print_value proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rbx, rcx
    mov rdi, r8                 ; nesting depth
    cmp rdx, V_STR
    je @@text
    cmp rdx, V_ARR
    je @@array
    cmp rdx, V_MAP
    je @@map
    call int_to_str
    mov rbx, rax
@@text:
    mov rcx, rbx
    call print_cstr
    jmp @@done
@@map:
    lea rcx, msg_map
    call print_cstr
    jmp @@done
@@array:
    cmp rdi, 4
    jae @@too_deep
    lea rcx, msg_open_br
    call print_cstr
    xor esi, esi
@@item:
    cmp rsi, qword ptr [rbx]
    jae @@close
    test rsi, rsi
    jz @@first
    lea rcx, msg_comma
    call print_cstr
@@first:
    mov rax, rsi
    shl rax, 4
    add rax, qword ptr [rbx + 16]
    mov rcx, qword ptr [rax]
    mov rdx, qword ptr [rax + 8]
    lea r8, [rdi + 1]
    call print_value
    inc rsi
    jmp @@item
@@close:
    lea rcx, msg_close_br
    call print_cstr
    jmp @@done
@@too_deep:
    lea rcx, msg_deep
    call print_cstr
@@done:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
print_value endp

; -> rax = one line from stdin (without CR/LF)
read_line proc
    push rbx
    sub rsp, 48
    xor ebx, ebx
@@loop:
    cmp ebx, LINE_MAX - 1
    jae @@done
    mov rcx, hStdin
    lea rdx, line_buf
    add rdx, rbx
    mov r8d, 1
    lea r9, io_count
    mov qword ptr [rsp + 32], 0
    call ReadFile
    test eax, eax
    jz @@done
    cmp io_count, 0
    je @@done
    lea r10, line_buf
    mov al, byte ptr [r10 + rbx]
    cmp al, 10
    je @@done
    cmp al, 13
    je @@loop
    inc ebx
    jmp @@loop
@@done:
    lea rcx, line_buf
    mov rdx, rbx
    call dup_bytes
    add rsp, 48
    pop rbx
    ret
read_line endp

; ------------------------------------------------------------ tokenizer

; ecx = kind, rdx = value
add_token proc
    sub rsp, 40
    mov eax, tok_count
    cmp eax, MAX_TOKENS - 1
    jae @@full
    lea r10, tok_kind
    mov dword ptr [r10 + rax*4], ecx
    lea r10, tok_val
    mov qword ptr [r10 + rax*8], rdx
    mov r8d, cur_line
    lea r10, tok_line
    mov dword ptr [r10 + rax*4], r8d
    mov r8, cur_file
    lea r10, tok_file
    mov qword ptr [r10 + rax*8], r8
    inc tok_count
    add rsp, 40
    ret
@@full:
    lea rcx, e_tokens
    xor edx, edx
    call die
add_token endp

; al = char -> ecx = 1 if letter, digit or _
is_word proc
    xor ecx, ecx
    cmp al, '_'
    je @@yes
    cmp al, '0'
    jb @@no
    cmp al, '9'
    jbe @@yes
    cmp al, 'A'
    jb @@no
    cmp al, 'Z'
    jbe @@yes
    cmp al, 'a'
    jb @@no
    cmp al, 'z'
    ja @@no
@@yes:
    mov ecx, 1
@@no:
    ret
is_word endp

; rcx = path -> rax = file contents
load_file proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rsi, rcx
    lea rdx, mode_rb
    call fopen
    test rax, rax
    jz @@failed
    mov rbx, rax
    mov rcx, SRC_MAX
    call xalloc_atomic
    mov rdi, rax
    mov rcx, rax
    mov edx, 1
    mov r8d, SRC_MAX - 1
    mov r9, rbx
    call fread
    cmp rax, SRC_MAX - 1
    jae @@too_big
    mov byte ptr [rdi + rax], 0
    mov rcx, rbx
    call fclose
    mov rax, rdi
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@failed:
    lea rcx, e_file
    mov rdx, rsi
    call die
@@too_big:
    lea rcx, e_big
    mov rdx, rsi
    call die
load_file endp

; rcx = path. every file is imported only once
load_import proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rsi, rcx
    xor ebx, ebx
@@seen:
    cmp rbx, import_count
    jae @@new
    lea r10, imports
    mov rcx, qword ptr [r10 + rbx*8]
    mov rdx, rsi
    call my_strcmp
    test rax, rax
    jz @@done
    inc rbx
    jmp @@seen
@@new:
    cmp rbx, MAX_IMPORTS
    jae @@full
    lea r10, imports
    mov qword ptr [r10 + rbx*8], rsi
    inc import_count
    mov rcx, rsi
    call load_file
    mov rbx, cur_file
    mov edi, cur_line
    mov cur_file, rsi
    mov cur_line, 1
    mov rcx, rax
    call tokenize
    mov cur_file, rbx
    mov cur_line, edi
@@done:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@full:
    lea rcx, e_imports
    xor edx, edx
    call die
load_import endp

; rcx = source
tokenize proc
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 40
    mov rsi, rcx
    ; skip UTF-8 BOM
    cmp byte ptr [rsi], 0EFh
    jne @@next
    cmp byte ptr [rsi + 1], 0BBh
    jne @@next
    cmp byte ptr [rsi + 2], 0BFh
    jne @@next
    add rsi, 3

@@next:
    mov al, byte ptr [rsi]
    test al, al
    jz @@eof
    cmp al, 10
    jne @@not_nl
    inc cur_line
    inc rsi
    jmp @@next
@@not_nl:
    cmp al, ' '
    ja @@not_space
    inc rsi
    jmp @@next
@@not_space:
    cmp al, '/'
    jne @@not_comment
    cmp byte ptr [rsi + 1], '/'
    jne @@not_comment
@@comment:
    mov al, byte ptr [rsi]
    test al, al
    jz @@eof
    cmp al, 10
    je @@next
    inc rsi
    jmp @@comment

@@not_comment:
    cmp al, '"'
    jne @@not_string
    inc rsi
    ; measure (upper bound)
    xor rbx, rbx
@@measure:
    mov al, byte ptr [rsi + rbx]
    test al, al
    jz @@bad_string
    cmp al, 10
    je @@bad_string
    cmp al, '"'
    je @@measured
    cmp al, '\'
    jne @@measure_one
    cmp byte ptr [rsi + rbx + 1], 0
    je @@bad_string
    inc rbx
@@measure_one:
    inc rbx
    jmp @@measure
@@measured:
    lea rcx, [rbx + 1]
    call xalloc
    mov rdi, rax
    mov r12, rax
@@unescape:
    mov al, byte ptr [rsi]
    inc rsi
    cmp al, '"'
    je @@string_end
    cmp al, '\'
    jne @@store
    mov al, byte ptr [rsi]
    inc rsi
    cmp al, 'n'
    jne @@esc_t
    mov al, 10
    jmp @@store
@@esc_t:
    cmp al, 't'
    jne @@store
    mov al, 9
@@store:
    mov byte ptr [rdi], al
    inc rdi
    jmp @@unescape
@@string_end:
    mov byte ptr [rdi], 0
    mov eax, tok_count
    test eax, eax
    jz @@plain_string
    dec eax
    lea r10, tok_kind
    cmp dword ptr [r10 + rax*4], T_IMPORT
    jne @@plain_string
    dec tok_count               ; drop "import", read that file here
    mov rcx, r12
    call load_import
    jmp @@next
@@plain_string:
    mov rdx, r12
    mov ecx, T_STR
    call add_token
    jmp @@next

@@not_string:
    cmp al, '0'
    jb @@not_number
    cmp al, '9'
    ja @@not_number
    xor rbx, rbx
@@digit:
    movzx eax, byte ptr [rsi]
    sub eax, '0'
    cmp eax, 9
    ja @@number_end
    imul rbx, rbx, 10
    add rbx, rax
    inc rsi
    jmp @@digit
@@number_end:
    mov rdx, rbx
    mov ecx, T_NUM
    call add_token
    jmp @@next

@@not_number:
    call is_word
    test ecx, ecx
    jz @@symbol
    xor rbx, rbx
@@word:
    mov al, byte ptr [rsi + rbx]
    call is_word
    test ecx, ecx
    jz @@word_end
    inc rbx
    jmp @@word
@@word_end:
    mov rcx, rsi
    mov rdx, rbx
    call dup_bytes
    mov rdi, rax
    add rsi, rbx
    lea r12, kw_table
@@keyword:
    mov rdx, qword ptr [r12]
    test rdx, rdx
    jz @@ident
    mov rcx, rdi
    call my_strcmp
    test rax, rax
    jz @@is_keyword
    add r12, 16
    jmp @@keyword
@@is_keyword:
    mov rcx, qword ptr [r12 + 8]
    mov rdx, rdi
    call add_token
    jmp @@next
@@ident:
    mov rcx, rdi
    call intern
    mov rdi, rax
    mov ecx, T_ID
    mov rdx, rdi
    call add_token
    jmp @@next

@@symbol:
    movzx ecx, al
    cmp ecx, 128
    jae @@bad_char
    mov ah, byte ptr [rsi + 1]
    cmp ah, '='
    jne @@not_eq_pair
    cmp al, '='
    jne @@p1
    mov ecx, T_EQ
    jmp @@pair
@@p1:
    cmp al, '!'
    jne @@p2
    mov ecx, T_NE
    jmp @@pair
@@p2:
    cmp al, '<'
    jne @@p3
    mov ecx, T_LE
    jmp @@pair
@@p3:
    cmp al, '>'
    jne @@p6
    mov ecx, T_GE
    jmp @@pair
@@p6:
    cmp al, '+'
    jne @@p7
    mov ecx, T_ADDA
    jmp @@pair
@@p7:
    cmp al, '-'
    jne @@p8
    mov ecx, T_SUBA
    jmp @@pair
@@p8:
    cmp al, '*'
    jne @@p9
    mov ecx, T_MULA
    jmp @@pair
@@p9:
    cmp al, '/'
    jne @@p10
    mov ecx, T_DIVA
    jmp @@pair
@@p10:
    cmp al, '%'
    jne @@single
    mov ecx, T_MODA
    jmp @@pair
@@not_eq_pair:
    cmp ax, 2E2Eh               ; ..
    jne @@not_dots
    mov ecx, T_DOTDOT
    jmp @@pair
@@not_dots:
    cmp ax, 2626h               ; &&
    jne @@p4
    mov ecx, T_ANDAND
    jmp @@pair
@@p4:
    cmp ax, 7C7Ch               ; ||
    jne @@p5
    mov ecx, T_OROR
    jmp @@pair
@@p5:
    cmp al, '-'
    jne @@single
    cmp ah, '>'
    jne @@single
    mov ecx, T_ARROW
@@pair:
    inc rsi
@@single:
    inc rsi
    xor edx, edx
    call add_token
    jmp @@next

@@bad_string:
    lea rcx, e_string
    xor edx, edx
    call die
@@bad_char:
    lea rcx, e_char
    xor edx, edx
    call die
@@eof:
    add rsp, 40
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret
tokenize endp

; ------------------------------------------------------------ token cursor

; -> eax = current kind (clobbers r10 only)
cur proc
    mov eax, tok_idx
    lea r10, tok_kind
    mov eax, dword ptr [r10 + rax*4]
    ret
cur endp

; -> eax = kind of the token after the current one
next_kind proc
    mov eax, tok_idx
    inc eax
    cmp eax, tok_count
    jae @@eof
    lea r10, tok_kind
    mov eax, dword ptr [r10 + rax*4]
    ret
@@eof:
    xor eax, eax
    ret
next_kind endp

; -> rax = current value
cur_val proc
    mov eax, tok_idx
    lea r10, tok_val
    mov rax, qword ptr [r10 + rax*8]
    ret
cur_val endp

; advance (preserves rax, rcx, rdx)
adv proc
    mov r11d, tok_idx
    lea r10, tok_kind
    cmp dword ptr [r10 + r11*4], T_EOF
    je @@done
    inc tok_idx
@@done:
    ret
adv endp

; ecx = kind -> eax = 1 if consumed
accept_tok proc
    sub rsp, 40
    call cur
    cmp eax, ecx
    jne @@no
    call adv
    mov eax, 1
    add rsp, 40
    ret
@@no:
    xor eax, eax
    add rsp, 40
    ret
accept_tok endp

; ecx = kind, rdx = error message
expect proc
    sub rsp, 40
    call cur
    cmp eax, ecx
    jne @@fail
    call adv
    add rsp, 40
    ret
@@fail:
    mov rcx, rdx
    xor edx, edx
    call die
expect endp

; -> rax = name of the current identifier, and advance
expect_name proc
    sub rsp, 40
    call cur
    cmp eax, T_ID
    jne @@fail
    call cur_val
    call adv
    add rsp, 40
    ret
@@fail:
    lea rcx, e_name
    xor edx, edx
    call die
expect_name endp

; skip "{ ... }" starting at the current token
skip_block proc
    push rbx
    push rsi
    sub rsp, 40
    mov esi, tok_idx
    lea r10, tok_after
    mov eax, dword ptr [r10 + rsi*4]
    test eax, eax
    jz @@scan
    mov tok_idx, eax
    jmp @@out
@@scan:
    mov ecx, '{'
    lea rdx, e_lbrace
    call expect
    mov ebx, 1
@@loop:
    call cur
    cmp eax, T_EOF
    je @@fail
    call adv
    cmp eax, '{'
    jne @@close
    inc ebx
    jmp @@loop
@@close:
    cmp eax, '}'
    jne @@loop
    dec ebx
    jnz @@loop
    mov eax, tok_idx
    lea r10, tok_after
    mov dword ptr [r10 + rsi*4], eax
@@out:
    add rsp, 40
    pop rsi
    pop rbx
    ret
@@fail:
    lea rcx, e_rbrace
    xor edx, edx
    call die
skip_block endp

; ------------------------------------------------------------ symbols

; rcx = name -> rax = function index or -1
find_func proc
    push rbx
    push rsi
    sub rsp, 40
    mov rsi, rcx
    xor ebx, ebx
@@loop:
    cmp ebx, func_count
    jae @@none
    lea r10, f_name
    mov rcx, qword ptr [r10 + rbx*8]
    mov rdx, rsi
    call my_strcmp
    test rax, rax
    jz @@found
    inc ebx
    jmp @@loop
@@found:
    mov rax, rbx
    jmp @@out
@@none:
    mov rax, -1
@@out:
    add rsp, 40
    pop rsi
    pop rbx
    ret
find_func endp

; record every top level function
scan_funcs proc
    push rbx
    push rsi
    sub rsp, 40
    mov tok_idx, 0
@@loop:
    call cur
    cmp eax, T_EOF
    je @@done
    cmp eax, '{'
    jne @@not_block
    call skip_block
    jmp @@loop
@@not_block:
    call adv
    cmp eax, T_FN
    jne @@loop
    mov ebx, func_count
    cmp ebx, MAX_FUNCS
    jae @@too_many
    call expect_name
    mov rsi, rax
    mov rcx, rax
    call find_func
    cmp rax, -1
    jne @@twice
    lea r10, f_name
    mov qword ptr [r10 + rbx*8], rsi
    mov ecx, '('
    lea rdx, e_lparen
    call expect
    mov eax, tok_idx
    lea r10, f_params
    mov dword ptr [r10 + rbx*4], eax
@@find_body:
    call cur
    cmp eax, '{'
    je @@body
    cmp eax, T_EOF
    je @@no_body
    call adv
    jmp @@find_body
@@body:
    mov eax, tok_idx
    lea r10, f_body
    mov dword ptr [r10 + rbx*4], eax
    call skip_block
    mov eax, tok_idx
    lea r10, f_after
    mov dword ptr [r10 + rbx*4], eax
    inc func_count
    jmp @@loop
@@done:
    add rsp, 40
    pop rsi
    pop rbx
    ret
@@too_many:
    lea rcx, e_funcs
    xor edx, edx
    call die
@@twice:
    lea rcx, e_dupfunc
    mov rdx, rsi
    call die
@@no_body:
    lea rcx, e_lbrace
    xor edx, edx
    call die
scan_funcs endp

; rcx = name -> rax = variable index or -1 (locals first, then globals)
find_var proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rsi, rcx
    mov rbx, var_top
    mov rdi, frame_base
@@loop:
    cmp rbx, rdi
    jbe @@range_end
    dec rbx
    lea r10, v_name
    cmp qword ptr [r10 + rbx*8], rsi
    jne @@loop
    mov rax, rbx
    jmp @@out
@@range_end:
    test rdi, rdi
    jz @@none
    mov rbx, global_top
    xor edi, edi
    jmp @@loop
@@none:
    mov rax, -1
@@out:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
find_var endp

; rcx = name, rdx = value, r8 = type, r9 = mutable
new_var proc
    sub rsp, 40
    mov rax, var_top
    cmp rax, MAX_VARS
    jae @@full
    lea r10, v_name
    mov qword ptr [r10 + rax*8], rcx
    lea r10, v_val
    mov qword ptr [r10 + rax*8], rdx
    lea r10, v_type
    mov qword ptr [r10 + rax*8], r8
    lea r10, v_mut
    mov qword ptr [r10 + rax*8], r9
    inc var_top
    add rsp, 40
    ret
@@full:
    lea rcx, e_vars
    xor edx, edx
    call die
new_var endp

; ------------------------------------------------------------ expressions
; every p_* returns rax = value, rdx = type

; rdx = type must be a number
need_int proc
    sub rsp, 40
    cmp rdx, V_INT
    jne @@fail
    add rsp, 40
    ret
@@fail:
    lea rcx, e_int
    xor edx, edx
    call die
need_int endp

; -> rax = numeric value of an expression
p_int proc
    sub rsp, 40
    call p_expr
    call need_int
    add rsp, 40
    ret
p_int endp

; current token is "(" or "[": move past the matching bracket
skip_group proc
    push rbx
    sub rsp, 32
    xor ebx, ebx
@@loop:
    call cur
    cmp eax, T_EOF
    je @@fail
    call adv
    cmp eax, '('
    je @@open
    cmp eax, '['
    je @@open
    cmp eax, ')'
    je @@close
    cmp eax, ']'
    je @@close
    jmp @@loop
@@open:
    inc ebx
    jmp @@loop
@@close:
    dec ebx
    jnz @@loop
    add rsp, 32
    pop rbx
    ret
@@fail:
    lea rcx, e_rparen
    xor edx, edx
    call die
skip_group endp

; move past an expression without running it. ecx = 1 also takes "&&"
skip_operand proc
    push rbx
    sub rsp, 32
    mov ebx, ecx
@@term:
    call cur
    cmp eax, '-'
    je @@prefix
    cmp eax, '!'
    je @@prefix
    cmp eax, '('
    je @@group
    cmp eax, '['
    je @@group
    cmp eax, T_NUM
    je @@simple
    cmp eax, T_STR
    je @@simple
    cmp eax, T_ID
    je @@name
    lea rcx, e_token
    xor edx, edx
    call die
@@prefix:
    call adv
    jmp @@term
@@group:
    call skip_group
    jmp @@postfix
@@simple:
    call adv
    jmp @@postfix
@@name:
    call adv
    call cur
    cmp eax, '('
    jne @@postfix
    call skip_group
@@postfix:
    call cur
    cmp eax, '['
    je @@group
    cmp eax, '.'
    jne @@operator
    call adv
    call adv
    jmp @@postfix
@@operator:
    cmp eax, '+'
    je @@prefix
    cmp eax, '-'
    je @@prefix
    cmp eax, '*'
    je @@prefix
    cmp eax, '/'
    je @@prefix
    cmp eax, '%'
    je @@prefix
    cmp eax, '<'
    je @@prefix
    cmp eax, '>'
    je @@prefix
    cmp eax, T_EQ
    je @@prefix
    cmp eax, T_NE
    je @@prefix
    cmp eax, T_LE
    je @@prefix
    cmp eax, T_GE
    je @@prefix
    cmp eax, T_ANDAND
    jne @@done
    test ebx, ebx
    jnz @@prefix
@@done:
    add rsp, 32
    pop rbx
    ret
skip_operand endp

; "||" (both sides are always evaluated)
p_expr proc
    push rbx
    sub rsp, 32
    call p_and
@@loop:
    mov rbx, rax
    call cur
    cmp eax, T_OROR
    jne @@done
    call adv
    mov rax, rbx
    call need_int
    test rbx, rbx
    jz @@right
    mov ecx, 1                  ; already true: skip the right side
    call skip_operand
    mov eax, 1
    mov edx, V_INT
    jmp @@loop
@@right:
    call p_and
    call need_int
    test rax, rax
    setne al
    movzx eax, al
    mov edx, V_INT
    jmp @@loop
@@done:
    mov rax, rbx
    add rsp, 32
    pop rbx
    ret
p_expr endp

; "&&"
p_and proc
    push rbx
    push rsi
    sub rsp, 40
    call p_cmp
@@loop:
    mov rbx, rax
    mov rsi, rdx
    call cur
    cmp eax, T_ANDAND
    jne @@done
    call adv
    mov rdx, rsi
    call need_int
    test rbx, rbx
    jnz @@right
    xor ecx, ecx                ; already false: skip the right side
    call skip_operand
    xor eax, eax
    mov edx, V_INT
    jmp @@loop
@@right:
    call p_cmp
    call need_int
    test rax, rax
    setne al
    movzx eax, al
    mov edx, V_INT
    jmp @@loop
@@done:
    mov rax, rbx
    mov rdx, rsi
    add rsp, 40
    pop rsi
    pop rbx
    ret
p_and endp

p_cmp proc
    push rbx
    push rsi
    push rdi
    push r12
    push r13
    sub rsp, 32
    call p_add
@@loop:
    mov rbx, rax
    mov rsi, rdx
    call cur
    mov r12d, eax
    cmp eax, '<'
    je @@op
    cmp eax, '>'
    je @@op
    cmp eax, T_EQ
    je @@op
    cmp eax, T_NE
    je @@op
    cmp eax, T_LE
    je @@op
    cmp eax, T_GE
    je @@op
    mov rax, rbx
    mov rdx, rsi
    add rsp, 32
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret
@@op:
    call adv
    call p_add
    mov rdi, rax
    mov r13, rdx
    cmp rsi, r13
    jne @@mixed
    cmp rsi, V_STR
    jne @@same
    mov rcx, rbx
    mov rdx, rdi
    call my_strcmp
    mov rbx, rax
    xor edi, edi
    jmp @@compare
@@same:
    cmp rsi, V_INT
    je @@compare
    cmp r12d, T_EQ
    je @@compare
    cmp r12d, T_NE
    je @@compare
    jmp @@bad
@@mixed:
    mov rbx, 1                  ; values of different types are never equal
    xor edi, edi
    cmp r12d, T_EQ
    je @@compare
    cmp r12d, T_NE
    je @@compare
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
@@compare:
    xor eax, eax
    cmp r12d, '<'
    jne @@c1
    cmp rbx, rdi
    setl al
    jmp @@result
@@c1:
    cmp r12d, '>'
    jne @@c2
    cmp rbx, rdi
    setg al
    jmp @@result
@@c2:
    cmp r12d, T_EQ
    jne @@c3
    cmp rbx, rdi
    sete al
    jmp @@result
@@c3:
    cmp r12d, T_NE
    jne @@c4
    cmp rbx, rdi
    setne al
    jmp @@result
@@c4:
    cmp r12d, T_LE
    jne @@c5
    cmp rbx, rdi
    setle al
    jmp @@result
@@c5:
    cmp rbx, rdi
    setge al
@@result:
    mov edx, V_INT
    jmp @@loop
p_cmp endp

; "+" (numbers or text) and "-"
p_add proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    call p_mul
@@loop:
    mov rbx, rax
    mov rsi, rdx
    call cur
    mov edi, eax
    cmp eax, '+'
    je @@op
    cmp eax, '-'
    je @@op
    mov rax, rbx
    mov rdx, rsi
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@op:
    call adv
    call p_mul
    mov r8, rax
    mov r9, rdx
    mov rax, rbx
    mov rdx, rsi
    mov ecx, edi
    call binop
    jmp @@loop
p_add endp

; "*", "/", "%"
p_mul proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    call p_unary
@@loop:
    mov rbx, rax
    mov rsi, rdx
    call cur
    mov edi, eax
    cmp eax, '*'
    je @@op
    cmp eax, '/'
    je @@op
    cmp eax, '%'
    je @@op
    mov rax, rbx
    mov rdx, rsi
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@op:
    call adv
    call p_unary
    mov r8, rax
    mov r9, rdx
    mov rax, rbx
    mov rdx, rsi
    mov ecx, edi
    call binop
    jmp @@loop
p_mul endp

; unary "-" and "!"
p_unary proc
    sub rsp, 40
    call cur
    cmp eax, '-'
    je @@neg
    cmp eax, '!'
    je @@not
    call p_postfix
    add rsp, 40
    ret
@@neg:
    call adv
    call p_unary
    call need_int
    neg rax
    add rsp, 40
    ret
@@not:
    call adv
    call p_unary
    call need_int
    test rax, rax
    sete al
    movzx eax, al
    add rsp, 40
    ret
p_unary endp

; ------------------------------------------------------------ containers
; array = [count][capacity][items], item = [value][type]
; map   = [array of keys][array of values]

; rcx = count -> rax = zero filled array
new_array proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rbx, rcx
    mov rsi, rcx
    cmp rsi, 4
    jae @@cap
    mov rsi, 4
@@cap:
    mov rcx, 24
    call xalloc
    mov rdi, rax
    mov qword ptr [rdi], rbx
    mov qword ptr [rdi + 8], rsi
    mov rcx, rsi
    shl rcx, 4
    call xalloc
    mov qword ptr [rdi + 16], rax
    add rsi, rsi
@@clear:
    mov qword ptr [rax], 0
    add rax, 8
    dec rsi
    jnz @@clear
    mov rax, rdi
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
new_array endp

; rcx = array, rdx = value, r8 = type
arr_push proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rbx, rcx
    mov rsi, rdx
    mov rdi, r8
    mov rax, qword ptr [rbx]
    cmp rax, qword ptr [rbx + 8]
    jb @@store
    cmp rax, MAX_ARRAY
    jae @@full
    mov rcx, rax
    shl rcx, 5                  ; twice the capacity, 16 bytes each
    call xalloc
    mov rcx, qword ptr [rbx]
    add rcx, rcx
    mov r8, qword ptr [rbx + 16]
@@copy:
    test rcx, rcx
    jz @@copied
    dec rcx
    mov rdx, qword ptr [r8 + rcx*8]
    mov qword ptr [rax + rcx*8], rdx
    jmp @@copy
@@copied:
    mov qword ptr [rbx + 16], rax
    shl qword ptr [rbx + 8], 1
@@store:
    mov rax, qword ptr [rbx]
    shl rax, 4
    add rax, qword ptr [rbx + 16]
    mov qword ptr [rax], rsi
    mov qword ptr [rax + 8], rdi
    inc qword ptr [rbx]
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@full:
    lea rcx, e_size
    xor edx, edx
    call die
arr_push endp

; rcx = array, rdx = index (already checked)
remove_at proc
    mov r8, qword ptr [rcx + 16]
    mov r9, qword ptr [rcx]
    dec r9
    mov qword ptr [rcx], r9
@@loop:
    cmp rdx, r9
    jae @@done
    mov rax, rdx
    shl rax, 4
    add rax, r8
    mov r10, qword ptr [rax + 16]
    mov qword ptr [rax], r10
    mov r10, qword ptr [rax + 24]
    mov qword ptr [rax + 8], r10
    inc rdx
    jmp @@loop
@@done:
    ret
remove_at endp

; -> rax = empty map
new_map proc
    push rbx
    sub rsp, 32
    mov rcx, 16
    call xalloc
    mov rbx, rax
    xor ecx, ecx
    call new_array
    mov qword ptr [rbx], rax
    xor ecx, ecx
    call new_array
    mov qword ptr [rbx + 8], rax
    mov rax, rbx
    add rsp, 32
    pop rbx
    ret
new_map endp

; rcx = map, rdx = key text -> rax = index or -1
map_find proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov rsi, qword ptr [rcx]
    mov rdi, rdx
    xor ebx, ebx
@@loop:
    cmp rbx, qword ptr [rsi]
    jae @@none
    mov rax, rbx
    shl rax, 4
    add rax, qword ptr [rsi + 16]
    mov rcx, qword ptr [rax]
    mov rdx, rdi
    call my_strcmp
    test rax, rax
    jz @@found
    inc rbx
    jmp @@loop
@@found:
    mov rax, rbx
    jmp @@out
@@none:
    mov rax, -1
@@out:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
map_find endp

; rax = value, rdx = type -> rax = text
to_text proc
    sub rsp, 40
    cmp rdx, V_STR
    je @@done
    call need_int
    mov rcx, rax
    call int_to_str
@@done:
    add rsp, 40
    ret
to_text endp

; rcx = array, rdx = index -> rax = address of the element (value, type)
elem_ptr proc
    sub rsp, 40
    cmp rdx, qword ptr [rcx]    ; unsigned compare also rejects negatives
    jae @@fail
    shl rdx, 4
    mov rax, qword ptr [rcx + 16]
    add rax, rdx
    add rsp, 40
    ret
@@fail:
    lea rcx, e_index
    xor edx, edx
    call die
elem_ptr endp

; rcx = container, rdx = its type, r8 = key, r9 = key type -> rax = item address
; slot_create = 1 lets a map add a missing key
slot proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    cmp rdx, V_ARR
    je @@array
    cmp rdx, V_MAP
    jne @@bad
    mov rbx, rcx
    mov rax, r8
    mov rdx, r9
    call to_text
    mov rsi, rax
    mov rcx, rbx
    mov rdx, rsi
    call map_find
    cmp rax, -1
    jne @@have
    cmp slot_create, 0
    je @@missing
    mov rcx, qword ptr [rbx]
    mov rdx, rsi
    mov r8d, V_STR
    call arr_push
    mov rcx, qword ptr [rbx + 8]
    xor edx, edx
    xor r8d, r8d
    call arr_push
    mov rax, qword ptr [rbx]
    mov rax, qword ptr [rax]
    dec rax
@@have:
    mov rcx, qword ptr [rbx + 8]
    mov rdx, rax
    call elem_ptr
    jmp @@out
@@array:
    mov rdx, r9
    call need_int
    mov rdx, r8
    call elem_ptr
@@out:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
@@missing:
    lea rcx, e_key
    mov rdx, rsi
    call die
slot endp

; ecx = '+','-','*','/','%', rax/rdx = left, r8/r9 = right -> rax/rdx
binop proc
    push rbx
    push rsi
    push rdi
    push r12
    push r13
    sub rsp, 32
    mov edi, ecx
    mov rbx, rax
    mov r12, rdx
    mov rsi, r8
    mov r13, r9
    cmp edi, '+'
    jne @@numbers
    cmp r12, V_STR
    je @@text
    cmp r13, V_STR
    je @@text
@@numbers:
    mov rdx, r12
    call need_int
    mov rdx, r13
    call need_int
    mov rax, rbx
    cmp edi, '+'
    jne @@sub
    add rax, rsi
    jmp @@int
@@sub:
    cmp edi, '-'
    jne @@mul
    sub rax, rsi
    jmp @@int
@@mul:
    cmp edi, '*'
    jne @@divide
    imul rax, rsi
    jmp @@int
@@divide:
    test rsi, rsi
    jz @@zero
    cmp rsi, -1                 ; avoid the idiv overflow case
    jne @@idiv
    neg rax
    xor edx, edx
    jmp @@pick
@@idiv:
    cqo
    idiv rsi
@@pick:
    cmp edi, '%'
    jne @@int
    mov rax, rdx
@@int:
    mov edx, V_INT
    jmp @@out
@@text:
    mov rax, rbx
    mov rdx, r12
    call to_text
    mov rbx, rax
    mov rax, rsi
    mov rdx, r13
    call to_text
    mov rdx, rax
    mov rcx, rbx
    call concat
    mov edx, V_STR
@@out:
    add rsp, 32
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret
@@zero:
    lea rcx, e_divzero
    xor edx, edx
    call die
binop endp


; indexing: a[i], s[i]
p_postfix proc
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 40
    call p_primary
@@loop:
    mov rbx, rax
    mov rsi, rdx
    call cur
    cmp eax, '['
    je @@bracket
    cmp eax, '.'
    je @@field
    mov rax, rbx
    mov rdx, rsi
    add rsp, 40
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret
@@bracket:
    call adv
    call p_expr
    mov rdi, rax
    mov r12, rdx
    mov ecx, ']'
    lea rdx, e_rbrack
    call expect
    jmp @@apply
@@field:
    call adv
    call expect_name
    mov rdi, rax
    mov r12d, V_STR
@@apply:
    cmp rsi, V_STR
    je @@char
    mov slot_create, 0
    mov rcx, rbx
    mov rdx, rsi
    mov r8, rdi
    mov r9, r12
    call slot
    mov rdx, qword ptr [rax + 8]
    mov rax, qword ptr [rax]
    jmp @@loop
@@char:
    mov rdx, r12
    call need_int
    mov rcx, rbx
    call my_strlen
    cmp rdi, rax
    jae @@range
    movzx eax, byte ptr [rbx + rdi]
    mov edx, V_INT
    jmp @@loop
@@range:
    lea rcx, e_index
    xor edx, edx
    call die
p_postfix endp

p_primary proc
    push rbx
    sub rsp, 32
    call cur
    cmp eax, T_NUM
    je @@number
    cmp eax, T_STR
    je @@text
    cmp eax, '('
    je @@paren
    cmp eax, '['
    je @@list
    cmp eax, T_ID
    je @@ident
    lea rcx, e_token
    xor edx, edx
    call die
@@number:
    call cur_val
    call adv
    mov edx, V_INT
    jmp @@out
@@text:
    call cur_val
    call adv
    mov edx, V_STR
    jmp @@out
@@list:
    call adv
    xor ecx, ecx
    call new_array
    mov rbx, rax
@@item:
    call cur
    cmp eax, ']'
    je @@list_end
    call p_expr
    mov r8, rdx
    mov rdx, rax
    mov rcx, rbx
    call arr_push
    mov ecx, ','
    call accept_tok
    jmp @@item
@@list_end:
    mov ecx, ']'
    lea rdx, e_rbrack
    call expect
    mov rax, rbx
    mov edx, V_ARR
    jmp @@out
@@paren:
    call adv
    call p_expr
    mov rbx, rax
    mov qword ptr [rsp], rdx
    mov ecx, ')'
    lea rdx, e_rparen
    call expect
    mov rax, rbx
    mov rdx, qword ptr [rsp]
    jmp @@out
@@ident:
    call cur_val
    mov rbx, rax
    call next_kind
    cmp eax, '('
    jne @@variable
    call adv
    call adv
    mov rcx, rbx
    call p_call
    jmp @@out
@@variable:
    mov rcx, rbx
    call find_var
    cmp rax, -1
    je @@undefined
    call adv
    lea r10, v_type
    mov rdx, qword ptr [r10 + rax*8]
    lea r10, v_val
    mov rax, qword ptr [r10 + rax*8]
@@out:
    add rsp, 32
    pop rbx
    ret
@@undefined:
    lea rcx, e_undef
    mov rdx, rbx
    call die
p_primary endp

; ------------------------------------------------------------ built-in functions
; arguments: r13 = first slot, r12 = count. result: rax = value, rdx = type

; ecx = argument number -> rax, rdx
a_val proc
    mov eax, ecx
    add rax, r13
    lea r10, arg_type
    mov rdx, qword ptr [r10 + rax*8]
    lea r10, arg_val
    mov rax, qword ptr [r10 + rax*8]
    ret
a_val endp

a_int proc
    sub rsp, 40
    call a_val
    cmp rdx, V_INT
    jne @@bad
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
a_int endp

a_str proc
    sub rsp, 40
    call a_val
    cmp rdx, V_STR
    jne @@bad
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
a_str endp

a_arr proc
    sub rsp, 40
    call a_val
    cmp rdx, V_ARR
    jne @@bad
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
a_arr endp

a_map proc
    sub rsp, 40
    call a_val
    cmp rdx, V_MAP
    jne @@bad
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
a_map endp

bi_print proc
    push rbx
    sub rsp, 32
    xor ebx, ebx
@@item:
    cmp rbx, r12
    jae @@done
    test rbx, rbx
    jz @@first
    lea rcx, msg_space
    call print_cstr
@@first:
    mov ecx, ebx
    call a_val
    mov rcx, rax
    xor r8d, r8d
    call print_value
    inc rbx
    jmp @@item
@@done:
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 32
    pop rbx
    ret
bi_print endp

bi_println proc
    sub rsp, 40
    call bi_print
    lea rcx, msg_nl
    call print_cstr
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_println endp

bi_input proc
    sub rsp, 40
    test r12, r12
    jz @@read
    call bi_print
@@read:
    call read_line
    mov edx, V_STR
@@out:
    add rsp, 40
    ret
bi_input endp

bi_len proc
    sub rsp, 40
    mov ecx, 0
    call a_val
    cmp rdx, V_STR
    je @@text
    cmp rdx, V_ARR
    je @@array
    cmp rdx, V_MAP
    jne @@bad
    mov rax, qword ptr [rax]
@@array:
    mov rax, qword ptr [rax]
    mov edx, V_INT
    jmp @@out
@@text:
    mov rcx, rax
    call my_strlen
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
bi_len endp

bi_array proc
    push rbx
    push rsi
    sub rsp, 40
    mov ecx, 0
    call a_int
    cmp rax, MAX_ARRAY
    ja @@bad
    mov rcx, rax
    call new_array
    mov rbx, rax
    cmp r12, 2
    jb @@done
    xor esi, esi
@@fill:
    cmp rsi, qword ptr [rbx]
    jae @@done
    mov ecx, 1
    call a_val
    mov rcx, rsi
    shl rcx, 4
    add rcx, qword ptr [rbx + 16]
    mov qword ptr [rcx], rax
    mov qword ptr [rcx + 8], rdx
    inc rsi
    jmp @@fill
@@done:
    mov rax, rbx
    mov edx, V_ARR
@@out:
    add rsp, 40
    pop rsi
    pop rbx
    ret
@@bad:
    lea rcx, e_size
    xor edx, edx
    call die
bi_array endp

bi_str proc
    sub rsp, 40
    mov ecx, 0
    call a_val
    call to_text
    mov edx, V_STR
@@out:
    add rsp, 40
    ret
bi_str endp

bi_num proc
    sub rsp, 40
    mov ecx, 0
    call a_val
    cmp rdx, V_INT
    je @@out
    cmp rdx, V_STR
    jne @@bad
    mov rcx, rax
    call _atoi64
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
bi_num endp

bi_chr proc
    sub rsp, 40
    mov ecx, 0
    call a_int
    mov byte ptr [rsp + 32], al
    lea rcx, [rsp + 32]
    mov edx, 1
    call dup_bytes
    mov edx, V_STR
@@out:
    add rsp, 40
    ret
bi_chr endp

bi_push proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_arr
    mov rbx, rax
    mov ecx, 1
    call a_val
    mov r8, rdx
    mov rdx, rax
    mov rcx, rbx
    call arr_push
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 32
    pop rbx
    ret
bi_push endp

bi_pop proc
    sub rsp, 40
    mov ecx, 0
    call a_arr
    mov rcx, rax
    cmp qword ptr [rcx], 0
    je @@bad
    dec qword ptr [rcx]
    mov rax, qword ptr [rcx]
    shl rax, 4
    add rax, qword ptr [rcx + 16]
    mov rdx, qword ptr [rax + 8]
    mov rax, qword ptr [rax]
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_index
    xor edx, edx
    call die
bi_pop endp

bi_map proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    test r12, 1
    jnz @@bad
    call new_map
    mov rbx, rax
    xor esi, esi
@@pair:
    cmp rsi, r12
    jae @@done
    mov ecx, esi
    call a_val
    mov r8, rax
    mov r9, rdx
    mov rcx, rbx
    mov edx, V_MAP
    mov slot_create, 1
    call slot
    mov rdi, rax
    lea ecx, [rsi + 1]
    call a_val
    mov qword ptr [rdi], rax
    mov qword ptr [rdi + 8], rdx
    add rsi, 2
    jmp @@pair
@@done:
    mov rax, rbx
    mov edx, V_MAP
@@out:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@bad:
    lea rcx, e_args
    xor edx, edx
    call die
bi_map endp

bi_has proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_map
    mov rbx, rax
    mov ecx, 1
    call a_val
    call to_text
    mov rdx, rax
    mov rcx, rbx
    call map_find
    cmp rax, -1
    setne al
    movzx eax, al
    mov edx, V_INT
@@out:
    add rsp, 32
    pop rbx
    ret
bi_has endp

bi_keys proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov ecx, 0
    call a_map
    mov rsi, qword ptr [rax]
    xor ecx, ecx
    call new_array
    mov rbx, rax
    xor edi, edi
@@item:
    cmp rdi, qword ptr [rsi]
    jae @@done
    mov rax, rdi
    shl rax, 4
    add rax, qword ptr [rsi + 16]
    mov rdx, qword ptr [rax]
    mov r8d, V_STR
    mov rcx, rbx
    call arr_push
    inc rdi
    jmp @@item
@@done:
    mov rax, rbx
    mov edx, V_ARR
@@out:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
bi_keys endp

bi_remove proc
    push rbx
    push rsi
    sub rsp, 40
    mov ecx, 0
    call a_val
    cmp rdx, V_MAP
    je @@map
    cmp rdx, V_ARR
    jne @@bad
    mov rbx, rax
    mov ecx, 1
    call a_int
    cmp rax, qword ptr [rbx]
    jae @@range
    mov rdx, rax
    mov rcx, rbx
    call remove_at
    jmp @@removed
@@map:
    mov rbx, rax
    mov ecx, 1
    call a_val
    call to_text
    mov rdx, rax
    mov rcx, rbx
    call map_find
    cmp rax, -1
    je @@absent
    mov rsi, rax
    mov rcx, qword ptr [rbx]
    mov rdx, rsi
    call remove_at
    mov rcx, qword ptr [rbx + 8]
    mov rdx, rsi
    call remove_at
@@removed:
    mov eax, 1
    mov edx, V_INT
    jmp @@out
@@absent:
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    pop rsi
    pop rbx
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
@@range:
    lea rcx, e_index
    xor edx, edx
    call die
bi_remove endp

; rcx = text, rdx = part -> rax = position or -1
str_find proc
    xor eax, eax
@@start:
    xor r8d, r8d
@@match:
    mov r9b, byte ptr [rdx + r8]
    test r9b, r9b
    jz @@found
    lea r10, [rcx + rax]
    cmp byte ptr [r10 + r8], r9b
    jne @@next
    inc r8
    jmp @@match
@@next:
    cmp byte ptr [rcx + rax], 0
    je @@none
    inc rax
    jmp @@start
@@none:
    mov rax, -1
@@found:
    ret
str_find endp

bi_substr proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rbx, rax
    mov rcx, rax
    call my_strlen
    mov rdi, rax                ; length
    mov ecx, 1
    call a_int
    mov rsi, rax                ; start
    test rsi, rsi
    jns @@low
    xor esi, esi
@@low:
    cmp rsi, rdi
    jle @@high
    mov rsi, rdi
@@high:
    sub rdi, rsi                ; available
    cmp r12, 3
    jb @@copy
    mov ecx, 2
    call a_int
    test rax, rax
    jns @@positive
    xor eax, eax
@@positive:
    cmp rax, rdi
    jge @@copy
    mov rdi, rax
@@copy:
    lea rcx, [rbx + rsi]
    mov rdx, rdi
    call dup_bytes
    mov edx, V_STR
@@out:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
bi_substr endp

bi_find proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rbx, rax
    mov ecx, 1
    call a_str
    mov rdx, rax
    mov rcx, rbx
    call str_find
    mov edx, V_INT
@@out:
    add rsp, 32
    pop rbx
    ret
bi_find endp

bi_upper proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rbx, rax
    mov rcx, rax
    call my_strlen
    mov rdx, rax
    mov rcx, rbx
    call dup_bytes
    mov rcx, rax
@@char:
    mov dl, byte ptr [rcx]
    test dl, dl
    jz @@done
    cmp dl, 'a'
    jb @@skip
    cmp dl, 'z'
    ja @@skip
    add byte ptr [rcx], -32
@@skip:
    inc rcx
    jmp @@char
@@done:
    mov edx, V_STR
@@out:
    add rsp, 32
    pop rbx
    ret
bi_upper endp

bi_lower proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rbx, rax
    mov rcx, rax
    call my_strlen
    mov rdx, rax
    mov rcx, rbx
    call dup_bytes
    mov rcx, rax
@@char:
    mov dl, byte ptr [rcx]
    test dl, dl
    jz @@done
    cmp dl, 'A'
    jb @@skip
    cmp dl, 'Z'
    ja @@skip
    add byte ptr [rcx], 32
@@skip:
    inc rcx
    jmp @@char
@@done:
    mov edx, V_STR
@@out:
    add rsp, 32
    pop rbx
    ret
bi_lower endp

bi_trim proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rbx, rax
@@front:
    mov al, byte ptr [rbx]
    test al, al
    jz @@measure
    cmp al, ' '
    ja @@measure
    inc rbx
    jmp @@front
@@measure:
    mov rcx, rbx
    call my_strlen
@@back:
    test rax, rax
    jz @@copy
    cmp byte ptr [rbx + rax - 1], ' '
    ja @@copy
    dec rax
    jmp @@back
@@copy:
    mov rdx, rax
    mov rcx, rbx
    call dup_bytes
    mov edx, V_STR
@@out:
    add rsp, 32
    pop rbx
    ret
bi_trim endp

bi_split proc
    push rbx
    push rsi
    push rdi
    push r14
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rsi, rax
    mov ecx, 1
    call a_str
    mov rdi, rax
    cmp byte ptr [rdi], 0
    je @@bad
    xor ecx, ecx
    call new_array
    mov rbx, rax
@@next:
    mov rcx, rsi
    mov rdx, rdi
    call str_find
    mov r14, rax
    cmp rax, -1
    jne @@cut
    mov rcx, rsi
    call my_strlen
@@cut:
    mov rdx, rax
    mov rcx, rsi
    call dup_bytes
    mov rdx, rax
    mov r8d, V_STR
    mov rcx, rbx
    call arr_push
    cmp r14, -1
    je @@done
    add rsi, r14
    mov rcx, rdi
    call my_strlen
    add rsi, rax
    jmp @@next
@@done:
    mov rax, rbx
    mov edx, V_ARR
@@out:
    add rsp, 40
    pop r14
    pop rdi
    pop rsi
    pop rbx
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
bi_split endp

bi_join proc
    push rbx
    push rsi
    push rdi
    push r14
    sub rsp, 40
    mov ecx, 0
    call a_arr
    mov rsi, rax
    mov ecx, 1
    call a_str
    mov rdi, rax
    lea rbx, empty_str
    xor r14d, r14d
@@item:
    cmp r14, qword ptr [rsi]
    jae @@done
    test r14, r14
    jz @@first
    mov rcx, rbx
    mov rdx, rdi
    call concat
    mov rbx, rax
@@first:
    mov rax, r14
    shl rax, 4
    add rax, qword ptr [rsi + 16]
    mov rdx, qword ptr [rax + 8]
    mov rax, qword ptr [rax]
    call to_text
    mov rdx, rax
    mov rcx, rbx
    call concat
    mov rbx, rax
    inc r14
    jmp @@item
@@done:
    mov rax, rbx
    mov edx, V_STR
@@out:
    add rsp, 40
    pop r14
    pop rdi
    pop rsi
    pop rbx
    ret
bi_join endp

bi_abs proc
    sub rsp, 40
    mov ecx, 0
    call a_int
    test rax, rax
    jns @@done
    neg rax
@@done:
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_abs endp

bi_min proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_int
    mov rbx, rax
    mov ecx, 1
    call a_int
    cmp rbx, rax
    cmovg rbx, rax
    mov rax, rbx
    mov edx, V_INT
@@out:
    add rsp, 32
    pop rbx
    ret
bi_min endp

bi_max proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_int
    mov rbx, rax
    mov ecx, 1
    call a_int
    cmp rbx, rax
    cmovl rbx, rax
    mov rax, rbx
    mov edx, V_INT
@@out:
    add rsp, 32
    pop rbx
    ret
bi_max endp

bi_random proc
    sub rsp, 40
    mov ecx, 0
    call a_int
    mov rcx, rax
    test rcx, rcx
    jle @@bad
    mov rax, rng_state          ; xorshift64
    mov rdx, rax
    shl rdx, 13
    xor rax, rdx
    mov rdx, rax
    shr rdx, 7
    xor rax, rdx
    mov rdx, rax
    shl rdx, 17
    xor rax, rdx
    mov rng_state, rax
    xor edx, edx
    div rcx
    mov rax, rdx
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
@@bad:
    lea rcx, e_type
    xor edx, edx
    call die
bi_random endp

bi_time proc
    sub rsp, 40
    call GetTickCount64
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_time endp

bi_sleep proc
    sub rsp, 40
    mov ecx, 0
    call a_int
    mov ecx, eax
    call Sleep
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_sleep endp

bi_exit proc
    sub rsp, 40
    xor eax, eax
    test r12, r12
    jz @@leave
    mov ecx, 0
    call a_int
@@leave:
    mov ecx, eax
    call ExitProcess
@@out:
    add rsp, 40
    ret
bi_exit endp

bi_key proc
    sub rsp, 40
    call _getch
    mov eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_key endp

bi_kbhit proc
    sub rsp, 40
    call _kbhit
    test eax, eax
    setne al
    movzx eax, al
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_kbhit endp

bi_clear proc
    sub rsp, 40
    lea rcx, msg_cls
    call print_cstr
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_clear endp

bi_color proc
    sub rsp, 40
    lea rcx, msg_csi
    call print_cstr
    mov ecx, 0
    call a_int
    mov rcx, rax
    call int_to_str
    mov rcx, rax
    call print_cstr
    lea rcx, msg_m
    call print_cstr
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_color endp

bi_gotoxy proc
    sub rsp, 40
    lea rcx, msg_csi
    call print_cstr
    mov ecx, 1
    call a_int
    lea rcx, [rax + 1]
    call int_to_str
    mov rcx, rax
    call print_cstr
    lea rcx, msg_semi
    call print_cstr
    mov ecx, 0
    call a_int
    lea rcx, [rax + 1]
    call int_to_str
    mov rcx, rax
    call print_cstr
    lea rcx, msg_h
    call print_cstr
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_gotoxy endp

bi_type proc
    sub rsp, 40
    mov ecx, 0
    call a_val
    lea rax, ty_int
    cmp rdx, V_INT
    je @@done
    lea rax, ty_str
    cmp rdx, V_STR
    je @@done
    lea rax, ty_array
    cmp rdx, V_ARR
    je @@done
    lea rax, ty_map
@@done:
    mov edx, V_STR
@@out:
    add rsp, 40
    ret
bi_type endp

bi_read_file proc
    push rbx
    push rsi
    push rdi
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rsi, rax
    mov rcx, rax
    lea rdx, mode_rb
    call fopen
    test rax, rax
    jz @@bad
    mov rbx, rax
    mov rcx, rbx
    xor edx, edx
    mov r8d, 2                  ; SEEK_END
    call fseek
    mov rcx, rbx
    call ftell
    movsxd rdi, eax
    test rdi, rdi
    js @@bad
    mov rcx, rbx
    xor edx, edx
    xor r8d, r8d
    call fseek
    lea rcx, [rdi + 1]
    call xalloc_atomic
    mov rsi, rax
    mov rcx, rax
    mov edx, 1
    mov r8, rdi
    mov r9, rbx
    call fread
    mov byte ptr [rsi + rax], 0
    mov rcx, rbx
    call fclose
    mov rax, rsi
    mov edx, V_STR
@@out:
    add rsp, 32
    pop rdi
    pop rsi
    pop rbx
    ret
@@bad:
    lea rcx, e_file
    mov rdx, rsi
    call die
bi_read_file endp

bi_write_file proc
    push rbx
    push rsi
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rbx, rax
    mov ecx, 1
    call a_str
    mov rsi, rax
    mov rcx, rbx
    lea rdx, mode_wb
    call fopen
    test rax, rax
    jz @@failed
    mov rbx, rax
    mov rcx, rsi
    call my_strlen
    mov r8, rax
    mov rcx, rsi
    mov edx, 1
    mov r9, rbx
    call fwrite
    mov rcx, rbx
    call fclose
    mov eax, 1
    mov edx, V_INT
    jmp @@out
@@failed:
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    pop rsi
    pop rbx
    ret
bi_write_file endp

bi_append_file proc
    push rbx
    push rsi
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rbx, rax
    mov ecx, 1
    call a_str
    mov rsi, rax
    mov rcx, rbx
    lea rdx, mode_ab
    call fopen
    test rax, rax
    jz @@failed
    mov rbx, rax
    mov rcx, rsi
    call my_strlen
    mov r8, rax
    mov rcx, rsi
    mov edx, 1
    mov r9, rbx
    call fwrite
    mov rcx, rbx
    call fclose
    mov eax, 1
    mov edx, V_INT
    jmp @@out
@@failed:
    xor eax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    pop rsi
    pop rbx
    ret
bi_append_file endp

bi_exists proc
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rcx, rax
    lea rdx, mode_rb
    call fopen
    test rax, rax
    jz @@done
    mov rcx, rax
    call fclose
    mov eax, 1
@@done:
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_exists endp

bi_delete_file proc
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rcx, rax
    call remove
    test eax, eax
    sete al
    movzx eax, al
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_delete_file endp

bi_rename_file proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rbx, rax
    mov ecx, 1
    call a_str
    mov rdx, rax
    mov rcx, rbx
    call rename
    test eax, eax
    sete al
    movzx eax, al
    mov edx, V_INT
@@out:
    add rsp, 32
    pop rbx
    ret
bi_rename_file endp

bi_mkdir proc
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rcx, rax
    call _mkdir
    test eax, eax
    sete al
    movzx eax, al
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_mkdir endp

bi_system proc
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rcx, rax
    call system
    movsxd rax, eax
    mov edx, V_INT
@@out:
    add rsp, 40
    ret
bi_system endp

bi_env proc
    push rbx
    sub rsp, 32
    mov ecx, 0
    call a_str
    mov rcx, rax
    call getenv
    test rax, rax
    jnz @@copy
    lea rax, empty_str
@@copy:
    mov rbx, rax
    mov rcx, rax
    call my_strlen
    mov rdx, rax
    mov rcx, rbx
    call dup_bytes
    mov edx, V_STR
@@out:
    add rsp, 32
    pop rbx
    ret
bi_env endp

bi_error proc
    sub rsp, 40
    mov ecx, 0
    call a_str
    mov rcx, rax
    xor edx, edx
    call die
@@out:
    add rsp, 40
    ret
bi_error endp

; -> [year, month, day, hour, minute, second, weekday, ms]
bi_now proc
    push rbx
    push rsi
    sub rsp, 56                 ; SYSTEMTIME at [rsp+32]
    lea rcx, [rsp + 32]
    call GetLocalTime
    xor ecx, ecx
    call new_array
    mov rbx, rax
    movzx edx, word ptr [rsp + 32]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    movzx edx, word ptr [rsp + 34]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    movzx edx, word ptr [rsp + 38]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    movzx edx, word ptr [rsp + 40]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    movzx edx, word ptr [rsp + 42]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    movzx edx, word ptr [rsp + 44]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    movzx edx, word ptr [rsp + 36]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    movzx edx, word ptr [rsp + 46]
    mov r8d, V_INT
    mov rcx, rbx
    call arr_push
    mov rax, rbx
    mov edx, V_ARR
    add rsp, 56
    pop rsi
    pop rbx
    ret
bi_now endp

.data
n_print        db "print", 0
n_println      db "println", 0
n_input        db "input", 0
n_len          db "len", 0
n_array        db "array", 0
n_str          db "str", 0
n_num          db "num", 0
n_chr          db "chr", 0
n_push         db "push", 0
n_pop          db "pop", 0
n_map          db "map", 0
n_has          db "has", 0
n_keys         db "keys", 0
n_remove       db "remove", 0
n_substr       db "substr", 0
n_find         db "find", 0
n_upper        db "upper", 0
n_lower        db "lower", 0
n_trim         db "trim", 0
n_split        db "split", 0
n_join         db "join", 0
n_abs          db "abs", 0
n_min          db "min", 0
n_max          db "max", 0
n_random       db "random", 0
n_time         db "time", 0
n_sleep        db "sleep", 0
n_exit         db "exit", 0
n_key          db "key", 0
n_kbhit        db "kbhit", 0
n_clear        db "clear", 0
n_color        db "color", 0
n_gotoxy       db "gotoxy", 0
n_type         db "type", 0
n_read_file    db "read_file", 0
n_write_file   db "write_file", 0
n_append_file  db "append_file", 0
n_exists       db "exists", 0
n_delete_file  db "delete_file", 0
n_rename_file  db "rename_file", 0
n_mkdir        db "mkdir", 0
n_system       db "system", 0
n_env          db "env", 0
n_error        db "error", 0
n_now          db "now", 0
align 8
b_table     label qword
            dq n_print, bi_print, 0, 64
            dq n_println, bi_println, 0, 64
            dq n_input, bi_input, 0, 64
            dq n_len, bi_len, 1, 1
            dq n_array, bi_array, 1, 2
            dq n_str, bi_str, 1, 1
            dq n_num, bi_num, 1, 1
            dq n_chr, bi_chr, 1, 1
            dq n_push, bi_push, 2, 2
            dq n_pop, bi_pop, 1, 1
            dq n_map, bi_map, 0, 64
            dq n_has, bi_has, 2, 2
            dq n_keys, bi_keys, 1, 1
            dq n_remove, bi_remove, 2, 2
            dq n_substr, bi_substr, 2, 3
            dq n_find, bi_find, 2, 2
            dq n_upper, bi_upper, 1, 1
            dq n_lower, bi_lower, 1, 1
            dq n_trim, bi_trim, 1, 1
            dq n_split, bi_split, 2, 2
            dq n_join, bi_join, 2, 2
            dq n_abs, bi_abs, 1, 1
            dq n_min, bi_min, 2, 2
            dq n_max, bi_max, 2, 2
            dq n_random, bi_random, 1, 1
            dq n_time, bi_time, 0, 0
            dq n_sleep, bi_sleep, 1, 1
            dq n_exit, bi_exit, 0, 1
            dq n_key, bi_key, 0, 0
            dq n_kbhit, bi_kbhit, 0, 0
            dq n_clear, bi_clear, 0, 0
            dq n_color, bi_color, 1, 1
            dq n_gotoxy, bi_gotoxy, 2, 2
            dq n_type, bi_type, 1, 1
            dq n_read_file, bi_read_file, 1, 1
            dq n_write_file, bi_write_file, 2, 2
            dq n_append_file, bi_append_file, 2, 2
            dq n_exists, bi_exists, 1, 1
            dq n_delete_file, bi_delete_file, 1, 1
            dq n_rename_file, bi_rename_file, 2, 2
            dq n_mkdir, bi_mkdir, 1, 1
            dq n_system, bi_system, 1, 1
            dq n_env, bi_env, 1, 1
            dq n_error, bi_error, 1, 1
            dq n_now, bi_now, 0, 0
            dq 0, 0, 0, 0

.code

; rcx = function name, cursor is after "("  -> rax = value, rdx = type
p_call proc
    push rbx                    ; name
    push rsi                    ; function index or -1
    push rdi                    ; built-in entry / caller var_top
    push r12                    ; counter
    push r13                    ; first argument slot
    push r14                    ; return position
    push r15                    ; caller frame_base
    sub rsp, 32
    mov rbx, rcx
    xor r14d, r14d              ; 1 = function from the C module
    mov r12d, tok_idx
    sub r12d, 2                 ; token of the name = call site
    lea r10, c_kind
    movzx eax, byte ptr [r10 + r12]
    test eax, eax
    jz @@lookup
    lea r10, c_ptr
    mov rdi, qword ptr [r10 + r12*8]
    mov rsi, -1
    cmp eax, 2
    je @@evaluate               ; built-in
    cmp eax, 3
    jne @@cached_user
    mov r14d, 1
    jmp @@evaluate
@@cached_user:
    mov rsi, rdi
    jmp @@evaluate
@@lookup:
    mov rcx, rbx
    call find_func
    mov rsi, rax
    cmp rax, -1
    je @@not_user
    lea r10, c_ptr
    mov qword ptr [r10 + r12*8], rax
    lea r10, c_kind
    mov byte ptr [r10 + r12], 1
    jmp @@evaluate
@@not_user:
    lea rdi, b_table
@@search:
    mov rdx, qword ptr [rdi]
    test rdx, rdx
    jz @@extension
    mov rcx, rbx
    call my_strcmp
    test rax, rax
    jz @@found_builtin
    add rdi, 32
    jmp @@search

@@found_builtin:
    lea r10, c_ptr
    mov qword ptr [r10 + r12*8], rdi
    lea r10, c_kind
    mov byte ptr [r10 + r12], 2
    jmp @@evaluate

@@extension:
    mov rcx, rbx
    call cld_ext_find           ; -> entry {name, function, min, max} or 0
    test rax, rax
    jz @@unknown
    mov rdi, rax
    mov r14d, 1
    lea r10, c_ptr
    mov qword ptr [r10 + r12*8], rax
    lea r10, c_kind
    mov byte ptr [r10 + r12], 3

@@evaluate:
    mov r13, arg_sp
@@arg:
    call cur
    cmp eax, ')'
    je @@args_done
    call p_expr
    mov rcx, arg_sp
    cmp rcx, MAX_ARGS
    jae @@too_deep
    lea r10, arg_val
    mov qword ptr [r10 + rcx*8], rax
    lea r10, arg_type
    mov qword ptr [r10 + rcx*8], rdx
    inc arg_sp
    mov ecx, ','
    call accept_tok
    jmp @@arg
@@args_done:
    mov ecx, ')'
    lea rdx, e_rparen
    call expect

    cmp rsi, -1
    je @@builtin

    ; ----- user function
    mov r14d, tok_idx
    mov r15, frame_base
    mov rdi, var_top
    cmp depth, 0
    jne @@nested
    mov global_top, rdi
@@nested:
    inc depth
    cmp depth, MAX_DEPTH
    ja @@too_deep
    mov frame_base, rdi

    lea r10, f_params
    mov eax, dword ptr [r10 + rsi*4]
    mov tok_idx, eax
    mov r12, r13
@@param:
    call cur
    cmp eax, T_ID
    jne @@params_done
    cmp r12, arg_sp
    jae @@bad_count
    call expect_name
    mov rcx, rax
    lea r10, arg_val
    mov rdx, qword ptr [r10 + r12*8]
    lea r10, arg_type
    mov r8, qword ptr [r10 + r12*8]
    mov r9d, 1
    call new_var
    inc r12
    mov ecx, ':'
    call accept_tok
    test eax, eax
    jz @@no_type
    call adv
@@no_type:
    mov ecx, ','
    call accept_tok
    jmp @@param
@@params_done:
    cmp r12, arg_sp
    jne @@bad_count
    mov arg_sp, r13

    mov ret_val, 0
    mov ret_type, V_INT
    lea r10, f_body
    mov eax, dword ptr [r10 + rsi*4]
    mov tok_idx, eax
    call exec_block
    cmp eax, S_BREAK
    je @@bad_loop
    cmp eax, S_CONT
    je @@bad_loop

    dec depth
    mov var_top, rdi
    mov frame_base, r15
    mov tok_idx, r14d
    mov rax, ret_val
    mov rdx, ret_type
    jmp @@out

    ; ----- built-in function
@@builtin:
    mov r12, arg_sp
    sub r12, r13
    cmp r12, qword ptr [rdi + 16]
    jb @@bad_count
    cmp r12, qword ptr [rdi + 24]
    ja @@bad_count
    test r14d, r14d
    jnz @@c_function
    call qword ptr [rdi + 8]
    mov arg_sp, r13
    jmp @@out

    ; C calling convention: (count, values, types, result)
@@c_function:
    mov rcx, r12
    lea r10, arg_val
    lea rdx, [r10 + r13*8]
    lea r10, arg_type
    lea r8, [r10 + r13*8]
    lea r9, ext_result
    mov rbx, rsp
    and rsp, -16
    sub rsp, 32
    call qword ptr [rdi + 8]
    mov rsp, rbx
    mov arg_sp, r13
    lea r10, ext_result
    mov rax, qword ptr [r10]
    mov rdx, qword ptr [r10 + 8]
@@out:
    add rsp, 32
    pop r15
    pop r14
    pop r13
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret
@@unknown:
    lea rcx, e_nofunc
    mov rdx, rbx
    call die
@@too_deep:
    lea rcx, e_deep
    xor edx, edx
    call die
@@bad_count:
    lea rcx, e_args
    mov rdx, rbx
    call die
@@bad_loop:
    lea rcx, e_loop
    xor edx, edx
    call die
p_call endp

; ------------------------------------------------------------ statements

; run "{ ... }" -> eax = status. Variables declared inside are dropped.
exec_block proc
    push rbx
    push rsi
    sub rsp, 40
    mov ecx, '{'
    lea rdx, e_lbrace
    call expect
    mov rbx, var_top
@@loop:
    call cur
    cmp eax, '}'
    je @@close
    cmp eax, T_EOF
    je @@fail
    call exec_stmt
    test eax, eax
    jz @@loop
    jmp @@out
@@close:
    call adv
    xor eax, eax
@@out:
    mov var_top, rbx
    add rsp, 40
    pop rsi
    pop rbx
    ret
@@fail:
    lea rcx, e_rbrace
    xor edx, edx
    call die
exec_block endp

; -> eax = status
; eax = token kind -> eax = 1 if it is an assignment operator
is_assign proc
    cmp eax, '='
    je @@yes
    cmp eax, T_ADDA
    jb @@no
    cmp eax, T_MODA
    ja @@no
@@yes:
    mov eax, 1
    ret
@@no:
    xor eax, eax
    ret
is_assign endp

; ecx = compound operator -> ecx = plain operator
op_char proc
    mov eax, ecx
    mov ecx, '+'
    cmp eax, T_ADDA
    je @@done
    mov ecx, '-'
    cmp eax, T_SUBA
    je @@done
    mov ecx, '*'
    cmp eax, T_MULA
    je @@done
    mov ecx, '/'
    cmp eax, T_DIVA
    je @@done
    mov ecx, '%'
@@done:
    ret
op_char endp

; -> eax = status
exec_stmt proc
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 72                 ; [rsp+32..63] = locals
    call cur
    cmp eax, T_LET
    je @@let
    cmp eax, T_VAR
    je @@var
    cmp eax, T_IF
    je @@if
    cmp eax, T_WHILE
    je @@while
    cmp eax, T_FOR
    je @@for
    cmp eax, T_BREAK
    je @@break
    cmp eax, T_CONTINUE
    je @@continue
    cmp eax, T_RETURN
    je @@return
    cmp eax, '{'
    je @@block
    cmp eax, ';'
    je @@end
    cmp eax, T_FN
    je @@nested_fn
    cmp eax, T_ID
    jne @@expr
    call next_kind
    cmp eax, '['
    je @@element
    cmp eax, '.'
    je @@element
    call is_assign
    test eax, eax
    jnz @@assign

@@expr:
    call p_expr
    jmp @@end

@@let:
    xor ebx, ebx
    jmp @@declare
@@var:
    mov ebx, 1
@@declare:
    call adv
    call expect_name
    mov rsi, rax
    mov ecx, ':'
    call accept_tok
    test eax, eax
    jz @@no_type
    call adv                    ; type name
@@no_type:
    mov ecx, '='
    lea rdx, e_assign
    call expect
    call p_expr
    mov r8, rdx
    mov rdx, rax
    mov rcx, rsi
    mov r9, rbx
    call new_var
    jmp @@end

@@assign:
    call cur_val
    mov rsi, rax
    mov rcx, rax
    call find_var
    cmp rax, -1
    je @@undefined
    lea r10, v_mut
    cmp qword ptr [r10 + rax*8], 0
    je @@constant
    mov rbx, rax
    call adv                    ; name
    call cur
    mov edi, eax                ; operator
    call adv
    call p_expr
    cmp edi, '='
    je @@assign_store
    mov r8, rax
    mov r9, rdx
    mov ecx, edi
    call op_char
    lea r10, v_val
    mov rax, qword ptr [r10 + rbx*8]
    lea r10, v_type
    mov rdx, qword ptr [r10 + rbx*8]
    call binop
@@assign_store:
    lea r10, v_val
    mov qword ptr [r10 + rbx*8], rax
    lea r10, v_type
    mov qword ptr [r10 + rbx*8], rdx
    jmp @@end

    ; name[key].field... = expr
@@element:
    mov eax, tok_idx
    mov qword ptr [rsp + 32], rax   ; to rewind if this is not an assignment
    call cur_val
    mov rsi, rax
    mov rcx, rax
    call find_var
    cmp rax, -1
    je @@undefined
    call adv
    lea r10, v_type
    mov r12, qword ptr [r10 + rax*8]
    lea r10, v_val
    mov rbx, qword ptr [r10 + rax*8]
@@key:
    call cur
    cmp eax, '.'
    je @@field
    call adv                    ; "["
    call p_expr
    mov rsi, rax
    mov rdi, rdx
    mov ecx, ']'
    lea rdx, e_rbrack
    call expect
    jmp @@after_key
@@field:
    call adv
    call expect_name
    mov rsi, rax
    mov edi, V_STR
@@after_key:
    call cur
    cmp eax, '['
    je @@descend
    cmp eax, '.'
    je @@descend
    mov qword ptr [rsp + 40], rax   ; operator
    call is_assign
    test eax, eax
    jz @@not_assign
    call adv
    call p_expr                 ; value first: it may grow the container
    mov qword ptr [rsp + 48], rax
    mov qword ptr [rsp + 56], rdx
    xor eax, eax
    cmp qword ptr [rsp + 40], '='
    sete al
    mov slot_create, rax
    mov rcx, rbx
    mov rdx, r12
    mov r8, rsi
    mov r9, rdi
    call slot
    mov rsi, rax                ; item address
    mov rax, qword ptr [rsp + 48]
    mov rdx, qword ptr [rsp + 56]
    cmp qword ptr [rsp + 40], '='
    je @@item_store
    mov rcx, qword ptr [rsp + 40]
    call op_char
    mov r8, qword ptr [rsp + 48]
    mov r9, qword ptr [rsp + 56]
    mov rax, qword ptr [rsi]
    mov rdx, qword ptr [rsi + 8]
    call binop
@@item_store:
    mov qword ptr [rsi], rax
    mov qword ptr [rsi + 8], rdx
    jmp @@end
@@descend:
    mov slot_create, 0
    mov rcx, rbx
    mov rdx, r12
    mov r8, rsi
    mov r9, rdi
    call slot
    mov rbx, qword ptr [rax]
    mov r12, qword ptr [rax + 8]
    jmp @@key
@@not_assign:
    mov rax, qword ptr [rsp + 32]
    mov tok_idx, eax
    jmp @@expr

    ; for name in first..limit { }
@@for:
    call adv
    call expect_name
    mov rsi, rax
    mov ecx, T_IN
    lea rdx, e_token
    call expect
    call p_int
    mov rbx, rax
    mov ecx, T_DOTDOT
    lea rdx, e_token
    call expect
    call p_int
    mov r12, rax                ; limit
    mov rax, var_top
    mov qword ptr [rsp + 32], rax
    mov rcx, rsi
    mov rdx, rbx
    xor r8d, r8d
    mov r9d, 1
    call new_var
    mov rdi, qword ptr [rsp + 32]   ; counter slot
    mov ebx, tok_idx            ; body
@@for_next:
    lea r10, v_val
    cmp qword ptr [r10 + rdi*8], r12
    jge @@for_leave
    mov tok_idx, ebx
    call exec_block
    cmp eax, S_RET
    je @@for_return
    cmp eax, S_BREAK
    je @@for_leave
    lea r10, v_val
    inc qword ptr [r10 + rdi*8]
    jmp @@for_next
@@for_leave:
    mov var_top, rdi
    mov tok_idx, ebx
    call skip_block
    jmp @@end
@@for_return:
    mov var_top, rdi
    jmp @@out

@@if:
    call adv
    call p_int
    test rax, rax
    jz @@false
    call exec_block
    test eax, eax
    jnz @@out
@@skip_else:
    mov ecx, T_ELSE
    call accept_tok
    test eax, eax
    jz @@end
@@to_brace:
    call cur
    cmp eax, '{'
    je @@skip_body
    cmp eax, T_EOF
    je @@skip_body
    call adv
    jmp @@to_brace
@@skip_body:
    call skip_block
    jmp @@skip_else
@@false:
    call skip_block
    mov ecx, T_ELSE
    call accept_tok
    test eax, eax
    jz @@end
    call cur
    cmp eax, T_IF
    je @@if
    call exec_block
    test eax, eax
    jnz @@out
    jmp @@end

@@while:
    call adv
    mov ebx, tok_idx            ; condition
@@again:
    mov tok_idx, ebx
    call p_int
    test rax, rax
    jz @@leave
    mov esi, tok_idx            ; body
    call exec_block
    cmp eax, S_RET
    je @@out
    cmp eax, S_BREAK
    jne @@again
    mov tok_idx, esi
@@leave:
    call skip_block
    jmp @@end

@@break:
    call adv
    mov eax, S_BREAK
    jmp @@out
@@continue:
    call adv
    mov eax, S_CONT
    jmp @@out

@@return:
    call adv
    call cur
    cmp eax, ';'
    je @@returned
    cmp eax, '}'
    je @@returned
    call p_expr
    mov ret_val, rax
    mov ret_type, rdx
@@returned:
    mov eax, S_RET
    jmp @@out

@@block:
    call exec_block
    jmp @@out

@@end:
    mov ecx, ';'                ; semicolons are optional
    call accept_tok
    xor eax, eax
@@out:
    add rsp, 72
    pop r12
    pop rdi
    pop rsi
    pop rbx
    ret
@@undefined:
    lea rcx, e_undef
    mov rdx, rsi
    call die
@@constant:
    lea rcx, e_const
    mov rdx, rsi
    call die
@@nested_fn:
    lea rcx, e_nested
    xor edx, edx
    call die
exec_stmt endp

; ------------------------------------------------------------ entry

main proc
    push rbx
    push rsi
    push rdi
    push r12
    sub rsp, 40

    lea rcx, gc_table           ; tell the collector where the values live
    lea rdx, [rsp + 128]        ; and where the stack begins
    call cld_gc_init

    mov ecx, 65001              ; UTF-8 output
    call SetConsoleOutputCP
    mov ecx, -11
    call GetStdHandle
    mov hStdout, rax
    mov ecx, -10
    call GetStdHandle
    mov hStdin, rax
    mov rcx, hStdout
    lea rdx, con_mode
    call GetConsoleMode
    test eax, eax
    jz @@no_console
    mov edx, con_mode
    or edx, 5                   ; processed output + ANSI sequences
    mov rcx, hStdout
    call SetConsoleMode
@@no_console:
    call GetTickCount64
    or rax, 1
    mov rng_state, rax

    call GetCommandLineA
    mov rsi, rax
    ; skip the program name
    cmp byte ptr [rsi], '"'
    jne @@plain
    inc rsi
@@quoted:
    cmp byte ptr [rsi], 0
    je @@usage
    cmp byte ptr [rsi], '"'
    je @@quoted_end
    inc rsi
    jmp @@quoted
@@quoted_end:
    inc rsi
    jmp @@spaces
@@plain:
    cmp byte ptr [rsi], 0
    je @@usage
    cmp byte ptr [rsi], ' '
    je @@spaces
    inc rsi
    jmp @@plain
@@spaces:
    cmp byte ptr [rsi], ' '
    jne @@path
    inc rsi
    jmp @@spaces
@@path:
    mov rcx, rsi
    call my_strlen
    mov rbx, rax
@@trim:
    test rbx, rbx
    jz @@usage
    cmp byte ptr [rsi + rbx - 1], ' '
    ja @@trimmed
    dec rbx
    mov byte ptr [rsi + rbx], 0
    jmp @@trim
@@trimmed:
    cmp byte ptr [rsi], '"'     ; path in quotes
    jne @@open
    cmp rbx, 2
    jb @@usage
    mov byte ptr [rsi + rbx - 1], 0
    inc rsi
@@open:
    mov rcx, rsi
    lea rdx, mode_rb
    call fopen
    test rax, rax
    jz @@open_failed
    mov rbx, rax

    mov rcx, SRC_MAX
    call xalloc_atomic
    mov r12, rax
    mov rcx, r12
    mov edx, 1
    mov r8d, SRC_MAX - 1
    mov r9, rbx
    call fread
    cmp rax, SRC_MAX - 1
    jae @@too_big
    mov byte ptr [r12 + rax], 0
    mov rcx, rbx
    call fclose

    mov rcx, r12
    mov lexing, 1
    call tokenize
    mov ecx, T_EOF
    xor edx, edx
    call add_token
    mov lexing, 0
    call scan_funcs

    ; run top level statements (globals)
    mov tok_idx, 0
@@top:
    call cur
    cmp eax, T_EOF
    je @@run_main
    cmp eax, T_FN
    jne @@statement
    call next_kind              ; skip the whole function
    call adv
    call cur_val
    mov rcx, rax
    call find_func
    lea r10, f_after
    mov eax, dword ptr [r10 + rax*4]
    mov tok_idx, eax
    jmp @@top
@@statement:
    cmp eax, '}'
    je @@stray
    call exec_stmt
    jmp @@top

@@run_main:
    lea rcx, k_main
    call find_func
    cmp rax, -1
    je @@no_main
    call run_main
    xor ecx, ecx
    call ExitProcess

@@stray:
    lea rcx, e_token
    xor edx, edx
    call die
@@no_main:
    lea rcx, e_nomain
    xor edx, edx
    call die
@@too_big:
    lea rcx, e_big
    xor edx, edx
    call die
@@usage:
    lea rcx, msg_usage
    call print_cstr
    jmp @@fail
@@open_failed:
    lea rcx, msg_open
    call print_cstr
    mov rcx, rsi
    call print_cstr
    lea rcx, msg_nl
    call print_cstr
@@fail:
    mov ecx, 1
    call ExitProcess
main endp

; execute the body of fn main
run_main proc
    sub rsp, 40
    lea rcx, k_main
    call find_func
    lea r10, f_body
    mov eax, dword ptr [r10 + rax*4]
    mov tok_idx, eax
    mov rax, var_top
    mov global_top, rax
    mov frame_base, rax
    mov depth, 1
    call exec_block
    add rsp, 40
    ret
run_main endp

end
