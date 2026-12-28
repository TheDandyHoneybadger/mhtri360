/* The register save helpers, as the game's compiler has them in the main program */
#define ONE(op, n, at) #op " " #n "," #at "(11)\n"
__asm__(".machine \"750cl\"\n.section .text\n"
    ".globl _savegpr_26\n_savegpr_26:\n" ONE(stw, 26, -24) ONE(stw, 27, -20) ".globl _savegpr_28\n_savegpr_28:\n" ONE(stw, 28, -16) ONE(stw, 29, -12) ONE(stw, 30, -8) ONE(stw, 31, -4) "blr\n"
    ".globl _restgpr_26\n_restgpr_26:\n" ONE(lwz, 26, -24) ONE(lwz, 27, -20) ".globl _restgpr_28\n_restgpr_28:\n" ONE(lwz, 28, -16) ONE(lwz, 29, -12) ONE(lwz, 30, -8) ONE(lwz, 31, -4) "blr\n"
    ".globl _savefpr_30\n_savefpr_30:\n" ONE(stfd, 30, -16) ONE(stfd, 31, -8) "blr\n"
    ".globl _restfpr_30\n_restfpr_30:\n" ONE(lfd, 30, -16) ONE(lfd, 31, -8) "blr\n");
