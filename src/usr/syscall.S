// syscall.S - System call function definitions

#include "scnum.h"

        .text

        .global _exit
        .type   _exit, @function
_exit:
        li      a7, SYSCALL_EXIT
        ecall
        ret

        .global _exec
        .type   _exec, @function
_exec:
        li      a7, SYSCALL_EXEC
        ecall
        ret

        .global _fork
        .type   _fork, @function
_fork:
        li      a7, SYSCALL_FORK
        ecall
        ret

        .global _wait
        .type   _wait, @function
_wait:
        li      a7, SYSCALL_WAIT
        ecall
        ret

        .global _print
        .type   _print, @function
_print:
        li      a7, SYSCALL_PRINT
        ecall
        ret

        .global _usleep
        .type   _usleep, @function
_usleep:
        li      a7, SYSCALL_USLEEP
        ecall
        ret

        .global _devopen
        .type   _devopen, @function
_devopen:
        li      a7, SYSCALL_DEVOPEN
        ecall
        ret

        .global _fsopen
        .type   _fsopen, @function
_fsopen:
        li      a7, SYSCALL_FSOPEN
        ecall
        ret

        .global _fscreate
        .type _fscreate, @function
_fscreate:
        li      a7, SYSCALL_FSCREATE
        ecall
        ret

        .global _fsdelete
        .type _fsdelete, @function
_fsdelete:
        li      a7, SYSCALL_FSDELETE
        ecall
        ret

        .global _close
        .type   _close, @function
_close:
        li      a7, SYSCALL_CLOSE
        ecall
        ret

        .global _read
        .type   _read, @function
_read:
        li      a7, SYSCALL_READ
        ecall
        ret

        .global _write
        .type   _write, @function
_write:
        li      a7, SYSCALL_WRITE
        ecall
        ret

        .global _ioctl
        .type   _ioctl, @function
_ioctl:
        li      a7, SYSCALL_IOCTL
        ecall
        ret

                .global _pipe
        .type   _pipe, @function
_pipe:
        li      a7, SYSCALL_PIPE
        ecall
        ret

        .global _iodup
        .type   _iodup, @function
_iodup:
        li      a7, SYSCALL_IODUP
        ecall
        ret

        .global _fsrename
        .type   _fsrename, @function
_fsrename:
        li      a7, SYSCALL_FSRENAME
        ecall
        ret

        .global _fsmkdir
        .type   _fsmkdir, @function
_fsmkdir:
        li      a7, SYSCALL_FSMKDIR
        ecall
        ret

        .global _fsrmdir
        .type   _fsrmdir, @function
_fsrmdir:
        li      a7, SYSCALL_FSRMDIR
        ecall
        ret

        .global _fschdir
        .type   _fschdir, @function
_fschdir:
        li      a7, SYSCALL_FSCHDIR
        ecall
        ret

        .global _fsgetcwd
        .type   _fsgetcwd, @function
_fsgetcwd:
        li      a7, SYSCALL_FSGETCWD
        ecall
        ret

        .global _fsreaddir
        .type   _fsreaddir, @function
_fsreaddir:
        li      a7, SYSCALL_FSREADDIR
        ecall
        ret

        .global _fsstat
        .type   _fsstat, @function
_fsstat:
        li      a7, SYSCALL_FSSTAT
        ecall
        ret

        .global _fslink
        .type   _fslink, @function
_fslink:
        li      a7, SYSCALL_FSLINK
        ecall
        ret

        .global _fssymlink
        .type   _fssymlink, @function
_fssymlink:
        li      a7, SYSCALL_FSSYMLINK
        ecall
        ret

        .global _fsreadlink
        .type   _fsreadlink, @function
_fsreadlink:
        li      a7, SYSCALL_FSREADLINK
        ecall
        ret

        .end
