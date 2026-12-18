.intel_syntax noprefix
.text
.globl coil_live_entry
coil_live_entry:
  cli
  mov dx, 0xcf9
  mov al, 0x02
  out dx, al
  mov ecx, 0x1000000
1: pause
  dec ecx
  jnz 1b
  mov al, 0x06
  out dx, al
  mov ecx, 0x10000000
2: pause
  dec ecx
  jnz 2b
  push 0
  push 0
  lidt [rsp]
  int3
3: hlt
  jmp 3b
