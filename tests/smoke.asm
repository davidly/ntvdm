; Smoke test for tests/smoke.py: assembled with tasm/Tasm.exe and linked with tasm/Tlink.exe.
; Prints the first 20 Fibonacci numbers and the squares of 1..15 using DOS calls, then exits with 0.

.model small
.stack 100h

.data
fibmsg  db 'fibonacci:', 13, 10, '$'
sqmsg   db 'squares:', 13, 10, '$'
donemsg db 'done', 13, 10, '$'
crlf    db 13, 10, '$'

.code
start:
        mov     ax, @data
        mov     ds, ax

        mov     dx, offset fibmsg
        call    prstr
        xor     si, si                  ; f(n-1)
        mov     di, 1                   ; f(n)
        mov     cx, 20
fibloop:
        mov     ax, di
        call    prnum
        mov     ax, si
        add     ax, di
        mov     si, di
        mov     di, ax
        loop    fibloop

        mov     dx, offset sqmsg
        call    prstr
        mov     bx, 1
sqloop:
        mov     ax, bx
        mul     bx
        call    prnum
        inc     bx
        cmp     bx, 16
        jb      sqloop

        mov     dx, offset donemsg
        call    prstr
        mov     ax, 4c00h
        int     21h

; print the $-terminated string at ds:dx
prstr   proc near
        mov     ah, 9
        int     21h
        ret
prstr   endp

; print ax as unsigned decimal followed by crlf. preserves all but ax
prnum   proc near
        push    bx
        push    cx
        push    dx
        mov     bx, 10
        xor     cx, cx
divloop:
        xor     dx, dx
        div     bx
        push    dx
        inc     cx
        or      ax, ax
        jnz     divloop
outloop:
        pop     dx
        add     dl, '0'
        mov     ah, 2
        int     21h
        loop    outloop
        mov     dx, offset crlf
        call    prstr
        pop     dx
        pop     cx
        pop     bx
        ret
prnum   endp

end start
