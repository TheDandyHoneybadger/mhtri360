# mhtri360

Recompilador estático para rodar, no Xbox 360 (RGH/JTAG), a **sua própria cópia** de Monster Hunter Tri de Wii
(EUA, `RMHE08`).

> Projeto de fã, não oficial, sem ligação com a Capcom, a Nintendo ou a Microsoft. **Não há nada do jogo aqui**: nem
> código, nem gráficos, nem som. Você precisa do dump do seu próprio disco, e tudo o que é gerado a partir dele fica
> em `build/`, fora do git. Não distribua essa pasta.

## Estado

O renderizador e o controle existem e passam nos testes com programas próprios. Falta ver o que o jogo desenha com eles.
Ainda não há som.

- [x] CPU: Broadway → C, com testes contra o PowerPC do qemu
- [x] Sistema: threads, interrupções, tempo, disco e NAND (testado com um programa próprio, não com o jogo)
- [x] Do `.wbfs` à pasta pronta com um `.bat`
- [x] Recompilar o `main.dol` real: no console, o SDK do Wii inicia (OS, NAND, disco, vídeo)
- [x] Recompilar os módulos `.rso` que o jogo carrega do disco (testado com um módulo próprio)
- [ ] Boot até o `main` do jogo
- [x] Gráficos na GPU: GX → Xenos (vértices, luzes, texturas, TEV), testados no PC com OpenGL
- [x] Controle do Xbox 360 como Classic Controller
- [ ] Gráficos do jogo conferidos no console
- [ ] Áudio, saves

## Uso (Windows)

1. Baixe este repositório e extraia em uma pasta com uns 10 GB livres.
2. Arraste o seu `.wbfs` (também serve `.iso` ou `.rvz`) em cima do `mhtri360.bat`.
3. O resultado sai em `saida_xbox360`. Copie a pasta inteira para o HDD do console e abra o `mhtri360.xex`.

O `.bat` usa o WSL e instala o Debian se faltar. Na primeira vez ele compila o GCC do
[xsdk](https://github.com/xenosworks/xsdk), o que leva de 30 a 90 minutos; depois, só refaz o que mudou.

`saida_xbox360/diagnostico.txt` traz o relatório da recompilação e o log de 90 segundos no PC, e `capturas` traz imagens
do que o jogo desenhou nesse teste. São os arquivos a enviar quando algo falhar. O resto da pasta contém o seu jogo: não
envie nem distribua.

Botões, pela posição: A do controle = B do Classic Controller, B = A, X = Y, Y = X, LB/RB = L/R, LT/RT = ZL/ZR,
Start = +, Back = −.

No Linux:

```bash
tools/build_all.sh jogo.wbfs saida_xbox360
```

O disco é aberto pelo [nodtool](https://github.com/encounter/nod). Do decomp
([InusualZ/mhtri-decomp](https://github.com/InusualZ/mhtri-decomp)) entram só nomes, endereços e tamanhos das funções.

## Testes

Precisam de `gcc`, `gcc-powerpc-linux-gnu`, `qemu-user` e, para os gráficos, `libegl-dev`, `libgl-dev` e `libgl1-mesa-dri`:

```bash
python3 tests/run_tests.py
```

## Como funciona

- Cada função do jogo vira `void f_XXXXXXXX(Ctx *c)`; o estado da CPU fica em `Ctx` (`runtime/ppc_rt.h`).
- MEM1 e MEM2 ficam em um bloco de 96 MB. Registradores de hardware e *locked cache* vão para um caminho à parte.
- `bctr` vira `switch`: os alvos são as palavras das seções de dados que apontam para dentro da função.
- Módulos `.rso` (`recomp/rso.py`) são carregados em um endereço que só se sabe na hora: o C soma a base, e lê da memória
  o que o ligador do próprio jogo escreveu nas instruções.
- `--replace arquivo.txt` troca funções por versões do host (`hle_<nome>`); a original continua como `orig_<nome>`.
- O escalonador, os mutexes, os alarmes e a fila do disco são os do próprio jogo, recompilados. O host troca só o que
  toca o hardware (`config/replace.txt`): contextos, interrupções, tempo e as chamadas ao IOS.
- Cada thread do jogo tem uma thread do host, e só uma roda por vez (`runtime/rt_os.c`).
- O disco é a pasta extraída, e a NAND é a pasta `nand` ao lado dela (`runtime/rt_ios.c`).
- Gráficos: `runtime/gx_fifo.c` lê, em uma thread própria, os comandos que o jogo manda ao GX, inclusive as *display
  lists*. `gx_shader.c` escreve em SPIR-V um shader para cada combinação de luzes, coordenadas e TEV, e no console o xsdk
  o compila na primeira vez que aparece. `gpu_xenos.c` desenha em 1280x720 na GPU do Xbox 360; `gpu_gl.c` faz o mesmo no
  PC, para testes e capturas. Não há renderização por software no console.
- O controle entra no lugar da biblioteca do Wii Remote (`runtime/rt_pad.c`).
- Instrução sem tradução para com uma mensagem. O primeiro uso de cada registrador de hardware vai para o log.

O console é acessado pelo [xsdk](https://github.com/xenosworks/xsdk). O port de NSMBW
([Matherzinho/NSMBW---Xbox-360-Port](https://github.com/Matherzinho/NSMBW---Xbox-360-Port)) serviu de referência sobre a
GPU do console; nenhum código dele está aqui.

No Xenia Canary, abra o `mhtri360.xex` normalmente. Ele não emula o controlador de vídeo nem deixa gravar na pasta do
jogo, então lá as imagens passam pelo kernel e os saves ficam em `cache:\nand`. O log fica na pasta `cache` do Xenia.

## Limites conhecidos

- `fres`, `frsqrte` e as versões *paired* dão o valor exato, não a estimativa de 12 bits do Wii.
- Os registradores de hardware só guardam o que é escrito, salvo os poucos em que o código espera.
- Gráficos: a cópia do buffer de profundidade, as leituras de pixels pela CPU e o *emboss* ainda não são feitos.
- Rede e áudio não têm dispositivo: o jogo recebe "não existe".
- Os registradores ficam na memória; mantê-los em variáveis locais é o próximo ganho de desempenho.
